# L2CAP / BRB contract for a Bluetooth profile driver

Source: `bthddi.h`, Windows Driver Kit 10.0.26100 (`Windows Kits\10\Include\10.0.26100.0\km\bthddi.h`).

This documents the interface a profile driver uses to talk over Bluetooth. It is
the layer the in-box Microsoft A2DP driver drives with
`IoBuildDeviceIoControlRequest` + `IofCallDriver`, and the layer a replacement
A2DP source driver must drive the same way.

Status: recovered from the header. Field semantics below are quoted or
paraphrased from the header's own comments. Items marked **[verify]** are not
established by the header and need the WDK Bluetooth samples or empirical test.

---

## 1. Submission model

A profile driver submits **BRBs** (Bluetooth Request Blocks) to **BTHPORT**, the
Bluetooth port driver.

```
profile driver                                   BTHPORT
     │                                              │
     │  BthAllocateBrb(type, tag) ──► PBRB          │
     │  fill header + type-specific fields           │
     │  build IOCTL IRP, IoCallDriver ──────────────►│
     │                                              │ handles it
     │◄── completion: Hdr.Status / Hdr.BtStatus ─────│
     │  BthFreeBrb(pBrb)  (or BthReuseBrb)           │
```

The interface table exposes four functions:

| Function | Signature | Purpose |
|---|---|---|
| `BthAllocateBrb` | `PBRB (BRB_TYPE brbType, ULONG tag)` | allocate a BRB of a given type |
| `BthFreeBrb` | `VOID (PBRB)` | free it |
| `BthInitializeBrb` | `VOID (PBRB, BRB_TYPE)` | re-init an existing BRB |
| `BthReuseBrb` | `VOID (PBRB, BRB_TYPE)` | reuse without reallocating |

BRBs allocated with `BthAllocateBrb` get `Version = BLUETOOTH_V2`, which means
**reference counted** (header comment on `BRB_VERSION`). A BRB allocated by hand
with `ExAllocatePool` is `BLUETOOTH_V1` and is not reference counted. Use the
allocator.

**[verify]** How the profile driver obtains that function table, and the exact
IRP each BRB type must be wrapped in. The header declares the structures, not
the transport. Microsoft's A2DP driver uses
`IoBuildDeviceIoControlRequest` + `IoSetCompletionRoutineEx` + `IofCallDriver`
with a cancel-safe queue (`IoCsqInitialize` / `IoCsqInsertIrp` /
`IoCsqRemoveNextIrp`), which is a strong hint at the shape but not proof of the
IOCTL code.

---

## 2. BRB header

Every BRB begins with `BRB_HEADER`:

```c
typedef struct _BRB_HEADER {
    LIST_ENTRY ListEntry;   // [IN]  used to enqueue; once the BRB has been sent
                            //       to BTHPORT the client must not touch it
    ULONG      Length;      // [IN]  size of the BRB including this header
    USHORT     Version;     // [PRIVATE] BRB_VERSION
    USHORT     Type;        // [IN]  BRB_TYPE
    ULONG      BthportFlags;// [PRIVATE]
    NTSTATUS   Status;      // [OUT] completion status
    BTHSTATUS  BtStatus;    // [OUT] completion BtStatus
    PVOID      Context[BTHPORT_CONTEXT_SIZE];       // [PRIVATE] BTHPORT only
    PVOID      ClientContext[BTHPORT_CONTEXT_SIZE]; // free for the client driver
    ULONG      Reserved[BTHPORT_RESERVED_FIELD_SIZE];
} BRB_HEADER;
```

`ClientContext` is explicitly reserved for the client driver. `Status` is the
NT-level result; `BtStatus` is the Bluetooth-level result — **check both**,
because a BRB can complete at NT level successfully while the Bluetooth
operation failed.

---

## 3. BRB request catalogue

```
BRB_HCI_GET_LOCAL_BD_ADDR                 0x0001
-- L2CAP ------------------------------------------------------------
BRB_L2CA_REGISTER_SERVER                  0x0100
BRB_L2CA_UNREGISTER_SERVER                0x0101
BRB_L2CA_OPEN_CHANNEL                     0x0102
BRB_L2CA_OPEN_CHANNEL_RESPONSE            0x0103
BRB_L2CA_CLOSE_CHANNEL                    0x0104
BRB_L2CA_ACL_TRANSFER                     0x0105
BRB_L2CA_UPDATE_CHANNEL                   0x0106
BRB_L2CA_PING                             0x0107
BRB_L2CA_INFO_REQUEST                     0x0108
BRB_REGISTER_PSM                          0x0109
BRB_UNREGISTER_PSM                        0x010a
-- SCO (HFP / voice) ------------------------------------------------
BRB_SCO_REGISTER_SERVER                   0x0200
BRB_SCO_UNREGISTER_SERVER                 0x0201
BRB_SCO_OPEN_CHANNEL                      0x0202
BRB_SCO_OPEN_CHANNEL_RESPONSE             0x0203
BRB_SCO_CLOSE_CHANNEL                     0x0204
BRB_SCO_TRANSFER                          0x0205
BRB_SCO_GET_CHANNEL_INFO                  0x0207
BRB_SCO_GET_SYSTEM_INFO                   0x0209
BRB_SCO_FLUSH_CHANNEL                     0x020a
BRB_SCO_OPEN_UNMANAGED_CHANNEL            0x0210
BRB_SCO_OPEN_UNMANAGED_CHANNEL_RESPONSE   0x0211
-- L2CAP, enhanced (Win8+) -------------------------------------------
BRB_L2CA_OPEN_ENHANCED_CHANNEL            0x0212
BRB_L2CA_OPEN_ENHANCED_CHANNEL_RESPONSE   0x0213
-- ACL / link --------------------------------------------------------
BRB_ACL_GET_MODE                          0x0300
BRB_ACL_ENTER_ACTIVE_MODE                 0x0301
BRB_STORED_LINK_KEY                       0x0310
BRB_GET_DEVICE_INTERFACE_STRING           0x0320
```

An A2DP **source** needs only the L2CAP block plus the ACL and device-address
requests. The SCO block is the hands-free / voice path and is not needed unless
the voice (mSBC/CVSD) path is also implemented. `BRB_L2CA_REGISTER_SERVER` is
needed for the A2DP **sink** role and also by a source when a headset opens
the AVDTP L2CAP channels itself after reconnect (see `docs/bth-transport.md`
and the 0.1.0.96–0.1.0.106 acceptor support).

---

## 4. The sequence for an A2DP source

```c
/* 1. Identify the local radio. */
BRB_GET_LOCAL_BD_ADDR            -> local BtAddress
BRB_GET_DEVICE_INTERFACE_STRING  -> interface string         [verify: needed?]

/* 2. Make sure the ACL link is powered before opening a channel. */
BRB_ACL_ENTER_ACTIVE_MODE        (BtAddress = headset)

/* 3. Open the AVDTP signalling channel.  AVDTP signalling PSM = 0x0019. */
BRB_L2CA_OPEN_CHANNEL
    .Psm          = 0x0019
    .BtAddress    = headset
    .ConfigOut    = { Mtu, FlushTO, Flow, LinkTO, LocalQos }
    .Callback     = PFNBTHPORT_INDICATION_CALLBACK
    -> completion fills .ChannelHandle

/* 4. AVDTP negotiation runs as L2CAP payload on that signalling channel. */
BRB_L2CA_ACL_TRANSFER            (write: AVDTP DISCOVER, GET_CAPABILITIES,
                                  SET_CONFIGURATION, OPEN, START ...)
BRB_L2CA_ACL_TRANSFER            (read: the responses + delay reports)

/* 5. AVDTP OPEN causes the transport channel to be established. The media
      L2CAP channel is a SECOND channel, opened to the PSM the remote returns
      in its AVDTP OPEN response — not another 0x0019 channel.       [verify] */
BRB_L2CA_OPEN_CHANNEL            (.Psm = remote-provided transport PSM)
    -> second ChannelHandle

/* 6. Streaming: encoded frames out, control in. */
BRB_L2CA_ACL_TRANSFER            (write media packets on the transport channel)
BRB_L2CA_ACL_TRANSFER            (read, with Timeout and RemainingBufferSize)

/* 7. Teardown. */
BRB_L2CA_CLOSE_CHANNEL           (transport)
BRB_L2CA_CLOSE_CHANNEL           (signalling)
```

The AVDTP payloads in steps 4 and 6 are the messages implemented in
`src/avdtp.c`.

---

## 5. The two structures that matter

### `BRB_L2CA_OPEN_CHANNEL`

```c
BRB_HEADER Hdr;
L2CAP_CHANNEL_HANDLE ChannelHandle;  // [IN/OUT] filled on completion
union {
    struct { USHORT Response; USHORT ResponseStatus; };  // RESPONSE variant only
    USHORT Psm;                                          // OPEN variant: target channel
};
ULONG    ChannelFlags;               // CF_XXX
BTH_ADDR BtAddress;                  // remote device
struct {                             // ConfigOut — what we request of the remote
    ULONG Flags;                     // CFG_XXX
    L2CAP_CONFIG_VALUE_RANGE Mtu;         // <-- frames per packet budget
    L2CAP_CONFIG_VALUE_RANGE FlushTO;     // <-- unreliable-ACL flush timeout
    L2CAP_FLOWSPEC           Flow;        // <-- QoS: bandwidth / latency
    USHORT                   LinkTO;
    ULONG                    NumExtraOptions;
    PL2CAP_CONFIG_OPTION     ExtraOptions;
    struct {
        UCHAR ServiceType;   // must be L2CAP_FLOW_SERVICE_TYPE_GUARANTEED
        ULONG Latency;       // microseconds
    } LocalQos;
} ConfigOut;
struct {                             // ConfigIn — what we accept inbound
    ULONG Flags;
    L2CAP_CONFIG_VALUE_RANGE Mtu;
    L2CAP_CONFIG_RANGE       FlushTO;
} ConfigIn;
ULONG  CallbackFlags;                // CALLBACK_XXX
PFNBTHPORT_INDICATION_CALLBACK Callback;
PVOID  CallbackContext;
PVOID  ReferenceObject;              // required if a callback is requested
CHANNEL_CONFIG_RESULTS OutResults;   // [OUT]
CHANNEL_CONFIG_RESULTS InResults;    // [OUT]
UCHAR  IncomingQueueDepth;
```

This one structure carries the whole quality-of-service negotiation for the
audio link:

- `Mtu` sets the L2CAP payload budget, which decides how many codec frames fit
  in one AVDTP media packet.
- `Flow` + `LocalQos.Latency` ask the link layer for a **guaranteed** service
  with a stated latency. A2DP audio is isochronous; best-effort is not usable.
- `FlushTO` is the flush timeout for an unreliable ACL — how long a packet may
  sit before being discarded rather than delivered late. Getting it wrong
  produces the characteristic "audio plays late, then stutters" failure.
- `Callback` + `ReferenceObject` are how the driver receives indications:
  remote connect, inbound data, disconnect. The header states `ReferenceObject`
  is **not optional** when a callback is requested.

### `BRB_L2CA_ACL_TRANSFER`

```c
BRB_HEADER Hdr;
BTH_ADDR  BtAddress;
L2CAP_CHANNEL_HANDLE ChannelHandle;  // from OPEN_CHANNEL completion
ULONG     TransferFlags;             // ACL_TRANSFER_XXX | ACL_SHORT_TRANSFER_OK
ULONG     BufferSize;                // [IN/OUT]
PVOID     Buffer;                    // [IN]  buffer, or NULL if BufferMDL used
PMDL      BufferMDL;                 // [IN]  MDL, or NULL if Buffer used
LONGLONG  Timeout;                   // ms before a read is cancelled, returning
                                     // whatever was already consumed
ULONG     RemainingBufferSize;       // [OUT] bytes left on buffer underrun
```

Two things worth noting:

- `Buffer` **or** `BufferMDL`. The MDL form allows the encoder output to be sent
  without an extra copy.
- `RemainingBufferSize` is explicit **buffer-underrun accounting**. This is the
  same quantity the in-box driver tracks as
  `writtenMinusSubmittedInUs` / `submittedMinusCompletedInUs` /
  `completedMinusPlayedOutInUs`. Underrun is the failure mode that makes or
  breaks this product, and the contract exposes it directly.

---

## 6. Open questions

1. **[verify]** The function table acquisition path and the IOCTL code each BRB
   is wrapped in. Not stated in the header.
2. **[verify]** Whether the media transport channel is a second
   `BRB_L2CA_OPEN_CHANNEL` to a remote-assigned PSM (as AVDTP implies) or
   something else.
3. **[verify]** A2DP's required L2CAP MTU value for the transport channel —
   commonly quoted as 672 bytes, but take it from A2DP 1.3.1 §4.7 rather than
   from memory.
4. **[verify]** Whether `BRB_L2CA_OPEN_ENHANCED_CHANNEL` (0x0212, Win8+) is
   preferable to `BRB_L2CA_OPEN_CHANNEL` for a new driver. It is newer and may
   carry more of the configuration this use case needs.
5. The WDK Bluetooth samples are the authoritative source for 1, 2 and 4.
