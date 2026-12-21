/*=============================================================================
 * BthDiag.h — bring-up diagnostics for the Bluetooth path.
 *
 * A hardware bring-up that fails has no debugger attached, and a kernel-mode
 * failure cannot be reported through user mode.  The technique proven in M1
 * (docs/crash-investigation.md) is to have the driver record the failing step
 * in its own service key; this is the same idea, scoped to the AVDTP session.
 *
 * The recording code is compiled ONLY when EAD_BRINGUP_DIAG is defined
 * (build-driver.bat -diag).  Production builds contain nothing but no-op
 * macros, so there is no persistent instrumentation to forget to remove.
 *
 * Values written to HKLM\SYSTEM\CurrentControlSet\Services\EadA2dp:
 *   M2Stage   step number (EAD_DIAG_*)
 *   M2Status  NTSTATUS of the last operation in that step
 *   M2Info0/1 step-specific numbers (peer address, SEID, error code ...)
 *===========================================================================*/

#ifndef _EAD_BTHDIAG_H_
#define _EAD_BTHDIAG_H_

#include "EadA2dp.h"

typedef enum
{
    EAD_DIAG_SESSION_START     = 1,
    EAD_DIAG_PEER_ADDRESS      = 2,
    EAD_DIAG_TRANSPORT_INIT    = 3,
    EAD_DIAG_ACTIVE_MODE       = 4,
    EAD_DIAG_SIGNALLING_OPEN   = 5,
    EAD_DIAG_DISCOVER          = 6,
    EAD_DIAG_GET_CAPABILITIES  = 7,
    EAD_DIAG_SET_CONFIGURATION = 8,
    EAD_DIAG_OPEN              = 9,
    EAD_DIAG_MEDIA_CHANNEL     = 10,
    EAD_DIAG_START_STREAM      = 11,
    EAD_DIAG_STREAMING         = 12,
    EAD_DIAG_TEARDOWN          = 13,
    EAD_DIAG_THREAD_EXIT       = 14
} EAD_DIAG_STAGE;

#ifdef EAD_BRINGUP_DIAG

/* PASSIVE_LEVEL only (uses the registry APIs). */
void EadDiagRecord(_In_ ULONG Stage,
                      _In_ NTSTATUS Status,
                      _In_ ULONG Info0,
                      _In_ ULONG Info1);

/* Media path: the audio pump records why it is (not) producing packets.
 * M2PumpStart   - status of the pump's thread creation
 * M2PumpStatus  - 0 = encoder configured, else why it is not
 * M2PumpStream  - client stream format: rate | channels<<18 | bits<<24
 * M2PumpConfig  - encoder format: rate | channels<<18 | bitpool/eqmid<<24
 * M2Frames / M2Sent / M2Failed - encoded frames, packets accepted by the
 *   port, and packets whose send failed (periodic snapshot). */
void EadDiagPumpStart(_In_ NTSTATUS StartStatus);
void EadDiagPumpConfig(_In_ NTSTATUS Status,
                          _In_ ULONG StreamRate,
                          _In_ ULONG StreamChannels,
                          _In_ ULONG StreamBits,
                          _In_ ULONG EncoderRate,
                          _In_ ULONG EncoderChannels,
                          _In_ ULONG Bitpool);
void EadDiagPumpCounters(_In_ ULONG Frames, _In_ ULONG Sent, _In_ ULONG Failed,
                            _In_ ULONG MaxLevel,
                            _In_ ULONG NonSilent);

/* One captured on-air media packet (RTP header + Figure 4.3 header + SBC
 * frame) and the SBC capability masks actually negotiated, so the bytes can be
 * checked against the specification outside the driver:
 *   M2Packet  REG_BINARY, the packet as handed to the port
 *   M2Caps    sf<<24 | channel_mode<<16 | block_length<<8 | subbands<<4 | alloc */
/* true when the service key has M2TestTone = 1 (diag build only) */
BOOLEAN EadDiagTestToneRequested(void);
void EadDiagPumpTone(_In_ ULONG Enabled);

void EadDiagPacket(_In_reads_bytes_(Length) const void *Data,
                      _In_ ULONG Length,
                      _In_ ULONG CapsMasks,
                      _In_ ULONG Slot);

/* Channel identity and what the sink says while streaming.
 *   M2SigHandle / M2MediaHandle   the two L2CAP handles (low 32 bits)
 *   M2SigVariant / M2MediaVariant 1 = configured open, 2 = minimal fallback
 *   M2RxCount / M2RxSignal / M2RxType  messages received on the signalling
 *     channel during streaming (a sink that rejects our media packets as
 *     signalling answers with a response, i.e. RxType != command). */
void EadDiagChannels(_In_ ULONG SigHandle,
                        _In_ ULONG MediaHandle,
                        _In_ ULONG SigVariant,
                        _In_ ULONG MediaVariant);
void EadDiagRx(_In_ ULONG Count, _In_ ULONG LastSignal, _In_ ULONG LastType);

/* Pump pacing, once per second:
 *   M2Rate      frames encoded in the last second (should be ~344 at 44.1 kHz)
 *   M2LagMs     worst distance between the read frontier (play + lead) and the
 *               encoder; a few ms is normal (one frame of quantization)
 *   M2Resyncs   backlog drops (each one is audible)
 *   M2SendMaxUs / M2SendAvgUs  worst and mean BRB send duration
 *   M2Wakes     pump wake-ups in the last second (1 ms ticking should give
 *               ~1000; a small number means the wait is rounding up to the
 *               default timer tick and frames go out in bursts) */
void EadDiagRate(_In_ ULONG FramesPerSec,
                    _In_ ULONG MaxLagMs,
                    _In_ ULONG Resyncs,
                    _In_ ULONG SendMaxUs,
                    _In_ ULONG SendAvgUs,
                    _In_ ULONG WakesPerSec);

/* All pump counters and pacing figures in one registry round trip (the pump
 * thread pays for each ZwSetValueKey; one open per second instead of two). */
void EadDiagPumpStats(_In_ ULONG Frames, _In_ ULONG Sent, _In_ ULONG Failed,
                         _In_ ULONG MaxLevel, _In_ ULONG NonSilent,
                         _In_ ULONG FramesPerSec, _In_ ULONG MaxLagMs,
                         _In_ ULONG Resyncs, _In_ ULONG SendMaxUs,
                         _In_ ULONG SendAvgUs, _In_ ULONG WakesPerSec);

/* WaveRT buffer geometry, recorded when the audio engine allocates the buffer:
 *   M2BufBytes  cyclic buffer size in bytes
 *   M2NotifMs   notification interval the engine asked for (buffer duration /
 *               NotificationCount).  A lag that reaches this value means the
 *               engine may already have overwritten the bytes the pump is
 *               about to read. */
void EadDiagBufferShape(_In_ ULONG BufferBytes, _In_ ULONG NotifIntervalMs);

/* Negotiated codec summary:
 *   M2Codec      0 = none, 1 = SBC, 2 = LDAC, 3 = LHDC V5 (EAD_CODEC)
 *   M2CodecHz    chosen sampling rate in Hz (44100)
 *   M2CodecInfo  SBC: (min_bitpool << 8) | max_bitpool
 *                LDAC: (sampling mask << 8) | channel mode mask */
void EadDiagCodec(_In_ ULONG Codec, _In_ ULONG RateHz, _In_ ULONG Info);

/* LHDC V5 capability inspection (diag build only):
 *   M2LhdcSf     advertised sampling_freq mask (0xFFFFFFFF = no LHDC SEP seen)
 *   M2LhdcBd     advertised bitrate_and_depth byte
 *   M2LhdcFf     frame_len_and_version<<8 | features
 *   M2LhdcWant   (wantRate/1000) | wantBits<<16 | accepted<<24 */
void EadDiagLhdc(_In_ ULONG SamplingFreq, _In_ ULONG BitrateAndDepth,
                    _In_ ULONG FrameAndFeatures, _In_ ULONG WantFlags);

/* Raw GET_CAPABILITIES / GET_ALL_CAPABILITIES payloads for every discovered
 * SEP, for inspecting vendor codec capability bytes directly:
 *   M2CapDump     GET_CAPABILITIES dump
 *   M2CapAllDump  GET_ALL_CAPABILITIES dump
 * Format: byte 0 = SEP count, then per SEP:
 *   seid, media, tsep, inuse, len_lo, len_hi, payload[len] */
void EadDiagCaps(_In_reads_bytes_(Length) const void *Data, _In_ ULONG Length);
void EadDiagCapsAll(_In_reads_bytes_(Length) const void *Data, _In_ ULONG Length);

/* LDAC encoder state, written once the pump configures (or fails to
 * configure) the encoder:
 *   M2LdacStatus   NTSTATUS of init (0 = ready)
 *   M2LdacBitrate  ldacBT_get_bitrate() for the chosen EQMID (909 etc.)
 *   M2LdacEq       EQMID actually in use: 0 = HQ, 1 = SQ, 2 = MQ
 *                  (the user's request is the M2LdacEqmid knob) */
void EadDiagLdac(_In_ ULONG Status, _In_ ULONG Bitrate, _In_ ULONG Eqmid);

/* Bring-up knobs, read once per negotiation / pump start.  They let one
 * installed build run several experiments:
 *   M2PlainStereo = 1  prefer plain STEREO over JOINT_STEREO (the default is
 *                      joint stereo; this is the A/B switch)
 *   M2Bitpool     = n  force the bitpool (clamped to the sink's range)
 *   M2ForceSbc    = 1  skip the LDAC candidate and negotiate SBC (A/B switch
 *                      for the LDAC path)
 *   M2LdacEqmid   = 0/1/2  LDAC quality HQ/SQ/MQ (overrides the config app when
 *                      set; when absent the app's SET_CONFIG value is used)
 *   M2AbrForceBad = 1  make the ABR health check report trouble every window
 *                      (tests the automatic downgrade path; clear to 0 to let
 *                      it recover after 20 healthy seconds)
 *   M2SbcFrames   = 0/1/2  SBC frames per media packet: 0 = default (2 when
 *                      it fits), 1 = force single-frame packets (A/B), 2 =
 *                      force two-frame packets
 *   M2PumpOff     = 1  consume the stream without encoding or sending
 *   M2ZeroAudio   = 1  keep the frame valid (header, scale factors, CRC) but
 *                      zero every audio-sample bit: if the artifact the user
 *                      hears survives, it is not decoded audio at all
 *   M2BadCrc      = 1  flip one bit of the CRC field: if the sink mutes the
 *                      stream, it validates the CRC (and our convention is
 *                      then the suspect); if nothing changes, it does not */
BOOLEAN EadDiagPlainStereoRequested(void);
ULONG   EadDiagBitpoolOverride(void);
BOOLEAN EadDiagForceSbcRequested(void);
ULONG   EadDiagLdacEqmidRequested(void);
BOOLEAN EadDiagAbrForceBadRequested(void);
ULONG   EadDiagSbcFramesOverride(void);
BOOLEAN EadDiagPumpOffRequested(void);
BOOLEAN EadDiagZeroAudioRequested(void);
BOOLEAN EadDiagBadCrcRequested(void);

/* AVRCP framing trace, last 24 frames in chronological order:
 *   M2AvrcpTrace  REG_BINARY: 24 records x 36 bytes:
 *     [0] direction (0 = RX, 1 = TX), [1] captured length,
 *     [2..3] total length little-endian, [4..35] first 32 frame bytes. */
void EadDiagAvrcpTrace(_In_ BOOLEAN Tx,
                          _In_opt_ const void *Data,
                          _In_ ULONG Length);

#else

#define EadDiagRecord(Stage, Status, Info0, Info1) \
    do { UNREFERENCED_PARAMETER(Stage); } while (0)
#define EadDiagPumpStart(Status)             do { } while (0)
#define EadDiagPumpConfig(S, R, C, B, ER, EC, BP) do { } while (0)
#define EadDiagPumpCounters(F, S, X, L, N)   do { } while (0)
#define EadDiagPacket(D, L, C, S)            do { } while (0)
#define EadDiagTestToneRequested()           FALSE
#define EadDiagPumpTone(E)                   do { } while (0)
#define EadDiagChannels(A, B, C, D) \
    do { UNREFERENCED_PARAMETER(A); UNREFERENCED_PARAMETER(B); \
         UNREFERENCED_PARAMETER(C); UNREFERENCED_PARAMETER(D); } while (0)
#define EadDiagRx(C, S, T) \
    do { UNREFERENCED_PARAMETER(C); UNREFERENCED_PARAMETER(S); \
         UNREFERENCED_PARAMETER(T); } while (0)
#define EadDiagRate(F, L, R, X, A, W) \
    do { UNREFERENCED_PARAMETER(F); UNREFERENCED_PARAMETER(L); \
         UNREFERENCED_PARAMETER(R); UNREFERENCED_PARAMETER(X); \
         UNREFERENCED_PARAMETER(A); UNREFERENCED_PARAMETER(W); } while (0)
#define EadDiagBufferShape(B, N) \
    do { UNREFERENCED_PARAMETER(B); UNREFERENCED_PARAMETER(N); } while (0)
#define EadDiagPumpStats(F, S, X, L, NS, R, LM, RS, SM, SA, W) \
    do { UNREFERENCED_PARAMETER(F); UNREFERENCED_PARAMETER(S); \
         UNREFERENCED_PARAMETER(X); UNREFERENCED_PARAMETER(L); \
         UNREFERENCED_PARAMETER(NS); UNREFERENCED_PARAMETER(R); \
         UNREFERENCED_PARAMETER(LM); UNREFERENCED_PARAMETER(RS); \
         UNREFERENCED_PARAMETER(SM); UNREFERENCED_PARAMETER(SA); \
         UNREFERENCED_PARAMETER(W); } while (0)
#define EadDiagPlainStereoRequested()        FALSE
#define EadDiagBitpoolOverride()             0
#define EadDiagForceSbcRequested()           FALSE
#define EadDiagLdacEqmidRequested()          0xFFFFFFFFu
#define EadDiagAbrForceBadRequested()        FALSE
#define EadDiagSbcFramesOverride()           0
/* The -diag M2LdacEqmid knob overrides the control-interface configuration
 * when it is set (0/1/2); 0xFFFFFFFF means "not set". */
#define EadDiagPumpOffRequested()            FALSE
#define EadDiagZeroAudioRequested()          FALSE
#define EadDiagBadCrcRequested()             FALSE
#define EadDiagCodec(C, R, I) \
    do { UNREFERENCED_PARAMETER(C); UNREFERENCED_PARAMETER(R); \
         UNREFERENCED_PARAMETER(I); } while (0)
#define EadDiagLhdc(SF, BD, FF, W) \
    do { UNREFERENCED_PARAMETER(SF); UNREFERENCED_PARAMETER(BD); \
         UNREFERENCED_PARAMETER(FF); UNREFERENCED_PARAMETER(W); } while (0)
#define EadDiagCaps(D, L)     do { UNREFERENCED_PARAMETER(D); UNREFERENCED_PARAMETER(L); } while (0)
#define EadDiagCapsAll(D, L)     do { UNREFERENCED_PARAMETER(D); UNREFERENCED_PARAMETER(L); } while (0)
#define EadDiagLdac(S, B, E) \
    do { UNREFERENCED_PARAMETER(S); UNREFERENCED_PARAMETER(B); \
         UNREFERENCED_PARAMETER(E); } while (0)
#define EadDiagAvrcpTrace(Tx, Data, Length) \
    do { UNREFERENCED_PARAMETER(Tx); UNREFERENCED_PARAMETER(Data); \
         UNREFERENCED_PARAMETER(Length); } while (0)

#endif

#endif /* _EAD_BTHDIAG_H_ */
