/*=============================================================================
 * sbc_packet_check.c — offline check of one captured A2DP media packet.
 *
 * Field-by-field dump of an RTP packet produced by the driver's audio pump,
 * so the bytes can be verified against A2DP 1.3.2 §4.3 / Appendix B without
 * trusting the driver's own decoder.
 *
 * usage: sbc_packet_check <packet.bin> [caps-hex]
 *   caps-hex = the M2Caps dword as recorded by the driver (optional).
 *===========================================================================*/

#include "sbc.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* CRC-8 per A2DP 1.3.2 Figure 12.2: the data bit is XORed with b7 first, and
 * that result feeds T0 and the T4/T3/T2 taps:
 *   fb = (crc >> 7) ^ bit;  crc = (crc << 1) ^ (fb ? 0x1D : 0)
 * (see docs/code-review-2026-12-20.md R1 - the textbook form that ORs the data
 * bit in at T0 produces a different value for every frame containing a 1 bit). */
static unsigned crc_bit(unsigned crc, unsigned bit)
{
    unsigned fb = ((crc >> 7) ^ (bit & 1u)) & 1u;

    return ((crc << 1) & 0xFFu) ^ (fb ? 0x1Du : 0u);
}

static unsigned crc_bits(unsigned crc, unsigned value, int nbits)
{
    int i;

    for (i = nbits - 1; i >= 0; i--) {
        crc = crc_bit(crc, (value >> i) & 1u);
    }
    return crc;
}

/* MSB-first bit reader (UiMsbf). */
typedef struct {
    const uint8_t *buf;
    size_t bits;
    size_t pos;
} br_t;

static unsigned get_bits(br_t *r, int n)
{
    unsigned v = 0;
    int i;

    if (r->pos + (size_t)n > r->bits) {
        return 0;
    }
    for (i = 0; i < n; i++) {
        size_t b = r->pos + (size_t)i;
        v = (v << 1) | ((r->buf[b >> 3] >> (7u - (unsigned)(b & 7u))) & 1u);
    }
    r->pos += (size_t)n;
    return v;
}

static const char *cm_name(unsigned cm)
{
    switch (cm & 3u) {
    case 0: return "MONO";
    case 1: return "DUAL_CHANNEL";
    case 2: return "STEREO";
    default: return "JOINT_STEREO";
    }
}

static const char *sf_name(unsigned sf)
{
    switch (sf & 3u) {
    case 0: return "16000";
    case 1: return "32000";
    case 2: return "44100";
    default: return "48000";
    }
}

int main(int argc, char **argv)
{
    FILE *f;
    uint8_t pkt[512];
    size_t len;
    unsigned caps = 0;
    size_t off = 12;                    /* RTP fixed header */
    uint8_t media_hdr;
    const uint8_t *frame;
    size_t frame_len;
    unsigned sync, b1, b2, crc_field, crc_calc;
    int sf_code, cm_code, bl_code, sb_code, alloc_code, bitpool;
    int nch, nb, nblk;
    int ch, sb;
    br_t r;
    unsigned sfs[2][8];
    size_t expected;

    if (argc < 2) {
        printf("usage: sbc_packet_check <packet.bin> [caps-hex]\n");
        return 2;
    }
    if (argc >= 3) {
        caps = (unsigned)strtoul(argv[2], NULL, 16);
    }

    f = fopen(argv[1], "rb");
    if (f == NULL) {
        printf("cannot open %s\n", argv[1]);
        return 2;
    }
    len = fread(pkt, 1, sizeof(pkt), f);
    fclose(f);
    if (len < 14) {
        printf("packet too short (%u bytes)\n", (unsigned)len);
        return 1;
    }

    printf("packet %u bytes\n", (unsigned)len);
    printf("RTP  v=%u p=%u x=%u cc=%u  m=%u pt=%u  seq=%u  ts=%u  ssrc=%08X\n",
           (pkt[0] >> 6) & 3u, (pkt[0] >> 5) & 1u, (pkt[0] >> 4) & 1u, pkt[0] & 0xFu,
           (pkt[1] >> 7) & 1u, pkt[1] & 0x7Fu,
           (unsigned)((pkt[2] << 8) | pkt[3]),
           (unsigned)((pkt[4] << 24) | (pkt[5] << 16) | (pkt[6] << 8) | pkt[7]),
           (unsigned)((pkt[8] << 24) | (pkt[9] << 16) | (pkt[10] << 8) | pkt[11]));

    media_hdr = pkt[off++];
    printf("media hdr 0x%02X  F=%u S=%u L=%u RFA=%u nframes=%u\n",
           media_hdr, (media_hdr >> 7) & 1u, (media_hdr >> 6) & 1u,
           (media_hdr >> 5) & 1u, (media_hdr >> 4) & 1u, media_hdr & 0xFu);

    frame = pkt + off;
    frame_len = len - off;

    /* Everything below goes through the bit reader, in stream order. */
    r.buf = frame;
    r.bits = frame_len * 8u;
    r.pos = 0;

    sync = get_bits(&r, 8);
    b1 = get_bits(&r, 8);
    b2 = get_bits(&r, 8);
    crc_field = get_bits(&r, 8);

    sf_code = (int)((b1 >> 6) & 3u);
    bl_code = (int)((b1 >> 4) & 3u);
    cm_code = (int)((b1 >> 2) & 3u);
    alloc_code = (int)((b1 >> 1) & 1u);
    sb_code = (int)(b1 & 1u);
    bitpool = (int)b2;

    nch = (cm_code == 0) ? 1 : 2;
    nb = (sb_code == 0) ? 4 : 8;
    nblk = 4 + 4 * bl_code;

    printf("SBC frame %u bytes: sync=0x%02X sf=%s blocks=%d cm=%s alloc=%s "
           "nb=%d bitpool=%d crc=0x%02X (b1=0x%02X b2=0x%02X)\n",
           (unsigned)frame_len, sync, sf_name((unsigned)sf_code), nblk,
           cm_name((unsigned)cm_code),
           (alloc_code != 0) ? "SNR" : "LOUDNESS", nb, bitpool, crc_field, b1, b2);

    /* Appendix B 12.9. */
    if (cm_code == 0 || cm_code == 1) {
        expected = 4u + (4u * (unsigned)nb * (unsigned)nch) / 8u +
                   ((size_t)nblk * (size_t)nch * (size_t)bitpool) / 8u;
    } else {
        expected = 4u + (4u * (unsigned)nb * (unsigned)nch) / 8u +
                   ((size_t)((cm_code == 3) ? nb : 0) +
                    (size_t)nblk * (size_t)bitpool) / 8u;
    }
    printf("frame length: have %u, formula says %u  %s\n",
           (unsigned)frame_len, (unsigned)expected,
           (frame_len == expected) ? "OK" : "MISMATCH");

    crc_calc = 0x0Fu;
    crc_calc = crc_bits(crc_calc, b1, 8);
    crc_calc = crc_bits(crc_calc, b2, 8);
    if (cm_code == 3) {
        for (sb = 0; sb < nb - 1; sb++) {
            crc_calc = crc_bits(crc_calc, get_bits(&r, 1), 1);
        }
        crc_calc = crc_bits(crc_calc, get_bits(&r, 1), 1);   /* RFA */
    }
    for (ch = 0; ch < nch; ch++) {
        for (sb = 0; sb < nb; sb++) {
            sfs[ch][sb] = get_bits(&r, 4);
            crc_calc = crc_bits(crc_calc, sfs[ch][sb], 4);
        }
    }
    printf("crc: field=0x%02X computed=0x%02X  %s\n", crc_field, crc_calc,
           (crc_field == crc_calc) ? "OK" : "MISMATCH");

    for (ch = 0; ch < nch; ch++) {
        printf("scale factors ch%d:", ch);
        for (sb = 0; sb < nb; sb++) {
            printf(" %X(%ld)", sfs[ch][sb],
                   (long)sbc_scale_factor_table[sfs[ch][sb]]);
        }
        printf("\n");
    }

    if (caps != 0) {
        printf("M2Caps 0x%08X: sampling_freq=0x%02X channel_mode=0x%02X "
               "block_length=0x%02X subbands=0x%X allocation=0x%X\n",
               caps, (caps >> 24) & 0xFFu, (caps >> 16) & 0xFFu,
               (caps >> 8) & 0xFFu, (caps >> 4) & 0xFu, caps & 0xFu);
    }

    printf("audio payload bits available after header+SF: %u\n",
           (unsigned)(r.bits - r.pos));
    return 0;
}
