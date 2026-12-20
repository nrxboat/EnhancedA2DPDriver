/*=============================================================================
 * sbc_test.c — round-trip test for the SBC encoder.
 *
 * The decoder in this file is an INDEPENDENT implementation written from the
 * same specification text (A2DP 1.3.2 Appendix B), not a mirror of
 * src/sbc_encoder.c: it parses the bitstream per 12.4, derives the allocation
 * per 12.6.3, reconstructs per 12.6.4, undoes joint stereo per 12.6.5, and
 * synthesises per the Figure 12.3 flow diagrams.  Its matrixing coefficients
 * are evaluated from the printed cosine formula at run time rather than using
 * the encoder's precomputed tables.
 *
 * What this catches that a code review cannot:
 *   - a mis-transcribed prototype table (shows up as broadband noise);
 *   - a wrong bit order in the bit writer (downstream samples desynchronise);
 *   - a joint-stereo transform that does not invert (one channel is wrong);
 *   - a frame length that disagrees with 12.9 (the parser runs off the end).
 *
 * What it cannot catch: a convention error shared by both sides (e.g. both
 * reading the prototype table row-wise when the spec means column-wise).  The
 * first on-air test against a real sink is still required.
 *===========================================================================*/

#include "sbc.h"

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define PI 3.14159265358979323846

/*=============================================================================
 * CRC-8 as specified in 12.6.1.1, Figure 12.2: G(x) = x^8 + x^4 + x^3 + x^2 + 1,
 * initial state 0x0F, MSB-first, no reflection, no final XOR.
 *
 * The figure XORs the data bit with b7 first and feeds that result to T0 and
 * to the taps before T4, T3 and T2.  Written as a byte-wise shift that is
 *   fb = (crc >> 7) ^ bit;  crc = (crc << 1) ^ (fb ? 0x1D : 0)
 * (the textbook form that ORs the data bit in at T0 and feeds bare b7 to the
 * taps agrees only while every data bit is 0).
 *===========================================================================*/

static uint8_t test_crc_bit(uint8_t crc, unsigned bit)
{
    unsigned fb = (((unsigned)(crc >> 7)) ^ (bit & 1u)) & 1u;

    return (uint8_t)(((crc << 1) & 0xFFu) ^ (fb ? 0x1Du : 0u));
}

static uint8_t test_crc_bits(uint8_t crc, unsigned value, int nbits)
{
    int i;

    for (i = nbits - 1; i >= 0; i--) {
        crc = test_crc_bit(crc, (value >> i) & 1u);
    }
    return crc;
}

/*=============================================================================
 * Bit reader — Appendix B mnemonic UiMsbf (most significant bit first).
 *===========================================================================*/

typedef struct {
    const uint8_t *buf;
    size_t         nbits;
    size_t         pos;
    int            err;
} bitreader_t;

static unsigned br_get(bitreader_t *r, int nbits)
{
    unsigned v = 0;
    int i;

    if (r->err || r->pos + (size_t)nbits > r->nbits) {
        r->err = 1;
        return 0;
    }
    for (i = 0; i < nbits; i++) {
        size_t bit = r->pos + (size_t)i;
        unsigned b = (r->buf[bit >> 3] >> (7u - (unsigned)(bit & 7u))) & 1u;
        v = (v << 1) | b;
    }
    r->pos += (size_t)nbits;
    return v;
}

/*=============================================================================
 * Decoder
 *===========================================================================*/

typedef struct {
    int      sampling_freq;
    int      nblocks;
    int      nb;             /* nrof_subbands */
    int      nch;            /* nrof_channels */
    int      channel_mode;
    int      allocation;
    int      bitpool;

    uint8_t  join[SBC_MAX_SUBBANDS];
    uint8_t  sf_idx[SBC_MAX_CHANNELS][SBC_MAX_SUBBANDS];
    int32_t  sf[SBC_MAX_CHANNELS][SBC_MAX_SUBBANDS];
    uint8_t  bits[SBC_MAX_CHANNELS][SBC_MAX_SUBBANDS];
    uint32_t levels[SBC_MAX_CHANNELS][SBC_MAX_SUBBANDS];

    double   sb_sample[SBC_MAX_BLOCKS][SBC_MAX_CHANNELS][SBC_MAX_SUBBANDS];
    double   V[SBC_MAX_CHANNELS][160];   /* synthesis history, 2*L, L = 10*M */
} tdec_t;

static int16_t dclamp16(double v)
{
    long r = lrint(v);

    if (r > 32767) {
        return 32767;
    }
    if (r < -32768) {
        return -32768;
    }
    return (int16_t)r;
}

/* 12.6.3 bit allocation, derived from the scale factors carried in the frame.
 * Same pseudo-code as the encoder uses, but written against this decoder's
 * state so a slip in either implementation desynchronises the audio samples. */
static void dec_bitneed(const tdec_t *d, int ch, int *bitneed)
{
    int sb;

    for (sb = 0; sb < d->nb; sb++) {
        if (d->allocation == SBC_ALLOC_SNR) {
            bitneed[sb] = (int)d->sf_idx[ch][sb];
        } else if (d->sf_idx[ch][sb] == 0) {
            bitneed[sb] = -5;
        } else {
            int off = (d->nb == 4) ? (int)sbc_offset4[sb][d->sampling_freq]
                                   : (int)sbc_offset8[sb][d->sampling_freq];
            int loudness = (int)d->sf_idx[ch][sb] - off;
            bitneed[sb] = (loudness > 0) ? (loudness / 2) : loudness;
        }
    }
}

static void dec_allocate_one(int *bitneed, int nb, int bitpool, uint8_t *bits)
{
    int bitcount = 0;
    int slicecount = 0;
    int bitslice = 0;
    int max_bitneed = 0;
    int sb;

    for (sb = 0; sb < nb; sb++) {
        if (bitneed[sb] > max_bitneed) {
            max_bitneed = bitneed[sb];
        }
    }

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
            bits[sb] = 0;
        } else {
            int b = bitneed[sb] - bitslice;
            bits[sb] = (uint8_t)((b < 16) ? b : 16);
        }
    }

    sb = 0;
    while (bitcount < bitpool && sb < nb) {
        if (bits[sb] >= 2 && bits[sb] < 16) {
            bits[sb]++;
            bitcount++;
        } else if (bitneed[sb] == bitslice + 1 && bitpool > bitcount + 1) {
            bits[sb] = 2;
            bitcount += 2;
        }
        sb++;
    }

    sb = 0;
    while (bitcount < bitpool && sb < nb) {
        if (bits[sb] < 16) {
            bits[sb]++;
            bitcount++;
        }
        sb++;
    }
}

/* 12.6.3.2: the two channels share one bitpool; the residual is distributed
 * alternating between the channels starting at subband 0 of channel 0. */
static void dec_allocate_stereo(int bitneed[2][SBC_MAX_SUBBANDS], int nb,
                                int bitpool, uint8_t bits[2][SBC_MAX_SUBBANDS])
{
    int bitcount = 0;
    int slicecount = 0;
    int bitslice = 0;
    int max_bitneed = 0;
    int sb;
    int ch;

    for (ch = 0; ch < 2; ch++) {
        for (sb = 0; sb < nb; sb++) {
            if (bitneed[ch][sb] > max_bitneed) {
                max_bitneed = bitneed[ch][sb];
            }
        }
    }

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
                bits[ch][sb] = 0;
            } else {
                int b = bitneed[ch][sb] - bitslice;
                bits[ch][sb] = (uint8_t)((b < 16) ? b : 16);
            }
        }
    }

    ch = 0;
    sb = 0;
    while (bitcount < bitpool && sb < nb) {
        if (bits[ch][sb] >= 2 && bits[ch][sb] < 16) {
            bits[ch][sb]++;
            bitcount++;
        } else if (bitneed[ch][sb] == bitslice + 1 && bitpool > bitcount + 1) {
            bits[ch][sb] = 2;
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
        if (bits[ch][sb] < 16) {
            bits[ch][sb]++;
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

/* Synthesis filter — Figure 12.3 (page 64), both subband counts.
 *
 *   S[i]      = the block's subband samples
 *   V[i]      = V[i-2M] for i = 2L-1 down to 2M; V[0..2M-1] = N[k][i]*S[i]
 *   U[i*2M+j] = V[i*4M+j], U[i*2M+M+j] = V[i*4M+3M+j]      (i = 0..L/2M-1)
 *   W[i]      = U[i] * D[i],  D[i] = table 12.23/12.24 x (-4 or -8)
 *   X[j]      = sum over i = 0..9 of W[j + M*i]
 */
static void dec_synthesis(tdec_t *d, int ch, const double *S, int16_t *out,
                          int sample_stride, int nch)
{
    const int M = d->nb;
    const int L = 10 * M;
    const int n2 = 2 * M;
    const int groups = L / n2;               /* 5 */
    const double *proto = (M == 4) ? sbc_proto_4_40 : sbc_proto_8_80;
    const double dscale = (M == 4) ? -4.0 : -8.0;
    double *V = d->V[ch];
    double U[SBC_PROTO_LEN_MAX];
    double W[SBC_PROTO_LEN_MAX];
    int i;
    int j;
    int k;

    /* Shifting */
    for (i = 2 * L - 1; i >= n2; i--) {
        V[i] = V[i - n2];
    }

    /* Matrixing: N[k][i] = cos[(i + 0.5) * (k + M/2) * pi / M], evaluated from
     * the printed formula so it is independent of the encoder's tables. */
    for (k = 0; k < n2; k++) {
        double sum = 0.0;
        for (i = 0; i < M; i++) {
            sum += cos((i + 0.5) * ((double)k + 0.5 * (double)M) * PI / (double)M) * S[i];
        }
        V[k] = sum;
    }

    /* Build U */
    for (i = 0; i < groups; i++) {
        for (j = 0; j < M; j++) {
            U[i * n2 + j]         = V[i * 4 * M + j];
            U[i * n2 + M + j]     = V[i * 4 * M + 3 * M + j];
        }
    }

    /* Window */
    for (i = 0; i < L; i++) {
        W[i] = U[i] * proto[i] * dscale;
    }

    /* Output M reconstructed samples */
    for (j = 0; j < M; j++) {
        double sum = 0.0;
        for (i = 0; i < 10; i++) {
            sum += W[j + M * i];
        }
        out[(size_t)j * (size_t)sample_stride + (size_t)ch] = dclamp16(sum);
    }
    (void)nch;
}

/* Decode one complete frame.  Returns 0 on success, negative on a malformed
 * frame (reported through *why). */
static int dec_frame(tdec_t *d, const uint8_t *frame, int flen,
                     int16_t *pcm_out, const char **why)
{
    bitreader_t r;
    uint8_t crc;
    uint8_t crc_stream;
    unsigned sync;
    unsigned b1;
    unsigned b2;
    int sb;
    int ch;
    int blk;
    int i;

    /* Note: d->V (the synthesis history) is NOT reset here.  It has to survive
     * across frames; wiping it per frame turns every frame boundary into a
     * discontinuity and destroys the round trip.  The caller zeroes the whole
     * struct once, before the first frame. */
    r.buf = frame;
    r.nbits = (size_t)flen * 8u;
    r.pos = 0;
    r.err = 0;

    sync = br_get(&r, 8);
    if (sync != SBC_SYNCWORD) {
        *why = "syncword";
        return -1;
    }

    crc = 0x0Fu;   /* initial state, 12.6.1.1 */

    b1 = br_get(&r, 8);
    b2 = br_get(&r, 8);
    crc = test_crc_bits(crc, b1, 8);
    crc = test_crc_bits(crc, b2, 8);

    d->sampling_freq = (int)(b1 >> 6) & 3;
    d->nblocks       = 4 + 4 * (int)((b1 >> 4) & 3);
    d->channel_mode  = (int)(b1 >> 2) & 3;
    d->allocation    = (int)(b1 >> 1) & 1;
    d->nb            = ((b1 & 1u) != 0u) ? 8 : 4;
    d->nch           = (d->channel_mode == SBC_CM_MONO) ? 1 : 2;
    d->bitpool       = (int)b2;

    crc_stream = (uint8_t)br_get(&r, 8);

    if (d->channel_mode == SBC_CM_JOINT_STEREO) {
        for (sb = 0; sb < d->nb - 1; sb++) {
            d->join[sb] = (uint8_t)br_get(&r, 1);
            crc = test_crc_bits(crc, d->join[sb], 1);
        }
        i = (int)br_get(&r, 1);   /* RFA */
        crc = test_crc_bits(crc, (unsigned)i, 1);
        d->join[d->nb - 1] = 0;   /* always 0, 12.5.1 */
    }

    for (ch = 0; ch < d->nch; ch++) {
        for (sb = 0; sb < d->nb; sb++) {
            d->sf_idx[ch][sb] = (uint8_t)br_get(&r, 4);
            crc = test_crc_bits(crc, d->sf_idx[ch][sb], 4);
        }
    }

    if (r.err) {
        *why = "header truncated";
        return -1;
    }
    if (crc != crc_stream) {
        *why = "crc mismatch";
        return -1;
    }

    /* Scale factor values, 12.6.2: pow(2.0, scale_factor + 1). */
    for (ch = 0; ch < d->nch; ch++) {
        for (sb = 0; sb < d->nb; sb++) {
            d->sf[ch][sb] = sbc_scale_factor_table[d->sf_idx[ch][sb]];
        }
    }

    /* Bit allocation, 12.6.3. */
    if (d->channel_mode == SBC_CM_MONO || d->channel_mode == SBC_CM_DUAL_CHANNEL) {
        for (ch = 0; ch < d->nch; ch++) {
            int bitneed[SBC_MAX_SUBBANDS];
            dec_bitneed(d, ch, bitneed);
            dec_allocate_one(bitneed, d->nb, d->bitpool, d->bits[ch]);
        }
    } else {
        int bitneed[2][SBC_MAX_SUBBANDS];
        for (ch = 0; ch < 2; ch++) {
            dec_bitneed(d, ch, bitneed[ch]);
        }
        dec_allocate_stereo(bitneed, d->nb, d->bitpool, d->bits);
    }

    for (ch = 0; ch < d->nch; ch++) {
        for (sb = 0; sb < d->nb; sb++) {
            int b = d->bits[ch][sb];
            d->levels[ch][sb] = (b == 0) ? 0u : ((1u << b) - 1u);
        }
    }

    /* Audio samples + reconstruction, 12.4 / 12.6.4. */
    for (blk = 0; blk < d->nblocks; blk++) {
        for (ch = 0; ch < d->nch; ch++) {
            for (sb = 0; sb < d->nb; sb++) {
                unsigned b = d->bits[ch][sb];
                if (b != 0) {
                    unsigned q = br_get(&r, (int)b);
                    double lv = (double)d->levels[ch][sb];
                    d->sb_sample[blk][ch][sb] =
                        (double)d->sf[ch][sb] *
                        (((double)q * 2.0 + 1.0) / lv - 1.0);
                } else {
                    d->sb_sample[blk][ch][sb] = 0.0;
                }
            }
        }
    }
    if (r.err) {
        *why = "audio samples truncated";
        return -1;
    }

    /* Nothing must remain: the frame length formula (12.9) accounts for every
     * bit of an aligned frame, and padding() only pads whole-byte frames. */
    if (r.pos > r.nbits) {
        *why = "overrun";
        return -1;
    }
    while (r.pos < r.nbits) {
        if (br_get(&r, 1) != 0) {
            *why = "nonzero padding";
            return -1;
        }
    }

    /* Joint processing, 12.6.5.  Note the second assignment uses the value the
     * first one just wrote, exactly as printed:
     *   sb[0] = sb[0] + sb[1];
     *   sb[1] = sb[0] - 2 * sb[1];        <- sb[0] is the updated one
     * which is L = S0 + S1, R = S0 - S1 for S0 = (L+R)/2, S1 = (L-R)/2. */
    if (d->channel_mode == SBC_CM_JOINT_STEREO) {
        for (blk = 0; blk < d->nblocks; blk++) {
            for (sb = 0; sb < d->nb; sb++) {
                if (d->join[sb] != 0) {
                    double s0 = d->sb_sample[blk][0][sb];
                    double s1 = d->sb_sample[blk][1][sb];
                    d->sb_sample[blk][0][sb] = s0 + s1;
                    d->sb_sample[blk][1][sb] = (s0 + s1) - 2.0 * s1;
                }
            }
        }
    }

    /* Synthesis, one block of M subband samples at a time. */
    for (blk = 0; blk < d->nblocks; blk++) {
        for (ch = 0; ch < d->nch; ch++) {
            double S[SBC_MAX_SUBBANDS];
            for (sb = 0; sb < d->nb; sb++) {
                S[sb] = d->sb_sample[blk][ch][sb];
            }
            dec_synthesis(d, ch, S, pcm_out + (size_t)blk * (size_t)d->nb * (size_t)d->nch,
                          d->nch, d->nch);
        }
    }

    return 0;
}

/*=============================================================================
 * Test signal and harness
 *===========================================================================*/

static uint32_t rng_state = 0x12345678u;

static double frand(void)
{
    rng_state = rng_state * 1664525u + 1013904223u;
    return ((double)(rng_state >> 8) / 16777216.0) * 2.0 - 1.0;
}

/* A mixture of tones plus a little noise, deliberately asymmetric in the
 * stereo channels so joint stereo has something to decide about. */
static void gen_signal(int16_t *buf, size_t nframes_per_ch, int nch, double fs)
{
    size_t i;

    rng_state = 0x12345678u;
    for (i = 0; i < nframes_per_ch; i++) {
        double t = (double)i / fs;
        double base = 0.42 * sin(2.0 * PI * 440.0 * t) +
                      0.20 * sin(2.0 * PI * 1760.0 * t) +
                      0.10 * sin(2.0 * PI * 5000.0 * t);
        double side = 0.20 * sin(2.0 * PI * 880.0 * t + 0.7) +
                      0.08 * sin(2.0 * PI * 7000.0 * t + 1.3);
        double l = base + 0.35 * side + 0.0015 * frand();
        double r = base - 0.35 * side + 0.0015 * frand();

        buf[i * (size_t)nch] = dclamp16(l * 32767.0);
        if (nch == 2) {
            buf[i * (size_t)nch + 1] = dclamp16(r * 32767.0);
        }
    }
}

static double fs_of(int sampling_freq)
{
    switch (sampling_freq) {
    case SBC_SF_16000: return 16000.0;
    case SBC_SF_32000: return 32000.0;
    case SBC_SF_44100: return 44100.0;
    default:           return 48000.0;
    }
}

#define TEST_FRAMES 16

/* Encode TEST_FRAMES frames, decode them with the independent decoder, align
 * the result to the input and report delay, gain and SNR. */
static int run_config(const char *name, const sbc_config_t *cfg)
{
    sbc_encoder_t enc;
    tdec_t dec;
    int16_t *pcm_in;
    int16_t *pcm_out;
    size_t ns_per_frame;      /* per channel */
    size_t total_samples;     /* per channel */
    size_t flen;
    int f;
    int ch;
    int ret = 0;

    double best_xy = 0.0;
    int best_d = 0;
    double sxx = 0.0;
    double sxy = 0.0;
    double syy = 0.0;
    double gain;
    double noise;
    double signal;
    double snr_db;
    size_t i;
    int max_d;

    if (sbc_init(&enc, cfg) != 0) {
        printf("[FAIL] %-34s sbc_init rejected the config\n", name);
        return 1;
    }
    flen = sbc_frame_len(&enc);
    ns_per_frame = (size_t)enc.nsamples;
    total_samples = ns_per_frame * TEST_FRAMES;

    pcm_in  = (int16_t *)malloc(total_samples * (size_t)enc.channels * sizeof(int16_t));
    pcm_out = (int16_t *)malloc(total_samples * (size_t)enc.channels * sizeof(int16_t));
    if (pcm_in == NULL || pcm_out == NULL) {
        free(pcm_in);
        free(pcm_out);
        return 1;
    }
    memset(pcm_out, 0, total_samples * (size_t)enc.channels * sizeof(int16_t));
    memset(&dec, 0, sizeof(dec));   /* V starts at zero and persists per frame */
    gen_signal(pcm_in, total_samples, enc.channels, fs_of(cfg->sampling_freq));

    for (f = 0; f < TEST_FRAMES; f++) {
        const int16_t *frame_pcm = pcm_in + (size_t)f * ns_per_frame * (size_t)enc.channels;
        const char *why = NULL;
        int n = sbc_encode_frame(&enc, frame_pcm,
                                 ns_per_frame * (size_t)enc.channels);

        if (n != (int)flen) {
            printf("[FAIL] %-34s frame %d: encoder returned %d, expected %u\n",
                   name, f, n, (unsigned)flen);
            ret = 1;
            goto done;
        }

        if (dec_frame(&dec, enc.frame, n,
                      pcm_out + (size_t)f * ns_per_frame * (size_t)enc.channels,
                      &why) != 0) {
            printf("[FAIL] %-34s frame %d: decode failed (%s)\n", name, f, why);
            ret = 1;
            goto done;
        }

        /* The parser must have seen the exact same geometry. */
        if (dec.nb != enc.nsubbands || dec.nblocks != enc.nblocks ||
            dec.nch != enc.channels || dec.channel_mode != cfg->channel_mode ||
            dec.bitpool != cfg->bitpool || dec.allocation != cfg->allocation ||
            dec.sampling_freq != cfg->sampling_freq) {
            printf("[FAIL] %-34s frame %d: header geometry mismatch\n", name, f);
            ret = 1;
            goto done;
        }

        if (getenv("SBC_DEBUG") != NULL && f == 2) {
            int sb;
            int c;

            for (c = 0; c < enc.channels; c++) {
                printf("  dbg frame2 ch%d sf idx:", c);
                for (sb = 0; sb < enc.nsubbands; sb++) {
                    printf(" %u/%u", enc.sf_index[c][sb], dec.sf_idx[c][sb]);
                }
                printf("\n  dbg frame2 ch%d bits enc:", c);
                for (sb = 0; sb < enc.nsubbands; sb++) {
                    printf(" %u", enc.bits[c][sb]);
                }
                printf("\n  dbg frame2 ch%d bits dec:", c);
                for (sb = 0; sb < enc.nsubbands; sb++) {
                    printf(" %u", dec.bits[c][sb]);
                }
                printf("\n  dbg frame2 ch%d blk0 sb enc:", c);
                for (sb = 0; sb < enc.nsubbands; sb++) {
                    printf(" %.1f", enc.sb[c][sb][0]);
                }
                printf("\n  dbg frame2 ch%d blk0 sb dec:", c);
                for (sb = 0; sb < enc.nsubbands; sb++) {
                    printf(" %.1f", dec.sb_sample[0][c][sb]);
                }
                printf("\n");
            }
        }
    }

    /* Align: y[k] ~ gain * x[k - best_d].  Every candidate delay uses the SAME
     * sample range, otherwise shorter delays accumulate more terms and win the
     * raw cross-product regardless of fit. */
    max_d = (int)(4 * ns_per_frame);
    if (max_d > (int)(total_samples / 3)) {
        max_d = (int)(total_samples / 3);
    }
    {
        size_t k_end = total_samples - ns_per_frame - (size_t)max_d;
        size_t k;

        for (i = 0; (int)i <= max_d; i++) {
            double acc = 0.0;
            for (k = 2 * ns_per_frame; k < k_end; k++) {
                double x = (double)pcm_in[k * (size_t)enc.channels];
                double y = (double)pcm_out[(k + i) * (size_t)enc.channels];
                acc += x * y;
            }
            if (fabs(acc) > fabs(best_xy)) {
                best_xy = acc;
                best_d = (int)i;
            }
        }

        for (k = 2 * ns_per_frame; k < k_end; k++) {
            double x = (double)pcm_in[k * (size_t)enc.channels];
            double y = (double)pcm_out[(k + (size_t)best_d) * (size_t)enc.channels];
            sxx += x * x;
            sxy += x * y;
            syy += y * y;
        }
    }

    if (sxx <= 0.0) {
        printf("[FAIL] %-34s empty test signal\n", name);
        ret = 1;
        goto done;
    }

    gain = sxy / sxx;
    noise = syy - 2.0 * gain * sxy + gain * gain * sxx;
    signal = gain * gain * sxx;

    if (noise < 1e-9) {
        noise = 1e-9;
    }
    snr_db = 10.0 * log10(signal / noise);

    printf("%-34s flen=%3u  delay=%3d  gain=%.4f  SNR=%5.1f dB  %s\n",
           name, (unsigned)flen, best_d, gain, snr_db,
           (fabs(gain - 1.0) < 0.02 && snr_db > 20.0) ? "ok" : "CHECK");

    if (fabs(gain - 1.0) >= 0.02 || snr_db <= 20.0) {
        size_t k;
        double px = 0.0;
        double py = 0.0;
        int clipped = 0;

        for (k = 0; k < total_samples; k++) {
            double x = fabs((double)pcm_in[k * (size_t)enc.channels]);
            double y = fabs((double)pcm_out[k * (size_t)enc.channels]);
            if (x > px) { px = x; }
            if (y > py) { py = y; }
            if (pcm_out[k * (size_t)enc.channels] >= 32767 ||
                pcm_out[k * (size_t)enc.channels] <= -32768) {
                clipped++;
            }
        }
        printf("       peak in=%.0f out=%.0f  clipped=%d/%u\n",
               px, py, clipped, (unsigned)total_samples);
        printf("       x[%u..]:", (unsigned)(2 * ns_per_frame));
        for (k = 2 * ns_per_frame; k < 2 * ns_per_frame + 10; k++) {
            printf(" %d", pcm_in[k * (size_t)enc.channels]);
        }
        printf("\n       y[..]:  ");
        for (k = 2 * ns_per_frame; k < 2 * ns_per_frame + 10; k++) {
            printf(" %d", pcm_out[(k + (size_t)best_d) * (size_t)enc.channels]);
        }
        printf("\n");

        /* Where is the energy actually correlated?  Print the normalised
         * correlation at a spread of candidate delays. */
        {
            static const int cand[] = { 0, 1, 2, 3, 4, 8, 16, 32, 36, 37, 38,
                                        64, 72, 73, 74, 80, 96 };
            size_t c;
            for (c = 0; c < sizeof(cand) / sizeof(cand[0]); c++) {
                int d = cand[c];
                double xy = 0.0;
                double xx = 0.0;
                double yy = 0.0;
                if ((size_t)d >= total_samples / 3) {
                    continue;
                }
                for (k = 2 * ns_per_frame; k + (size_t)d < total_samples - ns_per_frame; k++) {
                    double xv = (double)pcm_in[k * (size_t)enc.channels];
                    double yv = (double)pcm_out[(k + (size_t)d) * (size_t)enc.channels];
                    xy += xv * yv;
                    xx += xv * xv;
                    yy += yv * yv;
                }
                printf("       corr[%3d] = %+.4f\n", d,
                       (xx > 0.0 && yy > 0.0) ? xy / sqrt(xx * yy) : 0.0);
            }
        }
    }

    if (fabs(gain - 1.0) >= 0.02) {
        printf("  ^ gain deviates from 1: the filterbank pair or the scaling is wrong\n");
        ret = 1;
    }
    if (snr_db <= 20.0) {
        printf("  ^ SNR below 20 dB: frame layout, allocation or tables disagree\n");
        ret = 1;
    }

done:
    free(pcm_in);
    free(pcm_out);
    (void)ch;
    return ret;
}

/*=============================================================================
 * Focused checks
 *===========================================================================*/

/* The scale factor values are defined by 12.6.2 as pow(2, idx+1). */
static int test_scale_factor_table(void)
{
    int i;

    for (i = 0; i < 16; i++) {
        int32_t expect = (int32_t)1 << (i + 1);
        if (sbc_scale_factor_table[i] != expect) {
            printf("[FAIL] scale factor table[%d] = %ld, expected %ld\n",
                   i, (long)sbc_scale_factor_table[i], (long)expect);
            return 1;
        }
    }
    printf("[ok]   scale factor table = 2^(idx+1), 2..65536\n");
    return 0;
}

/* CRC-8 regression vectors (12.6.1.1, Figure 12.2).
 *
 * The eight-zero-bit vector this test used to carry cannot distinguish the
 * two readings of the circuit - a zero data bit feeds the same taps either
 * way - which is why the wrong form stayed green.  The vectors below contain
 * 1 bits and whole header + scale-factor fields.
 *
 *   B9 34 DC BA 9A AA DC BA 9A AA -> 0x94   captured test-tone frame: b1, bitpool 52,
 *                                           scale factors D C B A 9 A A A on both channels
 *   B9 34 A1 00 00 00 A1 00 00 00 -> 0x73   captured music frame (same fields)
 *   B1 13 B7 64 44 34             -> 0x4E   frame produced by a third-party encoder,
 *                                           the CRC it carries
 *   01 -> 0xA6, 00 -> 0xBB                  minimal distinguishing vectors
 *
 * The first two expected values were established with an independent decoder
 * (it accepts those frames only with these CRC bytes); the third is the value
 * a third-party encoder computes for its own frame; all five follow from the
 * Figure 12.2 circuit.  See docs/code-review-2026-12-20.md R1 for provenance.
 */
static unsigned test_crc_bytes(unsigned crc, const uint8_t *data, size_t len)
{
    size_t i;
    int bit;

    for (i = 0; i < len; i++) {
        for (bit = 7; bit >= 0; bit--) {
            crc = test_crc_bit((uint8_t)crc, (unsigned)((data[i] >> bit) & 1u));
        }
    }
    return crc;
}

static int test_crc_vector(void)
{
    static const uint8_t kTone[] = {
        0xB9, 0x34, 0xDC, 0xBA, 0x9A, 0xAA, 0xDC, 0xBA, 0x9A, 0xAA
    };
    static const uint8_t kMusic[] = {
        0xB9, 0x34, 0xA1, 0x00, 0x00, 0x00, 0xA1, 0x00, 0x00, 0x00
    };
    static const uint8_t kThirdParty[] = {
        0xB1, 0x13, 0xB7, 0x64, 0x44, 0x34
    };
    static const uint8_t kOne[] = { 0x01 };
    static const uint8_t kZero[] = { 0x00 };
    static const struct {
        const uint8_t *bytes;
        size_t         len;
        unsigned       expect;
        const char    *what;
    } vectors[] = {
        { kTone,       sizeof(kTone),       0x94u, "captured test-tone frame" },
        { kMusic,      sizeof(kMusic),      0x73u, "captured music frame" },
        { kThirdParty, sizeof(kThirdParty), 0x4Eu, "third-party encoder frame" },
        { kOne,        sizeof(kOne),        0xA6u, "single 1 bit" },
        { kZero,       sizeof(kZero),       0xBBu, "eight zero bits" }
    };
    size_t i;

    for (i = 0; i < sizeof(vectors) / sizeof(vectors[0]); i++) {
        unsigned got = test_crc_bytes(0x0Fu, vectors[i].bytes, vectors[i].len);
        if (got != vectors[i].expect) {
            printf("[FAIL] CRC vector (%s): got 0x%02X, expected 0x%02X\n",
                   vectors[i].what, got, vectors[i].expect);
            return 1;
        }
    }
    printf("[ok]   CRC-8 vectors (Figure 12.2 circuit) = 94 / 73 / 4E / A6 / BB\n");
    return 0;
}

/* Header field packing (Table 12.12): syncword, then 2+2+2+1+1 bits, bitpool,
 * crc.  Check the two hand-computable bytes for a classic configuration:
 *   44.1 kHz (10), 16 blocks (11), JOINT_STEREO (11), LOUDNESS (0), 8 subbands (1)
 *   b1 = 10 11 11 0 1 = 0xBD, b2 = bitpool.
 * Also verify the frame length against 12.9 computed independently. */
static int test_header_literals(void)
{
    sbc_config_t cfg;
    sbc_encoder_t enc;
    uint8_t hdr[SBC_HDR_LEN];
    unsigned expect_len;

    memset(&cfg, 0, sizeof(cfg));
    cfg.sampling_freq = SBC_SF_44100;
    cfg.channel_mode  = SBC_CM_JOINT_STEREO;
    cfg.block_length  = SBC_BLOCKS_16;
    cfg.subbands      = SBC_SUBBANDS_8;
    cfg.allocation    = SBC_ALLOC_LOUDNESS;
    cfg.bitpool       = 53;

    if (sbc_init(&enc, &cfg) != 0) {
        printf("[FAIL] header test: sbc_init rejected the classic config\n");
        return 1;
    }
    if (sbc_pack_header(&enc, hdr, sizeof(hdr)) != SBC_HDR_LEN) {
        printf("[FAIL] header test: sbc_pack_header failed\n");
        return 1;
    }
    if (hdr[0] != 0x9C || hdr[1] != 0xBD || hdr[2] != 53) {
        printf("[FAIL] header bytes %02X %02X %02X, expected 9C BD 35\n",
               hdr[0], hdr[1], hdr[2]);
        return 1;
    }

    /* 12.9: 4 + (4*8*2)/8 + (1*8 + 16*53)/8 = 4 + 8 + 107 = 119 */
    expect_len = 4u + (4u * 8u * 2u) / 8u + (1u * 8u + 16u * 53u) / 8u;
    if (sbc_frame_len(&enc) != (size_t)expect_len || expect_len != 119u) {
        printf("[FAIL] frame length %u, expected 119\n", (unsigned)sbc_frame_len(&enc));
        return 1;
    }

    /* bit_rate = 8 * 119 * 44100 / (8 * 16) = 328 016 bit/s -> 328 kb/s */
    if (sbc_bit_rate_kbps(&enc) != 328u) {
        printf("[FAIL] bit rate %u kb/s, expected 328\n", sbc_bit_rate_kbps(&enc));
        return 1;
    }

    printf("[ok]   header literals 9C BD 35, frame length 119 bytes (328 kbps)\n");
    return 0;
}

int main(void)
{
    sbc_config_t cfg;
    int failures = 0;

    printf("SBC encoder round-trip test (decoder written from A2DP 1.3.2 App. B)\n");
    printf("--------------------------------------------------------------------\n");

    failures += test_scale_factor_table();
    failures += test_crc_vector();
    failures += test_header_literals();

    printf("--------------------------------------------------------------------\n");

    /* Classic A2DP "High Quality"-ish joint stereo, 328 kbps. */
    memset(&cfg, 0, sizeof(cfg));
    cfg.sampling_freq = SBC_SF_44100;
    cfg.channel_mode  = SBC_CM_JOINT_STEREO;
    cfg.block_length  = SBC_BLOCKS_16;
    cfg.subbands      = SBC_SUBBANDS_8;
    cfg.allocation    = SBC_ALLOC_LOUDNESS;
    cfg.bitpool       = 53;
    failures += run_config("joint 44.1k 16blk 8sb bp53", &cfg);

    /* High bitpool: if the tables were wrong, this is where it shows most
     * clearly, because quantization noise is minimal. */
    cfg.bitpool = 200;
    failures += run_config("joint 44.1k 16blk 8sb bp200", &cfg);

    /* Plain stereo, SNR allocation. */
    cfg.channel_mode = SBC_CM_STEREO;
    cfg.sampling_freq = SBC_SF_48000;
    cfg.allocation = SBC_ALLOC_SNR;
    cfg.bitpool = 250;
    failures += run_config("stereo 48k 16blk 8sb bp250 SNR", &cfg);

    /* Mono, 8 subbands. */
    cfg.channel_mode = SBC_CM_MONO;
    cfg.sampling_freq = SBC_SF_32000;
    cfg.block_length = SBC_BLOCKS_12;
    cfg.allocation = SBC_ALLOC_LOUDNESS;
    cfg.bitpool = 80;
    failures += run_config("mono 32k 12blk 8sb bp80", &cfg);

    /* Dual channel, 4 subbands. */
    cfg.channel_mode = SBC_CM_DUAL_CHANNEL;
    cfg.sampling_freq = SBC_SF_16000;
    cfg.block_length = SBC_BLOCKS_8;
    cfg.subbands = SBC_SUBBANDS_4;
    cfg.allocation = SBC_ALLOC_SNR;
    cfg.bitpool = 40;
    failures += run_config("dual 16k 8blk 4sb bp40 SNR", &cfg);

    /* Joint stereo, 4 subbands, odd bitpool (allowed: the frame still lands on
     * a byte boundary: 32+32+4+4*31 = 192 bits). */
    cfg.channel_mode = SBC_CM_JOINT_STEREO;
    cfg.sampling_freq = SBC_SF_44100;
    cfg.block_length = SBC_BLOCKS_4;
    cfg.allocation = SBC_ALLOC_LOUDNESS;
    cfg.bitpool = 31;
    failures += run_config("joint 44.1k 4blk 4sb bp31", &cfg);

    printf("--------------------------------------------------------------------\n");
    if (failures != 0) {
        printf("%d CHECK(S) FAILED\n", failures);
        return 1;
    }
    printf("all round-trip checks passed\n");
    return 0;
}
