/*=============================================================================
 * Adapter.h — adapter common object and the PortCls device extension view.
 *===========================================================================*/

#ifndef _EAD_A2DP_ADAPTER_H_
#define _EAD_A2DP_ADAPTER_H_

#include "EadA2dp.h"
#include <ead_ioctl.h>

class CA2dpBthTransport;
class CA2dpSession;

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

    PDEVICE_OBJECT      m_ControlDevice;
    UNICODE_STRING      m_ControlLinkName;
    WCHAR               m_ControlLinkBuf[64];
    BOOLEAN             m_ControlIsFixed;

    ULONG               m_DeviceAddressLow;
    ULONG               m_DeviceAddressHigh;
    WCHAR               m_DeviceName[EAD_DEVICE_NAME_CHARS];

    volatile LONG       m_PreferredCodec;
    volatile LONG       m_LdacEqmid;
    volatile LONG       m_LhdcQuality;
    volatile LONG       m_TestTone;
    KSPIN_LOCK          m_PumpLock;
    EAD_PUMP_SNAPSHOT m_PumpSnapshot;
};

/* Control device lifecycle (Adapter.cpp).  Each adapter instance creates its
 * own control device; the first one keeps the fixed \\.\EadCtl symlink for
 * the existing app, further instances use \\.\EadCtl<N>. */
NTSTATUS EadCreateControlDevice(_In_ PDEVICE_OBJECT Fdo,
                                _In_ CAdapterCommon *Adapter);
void     EadDestroyControlDevice(_In_ CAdapterCommon *Adapter);

#endif /* _EAD_A2DP_ADAPTER_H_ */
