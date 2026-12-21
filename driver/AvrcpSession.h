/*=============================================================================
 * AvrcpSession.h — minimal AVRCP (AVCTP PSM 0x17) client for volume sync and
 * media-key commands.  Clean-room from public AVCTP 1.4 / AVRCP 1.4/1.6 specs.
 *
 * Stage 1 (0.1.0.43): connect the AVRCP control channel, perform CT
 * GetCapabilities + RegisterNotification(EVENT_VOLUME_CHANGED), expose the
 * headset volume and let the control interface send SetAbsoluteVolume; answer
 * basic TG commands (capabilities/notifications/play status) and accept
 * passthrough buttons.
 *===========================================================================*/

#ifndef _EAD_AVRCPSESSION_H_
#define _EAD_AVRCPSESSION_H_

#include "EadA2dp.h"
#include "BthTransport.h"
#include <avrcp.h>

class CAdapterCommon;

/* Snapshot of the AVRCP session state, filled under the session lock. */
typedef struct _EAD_AVRCP_STATE {
    ULONG Connected;         /* 1 = AVCTP control channel is up */
    ULONG Volume;            /* 0..127, 0xFF unknown */
    ULONG LastError;         /* last NTSTATUS from the AVRCP thread */
    ULONG RxCount;            /* AVCTP frames received */
    ULONG TxCount;            /* AVCTP frames sent */
    ULONG Stage;             /* thread stage (diagnostic) */
    ULONG LastRx;            /* (pdu/opcode << 8) | ctype of last RX frame */
    ULONG LastTx;            /* (pdu << 8) | ctype of last TX frame */
    ULONG IncomingCount;     /* accepted headset-initiated channels */
    ULONG IncomingAttempts;  /* headset-initiated connect indications */
    ULONG ServerRegistered;  /* 1 = PSM 0x17 L2CAP server registered */
    ULONG LastKey;           /* last passthrough op (7-bit), 0 = none */
} EAD_AVRCP_STATE, *PEAD_AVRCP_STATE;

class CAvrcpSession
{
public:
    CAvrcpSession();
    ~CAvrcpSession();

    NTSTATUS Initialize(_In_ CA2dpBthTransport *Transport,
                        _In_ PDEVICE_OBJECT Fdo,
                        _In_ CAdapterCommon *Adapter,
                        _In_ BOOLEAN ServerEnabled);
    NTSTATUS Start();
    void     Stop();

    void     GetStatus(_Out_ EAD_AVRCP_STATE *Out);
    NTSTATUS SetVolume(_In_ ULONG Volume);
    void     QueueCtVolumeChanged(_In_ ULONG Volume);

private:
    _Function_class_(KSTART_ROUTINE)
    static VOID ThreadEntry(_In_ PVOID Context);
    static void IndicationCallback(_In_opt_ PVOID Context,
                                   _In_ INDICATION_CODE Indication,
                                   _In_ PINDICATION_PARAMETERS Parameters);
    static void ServerIndication(_In_opt_ PVOID Context,
                                 _In_ INDICATION_CODE Indication,
                                 _In_ PINDICATION_PARAMETERS Parameters);
    void OnIndication(_In_ INDICATION_CODE Indication,
                      _In_ PINDICATION_PARAMETERS Parameters);
    void Run();
    void CloseControl();
    NTSTATUS SendFrame(_In_reads_bytes_(Length) const uint8_t *Data,
                       _In_ ULONG Length);
    NTSTATUS RecvFrame(_Out_writes_bytes_(Capacity) uint8_t *Buffer,
                       _In_ ULONG Capacity, _In_ ULONG TimeoutMs,
                       _Out_ ULONG *BytesReceived);
    NTSTATUS RecvFrameOn(_In_ L2CAP_CHANNEL_HANDLE Handle,
                         _Out_writes_bytes_(Capacity) uint8_t *Buffer,
                         _In_ ULONG Capacity, _In_ ULONG TimeoutMs,
                         _Out_ ULONG *BytesReceived);
    void HandleFrameOn(_In_reads_bytes_(Length) const uint8_t *Buffer,
                       _In_ ULONG Length, _In_ L2CAP_CHANNEL_HANDLE Source);
    void HandleFrame(const uint8_t *Buffer, ULONG Length);
    uint8_t NextTl();
    void SendVendor(uint8_t Cr, uint8_t Ctype, uint8_t PduId,
                    uint8_t PacketType, const uint8_t *Params,
                    size_t ParamsLen);
    void SendVendorTl(uint8_t Tl, uint8_t Cr, uint8_t Ctype, uint8_t PduId,
                      uint8_t PacketType, const uint8_t *Params,
                      size_t ParamsLen);
    void SendPassthroughResponse(uint8_t Tl, uint8_t Ctype,
                                 uint8_t OpState, uint8_t DataLen);
    void HandleVendorCommand(uint8_t Tl, uint8_t Ctype,
                             const avrcp_msg_t *Pdu);
    void HandleVendorResponse(uint8_t Tl, uint8_t Ctype,
                              const avrcp_msg_t *Pdu);
    void RecordError(NTSTATUS Status);
    void SetStage(_In_ ULONG Stage);
    void SleepMs(_In_ ULONG Ms);
    BOOLEAN Stopping() const { return m_Stop != 0; }

    CA2dpBthTransport  *m_Transport;
    PDEVICE_OBJECT      m_Fdo;
    CAdapterCommon     *m_Adapter;     /* weak; outlives the session */
    BOOLEAN             m_ServerEnabled;
    PETHREAD            m_Thread;
    KEVENT              m_StopEvent;
    KEVENT              m_ReceiveEvent;
    KEVENT              m_DisconnectEvent;
    KEVENT              m_ConnectEvent;
    KEVENT              m_WorkEvent;     /* a command slot was filled */
    volatile LONG       m_Stop;

    /* --- Shared with the IOCTL/property threads: guarded by m_Lock. --- */
    KSPIN_LOCK          m_Lock;
    L2CAP_CHANNEL_HANDLE m_Channel;
    PVOID               m_ServerHandle;
    BTH_ADDR            m_ServerPeer;
    BOOLEAN             m_PendingConnect;
    L2CAP_CHANNEL_HANDLE m_PendingConnHandle;
    BTH_ADDR            m_PendingConnAddr;
    BOOLEAN             m_Connected;
    ULONG               m_Volume;      /* 0..127, 0xFF unknown */
    ULONG               m_LastError;
    ULONG               m_RxCount;
    ULONG               m_TxCount;
    ULONG               m_Stage;
    ULONG               m_LastRx;      /* (pdu/opcode << 8) | ctype */
    ULONG               m_LastTx;      /* (pdu << 8) | ctype */
    ULONG               m_IncomingCount;
    ULONG               m_IncomingAttempts;
    BOOLEAN             m_ServerRegistered;
    BOOLEAN             m_ReqVolPending;
    ULONG               m_ReqVolume;
    BOOLEAN             m_CtVolRegister;       /* CT registered for VOLUME_CHANGED */
    uint8_t             m_CtVolTl;             /* TL of the CT's RegisterNotification */
    L2CAP_CHANNEL_HANDLE m_CtVolChannel;       /* channel the CT registered on */
    BOOLEAN             m_CtVolChangedPending;
    ULONG               m_CtVolChangedValue;
    uint8_t             m_LastKey;     /* last passthrough op (diagnostic) */

    /* --- AVRCP-thread private: only touched from Run()/HandleFrame*(). --- */
    L2CAP_CHANNEL_HANDLE m_ReplyChannel;   /* channel the current frame came from */
    uint8_t             m_AvctpHeaderLen;/* 4 (AVCTP 1.3+, default) or 3 (legacy),
                                             * learned from the peer's frames */
    uint8_t             m_Tl;
    ULONG               m_EventMask;
    BOOLEAN             m_NeedVolRegister;
};

#endif /* _EAD_AVRCPSESSION_H_ */
