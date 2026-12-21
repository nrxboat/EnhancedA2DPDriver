/*=============================================================================
 * BthDiag.cpp — see BthDiag.h.  Compiled to nothing unless
 * EAD_BRINGUP_DIAG is defined.
 *===========================================================================*/

#include "BthDiag.h"

#ifdef EAD_BRINGUP_DIAG

/* The service key the INF creates; the driver writes only these DWORDs and
 * only while the diagnostic build is in use. */
static const WCHAR kEadServiceKeyPath[] =
    L"\\Registry\\Machine\\System\\CurrentControlSet\\Services\\EadA2dp";

static void EadDiagWrite(_In_ const WCHAR *const *Names,
                            _In_ const ULONG *Values,
                            _In_ ULONG Count)
{
    UNICODE_STRING  path;
    OBJECT_ATTRIBUTES attributes;
    HANDLE          key = NULL;
    NTSTATUS        ntStatus;
    ULONG           i;

    RtlInitUnicodeString(&path, kEadServiceKeyPath);
    InitializeObjectAttributes(&attributes, &path,
                               OBJ_CASE_INSENSITIVE | OBJ_KERNEL_HANDLE,
                               NULL, NULL);

    ntStatus = ZwOpenKey(&key, KEY_SET_VALUE, &attributes);
    if (!NT_SUCCESS(ntStatus)) {
        return;
    }

    for (i = 0; i < Count; i++) {
        UNICODE_STRING name;
        RtlInitUnicodeString(&name, Names[i]);
        (void)ZwSetValueKey(key, &name, 0, REG_DWORD,
                            (PVOID)&Values[i], sizeof(ULONG));
    }

    ZwClose(key);
}

static void EadDiagWriteBinary(_In_ const WCHAR *Name,
                                  _In_reads_bytes_(Length) const void *Data,
                                  _In_ ULONG Length)
{
    UNICODE_STRING  path;
    OBJECT_ATTRIBUTES attributes;
    HANDLE          key = NULL;
    UNICODE_STRING  name;
    NTSTATUS        ntStatus;

    if (Data == NULL || Length == 0) {
        return;
    }
    RtlInitUnicodeString(&path, kEadServiceKeyPath);
    InitializeObjectAttributes(&attributes, &path,
                               OBJ_CASE_INSENSITIVE | OBJ_KERNEL_HANDLE,
                               NULL, NULL);
    ntStatus = ZwOpenKey(&key, KEY_SET_VALUE, &attributes);
    if (!NT_SUCCESS(ntStatus)) {
        return;
    }
    RtlInitUnicodeString(&name, Name);
    (void)ZwSetValueKey(key, &name, 0, REG_BINARY,
                        (PVOID)Data, Length);
    ZwClose(key);
}

/* Reads one DWORD value from the service key; Default when it is absent or
 * has the wrong type.  Used by the bring-up knobs and the test-tone switch. */
static ULONG EadDiagReadDword(_In_ const WCHAR *Name, _In_ ULONG Default)
{
    UNICODE_STRING  path;
    OBJECT_ATTRIBUTES attributes;
    HANDLE          key = NULL;
    UNICODE_STRING  name;
    NTSTATUS        ntStatus;
    UCHAR           buffer[sizeof(KEY_VALUE_PARTIAL_INFORMATION) + sizeof(ULONG)];
    ULONG           resultLength = 0;
    ULONG           value = Default;

    RtlInitUnicodeString(&path, kEadServiceKeyPath);
    InitializeObjectAttributes(&attributes, &path,
                               OBJ_CASE_INSENSITIVE | OBJ_KERNEL_HANDLE,
                               NULL, NULL);

    ntStatus = ZwOpenKey(&key, KEY_READ, &attributes);
    if (!NT_SUCCESS(ntStatus)) {
        return Default;
    }

    RtlInitUnicodeString(&name, Name);
    ntStatus = ZwQueryValueKey(key, &name, KeyValuePartialInformation,
                               buffer, sizeof(buffer), &resultLength);
    if (NT_SUCCESS(ntStatus)) {
        PKEY_VALUE_PARTIAL_INFORMATION info =
            (PKEY_VALUE_PARTIAL_INFORMATION)buffer;
        if (info->Type == REG_DWORD &&
            info->DataLength == sizeof(ULONG)) {
            value = *(ULONG *)info->Data;
        }
    }

    ZwClose(key);
    return value;
}

void EadDiagRecord(_In_ ULONG Stage,
                      _In_ NTSTATUS Status,
                      _In_ ULONG Info0,
                      _In_ ULONG Info1)
{
    const WCHAR *names[4];
    ULONG values[5];

    /* Lifecycle records go to their own value names so they cannot bury the
     * last real step: M2Stage always names where the most recent attempt got
     * to, while M2End* records how that attempt ended and M2Exit* records why
     * the thread finally stopped.  (Without this split, THREAD_EXIT always
     * overwrote the stage that failed - learned the hard way on the first
     * hardware run.) */
    if (Stage >= EAD_DIAG_THREAD_EXIT) {
        names[0] = L"M2ExitStage";
        names[1] = L"M2ExitStatus";
        names[2] = L"M2ExitInfo0";
        names[3] = L"M2ExitInfo1";
    } else if (Stage == EAD_DIAG_TEARDOWN) {
        names[0] = L"M2EndStage";
        names[1] = L"M2EndStatus";
        names[2] = L"M2EndInfo0";
        names[3] = L"M2EndInfo1";
    } else {
        names[0] = L"M2Stage";
        names[1] = L"M2Status";
        names[2] = L"M2Info0";
        names[3] = L"M2Info1";
    }

    values[0] = Stage;
    values[1] = (ULONG)Status;
    values[2] = Info0;
    values[3] = Info1;

    EadDiagWrite(names, values, 4);
}

void EadDiagPumpStart(_In_ NTSTATUS StartStatus)
{
    const WCHAR *names[1] = { L"M2PumpStart" };
    ULONG values[1];

    values[0] = (ULONG)StartStatus;
    EadDiagWrite(names, values, 1);
}

void EadDiagPumpConfig(_In_ NTSTATUS Status,
                          _In_ ULONG StreamRate,
                          _In_ ULONG StreamChannels,
                          _In_ ULONG StreamBits,
                          _In_ ULONG EncoderRate,
                          _In_ ULONG EncoderChannels,
                          _In_ ULONG Bitpool)
{
    const WCHAR *names[4] = { L"M2PumpStatus", L"M2PumpStream",
                              L"M2PumpConfig", L"M2PumpInfo" };
    ULONG values[5];

    /* Pack the rate in the low 18 bits so 96 kHz fits (rate<<16 overflowed
     * 32 bits once the endpoint gained 88.2/96 kHz formats). */
    values[0] = (ULONG)Status;
    values[1] = (StreamRate & 0x3FFFFu) |
                ((StreamChannels & 0x3u) << 18) |
                ((StreamBits & 0xFFu) << 24);
    values[2] = (EncoderRate & 0x3FFFFu) |
                ((EncoderChannels & 0x3u) << 18) |
                ((Bitpool & 0xFFu) << 24);
    values[3] = 0;

    EadDiagWrite(names, values, 4);
}

void EadDiagPumpCounters(_In_ ULONG Frames, _In_ ULONG Sent, _In_ ULONG Failed,
                            _In_ ULONG MaxLevel,
                            _In_ ULONG NonSilent)
{
    const WCHAR *names[5] = { L"M2Frames", L"M2Sent", L"M2Failed", L"M2Level",
                              L"M2NonSilent" };
    ULONG values[5];

    values[0] = Frames;
    values[1] = Sent;
    values[2] = Failed;
    values[3] = MaxLevel;
    values[4] = NonSilent;

    EadDiagWrite(names, values, 5);
}

void EadDiagPacket(_In_reads_bytes_(Length) const void *Data,
                      _In_ ULONG Length,
                      _In_ ULONG CapsMasks,
                      _In_ ULONG Slot)
{
    UNICODE_STRING  path;
    OBJECT_ATTRIBUTES attributes;
    HANDLE          key = NULL;
    UNICODE_STRING  name;
    NTSTATUS        ntStatus;

    /* Large enough for an LDAC packet (12 RTP + 1 media header + up to two
     * 330-byte HQ frames = 673) as well as an SBC frame. */
    if (Data == NULL || Length == 0 || Length > 1200) {
        return;
    }

    RtlInitUnicodeString(&path, kEadServiceKeyPath);
    InitializeObjectAttributes(&attributes, &path,
                               OBJ_CASE_INSENSITIVE | OBJ_KERNEL_HANDLE,
                               NULL, NULL);

    ntStatus = ZwOpenKey(&key, KEY_SET_VALUE, &attributes);
    if (!NT_SUCCESS(ntStatus)) {
        return;
    }

    RtlInitUnicodeString(&name, L"M2Caps");
    (void)ZwSetValueKey(key, &name, 0, REG_DWORD, &CapsMasks, sizeof(ULONG));

    RtlInitUnicodeString(&name, (Slot == 0) ? L"M2Packet" : L"M2Packet2");
    (void)ZwSetValueKey(key, &name, 0, REG_BINARY, (PVOID)Data, Length);

    ZwClose(key);
}

BOOLEAN EadDiagTestToneRequested(void)
{
    return (EadDiagReadDword(L"M2TestTone", 0) == 1) ? TRUE : FALSE;
}

void EadDiagPumpTone(_In_ ULONG Enabled)
{
    const WCHAR *names[1] = { L"M2ToneMode" };
    ULONG values[1];

    values[0] = Enabled;
    EadDiagWrite(names, values, 1);
}

void EadDiagChannels(_In_ ULONG SigHandle,
                        _In_ ULONG MediaHandle,
                        _In_ ULONG SigVariant,
                        _In_ ULONG MediaVariant)
{
    const WCHAR *names[4] = { L"M2SigHandle", L"M2MediaHandle",
                              L"M2SigVariant", L"M2MediaVariant" };
    ULONG values[4];

    values[0] = SigHandle;
    values[1] = MediaHandle;
    values[2] = SigVariant;
    values[3] = MediaVariant;

    EadDiagWrite(names, values, 4);
}

void EadDiagRx(_In_ ULONG Count, _In_ ULONG LastSignal, _In_ ULONG LastType)
{
    const WCHAR *names[3] = { L"M2RxCount", L"M2RxSignal", L"M2RxType" };
    ULONG values[3];

    values[0] = Count;
    values[1] = LastSignal;
    values[2] = LastType;

    EadDiagWrite(names, values, 3);
}

void EadDiagRate(_In_ ULONG FramesPerSec,
                    _In_ ULONG MaxLagMs,
                    _In_ ULONG Resyncs,
                    _In_ ULONG SendMaxUs,
                    _In_ ULONG SendAvgUs,
                    _In_ ULONG WakesPerSec)
{
    const WCHAR *names[6] = { L"M2Rate", L"M2LagMs", L"M2Resyncs",
                              L"M2SendMaxUs", L"M2SendAvgUs", L"M2Wakes" };
    ULONG values[6];

    values[0] = FramesPerSec;
    values[1] = MaxLagMs;
    values[2] = Resyncs;
    values[3] = SendMaxUs;
    values[4] = SendAvgUs;
    values[5] = WakesPerSec;

    EadDiagWrite(names, values, 6);
}

void EadDiagBufferShape(_In_ ULONG BufferBytes, _In_ ULONG NotifIntervalMs)
{
    const WCHAR *names[2] = { L"M2BufBytes", L"M2NotifMs" };
    ULONG values[2];

    values[0] = BufferBytes;
    values[1] = NotifIntervalMs;

    EadDiagWrite(names, values, 2);
}

void EadDiagPumpStats(_In_ ULONG Frames, _In_ ULONG Sent, _In_ ULONG Failed,
                         _In_ ULONG MaxLevel, _In_ ULONG NonSilent,
                         _In_ ULONG FramesPerSec, _In_ ULONG MaxLagMs,
                         _In_ ULONG Resyncs, _In_ ULONG SendMaxUs,
                         _In_ ULONG SendAvgUs, _In_ ULONG WakesPerSec)
{
    const WCHAR *names[11] = { L"M2Frames", L"M2Sent", L"M2Failed", L"M2Level",
                               L"M2NonSilent", L"M2Rate", L"M2LagMs",
                               L"M2Resyncs", L"M2SendMaxUs", L"M2SendAvgUs",
                               L"M2Wakes" };
    ULONG values[11];

    values[0] = Frames;
    values[1] = Sent;
    values[2] = Failed;
    values[3] = MaxLevel;
    values[4] = NonSilent;
    values[5] = FramesPerSec;
    values[6] = MaxLagMs;
    values[7] = Resyncs;
    values[8] = SendMaxUs;
    values[9] = SendAvgUs;
    values[10] = WakesPerSec;

    EadDiagWrite(names, values, 11);
}

void EadDiagCodec(_In_ ULONG Codec, _In_ ULONG RateHz, _In_ ULONG Info)
{
    const WCHAR *names[3] = { L"M2Codec", L"M2CodecHz", L"M2CodecInfo" };
    ULONG values[3];

    values[0] = Codec;
    values[1] = RateHz;
    values[2] = Info;

    EadDiagWrite(names, values, 3);
}

void EadDiagLhdc(_In_ ULONG SamplingFreq, _In_ ULONG BitrateAndDepth,
                    _In_ ULONG FrameAndFeatures, _In_ ULONG WantFlags)
{
    const WCHAR *names[4] = { L"M2LhdcSf", L"M2LhdcBd", L"M2LhdcFf",
                              L"M2LhdcWant" };
    ULONG values[4];

    values[0] = SamplingFreq;
    values[1] = BitrateAndDepth;
    values[2] = FrameAndFeatures;
    values[3] = WantFlags;

    EadDiagWrite(names, values, 4);
}

void EadDiagCaps(_In_reads_bytes_(Length) const void *Data, _In_ ULONG Length)
{
    EadDiagWriteBinary(L"M2CapDump", Data, Length);
}

void EadDiagCapsAll(_In_reads_bytes_(Length) const void *Data, _In_ ULONG Length)
{
    EadDiagWriteBinary(L"M2CapAllDump", Data, Length);
}

void EadDiagLdac(_In_ ULONG Status, _In_ ULONG Bitrate, _In_ ULONG Eqmid)
{
    /* M2LdacEq (not M2LdacEqmid, which is the user's knob) is the value the
     * encoder is actually using. */
    const WCHAR *names[3] = { L"M2LdacStatus", L"M2LdacBitrate", L"M2LdacEq" };
    ULONG values[3];

    values[0] = Status;
    values[1] = Bitrate;
    values[2] = Eqmid;

    EadDiagWrite(names, values, 3);
}

BOOLEAN EadDiagPlainStereoRequested(void)
{
    return (EadDiagReadDword(L"M2PlainStereo", 0) == 1) ? TRUE : FALSE;
}

BOOLEAN EadDiagForceSbcRequested(void)
{
    return (EadDiagReadDword(L"M2ForceSbc", 0) == 1) ? TRUE : FALSE;
}

BOOLEAN EadDiagAbrForceBadRequested(void)
{
    return (EadDiagReadDword(L"M2AbrForceBad", 0) == 1) ? TRUE : FALSE;
}

ULONG EadDiagSbcFramesOverride(void)
{
    ULONG v = EadDiagReadDword(L"M2SbcFrames", 0);

    return (v <= 2u) ? v : 0u;
}

ULONG EadDiagLdacEqmidRequested(void)
{
    /* 0xFFFFFFFF = knob not set (the control-interface configuration wins).
     * Only HQ(0), SQ(1) and MQ(2) are accepted by ldacBT_init_handle_encode. */
    ULONG eqmid = EadDiagReadDword(L"M2LdacEqmid", 0xFFFFFFFFu);

    return (eqmid <= 2u) ? eqmid : 0xFFFFFFFFu;
}

ULONG EadDiagBitpoolOverride(void)
{
    return EadDiagReadDword(L"M2Bitpool", 0);
}

BOOLEAN EadDiagPumpOffRequested(void)
{
    return (EadDiagReadDword(L"M2PumpOff", 0) == 1) ? TRUE : FALSE;
}

BOOLEAN EadDiagZeroAudioRequested(void)
{
    return (EadDiagReadDword(L"M2ZeroAudio", 0) == 1) ? TRUE : FALSE;
}

BOOLEAN EadDiagBadCrcRequested(void)
{
    return (EadDiagReadDword(L"M2BadCrc", 0) == 1) ? TRUE : FALSE;
}

#define EAD_AVRCP_TRACE_SLOTS  24u
#define EAD_AVRCP_TRACE_RECORD 36u
#define EAD_AVRCP_TRACE_DATA   32u
static UCHAR g_EadAvrcpTrace[EAD_AVRCP_TRACE_SLOTS][EAD_AVRCP_TRACE_RECORD];

void EadDiagAvrcpTrace(_In_ BOOLEAN Tx,
                       _In_opt_ const void *Data,
                       _In_ ULONG Length)
{
    UCHAR *record;
    ULONG cap;

    RtlMoveMemory(&g_EadAvrcpTrace[0][0], &g_EadAvrcpTrace[1][0],
                  (EAD_AVRCP_TRACE_SLOTS - 1u) * EAD_AVRCP_TRACE_RECORD);
    record = &g_EadAvrcpTrace[EAD_AVRCP_TRACE_SLOTS - 1u][0];
    RtlZeroMemory(record, EAD_AVRCP_TRACE_RECORD);
    cap = (Length > EAD_AVRCP_TRACE_DATA) ? EAD_AVRCP_TRACE_DATA : Length;
    record[0] = Tx ? 1u : 0u;
    record[1] = (UCHAR)cap;
    record[2] = (UCHAR)(Length & 0xFFu);
    record[3] = (UCHAR)((Length >> 8) & 0xFFu);
    if (Data != NULL && cap > 0) {
        RtlCopyMemory(&record[4], Data, cap);
    }
    EadDiagWriteBinary(L"M2AvrcpTrace", &g_EadAvrcpTrace[0][0],
                       sizeof(g_EadAvrcpTrace));
}

#endif /* EAD_BRINGUP_DIAG */
