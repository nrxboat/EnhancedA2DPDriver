/*=============================================================================
 * sbc_encoder.c — SBC encoder implemented from A2DP Appendix B
 *                ("Technical Specification of SBC").
 *
 * Clean-room: every algorithm below follows the pseudo-code / flow diagrams
 * printed in the specification; the data tables live in sbc_tables.c and were
 * transcribed from it.  No third-party SBC implementation was consulted.
 *
 * Section map (A2DP 1.3.2, a2dp_457083.pdf):
 *   12.4    frame syntax (field order, bit widths, padding)
 *   12.6.3  bit allocation (shared by encoder and decoder)
 *   12.6.4  reconstruction (inverse of the quantizer, used by the test)
 *   12.6.5  joint-stereo processing
 *   12.7.1  analysis filter (polyphase filterbank, flow diagram Figure 12.5)
 *   12.7.2  scale factors ("next higher value of the maximum absolute value")
 *   12.7.3  joint-stereo channel-mode operation
 *   12.7.5  quantization
 *   12.9    frame length / bit rate
 *
 * Portability note: this file is compiled twice — into the user-mode test
 * harness (build-sbc-test.bat, where <string.h> is the C library) and into the
 * kernel driver (driver/build-driver.bat compiles it against the WDK km
 * headers, whose <string.h> maps to RtlZeroMemory/RtlCopyMemory).  The
 * floating-point filterbank runs in the kernel, so the driver wraps every
 * sbc_encode_frame() call in KeSaveFloatingPointState() /
 * KeRestoreFloatingPointState(); see driver/AudioPump.cpp.
 *===========================================================================*/

#include "sbc.h"
#include <string.h>

/*-----------------------------------------------------------------------------
 * QMF matrixing coefficients — generated from the formula in Figure 12.5
 * (analysis, page 66) and Figure 12.3 (synthesis, page 64):
 *
 *   M[i][k] = cos[(i + 0.5) * (k - M/2) * pi / M]   (analysis)
 *   N[k][i] = cos[(i + 0.5) * (k + M/2) * pi / M]   (synthesis)
 *
 * For M = 4 the specification prints both as a multiple of pi/4, for M = 8 as
 * a multiple of pi/8 — i.e. pi/M in both cases.  These are formula-derived
 * constants, not transcribed specification data: the specification states the
 * formula, so evaluating it is what it asks the implementer to do.
 *---------------------------------------------------------------------------*/
static const double sbc_m4[4][8] = {
    { 7.07106781E-001, 9.23879533E-001, 1.00000000E+000, 9.23879533E-001, 7.07106781E-001, 3.82683432E-001, 6.12303177E-017, -3.82683432E-001 },
    { -7.07106781E-001, 3.82683432E-001, 1.00000000E+000, 3.82683432E-001, -7.07106781E-001, -9.23879533E-001, -1.83690953E-016, 9.23879533E-001 },
    { -7.07106781E-001, -3.82683432E-001, 1.00000000E+000, -3.82683432E-001, -7.07106781E-001, 9.23879533E-001, 3.06151588E-016, -9.23879533E-001 },
    { 7.07106781E-001, -9.23879533E-001, 1.00000000E+000, -9.23879533E-001, 7.07106781E-001, -3.82683432E-001, -4.28612224E-016, 3.82683432E-001 }
};

static const double sbc_m8[8][16] = {
    { 7.07106781E-001, 8.31469612E-001, 9.23879533E-001, 9.80785280E-001, 1.00000000E+000, 9.80785280E-001, 9.23879533E-001, 8.31469612E-001, 7.07106781E-001, 5.55570233E-001, 3.82683432E-001, 1.95090322E-001, 6.12303177E-017, -1.95090322E-001, -3.82683432E-001, -5.55570233E-001 },
    { -7.07106781E-001, -1.95090322E-001, 3.82683432E-001, 8.31469612E-001, 1.00000000E+000, 8.31469612E-001, 3.82683432E-001, -1.95090322E-001, -7.07106781E-001, -9.80785280E-001, -9.23879533E-001, -5.55570233E-001, -1.83690953E-016, 5.55570233E-001, 9.23879533E-001, 9.80785280E-001 },
    { -7.07106781E-001, -9.80785280E-001, -3.82683432E-001, 5.55570233E-001, 1.00000000E+000, 5.55570233E-001, -3.82683432E-001, -9.80785280E-001, -7.07106781E-001, 1.95090322E-001, 9.23879533E-001, 8.31469612E-001, 3.06151588E-016, -8.31469612E-001, -9.23879533E-001, -1.95090322E-001 },
    { 7.07106781E-001, -5.55570233E-001, -9.23879533E-001, 1.95090322E-001, 1.00000000E+000, 1.95090322E-001, -9.23879533E-001, -5.55570233E-001, 7.07106781E-001, 8.31469612E-001, -3.82683432E-001, -9.80785280E-001, -4.28612224E-016, 9.80785280E-001, 3.82683432E-001, -8.31469612E-001 },
    { 7.07106781E-001, 5.55570233E-001, -9.23879533E-001, -1.95090322E-001, 1.00000000E+000, -1.95090322E-001, -9.23879533E-001, 5.55570233E-001, 7.07106781E-001, -8.31469612E-001, -3.82683432E-001, 9.80785280E-001, 5.51072859E-016, -9.80785280E-001, 3.82683432E-001, 8.31469612E-001 },
    { -7.07106781E-001, 9.80785280E-001, -3.82683432E-001, -5.55570233E-001, 1.00000000E+000, -5.55570233E-001, -3.82683432E-001, 9.80785280E-001, -7.07106781E-001, -1.95090322E-001, 9.23879533E-001, -8.31469612E-001, -2.44989033E-015, 8.31469612E-001, -9.23879533E-001, 1.95090322E-001 },
    { -7.07106781E-001, 1.95090322E-001, 3.82683432E-001, -8.31469612E-001, 1.00000000E+000, -8.31469612E-001, 3.82683432E-001, 1.95090322E-001, -7.07106781E-001, 9.80785280E-001, -9.23879533E-001, 5.55570233E-001, -9.80362709E-016, -5.55570233E-001, 9.23879533E-001, -9.80785280E-001 },
    { 7.07106781E-001, -8.31469612E-001, 9.23879533E-001, -9.80785280E-001, 1.00000000E+000, -9.80785280E-001, 9.23879533E-001, -8.31469612E-001, 7.07106781E-001, -5.55570233E-001, 3.82683432E-001, -1.95090322E-001, -2.69481160E-015, 1.95090322E-001, -3.82683432E-001, 5.55570233E-001 }
};

/*-----------------------------------------------------------------------------
 * Analysis filter output scaling.
 *
 * The specification's filterbank pair is unity gain in the PCM domain: the
 * analysis window is the prototype table as printed (Figure 12.5) and the
 * synthesis window is the same table times -4 (M=4) or -8 (M=8) (Figure 12.3),
 * and the two together reconstruct the input at its original amplitude.  The
 * scale factor range (2..65536, 12.6.2) agrees: a full-scale subband needs the
 * top of that range.  So no extra scaling here — if a round trip ever shows a
 * gain other than 1, the filterbank, not this constant, is wrong.
 *---------------------------------------------------------------------------*/
#define SBC_QMF_SCALE   1.0

/*-----------------------------------------------------------------------------
 * Bit writer (MSB-first, Appendix B mnemonic UiMsbf)
 *---------------------------------------------------------------------------*/
typedef struct {
    uint8_t *buf;
    size_t   cap_bits;
    size_t   bitpos;
} sbc_bw_t;

static void bw_init(sbc_bw_t *w, uint8_t *buf, size_t cap_bytes)
{
    w->buf = buf;
    w->cap_bits = cap_bytes * 8u;
    w->bitpos = 0;
}

static int bw_put(sbc_bw_t *w, unsigned value, unsigned nbits)
{
    unsigned i;

    if (w->bitpos + nbits > w->cap_bits) {
        return -1;
    }
    for (i = 0; i < nbits; i++) {
        unsigned bit = (value >> (nbits - 1u - i)) & 1u;
        size_t byte = w->bitpos >> 3;
        unsigned off = (unsigned)(w->bitpos & 7u);
        if (bit) {
            w->buf[byte] = (uint8_t)(w->buf[byte] | (uint8_t)(0x80u >> off));
        }
        w->bitpos++;
    }
    return 0;
}

/*-----------------------------------------------------------------------------
 * CRC-8 — Appendix B 12.6.1.1: G(x) = x^8 + x^4 + x^3 + x^2 + 1 (0x1D),
 * initial state 0x0F, MSB-first over every bit of the frame_header except
 * syncword and crc_check (so: the field byte, the bitpool byte, the join bits
 * and RFA) plus all scale-factor bits.
 *
 * The circuit is Figure 12.2 (page 55), not the textbook "data bit ORed in at
 * T0" variant: the data bit is XORed with b7 *first*, and that result feeds
 * T0 AND the taps before T4, T3 and T2.  The two agree whenever the data bit
 * is 0 and differ for a 1 bit, so every frame's CRC is wrong if the taps take
 * the plain b7 feedback - measured against an independent decoder: a frame
 * whose CRC field is 0x3B with the textbook form needs 0x94 with this one.
 *---------------------------------------------------------------------------*/
static uint8_t sbc_crc8_bit(uint8_t crc, unsigned bit)
{
    unsigned fb = (((unsigned)(crc >> 7)) ^ (bit & 1u)) & 1u;

    return (uint8_t)((crc << 1) ^ (fb ? 0x1Du : 0u));
}

static uint8_t sbc_crc8_bits(uint8_t crc, unsigned value, unsigned nbits)
{
    unsigned i;

    for (i = 0; i < nbits; i++) {
        crc = sbc_crc8_bit(crc, (value >> (nbits - 1u - i)) & 1u);
    }
    return crc;
}

/*-----------------------------------------------------------------------------
 * Helpers
 *---------------------------------------------------------------------------*/

static double sbc_abs(double v)
{
    return (v < 0.0) ? -v : v;
}

static int sbc_offset_for(int sb, int sampling_freq, int nsubbands)
{
    /* Tables 12.21 / 12.22, indexed [subband][sampling frequency]. */
    return (nsubbands == 4) ? (int)sbc_offset4[sb][sampling_freq]
                            : (int)sbc_offset8[sb][sampling_freq];
}

int sbc_choose_scale_factors(const double *magnitudes, uint8_t nsubbands,
                             uint8_t *sf_index_out)
{
    int sb;
    int i;

    if (magnitudes == NULL || sf_index_out == NULL) {
        return -1;
    }
    if (nsubbands != 4 && nsubbands != 8) {
        return -1;
    }
    for (sb = 0; sb < (int)nsubbands; sb++) {
        double m = sbc_abs(magnitudes[sb]);
        for (i = 0; i < 16; i++) {
            if ((double)sbc_scale_factor_table[i] > m) {
                break;
            }
        }
        sf_index_out[sb] = (uint8_t)((i < 16) ? i : 15);
    }
    return 0;
}

/*-----------------------------------------------------------------------------
 * Analysis filter — Appendix B 12.7.1, flow diagram Figure 12.5.
 *
 * Per block of M PCM samples and per channel:
 *   shift history down by M, push the M new samples in reverse order
 *   (X[M-1] = first sample ... X[0] = last sample, exactly as the diagram's
 *   "for i = M-1 down to 0: X[i] = next_input_audio_sample"),
 *   window with the prototype (Table 12.23/12.24), fold into Y, matrix.
 *---------------------------------------------------------------------------*/
static void sbc_analysis(sbc_encoder_t *enc, const int16_t *pcm, int ch)
{
    const int M = enc->nsubbands;
    const int L = 10 * M;
    const double *proto = (M == 4) ? sbc_proto_4_40 : sbc_proto_8_80;
    const int nch = enc->channels;
    int32_t *X = enc->x[ch];
    int blk;
    int i;
    int k;

    for (blk = 0; blk < enc->nblocks; blk++) {
        /* Zero-initialized so every index the loops below can reach is
         * defined even if the bounds ever change; the analyzer cannot prove
         * L <= SBC_PROTO_LEN_MAX and 2*M <= 2*SBC_MAX_SUBBANDS from runtime
         * values, and 640 bytes per block is nothing at 344 frames/s. */
        double Z[SBC_PROTO_LEN_MAX] = { 0 };
        double Y[2 * SBC_MAX_SUBBANDS] = { 0 };

        for (i = L - 1; i >= M; i--) {
            X[i] = X[i - M];
        }
        for (i = M - 1; i >= 0; i--) {
            int j = (M - 1) - i;
            X[i] = (int32_t)pcm[((size_t)blk * M + j) * nch + ch];
        }

        for (i = 0; i < L; i++) {
            Z[i] = proto[i] * (double)X[i];
        }
        for (i = 0; i < 2 * M; i++) {
            double sum = 0.0;
            for (k = 0; k < 5; k++) {
                sum += Z[i + k * 2 * M];
            }
            Y[i] = sum;
        }
        for (i = 0; i < M; i++) {
            double sum = 0.0;
            for (k = 0; k < 2 * M; k++) {
                sum += ((M == 4) ? sbc_m4[i][k] : sbc_m8[i][k]) * Y[k];
            }
            enc->sb[ch][i][blk] = sum * SBC_QMF_SCALE;
        }
    }
}

/*-----------------------------------------------------------------------------
 * Bit allocation — Appendix B 12.6.3.  Exactly the specification's
 * pseudo-code: derive bitneed from the scale factors (SNR or Loudness),
 * find the bit slices that fit the bitpool, assign, then distribute the
 * remaining bits.  Shared by the encoder and decoder.
 *---------------------------------------------------------------------------*/

static void sbc_bitneed_channel(const sbc_encoder_t *enc, int ch, int *bitneed)
{
    int nb = enc->nsubbands;
    int sb;

    for (sb = 0; sb < nb; sb++) {
        if (enc->cfg.allocation == SBC_ALLOC_SNR) {
            bitneed[sb] = (int)enc->sf_index[ch][sb];
        } else if (enc->sf_index[ch][sb] == 0) {
            bitneed[sb] = -5;
        } else {
            int loudness = (int)enc->sf_index[ch][sb] -
                           sbc_offset_for(sb, enc->cfg.sampling_freq, nb);
            bitneed[sb] = (loudness > 0) ? (loudness / 2) : loudness;
        }
    }
}

/* One channel's allocation (MONO and DUAL_CHANNEL), 12.6.3.1. */
static void sbc_allocate_channel(sbc_encoder_t *enc, int ch)
{
    const int nb = enc->nsubbands;
    const int bitpool = (int)enc->cfg.bitpool;
    int bitneed[SBC_MAX_SUBBANDS];
    int bitslice;
    int bitcount;
    int slicecount;
    int max_bitneed;
    int sb;

    sbc_bitneed_channel(enc, ch, bitneed);

    max_bitneed = 0;
    for (sb = 0; sb < nb; sb++) {
        if (bitneed[sb] > max_bitneed) {
            max_bitneed = bitneed[sb];
        }
    }

    bitcount = 0;
    slicecount = 0;
    bitslice = max_bitneed + 1;
    do {
        bitslice--;
        bitcount += slicecount;
        slicecount = 0;
        for (sb = 0; sb < nb; sb++) {
            if (bitneed[sb] > bitslice + 1 && bitneed[sb] < bitslice + 16) {
                slicecount++;
            } else if (bitneed[sb] == bitslice + 1) {
                slicecount += 2;
            }
        }
    } while (bitcount + slicecount < bitpool);
    if (bitcount + slicecount == bitpool) {
        bitcount += slicecount;
        bitslice--;
    }

    for (sb = 0; sb < nb; sb++) {
        if (bitneed[sb] < bitslice + 2) {
            enc->bits[ch][sb] = 0;
        } else {
            int b = bitneed[sb] - bitslice;
            enc->bits[ch][sb] = (uint8_t)((b < 16) ? b : 16);
        }
    }

    sb = 0;
    while (bitcount < bitpool && sb < nb) {
        if (enc->bits[ch][sb] >= 2 && enc->bits[ch][sb] < 16) {
            enc->bits[ch][sb]++;
            bitcount++;
        } else if (bitneed[sb] == bitslice + 1 && bitpool > bitcount + 1) {
            enc->bits[ch][sb] = 2;
            bitcount += 2;
        }
        sb++;
    }

    sb = 0;
    while (bitcount < bitpool && sb < nb) {
        if (enc->bits[ch][sb] < 16) {
            enc->bits[ch][sb]++;
            bitcount++;
        }
        sb++;
    }
}

/* Combined allocation for STEREO and JOINT_STEREO, 12.6.3.2. */
static void sbc_allocate_stereo(sbc_encoder_t *enc)
{
    const int nb = enc->nsubbands;
    const int bitpool = (int)enc->cfg.bitpool;
    int bitneed[2][SBC_MAX_SUBBANDS];
    int bitslice;
    int bitcount;
    int slicecount;
    int max_bitneed;
    int sb;
    int ch;

    for (ch = 0; ch < 2; ch++) {
        sbc_bitneed_channel(enc, ch, bitneed[ch]);
    }

    max_bitneed = 0;
    for (ch = 0; ch < 2; ch++) {
        for (sb = 0; sb < nb; sb++) {
            if (bitneed[ch][sb] > max_bitneed) {
                max_bitneed = bitneed[ch][sb];
            }
        }
    }

    bitcount = 0;
    slicecount = 0;
    bitslice = max_bitneed + 1;
    do {
        bitslice--;
        bitcount += slicecount;
        slicecount = 0;
        for (ch = 0; ch < 2; ch++) {
            for (sb = 0; sb < nb; sb++) {
                if (bitneed[ch][sb] > bitslice + 1 && bitneed[ch][sb] < bitslice + 16) {
                    slicecount++;
                } else if (bitneed[ch][sb] == bitslice + 1) {
                    slicecount += 2;
                }
            }
        }
    } while (bitcount + slicecount < bitpool);
    if (bitcount + slicecount == bitpool) {
        bitcount += slicecount;
        bitslice--;
    }

    for (ch = 0; ch < 2; ch++) {
        for (sb = 0; sb < nb; sb++) {
            if (bitneed[ch][sb] < bitslice + 2) {
                enc->bits[ch][sb] = 0;
            } else {
                int b = bitneed[ch][sb] - bitslice;
                enc->bits[ch][sb] = (uint8_t)((b < 16) ? b : 16);
            }
        }
    }

    /* Remaining bits alternate between the channels, subband by subband. */
    ch = 0;
    sb = 0;
    while (bitcount < bitpool && sb < nb) {
        if (enc->bits[ch][sb] >= 2 && enc->bits[ch][sb] < 16) {
            enc->bits[ch][sb]++;
            bitcount++;
        } else if (bitneed[ch][sb] == bitslice + 1 && bitpool > bitcount + 1) {
            enc->bits[ch][sb] = 2;
            bitcount += 2;
        }
        if (ch == 1) {
            ch = 0;
            sb++;
        } else {
            ch = 1;
        }
    }

    ch = 0;
    sb = 0;
    while (bitcount < bitpool && sb < nb) {
        if (enc->bits[ch][sb] < 16) {
            enc->bits[ch][sb]++;
            bitcount++;
        }
        if (ch == 1) {
            ch = 0;
            sb++;
        } else {
            ch = 1;
        }
    }
}

/*-----------------------------------------------------------------------------
 * Config / frame length
 *---------------------------------------------------------------------------*/

int sbc_init(sbc_encoder_t *enc, const sbc_config_t *cfg)
{
    int limit;

    if (enc == NULL || cfg == NULL) {
        return -1;
    }
    if (cfg->sampling_freq > SBC_SF_48000 ||
        cfg->channel_mode > SBC_CM_JOINT_STEREO ||
        cfg->block_length > SBC_BLOCKS_16 ||
        cfg->subbands > SBC_SUBBANDS_8 ||
        cfg->allocation > SBC_ALLOC_SNR) {
        return -1;
    }

    memset(enc, 0, sizeof(*enc));
    enc->cfg = *cfg;
    enc->channels = (cfg->channel_mode == SBC_CM_MONO) ? 1 : 2;
    enc->nsubbands = (cfg->subbands == SBC_SUBBANDS_8) ? 8 : 4;
    enc->nblocks = (uint8_t)(4 + 4 * cfg->block_length);   /* 4, 8, 12, 16 */
    enc->nsamples = (uint16_t)(enc->nblocks * enc->nsubbands);

    /* 12.5.1: bitpool <= 16 * nrof_subbands (MONO/DUAL) or
     * 32 * nrof_subbands (STEREO/JOINT_STEREO). */
    limit = ((enc->channels == 2 && cfg->channel_mode != SBC_CM_DUAL_CHANNEL) ? 32 : 16) * enc->nsubbands;
    if (cfg->bitpool == 0 || (int)cfg->bitpool > limit) {
        return -1;
    }

    /* 12.9's frame-length formula uses integer division and therefore only
     * describes byte-aligned frames.  Reject configs that would need partial
     * padding bytes, so what we emit always matches the decoder's formula. */
    {
        size_t bits = 32u + (size_t)4u * enc->nsubbands * enc->channels;
        if (cfg->channel_mode == SBC_CM_JOINT_STEREO) {
            bits += (size_t)enc->nsubbands;   /* nrof_subbands-1 join bits + RFA */
        }
        bits += (size_t)enc->nblocks *
                ((cfg->channel_mode == SBC_CM_MONO || cfg->channel_mode == SBC_CM_DUAL_CHANNEL)
                     ? (size_t)enc->channels * cfg->bitpool
                     : (size_t)cfg->bitpool);
        if ((bits & 7u) != 0 || bits / 8u > sizeof(enc->frame)) {
            return -1;
        }
    }

    return 0;
}

size_t sbc_frame_len(const sbc_encoder_t *enc)
{
    size_t len;

    if (enc == NULL || enc->nsubbands == 0 || enc->nblocks == 0) {
        return 0;
    }

    len = 4u + (4u * enc->nsubbands * enc->channels) / 8u;
    if (enc->cfg.channel_mode == SBC_CM_MONO || enc->cfg.channel_mode == SBC_CM_DUAL_CHANNEL) {
        len += ((size_t)enc->nblocks * enc->channels * enc->cfg.bitpool) / 8u;
    } else {
        len += ((size_t)((enc->cfg.channel_mode == SBC_CM_JOINT_STEREO) ? enc->nsubbands : 0u) +
                (size_t)enc->nblocks * enc->cfg.bitpool) / 8u;
    }
    return len;
}

unsigned sbc_bit_rate_kbps(const sbc_encoder_t *enc)
{
    static const unsigned fs_hz[4] = { 16000u, 32000u, 44100u, 48000u };
    size_t flen;
    unsigned denom;

    if (enc == NULL || enc->nsubbands == 0 || enc->nblocks == 0) {
        return 0;
    }
    flen = sbc_frame_len(enc);
    denom = (unsigned)enc->nsubbands * (unsigned)enc->nblocks;

    /* bit_rate = 8 * frame_length * fs / (nsubbands * nblocks), with fs in Hz
     * and the result in kb/s; the +denom/2 rounds to nearest instead of
     * truncating (119-byte frames at 44.1 kHz are 328 kb/s, not 327). */
    return (unsigned)((8u * (unsigned)flen * fs_hz[enc->cfg.sampling_freq] + (denom * 500u)) /
                      (denom * 1000u));
}

/*-----------------------------------------------------------------------------
 * Header packing — Appendix B 12.4 Table 12.12 / 12.5.1 and the CRC of
 * 12.6.1.1.  Writes the four header bytes; the join/RFA bits that follow
 * byte 3 in JOINT_STEREO are written by sbc_encode_frame (they are covered
 * by the CRC computed here, together with the scale factors).
 *---------------------------------------------------------------------------*/
int sbc_pack_header(const sbc_encoder_t *enc, uint8_t *out, size_t out_len)
{
    uint8_t b1;
    uint8_t b2;
    uint8_t crc;
    int sb;
    int ch;

    if (enc == NULL || out == NULL || out_len < SBC_HDR_LEN) {
        return -1;
    }

    b1 = (uint8_t)((enc->cfg.sampling_freq << 6) |
                   (enc->cfg.block_length << 4) |
                   (enc->cfg.channel_mode << 2) |
                   (enc->cfg.allocation << 1) |
                   (enc->cfg.subbands));
    b2 = enc->cfg.bitpool;

    crc = 0x0Fu;   /* initial state, 12.6.1.1 */
    crc = sbc_crc8_bits(crc, b1, 8);
    crc = sbc_crc8_bits(crc, b2, 8);
    if (enc->cfg.channel_mode == SBC_CM_JOINT_STEREO) {
        for (sb = 0; sb < enc->nsubbands - 1; sb++) {
            crc = sbc_crc8_bits(crc, enc->join[sb], 1);
        }
        crc = sbc_crc8_bits(crc, 0, 1);   /* RFA */
    }
    for (ch = 0; ch < enc->channels; ch++) {
        for (sb = 0; sb < enc->nsubbands; sb++) {
            crc = sbc_crc8_bits(crc, enc->sf_index[ch][sb], 4);
        }
    }

    out[0] = SBC_SYNCWORD;
    out[1] = b1;
    out[2] = b2;
    out[3] = crc;
    return SBC_HDR_LEN;
}

/*-----------------------------------------------------------------------------
 * Encode one frame.
 *---------------------------------------------------------------------------*/
int sbc_encode_frame(sbc_encoder_t *enc, const int16_t *pcm, size_t pcm_samples)
{
    const int nch = enc->channels;
    const int nb = enc->nsubbands;
    const int nblk = enc->nblocks;
    size_t flen;
    sbc_bw_t w;
    int ch;
    int sb;
    int blk;

    if (enc == NULL || pcm == NULL) {
        return -1;
    }
    if (pcm_samples != (size_t)enc->nsamples * (size_t)nch) {
        return -1;
    }

    /* 1. Analysis filterbank (12.7.1). */
    for (ch = 0; ch < nch; ch++) {
        sbc_analysis(enc, pcm, ch);
    }

    /* 2. Joint-stereo decision and transform (12.7.3).  The criterion is the
     * specification's: compare the summed scale-factor values of L/R with
     * those of the sum/difference signals.  Join[nrof_subbands-1] is always 0
     * (12.5.1), so the last subband is forced to plain stereo. */
    for (sb = 0; sb < nb; sb++) {
        enc->join[sb] = 0;
    }
    if (enc->cfg.channel_mode == SBC_CM_JOINT_STEREO) {
        for (sb = 0; sb < nb; sb++) {
            double sum[SBC_MAX_BLOCKS];
            double diff[SBC_MAX_BLOCKS];
            double max_l = 0.0;
            double max_r = 0.0;
            double max_s = 0.0;
            double max_d = 0.0;
            uint8_t idx[4];
            int joint;

            for (blk = 0; blk < nblk; blk++) {
                double l = enc->sb[0][sb][blk];
                double r = enc->sb[1][sb][blk];
                sum[blk] = (l + r) / 2.0;
                diff[blk] = (l - r) / 2.0;
                if (sbc_abs(l) > max_l) { max_l = sbc_abs(l); }
                if (sbc_abs(r) > max_r) { max_r = sbc_abs(r); }
                if (sbc_abs(sum[blk]) > max_s) { max_s = sbc_abs(sum[blk]); }
                if (sbc_abs(diff[blk]) > max_d) { max_d = sbc_abs(diff[blk]); }
            }
            {
                double mags[4];
                mags[0] = max_l;
                mags[1] = max_r;
                mags[2] = max_s;
                mags[3] = max_d;
                if (sbc_choose_scale_factors(mags, 4, idx) != 0) {
                    return -1;
                }
            }
            joint = (sbc_scale_factor_table[idx[0]] + sbc_scale_factor_table[idx[1]] >
                     sbc_scale_factor_table[idx[2]] + sbc_scale_factor_table[idx[3]]);
            if (sb == nb - 1) {
                joint = 0;
            }
            if (joint) {
                enc->join[sb] = 1;
                for (blk = 0; blk < nblk; blk++) {
                    enc->sb[0][sb][blk] = sum[blk];
                    enc->sb[1][sb][blk] = diff[blk];
                }
            }
        }
    }

    /* 3. Scale factors (12.7.2): highest magnitude per subband. */
    for (ch = 0; ch < nch; ch++) {
        double mags[SBC_MAX_SUBBANDS];
        for (sb = 0; sb < nb; sb++) {
            double m = 0.0;
            for (blk = 0; blk < nblk; blk++) {
                double a = sbc_abs(enc->sb[ch][sb][blk]);
                if (a > m) { m = a; }
            }
            mags[sb] = m;
        }
        if (sbc_choose_scale_factors(mags, (uint8_t)nb, enc->sf_index[ch]) != 0) {
            return -1;
        }
    }

    /* 4. Bit allocation (12.6.3, via 12.7.4). */
    if (nch == 1) {
        sbc_allocate_channel(enc, 0);
    } else if (enc->cfg.channel_mode == SBC_CM_DUAL_CHANNEL) {
        sbc_allocate_channel(enc, 0);
        sbc_allocate_channel(enc, 1);
    } else {
        sbc_allocate_stereo(enc);
    }

    /* 5. Frame assembly (12.4): header, join bits + RFA, scale factors,
     * audio samples, padding to the frame length. */
    flen = sbc_frame_len(enc);
    if (flen == 0 || flen > sizeof(enc->frame)) {
        return -1;
    }
    memset(enc->frame, 0, flen);
    bw_init(&w, enc->frame, flen);

    {
        uint8_t hdr[SBC_HDR_LEN];
        if (sbc_pack_header(enc, hdr, sizeof(hdr)) != SBC_HDR_LEN) {
            return -1;
        }
        if (bw_put(&w, hdr[0], 8) != 0 ||
            bw_put(&w, hdr[1], 8) != 0 ||
            bw_put(&w, hdr[2], 8) != 0 ||
            bw_put(&w, hdr[3], 8) != 0) {
            return -1;
        }
    }

    if (enc->cfg.channel_mode == SBC_CM_JOINT_STEREO) {
        for (sb = 0; sb < nb - 1; sb++) {
            if (bw_put(&w, enc->join[sb], 1) != 0) {
                return -1;
            }
        }
        if (bw_put(&w, 0, 1) != 0) {   /* RFA */
            return -1;
        }
    }

    for (ch = 0; ch < nch; ch++) {
        for (sb = 0; sb < nb; sb++) {
            if (bw_put(&w, enc->sf_index[ch][sb], 4) != 0) {
                return -1;
            }
        }
    }

    for (blk = 0; blk < nblk; blk++) {
        for (ch = 0; ch < nch; ch++) {
            for (sb = 0; sb < nb; sb++) {
                unsigned bits = enc->bits[ch][sb];
                if (bits != 0) {
                    unsigned levels = (1u << bits) - 1u;
                    double sf = (double)sbc_scale_factor_table[enc->sf_index[ch][sb]];
                    double v = ((enc->sb[ch][sb][blk] / sf + 1.0) * (double)levels) / 2.0;
                    unsigned q;
                    if (v <= 0.0) {
                        q = 0;
                    } else if (v >= (double)levels) {
                        q = levels;
                    } else {
                        q = (unsigned)v;
                    }
                    if (bw_put(&w, q, bits) != 0) {
                        return -1;
                    }
                }
            }
        }
    }

    if (w.bitpos > flen * 8u) {
        return -1;
    }
    /* Remaining bits of the last byte stay zero (padding, 12.5.4). */
    return (int)flen;
}
