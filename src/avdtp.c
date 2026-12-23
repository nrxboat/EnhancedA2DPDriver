/*=============================================================================
 * avdtp.c — AVDTP signaling: parse and build
 *
 * Clean-room implementation from AVDTP 1.3.  See avdtp.h for the verification
 * status legend ([V] confirmed, [V?] check the spec before trusting).
 *
 * Layout references:
 *   §8.2    Signal message header
 *   §8.6    DISCOVER (Table 8.8 SEP record)
 *   §8.20   Reject codes
 *   §8.20.2 LOSC: length of everything following the LOSC octet
 *   §8.21   Service capabilities (capability elements)
 *   §8.21.5 Media Codec capabilities (Table 8.52)
 *===========================================================================*/

#include "avdtp.h"

#include <string.h>

/* The capability element's first octet IS the service category value — 0x07
 * for Media Codec, 0x01 for Media Transport. [V] AVDTP 1.3 §8.21.1, Table
 * 8.47 (full-octet bit patterns 0x01..0x08); Microsoft's sysvad sets
 * SvcCategory = 0x7 directly.  An earlier version packed the category into
 * bits 7-2 with two reserved bits below, putting 0x1C elements on the wire;
 * the byte-literal vectors in test/avdtp_ldac_test.c caught it. */

/* Each capability element carries a 1-octet LOSC: the length of everything
 * following the LOSC octet.  For MEDIA_CODEC that includes the Media Type and
 * Media Codec Type octets, not just the codec-specific information elements.
 * [V] AVDTP 1.3 §8.20.2 + §8.21.5 Table 8.52 — SBC => LOSC = 2 + 4 = 6.
 */
#define CAP_LOSC_LEN            1

/* SET_CONFIGURATION / RECONFIGURE SEID octets: SEID in the upper 6 bits. [V] */
#define SEID_MASK               0xFCu
#define SEID_SHIFT              2

/* DISCOVER response SEP record, 2 octets. [V] AVDTP 1.3 §8.6.2, Table 8.8
 *   octet 0: SEID (6) | In Use (1) | RFA (1)
 *   octet 1: Media Type (4) | TSEP (1) | RFA (3)
 * The in-use flag sits in octet 0, and TSEP is one bit (bit 3) of octet 1;
 * an early version read both from the wrong octet and position. */
#define SEPREC_INUSE_BIT        0x02u
#define SEPREC_MEDIA_SHIFT      4
#define SEPREC_MEDIA_MASK       0x0Fu
#define SEPREC_TSEP_SHIFT       3
#define SEPREC_TSEP_MASK        0x01u

/*-----------------------------------------------------------------------------
 * Signaling header
 *---------------------------------------------------------------------------*/

int avdtp_parse_header(const uint8_t *buf, size_t len, avdtp_msg_t *out)
{
    if (buf == NULL || out == NULL) {
        return -AVDTP_ERR_BAD_HEADER_FORMAT;
    }
    if (len < AVDTP_HDR_LEN) {
        return -AVDTP_ERR_BAD_LENGTH;
    }

    out->transaction_label = (uint8_t)((buf[0] >> AVDTP_TL_SHIFT) & AVDTP_TL_MASK);
    out->packet_type       = (avdtp_pkt_type_t)((buf[0] >> AVDTP_PKT_SHIFT) & AVDTP_PKT_MASK);
    out->message_type      = (avdtp_msg_type_t)(buf[0] & AVDTP_MSG_MASK);
    out->signal_id         = (avdtp_signal_id_t)(buf[1] & AVDTP_SIGID_MASK);
    out->payload           = buf + AVDTP_HDR_LEN;
    out->payload_len       = len - AVDTP_HDR_LEN;

    return 0;
}

int avdtp_build_header(uint8_t *buf, size_t len,
                       uint8_t transaction_label,
                       avdtp_pkt_type_t packet_type,
                       avdtp_msg_type_t message_type,
                       avdtp_signal_id_t signal_id)
{
    if (buf == NULL || len < AVDTP_HDR_LEN) {
        return -AVDTP_ERR_BAD_LENGTH;
    }

    buf[0] = (uint8_t)(((transaction_label & AVDTP_TL_MASK) << AVDTP_TL_SHIFT) |
                       ((packet_type & AVDTP_PKT_MASK) << AVDTP_PKT_SHIFT) |
                       (message_type & AVDTP_MSG_MASK));
    buf[1] = (uint8_t)(signal_id & AVDTP_SIGID_MASK);

    return 0;
}

/*-----------------------------------------------------------------------------
 * DISCOVER response: a sequence of 2-octet SEP records.
 *   octet 0: SEID(6) | In Use(1) | RFA(1)
 *   octet 1: Media Type(4) | TSEP(1) | RFA(3)      [V] §8.6.2, Table 8.8
 *---------------------------------------------------------------------------*/

int avdtp_parse_discover_response(const uint8_t *payload, size_t len,
                                  avdtp_discover_result_t *out)
{
    size_t off = 0;

    if (payload == NULL || out == NULL) {
        return -AVDTP_ERR_BAD_PAYLOAD_FORMAT;
    }
    if (len % 2u != 0u) {
        /* A malformed half record: parse the whole pairs, reject the tail. */
        return -AVDTP_ERR_BAD_LENGTH;
    }

    out->count = 0;

    while (off + 2u <= len) {
        uint8_t b0 = payload[off];
        uint8_t b1 = payload[off + 1u];

        if (out->count >= AVDTP_MAX_SEIDS) {
            return -AVDTP_ERR_BAD_LENGTH;
        }

        out->seps[out->count].seid =
            (uint8_t)((b0 & SEID_MASK) >> SEID_SHIFT);
        out->seps[out->count].in_use =
            (uint8_t)((b0 & SEPREC_INUSE_BIT) ? 1u : 0u);
        out->seps[out->count].media_type =
            (avdtp_media_type_t)((b1 >> SEPREC_MEDIA_SHIFT) & SEPREC_MEDIA_MASK);
        out->seps[out->count].sep_type =
            (avdtp_sep_type_t)((b1 >> SEPREC_TSEP_SHIFT) & SEPREC_TSEP_MASK);

        out->count++;
        off += 2u;
    }

    return 0;
}

int avdtp_build_discover_response(uint8_t *out, size_t len,
                                  const avdtp_sep_info_t *seps, size_t count)
{
    size_t i;

    if (out == NULL || (seps == NULL && count != 0)) {
        return -AVDTP_ERR_BAD_PAYLOAD_FORMAT;
    }
    if (count > AVDTP_MAX_SEIDS || len < count * 2u) {
        return -AVDTP_ERR_BAD_LENGTH;
    }

    for (i = 0; i < count; i++) {
        if (seps[i].seid == 0 || seps[i].seid > 62u) {
            return -AVDTP_ERR_BAD_PAYLOAD_FORMAT;
        }
        out[i * 2u] = (uint8_t)(((seps[i].seid & 0x3Fu) << SEID_SHIFT) |
                                (seps[i].in_use ? SEPREC_INUSE_BIT : 0u));
        out[i * 2u + 1u] =
            (uint8_t)((((uint8_t)seps[i].media_type) & SEPREC_MEDIA_MASK)
                          << SEPREC_MEDIA_SHIFT) |
                      ((((uint8_t)seps[i].sep_type) & SEPREC_TSEP_MASK)
                          << SEPREC_TSEP_SHIFT);
    }
    return (int)(count * 2u);
}

/*-----------------------------------------------------------------------------
 * Capabilities: a sequence of TLV elements.
 *   octet 0: Service Category (full octet, Table 8.47)
 *   octet 1: LOSC
 *   octets 2..: LOSC bytes of capability data
 *---------------------------------------------------------------------------*/

/* [V] AVDTP 1.3 §8.21.5, Table 8.52: data[0] = Media Type | RFA, data[1] =
 * Media Codec Type, data[2..] = codec-specific information elements. */
static void decode_media_codec(const uint8_t *data, size_t data_len,
                               avdtp_capability_t *cap)
{
    uint8_t codec_type;

    cap->v.media_codec.codec_type = 0;

    if (data_len < AVDTP_MC_HDR_LEN) {
        return;
    }

    codec_type = data[1];
    cap->v.media_codec.codec_type = codec_type;

    if (codec_type == AVDTP_CODEC_SBC &&
        data_len >= (AVDTP_MC_HDR_LEN + AVDTP_SBC_CAP_LEN)) {
        const uint8_t *p = data + AVDTP_MC_HDR_LEN;
        avdtp_sbc_caps_t *s = &cap->v.media_codec.u.sbc;

        s->sampling_freq = (uint8_t)((p[0] >> 4) & AVDTP_SBC_SF_MASK);
        s->channel_mode  = (uint8_t)(p[0] & AVDTP_SBC_CM_MASK);
        s->block_length  = (uint8_t)((p[1] >> 4) & AVDTP_SBC_BL_MASK);
        s->subbands      = (uint8_t)((p[1] >> 2) & AVDTP_SBC_SUBBANDS_MASK);
        s->allocation    = (uint8_t)(p[1] & AVDTP_SBC_ALLOC_MASK);
        s->min_bitpool   = p[2];
        s->max_bitpool   = p[3];
    } else if (codec_type == AVDTP_CODEC_VENDOR &&
               data_len >= (AVDTP_MC_HDR_LEN + AVDTP_VENDOR_HDR_LEN)) {
        const uint8_t *p = data + AVDTP_MC_HDR_LEN;
        avdtp_vendor_caps_t *v = &cap->v.media_codec.u.vendor;

        /* A2DP 1.4 §4.7.2.1: "The LSB of the Vendor ID shall be placed in
         * octet 0" — little-endian, with the Company ID in the low 16 bits and
         * the high 16 bits zero. */
        v->vendor_id  =  (uint32_t)p[0]        | ((uint32_t)p[1] << 8) |
                        ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
        v->company_id = (uint16_t)(v->vendor_id & 0xFFFFu);

        /* §4.7.2.2: the Codec ID is its own 16-bit field after the Vendor ID,
         * likewise little-endian. It is NOT packed into the Vendor ID. */
        v->codec_id   = (uint16_t)((uint16_t)p[4] | ((uint16_t)p[5] << 8));

        v->payload     = p + AVDTP_VENDOR_HDR_LEN;
        v->payload_len = data_len - (AVDTP_MC_HDR_LEN + AVDTP_VENDOR_HDR_LEN);

        if (v->company_id == AVDTP_LDAC_COMPANY_ID &&
            v->codec_id == AVDTP_LDAC_CODEC_ID &&
            v->payload_len >= AVDTP_LDAC_CAP_LEN) {
            cap->v.media_codec.ldac.sampling_freq =
                (uint8_t)(v->payload[0] & AVDTP_LDAC_SF_MASK);
            cap->v.media_codec.ldac.channel_mode =
                (uint8_t)(v->payload[1] & AVDTP_LDAC_CM_MASK);
        } else if (v->company_id == AVDTP_LHDC_COMPANY_ID &&
                   v->codec_id == AVDTP_LHDC_CODEC_ID &&
                   v->payload_len >= AVDTP_LHDC_CAP_LEN) {
            avdtp_lhdc_caps_t *l = &cap->v.media_codec.lhdc;

            l->sampling_freq = (uint8_t)(v->payload[0] & AVDTP_LHDC_SF_MASK);
            l->bitrate_and_depth = v->payload[1];
            l->frame_len_and_version = v->payload[2];
            l->features = v->payload[3];
            l->reserved = v->payload[4];
        }
    }
}

int avdtp_parse_capabilities(const uint8_t *payload, size_t len,
                             avdtp_capabilities_t *out)
{
    size_t off = 0;

    if (payload == NULL || out == NULL) {
        return -AVDTP_ERR_BAD_PAYLOAD_FORMAT;
    }

    out->count = 0;

    while (off < len) {
        uint8_t  category;
        uint8_t  losc;
        const uint8_t *data;
        avdtp_capability_t *cap;

        if (off + 1u + CAP_LOSC_LEN > len) {
            return -AVDTP_ERR_BAD_LENGTH;
        }

        category = payload[off];
        losc     = payload[off + 1u];
        data     = payload + off + 1u + CAP_LOSC_LEN;

        if (off + 1u + CAP_LOSC_LEN + losc > len) {
            return -AVDTP_ERR_BAD_LENGTH;
        }

        if (out->count >= AVDTP_MAX_CAPS) {
            return -AVDTP_ERR_BAD_LENGTH;
        }

        cap = &out->caps[out->count];
        memset(cap, 0, sizeof(*cap));
        cap->category = category;
        cap->raw      = data;
        cap->raw_len  = losc;

        if (category == AVDTP_CAT_MEDIA_CODEC) {
            decode_media_codec(data, losc, cap);
        } else if (category == AVDTP_CAT_CONTENT_PROTECTION && losc >= 2u) {
            cap->v.content_protection.cp_type =
                (uint16_t)(((uint16_t)data[0] << 8) | (uint16_t)data[1]);
        }

        out->count++;
        off += 1u + CAP_LOSC_LEN + losc;
    }

    return 0;
}

/*-----------------------------------------------------------------------------
 * RESPONSE_REJECT payload: 1 octet ACP SEID, then 1 octet error code. [V] §8.20
 *---------------------------------------------------------------------------*/

int avdtp_parse_reject(const uint8_t *payload, size_t len,
                       uint8_t *acp_seid_or_zero, avdtp_error_code_t *err)
{
    if (payload == NULL || err == NULL) {
        return -AVDTP_ERR_BAD_PAYLOAD_FORMAT;
    }
    if (len < 1u) {
        return -AVDTP_ERR_BAD_LENGTH;
    }

    if (acp_seid_or_zero != NULL) {
        *acp_seid_or_zero = (uint8_t)((payload[0] & SEID_MASK) >> SEID_SHIFT);
    }

    if (len < 2u) {
        return -AVDTP_ERR_BAD_LENGTH;
    }

    *err = (avdtp_error_code_t)payload[1];
    return 0;
}

/*-----------------------------------------------------------------------------
 * DELAY_REPORT payload: 1 octet ACP SEID (bits 7-2) followed by a 16-bit
 * big-endian Delay value in units of 0.1 ms (AVDTP 1.3 §8.21).
 *---------------------------------------------------------------------------*/

int avdtp_parse_delay_report(const uint8_t *payload, size_t len,
                             uint8_t *acp_seid, uint16_t *delay_tenth_ms)
{
    if (payload == NULL || delay_tenth_ms == NULL) {
        return -AVDTP_ERR_BAD_PAYLOAD_FORMAT;
    }
    if (len < 3u) {
        return -AVDTP_ERR_BAD_LENGTH;
    }
    if (acp_seid != NULL) {
        *acp_seid = (uint8_t)((payload[0] & SEID_MASK) >> SEID_SHIFT);
    }
    *delay_tenth_ms = (uint16_t)(((uint16_t)payload[1] << 8) | payload[2]);
    return 0;
}

/*-----------------------------------------------------------------------------
 * SET_CONFIGURATION
 *
 * Command payload:
 *   1 octet  ACP SEID (the remote SEP we are configuring)
 *   1 octet  INT SEID (our local SEP)
 *   then capability elements: Media Transport, Media Codec [, Content Protection]
 *
 * Media Transport carries LOSC = 0 (no capability data of its own).
 * [V] AVDTP 1.3 §8.21.2, Table 8.48
 *---------------------------------------------------------------------------*/

#define SETCFG_MT_ELEM_LEN      (1u + CAP_LOSC_LEN)                        /* 2 */
#define SETCFG_MC_ELEM_LEN      (1u + CAP_LOSC_LEN + AVDTP_MC_HDR_LEN + AVDTP_SBC_CAP_LEN) /* 8 */
#define SETCFG_LDAC_MC_ELEM_LEN \
    (1u + CAP_LOSC_LEN + AVDTP_MC_HDR_LEN + AVDTP_VENDOR_HDR_LEN + AVDTP_LDAC_CAP_LEN)
#define SETCFG_LHDC_MC_ELEM_LEN \
    (1u + CAP_LOSC_LEN + AVDTP_MC_HDR_LEN + AVDTP_VENDOR_HDR_LEN + AVDTP_LHDC_CAP_LEN)

/* Media Codec capability elements, shared by SET_CONFIGURATION and
 * RECONFIGURE.  Both commands carry the same element encoding; SET_CONFIG
 * additionally has the INT SEID and Media Transport elements. */
static int build_media_codec_sbc(uint8_t *out, size_t len,
                                 const avdtp_sbc_caps_t *sbc)
{
    uint8_t b0, b1;
    size_t off = 0;

    if (out == NULL || sbc == NULL) {
        return -AVDTP_ERR_BAD_PAYLOAD_FORMAT;
    }
    if (len < SETCFG_MC_ELEM_LEN) {
        return -AVDTP_ERR_BAD_LENGTH;
    }

    /* Media Codec, SBC.  LOSC counts everything after its own octet:
     * Media Type|RFA + Media Codec Type + the 4 SBC octets = 6. */
    out[off++] = (uint8_t)AVDTP_CAT_MEDIA_CODEC;
    out[off++] = (uint8_t)(AVDTP_MC_HDR_LEN + AVDTP_SBC_CAP_LEN);
    out[off++] = (uint8_t)(AVDTP_MEDIA_TYPE_AUDIO << 4);   /* Media Type | RFA */
    out[off++] = AVDTP_CODEC_SBC;

    b0 = (uint8_t)(((sbc->sampling_freq & AVDTP_SBC_SF_MASK) << 4) |
                   (sbc->channel_mode & AVDTP_SBC_CM_MASK));
    b1 = (uint8_t)(((sbc->block_length & AVDTP_SBC_BL_MASK) << 4) |
                   ((sbc->subbands & AVDTP_SBC_SUBBANDS_MASK) << 2) |
                   (sbc->allocation & AVDTP_SBC_ALLOC_MASK));

    out[off++] = b0;
    out[off++] = b1;
    out[off++] = sbc->min_bitpool;
    out[off++] = sbc->max_bitpool;

    return (int)off;
}

static int build_media_codec_ldac(uint8_t *out, size_t len,
                                  const avdtp_ldac_caps_t *ldac)
{
    size_t off = 0;

    if (out == NULL || ldac == NULL) {
        return -AVDTP_ERR_BAD_PAYLOAD_FORMAT;
    }
    if (ldac->sampling_freq == 0 || ldac->channel_mode == 0) {
        return -AVDTP_ERR_INVALID_CAPABILITIES;
    }
    if (len < SETCFG_LDAC_MC_ELEM_LEN) {
        return -AVDTP_ERR_BAD_LENGTH;
    }

    out[off++] = (uint8_t)AVDTP_CAT_MEDIA_CODEC;
    out[off++] = (uint8_t)(AVDTP_MC_HDR_LEN + AVDTP_VENDOR_HDR_LEN + AVDTP_LDAC_CAP_LEN);
    out[off++] = (uint8_t)(AVDTP_MEDIA_TYPE_AUDIO << 4);
    out[off++] = AVDTP_CODEC_VENDOR;

    /* A2DP 1.4 §4.7.2.1: both fields little-endian. */
    out[off++] = (uint8_t)(AVDTP_LDAC_COMPANY_ID & 0xFFu);
    out[off++] = (uint8_t)((AVDTP_LDAC_COMPANY_ID >> 8) & 0xFFu);
    out[off++] = 0x00u;
    out[off++] = 0x00u;
    out[off++] = (uint8_t)(AVDTP_LDAC_CODEC_ID & 0xFFu);
    out[off++] = (uint8_t)((AVDTP_LDAC_CODEC_ID >> 8) & 0xFFu);

    out[off++] = (uint8_t)(ldac->sampling_freq & AVDTP_LDAC_SF_MASK);
    out[off++] = (uint8_t)(ldac->channel_mode & AVDTP_LDAC_CM_MASK);

    return (int)off;
}

static int build_media_codec_lhdc(uint8_t *out, size_t len,
                                  const avdtp_lhdc_caps_t *lhdc)
{
    size_t off = 0;
    uint8_t depth;

    if (out == NULL || lhdc == NULL) {
        return -AVDTP_ERR_BAD_PAYLOAD_FORMAT;
    }
    if (lhdc->sampling_freq == 0 ||
        (lhdc->frame_len_and_version & AVDTP_LHDC_FRAME_CONFIG) !=
            AVDTP_LHDC_FRAME_CONFIG) {
        return -AVDTP_ERR_INVALID_CAPABILITIES;
    }
    depth = (uint8_t)(lhdc->bitrate_and_depth & AVDTP_LHDC_DEPTH_MASK);
    if (depth != AVDTP_LHDC_DEPTH_16 && depth != AVDTP_LHDC_DEPTH_24) {
        return -AVDTP_ERR_INVALID_CAPABILITIES;
    }
    if (len < SETCFG_LHDC_MC_ELEM_LEN) {
        return -AVDTP_ERR_BAD_LENGTH;
    }

    out[off++] = (uint8_t)AVDTP_CAT_MEDIA_CODEC;
    out[off++] = (uint8_t)(AVDTP_MC_HDR_LEN + AVDTP_VENDOR_HDR_LEN +
                           AVDTP_LHDC_CAP_LEN);
    out[off++] = (uint8_t)(AVDTP_MEDIA_TYPE_AUDIO << 4);
    out[off++] = AVDTP_CODEC_VENDOR;

    /* A2DP 1.4 §4.7.2.1: both fields little-endian. */
    out[off++] = (uint8_t)(AVDTP_LHDC_VENDOR_ID & 0xFFu);
    out[off++] = (uint8_t)((AVDTP_LHDC_VENDOR_ID >> 8) & 0xFFu);
    out[off++] = (uint8_t)((AVDTP_LHDC_VENDOR_ID >> 16) & 0xFFu);
    out[off++] = (uint8_t)((AVDTP_LHDC_VENDOR_ID >> 24) & 0xFFu);
    out[off++] = (uint8_t)(AVDTP_LHDC_CODEC_ID & 0xFFu);
    out[off++] = (uint8_t)((AVDTP_LHDC_CODEC_ID >> 8) & 0xFFu);

    out[off++] = (uint8_t)(lhdc->sampling_freq & AVDTP_LHDC_SF_MASK);
    out[off++] = (uint8_t)((lhdc->bitrate_and_depth & ~AVDTP_LHDC_DEPTH_MASK) |
                           depth);
    out[off++] = AVDTP_LHDC_FRAME_CONFIG;
    out[off++] = (uint8_t)(lhdc->features & AVDTP_LHDC_FEATURE_LL);
    out[off++] = 0u;

    return (int)off;
}

int avdtp_build_set_configuration_sbc(uint8_t *out, size_t len,
                                      uint8_t acp_seid, uint8_t int_seid,
                                      const avdtp_sbc_caps_t *sbc)
{
    size_t need;
    size_t off = 0;
    int rc;

    if (out == NULL || sbc == NULL) {
        return -AVDTP_ERR_BAD_PAYLOAD_FORMAT;
    }

    need = 2u + SETCFG_MT_ELEM_LEN + SETCFG_MC_ELEM_LEN;   /* 12 octets */
    if (len < need) {
        return -AVDTP_ERR_BAD_LENGTH;
    }

    out[off++] = (uint8_t)((acp_seid & 0x3Fu) << SEID_SHIFT);
    out[off++] = (uint8_t)((int_seid & 0x3Fu) << SEID_SHIFT);

    /* Media Transport, no capability data. */
    out[off++] = (uint8_t)AVDTP_CAT_MEDIA_TRANSPORT;
    out[off++] = 0u;

    rc = build_media_codec_sbc(out + off, len - off, sbc);
    if (rc < 0) {
        return rc;
    }
    return (int)(off + (size_t)rc);
}

/*-----------------------------------------------------------------------------
 * SET_CONFIGURATION for the vendor-specific LDAC codec
 *
 * Media Codec element (A2DP 1.3.2 §4.7.2 + Sony's LDAC codec IE layout):
 *   category 0x07, LOSC = 2 + 6 + 2 = 10
 *   [Media Type|RFA = 0x00] [Codec Type = 0xFF]
 *   [Vendor ID = 2D 01 00 00] [Codec ID = AA 00]
 *   [sampling frequency bit] [channel mode bit]
 *---------------------------------------------------------------------------*/

int avdtp_build_set_configuration_ldac(uint8_t *out, size_t len,
                                       uint8_t acp_seid, uint8_t int_seid,
                                       const avdtp_ldac_caps_t *ldac)
{
    size_t need;
    size_t off = 0;
    int rc;

    if (out == NULL || ldac == NULL) {
        return -AVDTP_ERR_BAD_PAYLOAD_FORMAT;
    }
    if (ldac->sampling_freq == 0 || ldac->channel_mode == 0) {
        return -AVDTP_ERR_INVALID_CAPABILITIES;
    }

    need = 2u + SETCFG_MT_ELEM_LEN + SETCFG_LDAC_MC_ELEM_LEN;   /* 16 octets */
    if (len < need) {
        return -AVDTP_ERR_BAD_LENGTH;
    }

    out[off++] = (uint8_t)((acp_seid & 0x3Fu) << SEID_SHIFT);
    out[off++] = (uint8_t)((int_seid & 0x3Fu) << SEID_SHIFT);

    /* Media Transport, no capability data. */
    out[off++] = (uint8_t)AVDTP_CAT_MEDIA_TRANSPORT;
    out[off++] = 0u;

    rc = build_media_codec_ldac(out + off, len - off, ldac);
    if (rc < 0) {
        return rc;
    }
    return (int)(off + (size_t)rc);
}

/*-----------------------------------------------------------------------------
 * SET_CONFIGURATION for the vendor-specific LHDC V5 codec
 *
 * Media Codec element:
 *   category 0x07, LOSC = 2 + 6 + 5 = 13
 *   [Media Type|RFA = 0x00] [Codec Type = 0xFF]
 *   [Vendor ID = 3A 05 00 00] [Codec ID = 35 4C]
 *   [sampling_freq] [bitrate_and_depth] [frame_len_and_version]
 *   [features] [reserved]
 *---------------------------------------------------------------------------*/

int avdtp_build_set_configuration_lhdc(uint8_t *out, size_t len,
                                       uint8_t acp_seid, uint8_t int_seid,
                                       const avdtp_lhdc_caps_t *lhdc)
{
    size_t need;
    size_t off = 0;
    uint8_t depth;
    int rc;

    if (out == NULL || lhdc == NULL) {
        return -AVDTP_ERR_BAD_PAYLOAD_FORMAT;
    }
    if (lhdc->sampling_freq == 0 ||
        (lhdc->frame_len_and_version & AVDTP_LHDC_FRAME_CONFIG) !=
            AVDTP_LHDC_FRAME_CONFIG) {
        return -AVDTP_ERR_INVALID_CAPABILITIES;
    }
    depth = (uint8_t)(lhdc->bitrate_and_depth & AVDTP_LHDC_DEPTH_MASK);
    if (depth != AVDTP_LHDC_DEPTH_16 && depth != AVDTP_LHDC_DEPTH_24) {
        return -AVDTP_ERR_INVALID_CAPABILITIES;
    }

    need = 2u + SETCFG_MT_ELEM_LEN + SETCFG_LHDC_MC_ELEM_LEN;   /* 19 octets */
    if (len < need) {
        return -AVDTP_ERR_BAD_LENGTH;
    }

    out[off++] = (uint8_t)((acp_seid & 0x3Fu) << SEID_SHIFT);
    out[off++] = (uint8_t)((int_seid & 0x3Fu) << SEID_SHIFT);

    /* Media Transport, no capability data. */
    out[off++] = (uint8_t)AVDTP_CAT_MEDIA_TRANSPORT;
    out[off++] = 0u;

    rc = build_media_codec_lhdc(out + off, len - off, lhdc);
    if (rc < 0) {
        return rc;
    }
    return (int)(off + (size_t)rc);
}

/*-----------------------------------------------------------------------------
 * RECONFIGURE
 *
 * Command payload (AVDTP 1.3 §8.9):
 *   1 octet  ACP SEID (the remote SEP being reconfigured)
 *   then capability elements: Media Codec [, Content Protection]
 *
 * There is no INT SEID and no Media Transport element: the stream is already
 * configured, so only the codec parameters are restated.  The Media Codec
 * element has the same encoding as in SET_CONFIGURATION.
 *---------------------------------------------------------------------------*/

int avdtp_build_reconfigure_sbc(uint8_t *out, size_t len, uint8_t acp_seid,
                                const avdtp_sbc_caps_t *sbc)
{
    size_t need = 1u + SETCFG_MC_ELEM_LEN;
    int rc;

    if (out == NULL || sbc == NULL) {
        return -AVDTP_ERR_BAD_PAYLOAD_FORMAT;
    }
    if (len < need) {
        return -AVDTP_ERR_BAD_LENGTH;
    }
    out[0] = (uint8_t)((acp_seid & 0x3Fu) << SEID_SHIFT);
    rc = build_media_codec_sbc(out + 1u, len - 1u, sbc);
    if (rc < 0) {
        return rc;
    }
    return (int)(1u + (size_t)rc);
}

int avdtp_build_reconfigure_ldac(uint8_t *out, size_t len, uint8_t acp_seid,
                                 const avdtp_ldac_caps_t *ldac)
{
    size_t need = 1u + SETCFG_LDAC_MC_ELEM_LEN;
    int rc;

    if (out == NULL || ldac == NULL) {
        return -AVDTP_ERR_BAD_PAYLOAD_FORMAT;
    }
    if (ldac->sampling_freq == 0 || ldac->channel_mode == 0) {
        return -AVDTP_ERR_INVALID_CAPABILITIES;
    }
    if (len < need) {
        return -AVDTP_ERR_BAD_LENGTH;
    }
    out[0] = (uint8_t)((acp_seid & 0x3Fu) << SEID_SHIFT);
    rc = build_media_codec_ldac(out + 1u, len - 1u, ldac);
    if (rc < 0) {
        return rc;
    }
    return (int)(1u + (size_t)rc);
}

int avdtp_build_reconfigure_lhdc(uint8_t *out, size_t len, uint8_t acp_seid,
                                 const avdtp_lhdc_caps_t *lhdc)
{
    size_t need = 1u + SETCFG_LHDC_MC_ELEM_LEN;
    int rc;

    if (out == NULL || lhdc == NULL) {
        return -AVDTP_ERR_BAD_PAYLOAD_FORMAT;
    }
    if (lhdc->sampling_freq == 0 ||
        (lhdc->frame_len_and_version & AVDTP_LHDC_FRAME_CONFIG) !=
            AVDTP_LHDC_FRAME_CONFIG) {
        return -AVDTP_ERR_INVALID_CAPABILITIES;
    }
    if (len < need) {
        return -AVDTP_ERR_BAD_LENGTH;
    }
    out[0] = (uint8_t)((acp_seid & 0x3Fu) << SEID_SHIFT);
    rc = build_media_codec_lhdc(out + 1u, len - 1u, lhdc);
    if (rc < 0) {
        return rc;
    }
    return (int)(1u + (size_t)rc);
}

/* GET_CAPABILITIES / GET_ALL_CAPABILITIES / GET_CONFIGURATION responses for
 * a local source SEP.  Media Transport (empty) and Media Codec are always
 * present; Delay Reporting is appended when the caller asks for it (the
 * GET_ALL_CAPABILITIES response and GET_CONFIGURATION on a stream that has
 * delay reporting).  [V] AVDTP 1.3 §8.21.1/§8.21.2/§8.21.4/§8.21.5. */
static int build_local_capabilities(uint8_t *out, size_t len,
                                    int (*BuildCodec)(uint8_t *, size_t,
                                                      const void *),
                                    const void *CodecCaps,
                                    int WithDelayReporting)
{
    size_t off = 0;
    int rc;

    if (out == NULL || CodecCaps == NULL || BuildCodec == NULL) {
        return -AVDTP_ERR_BAD_PAYLOAD_FORMAT;
    }
    /* Media Transport, no capability data. */
    if (len < 2u) {
        return -AVDTP_ERR_BAD_LENGTH;
    }
    out[off++] = (uint8_t)AVDTP_CAT_MEDIA_TRANSPORT;
    out[off++] = 0u;

    rc = BuildCodec(out + off, len - off, CodecCaps);
    if (rc < 0) {
        return rc;
    }
    off += (size_t)rc;

    if (WithDelayReporting) {
        if (len - off < 2u) {
            return -AVDTP_ERR_BAD_LENGTH;
        }
        out[off++] = (uint8_t)AVDTP_CAT_DELAY_REPORTING;
        out[off++] = 0u;
    }
    return (int)off;
}

static int build_caps_codec_sbc(uint8_t *out, size_t len, const void *Caps)
{
    return build_media_codec_sbc(out, len, (const avdtp_sbc_caps_t *)Caps);
}

static int build_caps_codec_ldac(uint8_t *out, size_t len, const void *Caps)
{
    return build_media_codec_ldac(out, len, (const avdtp_ldac_caps_t *)Caps);
}

static int build_caps_codec_lhdc(uint8_t *out, size_t len, const void *Caps)
{
    return build_media_codec_lhdc(out, len, (const avdtp_lhdc_caps_t *)Caps);
}

int avdtp_build_capabilities_sbc(uint8_t *out, size_t len,
                                 const avdtp_sbc_caps_t *sbc,
                                 int with_delay_reporting)
{
    return build_local_capabilities(out, len, build_caps_codec_sbc, sbc,
                                    with_delay_reporting);
}

int avdtp_build_capabilities_ldac(uint8_t *out, size_t len,
                                  const avdtp_ldac_caps_t *ldac,
                                  int with_delay_reporting)
{
    return build_local_capabilities(out, len, build_caps_codec_ldac, ldac,
                                    with_delay_reporting);
}

int avdtp_build_capabilities_lhdc(uint8_t *out, size_t len,
                                  const avdtp_lhdc_caps_t *lhdc,
                                  int with_delay_reporting)
{
    return build_local_capabilities(out, len, build_caps_codec_lhdc, lhdc,
                                    with_delay_reporting);
}

/*-----------------------------------------------------------------------------
 * Single-SEID command body
 *
 * GET_CAPABILITIES, OPEN, START, CLOSE, SUSPEND and ABORT all carry exactly
 * one octet of payload: the ACP SEID in bits 7-2, RFA in bits 1-0.
 * [V] AVDTP 1.3 §8.9.2, §8.13.2, §8.14.2, §8.15.2, §8.16.2, §8.17.2
 *---------------------------------------------------------------------------*/

int avdtp_build_seid_command(uint8_t *out, size_t len,
                             uint8_t transaction_label,
                             avdtp_signal_id_t signal_id,
                             uint8_t acp_seid)
{
    int rc;

    if (out == NULL) {
        return -AVDTP_ERR_BAD_PAYLOAD_FORMAT;
    }
    if (len < AVDTP_HDR_LEN + 1u) {
        return -AVDTP_ERR_BAD_LENGTH;
    }

    rc = avdtp_build_header(out, len, transaction_label, AVDTP_PKT_SINGLE,
                            AVDTP_MSG_COMMAND, signal_id);
    if (rc != 0) {
        return rc;
    }
    out[AVDTP_HDR_LEN] = (uint8_t)((acp_seid & 0x3Fu) << SEID_SHIFT);

    return AVDTP_HDR_LEN + 1;
}

/*-----------------------------------------------------------------------------
 * Lookup helpers
 *---------------------------------------------------------------------------*/

const avdtp_sbc_caps_t *avdtp_find_sbc(const avdtp_capabilities_t *caps)
{
    uint8_t i;

    if (caps == NULL) {
        return NULL;
    }

    for (i = 0; i < caps->count; i++) {
        if (caps->caps[i].category == AVDTP_CAT_MEDIA_CODEC &&
            caps->caps[i].v.media_codec.codec_type == AVDTP_CODEC_SBC) {
            return &caps->caps[i].v.media_codec.u.sbc;
        }
    }

    return NULL;
}

const avdtp_vendor_caps_t *avdtp_find_vendor(const avdtp_capabilities_t *caps)
{
    uint8_t i;

    if (caps == NULL) {
        return NULL;
    }

    for (i = 0; i < caps->count; i++) {
        if (caps->caps[i].category == AVDTP_CAT_MEDIA_CODEC &&
            caps->caps[i].v.media_codec.codec_type == AVDTP_CODEC_VENDOR) {
            return &caps->caps[i].v.media_codec.u.vendor;
        }
    }

    return NULL;
}

const avdtp_ldac_caps_t *avdtp_find_ldac(const avdtp_capabilities_t *caps)
{
    uint8_t i;

    if (caps == NULL) {
        return NULL;
    }

    for (i = 0; i < caps->count; i++) {
        const avdtp_capability_t *cap = &caps->caps[i];

        if (cap->category == AVDTP_CAT_MEDIA_CODEC &&
            cap->v.media_codec.codec_type == AVDTP_CODEC_VENDOR &&
            cap->v.media_codec.u.vendor.company_id == AVDTP_LDAC_COMPANY_ID &&
            cap->v.media_codec.u.vendor.codec_id == AVDTP_LDAC_CODEC_ID &&
            cap->v.media_codec.u.vendor.payload_len >= AVDTP_LDAC_CAP_LEN) {
            return &cap->v.media_codec.ldac;
        }
    }

    return NULL;
}

const avdtp_lhdc_caps_t *avdtp_find_lhdc(const avdtp_capabilities_t *caps)
{
    uint8_t i;

    if (caps == NULL) {
        return NULL;
    }

    for (i = 0; i < caps->count; i++) {
        const avdtp_capability_t *cap = &caps->caps[i];

        if (cap->category == AVDTP_CAT_MEDIA_CODEC &&
            cap->v.media_codec.codec_type == AVDTP_CODEC_VENDOR &&
            cap->v.media_codec.u.vendor.company_id == AVDTP_LHDC_COMPANY_ID &&
            cap->v.media_codec.u.vendor.codec_id == AVDTP_LHDC_CODEC_ID &&
            cap->v.media_codec.u.vendor.payload_len >= AVDTP_LHDC_CAP_LEN) {
            return &cap->v.media_codec.lhdc;
        }
    }

    return NULL;
}

uint32_t avdtp_sbc_sf_hz(uint8_t sf_mask)
{
    switch (sf_mask) {
    case AVDTP_SBC_SF_16000: return 16000u;
    case AVDTP_SBC_SF_32000: return 32000u;
    case AVDTP_SBC_SF_44100: return 44100u;
    case AVDTP_SBC_SF_48000: return 48000u;
    default:                 return 0u;
    }
}

uint8_t avdtp_sbc_channels(uint8_t cm_mask)
{
    switch (cm_mask) {
    case AVDTP_SBC_CM_MONO:         return 1u;
    case AVDTP_SBC_CM_DUAL_CHANNEL:
    case AVDTP_SBC_CM_STEREO:
    case AVDTP_SBC_CM_JOINT_STEREO: return 2u;
    default:                        return 0u;
    }
}

uint32_t avdtp_ldac_sf_hz(uint8_t sf_mask)
{
    switch (sf_mask) {
    case AVDTP_LDAC_SF_44100:  return 44100u;
    case AVDTP_LDAC_SF_48000:  return 48000u;
    case AVDTP_LDAC_SF_88200:  return 88200u;
    case AVDTP_LDAC_SF_96000:  return 96000u;
    case AVDTP_LDAC_SF_176400: return 176400u;
    case AVDTP_LDAC_SF_192000: return 192000u;
    default:                   return 0u;
    }
}

uint8_t avdtp_ldac_channels(uint8_t cm_mask)
{
    switch (cm_mask) {
    case AVDTP_LDAC_CM_MONO:          return 1u;
    case AVDTP_LDAC_CM_DUAL_CHANNEL:
    case AVDTP_LDAC_CM_STEREO:        return 2u;
    default:                          return 0u;
    }
}

uint32_t avdtp_lhdc_sf_hz(uint8_t sf_mask)
{
    switch (sf_mask) {
    case AVDTP_LHDC_SF_44100:  return 44100u;
    case AVDTP_LHDC_SF_48000:  return 48000u;
    case AVDTP_LHDC_SF_96000:  return 96000u;
    case AVDTP_LHDC_SF_192000: return 192000u;
    default:                   return 0u;
    }
}
