# Bluetooth transport + AVDTP session (M2a)

Status: **written, compiles clean at /W4, links; not yet run on hardware.**

This is the layer under the audio path: the driver now opens an L2CAP channel to
the headset, runs AVDTP discovery/configuration/open/start, and keeps the
handles. Media (the WaveRT audio pump) attaches to the transport channel next.

Files:

| File | Contents |
|---|---|
| `driver/BthTransport.h/.cpp` | BRB submission, L2CAP open/send/receive/close, addresses |
| `driver/A2dpSession.h/.cpp` | session thread + AVDTP state machine |
| `driver/BthDiag.h/.cpp` | bring-up diagnostics (compiled only with `-diag`) |
| `src/avdtp.c` | added `avdtp_build_seid_command` (GET_CAPABILITIES/OPEN/START/CLOSE/ABORT) |
| `test/avdtp_ldac_test.c` | new byte-literal section for those commands |

## Interface facts resolved from the WDK headers

These were the `[verify]` items in `docs/brb-l2cap-contract.md`; each is now
answered by the header itself (not guessed):

1. **Function table**: QI `GUID_BTHDDI_PROFILE_DRIVER_INTERFACE`
   `{94A59AA8-4383-4286-AA4F-34A160F40004}` with `IRP_MN_QUERY_INTERFACE`
   (`IRP_MJ_PNP`). bthddi.h's `BTH_PROFILE_DRIVER_INTERFACE` comment states the
   major/minor function and the GUID; the struct supplies `BthAllocateBrb`,
   `BthFreeBrb`, `BthInitializeBrb`, `BthReuseBrb`, `IsBluetoothVersionAvailable`.
2. **Submission**: `IRP_MJ_INTERNAL_DEVICE_CONTROL` with
   `IOCTL_INTERNAL_BTH_SUBMIT_BRB` (bthioctl.h, METHOD_NEITHER), and the BRB
   pointer in the next stack location's `Parameters.Others.Argument1`
   (bthddi.h "Notes on BRB Usage"). Completion returns
   `BRB_HEADER.Status` (NTSTATUS) **and** `BRB_HEADER.BtStatus`; both are
   checked, because a remote L2CAP refusal arrives as NT success + Bluetooth
   error.
3. **Transport channel**: AVDTP 1.3 §4.14 and §7.2 — "a transport channel
   always corresponds to an L2CAP channel (with a PSM indicating AVDTP)". So it
   is a *second* L2CAP channel to **PSM 0x0019**, not a remote-assigned PSM.
4. **MTU**: A2DP 1.3.2 §5.2.1 sets the profile minimum at **335 bytes**
   (`EAD_L2CAP_MTU_MIN`); 672 is requested as the preferred/maximum
   (`EAD_L2CAP_MTU_PREF`), which holds a full SBC frame plus both headers.
5. **Peer address**: `DEVPKEY_Bluetooth_DeviceAddress` (bthguid.h,
   DEVPROP_TYPE_STRING, 12 hex digits) read with `IoGetDevicePropertyData` from
   the PDO. No instance-ID parsing.

## Design decisions worth knowing

- **The BRB target is the PDO from the PortCls device extension**
  (`PortClassDeviceContext::m_DoNotUsePhysicalDeviceObject`). A function driver
  does not get the device below it from PnP; PortCls stored the PDO it was
  given in `PcAddAdapterDevice`, and internal device controls addressed to it
  travel down the Bluetooth stack to the port driver. `BthTransport::Initialize`
  sanity-checks `DO_BUS_ENUMERATED_DEVICE` before sending anything.
- **BRB waits never cancel on timeout.** A timed-out BRB is logged and then
  waited out: the port owns the IRP and the caller owns the BRB, so abandoning
  either is a later use-after-free — the exact class of bug that produced the
  M1 crashes. A stalled thread is recoverable; a bugcheck is not.
- **Only `CFG_MTU` is requested** on both channels, with
  `ChannelFlags = CF_LINK_NOTHING`. Flush timeout and QoS are audio-path tuning
  knobs; requesting them during bring-up adds failure modes on stacks that
  reject renegotiation. Add them deliberately, with a reason.
- **One SBC configuration is chosen and stored** (`CA2dpSession::SbcConfiguration`)
  so negotiation and the encoder cannot disagree: 44.1 kHz joint stereo,
  16 blocks, 8 subbands, loudness, bitpool 53 (328 kb/s, 119-byte frames),
  clamped to the sink's advertised range and adjusted to a byte-aligned frame
  length.
- **The session is started behind the endpoint**: if the radio/headset path
  fails, the audio endpoint still enumerates and can be opened.

## Hardware bring-up procedure (user-gated)

1. `driver\build-driver.bat -diag` — the diagnostic build records its state in
   `HKLM\SYSTEM\CurrentControlSet\Services\EadA2dp`.
2. `driver\sign-package.ps1`, then the usual elevated install/reboot flow
   (`docs/crash-investigation.md` §7 has the recovery recipe if it goes wrong).
3. After the node starts, read:

```powershell
Get-ItemProperty 'HKLM:\SYSTEM\CurrentControlSet\Services\EadA2dp' |
    Select-Object M2Stage, M2Status, M2Info0, M2Info1,
                  M2EndStage, M2EndStatus, M2EndInfo0, M2EndInfo1,
                  M2ExitStage, M2ExitStatus
```

`M2Stage` is the last **real** step reached by the most recent negotiation
attempt; `M2End*` is how that attempt ended (`M2EndInfo0` = attempt number,
`M2EndInfo1` = 1 if the peer ended the stream); `M2Exit*` says why the session
thread finally stopped.  The session now **retries every 2 s** after any
attempt ends (link drop, sink closing an idle stream, headset not reachable),
so these values keep advancing while the driver runs — take a snapshot rather
than assuming the first read is final.

| Stage | Meaning | What a failure here tells you |
|---|---|---|
| 1 | session thread started | thread creation failed |
| 3 | transport init / QI | PDO wrong, or profile interface missing |
| 2 | peer address | address property absent/unparseable |
| 4 | ACL active mode | link could not be woken |
| 5 | signalling channel open | headset out of range, not paired, or PSM refused; `M2Info1` says which open form the stack accepted: **1** = configured channel (MTU range + indications), **2** = minimal fallback (no config block, no callbacks; reads are polled) |
| 6 | DISCOVER | AVDTP response missing/rejected (`M2Info0` = SEP count) |
| 7 | GET_CAPABILITIES | no SBC, or a config could not be chosen |
| 8 | SET_CONFIGURATION | sink rejected the SBC config |
| 9 | OPEN | sink refused to open the stream |
| 10 | transport channel | second L2CAP channel refused |
| 11 | START | sink refused to start |
| 12 | streaming | **success** (`M2Info0` = SEID, `M2Info1` = bitpool) |

4. **Expect no audio yet.** The stream is started but nothing is sent — the
   pump is the next milestone, and the sink will eventually close an idle
   stream. Stage 12 is the M2a pass condition.
5. Strip the diagnostic build afterwards (production `build-driver.bat` has no
   diagnostic code at all — the macro compiles it out).

## Still unproven until the first hardware run

- That the extension's PDO field is the right BRB target (the sanity check makes
  a wrong guess fail visibly instead of crashing).
- Whether a second channel to PSM 0x0019 is what this stack accepts for the
  transport channel (it is what the AVDTP spec says).
- Whether the sink's advertised capabilities accept our preferred config
  unchanged, and whether its bitpool range is byte-aligned for it.
- Delay-report handling is currently a no-op: reports are read and ignored,
  which is correct for a source that does not implement delay reporting
  (`AVDTP_SIG_DELAY_REPORT` reception only matters if we advertise it).

## Hardware finding: the first open-channel BRB was rejected

First hardware run (0.1.0.5): the node started, but every negotiation attempt
stopped at stage 5 with `STATUS_INVALID_PARAMETER` (0xC000000D), 33 attempts in
the retry loop.  Submission itself is fine — `BRB_HCI_GET_LOCAL_BD_ADDR` on the
same path succeeds during start — so BTHPORT was validating the
`BRB_L2CA_OPEN_CHANNEL` contents.

The structural defect found by re-reading `bthddi.h`: `ConfigIn.Mtu` is a
`L2CAP_CONFIG_VALUE_RANGE` (**Min / Preferred / Max**), and we left
`Preferred` at zero while `Min = 48`.  A range of 48..0..672 is inconsistent,
which is exactly the kind of thing the port rejects with that status.  Fixed in
0.1.0.6, together with `LocalQos.ServiceType` being set to the value the header
documents as mandatory.

0.1.0.6 also adds a built-in bisect: if the configured open still fails, the
session retries with the *minimal* legal BRB (no configuration block, no
callbacks, no reference object) and records the variant in `M2Info1` at stage 5.
Reads work on a bare channel (the session polls with timeouts), so a successful
fallback still streams; it only loses the disconnect indication.

## Teardown: do not cancel the channel-close BRBs (0.1.0.82)

`BRB_L2CA_OPEN_CHANNEL` takes a `ReferenceObject` (`bthddi.h`: "Object to be
passed to ObReferenceObject, ObDereferenceObject"; required when a callback is
requested — we pass `m_Fdo`).  While an L2CAP channel is open, BTHPORT therefore
holds a reference on the adapter FDO.  That reference is released when the
channel is closed/deleted, so the close BRBs must actually reach the port.

`CA2dpBthTransport::CancelPending()` is sticky (`m_CancelAll = TRUE`).  Calling
it from `Stop()` before the session thread reaches its teardown meant every
`BRB_L2CA_CLOSE_CHANNEL` (and AVRCP close/unregister) submitted afterwards was
cancelled immediately by `SubmitBrb`, leaving the channels open and the FDO
reference held; unloading the driver then failed with
`STATUS_DRIVER_FAILED_PRIOR_UNLOAD` (0xC000038E) and the node could not reload
until reboot.

Use `CancelPendingOnce()` on the teardown path instead: it cancels BRBs that
are already in flight (to unblock the session thread) but leaves the sticky
flag clear so the subsequent AVDTP CLOSE / L2CAP close / server-unregister BRBs
complete.  Guard fallback opens with `Stopping()` so a cancelled first open
does not start a fresh 20 s attempt during teardown.

## A2DP sink-initiated connections and channel reference lifetime (0.1.0.96–0.1.0.106)

A2DP headsets commonly open the AVDTP L2CAP signalling channel (PSM 0x19)
themselves after a power-cycle/reconnect; the sink may also open the media
channel itself after AVDTP OPEN.  `CA2dpSession` therefore registers an
address-filtered L2CAP server via `BRB_L2CA_REGISTER_SERVER` (`EnsureServer`
/ `ServerIndication`), queues incoming `ConnectionHandle`s, accepts signalling
then media channels through `BRB_L2CA_OPEN_CHANNEL_RESPONSE`
(`AcceptIncomingChannel`), and services AVDTP commands in acceptor mode
(`RunAcceptor`).  `BthTransport::RegisterServer` also records successful
`BRB_REGISTER_PSM` registrations per transport (`m_RegisteredPsms`) and
`UnregisterServer`/`Uninitialize` pair each with `BRB_UNREGISTER_PSM`.
`RejectChannel` answers stale queued incoming connects with
`CONNECT_RSP_RESULT_NO_RESOURCES`.

**ReferenceObject leak on channel close.**  `BRB_L2CA_OPEN_CHANNEL` with
callbacks takes a `ReferenceObject` reference on its owner (`m_Fdo`).  When a
stream was active and Bluetooth was switched off, BTHPORT sometimes returned
success for `BRB_L2CA_CLOSE_CHANNEL` on the A2DP signalling channel but did
not release that FDO reference, leaving the driver pinned with
`STATUS_DRIVER_FAILED_PRIOR_UNLOAD` (0xC000038E) on the next load.  The source
A2DP channels are now opened/accepted with `WithIndications = FALSE` (no
callback flags, no `ReferenceObject`) while still requesting the MTU/QoS
configuration; the session polls receive with timeouts and detects link loss
through `BRB_ACL_GET_MODE` and receive errors.  Teardown also skips sending
AVDTP CLOSE/ABORT when the attempt ended abnormally/stopped/link-lost, and
withdraws the PSM 0x19 server before closing channels on stop.  AVRCP keeps
its event-driven channel callbacks.
