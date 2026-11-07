/*
 * Copyright (C) 2019-2022 Red Hat, Inc.
 *
 * Written By: Vadim Rozenfeld <vrozenfe@redhat.com>
 *
 * Redistribution and use in source and binary forms, with or without
 * modification, are permitted provided that the following conditions
 * are met :
 * 1. Redistributions of source code must retain the above copyright
 *    notice, this list of conditions and the following disclaimer.
 * 2. Redistributions in binary form must reproduce the above copyright
 *    notice, this list of conditions and the following disclaimer in the
 *    documentation and / or other materials provided with the distribution.
 * 3. Neither the names of the copyright holders nor the names of their contributors
 *    may be used to endorse or promote products derived from this software
 *    without specific prior written permission.
 * THIS SOFTWARE IS PROVIDED BY THE COPYRIGHT HOLDERS AND CONTRIBUTORS ``AS IS'' AND
 * ANY EXPRESS OR IMPLIED WARRANTIES, INCLUDING, BUT NOT LIMITED TO, THE
 * IMPLIED WARRANTIES OF MERCHANTABILITY AND FITNESS FOR A PARTICULAR PURPOSE
 * ARE DISCLAIMED.IN NO EVENT SHALL THE COPYRIGHT HOLDERS OR CONTRIBUTORS BE LIABLE
 * FOR ANY DIRECT, INDIRECT, INCIDENTAL, SPECIAL, EXEMPLARY, OR CONSEQUENTIAL
 * DAMAGES (INCLUDING, BUT NOT LIMITED TO, PROCUREMENT OF SUBSTITUTE GOODS
 * OR SERVICES; LOSS OF USE, DATA, OR PROFITS; OR BUSINESS INTERRUPTION)
 * HOWEVER CAUSED AND ON ANY THEORY OF LIABILITY, WHETHER IN CONTRACT, STRICT
 * LIABILITY, OR TORT (INCLUDING NEGLIGENCE OR OTHERWISE) ARISING IN ANY WAY
 * OUT OF THE USE OF THIS SOFTWARE, EVEN IF ADVISED OF THE POSSIBILITY OF
 * SUCH DAMAGE.
 */

#pragma once

#include "viogpu.h"
#include "display_timing.h"
#include "vblank_cadence.h"
#include "fence_publication.h"
#include "activation_trace.h"
#include "child_descriptor.h"
#include "mmio_flip.h"
#include "viogpu_queue.h"
#include "viogpu_native_scanout_mode.h"
#include "viogpu_native_diagnostic_mode.h"
#include "edid_hdr.h"

/* Source-mode pixel formats that carry more than eight bits per component, so
 * the framebuffer keeps the mode's own storage instead of the SDR baseline's
 * X8R8G8B8. Ten-bit storage is PQ; canonical scRGB half floats exist only in a
 * build that implements their transform. */
inline BOOLEAN VioGpuIsHighPrecisionSourceFormat(D3DDDIFORMAT format)
{
#if (DXGKDDI_INTERFACE_VERSION >= DXGKDDI_INTERFACE_VERSION_WDDM2_3)
    if (format == D3DDDIFMT_A2B10G10R10 || format == D3DDDIFMT_A2R10G10B10)
    {
        return TRUE;
    }
#if defined(VIOGPU_CANONICAL_FP16_SCANOUT)
    if (format == D3DDDIFMT_A16B16G16R16F)
    {
        return TRUE;
    }
#endif
    return FALSE;
#else
    UNREFERENCED_PARAMETER(format);
    return FALSE;
#endif
}

/* The Host colour tag a source-mode format must carry. Ten-bit storage is PQ
 * in its own container; canonical scRGB is half floats that the Host transforms
 * into BT.2020 PQ, so both require admitted PQ output but declare different
 * storage. Returns FALSE for the eight-bit baseline, which carries no tag. */
inline BOOLEAN VioGpuSourceColorTag(D3DDDIFORMAT format, UINT *wireFormat, UINT *encoding)
{
#if (DXGKDDI_INTERFACE_VERSION >= DXGKDDI_INTERFACE_VERSION_WDDM2_3)
    if (wireFormat == NULL || encoding == NULL)
    {
        return FALSE;
    }
    if (format == D3DDDIFMT_A2B10G10R10)
    {
        *wireFormat = VIOGPU_DISPLAY_FORMAT_AB30;
        *encoding = VIOGPU_DISPLAY_COLOR_PQ;
        return TRUE;
    }
    if (format == D3DDDIFMT_A2R10G10B10)
    {
        *wireFormat = VIOGPU_DISPLAY_FORMAT_AR30;
        *encoding = VIOGPU_DISPLAY_COLOR_PQ;
        return TRUE;
    }
#if defined(VIOGPU_CANONICAL_FP16_SCANOUT)
    if (format == D3DDDIFMT_A16B16G16R16F)
    {
        *wireFormat = VIOGPU_DISPLAY_FORMAT_AB4H;
        *encoding = VIOGPU_DISPLAY_ENCODING_SCRGB;
        return TRUE;
    }
#endif
    return FALSE;
#else
    UNREFERENCED_PARAMETER(format);
    UNREFERENCED_PARAMETER(wireFormat);
    UNREFERENCED_PARAMETER(encoding);
    return FALSE;
#endif
}

#pragma pack(push)
#pragma pack(1)

typedef struct
{
    UINT DriverStarted : 1;
    UINT HardwareInit : 1;
    UINT PointerEnabled : 1;
    UINT VgaDevice : 1;
    UINT FlexResolution : 1;
    UINT UsePhysicalMemory : 1;
    UINT UsePresentProgress : 1;
    UINT RenderOnly : 1;
    UINT GuestBlobScanout : 1;
    /* Scan out the creator's shared native texture instead of the primary's
     * own allocation, so the compositor need not copy its frame there. */
    UINT ZeroCopyScanout : 1;
    /* Allocate the standard primary itself from host Android gralloc and map
     * that same backing through the guest BAR.  This is deliberately separate
     * from ZeroCopyScanout, which uses the native-context ShareKey path. */
    UINT NativeAhbScanout : 1;
    UINT NativeScanoutGeometryDiagnostic : 1;
    UINT Unused : 21;
} DRIVER_STATUS_FLAG;

#pragma pack(pop)

typedef struct _CURRENT_MODE
{
    DXGK_DISPLAY_INFORMATION DispInfo;
    D3DKMDT_VIDPN_PRESENT_PATH_ROTATION Rotation;
    D3DKMDT_VIDPN_PRESENT_PATH_SCALING Scaling;
    UINT SrcModeWidth;
    UINT SrcModeHeight;
    struct _CURRENT_MODE_FLAGS
    {
        UINT SourceNotVisible : 1;
        UINT FullscreenPresent : 1;
        UINT FrameBufferIsActive : 1;
        UINT DoNotMapOrUnmap : 1;
        UINT IsInternal : 1;
        UINT Unused : 27;
    } Flags;

    PVOID FrameBuffer;
    PVOID RamFrameBuffer;
} CURRENT_MODE;

class VioGpuDod;

enum VIOGPU_NATIVE_START_DETAIL : DWORD
{
    VioGpuNativeStartDetailNone = 0,
    VioGpuNativeStartDetailMissingVirgl = 1U << 0,
    VioGpuNativeStartDetailMissingResourceBlob = 1U << 1,
    VioGpuNativeStartDetailMissingContextInit = 1U << 2,
    VioGpuNativeStartDetailMissingGuestHandle = 1U << 3,
    VioGpuNativeStartDetailInvalidWireVersion = 1U << 8,
    VioGpuNativeStartDetailInvalidContextType = 1U << 9,
    VioGpuNativeStartDetailInvalidPadding = 1U << 10,
    VioGpuNativeStartDetailInvalidMsmVersion = 1U << 11,
    VioGpuNativeStartDetailInvalidPriorities = 1U << 12,
    VioGpuNativeStartDetailInvalidVaStart = 1U << 13,
    VioGpuNativeStartDetailInvalidVaSize = 1U << 14,
    VioGpuNativeStartDetailInvalidVaRange = 1U << 15,
};

#if defined(VIOGPU_NATIVE_CONTEXT)
enum : UINT
{
    VioGpuNativeFenceTrackerCapacity = 4096,
    /* Power of two: the trace ring masks with (capacity - 1). */
    VioGpuFenceTraceCapacity = 1024,
    /* Fence trace event codes.  Paging and render submissions share
     * m_NativeSubmittedFence, so a paging fence that fails the strictly-greater
     * test is dropped and never reported to VidMm; these codes make that
     * visible in a kernel dump. */
    VioGpuFenceTraceRenderSubmit = 1,
    VioGpuFenceTraceRenderReject = 2,
    VioGpuFenceTraceRetire = 3,
    VioGpuFenceTraceRetireMiss = 4,
    VioGpuFenceTracePagingQueue = 5,
    VioGpuFenceTracePagingDrop = 6,
    /* Gate that refused an aperture paging operation.  MapApertureAllocation
     * has several failure exits and every one of them used to leave
     * DxgkDdiBuildPagingBuffer answering STATUS_GRAPHICS_ALLOCATION_BUSY, so
     * the dump could not say which one fired. */
    VioGpuApertureStageMapArguments = 1,
    VioGpuApertureStageMapLifecycle = 2,
    VioGpuApertureStageMapSnapshot = 3,
    VioGpuApertureStageMapPageState = 4,
    VioGpuApertureStageMapValidate = 5,
    VioGpuApertureStageMapPlacement = 6,
    VioGpuApertureStageMapBacking = 7,
    VioGpuApertureStageMapHost = 8,
    VioGpuApertureStageUnmap = 9,
    VioGpuApertureStageDispatch = 10,
    VioGpuApertureStageSoftware = 11,
    VioGpuApertureStageUnmapArguments = 12,
    VioGpuApertureStageUnmapLifecycle = 13,
    VioGpuApertureStageUnmapSnapshot = 14,
    VioGpuApertureStageUnmapValidate = 15,
    VioGpuApertureStageUnmapPageState = 16,
    VioGpuApertureStageUnmapHost = 17,
    VioGpuApertureStageUnmapScanout = 18,
    VioGpuApertureStageUnmapStandard = 19,
    VioGpuApertureStageUnmapIdle = 20,
    /* Both paths can return INSUFFICIENT_RESOURCES. Keep the first refusal
     * distinguishable without mistaking the later reset for its cause.
     * Detail records the allocation's page count for these two stages. */
    VioGpuApertureStageMapBackingEntries = 21,
    VioGpuApertureStageMapCpuMapping = 22,
    VioGpuNativeContextDestroyDiagnosticSlotCount = 64,
};

enum VIOGPU_2D_DESTROY_FAILURE_STAGE : ULONG
{
    VioGpu2DDestroyArguments = 1,
    VioGpu2DDestroyRundown,
    VioGpu2DDestroyAdapter,
    VioGpu2DDestroyLedger,
    VioGpu2DDestroyReconcile,
    VioGpu2DDestroyUnmap,
    VioGpu2DDestroyUnref,
};

typedef struct viogpu_2d_destroy_diagnostic
{
    ULONG Stage;
    ULONG Result;
    ULONG ResourceId;
    ULONG ResourceState;
    ULONG ResourceGenerationLow;
    ULONG ResourceGenerationHigh;
    ULONG AdapterGenerationLow;
    ULONG AdapterGenerationHigh;
    ULONG TimeLow;
    ULONG TimeHigh;
} VIOGPU_2D_DESTROY_DIAGNOSTIC;

typedef struct viogpu_reset_request_diagnostic
{
    ULONG CallerRva;
    ULONG HardwareState;
    ULONG TimeLow;
    ULONG TimeHigh;
} VIOGPU_RESET_REQUEST_DIAGNOSTIC;

/* Pack the two facts that separate the four ways stage 8 (MapHost) can fail,
 * into the single detail DWORD the aperture recorder carries.  Decoding:
 *   result   = detail >> 28
 *   second   = (detail >> 27) & 1     ownership retained / backing attached
 *   sizeKiB  = detail & 0x07FFFFFF
 * Size is included because create_udmabuf returns EINVAL both for a bad
 * argument and for exceeding size_limit_mb, and only the size tells them apart.
 * Only the first aperture failure latches detail, which is the one that matters:
 * the rest are VidMm retrying the same allocation. */
/* Sentinel for "stage 8 was reached without any host call", so the submission
 * gate refusing is not mistaken for a host verdict.  0xF cannot collide with a
 * VIOGPU_HOST_CONTEXT_RESULT, which is a small enumeration. */
enum
{
    VioGpuApertureHostDetailNoSubmission = 0xF,
};

inline DWORD VioGpuPackApertureHostDetail(_In_ LONG result, _In_ BOOLEAN secondCondition, _In_ SIZE_T backingSize)
{
    DWORD packed = static_cast<DWORD>((static_cast<ULONG>(result) & 0xF) << 28);
    if (secondCondition)
    {
        packed |= 0x08000000U;
    }
    return packed | static_cast<DWORD>((backingSize >> 10) & 0x07FFFFFFU);
}

enum VIOGPU_NATIVE_START_STAGE : DWORD
{
    VioGpuNativeStartEntered = 0x0100,
    VioGpuNativeStartPreconditions = 0x0110,
    VioGpuNativeStartDeviceInformation = 0x0120,
    VioGpuNativeStartHardwareIdentity = 0x0130,
    VioGpuNativeStartAdapterAllocation = 0x0140,
    VioGpuNativeStartRegistryConfiguration = 0x0150,
    VioGpuNativeStartBeginInitialization = 0x0200,
    VioGpuNativeStartPciResources = 0x0210,
    VioGpuNativeStartVirtioPreconditions = 0x0300,
    VioGpuNativeStartVirtioDevice = 0x0310,
    VioGpuNativeStartVirtioVersion = 0x0320,
    VioGpuNativeStartVirtioNativeFeatures = 0x0330,
    VioGpuNativeStartVirtioSetFeatures = 0x0340,
    VioGpuNativeStartVirtioFindQueues = 0x0350,
    VioGpuNativeStartVirtioQueueObjects = 0x0360,
    VioGpuNativeStartVirtioQueueBacklog = 0x0370,
    VioGpuNativeStartVirtioConfig = 0x0380,
    VioGpuNativeStartHostVisibleRegion = 0x0400,
    VioGpuNativeStartQueueBuffer = 0x0410,
    VioGpuNativeStartResourceIds = 0x0420,
    VioGpuNativeStartQueueInterrupts = 0x0430,
    VioGpuNativeStartDriverReady = 0x0440,
    VioGpuNativeStartSynchronousRequests = 0x0450,
    VioGpuNativeStartCapsetFeatureState = 0x0500,
    VioGpuNativeStartCapsetCount = 0x0510,
    VioGpuNativeStartCapsetInfoQuery = 0x0520,
    VioGpuNativeStartCapsetInfoUnique = 0x0530,
    VioGpuNativeStartCapsetInfoLayout = 0x0540,
    VioGpuNativeStartCapsetPayloadQuery = 0x0550,
    VioGpuNativeStartCapsetPayloadValidation = 0x0560,
    VioGpuNativeStartCapsetPublish = 0x0570,
    VioGpuNativeStartModeList = 0x0600,
    VioGpuNativeStartFrameSegment = 0x0610,
    VioGpuNativeStartCursorSegment = 0x0620,
    VioGpuNativeStartWorkThread = 0x0700,
    VioGpuNativeStartCompleteInitialization = 0x0710,
    VioGpuNativeStartHardwareInformation = 0x0800,
    VioGpuNativeStartPostDisplayOwnership = 0x0810,
    VioGpuNativeStartFinalState = 0x0820,
    VioGpuNativeStartComplete = 0x0FFF,
};

/* Which condition made VioGpuAdapter::QueryNativeContextReadiness() answer FALSE.
 * Readiness is a conjunction of six independent facts and every caller only saw the
 * single BOOLEAN, so a STATUS_DEVICE_NOT_READY reaching user mode was unattributable. */
enum VIOGPU_READINESS_FAIL : DWORD
{
    VIOGPU_READINESS_FAIL_STATE = 1U << 0,            // m_NativeContextState != Ready
    VIOGPU_READINESS_FAIL_NOT_PUBLISHED = 1U << 1,    // readiness snapshot not published
    VIOGPU_READINESS_FAIL_GENERATION = 1U << 2,       // context generation moved
    VIOGPU_READINESS_FAIL_RESET_GENERATION = 1U << 3, // reset generation moved
    VIOGPU_READINESS_FAIL_RESET_ZERO = 1U << 4,       // reset generation still zero
    VIOGPU_READINESS_FAIL_SYNC_UNHEALTHY = 1U << 5,   // control queue not healthy
    /* Recorded by the DOD, not the adapter: there is no VioGpuAdapter to ask.
     * Without this the refusal is indistinguishable from "never recorded". */
    VIOGPU_READINESS_FAIL_NO_HW_DEVICE = 1U << 6,
    /* Also recorded by the DOD: its wrapper refuses before the adapter is ever
     * consulted, which is invisible in the adapter-level mask. */
    VIOGPU_READINESS_FAIL_RUNDOWN = 1U << 7, // rundown protection not acquirable
    VIOGPU_READINESS_FAIL_RESET_REQUESTED = 1U << 8,
    /* The readiness check samples its six facts, publishes the capset, then samples
     * four of them again before returning.  That second sample can refuse on its own,
     * and until now it did so without latching anything - which is exactly the
     * NativeReadinessFailMask==0 alongside STATUS_DEVICE_NOT_READY seen on hardware. */
    VIOGPU_READINESS_FAIL_REVALIDATE = 1U << 9,
};

enum VIOGPU_NATIVE_CONTEXT_CREATE_STAGE : DWORD
{
    VioGpuNativeContextCreateEntered = 0x0100,
    VioGpuNativeContextCreatePreconditions = 0x0110,
    VioGpuNativeContextCreateMutex = 0x0120,
    VioGpuNativeContextCreateReadiness = 0x0130,
    VioGpuNativeContextCreateIds = 0x0140,
    VioGpuNativeContextCreateOwner = 0x0150,
    VioGpuNativeContextCreateHostContext = 0x0200,
    VioGpuNativeContextCreateControlBlob = 0x0210,
    VioGpuNativeContextCreateControlMap = 0x0220,
    VioGpuNativeContextCreateVaStart = 0x0230,
    VioGpuNativeContextCreateVaSize = 0x0240,
    VioGpuNativeContextCreateSubmitQueue = 0x0250,
    VioGpuNativeContextCreateCurrent = 0x0300,
    VioGpuNativeContextCreateComplete = 0x0FFF,
};

enum VIOGPU_NATIVE_CONTEXT_DESTROY_STAGE : DWORD
{
    VioGpuNativeContextDestroyEntered = 0x0100,
    VioGpuNativeContextDestroyRundown = 0x0110,
    VioGpuNativeContextDestroyBusy = 0x0120,
    VioGpuNativeContextDestroyAdapter = 0x0130,
    VioGpuNativeContextDestroyMarked = 0x0140,
    VioGpuNativeContextDestroyHostBegin = 0x0200,
    VioGpuNativeContextDestroyHostResult = 0x0210,
    VioGpuNativeContextDestroyRetired = 0x0300,
    VioGpuNativeContextDestroyComplete = 0x0FFF,
};

/* Individual terms of the teardown currency predicate in
 * VioGpuAdapter::DestroyNativeContext.  A retained owner reports these in the
 * persisted destroy diagnostic's Detail field so a blocked teardown names the
 * term that blocked it instead of being indistinguishable from a transport
 * failure.  The observed native context state is packed into bits 8-15. */
/* Which leg of the submitqueue close reported a per-context failure.  Both
 * legs act only on the owner's own control window, so neither poisons the
 * shared synchronous control queue. */
enum VIOGPU_SUBMITQUEUE_CLOSE_STAGE : DWORD
{
    VioGpuSubmitQueueCloseStageSeed = 1,
    VioGpuSubmitQueueCloseStageCopy = 2,
};

enum VIOGPU_NATIVE_CONTEXT_CURRENCY_TERM : DWORD
{
    VioGpuNativeContextCurrencyGeneration = 0x00000001,
    VioGpuNativeContextCurrencyResetGenerationValid = 0x00000002,
    VioGpuNativeContextCurrencyResetGeneration = 0x00000004,
    VioGpuNativeContextCurrencyReady = 0x00000008,
    VioGpuNativeContextCurrencySynchronous = 0x00000010,
    VioGpuNativeContextCurrencyHardwareResetRequested = 0x00000020,
    VioGpuNativeContextCurrencyStateShift = 8,
    VioGpuNativeContextCurrencyStateMask = 0x0000FF00,
};

enum VIOGPU_NATIVE_ALLOCATION_DESTROY_STAGE : DWORD
{
    VioGpuNativeAllocationDestroyEntered = 0x0100,
    VioGpuNativeAllocationDestroyLifecycle = 0x0110,
    VioGpuNativeAllocationDestroyBegin = 0x0120,
    VioGpuNativeAllocationDestroyHost = 0x0130,
    VioGpuNativeAllocationDestroyDetach = 0x0140,
    VioGpuNativeAllocationDestroyComplete = 0x0FFF,
};

struct VIOGPU_NATIVE_PRESENT_DIAGNOSTIC
{
    DWORD ContextType;
    DWORD PresentFlags;
    DWORD SubRectCount;
    DWORD MultipassOffset;
    DWORD SourceFlags;
    DWORD DestinationFlags;
    DWORD SourceHostState;
    DWORD DestinationHostState;
    DWORD SourceResource2DState;
    DWORD DestinationResource2DState;
    DWORD SourcePlacementState;
    DWORD DestinationPlacementState;
    DWORD SourceFormat;
    DWORD DestinationFormat;
    DWORD SourceWidth;
    DWORD SourceHeight;
    DWORD SourcePitch;
    DWORD DestinationWidth;
    DWORD DestinationHeight;
    DWORD DestinationPitch;
    DWORD SourceAllocationListValue;
    DWORD DestinationAllocationListValue;
    DWORD SourceResourceId;
    DWORD DestinationResourceId;
    DWORD SourceRectLeft;
    DWORD SourceRectTop;
    DWORD SourceRectRight;
    DWORD SourceRectBottom;
    DWORD DestinationRectLeft;
    DWORD DestinationRectTop;
    DWORD DestinationRectRight;
    DWORD DestinationRectBottom;
};

struct VIOGPU_NATIVE_PRESENT_EXECUTION_DIAGNOSTIC
{
    DWORD Stage;
    DWORD Status;
    DWORD Detail;
    DWORD FenceId;
    DWORD TransactionState;
    DWORD ContextType;
    DWORD SourceResourceId;
    DWORD DestinationResourceId;
    DWORD SourcePlacementState;
    DWORD DestinationPlacementState;
    DWORD SourceResource2DState;
    DWORD DestinationResource2DState;
    DWORD SourcePlacementOffsetLow;
    DWORD SourcePlacementOffsetHigh;
    DWORD DestinationPlacementOffsetLow;
    DWORD DestinationPlacementOffsetHigh;
    DWORD TransactionSourcePlacementOffsetLow;
    DWORD TransactionSourcePlacementOffsetHigh;
    DWORD TransactionDestinationPlacementOffsetLow;
    DWORD TransactionDestinationPlacementOffsetHigh;
    DWORD SourceResetGenerationLow;
    DWORD SourceResetGenerationHigh;
    DWORD DestinationResetGenerationLow;
    DWORD DestinationResetGenerationHigh;
    DWORD TransactionDestinationResetGenerationLow;
    DWORD TransactionDestinationResetGenerationHigh;
};

struct VIOGPU_NATIVE_PRESENT_COPY_PROBE
{
    DWORD FenceId;
    DWORD SampleCount;
    DWORD SourceRgbNonzero;
    DWORD DestinationRgbNonzero;
    DWORD SourceHash;
    DWORD DestinationHash;
    DWORD SourceFirstPixel;
    DWORD DestinationFirstPixel;
    DWORD SourceResourceId;
    DWORD DestinationResourceId;
    DWORD RectCount;
    DWORD HostPresentCount;
    DWORD HostPresentResult;
};

enum VIOGPU_NATIVE_FENCE_STATE : LONG
{
    VioGpuNativeFenceFree = 0,
    VioGpuNativeFencePending,
    VioGpuNativeFenceSoftwarePending,
    VioGpuNativeFenceRetired,
};

struct VIOGPU_NATIVE_FENCE_ENTRY
{
    UINT FenceId;
    VIOGPU_NATIVE_FENCE_STATE State;
};

typedef VOID (*VIOGPU_NATIVE_PASSIVE_ROUTINE)(_In_ PVOID context);

enum VIOGPU_NATIVE_PASSIVE_WORK_STATE : LONG
{
    VioGpuNativePassiveWorkIdle = 0,
    VioGpuNativePassiveWorkQueued,
    VioGpuNativePassiveWorkWorkerOwned,
    VioGpuNativePassiveWorkHostPending,
};

enum VIOGPU_NATIVE_PASSIVE_WORK_OWNERSHIP : LONG
{
    VioGpuNativePassiveWorkNotQueued = 0,
    VioGpuNativePassiveWorkRemoved,
    VioGpuNativePassiveOwnershipWorkerOwned,
};

#ifndef VIOGPU_NATIVE_PIPELINE_WINDOW
#define VIOGPU_NATIVE_PIPELINE_WINDOW 64
#endif
static_assert(VIOGPU_NATIVE_PIPELINE_WINDOW >= 1 && VIOGPU_NATIVE_PIPELINE_WINDOW <= 128,
              "native pipeline window must be between 1 and 128");

/* Protected by m_NativePassiveLock. HostPending includes the virtqueue backlog;
 * retire duration includes binding validation and is not GPU execution time. */
/* Kernel-private diagnostic record; no escape/host/UMD structure changes.
 * Tokens are opaque identities only, never referenced after their owner's lock.
 * Valid is committed only after the immutable payload is complete. */
struct VIOGPU_MMIO_FLIP_DIAGNOSTIC
{
    /* Schema1: original threshold/fallback sample. Schema2: FirstFailure
     * terminal observation, or AccessQpc0 when no terminal share was available.
     * FirstSlow remains Schema1. Layout and reserved slots are unchanged. */
    ULONG Schema, Bytes, Valid, Branch;
    ULONGLONG FlipQpc, ApplyQpc, EndQpc, Frequency;
    ULONGLONG AccessQpc, DispatchQpc, ShareToken, ShareKey, ResetGeneration;
    ULONGLONG Sequence, ReleasedSequence, AccessChangeSequence;
    ULONGLONG ActiveWorkToken, ActiveWorkRoutineToken, ActiveWorkContextToken;
    ULONG ResourceId, FenceEpoch, HardwareState, Status;
    ULONG PickupUsec, TotalUsec, AccessUsec, IdleUsec, ScanoutUsec, AcceptUsec;
    ULONG Phase, Blocked, AccessFlags, Readers, PendingWriters, PendingUsers;
    ULONG AccessWaitStatus, IdleWaitStatus, AcceptWaitStatus, AccessLoops;
    ULONG ActiveWorkState, ActiveWorkFenceId;
    /* Reserved offsets: MAXULONG means not collected, never a flag value. */
    ULONG ReservedDisplayReleaseWait, ReservedPipelineEligible;
    ULONG DispatcherQueued, DispatcherRunning, DispatcherClosing, DispatcherPending, DispatcherHostPending;
    ULONG AccessSamplePhase;
};
static_assert(sizeof(VIOGPU_MMIO_FLIP_DIAGNOSTIC) == 256, "private flip diagnostic size");

/* First valid ResetEngine entry, before this DDI requests reset. Kernel-only
 * diagnostic: sequential lock domains, opaque pointer tokens, no owner lookup.
 * Trace slots have no per-slot generation/commit marker and are ALWAYS raw,
 * nontransactional observations, even when TraceIndexBefore == TraceIndexAfter.
 * SectionMask: 1 header, 2 fence tracker, 4 trace, 8 dispatcher.
 * Flags: 1 sequential domains, 2 raw trace, 4 typed owners unavailable,
 *        8 IRQL unavailable, 16 tracker bounds unavailable. */
#define VIOGPU_PRERESET_FENCE_LIMIT 8
#define VIOGPU_PRERESET_TRACE_LIMIT 8
#define VIOGPU_PRERESET_QUEUE_LIMIT 2
struct VIOGPU_PRERESET_TRACE_ENTRY
{
    ULONG Slot, Event, FenceId, Completed, Irql;
};
/* Schema2 mirror: one by-value witness, never an owned pointer. All mirror
 * reads/writes use m_NativePassiveLock. Expected/Observed are selected by Kind:
 * Access=Sequence/ReleasedSequence, Owner=RequiredOwnerWrites/retired writes,
 * Prior=prior/current UMD fence. Aux is prior outer fence or FIRST dispatcher
 * refusal (1 ordering,2 closing,4 reset,8 active other,16 full); later gates
 * are unevaluated, never proven absent by a clear bit.
 * Qpc is the last mirror transition, NOT a wait-start timestamp. */
enum VIOGPU_NATIVE_WAIT_PHASE : ULONG
{
    VioGpuWaitUnobserved = 0, VioGpuWaitListed = 1, VioGpuWaitResumeQueued = 2,
    VioGpuWaitMutex = 3, VioGpuWaitChecking = 4, VioGpuWaitAdmitted = 5,
    VioGpuWaitHostQueued = 6, VioGpuWaitTerminal = 7
};
enum VIOGPU_NATIVE_WAIT_REASON : ULONG
{
    VioGpuWaitNone = 0, VioGpuWaitPrior = 1, VioGpuWaitPresent = 2, VioGpuWaitWriter = 4,
    VioGpuWaitReaders = 8, VioGpuWaitSequence = 16, VioGpuWaitOwner = 32,
    VioGpuWaitDispatch = 64
};
/* DetailFlags: phase[0:3], kind[4:7] (1 prior,2 access,3 owner,4 dispatch),
 * ReasonMask records observed blockers only; zero never proves admission.
 * import index[8:15], index-valid16, write17, HostSurface18, PresentPending19,
 * WaitPending20, Writer21, ReadersBusy22, additional blocker detail omitted23, focused row[24:26]
 * (1 Current,2/3 Queued,4/5 HostPending), mirror-valid27, wait-reserved28,
 * earlier-check-witness29, ImportsAdmitted30, detail-truncated31. A wait reservation is NOT host issue. */
struct VIOGPU_NATIVE_WAIT_DIAGNOSTIC
{
    ULONGLONG Qpc, Expected, Observed;
    ULONG ResourceId, ReasonMask, DetailFlags, Aux;
};
static_assert(sizeof(VIOGPU_NATIVE_WAIT_DIAGNOSTIC) == 40, "private wait diagnostic size");
struct VIOGPU_PRERESET_WORK
{
    ULONGLONG WorkToken, RoutineToken, ContextToken, DispatchTime100ns;
    ULONG State, FenceId, Retired, DisplayReleaseWait;
    ULONG PipelineEligible, PayloadBytes, AllocationReferences, Location;
};
struct VIOGPU_PRERESET_SNAPSHOT
{
    ULONG Schema, Bytes, Valid, Flags;
    ULONG NodeOrdinal, EngineOrdinal, EntryIrql, HardwareStateBegin;
    ULONGLONG BeginQpc, Frequency, BeginInterrupt100ns, EndQpc, EndInterrupt100ns;
    ULONGLONG FenceQpc, TraceQpc;
    ULONG HardwareStateEnd, FenceEpoch, SubmittedFence, CompletedFence;
    ULONG ResetFloor, NotificationClosed, TrackerHead, TrackerCount;
    ULONG TrackerCaptured, TrackerTruncated, TraceIndexBefore, TraceIndexAfter;
    ULONG TraceCaptured, TraceFlags, TypedOwnersUnavailable, SectionMask;
    VIOGPU_NATIVE_FENCE_ENTRY Tracker[VIOGPU_PRERESET_FENCE_LIMIT];
    VIOGPU_PRERESET_TRACE_ENTRY Trace[VIOGPU_PRERESET_TRACE_LIMIT];
    VIOGPU_MMIO_FLIP_DIAGNOSTIC Dispatch;
    VIOGPU_PRERESET_WORK Current;
    VIOGPU_PRERESET_WORK Queued[VIOGPU_PRERESET_QUEUE_LIMIT];
    VIOGPU_PRERESET_WORK HostPending[VIOGPU_PRERESET_QUEUE_LIMIT];
    ULONG CurrentCaptured, QueuedCaptured, HostCaptured;
    ULONG QueuedTruncated, HostTruncated, Reserved0;
    ULONGLONG WorkQpc;
    /* Schema2 only: Reserved0 is importer count (MAXULONG=unavailable), sampled
     * under access lock after WorkQpc and before EndQpc; SectionMask16 validates.
     * Reserved is one focused wait diagnostic, oldest initialized nonretired among
     * CAPTURED rows only; serial fence distance is assumed <2^31. SectionMask32
     * marks multiple candidate mirrors; list truncation forbids global-oldest
     * claims. Schema1 publication zeros both. */
    ULONG Reserved[10];
};
static_assert(sizeof(VIOGPU_PRERESET_WORK) == 64, "private pre-reset work size");
static_assert(sizeof(VIOGPU_PRERESET_SNAPSHOT) == 1024, "private pre-reset snapshot size");

/* Bounded pending Render owner provenance. This separate schema leaves the
 * 256-byte MMIO flip records above unchanged. */
#define VIOGPU_NATIVE_PENDING_OWNER_LIMIT 4
enum VIOGPU_NATIVE_PENDING_OWNER_STAGE : ULONG
{
    VioGpuNativePendingOwnerUnknown = 0,
    VioGpuNativePendingOwnerRenderPrepared = 1,
    VioGpuNativePendingOwnerWaitingForAccess = 2,
    VioGpuNativePendingOwnerAdmitted = 3,
    VioGpuNativePendingOwnerWorkQueued = 4,
    VioGpuNativePendingOwnerWorkWorkerOwned = 5,
    VioGpuNativePendingOwnerWorkHostPending = 6,
    VioGpuNativePendingOwnerQuarantined = 7,
};
struct VIOGPU_NATIVE_PENDING_OWNER
{
    ULONGLONG SubmissionToken;
    ULONGLONG ContextToken;
    ULONGLONG ResetGeneration;
    ULONGLONG WorkQpc;
    ULONG ContextId;
    LONG Generation;
    ULONG UmdFenceId;
    ULONG ImportSlot;
    LONG SubmissionState;
    LONG CancelRequested;
    ULONG ImportWaiting;
    ULONG ImportsAdmitted;
    ULONG Stage;
    ULONG ValidMask; /* 1 identity, 2 interlocked state, 4 access flags, 8 work */
    ULONG WorkState;
    ULONG WorkFenceId;
    ULONG WorkRetired;
    ULONG DisplayReleaseWait;
    ULONG PipelineEligible;
};
struct VIOGPU_NATIVE_PENDING_OWNER_DIAGNOSTIC
{
    ULONG Schema;
    ULONG Bytes;
    ULONG Valid;
    ULONG Flags; /* bit 0: observations across access/passive/interlocked domains */
    ULONGLONG CaptureQpc;
    ULONGLONG ShareToken;
    ULONGLONG ShareKey;
    ULONGLONG SurfaceResetGeneration;
    ULONGLONG FlipQpc;
    ULONGLONG ApplyQpc;
    ULONGLONG TerminalAccessQpc;
    ULONG ResourceId;
    LONG PendingUsers;
    LONG PendingWriters;
    ULONG CapturedWriters;
    ULONG Truncated;
    ULONG LockDomainMask; /* 1 access; 2 at least one passive work sample */
    ULONG Branch;
    ULONG Phase;
    ULONG AccessLoops;
    ULONG AccessWaitStatus;
    ULONG IdleWaitStatus;
    ULONG AcceptWaitStatus;
    ULONG Reserved[2];
    VIOGPU_NATIVE_PENDING_OWNER Owners[VIOGPU_NATIVE_PENDING_OWNER_LIMIT];
};
static_assert(sizeof(VIOGPU_NATIVE_PENDING_OWNER) == 96, "pending owner size");
static_assert(sizeof(VIOGPU_NATIVE_PENDING_OWNER_DIAGNOSTIC) == 512,
              "bounded pending owner diagnostic size");

struct VIOGPU_NATIVE_SUBMIT_PERF
{
    ULONGLONG Accepted;
    ULONGLONG Dispatched;
    ULONGLONG RenderDispatched;
    ULONGLONG Retired;
    ULONGLONG CancelledQueued;
    ULONGLONG PipelineHandoffs;
    ULONGLONG RenderBytes;
    ULONGLONG RenderReferences;
    ULONGLONG RetireDuration100ns;
    ULONGLONG RetireDurationMax100ns;
    ULONGLONG RenderRetired;
    UINT PendingPeak;
    UINT HostPendingPeak;
    UINT ReferencesMax;
};

struct VIOGPU_NATIVE_PASSIVE_WORK
{
    LIST_ENTRY Link;
    VIOGPU_NATIVE_PASSIVE_ROUTINE Routine;
    VIOGPU_NATIVE_PASSIVE_ROUTINE CancelRoutine;
    PVOID Context;
    volatile LONG *CancelRequested;
    UINT FenceId;
    volatile LONG State;
    volatile LONG Retired;
    /* Only Render may overlap host work; Present and paging are drain barriers. */
    BOOLEAN PipelineEligible;
    /* A display-release waiter has not reached the GPU. It must allow a
     * different buffer's Present to replace the retained front buffer. */
    volatile LONG DisplayReleaseWait;
    /* Immutable sorted allocation identities for detached paging. The owner
     * keeps this vector alive until the work leaves HostPending. */
    PVOID const *OrderingOwners;
    UINT OrderingOwnerCount;
    UINT PayloadBytes;
    UINT AllocationReferences;
    ULONGLONG DispatchTime100ns;
    VIOGPU_NATIVE_WAIT_DIAGNOSTIC WaitDiagnostic;
};
#endif
class VioGpuAdapter;
struct VIOGPU_NATIVE_CONTEXT_REGISTRATION;

enum VIOGPU_NATIVE_CONTEXT_OWNER_STATE : LONG
{
    VioGpuNativeContextOwnerCreating = 0,
    VioGpuNativeContextOwnerLive,
    VioGpuNativeContextOwnerDestroying,
};

/* Which generation-currency check quarantined a context.  Zero is "never", so
 * the first-writer claim in RecordNativeContextGenerationStale can use the same
 * compare-against-zero discipline as the caller RVA beside it. */
enum VIOGPU_NATIVE_GENERATION_STALE_SITE : LONG
{
    VioGpuNativeGenerationStaleNone = 0,
    VioGpuNativeGenerationStalePreBlob = 1,
    VioGpuNativeGenerationStalePostBlob = 2,
};

/* The two gates that release an allocation count without proof that the Host
 * freed the object.  Both were adapter-wide escalations until 58546 established
 * that CTX_DESTROY is the Host-side backstop, which made refusing teardown the
 * worse outcome rather than the cautious one. */
/* Every per-context quarantine names itself, for the same reason every
 * adapter-wide escalation does -- and because the list-of-pins approach this
 * replaces demonstrably rotted twice.  Auditing 58546 by deleting each quarantine
 * in turn and re-running the contract found two of eleven unprotected: the 58537
 * unknowable-GEM_NEW gate, which survived four versions, and the 58543 rejected
 * GEM_NEW gate.  Both had pins nearby that named their neighbours, so the checks
 * looked complete.
 *
 * A bijection with the call sites is enforced by check-contract.py, so a
 * quarantine cannot be added, removed or duplicated without the census failing.
 * That is coverage by construction rather than by anyone remembering. */
enum VIOGPU_NATIVE_QUARANTINE_SITE : LONG
{
    VioGpuNativeQuarantineNone = 0,
    /* CreateNativeGuestAllocation */
    VioGpuNativeQuarantineGuestAllocUnknown,
    VioGpuNativeQuarantineGuestAllocRejected,
    VioGpuNativeQuarantineGuestAllocStalePreBlob,
    VioGpuNativeQuarantineGuestAllocBlobUnproven,
    VioGpuNativeQuarantineGuestAllocStalePostBlob,
    /* DestroyNativeGuestAllocation */
    VioGpuNativeQuarantineGuestDestroyUnrefUnproven,
    /* ImportNativeSharedResource */
    VioGpuNativeQuarantineImportAttach,
    VioGpuNativeQuarantineImportSubmit,
    VioGpuNativeQuarantineImportRollback,
    /* ReleaseNativeSharedResource */
    VioGpuNativeQuarantineReleaseDetach,
    VioGpuNativeQuarantineReleaseAttachment,
};

enum VIOGPU_NATIVE_UNPROVEN_RELEASE_SITE : LONG
{
    VioGpuNativeUnprovenReleaseNone = 0,
    VioGpuNativeUnprovenReleaseBlobRollback = 1,
    VioGpuNativeUnprovenReleaseDestroyUnref = 2,
};

/* Every path into FailNativeContextAtAnyIrql names itself on arrival.
 *
 * That helper bumps the adapter-wide reset generation, poisons both synchronous
 * epochs and latches RequestHardwareReset for the life of the boot -- it is the
 * heaviest thing this driver can do -- and it had forty-three call sites sharing
 * a single first-caller RVA.  On 58539 one of them fired from RVA 0x45718 after a
 * fully successful allocation and cost every process its device; naming it took
 * hours, a matching PDB and offline symbol resolution, because a bare RVA is not
 * a one-read diagnostic.
 *
 * The tag is also the audit.  check-contract.py holds a classification for every
 * enumerator below and requires each to appear exactly once as an argument, so a
 * new escalation cannot be added without classifying it, and a site cannot be
 * silently reclassified.  That matters more than it sounds: the 58541 fix had been
 * claimed by two code comments while the code still latched, and a third comment
 * (written in 58537, mine) repeated the claim -- careful reading of comments is
 * demonstrably not enough, so the check reads the call sites instead.
 *
 * Sites are grouped by whether escalating the whole adapter is defensible.  The
 * per-context group is the remaining instance of the bug class fixed in 58537 and
 * 58541: one context's unknowable answer taking the adapter down.  The contract
 * tracks that group explicitly so it can only shrink. */
enum VIOGPU_NATIVE_FAIL_SITE : LONG
{
    VioGpuNativeFailSiteNone = 0,

    /* Adapter-wide: transport lifecycle, power, the shared control-slot registry,
     * the DPC/fence bridge, and the 2D/display path, whose resources are the
     * adapter's own rather than any one application's. */
    VioGpuNativeFailSiteFenceNotify,
    VioGpuNativeFailSiteSubmissionFault,
    VioGpuNativeFailSitePowerStateReadiness,
    VioGpuNativeFailSiteTargetTransform,
    VioGpuNativeFailSiteResourceColor,
    VioGpuNativeFailSitePresentColor,
    VioGpuNativeFailSiteScanout2DSet,
    VioGpuNativeFailSiteScanout2DDetach,
    VioGpuNativeFailSiteBacking2DCreate,
    VioGpuNativeFailSiteBacking2DAttach,
    VioGpuNativeFailSiteBacking2DRollback,
    VioGpuNativeFailSiteBacking2DGeneration,
    VioGpuNativeFailSiteDestroy2DPreexisting,
    VioGpuNativeFailSiteDestroy2DGeneration,
    VioGpuNativeFailSiteDestroy2DUnref,
    VioGpuNativeFailSiteControlSlotRetire,
    VioGpuNativeFailSiteControlSlotState,
    VioGpuNativeFailSiteControlSlotDuplicate,
    VioGpuNativeFailSiteResetRetireGeneration,
    VioGpuNativeFailSiteResetRetirePublish,
    VioGpuNativeFailSiteTransportStopIrql,
    VioGpuNativeFailSiteTransportStopStatus,
    VioGpuNativeFailSiteTransportRegistryLive,
    VioGpuNativeFailSiteTransportState,
    VioGpuNativeFailSiteTransportQuiesce,
    VioGpuNativeFailSiteTransportStopWorkThread,
    VioGpuNativeFailSiteTransportQueues,
    VioGpuNativeFailSiteTransportSyncInterrupts,
    VioGpuNativeFailSiteTransportStatus,
    VioGpuNativeFailSiteTransportRetireOwners,
    VioGpuNativeFailSiteTransportSyncInterruptsFinal,
    VioGpuNativeFailSiteTransportBufClose,
    VioGpuNativeFailSiteConfigChangedHealth,
    VioGpuNativeFailSiteDpcUnexpectedCompletion,
    VioGpuNativeFailSiteResetDeviceEntry,

    /* Reviewed individually rather than as a batch, because they are not one
     * decision.  The first two escalate for reasons that survive scrutiny and are
     * classified adapter-wide in check-contract.py with their arguments; the third
     * should be containable and is the one still tracked as pending.
     * ImportNativeSharedResource's three gates and ReleaseNativeSharedResource's
     * two are gone from this list because they were scoped.
     *
     * GuestAllocBlobUnknown: blob creation failed and the GEM_NEW object could not
     * be proven released, so the owner keeps its allocation count.  A retained
     * count makes context destroy answer STATUS_DEVICE_BUSY, so quarantining here
     * would trade one adapter reset for a permanently undestroyable context and a
     * leaked control-BAR slot -- a scarce adapter resource, not a per-context one.
     *
     * GuestAllocCountUnderflow: the Host confirmed the UNREF and then
     * ReleaseNativeAllocationCount failed, which it can only do when the count is
     * already zero -- after entry validation required it non-zero.  That is this
     * driver's own bookkeeping contradicting itself, not a Host problem, and
     * continuing per-context would mean running on accounting known to be wrong.
     *
     * GuestAllocUnrefUnproven: still pending.  It should be containable, and is
     * blocked on the same retained-count problem as GuestAllocBlobUnknown rather
     * than on any argument that the adapter must die. */
    VioGpuNativeFailSiteGuestAllocCountUnderflow,
};

struct VIOGPU_NATIVE_CONTEXT_OWNER
{
    LIST_ENTRY AdapterLink;
    VIOGPU_NATIVE_CONTEXT_REGISTRATION *Registration;
    VIOGPU_NATIVE_CONTEXT_OWNER_STATE State;
    LONG Generation;
    ULONGLONG ResetGeneration;
    UINT ContextId;
    volatile LONG AllocationCount;
    /* Host objects this owner released without proof.  A fact, never a lock: it
     * is published and never consulted by a gate, because the whole point of
     * 58546 is that refusing teardown over an unproven UNREF blocks the very
     * operation -- CTX_DESTROY, which reaches drm_context_deinit and frees the
     * context's remaining objects -- that would definitively reclaim it.  Gating
     * on this would restore exactly the behaviour it was added to remove. */
    volatile LONG UnprovenReleaseCount;
    /* Set when this context's own Host traffic became unusable -- an unknowable
     * GEM_NEW answer, say -- so the admission check refuses only its next
     * allocation.  The adapter-wide alternative was measured on 58535: failing
     * the transport for one Geekbench compute context made 376 unrelated
     * aperture maps answer STATUS_DEVICE_NOT_READY and drove the adapter into
     * reset, losing every process's device.  Read without a barrier: a
     * naturally aligned LONG is atomic, and a stale FALSE only costs one more
     * refused allocation on the very next call. */
    volatile LONG Quarantined;
#if defined(VIOGPU_NATIVE_CONTEXT)
    UINT ControlResourceId;
    ULONGLONG ControlBarOffset;
    PVOID ControlAddress;
    ULONG ControlBlobSize;
    ULONG LastControlSeqno;
    UINT SubmitQueueId;
    BOOLEAN ControlResourceCreated;
    BOOLEAN ControlMapped;
    BOOLEAN SubmitQueueCreated;
    UINT ControlHostVisibleBar;
    ULONG ControlMapStatus;
    ULONGLONG ControlHostVisibleOffset;
    ULONGLONG ControlHostVisibleSize;
#endif
};

enum VIOGPU_NATIVE_CONTEXT_OBJECT_STATE : LONG
{
    VioGpuNativeContextAllocated = 0,
    VioGpuNativeContextCreating,
    VioGpuNativeContextLive,
    VioGpuNativeContextDestroying,
    VioGpuNativeContextDead,
};

struct VIOGPU_NATIVE_CONTEXT_REGISTRATION
{
    KSPIN_LOCK BindingLock;
    VioGpuAdapter *Adapter;
    VIOGPU_NATIVE_CONTEXT_OWNER *Owner;
    volatile LONG State;
    LONG Generation;
    ULONGLONG ResetGeneration;
    UINT ContextId;
    ULONGLONG VaStart;
    ULONGLONG VaSize;
    UINT SubmitQueueId;
    ULONG AllocationReferences;
    LIST_ENTRY AllocationRanges;
    BOOLEAN Registered;
    BOOLEAN AllocationClosing;
};

struct VIOGPU_NATIVE_CONTEXT_SNAPSHOT
{
    VioGpuAdapter *Adapter;
    VIOGPU_NATIVE_CONTEXT_OWNER *Owner;
    VIOGPU_NATIVE_CONTEXT_REGISTRATION *Registration;
    LONG Generation;
    ULONGLONG ResetGeneration;
    UINT ContextId;
    ULONGLONG VaStart;
    ULONGLONG VaSize;
    UINT SubmitQueueId;
};

enum VIOGPU_NATIVE_CONTEXT_STATE : LONG
{
    VioGpuNativeContextOffline = 0,
    VioGpuNativeContextStarting,
    VioGpuNativeContextReady,
    VioGpuNativeContextQuiescing,
    VioGpuNativeContextFailed,
};

enum VIOGPU_HARDWARE_RESET_STATE : LONG
{
    VioGpuHardwareActive = 0,
    VioGpuHardwareResetRequested,
    VioGpuHardwareRecovering,
};

struct VIOGPU_NATIVE_CONTEXT_READINESS
{
    BOOLEAN Ready;
    LONG Generation;
    ULONGLONG ResetGeneration;
    UINT CapsetVersion;
    UINT CapsetSize;
    GPU_CAPSET_DRM Capset;
};

#if defined(VIOGPU_NATIVE_CONTEXT)
/* Own every fallback host resource until confirmed UNREF or a confirmed device
 * reset. Preparing a replacement never changes the currently published owner. */
struct VIOGPU_NATIVE_FRAMEBUFFER
{
    VioGpuObj *Object;
    VIOGPU_2D_RESOURCE_STATE State;
    ULONGLONG ResetGeneration;
    UINT Width;
    UINT Height;
    VIOGPU_NATIVE_FRAMEBUFFER *Next;
};
#endif

class VioGpuAdapter : IVioGpuPCI
{
  public:
    VioGpuAdapter(_In_ VioGpuDod *pVioGpuDod);
    ~VioGpuAdapter(void);
    NTSTATUS SetCurrentMode(ULONG Mode, CURRENT_MODE *pCurrentMode);
#if defined(VIOGPU_NATIVE_CONTEXT)
    NTSTATUS PrepareFrameBufferMode(ULONG Mode, const CURRENT_MODE *candidate,
                                    VIOGPU_NATIVE_FRAMEBUFFER **prepared);
    NTSTATUS CommitFrameBufferMode(VIOGPU_NATIVE_FRAMEBUFFER *prepared, CURRENT_MODE *candidate);
    VOID RetireFrameBufferMode(VIOGPU_NATIVE_FRAMEBUFFER *owner);
    BOOLEAN CollectRetiredFrameBuffers();
#endif
#if (DXGKDDI_INTERFACE_VERSION >= DXGKDDI_INTERFACE_VERSION_WDDM2_3)
    NTSTATUS ResumeFrameBuffer(CURRENT_MODE *pCurrentMode);
    void RequestColorConnectionRefresh();
    void RefreshColorConnection();
#endif
    ULONG GetModeCount(void)
    {
        return m_ModeCount;
    }
    NTSTATUS SetPowerState(DXGK_DEVICE_INFO *pDeviceInfo,
                           DEVICE_POWER_STATE DevicePowerState,
                           CURRENT_MODE *pCurrentMode);
    NTSTATUS HWInit(PCM_RESOURCE_LIST pResList, DXGK_DISPLAY_INFORMATION *pDispInfo);
    NTSTATUS HWClose(void);
    NTSTATUS ControlInterrupt(_In_ BOOLEAN enableInterrupt);
    NTSTATUS ExecutePresentDisplayOnly(_In_ BYTE *DstAddr,
                                       _In_ UINT DstBitPerPixel,
                                       _In_ BYTE *SrcAddr,
                                       _In_ UINT SrcBytesPerPixel,
                                       _In_ LONG SrcPitch,
                                       _In_ ULONG NumMoves,
                                       _In_ D3DKMT_MOVE_RECT *pMoves,
                                       _In_ ULONG NumDirtyRects,
                                       _In_ RECT *pDirtyRect,
                                       _In_ D3DKMDT_VIDPN_PRESENT_PATH_ROTATION Rotation,
                                       _In_ const CURRENT_MODE *pModeCur);
    VOID BlackOutScreen(CURRENT_MODE *pCurrentMod);
    BOOLEAN InterruptRoutine(_In_ PDXGKRNL_INTERFACE pDxgkInterface, _In_ ULONG MessageNumber);
    VOID DpcRoutine(_In_ PDXGKRNL_INTERFACE pDxgkInterface);
    VOID ResetDevice(VOID);
    NTSTATUS SetPointerShape(_In_ CONST DXGKARG_SETPOINTERSHAPE *pSetPointerShape, _In_ CONST CURRENT_MODE *pModeCur);
    NTSTATUS SetPointerPosition(_In_ CONST DXGKARG_SETPOINTERPOSITION *pSetPointerPosition,
                                _In_ CONST CURRENT_MODE *pModeCur);
    NTSTATUS Escape(_In_ CONST DXGKARG_ESCAPE *pEscap);
    /* May be called by the display-only transport completion path at any IRQL. */
    /* The site tag is required, not defaulted: the compiler refuses an
     * unclassified escalation, and check-contract.py refuses a misclassified one.
     * A default would have left the census enforceable only by the check, which is
     * the weaker of the two guarantees. */
    __declspec(noinline) void FailNativeContextAtAnyIrql(_In_ LONG site);
    /* Records a generation-currency escalation without failing the adapter.
     * Noinline so _ReturnAddress() names the checking site rather than this
     * helper, exactly as FailNativeContextAtAnyIrql does. */
    __declspec(noinline) void RecordNativeContextGenerationStaleAtAnyIrql(_In_ LONG site);
    __declspec(noinline) void RecordNativeOwnerUnprovenReleaseAtAnyIrql(_In_ LONG site);
    CPciResources *GetPciResources(void)
    {
        return &m_PciResources;
    }
    BOOLEAN ResetToVgaMode(void);
    BOOLEAN IsMSIEnabled()
    {
        return m_PciResources.IsMSIEnabled();
    }
    PHYSICAL_ADDRESS GetFrameBufferPA(void)
    {
        return m_PciResources.GetPciBar(0)->GetPA();
    }
    SIZE_T GetFrameSegmentSize(void)
    {
        return m_FrameSegment.GetSize();
    }
    PDXGKRNL_INTERFACE GetDxgkInterface(void);
#if defined(VIOGPU_NATIVE_CONTEXT)
    /* The control queue latches its first synchronous timeout, but the only
     * routine that wrote it to the driver key never ran on 58535.  Expose it so
     * the allocation-destroy publish -- a VioGpuDod method, which has no
     * m_CtrlQueue of its own -- can carry it. */
    BOOLEAN GetFirstSynchronousTimeout(_Out_ VIOGPU_SYNCHRONOUS_TIMEOUT_DIAGNOSTIC *diagnostic)
    {
        return m_CtrlQueue.GetFirstSynchronousTimeout(diagnostic);
    }
    BOOLEAN GetFirstSynchronousAdmission(_Out_ VIOGPU_SYNCHRONOUS_ADMISSION_DIAGNOSTIC *diagnostic)
    {
        return m_CtrlQueue.GetFirstSynchronousAdmission(diagnostic);
    }
    BOOLEAN GetFirstQueueFailure(_Out_ VIOGPU_QUEUE_FAILURE_DIAGNOSTIC *diagnostic)
    {
        return m_CtrlQueue.GetFirstQueueFailure(diagnostic);
    }
    /* Per-channel epoch state for the driver key.  The pre-existing
     * NativeSynchronous* triple is written by RecordNativeSynchronousPoisonDiagnostic
     * and now describes the adapter channel; these are named explicitly so no
     * reader has to infer which channel a value belongs to.  A poisoned adapter
     * epoch means the split did not help and the native-channel values below are
     * describing a different failure -- read NativeAdapterEpochState first. */
    ULONG AdapterEpochState(void)
    {
        return m_CtrlQueue.SynchronousEpochStateValue();
    }
    ULONG AdapterEpochGeneration(void)
    {
        return m_CtrlQueue.SynchronousEpochGenerationValue();
    }
    ULONG AdapterPoisonCallerRva(void)
    {
        return m_CtrlQueue.SynchronousPoisonCallerRva();
    }
    ULONG AdapterMaxWaitSlices(void)
    {
        return m_CtrlQueue.SynchronousLongestWaitSlices();
    }
    ULONG NativeChannelEpochState(void)
    {
        return m_CtrlQueue.NativeSynchronousEpochStateValue();
    }
    ULONG NativeChannelEpochGeneration(void)
    {
        return m_CtrlQueue.NativeSynchronousEpochGenerationValue();
    }
    ULONG NativeChannelPoisonCallerRva(void)
    {
        return m_CtrlQueue.NativeSynchronousPoisonCallerRva();
    }
    ULONG NativeChannelMaxWaitSlices(void)
    {
        return m_CtrlQueue.NativeSynchronousLongestWaitSlices();
    }
    ULONG SynchronousLockOrderRefusals(void)
    {
        return m_CtrlQueue.SynchronousLockOrderRefusals();
    }
    ULONG NativeResourceIdRefusals(void)
    {
        return m_CtrlQueue.NativeResourceIdRefusals();
    }
    /* Independent from the outer device rundown: D-state transitions keep
     * m_HardwareOperations open, but must still quiesce every WDDM native
     * submitter before the transport resets/deletes its virtqueues. */
    __declspec(code_seg(".text")) BOOLEAN AcquireNativeSubmitOperation(void) const;
    __declspec(code_seg(".text")) __declspec(noinline) void ReleaseNativeSubmitOperation(void) const;
    __declspec(code_seg(".text")) void CompleteNativeSubmitRundown(void);
    __declspec(code_seg(".text")) BOOLEAN ReinitializeNativeSubmitRundown(void);
    UINT Allocate2DResourceId(void);
    BOOLEAN Release2DResourceId(_In_ UINT resourceId);
    VIOGPU_HOST_CONTEXT_RESULT Create2DResourceBacking(_In_ UINT resourceId,
                                                       _In_ UINT format,
                                                       _In_ UINT width,
                                                       _In_ UINT height,
                                                       _In_ SIZE_T backingSize,
                                                       _In_reads_(entryCount) const GPU_MEM_ENTRY *entries,
                                                       _In_ UINT entryCount,
                                                       _Inout_ VIOGPU_2D_RESOURCE_STATE *resourceState,
                                                       _Inout_ ULONGLONG *resourceResetGeneration,
                                                       _In_ BOOLEAN guestBlob = FALSE,
                                                       _In_ BOOLEAN nativeAhb = FALSE,
                                                       _Out_opt_ VIOGPU_PRIMARY_SCANOUT_LAYOUT *nativeLayout = NULL);
    VIOGPU_HOST_CONTEXT_RESULT MapNativeAhbBlob(_In_ UINT resourceId,
                                                _In_ ULONGLONG offset,
                                                _In_ SIZE_T length,
                                                _Out_ BOOLEAN *hostMapped,
                                                _Outptr_result_bytebuffer_(length) PVOID *address);
    VIOGPU_HOST_CONTEXT_RESULT UnmapNativeAhbBlob(_In_ UINT resourceId);
    VIOGPU_HOST_CONTEXT_RESULT Destroy2DResource(_In_ UINT resourceId,
                                                 _Inout_ VIOGPU_2D_RESOURCE_STATE *resourceState,
                                                 _Inout_ ULONGLONG *resourceResetGeneration,
                                                 _Out_ BOOLEAN *released,
                                                 _In_ BOOLEAN retainIfBusy = FALSE);
    BOOLEAN Reconcile2DResourceAfterReset(_Inout_ VIOGPU_2D_RESOURCE_STATE *resourceState,
                                          _Inout_ ULONGLONG *resourceResetGeneration,
                                          _Out_ BOOLEAN *retired);
    VIOGPU_HOST_CONTEXT_RESULT Present2DResource(_In_ UINT resourceId,
                                                 _In_ ULONGLONG offset,
                                                 _In_ UINT width,
                                                 _In_ UINT height,
                                                 _In_ UINT x,
                                                 _In_ UINT y,
                                                 _Inout_ VIOGPU_2D_RESOURCE_STATE *resourceState,
                                                 _Inout_ ULONGLONG *resourceResetGeneration);
    /* Flush without a guest->host transfer, for a primary whose pixels are
     * produced on the host: DWM's present is a GPU blit into the host copy
     * of the resource, so the guest pages behind it stay zero, and a
     * TRANSFER_TO_HOST_2D uploads those zeros over the rendered result. */
    VIOGPU_HOST_CONTEXT_RESULT Flush2DResource(_In_ UINT resourceId,
                                               _In_ UINT width,
                                               _In_ UINT height,
                                               _Inout_ VIOGPU_2D_RESOURCE_STATE *resourceState,
                                               _Inout_ ULONGLONG *resourceResetGeneration);
    /* Publish a finished frame the user-mode driver rendered on the host into
     * the surface this adapter already scans out.  The guest pages behind the
     * UMD's back buffer are never written, so the frame has to arrive as
     * pixels rather than as a resource reference. */
    /* Called from the vsync path: the compositor programs its primary once and
     * then draws into that memory, so the binding has to be republished on the
     * display's cadence for anything to reach the host. */
    VOID RequestScanoutRefresh(void);
    VOID ResumeDeferredScanoutRefresh(void);
    __declspec(code_seg(".text")) VOID RequestNativeAhbRefreshWork(void)
    {
        if (InterlockedExchange(&m_NativeAhbRefreshRequested, 1) == 0)
            KeSetEvent(&m_ConfigUpdateEvent, IO_NO_INCREMENT, FALSE);
    }
    VOID RecordActiveScanout(_In_ UINT resourceId, _In_ UINT width, _In_ UINT height, _In_ BOOLEAN guestBlob = FALSE,
                             _In_ BOOLEAN nativeResource = FALSE, _In_ BOOLEAN nativeAhb = FALSE);
    /* A flip publishes a finished primary that the compositor does not write
     * again while it is scanned out, so the vsync republish stands down for
     * it exactly as it does after a completed Present of the binding. */
    VOID LatchFlippedScanout(_In_ UINT resourceId, _In_ UINT width, _In_ UINT height);
    /* True while resourceId is the last resource bound to the host scanout. */
    BOOLEAN IsActiveScanoutResource(_In_ UINT resourceId);
    NTSTATUS PublishPresentBlit(_In_ UINT width,
                                _In_ UINT height,
                                _In_ UINT sourcePitch,
                                _In_reads_bytes_(payloadSize) const BYTE *payload,
                                _In_ UINT payloadSize);
    BOOLEAN QueryDisplayColor(_Out_ VIOGPU_DISPLAY_COLOR_RESPONSE *caps)
    {
        return m_CtrlQueue.QueryDisplayColor(caps);
    }
    VIOGPU_HOST_CONTEXT_RESULT SetTargetTransform(ULONGLONG generation, const VIOGPU_DISPLAY_TRANSFORM *transform);
    VIOGPU_HOST_CONTEXT_RESULT SetResourceColor(_In_ const VIOGPU_SET_RESOURCE_COLOR *color);
    VIOGPU_HOST_CONTEXT_RESULT PresentColorResource(_In_ const VIOGPU_SET_RESOURCE_COLOR *color,
                                                    UINT width,
                                                    UINT height,
                                                    ULONGLONG resetGeneration,
                                                    BOOLEAN nativeAhb);
    VIOGPU_HOST_CONTEXT_RESULT Set2DScanout(_In_ UINT scanoutId,
                                            _In_ UINT resourceId,
                                            _In_ UINT width,
                                            _In_ UINT height,
                                            _Out_ UINT *previousResourceId,
                                            _In_opt_ const VIOGPU_PRIMARY_SCANOUT_LAYOUT *layout = NULL,
                                            _In_ BOOLEAN nativeResource = FALSE,
                                            _In_ BOOLEAN nativeAhb = FALSE);
    /* Flush a native scanout: its pixels are written by the owning context's
     * GPU work, so there is nothing to transfer first. */
    VIOGPU_HOST_CONTEXT_RESULT FlushNativeScanout(_In_ UINT resourceId, _In_ UINT width, _In_ UINT height);
    VIOGPU_HOST_CONTEXT_RESULT Detach2DScanoutResource(_In_ UINT resourceId, _Out_ BOOLEAN *detached);
    BOOLEAN Query2DScanoutResource(_In_ UINT resourceId, _Out_ BOOLEAN *active);
    UINT AllocateNativeResourceId(_In_ ULONGLONG expectedResetGeneration);
    VIOGPU_HOST_CONTEXT_RESULT CreateNativeGuestAllocation(_In_ const VIOGPU_NATIVE_CONTEXT_SNAPSHOT *snapshot,
                                                           _In_ UINT resourceId,
                                                           _In_ UINT blobId,
                                                           _In_ ULONGLONG logicalSize,
                                                           _In_ SIZE_T backingSize,
                                                           _In_ ULONGLONG requestedIova,
                                                           _In_reads_(entryCount) const GPU_MEM_ENTRY *entries,
                                                           _In_ UINT entryCount,
                                                           _In_ UINT msmFlags,
                                                           _In_ UINT blobFlags,
                                                           _Out_ BOOLEAN *ownershipRetained);
    VIOGPU_HOST_CONTEXT_RESULT DestroyNativeGuestAllocation(_In_ const VIOGPU_NATIVE_CONTEXT_SNAPSHOT *snapshot,
                                                            _In_ UINT resourceId,
                                                            _Out_ BOOLEAN *released);
    /* Map another context's native resource into the importer's GPU address
     * space at iova: CTX_ATTACH_RESOURCE, then GEM_SET_IOVA on the importer. */
    VIOGPU_HOST_CONTEXT_RESULT ImportNativeSharedResource(_In_ const VIOGPU_NATIVE_CONTEXT_SNAPSHOT *importer,
                                                          _In_ UINT resourceId,
                                                          _In_ ULONGLONG iova,
                                                          _In_ BOOLEAN hostSurface = FALSE);
    /* Undo ImportNativeSharedResource on a still-live importer context. */
    VIOGPU_HOST_CONTEXT_RESULT ReleaseNativeSharedResource(_In_ const VIOGPU_NATIVE_CONTEXT_SNAPSHOT *importer,
                                                           _In_ UINT resourceId,
                                                           _In_ BOOLEAN hostSurface = FALSE);
    BOOLEAN IsNativeContextResetRetired(_In_ ULONGLONG resetGeneration);
#endif
    _IRQL_requires_max_(DISPATCH_LEVEL) BOOLEAN QueryNativeContextReadiness(_Out_ PGPU_CAPSET_DRM capset,
                                                                            _Out_opt_ UINT *capsetVersion,
                                                                            _Out_opt_ UINT *capsetSize,
                                                                            _Out_opt_ ULONGLONG *resetGeneration);

    DWORD NativeReadinessFailMask(void) const
    {
        return static_cast<DWORD>(InterlockedCompareExchange(const_cast<volatile LONG *>(&m_NativeReadinessFailMask),
                                                             0,
                                                             0));
    }
    DWORD NativeReadinessObservedState(void) const
    {
        return static_cast<DWORD>(InterlockedCompareExchange(const_cast<volatile LONG *>(&m_NativeReadinessObservedState),
                                                             0,
                                                             0));
    }
    __declspec(code_seg(".text")) NTSTATUS CreateNativeContext(_Inout_ VIOGPU_NATIVE_CONTEXT_REGISTRATION *context,
                                                               _In_ ULONGLONG expectedResetGeneration);
    __declspec(code_seg(".text")) NTSTATUS DestroyNativeContext(_Inout_ VIOGPU_NATIVE_CONTEXT_REGISTRATION *context,
                                                                _Out_ BOOLEAN *released);
    __declspec(code_seg(".text")) static BOOLEAN AcquireNativeContextSnapshot(_Inout_ VIOGPU_NATIVE_CONTEXT_REGISTRATION *context,
                                                                              _Out_ VIOGPU_NATIVE_CONTEXT_SNAPSHOT *snapshot);
    __declspec(code_seg(".text")) BOOLEAN AcquireNativeContextSnapshotForAllocation(_In_ ULONGLONG requestedIova,
                                                                                    _In_ SIZE_T backingSize,
                                                                                    _In_ ULONGLONG expectedResetGeneration,
                                                                                    _In_ UINT expectedContextId,
                                                                                    _Out_ VIOGPU_NATIVE_CONTEXT_SNAPSHOT *snapshot);
    static BOOLEAN ReferenceNativeContextAllocation(_In_ const VIOGPU_NATIVE_CONTEXT_SNAPSHOT *snapshot,
                                                    _Out_ VIOGPU_NATIVE_CONTEXT_REGISTRATION **registration);
    static BOOLEAN DereferenceNativeContextAllocation(_Inout_ VIOGPU_NATIVE_CONTEXT_REGISTRATION *registration);
    static BOOLEAN IsNativeContextAllocationBindingRetired(_Inout_ VIOGPU_NATIVE_CONTEXT_REGISTRATION *registration);
    static void ReleaseNativeContextSnapshot(_Inout_ VIOGPU_NATIVE_CONTEXT_SNAPSHOT *snapshot);
#if defined(VIOGPU_NATIVE_CONTEXT)
    // snapshot retains the lifecycle mutex and adapter reference for this call.
    NTSTATUS QueryNativeGpuTimestamp(_In_ const VIOGPU_NATIVE_CONTEXT_SNAPSHOT *snapshot, _Out_ PULONGLONG timestamp);
#endif
    /* Every lifecycle-mutex wait in this driver used a ten-second timeout and
     * answered STATUS_TIMEOUT with FailNativeContextAtAnyIrql, which bumps the
     * context generation, poisons the control queue and sets the boot-lifetime
     * reset latch.  A slow holder is not a broken GPU: wait again, and if the
     * holder still will not let go fail only the operation that asked. */
    __declspec(code_seg(".text")) __declspec(noinline) NTSTATUS WaitNativeContextLifecycle(void);
    /* The 2D scanout mutex had the same timeout-means-dead-GPU shape. */
    __declspec(code_seg(".text")) __declspec(noinline) NTSTATUS WaitScanoutLifecycle(void);
    static VioGpuAdapter *ReferenceNativeContextAdapter(_Inout_ VIOGPU_NATIVE_CONTEXT_REGISTRATION *context);
    static void DereferenceNativeContextAdapter(_In_ VioGpuAdapter *adapter);
    static BOOLEAN IsNativeContextReleased(_Inout_ VIOGPU_NATIVE_CONTEXT_REGISTRATION *context);
    BOOLEAN IsNativeContextGenerationCurrent(_In_ LONG generation, _In_ ULONGLONG resetGeneration);
#if defined(VIOGPU_NATIVE_CONTEXT)
    __declspec(code_seg(".text")) BOOLEAN QueueNativeAhbOperation(UINT resourceId, ULONGLONG expectedResetGeneration, ULONGLONG sequence,
                                    BOOLEAN present, VIOGPU_NATIVE_AHB_COMPLETION completion, PVOID context, BOOLEAN refresh = FALSE,
                                    const VIOGPU_SCANOUT_GEOMETRY *geometry = NULL);
    /* Make the next DPC drain the control queue as if its interrupt fired. */
    VOID RequestDisplayQueueDrain(void)
    {
        InterlockedOr(reinterpret_cast<volatile LONG *>(&m_PendingWorks), ISR_REASON_DISPLAY);
    }
    __declspec(code_seg(".text")) BOOLEAN SupportsNativeAhbPaging() const;
    __declspec(code_seg(".text")) BOOLEAN SupportsNativeScanoutGeometry() const;
    __declspec(code_seg(".text")) BOOLEAN SupportsNativeBlt() const;
    __declspec(code_seg(".text")) BOOLEAN NativeBltResetCurrent(ULONGLONG localReset)
    {
        return localReset != 0 && localReset == static_cast<ULONGLONG>(
            InterlockedCompareExchange64(&m_NativeContextResetGeneration, 0, 0));
    }
    VIOGPU_HOST_CONTEXT_RESULT QueryNativeBlt(UINT resourceId, ULONGLONG localReset, ULONGLONG cookie,
                                             VIOGPU_NATIVE_BLT_IDENTITY *identity);
    VIOGPU_HOST_CONTEXT_RESULT CopyNativeBlt(const VIOGPU_NATIVE_BLT_COMMAND *command,
        const VIOGPU_NATIVE_BLT_REGION *regions, ULONGLONG localReset,
        VIOGPU_NATIVE_BLT_RESPONSE *completed, UINT *rejectionType);
    BOOLEAN QueryNativeScanoutState(VIOGPU_SCANOUT_GEOMETRY *geometry,
                                    VIOGPU_SCANOUT_PROFILE *profile, ULONGLONG *localReset);
    BOOLEAN ReserveNativeScanoutMode(VIOGPU_NATIVE_SCANOUT_MODE *mode);
    BOOLEAN NativeScanoutModeEligible(const VIOGPU_NATIVE_SCANOUT_MODE *mode, BOOLEAN committedOnly);
    VIOGPU_HOST_CONTEXT_RESULT CommitNativeScanoutMode(const VIOGPU_NATIVE_SCANOUT_MODE *mode);
    BOOLEAN QueryReservedNativeScanoutMode(VIOGPU_NATIVE_SCANOUT_MODE *mode, BOOLEAN *committed);
    VOID ObserveNativeScanoutProfile(void);
    BOOLEAN NativeScanoutBindingCurrent(const VIOGPU_SCANOUT_BINDING *binding);
    VIOGPU_HOST_CONTEXT_RESULT BindNativeScanoutProfile(UINT resource, ULONGLONG key, ULONGLONG localReset,
        const VIOGPU_SCANOUT_GEOMETRY *geometry, const VIOGPU_SCANOUT_PROFILE *profile,
        VIOGPU_SCANOUT_BINDING *binding);
    VIOGPU_HOST_CONTEXT_RESULT PageNativeAhb(UINT resourceId, ULONGLONG generation, UINT operation,
                                            ULONGLONG offset, UINT length, UINT pattern, PVOID data);
    PGPU_VBUFFER PrepareNativeSubmit(_In_ UINT contextId, _In_ const void *command, _In_ UINT commandSize)
    {
        return m_CtrlQueue.PrepareNativeSubmit(contextId, command, commandSize);
    }
    BOOLEAN RefreshNativeSubmit(_In_ PGPU_VBUFFER buffer, _In_ const void *command, _In_ UINT commandSize, BOOLEAN resize = FALSE)
    {
        return m_CtrlQueue.RefreshNativeSubmit(buffer, command, commandSize, resize);
    }
    int QueueNativeSubmit(_In_ PGPU_VBUFFER buffer, _In_ ULONGLONG fenceId)
    {
        return m_CtrlQueue.QueueNativeSubmit(buffer, fenceId);
    }
    void ReleaseNativeSubmitBuffer(_In_ PGPU_VBUFFER buffer)
    {
        m_CtrlQueue.ReleaseBuffer(buffer);
    }
    BOOLEAN QueryNativeSubmitInterruptMessage(_Out_ ULONG *messageNumber)
    {
        if (messageNumber == NULL || !m_PciResources.HasKnownInterruptMessageCount())
        {
            return FALSE;
        }
        ULONG selected = m_PciResources.IsMSIEnabled() ? 1U : 0U;
        if (selected >= m_PciResources.GetInterruptMessageCount())
        {
            return FALSE;
        }
        *messageNumber = selected;
        return TRUE;
    }
#endif

    const VIOGPU_DISPLAY_TIMING &GetModeTiming(UINT idx) const
    {
        return m_ModeTimings[idx];
    }
    PVIDEO_MODE_INFORMATION GetModeInfo(UINT idx)
    {
        return &m_ModeInfo[idx];
    }
    USHORT GetModeNumber(USHORT idx)
    {
        return (USHORT)m_ModeInfo[idx].ModeIndex;
    }
    USHORT GetCurrentModeIndex(void)
    {
        return m_CurrentModeIndex;
    }
    VOID SetCurrentModeIndex(USHORT idx)
    {
        m_CurrentModeIndex = idx;
    }
    VioGpuDod *GetVioGpu(void)
    {
        return m_pVioGpuDod;
    }
    ULONG GetInstanceId(void)
    {
        return m_Id;
    }
#if (DXGKDDI_INTERFACE_VERSION >= DXGKDDI_INTERFACE_VERSION_WDDM2_3)
#if defined(VIOGPU_CANONICAL_FP16_SCANOUT)
    BOOLEAN RefreshHdrEdid(void);
#endif
#endif
    PBYTE GetEdidData(void);
    ULONG GetEdidDataSize(void);
    PBYTE GetCTA861Data(void);

  protected:
  private:
    NTSTATUS VioGpuAdapterInit(DXGK_DISPLAY_INFORMATION *pDispInfo);
    void SetVideoModeInfo(UINT Idx, PVIOGPU_DISP_MODE pModeInfo);
    NTSTATUS StopNativeContextTransport(void);
    NTSTATUS StopNativeContextTransportLocked(void);
    NTSTATUS SynchronizeInterruptMessages(void);
    __declspec(code_seg(".text")) void InvalidateNativeContextRegistrationsLocked(void);
    NTSTATUS RetireAllNativeContextOwnersLocked(void);
    void RetireNativeContextOwnerLocked(_Inout_ VIOGPU_NATIVE_CONTEXT_OWNER *owner);
    void Publish2DResetRetirementLocked(void);
    void Reconcile2DScanoutAfterResetLocked(void);
    UINT AllocateNativeContextIdLocked(void);
#if defined(VIOGPU_NATIVE_CONTEXT)
    UINT AllocateNativeResourceIdLocked(void);
    VIOGPU_HOST_CONTEXT_RESULT QueryNativeContextParameterLocked(_Inout_ VIOGPU_NATIVE_CONTEXT_OWNER *owner,
                                                                 _In_ ULONG parameter,
                                                                 _Out_ PULONGLONG value,
                                                                 _Out_opt_ PLONG hostError = NULL);
    VIOGPU_HOST_CONTEXT_RESULT CreateNativeSubmitQueueLocked(_Inout_ VIOGPU_NATIVE_CONTEXT_OWNER *owner,
                                                             _Out_ PUINT queueId);
    VIOGPU_HOST_CONTEXT_RESULT CloseNativeSubmitQueueLocked(_Inout_ VIOGPU_NATIVE_CONTEXT_OWNER *owner);
    VIOGPU_HOST_CONTEXT_RESULT DestroyNativeContextHostObjectsLocked(_Inout_ VIOGPU_NATIVE_CONTEXT_OWNER *owner);
#endif
    BOOLEAN BeginNativeContextInitialization(void);
    __declspec(code_seg(".text")) BOOLEAN CompleteNativeContextInitialization(void);
    NTSTATUS NegotiateNativeContextFeatures(void);
    __declspec(code_seg(".text")) NTSTATUS ProbeNativeContextReadiness(void);
#if defined(VIOGPU_NATIVE_CONTEXT)
    BOOLEAN AllocateNativeControlSlotLocked(_Out_ PULONGLONG offset, _Out_ PVOID *address);
#endif
    NTSTATUS StartNativeContextTransport(DXGK_DISPLAY_INFORMATION *pDispInfo);
    NTSTATUS FailNativeContextInitialization(NTSTATUS status);
    NTSTATUS StartWorkThread(void);
    NTSTATUS StopWorkThread(void);
    void ClearNativeContextReadiness(void);
    NTSTATUS BuildModeList(DXGK_DISPLAY_INFORMATION *pDispInfo);
    BOOLEAN AckFeature(UINT64 Feature);
    BOOLEAN GetDisplayInfo(void);
    int ProcessEdid(void);
    void FixEdid(void);
    BOOLEAN GetEdids(void);
    int AddEdidModes(void);
    NTSTATUS UpdateChildStatus(BOOLEAN connect);
    void SetCustomDisplay(_In_ USHORT xres, _In_ USHORT yres);
    BOOLEAN CreateFrameBufferObj(PVIDEO_MODE_INFORMATION pModeInfo, CURRENT_MODE *pCurrentMode);
    void DestroyFrameBufferObj(BOOLEAN bReset, BOOLEAN bKeepBuffer);
#if defined(VIOGPU_NATIVE_CONTEXT)
    BOOLEAN ReleaseFrameBufferOwner(VIOGPU_NATIVE_FRAMEBUFFER *owner);
#endif
    BOOLEAN CreateCursor(_In_ CONST DXGKARG_SETPOINTERSHAPE *pSetPointerShape, _In_ CONST CURRENT_MODE *pCurrentMode);
    BOOLEAN UpdateCursor(_In_ CONST DXGKARG_SETPOINTERSHAPE *pSetPointerShape, _In_ CONST CURRENT_MODE *pCurrentMode);
    void DestroyCursor(void);
    BOOLEAN SendCursorUpdate(UINT resourceId, INT x, INT y);
    BOOLEAN GpuObjectAttach(UINT res_id, VioGpuObj *obj);
    void static ThreadWork(_In_ PVOID Context);
    void ThreadWorkRoutine(void);
    void RefreshActiveScanout(void);
    void ConfigChanged(void);
    NTSTATUS VirtIoDeviceInit(void);
    VOID CreateResolutionEvent(VOID);
    VOID NotifyResolutionEvent(VOID);
    VOID CloseResolutionEvent(VOID);

  private:
    VioGpuDod *m_pVioGpuDod;
    PVIDEO_MODE_INFORMATION m_ModeInfo;
    VIOGPU_DISPLAY_TIMING m_ModeTimings[65]; // 64 EDID modes + legacy custom slot
    ULONG m_ModeCount;
    USHORT m_CurrentModeIndex;
    USHORT m_CustomModeIndex;
    ULONG m_Id;
    BYTE m_EDIDs[EDID_RAW_BLOCK_SIZE];
    BOOLEAN m_bEDID;
#if (DXGKDDI_INTERFACE_VERSION >= DXGKDDI_INTERFACE_VERSION_WDDM2_3)
#if defined(VIOGPU_CANONICAL_FP16_SCANOUT)
    /* The synthesized base EDID plus a CTA-861 extension that declares BT.2020
     * colorimetry and the ST2084 EOTF, built only while the whole canonical
     * scRGB path is admitted. Windows reads the monitor's own claim, so an
     * SDR-only descriptor keeps Advanced Color unsupported however the link is
     * described. Rebuilt whenever the admitted state changes. */
    BYTE m_HdrEdid[VioGpuHdrEdidSize];
    BOOLEAN m_HdrEdidValid;
#endif
#endif

    VirtIODevice m_VioDev;
    CPciResources m_PciResources;
    UINT64 m_u64HostFeatures;
    UINT64 m_u64GuestFeatures;
    UINT32 m_u32NumCapsets;
    UINT32 m_u32NumScanouts;
    KSPIN_LOCK m_NativeContextReadinessLock;
    VIOGPU_NATIVE_CONTEXT_READINESS m_NativeContextReadiness;
    KMUTEX m_NativeContextLifecycleMutex;
    LIST_ENTRY m_NativeContextRegistry;
    EX_RUNDOWN_REF m_NativeContextReferences;
    UINT m_NextNativeContextId;
#if defined(VIOGPU_NATIVE_CONTEXT)
    UINT m_NextNativeResourceId;
    KMUTEX m_2DScanoutMutex;
    /* Lock order: submission rundown, caller's flip exclusion (if any), then
     * this passive mode mutex, then CtrlQueue's synchronous channel. */
    KMUTEX m_NativeScanoutModeMutex;
    VIOGPU_NATIVE_SCANOUT_MODE m_NativeScanoutCandidate;
    VIOGPU_NATIVE_SCANOUT_MODE m_NativeScanoutCommitted;
    ULONGLONG m_NativeScanoutReservedHostReset;
    ULONGLONG m_NativeScanoutReservedMode;
    VIOGPU_SCANOUT_PROFILE m_NativeScanoutObservedProfile;
    ULONGLONG m_NativeScanoutObservedHostReset;
    ULONGLONG m_NativeScanoutObservedLocalReset;
    ULONGLONG m_NativeScanoutObservation;
    BOOLEAN m_NativeScanoutObservationValid;
    BOOLEAN m_NativeScanoutReconcilePending;
    BOOLEAN m_2DResourceIdsInitialized;
    UINT m_2DScanoutResourceId;
    BOOLEAN m_2DScanoutUnknown;
    ULONGLONG m_2DScanoutResetGeneration;
    DECLSPEC_ALIGN(8) volatile LONG64 m_2DRetiredResetGeneration;
    mutable KSPIN_LOCK m_NativeSubmitRundownLock;
    mutable EX_RUNDOWN_REF m_NativeSubmitRundown;
    BOOLEAN m_NativeSubmitClosing;
    BOOLEAN m_NativeSubmitRundownCompleted;
#endif
    volatile LONG m_NativeContextState;
    volatile LONG m_NativeContextGeneration;
    /* Why the last QueryNativeContextReadiness() said no.  Readiness has six
     * independent conditions and the caller only ever saw a single BOOLEAN, so a
     * STATUS_DEVICE_NOT_READY could not be attributed to any of them. */
    volatile LONG m_NativeReadinessFailMask;
    volatile LONG m_NativeReadinessObservedState;
    DECLSPEC_ALIGN(8) volatile LONG64 m_NativeContextResetGeneration;
    volatile LONG m_InterruptDispatchEnabled;
    BOOLEAN m_bVirtioInitialized;
    BOOLEAN m_bQueuesInitialized;
    HANDLE m_WorkThreadHandle;
    CtrlQueue m_CtrlQueue;
    CrsrQueue m_CursorQueue;
    VioGpuBuf m_GpuBuf;
    VioGpuIdr m_Idr;
    VioGpuObj *m_pFrameBuf;
#if defined(VIOGPU_NATIVE_CONTEXT)
    VIOGPU_NATIVE_FRAMEBUFFER *m_FrameBufferOwner;
    VIOGPU_NATIVE_FRAMEBUFFER *m_RetiredFrameBuffers;
#endif
    UINT m_FrameBufWidth;
    UINT m_FrameBufHeight;
    /* Resource bound to scanout 0 by the publication path.  SET_SCANOUT makes
     * the host drop its imported surface and build a new one, so re-issuing it
     * per frame costs a scanout rebuild per frame.  Must be initialised in the
     * constructor: an uninitialised value that happens to match the framebuffer
     * makes the first publication skip its bind, and the frames then publish
     * onto whatever was bound before them while reporting success. */
    UINT m_PublishedScanoutResourceId;
    /* Legacy in-place writes need periodic transfer/flush until this binding
     * receives a confirmed scheduled Present, which explicitly publishes its
     * contents. Avoid re-uploading that primary on every idle vblank. */
    volatile LONG m_ActiveScanoutResourceId;
#if (DXGKDDI_INTERFACE_VERSION >= DXGKDDI_INTERFACE_VERSION_WDDM2_3)
    volatile LONG m_ColorConnectionRefreshRequested = 0;
    VIOGPU_DISPLAY_COLOR_RESPONSE m_ColorNotifiedCapabilities = {};
    BOOLEAN m_ColorConnectionInitialized = FALSE;
#endif
    volatile LONG m_ExplicitPresentResourceId;
    volatile LONG m_ActiveScanoutWidth;
    volatile LONG m_ActiveScanoutHeight;
    KSPIN_LOCK m_ActiveScanoutLock;
    BOOLEAN m_ActiveScanoutGuestBlob;
    /* The active scanout is a native context's allocation, so a refresh flushes
     * it without a transfer: nothing copies into it. */
    BOOLEAN m_ActiveScanoutNative;
    /* A standard 2D primary can also own a host Android AHB. It uses the same
     * no-transfer path, but unlike a native-context resource it has a standard
     * resource id and therefore needs its own lifetime bit. */
    BOOLEAN m_ActiveScanoutNativeAhb;
    volatile LONG m_NativeAhbRefreshRequested;
    volatile LONG m_ScanoutRefreshRequested;
    VioGpuObj *m_pCursorBuf;
    /* Last cursor position the host accepted, valid while
     * m_CursorPositionSent is set. */
    BOOLEAN m_CursorPositionSent;
    /* The host was sent UPDATE_CURSOR with resource 0. */
    BOOLEAN m_CursorHidden;
    INT m_CursorLastX;
    INT m_CursorLastY;
    UINT m_CursorHotX;
    UINT m_CursorHotY;
    VioGpuMemSegment m_CursorSegment;
    VioGpuMemSegment m_FrameSegment;
    volatile ULONG m_PendingWorks;
    /* QPC of the first control-queue interrupt not yet seen by the DPC. */
    volatile LONG64 m_DisplayIsrTicks;
    KEVENT m_ConfigUpdateEvent;
    PETHREAD m_pWorkThread;
    BOOLEAN m_bStopWorkThread;
    PKEVENT m_ResolutionEvent;
    HANDLE m_ResolutionEventHandle;
};

struct VIOGPU_NATIVE_BLT_SCANOUT
{
    VIOGPU_NATIVE_BLT_ENDPOINT Endpoint;
    ULONGLONG HostReset, LocalReset, Epoch, Revision;
    BOOLEAN Valid, RefreshRequested;
};

class VioGpuDod
{
  private:
    DEVICE_OBJECT *m_pPhysicalDevice;
    DXGKRNL_INTERFACE m_DxgkInterface;
    DXGK_DEVICE_INFO m_DeviceInfo;

    DEVICE_POWER_STATE m_MonitorPowerState;
    DEVICE_POWER_STATE m_AdapterPowerState;
    DRIVER_STATUS_FLAG m_Flags;

    CURRENT_MODE m_CurrentMode;

    DXGK_DISPLAY_INFORMATION m_SystemDisplayInfo;

    DXGKARG_SETPOINTERSHAPE m_PointerShape;
    VioGpuAdapter *m_pHWDevice;
    mutable EX_RUNDOWN_REF m_HardwareOperations;
    BOOLEAN m_HardwareRundownCompleted;
    mutable volatile LONG m_HardwareResetState;
    // Exact dxgkrnl identity, published only for a successful adapter start.
    DECLSPEC_ALIGN(8) volatile LONG64 m_RuntimeAdapterLuid;
#if defined(VIOGPU_NATIVE_CONTEXT)
    volatile LONG m_HardwareResetCallerRva;
    volatile LONG m_HardwareResetFirstCallerRva;
    volatile LONG m_ResetRequestPublication;
    VIOGPU_RESET_REQUEST_DIAGNOSTIC m_FirstResetRequest;
    volatile LONG m_MmioFlipSlowPublication, m_MmioFlipFailurePublication;
    VIOGPU_MMIO_FLIP_DIAGNOSTIC m_FirstMmioFlipSlow, m_FirstMmioFlipFailure;
    volatile LONG m_MmioFlipPendingOwnerPublication;
    VIOGPU_NATIVE_PENDING_OWNER_DIAGNOSTIC m_FirstMmioFlipPendingOwners;
    volatile LONG m_FirstResetEnginePublication;
    VIOGPU_PRERESET_SNAPSHOT m_FirstResetEngineSnapshot;
    volatile LONG m_2DDestroyPublication;
    VIOGPU_2D_DESTROY_DIAGNOSTIC m_First2DDestroyFailure;
    volatile LONG m_NativeContextFailFirstCallerRva;
    volatile LONG m_NativeContextFailCount;
    volatile LONG m_NativeContextFailFirstSite;
    volatile LONG m_NativeContextFailLastSite;
    volatile LONG m_NativeOwnerUnprovenReleaseTotal;
    volatile LONG m_NativeOwnerUnprovenReleaseFirstSite;
    volatile LONG m_NativeOwnerUnprovenReleaseFirstCallerRva;
    /* Generation-currency escalations in CreateNativeGuestAllocation.  These no
     * longer reach FailNativeContextAtAnyIrql, so they no longer appear in
     * NativeContextFailFirstCallerRva, and without a dedicated latch a
     * stale-generation kill is invisible in a diagnostics read: the GEM_NEW
     * telemetry reads clean because the allocation genuinely succeeded, and the
     * fail provenance is empty because the context was quarantined rather than
     * failed.  On 58539 that combination cost three hours and a disassembly to
     * name the site -- NativeContextFailFirstCallerRva=0x45718 resolved to the
     * post-blob check only after llvm-symbolizer against the PAGE section, which
     * a .map walk had mis-resolved.  Site is 1 for the pre-blob check and 2 for
     * the post-blob check, so the two stay distinguishable when line numbers
     * move; the RVA is kept beside it so the site survives a refactor. */
    volatile LONG m_NativeContextGenerationStaleCount;
    volatile LONG m_NativeContextGenerationStaleFirstSite;
    volatile LONG m_NativeContextGenerationStaleFirstCallerRva;
    /* GEM_NEW submit telemetry.  This used to live in m_DisplayCounters, and on
     * 58535 that cost us the diagnosis: one publish carried a post-failure
     * NativeContextFailFirstCallerRva=0x441FC while NativeGuestAllocUnanswered
     * still read 0 and NativeGuestAllocSubmitResult read Confirmed, although the
     * line table puts CountDisplayEvent (viogpudo.h:1808, RVA 0x441D4..0x441DC)
     * on the same basic block as the FailNativeContextAtAnyIrql whose RVA was
     * latched (viogpudo.cpp:11254-11262).  Unanswered is monotonic and nothing
     * outside the constructor clears it, so the two cannot both be right.  The
     * shared index-addressed array is written by ~90 unrelated call sites at
     * every IRQL with last-writer-wins semantics; these dedicated first-writer
     * and monotonic fields sit next to the provenance that demonstrably
     * survived.  m_NativeGuestAllocRecordCount is the self-consistency witness:
     * a snapshot with a fail RVA but a zero record count proves the recorder
     * never ran, which the display array could never distinguish from a genuine
     * zero. */
    volatile LONG m_NativeGuestAllocRecordCount;
    volatile LONG m_NativeGuestAllocUnansweredCount;
    volatile LONG m_NativeGuestAllocRejectedCount;
    volatile LONG m_NativeGuestAllocNotSubmittedCount;
    volatile LONG m_NativeGuestAllocLastResult;
    volatile LONG m_NativeGuestAllocLastSubmitted;
    volatile LONG m_NativeGuestAllocLastCompleted;
    /* First non-confirmed submit, claimed once and never overwritten, so a
     * recovery that follows cannot erase the submit that started the failure.
     * Claim -> payload -> Valid, in that order; readers require Valid. */
    volatile LONG m_NativeGuestAllocFirstFailClaim;
    volatile LONG m_NativeGuestAllocFirstFailValid;
    volatile LONG m_NativeGuestAllocFirstFailResult;
    volatile LONG m_NativeGuestAllocFirstFailSubmitted;
    volatile LONG m_NativeGuestAllocFirstFailCompleted;
    volatile LONG m_NativeGuestAllocFirstFailWaitSlices;
    volatile LONG m_NativeGuestAllocFirstFailCallerRva;
    /* Highest synchronous wait slice count any control request has needed.
     * VIOGPU_SYNCHRONOUS_COMPLETION_WAIT_SLICES means the 30 s budget ran out
     * and the refusal was ours; 1 means the answer was prompt.  That decision
     * is exactly what the display-counter copy of this value could not support. */
    volatile LONG m_NativeSynchronousMaxWaitSlices;
    /* One adapter reset request per epoch is enough; count what we suppressed
     * so the amplification stays visible. */
    volatile LONG m_NativePagingResetSuppressedCount;
    volatile LONG m_NativeContextLifecycleTimeoutCount;
    volatile LONG m_NativeContextLifecycleGaveUpCount;
    volatile LONG m_NativeContextLifecycleHolderRva;
    volatile LONG m_NativeContextDestroyCurrentStage;
    volatile LONG m_NativeContextLifecycleTimeoutStage;
    volatile LONG64 m_NativeContextLifecycleAcquireTime;
    volatile LONG m_NativeContextLifecycleHeldMs;
    volatile LONG m_ScanoutWaitTimeoutCount;
    volatile LONG m_ScanoutWaitGaveUpCount;
    volatile LONG m_ScanoutWaitHolderRva;
    /* Windows persists no VidPn path for this adapter even with the display
     * DDIs registered and the child reporting connected, so the question is
     * which DDI Windows stops at.  One array rather than a dozen members. */
    volatile LONG m_DisplayCounters[VioGpuDisplayCounterCount];
    KMUTEX m_NativeDiagnosticCaptureMutex;
    VIOGPU_NATIVE_SCANOUT_MODE m_NativeDiagnosticCaptureMode;
    UINT m_NativeDiagnosticCaptureCount;
    VIOGPU_NATIVE_DIAGNOSTIC_DDI_RECORD m_NativeDiagnosticCapture[16];
    VIOGPU_NATIVE_DIAGNOSTIC_CURSOR_RECORD m_NativeDiagnosticCursorCapture[2];
    volatile LONG m_NativeDiagnosticCursorMask;
    volatile LONG m_UmdPresentActive;
    VIOGPU_NATIVE_VALIDATION_CAPTURE m_NativeValidationCapture;
    volatile LONG m_PublishSequence;
    volatile LONG m_PublishSequenceAtFlip;
    volatile LONG m_NativeContextFailCallerRva;
    volatile LONG m_ResetDeviceCallerRva;
    volatile LONG m_ResetDeviceCount;
    volatile LONG m_NativeNotifyFailureReason;
    volatile LONG m_NativeNotifyFailureStatus;
    volatile LONG m_NativeNotifyFailureCount;
    volatile LONG m_UnansweredPresentRoundTrips;
    volatile LONG m_NativeSubmissionFaultDiagnosticRecorded;
    volatile LONG m_NativeSubmissionFaultCallerRva;
    volatile LONG m_NativeSubmissionFaultExecutionDiagnosticState;
    volatile LONG m_NativeSubmissionFaultPresentSubmitStage;
    volatile LONG m_NativeSubmissionFaultPresentSubmitStatus;
    volatile LONG m_NativeSubmissionFaultPresentSubmitDetail;
    volatile LONG m_NativeContextDestroyAttempt;
    KMUTEX m_NativeContextDestroyDiagnosticMutex;
    KMUTEX m_NativeActivationTraceMutex;
    VioGpuActivationTrace m_NativeActivationTrace;
    VioGpuChildDescriptorMode m_ChildDescriptorMode;
    ULONG m_HdrTrialMask = VIOGPU_HDR_TRIAL_ALL;
    ULONG m_MonitorColorRange = VIOGPU_MONITOR_COLOR_RANGE_DEFAULT;
    ULONG m_SourceColorBasisMode = VIOGPU_SOURCE_COLOR_BASIS_ALL_SCRGB;
    /* One-slot MMIO flip mailbox. DxgkDdiSetVidPnSourceAddress publishes the
     * flipped primary at DIRQL; the display worker binds it at PASSIVE_LEVEL
     * under m_FlipApplyMutex, and primary destroy drains the slot under the
     * same mutex, so a published pointer is never used after it is freed. */
    volatile PVOID m_PendingFlipAllocation;
    /* QPC of the MMIO flip that published m_PendingFlipAllocation. */
    volatile LONG64 m_PendingFlipTicks;
    /* Wakes the display worker as soon as a HostSurface flip is published. */
    KDPC m_FlipKickDpc;
    KMUTEX m_FlipApplyMutex;
    // Short host publication transaction only. Never hold across allocation
    // lifecycle acquisition, producer waits or native dispatcher completion.
    // Order: allocation/access lease -> publication -> scanout -> control queue.
    KMUTEX m_NativePublicationMutex;
    KSPIN_LOCK m_NativeBltScanoutLock;
    VIOGPU_NATIVE_BLT_SCANOUT m_NativeBltScanout;
    volatile LONG64 m_NativeBltInvalidationEpoch;
    volatile LONG64 m_NativeBltRefreshRetryEpoch;
    volatile LONG64 m_NativeBltRefreshRetryDue;
    KSPIN_LOCK m_NativeFenceLock;
    volatile LONG m_NativeFenceEpoch;
    volatile LONG m_NativeFenceResetFloor;
    volatile LONG m_NativeFenceNotificationClosed;
    ULONG m_NativePendingPreemptionEpoch;            // protected by m_NativeFenceLock
    VioGpuFencePublication m_NativeFencePublication; // scheduler DIRQL only
    UINT m_NativeFenceHead;
    UINT m_NativeFenceCount;
    VIOGPU_NATIVE_FENCE_ENTRY m_NativeFences[VioGpuNativeFenceTrackerCapacity];
    volatile LONG m_NativeSubmittedFence;
    volatile LONG m_NativeCompletedFence;
    KSPIN_LOCK m_NativePassiveLock;
    LIST_ENTRY m_NativePassiveQueue;
    LIST_ENTRY m_NativePassiveHostPending;
    UINT m_NativePassivePendingCount;
    UINT m_NativePassiveHostPendingCount;
    /* Actual host paging transfers only; never includes reader-release waits.
     * Owned by paging workers across all chunks, independently of HW rundown. */
    volatile LONG m_NativeAhbPagingTransfers;
    BOOLEAN m_NativePassiveWorkerRunning;
    VIOGPU_NATIVE_SUBMIT_PERF m_NativeSubmitPerf;
    ULONGLONG m_NativeSubmitPerfReported;
    WORK_QUEUE_ITEM m_NativePassiveWorkItem;
    BOOLEAN m_NativePassiveWorkerQueued;
    VIOGPU_NATIVE_PASSIVE_WORK *m_NativePassiveActiveWork;
    volatile LONG m_NativePassiveClosing;
    KEVENT m_NativePassiveIdleEvent;
    WORK_QUEUE_ITEM m_WddmDrainWorkItem;
    volatile LONG m_WddmDrainWorkerQueued;
    volatile LONG m_WddmDrainRequested;
    KEVENT m_WddmDrainIdleEvent;
    KSPIN_LOCK m_WddmPresentLock;
    LIST_ENTRY m_WddmPresentTransactions;
    volatile LONG m_WddmPresentClosing;
    volatile LONG m_NativePresentDiagnosticRecorded;
    volatile LONG m_NativePresentExecutionDiagnosticRecorded;
    volatile LONG m_NativePresentCopyProbeState;
    volatile LONG m_NativePresentCopyProbeSequence;
    volatile LONG m_Native2DBackingDiagnosticRecorded;
    volatile LONG m_Native2DBackingLastStage;
    volatile LONG m_Native2DBackingLastDetail;
    volatile LONG m_NativeGdiIdentityDiagnosticRecorded;
#endif

    USHORT m_PersistentDispMode0Width;
    USHORT m_PersistentDispMode0Height;

  public:
    VioGpuDod(_In_ DEVICE_OBJECT *pPhysicalDeviceObject);
    ~VioGpuDod(void);
#pragma code_seg(push)
#pragma code_seg()
    BOOLEAN IsDriverActive() const
    {
        return m_Flags.DriverStarted;
    }
    BOOLEAN IsHardwareInit() const
    {
        return m_Flags.HardwareInit;
    }
    void SetHardwareInit(BOOLEAN init)
    {
        m_Flags.HardwareInit = init;
    }
    BOOLEAN IsPointerEnabled() const
    {
        return m_Flags.PointerEnabled;
    }
    void SetPointerEnabled(BOOLEAN Enabled)
    {
        m_Flags.PointerEnabled = Enabled;
    }
    BOOLEAN IsVgaDevice(void) const
    {
        return m_Flags.VgaDevice;
    }
    void SetVgaDevice(BOOLEAN Vga)
    {
        m_Flags.VgaDevice = Vga;
    }
    BOOLEAN IsFlexResolution(void) const
    {
        return m_Flags.FlexResolution;
    }
    void SetFlexResolution(BOOLEAN FlexRes)
    {
        m_Flags.FlexResolution = FlexRes;
    }
    BOOLEAN IsUsePhysicalMemory() const
    {
        return m_Flags.UsePhysicalMemory;
    }
    void SetUsePhysicalMemory(BOOLEAN enable)
    {
        m_Flags.UsePhysicalMemory = enable;
    }
    BOOLEAN IsUsePresentProgress() const
    {
        return m_Flags.UsePresentProgress;
    }
    void SetUsePresentProgress(BOOLEAN enable)
    {
        m_Flags.UsePresentProgress = enable;
    }
    BOOLEAN IsRenderOnly() const
    {
        return m_Flags.RenderOnly;
    }
    void SetRenderOnly(BOOLEAN enable)
    {
        m_Flags.RenderOnly = enable;
    }
    BOOLEAN IsGuestBlobScanoutEnabled() const
    {
        return m_Flags.GuestBlobScanout && !IsRenderOnly();
    }
    BOOLEAN IsZeroCopyScanoutEnabled() const
    {
        return m_Flags.ZeroCopyScanout && !IsRenderOnly();
    }
    BOOLEAN IsNativeAhbScanoutEnabled() const
    {
        return m_Flags.NativeAhbScanout && !IsRenderOnly();
    }
    void SetPersistentDispMode0Width(USHORT res)
    {
        m_PersistentDispMode0Width = res;
    }
    USHORT GetPersistentDispMode0Width()
    {
        return m_PersistentDispMode0Width;
    }
    void SetPersistentDispMode0Height(USHORT res)
    {
        m_PersistentDispMode0Height = res;
    }
    USHORT GetPersistentDispMode0Height()
    {
        return m_PersistentDispMode0Height;
    }
    BOOLEAN IsPersistentDispMode0Set()
    {
        return (m_PersistentDispMode0Width > 0) && (m_PersistentDispMode0Height > 0);
    }
#pragma code_seg(pop)

    NTSTATUS StartDevice(_In_ DXGK_START_INFO *pDxgkStartInfo,
                         _In_ DXGKRNL_INTERFACE *pDxgkInterface,
                         _Out_ ULONG *pNumberOfViews,
                         _Out_ ULONG *pNumberOfChildren);
    NTSTATUS StopDevice(VOID);
    VOID ResetDevice(VOID);
    NTSTATUS ResetFromTimeout(void);
    NTSTATUS RestartFromTimeout(void);
    NTSTATUS DispatchIoRequest(_In_ ULONG VidPnSourceId, _In_ VIDEO_REQUEST_PACKET *pVideoRequestPacket);
    NTSTATUS SetPowerState(_In_ ULONG HardwareUid,
                           _In_ DEVICE_POWER_STATE DevicePowerState,
                           _In_ POWER_ACTION ActionType,
                           _In_ BOOLEAN acquirePostDisplayOwnership = TRUE);
    NTSTATUS QueryChildRelations(_Out_writes_bytes_(ChildRelationsSize) DXGK_CHILD_DESCRIPTOR *pChildRelations,
                                 _In_ ULONG ChildRelationsSize);
    NTSTATUS QueryChildStatus(_Inout_ DXGK_CHILD_STATUS *pChildStatus, _In_ BOOLEAN NonDestructiveOnly);
    NTSTATUS QueryDeviceDescriptor(_In_ ULONG ChildUid, _Inout_ DXGK_DEVICE_DESCRIPTOR *pDeviceDescriptor);
    __declspec(noinline) __declspec(code_seg(".text")) NTSTATUS GetScanLine(_Inout_ DXGKARG_GETSCANLINE *pGetScanLine);
    NTSTATUS ControlInterrupt(_In_ DXGK_INTERRUPT_TYPE interruptType, _In_ BOOLEAN enableInterrupt);
    // Set of the CRTC vsync interrupt state dxgkrnl last requested.
    volatile LONG m_CrtcVsyncEnabled;
    /* The virtual scanout raises no periodic vertical blank, so a
     * synchronization timer stands in for the CRTC interrupt.  Without a vblank
     * report D3DKMTWaitForVerticalBlankEvent returns STATUS_TIMEOUT on every
     * call and the desktop compositor stops presenting to this adapter after
     * its first few frames. */
    PEX_TIMER m_CrtcVsyncTimer;
    FAST_MUTEX m_CrtcTimerMutex;
    KSPIN_LOCK m_CrtcTimingLock;
    VIOGPU_DISPLAY_TIMING m_CrtcTiming;
    LONGLONG m_CrtcEpoch;
    LONGLONG m_CrtcPeriodTicks;
    LONGLONG m_CrtcNextDueTicks;
    VIOGPU_VBLANK_CADENCE_COUNTERS m_CrtcVblankCadence;
    LONGLONG m_CrtcAdapterStartQpc;
    volatile LONG m_CrtcVsyncTimerArmed;
    volatile LONG m_CrtcVsyncDeliveredCount;
    /* QPC of the last vsync reported to dxgkrnl; a flip published late in the
     * frame is DWM's lateness, not the flip path's. */
    volatile LONG64 m_CrtcLastVsyncTicks;
    volatile LONG64 m_CrtcVsyncPrimaryAddress;
    /* Zero when no preemption is outstanding.  Only one may be in flight per
     * engine: dxgkrnl does not issue a second until the first is reported. */
    volatile LONG m_NativePendingPreemptionFence;
    volatile LONG m_NativePreemptDeferredCount;
    volatile LONG m_NativePreemptReportedCount;
    volatile LONG m_NativePreemptResetCount;
    /* A completion that cannot be tracked is a completion dxgkrnl never
     * hears about: the packet stays in flight from VidMm's point of view and
     * its allocations stay busy, which is how bugcheck 0x10E
     * VIDEO_MEMORY_MANAGEMENT_INTERNAL with STATUS_GRAPHICS_ALLOCATION_BUSY
     * (0xC01E0102) is reached.  Count the drops so the condition is visible. */
    volatile LONG m_NativeCompletionDroppedCount;
    volatile LONG m_NativeCompletionDroppedFenceId;
    /* DxgkDdiBuildPagingBuffer may answer only STATUS_SUCCESS or
     * STATUS_GRAPHICS_INSUFFICIENT_DMA_BUFFER.  VidMm retries the latter
     * without bound and bugchecks 0x0000010E on anything else, so a paging
     * operation this driver cannot honour is reported as done and the adapter
     * is driven into reset.  Record which gate refused it so the condition
     * stays diagnosable from the driver key. */
    volatile LONG m_NativeApertureFailureStage;
    volatile LONG m_NativeApertureFailureStatus;
    volatile LONG m_NativeApertureFailureDetail;
    volatile LONG m_NativeApertureFailureRecorded;
    volatile LONG m_NativeApertureRetireCount;
    volatile LONG m_NativeApertureIdleCount;
    volatile LONG m_NativeApertureMapSkipCount;
    volatile LONG m_NativeApertureFailureCount;
    volatile LONG m_NativePagingResetCount;
    // First Render refusal: stage, status, predicate mask, reference index,
    // context ID and resource ID. Publication state 2 means all fields ready.
    volatile LONG m_NativeRenderFailure[6];
    volatile LONG m_NativeRenderFailureRecorded;
    volatile LONG m_NativeRenderSubmitContract[26];
    volatile LONG m_NativeRenderSubmitContractRecorded;
    KMUTEX m_NativeRenderSubmitPublishMutex;
    volatile LONG m_NativeContextSwitchQueued;
    volatile LONG m_NativeContextSwitchRejected;
    // Keep DISPATCH_LEVEL spinlock regions out of their pageable callers,
    // including optimized builds that would otherwise inline these routines.
    __declspec(noinline) __declspec(code_seg(".text")) NTSTATUS ArmCrtcVsyncTimer(void);
    __declspec(noinline) __declspec(code_seg(".text")) VOID DisarmCrtcVsyncTimer(void);
    __declspec(noinline) __declspec(code_seg(".text")) BOOLEAN CrtcVsyncDue(void);
    __declspec(noinline) __declspec(code_seg(".text")) VOID RearmCrtcVsyncTimer(_In_ PEX_TIMER timer);
    __declspec(noinline) __declspec(code_seg(".text")) VOID DeliverCrtcVsync(void);
    __declspec(noinline) __declspec(code_seg(".text")) VOID RecordCrtcVblankDelivery(VIOGPU_VBLANK_DELIVERY_OUTCOME outcome);
    __declspec(noinline) __declspec(code_seg(".text")) VOID ReadCrtcVblankCadence(VIOGPU_VBLANK_CADENCE_SNAPSHOT &snapshot);
    NTSTATUS PublishCrtcVblankCadence(HANDLE deviceKey);
    VOID SetCrtcVsyncPrimaryAddress(_In_ ULONGLONG address);
#if defined(VIOGPU_NATIVE_CONTEXT)
    // Any IRQL up to DIRQL.
    __declspec(noinline) __declspec(code_seg(".text")) VOID PublishPendingFlip(_In_ PVOID allocation);
    __declspec(noinline) __declspec(code_seg(".text")) BOOLEAN HasPendingFlip(void);
    /* Any IRQL. A HostSurface flip holds finished pixels; binding it at the
     * next guest vsync instead cost a whole frame at 165 Hz. */
    __declspec(noinline) __declspec(code_seg(".text")) VOID KickPendingFlip(void);
    __declspec(noinline) __declspec(code_seg(".text")) VOID RunFlipKick(void);
    VOID CancelFlipKick(void);
    // PASSIVE_LEVEL. Take returns the published primary with the mutex held.
    VOID AcquireFlipApply(void);
    BOOLEAN TryAcquireFlipApply(void);
    VOID ReleaseFlipApply(void);
    class FlipApplyTryScope
    {
        VioGpuDod *m_Owner;
        BOOLEAN m_Acquired;
      public:
        FlipApplyTryScope(VioGpuDod *owner, BOOLEAN required)
            : m_Owner(required ? owner : NULL), m_Acquired(!required || (owner != NULL && owner->TryAcquireFlipApply())) {}
        ~FlipApplyTryScope() { if (m_Owner != NULL && m_Acquired) m_Owner->ReleaseFlipApply(); }
        BOOLEAN Acquired() const { return m_Acquired; }
        FlipApplyTryScope(const FlipApplyTryScope &) = delete;
        FlipApplyTryScope &operator=(const FlipApplyTryScope &) = delete;
    };
    VOID AcquireNativePublication(void);
    VOID ReleaseNativePublication(void);
    class NativePublicationScope
    {
        VioGpuDod *m_Owner;
      public:
        NativePublicationScope(VioGpuDod *owner, BOOLEAN required)
            : m_Owner(required ? owner : NULL)
        {
            if (m_Owner != NULL) m_Owner->AcquireNativePublication();
        }
        ~NativePublicationScope() { if (m_Owner != NULL) m_Owner->ReleaseNativePublication(); }
        NativePublicationScope(const NativePublicationScope &) = delete;
        NativePublicationScope &operator=(const NativePublicationScope &) = delete;
    };
    PVOID TakePendingFlip(void);
    LONG64 PendingFlipTicks(void)
    {
        return InterlockedCompareExchange64(&m_PendingFlipTicks, 0, 0);
    }
    VOID CancelPendingFlip(_In_ PVOID allocation);
#endif
    __declspec(noinline) __declspec(code_seg(".text")) NTSTATUS SetCrtcTiming(const VIOGPU_DISPLAY_TIMING &timing);
    DWORD ReadCrtcVsyncDeliveredCount(void)
    {
        return static_cast<DWORD>(InterlockedCompareExchange(&m_CrtcVsyncDeliveredCount, 0, 0));
    }
    DWORD ReadCrtcVsyncEnabled(void)
    {
        return static_cast<DWORD>(InterlockedCompareExchange(&m_CrtcVsyncEnabled, 0, 0));
    }
    BOOLEAN InterruptRoutine(_In_ ULONG MessageNumber);
    VOID DpcRoutine(VOID);
    NTSTATUS QueryAdapterInfo(_In_ CONST DXGKARG_QUERYADAPTERINFO *pQueryAdapterInfo);
    NTSTATUS SetPointerPosition(_In_ CONST DXGKARG_SETPOINTERPOSITION *pSetPointerPosition);
    NTSTATUS SetPointerShape(_In_ CONST DXGKARG_SETPOINTERSHAPE *pSetPointerShape);
    NTSTATUS Escape(_In_ CONST DXGKARG_ESCAPE *pEscape);
    NTSTATUS PresentDisplayOnly(_In_ CONST DXGKARG_PRESENT_DISPLAYONLY *pPresentDisplayOnly);
    NTSTATUS QueryInterface(_In_ CONST PQUERY_INTERFACE QueryInterface);
    NTSTATUS IsSupportedVidPn(_Inout_ DXGKARG_ISSUPPORTEDVIDPN *pIsSupportedVidPn);
    NTSTATUS RecommendFunctionalVidPn(_In_ CONST DXGKARG_RECOMMENDFUNCTIONALVIDPN *CONST pRecommendFunctionalVidPn);
    NTSTATUS RecommendVidPnTopology(_In_ CONST DXGKARG_RECOMMENDVIDPNTOPOLOGY *CONST pRecommendVidPnTopology);
    NTSTATUS RecommendMonitorModes(_In_ CONST DXGKARG_RECOMMENDMONITORMODES *CONST pRecommendMonitorModes);
    NTSTATUS EnumVidPnCofuncModality(_In_ CONST DXGKARG_ENUMVIDPNCOFUNCMODALITY *CONST pEnumCofuncModality);
    NTSTATUS SetVidPnSourceVisibility(_In_ CONST DXGKARG_SETVIDPNSOURCEVISIBILITY *pSetVidPnSourceVisibility);
    NTSTATUS CommitVidPn(_In_ CONST DXGKARG_COMMITVIDPN *CONST pCommitVidPn,
                         D3DDDIFORMAT requiredOutputFormat = D3DDDIFMT_UNKNOWN);
    NTSTATUS
    UpdateActiveVidPnPresentPath(_In_ CONST DXGKARG_UPDATEACTIVEVIDPNPRESENTPATH *CONST pUpdateActiveVidPnPresentPath);
    NTSTATUS QueryVidPnHWCapability(_Inout_ DXGKARG_QUERYVIDPNHWCAPABILITY *pVidPnHWCaps);
    NTSTATUS StopDeviceAndReleasePostDisplayOwnership(_In_ D3DDDI_VIDEO_PRESENT_TARGET_ID TargetId,
                                                      _Out_ DXGK_DISPLAY_INFORMATION *pDisplayInfo);
    NTSTATUS SystemDisplayEnable(_In_ D3DDDI_VIDEO_PRESENT_TARGET_ID TargetId,
                                 _In_ PDXGKARG_SYSTEM_DISPLAY_ENABLE_FLAGS Flags,
                                 _Out_ UINT *pWidth,
                                 _Out_ UINT *pHeight,
                                 _Out_ D3DDDIFORMAT *pColorFormat);
    VOID SystemDisplayWrite(_In_reads_bytes_(SourceHeight *SourceStride) VOID *pSource,
                            _In_ UINT SourceWidth,
                            _In_ UINT SourceHeight,
                            _In_ UINT SourceStride,
                            _In_ INT PositionX,
                            _In_ INT PositionY);
    NTSTATUS SetRegisterConfigInfo(void);

    PDXGKRNL_INTERFACE GetDxgkInterface(void)
    {
        return &m_DxgkInterface;
    }
#if defined(VIOGPU_NATIVE_CONTEXT)
    UINT Allocate2DResourceId(void);
    BOOLEAN Release2DResourceId(_In_ UINT resourceId);
    VIOGPU_HOST_CONTEXT_RESULT Create2DResourceBacking(_In_ UINT resourceId,
                                                       _In_ UINT format,
                                                       _In_ UINT width,
                                                       _In_ UINT height,
                                                       _In_ SIZE_T backingSize,
                                                       _In_reads_(entryCount) const GPU_MEM_ENTRY *entries,
                                                       _In_ UINT entryCount,
                                                       _Inout_ VIOGPU_2D_RESOURCE_STATE *resourceState,
                                                       _Inout_ ULONGLONG *resourceResetGeneration,
                                                       _In_ BOOLEAN guestBlob = FALSE,
                                                       _In_ BOOLEAN nativeAhb = FALSE,
                                                       _Out_opt_ VIOGPU_PRIMARY_SCANOUT_LAYOUT *nativeLayout = NULL);
    VIOGPU_HOST_CONTEXT_RESULT MapNativeAhbBlob(_In_ UINT resourceId,
                                                _In_ ULONGLONG offset,
                                                _In_ SIZE_T length,
                                                _Out_ BOOLEAN *hostMapped,
                                                _Outptr_result_bytebuffer_(length) PVOID *address);
    VIOGPU_HOST_CONTEXT_RESULT UnmapNativeAhbBlob(_In_ UINT resourceId);
    VIOGPU_HOST_CONTEXT_RESULT Destroy2DResource(_In_ UINT resourceId,
                                                 _Inout_ VIOGPU_2D_RESOURCE_STATE *resourceState,
                                                 _Inout_ ULONGLONG *resourceResetGeneration,
                                                 _Out_ BOOLEAN *released,
                                                 _In_ BOOLEAN retainIfBusy = FALSE);
    BOOLEAN Reconcile2DResourceAfterReset(_Inout_ VIOGPU_2D_RESOURCE_STATE *resourceState,
                                          _Inout_ ULONGLONG *resourceResetGeneration,
                                          _Out_ BOOLEAN *retired);
    VIOGPU_HOST_CONTEXT_RESULT Present2DResource(_In_ UINT resourceId,
                                                 _In_ ULONGLONG offset,
                                                 _In_ UINT width,
                                                 _In_ UINT height,
                                                 _In_ UINT x,
                                                 _In_ UINT y,
                                                 _Inout_ VIOGPU_2D_RESOURCE_STATE *resourceState,
                                                 _Inout_ ULONGLONG *resourceResetGeneration);
    VIOGPU_HOST_CONTEXT_RESULT Flush2DResource(_In_ UINT resourceId,
                                               _In_ UINT width,
                                               _In_ UINT height,
                                               _Inout_ VIOGPU_2D_RESOURCE_STATE *resourceState,
                                               _Inout_ ULONGLONG *resourceResetGeneration);
    VOID LatchFlippedScanout(_In_ UINT resourceId, _In_ UINT width, _In_ UINT height);
    /* True while resourceId is the last resource bound to the host scanout. */
    BOOLEAN IsActiveScanoutResource(_In_ UINT resourceId);
    NTSTATUS PublishPresentBlit(_In_ UINT width,
                                _In_ UINT height,
                                _In_ UINT sourcePitch,
                                _In_reads_bytes_(payloadSize) const BYTE *payload,
                                _In_ UINT payloadSize);
    /* Once the user-mode driver publishes frames, it owns the scanout: a flip
     * must not re-point the host at DWM's blank standard primary. */
    BOOLEAN IsUmdPresentActive(void)
    {
        return InterlockedCompareExchange(&m_UmdPresentActive, 0, 0) != 0;
    }
    VOID SetUmdPresentActive(void)
    {
        InterlockedExchange(&m_UmdPresentActive, 1);
        InterlockedIncrement(&m_PublishSequence);
    }

    /* Has the user-mode driver ever published a frame? The compositor renders
     * on the host, so its primary can be empty while the published surface
     * holds the real desktop. */
    BOOLEAN HasPublishedFrame(void)
    {
        return InterlockedCompareExchange(&m_UmdPresentActive, 0, 0) != 0;
    }
    BOOLEAN QueryDisplayColor(_Out_ VIOGPU_DISPLAY_COLOR_RESPONSE *caps);
    VIOGPU_HOST_CONTEXT_RESULT SetTargetTransform(ULONGLONG generation, const VIOGPU_DISPLAY_TRANSFORM *transform);
    VIOGPU_HOST_CONTEXT_RESULT SetResourceColor(_In_ const VIOGPU_SET_RESOURCE_COLOR *color);
    VIOGPU_HOST_CONTEXT_RESULT PresentColorResource(_In_ const VIOGPU_SET_RESOURCE_COLOR *color,
                                                    UINT width,
                                                    UINT height,
                                                    ULONGLONG resetGeneration,
                                                    BOOLEAN nativeAhb);
#if (DXGKDDI_INTERFACE_VERSION >= DXGKDDI_INTERFACE_VERSION_WDDM2_3)
    // Slot and event are changed under the same lock. A configuration owns the
    // same slot as a queued present, so an older worker cannot restore old modes.
    LONG m_ColorPresentPending = 0;
    KEVENT m_ColorPresentIdle;
    volatile LONG m_ColorPresentActive = 0;
    volatile LONG64 m_ColorPresentCompletedId = 0;
    volatile LONG m_ColorPresentCompletedEpoch = 0;
    ULONGLONG m_ColorPresentLastQueuedId = 0;
    ULONG m_ColorPresentQueuedEpoch = 0;
    KSPIN_LOCK m_ColorStateLock;
    VIOGPU_DISPLAY_COLOR_RESPONSE m_ColorCapabilities = {};
    DXGK_COLORIMETRY m_AdjustedColorimetry = {};
    BOOLEAN m_ColorTargetPoweredOff = FALSE;
    // The SDR monitor is present from the first query, as in the always-connected
    // baseline; the connection policy only pulses it for PQ renegotiation.
    volatile LONG m_ColorMonitorConnected = 1;
    volatile LONG m_ColorModeAvailable = 0;
    volatile LONG m_ColorModeEpoch = 0;
    // DxgkDdiDisplayDetectControl HPD state; enabled from enumeration.
    volatile LONG m_ColorHpdEnabled = 1;
    VOID RequestColorConnectionRefresh();
    // The video output child reported by QueryChildRelations for this start.
    VioGpuChildDescriptor ChildDescriptor() const
    {
        return VioGpuChildDescriptorFor(m_ChildDescriptorMode);
    }
    /* Which halves of the HDR claim this boot makes. Diagnostic only: the mask
     * can subtract from what the build would offer, never add to it, so every
     * other gate still has to pass. */
    BOOLEAN HdrTrialSourceModes() const
    {
        return (m_HdrTrialMask & VIOGPU_HDR_TRIAL_SOURCE_MODES) != 0;
    }
    BOOLEAN HdrTrialLinkCaps() const
    {
        return (m_HdrTrialMask & VIOGPU_HDR_TRIAL_LINK_CAPS) != 0;
    }
    BOOLEAN HdrTrialMonitorEdid() const
    {
        return (m_HdrTrialMask & VIOGPU_HDR_TRIAL_MONITOR_EDID) != 0;
    }
    BOOLEAN HdrTrialHighColor() const
    {
        return (m_HdrTrialMask & VIOGPU_HDR_TRIAL_HIGH_COLOR) != 0;
    }
    BOOLEAN HdrTrialTransformCaps() const
    {
        return (m_HdrTrialMask & VIOGPU_HDR_TRIAL_TRANSFORM_CAPS) != 0;
    }
    ULONG MonitorColorRange() const
    {
        return m_MonitorColorRange;
    }
    BOOLEAN SourceColorBasisPerFormat() const
    {
        return m_SourceColorBasisMode == VIOGPU_SOURCE_COLOR_BASIS_PER_FORMAT;
    }
    BOOLEAN IsNativeHdrModeAvailable() const
    {
        return !IsHardwareResetRequested() &&
               InterlockedCompareExchange(const_cast<volatile LONG *>(&m_ColorMonitorConnected), 0, 0) != 0 &&
               InterlockedCompareExchange(const_cast<volatile LONG *>(&m_ColorModeAvailable), 0, 0) != 0 &&
               static_cast<ULONG>(InterlockedCompareExchange(const_cast<volatile LONG *>(&m_ColorModeEpoch),
                                                             0,
                                                             0)) == QueryNativeFenceEpoch();
    }
    BOOLEAN BeginColorStateOperation(BOOLEAN wait);
    // Caller owns ColorStateOperation so CommitVidPn cannot change this mode.
    BOOLEAN MatchesNativeHdrMode(UINT width, UINT height) const
    {
        return IsNativeHdrModeAvailable() && !m_ColorTargetPoweredOff && m_CurrentMode.Flags.FrameBufferIsActive &&
               m_CurrentMode.DispInfo.ColorFormat == D3DDDIFMT_A2B10G10R10 && m_CurrentMode.DispInfo.Width == width &&
               m_CurrentMode.DispInfo.Height == height;
    }
    VOID EndColorStateOperation();
    VOID ClearColorPresentCompletion();
    BOOLEAN PublishColorPresentCompletion(ULONGLONG presentId, ULONGLONG address, ULONG epoch);
    class ColorStateOperation
    {
      public:
        explicit ColorStateOperation(VioGpuDod *adapter)
            : m_Adapter(adapter), m_Acquired(adapter->BeginColorStateOperation(TRUE))
        {
        }
        ~ColorStateOperation()
        {
            if (m_Acquired)
            {
                m_Adapter->EndColorStateOperation();
            }
        }
        BOOLEAN Acquired() const
        {
            return m_Acquired;
        }
        ColorStateOperation(const ColorStateOperation &) = delete;
        ColorStateOperation &operator=(const ColorStateOperation &) = delete;

      private:
        VioGpuDod *m_Adapter;
        BOOLEAN m_Acquired;
    };
#endif
    VIOGPU_HOST_CONTEXT_RESULT Set2DScanout(_In_ UINT scanoutId,
                                            _In_ UINT resourceId,
                                            _In_ UINT width,
                                            _In_ UINT height,
                                            _Out_ UINT *previousResourceId,
                                            _In_opt_ const VIOGPU_PRIMARY_SCANOUT_LAYOUT *layout = NULL,
                                            _In_ BOOLEAN nativeResource = FALSE,
                                            _In_ BOOLEAN nativeAhb = FALSE);
    VIOGPU_HOST_CONTEXT_RESULT FlushNativeScanout(_In_ UINT resourceId, _In_ UINT width, _In_ UINT height);
    VIOGPU_HOST_CONTEXT_RESULT Detach2DScanoutResource(_In_ UINT resourceId, _Out_ BOOLEAN *detached);
    BOOLEAN Query2DScanoutResource(_In_ UINT resourceId, _Out_ BOOLEAN *active);
    PGPU_VBUFFER PrepareNativeSubmit(_In_ UINT contextId, _In_ const void *command, _In_ UINT commandSize);
    BOOLEAN QueueNativeAhbOperation(UINT resourceId, ULONGLONG expectedResetGeneration, ULONGLONG sequence,
                                    BOOLEAN present, VIOGPU_NATIVE_AHB_COMPLETION completion, PVOID context, BOOLEAN refresh = FALSE,
                                    const VIOGPU_SCANOUT_GEOMETRY *geometry = NULL);
    __declspec(code_seg(".text")) VOID RequestNativeAhbRefreshWork(void);
    VOID BeginNativeAhbPagingTransfer(void);
    VOID EndNativeAhbPagingTransfer(void);
    BOOLEAN HasNativeAhbPagingTransfers(void)
    {
        return InterlockedCompareExchange(&m_NativeAhbPagingTransfers, 0, 0) != 0;
    }
    VOID PollControlQueue(void);
    BOOLEAN SupportsNativeAhbPaging() const;
    BOOLEAN SupportsNativeScanoutGeometry() const;
    BOOLEAN SupportsNativeBlt() const;
    __declspec(code_seg(".text")) ULONGLONG QueryNativeBltInvalidationEpoch();
    __declspec(code_seg(".text")) VOID InvalidateNativeBltAtAnyIrql();
    __declspec(code_seg(".text")) VOID ForgetNativeBltScanout(UINT resourceId = 0, ULONGLONG localReset = 0);
    __declspec(code_seg(".text")) BOOLEAN HasNativeBltRefreshRetry();
    __declspec(code_seg(".text")) LONGLONG NativeBltRefreshWait();
    BOOLEAN RefreshNativeBltScanout(BOOLEAN requested);
    VIOGPU_HOST_CONTEXT_RESULT QueryNativeBlt(UINT resourceId, ULONGLONG localReset, ULONGLONG cookie,
                                             VIOGPU_NATIVE_BLT_IDENTITY *identity);
    VIOGPU_HOST_CONTEXT_RESULT CopyNativeBlt(const VIOGPU_NATIVE_BLT_COMMAND *command,
        const VIOGPU_NATIVE_BLT_REGION *regions, ULONGLONG localReset,
        VIOGPU_NATIVE_BLT_RESPONSE *completed, UINT *rejectionType);
    BOOLEAN QueryNativeScanoutState(VIOGPU_SCANOUT_GEOMETRY *geometry,
                                    VIOGPU_SCANOUT_PROFILE *profile, ULONGLONG *localReset);
    BOOLEAN NativeScanoutBindingCurrent(const VIOGPU_SCANOUT_BINDING *binding);
    VIOGPU_HOST_CONTEXT_RESULT BindNativeScanoutProfile(UINT resource, ULONGLONG key, ULONGLONG localReset,
        const VIOGPU_SCANOUT_GEOMETRY *geometry, const VIOGPU_SCANOUT_PROFILE *profile,
        VIOGPU_SCANOUT_BINDING *binding);
    /* Producer final-render, complete VidPN and all consumer admission are
     * not implemented yet. Host profile flags cannot enable those facts. */
    BOOLEAN NativeScanoutProfileReady() const { return FALSE; }
    BOOLEAN NativeScanoutDiagnosticEnabled() const
    {
        return m_Flags.NativeScanoutGeometryDiagnostic && IsNativeAhbScanoutEnabled() && !IsRenderOnly();
    }
    /* Diagnostic mechanisms are not observed producer or production readiness. */
    UINT NativeScanoutDiagnosticMechanisms() const { return 63U; }
    VOID RecordNativeDiagnosticDdi(const D3DKMDT_VIDPN_SOURCE_MODE *source,
        const D3DKMDT_VIDPN_PRESENT_PATH *path, const D3DKMDT_VIDEO_SIGNAL_INFO *signal,
        HANDLE primary, UINT stage, NTSTATUS status, const VIOGPU_NATIVE_SCANOUT_MODE *mode = NULL);
    VOID RecordNativeDiagnosticCursor(const DXGKARG_SETPOINTERPOSITION *position,
                                      const DXGKARG_SETPOINTERSHAPE *shape);
    VOID RecordNativeValidation(VIOGPU_NATIVE_VALIDATION_RECORD *record, NTSTATUS status);
    BOOLEAN QueryReservedNativeScanoutMode(VIOGPU_NATIVE_SCANOUT_MODE *mode, BOOLEAN *committed);
    BOOLEAN ReserveNativeScanoutMode(VIOGPU_NATIVE_SCANOUT_MODE *mode);
    BOOLEAN NativeScanoutModeEligible(const VIOGPU_NATIVE_SCANOUT_MODE *mode, BOOLEAN committedOnly);
    BOOLEAN PrepareNativeDiagnosticMode(VIOGPU_NATIVE_SCANOUT_MODE *mode,
        VIDEO_MODE_INFORMATION *physicalInfo, VIOGPU_DISPLAY_TIMING *physicalTiming,
        D3DKMDT_VIDEO_SIGNAL_INFO *signal, USHORT *logicalIndex);
    VIOGPU_HOST_CONTEXT_RESULT PageNativeAhb(UINT resourceId, ULONGLONG generation, UINT operation,
                                            ULONGLONG offset, UINT length, UINT pattern, PVOID data);
    BOOLEAN RefreshNativeSubmit(_In_ PGPU_VBUFFER buffer, _In_ const void *command, _In_ UINT commandSize, BOOLEAN resize = FALSE);
    int QueueNativeSubmit(_In_ PGPU_VBUFFER buffer, _In_ ULONGLONG fenceId);
    BOOLEAN ReleaseNativeSubmitBuffer(_In_ PGPU_VBUFFER buffer);
    BOOLEAN IsNativeContextGenerationCurrent(_In_ LONG generation, _In_ ULONGLONG resetGeneration) const;
    BOOLEAN IsNativeContextResetRetired(_In_ ULONGLONG resetGeneration) const;
    UINT AllocateNativeResourceId(_In_ ULONGLONG expectedResetGeneration);
    BOOLEAN AcquireNativeContextSnapshotForAllocation(_In_ ULONGLONG requestedIova,
                                                      _In_ SIZE_T backingSize,
                                                      _In_ ULONGLONG expectedResetGeneration,
                                                      _In_ UINT expectedContextId,
                                                      _Out_ VIOGPU_NATIVE_CONTEXT_SNAPSHOT *snapshot) const;
#endif
    _IRQL_requires_max_(DISPATCH_LEVEL) BOOLEAN QueryNativeContextReadiness(_Out_ PGPU_CAPSET_DRM capset,
                                                                            _Out_opt_ UINT *capsetVersion,
                                                                            _Out_opt_ UINT *capsetSize,
                                                                            _Out_opt_ ULONGLONG *resetGeneration,
                                                                            _Out_opt_ LUID *adapterLuid = NULL);
    _IRQL_requires_max_(PASSIVE_LEVEL) VOID SetNativeAdapterLuid(_In_opt_ const LUID *adapterLuid);
    _IRQL_requires_max_(PASSIVE_LEVEL) BOOLEAN QueryNativeSurfaceCapabilities(
        _Out_ ULONGLONG *resetGeneration, _Out_ UINT *capabilities);
    NTSTATUS CreateNativeContext(_Inout_ VIOGPU_NATIVE_CONTEXT_REGISTRATION *context,
                                 _In_ ULONGLONG expectedResetGeneration);
    NTSTATUS DestroyNativeContext(_Inout_ VIOGPU_NATIVE_CONTEXT_REGISTRATION *context, _Out_ BOOLEAN *released);
    BOOLEAN IsHardwareResetRequested(void) const
    {
        return InterlockedCompareExchange(&m_HardwareResetState, VioGpuHardwareActive, VioGpuHardwareActive) !=
               VioGpuHardwareActive;
    }
    VIOGPU_HARDWARE_RESET_STATE QueryHardwareResetState(void) const
    {
        return static_cast<VIOGPU_HARDWARE_RESET_STATE>(InterlockedCompareExchange(&m_HardwareResetState,
                                                                                   VioGpuHardwareActive,
                                                                                   VioGpuHardwareActive));
    }
    __declspec(noinline) VOID RequestHardwareResetAtAnyIrql(void);
#if defined(VIOGPU_NATIVE_CONTEXT)
    /* DxgkCbSynchronizeExecution has three failure exits and a dropped
     * completion from any of them leaves the video scheduler spinning on a
     * packet it can never retire.  Publishing which exit ran, and how often, is
     * what separates them from outside the guest. */
    VOID RecordNativeNotifyFailure(_In_ DWORD reason, _In_ NTSTATUS status)
    {
        InterlockedExchange(&m_NativeNotifyFailureReason, static_cast<LONG>(reason));
        InterlockedExchange(&m_NativeNotifyFailureStatus, static_cast<LONG>(status));
        InterlockedIncrement(&m_NativeNotifyFailureCount);
    }
    DWORD ReadNativeNotifyFailureReason(void)
    {
        return static_cast<DWORD>(InterlockedCompareExchange(&m_NativeNotifyFailureReason, 0, 0));
    }
    DWORD ReadNativeNotifyFailureStatus(void)
    {
        return static_cast<DWORD>(InterlockedCompareExchange(&m_NativeNotifyFailureStatus, 0, 0));
    }
    VOID RecordUnansweredPresentRoundTrip(void)
    {
        InterlockedIncrement(&m_UnansweredPresentRoundTrips);
    }
    DWORD ReadUnansweredPresentRoundTrips(void)
    {
        return static_cast<DWORD>(InterlockedCompareExchange(&m_UnansweredPresentRoundTrips, 0, 0));
    }
    DWORD ReadNativeNotifyFailureCount(void)
    {
        return static_cast<DWORD>(InterlockedCompareExchange(&m_NativeNotifyFailureCount, 0, 0));
    }
    /* The native-context failure handler has eight call sites in the virtqueue
     * and control-queue error paths; publishing which one ran is the only way to
     * name the fault that closes the submission gate. */
    VOID RecordNativeContextFailProvenance(_In_ ULONG_PTR callerRva, _In_ LONG site)
    {
        InterlockedIncrement(&m_NativeContextFailCount);
        /* First-writer for the site that opened the episode, last-writer for the
         * most recent one.  The RVA is kept beside the tag because a tag names the
         * gate while the RVA separates several gates inside one function -- which
         * is exactly the case in ImportNativeSharedResource. */
        InterlockedCompareExchange(&m_NativeContextFailFirstSite, site, VioGpuNativeFailSiteNone);
        InterlockedExchange(&m_NativeContextFailLastSite, site);
        if (callerRva != 0 && callerRva <= MAXULONG)
        {
            InterlockedExchange(&m_NativeContextFailCallerRva, static_cast<LONG>(callerRva));
            /* Last-writer only names whoever re-failed an already dead context.
             * NativeHardwareResetFirstCallerRva resolves to
             * FailNativeContextAtAnyIrql+0xB8, and NotifyNativeSubmissionFault
             * requests the reset before it calls that function, so the origin
             * is one of the direct call sites and only a first-writer field
             * can name it. */
            InterlockedCompareExchange(&m_NativeContextFailFirstCallerRva, static_cast<LONG>(callerRva), 0);
        }
    }
    /* First-writer, so a later stale generation cannot erase the one that
     * started the episode; the count stays monotonic beside it.  Site is
     * claimed with the same compare-exchange discipline as the RVA, because a
     * reader that trusted a last-writer site could attribute the first
     * escalation to whichever check ran most recently. */
    VOID RecordNativeContextGenerationStale(_In_ ULONG_PTR callerRva, _In_ LONG site)
    {
        InterlockedIncrement(&m_NativeContextGenerationStaleCount);
        if (callerRva != 0 && callerRva <= MAXULONG)
        {
            InterlockedCompareExchange(&m_NativeContextGenerationStaleFirstCallerRva,
                                       static_cast<LONG>(callerRva),
                                       0);
        }
        InterlockedCompareExchange(&m_NativeContextGenerationStaleFirstSite, site, 0);
    }
    /* Record one GEM_NEW submit outcome.  Called on every submit, confirmed or
     * not, so m_NativeGuestAllocRecordCount witnesses that this ran at all. */
    VOID RecordNativeGuestAllocSubmit(_In_ LONG result,
                                      _In_ LONG submitted,
                                      _In_ LONG completed,
                                      _In_ LONG waitSlices,
                                      _In_ ULONG_PTR callerRva)
    {
        InterlockedIncrement(&m_NativeGuestAllocRecordCount);
        InterlockedExchange(&m_NativeGuestAllocLastResult, result);
        InterlockedExchange(&m_NativeGuestAllocLastSubmitted, submitted);
        InterlockedExchange(&m_NativeGuestAllocLastCompleted, completed);
        for (LONG observed = InterlockedCompareExchange(&m_NativeSynchronousMaxWaitSlices, 0, 0);
             waitSlices > observed;)
        {
            LONG previous = InterlockedCompareExchange(&m_NativeSynchronousMaxWaitSlices, waitSlices, observed);
            if (previous == observed)
            {
                break;
            }
            observed = previous;
        }
        if (result == VioGpuHostContextConfirmed)
        {
            return;
        }
        if (result == VioGpuHostContextUnknown)
        {
            InterlockedIncrement(&m_NativeGuestAllocUnansweredCount);
        }
        else if (result == VioGpuHostContextRejected)
        {
            InterlockedIncrement(&m_NativeGuestAllocRejectedCount);
        }
        else
        {
            InterlockedIncrement(&m_NativeGuestAllocNotSubmittedCount);
        }
        /* VioGpuHostContextNotSubmitted is 0, so the result field cannot double
         * as the claim; take the claim first, then publish. */
        if (InterlockedCompareExchange(&m_NativeGuestAllocFirstFailClaim, TRUE, FALSE) != FALSE)
        {
            return;
        }
        InterlockedExchange(&m_NativeGuestAllocFirstFailResult, result);
        InterlockedExchange(&m_NativeGuestAllocFirstFailSubmitted, submitted);
        InterlockedExchange(&m_NativeGuestAllocFirstFailCompleted, completed);
        InterlockedExchange(&m_NativeGuestAllocFirstFailWaitSlices, waitSlices);
        if (callerRva != 0 && callerRva <= MAXULONG)
        {
            InterlockedExchange(&m_NativeGuestAllocFirstFailCallerRva, static_cast<LONG>(callerRva));
        }
        InterlockedExchange(&m_NativeGuestAllocFirstFailValid, TRUE);
    }
    DWORD ReadNativeGuestAllocRecordCount(void)
    {
        return static_cast<DWORD>(InterlockedCompareExchange(&m_NativeGuestAllocRecordCount, 0, 0));
    }
    DWORD ReadNativeGuestAllocUnansweredCount(void)
    {
        return static_cast<DWORD>(InterlockedCompareExchange(&m_NativeGuestAllocUnansweredCount, 0, 0));
    }
    DWORD ReadNativeGuestAllocRejectedCount(void)
    {
        return static_cast<DWORD>(InterlockedCompareExchange(&m_NativeGuestAllocRejectedCount, 0, 0));
    }
    DWORD ReadNativeGuestAllocNotSubmittedCount(void)
    {
        return static_cast<DWORD>(InterlockedCompareExchange(&m_NativeGuestAllocNotSubmittedCount, 0, 0));
    }
    DWORD ReadNativeGuestAllocLastResult(void)
    {
        return static_cast<DWORD>(InterlockedCompareExchange(&m_NativeGuestAllocLastResult, 0, 0));
    }
    DWORD ReadNativeGuestAllocLastSubmitted(void)
    {
        return static_cast<DWORD>(InterlockedCompareExchange(&m_NativeGuestAllocLastSubmitted, 0, 0));
    }
    DWORD ReadNativeGuestAllocLastCompleted(void)
    {
        return static_cast<DWORD>(InterlockedCompareExchange(&m_NativeGuestAllocLastCompleted, 0, 0));
    }
    DWORD ReadNativeGuestAllocFirstFailValid(void)
    {
        return static_cast<DWORD>(InterlockedCompareExchange(&m_NativeGuestAllocFirstFailValid, 0, 0));
    }
    DWORD ReadNativeGuestAllocFirstFailResult(void)
    {
        return static_cast<DWORD>(InterlockedCompareExchange(&m_NativeGuestAllocFirstFailResult, 0, 0));
    }
    DWORD ReadNativeGuestAllocFirstFailSubmitted(void)
    {
        return static_cast<DWORD>(InterlockedCompareExchange(&m_NativeGuestAllocFirstFailSubmitted, 0, 0));
    }
    DWORD ReadNativeGuestAllocFirstFailCompleted(void)
    {
        return static_cast<DWORD>(InterlockedCompareExchange(&m_NativeGuestAllocFirstFailCompleted, 0, 0));
    }
    DWORD ReadNativeGuestAllocFirstFailWaitSlices(void)
    {
        return static_cast<DWORD>(InterlockedCompareExchange(&m_NativeGuestAllocFirstFailWaitSlices, 0, 0));
    }
    DWORD ReadNativeGuestAllocFirstFailCallerRva(void)
    {
        return static_cast<DWORD>(InterlockedCompareExchange(&m_NativeGuestAllocFirstFailCallerRva, 0, 0));
    }
    DWORD ReadNativeSynchronousMaxWaitSlices(void)
    {
        return static_cast<DWORD>(InterlockedCompareExchange(&m_NativeSynchronousMaxWaitSlices, 0, 0));
    }
    VOID CountNativePagingResetSuppressed(void)
    {
        InterlockedIncrement(&m_NativePagingResetSuppressedCount);
    }
    DWORD ReadNativePagingResetSuppressedCount(void)
    {
        return static_cast<DWORD>(InterlockedCompareExchange(&m_NativePagingResetSuppressedCount, 0, 0));
    }
    /* Every ResetDevice() path reaches FailNativeContextAtAnyIrql through the
     * same frame, so the failure provenance above always resolves to
     * ResetDevice+0x60 and cannot tell a scheduler preemption from a power
     * transition or a TDR.  Record ResetDevice's own caller as well, and count
     * the calls so a single boot-time reset is distinguishable from a loop. */
    VOID RecordResetDeviceProvenance(_In_ ULONG_PTR callerRva)
    {
        InterlockedIncrement(&m_ResetDeviceCount);
        if (callerRva != 0 && callerRva <= MAXULONG)
        {
            InterlockedExchange(&m_ResetDeviceCallerRva, static_cast<LONG>(callerRva));
        }
    }
    /* IsNativeContextGenerationCurrent() begins with !IsHardwareResetRequested(),
     * so once this latch is set every AcquireNativeContextSnapshot fails for
     * every context, for the rest of the boot -- which presents as a map-side
     * snapshot refusal with a perfectly consistent allocation.  The caller RVA
     * that set it was recorded but never published; publish it. */
    DWORD ReadHardwareResetState(void)
    {
        return static_cast<DWORD>(InterlockedCompareExchange(&m_HardwareResetState, 0, 0));
    }
    DWORD ReadHardwareResetCallerRva(void)
    {
        return static_cast<DWORD>(InterlockedCompareExchange(&m_HardwareResetCallerRva, 0, 0));
    }
    /* m_HardwareResetCallerRva deliberately publishes the most recent
     * requester, which cannot answer who started a latch that every later
     * refusal then re-requests.  Keep the first requester of each latch
     * separately so cause and consequence can be told apart. */
    DWORD ReadHardwareResetFirstCallerRva(void)
    {
        return static_cast<DWORD>(InterlockedCompareExchange(&m_HardwareResetFirstCallerRva, 0, 0));
    }
    __declspec(code_seg(".text")) VOID RecordFirstResetRequest(_In_ ULONG_PTR callerRva);
    BOOLEAN GetFirstResetRequest(_Out_ VIOGPU_RESET_REQUEST_DIAGNOSTIC *diagnostic);
    VOID RecordNative2DDestroyFailure(_In_ ULONG stage, _In_ UINT resourceId, _In_ ULONG state,
                                     _In_ ULONGLONG resourceGeneration, _In_ ULONGLONG adapterGeneration,
                                     _In_ VIOGPU_HOST_CONTEXT_RESULT result);
    BOOLEAN GetFirst2DDestroyFailure(_Out_ VIOGPU_2D_DESTROY_DIAGNOSTIC *diagnostic);
    /* FailNativeContextAtAnyIrql is what sets the reset latch, and it already
     * records its own caller -- that value just never reached the driver key. */
    DWORD ReadNativeContextFailCallerRva(void)
    {
        return static_cast<DWORD>(InterlockedCompareExchange(&m_NativeContextFailCallerRva, 0, 0));
    }
    DWORD ReadNativeContextFailFirstCallerRva(void)
    {
        return static_cast<DWORD>(InterlockedCompareExchange(&m_NativeContextFailFirstCallerRva, 0, 0));
    }
    DWORD ReadNativeContextFailCount(void)
    {
        return static_cast<DWORD>(InterlockedCompareExchange(&m_NativeContextFailCount, 0, 0));
    }
    DWORD ReadNativeContextFailFirstSite(void)
    {
        return static_cast<DWORD>(InterlockedCompareExchange(&m_NativeContextFailFirstSite, 0, 0));
    }
    DWORD ReadNativeContextFailLastSite(void)
    {
        return static_cast<DWORD>(InterlockedCompareExchange(&m_NativeContextFailLastSite, 0, 0));
    }
    /* An UNREF whose completion could not be proven.  The count released here is
     * the guest's own reference, which is certain to be over: resource ids are
     * monotonic and never reused, and this is the allocation's teardown path.
     * What stays unknown is whether the Host still holds the object, and that is
     * recorded rather than used to block anything.
     *
     * NativeOwnerUnprovenReleaseTotal == 0 means this path never ran, and nothing
     * derived from the other two values means anything in that case.  It does not
     * mean "no unproven release happened" until the total is known to be live --
     * the same rule as NativeContextFailFirstSite, which has now saved two
     * conclusions from being drawn out of a silent counter. */
    VOID RecordNativeOwnerUnprovenRelease(_In_ ULONG_PTR callerRva, _In_ LONG site)
    {
        InterlockedIncrement(&m_NativeOwnerUnprovenReleaseTotal);
        if (callerRva != 0 && callerRva <= MAXULONG)
        {
            InterlockedCompareExchange(&m_NativeOwnerUnprovenReleaseFirstCallerRva,
                                       static_cast<LONG>(callerRva),
                                       0);
        }
        InterlockedCompareExchange(&m_NativeOwnerUnprovenReleaseFirstSite, site, 0);
    }
    DWORD ReadNativeOwnerUnprovenReleaseTotal(void)
    {
        return static_cast<DWORD>(InterlockedCompareExchange(&m_NativeOwnerUnprovenReleaseTotal, 0, 0));
    }
    DWORD ReadNativeOwnerUnprovenReleaseFirstSite(void)
    {
        return static_cast<DWORD>(InterlockedCompareExchange(&m_NativeOwnerUnprovenReleaseFirstSite, 0, 0));
    }
    DWORD ReadNativeOwnerUnprovenReleaseFirstCallerRva(void)
    {
        return static_cast<DWORD>(InterlockedCompareExchange(&m_NativeOwnerUnprovenReleaseFirstCallerRva, 0, 0));
    }
    DWORD ReadNativeContextGenerationStaleCount(void)
    {
        return static_cast<DWORD>(InterlockedCompareExchange(&m_NativeContextGenerationStaleCount, 0, 0));
    }
    DWORD ReadNativeContextGenerationStaleFirstSite(void)
    {
        return static_cast<DWORD>(InterlockedCompareExchange(&m_NativeContextGenerationStaleFirstSite, 0, 0));
    }
    DWORD ReadNativeContextGenerationStaleFirstCallerRva(void)
    {
        return static_cast<DWORD>(
            InterlockedCompareExchange(&m_NativeContextGenerationStaleFirstCallerRva, 0, 0));
    }
    VOID RecordNativeContextLifecycleTimeout(void)
    {
        InterlockedIncrement(&m_NativeContextLifecycleTimeoutCount);
    }
    VOID RecordNativeContextLifecycleTimeoutStage(void)
    {
        InterlockedExchange(&m_NativeContextLifecycleTimeoutStage,
                            InterlockedCompareExchange(&m_NativeContextDestroyCurrentStage, 0, 0));
    }
    VOID RecordNativeContextLifecycleGaveUp(void)
    {
        InterlockedIncrement(&m_NativeContextLifecycleGaveUpCount);
    }
    /* Last path to take the mutex.  A leaked mutex times every later waiter
     * out, and this names the path that is still holding it. */
    VOID RecordNativeContextLifecycleHolder(_In_ ULONG_PTR callerRva)
    {
        if (callerRva != 0 && callerRva <= MAXULONG)
        {
            InterlockedExchange(&m_NativeContextLifecycleHolderRva, static_cast<LONG>(callerRva));
        }
        InterlockedExchange64(&m_NativeContextLifecycleAcquireTime, static_cast<LONG64>(KeQueryInterruptTime()));
    }
    /* How long the present holder has held the mutex when a waiter gives up on
     * an attempt.  The holder RVA alone cannot say whether one hold is long or
     * many short holds are starving the waiter. */
    VOID RecordNativeContextLifecycleHeld(void)
    {
        LONG64 acquired = InterlockedCompareExchange64(&m_NativeContextLifecycleAcquireTime, 0, 0);
        if (acquired == 0)
        {
            return;
        }
        ULONGLONG now = KeQueryInterruptTime();
        ULONGLONG heldMs = now > static_cast<ULONGLONG>(acquired) ? (now - static_cast<ULONGLONG>(acquired)) / 10000
                                                                  : 0;
        LONG previous = InterlockedCompareExchange(&m_NativeContextLifecycleHeldMs, 0, 0);
        if (heldMs <= MAXLONG && static_cast<LONG>(heldMs) > previous)
        {
            InterlockedExchange(&m_NativeContextLifecycleHeldMs, static_cast<LONG>(heldMs));
        }
    }
    DWORD ReadNativeContextLifecycleTimeoutCount(void)
    {
        return static_cast<DWORD>(InterlockedCompareExchange(&m_NativeContextLifecycleTimeoutCount, 0, 0));
    }
    DWORD ReadNativeContextLifecycleGaveUpCount(void)
    {
        return static_cast<DWORD>(InterlockedCompareExchange(&m_NativeContextLifecycleGaveUpCount, 0, 0));
    }
    DWORD ReadNativeContextLifecycleHolderRva(void)
    {
        return static_cast<DWORD>(InterlockedCompareExchange(&m_NativeContextLifecycleHolderRva, 0, 0));
    }
    DWORD ReadNativeContextLifecycleTimeoutStage(void)
    {
        return static_cast<DWORD>(InterlockedCompareExchange(&m_NativeContextLifecycleTimeoutStage, 0, 0));
    }
    DWORD ReadNativeContextLifecycleHeldMs(void)
    {
        return static_cast<DWORD>(InterlockedCompareExchange(&m_NativeContextLifecycleHeldMs, 0, 0));
    }
    /* Kept apart from the lifecycle counters: sharing them made a scanout
     * timeout look like a lifecycle timeout while the lifecycle holder RVA and
     * acquire time stayed stale, which is not a distinction that can be undone
     * after the fact. */
    VOID RecordScanoutWaitTimeout(void)
    {
        InterlockedIncrement(&m_ScanoutWaitTimeoutCount);
    }
    VOID RecordScanoutWaitGaveUp(void)
    {
        InterlockedIncrement(&m_ScanoutWaitGaveUpCount);
    }
    VOID RecordScanoutWaitHolder(_In_ ULONG_PTR callerRva)
    {
        if (callerRva != 0 && callerRva <= MAXULONG)
        {
            InterlockedExchange(&m_ScanoutWaitHolderRva, static_cast<LONG>(callerRva));
        }
    }
    DWORD ReadScanoutWaitTimeoutCount(void)
    {
        return static_cast<DWORD>(InterlockedCompareExchange(&m_ScanoutWaitTimeoutCount, 0, 0));
    }
    DWORD ReadScanoutWaitGaveUpCount(void)
    {
        return static_cast<DWORD>(InterlockedCompareExchange(&m_ScanoutWaitGaveUpCount, 0, 0));
    }
    DWORD ReadScanoutWaitHolderRva(void)
    {
        return static_cast<DWORD>(InterlockedCompareExchange(&m_ScanoutWaitHolderRva, 0, 0));
    }
    VOID CountDisplayEvent(_In_ ULONG index)
    {
        if (index < ARRAYSIZE(m_DisplayCounters))
        {
            InterlockedIncrement(&m_DisplayCounters[index]);
        }
    }
    VOID RecordDisplayValue(_In_ ULONG index, _In_ LONG value)
    {
        if (index < ARRAYSIZE(m_DisplayCounters))
        {
            InterlockedExchange(&m_DisplayCounters[index], value);
        }
    }
    VOID RecordDisplayMaximum(_In_ ULONG index, _In_ LONG value)
    {
        if (index >= ARRAYSIZE(m_DisplayCounters))
        {
            return;
        }
        LONG observed = InterlockedCompareExchange(&m_DisplayCounters[index], 0, 0);
        while (value > observed)
        {
            LONG previous = InterlockedCompareExchange(&m_DisplayCounters[index], value, observed);
            if (previous == observed)
            {
                break;
            }
            observed = previous;
        }
    }
    DWORD ReadDisplayCounter(_In_ ULONG index)
    {
        return index < ARRAYSIZE(m_DisplayCounters) ? static_cast<DWORD>(InterlockedCompareExchange(&m_DisplayCounters[index],
                                                                                                    0,
                                                                                                    0))
                                                    : 0;
    }
    /* Every path into the reset latch runs through NotifyNativeSubmissionFault,
     * which already records the return address of whichever of its callers ran
     * first.  Without that value the two published frames are the same for all
     * of them, so the entry point cannot be told apart. */
    DWORD ReadNativeSubmissionFaultCallerRva(void)
    {
        return static_cast<DWORD>(InterlockedCompareExchange(&m_NativeSubmissionFaultCallerRva, 0, 0));
    }
    DWORD ReadNativeSubmissionFaultPresentSubmitStage(void)
    {
        return static_cast<DWORD>(InterlockedCompareExchange(&m_NativeSubmissionFaultPresentSubmitStage, 0, 0));
    }
    DWORD ReadNativeSubmissionFaultPresentSubmitStatus(void)
    {
        return static_cast<DWORD>(InterlockedCompareExchange(&m_NativeSubmissionFaultPresentSubmitStatus, 0, 0));
    }
    DWORD ReadNativeSubmissionFaultPresentSubmitDetail(void)
    {
        return static_cast<DWORD>(InterlockedCompareExchange(&m_NativeSubmissionFaultPresentSubmitDetail, 0, 0));
    }
    DWORD ReadResetDeviceCallerRva(void)
    {
        return static_cast<DWORD>(InterlockedCompareExchange(&m_ResetDeviceCallerRva, 0, 0));
    }
    DWORD ReadResetDeviceCount(void)
    {
        return static_cast<DWORD>(InterlockedCompareExchange(&m_ResetDeviceCount, 0, 0));
    }
#endif
    BOOLEAN IsHardwareInterruptDispatchAllowed(void) const
    {
        LONG state = InterlockedCompareExchange(&m_HardwareResetState, VioGpuHardwareActive, VioGpuHardwareActive);
        return state == VioGpuHardwareActive || state == VioGpuHardwareRecovering;
    }
#if defined(VIOGPU_NATIVE_CONTEXT)
    BOOLEAN AcquireNativeSubmissionOperation(void) const;
    void ReleaseNativeSubmissionOperation(void) const;
    void NotifyNativeSubmissionCompletion(_In_ UINT fenceId,
                                          _In_ UINT nodeOrdinal,
                                          _In_ UINT engineOrdinal,
                                          _In_ BOOLEAN queueDpc);
    __declspec(noinline) void NotifyNativeSubmissionFault(_In_ UINT fenceId,
                                                          _In_ NTSTATUS status,
                                                          _In_ UINT nodeOrdinal,
                                                          _In_ UINT engineOrdinal,
                                                          _In_ BOOLEAN queueDpc,
                                                          _In_ DWORD presentSubmitStage = 0,
                                                          _In_ NTSTATUS presentSubmitStatus = STATUS_SUCCESS,
                                                          _In_ DWORD presentSubmitDetail = 0);
    void NotifyNativeSoftwareCompletion(_In_ UINT fenceId, _In_ UINT nodeOrdinal, _In_ UINT engineOrdinal);
    BOOLEAN QueueNativeSoftwareSubmissionCompletion(_In_ UINT fenceId, _In_ UINT nodeOrdinal, _In_ UINT engineOrdinal);
    BOOLEAN DrainNativeSoftwareSubmissionCompletionsFromDpc(void);
    BOOLEAN CompleteNativeSystemSubmission(_In_ UINT fenceId, _In_ UINT nodeOrdinal, _In_ UINT engineOrdinal);
    BOOLEAN NotifyNativeCompletedFence(_In_ UINT completedFence,
                                       _In_ UINT nodeOrdinal,
                                       _In_ UINT engineOrdinal,
                                       _In_ BOOLEAN queueDpc);
    __declspec(noinline) __declspec(code_seg(".text"))
    BOOLEAN NotifyNativeSchedulerInterrupt(_In_ const DXGKARGCB_NOTIFY_INTERRUPT_DATA *notification,
                                           _In_ BOOLEAN queueDpc,
                                           _In_ ULONG fenceEpoch = 0);
    __declspec(noinline) __declspec(code_seg(".text"))
    BOOLEAN PrepareNativeSchedulerNotificationAtDirql(_Inout_ DXGKARGCB_NOTIFY_INTERRUPT_DATA *notification,
                                                      _In_ ULONG fenceEpoch);
    ULONG QueryNativeFenceEpoch(void) const
    {
        return static_cast<ULONG>(InterlockedCompareExchange(const_cast<volatile LONG *>(&m_NativeFenceEpoch), 0, 0));
    }
    BOOLEAN RecordNativeSubmissionFence(_In_ UINT fenceId);
    BOOLEAN RetireNativeSubmissionFence(_In_ UINT fenceId, _Out_ UINT *completedFence);
    BOOLEAN IsNativeFenceQueueEmpty(void);
    void ResetNativeFenceTracker(void);
    void InvalidateNativeFenceTracker(void);
    void CompleteNativeFenceReset(void);
    /* DxgkDdiPreemptCommand arrives while Native Context work is still in
     * flight - that is the only time the scheduler asks for a preemption.  The
     * transport has no Host cancellation primitive, so the request cannot abort
     * that work, but the adapter is not faulted either.  Latch the requested
     * fence and report DXGK_INTERRUPT_DMA_PREEMPTED once the submission queue
     * drains: by then nothing from the preempted packet can still reach guest
     * memory, which is the property the previous unconditional ResetDevice()
     * was protecting - at the cost of never reporting the preemption at all. */
    BOOLEAN DeferNativePreemption(_In_ UINT preemptionFence, _In_ ULONG fenceEpoch);
    BOOLEAN ReportDeferredNativePreemption(void);
    void DiscardDeferredNativePreemption(void);
    DWORD ReadNativePreemptDeferredCount(void)
    {
        return static_cast<DWORD>(InterlockedCompareExchange(&m_NativePreemptDeferredCount, 0, 0));
    }
    DWORD ReadNativePreemptReportedCount(void)
    {
        return static_cast<DWORD>(InterlockedCompareExchange(&m_NativePreemptReportedCount, 0, 0));
    }
    DWORD ReadNativePreemptResetCount(void)
    {
        return static_cast<DWORD>(InterlockedCompareExchange(&m_NativePreemptResetCount, 0, 0));
    }
    DWORD ReadNativeCompletionDroppedCount(void)
    {
        return static_cast<DWORD>(InterlockedCompareExchange(&m_NativeCompletionDroppedCount, 0, 0));
    }
    DWORD ReadNativeCompletionDroppedFenceId(void)
    {
        return static_cast<DWORD>(InterlockedCompareExchange(&m_NativeCompletionDroppedFenceId, 0, 0));
    }
    VOID RecordNativeCompletionDropped(_In_ UINT fenceId)
    {
        InterlockedIncrement(&m_NativeCompletionDroppedCount);
        InterlockedExchange(&m_NativeCompletionDroppedFenceId, static_cast<LONG>(fenceId));
    }
    DWORD ReadNativeApertureFailureStage(void)
    {
        return static_cast<DWORD>(InterlockedCompareExchange(&m_NativeApertureFailureStage, 0, 0));
    }
    VOID RecordNativeContextSwitch(BOOLEAN queued)
    {
        InterlockedIncrement(queued ? &m_NativeContextSwitchQueued : &m_NativeContextSwitchRejected);
    }
    NTSTATUS PublishNativeRenderSubmitContractSnapshot(HANDLE deviceKey);
    VOID RecordNativeRenderSubmitContract(_In_reads_(count) const DWORD *values, UINT count)
    {
        if (values == NULL || count != ARRAYSIZE(m_NativeRenderSubmitContract) ||
            InterlockedCompareExchange(&m_NativeRenderSubmitContractRecorded, 1, 0) != 0)
        {
            return;
        }
        for (UINT field = 0; field < count; ++field)
        {
            InterlockedExchange(&m_NativeRenderSubmitContract[field], static_cast<LONG>(values[field]));
        }
        InterlockedExchange(&m_NativeRenderSubmitContractRecorded, 2);
    }
    BOOLEAN ReadNativeRenderSubmitContract(_Out_writes_(count) DWORD *values, UINT count)
    {
        if (values == NULL || count != ARRAYSIZE(m_NativeRenderSubmitContract))
        {
            return FALSE;
        }
        const BOOLEAN published = InterlockedCompareExchange(&m_NativeRenderSubmitContractRecorded, 0, 0) == 2;
        for (UINT field = 0; field < count; ++field)
        {
            values[field] = published
                                ? static_cast<DWORD>(InterlockedCompareExchange(&m_NativeRenderSubmitContract[field], 0, 0))
                                : 0;
        }
        return published;
    }
    VOID RecordNativeRenderFailure(DWORD stage,
                                   NTSTATUS status,
                                   DWORD detail = 0,
                                   DWORD index = MAXULONG,
                                   DWORD context = 0,
                                   DWORD resource = 0)
    {
        if (InterlockedCompareExchange(&m_NativeRenderFailureRecorded, 1, 0) != 0)
        {
            return;
        }
        const DWORD values[] = {stage, static_cast<DWORD>(status), detail, index, context, resource};
        for (UINT field = 0; field < ARRAYSIZE(values); ++field)
        {
            InterlockedExchange(&m_NativeRenderFailure[field], static_cast<LONG>(values[field]));
        }
        InterlockedExchange(&m_NativeRenderFailureRecorded, 2);
    }
    DWORD ReadNativeRenderFailure(UINT field)
    {
        return field < ARRAYSIZE(m_NativeRenderFailure) && InterlockedCompareExchange(&m_NativeRenderFailureRecorded,
                                                                                      0,
                                                                                      0) == 2
                                                                                                                   ? static_cast<DWORD>(InterlockedCompareExchange(&m_NativeRenderFailure[field],
                                                                                                                                                                   0,
                                                                                                                                                                   0))
                                                                                                                   : 0;
    }
    DWORD ReadNativeApertureFailureStatus(void)
    {
        return static_cast<DWORD>(InterlockedCompareExchange(&m_NativeApertureFailureStatus, 0, 0));
    }
    DWORD ReadNativeApertureFailureCount(void)
    {
        return static_cast<DWORD>(InterlockedCompareExchange(&m_NativeApertureFailureCount, 0, 0));
    }
    DWORD ReadNativePagingResetCount(void)
    {
        return static_cast<DWORD>(InterlockedCompareExchange(&m_NativePagingResetCount, 0, 0));
    }
    /* Keep the FIRST refusal, not the last.  The first one latches the adapter
     * reset and every later record is its consequence, so a last-writer-wins
     * field reports the aftermath instead of the cause. */
    VOID RecordNativeApertureFailure(_In_ DWORD stage, _In_ NTSTATUS status, _In_ DWORD detail = 0)
    {
        if (InterlockedCompareExchange(&m_NativeApertureFailureRecorded, 1, 0) == 0)
        {
            InterlockedExchange(&m_NativeApertureFailureStage, static_cast<LONG>(stage));
            InterlockedExchange(&m_NativeApertureFailureStatus, static_cast<LONG>(status));
            InterlockedExchange(&m_NativeApertureFailureDetail, static_cast<LONG>(detail));
        }
        InterlockedIncrement(&m_NativeApertureFailureCount);
    }
    /* Handled outcomes get their own counters: routing them through the failure
     * fields buried the refusal that actually mattered. */
    VOID CountNativeApertureRetire(void)
    {
        InterlockedIncrement(&m_NativeApertureRetireCount);
    }
    VOID CountNativeApertureIdle(void)
    {
        InterlockedIncrement(&m_NativeApertureIdleCount);
    }
    VOID CountNativeApertureMapSkip(void)
    {
        InterlockedIncrement(&m_NativeApertureMapSkipCount);
    }
    DWORD ReadNativeApertureMapSkipCount(void)
    {
        return static_cast<DWORD>(InterlockedCompareExchange(&m_NativeApertureMapSkipCount, 0, 0));
    }
    DWORD ReadNativeApertureRetireCount(void)
    {
        return static_cast<DWORD>(InterlockedCompareExchange(&m_NativeApertureRetireCount, 0, 0));
    }
    DWORD ReadNativeApertureIdleCount(void)
    {
        return static_cast<DWORD>(InterlockedCompareExchange(&m_NativeApertureIdleCount, 0, 0));
    }
    DWORD ReadNativeApertureFailureDetail(void)
    {
        return static_cast<DWORD>(InterlockedCompareExchange(&m_NativeApertureFailureDetail, 0, 0));
    }
    VOID CountNativePagingReset(void)
    {
        InterlockedIncrement(&m_NativePagingResetCount);
    }
    VOID CountNativePreemptReset(void)
    {
        InterlockedIncrement(&m_NativePreemptResetCount);
    }
    BOOLEAN QueueNativePassiveWork(_Inout_ VIOGPU_NATIVE_PASSIVE_WORK *work, _In_ UINT fenceId);
    VOID CompleteNativePassiveWork(_Inout_ VIOGPU_NATIVE_PASSIVE_WORK *work);
    // Release dispatch ownership but retain the Render/VBUFFER terminal owner.
    VOID ReleaseNativePassiveDispatch(_Inout_ VIOGPU_NATIVE_PASSIVE_WORK *work);
    __declspec(noinline) __declspec(code_seg(".text"))
    BOOLEAN TryResumeNativePassiveDispatch(_Inout_ VIOGPU_NATIVE_PASSIVE_WORK *work,
                                          _Out_opt_ ULONG *firstRefusal = NULL);
    __declspec(noinline) __declspec(code_seg(".text"))
    VOID RecordNativeWaitDiagnostic(_Inout_ VIOGPU_NATIVE_PASSIVE_WORK *work,
                                    VIOGPU_NATIVE_WAIT_DIAGNOSTIC diagnostic);
    __declspec(noinline) __declspec(code_seg(".text"))
    VOID SetNativeWaitPhase(_Inout_ VIOGPU_NATIVE_PASSIVE_WORK *work, ULONG phase, BOOLEAN clear = FALSE);
    __declspec(noinline) __declspec(code_seg(".text"))
    VOID CaptureNativeMmioFlipDispatch(_Inout_ VIOGPU_MMIO_FLIP_DIAGNOSTIC *sample);
    __declspec(noinline) __declspec(code_seg(".text"))
    VOID CaptureFirstResetEngineSnapshot(_In_ ULONG nodeOrdinal, _In_ ULONG engineOrdinal);
    __declspec(noinline) __declspec(code_seg(".text"))
    VOID CapturePreResetFenceState(_Inout_ VIOGPU_PRERESET_SNAPSHOT *sample);
    __declspec(noinline) __declspec(code_seg(".text"))
    VOID CapturePreResetDispatchState(_Inout_ VIOGPU_PRERESET_SNAPSHOT *sample);
    NTSTATUS PublishFirstResetEngineSnapshot(HANDLE deviceKey);
    /* Caller holds the share access lock, which keeps the parent submission
     * and its embedded Work alive. This helper takes the passive lock only. */
    __declspec(noinline) __declspec(code_seg(".text"))
    VOID CaptureNativePendingOwnerWork(_In_ const VIOGPU_NATIVE_PASSIVE_WORK *work,
                                       _Out_ VIOGPU_NATIVE_PENDING_OWNER *owner);
    BOOLEAN NeedNativeMmioFlipDiagnostic();
    VOID LatchNativeMmioFlipDiagnostic(_In_ const VIOGPU_MMIO_FLIP_DIAGNOSTIC *sample,
                                        _In_opt_ const VIOGPU_MMIO_FLIP_DIAGNOSTIC *failureSample = NULL);
    __declspec(noinline) __declspec(code_seg(".text"))
    VOID LatchNativePendingOwnerDiagnostic(_In_ const VIOGPU_NATIVE_PENDING_OWNER_DIAGNOSTIC *sample);
    NTSTATUS PublishNativeMmioFlipDiagnostics(HANDLE deviceKey);
    NTSTATUS PublishNativePendingOwnerDiagnostic(HANDLE deviceKey);
    // Caller holds m_NativePassiveLock; incoming is a not-yet-linked FIFO tail.
    BOOLEAN NativePassiveDispatchReadyLocked(VIOGPU_NATIVE_PASSIVE_WORK *incoming = NULL);
    // Include active, queued, and host-owned work in close/reset drain checks.
    BOOLEAN NativePassiveIdleLocked(void);
    // Emit aggregate counters only after a newly drained batch.
    VOID ReportNativeSubmitPerf(void);
    VIOGPU_NATIVE_PASSIVE_WORK_OWNERSHIP CancelNativePassiveWork(_Inout_ VIOGPU_NATIVE_PASSIVE_WORK *work);
    VOID CloseNativePassiveQueue(void);
    BOOLEAN WaitForNativePassiveQueueIdle(void);
    BOOLEAN OpenNativePassiveQueue(void);
    VOID RequestWddmSubmissionDrainAtAnyIrql(void);
    BOOLEAN WaitForWddmSubmissionDrain(void);
    VOID CloseWddmPresentTransactions(void);
    BOOLEAN OpenWddmPresentTransactions(void);
    BOOLEAN RegisterWddmPresentTransaction(_Inout_ LIST_ENTRY *link);
    BOOLEAN UnregisterWddmPresentTransaction(_Inout_ LIST_ENTRY *link);
    PLIST_ENTRY PopWddmPresentTransactionForReset(void);
    UINT QueryNativeCompletedFence(void) const
    {
        return static_cast<UINT>(InterlockedCompareExchange(const_cast<volatile LONG *>(&m_NativeCompletedFence),
                                                            0,
                                                            0));
    }
    UINT QueryNativeSubmittedFence(void) const
    {
        return static_cast<UINT>(InterlockedCompareExchange(const_cast<volatile LONG *>(&m_NativeSubmittedFence),
                                                            0,
                                                            0));
    }
    VOID RecordNativeStartDiagnostic(_In_ VIOGPU_NATIVE_START_STAGE stage, _In_ NTSTATUS status, _In_ DWORD detail);
    VOID InitializeNativeActivationTrace(void);
    VOID PersistNativeActivationTrace(void); // requires m_NativeActivationTraceMutex
    VOID RecordNativeActivationPhase(_In_ VioGpuActivationPhase phase);
    VOID RecordNativeActivationQuery(_In_ CONST DXGKARG_QUERYADAPTERINFO *query, _In_ NTSTATUS status);
    VOID LoadChildDescriptorMode(void);
    VOID LoadHdrTrialMask(void);
    VOID LoadColorTuning(void);
    VOID RecordNativeActivationChild(_In_ UINT ddi,
                                     _In_ NTSTATUS status,
                                     _In_ UINT value0,
                                     _In_ UINT value1,
                                     _In_ UINT value2,
                                     _In_ UINT value3);
    VOID RecordNativeContextCreateDiagnostic(_In_ VIOGPU_NATIVE_CONTEXT_CREATE_STAGE stage,
                                             _In_ NTSTATUS status,
                                             _In_ DWORD detail);
    VOID RecordNativeContextDestroyDiagnostic(_In_ VIOGPU_NATIVE_CONTEXT_DESTROY_STAGE stage,
                                              _In_ NTSTATUS status,
                                              _In_ DWORD detail,
                                              _In_ DWORD hostResult,
                                              _In_ UINT contextId,
                                              _In_ DWORD contextState,
                                              _In_ DWORD ownerState,
                                              _In_ BOOLEAN released,
                                              _In_ BOOLEAN retrying,
                                              _In_ BOOLEAN ownerRetained);
    VOID RecordNativeAllocationRangeDiagnostic(_In_ NTSTATUS status,
                                               _In_ DWORD reason,
                                               _In_ DWORD rangeCount,
                                               _In_ ULONGLONG requestedIova,
                                               _In_ ULONGLONG collisionIova,
                                               _In_ DWORD collisionLength,
                                               _In_ UINT collisionResourceId,
                                               _In_ UINT collisionContextId,
                                               _In_ DWORD registrationState,
                                               _In_ DWORD registrationReferences,
                                               _In_ BOOLEAN allocationDestroying,
                                               _In_ DWORD allocationHostState);
    VOID RecordNativeAllocationDestroyDiagnostic(_In_ DWORD stage,
                                                 _In_ NTSTATUS status,
                                                 _In_ DWORD detail,
                                                 _In_ BOOLEAN nativeContextPresent,
                                                 _In_ BOOLEAN contextRangePresent,
                                                 _In_ BOOLEAN contextRangeLinked,
                                                 _In_ DWORD registrationState,
                                                 _In_ DWORD registrationReferences,
                                                 _In_ BOOLEAN allocationDestroying,
                                                 _In_ DWORD allocationHostState,
                                                 _In_ UINT contextId,
                                                 _In_ UINT resourceId,
                                                 _In_ DWORD rangeCount,
                                                 _In_ ULONGLONG requestedIova,
                                                 _In_ ULONGLONG rangeIova,
                                                 _In_ SIZE_T rangeLength);
    VOID RecordNativeContextCreateResponseDiagnostic(_In_ const VIOGPU_HOST_CONTEXT_RESPONSE_DIAGNOSTIC *diagnostic);
    VOID RecordNativeContextMapResponseDiagnostic(_In_ const VIOGPU_NATIVE_MAP_RESPONSE_DIAGNOSTIC *diagnostic);
    VOID RecordNativeContextParameterDiagnostic(_Inout_ PVIOGPU_NATIVE_CONTEXT_PARAMETER_DIAGNOSTIC diagnostic);
    VOID RecordNativeContextMapMemoryDiagnostic(_In_ NTSTATUS status,
                                                _In_ ULONGLONG physicalAddress,
                                                _In_ ULONGLONG length,
                                                _In_ UINT bar,
                                                _In_ ULONGLONG regionOffset,
                                                _In_ BOOLEAN attempted,
                                                _In_ BOOLEAN mapped);
    VOID
    RecordNativeSynchronousPoisonDiagnostic(_In_ ULONG state,
                                            _In_ ULONG generation,
                                            _In_ ULONG callerRva,
                                            _In_opt_ const VIOGPU_SYNCHRONOUS_TIMEOUT_DIAGNOSTIC *timeoutDiagnostic);
    VOID RecordAdapterInfoTypeMap(void);
    VOID RecordNativeSubmitQueueCloseDiagnostic(_In_ ULONG queueId,
                                                _In_ LONG hostResult,
                                                _In_ ULONG stage,
                                                _In_ ULONG detail);
    /* Native share escape outcome: counters for every request, and the stage,
     * status and sizes of the most recent refusal (NativeShareFail*). */
    VOID RecordNativeSurfaceResourceDiagnostic(_In_ ULONG sequence, _In_ ULONG stage, _In_ NTSTATUS status);
    VOID RecordNativeShareDiagnostic(_In_ ULONG opcode,
                                     _In_ NTSTATUS status,
                                     _In_ ULONG stage,
                                     _In_ ULONGLONG shareKey,
                                     _In_ ULONGLONG requestSize,
                                     _In_ ULONGLONG shareSize,
                                     _In_ ULONG hostResult,
                                     _In_ ULONG ownerContextId,
                                     _In_ ULONG resourceId,
                                     _In_ ULONG importerContextId);
    volatile LONG m_NativeShareOk[3];
    volatile LONG m_NativeShareFailed[3];
    VOID RecordNativeReadinessDiagnostic(void);
    volatile LONG m_DodReadinessFailMask;
    VOID RecordNativeQueryAdapterInfoDiagnostic(_In_ UINT type,
                                                _In_ NTSTATUS status,
                                                _In_ UINT inputDataSize,
                                                _In_ UINT outputDataSize);
    VOID RecordNativeCreateContextDiagnostic(_In_ ULONG flags,
                                             _In_ UINT nodeOrdinal,
                                             _In_ UINT engineAffinity,
                                             _In_ UINT privateDataSize);
    VOID RecordNativeStandardAllocationDiagnostic(_In_ ULONG standardAllocationType);

    /* One-shot record of the first EnsureStandard2DAllocationBacking failure.
     * The four failure points are indistinguishable from the present diagnostic,
     * which reports only that the source ended up unbacked. */
    VOID RecordNative2DBackingDiagnostic(_In_ DWORD stage,
                                         _In_ DWORD detail,
                                         _In_ DWORD resourceId,
                                         _In_ DWORD width,
                                         _In_ DWORD height,
                                         _In_ DWORD backingSize);

    /* One-shot bitmap of the HasGdiPresentIdentity terms for a Present source
     * that satisfied neither the native nor the GDI identity, plus the three
     * fields that predicate tests and no other diagnostic records. */
    VOID RecordNativeGdiIdentityDiagnostic(_In_ DWORD terms,
                                           _In_ DWORD blobId,
                                           _In_ DWORD contextId,
                                           _In_ DWORD contextGeneration);
    VOID RecordNativeControlInterruptDiagnostic(_In_ ULONG interruptType, _In_ ULONG enable);
    VOID RecordNativePresentDiagnostic(_In_ DWORD reason,
                                       _In_ NTSTATUS status,
                                       _In_ const VIOGPU_NATIVE_PRESENT_DIAGNOSTIC *diagnostic);
    BOOLEAN ClaimNativePresentExecutionDiagnostic(void);
    VOID RecordNativePresentExecutionDiagnostic(_In_ const VIOGPU_NATIVE_PRESENT_EXECUTION_DIAGNOSTIC *diagnostic);
    VOID RecordNativePresentExecutionResetProvenance(void);
    VOID RecordNativePresentCopyProbe(_In_ const VIOGPU_NATIVE_PRESENT_COPY_PROBE *probe);
#endif

  private:
#if defined(VIOGPU_NATIVE_CONTEXT)
    static VOID NativePassiveWorker(_In_opt_ PVOID context);
    VOID RunNativePassiveWorker(void);
    static VOID WddmSubmissionDrainWorker(_In_opt_ PVOID context);
    VOID QueueWddmSubmissionDrainWorker(void);
    VOID RunWddmSubmissionDrainWorker(void);
#endif
    BOOLEAN CheckHardware();
    NTSTATUS UnwindFailedStart(_In_ NTSTATUS failureStatus);
    NTSTATUS WriteRegistryString(_In_ HANDLE DevInstRegKeyHandle, _In_ PCWSTR pszwValueName, _In_ PCSTR pszValue);
    NTSTATUS WriteRegistryDWORD(_In_ HANDLE DevInstRegKeyHandle, _In_ PCWSTR pszwValueName, _In_ PDWORD pdwValue);
    NTSTATUS ReadRegistryDWORD(_In_ HANDLE DevInstRegKeyHandle, _In_ PCWSTR pszwValueName, _Inout_ PDWORD pdwValue);
    NTSTATUS SetSourceModeAndPath(CONST D3DKMDT_VIDPN_SOURCE_MODE *pSourceMode,
                                  CONST D3DKMDT_VIDPN_PRESENT_PATH *pPath,
                                  CONST D3DKMDT_VIDEO_SIGNAL_INFO *pTargetSignal,
                                  HANDLE hPrimaryAllocation = NULL);
#if defined(VIOGPU_NATIVE_CONTEXT)
    __declspec(code_seg(".text"))
    NTSTATUS SetNativeDiagnosticModeAndPath(const D3DKMDT_VIDPN_SOURCE_MODE *source,
        const D3DKMDT_VIDPN_PRESENT_PATH *path, const D3DKMDT_VIDEO_SIGNAL_INFO *signal,
        HANDLE primary);
    NTSTATUS AddNativeDiagnosticSourceMode(const DXGK_VIDPNSOURCEMODESET_INTERFACE *modeInterface,
        D3DKMDT_HVIDPNSOURCEMODESET set, const D3DKMDT_VIDPN_TARGET_MODE *target,
        const D3DKMDT_VIDPN_PRESENT_PATH *path);
    NTSTATUS AddNativeDiagnosticTargetMode(const DXGK_VIDPNTARGETMODESET_INTERFACE *modeInterface,
        D3DKMDT_HVIDPNTARGETMODESET set, const D3DKMDT_VIDPN_SOURCE_MODE *source,
        const D3DKMDT_VIDPN_PRESENT_PATH *path);
    BOOLEAN NativeDiagnosticConstraintsMatch(const VIOGPU_NATIVE_SCANOUT_MODE *mode,
        const D3DKMDT_VIDEO_SIGNAL_INFO *expected, const D3DKMDT_VIDPN_SOURCE_MODE *source,
        const D3DKMDT_VIDPN_TARGET_MODE *target, const D3DKMDT_VIDPN_PRESENT_PATH *path) const;
    BOOLEAN NativeDiagnosticModeCofunctional(const D3DKMDT_VIDPN_SOURCE_MODE *source,
        const D3DKMDT_VIDPN_TARGET_MODE *target, const D3DKMDT_VIDPN_PRESENT_PATH *path,
        VIOGPU_NATIVE_VALIDATION_RECORD *capture = NULL);
    NTSTATUS AddNativeDiagnosticMonitorMode(const DXGKARG_RECOMMENDMONITORMODES *request);
#endif
    NTSTATUS AddSingleMonitorMode(_In_ CONST DXGKARG_RECOMMENDMONITORMODES *CONST pRecommendMonitorModes);
    NTSTATUS AddSingleSourceMode(_In_ CONST DXGK_VIDPNSOURCEMODESET_INTERFACE *pVidPnSourceModeSetInterface,
                                 D3DKMDT_HVIDPNSOURCEMODESET hVidPnSourceModeSet,
                                 D3DDDI_VIDEO_PRESENT_SOURCE_ID SourceId,
                                 CONST D3DKMDT_VIDPN_TARGET_MODE *pPinnedTarget,
                                 CONST D3DKMDT_VIDPN_PRESENT_PATH *pPath);
    NTSTATUS AddSingleTargetMode(_In_ CONST DXGK_VIDPNTARGETMODESET_INTERFACE *pVidPnTargetModeSetInterface,
                                 D3DKMDT_HVIDPNTARGETMODESET hVidPnTargetModeSet,
                                 _In_opt_ CONST D3DKMDT_VIDPN_SOURCE_MODE *pVidPnPinnedSourceModeInfo,
                                 D3DDDI_VIDEO_PRESENT_SOURCE_ID SourceId,
                                 CONST D3DKMDT_VIDPN_PRESENT_PATH *pPath);
    NTSTATUS IsVidPnSourceModeFieldsValid(CONST D3DKMDT_VIDPN_SOURCE_MODE *pSourceMode) const;
    NTSTATUS IsVidPnPathFieldsValid(CONST D3DKMDT_VIDPN_PRESENT_PATH *pPath) const;
    NTSTATUS SetRegisterInfo(_In_ ULONG Id, _In_ DWORD MemSize);
    NTSTATUS GetRegisterInfo(void);
    VOID BuildVideoSignalInfo(D3DKMDT_VIDEO_SIGNAL_INFO *pVideoSignalInfo, PVIDEO_MODE_INFORMATION pModeInfo);
};
