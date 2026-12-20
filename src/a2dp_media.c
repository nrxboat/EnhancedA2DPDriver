/*=============================================================================
 * a2dp_media.c — A2DP media packet formation.
 *
 * Implements Figures 4.2/4.3 of A2DP 1.3.2 (pages 22-23) over the RFC 3550
 * fixed (12-byte) RTP header.  Pure byte arithmetic; no allocation, no
 * runtime dependencies, so it moves into the kernel unchanged.
 *===========================================================================*/

#include "a2dp_media.h"

#include <string.h>

/* RFC 3550 §5.1 fixed header, no CSRCs, no extension, no padding.
 * M bit is 0 for A2DP (§4.3.3.3), X is 0 (§4.3.3.4). */
static void rtp_write_header(uint8_t *p, const a2dp_media_t *m)
{
    p[0]  = 0x80;                                   /* V=2, P=0, X=0, CC=0 */
    p[1]  = (uint8_t)(m->payload_type & 0x7Fu);     /* M=0 | PT */
    p[2]  = (uint8_t)(m->seq >> 8);
    p[3]  = (uint8_t)(m->seq & 0xFFu);
    p[4]  = (uint8_t)(m->timestamp >> 24);
    p[5]  = (uint8_t)((m->timestamp >> 16) & 0xFFu);
    p[6]  = (uint8_t)((m->timestamp >> 8) & 0xFFu);
    p[7]  = (uint8_t)(m->timestamp & 0xFFu);
    p[8]  = (uint8_t)(m->ssrc >> 24);
    p[9]  = (uint8_t)((m->ssrc >> 16) & 0xFFu);
    p[10] = (uint8_t)((m->ssrc >> 8) & 0xFFu);
    p[11] = (uint8_t)(m->ssrc & 0xFFu);
}

/* Figure 4.3: F | S | L | RFA | number_of_frames (4 bits). */
static uint8_t media_payload_header(int fragmented, int start, int last,
                                    unsigned count)
{
    uint8_t b = (uint8_t)(count & 0x0Fu);

    if (fragmented) {
        b = (uint8_t)(b | 0x80u);
    }
    if (start) {
        b = (uint8_t)(b | 0x40u);
    }
    if (last) {
        b = (uint8_t)(b | 0x20u);
    }
    /* bit 4 is RFA, always zero */
    return b;
}

void a2dp_media_init(a2dp_media_t *m, uint16_t mtu, uint8_t payload_type,
                     uint32_t ssrc, uint16_t samples_per_frame)
{
    memset(m, 0, sizeof(*m));
    m->mtu = mtu;
    m->payload_type = payload_type;
    m->ssrc = ssrc;
    m->samples_per_frame = samples_per_frame;
}

size_t a2dp_media_packet_count(const a2dp_media_t *m, size_t sbc_len)
{
    size_t chunk;
    size_t n;

    if (m == NULL || sbc_len == 0 || m->mtu <= A2DP_MEDIA_OVERHEAD) {
        return 0;
    }
    if (sbc_len + A2DP_MEDIA_OVERHEAD <= (size_t)m->mtu) {
        return 1;
    }

    chunk = (size_t)m->mtu - A2DP_MEDIA_OVERHEAD;
    n = (sbc_len + chunk - 1) / chunk;
    return (n > A2DP_MAX_FRAGMENTS) ? 0 : n;
}

int a2dp_media_pack_frame(a2dp_media_t *m, const uint8_t *sbc, size_t sbc_len,
                          uint8_t *out, size_t out_cap,
                          a2dp_pkt_desc_t *descs, size_t max_desc,
                          size_t *n_desc_out)
{
    size_t n;
    size_t chunk;
    size_t src = 0;
    size_t pos = 0;
    size_t i;
    const int fragmented = 0;

    if (m == NULL || sbc == NULL || sbc_len == 0 ||
        out == NULL || descs == NULL || n_desc_out == NULL) {
        return -1;
    }

    n = a2dp_media_packet_count(m, sbc_len);
    if (n == 0 || n > max_desc) {
        return -1;
    }

    chunk = (size_t)m->mtu - A2DP_MEDIA_OVERHEAD;
    if (n * A2DP_MEDIA_OVERHEAD + sbc_len > out_cap) {
        return -1;
    }

    (void)fragmented;

    for (i = 0; i < n; i++) {
        size_t take = sbc_len - src;
        uint8_t *p = out + pos;
        int split = (n > 1);
        unsigned count = (unsigned)((n > 1) ? (n - i) : 1u);

        if (take > chunk) {
            take = chunk;
        }

        rtp_write_header(p, m);
        p[A2DP_RTP_HDR_LEN] = media_payload_header(split,
                                                   split && (i == 0),
                                                   split && (i == n - 1),
                                                   count);
        memcpy(p + A2DP_MEDIA_OVERHEAD, sbc + src, take);

        descs[i].offset = (uint16_t)pos;
        descs[i].len = (uint16_t)(A2DP_MEDIA_OVERHEAD + take);

        pos += A2DP_MEDIA_OVERHEAD + take;
        src += take;

        m->seq = (uint16_t)(m->seq + 1u);
    }

    if (src != sbc_len) {
        return -1;          /* cannot happen: chunk*n >= sbc_len by construction */
    }

    /* §4.3.3.1: the timestamp belongs to the first SBC frame; the next frame
     * advances it by the frame's sample count (per channel). */
    m->timestamp += m->samples_per_frame;
    *n_desc_out = n;
    return 0;
}

int a2dp_media_pack_sbc_frames(a2dp_media_t *m, const uint8_t *frames,
                               size_t frame_len, unsigned frame_count,
                               uint8_t *out, size_t out_cap, size_t *out_len)
{
    size_t payload;
    size_t total;

    if (m == NULL || frames == NULL || frame_len == 0 ||
        out == NULL || out_len == NULL) {
        return -1;
    }
    if (frame_count == 0 || frame_count > 15u) {
        return -1;
    }

    payload = frame_len * frame_count;
    if (payload / frame_len != frame_count) {
        return -1;
    }
    total = A2DP_MEDIA_OVERHEAD + payload;
    if (total > (size_t)m->mtu || total > out_cap) {
        return -1;
    }

    rtp_write_header(out, m);
    out[A2DP_RTP_HDR_LEN] = media_payload_header(0, 0, 0, frame_count);
    memcpy(out + A2DP_MEDIA_OVERHEAD, frames, payload);

    m->seq = (uint16_t)(m->seq + 1u);
    m->timestamp += (uint32_t)frame_count * (uint32_t)m->samples_per_frame;
    *out_len = total;
    return 0;
}

int a2dp_media_pack_ldac(a2dp_media_t *m, const uint8_t *ldac, size_t ldac_len,
                         unsigned frame_num, uint8_t *out, size_t out_cap,
                         size_t *out_len)
{
    size_t total;

    if (m == NULL || ldac == NULL || ldac_len == 0 ||
        out == NULL || out_len == NULL) {
        return -1;
    }
    if (frame_num == 0 || frame_num > A2DP_LDAC_MAX_FRAMES) {
        return -1;
    }

    total = A2DP_RTP_HDR_LEN + A2DP_LDAC_MEDIA_HDR_LEN + ldac_len;
    if (total > (size_t)m->mtu || total > out_cap) {
        return -1;
    }

    rtp_write_header(out, m);
    /* F=0 S=0 L=0 (whole frames, no fragmentation) | number of frames */
    out[A2DP_RTP_HDR_LEN] = media_payload_header(0, 0, 0, frame_num);
    memcpy(out + A2DP_RTP_HDR_LEN + A2DP_LDAC_MEDIA_HDR_LEN, ldac, ldac_len);

    m->seq = (uint16_t)(m->seq + 1u);
    m->timestamp += (uint32_t)frame_num * (uint32_t)m->samples_per_frame;
    *out_len = total;
    return 0;
}

int a2dp_media_pack_lhdc(a2dp_media_t *m, const uint8_t *lhdc, size_t lhdc_len,
                         unsigned frame_count, uint8_t *out, size_t out_cap,
                         size_t *out_len)
{
    size_t total;

    if (m == NULL || lhdc == NULL || lhdc_len == 0 ||
        out == NULL || out_len == NULL) {
        return -1;
    }
    if (frame_count == 0 || frame_count > A2DP_LHDC_MAX_FRAMES) {
        return -1;
    }

    total = A2DP_RTP_HDR_LEN + A2DP_LHDC_MEDIA_HDR_LEN + lhdc_len;
    if (total > (size_t)m->mtu || total > out_cap) {
        return -1;
    }

    rtp_write_header(out, m);
    /* byte 0: latency (bits 1:0 = 0) | frame_count (bits 7:2) */
    out[A2DP_RTP_HDR_LEN] =
        (uint8_t)(((frame_count & 0x3Fu) << 2) | 0u);
    /* byte 1: per-packet media sequence number */
    out[A2DP_RTP_HDR_LEN + 1u] = m->media_seq++;
    memcpy(out + A2DP_RTP_HDR_LEN + A2DP_LHDC_MEDIA_HDR_LEN, lhdc, lhdc_len);

    m->seq = (uint16_t)(m->seq + 1u);
    m->timestamp += (uint32_t)frame_count * (uint32_t)m->samples_per_frame;
    *out_len = total;
    return 0;
}
