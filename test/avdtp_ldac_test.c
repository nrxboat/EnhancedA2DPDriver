/*=============================================================================
 * avdtp_ldac_test.c — user-mode verification harness.
 *
 * Three independent questions, none of which needs the kernel or Bluetooth:
 *
 *   1. Does the vendored Sony LDAC encoder actually encode?  Encode a known
 *      tone and check the output rate against the bitrate the header documents
 *      for that EQMID and sampling frequency. A wrong table or a bad build
 *      shows up as a rate that does not match.
 *
 *   2. Does avdtp.c parse the SBC capability wire format?  Fed literal bytes —
 *      not our own builder's output — because a self-consistent round-trip
 *      proves only that the two sides agree with each other.  The vector is
 *      what Microsoft's in-box stack advertises for SBC (sysvad's
 *      A2DP_SBC_MEDIA_HEADER values), so it exercises the real wire format.
 *
 *   3. Does avdtp.c interpret a vendor (LDAC) capability the way Sony's own
 *      header lays it out, including AVDTP 1.3's MediaType/codec-type header
 *      octets and the LOSC that covers them?
 *
 *   4. DISCOVER SEP records: in-use is octet 0 bit 1, TSEP is octet 1 bit 3
 *      (AVDTP 1.3 §8.6.2, Table 8.8).
 *
 *   5. SET_CONFIGURATION body against one byte literal: pins LOSC = 6, the
 *      regression this vector set was added for.
 *
 * The point is to find disagreements here, where they are cheap, instead of in
 * kernel code on real hardware.
 *===========================================================================*/

#include <stdio.h>
#include <string.h>
#include <math.h>

#include "avdtp.h"
#include "a2dp_media.h"
#include "ldacBT.h"

static int g_fail = 0;

static void check(int cond, const char *what)
{
    printf("    %-58s %s\n", what, cond ? "ok" : "FAIL");
    if (!cond) g_fail++;
}

/*-----------------------------------------------------------------------------
 * 1. LDAC encoder smoke test + rate verification
 *---------------------------------------------------------------------------*/
static void test_ldac_encoder(void)
{
    HANDLE_LDAC_BT h;
    int            rc, i, f;
    const int      sf   = 44100;
    const int      mtu  = 679;              /* LDAC's documented minimum L2CAP MTU */
    int            total_out = 0, total_frames = 0, packets = 0;
    int            min_sz = 1 << 30, max_sz = 0;

    printf("\n[1] LDAC encoder — does it encode, and at the documented rate?\n");

    h = ldacBT_get_handle();
    check(h != NULL, "ldacBT_get_handle");
    if (!h) return;

    rc = ldacBT_init_handle_encode(h, mtu, LDACBT_EQMID_HQ, LDAC_CCI_STEREO,
                                   LDACBT_SMPL_FMT_S16, sf);
    check(rc == 0, "ldacBT_init_handle_encode(HQ, STEREO, S16, 44100)");
    if (rc != 0) { ldacBT_free_handle(h); return; }

    printf("    version=%d  eqmid=%d  sf=%d\n",
           ldacBT_get_version(), ldacBT_get_eqmid(h), ldacBT_get_sampling_freq(h));

    /* Feed 400 frames of interleaved S16 stereo: 128 samples/channel each. */
    for (f = 0; f < 400; f++) {
        int16_t  pcm[LDACBT_ENC_LSU * 2];
        unsigned char stream[LDACBT_MAX_NBYTES];
        int pcm_used = 0, stream_sz = 0, frame_num = 0;

        for (i = 0; i < LDACBT_ENC_LSU; i++) {
            double t = (double)(f * LDACBT_ENC_LSU + i) / (double)sf;
            int16_t v = (int16_t)(12000.0 * sin(2.0 * 3.14159265358979 * 1000.0 * t));
            pcm[i * 2]     = v;
            pcm[i * 2 + 1] = v;
        }

        rc = ldacBT_encode(h, pcm, &pcm_used, stream, &stream_sz, &frame_num);
        if (rc != 0) { printf("    encode failed at frame %d (err=%d)\n", f, ldacBT_get_error_code(h)); g_fail++; break; }

        if (stream_sz > 0) {
            packets++;
            total_out += stream_sz;
            total_frames += frame_num;
            if (stream_sz < min_sz) min_sz = stream_sz;
            if (stream_sz > max_sz) max_sz = stream_sz;
        }
    }

    {
        /* Every 128 stereo samples at 44.1 kHz is 128/44100 s of audio. */
        double secs  = (double)(400 * LDACBT_ENC_LSU) / (double)sf;
        double kbps  = (double)total_out * 8.0 / secs / 1000.0;
        printf("    packets=%d  frames=%d  bytes=%d  sz=[%d..%d]\n",
               packets, total_frames, total_out, min_sz, max_sz);
        printf("    measured rate = %.0f kbps   (header documents 909 kbps for HQ @44.1k)\n", kbps);

        /* The encoder emits one packet per MTU's worth of frames, not one per
         * input frame: at MTU 679 it batches two 330-byte LDAC frames into a
         * single 660-byte packet. So 400 input frames legitimately produce 200
         * packets. This assertion originally expected >350 packets and failed
         * — the expectation was wrong, not the library. Assert on frame
         * accounting, which is the property that actually matters. */
        check(packets > 0 && total_frames == 400,
              "every input frame accounted for in the output");
        check(kbps > 800.0 && kbps < 1000.0, "measured rate lands in the documented HQ band");
    }

    /* Finalize: passing NULL drains the encoder's internal buffers. */
    {
        unsigned char stream[LDACBT_MAX_NBYTES];
        int pcm_used = 0, stream_sz = 0, frame_num = 0;
        rc = ldacBT_encode(h, NULL, &pcm_used, stream, &stream_sz, &frame_num);
        printf("    finalize rc=%d (drained %d bytes)\n", rc, stream_sz);
    }

    ldacBT_close_handle(h);
    ldacBT_free_handle(h);
}

/*-----------------------------------------------------------------------------
 * 2. SBC capability: parse the spec's literal wire bytes
 *
 * Element: 07 = Media Codec; 06 = LOSC (MediaType|RFA + codec type + 4 SBC
 * octets); 00 = Media Type|RFA (audio); 00 = Media Codec Type (SBC);
 * 31 = 44100|48000 plus joint stereo; 15 = 16 blocks | 8 subbands | loudness;
 * 02 53 = bitpool range 2..83.  A2DP 1.3.2 §4.3.2 / AVDTP 1.3 Table 8.52.
 *---------------------------------------------------------------------------*/
static void test_sbc_capability(void)
{
    static const uint8_t sbc_cap[] = {
        0x07, 0x06, 0x00, 0x00, 0x31, 0x15, 0x02, 0x53
    };
    avdtp_capabilities_t caps;
    const avdtp_sbc_caps_t *got;

    printf("\n[2] SBC capability — literal wire bytes, LOSC=6\n");

    check(avdtp_parse_capabilities(sbc_cap, sizeof(sbc_cap), &caps) == 0,
          "parse of the literal capability element returned 0");
    check(caps.count == 1, "exactly one capability element decoded");
    check(caps.caps[0].raw_len == 6u,
          "LOSC = 6 (MediaType + codec type + 4 SBC octets)");

    got = avdtp_find_sbc(&caps);
    check(got != NULL, "avdtp_find_sbc located the SBC capability");
    if (got) {
        check(got->sampling_freq == (AVDTP_SBC_SF_44100 | AVDTP_SBC_SF_48000),
              "sampling mask = 44100|48000 (0x3)");
        check(got->channel_mode  == AVDTP_SBC_CM_JOINT_STEREO,
              "channel mode = joint stereo (octet0 b0)");
        check(got->block_length  == AVDTP_SBC_BL_16,
              "block length = 16 (octet1 b4)");
        check(got->subbands      == AVDTP_SBC_SUBBANDS_8,
              "subbands = 8 (octet1 b2)");
        check(got->allocation    == AVDTP_SBC_ALLOC_LOUDNESS,
              "allocation = loudness (octet1 b0)");
        check(got->min_bitpool   == 2u,    "min bitpool = 2");
        check(got->max_bitpool   == 0x53u, "max bitpool = 0x53");
    }

    printf("    sf_hz(44100 bit) = %u Hz, channels(joint) = %u\n",
           avdtp_sbc_sf_hz(AVDTP_SBC_SF_44100),
           avdtp_sbc_channels(AVDTP_SBC_CM_JOINT_STEREO));

    /* A multi-bit field is a statement of what MAY be used, not a chosen
     * value; the single-value helpers must refuse it rather than guess. */
    check(avdtp_sbc_sf_hz(AVDTP_SBC_SF_44100 | AVDTP_SBC_SF_48000) == 0u,
          "multi-bit sampling mask -> 0 from the single-value helper");
}

/*-----------------------------------------------------------------------------
 * 3. LDAC vendor capability — Sony's layout inside the AVDTP element
 *---------------------------------------------------------------------------*/
static void test_ldac_capability(void)
{
    uint8_t  elem[16];
    size_t   n = 0;
    avdtp_capabilities_t     caps;
    const avdtp_vendor_caps_t *got;

    printf("\n[3] LDAC vendor capability — Sony's documented bytes in the element\n");

    /* Sony's own header (ldacBT.h) documents the LDAC codec specific IEs as:
     *
     *   [0..3] SONY ID          = 0x2D 0x01 0x00 0x00   (LDACBT_VENDOR_ID0..3)
     *   [4..5] codec ID         = 0xAA 0x00             (LDACBT_CODEC_ID0..1)
     *   [6]    sampling freq bitmask (bits 5-0)
     *   [7]    channel mode bitmask  (bits 2-0)
     *
     * The full AVDTP element wraps those: [07][LOSC][MediaType|RFA][0xFF][Sony IE].
     * LOSC = 2 (MediaType|RFA + codec type) + 8 (Sony IE) = 10. */
    const uint8_t sony_ie[8] = {
        LDACBT_VENDOR_ID0, LDACBT_VENDOR_ID1, LDACBT_VENDOR_ID2, LDACBT_VENDOR_ID3,
        LDACBT_CODEC_ID0,  LDACBT_CODEC_ID1,
        (uint8_t)(LDACBT_SAMPLING_FREQ_044100 | LDACBT_SAMPLING_FREQ_048000),
        (uint8_t)(LDACBT_CHANNEL_MODE_STEREO)
    };

    printf("    Sony documents these codec-specific IE bytes:\n      ");
    { int i; for (i = 0; i < 8; i++) printf("%02X ", sony_ie[i]); printf("\n"); }

    elem[n++] = (uint8_t)AVDTP_CAT_MEDIA_CODEC;                 /* 07 */
    elem[n++] = (uint8_t)(AVDTP_MC_HDR_LEN + sizeof(sony_ie));  /* 0x0A */
    elem[n++] = (uint8_t)(AVDTP_MEDIA_TYPE_AUDIO << 4);         /* 00 */
    elem[n++] = AVDTP_CODEC_VENDOR;                             /* 0xFF */
    memcpy(elem + n, sony_ie, sizeof(sony_ie));
    n += sizeof(sony_ie);

    check(avdtp_parse_capabilities(elem, n, &caps) == 0, "avdtp_parse_capabilities returned 0");
    check(caps.count == 1, "exactly one capability element decoded");
    check(caps.caps[0].raw_len == 10u,
          "LOSC = 10 (MediaType + codec type + Sony's 8 bytes)");

    got = avdtp_find_vendor(&caps);
    check(got != NULL, "avdtp_find_vendor located the vendor capability");

    if (got) {
        printf("    avdtp.c decodes: vendor_id=0x%08X  company_id=0x%04X  codec_id=0x%04X  payload=%u octet(s)\n",
               got->vendor_id, got->company_id, got->codec_id, (unsigned)got->payload_len);

        /* A2DP 1.3.2 §4.7.2.1: the Vendor ID is little-endian with the Company
         * ID in the low 16 bits and the high 16 bits zero. §4.7.2.2: the Codec
         * ID is its own 2-octet field after it, also little-endian. */
        check(got->vendor_id  == 0x0000012Du, "vendor_id  = 0x0000012D (LE u32; high half must be zero)");
        check(got->company_id == 0x012Du,     "company_id = 0x012D, Sony's Bluetooth Company ID");
        check(got->codec_id   == 0x00AAu,     "codec_id   = 0x00AA from the separate 2-octet field");
        check(got->payload_len == 2u,         "the 2 trailing octets are the vendor value");
        check(got->payload_len == 2u && got->payload[0] == sony_ie[6] && got->payload[1] == sony_ie[7],
              "vendor value bytes survive intact");
    }

    {
        const avdtp_ldac_caps_t *ldac = avdtp_find_ldac(&caps);
        check(ldac != NULL, "avdtp_find_ldac located the LDAC masks");
        if (ldac) {
            check(ldac->sampling_freq == (LDACBT_SAMPLING_FREQ_044100 | LDACBT_SAMPLING_FREQ_048000),
                  "LDAC sampling mask = 44100|48000 (0x30)");
            check(ldac->channel_mode == LDACBT_CHANNEL_MODE_STEREO,
                  "LDAC channel mode = stereo (0x01)");
        }
    }

    /* Same element shape, different vendor/company: not LDAC. */
    {
        static const uint8_t not_ldac[] = {
            0x07, 0x0A, 0x00, 0xFF, 0x0A, 0x01, 0x00, 0x00, 0x00, 0x00, 0x20, 0x01
        };
        avdtp_capabilities_t other;

        check(avdtp_parse_capabilities(not_ldac, sizeof(not_ldac), &other) == 0,
              "other vendor capability parses");
        check(avdtp_find_vendor(&other) != NULL, "other vendor is still found");
        check(avdtp_find_ldac(&other) == NULL,
              "avdtp_find_ldac rejects a different vendor/codec ID");
    }

    printf("    ldac_sf_hz(44100)=%u  ldac_channels(stereo)=%u\n",
           avdtp_ldac_sf_hz(AVDTP_LDAC_SF_44100),
           avdtp_ldac_channels(AVDTP_LDAC_CM_STEREO));
    check(avdtp_ldac_sf_hz(AVDTP_LDAC_SF_44100) == 44100u &&
          avdtp_ldac_sf_hz(AVDTP_LDAC_SF_48000) == 48000u &&
          avdtp_ldac_sf_hz(AVDTP_LDAC_SF_88200) == 88200u &&
          avdtp_ldac_sf_hz(AVDTP_LDAC_SF_96000) == 96000u,
          "single-bit LDAC sampling masks map to Hz");
    check(avdtp_ldac_sf_hz(AVDTP_LDAC_SF_44100 | AVDTP_LDAC_SF_48000) == 0u,
          "multi-bit LDAC sampling mask -> 0 (single-value helper)");
    check(avdtp_ldac_channels(AVDTP_LDAC_CM_STEREO) == 2u &&
          avdtp_ldac_channels(AVDTP_LDAC_CM_MONO) == 1u,
          "LDAC channel masks map to channel counts");
}

/*-----------------------------------------------------------------------------
 * 3b. LHDC V5 vendor capability: literal PipeWire/AVDTP wire bytes
 *---------------------------------------------------------------------------*/
static void test_lhdc_capability(void)
{
    static const uint8_t lhdc_elem[] = {
        0x07, 0x0D, 0x00, 0xFF,
        0x3A, 0x05, 0x00, 0x00,
        0x35, 0x4C,
        0x35, 0x06, 0x11, 0x40, 0x00
    };
    avdtp_capabilities_t caps;
    const avdtp_vendor_caps_t *vendor;
    const avdtp_lhdc_caps_t *lhdc;

    printf("\n[3b] LHDC V5 vendor capability - 11-byte vendor element, LOSC 13\n");

    check(avdtp_parse_capabilities(lhdc_elem, sizeof(lhdc_elem), &caps) == 0,
          "avdtp_parse_capabilities returned 0");
    check(caps.count == 1, "exactly one capability element decoded");
    check(caps.caps[0].raw_len == 13u,
          "LOSC = 13 (MediaType + codec type + vendor header 6 + LHDC 5)");

    vendor = avdtp_find_vendor(&caps);
    check(vendor != NULL, "avdtp_find_vendor located the vendor capability");
    if (vendor) {
        check(vendor->vendor_id == 0x0000053Au,
              "vendor_id = 0x0000053A (LE, high half zero)");
        check(vendor->company_id == 0x053Au, "company_id = 0x053A");
        check(vendor->codec_id == 0x4C35u, "codec_id = 0x4C35");
        check(vendor->payload_len == 5u, "payload_len = 5");
    }

    lhdc = avdtp_find_lhdc(&caps);
    check(lhdc != NULL, "avdtp_find_lhdc located the LHDC fields");
    if (lhdc) {
        check(lhdc->sampling_freq == 0x35u, "sampling_freq = 0x35");
        check(lhdc->bitrate_and_depth == 0x06u, "bitrate_and_depth = 0x06");
        check(lhdc->frame_len_and_version == 0x11u, "frame_len/version = 0x11");
        check(lhdc->features == 0x40u, "features = 0x40 (LL)");
        check(lhdc->reserved == 0u, "reserved = 0");
    }

    {
        static const uint8_t not_lhdc[] = {
            0x07, 0x0D, 0x00, 0xFF,
            0x2D, 0x01, 0x00, 0x00,
            0xAA, 0x00,
            0x35, 0x06, 0x11, 0x40, 0x00
        };
        avdtp_capabilities_t other;

        check(avdtp_parse_capabilities(not_lhdc, sizeof(not_lhdc), &other) == 0,
              "Sony-vendor element with LHDC-like tail parses");
        check(avdtp_find_lhdc(&other) == NULL,
              "avdtp_find_lhdc rejects a different vendor/codec ID");
    }

    check(avdtp_lhdc_sf_hz(AVDTP_LHDC_SF_44100) == 44100u &&
          avdtp_lhdc_sf_hz(AVDTP_LHDC_SF_48000) == 48000u &&
          avdtp_lhdc_sf_hz(AVDTP_LHDC_SF_96000) == 96000u &&
          avdtp_lhdc_sf_hz(AVDTP_LHDC_SF_192000) == 192000u,
          "single-bit LHDC sampling masks map to Hz");
}

/*-----------------------------------------------------------------------------
 * 4. DISCOVER SEP records — the two bit positions that were wrong
 *---------------------------------------------------------------------------*/
static void test_discover(void)
{
    /* 06 = SEID 1 << 2 | in-use << 1;  08 = TSEP sink << 3 */
    static const uint8_t sep_sink_inuse[2] = { 0x06, 0x08 };
    /* 04 = SEID 1 << 2, idle;  00 = audio source */
    static const uint8_t sep_src_idle[2]   = { 0x04, 0x00 };
    avdtp_discover_result_t r;

    printf("\n[4] DISCOVER SEP record — In Use in octet0 b1, TSEP in octet1 b3\n");

    check(avdtp_parse_discover_response(sep_sink_inuse, sizeof(sep_sink_inuse), &r) == 0,
          "parse of the sink record returned 0");
    check(r.count == 1, "one SEP decoded");
    check(r.seps[0].seid == 1u && r.seps[0].in_use == 1u, "SEID = 1, in use");
    check(r.seps[0].media_type == AVDTP_MEDIA_TYPE_AUDIO &&
          r.seps[0].sep_type == AVDTP_SEP_SNK, "media = audio, TSEP = sink");

    check(avdtp_parse_discover_response(sep_src_idle, sizeof(sep_src_idle), &r) == 0,
          "parse of the source record returned 0");
    check(r.seps[0].seid == 1u && r.seps[0].in_use == 0u, "SEID = 1, not in use");
    check(r.seps[0].media_type == AVDTP_MEDIA_TYPE_AUDIO &&
          r.seps[0].sep_type == AVDTP_SEP_SRC, "media = audio, TSEP = source");
}

/*-----------------------------------------------------------------------------
 * 5. SET_CONFIGURATION body — the whole command against one byte literal
 *---------------------------------------------------------------------------*/
static void test_set_configuration(void)
{
    /* 08 = ACP SEID 2;  04 = INT SEID 1;  01 00 = Media Transport (category
     * 0x01, LOSC 0);  07 06 ... = the SBC media codec element from test [2].
     * Category values are full octets (Table 8.47), not shifted fields. */
    static const uint8_t want[12] = {
        0x08, 0x04,
        0x01, 0x00,
        0x07, 0x06, 0x00, 0x00, 0x31, 0x15, 0x02, 0x53
    };
    uint8_t out[16];
    avdtp_sbc_caps_t sbc;
    int n;

    printf("\n[5] SET_CONFIGURATION body — LOSC = 6 end to end\n");

    sbc.sampling_freq = (uint8_t)(AVDTP_SBC_SF_44100 | AVDTP_SBC_SF_48000);
    sbc.channel_mode  = AVDTP_SBC_CM_JOINT_STEREO;
    sbc.block_length  = AVDTP_SBC_BL_16;
    sbc.subbands      = AVDTP_SBC_SUBBANDS_8;
    sbc.allocation    = AVDTP_SBC_ALLOC_LOUDNESS;
    sbc.min_bitpool   = 2;
    sbc.max_bitpool   = 0x53;

    n = avdtp_build_set_configuration_sbc(out, sizeof(out), 2, 1, &sbc);
    check(n == 12, "builder reports 12 octets");
    check(n == 12 && memcmp(out, want, sizeof(want)) == 0,
          "body matches the byte literal");
    if (n == 12 && memcmp(out, want, sizeof(want)) != 0) {
        int i;
        printf("      got:  ");
        for (i = 0; i < n; i++) printf("%02X ", out[i]);
        printf("\n      want: ");
        for (i = 0; i < 12; i++) printf("%02X ", want[i]);
        printf("\n");
    }

    /* Short-buffer refusal is part of the contract. */
    check(avdtp_build_set_configuration_sbc(out, 11, 2, 1, &sbc) == -AVDTP_ERR_BAD_LENGTH,
          "an 11-octet buffer is refused (BAD_LENGTH)");
}

/*-----------------------------------------------------------------------------
 * 5a. LDAC media packet layout: libldac output -> A2DP LDAC packet
 *
 * A2DP 1.3.2 §4.7.4 leaves the vendor payload format to the vendor.  Sony's
 * LDAC media packet is:
 *   RTP header (12) | media payload header (1: F/S/L | frame count) |
 *   LDAC transport frame 1 | LDAC transport frame 2 ...
 * where each LDAC transport frame starts with its 3-octet frame header whose
 * first octet is the sync word 0xAA.  The two 330-byte HQ frames at 44.1 kHz
 * make a 673-octet media packet, inside LDAC's 679-byte MTU.
 *---------------------------------------------------------------------------*/
static void test_ldac_packet_layout(void)
{
    HANDLE_LDAC_BT h;
    a2dp_media_t   m;
    uint8_t        out[700];
    size_t         outlen = 0;
    int            f, i;

    printf("\n[5a] LDAC packet layout — libldac stream wrapped in A2DP headers\n");

    h = ldacBT_get_handle();
    check(h != NULL, "ldacBT_get_handle");
    if (!h) return;
    check(ldacBT_init_handle_encode(h, 679, LDACBT_EQMID_HQ, LDAC_CCI_STEREO,
                                    LDACBT_SMPL_FMT_S16, 44100) == 0,
          "init LDAC handle at MTU 679, HQ, stereo, 44.1 kHz");

    a2dp_media_init(&m, 679, 96, 0x12345678u, 128);

    for (f = 0; f < 2; f++) {
        int16_t pcm[LDACBT_ENC_LSU * 2];
        unsigned char stream[LDACBT_MAX_NBYTES];
        int pcm_used = 0, stream_sz = 0, frame_num = 0;
        int rc;

        for (i = 0; i < LDACBT_ENC_LSU * 2; i++) {
            pcm[i] = (int16_t)((i & 1) ? 4000 : -4000);
        }
        rc = ldacBT_encode(h, pcm, &pcm_used, stream, &stream_sz, &frame_num);
        check(rc == 0, "ldacBT_encode call");
        if (f == 0) {
            check(stream_sz == 0, "first input frame is buffered (no packet yet)");
        } else {
            check(stream_sz == 660, "second call emits a 660-byte two-frame stream");
            check(frame_num == 2, "frame_num = 2");
            check(a2dp_media_pack_ldac(&m, stream, (size_t)stream_sz,
                                       (unsigned)frame_num, out, sizeof(out),
                                       &outlen) == 0, "a2dp_media_pack_ldac");
            check(outlen == 673, "packet length = 12 + 1 + 660 = 673");
            check(outlen == 673 && out[12] == 0x02,
                  "LDAC media payload header = 0x02 (two frames)");
            check(outlen == 673 && out[13] == 0xAA,
                  "first LDAC transport frame starts with sync 0xAA");
            check(outlen == 673 && out[13 + 330] == 0xAA,
                  "second LDAC transport frame starts at offset 330 with 0xAA");
            check(m.seq == 1 && m.timestamp == 256,
                  "RTP seq = 1, timestamp = 256 (2 frames x 128 samples)");
        }
    }

    ldacBT_close_handle(h);
    ldacBT_free_handle(h);
}

static void test_set_configuration_ldac(void)
{
    /* 08 = ACP SEID 2; 04 = INT SEID 1; 01 00 = Media Transport;
     * 07 0A = Media Codec, LOSC 10; 00 = Media Type|RFA audio;
     * FF = vendor codec; 2D 01 00 00 = Sony company 0x012D LE;
     * AA 00 = codec ID 0x00AA LE; 20 = 44100 Hz; 01 = stereo. */
    static const uint8_t want[16] = {
        0x08, 0x04,
        0x01, 0x00,
        0x07, 0x0A, 0x00, 0xFF,
        0x2D, 0x01, 0x00, 0x00,
        0xAA, 0x00,
        0x20, 0x01
    };
    uint8_t out[20];
    avdtp_ldac_caps_t ldac;
    int n;

    printf("\n[5b] SET_CONFIGURATION body — LDAC vendor codec, LOSC = 10\n");

    ldac.sampling_freq = AVDTP_LDAC_SF_44100;
    ldac.channel_mode  = AVDTP_LDAC_CM_STEREO;

    n = avdtp_build_set_configuration_ldac(out, sizeof(out), 2, 1, &ldac);
    check(n == 16, "builder reports 16 octets");
    check(n == 16 && memcmp(out, want, sizeof(want)) == 0,
          "LDAC body matches the byte literal");
    if (n == 16 && memcmp(out, want, sizeof(want)) != 0) {
        int i;
        printf("      got:  ");
        for (i = 0; i < n; i++) printf("%02X ", out[i]);
        printf("\n      want: ");
        for (i = 0; i < 16; i++) printf("%02X ", want[i]);
        printf("\n");
    }

    check(avdtp_build_set_configuration_ldac(out, 15, 2, 1, &ldac) == -AVDTP_ERR_BAD_LENGTH,
          "a 15-octet buffer is refused (BAD_LENGTH)");

    ldac.sampling_freq = 0;
    check(avdtp_build_set_configuration_ldac(out, sizeof(out), 2, 1, &ldac) ==
              -AVDTP_ERR_INVALID_CAPABILITIES,
          "a zero sampling mask is refused (INVALID_CAPABILITIES)");
}

static void test_set_configuration_lhdc(void)
{
    static const uint8_t want[19] = {
        0x08, 0x04,
        0x01, 0x00,
        0x07, 0x0D, 0x00, 0xFF,
        0x3A, 0x05, 0x00, 0x00,
        0x35, 0x4C,
        0x10, 0xF2, 0x11, 0x40, 0x00
    };
    uint8_t out[24];
    avdtp_lhdc_caps_t lhdc;
    int n;

    printf("\n[5c] SET_CONFIGURATION body - LHDC V5 vendor codec, LOSC = 13\n");

    memset(&lhdc, 0, sizeof(lhdc));
    lhdc.sampling_freq = AVDTP_LHDC_SF_48000;
    lhdc.bitrate_and_depth = AVDTP_LHDC_MIN_BITRATE_400K |
                             AVDTP_LHDC_MAX_BITRATE_900K |
                             AVDTP_LHDC_DEPTH_24;
    lhdc.frame_len_and_version = AVDTP_LHDC_FRAME_CONFIG;
    lhdc.features = AVDTP_LHDC_FEATURE_LL;

    n = avdtp_build_set_configuration_lhdc(out, sizeof(out), 2, 1, &lhdc);
    check(n == 19, "builder reports 19 octets");
    check(n == 19 && memcmp(out, want, sizeof(want)) == 0,
          "LHDC body matches the byte literal");
    if (n == 19 && memcmp(out, want, sizeof(want)) != 0) {
        int i;
        printf("      got:  ");
        for (i = 0; i < n; i++) printf("%02X ", out[i]);
        printf("\n      want: ");
        for (i = 0; i < 19; i++) printf("%02X ", want[i]);
        printf("\n");
    }

    check(avdtp_build_set_configuration_lhdc(out, 18, 2, 1, &lhdc) ==
              -AVDTP_ERR_BAD_LENGTH,
          "an 18-octet buffer is refused (BAD_LENGTH)");

    lhdc.frame_len_and_version = 0x10;
    check(avdtp_build_set_configuration_lhdc(out, sizeof(out), 2, 1, &lhdc) ==
              -AVDTP_ERR_INVALID_CAPABILITIES,
          "a missing version-1 bit is refused (INVALID_CAPABILITIES)");

    lhdc.frame_len_and_version = AVDTP_LHDC_FRAME_CONFIG;
    lhdc.bitrate_and_depth = AVDTP_LHDC_MIN_BITRATE_400K |
                             AVDTP_LHDC_MAX_BITRATE_900K;
    check(avdtp_build_set_configuration_lhdc(out, sizeof(out), 2, 1, &lhdc) ==
              -AVDTP_ERR_INVALID_CAPABILITIES,
          "a missing depth bit is refused (INVALID_CAPABILITIES)");
}

static void test_seid_command(void)
{
    /* Single-SEID commands carry the ACP SEID in bits 7-2 of the one body
     * octet (AVDTP 1.3 8.9.2 / 8.13.2 / 8.14.2 / 8.15.2 / 8.17.2).
     *   header = TL<<4 | PT(0)<<2 | MT(0), then the signal id
     *   body   = SEID<<2
     * Hand-computed literals:
     *   GET_CAPABILITIES TL=3 SEID=7 -> 30 02 1C
     *   OPEN             TL=4 SEID=2 -> 40 06 08
     *   START            TL=5 SEID=2 -> 50 07 08
     *   CLOSE            TL=6 SEID=2 -> 60 08 08
     *   ABORT            TL=7 SEID=2 -> 70 0A 08
     */
    static const struct {
        uint8_t tl;
        avdtp_signal_id_t signal;
        uint8_t seid;
        uint8_t want[3];
    } cases[] = {
        { 3, AVDTP_SIG_GET_CAPABILITIES, 7, { 0x30, 0x02, 0x1C } },
        { 4, AVDTP_SIG_OPEN,             2, { 0x40, 0x06, 0x08 } },
        { 5, AVDTP_SIG_START,            2, { 0x50, 0x07, 0x08 } },
        { 6, AVDTP_SIG_CLOSE,            2, { 0x60, 0x08, 0x08 } },
        { 7, AVDTP_SIG_ABORT,            2, { 0x70, 0x0A, 0x08 } }
    };
    uint8_t out[8];
    size_t i;

    printf("\n[6] single-SEID commands (GET_CAPABILITIES/OPEN/START/CLOSE/ABORT)\n");

    for (i = 0; i < sizeof(cases) / sizeof(cases[0]); i++) {
        int n = avdtp_build_seid_command(out, sizeof(out), cases[i].tl,
                                         cases[i].signal, cases[i].seid);
        check(n == 3 && memcmp(out, cases[i].want, 3) == 0,
              "command literal matches");
        if (!(n == 3 && memcmp(out, cases[i].want, 3) == 0)) {
            printf("      signal %u: got %d bytes %02X %02X %02X, want %02X %02X %02X\n",
                   (unsigned)cases[i].signal, n,
                   out[0], out[1], out[2],
                   cases[i].want[0], cases[i].want[1], cases[i].want[2]);
        }
    }

    check(avdtp_build_seid_command(out, 2, 1, AVDTP_SIG_OPEN, 1) == -AVDTP_ERR_BAD_LENGTH,
          "a 2-octet buffer is refused (BAD_LENGTH)");
}

static void test_reconfigure(void)
{
    /* RECONFIGURE = ACP SEID + Media Codec element only (no INT SEID, no
     * Media Transport).  ACP SEID 2 -> 0x08. */
    static const uint8_t want_sbc[9] = {
        0x08,
        0x07, 0x06, 0x00, 0x00, 0x31, 0x15, 0x02, 0x53
    };
    static const uint8_t want_ldac[13] = {
        0x08,
        0x07, 0x0A, 0x00, 0xFF,
        0x2D, 0x01, 0x00, 0x00,
        0xAA, 0x00,
        0x20, 0x01
    };
    static const uint8_t want_lhdc[16] = {
        0x08,
        0x07, 0x0D, 0x00, 0xFF,
        0x3A, 0x05, 0x00, 0x00,
        0x35, 0x4C,
        0x10, 0xF2, 0x11, 0x40, 0x00
    };
    uint8_t out[24];
    avdtp_sbc_caps_t sbc;
    avdtp_ldac_caps_t ldac;
    avdtp_lhdc_caps_t lhdc;
    int n;

    printf("\n[5d] RECONFIGURE bodies — SEID + Media Codec only\n");

    sbc.sampling_freq = (uint8_t)(AVDTP_SBC_SF_44100 | AVDTP_SBC_SF_48000);
    sbc.channel_mode  = AVDTP_SBC_CM_JOINT_STEREO;
    sbc.block_length  = AVDTP_SBC_BL_16;
    sbc.subbands      = AVDTP_SBC_SUBBANDS_8;
    sbc.allocation    = AVDTP_SBC_ALLOC_LOUDNESS;
    sbc.min_bitpool   = 2;
    sbc.max_bitpool   = 0x53;
    n = avdtp_build_reconfigure_sbc(out, sizeof(out), 2, &sbc);
    check(n == 9, "SBC reconfigure reports 9 octets");
    check(n == 9 && memcmp(out, want_sbc, sizeof(want_sbc)) == 0,
          "SBC reconfigure matches the byte literal");
    check(avdtp_build_reconfigure_sbc(out, 8, 2, &sbc) == -AVDTP_ERR_BAD_LENGTH,
          "an 8-octet SBC reconfigure buffer is refused");

    ldac.sampling_freq = AVDTP_LDAC_SF_44100;
    ldac.channel_mode  = AVDTP_LDAC_CM_STEREO;
    n = avdtp_build_reconfigure_ldac(out, sizeof(out), 2, &ldac);
    check(n == 13, "LDAC reconfigure reports 13 octets");
    check(n == 13 && memcmp(out, want_ldac, sizeof(want_ldac)) == 0,
          "LDAC reconfigure matches the byte literal");
    check(avdtp_build_reconfigure_ldac(out, 12, 2, &ldac) == -AVDTP_ERR_BAD_LENGTH,
          "a 12-octet LDAC reconfigure buffer is refused");

    memset(&lhdc, 0, sizeof(lhdc));
    lhdc.sampling_freq = AVDTP_LHDC_SF_48000;
    lhdc.bitrate_and_depth = AVDTP_LHDC_MIN_BITRATE_400K |
                             AVDTP_LHDC_MAX_BITRATE_900K |
                             AVDTP_LHDC_DEPTH_24;
    lhdc.frame_len_and_version = AVDTP_LHDC_FRAME_CONFIG;
    lhdc.features = AVDTP_LHDC_FEATURE_LL;
    n = avdtp_build_reconfigure_lhdc(out, sizeof(out), 2, &lhdc);
    check(n == 16, "LHDC reconfigure reports 16 octets");
    check(n == 16 && memcmp(out, want_lhdc, sizeof(want_lhdc)) == 0,
          "LHDC reconfigure matches the byte literal");
    check(avdtp_build_reconfigure_lhdc(out, 15, 2, &lhdc) == -AVDTP_ERR_BAD_LENGTH,
          "a 15-octet LHDC reconfigure buffer is refused");
}

static void test_delay_report(void)
{
    static const uint8_t payload[3] = { 0x04, 0x12, 0x34 };
    uint8_t seid = 0xFF;
    uint16_t delay = 0;

    printf("\n[5e] DELAY_REPORT payload — SEID + big-endian 0.1 ms delay\n");

    check(avdtp_parse_delay_report(payload, sizeof(payload), &seid, &delay) == 0,
          "3-octet delay report parses");
    check(seid == 1, "ACP SEID decoded from octet 0 bits 7-2");
    check(delay == 0x1234, "delay decoded big-endian (0x1234 * 0.1 ms)");
    check(avdtp_parse_delay_report(payload, 2, &seid, &delay) == -AVDTP_ERR_BAD_LENGTH,
          "a 2-octet delay report is refused (BAD_LENGTH)");
    check(avdtp_parse_delay_report(NULL, 3, &seid, &delay) ==
              -AVDTP_ERR_BAD_PAYLOAD_FORMAT,
          "a NULL payload is refused");
}

int main(void)
{
    printf("=== EadA2dp user-mode harness ===\n");
    printf("avdtp.c + Sony libldac, no kernel, no Bluetooth\n");

    test_ldac_encoder();
    test_sbc_capability();
    test_ldac_capability();
    test_lhdc_capability();
    test_discover();
    test_ldac_packet_layout();
    test_set_configuration();
    test_set_configuration_ldac();
    test_set_configuration_lhdc();
    test_reconfigure();
    test_delay_report();
    test_seid_command();

    printf("\n=== %s (%d failing check%s) ===\n",
           g_fail ? "DISAGREEMENTS FOUND" : "all checks passed",
           g_fail, g_fail == 1 ? "" : "s");
    return g_fail ? 1 : 0;
}
