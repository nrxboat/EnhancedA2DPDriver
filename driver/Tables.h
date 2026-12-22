/*=============================================================================
 * Tables.h — KS descriptor tables for the two filters.
 *
 * Modelled on the tables in Microsoft's sysvad A2DP endpoint
 * (a2dphpspeakerwavtable.h / a2dphpspeakerwavtoptable.h), trimmed to the
 * minimum a hardware-less WaveRT render endpoint needs:
 *
 *   Wave filter:      2 pins, no nodes.
 *     pin 0  render streaming pin  (IN,  SINK)  - WASAPI writes here
 *     pin 1  bridge pin            (OUT, NONE)  - toward the topology
 *   Topology filter:  2 pins, no nodes, no properties.
 *     pin 0  bridge pin in         (IN,  NONE)  - from the wave filter
 *     pin 1  bridge pin out        (OUT, NONE)  - the "speaker"
 *
 * The filter category GUIDs (KSCATEGORY_AUDIO / RENDER / TOPOLOGY) are not
 * declared here: PortCls registers the filter under the standard categories
 * for its port type (the descriptor's CategoryCount is 0 for that reason,
 * as in the sample).
 *
 * Endpoint formats: stereo PCM at 44.1 / 48 / 96 / 192 kHz, 16 or 24 bit.
 * (88.2 kHz was tried and removed: the EDIFIER W820NB does not advertise the
 * 88.2 kHz bit in its LDAC capability, so offering it only produced an
 * unsupported format/SBC cannot carry it.)  The pump/AVDTP session follow the
 * format Windows actually opens on the pin (CAudioPump::Start ->
 * CA2dpSession::SetStreamFormat): LDAC carries up to 96 kHz, LHDC V5 carries
 * 44.1/48/96/192 kHz, and SBC carries 44.1/48 kHz (the pump converts 24-bit
 * PCM to 16-bit when SBC is selected).
 *===========================================================================*/

#ifndef _EAD_A2DP_TABLES_H_
#define _EAD_A2DP_TABLES_H_

#include "EadA2dp.h"

/*=============================================================================
 * Wave filter formats
 *===========================================================================*/

#define EAD_PCM_HEADER \
    { \
        sizeof(KSDATAFORMAT_WAVEFORMATEXTENSIBLE), 0, 0, 0, \
        STATICGUIDOF(KSDATAFORMAT_TYPE_AUDIO), \
        STATICGUIDOF(KSDATAFORMAT_SUBTYPE_PCM), \
        STATICGUIDOF(KSDATAFORMAT_SPECIFIER_WAVEFORMATEX) \
    }

#define EAD_PCM_FORMAT(rate, bits, bytes, avg) \
    { \
        EAD_PCM_HEADER, \
        { \
            { \
                WAVE_FORMAT_EXTENSIBLE, \
                2,                          /* nChannels          */ \
                (rate),                     /* nSamplesPerSec     */ \
                (avg),                      /* nAvgBytesPerSec    */ \
                2 * (bytes),                /* nBlockAlign        */ \
                (bits),                     /* wBitsPerSample     */ \
                sizeof(WAVEFORMATEXTENSIBLE) - sizeof(WAVEFORMATEX) \
            }, \
            (bits),                         /* wValidBitsPerSample */ \
            KSAUDIO_SPEAKER_STEREO, \
            STATICGUIDOF(KSDATAFORMAT_SUBTYPE_PCM) \
        } \
    }

static KSDATAFORMAT_WAVEFORMATEXTENSIBLE g_EadWaveFormats[] =
{
    EAD_PCM_FORMAT(44100, 16, 2, 176400),
    EAD_PCM_FORMAT(44100, 24, 3, 264600),
    EAD_PCM_FORMAT(48000, 16, 2, 192000),
    EAD_PCM_FORMAT(48000, 24, 3, 288000),
    EAD_PCM_FORMAT(96000, 16, 2, 384000),
    EAD_PCM_FORMAT(96000, 24, 3, 576000),
    EAD_PCM_FORMAT(192000, 16, 2, 768000),
    EAD_PCM_FORMAT(192000, 24, 3, 1152000)
};

#define EAD_WAVE_FORMAT_COUNT (SIZEOF_ARRAY(g_EadWaveFormats))

/*=============================================================================
 * Wave filter data ranges
 *
 * One exact range per (rate, bit depth) combination.  A separate range for
 * each keeps the engine from inventing a format the session/pump do not
 * implement (the old 44.1-48 kHz range let the engine pick 48 kHz while the
 * session had negotiated 44.1 kHz - silence).
 *===========================================================================*/

#define EAD_PCM_RANGE(bits, rate) \
    { \
        { \
            sizeof(KSDATARANGE_AUDIO), 0, 0, 0, \
            STATICGUIDOF(KSDATAFORMAT_TYPE_AUDIO), \
            STATICGUIDOF(KSDATAFORMAT_SUBTYPE_PCM), \
            STATICGUIDOF(KSDATAFORMAT_SPECIFIER_WAVEFORMATEX) \
        }, \
        2,              /* MaximumChannels        */ \
        (bits),         /* MinimumBitsPerSample   */ \
        (bits),         /* MaximumBitsPerSample   */ \
        (rate),         /* MinimumSampleFrequency */ \
        (rate)          /* MaximumSampleFrequency */ \
    }

static KSDATARANGE_AUDIO g_EadWaveRanges[] =
{
    EAD_PCM_RANGE(16, 44100),
    EAD_PCM_RANGE(24, 44100),
    EAD_PCM_RANGE(16, 48000),
    EAD_PCM_RANGE(24, 48000),
    EAD_PCM_RANGE(16, 96000),
    EAD_PCM_RANGE(24, 96000),
    EAD_PCM_RANGE(16, 192000),
    EAD_PCM_RANGE(24, 192000)
};

static PKSDATARANGE g_EadWaveRangePointers[] =
{
    (PKSDATARANGE)&g_EadWaveRanges[0],
    (PKSDATARANGE)&g_EadWaveRanges[1],
    (PKSDATARANGE)&g_EadWaveRanges[2],
    (PKSDATARANGE)&g_EadWaveRanges[3],
    (PKSDATARANGE)&g_EadWaveRanges[4],
    (PKSDATARANGE)&g_EadWaveRanges[5],
    (PKSDATARANGE)&g_EadWaveRanges[6],
    (PKSDATARANGE)&g_EadWaveRanges[7]
};

/* The bridge-pin range: a physical connection carries no format. */
static KSDATARANGE g_EadBridgeRange =
{
    sizeof(KSDATARANGE), 0, 0, 0,
    STATICGUIDOF(KSDATAFORMAT_TYPE_AUDIO),
    STATICGUIDOF(KSDATAFORMAT_SUBTYPE_ANALOG),
    STATICGUIDOF(KSDATAFORMAT_SPECIFIER_NONE)
};

static PKSDATARANGE g_EadBridgeRangePointers[] =
{
    &g_EadBridgeRange
};

/*=============================================================================
 * Wave filter pins, connections, descriptor
 *===========================================================================*/

static PCPIN_DESCRIPTOR g_EadWavePins[] =
{
    /* EAD_PIN_WAVE_SINK - the render streaming pin */
    {
        1, 1, 0, NULL,
        {
            0, NULL,
            0, NULL,
            SIZEOF_ARRAY(g_EadWaveRangePointers),
            g_EadWaveRangePointers,
            KSPIN_DATAFLOW_IN,
            KSPIN_COMMUNICATION_SINK,
            &KSCATEGORY_AUDIO,
            NULL, 0
        }
    },
    /* EAD_PIN_WAVE_BRIDGE - toward the topology filter */
    {
        0, 0, 0, NULL,
        {
            0, NULL,
            0, NULL,
            SIZEOF_ARRAY(g_EadBridgeRangePointers),
            g_EadBridgeRangePointers,
            KSPIN_DATAFLOW_OUT,
            KSPIN_COMMUNICATION_NONE,
            &KSCATEGORY_AUDIO,
            NULL, 0
        }
    }
};

static PCCONNECTION_DESCRIPTOR g_EadWaveConnections[] =
{
    { PCFILTER_NODE, EAD_PIN_WAVE_SINK, PCFILTER_NODE, EAD_PIN_WAVE_BRIDGE }
};

static PCFILTER_DESCRIPTOR g_EadWaveFilterDescriptor =
{
    0,                                          /* Version */
    NULL,                                       /* AutomationTable (M1: none) */
    sizeof(PCPIN_DESCRIPTOR),
    SIZEOF_ARRAY(g_EadWavePins),
    g_EadWavePins,
    sizeof(PCNODE_DESCRIPTOR),
    0,
    NULL,
    SIZEOF_ARRAY(g_EadWaveConnections),
    g_EadWaveConnections,
    0,                                          /* Categories - PortCls defaults */
    NULL
};

/*=============================================================================
 * Topology filter pins, nodes, connections, descriptor
 *
 * One volume node (KSNODETYPE_VOLUME) and one mute node (KSNODETYPE_MUTE) sit
 * between the two bridge pins.  They expose the headset's AVRCP absolute
 * volume as a hardware endpoint volume control, so the Windows slider drives
 * SET_ABSOLUTE_VOLUME instead of a software attenuation APO.
 *===========================================================================*/

NTSTATUS EadTopoVolumePropertyHandler(_In_ PPCPROPERTY_REQUEST PropertyRequest);
NTSTATUS EadTopoMutePropertyHandler(_In_ PPCPROPERTY_REQUEST PropertyRequest);
NTSTATUS EadTopoControlChangeEventHandler(_In_ PPCEVENT_REQUEST EventRequest);
NTSTATUS EadTopoFilterPropertyHandler(_In_ PPCPROPERTY_REQUEST PropertyRequest);
NTSTATUS EadTopoJackInfoEventHandler(_In_ PPCEVENT_REQUEST EventRequest);

static PCPROPERTY_ITEM g_EadTopoVolumeProperties[] =
{
    {
        &KSPROPSETID_Audio,
        KSPROPERTY_AUDIO_VOLUMELEVEL,
        KSPROPERTY_TYPE_GET | KSPROPERTY_TYPE_SET |
            KSPROPERTY_TYPE_BASICSUPPORT,
        EadTopoVolumePropertyHandler
    }
};

static PCEVENT_ITEM g_EadTopoVolumeEvents[] =
{
    {
        &KSEVENTSETID_AudioControlChange,
        KSEVENT_CONTROL_CHANGE,
        KSEVENT_TYPE_ENABLE | KSEVENT_TYPE_BASICSUPPORT,
        EadTopoControlChangeEventHandler
    }
};

static const PCAUTOMATION_TABLE g_EadTopoVolumeAutomation =
{
    sizeof(PCPROPERTY_ITEM),
    SIZEOF_ARRAY(g_EadTopoVolumeProperties),
    (const PCPROPERTY_ITEM *)g_EadTopoVolumeProperties,
    0, 0, NULL,
    sizeof(PCEVENT_ITEM),
    SIZEOF_ARRAY(g_EadTopoVolumeEvents),
    (const PCEVENT_ITEM *)g_EadTopoVolumeEvents,
    0
};

static PCPROPERTY_ITEM g_EadTopoMuteProperties[] =
{
    {
        &KSPROPSETID_Audio,
        KSPROPERTY_AUDIO_MUTE,
        KSPROPERTY_TYPE_GET | KSPROPERTY_TYPE_SET |
            KSPROPERTY_TYPE_BASICSUPPORT,
        EadTopoMutePropertyHandler
    }
};

static PCEVENT_ITEM g_EadTopoMuteEvents[] =
{
    {
        &KSEVENTSETID_AudioControlChange,
        KSEVENT_CONTROL_CHANGE,
        KSEVENT_TYPE_ENABLE | KSEVENT_TYPE_BASICSUPPORT,
        EadTopoControlChangeEventHandler
    }
};

static const PCAUTOMATION_TABLE g_EadTopoMuteAutomation =
{
    sizeof(PCPROPERTY_ITEM),
    SIZEOF_ARRAY(g_EadTopoMuteProperties),
    (const PCPROPERTY_ITEM *)g_EadTopoMuteProperties,
    0, 0, NULL,
    sizeof(PCEVENT_ITEM),
    SIZEOF_ARRAY(g_EadTopoMuteEvents),
    (const PCEVENT_ITEM *)g_EadTopoMuteEvents,
    0
};

static PCNODE_DESCRIPTOR g_EadTopoNodes[] =
{
    /* EAD_NODE_TOPO_VOLUME */
    {
        0,
        &g_EadTopoVolumeAutomation,
        &KSNODETYPE_VOLUME,
        NULL
    },
    /* EAD_NODE_TOPO_MUTE */
    {
        0,
        &g_EadTopoMuteAutomation,
        &KSNODETYPE_MUTE,
        NULL
    }
};

static PCPIN_DESCRIPTOR g_EadTopoPins[] =
{
    /* EAD_PIN_TOPO_WAVEOUT */
    {
        0, 0, 0, NULL,
        {
            0, NULL,
            0, NULL,
            SIZEOF_ARRAY(g_EadBridgeRangePointers),
            g_EadBridgeRangePointers,
            KSPIN_DATAFLOW_IN,
            KSPIN_COMMUNICATION_NONE,
            &KSCATEGORY_AUDIO,
            NULL, 0
        }
    },
    /* EAD_PIN_TOPO_LINEOUT - KSNODETYPE_SPEAKER comes from ksguid.lib */
    {
        0, 0, 0, NULL,
        {
            0, NULL,
            0, NULL,
            SIZEOF_ARRAY(g_EadBridgeRangePointers),
            g_EadBridgeRangePointers,
            KSPIN_DATAFLOW_OUT,
            KSPIN_COMMUNICATION_NONE,
            &KSNODETYPE_SPEAKER,
            NULL, 0
        }
    }
};

/* Node logical pins follow the IRP-flow convention: a 1-in/1-out node uses
 * input pin 1 and output pin 0 (Microsoft "Exposing Filter Topology"). */
static PCCONNECTION_DESCRIPTOR g_EadTopoConnections[] =
{
    { PCFILTER_NODE, EAD_PIN_TOPO_WAVEOUT, EAD_NODE_TOPO_VOLUME, 1 },
    { EAD_NODE_TOPO_VOLUME, 0, EAD_NODE_TOPO_MUTE, 1 },
    { EAD_NODE_TOPO_MUTE, 0, PCFILTER_NODE, EAD_PIN_TOPO_LINEOUT }
};

/* Filter-level jack description: Windows uses IsConnected (and the
 * PINCAPS_JACKINFOCHANGE event) to mark the endpoint unplugged while the
 * Bluetooth link is down. */
static PCPROPERTY_ITEM g_EadTopoFilterProperties[] =
{
    {
        &KSPROPSETID_Jack,
        KSPROPERTY_JACK_DESCRIPTION,
        KSPROPERTY_TYPE_GET | KSPROPERTY_TYPE_BASICSUPPORT,
        EadTopoFilterPropertyHandler
    },
    {
        &KSPROPSETID_Jack,
        KSPROPERTY_JACK_DESCRIPTION2,
        KSPROPERTY_TYPE_GET | KSPROPERTY_TYPE_BASICSUPPORT,
        EadTopoFilterPropertyHandler
    }
};

static PCEVENT_ITEM g_EadTopoFilterEvents[] =
{
    {
        &KSEVENTSETID_PinCapsChange,
        KSEVENT_PINCAPS_JACKINFOCHANGE,
        KSEVENT_TYPE_ENABLE | KSEVENT_TYPE_BASICSUPPORT,
        EadTopoJackInfoEventHandler
    }
};

static const PCAUTOMATION_TABLE g_EadTopoFilterAutomation =
{
    sizeof(PCPROPERTY_ITEM),
    SIZEOF_ARRAY(g_EadTopoFilterProperties),
    (const PCPROPERTY_ITEM *)g_EadTopoFilterProperties,
    0, 0, NULL,
    sizeof(PCEVENT_ITEM),
    SIZEOF_ARRAY(g_EadTopoFilterEvents),
    (const PCEVENT_ITEM *)g_EadTopoFilterEvents,
    0
};

static PCFILTER_DESCRIPTOR g_EadTopoFilterDescriptor =
{
    0,
    &g_EadTopoFilterAutomation,
    sizeof(PCPIN_DESCRIPTOR),
    SIZEOF_ARRAY(g_EadTopoPins),
    g_EadTopoPins,
    sizeof(PCNODE_DESCRIPTOR),
    SIZEOF_ARRAY(g_EadTopoNodes),
    g_EadTopoNodes,
    SIZEOF_ARRAY(g_EadTopoConnections),
    g_EadTopoConnections,
    0,
    NULL
};

#endif /* _EAD_A2DP_TABLES_H_ */
