/*=============================================================================
 * MiniportTopology.cpp — the topology miniport implementation.
 *===========================================================================*/

#include "MiniportTopology.h"
#include "Adapter.h"
#include "Tables.h"
#include "volume_taper.h"

#pragma code_seg("PAGE")

#define EAD_TOPO_CHANNELS        2u
#define EAD_TOPO_ALL_CHANNELS    0xFFFFFFFFu

static NTSTATUS EadTopoValidateChannel(_In_ PPCPROPERTY_REQUEST Request)
{
    ULONG channel;

    if (Request->Instance == NULL ||
        Request->InstanceSize < sizeof(ULONG)) {
        return STATUS_INVALID_PARAMETER;
    }
    channel = *(PULONG)Request->Instance;
    if (channel >= EAD_TOPO_CHANNELS && channel != EAD_TOPO_ALL_CHANNELS) {
        return STATUS_INVALID_PARAMETER;
    }
    return STATUS_SUCCESS;
}

static NTSTATUS EadTopoValidateValue(_In_ PPCPROPERTY_REQUEST Request,
                                     _In_ ULONG ValueSize)
{
    if (Request->ValueSize == 0) {
        Request->ValueSize = ValueSize;
        return STATUS_BUFFER_OVERFLOW;
    }
    if (Request->ValueSize < ValueSize) {
        Request->ValueSize = 0;
        return STATUS_BUFFER_TOO_SMALL;
    }
    if (Request->Value == NULL) {
        Request->ValueSize = 0;
        return STATUS_INVALID_PARAMETER;
    }
    return STATUS_SUCCESS;
}

/* Shared BASICSUPPORT body for the volume and mute nodes: a VT-typed
 * description plus one stepped-range member per channel.  Volume passes
 * the taper range/step; mute passes the 0..1 on/off range. */
static NTSTATUS EadTopoBasicSupport(_In_ PPCPROPERTY_REQUEST Request,
                                    _In_ USHORT VtId,
                                    _In_ LONG SignedMin,
                                    _In_ LONG SignedMax,
                                    _In_ LONG Step)
{
    const ULONG access = KSPROPERTY_TYPE_GET | KSPROPERTY_TYPE_SET |
                         KSPROPERTY_TYPE_BASICSUPPORT;
    const ULONG fullSize = sizeof(KSPROPERTY_DESCRIPTION) +
                           sizeof(KSPROPERTY_MEMBERSHEADER) +
                           sizeof(KSPROPERTY_STEPPING_LONG) *
                               EAD_TOPO_CHANNELS;

    if (Request->Value == NULL) {
        Request->ValueSize = 0;
        return STATUS_INVALID_PARAMETER;
    }
    if (Request->ValueSize >= sizeof(KSPROPERTY_DESCRIPTION)) {
        PKSPROPERTY_DESCRIPTION desc =
            (PKSPROPERTY_DESCRIPTION)Request->Value;

        desc->AccessFlags = access;
        desc->DescriptionSize = fullSize;
        desc->PropTypeSet.Set = KSPROPTYPESETID_General;
        desc->PropTypeSet.Id = VtId;
        desc->PropTypeSet.Flags = 0;
        desc->MembersListCount = 1;
        desc->Reserved = 0;

        if (Request->ValueSize >= fullSize) {
            PKSPROPERTY_MEMBERSHEADER members =
                (PKSPROPERTY_MEMBERSHEADER)(desc + 1);
            PKSPROPERTY_STEPPING_LONG range =
                (PKSPROPERTY_STEPPING_LONG)(members + 1);
            ULONG i;

            members->MembersFlags = KSPROPERTY_MEMBER_STEPPEDRANGES;
            members->MembersSize = sizeof(KSPROPERTY_STEPPING_LONG);
            members->MembersCount = EAD_TOPO_CHANNELS;
            members->Flags = KSPROPERTY_MEMBER_FLAG_BASICSUPPORT_MULTICHANNEL;
            for (i = 0; i < EAD_TOPO_CHANNELS; i++) {
                range[i].Bounds.SignedMinimum = SignedMin;
                range[i].Bounds.SignedMaximum = SignedMax;
                range[i].SteppingDelta = (ULONG)Step;
                range[i].Reserved = 0;
            }
            Request->ValueSize = fullSize;
        } else {
            Request->ValueSize = sizeof(KSPROPERTY_DESCRIPTION);
        }
        return STATUS_SUCCESS;
    }
    if (Request->ValueSize >= sizeof(ULONG)) {
        *(PULONG)Request->Value = access;
        Request->ValueSize = sizeof(ULONG);
        return STATUS_SUCCESS;
    }
    Request->ValueSize = 0;
    return STATUS_BUFFER_TOO_SMALL;
}

CMiniportTopology::~CMiniportTopology()
{
    PAGED_CODE();

    if (m_pAdapter != NULL) {
        m_pAdapter->UnregisterVolumeNotify(this);
        m_pAdapter->UnregisterLinkNotify(this);
    }
    EAD_SAFE_RELEASE(m_pPortEvents);
    EAD_SAFE_RELEASE(m_pAdapterCommon);
}

NTSTATUS CMiniportTopology::Init
(
    _In_ PUNKNOWN        UnknownAdapter,
    _In_ PRESOURCELIST   ResourceList,
    _In_ PPORTTOPOLOGY   Port
)
{
    UNREFERENCED_PARAMETER(ResourceList);
    PAGED_CODE();


    if (UnknownAdapter == NULL || Port == NULL)
    {
        return STATUS_INVALID_PARAMETER;
    }

    /* Strong reference: the jack/volume notify thunks and destructor reach
     * the adapter common, and the FDO remove path releases its own reference
     * before PortCls tears the topology subdevice down. */
    m_pAdapterCommon = UnknownAdapter;
    m_pAdapterCommon->AddRef();
    /* PortCls hands us the adapter common's non-delegating IUnknown, whose
     * address equals the CAdapterCommon object; the static_cast relies on
     * that PortCls convention (see PcNewAdapterCommon / InstallSubdevice). */
    m_pAdapter = static_cast<CAdapterCommon *>(UnknownAdapter);
    m_pFilterDesc = &g_EadTopoFilterDescriptor;
    m_pPortEvents = NULL;

    if (NT_SUCCESS(Port->QueryInterface(IID_IPortEvents,
                                        (PVOID *)&m_pPortEvents))) {
        m_pAdapter->RegisterVolumeNotify(this, VolumeNotifyThunk);
        m_pAdapter->RegisterLinkNotify(this, LinkNotifyThunk);
        m_pAdapter->NoteTopoPortEvents(TRUE);
    } else {
        m_pAdapter->NoteTopoPortEvents(FALSE);
    }

    return STATUS_SUCCESS;
}

VOID CMiniportTopology::VolumeNotifyThunk(_In_opt_ PVOID Context)
{
    CMiniportTopology *self = (CMiniportTopology *)Context;

    if (self == NULL || self->m_pPortEvents == NULL) {
        return;
    }
    self->m_pPortEvents->GenerateEventList(
        const_cast<GUID *>(&KSEVENTSETID_AudioControlChange),
        KSEVENT_CONTROL_CHANGE, FALSE, 0, TRUE, EAD_NODE_TOPO_VOLUME);
    self->m_pPortEvents->GenerateEventList(
        const_cast<GUID *>(&KSEVENTSETID_AudioControlChange),
        KSEVENT_CONTROL_CHANGE, FALSE, 0, TRUE, EAD_NODE_TOPO_MUTE);
}

VOID CMiniportTopology::LinkNotifyThunk(_In_opt_ PVOID Context,
                                        _In_ BOOLEAN Connected)
{
    CMiniportTopology *self = (CMiniportTopology *)Context;

    UNREFERENCED_PARAMETER(Connected);
    if (self == NULL || self->m_pPortEvents == NULL) {
        return;
    }
    self->m_pPortEvents->GenerateEventList(
        const_cast<GUID *>(&KSEVENTSETID_PinCapsChange),
        KSEVENT_PINCAPS_JACKINFOCHANGE, TRUE, EAD_PIN_TOPO_LINEOUT, FALSE, 0);
}

NTSTATUS CMiniportTopology::VolumePropertyHandler(
    _In_ PPCPROPERTY_REQUEST PropertyRequest)
{
    NTSTATUS status;

    if (PropertyRequest == NULL || m_pAdapter == NULL) {
        return STATUS_INVALID_PARAMETER;
    }
    if (PropertyRequest->Verb & KSPROPERTY_TYPE_BASICSUPPORT) {
        return EadTopoBasicSupport(PropertyRequest, VT_I4,
                                    EAD_VOLUME_MIN_LEVEL,
                                    EAD_VOLUME_MAX_LEVEL,
                                    EAD_VOLUME_STEP_LEVEL);
    }
    status = EadTopoValidateChannel(PropertyRequest);
    if (!NT_SUCCESS(status)) {
        return status;
    }
    status = EadTopoValidateValue(PropertyRequest, sizeof(LONG));
    if (!NT_SUCCESS(status)) {
        return status;
    }
    if (PropertyRequest->Verb & KSPROPERTY_TYPE_GET) {
        LONG level = 0;
        BOOLEAN muted = FALSE;

        m_pAdapter->GetEndpointVolume(&level, &muted);
        *(PLONG)PropertyRequest->Value = level;
        PropertyRequest->ValueSize = sizeof(LONG);
        return STATUS_SUCCESS;
    }
    if (PropertyRequest->Verb & KSPROPERTY_TYPE_SET) {
        LONG level = *(PLONG)PropertyRequest->Value;
        LONG current = 0;
        BOOLEAN muted = FALSE;

        m_pAdapter->GetEndpointVolume(&current, &muted);
        m_pAdapter->SetEndpointVolumeFromHost(level, muted);
        return STATUS_SUCCESS;
    }
    return STATUS_INVALID_DEVICE_REQUEST;
}

NTSTATUS CMiniportTopology::MutePropertyHandler(
    _In_ PPCPROPERTY_REQUEST PropertyRequest)
{
    NTSTATUS status;

    if (PropertyRequest == NULL || m_pAdapter == NULL) {
        return STATUS_INVALID_PARAMETER;
    }
    if (PropertyRequest->Verb & KSPROPERTY_TYPE_BASICSUPPORT) {
        return EadTopoBasicSupport(PropertyRequest, VT_BOOL, 0, 1, 1);
    }
    status = EadTopoValidateChannel(PropertyRequest);
    if (!NT_SUCCESS(status)) {
        return status;
    }
    status = EadTopoValidateValue(PropertyRequest, sizeof(BOOL));
    if (!NT_SUCCESS(status)) {
        return status;
    }
    if (PropertyRequest->Verb & KSPROPERTY_TYPE_GET) {
        LONG level = 0;
        BOOLEAN muted = FALSE;

        m_pAdapter->GetEndpointVolume(&level, &muted);
        *(PBOOL)PropertyRequest->Value = muted ? TRUE : FALSE;
        PropertyRequest->ValueSize = sizeof(BOOL);
        return STATUS_SUCCESS;
    }
    if (PropertyRequest->Verb & KSPROPERTY_TYPE_SET) {
        LONG level = 0;
        BOOLEAN muted = FALSE;

        m_pAdapter->GetEndpointVolume(&level, &muted);
        m_pAdapter->SetEndpointVolumeFromHost(level,
                                              *(PBOOL)PropertyRequest->Value
                                                  ? TRUE : FALSE);
        return STATUS_SUCCESS;
    }
    return STATUS_INVALID_DEVICE_REQUEST;
}

/* Shared KSEVENT_CONTROL_CHANGE entry: both the volume and mute nodes use
 * the same event set/item, so one handler adds either registration to the
 * port's event list. */
NTSTATUS CMiniportTopology::ControlChangeEventHandler(
    _In_ PPCEVENT_REQUEST EventRequest)
{
    if (EventRequest == NULL) {
        return STATUS_INVALID_PARAMETER;
    }
    if (EventRequest->Verb == PCEVENT_VERB_ADD &&
        m_pPortEvents != NULL) {
        m_pPortEvents->AddEventToEventList(EventRequest->EventEntry);
    }
    return STATUS_SUCCESS;
}

/* Filter-level KSPROPSETID_Jack handlers.  Windows queries the line-out
 * pin's KSJACK_DESCRIPTION and treats IsConnected=FALSE as "unplugged";
 * KSEVENT_PINCAPS_JACKINFOCHANGE wakes the audio service when the Bluetooth
 * ACL link appears/disappears. */
static ULONG EadTopoJackPinId(_In_ PPCPROPERTY_REQUEST Request)
{
    if (Request == NULL || Request->Instance == NULL) {
        return (ULONG)-1;
    }
    /* Standard KSP_PIN instance; accept a bare PinId too (PortCls has used
     * both shapes for filter-level properties). */
    if (Request->InstanceSize >= sizeof(KSP_PIN)) {
        return ((PKSP_PIN)Request->Instance)->PinId;
    }
    if (Request->InstanceSize >= sizeof(ULONG)) {
        return *(PULONG)Request->Instance;
    }
    return (ULONG)-1;
}

static NTSTATUS EadTopoJackBasicSupport(_In_ PPCPROPERTY_REQUEST Request)
{
    if (Request->ValueSize == 0) {
        Request->ValueSize = sizeof(KSPROPERTY_DESCRIPTION);
        return STATUS_BUFFER_OVERFLOW;
    }
    if (Request->ValueSize < sizeof(KSPROPERTY_DESCRIPTION) ||
        Request->Value == NULL) {
        Request->ValueSize = 0;
        return STATUS_BUFFER_TOO_SMALL;
    }
    {
        PKSPROPERTY_DESCRIPTION desc =
            (PKSPROPERTY_DESCRIPTION)Request->Value;

        desc->AccessFlags = KSPROPERTY_TYPE_GET | KSPROPERTY_TYPE_BASICSUPPORT;
        desc->DescriptionSize = sizeof(KSPROPERTY_DESCRIPTION);
        desc->PropTypeSet.Set = KSPROPTYPESETID_General;
        desc->PropTypeSet.Id = VT_ILLEGAL;
        desc->PropTypeSet.Flags = 0;
        desc->MembersListCount = 0;
        desc->Reserved = 0;
        Request->ValueSize = sizeof(KSPROPERTY_DESCRIPTION);
    }
    return STATUS_SUCCESS;
}

NTSTATUS CMiniportTopology::JackPropertyHandler(
    _In_ PPCPROPERTY_REQUEST PropertyRequest,
    _In_ BOOLEAN Description2)
{
    ULONG pinId;

    if (PropertyRequest == NULL || m_pAdapter == NULL) {
        return STATUS_INVALID_PARAMETER;
    }
    if (PropertyRequest->Verb & KSPROPERTY_TYPE_BASICSUPPORT) {
        return EadTopoJackBasicSupport(PropertyRequest);
    }
    if (!(PropertyRequest->Verb & KSPROPERTY_TYPE_GET)) {
        return STATUS_INVALID_DEVICE_REQUEST;
    }
    pinId = EadTopoJackPinId(PropertyRequest);
    if (pinId != EAD_PIN_TOPO_LINEOUT) {
        return STATUS_INVALID_DEVICE_REQUEST;
    }
    {
        ULONG cbNeeded = sizeof(KSMULTIPLE_ITEM) +
                         (Description2 ? sizeof(KSJACK_DESCRIPTION2)
                                       : sizeof(KSJACK_DESCRIPTION));

        if (PropertyRequest->ValueSize == 0) {
            PropertyRequest->ValueSize = cbNeeded;
            return STATUS_BUFFER_OVERFLOW;
        }
        if (PropertyRequest->ValueSize < cbNeeded ||
            PropertyRequest->Value == NULL) {
            PropertyRequest->ValueSize = 0;
            return STATUS_BUFFER_TOO_SMALL;
        }
        {
            PKSMULTIPLE_ITEM item = (PKSMULTIPLE_ITEM)PropertyRequest->Value;

            item->Size = cbNeeded;
            item->Count = 1;
            if (Description2) {
                PKSJACK_DESCRIPTION2 desc =
                    (PKSJACK_DESCRIPTION2)(item + 1);

                RtlZeroMemory(desc, sizeof(*desc));
                desc->DeviceStateInfo = 0;
                desc->JackCapabilities = JACKDESC2_PRESENCE_DETECT_CAPABILITY;
            } else {
                PKSJACK_DESCRIPTION desc =
                    (PKSJACK_DESCRIPTION)(item + 1);

                RtlZeroMemory(desc, sizeof(*desc));
                desc->ChannelMapping = KSAUDIO_SPEAKER_STEREO;
                desc->Color = 0;
                desc->ConnectionType = eConnTypeOtherDigital;
                desc->GeoLocation = eGeoLocBottom;
                desc->GenLocation = eGenLocPrimaryBox;
                desc->PortConnection = ePortConnJack;
                desc->IsConnected =
                    m_pAdapter->IsLinkConnected() ? TRUE : FALSE;
            }
        }
        PropertyRequest->ValueSize = cbNeeded;
    }
    return STATUS_SUCCESS;
}

NTSTATUS CMiniportTopology::FilterPropertyHandler(
    _In_ PPCPROPERTY_REQUEST PropertyRequest)
{
    if (PropertyRequest == NULL ||
        PropertyRequest->PropertyItem == NULL) {
        return STATUS_INVALID_PARAMETER;
    }
    switch (PropertyRequest->PropertyItem->Id) {
    case KSPROPERTY_JACK_DESCRIPTION:
        return JackPropertyHandler(PropertyRequest, FALSE);
    case KSPROPERTY_JACK_DESCRIPTION2:
        return JackPropertyHandler(PropertyRequest, TRUE);
    default:
        return STATUS_INVALID_DEVICE_REQUEST;
    }
}

NTSTATUS CMiniportTopology::JackInfoEventHandler(
    _In_ PPCEVENT_REQUEST EventRequest)
{
    if (EventRequest == NULL) {
        return STATUS_INVALID_PARAMETER;
    }
    if (EventRequest->Verb == PCEVENT_VERB_ADD &&
        m_pPortEvents != NULL) {
        m_pPortEvents->AddEventToEventList(EventRequest->EventEntry);
    }
    return STATUS_SUCCESS;
}

NTSTATUS EadTopoVolumePropertyHandler(_In_ PPCPROPERTY_REQUEST PropertyRequest)
{
    CMiniportTopology *self;

    if (PropertyRequest == NULL || PropertyRequest->MajorTarget == NULL) {
        return STATUS_INVALID_PARAMETER;
    }
    self = reinterpret_cast<CMiniportTopology *>(PropertyRequest->MajorTarget);
    return self->VolumePropertyHandler(PropertyRequest);
}

NTSTATUS EadTopoMutePropertyHandler(_In_ PPCPROPERTY_REQUEST PropertyRequest)
{
    CMiniportTopology *self;

    if (PropertyRequest == NULL || PropertyRequest->MajorTarget == NULL) {
        return STATUS_INVALID_PARAMETER;
    }
    self = reinterpret_cast<CMiniportTopology *>(PropertyRequest->MajorTarget);
    return self->MutePropertyHandler(PropertyRequest);
}

NTSTATUS EadTopoControlChangeEventHandler(_In_ PPCEVENT_REQUEST EventRequest)
{
    CMiniportTopology *self;

    if (EventRequest == NULL || EventRequest->MajorTarget == NULL) {
        return STATUS_INVALID_PARAMETER;
    }
    self = reinterpret_cast<CMiniportTopology *>(EventRequest->MajorTarget);
    return self->ControlChangeEventHandler(EventRequest);
}

NTSTATUS EadTopoFilterPropertyHandler(_In_ PPCPROPERTY_REQUEST PropertyRequest)
{
    CMiniportTopology *self;

    if (PropertyRequest == NULL || PropertyRequest->MajorTarget == NULL) {
        return STATUS_INVALID_PARAMETER;
    }
    self = reinterpret_cast<CMiniportTopology *>(PropertyRequest->MajorTarget);
    return self->FilterPropertyHandler(PropertyRequest);
}

NTSTATUS EadTopoJackInfoEventHandler(_In_ PPCEVENT_REQUEST EventRequest)
{
    CMiniportTopology *self;

    if (EventRequest == NULL || EventRequest->MajorTarget == NULL) {
        return STATUS_INVALID_PARAMETER;
    }
    self = reinterpret_cast<CMiniportTopology *>(EventRequest->MajorTarget);
    return self->JackInfoEventHandler(EventRequest);
}

STDMETHODIMP_(NTSTATUS) CMiniportTopology::GetDescription
(
    _Out_ PPCFILTER_DESCRIPTOR * OutFilterDescriptor
)
{
    PAGED_CODE();
    ASSERT(OutFilterDescriptor);

    *OutFilterDescriptor = m_pFilterDesc;
    return STATUS_SUCCESS;
}

STDMETHODIMP_(NTSTATUS) CMiniportTopology::DataRangeIntersection
(
    _In_  ULONG        PinId,
    _In_  PKSDATARANGE ClientDataRange,
    _In_  PKSDATARANGE MyDataRange,
    _In_  ULONG        OutputBufferLength,
    _Out_writes_bytes_to_opt_(OutputBufferLength, *ResultantFormatLength)
          PVOID        ResultantFormat,
    _Out_ PULONG       ResultantFormatLength
)
{
    UNREFERENCED_PARAMETER(PinId);
    UNREFERENCED_PARAMETER(MyDataRange);
    PAGED_CODE();

    /* The topology exposes only analog bridge pins with the NONE specifier.
     * The intersection of two such ranges is the range itself. */
    if (!IsEqualGUIDAligned(ClientDataRange->Specifier, KSDATAFORMAT_SPECIFIER_NONE))
    {
        return STATUS_NOT_IMPLEMENTED;
    }

    if (ResultantFormat == NULL)
    {
        return STATUS_INVALID_PARAMETER;
    }

    if (OutputBufferLength == 0)
    {
        *ResultantFormatLength = sizeof(KSDATARANGE);
        return STATUS_BUFFER_OVERFLOW;
    }
    if (OutputBufferLength < sizeof(KSDATARANGE))
    {
        return STATUS_BUFFER_TOO_SMALL;
    }

    *ResultantFormatLength = sizeof(KSDATARANGE);
    RtlCopyMemory(ResultantFormat, ClientDataRange, sizeof(KSDATARANGE));

    return STATUS_SUCCESS;
}

#pragma code_seg()

STDMETHODIMP_(NTSTATUS) CMiniportTopology::NonDelegatingQueryInterface
(
    _In_          REFIID  Interface,
    _COM_Outptr_  PVOID * Object
)
{
    ASSERT(Object);

    if (IsEqualGUIDAligned(Interface, IID_IUnknown) ||
        IsEqualGUIDAligned(Interface, EAD_IID_KernelIUnknown) ||
        IsEqualGUIDAligned(Interface, IID_IMiniport) ||
        IsEqualGUIDAligned(Interface, IID_IMiniportTopology))
    {
        *Object = PVOID(PMINIPORTTOPOLOGY(this));
    }
    else
    {
        *Object = NULL;
    }

    if (*Object != NULL)
    {
        ((PUNKNOWN)(*Object))->AddRef();
    }

    return (*Object != NULL) ? STATUS_SUCCESS : STATUS_INVALID_PARAMETER;
}

/*=============================================================================
 * Factory
 *===========================================================================*/

NTSTATUS CreateMiniportTopology(_Out_ PUNKNOWN *Unknown, _In_ PUNKNOWN AdapterCommon)
{
    PAGED_CODE();

    if (Unknown == NULL || AdapterCommon == NULL)
    {
        return STATUS_INVALID_PARAMETER;
    }

    CMiniportTopology *miniport = new (POOL_FLAG_NON_PAGED, EAD_POOLTAG) CMiniportTopology(NULL);
    if (miniport == NULL)
    {
        return STATUS_INSUFFICIENT_RESOURCES;
    }

    miniport->AddRef();     /* the reference returned to the caller */
    *Unknown = PUNKNOWN(PMINIPORTTOPOLOGY(miniport));

    return STATUS_SUCCESS;
}
