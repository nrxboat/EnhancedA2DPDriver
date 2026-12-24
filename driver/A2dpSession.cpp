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

/* Highest codec rate in Rates that can carry StreamRate with integer
 * decimation.  Used by the acceptor: when a sink-initiated stream was
 * configured against the 48 kHz default before the Windows audio stream
 * opened, a later 96 kHz/192 kHz stream must not silently stay at 48 kHz
 * (2:1/4:1 decimation) when a higher rate is possible. */
static ULONG EadBestRate(ULONG StreamRate, const ULONG *Rates, size_t RateCount)
{
    ULONG bestRate = 0;
    ULONG bestFactor = 0;
    size_t i;

    for (i = 0; i < RateCount; i++) {
        ULONG factor = EadDecimationFactor(StreamRate, Rates[i]);

        if (factor == 0) {
            continue;
        }
        if (bestRate == 0 || factor < bestFactor ||
            (factor == bestFactor && Rates[i] > bestRate)) {
            bestRate = Rates[i];
            bestFactor = factor;
        }
    }
    return bestRate;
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
    KeInitializeEvent(&m_ConnectEvent, NotificationEvent, FALSE);
    KeInitializeSpinLock(&m_ConnectLock);
    m_Stop = 0;
    m_AudioActive = 0;
    m_ServerHandle = NULL;
    m_ServerPeer = 0;
    m_PendingHead = 0;
    m_PendingTail = 0;
    m_PendingCount = 0;
    m_FormatRate = 0;
    m_FormatChannels = 0;
    m_FormatBits = 0;
    m_FormatSerial = 0;
    m_ConfigFormatSerial = 0;
    m_NegotiatedPref = EAD_CODEC_PREF_AUTO;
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
    m_SinkSbcRateMask = 0;
    m_SinkLdacRateMask = 0;
    m_SinkLhdcRateMask = 0;
    m_ConfigSerial = 0;
    m_Configured = FALSE;
    m_Streaming = FALSE;
    m_StartPending = FALSE;
    m_PendingStartTl = 0;
    m_StartRetryTick = 0;
    m_Attempt = 0;
    m_OpenVariant = 0;
    m_SigVariant = 0;
    m_MediaVariant = 0;
    m_RxCount = 0;
    m_LastRxSignal = 0;
    m_LastRxType = 0;
    m_LastLinkPoll = 0;
    m_LinkUp = FALSE;
    RtlZeroMemory(m_Rx, sizeof(m_Rx));
}

CA2dpSession::~CA2dpSession()
{
    Stop();
}

ULONG CA2dpSession::PreferredCodec() const
{
    return (m_Adapter != NULL) ? m_Adapter->GetPreferredCodec()
                               : (ULONG)EAD_CODEC_PREF_AUTO;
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
    State->SinkSbcRateMask = self->m_SinkSbcRateMask;
    State->SinkLdacRateMask = self->m_SinkLdacRateMask;
    State->SinkLhdcRateMask = self->m_SinkLhdcRateMask;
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
    KeClearEvent(&m_ConnectEvent);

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
        KeSetEvent(&m_ConnectEvent, IO_NO_INCREMENT, FALSE);
        (void)ZwWaitForSingleObject(threadHandle, FALSE, NULL);
        ZwClose(threadHandle);
        InterlockedExchange(&m_Stop, 0);
        KeClearEvent(&m_StopEvent);
        KeClearEvent(&m_ReceiveEvent);
        KeClearEvent(&m_DisconnectEvent);
        KeClearEvent(&m_ConnectEvent);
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
        m_Transport->CancelPendingOnce();
    }

    KeWaitForSingleObject(m_Thread, Executive, KernelMode, FALSE, NULL);
    ObDereferenceObject(m_Thread);
    m_Thread = NULL;

    /* Withdraw the PSM 0x19 listener only after the session thread has
     * stopped, so a late IndicationRemoteConnect cannot race the teardown. */
    CloseListener();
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

/* A2DP L2CAP server callback (PSM 0x19).  Sinks commonly open the AVDTP
 * signalling channel themselves after a power-cycle/reconnect; the callback
 * runs at the port's IRQL, so it only queues the connection handle and wakes
 * the session thread, which accepts it as an acceptor session. */
void CA2dpSession::ServerIndication(_In_opt_ PVOID Context,
                                    _In_ INDICATION_CODE Indication,
                                    _In_ PINDICATION_PARAMETERS Parameters)
{
    CA2dpSession *session = (CA2dpSession *)Context;
    KIRQL oldIrql;

    if (session == NULL || Parameters == NULL) {
        return;
    }
    if (Indication != IndicationRemoteConnect) {
        return;
    }

    KeAcquireSpinLock(&session->m_ConnectLock, &oldIrql);
    if (Parameters->ConnectionHandle != NULL &&
        session->m_PendingCount < EAD_MAX_PENDING_CONNECTS) {
        ULONG slot = session->m_PendingTail;

        session->m_PendingConnects[slot].Handle =
            Parameters->ConnectionHandle;
        session->m_PendingConnects[slot].Address = Parameters->BtAddress;
        session->m_PendingTail = (slot + 1) % EAD_MAX_PENDING_CONNECTS;
        session->m_PendingCount++;
        /* Signal under the lock so PopPendingConnect cannot clear the event
         * between the enqueue and the wake (a stale signal would spin the
         * wait loop). */
        KeSetEvent(&session->m_ConnectEvent, IO_NO_INCREMENT, FALSE);
    }
    KeReleaseSpinLock(&session->m_ConnectLock, oldIrql);
}

BOOLEAN CA2dpSession::HasPendingConnect() const
{
    KIRQL oldIrql;
    BOOLEAN pending;

    CA2dpSession *self = const_cast<CA2dpSession *>(this);
    KeAcquireSpinLock(&self->m_ConnectLock, &oldIrql);
    pending = (self->m_PendingCount > 0) ? TRUE : FALSE;
    KeReleaseSpinLock(&self->m_ConnectLock, oldIrql);
    return pending;
}

BOOLEAN CA2dpSession::PopPendingConnect(_Out_ L2CAP_CHANNEL_HANDLE *Handle,
                                        _Out_ BTH_ADDR *Address)
{
    KIRQL oldIrql;
    BOOLEAN ok = FALSE;

    if (Handle == NULL || Address == NULL) {
        return FALSE;
    }
    *Handle = NULL;
    *Address = 0;
    KeAcquireSpinLock(&m_ConnectLock, &oldIrql);
    if (m_PendingCount > 0) {
        *Handle = m_PendingConnects[m_PendingHead].Handle;
        *Address = m_PendingConnects[m_PendingHead].Address;
        m_PendingHead = (m_PendingHead + 1) % EAD_MAX_PENDING_CONNECTS;
        m_PendingCount--;
        if (m_PendingCount == 0) {
            KeClearEvent(&m_ConnectEvent);
        }
        ok = TRUE;
    }
    KeReleaseSpinLock(&m_ConnectLock, oldIrql);
    return ok;
}

NTSTATUS CA2dpSession::EnsureServer()
{
    NTSTATUS status;
    BTH_ADDR peer = 0;
    PVOID serverHandle = NULL;

    if (m_ServerHandle != NULL) {
        return STATUS_SUCCESS;
    }
    if (m_Transport == NULL) {
        return STATUS_INVALID_DEVICE_STATE;
    }
    if (!m_Transport->IsReady()) {
        status = m_Transport->Initialize(m_Fdo, m_Pdo);
        if (!NT_SUCCESS(status)) {
            return status;
        }
    }
    status = m_Transport->GetPeerAddress(&peer);
    if (!NT_SUCCESS(status)) {
        return status;
    }
    status = m_Transport->RegisterServer(AVDTP_PSM, peer, ServerIndication,
                                         this, m_Fdo, &serverHandle);
    if (NT_SUCCESS(status) && serverHandle == NULL) {
        status = STATUS_INVALID_HANDLE;
    }
    if (NT_SUCCESS(status)) {
        m_ServerHandle = serverHandle;
        m_ServerPeer = peer;
    }
    return status;
}

void CA2dpSession::CloseListener()
{
    if (m_ServerHandle != NULL && m_Transport != NULL) {
        (void)m_Transport->UnregisterServer(AVDTP_PSM, m_ServerPeer,
                                            m_ServerHandle);
        m_ServerHandle = NULL;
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

    /* Two session forms share this thread:
     *  - sink-initiated (acceptor): the headset opens the AVDTP signalling
     *    channel itself after reconnect; AcceptIncomingChannel + RunAcceptor.
     *  - source-initiated (initiator): the audio pump demands a stream and
     *    nobody opened signalling; RunOnce opens it and negotiates. */
    for (;;) {
        NTSTATUS srvStatus;
        BOOLEAN peerClosed = FALSE;
        BOOLEAN formatChanged = FALSE;
        KIRQL oldIrql;

        if (Stopping()) {
            break;
        }

        srvStatus = EnsureServer();
        if (!NT_SUCCESS(srvStatus)) {
            /* Registration is best effort: a stack that refuses the PSM
             * listener must not break source-initiated playback.  Retry on
             * the next loop while audio works through RunOnce. */
        }

        if (HasPendingConnect()) {
            L2CAP_CHANNEL_HANDLE conn = NULL;
            L2CAP_CHANNEL_HANDLE accepted = NULL;
            BTH_ADDR addr = 0;

            if (PopPendingConnect(&conn, &addr)) {
                KeClearEvent(&m_DisconnectEvent);
                srvStatus = AcceptIncomingChannel(addr, conn, FALSE, &accepted);
                if (NT_SUCCESS(srvStatus) && accepted != NULL) {
                    RunAcceptor(accepted);
                } else {
                    LARGE_INTEGER interval;

                    interval.QuadPart = -(LONGLONG)50 * 10000LL;
                    (void)KeWaitForSingleObject(&m_StopEvent, Executive,
                                                KernelMode, FALSE, &interval);
                }
            }
            continue;
        }

        if (!WaitForAudio()) {
            break;
        }
        if (Stopping()) {
            break;
        }
        if (HasPendingConnect()) {
            continue;   /* prefer the headset-initiated session */
        }

        {
            /* A power-off/out-of-range disconnect leaves this event signaled;
             * it belongs to the previous channel, not the new attempt.  Without
             * clearing it every later attempt opened the signalling channel
             * and then immediately failed DISCOVER with STATUS_CANCELLED
             * (0xC0000120), so the headset reconnected (AVRCP/link up) but
             * A2DP never negotiated again until the driver reloaded. */
            KeClearEvent(&m_DisconnectEvent);

            KeAcquireSpinLock(&m_StateLock, &oldIrql);
            m_Attempt++;
            m_Streaming = FALSE;
            m_Configured = FALSE;
            m_StartPending = FALSE;
            m_PendingStartTl = 0;
            m_StartRetryTick = 0;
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
            m_SinkSbcRateMask = 0;
            m_SinkLdacRateMask = 0;
            m_SinkLhdcRateMask = 0;
            KeReleaseSpinLock(&m_StateLock, oldIrql);
        }

        RunOnce(&peerClosed, &formatChanged);

        if (Stopping()) {
            break;
        }

        /* Back-off before retrying while audio is still requested.  It ends
         * early when the audio stream stops, so a quick pause/resume is not
         * delayed by a full back-off.  A deliberate close for a KS stream
         * format change renegotiates immediately instead of sitting silent
         * for two seconds. */
        if (!formatChanged && m_AudioActive > 0) {
            LARGE_INTEGER start;
            LARGE_INTEGER now;

            start = KeQueryPerformanceCounter(NULL);
            for (;;) {
                LARGE_INTEGER interval;
                ULONGLONG     elapsedMs;

                PollLink();
                if (Stopping() || m_AudioActive <= 0 || HasPendingConnect()) {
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

static BOOLEAN EadIsSingleBitValue(uint8_t Value)
{
    return (Value != 0 && (Value & (uint8_t)(Value - 1u)) == 0) ? TRUE : FALSE;
}

NTSTATUS CA2dpSession::AcceptIncomingChannel(_In_ BTH_ADDR Address,
                                             _In_ L2CAP_CHANNEL_HANDLE ConnectionHandle,
                                             _In_ BOOLEAN Media,
                                             _Out_ L2CAP_CHANNEL_HANDLE *Accepted)
{
    USHORT minMtu = Media ? EAD_L2CAP_MTU_MIN : 48u;
    USHORT maxMtu = EAD_L2CAP_MTU_PREF;
    NTSTATUS status;

    if (Accepted != NULL) {
        *Accepted = NULL;
    }
    if (m_Transport == NULL || Accepted == NULL ||
        ConnectionHandle == NULL) {
        return STATUS_INVALID_PARAMETER;
    }
    if (Media && Codec() == EAD_CODEC_LDAC) {
        maxMtu = EAD_L2CAP_MTU_LDAC;
    }
    status = m_Transport->AcceptChannel(Address, ConnectionHandle, minMtu,
                                        maxMtu, FALSE, NULL, NULL, NULL,
                                        Accepted);
    if (NT_SUCCESS(status) && *Accepted == NULL) {
        status = STATUS_INVALID_HANDLE;
    }
    return status;
}

NTSTATUS CA2dpSession::SendResponse(_In_ uint8_t Signal, _In_ uint8_t Tl,
                                    _In_ avdtp_msg_type_t Type,
                                    _In_reads_opt_(Length) const uint8_t *Payload,
                                    _In_ size_t Length)
{
    uint8_t frame[512];

    if (Length + AVDTP_HDR_LEN > sizeof(frame)) {
        return STATUS_INVALID_PARAMETER;
    }
    if (avdtp_build_header(frame, sizeof(frame), Tl, AVDTP_PKT_SINGLE, Type,
                           (avdtp_signal_id_t)Signal) != 0) {
        return STATUS_INTERNAL_ERROR;
    }
    if (Length > 0) {
        if (Payload == NULL) {
            return STATUS_INVALID_PARAMETER;
        }
        RtlCopyMemory(frame + AVDTP_HDR_LEN, Payload, Length);
    }
    return SendCommand(frame, Length + AVDTP_HDR_LEN);
}

NTSTATUS CA2dpSession::SendReject(_In_ uint8_t Signal, _In_ uint8_t Tl,
                                  _In_reads_opt_(Length) const uint8_t *Payload,
                                  _In_ size_t Length)
{
    return SendResponse(Signal, Tl, AVDTP_MSG_RESPONSE_REJECT, Payload, Length);
}

NTSTATUS CA2dpSession::SendStart()
{
    uint8_t cmd[8];
    uint8_t tl;
    int built;
    NTSTATUS status;

    if (m_RemoteSeid == 0) {
        return STATUS_INVALID_DEVICE_STATE;
    }
    tl = (uint8_t)((m_Tl + 1) & 0x0F);
    built = avdtp_build_seid_command(cmd, sizeof(cmd), tl, AVDTP_SIG_START,
                                     m_RemoteSeid);
    if (built <= 0) {
        return STATUS_INTERNAL_ERROR;
    }
    m_Tl = tl;
    status = SendCommand(cmd, (size_t)built);
    if (NT_SUCCESS(status)) {
        m_StartPending = TRUE;
        m_PendingStartTl = tl;
    }
    m_StartRetryTick = KeQueryInterruptTime();
    return status;
}

void CA2dpSession::ResetStreamState()
{
    KIRQL oldIrql;

    KeAcquireSpinLock(&m_StateLock, &oldIrql);
    m_Configured = FALSE;
    m_Streaming = FALSE;
    m_StartPending = FALSE;
    m_RemoteSeid = 0;
    m_Codec = EAD_CODEC_NONE;
    RtlZeroMemory(&m_Config, sizeof(m_Config));
    RtlZeroMemory(&m_LdacConfig, sizeof(m_LdacConfig));
    RtlZeroMemory(&m_LhdcConfig, sizeof(m_LhdcConfig));
    KeReleaseSpinLock(&m_StateLock, oldIrql);
    m_StartRetryTick = 0;
}

ULONG CA2dpSession::BuildLocalSeps(_Out_writes_(Capacity) EAD_LOCAL_SEP *Seps,
                                   _In_ ULONG Capacity) const
{
    static const EAD_LOCAL_SEP autoOrder[] = {
        { EAD_SEID_LDAC, EAD_CODEC_LDAC },
        { EAD_SEID_LHDC, EAD_CODEC_LHDC },
        { EAD_SEID_SBC,  EAD_CODEC_SBC  }
    };
    static const EAD_LOCAL_SEP ldacOrder[] = {
        { EAD_SEID_LDAC, EAD_CODEC_LDAC }
    };
    static const EAD_LOCAL_SEP lhdcOrder[] = {
        { EAD_SEID_LHDC, EAD_CODEC_LHDC }
    };
    static const EAD_LOCAL_SEP sbcOrder[] = {
        { EAD_SEID_SBC, EAD_CODEC_SBC }
    };
    const EAD_LOCAL_SEP *order;
    ULONG orderCount;
    ULONG pref;
    ULONG n = 0;
    ULONG i;

    if (Seps == NULL || Capacity == 0) {
        return 0;
    }
    pref = PreferredCodec();
    switch (pref) {
    case EAD_CODEC_PREF_LDAC:
        order = ldacOrder;
        orderCount = sizeof(ldacOrder) / sizeof(ldacOrder[0]);
        break;
    case EAD_CODEC_PREF_LHDC:
        order = lhdcOrder;
        orderCount = sizeof(lhdcOrder) / sizeof(lhdcOrder[0]);
        break;
    case EAD_CODEC_PREF_SBC:
        order = sbcOrder;
        orderCount = sizeof(sbcOrder) / sizeof(sbcOrder[0]);
        break;
    default:
        order = autoOrder;
        orderCount = sizeof(autoOrder) / sizeof(autoOrder[0]);
        break;
    }
    for (i = 0; i < orderCount && n < Capacity; i++) {
        Seps[n++] = order[i];
    }
    return n;
}

int CA2dpSession::BuildLocalCaps(_In_ EAD_CODEC Codec, _In_ BOOLEAN WithDelay,
                                 _Out_writes_(Capacity) uint8_t *Out,
                                 _In_ size_t Capacity) const
{
    ULONG targetRate = 48000;
    KIRQL oldIrql;
    CA2dpSession *self = const_cast<CA2dpSession *>(this);

    if (Out == NULL || Codec == EAD_CODEC_NONE) {
        return -AVDTP_ERR_BAD_PAYLOAD_FORMAT;
    }
    KeAcquireSpinLock(&self->m_StateLock, &oldIrql);
    if (self->m_FormatRate != 0) {
        targetRate = self->m_FormatRate;
    }
    KeReleaseSpinLock(&self->m_StateLock, oldIrql);

    if (Codec == EAD_CODEC_SBC) {
        avdtp_sbc_caps_t sbc;
        uint8_t sf;

        RtlZeroMemory(&sbc, sizeof(sbc));
        sf = EadSelectSbcSf(targetRate,
                            AVDTP_SBC_SF_44100 | AVDTP_SBC_SF_48000);
        if (sf == 0) {
            sf = AVDTP_SBC_SF_48000;
        }
        sbc.sampling_freq = sf;
        sbc.channel_mode = (uint8_t)(AVDTP_SBC_CM_STEREO |
                                     AVDTP_SBC_CM_JOINT_STEREO);
        sbc.block_length = (uint8_t)(AVDTP_SBC_BL_4 | AVDTP_SBC_BL_8 |
                                     AVDTP_SBC_BL_12 | AVDTP_SBC_BL_16);
        sbc.subbands = (uint8_t)(AVDTP_SBC_SUBBANDS_4 |
                                 AVDTP_SBC_SUBBANDS_8);
        sbc.allocation = (uint8_t)(AVDTP_SBC_ALLOC_SNR |
                                   AVDTP_SBC_ALLOC_LOUDNESS);
        sbc.min_bitpool = 2;
        sbc.max_bitpool = 53;
        return avdtp_build_capabilities_sbc(Out, Capacity, &sbc,
                                            WithDelay ? 1 : 0);
    }

    if (Codec == EAD_CODEC_LDAC) {
        avdtp_ldac_caps_t ldac;
        uint8_t sf;

        RtlZeroMemory(&ldac, sizeof(ldac));
        sf = EadSelectLdacSf(targetRate,
                             AVDTP_LDAC_SF_44100 | AVDTP_LDAC_SF_48000 |
                             AVDTP_LDAC_SF_96000);
        if (sf == 0) {
            sf = AVDTP_LDAC_SF_48000;
        }
        ldac.sampling_freq = sf;
        ldac.channel_mode = AVDTP_LDAC_CM_STEREO;
        return avdtp_build_capabilities_ldac(Out, Capacity, &ldac,
                                             WithDelay ? 1 : 0);
    }

    if (Codec == EAD_CODEC_LHDC) {
        avdtp_lhdc_caps_t lhdc;
        uint8_t sf;

        RtlZeroMemory(&lhdc, sizeof(lhdc));
        sf = EadSelectLhdcSf(targetRate,
                             AVDTP_LHDC_SF_44100 | AVDTP_LHDC_SF_48000 |
                             AVDTP_LHDC_SF_96000 | AVDTP_LHDC_SF_192000);
        if (sf == 0) {
            sf = AVDTP_LHDC_SF_48000;
        }
        lhdc.sampling_freq = sf;
        lhdc.bitrate_and_depth =
            (uint8_t)(AVDTP_LHDC_MIN_BITRATE_400K |
                      AVDTP_LHDC_MAX_BITRATE_1000K |
                      AVDTP_LHDC_DEPTH_24);
        lhdc.frame_len_and_version = AVDTP_LHDC_FRAME_CONFIG;
        lhdc.features = AVDTP_LHDC_FEATURE_LL;
        lhdc.reserved = 0;
        return avdtp_build_capabilities_lhdc(Out, Capacity, &lhdc,
                                             WithDelay ? 1 : 0);
    }

    return -AVDTP_ERR_INVALID_CAPABILITIES;
}

BOOLEAN CA2dpSession::AcceptorConfigCompatible() const
{
    KIRQL oldIrql;
    CA2dpSession *self = const_cast<CA2dpSession *>(this);
    EAD_CODEC codec;
    avdtp_sbc_caps_t sbcCfg;
    avdtp_ldac_caps_t ldacCfg;
    avdtp_lhdc_caps_t lhdcCfg;
    ULONG fmtRate;
    ULONG fmtChannels;
    ULONG fmtBits;
    ULONG codecRate = 0;

    KeAcquireSpinLock(&self->m_StateLock, &oldIrql);
    codec = self->m_Codec;
    sbcCfg = self->m_Config;
    ldacCfg = self->m_LdacConfig;
    lhdcCfg = self->m_LhdcConfig;
    fmtRate = self->m_FormatRate;
    fmtChannels = self->m_FormatChannels;
    fmtBits = self->m_FormatBits;
    KeReleaseSpinLock(&self->m_StateLock, oldIrql);

    if (fmtRate == 0) {
        /* The audio engine has not opened a stream yet; SET_CONFIGURATION
         * was validated against the default 48 kHz target at accept time. */
        return TRUE;
    }
    if (fmtChannels != 2 ||
        (fmtBits != 16 && fmtBits != 24 && fmtBits != 32)) {
        return FALSE;
    }

    if (codec == EAD_CODEC_SBC) {
        if (avdtp_sbc_channels(sbcCfg.channel_mode) != 2) {
            return FALSE;
        }
        codecRate = avdtp_sbc_sf_hz(sbcCfg.sampling_freq);
    } else if (codec == EAD_CODEC_LDAC) {
        if (avdtp_ldac_channels(ldacCfg.channel_mode) != 2) {
            return FALSE;
        }
        codecRate = avdtp_ldac_sf_hz(ldacCfg.sampling_freq);
    } else if (codec == EAD_CODEC_LHDC) {
        uint8_t depth = (uint8_t)(lhdcCfg.bitrate_and_depth &
                                  AVDTP_LHDC_DEPTH_MASK);

        if (depth != AVDTP_LHDC_DEPTH_16 && depth != AVDTP_LHDC_DEPTH_24) {
            return FALSE;
        }
        codecRate = avdtp_lhdc_sf_hz(lhdcCfg.sampling_freq);
    } else {
        return FALSE;
    }
    {
        static const ULONG sbcRates[] = { 44100u, 48000u };
        static const ULONG ldacRates[] = { 44100u, 48000u, 88200u, 96000u };
        static const ULONG lhdcRates[] = { 44100u, 48000u, 96000u, 192000u };
        ULONG bestRate;

        if (codec == EAD_CODEC_SBC) {
            bestRate = EadBestRate(fmtRate, sbcRates, 2);
        } else if (codec == EAD_CODEC_LDAC) {
            bestRate = EadBestRate(fmtRate, ldacRates, 4);
        } else {
            bestRate = EadBestRate(fmtRate, lhdcRates, 4);
        }
        /* Require the best local rate, not merely any rate that divides the
         * stream rate: 96 kHz LDAC must upgrade from a 48 kHz default
         * accept, while 192 kHz LDAC stays at 96 kHz (2:1) and 192 kHz SBC
         * stays at 48 kHz (4:1). */
        return (codecRate != 0 && codecRate == bestRate) ? TRUE : FALSE;
    }
}

BOOLEAN CA2dpSession::HandleSetConfiguration(
    _In_reads_bytes_(Length) const uint8_t *Payload,
    _In_ size_t Length, _In_ uint8_t Tl)
{
    uint8_t acpSeid;
    uint8_t peerSeid;
    EAD_LOCAL_SEP seps[3];
    ULONG sepCount;
    EAD_LOCAL_SEP *sep = NULL;
    avdtp_capabilities_t caps;
    BOOLEAN haveMt = FALSE;
    BOOLEAN badMt = FALSE;
    ULONG i;
    KIRQL oldIrql;
    EAD_CODEC codec;
    avdtp_sbc_caps_t sbcCfg;
    avdtp_ldac_caps_t ldacCfg;
    avdtp_lhdc_caps_t lhdcCfg;
    ULONG targetRate;
    ULONG codecRate = 0;

    RtlZeroMemory(&caps, sizeof(caps));
    RtlZeroMemory(&sbcCfg, sizeof(sbcCfg));
    RtlZeroMemory(&ldacCfg, sizeof(ldacCfg));
    RtlZeroMemory(&lhdcCfg, sizeof(lhdcCfg));

    if (Payload == NULL || Length < 2) {
        uint8_t rej[2] = { 0, (uint8_t)AVDTP_ERR_BAD_LENGTH };
        (void)SendReject(AVDTP_SIG_SET_CONFIGURATION, Tl, rej, 2);
        return FALSE;
    }
    acpSeid = (uint8_t)((Payload[0] >> 2) & 0x3Fu);
    peerSeid = (uint8_t)((Payload[1] >> 2) & 0x3Fu);
    m_NegotiatedPref = PreferredCodec();
    sepCount = BuildLocalSeps(seps, 3);
    for (i = 0; i < sepCount; i++) {
        if (seps[i].Seid == acpSeid) {
            sep = &seps[i];
            break;
        }
    }
    if (sep == NULL || peerSeid == 0) {
        uint8_t rej[2] = { 0, (uint8_t)AVDTP_ERR_BAD_ACP_SEID };
        (void)SendReject(AVDTP_SIG_SET_CONFIGURATION, Tl, rej, 2);
        return FALSE;
    }

    KeAcquireSpinLock(&m_StateLock, &oldIrql);
    if (m_Configured) {
        KeReleaseSpinLock(&m_StateLock, oldIrql);
        {
            uint8_t rej[2] = { 0, (uint8_t)AVDTP_ERR_SEP_IN_USE };
            (void)SendReject(AVDTP_SIG_SET_CONFIGURATION, Tl, rej, 2);
        }
        return FALSE;
    }
    targetRate = (m_FormatRate != 0) ? m_FormatRate : 48000u;
    KeReleaseSpinLock(&m_StateLock, oldIrql);

    if (avdtp_parse_capabilities(Payload + 2, Length - 2, &caps) != 0) {
        uint8_t rej[2] = { 0, (uint8_t)AVDTP_ERR_BAD_PAYLOAD_FORMAT };
        (void)SendReject(AVDTP_SIG_SET_CONFIGURATION, Tl, rej, 2);
        return FALSE;
    }
    for (i = 0; i < caps.count; i++) {
        if (caps.caps[i].category == AVDTP_CAT_MEDIA_TRANSPORT) {
            haveMt = TRUE;
            if (caps.caps[i].raw_len != 0) {
                badMt = TRUE;
            }
        }
    }
    if (!haveMt || badMt) {
        uint8_t rej[2] = { (uint8_t)AVDTP_CAT_MEDIA_TRANSPORT,
                           (uint8_t)AVDTP_ERR_BAD_MEDIA_TRANSPORT };
        (void)SendReject(AVDTP_SIG_SET_CONFIGURATION, Tl, rej, 2);
        return FALSE;
    }

    codec = sep->Codec;
    if (codec == EAD_CODEC_SBC) {
        const avdtp_sbc_caps_t *sbc = avdtp_find_sbc(&caps);

        if (sbc == NULL) {
            goto invalid_codec_caps;
        }
        if (!EadIsSingleBitValue(sbc->sampling_freq) ||
            (sbc->sampling_freq != AVDTP_SBC_SF_44100 &&
             sbc->sampling_freq != AVDTP_SBC_SF_48000) ||
            !EadIsSingleBitValue(sbc->channel_mode) ||
            avdtp_sbc_channels(sbc->channel_mode) != 2 ||
            !EadIsSingleBitValue(sbc->block_length) ||
            (sbc->block_length & (AVDTP_SBC_BL_4 | AVDTP_SBC_BL_8 |
                                  AVDTP_SBC_BL_12 | AVDTP_SBC_BL_16)) == 0 ||
            !EadIsSingleBitValue(sbc->subbands) ||
            (sbc->subbands & (AVDTP_SBC_SUBBANDS_4 |
                              AVDTP_SBC_SUBBANDS_8)) == 0 ||
            !EadIsSingleBitValue(sbc->allocation) ||
            (sbc->allocation & (AVDTP_SBC_ALLOC_SNR |
                                AVDTP_SBC_ALLOC_LOUDNESS)) == 0 ||
            sbc->min_bitpool < 2 || sbc->max_bitpool > 53 ||
            sbc->min_bitpool > sbc->max_bitpool) {
            goto invalid_codec_caps;
        }
        codecRate = avdtp_sbc_sf_hz(sbc->sampling_freq);
        sbcCfg = *sbc;
    } else if (codec == EAD_CODEC_LDAC) {
        const avdtp_ldac_caps_t *ldac = avdtp_find_ldac(&caps);

        if (ldac == NULL) {
            goto invalid_codec_caps;
        }
        if (!EadIsSingleBitValue(ldac->sampling_freq) ||
            (ldac->sampling_freq != AVDTP_LDAC_SF_44100 &&
             ldac->sampling_freq != AVDTP_LDAC_SF_48000 &&
             ldac->sampling_freq != AVDTP_LDAC_SF_96000) ||
            !EadIsSingleBitValue(ldac->channel_mode) ||
            avdtp_ldac_channels(ldac->channel_mode) != 2) {
            goto invalid_codec_caps;
        }
        codecRate = avdtp_ldac_sf_hz(ldac->sampling_freq);
        ldacCfg = *ldac;
    } else if (codec == EAD_CODEC_LHDC) {
        const avdtp_lhdc_caps_t *lhdc = avdtp_find_lhdc(&caps);
        uint8_t depth;
        ULONG minKbps;
        ULONG maxKbps;

        if (lhdc == NULL) {
            goto invalid_codec_caps;
        }
        depth = (uint8_t)(lhdc->bitrate_and_depth & AVDTP_LHDC_DEPTH_MASK);
        minKbps = EadLhdcMinBitrateKbps(lhdc->bitrate_and_depth);
        maxKbps = EadLhdcMaxBitrateKbps(lhdc->bitrate_and_depth);
        if (!EadIsSingleBitValue(lhdc->sampling_freq) ||
            lhdc->sampling_freq == 0 ||
            (lhdc->frame_len_and_version & AVDTP_LHDC_FRAME_CONFIG) !=
                AVDTP_LHDC_FRAME_CONFIG ||
            (depth & (AVDTP_LHDC_DEPTH_24 | AVDTP_LHDC_DEPTH_16)) == 0 ||
            (depth & (uint8_t)~(AVDTP_LHDC_DEPTH_24 | AVDTP_LHDC_DEPTH_16)) != 0 ||
            minKbps == 0 || maxKbps == 0 || minKbps > maxKbps) {
            goto invalid_codec_caps;
        }
        lhdcCfg = *lhdc;
        lhdcCfg.bitrate_and_depth =
            (uint8_t)((lhdc->bitrate_and_depth &
                       (uint8_t)~AVDTP_LHDC_DEPTH_MASK) |
                      (((depth & AVDTP_LHDC_DEPTH_24) != 0)
                           ? AVDTP_LHDC_DEPTH_24
                           : AVDTP_LHDC_DEPTH_16));
        lhdcCfg.frame_len_and_version = AVDTP_LHDC_FRAME_CONFIG;
        lhdcCfg.features = (uint8_t)(lhdc->features & AVDTP_LHDC_FEATURE_LL);
        lhdcCfg.reserved = 0;
        codecRate = avdtp_lhdc_sf_hz(lhdcCfg.sampling_freq);
    } else {
        goto invalid_codec_caps;
    }

    if (codecRate == 0 || EadDecimationFactor(targetRate, codecRate) == 0) {
        uint8_t rej[2] = { (uint8_t)AVDTP_CAT_MEDIA_CODEC,
                           (uint8_t)AVDTP_ERR_UNSUPPORTED_CONFIGURATION };
        (void)SendReject(AVDTP_SIG_SET_CONFIGURATION, Tl, rej, 2);
        return FALSE;
    }

    KeAcquireSpinLock(&m_StateLock, &oldIrql);
    m_LocalSeid = acpSeid;
    m_RemoteSeid = peerSeid;
    m_Codec = codec;
    if (codec == EAD_CODEC_SBC) {
        m_Config = sbcCfg;
    } else if (codec == EAD_CODEC_LDAC) {
        m_LdacConfig = ldacCfg;
    } else {
        m_LhdcConfig = lhdcCfg;
    }
    m_Configured = TRUE;
    m_ConfigSerial++;
    m_ConfigFormatSerial = m_FormatSerial;
    m_StartPending = FALSE;
    KeReleaseSpinLock(&m_StateLock, oldIrql);

    if (!NT_SUCCESS(SendResponse(AVDTP_SIG_SET_CONFIGURATION, Tl,
                                 AVDTP_MSG_RESPONSE_ACCEPT, NULL, 0))) {
        ResetStreamState();
        return FALSE;
    }
    EadDiagRecord(EAD_DIAG_SET_CONFIGURATION, STATUS_SUCCESS,
                  ((ULONG)acpSeid << 16) | ((ULONG)peerSeid << 8) |
                      (ULONG)codec,
                  ((ULONG)codecRate << 8));
    EadDiagCodec((ULONG)codec, codecRate,
                 (codec == EAD_CODEC_LHDC)
                     ? (((ULONG)lhdcCfg.bitrate_and_depth << 8) |
                        (ULONG)lhdcCfg.sampling_freq)
                     : (ULONG)codec);
    return TRUE;

invalid_codec_caps:
    {
        uint8_t rej[2] = { (uint8_t)AVDTP_CAT_MEDIA_CODEC,
                           (uint8_t)AVDTP_ERR_INVALID_CAPABILITIES };
        (void)SendReject(AVDTP_SIG_SET_CONFIGURATION, Tl, rej, 2);
    }
    return FALSE;
}

/*=============================================================================
 * Acceptor session (sink opened the AVDTP signalling channel itself)
 *===========================================================================*/

void CA2dpSession::RunAcceptor(_In_ L2CAP_CHANNEL_HANDLE SignallingHandle)
{
    KIRQL oldIrql;
    NTSTATUS status = STATUS_SUCCESS;
    BOOLEAN waitingMedia = FALSE;
    ULONGLONG mediaDeadline = 0;

    if (SignallingHandle == NULL || m_Transport == NULL) {
        return;
    }

    KeAcquireSpinLock(&m_StateLock, &oldIrql);
    m_Attempt++;
    m_Signalling = SignallingHandle;
    m_Media = NULL;
    m_Configured = FALSE;
    m_Streaming = FALSE;
    m_StartPending = FALSE;
    m_PendingStartTl = 0;
    m_StartRetryTick = 0;
    m_LocalSeid = EAD_LOCAL_SEID;
    m_RemoteSeid = 0;
    m_Codec = EAD_CODEC_NONE;
    m_SigVariant = 3;
    m_MediaVariant = 3;
    m_RxCount = 0;
    m_LastRxSignal = 0;
    m_LastRxType = 0;
    m_SinkDelayTenthMs = 0;
    m_SinkSbcRateMask = 0;
    m_SinkLdacRateMask = 0;
    m_SinkLhdcRateMask = 0;
    m_ConfigFormatSerial = m_FormatSerial;
    m_NegotiatedPref = PreferredCodec();
    RtlZeroMemory(&m_Config, sizeof(m_Config));
    RtlZeroMemory(&m_LdacConfig, sizeof(m_LdacConfig));
    RtlZeroMemory(&m_LhdcConfig, sizeof(m_LhdcConfig));
    RtlZeroMemory(&m_SbcAdvertised, sizeof(m_SbcAdvertised));
    RtlZeroMemory(&m_LdacAdvertised, sizeof(m_LdacAdvertised));
    RtlZeroMemory(&m_LhdcAdvertised, sizeof(m_LhdcAdvertised));
    m_HaveSbcAdvertised = FALSE;
    m_HaveLdacAdvertised = FALSE;
    m_HaveLhdcAdvertised = FALSE;
    KeReleaseSpinLock(&m_StateLock, oldIrql);

    EadDiagRecord(EAD_DIAG_SIGNALLING_OPEN, STATUS_SUCCESS,
                  (ULONG)(ULONG_PTR)SignallingHandle, 3);
    EadDiagChannels((ULONG)(ULONG_PTR)SignallingHandle, 0, 3, 3);

    while (!Stopping() && KeReadStateEvent(&m_DisconnectEvent) == 0) {
        PollLink();
        if (Stopping()) {
            break;
        }

        /* A new codec preference or a pump stream-format change invalidates
         * the configuration the sink picked.  OPPO/W820 keep decoding the
         * old codec if RECONFIGURE is used blindly, so close this session
         * and let the outer loop negotiate as initiator for the new
         * preference/format. */
        {
            ULONG fmtSerial;
            ULONG fmtRate;
            BOOLEAN configured;

            KeAcquireSpinLock(&m_StateLock, &oldIrql);
            fmtSerial = m_FormatSerial;
            fmtRate = m_FormatRate;
            configured = m_Configured;
            KeReleaseSpinLock(&m_StateLock, oldIrql);
            if (configured && PreferredCodec() != m_NegotiatedPref) {
                uint8_t cmd[8];
                uint8_t tl;
                int built;

                EAD_DPF("AVDTP: codec preference changed, acceptor renegotiation\n");
                tl = (uint8_t)((m_Tl + 1) & 0x0F);
                built = avdtp_build_seid_command(cmd, sizeof(cmd), tl,
                                                 AVDTP_SIG_ABORT,
                                                 m_RemoteSeid);
                if (built > 0 && m_RemoteSeid != 0) {
                    m_Tl = tl;
                    (void)SendCommand(cmd, (size_t)built);
                }
                m_StartPending = FALSE;
                break;
            }
            if (configured && fmtRate != 0 &&
                fmtSerial != m_ConfigFormatSerial) {
                if (AcceptorConfigCompatible()) {
                    KeAcquireSpinLock(&m_StateLock, &oldIrql);
                    m_ConfigFormatSerial = fmtSerial;
                    KeReleaseSpinLock(&m_StateLock, oldIrql);
                } else {
                    uint8_t cmd[8];
                    uint8_t tl;
                    int built;

                    EAD_DPF("AVDTP: acceptor config incompatible with stream format\n");
                    tl = (uint8_t)((m_Tl + 1) & 0x0F);
                    built = avdtp_build_seid_command(cmd, sizeof(cmd), tl,
                                                     AVDTP_SIG_ABORT,
                                                     m_RemoteSeid);
                    if (built > 0 && m_RemoteSeid != 0) {
                        m_Tl = tl;
                        (void)SendCommand(cmd, (size_t)built);
                    }
                    m_StartPending = FALSE;
                    break;
                }
            }
        }

        /* Sink-initiated flow: the sink opens the media channel itself once
         * AVDTP OPEN has been accepted. */
        if (waitingMedia) {
            L2CAP_CHANNEL_HANDLE conn = NULL;
            L2CAP_CHANNEL_HANDLE accepted = NULL;
            BTH_ADDR addr = 0;

            if (PopPendingConnect(&conn, &addr)) {
                NTSTATUS st = AcceptIncomingChannel(addr, conn, TRUE,
                                                    &accepted);
                if (NT_SUCCESS(st) && accepted != NULL) {
                    KeAcquireSpinLock(&m_StateLock, &oldIrql);
                    m_Media = accepted;
                    KeReleaseSpinLock(&m_StateLock, oldIrql);
                    waitingMedia = FALSE;
                    EadDiagRecord(EAD_DIAG_MEDIA_CHANNEL, STATUS_SUCCESS,
                                  (ULONG)(ULONG_PTR)accepted, 3);
                    EadDiagChannels((ULONG)(ULONG_PTR)SignallingHandle,
                                    (ULONG)(ULONG_PTR)accepted, 3, 3);
                }
            }
            if (waitingMedia && KeQueryInterruptTime() >= mediaDeadline) {
                EAD_DPF("AVDTP: sink never opened the media channel\n");
                break;
            }
        }

        /* Start the stream when audio is actually being played. */
        {
            BOOLEAN configured;
            BOOLEAN streaming;
            BOOLEAN hasMedia;
            ULONG fmtRate;

            KeAcquireSpinLock(&m_StateLock, &oldIrql);
            configured = m_Configured;
            streaming = m_Streaming;
            hasMedia = (m_Media != NULL) ? TRUE : FALSE;
            fmtRate = m_FormatRate;
            KeReleaseSpinLock(&m_StateLock, oldIrql);

            if (m_StartPending &&
                KeQueryInterruptTime() - m_StartRetryTick > 20000000ULL) {
                m_StartPending = FALSE;
            }
            if (configured && hasMedia && !streaming && !m_StartPending &&
                m_AudioActive > 0 && fmtRate != 0 &&
                AcceptorConfigCompatible()) {
                ULONGLONG now = KeQueryInterruptTime();

                if (m_StartRetryTick == 0 ||
                    now - m_StartRetryTick >= 5000000ULL) {
                    (void)SendStart();
                }
            }
        }

        {
            uint8_t payload[256];
            size_t payloadLength = 0;
            uint8_t signal = 0;
            uint8_t tl = 0;
            avdtp_msg_type_t type = AVDTP_MSG_COMMAND;
            uint8_t localSeid;
            BOOLEAN endSession = FALSE;

            status = ReceiveMessage(payload, sizeof(payload), &payloadLength,
                                    &signal, &tl, &type, 100);
            if (status == STATUS_IO_TIMEOUT || status == STATUS_TIMEOUT ||
                status == STATUS_TOO_LATE) {
                continue;
            }
            if (!NT_SUCCESS(status)) {
                break;
            }
            m_RxCount++;
            m_LastRxSignal = signal;
            m_LastRxType = (ULONG)type;

            if (type != AVDTP_MSG_COMMAND) {
                if (m_StartPending && signal == AVDTP_SIG_START &&
                    tl == m_PendingStartTl) {
                    m_StartPending = FALSE;
                    if (type == AVDTP_MSG_RESPONSE_ACCEPT) {
                        KeAcquireSpinLock(&m_StateLock, &oldIrql);
                        m_Streaming = TRUE;
                        KeReleaseSpinLock(&m_StateLock, oldIrql);
                        EadDiagRecord(EAD_DIAG_START_STREAM, STATUS_SUCCESS,
                                      m_RemoteSeid, (ULONG)m_Codec);
                        EadDiagRecord(EAD_DIAG_STREAMING, STATUS_SUCCESS,
                                      m_RemoteSeid, (ULONG)m_Codec);
                    } else {
                        EadDiagRecord(EAD_DIAG_START_STREAM,
                                      STATUS_UNSUCCESSFUL,
                                      m_RemoteSeid, (ULONG)m_Codec);
                    }
                }
                continue;
            }

            KeAcquireSpinLock(&m_StateLock, &oldIrql);
            localSeid = m_LocalSeid;
            KeReleaseSpinLock(&m_StateLock, oldIrql);

            switch ((avdtp_signal_id_t)signal) {
            case AVDTP_SIG_DISCOVER: {
                EAD_LOCAL_SEP seps[3];
                avdtp_sep_info_t infos[3];
                uint8_t resp[16];
                ULONG count;
                ULONG j;
                BOOLEAN configured = FALSE;
                uint8_t configuredSeid = 0;
                int n;

                m_NegotiatedPref = PreferredCodec();
                count = BuildLocalSeps(seps, 3);
                KeAcquireSpinLock(&m_StateLock, &oldIrql);
                configured = m_Configured;
                configuredSeid = m_LocalSeid;
                KeReleaseSpinLock(&m_StateLock, oldIrql);
                for (j = 0; j < count; j++) {
                    RtlZeroMemory(&infos[j], sizeof(infos[j]));
                    infos[j].seid = seps[j].Seid;
                    infos[j].media_type = AVDTP_MEDIA_TYPE_AUDIO;
                    infos[j].sep_type = AVDTP_SEP_SRC;
                    infos[j].in_use =
                        (configured && configuredSeid == seps[j].Seid) ? 1u : 0u;
                }
                n = avdtp_build_discover_response(resp, sizeof(resp), infos,
                                                  count);
                if (n >= 0) {
                    (void)SendResponse(signal, tl, AVDTP_MSG_RESPONSE_ACCEPT,
                                       resp, (size_t)n);
                } else {
                    uint8_t err = (uint8_t)AVDTP_ERR_BAD_STATE;
                    (void)SendReject(signal, tl, &err, 1);
                }
                break;
            }

            case AVDTP_SIG_GET_CAPABILITIES:
            case AVDTP_SIG_GET_ALL_CAPABILITIES: {
                EAD_LOCAL_SEP seps[3];
                EAD_LOCAL_SEP *sep = NULL;
                uint8_t resp[64];
                uint8_t seid;
                ULONG count;
                ULONG j;
                int n;

                if (payloadLength < 1) {
                    uint8_t err = (uint8_t)AVDTP_ERR_BAD_LENGTH;
                    (void)SendReject(signal, tl, &err, 1);
                    break;
                }
                seid = (uint8_t)((payload[0] >> 2) & 0x3Fu);
                m_NegotiatedPref = PreferredCodec();
                count = BuildLocalSeps(seps, 3);
                for (j = 0; j < count; j++) {
                    if (seps[j].Seid == seid) {
                        sep = &seps[j];
                        break;
                    }
                }
                if (sep == NULL) {
                    uint8_t err = (uint8_t)AVDTP_ERR_BAD_ACP_SEID;
                    (void)SendReject(signal, tl, &err, 1);
                    break;
                }
                n = BuildLocalCaps(sep->Codec,
                                   (signal == AVDTP_SIG_GET_ALL_CAPABILITIES)
                                       ? TRUE
                                       : FALSE,
                                   resp, sizeof(resp));
                if (n >= 0) {
                    (void)SendResponse(signal, tl,
                                       AVDTP_MSG_RESPONSE_ACCEPT, resp,
                                       (size_t)n);
                } else {
                    uint8_t err = (uint8_t)AVDTP_ERR_INVALID_CAPABILITIES;
                    (void)SendReject(signal, tl, &err, 1);
                }
                break;
            }

            case AVDTP_SIG_SET_CONFIGURATION:
                (void)HandleSetConfiguration(payload, payloadLength, tl);
                break;

            case AVDTP_SIG_GET_CONFIGURATION: {
                uint8_t seid;
                BOOLEAN configured;
                EAD_CODEC codec;
                avdtp_sbc_caps_t sbcCfg;
                avdtp_ldac_caps_t ldacCfg;
                avdtp_lhdc_caps_t lhdcCfg;
                uint8_t resp[64];
                int n = -1;

                if (payloadLength < 1) {
                    uint8_t err = (uint8_t)AVDTP_ERR_BAD_LENGTH;
                    (void)SendReject(signal, tl, &err, 1);
                    break;
                }
                seid = (uint8_t)((payload[0] >> 2) & 0x3Fu);
                KeAcquireSpinLock(&m_StateLock, &oldIrql);
                configured = m_Configured;
                codec = m_Codec;
                sbcCfg = m_Config;
                ldacCfg = m_LdacConfig;
                lhdcCfg = m_LhdcConfig;
                KeReleaseSpinLock(&m_StateLock, oldIrql);
                if (!configured || seid != localSeid) {
                    uint8_t err = (uint8_t)AVDTP_ERR_BAD_ACP_SEID;
                    (void)SendReject(signal, tl, &err, 1);
                    break;
                }
                if (codec == EAD_CODEC_SBC) {
                    n = avdtp_build_capabilities_sbc(resp, sizeof(resp),
                                                     &sbcCfg, 1);
                } else if (codec == EAD_CODEC_LDAC) {
                    n = avdtp_build_capabilities_ldac(resp, sizeof(resp),
                                                      &ldacCfg, 1);
                } else if (codec == EAD_CODEC_LHDC) {
                    n = avdtp_build_capabilities_lhdc(resp, sizeof(resp),
                                                      &lhdcCfg, 1);
                }
                if (n >= 0) {
                    (void)SendResponse(signal, tl, AVDTP_MSG_RESPONSE_ACCEPT,
                                       resp, (size_t)n);
                } else {
                    uint8_t err = (uint8_t)AVDTP_ERR_BAD_STATE;
                    (void)SendReject(signal, tl, &err, 1);
                }
                break;
            }

            case AVDTP_SIG_RECONFIGURE: {
                uint8_t rej[2] = {
                    (uint8_t)AVDTP_CAT_MEDIA_CODEC,
                    (uint8_t)AVDTP_ERR_UNSUPPORTED_CONFIGURATION
                };
                (void)SendReject(signal, tl, rej, 2);
                break;
            }

            case AVDTP_SIG_OPEN: {
                uint8_t seid = (payloadLength >= 1)
                                   ? (uint8_t)((payload[0] >> 2) & 0x3Fu)
                                   : 0;
                BOOLEAN configured;
                BOOLEAN streaming;
                BOOLEAN mediaOpen;

                KeAcquireSpinLock(&m_StateLock, &oldIrql);
                configured = m_Configured;
                streaming = m_Streaming;
                mediaOpen = (m_Media != NULL) ? TRUE : FALSE;
                KeReleaseSpinLock(&m_StateLock, oldIrql);

                if (payloadLength < 1) {
                    uint8_t err = (uint8_t)AVDTP_ERR_BAD_LENGTH;
                    (void)SendReject(signal, tl, &err, 1);
                    break;
                }
                if (seid != localSeid) {
                    uint8_t err = (uint8_t)AVDTP_ERR_BAD_ACP_SEID;
                    (void)SendReject(signal, tl, &err, 1);
                    break;
                }
                if (!configured || streaming || mediaOpen || waitingMedia) {
                    uint8_t err = (uint8_t)AVDTP_ERR_BAD_STATE;
                    (void)SendReject(signal, tl, &err, 1);
                    break;
                }
                if (NT_SUCCESS(SendResponse(signal, tl,
                                            AVDTP_MSG_RESPONSE_ACCEPT,
                                            NULL, 0))) {
                    waitingMedia = TRUE;
                    mediaDeadline = KeQueryInterruptTime() +
                        (ULONGLONG)EAD_ACCEPTOR_MEDIA_WAIT_MS * 10000ULL;
                    EadDiagRecord(EAD_DIAG_OPEN, STATUS_SUCCESS, localSeid,
                                  (ULONG)m_Codec);
                }
                break;
            }

            case AVDTP_SIG_START: {
                uint8_t seid = (payloadLength >= 1)
                                   ? (uint8_t)((payload[0] >> 2) & 0x3Fu)
                                   : 0;
                BOOLEAN configured;
                BOOLEAN streaming;
                BOOLEAN mediaOpen;

                KeAcquireSpinLock(&m_StateLock, &oldIrql);
                configured = m_Configured;
                streaming = m_Streaming;
                mediaOpen = (m_Media != NULL) ? TRUE : FALSE;
                KeReleaseSpinLock(&m_StateLock, oldIrql);

                if (payloadLength < 1) {
                    uint8_t err = (uint8_t)AVDTP_ERR_BAD_LENGTH;
                    (void)SendReject(signal, tl, &err, 1);
                    break;
                }
                if (seid != localSeid || !configured || !mediaOpen ||
                    streaming) {
                    uint8_t rej[2] = {
                        (uint8_t)((seid & 0x3Fu) << 2),
                        (uint8_t)((seid != localSeid)
                                      ? AVDTP_ERR_BAD_ACP_SEID
                                      : AVDTP_ERR_BAD_STATE)
                    };
                    (void)SendReject(signal, tl, rej, 2);
                    break;
                }
                if (NT_SUCCESS(SendResponse(signal, tl,
                                            AVDTP_MSG_RESPONSE_ACCEPT,
                                            NULL, 0))) {
                    KeAcquireSpinLock(&m_StateLock, &oldIrql);
                    m_Streaming = TRUE;
                    m_StartPending = FALSE;
                    KeReleaseSpinLock(&m_StateLock, oldIrql);
                    EadDiagRecord(EAD_DIAG_START_STREAM, STATUS_SUCCESS,
                                  m_RemoteSeid, (ULONG)m_Codec);
                    EadDiagRecord(EAD_DIAG_STREAMING, STATUS_SUCCESS,
                                  m_RemoteSeid, (ULONG)m_Codec);
                }
                break;
            }

            case AVDTP_SIG_SUSPEND: {
                uint8_t seid = (payloadLength >= 1)
                                   ? (uint8_t)((payload[0] >> 2) & 0x3Fu)
                                   : 0;
                BOOLEAN configured;
                BOOLEAN streaming;

                KeAcquireSpinLock(&m_StateLock, &oldIrql);
                configured = m_Configured;
                streaming = m_Streaming;
                KeReleaseSpinLock(&m_StateLock, oldIrql);

                if (payloadLength < 1) {
                    uint8_t err = (uint8_t)AVDTP_ERR_BAD_LENGTH;
                    (void)SendReject(signal, tl, &err, 1);
                    break;
                }
                if (seid != localSeid || !configured || !streaming) {
                    uint8_t rej[2] = {
                        (uint8_t)((seid & 0x3Fu) << 2),
                        (uint8_t)((seid != localSeid)
                                      ? AVDTP_ERR_BAD_ACP_SEID
                                      : AVDTP_ERR_BAD_STATE)
                    };
                    (void)SendReject(signal, tl, rej, 2);
                    break;
                }
                if (NT_SUCCESS(SendResponse(signal, tl,
                                            AVDTP_MSG_RESPONSE_ACCEPT,
                                            NULL, 0))) {
                    KeAcquireSpinLock(&m_StateLock, &oldIrql);
                    m_Streaming = FALSE;
                    m_StartPending = FALSE;
                    KeReleaseSpinLock(&m_StateLock, oldIrql);
                }
                break;
            }

            case AVDTP_SIG_CLOSE: {
                uint8_t seid = (payloadLength >= 1)
                                   ? (uint8_t)((payload[0] >> 2) & 0x3Fu)
                                   : 0;
                L2CAP_CHANNEL_HANDLE media = NULL;
                BOOLEAN configured;
                BOOLEAN mediaOpen;

                KeAcquireSpinLock(&m_StateLock, &oldIrql);
                configured = m_Configured;
                mediaOpen = (m_Media != NULL) ? TRUE : FALSE;
                KeReleaseSpinLock(&m_StateLock, oldIrql);

                if (payloadLength < 1) {
                    uint8_t err = (uint8_t)AVDTP_ERR_BAD_LENGTH;
                    (void)SendReject(signal, tl, &err, 1);
                    break;
                }
                if (seid != localSeid || (!configured && !mediaOpen)) {
                    uint8_t err = (uint8_t)((seid != localSeid)
                                                ? AVDTP_ERR_BAD_ACP_SEID
                                                : AVDTP_ERR_BAD_STATE);
                    (void)SendReject(signal, tl, &err, 1);
                    break;
                }
                (void)SendResponse(signal, tl, AVDTP_MSG_RESPONSE_ACCEPT,
                                   NULL, 0);
                KeAcquireSpinLock(&m_StateLock, &oldIrql);
                media = m_Media;
                m_Media = NULL;
                m_Streaming = FALSE;
                m_Configured = FALSE;
                m_StartPending = FALSE;
                m_RemoteSeid = 0;
                m_Codec = EAD_CODEC_NONE;
                RtlZeroMemory(&m_Config, sizeof(m_Config));
                RtlZeroMemory(&m_LdacConfig, sizeof(m_LdacConfig));
                RtlZeroMemory(&m_LhdcConfig, sizeof(m_LhdcConfig));
                KeReleaseSpinLock(&m_StateLock, oldIrql);
                waitingMedia = FALSE;
                if (media != NULL) {
                    (void)m_Transport->CloseChannel(media);
                }
                if (m_AudioActive > 0) {
                    endSession = TRUE;
                }
                break;
            }

            case AVDTP_SIG_ABORT: {
                L2CAP_CHANNEL_HANDLE media = NULL;

                (void)SendResponse(signal, tl, AVDTP_MSG_RESPONSE_ACCEPT,
                                   NULL, 0);
                KeAcquireSpinLock(&m_StateLock, &oldIrql);
                media = m_Media;
                m_Media = NULL;
                m_Streaming = FALSE;
                m_Configured = FALSE;
                m_StartPending = FALSE;
                m_RemoteSeid = 0;
                m_Codec = EAD_CODEC_NONE;
                RtlZeroMemory(&m_Config, sizeof(m_Config));
                RtlZeroMemory(&m_LdacConfig, sizeof(m_LdacConfig));
                RtlZeroMemory(&m_LhdcConfig, sizeof(m_LhdcConfig));
                KeReleaseSpinLock(&m_StateLock, oldIrql);
                waitingMedia = FALSE;
                if (media != NULL) {
                    (void)m_Transport->CloseChannel(media);
                }
                if (m_AudioActive > 0) {
                    endSession = TRUE;
                }
                break;
            }

            case AVDTP_SIG_DELAY_REPORT: {
                uint8_t seid;

                if (payloadLength < 3) {
                    uint8_t err = (uint8_t)AVDTP_ERR_BAD_LENGTH;
                    (void)SendReject(signal, tl, &err, 1);
                    break;
                }
                seid = (uint8_t)((payload[0] >> 2) & 0x3Fu);
                if (seid != localSeid) {
                    uint8_t err = (uint8_t)AVDTP_ERR_BAD_ACP_SEID;
                    (void)SendReject(signal, tl, &err, 1);
                    break;
                }
                NoteDelayReport(payload, payloadLength);
                (void)SendResponse(signal, tl, AVDTP_MSG_RESPONSE_ACCEPT,
                                   NULL, 0);
                break;
            }

            case AVDTP_SIG_SECURITY_CONTROL: {
                uint8_t err = (uint8_t)AVDTP_ERR_BAD_STATE;
                (void)SendReject(signal, tl, &err, 1);
                break;
            }

            default: {
                uint8_t frame[AVDTP_HDR_LEN];

                if (avdtp_build_header(frame, sizeof(frame), tl,
                                       AVDTP_PKT_SINGLE,
                                       AVDTP_MSG_GENERAL_REJECT,
                                       (avdtp_signal_id_t)signal) == 0) {
                    (void)SendCommand(frame, AVDTP_HDR_LEN);
                }
                break;
            }
            }
            if (endSession) {
                break;
            }
        }
    }

    {
        L2CAP_CHANNEL_HANDLE media = NULL;
        L2CAP_CHANNEL_HANDLE sig = NULL;

        KeAcquireSpinLock(&m_StateLock, &oldIrql);
        media = m_Media;
        sig = m_Signalling;
        m_Media = NULL;
        m_Signalling = NULL;
        m_Streaming = FALSE;
        m_Configured = FALSE;
        m_StartPending = FALSE;
        m_RemoteSeid = 0;
        m_Codec = EAD_CODEC_NONE;
        KeReleaseSpinLock(&m_StateLock, oldIrql);

        EadDiagRecord(EAD_DIAG_TEARDOWN, status, m_Attempt, 0);

        if (Stopping()) {
            CloseListener();
        }
        if (media != NULL) {
            (void)m_Transport->CloseChannel(media);
        }
        if (sig != NULL) {
            (void)m_Transport->CloseChannel(sig);
        }
        {
            L2CAP_CHANNEL_HANDLE stale = NULL;
            BTH_ADDR staleAddr = 0;

            while (PopPendingConnect(&stale, &staleAddr)) {
                if (m_Transport != NULL && stale != NULL) {
                    (void)m_Transport->RejectChannel(staleAddr, stale);
                }
            }
        }
    }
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

/* Handle a KS stream format change while a stream is up.  If the new stream
 * format needs the same codec configuration (for example only the PCM bit
 * depth changed, or a 192 kHz stream becomes 96 kHz while the codec stays at
 * 96 kHz), no signalling is needed at all; only the encoder is reinitialised
 * through a bumped ConfigSerial.  Any actual codec configuration change
 * returns FALSE so the caller closes the stream and renegotiates with
 * SET_CONFIGURATION (in-place RECONFIGURE left OPPO Enco Free 4 decoding the
 * old LHDC configuration because it ACKs the command without switching its
 * decoder; see TryReconfigure body). */
BOOLEAN CA2dpSession::TryReconfigure(_In_ ULONG Rate, _In_ ULONG Channels,
                                     _In_ ULONG Bits, _In_ ULONG FormatSerial)
{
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

    /* In-place AVDTP RECONFIGURE is deliberately not used for an actual
     * configuration change: OPPO Enco Free 4 acknowledges RECONFIGURE but
     * keeps decoding LHDC with the previous format, so the stream turns to
     * noise until it is closed and reopened.  A format change that leaves the
     * codec configuration identical (e.g. 192 kHz stream -> 96 kHz when the
     * codec already runs at 96 kHz) still only needs a new ConfigSerial;
     * anything else returns FALSE so the idle loop tears the stream down and
     * RunOnce renegotiates it with SET_CONFIGURATION. */

    if (codec == EAD_CODEC_SBC) {
        avdtp_sbc_caps_t candidates[EAD_MAX_SBC_CANDIDATES];
        ULONG count;
        ULONG ci;

        if (!m_HaveSbcAdvertised) {
            return FALSE;
        }
        count = EadBuildSbcCandidates(&m_SbcAdvertised, Rate, Channels,
                                      candidates, EAD_MAX_SBC_CANDIDATES);
        for (ci = 0; ci < count; ci++) {
            if (EadSbcCfgEqual(&candidates[ci], &sbcCfg)) {
                KeAcquireSpinLock(&m_StateLock, &oldIrql);
                m_ConfigFormatSerial = FormatSerial;
                m_ConfigSerial++;
                KeReleaseSpinLock(&m_StateLock, oldIrql);
                return TRUE;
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
        if (!EadLdacCfgEqual(&next, &ldacCfg)) {
            return FALSE;
        }
        KeAcquireSpinLock(&m_StateLock, &oldIrql);
        m_ConfigFormatSerial = FormatSerial;
        m_ConfigSerial++;
        KeReleaseSpinLock(&m_StateLock, oldIrql);
        return TRUE;
    }

    if (codec == EAD_CODEC_LHDC) {
        avdtp_lhdc_caps_t cand;

        if (!m_HaveLhdcAdvertised) {
            return FALSE;
        }
        if ((EadBuildLhdcCandidate(&m_LhdcAdvertised, Rate, Bits, TRUE, &cand) &&
             EadLhdcCfgEqual(&cand, &lhdcCfg)) ||
            (EadBuildLhdcCandidate(&m_LhdcAdvertised, Rate, Bits, FALSE, &cand) &&
             EadLhdcCfgEqual(&cand, &lhdcCfg))) {
            KeAcquireSpinLock(&m_StateLock, &oldIrql);
            m_ConfigFormatSerial = FormatSerial;
            m_ConfigSerial++;
            KeReleaseSpinLock(&m_StateLock, oldIrql);
            return TRUE;
        }
        return FALSE;
    }

    return FALSE;
}

void CA2dpSession::RunOnce(_Out_ BOOLEAN *PeerClosedOut,
                           _Out_ BOOLEAN *FormatChangedOut)
{
    NTSTATUS    status;
    int         attempt;
    int         teardownSignal = 0;
    BOOLEAN     streaming = FALSE;
    BOOLEAN     peerClosed = FALSE;
    L2CAP_CHANNEL_HANDLE sigHandle = NULL;
    L2CAP_CHANNEL_HANDLE mediaHandle = NULL;

    *PeerClosedOut = FALSE;
    *FormatChangedOut = FALSE;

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

        PollLink();

        /* A new codec preference from the control interface must take effect
         * even while a stream is already established: a codec change needs a
         * fresh SET_CONFIGURATION, so close this stream and let the outer
         * loop negotiate again (or leave it idle until the next playback). */
        if (PreferredCodec() != m_NegotiatedPref) {
            EAD_DPF("AVDTP: codec preference changed, closing for renegotiation\n");
            status = STATUS_SUCCESS;
            *FormatChangedOut = TRUE;
            break;
        }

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
                *FormatChangedOut = TRUE;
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

    if (Stopping()) {
        CloseListener();
    }
    {
        BOOLEAN linkLost = (Stopping() ||
                            !NT_SUCCESS(status) ||
                            !m_LinkUp ||
                            KeReadStateEvent(&m_DisconnectEvent) != 0)
                               ? TRUE
                               : FALSE;

        if (sigHandle != NULL && m_RemoteSeid != 0 && teardownSignal != 0 &&
            !linkLost) {
            uint8_t cmd[8];
            int     built = avdtp_build_seid_command(cmd, sizeof(cmd),
                                                     (uint8_t)((m_Tl + 1) & 0x0F),
                                                     (avdtp_signal_id_t)teardownSignal,
                                                     m_RemoteSeid);
            if (built > 0) {
                (void)m_Transport->Send(sigHandle, cmd, (ULONG)built, 1000,
                                        EAD_BRB_SCOPE_CONTROL);
            }
        }
    }

    if (mediaHandle != NULL) {
        (void)m_Transport->CloseChannel(mediaHandle);
    }
    if (sigHandle != NULL) {
        (void)m_Transport->CloseChannel(sigHandle);
    }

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
        PVOID         objects[3];
        NTSTATUS      status;

        PollLink();
        if (Stopping()) {
            return FALSE;
        }
        if (m_ServerHandle == NULL) {
            /* The radio may not be ready when the device starts; keep trying
             * while idle so a sink-initiated connection always has a listener. */
            (void)EnsureServer();
        }
        if (m_AudioActive > 0) {
            return TRUE;
        }
        if (HasPendingConnect()) {
            return TRUE;    /* Run() accepts the incoming channel first */
        }
        objects[0] = &m_StopEvent;
        objects[1] = &m_AudioEvent;
        objects[2] = &m_ConnectEvent;
        timeout.QuadPart = -10000000LL;     /* 1 s */
        status = KeWaitForMultipleObjects(3, objects, WaitAny, Executive,
                                          KernelMode, FALSE, &timeout, NULL);
        if (status == STATUS_WAIT_0) {
            return FALSE;
        }
    }
}

/* Poll the Bluetooth baseband ACL mode (BRB_ACL_GET_MODE) about once a
 * second and publish it to the topology miniport, whose jack-description
 * IsConnected lets Windows mark the endpoint unplugged when the headset is
 * powered off / out of range.  Runs on the session thread only, so the
 * transport Initialize fallback does not race RunOnce's Initialize. */
void CA2dpSession::PollLink()
{
    ULONGLONG now;
    BTH_ADDR peer = 0;
    ACL_MODE mode = ACL_DISCONNECTED;
    NTSTATUS status;

    now = KeQueryInterruptTime();
    if (m_LastLinkPoll != 0 && now - m_LastLinkPoll < 10000000ULL) {
        return;
    }
    m_LastLinkPoll = now;
    if (m_Transport == NULL || m_Adapter == NULL) {
        return;
    }
    if (!m_Transport->IsReady()) {
        if (!NT_SUCCESS(m_Transport->Initialize(m_Fdo, m_Pdo))) {
            return;
        }
    }
    if (!NT_SUCCESS(m_Transport->GetPeerAddress(&peer)) || peer == 0) {
        return;
    }
    status = m_Transport->GetAclMode(peer, &mode, 200);
    if (NT_SUCCESS(status)) {
        BOOLEAN connected = (mode != ACL_DISCONNECTED);

        m_Adapter->SetLinkConnected(connected);
        if (!connected && m_LinkUp) {
            KeSetEvent(&m_DisconnectEvent, IO_NO_INCREMENT, FALSE);
        }
        m_LinkUp = connected;
    } else if (status == STATUS_DEVICE_NOT_CONNECTED ||
               status == STATUS_CONNECTION_DISCONNECTED ||
               status == STATUS_DEVICE_NOT_READY ||
               status == STATUS_INVALID_DEVICE_STATE) {
        m_Adapter->SetLinkConnected(FALSE);
        if (m_LinkUp) {
            KeSetEvent(&m_DisconnectEvent, IO_NO_INCREMENT, FALSE);
        }
        m_LinkUp = FALSE;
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

    /* A2DP polls receive with timeouts and detects link loss through ACL
     * polling / receive errors, so the L2CAP channels do not register a
     * callback ReferenceObject on the adapter FDO.  BTHPORT occasionally
     * fails to release that reference when a channel closes during link loss,
     * which blocks driver unload (0xC000038E). */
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
    m_OpenVariant = 1;
    m_SigVariant = 1;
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
    m_OpenVariant = 1;
    m_MediaVariant = 1;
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

        if (Stopping()) {
            return STATUS_CANCELLED;
        }
        if (KeReadStateEvent(&m_DisconnectEvent) != 0) {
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
    ULONG                   advSbcMask = 0;
    ULONG                   advLdacMask = 0;
    ULONG                   advLhdcMask = 0;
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
    prefCodec = PreferredCodec();
    if (EadDiagForceSbcRequested()) {
        prefCodec = EAD_CODEC_PREF_SBC;
    }
    m_NegotiatedPref = prefCodec;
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

        /* Record announced sampling-rate masks for every codec the sink
         * exposes, even when the current preference disables a codec; the
         * app shows what the headset advertises. */
        {
            const avdtp_ldac_caps_t *anyLdac = avdtp_find_ldac(&capabilities);
            const avdtp_lhdc_caps_t *anyLhdc = avdtp_find_lhdc(&capabilities);
            const avdtp_sbc_caps_t *anySbc = avdtp_find_sbc(&capabilities);

            if (anyLdac != NULL) {
                advLdacMask |= (ULONG)anyLdac->sampling_freq;
            }
            if (anyLhdc != NULL) {
                advLhdcMask |= (ULONG)anyLhdc->sampling_freq;
            }
            if (anySbc != NULL) {
                advSbcMask |= (ULONG)anySbc->sampling_freq;
            }
        }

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
                            ldacSeid, EAD_SEID_LDAC, &ldacChosen);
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
                    m_SinkSbcRateMask = m_HaveSbcAdvertised
                                            ? (ULONG)m_SbcAdvertised.sampling_freq : advSbcMask;
                    m_SinkLdacRateMask = (ULONG)m_LdacAdvertised.sampling_freq;
                    m_SinkLhdcRateMask = m_HaveLhdcAdvertised
                                             ? (ULONG)m_LhdcAdvertised.sampling_freq : advLhdcMask;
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
                                lhdcSeid, EAD_SEID_LHDC, &tries[ti]);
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
                        m_SinkSbcRateMask = m_HaveSbcAdvertised
                                                ? (ULONG)m_SbcAdvertised.sampling_freq : advSbcMask;
                        m_SinkLdacRateMask = m_HaveLdacAdvertised
                                                 ? (ULONG)m_LdacAdvertised.sampling_freq : advLdacMask;
                        m_SinkLhdcRateMask = (ULONG)m_LhdcAdvertised.sampling_freq;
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
                        sbcSeid, EAD_SEID_SBC, candidate);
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
                m_SinkSbcRateMask = (ULONG)m_SbcAdvertised.sampling_freq;
                m_SinkLdacRateMask = m_HaveLdacAdvertised
                                         ? (ULONG)m_LdacAdvertised.sampling_freq : advLdacMask;
                m_SinkLhdcRateMask = m_HaveLhdcAdvertised
                                         ? (ULONG)m_LhdcAdvertised.sampling_freq : advLhdcMask;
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
