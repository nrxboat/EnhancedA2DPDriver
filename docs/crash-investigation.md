# Crash investigation — BAD_POOL_CALLER on driver load (2026-10-16)

Four live-machine bugchecks while bringing up `EadA2dp.sys` for M1
(twice 0xC2/0x99, then 0x50, then a boot loop).  **ROOT CAUSE SOLVED AND
FIXED — see §0 and §7.**  This document is the read-first handoff for the
next session.  Companion reading: `HANDOFF.md` §11 (test-flow status) and
§7 (mistake list).

---

> **UPDATE 2026-10-23 — M1 PASSED.**  The fixed + probe-instrumented build
> (INF 0.1.0.2) started cleanly on hardware: service **Running**, BthA2dp
> stopped, endpoint "扬声器 (EadA2dp Bluetooth Stereo Device)" enumerated —
> observe PASS on all three criteria.  A third bug surfaced on the way and is
> fixed — see the §7 addendum: portcls.sys's kernel `IID_IUnknown` is
> `{00000000-0000-0000-0000-C00000000046}` (km/punknown.h), NOT the
> COM-standard value, so `port->QueryInterface(IID_IUnknown)` failed.  The fix
> hands the port pointer itself to `PcRegisterPhysicalConnection` and makes
> our QI routines accept both IUnknown values.  Probe values from the passing
> run: `ProbeStep=9`, `ProbeQI1=QI3=QI4=0`, `ProbeQI2=0xC000000D` (miniport —
> as designed).  **Machine cleaned up the same day** — note one trap: a first
> `cleanup` attempt left `oem31.inf` blocked ("The specified service has been
> marked for deletion", caused by `disarm`'s `sc delete` hitting the
> PnP-installed service with the same name) and the node disabled (Problem 22);
> rerunning `cleanup` after the reboot completed it — node back on **BthA2dp**,
> Problem 0, audio working.  The temporary probe was **stripped in the M1
> baseline build (INF 0.1.0.3)**; the technique stays documented here for
> reuse.

---

## 0. STATUS (2026-10-16, updated) — ROOT CAUSE FOUND, FIXED, MACHINE RESTORED

**No longer armed.**  After the boot-loop, `driver/recover-now.ps1` was run in
Safe Mode (verifier `/reset`, package deleted, service deleted, test signing
off, dump config restored) and the 31.9 GB boot-crash dump was copied to
`_tools\retest.dmp`.  The machine runs on in-box BthA2dp; **nothing of ours is
installed and no instrumentation is active.**

**Root cause — solved, evidence-complete (see §7).**  Two bugs, both in
`driver/Adapter.cpp`:

1. `InstallSubdevice` handed out the **miniport's** IUnknown; the last start
   step, `PcRegisterPhysicalConnection`, resolves each unknown by QI-ing it
   for a **port-side IID** (`{B4C90A61-…}`, the `IID_IPort` family) → the QI
   failed → the start returned `0xC000000D` (STATUS_INVALID_PARAMETER) — the
   driver could never start, with or without verifier.
2. `StartDevice` created `CAdapterCommon` **without the creator's `AddRef`**
   (stdunk's `CUnknown` starts the refcount at **0**, unlike the DDK samples)
   → the failure path's `Release()` freed the object that PortCls still held
   at FDO-extension `+0x118` → the rollback `PnpStopDevice` use-after-free
   that produced **all four crashes** (0xC2/0x99 plain, 0x50 under verifier)
   — including the boot loop.

**Fix status:** both fixed in source (with comments); `build-driver.bat` and
`sign-package.ps1` re-run clean (0 warnings; Inf2Cat 0 errors).  The package
in `driver\build\stage` is the fixed, signed build.  **No machine retest has
been attempted** — the next live load is the user's decision, and when it
happens it must reuse the instrumented flow (`instrument.ps1 -Phase arm` →
reboot → `-Phase verifier` → reboot → `run-m1-test.ps1 -Phase observe`).

**Do not leave the machine on test signing + verifier** (it currently is on
neither — recovered).

---

## 1. The two crashes — facts only

| | Crash #1 | Crash #2 |
|---|---|---|
| When | 06:12:5x (session started 06:0x) | **06:44:13.811** |
| Code | 0xC2 / 0x99 — "free pool with invalid address (or pool-header corruption)" | same |
| Freed address | `ffffd589115f4718` (0x8 mod 0x10) | `ffffd08dc8b1cf58` (0x8 mod 0x10) |
| `EadA2dp` in `lm`? | **yes** (base fffff800`10400000) | **yes** (base fffff800`4b630000) |
| Dump | triage, **stack zeroed**, no culprit | triage, stack present but **garbage** (see §4) |
| Context | first live `StartDevice` (observe's install + toggle) | **13–15 ms after setupapi logged `Restarting device` at 06:44:13.796** (device restart during `pnputil /install`) |

**Established trigger:** the bugcheck lands within milliseconds of
`EadA2dp.sys` being loaded / started, twice, with otherwise-clean
machines.  The driver's start path *is* the trigger; the mechanism is not yet
identified.

**Operational fact learned:** `pnputil /add-driver <inf> /install` **restarts
the device in the same session** when the new package outranks the current
driver — it is not just a "stage + reboot-pending" operation.  That is why
the first instrumented attempt (install+verifier in one step) never got
verifier armed in time.  The current flow installs only *after* verifier is
active.

---

## 2. Ruled out (with the artifact that ruled it out)

| Suspect | Verdict | Evidence artifact |
|---|---|---|
| Object-deletion machinery (CUnknown `delete this`, adjustor thunks, free pointer) | **clean** — every vtable's dtor slot is wired to the correct adjustor thunk (`??_E...W7...`); `NonDelegatingRelease` dispatches virtually and the thunk adjusts | `_tools/stdunk/stdunk.disasm.txt` (DDK `CUnknown` compiled form), `_tools/mw-reloc.txt`, `_tools/ad-reloc.txt`, `_tools/our-minwavert.disasm.txt` |
| Refcount discipline in `InstallSubdevice` / factories | **matches sysvad line-for-line** (`port->Release(); miniport->Release();` at the same points) | `_tools/sysvad/common.cpp` (InstallSubdevice tail, InstallAllRenderFilters) |
| GUID transcriptions in `driver/guids.cpp` | **8/8 byte-identical** to portcls.h | mechanical diff ran 2026-10-16 (see session log); re-runnable in seconds |
| PortCls device-extension overrun (`extension->m_pCommon` at +0x28) | **safe** — this build's `PcAddAdapterDevice` defaults the extension to **0x1A8 = 424 bytes** (`mov ebx,1A8h` then alloc) | `_tools/portcls.disasm.txt` @ `PcAddAdapterDevice` (RVA 0x66200) |
| Sample-flow differences (adapter/port/subdevice wiring vs sysvad) | **equivalent** — port CLSIDs (`CLSID_PortWaveRT`, `CLSID_PortTopology`), init order, physical connection direction all match | `_tools/sysvad/` reference set |
| Static analysis | `/analyze` over all 5 TUs: only SAL/annotation noise; nothing actionable | `driver/build/analyze.log` |
| Disk space / dump config as cause | not a cause of the crashes (608 GB free); the missing MEMORY.DMP in crash #2 was a dump-write fallback, handled by the new dedicated-file config | gather logs |

Still **not** excluded: anything in the synchronous `DriverEntry → AddDevice →
StartDevice` path that corrupts pool in a way no static reading caught, and
anything PortCls itself does when digesting our descriptors at
`PcRegisterSubdevice` time.  That is exactly what the armed verifier run is
for.

---

## 3. Where the code is *now* (post-crash hardenings, rebuilt + re-signed)

- `MiniportTopology.cpp` `DataRangeIntersection`: NULL guard on
  `ResultantFormat` before `RtlCopyMemory` (hygiene; unrelated to the crash).
- `Adapter.h/.cpp`: the `IAdapterCommon` "sample-parity" change was **reverted**
  — it is not a WDK type in this kit's portcls.h (compile error taught us).
- Everything else identical to the version that builds clean, signs, and
  passes Inf2Cat.  The staged package **is this build**.
- Unchanged deliberate deviations from sysvad worth remembering while reading
  stacks: no WPP/ETW, no audio modules, no `CreateAudioInterfaceWithProperties`
  (INF-declared interfaces instead), adapter common stored via the
  `PortClassDeviceContext::m_pCommon` slot (measured safe, §2).

---

## 4. Do not be misled by crash #2's `!analyze` output

`crash2-analysis.txt` says `MODULE_NAME: nvlddmkm`, bucket
`0xc2_99_nvlddmkm!unknown_function`, stack bottom
`nvlddmkm → KeInsertQueueDpc → HalpInterruptSendIpi → HalpApic1WriteIcr →
KiPageFault → KiBugCheckDispatch`.  That chain is a stale/garbled stack
artifact (a page fault "inside" the APIC write path is not a real sequence).
**nvlddmkm is not a lead.**  The solid facts are the trigger correlation in §1
and the bugcheck parameters.  Treat any future `!analyze` module blame with
this history in mind: the *verifier* run will produce a trustworthy stack.

---

## 5. Evidence inventory

```
_tools/crash.dmp, crash-analysis.txt        crash #1 (triage, zeroed stack)
_tools/crash2.dmp, crash2-analysis.txt      crash #2 (triage, garbage stack)
_tools/stdunk/                              extracted stdunk.obj + disasm (DDK CUnknown)
_tools/our-minwavert.disasm.txt, our-adapter.disasm.txt,
_tools/mw-symbols.txt, mw-reloc.txt, ad-symbols.txt, ad-reloc.txt   vtable/reloc proofs
_tools/portcls.disasm.txt                   PcAddAdapterDevice body (extension = 0x1A8)
_tools/sysvad/                              Microsoft reference implementation (fetched)
_tools/specs/                               AVDTP 1.3 / A2DP 1.3.2 PDFs + text (LOSC work)
driver/build/*.log                          every phase transcript (arm/verifier/observe/
                                            cleanup/gather2/recover/analyze)
driver/build/instrument-*.log               instrumentation phases
driver/build/m1-*.log                       test phases
```

Timeline anchors (System log): boot 06:42:29 → crash 06:44:13.811 → boot
06:44:39.  Later: observe crash 07:07:25 (minidump), boot-loop crash
07:10:26 (the 31.9 GB dump; uptime 16 s), second boot crash 07:11:42
(0-byte minidump), Safe Mode 07:16:34.

---

## 7. ROOT CAUSE — solved (evidence chain, 2026-10-16)

Assembled from the 31.9 GB boot-crash dump (`_tools\retest.dmp`, analyzed
into `retest-analysis.txt` + `retest-analysis2.txt`), the device-extension
memory dump, and PortCls disassembly:

1. **The failing start.**  Stack: `portcls!PnpStartDevice+0x173 → OUR
   StartDevice` returned a negative status → PnpStartDevice took its rollback
   branch (`+0x1e1 → call portcls!PnpStopDevice`), whose spilled status was
   `0xC000000D` (STATUS_INVALID_PARAMETER).  The FDO extension dump showed
   `m_pCommon` (ext+0x28) never set — the success path never ran — and
   **both** subdevice records present (PnpStopDevice's loop released both
   CPortWaveRT and CPortTopology).  So both `InstallSubdevice` calls had
   succeeded and the failure was the last fallible step,
   `PcRegisterPhysicalConnection`.
2. **Why it failed.**  Disassembly of `PcRegisterPhysicalConnection`
   (portcls RVA 0x60E54): for each unknown it runs
   `QI(unknown, &IID)` — the IID at RVA 0x25850 is
   `{B4C90A61-5791-11D0-86F9-00A0C911B544}`, the port-side family of
   `IID_IPort` ({B4C90A25}) / `IID_IPortTopology` ({B4C90A30}) — and it
   returns the QI's own failure status.  Our miniport does not implement
   that IID → QI failed → `0xC000000D`.  The same IID is what
   `PcRegisterSubdevice` QI-ed (successfully) on our **port** — and sysvad
   passes exactly the port unknown (`OutPortUnknown`,
   `port->QueryInterface(IID_IUnknown)`) into this call; we passed the
   miniport's.
3. **Why it crashed instead of merely failing.**  Verifier pool log:
   block `ffffbe8d24902fd0`, size `0x30`, was **allocated** by
   `EadA2dp+0x1058` (our `operator new`) called from
   `EadA2dp+0x909f` (StartDevice+0x5F — the `new CAdapterCommon`) and
   **freed** via `operator delete`, reached through our `Release` chain from
   `EadA2dp+0x929c` (StartDevice's failure path,
   `adapterCommon->Release()`).  That 1→0 drop was possible only because
   the creator's reference was never taken: stdunk's `CUnknown` constructor
   initializes `m_RefCount = 0` (disassembled: `and dword ptr [rcx+8],0`),
   so the single AddRef taken by `PcRegisterAdapterPowerManagement` was the
   only count on the object.
4. **The crash site.**  PortCls stores the registered power-management
   interface in the FDO extension at `+0x118` (read by
   `portcls!iPowerChangeState`; released at `PnpStopDevice+0x22a` with
   `mov rax,[rcx]; call [rax+0x10]`).  The object was already freed → with
   verifier's special pool the page was unmapped (0x50 page fault); without
   verifier the stale free surfaced as 0xC2/0x99.  The stop ran **inside**
   PnpStartDevice's rollback — "start fails → machine bugchecks" — at first
   install and at every boot (device start), hence the boot loop.
5. **Fixes (both in `driver/Adapter.cpp`, now applied).**
   - `InstallSubdevice`: hand out `port->QueryInterface(IID_IUnknown, …)`
     (was `miniport->…`), matching the sample pattern.
   - `StartDevice`: `adapterCommon->AddRef()` immediately after `new` — the
     creator's reference, mirroring sysvad's `(*Unknown)->AddRef()`.
   With these, a failing start leaves PortCls's own reference valid (the
   stop's release then frees it exactly once) and a succeeding start
   balances the extension stash / PnpHandler release as the samples do.

**Residual uncertainty:** the fixed build has **not** been run on hardware;
`{B4C90A61-…}` has no public name in this kit's portcls.h (it is the same
IID `PcRegisterSubdevice` already proved works on our port); pin IDs were
re-verified against Tables.h (wave bridge = OUT, topo wave-out = IN, both
BRIDGE).  The first live load must be instrumented and user-approved.

### Addendum 2026-10-23 — third bug (found via the start-failure probe)

The fixed build still failed, now at the wave install's final step.  A
temporary registry probe (`ProbeStep`/`ProbeStatus`/`ProbeQI*` written into
the service key by the driver) localised it: `port->QueryInterface(IID_IUnknown)`
returned `0xC000000D` while the **same** port answered `QI(IID_ISubdevice)`
with success (`ProbeQI1=0`).  Cause: **portcls.sys's kernel-mode
`IID_IUnknown` is `{00000000-0000-0000-0000-C00000000046}` (km/punknown.h —
one extra `00` before `c0`), not the COM-standard
`{00000000-0000-0000-C000-000000000046}`**; this build's link selected the
standard value from another kernel header, so the GUIDs never matched (the
portcls constant was read back byte-for-byte from the crash dump's symbols).
Fixes: hand the **port pointer itself** to `PcRegisterPhysicalConnection`
(its QI for `IID_ISubdevice` is proven) instead of QI-ing for IUnknown, and
make all four `NonDelegatingQueryInterface` implementations accept **both**
IUnknown values (PortCls may QI our objects with its own value).  Verified on
hardware with INF 0.1.0.2: service Running, BthA2dp stopped, render endpoint
enumerated — **M1 PASS**.
