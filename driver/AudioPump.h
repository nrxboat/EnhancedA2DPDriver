/*=============================================================================
 * AudioPump.h — the WaveRT render path into AVDTP/SBC/LDAC/LHDC V5.
 *
 * One pump per open stream.  A system thread wakes every millisecond, asks the
 * stream how far the (software) play pointer has advanced, and for every whole
 * SBC frame that has become available:
 *
 *   read PCM from the mapped WaveRT cyclic buffer
 *     -> sbc_encode_frame          (A2DP Appendix B; floating point, so the
 *                                  call is wrapped in KeSaveFloatingPointState)
 *     -> a2dp_media_pack_frame     (RTP + Figure 4.3 header, fragmentation)
 *     -> CA2dpSession::SendMedia   (BRB_L2CA_ACL_TRANSFER on the transport
 *                                  channel)
 *
 * The pump is a *consumer* of the same linear position the KS client sees: it
 * never touches the buffer ahead of the position the stream reports as played,
 * so what the client believes was consumed and what was encoded cannot drift.
 *
 * Rate/format matching: the codec rate must equal the stream rate or divide
 * it by an integer factor (2..8); the pump decimates by that factor with a
 * boxcar average before encoding.  A rate that cannot be matched leaves the
 * stream silent rather than sending nonsense.  Channels must match, and SBC
 * always takes 16-bit PCM (24/32-bit stream input is converted).
 *===========================================================================*/

#ifndef _EAD_AUDIOPUMP_H_
#define _EAD_AUDIOPUMP_H_

#include "EadA2dp.h"

extern "C" {
#include <avdtp.h>
#include <sbc.h>
#include <a2dp_media.h>
#include <ldacBT.h>
#include <lhdcv5_enc.h>
}

/* m_Codec values inside the pump (distinct from the EAD_CODEC_ID_* status
 * values). */
#define EAD_PUMP_CODEC_SBC   0u
#define EAD_PUMP_CODEC_LDAC  1u
#define EAD_PUMP_CODEC_LHDC  2u

/* Queued media packets between the 1 ms pump thread and the transport send
 * thread.  A synchronous send that blocks 10-25 ms while the controller
 * throttles ACL traffic (high LDPC/LDAC bitrates, RF retries) used to stall
 * the pump past the half-notification window, forcing a resync that skipped
 * audio and was heard as fine static.  Queueing 32 packets (~160 ms at
 * LHDC/LDAC frame rates) keeps the pump reading the cyclic buffer on time
 * while the sender drains at the link's pace. */
#define EAD_TX_QUEUE_DEPTH 32u
#define EAD_TX_SLOT_BYTES  768u

class CAdapterCommon;
class CA2dpSession;
class CMiniportWaveRTStream;

class CAudioPump
{
public:
    CAudioPump();
    ~CAudioPump();

    NTSTATUS Initialize(_In_ CMiniportWaveRTStream *Stream,
                        _In_ PUNKNOWN AdapterCommon,
                        _In_ const WAVEFORMATEX *Format);

    /* The mapped cyclic buffer.  Called from AllocateAudioBuffer /
     * FreeAudioBuffer; NULL disables the pump's data path. */
    void SetBuffer(_In_opt_ PVOID MappedBase, _In_ ULONG Size);

    NTSTATUS Start();
    void Stop();

private:
    _Function_class_(KSTART_ROUTINE)
    static VOID ThreadEntry(_In_ PVOID Context);
    _Function_class_(KSTART_ROUTINE)
    static VOID TxThreadEntry(_In_ PVOID Context);
    _Function_class_(EXT_CALLBACK)
    static VOID WakeTimerCallback(_In_ PEX_TIMER Timer, _In_opt_ PVOID Context);

    void    Run();
    void    TxRun();
    NTSTATUS StartTxThread();
    void    StopTxThread();
    void    PumpOnce();
    BOOLEAN TryConfigure();
    void    EncodeOne();
    void    EncodeLdac();
    void    EncodeLhdc();
    void    ReleaseLhdc();
    void    RefreshLhdcQuality();
    void    SendPacket(_In_reads_bytes_(Length) const uint8_t *Data,
                       _In_ ULONG Length);
    void    ReportRate();
    void    RefreshLdacQuality();
    BOOLEAN ApplyLdacEqmid(_In_ ULONG Eqmid);
    void    AbrTick(_In_ ULONG FramesPerSec, _In_ ULONG AvgSendUs);
    void    AbrLhdcTick(_In_ ULONG FramesPerSec, _In_ ULONG AvgSendUs);
    void    PublishStatus();

    CMiniportWaveRTStream *m_Stream;
    CAdapterCommon        *m_AdapterCommon;
    WAVEFORMATEX           m_Format;

    PVOID                  m_Buffer;
    ULONG                  m_BufferSize;
    ULONGLONG              m_Encoded;        /* linear bytes consumed */

    KEVENT                 m_StopEvent;
    PETHREAD               m_Thread;
    volatile LONG          m_StopFlag;

    /* Transmit thread and its packet ring (producer: pump thread,
     * consumer: TxRun).  m_TxLock protects the ring and the per-window send
     * timing (m_TxWin*); m_Sent/m_Failed are updated with Interlocked*. */
    KSPIN_LOCK             m_TxLock;
    KEVENT                 m_TxEvent;
    PETHREAD               m_TxThread;
    volatile LONG          m_TxStopFlag;
    uint8_t                m_TxData[EAD_TX_QUEUE_DEPTH][EAD_TX_SLOT_BYTES];
    ULONG                  m_TxLen[EAD_TX_QUEUE_DEPTH];
    ULONG                  m_TxHead;
    ULONG                  m_TxCount;
    ULONG                  m_TxWinMaxUs;
    ULONG                  m_TxWinSumUs;
    ULONG                  m_TxWinCount;
    ULONG                  m_TxWinMaxDepth;
    ULONG                  m_TxFifoMaxDepth; /* worst queue depth last window */

    /* High-resolution 1 ms wake source.  The plain KeWaitForSingleObject
     * timeout rounds up to the system timer tick (measured: the pump's worst
     * lag was 18-19 ms, which is the 15.6 ms default tick), so frames went out
     * several at a time with long gaps between bursts - audible as continuous
     * crackle on a sink with a small jitter buffer.  A high-resolution EX_TIMER
     * signals m_WakeEvent every millisecond instead. */
    PEX_TIMER             m_pWakeTimer;
    KEVENT                 m_WakeEvent;

    sbc_encoder_t          m_Encoder;
    a2dp_media_t           m_Media;
    BOOLEAN                m_EncoderReady;
    ULONG                  m_FrameBytes;     /* input stream bytes per encode call */
    ULONG                  m_FrameSamples;   /* output PCM samples/ch per encode call */
    ULONG                  m_StreamSamplesPerFrame; /* input samples/ch per call */
    ULONG                  m_ResampleFactor; /* input samples per output sample (1/2/4...) */
    ULONG                  m_Codec;          /* 0 = SBC, 1 = LDAC */
    ULONG                  m_SbcFramesPerPacket; /* 1 or 2 complete SBC frames */
    ULONG                  m_SbcPending;      /* first frame buffered for a pair */
    ULONG                  m_SbcPendingLen;
    uint8_t                m_SbcJoin[2 * SBC_MAX_FRAME_BYTES];
    ULONG                  m_ConfigSerial;   /* session ConfigSerial configured against */
    HANDLE_LDAC_BT         m_Ldac;           /* non-NULL while LDAC is configured */
    ULONG                  m_LdacSamplesPerFrame; /* LDAC frame samples/ch */
    ULONG                  m_LdacBitrate;
    ULONG                  m_LdacEqmid;
    ULONG                  m_ConfiguredRate;       /* encoder/negotiated rate */
    ULONG                  m_ConfiguredChannels;
    ULONG                  m_ConfiguredBits;       /* PCM bit depth (16/24/32) */
    ULONG                  m_BitrateKbps;          /* LDAC or SBC codec bitrate */
    BOOLEAN                m_LdacAbr;              /* ABR automatic quality mode */
    ULONG                  m_AbrHealthyWindows;    /* consecutive healthy seconds */
    ULONG                  m_AbrWarmup;            /* windows to skip after config */
    ULONG                  m_AbrLastFailed;
    ULONG                  m_AbrLastResyncs;
    BOOLEAN                m_LdacAbrSticky;   /* downgraded: no step-up this stream */
    uint8_t                m_LdacStream[LDACBT_MAX_NBYTES];

    /* LHDC V5 encoder (statically allocated context in non-paged pool). */
    PVOID                  m_LhdcMem;         /* raw pool block owning context */
    lhdcv5_enc_t          *m_Lhdc;
    ULONG                  m_LhdcQuality;     /* EAD_LHDC_QUALITY_* actually in use */
    BOOLEAN                m_LhdcAuto;        /* configured quality is AUTO (ABR) */
    ULONG                  m_LhdcAbrIndex;    /* current encoder bitrate index */
    ULONG                  m_LhdcAbrHealthy;  /* consecutive healthy seconds */
    ULONG                  m_LhdcAbrWarmup;   /* windows to skip after config */
    ULONG                  m_LhdcAbrLastFailed;
    ULONG                  m_LhdcAbrLastResyncs;
    BOOLEAN                m_LhdcAbrSticky;   /* downgraded: no step-up this stream */
    ULONG                  m_LhdcMinIndex;    /* negotiated min bitrate index */
    ULONG                  m_LhdcMaxIndex;    /* negotiated max bitrate index */
    ULONG                  m_LhdcInputBits;   /* negotiated encoder input depth */
    ULONG                  m_LhdcFrameBytes;  /* encoder input bytes per 5 ms frame */
    uint8_t                m_LhdcPcm[960u * 2u * 3u];
    uint8_t                m_LhdcStream[4096];
    LARGE_INTEGER          m_LastConfigTry;
    LARGE_INTEGER          m_PerfFrequency;

    /* Bring-up counters (diag build only; the writer compiles to nothing
     * otherwise). */
    ULONG                  m_Frames;
    ULONG                  m_Sent;
    ULONG                  m_Failed;
    ULONG                  m_LastReport;
    ULONG                  m_MaxLevel;     /* max mean-abs PCM since last report */
    ULONG                  m_CapsMasks;    /* chosen SBC masks, for the packet dump */
    ULONG                  m_NonSilent;    /* frames with level >= 1000 */
    ULONG                  m_Dumped;       /* packets captured so far (max 2) */
    BOOLEAN                m_TestTone;      /* diag: generate a 1 kHz square */
    ULONG                  m_ToneCounter;
    NTSTATUS               m_LastCfgStatus;
    ULONG                  m_LastCfgStream;
    ULONG                  m_LastCfgEncoder;

    /* Pacing / transport measurements, reported once per second.  They answer
     * the two questions the sink's behaviour cannot: is the encoder producing
     * frames at the stream's real rate, and does a send ever block long enough
     * to starve the link? */
    ULONG                  m_PumpOff;        /* diag: consume, send nothing */
    ULONG                  m_ZeroAudio;      /* diag: valid frame, silent samples */
    ULONG                  m_BadCrc;         /* diag: one flipped CRC bit */
    LARGE_INTEGER          m_RateWindowStart;
    ULONG                  m_RateFramesStart;
    ULONG                  m_MaxLagMs;       /* worst play - encoded distance */
    ULONG                  m_Resyncs;        /* backlog drops */
    ULONG                  m_SendMaxUs;      /* worst send in this window */
    ULONG                  m_SendSumUs;
    ULONG                  m_SendCount;
    ULONG                  m_Wakes;          /* pump wake-ups (1 ms ticks) */
    ULONG                  m_WakesAtReport;
    /* Last once-per-second figures, republished in the control status. */
    ULONG                  m_StatFramesPerSec;
    ULONG                  m_StatMaxLagMs;
    ULONG                  m_StatSendMaxUs;
    ULONG                  m_StatSendAvgUs;
    ULONG                  m_StatWakesPerSec;

    /* Worst case PCM frame: LHDC at 192 kHz is 960 samples/ch * 2 channels *
     * 4 bytes (32-bit input) = 7680 bytes; LDAC 128 * 2 * 4 = 1024 bytes and
     * SBC's 512 bytes fit as well. */
    int16_t                m_Pcm[960u * 2u * 2u];
    /* SBC encoder input (always 16-bit): 24/32-bit PCM is converted here. */
    int16_t                m_Pcm16[SBC_MAX_BLOCKS * SBC_MAX_SUBBANDS * SBC_MAX_CHANNELS];
    /* Worst case: 15 fragments * 13 bytes of headers + the largest SBC frame.
     * (Note: a single on-air packet is bounded by the L2CAP MTU; the larger
     * size here covers fragmented SBC payloads assembled by the packer.) */
    uint8_t                m_Packets[A2DP_MAX_FRAGMENTS * A2DP_MEDIA_OVERHEAD + SBC_MAX_FRAME_BYTES];
    a2dp_pkt_desc_t        m_Descs[A2DP_MAX_FRAGMENTS];
};

#endif /* _EAD_AUDIOPUMP_H_ */
