/*=============================================================================
 * AvrcpSession.cpp — AVCTP/AVRCP client thread (see header).
 *===========================================================================*/

#include "AvrcpSession.h"
#include "Adapter.h"

/* Declared in ntifs.h (which cannot be mixed with ntddk.h here); the kernel
 * exports it for waiting on a raw thread handle. */
extern "C" NTSYSAPI NTSTATUS NTAPI ZwWaitForSingleObject(
    _In_ HANDLE Handle, _In_ BOOLEAN Alertable,
    _In_opt_ PLARGE_INTEGER Timeout);

#define EAD_AVRCP_PSM            0x0017u
#define EAD_AVRCP_MTU_MIN        48u
#define EAD_AVRCP_MTU_MAX        672u

CAvrcpSession::CAvrcpSession()
{
    m_Transport = NULL;
    m_Fdo = NULL;
    m_Adapter = NULL;
    m_ServerEnabled = TRUE;
    m_Thread = NULL;
    KeInitializeEvent(&m_StopEvent, NotificationEvent, FALSE);
    KeInitializeEvent(&m_ReceiveEvent, NotificationEvent, FALSE);
    KeInitializeEvent(&m_DisconnectEvent, NotificationEvent, FALSE);
    KeInitializeEvent(&m_ConnectEvent, NotificationEvent, FALSE);
    KeInitializeEvent(&m_WorkEvent, NotificationEvent, FALSE);
    m_Stop = 0;
    KeInitializeSpinLock(&m_Lock);
    m_Channel = NULL;
    m_ReplyChannel = NULL;
    m_ServerHandle = NULL;
    m_ServerPeer = 0;
    m_PendingConnect = FALSE;
    m_PendingConnHandle = NULL;
    m_PendingConnAddr = 0;
    m_IncomingCount = 0;
    m_IncomingAttempts = 0;
    m_ServerRegistered = FALSE;
    m_Connected = FALSE;
    m_Volume = 0xFF;
    m_LastError = 0;
    m_RxCount = 0;
    m_TxCount = 0;
    m_Stage = 0;
    m_LastRx = 0;
    m_LastTx = 0;
    m_ReqVolPending = FALSE;
    m_ReqVolume = 0;
    m_CtVolRegister = FALSE;
    m_CtVolTl = 0;
    m_CtVolChannel = NULL;
    m_CtVolChangedPending = FALSE;
    m_CtVolChangedValue = 0;
    m_LastKey = 0;
    /* AVCTP 1.3+ 4-octet header is the norm for every AVRCP 1.4+ (absolute
     * volume) headset; the 3-octet legacy layout is only kept as a fallback
     * learned from the peer's own frames.  Starting at 3 octets would make
     * our first CT commands (capabilities / register-notification) look like
     * garbage to strict 1.4+ firmware before it ever talks to us. */
    m_AvctpHeaderLen = AVCTP_HEADER_LEN;
    m_Tl = 0;
    m_EventMask = 0;
    m_NeedVolRegister = FALSE;
}

CAvrcpSession::~CAvrcpSession()
{
    Stop();
}

NTSTATUS CAvrcpSession::Initialize(_In_ CA2dpBthTransport *Transport,
                                   _In_ PDEVICE_OBJECT Fdo,
                                   _In_ CAdapterCommon *Adapter,
                                   _In_ BOOLEAN ServerEnabled)
{
    if (Transport == NULL || Fdo == NULL) {
        return STATUS_INVALID_PARAMETER;
    }
    m_Transport = Transport;
    m_Fdo = Fdo;
    m_Adapter = Adapter;
    m_ServerEnabled = ServerEnabled;
    return STATUS_SUCCESS;
}

NTSTATUS CAvrcpSession::Start()
{
    NTSTATUS status;
    HANDLE threadHandle = NULL;

    if (m_Transport == NULL || m_Fdo == NULL) {
        return STATUS_INVALID_DEVICE_STATE;
    }
    if (m_Thread != NULL) {
        return STATUS_SUCCESS;
    }

    InterlockedExchange(&m_Stop, 0);
    KeClearEvent(&m_StopEvent);
    KeClearEvent(&m_ReceiveEvent);
    KeClearEvent(&m_DisconnectEvent);
    KeClearEvent(&m_ConnectEvent);

    status = PsCreateSystemThread(&threadHandle, THREAD_ALL_ACCESS, NULL,
                                  NULL, NULL, ThreadEntry, this);
    if (!NT_SUCCESS(status)) {
        return status;
    }

    status = ObReferenceObjectByHandle(threadHandle, THREAD_ALL_ACCESS, NULL,
                                       KernelMode, (PVOID *)&m_Thread, NULL);
    if (!NT_SUCCESS(status)) {
        m_Thread = NULL;
        InterlockedExchange(&m_Stop, 1);
        KeSetEvent(&m_StopEvent, IO_NO_INCREMENT, FALSE);
        (void)ZwWaitForSingleObject(threadHandle, FALSE, NULL);
        ZwClose(threadHandle);
        InterlockedExchange(&m_Stop, 0);
        KeClearEvent(&m_StopEvent);
        return status;
    }
    ZwClose(threadHandle);
    return STATUS_SUCCESS;
}

void CAvrcpSession::Stop()
{
    if (m_Thread == NULL) {
        return;
    }
    InterlockedExchange(&m_Stop, 1);
    KeSetEvent(&m_StopEvent, IO_NO_INCREMENT, FALSE);
    if (m_Transport != NULL) {
        m_Transport->CancelPending();
    }
    KeWaitForSingleObject(m_Thread, Executive, KernelMode, FALSE, NULL);
    ObDereferenceObject(m_Thread);
    m_Thread = NULL;

    CloseControl();
    if (m_ServerHandle != NULL && m_Transport != NULL) {
        (void)m_Transport->UnregisterServer(EAD_AVRCP_PSM, m_ServerPeer,
                                            m_ServerHandle);
        m_ServerHandle = NULL;
    }
}

void CAvrcpSession::SleepMs(_In_ ULONG Ms)
{
    LARGE_INTEGER interval;

    interval.QuadPart = -(LONGLONG)Ms * 10000LL;
    (void)KeWaitForSingleObject(&m_StopEvent, Executive, KernelMode, FALSE,
                                &interval);
}

void CAvrcpSession::RecordError(NTSTATUS Status)
{
    KIRQL oldIrql;

    KeAcquireSpinLock(&m_Lock, &oldIrql);
    m_LastError = (ULONG)Status;
    KeReleaseSpinLock(&m_Lock, oldIrql);
}

void CAvrcpSession::SetStage(_In_ ULONG Stage)
{
    KIRQL oldIrql;

    KeAcquireSpinLock(&m_Lock, &oldIrql);
    m_Stage = Stage;
    KeReleaseSpinLock(&m_Lock, oldIrql);
}

void CAvrcpSession::GetStatus(_Out_ EAD_AVRCP_STATE *Out)
{
    KIRQL oldIrql;

    if (Out == NULL) {
        return;
    }
    KeAcquireSpinLock(&m_Lock, &oldIrql);
    Out->Connected = m_Connected ? 1u : 0u;
    Out->Volume = m_Volume;
    Out->LastError = m_LastError;
    Out->RxCount = m_RxCount;
    Out->TxCount = m_TxCount;
    Out->Stage = m_Stage;
    Out->LastRx = m_LastRx;
    Out->LastTx = m_LastTx;
    Out->IncomingCount = m_IncomingCount;
    Out->IncomingAttempts = m_IncomingAttempts;
    Out->ServerRegistered = m_ServerRegistered ? 1u : 0u;
    Out->LastKey = (ULONG)m_LastKey;
    KeReleaseSpinLock(&m_Lock, oldIrql);
}

NTSTATUS CAvrcpSession::SetVolume(_In_ ULONG Volume)
{
    KIRQL oldIrql;
    BOOLEAN connected;

    if (Volume > 127u) {
        return STATUS_INVALID_PARAMETER;
    }
    KeAcquireSpinLock(&m_Lock, &oldIrql);
    connected = m_Connected;
    if (connected) {
        m_ReqVolume = Volume;
        m_ReqVolPending = TRUE;
    }
    KeReleaseSpinLock(&m_Lock, oldIrql);
    if (connected) {
        /* Wake the session thread now instead of waiting for its poll tick. */
        KeSetEvent(&m_WorkEvent, IO_NO_INCREMENT, FALSE);
    }
    /* m_Volume is only updated from the peer's replies/notifications so the
     * status reflects what the headset actually accepted. */
    return connected ? STATUS_SUCCESS : STATUS_DEVICE_NOT_CONNECTED;
}

void CAvrcpSession::QueueCtVolumeChanged(_In_ ULONG Volume)
{
    KIRQL oldIrql;
    BOOLEAN queued = FALSE;

    KeAcquireSpinLock(&m_Lock, &oldIrql);
    if (m_CtVolRegister) {
        m_CtVolChangedValue = Volume & 0x7Fu;
        m_CtVolChangedPending = TRUE;
        queued = TRUE;
    }
    KeReleaseSpinLock(&m_Lock, oldIrql);
    if (queued) {
        KeSetEvent(&m_WorkEvent, IO_NO_INCREMENT, FALSE);
    }
}

void CAvrcpSession::IndicationCallback(_In_opt_ PVOID Context,
                                       _In_ INDICATION_CODE Indication,
                                       _In_ PINDICATION_PARAMETERS Parameters)
{
    CAvrcpSession *session = (CAvrcpSession *)Context;

    if (session != NULL) {
        session->OnIndication(Indication, Parameters);
    }
}

void CAvrcpSession::OnIndication(_In_ INDICATION_CODE Indication,
                                 _In_ PINDICATION_PARAMETERS Parameters)
{
    UNREFERENCED_PARAMETER(Parameters);

    switch (Indication) {
    case IndicationRecvPacket:
        KeSetEvent(&m_ReceiveEvent, IO_NO_INCREMENT, FALSE);
        break;
    case IndicationRemoteDisconnect:
        KeSetEvent(&m_DisconnectEvent, IO_NO_INCREMENT, FALSE);
        break;
    default:
        break;
    }
}

void CAvrcpSession::ServerIndication(_In_opt_ PVOID Context,
                                     _In_ INDICATION_CODE Indication,
                                     _In_ PINDICATION_PARAMETERS Parameters)
{
    CAvrcpSession *session = (CAvrcpSession *)Context;
    KIRQL oldIrql;

    if (session == NULL || Parameters == NULL) {
        return;
    }
    if (Indication == IndicationRemoteConnect) {
        KeAcquireSpinLock(&session->m_Lock, &oldIrql);
        session->m_PendingConnHandle = Parameters->ConnectionHandle;
        session->m_PendingConnAddr = Parameters->BtAddress;
        session->m_PendingConnect = TRUE;
        session->m_IncomingAttempts++;
        KeReleaseSpinLock(&session->m_Lock, oldIrql);
        KeSetEvent(&session->m_ReceiveEvent, IO_NO_INCREMENT, FALSE);
        KeSetEvent(&session->m_ConnectEvent, IO_NO_INCREMENT, FALSE);
    }
    /* IndicationRemoteDisconnect belongs to the incoming channel; do not
     * signal m_DisconnectEvent, which tears down the outbound AVRCP session. */
}

_Function_class_(KSTART_ROUTINE)
void CAvrcpSession::ThreadEntry(_In_ PVOID Context)
{
    CAvrcpSession *session = (CAvrcpSession *)Context;

    if (session != NULL) {
        session->Run();
    }
    PsTerminateSystemThread(STATUS_SUCCESS);
}

void CAvrcpSession::CloseControl()
{
    L2CAP_CHANNEL_HANDLE handle = NULL;
    KIRQL oldIrql;

    KeAcquireSpinLock(&m_Lock, &oldIrql);
    handle = m_Channel;
    m_Channel = NULL;
    m_Connected = FALSE;
    KeReleaseSpinLock(&m_Lock, oldIrql);
    if (handle != NULL && m_Transport != NULL) {
        (void)m_Transport->CloseChannel(handle);
    }
}

NTSTATUS CAvrcpSession::SendFrame(_In_reads_bytes_(Length) const uint8_t *Data,
                                  _In_ ULONG Length)
{
    L2CAP_CHANNEL_HANDLE handle;
    KIRQL oldIrql;

    if (Data == NULL || Length == 0) {
        return STATUS_INVALID_PARAMETER;
    }
    KeAcquireSpinLock(&m_Lock, &oldIrql);
    handle = (m_ReplyChannel != NULL) ? m_ReplyChannel : m_Channel;
    KeReleaseSpinLock(&m_Lock, oldIrql);
    if (handle == NULL || m_Transport == NULL) {
        return STATUS_DEVICE_NOT_CONNECTED;
    }
    {
        NTSTATUS status;

        SetStage(7);
        status = m_Transport->Send(handle, Data, Length, 1000,
                                   EAD_BRB_SCOPE_CONTROL);
        KeAcquireSpinLock(&m_Lock, &oldIrql);
        m_TxCount++;
        if (!NT_SUCCESS(status)) {
            m_LastError = (ULONG)status;
        }
        KeReleaseSpinLock(&m_Lock, oldIrql);
        if (status == STATUS_DEVICE_NOT_CONNECTED ||
            status == STATUS_CONNECTION_DISCONNECTED) {
            KeSetEvent(&m_DisconnectEvent, IO_NO_INCREMENT, FALSE);
        }
        SetStage(5);
        return status;
    }
}

NTSTATUS CAvrcpSession::RecvFrameOn(_In_ L2CAP_CHANNEL_HANDLE Handle,
                                    _Out_writes_bytes_(Capacity) uint8_t *Buffer,
                                    _In_ ULONG Capacity, _In_ ULONG TimeoutMs,
                                    _Out_ ULONG *BytesReceived)
{
    NTSTATUS status;

    if (Handle == NULL || Buffer == NULL || BytesReceived == NULL ||
        m_Transport == NULL) {
        return STATUS_INVALID_PARAMETER;
    }
    *BytesReceived = 0;
    SetStage(6);
    status = m_Transport->Receive(Handle, Buffer, Capacity, TimeoutMs,
                                  BytesReceived);
    SetStage(5);
    return status;
}

NTSTATUS CAvrcpSession::RecvFrame(_Out_writes_bytes_(Capacity) uint8_t *Buffer,
                                  _In_ ULONG Capacity, _In_ ULONG TimeoutMs,
                                  _Out_ ULONG *BytesReceived)
{
    L2CAP_CHANNEL_HANDLE handle;
    KIRQL oldIrql;

    if (Buffer == NULL || BytesReceived == NULL) {
        return STATUS_INVALID_PARAMETER;
    }
    *BytesReceived = 0;
    KeAcquireSpinLock(&m_Lock, &oldIrql);
    handle = m_Channel;
    KeReleaseSpinLock(&m_Lock, oldIrql);
    if (handle == NULL || m_Transport == NULL) {
        return STATUS_DEVICE_NOT_CONNECTED;
    }
    return RecvFrameOn(handle, Buffer, Capacity, TimeoutMs, BytesReceived);
}

void CAvrcpSession::HandleFrameOn(_In_reads_bytes_(Length) const uint8_t *Buffer,
                                  _In_ ULONG Length,
                                  _In_ L2CAP_CHANNEL_HANDLE Source)
{
    m_ReplyChannel = Source;
    HandleFrame(Buffer, Length);
    m_ReplyChannel = NULL;
}

uint8_t CAvrcpSession::NextTl()
{
    m_Tl = (uint8_t)((m_Tl + 1) & 0x0F);
    return m_Tl;
}

void CAvrcpSession::SendVendorTl(uint8_t Tl, uint8_t Cr, uint8_t Ctype,
                                 uint8_t PduId, uint8_t PacketType,
                                 const uint8_t *Params, size_t ParamsLen)
{
    uint8_t frame[128];
    int built;
    KIRQL oldIrql;

    built = avrcp_build_vendordep_len(frame, sizeof(frame), Tl, Cr, Ctype,
                                      PduId, PacketType, Params, ParamsLen,
                                      m_AvctpHeaderLen);
    if (built > 0) {
        KeAcquireSpinLock(&m_Lock, &oldIrql);
        m_LastTx = ((ULONG)PduId << 8) | (ULONG)Ctype;
        KeReleaseSpinLock(&m_Lock, oldIrql);
        (void)SendFrame(frame, (ULONG)built);
    }
}

void CAvrcpSession::SendVendor(uint8_t Cr, uint8_t Ctype, uint8_t PduId,
                               uint8_t PacketType, const uint8_t *Params,
                               size_t ParamsLen)
{
    SendVendorTl(NextTl(), Cr, Ctype, PduId, PacketType, Params, ParamsLen);
}

void CAvrcpSession::SendPassthroughResponse(uint8_t Tl, uint8_t Ctype,
                                            uint8_t OpState, uint8_t DataLen)
{
    uint8_t frame[16];
    uint8_t payload[2];
    uint8_t hlen = m_AvctpHeaderLen;

    payload[0] = OpState;
    payload[1] = DataLen;
    if (avctp_build_header_len(frame, sizeof(frame), Tl, AVCTP_PKT_SINGLE,
                               AVCTP_CR_RESPONSE, AVCTP_PID_AVRCP,
                               hlen) != 0 ||
        avc_build_header(frame + hlen,
                         sizeof(frame) - hlen,
                         Ctype, AVC_SUBUNIT_PANEL, 0,
                         AVC_OP_PASSTHROUGH) != 0) {
        return;
    }
    frame[hlen + AVC_HEADER_LEN + 0] = payload[0];
    frame[hlen + AVC_HEADER_LEN + 1] = payload[1];
    (void)SendFrame(frame, (ULONG)(hlen + AVC_HEADER_LEN + 2));
}

void CAvrcpSession::Run()
{
    while (!Stopping()) {
        BTH_ADDR peer = 0;
        NTSTATUS status;
        L2CAP_CHANNEL_HANDLE handle = NULL;
        KIRQL setupIrql;
        ULONG waitIter;
        BOOLEAN channelIncoming = FALSE;

        SetStage(1);
        if (m_Transport == NULL || !m_Transport->IsReady()) {
            SleepMs(200);
            continue;
        }
        SetStage(2);
        status = m_Transport->GetPeerAddress(&peer);
        if (!NT_SUCCESS(status)) {
            SleepMs(200);
            continue;
        }
        SetStage(3);
        if (m_ServerEnabled && m_ServerHandle == NULL) {
            PVOID serverHandle = NULL;
            NTSTATUS srvStatus = m_Transport->RegisterServer(
                EAD_AVRCP_PSM, peer, ServerIndication, this, m_Fdo,
                &serverHandle);
            if (NT_SUCCESS(srvStatus)) {
                m_ServerHandle = serverHandle;
                m_ServerPeer = peer;
                KeAcquireSpinLock(&m_Lock, &setupIrql);
                m_ServerRegistered = TRUE;
                KeReleaseSpinLock(&m_Lock, setupIrql);
            }
        }

        /* Prefer the headset-initiated AVCTP channel (the headset acts as CT
         * and opens PSM 0x17 itself); give it a short window before falling
         * back to an outbound open.  Only one channel is kept active. */
        for (waitIter = 0; waitIter < 60 && !Stopping(); waitIter++) {
            BOOLEAN pendingConnect;
            L2CAP_CHANNEL_HANDLE pendingHandle;
            BTH_ADDR pendingAddr;

            KeAcquireSpinLock(&m_Lock, &setupIrql);
            pendingConnect = m_PendingConnect;
            pendingHandle = m_PendingConnHandle;
            pendingAddr = m_PendingConnAddr;
            if (pendingConnect) {
                m_PendingConnect = FALSE;
                m_PendingConnHandle = NULL;
            }
            KeReleaseSpinLock(&m_Lock, setupIrql);

            if (pendingConnect && pendingHandle != NULL &&
                m_Transport != NULL && m_ServerEnabled) {
                L2CAP_CHANNEL_HANDLE accepted = NULL;
                if (NT_SUCCESS(m_Transport->AcceptChannel(
                        pendingAddr, pendingHandle, EAD_AVRCP_MTU_MIN,
                        EAD_AVRCP_MTU_MAX, TRUE, IndicationCallback, this,
                        m_Fdo,
                        &accepted)) && accepted != NULL) {
                    handle = accepted;
                    channelIncoming = TRUE;
                    KeAcquireSpinLock(&m_Lock, &setupIrql);
                    m_IncomingCount++;
                    KeReleaseSpinLock(&m_Lock, setupIrql);
                    break;
                }
            }
            SleepMs(20);
        }

        if (handle == NULL) {
            /* Both variants request indications so receives are event
             * driven; the retry exists for ports that dislike the MTU range
             * BRB shape, not for callback-less operation. */
            status = m_Transport->OpenChannel(EAD_AVRCP_PSM, peer,
                                              EAD_AVRCP_MTU_MIN,
                                              EAD_AVRCP_MTU_MAX,
                                              TRUE, IndicationCallback, this,
                                              m_Fdo, &handle, 4000);
            if (!NT_SUCCESS(status)) {
                handle = NULL;
                status = m_Transport->OpenChannel(EAD_AVRCP_PSM, peer, 672,
                                                  672, TRUE, IndicationCallback,
                                                  this, m_Fdo, &handle, 4000);
            }
            if (!NT_SUCCESS(status) || handle == NULL) {
                RecordError(status);
                SleepMs(500);
                continue;
            }
        }

        {
            KeAcquireSpinLock(&m_Lock, &setupIrql);
            m_Channel = handle;
            m_Connected = TRUE;
            m_Volume = 0xFF;
            m_RxCount = 0;
            m_LastRx = 0;
            m_LastTx = 0;
            m_LastError = 0;
            m_ReqVolPending = FALSE;
            m_CtVolRegister = FALSE;
            m_CtVolChannel = NULL;
            m_CtVolChangedPending = FALSE;
            m_PendingConnect = FALSE;
            m_PendingConnHandle = NULL;
            KeReleaseSpinLock(&m_Lock, setupIrql);
        }
        /* A disconnect from the previous connection stays signaled across
         * reconnects; clear it before waiting on the new channel. */
        KeClearEvent(&m_DisconnectEvent);
        KeClearEvent(&m_ReceiveEvent);
        m_Tl = 0;
        m_EventMask = 0;
        m_NeedVolRegister = FALSE;
        m_AvctpHeaderLen = AVCTP_HEADER_LEN;
        SetStage(4);

        {
            uint8_t param[1] = { AVRCP_CAP_EVENTS_SUPPORTED };
            SendVendor(AVCTP_CR_COMMAND, AVC_CTYPE_STATUS,
                       AVRCP_PDU_GET_CAPABILITIES, AVRCP_PACKET_SINGLE,
                       param, 1);
        }
        /* Register unconditionally: some headsets omit/garble the
         * capabilities response, and a rejected registration is harmless. */
        m_NeedVolRegister = TRUE;

        for (;;) {
            KIRQL oldIrql;
            BOOLEAN doVol = FALSE;
            ULONG vol = 0;
            uint8_t buf[512];
            ULONG got = 0;
            PVOID waitObjects[3];
            LARGE_INTEGER waitTimeout;
            NTSTATUS waitStatus;

            if (Stopping()) {
                break;
            }
            SetStage(5);

            KeAcquireSpinLock(&m_Lock, &oldIrql);
            if (m_ReqVolPending) {
                m_ReqVolPending = FALSE;
                doVol = TRUE;
                vol = m_ReqVolume;
            }
            KeReleaseSpinLock(&m_Lock, oldIrql);

            /* The headset may open its own AVCTP channel after A2DP starts
             * (media keys/volume buttons are sent as CT there).  When that
             * happens, accept it and switch the session to it; close the
             * outbound fallback channel. */
            if (!channelIncoming && m_ServerEnabled && m_Transport != NULL) {
                BOOLEAN pendingConnect;
                L2CAP_CHANNEL_HANDLE pendingHandle;
                BTH_ADDR pendingAddr;

                KeAcquireSpinLock(&m_Lock, &oldIrql);
                pendingConnect = m_PendingConnect;
                pendingHandle = m_PendingConnHandle;
                pendingAddr = m_PendingConnAddr;
                if (pendingConnect) {
                    m_PendingConnect = FALSE;
                    m_PendingConnHandle = NULL;
                }
                KeReleaseSpinLock(&m_Lock, oldIrql);

                if (pendingConnect && pendingHandle != NULL) {
                    L2CAP_CHANNEL_HANDLE accepted = NULL;
                    if (NT_SUCCESS(m_Transport->AcceptChannel(
                            pendingAddr, pendingHandle, EAD_AVRCP_MTU_MIN,
                            EAD_AVRCP_MTU_MAX, TRUE, IndicationCallback, this,
                            m_Fdo,
                            &accepted)) && accepted != NULL) {
                        L2CAP_CHANNEL_HANDLE old;
                        KeAcquireSpinLock(&m_Lock, &oldIrql);
                        old = m_Channel;
                        m_Channel = accepted;
                        m_Connected = TRUE;
                        m_Volume = 0xFF;
                        m_RxCount = 0;
                        m_LastRx = 0;
                        m_LastTx = 0;
                        m_LastError = 0;
                        m_ReqVolPending = FALSE;
                        m_CtVolRegister = FALSE;
                        m_CtVolChannel = NULL;
                        m_CtVolChangedPending = FALSE;
                        m_IncomingCount++;
                        KeReleaseSpinLock(&m_Lock, oldIrql);
                        if (old != NULL) {
                            (void)m_Transport->CloseChannel(old);
                        }
                        KeClearEvent(&m_DisconnectEvent);
                        KeClearEvent(&m_ReceiveEvent);
                        m_Tl = 0;
                        m_AvctpHeaderLen = AVCTP_HEADER_LEN;
                        m_NeedVolRegister = TRUE;
                        channelIncoming = TRUE;
                        {
                            uint8_t cap[1] = { AVRCP_CAP_EVENTS_SUPPORTED };
                            SendVendor(AVCTP_CR_COMMAND, AVC_CTYPE_STATUS,
                                       AVRCP_PDU_GET_CAPABILITIES,
                                       AVRCP_PACKET_SINGLE, cap, 1);
                        }
                        continue;
                    }
                }
            }

            if (doVol) {
                uint8_t param[1];
                param[0] = (uint8_t)(vol & 0x7Fu);
                SendVendor(AVCTP_CR_COMMAND, AVC_CTYPE_CONTROL,
                           AVRCP_PDU_SET_ABSOLUTE_VOLUME, AVRCP_PACKET_SINGLE,
                           param, 1);
            }
            if (m_NeedVolRegister) {
                uint8_t param[5] = {
                    AVRCP_EVENT_VOLUME_CHANGED, 0, 0, 0, 0
                };
                SendVendor(AVCTP_CR_COMMAND, AVC_CTYPE_NOTIFY,
                           AVRCP_PDU_REGISTER_NOTIFICATION,
                           AVRCP_PACKET_SINGLE, param, 5);
                m_NeedVolRegister = FALSE;
            }

            /* Headset-initiated (CT) VOLUME_CHANGED notification: the CT
             * registered on us as TG; tell it when the Windows endpoint
             * volume changes. */
            {
                BOOLEAN sendCtVol = FALSE;
                ULONG ctVol = 0;
                uint8_t ctTl = 0;
                L2CAP_CHANNEL_HANDLE ctChannel = NULL;

                KeAcquireSpinLock(&m_Lock, &oldIrql);
                if (m_CtVolChangedPending && m_CtVolRegister) {
                    sendCtVol = TRUE;
                    ctVol = m_CtVolChangedValue;
                    ctTl = m_CtVolTl;
                    ctChannel = m_CtVolChannel;
                    m_CtVolChangedPending = FALSE;
                    m_CtVolRegister = FALSE;
                }
                KeReleaseSpinLock(&m_Lock, oldIrql);
                if (sendCtVol) {
                    uint8_t param[2];
                    param[0] = AVRCP_EVENT_VOLUME_CHANGED;
                    param[1] = (uint8_t)(ctVol & 0x7Fu);
                    m_ReplyChannel = ctChannel;
                    SendVendorTl(ctTl, AVCTP_CR_RESPONSE, AVC_CTYPE_CHANGED,
                                 AVRCP_PDU_REGISTER_NOTIFICATION,
                                 AVRCP_PACKET_SINGLE, param, 2);
                    m_ReplyChannel = NULL;
                }
            }

            waitObjects[0] = &m_ReceiveEvent;
            waitObjects[1] = &m_StopEvent;
            waitObjects[2] = &m_DisconnectEvent;
            waitObjects[3] = &m_WorkEvent;
            /* Command slots wake m_WorkEvent, data wakes m_ReceiveEvent;
             * the timeout is only a keepalive, not the response latency. */
            waitTimeout.QuadPart = -1000LL * 10000LL;
            waitStatus = KeWaitForMultipleObjects(4, waitObjects, WaitAny,
                                                  Executive, KernelMode, FALSE,
                                                  &waitTimeout, NULL);
            if (waitStatus == STATUS_WAIT_1 || waitStatus == STATUS_WAIT_2) {
                break;
            }
            if (waitStatus == STATUS_WAIT_0) {
                KeClearEvent(&m_ReceiveEvent);
            }
            if (waitStatus == STATUS_WAIT_3) {
                KeClearEvent(&m_WorkEvent);
            }
            KeClearEvent(&m_ConnectEvent);

            status = RecvFrame(buf, sizeof(buf), 20, &got);
            if (status == STATUS_IO_TIMEOUT || status == STATUS_TIMEOUT ||
                status == STATUS_TOO_LATE) {
                /* no frame this tick */
            } else if (!NT_SUCCESS(status)) {
                RecordError(status);
                break;
            } else if (got > 0) {
                HandleFrameOn(buf, got, m_Channel);
            }
        }

        SetStage(8);
        CloseControl();
        SleepMs(500);
    }
}

void CAvrcpSession::HandleFrame(const uint8_t *Buffer, ULONG Length)
{
    avctp_msg_t msg;
    uint8_t ctype = 0, stype = 0, sid = 0, opcode = 0;
    KIRQL oldIrql;

    if (avctp_parse_header(Buffer, Length, &msg) != 0 ||
        msg.pid != AVCTP_PID_AVRCP ||
        msg.packet_type != AVCTP_PKT_SINGLE) {
        return;
    }
    if (msg.header_len == AVCTP_HEADER_LEN ||
        msg.header_len == AVCTP_HEADER_LEN_LEGACY) {
        m_AvctpHeaderLen = msg.header_len;
    }
    KeAcquireSpinLock(&m_Lock, &oldIrql);
    m_RxCount++;
    KeReleaseSpinLock(&m_Lock, oldIrql);

    if (msg.payload_len < AVC_HEADER_LEN ||
        avc_parse_header(msg.payload, msg.payload_len, &ctype, &stype, &sid,
                         &opcode) != 0) {
        return;
    }
    KeAcquireSpinLock(&m_Lock, &oldIrql);
    m_LastRx = ((ULONG)opcode << 8) | (ULONG)ctype;
    KeReleaseSpinLock(&m_Lock, oldIrql);

    if (msg.cr == AVCTP_CR_COMMAND) {
        if (opcode == AVC_OP_PASSTHROUGH) {
            if (msg.payload_len >= AVC_HEADER_LEN + 2) {
                uint8_t opState = msg.payload[AVC_HEADER_LEN];
                uint8_t dataLen = msg.payload[AVC_HEADER_LEN + 1];
                uint8_t op = (uint8_t)(opState & 0x7Fu);
                BOOLEAN release = (opState & AVC_PASSTHROUGH_RELEASE) != 0;

                KeAcquireSpinLock(&m_Lock, &oldIrql);
                if (!release) {
                    m_LastKey = op;
                }
                KeReleaseSpinLock(&m_Lock, oldIrql);
                if (m_Adapter != NULL) {
                    /* Volume keys step our own endpoint volume (the headset
                     * then follows via SET_ABSOLUTE_VOLUME).  Routing them
                     * through HID would move the system *default* endpoint,
                     * which is not necessarily ours. */
                    if (op == AVC_OP_VOLUME_UP || op == AVC_OP_VOLUME_DOWN ||
                        op == AVC_OP_MUTE) {
                        m_Adapter->OnAvrcpVolumeButton(op, release);
                    } else {
                        m_Adapter->SendMediaKey(op, release);
                    }
                }
                SendPassthroughResponse(msg.transaction_label,
                                        AVC_CTYPE_ACCEPTED, opState, dataLen);
            }
            return;
        }
        if (opcode == AVC_OP_VENDORDEP) {
            avrcp_msg_t pdu;
            if (msg.payload_len >= AVC_HEADER_LEN + AVRCP_HEADER_LEN &&
                avrcp_parse_pdu(msg.payload + AVC_HEADER_LEN,
                                msg.payload_len - AVC_HEADER_LEN, &pdu) == 0) {
                HandleVendorCommand(msg.transaction_label, ctype, &pdu);
            }
            return;
        }
        if (opcode == AVC_OP_UNITINFO || opcode == AVC_OP_SUBUNITINFO) {
            uint8_t frame[16];
            uint8_t hlen = m_AvctpHeaderLen;
            if (avctp_build_header_len(frame, sizeof(frame),
                                       msg.transaction_label,
                                       AVCTP_PKT_SINGLE, AVCTP_CR_RESPONSE,
                                       AVCTP_PID_AVRCP, hlen) == 0) {
                frame[hlen + 0] = AVC_CTYPE_STABLE;
                frame[hlen + 1] = 0xFF;    /* unit */
                frame[hlen + 2] = opcode;
                frame[hlen + 3] = 0x07;
                frame[hlen + 4] = (uint8_t)(AVC_SUBUNIT_PANEL << 3);
                frame[hlen + 5] = 0xFF;
                frame[hlen + 6] = 0xFF;
                frame[hlen + 7] = 0xFF;
                (void)SendFrame(frame, (ULONG)(hlen + 8));
            }
            return;
        }
        {
            uint8_t frame[12];
            uint8_t hlen = m_AvctpHeaderLen;
            if (avctp_build_header_len(frame, sizeof(frame),
                                       msg.transaction_label,
                                       AVCTP_PKT_SINGLE, AVCTP_CR_RESPONSE,
                                       AVCTP_PID_AVRCP, hlen) == 0 &&
                avc_build_header(frame + hlen,
                                 sizeof(frame) - hlen,
                                 AVC_CTYPE_NOT_IMPLEMENTED, stype, sid,
                                 opcode) == 0) {
                (void)SendFrame(frame, (ULONG)(hlen + AVC_HEADER_LEN));
            }
        }
        return;
    }

    if (msg.cr == AVCTP_CR_RESPONSE && opcode == AVC_OP_VENDORDEP &&
        msg.payload_len >= AVC_HEADER_LEN + AVRCP_HEADER_LEN) {
        avrcp_msg_t pdu;
        if (avrcp_parse_pdu(msg.payload + AVC_HEADER_LEN,
                            msg.payload_len - AVC_HEADER_LEN, &pdu) == 0) {
            HandleVendorResponse(msg.transaction_label, ctype, &pdu);
        }
    }
}

void CAvrcpSession::HandleVendorCommand(uint8_t Tl, uint8_t Ctype,
                                        const avrcp_msg_t *Pdu)
{
    uint8_t resp[16];
    size_t respLen = 0;
    uint8_t respType = AVC_CTYPE_STABLE;
    KIRQL oldIrql;

    UNREFERENCED_PARAMETER(Ctype);
    KeAcquireSpinLock(&m_Lock, &oldIrql);
    m_LastRx = ((ULONG)Pdu->pdu_id << 8) | (ULONG)Ctype;
    KeReleaseSpinLock(&m_Lock, oldIrql);

    switch (Pdu->pdu_id) {
    case AVRCP_PDU_GET_CAPABILITIES:
        if (Pdu->params_len < 1) {
            resp[0] = AVRCP_STATUS_INVALID_PARAM;
            respLen = 1;
            respType = AVC_CTYPE_REJECTED;
            break;
        }
        if (Pdu->params[0] == AVRCP_CAP_COMPANY_ID) {
            resp[0] = AVRCP_CAP_COMPANY_ID;
            resp[1] = 1;
            resp[2] = 0x00;
            resp[3] = 0x19;
            resp[4] = 0x58;
            respLen = 5;
        } else if (Pdu->params[0] == AVRCP_CAP_EVENTS_SUPPORTED) {
            resp[0] = AVRCP_CAP_EVENTS_SUPPORTED;
            resp[1] = 3;
            resp[2] = AVRCP_EVENT_PLAYBACK_STATUS_CHANGED;
            resp[3] = AVRCP_EVENT_TRACK_CHANGED;
            resp[4] = AVRCP_EVENT_VOLUME_CHANGED;
            respLen = 5;
        } else {
            resp[0] = AVRCP_STATUS_INVALID_PARAM;
            respLen = 1;
            respType = AVC_CTYPE_REJECTED;
        }
        break;

    case AVRCP_PDU_REGISTER_NOTIFICATION:
        if (Pdu->params_len < 1) {
            resp[0] = AVRCP_STATUS_INVALID_PARAM;
            respLen = 1;
            respType = AVC_CTYPE_REJECTED;
            break;
        }
        resp[0] = Pdu->params[0];
        if (Pdu->params[0] == AVRCP_EVENT_PLAYBACK_STATUS_CHANGED) {
            resp[1] = 0x00;     /* stopped */
            respLen = 2;
        } else if (Pdu->params[0] == AVRCP_EVENT_TRACK_CHANGED) {
            RtlZeroMemory(resp, 9);
            resp[0] = AVRCP_EVENT_TRACK_CHANGED;
            respLen = 9;
        } else if (Pdu->params[0] == AVRCP_EVENT_VOLUME_CHANGED) {
            ULONG vol = (m_Adapter != NULL)
                            ? m_Adapter->GetEndpointAvrcpVolume() : 0;
            resp[1] = (uint8_t)(vol & 0x7Fu);
            respLen = 2;
            KeAcquireSpinLock(&m_Lock, &oldIrql);
            m_CtVolRegister = TRUE;
            m_CtVolTl = Tl;
            m_CtVolChannel = m_ReplyChannel;
            m_CtVolChangedPending = FALSE;
            KeReleaseSpinLock(&m_Lock, oldIrql);
        } else {
            resp[0] = AVRCP_STATUS_INVALID_PARAM;
            respLen = 1;
            respType = AVC_CTYPE_REJECTED;
        }
        if (respType == AVC_CTYPE_STABLE) {
            respType = AVC_CTYPE_INTERIM;
        }
        break;

    case AVRCP_PDU_SET_ABSOLUTE_VOLUME:
        if (Pdu->params_len < 1) {
            resp[0] = AVRCP_STATUS_INVALID_PARAM;
            respLen = 1;
            respType = AVC_CTYPE_REJECTED;
            break;
        }
        resp[0] = (uint8_t)(Pdu->params[0] & 0x7Fu);
        respLen = 1;
        respType = AVC_CTYPE_ACCEPTED;
        KeAcquireSpinLock(&m_Lock, &oldIrql);
        m_Volume = resp[0];
        KeReleaseSpinLock(&m_Lock, oldIrql);
        if (m_Adapter != NULL) {
            m_Adapter->OnAvrcpVolumeFromRemote(resp[0]);
        }
        break;

    case AVRCP_PDU_GET_PLAY_STATUS:
        resp[0] = 0xFF;
        resp[1] = 0xFF;
        resp[2] = 0xFF;
        resp[3] = 0xFF;
        resp[4] = 0xFF;
        resp[5] = 0xFF;
        resp[6] = 0xFF;
        resp[7] = 0xFF;
        resp[8] = 0x00;         /* stopped */
        respLen = 9;
        break;

    case AVRCP_PDU_GET_ELEMENT_ATTRIBUTES:
        resp[0] = 0;            /* no attributes: no metadata */
        respLen = 1;
        break;

    case AVRCP_PDU_INFORM_DISPLAYABLE_CHARSET:
    case AVRCP_PDU_INFORM_BATTERY_STATUS_OF_CT:
        respLen = 0;
        respType = AVC_CTYPE_ACCEPTED;
        break;

    case AVRCP_PDU_LIST_PLAYER_ATTRIBUTES:
        resp[0] = 4;
        resp[1] = 0x01;         /* equalizer */
        resp[2] = 0x02;         /* repeat */
        resp[3] = 0x03;         /* shuffle */
        resp[4] = 0x04;         /* scanning */
        respLen = 5;
        break;

    case AVRCP_PDU_GET_CURRENT_PLAYER_VALUE:
        resp[0] = AVRCP_STATUS_INVALID_COMMAND;
        respLen = 1;
        respType = AVC_CTYPE_REJECTED;
        break;

    case AVRCP_PDU_SET_PLAYER_VALUE:
        resp[0] = AVRCP_STATUS_INVALID_PARAM;
        respLen = 1;
        respType = AVC_CTYPE_REJECTED;
        break;

    case AVRCP_PDU_REQUEST_CONTINUING:
    case AVRCP_PDU_ABORT_CONTINUING:
        return;

    default:
        resp[0] = AVRCP_STATUS_INVALID_COMMAND;
        respLen = 1;
        respType = AVC_CTYPE_REJECTED;
        break;
    }

    SendVendorTl(Tl, AVCTP_CR_RESPONSE, respType, Pdu->pdu_id,
                 AVRCP_PACKET_SINGLE, resp, respLen);
}

void CAvrcpSession::HandleVendorResponse(uint8_t Tl, uint8_t Ctype,
                                         const avrcp_msg_t *Pdu)
{
    KIRQL oldIrql;

    UNREFERENCED_PARAMETER(Tl);
    KeAcquireSpinLock(&m_Lock, &oldIrql);
    m_LastRx = ((ULONG)Pdu->pdu_id << 8) | (ULONG)Ctype;
    KeReleaseSpinLock(&m_Lock, oldIrql);

    if (Pdu->pdu_id == AVRCP_PDU_GET_CAPABILITIES) {
        if (Ctype == AVC_CTYPE_REJECTED ||
            Ctype == AVC_CTYPE_NOT_IMPLEMENTED) {
            return;
        }
        if (Pdu->params_len >= 2 &&
            Pdu->params[0] == AVRCP_CAP_EVENTS_SUPPORTED) {
            ULONG mask = 0;
            size_t count = Pdu->params[1];
            size_t i;
            for (i = 0; i < count && 2u + i < Pdu->params_len; i++) {
                uint8_t event = Pdu->params[2u + i];
                if (event < 32u) {
                    mask |= (1UL << event);
                }
            }
            m_EventMask = mask;
            if ((mask & (1UL << AVRCP_EVENT_VOLUME_CHANGED)) != 0) {
                m_NeedVolRegister = TRUE;
            }
        }
        return;
    }

    if (Pdu->pdu_id == AVRCP_PDU_REGISTER_NOTIFICATION) {
        if (Pdu->params_len >= 2 &&
            Pdu->params[0] == AVRCP_EVENT_VOLUME_CHANGED) {
            if (Ctype == AVC_CTYPE_INTERIM || Ctype == AVC_CTYPE_CHANGED) {
                ULONG vol = (ULONG)(Pdu->params[1] & 0x7Fu);
                KeAcquireSpinLock(&m_Lock, &oldIrql);
                m_Volume = vol;
                KeReleaseSpinLock(&m_Lock, oldIrql);
                if (Ctype == AVC_CTYPE_CHANGED) {
                    /* Registration is consumed by a changed notification. */
                    m_NeedVolRegister = TRUE;
                }
                if (m_Adapter != NULL) {
                    m_Adapter->OnAvrcpVolumeFromRemote(vol);
                }
            }
        }
        return;
    }

    if (Pdu->pdu_id == AVRCP_PDU_SET_ABSOLUTE_VOLUME) {
        if (Ctype == AVC_CTYPE_ACCEPTED && Pdu->params_len >= 1) {
            KeAcquireSpinLock(&m_Lock, &oldIrql);
            m_Volume = (ULONG)(Pdu->params[0] & 0x7Fu);
            KeReleaseSpinLock(&m_Lock, oldIrql);
        }
        return;
    }
}
