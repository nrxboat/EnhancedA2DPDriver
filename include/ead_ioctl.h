/*=============================================================================
 * ead_ioctl.h — user-mode <-> driver configuration/status contract.
 *
 * Shared by the kernel driver and the configuration app (the app mirrors the
 * small layout/values below; keep them in sync).  The driver exposes one
 * control device:
 *
 *   kernel device   \Device\EadCtl
 *   Win32 path      \\.\EadCtl
 *
 * IOCTLs are METHOD_BUFFERED with the fixed-size structures below.  All
 * fields are ULONG so the layout is identical in C/C++ and C# (no padding,
 * no native-sized fields).  `Size` and `Version` are checked on every call.
 *
 * Requires ULONG, CTL_CODE, METHOD_BUFFERED, FILE_READ_DATA and FILE_WRITE_DATA
 * from the including translation unit (<ntddk.h> in the driver, <windows.h>
 * in user mode).
 *===========================================================================*/

#ifndef EAD_IOCTL_H
#define EAD_IOCTL_H

#define EAD_IOCTL_DEVICE_NAME        L"\\Device\\EadCtl"
#define EAD_IOCTL_SYMLINK_NAME       L"\\DosDevices\\EadCtl"
#define EAD_IOCTL_WIN32_PATH         "\\\\.\\EadCtl"

#define EAD_IOCTL_VERSION            1u
#define EAD_IOCTL_DEVICE_TYPE        0x22u   /* FILE_DEVICE_UNKNOWN */

/* PreferredCodec values (config) */
#define EAD_CODEC_PREF_AUTO          0u      /* LDAC -> LHDC -> SBC fallback */
#define EAD_CODEC_PREF_SBC           1u      /* SBC only */
#define EAD_CODEC_PREF_LDAC          2u      /* LDAC only */
#define EAD_CODEC_PREF_LHDC          3u      /* LHDC V5 only */

/* Negotiated/encoder codec values (status) */
#define EAD_CODEC_ID_NONE            0u
#define EAD_CODEC_ID_SBC             1u
#define EAD_CODEC_ID_LDAC            2u
#define EAD_CODEC_ID_LHDC            3u

/* LdacEqmid values (config and status).
 * Config also accepts EAD_LDAC_EQ_ABR: start at HQ and automatically step
 * HQ <-> SQ <-> MQ based on link health; status LdacEqmidInUse reports the
 * actual 0/1/2 in use. */
#define EAD_LDAC_EQ_HQ               0u      /* 909 kbps @ 44.1 kHz */
#define EAD_LDAC_EQ_SQ               1u      /* 606 kbps */
#define EAD_LDAC_EQ_MQ               2u      /* 303 kbps */
#define EAD_LDAC_EQ_ABR              3u      /* automatic bitrate (config only) */

/* LhdcQuality values (config and status).  AUTO lets the encoder pick its
 * default 400 kbps start and adapt inside the negotiated min/max range. */
#define EAD_LHDC_QUALITY_AUTO        0u
#define EAD_LHDC_QUALITY_400         1u
#define EAD_LHDC_QUALITY_500         2u
#define EAD_LHDC_QUALITY_900         3u
#define EAD_LHDC_QUALITY_1000        4u

typedef struct _EAD_CONFIG {
    ULONG Size;             /* sizeof(EAD_CONFIG) = 48 */
    ULONG Version;          /* EAD_IOCTL_VERSION */
    ULONG PreferredCodec;   /* EAD_CODEC_PREF_* */
    ULONG LdacEqmid;        /* EAD_LDAC_EQ_* */
    ULONG TestTone;         /* 0 = off, 1 = 1 kHz square test tone */
    ULONG LhdcQuality;      /* EAD_LHDC_QUALITY_* (was Reserved[0]) */
    ULONG Reserved[6];
} EAD_CONFIG;

typedef struct _EAD_STATUS {
    ULONG Size;             /* sizeof(EAD_STATUS) = 212 */
    ULONG Version;          /* EAD_IOCTL_VERSION */

    /* AVDTP session */
    ULONG Streaming;        /* 1 = a started AVDTP stream exists */
    ULONG NegotiatedCodec;  /* EAD_CODEC_ID_* */
    ULONG SampleRate;       /* negotiated sampling rate, Hz */
    ULONG Channels;         /* negotiated channel count */
    ULONG Attempts;         /* session negotiation attempts */

    /* Configuration currently in effect in the driver */
    ULONG PreferredCodec;   /* EAD_CODEC_PREF_* */
    ULONG LdacEqmidConfig;  /* EAD_LDAC_EQ_* */
    ULONG TestTone;         /* 0/1 */

    /* Encoder / pump */
    ULONG PumpConfigured;   /* 1 = encoder initialised for the stream format */
    ULONG EncoderCodec;     /* EAD_CODEC_ID_* currently encoded */
    ULONG BitrateKbps;      /* LDAC bitrate or SBC codec bitrate */
    ULONG LdacEqmidInUse;   /* EAD_LDAC_EQ_* in the encoder */
    ULONG Frames;           /* cumulative 128-sample input frames encoded */
    ULONG PacketsSent;      /* cumulative media packets accepted for send */
    ULONG PacketsFailed;    /* cumulative failed media sends */
    ULONG FramesPerSec;     /* input frames/s in the last 1 s window */
    ULONG MaxLagMs;         /* worst read-frontier lag in the last window */
    ULONG Resyncs;          /* cumulative backlog drops */
    ULONG SendMaxUs;        /* worst BRB send in the last window, us */
    ULONG SendAvgUs;        /* mean BRB send in the last window, us */
    ULONG WakesPerSec;      /* pump wake-ups in the last window */
    ULONG ConfigStatus;     /* NTSTATUS of the last encoder configuration */
    ULONG BitsPerSample;    /* PCM bit depth of the opened stream (16/24) */
    ULONG StreamRate;       /* KS stream rate requested by the pump (Hz) */
    ULONG StreamChannels;   /* KS stream channels requested by the pump */
    ULONG StreamBits;       /* KS stream PCM bit depth requested by the pump */
    ULONG LhdcQualityInUse; /* EAD_LHDC_QUALITY_* (was Reserved[0]) */
    ULONG LhdcQualityConfig;/* configured EAD_LHDC_QUALITY_* (was Reserved[1]) */
    ULONG SinkDelayTenthMs; /* last AVDTP DELAY_REPORT, units of 0.1 ms (was Reserved[2]) */
    ULONG AvrcpConnected;   /* 1 = AVCTP/AVRCP control channel is up */
    ULONG AvrcpVolume;      /* headset absolute volume 0..127; 0xFF unknown */
    ULONG AvrcpLastError;   /* last NTSTATUS from the AVRCP thread */
    ULONG AvrcpRxCount;     /* AVCTP frames received on the control channel */
    ULONG AvrcpTxCount;     /* AVCTP frames sent on the control channel */
    ULONG AvrcpStage;       /* AVRCP thread stage (diagnostic) */
    ULONG AvrcpLastRx;      /* (pdu/opcode << 8) | ctype of last RX frame */
    ULONG AvrcpLastTx;      /* (pdu << 8) | ctype of last TX frame */
    ULONG AvrcpIncoming;    /* accepted headset-initiated AVCTP connections */
    ULONG AvrcpIncomingAttempts; /* headset-initiated connect indications */
    ULONG AvrcpServerRegistered; /* 1 = PSM 0x17 L2CAP server registered */
    ULONG AvrcpLastKey;     /* last passthrough op (7-bit), 0 = none */
    ULONG EndpointVolumeLevel; /* topology volume node level, 1/65536 dB (signed) */
    ULONG EndpointMuted;    /* 1 = topology mute node muted */
    ULONG AvrcpNotifyCount; /* volume-notify callbacks fired (diagnostic) */
    ULONG TopoPortEvents;   /* 1 = topology miniport holds IPortEvents (diagnostic) */
    ULONG VhfSubmits;       /* HID reports submitted to VHF (diagnostic) */
    ULONG VhfDrops;         /* reports overwritten before submit (diagnostic) */
    ULONG LinkConnected;    /* 1 = Bluetooth ACL link connected (BRB_ACL_GET_MODE) */
    ULONG SinkSbcRateMask;  /* AVDTP SBC sampling-frequency mask (0 = unknown) */
    ULONG SinkLdacRateMask; /* AVDTP LDAC sampling-frequency mask (0 = unknown) */
    ULONG SinkLhdcRateMask; /* AVDTP LHDC V5 sampling-frequency mask (0 = unknown) */
} EAD_STATUS;

/* Set the headset's absolute volume through AVRCP (0..127). */
typedef struct _EAD_AVRCP_VOLUME {
    ULONG Size;             /* sizeof(EAD_AVRCP_VOLUME) = 12 */
    ULONG Version;          /* EAD_IOCTL_VERSION */
    ULONG Volume;           /* 0..127 */
} EAD_AVRCP_VOLUME;

/* Per-device identity returned by IOCTL_EAD_GET_INFO so the configuration app
 * can list devices by name/address and keep separate settings per headset.
 * `Name` is a null-terminated UTF-16 string (Bluetooth device name without
 * any driver prefix); AddressLow/High are the 48-bit BD_ADDR. */
#define EAD_DEVICE_NAME_CHARS        64

typedef struct _EAD_DEVICE_INFO {
    ULONG Size;             /* sizeof(EAD_DEVICE_INFO) = 148 */
    ULONG Version;          /* EAD_IOCTL_VERSION */
    ULONG AddressLow;       /* BD_ADDR bits 0..31 */
    ULONG AddressHigh;      /* BD_ADDR bits 32..47 */
    ULONG NameChars;        /* WCHAR count in Name including NUL */
    WCHAR Name[EAD_DEVICE_NAME_CHARS];
} EAD_DEVICE_INFO;

/* Internal driver-side copy of the pump figures (not an IOCTL buffer). */
typedef struct _EAD_PUMP_SNAPSHOT {
    ULONG Active;           /* pump thread running */
    ULONG Configured;       /* encoder configured */
    ULONG Codec;            /* EAD_CODEC_ID_* */
    ULONG SampleRate;
    ULONG Channels;
    ULONG BitsPerSample;
    ULONG BitrateKbps;
    ULONG LdacEqmid;
    ULONG LhdcQuality;
    ULONG ConfigStatus;
    ULONG Frames;
    ULONG PacketsSent;
    ULONG PacketsFailed;
    ULONG FramesPerSec;
    ULONG MaxLagMs;
    ULONG Resyncs;
    ULONG SendMaxUs;
    ULONG SendAvgUs;
    ULONG WakesPerSec;
} EAD_PUMP_SNAPSHOT;

#define IOCTL_EAD_GET_STATUS \
    CTL_CODE(EAD_IOCTL_DEVICE_TYPE, 0x800, METHOD_BUFFERED, FILE_READ_DATA)
#define IOCTL_EAD_SET_CONFIG \
    CTL_CODE(EAD_IOCTL_DEVICE_TYPE, 0x801, METHOD_BUFFERED, \
             FILE_READ_DATA | FILE_WRITE_DATA)
#define IOCTL_EAD_GET_INFO \
    CTL_CODE(EAD_IOCTL_DEVICE_TYPE, 0x803, METHOD_BUFFERED, FILE_READ_DATA)
#define IOCTL_EAD_GET_CONFIG \
    CTL_CODE(EAD_IOCTL_DEVICE_TYPE, 0x802, METHOD_BUFFERED, FILE_READ_DATA)
#define IOCTL_EAD_SET_AVRCP_VOLUME \
    CTL_CODE(EAD_IOCTL_DEVICE_TYPE, 0x804, METHOD_BUFFERED, \
             FILE_READ_DATA | FILE_WRITE_DATA)

#endif /* EAD_IOCTL_H */
