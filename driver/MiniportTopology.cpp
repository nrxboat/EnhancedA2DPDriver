/*=============================================================================
 * MiniportTopology.cpp — the topology miniport implementation.
 *===========================================================================*/

#include "MiniportTopology.h"
#include "Tables.h"

#pragma code_seg("PAGE")

CMiniportTopology::~CMiniportTopology()
{
    PAGED_CODE();
}

NTSTATUS CMiniportTopology::Init
(
    _In_ PUNKNOWN        UnknownAdapter,
    _In_ PRESOURCELIST   ResourceList,
    _In_ PPORTTOPOLOGY   Port
)
{
    UNREFERENCED_PARAMETER(ResourceList);
    UNREFERENCED_PARAMETER(Port);
    PAGED_CODE();

    if (UnknownAdapter == NULL)
    {
        return STATUS_INVALID_PARAMETER;
    }

    m_pAdapterCommon = UnknownAdapter;      /* weak reference */
    m_pFilterDesc = &g_EadTopoFilterDescriptor;

    return STATUS_SUCCESS;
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
