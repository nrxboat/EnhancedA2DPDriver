# SBC encoder — implementation notes

Status: **encoder written, round-trip verified 2026-10-24** against a decoder
written independently from the same specification text.

Source: Bluetooth A2DP 1.3.2, Appendix B ("Technical Specification of SBC"),
sections 12.4–12.9 (local copy: `_tools/specs/a2dp_457083.pdf`).

Files:

| File | Contents |
|---|---|
| `include/sbc.h` | config/context structs, frame geometry limits, API |
| `src/sbc_tables.c` | spec data: scale factors, prototype filters, allocation offsets |
| `src/sbc_encoder.c` | analysis filterbank, scale factors, allocation, quantization, bit packing |
| `test/sbc_test.c` | independent spec decoder + round-trip harness |
| `build-sbc-test.bat` | builds `build\sbc_test.exe` |
| `include/a2dp_media.h`, `src/a2dp_media.c` | media packetisation (RTP + Figure 4.3 header; one SBC frame per packet, fragmentation per §4.3.4) |
| `test/a2dp_media_test.c` | byte-literal checks for the packet layout |

## Results (16 frames per config, tone + noise signal)

```
joint 44.1k 16blk 8sb bp53      flen=119  delay= 73  gain=0.9997  SNR= 46.5 dB
joint 44.1k 16blk 8sb bp200     flen=413  delay= 73  gain=0.9997  SNR= 66.9 dB
stereo 48k 16blk 8sb bp250 SNR  flen=512  delay= 73  gain=0.9996  SNR= 67.6 dB
mono 32k 12blk 8sb bp80         flen=128  delay= 73  gain=0.9999  SNR= 70.3 dB
dual 16k 8blk 4sb bp40 SNR      flen= 88  delay= 37  gain=0.9999  SNR= 63.6 dB
joint 44.1k 4blk 4sb bp31       flen= 24  delay= 37  gain=0.9996  SNR= 46.9 dB
```

`bp53` at 44.1 kHz is the classic 328 kbps SBC configuration, so 46.5 dB is the
number the first real-device stream should roughly reproduce. Gain 1.0000 is
the load-bearing result: it means the analysis/synthesis pair is unity gain in
the PCM domain, so no calibration constant exists to get wrong.

## Five facts that are easy to get wrong (all verified against the spec text)

1. **Scale factor values are `pow(2.0, scale_factor + 1)`** (12.6.2, page 55):
   2, 4, 8, … 65536. There is *no* printed table. A copy of the well-known
   `2, 3, 4, 6, 8, 12, … 384` table is **not from this specification** and was
   removed; with it, full-scale subbands cannot be represented at all (the top
   entry is smaller than the 16-bit PCM range) and every frame clips.

2. **Synthesis window is the prototype table times −4 (M=4) / −8 (M=8)**
   (Figure 12.3, page 64). The analysis uses the table unchanged
   (Figure 12.5, page 66). That is what makes the pair unity gain; do not
   "normalise" either side.

3. **Joint stereo is defined by the decoder's sequential update** (12.6.5):
   `sb[0] = sb[0] + sb[1];  sb[1] = sb[0] - 2*sb[1]` — the second line uses the
   value the first line just wrote, which reduces to `L = S0+S1`, `R = S0-S1`.
   The encoder therefore transmits `S0 = (L+R)/2`, `S1 = (L-R)/2`.
   `join[nrof_subbands-1]` is always 0 (12.5.1).

4. **CRC-8 covers every header bit except syncword and crc_check, plus all
   scale-factor bits** (12.6.1.1): G(x) = x⁸+x⁴+x³+x²+1 (0x1D), init 0x0F,
   MSB-first, **including the join/RFA bits that follow the CRC byte in the
   stream**. Reference vector: eight zero bits from 0x0F give 0xBB.

5. **Frame length (12.9) uses integer division**, so every configuration we
   accept must land on a byte boundary; `sbc_init` rejects the rest. The
   classic joint-stereo config is 119 bytes (952 bits).

Also worth knowing: the flow diagrams are explicitly adapted from ISO/IEC
11172-3 (§12.7.1 footnote), so the sample-push order is MPEG's —
`for i=M-1..0: X[i] = next sample`, i.e. **the newest sample lands in X[0]** —
and the measured codec delay is `9·M + 1` samples (73 at M=8, 37 at M=4).
The delay must be accounted for when the audio pump measures latency.

## What the round-trip test proves and does not prove

Proves: bit packing order and frame lengths, header field order, CRC coverage,
allocation derivation, reconstruction, joint-stereo inversion, both prototype
tables, both subband counts, all four channel modes, both allocation methods.

Does not prove: anything where encoder and decoder could share a mistaken
convention (e.g. if both read the prototype table row-wise while the spec meant
column-wise). The first stream to a real sink is still the authority — but a
wrong table would now show up as noise instead of as a plausible-looking frame.

## Kernel integration (not done yet)

`src/sbc_encoder.c` is compiled for user mode (`<string.h>`, `double`). Before
it runs in the driver:

- `memset`/`memcpy` → `RtlZeroMemory`/`RtlCopyMemory`;
- floating point in kernel mode requires `KeSaveFloatingPointState` /
  `KeRestoreFloatingPointState` around every use (or a fixed-point port);
- the encoder context is ~3 KB (with `double sb[2][8][16]`), so pool-allocate it
  once per stream rather than per frame;
- no C runtime calls remain in the hot path.

A fixed-point port is the better end state (it is what the hardware codecs do),
but the floating-point version is the reference the fixed-point one must match
bit-for-bit within tolerance — keep both and compare when the port happens.
