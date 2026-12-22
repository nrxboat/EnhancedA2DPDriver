/*=============================================================================
 * MiniportWaveRT.cpp — the WaveRT miniport and its stream.
 *
 * The behaviour that matters in M1:
 *   - AllocateAudioBuffer allocates the cyclic buffer through the port's
 *     IPortWaveRTStream services (AllocatePagesForMdl + MapAllocatedPages).
 *     There is no DMA; page memory the miniport owns is the buffer.
 *   - Position is software-maintained: GetPosition advances PlayOffset /
 *     WriteOffset from the performance counter at the format's byte rate.
 *   - A high-resolution timer ticks at 1 ms while running; once per
 *     notification interval it advances the position and signals every
 *     registered notification event.  This is the hardware-less endpoint's
 *     stand-in for a buffer-completion interrupt (sysvad does the same for
 *     its software-emulated endpoints).
 *
 * The pump whose job will be to read the mapped buffer and hand PCM to the
 * codec attaches here next; in M1 the position simply advances in real time
 * and the audio is discarded.  That is enough for the endpoint to exist, be
 * selected, and be opened by WASAPI.
 *===========================================================================*/

#include "MiniportWaveRT.h"
#include "Adapter.h"
#include "Tables.h"
#include "AudioPump.h"
#include "BthDiag.h"

/* 100 ns units per millisecond, kept local rather than depending on a
 * WDK macro that has moved between kits. */
static const LONGLONG kEadHnsPerMs = 10000LL;

/* The timer's tick period: 1 ms (10,000 units of 100 ns), matching how often
 * the emulated hardware gets a chance to report; events still go out only on
 * notification boundaries.  Written as `1000 * 10000` this was 10,000,000
 * units = one full second, so the notification timer could only fire once a
 * second - buffer-sourced audio stuttered (review R2, 2026-12-20). */
static const ULONGLONG kEadTimerTickHns = (ULONGLONG)kEadHnsPerMs;

#pragma code_seg("PAGE")

/*=============================================================================
 * CMiniportWaveRTStream
 *===========================================================================*/

CMiniportWaveRTStream::~CMiniportWaveRTStream()
{
    PAGED_CODE();

    /* The pump thread must be gone before the buffer and the stream state it
     * reads disappear.  Deleting it here is safe even if PortCls already
     * called FreeAudioBuffer (the pump's buffer pointer is NULL by then). */
    if (m_pPump != NULL)
    {
        delete m_pPump;
        m_pPump = NULL;
    }

    if (m_pNotificationTimer != NULL)
    {
        ExDeleteTimer(m_pNotificationTimer, TRUE, TRUE, NULL);
        m_pNotificationTimer = NULL;
    }

    while (!IsListEmpty(&m_NotificationList))
    {
        PLIST_ENTRY entry = RemoveHeadList(&m_NotificationList);
        PEAD_NOTIFICATION_ENTRY nle = CONTAINING_RECORD(entry, EAD_NOTIFICATION_ENTRY, ListEntry);
        ExFreePoolWithTag(nle, EAD_POOLTAG);
    }

    if (m_pWfExt != NULL)
    {
        ExFreePoolWithTag(m_pWfExt, EAD_POOLTAG);
        m_pWfExt = NULL;
    }

    if (m_pMiniport != NULL)
    {
        m_pMiniport->StreamClosed(m_ulPin, this);
        m_pMiniport->Release();
        m_pMiniport = NULL;
    }
}

NTSTATUS CMiniportWaveRTStream::Init
(
    _In_  PCMiniportWaveRT        Miniport,
    _In_  PPORTWAVERTSTREAM       PortStream,
    _In_  ULONG                   Pin,
    _In_  BOOLEAN                 Capture,
    _In_  PKSDATAFORMAT           DataFormat
)
{
    PAGED_CODE();

    NTSTATUS        ntStatus = STATUS_SUCCESS;
    PWAVEFORMATEX   pWf;


    if (Miniport == NULL || PortStream == NULL || DataFormat == NULL)
    {
        return STATUS_INVALID_PARAMETER;
    }
    if (Capture)
    {
        /* M1 is a render-only endpoint. */
        return STATUS_INVALID_PARAMETER;
    }

    m_pPortStream = PortStream;
    m_ulPin = Pin;
    m_bCapture = FALSE;
    m_KsState = KSSTATE_STOP;

    InitializeListHead(&m_NotificationList);
    KeInitializeSpinLock(&m_PositionLock);

    (void)KeQueryPerformanceCounter(&m_liPerfFrequency);

    pWf = EadGetWaveFormatEx(DataFormat);
    if (pWf == NULL)
    {
        return STATUS_INVALID_PARAMETER;
    }
    m_ulDmaMovementRate = pWf->nAvgBytesPerSec;

    /* IsFormatSupported now rejects this, but the division below must not
     * depend on the caller path having done so. */
    if (m_ulDmaMovementRate == 0 || pWf->nBlockAlign == 0)
    {
        return STATUS_INVALID_PARAMETER;
    }

    m_pWfExt = (PWAVEFORMATEXTENSIBLE)ExAllocatePool2(POOL_FLAG_NON_PAGED,
                                                      sizeof(WAVEFORMATEX) + pWf->cbSize,
                                                      EAD_POOLTAG);
    if (m_pWfExt == NULL)
    {
        return STATUS_INSUFFICIENT_RESOURCES;
    }
    RtlCopyMemory(m_pWfExt, pWf, sizeof(WAVEFORMATEX) + pWf->cbSize);

    /* EX_TIMER_HIGH_RESOLUTION keeps the emulated completion timing tight. */
    m_pNotificationTimer = ExAllocateTimer(TimerCallback, this, EX_TIMER_HIGH_RESOLUTION);
    if (m_pNotificationTimer == NULL)
    {
        return STATUS_INSUFFICIENT_RESOURCES;
    }

    m_pMiniport = Miniport;
    m_pMiniport->AddRef();

    /* The render path into Bluetooth.  It is created with the stream but only
     * encodes while the KS stream is RUN and the AVDTP session is streaming;
     * a missing session (no headset yet) simply leaves it idle. */
    m_pPump = new (POOL_FLAG_NON_PAGED, EAD_POOLTAG) CAudioPump();
    if (m_pPump != NULL)
    {
        /* The adapter common is reachable through the miniport, which this
         * stream holds a reference on. */
        (void)m_pPump->Initialize(this, PUNKNOWN(m_pMiniport->m_pAdapterCommon),
                                  &m_pWfExt->Format);
    }

    ntStatus = m_pMiniport->StreamCreated(m_ulPin, this);
    if (!NT_SUCCESS(ntStatus))
    {
        m_pMiniport->Release();
        m_pMiniport = NULL;
    }

    return ntStatus;
}

NTSTATUS CMiniportWaveRTStream::NonDelegatingQueryInterface
(
    _In_          REFIID  Interface,
    _COM_Outptr_  PVOID * Object
)
{
    ASSERT(Object);

    if (IsEqualGUIDAligned(Interface, IID_IUnknown) ||
        IsEqualGUIDAligned(Interface, EAD_IID_KernelIUnknown) ||
        IsEqualGUIDAligned(Interface, IID_IMiniportWaveRTStream) ||
        IsEqualGUIDAligned(Interface, IID_IMiniportWaveRTStreamNotification))
    {
        /* IMiniportWaveRTStreamNotification is the first base, so this cast
         * needs no adjustment. */
        *Object = PVOID(PMINIPORTWAVERTSTREAMNOTIFICATION(this));
    }
    else
    {
        *Object = NULL;
    }

    if (*Object != NULL)
    {
        ((PUNKNOWN)(*Object))->AddRef();
    }

    return (*Object != NULL) ? STATUS_SUCCESS : STATUS_INVALID_PARAMETER;
}

/*=============================================================================
 * Buffer allocation / notification registration
 *===========================================================================*/

NTSTATUS CMiniportWaveRTStream::AllocateBufferWithNotification
(
    _In_  ULONG                   NotificationCount,
    _In_  ULONG                   RequestedSize,
    _Out_ PMDL                   *AudioBufferMdl,
    _Out_ ULONG                  *ActualSize,
    _Out_ ULONG                  *OffsetFromFirstPage,
    _Out_ MEMORY_CACHING_TYPE    *CacheType
)
{
    PAGED_CODE();

    NTSTATUS    ntStatus;
    ULONG       bufferDurationMs;

    if (NotificationCount == 0 || RequestedSize % NotificationCount != 0)
    {
        return STATUS_INVALID_PARAMETER;
    }
    if (m_ulDmaMovementRate == 0)
    {
        return STATUS_INVALID_PARAMETER;
    }

    ntStatus = AllocateAudioBuffer(RequestedSize, AudioBufferMdl, ActualSize,
                                   OffsetFromFirstPage, CacheType);
    if (!NT_SUCCESS(ntStatus))
    {
        return ntStatus;
    }

    m_ulNotificationsPerBuffer = NotificationCount;
    {
        ULONGLONG durationMs = ((ULONGLONG)m_ulBufferSize * 1000ull) /
                               m_ulDmaMovementRate;

        if (durationMs > 0xFFFFFFFFull) {
            durationMs = 0xFFFFFFFFull;
        }
        bufferDurationMs = (ULONG)durationMs;
    }
    m_ulNotificationIntervalMs = bufferDurationMs / NotificationCount;

    /* -diag: record the buffer the engine asked for.  The pump must consume
     * faster than the engine can overwrite: a backlog larger than this buffer
     * is data loss (M2Resyncs) and a lag approaching it means the pump is
     * reading bytes the engine has already recycled. */
    EadDiagBufferShape(m_ulBufferSize, m_ulNotificationIntervalMs);

    return STATUS_SUCCESS;
}

VOID CMiniportWaveRTStream::FreeBufferWithNotification
(
    _In_ PMDL  AudioBufferMdl,
    _In_ ULONG BufferSize
)
{
    PAGED_CODE();

    FreeAudioBuffer(AudioBufferMdl, BufferSize);
}

NTSTATUS CMiniportWaveRTStream::RegisterNotificationEvent
(
    _In_ PKEVENT NotificationEvent
)
{
    PAGED_CODE();

    PEAD_NOTIFICATION_ENTRY nle;
    KIRQL oldIrql;

    if (NotificationEvent == NULL)
    {
        return STATUS_INVALID_PARAMETER;
    }

    /* Allocate before taking the lock: the lock also guards a DISPATCH_LEVEL
     * timer that must not wait for a pool allocation. */
    nle = (PEAD_NOTIFICATION_ENTRY)ExAllocatePool2(POOL_FLAG_NON_PAGED,
                                                     sizeof(EAD_NOTIFICATION_ENTRY),
                                                     EAD_POOLTAG);
    if (nle == NULL)
    {
        return STATUS_INSUFFICIENT_RESOURCES;
    }
    nle->NotificationEvent = NotificationEvent;

    /* The list is shared with TimerCallback, which walks it while holding the
     * position lock.  Adding without the lock is a data race with a DPC -
     * list corruption or a use-after-free, i.e. a bugcheck - whenever a KS
     * client registers while the stream is running. */
    KeAcquireSpinLock(&m_PositionLock, &oldIrql);

    for (PLIST_ENTRY entry = m_NotificationList.Flink;
         entry != &m_NotificationList;
         entry = entry->Flink)
    {
        PEAD_NOTIFICATION_ENTRY current =
            CONTAINING_RECORD(entry, EAD_NOTIFICATION_ENTRY, ListEntry);
        if (current->NotificationEvent == NotificationEvent)
        {
            KeReleaseSpinLock(&m_PositionLock, oldIrql);
            ExFreePoolWithTag(nle, EAD_POOLTAG);
            return STATUS_UNSUCCESSFUL;
        }
    }

    InsertTailList(&m_NotificationList, &nle->ListEntry);
    KeReleaseSpinLock(&m_PositionLock, oldIrql);

    return STATUS_SUCCESS;
}

NTSTATUS CMiniportWaveRTStream::UnregisterNotificationEvent
(
    _In_ PKEVENT NotificationEvent
)
{
    PAGED_CODE();

    KIRQL oldIrql;
    NTSTATUS ntStatus = STATUS_NOT_FOUND;

    KeAcquireSpinLock(&m_PositionLock, &oldIrql);

    for (PLIST_ENTRY entry = m_NotificationList.Flink;
         entry != &m_NotificationList;
         entry = entry->Flink)
    {
        PEAD_NOTIFICATION_ENTRY current =
            CONTAINING_RECORD(entry, EAD_NOTIFICATION_ENTRY, ListEntry);
        if (current->NotificationEvent == NotificationEvent)
        {
            RemoveEntryList(entry);
            ntStatus = STATUS_SUCCESS;
            KeReleaseSpinLock(&m_PositionLock, oldIrql);
            ExFreePoolWithTag(current, EAD_POOLTAG);
            return ntStatus;
        }
    }

    KeReleaseSpinLock(&m_PositionLock, oldIrql);
    return ntStatus;
}

/*=============================================================================
 * Latency registers — software endpoint
 *===========================================================================*/

NTSTATUS CMiniportWaveRTStream::GetClockRegister
(
    _Out_ PKSRTAUDIO_HWREGISTER Register
)
{
    UNREFERENCED_PARAMETER(Register);
    PAGED_CODE();

    /* No hardware register; the audio engine falls back to polling
     * GetPosition, which this miniport maintains in software. */
    return STATUS_NOT_IMPLEMENTED;
}

NTSTATUS CMiniportWaveRTStream::GetPositionRegister
(
    _Out_ PKSRTAUDIO_HWREGISTER Register
)
{
    UNREFERENCED_PARAMETER(Register);
    PAGED_CODE();

    return STATUS_NOT_IMPLEMENTED;
}

VOID CMiniportWaveRTStream::GetHWLatency
(
    _Out_ PKSRTAUDIO_HWLATENCY Latency
)
{
    PAGED_CODE();
    ASSERT(Latency);

    Latency->ChipsetDelay = 0;
    Latency->CodecDelay = 0;
    Latency->FifoSize = 0;
}

/*=============================================================================
 * Audio buffer
 *===========================================================================*/

VOID CMiniportWaveRTStream::FreeAudioBuffer
(
    _In_opt_ PMDL  Mdl,
    _In_     ULONG Size
)
{
    UNREFERENCED_PARAMETER(Size);
    PAGED_CODE();

    if (Mdl != NULL)
    {
        /* Detach the pump from the buffer before it is unmapped. */
        if (m_pPump != NULL)
        {
            m_pPump->SetBuffer(NULL, 0);
        }

        if (m_pMappedBuffer != NULL)
        {
            m_pPortStream->UnmapAllocatedPages(m_pMappedBuffer, Mdl);
            m_pMappedBuffer = NULL;
        }
        m_pPortStream->FreePagesFromMdl(Mdl);
    }

    m_pBufferMdl = NULL;
    m_ulBufferSize = 0;
    m_ulNotificationsPerBuffer = 0;
    m_ulNotificationIntervalMs = 0;
}

NTSTATUS CMiniportWaveRTStream::AllocateAudioBuffer
(
    _In_  ULONG                   RequestedSize,
    _Out_ PMDL                   *AudioBufferMdl,
    _Out_ ULONG                  *ActualSize,
    _Out_ ULONG                  *OffsetFromFirstPage,
    _Out_ MEMORY_CACHING_TYPE    *CacheType
)
{
    PAGED_CODE();

    PHYSICAL_ADDRESS    highAddress;
    PMDL                pBufferMdl;

    if (RequestedSize == 0 || m_pWfExt == NULL ||
        m_pWfExt->Format.nBlockAlign == 0 ||
        RequestedSize < m_pWfExt->Format.nBlockAlign)
    {
        return STATUS_UNSUCCESSFUL;
    }

    RequestedSize -= RequestedSize % m_pWfExt->Format.nBlockAlign;

    highAddress.HighPart = 0;
    highAddress.LowPart = MAXULONG;

    pBufferMdl = m_pPortStream->AllocatePagesForMdl(highAddress, RequestedSize);
    if (pBufferMdl == NULL)
    {
        return STATUS_UNSUCCESSFUL;
    }

    /* Map into kernel VA so the pump can read the buffer.  MmCached per the
     * documented caching requirement for mapped audio buffers (no platform
     * alignment assumptions). */
    m_pMappedBuffer = m_pPortStream->MapAllocatedPages(pBufferMdl, MmCached);
    if (m_pMappedBuffer == NULL)
    {
        m_pPortStream->FreePagesFromMdl(pBufferMdl);
        return STATUS_UNSUCCESSFUL;
    }

    m_pBufferMdl = pBufferMdl;
    m_ulBufferSize = RequestedSize;
    m_ulNotificationsPerBuffer = 0;
    m_ulNotificationIntervalMs = 0;

    if (m_pPump != NULL)
    {
        m_pPump->SetBuffer(m_pMappedBuffer, m_ulBufferSize);
    }

    *AudioBufferMdl = pBufferMdl;
    *ActualSize = RequestedSize;
    *OffsetFromFirstPage = 0;
    *CacheType = MmCached;

    return STATUS_SUCCESS;
}

/*=============================================================================
 * Format / position / state
 *===========================================================================*/

NTSTATUS CMiniportWaveRTStream::SetFormat
(
    _In_ PKSDATAFORMAT DataFormat
)
{
    UNREFERENCED_PARAMETER(DataFormat);
    PAGED_CODE();

    /* The WaveRT stream format is fixed at creation (NewStream). */
    return STATUS_NOT_SUPPORTED;
}

VOID CMiniportWaveRTStream::ResetPosition(_In_ LONGLONG QpcTicks)
{
    m_ullPlayPosition = 0;
    m_ullWritePosition = 0;
    m_ullLinearPosition = 0;
    m_hnsPositionCarry = 0;
    m_hnsDisplacementCarry = 0;
    m_llPositionQpc = QpcTicks;
    m_llDpcQpc = QpcTicks;
    m_hnsDpcCarry = 0;
}

VOID CMiniportWaveRTStream::UpdatePosition(_In_ LONGLONG QpcTicks)
{
    LONGLONG    delta = QpcTicks - m_llPositionQpc;
    ULONGLONG   hns;
    ULONGLONG   numerator;
    ULONG       displacement;

    if (delta <= 0)
    {
        m_llPositionQpc = QpcTicks;
        return;
    }

    /* Elapsed time since the last update, in 100 ns units, with the
     * fractional remainder carried forward.  Only deltas are converted, so
     * this cannot overflow after long uptimes. */
    hns = EadQpcDeltaTo100ns(delta, m_liPerfFrequency.QuadPart) + m_hnsPositionCarry;

    /* bytes = rate (bytes/s) * hns (100ns) / 10^7, carrying the remainder. */
    numerator = (ULONGLONG)m_ulDmaMovementRate * hns + m_hnsDisplacementCarry;
    displacement = (ULONG)(numerator / 10000000ULL);
    m_hnsDisplacementCarry = numerator % 10000000ULL;
    m_hnsPositionCarry = 0;

    if (displacement > 0 && m_ulBufferSize > 0)
    {
        m_ullPlayPosition =
        m_ullWritePosition = (m_ullWritePosition + displacement) % m_ulBufferSize;
        m_ullLinearPosition += displacement;
    }

    m_llPositionQpc = QpcTicks;
}

NTSTATUS CMiniportWaveRTStream::GetPosition
(
    _Out_ KSAUDIO_POSITION *Position
)
{
    KIRQL oldIrql;

    if (Position == NULL)
    {
        return STATUS_INVALID_PARAMETER;
    }

    KeAcquireSpinLock(&m_PositionLock, &oldIrql);

    if (m_KsState == KSSTATE_RUN)
    {
        LARGE_INTEGER qpc = KeQueryPerformanceCounter(NULL);
        UpdatePosition(qpc.QuadPart);
    }

    Position->PlayOffset = m_ullPlayPosition;
    Position->WriteOffset = m_ullWritePosition;

    KeReleaseSpinLock(&m_PositionLock, oldIrql);

    return STATUS_SUCCESS;
}

ULONGLONG CMiniportWaveRTStream::QueryLinearPosition()
{
    KIRQL oldIrql;
    ULONGLONG position;

    KeAcquireSpinLock(&m_PositionLock, &oldIrql);

    if (m_KsState == KSSTATE_RUN)
    {
        UpdatePosition(KeQueryPerformanceCounter(NULL).QuadPart);
    }
    position = m_ullLinearPosition;

    KeReleaseSpinLock(&m_PositionLock, oldIrql);

    return position;
}

NTSTATUS CMiniportWaveRTStream::SetState
(
    _In_ KSSTATE State
)
{
    switch (State)
    {
    case KSSTATE_STOP:
        if (m_pNotificationTimer != NULL)
        {
            ExCancelTimer(m_pNotificationTimer, NULL);
        }
        if (m_pPump != NULL)
        {
            m_pPump->Stop();
        }
        /* The position lock synchronizes with a callback that is already
         * in flight: it holds the lock across its entire body. */
        {
            KIRQL oldIrql;
            LARGE_INTEGER qpc = KeQueryPerformanceCounter(NULL);
            KeAcquireSpinLock(&m_PositionLock, &oldIrql);
            ResetPosition(qpc.QuadPart);
            KeReleaseSpinLock(&m_PositionLock, oldIrql);
        }
        break;

    case KSSTATE_ACQUIRE:
        break;

    case KSSTATE_PAUSE:
        if (m_pNotificationTimer != NULL)
        {
            ExCancelTimer(m_pNotificationTimer, NULL);
        }
        if (m_pPump != NULL)
        {
            m_pPump->Stop();
        }
        break;

    case KSSTATE_RUN:
        {
            KIRQL oldIrql;
            LARGE_INTEGER qpc = KeQueryPerformanceCounter(NULL);
            NTSTATUS startStatus = STATUS_SUCCESS;

            KeAcquireSpinLock(&m_PositionLock, &oldIrql);
            /* Re-seed the clocks so a pause interval is not counted as
             * played audio. */
            m_llPositionQpc = qpc.QuadPart;
            m_hnsPositionCarry = 0;
            m_llDpcQpc = qpc.QuadPart;
            m_hnsDpcCarry = 0;
            KeReleaseSpinLock(&m_PositionLock, oldIrql);

            if (m_pPump != NULL)
            {
                startStatus = m_pPump->Start();
                if (!NT_SUCCESS(startStatus))
                {
                    /* Leave the stream stopped rather than pretending RUN. */
                    return startStatus;
                }
            }

            if (m_ulNotificationIntervalMs > 0 && m_pNotificationTimer != NULL)
            {
                ExSetTimer(m_pNotificationTimer,
                           -(LONGLONG)kEadTimerTickHns,
                           kEadTimerTickHns,
                           NULL);
            }
        }
        break;

    default:
        return STATUS_INVALID_PARAMETER;
    }

    m_KsState = State;
    return STATUS_SUCCESS;
}

/*=============================================================================
 * Timer callback — the stand-in for hardware buffer-completion interrupts
 *
 * Fires at DISPATCH_LEVEL every 1 ms; advances position and signals the
 * registered notification events once per notification interval.
 *===========================================================================*/

_Function_class_(EXT_CALLBACK)
VOID CMiniportWaveRTStream::TimerCallback
(
    _In_     PEX_TIMER Timer,
    _In_opt_ PVOID     Context
)
{
    UNREFERENCED_PARAMETER(Timer);

    CMiniportWaveRTStream *stream = (CMiniportWaveRTStream *)Context;
    KIRQL       oldIrql;
    LARGE_INTEGER qpc;
    BOOLEAN     bufferCompleted = FALSE;

    if (stream == NULL)
    {
        return;
    }

    qpc = KeQueryPerformanceCounter(NULL);

    KeAcquireSpinLock(&stream->m_PositionLock, &oldIrql);

    if (stream->m_KsState != KSSTATE_RUN)
    {
        KeReleaseSpinLock(&stream->m_PositionLock, oldIrql);
        return;
    }

    if (stream->m_ulNotificationIntervalMs > 0)
    {
        LONGLONG    dpcDelta = qpc.QuadPart - stream->m_llDpcQpc;
        ULONGLONG   elapsedHns;
        ULONGLONG   intervalHns = (ULONGLONG)stream->m_ulNotificationIntervalMs * (ULONGLONG)kEadHnsPerMs;

        elapsedHns = EadQpcDeltaTo100ns(dpcDelta, stream->m_liPerfFrequency.QuadPart)
                     + stream->m_hnsDpcCarry;

        if (elapsedHns >= intervalHns)
        {
            stream->m_hnsDpcCarry = elapsedHns - intervalHns;
            stream->m_llDpcQpc = qpc.QuadPart;
            bufferCompleted = TRUE;
        }
    }

    if (bufferCompleted)
    {
        stream->UpdatePosition(qpc.QuadPart);

        for (PLIST_ENTRY entry = stream->m_NotificationList.Flink;
             entry != &stream->m_NotificationList;
             entry = entry->Flink)
        {
            PEAD_NOTIFICATION_ENTRY nle =
                CONTAINING_RECORD(entry, EAD_NOTIFICATION_ENTRY, ListEntry);
            KeSetEvent(nle->NotificationEvent, 0, FALSE);
        }
    }

    KeReleaseSpinLock(&stream->m_PositionLock, oldIrql);
}

#pragma code_seg()

/*=============================================================================
 * CMiniportWaveRT
 *===========================================================================*/

#pragma code_seg("PAGE")

CMiniportWaveRT::~CMiniportWaveRT()
{
    PAGED_CODE();

    /* Matches the reference taken in Init.  Streams hold a reference on this
     * miniport, so this release is always after the last stream is gone. */
    EAD_SAFE_RELEASE(m_pAdapterCommon);
}

NTSTATUS CMiniportWaveRT::Init
(
    _In_ PUNKNOWN        UnknownAdapter,
    _In_ PRESOURCELIST   ResourceList,
    _In_ PPORTWAVERT     Port
)
{
    UNREFERENCED_PARAMETER(ResourceList);
    UNREFERENCED_PARAMETER(Port);
    PAGED_CODE();


    if (UnknownAdapter == NULL)
    {
        return STATUS_INVALID_PARAMETER;
    }

    /* Strong reference (B5 in docs/code-review-2026-10-24.md): the audio pump
     * reaches the AVDTP session through this object, and a stream can outlive
     * the PnP start bookkeeping.  PortCls registers the power-management
     * interface on the same object, but that reference is PortCls's, not
     * ours. */
    m_pAdapterCommon = UnknownAdapter;
    m_pAdapterCommon->AddRef();
    m_pFilterDesc = &g_EadWaveFilterDescriptor;
    m_pStream = NULL;

    return STATUS_SUCCESS;
}

NTSTATUS CMiniportWaveRT::ValidateStreamCreate
(
    _In_ ULONG   Pin,
    _In_ BOOLEAN Capture
)
{
    PAGED_CODE();

    if (Pin != EAD_PIN_WAVE_SINK || Capture)
    {
        return STATUS_INVALID_DEVICE_REQUEST;
    }

    /* M1 supports exactly one open stream. */
    if (m_pStream != NULL)
    {
        return STATUS_DEVICE_BUSY;
    }

    return STATUS_SUCCESS;
}

NTSTATUS CMiniportWaveRT::StreamCreated
(
    _In_ ULONG                  Pin,
    _In_ PCMiniportWaveRTStream Stream
)
{
    PAGED_CODE();

    NTSTATUS ntStatus = ValidateStreamCreate(Pin, FALSE);
    if (NT_SUCCESS(ntStatus))
    {
        m_pStream = Stream;
    }
    return ntStatus;
}

VOID CMiniportWaveRT::StreamClosed
(
    _In_ ULONG                  Pin,
    _In_ PCMiniportWaveRTStream Stream
)
{
    UNREFERENCED_PARAMETER(Pin);
    PAGED_CODE();

    if (m_pStream == Stream)
    {
        m_pStream = NULL;
    }
}

NTSTATUS CMiniportWaveRT::IsFormatSupported
(
    _In_ ULONG          Pin,
    _In_ BOOLEAN        Capture,
    _In_ PKSDATAFORMAT  DataFormat
)
{
    PAGED_CODE();

    PWAVEFORMATEX pWf;
    ULONG blockAlign;

    if (Pin != EAD_PIN_WAVE_SINK || Capture)
    {
        return STATUS_INVALID_DEVICE_REQUEST;
    }

    pWf = EadGetWaveFormatEx(DataFormat);
    if (pWf == NULL || pWf->wFormatTag != WAVE_FORMAT_EXTENSIBLE)
    {
        return STATUS_INVALID_PARAMETER;
    }

    /* Reject degenerate PCM before it reaches the stream arithmetic: the
     * stream divides by nAvgBytesPerSec (buffer duration) and takes
     * RequestedSize % nBlockAlign.  A client may legally pass any
     * WAVEFORMATEX whose channels/rate/bits match a supported range, so two
     * zeroed fields here would be a kernel divide-by-zero - a bugcheck, not
     * a rejected request.  The relations below are what "PCM" means for this
     * endpoint: block-aligned, constant byte rate. */
    if (pWf->nChannels == 0 || pWf->nSamplesPerSec == 0 ||
        pWf->wBitsPerSample == 0 || (pWf->wBitsPerSample % 8) != 0)
    {
        return STATUS_INVALID_PARAMETER;
    }

    blockAlign = (ULONG)pWf->nChannels * (pWf->wBitsPerSample / 8);
    if (pWf->nBlockAlign != blockAlign ||
        pWf->nAvgBytesPerSec != pWf->nSamplesPerSec * blockAlign)
    {
        return STATUS_INVALID_PARAMETER;
    }

    for (ULONG i = 0; i < EAD_WAVE_FORMAT_COUNT; i++)
    {
        PWAVEFORMATEX pSupported = &g_EadWaveFormats[i].WaveFormatExt.Format;
        if (pSupported->nChannels == pWf->nChannels &&
            pSupported->nSamplesPerSec == pWf->nSamplesPerSec &&
            pSupported->wBitsPerSample == pWf->wBitsPerSample)
        {
            return STATUS_SUCCESS;
        }
    }

    return STATUS_INVALID_PARAMETER;
}

STDMETHODIMP_(NTSTATUS) CMiniportWaveRT::GetDescription
(
    _Out_ PPCFILTER_DESCRIPTOR * OutFilterDescriptor
)
{
    PAGED_CODE();
    ASSERT(OutFilterDescriptor);

    *OutFilterDescriptor = m_pFilterDesc;
    return STATUS_SUCCESS;
}

STDMETHODIMP_(NTSTATUS) CMiniportWaveRT::DataRangeIntersection
(
    _In_  ULONG        PinId,
    _In_  PKSDATARANGE ClientDataRange,
    _In_  PKSDATARANGE MyDataRange,
    _In_  ULONG        OutputBufferLength,
    _Out_writes_bytes_to_opt_(OutputBufferLength, *ResultantFormatLength)
          PVOID        ResultantFormat,
    _Out_ PULONG       ResultantFormatLength
)
{
    UNREFERENCED_PARAMETER(PinId);
    PAGED_CODE();

    const KSDATARANGE_AUDIO *client;
    const KSDATARANGE_AUDIO *mine;
    ULONG requiredSize;
    ULONG minBits, maxBits, minRate, maxRate, maxChannels;
    ULONG i;
    ULONG best = 0;
    BOOLEAN found = FALSE;
    ULONG bestRate = 0;
    ULONG bestBits = 0;

    if (ResultantFormatLength == NULL || ClientDataRange == NULL || MyDataRange == NULL)
    {
        return STATUS_INVALID_PARAMETER;
    }
    *ResultantFormatLength = 0;

    if (!IsEqualGUIDAligned(ClientDataRange->Specifier, KSDATAFORMAT_SPECIFIER_WAVEFORMATEX) ||
        !IsEqualGUIDAligned(MyDataRange->Specifier, KSDATAFORMAT_SPECIFIER_WAVEFORMATEX) ||
        !IsEqualGUIDAligned(ClientDataRange->MajorFormat, KSDATAFORMAT_TYPE_AUDIO) ||
        !IsEqualGUIDAligned(ClientDataRange->SubFormat, KSDATAFORMAT_SUBTYPE_PCM))
    {
        return STATUS_NO_MATCH;
    }
    if (ClientDataRange->FormatSize < sizeof(KSDATARANGE_AUDIO) ||
        MyDataRange->FormatSize < sizeof(KSDATARANGE_AUDIO))
    {
        return STATUS_INVALID_PARAMETER;
    }

    client = (const KSDATARANGE_AUDIO *)ClientDataRange;
    mine = (const KSDATARANGE_AUDIO *)MyDataRange;

    minBits = (client->MinimumBitsPerSample > mine->MinimumBitsPerSample)
                  ? client->MinimumBitsPerSample : mine->MinimumBitsPerSample;
    maxBits = (client->MaximumBitsPerSample < mine->MaximumBitsPerSample)
                  ? client->MaximumBitsPerSample : mine->MaximumBitsPerSample;
    minRate = (client->MinimumSampleFrequency > mine->MinimumSampleFrequency)
                  ? client->MinimumSampleFrequency : mine->MinimumSampleFrequency;
    maxRate = (client->MaximumSampleFrequency < mine->MaximumSampleFrequency)
                  ? client->MaximumSampleFrequency : mine->MaximumSampleFrequency;
    maxChannels = (client->MaximumChannels < mine->MaximumChannels)
                      ? client->MaximumChannels : mine->MaximumChannels;

    if (minBits > maxBits || minRate > maxRate || maxChannels < 2)
    {
        return STATUS_NO_MATCH;
    }

    requiredSize = sizeof(KSDATAFORMAT_WAVEFORMATEXTENSIBLE);

    /* Pick the highest-quality exact format from Tables.h that lies within
     * both ranges: highest sample rate first, then highest bit depth.  The
     * endpoint's formats are exact entries, so this is also the format the
     * class handler and Sound settings will present. */
    for (i = 0; i < EAD_WAVE_FORMAT_COUNT; i++)
    {
        const WAVEFORMATEX *wf = &g_EadWaveFormats[i].WaveFormatExt.Format;
        ULONG rate = wf->nSamplesPerSec;
        ULONG bits = wf->wBitsPerSample;

        if (wf->nChannels < 2 || wf->nChannels > maxChannels ||
            bits < minBits || bits > maxBits ||
            rate < minRate || rate > maxRate)
        {
            continue;
        }
        if (!found || rate > bestRate || (rate == bestRate && bits > bestBits))
        {
            found = TRUE;
            best = i;
            bestRate = rate;
            bestBits = bits;
        }
    }

    if (!found)
    {
        return STATUS_NO_MATCH;
    }

    if (OutputBufferLength == 0)
    {
        *ResultantFormatLength = requiredSize;
        return STATUS_BUFFER_OVERFLOW;
    }
    if (OutputBufferLength < requiredSize)
    {
        *ResultantFormatLength = requiredSize;
        return STATUS_BUFFER_TOO_SMALL;
    }
    if (ResultantFormat == NULL)
    {
        return STATUS_INVALID_PARAMETER;
    }

    RtlCopyMemory(ResultantFormat, &g_EadWaveFormats[best], requiredSize);
    *ResultantFormatLength = requiredSize;
    return STATUS_SUCCESS;
}

STDMETHODIMP_(NTSTATUS) CMiniportWaveRT::NewStream
(
    _Out_ PMINIPORTWAVERTSTREAM * OutStream,
    _In_  PPORTWAVERTSTREAM       PortStream,
    _In_  ULONG                   Pin,
    _In_  BOOLEAN                 Capture,
    _In_  PKSDATAFORMAT           DataFormat
)
{
    PAGED_CODE();

    NTSTATUS                ntStatus;
    PCMiniportWaveRTStream  stream = NULL;

    ASSERT(OutStream);
    ASSERT(DataFormat);

    *OutStream = NULL;

    ntStatus = ValidateStreamCreate(Pin, Capture);

    if (NT_SUCCESS(ntStatus))
    {
        ntStatus = IsFormatSupported(Pin, Capture, DataFormat);
    }

    if (NT_SUCCESS(ntStatus))
    {
        stream = new (POOL_FLAG_NON_PAGED, EAD_POOLTAG) CMiniportWaveRTStream(NULL);
        if (stream == NULL)
        {
            ntStatus = STATUS_INSUFFICIENT_RESOURCES;
        }
        else
        {
            stream->AddRef();
            ntStatus = stream->Init(this, PortStream, Pin, Capture, DataFormat);
        }
    }

    if (NT_SUCCESS(ntStatus))
    {
        *OutStream = PMINIPORTWAVERTSTREAM(stream);
        (*OutStream)->AddRef();
    }

    if (stream != NULL)
    {
        stream->Release();
    }

    return ntStatus;
}

STDMETHODIMP_(NTSTATUS) CMiniportWaveRT::GetDeviceDescription
(
    _Out_ PDEVICE_DESCRIPTION DeviceDescription
)
{
    PAGED_CODE();
    ASSERT(DeviceDescription);

    /* There is no DMA engine.  PortCls still wants a well-formed
     * description; report a conventional scatter/gather master and let the
     * buffer allocation path be the IPortWaveRTStream services. */
    RtlZeroMemory(DeviceDescription, sizeof(DEVICE_DESCRIPTION));

    DeviceDescription->Master = TRUE;
    DeviceDescription->ScatterGather = TRUE;
    DeviceDescription->Dma32BitAddresses = TRUE;
    DeviceDescription->InterfaceType = PCIBus;
    DeviceDescription->MaximumLength = 0xFFFFFFFF;

    return STATUS_SUCCESS;
}

#pragma code_seg()

STDMETHODIMP_(NTSTATUS) CMiniportWaveRT::NonDelegatingQueryInterface
(
    _In_          REFIID  Interface,
    _COM_Outptr_  PVOID * Object
)
{
    ASSERT(Object);

    if (IsEqualGUIDAligned(Interface, IID_IUnknown) ||
        IsEqualGUIDAligned(Interface, EAD_IID_KernelIUnknown) ||
        IsEqualGUIDAligned(Interface, IID_IMiniport) ||
        IsEqualGUIDAligned(Interface, IID_IMiniportWaveRT))
    {
        *Object = PVOID(PMINIPORTWAVERT(this));
    }
    else
    {
        *Object = NULL;
    }

    if (*Object != NULL)
    {
        ((PUNKNOWN)(*Object))->AddRef();
    }

    return (*Object != NULL) ? STATUS_SUCCESS : STATUS_INVALID_PARAMETER;
}

/*=============================================================================
 * Factory
 *===========================================================================*/

NTSTATUS CreateMiniportWaveRT(_Out_ PUNKNOWN *Unknown, _In_ PUNKNOWN AdapterCommon)
{
    PAGED_CODE();

    if (Unknown == NULL || AdapterCommon == NULL)
    {
        return STATUS_INVALID_PARAMETER;
    }

    CMiniportWaveRT *miniport = new (POOL_FLAG_NON_PAGED, EAD_POOLTAG) CMiniportWaveRT(NULL);
    if (miniport == NULL)
    {
        return STATUS_INSUFFICIENT_RESOURCES;
    }

    miniport->AddRef();     /* the reference returned to the caller */
    *Unknown = PUNKNOWN(PMINIPORTWAVERT(miniport));

    return STATUS_SUCCESS;
}
