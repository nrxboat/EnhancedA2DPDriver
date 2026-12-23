# HANDOFF — Enhanced A2DP Driver (EAD)

Written 2026-10-16; last updated **2026-12-23** (current code **0.1.0.114**, `origin/main` at `615d6a7`).
User-facing documentation is now the root `README.md`; developer architecture/milestones
are in `docs/DEVELOPMENT.md`.
Read this first, then `docs/portcls-skeleton-plan.md` and `docs/brb-l2cap-contract.md`.
Current gaps and improvement order: `docs/limitations-2026-12-20.md` (with AVRCP §9);
AVRCP design, verification and generic-device gaps: `docs/avrcp-review-2026-12-21.md`;
audio/ABR/queue history: `docs/audio-pump.md`; config app: `docs/config-app.md`.

---

## 1. What this project is, and the source rules

A **from-scratch Windows A2DP source driver**, built from public specifications and
public Microsoft libraries. The goal is to give Windows better Bluetooth audio
codecs than the in-box stack offers.

**Source rules — do not cross them:**

- Protocol constants, message layouts and codec tables come from public Bluetooth SIG
  specifications (A2DP 1.3.2/1.4 incl. SBC Annex B, AVDTP 1.3), Microsoft public
  documentation / WDK headers, and public Microsoft samples
  (`microsoft/Windows-driver-samples` / `sysvad`, MIT).
- LDAC uses the unmodified AOSP `libldac` (Apache-2.0) submodule.
- LHDC V5 uses the unmodified `WillyBilly06/LHDC-V5-Encoder` (Apache-2.0; KISS FFT BSD-3) submodule; capability layout cross-checked against PipeWire public headers (protocol facts only).
- **Do not copy code, tables, or constants from any third-party implementation.**
  Behavior/architecture notes are for interoperability only.

---

## 2. State at a glance

| Thing | Status |
|---|---|
| **Current state (2026-12-23, 0.1.0.115)** | ✅ `origin/main` pushed through `2099c52` (0.1.0.115; previous `eb08e20` 0.1.0.114); 0.1.0.113 added acceptor best-rate renegotiation for 96 kHz LDAC (verified W820NB codec=2 rate=96000 attempts=2 fps=749 fail=0; 192k→96k 2:1 retained). 0.1.0.114 removed host-side `Resyncs` from LDAC/LHDC ABR health checks (a single host hiccup while playing Bilibili at 96 kHz had downgraded HQ 990→SQ 660 despite healthy queue/send stats). 0.1.0.115 keeps LDAC ABR at HQ 990 above 48 kHz and defers all live LDAC quality changes to the next stream (user heard W820NB stay noisy at 96 kHz after a live eqmid/frame-size switch until headset power-cycle). Installed/running on dev machine: **0.1.0.115 test-signed** (`eada2dp.inf_amd64_12d4b7073ce8cead`, oem116), rebooted and verified 2026-12-23: W820NB 96 kHz `codec=2 rate=96000 kbps=990 ldacUse=0 fps=749 fail=0`, no noise during video playback (`resync=3` cumulative, send stats healthy); a temporary ABR config at 96 kHz also held `kbps=990 ldacUse=0` without restarting the stream, then restored user's saved HQ config. testsigning ON; `restore-machine.ps1` pending. Earlier: immediate codec-preference rebuild (0.109), async TX queue + safe ABR + link-stress warning (0.112), user-facing README; OPPO AVRCP media keys/volume confirmed by user 2026-12-23; AVRCP standard-conformance gaps in `docs/avrcp-review-2026-12-21.md` §9. |
| **Signing / release** | Test-signed only (`driver/sign-package.ps1`, self-signed `CN=EAD Test`). Production signing shelved; ARM64 removed from INF (x64-only); code license Apache-2.0 (`LICENSE`/`NOTICE`/`THIRD_PARTY_NOTICES.md`); no installer yet. |
| **Hardware verification** | W820NB: LDAC/SBC, power-cycle reconnect, AVRCP, long soak from 2026-12-21/22. OPPO Enco Free 4: LHDC V5 48/96/192 kHz, format switching, SBC 48 kHz, codec-switch renegotiation, ABR/TX queue (0.112), AVRCP media keys/volume (user confirmed 2026-12-23). Other headsets/Windows 10/ARM64: not tested. |
| Can we take the A2DP device node from in-box `BthA2dp`? | **YES — measured, not inferred** |
| Codec availability | Implemented: SBC (spec) ✅, LDAC (libldac Apache-2.0) ✅, LHDC V5 (Apache-2.0 + KISS FFT BSD-3) ✅. Not implemented: AAC-LC, aptX/aptX HD/aptX LL, LC3 (LE Audio). |
| LDAC encoder building on Windows | ✅ `ldacBT_enc.lib` |
| LHDC V5 encoder (2026-12-21) | ✅ kernel build/link + `/analyze` clean; user-mode `test/lhdc_test.c` (NO_MALLOC, 192 kHz cap, 48k/16 400k, 96k/24 1000k, 192k/24 1000k, mid-stream bitrate switch); AVDTP capability/SET_CONFIGURATION and 2-byte media packet byte-literal tests pass. **Hardware 2026-12-21 on OPPO Enco Free 4**: raw GET_CAPABILITIES/GET_ALL_CAPABILITIES bytes are `30 16 11 40 00` (advertises 44.1/48 kHz, 400 kbps max), but the sink accepts an extended SET_CONFIGURATION for 48/96/192 kHz at 1000 kbps; `0.1.0.36` tries the extended candidate first and falls back to the advertised candidate on rejection. Verified 48/96/192 kHz, 24-bit PCM, 1000 kbps: `codec=3`, `failed=0`, steady 199 frames/s, send avg ~270–280 µs after wake-up; 48/96/192 kHz sound normal (user confirmed); 0.1.0.40 AUTO starts at max negotiated bitrate with ABR step-down/step-up. Endpoint now advertises 16/24-bit x 44.1/48/96/192 kHz; LHDC context ~117 KB non-paged. Per-FDO control device: OPPO node is `\.\EadCtl1`/`\.\EadCtl2` (serial increments on restart), old W820NB node is `\.\EadCtl`. |
| Integer decimation / 192 kHz compatibility (0.1.0.41) | ✅ kernel build/link + `/analyze` clean; `test/resample_test.c` (16/24/32-bit boxcar, negative rounding, 32-bit extremes, in-place, factor 2..8) passes; existing AVDTP/LHDC/IOCTL tests pass. Negotiation picks a codec rate equal to or an integer divisor of the KS stream rate (`EadSelectLdacSf/LhdcSf/SbcSf`, LHDC extended candidate still tried first then advertised-compatible fallback); `AudioPump` decimates by factor 2..8 (`include/pcm_resample.h`), test tone generated at codec rate. **Hardware 2026-12-21**: OPPO SBC-only 192 kHz/24-bit stream → `codec=1 rate=48000 stream=192000/2/24 failed=0 fps=375 resyncs=1` (4:1, two SBC frames/packet); OPPO SBC 96 kHz/24-bit → `rate=48000 failed=0 fps=374` (2:1); OPPO LHDC 192 kHz/24-bit regression → `codec=3 rate=192000 kbps=1000 failed=0 fps=199`; W820NB LDAC 192 kHz/24-bit → `codec=2 rate=96000 kbps=990 stream=192000/2/24 failed=0 fps=750` (2:1). 1 kHz test tone audible normal (user confirmed) after fixing the temporary WASAPI player to feed 20 ms chunks at 192 kHz (480-frame chunks underran at 192 kHz). Note: W820NB connected after boot initially showed `codec=0 attempts` increasing / no sound; after rebooting with the headset powered on, it negotiated and streamed normally. |
| AVDTP protocol completeness (0.1.0.42) | ✅ `GET_ALL_CAPABILITIES` is used first in production with fallback to `GET_CAPABILITIES`; DELAY_REPORT payload parsed (SEID + big-endian 16-bit 0.1 ms delay) into `EAD_STATUS.SinkDelayTenthMs` (same 124-byte struct, old `Reserved`); app shows sink delay and resampling note, stale SBC 96/192 kHz warning removed; `avdtp_ldac_test` adds RECONFIGURE SBC/LDAC/LHDC byte-literal + DELAY_REPORT parse vectors (all pass). RECONFIGURE sends ACP SEID + Media Codec element only; pump reuses the new config via bumped ConfigSerial. **Hardware 2026-12-21**: OPPO LHDC 48→192 kHz switch within one session (`attempts` stayed 1, `codec=3 rate=192000 stream=192000/2/24 failed=0`), W820NB LDAC 48→96 kHz switch (`attempts` stayed 4, `codec=2 rate=96000 kbps=990 failed=0 fps=749`), OPPO SBC 48→192 kHz reused the same 48 kHz config (`attempts` stayed 2, `codec=1 rate=48000 stream=192000/2/24 failed=0 fps=374`). OPPO/W820NB sent no DELAY_REPORT during these runs (`sinkDelay0.1ms=0`). |
| AVRCP control + absolute volume (0.1.0.43–0.1.0.70) | ✅ **W820NB hardware verified 2026-12-21/22 (0.1.0.68) and OPPO Enco Free 4 verified by user 2026-12-23** (OPPO media keys + volume both directions work; only these two headsets tested) — Windows slider→headset volume follows and is responsive; headset media keys→Windows via VHF HID; headset volume buttons→Windows slider (`KSNODETYPE_VOLUME/MUTE` nodes + `volume_taper.h` + `KSEVENT_CONTROL_CHANGE` via `IPortEvents`); all three still work after stopping playback (~10 s idle). Route B1 simplified: 110e/110c resident stub FDOs keep in-box `AvrcpTransport` away (route A empirically failed: Problem 10 / no keys or volume); single PSM 0x17 channel prefers headset-initiated, falls back to outbound; same channel serves CT (GetCapabilities/RegisterNotification/SET_ABSOLUTE_VOLUME) and TG (PASSTHROUGH→VHF or in-driver ±2% volume step, RegisterNotification/GetPlayStatus/GetElementAttributes/SET_ABSOLUTE_VOLUME). **Root causes found by `-diag` `M2AvrcpTrace`:** W820NB speaks 3-octet AVCTP headers and silently drops 4-octet ones, so initial 4-byte CT GetCapabilities/RegisterNotification were ignored (fixed default 3-byte in 0.1.0.67); receive loop must drain all queued frames per wake (0.1.0.65); closing the A2DP stream after 2 s made the headset tear down AVCTP and stop sending buttons until audio resumed, so `EAD_STREAM_IDLE_CLOSE_MS` is now 300000 ms (5 min) in 0.1.0.68. Diagnostics: `AvrcpConnected/Volume/Rx/Tx/LastRx/LastTx/Incoming/ServerRegistered/LastKey`, `EndpointVolumeLevel`, `AvrcpNotifyCount/TopoPortEvents/VhfSubmits/VhfDrops` (EAD_STATUS 196 B). **Standard conformance/generic-device gaps (metadata/browsing/notifications/fragmentation/TL matching/dual-channel/mute/other opcodes) and full unimplemented list: `docs/avrcp-review-2026-12-21.md` §8–§9.** |
| LHDC Windows format switching + 44.1 kHz (0.1.0.69/0.1.0.70) | ✅ **OPPO Enco Free 4 hardware verified 2026-12-22** — switching Windows format (96/48/192/44.1 kHz, 16/24-bit) now sounds normal: any real codec config change closes the AVDTP stream and renegotiates with SET_CONFIGURATION instead of in-place RECONFIGURE (OPPO ACKs RECONFIGURE but kept decoding the old format → noise); format-change closes skip the 2 s retry back-off. Pump read-ahead is now `blockBytes/2 + frameBytes` (half a 10 ms notification block ahead), fixing the 44.1 kHz LHDC 5.44 ms frame falling behind the play cursor (`resync` ran every second before; now `fps=183`, `resync=1`, `fail=0`). Details in `docs/audio-pump.md` 0.1.0.69/70 section. |
| Link presence + unload/reload fix (0.1.0.71–0.1.0.83) | ✅ **W820NB hardware verified 2026-12-22** — (1) Connection state follows the real Bluetooth link: `CA2dpSession::PollLink` polls `BRB_ACL_GET_MODE` (1 s throttle, in idle and wait loops), `CAdapterCommon::SetLinkConnected` notifies `CMiniportTopology`, which exposes a Jack description (`KSPROPSETID_Jack` + `JACKDESC2_PRESENCE_DETECT_CAPABILITY`) with `IsConnected` and emits `KSEVENT_PINCAPS_JACKINFOCHANGE`; WinMM/AudioEndpointBuilder now marks the EAD endpoint unplugged/hidden when the headset powers off or disconnects. `EAD_STATUS` grew to 200 bytes (`LinkConnected`), config app rebuilt with the new struct (0 warnings). (2) `CAudioPump::PumpOnce` lead fix (0.1.0.71) and adapter/common lifetime/teardown work: adapter FDO registry so PnP cleanup only runs on real adapter FDOs; `StopVhf` before PortCls deletes the FDO; PortCls `PcDispatchIrp(REMOVE_DEVICE)` runs before `StopBluetooth` (pump/stream already stopped, no UAF); cleanup on `REMOVE_DEVICE` only (not `SURPRISE_REMOVAL`/`STOP_DEVICE`). (3) **Root cause of `0xC000038E STATUS_DRIVER_FAILED_PRIOR_UNLOAD` on Bluetooth off→on while a stream was active:** `CA2dpBthTransport::CancelPending()` set a sticky `m_CancelAll=TRUE`, so the `BRB_L2CA_CLOSE_CHANNEL` teardown BRBs submitted after `Stop()` were cancelled immediately; BTHPORT kept the L2CAP channel and its `ReferenceObject` (adapter FDO) reference, so the old DriverObject stayed alive and the next load failed. Fix 0.1.0.82/0.1.0.83: `CancelPendingOnce()` cancels only currently in-flight BRBs (session and AVRCP `Stop()` use it), plus `Stopping()` guards before OpenChannel fallback. Verified 0.1.0.83: exclusive LDAC 48 kHz playback active → radio off stops driver in ~1.7 s → radio on reloads cleanly (all 6 BTHENUM nodes OK, no Kernel-PnP 219, service Running) → reconnect and LDAC 48 kHz playback (`frames=1125`, `fail=0`, `fps=374`). Details in `docs/audio-pump.md` 0.1.0.71–0.1.0.83 and `docs/bth-transport.md`. |
| Sink-initiated A2DP + channel-reference unload fix (0.1.0.96–0.1.0.106) | ✅ **W820NB hardware verified 2026-12-23** — W820NB power-off→on root cause: headsets open the AVDTP L2CAP signalling channel (PSM 0x19) themselves after reconnect (and can open media themselves); EAD had only the outbound source path, so incoming A2DP was unanswered and wedged until radio reset. Added PSM 0x19 L2CAP server (`EnsureServer`/`ServerIndication` queue), `RunAcceptor` (DISCOVER/GET_CAPS/GET_ALL_CAPS/SET_CONFIG/GET_CONFIG/OPEN/START/SUSPEND/CLOSE/ABORT/DELAY_REPORT/SECURITY_CONTROL), local source SEPs SEID1 SBC/2 LDAC/3 LHDC with dynamic capabilities (current stream format or 48 kHz default, preferred codec order), SET_CONFIG validation, format-change fallback to initiator; clean-room AVDTP builders for DISCOVER/capability responses; `BthTransport` PSM register/unregister tracking, `RejectChannel`, `m_Peer` for accepted channels. Also fixed `0xC000038E` after active-stream radio off→on (FDO pointer-count tracing showed BTHPORT returned success on A2DP signalling `BRB_L2CA_CLOSE_CHANNEL` without releasing its `ReferenceObject`; A2DP L2CAP channels now use `WithIndications=FALSE` / no ReferenceObject with MTU/QoS still configured, listener withdrawn before channel close on stop, abnormal teardown skips AVDTP CLOSE/ABORT). **Verified 0.1.0.106:** W820 power-cycle → `attempts=2`, LDAC 48 kHz `stream=1 codec=2 rate=48000 pumpCfg=1 frames=3380 fail=0`, user confirmed sound; exclusive playtest `frames=1877 fail=0 fps=375`; active-stream radio off→on → service Stopped→Running, all 6 BTHENUM nodes OK, zero Event 219. OPPO powered off during session (not re-run). Details in `docs/audio-pump.md` 0.1.0.96–0.1.0.106 and `docs/bth-transport.md` |
| Device identity + multi-device app (0.1.0.38) | ✅ Windows endpoints renamed `扬声器 (EAD - <Bluetooth name>)` via PDO `IoSetDevicePropertyData(DEVPKEY_Device_FriendlyName)` (0.1.0.37 passed the FDO and bugchecked `0xCA PNP_DETECTED_FATAL_ERROR`; machine restored and fixed). `IOCTL_EAD_GET_INFO` (148-byte `EAD_DEVICE_INFO`) exposes name + BD_ADDR; app has a device selector and per-device `Devices[address]` settings, pushes only to the selected control device. LHDC AUTO reports actual mode/bitrate (`400 kbps（自动）`). Auto preferred codec treats LDAC and LHDC as one primary tier (picks by configured target bitrate, tries the other primary on reject) before SBC fallback. |
| Config persistence + tray/autostart (0.1.0.39) | ✅ driver saves per-BT-address config under `HKLM\SYSTEM\CurrentControlSet\Services\EadA2dp\Config_<addr>` and reloads it in `CAdapterCommon::Init`; verified after PnP restart of the OPPO node (config 3/1/2/0 survived). App: single-instance mutex, tray icon with message-only window, close hides to tray, `--minimized` startup, HKCU Run autostart toggle (tested write/delete + hidden startup + second instance exits). |
| SBC 2-frames-per-packet (0.1.0.30) | ✅ **PASSED on hardware 2026-12-20**: 48 kHz SBC at 375 single-frame packets/s showed BRB stalls (`M2SendMaxUs 8704`, avg 518 µs); two-frame packets (247 bytes, count 2, timestamp +256, `M2Frames 19500 / M2Sent 9749`) dropped SendMax to 217 µs / avg 101 µs, `M2Wakes 973`, `M2Failed 0`, and the user confirmed the occasional pops disappeared. `M2SbcFrames=1/2` diag override for A/B. |
| Stream-format status + script hardening (0.1.0.28/0.1.0.29) | ✅ **installed/verified enough**: endpoint formats stay 16/24-bit × 44.1/48/96 kHz (88.2 kHz was tried in 0.1.0.28 and removed — the EDIFIER W820NB does not advertise 88.2 in its LDAC mask, so it produced no matching codec / STATUS_NOT_SUPPORTED); `EAD_STATUS` reports `StreamRate/Channels/Bits` (desired KS format, used by the app for idle display and SBC-vs-96k / unsupported-rate hints); `run-m1-test.ps1` uses `pnputil /restart-device` (no persistent Disable-PnpDevice) and stops with reboot instructions when `setupapi.dev.log` shows `CR_REMOVE_VETOED` / reboot needed. `docs/audio-pump.md` 0.1.0.28/29 |
| LDAC ABR (0.1.0.27) | ✅ **PASSED on hardware 2026-12-20**: config `LdacEqmid=3` (app "自动（ABR）") accepted; at 48 kHz/24-bit LDAC started at HQ 990 kbps; `M2AbrForceBad=1` stepped down to SQ (660 kbps, mixed 2-frame-HQ/3-frame-SQ packets) and clearing it recovered to HQ 990 kbps with 0 failed sends. `CAudioPump::AbrTick` steps down on failed sends/resyncs/send>5 ms/avg>1.5 ms/fps<75%, steps up after 20 healthy seconds (2-window warmup); manual HQ/SQ/MQ and `M2LdacEqmid` override still work. App shows PCM input vs Bluetooth codec format separately and hints that SBC is 44.1/48 kHz only. Note: a pnputil driver update can be vetoed by query-remove (`CR_REMOVE_VETOED`) and requires a reboot to swap the running image. `docs/audio-pump.md` 0.1.0.27 |
| High-rate endpoint formats (0.1.0.25/0.1.0.26) | ✅ **PASSED on hardware 2026-12-20**: `Tables.h` advertises 16/24-bit × 44.1/48/96 kHz stereo; pump Start calls `CA2dpSession::SetStreamFormat` and negotiation matches the stream rate (LDAC uses the exact sampling mask bit, SBC only 44.1/48 with 24→16 conversion in the pump; format change closes and renegotiates the stream); LDAC S16/S24/S32, test tone/level format-aware, IOCTL status adds `BitsPerSample` (snapshot 72 B). 0.1.0.26 implements full `DataRangeIntersection` so Sound settings exposes 24-bit formats. Verified: 16-bit 96k LDAC 990 kbps; 24-bit 96k (`M2PumpStream 96000/2/24`, 990 kbps, 750 fs/s, 4 input frames/packet, 0 failed, 0 resyncs) and 24-bit 48k sound normal. `docs/audio-pump.md` |
| Config interface + app (0.1.0.24) | ✅ **PASSED on hardware 2026-12-20**: control device `\\.\EadCtl` (SDDL allows authenticated users read/write, no admin) with `IOCTL_EAD_GET_STATUS/GET_CONFIG/SET_CONFIG` (`include/ead_ioctl.h`, 48/124-byte structs; `test/ioctl_contract_test.c` checks sizes and CTL_CODE values); `DriverEntry` wraps PortCls create/cleanup/close/device-control dispatch and chains non-control devices back; session honours preferred codec (auto/SBC/LDAC), pump honours LDAC quality (live via `ldacBT_set_eqmid`) and test tone; pump publishes status snapshots under a spin lock. App: `app/EadConfig` (C# .NET 8 + WinUI 3 unpackaged self-contained, config persisted in `%LOCALAPPDATA%\EAD\config.json`); UI reworked 2026-12-20 to Fluent/Windows 11 guidance (Mica + custom title bar, card layout, status InfoBar, immediate apply, sound-settings link; Fluent transparent-background headphone+sound-wave app icon (size-specific 16/20/24 px variants) embedded in exe, window icon, title bar, desktop shortcut and taskbar (explicit AUMID `EnhancedA2dpDriver.Config` avoids Explorer stale-icon cache); app-only change, driver stays 0.1.0.30). `docs/config-app.md` |
| LDAC in the driver (M3) | ✅ **PASSED on hardware 2026-12-20 (0.1.0.23)**: `M2Codec 2`, 44100 Hz stereo, `M2LdacStatus 0`, `M2LdacBitrate 909` (HQ), `M2Frames 6237`/`M2Sent 3118`, `M2Failed 0`, 673-byte packets (RTP seq/ts +256, payload header 0x02, frame headers `AA 15 18`), user confirms normal sound. Vendored libldac compiled into the kernel (`LdacSupport.c` supplies malloc/calloc/free + CRT stubs; FP state saved around init/encode); AVDTP scans every idle audio SNK SEP, prefers LDAC (44.1 kHz stereo/dual) and falls back to SBC; media channel MTU 679. `docs/audio-pump.md` 0.1.0.23 |
| AVDTP signalling layer | ✅ written, compiles, byte-literal conformance-tested (§5 item 1 resolved) |
| SBC encoder | ✅ **written and round-trip verified 2026-10-24** — `src/sbc_encoder.c` + `src/sbc_tables.c`, six configs pass against an independently written spec decoder (`test/sbc_test.c`), SNR 46–70 dB, gain 1.0000, codec delay 9·M+1 samples. `docs/sbc-implementation.md` |
| A2DP media packetisation | ✅ **written and byte-literal tested 2026-10-24** — `src/a2dp_media.c`: RFC 3550 12-byte RTP header + Figure 4.3 payload header, one SBC frame per packet, fragmentation with equal-size fragments when the L2CAP MTU is tight (`test/a2dp_media_test.c`) |
| Bluetooth transport + AVDTP session (M2a) | ✅ **PASSED on hardware 2026-10-24** — `M2Stage=12` (streaming) with `M2Info0=1` (remote SEID) and `M2Info1=52` (bitpool, the sink's advertised maximum), while the session retried 131 times before the headset became reachable (the retry loop works). Path: QI profile interface → `IOCTL_INTERNAL_BTH_SUBMIT_BRB` → signalling channel → DISCOVER → GET_CAPABILITIES → SET_CONFIGURATION → OPEN → transport channel → START. 0.1.0.6 fixed the rejected open (`ConfigIn.Mtu` is Min/**Preferred**/Max and Preferred was zero → `0xC000000D`); it also retries the open with a minimal BRB as a bisect. `docs/bth-transport.md` records the finding |
| Full code review (2026-10-24) | ✅ **A1–A4, B7–B9, C10–C14 fixed; B5 deferred to the pump; B6 needs hardware** — findings in `docs/code-review-2026-10-24.md`, per-item fix report for external audit in `docs/fix-report-2026-10-24.md`, and the third-party re-audit with its 9 findings in `docs/fix-audit-2026-10-24.md`. Fixed a notification-list race (A1), a divide-by-zero reachable from a malformed WAVEFORMATEX (A2), AVDTP transaction-label matching (A3), BRB cancellation on teardown (A4), peer-command replies (B7), `/GS-` (B8), dead WPP INF values (B9); re-audit follow-ups: ABORT acknowledgements per §8.16.2 (F1), analyzer script repaired + every project file now passes `/analyze` warning-free (F2/F3/F6) |
| Version control | ✅ **git repo since 2026-10-24** — initial import + review fixes; `.gitignore` keeps local reference material (`_tools/`), build output and the test PFX out of history; vendored `libldac` is a pinned submodule |
| Audio pump (M2c) | ✅ **WORKS on hardware (0.1.0.19, 2026-12-20): AVDTP negotiation → 344 SBC frames/s → clean audio through the headset** (`M2Resyncs 0`, `M2LagMs 3`, `M2Wakes 975`, send 60 µs avg). The long crackle hunt, four stacked causes: (1) **SBC CRC-8** did not match A2DP Figure 12.2 (review R1, fixed 0.1.0.16 — sink rejected every frame); (2) **WaveRT notification timer** fired once per second instead of once per millisecond (R2, fixed 0.1.0.16); (3) **pump woke at the 15.6 ms system tick** so it sent 5-frame bursts with gaps (0.1.0.17 — high-resolution 1 ms EX_TIMER + position refresh); (4) **pump read the WaveRT block the engine was recycling**, then a resync set the read position at an unaligned byte offset (0.1.0.18 read half a notification block ahead; 0.1.0.19 rounds every `m_Encoded` to `nBlockAlign` and resyncs only when the play cursor nears the end of the encoder's block). Also fixed in 0.1.0.16: R4 pending-BRB bookkeeping (8-slot table). History: **integrated; first hardware run silent, cause found** — per-stream thread consumes the WaveRT cyclic buffer at the position the KS client sees, `sbc_encode_frame` (with `KeSaveFloatingPointState`) → `a2dp_media_pack_frame` → `SendMedia`. Instrumented counters showed the engine rendering **48 kHz** while AVDTP negotiated **44.1 kHz** (`M2PumpStatus 0xC0000001`, `M2PumpStream 0xBB800210`, `M2PumpConfig 0xAC440234`); the endpoint advertised 44.1–48 kHz and mono, so the engine was free to pick a rate the codec cannot carry. Fixed in 0.1.0.8 by advertising **44.1 kHz stereo only** (`driver/Tables.h`) to match the session's preference. `docs/audio-pump.md`; no resampler by design. R5 (stream lifecycle follows audio state) and the JOINT_STEREO default are in 0.1.0.20 (awaiting hardware confirmation) |
| Driver skeleton | ✅ **written and building** — `driver/*.cpp` + `build-driver.bat`; `EadA2dp.sys` links clean (0 warnings), Inf2Cat errors None |
| First live load (M1) | ✅ **PASSED 2026-10-23** — three bugs fixed: miniport→port unknown for `PcRegisterPhysicalConnection`; missing creator `AddRef` on `CAdapterCommon` (the four crashes); portcls's kernel `IID_IUnknown` ≠ COM-standard (fixed by handing out the port pointer + accepting both IUnknown values in our QIs).  Hardware: service **Running**, BthA2dp stopped, endpoint "扬声器 (Enhanced A2DP Driver…)" — `docs/crash-investigation.md` §7 addendum |
| BRB/L2CAP contract | ✅ documented in `docs/brb-l2cap-contract.md` |
| Build toolchain | ✅ WDK 10.0.26100 installed |
| Dev machine | ⚠️ **Currently test-signed, not restored** (2026-12-23): 0.1.0.115 running and verified, `testsigning ON`, `CN=EAD Test` trusted, EadConfig running, `EadCtl/EadCtl1` control devices present; restore with `driver/restore-machine.ps1` + reboot when done. (2026-10-16 restore note kept only as historical.) |

---

## 3. The architecture, in one paragraph

Windows creates a PnP device node for a paired headset's A2DP AudioSink service, with
compatible ID `BTHENUM\{0000110b-0000-1000-8000-00805f9b34fb}`. Microsoft's in-box
`BthA2dp.sys` binds it. **A third-party INF declaring that same ID wins the node** —
proven. Our replacement driver then owns the audio endpoint and the whole
AVDTP/L2CAP path. This binding mechanism follows Microsoft's published A2DP source INF
and Windows Bluetooth driver documentation.

---

## 4. Validated facts — do not re-derive these

**Binding (M1) — the load-bearing result of the whole project.**
A minimal WDM stub (`test/bindtest.sys`) declaring that ID in its INF model line
**fully replaced** the in-box driver. Final measured state:

```
Win32_SystemDriver:  BindTest Running/Started=True   BthA2dp Stopped/Started=False
device node:         Service=BindTest  DriverNodeStrongName=oem4.inf:...:BindTest_Install:1.0.0.0:...
                     ProblemCode=0
```

The `DriverVer` tie-break went our way as predicted: ours `10/13/2026` vs Microsoft's
`03/31/2024`. Also established: **PnP loads the driver with no KS filter registration at
all**, so the audio/KS layer can be added incrementally.

**AVDTP SBC wire format — settled and byte-verified (2026-10-16).** LOSC is the
length of everything after the LOSC octet (AVDTP 1.3 §8.20.2), so the SBC media
codec element is `07 06 00 00 <SF|CM> <BL|SB|AM> <min> <max>` — the Media Type|RFA
octet (0x00) and the Media Codec Type octet (0x00) are inside LOSC (Table 8.52,
A2DP 1.3.2 §4.3.2 Figure 4.1). AAC is `07 08 00 02 …`; vendor (LDAC) is
`07 0A 00 FF …`. The service category is a **full octet** (`0x07`), not a shifted
field. Verified against the spec text, sysvad (`CorrectLosc() = 6`), and the
disassembly of the in-box `BthA2dp.sys` (10.0.26100.9711, sha256 `c7ac7b6f…`,
three element-build sites). Guarded by the byte-literal vectors in
`test/avdtp_ldac_test.c` (34 checks, /W4 clean).

**Microsoft's in-box A2DP driver is not SBC-only.** `BthA2dp.sys` strings include
`BluetoothAacEnable`, `AacOutputBitrate`, `AacUse48kHz`, `AacNumberOfChannels`,
`eBluetoothAptxEnable`, `BluetoothAptXAdaptiveEnable`. **No LDAC at all.** So the real
gap is LDAC, which is exactly what the target headset (EDIFIER W820NB 双金标版) supports.

**Microsoft's `BthA2dp.sys` design**, recovered from imports and trace strings:
classic WDM + **raw KS** (`KsCreateFilterFactory`, no `portcls.sys`, no WDFLDR). Data
moves via a class `CPcmPin` with a **timer/DPC-driven pump** (`SetTimer`, `Timer DPC`,
`Pump`) walking KS leading-edge stream pointers — **not DMA**. Latency is tracked as
three deltas: `writtenMinusSubmittedInUs`, `submittedMinusCompletedInUs`,
`completedMinusPlayedOutInUs`, with a congestion backoff controller
(`BackoffIncrement/Decrement/Floor*`, `StabilityIncrement`, `L2capOverflow`). **This
buffering/clock-drift engineering is the real content of this product, not the codecs.**

**Registry/AVDTP contract:** `HKLM\SYSTEM\CurrentControlSet\Control\Bluetooth\Audio\A2dp\{Source,Sink}`
and `...\Audio\AVRCP\CT`. ETW provider `Microsoft-Windows-BTH-AudioClassDriver`.

**The sideband A2DP path is ruled out for this hardware.** Microsoft documents "Audio
Sideband A2DP Offload" (`a2dpsidebandaudio.h`, `sidebandaudio.h`) — it needs an audio
DSP plus a physical sideband bus (I2S/PCM/SLIMbus) to a controller supporting
`HCI_VS_MSFT_Avdtp_*`. Verified absent: `GUID_SIDEBANDAUDIO_A2DP_SUPPORT_INTERFACE` is
not present on this machine. **But `sysvad` implements that path in software and its
audio-endpoint half is our reference — see §6.**

---

## 5. Open items, in priority order

1. **✅ RESOLVED — LOSC, 2026-10-16.** It is **6**, settled from the spec: AVDTP 1.3
   §8.20.2 defines LOSC as "only the length of the service capability following this
   LOSC information element", and Table 8.52 places `Media Type | RFA` and
   `Media Codec Type` after the LOSC octet — both counted. SBC = 1 + 1 + 4 = 6
   (Microsoft's `CorrectLosc()` was right). Fixed in `src/avdtp.c`/`include/avdtp.h`,
   together with two more wire bugs the new byte-literal vectors immediately exposed:
   the service-category octet was written shifted (0x1C; it is a full octet, 0x07,
   Table 8.47) and the SBC field constants were 0..3 index codes where the spec wants
   single-bit masks (A2DP Figure 4.1 note). The first literal run failed on all of it;
   the current run is 34/34 green.
2. **✅ RESOLVED — driver skeleton written, 2026-10-16.** PortCls + WaveRT as
   decided: `driver/Adapter.cpp` (adapter common, power management, subdevice
   install, physical connection), `driver/MiniportWaveRT.cpp` (stream with
   software position, `IPortWaveRTStream` buffer allocation, ExTimer-driven
   notification as the hardware stand-in), `driver/MiniportTopology.cpp`,
   `driver/Tables.h`, `driver/guids.cpp`. `driver/build-driver.bat` links
   `EadA2dp.sys` (29696 bytes; imports exactly ntoskrnl + HAL + portcls);
   Inf2Cat passes.  The stream's mapped buffer and the notification path are
   the seams the pump attaches to.  **The first live load bugchecked the
   machine** (see §7 #10/#11 and `docs/crash-investigation.md`); the
   instrumented retest is armed and is the next deliberate step.
3. **Then the audio pump** — replaces the DMA/position source. Shape is already known
   (`CPcmPin`, above). Until AVDTP is wired, the pump can drain to nowhere; that is
   enough for an endpoint to appear, be selectable, and be opened by WASAPI.
4. **Then AVDTP + L2CAP/BRB** using `docs/brb-l2cap-contract.md`.
5. **Upgrade the harness from self-consistency to conformance.** See §7.

---

## 6. The reference implementation (this unblocks the skeleton)

`microsoft/Windows-driver-samples` → `audio/sysvad`, gated by `SYSVAD_A2DP_SIDEBAND`.
It contains a **complete A2DP headphone audio endpoint**:

```
sysvad/A2dpHpDevice.cpp/.h                  A2dpHpDevice : ISidebandDeviceCommon, CUnknown
sysvad/EndpointsCommon/a2dphpminwavert.cpp  the A2DP endpoint's WaveRT miniport
sysvad/EndpointsCommon/a2dphptopo.cpp/.h
sysvad/EndpointsCommon/a2dphpspeakertopo.cpp/.h
sysvad/EndpointsCommon/a2dphpminipairs.h    ENDPOINT_MINIPAIR declaration
sysvad/EndpointsCommon/a2dphpspeakerwavtable.h / ...toptable.h   KS descriptor tables
sysvad/EndpointsCommon/minwavert.cpp/.h  minwavertstream.cpp/.h  base WaveRT miniports
sysvad/EndpointsCommon/mintopo.cpp/.h
sysvad/EndpointsCommon/A2dpHpDeviceFormats.h
sysvad/ToneGenerator.cpp        how a hardware-less stream sources data
sysvad/BthhfpDevice.cpp, UsbHsDevice.cpp   same pattern, other transports
```

**Framework decision (revised three times; this is where it landed): PortCls + WaveRT,
modeled on `a2dphpminwavert.cpp`.** WaveRT gives zero-copy and lower latency. Its
position register can be software-maintained, which is what a hardware-less endpoint
needs.

---

## 7. Mistakes made in this session — read this before writing code

I was wrong **thirteen** times. Every one came from the same root cause: **reasoning from a
model, a method signature, or a memory of how something works, instead of checking
evidence.** Nine were caught by a test, a lookup, or the user; the last four only by the
hardware runs they broke. The list is here so it does not repeat.

| # | What I claimed | Reality | Caught by |
|---|---|---|---|
| 1 | LDAC can't be implemented — algorithm not public | Sony open-sourced it; `libldac`, Apache-2.0, in AOSP | user pushed back |
| 2 | Sideband A2DP offload is the supported path for this | It's a hardware offload needing a DSP + sideband bus | reading the doc I'd skimmed |
| 3 | `Service=BindTest` means we won and audio will break | It records the *assignment*, not the *running state*. Audio was fine | user: "音频好像还能用" |
| 4 | `Disable-PnpDevice` failure was harmless | The disable had **persisted**; the failed enable left the node disabled across reboots and broke the user's audio | measuring the node |
| 5 | A test-signed `.sys` is enough for `pnputil` | A signed **catalog** is also required, and `Inf2Cat.exe` is in `bin\<ver>\x86`, not x64 | pnputil rejecting it |
| 6 | PortCls assumes hardware DMA → use raw KS; then WaveRT needs hardware → use WaveCyclic | Microsoft's own A2DP endpoint is **PortCls + WaveRT** | reading `sysvad` (user told me to go look) |
| 7 | My SBC field order might be reversed vs Microsoft's | It matches — the Microsoft ABI allocates bitfields **LSB-first** | reading the header properly |
| 8 | The service category was a 6-bit field in bits 7-2, marked `[V]` without evidence | It is a full octet — `0x07` = Media Codec (AVDTP Table 8.47); sysvad writes `SvcCategory = 0x7` | the first byte-literal harness vector, immediately |
| 9 | `Service=EadA2dp`, `Problem=0`, endpoints named after our device — M1 passed | All three were assignments and renames: pnputil had left a **reboot-pending install (3010)**, the live device restart had failed, and BthA2dp was still running the hardware; the "our" endpoints were the old driver's, renamed because our INF renamed the *device* | `driverquery` + `sc query`: EadA2dp Stopped (1077 never started), BthA2dp Running |
| 10 | A freshly built, statically reviewed driver is safe to load on the live machine | It bugchecked **BAD_POOL_CALLER 0xC2/0x99** (invalid pool free) during the first live `StartDevice`; the triage minidump's stack was zeroed and the load-path audit (refcounts vs sysvad, vtable/adjustor wiring, GUIDs, `/analyze`) came back clean — the evidence died with the crash | the user's BSOD.  Instrument (Verifier + complete dump) **before** the next load attempt |
| 11 | Arm Driver Verifier and install the driver in the same session — verifier will cover the first load | `pnputil /add-driver /install` **restarts the device in the calling session**; crash #2 landed 15 ms after setupapi's `Restarting device` — long before verifier could exist. Instrumentation must be its own step *and* its own boot, with the trigger a deliberate later action | the setupapi/System timeline after crash #2 |
| 12 | The skeleton's subdevice plumbing followed the shapes I remembered rather than the documented conventions | Two convention bugs written into the skeleton: `InstallSubdevice` handed out the **miniport** unknown where PortCls resolves subdevices by QI-ing for a **port-side** IID (so `PcRegisterPhysicalConnection` returned 0xC000000D — the driver could never start), and `StartDevice` gave `CAdapterCommon` **no creator `AddRef`** although stdunk's `CUnknown` starts at refcount 0 (so the failure path freed an object PortCls still held → every crash, incl. the boot loop). The samples do both correctly (`OutPortUnknown`; `(*Unknown)->AddRef()`) | the boot-loop dump + verifier pool log, analyzed end-to-end |
| 13 | The kernel-mode `IID_IUnknown` is the COM-standard GUID | **km/punknown.h defines it as `{00000000-0000-0000-0000-C00000000046}`** (one extra `00` byte before `c0`) and portcls.sys compares against *that* value — a QI for the COM-standard IID is rejected with `0xC000000D`.  The install then failed at its last step; a registry step-probe (ProbeStep 0x205 vs ProbeQI1=0) localised it, and the portcls constant was read byte-for-byte from the dump | the probe build + the dump's `portcls!IID_IUnknown` bytes |

**Working rules that follow:**

- Check the reference implementation before designing. Method signatures state a
  contract, not an intent.
- When two implementations disagree, check for a mechanical reason (bitfield order, endianness)
  before concluding the other one is wrong.
- A device property describes configuration; the running state is separate. Verify
  state, don't infer it from a property. Corollary (cost another cycle on
  2026-10-16, §7 #9): when a driver install is **reboot-pending**, the assigned
  service and driver version update while the OLD driver keeps running — and if the
  new INF renamed the device, even the old driver's audio endpoints wear the new
  name. Gate every verdict on `driverquery` / `sc query` showing the new service
  **Running**.
- A resource created with a fallible partner (disable/enable, lock/unlock) needs the
  partner in a `finally`, or a failure silently leaves the bad state in place.
- **Instrumentation has an ordering, not just an existence.** For a load-time fault,
  the debugger must already be active (its own reboot) *before* the trigger action
  runs; anything armed in the same session as the trigger does not exist at fault
  time (§7 #11).
- **A self-consistent round-trip is not a conformance test.** The harness showed SBC
  "8/8 fields round-tripped" while *three* real wire-format bugs (the LOSC question, the
  shifted service-category octet, index codes where the spec wants single-bit masks) sat
  behind the green result. The moment the vectors asserted against byte literals from
  the spec and Microsoft's own artifacts, all three failed. Assert against byte
  literals, not against our own builder's output.

---

## 8. File map

```
EnhancedA2dpDriver/
  README.md                        user-facing overview, features, limitations, preview install
  HANDOFF.md                       this file (history + current state)
  docs/
    DEVELOPMENT.md                 developer architecture, build, signing path, milestones
    audio-pump.md                  pump, codecs, ABR, async TX queue and failure history
    bth-transport.md               BRB/L2CAP/AVDTP connection and channel lifetime
    brb-l2cap-contract.md          L2CAP/BRB contract from bthddi.h + A2DP BRB sequence
    config-app.md                  EadConfig app + control IOCTLs
    avrcp-review-2026-12-21.md     AVRCP design, verification, §9 conformance/unimplemented list
    limitations-2026-12-20.md      gaps and improvement order (updated with AVRCP §9)
    crash-investigation.md         crash runbook / historical investigation
    code-review-2026-*.md, fix-*.md, portcls-skeleton-plan.md, sbc-implementation.md
  driver/
    EadA2dp.h / EadA2dp.inf        shared header / BTHENUM binding + KS interfaces
    Tables.h                       KS descriptor tables (formats, ranges, pins)
    Adapter.h / Adapter.cpp        DriverEntry/PnP, CAdapterCommon, control IOCTL, volume bridge
    MiniportWaveRT.h / .cpp        WaveRT miniport/stream (software position, ExTimer)
    MiniportTopology.h / .cpp      topology miniport (volume/mute/jack nodes)
    BthTransport.h / .cpp          BRB/L2CAP transport, PSM server, cancel scopes
    A2dpSession.h / .cpp           AVDTP initiator + sink-initiated acceptor session
    AudioPump.h / .cpp             WaveRT pump, codecs, async TX queue, ABR
    AvrcpSession.h / .cpp          AVCTP/AVRCP CT+TG session
    VhfButtons.h / .cpp            VHF consumer HID media keys
    BthDiag.h / .cpp               -diag build registry diagnostics
    build-driver.bat / build-analyze.bat / sign-package.ps1
    run-m1-test.ps1 / m1-test.cmd / restore-machine.ps1 / instrument.ps1 / recover*.ps1
  app/EadConfig/                   WinUI 3 config app (C# .NET 8, self-contained)
  include/                         avdtp.h, avrcp.h, ead_ioctl.h, sbc.h, pcm_resample.h,
                                   a2dp_media.h, volume_taper.h
  src/                             avdtp.c, avrcp.c, sbc_encoder.c, sbc_tables.c, a2dp_media.c
  test/                            user-mode tests (sbc, a2dp_media, avdtp_ldac, avrcp,
                                   lhdc, resample, volume_taper, ioctl, acceptor, bindtest)
  third_party/libldac/             Sony libldac (Apache-2.0 submodule)
  third_party/lhdcv5/              LHDC V5 C99 encoder (Apache-2.0 + KISS FFT BSD-3 submodule)
  third_party/ldacBT/              legacy pinned submodule (build not used; see docs/limitations)
```

---

## 9. Known doc drift (fix when convenient)

- Root `README.md` is now the user-facing document; developer architecture/milestones are
  in `docs/DEVELOPMENT.md` (original README content kept).
- `driver/EadA2dp.inf` is x64-only now; ARM64 declarations were removed (ARM64 is out of
  scope for now). `driver/build-driver.bat` builds x64 only.
- Old review/limitations docs keep their original baseline dates (2026-10-24 / 2026-12-20);
  use `docs/audio-pump.md`, `docs/config-app.md`, `docs/avrcp-review-2026-12-21.md` and
  `docs/limitations-2026-12-20.md` notes for current 0.1.0.112 behavior.
- Code license is Apache-2.0 (`LICENSE` / `NOTICE` / `THIRD_PARTY_NOTICES.md`); LHDC
  (Savitech/HWA) and LDAC (Sony certification) commercial authorization still need evaluation.
- Local `main` is ahead of `origin/main`; commits are not yet pushed.
- The LDAC code is **encode-only**; there is no Apache-2.0 LDAC decoder, so
  encode→decode round-trip verification is not possible. Quality verification has to
  wait for real hardware.

---

## 10. Environment

- WDK **10.0.26100** installed via winget (`Microsoft.WindowsWDK.10.0.26100`).
  `bthddi.h`, `portcls.h`, `ntddk.h`, `ks.h` present. **`ks.h`/`ksmedia.h` live in
  `Include\10.0.26100.0\shared\`, NOT `km\`.**
- `Inf2Cat.exe` is in `bin\10.0.26100.0\x86\` — **not x64**.
- VS 2026 Community 18.10 at `C:\Program Files\Microsoft Visual Studio\18\Community`.
- Build with `cmd.exe //c <script>.bat` from Git Bash — `//c` because MSYS rewrites `/c`.
- No Bluetooth samples are installed locally; use the GitHub repo.

---

## 11. Device/test facts for the dev machine

- Target headset: **EDIFIER W820NB 双金标版** (supports LDAC). A2DP node instance:
  `BTHENUM\{0000110B-...}_LOCALMFG&0046\B&8B3D9EE&0&0CAEBDE190ED_C00000000`
- Its **HardwareId** is `BTHENUM\{0000110b-...}_LOCALMFG&0046`; the bare GUID is only a
  **CompatibleId**. Microsoft's own A2DP INF declares the bare GUID, and so must we.
- Testing a driver install requires **admin + a reboot** (`bcdedit /set testsigning on`),
  and test signing is a machine-wide security downgrade — always run the cleanup
  phase afterwards. Secure Boot, if enabled, blocks test signing.
- **The real driver has its own test flow** (2026-10-16): `driver\sign-package.ps1`
  (non-elevated: signs the .sys, regenerates the catalog over the signed image
  with Inf2Cat, signs the catalog; stage lands in `driver\build\stage`), then
  `driver\m1-test.cmd prepare|observe|cleanup|status` (a self-elevating launcher
    for `run-m1-test.ps1`; transcripts in `driver\build\m1-<phase>.log`).
    Crash-triage instrumentation: `driver\instrument.ps1` (`arm|verifier|disarm|status`;
    transcripts `driver\build\instrument-*.log`).
  - `prepare` trusts the test cert and enables test signing -> **reboot** ->
    `observe` installs via pnputil, re-enumerates the node, and reports three
    verdicts: node binding, driver service state, and whether the audio stack
    enumerated an EAD endpoint.
  - Expected while installed: the headset goes silent — the skeleton drains to
    nowhere by design.
  - `cleanup` removes the package, re-binds BthA2dp, untrusts the cert and
    turns test signing off -> reboot.
  - **Status 2026-10-16, end of session — instrumented retest ARMED; the
    runbook is `docs/crash-investigation.md` (read it first).** Two crashes
    so far, both BAD_POOL_CALLER `0xC2/0x99`, both within ~15 ms of the
    driver's first live load — the trigger is `pnputil /add-driver /install`,
    which **restarts the device in the calling session** (crash #2 hit 15 ms
    after setupapi's `Restarting device`).  Evidence: `_tools\crash.dmp` /
    `crash-analysis.txt` (crash #1, stack zeroed) and `_tools\crash2.dmp` /
    `crash2-analysis.txt` (crash #2, stack garbage — its `nvlddmkm` blame is
    an artifact, **not** a lead).  Ruled out, with artifacts: delete/thunk
    machinery, refcount discipline, GUIDs (8/8 vs portcls.h), PortCls
    extension size (0x1A8 measured from portcls.sys), `/analyze`.  Source
    hardened meanwhile (topology intersection NULL guard; the
    `IAdapterCommon` "sample-parity" change was reverted — not a WDK type in
    this kit; the staged package **is** this build).
  - **RESOLVED (2026-10-16, later in the day).**  The retest was armed and
    run; it bugchecked and then boot-looped — and the resulting 31.9 GB
    complete dump yielded the full root cause: two `driver/Adapter.cpp`
    convention bugs (the miniport's IUnknown passed where
    `PcRegisterPhysicalConnection` resolves a port-side IID; and no creator
    `AddRef` on `CAdapterCommon`, whose stdunk `CUnknown` starts at refcount
    0).  Both **fixed, rebuilt and re-signed**; `build\stage` holds the fixed
    build.  Machine recovered with `driver\recover-now.ps1` (Safe Mode:
    verifier `/reset`, package+service deleted, test signing off, dump config
    restored; the 31.9 GB dump copied to `_tools\retest.dmp`).  **Nothing of
    ours is installed; no instrumentation is active.**
  - **A hardware retest has NOT been attempted and is user-gated.**  If one
    is approved, re-arm from scratch (`instrument.ps1 -Phase arm` → reboot →
    `-Phase verifier` → reboot → `run-m1-test.ps1 -Phase observe`); never
    skip instrumentation, and never leave the machine on test signing +
    verifier.  Full evidence chain: `docs/crash-investigation.md` §7.
  - The old stub-driver flow (`test\bindtest.ps1`, `test\sign-bindtest.ps1`)
    remains for the M1 binding experiment it was written for.

## 12. Driver build facts (learned the hard way, 2026-10-16)

- This VS install has **no WDK integration** (`MSBuild\Microsoft\VC` has no
  WindowsKernelModeDriver props), so `driver/build-driver.bat` drives cl/link
  directly: `/kernel /GS- /GR- /W4` + `NTDDI_VERSION=0x0A00000C`
  (NTDDI_WIN10_NI) + the `km` and `shared` includes.  Zero warnings at /W4.
- **Never pass a bare `/NODEFAULTLIB`**: the km `ntoskrnl.lib` / `ks.lib` are
  umbrella archives whose real imports arrive through `/DEFAULTLIB` directives
  inside them; suppressing defaults breaks `KeQueryPerformanceCounter` and
  friends.  Exclude only the CRT by name (libcmt/libcpmt/msvcrt/…).
- `KeQueryPerformanceCounter` links from **`wdm.lib`** (HAL-backed), not from
  ntoskrnl.lib.
- `portcls.h` **declares** `IID_*` / `CLSID_Port*` without defining them — the
  driver carries `driver/guids.cpp` (values transcribed from portcls.h).
  `KSCATEGORY_*` / `KSNODETYPE_*` come from `ksguid.lib`; note
  `KSNODETYPE_HEADSET_SPEAKERS` is **not** in ksguid.lib, so the topology's
  line-out pin uses `KSNODETYPE_SPEAKER`.
- `stdunk.lib` provides only `operator delete(void*)`; deleting-destructors
  reference the **sized** `operator delete(void*, size_t)` — define that one
  only (defining both is LNK2005 against stdunk.lib).
- Link with `/DRIVER /SUBSYSTEM:NATIVE /ENTRY:DriverEntry` — the automatic
  driver entry selection did not pick DriverEntry on this toolchain.
- Inf2Cat's 22.9.7 checks DriverVer against **UTC**: built 2026-10-16 早晨 UTC+8
  = 2026-10-15 UTC, so `10/16/2026` fails as "postdated" while the UTC day has
  not caught up.  Keep the INF date at or below the current UTC day.
- `PCFILTER_DESCRIPTOR` / `PCPIN_DESCRIPTOR` are **structs** in this kit, not
  pointers (the `P*` naming is historical); `KSDATAFORMAT_WAVEFORMATEXTENSIBLE`'s
  WAVEFORMATEX lives at `.WaveFormatExt.Format`.
