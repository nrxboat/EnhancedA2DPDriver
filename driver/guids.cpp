/*=============================================================================
 * guids.cpp — definitions for the PortCls interface and class GUIDs.
 *
 * portcls.h declares these with DEFINE_GUID, which (without INITGUID) is a
 * declaration only — the WDK does not ship definitions in any kernel library.
 * Every PortCls driver therefore carries definitions like these; the values
 * are transcribed from the public portcls.h.
 *===========================================================================*/

#include <ntddk.h>
#include <devpropdef.h>
#include <portcls.h>

/* Bluetooth profile-driver interface.  bthguid.h declares it with DEFINE_GUID
 * (declaration only); the value below is transcribed from that header's
 * comment block and from bthddi.h's QUERY_INTERFACE documentation. */
extern "C" const GUID GUID_BTHDDI_PROFILE_DRIVER_INTERFACE =
    { 0x94a59aa8, 0x4383, 0x4286, { 0xaa, 0x4f, 0x34, 0xa1, 0x60, 0xf4, 0x00, 0x04 } };

/* DEVPKEY_Bluetooth_DeviceAddress (bthguid.h): the peer's BD_ADDR as a
 * 12-hex-digit string.  Declared there with DEFINE_DEVPROPKEY, which without
 * INITGUID is also a declaration only. */
extern "C" const DEVPROPKEY DEVPKEY_Bluetooth_DeviceAddress =
    { { 0x2bd67d8b, 0x8beb, 0x48d5, { 0x87, 0xe0, 0x6c, 0xda, 0x34, 0x28, 0x04, 0x0a } }, 1 };

/* Interfaces */

extern "C" const GUID IID_IAdapterPowerManagement =
    { 0x793417D0, 0x35FE, 0x11D1, { 0xAD, 0x08, 0x00, 0xA0, 0xC9, 0x0A, 0xB1, 0xB0 } };

extern "C" const GUID IID_IMiniport =
    { 0xb4c90a24, 0x5791, 0x11d0, { 0x86, 0xf9, 0x00, 0xa0, 0xc9, 0x11, 0xb5, 0x44 } };

extern "C" const GUID IID_IMiniportTopology =
    { 0xb4c90a31, 0x5791, 0x11d0, { 0x86, 0xf9, 0x00, 0xa0, 0xc9, 0x11, 0xb5, 0x44 } };

extern "C" const GUID IID_IMiniportWaveRT =
    { 0x0f9fc4d6, 0x6061, 0x4f3c, { 0xb1, 0xfc, 0x07, 0x5e, 0x35, 0xf7, 0x96, 0x0a } };

extern "C" const GUID IID_IMiniportWaveRTStream =
    { 0x000ac9ab, 0xfaab, 0x4f3d, { 0x94, 0x55, 0x6f, 0xf8, 0x30, 0x6a, 0x74, 0xa0 } };

extern "C" const GUID IID_IMiniportWaveRTStreamNotification =
    { 0x23759128, 0x96f1, 0x423b, { 0xab, 0x4d, 0x81, 0x63, 0x5b, 0xcf, 0x8c, 0xa1 } };

/* PortCls port event-list interface, used by the topology volume/mute nodes
 * to notify Windows when the headset changes absolute volume. */
extern "C" const GUID IID_IPortEvents =
    { 0xA80F29C4, 0x5498, 0x11D2, { 0x95, 0xD9, 0x00, 0xC0, 0x4F, 0xB9, 0x25, 0xD3 } };

/* Classes */

extern "C" const GUID CLSID_PortTopology =
    { 0xb4c90a32, 0x5791, 0x11d0, { 0x86, 0xf9, 0x00, 0xa0, 0xc9, 0x11, 0xb5, 0x44 } };

extern "C" const GUID CLSID_PortWaveRT =
    { 0xcc9be57a, 0xeb9e, 0x42b4, { 0x94, 0xfc, 0x0c, 0xad, 0x3d, 0xbc, 0xe7, 0xfa } };

/* Device class GUID for the configuration control device (IoCreateDeviceSecure):
 * private to this project; it only gives the administrator a class key under
 * which to override the device's default security if desired. */
extern "C" const GUID GUID_DEVCLASS_EAD_CONTROL =
    { 0x6c3a5d2e, 0x9b14, 0x4e7a, { 0x8c, 0x21, 0x5d, 0x9f, 0x0a, 0x2b, 0x7c, 0x34 } };
