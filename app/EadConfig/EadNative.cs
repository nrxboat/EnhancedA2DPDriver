using System.Collections.Generic;
using System.ComponentModel;
using System.Runtime.InteropServices;
using Microsoft.Win32.SafeHandles;

namespace EadConfig;

// Mirrors include/ead_ioctl.h.  All fields are 32-bit; keep the layout and
// the sizes (48 / 212 / 148 / 12) in sync with test/ioctl_contract_test.c.
[StructLayout(LayoutKind.Sequential)]
internal struct EadConfigData
{
    public uint Size;
    public uint Version;
    public uint PreferredCodec;   // 0 auto, 1 SBC, 2 LDAC, 3 LHDC
    public uint LdacEqmid;        // 0 HQ, 1 SQ, 2 MQ, 3 ABR
    public uint TestTone;         // 0/1
    public uint LhdcQuality;      // 0 auto, 1 400k, 2 500k, 3 900k, 4 1000k
    public uint Reserved0, Reserved1, Reserved2, Reserved3, Reserved4, Reserved5;
}

[StructLayout(LayoutKind.Sequential)]
internal struct EadStatusData
{
    public uint Size;
    public uint Version;

    public uint Streaming;
    public uint NegotiatedCodec;  // 0 none, 1 SBC, 2 LDAC, 3 LHDC
    public uint SampleRate;
    public uint Channels;
    public uint Attempts;

    public uint PreferredCodec;
    public uint LdacEqmidConfig;
    public uint TestTone;

    public uint PumpConfigured;
    public uint EncoderCodec;     // 0 none, 1 SBC, 2 LDAC, 3 LHDC
    public uint BitrateKbps;
    public uint LdacEqmidInUse;
    public uint Frames;
    public uint PacketsSent;
    public uint PacketsFailed;
    public uint FramesPerSec;
    public uint MaxLagMs;
    public uint Resyncs;
    public uint SendMaxUs;
    public uint SendAvgUs;
    public uint WakesPerSec;
    public uint ConfigStatus;
    public uint BitsPerSample;
    public uint StreamRate;
    public uint StreamChannels;
    public uint StreamBits;
    public uint LhdcQualityInUse; // 0 auto, 1 400k, 2 500k, 3 900k, 4 1000k
    public uint LhdcQualityConfig; // configured value
    public uint SinkDelayTenthMs; // last AVDTP DELAY_REPORT, 0.1 ms units
    public uint AvrcpConnected;
    public uint AvrcpVolume;      // 0..127, 0xFF unknown
    public uint AvrcpLastError;
    public uint AvrcpRxCount;
    public uint AvrcpTxCount;
    public uint AvrcpStage;
    public uint AvrcpLastRx;
    public uint AvrcpLastTx;
    public uint AvrcpIncoming;
    public uint AvrcpIncomingAttempts;
    public uint AvrcpServerRegistered;
    public uint AvrcpLastKey;      // last passthrough op, 0 = none
    public uint EndpointVolumeLevel; // signed 1/65536 dB
    public uint EndpointMuted;
    public uint AvrcpNotifyCount; // volume-notify callbacks fired (diagnostic)
    public uint TopoPortEvents;   // 1 = topology miniport holds IPortEvents
    public uint VhfSubmits;       // HID reports submitted to VHF
    public uint VhfDrops;         // reports overwritten before submit
    public uint LinkConnected;    // 1 = Bluetooth ACL link connected
    public uint SinkSbcRateMask;  // advertised AVDTP SBC sampling mask (0 = unknown)
    public uint SinkLdacRateMask; // advertised AVDTP LDAC sampling mask (0 = unknown)
    public uint SinkLhdcRateMask; // advertised AVDTP LHDC V5 sampling mask (0 = unknown)
}

[StructLayout(LayoutKind.Sequential, CharSet = CharSet.Unicode)]
internal struct EadDeviceInfo
{
    public uint Size;
    public uint Version;
    public uint AddressLow;
    public uint AddressHigh;
    public uint NameChars;
    [MarshalAs(UnmanagedType.ByValTStr, SizeConst = 64)]
    public string Name;
}

internal static class EadNative
{
    public const uint IoctlVersion = 1;
    public const uint IoctlGetStatus = 0x00226000;  // CTL_CODE(0x22, 0x800, BUFFERED, READ)
    public const uint IoctlSetConfig = 0x0022E004;  // CTL_CODE(0x22, 0x801, BUFFERED, RW)
    public const uint IoctlGetConfig = 0x00226008;  // CTL_CODE(0x22, 0x802, BUFFERED, READ)
    public const uint IoctlGetInfo = 0x0022600C;    // CTL_CODE(0x22, 0x803, BUFFERED, READ)
    public const string DevicePath = @"\\.\EadCtl";

    private const uint GenericRead = 0x80000000;
    private const uint GenericWrite = 0x40000000;
    private const uint FileShareRead = 0x00000001;
    private const uint FileShareWrite = 0x00000002;
    private const uint OpenExisting = 3;
    private const uint FileAttributeNormal = 0x00000080;

    [DllImport("kernel32.dll", CharSet = CharSet.Unicode, SetLastError = true)]
    private static extern SafeFileHandle CreateFileW(
        string lpFileName, uint dwDesiredAccess, uint dwShareMode,
        IntPtr lpSecurityAttributes, uint dwCreationDisposition,
        uint dwFlagsAndAttributes, IntPtr hTemplateFile);

    [DllImport("kernel32.dll", SetLastError = true, EntryPoint = "DeviceIoControl")]
    private static extern bool DeviceIoControlStatus(
        SafeFileHandle hDevice, uint dwIoControlCode,
        IntPtr lpInBuffer, uint nInBufferSize,
        [Out] byte[] lpOutBuffer, uint nOutBufferSize,
        out uint lpBytesReturned, IntPtr lpOverlapped);

    [DllImport("kernel32.dll", SetLastError = true, EntryPoint = "DeviceIoControl")]
    private static extern bool DeviceIoControlConfig(
        SafeFileHandle hDevice, uint dwIoControlCode,
        IntPtr lpInBuffer, uint nInBufferSize,
        out EadConfigData lpOutBuffer, uint nOutBufferSize,
        out uint lpBytesReturned, IntPtr lpOverlapped);

    [DllImport("kernel32.dll", SetLastError = true, EntryPoint = "DeviceIoControl")]
    private static extern bool DeviceIoControlInfo(
        SafeFileHandle hDevice, uint dwIoControlCode,
        IntPtr lpInBuffer, uint nInBufferSize,
        out EadDeviceInfo lpOutBuffer, uint nOutBufferSize,
        out uint lpBytesReturned, IntPtr lpOverlapped);

    [DllImport("kernel32.dll", SetLastError = true, EntryPoint = "DeviceIoControl")]
    private static extern bool DeviceIoControlSetConfig(
        SafeFileHandle hDevice, uint dwIoControlCode,
        ref EadConfigData lpInBuffer, uint nInBufferSize,
        out EadConfigData lpOutBuffer, uint nOutBufferSize,
        out uint lpBytesReturned, IntPtr lpOverlapped);

    // Per-FDO control devices are named \\.\EadCtl, \\.\EadCtl1, ...
    // (the first adapter keeps the historical name).  Enumerate the names
    // that currently exist so a second paired headset's settings/status stay
    // reachable; gaps are possible after a device removal, hence the scan.
    public static List<string> EnumerateDevicePaths()
    {
        var paths = new List<string>();
        for (int i = 0; i < 32; i++)
        {
            string path = i == 0 ? DevicePath : $@"\\.\EadCtl{i}";
            SafeFileHandle h = CreateFileW(path, GenericRead | GenericWrite,
                                           FileShareRead | FileShareWrite, IntPtr.Zero,
                                           OpenExisting, FileAttributeNormal, IntPtr.Zero);
            if (!h.IsInvalid)
            {
                paths.Add(path);
            }
            h.Dispose();
        }
        return paths;
    }

    private static SafeFileHandle Open(string path)
    {
        SafeFileHandle h = CreateFileW(path, GenericRead | GenericWrite,
                                       FileShareRead | FileShareWrite, IntPtr.Zero,
                                       OpenExisting, FileAttributeNormal, IntPtr.Zero);
        if (h.IsInvalid)
        {
            int err = Marshal.GetLastWin32Error();
            h.Dispose();
            throw new Win32Exception(err);
        }
        return h;
    }

    public static EadStatusData GetStatus() => GetStatus(DevicePath);

    public static EadStatusData GetStatus(string path)
    {
        // Ask for a generous output buffer and copy the known prefix: future
        // drivers may append fields to the end of EAD_STATUS (the Size field
        // identifies the struct), and an older app must keep working with
        // them instead of failing with "device not connected".  Conversely a
        // newer app talking to a pre-0.1.0.116 driver (200-byte status) zero
        // fills the appended capability masks.
        const int BufferSize = 512;
        const int LegacyStatusSize = 200;
        byte[] buffer = new byte[BufferSize];
        using SafeFileHandle h = Open(path);
        if (!DeviceIoControlStatus(h, IoctlGetStatus, IntPtr.Zero, 0,
                                   buffer, (uint)buffer.Length, out uint returned,
                                   IntPtr.Zero))
        {
            throw new Win32Exception(Marshal.GetLastWin32Error());
        }
        int knownSize = Marshal.SizeOf<EadStatusData>();
        if (returned < LegacyStatusSize || returned > BufferSize)
        {
            throw new InvalidOperationException(
                $"驱动返回的状态长度异常（{returned} 字节）");
        }
        uint size = BitConverter.ToUInt32(buffer, 0);
        uint version = BitConverter.ToUInt32(buffer, 4);
        if (version != IoctlVersion || size < LegacyStatusSize || returned < LegacyStatusSize)
        {
            throw new InvalidOperationException(
                $"驱动返回的状态结构不匹配（size={size}, version={version}, returned={returned}, app={knownSize}）");
        }
        byte[] padded = new byte[knownSize];
        int copySize = returned < (uint)knownSize ? (int)returned : knownSize;
        Buffer.BlockCopy(buffer, 0, padded, 0, copySize);
        IntPtr native = Marshal.AllocHGlobal(knownSize);
        try
        {
            Marshal.Copy(padded, 0, native, knownSize);
            return Marshal.PtrToStructure<EadStatusData>(native);
        }
        finally
        {
            Marshal.FreeHGlobal(native);
        }
    }

    public static EadDeviceInfo GetDeviceInfo(string path)
    {
        using SafeFileHandle h = Open(path);
        uint size = (uint)Marshal.SizeOf<EadDeviceInfo>();
        if (!DeviceIoControlInfo(h, IoctlGetInfo, IntPtr.Zero, 0,
                                 out EadDeviceInfo info, size, out _, IntPtr.Zero))
        {
            throw new Win32Exception(Marshal.GetLastWin32Error());
        }
        if (info.Size != size || info.Version != IoctlVersion)
        {
            throw new InvalidOperationException(
                $"驱动返回的设备信息结构不匹配（size={info.Size}, version={info.Version}）");
        }
        info.Name ??= string.Empty;
        return info;
    }

    public static EadConfigData GetConfig() => GetConfig(DevicePath);

    public static EadConfigData GetConfig(string path)
    {
        using SafeFileHandle h = Open(path);
        uint size = (uint)Marshal.SizeOf<EadConfigData>();
        if (!DeviceIoControlConfig(h, IoctlGetConfig, IntPtr.Zero, 0,
                                   out EadConfigData cfg, size, out _, IntPtr.Zero))
        {
            throw new Win32Exception(Marshal.GetLastWin32Error());
        }
        if (cfg.Size != size || cfg.Version != IoctlVersion)
        {
            throw new InvalidOperationException(
                $"驱动返回的配置结构不匹配（size={cfg.Size}, version={cfg.Version}）");
        }
        return cfg;
    }

    public static EadConfigData SetConfig(EadConfigData cfg) => SetConfig(cfg, DevicePath);

    public static EadConfigData SetConfig(EadConfigData cfg, string path)
    {
        cfg.Size = (uint)Marshal.SizeOf<EadConfigData>();
        cfg.Version = IoctlVersion;
        using SafeFileHandle h = Open(path);
        uint size = (uint)Marshal.SizeOf<EadConfigData>();
        if (!DeviceIoControlSetConfig(h, IoctlSetConfig, ref cfg, size,
                                      out EadConfigData outCfg, size, out _, IntPtr.Zero))
        {
            throw new Win32Exception(Marshal.GetLastWin32Error());
        }
        if (outCfg.Size != size || outCfg.Version != IoctlVersion)
        {
            throw new InvalidOperationException(
                $"驱动返回的配置结构不匹配（size={outCfg.Size}, version={outCfg.Version}）");
        }
        return outCfg;
    }
}
