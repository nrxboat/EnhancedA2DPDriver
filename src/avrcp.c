/*=============================================================================
 * avrcp.c — AVCTP / AVRCP frame build/parse (clean-room from public specs).
 *===========================================================================*/

#include "avrcp.h"

#include <string.h>

int avctp_parse_header(const uint8_t *buf, size_t len, avctp_msg_t *out)
{
    if (buf == NULL || out == NULL) {
        return -1;
    }
    if (len < AVCTP_HEADER_LEN_LEGACY) {
        return -1;
    }
    out->transaction_label = (uint8_t)((buf[0] >> 4) & 0x0F);
    out->packet_type       = (uint8_t)((buf[0] >> 2) & 0x03);
    out->cr                = (uint8_t)((buf[0] >> 1) & 0x01);
    out->ipid              = (uint8_t)(buf[0] & 0x01);

    /* AVCTP 1.3+ / AVRCP 1.4+ 4-octet header: reserved byte 0x00 then PID.
     * Heuristic: a legacy 3-octet frame whose PID happens to be 0x0011 and
     * whose first AV/C byte is exactly 0x0E (reserved-high-nibble zero,
     * ctype 0xE) would be misread as 4-octet — no AVCTP profile uses PID
     * 0x0011 in practice, so the risk is theoretical. */
    if (len >= AVCTP_HEADER_LEN &&
        buf[1] == 0x00u && buf[2] == 0x11u && buf[3] == 0x0Eu) {
        out->header_len  = AVCTP_HEADER_LEN;
        out->pid         = AVCTP_PID_AVRCP;
        out->payload     = buf + AVCTP_HEADER_LEN;
        out->payload_len = len - AVCTP_HEADER_LEN;
        return 0;
    }
    /* Legacy 3-octet header (AVRCP 1.3-only targets). */
    if (buf[1] == 0x11u && buf[2] == 0x0Eu) {
        out->header_len  = AVCTP_HEADER_LEN_LEGACY;
        out->pid         = AVCTP_PID_AVRCP;
        out->payload     = buf + AVCTP_HEADER_LEN_LEGACY;
        out->payload_len = len - AVCTP_HEADER_LEN_LEGACY;
        return 0;
    }
    /* Unknown profile: expose whichever header shape fits so the caller's
     * PID check can reject it. */
    if (len >= AVCTP_HEADER_LEN) {
        out->header_len  = AVCTP_HEADER_LEN;
        out->pid         = (uint16_t)(((uint16_t)buf[2] << 8) | buf[3]);
        out->payload     = buf + AVCTP_HEADER_LEN;
        out->payload_len = len - AVCTP_HEADER_LEN;
    } else {
        out->header_len  = AVCTP_HEADER_LEN_LEGACY;
        out->pid         = (uint16_t)(((uint16_t)buf[1] << 8) | buf[2]);
        out->payload     = buf + AVCTP_HEADER_LEN_LEGACY;
        out->payload_len = len - AVCTP_HEADER_LEN_LEGACY;
    }
    return 0;
}

int avctp_build_header_len(uint8_t *buf, size_t len, uint8_t tl,
                           uint8_t packet_type, uint8_t cr, uint16_t pid,
                           uint8_t header_len)
{
    if (buf == NULL) {
        return -1;
    }
    if (header_len != AVCTP_HEADER_LEN &&
        header_len != AVCTP_HEADER_LEN_LEGACY) {
        return -1;
    }
    if (len < header_len) {
        return -1;
    }
    buf[0] = (uint8_t)(((tl & 0x0F) << 4) |
                       ((packet_type & 0x03) << 2) |
                       ((cr & 0x01) << 1));
    if (header_len == AVCTP_HEADER_LEN_LEGACY) {
        buf[1] = (uint8_t)((pid >> 8) & 0xFF);
        buf[2] = (uint8_t)(pid & 0xFF);
    } else {
        buf[1] = 0x00u;
        buf[2] = (uint8_t)((pid >> 8) & 0xFF);
        buf[3] = (uint8_t)(pid & 0xFF);
    }
    return 0;
}

int avctp_build_header(uint8_t *buf, size_t len, uint8_t tl,
                       uint8_t packet_type, uint8_t cr, uint16_t pid)
{
    return avctp_build_header_len(buf, len, tl, packet_type, cr, pid,
                                  AVCTP_HEADER_LEN);
}

int avc_parse_header(const uint8_t *buf, size_t len, uint8_t *ctype,
                     uint8_t *subunit_type, uint8_t *subunit_id,
                     uint8_t *opcode)
{
    if (buf == NULL || len < AVC_HEADER_LEN) {
        return -1;
    }
    if (ctype != NULL) {
        *ctype = (uint8_t)(buf[0] & 0x0F);
    }
    if (subunit_type != NULL) {
        *subunit_type = (uint8_t)((buf[1] >> 3) & 0x1F);
    }
    if (subunit_id != NULL) {
        *subunit_id = (uint8_t)(buf[1] & 0x07);
    }
    if (opcode != NULL) {
        *opcode = buf[2];
    }
    return 0;
}

int avc_build_header(uint8_t *buf, size_t len, uint8_t ctype,
                     uint8_t subunit_type, uint8_t subunit_id, uint8_t opcode)
{
    if (buf == NULL || len < AVC_HEADER_LEN) {
        return -1;
    }
    buf[0] = (uint8_t)(ctype & 0x0F);
    buf[1] = (uint8_t)(((subunit_type & 0x1F) << 3) | (subunit_id & 0x07));
    buf[2] = opcode;
    return 0;
}

int avrcp_parse_pdu(const uint8_t *buf, size_t len, avrcp_msg_t *out)
{
    uint16_t params_len;

    if (buf == NULL || out == NULL) {
        return -1;
    }
    if (len < AVRCP_HEADER_LEN) {
        return -1;
    }
    if (buf[0] != 0x00 || buf[1] != 0x19 || buf[2] != 0x58) {
        return -1;
    }
    params_len = (uint16_t)(((uint16_t)buf[5] << 8) | buf[6]);
    if (len < AVRCP_HEADER_LEN + (size_t)params_len) {
        return -1;
    }
    memcpy(out->company_id, buf, 3);
    out->pdu_id = buf[3];
    out->packet_type = (uint8_t)(buf[4] & 0x03);
    out->params = buf + AVRCP_HEADER_LEN;
    out->params_len = params_len;
    return 0;
}

int avrcp_build_vendordep_len(uint8_t *out, size_t len, uint8_t tl, uint8_t cr,
                              uint8_t ctype, uint8_t pdu_id,
                              uint8_t packet_type, const uint8_t *params,
                              size_t params_len, uint8_t header_len)
{
    size_t need = (size_t)header_len + AVC_HEADER_LEN + AVRCP_HEADER_LEN +
                  params_len;
    size_t off = 0;

    if (out == NULL || (params == NULL && params_len != 0)) {
        return -1;
    }
    if (header_len != AVCTP_HEADER_LEN &&
        header_len != AVCTP_HEADER_LEN_LEGACY) {
        return -1;
    }
    if (params_len > 0xFFFFu || len < need) {
        return -1;
    }

    if (avctp_build_header_len(out, len, tl, AVCTP_PKT_SINGLE, cr,
                               AVCTP_PID_AVRCP, header_len) != 0) {
        return -1;
    }
    off += header_len;

    if (avc_build_header(out + off, len - off, ctype, AVC_SUBUNIT_PANEL, 0,
                         AVC_OP_VENDORDEP) != 0) {
        return -1;
    }
    off += AVC_HEADER_LEN;

    out[off++] = 0x00;
    out[off++] = 0x19;
    out[off++] = 0x58;
    out[off++] = pdu_id;
    out[off++] = (uint8_t)(packet_type & 0x03);
    out[off++] = (uint8_t)((params_len >> 8) & 0xFF);
    out[off++] = (uint8_t)(params_len & 0xFF);
    if (params_len != 0) {
        memcpy(out + off, params, params_len);
        off += params_len;
    }
    return (int)off;
}

int avrcp_build_vendordep(uint8_t *out, size_t len, uint8_t tl, uint8_t cr,
                          uint8_t ctype, uint8_t pdu_id, uint8_t packet_type,
                          const uint8_t *params, size_t params_len)
{
    return avrcp_build_vendordep_len(out, len, tl, cr, ctype, pdu_id,
                                     packet_type, params, params_len,
                                     AVCTP_HEADER_LEN);
}
