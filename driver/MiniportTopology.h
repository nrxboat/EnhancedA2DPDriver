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
    NTSTATUS FilterPropertyHandler(_In_ PPCPROPERTY_REQUEST PropertyRequest);
    NTSTATUS JackInfoEventHandler(_In_ PPCEVENT_REQUEST EventRequest);

private:
    static VOID VolumeNotifyThunk(_In_opt_ PVOID Context);
    static VOID LinkNotifyThunk(_In_opt_ PVOID Context, _In_ BOOLEAN Connected);
    NTSTATUS JackPropertyHandler(_In_ PPCPROPERTY_REQUEST PropertyRequest,
                                 _In_ BOOLEAN Description2);

    PUNKNOWN                m_pAdapterCommon;   /* strong reference */
    CAdapterCommon         *m_pAdapter;         /* same object, kept alive above */
    PCFILTER_DESCRIPTOR    *m_pFilterDesc;
    PPORTEVENTS             m_pPortEvents;      /* port event list */
};

#endif /* _EAD_A2DP_MINIPORTTOPOLOGY_H_ */
