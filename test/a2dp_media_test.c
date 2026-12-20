/*=============================================================================
 * a2dp_media_test.c — byte-literal checks for A2DP media packet formation.
 *
 * Every expected byte below is derived by hand from A2DP 1.3.2 Figures 4.2 /
 * 4.3 (pages 22-23) and RFC 3550 §5.1, not from the implementation.
 *
 * The RTP header layout used here is the plain 12-byte fixed header:
 *   0x80 | PT | seq(2) | timestamp(4) | ssrc(4)      all big-endian
 * and the media payload header is F S L RFA | nrof_frames, MSB first.
 *===========================================================================*/

#include "a2dp_media.h"
#include "sbc.h"

#include <stdio.h>
#include <string.h>

static int failures;

#define CHECK(cond, fmt, ...)                                       \
    do {                                                            \
        if (!(cond)) {                                              \
            printf("[FAIL] " fmt "\n", ##__VA_ARGS__);              \
            failures++;                                             \
        }                                                           \
    } while (0)

/* A recognisable payload: byte i = (uint8_t)(i * 7 + 3). */
static void fill_pattern(uint8_t *buf, size_t n)
{
    size_t i;

    for (i = 0; i < n; i++) {
        buf[i] = (uint8_t)(i * 7u + 3u);
    }
}

static int verify_rtp_header(const uint8_t *p, uint8_t pt, uint16_t seq,
                             uint32_t ts, uint32_t ssrc)
{
    CHECK(p[0] == 0x80u, "RTP b0 = 0x%02X, expected 0x80 (V=2, no P/X/CC)", p[0]);
    CHECK(p[1] == pt, "RTP b1 = 0x%02X, expected PT 0x%02X (marker 0)", p[1], pt);
    CHECK(p[2] == (uint8_t)(seq >> 8) && p[3] == (uint8_t)seq,
          "RTP seq bytes %02X %02X, expected %02X %02X",
          p[2], p[3], (unsigned)(seq >> 8), (unsigned)(seq & 0xFF));
    CHECK(p[4] == (uint8_t)(ts >> 24) && p[5] == (uint8_t)(ts >> 16) &&
          p[6] == (uint8_t)(ts >> 8) && p[7] == (uint8_t)ts,
          "RTP timestamp not big-endian %08X", ts);
    CHECK(p[8] == (uint8_t)(ssrc >> 24) && p[9] == (uint8_t)(ssrc >> 16) &&
          p[10] == (uint8_t)(ssrc >> 8) && p[11] == (uint8_t)ssrc,
          "RTP SSRC not big-endian %08X", ssrc);
    return failures;
}

/*--- 1. one complete frame, no fragmentation -------------------------------*/
static void test_single_packet(void)
{
    a2dp_media_t m;
    uint8_t sbc[119];
    uint8_t out[256];
    a2dp_pkt_desc_t descs[4];
    size_t nd = 0;
    size_t total = 0;
    size_t i;

    a2dp_media_init(&m, 672, 0x60, 0x11223344u, 128);
    fill_pattern(sbc, sizeof(sbc));

    CHECK(a2dp_media_packet_count(&m, sizeof(sbc)) == 1,
          "packet_count(119 @ mtu 672) != 1");
    CHECK(a2dp_media_pack_frame(&m, sbc, sizeof(sbc), out, sizeof(out),
                                descs, 4, &nd) == 0,
          "pack_frame failed");
    CHECK(nd == 1, "nd = %u, expected 1", (unsigned)nd);
    CHECK(descs[0].len == 12 + 1 + 119, "packet length %u, expected 132",
          (unsigned)descs[0].len);

    verify_rtp_header(out + descs[0].offset, 0x60, 0, 0, 0x11223344u);
    /* F=0 S=0 L=0 RFA=0 number_of_frames=1 -> 0x01 */
    CHECK(out[descs[0].offset + 12] == 0x01u,
          "payload header 0x%02X, expected 0x01 (one complete frame)",
          out[descs[0].offset + 12]);
    CHECK(memcmp(out + descs[0].offset + 13, sbc, 119) == 0,
          "payload bytes differ from the encoded frame");

    CHECK(m.seq == 1, "seq after one frame = %u, expected 1", m.seq);
    CHECK(m.timestamp == 128, "timestamp after one frame = %u, expected 128",
          m.timestamp);

    (void)total;
    (void)i;
}

/*--- 2. fragmentation: equal-sized fragments except the last ---------------*/
static void test_fragmentation(void)
{
    a2dp_media_t m;
    uint8_t sbc[119];
    uint8_t out[512];
    a2dp_pkt_desc_t descs[8];
    size_t nd = 0;
    size_t i;
    size_t src = 0;
    /* mtu 64 -> 64 - 13 = 51 payload bytes per fragment; ceil(119/51) = 3. */
    const unsigned expect_len[3] = { 64, 64, 30 };
    const uint8_t expect_hdr[3] = { 0xC3, 0x82, 0xA1 };

    a2dp_media_init(&m, 64, 0x60, 0xAABBCCDDu, 128);
    fill_pattern(sbc, sizeof(sbc));

    CHECK(a2dp_media_packet_count(&m, sizeof(sbc)) == 3,
          "packet_count(119 @ mtu 64) != 3");
    CHECK(a2dp_media_pack_frame(&m, sbc, sizeof(sbc), out, sizeof(out),
                                descs, 8, &nd) == 0,
          "fragmented pack_frame failed");
    CHECK(nd == 3, "nd = %u, expected 3", (unsigned)nd);

    for (i = 0; i < nd; i++) {
        const uint8_t *p = out + descs[i].offset;

        CHECK(descs[i].len == expect_len[i],
              "fragment %u length %u, expected %u",
              (unsigned)i, (unsigned)descs[i].len, expect_len[i]);
        CHECK(p[12] == expect_hdr[i],
              "fragment %u header 0x%02X, expected 0x%02X",
              (unsigned)i, p[12], expect_hdr[i]);
        /* all fragments share the timestamp of the frame (§4.3.3.1) */
        CHECK(p[4] == 0 && p[5] == 0 && p[6] == 0 && p[7] == 0,
              "fragment %u timestamp not the frame's", (unsigned)i);
        CHECK(p[2] == 0 && p[3] == (uint8_t)i,
              "fragment %u seq %02X %02X, expected 0x%02X",
              (unsigned)i, p[2], p[3], (unsigned)i);
        /* reassembled payload must equal the original frame */
        CHECK(memcmp(p + 13, sbc + src, descs[i].len - 13) == 0,
              "fragment %u payload mismatch", (unsigned)i);
        src += descs[i].len - 13;
    }
    CHECK(src == sizeof(sbc), "reassembled %u bytes, expected %u",
          (unsigned)src, (unsigned)sizeof(sbc));
    CHECK(m.seq == 3, "seq after fragmentation = %u, expected 3", m.seq);
    CHECK(m.timestamp == 128, "timestamp advanced once per frame, not per packet");
}

/*--- 3. exact fit at the MTU boundary and the 15-fragment cap --------------*/
static void test_limits(void)
{
    a2dp_media_t m;
    uint8_t sbc[256];
    uint8_t out[1024];
    a2dp_pkt_desc_t descs[16];
    size_t nd = 0;

    /* frame + overhead == mtu: still a single, complete packet */
    a2dp_media_init(&m, 132, 0x60, 1, 128);
    fill_pattern(sbc, 119);
    CHECK(a2dp_media_packet_count(&m, 119) == 1, "exact-fit frame was fragmented");
    CHECK(a2dp_media_pack_frame(&m, sbc, 119, out, sizeof(out), descs, 16, &nd) == 0 &&
          nd == 1, "exact-fit frame did not pack as one packet");

    /* a 4-bit counter cannot describe more than 15 fragments */
    a2dp_media_init(&m, 21, 0x60, 1, 128);      /* 8 payload bytes each */
    fill_pattern(sbc, 200);                     /* needs 25 */
    CHECK(a2dp_media_packet_count(&m, 200) == 0, "25-fragment split was accepted");
    CHECK(a2dp_media_pack_frame(&m, sbc, 200, out, sizeof(out), descs, 16, &nd) != 0,
          "25-fragment split was packed");

    /* degenerate inputs */
    a2dp_media_init(&m, 13, 0x60, 1, 128);
    CHECK(a2dp_media_packet_count(&m, 1) == 0, "mtu <= overhead was accepted");
    CHECK(a2dp_media_pack_frame(&m, sbc, 0, out, sizeof(out), descs, 16, &nd) != 0,
          "empty frame was packed");
}

/*--- 4. sequence/timestamp continuity across frames -----------------------*/
static void test_stream_continuity(void)
{
    a2dp_media_t m;
    uint8_t sbc[119];
    uint8_t out[256];
    a2dp_pkt_desc_t descs[4];
    size_t nd = 0;
    int f;

    a2dp_media_init(&m, 672, 0x60, 0x01020304u, 128);
    fill_pattern(sbc, sizeof(sbc));

    for (f = 0; f < 3; f++) {
        CHECK(a2dp_media_pack_frame(&m, sbc, sizeof(sbc), out, sizeof(out),
                                    descs, 4, &nd) == 0 && nd == 1,
              "frame %d did not pack", f);
        verify_rtp_header(out, 0x60, (uint16_t)f, (uint32_t)(f * 128),
                          0x01020304u);
    }
    printf("[ok]   12-byte RTP header, payload header bits, single/fragment"
           " layouts, seq/timestamp continuity\n");
}

/*--- 4b. multiple complete SBC frames in one packet (Figure 4.2(a)) -------*/
static void test_sbc_multi_frame(void)
{
    a2dp_media_t m;
    uint8_t frames[2 * 117];
    uint8_t out[256];
    size_t len = 0;

    a2dp_media_init(&m, 672, 0x60, 0x11223344u, 128);
    fill_pattern(frames, sizeof(frames));

    CHECK(a2dp_media_pack_sbc_frames(&m, frames, 117, 2, out, sizeof(out), &len) == 0,
          "two-frame SBC packet did not pack");
    CHECK(len == 12 + 1 + 2 * 117, "two-frame SBC length %u, expected 247",
          (unsigned)len);
    verify_rtp_header(out, 0x60, 0, 0, 0x11223344u);
    CHECK(out[12] == 0x02u, "payload header 0x%02X, expected 0x02 (two frames)",
          out[12]);
    CHECK(memcmp(out + 13, frames, sizeof(frames)) == 0,
          "concatenated SBC frames differ from input");
    CHECK(m.seq == 1 && m.timestamp == 256,
          "two-frame SBC seq/ts = %u/%u, expected 1/256", m.seq, m.timestamp);

    CHECK(a2dp_media_pack_sbc_frames(&m, frames, 117, 0, out, sizeof(out), &len) != 0,
          "zero-frame SBC packet was accepted");
    CHECK(a2dp_media_pack_sbc_frames(&m, frames, 117, 16, out, sizeof(out), &len) != 0,
          "16-frame SBC packet was accepted");
    CHECK(a2dp_media_pack_sbc_frames(&m, frames, 117, 2, out, 246, &len) != 0,
          "SBC packet exceeding the output buffer was accepted");
    CHECK(m.seq == 1 && m.timestamp == 256,
          "rejected multi-frame SBC packets advanced seq/timestamp");

    printf("[ok]   multi-frame SBC packet: RTP + count header + N frames,"
           " timestamp per frame\n");
}

/*--- 5. LDAC vendor payload: 12 + 1 + N, timestamp per LDAC frame ---------*/
static void test_ldac_packet(void)
{
    a2dp_media_t m;
    uint8_t ldac[660];          /* two 330-byte HQ frames at 44.1 kHz */
    uint8_t out[700];
    size_t len = 0;

    a2dp_media_init(&m, 679, 0x60, 0x55667788u, 128);
    fill_pattern(ldac, sizeof(ldac));

    CHECK(a2dp_media_pack_ldac(&m, ldac, sizeof(ldac), 2,
                               out, sizeof(out), &len) == 0,
          "LDAC packet did not pack");
    CHECK(len == 12 + 1 + 660, "LDAC packet length %u, expected 673",
          (unsigned)len);
    verify_rtp_header(out, 0x60, 0, 0, 0x55667788u);
    /* F=0 S=0 L=0, number of frames = 2 -> 0x02 */
    CHECK(out[12] == 0x02u, "LDAC payload header 0x%02X, expected 0x02",
          out[12]);
    CHECK(memcmp(out + 13, ldac, sizeof(ldac)) == 0,
          "LDAC frame bytes differ from the encoder output");
    CHECK(m.seq == 1, "LDAC seq = %u, expected 1", m.seq);
    CHECK(m.timestamp == 256, "LDAC timestamp = %u, expected 256", m.timestamp);

    CHECK(a2dp_media_pack_ldac(&m, ldac, sizeof(ldac), 2,
                               out, sizeof(out), &len) == 0,
          "second LDAC packet did not pack");
    verify_rtp_header(out, 0x60, 1, 256, 0x55667788u);
    CHECK(m.timestamp == 512, "LDAC timestamp after two packets = %u",
          m.timestamp);

    /* Rejections must not advance the stream state. */
    a2dp_media_init(&m, 679, 0x60, 1, 128);
    CHECK(a2dp_media_pack_ldac(&m, ldac, sizeof(ldac), 0,
                               out, sizeof(out), &len) != 0,
          "zero LDAC frame count was accepted");
    CHECK(a2dp_media_pack_ldac(&m, ldac, sizeof(ldac), 16,
                               out, sizeof(out), &len) != 0,
          "16-frame LDAC packet was accepted");
    CHECK(a2dp_media_pack_ldac(&m, ldac, sizeof(ldac), 2,
                               out, 672, &len) != 0,
          "LDAC packet exceeding the output buffer was accepted");
    CHECK(m.seq == 0 && m.timestamp == 0,
          "rejected LDAC packets advanced seq/timestamp");

    printf("[ok]   LDAC vendor packet: RTP + 1-byte payload header + frames,"
           " per-frame timestamp\n");
}

static void test_lhdc_packet(void)
{
    a2dp_media_t m;
    uint8_t lhdc[500];
    uint8_t out[700];
    size_t len = 0;

    a2dp_media_init(&m, 672, 0x60, 0x12345678u, 240);
    fill_pattern(lhdc, sizeof(lhdc));

    CHECK(a2dp_media_pack_lhdc(&m, lhdc, sizeof(lhdc), 2,
                               out, sizeof(out), &len) == 0,
          "LHDC packet did not pack");
    CHECK(len == 12 + 2 + 500, "LHDC packet length %u, expected 514",
          (unsigned)len);
    verify_rtp_header(out, 0x60, 0, 0, 0x12345678u);
    CHECK(out[12] == 0x08u, "LHDC payload byte0 0x%02X, expected 0x08",
          out[12]);
    CHECK(out[13] == 0x00u, "LHDC payload byte1 0x%02X, expected 0x00",
          out[13]);
    CHECK(memcmp(out + 14, lhdc, sizeof(lhdc)) == 0,
          "LHDC frame bytes differ from the encoder output");
    CHECK(m.seq == 1, "LHDC RTP seq = %u, expected 1", m.seq);
    CHECK(m.timestamp == 480, "LHDC timestamp = %u, expected 480", m.timestamp);

    CHECK(a2dp_media_pack_lhdc(&m, lhdc, sizeof(lhdc), 1,
                               out, sizeof(out), &len) == 0,
          "second LHDC packet did not pack");
    verify_rtp_header(out, 0x60, 1, 480, 0x12345678u);
    CHECK(out[12] == 0x04u, "LHDC frame_count 1 -> byte0 0x04, got 0x%02X",
          out[12]);
    CHECK(out[13] == 0x01u, "LHDC media seq = 1, got %u", out[13]);
    CHECK(m.timestamp == 720, "LHDC timestamp after two packets = %u",
          m.timestamp);

    a2dp_media_init(&m, 672, 0x60, 1, 240);
    CHECK(a2dp_media_pack_lhdc(&m, lhdc, sizeof(lhdc), 0,
                               out, sizeof(out), &len) != 0,
          "zero LHDC frame count was accepted");
    CHECK(a2dp_media_pack_lhdc(&m, lhdc, sizeof(lhdc), 64,
                               out, sizeof(out), &len) != 0,
          "64-frame LHDC packet was accepted");
    CHECK(a2dp_media_pack_lhdc(&m, lhdc, sizeof(lhdc), 2,
                               out, 513, &len) != 0,
          "LHDC packet exceeding the output buffer was accepted");
    CHECK(m.seq == 0 && m.timestamp == 0 && m.media_seq == 0,
          "rejected LHDC packets advanced stream state");

    printf("[ok]   LHDC V5 packet: RTP + 2-byte payload header + frames,"
           " media sequence number\n");
}

int main(void)
{
    printf("A2DP media packet formation test (A2DP 1.3.2 Figures 4.2/4.3)\n");
    printf("-----------------------------------------------------------\n");

    test_single_packet();
    test_fragmentation();
    test_limits();
    test_stream_continuity();
    test_sbc_multi_frame();
    test_ldac_packet();
    test_lhdc_packet();

    printf("-----------------------------------------------------------\n");
    if (failures != 0) {
        printf("%d CHECK(S) FAILED\n", failures);
        return 1;
    }
    printf("all media packet checks passed\n");
    return 0;
}
