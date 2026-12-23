/*=============================================================================
 * BthTransport.h — BRB/L2CAP client for the Bluetooth port driver.
 *
 * This is the layer below AVDTP: it owns the profile-driver function table
 * (BRB allocation), submits BRBs to BTHPORT, and wraps the four L2CAP
 * operations an A2DP source needs (open, send, receive, close).
 *
 * Interface facts, all from the WDK headers (not guessed):
 *
 *   1. BRB function table: QI GUID_BTHDDI_PROFILE_DRIVER_INTERFACE
 *      {94A59AA8-4383-4286-AA4F-34A160F40004} with IRP_MN_QUERY_INTERFACE on
 *      the lower device object.  bthddi.h's BTH_PROFILE_DRIVER_INTERFACE
 *      comment gives the major/minor function and the GUID; the structure
 *      supplies BthAllocateBrb / BthFreeBrb / BthInitializeBrb / BthReuseBrb /
 *      IsBluetoothVersionAvailable.
 *
 *   2. BRB submission: IRP_MJ_INTERNAL_DEVICE_CONTROL with
 *      IOCTL_INTERNAL_BTH_SUBMIT_BRB (bthdef/bthioctl: METHOD_NEITHER) and
 *      the BRB pointer in the *next* stack location's Parameters.Others.
 *      Argument1 (bthddi.h "Notes on BRB Usage", lines 26-30).
 *
 *   3. Completion: the port writes both BRB_HEADER.Status (NTSTATUS) and
 *      BRB_HEADER.BtStatus (Bluetooth error).  Both must be checked - a BRB
 *      can succeed at the NT level while the Bluetooth operation failed.
 *
 *   4. Transport vs signalling channel: AVDTP 1.3 §4.14/§7.2 says a transport
 *      channel "always corresponds to an L2CAP channel (with a PSM indicating
 *      AVDTP)", i.e. a *second* channel to PSM 0x0019, not a remote-assigned
 *      PSM.  A2DP 1.3.2 §5.2.1 sets the profile's minimum transport MTU at
 *      335 bytes; 672 is the value implementations commonly agree on and is
 *      what we prefer.
 *
 * Threading: every method that submits a BRB waits for completion, so they
 * must all be called at PASSIVE_LEVEL.  The session thread is the only
 * caller; the indication callbacks run at the port's discretion and never
 * call into this class.
 *===========================================================================*/

#ifndef _EAD_BTHTRANSPORT_H_
#define _EAD_BTHTRANSPORT_H_

#include "EadA2dp.h"

#include <bthdef.h>
#include <bthioctl.h>
#include <bthddi.h>
#include <bthguid.h>

/* A2DP 1.3.2 5.2.1: minimum L2CAP MTU a profile implementation shall support. */
#define EAD_L2CAP_MTU_MIN        335
/* Common agreed maximum; large enough for a whole SBC frame + RTP header. */
#define EAD_L2CAP_MTU_PREF       672
/* LDAC requires a minimum L2CAP MTU of 679 bytes (Sony libldac, 2-DH5 target);
 * an LDAC packet is RTP(12) + media header(1) + up to two 330-byte frames. */
#define EAD_L2CAP_MTU_LDAC       679

/* How long to wait for a BRB that talks to the peer.  Opening a channel can
 * take seconds (page + authenticate); AVDTP request/response is much
 * quicker.  Timeouts only bound the session thread's blocking, not the
 * protocol. */
#define EAD_BRB_OPEN_TIMEOUT_MS  20000
#define EAD_BRB_IO_TIMEOUT_MS    5000
#define EAD_BRB_CONTROL_TIMEOUT_MS 5000

/* One BRB per concurrent submitter (session thread + audio pump), with room to
 * spare; CancelPending walks the table (review R4, 2026-12-20). */
#define EAD_MAX_PENDING_BRBS     8

/* Profile PSMs registered with BRB_REGISTER_PSM (A2DP 0x19 and AVRCP 0x17
 * share the transport).  Each successful registration must be matched by
 * BRB_UNREGISTER_PSM during teardown; otherwise BTHPORT keeps a reference on
 * the profile driver and the next load fails with 0xC000038E. */
#define EAD_MAX_REGISTERED_PSMS  4

/* Cancellation scope: control-path BRBs (signalling/open/close) are only
 * cancelled on full teardown; the pump's emergency unblock cancels media
 * transfers only, so a live session's signalling read/reply is not aborted. */
typedef enum {
    EAD_BRB_SCOPE_CONTROL = 0,
    EAD_BRB_SCOPE_MEDIA   = 1
} EAD_BRB_SCOPE;

class CA2dpBthTransport
{
public:
    CA2dpBthTransport();
    ~CA2dpBthTransport();

    /* QIs the profile-driver interface from `Target` (the Bluetooth PDO that
     * PortCls stored in the adapter device extension) and caches the local
     * BD_ADDR.  `Fdo` is the device object handed to the L2CAP open as the
     * callback ReferenceObject.  The transport takes its own reference on
     * `Target` and releases it in Uninitialize. */
    NTSTATUS Initialize(_In_ PDEVICE_OBJECT Fdo, _In_ PDEVICE_OBJECT Target);

    /* Releases the interface and the lower-device reference.  Channels must
     * already be closed. */
    void Uninitialize();

    BOOLEAN IsReady() const { return m_InterfaceReady; }

    NTSTATUS GetLocalAddress(_Out_ BTH_ADDR *Address);

    /* Reads DEVPKEY_Bluetooth_DeviceAddress from the device (a 12-hex-digit
     * string) and parses it.  This is how the driver learns which headset its
     * device node belongs to, instead of parsing the instance ID. */
    NTSTATUS GetPeerAddress(_Out_ BTH_ADDR *Address);

    /* BRB_ACL_ENTER_ACTIVE_MODE: wakes the ACL link so the channel open does
     * not start with a page timeout. */
    NTSTATUS EnterActiveMode(_In_ BTH_ADDR Peer);

    /* BRB_ACL_GET_MODE: current baseband ACL mode for `Peer`; AclMode is
     * ACL_DISCONNECTED when the device is not connected. */
    NTSTATUS GetAclMode(_In_ BTH_ADDR Peer, _Out_ ACL_MODE *Mode,
                        _In_ ULONG TimeoutMs = 1000);

    /* BRB_L2CA_OPEN_CHANNEL to `Psm`.  Returns the channel handle on success.
     * WithIndications requests CALLBACK_DISCONNECT | CALLBACK_RECV_PACKET,
     * an MTU range and a callback reference object; without them the channel
     * relies on polled reads (used as a bring-up fallback when the port
     * rejects the configured BRB). */
    NTSTATUS OpenChannel(_In_ USHORT Psm,
                         _In_ BTH_ADDR Peer,
                         _In_ USHORT MtuMin,
                         _In_ USHORT MtuMax,
                         _In_ BOOLEAN WithIndications,
                         _In_opt_ PFNBTHPORT_INDICATION_CALLBACK Callback,
                         _In_opt_ PVOID CallbackContext,
                         _In_opt_ PVOID ReferenceObject,
                         _Out_ L2CAP_CHANNEL_HANDLE *Handle,
                         _In_ ULONG TimeoutMs = EAD_BRB_OPEN_TIMEOUT_MS);

    NTSTATUS CloseChannel(_In_ L2CAP_CHANNEL_HANDLE Handle);

    /* L2CAP server for headset-initiated profile channels (AVCTP). */
    NTSTATUS RegisterServer(_In_ USHORT Psm, _In_ BTH_ADDR Peer,
                            _In_ PFNBTHPORT_INDICATION_CALLBACK Callback,
                            _In_opt_ PVOID CallbackContext,
                            _In_opt_ PVOID ReferenceObject,
                            _Out_ PVOID *ServerHandle);
    NTSTATUS UnregisterServer(_In_ USHORT Psm, _In_ BTH_ADDR Peer,
                              _In_opt_ PVOID ServerHandle);
    NTSTATUS AcceptChannel(_In_ BTH_ADDR Peer,
                           _In_ L2CAP_CHANNEL_HANDLE ConnectionHandle,
                           _In_ USHORT MtuMin, _In_ USHORT MtuMax,
                           _In_ BOOLEAN WithIndications,
                           _In_opt_ PFNBTHPORT_INDICATION_CALLBACK Callback,
                           _In_opt_ PVOID CallbackContext,
                           _In_opt_ PVOID ReferenceObject,
                           _Out_ L2CAP_CHANNEL_HANDLE *Handle);
    /* Answer an IndicationRemoteConnect with a non-success L2CAP response
     * (used to reject stale/queued connections when a session is torn down). */
    NTSTATUS RejectChannel(_In_ BTH_ADDR Peer,
                           _In_ L2CAP_CHANNEL_HANDLE ConnectionHandle);

    /* BRB_L2CA_ACL_TRANSFER, direction out.  Synchronous: returns after the
     * port has accepted the whole buffer for transmission.  The media path
     * passes a short timeout: a congested transport may drop a packet, but it
     * must not hold the audio thread for the control-path budget. */
    NTSTATUS Send(_In_ L2CAP_CHANNEL_HANDLE Handle,
                  _In_reads_bytes_(Length) const void *Data,
                  _In_ ULONG Length,
                  _In_ ULONG TimeoutMs = EAD_BRB_IO_TIMEOUT_MS,
                  _In_ EAD_BRB_SCOPE Scope = EAD_BRB_SCOPE_CONTROL);

    /* BRB_L2CA_ACL_TRANSFER, direction in, with timeout.  Returns the bytes
     * actually received (short reads are normal: one L2CAP PDU per call).
     * STATUS_TIMEOUT means nothing arrived within TimeoutMs. */
    NTSTATUS Receive(_In_ L2CAP_CHANNEL_HANDLE Handle,
                     _Out_writes_bytes_(Capacity) void *Buffer,
                     _In_ ULONG Capacity,
                     _In_ ULONG TimeoutMs,
                     _Out_ ULONG *BytesReceived);

    /* Cancels every BRB currently in flight (full teardown path).  This is
     * the regular way to unblock a waiting submitter during removal; without
     * it, a port that never completes a BRB would hang the session thread and
     * the removal path with it.  Safe to call from PASSIVE_LEVEL at any time. */
    void CancelPending();

    /* Same cancellation, but without the sticky "cancel every later BRB"
     * flag.  Teardown uses this: after the blocking BRB is cancelled the
     * session thread still has to send the AVDTP CLOSE and L2CAP close BRBs;
     * cancelling those leaves the port holding the channel and its
     * ReferenceObject (the adapter FDO), which blocks driver unload with
     * STATUS_DRIVER_FAILED_PRIOR_UNLOAD. */
    void CancelPendingOnce();

    /* Cancels only in-flight media-scope BRBs and remembers the media cancel
     * for subsequent media submits until ClearCancelPendingMedia(); control
     * (signalling) BRBs are left alone. */
    void CancelPendingMedia();
    void ClearCancelPendingMedia();

private:
    NTSTATUS SubmitBrb(_In_ PBRB Brb, _In_ ULONG TimeoutMs,
                       _In_ EAD_BRB_SCOPE Scope = EAD_BRB_SCOPE_CONTROL);
    NTSTATUS QueryProfileInterface();
    NTSTATUS QueryLocalAddress();
    NTSTATUS UnregisterPsm(_In_ USHORT Psm);

    BTH_PROFILE_DRIVER_INTERFACE m_Interface;
    BOOLEAN                      m_InterfaceReady;
    PDEVICE_OBJECT               m_Fdo;         /* ours, for property queries */
    PDEVICE_OBJECT               m_Target;      /* the PDO: BRB target */
    BTH_ADDR                     m_LocalAddress;
    BTH_ADDR                     m_Peer;        /* set by the last open */

    /* In-flight BRB bookkeeping for CancelPending.  The session thread and the
     * audio pump thread both submit BRBs, so more than one can be outstanding:
     * a single slot let the second submit overwrite the first, and a teardown
     * cancel could then miss the IRP the other thread was still waiting on.
     * The lock is held only for pointer handoff; the completion itself runs
     * without it. */
    KSPIN_LOCK                   m_PendingLock;
    PIRP                         m_PendingIrps[EAD_MAX_PENDING_BRBS];
    EAD_BRB_SCOPE                m_PendingScope[EAD_MAX_PENDING_BRBS];
    BOOLEAN                      m_CancelAll;
    BOOLEAN                      m_CancelMedia;
    USHORT                       m_RegisteredPsms[EAD_MAX_REGISTERED_PSMS];
};

#endif /* _EAD_BTHTRANSPORT_H_ */
