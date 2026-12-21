/*=============================================================================
 * VhfButtons.cpp — VHF consumer-control HID source for headset media keys.
 *
 * Report layout (2 bytes, no report ID): one 16-bit consumer usage per
 * report, 0x0000 = nothing pressed.  Only *transport* keys are mapped here
 * (play/pause, stop, next/prev track, fast forward, rewind).  AVRCP volume
 * keys (0x41/0x42/0x43) are deliberately NOT translated: Windows applies HID
 * volume usages to the system default endpoint, which would be the wrong
 * device whenever ours is not the default.  The session consumes them itself
 * (CAdapterCommon::OnAvrcpVolumeButton) so they always step this endpoint.
 *===========================================================================*/

#include "VhfButtons.h"
#include <avrcp.h>

/* One 16-bit consumer usage per report, 0 = nothing pressed.  This matches
 * the HID consumer-control array shape Windows media-key handling expects. */
static const UCHAR g_EadConsumerReportDescriptor[] =
{
    0x05, 0x0C,             /* Usage Page (Consumer)                     */
    0x09, 0x01,             /* Usage (Consumer Control)                  */
    0xA1, 0x01,             /* Collection (Application)                  */
    0x15, 0x00,             /*   Logical Minimum (0)                     */
    0x26, 0xFF, 0x03,       /*   Logical Maximum (1023)                  */
    0x19, 0x00,             /*   Usage Minimum (0)                       */
    0x2A, 0xFF, 0x03,       /*   Usage Maximum (1023)                    */
    0x75, 0x10,             /*   Report Size (16)                        */
    0x95, 0x01,             /*   Report Count (1)                        */
    0x81, 0x00,             /*   Input (Data, Array, Absolute)           */
    0xC0                    /* End Collection                            */
};

_Function_class_(EVT_VHF_CLEANUP)
static VOID EadVhfCleanup(_In_ PVOID VhfClientContext)
{
    UNREFERENCED_PARAMETER(VhfClientContext);
}

_Function_class_(EVT_VHF_READY_FOR_NEXT_READ_REPORT)
static VOID EadVhfReadyForNextRead(_In_ PVOID VhfClientContext)
{
    EAD_VHF_KEY_STATE *state = (EAD_VHF_KEY_STATE *)VhfClientContext;
    KIRQL oldIrql;
    BOOLEAN submit = FALSE;
    USHORT usage = 0;

    if (state == NULL || state->Handle == NULL) {
        return;
    }
    KeAcquireSpinLock(&state->Lock, &oldIrql);
    if (state->PendingValid) {
        usage = state->PendingUsage;
        state->PendingValid = FALSE;
        submit = TRUE;
        /* Ready stays FALSE: it flips back only when the host consumes
         * this report and fires the callback again. */
    } else {
        state->Ready = TRUE;
    }
    KeReleaseSpinLock(&state->Lock, oldIrql);

    if (submit) {
        UCHAR report[2];

        report[0] = (UCHAR)(usage & 0xFF);
        report[1] = (UCHAR)(usage >> 8);
        {
            HID_XFER_PACKET packet;

            packet.reportBuffer = report;
            packet.reportBufferLen = sizeof(report);
            packet.reportId = 0;
            (void)VhfReadReportSubmit(state->Handle, &packet);
        }
        state->Submits++;
    }
}

static VOID EadVhfSubmitUsage(_Inout_ EAD_VHF_KEY_STATE *State,
                              _In_ USHORT Usage)
{
    UCHAR report[2];
    HID_XFER_PACKET packet;

    report[0] = (UCHAR)(Usage & 0xFF);
    report[1] = (UCHAR)(Usage >> 8);
    packet.reportBuffer = report;
    packet.reportBufferLen = sizeof(report);
    packet.reportId = 0;
    (void)VhfReadReportSubmit(State->Handle, &packet);
    State->Submits++;
}

static USHORT EadVhfUsageForOpcode(_In_ UCHAR Opcode)
{
    switch (Opcode & 0x7Fu) {
    case AVC_OP_PLAY:
    case AVC_OP_PAUSE:       return 0x00CD; /* Play/Pause */
    case AVC_OP_STOP:        return 0x00B7;
    case AVC_OP_FORWARD:     return 0x00B5; /* Scan Next Track */
    case AVC_OP_BACKWARD:    return 0x00B6; /* Scan Previous Track */
    case AVC_OP_FAST_FORWARD:return 0x00B3;
    case AVC_OP_REWIND:      return 0x00B4;
    /* AVC_OP_MUTE / VOLUME_UP / VOLUME_DOWN intentionally unmapped — see the
     * file header; the driver consumes those keys on this endpoint instead. */
    default:                 return 0x0000;
    }
}

NTSTATUS EadVhfStart(_In_ PDEVICE_OBJECT Fdo, _Inout_ EAD_VHF_KEY_STATE *State)
{
    VHF_CONFIG config;
    NTSTATUS status;

    if (Fdo == NULL || State == NULL) {
        return STATUS_INVALID_PARAMETER;
    }
    State->Handle = NULL;
    State->PendingUsage = 0;
    State->PendingValid = FALSE;
    State->Ready = FALSE;
    State->Submits = 0;
    State->Drops = 0;
    KeInitializeSpinLock(&State->Lock);

    VHF_CONFIG_INIT(&config, Fdo, sizeof(g_EadConsumerReportDescriptor),
                    (PUCHAR)g_EadConsumerReportDescriptor);
    config.VendorID = 0xEAD0;
    config.ProductID = 0x0001;
    config.VersionNumber = 0x0100;
    config.VhfClientContext = State;
    config.EvtVhfCleanup = EadVhfCleanup;
    /* Core of the fix: the host tells us when it can take the next report;
     * every submit is preceded by either this callback or a prior submit
     * being consumed, so no report ever waits in vhf's internal buffer. */
    config.EvtVhfReadyForNextReadReport = EadVhfReadyForNextRead;

    status = VhfCreate(&config, &State->Handle);
    if (!NT_SUCCESS(status)) {
        State->Handle = NULL;
        return status;
    }
    status = VhfStart(State->Handle);
    if (!NT_SUCCESS(status)) {
        VhfDelete(State->Handle, TRUE);
        State->Handle = NULL;
        return status;
    }
    return STATUS_SUCCESS;
}

void EadVhfStop(_Inout_ EAD_VHF_KEY_STATE *State)
{
    if (State == NULL) {
        return;
    }
    if (State->Handle != NULL) {
        VhfDelete(State->Handle, TRUE);
        State->Handle = NULL;
    }
    State->PendingValid = FALSE;
    State->Ready = FALSE;
}

void EadVhfSendKey(_Inout_ EAD_VHF_KEY_STATE *State, _In_ UCHAR Opcode,
                   _In_ BOOLEAN Release)
{
    KIRQL oldIrql;
    USHORT usage;
    BOOLEAN submit = FALSE;
    USHORT takeUsage = 0;

    if (State == NULL || State->Handle == NULL) {
        return;
    }
    if (!Release) {
        usage = EadVhfUsageForOpcode(Opcode);
        if (usage == 0) {
            return;
        }
    } else {
        usage = 0x0000;
    }

    KeAcquireSpinLock(&State->Lock, &oldIrql);
    if (State->PendingValid) {
        State->Drops++;        /* a fast key overwrote an unsent report */
    }
    State->PendingUsage = usage;
    State->PendingValid = TRUE;
    if (State->Ready) {
        State->Ready = FALSE;
        State->PendingValid = FALSE;
        takeUsage = usage;
        submit = TRUE;
    }
    KeReleaseSpinLock(&State->Lock, oldIrql);

    if (submit) {
        EadVhfSubmitUsage(State, takeUsage);
    }
}
