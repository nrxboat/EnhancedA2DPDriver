/*=============================================================================
 * VhfButtons.h — virtual HID consumer-control device for AVRCP passthrough
 * media keys (VHF, vhf.sys lower filter).
 *
 * Report delivery uses the documented push model correctly: the
 * EvtVhfReadyForNextReadReport callback says when the host can take another
 * report, and each submit is one-to-one with that callback (or with the
 * initial ready state after VhfStart).  A key press/release pair is therefore
 * never left sitting in vhf's internal buffer waiting for the HID stack.
 *===========================================================================*/

#ifndef _EAD_VHFBUTTONS_H_
#define _EAD_VHFBUTTONS_H_

#include "EadA2dp.h"
#include <vhf.h>

/* Per-adapter VHF state.  The lock guards PendingUsage/PendingValid/Ready;
 * Submits and Drops are single-writer diagnostic counters (AVRCP thread
 * plus the ready callback at DISPATCH_LEVEL). */
typedef struct _EAD_VHF_KEY_STATE {
    KSPIN_LOCK          Lock;
    USHORT              PendingUsage;   /* 16-bit consumer usage or 0 (release) */
    BOOLEAN             PendingValid;   /* a report is waiting for a ready slot */
    BOOLEAN             Ready;          /* host consumed the last report */
    VHFHANDLE           Handle;
    ULONG               Submits;        /* diagnostic: reports submitted */
    ULONG               Drops;          /* diagnostic: overwritten pending reports */
} EAD_VHF_KEY_STATE, *PEAD_VHF_KEY_STATE;

/* Creates and starts the virtual HID device on Fdo; the state must live as
 * long as the adapter (the ready callback references it).  PASSIVE_LEVEL. */
NTSTATUS EadVhfStart(_In_ PDEVICE_OBJECT Fdo, _Inout_ EAD_VHF_KEY_STATE *State);

/* Stops and deletes the virtual HID device.  PASSIVE_LEVEL. */
void EadVhfStop(_Inout_ EAD_VHF_KEY_STATE *State);

/* Translates one AVRCP PASSTHROUGH operation (7-bit opcode) into a 16-bit
 * consumer-control usage report; transport keys only (volume keys are
 * consumed in the driver, see the .cpp header).  Release sends an all-zero
 * report.  Unmapped opcodes are dropped. */
void EadVhfSendKey(_Inout_ EAD_VHF_KEY_STATE *State, _In_ UCHAR Opcode,
                   _In_ BOOLEAN Release);

#endif /* _EAD_VHFBUTTONS_H_ */
