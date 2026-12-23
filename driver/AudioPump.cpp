/*=============================================================================
 * AudioPump.cpp — WaveRT render buffer -> SBC / LDAC / LHDC V5 -> AVDTP media packets.
 *===========================================================================*/

#include "AudioPump.h"
#include "Adapter.h"
#include "A2dpSession.h"
#include "BthDiag.h"
#include "MiniportWaveRT.h"

/* Declared in ntifs.h (which cannot be mixed with ntddk.h in this TU); the
 * kernel exports it for waiting on a raw thread handle. */
extern "C" NTSYSAPI NTSTATUS NTAPI ZwWaitForSingleObject(
    _In_ HANDLE Handle, _In_ BOOLEAN Alertable,
    _In_opt_ PLARGE_INTEGER Timeout);

/* 1 ms between checks.  The SBC frame period is ~2.9 ms at 44.1 kHz with 16
 * blocks x 8 subbands, so one frame is encoded within a millisecond of the
 * position that made it available.  A poll costs far less than a timer per
 * frame, and keeps all the work on a PASSIVE thread where BRB submission and
 * floating point are both legal. */
static const LONGLONG kEadPumpTick = 10000LL;        /* 100 ns units */

/* Re-attempt interval for a configuration that is not available yet (the
 * AVDTP session may still be negotiating when the client opens the stream). */
static const LONGLONG kEadConfigDataRetryTicks = 2000000LL;  /* 200 ms */

/* Non-paged pool tag for the LHDC V5 encoder context ('lDhE'). */
#define EAD_LHDC_POOLTAG    'lDhE'

static void EadPcmToLhdc(const uint8_t *Src, uint8_t *Dst, ULONG Samples,
                         ULONG SrcBits, ULONG DstBits);

/* LHDC V5 capability helpers.  The negotiated bitrate_and_depth byte uses
 * the same min/max codes as the AVDTP capability element. */
static ULONG EadLhdcMinBitrateKbps(uint8_t BitrateAndDepth)
{
    switch (BitrateAndDepth & AVDTP_LHDC_MIN_BITRATE_MASK) {
    case AVDTP_LHDC_MIN_BITRATE_64K:  return 64u;
    case AVDTP_LHDC_MIN_BITRATE_160K: return 160u;
    case AVDTP_LHDC_MIN_BITRATE_256K: return 256u;
    case AVDTP_LHDC_MIN_BITRATE_400K: return 400u;
    default:                          return 0u;
    }
}

static ULONG EadLhdcMaxBitrateKbps(uint8_t BitrateAndDepth)
{
    switch (BitrateAndDepth & AVDTP_LHDC_MAX_BITRATE_MASK) {
    case AVDTP_LHDC_MAX_BITRATE_400K:  return 400u;
    case AVDTP_LHDC_MAX_BITRATE_500K:  return 500u;
    case AVDTP_LHDC_MAX_BITRATE_900K:  return 900u;
    case AVDTP_LHDC_MAX_BITRATE_1000K: return 1000u;
    default:                           return 0u;
    }
}

/* Encoder bitrate-table index bounds for a negotiated kbps range. */
static ULONG EadLhdcMinIndex(ULONG Rate, ULONG Kbps)
{
    if (Kbps <= 64u) {
        return LHDC_QUALITY_LOW0;
    }
    if (Kbps <= 160u) {
        return LHDC_QUALITY_LOW1;
    }
    if (Kbps <= 256u) {
        /* 44.1 kHz table has LOW3=240 and LOW4=320; 48/96 kHz has LOW3=256. */
        return (Rate == 44100u) ? LHDC_QUALITY_LOW4 : LHDC_QUALITY_LOW3;
    }
    return LHDC_QUALITY_LOW;    /* 400 kbps */
}

static ULONG EadLhdcMaxIndex(ULONG Kbps)
{
    if (Kbps >= 1000u) {
        return LHDC_QUALITY_HIGH1;
    }
    if (Kbps >= 900u) {
        return LHDC_QUALITY_HIGH;
    }
    if (Kbps >= 500u) {
        return LHDC_QUALITY_MID;
    }
    return LHDC_QUALITY_LOW;
}

static ULONG EadLhdcModeToIndex(ULONG Mode)
{
    switch (Mode) {
    case EAD_LHDC_QUALITY_400:  return LHDC_QUALITY_LOW;
    case EAD_LHDC_QUALITY_500:  return LHDC_QUALITY_MID;
    case EAD_LHDC_QUALITY_900:  return LHDC_QUALITY_HIGH;
    case EAD_LHDC_QUALITY_1000: return LHDC_QUALITY_HIGH1;
    default:                    return LHDC_QUALITY_AUTO;
    }
}

static ULONG EadLhdcIndexToMode(ULONG Index)
{
    switch (Index) {
    case LHDC_QUALITY_LOW:   return EAD_LHDC_QUALITY_400;
    case LHDC_QUALITY_MID:   return EAD_LHDC_QUALITY_500;
    case LHDC_QUALITY_HIGH:  return EAD_LHDC_QUALITY_900;
    case LHDC_QUALITY_HIGH1: return EAD_LHDC_QUALITY_1000;
    default:                 return EAD_LHDC_QUALITY_AUTO;
    }
}

static ULONG EadLhdcKbpsToMode(ULONG Kbps)
{
    if (Kbps >= 1000u) {
        return EAD_LHDC_QUALITY_1000;
    }
    if (Kbps >= 900u) {
        return EAD_LHDC_QUALITY_900;
    }
    if (Kbps >= 500u) {
        return EAD_LHDC_QUALITY_500;
    }
    return EAD_LHDC_QUALITY_400;
}

CAudioPump::CAudioPump()
{

    m_Stream = NULL;
    m_AdapterCommon = NULL;
    RtlZeroMemory(&m_Format, sizeof(m_Format));
    m_Buffer = NULL;
    m_BufferSize = 0;
    m_Encoded = 0;
    KeInitializeEvent(&m_StopEvent, NotificationEvent, FALSE);
    KeInitializeEvent(&m_WakeEvent, SynchronizationEvent, FALSE);
    m_Thread = NULL;
    m_StopFlag = 0;
    KeInitializeSpinLock(&m_TxLock);
    KeInitializeEvent(&m_TxEvent, NotificationEvent, FALSE);
    m_TxThread = NULL;
    m_TxStopFlag = 0;
    m_TxHead = 0;
    m_TxCount = 0;
    m_TxWinMaxUs = 0;
    m_TxWinSumUs = 0;
    m_TxWinCount = 0;
    m_TxWinMaxDepth = 0;
    m_TxFifoMaxDepth = 0;
    RtlZeroMemory(m_TxData, sizeof(m_TxData));
    RtlZeroMemory(m_TxLen, sizeof(m_TxLen));
    m_pWakeTimer = NULL;
    RtlZeroMemory(&m_Encoder, sizeof(m_Encoder));
    RtlZeroMemory(&m_Media, sizeof(m_Media));
    m_EncoderReady = FALSE;
    m_FrameBytes = 0;
    m_FrameSamples = 0;
    m_StreamSamplesPerFrame = 0;
    m_ResampleFactor = 1;
    m_Codec = 0;
    m_SbcFramesPerPacket = 1;
    m_SbcPending = 0;
    m_SbcPendingLen = 0;
    RtlZeroMemory(m_SbcJoin, sizeof(m_SbcJoin));
    m_ConfigSerial = 0;
    m_Ldac = NULL;
    m_LdacSamplesPerFrame = 0;
    m_LdacBitrate = 0;
    m_LdacEqmid = 0;
    m_ConfiguredRate = 0;
    m_ConfiguredChannels = 0;
    m_ConfiguredBits = 0;
    m_BitrateKbps = 0;
    m_LdacAbr = FALSE;
    m_AbrHealthyWindows = 0;
    m_AbrWarmup = 0;
    m_AbrLastFailed = 0;
    m_AbrLastResyncs = 0;
    m_LdacAbrSticky = FALSE;
    RtlZeroMemory(m_LdacStream, sizeof(m_LdacStream));
    m_LhdcMem = NULL;
    m_Lhdc = NULL;
    m_LhdcQuality = 0;
    m_LhdcAuto = FALSE;
    m_LhdcAbrIndex = 0;
    m_LhdcAbrHealthy = 0;
    m_LhdcAbrWarmup = 0;
    m_LhdcAbrLastFailed = 0;
    m_LhdcAbrLastResyncs = 0;
    m_LhdcAbrSticky = FALSE;
    m_LhdcMinIndex = 0;
    m_LhdcMaxIndex = 0;
    m_LhdcInputBits = 0;
    m_LhdcFrameBytes = 0;
    RtlZeroMemory(m_LhdcPcm, sizeof(m_LhdcPcm));
    RtlZeroMemory(m_LhdcStream, sizeof(m_LhdcStream));
    RtlZeroMemory(m_Pcm16, sizeof(m_Pcm16));
    m_LastConfigTry.QuadPart = 0;
    (void)KeQueryPerformanceCounter(&m_PerfFrequency);
    m_Frames = 0;
    m_Sent = 0;
    m_Failed = 0;
    m_LastReport = 0;
    m_MaxLevel = 0;
    m_LastCfgStatus = (NTSTATUS)0x7FFFFFFF;    /* forces the first record */
    m_LastCfgStream = 0;
    m_LastCfgEncoder = 0;
    m_NonSilent = 0;
    m_Dumped = 0;
    m_PumpOff = 0;
    m_ZeroAudio = 0;
    m_BadCrc = 0;
    m_RateWindowStart.QuadPart = 0;
    m_RateFramesStart = 0;
    m_MaxLagMs = 0;
    m_Resyncs = 0;
    m_SendMaxUs = 0;
    m_SendSumUs = 0;
    m_SendCount = 0;
    m_Wakes = 0;
    m_WakesAtReport = 0;
    m_StatFramesPerSec = 0;
    m_StatMaxLagMs = 0;
    m_StatSendMaxUs = 0;
    m_StatSendAvgUs = 0;
    m_StatWakesPerSec = 0;
    RtlZeroMemory(m_Pcm, sizeof(m_Pcm));
    RtlZeroMemory(m_Packets, sizeof(m_Packets));
}

CAudioPump::~CAudioPump()
{

    Stop();

    /* The thread is gone; wait out any callback still in flight before the
     * object disappears. */
    if (m_pWakeTimer != NULL)
    {
        ExDeleteTimer(m_pWakeTimer, TRUE, TRUE, NULL);
        m_pWakeTimer = NULL;
    }

    if (m_Ldac != NULL)
    {
        ldacBT_close_handle(m_Ldac);
        ldacBT_free_handle(m_Ldac);
        m_Ldac = NULL;
    }
    ReleaseLhdc();
}

void CAudioPump::ReleaseLhdc()
{
    m_Lhdc = NULL;
    if (m_LhdcMem != NULL) {
        ExFreePoolWithTag(m_LhdcMem, EAD_LHDC_POOLTAG);
        m_LhdcMem = NULL;
    }
    m_LhdcQuality = 0;
    m_LhdcAuto = FALSE;
    m_LhdcAbrIndex = 0;
    m_LhdcAbrHealthy = 0;
    m_LhdcAbrWarmup = 0;
    m_LhdcAbrLastFailed = 0;
    m_LhdcAbrLastResyncs = 0;
    m_LhdcAbrSticky = FALSE;
    m_LhdcMinIndex = 0;
    m_LhdcMaxIndex = 0;
    m_LhdcInputBits = 0;
    m_LhdcFrameBytes = 0;
}

NTSTATUS CAudioPump::Initialize(_In_ CMiniportWaveRTStream *Stream,
                                _In_ PUNKNOWN AdapterCommon,
                                _In_ const WAVEFORMATEX *Format)
{
    if (Stream == NULL || AdapterCommon == NULL || Format == NULL) {
        return STATUS_INVALID_PARAMETER;
    }
    m_Stream = Stream;
    m_AdapterCommon = static_cast<CAdapterCommon *>(AdapterCommon);
    RtlCopyMemory(&m_Format, Format, sizeof(WAVEFORMATEX));    return STATUS_SUCCESS;
}

void CAudioPump::SetBuffer(_In_opt_ PVOID MappedBase, _In_ ULONG Size)
{
    m_Buffer = MappedBase;
    m_BufferSize = (MappedBase != NULL) ? Size : 0;
    if (MappedBase == NULL) {
        m_Encoded = 0;
    }
}

NTSTATUS CAudioPump::Start()
{
    NTSTATUS    status;
    HANDLE      threadHandle = NULL;

    if (m_Thread != NULL) {
        return STATUS_SUCCESS;
    }
    if (m_Stream == NULL || m_AdapterCommon == NULL) {
        EadDiagPumpStart(STATUS_INVALID_DEVICE_STATE);
        return STATUS_INVALID_DEVICE_STATE;
    }

    m_MaxLevel = 0;    /* level window is per RUN */
    m_SbcPending = 0;
    m_SbcPendingLen = 0;
    m_TestTone = EadDiagTestToneRequested();
    EadDiagPumpTone(m_TestTone ? 1u : 0u);
    m_ToneCounter = 0;
    m_Dumped = 0;
    m_PumpOff = EadDiagPumpOffRequested() ? 1u : 0u;
    m_ZeroAudio = EadDiagZeroAudioRequested() ? 1u : 0u;
    m_BadCrc = EadDiagBadCrcRequested() ? 1u : 0u;
    InterlockedExchange(&m_StopFlag, 0);
    KeClearEvent(&m_StopEvent);
    KeClearEvent(&m_WakeEvent);
    InterlockedExchange(&m_TxStopFlag, 0);
    KeClearEvent(&m_TxEvent);
    m_TxHead = 0;
    m_TxCount = 0;
    m_TxWinMaxUs = 0;
    m_TxWinSumUs = 0;
    m_TxWinCount = 0;
    m_TxWinMaxDepth = 0;
    m_TxFifoMaxDepth = 0;

    if (m_pWakeTimer == NULL)
    {
        m_pWakeTimer = ExAllocateTimer(WakeTimerCallback, this,
                                       EX_TIMER_HIGH_RESOLUTION);
    }

    /* The sender runs before the pump so packets enqueued on the first tick
     * have a consumer. */
    status = StartTxThread();
    if (!NT_SUCCESS(status)) {
        EadDiagPumpStart(status);
        PublishStatus();
        return status;
    }

    status = PsCreateSystemThread(&threadHandle,
                                  THREAD_ALL_ACCESS,
                                  NULL,
                                  NULL,
                                  NULL,
                                  ThreadEntry,
                                  this);
    EadDiagPumpStart(status);
    if (!NT_SUCCESS(status)) {
        StopTxThread();
        return status;
    }

    status = ObReferenceObjectByHandle(threadHandle, THREAD_ALL_ACCESS, NULL,
                                       KernelMode, (PVOID *)&m_Thread, NULL);
    if (!NT_SUCCESS(status)) {
        /* The thread is already running and holds a pointer to this pump.
         * We could not reference it, but we still hold the raw thread handle:
         * signal stop, wait for the thread to exit, and only then return
         * failure.  Otherwise the caller could free this object while the
         * thread is still executing in Run(). */
        m_Thread = NULL;
        InterlockedExchange(&m_StopFlag, 1);
        KeSetEvent(&m_StopEvent, IO_NO_INCREMENT, FALSE);
        KeSetEvent(&m_WakeEvent, IO_NO_INCREMENT, FALSE);
        (void)ZwWaitForSingleObject(threadHandle, FALSE, NULL);
        ZwClose(threadHandle);
        InterlockedExchange(&m_StopFlag, 0);
        KeClearEvent(&m_StopEvent);
        KeClearEvent(&m_WakeEvent);
        StopTxThread();
        EadDiagPumpStart(status);
        PublishStatus();
        return status;
    }
    ZwClose(threadHandle);

    /* Arm the 1 ms high-resolution wake.  Period is in 100 ns units; negative
     * due time = relative.  The thread is already waiting on m_WakeEvent. */
    if (m_pWakeTimer != NULL)
    {
        (void)ExSetTimer(m_pWakeTimer, -kEadPumpTick, kEadPumpTick, NULL);
    }

    /* Review R5: a stream is now being played.  The AVDTP session only opens
     * (and keeps) a stream while this demand is set; it closes it after the
     * idle timeout once Stop() clears the demand. */
    {
        CA2dpSession *session = m_AdapterCommon->GetBluetoothSession();

        if (session != NULL) {
            /* Tell the session which PCM format the engine opened the pin
             * with before waking it, so negotiation matches the stream. */
            session->SetStreamFormat(m_Format.nSamplesPerSec,
                                     m_Format.nChannels,
                                     m_Format.wBitsPerSample);
            session->SetAudioActive(TRUE);
        }
    }
    PublishStatus();
    return STATUS_SUCCESS;
}

void CAudioPump::Stop()
{
    CA2dpSession *session;
    LARGE_INTEGER timeout;
    NTSTATUS status;

    if (m_Thread == NULL && m_TxThread == NULL) {
        return;
    }

    if (m_Thread != NULL) {
        InterlockedExchange(&m_StopFlag, 1);
        KeSetEvent(&m_StopEvent, IO_NO_INCREMENT, FALSE);
        if (m_pWakeTimer != NULL)
        {
            (void)ExCancelTimer(m_pWakeTimer, NULL);
        }

        /* The thread may be waiting on a BRB that the link is not completing.
         * Give it a second to notice the stop on its own; if it is still
         * there, cancel the outstanding media BRBs and wait for the
         * cancellation to be delivered.  Submission is re-armed afterwards
         * so a later negotiation is not cancelled on sight. */
        timeout.QuadPart = -10000000LL;     /* 1 s */
        status = KeWaitForSingleObject(m_Thread, Executive, KernelMode, FALSE, &timeout);

        if (status == STATUS_TIMEOUT) {
            session = (m_AdapterCommon != NULL)
                          ? m_AdapterCommon->GetBluetoothSession()
                          : NULL;
            if (session != NULL) {
                session->CancelPendingMediaIo();
            }
            KeWaitForSingleObject(m_Thread, Executive, KernelMode, FALSE, NULL);
            if (session != NULL) {
                session->ClearCancelPendingMediaIo();
            }
        }

        /* Final counter snapshot: "how far did the pump get before the
         * stream stopped" is the question a silent test asks. */
        if (m_Frames != m_LastReport) {
            EadDiagPumpCounters(m_Frames, m_Sent, m_Failed, m_MaxLevel,
                                m_NonSilent);
            m_LastReport = m_Frames;
        }
    }

    /* Stop the transmit thread after the producer is gone, so it neither
     * waits on a slow media BRB while the session is being torn down nor
     * leaves queued packets behind a freed pump. */
    StopTxThread();

    /* Review R5: audio stopped; the session closes the stream after its idle
     * timeout unless Start() raises the demand again first. */
    if (m_AdapterCommon != NULL) {
        CA2dpSession *activeSession = m_AdapterCommon->GetBluetoothSession();

        if (activeSession != NULL) {
            activeSession->SetAudioActive(FALSE);
        }
    }

    if (m_Thread != NULL) {
        ObDereferenceObject(m_Thread);
        m_Thread = NULL;
    }
    m_SbcPending = 0;
    m_SbcPendingLen = 0;
    if (m_Codec == EAD_PUMP_CODEC_LHDC) {
        /* Drop the encoder queue and context on a stop; the next start
         * reconfigures immediately instead of flushing stale frames. */
        ReleaseLhdc();
        m_EncoderReady = FALSE;
        m_LastConfigTry.QuadPart = 0;
    }
    PublishStatus();
}

/*=============================================================================
 * Thread
 *===========================================================================*/

_Function_class_(KSTART_ROUTINE)
void CAudioPump::ThreadEntry(_In_ PVOID Context)
{
    CAudioPump *pump = (CAudioPump *)Context;

    if (pump != NULL) {
        pump->Run();
    }
    PsTerminateSystemThread(STATUS_SUCCESS);
}

_Function_class_(KSTART_ROUTINE)
void CAudioPump::TxThreadEntry(_In_ PVOID Context)
{
    CAudioPump *pump = (CAudioPump *)Context;

    if (pump != NULL) {
        pump->TxRun();
    }
    PsTerminateSystemThread(STATUS_SUCCESS);
}

NTSTATUS CAudioPump::StartTxThread()
{
    NTSTATUS status;
    HANDLE threadHandle = NULL;

    if (m_TxThread != NULL) {
        return STATUS_SUCCESS;
    }
    InterlockedExchange(&m_TxStopFlag, 0);
    KeClearEvent(&m_TxEvent);
    m_TxHead = 0;
    m_TxCount = 0;

    status = PsCreateSystemThread(&threadHandle,
                                  THREAD_ALL_ACCESS,
                                  NULL,
                                  NULL,
                                  NULL,
                                  TxThreadEntry,
                                  this);
    if (!NT_SUCCESS(status)) {
        return status;
    }

    status = ObReferenceObjectByHandle(threadHandle, THREAD_ALL_ACCESS, NULL,
                                       KernelMode, (PVOID *)&m_TxThread, NULL);
    if (!NT_SUCCESS(status)) {
        m_TxThread = NULL;
        InterlockedExchange(&m_TxStopFlag, 1);
        KeSetEvent(&m_TxEvent, IO_NO_INCREMENT, FALSE);
        (void)ZwWaitForSingleObject(threadHandle, FALSE, NULL);
        ZwClose(threadHandle);
        InterlockedExchange(&m_TxStopFlag, 0);
        KeClearEvent(&m_TxEvent);
        return status;
    }
    ZwClose(threadHandle);
    return STATUS_SUCCESS;
}

void CAudioPump::StopTxThread()
{
    CA2dpSession *session;
    LARGE_INTEGER timeout;
    KIRQL oldIrql;

    if (m_TxThread == NULL) {
        return;
    }

    InterlockedExchange(&m_TxStopFlag, 1);
    KeSetEvent(&m_TxEvent, IO_NO_INCREMENT, FALSE);

    /* A send can block up to the 200 ms BRB timeout; if the link is dead,
     * cancel outstanding media BRBs after a second so removal cannot hang. */
    timeout.QuadPart = -10000000LL;     /* 1 s */
    if (KeWaitForSingleObject(m_TxThread, Executive, KernelMode, FALSE,
                              &timeout) == STATUS_TIMEOUT) {
        session = (m_AdapterCommon != NULL)
                      ? m_AdapterCommon->GetBluetoothSession()
                      : NULL;
        if (session != NULL) {
            session->CancelPendingMediaIo();
        }
        KeWaitForSingleObject(m_TxThread, Executive, KernelMode, FALSE, NULL);
        if (session != NULL) {
            session->ClearCancelPendingMediaIo();
        }
    }

    ObDereferenceObject(m_TxThread);
    m_TxThread = NULL;

    KeAcquireSpinLock(&m_TxLock, &oldIrql);
    m_TxHead = 0;
    m_TxCount = 0;
    m_TxWinMaxUs = 0;
    m_TxWinSumUs = 0;
    m_TxWinCount = 0;
    m_TxWinMaxDepth = 0;
    m_TxFifoMaxDepth = 0;
    KeReleaseSpinLock(&m_TxLock, oldIrql);
    InterlockedExchange(&m_TxStopFlag, 0);
    KeClearEvent(&m_TxEvent);
}

void CAudioPump::TxRun()
{
    for (;;) {
        uint8_t data[EAD_TX_SLOT_BYTES];
        ULONG length = 0;
        CA2dpSession *session;
        LARGE_INTEGER sendStart;
        LARGE_INTEGER sendEnd;
        ULONGLONG elapsedUs;
        NTSTATUS sendStatus;
        KIRQL oldIrql;

        KeAcquireSpinLock(&m_TxLock, &oldIrql);
        if (m_TxStopFlag != 0) {
            KeReleaseSpinLock(&m_TxLock, oldIrql);
            break;
        }
        if (m_TxCount == 0) {
            KeClearEvent(&m_TxEvent);
            KeReleaseSpinLock(&m_TxLock, oldIrql);
            (void)KeWaitForSingleObject(&m_TxEvent, Executive, KernelMode,
                                        FALSE, NULL);
            continue;
        }
        length = m_TxLen[m_TxHead];
        RtlCopyMemory(data, m_TxData[m_TxHead], length);
        m_TxHead = (m_TxHead + 1u) % EAD_TX_QUEUE_DEPTH;
        m_TxCount--;
        KeReleaseSpinLock(&m_TxLock, oldIrql);

        session = (m_AdapterCommon != NULL)
                      ? m_AdapterCommon->GetBluetoothSession()
                      : NULL;
        sendStart = KeQueryPerformanceCounter(NULL);
        sendStatus = (session != NULL)
                         ? session->SendMedia(data, length)
                         : STATUS_DEVICE_NOT_READY;
        sendEnd = KeQueryPerformanceCounter(NULL);

        elapsedUs = EadQpcDeltaTo100ns(
                        sendEnd.QuadPart - sendStart.QuadPart,
                        m_PerfFrequency.QuadPart) / 10u;
        KeAcquireSpinLock(&m_TxLock, &oldIrql);
        if (elapsedUs > m_TxWinMaxUs) {
            m_TxWinMaxUs = (ULONG)elapsedUs;
        }
        m_TxWinSumUs += (ULONG)elapsedUs;
        m_TxWinCount++;
        if (NT_SUCCESS(sendStatus)) {
            m_Sent++;
        } else {
            m_Failed++;
        }
        KeReleaseSpinLock(&m_TxLock, oldIrql);
    }
}

/* High-resolution timer callback (DISPATCH_LEVEL): wakes the pump thread.
 * The event's signal is consumed by the wait, so a wake that arrives while
 * the thread is busy collapses into one pending wake rather than queueing. */
_Function_class_(EXT_CALLBACK)
void CAudioPump::WakeTimerCallback(_In_ PEX_TIMER Timer, _In_opt_ PVOID Context)
{
    CAudioPump *pump = (CAudioPump *)Context;

    UNREFERENCED_PARAMETER(Timer);

    if (pump != NULL) {
        KeSetEvent(&pump->m_WakeEvent, IO_NO_INCREMENT, FALSE);
    }
}

void CAudioPump::Run()
{
    for (;;) {
        NTSTATUS status;

        if (m_StopFlag != 0) {
            break;
        }

        if (m_pWakeTimer != NULL) {
            /* Wait for either the stop request or the 1 ms wake timer.  The
             * high-resolution timer is what bounds the loop's granularity; a
             * plain KeWaitForSingleObject timeout rounds up to the system tick
             * (15.6 ms) and made the pump send bursts of 5 frames separated by
             * long gaps. */
            PVOID objects[2];

            objects[0] = &m_StopEvent;
            objects[1] = &m_WakeEvent;
            status = KeWaitForMultipleObjects(2, objects, WaitAny, Executive,
                                              KernelMode, FALSE, NULL, NULL);
            if (m_StopFlag != 0 || status == STATUS_WAIT_0) {
                break;
            }
        } else {
            LARGE_INTEGER timeout;

            timeout.QuadPart = -kEadPumpTick;
            status = KeWaitForSingleObject(&m_StopEvent, Executive, KernelMode,
                                           FALSE, &timeout);
            if (m_StopFlag != 0 || status == STATUS_WAIT_0) {
                break;
            }
        }

        m_Wakes++;
        PumpOnce();
    }
}

/*=============================================================================
 * Configuration
 *===========================================================================*/

static ULONG EadSbcRate(uint8_t sampling_freq)
{
    switch (sampling_freq) {
    case SBC_SF_16000: return 16000;
    case SBC_SF_32000: return 32000;
    case SBC_SF_44100: return 44100;
    case SBC_SF_48000: return 48000;
    default:           return 0;
    }
}

/* AVDTP capability masks (one bit each) -> the encoder's frame-header codes.
 * Returns FALSE for anything that is not exactly one supported value. */
static BOOLEAN EadMapSbcConfig(const avdtp_sbc_caps_t *caps, sbc_config_t *cfg)
{
    if (caps == NULL || cfg == NULL) {
        return FALSE;
    }
    RtlZeroMemory(cfg, sizeof(*cfg));

    switch (caps->sampling_freq) {
    case AVDTP_SBC_SF_16000: cfg->sampling_freq = SBC_SF_16000; break;
    case AVDTP_SBC_SF_32000: cfg->sampling_freq = SBC_SF_32000; break;
    case AVDTP_SBC_SF_44100: cfg->sampling_freq = SBC_SF_44100; break;
    case AVDTP_SBC_SF_48000: cfg->sampling_freq = SBC_SF_48000; break;
    default: return FALSE;
    }
    switch (caps->channel_mode) {
    case AVDTP_SBC_CM_MONO:          cfg->channel_mode = SBC_CM_MONO; break;
    case AVDTP_SBC_CM_DUAL_CHANNEL:  cfg->channel_mode = SBC_CM_DUAL_CHANNEL; break;
    case AVDTP_SBC_CM_STEREO:        cfg->channel_mode = SBC_CM_STEREO; break;
    case AVDTP_SBC_CM_JOINT_STEREO:  cfg->channel_mode = SBC_CM_JOINT_STEREO; break;
    default: return FALSE;
    }
    switch (caps->block_length) {
    case AVDTP_SBC_BL_4:  cfg->block_length = SBC_BLOCKS_4; break;
    case AVDTP_SBC_BL_8:  cfg->block_length = SBC_BLOCKS_8; break;
    case AVDTP_SBC_BL_12: cfg->block_length = SBC_BLOCKS_12; break;
    case AVDTP_SBC_BL_16: cfg->block_length = SBC_BLOCKS_16; break;
    default: return FALSE;
    }
    switch (caps->subbands) {
    case AVDTP_SBC_SUBBANDS_4: cfg->subbands = SBC_SUBBANDS_4; break;
    case AVDTP_SBC_SUBBANDS_8: cfg->subbands = SBC_SUBBANDS_8; break;
    default: return FALSE;
    }
    switch (caps->allocation) {
    case AVDTP_SBC_ALLOC_LOUDNESS: cfg->allocation = SBC_ALLOC_LOUDNESS; break;
    case AVDTP_SBC_ALLOC_SNR:      cfg->allocation = SBC_ALLOC_SNR; break;
    default: return FALSE;
    }

    cfg->bitpool = caps->max_bitpool;
    return (cfg->bitpool != 0) ? TRUE : FALSE;
}

BOOLEAN CAudioPump::TryConfigure()
{
    CA2dpSession *session = NULL;
    EAD_SESSION_STATE state;
    const avdtp_sbc_caps_t *caps = NULL;
    sbc_config_t cfg;
    ULONG rate = 0;
    ULONG channels = 0;
    ULONG bitpool = 0;
    ULONG codec = 0;
    ULONG factor = 0;
    NTSTATUS status = STATUS_SUCCESS;
    BOOLEAN configured = FALSE;
    LARGE_INTEGER now;
    ULONG streamKey;
    ULONG encoderKey;

    RtlZeroMemory(&cfg, sizeof(cfg));
    RtlZeroMemory(&state, sizeof(state));

    if (m_AdapterCommon == NULL) {
        status = STATUS_DEVICE_NOT_READY;
        goto record;
    }

    now = KeQueryPerformanceCounter(NULL);
    if (m_LastConfigTry.QuadPart != 0 &&
        now.QuadPart - m_LastConfigTry.QuadPart < kEadConfigDataRetryTicks) {
        return FALSE;
    }
    m_LastConfigTry = now;

    session = m_AdapterCommon->GetBluetoothSession();
    if (session == NULL) {
        status = STATUS_DEVICE_NOT_READY;
        goto record;
    }
    session->GetState(&state);
    if (!state.Streaming) {
        status = STATUS_DEVICE_NOT_READY;
        goto record;
    }

    /* Reconfiguration always starts from a clean LHDC context; the other
     * codecs do not own one. */
    ReleaseLhdc();

    codec = (ULONG)state.Codec;

    if (codec == EAD_CODEC_LDAC) {
        const avdtp_ldac_caps_t *ldac = &state.LdacConfig;
        ULONG eqmode = EadDiagLdacEqmidRequested();
        ULONG eqmid;
        BOOLEAN abr = FALSE;
        int   cm;
        int   rc;
        int   bitrate;
        LDACBT_SMPL_FMT_T fmt;
        KFLOATING_SAVE fpu;

        /* The -diag knob overrides the control-interface configuration when
         * it is set; otherwise use the app's LDAC quality choice.  3 means
         * ABR: start at SQ (660 kbps) and let AbrTick adapt SQ/HQ/MQ to link
         * health; HQ (990 kbps) saturates marginal links and causes audible
         * static, so it is only probed once the link proves healthy. */
        if (eqmode > 2u) {
            eqmode = (m_AdapterCommon != NULL)
                         ? m_AdapterCommon->GetLdacEqmid()
                         : (ULONG)EAD_LDAC_EQ_SQ;
        }
        if (eqmode == EAD_LDAC_EQ_ABR) {
            abr = TRUE;
            eqmid = EAD_LDAC_EQ_SQ;
        } else if (eqmode <= EAD_LDAC_EQ_MQ) {
            eqmid = eqmode;
        } else {
            eqmid = EAD_LDAC_EQ_HQ;
        }

        rate = avdtp_ldac_sf_hz(ldac->sampling_freq);
        /* At 96 kHz W820NB can get stuck decoding noise after a live LDAC
         * eqmid/frame-size switch.  ABR therefore stays at HQ and quality
         * changes are deferred to the next stream at >48 kHz. */
        if (abr && rate > 48000u) {
            eqmid = EAD_LDAC_EQ_HQ;
        }
        channels = avdtp_ldac_channels(ldac->channel_mode);
        bitpool = eqmid;    /* M2PumpConfig's low byte carries the EQMID */

        factor = EadDecimationFactor(m_Format.nSamplesPerSec, rate);
        if (rate == 0 || factor == 0 || channels != m_Format.nChannels) {
            status = STATUS_UNSUCCESSFUL;
            EadDiagLdac((ULONG)status, 0, eqmid);
            goto record;
        }
        switch (m_Format.wBitsPerSample) {
        case 16: fmt = LDACBT_SMPL_FMT_S16; break;
        case 24: fmt = LDACBT_SMPL_FMT_S24; break;
        case 32: fmt = LDACBT_SMPL_FMT_S32; break;
        default:
            status = STATUS_UNSUCCESSFUL;
            EadDiagLdac((ULONG)status, 0, eqmid);
            goto record;
        }
        if (ldac->channel_mode == AVDTP_LDAC_CM_STEREO) {
            cm = LDACBT_CHANNEL_MODE_STEREO;
        } else if (ldac->channel_mode == AVDTP_LDAC_CM_DUAL_CHANNEL) {
            cm = LDACBT_CHANNEL_MODE_DUAL_CHANNEL;
        } else {
            status = STATUS_NOT_SUPPORTED;
            EadDiagLdac((ULONG)status, 0, eqmid);
            goto record;
        }

        if (m_Ldac == NULL) {
            m_Ldac = ldacBT_get_handle();
        }
        if (m_Ldac == NULL) {
            status = STATUS_INSUFFICIENT_RESOURCES;
            EadDiagLdac((ULONG)status, 0, eqmid);
            goto record;
        }

        /* The encoder is floating point: the kernel requires the caller to
         * save and restore the FP state around its use. */
        if (!NT_SUCCESS(KeSaveFloatingPointState(&fpu))) {
            status = STATUS_UNSUCCESSFUL;
            EadDiagLdac((ULONG)status, 0, eqmid);
            goto record;
        }
        /* 679 is LDAC's documented minimum L2CAP MTU.  With it libldac batches
         * two 330-byte HQ frames into one LDAC stream at 44.1 kHz. */
        rc = ldacBT_init_handle_encode(m_Ldac, EAD_L2CAP_MTU_LDAC,
                                       (int)eqmid, cm, fmt, (int)rate);
        KeRestoreFloatingPointState(&fpu);
        if (rc != 0) {
            status = STATUS_UNSUCCESSFUL;
            EadDiagLdac((ULONG)status, 0, eqmid);
            EAD_DPF("AudioPump: ldacBT_init_handle_encode failed (err 0x%08X)\n",
                       (ULONG)ldacBT_get_error_code(m_Ldac));
            goto record;
        }

        bitrate = ldacBT_get_bitrate(m_Ldac);
        m_LdacEqmid = eqmid;
        m_LdacBitrate = (bitrate > 0) ? (ULONG)bitrate : 0;
        /* LDAC's own frame is 128 samples/ch at 44.1/48 kHz and 256 at
         * 88.2/96 kHz; libldac always takes 128 input samples per call. */
        m_LdacSamplesPerFrame = (rate >= 88200u) ? 256u : 128u;
        m_FrameSamples = LDACBT_ENC_LSU;
        m_ResampleFactor = factor;
        m_StreamSamplesPerFrame = m_FrameSamples * factor;
        m_FrameBytes = m_StreamSamplesPerFrame * m_Format.nBlockAlign;
        if (m_FrameBytes == 0 || m_FrameBytes > sizeof(m_Pcm) ||
            m_FrameSamples * channels * (m_Format.wBitsPerSample / 8u) >
                sizeof(m_Pcm)) {
            status = STATUS_INVALID_PARAMETER;
            EadDiagLdac((ULONG)status, 0, eqmid);
            goto record;
        }

        a2dp_media_init(&m_Media, EAD_L2CAP_MTU_LDAC, 96, 'ALT2',
                        (uint16_t)m_LdacSamplesPerFrame);
        /* Marker for the captured-packet record's M2Caps field. */
        m_CapsMasks = 0x4C440000u | ((ULONG)ldac->sampling_freq << 8) |
                      (ULONG)ldac->channel_mode;
        m_Codec = EAD_PUMP_CODEC_LDAC;
        m_ConfiguredRate = rate;
        m_ConfiguredChannels = channels;
        m_ConfiguredBits = m_Format.wBitsPerSample;
        m_BitrateKbps = m_LdacBitrate;
        m_SbcFramesPerPacket = 1;
        m_SbcPending = 0;
        m_SbcPendingLen = 0;
        m_LdacAbr = abr;
        m_LdacAbrSticky = FALSE;
        m_AbrHealthyWindows = 0;
        m_AbrWarmup = abr ? 2u : 0u;
        m_AbrLastFailed = m_Failed;
        m_AbrLastResyncs = m_Resyncs;
        m_ConfigSerial = state.ConfigSerial;
        m_EncoderReady = TRUE;
        configured = TRUE;
        EadDiagLdac((ULONG)STATUS_SUCCESS, m_LdacBitrate, eqmid);
        EAD_DPF("AudioPump: LDAC %u Hz, %u ch, %u bit, eqmid %u%s, %d kbps\n",
                   rate, channels, m_Format.wBitsPerSample, eqmid,
                   abr ? " (ABR)" : "", bitrate);
        goto record;
    }

    if (codec == EAD_CODEC_LHDC) {
        const avdtp_lhdc_caps_t *lhdc = &state.LhdcConfig;
        ULONG lhdcRate;
        ULONG depth;
        ULONG minKbps;
        ULONG maxKbps;
        ULONG minIdx;
        ULONG maxIdx;
        ULONG wantMode;
        ULONG wantIdx;
        ULONG newMode;
        ULONG inputBits;
        uint32_t block = 0;
        uint32_t kbps = 0;
        int32_t rc;
        size_t ctxSize;
        uint8_t *raw;
        uint8_t *aligned;
        uint32_t interval;
        KFLOATING_SAVE fpu;

        lhdcRate = avdtp_lhdc_sf_hz(lhdc->sampling_freq);
        depth = (ULONG)(lhdc->bitrate_and_depth & AVDTP_LHDC_DEPTH_MASK);

        if (lhdcRate != 44100u && lhdcRate != 48000u &&
            lhdcRate != 96000u && lhdcRate != 192000u) {
            status = STATUS_NOT_SUPPORTED;
            goto record;
        }
        factor = EadDecimationFactor(m_Format.nSamplesPerSec, lhdcRate);
        if (factor == 0 || m_Format.nChannels != 2 ||
            (m_Format.wBitsPerSample != 16 &&
             m_Format.wBitsPerSample != 24 &&
             m_Format.wBitsPerSample != 32)) {
            status = STATUS_UNSUCCESSFUL;
            goto record;
        }
        if (depth == AVDTP_LHDC_DEPTH_24) {
            inputBits = 24u;
        } else if (depth == AVDTP_LHDC_DEPTH_16) {
            inputBits = 16u;
        } else {
            status = STATUS_NOT_SUPPORTED;
            goto record;
        }

        minKbps = EadLhdcMinBitrateKbps(lhdc->bitrate_and_depth);
        maxKbps = EadLhdcMaxBitrateKbps(lhdc->bitrate_and_depth);
        if (minKbps == 0 || maxKbps == 0 || minKbps > maxKbps) {
            status = STATUS_NOT_SUPPORTED;
            goto record;
        }
        minIdx = EadLhdcMinIndex(lhdcRate, minKbps);
        maxIdx = EadLhdcMaxIndex(maxKbps);
        if (minIdx > maxIdx || maxIdx > LHDC_QUALITY_HIGH1) {
            status = STATUS_NOT_SUPPORTED;
            goto record;
        }

        wantMode = (m_AdapterCommon != NULL)
                       ? m_AdapterCommon->GetLhdcQuality()
                       : (ULONG)EAD_LHDC_QUALITY_AUTO;
        if (wantMode > EAD_LHDC_QUALITY_1000) {
            wantMode = EAD_LHDC_QUALITY_AUTO;
        }
        if (wantMode == EAD_LHDC_QUALITY_AUTO) {
            wantIdx = m_LhdcMaxIndex;
            /* 1000 kbps is beyond the headset's advertised range (OPPO
             * advertises 400) and saturates marginal links; start AUTO at
             * 900 so the link stays clean while ABR decides whether to probe
             * up. */
            if (wantIdx > LHDC_QUALITY_HIGH) {
                wantIdx = LHDC_QUALITY_HIGH;
            }
            if (wantIdx < LHDC_QUALITY_LOW) {
                wantIdx = LHDC_QUALITY_LOW;
            }
            newMode = EadLhdcIndexToMode(wantIdx);
        } else {
            wantIdx = EadLhdcModeToIndex(wantMode);
            if (wantIdx < minIdx) {
                wantIdx = minIdx;
            }
            if (wantIdx > maxIdx) {
                wantIdx = maxIdx;
            }
            newMode = EadLhdcIndexToMode(wantIdx);
        }

        ctxSize = lhdcv5_enc_context_size();
        if (ctxSize == 0 || ctxSize > (size_t)0x40000) {
            status = STATUS_INSUFFICIENT_RESOURCES;
            goto record;
        }
        raw = (uint8_t *)ExAllocatePool2(POOL_FLAG_NON_PAGED,
                                         ctxSize + 8u, EAD_LHDC_POOLTAG);
        if (raw == NULL) {
            status = STATUS_INSUFFICIENT_RESOURCES;
            goto record;
        }
        aligned = (uint8_t *)(((ULONG_PTR)raw + 7u) & ~(ULONG_PTR)7u);
        interval = (lhdc->features & AVDTP_LHDC_FEATURE_LL)
                       ? LHDC_ENC_INTERVAL_10MS
                       : LHDC_ENC_INTERVAL_20MS;

        /* The encoder initialises and runs with floating point; save/restore
         * the kernel FP state around every call into it. */
        if (!NT_SUCCESS(KeSaveFloatingPointState(&fpu))) {
            ExFreePoolWithTag(raw, EAD_LHDC_POOLTAG);
            status = STATUS_UNSUCCESSFUL;
            goto record;
        }
        m_Lhdc = lhdcv5_enc_setup_mem(aligned, LHDC_VERSION_1);
        rc = LHDC_FRET_ERROR;
        if (m_Lhdc != NULL) {
            rc = lhdcv5_enc_init_encoder(
                     m_Lhdc, lhdcRate, inputBits, wantIdx,
                     (uint32_t)(EAD_L2CAP_MTU_PREF - A2DP_RTP_HDR_LEN -
                                A2DP_LHDC_MEDIA_HDR_LEN),
                     interval);
            if (rc == LHDC_FRET_SUCCESS) {
                if (lhdcv5_enc_set_min_bitrate_index(m_Lhdc, minIdx) !=
                        LHDC_FRET_SUCCESS ||
                    lhdcv5_enc_set_max_bitrate_index(m_Lhdc, maxIdx) !=
                        LHDC_FRET_SUCCESS) {
                    rc = LHDC_FRET_ERROR;
                }
            }
            if (rc == LHDC_FRET_SUCCESS) {
                rc = lhdcv5_enc_get_block_size(m_Lhdc, &block);
            }
            if (rc == LHDC_FRET_SUCCESS) {
                rc = lhdcv5_enc_get_last_bitrate(m_Lhdc, &kbps);
            }
        }
        KeRestoreFloatingPointState(&fpu);

        if (rc != LHDC_FRET_SUCCESS || m_Lhdc == NULL || block == 0) {
            m_Lhdc = NULL;
            ExFreePoolWithTag(raw, EAD_LHDC_POOLTAG);
            status = STATUS_UNSUCCESSFUL;
            EAD_DPF("AudioPump: LHDC init failed (err %d)\n", (int)rc);
            goto record;
        }

        m_FrameSamples = (ULONG)block;
        m_ResampleFactor = factor;
        m_StreamSamplesPerFrame = m_FrameSamples * factor;
        m_FrameBytes = m_StreamSamplesPerFrame * m_Format.nBlockAlign;
        m_LhdcFrameBytes = m_FrameSamples * 2u * (inputBits / 8u);
        if (m_FrameBytes == 0 || m_FrameBytes > sizeof(m_Pcm) ||
            m_FrameSamples * 2u * (m_Format.wBitsPerSample / 8u) >
                sizeof(m_Pcm) ||
            m_LhdcFrameBytes > sizeof(m_LhdcPcm)) {
            m_Lhdc = NULL;
            ExFreePoolWithTag(raw, EAD_LHDC_POOLTAG);
            status = STATUS_INVALID_PARAMETER;
            goto record;
        }
        m_LhdcMem = raw;
        m_LhdcInputBits = inputBits;
        m_LhdcMinIndex = minIdx;
        m_LhdcMaxIndex = maxIdx;
        m_LhdcAuto = (wantMode == EAD_LHDC_QUALITY_AUTO) ? TRUE : FALSE;
        m_LhdcAbrSticky = FALSE;
        m_LhdcAbrIndex = wantIdx;
        m_LhdcAbrHealthy = 0;
        m_LhdcAbrWarmup = m_LhdcAuto ? 2u : 0u;
        m_LhdcAbrLastFailed = m_Failed;
        m_LhdcAbrLastResyncs = m_Resyncs;
        m_LhdcQuality = newMode;

        a2dp_media_init(&m_Media, EAD_L2CAP_MTU_PREF, 96, 'ALT2',
                        (uint16_t)m_FrameSamples);
        m_CapsMasks = 0x4C480000u |
                      ((ULONG)lhdc->sampling_freq << 8) |
                      (ULONG)lhdc->bitrate_and_depth;
        m_Codec = EAD_PUMP_CODEC_LHDC;
        m_ConfiguredRate = lhdcRate;
        m_ConfiguredChannels = 2;
        m_ConfiguredBits = m_Format.wBitsPerSample;
        m_BitrateKbps = (kbps != 0) ? (ULONG)kbps : 0;
        m_LdacEqmid = 0;
        m_LdacAbr = FALSE;
        m_AbrHealthyWindows = 0;
        m_AbrWarmup = 0;
        m_SbcFramesPerPacket = 1;
        m_SbcPending = 0;
        m_SbcPendingLen = 0;
        m_ConfigSerial = state.ConfigSerial;
        m_EncoderReady = TRUE;
        configured = TRUE;
        EAD_DPF("AudioPump: LHDC %u Hz, %u bit input -> %u-bit, "
                   "%u samples/frame, %u kbps, %u ms interval\n",
                   lhdcRate, m_Format.wBitsPerSample, inputBits, m_FrameSamples,
                   m_BitrateKbps, (interval == LHDC_ENC_INTERVAL_10MS) ? 10u : 20u);
        bitpool = newMode;
        goto record;
    }

    if (codec != EAD_CODEC_SBC) {
        status = STATUS_NOT_SUPPORTED;
        goto record;
    }

    caps = &state.SbcConfig;
    if (!EadMapSbcConfig(caps, &cfg)) {
        status = STATUS_NOT_SUPPORTED;
        goto record;
    }

    rate = EadSbcRate(cfg.sampling_freq);
    channels = (cfg.channel_mode == SBC_CM_MONO) ? 1u : 2u;
    bitpool = cfg.bitpool;

    /* SBC is always 16-bit on the wire; EncodeOne converts 24/32-bit PCM. */
    factor = EadDecimationFactor(m_Format.nSamplesPerSec, rate);
    if (rate == 0 || factor == 0 || channels != m_Format.nChannels ||
        (m_Format.wBitsPerSample != 16 && m_Format.wBitsPerSample != 24 &&
         m_Format.wBitsPerSample != 32)) {
        status = STATUS_UNSUCCESSFUL;
        goto record;
    }

    if (sbc_init(&m_Encoder, &cfg) != 0) {
        status = STATUS_INVALID_PARAMETER;
        goto record;
    }

    m_FrameSamples = (ULONG)m_Encoder.nsamples;
    m_ResampleFactor = factor;
    m_StreamSamplesPerFrame = m_FrameSamples * factor;
    m_FrameBytes = m_StreamSamplesPerFrame * m_Format.nBlockAlign;
    if (m_FrameBytes == 0 ||
        m_FrameBytes > sizeof(m_Pcm) ||
        m_FrameSamples * channels * (m_Format.wBitsPerSample / 8u) >
            sizeof(m_Pcm)) {
        status = STATUS_INVALID_PARAMETER;
        goto record;
    }

    /* Payload type 96 (dynamic) and an arbitrary SSRC: A2DP sinks do not
     * interpret either.  MTU 672 is what the session requested. */
    a2dp_media_init(&m_Media, EAD_L2CAP_MTU_PREF, 96, 'ALT2',
                    m_Encoder.nsamples);

    m_CapsMasks = ((ULONG)cfg.sampling_freq << 24) |
                  ((ULONG)cfg.channel_mode << 16) |
                  ((ULONG)cfg.block_length << 8) |
                  ((ULONG)cfg.subbands << 4) |
                  (ULONG)cfg.allocation;

    m_Codec = EAD_PUMP_CODEC_SBC;
    m_ConfiguredRate = rate;
    m_ConfiguredChannels = channels;
    m_ConfiguredBits = m_Format.wBitsPerSample;
    m_LdacEqmid = 0;
    m_LdacAbr = FALSE;
    m_AbrHealthyWindows = 0;
    m_AbrWarmup = 0;
    m_SbcPending = 0;
    m_SbcPendingLen = 0;
    {
        /* A2DP allows an integral number of SBC frames per media packet
         * (Figure 4.2(a)).  Two frames halve the BRB send rate at 48 kHz,
         * which is what kept the sink/transport from stalling; the M2SbcFrames
         * diag knob forces single/double for A/B comparisons. */
        ULONG frameLen = (ULONG)sbc_frame_len(&m_Encoder);
        ULONG fpp = 2;
        ULONG overrideFpp = EadDiagSbcFramesOverride();

        if (overrideFpp == 1u) {
            fpp = 1;
        }
        if (fpp > 1u &&
            (A2DP_MEDIA_OVERHEAD + (size_t)frameLen * fpp) >
                (size_t)EAD_L2CAP_MTU_PREF) {
            fpp = 1;
        }
        m_SbcFramesPerPacket = fpp;
    }
    m_BitrateKbps = (ULONG)(((ULONGLONG)sbc_frame_len(&m_Encoder) * 8ull *
                            (ULONGLONG)rate) /
                            (1000ull * (ULONGLONG)(m_FrameSamples != 0
                                                       ? m_FrameSamples : 1u)));
    m_ConfigSerial = state.ConfigSerial;
    m_EncoderReady = TRUE;
    configured = TRUE;
    EAD_DPF("AudioPump: SBC %u Hz, %u ch, %u bit input, %u blocks, %u subbands, "
               "bitpool %u, %u bytes/frame\n",
               rate, channels, m_Format.wBitsPerSample, m_Encoder.nblocks,
               m_Encoder.nsubbands, cfg.bitpool,
               (unsigned)sbc_frame_len(&m_Encoder));

record:
    /* One record per distinct (status, stream format, encoder parameters):
     * the retry loop runs this five times a second, and the values are what
     * turn "no sound" into a specific failure. */
    streamKey = (m_Format.nSamplesPerSec << 16) |
                ((m_Format.nChannels & 0xFFu) << 8) |
                (m_Format.wBitsPerSample & 0xFFu);
    encoderKey = (rate << 16) | ((channels & 0xFFu) << 8) | (bitpool & 0xFFu);
    if (status != m_LastCfgStatus || streamKey != m_LastCfgStream ||
        encoderKey != m_LastCfgEncoder) {
        m_LastCfgStatus = status;
        m_LastCfgStream = streamKey;
        m_LastCfgEncoder = encoderKey;
        EadDiagPumpConfig(status,
                             m_Format.nSamplesPerSec, m_Format.nChannels,
                             m_Format.wBitsPerSample, rate, channels, bitpool);
    }
    PublishStatus();
    return configured;
}

/*=============================================================================
 * Data path
 *===========================================================================*/

void CAudioPump::SendPacket(_In_reads_bytes_(Length) const uint8_t *Data,
                            _In_ ULONG Length)
{
    KIRQL oldIrql;
    ULONG slot;

    if (Data == NULL || Length == 0 || Length > EAD_TX_SLOT_BYTES) {
        KeAcquireSpinLock(&m_TxLock, &oldIrql);
        m_Failed++;
        KeReleaseSpinLock(&m_TxLock, oldIrql);
        return;
    }

    /* Never block the 1 ms pump thread on the transport: the sender thread
     * absorbs ACL credit stalls (a 10-25 ms BRB send at high bitrates is
     * common) while this thread keeps reading the cyclic buffer on time. */
    KeAcquireSpinLock(&m_TxLock, &oldIrql);
    if (m_TxStopFlag != 0 || m_TxCount >= EAD_TX_QUEUE_DEPTH) {
        m_Failed++;
        KeReleaseSpinLock(&m_TxLock, oldIrql);
        return;
    }
    slot = (m_TxHead + m_TxCount) % EAD_TX_QUEUE_DEPTH;
    RtlCopyMemory(m_TxData[slot], Data, Length);
    m_TxLen[slot] = Length;
    m_TxCount++;
    if (m_TxCount > m_TxWinMaxDepth) {
        m_TxWinMaxDepth = m_TxCount;
    }
    KeReleaseSpinLock(&m_TxLock, oldIrql);
    KeSetEvent(&m_TxEvent, IO_NO_INCREMENT, FALSE);
}

/* One 128 samples/channel input frame for LDAC.  libldac buffers the input
 * and emits a whole media payload only when its transport buffer is full (two
 * frames at HQ / 44.1 kHz), so streamSize is zero on most calls; frameNum is
 * the number of LDAC frames in the returned sequence. */
void CAudioPump::EncodeLdac()
{
    KFLOATING_SAVE fpu;
    int        pcmUsed = 0;
    int        streamSize = 0;
    int        frameNum = 0;
    int        rc;
    size_t     outLen = 0;

    if (m_Ldac == NULL) {
        return;
    }

    /* The encoder is floating point; the kernel requires the caller to save
     * and restore the FP state around its use. */
    if (!NT_SUCCESS(KeSaveFloatingPointState(&fpu))) {
        return;
    }
    rc = ldacBT_encode(m_Ldac, m_Pcm, &pcmUsed, m_LdacStream,
                       &streamSize, &frameNum);
    KeRestoreFloatingPointState(&fpu);

    if (rc != 0) {
        EadDiagLdac((ULONG)STATUS_UNSUCCESSFUL,
                       (ULONG)ldacBT_get_error_code(m_Ldac), m_LdacEqmid);
        return;
    }
    if (pcmUsed <= 0) {
        return;
    }
    m_Frames++;

    if (streamSize <= 0) {
        return;     /* first frame of a pair: the encoder is batching */
    }
    if ((ULONG)streamSize > sizeof(m_LdacStream)) {
        return;
    }

    if (a2dp_media_pack_ldac(&m_Media, m_LdacStream, (size_t)streamSize,
                             (unsigned)frameNum, m_Packets, sizeof(m_Packets),
                             &outLen) != 0) {
        return;
    }

    /* Capture the first two non-silent packets verbatim (see EncodeOne). */
    if (outLen > 0 && m_Dumped < 2 && m_MaxLevel >= 1000) {
        EadDiagPacket(m_Packets, (ULONG)outLen, m_CapsMasks, m_Dumped);
        m_Dumped++;
    }

    SendPacket(m_Packets, (ULONG)outLen);
}

/* One 5 ms LHDC frame.  The encoder takes packed S16 or packed S24 stereo
 * input; the stream format may be 16/24/32-bit, so convert (and sign-extend /
 * truncate) as needed.  LHDC does not fragment frames across media packets,
 * so a complete encoder output sequence is packed into one packet. */
void CAudioPump::EncodeLhdc()
{
    KFLOATING_SAVE fpu;
    uint32_t written = 0;
    uint32_t frames = 0;
    int32_t rc;
    size_t outLen = 0;

    if (m_Lhdc == NULL || m_LhdcFrameBytes == 0 ||
        m_LhdcInputBits == 0) {
        return;
    }

    EadPcmToLhdc((const uint8_t *)m_Pcm, m_LhdcPcm,
                 m_FrameSamples * 2u, m_Format.wBitsPerSample,
                 m_LhdcInputBits);

    /* The encoder is floating point; the kernel requires the caller to save
     * and restore the FP state around its use. */
    if (!NT_SUCCESS(KeSaveFloatingPointState(&fpu))) {
        return;
    }
    rc = lhdcv5_enc_encode(m_Lhdc, m_LhdcPcm, m_LhdcFrameBytes,
                           m_LhdcStream, sizeof(m_LhdcStream),
                           &written, &frames);
    KeRestoreFloatingPointState(&fpu);

    if (rc != LHDC_FRET_SUCCESS) {
        return;
    }
    m_Frames++;

    if (written == 0) {
        return;     /* encoder is batching frames for the next packet */
    }
    if (written > sizeof(m_LhdcStream) ||
        frames == 0 || frames > A2DP_LHDC_MAX_FRAMES) {
        return;
    }

    if (a2dp_media_pack_lhdc(&m_Media, m_LhdcStream, (size_t)written,
                             (unsigned)frames, m_Packets, sizeof(m_Packets),
                             &outLen) != 0) {
        return;
    }

    if (outLen > 0 && m_Dumped < 2 && m_MaxLevel >= 1000) {
        EadDiagPacket(m_Packets, (ULONG)outLen, m_CapsMasks, m_Dumped);
        m_Dumped++;
    }

    SendPacket(m_Packets, (ULONG)outLen);
}

/* Sample at Index in a PCM buffer of Bits per sample, normalized to 16-bit
 * scale for the level meter / diagnostics. */
static INT32 EadPcmLevelSample(const uint8_t *Pcm, ULONG Index, ULONG Bits)
{
    if (Bits == 16) {
        const uint8_t *s = Pcm + (SIZE_T)Index * 2u;
        return (INT32)(INT16)((uint16_t)s[0] | ((uint16_t)s[1] << 8));
    }
    if (Bits == 24) {
        const uint8_t *s = Pcm + (SIZE_T)Index * 3u;
        INT32 raw = (INT32)s[0] | ((INT32)s[1] << 8) |
                    ((INT32)(INT8)s[2] << 16);
        return raw >> 8;
    }
    if (Bits == 32) {
        const uint8_t *s = Pcm + (SIZE_T)Index * 4u;
        INT32 raw = (INT32)s[0] | ((INT32)s[1] << 8) |
                    ((INT32)s[2] << 16) | ((INT32)(INT8)s[3] << 24);
        return raw >> 16;
    }
    return 0;
}

static ULONG EadPcmLevel16(const uint8_t *Pcm, ULONG Samples, ULONG Bits)
{
    ULONGLONG sum = 0;
    ULONG i;

    for (i = 0; i < Samples; i++) {
        INT32 v = EadPcmLevelSample(Pcm, i, Bits);
        sum += (ULONGLONG)((v < 0) ? -v : v);
    }
    return (Samples != 0) ? (ULONG)(sum / Samples) : 0;
}

/* Fill one frame with the 1 kHz square test tone, in the stream's PCM format
 * (16/24/32-bit little-endian). */
static void EadWriteTone(_Out_writes_bytes_(Samples * (Bits / 8u)) uint8_t *Pcm,
                            ULONG Samples, ULONG Bits, ULONG Channels,
                            ULONG PeriodSamples, ULONG *Counter)
{
    ULONG bytesPerSample = Bits / 8u;
    ULONG frames = (Channels != 0) ? (Samples / Channels) : 0;
    ULONG f;
    ULONG c;

    if (PeriodSamples < 2u) {
        PeriodSamples = 2u;
    }
    for (f = 0; f < frames; f++) {
        ULONG phase = (*Counter) % PeriodSamples;
        INT32 v16 = (phase < (PeriodSamples / 2u)) ? 8000 : -8000;
        INT32 v = (Bits == 16) ? v16 : (Bits == 24) ? (v16 << 8) : (v16 << 16);

        for (c = 0; c < Channels; c++) {
            uint8_t *s = Pcm + ((SIZE_T)f * Channels + c) * bytesPerSample;
            s[0] = (uint8_t)(v & 0xFF);
            s[1] = (uint8_t)((v >> 8) & 0xFF);
            if (bytesPerSample >= 3u) {
                s[2] = (uint8_t)((v >> 16) & 0xFF);
            }
            if (bytesPerSample >= 4u) {
                s[3] = (uint8_t)((v >> 24) & 0xFF);
            }
        }
        (*Counter)++;
    }
}

/* Convert PCM (16/24/32-bit little-endian) to packed S16 or S24 for LHDC.
 * 16<->24 conversion shifts into/out of the top bits so full scale is kept. */
static void EadPcmToLhdc(const uint8_t *Src, uint8_t *Dst, ULONG Samples,
                         ULONG SrcBits, ULONG DstBits)
{
    ULONG i;

    for (i = 0; i < Samples; i++) {
        INT32 v;

        if (SrcBits == 16) {
            const uint8_t *s = Src + (SIZE_T)i * 2u;
            v = (INT32)(INT16)((uint16_t)s[0] | ((uint16_t)s[1] << 8));
        } else if (SrcBits == 24) {
            const uint8_t *s = Src + (SIZE_T)i * 3u;
            INT32 raw = (INT32)s[0] | ((INT32)s[1] << 8) |
                        ((INT32)(INT8)s[2] << 16);
            v = raw;
        } else {
            const uint8_t *s = Src + (SIZE_T)i * 4u;
            INT32 raw = (INT32)s[0] | ((INT32)s[1] << 8) |
                        ((INT32)s[2] << 16) | ((INT32)(INT8)s[3] << 24);
            v = raw;
        }

        if (DstBits == 24) {
            INT32 o = (SrcBits == 16) ? (v << 8)
                    : (SrcBits == 24) ? v
                                      : (v >> 8);
            uint8_t *d = Dst + (SIZE_T)i * 3u;
            d[0] = (uint8_t)(o & 0xFF);
            d[1] = (uint8_t)((o >> 8) & 0xFF);
            d[2] = (uint8_t)((o >> 16) & 0xFF);
        } else {
            INT16 o = (SrcBits == 16) ? (INT16)v
                    : (SrcBits == 24) ? (INT16)(v >> 8)
                                      : (INT16)(v >> 16);
            uint8_t *d = Dst + (SIZE_T)i * 2u;
            d[0] = (uint8_t)(o & 0xFF);
            d[1] = (uint8_t)((uint16_t)o >> 8);
        }
    }
}

/* Convert PCM (16/24/32-bit little-endian) to the 16-bit input the SBC encoder
 * takes; 24/32-bit samples are truncated to their top 16 bits. */
static void EadPcmToS16(const void *Src, int16_t *Dst, ULONG Samples, ULONG Bits)
{
    const uint8_t *p = (const uint8_t *)Src;
    ULONG i;

    if (Bits == 16) {
        RtlCopyMemory(Dst, Src, (SIZE_T)Samples * 2u);
        return;
    }
    for (i = 0; i < Samples; i++) {
        INT32 v;
        if (Bits == 24) {
            const uint8_t *s = p + (SIZE_T)i * 3u;
            INT32 raw = (INT32)s[0] | ((INT32)s[1] << 8) |
                        ((INT32)(INT8)s[2] << 16);
            v = raw >> 8;
        } else {
            const uint8_t *s = p + (SIZE_T)i * 4u;
            INT32 raw = (INT32)s[0] | ((INT32)s[1] << 8) |
                        ((INT32)s[2] << 16) | ((INT32)(INT8)s[3] << 24);
            v = raw >> 16;
        }
        Dst[i] = (int16_t)v;
    }
}

void CAudioPump::EncodeOne()
{
    CA2dpSession *session;
    uint8_t  *pcm = (uint8_t *)m_Pcm;
    ULONG     offset;
    ULONG     first;
    ULONG     sampleCount;
    ULONG     bits;
    ULONG     level;
    KFLOATING_SAVE fpu;
    int       frameLen;
    size_t    descCount = 0;
    size_t    i;

    session = m_AdapterCommon->GetBluetoothSession();
    if (session == NULL || m_FrameSamples == 0) {
        return;
    }

    bits = m_Format.wBitsPerSample;
    if (bits != 16 && bits != 24 && bits != 32) {
        return;
    }
    sampleCount = m_FrameSamples * m_Format.nChannels;
    if (sampleCount == 0 ||
        (ULONGLONG)sampleCount * (bits / 8u) > sizeof(m_Pcm) ||
        m_FrameBytes == 0 || m_FrameBytes > sizeof(m_Pcm)) {
        return;
    }

    if (m_TestTone ||
        (m_AdapterCommon != NULL && m_AdapterCommon->GetTestTone() != 0)) {
        /* Diagnostic source: a 1 kHz square (one period per millisecond)
         * instead of the buffer, so a silent run distinguishes "the
         * stream/codec is rejected" from "nothing reached the endpoint".  Its
         * odd harmonics also spread across the lower subbands, which is
         * useful when checking the filterbank's band mapping.  Also reachable
         * from the control interface (TestTone config).  Generated directly
         * at the negotiated codec rate so the resample factor does not apply. */
        ULONG toneRate = (m_ConfiguredRate != 0) ? m_ConfiguredRate
                                                 : m_Format.nSamplesPerSec;
        ULONG period = (toneRate + 500u) / 1000u;

        EadWriteTone(pcm, sampleCount, bits, m_Format.nChannels, period,
                        &m_ToneCounter);
    } else {
        /* Copy one frame out of the cyclic buffer, handling the wrap. */
        offset = (ULONG)(m_Encoded % m_BufferSize);
        first = m_BufferSize - offset;
        if (first >= m_FrameBytes) {
            RtlCopyMemory(pcm, (uint8_t *)m_Buffer + offset, m_FrameBytes);
        } else {
            RtlCopyMemory(pcm, (uint8_t *)m_Buffer + offset, first);
            RtlCopyMemory(pcm + first, m_Buffer, m_FrameBytes - first);
        }
        /* Integer decimation when the stream runs faster than the codec
         * (e.g. 192 kHz stream -> 96 kHz LDAC/LHDC or 48 kHz SBC).  The
         * decimated frame occupies the first m_FrameSamples frames of m_Pcm. */
        if (m_ResampleFactor > 1u) {
            EadDecimatePcm(pcm, m_FrameSamples, m_Format.nChannels, bits,
                           m_ResampleFactor);
        }
    }

    /* Mean absolute value of this frame: zero means the pump is encoding
     * silence (the client never wrote, or the position and the engine's write
     * pointer disagree) - a different failure from a sink rejecting
     * non-silent frames.  Reported as a running maximum per diag window. */
    level = EadPcmLevel16(pcm, sampleCount, bits);
    if (level > m_MaxLevel) {
        m_MaxLevel = level;
    }
    if (level >= 1000) {
        m_NonSilent++;
    }

    if (m_Codec == EAD_PUMP_CODEC_LDAC) {
        EncodeLdac();
        return;
    }
    if (m_Codec == EAD_PUMP_CODEC_LHDC) {
        EncodeLhdc();
        return;
    }

    /* SBC always takes 16-bit PCM; 24/32-bit stream input is converted. */
    EadPcmToS16(pcm, m_Pcm16, sampleCount, bits);

    /* The encoder is floating point; the kernel requires the caller to save
     * and restore the FP state around its use. */
    if (!NT_SUCCESS(KeSaveFloatingPointState(&fpu))) {
        return;
    }
    frameLen = sbc_encode_frame(&m_Encoder, m_Pcm16, (size_t)sampleCount);
    KeRestoreFloatingPointState(&fpu);

    if (frameLen <= 0) {
        return;
    }
    m_Frames++;

    /* -diag experiments, applied to the encoded frame:
     *
     *   M2ZeroAudio clears every audio-sample bit (header, scale factors and
     *   CRC stay intact, so the frame remains valid).  If the artifact the
     *   user hears is still there, it is not decoded audio.
     *
     *   M2BadCrc flips one CRC bit.  If the sink reacts by muting, it checks
     *   the CRC and a CRC-convention difference is a real candidate. */
    if (m_ZeroAudio != 0 || m_BadCrc != 0) {
        unsigned audioBit = 32u +
                            (unsigned)m_Encoder.nsubbands *
                                (unsigned)m_Encoder.channels * 4u;

        if (m_Encoder.cfg.channel_mode == SBC_CM_JOINT_STEREO) {
            audioBit += (unsigned)m_Encoder.nsubbands;
        }
        if (m_ZeroAudio != 0) {
            size_t bit;

            for (bit = audioBit; bit < (size_t)frameLen * 8u; bit++) {
                m_Encoder.frame[bit >> 3] &=
                    (uint8_t)~(uint8_t)(0x80u >> (unsigned)(bit & 7u));
            }
        }
        if (m_BadCrc != 0) {
            m_Encoder.frame[3] ^= 0x01u;
        }
    }

    /* Two complete SBC frames per media packet (A2DP Figure 4.2(a)): the
     * first frame waits in m_SbcJoin until the second arrives, then one
     * packet carries both with a payload-header count of 2.  This halves the
     * BRB send rate and avoids the 5-8 ms transport stalls seen with 375
     * single-frame packets/s at 48 kHz. */
    if (m_SbcFramesPerPacket >= 2) {
        size_t flen = (size_t)frameLen;
        size_t multiLen = 0;

        if (flen > SBC_MAX_FRAME_BYTES || flen * 2u > sizeof(m_SbcJoin)) {
            return;
        }
        if (m_SbcPending == 0) {
            RtlCopyMemory(m_SbcJoin, m_Encoder.frame, flen);
            m_SbcPending = 1;
            m_SbcPendingLen = (ULONG)flen;
            return;
        }
        if (m_SbcPendingLen != (ULONG)flen) {
            m_SbcPending = 0;
            return;
        }
        RtlCopyMemory(m_SbcJoin + flen, m_Encoder.frame, flen);
        m_SbcPending = 0;
        if (a2dp_media_pack_sbc_frames(&m_Media, m_SbcJoin, flen, 2,
                                       m_Packets, sizeof(m_Packets),
                                       &multiLen) != 0) {
            return;
        }
        if (multiLen > 0 && m_Dumped < 2 && m_MaxLevel >= 1000) {
            EadDiagPacket(m_Packets, (ULONG)multiLen, m_CapsMasks, m_Dumped);
            m_Dumped++;
        }
        SendPacket(m_Packets, (ULONG)multiLen);
        return;
    }

    if (a2dp_media_pack_frame(&m_Media, m_Encoder.frame, (size_t)frameLen,
                              m_Packets, sizeof(m_Packets),
                              m_Descs, SIZEOF_ARRAY(m_Descs), &descCount) != 0) {
        return;
    }

    /* One BRB per packet.  A failed send drops that packet and continues:
     * the next frame is more valuable than a retransmitted one. */
    /* Capture the first two on-air packets verbatim so the bytes (and the
     * RTP sequence/timestamp progression) can be checked against the
     * specification in user mode, independently of this driver's decoder.
     * Only non-silent frames are captured: the first frames after RUN are
     * normally leading silence, and a silent frame proves nothing. */
    if (descCount > 0 && m_Dumped < 2 && m_MaxLevel >= 1000) {
        EadDiagPacket(m_Packets + m_Descs[0].offset, m_Descs[0].len,
                         m_CapsMasks, m_Dumped);
        m_Dumped++;
    }

    for (i = 0; i < descCount; i++) {
        SendPacket(m_Packets + m_Descs[i].offset, m_Descs[i].len);
    }
}

void CAudioPump::PumpOnce()
{
    ULONGLONG play;
    ULONGLONG frontier;
    ULONGLONG available;
    ULONGLONG lead;
    ULONGLONG blockBytes;
    ULONG     blockAlign;
    ULONG     framesThisCall = 0;
    CA2dpSession *session;

    if (m_Buffer == NULL || m_BufferSize == 0 || m_Stream == NULL ||
        m_AdapterCommon == NULL) {
        return;
    }

    session = m_AdapterCommon->GetBluetoothSession();

    /* A renegotiated stream (after an idle close or a failed attempt) gets a
     * new ConfigSerial: re-initialise the encoder so a codec or format change
     * from one stream to the next is picked up. */
    if (m_EncoderReady && session != NULL) {
        EAD_SESSION_STATE state;

        RtlZeroMemory(&state, sizeof(state));
        session->GetState(&state);
        if (state.Streaming && state.ConfigSerial != m_ConfigSerial) {
            m_EncoderReady = FALSE;
            m_LastConfigTry.QuadPart = 0;
        }
    }
    if (!m_EncoderReady && !TryConfigure()) {
        return;
    }
    if (m_FrameBytes == 0 || m_FrameBytes > m_BufferSize) {
        return;
    }

    /* Sample alignment.  Every position handed to the encoder must be a
     * multiple of nBlockAlign: resyncing to an arbitrary byte offset (play is
     * a time-derived byte count) shifts the 16-bit stereo samples by 1-3
     * bytes, which decodes as dense static until the next resync happens to
     * land on a boundary.  That is the "sometimes normal, sometimes TV snow"
     * behaviour seen on hardware. */
    blockAlign = (m_Format.nBlockAlign != 0) ? (ULONG)m_Format.nBlockAlign : 1u;

    /* Size of the region the engine recycles at one notification: the unit
     * inside which a lagging encoder is still harmless (the block is only
     * rewritten once the play cursor reaches its end). */
    blockBytes = 0;
    if (m_Format.nAvgBytesPerSec != 0) {
        ULONG notifMs = m_Stream->QueryNotificationIntervalMs();

        if (notifMs != 0) {
            blockBytes = ((ULONGLONG)m_Format.nAvgBytesPerSec * notifMs) / 1000ull;
        }
    }

    /* How far ahead of the play position the encoder must read.
     *
     * The audio engine writes one notification block per event into the space
     * the play cursor has just left: at every 10 ms notification it overwrites
     * the 10 ms block it last played.  A pump that reads at the play position
     * - or, as with a time-based position, trails it by any amount - reads
     * bytes that the engine is rewriting at that very moment; every packet
     * then carries a slice of the wrong audio, heard as steady crackle.
     *
     * Half a notification block ahead is the middle of the safe window: the
     * engine has written at least one block (10 ms) ahead of the play cursor,
     * so half a block leaves 5 ms of margin against the write frontier, and
     * the block being read is another 5-15 ms from being recycled.
     *
     * The frame is read from `frontier - m_FrameBytes`, so the frame size has
     * to be part of the lead: with `lead = blockBytes/2` the actual read
     * position is `blockBytes/2 - m_FrameBytes`.  An LHDC 5 ms frame equals
     * half of a 10 ms notification block (and at 44.1 kHz its 240 samples are
     * 5.44 ms), which left no read-ahead and triggered a resync on nearly
     * every block boundary (constant audio skips / crackle). */
    lead = (blockBytes != 0)
               ? (blockBytes / 2 + (ULONGLONG)m_FrameBytes)
               : ((ULONGLONG)m_BufferSize / 2);
    lead -= lead % blockAlign;
    if (lead >= (ULONGLONG)m_BufferSize / 2) {
        lead = ((ULONGLONG)m_BufferSize / 2) - (((ULONGLONG)m_BufferSize / 2) % blockAlign);
    }

    for (;;) {
        play = m_Stream->QueryLinearPosition();
        frontier = play + lead;

        if (m_Encoded > frontier) {
            /* The position went backwards: the stream was reset (STOP/RUN).
             * Restart at the read frontier (sample-aligned), so the first
             * frames are not read from a partially played buffer. */
            m_Encoded = frontier - (frontier % blockAlign);
            continue;
        }

        /* Resync when the encoder has fallen into a block the engine is
         * recycling.  A block is rewritten when the play cursor reaches its
         * end; until then even bytes behind the play cursor are still the
         * original audio.  The margin keeps us ahead of the engine's write,
         * which follows the notification event.
         *
         * Resume at the start of the next block rather than at the front of
         * the read-ahead window: the next block is already written (the engine
         * fills one block ahead) and is a full block away from being recycled,
         * so only the tail of the block being lost is skipped. */
        if (blockBytes != 0) {
            ULONGLONG blockEnd = ((m_Encoded / blockBytes) + 1ull) * blockBytes;

            if (play + 128ull >= blockEnd) {
                ULONGLONG resume = blockEnd;

                m_Resyncs++;
                if (resume <= play) {
                    /* really behind: skip to the front (sample-aligned -
                     * frontier is play + lead and play is not necessarily a
                     * multiple of nBlockAlign) */
                    resume = frontier - (frontier % blockAlign);
                } else {
                    resume += (blockAlign - (resume % blockAlign)) % blockAlign;
                }
                m_Encoded = resume;
                continue;
            }
        } else if (m_Encoded < play) {
            m_Resyncs++;
            frontier = play + lead;
            m_Encoded = frontier - (frontier % blockAlign);
            break;
        }

        available = frontier - m_Encoded;

        /* How far the encoder is behind the read frontier, in ms. */
        if (m_Format.nAvgBytesPerSec != 0) {
            ULONG lagMs = (ULONG)((available * 1000ull) / m_Format.nAvgBytesPerSec);

            if (lagMs > m_MaxLagMs) {
                m_MaxLagMs = lagMs;
            }
        }

        /* -diag experiment: consume without encoding, so a run with no media
         * on the link tells us whether the artifact the user hears comes from
         * our packets at all. */
        if (m_PumpOff != 0) {
            m_Encoded = frontier - (frontier % blockAlign);
            break;
        }

        /* No AVDTP stream right now - between an idle close and the next
         * START.  There is nowhere to send the audio, so skip it like the
         * PumpOff experiment instead of encoding frames that SendMedia would
         * drop (that used to show up as a burst of M2Failed right after the
         * stream reopened). */
        if (session == NULL || !session->IsStreaming()) {
            m_Encoded = frontier - (frontier % blockAlign);
            break;
        }

        if (available < m_FrameBytes) {
            break;
        }

        EncodeOne();
        m_Encoded += m_FrameBytes;

        /* A send can take several milliseconds.  Refresh the position on the
         * next iteration so the loop keeps draining instead of leaving the
         * rest of the burst for the next tick.  The cap keeps one call from
         * chasing a position that is advancing faster than the transport
         * drains it (the block check above recovers that case). */
        if (++framesThisCall >= 8) {
            break;
        }
    }

    ReportRate();
}

/* Once a second, publish what the pump and the transport are actually doing:
 * the frame rate against the stream's own rate (a pump that runs at 2x or 0.5x
 * starves or floods the sink and sounds like dropouts, not like a codec
 * problem), the worst backlog, backlog drops, and how long a send took. */
void CAudioPump::ReportRate()
{
    LARGE_INTEGER now;
    ULONGLONG     elapsed;
    ULONGLONG     frames;
    ULONG         avgUs;

    now = KeQueryPerformanceCounter(NULL);

    if (m_RateWindowStart.QuadPart == 0 || m_PerfFrequency.QuadPart == 0) {
        m_RateWindowStart = now;
        m_RateFramesStart = m_Frames;
        return;
    }

    elapsed = (ULONGLONG)(now.QuadPart - m_RateWindowStart.QuadPart);
    if (elapsed < (ULONGLONG)m_PerfFrequency.QuadPart) {
        return;     /* less than a second has passed */
    }

    /* Once a second, pick up a live LDAC/LHDC quality change from the control
     * interface (both encoders support changing bitrate while streaming). */
    RefreshLdacQuality();
    RefreshLhdcQuality();

    frames = (ULONGLONG)(m_Frames - m_RateFramesStart);
    frames = (frames * (ULONGLONG)m_PerfFrequency.QuadPart) / elapsed;

    {
        KIRQL oldIrql;

        KeAcquireSpinLock(&m_TxLock, &oldIrql);
        m_SendMaxUs = m_TxWinMaxUs;
        m_SendSumUs = m_TxWinSumUs;
        m_SendCount = m_TxWinCount;
        m_TxFifoMaxDepth = m_TxWinMaxDepth;
        m_TxWinMaxUs = 0;
        m_TxWinSumUs = 0;
        m_TxWinCount = 0;
        m_TxWinMaxDepth = 0;
        KeReleaseSpinLock(&m_TxLock, oldIrql);
    }
    avgUs = (m_SendCount != 0) ? (m_SendSumUs / m_SendCount) : 0;

    {
        ULONG fps = (ULONG)frames;
        ULONG wakesPerSec =
            (ULONG)(((ULONGLONG)(m_Wakes - m_WakesAtReport) *
                     (ULONGLONG)m_PerfFrequency.QuadPart) / elapsed);

        /* ABR evaluates the just-finished one-second window before the
         * per-window counters are reset below. */
        AbrTick(fps, avgUs);
        AbrLhdcTick(fps, avgUs);

        EadDiagPumpStats(m_Frames, m_Sent, m_Failed, m_MaxLevel, m_NonSilent,
                            fps, m_MaxLagMs, m_Resyncs,
                            m_SendMaxUs, avgUs, wakesPerSec);
        m_StatFramesPerSec = fps;
        m_StatMaxLagMs = m_MaxLagMs;
        m_StatSendMaxUs = m_SendMaxUs;
        m_StatSendAvgUs = avgUs;
        m_StatWakesPerSec = wakesPerSec;
    }
    m_LastReport = m_Frames;

    /* Per-window figures restart; the resync count stays cumulative because
     * one early drop matters more than the rate at which it happened. */
    m_RateWindowStart = now;
    m_RateFramesStart = m_Frames;
    m_MaxLagMs = 0;
    m_SendMaxUs = 0;
    m_SendSumUs = 0;
    m_SendCount = 0;
    m_WakesAtReport = m_Wakes;
    PublishStatus();
}

/* Apply one LDAC quality level to the running encoder.  libldac's
 * ldacBT_set_eqmid only updates the target frame length; the next encode call
 * switches at a packet boundary.  Expected bitrate and status are updated
 * here so the readout does not lag behind. */
BOOLEAN CAudioPump::ApplyLdacEqmid(_In_ ULONG Eqmid)
{
    KFLOATING_SAVE fpu;
    int rc;
    ULONG newBitrate;

    if (m_Ldac == NULL || Eqmid > EAD_LDAC_EQ_MQ) {
        return FALSE;
    }
    if (!NT_SUCCESS(KeSaveFloatingPointState(&fpu))) {
        return FALSE;
    }
    rc = ldacBT_set_eqmid(m_Ldac, (int)Eqmid);
    KeRestoreFloatingPointState(&fpu);
    if (rc != 0) {
        return FALSE;
    }

    if (m_ConfiguredRate != 0 && (m_ConfiguredRate % 48000u) == 0) {
        newBitrate = (Eqmid == EAD_LDAC_EQ_HQ) ? 990u
                   : (Eqmid == EAD_LDAC_EQ_SQ) ? 660u : 330u;
    } else {
        newBitrate = (Eqmid == EAD_LDAC_EQ_HQ) ? 909u
                   : (Eqmid == EAD_LDAC_EQ_SQ) ? 606u : 303u;
    }

    m_LdacEqmid = Eqmid;
    m_LdacBitrate = newBitrate;
    m_BitrateKbps = newBitrate;
    EadDiagLdac((ULONG)STATUS_SUCCESS, m_LdacBitrate, Eqmid);
    EAD_DPF("AudioPump: LDAC eqmid -> %u (%u kbps)\n", Eqmid, m_LdacBitrate);
    return TRUE;
}

/* Once a second: follow the configured LDAC quality mode.  Manual HQ/SQ/MQ
 * applies immediately; ABR (EAD_LDAC_EQ_ABR) is evaluated per window in
 * AbrTick after the link measurements are known. */
void CAudioPump::RefreshLdacQuality()
{
    ULONG want;

    if (!m_EncoderReady || m_Codec != EAD_PUMP_CODEC_LDAC ||
        m_Ldac == NULL) {
        return;
    }

    want = EadDiagLdacEqmidRequested();
    if (want > 2u) {
        want = (m_AdapterCommon != NULL)
                   ? m_AdapterCommon->GetLdacEqmid()
                   : (ULONG)EAD_LDAC_EQ_HQ;
    }
    if (want > EAD_LDAC_EQ_MQ) {
        want = EAD_LDAC_EQ_HQ;
    }

    /* A live ldacBT_set_eqmid switch at 96 kHz can leave W820NB decoding
     * noise until reconnect.  Defer every quality change to the next stream
     * above 48 kHz (ABR also stays at HQ; see AbrTick). */
    if (m_ConfiguredRate > 48000u) {
        if (want == EAD_LDAC_EQ_ABR) {
            if (!m_LdacAbr) {
                m_LdacAbr = TRUE;
                m_LdacAbrSticky = FALSE;
                m_AbrHealthyWindows = 0;
                m_AbrWarmup = 2;
                m_AbrLastFailed = m_Failed;
                m_AbrLastResyncs = m_Resyncs;
            }
        } else {
            m_LdacAbr = FALSE;
        }
        return;
    }

    if (want == EAD_LDAC_EQ_ABR) {
        if (!m_LdacAbr) {
            m_LdacAbr = TRUE;
            m_LdacAbrSticky = FALSE;
            m_AbrHealthyWindows = 0;
            m_AbrWarmup = 2;
            m_AbrLastFailed = m_Failed;
            m_AbrLastResyncs = m_Resyncs;
            EAD_DPF("AudioPump: LDAC ABR enabled at eqmid %u\n", m_LdacEqmid);
        }
        return;
    }

    if (!m_LdacAbr && want == m_LdacEqmid) {
        return;
    }
    if (ApplyLdacEqmid(want)) {
        m_LdacAbr = FALSE;
        m_LdacAbrSticky = FALSE;
        m_AbrHealthyWindows = 0;
    }
}

/* Once a second: follow the configured LHDC V5 quality mode.  The encoder's
 * bitrate setter applies the change once its queued frames drain; the
 * negotiated min/max range is enforced here as well as at init. */
void CAudioPump::RefreshLhdcQuality()
{
    ULONG wantMode;
    ULONG wantIdx;
    ULONG newMode;
    int32_t rc;
    uint32_t kbps = 0;
    KFLOATING_SAVE fpu;

    if (!m_EncoderReady || m_Codec != EAD_PUMP_CODEC_LHDC ||
        m_Lhdc == NULL) {
        return;
    }

    wantMode = (m_AdapterCommon != NULL)
                   ? m_AdapterCommon->GetLhdcQuality()
                   : (ULONG)EAD_LHDC_QUALITY_AUTO;
    if (wantMode > EAD_LHDC_QUALITY_1000) {
        wantMode = EAD_LHDC_QUALITY_AUTO;
    }

    if (wantMode == EAD_LHDC_QUALITY_AUTO) {
        if (m_LhdcAuto) {
            /* Already running AUTO/ABR: AbrLhdcTick adjusts the bitrate; just
             * keep the reported bitrate/mode in sync. */
            if (lhdcv5_enc_get_last_bitrate(m_Lhdc, &kbps) ==
                    LHDC_FRET_SUCCESS && kbps != 0) {
                m_BitrateKbps = (ULONG)kbps;
                m_LhdcQuality = EadLhdcKbpsToMode((ULONG)kbps);
            }
            return;
        }
        wantIdx = m_LhdcMaxIndex;
        /* Start AUTO at 900 kbps: 1000 kbps is beyond the headset's
         * advertised range and saturates marginal links. */
        if (wantIdx > LHDC_QUALITY_HIGH) {
            wantIdx = LHDC_QUALITY_HIGH;
        }
        if (wantIdx < LHDC_QUALITY_LOW) {
            wantIdx = LHDC_QUALITY_LOW;
        }
        newMode = EadLhdcIndexToMode(wantIdx);
    } else {
        wantIdx = EadLhdcModeToIndex(wantMode);
        if (wantIdx < m_LhdcMinIndex) {
            wantIdx = m_LhdcMinIndex;
        }
        if (wantIdx > m_LhdcMaxIndex) {
            wantIdx = m_LhdcMaxIndex;
        }
        newMode = EadLhdcIndexToMode(wantIdx);
        if (!m_LhdcAuto && newMode == m_LhdcQuality) {
            return;
        }
    }

    if (!NT_SUCCESS(KeSaveFloatingPointState(&fpu))) {
        return;
    }
    rc = lhdcv5_enc_set_bitrate_index(m_Lhdc, wantIdx, true);
    if (rc == LHDC_FRET_SUCCESS) {
        (void)lhdcv5_enc_get_last_bitrate(m_Lhdc, &kbps);
    }
    KeRestoreFloatingPointState(&fpu);
    if (rc != LHDC_FRET_SUCCESS) {
        return;
    }

    m_LhdcAuto = (wantMode == EAD_LHDC_QUALITY_AUTO) ? TRUE : FALSE;
    m_LhdcAbrSticky = FALSE;
    m_LhdcAbrIndex = wantIdx;
    m_LhdcAbrHealthy = 0;
    m_LhdcAbrWarmup = m_LhdcAuto ? 2u : 0u;
    m_LhdcAbrLastFailed = m_Failed;
    m_LhdcAbrLastResyncs = m_Resyncs;
    if (kbps != 0) {
        m_BitrateKbps = (ULONG)kbps;
    }
    m_LhdcQuality = m_LhdcAuto
                        ? EadLhdcKbpsToMode(m_BitrateKbps)
                        : newMode;
    EAD_DPF("AudioPump: LHDC quality -> mode %u (%u kbps)%s\n",
               m_LhdcQuality, m_BitrateKbps, m_LhdcAuto ? " (auto)" : "");
}

/* LHDC ABR: when LhdcQuality is AUTO, start at 900 kbps and step down on
 * real link trouble (failed enqueue/send, deep TX queue, or a send mean near
 * the frame period).  Host-side pump resyncs are deliberately NOT treated as
 * link trouble: with the async TX queue a resync comes from scheduling/audio
 * engine hiccups, and a single such hiccup must not permanently drop quality.
 * After a downgrade it stays at the lower rate for the rest of the stream;
 * without a downgrade it probes the next rate up after 30 healthy seconds. */
void CAudioPump::AbrLhdcTick(_In_ ULONG FramesPerSec, _In_ ULONG AvgSendUs)
{
    CA2dpSession *session;
    ULONG expected;
    BOOLEAN unhealthy;
    ULONG target;
    ULONG floorIdx;
    KFLOATING_SAVE fpu;
    int32_t rc;
    uint32_t kbps = 0;

    if (!m_EncoderReady || m_Codec != EAD_PUMP_CODEC_LHDC ||
        !m_LhdcAuto || m_Lhdc == NULL) {
        return;
    }

    session = (m_AdapterCommon != NULL)
                  ? m_AdapterCommon->GetBluetoothSession()
                  : NULL;
    if (session == NULL || !session->IsStreaming() || FramesPerSec == 0) {
        m_LhdcAbrLastFailed = m_Failed;
        m_LhdcAbrLastResyncs = m_Resyncs;
        m_LhdcAbrHealthy = 0;
        return;
    }
    if (m_LhdcAbrWarmup > 0) {
        m_LhdcAbrWarmup--;
        m_LhdcAbrLastFailed = m_Failed;
        m_LhdcAbrLastResyncs = m_Resyncs;
        m_LhdcAbrHealthy = 0;
        return;
    }

    expected = (m_FrameSamples != 0) ? (m_ConfiguredRate / m_FrameSamples) : 0;
    unhealthy = FALSE;
    if (m_Failed > m_LhdcAbrLastFailed) {
        unhealthy = TRUE;
    }
    if (m_TxFifoMaxDepth >= 12u) {
        unhealthy = TRUE;
    }
    if (AvgSendUs > 4000u) {
        unhealthy = TRUE;
    }
    if (expected != 0 &&
        (ULONGLONG)FramesPerSec * 4ull < (ULONGLONG)expected * 3ull) {
        unhealthy = TRUE;
    }
    if (EadDiagAbrForceBadRequested()) {
        unhealthy = TRUE;
    }

    floorIdx = (m_LhdcMinIndex < LHDC_QUALITY_LOW)
                   ? LHDC_QUALITY_LOW
                   : m_LhdcMinIndex;
    if (floorIdx > m_LhdcMaxIndex) {
        floorIdx = m_LhdcMaxIndex;
    }
    target = m_LhdcAbrIndex;
    if (unhealthy) {
        m_LhdcAbrHealthy = 0;
        if (m_LhdcAbrIndex > floorIdx) {
            target = m_LhdcAbrIndex - 1u;
            m_LhdcAbrSticky = TRUE;
        }
    } else {
        if (m_LhdcAbrHealthy < 1000u) {
            m_LhdcAbrHealthy++;
        }
        if (!m_LhdcAbrSticky && m_LhdcAbrHealthy >= 30u &&
            m_LhdcAbrIndex < m_LhdcMaxIndex) {
            target = m_LhdcAbrIndex + 1u;
            m_LhdcAbrHealthy = 0;
        }
    }

    if (target != m_LhdcAbrIndex) {
        if (NT_SUCCESS(KeSaveFloatingPointState(&fpu))) {
            rc = lhdcv5_enc_set_bitrate_index(m_Lhdc, target, true);
            if (rc == LHDC_FRET_SUCCESS) {
                (void)lhdcv5_enc_get_last_bitrate(m_Lhdc, &kbps);
            }
            KeRestoreFloatingPointState(&fpu);
            if (rc == LHDC_FRET_SUCCESS) {
                m_LhdcAbrIndex = target;
                m_LhdcQuality = EadLhdcIndexToMode(target);
                if (kbps != 0) {
                    m_BitrateKbps = (ULONG)kbps;
                }
                /* The encoder transition itself can cost one window; don't
                 * cascade down another step because of that settle window. */
                m_LhdcAbrWarmup = 1u;
                m_LhdcAbrLastFailed = m_Failed;
                m_LhdcAbrLastResyncs = m_Resyncs;
                EAD_DPF("AudioPump: LHDC ABR -> mode %u (%u kbps)\n",
                           m_LhdcQuality, m_BitrateKbps);
            }
        }
    }

    m_LhdcAbrLastFailed = m_Failed;
    m_LhdcAbrLastResyncs = m_Resyncs;
}

/* LDAC ABR: step the quality down one level when the last one-second window
 * shows real link trouble, and (before any downgrade) probe one level up
 * after 30 consecutive healthy seconds.  Trouble = a failed enqueue/send, a
 * deep TX queue, a mean send near the frame period, or the encoded frame
 * rate below 75% of the stream rate.  A host-side pump resync is not link
 * trouble (see the LHDC ABR comment).  The first two windows after
 * (re)configuration are ignored. */
void CAudioPump::AbrTick(_In_ ULONG FramesPerSec, _In_ ULONG AvgSendUs)
{
    CA2dpSession *session;
    ULONG expected;
    BOOLEAN unhealthy;
    ULONG target;

    if (!m_EncoderReady || m_Codec != EAD_PUMP_CODEC_LDAC ||
        !m_LdacAbr || m_Ldac == NULL) {
        return;
    }
    /* Live LDAC frame-size switching is unsafe at 96 kHz (W820NB decoder
     * stays noisy until reconnect); ABR stays at HQ for the whole stream. */
    if (m_ConfiguredRate > 48000u) {
        return;
    }

    session = (m_AdapterCommon != NULL)
                  ? m_AdapterCommon->GetBluetoothSession()
                  : NULL;
    if (session == NULL || !session->IsStreaming() || FramesPerSec == 0) {
        m_AbrLastFailed = m_Failed;
        m_AbrLastResyncs = m_Resyncs;
        m_AbrHealthyWindows = 0;
        return;
    }

    if (m_AbrWarmup > 0) {
        m_AbrWarmup--;
        m_AbrLastFailed = m_Failed;
        m_AbrLastResyncs = m_Resyncs;
        m_AbrHealthyWindows = 0;
        return;
    }

    expected = (m_FrameSamples != 0) ? (m_ConfiguredRate / m_FrameSamples) : 0;
    unhealthy = FALSE;
    if (m_Failed > m_AbrLastFailed) {
        unhealthy = TRUE;
    }
    if (m_TxFifoMaxDepth >= 12u) {
        unhealthy = TRUE;
    }
    if (AvgSendUs > 4000u) {
        unhealthy = TRUE;
    }
    if (expected != 0 &&
        (ULONGLONG)FramesPerSec * 4ull < (ULONGLONG)expected * 3ull) {
        unhealthy = TRUE;
    }
    if (EadDiagAbrForceBadRequested()) {
        unhealthy = TRUE;
    }

    if (unhealthy) {
        m_AbrHealthyWindows = 0;
        if (m_LdacEqmid < EAD_LDAC_EQ_MQ) {
            ULONG from = m_LdacEqmid;

            target = from + 1u;
            if (ApplyLdacEqmid(target)) {
                m_LdacAbrSticky = TRUE;
                /* Ignore the transition window so one switch does not
                 * immediately trigger another downgrade. */
                m_AbrWarmup = 1u;
                m_AbrLastFailed = m_Failed;
                m_AbrLastResyncs = m_Resyncs;
                EAD_DPF("AudioPump: ABR down %u -> %u (failed %u->%u "
                           "resync %u->%u sendMax %u avg %u fps %u/%u)\n",
                           from, target, m_AbrLastFailed, m_Failed,
                           m_AbrLastResyncs, m_Resyncs, m_SendMaxUs, AvgSendUs,
                           FramesPerSec, expected);
            }
        }
    } else {
        if (m_AbrHealthyWindows < 1000u) {
            m_AbrHealthyWindows++;
        }
        if (!m_LdacAbrSticky && m_AbrHealthyWindows >= 30u &&
            m_LdacEqmid > EAD_LDAC_EQ_HQ) {
            ULONG from = m_LdacEqmid;

            target = from - 1u;
            if (ApplyLdacEqmid(target)) {
                EAD_DPF("AudioPump: ABR up %u -> %u after %u healthy s\n",
                           from, target, m_AbrHealthyWindows);
                m_AbrHealthyWindows = 0;
            }
        }
    }

    m_AbrLastFailed = m_Failed;
    m_AbrLastResyncs = m_Resyncs;
}

/* Publish the pump's current figures into the adapter common's snapshot for
 * IOCTL_EAD_GET_STATUS.  The snapshot is copied under the adapter's spin
 * lock, so the IOCTL path never touches this object directly. */
void CAudioPump::PublishStatus()
{
    EAD_PUMP_SNAPSHOT snapshot;

    if (m_AdapterCommon == NULL) {
        return;
    }

    RtlZeroMemory(&snapshot, sizeof(snapshot));
    {
        BOOLEAN running = (m_Thread != NULL && m_StopFlag == 0) ? TRUE : FALSE;

        snapshot.Active = running ? 1u : 0u;
        snapshot.Configured = (running && m_EncoderReady) ? 1u : 0u;
        snapshot.Codec = !running || !m_EncoderReady
                             ? EAD_CODEC_ID_NONE
                             : (m_Codec == EAD_PUMP_CODEC_SBC)
                                   ? EAD_CODEC_ID_SBC
                                   : (m_Codec == EAD_PUMP_CODEC_LDAC)
                                         ? EAD_CODEC_ID_LDAC
                                         : EAD_CODEC_ID_LHDC;
        /* Per-second figures describe the pump while it is running; leaving
         * the last window in the snapshot after STOP made the app claim a
         * stream was still transferring with a stale frame rate. */
        snapshot.FramesPerSec = running ? m_StatFramesPerSec : 0u;
        snapshot.MaxLagMs = running ? m_StatMaxLagMs : 0u;
        snapshot.SendMaxUs = running ? m_StatSendMaxUs : 0u;
        snapshot.SendAvgUs = running ? m_StatSendAvgUs : 0u;
        snapshot.WakesPerSec = running ? m_StatWakesPerSec : 0u;
    }
    snapshot.SampleRate = m_ConfiguredRate;
    snapshot.Channels = m_ConfiguredChannels;
    snapshot.BitsPerSample = m_ConfiguredBits;
    snapshot.BitrateKbps = m_BitrateKbps;
    snapshot.LdacEqmid = m_LdacEqmid;
    snapshot.LhdcQuality = m_LhdcQuality;
    snapshot.ConfigStatus = (m_LastCfgStatus == (NTSTATUS)0x7FFFFFFF)
                                ? (ULONG)STATUS_DEVICE_NOT_READY
                                : (ULONG)m_LastCfgStatus;
    snapshot.Frames = m_Frames;
    snapshot.PacketsSent = m_Sent;
    snapshot.PacketsFailed = m_Failed;
    snapshot.Resyncs = m_Resyncs;

    m_AdapterCommon->PublishPumpSnapshot(&snapshot);
}
