/*=============================================================================
 * resample_test.c — user-mode tests for include/pcm_resample.h.
 *
 * Verifies the integer decimation factor rules and the in-place boxcar
 * decimator for 16/24/32-bit PCM (including negative rounding and extreme
 * 32-bit values that would overflow a 32-bit accumulator).
 *===========================================================================*/

#include <stdio.h>
#include <stdint.h>
#include <string.h>
#include "pcm_resample.h"

static int g_failures;

static void check_int(const char *what, int got, int want)
{
    if (got != want) {
        printf("FAIL %s: got %d, want %d\n", what, got, want);
        g_failures++;
    }
}

static void put16(uint8_t *p, int16_t v)
{
    uint16_t u = (uint16_t)v;

    p[0] = (uint8_t)(u & 0xFF);
    p[1] = (uint8_t)((u >> 8) & 0xFF);
}

static int16_t get16(const uint8_t *p)
{
    return (int16_t)((uint16_t)p[0] | ((uint16_t)p[1] << 8));
}

static void put24(uint8_t *p, int32_t v)
{
    p[0] = (uint8_t)(v & 0xFF);
    p[1] = (uint8_t)((v >> 8) & 0xFF);
    p[2] = (uint8_t)((v >> 16) & 0xFF);
}

static int32_t get24(const uint8_t *p)
{
    return (int32_t)p[0] | ((int32_t)p[1] << 8) |
           ((int32_t)(int8_t)p[2] << 16);
}

static void put32(uint8_t *p, int32_t v)
{
    uint32_t u = (uint32_t)v;

    p[0] = (uint8_t)(u & 0xFF);
    p[1] = (uint8_t)((u >> 8) & 0xFF);
    p[2] = (uint8_t)((u >> 16) & 0xFF);
    p[3] = (uint8_t)((u >> 24) & 0xFF);
}

static int32_t get32(const uint8_t *p)
{
    uint32_t u = (uint32_t)p[0] | ((uint32_t)p[1] << 8) |
                 ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);

    return (int32_t)u;
}

static void test_factor(void)
{
    check_int("44100->44100", (int)EadDecimationFactor(44100, 44100), 1);
    check_int("48000->48000", (int)EadDecimationFactor(48000, 48000), 1);
    check_int("192000->192000", (int)EadDecimationFactor(192000, 192000), 1);
    check_int("192000->96000", (int)EadDecimationFactor(192000, 96000), 2);
    check_int("192000->48000", (int)EadDecimationFactor(192000, 48000), 4);
    check_int("96000->48000", (int)EadDecimationFactor(96000, 48000), 2);
    check_int("88200->44100", (int)EadDecimationFactor(88200, 44100), 2);
    check_int("384000->48000", (int)EadDecimationFactor(384000, 48000), 8);
    check_int("432000->48000", (int)EadDecimationFactor(432000, 48000), 0);
    check_int("192000->44100", (int)EadDecimationFactor(192000, 44100), 0);
    check_int("44100->48000", (int)EadDecimationFactor(44100, 48000), 0);
    check_int("44100->96000", (int)EadDecimationFactor(44100, 96000), 0);
    check_int("0->48000", (int)EadDecimationFactor(0, 48000), 0);
    check_int("48000->0", (int)EadDecimationFactor(48000, 0), 0);
}

static void test_16_stereo_factor2(void)
{
    /* 4 input frames -> 2 output frames. */
    uint8_t buf[4 * 2 * 2];
    static const int16_t in[8] = {
        100, -100, 200, -200, -1, 3, -3, 1
    };
    size_t i;

    for (i = 0; i < 8; i++) {
        put16(buf + i * 2, in[i]);
    }
    EadDecimatePcm(buf, 2, 2, 16, 2);
    check_int("16 f0 L", get16(buf + 0), 150);
    check_int("16 f0 R", get16(buf + 2), -150);
    check_int("16 f1 L", get16(buf + 4), -2);
    check_int("16 f1 R", get16(buf + 6), 2);
}

static void test_24_stereo_factor4(void)
{
    uint8_t buf[4 * 2 * 3];
    static const int32_t in[8] = {
        1000000, -1000000, 1000002, -1000002,
        1000004, -1000004, 1000006, -1000006
    };
    size_t i;

    for (i = 0; i < 8; i++) {
        put24(buf + i * 3, in[i]);
    }
    EadDecimatePcm(buf, 1, 2, 24, 4);
    check_int("24 avg L", get24(buf + 0), 1000003);
    check_int("24 avg R", get24(buf + 3), -1000003);
}

static void test_24_rounding(void)
{
    /* Positive sum 7 / 4 -> 2 (round half away from zero). */
    uint8_t pos[4 * 3];
    /* Negative sum -7 / 4 -> -2. */
    uint8_t neg[4 * 3];
    static const int32_t p[4] = { 1, 2, 2, 2 };
    static const int32_t n[4] = { -1, -2, -2, -2 };
    size_t i;

    for (i = 0; i < 4; i++) {
        put24(pos + i * 3, p[i]);
        put24(neg + i * 3, n[i]);
    }
    EadDecimatePcm(pos, 1, 1, 24, 4);
    EadDecimatePcm(neg, 1, 1, 24, 4);
    check_int("24 round +7/4", get24(pos), 2);
    check_int("24 round -7/4", get24(neg), -2);
}

static void test_32_extreme_factor8(void)
{
    /* 8 frames of +/- 2e9 must not overflow a 32-bit sum. */
    uint8_t buf[8 * 2 * 4];
    size_t i;

    for (i = 0; i < 8; i++) {
        put32(buf + (i * 2 + 0) * 4, (i & 1) ? 2000000000 : -2000000000);
        put32(buf + (i * 2 + 1) * 4, 2147483647);
    }
    EadDecimatePcm(buf, 1, 2, 32, 8);
    check_int("32 extreme L", get32(buf + 0), 0);
    check_int("32 extreme R", get32(buf + 4), 2147483647);
}

static void test_16_ramp_inplace_factor4(void)
{
    /* 32 input frames -> 8 output frames; output f is the average of
     * 4f..4f+3 = 4f + 1.5, rounded half away from zero to 4f + 2. */
    uint8_t buf[32 * 2];
    uint32_t f;

    for (f = 0; f < 32; f++) {
        put16(buf + f * 2, (int16_t)f);
    }
    EadDecimatePcm(buf, 8, 1, 16, 4);
    for (f = 0; f < 8; f++) {
        char name[32];
        int got = get16(buf + f * 2);
        int want = (int)(4 * f + 2);

        snprintf(name, sizeof(name), "16 ramp f%u", f);
        check_int(name, got, want);
    }
}

int main(void)
{
    test_factor();
    test_16_stereo_factor2();
    test_24_stereo_factor4();
    test_24_rounding();
    test_32_extreme_factor8();
    test_16_ramp_inplace_factor4();

    if (g_failures != 0) {
        printf("FAILED: %d check(s)\n", g_failures);
        return 1;
    }
    printf("PASS: resample tests\n");
    return 0;
}
