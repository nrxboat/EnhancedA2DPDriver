/*=============================================================================
 * A2dpSession.cpp — AVDTP signalling session over BRB/L2CAP.  See the header
 * for the sequence and the ownership rules.
 *===========================================================================*/

#include "A2dpSession.h"
#include "Adapter.h"

/* Declared in ntifs.h (which cannot be mixed with ntddk.h here); the kernel
 * exports it for waiting on a raw thread handle. */
extern "C" NTSYSAPI NTSTATUS NTAPI ZwWaitForSingleObject(
    _In_ HANDLE Handle, _In_ BOOLEAN Alertable,
    _In_opt_ PLARGE_INTEGER Timeout);

/*-----------------------------------------------------------------------------
 * SBC configuration selection
 *
 * SET_CONFIGURATION must carry exactly one bit per field, and the values must
 * be a subset of what the sink advertised in GET_CAPABILITIES.  Preference
 * order is what a good source wants first: 44.1 kHz joint stereo, 16 blocks,
 * 8 subbands, loudness allocation (A2DP 1.3.2 4.3.2).
 *---------------------------------------------------------------------------*/

/* Octets-per-block check: the SBC frame length formula (A2DP App. B 12.9)
 * divides by 8, so a configuration whose total bit count is not a multiple of
 * eight cannot be framed.  This mirrors sbc_init's rejection, but the session
 * cannot call the encoder yet (it is a user-mode translation unit until the
 * pump milestone), so the arithmetic is repeated here for the negotiation. */
static BOOLEAN EadBitpoolByteAligned(uint8_t channel_mode, uint8_t block_length,
                                        uint8_t subbands, uint8_t bitpool)
{
    unsigned nb = (subbands == AVDTP_SBC_SUBBANDS_8) ? 8u : 4u;
    unsigned nch = (channel_mode == AVDTP_SBC_CM_MONO) ? 1u : 2u;
    unsigned nblk;
    unsigned bits;

    switch (block_length) {
    case AVDTP_SBC_BL_16: nblk = 16; break;
    case AVDTP_SBC_BL_12: nblk = 12; break;
    case AVDTP_SBC_BL_8:  nblk = 8;  break;
    default:              nblk = 4;  break;
    }

    bits = 32u + 4u * nb * nch;
    if (channel_mode == AVDTP_SBC_CM_JOINT_STEREO) {
        bits += nb;
    }
    bits += nblk * (((channel_mode == AVDTP_SBC_CM_MONO) ||
                     (channel_mode == AVDTP_SBC_CM_DUAL_CHANNEL))
                        ? nch * (unsigned)bitpool
                        : (unsigned)bitpool);
    return ((bits & 7u) == 0) ? TRUE : FALSE;
}

static uint8_t EadLdacSfMask(ULONG Rate)
{
    switch (Rate) {
    case 44100u: return AVDTP_LDAC_SF_44100;
    case 48000u: return AVDTP_LDAC_SF_48000;
    case 88200u: return AVDTP_LDAC_SF_88200;
    case 96000u: return AVDTP_LDAC_SF_96000;
    default:     return 0;
    }
}

static uint8_t EadLhdcSfMask(ULONG Rate)
{
    switch (Rate) {
    case 44100u:  return AVDTP_LHDC_SF_44100;
    case 48000u:  return AVDTP_LHDC_SF_48000;
    case 96000u:  return AVDTP_LHDC_SF_96000;
    case 192000u: return AVDTP_LHDC_SF_192000;
    default:      return 0;
    }
}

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

static uint8_t EadSbcSfMask(ULONG Rate)
{
    switch (Rate) {
    case 44100u: return AVDTP_SBC_SF_44100;
    case 48000u: return AVDTP_SBC_SF_48000;
    default:     return 0;
    }
}

typedef uint8_t (*EadSfMaskFn)(ULONG Rate);

/* Choose the codec sampling-frequency bit that best matches the KS stream
 * rate.  An exact match wins; otherwise the highest codec rate that divides
 * the stream rate is chosen (integer decimation in the pump), e.g. a 192 kHz
 * stream selects 96 kHz over 48 kHz when both are advertised. */
static uint8_t EadSelectSf(ULONG StreamRate, uint8_t AdvertisedMask,
                           const ULONG *Rates, size_t RateCount,
                           EadSfMaskFn MaskFn)
{
    uint8_t best = 0;
    ULONG bestFactor = 0;
    ULONG bestRate = 0;
    size_t i;

    for (i = 0; i < RateCount; i++) {
        uint8_t sf = MaskFn(Rates[i]);
        ULONG factor;

        if (sf == 0 || (AdvertisedMask & sf) == 0) {
            continue;
        }
        factor = EadDecimationFactor(StreamRate, Rates[i]);
        if (factor == 0) {
            continue;
        }
        if (best == 0 || factor < bestFactor ||
            (factor == bestFactor && Rates[i] > bestRate)) {
            best = sf;
            bestFactor = factor;
            bestRate = Rates[i];
        }
    }
    return best;
}

static uint8_t EadSelectLdacSf(ULONG StreamRate, uint8_t AdvertisedMask)
{
    static const ULONG rates[4] = { 44100u, 48000u, 88200u, 96000u };

    return EadSelectSf(StreamRate, AdvertisedMask, rates, 4, EadLdacSfMask);
}

static uint8_t EadSelectLhdcSf(ULONG StreamRate, uint8_t AdvertisedMask)
{
    static const ULONG rates[4] = { 44100u, 48000u, 96000u, 192000u };

    return EadSelectSf(StreamRate, AdvertisedMask, rates, 4, EadLhdcSfMask);
}

static uint8_t EadSelectSbcSf(ULONG StreamRate, uint8_t AdvertisedMask)
{
    static const ULONG rates[2] = { 44100u, 48000u };

    return EadSelectSf(StreamRate, AdvertisedMask, rates, 2, EadSbcSfMask);
}

/* Build one LHDC V5 SET_CONFIGURATION candidate.
 *
 * Extended=TRUE is the optimistic candidate: it uses the requested sample
 * rate even when the sink's capability mask omits that bit and sets the
 * maximum bitrate to the local 1 Mbps ceiling.  Some sinks (observed on
 * OPPO Enco Free 4) advertise only 44.1/48 kHz and 400 kbps but accept
 * 96/192 kHz and 1 Mbps in SET_CONFIGURATION.  The caller tries this
 * candidate first and falls back to the strictly advertised candidate if
 * the sink rejects it.  The sink's minimum bitrate and chosen bit depth are
 * kept in both forms. */
static BOOLEAN EadBuildLhdcCandidate(const avdtp_lhdc_caps_t *Advertised,
                                     ULONG RequestedRate, ULONG RequestedBits,
                                     BOOLEAN Extended,
                                     avdtp_lhdc_caps_t *Out)
{
    uint8_t sf;
    uint8_t peerDepth;
    uint8_t depth;
    ULONG minKbps;
    ULONG maxKbps;

    if (Advertised == NULL || Out == NULL) {
        return FALSE;
    }
    if (Extended) {
        /* Optimistic candidate: exact stream rate, even when the sink's
         * advertised mask omits it. */
        sf = EadLhdcSfMask(RequestedRate);
        if (sf == 0) {
            return FALSE;
        }
    } else {
        /* Strictly advertised candidate: exact rate, or the best advertised
         * rate the pump can decimate to. */
        sf = EadSelectLhdcSf(RequestedRate, Advertised->sampling_freq);
        if (sf == 0) {
            return FALSE;
        }
    }
    if ((Advertised->frame_len_and_version & AVDTP_LHDC_FRAME_CONFIG) !=
        AVDTP_LHDC_FRAME_CONFIG) {
        return FALSE;
    }

    peerDepth = (uint8_t)(Advertised->bitrate_and_depth &
                          AVDTP_LHDC_DEPTH_MASK);
    if (RequestedBits >= 24u) {
        if ((peerDepth & AVDTP_LHDC_DEPTH_24) != 0) {
            depth = AVDTP_LHDC_DEPTH_24;
        } else if ((peerDepth & AVDTP_LHDC_DEPTH_16) != 0) {
            depth = AVDTP_LHDC_DEPTH_16;
        } else {
            return FALSE;
        }
    } else {
        if ((peerDepth & AVDTP_LHDC_DEPTH_16) != 0) {
            depth = AVDTP_LHDC_DEPTH_16;
        } else if ((peerDepth & AVDTP_LHDC_DEPTH_24) != 0) {
            depth = AVDTP_LHDC_DEPTH_24;
        } else {
            return FALSE;
        }
    }

    minKbps = EadLhdcMinBitrateKbps(Advertised->bitrate_and_depth);
    maxKbps = EadLhdcMaxBitrateKbps(Advertised->bitrate_and_depth);
    if (minKbps == 0 || maxKbps == 0 || minKbps > maxKbps) {
        return FALSE;
    }
    if (maxKbps < 64u || minKbps > 1000u) {
        return FALSE;
    }

    RtlZeroMemory(Out, sizeof(*Out));
    Out->sampling_freq = sf;
    if (Extended) {
        Out->bitrate_and_depth =
            (uint8_t)((Advertised->bitrate_and_depth &
                       AVDTP_LHDC_MIN_BITRATE_MASK) |
                      AVDTP_LHDC_MAX_BITRATE_1000K |
                      depth);
    } else {
        Out->bitrate_and_depth =
            (uint8_t)((Advertised->bitrate_and_depth &
                       (AVDTP_LHDC_MIN_BITRATE_MASK |
                        AVDTP_LHDC_MAX_BITRATE_MASK)) |
                      depth);
    }
    Out->frame_len_and_version = AVDTP_LHDC_FRAME_CONFIG;
    Out->features = (uint8_t)(Advertised->features & AVDTP_LHDC_FEATURE_LL);
    Out->reserved = 0;
    return TRUE;
}

/* Maximum number of SBC SET_CONFIGURATION fallbacks tried for one sink SEP.
 * 3 channel modes x 4 block lengths x 2 subband counts x 2 allocations = 48. */
#define EAD_MAX_SBC_CANDIDATES 48

/* Pick a byte-aligned bitpool for one (channel mode, blocks, subbands)
 * combination, preferring the classic 53 and staying inside the sink's
 * advertised min/max range.  The -diag M2Bitpool knob still overrides. */
static NTSTATUS EadChooseSbcBitpool(const avdtp_sbc_caps_t *advertised,
                                    uint8_t channel_mode, uint8_t block_length,
                                    uint8_t subbands, uint8_t *bitpoolOut)
{
    uint8_t bitpool = 53;
    unsigned limit;
    int delta;

    if (advertised == NULL || bitpoolOut == NULL ||
        advertised->min_bitpool > advertised->max_bitpool) {
        return STATUS_INVALID_PARAMETER;
    }
    {
        ULONG forced = EadDiagBitpoolOverride();

        if (forced > 0 && forced <= 0xFF) {
            bitpool = (uint8_t)forced;
        }
    }
    limit = ((channel_mode == AVDTP_SBC_CM_MONO) ||
             (channel_mode == AVDTP_SBC_CM_DUAL_CHANNEL))
                ? 16u
                : 32u;
    limit *= (subbands == AVDTP_SBC_SUBBANDS_8) ? 8u : 4u;

    if (bitpool > advertised->max_bitpool) {
        bitpool = advertised->max_bitpool;
    }
    if (bitpool < advertised->min_bitpool) {
        bitpool = advertised->min_bitpool;
    }

    /* Prefer a nearby byte-aligned value; then scan outward through the whole
     * advertised range so an unusual min/max range still yields a candidate. */
    for (delta = 0; delta <= 255; delta++) {
        int sign;

        for (sign = (delta == 0) ? 1 : -1; sign <= 1; sign += 2) {
            int candidate = (int)bitpool + sign * delta;

            if (candidate < (int)advertised->min_bitpool ||
                candidate > (int)advertised->max_bitpool ||
                candidate <= 0 || (unsigned)candidate > limit) {
                continue;
            }
            if (EadBitpoolByteAligned(channel_mode, block_length,
                                      subbands, (uint8_t)candidate)) {
                *bitpoolOut = (uint8_t)candidate;
                return STATUS_SUCCESS;
            }
        }
    }
    return STATUS_INVALID_PARAMETER;
}

/* Build an ordered list of valid SBC configurations for the stream format the
 * endpoint was opened with.  The codec rate must equal the stream rate or
 * divide it (the pump decimates by that integer factor), and only the
 * requested channel count is acceptable.  Candidates vary channel mode, block
 * length, subbands and allocation so a sink that advertises a combination but
 * rejects SET_CONFIGURATION gets the next one (review 3.7). */
static ULONG EadBuildSbcCandidates(const avdtp_sbc_caps_t *advertised,
                                   ULONG RequestedRate, ULONG RequestedChannels,
                                   avdtp_sbc_caps_t *out, ULONG capacity)
{
    uint8_t cm_pref[3] = { AVDTP_SBC_CM_JOINT_STEREO, AVDTP_SBC_CM_STEREO,
                           AVDTP_SBC_CM_DUAL_CHANNEL };
    static const uint8_t bl_pref[4] = { AVDTP_SBC_BL_16, AVDTP_SBC_BL_12,
                                        AVDTP_SBC_BL_8, AVDTP_SBC_BL_4 };
    static const uint8_t sb_pref[2] = { AVDTP_SBC_SUBBANDS_8, AVDTP_SBC_SUBBANDS_4 };
    static const uint8_t am_pref[2] = { AVDTP_SBC_ALLOC_LOUDNESS, AVDTP_SBC_ALLOC_SNR };
    uint8_t sf = 0;
    ULONG count = 0;
    size_t ci, bi, si, ai;

    if (advertised == NULL || out == NULL || capacity == 0) {
        return 0;
    }
    if (RequestedChannels != 1 && RequestedChannels != 2) {
        return 0;
    }

    sf = EadSelectSbcSf(RequestedRate, advertised->sampling_freq);
    if (sf == 0) {
        return 0;
    }

    if (RequestedChannels == 1) {
        if ((advertised->channel_mode & AVDTP_SBC_CM_MONO) == 0) {
            return 0;
        }
        cm_pref[0] = AVDTP_SBC_CM_MONO;
        cm_pref[1] = 0;
        cm_pref[2] = 0;
    } else if (EadDiagPlainStereoRequested()) {
        cm_pref[0] = AVDTP_SBC_CM_STEREO;
        cm_pref[1] = AVDTP_SBC_CM_JOINT_STEREO;
    }

    for (ci = 0; ci < 3; ci++) {
        uint8_t cm = cm_pref[ci];

        if (cm == 0 || (advertised->channel_mode & cm) == 0) {
            continue;
        }
        if ((RequestedChannels == 1 && cm != AVDTP_SBC_CM_MONO) ||
            (RequestedChannels == 2 && cm == AVDTP_SBC_CM_MONO)) {
            continue;
        }
        for (bi = 0; bi < 4; bi++) {
            uint8_t bl = bl_pref[bi];

            if ((advertised->block_length & bl) == 0) {
                continue;
            }
            for (si = 0; si < 2; si++) {
                uint8_t sb = sb_pref[si];

                if ((advertised->subbands & sb) == 0) {
                    continue;
                }
                for (ai = 0; ai < 2; ai++) {
                    uint8_t am = am_pref[ai];
                    uint8_t bp;
                    avdtp_sbc_caps_t *c;

                    if ((advertised->allocation & am) == 0) {
                        continue;
                    }
                    if (!NT_SUCCESS(EadChooseSbcBitpool(advertised, cm, bl,
                                                        sb, &bp))) {
                        continue;
                    }
                    c = &out[count++];
                    RtlZeroMemory(c, sizeof(*c));
                    c->sampling_freq = sf;
                    c->channel_mode = cm;
                    c->block_length = bl;
                    c->subbands = sb;
                    c->allocation = am;
                    c->min_bitpool = bp;
                    c->max_bitpool = bp;
                    if (count >= capacity) {
                        return count;
                    }
                }
            }
        }
    }
    return count;
}

/*=============================================================================
 * Construction / lifecycle
 *===========================================================================*/

CA2dpSession::CA2dpSession()
{
    m_Transport = NULL;
    m_Fdo = NULL;
    m_Pdo = NULL;
    m_Adapter = NULL;
    m_Thread = NULL;
    KeInitializeSpinLock(&m_StateLock);
    KeInitializeEvent(&m_StopEvent, NotificationEvent, FALSE);
    KeInitializeEvent(&m_ReceiveEvent, NotificationEvent, FALSE);
    KeInitializeEvent(&m_DisconnectEvent, NotificationEvent, FALSE);
    KeInitializeEvent(&m_AudioEvent, NotificationEvent, FALSE);
    m_Stop = 0;
    m_AudioActive = 0;
    m_FormatRate = 0;
    m_FormatChannels = 0;
    m_FormatBits = 0;
    m_FormatSerial = 0;
    m_ConfigFormatSerial = 0;
    m_Signalling = NULL;
    m_Media = NULL;
    m_Peer = 0;
    m_Tl = 0;
    m_LocalSeid = EAD_LOCAL_SEID;
    m_RemoteSeid = 0;
    m_Codec = EAD_CODEC_NONE;
    RtlZeroMemory(&m_Config, sizeof(m_Config));
    RtlZeroMemory(&m_LdacConfig, sizeof(m_LdacConfig));
    RtlZeroMemory(&m_LhdcConfig, sizeof(m_LhdcConfig));
    RtlZeroMemory(&m_SbcAdvertised, sizeof(m_SbcAdvertised));
    RtlZeroMemory(&m_LdacAdvertised, sizeof(m_LdacAdvertised));
    RtlZeroMemory(&m_LhdcAdvertised, sizeof(m_LhdcAdvertised));
    m_HaveSbcAdvertised = FALSE;
    m_HaveLdacAdvertised = FALSE;
    m_HaveLhdcAdvertised = FALSE;
    m_SinkDelayTenthMs = 0;
    m_ConfigSerial = 0;
    m_Configured = FALSE;
    m_Streaming = FALSE;
    m_Attempt = 0;
    m_OpenVariant = 0;
    m_SigVariant = 0;
    m_MediaVariant = 0;
    m_RxCount = 0;
    m_LastRxSignal = 0;
    m_LastRxType = 0;
    RtlZeroMemory(m_Rx, sizeof(m_Rx));
}

CA2dpSession::~CA2dpSession()
{
    Stop();
}

void CA2dpSession::GetState(_Out_ EAD_SESSION_STATE *State) const
{
    KIRQL oldIrql;
    CA2dpSession *self = const_cast<CA2dpSession *>(this);

    if (State == NULL) {
        return;
    }
    KeAcquireSpinLock(&self->m_StateLock, &oldIrql);
    State->Streaming = self->m_Streaming;
    State->Codec = self->m_Codec;
    State->SbcConfig = self->m_Config;
    State->LdacConfig = self->m_LdacConfig;
    State->LhdcConfig = self->m_LhdcConfig;
    State->ConfigSerial = self->m_ConfigSerial;
    State->Attempts = self->m_Attempt;
    State->StreamRate = self->m_FormatRate;
    State->StreamChannels = self->m_FormatChannels;
    State->StreamBits = self->m_FormatBits;
    State->SinkDelayTenthMs = self->m_SinkDelayTenthMs;
    State->Media = self->m_Media;
    KeReleaseSpinLock(&self->m_StateLock, oldIrql);
}

/* Record the sink's last reported delay (DELAY_REPORT, units of 0.1 ms).
 * The payload's ACP SEID names our source SEP; accept any non-zero SEID and
 * keep the delay value.  Malformed reports are ignored (the command is still
 * accepted so the sink does not tear the stream down). */
void CA2dpSession::NoteDelayReport(_In_reads_bytes_(Length) const uint8_t *Payload,
                                   _In_ size_t Length)
{
    uint8_t seid = 0;
    uint16_t delay = 0;
    KIRQL oldIrql;

    if (Payload == NULL ||
        avdtp_parse_delay_report(Payload, Length, &seid, &delay) != 0 ||
        seid == 0) {
        return;
    }
    KeAcquireSpinLock(&m_StateLock, &oldIrql);
    m_SinkDelayTenthMs = (ULONG)delay;
    KeReleaseSpinLock(&m_StateLock, oldIrql);
}

BOOLEAN CA2dpSession::IsStreaming() const
{
    EAD_SESSION_STATE state;

    RtlZeroMemory(&state, sizeof(state));
    GetState(&state);
    return state.Streaming;
}

EAD_CODEC CA2dpSession::Codec() const
{
    EAD_SESSION_STATE state;

    RtlZeroMemory(&state, sizeof(state));
    GetState(&state);
    return state.Codec;
}

ULONG CA2dpSession::ConfigSerial() const
{
    EAD_SESSION_STATE state;

    RtlZeroMemory(&state, sizeof(state));
    GetState(&state);
    return state.ConfigSerial;
}

ULONG CA2dpSession::Attempts() const
{
    EAD_SESSION_STATE state;

    RtlZeroMemory(&state, sizeof(state));
    GetState(&state);
    return state.Attempts;
}

ULONG CA2dpSession::StreamRate() const
{
    EAD_SESSION_STATE state;

    RtlZeroMemory(&state, sizeof(state));
    GetState(&state);
    return state.StreamRate;
}

ULONG CA2dpSession::StreamChannels() const
{
    EAD_SESSION_STATE state;

    RtlZeroMemory(&state, sizeof(state));
    GetState(&state);
    return state.StreamChannels;
}

ULONG CA2dpSession::StreamBits() const
{
    EAD_SESSION_STATE state;

    RtlZeroMemory(&state, sizeof(state));
    GetState(&state);
    return state.StreamBits;
}

NTSTATUS CA2dpSession::Initialize(_In_ CA2dpBthTransport *Transport,
                                  _In_ PDEVICE_OBJECT Fdo,
                                  _In_ PDEVICE_OBJECT Pdo,
                                  _In_opt_ CAdapterCommon *Adapter)
{
    if (Transport == NULL || Fdo == NULL || Pdo == NULL) {
        return STATUS_INVALID_PARAMETER;
    }
    m_Transport = Transport;
    m_Fdo = Fdo;
    m_Pdo = Pdo;
    m_Adapter = Adapter;
    return STATUS_SUCCESS;
}

NTSTATUS CA2dpSession::Start()
{
    NTSTATUS    status;
    HANDLE      threadHandle = NULL;

    if (m_Transport == NULL || m_Fdo == NULL) {
        return STATUS_INVALID_DEVICE_STATE;
    }
    if (m_Thread != NULL) {
        return STATUS_SUCCESS;
    }

    InterlockedExchange(&m_Stop, 0);
    InterlockedExchange(&m_AudioActive, 0);
    KeClearEvent(&m_StopEvent);
    KeClearEvent(&m_ReceiveEvent);
    KeClearEvent(&m_DisconnectEvent);
    KeClearEvent(&m_AudioEvent);

    status = PsCreateSystemThread(&threadHandle,
                                  THREAD_ALL_ACCESS,
                                  NULL,
                                  NULL,
                                  NULL,
                                  ThreadEntry,
                                  this);
    if (!NT_SUCCESS(status)) {
        return status;
    }

    status = ObReferenceObjectByHandle(threadHandle, THREAD_ALL_ACCESS, NULL,
                                       KernelMode, (PVOID *)&m_Thread, NULL);
    if (!NT_SUCCESS(status)) {
        /* Same cleanup as the pump: the thread is already running and holds
         * a pointer to this session.  Stop it and wait on the raw handle
         * before returning failure, or the caller could free the session
         * while the thread is still executing Run(). */
        m_Thread = NULL;
        InterlockedExchange(&m_Stop, 1);
        KeSetEvent(&m_StopEvent, IO_NO_INCREMENT, FALSE);
        KeSetEvent(&m_ReceiveEvent, IO_NO_INCREMENT, FALSE);
        KeSetEvent(&m_DisconnectEvent, IO_NO_INCREMENT, FALSE);
        (void)ZwWaitForSingleObject(threadHandle, FALSE, NULL);
        ZwClose(threadHandle);
        InterlockedExchange(&m_Stop, 0);
        KeClearEvent(&m_StopEvent);
        KeClearEvent(&m_ReceiveEvent);
        KeClearEvent(&m_DisconnectEvent);
        return status;
    }
    ZwClose(threadHandle);

    return STATUS_SUCCESS;
}

void CA2dpSession::Stop()
{
    if (m_Thread == NULL) {
        return;
    }

    InterlockedExchange(&m_Stop, 1);
    KeSetEvent(&m_StopEvent, IO_NO_INCREMENT, FALSE);
    KeSetEvent(&m_ReceiveEvent, IO_NO_INCREMENT, FALSE);
    KeSetEvent(&m_DisconnectEvent, IO_NO_INCREMENT, FALSE);

    /* The thread may be parked in a BRB wait that the port has not completed
     * (a dead link, a stuck stack).  Cancel it so removal cannot hang; the
     * submitter then returns with STATUS_CANCELLED. */
    if (m_Transport != NULL) {
        m_Transport->CancelPending();
    }

    KeWaitForSingleObject(m_Thread, Executive, KernelMode, FALSE, NULL);
    ObDereferenceObject(m_Thread);
    m_Thread = NULL;
}

/*=============================================================================
 * Indications (called by the port; may be at DISPATCH_LEVEL)
 *===========================================================================*/

void CA2dpSession::IndicationCallback(_In_opt_ PVOID Context,
                                      _In_ INDICATION_CODE Indication,
                                      _In_ PINDICATION_PARAMETERS Parameters)
{
    CA2dpSession *session = (CA2dpSession *)Context;

    if (session != NULL) {
        session->OnIndication(Indication, Parameters);
    }
}

void CA2dpSession::OnIndication(_In_ INDICATION_CODE Indication,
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

/*=============================================================================
 * Thread body
 *===========================================================================*/

_Function_class_(KSTART_ROUTINE)
void CA2dpSession::ThreadEntry(_In_ PVOID Context)
{
    CA2dpSession *session = (CA2dpSession *)Context;

    if (session != NULL) {
        session->Run();
    }

    PsTerminateSystemThread(STATUS_SUCCESS);
}

void CA2dpSession::Run()
{
    LARGE_INTEGER freq;

    (void)KeQueryPerformanceCounter(&freq);

    /* One attempt is "open the signalling channel, negotiate, stream, idle
     * until the link, the sink or the audio stream ends it".  Review R5: the
     * thread only negotiates while someone is actually playing (the pump
     * signals demand through SetAudioActive), and RunOnce closes the stream
     * after EAD_STREAM_IDLE_CLOSE_MS of silence.  A sink that closes an
     * idle stream is therefore not re-opened immediately; a stream lost while
     * audio is still playing (link drop) is retried after a back-off. */
    for (;;) {
        BOOLEAN peerClosed = FALSE;

        if (!WaitForAudio()) {
            break;
        }

        {
            KIRQL oldIrql;

            KeAcquireSpinLock(&m_StateLock, &oldIrql);
            m_Attempt++;
            m_Streaming = FALSE;
            m_Configured = FALSE;
            m_Signalling = NULL;
            m_Media = NULL;
            m_RemoteSeid = 0;
            m_Codec = EAD_CODEC_NONE;
            RtlZeroMemory(&m_Config, sizeof(m_Config));
            RtlZeroMemory(&m_LdacConfig, sizeof(m_LdacConfig));
            RtlZeroMemory(&m_LhdcConfig, sizeof(m_LhdcConfig));
            RtlZeroMemory(&m_SbcAdvertised, sizeof(m_SbcAdvertised));
            RtlZeroMemory(&m_LdacAdvertised, sizeof(m_LdacAdvertised));
            RtlZeroMemory(&m_LhdcAdvertised, sizeof(m_LhdcAdvertised));
            m_HaveSbcAdvertised = FALSE;
            m_HaveLdacAdvertised = FALSE;
            m_HaveLhdcAdvertised = FALSE;
            m_SinkDelayTenthMs = 0;
            KeReleaseSpinLock(&m_StateLock, oldIrql);
        }

        RunOnce(&peerClosed);

        if (Stopping()) {
            break;
        }

        /* Back-off before retrying while audio is still requested.  It ends
         * early when the audio stream stops, so a quick pause/resume is not
         * delayed by a full back-off. */
        if (m_AudioActive > 0) {
            LARGE_INTEGER start;
            LARGE_INTEGER now;

            start = KeQueryPerformanceCounter(NULL);
            for (;;) {
                LARGE_INTEGER interval;
                ULONGLONG     elapsedMs;

                if (Stopping() || m_AudioActive <= 0) {
                    break;
                }
                interval.QuadPart = -(LONGLONG)100 * 10000LL;   /* 100 ms */
                (void)KeWaitForSingleObject(&m_StopEvent, Executive, KernelMode,
                                            FALSE, &interval);
                now = KeQueryPerformanceCounter(NULL);
                elapsedMs = (freq.QuadPart != 0)
                                ? ((ULONGLONG)(now.QuadPart - start.QuadPart) * 1000ull /
                                   (ULONGLONG)freq.QuadPart)
                                : 2000ull;
                if (elapsedMs >= 2000ull) {
                    break;
                }
            }
        }
    }

    EadDiagRecord(EAD_DIAG_THREAD_EXIT, STATUS_SUCCESS, m_Attempt, 0);
}

static BOOLEAN EadSbcCfgEqual(const avdtp_sbc_caps_t *A,
                              const avdtp_sbc_caps_t *B)
{
    return (A->sampling_freq == B->sampling_freq &&
            A->channel_mode == B->channel_mode &&
            A->block_length == B->block_length &&
            A->subbands == B->subbands &&
            A->allocation == B->allocation &&
            A->min_bitpool == B->min_bitpool &&
            A->max_bitpool == B->max_bitpool) ? TRUE : FALSE;
}

static BOOLEAN EadLdacCfgEqual(const avdtp_ldac_caps_t *A,
                               const avdtp_ldac_caps_t *B)
{
    return (A->sampling_freq == B->sampling_freq &&
            A->channel_mode == B->channel_mode) ? TRUE : FALSE;
}

static BOOLEAN EadLhdcCfgEqual(const avdtp_lhdc_caps_t *A,
                               const avdtp_lhdc_caps_t *B)
{
    return (A->sampling_freq == B->sampling_freq &&
            A->bitrate_and_depth == B->bitrate_and_depth &&
            A->frame_len_and_version == B->frame_len_and_version &&
            A->features == B->features &&
            A->reserved == B->reserved) ? TRUE : FALSE;
}

/* Switch an already-open stream to a new KS stream format without closing
 * it: AVDTP RECONFIGURE on the same codec (§8.9).  If the new stream format
 * needs the same codec configuration (for example only the PCM bit depth
 * changed, or a 192 kHz stream becomes 96 kHz while the codec stays at
 * 96 kHz), no signalling is needed at all; only the encoder is reinitialised
 * through a bumped ConfigSerial.  Returns FALSE when the stream should be
 * closed and renegotiated (codec cannot carry the new format, or the sink
 * rejected every candidate). */
BOOLEAN CA2dpSession::TryReconfigure(_In_ ULONG Rate, _In_ ULONG Channels,
                                     _In_ ULONG Bits, _In_ ULONG FormatSerial)
{
    uint8_t command[64];
    uint8_t payload[64];
    size_t payloadLength = 0;
    int built;
    NTSTATUS status = STATUS_NOT_SUPPORTED;
    EAD_CODEC codec;
    avdtp_sbc_caps_t sbcCfg;
    avdtp_ldac_caps_t ldacCfg;
    avdtp_lhdc_caps_t lhdcCfg;
    KIRQL oldIrql;

    if (Rate == 0 || Channels != 2 ||
        (Bits != 16 && Bits != 24 && Bits != 32)) {
        return FALSE;
    }

    KeAcquireSpinLock(&m_StateLock, &oldIrql);
    codec = m_Codec;
    sbcCfg = m_Config;
    ldacCfg = m_LdacConfig;
    lhdcCfg = m_LhdcConfig;
    KeReleaseSpinLock(&m_StateLock, oldIrql);

    if (codec == EAD_CODEC_SBC) {
        avdtp_sbc_caps_t candidates[EAD_MAX_SBC_CANDIDATES];
        ULONG count;
        ULONG ci;

        if (!m_HaveSbcAdvertised) {
            return FALSE;
        }
        count = EadBuildSbcCandidates(&m_SbcAdvertised, Rate, Channels,
                                      candidates, EAD_MAX_SBC_CANDIDATES);
        if (count == 0) {
            return FALSE;
        }
        for (ci = 0; ci < count; ci++) {
            if (EadSbcCfgEqual(&candidates[ci], &sbcCfg)) {
                KeAcquireSpinLock(&m_StateLock, &oldIrql);
                m_ConfigFormatSerial = FormatSerial;
                m_ConfigSerial++;
                KeReleaseSpinLock(&m_StateLock, oldIrql);
                return TRUE;
            }
            m_Tl = (uint8_t)((m_Tl + 1) & 0x0F);
            built = avdtp_build_reconfigure_sbc(
                        command + AVDTP_HDR_LEN,
                        sizeof(command) - AVDTP_HDR_LEN,
                        m_RemoteSeid, &candidates[ci]);
            if (built <= 0 ||
                avdtp_build_header(command, sizeof(command), m_Tl,
                                   AVDTP_PKT_SINGLE, AVDTP_MSG_COMMAND,
                                   AVDTP_SIG_RECONFIGURE) != 0) {
                return FALSE;
            }
            built += AVDTP_HDR_LEN;
            status = RequestResponse(AVDTP_SIG_RECONFIGURE, m_Tl, command,
                                     (size_t)built, payload, sizeof(payload),
                                     &payloadLength);
            if (NT_SUCCESS(status)) {
                KeAcquireSpinLock(&m_StateLock, &oldIrql);
                m_Config = candidates[ci];
                m_ConfigSerial++;
                m_ConfigFormatSerial = FormatSerial;
                KeReleaseSpinLock(&m_StateLock, oldIrql);
                return TRUE;
            }
            if (status != STATUS_NOT_SUPPORTED) {
                return FALSE;
            }
        }
        return FALSE;
    }

    if (codec == EAD_CODEC_LDAC) {
        avdtp_ldac_caps_t next;
        uint8_t sf;

        if (!m_HaveLdacAdvertised) {
            return FALSE;
        }
        sf = EadSelectLdacSf(Rate, m_LdacAdvertised.sampling_freq);
        if (sf == 0) {
            return FALSE;
        }
        next = ldacCfg;
        next.sampling_freq = sf;
        if (EadLdacCfgEqual(&next, &ldacCfg)) {
            KeAcquireSpinLock(&m_StateLock, &oldIrql);
            m_ConfigFormatSerial = FormatSerial;
            m_ConfigSerial++;
            KeReleaseSpinLock(&m_StateLock, oldIrql);
            return TRUE;
        }
        m_Tl = (uint8_t)((m_Tl + 1) & 0x0F);
        built = avdtp_build_reconfigure_ldac(
                    command + AVDTP_HDR_LEN,
                    sizeof(command) - AVDTP_HDR_LEN,
                    m_RemoteSeid, &next);
        if (built <= 0 ||
            avdtp_build_header(command, sizeof(command), m_Tl,
                               AVDTP_PKT_SINGLE, AVDTP_MSG_COMMAND,
                               AVDTP_SIG_RECONFIGURE) != 0) {
            return FALSE;
        }
        built += AVDTP_HDR_LEN;
        status = RequestResponse(AVDTP_SIG_RECONFIGURE, m_Tl, command,
                                 (size_t)built, payload, sizeof(payload),
                                 &payloadLength);
        if (!NT_SUCCESS(status)) {
            return FALSE;
        }
        KeAcquireSpinLock(&m_StateLock, &oldIrql);
        m_LdacConfig = next;
        m_ConfigSerial++;
        m_ConfigFormatSerial = FormatSerial;
        KeReleaseSpinLock(&m_StateLock, oldIrql);
        return TRUE;
    }

    if (codec == EAD_CODEC_LHDC) {
        avdtp_lhdc_caps_t tries[2];
        ULONG tryCount = 0;
        ULONG ti;
        avdtp_lhdc_caps_t cand;

        if (!m_HaveLhdcAdvertised) {
            return FALSE;
        }
        if (EadBuildLhdcCandidate(&m_LhdcAdvertised, Rate, Bits, TRUE, &cand)) {
            tries[tryCount++] = cand;
        }
        if (EadBuildLhdcCandidate(&m_LhdcAdvertised, Rate, Bits, FALSE, &cand)) {
            if (tryCount == 0 || !EadLhdcCfgEqual(&cand, &tries[0])) {
                tries[tryCount++] = cand;
            }
        }
        if (tryCount == 0) {
            return FALSE;
        }
        for (ti = 0; ti < tryCount; ti++) {
            if (EadLhdcCfgEqual(&tries[ti], &lhdcCfg)) {
                KeAcquireSpinLock(&m_StateLock, &oldIrql);
                m_ConfigFormatSerial = FormatSerial;
                m_ConfigSerial++;
                KeReleaseSpinLock(&m_StateLock, oldIrql);
                return TRUE;
            }
            m_Tl = (uint8_t)((m_Tl + 1) & 0x0F);
            built = avdtp_build_reconfigure_lhdc(
                        command + AVDTP_HDR_LEN,
                        sizeof(command) - AVDTP_HDR_LEN,
                        m_RemoteSeid, &tries[ti]);
            if (built <= 0 ||
                avdtp_build_header(command, sizeof(command), m_Tl,
                                   AVDTP_PKT_SINGLE, AVDTP_MSG_COMMAND,
                                   AVDTP_SIG_RECONFIGURE) != 0) {
                return FALSE;
            }
            built += AVDTP_HDR_LEN;
            status = RequestResponse(AVDTP_SIG_RECONFIGURE, m_Tl, command,
                                     (size_t)built, payload, sizeof(payload),
                                     &payloadLength);
            if (NT_SUCCESS(status)) {
                KeAcquireSpinLock(&m_StateLock, &oldIrql);
                m_LhdcConfig = tries[ti];
                m_ConfigSerial++;
                m_ConfigFormatSerial = FormatSerial;
                KeReleaseSpinLock(&m_StateLock, oldIrql);
                return TRUE;
            }
            if (status != STATUS_NOT_SUPPORTED) {
                return FALSE;
            }
        }
        return FALSE;
    }

    return FALSE;
}

void CA2dpSession::RunOnce(_Out_ BOOLEAN *PeerClosedOut)
{
    NTSTATUS    status;
    int         attempt;
    int         teardownSignal = 0;
    BOOLEAN     streaming = FALSE;
    BOOLEAN     peerClosed = FALSE;
    L2CAP_CHANNEL_HANDLE sigHandle = NULL;
    L2CAP_CHANNEL_HANDLE mediaHandle = NULL;

    *PeerClosedOut = FALSE;

    /* Stage 1 (session start) is recorded by the adapter before it creates
     * this thread, so a thread-creation failure is visible too. */

    /* The adapter tries the BRB interface in StartDevice, but the radio may
     * not be ready yet (boot / reconnect).  Retry it here on every attempt;
     * the outer loop backs off 2 s while audio is still requested. */
    if (!m_Transport->IsReady()) {
        status = m_Transport->Initialize(m_Fdo, m_Pdo);
        EadDiagRecord(EAD_DIAG_TRANSPORT_INIT, status,
                      (ULONG)(ULONG_PTR)m_Pdo, 0);
        if (!NT_SUCCESS(status)) {
            goto done;
        }
    } else {
        EadDiagRecord(EAD_DIAG_TRANSPORT_INIT, STATUS_SUCCESS, 0, 0);
    }

    /* The address property belongs to the enumerator-created device, so it is
     * present by the time the node starts; the retry covers a slow stack. */
    status = STATUS_DEVICE_NOT_READY;
    for (attempt = 0; attempt < 50 && !Stopping(); attempt++) {
        status = m_Transport->GetPeerAddress(&m_Peer);
        if (NT_SUCCESS(status)) {
            break;
        }
        {
            LARGE_INTEGER interval;
            interval.QuadPart = -(LONGLONG)100 * 10000LL;   /* 100 ms */
            KeWaitForSingleObject(&m_StopEvent, Executive, KernelMode, FALSE, &interval);
        }
    }
    EadDiagRecord(EAD_DIAG_PEER_ADDRESS, status,
                     (ULONG)(m_Peer & 0xFFFFFFFFull),
                     (ULONG)(m_Peer >> 32));
    if (!NT_SUCCESS(status)) {
        goto done;
    }

    /* Wake the ACL so the first channel open does not race the page timer.
     * Best effort: a failure here does not stop the open attempt. */
    status = m_Transport->EnterActiveMode(m_Peer);
    EadDiagRecord(EAD_DIAG_ACTIVE_MODE, status, 0, 0);

    status = OpenSignalling();
    EadDiagRecord(EAD_DIAG_SIGNALLING_OPEN, status,
                     (ULONG)(ULONG_PTR)m_Signalling, m_OpenVariant);
    if (!NT_SUCCESS(status)) {
        goto done;
    }

    status = Negotiate();
    if (!NT_SUCCESS(status)) {
        goto done;
    }

    {
        KIRQL oldIrql;

        KeAcquireSpinLock(&m_StateLock, &oldIrql);
        m_Streaming = TRUE;
        KeReleaseSpinLock(&m_StateLock, oldIrql);
    }
    streaming = TRUE;
    EadDiagRecord(EAD_DIAG_STREAMING, STATUS_SUCCESS, m_RemoteSeid,
                     (m_Codec == EAD_CODEC_LDAC)
                         ? (((ULONG)m_LdacConfig.sampling_freq << 8) |
                            (ULONG)m_LdacConfig.channel_mode)
                         : (m_Codec == EAD_CODEC_LHDC)
                             ? (((ULONG)m_LhdcConfig.sampling_freq << 8) |
                                (ULONG)m_LhdcConfig.bitrate_and_depth)
                             : (ULONG)m_Config.max_bitpool);

    /* Idle: service whatever the peer sends on the signalling channel.  An
     * unanswered command is a reason for a strict sink to tear the stream
     * down, so every command gets a response: DELAY_REPORT is accepted,
     * anything unsupported is rejected explicitly (AVDTP 1.3 8.4), and a
     * peer-initiated CLOSE is acknowledged. */
    {
        LARGE_INTEGER freq;
        LARGE_INTEGER idleSince;

        (void)KeQueryPerformanceCounter(&freq);
        idleSince.QuadPart = 0;

    while (!Stopping() && KeReadStateEvent(&m_DisconnectEvent) == 0) {
        uint8_t         payload[256];
        size_t          payloadLength = 0;
        uint8_t         signal = 0;
        uint8_t         tl = 0;
        avdtp_msg_type_t type = AVDTP_MSG_COMMAND;

        /* The KS stream format changed under an established stream (for
         * example the user picked a new format in Sound settings): close it
         * and let the outer loop renegotiate for the new format. */
        {
            ULONG fmtSerial;
            ULONG cfgSerial;
            ULONG fmtRate;
            ULONG fmtChannels;
            ULONG fmtBits;
            KIRQL oldIrql;

            KeAcquireSpinLock(&m_StateLock, &oldIrql);
            fmtSerial = m_FormatSerial;
            cfgSerial = m_ConfigFormatSerial;
            fmtRate = m_FormatRate;
            fmtChannels = m_FormatChannels;
            fmtBits = m_FormatBits;
            KeReleaseSpinLock(&m_StateLock, oldIrql);
            if (fmtSerial != cfgSerial) {
                if (TryReconfigure(fmtRate, fmtChannels, fmtBits, fmtSerial)) {
                    EAD_DPF("AVDTP: stream reconfigured for new format\n");
                    continue;
                }
                EAD_DPF("AVDTP: stream format changed, closing for renegotiation\n");
                status = STATUS_SUCCESS;
                break;
            }
        }

        /* Review R5: close the stream once the audio pump has been idle for
         * EAD_STREAM_IDLE_CLOSE_MS (a stopped player, a long pause).  A
         * short pause keeps the stream so resume is immediate. */
        if (m_AudioActive <= 0) {
            LARGE_INTEGER now = KeQueryPerformanceCounter(NULL);

            if (idleSince.QuadPart == 0) {
                idleSince = now;
            } else if (freq.QuadPart != 0 &&
                       (now.QuadPart - idleSince.QuadPart) >=
                           (freq.QuadPart / 1000) * EAD_STREAM_IDLE_CLOSE_MS) {
                EAD_DPF("AVDTP: audio idle, closing the stream\n");
                status = STATUS_SUCCESS;    /* deliberate close, not a failure */
                break;      /* common teardown sends CLOSE */
            }
        } else {
            idleSince.QuadPart = 0;
        }

        status = ReceiveMessage(payload, sizeof(payload), &payloadLength,
                                &signal, &tl, &type, 250);
        if (status == STATUS_IO_TIMEOUT || status == STATUS_TIMEOUT) {
            continue;
        }
        if (status == STATUS_BUFFER_TOO_SMALL) {
            /* A peer command larger than the idle scratch buffer: ignore it
             * instead of tearing down a live stream. */
            continue;
        }
        if (!NT_SUCCESS(status)) {
            break;
        }

        /* Record what the sink says.  A sink that considers our media packets
         * malformed answers them on the channel it received them on, so a run
         * of responses here while audio is streaming is evidence about where
         * the packets actually landed.  Throttled: the first few and then
         * every 64th, so a chatty sink cannot flood the registry. */
        m_RxCount++;
        m_LastRxSignal = (ULONG)signal;
        m_LastRxType = (ULONG)type;
        if (m_RxCount <= 8 || (m_RxCount % 64u) == 0) {
            EadDiagRx(m_RxCount, m_LastRxSignal, m_LastRxType);
        }

        if (type != AVDTP_MSG_COMMAND) {
            /* A response with no outstanding request (a late answer from a
             * previous session) is dropped. */
            continue;
        }

        if (signal == AVDTP_SIG_CLOSE || signal == AVDTP_SIG_ABORT) {
            uint8_t reply[AVDTP_HDR_LEN];
            uint8_t seid = 0;

            EAD_DPF("AVDTP: peer requested stream teardown (sig %u)\n", signal);

            /* 8.15.2 / 8.16.2: both CLOSE and ABORT are acknowledged with a
             * RESPONSE_ACCEPT when the command carries a valid SEID (1..62);
             * only an invalid SEID gets no answer.  An ABORT is answered even
             * in the IDLE state (8.16.2 and 8.18). */
            if (payloadLength >= 1) {
                seid = (uint8_t)((payload[0] >> 2) & 0x3Fu);
            }
            if (seid >= 1 && seid <= 62 &&
                avdtp_build_header(reply, sizeof(reply), tl, AVDTP_PKT_SINGLE,
                                   AVDTP_MSG_RESPONSE_ACCEPT,
                                   (avdtp_signal_id_t)signal) == 0) {
                (void)m_Transport->Send(m_Signalling, reply, AVDTP_HDR_LEN);
            }

            teardownSignal = 0;     /* already agreed; nothing more to send */
            peerClosed = TRUE;
            status = STATUS_SUCCESS;
            streaming = FALSE;
            break;
        }

        {
            uint8_t reply[AVDTP_HDR_LEN];
            avdtp_signal_id_t replySignal;
            avdtp_msg_type_t  replyType;

            if (signal == AVDTP_SIG_DELAY_REPORT) {
                NoteDelayReport(payload, payloadLength);
                replySignal = AVDTP_SIG_DELAY_REPORT;
                replyType = AVDTP_MSG_RESPONSE_ACCEPT;
            } else {
                replySignal = (avdtp_signal_id_t)signal;
                replyType = AVDTP_MSG_GENERAL_REJECT;
            }

            if (avdtp_build_header(reply, sizeof(reply), tl, AVDTP_PKT_SINGLE,
                                   replyType, replySignal) == 0) {
                (void)m_Transport->Send(m_Signalling, reply, AVDTP_HDR_LEN);
            }
        }
    }
    }

    /* Fall through to the common teardown below; `streaming` tells it what
     * state the stream reached. */

done:
    /* End whatever state the stream reached.  Nothing to send if the peer
     * ended it; CLOSE for a started stream; ABORT for a stream that was
     * configured but never started. */
    if (!peerClosed) {
        if (streaming) {
            teardownSignal = AVDTP_SIG_CLOSE;
        } else if (m_Configured) {
            teardownSignal = AVDTP_SIG_ABORT;
        }
    }
    {
        KIRQL oldIrql;

        KeAcquireSpinLock(&m_StateLock, &oldIrql);
        m_Streaming = FALSE;
        sigHandle = m_Signalling;
        mediaHandle = m_Media;
        m_Signalling = NULL;
        m_Media = NULL;
        KeReleaseSpinLock(&m_StateLock, oldIrql);
    }

    if (sigHandle != NULL && m_RemoteSeid != 0 && teardownSignal != 0) {
        uint8_t cmd[8];
        int     built = avdtp_build_seid_command(cmd, sizeof(cmd),
                                                 (uint8_t)((m_Tl + 1) & 0x0F),
                                                 (avdtp_signal_id_t)teardownSignal,
                                                 m_RemoteSeid);
        if (built > 0) {
            (void)m_Transport->Send(sigHandle, cmd, (ULONG)built);
        }
    }

    if (mediaHandle != NULL) {
        (void)m_Transport->CloseChannel(mediaHandle);
    }
    if (sigHandle != NULL) {
        (void)m_Transport->CloseChannel(sigHandle);
    }

    /* The teardown record keeps the failure status and why the attempt ended;
     * with the end-of-run values in the diag (M2End*), the main M2Stage value
     * stays at the last real step, which is what a failure has to be read
     * from. */
    EadDiagRecord(EAD_DIAG_TEARDOWN, status, m_Attempt, peerClosed);
    *PeerClosedOut = peerClosed;
}

/*=============================================================================
 * Media path (called from the audio pump thread)
 *===========================================================================*/

NTSTATUS CA2dpSession::SendMedia(_In_reads_bytes_(Length) const void *Data,
                                 _In_ ULONG Length)
{
    EAD_SESSION_STATE state;

    if (Data == NULL || Length == 0) {
        return STATUS_DEVICE_NOT_READY;
    }
    RtlZeroMemory(&state, sizeof(state));
    GetState(&state);
    if (state.Media == NULL || !state.Streaming) {
        return STATUS_DEVICE_NOT_READY;
    }
    /* 200 ms is several frame periods: long enough for a normal ACL burst,
     * short enough that a stalled transport costs at most a few frames. */
    return m_Transport->Send(state.Media, Data, Length, 200, EAD_BRB_SCOPE_MEDIA);
}

void CA2dpSession::CancelPendingMediaIo()
{
    if (m_Transport != NULL) {
        m_Transport->CancelPendingMedia();
    }
}

void CA2dpSession::ClearCancelPendingMediaIo()
{
    if (m_Transport != NULL) {
        m_Transport->ClearCancelPendingMedia();
    }
}

/*=============================================================================
 * Audio demand (review R5)
 *===========================================================================*/

void CA2dpSession::SetStreamFormat(_In_ ULONG Rate, _In_ ULONG Channels,
                                   _In_ ULONG Bits)
{
    KIRQL oldIrql;

    KeAcquireSpinLock(&m_StateLock, &oldIrql);
    if (m_FormatRate != Rate || m_FormatChannels != Channels ||
        m_FormatBits != Bits) {
        m_FormatRate = Rate;
        m_FormatChannels = Channels;
        m_FormatBits = Bits;
        m_FormatSerial++;
    }
    KeReleaseSpinLock(&m_StateLock, oldIrql);
}

void CA2dpSession::SetAudioActive(_In_ BOOLEAN Active)
{
    if (Active) {
        InterlockedIncrement(&m_AudioActive);
        KeSetEvent(&m_AudioEvent, IO_NO_INCREMENT, FALSE);
    } else {
        LONG count = InterlockedDecrement(&m_AudioActive);

        if (count < 0) {
            InterlockedExchange(&m_AudioActive, 0);
        }
        if (m_AudioActive <= 0) {
            KeClearEvent(&m_AudioEvent);
        }
    }
}

/* Blocks the session thread until the audio pump wants a stream (or the
 * session is stopping).  The pump sets m_AudioEvent when its stream enters
 * RUN, so the negotiation starts immediately; the 1 s timeout only re-checks
 * the stop flag. */
BOOLEAN CA2dpSession::WaitForAudio()
{
    for (;;) {
        LARGE_INTEGER timeout;
        PVOID         objects[2];
        NTSTATUS      status;

        if (Stopping()) {
            return FALSE;
        }
        if (m_AudioActive > 0) {
            return TRUE;
        }
        objects[0] = &m_StopEvent;
        objects[1] = &m_AudioEvent;
        timeout.QuadPart = -10000000LL;     /* 1 s */
        status = KeWaitForMultipleObjects(2, objects, WaitAny, Executive,
                                          KernelMode, FALSE, &timeout, NULL);
        if (status == STATUS_WAIT_0) {
            return FALSE;
        }
    }
}

/*=============================================================================
 * Signalling channel
 *===========================================================================*/

NTSTATUS CA2dpSession::OpenSignalling()
{
    NTSTATUS status;
    L2CAP_CHANNEL_HANDLE handle = NULL;
    KIRQL oldIrql;

    /* Variant 1: the configured channel (MTU range + indications). */
    status = m_Transport->OpenChannel(AVDTP_PSM,
                                      m_Peer,
                                      48,
                                      EAD_L2CAP_MTU_PREF,
                                      TRUE,
                                      IndicationCallback,
                                      this,
                                      m_Fdo,
                                      &handle);
    if (NT_SUCCESS(status)) {
        KeAcquireSpinLock(&m_StateLock, &oldIrql);
        m_Signalling = handle;
        KeReleaseSpinLock(&m_StateLock, oldIrql);
        m_OpenVariant = 1;
        m_SigVariant = 1;
        return status;
    }

    /* Variant 2: the smallest legal open - no configuration block, no
     * callbacks.  BTHPORT rejected the configured BRB on the first hardware
     * run (0xC000000D); reads still work on a bare channel (the session polls
     * with timeouts), so this keeps the bring-up moving and the diag records
     * which form the stack accepted. */
    handle = NULL;
    status = m_Transport->OpenChannel(AVDTP_PSM,
                                      m_Peer,
                                      48,
                                      EAD_L2CAP_MTU_PREF,
                                      FALSE,
                                      NULL,
                                      NULL,
                                      NULL,
                                      &handle);
    if (NT_SUCCESS(status)) {
        KeAcquireSpinLock(&m_StateLock, &oldIrql);
        m_Signalling = handle;
        KeReleaseSpinLock(&m_StateLock, oldIrql);
    }
    m_OpenVariant = 2;
    m_SigVariant = 2;
    return status;
}

NTSTATUS CA2dpSession::OpenMedia()
{
    NTSTATUS status;
    L2CAP_CHANNEL_HANDLE handle = NULL;
    KIRQL oldIrql;
    USHORT   mtuMax = (Codec() == EAD_CODEC_LDAC)
                          ? EAD_L2CAP_MTU_LDAC
                          : EAD_L2CAP_MTU_PREF;

    status = m_Transport->OpenChannel(AVDTP_PSM,
                                      m_Peer,
                                      EAD_L2CAP_MTU_MIN,
                                      mtuMax,
                                      TRUE,
                                      IndicationCallback,
                                      this,
                                      m_Fdo,
                                      &handle);
    if (NT_SUCCESS(status)) {
        KeAcquireSpinLock(&m_StateLock, &oldIrql);
        m_Media = handle;
        KeReleaseSpinLock(&m_StateLock, oldIrql);
        m_OpenVariant = 1;
        m_MediaVariant = 1;
        return status;
    }

    handle = NULL;
    status = m_Transport->OpenChannel(AVDTP_PSM,
                                      m_Peer,
                                      EAD_L2CAP_MTU_MIN,
                                      mtuMax,
                                      FALSE,
                                      NULL,
                                      NULL,
                                      NULL,
                                      &handle);
    if (NT_SUCCESS(status)) {
        KeAcquireSpinLock(&m_StateLock, &oldIrql);
        m_Media = handle;
        KeReleaseSpinLock(&m_StateLock, oldIrql);
    }
    m_OpenVariant = 2;
    m_MediaVariant = 2;
    return status;
}

/*=============================================================================
 * Message send / receive
 *===========================================================================*/

NTSTATUS CA2dpSession::SendCommand(_In_reads_bytes_(Length) const uint8_t *Data,
                                   _In_ size_t Length)
{
    if (Data == NULL || Length == 0 || Length > 0xFFFF) {
        return STATUS_INVALID_PARAMETER;
    }
    return m_Transport->Send(m_Signalling, Data, (ULONG)Length);
}

NTSTATUS CA2dpSession::ReceiveMessage(_Out_writes_bytes_(Capacity) uint8_t *Payload,
                                      _In_ size_t Capacity,
                                      _Out_ size_t *PayloadLength,
                                      _Out_ uint8_t *SignalOut,
                                      _Out_ uint8_t *TlOut,
                                      _Out_ avdtp_msg_type_t *TypeOut,
                                      _In_ ULONG TimeoutMs)
{
    NTSTATUS        status;
    LARGE_INTEGER   frequency;
    LARGE_INTEGER   now;
    LONGLONG        deadline;
    size_t          assembled = 0;
    BOOLEAN         assembling = FALSE;
    uint8_t         messageSignal = 0;
    uint8_t         messageTl = 0;
    avdtp_msg_type_t messageType = AVDTP_MSG_COMMAND;

    (void)KeQueryPerformanceCounter(&frequency);
    deadline = KeQueryPerformanceCounter(NULL).QuadPart +
               ((LONGLONG)TimeoutMs * frequency.QuadPart) / 1000LL;

    for (;;) {
        ULONG   waitMs;
        ULONG   received = 0;
        avdtp_msg_t msg;

        if (Stopping() || KeReadStateEvent(&m_DisconnectEvent) != 0) {
            return STATUS_CANCELLED;
        }

        now = KeQueryPerformanceCounter(NULL);
        if (now.QuadPart >= deadline) {
            return STATUS_IO_TIMEOUT;
        }
        waitMs = (ULONG)(((deadline - now.QuadPart) * 1000LL) / frequency.QuadPart);
        if (waitMs < 5) {
            /* A 1 ms deadline expires while the port is still processing the
             * BRB, which it then rejects as STATUS_TOO_LATE.  Five
             * milliseconds is still far below any AVDTP response budget. */
            waitMs = 5;
        } else if (waitMs > 250) {
            waitMs = 250;
        }

        /* m_Rx is the object's own buffer: a 672-byte PDU on the thread stack
         * would be fine, but keeping it in the object leaves the stack free
         * for the pump that attaches here next.  The payload is copied out
         * before returning, so m_Rx is free for the next PDU. */
        status = m_Transport->Receive(m_Signalling, m_Rx, sizeof(m_Rx), waitMs, &received);
        if (status == STATUS_IO_TIMEOUT || status == STATUS_TIMEOUT ||
            status == STATUS_TOO_LATE) {
            /* BTHPORT reports the expiry of a timed read as STATUS_TOO_LATE
             * on this stack (measured: M2EndStatus 0xC0000060 on the first
             * attempt).  It is the same benign "nothing arrived yet" case as
             * STATUS_IO_TIMEOUT; treating it as fatal tears the stream down
             * after one idle period.  A rejected read completes immediately,
             * so yield briefly instead of resubmitting in a tight loop. */
            if (status == STATUS_TOO_LATE) {
                LARGE_INTEGER yield;

                yield.QuadPart = -10000LL;      /* 1 ms */
                (void)KeWaitForSingleObject(&m_StopEvent, Executive, KernelMode,
                                            FALSE, &yield);
            }
            continue;
        }
        if (!NT_SUCCESS(status)) {
            return status;
        }
        if (received < AVDTP_HDR_LEN) {
            continue;
        }

        if (avdtp_parse_header(m_Rx, received, &msg) != 0) {
            continue;
        }

        if (msg.packet_type == AVDTP_PKT_SINGLE) {
            if (msg.payload_len > Capacity) {
                return STATUS_BUFFER_TOO_SMALL;
            }
            RtlCopyMemory(Payload, msg.payload, msg.payload_len);
            *PayloadLength = msg.payload_len;
            *SignalOut = (uint8_t)msg.signal_id;
            *TlOut = msg.transaction_label;
            *TypeOut = msg.message_type;
            return STATUS_SUCCESS;
        }

        if (msg.packet_type == AVDTP_PKT_START) {
            if (msg.payload_len > Capacity) {
                return STATUS_BUFFER_TOO_SMALL;
            }
            RtlCopyMemory(Payload, msg.payload, msg.payload_len);
            assembled = msg.payload_len;
            assembling = TRUE;
            messageSignal = (uint8_t)msg.signal_id;
            messageTl = msg.transaction_label;
            messageType = msg.message_type;
            continue;
        }

        if (!assembling) {
            continue;   /* CONTINUE/END without a START: drop */
        }

        if (assembled + msg.payload_len > Capacity) {
            return STATUS_BUFFER_TOO_SMALL;
        }
        RtlCopyMemory(Payload + assembled, msg.payload, msg.payload_len);
        assembled += msg.payload_len;

        if (msg.packet_type == AVDTP_PKT_END) {
            *PayloadLength = assembled;
            *SignalOut = messageSignal;
            *TlOut = messageTl;
            *TypeOut = messageType;
            return STATUS_SUCCESS;
        }
    }
}

NTSTATUS CA2dpSession::RequestResponse(_In_ uint8_t ExpectedSignal,
                                       _In_ uint8_t ExpectedTl,
                                       _In_reads_bytes_(CommandLength) const uint8_t *Command,
                                       _In_ size_t CommandLength,
                                       _Out_writes_bytes_(Capacity) uint8_t *Payload,
                                       _In_ size_t Capacity,
                                       _Out_ size_t *PayloadLength)
{
    NTSTATUS        status;
    LARGE_INTEGER   frequency;
    LONGLONG        deadline;

    *PayloadLength = 0;

    status = SendCommand(Command, CommandLength);
    if (!NT_SUCCESS(status)) {
        return status;
    }

    (void)KeQueryPerformanceCounter(&frequency);
    deadline = KeQueryPerformanceCounter(NULL).QuadPart +
               ((LONGLONG)EAD_AVDTP_TIMEOUT_MS * frequency.QuadPart) / 1000LL;

    for (;;) {
        LARGE_INTEGER now;
        ULONG   waitMs;
        size_t  payloadLength = 0;
        uint8_t signal = 0;
        uint8_t tl = 0;
        avdtp_msg_type_t type = AVDTP_MSG_COMMAND;

        now = KeQueryPerformanceCounter(NULL);
        if (now.QuadPart >= deadline) {
            return STATUS_IO_TIMEOUT;
        }
        waitMs = (ULONG)(((deadline - now.QuadPart) * 1000LL) / frequency.QuadPart) + 1;

        status = ReceiveMessage(Payload, Capacity, &payloadLength,
                                &signal, &tl, &type, waitMs);
        if (!NT_SUCCESS(status)) {
            return status;
        }

    if (type == AVDTP_MSG_COMMAND) {
        /* A peer command arrived while we are waiting for our own response.
         * Answer it per AVDTP instead of silently dropping it (review 3.8):
         * DELAY_REPORT -> ACCEPT, CLOSE/ABORT -> ACCEPT (and stop waiting),
         * anything else -> GENERAL_REJECT. */
        uint8_t reply[AVDTP_HDR_LEN];
        avdtp_signal_id_t replySignal;
        avdtp_msg_type_t replyType;

        if (signal == AVDTP_SIG_CLOSE || signal == AVDTP_SIG_ABORT) {
            uint8_t seid = 0;

            if (payloadLength >= 1) {
                seid = (uint8_t)((Payload[0] >> 2) & 0x3Fu);
            }
            if (seid >= 1 && seid <= 62 &&
                avdtp_build_header(reply, sizeof(reply), tl, AVDTP_PKT_SINGLE,
                                   AVDTP_MSG_RESPONSE_ACCEPT,
                                   (avdtp_signal_id_t)signal) == 0) {
                (void)m_Transport->Send(m_Signalling, reply, AVDTP_HDR_LEN);
            }
            return STATUS_CANCELLED;
        }
        if (signal == AVDTP_SIG_DELAY_REPORT) {
            NoteDelayReport(Payload, payloadLength);
            replySignal = AVDTP_SIG_DELAY_REPORT;
            replyType = AVDTP_MSG_RESPONSE_ACCEPT;
        } else {
            replySignal = (avdtp_signal_id_t)signal;
            replyType = AVDTP_MSG_GENERAL_REJECT;
        }
        if (avdtp_build_header(reply, sizeof(reply), tl, AVDTP_PKT_SINGLE,
                               replyType, replySignal) == 0) {
            (void)m_Transport->Send(m_Signalling, reply, AVDTP_HDR_LEN);
        }
        continue;
    }

    if (signal != ExpectedSignal ||
        tl != ExpectedTl ||
        (type != AVDTP_MSG_RESPONSE_ACCEPT && type != AVDTP_MSG_RESPONSE_REJECT))
    {
        continue;   /* late/reordered response, or not a response */
    }

        if (type == AVDTP_MSG_RESPONSE_REJECT) {
            uint8_t         seid = 0;
            avdtp_error_code_t error = AVDTP_ERR_BAD_STATE;

            if (avdtp_parse_reject(Payload, payloadLength, &seid, &error) == 0) {
                EAD_DPF("AVDTP: signal %u rejected, error 0x%02X\n",
                           ExpectedSignal, (unsigned)error);
            }
            return STATUS_NOT_SUPPORTED;
        }

        *PayloadLength = payloadLength;
        return STATUS_SUCCESS;
    }
}

/*=============================================================================
 * Negotiation
 *===========================================================================*/

NTSTATUS CA2dpSession::Negotiate()
{
    NTSTATUS                status;
    uint8_t                 command[64];
    uint8_t                 payload[512];
    size_t                  payloadLength = 0;
    avdtp_discover_result_t discover;
    avdtp_capabilities_t    capabilities;
    uint8_t                 i;
    int                     built;
    uint8_t                 ldacSeid = 0;
    avdtp_ldac_caps_t       ldacChosen;
    BOOLEAN                 haveLdac = FALSE;
    unsigned                ldacScore = 0;
    uint8_t                 lhdcSeid = 0;
    avdtp_lhdc_caps_t       lhdcChosen;
    avdtp_lhdc_caps_t       lhdcChosenAdv;
    BOOLEAN                 haveLhdc = FALSE;
    BOOLEAN                 haveLhdcAdv = FALSE;
    unsigned                lhdcScore = 0;
    uint8_t                 sbcSeid = 0;
    avdtp_sbc_caps_t        sbcAdvertised;
    BOOLEAN                 haveSbc = FALSE;
    NTSTATUS                lastCapsStatus = STATUS_NOT_FOUND;
    BOOLEAN                 allowLdac;
    BOOLEAN                 allowLhdc;
    BOOLEAN                 allowSbc;
    ULONG                   prefCodec;
    ULONG                   wantRate;
    ULONG                   wantChannels;
    ULONG                   wantBits;
    ULONG                   wantSerial;
    ULONG                   diagLhdcSf = 0;
    ULONG                   diagLhdcBd = 0;
    ULONG                   diagLhdcFf = 0;
    BOOLEAN                 diagLhdcSeen = FALSE;
#ifdef EAD_BRINGUP_DIAG
    uint8_t                 diagCapDump[512];
    uint8_t                 diagCapAllDump[512];
    ULONG                   diagCapLen = 1;
    ULONG                   diagCapAllLen = 1;
#endif

    RtlZeroMemory(&ldacChosen, sizeof(ldacChosen));
    RtlZeroMemory(&lhdcChosen, sizeof(lhdcChosen));
    RtlZeroMemory(&lhdcChosenAdv, sizeof(lhdcChosenAdv));
    RtlZeroMemory(&sbcAdvertised, sizeof(sbcAdvertised));
#ifdef EAD_BRINGUP_DIAG
    RtlZeroMemory(diagCapDump, sizeof(diagCapDump));
    RtlZeroMemory(diagCapAllDump, sizeof(diagCapAllDump));
    diagCapDump[0] = 0;
    diagCapAllDump[0] = 0;
#endif
    m_RemoteSeid = 0;

    /* --- DISCOVER ---------------------------------------------------------*/
    m_Tl = (uint8_t)((m_Tl + 1) & 0x0F);
    if (avdtp_build_header(command, sizeof(command), m_Tl, AVDTP_PKT_SINGLE,
                           AVDTP_MSG_COMMAND, AVDTP_SIG_DISCOVER) != 0) {
        return STATUS_INTERNAL_ERROR;
    }

    status = RequestResponse(AVDTP_SIG_DISCOVER, m_Tl, command, AVDTP_HDR_LEN,
                             payload, sizeof(payload), &payloadLength);
    if (!NT_SUCCESS(status)) {
        EadDiagRecord(EAD_DIAG_DISCOVER, status, 0, 0);
        return status;
    }

    if (avdtp_parse_discover_response(payload, payloadLength, &discover) != 0) {
        EadDiagRecord(EAD_DIAG_DISCOVER, STATUS_INVALID_BUFFER_SIZE,
                         discover.count, 0);
        return STATUS_INVALID_BUFFER_SIZE;
    }

    /* --- GET_CAPABILITIES on every idle audio sink SEP --------------------
     * A sink usually exposes one SEP per codec (an SBC SEP and an LDAC SEP),
     * so looking only at the first idle SEID would never see LDAC.  Every idle
     * audio SNK is queried; the best LDAC candidate wins, and the best SBC
     * candidate is kept as the fallback.  Only configurations our fixed
     * 44.1 kHz stereo endpoint can carry are considered. */
    /* Preferred codec from the control interface (default AUTO: LDAC first,
     * SBC fallback).  The -diag M2ForceSbc knob still forces SBC. */
    prefCodec = (m_Adapter != NULL) ? m_Adapter->GetPreferredCodec()
                                    : (ULONG)EAD_CODEC_PREF_AUTO;
    if (EadDiagForceSbcRequested()) {
        prefCodec = EAD_CODEC_PREF_SBC;
    }
    allowLdac = (prefCodec == EAD_CODEC_PREF_AUTO ||
                 prefCodec == EAD_CODEC_PREF_LDAC) ? TRUE : FALSE;
    allowLhdc = (prefCodec == EAD_CODEC_PREF_AUTO ||
                 prefCodec == EAD_CODEC_PREF_LHDC) ? TRUE : FALSE;
    allowSbc  = (prefCodec == EAD_CODEC_PREF_AUTO ||
                 prefCodec == EAD_CODEC_PREF_SBC) ? TRUE : FALSE;

    /* Match the stream format the pump will encode (set by CAudioPump::Start
     * from the KS stream).  Defaults keep the historical 44.1 kHz/16-bit
     * behaviour if nothing has been set yet. */
    {
        KIRQL oldIrql;

        KeAcquireSpinLock(&m_StateLock, &oldIrql);
        wantRate = m_FormatRate;
        wantChannels = m_FormatChannels;
        wantBits = m_FormatBits;
        wantSerial = m_FormatSerial;
        KeReleaseSpinLock(&m_StateLock, oldIrql);
    }
    if (wantRate == 0) {
        wantRate = 44100;
    }
    if (wantChannels == 0) {
        wantChannels = 2;
    }
    if (wantBits == 0) {
        wantBits = 16;
    }

    for (i = 0; i < discover.count; i++) {
        const avdtp_sep_info_t *sep = &discover.seps[i];
        const avdtp_sbc_caps_t *sbc;
        const avdtp_ldac_caps_t *ldac;
        uint8_t candSeid;

        if (sep->media_type != AVDTP_MEDIA_TYPE_AUDIO ||
            sep->sep_type != AVDTP_SEP_SNK ||
            sep->in_use != 0 || sep->seid == 0) {
            continue;
        }
        candSeid = sep->seid;

#ifdef EAD_BRINGUP_DIAG
        ULONG diagCapOff = 0;
        ULONG diagCapAllOff = 0;
        if (diagCapLen + 6 <= sizeof(diagCapDump)) {
            diagCapOff = diagCapLen;
            diagCapDump[diagCapLen++] = sep->seid;
            diagCapDump[diagCapLen++] = (uint8_t)sep->media_type;
            diagCapDump[diagCapLen++] = (uint8_t)sep->sep_type;
            diagCapDump[diagCapLen++] = sep->in_use;
            diagCapDump[diagCapLen++] = 0;
            diagCapDump[diagCapLen++] = 0;
            diagCapDump[0]++;
        }
        if (diagCapAllLen + 6 <= sizeof(diagCapAllDump)) {
            diagCapAllOff = diagCapAllLen;
            diagCapAllDump[diagCapAllLen++] = sep->seid;
            diagCapAllDump[diagCapAllLen++] = (uint8_t)sep->media_type;
            diagCapAllDump[diagCapAllLen++] = (uint8_t)sep->sep_type;
            diagCapAllDump[diagCapAllLen++] = sep->in_use;
            diagCapAllDump[diagCapAllLen++] = 0;
            diagCapAllDump[diagCapAllLen++] = 0;
            diagCapAllDump[0]++;
        }
#endif

        /* GET_ALL_CAPABILITIES returns every service capability (including
         * Delay Reporting); fall back to GET_CAPABILITIES for sinks that
         * reject it.  AVDTP 1.3 §8.8. */
        m_Tl = (uint8_t)((m_Tl + 1) & 0x0F);
        built = avdtp_build_seid_command(command, sizeof(command), m_Tl,
                                         AVDTP_SIG_GET_ALL_CAPABILITIES,
                                         candSeid);
        if (built <= 0) {
            continue;
        }
        status = RequestResponse(AVDTP_SIG_GET_ALL_CAPABILITIES, m_Tl, command,
                                 (size_t)built, payload, sizeof(payload),
                                 &payloadLength);
#ifdef EAD_BRINGUP_DIAG
        if (NT_SUCCESS(status) && diagCapAllOff != 0 && payloadLength != 0 &&
            diagCapAllLen + payloadLength <= sizeof(diagCapAllDump)) {
            ULONG copyLen = (ULONG)payloadLength;
            RtlCopyMemory(diagCapAllDump + diagCapAllLen, payload, copyLen);
            diagCapAllDump[diagCapAllOff + 4] = (uint8_t)(copyLen & 0xFFu);
            diagCapAllDump[diagCapAllOff + 5] =
                (uint8_t)((copyLen >> 8) & 0xFFu);
            diagCapAllLen += copyLen;
        }
#endif
        if (!NT_SUCCESS(status)) {
            m_Tl = (uint8_t)((m_Tl + 1) & 0x0F);
            built = avdtp_build_seid_command(command, sizeof(command), m_Tl,
                                             AVDTP_SIG_GET_CAPABILITIES,
                                             candSeid);
            if (built <= 0) {
                continue;
            }
            status = RequestResponse(AVDTP_SIG_GET_CAPABILITIES, m_Tl, command,
                                     (size_t)built, payload, sizeof(payload),
                                     &payloadLength);
#ifdef EAD_BRINGUP_DIAG
            if (NT_SUCCESS(status) && diagCapOff != 0 &&
                payloadLength != 0 &&
                diagCapLen + payloadLength <= sizeof(diagCapDump)) {
                ULONG copyLen = (ULONG)payloadLength;
                RtlCopyMemory(diagCapDump + diagCapLen, payload, copyLen);
                diagCapDump[diagCapOff + 4] = (uint8_t)(copyLen & 0xFFu);
                diagCapDump[diagCapOff + 5] =
                    (uint8_t)((copyLen >> 8) & 0xFFu);
                diagCapLen += copyLen;
            }
#endif
        }
        if (!NT_SUCCESS(status)) {
            lastCapsStatus = status;
            continue;
        }

        if (avdtp_parse_capabilities(payload, payloadLength, &capabilities) != 0) {
            lastCapsStatus = STATUS_INVALID_BUFFER_SIZE;
            continue;
        }
        lastCapsStatus = STATUS_SUCCESS;

        if (allowLdac && wantChannels == 2 &&
            (wantBits == 16 || wantBits == 24 || wantBits == 32)) {
            ldac = avdtp_find_ldac(&capabilities);
            if (ldac != NULL) {
                uint8_t sfMask = EadSelectLdacSf(wantRate,
                                                 ldac->sampling_freq);

                if (sfMask != 0) {
                    uint8_t cm = 0;
                    unsigned score = 0;

                    if ((ldac->channel_mode & AVDTP_LDAC_CM_STEREO) != 0) {
                        cm = AVDTP_LDAC_CM_STEREO;
                        score = 2;
                    } else if ((ldac->channel_mode &
                                AVDTP_LDAC_CM_DUAL_CHANNEL) != 0) {
                        cm = AVDTP_LDAC_CM_DUAL_CHANNEL;
                        score = 1;
                    }
                    if (score > ldacScore) {
                        ldacChosen.sampling_freq = sfMask;
                        ldacChosen.channel_mode = cm;
                        ldacSeid = candSeid;
                        ldacScore = score;
                        haveLdac = TRUE;
                        m_LdacAdvertised = *ldac;
                        m_HaveLdacAdvertised = TRUE;
                    }
                }
            }
        }

        if (allowLhdc && wantChannels == 2 &&
            (wantBits == 16 || wantBits == 24 || wantBits == 32)) {
            const avdtp_lhdc_caps_t *lhdc = avdtp_find_lhdc(&capabilities);

            if (lhdc != NULL) {
                avdtp_lhdc_caps_t cand;
                avdtp_lhdc_caps_t candAdv;
                BOOLEAN haveCand;
                BOOLEAN haveCandAdv;

                diagLhdcSf |= (ULONG)lhdc->sampling_freq;
                if (!diagLhdcSeen) {
                    diagLhdcSeen = TRUE;
                    diagLhdcBd = (ULONG)lhdc->bitrate_and_depth;
                    diagLhdcFf = ((ULONG)lhdc->frame_len_and_version << 8) |
                                 (ULONG)lhdc->features;
                }

                haveCand = EadBuildLhdcCandidate(lhdc, wantRate, wantBits,
                                                 TRUE, &cand);
                haveCandAdv = EadBuildLhdcCandidate(lhdc, wantRate, wantBits,
                                                    FALSE, &candAdv);
                if (haveCand || haveCandAdv) {
                    const avdtp_lhdc_caps_t *scoreCand =
                        haveCand ? &cand : &candAdv;
                    unsigned score = 1;

                    if ((scoreCand->bitrate_and_depth &
                         AVDTP_LHDC_DEPTH_MASK) == AVDTP_LHDC_DEPTH_24) {
                        score += 2;
                    }
                    if (haveCandAdv &&
                        EadLhdcMaxBitrateKbps(candAdv.bitrate_and_depth) >= 900u) {
                        score += 1;
                    }
                    if (!haveLhdc || score > lhdcScore) {
                        lhdcChosen = haveCand ? cand : candAdv;
                        lhdcChosenAdv = candAdv;
                        haveLhdcAdv = haveCandAdv;
                        lhdcSeid = candSeid;
                        lhdcScore = score;
                        haveLhdc = TRUE;
                        m_LhdcAdvertised = *lhdc;
                        m_HaveLhdcAdvertised = TRUE;
                    }
                }
            }
        }

        if (allowSbc && wantChannels == 2 &&
            (wantBits == 16 || wantBits == 24 || wantBits == 32)) {
            sbc = avdtp_find_sbc(&capabilities);
            if (sbc != NULL) {
                avdtp_sbc_caps_t probe[EAD_MAX_SBC_CANDIDATES];

                if (EadBuildSbcCandidates(sbc, wantRate, wantChannels,
                                          probe, EAD_MAX_SBC_CANDIDATES) > 0) {
                    /* Prefer the SBC SEP with the larger advertised bitpool
                     * range when a sink exposes more than one. */
                    if (!haveSbc ||
                        sbc->max_bitpool > sbcAdvertised.max_bitpool) {
                        sbcAdvertised = *sbc;
                        m_SbcAdvertised = *sbc;
                        m_HaveSbcAdvertised = TRUE;
                        sbcSeid = candSeid;
                        haveSbc = TRUE;
                    }
                }
            }
        }
    }

    EadDiagLhdc(diagLhdcSeen ? diagLhdcSf : 0xFFFFFFFFu, diagLhdcBd,
                    diagLhdcFf,
                    ((wantRate / 1000u) & 0xFFFFu) |
                    ((wantBits & 0xFFu) << 16) |
                    (haveLhdc ? (1u << 24) : 0u));
#ifdef EAD_BRINGUP_DIAG
    EadDiagCaps(diagCapDump, diagCapLen);
    EadDiagCapsAll(diagCapAllDump, diagCapAllLen);
#endif

    if (!haveLdac && !haveLhdc && !haveSbc) {
        EadDiagRecord(EAD_DIAG_GET_CAPABILITIES,
                         NT_SUCCESS(lastCapsStatus) ? STATUS_NOT_SUPPORTED
                                                    : lastCapsStatus,
                         discover.count,
                         (lastCapsStatus == STATUS_SUCCESS) ? 0xFFFFu : (ULONG)lastCapsStatus);
        return NT_SUCCESS(lastCapsStatus) ? STATUS_NOT_SUPPORTED : lastCapsStatus;
    }

    EadDiagRecord(EAD_DIAG_DISCOVER, STATUS_SUCCESS, discover.count,
                     haveLdac ? ldacSeid
                              : (haveLhdc ? lhdcSeid : sbcSeid));

    /* --- SET_CONFIGURATION: LDAC and LHDC are the same primary tier -------
     * Pick whichever configured target bitrate is higher (LDAC HQ 909/990 vs
     * LHDC 400/500/900/1000), and if the sink rejects the first primary try
     * the other primary before falling back to SBC. */
    status = STATUS_NOT_SUPPORTED;
    {
        ULONG order[2];
        ULONG orderCount = 0;
        ULONG oi;
        ULONG prefEq;
        ULONG ldacKbps;
        ULONG lhdcMode;
        ULONG lhdcKbps;

        prefEq = (m_Adapter != NULL) ? m_Adapter->GetLdacEqmid()
                                     : (ULONG)EAD_LDAC_EQ_HQ;
        if (prefEq > EAD_LDAC_EQ_ABR || prefEq == EAD_LDAC_EQ_ABR) {
            prefEq = EAD_LDAC_EQ_HQ;
        }
        if (ldacChosen.sampling_freq == AVDTP_LDAC_SF_44100) {
            ldacKbps = (prefEq == EAD_LDAC_EQ_HQ) ? 909u
                     : (prefEq == EAD_LDAC_EQ_SQ) ? 606u : 303u;
        } else {
            ldacKbps = (prefEq == EAD_LDAC_EQ_HQ) ? 990u
                     : (prefEq == EAD_LDAC_EQ_SQ) ? 660u : 330u;
        }
        lhdcMode = (m_Adapter != NULL) ? m_Adapter->GetLhdcQuality()
                                       : (ULONG)EAD_LHDC_QUALITY_AUTO;
        if (lhdcMode == EAD_LHDC_QUALITY_1000) {
            lhdcKbps = 1000u;
        } else if (lhdcMode == EAD_LHDC_QUALITY_900) {
            lhdcKbps = 900u;
        } else if (lhdcMode == EAD_LHDC_QUALITY_500) {
            lhdcKbps = 500u;
        } else {
            lhdcKbps = 400u;
        }

        if (haveLdac && haveLhdc) {
            if (lhdcKbps >= ldacKbps) {
                order[0] = (ULONG)EAD_CODEC_LHDC;
                order[1] = (ULONG)EAD_CODEC_LDAC;
            } else {
                order[0] = (ULONG)EAD_CODEC_LDAC;
                order[1] = (ULONG)EAD_CODEC_LHDC;
            }
            orderCount = 2;
        } else if (haveLdac) {
            order[0] = (ULONG)EAD_CODEC_LDAC;
            orderCount = 1;
        } else if (haveLhdc) {
            order[0] = (ULONG)EAD_CODEC_LHDC;
            orderCount = 1;
        }

        for (oi = 0; oi < orderCount && !m_Configured; oi++) {
            if (order[oi] == (ULONG)EAD_CODEC_LDAC) {
                m_Tl = (uint8_t)((m_Tl + 1) & 0x0F);
                built = avdtp_build_set_configuration_ldac(
                            command + AVDTP_HDR_LEN,
                            sizeof(command) - AVDTP_HDR_LEN,
                            ldacSeid, m_LocalSeid, &ldacChosen);
                if (built > 0 &&
                    avdtp_build_header(command, sizeof(command), m_Tl,
                                       AVDTP_PKT_SINGLE, AVDTP_MSG_COMMAND,
                                       AVDTP_SIG_SET_CONFIGURATION) == 0) {
                    built += AVDTP_HDR_LEN;
                    status = RequestResponse(AVDTP_SIG_SET_CONFIGURATION, m_Tl,
                                             command, (size_t)built, payload,
                                             sizeof(payload), &payloadLength);
                } else {
                    status = STATUS_INTERNAL_ERROR;
                }
                EadDiagRecord(EAD_DIAG_SET_CONFIGURATION, status,
                                 ((ULONG)ldacChosen.sampling_freq << 8) |
                                 ldacChosen.channel_mode,
                                 ((ULONG)AVDTP_LDAC_COMPANY_ID << 16) |
                                 (ULONG)AVDTP_LDAC_CODEC_ID);
                if (NT_SUCCESS(status)) {
                    KIRQL oldIrql;

                    KeAcquireSpinLock(&m_StateLock, &oldIrql);
                    m_Codec = EAD_CODEC_LDAC;
                    m_LdacConfig = ldacChosen;
                    m_RemoteSeid = ldacSeid;
                    m_ConfigSerial++;
                    m_Configured = TRUE;
                    m_ConfigFormatSerial = wantSerial;
                    KeReleaseSpinLock(&m_StateLock, oldIrql);
                    EadDiagRecord(EAD_DIAG_GET_CAPABILITIES, STATUS_SUCCESS,
                                     ((ULONG)ldacSeid << 16) |
                                     ((ULONG)ldacChosen.sampling_freq << 8) |
                                     ldacChosen.channel_mode,
                                     ((ULONG)AVDTP_LDAC_COMPANY_ID << 16) |
                                     (ULONG)AVDTP_LDAC_CODEC_ID);
                    EadDiagCodec((ULONG)EAD_CODEC_LDAC,
                                    avdtp_ldac_sf_hz(ldacChosen.sampling_freq),
                                    ((ULONG)ldacChosen.sampling_freq << 8) |
                                    ldacChosen.channel_mode);
                }
            } else if (order[oi] == (ULONG)EAD_CODEC_LHDC) {
                avdtp_lhdc_caps_t tries[2];
                ULONG tryCount = 1;
                ULONG ti;

                tries[0] = lhdcChosen;
                if (haveLhdcAdv &&
                    (lhdcChosenAdv.sampling_freq != lhdcChosen.sampling_freq ||
                     lhdcChosenAdv.bitrate_and_depth != lhdcChosen.bitrate_and_depth ||
                     lhdcChosenAdv.features != lhdcChosen.features)) {
                    tries[1] = lhdcChosenAdv;
                    tryCount = 2;
                }
                status = STATUS_NOT_SUPPORTED;
                for (ti = 0; ti < tryCount && !m_Configured; ti++) {
                    m_Tl = (uint8_t)((m_Tl + 1) & 0x0F);
                    built = avdtp_build_set_configuration_lhdc(
                                command + AVDTP_HDR_LEN,
                                sizeof(command) - AVDTP_HDR_LEN,
                                lhdcSeid, m_LocalSeid, &tries[ti]);
                    if (built > 0 &&
                        avdtp_build_header(command, sizeof(command), m_Tl,
                                           AVDTP_PKT_SINGLE, AVDTP_MSG_COMMAND,
                                           AVDTP_SIG_SET_CONFIGURATION) == 0) {
                        built += AVDTP_HDR_LEN;
                        status = RequestResponse(AVDTP_SIG_SET_CONFIGURATION, m_Tl,
                                                 command, (size_t)built, payload,
                                                 sizeof(payload), &payloadLength);
                    } else {
                        status = STATUS_INTERNAL_ERROR;
                    }
                    EadDiagRecord(EAD_DIAG_SET_CONFIGURATION, status,
                                     ((ULONG)tries[ti].sampling_freq << 8) |
                                     tries[ti].bitrate_and_depth,
                                     ((ULONG)AVDTP_LHDC_COMPANY_ID << 16) |
                                     (ULONG)AVDTP_LHDC_CODEC_ID);
                    if (NT_SUCCESS(status)) {
                        KIRQL oldIrql;

                        KeAcquireSpinLock(&m_StateLock, &oldIrql);
                        m_Codec = EAD_CODEC_LHDC;
                        m_LhdcConfig = tries[ti];
                        m_RemoteSeid = lhdcSeid;
                        m_ConfigSerial++;
                        m_Configured = TRUE;
                        m_ConfigFormatSerial = wantSerial;
                        KeReleaseSpinLock(&m_StateLock, oldIrql);
                        EadDiagRecord(EAD_DIAG_GET_CAPABILITIES, STATUS_SUCCESS,
                                         ((ULONG)lhdcSeid << 16) |
                                         ((ULONG)tries[ti].sampling_freq << 8) |
                                         tries[ti].bitrate_and_depth,
                                         ((ULONG)AVDTP_LHDC_COMPANY_ID << 16) |
                                         (ULONG)AVDTP_LHDC_CODEC_ID);
                        EadDiagCodec((ULONG)EAD_CODEC_LHDC,
                                        avdtp_lhdc_sf_hz(tries[ti].sampling_freq),
                                        ((ULONG)tries[ti].bitrate_and_depth << 8) |
                                        tries[ti].sampling_freq);
                    } else if (status != STATUS_NOT_SUPPORTED) {
                        break;
                    }
                }
            }
            if (!m_Configured && status != STATUS_NOT_SUPPORTED) {
                break;
            }
        }
        if (!m_Configured && status != STATUS_NOT_SUPPORTED) {
            EAD_DPF("AVDTP: primary codec SET_CONFIGURATION failed 0x%08X\n",
                       status);
        }
    }

    if (!m_Configured && haveSbc) {
        avdtp_sbc_caps_t candidates[EAD_MAX_SBC_CANDIDATES];
        ULONG candidateCount;
        ULONG candidateIndex;

        candidateCount = EadBuildSbcCandidates(&sbcAdvertised, wantRate,
                                               wantChannels, candidates,
                                               EAD_MAX_SBC_CANDIDATES);
        status = STATUS_NOT_SUPPORTED;
        for (candidateIndex = 0; candidateIndex < candidateCount;
             candidateIndex++) {
            const avdtp_sbc_caps_t *candidate = &candidates[candidateIndex];

            m_Tl = (uint8_t)((m_Tl + 1) & 0x0F);
            built = avdtp_build_set_configuration_sbc(
                        command + AVDTP_HDR_LEN,
                        sizeof(command) - AVDTP_HDR_LEN,
                        sbcSeid, m_LocalSeid, candidate);
            if (built > 0 &&
                avdtp_build_header(command, sizeof(command), m_Tl,
                                   AVDTP_PKT_SINGLE, AVDTP_MSG_COMMAND,
                                   AVDTP_SIG_SET_CONFIGURATION) == 0) {
                built += AVDTP_HDR_LEN;
                status = RequestResponse(AVDTP_SIG_SET_CONFIGURATION, m_Tl,
                                         command, (size_t)built, payload,
                                         sizeof(payload), &payloadLength);
            } else {
                status = STATUS_INTERNAL_ERROR;
            }
            EadDiagRecord(EAD_DIAG_SET_CONFIGURATION, status,
                             candidate->min_bitpool, candidate->max_bitpool);
            if (NT_SUCCESS(status)) {
                KIRQL oldIrql;

                KeAcquireSpinLock(&m_StateLock, &oldIrql);
                m_Codec = EAD_CODEC_SBC;
                m_Config = *candidate;
                m_RemoteSeid = sbcSeid;
                m_ConfigSerial++;
                m_Configured = TRUE;
                m_ConfigFormatSerial = wantSerial;
                KeReleaseSpinLock(&m_StateLock, oldIrql);
                EadDiagRecord(EAD_DIAG_GET_CAPABILITIES, STATUS_SUCCESS,
                                 ((ULONG)sbcSeid << 16) |
                                 ((ULONG)candidate->sampling_freq << 8) |
                                 candidate->channel_mode,
                                 ((ULONG)candidate->block_length << 8) |
                                 ((ULONG)candidate->subbands << 4) |
                                 candidate->allocation);
                EadDiagCodec((ULONG)EAD_CODEC_SBC,
                                avdtp_sbc_sf_hz(candidate->sampling_freq),
                                ((ULONG)candidate->min_bitpool << 8) |
                                candidate->max_bitpool);
                break;
            }
            if (status != STATUS_NOT_SUPPORTED) {
                /* A transport/timeout failure is not a candidate problem;
                 * retrying more configurations would only hammer the link. */
                break;
            }
        }
    }

    if (!m_Configured) {
        EadDiagRecord(EAD_DIAG_GET_CAPABILITIES, status, discover.count, 0);
        return status;
    }

    /* --- OPEN -------------------------------------------------------------*/
    m_Tl = (uint8_t)((m_Tl + 1) & 0x0F);
    built = avdtp_build_seid_command(command, sizeof(command), m_Tl,
                                     AVDTP_SIG_OPEN, m_RemoteSeid);
    if (built <= 0) {
        return STATUS_INTERNAL_ERROR;
    }

    status = RequestResponse(AVDTP_SIG_OPEN, m_Tl, command, (size_t)built,
                             payload, sizeof(payload), &payloadLength);
    EadDiagRecord(EAD_DIAG_OPEN, status, m_RemoteSeid, (ULONG)m_Codec);
    if (!NT_SUCCESS(status)) {
        return status;
    }

    /* --- transport channel (AVDTP 1.3 4.14 / 7.2) -------------------------*/
    status = OpenMedia();
    EadDiagRecord(EAD_DIAG_MEDIA_CHANNEL, status,
                     (ULONG)(ULONG_PTR)m_Media, m_OpenVariant);
    if (!NT_SUCCESS(status)) {
        return status;
    }

    /* The two channel handles must differ: AVDTP distinguishes the transport
     * channel from the signalling channel only by L2CAP establishment order
     * (AVDTP 1.3 5.4), so if the port handed back the signalling handle the
     * media packets would be parsed as AVDTP messages instead of audio. */
    EadDiagChannels((ULONG)(ULONG_PTR)m_Signalling,
                       (ULONG)(ULONG_PTR)m_Media,
                       m_SigVariant, m_MediaVariant);

    /* --- START ------------------------------------------------------------*/
    m_Tl = (uint8_t)((m_Tl + 1) & 0x0F);
    built = avdtp_build_seid_command(command, sizeof(command), m_Tl,
                                     AVDTP_SIG_START, m_RemoteSeid);
    if (built <= 0) {
        return STATUS_INTERNAL_ERROR;
    }

    status = RequestResponse(AVDTP_SIG_START, m_Tl, command, (size_t)built,
                             payload, sizeof(payload), &payloadLength);
    EadDiagRecord(EAD_DIAG_START_STREAM, status, m_RemoteSeid,
                     (ULONG)m_Codec);
    return status;
}
