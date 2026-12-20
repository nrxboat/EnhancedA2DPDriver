# PortCls skeleton — the recipe, read from the real headers

Everything here was read out of `Windows Kits\10\Include\10.0.26100.0\km\portcls.h`
rather than recalled. Two of these facts contradicted what I would have written
from memory, so they are worth having in one place.

## 0. REFERENCE IMPLEMENTATION FOUND — read this section first

The authoritative reference exists and is current. **`microsoft/Windows-driver-samples`,
`audio/sysvad`** contains a *complete A2DP headphone audio endpoint*, gated behind
`SYSVAD_A2DP_SIDEBAND`:

```
sysvad/A2dpHpDevice.cpp/.h              A2dpHpDevice : ISidebandDeviceCommon, CUnknown
sysvad/EndpointsCommon/a2dphpminwavert.cpp        the A2DP endpoint's WaveRT miniport
sysvad/EndpointsCommon/a2dphptopo.cpp/.h          topology miniport
sysvad/EndpointsCommon/a2dphpspeakertopo.cpp/.h
sysvad/EndpointsCommon/a2dphpminipairs.h          ENDPOINT_MINIPAIR declaration
sysvad/EndpointsCommon/a2dphpspeakerwavtable.h    KS descriptor table
sysvad/EndpointsCommon/a2dphpspeakertoptable.h
sysvad/EndpointsCommon/minwavert.cpp/.h  minwavertstream.cpp/.h   base WaveRT miniports
sysvad/EndpointsCommon/mintopo.cpp/.h            base topology miniport
sysvad/EndpointsCommon/A2dpHpDeviceFormats.h     format descriptor tables
sysvad/ToneGenerator.cpp                         how a hardware-less stream sources data
sysvad/savedata.cpp                              MSVAD's capture-to-WAV helper
```

Also relevant: `sysvad/BthhfpDevice.cpp`, `UsbHsDevice.cpp` — the same endpoint pattern
for other transports.

**The Bluetooth side of sysvad's A2DP device is the sideband path we ruled out** (it
needs an audio DSP plus a physical sideband bus to the controller, and this PC has
neither — verified: `GUID_SIDEBANDAUDIO_A2DP_SUPPORT_INTERFACE` is absent). We replace
`BthA2dp` instead, which M1 proved works. **But the audio-endpoint half — miniports,
descriptor tables, format tables, the minipair declaration — is directly reusable as a
model.** That is the part that was blocking the skeleton.

### The ENDPOINT_MINIPAIR pattern (from a2dphpminipairs.h)

One endpoint is declared as a single static `ENDPOINT_MINIPAIR`:

```
{ device enum, topologyRefString, topologyNameTemplate, CreateTopologyFn,
  topologyFilterDescriptor, interfaceProps,
  waveRefString, waveNameTemplate, CreateWaveFn, waveFilterDescriptor,
  interfaceProps, deviceModeCount, pinDeviceFormatsAndModes, count,
  physicalConnections, connectionCount, offloadSupported }
```

Subdevice reference strings are generated per device: base string + an 8-character hex
hash, max reference-string length 100. Factory callbacks are named
`CreateMiniportWaveRTSYSVAD` / `CreateMiniportTopologySYSVAD`. The physical-connection
table maps the topology's wave-out source to the wave renderer's source.

## 1. Framework decision (revised three times — here is where it landed)

| Option | Verdict | Why |
|---|---|---|
| Raw KS (`KsCreateFilterFactory`) | Rejected | What Microsoft's `BthA2dp.sys` does, but they carry no documentation burden and we do. |
| PortCls + WaveRT | **Chosen** | Microsoft's own A2DP endpoint (`a2dphpminwavert.cpp`) is a WaveRT miniport. Zero-copy, lower latency — both matter for A2DP. |
| PortCls + WaveCyclic + software DMA | Viable fallback | MSVAD proves a hardware-less device works this way, and Microsoft's docs are explicit that a DMA channel is "little more than a backboard" and the buffer "is not necessarily used to transfer the streamed data". Simpler conceptually, but not what Microsoft does for A2DP. |
| PortCls + WavePci | Rejected | Scatter/gather hardware DMA by definition. |

I have now been wrong twice on this axis. First I argued raw KS because PortCls
"assumes hardware DMA"; then I argued WaveCyclic and called WaveRT "the wrong model"
because `IMP_IMiniportWaveRTStream` has `GetPositionRegister`. Both arguments were
reasoning from method signatures to intent without checking what a working
implementation actually does. **WaveRT's position register can be software-maintained**,
which is exactly what a hardware-less endpoint needs.

## 2. Miniports are C++, not C


`portcls.h` declares its interfaces with `DECLARE_INTERFACE_(X, IUnknown)` and
provides `IMP_*` macros that enumerate the methods a miniport must implement.
Implementations derive from `CUnknown` (`stdunk.h`) and use the `IMP_*` macros
inside the class so the signatures cannot drift. Expect `.cpp` files, and
`stdunk.h` / `portcls.h` as the base headers.

## 3. The method sets, exactly as the macros require them

`IMP_IMiniportWaveRT` (line 2725) — listed for contrast, see §1:

```
Init(PRESOURCELIST ResourceList, PPORTWAVERT Port)
NewStream(PPPORTWAVERTSTREAM PortStream, ULONG Pin, BOOLEAN Capture, PKSDATAFORMAT DataFormat)
GetDeviceDescription(...)
GetModes(ULONG Pin, GUID* SignalProcessingModes, ULONG* NumSignalProcessingModes)
```

`IMP_IMiniportWaveRTStream` (line 2496) — the reason WaveRT is the wrong model:

```
SetFormat / SetState / GetPosition
AllocateAudioBuffer(ULONG RequestedSize, PMDL* AudioBufferMdl, ULONG* ActualSize,
                    ULONG* OffsetFromFirstPage, MEMORY_CACHING_TYPE* CacheType)
FreeAudioBuffer(PMDL AudioBufferMdl, ULONG BufferSize)
GetHWLatency(KSRTAUDIO_HWLATENCY* hwLatency)
GetPositionRegister(KSRTAUDIO_HWREGISTER* Register)     <-- hardware position register
GetClockRegister(KSRTAUDIO_HWREGISTER* Register)
AllocateBufferWithNotification(...)
```

`IMP_IMiniportTopology` (line 1920) — `Init(PRESOURCELIST, PPORTTOPOLOGY)` and
`Notify(PSERVICEGROUP)`, plus `NewSlaveDmaChannel` / `NewMasterDmaChannel` which
a topology miniport with no DMA simply does not implement.

`IMP_IMiniport` (every miniport) supplies `GetDescription` and
`DataRangeIntersection`.

**The WaveCyclic equivalents still need reading** — `IMP_IMiniportWaveCyclic`
(line 2069 interface, macro nearby) and `IMP_IMiniportWaveCyclicStream`
(line 2003). Do that before writing the classes, for the same reason this
document exists.

## 4. Base structures (read, not recalled)

```c
struct _KSDEVICE_DESCRIPTOR {
    const KSDEVICE_DISPATCH* Dispatch;
    ULONG FilterDescriptorsCount;
    const KSFILTER_DESCRIPTOR*const* FilterDescriptors;
    ULONG Version;                 // KSDEVICE_DESCRIPTOR_VERSION = 0x100
    // Vista+: ULONG Flags; and on non-Win64 a PVOID Alignment
};

struct _KSFILTER_DESCRIPTOR {      // line 3656
    const KSFILTER_DISPATCH* Dispatch;
    const KSAUTOMATION_TABLE* AutomationTable;
    ULONG Version;                 // KSFILTER_DESCRIPTOR_VERSION = (ULONG)-1
    ULONG Flags;
    const GUID* ReferenceGuid;
    ULONG PinDescriptorsCount; ULONG PinDescriptorSize;
    const KSPIN_DESCRIPTOR_EX* PinDescriptors;
    ULONG CategoriesCount; const GUID* Categories;
    ULONG NodeDescriptorsCount; ULONG NodeDescriptorSize;
    const KSNODE_DESCRIPTOR* NodeDescriptors;
    ULONG ConnectionsCount; const KSTOPOLOGY_CONNECTION* Connections;
    const KSCOMPONENTID* ComponentId;
};

struct _KSPIN_DESCRIPTOR_EX {      // line 3729
    const KSPIN_DISPATCH* Dispatch;
    const KSAUTOMATION_TABLE* AutomationTable;
    KSPIN_DESCRIPTOR PinDescriptor;      // by value
    ULONG Flags;
    ULONG InstancesPossible; ULONG InstancesNecessary;
    const KSALLOCATOR_FRAMING_EX* AllocatorFraming;
    PFNKSINTERSECTHANDLEREX IntersectHandler;
};

typedef union {                    // KSDATAFORMAT and KSDATARANGE are the same shape
    struct { ULONG FormatSize, Flags, SampleSize, Reserved;
             GUID MajorFormat, SubFormat, Specifier; };
    LONGLONG Alignment;
} KSDATAFORMAT, *PKSDATAFORMAT, KSDATARANGE, *PKSDATARANGE;

typedef struct {                   // KSPIN_DESCRIPTOR, anonymous in kernel mode
    ULONG InterfacesCount;        const KSPIN_INTERFACE* Interfaces;
    ULONG MediumsCount;           const KSPIN_MEDIUM* Mediums;
    ULONG DataRangesCount;        const PKSDATARANGE* DataRanges;
    KSPIN_DATAFLOW DataFlow;      KSPIN_COMMUNICATION Communication;
    const GUID* Category;         const GUID* Name;
    union { LONGLONG Reserved; struct { ULONG ConstrainedDataRangesCount;
            PKSDATARANGE* ConstrainedDataRanges; }; };
} KSPIN_DESCRIPTOR;
```

Helper macros already exist and should be used rather than open-coding the
counts: `DEFINE_KSFILTER_DESCRIPTOR`, `DEFINE_KSFILTER_PIN_DESCRIPTORS`,
`DEFINE_KSFILTER_CATEGORIES`, `DEFINE_KSFILTER_CATEGORY`,
`DEFINE_KSFILTER_CATEGORIES_NULL`, `DEFINE_KSFILTER_NODE_DESCRIPTORS_NULL`,
`DEFINE_KSFILTER_DEFAULT_CONNECTIONS`, `DEFINE_KSFILTER_DESCRIPTOR_TABLE`.

## 5. Entry points (portcls.h)

```
PcInitializeAdapterDriver(DriverObject, RegistryPath, AddDeviceRoutine)   line 3929
PcAddAdapterDevice(DriverObject, PhysicalDeviceObject, StartDevice, MaxObjects, ...)  line 3959
PcRegisterSubdevice(DeviceObject, Name, UnknownPort)                      line 4007
PcRegisterPhysicalConnection(...)                                         line 4022
PcNewPort / PcNewServiceGroup / PcRegisterAdapterPowerManagement           (used by BthA2dp too)
```

## 6. File layout — as built (2026-10-16)

```
driver/
  EadA2dp.h                 shared: includes, pool tag, DPF, pin enums,
                                 factories, time/format helpers, operator-new decl
  Tables.h                       KS descriptor tables: formats, data ranges,
                                 pins, connections, both filter descriptors
  Adapter.h / Adapter.cpp        PortClassDeviceContext view, CAdapterCommon
                                 (IAdapterPowerManagement), DriverEntry /
                                 AddDevice / StartDevice / PnpHandler,
                                 InstallSubdevice, pool new/delete
  MiniportWaveRT.h / .cpp        CMiniportWaveRT + CMiniportWaveRTStream
                                 (software position, ExTimer notification, no DMA)
  MiniportTopology.h / .cpp      CMiniportTopology (bridge pins only)
  guids.cpp                      IID_*/CLSID_Port* definitions
  build-driver.bat               cl/link against the WDK km headers and libs
```

The framework is **PortCls + WaveRT** — the "CMiniportWaveCyclic" line an
earlier revision of this section carried was drift; §1 is the decision.
Build-toolchain facts that cost time to discover (umbrella libs vs
`/NODEFAULTLIB`, `wdm.lib` for `KeQueryPerformanceCounter`, the self-defined
PortCls GUIDs, `/ENTRY:DriverEntry`) are recorded in `HANDOFF.md` §12.

## 7. Where the audio actually comes from

The WaveCyclic stream's software DMA channel is the seam. The skeleton's pump
replaces it: a timer/DPF-driven consumer that reads from the mapped cyclic
buffer, hands PCM to the codec, and reports position — the same shape as
Microsoft's own `CPcmPin` pump recovered from `BthA2dp.sys` strings
(`CPcmPin::SetTimer` / `Timer DPC` / `Pump`, walking leading-edge stream
pointers), and the same three latency deltas (`writtenMinusSubmitted`,
`submittedMinusCompleted`, `completedMinusPlayedOut`).

Until AVDTP/L2CAP is wired up, the pump can drain to nowhere — which is enough
to make an endpoint appear, be selectable, and be opened by WASAPI.

## 7b. SBC capability cross-check against Microsoft's own struct — confirmed; byte vectors now guard it

`A2dpHpDevice.h` defines the codec capability headers Microsoft uses, citing A2DP
1.3.2 §4.3.2 (SBC) and §4.5.2 (AAC):

```c
typedef struct { UCHAR SvcCategory; UCHAR Losc; } AVDTP_CATEGORY_HEADER;   // 2 octets

A2DP_SBC_MEDIA_HEADER fields, in declaration order:
    Rfa(4)  MediaType(4)          // share one octet
    CodecType(8)
    ChannelMode(4)  SamplingFrequency(4)      // share one octet
    AllocMethod(2)  Subbands(2)  BlockLength(4)   // share one octet
    MinBitpoolVal(8)
    MaxBitpoolVal(8)
```

**This looks reversed relative to our encoder, and it is not.** The Microsoft ABI
allocates bitfields from the least significant bit upward, so the *first* declared
field occupies the *low* bits. Applying that rule:

```
octet 0 = MediaType<<4 | Rfa
octet 2 = SamplingFrequency<<4 | ChannelMode
octet 3 = BlockLength<<4 | Subbands<<2 | AllocMethod
```

which is exactly what `avdtp_build_set_configuration_sbc` emits. The nibble order is
**confirmed correct against Microsoft's own structure** — but do not read that as "the
element was correct": it still had three other wire bugs hiding behind the green
harness result (next section). Without knowing the bitfield order rule this reads as a
disagreement and would have caused a pointless "fix".

### RESOLVED: LOSC = 6 — settled from the spec, and two more bugs fell out with it

**AVDTP 1.3 §8.20.2:** "The LOSC field provides only the length of the service
capability **following this LOSC information element**." **Table 8.52** places
`Media Type | RFA` at octet 2 and `Media Codec Type` at octet 3 — both after the LOSC
octet, both counted. SBC = 1 + 1 + 4 = **LOSC 6**, exactly Microsoft's
`CorrectLosc()`. **A2DP 1.3.2 §4.3.2.6** confirms the same element serves the Stream
Configuration, Min *and* Max Bitpool fields included — so LOSC = 6 for
SET_CONFIGURATION too. `Figure 4.1`'s note: one or more bits per field in a
capability, **exactly one** bit per field in a SetConfiguration.

Cross-checked three ways: sysvad's `A2dpHpDevice.cpp` fills the struct with
`SvcCategory = 0x7`, `ChannelMode = 0x1` (joint), `SamplingFrequency = 0x3`
(44.1 + 48 kHz), `MaxBitpoolVal = 0x53`; the in-box `BthA2dp.sys`
(10.0.26100.9711, sha256 `c7ac7b6f…`) builds `07 06 00 00 …` SBC elements at three
sites plus an AAC `07 08 00 02 …` (LOSC 8 = 2 + 6); and the harness vectors.

**The fix was bigger than LOSC.** The very first byte-literal vector also failed on:
the **service-category octet**, which was being written shifted into bits 7-2
(`0x1C` for Media Codec) — it is a **full octet**, `0x07`, AVDTP Table 8.47, and
sysvad writes `SvcCategory = 0x7` directly; and the **SBC field constants**, which
were 0..3 frame-header index codes while the wire wants single-bit masks
(44100 = b5 = 0x2, joint stereo = b0 = 0x1, …). None of the three was visible to the
old round-trip test. `BthA2dp.sys` contains no `0x1C`-category element bytes at all,
which is the falsification test for the category fix.

### The lesson this section is really about

The user-mode harness showed SBC round-tripping 8 of 8 fields — and that proved only
that the builder and parser agree with *each other*. It said nothing about conformance
to the wire format. When the byte-literal vectors were finally added (spec tables +
Microsoft's own values as the expected bytes), the first run failed on **three**
wire bugs — LOSC, the shifted category octet, the index-code masks. **A self-consistent
round-trip is not a conformance test**; it is what hides conformance bugs behind a
green result. Assert against byte literals from a spec or from a shipping
implementation, never against our own builder's output.

## 8. Why this document exists instead of code

Writing ~1000 lines of C++ interface implementations at the end of a long
session, unverified and uncompiled, is the exact failure this project has
already hit three times (LDAC "impossible"; vendor-ID layout; the
disable-without-enable regression). The reading above is what makes the code
step fast and correct. `IMP_IMiniportWaveCyclic` /
`IMP_IMiniportWaveCyclicStream` are the next two things to read, then the
classes can be written against them in one pass.
