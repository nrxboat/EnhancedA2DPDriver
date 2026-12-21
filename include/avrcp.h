/*=============================================================================
 * avrcp.h — AVCTP / AVRCP framing helpers (clean-room from public Bluetooth
 * AVCTP 1.4 and AVRCP 1.4/1.6 specifications).
 *
 * The transport layer (L2CAP PSM 0x17) lives in the kernel AvrcpSession; this
 * header only builds and parses the small wire frames so they can be tested
 * byte-for-byte in user mode.
 *===========================================================================*/

#ifndef EAD_AVRCP_H
#define EAD_AVRCP_H

#include <stdint.h>
#include <stddef.h>

#ifdef __cplusplus
extern "C" {
#endif

/*-----------------------------------------------------------------------------
 * AVCTP header: 4 octets (AVCTP 1.3+, used by AVRCP 1.4+ and absolute volume)
 *   octet 0: Transaction Label (7-4) | Packet Type (3-2) | C/R (1) | IPID (0)
 *   octet 1: reserved (0x00)
 *   octets 2-3: Profile Identifier, big-endian (0x110E for AVRCP)
 *
 * AVCTP 1.2 / AVRCP 1.3-only devices use the legacy 3-octet header where the
 * profile identifier sits in octets 1-2.  We always transmit the 4-octet form
 * and accept both on receive.
 *---------------------------------------------------------------------------*/
#define AVCTP_HEADER_LEN        4u
#define AVCTP_HEADER_LEN_LEGACY 3u
#define AVCTP_PID_AVRCP         0x110Eu
#define AVCTP_PKT_SINGLE        0u
#define AVCTP_PKT_START         1u
#define AVCTP_PKT_CONTINUE      2u
#define AVCTP_PKT_END           3u
#define AVCTP_CR_COMMAND        0u
#define AVCTP_CR_RESPONSE       1u

typedef struct {
    uint8_t        transaction_label;
    uint8_t        packet_type;
    uint8_t        cr;
    uint8_t        ipid;
    uint16_t       pid;
    uint8_t        header_len;   /* 4 or 3 (legacy) */
    const uint8_t *payload;
    size_t         payload_len;
} avctp_msg_t;

int avctp_parse_header(const uint8_t *buf, size_t len, avctp_msg_t *out);
int avctp_build_header(uint8_t *buf, size_t len, uint8_t tl,
                       uint8_t packet_type, uint8_t cr, uint16_t pid);
int avctp_build_header_len(uint8_t *buf, size_t len, uint8_t tl,
                           uint8_t packet_type, uint8_t cr, uint16_t pid,
                           uint8_t header_len);

/*-----------------------------------------------------------------------------
 * AV/C header: 3 octets
 *   octet 0: ctype (3-0) | reserved (7-4)
 *   octet 1: subunit_type (7-3) | subunit_id (2-0)
 *   octet 2: opcode
 *---------------------------------------------------------------------------*/
#define AVC_HEADER_LEN          3u
#define AVC_CTYPE_CONTROL       0x0u
#define AVC_CTYPE_STATUS        0x1u
#define AVC_CTYPE_NOTIFY        0x3u
#define AVC_CTYPE_NOT_IMPLEMENTED 0x8u
#define AVC_CTYPE_ACCEPTED      0x9u
#define AVC_CTYPE_REJECTED      0xAu
#define AVC_CTYPE_STABLE        0xCu
#define AVC_CTYPE_CHANGED       0xDu
#define AVC_CTYPE_INTERIM       0xFu

#define AVC_SUBUNIT_PANEL       0x09u
#define AVC_OP_VENDORDEP        0x00u
#define AVC_OP_UNITINFO         0x30u
#define AVC_OP_SUBUNITINFO      0x31u
#define AVC_OP_PASSTHROUGH      0x7Cu
#define AVC_PASSTHROUGH_RELEASE 0x80u

/* Passthrough operation IDs (7-bit). */
#define AVC_OP_VOLUME_UP        0x41u
#define AVC_OP_VOLUME_DOWN      0x42u
#define AVC_OP_MUTE             0x43u
#define AVC_OP_PLAY             0x44u
#define AVC_OP_STOP             0x45u
#define AVC_OP_PAUSE            0x46u
#define AVC_OP_FORWARD          0x4Bu
#define AVC_OP_BACKWARD         0x4Cu
#define AVC_OP_REWIND           0x48u
#define AVC_OP_FAST_FORWARD     0x49u

int avc_parse_header(const uint8_t *buf, size_t len, uint8_t *ctype,
                     uint8_t *subunit_type, uint8_t *subunit_id,
                     uint8_t *opcode);
int avc_build_header(uint8_t *buf, size_t len, uint8_t ctype,
                     uint8_t subunit_type, uint8_t subunit_id, uint8_t opcode);

/*-----------------------------------------------------------------------------
 * AVRCP vendor-dependent frame: 7-octet header + params
 *   octets 0-2: Company ID 00 19 58 (Bluetooth SIG)
 *   octet 3:    PDU ID
 *   octet 4:    packet type (1-0) | reserved (7-2)
 *   octets 5-6: parameter length, big-endian
 *   octet 7...: parameters
 *---------------------------------------------------------------------------*/
#define AVRCP_HEADER_LEN        7u
#define AVRCP_PDU_GET_CAPABILITIES       0x10u
#define AVRCP_PDU_LIST_PLAYER_ATTRIBUTES 0x11u
#define AVRCP_PDU_LIST_PLAYER_VALUES     0x12u
#define AVRCP_PDU_GET_CURRENT_PLAYER_VALUE 0x13u
#define AVRCP_PDU_SET_PLAYER_VALUE       0x14u
#define AVRCP_PDU_GET_PLAYER_ATTRIBUTE_TEXT 0x15u
#define AVRCP_PDU_GET_PLAYER_VALUE_TEXT  0x16u
#define AVRCP_PDU_INFORM_DISPLAYABLE_CHARSET 0x17u
#define AVRCP_PDU_INFORM_BATTERY_STATUS_OF_CT 0x18u
#define AVRCP_PDU_GET_ELEMENT_ATTRIBUTES 0x20u
#define AVRCP_PDU_GET_PLAY_STATUS        0x30u
#define AVRCP_PDU_REGISTER_NOTIFICATION  0x31u
#define AVRCP_PDU_REQUEST_CONTINUING     0x40u
#define AVRCP_PDU_ABORT_CONTINUING       0x41u
#define AVRCP_PDU_SET_ABSOLUTE_VOLUME    0x50u
#define AVRCP_PDU_GENERAL_REJECT         0xA0u

#define AVRCP_PACKET_SINGLE     0u
#define AVRCP_PACKET_START      1u
#define AVRCP_PACKET_CONTINUE   2u
#define AVRCP_PACKET_END        3u

#define AVRCP_CAP_COMPANY_ID       0x02u
#define AVRCP_CAP_EVENTS_SUPPORTED 0x03u

#define AVRCP_EVENT_PLAYBACK_STATUS_CHANGED 0x01u
#define AVRCP_EVENT_TRACK_CHANGED           0x02u
#define AVRCP_EVENT_TRACK_REACHED_END       0x03u
#define AVRCP_EVENT_TRACK_REACHED_START     0x04u
#define AVRCP_EVENT_PLAYBACK_POS_CHANGED    0x05u
#define AVRCP_EVENT_BATT_STATUS_CHANGED     0x06u
#define AVRCP_EVENT_SYSTEM_STATUS_CHANGED   0x07u
#define AVRCP_EVENT_SETTINGS_CHANGED        0x08u
#define AVRCP_EVENT_NOW_PLAYING_CHANGED     0x09u
#define AVRCP_EVENT_AVAILABLE_PLAYERS_CHANGED 0x0Au
#define AVRCP_EVENT_ADDRESSED_PLAYER_CHANGED 0x0Bu
#define AVRCP_EVENT_UIDS_CHANGED            0x0Cu
#define AVRCP_EVENT_VOLUME_CHANGED          0x0Du

#define AVRCP_STATUS_INVALID_COMMAND 0x00u
#define AVRCP_STATUS_INVALID_PARAM   0x01u
#define AVRCP_STATUS_PARAM_NOT_FOUND 0x02u
#define AVRCP_STATUS_INTERNAL_ERROR  0x03u
#define AVRCP_STATUS_SUCCESS         0x04u

typedef struct {
    uint8_t        company_id[3];
    uint8_t        pdu_id;
    uint8_t        packet_type;
    const uint8_t *params;
    size_t         params_len;
} avrcp_msg_t;

int avrcp_parse_pdu(const uint8_t *buf, size_t len, avrcp_msg_t *out);

/* Build a complete AVCTP + AV/C vendor-dependent + AVRCP frame. */
int avrcp_build_vendordep(uint8_t *out, size_t len, uint8_t tl, uint8_t cr,
                          uint8_t ctype, uint8_t pdu_id, uint8_t packet_type,
                          const uint8_t *params, size_t params_len);
int avrcp_build_vendordep_len(uint8_t *out, size_t len, uint8_t tl, uint8_t cr,
                              uint8_t ctype, uint8_t pdu_id,
                              uint8_t packet_type, const uint8_t *params,
                              size_t params_len, uint8_t header_len);

#ifdef __cplusplus
}
#endif

#endif /* EAD_AVRCP_H */
