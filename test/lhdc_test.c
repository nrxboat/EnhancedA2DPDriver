/*=============================================================================
 * lhdc_test.c — user-mode smoke/rate test for the vendored LHDC V5 encoder.
 *
 * Uses the same build configuration as the driver (LHDCV5_NO_MALLOC=1,
 * LHDCV5_MAX_SAMPLE_RATE=96000) and static context allocation, so this also
 * exercises the kernel-facing API surface: setup_mem, init, block size,
 * encode, bitrate switch and the 96 kHz cap.
 *===========================================================================*/

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <math.h>

#include "lhdcv5_enc.h"

static int g_fail = 0;

static void check(int cond, const char *what)
{
    printf("    %-60s %s\n", what, cond ? "ok" : "FAIL");
    if (!cond) g_fail++;
}

static void fill_sine(uint8_t *pcm, unsigned samples, unsigned bits,
                      unsigned rate, unsigned frame_index)
{
    unsigned i;

    for (i = 0; i < samples; i++) {
        double t = (double)(frame_index * samples + i) / (double)rate;
        double s = 12000.0 * sin(2.0 * 3.14159265358979 * 1000.0 * t);
        int v = (int)s;

        if (bits == 16) {
            int16_t s16 = (int16_t)v;
            pcm[i * 2] = (uint8_t)(s16 & 0xFF);
            pcm[i * 2 + 1] = (uint8_t)((uint16_t)s16 >> 8);
        } else {
            int32_t s24 = (int32_t)v << 8;
            pcm[i * 3] = (uint8_t)(s24 & 0xFF);
            pcm[i * 3 + 1] = (uint8_t)((s24 >> 8) & 0xFF);
            pcm[i * 3 + 2] = (uint8_t)((s24 >> 16) & 0xFF);
        }
    }
}

static void run_case(const char *name, unsigned rate, unsigned bits,
                     unsigned quality, unsigned interval_ms, unsigned frames)
{
    size_t ctx_size = lhdcv5_enc_context_size();
    void *mem = NULL;
    lhdcv5_enc_t *enc;
    uint32_t block = 0;
    uint32_t written, out_frames;
    int32_t rc;
    unsigned f;
    unsigned packets = 0;
    unsigned total_frames = 0;
    unsigned total_bytes = 0;
    unsigned max_bytes = 0;
    uint8_t *pcm = NULL;
    uint8_t out[4096];
    size_t pcm_bytes;
    const uint32_t mtu = 658;   /* 672 L2CAP MTU - 12 RTP - 2 LHDC header */

    printf("\n[%s] rate=%u bits=%u quality=%u interval=%ums frames=%u\n",
           name, rate, bits, quality, interval_ms, frames);

    mem = malloc(ctx_size + 8);
    check(mem != NULL, "malloc context");
    if (mem == NULL) return;
    memset(mem, 0, ctx_size + 8);
    {
        void *aligned = (void *)(((uintptr_t)mem + 7u) & ~(uintptr_t)7u);
        enc = lhdcv5_enc_setup_mem(aligned, LHDC_VERSION_1);
    }
    check(enc != NULL, "lhdcv5_enc_setup_mem");
    if (enc == NULL) { free(mem); return; }

    rc = lhdcv5_enc_init_encoder(enc, rate, bits, quality, mtu, interval_ms);
    check(rc == LHDC_FRET_SUCCESS, "lhdcv5_enc_init_encoder");
    if (rc != LHDC_FRET_SUCCESS) { free(mem); return; }

    rc = lhdcv5_enc_get_block_size(enc, &block);
    check(rc == LHDC_FRET_SUCCESS && block != 0, "get_block_size");
    check((rate == 192000 && block == 960) ||
          (rate == 96000 && block == 480) ||
          (rate < 96000 && block == 240),
          "block size matches 5 ms at the requested rate");
    if (block == 0) { free(mem); return; }

    pcm_bytes = (size_t)block * 2u * (bits / 8u);
    pcm = malloc(pcm_bytes);
    check(pcm != NULL, "malloc PCM frame");
    if (pcm == NULL) { free(mem); return; }

    for (f = 0; f < frames; f++) {
        fill_sine(pcm, block, bits, rate, f);
        written = 0;
        out_frames = 0;
        rc = lhdcv5_enc_encode(enc, pcm, pcm_bytes, out, sizeof(out),
                               &written, &out_frames);
        if (rc != LHDC_FRET_SUCCESS) {
            printf("    encode failed at frame %u: rc=%d\n", f, rc);
            g_fail++;
            break;
        }
        if (written > 0) {
            packets++;
            total_bytes += written;
            total_frames += out_frames;
            if (written > max_bytes) max_bytes = written;
            if (written > mtu) {
                printf("    packet %u written=%u exceeds encoder MTU %u\n",
                       f, written, mtu);
                g_fail++;
            }
        }
        if (f == frames / 2) {
            uint32_t kbps = 0;
            rc = lhdcv5_enc_set_bitrate_index(enc, LHDC_QUALITY_MID, true);
            check(rc == LHDC_FRET_SUCCESS, "mid-stream set_bitrate_index(MID)");
            rc = lhdcv5_enc_get_last_bitrate(enc, &kbps);
            check(rc == LHDC_FRET_SUCCESS && kbps != 0,
                  "get_last_bitrate after switch");
        }
    }

    {
        double secs = (double)((unsigned long long)frames * block) / (double)rate;
        double kbps = (double)total_bytes * 8.0 / secs / 1000.0;
        printf("    packets=%u frames=%u bytes=%u max_pkt=%u measured=%.0f kbps\n",
               packets, total_frames, total_bytes, max_bytes, kbps);
        check(total_frames <= frames && total_frames + 2 >= frames,
              "every input frame emitted or still queued");
        check(packets > 0, "produced at least one packet");
        check(kbps > 200.0 && kbps < 1200.0,
              "measured bitrate is in the encoder's expected band");
    }

    free(pcm);
    free(mem);
}

int main(void)
{
    size_t ctx_size;

    printf("=== LHDC V5 encoder smoke test (NO_MALLOC, max 192 kHz) ===\n");

    ctx_size = lhdcv5_enc_context_size();
    printf("context size = %u bytes (expected ~117 KB at 192 kHz cap)\n",
           (unsigned)ctx_size);
    check(ctx_size > 100000u && ctx_size < 140000u,
          "context size is the 192 kHz-capable build");

    run_case("48k/16 400k 20ms", 48000, 16, LHDC_QUALITY_LOW,
             LHDC_ENC_INTERVAL_20MS, 400);
    run_case("96k/24 1000k 10ms", 96000, 24, LHDC_QUALITY_HIGH1,
             LHDC_ENC_INTERVAL_10MS, 200);
    run_case("192k/24 1000k 10ms", 192000, 24, LHDC_QUALITY_HIGH1,
             LHDC_ENC_INTERVAL_10MS, 100);

    {
        size_t sz = lhdcv5_enc_context_size();
        void *mem = malloc(sz + 8);
        lhdcv5_enc_t *enc;
        int32_t rc = LHDC_FRET_ERROR;

        printf("\n[invalid rate] 384 kHz must be rejected\n");
        check(mem != NULL, "malloc context");
        if (mem != NULL) {
            void *aligned = (void *)(((uintptr_t)mem + 7u) & ~(uintptr_t)7u);
            enc = lhdcv5_enc_setup_mem(aligned, LHDC_VERSION_1);
            if (enc != NULL) {
                rc = lhdcv5_enc_init_encoder(enc, 384000, 24,
                                             LHDC_QUALITY_HIGH1,
                                             LHDC_MTU_2MBPS,
                                             LHDC_ENC_INTERVAL_20MS);
            }
            check(rc != LHDC_FRET_SUCCESS, "384 kHz rejected");
            free(mem);
        }
    }

    printf("\n=== %s (%d failing check%s) ===\n",
           g_fail ? "LHDC TEST FAILURES" : "all LHDC checks passed",
           g_fail, g_fail == 1 ? "" : "s");
    return g_fail ? 1 : 0;
}
