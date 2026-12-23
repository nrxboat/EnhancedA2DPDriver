#include "avdtp.h"
#include <stdio.h>
#include <string.h>

static int failures = 0;
#define CHECK(c, m) do { if (!(c)) { printf("FAIL: %s\n", m); failures++; } } while (0)

int main(void)
{
    avdtp_sep_info_t seps[3];
    avdtp_discover_result_t d;
    uint8_t buf[128];
    int n;

    memset(seps, 0, sizeof(seps));
    seps[0].seid = 1; seps[0].media_type = AVDTP_MEDIA_TYPE_AUDIO; seps[0].sep_type = AVDTP_SEP_SRC;
    seps[1].seid = 2; seps[1].media_type = AVDTP_MEDIA_TYPE_AUDIO; seps[1].sep_type = AVDTP_SEP_SRC; seps[1].in_use = 1;
    seps[2].seid = 3; seps[2].media_type = AVDTP_MEDIA_TYPE_AUDIO; seps[2].sep_type = AVDTP_SEP_SRC;
    n = avdtp_build_discover_response(buf, sizeof(buf), seps, 3);
    CHECK(n == 6, "discover len 6");
    CHECK(avdtp_parse_discover_response(buf, (size_t)n, &d) == 0, "discover parse");
    CHECK(d.count == 3 && d.seps[0].seid == 1 && d.seps[1].seid == 2 && d.seps[1].in_use == 1 && d.seps[2].sep_type == AVDTP_SEP_SRC, "discover fields");

    {
        avdtp_sbc_caps_t sbc;
        avdtp_capabilities_t caps;
        memset(&sbc, 0, sizeof(sbc));
        sbc.sampling_freq = AVDTP_SBC_SF_44100 | AVDTP_SBC_SF_48000;
        sbc.channel_mode = AVDTP_SBC_CM_STEREO | AVDTP_SBC_CM_JOINT_STEREO;
        sbc.block_length = AVDTP_SBC_BL_4 | AVDTP_SBC_BL_8 | AVDTP_SBC_BL_12 | AVDTP_SBC_BL_16;
        sbc.subbands = AVDTP_SBC_SUBBANDS_4 | AVDTP_SBC_SUBBANDS_8;
        sbc.allocation = AVDTP_SBC_ALLOC_SNR | AVDTP_SBC_ALLOC_LOUDNESS;
        sbc.min_bitpool = 2; sbc.max_bitpool = 53;
        n = avdtp_build_capabilities_sbc(buf, sizeof(buf), &sbc, 1);
        CHECK(n == 2 + 2 + 8, "sbc caps len");
        CHECK(avdtp_parse_capabilities(buf, (size_t)n, &caps) == 0, "sbc caps parse");
        CHECK(caps.count == 3 && caps.caps[0].category == AVDTP_CAT_MEDIA_TRANSPORT && caps.caps[1].category == AVDTP_CAT_MEDIA_CODEC && caps.caps[2].category == AVDTP_CAT_DELAY_REPORTING, "sbc caps cats");
        CHECK(avdtp_find_sbc(&caps) != NULL, "sbc find");
        CHECK(avdtp_find_sbc(&caps)->sampling_freq == sbc.sampling_freq && avdtp_find_sbc(&caps)->channel_mode == sbc.channel_mode && avdtp_find_sbc(&caps)->max_bitpool == 53, "sbc fields");
    }
    {
        avdtp_ldac_caps_t ldac;
        avdtp_capabilities_t caps;
        memset(&ldac, 0, sizeof(ldac));
        ldac.sampling_freq = AVDTP_LDAC_SF_48000;
        ldac.channel_mode = AVDTP_LDAC_CM_STEREO;
        n = avdtp_build_capabilities_ldac(buf, sizeof(buf), &ldac, 0);
        CHECK(n == 2 + 12, "ldac caps len");
        CHECK(avdtp_parse_capabilities(buf, (size_t)n, &caps) == 0, "ldac caps parse");
        CHECK(caps.count == 2 && avdtp_find_ldac(&caps) != NULL, "ldac find");
        CHECK(avdtp_find_ldac(&caps)->sampling_freq == ldac.sampling_freq && avdtp_find_ldac(&caps)->channel_mode == ldac.channel_mode, "ldac fields");
    }
    {
        avdtp_lhdc_caps_t lhdc;
        avdtp_capabilities_t caps;
        memset(&lhdc, 0, sizeof(lhdc));
        lhdc.sampling_freq = AVDTP_LHDC_SF_48000;
        lhdc.bitrate_and_depth = AVDTP_LHDC_MIN_BITRATE_400K | AVDTP_LHDC_MAX_BITRATE_1000K | AVDTP_LHDC_DEPTH_24;
        lhdc.frame_len_and_version = AVDTP_LHDC_FRAME_CONFIG;
        lhdc.features = AVDTP_LHDC_FEATURE_LL;
        n = avdtp_build_capabilities_lhdc(buf, sizeof(buf), &lhdc, 1);
        CHECK(n == 2 + 15 + 2, "lhdc caps len");
        CHECK(avdtp_parse_capabilities(buf, (size_t)n, &caps) == 0, "lhdc caps parse");
        CHECK(caps.count == 3 && avdtp_find_lhdc(&caps) != NULL, "lhdc find");
        CHECK(avdtp_find_lhdc(&caps)->sampling_freq == lhdc.sampling_freq && avdtp_find_lhdc(&caps)->bitrate_and_depth == lhdc.bitrate_and_depth && avdtp_find_lhdc(&caps)->frame_len_and_version == lhdc.frame_len_and_version, "lhdc fields");
    }
    printf(failures == 0 ? "OK\n" : "FAILURES %d\n", failures);
    return failures ? 1 : 0;
}
