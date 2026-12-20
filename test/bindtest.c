/*=============================================================================
 * bindtest.c — minimal WDM PnP function driver
 *
 * PURPOSE
 *
 *   Answer one question empirically: when a third-party INF declares the same
 *   A2DP sink ID as the in-box driver, does PnP bind THIS service, or does the
 *   in-box BthA2dp keep the node?
 *
 *   This driver deliberately does no audio work. It creates an FDO, completes
 *   PnP IRPs, and rejects everything else. If it binds, the device node's
 *   Service property becomes BindTest and DriverInfPath becomes bindtest.inf —
 *   which is the whole measurement.
 *
 *   It is NOT a starting point for the real driver. It exists to be installed,
 *   observed, and thrown away.
 *
 * WHAT SUCCESS AND FAILURE LOOK LIKE
 *
 *   Success : node Service = BindTest, node shows our INF path (a yellow bang
 *             for missing KS filters is expected and irrelevant).
 *   Failure : node still Service = BthA2dp — the in-box driver won the
 *             tie-break, and the architecture needs rethinking.
 *===========================================================================*/

#include <ntddk.h>

typedef struct _BINDTEST_EXTENSION {
    PDEVICE_OBJECT Pdo;
} BINDTEST_EXTENSION, *PBINDTEST_EXTENSION;

/*-----------------------------------------------------------------------------
 * AddDevice — create the FDO for the PDO the Bluetooth enumerator supplied.
 *---------------------------------------------------------------------------*/
static NTSTATUS BindTestAddDevice(_In_ PDRIVER_OBJECT DriverObject,
                                  _In_ PDEVICE_OBJECT Pdo)
{
    NTSTATUS             status;
    PDEVICE_OBJECT       fdo = NULL;
    PBINDTEST_EXTENSION  ext;

    status = IoCreateDevice(DriverObject,
                            sizeof(BINDTEST_EXTENSION),
                            NULL,                        /* unnamed FDO */
                            FILE_DEVICE_UNKNOWN,
                            FILE_DEVICE_SECURE_OPEN,
                            FALSE,
                            &fdo);
    if (!NT_SUCCESS(status)) {
        return status;
    }

    fdo->Flags |= DO_BUFFERED_IO | DO_POWER_PAGABLE;

    ext      = (PBINDTEST_EXTENSION)fdo->DeviceExtension;
    ext->Pdo = Pdo;

    DbgPrintEx(DPFLTR_IHVDRIVER_ID, DPFLTR_INFO_LEVEL,
               "BindTest: FDO %p created for PDO %p\n", fdo, Pdo);

    return STATUS_SUCCESS;
}

/*-----------------------------------------------------------------------------
 * PnP dispatch.
 *
 * A function driver owns the PnP IRPs for its devnode — it completes them
 * here rather than passing them down, because there is nothing beneath it in
 * this stack except the PDO.
 *---------------------------------------------------------------------------*/
static NTSTATUS BindTestPnp(_In_ PDEVICE_OBJECT DeviceObject, _Inout_ PIRP Irp)
{
    PIO_STACK_LOCATION sp = IoGetCurrentIrpStackLocation(Irp);

    switch (sp->MinorFunction) {

    case IRP_MN_START_DEVICE:
        DbgPrintEx(DPFLTR_IHVDRIVER_ID, DPFLTR_INFO_LEVEL,
                   "BindTest: START_DEVICE — this driver has bound the A2DP node\n");
        break;

    case IRP_MN_REMOVE_DEVICE:
        DbgPrintEx(DPFLTR_IHVDRIVER_ID, DPFLTR_INFO_LEVEL,
                   "BindTest: REMOVE_DEVICE\n");
        Irp->IoStatus.Status = STATUS_SUCCESS;
        Irp->IoStatus.Information = 0;
        IoCompleteRequest(Irp, IO_NO_INCREMENT);
        IoDeleteDevice(DeviceObject);
        return STATUS_SUCCESS;

    default:
        /* Query*, FilterResourceRequirements, SurpriseRemoval and friends:
         * completing with SUCCESS is sufficient for a stub. */
        break;
    }

    Irp->IoStatus.Status      = STATUS_SUCCESS;
    Irp->IoStatus.Information = 0;
    IoCompleteRequest(Irp, IO_NO_INCREMENT);

    return STATUS_SUCCESS;
}

/*-----------------------------------------------------------------------------
 * Everything else is refused. The audio and Bluetooth stacks will be
 * disappointed; that does not affect which driver was selected.
 *---------------------------------------------------------------------------*/
static NTSTATUS BindTestDispatch(_In_ PDEVICE_OBJECT DeviceObject, _Inout_ PIRP Irp)
{
    UNREFERENCED_PARAMETER(DeviceObject);

    Irp->IoStatus.Status      = STATUS_INVALID_DEVICE_REQUEST;
    Irp->IoStatus.Information = 0;
    IoCompleteRequest(Irp, IO_NO_INCREMENT);

    return STATUS_INVALID_DEVICE_REQUEST;
}

NTSTATUS DriverEntry(_In_ PDRIVER_OBJECT DriverObject,
                     _In_ PUNICODE_STRING RegistryPath)
{
    ULONG i;

    UNREFERENCED_PARAMETER(RegistryPath);

    for (i = 0; i <= IRP_MJ_MAXIMUM_FUNCTION; i++) {
        DriverObject->MajorFunction[i] = BindTestDispatch;
    }
    DriverObject->MajorFunction[IRP_MJ_PNP] = BindTestPnp;
    DriverObject->DriverExtension->AddDevice = BindTestAddDevice;

    DbgPrintEx(DPFLTR_IHVDRIVER_ID, DPFLTR_INFO_LEVEL, "BindTest: DriverEntry\n");

    return STATUS_SUCCESS;
}
