/*=============================================================================
 * BthTransport.cpp — BRB/L2CAP client.  See BthTransport.h for the contract
 * and the header citations behind every field.
 *===========================================================================*/

#include "BthTransport.h"

/*-----------------------------------------------------------------------------
 * BRB completion: signal the caller's event and keep the IRP ours so the
 * submitter can free it after the wait.
 *---------------------------------------------------------------------------*/
_Function_class_(IO_COMPLETION_ROUTINE)
static NTSTATUS BrbCompletion(_In_ PDEVICE_OBJECT DeviceObject,
                              _In_ PIRP Irp,
                              _In_ PVOID Context)
{
    UNREFERENCED_PARAMETER(DeviceObject);
    UNREFERENCED_PARAMETER(Irp);

    KeSetEvent((PKEVENT)Context, IO_NO_INCREMENT, FALSE);
    return STATUS_MORE_PROCESSING_REQUIRED;
}

CA2dpBthTransport::CA2dpBthTransport()
{
    RtlZeroMemory(&m_Interface, sizeof(m_Interface));
    m_InterfaceReady = FALSE;
    m_Fdo = NULL;
    m_Target = NULL;
    m_LocalAddress = 0;
    m_Peer = 0;
    KeInitializeSpinLock(&m_PendingLock);
    RtlZeroMemory(m_PendingIrps, sizeof(m_PendingIrps));
    RtlZeroMemory(m_PendingScope, sizeof(m_PendingScope));
    RtlZeroMemory(m_RegisteredPsms, sizeof(m_RegisteredPsms));
    m_CancelAll = FALSE;
    m_CancelMedia = FALSE;
}

CA2dpBthTransport::~CA2dpBthTransport()
{
    Uninitialize();
}

/*=============================================================================
 * Interface acquisition
 *===========================================================================*/

NTSTATUS CA2dpBthTransport::QueryProfileInterface()
{
    NTSTATUS            status;
    PIRP                irp;
    PIO_STACK_LOCATION  stack;
    KEVENT              event;

    /* The port fills the function pointers; we supply size, version and the
     * interface type.  Everything else must start zeroed. */
    RtlZeroMemory(&m_Interface, sizeof(m_Interface));
    m_Interface.Interface.Size = sizeof(m_Interface);
    m_Interface.Interface.Version = BTHDDI_PROFILE_DRIVER_INTERFACE_VERSION_FOR_QI;
    /* The interface *type* is not an INTERFACE member: it is supplied in the
     * QUERY_INTERFACE parameters below. */

    KeInitializeEvent(&event, NotificationEvent, FALSE);

    irp = IoAllocateIrp(m_Target->StackSize, FALSE);
    if (irp == NULL) {
        return STATUS_INSUFFICIENT_RESOURCES;
    }

    irp->IoStatus.Status = STATUS_NOT_SUPPORTED;
    IoSetCompletionRoutine(irp, BrbCompletion, &event, TRUE, TRUE, TRUE);

    stack = IoGetNextIrpStackLocation(irp);
    stack->MajorFunction = IRP_MJ_PNP;
    stack->MinorFunction = IRP_MN_QUERY_INTERFACE;
    stack->Parameters.QueryInterface.InterfaceType =
        &GUID_BTHDDI_PROFILE_DRIVER_INTERFACE;
    stack->Parameters.QueryInterface.Size = sizeof(m_Interface);
    stack->Parameters.QueryInterface.Version =
        BTHDDI_PROFILE_DRIVER_INTERFACE_VERSION_FOR_QI;
    stack->Parameters.QueryInterface.Interface = (PINTERFACE)&m_Interface;
    stack->Parameters.QueryInterface.InterfaceSpecificData = NULL;
    stack->DeviceObject = m_Target;
    stack->FileObject = NULL;

    status = IoCallDriver(m_Target, irp);
    if (status == STATUS_PENDING) {
        KeWaitForSingleObject(&event, Executive, KernelMode, FALSE, NULL);
        status = irp->IoStatus.Status;
    }
    IoFreeIrp(irp);

    if (!NT_SUCCESS(status)) {
        RtlZeroMemory(&m_Interface, sizeof(m_Interface));
        return status;
    }

    if (m_Interface.BthAllocateBrb == NULL || m_Interface.BthFreeBrb == NULL) {
        RtlZeroMemory(&m_Interface, sizeof(m_Interface));
        return STATUS_INVALID_DEVICE_STATE;
    }

    return STATUS_SUCCESS;
}

NTSTATUS CA2dpBthTransport::Initialize(_In_ PDEVICE_OBJECT Fdo, _In_ PDEVICE_OBJECT Target)
{
    PAGED_CODE();

    NTSTATUS status;

    ASSERT(KeGetCurrentIrql() == PASSIVE_LEVEL);

    if (Fdo == NULL || Target == NULL) {
        return STATUS_INVALID_PARAMETER;
    }

    if (m_InterfaceReady) {
        return STATUS_SUCCESS;
    }

    /* The BRB target must be a bus-enumerated device (the PDO PortCls was
     * given in PcAddAdapterDevice); reject anything else before we start
     * sending internal IOCTLs at it. */
    if ((Target->Flags & DO_BUS_ENUMERATED_DEVICE) == 0) {
        return STATUS_INVALID_PARAMETER;
    }

    m_Fdo = Fdo;
    m_Target = Target;
    ObReferenceObject(m_Target);
    m_CancelAll = FALSE;
    m_CancelMedia = FALSE;
    RtlZeroMemory(m_PendingIrps, sizeof(m_PendingIrps));
    RtlZeroMemory(m_PendingScope, sizeof(m_PendingScope));
    RtlZeroMemory(m_RegisteredPsms, sizeof(m_RegisteredPsms));
    m_Peer = 0;

    status = QueryProfileInterface();
    if (!NT_SUCCESS(status)) {
        EAD_DPF("BthTransport: profile interface QI failed 0x%08X\n", status);
        ObDereferenceObject(m_Target);
        m_Target = NULL;
        return status;
    }
    m_InterfaceReady = TRUE;

    status = QueryLocalAddress();
    if (!NT_SUCCESS(status)) {
        EAD_DPF("BthTransport: local BD_ADDR failed 0x%08X\n", status);
        /* Not fatal: the address is only used for logging. */
        status = STATUS_SUCCESS;
    }

    EAD_DPF("BthTransport: interface acquired, local %012I64X\n", m_LocalAddress);
    return STATUS_SUCCESS;
}

void CA2dpBthTransport::Uninitialize()
{
    if (m_InterfaceReady) {
        USHORT psm;

        while ((psm = m_RegisteredPsms[0]) != 0 ||
               (psm = m_RegisteredPsms[1]) != 0 ||
               (psm = m_RegisteredPsms[2]) != 0 ||
               (psm = m_RegisteredPsms[3]) != 0) {
            (void)UnregisterPsm(psm);
        }
        if (m_Interface.Interface.Context != NULL &&
            m_Interface.Interface.InterfaceDereference != NULL) {
            m_Interface.Interface.InterfaceDereference(m_Interface.Interface.Context);
        }
        RtlZeroMemory(&m_Interface, sizeof(m_Interface));
        m_InterfaceReady = FALSE;
    }
    if (m_Target != NULL) {
        ObDereferenceObject(m_Target);
        m_Target = NULL;
    }
    m_Fdo = NULL;
}

/*=============================================================================
 * BRB submission
 *===========================================================================*/

NTSTATUS CA2dpBthTransport::SubmitBrb(_In_ PBRB Brb, _In_ ULONG TimeoutMs,
                                       _In_ EAD_BRB_SCOPE Scope)
{
    NTSTATUS            status;
    PIRP                irp;
    PIO_STACK_LOCATION  stack;
    KEVENT              event;
    KIRQL               oldIrql;
    BOOLEAN             cancelNow;
    ULONG               slot;
    ULONG               i;

    ASSERT(KeGetCurrentIrql() == PASSIVE_LEVEL);

    if (!m_InterfaceReady || m_Target == NULL || Brb == NULL) {
        return STATUS_INVALID_DEVICE_STATE;
    }

    KeInitializeEvent(&event, NotificationEvent, FALSE);

    irp = IoAllocateIrp(m_Target->StackSize, FALSE);
    if (irp == NULL) {
        return STATUS_INSUFFICIENT_RESOURCES;
    }

    irp->IoStatus.Status = STATUS_UNSUCCESSFUL;
    IoSetCompletionRoutine(irp, BrbCompletion, &event, TRUE, TRUE, TRUE);

    stack = IoGetNextIrpStackLocation(irp);
    stack->MajorFunction = IRP_MJ_INTERNAL_DEVICE_CONTROL;
    stack->MinorFunction = 0;
    stack->Parameters.DeviceIoControl.IoControlCode = IOCTL_INTERNAL_BTH_SUBMIT_BRB;
    stack->Parameters.DeviceIoControl.InputBufferLength = 0;
    stack->Parameters.DeviceIoControl.OutputBufferLength = 0;
    stack->Parameters.DeviceIoControl.Type3InputBuffer = NULL;
    /* bthddi.h: "the client driver needs to pass a BRB pointer in Argument1
     * of IRP stack location". */
    stack->Parameters.Others.Argument1 = Brb;
    stack->DeviceObject = m_Target;
    stack->FileObject = NULL;

    /* Publish the IRP before submitting so a concurrent CancelPending (the
     * teardown path) cannot miss it, and note whether cancellation was
     * already requested while we were building it.  The session thread and
     * the pump thread can both be here at once, so the slot is an entry in
     * the small table rather than a single pointer. */
    KeAcquireSpinLock(&m_PendingLock, &oldIrql);
    slot = EAD_MAX_PENDING_BRBS;
    for (i = 0; i < EAD_MAX_PENDING_BRBS; i++) {
        if (m_PendingIrps[i] == NULL) {
            m_PendingIrps[i] = irp;
            m_PendingScope[i] = Scope;
            slot = i;
            break;
        }
    }
    cancelNow = m_CancelAll ||
                (Scope == EAD_BRB_SCOPE_MEDIA && m_CancelMedia);
    KeReleaseSpinLock(&m_PendingLock, oldIrql);

    if (slot == EAD_MAX_PENDING_BRBS) {
        /* More BRBs in flight than the table holds (cannot happen with the
         * two threads this driver has).  Nothing was submitted yet. */
        IoFreeIrp(irp);
        return STATUS_INSUFFICIENT_RESOURCES;
    }

    status = IoCallDriver(m_Target, irp);

    if (cancelNow) {
        (void)IoCancelIrp(irp);
    }

    if (status == STATUS_PENDING) {
        if (TimeoutMs != 0) {
            LARGE_INTEGER timeout;

            timeout.QuadPart = -(LONGLONG)TimeoutMs * 10000LL;
            status = KeWaitForSingleObject(&event, Executive, KernelMode,
                                           FALSE, &timeout);
            if (status == STATUS_TIMEOUT) {
                /* Cancel just this BRB and wait for the port to complete it
                 * (STATUS_CANCELLED).  Never free while the port may still own
                 * the IRP: if the port ignores the cancel we still wait, but
                 * the cancel is the regular way to unblock the caller
                 * (review 3.5). */
                EAD_DPF("BthTransport: BRB type 0x%04X still pending after %u ms; cancelling\n",
                           Brb->BrbHeader.Type, TimeoutMs);
                KeAcquireSpinLock(&m_PendingLock, &oldIrql);
                if (m_PendingIrps[slot] == irp) {
                    (void)IoCancelIrp(irp);
                }
                KeReleaseSpinLock(&m_PendingLock, oldIrql);
                KeWaitForSingleObject(&event, Executive, KernelMode, FALSE, NULL);
            }
        } else {
            KeWaitForSingleObject(&event, Executive, KernelMode, FALSE, NULL);
        }
        status = irp->IoStatus.Status;
    }

    if (NT_SUCCESS(status)) {
        /* Both levels matter: NT success with a Bluetooth-level failure is
         * how "remote rejected the L2CAP open" arrives. */
        if (!NT_SUCCESS(Brb->BrbHeader.Status)) {
            status = Brb->BrbHeader.Status;
        } else if (Brb->BrbHeader.BtStatus != BTH_ERROR_SUCCESS) {
            status = STATUS_UNSUCCESSFUL;
        }
    }

    /* Withdraw the IRP from CancelPending's view *before* freeing it: a
     * cancel against a freed IRP is a use-after-free. */
    KeAcquireSpinLock(&m_PendingLock, &oldIrql);
    m_PendingIrps[slot] = NULL;
    m_PendingScope[slot] = EAD_BRB_SCOPE_CONTROL;
    KeReleaseSpinLock(&m_PendingLock, oldIrql);

    IoFreeIrp(irp);
    return status;
}

void CA2dpBthTransport::CancelPendingOnce()
{
    KIRQL oldIrql;
    ULONG i;

    KeAcquireSpinLock(&m_PendingLock, &oldIrql);
    for (i = 0; i < EAD_MAX_PENDING_BRBS; i++) {
        if (m_PendingIrps[i] != NULL) {
            (void)IoCancelIrp(m_PendingIrps[i]);
        }
    }
    KeReleaseSpinLock(&m_PendingLock, oldIrql);
}

void CA2dpBthTransport::CancelPending()
{
    KIRQL oldIrql;
    ULONG i;

    /* One-way on purpose: callers only invoke this on the teardown path, and
     * the transport is destroyed with the session.  If a session is ever
     * restarted on the same transport object, this flag must be cleared (under
     * the lock) first, or every subsequent BRB is cancelled the moment it is
     * submitted. */
    KeAcquireSpinLock(&m_PendingLock, &oldIrql);
    m_CancelAll = TRUE;
    for (i = 0; i < EAD_MAX_PENDING_BRBS; i++) {
        if (m_PendingIrps[i] != NULL) {
            /* Cancelling under the lock serializes with the pointer withdrawal
             * in SubmitBrb, so the IRP cannot be freed mid-cancel.  The port's
             * cancel routine completes the BRB with STATUS_CANCELLED, which
             * releases the waiting submitter. */
            (void)IoCancelIrp(m_PendingIrps[i]);
        }
    }
    KeReleaseSpinLock(&m_PendingLock, oldIrql);
}

void CA2dpBthTransport::CancelPendingMedia()
{
    KIRQL oldIrql;
    ULONG i;

    KeAcquireSpinLock(&m_PendingLock, &oldIrql);
    m_CancelMedia = TRUE;
    for (i = 0; i < EAD_MAX_PENDING_BRBS; i++) {
        if (m_PendingIrps[i] != NULL &&
            m_PendingScope[i] == EAD_BRB_SCOPE_MEDIA) {
            (void)IoCancelIrp(m_PendingIrps[i]);
        }
    }
    KeReleaseSpinLock(&m_PendingLock, oldIrql);
}

void CA2dpBthTransport::ClearCancelPendingMedia()
{
    KIRQL   oldIrql;
    BOOLEAN anyMedia = FALSE;
    ULONG   i;

    KeAcquireSpinLock(&m_PendingLock, &oldIrql);
    for (i = 0; i < EAD_MAX_PENDING_BRBS; i++) {
        if (m_PendingIrps[i] != NULL &&
            m_PendingScope[i] == EAD_BRB_SCOPE_MEDIA) {
            anyMedia = TRUE;
        }
    }
    if (!anyMedia) {
        m_CancelMedia = FALSE;
    }
    KeReleaseSpinLock(&m_PendingLock, oldIrql);
}

/*=============================================================================
 * Addresses
 *===========================================================================*/

NTSTATUS CA2dpBthTransport::GetLocalAddress(_Out_ BTH_ADDR *Address)
{
    NTSTATUS status;

    if (Address == NULL) {
        return STATUS_INVALID_PARAMETER;
    }

    status = QueryLocalAddress();
    if (NT_SUCCESS(status)) {
        *Address = m_LocalAddress;
    }
    return status;
}

NTSTATUS CA2dpBthTransport::QueryLocalAddress()
{
    PBRB    brb;
    NTSTATUS status;

    if (!m_InterfaceReady) {
        return STATUS_INVALID_DEVICE_STATE;
    }

    brb = m_Interface.BthAllocateBrb(BRB_HCI_GET_LOCAL_BD_ADDR, EAD_POOLTAG);
    if (brb == NULL) {
        return STATUS_INSUFFICIENT_RESOURCES;
    }

    status = SubmitBrb(brb, EAD_BRB_CONTROL_TIMEOUT_MS);
    if (NT_SUCCESS(status)) {
        m_LocalAddress = brb->BrbGetLocalBdAddress.BtAddress;
    }

    m_Interface.BthFreeBrb(brb);
    return status;
}

NTSTATUS CA2dpBthTransport::GetPeerAddress(_Out_ BTH_ADDR *Address)
{
    PAGED_CODE();

    NTSTATUS        status;
    WCHAR           text[64];
    ULONG           required = 0;
    DEVPROPTYPE     type = 0;
    ULONGLONG       value = 0;
    ULONG           digits = 0;
    PCWSTR          cursor;

    if (Address == NULL) {
        return STATUS_INVALID_PARAMETER;
    }
    if (m_Target == NULL) {
        return STATUS_INVALID_DEVICE_STATE;
    }

    RtlZeroMemory(text, sizeof(text));
    status = IoGetDevicePropertyData(m_Target,
                                     &DEVPKEY_Bluetooth_DeviceAddress,
                                     LOCALE_NEUTRAL,
                                     0,
                                     sizeof(text) - sizeof(WCHAR),
                                     text,
                                     &required,
                                     &type);
    if (!NT_SUCCESS(status)) {
        return status;
    }
    if (type != DEVPROP_TYPE_STRING) {
        return STATUS_INVALID_DEVICE_REQUEST;
    }
    text[(sizeof(text) / sizeof(WCHAR)) - 1] = L'\0';

    /* The property is a 12-hex-digit address; tolerate separators so a future
     * format change (colons, dashes) does not break the parse. */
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

        value = (value << 4) | (ULONGLONG)v;
        digits++;
    }

    if (digits != 12) {
        return STATUS_INVALID_PARAMETER;
    }

    *Address = (BTH_ADDR)value;
    return STATUS_SUCCESS;
}

NTSTATUS CA2dpBthTransport::EnterActiveMode(_In_ BTH_ADDR Peer)
{
    PBRB        brb;
    NTSTATUS    status;

    if (!m_InterfaceReady) {
        return STATUS_INVALID_DEVICE_STATE;
    }

    brb = m_Interface.BthAllocateBrb(BRB_ACL_ENTER_ACTIVE_MODE, EAD_POOLTAG);
    if (brb == NULL) {
        return STATUS_INSUFFICIENT_RESOURCES;
    }

    brb->BrbAclEnterActiveMode.BtAddress = Peer;
    status = SubmitBrb(brb, EAD_BRB_OPEN_TIMEOUT_MS);

    m_Interface.BthFreeBrb(brb);
    return status;
}

NTSTATUS CA2dpBthTransport::GetAclMode(_In_ BTH_ADDR Peer,
                                       _Out_ ACL_MODE *Mode,
                                       _In_ ULONG TimeoutMs)
{
    PBRB        brb;
    NTSTATUS    status;

    if (Mode != NULL) {
        *Mode = ACL_DISCONNECTED;
    }
    if (!m_InterfaceReady || Mode == NULL) {
        return STATUS_INVALID_DEVICE_STATE;
    }

    brb = m_Interface.BthAllocateBrb(BRB_ACL_GET_MODE, EAD_POOLTAG);
    if (brb == NULL) {
        return STATUS_INSUFFICIENT_RESOURCES;
    }

    brb->BrbAclGetMode.BtAddress = Peer;
    brb->BrbAclGetMode.AclMode = ACL_DISCONNECTED;
    status = SubmitBrb(brb, TimeoutMs);
    if (NT_SUCCESS(status)) {
        *Mode = brb->BrbAclGetMode.AclMode;
    }

    m_Interface.BthFreeBrb(brb);
    return status;
}

/*=============================================================================
 * L2CAP channels
 *===========================================================================*/

NTSTATUS CA2dpBthTransport::OpenChannel(_In_ USHORT Psm,
                                        _In_ BTH_ADDR Peer,
                                        _In_ USHORT MtuMin,
                                        _In_ USHORT MtuMax,
                                        _In_ BOOLEAN WithIndications,
                                        _In_opt_ PFNBTHPORT_INDICATION_CALLBACK Callback,
                                        _In_opt_ PVOID CallbackContext,
                                        _In_opt_ PVOID ReferenceObject,
                                        _Out_ L2CAP_CHANNEL_HANDLE *Handle,
                                        _In_ ULONG TimeoutMs)
{
    PAGED_CODE();

    PBRB                        brb;
    NTSTATUS                    status;
    struct _BRB_L2CA_OPEN_CHANNEL *open;

    if (!m_InterfaceReady || Handle == NULL) {
        return STATUS_INVALID_DEVICE_STATE;
    }
    if (Psm == 0 || MtuMax < MtuMin) {
        return STATUS_INVALID_PARAMETER;
    }
    if (WithIndications && (Callback == NULL || ReferenceObject == NULL)) {
        return STATUS_INVALID_PARAMETER;
    }

    *Handle = NULL;
    m_Peer = Peer;      /* all channels in this driver belong to one peer */

    brb = m_Interface.BthAllocateBrb(BRB_L2CA_OPEN_CHANNEL, EAD_POOLTAG);
    if (brb == NULL) {
        return STATUS_INSUFFICIENT_RESOURCES;
    }

    open = &brb->BrbL2caOpenChannel;
    open->BtAddress = Peer;
    open->Psm = Psm;

    /* No forced link-security flags: the profile does not require them and
     * the ACL for a paired, connected device is already the one the user set
     * up.  (Forcing CF_LINK_ENCRYPTED here fails the open on links that have
     * not been re-authenticated yet.) */
    open->ChannelFlags = CF_LINK_NOTHING;

    /* Request the MTU/QoS configuration regardless of callback mode: A2DP
     * needs the larger MTU for LDAC/LHDC, and the session polls with timeouts
     * instead of relying on receive indications. */
    open->ConfigOut.Flags = CFG_MTU;
    open->ConfigOut.Mtu.Min = MtuMin;
    open->ConfigOut.Mtu.Preferred = MtuMax;
    open->ConfigOut.Mtu.Max = MtuMax;
    open->ConfigOut.FlushTO.Min = 0;
    open->ConfigOut.FlushTO.Preferred = 0;
    open->ConfigOut.FlushTO.Max = 0;
    RtlZeroMemory(&open->ConfigOut.Flow, sizeof(open->ConfigOut.Flow));
    open->ConfigOut.LinkTO = 0;
    open->ConfigOut.NumExtraOptions = 0;
    open->ConfigOut.ExtraOptions = NULL;
    /* The header documents this field as "Must be
     * L2CAP_FLOW_SERVICE_TYPE_GUARANTEED". */
    open->ConfigOut.LocalQos.ServiceType = L2CAP_FLOW_SERVICE_TYPE_GUARANTEED;
    open->ConfigOut.LocalQos.Latency = 0;

    /* ConfigIn.Mtu is a L2CAP_CONFIG_VALUE_RANGE (Min/Preferred/Max), not
     * a Min/Max pair: leaving Preferred at zero with Min=48 makes the
     * range inconsistent and the port rejects the BRB with
     * STATUS_INVALID_PARAMETER (measured on hardware: M2Stage 5,
     * 0xC000000D). */
    open->ConfigIn.Flags = CFG_MTU;
    open->ConfigIn.Mtu.Min = MtuMin;
    open->ConfigIn.Mtu.Preferred = MtuMax;
    open->ConfigIn.Mtu.Max = MtuMax;

    if (WithIndications) {
        open->CallbackFlags = CALLBACK_DISCONNECT | CALLBACK_RECV_PACKET;
        open->Callback = Callback;
        open->CallbackContext = CallbackContext;
        open->ReferenceObject = ReferenceObject;
        open->IncomingQueueDepth = 1;
    }

    status = SubmitBrb(brb, TimeoutMs);
    if (NT_SUCCESS(status)) {
        *Handle = brb->BrbL2caOpenChannel.ChannelHandle;
        if (*Handle == NULL) {
            status = STATUS_INVALID_HANDLE;
        }
    }

    m_Interface.BthFreeBrb(brb);
    return status;
}

NTSTATUS CA2dpBthTransport::RegisterServer(
    _In_ USHORT Psm, _In_ BTH_ADDR Peer,
    _In_ PFNBTHPORT_INDICATION_CALLBACK Callback,
    _In_opt_ PVOID CallbackContext, _In_opt_ PVOID ReferenceObject,
    _Out_ PVOID *ServerHandle)
{
    PBRB brb;
    NTSTATUS status;
    NTSTATUS psmStatus = STATUS_UNSUCCESSFUL;
    struct _BRB_PSM *psm;
    BOOLEAN psmRegistered = FALSE;
    KIRQL oldIrql;
    ULONG i;

    if (!m_InterfaceReady || ServerHandle == NULL || Callback == NULL ||
        ReferenceObject == NULL) {
        return STATUS_INVALID_PARAMETER;
    }
    *ServerHandle = NULL;
    m_Peer = Peer;      /* Send/Receive/Close below need the peer address */

    /* Fixed profile PSMs are usually already registered by the stack; a
     * failure here is harmless because the address-filtered server below is
     * what routes incoming AVCTP/A2DP connections to this device.  A
     * successful registration must be paired with BRB_UNREGISTER_PSM during
     * teardown or the driver cannot unload on radio off/on. */
    brb = m_Interface.BthAllocateBrb(BRB_REGISTER_PSM, EAD_POOLTAG);
    if (brb != NULL) {
        psm = &brb->BrbPsm;
        psm->Psm = Psm;
        psmStatus = SubmitBrb(brb, EAD_BRB_CONTROL_TIMEOUT_MS);
        m_Interface.BthFreeBrb(brb);
    }
    if (NT_SUCCESS(psmStatus)) {
        KeAcquireSpinLock(&m_PendingLock, &oldIrql);
        for (i = 0; i < EAD_MAX_REGISTERED_PSMS; i++) {
            if (m_RegisteredPsms[i] == Psm) {
                psmRegistered = TRUE;
                break;
            }
            if (m_RegisteredPsms[i] == 0) {
                m_RegisteredPsms[i] = Psm;
                psmRegistered = TRUE;
                break;
            }
        }
        KeReleaseSpinLock(&m_PendingLock, oldIrql);
        if (!psmRegistered) {
            /* Table full (more servers than this driver ever opens): release
             * the registration immediately rather than leaking it. */
            PBRB unreg = m_Interface.BthAllocateBrb(BRB_UNREGISTER_PSM,
                                                    EAD_POOLTAG);
            if (unreg != NULL) {
                unreg->BrbPsm.Psm = Psm;
                (void)SubmitBrb(unreg, EAD_BRB_CONTROL_TIMEOUT_MS);
                m_Interface.BthFreeBrb(unreg);
            }
        }
    }

    brb = m_Interface.BthAllocateBrb(BRB_L2CA_REGISTER_SERVER, EAD_POOLTAG);
    if (brb == NULL) {
        if (psmRegistered) {
            (void)UnregisterPsm(Psm);
        }
        return STATUS_INSUFFICIENT_RESOURCES;
    }
    brb->BrbL2caRegisterServer.BtAddress = Peer;
    brb->BrbL2caRegisterServer.PSM = Psm;
    brb->BrbL2caRegisterServer.IndicationFlags = 0;
    brb->BrbL2caRegisterServer.IndicationCallback = Callback;
    brb->BrbL2caRegisterServer.IndicationCallbackContext = CallbackContext;
    brb->BrbL2caRegisterServer.ReferenceObject = ReferenceObject;
    status = SubmitBrb(brb, EAD_BRB_CONTROL_TIMEOUT_MS);
    if (NT_SUCCESS(status)) {
        *ServerHandle = brb->BrbL2caRegisterServer.ServerHandle;
    } else if (psmRegistered) {
        (void)UnregisterPsm(Psm);
    }
    m_Interface.BthFreeBrb(brb);
    return status;
}

NTSTATUS CA2dpBthTransport::UnregisterPsm(_In_ USHORT Psm)
{
    PBRB brb;
    NTSTATUS status;
    KIRQL oldIrql;
    BOOLEAN found = FALSE;
    ULONG i;

    if (!m_InterfaceReady || Psm == 0) {
        return STATUS_INVALID_DEVICE_STATE;
    }
    KeAcquireSpinLock(&m_PendingLock, &oldIrql);
    for (i = 0; i < EAD_MAX_REGISTERED_PSMS; i++) {
        if (m_RegisteredPsms[i] == Psm) {
            m_RegisteredPsms[i] = 0;
            found = TRUE;
            break;
        }
    }
    KeReleaseSpinLock(&m_PendingLock, oldIrql);
    if (!found) {
        return STATUS_NOT_FOUND;
    }

    brb = m_Interface.BthAllocateBrb(BRB_UNREGISTER_PSM, EAD_POOLTAG);
    if (brb == NULL) {
        return STATUS_INSUFFICIENT_RESOURCES;
    }
    brb->BrbPsm.Psm = Psm;
    status = SubmitBrb(brb, EAD_BRB_CONTROL_TIMEOUT_MS);
    m_Interface.BthFreeBrb(brb);
    return status;
}

NTSTATUS CA2dpBthTransport::UnregisterServer(_In_ USHORT Psm,
                                             _In_ BTH_ADDR Peer,
                                             _In_opt_ PVOID ServerHandle)
{
    PBRB brb;
    NTSTATUS status;

    if (!m_InterfaceReady || ServerHandle == NULL) {
        return STATUS_INVALID_PARAMETER;
    }
    brb = m_Interface.BthAllocateBrb(BRB_L2CA_UNREGISTER_SERVER, EAD_POOLTAG);
    if (brb == NULL) {
        status = STATUS_INSUFFICIENT_RESOURCES;
    } else {
        brb->BrbL2caUnregisterServer.BtAddress = Peer;
        brb->BrbL2caUnregisterServer.Psm = Psm;
        brb->BrbL2caUnregisterServer.ServerHandle = ServerHandle;
        status = SubmitBrb(brb, EAD_BRB_CONTROL_TIMEOUT_MS);
        m_Interface.BthFreeBrb(brb);
    }
    /* Release the PSM registration even when the address server unregister
     * failed: this is the reference that otherwise blocks driver unload. */
    (void)UnregisterPsm(Psm);
    return status;
}

NTSTATUS CA2dpBthTransport::AcceptChannel(
    _In_ BTH_ADDR Peer, _In_ L2CAP_CHANNEL_HANDLE ConnectionHandle,
    _In_ USHORT MtuMin, _In_ USHORT MtuMax, _In_ BOOLEAN WithIndications,
    _In_opt_ PFNBTHPORT_INDICATION_CALLBACK Callback,
    _In_opt_ PVOID CallbackContext, _In_opt_ PVOID ReferenceObject,
    _Out_ L2CAP_CHANNEL_HANDLE *Handle)
{
    PBRB brb;
    NTSTATUS status;
    struct _BRB_L2CA_OPEN_CHANNEL *open;

    if (!m_InterfaceReady || Handle == NULL || ConnectionHandle == NULL) {
        return STATUS_INVALID_PARAMETER;
    }
    *Handle = NULL;
    m_Peer = Peer;      /* all channels in this driver belong to one peer */
    brb = m_Interface.BthAllocateBrb(BRB_L2CA_OPEN_CHANNEL_RESPONSE,
                                     EAD_POOLTAG);
    if (brb == NULL) {
        return STATUS_INSUFFICIENT_RESOURCES;
    }
    open = &brb->BrbL2caOpenChannel;
    open->ChannelHandle = ConnectionHandle;
    open->BtAddress = Peer;
    open->Response = CONNECT_RSP_RESULT_SUCCESS;
    open->ChannelFlags = CF_ROLE_EITHER;
    open->ConfigOut.Flags = CFG_MTU;
    open->ConfigOut.Mtu.Min = MtuMin;
    open->ConfigOut.Mtu.Preferred = MtuMax;
    open->ConfigOut.Mtu.Max = MtuMax;
    open->ConfigIn.Flags = CFG_MTU;
    open->ConfigIn.Mtu.Min = MtuMin;
    open->ConfigIn.Mtu.Preferred = MtuMax;
    open->ConfigIn.Mtu.Max = MtuMax;
    if (WithIndications) {
        open->CallbackFlags = CALLBACK_DISCONNECT | CALLBACK_RECV_PACKET;
        open->Callback = Callback;
        open->CallbackContext = CallbackContext;
        open->ReferenceObject = ReferenceObject;
        open->IncomingQueueDepth = 1;
    }
    status = SubmitBrb(brb, EAD_BRB_OPEN_TIMEOUT_MS);
    if (NT_SUCCESS(status)) {
        *Handle = ConnectionHandle;
    }
    m_Interface.BthFreeBrb(brb);
    return status;
}

NTSTATUS CA2dpBthTransport::RejectChannel(
    _In_ BTH_ADDR Peer, _In_ L2CAP_CHANNEL_HANDLE ConnectionHandle)
{
    PBRB brb;
    NTSTATUS status;

    if (!m_InterfaceReady || ConnectionHandle == NULL) {
        return STATUS_INVALID_PARAMETER;
    }
    m_Peer = Peer;
    brb = m_Interface.BthAllocateBrb(BRB_L2CA_OPEN_CHANNEL_RESPONSE,
                                     EAD_POOLTAG);
    if (brb == NULL) {
        return STATUS_INSUFFICIENT_RESOURCES;
    }
    brb->BrbL2caOpenChannel.ChannelHandle = ConnectionHandle;
    brb->BrbL2caOpenChannel.BtAddress = Peer;
    brb->BrbL2caOpenChannel.Response = CONNECT_RSP_RESULT_NO_RESOURCES;
    status = SubmitBrb(brb, EAD_BRB_CONTROL_TIMEOUT_MS);
    m_Interface.BthFreeBrb(brb);
    return status;
}

NTSTATUS CA2dpBthTransport::CloseChannel(_In_ L2CAP_CHANNEL_HANDLE Handle)
{
    PBRB        brb;
    NTSTATUS    status;

    if (!m_InterfaceReady || Handle == NULL) {
        return STATUS_INVALID_PARAMETER;
    }

    brb = m_Interface.BthAllocateBrb(BRB_L2CA_CLOSE_CHANNEL, EAD_POOLTAG);
    if (brb == NULL) {
        return STATUS_INSUFFICIENT_RESOURCES;
    }

    brb->BrbL2caCloseChannel.ChannelHandle = Handle;
    brb->BrbL2caCloseChannel.BtAddress = m_Peer;

    status = SubmitBrb(brb, EAD_BRB_CONTROL_TIMEOUT_MS);

    m_Interface.BthFreeBrb(brb);
    return status;
}

NTSTATUS CA2dpBthTransport::Send(_In_ L2CAP_CHANNEL_HANDLE Handle,
                                 _In_reads_bytes_(Length) const void *Data,
                                 _In_ ULONG Length,
                                 _In_ ULONG TimeoutMs,
                                 _In_ EAD_BRB_SCOPE Scope)
{
    PBRB        brb;
    NTSTATUS    status;

    if (!m_InterfaceReady || Handle == NULL || Data == NULL || Length == 0) {
        return STATUS_INVALID_PARAMETER;
    }

    brb = m_Interface.BthAllocateBrb(BRB_L2CA_ACL_TRANSFER, EAD_POOLTAG);
    if (brb == NULL) {
        return STATUS_INSUFFICIENT_RESOURCES;
    }

    brb->BrbL2caAclTransfer.ChannelHandle = Handle;
    brb->BrbL2caAclTransfer.BtAddress = m_Peer;
    brb->BrbL2caAclTransfer.TransferFlags = ACL_TRANSFER_DIRECTION_OUT;
    brb->BrbL2caAclTransfer.BufferSize = Length;
    brb->BrbL2caAclTransfer.Buffer = const_cast<void *>(Data);
    brb->BrbL2caAclTransfer.BufferMDL = NULL;
    brb->BrbL2caAclTransfer.Timeout = 0;
    brb->BrbL2caAclTransfer.RemainingBufferSize = 0;

    status = SubmitBrb(brb, TimeoutMs, Scope);

    /* A write completes only after the port took the whole buffer; a shorter
     * count would mean the frame was truncated, which must not be silent. */
    if (NT_SUCCESS(status) && brb->BrbL2caAclTransfer.BufferSize != Length) {
        status = STATUS_BUFFER_TOO_SMALL;
    }

    m_Interface.BthFreeBrb(brb);
    return status;
}

NTSTATUS CA2dpBthTransport::Receive(_In_ L2CAP_CHANNEL_HANDLE Handle,
                                    _Out_writes_bytes_(Capacity) void *Buffer,
                                    _In_ ULONG Capacity,
                                    _In_ ULONG TimeoutMs,
                                    _Out_ ULONG *BytesReceived)
{
    PBRB        brb;
    NTSTATUS    status;

    if (!m_InterfaceReady || Handle == NULL || Buffer == NULL ||
        Capacity == 0 || BytesReceived == NULL) {
        return STATUS_INVALID_PARAMETER;
    }

    *BytesReceived = 0;

    brb = m_Interface.BthAllocateBrb(BRB_L2CA_ACL_TRANSFER, EAD_POOLTAG);
    if (brb == NULL) {
        return STATUS_INSUFFICIENT_RESOURCES;
    }

    brb->BrbL2caAclTransfer.ChannelHandle = Handle;
    brb->BrbL2caAclTransfer.BtAddress = m_Peer;
    brb->BrbL2caAclTransfer.TransferFlags = ACL_TRANSFER_DIRECTION_IN |
                                            ACL_TRANSFER_TIMEOUT |
                                            ACL_SHORT_TRANSFER_OK;
    brb->BrbL2caAclTransfer.BufferSize = Capacity;
    brb->BrbL2caAclTransfer.Buffer = Buffer;
    brb->BrbL2caAclTransfer.BufferMDL = NULL;
    brb->BrbL2caAclTransfer.Timeout = (LONGLONG)TimeoutMs;
    brb->BrbL2caAclTransfer.RemainingBufferSize = 0;

    status = SubmitBrb(brb, TimeoutMs + EAD_BRB_CONTROL_TIMEOUT_MS);

    if (NT_SUCCESS(status)) {
        *BytesReceived = brb->BrbL2caAclTransfer.BufferSize;
    }

    m_Interface.BthFreeBrb(brb);
    return status;
}
