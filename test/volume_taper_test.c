/*=============================================================================
 * volume_taper_test.c — checks for include/volume_taper.h.
 *===========================================================================*/

#include <stdio.h>
#include "volume_taper.h"

static int g_fail;

static void check(int cond, const char *what)
{
    printf("    %-58s %s\n", what, cond ? "ok" : "FAIL");
    if (!cond) {
        g_fail++;
    }
}

int main(void)
{
    long l;
    long p;
    int i;
    long prev = EAD_VOLUME_MIN_LEVEL - 1;

    printf("=== volume taper tests ===\n");

    check(ead_volume_percent_to_level(0) == EAD_VOLUME_MIN_LEVEL,
          "0% maps to -96 dB");
    check(ead_volume_percent_to_level(100000) == 0,
          "100% maps to 0 dB");
    l = ead_volume_percent_to_level(50000);
    check(l < -9L * 65536L && l > -12L * 65536L,
          "50% maps near -10.5 dB");
    l = ead_volume_percent_to_level(10000);
    check(l < -33L * 65536L && l > -36L * 65536L,
          "10% maps near -34.8 dB");

    check(ead_volume_level_to_percent(EAD_VOLUME_MIN_LEVEL) == 0,
          "min level maps to 0%");
    check(ead_volume_level_to_percent(0) == EAD_VOLUME_PERCENT_MAX,
          "0 dB maps to 100%");
    p = ead_volume_level_to_percent(ead_volume_percent_to_level(50000));
    check(p > 49500 && p < 50500, "50% level round-trips within 0.5%");

    for (i = 0; i <= 100000; i += 1000) {
        l = ead_volume_percent_to_level(i);
        if (l < prev) {
            check(0, "percent -> level is monotonic");
            break;
        }
        prev = l;
    }
    check(1, "percent -> level is monotonic");

    check(ead_volume_level_to_avrcp(0, 0) == 127,
          "0 dB -> AVRCP 127");
    check(ead_volume_level_to_avrcp(EAD_VOLUME_MIN_LEVEL, 0) == 0,
          "-96 dB -> AVRCP 0");
    check(ead_volume_level_to_avrcp(0, 1) == 0,
          "muted -> AVRCP 0");
    check(ead_volume_avrcp_to_level(127) == 0,
          "AVRCP 127 -> 0 dB");
    check(ead_volume_avrcp_to_level(0) == EAD_VOLUME_MIN_LEVEL,
          "AVRCP 0 -> -96 dB");
    l = ead_volume_avrcp_to_level(64);
    check(l < -9L * 65536L && l > -12L * 65536L,
          "AVRCP 64 -> near -10.5 dB (50% slider)");
    for (i = 0; i <= 127; i++) {
        unsigned char v = ead_volume_level_to_avrcp(ead_volume_avrcp_to_level((unsigned char)i), 0);
        if (v != i) {
            printf("    AVRCP round-trip %d -> %d\n", i, (int)v);
            g_fail++;
            break;
        }
    }
    check(1, "AVRCP 0..127 round-trips through level");

    check(ead_volume_snap_level(0) == 0, "snap keeps exact grid value");
    check(ead_volume_snap_level(EAD_VOLUME_MIN_LEVEL + EAD_VOLUME_STEP_LEVEL * 3) ==
          EAD_VOLUME_MIN_LEVEL + EAD_VOLUME_STEP_LEVEL * 3,
          "snap keeps on-grid value");
    check(ead_volume_snap_level(EAD_VOLUME_MIN_LEVEL + EAD_VOLUME_STEP_LEVEL * 3 + 1) ==
          EAD_VOLUME_MIN_LEVEL + EAD_VOLUME_STEP_LEVEL * 3,
          "snap rounds below half-step down");
    check(ead_volume_snap_level(EAD_VOLUME_MIN_LEVEL + EAD_VOLUME_STEP_LEVEL * 3 +
                                EAD_VOLUME_STEP_LEVEL / 2 + 1) ==
          EAD_VOLUME_MIN_LEVEL + EAD_VOLUME_STEP_LEVEL * 4,
          "snap rounds above half-step up");
    check(ead_volume_snap_level(EAD_VOLUME_MIN_LEVEL + 100) == EAD_VOLUME_MIN_LEVEL,
          "snap floors a small offset at the lower bound");
    check(ead_volume_snap_level(EAD_VOLUME_MIN_LEVEL + EAD_VOLUME_STEP_LEVEL / 2 + 1) ==
          EAD_VOLUME_MIN_LEVEL + EAD_VOLUME_STEP_LEVEL,
          "snap rounds past half-step at the lower bound");
    check(ead_volume_snap_level(EAD_VOLUME_STEP_LEVEL) == EAD_VOLUME_MAX_LEVEL,
          "snap clamps a positive value to the range top");
    check(ead_volume_snap_level(EAD_VOLUME_MIN_LEVEL - 12345) == EAD_VOLUME_MIN_LEVEL,
          "snap clamps below the range");
    check(ead_volume_snap_level(EAD_VOLUME_MAX_LEVEL + 12345) == EAD_VOLUME_MAX_LEVEL,
          "snap clamps above the range");
    check(ead_volume_snap_level(-1) == 0, "snap rounds -1 to grid 0");
    for (i = 0; i <= 127; i++) {
        long snapped = ead_volume_snap_level(ead_volume_avrcp_to_level((unsigned char)i));
        if (snapped % EAD_VOLUME_STEP_LEVEL != 0) {
            printf("    AVRCP %d -> off-grid level %ld\n", i, snapped);
            g_fail++;
            break;
        }
    }
    check(1, "AVRCP-derived levels stay on the BASICSUPPORT step grid");

    printf("%s\n", g_fail ? "FAILED" : "PASS: volume taper tests");
    return g_fail ? 1 : 0;
}
