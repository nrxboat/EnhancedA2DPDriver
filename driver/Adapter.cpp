/*=============================================================================
 * Adapter.cpp — DriverEntry / AddDevice / StartDevice and the adapter common.
 *
 * This is the PortCls adapter half: it creates the adapter common object,
 * registers adapter power management, then installs the two subdevices that
 * make up a render endpoint — the WaveRT wave filter and the topology filter
 * — and wires their bridge pins together with
 * PcRegisterPhysicalConnection.
 *
 * Once this runs, PnP has a KS render endpoint under the A2DP device node:
 * the audio stack can enumerate it, WASAPI can open it, and the wave
 * miniport's timer advances the position in real time.  The audio content
 * itself still has nowhere to go; AVDTP/L2CAP and the codec path attach to
 * the stream next (see docs/portcls-skeleton-plan.md).
 *===========================================================================*/

#include "Adapter.h"
#include "BthTransport.h"
#include "A2dpSession.h"
#include "BthDiag.h"
#include <wdmsec.h>

/*-----------------------------------------------------------------------------
 * Pool allocation for CUnknown-based classes.
 *
 * stdunk.h's inline operators are disabled (_NEW_DELETE_OPERATORS_); this is
 * the replacement allocation used by every `new (POOL_FLAG_..., tag) Class`
 * in the driver.  It zeroes the allocation like the DDK operators did, since
 * CUnknown-based classes rely on members starting at zero where their
 * constructors do not set them.  operator delete is left to stdunk.lib.
 *---------------------------------------------------------------------------*/

void * __cdecl operator new(size_t Size, POOL_FLAGS PoolFlags, ULONG Tag)
{
    /* The analyzer cannot see the call sites' flags and warns that this
     * allocation might be executable.  Every caller passes
     * POOL_FLAG_NON_PAGED (the CUnknown classes below); no call site requests
     * executable memory, and none should. */
#pragma warning(suppress: 28160)
    PVOID p = ExAllocatePool2(PoolFlags, Size, Tag);
    if (p != NULL)
    {
        RtlZeroMemory(p, Size);
    }
    return p;
}

/* The deleting-destructor path calls the sized operator delete; stdunk.lib
 * only provides the unsized one. */
void __cdecl operator delete(void *p, size_t Size)
{
    UNREFERENCED_PARAMETER(Size);
    if (p != NULL)
    {
        ExFreePool(p);
    }
}

/* M1 start-failure probe removed (M1 passed 2026-10-23).  If a future start
 * failure needs localizing without a crash, docs/crash-investigation.md
 * describes the technique: the driver wrote ProbeStep/ProbeStatus/ProbeQI*
 * into its service key and one failed start was enough to find the failing
 * call. */

/*-----------------------------------------------------------------------------
 * Driver entry points
 *---------------------------------------------------------------------------*/
extern "C" DRIVER_INITIALIZE DriverEntry;
DRIVER_ADD_DEVICE AddDevice;

NTSTATUS StartDevice
(
    _In_ PDEVICE_OBJECT  DeviceObject,
    _In_ PIRP            Irp,
    _In_ PRESOURCELIST   ResourceList
);

_Function_class_(DRIVER_DISPATCH)
NTSTATUS PnpHandler
(
    _In_ PDEVICE_OBJECT  DeviceObject,
    _Inout_ PIRP         Irp
);

/* PortCls's dispatch entries saved before the control-device wrappers take
 * over; every request that is not for the control device is chained there. */
static PDRIVER_DISPATCH g_EadOrigCreate = NULL;
static PDRIVER_DISPATCH g_EadOrigCleanup = NULL;
static PDRIVER_DISPATCH g_EadOrigClose = NULL;
static PDRIVER_DISPATCH g_EadOrigDeviceControl = NULL;

/*=============================================================================
 * InstallSubdevice
 *
 * Creates a port/miniport pair, initializes the port with it, and registers
 * the combination as a named subdevice.  Modelled on the DDK samples'
 * helper of the same name, minus the dynamic-interface machinery the
 * sideband samples need (our interfaces are declared statically by the INF).
 *===========================================================================*/
#pragma code_seg("PAGE")

static NTSTATUS InstallSubdevice
(
    _In_  PDEVICE_OBJECT                   DeviceObject,
    _In_  PIRP                             Irp,
    _In_  PRESOURCELIST                    ResourceList,
    _In_  REFCLSID                         PortClassId,
    _In_  PFN_EAD_CREATE_MINIPORT       MiniportCreate,
    _In_  PWSTR                            Name,
    _In_  PUNKNOWN                         AdapterCommon,
    _Out_ PUNKNOWN                        *OutUnknown
)
{
    PAGED_CODE();

    NTSTATUS    ntStatus;
    PPORT       port = NULL;
    PUNKNOWN    miniport = NULL;

    ASSERT(DeviceObject != NULL);
    ASSERT(Name != NULL);
    ASSERT(OutUnknown != NULL);

    *OutUnknown = NULL;

    ntStatus = PcNewPort(&port, PortClassId);

    if (NT_SUCCESS(ntStatus))
    {
        ntStatus = MiniportCreate(&miniport, AdapterCommon);
    }

    if (NT_SUCCESS(ntStatus))
    {
        ntStatus = port->Init(DeviceObject, Irp, miniport, AdapterCommon, ResourceList);

        if (NT_SUCCESS(ntStatus))
        {
            ntStatus = PcRegisterSubdevice(DeviceObject, Name, port);
        }
    }

    if (NT_SUCCESS(ntStatus))
    {
        /* Hand out the PORT pointer itself.  PcRegisterPhysicalConnection
         * resolves each unknown by QI-ing it for IID_ISubdevice
         * ({B4C90A61-...}), which the port implements - this is the same
         * pointer PcRegisterSubdevice just accepted (ProbeQI1 confirms the
         * QI succeeds).  Do NOT QI for IID_IUnknown here: portcls.sys's
         * kernel IUnknown is {00000000-0000-0000-0000-C00000000046}
         * (km/punknown.h), not the COM-standard value, and this build's
         * IID_IUnknown constant is the standard one - the mismatch makes
         * the port reject the QI with STATUS_INVALID_PARAMETER (measured:
         * ProbeStep 0x205).  A miniport does not implement IID_ISubdevice,
         * so it cannot be handed out either. */
        *OutUnknown = PUNKNOWN(port);
        port->AddRef();
    }

    if (miniport != NULL)
    {
        miniport->Release();
    }
    if (port != NULL)
    {
        port->Release();
    }

    return ntStatus;
}

/*=============================================================================
 * StartDevice
 *===========================================================================*/
#pragma code_seg("PAGE")

NTSTATUS StartDevice
(
    _In_ PDEVICE_OBJECT  DeviceObject,
    _In_ PIRP            Irp,
    _In_ PRESOURCELIST   ResourceList
)
{
    PAGED_CODE();

    NTSTATUS                    ntStatus = STATUS_SUCCESS;
    PPortClassDeviceContext     extension;
    PUNKNOWN                    waveUnknown = NULL;
    PUNKNOWN                    topoUnknown = NULL;
    CAdapterCommon             *adapterCommon = NULL;

    ASSERT(DeviceObject != NULL);
    ASSERT(Irp != NULL);
    ASSERT(ResourceList != NULL);

    extension = static_cast<PPortClassDeviceContext>(DeviceObject->DeviceExtension);
    ASSERT(extension != NULL);

    adapterCommon = new (POOL_FLAG_NON_PAGED, EAD_POOLTAG) CAdapterCommon(NULL);
    if (adapterCommon == NULL)
    {
        return STATUS_INSUFFICIENT_RESOURCES;
    }

    /* The creator's reference.  CUnknown's constructor (stdunk.lib)
     * initializes the refcount to ZERO, unlike the DDK samples where the
     * creator follows construction with an AddRef (sysvad: "(*Unknown)->AddRef()").
     * Without this one reference the only count on the object is the one
     * PcRegisterAdapterPowerManagement takes; the error path below would then
     * Release() away that last count while PortCls still holds the pointer in
     * the FDO extension (+0x118), and its PnpStopDevice rollback trips a
     * use-after-free (0xC2/0x99 without verifier, 0x50 with it). */
    adapterCommon->AddRef();

    ntStatus = adapterCommon->Init(DeviceObject, extension->m_DoNotUsePhysicalDeviceObject);

    if (NT_SUCCESS(ntStatus))
    {
        /* Power management needs to be registered so PortCls can deliver
         * D0/D3 transitions; the object carries the pointer. */
        ntStatus = PcRegisterAdapterPowerManagement(PUNKNOWN(adapterCommon), DeviceObject);
    }

    if (NT_SUCCESS(ntStatus))
    {
        ntStatus = InstallSubdevice(DeviceObject,
                                    Irp,
                                    ResourceList,
                                    CLSID_PortWaveRT,
                                    CreateMiniportWaveRT,
                                    EAD_WAVE_SUBDEVICE_NAME,
                                    PUNKNOWN(adapterCommon),
                                    &waveUnknown);
    }

    if (NT_SUCCESS(ntStatus))
    {
        ntStatus = InstallSubdevice(DeviceObject,
                                    Irp,
                                    ResourceList,
                                    CLSID_PortTopology,
                                    CreateMiniportTopology,
                                    EAD_TOPOLOGY_SUBDEVICE_NAME,
                                    PUNKNOWN(adapterCommon),
                                    &topoUnknown);
    }

    if (NT_SUCCESS(ntStatus))
    {
        /* Wave bridge pin -> topology input pin.  The pin numbers must match
         * the pin order in Tables.h. */
        ntStatus = PcRegisterPhysicalConnection(DeviceObject,
                                                waveUnknown,
                                                EAD_PIN_WAVE_BRIDGE,
                                                topoUnknown,
                                                EAD_PIN_TOPO_WAVEOUT);
        if (!NT_SUCCESS(ntStatus))
        {
            EAD_DPF("StartDevice: PcRegisterPhysicalConnection failed 0x%08X\n", ntStatus);
        }
    }

    if (NT_SUCCESS(ntStatus))
    {
        /* Ownership of the adapter common moves to the device extension;
         * PnpHandler releases it on remove. */
        extension->m_pCommon = PUNKNOWN(adapterCommon);

        /* Bluetooth comes up behind the endpoint, not in front of it: a
         * failure to reach the radio or the headset must not make the audio
         * endpoint disappear (the user can still see the device, and a later
         * reconnect/PnP cycle retries).  The session thread logs its own
         * progress (BthDiag.h). */
        {
            NTSTATUS btStatus = adapterCommon->StartBluetooth(
                                    extension->m_DoNotUsePhysicalDeviceObject);
            if (!NT_SUCCESS(btStatus))
            {
                EAD_DPF("StartDevice: Bluetooth session not started 0x%08X\n", btStatus);
            }
        }

        /* Configuration/status control device.  Not fatal if it cannot be
         * created: the audio endpoint must keep working without the app. */
        {
            NTSTATUS ctlStatus = EadCreateControlDevice(DeviceObject, adapterCommon);
            if (!NT_SUCCESS(ctlStatus))
            {
                EAD_DPF("StartDevice: control device not created 0x%08X\n", ctlStatus);
            }
        }

        adapterCommon = NULL;
        EAD_DPF("StartDevice: wave + topology registered, endpoint installed\n");
    }

    EAD_SAFE_RELEASE(waveUnknown);
    EAD_SAFE_RELEASE(topoUnknown);

    if (adapterCommon != NULL)
    {
        adapterCommon->Release();
    }

    return ntStatus;
}

/*=============================================================================
 * AddDevice
 *===========================================================================*/
#pragma code_seg("PAGE")

NTSTATUS AddDevice
(
    _In_ PDRIVER_OBJECT  DriverObject,
    _In_ PDEVICE_OBJECT  PhysicalDeviceObject
)
{
    PAGED_CODE();

    /* Room for the wave and topology subdevices.  The extension size is 0:
     * PortCls allocates its own device context (see Adapter.h). */
    return PcAddAdapterDevice(DriverObject,
                              PhysicalDeviceObject,
                              PCPFNSTARTDEVICE(StartDevice),
                              4,
                              0);
}

/*=============================================================================
 * PnpHandler
 *
 * PortCls handles PnP; we only need to run before removal to release the
 * adapter common object the device extension holds.
 *===========================================================================*/
#pragma code_seg("PAGE")

_Function_class_(DRIVER_DISPATCH)
NTSTATUS PnpHandler
(
    _In_    PDEVICE_OBJECT  DeviceObject,
    _Inout_ PIRP            Irp
)
{
    PAGED_CODE();

    PIO_STACK_LOCATION stack = IoGetCurrentIrpStackLocation(Irp);

    if (stack->MinorFunction == IRP_MN_REMOVE_DEVICE)
    {
        PPortClassDeviceContext extension =
            static_cast<PPortClassDeviceContext>(DeviceObject->DeviceExtension);
        if (extension != NULL)
        {
            /* The control device holds a reference to the adapter common;
             * tear it down before the extension's reference is released. */
            CAdapterCommon *adapter =
                static_cast<CAdapterCommon *>(extension->m_pCommon);
            if (adapter != NULL)
            {
                EadDestroyControlDevice(adapter);
            }
            if (extension->m_pCommon != NULL)
            {
                EAD_SAFE_RELEASE(extension->m_pCommon);
            }
        }
    }

    return PcDispatchIrp(DeviceObject, Irp);
}

/*=============================================================================
 * Configuration control device (ead_ioctl.h)
 *
 * A single control device exposes IOCTL_EAD_GET_STATUS / GET_CONFIG /
 * SET_CONFIG so the configuration app can read live state and choose the
 * preferred codec / LDAC quality / test tone without elevation.  It is a
 * separate device object (not the PortCls FDO) because it needs its own
 * security descriptor (Authenticated Users read/write, no admin required).
 *
 * Create/Cleanup/Close/DeviceControl dispatch entries are wrapped in
 * DriverEntry: requests for the control device are handled here; everything
 * else (KS filter opens, PortCls internals) is chained to the handler that
 * PcInitializeAdapterDriver installed.
 *===========================================================================*/
#pragma code_seg("PAGE")

#define EAD_CONTROL_MAGIC    0x32435441u     /* 'ATC2' */
#define EAD_CONTROL_SDDL     L"D:P(A;;GA;;;SY)(A;;GA;;;BA)(A;;GRGW;;;AU)"

extern "C" const GUID GUID_DEVCLASS_EAD_CONTROL;

typedef struct _EAD_CONTROL_DEVICE_EXTENSION
{
    ULONG           Magic;
    KSPIN_LOCK      Lock;
    CAdapterCommon *Adapter;    /* strong reference while the device exists */
    BOOLEAN         Removed;
} EAD_CONTROL_DEVICE_EXTENSION, *PEAD_CONTROL_DEVICE_EXTENSION;

/* First adapter keeps the historical \Device\EadCtl / \DosDevices\EadCtl
 * names; additional adapters get a numeric suffix.  The fixed-name claim is
 * an atomic CAS so two concurrent StartDevice calls cannot collide. */
static volatile LONG g_EadControlFixedInUse = 0;
static volatile LONG g_EadControlSerial = 0;

static void EadFormatControlName(_Out_writes_(Capacity) PWSTR Out,
                                 _In_ size_t Capacity,
                                 _In_ PCWSTR Base, _In_ ULONG Suffix)
{
    size_t n = 0;

    while (Base[n] != L'\0' && n + 1 < Capacity) {
        Out[n] = Base[n];
        n++;
    }
    if (Suffix != 0) {
        WCHAR digits[12];
        int count = 0;

        while (Suffix > 0 && count < (int)(sizeof(digits) / sizeof(digits[0]))) {
            digits[count++] = (WCHAR)(L'0' + (Suffix % 10));
            Suffix /= 10;
        }
        while (count > 0 && n + 1 < Capacity) {
            Out[n++] = digits[--count];
        }
    }
    Out[n] = L'\0';
}

static BOOLEAN EadIsControlDevice(_In_opt_ PDEVICE_OBJECT DeviceObject)
{
    if (DeviceObject == NULL || DeviceObject->DeviceExtension == NULL ||
        DeviceObject->DeviceType != FILE_DEVICE_UNKNOWN)
    {
        return FALSE;
    }
    return (*(volatile ULONG *)DeviceObject->DeviceExtension ==
            EAD_CONTROL_MAGIC) ? TRUE : FALSE;
}

static NTSTATUS EadChainDispatch(_In_opt_ PDRIVER_DISPATCH Original,
                                    _In_ PDEVICE_OBJECT DeviceObject,
                                    _Inout_ PIRP Irp)
{
    if (Original != NULL)
    {
        return Original(DeviceObject, Irp);
    }
    Irp->IoStatus.Status = STATUS_INVALID_DEVICE_REQUEST;
    Irp->IoStatus.Information = 0;
    IoCompleteRequest(Irp, IO_NO_INCREMENT);
    return STATUS_INVALID_DEVICE_REQUEST;
}

_Function_class_(DRIVER_DISPATCH)
static NTSTATUS EadCtlCreateDispatch(_In_ PDEVICE_OBJECT DeviceObject,
                                        _Inout_ PIRP Irp)
{
    PAGED_CODE();

    if (!EadIsControlDevice(DeviceObject))
    {
        return EadChainDispatch(g_EadOrigCreate, DeviceObject, Irp);
    }

    {
        PEAD_CONTROL_DEVICE_EXTENSION ext =
            (PEAD_CONTROL_DEVICE_EXTENSION)DeviceObject->DeviceExtension;
        NTSTATUS status = ext->Removed ? STATUS_DEVICE_REMOVED : STATUS_SUCCESS;

        Irp->IoStatus.Status = status;
        Irp->IoStatus.Information = 0;
        IoCompleteRequest(Irp, IO_NO_INCREMENT);
        return status;
    }
}

_Function_class_(DRIVER_DISPATCH)
static NTSTATUS EadCtlCleanupDispatch(_In_ PDEVICE_OBJECT DeviceObject,
                                         _Inout_ PIRP Irp)
{
    PAGED_CODE();

    if (!EadIsControlDevice(DeviceObject))
    {
        return EadChainDispatch(g_EadOrigCleanup, DeviceObject, Irp);
    }

    Irp->IoStatus.Status = STATUS_SUCCESS;
    Irp->IoStatus.Information = 0;
    IoCompleteRequest(Irp, IO_NO_INCREMENT);
    return STATUS_SUCCESS;
}

_Function_class_(DRIVER_DISPATCH)
static NTSTATUS EadCtlCloseDispatch(_In_ PDEVICE_OBJECT DeviceObject,
                                       _Inout_ PIRP Irp)
{
    PAGED_CODE();

    if (!EadIsControlDevice(DeviceObject))
    {
        return EadChainDispatch(g_EadOrigClose, DeviceObject, Irp);
    }

    Irp->IoStatus.Status = STATUS_SUCCESS;
    Irp->IoStatus.Information = 0;
    IoCompleteRequest(Irp, IO_NO_INCREMENT);
    return STATUS_SUCCESS;
}

static NTSTATUS EadHandleControlIoctl(_In_ CAdapterCommon *Adapter,
                                         _In_ ULONG Code,
                                         _In_reads_bytes_opt_(InputLength) PVOID Buffer,
                                         _In_ ULONG InputLength,
                                         _In_ ULONG OutputLength,
                                         _Out_ ULONG *InfoOut)
{
    *InfoOut = 0;

    switch (Code)
    {
    case IOCTL_EAD_GET_STATUS:
        {
            EAD_STATUS st;
            EAD_CONFIG cfg;
            EAD_PUMP_SNAPSHOT pump;
            CA2dpSession *session;

            if (OutputLength < sizeof(EAD_STATUS) || Buffer == NULL)
            {
                *InfoOut = sizeof(EAD_STATUS);
                return STATUS_BUFFER_TOO_SMALL;
            }

            RtlZeroMemory(&st, sizeof(st));
            st.Size = sizeof(st);
            st.Version = EAD_IOCTL_VERSION;

            Adapter->GetConfiguration(&cfg);
            st.PreferredCodec = cfg.PreferredCodec;
            st.LdacEqmidConfig = cfg.LdacEqmid;
            st.LhdcQualityConfig = cfg.LhdcQuality;
            st.TestTone = cfg.TestTone;

            session = Adapter->GetBluetoothSession();
            if (session != NULL)
            {
                EAD_SESSION_STATE state;

                RtlZeroMemory(&state, sizeof(state));
                session->GetState(&state);
                st.Streaming = state.Streaming ? 1u : 0u;
                st.NegotiatedCodec = (ULONG)state.Codec;
                st.Attempts = state.Attempts;
                st.StreamRate = state.StreamRate;
                st.StreamChannels = state.StreamChannels;
                st.StreamBits = state.StreamBits;
                st.SinkDelayTenthMs = state.SinkDelayTenthMs;
                if (state.Codec == EAD_CODEC_SBC)
                {
                    st.SampleRate = avdtp_sbc_sf_hz(state.SbcConfig.sampling_freq);
                    st.Channels = avdtp_sbc_channels(state.SbcConfig.channel_mode);
                }
                else if (state.Codec == EAD_CODEC_LDAC)
                {
                    st.SampleRate = avdtp_ldac_sf_hz(state.LdacConfig.sampling_freq);
                    st.Channels = avdtp_ldac_channels(state.LdacConfig.channel_mode);
                }
                else if (state.Codec == EAD_CODEC_LHDC)
                {
                    st.SampleRate = avdtp_lhdc_sf_hz(state.LhdcConfig.sampling_freq);
                    st.Channels = 2;
                }
            }

            Adapter->GetPumpSnapshot(&pump);
            st.PumpConfigured = pump.Configured;
            st.EncoderCodec = pump.Codec;
            st.BitrateKbps = pump.BitrateKbps;
            st.BitsPerSample = pump.BitsPerSample;
            st.LdacEqmidInUse = pump.LdacEqmid;
            st.LhdcQualityInUse = pump.LhdcQuality;
            st.Frames = pump.Frames;
            st.PacketsSent = pump.PacketsSent;
            st.PacketsFailed = pump.PacketsFailed;
            st.FramesPerSec = pump.FramesPerSec;
            st.MaxLagMs = pump.MaxLagMs;
            st.Resyncs = pump.Resyncs;
            st.SendMaxUs = pump.SendMaxUs;
            st.SendAvgUs = pump.SendAvgUs;
            st.WakesPerSec = pump.WakesPerSec;
            st.ConfigStatus = pump.ConfigStatus;

            RtlCopyMemory(Buffer, &st, sizeof(st));
            *InfoOut = sizeof(st);
            return STATUS_SUCCESS;
        }

    case IOCTL_EAD_GET_INFO:
        {
            EAD_DEVICE_INFO info;
            const WCHAR *name;
            ULONG chars = 0;

            if (OutputLength < sizeof(EAD_DEVICE_INFO) || Buffer == NULL)
            {
                *InfoOut = sizeof(EAD_DEVICE_INFO);
                return STATUS_BUFFER_TOO_SMALL;
            }
            RtlZeroMemory(&info, sizeof(info));
            info.Size = sizeof(info);
            info.Version = EAD_IOCTL_VERSION;
            info.AddressLow = Adapter->GetDeviceAddressLow();
            info.AddressHigh = Adapter->GetDeviceAddressHigh();
            name = Adapter->GetDeviceName();
            while (name != NULL && name[chars] != L'\0' &&
                   chars + 1 < EAD_DEVICE_NAME_CHARS) {
                info.Name[chars] = name[chars];
                chars++;
            }
            info.Name[chars] = L'\0';
            info.NameChars = chars + 1;
            RtlCopyMemory(Buffer, &info, sizeof(info));
            *InfoOut = sizeof(info);
            return STATUS_SUCCESS;
        }

    case IOCTL_EAD_GET_CONFIG:
        {
            EAD_CONFIG cfg;

            if (OutputLength < sizeof(EAD_CONFIG) || Buffer == NULL)
            {
                *InfoOut = sizeof(EAD_CONFIG);
                return STATUS_BUFFER_TOO_SMALL;
            }
            Adapter->GetConfiguration(&cfg);
            RtlCopyMemory(Buffer, &cfg, sizeof(cfg));
            *InfoOut = sizeof(cfg);
            return STATUS_SUCCESS;
        }

    case IOCTL_EAD_SET_CONFIG:
        {
            EAD_CONFIG cfg;
            EAD_CONFIG now;

            if (InputLength < sizeof(EAD_CONFIG) || Buffer == NULL)
            {
                return STATUS_INVALID_PARAMETER;
            }
            RtlCopyMemory(&cfg, Buffer, sizeof(cfg));
            if (cfg.Size != sizeof(EAD_CONFIG) ||
                cfg.Version != EAD_IOCTL_VERSION)
            {
                return STATUS_REVISION_MISMATCH;
            }
            if (cfg.PreferredCodec > EAD_CODEC_PREF_LHDC ||
                cfg.LdacEqmid > EAD_LDAC_EQ_ABR ||
                cfg.LhdcQuality > EAD_LHDC_QUALITY_1000 ||
                cfg.TestTone > 1u)
            {
                return STATUS_INVALID_PARAMETER;
            }

            Adapter->SetConfiguration(cfg.PreferredCodec, cfg.LdacEqmid,
                                      cfg.LhdcQuality, cfg.TestTone);
            Adapter->GetConfiguration(&now);
            if (OutputLength >= sizeof(EAD_CONFIG) && Buffer != NULL)
            {
                RtlCopyMemory(Buffer, &now, sizeof(now));
                *InfoOut = sizeof(now);
            }
            return STATUS_SUCCESS;
        }

    default:
        return STATUS_INVALID_DEVICE_REQUEST;
    }
}

_Function_class_(DRIVER_DISPATCH)
static NTSTATUS EadCtlDeviceControlDispatch(_In_ PDEVICE_OBJECT DeviceObject,
                                               _Inout_ PIRP Irp)
{
    PAGED_CODE();

    if (!EadIsControlDevice(DeviceObject))
    {
        return EadChainDispatch(g_EadOrigDeviceControl, DeviceObject, Irp);
    }

    {
        PIO_STACK_LOCATION stack = IoGetCurrentIrpStackLocation(Irp);
        PEAD_CONTROL_DEVICE_EXTENSION ext =
            (PEAD_CONTROL_DEVICE_EXTENSION)DeviceObject->DeviceExtension;
        CAdapterCommon *adapter = NULL;
        KIRQL oldIrql;
        NTSTATUS status;
        ULONG info = 0;

        KeAcquireSpinLock(&ext->Lock, &oldIrql);
        adapter = ext->Adapter;
        if (adapter != NULL)
        {
            adapter->AddRef();
        }
        KeReleaseSpinLock(&ext->Lock, oldIrql);

        if (adapter == NULL)
        {
            status = STATUS_DEVICE_REMOVED;
        }
        else
        {
            status = EadHandleControlIoctl(adapter,
                                              stack->Parameters.DeviceIoControl.IoControlCode,
                                              Irp->AssociatedIrp.SystemBuffer,
                                              stack->Parameters.DeviceIoControl.InputBufferLength,
                                              stack->Parameters.DeviceIoControl.OutputBufferLength,
                                              &info);
            adapter->Release();
        }

        Irp->IoStatus.Status = status;
        Irp->IoStatus.Information = info;
        IoCompleteRequest(Irp, IO_NO_INCREMENT);
        return status;
    }
}

/* The analyzer cannot see that SetControlDevice transfers ownership of the
 * device object to Adapter (freed in EadDestroyControlDevice), so it reports
 * C6014 on the allocation path; suppress it locally with this reason. */
#pragma warning(push)
#pragma warning(disable: 6014)
NTSTATUS EadCreateControlDevice(_In_ PDEVICE_OBJECT Fdo,
                                   _In_ CAdapterCommon *Adapter)
{
    PAGED_CODE();

    UNICODE_STRING deviceName;
    UNICODE_STRING linkName;
    UNICODE_STRING sddl;
    WCHAR deviceNameBuf[64];
    WCHAR linkNameBuf[64];
    BOOLEAN useFixed;
    ULONG suffix = 0;
    PDEVICE_OBJECT device = NULL;
    PEAD_CONTROL_DEVICE_EXTENSION ext;
    NTSTATUS status;

    if (Fdo == NULL || Adapter == NULL)
    {
        return STATUS_INVALID_PARAMETER;
    }
    if (Adapter->GetControlDevice() != NULL)
    {
        return STATUS_OBJECT_NAME_COLLISION;
    }

    useFixed = (InterlockedCompareExchange(&g_EadControlFixedInUse, 1, 0) == 0)
                   ? TRUE : FALSE;
    if (!useFixed)
    {
        suffix = (ULONG)InterlockedIncrement(&g_EadControlSerial);
    }
    EadFormatControlName(deviceNameBuf, sizeof(deviceNameBuf) / sizeof(WCHAR),
                         L"\\Device\\EadCtl", suffix);
    EadFormatControlName(linkNameBuf, sizeof(linkNameBuf) / sizeof(WCHAR),
                         L"\\DosDevices\\EadCtl", suffix);
    RtlInitUnicodeString(&deviceName, deviceNameBuf);
    RtlInitUnicodeString(&linkName, linkNameBuf);
    RtlInitUnicodeString(&sddl, EAD_CONTROL_SDDL);

    status = IoCreateDeviceSecure(Fdo->DriverObject,
                                  sizeof(EAD_CONTROL_DEVICE_EXTENSION),
                                  &deviceName,
                                  FILE_DEVICE_UNKNOWN,
                                  FILE_DEVICE_SECURE_OPEN,
                                  FALSE,
                                  &sddl,
                                  &GUID_DEVCLASS_EAD_CONTROL,
                                  &device);
    if (!NT_SUCCESS(status))
    {
        if (useFixed)
        {
            InterlockedExchange(&g_EadControlFixedInUse, 0);
        }
        return status;
    }

    device->Flags &= ~DO_DEVICE_INITIALIZING;

    ext = (PEAD_CONTROL_DEVICE_EXTENSION)device->DeviceExtension;
    RtlZeroMemory(ext, sizeof(*ext));
    ext->Magic = EAD_CONTROL_MAGIC;
    KeInitializeSpinLock(&ext->Lock);
    ext->Adapter = Adapter;
    ext->Removed = FALSE;
    Adapter->AddRef();

    status = IoCreateSymbolicLink(&linkName, &deviceName);
    if (!NT_SUCCESS(status))
    {
        KIRQL oldIrql;

        KeAcquireSpinLock(&ext->Lock, &oldIrql);
        ext->Removed = TRUE;
        ext->Adapter = NULL;
        KeReleaseSpinLock(&ext->Lock, oldIrql);
        IoDeleteDevice(device);
        Adapter->Release();
        if (useFixed)
        {
            InterlockedExchange(&g_EadControlFixedInUse, 0);
        }
        return status;
    }

    /* Ownership of `device` transfers to Adapter (released by
     * EadDestroyControlDevice on PnP removal); the analyzer cannot see
     * through the setter. */
#pragma warning(suppress: 6014)
    Adapter->SetControlDevice(device, linkNameBuf, useFixed);
    return STATUS_SUCCESS;
}
#pragma warning(pop)

void EadDestroyControlDevice(_In_ CAdapterCommon *Adapter)
{
    PAGED_CODE();

    PDEVICE_OBJECT device;
    PEAD_CONTROL_DEVICE_EXTENSION ext;
    CAdapterCommon *adapterRef = NULL;
    KIRQL oldIrql;
    WCHAR linkBuf[64];
    UNICODE_STRING linkName;
    const UNICODE_STRING *link;

    if (Adapter == NULL)
    {
        return;
    }
    device = Adapter->GetControlDevice();
    if (device == NULL)
    {
        return;
    }

    ext = (PEAD_CONTROL_DEVICE_EXTENSION)device->DeviceExtension;
    KeAcquireSpinLock(&ext->Lock, &oldIrql);
    ext->Removed = TRUE;
    adapterRef = ext->Adapter;
    ext->Adapter = NULL;
    KeReleaseSpinLock(&ext->Lock, oldIrql);

    link = Adapter->GetControlLinkName();
    if (link != NULL && link->Length > 0 && link->Buffer != NULL)
    {
        USHORT len = link->Length;

        if (len >= sizeof(linkBuf))
        {
            len = sizeof(linkBuf) - sizeof(WCHAR);
        }
        RtlCopyMemory(linkBuf, link->Buffer, len);
        linkBuf[len / sizeof(WCHAR)] = L'\0';
        RtlInitUnicodeString(&linkName, linkBuf);
        IoDeleteSymbolicLink(&linkName);
    }

    IoDeleteDevice(device);
    if (Adapter->ControlIsFixed())
    {
        InterlockedExchange(&g_EadControlFixedInUse, 0);
    }
    Adapter->SetControlDevice(NULL, NULL, FALSE);
    if (adapterRef != NULL)
    {
        adapterRef->Release();
    }
}

/*=============================================================================
 * DriverEntry
 *===========================================================================*/
#pragma code_seg("INIT")

extern "C" NTSTATUS DriverEntry
(
    _In_ PDRIVER_OBJECT  DriverObject,
    _In_ PUNICODE_STRING RegistryPath
)
{
    PAGED_CODE();

    NTSTATUS ntStatus;

    EAD_DPF("DriverEntry\n");

    ntStatus = PcInitializeAdapterDriver(DriverObject,
                                         RegistryPath,
                                         PDRIVER_ADD_DEVICE(AddDevice));

    if (NT_SUCCESS(ntStatus))
    {
        /* Route PnP through our handler so removal can release the adapter
         * common; everything else is forwarded to PortCls. */
        DriverObject->MajorFunction[IRP_MJ_PNP] = PDRIVER_DISPATCH(PnpHandler);

        /* Wrap the file-object dispatch entries for the configuration control
         * device; every other device object (KS filters, PortCls internals)
         * is chained to the handlers PortCls installed. */
        g_EadOrigCreate = DriverObject->MajorFunction[IRP_MJ_CREATE];
        g_EadOrigCleanup = DriverObject->MajorFunction[IRP_MJ_CLEANUP];
        g_EadOrigClose = DriverObject->MajorFunction[IRP_MJ_CLOSE];
        g_EadOrigDeviceControl = DriverObject->MajorFunction[IRP_MJ_DEVICE_CONTROL];

        DriverObject->MajorFunction[IRP_MJ_CREATE] =
            PDRIVER_DISPATCH(EadCtlCreateDispatch);
        DriverObject->MajorFunction[IRP_MJ_CLEANUP] =
            PDRIVER_DISPATCH(EadCtlCleanupDispatch);
        DriverObject->MajorFunction[IRP_MJ_CLOSE] =
            PDRIVER_DISPATCH(EadCtlCloseDispatch);
        DriverObject->MajorFunction[IRP_MJ_DEVICE_CONTROL] =
            PDRIVER_DISPATCH(EadCtlDeviceControlDispatch);
    }

    return ntStatus;
}

#pragma code_seg()

/*=============================================================================
 * CAdapterCommon
 *
 * Kept in the default (non-paged) segment: PortCls can deliver power
 * transitions at raised IRQL, and there is nothing here worth paging out.
 *===========================================================================*/

CAdapterCommon::~CAdapterCommon()
{
    /* Remove path: PnpHandler releases the adapter common.  Stop before the
     * object goes away so the session thread cannot outlive its owner. */
    StopBluetooth();
}

/*-----------------------------------------------------------------------------
 * Device identity / dynamic friendly name
 *
 * The A2DP service node is named from the INF model description, which is
 * static ("Enhanced A2DP Driver Bluetooth Stereo Device").  For users with
 * several paired headsets it is much easier to see which endpoint belongs
 * to which device if the name is "EAD - <Bluetooth device name>".
 *
 * The peer's BD_ADDR is available on the FDO as DEVPKEY_Bluetooth_DeviceAddress;
 * the user-visible Bluetooth name lives in the Enum\BTHENUM\DEV_<ADDR> sibling
 * node's FriendlyName value.  Read it once at StartDevice, publish it through
 * IOCTL_EAD_GET_INFO, and set the FDO's FriendlyName/DeviceDesc properties.
 *---------------------------------------------------------------------------*/
static const DEVPROPKEY EadPkeyDeviceFriendlyName = {
    { 0xa45c254e, 0xdf1c, 0x4efd, { 0x80, 0x20, 0x67, 0xd1, 0x46, 0xa8, 0x50, 0xe0 } }, 14
};

static NTSTATUS EadReadBluetoothIdentity(_In_ PDEVICE_OBJECT Pdo,
                                            _Out_writes_(NameChars) PWSTR Name,
                                            _In_ ULONG NameChars,
                                            _Out_opt_ PULONGLONG AddressOut)
{
    NTSTATUS        status;
    WCHAR           text[64];
    ULONG           required = 0;
    DEVPROPTYPE     type = 0;
    PCWSTR          cursor;
    WCHAR           hex[13];
    ULONG           digits = 0;
    ULONGLONG       value = 0;
    WCHAR           path[160];
    ULONG           n = 0;
    UNICODE_STRING  keyName;
    OBJECT_ATTRIBUTES attr;
    HANDLE          key = NULL;
    ULONG           index;

    if (Pdo == NULL || Name == NULL || NameChars == 0) {
        return STATUS_INVALID_PARAMETER;
    }
    Name[0] = L'\0';
    if (AddressOut != NULL) {
        *AddressOut = 0;
    }
    RtlZeroMemory(text, sizeof(text));
    status = IoGetDevicePropertyData(Pdo, &DEVPKEY_Bluetooth_DeviceAddress,
                                     LOCALE_NEUTRAL, 0,
                                     sizeof(text) - sizeof(WCHAR), text,
                                     &required, &type);
    if (!NT_SUCCESS(status) || type != DEVPROP_TYPE_STRING) {
        return NT_SUCCESS(status) ? STATUS_INVALID_DEVICE_REQUEST : status;
    }
    text[(sizeof(text) / sizeof(WCHAR)) - 1] = L'\0';

    for (cursor = text; *cursor != L'\0' && digits < 12; cursor++) {
        WCHAR c = *cursor;
        int v;

        if (c >= L'0' && c <= L'9') {
            v = c - L'0';
        } else if (c >= L'a' && c <= L'f') {
            v = (c - L'a') + 10;
        } else if (c >= L'A' && c <= L'F') {
            v = (c - L'A') + 10;
        } else {
            continue;
        }
        hex[digits++] = (v < 10) ? (WCHAR)(L'0' + v)
                                 : (WCHAR)(L'A' + (v - 10));
        value = (value << 4) | (ULONGLONG)v;
    }
    if (digits != 12) {
        return STATUS_INVALID_PARAMETER;
    }
    hex[12] = L'\0';
    if (AddressOut != NULL) {
        *AddressOut = value;
    }

    {
        static const WCHAR prefix[] =
            L"\\Registry\\Machine\\System\\CurrentControlSet\\Enum\\BTHENUM\\DEV_";

        while (prefix[n] != L'\0' && n + 13 < sizeof(path) / sizeof(WCHAR)) {
            path[n] = prefix[n];
            n++;
        }
        for (index = 0; index < 12; index++) {
            path[n++] = hex[index];
        }
        path[n] = L'\0';
    }

    RtlInitUnicodeString(&keyName, path);
    InitializeObjectAttributes(&attr, &keyName,
                               OBJ_CASE_INSENSITIVE | OBJ_KERNEL_HANDLE,
                               NULL, NULL);
    status = ZwOpenKey(&key, KEY_READ, &attr);
    if (!NT_SUCCESS(status)) {
        return status;
    }

    for (index = 0; index < 16; index++) {
        UCHAR enumBuf[sizeof(KEY_BASIC_INFORMATION) + 256];
        ULONG enumLen = 0;
        PKEY_BASIC_INFORMATION basic;
        UNICODE_STRING subName;
        OBJECT_ATTRIBUTES subAttr;
        HANDLE subKey = NULL;

        status = ZwEnumerateKey(key, index, KeyBasicInformation,
                                enumBuf, sizeof(enumBuf), &enumLen);
        if (!NT_SUCCESS(status)) {
            break;
        }
        basic = (PKEY_BASIC_INFORMATION)enumBuf;
        if (basic->NameLength == 0 ||
            basic->NameLength > 128 * sizeof(WCHAR)) {
            continue;
        }
        subName.Buffer = basic->Name;
        subName.Length = (USHORT)basic->NameLength;
        subName.MaximumLength = subName.Length;
        InitializeObjectAttributes(&subAttr, &subName,
                                   OBJ_CASE_INSENSITIVE | OBJ_KERNEL_HANDLE,
                                   key, NULL);
        if (!NT_SUCCESS(ZwOpenKey(&subKey, KEY_READ, &subAttr))) {
            continue;
        }
        {
            UCHAR valBuf[sizeof(KEY_VALUE_PARTIAL_INFORMATION) + 512];
            ULONG valLen = 0;
            UNICODE_STRING valName;
            NTSTATUS vst;

            RtlInitUnicodeString(&valName, L"FriendlyName");
            vst = ZwQueryValueKey(subKey, &valName, KeyValuePartialInformation,
                                  valBuf, sizeof(valBuf), &valLen);
            if (NT_SUCCESS(vst)) {
                PKEY_VALUE_PARTIAL_INFORMATION vi =
                    (PKEY_VALUE_PARTIAL_INFORMATION)valBuf;

                if ((vi->Type == REG_SZ || vi->Type == REG_EXPAND_SZ) &&
                    vi->DataLength >= sizeof(WCHAR)) {
                    ULONG chars = vi->DataLength / sizeof(WCHAR);

                    if (chars > NameChars - 1) {
                        chars = NameChars - 1;
                    }
                    RtlCopyMemory(Name, vi->Data, chars * sizeof(WCHAR));
                    Name[chars] = L'\0';
                    while (chars > 0 && Name[chars - 1] == L'\0') {
                        Name[--chars] = L'\0';
                    }
                    if (Name[0] != L'\0') {
                        ZwClose(subKey);
                        ZwClose(key);
                        return STATUS_SUCCESS;
                    }
                }
            }
        }
        ZwClose(subKey);
    }
    ZwClose(key);
    return STATUS_NOT_FOUND;
}

/*-----------------------------------------------------------------------------
 * Per-device persisted configuration
 *
 * The configuration lives under the service key in a per-Bluetooth-address
 * subkey (Config_<12 hex digits>).  It is loaded in Init and saved whenever
 * the control device changes the configuration, so the chosen codec and
 * quality survive a reboot even if the configuration app is not running.
 *---------------------------------------------------------------------------*/
static void EadFormatConfigKeyPath(_Out_writes_(Cch) PWSTR Path,
                                   _In_ size_t Cch,
                                   _In_ ULONG AddressLow,
                                   _In_ ULONG AddressHigh)
{
    static const WCHAR prefix[] =
        L"\\Registry\\Machine\\System\\CurrentControlSet\\Services\\EadA2dp\\Config_";
    ULONGLONG address = ((ULONGLONG)AddressHigh << 32) | AddressLow;
    static const WCHAR hex[] = L"0123456789ABCDEF";
    size_t n = 0;
    int i;

    while (prefix[n] != L'\0' && n + 1 < Cch) {
        Path[n] = prefix[n];
        n++;
    }
    for (i = 11; i >= 0 && n + 1 < Cch; i--) {
        Path[n++] = hex[(address >> (i * 4)) & 0x0F];
    }
    Path[n] = L'\0';
}

static NTSTATUS EadOpenConfigKey(_In_ ULONG AddressLow, _In_ ULONG AddressHigh,
                                 _In_ BOOLEAN Create, _Out_ PHANDLE KeyOut)
{
    WCHAR path[160];
    UNICODE_STRING name;
    OBJECT_ATTRIBUTES attr;
    ULONG disposition = 0;
    NTSTATUS status;

    EadFormatConfigKeyPath(path, sizeof(path) / sizeof(WCHAR),
                           AddressLow, AddressHigh);
    RtlInitUnicodeString(&name, path);
    InitializeObjectAttributes(&attr, &name,
                               OBJ_CASE_INSENSITIVE | OBJ_KERNEL_HANDLE,
                               NULL, NULL);
    if (Create) {
        status = ZwCreateKey(KeyOut, KEY_READ | KEY_WRITE, &attr, 0, NULL,
                             REG_OPTION_NON_VOLATILE, &disposition);
    } else {
        status = ZwOpenKey(KeyOut, KEY_READ, &attr);
    }
    return status;
}

#pragma warning(push)
#pragma warning(disable: 28199) /* ZwQueryValueKey fills the buffer through a pointer */
static ULONG EadReadConfigDword(_In_ HANDLE Key, _In_ PCWSTR Name,
                                _In_ ULONG Default)
{
    UNICODE_STRING valueName;
    UCHAR buffer[sizeof(KEY_VALUE_PARTIAL_INFORMATION) + sizeof(ULONG)];
    ULONG length = 0;
    ULONG value = Default;

    RtlZeroMemory(buffer, sizeof(buffer));
    RtlInitUnicodeString(&valueName, Name);
    if (NT_SUCCESS(ZwQueryValueKey(Key, &valueName, KeyValuePartialInformation,
                                   buffer, sizeof(buffer), &length))) {
        PKEY_VALUE_PARTIAL_INFORMATION info =
            (PKEY_VALUE_PARTIAL_INFORMATION)buffer;

        if (info->Type == REG_DWORD && info->DataLength == sizeof(ULONG)) {
            value = *(ULONG *)info->Data;
        }
    }
    return value;
}
#pragma warning(pop)

static void EadWriteConfigDword(_In_ HANDLE Key, _In_ PCWSTR Name,
                                _In_ ULONG Value)
{
    UNICODE_STRING valueName;

    RtlInitUnicodeString(&valueName, Name);
    (void)ZwSetValueKey(Key, &valueName, 0, REG_DWORD, &Value, sizeof(Value));
}

static void EadLoadPersistedConfig(_In_ ULONG AddressLow, _In_ ULONG AddressHigh,
                                   _Inout_ PULONG PreferredCodec,
                                   _Inout_ PULONG LdacEqmid,
                                   _Inout_ PULONG LhdcQuality,
                                   _Inout_ PULONG TestTone)
{
    HANDLE key = NULL;
    ULONG v;

    if (!NT_SUCCESS(EadOpenConfigKey(AddressLow, AddressHigh, FALSE, &key))) {
        return;
    }
    v = EadReadConfigDword(key, L"PreferredCodec", *PreferredCodec);
    if (v <= EAD_CODEC_PREF_LHDC) {
        *PreferredCodec = v;
    }
    v = EadReadConfigDword(key, L"LdacEqmid", *LdacEqmid);
    if (v <= EAD_LDAC_EQ_ABR) {
        *LdacEqmid = v;
    }
    v = EadReadConfigDword(key, L"LhdcQuality", *LhdcQuality);
    if (v <= EAD_LHDC_QUALITY_1000) {
        *LhdcQuality = v;
    }
    v = EadReadConfigDword(key, L"TestTone", *TestTone);
    if (v <= 1u) {
        *TestTone = v;
    }
    ZwClose(key);
}

static void EadSavePersistedConfig(_In_ ULONG AddressLow, _In_ ULONG AddressHigh,
                                   _In_ ULONG PreferredCodec,
                                   _In_ ULONG LdacEqmid,
                                   _In_ ULONG LhdcQuality,
                                   _In_ ULONG TestTone)
{
    HANDLE key = NULL;

    if (!NT_SUCCESS(EadOpenConfigKey(AddressLow, AddressHigh, TRUE, &key))) {
        return;
    }
    EadWriteConfigDword(key, L"PreferredCodec", PreferredCodec);
    EadWriteConfigDword(key, L"LdacEqmid", LdacEqmid);
    EadWriteConfigDword(key, L"LhdcQuality", LhdcQuality);
    EadWriteConfigDword(key, L"TestTone", TestTone);
    ZwClose(key);
}

static void EadApplyDynamicFriendlyName(_In_ PDEVICE_OBJECT Pdo,
                                        _In_opt_ PCWSTR DeviceName)
{
    WCHAR full[EAD_DEVICE_NAME_CHARS + 16];
    ULONG n = 0;
    ULONG i;

    if (Pdo == NULL || DeviceName == NULL || DeviceName[0] == L'\0') {
        return;
    }
    {
        static const WCHAR prefix[] = L"EAD - ";

        while (prefix[n] != L'\0' && n + 1 < sizeof(full) / sizeof(WCHAR)) {
            full[n] = prefix[n];
            n++;
        }
    }
    for (i = 0; DeviceName[i] != L'\0' && n + 1 < sizeof(full) / sizeof(WCHAR); i++) {
        full[n++] = DeviceName[i];
    }
    full[n] = L'\0';

    (void)IoSetDevicePropertyData(Pdo, &EadPkeyDeviceFriendlyName,
                                  LOCALE_NEUTRAL, 0, DEVPROP_TYPE_STRING,
                                  (ULONG)((n + 1) * sizeof(WCHAR)), full);
}

NTSTATUS CAdapterCommon::Init(_In_ PDEVICE_OBJECT DeviceObject,
                                _In_ PDEVICE_OBJECT Pdo)
{
    ASSERT(DeviceObject != NULL);

    m_pDeviceObject = DeviceObject;
    m_PowerState.DeviceState = PowerDeviceD0;
    m_pTransport = NULL;
    m_pSession = NULL;
    m_ControlDevice = NULL;
    m_ControlLinkBuf[0] = L'\0';
    RtlInitUnicodeString(&m_ControlLinkName, NULL);
    m_ControlIsFixed = FALSE;
    m_DeviceAddressLow = 0;
    m_DeviceAddressHigh = 0;
    RtlZeroMemory(m_DeviceName, sizeof(m_DeviceName));

    /* Dynamic "EAD - <Bluetooth device name>" identity for Windows sound
     * settings; also published through IOCTL_EAD_GET_INFO. */
    {
        WCHAR btName[EAD_DEVICE_NAME_CHARS];
        ULONGLONG address = 0;

        RtlZeroMemory(btName, sizeof(btName));
        if (Pdo != NULL &&
            NT_SUCCESS(EadReadBluetoothIdentity(Pdo, btName,
                                                EAD_DEVICE_NAME_CHARS,
                                                &address))) {
            SetDeviceIdentity(btName, address);
            EadApplyDynamicFriendlyName(Pdo, btName);
        }
    }

    /* Defaults: automatic codec choice (LDAC/LHDC same level, SBC fallback),
     * LDAC HQ
     * (909 kbps), LHDC quality AUTO, test tone off.  The app persists and
     * pushes its config; the driver only holds it in memory per PnP start. */
    m_PreferredCodec = EAD_CODEC_PREF_AUTO;
    m_LdacEqmid = EAD_LDAC_EQ_HQ;
    m_LhdcQuality = EAD_LHDC_QUALITY_AUTO;
    m_TestTone = 0;
    {
        ULONG pref = (ULONG)m_PreferredCodec;
        ULONG eq = (ULONG)m_LdacEqmid;
        ULONG lhdc = (ULONG)m_LhdcQuality;
        ULONG tone = (ULONG)m_TestTone;

        EadLoadPersistedConfig(m_DeviceAddressLow, m_DeviceAddressHigh,
                               &pref, &eq, &lhdc, &tone);
        m_PreferredCodec = (LONG)pref;
        m_LdacEqmid = (LONG)eq;
        m_LhdcQuality = (LONG)lhdc;
        m_TestTone = (LONG)tone;
    }

    KeInitializeSpinLock(&m_PumpLock);
    RtlZeroMemory(&m_PumpSnapshot, sizeof(m_PumpSnapshot));
    m_PumpSnapshot.ConfigStatus = (ULONG)STATUS_DEVICE_NOT_READY;

    return STATUS_SUCCESS;
}

NTSTATUS CAdapterCommon::StartBluetooth(_In_ PDEVICE_OBJECT Pdo)
{
    PAGED_CODE();

    NTSTATUS status;

    if (m_pTransport != NULL)
    {
        return STATUS_SUCCESS;
    }
    if (Pdo == NULL)
    {
        return STATUS_INVALID_PARAMETER;
    }

    m_pTransport = new (POOL_FLAG_NON_PAGED, EAD_POOLTAG) CA2dpBthTransport();
    if (m_pTransport == NULL)
    {
        return STATUS_INSUFFICIENT_RESOURCES;
    }

    /* Try the BRB interface here at PASSIVE_LEVEL; if the radio is not ready
     * yet (boot/reconnect), keep the transport and let the session thread
     * retry Initialize() on each negotiation attempt (review 3.1). */
    status = m_pTransport->Initialize(m_pDeviceObject, Pdo);
    EadDiagRecord(EAD_DIAG_TRANSPORT_INIT, status, (ULONG)(ULONG_PTR)Pdo, 0);
    if (!NT_SUCCESS(status))
    {
        EAD_DPF("StartBluetooth: transport not ready 0x%08X; session will retry\n",
                   status);
    }

    m_pSession = new (POOL_FLAG_NON_PAGED, EAD_POOLTAG) CA2dpSession();
    if (m_pSession == NULL)
    {
        m_pTransport->Uninitialize();
        delete m_pTransport;
        m_pTransport = NULL;
        return STATUS_INSUFFICIENT_RESOURCES;
    }

    status = m_pSession->Initialize(m_pTransport, m_pDeviceObject, Pdo, this);
    if (!NT_SUCCESS(status))
    {
        delete m_pSession;
        m_pSession = NULL;
        m_pTransport->Uninitialize();
        delete m_pTransport;
        m_pTransport = NULL;
        return status;
    }

    status = m_pSession->Start();
    EadDiagRecord(EAD_DIAG_SESSION_START, status, 0, 0);
    if (!NT_SUCCESS(status))
    {
        delete m_pSession;
        m_pSession = NULL;
        m_pTransport->Uninitialize();
        delete m_pTransport;
        m_pTransport = NULL;
        return status;
    }

    /* The session thread is alive even if the initial transport QI failed; it
     * retries when the pump asks for a stream. */
    return STATUS_SUCCESS;
}

void CAdapterCommon::StopBluetooth()
{
    PAGED_CODE();

    if (m_pSession != NULL)
    {
        m_pSession->Stop();
        delete m_pSession;
        m_pSession = NULL;
    }

    if (m_pTransport != NULL)
    {
        m_pTransport->Uninitialize();
        delete m_pTransport;
        m_pTransport = NULL;
    }
}

/*=============================================================================
 * Control-interface configuration and pump snapshot
 *===========================================================================*/

void CAdapterCommon::SetControlDevice(_In_opt_ PDEVICE_OBJECT Device,
                                      _In_opt_ PCWSTR LinkName,
                                      _In_ BOOLEAN IsFixed)
{
    m_ControlDevice = Device;
    m_ControlIsFixed = IsFixed;
    if (LinkName != NULL)
    {
        size_t i = 0;
        const size_t cap = sizeof(m_ControlLinkBuf) / sizeof(m_ControlLinkBuf[0]);

        while (i + 1 < cap && LinkName[i] != L'\0')
        {
            m_ControlLinkBuf[i] = LinkName[i];
            i++;
        }
        m_ControlLinkBuf[i] = L'\0';
        RtlInitUnicodeString(&m_ControlLinkName, m_ControlLinkBuf);
    }
    else
    {
        m_ControlLinkBuf[0] = L'\0';
        RtlInitUnicodeString(&m_ControlLinkName, NULL);
    }
}

void CAdapterCommon::SetDeviceIdentity(_In_opt_ PCWSTR Name,
                                       _In_ ULONGLONG Address)
{
    ULONG i = 0;

    m_DeviceAddressLow = (ULONG)(Address & 0xFFFFFFFFull);
    m_DeviceAddressHigh = (ULONG)((Address >> 32) & 0xFFFFull);
    m_DeviceName[0] = L'\0';
    if (Name != NULL) {
        while (Name[i] != L'\0' && i + 1 < EAD_DEVICE_NAME_CHARS) {
            m_DeviceName[i] = Name[i];
            i++;
        }
        m_DeviceName[i] = L'\0';
    }
}

void CAdapterCommon::SetConfiguration(_In_ ULONG PreferredCodec,
                                      _In_ ULONG LdacEqmid,
                                      _In_ ULONG LhdcQuality,
                                      _In_ ULONG TestTone)
{
    InterlockedExchange(&m_PreferredCodec, (LONG)PreferredCodec);
    InterlockedExchange(&m_LdacEqmid, (LONG)LdacEqmid);
    InterlockedExchange(&m_LhdcQuality, (LONG)LhdcQuality);
    InterlockedExchange(&m_TestTone, (LONG)TestTone);
    EadSavePersistedConfig(m_DeviceAddressLow, m_DeviceAddressHigh,
                           PreferredCodec, LdacEqmid, LhdcQuality, TestTone);
}

void CAdapterCommon::GetConfiguration(_Out_ EAD_CONFIG *Config) const
{
    RtlZeroMemory(Config, sizeof(*Config));
    Config->Size = sizeof(*Config);
    Config->Version = EAD_IOCTL_VERSION;
    Config->PreferredCodec = (ULONG)m_PreferredCodec;
    Config->LdacEqmid = (ULONG)m_LdacEqmid;
    Config->LhdcQuality = (ULONG)m_LhdcQuality;
    Config->TestTone = (ULONG)m_TestTone;
}

void CAdapterCommon::PublishPumpSnapshot(_In_ const EAD_PUMP_SNAPSHOT *Snapshot)
{
    KIRQL oldIrql;

    KeAcquireSpinLock(&m_PumpLock, &oldIrql);
    RtlCopyMemory(&m_PumpSnapshot, Snapshot, sizeof(m_PumpSnapshot));
    KeReleaseSpinLock(&m_PumpLock, oldIrql);
}

void CAdapterCommon::GetPumpSnapshot(_Out_ EAD_PUMP_SNAPSHOT *Snapshot)
{
    KIRQL oldIrql;

    KeAcquireSpinLock(&m_PumpLock, &oldIrql);
    RtlCopyMemory(Snapshot, &m_PumpSnapshot, sizeof(*Snapshot));
    KeReleaseSpinLock(&m_PumpLock, oldIrql);
}

STDMETHODIMP_(NTSTATUS) CAdapterCommon::NonDelegatingQueryInterface
(
    _In_          REFIID  Interface,
    _COM_Outptr_  PVOID * Object
)
{
    ASSERT(Object);

    if (IsEqualGUIDAligned(Interface, IID_IUnknown) ||
        IsEqualGUIDAligned(Interface, EAD_IID_KernelIUnknown) ||
        IsEqualGUIDAligned(Interface, IID_IAdapterPowerManagement))
    {
        *Object = PVOID(PADAPTERPOWERMANAGEMENT(this));
    }
    else
    {
        *Object = NULL;
    }

    if (*Object != NULL)
    {
        ((PUNKNOWN)(*Object))->AddRef();
    }

    return (*Object != NULL) ? STATUS_SUCCESS : STATUS_INVALID_PARAMETER;
}

STDMETHODIMP_(void) CAdapterCommon::PowerChangeState(_In_ POWER_STATE NewState)
{
    /* There is no hardware to sequence.  Remember the state so the audio
     * pump can gate on it when it exists (next milestone). */
    m_PowerState = NewState;
}

STDMETHODIMP_(NTSTATUS) CAdapterCommon::QueryPowerChangeState(_In_ POWER_STATE NewStateQuery)
{
    UNREFERENCED_PARAMETER(NewStateQuery);

    return STATUS_SUCCESS;
}

STDMETHODIMP_(NTSTATUS) CAdapterCommon::QueryDeviceCapabilities
(
    _Inout_updates_bytes_(sizeof(DEVICE_CAPABILITIES)) PDEVICE_CAPABILITIES PowerDeviceCaps
)
{
    ASSERT(PowerDeviceCaps != NULL);

    /* Software endpoint: D0 while the system is working, D3 otherwise. */
    for (int i = PowerSystemWorking; i < PowerSystemMaximum; i++)
    {
        PowerDeviceCaps->DeviceState[i] =
            (i == PowerSystemWorking) ? PowerDeviceD0 : PowerDeviceD3;
    }

    return STATUS_SUCCESS;
}
