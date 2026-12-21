/*=============================================================================
 * EadA2dp.h — shared definitions for the EadA2dp audio driver.
 *
 * A PortCls audio function driver that replaces Microsoft's in-box A2DP
 * source driver (BthA2dp.sys) on the Bluetooth A2DP AudioSink device node.
 *
 * Design notes (see docs/portcls-skeleton-plan.md for the full recipe):
 *   - PortCls + WaveRT.  Microsoft's own A2DP endpoint (sysvad
 *     a2dphpminwavert.cpp) is a WaveRT miniport, and WaveRT gives zero-copy
 *     and lower latency.  There is no hardware here: the cyclic buffer is
 *     allocated through IPortWaveRTStream (AllocatePagesForMdl /
 *     MapAllocatedPages), the position register is software-maintained, and
 *     a high-resolution timer emulates the hardware's buffer-completion
 *     notifications the same way sysvad does.
 *   - M1 scope: the wave and topology filters register and produce a
 *     selectable render endpoint.  The pump advances the stream position in
 *     real time and drains to nowhere - AVDTP/L2CAP wiring (and the codec
 *     path) attaches at this seam next.
 *===========================================================================*/

#ifndef _EAD_A2DP_H_
#define _EAD_A2DP_H_

#include <ntddk.h>
#include <portcls.h>
#include <ks.h>
#include <ksmedia.h>

/* Our own operator new/delete are implemented in Adapter.cpp; keep stdunk.h
 * from defining its inline versions. */
#define _NEW_DELETE_OPERATORS_
#include <stdunk.h>

/* portcls.sys's kernel-mode IID_IUnknown
 * ({00000000-0000-0000-0000-C00000000046}, km/punknown.h) differs from the
 * COM-standard GUID that other kernel headers define, and this build's link
 * picked the standard one.  PortCls QIs our objects with ITS value, so every
 * QueryInterface accepts both.  (Static per TU: no cross-object linkage.) */
static const GUID EAD_IID_KernelIUnknown =
    { 0x00000000, 0x0000, 0x0000, { 0x00, 0x00, 0xc0, 0x00, 0x00, 0x00, 0x00, 0x46 } };

/*-----------------------------------------------------------------------------
 * Tracing
 *---------------------------------------------------------------------------*/
#define EAD_POOLTAG          'pD2A'
#define EAD_STR_MODULENAME   "EadA2dp: "
#define EAD_DPF(...)         DbgPrint(EAD_STR_MODULENAME __VA_ARGS__)

#define EAD_SAFE_RELEASE(p)  { if (p) { (p)->Release(); (p) = NULL; } }

/*-----------------------------------------------------------------------------
 * Pool allocation for CUnknown-based classes.
 *
 * stdunk.h's inline operators are disabled (_NEW_DELETE_OPERATORS_); the
 * replacements live in Adapter.cpp and must be declared everywhere classes
 * are instantiated with pool flags.  They zero the allocation, matching the
 * DDK operators' behaviour.  (The unsized operator delete comes from
 * stdunk.lib; only the sized form the deleting-destructors reference is
 * defined here.)
 *---------------------------------------------------------------------------*/
void * __cdecl operator new(size_t Size, POOL_FLAGS PoolFlags, ULONG Tag);
void __cdecl operator delete(void *p, size_t Size);

/*-----------------------------------------------------------------------------
 * Pin indices.
 *
 * These are referenced by three things that must agree:
 *   - the pin arrays in Tables.h (array order),
 *   - the connection tables in Tables.h,
 *   - the PcRegisterPhysicalConnection call in Adapter.cpp.
 *---------------------------------------------------------------------------*/

/* Wave filter.  The sink pin is the WASAPI-facing streaming pin; the bridge
 * pin carries the graph to the topology filter. */
typedef enum {
    EAD_PIN_WAVE_SINK = 0,       /* render streaming pin (dataflow in)  */
    EAD_PIN_WAVE_BRIDGE,         /* bridge pin toward the topology      */
    EAD_PIN_WAVE_COUNT
} EAD_WAVE_PIN;

/* Topology filter. */
typedef enum {
    EAD_PIN_TOPO_WAVEOUT = 0,    /* bridge pin fed by the wave filter   */
    EAD_PIN_TOPO_LINEOUT,        /* bridge pin toward the "speaker"     */
    EAD_PIN_TOPO_COUNT
} EAD_TOPO_PIN;

/* Topology node IDs (ordinal in g_EadTopoNodes). */
typedef enum {
    EAD_NODE_TOPO_VOLUME = 0,    /* KSNODETYPE_VOLUME (AVRCP absolute volume) */
    EAD_NODE_TOPO_MUTE,          /* KSNODETYPE_MUTE                          */
    EAD_NODE_TOPO_COUNT
} EAD_TOPO_NODE;

/*-----------------------------------------------------------------------------
 * Subdevice reference strings.
 *
 * These MUST match the KSNAME_* values in driver/EadA2dp.inf; the INF's
 * AddInterface lines attach endpoint properties to the KS interfaces by
 * reference string.
 *---------------------------------------------------------------------------*/
#define EAD_WAVE_SUBDEVICE_NAME      L"Wave"
#define EAD_TOPOLOGY_SUBDEVICE_NAME  L"Topology"

/*-----------------------------------------------------------------------------
 * Forward declarations and miniport factories
 *---------------------------------------------------------------------------*/
class CAdapterCommon;
class CMiniportWaveRT;
typedef CMiniportWaveRT *PCMiniportWaveRT;
class CMiniportWaveRTStream;
class CMiniportTopology;

/* Factory signature used by the adapter's InstallSubdevice helper. */
typedef NTSTATUS (*PFN_EAD_CREATE_MINIPORT)(_Out_ PUNKNOWN *Unknown,
                                               _In_  PUNKNOWN  AdapterCommon);

NTSTATUS CreateMiniportWaveRT(_Out_ PUNKNOWN *Unknown, _In_ PUNKNOWN AdapterCommon);
NTSTATUS CreateMiniportTopology(_Out_ PUNKNOWN *Unknown, _In_ PUNKNOWN AdapterCommon);

/*-----------------------------------------------------------------------------
 * Time helper
 *
 * Converts a *delta* of performance-counter ticks to 100 ns units.  Deltas
 * are milliseconds to seconds here, so the multiply cannot overflow; absolute
 * tick values (which can overflow this arithmetic after long uptimes) are
 * never converted, only differences.
 *---------------------------------------------------------------------------*/
inline ULONGLONG EadQpcDeltaTo100ns(LONGLONG DeltaTicks, LONGLONG Frequency)
{
    if (Frequency == 0)
    {
        return 0;
    }
    return (ULONGLONG)((DeltaTicks * 10000000LL) / Frequency);
}

/*-----------------------------------------------------------------------------
 * Format helper: unwrap a WAVEFORMATEX-specifier KSDATAFORMAT.
 *---------------------------------------------------------------------------*/
inline PWAVEFORMATEX EadGetWaveFormatEx(_In_ PKSDATAFORMAT DataFormat)
{
    if (IsEqualGUIDAligned(DataFormat->Specifier, KSDATAFORMAT_SPECIFIER_WAVEFORMATEX))
    {
        return &((PKSDATAFORMAT_WAVEFORMATEX)DataFormat)->WaveFormatEx;
    }
    return NULL;
}

#endif /* _EAD_A2DP_H_ */
