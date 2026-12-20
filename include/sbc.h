/*=============================================================================
 * sbc.h — SBC (Subband Coding) encoder interface
 *
 * Clean-room implementation from the public A2DP specification, Annex B
 * ("SBC codec specific information") and the SBC frame format it defines.
 *
 * WHY THIS FILE IS SPLIT FROM THE IMPLEMENTATION
 *
 * An SBC encoder has three parts:
 *
 *   1. Frame header packing and frame-length arithmetic  — pure bit
 *      twiddling, fully determined by the published frame layout.
 *   2. The analysis filterbank — a 10·M-tap polyphase decomposition (40 taps
 *      at four subbands, 80 at eight) driven by a fixed prototype filter
 *      coefficient table.  That table is *data* in the spec (Annex B), not a
 *      formula.
 *   3. Scale factors, bit allocation and quantization — driven by the spec's
 *      allocation offset table and two quantization formulas.
 *
 * All three are implemented: the filterbank in sbc_encoder.c, the data tables
 * (prototypes 12.23/12.24, offsets 12.21/12.22, scale factors 12.6.2) in
 * sbc_tables.c, transcribed from the specification and exercised by the
 * independent decoder in test/sbc_test.c.
 *
 * Fabricating those tables from memory would produce an encoder that runs,
 * emits plausible-looking frames, and decodes to noise — a silent failure.
 * Do not "fill them in" from a guess, from another project's source, or from
 * a reverse engineered binary; transcribe them from the specification.  (The
 * tables are transcribed and verified now; the rule stays because the next
 * table added — LDAC's abr tables, say — starts from the same position.)
 *===========================================================================*/

#ifndef EAD_SBC_H
#define EAD_SBC_H

#include <stdint.h>
#include <stddef.h>

/*-----------------------------------------------------------------------------
 * Frame geometry limits
 *---------------------------------------------------------------------------*/

#define SBC_MAX_BLOCKS         16
#define SBC_MAX_SUBBANDS        8
#define SBC_MAX_CHANNELS        2
#define SBC_HDR_LEN             4
#define SBC_SYNCWORD            0x9C

/*-----------------------------------------------------------------------------
 * Frame header field encodings
 *
 * Note these are the *frame* encodings.  They happen to match the values used
 * in the AVDTP capability element for every field, but they are conceptually
 * distinct — a capability advertises a bitmask of what a device accepts, a
 * frame header states what this frame actually is.  Keep them separate so a
 * future divergence does not silently alias.
 *---------------------------------------------------------------------------*/

#define SBC_SF_16000            0
#define SBC_SF_32000            1
#define SBC_SF_44100            2
#define SBC_SF_48000            3

#define SBC_BLOCKS_4            0
#define SBC_BLOCKS_8            1
#define SBC_BLOCKS_12           2
#define SBC_BLOCKS_16           3

#define SBC_CM_MONO             0
#define SBC_CM_DUAL_CHANNEL     1
#define SBC_CM_STEREO           2
#define SBC_CM_JOINT_STEREO     3

#define SBC_ALLOC_LOUDNESS      0
#define SBC_ALLOC_SNR           1

#define SBC_SUBBANDS_4          0
#define SBC_SUBBANDS_8          1

/*-----------------------------------------------------------------------------
 * Spec data — DEFINED IN sbc_tables.c
 *
 * The tables live in sbc_tables.c and are transcribed from A2DP Appendix B
 * (scale factors per 12.6.2; prototypes Tables 12.23/12.24; loudness offsets
 * Tables 12.21/12.22).  They are the only data that did not come from code we
 * wrote; see that file's header for the provenance rule.
 *---------------------------------------------------------------------------*/

/* Scale factors: 16 entries, indexed by the 4-bit scale factor field in the
 * bitstream.  A subband's scale factor index is the smallest index whose
 * table entry exceeds the maximum absolute sample in that subband. */
extern const int32_t sbc_scale_factor_table[16];

/* Polyphase filter prototypes — A2DP Appendix B, Tables 12.23 / 12.24.
 * The specification defines one prototype per subband count: 40 taps for four
 * subbands (Proto_4_40), 80 for eight (Proto_8_80), printed row-wise.  The
 * windowing steps that consume them apply their own scaling (-4 for four
 * subbands, -8 for eight; Appendix B 12.6.3). */
#define SBC_PROTO_LEN_4     40
#define SBC_PROTO_LEN_8     80
#define SBC_PROTO_LEN_MAX   SBC_PROTO_LEN_8
extern const double sbc_proto_4_40[SBC_PROTO_LEN_4];
extern const double sbc_proto_8_80[SBC_PROTO_LEN_8];

/* Bit-allocation offsets — A2DP Appendix B, Tables 12.21 / 12.22.
 * Indexed [subband][sampling frequency (SBC_SF_*)].  A negative offset raises
 * that subband's allocation priority; the table depends on the subband count,
 * hence two tables. */
extern const int8_t sbc_offset4[4][4];
extern const int8_t sbc_offset8[8][4];

/*-----------------------------------------------------------------------------
 * Encoder configuration
 *
 * The first five fields are exactly what gets negotiated in
 * SET_CONFIGURATION, so an avdtp_sbc_caps_t chosen during negotiation maps
 * one-for-one onto this struct.
 *---------------------------------------------------------------------------*/

typedef struct {
    uint8_t sampling_freq;   /* SBC_SF_*  */
    uint8_t channel_mode;    /* SBC_CM_*  */
    uint8_t block_length;    /* SBC_BLOCKS_* */
    uint8_t subbands;        /* SBC_SUBBANDS_* */
    uint8_t allocation;      /* SBC_ALLOC_* */
    uint8_t bitpool;         /* the negotiated bitpool for this stream */
} sbc_config_t;

/* Safe upper bound on one SBC frame, used to size the scratch buffer.
 * Deliberately generous: the dominant term is the audio data, and the fixed
 * terms (header, scale factors, padding) are over-counted rather than
 * computed exactly, because an under-sized buffer here is a kernel pool
 * overflow. */
#define SBC_MAX_FRAME_BYTES \
    (SBC_HDR_LEN + 16 + (((SBC_MAX_BLOCKS * SBC_MAX_CHANNELS * 255) + 7) / 8) + 1)

/*-----------------------------------------------------------------------------
 * Encoder context
 *
 * Deliberately plain-old-data with no dynamic allocation: this runs in kernel
 * mode, where the codec state must be pool-allocated by the caller and the
 * struct must not grow pointer members that need a destructor.
 *---------------------------------------------------------------------------*/

typedef struct {
    sbc_config_t cfg;

    /* Derived, filled by sbc_init. */
    uint8_t  channels;        /* 1 or 2 */
    uint8_t  nsubbands;       /* 4 or 8 */
    uint8_t  nblocks;         /* 4, 8, 12 or 16 */
    uint16_t nsamples;        /* nblocks * nsubbands, per channel */

    /* Analysis filterbank history: the previous nsamples input samples per
     * channel, needed to overlap-successive blocks. */
    int32_t  x[2][SBC_MAX_BLOCKS * SBC_MAX_SUBBANDS];

    /* Scale factor indices for the current frame, per subband per channel. */
    uint8_t  sf_index[SBC_MAX_CHANNELS][SBC_MAX_SUBBANDS];

    /* Joint-stereo decision for the current frame (JOINT_STEREO only): 1 if
     * the subband is transmitted as sum/difference, else 0. */
    uint8_t  join[SBC_MAX_SUBBANDS];

    /* Subband samples for the current frame, before quantization.  These are
     * the analysis filterbank's floating-point output (Appendix B 12.7.1). */
    double   sb[SBC_MAX_CHANNELS][SBC_MAX_SUBBANDS][SBC_MAX_BLOCKS];

    /* Bits assigned per subband per channel by the allocation step. */
    uint8_t  bits[SBC_MAX_CHANNELS][SBC_MAX_SUBBANDS];

    /* Frame scratch buffer. */
    uint8_t  frame[SBC_MAX_FRAME_BYTES];

    /* Running CRC-8 state for the frame header. */
    uint8_t  crc;
} sbc_encoder_t;

/*-----------------------------------------------------------------------------
 * API
 *---------------------------------------------------------------------------*/

/* Validate a config and derive the encoder's internal geometry.
 * Returns 0 on success, negative on an invalid combination. */
int sbc_init(sbc_encoder_t *enc, const sbc_config_t *cfg);

/* Byte length of one frame for this config, per the frame-length formula.
 * Returns 0 if the config is invalid or the length would overflow. */
size_t sbc_frame_len(const sbc_encoder_t *enc);

/* Stream bit rate in kb/s, per 12.9:
 *   bit_rate = 8 * frame_length * fs / (nrof_subbands * nrof_blocks)
 * A2DP 4.3.2 caps this at 320 kb/s for MONO and 512 kb/s for the two-channel
 * modes; a configuration that exceeds its cap must not be negotiated. */
unsigned sbc_bit_rate_kbps(const sbc_encoder_t *enc);

/* Encode one frame.
 *
 * pcm is interleaved signed 16-bit, nsamples frames per channel — i.e. the
 * caller must supply exactly enc->nsamples * enc->channels samples.
 *
 * Returns the number of bytes written to enc->frame, or negative on error.
 * On success the frame is complete and CRC-terminated, ready to hand to the
 * AVDTP media transport. */
int sbc_encode_frame(sbc_encoder_t *enc, const int16_t *pcm, size_t pcm_samples);

/*-----------------------------------------------------------------------------
 * Internals exposed for testability
 *
 * These are the pieces that can be unit-tested without the filter table, which
 * is what makes it possible to verify the bit-packing half of the encoder on a
 * machine that cannot yet link the filterbank.
 *---------------------------------------------------------------------------*/

/* Pack a frame header into out (>= SBC_HDR_LEN bytes). Returns bytes written. */
int sbc_pack_header(const sbc_encoder_t *enc, uint8_t *out, size_t out_len);

/* Choose scale factor indices from per-subband magnitudes (max absolute
 * sample of a subband).  Exposed because it is pure and depends only on
 * sbc_scale_factor_table. */
int sbc_choose_scale_factors(const double *magnitudes, uint8_t nsubbands,
                             uint8_t *sf_index_out);

#endif /* EAD_SBC_H */
