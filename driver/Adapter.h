/*=============================================================================
 * Adapter.h — adapter common object and the PortCls device extension view.
 *===========================================================================*/

#ifndef _EAD_A2DP_ADAPTER_H_
#define _EAD_A2DP_ADAPTER_H_

#include "EadA2dp.h"
#include "VhfButtons.h"
#include <ead_ioctl.h>

class CA2dpBthTransport;
class CA2dpSession;
class CAvrcpSession;

/* Stub FDO for the AVRCP service nodes ({0000110e} and {0000110c}).  Binding
 * them to this driver keeps Microsoft_Bluetooth_AvrcpTransport away from the
 * headset's AVCTP channel; the real AVRCP TG/CT session runs in the A2DP FDO. */
#define EAD_STUB_MAGIC   0x45414453u   /* 'EADS' */
#define EAD_STUB_MAGIC2  0x53545542u   /* 'STUB' */
typedef struct _EAD_STUB_DEVICE_EXTENSION
{
    ULONG           Magic;
    ULONG           Magic2;
    PDEVICE_OBJECT  Pdo;
    PDEVICE_OBJECT  LowerDevice;
    BOOLEAN         AvrcpRole;         /* 1 = {0000110e}, 0 = {0000110c} */
} EAD_STUB_DEVICE_EXTENSION, *PEAD_STUB_DEVICE_EXTENSION;

/* Endpoint volume-change notification from the AVRCP thread to the topology
 * miniport (which owns the PortCls event list).  Called at PASSIVE_LEVEL. */
typedef VOID (*PFN_EAD_VOLUME_NOTIFY)(_In_opt_ PVOID Context);

/* Bluetooth link (ACL) presence notification to the topology miniport so the
 * endpoint jack-description IsConnected follows the headset connection.
 * Called at PASSIVE_LEVEL. */
typedef VOID (*PFN_EAD_LINK_NOTIFY)(_In_opt_ PVOID Context,
                                    _In_ BOOLEAN Connected);

/* AVRCP absolute volume sentinel: headset volume not known yet. */
#define EAD_AVRCP_VOLUME_UNKNOWN 0xFFu

/*-----------------------------------------------------------------------------
 * PortClassDeviceContext
 *
 * The layout of the FDO device extension PortCls allocates for us.  The
 * first fields are PortCls's; from the adapter's point of view the only
 * usable slot is m_pCommon, at the same offset on every architecture the
 * DDK samples support.  This mirrors the structure the DDK audio samples
 * carry (see sysvad sysvad.h) - the reserved fields must keep their sizes
 * or m_pCommon lands on PortCls's own data.
 *---------------------------------------------------------------------------*/
typedef struct _PortClassDeviceContext
{
    ULONG_PTR       m_pulReserved1[2];              /* first two pointers reserved   */
    PDEVICE_OBJECT  m_DoNotUsePhysicalDeviceObject; /* reserved PDO pointer          */
    PVOID           m_pvReserved2;                  /* reserved StartDevice function */
    PVOID           m_pvReserved3;                  /* reserved ("out memory" in DDK)*/
    PUNKNOWN        m_pCommon;                      /* our adapter common object     */
    PVOID           m_pvUnused1;
    PVOID           m_pvUnused2;
} PortClassDeviceContext, *PPortClassDeviceContext;

/*-----------------------------------------------------------------------------
 * CAdapterCommon
 *
 * Trivial adapter-wide object: it exists so PortCls can hand us power
 * transitions, and so the device extension has a single owner the remove
 * path can release.  Implements IAdapterPowerManagement, the interface
 * PcRegisterAdapterPowerManagement hands PortCls.  (There is no
 * IAdapterCommon in this WDK's portcls.h; it was a DDK-sample-local type.)
 * No ETW, no per-endpoint state in M1.
 *---------------------------------------------------------------------------*/
class CAdapterCommon :
    public IAdapterPowerManagement,
    public CUnknown
{
public:
    DECLARE_STD_UNKNOWN();
    DEFINE_STD_CONSTRUCTOR(CAdapterCommon);
    ~CAdapterCommon();

    IMP_IAdapterPowerManagement;

    NTSTATUS Init(_In_ PDEVICE_OBJECT DeviceObject, _In_ PDEVICE_OBJECT Pdo);

    /* Creates the BRB transport and starts the AVDTP session thread.  Called
     * once the audio endpoint is installed; a failure here leaves the
     * endpoint usable (it can be opened) but no Bluetooth stream.  `Pdo` is
     * the bus-enumerated device the Bluetooth requests are addressed to. */
    NTSTATUS StartBluetooth(_In_ PDEVICE_OBJECT Pdo);

    /* Stops the session thread and releases the transport.  Waits, so it must
     * run at PASSIVE_LEVEL; the remove path and the destructor both call it
     * (idempotent). */
    void StopBluetooth();

    /* Stops only the VHF media-key child device (part of StopBluetooth).
     * The remove path calls it before PortCls deletes the parent FDO so VHF
     * does not keep a reference to a device object being torn down. */
    void StopVhf();

    PDEVICE_OBJECT GetDeviceObject(void)
    {
        return m_pDeviceObject;
    }

    /* The audio pump uses this to reach the negotiated SBC configuration and
     * the media channel.  NULL until StartBluetooth succeeds.  The pointer is
     * stable while this object lives, and streams hold a reference on this
     * object, so a stream never observes a freed session. */
    CA2dpSession *GetBluetoothSession(void)
    {
        return m_pSession;
    }

    /* Acquire/Release guard the AVRCP session lifetime: after Acquire the
     * caller may safely call session methods until the matching Release;
     * StopBluetooth() waits for all references to drop before deleting. */
    CAvrcpSession *AcquireAvrcpSession();
    void ReleaseAvrcpSession();
    /* AVRCP volume keys (0x41/0x42/0x43) consumed on this endpoint instead of
     * becoming global HID volume keys; Release events are ignored. */
    void OnAvrcpVolumeButton(_In_ UCHAR Opcode, _In_ BOOLEAN Release);
    /* Topology miniport reports whether its IPortEvents QI succeeded so the
     * volume-notify chain is observable through GET_STATUS. */
    void NoteTopoPortEvents(_In_ BOOLEAN Ok);

    /* Endpoint volume / mute state (KSNODETYPE_VOLUME / KSNODETYPE_MUTE in
     * the topology filter).  Level is in 1/65536 dB, range -96..0 dB. */
    void  GetEndpointVolume(_Out_ LONG *Level, _Out_ BOOLEAN *Muted);
    void  SetEndpointVolumeFromHost(_In_ LONG Level, _In_ BOOLEAN Muted);
    NTSTATUS SetEndpointVolumeFromAvrcp(_In_ ULONG Volume);
    void  OnAvrcpVolumeFromRemote(_In_ ULONG Volume);
    void  RegisterVolumeNotify(_In_opt_ PVOID Context,
                               _In_opt_ PFN_EAD_VOLUME_NOTIFY Notify);
    void  UnregisterVolumeNotify(_In_opt_ PVOID Context);
    void  NotifyVolumeChanged();
    /* Bluetooth link presence (from BRB_ACL_GET_MODE in the A2DP session
     * thread) for the topology jack-description IsConnected state. */
    void  RegisterLinkNotify(_In_opt_ PVOID Context,
                             _In_opt_ PFN_EAD_LINK_NOTIFY Notify);
    void  UnregisterLinkNotify(_In_opt_ PVOID Context);
    void  SetLinkConnected(_In_ BOOLEAN Connected);
    BOOLEAN IsLinkConnected() const { return m_LinkConnected != 0; }
    ULONG GetEndpointAvrcpVolume();
    void  SendMediaKey(_In_ UCHAR Opcode, _In_ BOOLEAN Release);
    /* Diagnostic counters for EAD_STATUS (loose reads are fine). */
    void  GetVolumeDiagnostics(_Out_ ULONG *NotifyCount,
                               _Out_ ULONG *TopoPortEvents,
                               _Out_ ULONG *VhfSubmits,
                               _Out_ ULONG *VhfDrops);

    /* Configuration exposed through the control device (ead_ioctl.h).
     * Multiple threads read these (session thread, pump thread, IOCTL
     * dispatch); each field is a 32-bit interlocked slot. */
    ULONG GetPreferredCodec() const { return (ULONG)m_PreferredCodec; }
    ULONG GetDeviceAddressLow() const { return m_DeviceAddressLow; }
    ULONG GetDeviceAddressHigh() const { return m_DeviceAddressHigh; }
    const WCHAR *GetDeviceName() const { return m_DeviceName; }
    void  SetDeviceIdentity(_In_opt_ PCWSTR Name, _In_ ULONGLONG Address);
    ULONG GetLdacEqmid() const { return (ULONG)m_LdacEqmid; }
    ULONG GetLhdcQuality() const { return (ULONG)m_LhdcQuality; }
    ULONG GetTestTone() const { return (ULONG)m_TestTone; }
    void  SetConfiguration(_In_ ULONG PreferredCodec, _In_ ULONG LdacEqmid,
                           _In_ ULONG LhdcQuality, _In_ ULONG TestTone);
    void  GetConfiguration(_Out_ EAD_CONFIG *Config) const;

    /* Latest pump figures, published by the audio pump under a spin lock so
     * the IOCTL path never dereferences the pump object itself. */
    void  PublishPumpSnapshot(_In_ const EAD_PUMP_SNAPSHOT *Snapshot);
    void  GetPumpSnapshot(_Out_ EAD_PUMP_SNAPSHOT *Snapshot);

    /* Per-adapter control device (review 3.6): each FDO owns its own device
     * object/symlink instead of a driver-wide singleton. */
    PDEVICE_OBJECT GetControlDevice(void) const { return m_ControlDevice; }
    const UNICODE_STRING *GetControlLinkName(void) const { return &m_ControlLinkName; }
    BOOLEAN ControlIsFixed(void) const { return m_ControlIsFixed; }
    void SetControlDevice(_In_opt_ PDEVICE_OBJECT Device,
                          _In_opt_ PCWSTR LinkName, _In_ BOOLEAN IsFixed);

private:
    PDEVICE_OBJECT      m_pDeviceObject;
    POWER_STATE         m_PowerState;
    CA2dpBthTransport  *m_pTransport;
    CA2dpSession       *m_pSession;
    CAvrcpSession      *m_pAvrcp;

    PDEVICE_OBJECT      m_ControlDevice;
    UNICODE_STRING      m_ControlLinkName;
    WCHAR               m_ControlLinkBuf[64];
    BOOLEAN             m_ControlIsFixed;

    ULONG               m_DeviceAddressLow;
    ULONG               m_DeviceAddressHigh;
    WCHAR               m_DeviceName[EAD_DEVICE_NAME_CHARS];
    ULONG               m_AvrcpMode;       /* 0 off, 1 client only, 2 client+server */
    EAD_VHF_KEY_STATE   m_Vhf;            /* media-key HID */

    volatile LONG       m_PreferredCodec;
    volatile LONG       m_LdacEqmid;
    volatile LONG       m_LhdcQuality;
    volatile LONG       m_TestTone;
    KSPIN_LOCK          m_PumpLock;
    EAD_PUMP_SNAPSHOT m_PumpSnapshot;

    /* Endpoint volume / AVRCP volume bridge.
     *
     * m_EndpointLevel/m_EndpointMuted are the exact endpoint state exposed
     * through the topology nodes (clamped to -96..0 dB, no snapping: Windows
     * sends non-grid taper values and snapping made the slider coarse).
     * m_AvrcpVolume is the last AVRCP value the host sent or the headset
     * reported.  A short timestamp window suppresses the headset's quantised
     * echo of a host SET without ever leaving a sticky "pending" state that
     * could swallow a later real volume-button report. */
    KSPIN_LOCK          m_VolumeLock;
    LONG                m_EndpointLevel;   /* 1/65536 dB, -96..0 dB */
    BOOLEAN             m_EndpointMuted;
    ULONG               m_AvrcpVolume;     /* 0..127, 0xFF unknown */
    ULONG               m_LastHostAvrcp;   /* last host-requested value */
    ULONGLONG           m_LastHostTick;    /* KeQueryInterruptTime of that set */
    PVOID               m_VolumeNotifyContext;
    PFN_EAD_VOLUME_NOTIFY m_VolumeNotify;
    ULONG               m_VolumeNotifyCount; /* diagnostic */
    ULONG               m_TopoPortEventsOk;  /* diagnostic, see NoteTopoPortEvents */
    /* In-flight references: an Acquire bumps m_AvrcpRefs (the idle event
     * stays clear); the last Release sets m_AvrcpIdle.  StopBluetooth waits
     * on it before deleting the session, so an acquired pointer can never
     * be freed underneath its holder.  Same pattern for the volume-notify
     * callback (m_NotifyRefs / m_NotifyIdle) so the miniport can unregister
     * and release its port-event list without racing an in-flight thunk. */
    volatile LONG       m_AvrcpRefs;
    KEVENT              m_AvrcpIdle;
    volatile LONG       m_NotifyRefs;
    KEVENT              m_NotifyIdle;

    /* Link/jack presence state, registered by the topology miniport. */
    volatile LONG       m_LinkConnected;
    PVOID               m_LinkNotifyContext;
    PFN_EAD_LINK_NOTIFY m_LinkNotify;
    volatile LONG       m_LinkRefs;
    KEVENT              m_LinkIdle;
};

/* Control device lifecycle (Adapter.cpp).  Each adapter instance creates its
 * own control device; the first one keeps the fixed \\.\EadCtl symlink for
 * the existing app, further instances use \\.\EadCtl<N>. */
NTSTATUS EadCreateControlDevice(_In_ PDEVICE_OBJECT Fdo,
                                _In_ CAdapterCommon *Adapter);
void     EadDestroyControlDevice(_In_ CAdapterCommon *Adapter);

#endif /* _EAD_A2DP_ADAPTER_H_ */
