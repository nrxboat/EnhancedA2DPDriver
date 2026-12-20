/*=============================================================================
 * A2dpSession.h — AVDTP signalling session.
 *
 * One instance per A2DP device node.  A system thread drives the session:
 *
 *   peer address (DEVPKEY_Bluetooth_DeviceAddress)
 *     -> ACL active
 *     -> open the signalling L2CAP channel (PSM 0x0019)
 *     -> DISCOVER, GET_CAPABILITIES, SET_CONFIGURATION, OPEN
 *     -> open the *transport* L2CAP channel (PSM 0x0019 again; AVDTP 1.3
 *        §4.14/§7.2 define a transport channel as its own L2CAP channel with
 *        the AVDTP PSM)
 *     -> START
 *     -> idle: service delay reports / remote teardown
 *
 * The session negotiates the best codec the sink advertises for our endpoint
 * PCM format (16/24-bit x 44.1/48/96 kHz stereo): LDAC when available, SBC
 * otherwise, and keeps the chosen configuration so the audio pump and the
 * negotiation cannot disagree.
 * All idle audio sink SEPs are queried (GET_CAPABILITIES) because a sink
 * usually exposes one SEP per codec; LDAC is tried first and SBC is the
 * fallback if its SET_CONFIGURATION is rejected.
 *
 * Everything runs at PASSIVE_LEVEL except the port's indication callback,
 * which only sets events.
 *===========================================================================*/

#ifndef _EAD_A2DPSESSION_H_
#define _EAD_A2DPSESSION_H_

#include "EadA2dp.h"
#include "BthTransport.h"
#include "BthDiag.h"
#include <avdtp.h>

/* AVDTP response timeout per request.  The spec's signalling procedures
 * expect an answer well inside this; a miss means the peer or the stack is
 * not cooperating and the session should fail visibly. */
#define EAD_AVDTP_TIMEOUT_MS         3000

/* Our stream-endpoint id for the source role.  Only used in
 * SET_CONFIGURATION; SEID 0 is reserved. */
#define EAD_LOCAL_SEID               1

/* How long the session keeps a started stream alive after the audio pump
 * stops asking for it (pause, track change) before sending CLOSE (review R5,
 * 2026-12-20).  A short pause resumes without renegotiating; a stopped
 * player releases the sink instead of leaving a stream open forever. */
#define EAD_STREAM_IDLE_CLOSE_MS     2000

/* The codec the session negotiated for the current stream.  LDAC is preferred
 * when the sink advertises it at a format our endpoint can carry (44.1 kHz
 * stereo); SBC is the fallback. */
typedef enum {
    EAD_CODEC_NONE = 0,
    EAD_CODEC_SBC  = 1,
    EAD_CODEC_LDAC = 2
} EAD_CODEC;

class CA2dpSession
{
public:
    CA2dpSession();
    ~CA2dpSession();

    /* `Transport`, `Fdo` and `Adapter` stay owned by the caller (the adapter
     * common); the session only uses them.  `Adapter` supplies the user's
     * preferred-codec configuration (may be NULL for defaults). */
    NTSTATUS Initialize(_In_ CA2dpBthTransport *Transport, _In_ PDEVICE_OBJECT Fdo,
                        _In_opt_ CAdapterCommon *Adapter);

    NTSTATUS Start();
    void     Stop();

    BOOLEAN IsStreaming() const { return m_Streaming; }

    /* The negotiated codec and its configuration (SET_CONFIGURATION); valid
     * once the session is streaming.  The pump reads the one matching
     * Codec(), so the two sides cannot disagree. */
    EAD_CODEC Codec() const { return m_Codec; }
    const avdtp_sbc_caps_t *SbcConfiguration() const { return &m_Config; }
    const avdtp_ldac_caps_t *LdacConfiguration() const { return &m_LdacConfig; }

    /* Incremented on every accepted SET_CONFIGURATION.  The pump compares
     * this with the value it configured against, so a renegotiated stream
     * (possibly a different codec) re-initialises its encoder instead of
     * sending the old codec's data into the new stream. */
    ULONG ConfigSerial() const { return m_ConfigSerial; }

    /* Number of negotiation attempts so far (status reporting). */
    ULONG Attempts() const { return m_Attempt; }

    /* The KS stream format the pump last told the session about (0 until the
     * first pump Start).  Reported in status even before negotiation succeeds,
     * so the app can explain format/codec mismatches (e.g. SBC at 96 kHz). */
    ULONG StreamRate() const { return m_FormatRate; }
    ULONG StreamChannels() const { return m_FormatChannels; }
    ULONG StreamBits() const { return m_FormatBits; }

    /* One media packet on the transport channel.  Called from the audio pump
     * thread; returns STATUS_DEVICE_NOT_READY when no stream is running, and
     * a future-readiness check rather than blocking for the full BRB timeout
     * (a stalled transport must not stall the audio thread). */
    NTSTATUS SendMedia(_In_reads_bytes_(Length) const void *Data, _In_ ULONG Length);

    /* Emergency unblock for the audio pump's Stop path: if a media transfer
     * has not completed after a second, the link is effectively dead, so the
     * pump cancels the outstanding BRB (whichever thread owns it - a stuck
     * link makes that distinction moot) and re-arms submission afterwards. */
    void CancelPendingIo();
    void ClearCancelPendingIo();

    L2CAP_CHANNEL_HANDLE MediaChannel() const { return m_Media; }

    /* Review R5: the stream's lifetime follows the audio stream, not a
     * timer.  The audio pump calls this when its KS stream enters/leaves RUN;
     * the session opens nothing until someone is playing, and closes the
     * stream after EAD_STREAM_IDLE_CLOSE_MS of silence.  Called at
     * PASSIVE_LEVEL from the pump thread. */
    void SetAudioActive(_In_ BOOLEAN Active);

    /* The KS stream format the pump is about to encode (called from pump
     * Start before SetAudioActive).  Negotiation matches this rate/channels/
     * bit depth instead of assuming one fixed format; if it changes while a
     * stream is already up, RunOnce closes the stream so the next attempt
     * renegotiates for the new format. */
    void SetStreamFormat(_In_ ULONG Rate, _In_ ULONG Channels, _In_ ULONG Bits);

private:
    _Function_class_(KSTART_ROUTINE)
    static VOID ThreadEntry(_In_ PVOID Context);
    static void IndicationCallback(_In_opt_ PVOID Context,
                                   _In_ INDICATION_CODE Indication,
                                   _In_ PINDICATION_PARAMETERS Parameters);
    void OnIndication(_In_ INDICATION_CODE Indication,
                      _In_ PINDICATION_PARAMETERS Parameters);

    void     Run();
    void     RunOnce(_Out_ BOOLEAN *PeerClosedOut);
    NTSTATUS OpenSignalling();
    NTSTATUS OpenMedia();
    NTSTATUS Negotiate();
    NTSTATUS SendCommand(_In_reads_bytes_(Length) const uint8_t *Data,
                         _In_ size_t Length);
    NTSTATUS ReceiveMessage(_Out_writes_bytes_(Capacity) uint8_t *Payload,
                            _In_ size_t Capacity,
                            _Out_ size_t *PayloadLength,
                            _Out_ uint8_t *SignalOut,
                            _Out_ uint8_t *TlOut,
                            _Out_ avdtp_msg_type_t *TypeOut,
                            _In_ ULONG TimeoutMs);
    NTSTATUS RequestResponse(_In_ uint8_t ExpectedSignal,
                             _In_ uint8_t ExpectedTl,
                             _In_reads_bytes_(CommandLength) const uint8_t *Command,
                             _In_ size_t CommandLength,
                             _Out_writes_bytes_(Capacity) uint8_t *Payload,
                             _In_ size_t Capacity,
                             _Out_ size_t *PayloadLength);

    BOOLEAN  Stopping() const { return m_Stop != 0; }
    BOOLEAN  WaitForAudio();

    CA2dpBthTransport   *m_Transport;
    PDEVICE_OBJECT       m_Fdo;
    CAdapterCommon      *m_Adapter;
    PETHREAD             m_Thread;
    KEVENT               m_StopEvent;
    KEVENT               m_ReceiveEvent;
    KEVENT               m_DisconnectEvent;
    KEVENT               m_AudioEvent;  /* set while the pump wants a stream */
    volatile LONG        m_Stop;
    volatile LONG        m_AudioActive; /* R5: the pump's KS stream is RUN */
    volatile ULONG       m_FormatRate;
    volatile ULONG       m_FormatChannels;
    volatile ULONG       m_FormatBits;
    volatile ULONG       m_FormatSerial;       /* bumped on format change */
    volatile ULONG       m_ConfigFormatSerial; /* format serial negotiated */

    L2CAP_CHANNEL_HANDLE m_Signalling;
    L2CAP_CHANNEL_HANDLE m_Media;
    BTH_ADDR             m_Peer;
    uint8_t              m_Tl;
    uint8_t              m_LocalSeid;
    uint8_t              m_RemoteSeid;
    EAD_CODEC         m_Codec;
    avdtp_sbc_caps_t     m_Config;
    avdtp_ldac_caps_t    m_LdacConfig;
    volatile ULONG       m_ConfigSerial; /* bumped on each accepted SET_CONFIG */
    BOOLEAN              m_Configured;  /* SET_CONFIGURATION was accepted */
    BOOLEAN              m_Streaming;
    ULONG                m_Attempt;     /* negotiation attempts so far */
    ULONG                m_OpenVariant; /* 1 = configured, 2 = minimal fallback */
    ULONG                m_SigVariant;  /* open form used per channel: the diag
                                         * needs both, and m_OpenVariant alone
                                         * only remembers the later one */
    ULONG                m_MediaVariant;
    ULONG                m_RxCount;     /* messages seen on the signalling
                                         * channel while streaming */
    ULONG                m_LastRxSignal;
    ULONG                m_LastRxType;

    uint8_t              m_Rx[1024];    /* signalling reassembly / PDU buffer */
};

#endif /* _EAD_A2DPSESSION_H_ */
