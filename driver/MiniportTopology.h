/*=============================================================================
 * MiniportTopology.h — the topology miniport.
 *
 * The topology filter of a render endpoint connects the wave filter's bridge
 * pin to the endpoint's output through a volume node and a mute node.  Those
 * nodes expose the headset's AVRCP absolute volume as a hardware endpoint
 * volume control, so Windows sends KSPROPERTY_AUDIO_VOLUMELEVEL /
 * KSPROPERTY_AUDIO_MUTE instead of doing software attenuation.
 *===========================================================================*/

#ifndef _EAD_A2DP_MINIPORTTOPOLOGY_H_
#define _EAD_A2DP_MINIPORTTOPOLOGY_H_

#include "EadA2dp.h"

class CAdapterCommon;

class CMiniportTopology :
    public IMiniportTopology,
    public CUnknown
{
public:
    DECLARE_STD_UNKNOWN();
    DEFINE_STD_CONSTRUCTOR(CMiniportTopology);
    ~CMiniportTopology();

    IMP_IMiniportTopology;

    NTSTATUS VolumePropertyHandler(_In_ PPCPROPERTY_REQUEST PropertyRequest);
    NTSTATUS MutePropertyHandler(_In_ PPCPROPERTY_REQUEST PropertyRequest);
    NTSTATUS ControlChangeEventHandler(_In_ PPCEVENT_REQUEST EventRequest);

private:
    static VOID VolumeNotifyThunk(_In_opt_ PVOID Context);

    PUNKNOWN                m_pAdapterCommon;   /* weak reference */
    CAdapterCommon         *m_pAdapter;         /* weak, same object */
    PCFILTER_DESCRIPTOR    *m_pFilterDesc;
    PPORTEVENTS             m_pPortEvents;      /* port event list */
};

#endif /* _EAD_A2DP_MINIPORTTOPOLOGY_H_ */
