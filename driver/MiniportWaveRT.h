/*=============================================================================
 * MiniportWaveRT.h — the WaveRT miniport and stream classes.
 *
 * Trimmed relative to sysvad's minwavert.h: no offload, no loopback, no
 * keyword detector, no DRM, no tone generator.  What remains is the part the
 * endpoint cannot work without: the stream, the software-maintained position,
 * and the timer-based buffer-completion notification that stands in for
 * hardware.
 *===========================================================================*/

#ifndef _EAD_A2DP_MINIPORTWAVERT_H_
#define _EAD_A2DP_MINIPORTWAVERT_H_

#include "EadA2dp.h"

/*=============================================================================
 * Notification list entry
 *
 * The audio engine registers events; the stream signals them once per
 * notification interval while running.  This is the same mechanism sysvad
 * uses for its WaveRT endpoints.
 *===========================================================================*/
typedef struct _EAD_NOTIFICATION_ENTRY
{
    LIST_ENTRY  ListEntry;
    PKEVENT     NotificationEvent;
} EAD_NOTIFICATION_ENTRY, *PEAD_NOTIFICATION_ENTRY;

class CAudioPump;

/*=============================================================================
 * CMiniportWaveRTStream
 *===========================================================================*/
class CMiniportWaveRTStream :
    public IMiniportWaveRTStreamNotification,
    public CUnknown
{
public:
    DECLARE_STD_UNKNOWN();
    DEFINE_STD_CONSTRUCTOR(CMiniportWaveRTStream);
    ~CMiniportWaveRTStream();

    IMP_IMiniportWaveRTStream;
    IMP_IMiniportWaveRTStreamNotification;

    NTSTATUS Init
    (
        _In_  PCMiniportWaveRT        Miniport,
        _In_  PPORTWAVERTSTREAM       PortStream,
        _In_  ULONG                   Pin,
        _In_  BOOLEAN                 Capture,
        _In_  PKSDATAFORMAT           DataFormat
    );

    /* Bytes consumed since the stream started, freshly computed from the
     * performance counter.  The audio pump reads this to decide how many
     * whole frames are safe to read out of the cyclic buffer. */
    ULONGLONG QueryLinearPosition();

    /* Buffer duration / NotificationCount, in milliseconds: how much audio
     * the engine writes per notification event.  The pump reads ahead of the
     * play position by half of this (see PumpOnce): the engine recycles the
     * region the play cursor has just left, so reading exactly at the play
     * cursor (or behind it) races the overwrite. */
    ULONG QueryNotificationIntervalMs() const { return m_ulNotificationIntervalMs; }

private:
    _Function_class_(EXT_CALLBACK)
    static VOID TimerCallback
    (
        _In_     PEX_TIMER Timer,
        _In_opt_ PVOID     Context
    );

    VOID UpdatePosition(_In_ LONGLONG QpcTicks);
    VOID ResetPosition(_In_ LONGLONG QpcTicks);

    /* friends */
    friend class CMiniportWaveRT;

private:
    PCMiniportWaveRT        m_pMiniport;            /* strong reference */
    PPORTWAVERTSTREAM       m_pPortStream;
    ULONG                   m_ulPin;
    BOOLEAN                 m_bCapture;             /* always FALSE in M1 */
    KSSTATE                 m_KsState;

    /* The stream's format, copied at Init.  nAvgBytesPerSec is the rate at
     * which the (notional) hardware consumes bytes. */
    PWAVEFORMATEXTENSIBLE   m_pWfExt;
    ULONG                   m_ulDmaMovementRate;    /* bytes per second */

    /* The cyclic buffer.  Allocated through the port's IPortWaveRTStream
     * services; mapped so the pump (next milestone) can read it. */
    PMDL                    m_pBufferMdl;
    PVOID                   m_pMappedBuffer;
    ULONG                   m_ulBufferSize;
    ULONG                   m_ulNotificationsPerBuffer;
    ULONG                   m_ulNotificationIntervalMs;

    PEX_TIMER               m_pNotificationTimer;
    LIST_ENTRY              m_NotificationList;

    /* The render path into AVDTP.  Created in Init, started while the stream
     * is RUN, and deleted with the stream. */
    CAudioPump             *m_pPump;

    /* One lock guards the list and everything below it. */
    KSPIN_LOCK              m_PositionLock;

    ULONGLONG               m_ullPlayPosition;          /* buffer-relative */
    ULONGLONG               m_ullWritePosition;         /* equals play here */
    ULONGLONG               m_ullLinearPosition;        /* since stream start */

    /* Time bookkeeping.  Tick timestamps are QPC ticks; only deltas are
     * converted, with fractional remainders carried forward. */
    LARGE_INTEGER           m_liPerfFrequency;
    LONGLONG                m_llPositionQpc;            /* last UpdatePosition */
    ULONGLONG               m_hnsPositionCarry;         /* 100ns remainder    */
    ULONGLONG               m_hnsDisplacementCarry;     /* sub-byte remainder */
    LONGLONG                m_llDpcQpc;                 /* last counted DPC   */
    ULONGLONG               m_hnsDpcCarry;              /* interval remainder */
};

typedef CMiniportWaveRTStream *PCMiniportWaveRTStream;

/*=============================================================================
 * CMiniportWaveRT
 *===========================================================================*/
#pragma code_seg()
class CMiniportWaveRT :
    public IMiniportWaveRT,
    public CUnknown
{
public:
    DECLARE_STD_UNKNOWN();
    DEFINE_STD_CONSTRUCTOR(CMiniportWaveRT);
    ~CMiniportWaveRT();

    IMP_IMiniportWaveRT;

private:
    NTSTATUS ValidateStreamCreate
    (
        _In_ ULONG   Pin,
        _In_ BOOLEAN Capture
    );

    NTSTATUS IsFormatSupported
    (
        _In_ ULONG          Pin,
        _In_ BOOLEAN        Capture,
        _In_ PKSDATAFORMAT  DataFormat
    );

    NTSTATUS StreamCreated
    (
        _In_ ULONG                  Pin,
        _In_ PCMiniportWaveRTStream Stream
    );

    VOID StreamClosed
    (
        _In_ ULONG                  Pin,
        _In_ PCMiniportWaveRTStream Stream
    );

private:
    friend class CMiniportWaveRTStream;

    PUNKNOWN                m_pAdapterCommon;   /* weak reference */
    PCFILTER_DESCRIPTOR    *m_pFilterDesc;
    PCMiniportWaveRTStream  m_pStream;          /* weak; one stream in M1 */
};

#endif /* _EAD_A2DP_MINIPORTWAVERT_H_ */
