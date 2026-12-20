/*=============================================================================
 * MiniportTopology.h — the topology miniport.
 *
 * The topology filter of a render endpoint exists so the KS graph has a
 * "speaker" side: the wave filter's bridge pin connects here, and pin 1 is
 * the endpoint's output.  No nodes and no properties in M1 — volume falls
 * back to the software mixer above us, which is fine for an endpoint whose
 * real volume lives in the headset/A2DP stack anyway.
 *===========================================================================*/

#ifndef _EAD_A2DP_MINIPORTTOPOLOGY_H_
#define _EAD_A2DP_MINIPORTTOPOLOGY_H_

#include "EadA2dp.h"

class CMiniportTopology :
    public IMiniportTopology,
    public CUnknown
{
public:
    DECLARE_STD_UNKNOWN();
    DEFINE_STD_CONSTRUCTOR(CMiniportTopology);
    ~CMiniportTopology();

    IMP_IMiniportTopology;

private:
    PUNKNOWN                m_pAdapterCommon;   /* weak reference */
    PCFILTER_DESCRIPTOR    *m_pFilterDesc;
};

#endif /* _EAD_A2DP_MINIPORTTOPOLOGY_H_ */
