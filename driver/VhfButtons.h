/*=============================================================================
 * VhfButtons.h — virtual HID consumer-control device for AVRCP passthrough
 * media keys (VHF, vhf.sys lower filter).
 *
 * Transport keys are submitted straight to VHF; the framework buffers input
 * reports until the HID host reads them, so no private queue/callback dance
 * is needed (and a fast press/release pair can never overwrite itself).
 *===========================================================================*/

#ifndef _EAD_VHFBUTTONS_H_
#define _EAD_VHFBUTTONS_H_

#include "EadA2dp.h"
#include <vhf.h>

/* Per-adapter VHF state.  Only the AVRCP thread calls EadVhfSendKey, and
 * Start/Stop run at PASSIVE_LEVEL during device start/removal. */
typedef struct _EAD_VHF_KEY_STATE {
    VHFHANDLE           Handle;
    ULONG               Submits;        /* diagnostic: reports submitted */
    ULONG               Drops;          /* diagnostic: VhfReadReportSubmit failures */
} EAD_VHF_KEY_STATE, *PEAD_VHF_KEY_STATE;

/* Creates and starts the virtual HID device on Fdo; the state must live as
 * long as the adapter.  PASSIVE_LEVEL. */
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
