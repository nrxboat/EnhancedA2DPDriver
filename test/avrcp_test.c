/*=============================================================================
 * avrcp_test.c — byte-literal tests for include/avrcp.h / src/avrcp.c.
 *===========================================================================*/

#include <stdio.h>
#include <string.h>
#include "avrcp.h"

static int g_fail;

static void check(int cond, const char *what)
{
    printf("    %-58s %s\n", what, cond ? "ok" : "FAIL");
    if (!cond) {
        g_fail++;
    }
}

static void test_build(void)
{
    uint8_t out[64];
    static const uint8_t get_caps[15] = {
        0x10, 0x00, 0x11, 0x0E,
        0x01, 0x48, 0x00,
        0x00, 0x19, 0x58, 0x10, 0x00, 0x00, 0x01, 0x03
    };
    static const uint8_t reg_notify[19] = {
        0x20, 0x00, 0x11, 0x0E,
        0x03, 0x48, 0x00,
        0x00, 0x19, 0x58, 0x31, 0x00, 0x00, 0x05,
        0x0D, 0x00, 0x00, 0x00, 0x00
    };
    static const uint8_t set_vol[15] = {
        0x30, 0x00, 0x11, 0x0E,
        0x00, 0x48, 0x00,
        0x00, 0x19, 0x58, 0x50, 0x00, 0x00, 0x01, 0x50
    };
    static const uint8_t interim[16] = {
        0x22, 0x00, 0x11, 0x0E,
        0x0F, 0x48, 0x00,
        0x00, 0x19, 0x58, 0x31, 0x00, 0x00, 0x02,
        0x0D, 0x64
    };
    static const uint8_t get_caps_param[1] = { AVRCP_CAP_EVENTS_SUPPORTED };
    static const uint8_t reg_param[5] = {
        AVRCP_EVENT_VOLUME_CHANGED, 0, 0, 0, 0
    };
    static const uint8_t vol_param[1] = { 0x50 };
    static const uint8_t interim_param[2] = {
        AVRCP_EVENT_VOLUME_CHANGED, 0x64
    };
    int n;

    printf("\n[1] AVCTP/AVRCP frame builders (4-byte AVCTP 1.3+ header)\n");

    n = avrcp_build_vendordep(out, sizeof(out), 1, AVCTP_CR_COMMAND,
                              AVC_CTYPE_STATUS, AVRCP_PDU_GET_CAPABILITIES,
                              AVRCP_PACKET_SINGLE, get_caps_param, 1);
    check(n == 15 && memcmp(out, get_caps, sizeof(get_caps)) == 0,
          "GetCapabilities(EVENTS_SUPPORTED) matches literal");

    n = avrcp_build_vendordep(out, sizeof(out), 2, AVCTP_CR_COMMAND,
                              AVC_CTYPE_NOTIFY, AVRCP_PDU_REGISTER_NOTIFICATION,
                              AVRCP_PACKET_SINGLE, reg_param, 5);
    check(n == 19 && memcmp(out, reg_notify, sizeof(reg_notify)) == 0,
          "RegisterNotification(VOLUME_CHANGED) matches literal");

    n = avrcp_build_vendordep(out, sizeof(out), 3, AVCTP_CR_COMMAND,
                              AVC_CTYPE_CONTROL, AVRCP_PDU_SET_ABSOLUTE_VOLUME,
                              AVRCP_PACKET_SINGLE, vol_param, 1);
    check(n == 15 && memcmp(out, set_vol, sizeof(set_vol)) == 0,
          "SetAbsoluteVolume(0x50) matches literal");

    n = avrcp_build_vendordep(out, sizeof(out), 2, AVCTP_CR_RESPONSE,
                              AVC_CTYPE_INTERIM, AVRCP_PDU_REGISTER_NOTIFICATION,
                              AVRCP_PACKET_SINGLE, interim_param, 2);
    check(n == 16 && memcmp(out, interim, sizeof(interim)) == 0,
          "RegisterNotification INTERIM response matches literal");

    check(avrcp_build_vendordep(out, 14, 1, 0, AVC_CTYPE_STATUS,
                                AVRCP_PDU_GET_CAPABILITIES, 0,
                                get_caps_param, 1) < 0,
          "short output buffer is refused");
}

static void test_parse(void)
{
    static const uint8_t frame[15] = {
        0x10, 0x00, 0x11, 0x0E,
        0x01, 0x48, 0x00,
        0x00, 0x19, 0x58, 0x10, 0x00, 0x00, 0x01, 0x03
    };
    static const uint8_t bad_company[15] = {
        0x10, 0x00, 0x11, 0x0E,
        0x01, 0x48, 0x00,
        0x00, 0x19, 0x59, 0x10, 0x00, 0x00, 0x01, 0x03
    };
    /* Headset (TG) -> controller passthrough PLAY press, 4-byte header. */
    static const uint8_t passthrough4[9] = {
        0x00, 0x00, 0x11, 0x0E,
        0x00, 0x48, 0x7C, 0x44, 0x00
    };
    /* Legacy 3-byte header (AVRCP 1.3-only target) with the same command. */
    static const uint8_t passthrough3[8] = {
        0x00, 0x11, 0x0E,
        0x00, 0x48, 0x7C, 0x44, 0x00
    };
    /* 4-byte header VOLUME_CHANGED CHANGED response from the target. */
    static const uint8_t vol_changed4[16] = {
        0x22, 0x00, 0x11, 0x0E,
        0x0D, 0x48, 0x00,
        0x00, 0x19, 0x58, 0x31, 0x00, 0x00, 0x02,
        0x0D, 0x64
    };
    avctp_msg_t avctp;
    avrcp_msg_t avrcp;
    uint8_t ctype = 0, stype = 0, sid = 0, opcode = 0;

    printf("\n[2] AVCTP/AVRCP frame parsers\n");

    check(avctp_parse_header(frame, sizeof(frame), &avctp) == 0,
          "4-byte AVCTP header parses");
    check(avctp.transaction_label == 1 && avctp.packet_type == 0 &&
          avctp.cr == 0 && avctp.pid == AVCTP_PID_AVRCP &&
          avctp.header_len == 4,
          "AVCTP fields decoded (TL=1, single, command, PID=0x110E, 4B)");
    check(avctp.payload_len == sizeof(frame) - AVCTP_HEADER_LEN,
          "AVCTP payload length is len - 4");

    check(avc_parse_header(avctp.payload, avctp.payload_len, &ctype,
                           &stype, &sid, &opcode) == 0,
          "AV/C header parses");
    check(ctype == AVC_CTYPE_STATUS && stype == AVC_SUBUNIT_PANEL &&
          sid == 0 && opcode == AVC_OP_VENDORDEP,
          "AV/C fields decoded (STATUS, PANEL, VENDORDEP)");

    check(avrcp_parse_pdu(avctp.payload + AVC_HEADER_LEN,
                          avctp.payload_len - AVC_HEADER_LEN, &avrcp) == 0,
          "AVRCP PDU parses");
    check(avrcp.pdu_id == AVRCP_PDU_GET_CAPABILITIES &&
          avrcp.params_len == 1 && avrcp.params[0] == 0x03,
          "AVRCP fields decoded (pdu=0x10, params={0x03})");

    check(avrcp_parse_pdu(avctp.payload + AVC_HEADER_LEN,
                          avctp.payload_len - AVC_HEADER_LEN - 1,
                          &avrcp) < 0,
          "truncated params are refused");
    check(avrcp_parse_pdu(bad_company + AVCTP_HEADER_LEN + AVC_HEADER_LEN,
                          sizeof(bad_company) - AVCTP_HEADER_LEN - AVC_HEADER_LEN,
                          &avrcp) < 0,
          "non-Bluetooth-SIG company ID is refused");

    check(avctp_parse_header(passthrough4, sizeof(passthrough4), &avctp) == 0 &&
          avctp.header_len == 4 && avctp.pid == AVCTP_PID_AVRCP &&
          avctp.payload_len == 5,
          "TG passthrough 4-byte frame header parses");
    check(avc_parse_header(avctp.payload, avctp.payload_len, &ctype,
                           &stype, &sid, &opcode) == 0 &&
          ctype == AVC_CTYPE_CONTROL && opcode == AVC_OP_PASSTHROUGH &&
          avctp.payload[3] == 0x44 && avctp.payload[4] == 0x00,
          "TG passthrough frame carries PLAY press + length 0");

    check(avctp_parse_header(passthrough3, sizeof(passthrough3), &avctp) == 0 &&
          avctp.header_len == 3 && avctp.pid == AVCTP_PID_AVRCP &&
          avctp.payload_len == 5,
          "legacy 3-byte passthrough header still parses");
    check(avc_parse_header(avctp.payload, avctp.payload_len, &ctype,
                           &stype, &sid, &opcode) == 0 &&
          ctype == AVC_CTYPE_CONTROL && opcode == AVC_OP_PASSTHROUGH &&
          avctp.payload[3] == 0x44,
          "legacy 3-byte payload decodes identically");

    check(avctp_parse_header(vol_changed4, sizeof(vol_changed4), &avctp) == 0 &&
          avctp.header_len == 4 && avctp.cr == AVCTP_CR_RESPONSE &&
          avctp.transaction_label == 2,
          "VOLUME_CHANGED 4-byte response header parses");
    check(avc_parse_header(avctp.payload, avctp.payload_len, &ctype,
                           &stype, &sid, &opcode) == 0 &&
          ctype == AVC_CTYPE_CHANGED && opcode == AVC_OP_VENDORDEP &&
          avrcp_parse_pdu(avctp.payload + AVC_HEADER_LEN,
                          avctp.payload_len - AVC_HEADER_LEN, &avrcp) == 0 &&
          avrcp.pdu_id == AVRCP_PDU_REGISTER_NOTIFICATION &&
          avrcp.params_len == 2 && avrcp.params[0] == AVRCP_EVENT_VOLUME_CHANGED &&
          avrcp.params[1] == 0x64,
          "VOLUME_CHANGED response carries event + volume 0x64");
}

int main(void)
{
    printf("=== AVCTP/AVRCP framing tests ===\n");
    test_build();
    test_parse();
    if (g_fail != 0) {
        printf("FAILED: %d check(s)\n", g_fail);
        return 1;
    }
    printf("PASS: avrcp framing tests\n");
    return 0;
}
