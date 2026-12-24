# Audio pump — WaveRT render buffer to AVDTP media (M2c)

Status: **SBC works on hardware (0.1.0.19): AVDTP negotiation, 344 frames/s,
audio clean through the headset.**  The long crackle hunt (CRC 0.1.0.16, pacing
0.1.0.17, buffer read-ahead 0.1.0.18, sample alignment 0.1.0.19) is recorded in
the sections at the end.  **0.1.0.23 adds LDAC** (libldac in the kernel,
LDAC-first AVDTP negotiation with SBC fallback) — **verified on hardware
2026-12-20**: LDAC 44.1 kHz STEREO, 909 kbps HQ, 673-byte packets, audio
confirmed normal by the user.  **0.1.0.41 adds integer decimation** for
higher-rate KS streams (verified on hardware 2026-12-21: OPPO SBC 192 kHz
stream → 48 kHz 4:1, 96 kHz → 48 kHz 2:1; LHDC 192 kHz exact regression;
W820NB LDAC 192 kHz → 96 kHz 2:1, 990 kbps, `failed=0`; 1 kHz test tone
confirmed audible normal by the user).  **0.1.0.42** negotiates with
GET_ALL_CAPABILITIES (GET_CAPABILITIES fallback), reconfigures the open stream
in place with AVDTP RECONFIGURE when the KS format changes (same codec), and
parses sink DELAY_REPORT values into `EAD_STATUS.SinkDelayTenthMs`.

This is the last software piece between a WASAPI client and the headset: the
SBC codec and the media packetiser are now compiled **into the kernel driver**
and driven by a per-stream thread.

## Data path

```
WASAPI client
   writes PCM into the WaveRT cyclic buffer (mapped, cached)
        │
        ▼
CMiniportWaveRTStream position engine  ── QueryLinearPosition() ─┐
   (time-based; advances PlayOffset/WriteOffset)                  │
                                                                  ▼
                                                    CAudioPump thread (per stream)
                                                     wakes every 1 ms, and for every
                                                     whole SBC frame the position made
                                                     available:
   read frame (wrap-aware)
     → sbc_encode_frame       (KeSaveFloatingPointState around it)
     → a2dp_media_pack_frame  (RTP + Figure 4.3; 1 packet normally)
     → CA2dpSession::SendMedia (BRB_L2CA_ACL_TRANSFER, 200 ms)
        │
        ▼
   transport L2CAP channel → AVDTP → headset
```

## Decisions and limits (read before debugging silence)

- **The pump consumes the same clock the KS client sees.** It never reads ahead
  of `QueryLinearPosition()`, so the client's accounting and the encoded audio
  cannot drift. 1 ms polling keeps the latency of that coupling below one frame
  period (≈2.9 ms at 44.1 kHz, 16 blocks × 8 subbands).
- **Integer decimation, not a general resampler.** The endpoint advertises
  stereo 16/24-bit at 44.1/48/96/192 kHz (`driver/Tables.h`).  Negotiation
  picks a codec rate equal to the stream rate when possible, otherwise the
  highest advertised codec rate that divides the stream rate (e.g. 192 kHz
  stream → 96 kHz LDAC/LHDC or 48 kHz SBC; 96 kHz stream → 48 kHz SBC).  The
  pump averages each group of `factor` input frames (boxcar) before encoding;
  factors 2..8 are supported.  A stream rate that no advertised codec rate
  divides (for example 44.1 kHz into a 48 kHz-only sink) is refused and stays
  silent rather than sending nonsense.  The boxcar is deliberately simple: it
  has a sinc droop in the passband and modest alias rejection, but no
  floating point, no state across frames, and no latency.  Channels must
  match the negotiated configuration (stereo).
- **The position engine is time-based, not DMA-based.** If the client
  underruns, the pump still reads the buffer at the timeline rate and encodes
  whatever is there. There is no write pointer to detect an underrun; adding
  one is a refinement, not a correctness requirement for a software endpoint.
- **MTU is fixed at 672** (what the session requests). A sink that negotiates
  a smaller MTU than 672 would fail on frames larger than MTU−13; standard SBC
  configurations fit in one packet at 672.
- **One SBC configuration per stream.** The pump configures once, from
  `CA2dpSession::SbcConfiguration()`, and re-tries every 200 ms until the
  session is streaming. A mid-stream AVDTP reconfiguration is not handled yet.
- **RTP:** PT 96, arbitrary SSRC, Marker 0, one frame per packet. Sinks do not
  interpret PT/SSRC in A2DP.
- **Teardown cannot hang on a dead link:** `Stop()` gives the thread one
  second, then cancels the outstanding BRB through the session (the transport's
  `CancelPending`) and re-arms submission afterwards. The same cancellation is
  what A4 in `docs/code-review-2026-10-24.md` added for the control path.
- **Floating point in kernel:** the encoder is double-precision and every
  `sbc_encode_frame` call is wrapped in `KeSaveFloatingPointState` /
  `KeRestoreFloatingPointState`. A fixed-point port is the eventual end state;
  the floating-point version is the reference it must match.

## Integration points

| File | Role |
|---|---|
| `driver/AudioPump.{h,cpp}` | thread, ring consumption, encode, packet, send |
| `driver/MiniportWaveRT.{h,cpp}` | creates/starts/stops the pump; `QueryLinearPosition`; buffer hand-off |
| `driver/A2dpSession.{h,cpp}` | `SendMedia`, `CancelPendingIo`; the negotiated SBC config |
| `driver/Adapter.h` | `GetBluetoothSession`; miniport now holds a **strong** adapter-common reference (B5 in the review) |
| `driver/BthTransport.{h,cpp}` | `Send(..., timeout)`; `ClearCancelPending` |
| `src/sbc_*.c`, `src/a2dp_media.c` | compiled into the driver (kernel mode); also compiled in user mode by the test harnesses |

## Hardware test plan

1. Install the `-diag` package (INF 0.1.0.4) as in `docs/bth-transport.md`.
2. **Before playing anything**, read `M2Stage/M2Status`: this is still the
   signalling milestone (stage 12 = streaming). If it does not reach 12, the
   pump is not the problem — fix signalling first.
3. Then select the endpoint and play audio. Expected: audio in the headset.
   - silence, `M2Stage` 12: check the client's format (must be 44.1 kHz
     stereo, or exactly what was negotiated) — the pump logs the mismatch via
     DbgPrint.
   - audio starts then stutters: look at `M2Status`/`M2Info*` and the BRB
     timeouts in DbgPrint; this is the underrun/flush-timeout area, which the
     existing retest tooling can capture from the dump if it crashes.
4. **Watch for a crash the way M1 taught us:** the pump adds two threads (pump
   + session) and kernel floating point; if the machine bugchecks, keep the
   dump — `docs/crash-investigation.md` is the runbook.

## Instrumentation for a silent stream (0.1.0.7 `-diag`)

Signalling reached streaming (`M2Stage=12`) on the first hardware run but no
audio was heard.  The pump now records why it is (or is not) producing
packets, readable from the service key:

| Value | Meaning |
|---|---|
| `M2PumpStart` | status of the pump thread creation |
| `M2PumpStatus` | `0` = encoder configured; anything else is the reason it is not |
| `M2PumpStream` | client stream format: `rate<<16 | channels<<8 | bits` |
| `M2PumpConfig` | negotiated SBC: `rate<<16 | channels<<8 | bitpool` |
| `M2Frames` / `M2Sent` / `M2Failed` | encoded frames, packets accepted by the port, failed sends (snapshot at the first frame, every ~100 frames, and on stop) |

How to read a silent test:

- `M2PumpStatus = 0xC00000BB` (`STATUS_NOT_SUPPORTED`) → the negotiated SBC
  configuration could not be mapped (capability masks not single-bit).
- `M2PumpStatus = 0xC0000001` (`STATUS_UNSUCCESSFUL`) → **stream format is
  incompatible with the negotiated codec** (rate not equal to and not an
  integer multiple of the codec rate, channel mismatch, or unsupported bit
  depth); compare `M2PumpStream` with `M2PumpConfig`.  For example a 44.1 kHz
  stream into a sink that only advertises 48 kHz cannot be matched by integer
  decimation.
- `M2PumpStatus = 0xC00000A3` (`STATUS_DEVICE_NOT_READY`) → the pump is alive
  but the session was not streaming at the last check (renegotiation in
  progress); it retries every 200 ms.
- `M2PumpStatus = 0` but `M2Frames = 0` → the encoder is ready and the stream
  is running, but the play position never advanced: audio is not reaching this
  endpoint (wrong device selected, or the KS stream is paused).
- `M2Frames > 0`, `M2Sent = 0`, `M2Failed > 0` → packets are built but the
  port rejects the transfer; `M2Sent` should follow `M2Frames` (one packet per
  frame at these bitrates).

### Bisect 0.1.0.9: plain stereo + PCM level

The sink plays only faint crackle, so either it rejects every frame or the
pump is encoding silence.  Two changes isolate that:

- the SBC configuration now prefers **plain STEREO** over joint stereo, which
  removes the join/RFA bits from the frame header (the remaining candidate for
  a CRC-coverage difference; a stereo frame's CRC covers only the two fixed
  header octets and the scale factors);
- `M2Level` is the **maximum mean-absolute PCM** the encoder has seen since the
  stream entered RUN.  `0` means the pump is encoding silence - a buffer or
  position problem, not a codec problem.  A few hundred to a few thousand is
  normal program material.

Reading a silent test with this build:

| Observation | Conclusion |
|---|---|
| `M2Level = 0` | the pump reads zeros from the cyclic buffer (client not writing, or the play position/engine write pointer disagree) |
| `M2Level > 0`, audio now audible | joint-stereo framing (join bits / their CRC coverage) was the fault |
| `M2Level > 0`, still silent | two non-silent stereo frames per packet are being rejected by the sink: next candidates are the CRC convention and the SBC payload semantics |

### Packet capture (0.1.0.11) and the offline checker

The pump writes the first two media packets it hands to the port, verbatim, to
`M2Packet` / `M2Packet2` (REG_BINARY), together with the negotiated SBC masks
in `M2Caps`.  `test/sbc_packet_check.c` (built by `build-packet-check.bat`)
parses such a packet from the outside:

```
build\sbc_packet_check.exe packet.bin [M2Caps-hex]
```

It prints the RTP header, the Figure 4.3 media header, every SBC frame-header
field, the frame length recomputed per Appendix B 12.9, the CRC recomputed over
the covered bits, and all scale-factor indices with their table values.

Validated against a synthetic packet produced by the user-mode encoder
(44.1 kHz stereo, 16 blocks, 8 subbands, bitpool 52): frame length 116 bytes
matches the formula, CRC matches, and a 440 Hz tone lands in the lowest subband
with a large scale factor (0xD) while the upper subbands stay small — i.e. the
encoder itself is producing sane, specification-shaped frames.  The packet from
the real device is the next thing to check with this tool.

### Test tone (0.1.0.13, diag builds only)

With `M2TestTone = 1` (DWORD) in the service key, the pump ignores the cyclic
buffer and encodes a 1 kHz square wave (44 samples per period, amplitude 8000)
instead.  `M2ToneMode` records whether the mode was active for the current RUN.
This separates the three failure families in one listen:

- a clear 1 kHz buzz -> stream, codec and sink path all work; the earlier
  silence was content/buffer-related;
- nothing but faint crackle -> the sink rejects the frames themselves (codec
  convention), independent of the audio source;
- nothing at all -> the media packets are not reaching the sink's decoder.

Set it before starting playback (the flag is read when the stream enters RUN):

```powershell
New-ItemProperty -Path 'HKLM:\SYSTEM\CurrentControlSet\Services\EadA2dp' `
    -Name M2TestTone -Value 1 -PropertyType DWord -Force
```

Set it back to 0 to restore normal operation.

## 0.1.0.14: what the tone test settled, and the transport instrumentation

The tone ran on hardware: `M2ToneMode = 1`, `M2Level = 8000`,
`M2NonSilent == M2Frames == 10532`, `M2Sent == M2Frames`, `M2Failed = 0`, and
the captured packet decodes as a 116-byte frame whose scale factors
(`D C B A 9 A A A` on both channels) are exactly a 1 kHz square's harmonic
spread.  The user still heard only faint crackle, i.e. the tone did not change
the *character* of what the headset produces.  That is the third branch above,
narrowed: the sink is not decoding the content we send.

Before spending a hardware cycle on transport instrumentation, every layer of
the bitstream was re-checked against the rendered specification pages
(`_tools/specs/page55.png`, `p56`-`p59`, `p62`-`p67`), not against the text
extraction:

| Item | Spec | Ours |
|---|---|---|
| scale factor values | 12.6.2 `pow(2, sf+1)` (6 dB steps) | `2, 4, ... 65536` |
| loudness offsets | Tables 12.21/12.22 | transcribed identically |
| bitneed / allocation | 12.6.3.1/2 pseudocode incl. the `-5` case | line for line |
| sample order | Table 12.14 `blk -> ch -> sb` | same |
| scale-factor order | Table 12.13 `ch -> sb` | same |
| CRC coverage | 12.6.1.1 header minus sync/CRC, plus SFs | same |
| RTP + media header | AVDTP 7.2.1 / A2DP 4.3 | same |

So the frames are specification-shaped in every field a sink can validate
(header, length, CRC, allocation, packing).  What remains is either delivery or
a sink-side policy we cannot see, and the 0.1.0.14 build measures delivery.

### New diag values

| Value | Meaning |
|---|---|
| `M2SigHandle` / `M2MediaHandle` | the two L2CAP handles. AVDTP identifies the transport channel only by establishment order (AVDTP 1.3 §5.4), so **equal handles would mean media packets are being parsed as AVDTP** |
| `M2SigVariant` / `M2MediaVariant` | 1 = configured open (MTU asked), 2 = minimal fallback |
| `M2RxCount` / `M2RxSignal` / `M2RxType` | messages the sink sent on the signalling channel while streaming. `RxType 1` (general reject) with `RxSignal 0` is the signature of RTP bytes arriving on the *signalling* channel |
| `M2Rate` | frames encoded in the last second. The stream needs **344** at 44.1 kHz; much more starves the sink's buffer, much less floods it |
| `M2LagMs` | worst distance between the stream position and the encoder (accumulated latency) |
| `M2Resyncs` | backlog drops, each audible |
| `M2SendMaxUs` / `M2SendAvgUs` | worst/mean time a `BRB_L2CA_ACL_TRANSFER` took to be accepted. A send longer than a frame period (2.9 ms) is the transport starving the sink |

### New knobs (read at negotiation / RUN start)

| Value | Effect |
|---|---|
| `M2PumpOff = 1` | consume the stream, send nothing. **The decisive experiment for "is the crackle ours"** |
| `M2ZeroAudio = 1` | valid frame (header, scale factors, CRC) with every audio bit cleared. **This is not silence**: a cleared sample reconstructs to `-scalefactor` (12.6.4), so a sink that decodes the frame plays a loud buzz. A loud buzz means the sink decodes our frames; an unchanged faint crackle means it rejects them. See `code-review-2026-12-20.md`, R3 |
| `M2BadCrc = 1` | one flipped CRC bit: if the sink mutes, it validates the CRC |
| `M2PlainStereo = 1` | prefer plain STEREO over JOINT_STEREO (default is joint; needs renegotiation: power-cycle the headset) |
| `M2Bitpool = n` | force the bitpool (clamped to the sink's range, byte-aligned) |

`M2TestTone` still applies and combines with all three.

```powershell
$k = 'HKLM:\SYSTEM\CurrentControlSet\Services\EadA2dp'
New-ItemProperty -Path $k -Name M2PumpOff -Value 1 -PropertyType DWord -Force
Remove-ItemProperty -Path $k -Name M2PumpOff      # back to streaming
```

## 2026-12-20: the crackle is the frame CRC (review finding, not yet fixed)

A review with an independent decoder settled the question the 0.1.0.14 and
0.1.0.15 work was circling. **The sink rejects every frame because the SBC
CRC-8 is computed with a textbook circuit instead of the one in A2DP
Figure 12.2**: the specification XORs the data bit with `b7` *before* feeding
the result to T0 and the T4/T3/T2 taps; `sbc_crc8_bit()` in `src/sbc_encoder.c`
feeds the pure `b7` to the taps and ORs the data bit in at T0. The two agree
for zero bits and differ for one bits, so every frame fails the check.

The evidence is in `docs/code-review-2026-12-20.md` (R1): the decoder in
ffmpeg rejects the captured frame `build/tone1.bin`, accepts it once its CRC
byte is `0x94` instead of our `0x3B`, and the circuit of Figure 12.2 produces
`0x94` there and the right value on two other frames as well. With the CRC
corrected the frame decodes to the 1 kHz square, so nothing else in it is
wrong. That the headset drops the frames for this reason is an inference from
the independent decoder's behaviour; the hardware retest after the fix is the
confirmation.

Two consequences for this document:

- **The 0.1.0.15 discriminators (`M2ZeroAudio`, `M2BadCrc`) are superseded.**
  They were designed to find out whether the sink validates the CRC; that
  question is now answered, so there is no need to spend a hardware cycle on
  them.
- The table in the 0.1.0.14 section checked the CRC's *coverage*, which is
  correct. The *circuit* was not re-read against the figure until 2026-12-20.

The same review found a second defect that the tone test could not show:
`kEadTimerTickHns` in `driver/MiniportWaveRT.cpp` is one second, although
the comment says one millisecond, so the notification timer signals the audio
engine at most once per second. Buffer-sourced audio will stutter until that
constant is fixed (R2).

### Fixed in 0.1.0.16

- **R1 (all three copies):** `sbc_crc8_bit()` in `src/sbc_encoder.c`,
  `test_crc_bit()` in `test/sbc_test.c` and `crc_bit()` in
  `test/sbc_packet_check.c` now compute the Figure 12.2 circuit
  (`fb = (crc >> 7) ^ bit; crc = (crc << 1) ^ (fb ? 0x1D : 0)`).  The
  regression vectors above are asserted by `test/sbc_test.c` (including the
  two hardware frames and the `01 -> 0xA6` distinguisher); regenerating the
  synthetic packet and running `sbc_packet_check` now reports
  `crc: field=0xFE computed=0xFE OK`, and the previously captured
  `build/tone1.bin` reports `field=0x3B computed=0x94 MISMATCH` (as expected —
  it was sent with the old CRC).
- **R2:** `kEadTimerTickHns` is now `(ULONGLONG)kEadHnsPerMs` (10,000 ×
  100 ns = 1 ms), matching the comment and the timer callback's design.
- **R4:** `CA2dpBthTransport` tracks pending BRBs in a small fixed table
  (`EAD_MAX_PENDING_BRBS` = 8) instead of one slot, so a teardown
  `CancelPending()` cancels the session's and the pump's in-flight IRPs alike.
- **R3/R6:** documentation corrected (`M2ZeroAudio` is a loud buzz, not
  silence; README, `sbc.h`, `sbc_encoder.c` comments now describe the code as
  it is).
- **R5** (stream lifecycle follows audio state instead of reconnecting on a
  timer) is a design change left for after the hardware retest.

Verified on the build: `sbc_test` (vectors + six round-trips), `a2dp_media_test`,
`avdtp_ldac_test`, `build-driver.bat` and `build-driver.bat -diag` clean,
`build-analyze.bat` zero warnings in project files.

### 0.1.0.17: first audio — tone clean, music crackles from bursty delivery

The 0.1.0.16 hardware run confirmed the CRC fix: the captured frame decodes with
ffmpeg (`crc: field=0x26 computed=0x26 OK`), the 1 kHz test tone is a clean
buzz, and music plays.  The encoder itself was checked against ffmpeg with a
real excerpt (resampled 44.1 kHz stereo, our encoder at bp52, ffmpeg decode):
48.4 dB SNR after the 73-sample codec delay — the bitstream and the codec are
fine.

What remains is a steady crackle under music.  The 0.1.0.16 diag fired the
suspect:

| Value | Measured | Meaning |
|---|---|---|
| `M2LagMs` | **19** | the pump trails the play position by ~19 ms |
| `M2SendAvgUs` / `M2SendMaxUs` | 872 / 6034 | one BRB send can block for 6 ms |
| `M2Resyncs` | 3 in ~10 s | whole-buffer backlog drops (each one audible) |

19 ms is not a coincidence: it is the 15.6 ms system timer tick.  The pump
thread waited on `KeWaitForSingleObject` with a 1 ms timeout, which Windows
rounds up to the system tick unless a high-resolution timer is active for that
wait.  So the pump woke every ~15.6 ms, encoded the ~5 frames that had piled up,
sent them as a burst, and slept again.  The headset gets 5 packets in ~5 ms,
then nothing for ~10 ms; on top of that, a lag near or above the engine's own
buffer means the engine can recycle bytes the pump has not yet encoded.

0.1.0.17 fixes the pacing:

- `CAudioPump` owns a `EX_TIMER_HIGH_RESOLUTION` timer (`ExAllocateTimer` +
  `ExSetTimer` with a 1 ms period) whose callback signals a synchronization
  event; the pump waits on `KeWaitForMultipleObjects({stop, wake})` instead of
  a rounding timeout.
- `PumpOnce()` re-reads `QueryLinearPosition()` after each `EncodeOne()` so a
  slow send does not leave the rest of the backlog for the next tick (bounded to
  8 frames per call; the existing `available > m_BufferSize` check resyncs).
- New diag: `M2Wakes` (pump wake-ups/s — should be ~1000 now, ~64 before),
  `M2BufBytes` and `M2NotifMs` (the WaveRT buffer the audio engine asked for,
  recorded in `AllocateBufferWithNotification`).

### 0.1.0.18: the crackle is the pump reading the block the engine is recycling

0.1.0.17 fixed the pacing (measured: `M2Wakes 979`, `M2LagMs 4`, `M2Resyncs 0`,
send 137/61 µs, `M2Rate 344`) but the crackle stayed — and it only appears when
audio is playing.  The test tone is generated in the pump (never read from the
WaveRT buffer) and was always clean, so the remaining suspect is the buffer
read itself.

WaveRT buffer the engine asked for: `M2BufBytes 3528` = 20 ms, `M2NotifMs 10`
(two notifications per buffer).  The audio engine writes one 10 ms block per
notification into the block the play cursor has just left: at the notification
at play = 10 ms it overwrites the block that held audio [0, 10 ms).  The pump
read at the play position minus its lag (0-4 ms), i.e. **inside the block being
overwritten right then** — every packet carried a slice of the wrong audio.
That is steady, audio-dependent crackle, and it also explains why the
tone (no buffer read) never showed it.

0.1.0.18 reads **half a buffer ahead** of the play position
(`CAudioPump::PumpOnce`, `lead = m_BufferSize / 2`): the read position then
sits in the block written one buffer revolution ago, with half a buffer of
time before it is recycled.  Resync is now "encoder behind the play cursor"
(`m_Encoded < play`), which is exactly the condition under which the bytes are
no longer trustworthy.  `M2LagMs` measures the distance to the read frontier
(play + lead), so a few ms is normal.

### 0.1.0.19: sample alignment on resync (the "TV snow" alternation)

The 0.1.0.18 hardware run showed two different failure textures: *sometimes
normal audio, sometimes dense static like TV snow*, plus a small crackle on the
Windows volume ding, and seeking made it flip.  `M2Resyncs = 10` in 1521
frames (plus a 10 ms send stall, `M2SendMaxUs 9965`).

The cause is a bug in the 0.1.0.18 resync itself: it set `m_Encoded = play +
lead`, and `play` is a time-derived byte count, almost never a multiple of
`nBlockAlign` (4).  After a resync the 16-bit stereo samples were shifted by
1-3 bytes; a 1- or 3-byte shift decodes as dense static, a 2-byte shift as
swapped channels, and only the 1-in-4 aligned case sounds normal — exactly the
"normal / snow" flip.  Resyncs also became frequent because "on the play
cursor" left no room for a 10 ms send stall.

0.1.0.19:

- every assignment to `m_Encoded` (reset, resync, `M2PumpOff`) is rounded down
  to a multiple of `nBlockAlign`;
- the read-ahead is now half a **notification block**
  (`blockBytes = rate * notifMs / 1000` = 1764 bytes) instead of half the
  buffer, and the resync test is block-based: a block is only recycled when the
  play cursor reaches its end, so the encoder may lag within the current block;
  resync fires only when the play cursor is within 128 bytes of the end of the
  encoder's block.

**Hardware result (0.1.0.19):** `M2Resyncs 0`, `M2LagMs 3`, `M2Rate 344`,
`M2Wakes 975`, send 108/60 µs, `M2Failed 0`; user reports the audio is clean,
including after seeking and the Windows volume-change sound.  The captured
packets are intact (`crc field == computed`, seq/ts consecutive).

### 0.1.0.20: R5 stream lifecycle + JOINT_STEREO default

With audio proven, the two remaining review items are addressed:

- **R5 (stream lifetime follows audio).** The session thread no longer
  negotiates on a 2 s retry loop while nothing is playing.  The pump tells the
  session when its KS stream enters/leaves RUN (`CAudioPump::Start/Stop` →
  `CA2dpSession::SetAudioActive`).  `CA2dpSession::Run` blocks in
  `WaitForAudio()` (50 ms poll, stop-interruptible) until a stream is wanted;
  `RunOnce`'s idle loop closes the stream (CLOSE) after
  `EAD_STREAM_IDLE_CLOSE_MS` of silence, so a short pause keeps the
  stream and resume is immediate, while a stopped player releases the sink
  instead of leaving an idle stream open (and a sink that closes an idle
  stream is not immediately re-opened).  A link drop mid-play is still retried
  after the 2 s back-off for as long as audio is wanted.
  **0.1.0.68:** `EAD_STREAM_IDLE_CLOSE_MS` was raised from 2000 to 300000 ms
  (5 min) because closing the A2DP stream makes W820NB tear down AVCTP and stop
  sending headset button/volume events to Windows until audio starts again;
  keeping the stream open lets playback/volume keys work after stopping the
  player.  The sink may still close an idle stream itself at any time.
- **JOINT_STEREO is the default channel mode again** (the bring-up bisect
  that preferred plain STEREO is over; `M2PlainStereo = 1` is the diag A/B
  switch the other way).  At 44.1 kHz / 16 blocks / 8 subbands / bitpool 52
  that is the classic 328 kb/s point, 117-byte frames (join/RFA bits included
  in the CRC coverage, verified by the round-trip test and ffmpeg).

Consequence for the test flow: `M2Stage = 12` no longer appears as soon as
the driver loads — the AVDTP channels open on the first play and close 2 s
after the last one.

**Hardware result (0.1.0.20):** joint stereo is active (`M2Caps 0x02030310`,
130-byte packets = 12 RTP + 1 media header + 117-byte SBC frame; CRC field ==
computed, ffmpeg decodes).  R5 works: attempt 1 ended by the idle close
(`M2EndStage 13`, `M2EndInfo1 0`) and attempt 2 reopened and streamed.  Two
artefacts were visible in the diag only:

- `M2EndStatus 0xC00000B5` (STATUS_IO_TIMEOUT) on the idle close: the `status`
  variable still held the last `ReceiveMessage` timeout when the idle-close
  branch broke out.  It is a deliberate close, now recorded as
  STATUS_SUCCESS.
- `M2Failed 76` right after the resume: the pump kept encoding during the ~0.2 s
  renegotiation (the encoder stays configured across an idle close) and each
  `SendMedia` was refused (`!m_Streaming`).  The pump now skips frames while the
  session is not streaming (same path as `M2PumpOff`, without encoding), and
  `WaitForAudio` waits on an event set by `SetAudioActive` instead of polling
  every 50 ms, so the renegotiation starts immediately.
- `M2Resyncs 26` over 158 s: the pump thread was delayed past the half-block
  read-ahead margin occasionally (in the diag build the once-per-100-frames
  registry writes are the likely source; they are now folded into one
  registry write per second).  A resync no longer jumps to the front of the
  read-ahead window — it resumes at the start of the next notification block
  (already written, a full block from being recycled), so the skipped audio is
  at most the tail of the lost block instead of a full 5 ms.

### 0.1.0.22: sample alignment in the "really behind" resync branch

The 0.1.0.21 hardware run showed TV-static noise at the first start of playback
that went away after stopping and restarting.  Cause: the only resync path that
skipped to the read frontier did so without rounding to `nBlockAlign`
(`resume = frontier`, and `frontier = play + lead` where `play` is a time-derived
byte count).  That branch is taken exactly at the first start: the encoder is
only configured once the AVDTP stream is up, by which time the play cursor has
already moved ~0.2 s ahead of the stored position, so the jump-to-front resync
runs and leaves `m_Encoded` misaligned by 1-3 bytes.  After a stop the stream is
reset (`m_Encoded > frontier` branch, which is aligned) so the next start was
clean.  Fixed by aligning the frontier in that branch too.

### 0.1.0.23: LDAC (libldac in the kernel; LDAC-first negotiation)

The target headset supports LDAC (Sony, 909 kbps at 44.1 kHz HQ).  The encoder
is Sony's Apache-2.0 `libldac`, already vendored at `third_party/libldac`
(version 2.0.2.6).  What 0.1.0.23 adds:

**AVDTP (`avdtp.h/.c`, `A2dpSession`).**

- LDAC vendor capability parsing and building: Vendor ID `2D 01 00 00`
  (Sony 0x012D little-endian), Codec ID `AA 00` (0x00AA), two value octets
  (`sampling frequency` bitmask b5..b0, `channel mode` bitmask b2..b0); Media
  Codec element `07 0A 00 FF 2D 01 00 00 AA 00 <sf> <cm>`.  Byte-literal tests
  for both parse and SET_CONFIGURATION body (`test/avdtp_ldac_test.c` [3]/[5b]).
- DISCOVER may list several sink SEPs (usually one per codec).  `Negotiate`
  now runs GET_CAPABILITIES on every idle audio SNK SEID and keeps the best
  LDAC candidate (44.1 kHz, STEREO preferred, DUAL accepted) plus the SBC
  candidate; only formats the fixed 44.1 kHz stereo endpoint can carry are
  considered.  SET_CONFIGURATION tries LDAC first and falls back to SBC if the
  sink rejects it.  `M2ForceSbc=1` skips LDAC for an A/B test.
- LDAC media transport channel requests MTU 679 (Sony's documented minimum,
  `EAD_L2CAP_MTU_LDAC`, 2-DH5 target); SBC keeps 672.
- `CA2dpSession::ConfigSerial()` increments on every accepted
  SET_CONFIGURATION; the pump compares it with the value it configured against
  and re-initialises its encoder when a stream is renegotiated with a
  different codec/configuration.

**libldac in kernel mode (`driver/LdacSupport.c`, `build-driver.bat`).**

- The vendored sources are compiled unchanged with kernel flags, the existing
  `test/shims/unistd.h`, `test/msvc_compat.h`, and two suppressed
  double->float constant warnings (C4305/C4244) from the library itself.
- `LdacSupport.c` supplies what libldac expects from the C library:
  `malloc/calloc/free` on `ExAllocatePool2(POOL_FLAG_NON_PAGED, tag 'lD2A')`,
  plus no-op `_errno` / `_invalid_parameter_noinfo` for the unreachable bounds
  branches of the UCRT inline `memcpy_s` expansion.  `sqrt/fabs/abs/_fltused`
  come from the `libcntpr.lib` already on the link line.
- The encoder is floating point; `KeSaveFloatingPointState` wraps
  `ldacBT_init_handle_encode` and every `ldacBT_encode` call.  The 679-byte
  MTU makes libldac batch two 330-byte HQ frames into one 660-byte stream
  (returned on every second 128-sample input frame).

**Media packet (`a2dp_media_pack_ldac`, `AudioPump`).**

- A2DP 1.3.2 §4.7 leaves the vendor payload format to the vendor.  LDAC's
  media packet is `RTP header (12) | media payload header (1: F/S/L | frame
  count) | LDAC transport frames`; libldac emits the transport-frame sequence
  including each frame's 3-octet header (first octet 0xAA sync).  For two HQ
  frames the payload header is 0x02 and the packet is 12 + 1 + 660 = **673
  bytes**, inside the 679-byte MTU.  RTP timestamp advances by
  `frame_num × 128` samples (256 per packet at 44.1 kHz).
- The pump's common PCM read / level / 512-byte frame logic is unchanged; for
  LDAC `EncodeOne` calls `EncodeLdac`, which feeds 128 samples/channel to
  `ldacBT_encode` and sends a packet whenever `stream_sz > 0` (every ~5.8 ms).
  `M2Frames` counts 128-sample input frames (~344/s), `M2Sent` counts packets
  (~172/s).  The SBC path, including the `M2ZeroAudio`/`M2BadCrc` experiments,
  is untouched.
- Diagnostics: `M2Codec` (0 none / 1 SBC / 2 LDAC), `M2CodecHz`, `M2CodecInfo`;
  `M2LdacStatus`, `M2LdacBitrate`, `M2LdacEq`; knob `M2LdacEqmid` (0 HQ,
  1 SQ, 2 MQ, default HQ); `M2Packet` capture now holds up to 1200 bytes, and
  the captured-packet `M2Caps` field carries `0x4C44xxxx` for LDAC.
- User-mode checks: `avdtp_ldac_test` runs the vendor capability parse/lookup,
  the 16-byte SET_CONFIGURATION literal, and an end-to-end layout test that
  feeds libldac two 128-sample frames and verifies the 673-byte packet
  (payload header 0x02, frame sync 0xAA at offsets 0 and 330 in the stream,
  RTP seq/ts).  `a2dp_media_test` checks `a2dp_media_pack_ldac` boundaries and
  state advance.

### 0.1.0.24: 控制设备 IOCTL + 配置应用

为配置应用增加普通用户可访问的控制接口（`include/ead_ioctl.h`）：

- 独立控制设备 `\Device\EadCtl` / `\\.\EadCtl`，SDDL 允许
  Authenticated Users 读写（无需管理员）；PnP remove 时注销并删除。
- `DriverEntry` 保存 PortCls 的 create/cleanup/close/device-control 分发并包一层：
  只处理控制设备，其余全部链回 PortCls（`docs/config-app.md`）。
- `IOCTL_EAD_GET_STATUS` / `GET_CONFIG` / `SET_CONFIG`：首选编码器、
  LDAC 质量、测试音可配置；状态含会话协商结果、编码器/泵统计、配置状态。
- 会话按 `PreferredCodec` 过滤候选（自动/仅 SBC/仅 LDAC），`M2ForceSbc` 仍可覆盖；
  泵按 `LdacEqmid` 初始化 LDAC，并在流中每秒检查配置、用 `ldacBT_set_eqmid()`
  实时切换；测试音配置项在 `EncodeOne` 每帧检查，实时生效。
- 泵通过 `CAdapterCommon::PublishPumpSnapshot` 在自旋锁下发布状态副本，IOCTL
  不直接访问泵对象；`CA2dpSession::ConfigSerial` 机制保持不变。
- 用户态契约测试 `test/ioctl_contract_test.c` 校验结构大小（48/124/68）和
  CTL_CODE 数值（`0x00226000` / `0x0022E004` / `0x00226008`）。
- 配置应用 `app/EadConfig`：C# / .NET 8 / WinUI 3 unpackaged self-contained，
  显示状态与统计，提供编码器偏好、LDAC 质量（HQ/SQ/MQ）与 1 kHz 测试音开关；
  配置保存于 `%LOCALAPPDATA%\EAD\config.json`，连接驱动后自动下发。
  详见 `docs/config-app.md`。

### 0.1.0.25 / 0.1.0.26: high-rate endpoint formats (16/24-bit × 44.1/48/96 kHz)

- `driver/Tables.h` advertises stereo PCM at 44.1 / 48 / 96 kHz, 16 and 24 bit
  (six KSDATAFORMAT_WAVEFORMATEXTENSIBLE entries and six exact KSDATARANGE_AUDIO
  ranges; 24-bit is packed 3 bytes/sample, nBlockAlign 6).
- `CA2dpSession::SetStreamFormat(rate, channels, bits)` (called by
  `CAudioPump::Start` before `SetAudioActive(TRUE)`) tells the session the
  actual KS stream format.  `Negotiate` matches the requested rate exactly:
  LDAC uses the matching sampling-frequency bit (44.1/48/88.2/96 kHz, S16/S24)
  and SBC is only considered for 44.1/48 kHz (the pump converts 24-bit PCM to
  16-bit when SBC is selected).  If the stream format changes under an
  established stream, the idle loop closes the stream and renegotiates.
- `CAudioPump` accepts 16/24/32-bit PCM: `m_Pcm` enlarged to 1 KB (768 bytes
  for 128 samples/ch stereo 24-bit), LDAC format is chosen from the stream
  depth (S16/S24/S32), level meter/test tone are format-aware (test tone period
  is 1 ms; 24-bit samples are ±8000<<8), and SBC input is converted from
  24/32-bit to 16-bit into `m_Pcm16`.
- IOCTL status adds `BitsPerSample` (snapshot 68 -> 72 bytes, STATUS stays
  124 bytes); the app shows the live PCM rate/channels/bit depth and notes
  that SBC needs a 44.1/48 kHz Windows format.
- RTP timing: at 88.2/96 kHz an LDAC frame is 256 samples/ch (two 128-sample
  input calls) and the timestamp advances by `frame_num × 256`; 96 kHz HQ is
  990 kbps with the same 673-byte two-frame packets.
- **0.1.0.26 fix**: `MiniportWaveRT::DataRangeIntersection` previously copied
  sysvad's 16-bit shortcut (channel check, then `STATUS_NOT_IMPLEMENTED`), so
  PortCls's fallback only exposed the 16-bit ranges and Windows offered no
  24-bit choice (verified with an `IAudioClient::IsFormatSupported` probe:
  24/32-bit returned `AUDCLNT_E_UNSUPPORTED_FORMAT`).  It now intersects the
  client and pin `KSDATARANGE_AUDIO` bits/rate/channels and returns the
  highest-quality matching exact entry from `Tables.h` as a
  `KSDATAFORMAT_WAVEFORMATEXTENSIBLE`.  Sound settings now lists 24-bit
  44100/48000/96000 Hz.
- **Hardware result (0.1.0.25/0.1.0.26, 2026-12-20):** 16-bit 96000 Hz LDAC HQ
  played cleanly (`M2PumpStream 96000/2/16`, 990 kbps, 750 input frames/s,
  5909 packets for 23636 frames, 0 failed); 24-bit 96000 Hz on 0.1.0.26
  (`M2PumpStream 96000/2/24`, `M2CodecHz 96000`, `M2LdacBitrate 990`,
  `M2Frames 17921` / `M2Sent 4480` = four 128-sample inputs per two-256-sample
  LDAC frame packet, `M2Resyncs 0`, `M2Failed 0`, `M2BufBytes 11520` = 20 ms
  at 576 kB/s) — user confirms sound is normal at both 96000 and 48000 Hz
  24-bit.

### 0.1.0.27: LDAC ABR (automatic bitrate / quality fallback)

A fourth LDAC quality choice `EAD_LDAC_EQ_ABR = 3` (app combo "自动（ABR）")
starts the encoder at HQ and evaluates the last one-second pump window in
`CAudioPump::AbrTick()`:

- **Unhealthy** (any of): one or more failed sends, one or more backlog resyncs,
  a send taking > 5 ms, mean send > 1.5 ms, or input frames/s below 75% of the
  stream rate (`rate / 128`).  On trouble the quality steps down one level
  (HQ → SQ → MQ, `ldacBT_set_eqmid`, live at a packet boundary).
- **Healthy**: after 20 consecutive healthy seconds the quality steps back up
  one level (MQ → SQ → HQ).  The first two windows after (re)configuration are
  ignored so start-up resyncs do not trigger a downgrade.
- The configured mode is reported as `LdacEqmidConfig = 3`; `LdacEqmidInUse`
  reports the actual 0/1/2 in use; the app shows e.g.
  `SQ（标准音质）（ABR 自动）`.  `M2LdacBitrate`/`M2LdacEq` diag values follow
  the live level via `EadDiagLdac`.
- Switching the app back to a manual HQ/SQ/MQ level disables ABR immediately
  and applies that fixed level; the `-diag` `M2LdacEqmid` knob still overrides
  the app config when set.  `-diag` builds also accept `M2AbrForceBad=1`,
  which forces every ABR health window to report trouble so the downgrade
  path (HQ→SQ→MQ, and recovery after clearing it) can be exercised on
  hardware.
- The pump status/bitrate are computed from the configured sample rate
  (`% 48000 == 0` → 990/660/330 kbps, else 909/606/303 kbps).

Also clarified in the app: `SBC` is 16-bit-only and limited to 44.1/48 kHz, so
selecting "仅 SBC" while Windows output is 96000 Hz produces no stream (app
shows a hint when applying "仅 SBC"; use LDAC or a 44.1/48 kHz Windows format).

### 0.1.0.30: SBC two frames per media packet (fix 48 kHz SBC pops)

At 48 kHz/24-bit SBC, one frame per 130-byte packet meant 375 BRB sends/s.
Hardware diagnostics showed the transport occasionally blocking 5-8.7 ms on
a send (`M2SendMaxUs 8704`, avg 518 µs), the pump falling behind the play
cursor, and `M2Resyncs` climbing (~1/s) — audible as occasional pops.  LDAC
at the same 48 kHz/24-bit format sends 673-byte packets at 187.5/s and had 0
resyncs, so packet count (not payload rate) was the problem.

`CAudioPump` now packs **two complete SBC frames into one media packet**
(A2DP 1.3.2 Figure 4.2(a): RTP header + Figure 4.3 header with frame count 2
+ both frames, no fragmentation), halving the send rate to 187.5/s at 48 kHz
(172/s at 44.1 kHz).  `a2dp_media_pack_sbc_frames()` advances the RTP
timestamp by `frame_count × samples_per_frame` (256 per packet) and the
pump buffers the first frame in `m_SbcJoin` until the second arrives; packets
are 247 bytes at bitpool 52 (2×117+13).  `-diag` knob `M2SbcFrames=1/2`
forces single/double frames for A/B comparison (0 = default two when it fits
in the MTU).  The single-frame/fragmentation path remains for SBC frame
lengths that cannot pair in the MTU.

**Hardware result (0.1.0.30, 2026-12-20):** 48 kHz/24-bit SBC now sends
247-byte two-frame packets (`M2Frames 19500 / M2Sent 9749`); `M2SendMaxUs`
dropped from 8704 to **217 µs** and `M2SendAvgUs` from 518 to **101 µs**,
`M2Wakes 973`, `M2LagMs 3`, `M2Failed 0`; the user confirmed the occasional
pops disappeared during testing.  `M2Resyncs 12` is cumulative across the
four stream open/close cycles of that test session (pump object persists).

### 0.1.0.28 / 0.1.0.29: stream-format status + safer update script

- 0.1.0.28 briefly advertised 16/24-bit at **88.2 kHz**, but the target
  EDIFIER W820NB does not set the 88.2 kHz bit in its LDAC capability (its
  mask covers 44.1/48/96 kHz only), so selecting 88.2 in Windows left the
  session with no matching codec (`M2Stage 7`, `M2Status 0xC00000BB` =
  STATUS_NOT_SUPPORTED; SBC cannot carry 88.2 either).  **0.1.0.29 removes the
  88.2 kHz formats/ranges again**; the session/pump's 88.2 handling remains
  harmless for any sink that advertises it.
- `EAD_STATUS` adds three fields by reusing Reserved slots (size stays 124):
  `StreamRate`, `StreamChannels`, `StreamBits` — the KS stream format the
  pump told the session about (`CA2dpSession::StreamRate()/...`).  They are
  reported even before negotiation succeeds, so the app can show the actual
  Windows PCM format in the idle state and explain a format/codec mismatch
  (e.g. "仅 SBC" with a 96000 Hz Windows format: stream cannot be established;
  change Windows format to 44.1/48 kHz or use LDAC).
- `driver/run-m1-test.ps1`: `observe` no longer calls `Disable-PnpDevice`
  (persistent disabled flag risk) — it detects a reboot-pending driver update
  from `setupapi.dev.log` / exit 3010 and stops with instructions to reboot,
  otherwise restarts the device with `pnputil /restart-device`; if the node is
  already disabled it retries `Enable-PnpDevice`.  This addresses the two
  field issues seen during 0.1.0.27: a vetoed live swap (`CR_REMOVE_VETOED`,
  new package reported by properties while old kernel code still ran) and a
  node left in Problem 22 after a restart.

**Hardware result (0.1.0.27, 2026-12-20):** after completing the pending
driver update (the pnputil install had been vetoed by a device query-remove,
so a reboot was needed to swap 0.1.0.26 → 0.1.0.27), the control interface
accepted `eqmid=3` (ABR; `GET_CONFIG` showed `preferred=0 eqmid=3`).  At
48000 Hz/24-bit LDAC the stream ran at HQ 990 kbps (`eqUse=0`, 0 failed).
Setting `M2AbrForceBad=1` for a few seconds stepped ABR down to SQ
(`M2LdacEq 1`, 660 kbps; status readback during the transition showed
`M2Frames 82868 / M2Sent 28934`, the mixed 2-frame-HQ / 3-frame-SQ packet
ratio); after clearing it to 0 the pump recovered to HQ 990 kbps
(`eqUse=0`, 0 failed, 1 startup resync) with no audio interruption.

**Hardware result (0.1.0.24, 2026-12-20):** control device works without admin
(`ioctl_contract_test --live` opened `\\.\EadCtl`, defaults read);
the WinUI app applied SQ live during an LDAC stream (`M2LdacEq 1`,
`M2LdacBitrate 606`, `M2PumpConfig 0xAC440201`, `M2Failed 0`, rate 344,
lag 3 ms); user confirmed SQ sound, test tone switch, SBC switch + auto
fallback to LDAC, and config persistence across app restarts.

**Hardware result (0.1.0.23, 2026-12-20):** the EDIFIER W820NB negotiated
LDAC directly (`M2Codec 2`, `M2CodecHz 44100`, `M2CodecInfo 0x2001` = 44100 |
stereo, `M2LdacStatus 0`, `M2LdacBitrate 909`, `M2LdacEq 0`), both L2CAP
channels configured (variants 1/1, MTU 679), pump `M2Frames 6237` /
`M2Sent 3118` (exactly two input frames per packet), `M2Failed 0`,
`M2Rate 344`, `M2LagMs 4`, `M2Resyncs 2` (start-up), send max/avg 725/288 µs,
`M2Wakes 975`.  Captured `hw1.bin`/`hw2.bin` are 673 bytes each, `M2Caps
0x4C442001`: RTP seq `0x110→0x111`, timestamp `0x11000→0x11100` (+256),
payload header `0x02`, both LDAC frame headers `AA 15 18` (sync 0xAA,
44.1 kHz, stereo, frame length 330).  No messages from the sink during
streaming.  User verdict: **sound is normal.**  Windows' "16-bit, 44100 Hz"
in Settings is the endpoint PCM/shared-mode format (`driver/Tables.h`), not
the Bluetooth codec: the driver encodes that PCM into LDAC at 909 kbps.

### LHDC V5 (2026-12-21, 0.1.0.31 -> 0.1.0.36): vendor codec, 5 ms frames, 2-byte payload header

- **Encoder**: `third_party/lhdcv5` (`WillyBilly06/LHDC-V5-Encoder` @ `3f9d198`,
  Apache-2.0, KISS FFT BSD-3 in `lhdcv5_fft.c`), compiled unmodified into the
  kernel with `LHDCV5_NO_MALLOC=1` and `LHDCV5_MAX_SAMPLE_RATE=192000`.  The
  context (~117 KB at the 192 kHz cap) is allocated from non-paged pool per pump
  configuration (8-byte aligned) and freed on reconfiguration/stop/destructor.
  `KeSaveFloatingPointState` wraps context setup/init, encode, bitrate changes
  and the last-bitrate query.
- **AVDTP**: vendor ID `0x0000053A` (`3A 05 00 00`), codec ID `0x4C35`
  (`35 4C`), five value octets: sampling mask (`0x20/0x10/0x04/0x01`),
  bitrate/depth (`bits7:6` min 64/160/256/400k, `bits5:4` max
  1000/400/500/900k, `bits2:0` depth 0x02=24-bit / 0x04=16-bit),
  frame/version `0x11` (5 ms + version 1), features `0x40` (LL 10 ms
  interval), reserved 0.  LOSC = 13; SET_CONFIGURATION body is 19 octets.
  Automatic order is LDAC → LHDC V5 → SBC; the negotiated bit depth picks
  24-bit when the sink offers it and the stream is 24/32-bit, otherwise
  16-bit (conversion happens in the pump).  LL selects a 10 ms encoder
  interval, otherwise 20 ms.
- **Capability quirk / extended candidate (0.1.0.36)**: OPPO Enco Free 4
  returns `30 16 11 40 00` for the LHDC capability in both GET_CAPABILITIES
  and GET_ALL_CAPABILITIES (advertised: 44.1/48 kHz, max 400 kbps, depth
  16/24, LL), yet accepts SET_CONFIGURATION for 48/96/192 kHz at 1000 kbps.
  `EadBuildLhdcCandidate(Extended=TRUE)` therefore builds an optimistic
  candidate at the requested rate with max bitrate 1000 kbps (keeping the
  sink's minimum and chosen depth); `Negotiate` tries it first and falls back
  to the strictly advertised candidate on RESPONSE_REJECT (STATUS_NOT_SUPPORTED).
  Other sinks that advertise 96/192 kHz or 1000 kbps normally get the same
  config; a strict sink that rejects the extended range falls back safely.
- **Media**: RTP header (12) + 2-byte LHDC payload header (`byte0`:
  latency bits 1:0 = 0 | frame_count bits 7:2; `byte1`: per-packet media
  sequence number) + complete encoder frame sequence.  Encoder MTU is
  `L2CAP MTU 672 - 14 = 658`; RTP timestamp advances
  `frame_count × samples_per_frame` (240 at 44.1/48 kHz, 480 at 96 kHz,
  960 at 192 kHz).  Endpoint formats now include 16/24-bit at 192 kHz;
  pump buffers are sized for 960 samples/ch (m_Pcm 7680 B, m_LhdcPcm 5760 B).
- **Pump**: one 5 ms PCM frame per `EncodeOne` call (S16/S24 packed
  conversion from the stream's 16/24/32-bit PCM); `EncodeLhdc` batches
  frames in the encoder and sends one media packet when `written > 0`.
  Fixed quality modes 400/500/900/1000 kbps (clamped to the negotiated
  min/max bitrate range) or AUTO; AUTO starts at the highest negotiated
  bitrate and `AbrLhdcTick` steps down on the same health criteria as LDAC
  ABR, stepping back up after 20 healthy seconds.  `RefreshLhdcQuality`
  applies manual changes once per second via `lhdcv5_enc_set_bitrate_index`.
  Status reports
  `EncoderCodec = 3` (`EAD_CODEC_ID_LHDC`), `LhdcQualityInUse` (the actual
  mode even when configured AUTO), and the current target bitrate in
  `BitrateKbps`.
- **Verification**: kernel release/-diag build and `/analyze` clean; user-mode
  `test/lhdc_test.c` (static context, 48k/16 400k, 96k/24 1000k,
  192k/24 1000k, mid-stream bitrate switch, 192 kHz cap), AVDTP LHDC
  capability/SET_CONFIGURATION byte literals (`test/avdtp_ldac_test.c`), and
  LHDC media packet byte literals (`test/a2dp_media_test.c`) pass.
  **Hardware 2026-12-21 (OPPO Enco Free 4, 0.1.0.36):** 48/96/192 kHz,
  24-bit PCM input, 1000 kbps, `codec=3`, `failed=0`, steady 199 frames/s,
  send avg ~270–280 µs after wake-up; 48/96/192 kHz sound normal (user confirmed).  Note: with two paired A2DP nodes the first adapter
  owns `\.\EadCtl` and later ones `\.\EadCtl<N>`; the app enumerates all and
  prefers the streaming device.

### 0.1.0.69 / 0.1.0.70: Windows format switching on OPPO LHDC + 44.1 kHz pump fix

**Symptoms (2026-12-22):** changing the Windows output format of OPPO Enco
Free 4 away from 24-bit/96 kHz produced noise unrelated to the audio
(44.1 kHz eventually returned but with periodic noise; 48 kHz initially wrong
pitch then recovered; 192 kHz stayed noisy).  Fixed LHDC qualities
400/500/900/1000 at 192 kHz all sounded normal, so bitrate/ABR was not the
cause.

- **In-place AVDTP RECONFIGURE is not trustworthy on OPPO.**  When the KS
  format changes, the session now only keeps the active stream if the
  negotiated codec configuration is identical; any real configuration change
  returns FALSE and `RunOnce` closes the stream and renegotiates from scratch
  with `GET_CAPABILITIES` + `SET_CONFIGURATION` + `OPEN` + `START`.  OPPO ACKs
  RECONFIGURE but appears to keep decoding LHDC with the old format, which
  explains the noise after switching 192→96/48/44.1 kHz.  The
  `avdtp_build_reconfigure_*` helpers/tests remain, but `TryReconfigure` no
  longer sends RECONFIGURE for a changed config.
- **Deliberate format-change closes skip the 2 s retry back-off**
  (0.1.0.70): `RunOnce` reports `FormatChangedOut`, and `Run()` immediately
  retries instead of sleeping 2 s while audio is still requested.
- **Pump read-ahead (`lead`) fix for 44.1 kHz (0.1.0.69):** the pivot reads
  at `frontier - m_FrameBytes`, so the old `lead = blockBytes/2` actually read
  at `blockBytes/2 - frameBytes`; for an LHDC 5 ms frame this was zero
  margin at 48/96/192 kHz and *negative* at 44.1 kHz (240 samples = 5.44 ms >
  half of the 10 ms notification block), causing a resync on almost every
  block boundary.  `lead` is now `blockBytes/2 + m_FrameBytes` (still clamped
  to half the buffer), giving a half-block (5 ms) forward read margin.
- **Hardware verification (OPPO Enco Free 4, 0.1.0.69/0.1.0.70):** switching
  96 → 48 → 192 → 44.1 → 96 kHz all sound normal after the stream rebuild;
  44.1 kHz runs `fps=183` (expected 44100/240), `resync=1`, `fail=0`,
  `sendAvg≈305 µs`.  192 kHz/24-bit at fixed 400 kbps also sounds normal.
  The build is release `0.1.0.70` (unit tests and `/analyze` clean modulo WDK
  header warnings).

### 0.1.0.71–0.1.0.83: link presence, endpoint unplug, and driver unload fix

**Symptoms (2026-12-22):** after powering W820NB off/on, Windows still showed
the EAD audio device; after reconnecting it showed as connected but had no
audio device/no sound.  Toggling Bluetooth off→on while audio had been used
left the driver stopped with all six `BTHENUM` nodes in
`CM_PROB_DRIVER_FAILED_PRIOR_UNLOAD` (Kernel-PnP event 219, status
`0xC000038E`) until reboot.

- **Endpoint presence follows the Bluetooth link (0.1.0.71+).**
  `CA2dpSession::PollLink` polls `BRB_ACL_GET_MODE` (throttled to 1 s, called
  from `WaitForAudio`, the idle loop and the retry back-off), and
  `CAdapterCommon::SetLinkConnected` notifies the topology miniport.
  `CMiniportTopology` implements the standard Jack properties
  (`KSPROPSETID_Jack` `KSPROPERTY_JACK_DESCRIPTION` /
  `KSJACK_DESCRIPTION2` with `JACKDESC2_PRESENCE_DETECT_CAPABILITY`) and
  raises `KSEVENT_PINCAPS_JACKINFOCHANGE`; `KSJACK_DESCRIPTION.IsConnected`
  reflects the ACL state.  Windows Audio/EndpointBuilder therefore marks the
  EAD render endpoint unplugged (未插入/消失) when the headset is switched off
  or disconnects.  `EAD_STATUS` grew to 200 bytes with `LinkConnected` (196 B
  earlier; old config apps keep working because `GetStatus` reads a 512-byte
  buffer and copies the known prefix).
- **PnP/teardown ordering (0.1.0.72–0.1.0.79).**  `PnpHandler` now identifies
  adapter FDOs through a registry (`EadAdapterFdoRegister`) so it never treats
  subdevice/stub device objects as adapters.  Cleanup runs on
  `IRP_MN_REMOVE_DEVICE` only (`SURPRISE_REMOVAL`/`STOP_DEVICE` are forwarded
  to PortCls untouched); VHF is stopped before PortCls deletes the FDO;
  `PcDispatchIrp(REMOVE)` runs first so the pump/stream are gone, then
  `StopBluetooth`, then the adapter common/control device are released.
- **Root cause of `0xC000038E` while streaming (found 0.1.0.81 via reference
  tracing, fixed 0.1.0.82/0.1.0.83).**  `CA2dpBthTransport::CancelPending()`
  had a sticky `m_CancelAll = TRUE`.  When a Bluetooth radio-off/off→on
  removed the device while an audio stream was active, `Stop()` set that flag
  before the session thread reached its `done:` teardown, so the
  `BRB_L2CA_CLOSE_CHANNEL` BRBs for the signalling/media channels (and the
  AVRCP channel/server unregister) were cancelled immediately.  BTHPORT kept
  the L2CAP channels alive, and each channel opened with callback/indications
  holds a reference on its `ReferenceObject` — our adapter FDO (`m_Fdo`).
  That lingering device-object reference kept the DriverObject alive, so the
  next driver load failed with `STATUS_DRIVER_FAILED_PRIOR_UNLOAD` until
  reboot.  No-stream removal happened to have no channels open, which is why
  only playback/reconnect reproduced it.
  **Fix:** `CA2dpBthTransport::CancelPendingOnce()` cancels only BRBs already
  in flight without setting the sticky flag; `CA2dpSession::Stop()` and
  `CAvrcpSession::Stop()` use it, and both guard channel-open fallbacks with
  `Stopping()`.  Teardown close/unregister BRBs now complete normally (radio
  off stops the driver in ~1.7 s).
- **Hardware verification (W820NB, 0.1.0.83, 2026-12-22):** exclusive LDAC
  48 kHz/24-bit playback active → Bluetooth off: `service=Stopped` in ~1.7 s;
  Bluetooth on: `service=Running`, all 6 `BTHENUM` nodes `CM_PROB_NONE`, no
  Kernel-PnP 219 events (`ev219=0`); W820NB reconnects and playback works
  again (`stream=1 codec=2 rate=48000 fps=374 frames=1125 fail=0`).
  No-stream off→on had already worked in 0.1.0.73; the fix closes the
  active-stream case.  `/analyze` and builds are clean (WDK headers only).

### 0.1.0.96–0.1.0.106: sink-initiated A2DP (PSM 0x19 server + AVDTP acceptor) and channel-reference unload fix

**Symptoms (2026-12-22/23):** after simply powering W820NB off and back on,
Windows showed the headset connected and later the EAD audio device appeared
(~10 s after power-on), but there was no sound and no headset "connected"
prompt.  The prompt is the headset's own indicator that its audio path is
ready; it is not a separate feature.  Windows could also fall back to the
Hands-Free endpoint when EAD failed to load after a Bluetooth off→on.

- **Root cause: the sink opens AVDTP itself on reconnect.**  Reference traces
  and public real-device notes show that headsets commonly open the AVDTP
  L2CAP signalling channel (PSM 0x19) themselves after a
  power-cycle/reconnect; the sink can also open the media L2CAP channel itself
  after AVDTP OPEN.  EAD only had the source-initiated path (outbound open,
  DISCOVER -> ... -> START), with no PSM 0x19 L2CAP server and no AVDTP
  acceptor, so the headset's incoming connection was never answered and A2DP
  wedged until the radio driver was reset.  The stale-disconnect-event fix
  from 0.1.0.85 (`KeClearEvent` at the start of every `RunOnce` attempt)
  remains in place.
- **Acceptor implementation (0.1.0.96+):** `CA2dpSession::Run` registers an
  address-filtered L2CAP server for `AVDTP_PSM` (`EnsureServer` /
  `ServerIndication`, queued in `m_PendingConnects` and woken by
  `m_ConnectEvent`), accepts incoming signalling/media channels with
  `AcceptIncomingChannel`, and runs `RunAcceptor`.  The acceptor advertises
  local source SEPs SEID 1 = SBC, 2 = LDAC, 3 = LHDC V5 in preference order
  (honouring `PreferredCodec`), with sampling-rate capabilities chosen from
  the current KS stream format or the 48 kHz Windows default.  It answers
  DISCOVER, GET_CAPABILITIES/GET_ALL_CAPABILITIES, SET_CONFIGURATION (validating
  single-bit configs and rate/channel compatibility), GET_CONFIGURATION, OPEN,
  START/SUSPEND/CLOSE/ABORT, DELAY_REPORT, SECURITY_CONTROL and unknown
  commands; when audio becomes active it sends START and waits for the
  response.  An accepted stream whose codec config is incompatible with a
  later KS format change closes and lets the outer loop renegotiate as
  initiator.  `avdtp.c` gained clean-room builders for DISCOVER responses and
  SBC/LDAC/LHDC capability responses; the initiator path uses the matching
  local SEIDs (1/2/3) and is otherwise unchanged.  `BthTransport` also tracks
  successful `BRB_REGISTER_PSM` registrations per transport and pairs them
  with `BRB_UNREGISTER_PSM` on unregister/teardown.
- **Unload regression found while cleaning up diagnostics (0.1.0.97–0.1.0.105):**
  the new A2DP listener/channels exposed a `0xC000038E
  STATUS_DRIVER_FAILED_PRIOR_UNLOAD` after "active playback -> Bluetooth
  off -> on".  FDO `OBJECT_HEADER.PointerCount` tracing showed every server
  and channel close BRB returned success, but the **A2DP signalling channel's
  `ReferenceObject` (the adapter FDO) was not released** by BTHPORT when the
  channel was closed during link-loss teardown, leaving the DriverObject
  pinned.  Fixes: (a) source-opened and sink-accepted A2DP L2CAP channels no
  longer request receive/disconnect callbacks or a `ReferenceObject` at all
  (`WithIndications=FALSE`; MTU/QoS configuration is still requested, and the
  session already polls with timeouts and detects link loss via
  `BRB_ACL_GET_MODE` / receive errors); (b) `CloseListener()` unregisters the
  PSM 0x19 server before channels are closed during `Stopping()`, and
  `Stop()` always unregisters it after the thread exits; (c) abnormal
  teardown (stopping, non-success attempt status, link down, or disconnect
  event) skips sending AVDTP CLOSE/ABORT on the dying signalling channel;
  (d) stale queued incoming connections are rejected via `RejectChannel`.
  The AVRCP path keeps its channel callbacks (it needs event-driven wakes).
- **Hardware verification (W820NB, 0.1.0.106, 2026-12-23):** user
  power-off→on of W820NB: `attempts` incremented to 2 and the stream reached
  LDAC 48 kHz (`stream=1 codec=2 rate=48000 pumpCfg=1 frames=3380 fail=0
  link=1`), user confirmed sound ("已试，有声音"); exclusive LDAC 48 kHz
  test-tone playback (`frames=1877 fail=0 fps=375`); active-stream
  Bluetooth off→on cleanly stopped and reloaded the driver (`service
  Stopped -> Running`, all 6 `BTHENUM` nodes `OK/CM_PROB_NONE`, zero
  Event 219).  Unit tests (`build/tmp/acceptor_test.c` builder round-trips
  plus the existing `avdtp_ldac_test`) and `/analyze` pass.  OPPO Enco Free
  4 was powered off during this session, so its initiator path (unchanged
  except matching local SEIDs) was not re-run; W820NB covers LDAC+SBC.
- **0.1.0.107 — explicit codec preference honoured by the acceptor:** the
  acceptor's `ldacOrder`/`lhdcOrder` SEP tables still appended SBC as a
  fallback even when `PreferredCodec` was "LDAC only" or "LHDC V5 only", so
  OPPO Enco Free 4 (which initiates A2DP itself and runs LHDC V5) could be
  offered SBC and negotiate it despite the explicit preference.  Those two
  tables now expose only the requested SEP; AUTO still advertises
  LDAC + LHDC + SBC.  Hardware-verified on OPPO Enco Free 4: `stream=1
  codec=3 rate=96000 attempts=1`, app shows LHDC V5 96 kHz / 400 kbps.
- **0.1.0.108/0.1.0.109 — codec preference changes rebuild the live stream:**
  changing `PreferredCodec` in the app only stored the value; an already
  established AVDTP stream stayed on the old codec until something else
  closed it (a Windows PCM-format change, radio reconnect or the 5-minute
  idle close).  This showed up as "switch to SBC at 192 kHz, app still says
  LDAC/LHDC; change Windows format to 48 kHz and it becomes SBC".  The
  session now records `m_NegotiatedPref` for the current attempt;
  `RunOnce`'s active/idle loop and `RunAcceptor` compare it with
  `PreferredCodec()` and, on a mismatch, deliberately close/abort the stream
  so the outer loop renegotiates immediately with the new preference (while
  playing audio) or stays idle until the next playback (no audio).  The
  acceptor updates `m_NegotiatedPref` on DISCOVER/GET_CAP/SET_CONFIG so the
  negotiation itself and the check stay consistent.  `PublishStatus` now
  zeroes `Configured`/`Codec`/per-second statistics when the pump thread is
  not running, avoiding stale "200 fps" readouts after STOP.  Hardware
  verified (OPPO Enco Free 4, 0.1.0.108): playing at 48 kHz, switching
  AUTO → SBC switched attempts 2→3 and codec 3→1 (SBC 48 kHz, 273 kbps,
  `fail=0`, frames continuing); at 192 kHz/24-bit PCM, AUTO negotiated LHDC
  V5 192 kHz/1000 kbps (`frames=1287 fail=0`) and switching to SBC closed
  and reopened as SBC 48 kHz (4:1 decimation, `attempts=5`, `frames=2206
  fail=0`, `fps=374`, `resync=2`).  Steady LHDC 192 kHz/1000 kbps stats were
  healthy (`fps=199`, `resync=1`, `lag=6 ms`, `sendMax<0.5 ms`, `fail=0`);
  intermittent fine static at fixed 1000 kbps is therefore link/RF or
  headset-side rather than pump backlog — lower LHDC quality (AUTO/500/400)
  is the mitigation.  0.1.0.109 carries the PublishStatus cleanup.
- **0.1.0.110–0.1.0.112 — high-bitrate TX stalls and adaptive quality:**
  a follow-up report said fine static occurred at 48 kHz too and showed stats
  around `fps=196`, `sendMax=12.9 ms`, `resync=52`.  Side-by-side sampling
  on OPPO Enco Free 4 (192 kHz/24-bit input) showed the bitrate was the
  trigger, not the sample rate: at fixed LHDC 1000 kbps bursts made
  `BRB_L2CA_ACL_TRANSFER` block 12–25 ms, averaging 5.0–5.9 ms per 5 ms
  packet (link below ~1 Mbps in those windows); the pump thread was blocked,
  missed the cyclic-buffer recycling window and resynced (+5..+11 per
  second), heard as fine static.  At fixed 500 kbps the same link ran
  `fps=199`, `resync=0`, `sendMax<0.9 ms`; LDAC HQ at 48 kHz is 990 kbps and
  suffers the same near-capacity effect as LHDC 1000.
  - **Async transmit queue (0.1.0.110+):** `CAudioPump` now has a dedicated
    sender thread (`TxRun`) and a 32 × 768-byte ring (`EAD_TX_QUEUE_DEPTH`;
    ~160 ms at 200 frames/s).  `SendPacket` copies a packed media packet and
    returns immediately, so the 1 ms pump thread never blocks on BRB send
    stalls and keeps consuming the WaveRT buffer on time.  Send timing,
    succeeded/failed counts and worst queue depth are measured on the sender
    under `m_TxLock`; `PacketsFailed` also counts queue-overflow drops when
    congestion outlasts the queue.  `StopTxThread` joins the sender before
    session teardown (cancelling pending media IO after 1 s if needed);
    `PublishStatus` only reports active encoder/statistics while the pump
    thread is running.  Hardware on 0.1.0.110: a 24.9 ms send stall at
    900 kbps was absorbed with `fail=0` and no resync, whereas sustained
    1000 kbps saturation filled the queue and dropped packets instead of
    stalling the pump.
  - **ABR starts safe and stops cycling (0.1.0.111/112):** health now uses
    TX queue depth (`>= 12` packets), failed enqueues/sends, resyncs, mean
    send `> 4 ms` and frame rate, not a single long send that the queue
    absorbed.  LHDC AUTO starts at 900 kbps (OPPO advertises 400 kbps max;
    1000 is an extended-mode setting) instead of 1000; LDAC ABR starts at SQ
    (660/606 kbps) instead of HQ (990/909).  After any downgrade the ABR is
    sticky for the rest of the stream (no step-up cycling that glitched
    every healthy interval), otherwise it probes one level up after 30
    healthy seconds; the one-second settle window after a rate change is
    skipped so a switch cannot cascade down another step.  App defaults for
    new devices changed to LDAC ABR; the app's LHDC quality text notes AUTO
    starts at 900 and recommends AUTO/500 for static.
  - **Hardware verification (OPPO Enco Free 4, 0.1.0.112):** `LHDC AUTO`
    started at 900 kbps (`lhdcUse=3`), one congestion window stepped down
    once to 500 kbps (`lhdcUse=2`, no cascade to 400) and stayed clean
    (`fps=199`, `fail+0`, `resync+0`, `sendMax<0.9 ms`); fixed 1000 kbps
    bursts still overflow the queue when the link is below 1 Mbps (expected
    physical limit; UI now warns); 48 kHz/24-bit exclusive playtest
    start/stop exercised pump+TXT thread teardown cleanly (service Running,
    `frames=480`, `fail=0`); radio off→on reloaded 0.1.0.112 with all EAD
    nodes healthy.  W820NB LDAC ABR/SQ was not re-run in this session
    (headset disconnected); the code path is symmetric and builds/analyzes
    clean.
  - **App link-stress warning (0.1.0.112):** `UpdateStatus` watches
    `SendMaxUs >= 5 ms`, `PacketsFailed` and `Resyncs` growth while audio
    is active and shows a 4-second warning `InfoBar` with the measured
    values and the suggestion to switch LHDC to AUTO/500 kbps or LDAC to
    ABR/SQ; startup's single resync is ignored.  Saved preferences were set
    to OPPO `PreferredCodec=lhdc, LhdcQuality=auto` and W820NB
    `LdacQuality=abr` so the tested configuration is stable out of the box.
- **0.1.0.113 — acceptor renegotiates to the best sample rate:** a
  sink-initiated (acceptor) stream is configured before the Windows audio
  stream opens, so `BuildLocalCaps` advertises the default 48 kHz.  When
  Windows later opened 96 kHz, the old `AcceptorConfigCompatible` accepted
  almost any divisor (48 kHz → 96 kHz = 2:1) and kept LDAC 48 kHz even
  though W820NB advertises LDAC 96 kHz.  Added `EadBestRate()` and
  `AcceptorConfigCompatible` now requires the current codec rate to equal
  the best local rate for the stream format:
  - SBC {44.1, 48 kHz}, LDAC {44.1, 48, 88.2, 96 kHz},
    LHDC {44.1, 48, 96, 192 kHz}.
  A mismatch makes `RunAcceptor` ABORT the stream and hand off to
  `RunOnce` (initiator), which queries the sink's real capabilities and
  renegotiates (falling back to decimation only if the sink lacks the
  higher rate).
  **Hardware verification (W820NB, 0.1.0.113, 2026-12-23):**
  96 kHz/24-bit stream → `stream=1 codec=2 rate=96000 streamFmt=96000/2/24
  attempts=2 pumpCfg=1 frames=7510 fps=749 fail=0 resync=0 kbps=990`;
  192 kHz/24-bit exclusive playtest → `streamFmt=192000/2/24 codec=2
  rate=96000 attempts=2 fps=749 fail=0 resync=1` (2:1 retained);
  `/analyze` clean; release build passed.  The stock initiator path
  already preferred the best rate from the sink's `GET_CAPABILITIES`
  sampling-frequency masks; this fix makes the sink-initiated acceptor
  path consistent with it.
- **0.1.0.114 — ABR no longer treats a host resync as link trouble:** while
  playing a Bilibili video at 96 kHz, W820NB LDAC ABR dropped from HQ
  (990 kbps) to SQ (660 kbps) after a single cumulative `Resyncs` increment
  (2→3) even though `sendMax`/`sendAvg` were normal, `fail=0` and the async
  TX queue was empty.  The pump resync came from host scheduling/audio-engine
  timing, not link congestion; the sticky downgrade made quality suddenly
  worse.  Both `AbrTick` (LDAC) and `AbrLhdcTick` (LHDC) now ignore
  `Resyncs` for link-health decisions and use only failed enqueue/send,
  deep TX queue (`m_TxFifoMaxDepth >= 12`) or mean send `>4 ms`, plus the
  frame-rate check; sticky downgrade after real congestion remains.
  0.1.0.114 is built/signed/staged (folded into 0.1.0.115; verified on 0.115).
- **0.1.0.115 — no live LDAC eqmid switching at 96 kHz:** after the 0.1.0.114
  diagnosis, the user still heard noise at 96 kHz even after the driver was
  forced to fixed HQ (990 kbps); power-cycling the W820NB cleared it.  This
  points to a mid-stream LDAC frame-size switch (ABR SQ→HQ/HQ→SQ or manual
  `ldacBT_set_eqmid`) leaving the W820NB decoder in a bad state until the
  stream is recreated.  Above 48 kHz, `RefreshLdacQuality` now defers all
  quality changes to the next stream and `AbrTick` is a no-op (ABR initializes
  and stays at HQ 990); `TryConfigure` selects HQ when ABR is requested at
  96 kHz.  24/48 kHz ABR and manual live switching are unchanged.  0.1.0.115
  is built/signed/staged (`oem116`, `eada2dp.inf_amd64_12d4b7073ce8cead`).
  **Hardware verification (2026-12-23, after reboot):** W820NB 96 kHz/24-bit
  stream stayed `codec=2 rate=96000 kbps=990 ldacUse=0 fps=749 fail=0` with
  no live quality switch and no noise during video playback; a temporary ABR
  config (`ldacEq=3`) at 96 kHz also kept `kbps=990 ldacUse=0` without
  restarting the stream.  At 48 kHz the old ABR live switch remained stable
  (0.1.0.27).
- **0.1.0.116 — capability masks in status + app hints:** `EAD_SESSION_STATE`
  and `EAD_STATUS` append `SinkSbcRateMask` / `SinkLdacRateMask` /
  `SinkLhdcRateMask` (raw AVDTP sampling-frequency masks captured from the
  initiator's GET_ALL_CAPABILITIES/GET_CAPABILITIES search and published under
  the state lock when SET_CONFIGURATION is accepted; reset on each attempt and
  on acceptor sessions).  `EAD_STATUS` grows 200→212 bytes; the app reads the
  min(returned, known) prefix so new app + old 200-byte driver still works.
  The app shows “耳机公告采样率（AVDTP 能力）”, and above 48 kHz explains
  that LDAC ABR stays at HQ 990 and that a manual quality change is deferred
  to the next stream.  0.1.0.116 is built/signed/staged (`oem117`,
  `eada2dp.inf_amd64_31a23f973e58f342`).
  **Hardware verification (2026-12-24, after reboot):** service image
  `eada2dp.inf_amd64_31a23f973e58f342\EadA2dp.sys`; `ioctl_contract_test
  --live` reports `size=212`, W820NB 96 kHz LDAC `kbps=990 eqUse=0
  fps=749 fail=0`; app shows `SBC 44.1/48 kHz; LDAC 44.1/48/96 kHz`
  (matches W820NB's advertised mask — no 88.2 kHz); temporary ABR/SQ
  settings during 96 kHz playback showed the new ABR/deferred-switch hints
  without restarting the stream.
