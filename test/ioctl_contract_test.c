/*=============================================================================
 * ioctl_contract_test.c — contract checks for ead_ioctl.h.
 *
 * Without arguments: verifies the structure sizes and IOCTL code values that
 * the C# configuration app mirrors, so a layout drift is caught in user mode.
 *
 * Usage:
 *   ioctl_contract_test.exe                 prints sizes / IOCTL values
 *   ioctl_contract_test.exe --live [N]      GET_CONFIG + GET_STATUS (N = EadCtlN suffix)
 *   ioctl_contract_test.exe --probe         list existing \\.\EadCtl[0..8] devices
 *   ioctl_contract_test.exe --set P E T [Q] [N]
 *                                           SET_CONFIG(pref, eqmid, tone[, lhdcq[, dev]])
 *===========================================================================*/

#include <windows.h>
#include <winioctl.h>
#include <stdio.h>
#include <string.h>

#include "ead_ioctl.h"

static int failures;

#define CHECK(cond, ...)                                      \
    do {                                                      \
        if (!(cond)) { printf("[FAIL] " __VA_ARGS__); printf("\n"); failures++; } \
    } while (0)

static void test_contract(void)
{
    printf("sizeof EAD_CONFIG        = %u (expected 48)\n", (unsigned)sizeof(EAD_CONFIG));
    printf("sizeof EAD_STATUS        = %u (expected 200)\n", (unsigned)sizeof(EAD_STATUS));
    printf("sizeof EAD_PUMP_SNAPSHOT = %u (expected 76)\n", (unsigned)sizeof(EAD_PUMP_SNAPSHOT));
    printf("sizeof EAD_DEVICE_INFO   = %u (expected 148)\n", (unsigned)sizeof(EAD_DEVICE_INFO));
    printf("sizeof EAD_AVRCP_VOLUME  = %u (expected 12)\n", (unsigned)sizeof(EAD_AVRCP_VOLUME));
    printf("IOCTL_EAD_GET_STATUS     = 0x%08X\n", (unsigned)IOCTL_EAD_GET_STATUS);
    printf("IOCTL_EAD_SET_CONFIG     = 0x%08X\n", (unsigned)IOCTL_EAD_SET_CONFIG);
    printf("IOCTL_EAD_GET_CONFIG     = 0x%08X\n", (unsigned)IOCTL_EAD_GET_CONFIG);
    printf("IOCTL_EAD_GET_INFO       = 0x%08X\n", (unsigned)IOCTL_EAD_GET_INFO);
    printf("IOCTL_EAD_SET_AVRCP_VOLUME = 0x%08X\n", (unsigned)IOCTL_EAD_SET_AVRCP_VOLUME);

    CHECK(sizeof(EAD_CONFIG) == 48, "EAD_CONFIG size drifted");
    CHECK(sizeof(EAD_STATUS) == 200, "EAD_STATUS size drifted");
    CHECK(sizeof(EAD_PUMP_SNAPSHOT) == 76, "EAD_PUMP_SNAPSHOT size drifted");
    CHECK(sizeof(EAD_DEVICE_INFO) == 148, "EAD_DEVICE_INFO size drifted");
    CHECK(sizeof(EAD_AVRCP_VOLUME) == 12, "EAD_AVRCP_VOLUME size drifted");
    CHECK(IOCTL_EAD_GET_STATUS == 0x00226000u, "GET_STATUS CTL_CODE drifted");
    CHECK(IOCTL_EAD_SET_CONFIG == 0x0022E004u, "SET_CONFIG CTL_CODE drifted");
    CHECK(IOCTL_EAD_GET_CONFIG == 0x00226008u, "GET_CONFIG CTL_CODE drifted");
    CHECK(IOCTL_EAD_GET_INFO == 0x0022600Cu, "GET_INFO CTL_CODE drifted");
    CHECK(IOCTL_EAD_SET_AVRCP_VOLUME == 0x0022E010u, "SET_AVRCP_VOLUME CTL_CODE drifted");
}

static const char *g_ctl_path = EAD_IOCTL_WIN32_PATH;

static HANDLE open_ctl(void)
{
    HANDLE h = CreateFileA(g_ctl_path, GENERIC_READ | GENERIC_WRITE,
                           FILE_SHARE_READ | FILE_SHARE_WRITE, NULL,
                           OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, NULL);
    if (h == INVALID_HANDLE_VALUE) {
        printf("open %s failed: %lu\n", g_ctl_path, GetLastError());
        return INVALID_HANDLE_VALUE;
    }
    return h;
}

static int get_config(HANDLE h)
{
    EAD_CONFIG cfg;
    DWORD ret = 0;

    memset(&cfg, 0, sizeof(cfg));
    if (!DeviceIoControl(h, IOCTL_EAD_GET_CONFIG, NULL, 0, &cfg, sizeof(cfg), &ret, NULL)) {
        printf("GET_CONFIG failed: %lu\n", GetLastError());
        return 0;
    }
    printf("config: size=%u version=%u preferred=%u eqmid=%u lhdcq=%u testtone=%u (ret=%lu)\n",
           cfg.Size, cfg.Version, cfg.PreferredCodec, cfg.LdacEqmid,
           cfg.LhdcQuality, cfg.TestTone, ret);
    CHECK(cfg.Size == sizeof(cfg) && cfg.Version == EAD_IOCTL_VERSION,
          "GET_CONFIG returned bad header");
    return 1;
}

static int set_config(HANDLE h, unsigned pref, unsigned eqmid, unsigned lhdcq, unsigned tone)
{
    EAD_CONFIG cfg;
    EAD_CONFIG out;
    DWORD ret = 0;

    memset(&cfg, 0, sizeof(cfg));
    cfg.Size = sizeof(cfg);
    cfg.Version = EAD_IOCTL_VERSION;
    cfg.PreferredCodec = pref;
    cfg.LdacEqmid = eqmid;
    cfg.LhdcQuality = lhdcq;
    cfg.TestTone = tone;
    memset(&out, 0, sizeof(out));
    if (!DeviceIoControl(h, IOCTL_EAD_SET_CONFIG, &cfg, sizeof(cfg),
                         &out, sizeof(out), &ret, NULL)) {
        printf("SET_CONFIG failed: %lu\n", GetLastError());
        return 0;
    }
    printf("set ok: ret=%lu -> preferred=%u eqmid=%u lhdcq=%u testtone=%u\n",
           ret, out.PreferredCodec, out.LdacEqmid, out.LhdcQuality, out.TestTone);
    return 1;
}

static int get_info(HANDLE h)
{
    EAD_DEVICE_INFO info;
    DWORD ret = 0;

    memset(&info, 0, sizeof(info));
    if (!DeviceIoControl(h, IOCTL_EAD_GET_INFO, NULL, 0, &info, sizeof(info), &ret, NULL)) {
        printf("GET_INFO failed: %lu\n", GetLastError());
        return 0;
    }
    printf("info: name=\"%ls\" addr=%08X%08X nameChars=%u\n",
           info.Name, info.AddressHigh, info.AddressLow, info.NameChars);
    CHECK(info.Size == sizeof(info) && info.Version == EAD_IOCTL_VERSION,
          "GET_INFO returned bad header");
    return 1;
}

static int get_status(HANDLE h)
{
    EAD_STATUS st;
    DWORD ret = 0;

    memset(&st, 0, sizeof(st));
    if (!DeviceIoControl(h, IOCTL_EAD_GET_STATUS, NULL, 0, &st, sizeof(st), &ret, NULL)) {
        printf("GET_STATUS failed: %lu\n", GetLastError());
        return 0;
    }
    printf("status: size=%u ver=%u streaming=%u codec=%u rate=%u ch=%u bits=%u attempts=%u\n",
           st.Size, st.Version, st.Streaming, st.NegotiatedCodec, st.SampleRate,
           st.Channels, st.BitsPerSample, st.Attempts);
    printf("        pref=%u cfgEq=%u tone=%u pumpConfigured=%u encCodec=%u kbps=%u eqUse=%u lhdcUse=%u\n",
           st.PreferredCodec, st.LdacEqmidConfig, st.TestTone, st.PumpConfigured,
           st.EncoderCodec, st.BitrateKbps, st.LdacEqmidInUse,
           st.LhdcQualityInUse);
    printf("        stream=%u/%u/%u frames=%u sent=%u failed=%u fps=%u lagMs=%u resyncs=%u "
           "sendMaxUs=%u sendAvgUs=%u wakes=%u sinkDelay0.1ms=%u cfgStatus=0x%08X\n",
           st.StreamRate, st.StreamChannels, st.StreamBits,
           st.Frames, st.PacketsSent, st.PacketsFailed, st.FramesPerSec,
           st.MaxLagMs, st.Resyncs, st.SendMaxUs, st.SendAvgUs, st.WakesPerSec,
           st.SinkDelayTenthMs, st.ConfigStatus);
    printf("        avrcpConnected=%u avrcpVolume=%u avrcpLastError=0x%08X avrcpRx=%u avrcpTx=%u avrcpStage=%u lastRx=0x%04X lastTx=0x%04X incoming=%u inTry=%u server=%u lastKey=0x%02X\n",
           st.AvrcpConnected, st.AvrcpVolume, st.AvrcpLastError, st.AvrcpRxCount,
           st.AvrcpTxCount, st.AvrcpStage, st.AvrcpLastRx, st.AvrcpLastTx,
           st.AvrcpIncoming, st.AvrcpIncomingAttempts,
           st.AvrcpServerRegistered, st.AvrcpLastKey);
    printf("        endpointLevel=%d (1/65536 dB, %.2f dB) endpointMuted=%u\n",
           (int)st.EndpointVolumeLevel,
           (double)(int)st.EndpointVolumeLevel / 65536.0, st.EndpointMuted);
    CHECK(st.Size == sizeof(st) && st.Version == EAD_IOCTL_VERSION,
          "GET_STATUS returned bad header");
    return 1;
}

int main(int argc, char **argv)
{
    test_contract();

    if (argc > 1 && strcmp(argv[1], "--probe") == 0) {
        int i;
        for (i = 0; i <= 8; i++) {
            char path[64];
            HANDLE h;
            if (i == 0) snprintf(path, sizeof(path), "\\\\.\\EadCtl");
            else snprintf(path, sizeof(path), "\\\\.\\EadCtl%d", i);
            g_ctl_path = path;
            h = open_ctl();
            if (h != INVALID_HANDLE_VALUE) {
                printf("probe: %s OK\n", path);
                CloseHandle(h);
            }
        }
    } else if (argc > 1 && strcmp(argv[1], "--live") == 0) {
        HANDLE h;
        static char pbuf[64];
        if (argc > 2) {
            if (argv[2][0] >= '0' && argv[2][0] <= '9') {
                snprintf(pbuf, sizeof(pbuf), "\\\\.\\EadCtl%d", atoi(argv[2]));
                g_ctl_path = pbuf;
            } else {
                g_ctl_path = argv[2];
            }
        }
        h = open_ctl();
        if (h != INVALID_HANDLE_VALUE) {
            get_config(h);
            get_info(h);
            get_status(h);
            CloseHandle(h);
        } else {
            failures++;
        }
    } else if (argc > 1 && strcmp(argv[1], "--set") == 0 && argc >= 5) {
        static char sbuf[64];
        HANDLE h;
        if (argc >= 7) {
            snprintf(sbuf, sizeof(sbuf), "\\\\.\\EadCtl%d", atoi(argv[6]));
            g_ctl_path = sbuf;
        }
        h = open_ctl();
        if (h != INVALID_HANDLE_VALUE) {
            set_config(h, (unsigned)atoi(argv[2]), (unsigned)atoi(argv[3]),
                       (argc >= 6) ? (unsigned)atoi(argv[5]) : 0u,
                       (unsigned)atoi(argv[4]));
            get_config(h);
            CloseHandle(h);
        } else {
            failures++;
        }
    } else if (argc > 1 && strcmp(argv[1], "--avrcp") == 0 && argc >= 3) {
        static char vbuf[64];
        HANDLE h;
        EAD_AVRCP_VOLUME v;
        DWORD ret = 0;
        if (argc >= 4) {
            snprintf(vbuf, sizeof(vbuf), "\\\\.\\EadCtl%d", atoi(argv[3]));
            g_ctl_path = vbuf;
        }
        h = open_ctl();
        if (h != INVALID_HANDLE_VALUE) {
            memset(&v, 0, sizeof(v));
            v.Size = sizeof(v);
            v.Version = EAD_IOCTL_VERSION;
            v.Volume = (unsigned)atoi(argv[2]);
            if (!DeviceIoControl(h, IOCTL_EAD_SET_AVRCP_VOLUME, &v, sizeof(v),
                                 &v, sizeof(v), &ret, NULL)) {
                printf("SET_AVRCP_VOLUME failed: %lu\n", GetLastError());
                failures++;
            } else {
                printf("SET_AVRCP_VOLUME ok: volume=%u\n", v.Volume);
            }
            CloseHandle(h);
        } else {
            failures++;
        }
    }

    printf("%s\n", failures ? "CONTRACT FAILURES" : "ioctl contract ok");
    return failures ? 1 : 0;
}
