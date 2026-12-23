/*=============================================================================
 * avdtp.h — AVDTP (Audio/Video Distribution Transport Protocol) signaling
 *
 * Clean-room implementation from the public Bluetooth SIG specification
 * "Audio/Video Distribution Transport Protocol 1.3" (AVDTP 1.3).
 *
 * AVDTP runs over L2CAP (PSM 0x0019) and carries the signaling that
 * negotiates which codec a stream will use.  That negotiation is the whole
 * reason this driver exists: Windows' in-box stack offers SBC only, and the
 * codec is chosen here.
 *
 * VERIFICATION STATUS
 *   Byte-level layouts marked [V] were confirmed against the spec text and,
 *   where possible, against Microsoft's shipping artifacts.  [V?] would mark a
 *   layout that still MUST be checked against the cited spec section before
 *   being trusted — there are currently none.  The last three (LOSC, the
 *   service-category octet, the DISCOVER SEP record) were settled against
 *   AVDTP 1.3 and are guarded by byte-literal vectors in
 *   test/avdtp_ldac_test.c; keep new layouts on that same diet.
 *===========================================================================*/

#ifndef EAD_AVDTP_H
#define EAD_AVDTP_H

#include <stdint.h>
#include <stddef.h>

/* This header is included from both C (avdtp.c, the user-mode tests) and C++
 * (the kernel session in driver/A2dpSession.cpp).  avdtp.c compiles as C, so
 * its symbols have C linkage; without this guard the C++ callers would look
 * for mangled names and fail to link. */
#ifdef __cplusplus
extern "C" {
#endif

/*-----------------------------------------------------------------------------
 * Constants
 *---------------------------------------------------------------------------*/

/* L2CAP protocol/service multiplexer for AVDTP signaling. */
#define AVDTP_PSM                       0x0019

/* AVDTP version 1.3 (upper nibble major = 1, lower nibble minor = 3). */
#define AVDTP_VERSION_1_3               0x13

/* Signal message header size, octets. [V] AVDTP 1.3 §8.2 */
#define AVDTP_HDR_LEN                   2

/* Signal identifier occupies the upper 6 bits of octet 1. [V] §8.2 */
#define AVDTP_SIGID_MASK                0x3Fu

/* Transaction label: upper nibble of octet 0. [V] §8.2 */
#define AVDTP_TL_SHIFT                  4
#define AVDTP_TL_MASK                   0x0Fu

/* Packet type: bits 3-2 of octet 0. [V] §8.2 */
#define AVDTP_PKT_SHIFT                 2
#define AVDTP_PKT_MASK                  0x03u

/* Message type: bits 1-0 of octet 0. [V] §8.2 */
#define AVDTP_MSG_MASK                  0x03u

/*-----------------------------------------------------------------------------
 * Packet type (octet 0, bits 3-2) [V]
 *---------------------------------------------------------------------------*/
typedef enum {
    AVDTP_PKT_SINGLE        = 0x00,
    AVDTP_PKT_START         = 0x01,
    AVDTP_PKT_CONTINUE      = 0x02,
    AVDTP_PKT_END           = 0x03
} avdtp_pkt_type_t;

/*-----------------------------------------------------------------------------
 * Message type (octet 0, bits 1-0) [V]
 *---------------------------------------------------------------------------*/
typedef enum {
    AVDTP_MSG_COMMAND         = 0x00,
    AVDTP_MSG_GENERAL_REJECT  = 0x01,
    AVDTP_MSG_RESPONSE_ACCEPT = 0x02,
    AVDTP_MSG_RESPONSE_REJECT = 0x03
} avdtp_msg_type_t;

/*-----------------------------------------------------------------------------
 * Signal identifiers (octet 1, bits 7-2) [V]
 *---------------------------------------------------------------------------*/
typedef enum {
    AVDTP_SIG_DISCOVER            = 0x01,
    AVDTP_SIG_GET_CAPABILITIES    = 0x02,
    AVDTP_SIG_SET_CONFIGURATION   = 0x03,
    AVDTP_SIG_GET_CONFIGURATION   = 0x04,
    AVDTP_SIG_RECONFIGURE         = 0x05,
    AVDTP_SIG_OPEN                = 0x06,
    AVDTP_SIG_START               = 0x07,
    AVDTP_SIG_CLOSE               = 0x08,
    AVDTP_SIG_SUSPEND             = 0x09,
    AVDTP_SIG_ABORT               = 0x0A,
    AVDTP_SIG_SECURITY_CONTROL    = 0x0B,
    AVDTP_SIG_GET_ALL_CAPABILITIES= 0x0C,
    AVDTP_SIG_DELAY_REPORT        = 0x0D
} avdtp_signal_id_t;

/*-----------------------------------------------------------------------------
 * Service categories (capability elements) [V]
 *
 * SET_CONFIGURATION may contain Media Transport, Reporting, Recovery,
 * Content Protection, Header Compression, Multiplexing, Media Codec and
 * Delay Reporting elements.  Only Media Codec and Content Protection matter
 * for a basic source.
 *---------------------------------------------------------------------------*/
typedef enum {
    AVDTP_CAT_MEDIA_TRANSPORT     = 0x01,
    AVDTP_CAT_REPORTING           = 0x02,
    AVDTP_CAT_RECOVERY            = 0x03,
    AVDTP_CAT_CONTENT_PROTECTION  = 0x04,
    AVDTP_CAT_HEADER_COMPRESSION  = 0x05,
    AVDTP_CAT_MULTIPLEXING        = 0x06,
    AVDTP_CAT_MEDIA_CODEC         = 0x07,
    AVDTP_CAT_DELAY_REPORTING     = 0x08
} avdtp_service_category_t;

/*-----------------------------------------------------------------------------
 * Media type and SEP type  [V] §8.6 (discover) / §8.21 (SEP info)
 *---------------------------------------------------------------------------*/
typedef enum {
    AVDTP_MEDIA_TYPE_AUDIO        = 0x00,
    AVDTP_MEDIA_TYPE_VIDEO        = 0x01,
    AVDTP_MEDIA_TYPE_MULTIMEDIA   = 0x02
} avdtp_media_type_t;

/* SEP type is reported from the *remote* device's point of view.
 * A headset therefore reports AVDTP_SEP_SNK. */
typedef enum {
    AVDTP_SEP_SRC                 = 0x00,
    AVDTP_SEP_SNK                 = 0x01
} avdtp_sep_type_t;

/*-----------------------------------------------------------------------------
 * Stream endpoints
 *---------------------------------------------------------------------------*/

#define AVDTP_MAX_SEIDS                 62

typedef struct {
    uint8_t              seid;
    avdtp_media_type_t   media_type;
    avdtp_sep_type_t     sep_type;   /* SRC or SNK, as reported by remote */
    uint8_t              in_use;     /* 1 = SEP currently streaming */
} avdtp_sep_info_t;

typedef struct {
    uint8_t           count;
    avdtp_sep_info_t  seps[AVDTP_MAX_SEIDS];
} avdtp_discover_result_t;

/*-----------------------------------------------------------------------------
 * Codec capability elements
 *---------------------------------------------------------------------------*/

/* Media codec type as it appears inside the Media Codec capability element.
 * Values below 0x80 are the A2DP profile's standard codecs; 0xFF introduces a
 * vendor-specific codec (aptX, LDAC, LHDC ...).  [V] */
typedef enum {
    AVDTP_CODEC_SBC  = 0x00,
    AVDTP_CODEC_MPEG = 0x01,
    AVDTP_CODEC_AAC  = 0x02,
    AVDTP_CODEC_ATRAC = 0x04,
    AVDTP_CODEC_VENDOR = 0xFF
} avdtp_codec_type_t;

/* SBC capability, 4 octets — the SBC Codec Specific Information Elements.
 * [V] A2DP 1.3.2 §4.3.2, Figure 4.1 and Tables 4.2-4.6
 *
 *   octet 0: Sampling Frequency (4) | Channel Mode (4)
 *   octet 1: Block Length (4) | Subbands (2) | Allocation Method (2)
 *   octet 2: Minimum Bitpool Value    (8 bits, UiMsbf, 2..250)
 *   octet 3: Maximum Bitpool Value
 *
 * Each field is a single-bit mask placed in its bit positions; the wire octet
 * is the OR of the selected masks.  In a capability response one or more bits
 * may be set per field; in a SET_CONFIGURATION only one bit may be set.
 * [V] Figure 4.1 note, §4.3.2.6
 *
 * These are NOT the 0..3 frame-header codes of the SBC bitstream, which the
 * encoder uses internally.  An early version of this header reused those codes
 * as if they were masks; every value but 44100 then encoded the wrong bit
 * (48000 became "44100+48000", 16000 became "no frequency").  The byte-literal
 * vectors in test/avdtp_ldac_test.c now guard these.
 */
#define AVDTP_SBC_CAP_LEN               4

/* Table 4.2: Octet0; b7 = 16000 Hz, b6 = 32000, b5 = 44100, b4 = 48000 */
#define AVDTP_SBC_SF_16000              0x08
#define AVDTP_SBC_SF_32000              0x04
#define AVDTP_SBC_SF_44100              0x02
#define AVDTP_SBC_SF_48000              0x01
#define AVDTP_SBC_SF_MASK               0x0F

/* Table 4.3: Octet0; b3 = MONO, b2 = DUAL CHANNEL, b1 = STEREO, b0 = JOINT STEREO */
#define AVDTP_SBC_CM_MONO               0x08
#define AVDTP_SBC_CM_DUAL_CHANNEL       0x04
#define AVDTP_SBC_CM_STEREO             0x02
#define AVDTP_SBC_CM_JOINT_STEREO       0x01
#define AVDTP_SBC_CM_MASK               0x0F

/* Table 4.4: Octet1; b7 = 4, b6 = 8, b5 = 12, b4 = 16 */
#define AVDTP_SBC_BL_4                  0x08
#define AVDTP_SBC_BL_8                  0x04
#define AVDTP_SBC_BL_12                 0x02
#define AVDTP_SBC_BL_16                 0x01
#define AVDTP_SBC_BL_MASK               0x0F

/* Table 4.5: Octet1; b3 = 4 subbands, b2 = 8 subbands */
#define AVDTP_SBC_SUBBANDS_4            0x02
#define AVDTP_SBC_SUBBANDS_8            0x01
#define AVDTP_SBC_SUBBANDS_MASK         0x03

/* Table 4.6: Octet1; b1 = SNR, b0 = Loudness */
#define AVDTP_SBC_ALLOC_SNR             0x02
#define AVDTP_SBC_ALLOC_LOUDNESS        0x01
#define AVDTP_SBC_ALLOC_MASK            0x03

typedef struct {
    uint8_t sampling_freq;    /* AVDTP_SBC_SF_* */
    uint8_t channel_mode;     /* AVDTP_SBC_CM_* */
    uint8_t block_length;     /* AVDTP_SBC_BL_* */
    uint8_t subbands;         /* AVDTP_SBC_SUBBANDS_* */
    uint8_t allocation;       /* AVDTP_SBC_ALLOC_* */
    uint8_t min_bitpool;
    uint8_t max_bitpool;
} avdtp_sbc_caps_t;

/* Vendor capability header, counting from AFTER the media codec type octet:
 * Vendor ID (4) + Codec ID (2) = 6 octets. [V] A2DP 1.4 §4.7.2.1 / §4.7.2.2 */
#define AVDTP_VENDOR_HDR_LEN            (4u + 2u)

/* Media Codec capability element, the two octets between LOSC and the
 * codec-specific information elements. [V] AVDTP 1.3 §8.21.5, Table 8.52
 *
 *   octet 2: Media Type (4) | RFA (4)   (audio = 0x00)
 *   octet 3: Media Codec Type
 *
 * LOSC covers everything following its own octet (§8.20.2: "only the length of
 * the service capability following this LOSC information element"), so it
 * counts these two octets too.  SBC: LOSC = 2 + 4 = 6 — identical to
 * Microsoft's CorrectLosc() = sizeof(A2DP_SBC_MEDIA_HEADER) - 2.  The first
 * implementation of the builder omitted the Media Type octet and wrote LOSC=5,
 * which a real headset rejects as BAD_PAYLOAD_FORMAT without pointing here. */
#define AVDTP_MC_HDR_LEN                2

/* Vendor-specific codec capability.  [V] A2DP 1.4 §4.7.2.1 / §4.7.2.2
 *
 * §4.7.2.1: the 32-bit Vendor ID has the Company ID in its LOWER 16 bits, the
 * UPPER 16 bits zero, and "The LSB of the Vendor ID shall be placed in
 * octet 0" — i.e. it is written LITTLE-ENDIAN.
 *
 * §4.7.2.2: the Vendor Specific Codec ID is a SEPARATE 16-bit field following
 * the Vendor ID, not packed into it.
 *
 * Numbering below starts after the element's Media Codec Type octet — the full
 * element is [Media Type|RFA][0xFF][these octets][value]; LOSC = 8 + value octets:
 *
 *   octet 0..3 : Vendor ID   little-endian u32; low half = Company ID, high half = 0
 *   octet 4..5 : Codec ID    little-endian u16, vendor administered
 *   octet 6..  : Vendor Specific Value
 *
 * Cross-checked against Sony's own documented LDAC bytes (ldacBT.h):
 *   2D 01 00 00 | AA 00 | <sampling bitmask> <channel mode bitmask>
 *   -> company 0x012D (Sony), codec 0x00AA
 * and against the L2HC example (CF 0C 00 00 + CA01), which follows the same
 * shape.
 *
 * The first implementation of this parser got it wrong twice over: it read the
 * Vendor ID big-endian AND packed (company << 16) | codec into the 4 bytes,
 * dropping the separate Codec ID field. For LDAC that produced company 0x2D01
 * and codec 0x0000 — structurally meaningless rather than merely imprecise.
 * The harness in test/avdtp_ldac_test.c caught it.
 *
 * This struct exists so a received capability can be identified.  The one
 * vendor codec this project negotiates is LDAC (Sony), whose encoder is the
 * vendored Apache-2.0 libldac; any other vendor codec is logged and skipped. */
typedef struct {
    uint32_t vendor_id;
    uint16_t company_id;      /* vendor_id & 0xFFFF */
    uint16_t codec_id;        /* the separate 2-octet Codec ID field */
    const uint8_t *payload;   /* vendor-defined, not interpreted */
    size_t   payload_len;
} avdtp_vendor_caps_t;

/* LDAC codec-specific information elements (Sony).  Layout from Sony's public
 * LDAC A2DP API header (ldacBT.h, LDACBT_SAMPLING_FREQ_* / LDACBT_CHANNEL_MODE_*):
 *
 *   octet 0: RFA(2) | Sampling Frequency(6)
 *   octet 1: RFA(5) | Channel Mode(3)
 *
 * Both are bitmasks in a GET_CAPABILITIES response and single bits in a
 * SET_CONFIGURATION command.  LOSC for the whole Media Codec element is
 * 2 (Media Type + Codec Type) + 6 (Vendor ID + Codec ID) + 2 = 10 octets. */
#define AVDTP_LDAC_CAP_LEN              2
#define AVDTP_LDAC_COMPANY_ID           0x012Du   /* Sony */
#define AVDTP_LDAC_CODEC_ID             0x00AAu

/* Octet 0: sampling frequency bitmask (b5..b0) */
#define AVDTP_LDAC_SF_44100             0x20
#define AVDTP_LDAC_SF_48000             0x10
#define AVDTP_LDAC_SF_88200             0x08
#define AVDTP_LDAC_SF_96000             0x04
#define AVDTP_LDAC_SF_176400            0x02
#define AVDTP_LDAC_SF_192000            0x01
#define AVDTP_LDAC_SF_MASK              0x3F

/* Octet 1: channel mode bitmask (b2..b0) */
#define AVDTP_LDAC_CM_MONO              0x04
#define AVDTP_LDAC_CM_DUAL_CHANNEL      0x02
#define AVDTP_LDAC_CM_STEREO            0x01
#define AVDTP_LDAC_CM_MASK              0x07

typedef struct {
    uint8_t sampling_freq;    /* AVDTP_LDAC_SF_* (decoded: mask, chosen: one bit) */
    uint8_t channel_mode;     /* AVDTP_LDAC_CM_* (decoded: mask, chosen: one bit) */
} avdtp_ldac_caps_t;

/* LHDC V5 codec-specific information elements (Savitech/HWA).
 *
 * Layout from PipeWire's public a2dp-codec-caps.h / a2dp-codec-lhdc.c
 * (MIT), used only as protocol fact reference.  The vendor capability
 * payload is five octets after the 6-octet Vendor ID + Codec ID header:
 *
 *   octet 0: sampling frequency bitmask (0x20/0x10/0x04/0x01 for
 *            44.1/48/96/192 kHz)
 *   octet 1: bitrate_and_depth:
 *              bits 7:6 minimum bitrate (0=64, 0x40=160, 0x80=256, 0xC0=400)
 *              bits 5:4 maximum bitrate (0=1000, 0x10=400, 0x20=500, 0x30=900)
 *              bits 2:0 depth (0x02=24-bit, 0x04=16-bit)
 *   octet 2: frame_len_and_version (0x10 = 5 ms, 0x01 = version 1)
 *   octet 3: features (0x40 = low-latency 10 ms interval)
 *   octet 4: reserved (0)
 *
 * LOSC for the whole Media Codec element is 2 (Media Type + Codec Type) +
 * 6 (Vendor ID + Codec ID) + 5 = 13 octets. */
#define AVDTP_LHDC_CAP_LEN              5
#define AVDTP_LHDC_VENDOR_ID            0x0000053Au
#define AVDTP_LHDC_COMPANY_ID           0x053Au
#define AVDTP_LHDC_CODEC_ID             0x4C35u

#define AVDTP_LHDC_SF_44100             0x20
#define AVDTP_LHDC_SF_48000             0x10
#define AVDTP_LHDC_SF_96000             0x04
#define AVDTP_LHDC_SF_192000            0x01
#define AVDTP_LHDC_SF_MASK              0x3F

#define AVDTP_LHDC_MIN_BITRATE_MASK     0xC0
#define AVDTP_LHDC_MIN_BITRATE_64K      0x00
#define AVDTP_LHDC_MIN_BITRATE_160K     0x40
#define AVDTP_LHDC_MIN_BITRATE_256K     0x80
#define AVDTP_LHDC_MIN_BITRATE_400K     0xC0

#define AVDTP_LHDC_MAX_BITRATE_MASK     0x30
#define AVDTP_LHDC_MAX_BITRATE_1000K    0x00
#define AVDTP_LHDC_MAX_BITRATE_400K     0x10
#define AVDTP_LHDC_MAX_BITRATE_500K     0x20
#define AVDTP_LHDC_MAX_BITRATE_900K     0x30

#define AVDTP_LHDC_DEPTH_MASK           0x07
#define AVDTP_LHDC_DEPTH_24             0x02
#define AVDTP_LHDC_DEPTH_16             0x04

#define AVDTP_LHDC_VERSION_1            0x01
#define AVDTP_LHDC_FRAME_LEN_5MS        0x10
#define AVDTP_LHDC_FRAME_CONFIG         (AVDTP_LHDC_FRAME_LEN_5MS | AVDTP_LHDC_VERSION_1)
#define AVDTP_LHDC_FEATURE_LL           0x40

typedef struct {
    uint8_t sampling_freq;      /* AVDTP_LHDC_SF_* (decoded: mask, chosen: one bit) */
    uint8_t bitrate_and_depth;  /* min/max bitrate codes + depth bit(s) */
    uint8_t frame_len_and_version;
    uint8_t features;
    uint8_t reserved;
} avdtp_lhdc_caps_t;

/* One decoded capability element. Only the two elements a source needs are
 * decoded into typed form; everything else is preserved raw. */
typedef struct {
    uint8_t                    category;   /* avdtp_service_category_t */
    const uint8_t             *raw;
    size_t                     raw_len;

    union {
        struct {
            uint8_t codec_type;            /* avdtp_codec_type_t */
            union {
                avdtp_sbc_caps_t    sbc;
                avdtp_vendor_caps_t vendor;
            } u;
            avdtp_ldac_caps_t ldac;        /* decoded when vendor == Sony LDAC */
            avdtp_lhdc_caps_t lhdc;        /* decoded when vendor == LHDC V5 */
        } media_codec;
        struct {
            uint16_t cp_type;              /* content protection type */
        } content_protection;
    } v;
} avdtp_capability_t;

#define AVDTP_MAX_CAPS                  16

typedef struct {
    uint8_t             count;
    avdtp_capability_t  caps[AVDTP_MAX_CAPS];
} avdtp_capabilities_t;

/*-----------------------------------------------------------------------------
 * Reject / error codes ([V] §8.20)
 *---------------------------------------------------------------------------*/
typedef enum {
    AVDTP_ERR_BAD_HEADER_FORMAT        = 0x01,
    AVDTP_ERR_BAD_LENGTH               = 0x11,
    AVDTP_ERR_BAD_ACP_SEID             = 0x12,
    AVDTP_ERR_SEP_IN_USE               = 0x13,
    AVDTP_ERR_SEP_NOT_IN_USE           = 0x14,
    AVDTP_ERR_BAD_SERV_CATEGORY        = 0x17,
    AVDTP_ERR_BAD_PAYLOAD_FORMAT       = 0x18,
    AVDTP_ERR_NOT_SUPPORTED_COMMAND    = 0x19,
    AVDTP_ERR_INVALID_CAPABILITIES     = 0x1A,
    AVDTP_ERR_BAD_RECOVERY_TYPE        = 0x22,
    AVDTP_ERR_BAD_MEDIA_TRANSPORT      = 0x23,
    AVDTP_ERR_BAD_RECOVERY_FORMAT      = 0x25,
    AVDTP_ERR_BAD_ROHC_FORMAT          = 0x26,
    AVDTP_ERR_BAD_CP_FORMAT            = 0x27,
    AVDTP_ERR_BAD_MULTIPLEXING_FORMAT  = 0x28,
    AVDTP_ERR_UNSUPPORTED_CONFIGURATION= 0x29,
    AVDTP_ERR_BAD_STATE                = 0x31
} avdtp_error_code_t;

/*-----------------------------------------------------------------------------
 * Message view over a raw signaling packet
 *---------------------------------------------------------------------------*/
typedef struct {
    uint8_t             transaction_label;
    avdtp_pkt_type_t    packet_type;
    avdtp_msg_type_t    message_type;
    avdtp_signal_id_t   signal_id;
    const uint8_t      *payload;
    size_t              payload_len;
} avdtp_msg_t;

/*-----------------------------------------------------------------------------
 * API
 *
 * All parse functions return 0 on success, negative AVDTP_ERR_* style codes
 * on malformed input.  None of them allocate; they point into the caller's
 * buffer, which must outlive the parsed view.
 *---------------------------------------------------------------------------*/

/* Decode the 2-octet signaling header. */
int avdtp_parse_header(const uint8_t *buf, size_t len, avdtp_msg_t *out);

/* Build the 2-octet signaling header into buf (len >= AVDTP_HDR_LEN). */
int avdtp_build_header(uint8_t *buf, size_t len,
                       uint8_t transaction_label,
                       avdtp_pkt_type_t packet_type,
                       avdtp_msg_type_t message_type,
                       avdtp_signal_id_t signal_id);

/* Decode a DISCOVER response payload into SEP entries. */
int avdtp_parse_discover_response(const uint8_t *payload, size_t len,
                                  avdtp_discover_result_t *out);

/* Build a DISCOVER response payload (the SEP records accepted by
 * avdtp_parse_discover_response) from the local SEP list. */
int avdtp_build_discover_response(uint8_t *out, size_t len,
                                  const avdtp_sep_info_t *seps, size_t count);

/* Decode a GET_CAPABILITIES / GET_ALL_CAPABILITIES response payload. */
int avdtp_parse_capabilities(const uint8_t *payload, size_t len,
                             avdtp_capabilities_t *out);

/* Decode a RESPONSE_REJECT payload into an error code. */
int avdtp_parse_reject(const uint8_t *payload, size_t len,
                       uint8_t *acp_seid_or_zero, avdtp_error_code_t *err);

/* Decode a DELAY_REPORT command payload: ACP SEID in octet 0 bits 7-2 and a
 * 16-bit big-endian Delay value in units of 0.1 ms in octets 1-2. */
int avdtp_parse_delay_report(const uint8_t *payload, size_t len,
                             uint8_t *acp_seid, uint16_t *delay_tenth_ms);

/* Build a SET_CONFIGURATION command body for SBC.
 * out must have room for 2 (ACP+INT SEID) + 2 (media transport) + 8 (SBC media
 * codec element: category + LOSC=6 + 6 payload octets) = 12 octets. */
int avdtp_build_set_configuration_sbc(uint8_t *out, size_t len,
                                      uint8_t acp_seid, uint8_t int_seid,
                                      const avdtp_sbc_caps_t *sbc);

/* Build a SET_CONFIGURATION command body for the vendor-specific LDAC codec.
 * out must have room for 2 (ACP+INT SEID) + 2 (media transport) + 12 (Media
 * Codec: category + LOSC=10 + MediaType + 0xFF + vendor header 6 + LDAC 2)
 * = 16 octets. */
int avdtp_build_set_configuration_ldac(uint8_t *out, size_t len,
                                       uint8_t acp_seid, uint8_t int_seid,
                                       const avdtp_ldac_caps_t *ldac);

/* Build a SET_CONFIGURATION command body for the vendor-specific LHDC V5
 * codec.  out must have room for 2 (ACP+INT SEID) + 2 (media transport) +
 * 15 (Media Codec: category + LOSC=13 + MediaType + 0xFF + vendor header 6 +
 * LHDC 5) = 19 octets. */
int avdtp_build_set_configuration_lhdc(uint8_t *out, size_t len,
                                       uint8_t acp_seid, uint8_t int_seid,
                                       const avdtp_lhdc_caps_t *lhdc);

/* Build a RECONFIGURE command body: 1 octet ACP SEID followed by the Media
 * Codec capability element (no INT SEID and no Media Transport).  The output
 * sizes are 9 (SBC), 13 (LDAC) and 16 (LHDC V5) octets. */
int avdtp_build_reconfigure_sbc(uint8_t *out, size_t len, uint8_t acp_seid,
                                const avdtp_sbc_caps_t *sbc);
int avdtp_build_reconfigure_ldac(uint8_t *out, size_t len, uint8_t acp_seid,
                                 const avdtp_ldac_caps_t *ldac);
int avdtp_build_reconfigure_lhdc(uint8_t *out, size_t len, uint8_t acp_seid,
                                 const avdtp_lhdc_caps_t *lhdc);

/* Build a GET_CAPABILITIES / GET_ALL_CAPABILITIES / GET_CONFIGURATION
 * response payload for a local source SEP: Media Transport, Media Codec, and
 * (when with_delay_reporting is non-zero) Delay Reporting.  Capability masks
 * follow the same conventions as the SET_CONFIGURATION builders above. */
int avdtp_build_capabilities_sbc(uint8_t *out, size_t len,
                                 const avdtp_sbc_caps_t *sbc,
                                 int with_delay_reporting);
int avdtp_build_capabilities_ldac(uint8_t *out, size_t len,
                                  const avdtp_ldac_caps_t *ldac,
                                  int with_delay_reporting);
int avdtp_build_capabilities_lhdc(uint8_t *out, size_t len,
                                  const avdtp_lhdc_caps_t *lhdc,
                                  int with_delay_reporting);

/* Build a command whose whole body is the ACP SEID: GET_CAPABILITIES, OPEN,
 * START, CLOSE, SUSPEND, ABORT.  Writes header + 1 octet, returns 0, or a
 * negative error if the buffer is too small. */
int avdtp_build_seid_command(uint8_t *out, size_t len,
                             uint8_t transaction_label,
                             avdtp_signal_id_t signal_id,
                             uint8_t acp_seid);

/* Find the SBC capability in a decoded set, or NULL. */
const avdtp_sbc_caps_t *avdtp_find_sbc(const avdtp_capabilities_t *caps);

/* Find a vendor-specific capability, or NULL. */
const avdtp_vendor_caps_t *avdtp_find_vendor(const avdtp_capabilities_t *caps);

/* Find the Sony LDAC vendor capability and return its decoded masks, or NULL
 * when the element is absent, has another vendor/company/codec ID, or does not
 * carry the two LDAC value octets. */
const avdtp_ldac_caps_t *avdtp_find_ldac(const avdtp_capabilities_t *caps);

/* Find the LHDC V5 vendor capability and return its decoded fields, or NULL
 * when the element is absent, has another vendor/company/codec ID, or does
 * not carry the five LHDC value octets. */
const avdtp_lhdc_caps_t *avdtp_find_lhdc(const avdtp_capabilities_t *caps);

/* Map a single-bit SBC sampling-frequency mask to Hz; 0 if not exactly one bit. */
uint32_t avdtp_sbc_sf_hz(uint8_t sf_mask);

/* Map a single-bit SBC channel-mode mask to channel count; 0 if not exactly one bit. */
uint8_t avdtp_sbc_channels(uint8_t cm_mask);

/* Map a single-bit LDAC sampling-frequency mask to Hz; 0 if not exactly one bit. */
uint32_t avdtp_ldac_sf_hz(uint8_t sf_mask);

/* Map a single-bit LDAC channel-mode mask to channel count; 0 if not exactly one bit. */
uint8_t avdtp_ldac_channels(uint8_t cm_mask);

/* Map a single-bit LHDC sampling-frequency mask to Hz; 0 if not exactly one bit. */
uint32_t avdtp_lhdc_sf_hz(uint8_t sf_mask);

#ifdef __cplusplus
}
#endif

#endif /* EAD_AVDTP_H */
