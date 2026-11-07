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

#include "helper.h"
#include "driver.h"
#include "viogpudo.h"
#include "baseobj.h"
#include "bitops.h"
#include "viogpum.h"
#include "edid.h"
#include "viogpu_primary_scanout.h"
#include "viogpu_native_mode_policy.h"
#include "viogpu_native_diagnostic_mode.h"

#include <intrin.h>

#if !DBG
#include "viogpudo.tmh"
#endif

static UINT g_InstanceId = 0;

UINT ColorFormat(UINT format);

#if defined(VIOGPU_NATIVE_CONTEXT)
extern "C" UCHAR __ImageBase;

VOID VioGpuWddmDrainPresentTransactions(_In_ VioGpuDod *adapter);
VOID VioGpuWddmRetireNativeShares(_In_ VioGpuDod *adapter);
VOID VioGpuWddmWakeNativeImportWaiters(VioGpuDod *adapter);
BOOLEAN VioGpuWddmDrainNativeImportWorkers(void);
ULONG VioGpuWddmReadNativeImportWorkerCount(void);
BOOLEAN VioGpuWddmIsRenderOnlyRegistration();
BOOLEAN VioGpuWddmIsOverlayProbeRegistration();
BOOLEAN VioGpuWddmIsMpo3Registration();
VOID VioGpuWddmApplyPendingFlip(_In_ VioGpuDod *adapter);
VOID VioGpuWddmRefreshNativeScanout(_In_ VioGpuDod *adapter, BOOLEAN requested);
BOOLEAN VioGpuWddmValidateDiagnosticPrimary(VioGpuDod *adapter, HANDLE allocation,
                                            const VIOGPU_NATIVE_SCANOUT_MODE *mode);

static const ULONG VIOGPU_WIN7_DRIVERCAPS_SIZE = FIELD_OFFSET(DXGK_DRIVERCAPS, PreemptionCaps);
static_assert(VIOGPU_WIN7_DRIVERCAPS_SIZE == 528, "unexpected Win7 DXGK_DRIVERCAPS prefix size");
/* crosvm's drm2kgsl arena leaves its first 2 MiB unused so a native control
 * blob never starts at the base of the Gunyah SHARE window.  The BAR mapping
 * must use the same guard-relative offset as the host backing. */
static const ULONGLONG VIOGPU_NATIVE_CONTROL_BAR_GUARD_SIZE = 2ULL << 20;
#endif

#define VIOGPU_MAX_CAPSETS               64U
#define VIOGPU_MINIMUM_MSM_VERSION_MINOR 9U

#if defined(VIOGPU_NATIVE_CONTEXT)
#define VIOGPU_RECORD_NATIVE_START(_dod, _stage, _status, _detail)                                                     \
    (_dod)->RecordNativeStartDiagnostic((_stage), (_status), (_detail))
#else
#define VIOGPU_RECORD_NATIVE_START(_dod, _stage, _status, _detail) ((void)0)
#endif

LONG ReadNativeAllocationCount(_In_ const VIOGPU_NATIVE_CONTEXT_OWNER *owner)
{
    return owner == NULL ? -1 : InterlockedCompareExchange(const_cast<volatile LONG *>(&owner->AllocationCount), 0, 0);
}

BOOLEAN TryReferenceNativeAllocationCount(_In_ VIOGPU_NATIVE_CONTEXT_OWNER *owner)
{
    if (owner == NULL)
    {
        return FALSE;
    }

    LONG observed = ReadNativeAllocationCount(owner);
    while (observed >= 0 && observed < MAXLONG)
    {
        LONG previous = InterlockedCompareExchange(&owner->AllocationCount, observed + 1, observed);
        if (previous == observed)
        {
            return TRUE;
        }
        observed = previous;
    }
    return FALSE;
}

BOOLEAN ReleaseNativeAllocationCount(_In_ VIOGPU_NATIVE_CONTEXT_OWNER *owner)
{
    if (owner == NULL)
    {
        return FALSE;
    }

    LONG observed = ReadNativeAllocationCount(owner);
    while (observed > 0)
    {
        LONG previous = InterlockedCompareExchange(&owner->AllocationCount, observed - 1, observed);
        if (previous == observed)
        {
            return TRUE;
        }
        observed = previous;
    }
    return FALSE;
}

static BOOLEAN VioGpuInterruptBarrier(_In_opt_ PVOID context)
{
    UNREFERENCED_PARAMETER(context);
    return TRUE;
}

#if defined(VIOGPU_NATIVE_CONTEXT)
struct VIOGPU_NATIVE_SCHEDULER_NOTIFICATION
{
    PDXGKRNL_INTERFACE Interface;
    VioGpuDod *Owner;
    ULONG FenceEpoch;
    DXGKARGCB_NOTIFY_INTERRUPT_DATA Data;
};

static BOOLEAN VioGpuNotifyNativeSchedulerAtDirql(_In_opt_ PVOID context)
{
    VIOGPU_NATIVE_SCHEDULER_NOTIFICATION *notification = static_cast<VIOGPU_NATIVE_SCHEDULER_NOTIFICATION *>(context);
    if (notification == NULL || notification->Owner == NULL || notification->Interface == NULL ||
        notification->Interface->DxgkCbNotifyInterrupt == NULL)
    {
        return FALSE;
    }

    // Software DPCs and passive GPU completions may reach DIRQL in the
    // opposite order to retirement. Select/deduplicate the contiguous fence
    // here, under the same interrupt lock as the actual scheduler callback.
    if (!notification->Owner->PrepareNativeSchedulerNotificationAtDirql(&notification->Data, notification->FenceEpoch))
    {
        return TRUE; // obsolete notification is already satisfied or reset
    }
    notification->Interface->DxgkCbNotifyInterrupt(notification->Interface->DeviceHandle, &notification->Data);
    if (VioGpuNativeTimingEnabled() && notification->Data.InterruptType == DXGK_INTERRUPT_DMA_COMPLETED)
    {
        // Prepare may suppress a callback or substitute the contiguous
        // watermark. Observe only the effective callback and its bound epoch.
        VioGpuNativeTimingId id = {};
        id.Adapter = reinterpret_cast<ULONG_PTR>(notification->Owner);
        id.Fence = notification->Data.DmaCompleted.SubmissionFenceId;
        id.Generation = notification->FenceEpoch;
        VioGpuNativeTimingEmit(VioGpuTimingFence, id);
    }
    return TRUE;
}
#endif

static VOID VioGpuFlipKickDpcRoutine(_In_ PKDPC dpc, _In_opt_ PVOID context, _In_opt_ PVOID argument1,
                                     _In_opt_ PVOID argument2)
{
    UNREFERENCED_PARAMETER(dpc);
    UNREFERENCED_PARAMETER(argument1);
    UNREFERENCED_PARAMETER(argument2);

    VioGpuDod *dod = static_cast<VioGpuDod *>(context);
    if (dod != NULL)
    {
        dod->RunFlipKick();
    }
}

static VOID VioGpuCrtcVsyncDpcRoutine(_In_ PEX_TIMER timer, _In_opt_ PVOID context)
{
    VioGpuDod *dod = static_cast<VioGpuDod *>(context);
    if (dod != NULL)
    {
        if (dod->CrtcVsyncDue())
        {
            dod->DeliverCrtcVsync();
        }
        dod->RearmCrtcVsyncTimer(timer);
    }
}

PAGED_CODE_SEG_BEGIN
VioGpuDod::VioGpuDod(_In_ DEVICE_OBJECT *pPhysicalDeviceObject)
    : m_pPhysicalDevice(pPhysicalDeviceObject), m_MonitorPowerState(PowerDeviceD0), m_AdapterPowerState(PowerDeviceD0),
      m_pHWDevice(NULL), m_HardwareRundownCompleted(FALSE), m_HardwareResetState(VioGpuHardwareActive),
      m_RuntimeAdapterLuid(0), m_CrtcVsyncEnabled(0), m_DodReadinessFailMask(0)
{
    PAGED_CODE();

    DbgPrint(TRACE_LEVEL_VERBOSE, ("---> %s\n", __FUNCTION__));
    *((UINT *)&m_Flags) = 0;
    RtlZeroMemory(&m_DxgkInterface, sizeof(m_DxgkInterface));
    InterlockedExchange(&m_CrtcVsyncTimerArmed, 0);
    InterlockedExchange(&m_CrtcVsyncDeliveredCount, 0);
    RtlZeroMemory(&m_CrtcVblankCadence, sizeof(m_CrtcVblankCadence));
    m_CrtcAdapterStartQpc = KeQueryPerformanceCounter(NULL).QuadPart;
    InterlockedExchange64(&m_CrtcLastVsyncTicks, 0);
    InterlockedExchange(&m_NativePendingPreemptionFence, 0);
    InterlockedExchange(&m_NativePreemptDeferredCount, 0);
    InterlockedExchange(&m_NativePreemptReportedCount, 0);
    InterlockedExchange(&m_NativePreemptResetCount, 0);
    InterlockedExchange(&m_NativeCompletionDroppedCount, 0);
    InterlockedExchange(&m_NativeCompletionDroppedFenceId, 0);
    InterlockedExchange64(&m_CrtcVsyncPrimaryAddress, 0);
    m_CrtcVsyncTimer = NULL;
    ExInitializeFastMutex(&m_CrtcTimerMutex);
    KeInitializeSpinLock(&m_CrtcTimingLock);
#if (DXGKDDI_INTERFACE_VERSION >= DXGKDDI_INTERFACE_VERSION_WDDM2_3)
    KeInitializeSpinLock(&m_ColorStateLock);
    KeInitializeEvent(&m_ColorPresentIdle, NotificationEvent, TRUE);
#endif
    m_CrtcTiming = VioGpuVirtualTiming(1024, 768, 60);
    m_CrtcEpoch = 0;
    m_CrtcPeriodTicks = 0;
    m_CrtcNextDueTicks = 0;
#if defined(VIOGPU_NATIVE_CONTEXT)
    InterlockedExchange(&m_NativeContextFailCallerRva, 0);
    InterlockedExchange(&m_ResetDeviceCallerRva, 0);
    InterlockedExchange(&m_ResetDeviceCount, 0);
    InterlockedExchange(&m_NativeNotifyFailureReason, 0);
    InterlockedExchange(&m_NativeNotifyFailureStatus, 0);
    InterlockedExchange(&m_NativeNotifyFailureCount, 0);
    InterlockedExchange(&m_UnansweredPresentRoundTrips, 0);
#endif
    RtlZeroMemory(&m_DeviceInfo, sizeof(m_DeviceInfo));
    RtlZeroMemory(&m_CurrentMode, sizeof(m_CurrentMode));
    RtlZeroMemory(&m_SystemDisplayInfo, sizeof(m_SystemDisplayInfo));
    RtlZeroMemory(&m_PointerShape, sizeof(m_PointerShape));
    ExInitializeRundownProtection(&m_HardwareOperations);
#if defined(VIOGPU_NATIVE_CONTEXT)
    SetRenderOnly(TRUE);
    KeInitializeSpinLock(&m_NativeFenceLock);
    m_HardwareResetCallerRva = 0;
    m_HardwareResetFirstCallerRva = 0;
    m_ResetRequestPublication = 0;
    m_MmioFlipSlowPublication = m_MmioFlipFailurePublication = 0;
    RtlZeroMemory(&m_FirstMmioFlipSlow, sizeof(m_FirstMmioFlipSlow));
    RtlZeroMemory(&m_FirstMmioFlipFailure, sizeof(m_FirstMmioFlipFailure));
    m_MmioFlipPendingOwnerPublication = 0;
    RtlZeroMemory(&m_FirstMmioFlipPendingOwners, sizeof(m_FirstMmioFlipPendingOwners));
    m_FirstResetEnginePublication = 0;
    RtlZeroMemory(&m_FirstResetEngineSnapshot, sizeof(m_FirstResetEngineSnapshot));
    RtlZeroMemory(&m_FirstResetRequest, sizeof(m_FirstResetRequest));
    m_2DDestroyPublication = 0;
    RtlZeroMemory(&m_First2DDestroyFailure, sizeof(m_First2DDestroyFailure));
    m_NativeContextFailFirstCallerRva = 0;
    m_NativeContextFailCount = 0;
    m_NativeContextFailFirstSite = VioGpuNativeFailSiteNone;
    m_NativeContextFailLastSite = VioGpuNativeFailSiteNone;
    m_NativeOwnerUnprovenReleaseTotal = 0;
    m_NativeOwnerUnprovenReleaseFirstSite = VioGpuNativeUnprovenReleaseNone;
    m_NativeOwnerUnprovenReleaseFirstCallerRva = 0;
    m_NativeContextGenerationStaleCount = 0;
    m_NativeContextGenerationStaleFirstSite = VioGpuNativeGenerationStaleNone;
    m_NativeContextGenerationStaleFirstCallerRva = 0;
    m_NativeGuestAllocRecordCount = 0;
    m_NativeGuestAllocUnansweredCount = 0;
    m_NativeGuestAllocRejectedCount = 0;
    m_NativeGuestAllocNotSubmittedCount = 0;
    m_NativeGuestAllocLastResult = 0;
    m_NativeGuestAllocLastSubmitted = 0;
    m_NativeGuestAllocLastCompleted = 0;
    m_NativeGuestAllocFirstFailClaim = 0;
    m_NativeGuestAllocFirstFailValid = 0;
    m_NativeGuestAllocFirstFailResult = 0;
    m_NativeGuestAllocFirstFailSubmitted = 0;
    m_NativeGuestAllocFirstFailCompleted = 0;
    m_NativeGuestAllocFirstFailWaitSlices = 0;
    m_NativeGuestAllocFirstFailCallerRva = 0;
    m_NativeSynchronousMaxWaitSlices = 0;
    m_NativePagingResetSuppressedCount = 0;
    m_NativeContextLifecycleTimeoutCount = 0;
    m_NativeContextLifecycleGaveUpCount = 0;
    m_NativeContextLifecycleHolderRva = 0;
    m_NativeContextDestroyCurrentStage = 0;
    m_NativeContextLifecycleTimeoutStage = 0;
    m_NativeContextLifecycleAcquireTime = 0;
    m_NativeContextLifecycleHeldMs = 0;
    m_ScanoutWaitTimeoutCount = 0;
    m_ScanoutWaitGaveUpCount = 0;
    m_ScanoutWaitHolderRva = 0;
    m_UmdPresentActive = 0;
    m_PublishSequence = 0;
    m_PublishSequenceAtFlip = 0;
    RtlZeroMemory((void *)m_DisplayCounters, sizeof(m_DisplayCounters));
    RtlZeroMemory(&m_NativeValidationCapture, sizeof(m_NativeValidationCapture));
    KeInitializeMutex(&m_NativeDiagnosticCaptureMutex, 0);
    RtlZeroMemory(&m_NativeDiagnosticCaptureMode, sizeof(m_NativeDiagnosticCaptureMode));
    RtlZeroMemory(m_NativeDiagnosticCapture, sizeof(m_NativeDiagnosticCapture));
    m_NativeDiagnosticCaptureCount = 0;
    RtlZeroMemory(m_NativeDiagnosticCursorCapture, sizeof(m_NativeDiagnosticCursorCapture));
    InterlockedExchange(&m_NativeDiagnosticCursorMask, 0);
    RtlZeroMemory((void *)m_NativeShareOk, sizeof(m_NativeShareOk));
    RtlZeroMemory((void *)m_NativeShareFailed, sizeof(m_NativeShareFailed));
    m_NativeSubmissionFaultDiagnosticRecorded = 0;
    m_NativeSubmissionFaultCallerRva = 0;
    m_NativeSubmissionFaultExecutionDiagnosticState = 0;
    m_NativeSubmissionFaultPresentSubmitStage = 0;
    m_NativeSubmissionFaultPresentSubmitStatus = 0;
    m_NativeSubmissionFaultPresentSubmitDetail = 0;
    m_NativeContextDestroyAttempt = 0;
    KeInitializeMutex(&m_NativeContextDestroyDiagnosticMutex, 0);
    KeInitializeMutex(&m_NativeActivationTraceMutex, 0);
    RtlZeroMemory(&m_NativeActivationTrace, sizeof(m_NativeActivationTrace));
    m_ChildDescriptorMode = VioGpuDefaultChildDescriptorMode(DXGKDDI_INTERFACE_VERSION >=
                                                             DXGKDDI_INTERFACE_VERSION_WDDM2_0);
    m_PendingFlipAllocation = NULL;
    m_PendingFlipTicks = 0;
    KeInitializeDpc(&m_FlipKickDpc, VioGpuFlipKickDpcRoutine, this);
    KeInitializeMutex(&m_FlipApplyMutex, 0);
    KeInitializeMutex(&m_NativePublicationMutex, 0);
    KeInitializeSpinLock(&m_NativeBltScanoutLock);
    RtlZeroMemory(&m_NativeBltScanout, sizeof(m_NativeBltScanout));
    m_NativeBltInvalidationEpoch = 1;
    m_NativeBltRefreshRetryEpoch = 0;
    m_NativeBltRefreshRetryDue = 0;
    m_NativeFenceHead = 0;
    m_NativeFenceCount = 0;
    RtlZeroMemory(m_NativeFences, sizeof(m_NativeFences));
    m_NativeSubmittedFence = 0;
    m_NativeCompletedFence = 0;
    m_NativeFenceEpoch = 1;
    m_NativeFenceResetFloor = 0;
    m_NativeFenceNotificationClosed = 0;
    m_NativePendingPreemptionEpoch = 0;
    m_NativeFencePublication = {};
    m_NativeApertureFailureStage = 0;
    for (UINT field = 0; field < ARRAYSIZE(m_NativeRenderFailure); ++field)
    {
        m_NativeRenderFailure[field] = 0;
    }
    m_NativeRenderFailureRecorded = 0;
    for (UINT field = 0; field < ARRAYSIZE(m_NativeRenderSubmitContract); ++field)
    {
        m_NativeRenderSubmitContract[field] = 0;
    }
    m_NativeRenderSubmitContractRecorded = 0;
    KeInitializeMutex(&m_NativeRenderSubmitPublishMutex, 0);
    m_NativeContextSwitchQueued = 0;
    m_NativeContextSwitchRejected = 0;
    m_NativeApertureFailureStatus = 0;
    m_NativeApertureFailureDetail = 0;
    m_NativeApertureFailureRecorded = 0;
    m_NativeApertureRetireCount = 0;
    m_NativeApertureIdleCount = 0;
    m_NativeApertureMapSkipCount = 0;
    m_NativeApertureFailureCount = 0;
    m_NativePagingResetCount = 0;
    KeInitializeSpinLock(&m_NativePassiveLock);
    InitializeListHead(&m_NativePassiveQueue);
    InitializeListHead(&m_NativePassiveHostPending);
    m_NativePassivePendingCount = 0;
    m_NativePassiveHostPendingCount = 0;
    m_NativeAhbPagingTransfers = 0;
    m_NativePassiveWorkerRunning = FALSE;
    RtlZeroMemory(&m_NativeSubmitPerf, sizeof(m_NativeSubmitPerf));
    m_NativeSubmitPerfReported = 0;
    ExInitializeWorkItem(&m_NativePassiveWorkItem, NativePassiveWorker, this);
    m_NativePassiveWorkerQueued = FALSE;
    m_NativePassiveActiveWork = NULL;
    m_NativePassiveClosing = TRUE;
    KeInitializeEvent(&m_NativePassiveIdleEvent, NotificationEvent, TRUE);
    ExInitializeWorkItem(&m_WddmDrainWorkItem, WddmSubmissionDrainWorker, this);
    m_WddmDrainWorkerQueued = FALSE;
    m_WddmDrainRequested = FALSE;
    KeInitializeEvent(&m_WddmDrainIdleEvent, NotificationEvent, TRUE);
    KeInitializeSpinLock(&m_WddmPresentLock);
    InitializeListHead(&m_WddmPresentTransactions);
    m_WddmPresentClosing = TRUE;
    m_NativePresentDiagnosticRecorded = 0;
    m_Native2DBackingDiagnosticRecorded = 0;
    m_Native2DBackingLastStage = 0;
    m_Native2DBackingLastDetail = 0;
    m_NativeGdiIdentityDiagnosticRecorded = 0;
    m_NativePresentExecutionDiagnosticRecorded = 0;
    m_NativePresentCopyProbeState = 0;
    m_NativePresentCopyProbeSequence = 0;
#endif
    m_PersistentDispMode0Width = 0;
    m_PersistentDispMode0Height = 0;
    DbgPrint(TRACE_LEVEL_VERBOSE, ("<--- %s\n", __FUNCTION__));
}

VioGpuDod::~VioGpuDod(void)
{
    PAGED_CODE();
    /* A queued vsync DPC must not outlive the adapter it notifies. */
    InterlockedExchange(&m_CrtcVsyncEnabled, 0);
    DisarmCrtcVsyncTimer();
    CancelFlipKick();
    if (!m_HardwareRundownCompleted)
    {
        ExWaitForRundownProtectionRelease(&m_HardwareOperations);
        ExRundownCompleted(&m_HardwareOperations);
        m_HardwareRundownCompleted = TRUE;
    }
    DbgPrintEx(DPFLTR_DEFAULT_ID,
               DPFLTR_INFO_LEVEL,
               "viogpu adapter teardown: started=%u hardware=%u\n",
               IsDriverActive(),
               IsHardwareInit());
    DbgPrint(TRACE_LEVEL_VERBOSE, ("<--- %s 0x%p\n", __FUNCTION__, m_pHWDevice));
    // Every path that owns a hardware adapter must complete HWClose before
    // deleting this outer object. Do not bypass its final interrupt barrier.
    NT_ASSERT(m_pHWDevice == NULL);
#if defined(VIOGPU_NATIVE_CONTEXT)
    NT_ASSERT(IsListEmpty(&m_NativePassiveQueue));
    NT_ASSERT(IsListEmpty(&m_NativePassiveHostPending));
    NT_ASSERT(!m_NativePassiveWorkerRunning);
    NT_ASSERT(!m_NativePassiveWorkerQueued);
    NT_ASSERT(m_NativePassiveActiveWork == NULL);
    NT_ASSERT(m_NativePassiveClosing);
    NT_ASSERT(InterlockedCompareExchange(&m_WddmDrainWorkerQueued, 0, 0) == 0);
    NT_ASSERT(InterlockedCompareExchange(&m_WddmDrainRequested, 0, 0) == 0);
    NT_ASSERT(IsListEmpty(&m_WddmPresentTransactions));
    NT_ASSERT(m_WddmPresentClosing);
#endif
}

BOOLEAN VioGpuDod::CheckHardware()
{
    PAGED_CODE();

    NTSTATUS Status = STATUS_GRAPHICS_DRIVER_MISMATCH;

    DbgPrint(TRACE_LEVEL_VERBOSE, ("---> %s\n", __FUNCTION__));

    PCI_COMMON_HEADER Header = {0};
    ULONG BytesRead;

    Status = m_DxgkInterface.DxgkCbReadDeviceSpace(m_DxgkInterface.DeviceHandle,
                                                   DXGK_WHICHSPACE_CONFIG,
                                                   &Header,
                                                   0,
                                                   sizeof(Header),
                                                   &BytesRead);

    if (!NT_SUCCESS(Status))
    {
        DbgPrint(TRACE_LEVEL_ERROR, ("DxgkCbReadDeviceSpace failed with status 0x%X\n", Status));
        return FALSE;
    }
    DbgPrint(TRACE_LEVEL_INFORMATION,
             ("<--- %s VendorId = 0x%04X DeviceId = 0x%04X\n", __FUNCTION__, Header.VendorID, Header.DeviceID));
    if (Header.VendorID == REDHAT_PCI_VENDOR_ID && Header.DeviceID == 0x1050)
    {
        SetVgaDevice(Header.SubClass == PCI_SUBCLASS_VID_VGA_CTLR);
        return TRUE;
    }

    return FALSE;
}

NTSTATUS VioGpuDod::UnwindFailedStart(_In_ NTSTATUS failureStatus)
{
    PAGED_CODE();

#if defined(VIOGPU_NATIVE_CONTEXT)
    RecordNativeActivationPhase(VioGpuActivationUnwinding);
#endif
    SetNativeAdapterLuid(NULL);
    InterlockedExchange(&m_HardwareResetState, VioGpuHardwareResetRequested);
    if (!m_HardwareRundownCompleted)
    {
        ExWaitForRundownProtectionRelease(&m_HardwareOperations);
        ExRundownCompleted(&m_HardwareOperations);
        m_HardwareRundownCompleted = TRUE;
    }

    NTSTATUS closeStatus = m_pHWDevice->HWClose();
    if (NT_SUCCESS(closeStatus))
    {
        delete m_pHWDevice;
        m_pHWDevice = NULL;
        ExReInitializeRundownProtection(&m_HardwareOperations);
        m_HardwareRundownCompleted = FALSE;
    }
    return NT_SUCCESS(closeStatus) ? failureStatus : closeStatus;
}

NTSTATUS VioGpuDod::StartDevice(_In_ DXGK_START_INFO *pDxgkStartInfo,
                                _In_ DXGKRNL_INTERFACE *pDxgkInterface,
                                _Out_ ULONG *pNumberOfViews,
                                _Out_ ULONG *pNumberOfChildren)
{
    PAGED_CODE();

    NTSTATUS Status;

    VIOGPU_ASSERT(pDxgkStartInfo != NULL);
    VIOGPU_ASSERT(pDxgkInterface != NULL);
    VIOGPU_ASSERT(pNumberOfViews != NULL);
    VIOGPU_ASSERT(pNumberOfChildren != NULL);

    VIOGPU_RECORD_NATIVE_START(this, VioGpuNativeStartEntered, STATUS_PENDING, VioGpuNativeStartDetailNone);
#if defined(VIOGPU_NATIVE_CONTEXT)
    LoadChildDescriptorMode();
#endif
#if (DXGKDDI_INTERFACE_VERSION >= DXGKDDI_INTERFACE_VERSION_WDDM2_3)
#if defined(VIOGPU_CANONICAL_FP16_SCANOUT)
    LoadHdrTrialMask();
    LoadColorTuning();
#endif
#endif

    if (IsDriverActive())
    {
        VIOGPU_RECORD_NATIVE_START(this,
                                   VioGpuNativeStartPreconditions,
                                   STATUS_ALREADY_INITIALIZED,
                                   VioGpuNativeStartDetailNone);
        return STATUS_ALREADY_INITIALIZED;
    }
    // A non-active retained adapter means a previous unwind could not prove
    // teardown.  Preserve the DXGK interface and mode state that own it.
    if (m_pHWDevice != NULL)
    {
        VIOGPU_RECORD_NATIVE_START(this,
                                   VioGpuNativeStartPreconditions,
                                   STATUS_DEVICE_NOT_READY,
                                   VioGpuNativeStartDetailNone);
        return STATUS_DEVICE_NOT_READY;
    }
    LONG startResetState = InterlockedCompareExchange(&m_HardwareResetState,
                                                      VioGpuHardwareRecovering,
                                                      VioGpuHardwareActive);
    if (startResetState == VioGpuHardwareResetRequested)
    {
        startResetState = InterlockedCompareExchange(&m_HardwareResetState,
                                                     VioGpuHardwareRecovering,
                                                     VioGpuHardwareResetRequested);
    }
    if (startResetState != VioGpuHardwareActive && startResetState != VioGpuHardwareResetRequested)
    {
        VIOGPU_RECORD_NATIVE_START(this,
                                   VioGpuNativeStartPreconditions,
                                   STATUS_DEVICE_NOT_READY,
                                   static_cast<DWORD>(startResetState));
        return STATUS_DEVICE_NOT_READY;
    }
    VIOGPU_RECORD_NATIVE_START(this,
                               VioGpuNativeStartPreconditions,
                               STATUS_SUCCESS,
                               static_cast<DWORD>(startResetState));
    SetNativeAdapterLuid(NULL);
#if defined(VIOGPU_NATIVE_CONTEXT)
    ResetNativeFenceTracker();
#endif

    if (pDxgkInterface->Size > sizeof(m_DxgkInterface))
    {
        RtlCopyMemory(&m_DxgkInterface, pDxgkInterface, sizeof(m_DxgkInterface));
        m_DxgkInterface.Version = DXGKDDI_INTERFACE_VERSION;
        m_DxgkInterface.Size = sizeof(m_DxgkInterface);
        DbgPrint(TRACE_LEVEL_FATAL,
                 ("VIOGPU: Provided interface version cannot be used by Viogpudo (version %u, size %u), degrading to "
                  "version %u, size %u)\n",
                  pDxgkInterface->Version,
                  pDxgkInterface->Size,
                  m_DxgkInterface.Version,
                  m_DxgkInterface.Size));
    }
    else
    {
        RtlCopyMemory(&m_DxgkInterface, pDxgkInterface, pDxgkInterface->Size);
    }

    RtlZeroMemory(&m_CurrentMode, sizeof(m_CurrentMode));
    m_CurrentMode.DispInfo.TargetId = D3DDDI_ID_UNINITIALIZED;

    VIOGPU_RECORD_NATIVE_START(this, VioGpuNativeStartDeviceInformation, STATUS_PENDING, VioGpuNativeStartDetailNone);
    Status = m_DxgkInterface.DxgkCbGetDeviceInformation(m_DxgkInterface.DeviceHandle, &m_DeviceInfo);
    if (!NT_SUCCESS(Status))
    {
        DbgPrintEx(DPFLTR_DEFAULT_ID,
                   DPFLTR_ERROR_LEVEL,
                   "viogpu StartDevice: DxgkCbGetDeviceInformation failed, status=0x%08X\n",
                   Status);
        VIOGPU_LOG_ASSERTION1("DxgkCbGetDeviceInformation failed with status 0x%X\n", Status);
        VIOGPU_RECORD_NATIVE_START(this, VioGpuNativeStartDeviceInformation, Status, VioGpuNativeStartDetailNone);
        InterlockedCompareExchange(&m_HardwareResetState, startResetState, VioGpuHardwareRecovering);
        return Status;
    }

    VIOGPU_RECORD_NATIVE_START(this, VioGpuNativeStartHardwareIdentity, STATUS_PENDING, VioGpuNativeStartDetailNone);
    if (!CheckHardware())
    {
        DbgPrintEx(DPFLTR_DEFAULT_ID, DPFLTR_ERROR_LEVEL, "viogpu StartDevice: CheckHardware failed\n");
        VIOGPU_RECORD_NATIVE_START(this,
                                   VioGpuNativeStartHardwareIdentity,
                                   STATUS_GRAPHICS_DRIVER_MISMATCH,
                                   VioGpuNativeStartDetailNone);
        InterlockedCompareExchange(&m_HardwareResetState, startResetState, VioGpuHardwareRecovering);
        return STATUS_GRAPHICS_DRIVER_MISMATCH;
    }
    VIOGPU_RECORD_NATIVE_START(this, VioGpuNativeStartAdapterAllocation, STATUS_PENDING, VioGpuNativeStartDetailNone);
    m_pHWDevice = new (NonPagedPoolNx) VioGpuAdapter(this);
    if (!m_pHWDevice)
    {
        Status = STATUS_NO_MEMORY;
        DbgPrintEx(DPFLTR_DEFAULT_ID,
                   DPFLTR_ERROR_LEVEL,
                   "viogpu StartDevice: adapter allocation failed, status=0x%08X\n",
                   Status);
        DbgPrint(TRACE_LEVEL_ERROR, ("StartDevice failed to allocate memory\n"));
        VIOGPU_RECORD_NATIVE_START(this, VioGpuNativeStartAdapterAllocation, Status, VioGpuNativeStartDetailNone);
        InterlockedCompareExchange(&m_HardwareResetState, startResetState, VioGpuHardwareRecovering);
        return Status;
    }

    VIOGPU_RECORD_NATIVE_START(this,
                               VioGpuNativeStartRegistryConfiguration,
                               STATUS_PENDING,
                               VioGpuNativeStartDetailNone);
    Status = GetRegisterInfo();
    if (!NT_SUCCESS(Status))
    {
        DbgPrintEx(DPFLTR_DEFAULT_ID,
                   DPFLTR_WARNING_LEVEL,
                   "viogpu StartDevice: GetRegisterInfo warning, status=0x%08X\n",
                   Status);
        DbgPrint(TRACE_LEVEL_WARNING, ("GetRegisterInfo failed with status 0x%X\n", Status));
    }
    VIOGPU_RECORD_NATIVE_START(this,
                               VioGpuNativeStartRegistryConfiguration,
                               STATUS_SUCCESS,
                               static_cast<DWORD>(Status));
    DbgPrintEx(DPFLTR_DEFAULT_ID, DPFLTR_INFO_LEVEL, "viogpu StartDevice: renderOnly=%u\n", IsRenderOnly());
    RecordAdapterInfoTypeMap();

    Status = m_pHWDevice->HWInit(m_DeviceInfo.TranslatedResourceList, &m_CurrentMode.DispInfo);
    if (!NT_SUCCESS(Status))
    {
        DbgPrintEx(DPFLTR_DEFAULT_ID, DPFLTR_ERROR_LEVEL, "viogpu StartDevice: HWInit failed, status=0x%08X\n", Status);
        DbgPrint(TRACE_LEVEL_ERROR, ("HWInit failed with status 0x%X\n", Status));
        return UnwindFailedStart(Status);
    }

    m_CurrentMode.RamFrameBuffer = m_pHWDevice->GetPciResources()[0].GetMappedAddress(0, 0);
    if (!m_CurrentMode.RamFrameBuffer)
    {
        DbgPrint(TRACE_LEVEL_ERROR, ("Failed to map RamFrameBuffer for VGA mode"));
    }

    VIOGPU_RECORD_NATIVE_START(this, VioGpuNativeStartHardwareInformation, STATUS_PENDING, VioGpuNativeStartDetailNone);
    Status = SetRegisterInfo(m_pHWDevice->GetInstanceId(), 0);
    if (!NT_SUCCESS(Status))
    {
        DbgPrintEx(DPFLTR_DEFAULT_ID,
                   DPFLTR_ERROR_LEVEL,
                   "viogpu StartDevice: SetRegisterInfo failed, status=0x%08X\n",
                   Status);
        VIOGPU_LOG_ASSERTION1("RegisterHWInfo failed with status 0x%X\n", Status);
        VIOGPU_RECORD_NATIVE_START(this, VioGpuNativeStartHardwareInformation, Status, VioGpuNativeStartDetailNone);
        return UnwindFailedStart(Status);
    }

    if (!IsRenderOnly())
    {
        VIOGPU_RECORD_NATIVE_START(this,
                                   VioGpuNativeStartPostDisplayOwnership,
                                   STATUS_PENDING,
                                   VioGpuNativeStartDetailNone);
        if (IsVgaDevice() && m_DxgkInterface.DxgkCbAcquirePostDisplayOwnership)
        {
            Status = m_DxgkInterface.DxgkCbAcquirePostDisplayOwnership(m_DxgkInterface.DeviceHandle,
                                                                       &m_SystemDisplayInfo);
        }

        if (!NT_SUCCESS(Status))
        {
            DbgPrintEx(DPFLTR_DEFAULT_ID,
                       DPFLTR_ERROR_LEVEL,
                       "viogpu StartDevice: DxgkCbAcquirePostDisplayOwnership failed, status=0x%08X\n",
                       Status);
            DbgPrint(TRACE_LEVEL_FATAL,
                     ("DxgkCbAcquirePostDisplayOwnership failed with status 0x%X Width = %d\n",
                      Status,
                      m_SystemDisplayInfo.Width));
            VioGpuDbgBreak();
            VIOGPU_RECORD_NATIVE_START(this,
                                       VioGpuNativeStartPostDisplayOwnership,
                                       Status,
                                       VioGpuNativeStartDetailNone);
            return UnwindFailedStart(STATUS_UNSUCCESSFUL);
        }
        DbgPrint(TRACE_LEVEL_FATAL,
                 ("DxgkCbAcquirePostDisplayOwnership Width = %d Height = %d Pitch = %d ColorFormat = %d\n",
                  m_SystemDisplayInfo.Width,
                  m_SystemDisplayInfo.Height,
                  m_SystemDisplayInfo.Pitch,
                  m_SystemDisplayInfo.ColorFormat));

        if (m_SystemDisplayInfo.Width == 0)
        {
            m_SystemDisplayInfo.Width = NOM_WIDTH_SIZE;
            m_SystemDisplayInfo.Height = NOM_HEIGHT_SIZE;
            m_SystemDisplayInfo.ColorFormat = D3DDDIFMT_X8R8G8B8;
            m_SystemDisplayInfo.Pitch = (BPPFromPixelFormat(m_SystemDisplayInfo.ColorFormat) / BITS_PER_BYTE) *
                                        m_SystemDisplayInfo.Width;
            m_SystemDisplayInfo.TargetId = 0;
            if (m_SystemDisplayInfo.PhysicAddress.QuadPart == 0LL)
            {
                m_SystemDisplayInfo.PhysicAddress = m_pHWDevice->GetFrameBufferPA();
            }
        }

        m_CurrentMode.DispInfo.Width = max(MIN_WIDTH_SIZE, m_SystemDisplayInfo.Width);
        m_CurrentMode.DispInfo.Height = max(MIN_HEIGHT_SIZE, m_SystemDisplayInfo.Height);
        m_CurrentMode.DispInfo.ColorFormat = D3DDDIFMT_X8R8G8B8;
        m_CurrentMode.DispInfo.Pitch = (BPPFromPixelFormat(m_CurrentMode.DispInfo.ColorFormat) / BITS_PER_BYTE) *
                                       m_CurrentMode.DispInfo.Width;
        m_CurrentMode.DispInfo.TargetId = 0;
        if (m_CurrentMode.DispInfo.PhysicAddress.QuadPart == 0LL && m_SystemDisplayInfo.PhysicAddress.QuadPart != 0LL)
        {
            m_CurrentMode.DispInfo.PhysicAddress = m_SystemDisplayInfo.PhysicAddress;
        }

        DbgPrint(TRACE_LEVEL_INFORMATION,
                 ("<--- %s ColorFormat = %d\n", __FUNCTION__, m_CurrentMode.DispInfo.ColorFormat));
    }

    VIOGPU_RECORD_NATIVE_START(this, VioGpuNativeStartFinalState, STATUS_PENDING, VioGpuNativeStartDetailNone);
    *pNumberOfViews = IsRenderOnly() ? 0 : MAX_VIEWS;
    *pNumberOfChildren = IsRenderOnly() ? 0 : MAX_CHILDREN;
#if defined(VIOGPU_NATIVE_CONTEXT)
    RecordDisplayValue(0, static_cast<LONG>(*pNumberOfViews));
    RecordDisplayValue(1, static_cast<LONG>(*pNumberOfChildren));
#endif
#if defined(VIOGPU_NATIVE_CONTEXT)
    InterlockedExchange(&m_HardwareResetCallerRva, 0);
    InterlockedExchange(&m_HardwareResetFirstCallerRva, 0);
#endif
    if (InterlockedCompareExchange(&m_HardwareResetState, VioGpuHardwareActive, VioGpuHardwareRecovering) !=
        VioGpuHardwareRecovering)
    {
        VIOGPU_RECORD_NATIVE_START(this,
                                   VioGpuNativeStartFinalState,
                                   STATUS_DEVICE_NOT_READY,
                                   VioGpuNativeStartDetailNone);
        return UnwindFailedStart(STATUS_DEVICE_NOT_READY);
    }
#if defined(VIOGPU_NATIVE_CONTEXT)
    if (!OpenNativePassiveQueue() || !OpenWddmPresentTransactions())
    {
        RequestWddmSubmissionDrainAtAnyIrql();
        WaitForWddmSubmissionDrain();
        VIOGPU_RECORD_NATIVE_START(this,
                                   VioGpuNativeStartFinalState,
                                   STATUS_DEVICE_NOT_READY,
                                   VioGpuNativeStartDetailNone);
        return UnwindFailedStart(STATUS_DEVICE_NOT_READY);
    }
#endif
#if (DXGKDDI_INTERFACE_VERSION >= DXGKDDI_INTERFACE_VERSION_WIN8)
    SetNativeAdapterLuid(&pDxgkStartInfo->AdapterLuid);
#endif
    m_Flags.DriverStarted = TRUE;
    VIOGPU_RECORD_NATIVE_START(this, VioGpuNativeStartComplete, STATUS_SUCCESS, VioGpuNativeStartDetailNone);
#if defined(VIOGPU_NATIVE_CONTEXT)
    RecordNativeActivationPhase(VioGpuActivationActive);
#endif
    DbgPrintEx(DPFLTR_DEFAULT_ID,
               DPFLTR_INFO_LEVEL,
               "viogpu StartDevice: success, dxgk version=0x%08X size=%lu views=%lu children=%lu\n",
               pDxgkInterface->Version,
               pDxgkInterface->Size,
               *pNumberOfViews,
               *pNumberOfChildren);
    DbgPrint(TRACE_LEVEL_VERBOSE, ("<--- %s\n", __FUNCTION__));
    return STATUS_SUCCESS;
}

NTSTATUS VioGpuDod::StopDevice(VOID)
{
    PAGED_CODE();

#if defined(VIOGPU_NATIVE_CONTEXT)
    RecordNativeActivationPhase(VioGpuActivationStopping);
#endif
    SetNativeAdapterLuid(NULL);
    InterlockedExchange(&m_HardwareResetState, VioGpuHardwareResetRequested);
    InterlockedExchange(&m_CrtcVsyncEnabled, 0);
    DisarmCrtcVsyncTimer();
    CancelFlipKick();
#if defined(VIOGPU_NATIVE_CONTEXT)
    RequestWddmSubmissionDrainAtAnyIrql();
    if (!WaitForWddmSubmissionDrain())
    {
        return STATUS_DEVICE_NOT_READY;
    }
#endif
    if (!m_HardwareRundownCompleted)
    {
        ExWaitForRundownProtectionRelease(&m_HardwareOperations);
        ExRundownCompleted(&m_HardwareOperations);
        m_HardwareRundownCompleted = TRUE;
    }
    NTSTATUS status = STATUS_SUCCESS;
    if (m_pHWDevice != NULL)
    {
        status = m_pHWDevice->HWClose();
#if defined(VIOGPU_NATIVE_CONTEXT)
        if (NT_SUCCESS(status) && (!WaitForNativePassiveQueueIdle() || !VioGpuWddmDrainNativeImportWorkers()))
            status = STATUS_DEVICE_NOT_READY;
#endif
        if (NT_SUCCESS(status))
        {
            delete m_pHWDevice;
            m_pHWDevice = NULL;
        }
    }
    if (NT_SUCCESS(status))
    {
        m_Flags.DriverStarted = FALSE;
    }
    if (NT_SUCCESS(status))
    {
        ExReInitializeRundownProtection(&m_HardwareOperations);
        m_HardwareRundownCompleted = FALSE;
    }
#if defined(VIOGPU_NATIVE_CONTEXT)
    if (NT_SUCCESS(status))
    {
        VioGpuWddmRetireNativeShares(this);
        RecordNativeActivationPhase(VioGpuActivationStopped);
    }
#endif
    return status;
}

#if defined(VIOGPU_NATIVE_CONTEXT)
BOOLEAN VioGpuDod::SupportsNativeAhbPaging() const
{
    return IsNativeAhbScanoutEnabled() && m_pHWDevice != NULL && m_pHWDevice->SupportsNativeAhbPaging();
}

BOOLEAN VioGpuDod::SupportsNativeScanoutGeometry() const
{
    return IsNativeAhbScanoutEnabled() && m_pHWDevice != NULL && m_pHWDevice->SupportsNativeScanoutGeometry();
}

BOOLEAN VioGpuDod::SupportsNativeBlt() const
{
    return IsNativeAhbScanoutEnabled() && m_pHWDevice != NULL && m_pHWDevice->SupportsNativeBlt();
}

#include "native_blt_scanout.inl"

VIOGPU_HOST_CONTEXT_RESULT VioGpuDod::QueryNativeBlt(UINT resourceId, ULONGLONG localReset,
    ULONGLONG cookie, VIOGPU_NATIVE_BLT_IDENTITY *identity)
{
    PAGED_CODE();
    if (identity != NULL) RtlZeroMemory(identity, sizeof(*identity));
    if (!IsNativeAhbScanoutEnabled() || !AcquireNativeSubmissionOperation())
        return VioGpuHostContextNotSubmitted;
    const auto result = m_pHWDevice->QueryNativeBlt(resourceId, localReset, cookie, identity);
    ReleaseNativeSubmissionOperation();
    return result;
}

VIOGPU_HOST_CONTEXT_RESULT VioGpuDod::CopyNativeBlt(const VIOGPU_NATIVE_BLT_COMMAND *command,
    const VIOGPU_NATIVE_BLT_REGION *regions, ULONGLONG localReset,
    VIOGPU_NATIVE_BLT_RESPONSE *completed, UINT *rejectionType)
{
    PAGED_CODE();
    if (completed != NULL) RtlZeroMemory(completed, sizeof(*completed));
    if (rejectionType != NULL) *rejectionType = 0;
    if (!IsNativeAhbScanoutEnabled() || !AcquireNativeSubmissionOperation())
        return VioGpuHostContextNotSubmitted;
    NativePublicationScope publication(this, command != NULL && command->Flags != VIOGPU_NATIVE_BLT_COPY_ONLY);
    const ULONGLONG epoch = QueryNativeBltInvalidationEpoch();
    const auto result = m_pHWDevice->CopyNativeBlt(command, regions, localReset, completed, rejectionType);
    if (result == VioGpuHostContextConfirmed && command != NULL &&
        (command->Flags == VIOGPU_NATIVE_BLT_PUBLISH || command->Flags == VIOGPU_NATIVE_BLT_PUBLISH_ONLY))
    {
        KIRQL irql;
        KeAcquireSpinLock(&m_NativeBltScanoutLock, &irql);
        if (epoch == QueryNativeBltInvalidationEpoch() && !IsHardwareResetRequested() &&
            m_pHWDevice->NativeBltResetCurrent(localReset))
        {
            m_NativeBltScanout.Endpoint = command->Destination;
            m_NativeBltScanout.HostReset = command->HostResetGeneration;
            m_NativeBltScanout.LocalReset = localReset;
            m_NativeBltScanout.Epoch = epoch;
            ++m_NativeBltScanout.Revision;
            m_NativeBltScanout.Valid = TRUE;
            m_NativeBltScanout.RefreshRequested = FALSE;
            InterlockedExchange64(&m_NativeBltRefreshRetryEpoch, 0);
        }
        KeReleaseSpinLock(&m_NativeBltScanoutLock, irql);
    }
    ReleaseNativeSubmissionOperation();
    return result;
}

BOOLEAN VioGpuDod::QueryNativeScanoutState(VIOGPU_SCANOUT_GEOMETRY *geometry,
                                          VIOGPU_SCANOUT_PROFILE *profile, ULONGLONG *localReset)
{
    PAGED_CODE();
    if (!AcquireNativeSubmissionOperation()) return FALSE;
    const BOOLEAN result = m_pHWDevice->QueryNativeScanoutState(geometry, profile, localReset);
    ReleaseNativeSubmissionOperation();
    return result;
}

BOOLEAN VioGpuDod::NativeScanoutBindingCurrent(const VIOGPU_SCANOUT_BINDING *binding)
{
    PAGED_CODE();
    if (!AcquireNativeSubmissionOperation()) return FALSE;
    const BOOLEAN result = m_pHWDevice->NativeScanoutBindingCurrent(binding);
    ReleaseNativeSubmissionOperation();
    return result;
}

BOOLEAN VioGpuDod::ReserveNativeScanoutMode(VIOGPU_NATIVE_SCANOUT_MODE *mode)
{
    PAGED_CODE();
    if (!NativeScanoutDiagnosticEnabled() || !AcquireNativeSubmissionOperation()) return FALSE;
    const BOOLEAN result = m_pHWDevice->ReserveNativeScanoutMode(mode);
    ReleaseNativeSubmissionOperation();
    return result;
}

BOOLEAN VioGpuDod::QueryReservedNativeScanoutMode(VIOGPU_NATIVE_SCANOUT_MODE *mode, BOOLEAN *committed)
{
    PAGED_CODE();
    if (!NativeScanoutDiagnosticEnabled() || !AcquireNativeSubmissionOperation()) return FALSE;
    const BOOLEAN result = m_pHWDevice->QueryReservedNativeScanoutMode(mode, committed);
    ReleaseNativeSubmissionOperation();
    return result;
}

BOOLEAN VioGpuDod::NativeScanoutModeEligible(const VIOGPU_NATIVE_SCANOUT_MODE *mode, BOOLEAN committedOnly)
{
    PAGED_CODE();
    if (!NativeScanoutDiagnosticEnabled() || !AcquireNativeSubmissionOperation()) return FALSE;
    const BOOLEAN result = m_pHWDevice->NativeScanoutModeEligible(mode, committedOnly);
    ReleaseNativeSubmissionOperation();
    return result;
}

BOOLEAN VioGpuDod::PrepareNativeDiagnosticMode(VIOGPU_NATIVE_SCANOUT_MODE *mode,
    VIDEO_MODE_INFORMATION *physicalInfo, VIOGPU_DISPLAY_TIMING *physicalTiming,
    D3DKMDT_VIDEO_SIGNAL_INFO *signal, USHORT *logicalIndex)
{
    PAGED_CODE();
    if (mode == NULL || physicalInfo == NULL || physicalTiming == NULL || signal == NULL ||
        logicalIndex == NULL || !ReserveNativeScanoutMode(mode)) return FALSE;
    const USHORT index = m_pHWDevice->GetCurrentModeIndex();
    if (index >= m_pHWDevice->GetModeCount() ||
        !VioGpuNativeDiagnosticModeTiming(mode, m_pHWDevice->GetModeTiming(index), physicalTiming)) return FALSE;
    *physicalInfo = *m_pHWDevice->GetModeInfo(index);
    physicalInfo->VisScreenWidth = physicalTiming->Width;
    physicalInfo->VisScreenHeight = physicalTiming->Height;
    physicalInfo->ScreenStride = physicalTiming->Width * 4;
    BuildVideoSignalInfo(signal, m_pHWDevice->GetModeInfo(index));
    signal->ActiveSize.cx = physicalTiming->Width;
    signal->ActiveSize.cy = physicalTiming->Height;
    signal->TotalSize.cx = physicalTiming->TotalWidth;
    signal->TotalSize.cy = physicalTiming->TotalHeight;
    unsigned numerator = 0, denominator = 0;
    if (!VioGpuTimingRational(physicalTiming->PixelClock, physicalTiming->TotalWidth, numerator, denominator))
        return FALSE;
    signal->HSyncFreq.Numerator = numerator;
    signal->HSyncFreq.Denominator = denominator;
    *logicalIndex = index;
    return TRUE;
}

VOID VioGpuDod::RecordNativeDiagnosticDdi(const D3DKMDT_VIDPN_SOURCE_MODE *source,
    const D3DKMDT_VIDPN_PRESENT_PATH *path, const D3DKMDT_VIDEO_SIGNAL_INFO *signal,
    HANDLE primary, UINT stage, NTSTATUS status, const VIOGPU_NATIVE_SCANOUT_MODE *mode)
{
    PAGED_CODE();
    if (!NativeScanoutDiagnosticEnabled()) return;
    VIOGPU_NATIVE_DIAGNOSTIC_DDI_RECORD record = {};
    record.Version = 1;
    record.Stage = stage;
    record.Status = static_cast<UINT>(status);
    record.PrimaryHandle = reinterpret_cast<ULONG_PTR>(primary);
    BOOLEAN committed = FALSE;
    if (mode != NULL) record.Mode = *mode;
    else (VOID)QueryReservedNativeScanoutMode(&record.Mode, &committed);
    if (source != NULL)
    {
        record.Flags |= 1;
        record.SourceWidth = source->Format.Graphics.PrimSurfSize.cx;
        record.SourceHeight = source->Format.Graphics.PrimSurfSize.cy;
        record.VisibleWidth = source->Format.Graphics.VisibleRegionSize.cx;
        record.VisibleHeight = source->Format.Graphics.VisibleRegionSize.cy;
        record.Stride = source->Format.Graphics.Stride;
        record.Format = source->Format.Graphics.PixelFormat;
    }
    if (path != NULL)
    {
        record.Flags |= 2;
        record.SourceId = path->VidPnSourceId;
        record.TargetId = path->VidPnTargetId;
        record.Rotation = path->ContentTransformation.Rotation;
        record.Scaling = path->ContentTransformation.Scaling;
    }
    if (signal != NULL)
    {
        record.Flags |= 4;
        record.TargetWidth = signal->ActiveSize.cx;
        record.TargetHeight = signal->ActiveSize.cy;
        record.TotalWidth = signal->TotalSize.cx;
        record.TotalHeight = signal->TotalSize.cy;
        record.PixelClock = signal->PixelRate;
        record.HSyncNumerator = signal->HSyncFreq.Numerator;
        record.HSyncDenominator = signal->HSyncFreq.Denominator;
        record.VSyncNumerator = signal->VSyncFreq.Numerator;
        record.VSyncDenominator = signal->VSyncFreq.Denominator;
    }
    if (KeWaitForSingleObject(&m_NativeDiagnosticCaptureMutex, Executive, KernelMode, FALSE, NULL) != STATUS_SUCCESS)
        return;
    if (RtlCompareMemory(&record.Mode, &m_NativeDiagnosticCaptureMode, sizeof(record.Mode)) != sizeof(record.Mode))
    {
        m_NativeDiagnosticCaptureMode = record.Mode;
        m_NativeDiagnosticCaptureCount = 0;
        RtlZeroMemory(m_NativeDiagnosticCursorCapture, sizeof(m_NativeDiagnosticCursorCapture));
        /* Rearm only after the new mode and empty records are installed. */
        InterlockedExchange(&m_NativeDiagnosticCursorMask, 0);
    }
    if (m_NativeDiagnosticCaptureCount < ARRAYSIZE(m_NativeDiagnosticCapture))
    {
        m_NativeDiagnosticCapture[m_NativeDiagnosticCaptureCount++] = record;
        HANDLE key = NULL;
        if (NT_SUCCESS(IoOpenDeviceRegistryKey(m_pPhysicalDevice, PLUGPLAY_REGKEY_DRIVER, KEY_SET_VALUE, &key)))
        {
            UNICODE_STRING name;
            RtlInitUnicodeString(&name, L"NativeScanoutDdiCapture");
            (VOID)ZwSetValueKey(key, &name, 0, REG_BINARY, m_NativeDiagnosticCapture,
                static_cast<ULONG>(m_NativeDiagnosticCaptureCount * sizeof(record)));
            ZwClose(key);
        }
    }
    KeReleaseMutex(&m_NativeDiagnosticCaptureMutex, FALSE);
}

VOID VioGpuDod::RecordNativeValidation(VIOGPU_NATIVE_VALIDATION_RECORD *record, NTSTATUS status)
{
    PAGED_CODE();
    if (!NativeScanoutDiagnosticEnabled()) return;
    record->Data.Version = 1;
    record->Data.Status = static_cast<UINT>(status);
    record->Time100ns = KeQueryInterruptTime();
    if (KeWaitForSingleObject(&m_NativeDiagnosticCaptureMutex, Executive, KernelMode, FALSE, NULL) != STATUS_SUCCESS)
        return;
    VioGpuAppendNativeValidation(&m_NativeValidationCapture, record);
    HANDLE key = NULL;
    if (NT_SUCCESS(IoOpenDeviceRegistryKey(m_pPhysicalDevice, PLUGPLAY_REGKEY_DRIVER, KEY_SET_VALUE, &key)))
    {
        UNICODE_STRING name;
        RtlInitUnicodeString(&name, L"NativeScanoutValidationCapture");
        (VOID)ZwSetValueKey(key, &name, 0, REG_BINARY, m_NativeValidationCapture.Records,
            static_cast<ULONG>(m_NativeValidationCapture.Count * sizeof(*record)));
        ZwClose(key);
    }
    KeReleaseMutex(&m_NativeDiagnosticCaptureMutex, FALSE);
}

VOID VioGpuDod::RecordNativeDiagnosticCursor(const DXGKARG_SETPOINTERPOSITION *position,
                                            const DXGKARG_SETPOINTERSHAPE *shape)
{
    PAGED_CODE();
    if (!NativeScanoutDiagnosticEnabled() || (position == NULL) == (shape == NULL)) return;
    const UINT index = position == NULL ? 0 : 1;
    const LONG bit = 1L << index;
    /* Repeated samples need no record access or capture-mutex wait.  The
     * atomic check orders this call before a concurrent mode rearm; a call
     * observing the rearm takes the mutex and rechecks the current mode. */
    if ((InterlockedCompareExchange(&m_NativeDiagnosticCursorMask, 0, 0) & bit) != 0) return;
    if (KeWaitForSingleObject(&m_NativeDiagnosticCaptureMutex, Executive, KernelMode, FALSE, NULL) != STATUS_SUCCESS)
        return;
    if ((InterlockedCompareExchange(&m_NativeDiagnosticCursorMask, 0, 0) & bit) == 0)
    {
        auto &record = m_NativeDiagnosticCursorCapture[index];
        record.Mode = m_NativeDiagnosticCaptureMode;
        record.Stage = index + 1;
        if (position != NULL)
        {
            record.X = static_cast<UINT>(position->X);
            record.Y = static_cast<UINT>(position->Y);
            record.Visible = position->Flags.Visible;
            record.Flags = position->Flags.Value;
        }
        else
        {
            record.Width = shape->Width; record.Height = shape->Height; record.Pitch = shape->Pitch;
            record.HotX = shape->XHot; record.HotY = shape->YHot; record.Flags = shape->Flags.Value;
        }
        InterlockedOr(&m_NativeDiagnosticCursorMask, bit);
        HANDLE key = NULL;
        if (NT_SUCCESS(IoOpenDeviceRegistryKey(m_pPhysicalDevice, PLUGPLAY_REGKEY_DRIVER, KEY_SET_VALUE, &key)))
        {
            UNICODE_STRING name;
            RtlInitUnicodeString(&name, L"NativeScanoutCursorCapture");
            (VOID)ZwSetValueKey(key, &name, 0, REG_BINARY, m_NativeDiagnosticCursorCapture,
                              sizeof(m_NativeDiagnosticCursorCapture));
            ZwClose(key);
        }
    }
    KeReleaseMutex(&m_NativeDiagnosticCaptureMutex, FALSE);
}

VIOGPU_HOST_CONTEXT_RESULT VioGpuDod::BindNativeScanoutProfile(UINT resource, ULONGLONG key, ULONGLONG localReset,
    const VIOGPU_SCANOUT_GEOMETRY *geometry, const VIOGPU_SCANOUT_PROFILE *profile,
    VIOGPU_SCANOUT_BINDING *binding)
{
    PAGED_CODE();
    if (!AcquireNativeSubmissionOperation()) return VioGpuHostContextNotSubmitted;
    const auto result = m_pHWDevice->BindNativeScanoutProfile(resource, key, localReset, geometry, profile, binding);
    ReleaseNativeSubmissionOperation();
    return result;
}

VIOGPU_HOST_CONTEXT_RESULT VioGpuDod::PageNativeAhb(UINT resourceId, ULONGLONG generation, UINT operation,
                                                   ULONGLONG offset, UINT length, UINT pattern, PVOID data)
{
    PAGED_CODE();
    if (!AcquireNativeSubmissionOperation())
        return VioGpuHostContextNotSubmitted;
    const auto result = m_pHWDevice->PageNativeAhb(resourceId, generation, operation, offset, length, pattern, data);
    ReleaseNativeSubmissionOperation();
    return result;
}

VOID VioGpuDod::BeginNativeAhbPagingTransfer(void)
{
    PAGED_CODE();
    InterlockedIncrement(&m_NativeAhbPagingTransfers);
}

VOID VioGpuDod::EndNativeAhbPagingTransfer(void)
{
    PAGED_CODE();
    const LONG remaining = InterlockedDecrement(&m_NativeAhbPagingTransfers);
    NT_ASSERT(remaining >= 0);
    /* Do not retain rundown across the paging transaction or force this count
     * to zero during reset: cancelled workers still own their matching End.
     * Only the last owner needs the live hardware pointer for a wakeup. */
    if (remaining == 0 && AcquireNativeSubmissionOperation())
    {
        m_pHWDevice->ResumeDeferredScanoutRefresh();
        ReleaseNativeSubmissionOperation();
    }
}

#pragma code_seg(push)
#pragma code_seg()
BOOLEAN VioGpuDod::QueueNativeAhbOperation(UINT resourceId, ULONGLONG expectedResetGeneration, ULONGLONG sequence,
                                         BOOLEAN present, VIOGPU_NATIVE_AHB_COMPLETION completion, PVOID context, BOOLEAN refresh,
                                         const VIOGPU_SCANOUT_GEOMETRY *geometry)
{
    if (KeGetCurrentIrql() > DISPATCH_LEVEL || !AcquireNativeSubmissionOperation())
    {
        return FALSE;
    }
    VioGpuAdapter *adapter = m_pHWDevice;
    BOOLEAN queued = adapter->QueueNativeAhbOperation(resourceId, expectedResetGeneration, sequence,
                                                      present, completion, context, refresh, geometry);
    // Never keep rundown until WAIT_RELEASE completes: reset must be able to
    // cancel a descriptor whose front buffer Android continues to display.
    ReleaseNativeSubmissionOperation();
    return queued;
}

__declspec(noinline) VOID VioGpuDod::RequestNativeAhbRefreshWork(void)
{
    if (!AcquireNativeSubmissionOperation()) return;
    m_pHWDevice->RequestNativeAhbRefreshWork();
    ReleaseNativeSubmissionOperation();
}

/* Drain the control queue from a DPC on this processor. A flip waiting on a
 * host answer polls with this: the answer is in the used ring well before its
 * interrupt reaches the guest when the vCPU it targets is not running. */
VOID VioGpuDod::PollControlQueue(void)
{
    if (!AcquireNativeSubmissionOperation())
    {
        return;
    }
    VioGpuAdapter *adapter = m_pHWDevice;
    if (adapter != NULL && m_DxgkInterface.DxgkCbQueueDpc != NULL)
    {
        adapter->RequestDisplayQueueDrain();
        m_DxgkInterface.DxgkCbQueueDpc(m_DxgkInterface.DeviceHandle);
    }
    ReleaseNativeSubmissionOperation();
}

PGPU_VBUFFER VioGpuDod::PrepareNativeSubmit(_In_ UINT contextId, _In_ const void *command, _In_ UINT commandSize)
{
    if (command == NULL || commandSize == 0 || !ExAcquireRundownProtection(&m_HardwareOperations))
    {
        return NULL;
    }

    VioGpuAdapter *adapter = m_pHWDevice;
    PGPU_VBUFFER buffer = !IsHardwareResetRequested() && adapter != NULL ? adapter->PrepareNativeSubmit(contextId,
                                                                                                        command,
                                                                                                        commandSize)
                                                                         : NULL;
    ExReleaseRundownProtection(&m_HardwareOperations);
    return buffer;
}

BOOLEAN VioGpuDod::RefreshNativeSubmit(_In_ PGPU_VBUFFER buffer, _In_ const void *command, _In_ UINT commandSize, BOOLEAN resize)
{
    if (buffer == NULL || command == NULL || commandSize == 0 || !ExAcquireRundownProtection(&m_HardwareOperations))
    {
        return FALSE;
    }

    VioGpuAdapter *adapter = m_pHWDevice;
    BOOLEAN refreshed = !IsHardwareResetRequested() && adapter != NULL &&
                        adapter->RefreshNativeSubmit(buffer, command, commandSize, resize);
    ExReleaseRundownProtection(&m_HardwareOperations);
    return refreshed;
}

int VioGpuDod::QueueNativeSubmit(_In_ PGPU_VBUFFER buffer, _In_ ULONGLONG fenceId)
{
    if (buffer == NULL || fenceId == 0 || !ExAcquireRundownProtection(&m_HardwareOperations))
    {
        return -1;
    }

    VioGpuAdapter *adapter = m_pHWDevice;
    int result = !IsHardwareResetRequested() && adapter != NULL ? adapter->QueueNativeSubmit(buffer, fenceId) : -1;
    ExReleaseRundownProtection(&m_HardwareOperations);
    return result;
}

BOOLEAN VioGpuDod::ReleaseNativeSubmitBuffer(_In_ PGPU_VBUFFER buffer)
{
    if (buffer == NULL)
    {
        return FALSE;
    }
    if (!ExAcquireRundownProtection(&m_HardwareOperations))
    {
        VioGpuCompleteVbufferTerminalCallbacks(buffer);
        return FALSE;
    }

    VioGpuAdapter *adapter = m_pHWDevice;
    BOOLEAN released = adapter != NULL;
    if (adapter != NULL)
    {
        adapter->ReleaseNativeSubmitBuffer(buffer);
    }
    ExReleaseRundownProtection(&m_HardwareOperations);
    if (!released)
    {
        VioGpuCompleteVbufferTerminalCallbacks(buffer);
    }
    return released;
}

BOOLEAN VioGpuDod::IsNativeContextGenerationCurrent(_In_ LONG generation, _In_ ULONGLONG resetGeneration) const
{
    if (generation <= 0 || resetGeneration == 0 || !ExAcquireRundownProtection(&m_HardwareOperations))
    {
        return FALSE;
    }

    VioGpuAdapter *adapter = m_pHWDevice;
    BOOLEAN current = !IsHardwareResetRequested() && adapter != NULL &&
                      adapter->IsNativeContextGenerationCurrent(generation, resetGeneration);
    ExReleaseRundownProtection(&m_HardwareOperations);
    return current;
}

BOOLEAN VioGpuDod::IsNativeContextResetRetired(_In_ ULONGLONG resetGeneration) const
{
    if (resetGeneration == 0 || !ExAcquireRundownProtection(&m_HardwareOperations))
    {
        return FALSE;
    }

    VioGpuAdapter *adapter = m_pHWDevice;
    /* A reset request deliberately leaves the adapter alive until HWClose;
     * the rundown protects this pointer while the retirement epoch is read. */
    BOOLEAN retired = adapter != NULL && adapter->IsNativeContextResetRetired(resetGeneration);
    ExReleaseRundownProtection(&m_HardwareOperations);
    return retired;
}

BOOLEAN VioGpuDod::AcquireNativeSubmissionOperation(void) const
{
    if (!ExAcquireRundownProtection(&m_HardwareOperations))
    {
        return FALSE;
    }
    VioGpuAdapter *adapter = m_pHWDevice;
    if (IsHardwareResetRequested() || adapter == NULL || !adapter->AcquireNativeSubmitOperation())
    {
        ExReleaseRundownProtection(&m_HardwareOperations);
        return FALSE;
    }
    return TRUE;
}

void VioGpuDod::ReleaseNativeSubmissionOperation(void) const
{
    VioGpuAdapter *adapter = m_pHWDevice;
    if (adapter != NULL)
    {
        adapter->ReleaseNativeSubmitOperation();
    }
    ExReleaseRundownProtection(&m_HardwareOperations);
}

/* Fence trace ring.  The 0x10E STATUS_GRAPHICS_ALLOCATION_BUSY bugchecks are
 * raised by VidMm on its own worker with no miniport frame on the stack, and
 * every capture route that goes through the registry or the filesystem has been
 * shown not to survive the bugcheck on this guest: post-reboot reads report the
 * following boot, and a log written immediately before the crash came back as
 * NUL bytes with its length intact.  What does survive is memory the dump
 * writer captures, so the fence history lives in a file-scope ring in .data
 * (IMAGE_SCN_MEM_NOT_PAGED) behind a magic value that can be found by scanning
 * a kernel dump for the signature - no dxgmms1 symbols required, only this
 * driver's own layout. */
#pragma pack(push, 8)
struct VIOGPU_FENCE_TRACE_ENTRY
{
    UINT32 Event;
    UINT32 FenceId;
    UINT32 Completed;
    UINT32 Irql;
};
struct VIOGPU_FENCE_TRACE
{
    UINT64 Magic;
    UINT32 Capacity;
    volatile LONG Index;
    VIOGPU_FENCE_TRACE_ENTRY Entries[VioGpuFenceTraceCapacity];
};
#pragma pack(pop)

/* "VGFTRACE" little-endian. */
static VIOGPU_FENCE_TRACE g_VioGpuFenceTrace = {0x4543415254464756ULL, VioGpuFenceTraceCapacity, 0, {}};

/* Published to the driver key from RecordNativeAllocationDestroyDiagnostic(),
 * which runs on every allocation destroy.  A kernel dump located the ring but
 * found Index == 0 even though the tracer's stores are present in the shipped
 * binary and the traced package was the bound one, so the captured page may not
 * have been the live .data.  Surfacing Index through a channel already proven to
 * reach the registry mid-run separates "the tracer never executes" from "the
 * dump captured the wrong page". */
DWORD VioGpuReadFenceTraceIndex(void);
DWORD VioGpuReadFenceTraceLastEvent(void);
DWORD VioGpuReadFenceTraceLastFenceId(void);
DWORD VioGpuReadFenceTraceLastSubmitted(void);
DWORD VioGpuCountFenceTraceEvent(_In_ UINT32 event);

static VOID VioGpuTraceFence(_In_ UINT32 event, _In_ UINT32 fenceId, _In_ UINT32 completed)
{
    LONG slot = InterlockedIncrement(&g_VioGpuFenceTrace.Index) - 1;
    VIOGPU_FENCE_TRACE_ENTRY *entry = &g_VioGpuFenceTrace.Entries[slot & (VioGpuFenceTraceCapacity - 1)];
    entry->FenceId = fenceId;
    entry->Completed = completed;
    entry->Irql = static_cast<UINT32>(KeGetCurrentIrql());
    KeMemoryBarrier();
    entry->Event = event;
}

/* The ring keeps the last VioGpuFenceTraceCapacity events, but only its most
 * recent entry was ever published, which is why a RetireMiss -- a completion for
 * a fence the tracker never recorded -- stayed invisible.  That is the event
 * NotifyNativeSubmissionCompletion turns into NotifyNativeSubmissionFault, which
 * fails the native context and latches the hardware reset.  Count occurrences of
 * one event across the retained window. */
DWORD VioGpuCountFenceTraceEvent(_In_ UINT32 event)
{
    LONG index = InterlockedCompareExchange(&g_VioGpuFenceTrace.Index, 0, 0);
    LONG retained = index < VioGpuFenceTraceCapacity ? index : VioGpuFenceTraceCapacity;
    DWORD count = 0;
    for (LONG slot = 0; slot < retained; ++slot)
    {
        if (g_VioGpuFenceTrace.Entries[slot & (VioGpuFenceTraceCapacity - 1)].Event == event)
        {
            ++count;
        }
    }
    return count;
}

DWORD VioGpuReadFenceTraceIndex(void)
{
    return static_cast<DWORD>(InterlockedCompareExchange(&g_VioGpuFenceTrace.Index, 0, 0));
}

DWORD VioGpuReadFenceTraceLastEvent(void)
{
    LONG slot = InterlockedCompareExchange(&g_VioGpuFenceTrace.Index, 0, 0);
    if (slot <= 0)
    {
        return 0;
    }
    return g_VioGpuFenceTrace.Entries[(slot - 1) & (VioGpuFenceTraceCapacity - 1)].Event;
}

DWORD VioGpuReadFenceTraceLastFenceId(void)
{
    LONG slot = InterlockedCompareExchange(&g_VioGpuFenceTrace.Index, 0, 0);
    if (slot <= 0)
    {
        return 0;
    }
    return g_VioGpuFenceTrace.Entries[(slot - 1) & (VioGpuFenceTraceCapacity - 1)].FenceId;
}

DWORD VioGpuReadFenceTraceLastSubmitted(void)
{
    LONG slot = InterlockedCompareExchange(&g_VioGpuFenceTrace.Index, 0, 0);
    if (slot <= 0)
    {
        return 0;
    }
    return g_VioGpuFenceTrace.Entries[(slot - 1) & (VioGpuFenceTraceCapacity - 1)].Completed;
}

/* No fence/passive lock nesting. The tracker is coherent under its own lock;
 * the trace is copied later without that lock because its writers do not use
 * it. Index is reserved BEFORE payload writes. Neither an unchanged index nor
 * a repeated Event proves a committed/coherent trace slot. No retry/spin. */
__declspec(noinline) __declspec(code_seg(".text"))
VOID VioGpuDod::CapturePreResetFenceState(VIOGPU_PRERESET_SNAPSHOT *sample)
{
    KIRQL irql;
    KeAcquireSpinLock(&m_NativeFenceLock, &irql);
    sample->FenceQpc = KeQueryPerformanceCounter(NULL).QuadPart;
    sample->FenceEpoch = QueryNativeFenceEpoch();
    sample->SubmittedFence = QueryNativeSubmittedFence();
    sample->CompletedFence = QueryNativeCompletedFence();
    sample->ResetFloor = static_cast<ULONG>(InterlockedCompareExchange(&m_NativeFenceResetFloor, 0, 0));
    sample->NotificationClosed = static_cast<ULONG>(InterlockedCompareExchange(&m_NativeFenceNotificationClosed, 0, 0));
    sample->TrackerHead = m_NativeFenceHead;
    sample->TrackerCount = m_NativeFenceCount;
    if (m_NativeFenceHead < VioGpuNativeFenceTrackerCapacity &&
        m_NativeFenceCount <= VioGpuNativeFenceTrackerCapacity)
    {
        sample->TrackerCaptured = m_NativeFenceCount < VIOGPU_PRERESET_FENCE_LIMIT ?
            m_NativeFenceCount : VIOGPU_PRERESET_FENCE_LIMIT;
        for (ULONG i = 0; i < sample->TrackerCaptured; ++i)
            sample->Tracker[i] = m_NativeFences[(m_NativeFenceHead + i) % VioGpuNativeFenceTrackerCapacity];
        sample->TrackerTruncated = m_NativeFenceCount > sample->TrackerCaptured ? 1U : 0U;
        sample->SectionMask |= 2;
    }
    else
        sample->Flags |= 16; /* retain endpoints; tracker rows unavailable */
    KeReleaseSpinLock(&m_NativeFenceLock, irql);

    sample->TraceQpc = KeQueryPerformanceCounter(NULL).QuadPart;
    const LONG before = InterlockedCompareExchange(&g_VioGpuFenceTrace.Index, 0, 0);
    sample->TraceIndexBefore = static_cast<ULONG>(before);
    sample->TraceFlags = 1; /* ALWAYS nontransactional; slots can be in flight/reused */
    if (before > 0)
    {
        sample->TraceCaptured = static_cast<ULONG>(before) < VIOGPU_PRERESET_TRACE_LIMIT ?
            static_cast<ULONG>(before) : VIOGPU_PRERESET_TRACE_LIMIT;
        for (ULONG i = 0; i < sample->TraceCaptured; ++i)
        {
            auto &row = sample->Trace[i];
            row.Slot = static_cast<ULONG>(before) - sample->TraceCaptured + i;
            const volatile auto &entry = g_VioGpuFenceTrace.Entries[row.Slot & (VioGpuFenceTraceCapacity - 1)];
            row.Event = entry.Event;
            row.FenceId = entry.FenceId;
            row.Completed = entry.Completed;
            row.Irql = entry.Irql;
        }
    }
    else
        sample->TraceFlags |= 4; /* no positive index; includes signed-index wrap */
    sample->TraceIndexAfter = static_cast<ULONG>(InterlockedCompareExchange(&g_VioGpuFenceTrace.Index, 0, 0));
    if (sample->TraceIndexBefore != sample->TraceIndexAfter)
        sample->TraceFlags |= 2;
    sample->SectionMask |= 4;
}

BOOLEAN VioGpuDod::RecordNativeSubmissionFence(_In_ UINT fenceId)
{
    if (fenceId == 0)
    {
        return FALSE;
    }

    KIRQL oldIrql;
    KeAcquireSpinLock(&m_NativeFenceLock, &oldIrql);
    UINT submitted = static_cast<UINT>(m_NativeSubmittedFence);
    BOOLEAN valid = m_NativeFenceCount < VioGpuNativeFenceTrackerCapacity &&
                    (submitted == 0 || static_cast<LONG>(fenceId - submitted) > 0);
    for (UINT offset = 0; valid && offset < m_NativeFenceCount; ++offset)
    {
        UINT index = (m_NativeFenceHead + offset) % VioGpuNativeFenceTrackerCapacity;
        if (m_NativeFences[index].State != VioGpuNativeFenceFree && m_NativeFences[index].FenceId == fenceId)
        {
            valid = FALSE;
        }
    }
    if (valid)
    {
        UINT tail = (m_NativeFenceHead + m_NativeFenceCount) % VioGpuNativeFenceTrackerCapacity;
        NT_ASSERT(m_NativeFences[tail].State == VioGpuNativeFenceFree);
        m_NativeFences[tail].FenceId = fenceId;
        m_NativeFences[tail].State = VioGpuNativeFencePending;
        ++m_NativeFenceCount;
        InterlockedExchange(&m_NativeSubmittedFence, static_cast<LONG>(fenceId));
    }
    KeReleaseSpinLock(&m_NativeFenceLock, oldIrql);
    VioGpuTraceFence(valid ? VioGpuFenceTraceRenderSubmit : VioGpuFenceTraceRenderReject, fenceId, submitted);
    return valid;
}

BOOLEAN VioGpuDod::RetireNativeSubmissionFence(_In_ UINT fenceId, _Out_ UINT *completedFence)
{
    if (fenceId == 0 || completedFence == NULL)
    {
        return FALSE;
    }
    *completedFence = 0;

    KIRQL oldIrql;
    KeAcquireSpinLock(&m_NativeFenceLock, &oldIrql);
    if (IsHardwareResetRequested() || InterlockedCompareExchange(&m_NativeFenceNotificationClosed, 0, 0))
    {
        KeReleaseSpinLock(&m_NativeFenceLock, oldIrql);
        return FALSE;
    }
    VIOGPU_NATIVE_FENCE_ENTRY *match = NULL;
    for (UINT offset = 0; offset < m_NativeFenceCount; ++offset)
    {
        UINT index = (m_NativeFenceHead + offset) % VioGpuNativeFenceTrackerCapacity;
        if (m_NativeFences[index].State == VioGpuNativeFencePending && m_NativeFences[index].FenceId == fenceId)
        {
            match = &m_NativeFences[index];
            break;
        }
    }
    if (match != NULL)
    {
        match->State = VioGpuNativeFenceRetired;
        while (m_NativeFenceCount != 0 && m_NativeFences[m_NativeFenceHead].State == VioGpuNativeFenceRetired)
        {
            VIOGPU_NATIVE_FENCE_ENTRY *head = &m_NativeFences[m_NativeFenceHead];
            *completedFence = head->FenceId;
            head->FenceId = 0;
            head->State = VioGpuNativeFenceFree;
            m_NativeFenceHead = (m_NativeFenceHead + 1) % VioGpuNativeFenceTrackerCapacity;
            --m_NativeFenceCount;
        }
        if (*completedFence != 0)
        {
            InterlockedExchange(&m_NativeCompletedFence, static_cast<LONG>(*completedFence));
        }
    }
    KeReleaseSpinLock(&m_NativeFenceLock, oldIrql);
    VioGpuTraceFence(match != NULL ? VioGpuFenceTraceRetire : VioGpuFenceTraceRetireMiss, fenceId, *completedFence);
    return match != NULL;
}

BOOLEAN VioGpuDod::IsNativeFenceQueueEmpty(void)
{
    KIRQL oldIrql;
    KeAcquireSpinLock(&m_NativeFenceLock, &oldIrql);
    BOOLEAN empty = m_NativeFenceCount == 0;
    KeReleaseSpinLock(&m_NativeFenceLock, oldIrql);
    return empty;
}

void VioGpuDod::ResetNativeFenceTracker(void)
{
    InterlockedExchange(&m_NativeFenceNotificationClosed, 1);
    KIRQL oldIrql;
    KeAcquireSpinLock(&m_NativeFenceLock, &oldIrql);
    m_NativeFenceHead = 0;
    m_NativeFenceCount = 0;
    RtlZeroMemory(m_NativeFences, sizeof(m_NativeFences));
    InterlockedExchange(&m_NativeSubmittedFence, 0);
    InterlockedExchange(&m_NativeCompletedFence, 0);
    InterlockedExchange(&m_NativeFenceResetFloor, 0);
    InterlockedIncrement(&m_NativeFenceEpoch);
    KeReleaseSpinLock(&m_NativeFenceLock, oldIrql);
    InterlockedExchange(&m_NativeFenceNotificationClosed, 0);
}

void VioGpuDod::InvalidateNativeFenceTracker(void)
{
    InterlockedExchange(&m_NativeFenceNotificationClosed, 1);
    KIRQL oldIrql;
    KeAcquireSpinLock(&m_NativeFenceLock, &oldIrql);
    m_NativeFenceHead = 0;
    m_NativeFenceCount = 0;
    RtlZeroMemory(m_NativeFences, sizeof(m_NativeFences));
    InterlockedIncrement(&m_NativeFenceEpoch);
    /* Keep the submitted/completed endpoints.  An adapter-wide reset must
     * later advance completed to the last submitted fence instead of making
     * the scheduler observe a backwards fence. */
    KeReleaseSpinLock(&m_NativeFenceLock, oldIrql);
}

void VioGpuDod::CompleteNativeFenceReset(void)
{
    InterlockedExchange(&m_NativeFenceNotificationClosed, 1);
    KIRQL oldIrql;
    KeAcquireSpinLock(&m_NativeFenceLock, &oldIrql);
    UINT submitted = static_cast<UINT>(InterlockedCompareExchange(&m_NativeSubmittedFence, 0, 0));
    m_NativeFenceHead = 0;
    m_NativeFenceCount = 0;
    RtlZeroMemory(m_NativeFences, sizeof(m_NativeFences));
    InterlockedExchange(&m_NativeCompletedFence, static_cast<LONG>(submitted));
    InterlockedExchange(&m_NativeFenceResetFloor, static_cast<LONG>(submitted));
    InterlockedIncrement(&m_NativeFenceEpoch);
    KeReleaseSpinLock(&m_NativeFenceLock, oldIrql);
    /* An adapter-wide reset rebuilds the scheduler's view of this engine, so a
     * preemption latched before the reset has no packet left to report against.
     * Drop it rather than notify a fence the scheduler has already abandoned. */
    DiscardDeferredNativePreemption();
    InterlockedExchange(&m_NativeFenceNotificationClosed, 0);
}

BOOLEAN VioGpuDod::DeferNativePreemption(_In_ UINT preemptionFence, _In_ ULONG fenceEpoch)
{
    if (preemptionFence == 0)
    {
        return FALSE;
    }
    // Pair the ID and epoch under the tracker lock. Reset must never turn a
    // preemption prepared in the old engine into a new-engine notification.
    KIRQL oldIrql;
    KeAcquireSpinLock(&m_NativeFenceLock, &oldIrql);
    if (fenceEpoch != QueryNativeFenceEpoch() || IsHardwareResetRequested())
    {
        KeReleaseSpinLock(&m_NativeFenceLock, oldIrql);
        return TRUE;
    }
    if (m_NativePendingPreemptionFence != 0)
    {
        KeReleaseSpinLock(&m_NativeFenceLock, oldIrql);
        return FALSE;
    }
    m_NativePendingPreemptionEpoch = fenceEpoch;
    InterlockedExchange(&m_NativePendingPreemptionFence, static_cast<LONG>(preemptionFence));
    KeReleaseSpinLock(&m_NativeFenceLock, oldIrql);
    InterlockedIncrement(&m_NativePreemptDeferredCount);
    /* The queue may have drained between the caller's emptiness test and the
     * latch above, in which case nothing else would ever report this fence. */
    return ReportDeferredNativePreemption();
}

BOOLEAN VioGpuDod::ReportDeferredNativePreemption(void)
{
    KIRQL oldIrql;
    KeAcquireSpinLock(&m_NativeFenceLock, &oldIrql);
    LONG pending = InterlockedCompareExchange(&m_NativePendingPreemptionFence, 0, 0);
    if (pending == 0 || m_NativeFenceCount != 0)
    {
        KeReleaseSpinLock(&m_NativeFenceLock, oldIrql);
        return TRUE;
    }
    ULONG fenceEpoch = m_NativePendingPreemptionEpoch;
    InterlockedExchange(&m_NativePendingPreemptionFence, 0);
    m_NativePendingPreemptionEpoch = 0;
    KeReleaseSpinLock(&m_NativeFenceLock, oldIrql);

    DXGKARGCB_NOTIFY_INTERRUPT_DATA notify = {};
    notify.InterruptType = DXGK_INTERRUPT_DMA_PREEMPTED;
    notify.DmaPreempted.PreemptionFenceId = static_cast<UINT>(pending);
    notify.DmaPreempted.LastCompletedFenceId = QueryNativeCompletedFence();
    notify.DmaPreempted.NodeOrdinal = 0;
    notify.DmaPreempted.EngineOrdinal = 0;
    if (!NotifyNativeSchedulerInterrupt(&notify, TRUE, fenceEpoch))
    {
        return FALSE;
    }
    InterlockedIncrement(&m_NativePreemptReportedCount);
    return TRUE;
}

void VioGpuDod::DiscardDeferredNativePreemption(void)
{
    KIRQL oldIrql;
    KeAcquireSpinLock(&m_NativeFenceLock, &oldIrql);
    InterlockedExchange(&m_NativePendingPreemptionFence, 0);
    m_NativePendingPreemptionEpoch = 0;
    KeReleaseSpinLock(&m_NativeFenceLock, oldIrql);
}

VOID VioGpuDod::SetCrtcVsyncPrimaryAddress(_In_ ULONGLONG address)
{
    InterlockedExchange64(&m_CrtcVsyncPrimaryAddress, static_cast<LONG64>(address));
}

VOID VioGpuDod::PublishPendingFlip(_In_ PVOID allocation)
{
    LARGE_INTEGER frequency;
    const LONGLONG now = KeQueryPerformanceCounter(&frequency).QuadPart;
    const LONGLONG sinceVsync = now - InterlockedCompareExchange64(&m_CrtcLastVsyncTicks, 0, 0);
    if (frequency.QuadPart > 0 && sinceVsync > frequency.QuadPart * 4 / 1000 && sinceVsync < frequency.QuadPart / 10)
    {
        CountDisplayEvent(VioGpuFlipArrivalOver4ms);
    }
    InterlockedExchange64(&m_PendingFlipTicks, now);
    InterlockedExchangePointer(&m_PendingFlipAllocation, allocation);
}

BOOLEAN VioGpuDod::HasPendingFlip(void)
{
    return InterlockedCompareExchangePointer(&m_PendingFlipAllocation, NULL, NULL) != NULL;
}

VOID VioGpuDod::KickPendingFlip(void)
{
    (VOID) KeInsertQueueDpc(&m_FlipKickDpc, NULL, NULL);
}

VOID VioGpuDod::RunFlipKick(void)
{
    if (!IsHardwareInterruptDispatchAllowed())
    {
        return;
    }
    VioGpuAdapter *adapter = m_pHWDevice;
    if (adapter != NULL)
    {
        adapter->RequestScanoutRefresh();
    }
}

VOID VioGpuDod::CancelFlipKick(void)
{
    /* A queued kick must not outlive the adapter whose worker it wakes. */
    (VOID) KeRemoveQueueDpc(&m_FlipKickDpc);
    KeFlushQueuedDpcs();
}

VOID VioGpuDod::AcquireFlipApply(void)
{
    NT_ASSERT(KeGetCurrentIrql() == PASSIVE_LEVEL);
    (VOID) KeWaitForSingleObject(&m_FlipApplyMutex, Executive, KernelMode, FALSE, NULL);
}

VOID VioGpuDod::ReleaseFlipApply(void)
{
    KeReleaseMutex(&m_FlipApplyMutex, FALSE);
}

BOOLEAN VioGpuDod::TryAcquireFlipApply(void)
{
    NT_ASSERT(KeGetCurrentIrql() == PASSIVE_LEVEL);
    LARGE_INTEGER timeout = {};
    return KeWaitForSingleObject(&m_FlipApplyMutex, Executive, KernelMode, FALSE, &timeout) == STATUS_SUCCESS;
}

VOID VioGpuDod::AcquireNativePublication(void)
{
    NT_ASSERT(KeGetCurrentIrql() == PASSIVE_LEVEL);
    (VOID) KeWaitForSingleObject(&m_NativePublicationMutex, Executive, KernelMode, FALSE, NULL);
}

VOID VioGpuDod::ReleaseNativePublication(void)
{
    KeReleaseMutex(&m_NativePublicationMutex, FALSE);
}

PVOID VioGpuDod::TakePendingFlip(void)
{
    return InterlockedExchangePointer(&m_PendingFlipAllocation, NULL);
}

VOID VioGpuDod::CancelPendingFlip(_In_ PVOID allocation)
{
    /* Waiting for the mutex also waits out a bind of this allocation that the
     * worker already took from the slot. */
    AcquireFlipApply();
    (VOID) InterlockedCompareExchangePointer(&m_PendingFlipAllocation, NULL, allocation);
    ReleaseFlipApply();
}

#if (DXGKDDI_INTERFACE_VERSION >= DXGKDDI_INTERFACE_VERSION_WDDM2_3)
VOID VioGpuDod::RequestColorConnectionRefresh()
{
    if (m_pHWDevice != NULL && !IsRenderOnly())
    {
        m_pHWDevice->RequestColorConnectionRefresh();
    }
}

BOOLEAN VioGpuDod::BeginColorStateOperation(BOOLEAN wait)
{
    if (KeGetCurrentIrql() != PASSIVE_LEVEL)
    {
        return FALSE;
    }
    for (;;)
    {
        KIRQL oldIrql;
        KeAcquireSpinLock(&m_ColorStateLock, &oldIrql);
        if (m_ColorPresentPending == 0)
        {
            m_ColorPresentPending = 1;
            KeClearEvent(&m_ColorPresentIdle);
            KeReleaseSpinLock(&m_ColorStateLock, oldIrql);
            return TRUE;
        }
        KeReleaseSpinLock(&m_ColorStateLock, oldIrql);
        if (!wait)
        {
            return FALSE;
        }
        // Bounded wait: a stuck host command must enter reset recovery, not
        // indefinitely block a VidPn/power transition behind a work item.
        LARGE_INTEGER timeout;
        timeout.QuadPart = -10000000LL;
        if (KeWaitForSingleObject(&m_ColorPresentIdle, Executive, KernelMode, FALSE, &timeout) != STATUS_SUCCESS)
        {
            return FALSE;
        }
    }
}

VOID VioGpuDod::EndColorStateOperation()
{
    KIRQL oldIrql;
    KeAcquireSpinLock(&m_ColorStateLock, &oldIrql);
    m_ColorPresentPending = 0;
    KeSetEvent(&m_ColorPresentIdle, IO_NO_INCREMENT, FALSE);
    KeReleaseSpinLock(&m_ColorStateLock, oldIrql);
}

VOID VioGpuDod::ClearColorPresentCompletion()
{
    InterlockedExchange(&m_ColorPresentCompletedEpoch, 0);
    InterlockedExchange64(&m_ColorPresentCompletedId, 0);
    InterlockedExchange(&m_ColorPresentActive, 0);
}

BOOLEAN VioGpuDod::PublishColorPresentCompletion(ULONGLONG presentId, ULONGLONG address, ULONG epoch)
{
    if (epoch != QueryNativeFenceEpoch() || IsHardwareResetRequested())
    {
        return FALSE;
    }
    InterlockedExchange(&m_ColorPresentCompletedEpoch, 0);
    SetCrtcVsyncPrimaryAddress(address);
    InterlockedExchange64(&m_ColorPresentCompletedId, static_cast<LONG64>(presentId));
    InterlockedExchange(&m_ColorPresentCompletedEpoch, static_cast<LONG>(epoch));
    // Reset may race publication. DIRQL checks both the queued epoch and the
    // live reset gate again before notifying dxgkrnl.
    return epoch == QueryNativeFenceEpoch() && !IsHardwareResetRequested();
}
#endif

VOID VioGpuDod::DeliverCrtcVsync(void)
{
    if (InterlockedCompareExchange(&m_CrtcVsyncEnabled, 0, 0) == 0)
    {
        RecordCrtcVblankDelivery(VioGpuVblankDisabled);
        return;
    }
    if (!IsHardwareInterruptDispatchAllowed())
    {
        RecordCrtcVblankDelivery(VioGpuVblankHardwareGated);
        return;
    }

    KIRQL oldIrql;
    KeAcquireSpinLock(&m_CrtcTimingLock, &oldIrql);
    m_CrtcEpoch = KeQueryPerformanceCounter(NULL).QuadPart;
    KeReleaseSpinLock(&m_CrtcTimingLock, oldIrql);

    /* dxgkrnl matches the reported address against the primary programmed by
     * SetVidPnSourceAddress, so report the one this adapter last scanned out. */
    DXGKARGCB_NOTIFY_INTERRUPT_DATA notify = {};
    notify.InterruptType = DXGK_INTERRUPT_CRTC_VSYNC;
    notify.CrtcVsync.VidPnTargetId = 0;
    notify.CrtcVsync.PhysicalAddress.QuadPart = InterlockedCompareExchange64(&m_CrtcVsyncPrimaryAddress, 0, 0);
    notify.CrtcVsync.PhysicalAdapterMask = 1;
    ULONG notificationEpoch = QueryNativeFenceEpoch();
#if (DXGKDDI_INTERFACE_VERSION >= DXGKDDI_INTERFACE_VERSION_WDDM2_3)
    DXGK_MULTIPLANE_OVERLAY_VSYNC_INFO2 mpo = {};
    const BOOLEAN colorActive = InterlockedCompareExchange(&m_ColorPresentActive, 0, 0) != 0;
    const ULONG colorEpoch = static_cast<ULONG>(InterlockedCompareExchange(&m_ColorPresentCompletedEpoch, 0, 0));
    mpo.PresentId = static_cast<ULONGLONG>(InterlockedCompareExchange64(&m_ColorPresentCompletedId, 0, 0));
    if (colorActive)
    {
        if (mpo.PresentId == 0 || colorEpoch == 0 || colorEpoch != notificationEpoch ||
            colorEpoch != static_cast<ULONG>(InterlockedCompareExchange(&m_ColorPresentCompletedEpoch, 0, 0)))
        {
            RecordCrtcVblankDelivery(VioGpuVblankColorGated);
            return;
        }
        notificationEpoch = colorEpoch;
        RtlZeroMemory(&notify, sizeof(notify));
        notify.InterruptType = DXGK_INTERRUPT_CRTC_VSYNC_WITH_MULTIPLANE_OVERLAY2;
        notify.CrtcVsyncWithMultiPlaneOverlay2.VidPnTargetId = 0;
        notify.CrtcVsyncWithMultiPlaneOverlay2.PhysicalAdapterMask = 1;
        notify.CrtcVsyncWithMultiPlaneOverlay2.MultiPlaneOverlayVsyncInfoCount = 1;
        notify.CrtcVsyncWithMultiPlaneOverlay2.pMultiPlaneOverlayVsyncInfo = &mpo;
    }
#endif
    if (NotifyNativeSchedulerInterrupt(&notify, TRUE, notificationEpoch))
    {
        InterlockedIncrement(&m_CrtcVsyncDeliveredCount);
        InterlockedExchange64(&m_CrtcLastVsyncTicks, KeQueryPerformanceCounter(NULL).QuadPart);
        RecordCrtcVblankDelivery(VioGpuVblankDelivered);
    }
    else
    {
        RecordCrtcVblankDelivery(VioGpuVblankNotifyFailed);
    }

    /* Nothing else moves the desktop's pixels. The compositor programs its
     * primary address once and then draws into that memory every frame; on
     * real hardware the display engine scans it out continuously, and here it
     * has to be transferred and flushed. Do it on the display's own cadence. */
    VioGpuAdapter *adapter = m_pHWDevice;
#if (DXGKDDI_INTERFACE_VERSION >= DXGKDDI_INTERFACE_VERSION_WDDM2_3)
    if (colorActive)
    {
        return;
    }
#endif
    if (adapter != NULL)
    {
        adapter->RequestScanoutRefresh();
    }
}

VOID VioGpuDod::RecordCrtcVblankDelivery(VIOGPU_VBLANK_DELIVERY_OUTCOME outcome)
{
    KIRQL oldIrql;
    KeAcquireSpinLock(&m_CrtcTimingLock, &oldIrql);
    ++m_CrtcVblankCadence.Delivery[outcome];
    KeReleaseSpinLock(&m_CrtcTimingLock, oldIrql);
}

VOID VioGpuDod::ReadCrtcVblankCadence(VIOGPU_VBLANK_CADENCE_SNAPSHOT &snapshot)
{
    PAGED_CODE();
    RtlZeroMemory(&snapshot, sizeof(snapshot));
    snapshot.Version = 1;
    snapshot.Size = sizeof(snapshot);
    KIRQL oldIrql;
    KeAcquireSpinLock(&m_CrtcTimingLock, &oldIrql);
    LARGE_INTEGER frequency;
    snapshot.SnapshotQpc = KeQueryPerformanceCounter(&frequency).QuadPart;
    snapshot.QpcFrequency = frequency.QuadPart;
    snapshot.AdapterStartQpc = m_CrtcAdapterStartQpc;
    snapshot.PeriodTicks = m_CrtcPeriodTicks;
    snapshot.NextDueTicks = m_CrtcNextDueTicks;
    snapshot.PixelClock = m_CrtcTiming.PixelClock;
    snapshot.Width = m_CrtcTiming.Width;
    snapshot.Height = m_CrtcTiming.Height;
    snapshot.TotalWidth = m_CrtcTiming.TotalWidth;
    snapshot.TotalHeight = m_CrtcTiming.TotalHeight;
    snapshot.Armed = InterlockedCompareExchange(&m_CrtcVsyncTimerArmed, 0, 0) != 0;
    snapshot.Enabled = InterlockedCompareExchange(&m_CrtcVsyncEnabled, 0, 0) != 0;
    snapshot.Counters = m_CrtcVblankCadence;
    KeReleaseSpinLock(&m_CrtcTimingLock, oldIrql);
}

NTSTATUS VioGpuDod::PublishCrtcVblankCadence(HANDLE deviceKey)
{
    PAGED_CODE();
    VIOGPU_VBLANK_CADENCE_SNAPSHOT snapshot;
    ReadCrtcVblankCadence(snapshot);
    UNICODE_STRING name;
    RtlInitUnicodeString(&name, L"NativeVblankCadenceSnapshot");
    // One value commits the complete captured sample, never split QPC/counters.
    return ZwSetValueKey(deviceKey, &name, 0, REG_BINARY, &snapshot, sizeof(snapshot));
}

BOOLEAN VioGpuDod::PrepareNativeSchedulerNotificationAtDirql(_Inout_ DXGKARGCB_NOTIFY_INTERRUPT_DATA *notification,
                                                             _In_ ULONG fenceEpoch)
{
    const bool completion = notification->InterruptType == DXGK_INTERRUPT_DMA_COMPLETED;
    const bool preemption = notification->InterruptType == DXGK_INTERRUPT_DMA_PREEMPTED;
#if (DXGKDDI_INTERFACE_VERSION >= DXGKDDI_INTERFACE_VERSION_WDDM2_3)
    if (notification->InterruptType == DXGK_INTERRUPT_CRTC_VSYNC_WITH_MULTIPLANE_OVERLAY2)
    {
        const auto &vsync = notification->CrtcVsyncWithMultiPlaneOverlay2;
        return !IsHardwareResetRequested() && !InterlockedCompareExchange(&m_NativeFenceNotificationClosed, 0, 0) &&
               fenceEpoch == QueryNativeFenceEpoch() &&
               fenceEpoch == static_cast<ULONG>(InterlockedCompareExchange(&m_ColorPresentCompletedEpoch, 0, 0)) &&
               InterlockedCompareExchange(&m_ColorPresentActive, 0, 0) && vsync.MultiPlaneOverlayVsyncInfoCount == 1 &&
               vsync.pMultiPlaneOverlayVsyncInfo != NULL &&
               vsync.pMultiPlaneOverlayVsyncInfo[0].PresentId == static_cast<ULONGLONG>(InterlockedCompareExchange64(&m_ColorPresentCompletedId,
                                                                                                                     0,
                                                                                                                     0));
    }
#endif
    if (!completion && !preemption)
    {
        return TRUE;
    }
    if (IsHardwareResetRequested() || InterlockedCompareExchange(&m_NativeFenceNotificationClosed, 0, 0))
    {
        return FALSE;
    }

    const ULONG activeEpoch = QueryNativeFenceEpoch();
    const UINT resetFloor = static_cast<UINT>(InterlockedCompareExchange(&m_NativeFenceResetFloor, 0, 0));
    const UINT completed = QueryNativeCompletedFence();
    // Never spin on a seqlock at DIRQL: its DPC writer might be interrupted
    // on this CPU. Reset owns abandoned notifications, so reject a changing
    // or gated snapshot and let the new epoch's work notify normally.
    if (activeEpoch != QueryNativeFenceEpoch() || InterlockedCompareExchange(&m_NativeFenceNotificationClosed, 0, 0) ||
        IsHardwareResetRequested())
    {
        return FALSE;
    }
    UINT reported = 0;
    if (!m_NativeFencePublication.Prepare(fenceEpoch, activeEpoch, resetFloor, completed, preemption, reported))
    {
        return FALSE;
    }
    if (completion)
    {
        notification->DmaCompleted.SubmissionFenceId = reported;
    }
    else
    {
        notification->DmaPreempted.LastCompletedFenceId = reported;
    }
    return TRUE;
}

BOOLEAN VioGpuDod::NotifyNativeSchedulerInterrupt(_In_ const DXGKARGCB_NOTIFY_INTERRUPT_DATA *notification,
                                                  _In_ BOOLEAN queueDpc,
                                                  _In_ ULONG fenceEpoch)
{
    if (notification == NULL || !ExAcquireRundownProtection(&m_HardwareOperations))
    {
        RecordNativeNotifyFailure(1, STATUS_DEVICE_NOT_READY);
        return FALSE;
    }

    VioGpuAdapter *adapter = m_pHWDevice;
    ULONG messageNumber = 0;
    if (adapter == NULL || m_DxgkInterface.DxgkCbSynchronizeExecution == NULL ||
        !adapter->QueryNativeSubmitInterruptMessage(&messageNumber))
    {
        RecordNativeNotifyFailure(2, STATUS_DEVICE_NOT_READY);
        ExReleaseRundownProtection(&m_HardwareOperations);
        return FALSE;
    }

    VIOGPU_NATIVE_SCHEDULER_NOTIFICATION synchronized = {};
    synchronized.Interface = &m_DxgkInterface;
    synchronized.Owner = this;
    synchronized.FenceEpoch = fenceEpoch == 0 ? QueryNativeFenceEpoch() : fenceEpoch;
    synchronized.Data = *notification;
    BOOLEAN notified = FALSE;
    NTSTATUS status = m_DxgkInterface.DxgkCbSynchronizeExecution(m_DxgkInterface.DeviceHandle,
                                                                 VioGpuNotifyNativeSchedulerAtDirql,
                                                                 &synchronized,
                                                                 messageNumber,
                                                                 &notified);
    if (!NT_SUCCESS(status) || !notified)
    {
        RecordNativeNotifyFailure(notified ? 3U : 4U, status);
        ExReleaseRundownProtection(&m_HardwareOperations);
        return FALSE;
    }
    if (queueDpc && m_DxgkInterface.DxgkCbQueueDpc != NULL)
    {
        m_DxgkInterface.DxgkCbQueueDpc(m_DxgkInterface.DeviceHandle);
    }
    ExReleaseRundownProtection(&m_HardwareOperations);
    return TRUE;
}

BOOLEAN VioGpuDod::NotifyNativeCompletedFence(_In_ UINT completedFence,
                                              _In_ UINT nodeOrdinal,
                                              _In_ UINT engineOrdinal,
                                              _In_ BOOLEAN queueDpc)
{
    if (nodeOrdinal != 0 || engineOrdinal != 0)
    {
        return FALSE;
    }
    if (completedFence == 0)
    {
        return TRUE;
    }

    DXGKARGCB_NOTIFY_INTERRUPT_DATA notify = {};
    notify.InterruptType = DXGK_INTERRUPT_DMA_COMPLETED;
    notify.DmaCompleted.SubmissionFenceId = completedFence;
    notify.DmaCompleted.NodeOrdinal = nodeOrdinal;
    notify.DmaCompleted.EngineOrdinal = engineOrdinal;
    if (!NotifyNativeSchedulerInterrupt(&notify, queueDpc))
    {
        RequestHardwareResetAtAnyIrql();
        if (ExAcquireRundownProtection(&m_HardwareOperations))
        {
            VioGpuAdapter *adapter = m_pHWDevice;
            if (adapter != NULL)
            {
                adapter->FailNativeContextAtAnyIrql(VioGpuNativeFailSiteFenceNotify);
            }
            ExReleaseRundownProtection(&m_HardwareOperations);
        }
        return FALSE;
    }
    return TRUE;
}

void VioGpuDod::NotifyNativeSubmissionCompletion(_In_ UINT fenceId,
                                                 _In_ UINT nodeOrdinal,
                                                 _In_ UINT engineOrdinal,
                                                 _In_ BOOLEAN queueDpc)
{
    UINT completedFence = 0;
    if (fenceId == 0 || nodeOrdinal != 0 || engineOrdinal != 0 ||
        !RetireNativeSubmissionFence(fenceId, &completedFence))
    {
        NotifyNativeSubmissionFault(fenceId,
                                    STATUS_GRAPHICS_GPU_EXCEPTION_ON_DEVICE,
                                    nodeOrdinal,
                                    engineOrdinal,
                                    queueDpc);
        return;
    }
    NotifyNativeCompletedFence(completedFence, nodeOrdinal, engineOrdinal, queueDpc);
}

__declspec(noinline) void VioGpuDod::NotifyNativeSubmissionFault(_In_ UINT fenceId,
                                                                 _In_ NTSTATUS status,
                                                                 _In_ UINT nodeOrdinal,
                                                                 _In_ UINT engineOrdinal,
                                                                 _In_ BOOLEAN queueDpc,
                                                                 _In_ DWORD presentSubmitStage,
                                                                 _In_ NTSTATUS presentSubmitStatus,
                                                                 _In_ DWORD presentSubmitDetail)
{
#if defined(VIOGPU_NATIVE_CONTEXT)
    if (InterlockedCompareExchange(&m_NativeSubmissionFaultDiagnosticRecorded, 1, 0) == 0)
    {
        ULONG_PTR imageBase = reinterpret_cast<ULONG_PTR>(&__ImageBase);
        ULONG_PTR returnAddress = reinterpret_cast<ULONG_PTR>(_ReturnAddress());
        ULONG_PTR callerRva = returnAddress >= imageBase ? returnAddress - imageBase : 0;
        LONG executionDiagnosticState = InterlockedCompareExchange(&m_NativePresentExecutionDiagnosticRecorded, 0, 0);
        InterlockedExchange(&m_NativeSubmissionFaultCallerRva,
                            callerRva <= MAXULONG ? static_cast<LONG>(callerRva) : 0);
        InterlockedExchange(&m_NativeSubmissionFaultExecutionDiagnosticState, executionDiagnosticState);
        InterlockedExchange(&m_NativeSubmissionFaultPresentSubmitStage, static_cast<LONG>(presentSubmitStage));
        InterlockedExchange(&m_NativeSubmissionFaultPresentSubmitStatus, static_cast<LONG>(presentSubmitStatus));
        InterlockedExchange(&m_NativeSubmissionFaultPresentSubmitDetail, static_cast<LONG>(presentSubmitDetail));
        KeMemoryBarrier();
        InterlockedExchange(&m_NativeSubmissionFaultDiagnosticRecorded, 2);
    }
#endif
    UNREFERENCED_PARAMETER(fenceId);
    UNREFERENCED_PARAMETER(status);
    UNREFERENCED_PARAMETER(nodeOrdinal);
    UNREFERENCED_PARAMETER(engineOrdinal);
    UNREFERENCED_PARAMETER(queueDpc);
    RequestHardwareResetAtAnyIrql();
#if defined(VIOGPU_NATIVE_CONTEXT)
    /* A fault invalidates every pending fence in this transport generation.
     * Do not leave failed submissions occupying the bounded tracker while
     * the scheduler is being driven into reset.  Preserve the submitted
     * endpoint so ResetFromTimeout can publish the adapter-wide reset fence. */
    InvalidateNativeFenceTracker();
#endif
    if (ExAcquireRundownProtection(&m_HardwareOperations))
    {
        VioGpuAdapter *adapter = m_pHWDevice;
        if (adapter != NULL)
        {
            adapter->FailNativeContextAtAnyIrql(VioGpuNativeFailSiteSubmissionFault);
        }
        ExReleaseRundownProtection(&m_HardwareOperations);
    }
    /* DXGK_INTERRUPT_DMA_FAULTED is reserved for the OS, not a public TDR
     * request. Reporting it can retire the scheduler's failed packet while
     * leaving our adapter-wide reset gate closed with nothing left to time
     * out. This physical engine does not implement the WDDM GPU virtual-address
     * page-fault protocol.
     * Leave the failed packet incomplete: QueryCurrentFence retains the last
     * real completion, PreemptCommand cannot acknowledge the gated engine,
     * and the scheduler's timeout invokes ResetFromTimeout/RestartFromTimeout.
     * Only the completed reset may advance the abandoned fence endpoint. */
}

void VioGpuDod::NotifyNativeSoftwareCompletion(_In_ UINT fenceId, _In_ UINT nodeOrdinal, _In_ UINT engineOrdinal)
{
    NotifyNativeSubmissionCompletion(fenceId, nodeOrdinal, engineOrdinal, TRUE);
}

BOOLEAN VioGpuDod::QueueNativeSoftwareSubmissionCompletion(_In_ UINT fenceId,
                                                           _In_ UINT nodeOrdinal,
                                                           _In_ UINT engineOrdinal)
{
    if (fenceId == 0 || nodeOrdinal != 0 || engineOrdinal != 0 || KeGetCurrentIrql() != DISPATCH_LEVEL ||
        m_DxgkInterface.DxgkCbQueueDpc == NULL)
    {
        RecordNativeCompletionDropped(fenceId);
        return FALSE;
    }

    KIRQL oldIrql;
    KeAcquireSpinLock(&m_NativeFenceLock, &oldIrql);
    UINT submitted = static_cast<UINT>(m_NativeSubmittedFence);
    BOOLEAN valid = !IsHardwareResetRequested() &&
                    !InterlockedCompareExchange(&m_NativeFenceNotificationClosed, 0, 0) &&
                    m_NativeFenceCount < VioGpuNativeFenceTrackerCapacity &&
                    (submitted == 0 || static_cast<LONG>(fenceId - submitted) > 0);
    for (UINT offset = 0; valid && offset < m_NativeFenceCount; ++offset)
    {
        UINT index = (m_NativeFenceHead + offset) % VioGpuNativeFenceTrackerCapacity;
        if (m_NativeFences[index].State != VioGpuNativeFenceFree && m_NativeFences[index].FenceId == fenceId)
        {
            valid = FALSE;
        }
    }
    if (valid)
    {
        UINT tail = (m_NativeFenceHead + m_NativeFenceCount) % VioGpuNativeFenceTrackerCapacity;
        NT_ASSERT(m_NativeFences[tail].State == VioGpuNativeFenceFree);
        m_NativeFences[tail].FenceId = fenceId;
        m_NativeFences[tail].State = VioGpuNativeFenceSoftwarePending;
        ++m_NativeFenceCount;
        InterlockedExchange(&m_NativeSubmittedFence, static_cast<LONG>(fenceId));
    }
    KeReleaseSpinLock(&m_NativeFenceLock, oldIrql);

    if (!valid)
    {
        /* Tracker full, duplicate fence, or a fence that does not advance the
         * submitted endpoint.  Whatever the reason, this completion will never
         * be reported. */
        RecordNativeCompletionDropped(fenceId);
    }
    VioGpuTraceFence(valid ? VioGpuFenceTracePagingQueue : VioGpuFenceTracePagingDrop, fenceId, submitted);
    if (valid)
    {
        /* A scheduler callback from inside SubmitCommand can reenter VidSch
         * while its paging/display locks are still held.  Dxgk's DPC is the
         * asynchronous completion boundary for software-only system work. */
        m_DxgkInterface.DxgkCbQueueDpc(m_DxgkInterface.DeviceHandle);
    }
    return valid;
}

BOOLEAN VioGpuDod::DrainNativeSoftwareSubmissionCompletionsFromDpc(void)
{
    if (KeGetCurrentIrql() != DISPATCH_LEVEL)
    {
        /* Being off DISPATCH_LEVEL means this is not the DPC that owns the
         * software completion ring, so there is nothing to drain here.  That is
         * not a hardware fault, and reporting it as one made DpcRoutine request
         * a hardware reset that nothing at runtime can clear: the only path back
         * to VioGpuHardwareActive is the recovery inside SetPowerState, so every
         * later present fails AcquireNativeSubmissionOperation with
         * STATUS_DEVICE_NOT_READY until the device is restarted. */
        return TRUE;
    }

    UINT completedFence = 0;
    KIRQL oldIrql;
    KeAcquireSpinLock(&m_NativeFenceLock, &oldIrql);
    /* A queued DPC may run after reset was requested. Leave those fences and
     * QueryCurrentFence's endpoint unchanged until the reset retires them.
     * The gate check under the tracker lock is the software barrier's
     * linearization point relative to a concurrent reset request. */
    if (IsHardwareResetRequested() || InterlockedCompareExchange(&m_NativeFenceNotificationClosed, 0, 0))
    {
        KeReleaseSpinLock(&m_NativeFenceLock, oldIrql);
        return TRUE;
    }
    for (UINT offset = 0; offset < m_NativeFenceCount; ++offset)
    {
        UINT index = (m_NativeFenceHead + offset) % VioGpuNativeFenceTrackerCapacity;
        if (m_NativeFences[index].State == VioGpuNativeFenceSoftwarePending)
        {
            m_NativeFences[index].State = VioGpuNativeFenceRetired;
        }
    }
    while (m_NativeFenceCount != 0 && m_NativeFences[m_NativeFenceHead].State == VioGpuNativeFenceRetired)
    {
        VIOGPU_NATIVE_FENCE_ENTRY *head = &m_NativeFences[m_NativeFenceHead];
        completedFence = head->FenceId;
        head->FenceId = 0;
        head->State = VioGpuNativeFenceFree;
        m_NativeFenceHead = (m_NativeFenceHead + 1) % VioGpuNativeFenceTrackerCapacity;
        --m_NativeFenceCount;
    }
    if (completedFence != 0)
    {
        InterlockedExchange(&m_NativeCompletedFence, static_cast<LONG>(completedFence));
    }
    KeReleaseSpinLock(&m_NativeFenceLock, oldIrql);

    BOOLEAN published = completedFence == 0 || NotifyNativeCompletedFence(completedFence, 0, 0, FALSE);
    if (!published)
    {
        return FALSE;
    }
    /* The drain above may have emptied the queue that a preemption is waiting
     * on.  Report it here rather than leave dxgkrnl waiting on a fence that no
     * later submission would retire. */
    return ReportDeferredNativePreemption();
}

BOOLEAN VioGpuDod::CompleteNativeSystemSubmission(_In_ UINT fenceId, _In_ UINT nodeOrdinal, _In_ UINT engineOrdinal)
{
    UINT completedFence = 0;
    if (fenceId == 0 || nodeOrdinal != 0 || engineOrdinal != 0 ||
        !RetireNativeSubmissionFence(fenceId, &completedFence))
    {
        return FALSE;
    }
    BOOLEAN published = NotifyNativeCompletedFence(completedFence, nodeOrdinal, engineOrdinal, TRUE);
    if (!published)
    {
        return FALSE;
    }
    return ReportDeferredNativePreemption();
}

BOOLEAN VioGpuDod::QueueNativePassiveWork(_Inout_ VIOGPU_NATIVE_PASSIVE_WORK *work, _In_ UINT fenceId)
{
    if (work == NULL || fenceId == 0 || work->Routine == NULL || work->CancelRoutine == NULL || work->Context == NULL ||
        work->CancelRequested == NULL || work->FenceId != 0 || work->Link.Flink != &work->Link ||
        work->Link.Blink != &work->Link ||
        InterlockedCompareExchange(&work->State, 0, 0) != VioGpuNativePassiveWorkIdle ||
        InterlockedCompareExchange(&work->Retired, 0, 0) != 0 ||
        InterlockedCompareExchange(work->CancelRequested, 0, 0) != 0)
    {
        return FALSE;
    }

    BOOLEAN queueWorker = FALSE;
    BOOLEAN inserted = FALSE;
    BOOLEAN releaseWorkerReference = FALSE;
    KIRQL oldIrql;
    KeAcquireSpinLock(&m_NativePassiveLock, &oldIrql);
    if (!m_NativePassiveClosing && !IsHardwareResetRequested() && work->FenceId == 0 &&
        work->Link.Flink == &work->Link && work->Link.Blink == &work->Link &&
        InterlockedCompareExchange(&work->State, 0, 0) == VioGpuNativePassiveWorkIdle &&
        InterlockedCompareExchange(&work->Retired, 0, 0) == 0 &&
        InterlockedCompareExchange(work->CancelRequested, 0, 0) == 0)
    {
        BOOLEAN needsWorker = !m_NativePassiveWorkerQueued && !m_NativePassiveWorkerRunning &&
                              NativePassiveDispatchReadyLocked(work);
        BOOLEAN workerReference = !needsWorker || ExAcquireRundownProtection(&m_HardwareOperations);
        if (workerReference && RecordNativeSubmissionFence(fenceId))
        {
            KeClearEvent(&m_NativePassiveIdleEvent);
            work->FenceId = fenceId;
            InterlockedExchange(&work->State, VioGpuNativePassiveWorkQueued);
            InsertTailList(&m_NativePassiveQueue, &work->Link);
            ++m_NativePassivePendingCount;
            ++m_NativeSubmitPerf.Accepted;
            if (m_NativePassivePendingCount > m_NativeSubmitPerf.PendingPeak)
            {
                m_NativeSubmitPerf.PendingPeak = m_NativePassivePendingCount;
            }
            inserted = TRUE;
            if (needsWorker)
            {
                m_NativePassiveWorkerQueued = TRUE;
                queueWorker = TRUE;
            }
        }
        else if (needsWorker && workerReference)
        {
            releaseWorkerReference = TRUE;
        }
    }
    KeReleaseSpinLock(&m_NativePassiveLock, oldIrql);

    if (releaseWorkerReference)
    {
        ExReleaseRundownProtection(&m_HardwareOperations);
    }
    if (queueWorker)
    {
        ExQueueWorkItem(&m_NativePassiveWorkItem, DelayedWorkQueue);
    }
    return inserted;
}

// Test FIFO admission without allowing Present or paging to pass in-flight Render.
BOOLEAN VioGpuDod::NativePassiveDispatchReadyLocked(VIOGPU_NATIVE_PASSIVE_WORK *incoming)
{
    UINT gpuPending = 0;
    for (PLIST_ENTRY entry = m_NativePassiveHostPending.Flink; entry != &m_NativePassiveHostPending; entry = entry->Flink)
    {
        auto work = CONTAINING_RECORD(entry, VIOGPU_NATIVE_PASSIVE_WORK, Link);
        if (InterlockedCompareExchange(&work->DisplayReleaseWait, 0, 0) == 0)
            ++gpuPending;
    }
    if (m_NativePassiveClosing || IsHardwareResetRequested() || m_NativePassiveActiveWork != NULL ||
        gpuPending >= VIOGPU_NATIVE_PIPELINE_WINDOW)
    {
        return FALSE;
    }
    VIOGPU_NATIVE_PASSIVE_WORK *next = IsListEmpty(&m_NativePassiveQueue) ? incoming
                                                                          : CONTAINING_RECORD(m_NativePassiveQueue.Flink,
                                                                                              VIOGPU_NATIVE_PASSIVE_WORK,
                                                                                              Link);
    return next != NULL && (next->PipelineEligible || gpuPending == 0);
}

// Include host-owned work and a running dispatcher in reset/close drain checks.
BOOLEAN VioGpuDod::NativePassiveIdleLocked(void)
{
    return m_NativePassiveActiveWork == NULL && !m_NativePassiveWorkerQueued && !m_NativePassiveWorkerRunning &&
           IsListEmpty(&m_NativePassiveQueue) && IsListEmpty(&m_NativePassiveHostPending);
}

// Handoff is idempotent if a fast terminal callback already retired this work.
VOID VioGpuDod::ReleaseNativePassiveDispatch(_Inout_ VIOGPU_NATIVE_PASSIVE_WORK *work)
{
    KIRQL oldIrql;
    BOOLEAN handedOff = FALSE;
    KeAcquireSpinLock(&m_NativePassiveLock, &oldIrql);
    if (work != NULL && work->PipelineEligible && m_NativePassiveActiveWork == work &&
        work->State == VioGpuNativePassiveWorkWorkerOwned)
    {
        NT_ASSERT(m_NativePassiveWorkerRunning);
        handedOff = TRUE;
        m_NativePassiveActiveWork = NULL;
        InterlockedExchange(&work->State, VioGpuNativePassiveWorkHostPending);
        InsertTailList(&m_NativePassiveHostPending, &work->Link);
        ++m_NativePassiveHostPendingCount;
        ++m_NativeSubmitPerf.PipelineHandoffs;
        if (m_NativePassiveHostPendingCount > m_NativeSubmitPerf.HostPendingPeak)
        {
            m_NativeSubmitPerf.HostPendingPeak = m_NativePassiveHostPendingCount;
        }
    }
    KeReleaseSpinLock(&m_NativePassiveLock, oldIrql);
    /* A release waiter refused only because this work was active is admissible
     * now. Retirement alone is not enough: when the handed-off work is itself
     * parked behind that waiter (same context), nothing ever retires. Resumed
     * waiters are host-pending, so they never reach this hand-off again.
     * RunNativePassiveWorker continues its loop; never free the Work reference
     * here or queue another dispatcher from inside the active dispatcher. */
    if (handedOff)
        VioGpuWddmWakeNativeImportWaiters(this);
}

/* The passive lock protects active-pointer publication and object lifetime.
 * Routine/Context/FenceId are immutable while active; State transitions and
 * queue counts use this lock. Closing is a separate volatile/interlocked value.
 * These observations are not a single transactional snapshot. Two flags from
 * other synchronization domains are not read; their reserved slots are unknown.
 * Called at most once per diagnostic-enabled apply; no list walk or ownership
 * reference is created. Access->passive is the existing admission lock order. */
__declspec(noinline) __declspec(code_seg(".text"))
VOID VioGpuDod::CaptureNativeMmioFlipDispatch(VIOGPU_MMIO_FLIP_DIAGNOSTIC *sample)
{
    sample->ReservedDisplayReleaseWait = MAXULONG;
    sample->ReservedPipelineEligible = MAXULONG;
    KIRQL irql;
    KeAcquireSpinLock(&m_NativePassiveLock, &irql);
    sample->DispatchQpc = KeQueryPerformanceCounter(NULL).QuadPart;
    sample->DispatcherQueued = m_NativePassiveWorkerQueued;
    sample->DispatcherRunning = m_NativePassiveWorkerRunning;
    sample->DispatcherClosing = m_NativePassiveClosing;
    sample->DispatcherPending = m_NativePassivePendingCount;
    sample->DispatcherHostPending = m_NativePassiveHostPendingCount;
    const auto work = m_NativePassiveActiveWork;
    if (work != NULL)
    {
        sample->ActiveWorkToken = reinterpret_cast<ULONG_PTR>(work);
        sample->ActiveWorkRoutineToken = reinterpret_cast<ULONG_PTR>(work->Routine);
        sample->ActiveWorkContextToken = reinterpret_cast<ULONG_PTR>(work->Context);
        sample->ActiveWorkState = work->State;
        sample->ActiveWorkFenceId = work->FenceId;
    }
    KeReleaseSpinLock(&m_NativePassiveLock, irql);
}

/* Caller holds the passive lock: list/active publication retains the embedded
 * Work and its immutable metadata. Context/OrderingOwners are never followed.
 * Location: 1 current, 2 queued, 3 host-pending. */
__declspec(noinline) __declspec(code_seg(".text"))
static VOID CapturePreResetWorkLocked(const VIOGPU_NATIVE_PASSIVE_WORK *work,
                                      VIOGPU_PRERESET_WORK *row, ULONG location)
{
    row->WorkToken = reinterpret_cast<ULONG_PTR>(work);
    row->RoutineToken = reinterpret_cast<ULONG_PTR>(work->Routine);
    row->ContextToken = reinterpret_cast<ULONG_PTR>(work->Context);
    row->DispatchTime100ns = work->DispatchTime100ns;
    row->State = static_cast<ULONG>(InterlockedCompareExchange(const_cast<volatile LONG *>(&work->State), 0, 0));
    row->FenceId = work->FenceId;
    row->Retired = static_cast<ULONG>(InterlockedCompareExchange(const_cast<volatile LONG *>(&work->Retired), 0, 0));
    row->DisplayReleaseWait = static_cast<ULONG>(InterlockedCompareExchange(const_cast<volatile LONG *>(&work->DisplayReleaseWait), 0, 0));
    row->PipelineEligible = work->PipelineEligible ? 1U : 0U;
    row->PayloadBytes = work->PayloadBytes;
    row->AllocationReferences = work->AllocationReferences;
    row->Location = location;
}

__declspec(noinline) __declspec(code_seg(".text"))
static VOID CapturePreResetWaitFocusLocked(const VIOGPU_NATIVE_PASSIVE_WORK *work,
                                           VIOGPU_PRERESET_SNAPSHOT *sample, ULONG rowIndex)
{
    if (work->Retired || work->FenceId == 0 ||
        (work->WaitDiagnostic.DetailFlags & (1U << 27)) == 0)
        return;
    VIOGPU_NATIVE_WAIT_DIAGNOSTIC previous = {};
    RtlCopyMemory(&previous, sample->Reserved, sizeof(previous));
    const ULONG previousRow = (previous.DetailFlags >> 24) & 7U;
    const VIOGPU_PRERESET_WORK *rows[5] = {&sample->Current, &sample->Queued[0], &sample->Queued[1],
                                         &sample->HostPending[0], &sample->HostPending[1]};
    if (previousRow != 0)
    {
        sample->SectionMask |= 32; /* multiple initialized candidates in captured rows */
        if (static_cast<LONG>(work->FenceId - rows[previousRow - 1]->FenceId) >= 0)
            return;
    }
    VIOGPU_NATIVE_WAIT_DIAGNOSTIC focus = work->WaitDiagnostic;
    focus.DetailFlags = (focus.DetailFlags & ~(7U << 24)) | (rowIndex << 24);
    RtlCopyMemory(sample->Reserved, &focus, sizeof(focus));
}

__declspec(noinline) __declspec(code_seg(".text"))
VOID VioGpuDod::CapturePreResetDispatchState(VIOGPU_PRERESET_SNAPSHOT *sample)
{
    /* Existing summary and bounded rows are successive passive-lock samples.
     * DispatchQpc/WorkQpc expose that boundary; pointers remain opaque tokens. */
    CaptureNativeMmioFlipDispatch(&sample->Dispatch);
    KIRQL irql;
    KeAcquireSpinLock(&m_NativePassiveLock, &irql);
    sample->WorkQpc = KeQueryPerformanceCounter(NULL).QuadPart;
    if (m_NativePassiveActiveWork != NULL)
    {
        CapturePreResetWorkLocked(m_NativePassiveActiveWork, &sample->Current, 1);
        sample->CurrentCaptured = 1;
        CapturePreResetWaitFocusLocked(m_NativePassiveActiveWork, sample, 1);
    }
    PLIST_ENTRY entry = m_NativePassiveQueue.Flink;
    for (; entry != &m_NativePassiveQueue && sample->QueuedCaptured < VIOGPU_PRERESET_QUEUE_LIMIT;
         entry = entry->Flink)
    {
        const auto work = CONTAINING_RECORD(entry, VIOGPU_NATIVE_PASSIVE_WORK, Link);
        CapturePreResetWorkLocked(work, &sample->Queued[sample->QueuedCaptured++], 2);
        CapturePreResetWaitFocusLocked(work, sample, 1 + sample->QueuedCaptured);
    }
    sample->QueuedTruncated = entry != &m_NativePassiveQueue ? 1U : 0U;
    entry = m_NativePassiveHostPending.Flink;
    for (; entry != &m_NativePassiveHostPending && sample->HostCaptured < VIOGPU_PRERESET_QUEUE_LIMIT;
         entry = entry->Flink)
    {
        const auto work = CONTAINING_RECORD(entry, VIOGPU_NATIVE_PASSIVE_WORK, Link);
        CapturePreResetWorkLocked(work, &sample->HostPending[sample->HostCaptured++], 3);
        CapturePreResetWaitFocusLocked(work, sample, 3 + sample->HostCaptured);
    }
    sample->HostTruncated = entry != &m_NativePassiveHostPending ? 1U : 0U;
    if (sample->QueuedTruncated || sample->HostTruncated)
    {
        VIOGPU_NATIVE_WAIT_DIAGNOSTIC focus = {};
        RtlCopyMemory(&focus, sample->Reserved, sizeof(focus));
        focus.DetailFlags |= 1U << 31;
        RtlCopyMemory(sample->Reserved, &focus, sizeof(focus));
    }
    KeReleaseSpinLock(&m_NativePassiveLock, irql);
    sample->SectionMask |= 8;
}

/* Only adapter-construction clears this latch. Claim1 is unreadable; publish2
 * makes the whole payload immutable. No allocation, wait, queue/host operation
 * or registry I/O occurs here. The validated DDI calls before requesting reset.
 * All raised-IRQL instructions, including acquire/release, stay in .text. */
__declspec(noinline) __declspec(code_seg(".text"))
VOID VioGpuDod::CaptureFirstResetEngineSnapshot(ULONG nodeOrdinal, ULONG engineOrdinal)
{
    if (InterlockedCompareExchange(&m_FirstResetEnginePublication, 1, 0) != 0)
        return;
    auto &sample = m_FirstResetEngineSnapshot;
    RtlZeroMemory(&sample, sizeof(sample));
    sample.Schema = 2;
    sample.Bytes = sizeof(sample);
    sample.Reserved0 = MAXULONG;
    sample.Flags = 1 | 2 | 4;
    sample.SectionMask = 1;
    sample.TypedOwnersUnavailable = 1;
    sample.NodeOrdinal = nodeOrdinal;
    sample.EngineOrdinal = engineOrdinal;
    sample.EntryIrql = static_cast<ULONG>(KeGetCurrentIrql());
    sample.HardwareStateBegin = static_cast<ULONG>(QueryHardwareResetState());
    sample.BeginInterrupt100ns = KeQueryInterruptTime();
    LARGE_INTEGER frequency;
    sample.BeginQpc = KeQueryPerformanceCounter(&frequency).QuadPart;
    sample.Frequency = frequency.QuadPart;
    if (sample.EntryIrql <= DISPATCH_LEVEL)
    {
        CapturePreResetFenceState(&sample);
        CapturePreResetDispatchState(&sample);
        /* Independent access-lock domain; no passive/fence lock is held.
         * Count includes detached paging workers, not only Render resumes. */
        sample.Reserved0 = VioGpuWddmReadNativeImportWorkerCount();
        if (sample.Reserved0 != MAXULONG) sample.SectionMask |= 16;
    }
    else
        sample.Flags |= 8; /* publish header-only rather than acquire a lower-IRQL lock */
    sample.HardwareStateEnd = static_cast<ULONG>(QueryHardwareResetState());
    sample.EndQpc = KeQueryPerformanceCounter(NULL).QuadPart;
    sample.EndInterrupt100ns = KeQueryInterruptTime();
    sample.Valid = 1;
    InterlockedExchange(&m_FirstResetEnginePublication, 2);
}

NTSTATUS VioGpuDod::PublishFirstResetEngineSnapshot(HANDLE deviceKey)
{
    PAGED_CODE();
    VIOGPU_PRERESET_SNAPSHOT snapshot = {};
    snapshot.Schema = 2;
    snapshot.Bytes = sizeof(snapshot);
    snapshot.Reserved0 = MAXULONG;
    if (InterlockedCompareExchange(&m_FirstResetEnginePublication, 0, 0) == 2)
        snapshot = m_FirstResetEngineSnapshot;
    UNICODE_STRING name;
    RtlInitUnicodeString(&name, L"NativeFirstResetEngineSnapshotV2");
    NTSTATUS status = ZwSetValueKey(deviceKey, &name, 0, REG_BINARY, &snapshot, sizeof(snapshot));
    /* Compatibility is derived from the SAME immutable capture. Older readers
     * never see Schema2 under V1, and old reserved bytes remain zero. */
    snapshot.Schema = 1;
    snapshot.SectionMask &= 15;
    snapshot.Reserved0 = 0;
    RtlZeroMemory(snapshot.Reserved, sizeof(snapshot.Reserved));
    RtlInitUnicodeString(&name, L"NativeFirstResetEngineSnapshotV1");
    NTSTATUS legacy = ZwSetValueKey(deviceKey, &name, 0, REG_BINARY, &snapshot, sizeof(snapshot));
    return NT_SUCCESS(status) ? legacy : status;
}

/* The caller holds g_VioGpuNativeAccessLock while the containing import link
 * is live. Work fields are protected by m_NativePassiveLock; access->passive
 * is the existing lock order used by native admission. */
__declspec(noinline) __declspec(code_seg(".text"))
VOID VioGpuDod::CaptureNativePendingOwnerWork(const VIOGPU_NATIVE_PASSIVE_WORK *work,
                                              VIOGPU_NATIVE_PENDING_OWNER *owner)
{
    if (work == NULL || owner == NULL)
        return;
    KIRQL irql;
    KeAcquireSpinLock(&m_NativePassiveLock, &irql);
    owner->WorkQpc = KeQueryPerformanceCounter(NULL).QuadPart;
    owner->WorkState = static_cast<ULONG>(InterlockedCompareExchange(const_cast<volatile LONG *>(&work->State), 0, 0));
    owner->WorkFenceId = work->FenceId;
    owner->WorkRetired = static_cast<ULONG>(InterlockedCompareExchange(const_cast<volatile LONG *>(&work->Retired), 0, 0));
    owner->DisplayReleaseWait = static_cast<ULONG>(InterlockedCompareExchange(const_cast<volatile LONG *>(&work->DisplayReleaseWait), 0, 0));
    owner->PipelineEligible = work->PipelineEligible ? 1U : 0U;
    KeReleaseSpinLock(&m_NativePassiveLock, irql);
}

BOOLEAN VioGpuDod::NeedNativeMmioFlipDiagnostic()
{
    return InterlockedCompareExchange(&m_MmioFlipSlowPublication, 0, 0) == 0 ||
           InterlockedCompareExchange(&m_MmioFlipFailurePublication, 0, 0) == 0 ||
           InterlockedCompareExchange(&m_MmioFlipPendingOwnerPublication, 0, 0) == 0;
}

/* Independent first writers: an ordinary slow frame cannot consume failure.
 * Claim=1 is never readable; release-publish=2 makes the payload immutable. */
VOID VioGpuDod::LatchNativeMmioFlipDiagnostic(const VIOGPU_MMIO_FLIP_DIAGNOSTIC *sample,
                                             const VIOGPU_MMIO_FLIP_DIAGNOSTIC *failureSample)
{
    if (sample == NULL) return;
    if (sample->TotalUsec >= 2000 && InterlockedCompareExchange(&m_MmioFlipSlowPublication, 1, 0) == 0)
    {
        m_FirstMmioFlipSlow = *sample;
        m_FirstMmioFlipSlow.Valid = 1;
        InterlockedExchange(&m_MmioFlipSlowPublication, 2);
    }
    if (sample->Status != static_cast<ULONG>(STATUS_SUCCESS) &&
        InterlockedCompareExchange(&m_MmioFlipFailurePublication, 1, 0) == 0)
    {
        m_FirstMmioFlipFailure = failureSample != NULL ? *failureSample : *sample;
        m_FirstMmioFlipFailure.Valid = 1;
        InterlockedExchange(&m_MmioFlipFailurePublication, 2);
    }
}

/* Called inside the existing destroy publisher's read/write mutex. Each
 * REG_BINARY has its schema/size/valid in the same atomic registry value;
 * a failed write cannot expose a separate stale success marker. */
NTSTATUS VioGpuDod::PublishNativeMmioFlipDiagnostics(HANDLE deviceKey)
{
    PAGED_CODE();
    VIOGPU_MMIO_FLIP_DIAGNOSTIC snapshot = {};
    snapshot.Schema = 1;
    snapshot.Bytes = sizeof(snapshot);
    if (InterlockedCompareExchange(&m_MmioFlipSlowPublication, 0, 0) == 2)
        snapshot = m_FirstMmioFlipSlow;
    UNICODE_STRING name;
    RtlInitUnicodeString(&name, L"NativeMmioFlipFirstSlowV1");
    NTSTATUS status = ZwSetValueKey(deviceKey, &name, 0, REG_BINARY, &snapshot, sizeof(snapshot));
    if (!NT_SUCCESS(status)) return status;
    RtlZeroMemory(&snapshot, sizeof(snapshot));
    snapshot.Schema = 1;
    snapshot.Bytes = sizeof(snapshot);
    if (InterlockedCompareExchange(&m_MmioFlipFailurePublication, 0, 0) == 2)
        snapshot = m_FirstMmioFlipFailure;
    RtlInitUnicodeString(&name, L"NativeMmioFlipFirstFailureV1");
    return ZwSetValueKey(deviceKey, &name, 0, REG_BINARY, &snapshot, sizeof(snapshot));
}

NTSTATUS VioGpuDod::PublishNativePendingOwnerDiagnostic(HANDLE deviceKey)
{
    PAGED_CODE();
    VIOGPU_NATIVE_PENDING_OWNER_DIAGNOSTIC snapshot = {};
    snapshot.Schema = 1;
    snapshot.Bytes = sizeof(snapshot);
    if (InterlockedCompareExchange(&m_MmioFlipPendingOwnerPublication, 0, 0) == 2)
        snapshot = m_FirstMmioFlipPendingOwners;
    UNICODE_STRING name;
    RtlInitUnicodeString(&name, L"NativeMmioFlipPendingOwnersV1");
    return ZwSetValueKey(deviceKey, &name, 0, REG_BINARY, &snapshot, sizeof(snapshot));
}

__declspec(noinline) __declspec(code_seg(".text"))
VOID VioGpuDod::LatchNativePendingOwnerDiagnostic(const VIOGPU_NATIVE_PENDING_OWNER_DIAGNOSTIC *sample)
{
    if (sample == NULL ||
        InterlockedCompareExchange(&m_MmioFlipPendingOwnerPublication, 1, 0) != 0)
        return;
    m_FirstMmioFlipPendingOwners = *sample;
    m_FirstMmioFlipPendingOwners.Valid = 1;
    KeMemoryBarrier();
    InterlockedExchange(&m_MmioFlipPendingOwnerPublication, 2);
}

/* Only by-value diagnostic scalars cross this API; the helper never follows
 * Work.Context/OrderingOwners/imports while holding the passive lock. */
__declspec(noinline) __declspec(code_seg(".text"))
VOID VioGpuDod::RecordNativeWaitDiagnostic(VIOGPU_NATIVE_PASSIVE_WORK *work,
                                          VIOGPU_NATIVE_WAIT_DIAGNOSTIC diagnostic)
{
    KIRQL irql;
    KeAcquireSpinLock(&m_NativePassiveLock, &irql);
    diagnostic.Qpc = KeQueryPerformanceCounter(NULL).QuadPart;
    work->WaitDiagnostic = diagnostic;
    KeReleaseSpinLock(&m_NativePassiveLock, irql);
}

__declspec(noinline) __declspec(code_seg(".text"))
VOID VioGpuDod::SetNativeWaitPhase(VIOGPU_NATIVE_PASSIVE_WORK *work, ULONG phase, BOOLEAN clear)
{
    KIRQL irql;
    KeAcquireSpinLock(&m_NativePassiveLock, &irql);
    if (clear) RtlZeroMemory(&work->WaitDiagnostic, sizeof(work->WaitDiagnostic));
    work->WaitDiagnostic.DetailFlags = (work->WaitDiagnostic.DetailFlags & ~15U) | (phase & 15U) | (1U << 27);
    if (!clear && work->WaitDiagnostic.ReasonMask != 0)
        work->WaitDiagnostic.DetailFlags |= 1U << 29; /* witness belongs to earlier check */
    work->WaitDiagnostic.Qpc = KeQueryPerformanceCounter(NULL).QuadPart;
    KeReleaseSpinLock(&m_NativePassiveLock, irql);
}

__declspec(noinline) __declspec(code_seg(".text"))
BOOLEAN VioGpuDod::TryResumeNativePassiveDispatch(VIOGPU_NATIVE_PASSIVE_WORK *work, ULONG *firstRefusal)
{
    KIRQL irql;
    KeAcquireSpinLock(&m_NativePassiveLock, &irql);
    UINT pending = 0;
    BOOLEAN earlier = TRUE;
    BOOLEAN orderingConflict = FALSE;
    for (PLIST_ENTRY link = m_NativePassiveHostPending.Flink; link != &m_NativePassiveHostPending; link = link->Flink)
    {
        auto entry = CONTAINING_RECORD(link, VIOGPU_NATIVE_PASSIVE_WORK, Link);
        if (entry == work)
            earlier = FALSE;
        if (entry != work && InterlockedCompareExchange(&entry->DisplayReleaseWait, 0, 0) == 0)
            ++pending;
        /* Release-waiting paging still precedes a later fill/evict of the
         * same allocation. Compare immutable sorted identities, without
         * dereferencing allocations or retaining global dispatch ownership. */
        if (earlier && work->OrderingOwnerCount != 0 && entry->OrderingOwnerCount != 0)
        {
            UINT currentOwner = 0;
            UINT previousOwner = 0;
            while (currentOwner < work->OrderingOwnerCount && previousOwner < entry->OrderingOwnerCount)
            {
                const ULONG_PTR current = reinterpret_cast<ULONG_PTR>(work->OrderingOwners[currentOwner]);
                const ULONG_PTR previous = reinterpret_cast<ULONG_PTR>(entry->OrderingOwners[previousOwner]);
                if (current == previous)
                {
                    orderingConflict = TRUE;
                    break;
                }
                if (current < previous)
                    ++currentOwner;
                else
                    ++previousOwner;
            }
        }
    }
    /* Preserve original short-circuit order, including exactly one reset read.
     * Diagnostic reports only the FIRST evaluated refusal; later gates unknown. */
    ULONG refusal = 0;
    if (orderingConflict) refusal = 1;
    else if (m_NativePassiveClosing) refusal = 2;
    else if (IsHardwareResetRequested()) refusal = 4;
    else if (m_NativePassiveActiveWork != work)
    {
        if (m_NativePassiveActiveWork != NULL) refusal = 8;
        else if (pending >= VIOGPU_NATIVE_PIPELINE_WINDOW) refusal = 16;
    }
    const BOOLEAN allowed = refusal == 0;
    if (firstRefusal != NULL) *firstRefusal = refusal;
    if (allowed)
        InterlockedExchange(&work->DisplayReleaseWait, FALSE);
    KeReleaseSpinLock(&m_NativePassiveLock, irql);
    return allowed;
}

VOID VioGpuDod::CompleteNativePassiveWork(_Inout_ VIOGPU_NATIVE_PASSIVE_WORK *work)
{
    if (work == NULL)
    {
        return;
    }

    BOOLEAN queueWorker = FALSE;
    BOOLEAN retired = FALSE;
    const ULONGLONG now = KeQueryInterruptTime();
    KIRQL oldIrql;
    KeAcquireSpinLock(&m_NativePassiveLock, &oldIrql);
    LONG state = InterlockedCompareExchange(&work->State, 0, 0);
    if (m_NativePassiveActiveWork == work && state == VioGpuNativePassiveWorkWorkerOwned)
    {
        NT_ASSERT(work->Link.Flink == &work->Link && work->Link.Blink == &work->Link);
        m_NativePassiveActiveWork = NULL;
        retired = TRUE;
    }
    else if (state == VioGpuNativePassiveWorkHostPending)
    {
        NT_ASSERT(m_NativePassiveHostPendingCount != 0);
        RemoveEntryList(&work->Link);
        InitializeListHead(&work->Link);
        --m_NativePassiveHostPendingCount;
        retired = TRUE;
    }
    if (retired)
    {
        InterlockedExchange(&work->Retired, 1);
        work->WaitDiagnostic.DetailFlags = (work->WaitDiagnostic.DetailFlags & ~15U) | VioGpuWaitTerminal;
        work->WaitDiagnostic.Qpc = KeQueryPerformanceCounter(NULL).QuadPart;
        InterlockedExchange(&work->State, VioGpuNativePassiveWorkIdle);
        ++m_NativeSubmitPerf.Retired;
        if (work->PipelineEligible)
        {
            const ULONGLONG elapsed = now - work->DispatchTime100ns;
            ++m_NativeSubmitPerf.RenderRetired;
            m_NativeSubmitPerf.RetireDuration100ns += elapsed;
            if (elapsed > m_NativeSubmitPerf.RetireDurationMax100ns)
            {
                m_NativeSubmitPerf.RetireDurationMax100ns = elapsed;
            }
        }
        if (!m_NativePassiveWorkerQueued && !m_NativePassiveWorkerRunning && NativePassiveDispatchReadyLocked())
        {
            if (ExAcquireRundownProtection(&m_HardwareOperations))
            {
                m_NativePassiveWorkerQueued = TRUE;
                queueWorker = TRUE;
            }
            else
            {
                InterlockedExchange(&m_NativePassiveClosing, TRUE);
            }
        }
    }
    if (NativePassiveIdleLocked())
    {
        KeSetEvent(&m_NativePassiveIdleEvent, IO_NO_INCREMENT, FALSE);
    }
    KeReleaseSpinLock(&m_NativePassiveLock, oldIrql);
    if (queueWorker)
    {
        ExQueueWorkItem(&m_NativePassiveWorkItem, DelayedWorkQueue);
    }
    if (retired)
        VioGpuWddmWakeNativeImportWaiters(this);
}

VIOGPU_NATIVE_PASSIVE_WORK_OWNERSHIP VioGpuDod::CancelNativePassiveWork(_Inout_ VIOGPU_NATIVE_PASSIVE_WORK *work)
{
    BOOLEAN queueWorker = FALSE;
    VIOGPU_NATIVE_PASSIVE_WORK_OWNERSHIP ownership = VioGpuNativePassiveWorkNotQueued;
    if (work == NULL)
    {
        return ownership;
    }

    KIRQL oldIrql;
    KeAcquireSpinLock(&m_NativePassiveLock, &oldIrql);
    InterlockedExchange(&work->Retired, 1);
    if (work->CancelRequested != NULL)
    {
        InterlockedExchange(work->CancelRequested, 1);
    }
    LONG state = InterlockedCompareExchange(&work->State, 0, 0);
    if (state == VioGpuNativePassiveWorkQueued)
    {
        NT_ASSERT(m_NativePassiveActiveWork != work);
        if (work->Link.Flink != &work->Link && work->Link.Blink != &work->Link)
        {
            RemoveEntryList(&work->Link);
            InitializeListHead(&work->Link);
            InterlockedExchange(&work->State, VioGpuNativePassiveWorkIdle);
            --m_NativePassivePendingCount;
            ++m_NativeSubmitPerf.CancelledQueued;
            ownership = VioGpuNativePassiveWorkRemoved;
        }
    }
    else if ((state == VioGpuNativePassiveWorkWorkerOwned && m_NativePassiveActiveWork == work) ||
             state == VioGpuNativePassiveWorkHostPending)
    {
        ownership = VioGpuNativePassiveOwnershipWorkerOwned;
    }
    if (!m_NativePassiveWorkerQueued && !m_NativePassiveWorkerRunning && NativePassiveDispatchReadyLocked() &&
        ExAcquireRundownProtection(&m_HardwareOperations))
    {
        m_NativePassiveWorkerQueued = TRUE;
        queueWorker = TRUE;
    }
    BOOLEAN idle = NativePassiveIdleLocked();
    KeReleaseSpinLock(&m_NativePassiveLock, oldIrql);
    if (idle)
    {
        KeSetEvent(&m_NativePassiveIdleEvent, IO_NO_INCREMENT, FALSE);
    }
    if (queueWorker)
    {
        ExQueueWorkItem(&m_NativePassiveWorkItem, DelayedWorkQueue);
    }
    return ownership;
}

VOID VioGpuDod::CloseNativePassiveQueue(void)
{
    LIST_ENTRY cancelled;
    InitializeListHead(&cancelled);
    InterlockedExchange(&m_NativePassiveClosing, TRUE);
    if (KeGetCurrentIrql() != PASSIVE_LEVEL)
    {
        return;
    }

    KIRQL oldIrql;
    KeAcquireSpinLock(&m_NativePassiveLock, &oldIrql);
    if (m_NativePassiveActiveWork != NULL)
    {
        VIOGPU_NATIVE_PASSIVE_WORK *active = m_NativePassiveActiveWork;
        InterlockedExchange(&active->Retired, 1);
        if (active->CancelRequested != NULL)
        {
            InterlockedExchange(active->CancelRequested, 1);
        }
    }
    for (PLIST_ENTRY entry = m_NativePassiveHostPending.Flink; entry != &m_NativePassiveHostPending;
         entry = entry->Flink)
    {
        VIOGPU_NATIVE_PASSIVE_WORK *work = CONTAINING_RECORD(entry, VIOGPU_NATIVE_PASSIVE_WORK, Link);
        InterlockedExchange(&work->Retired, 1);
        InterlockedExchange(work->CancelRequested, 1);
    }
    while (!IsListEmpty(&m_NativePassiveQueue))
    {
        PLIST_ENTRY entry = RemoveHeadList(&m_NativePassiveQueue);
        --m_NativePassivePendingCount;
        ++m_NativeSubmitPerf.CancelledQueued;
        VIOGPU_NATIVE_PASSIVE_WORK *work = CONTAINING_RECORD(entry, VIOGPU_NATIVE_PASSIVE_WORK, Link);
        InterlockedExchange(&work->Retired, 1);
        if (work->CancelRequested != NULL)
        {
            InterlockedExchange(work->CancelRequested, 1);
        }
        InterlockedExchange(&work->State, VioGpuNativePassiveWorkIdle);
        InsertTailList(&cancelled, entry);
    }
    BOOLEAN idle = NativePassiveIdleLocked();
    KeReleaseSpinLock(&m_NativePassiveLock, oldIrql);

    if (idle)
    {
        KeSetEvent(&m_NativePassiveIdleEvent, IO_NO_INCREMENT, FALSE);
    }

    while (!IsListEmpty(&cancelled))
    {
        PLIST_ENTRY entry = RemoveHeadList(&cancelled);
        InitializeListHead(entry);
        VIOGPU_NATIVE_PASSIVE_WORK *work = CONTAINING_RECORD(entry, VIOGPU_NATIVE_PASSIVE_WORK, Link);
        VIOGPU_NATIVE_PASSIVE_ROUTINE cancelRoutine = work->CancelRoutine;
        PVOID context = work->Context;
        NT_ASSERT(cancelRoutine != NULL);
        if (cancelRoutine != NULL)
        {
            cancelRoutine(context);
        }
    }
    VioGpuWddmWakeNativeImportWaiters(this);
}

BOOLEAN VioGpuDod::WaitForNativePassiveQueueIdle(void)
{
    if (KeGetCurrentIrql() != PASSIVE_LEVEL)
    {
        return FALSE;
    }

    LARGE_INTEGER timeout;
    timeout.QuadPart = -10LL * 10 * 1000 * 1000;
    if (KeWaitForSingleObject(&m_NativePassiveIdleEvent, Executive, KernelMode, FALSE, &timeout) != STATUS_SUCCESS)
    {
        return FALSE;
    }

    KIRQL oldIrql;
    KeAcquireSpinLock(&m_NativePassiveLock, &oldIrql);
    BOOLEAN idle = NativePassiveIdleLocked();
    KeReleaseSpinLock(&m_NativePassiveLock, oldIrql);
    if (idle)
    {
        ReportNativeSubmitPerf();
    }
    return idle;
}

// Emit cumulative statistics once per newly drained batch, never per submit.
VOID VioGpuDod::ReportNativeSubmitPerf(void)
{
    VIOGPU_NATIVE_SUBMIT_PERF snapshot = {};
    BOOLEAN report = FALSE;
    KIRQL oldIrql;
    KeAcquireSpinLock(&m_NativePassiveLock, &oldIrql);
    if (NativePassiveIdleLocked() && m_NativeSubmitPerf.Accepted != m_NativeSubmitPerfReported)
    {
        snapshot = m_NativeSubmitPerf;
        m_NativeSubmitPerfReported = snapshot.Accepted;
        report = TRUE;
    }
    KeReleaseSpinLock(&m_NativePassiveLock, oldIrql);
    if (report)
    {
        DbgPrintEx(DPFLTR_DEFAULT_ID,
                   DPFLTR_INFO_LEVEL,
                   "viogpu perf: window=%u accepted=%llu dispatched=%llu retired=%llu cancelled_queued=%llu\n"
                   "  render=%llu bytes=%llu refs=%llu refs_max=%u pending_peak=%u host_pending_peak=%u\n"
                   "  render_retired=%llu retire_100ns_total=%llu retire_100ns_max=%llu handoffs=%llu\n",
                   static_cast<UINT>(VIOGPU_NATIVE_PIPELINE_WINDOW),
                   snapshot.Accepted,
                   snapshot.Dispatched,
                   snapshot.Retired,
                   snapshot.CancelledQueued,
                   snapshot.RenderDispatched,
                   snapshot.RenderBytes,
                   snapshot.RenderReferences,
                   snapshot.ReferencesMax,
                   snapshot.PendingPeak,
                   snapshot.HostPendingPeak,
                   snapshot.RenderRetired,
                   snapshot.RetireDuration100ns,
                   snapshot.RetireDurationMax100ns,
                   snapshot.PipelineHandoffs);
    }
}

BOOLEAN VioGpuDod::OpenNativePassiveQueue(void)
{
    BOOLEAN opened = FALSE;
    KIRQL oldIrql;
    KeAcquireSpinLock(&m_NativePassiveLock, &oldIrql);
    if (!IsHardwareResetRequested() && IsHardwareInit() && m_pHWDevice != NULL &&
        InterlockedCompareExchange(&m_WddmDrainRequested, 0, 0) == 0 &&
        InterlockedCompareExchange(&m_WddmDrainWorkerQueued, 0, 0) == 0)
    {
        if (InterlockedCompareExchange(&m_NativePassiveClosing, 0, 0) == 0)
        {
            opened = TRUE;
        }
        else if (NativePassiveIdleLocked())
        {
            InterlockedExchange(&m_NativePassiveClosing, FALSE);
            opened = TRUE;
        }
    }
    KeReleaseSpinLock(&m_NativePassiveLock, oldIrql);
    return opened;
}

VOID VioGpuDod::RequestWddmSubmissionDrainAtAnyIrql(void)
{
    InterlockedExchange(&m_NativePassiveClosing, TRUE);
    InterlockedExchange(&m_WddmPresentClosing, TRUE);
    InterlockedExchange(&m_WddmDrainRequested, TRUE);

    if (KeGetCurrentIrql() <= DISPATCH_LEVEL)
    {
        QueueWddmSubmissionDrainWorker();
    }
    else if (m_DxgkInterface.DxgkCbQueueDpc != NULL)
    {
        m_DxgkInterface.DxgkCbQueueDpc(m_DxgkInterface.DeviceHandle);
    }
}

VOID VioGpuDod::QueueWddmSubmissionDrainWorker(void)
{
    if (KeGetCurrentIrql() > DISPATCH_LEVEL ||
        InterlockedCompareExchange(&m_WddmDrainWorkerQueued, TRUE, FALSE) != FALSE)
    {
        return;
    }

    KeClearEvent(&m_WddmDrainIdleEvent);
    if (!ExAcquireRundownProtection(&m_HardwareOperations))
    {
        InterlockedExchange(&m_WddmDrainRequested, FALSE);
        InterlockedExchange(&m_WddmDrainWorkerQueued, FALSE);
        KeSetEvent(&m_WddmDrainIdleEvent, IO_NO_INCREMENT, FALSE);
        return;
    }
    ExQueueWorkItem(&m_WddmDrainWorkItem, DelayedWorkQueue);
}

_Use_decl_annotations_ VOID VioGpuDod::WddmSubmissionDrainWorker(PVOID context)
{
    VioGpuDod *adapter = static_cast<VioGpuDod *>(context);
    if (adapter != NULL)
    {
        adapter->RunWddmSubmissionDrainWorker();
    }
}

VOID VioGpuDod::RunWddmSubmissionDrainWorker(void)
{
    NT_ASSERT(KeGetCurrentIrql() == PASSIVE_LEVEL);
    for (;;)
    {
        InterlockedExchange(&m_WddmDrainRequested, FALSE);
        CloseNativePassiveQueue();
        VioGpuWddmDrainPresentTransactions(this);
        if (IsHardwareResetRequested())
        {
            InvalidateNativeFenceTracker();
        }
        if (InterlockedCompareExchange(&m_WddmDrainRequested, 0, 0) != 0)
        {
            continue;
        }

        KeSetEvent(&m_WddmDrainIdleEvent, IO_NO_INCREMENT, FALSE);
        InterlockedExchange(&m_WddmDrainWorkerQueued, FALSE);
        if (InterlockedCompareExchange(&m_WddmDrainRequested, 0, 0) == 0)
        {
            break;
        }
        if (InterlockedCompareExchange(&m_WddmDrainWorkerQueued, TRUE, FALSE) == FALSE)
        {
            KeClearEvent(&m_WddmDrainIdleEvent);
            continue;
        }
        /* A requester already acquired a new rundown reference and queued the
         * shared work item after observing WorkerQueued == FALSE. */
        break;
    }
    ExReleaseRundownProtection(&m_HardwareOperations);
}

BOOLEAN VioGpuDod::WaitForWddmSubmissionDrain(void)
{
    if (KeGetCurrentIrql() != PASSIVE_LEVEL)
    {
        return FALSE;
    }

    for (;;)
    {
        if (InterlockedCompareExchange(&m_WddmDrainRequested, 0, 0) != 0 &&
            InterlockedCompareExchange(&m_WddmDrainWorkerQueued, 0, 0) == 0)
        {
            QueueWddmSubmissionDrainWorker();
        }
        if (InterlockedCompareExchange(&m_WddmDrainRequested, 0, 0) == 0 &&
            InterlockedCompareExchange(&m_WddmDrainWorkerQueued, 0, 0) == 0)
        {
            return TRUE;
        }
        KeWaitForSingleObject(&m_WddmDrainIdleEvent, Executive, KernelMode, FALSE, NULL);
    }
}

VOID VioGpuDod::CloseWddmPresentTransactions(void)
{
    InterlockedExchange(&m_WddmPresentClosing, TRUE);
}

BOOLEAN VioGpuDod::OpenWddmPresentTransactions(void)
{
    BOOLEAN opened = FALSE;
    KIRQL oldIrql;
    KeAcquireSpinLock(&m_WddmPresentLock, &oldIrql);
    if (!IsHardwareResetRequested() && InterlockedCompareExchange(&m_WddmDrainRequested, 0, 0) == 0 &&
        InterlockedCompareExchange(&m_WddmDrainWorkerQueued, 0, 0) == 0)
    {
        if (InterlockedCompareExchange(&m_WddmPresentClosing, 0, 0) == 0)
        {
            opened = TRUE;
        }
        else if (IsListEmpty(&m_WddmPresentTransactions))
        {
            InterlockedExchange(&m_WddmPresentClosing, FALSE);
            opened = TRUE;
        }
    }
    KeReleaseSpinLock(&m_WddmPresentLock, oldIrql);
    return opened;
}

BOOLEAN VioGpuDod::RegisterWddmPresentTransaction(_Inout_ LIST_ENTRY *link)
{
    if (link == NULL || link->Flink != link || link->Blink != link)
    {
        return FALSE;
    }

    BOOLEAN registered = FALSE;
    KIRQL oldIrql;
    KeAcquireSpinLock(&m_WddmPresentLock, &oldIrql);
    if (InterlockedCompareExchange(&m_WddmPresentClosing, 0, 0) == 0 && !IsHardwareResetRequested() &&
        link->Flink == link && link->Blink == link)
    {
        InsertTailList(&m_WddmPresentTransactions, link);
        registered = TRUE;
    }
    KeReleaseSpinLock(&m_WddmPresentLock, oldIrql);
    return registered;
}

BOOLEAN VioGpuDod::UnregisterWddmPresentTransaction(_Inout_ LIST_ENTRY *link)
{
    if (link == NULL)
    {
        return FALSE;
    }

    BOOLEAN removed = FALSE;
    KIRQL oldIrql;
    KeAcquireSpinLock(&m_WddmPresentLock, &oldIrql);
    if (link->Flink != link && link->Blink != link)
    {
        RemoveEntryList(link);
        InitializeListHead(link);
        removed = TRUE;
    }
    KeReleaseSpinLock(&m_WddmPresentLock, oldIrql);
    return removed;
}

PLIST_ENTRY VioGpuDod::PopWddmPresentTransactionForReset(void)
{
    PLIST_ENTRY link = NULL;
    KIRQL oldIrql;
    KeAcquireSpinLock(&m_WddmPresentLock, &oldIrql);
    if (!IsListEmpty(&m_WddmPresentTransactions))
    {
        link = RemoveHeadList(&m_WddmPresentTransactions);
        InitializeListHead(link);
    }
    KeReleaseSpinLock(&m_WddmPresentLock, oldIrql);
    return link;
}

_Use_decl_annotations_ VOID VioGpuDod::NativePassiveWorker(PVOID context)
{
    VioGpuDod *adapter = static_cast<VioGpuDod *>(context);
    if (adapter != NULL)
    {
        adapter->RunNativePassiveWorker();
    }
}

VOID VioGpuDod::RunNativePassiveWorker(void)
{
    KIRQL oldIrql;
    KeAcquireSpinLock(&m_NativePassiveLock, &oldIrql);
    NT_ASSERT(m_NativePassiveWorkerQueued && !m_NativePassiveWorkerRunning);
    m_NativePassiveWorkerQueued = FALSE;
    m_NativePassiveWorkerRunning = TRUE;
    for (;;)
    {
        if (!NativePassiveDispatchReadyLocked())
        {
            m_NativePassiveWorkerRunning = FALSE;
            if (NativePassiveIdleLocked())
            {
                KeSetEvent(&m_NativePassiveIdleEvent, IO_NO_INCREMENT, FALSE);
            }
            KeReleaseSpinLock(&m_NativePassiveLock, oldIrql);
            break;
        }
        PLIST_ENTRY entry = RemoveHeadList(&m_NativePassiveQueue);
        InitializeListHead(entry);
        VIOGPU_NATIVE_PASSIVE_WORK *work = CONTAINING_RECORD(entry, VIOGPU_NATIVE_PASSIVE_WORK, Link);
        --m_NativePassivePendingCount;
        m_NativePassiveActiveWork = work;
        InterlockedExchange(&work->State, VioGpuNativePassiveWorkWorkerOwned);
        work->DispatchTime100ns = KeQueryInterruptTime();
        ++m_NativeSubmitPerf.Dispatched;
        if (work->PipelineEligible)
        {
            ++m_NativeSubmitPerf.RenderDispatched;
            m_NativeSubmitPerf.RenderBytes += work->PayloadBytes;
            m_NativeSubmitPerf.RenderReferences += work->AllocationReferences;
            if (work->AllocationReferences > m_NativeSubmitPerf.ReferencesMax)
            {
                m_NativeSubmitPerf.ReferencesMax = work->AllocationReferences;
            }
        }
        KeReleaseSpinLock(&m_NativePassiveLock, oldIrql);
        work->Routine(work->Context);
        /* The routine or a fast terminal callback may have freed work. */
        KeAcquireSpinLock(&m_NativePassiveLock, &oldIrql);
    }
    ExReleaseRundownProtection(&m_HardwareOperations);
}

UINT VioGpuDod::Allocate2DResourceId(void)
{
    if (!ExAcquireRundownProtection(&m_HardwareOperations))
    {
        return 0;
    }

    VioGpuAdapter *adapter = m_pHWDevice;
    UINT resourceId = !IsHardwareResetRequested() && adapter != NULL ? adapter->Allocate2DResourceId() : 0;
    ExReleaseRundownProtection(&m_HardwareOperations);
    return resourceId;
}

BOOLEAN VioGpuDod::Release2DResourceId(_In_ UINT resourceId)
{
    if (!ExAcquireRundownProtection(&m_HardwareOperations))
    {
        return FALSE;
    }

    VioGpuAdapter *adapter = m_pHWDevice;
    BOOLEAN released = adapter != NULL && adapter->Release2DResourceId(resourceId);
    ExReleaseRundownProtection(&m_HardwareOperations);
    return released;
}

VIOGPU_HOST_CONTEXT_RESULT VioGpuDod::Create2DResourceBacking(_In_ UINT resourceId,
                                                              _In_ UINT format,
                                                              _In_ UINT width,
                                                              _In_ UINT height,
                                                              _In_ SIZE_T backingSize,
                                                              _In_reads_(entryCount) const GPU_MEM_ENTRY *entries,
                                                              _In_ UINT entryCount,
                                                              _Inout_ VIOGPU_2D_RESOURCE_STATE *resourceState,
                                                              _Inout_ ULONGLONG *resourceResetGeneration,
                                                              _In_ BOOLEAN guestBlob,
                                                              _In_ BOOLEAN nativeAhb,
                                                              _Out_opt_ VIOGPU_PRIMARY_SCANOUT_LAYOUT *nativeLayout)
{
    if (!AcquireNativeSubmissionOperation())
    {
        return VioGpuHostContextNotSubmitted;
    }

    VioGpuAdapter *adapter = m_pHWDevice;
    VIOGPU_HOST_CONTEXT_RESULT result = adapter != NULL ? adapter->Create2DResourceBacking(resourceId,
                                                                                           format,
                                                                                           width,
                                                                                           height,
                                                                                           backingSize,
                                                                                           entries,
                                                                                           entryCount,
                                                                                           resourceState,
                                                                                           resourceResetGeneration,
                                                                                           guestBlob,
                                                                                           nativeAhb,
                                                                                           nativeLayout)
                                                        : VioGpuHostContextNotSubmitted;
    ReleaseNativeSubmissionOperation();
    return result;
}

VIOGPU_HOST_CONTEXT_RESULT VioGpuDod::MapNativeAhbBlob(_In_ UINT resourceId,
                                                       _In_ ULONGLONG offset,
                                                       _In_ SIZE_T length,
                                                       _Out_ BOOLEAN *hostMapped,
                                                       _Outptr_result_bytebuffer_(length) PVOID *address)
{
    if (hostMapped == NULL || address == NULL)
    {
        return VioGpuHostContextNotSubmitted;
    }
    *hostMapped = FALSE;
    *address = NULL;
    if (!AcquireNativeSubmissionOperation())
    {
        return VioGpuHostContextNotSubmitted;
    }

    VioGpuAdapter *adapter = m_pHWDevice;
    VIOGPU_HOST_CONTEXT_RESULT result = adapter != NULL ? adapter->MapNativeAhbBlob(resourceId,
                                                                                    offset,
                                                                                    length,
                                                                                    hostMapped,
                                                                                    address)
                                                        : VioGpuHostContextNotSubmitted;
    ReleaseNativeSubmissionOperation();
    return result;
}

VIOGPU_HOST_CONTEXT_RESULT VioGpuDod::UnmapNativeAhbBlob(_In_ UINT resourceId)
{
    if (!AcquireNativeSubmissionOperation())
    {
        return VioGpuHostContextNotSubmitted;
    }

    VioGpuAdapter *adapter = m_pHWDevice;
    VIOGPU_HOST_CONTEXT_RESULT result = adapter != NULL ? adapter->UnmapNativeAhbBlob(resourceId)
                                                        : VioGpuHostContextNotSubmitted;
    ReleaseNativeSubmissionOperation();
    return result;
}

VIOGPU_HOST_CONTEXT_RESULT VioGpuDod::Destroy2DResource(_In_ UINT resourceId,
                                                        _Inout_ VIOGPU_2D_RESOURCE_STATE *resourceState,
                                                        _Inout_ ULONGLONG *resourceResetGeneration,
                                                        _Out_ BOOLEAN *released,
                                                        _In_ BOOLEAN retainIfBusy)
{
    if (released == NULL)
    {
        RecordNative2DDestroyFailure(VioGpu2DDestroyArguments, resourceId, MAXULONG, 0, 0,
                                    VioGpuHostContextNotSubmitted);
        return VioGpuHostContextNotSubmitted;
    }
    *released = FALSE;
    if (!AcquireNativeSubmissionOperation())
    {
        RecordNative2DDestroyFailure(VioGpu2DDestroyRundown, resourceId, MAXULONG, 0, 0,
                                    VioGpuHostContextNotSubmitted);
        return VioGpuHostContextNotSubmitted;
    }

    VioGpuAdapter *adapter = m_pHWDevice;
    VIOGPU_HOST_CONTEXT_RESULT result = adapter != NULL ? adapter->Destroy2DResource(resourceId,
                                                                                     resourceState,
                                                                                     resourceResetGeneration,
                                                                                     released,
                                                                                     retainIfBusy)
                                                        : VioGpuHostContextNotSubmitted;
    if (adapter == NULL)
        RecordNative2DDestroyFailure(VioGpu2DDestroyAdapter, resourceId, MAXULONG, 0, 0,
                                    VioGpuHostContextNotSubmitted);
    ReleaseNativeSubmissionOperation();
    return result;
}

BOOLEAN VioGpuDod::Reconcile2DResourceAfterReset(_Inout_ VIOGPU_2D_RESOURCE_STATE *resourceState,
                                                 _Inout_ ULONGLONG *resourceResetGeneration,
                                                 _Out_ BOOLEAN *retired)
{
    if (retired == NULL)
    {
        return FALSE;
    }
    *retired = FALSE;
    if (!ExAcquireRundownProtection(&m_HardwareOperations))
    {
        return FALSE;
    }

    VioGpuAdapter *adapter = m_pHWDevice;
    BOOLEAN valid = adapter != NULL &&
                    adapter->Reconcile2DResourceAfterReset(resourceState, resourceResetGeneration, retired);
    ExReleaseRundownProtection(&m_HardwareOperations);
    return valid;
}

VIOGPU_HOST_CONTEXT_RESULT VioGpuDod::Present2DResource(_In_ UINT resourceId,
                                                        _In_ ULONGLONG offset,
                                                        _In_ UINT width,
                                                        _In_ UINT height,
                                                        _In_ UINT x,
                                                        _In_ UINT y,
                                                        _Inout_ VIOGPU_2D_RESOURCE_STATE *resourceState,
                                                        _Inout_ ULONGLONG *resourceResetGeneration)
{
    if (!AcquireNativeSubmissionOperation())
    {
        return VioGpuHostContextNotSubmitted;
    }

    VioGpuAdapter *adapter = m_pHWDevice;
    VIOGPU_HOST_CONTEXT_RESULT result = adapter != NULL ? adapter->Present2DResource(resourceId,
                                                                                     offset,
                                                                                     width,
                                                                                     height,
                                                                                     x,
                                                                                     y,
                                                                                     resourceState,
                                                                                     resourceResetGeneration)
                                                        : VioGpuHostContextNotSubmitted;
    ReleaseNativeSubmissionOperation();
    return result;
}

VIOGPU_HOST_CONTEXT_RESULT VioGpuDod::Flush2DResource(_In_ UINT resourceId,
                                                      _In_ UINT width,
                                                      _In_ UINT height,
                                                      _Inout_ VIOGPU_2D_RESOURCE_STATE *resourceState,
                                                      _Inout_ ULONGLONG *resourceResetGeneration)
{
    if (!AcquireNativeSubmissionOperation())
    {
        return VioGpuHostContextNotSubmitted;
    }

    VioGpuAdapter *adapter = m_pHWDevice;
    VIOGPU_HOST_CONTEXT_RESULT result = adapter != NULL ? adapter->Flush2DResource(resourceId,
                                                                                   width,
                                                                                   height,
                                                                                   resourceState,
                                                                                   resourceResetGeneration)
                                                        : VioGpuHostContextNotSubmitted;
    ReleaseNativeSubmissionOperation();
    return result;
}

VOID VioGpuDod::LatchFlippedScanout(_In_ UINT resourceId, _In_ UINT width, _In_ UINT height)
{
    VioGpuAdapter *adapter = m_pHWDevice;
    if (adapter != NULL)
    {
        adapter->LatchFlippedScanout(resourceId, width, height);
    }
}

BOOLEAN VioGpuDod::IsActiveScanoutResource(_In_ UINT resourceId)
{
    VioGpuAdapter *adapter = m_pHWDevice;
    return adapter != NULL && adapter->IsActiveScanoutResource(resourceId);
}

NTSTATUS VioGpuDod::PublishPresentBlit(_In_ UINT width,
                                       _In_ UINT height,
                                       _In_ UINT sourcePitch,
                                       _In_reads_bytes_(payloadSize) const BYTE *payload,
                                       _In_ UINT payloadSize)
{
    if (!AcquireNativeSubmissionOperation())
    {
        return STATUS_DEVICE_NOT_READY;
    }

    VioGpuAdapter *adapter = m_pHWDevice;
    NTSTATUS status = adapter != NULL ? adapter->PublishPresentBlit(width, height, sourcePitch, payload, payloadSize)
                                      : STATUS_DEVICE_NOT_READY;
    ReleaseNativeSubmissionOperation();
    if (NT_SUCCESS(status))
    {
        SetUmdPresentActive();
    }
    return status;
}

BOOLEAN VioGpuDod::QueryDisplayColor(_Out_ VIOGPU_DISPLAY_COLOR_RESPONSE *caps)
{
#if (DXGKDDI_INTERFACE_VERSION >= DXGKDDI_INTERFACE_VERSION_WDDM2_3)
    InterlockedExchange(&m_ColorModeAvailable, 0);
#endif
    if (caps == NULL)
    {
        return FALSE;
    }
    RtlZeroMemory(caps, sizeof(*caps));
    if (KeGetCurrentIrql() != PASSIVE_LEVEL || !AcquireNativeSubmissionOperation())
    {
        return FALSE;
    }
    BOOLEAN result = m_pHWDevice != NULL && m_pHWDevice->QueryDisplayColor(caps);
    ReleaseNativeSubmissionOperation();
#if (DXGKDDI_INTERFACE_VERSION >= DXGKDDI_INTERFACE_VERSION_WDDM2_3)
    KIRQL oldIrql;
    KeAcquireSpinLock(&m_ColorStateLock, &oldIrql);
    m_ColorCapabilities = *caps;
    InterlockedExchange(&m_ColorModeEpoch, static_cast<LONG>(QueryNativeFenceEpoch()));
    InterlockedExchange(&m_ColorModeAvailable,
                        result && caps->generation != 0 && (caps->usable_hdr_types & VIOGPU_DISPLAY_COLOR_PQ) ? 1 : 0);
    KeReleaseSpinLock(&m_ColorStateLock, oldIrql);
#endif
    return result;
}

VIOGPU_HOST_CONTEXT_RESULT VioGpuDod::SetTargetTransform(ULONGLONG generation,
                                                         const VIOGPU_DISPLAY_TRANSFORM *transform)
{
    if (!AcquireNativeSubmissionOperation())
    {
        return VioGpuHostContextNotSubmitted;
    }
    const auto result = m_pHWDevice != NULL ? m_pHWDevice->SetTargetTransform(generation, transform)
                                            : VioGpuHostContextNotSubmitted;
    ReleaseNativeSubmissionOperation();
    return result;
}

VIOGPU_HOST_CONTEXT_RESULT VioGpuDod::SetResourceColor(_In_ const VIOGPU_SET_RESOURCE_COLOR *color)
{
    if (color == NULL || KeGetCurrentIrql() != PASSIVE_LEVEL || !AcquireNativeSubmissionOperation())
    {
        return VioGpuHostContextNotSubmitted;
    }
    VIOGPU_HOST_CONTEXT_RESULT result = m_pHWDevice != NULL ? m_pHWDevice->SetResourceColor(color)
                                                            : VioGpuHostContextNotSubmitted;
    ReleaseNativeSubmissionOperation();
    return result;
}

VIOGPU_HOST_CONTEXT_RESULT VioGpuDod::PresentColorResource(_In_ const VIOGPU_SET_RESOURCE_COLOR *color,
                                                           UINT width,
                                                           UINT height,
                                                           ULONGLONG resetGeneration,
                                                           BOOLEAN nativeAhb)
{
    if (color == NULL || KeGetCurrentIrql() != PASSIVE_LEVEL || !AcquireNativeSubmissionOperation())
    {
        return VioGpuHostContextNotSubmitted;
    }
    VIOGPU_HOST_CONTEXT_RESULT result = m_pHWDevice != NULL ? m_pHWDevice->PresentColorResource(color,
                                                                                                width,
                                                                                                height,
                                                                                                resetGeneration,
                                                                                                nativeAhb)
                                                            : VioGpuHostContextNotSubmitted;
    ReleaseNativeSubmissionOperation();
    return result;
}

VIOGPU_HOST_CONTEXT_RESULT VioGpuDod::FlushNativeScanout(_In_ UINT resourceId, _In_ UINT width, _In_ UINT height)
{
    if (!AcquireNativeSubmissionOperation())
    {
        return VioGpuHostContextNotSubmitted;
    }

    VioGpuAdapter *adapter = m_pHWDevice;
    VIOGPU_HOST_CONTEXT_RESULT result = adapter != NULL ? adapter->FlushNativeScanout(resourceId, width, height)
                                                        : VioGpuHostContextNotSubmitted;
    ReleaseNativeSubmissionOperation();
    return result;
}

VIOGPU_HOST_CONTEXT_RESULT VioGpuDod::Set2DScanout(_In_ UINT scanoutId,
                                                   _In_ UINT resourceId,
                                                   _In_ UINT width,
                                                   _In_ UINT height,
                                                   _Out_ UINT *previousResourceId,
                                                   _In_opt_ const VIOGPU_PRIMARY_SCANOUT_LAYOUT *layout,
                                                   _In_ BOOLEAN nativeResource,
                                                   _In_ BOOLEAN nativeAhb)
{
    if (previousResourceId == NULL)
    {
        return VioGpuHostContextNotSubmitted;
    }
    *previousResourceId = 0;
    if (!AcquireNativeSubmissionOperation())
    {
        return VioGpuHostContextNotSubmitted;
    }

    VioGpuAdapter *adapter = m_pHWDevice;
    VIOGPU_HOST_CONTEXT_RESULT result = adapter != NULL ? adapter->Set2DScanout(scanoutId,
                                                                                resourceId,
                                                                                width,
                                                                                height,
                                                                                previousResourceId,
                                                                                layout,
                                                                                nativeResource,
                                                                                nativeAhb)
                                                        : VioGpuHostContextNotSubmitted;
    ReleaseNativeSubmissionOperation();
    return result;
}

VIOGPU_HOST_CONTEXT_RESULT VioGpuDod::Detach2DScanoutResource(_In_ UINT resourceId, _Out_ BOOLEAN *detached)
{
    if (detached == NULL)
    {
        return VioGpuHostContextNotSubmitted;
    }
    *detached = FALSE;
    if (!AcquireNativeSubmissionOperation())
    {
        return VioGpuHostContextNotSubmitted;
    }

    VioGpuAdapter *adapter = m_pHWDevice;
    VIOGPU_HOST_CONTEXT_RESULT result = adapter != NULL ? adapter->Detach2DScanoutResource(resourceId, detached)
                                                        : VioGpuHostContextNotSubmitted;
    ReleaseNativeSubmissionOperation();
    return result;
}

BOOLEAN VioGpuDod::Query2DScanoutResource(_In_ UINT resourceId, _Out_ BOOLEAN *active)
{
    if (active == NULL)
    {
        return FALSE;
    }
    *active = FALSE;
    if (!AcquireNativeSubmissionOperation())
    {
        return FALSE;
    }

    VioGpuAdapter *adapter = m_pHWDevice;
    BOOLEAN valid = adapter != NULL && adapter->Query2DScanoutResource(resourceId, active);
    ReleaseNativeSubmissionOperation();
    return valid;
}

UINT VioGpuDod::AllocateNativeResourceId(_In_ ULONGLONG expectedResetGeneration)
{
    if (!ExAcquireRundownProtection(&m_HardwareOperations))
    {
        return 0;
    }

    VioGpuAdapter *adapter = m_pHWDevice;
    UINT resourceId = !IsHardwareResetRequested() && adapter != NULL ? adapter->AllocateNativeResourceId(expectedResetGeneration)
                                                                     : 0;
    ExReleaseRundownProtection(&m_HardwareOperations);
    return resourceId;
}
#pragma code_seg(pop)

BOOLEAN VioGpuDod::AcquireNativeContextSnapshotForAllocation(_In_ ULONGLONG requestedIova,
                                                             _In_ SIZE_T backingSize,
                                                             _In_ ULONGLONG expectedResetGeneration,
                                                             _In_ UINT expectedContextId,
                                                             _Out_ VIOGPU_NATIVE_CONTEXT_SNAPSHOT *snapshot) const
{
    if (snapshot == NULL || !ExAcquireRundownProtection(&m_HardwareOperations))
    {
        return FALSE;
    }

    VioGpuAdapter *adapter = m_pHWDevice;
    BOOLEAN acquired = !IsHardwareResetRequested() && adapter != NULL &&
                       adapter->AcquireNativeContextSnapshotForAllocation(requestedIova,
                                                                          backingSize,
                                                                          expectedResetGeneration,
                                                                          expectedContextId,
                                                                          snapshot);
    ExReleaseRundownProtection(&m_HardwareOperations);
    return acquired;
}
#endif

_IRQL_requires_max_(PASSIVE_LEVEL) VOID VioGpuDod::SetNativeAdapterLuid(_In_opt_ const LUID *adapterLuid)
{
    PAGED_CODE();
    LONG64 identity = 0;
    static_assert(sizeof(identity) == sizeof(LUID), "Windows adapter LUID width");
    if (adapterLuid != NULL)
    {
        RtlCopyMemory(&identity, adapterLuid, sizeof(identity));
    }
    InterlockedExchange64(&m_RuntimeAdapterLuid, identity);
}

#pragma code_seg(push)
#pragma code_seg()
_IRQL_requires_max_(DISPATCH_LEVEL) BOOLEAN VioGpuDod::QueryNativeContextReadiness(_Out_ PGPU_CAPSET_DRM capset,
                                                                                   _Out_opt_ UINT *capsetVersion,
                                                                                   _Out_opt_ UINT *capsetSize,
                                                                                   _Out_opt_ ULONGLONG *resetGeneration,
                                                                                   _Out_opt_ LUID *adapterLuid)
{
    if (adapterLuid != NULL)
    {
        RtlZeroMemory(adapterLuid, sizeof(*adapterLuid));
    }
    if (!ExAcquireRundownProtection(&m_HardwareOperations))
    {
        InterlockedExchange(&m_DodReadinessFailMask, VIOGPU_READINESS_FAIL_RUNDOWN);
        return FALSE;
    }

    VioGpuAdapter *adapter = m_pHWDevice;
    const BOOLEAN resetRequested = IsHardwareResetRequested();
    BOOLEAN ready = !resetRequested && adapter != NULL &&
                    adapter->QueryNativeContextReadiness(capset, capsetVersion, capsetSize, resetGeneration);
    if (ready && adapterLuid != NULL)
    {
        // Stop invalidates this before draining rundown; a racing query must
        // not return a stale identity after observing that invalidation.
        LONG64 identity = InterlockedCompareExchange64(&m_RuntimeAdapterLuid, 0, 0);
        ready = identity != 0;
        if (ready)
        {
            RtlCopyMemory(adapterLuid, &identity, sizeof(identity));
        }
    }
    /* These two conditions live in the wrapper, so a refusal here leaves the
     * adapter-level mask at zero and looks like "the adapter never objected". */
    LONG dodMask = 0;
    if (!ready)
    {
        if (resetRequested)
        {
            dodMask |= VIOGPU_READINESS_FAIL_RESET_REQUESTED;
        }
        if (adapter == NULL)
        {
            dodMask |= VIOGPU_READINESS_FAIL_NO_HW_DEVICE;
        }
    }
    InterlockedExchange(&m_DodReadinessFailMask, dodMask);
    ExReleaseRundownProtection(&m_HardwareOperations);
    return ready;
}
#pragma code_seg(pop)

_IRQL_requires_max_(PASSIVE_LEVEL) BOOLEAN VioGpuDod::QueryNativeSurfaceCapabilities(
    _Out_ ULONGLONG *resetGeneration, _Out_ UINT *capabilities)
{
    PAGED_CODE();
    if (resetGeneration == NULL || capabilities == NULL) return FALSE;
    *resetGeneration = 0; *capabilities = 0;
    if (!ExAcquireRundownProtection(&m_HardwareOperations)) return FALSE;
    VioGpuAdapter *adapter = m_pHWDevice;
    GPU_CAPSET_DRM capset = {};
    ULONGLONG generation = 0;
    BOOLEAN ready = IsDriverActive() && !IsHardwareResetRequested() && adapter != NULL &&
        adapter->QueryNativeContextReadiness(&capset, NULL, NULL, &generation) && generation != 0;
    UINT supported = 0;
#if defined(VIOGPU_NATIVE_CONTEXT)
    if (ready && IsNativeAhbScanoutEnabled() && adapter->SupportsNativeBlt())
        supported = VIOGPU_WDDM_NATIVE_SURFACE_CAP_BLT;
    if (ready) ready = adapter->NativeBltResetCurrent(generation);
#endif
    ready = ready && IsDriverActive() && !IsHardwareResetRequested() &&
        InterlockedCompareExchange64(&m_RuntimeAdapterLuid, 0, 0) != 0;
    if (ready) { *resetGeneration = generation; *capabilities = supported; }
    ExReleaseRundownProtection(&m_HardwareOperations);
    return ready;
}

NTSTATUS VioGpuDod::CreateNativeContext(_Inout_ VIOGPU_NATIVE_CONTEXT_REGISTRATION *context,
                                        _In_ ULONGLONG expectedResetGeneration)
{
    if (!ExAcquireRundownProtection(&m_HardwareOperations))
    {
        return STATUS_DEVICE_NOT_READY;
    }

    VioGpuAdapter *adapter = m_pHWDevice;
    NTSTATUS status = !IsHardwareResetRequested() && adapter != NULL ? adapter->CreateNativeContext(context,
                                                                                                    expectedResetGeneration)
                                                                     : STATUS_DEVICE_NOT_READY;
    ExReleaseRundownProtection(&m_HardwareOperations);
    return status;
}

NTSTATUS VioGpuDod::DestroyNativeContext(_Inout_ VIOGPU_NATIVE_CONTEXT_REGISTRATION *context, _Out_ BOOLEAN *released)
{
    if (released == NULL)
    {
        return STATUS_INVALID_PARAMETER;
    }
    *released = FALSE;
    if (!ExAcquireRundownProtection(&m_HardwareOperations))
    {
        return STATUS_DEVICE_NOT_READY;
    }

    VioGpuAdapter *adapter = m_pHWDevice;
    NTSTATUS status = !IsHardwareResetRequested() && adapter != NULL ? adapter->DestroyNativeContext(context, released)
                                                                     : STATUS_DEVICE_NOT_READY;
    ExReleaseRundownProtection(&m_HardwareOperations);
    return status;
}

NTSTATUS VioGpuDod::DispatchIoRequest(_In_ ULONG VidPnSourceId, _In_ VIDEO_REQUEST_PACKET *pVideoRequestPacket)
{
    PAGED_CODE();

    UNREFERENCED_PARAMETER(VidPnSourceId);
    UNREFERENCED_PARAMETER(pVideoRequestPacket);

    DbgPrint(TRACE_LEVEL_VERBOSE, ("---> %s\n", __FUNCTION__));
    return STATUS_SUCCESS;
}

PCHAR
DbgDevicePowerString(__in DEVICE_POWER_STATE Type)
{
    PAGED_CODE();

    switch (Type)
    {
        case PowerDeviceUnspecified:
            return "PowerDeviceUnspecified";
        case PowerDeviceD0:
            return "PowerDeviceD0";
        case PowerDeviceD1:
            return "PowerDeviceD1";
        case PowerDeviceD2:
            return "PowerDeviceD2";
        case PowerDeviceD3:
            return "PowerDeviceD3";
        case PowerDeviceMaximum:
            return "PowerDeviceMaximum";
        default:
            return "UnKnown Device Power State";
    }
}

PCHAR
DbgPowerActionString(__in POWER_ACTION Type)
{
    PAGED_CODE();

    switch (Type)
    {
        case PowerActionNone:
            return "PowerActionNone";
        case PowerActionReserved:
            return "PowerActionReserved";
        case PowerActionSleep:
            return "PowerActionSleep";
        case PowerActionHibernate:
            return "PowerActionHibernate";
        case PowerActionShutdown:
            return "PowerActionShutdown";
        case PowerActionShutdownReset:
            return "PowerActionShutdownReset";
        case PowerActionShutdownOff:
            return "PowerActionShutdownOff";
        case PowerActionWarmEject:
            return "PowerActionWarmEject";
        default:
            return "UnKnown Device Power State";
    }
}

NTSTATUS VioGpuDod::SetPowerState(_In_ ULONG HardwareUid,
                                  _In_ DEVICE_POWER_STATE DevicePowerState,
                                  _In_ POWER_ACTION ActionType,
                                  _In_ BOOLEAN acquirePostDisplayOwnership)
{
    PAGED_CODE();

    UNREFERENCED_PARAMETER(ActionType);
    NTSTATUS Status = STATUS_SUCCESS;

    DbgPrint(TRACE_LEVEL_FATAL,
             ("---> %s HardwareUid = 0x%x ActionType = %s DevicePowerState = %s AdapterPowerState = %s\n",
              __FUNCTION__,
              HardwareUid,
              DbgPowerActionString(ActionType),
              DbgDevicePowerString(DevicePowerState),
              DbgDevicePowerString(m_AdapterPowerState)));

    if (HardwareUid == DISPLAY_ADAPTER_HW_ID)
    {
        BOOLEAN resetRecovery = FALSE;
        if (DevicePowerState == PowerDeviceD0)
        {
            if (acquirePostDisplayOwnership && m_DxgkInterface.DxgkCbAcquirePostDisplayOwnership)
            {
                Status = m_DxgkInterface.DxgkCbAcquirePostDisplayOwnership(m_DxgkInterface.DeviceHandle,
                                                                           &m_SystemDisplayInfo);
            }

            if (!NT_SUCCESS(Status))
            {
                DbgPrint(TRACE_LEVEL_FATAL,
                         ("DxgkCbAcquirePostDisplayOwnership failed with status 0x%X Width = %d\n",
                          Status,
                          m_SystemDisplayInfo.Width));
                VioGpuDbgBreak();
                return Status;
            }

            if (m_AdapterPowerState == PowerDeviceD3)
            {
                DXGKARG_SETVIDPNSOURCEVISIBILITY Visibility;
                Visibility.VidPnSourceId = D3DDDI_ID_ALL;
                Visibility.Visible = FALSE;
                SetVidPnSourceVisibility(&Visibility);
            }

            LONG resetState = InterlockedCompareExchange(&m_HardwareResetState,
                                                         VioGpuHardwareRecovering,
                                                         VioGpuHardwareResetRequested);
            if (resetState == VioGpuHardwareResetRequested)
            {
                resetRecovery = TRUE;
                // Consume the any-IRQL reset notification after owning the
                // recovery state. A concurrent reset changes it back to
                // ResetRequested and prevents the final publish below.
#if defined(VIOGPU_NATIVE_CONTEXT)
                RequestWddmSubmissionDrainAtAnyIrql();
                if (!WaitForWddmSubmissionDrain())
                {
                    InterlockedCompareExchange(&m_HardwareResetState,
                                               VioGpuHardwareResetRequested,
                                               VioGpuHardwareRecovering);
                    return STATUS_DEVICE_NOT_READY;
                }
#endif
                /* ResetDevice is an any-IRQL fault notification: it requests
                 * another reset and closes the outer interrupt gate. Calling
                 * it after claiming Recovering prevents the new capset query
                 * from completing. Use checked D3 teardown to retire the old
                 * transport while preserving our recovery claim. A real fault
                 * during teardown still requests a reset and fails closed. */
                Status = m_pHWDevice->SetPowerState(&m_DeviceInfo, PowerDeviceD3, &m_CurrentMode);
                if (!NT_SUCCESS(Status))
                {
                    InterlockedCompareExchange(&m_HardwareResetState,
                                               VioGpuHardwareResetRequested,
                                               VioGpuHardwareRecovering);
                    return Status;
                }
            }
            else if (resetState != VioGpuHardwareActive)
            {
                return STATUS_DEVICE_NOT_READY;
            }
        }

#if defined(VIOGPU_NATIVE_CONTEXT)
        if (DevicePowerState == PowerDeviceD1 || DevicePowerState == PowerDeviceD2 || DevicePowerState == PowerDeviceD3)
        {
            RequestHardwareResetAtAnyIrql();
            if (!WaitForWddmSubmissionDrain())
            {
                return STATUS_DEVICE_NOT_READY;
            }
        }
#endif

        Status = m_pHWDevice->SetPowerState(&m_DeviceInfo, DevicePowerState, &m_CurrentMode);
        if (!NT_SUCCESS(Status) && resetRecovery)
        {
            InterlockedCompareExchange(&m_HardwareResetState, VioGpuHardwareResetRequested, VioGpuHardwareRecovering);
        }
#if defined(VIOGPU_NATIVE_CONTEXT)
        if (!NT_SUCCESS(Status) && (DevicePowerState == PowerDeviceD1 || DevicePowerState == PowerDeviceD2 ||
                                    DevicePowerState == PowerDeviceD3))
        {
            /* Present publication was closed before the fallible transport
             * transition.  Keep the outer gate closed until D0 recovery can
             * rebuild one coherent hardware epoch. */
            RequestHardwareResetAtAnyIrql();
        }
#endif
        if (NT_SUCCESS(Status) && DevicePowerState == PowerDeviceD0)
        {
            if (resetRecovery)
            {
#if defined(VIOGPU_NATIVE_CONTEXT)
                if (!WaitForNativePassiveQueueIdle())
                {
                    InterlockedCompareExchange(&m_HardwareResetState,
                                               VioGpuHardwareResetRequested,
                                               VioGpuHardwareRecovering);
                    return STATUS_DEVICE_NOT_READY;
                }
                InterlockedExchange(&m_HardwareResetCallerRva, 0);
                InterlockedExchange(&m_HardwareResetFirstCallerRva, 0);
#endif
                if (InterlockedCompareExchange(&m_HardwareResetState, VioGpuHardwareActive, VioGpuHardwareRecovering) !=
                    VioGpuHardwareRecovering)
                {
                    return STATUS_DEVICE_NOT_READY;
                }
            }
            else if (InterlockedCompareExchange(&m_HardwareResetState, VioGpuHardwareActive, VioGpuHardwareActive) !=
                     VioGpuHardwareActive)
            {
                return STATUS_DEVICE_NOT_READY;
            }
#if defined(VIOGPU_NATIVE_CONTEXT)
            if (resetRecovery)
            {
                /* Both publication gates remain closed here, so no new node
                 * fence can enter between reset retirement and queue reopen. */
                CompleteNativeFenceReset();
            }
            if (!OpenNativePassiveQueue() || !OpenWddmPresentTransactions())
            {
                RequestWddmSubmissionDrainAtAnyIrql();
                RequestHardwareResetAtAnyIrql();
                return STATUS_DEVICE_NOT_READY;
            }
            /* Old paging owners can exit after StartWorkThread while the
             * outer adapter is still Recovering, so their submission-gated
             * wake is refused. Power transition ownership keeps m_pHWDevice
             * alive here; rearm only after Active and both queues reopen. */
            m_pHWDevice->ResumeDeferredScanoutRefresh();
#endif
        }
        if (NT_SUCCESS(Status))
        {
            m_AdapterPowerState = DevicePowerState;
        }
        return Status;
    }
    return STATUS_SUCCESS;
}

NTSTATUS VioGpuDod::ResetFromTimeout(void)
{
    PAGED_CODE();

    /* TDR is an adapter-wide barrier.  Close the native transport before
     * publishing any new fence endpoint; StopNativeContextTransport also
     * invalidates every context/allocation generation and drains the queue. */
    InterlockedExchange(&m_HardwareResetState, VioGpuHardwareResetRequested);
#if defined(VIOGPU_NATIVE_CONTEXT)
    RequestWddmSubmissionDrainAtAnyIrql();
    if (!WaitForWddmSubmissionDrain())
    {
        return STATUS_DEVICE_NOT_READY;
    }
#endif
    if (!ExAcquireRundownProtection(&m_HardwareOperations))
    {
        return STATUS_DEVICE_NOT_READY;
    }

    VioGpuAdapter *adapter = m_pHWDevice;
    if (adapter == NULL)
    {
        ExReleaseRundownProtection(&m_HardwareOperations);
        return STATUS_DEVICE_NOT_READY;
    }

    adapter->ResetDevice();
    NTSTATUS status = adapter->SetPowerState(&m_DeviceInfo, PowerDeviceD3, &m_CurrentMode);
#if defined(VIOGPU_NATIVE_CONTEXT)
    /* StopNativeContextTransport has now drained every submitter that could
     * append to the tracker.  Discard pending entries only after that barrier. */
    InvalidateNativeFenceTracker();
#endif
    if (NT_SUCCESS(status))
    {
        m_AdapterPowerState = PowerDeviceD3;
#if defined(VIOGPU_NATIVE_CONTEXT)
        /* Only a completed hardware reset may advance the scheduler fence. */
        CompleteNativeFenceReset();
#endif
    }
    ExReleaseRundownProtection(&m_HardwareOperations);
    return status;
}

NTSTATUS VioGpuDod::RestartFromTimeout(void)
{
    PAGED_CODE();

    if (!ExAcquireRundownProtection(&m_HardwareOperations))
    {
        return STATUS_DEVICE_NOT_READY;
    }
    if (m_pHWDevice == NULL)
    {
        ExReleaseRundownProtection(&m_HardwareOperations);
        return STATUS_DEVICE_NOT_READY;
    }

    /* POST display handoff belongs to StartDevice or the OS's D0 power
     * callback. TDR has already released the old display resources and is
     * asking this adapter to rebuild its own transport. Calling the POST
     * callback from RestartFromTimeout can reject that context and abort
     * recovery before StartNativeContextTransport is reached. Preserve the
     * checked D0 state machine, using the retained mode without POST handoff. */
    NTSTATUS status = SetPowerState(DISPLAY_ADAPTER_HW_ID, PowerDeviceD0, PowerActionNone, FALSE);
    if (!NT_SUCCESS(status))
    {
        /* Keep all later DDI entry points fail-closed so a partial restart
         * cannot be mistaken for an Active transport generation. */
        InterlockedExchange(&m_HardwareResetState, VioGpuHardwareResetRequested);
    }
    ExReleaseRundownProtection(&m_HardwareOperations);
    return status;
}

NTSTATUS VioGpuDod::QueryChildRelations(_Out_writes_bytes_(ChildRelationsSize) DXGK_CHILD_DESCRIPTOR *pChildRelations,
                                        _In_ ULONG ChildRelationsSize)
{
    PAGED_CODE();

    DbgPrint(TRACE_LEVEL_VERBOSE, ("---> %s\n", __FUNCTION__));
    VIOGPU_ASSERT(pChildRelations != NULL);

    ULONG ChildRelationsCount = (ChildRelationsSize / sizeof(DXGK_CHILD_DESCRIPTOR)) - 1;
    VIOGPU_ASSERT(ChildRelationsCount <= MAX_CHILDREN);

    static_assert(VioGpuVotInternal == D3DKMDT_VOT_INTERNAL, "child descriptor output technology");
    static_assert(VioGpuVotHdmi == D3DKMDT_VOT_HDMI, "child descriptor output technology");
    static_assert(VioGpuVotDisplayPortExternal == D3DKMDT_VOT_DISPLAYPORT_EXTERNAL,
                  "child descriptor output technology");
    static_assert(VioGpuHpdAlwaysConnected == HpdAwarenessAlwaysConnected, "child descriptor HPD awareness");
    static_assert(VioGpuHpdInterruptible == HpdAwarenessInterruptible, "child descriptor HPD awareness");
    const VioGpuChildDescriptor descriptor = VioGpuChildDescriptorFor(m_ChildDescriptorMode);

    for (UINT ChildIndex = 0; ChildIndex < ChildRelationsCount; ++ChildIndex)
    {
        pChildRelations[ChildIndex].ChildDeviceType = TypeVideoOutput;
        /* The crosvm scanout is fixed for the life of the device: there is no
         * hot-plug to interrupt on.  Declaring HpdAwarenessInterruptible made
         * Windows wait for a DxgkCbIndicateChildStatus that only ever arrives
         * from the VIRTIO_GPU_EVENT_DISPLAY config-change handler, and this
         * host never raises that event -- so QueryChildStatus was polled once
         * at boot, answered Connected, and the monitor was still never built:
         * no 1AF4 entry under GraphicsDrivers\Connectivity, a VidPn committed
         * with the source inactive, and DxgkDdiSetVidPnSourceAddress never
         * called, which is a black scanout with no presents. */
        /* Interruptible modes answer the port driver's enumeration-time
         * QueryChildStatus as connected instead (see child_descriptor.h). */
        pChildRelations[ChildIndex].ChildCapabilities.HpdAwareness = static_cast<DXGK_CHILD_DEVICE_HPD_AWARENESS>(
                                                                                                            descriptor.HpdAwareness);
        pChildRelations[ChildIndex].ChildCapabilities.Type.VideoOutput.InterfaceTechnology = static_cast<D3DKMDT_VIDEO_OUTPUT_TECHNOLOGY>(
                                                                                                            descriptor.InterfaceTechnology);
        pChildRelations[ChildIndex].ChildCapabilities.Type.VideoOutput.MonitorOrientationAwareness = D3DKMDT_MOA_NONE;
        pChildRelations[ChildIndex].ChildCapabilities.Type.VideoOutput.SupportsSdtvModes = FALSE;
        pChildRelations[ChildIndex].AcpiUid = 0;
        pChildRelations[ChildIndex].ChildUid = ChildIndex;
    }

#if defined(VIOGPU_NATIVE_CONTEXT)
    RecordNativeActivationChild(VioGpuActivationChildRelations,
                                STATUS_SUCCESS,
                                ChildRelationsCount,
                                static_cast<UINT>(m_ChildDescriptorMode),
                                descriptor.InterfaceTechnology,
                                descriptor.HpdAwareness);
#endif
#if (DXGKDDI_INTERFACE_VERSION >= DXGKDDI_INTERFACE_VERSION_WDDM2_3)
    if (m_pHWDevice != NULL && !IsRenderOnly())
    {
        m_pHWDevice->RequestColorConnectionRefresh();
    }
#endif
    DbgPrint(TRACE_LEVEL_VERBOSE, ("<--- %s\n", __FUNCTION__));
    return STATUS_SUCCESS;
}

NTSTATUS VioGpuDod::QueryChildStatus(_Inout_ DXGK_CHILD_STATUS *pChildStatus, _In_ BOOLEAN NonDestructiveOnly)
{
    PAGED_CODE();

    DbgPrint(TRACE_LEVEL_VERBOSE, ("---> %s\n", __FUNCTION__));
    UNREFERENCED_PARAMETER(NonDestructiveOnly);
    VIOGPU_ASSERT(pChildStatus != NULL);
    VIOGPU_ASSERT(pChildStatus->ChildUid < MAX_CHILDREN);

    NTSTATUS status;
    switch (pChildStatus->Type)
    {
        case StatusConnection:
            {
                pChildStatus->HotPlug.Connected = IsDriverActive();
#if (DXGKDDI_INTERFACE_VERSION >= DXGKDDI_INTERFACE_VERSION_WDDM2_3)
                pChildStatus->HotPlug.Connected &= InterlockedCompareExchange(&m_ColorMonitorConnected, 0, 0) != 0;
#endif
#if defined(VIOGPU_NATIVE_CONTEXT)
                CountDisplayEvent(8);
                RecordDisplayValue(9, pChildStatus->HotPlug.Connected ? 1 : 0);
#endif
                status = STATUS_SUCCESS;
                break;
            }

        case StatusRotation:
            {
                DbgPrint(TRACE_LEVEL_ERROR,
                         ("Child status being queried for StatusRotation even though D3DKMDT_MOA_NONE was reported"));
                status = STATUS_INVALID_PARAMETER;
                break;
            }

        default:
            {
                DbgPrint(TRACE_LEVEL_WARNING, ("Unknown pChildStatus->Type (0x%I64x) requested.", pChildStatus->Type));
                status = STATUS_NOT_SUPPORTED;
                break;
            }
    }
#if defined(VIOGPU_NATIVE_CONTEXT)
    RecordNativeActivationChild(VioGpuActivationChildStatus,
                                status,
                                pChildStatus->ChildUid,
                                static_cast<UINT>(pChildStatus->Type),
                                pChildStatus->Type == StatusConnection && pChildStatus->HotPlug.Connected ? 1U : 0U,
                                NonDestructiveOnly ? 1U : 0U);
#endif
    return status;
}

NTSTATUS VioGpuDod::QueryDeviceDescriptor(_In_ ULONG ChildUid, _Inout_ DXGK_DEVICE_DESCRIPTOR *pDeviceDescriptor)
{
    PAGED_CODE();

    DbgPrint(TRACE_LEVEL_VERBOSE, ("---> %s\n", __FUNCTION__));
    VIOGPU_ASSERT(pDeviceDescriptor != NULL);
    VIOGPU_ASSERT(ChildUid < MAX_CHILDREN);
    PBYTE edid = NULL;

    edid = m_pHWDevice->GetEdidData();
    const ULONG edidSize = m_pHWDevice->GetEdidDataSize();
#if defined(VIOGPU_NATIVE_CONTEXT)
    CountDisplayEvent(10);
    RecordDisplayValue(11, edid != NULL ? 1 : 0);
#endif

    const ULONG requestedOffset = pDeviceDescriptor->DescriptorOffset;
    const ULONG requestedLength = pDeviceDescriptor->DescriptorLength;
    NTSTATUS status;
    if (!edid)
    {
        status = STATUS_GRAPHICS_CHILD_DESCRIPTOR_NOT_SUPPORTED;
    }
    else if (pDeviceDescriptor->DescriptorOffset < edidSize)
    {
        ULONG len = min(pDeviceDescriptor->DescriptorLength, (edidSize - pDeviceDescriptor->DescriptorOffset));
        RtlCopyMemory(pDeviceDescriptor->DescriptorBuffer, (edid + pDeviceDescriptor->DescriptorOffset), len);
        pDeviceDescriptor->DescriptorLength = len;
        status = STATUS_SUCCESS;
    }
    else
    {
        status = STATUS_MONITOR_NO_MORE_DESCRIPTOR_DATA;
    }
#if defined(VIOGPU_NATIVE_CONTEXT)
    RecordNativeActivationChild(VioGpuActivationChildDescriptor,
                                status,
                                ChildUid,
                                requestedOffset,
                                requestedLength,
                                edidSize);
#endif
    DbgPrint(TRACE_LEVEL_VERBOSE, ("<--- %s\n", __FUNCTION__));
    return status;
}

NTSTATUS VioGpuDod::GetScanLine(_Inout_ DXGKARG_GETSCANLINE *pGetScanLine)
{
    PAGED_CODE();
    if (pGetScanLine == NULL || pGetScanLine->VidPnTargetId != 0 || !IsDriverActive() || !IsHardwareInit() ||
        !m_CurrentMode.Flags.FrameBufferIsActive || m_CurrentMode.Flags.SourceNotVisible)
    {
        return STATUS_DEVICE_NOT_READY;
    }

    KIRQL oldIrql;
    KeAcquireSpinLock(&m_CrtcTimingLock, &oldIrql);
    const VIOGPU_DISPLAY_TIMING timing = m_CrtcTiming;
    const LONGLONG epoch = m_CrtcEpoch;
    const LONGLONG period = m_CrtcPeriodTicks;
    const bool armed = InterlockedCompareExchange(&m_CrtcVsyncTimerArmed, 0, 0) != 0;
    const LONGLONG nextDue = m_CrtcNextDueTicks;
    const LONGLONG now = KeQueryPerformanceCounter(NULL).QuadPart;
    KeReleaseSpinLock(&m_CrtcTimingLock, oldIrql);
    if (period <= 0 || now < epoch)
    {
        return STATUS_DEVICE_NOT_READY;
    }
    // Armed scanout follows the SAME QPC deadline grid as the one-shot timer.
    // Callback arrival may be late; rebasing the raster on that arrival while
    // keeping the next timer deadline fixed shortens this reported frame.
    // nextDue is a blanking boundary even before a delayed DPC advances it.
    // Disabled interrupts retain the existing free-running epoch behavior.
    ULONGLONG position = static_cast<ULONGLONG>(now - epoch) % period;
    if (armed)
    {
        if (nextDue <= 0)
        {
            return STATUS_DEVICE_NOT_READY; // Arm has not published its grid yet.
        }
        if (now >= nextDue)
        {
            position = static_cast<ULONGLONG>(now - nextDue) % period;
        }
        else
        {
            const ULONGLONG until = static_cast<ULONGLONG>(nextDue - now) % period;
            position = until == 0 ? 0 : static_cast<ULONGLONG>(period) - until;
        }
    }
    const UINT line = static_cast<UINT>((position * timing.TotalHeight) / period);
    const UINT scanLine = (line + timing.Height) % timing.TotalHeight;
    pGetScanLine->InVerticalBlank = scanLine >= timing.Height;
    pGetScanLine->ScanLine = scanLine;
    return STATUS_SUCCESS;
}

NTSTATUS VioGpuDod::SetCrtcTiming(const VIOGPU_DISPLAY_TIMING &timing)
{
    PAGED_CODE();
    /* Validate before the running timer is touched. The division below is by
     * timing.PixelClock, so a zero clock bugchecks outright, and a degenerate
     * raster yields a zero period that cannot advance the frame deadline.
     * Either outcome silently removes the only vertical blank this adapter has,
     * and the compositor then stops presenting to it altogether (the failure
     * this software vblank exists to prevent). Refuse such a timing and leave
     * the previous one running. */
    if (!VioGpuTimingValid(timing))
    {
        /* CommitVidPn disarms the timer before it calls here, so returning now
         * would leave the source without a vertical blank exactly as the
         * unvalidated division used to. Re-arm the timing that is still stored
         * before refusing, so this function's contract holds on every exit:
         * when it returns, the armed timer matches the stored timing. */
        if (InterlockedCompareExchange(&m_CrtcVsyncEnabled, 0, 0))
        {
            KIRQL restoreIrql;
            KeAcquireSpinLock(&m_CrtcTimingLock, &restoreIrql);
            const bool restorable = m_CrtcPeriodTicks > 0;
            KeReleaseSpinLock(&m_CrtcTimingLock, restoreIrql);
            if (restorable)
            {
                (VOID)ArmCrtcVsyncTimer();
            }
        }
        return STATUS_INVALID_PARAMETER;
    }
    KIRQL oldIrql;
    KeAcquireSpinLock(&m_CrtcTimingLock, &oldIrql);
    const VIOGPU_DISPLAY_TIMING previousTiming = m_CrtcTiming;
    const LONGLONG previousPeriod = m_CrtcPeriodTicks;
    KeReleaseSpinLock(&m_CrtcTimingLock, oldIrql);
    DisarmCrtcVsyncTimer();
    LARGE_INTEGER frequency;
    const LARGE_INTEGER now = KeQueryPerformanceCounter(&frequency);
    KeAcquireSpinLock(&m_CrtcTimingLock, &oldIrql);
    m_CrtcTiming = timing;
    ++m_CrtcVblankCadence.ModeChanges;
    m_CrtcPeriodTicks = (frequency.QuadPart * timing.TotalWidth * timing.TotalHeight) / timing.PixelClock;
    m_CrtcEpoch = now.QuadPart;
    KeReleaseSpinLock(&m_CrtcTimingLock, oldIrql);
    if (InterlockedCompareExchange(&m_CrtcVsyncEnabled, 0, 0) == 0)
    {
        return STATUS_SUCCESS;
    }
    const NTSTATUS status = ArmCrtcVsyncTimer();
    if (!NT_SUCCESS(status))
    {
        /* Arming failed after the old timer was already stopped. Put the timing
         * that was running back and re-arm it: a refused mode change must not
         * cost the caller its vertical blank, because nothing else restores it
         * and the desktop would stay black with no error anywhere. */
        KeAcquireSpinLock(&m_CrtcTimingLock, &oldIrql);
        m_CrtcTiming = previousTiming;
        m_CrtcPeriodTicks = previousPeriod;
        m_CrtcEpoch = KeQueryPerformanceCounter(NULL).QuadPart;
        KeReleaseSpinLock(&m_CrtcTimingLock, oldIrql);
        if (previousPeriod > 0)
        {
            (VOID)ArmCrtcVsyncTimer();
        }
    }
    return status;
}

NTSTATUS VioGpuDod::ArmCrtcVsyncTimer(void)
{
    PAGED_CODE();
    ExAcquireFastMutex(&m_CrtcTimerMutex);
    KIRQL oldIrql;
    KeAcquireSpinLock(&m_CrtcTimingLock, &oldIrql);
    if (InterlockedExchange(&m_CrtcVsyncTimerArmed, 1) == 1)
    {
        KeReleaseSpinLock(&m_CrtcTimingLock, oldIrql);
        ExReleaseFastMutex(&m_CrtcTimerMutex);
        return STATUS_SUCCESS;
    }
    // Publish the arm transition and invalidate the previous mode's grid
    // atomically with respect to GetScanLine. The new grid is set below.
    m_CrtcNextDueTicks = 0;
    ++m_CrtcVblankCadence.ArmCount;
    KeReleaseSpinLock(&m_CrtcTimingLock, oldIrql);
    m_CrtcVsyncTimer = ExAllocateTimer(VioGpuCrtcVsyncDpcRoutine, this, EX_TIMER_HIGH_RESOLUTION);
    if (m_CrtcVsyncTimer == NULL)
    {
        InterlockedExchange(&m_CrtcVsyncTimerArmed, 0);
        ExReleaseFastMutex(&m_CrtcTimerMutex);
        return STATUS_INSUFFICIENT_RESOURCES;
    }
    LARGE_INTEGER frequency;
    const LARGE_INTEGER now = KeQueryPerformanceCounter(&frequency);
    KeAcquireSpinLock(&m_CrtcTimingLock, &oldIrql);
    /* The division below is by m_CrtcTiming.PixelClock, and this is reached
     * directly from ControlInterrupt and
     * CommitVidPn -- not only through SetCrtcTiming -- so it cannot lean on the
     * validation there. A zero clock would bugcheck here; a zero QPC period
     * would endlessly rearm without advancing a frame deadline. Refuse rather
     * than report an armed timer that delivers no vertical blank. */
    const bool usableTiming = VioGpuTimingValid(m_CrtcTiming);
    const LONGLONG period = usableTiming ? static_cast<LONGLONG>(VioGpuTimingPeriod100ns(m_CrtcTiming)) : 0;
    if (period > 0)
    {
        m_CrtcPeriodTicks = (frequency.QuadPart * m_CrtcTiming.TotalWidth * m_CrtcTiming.TotalHeight) /
                            m_CrtcTiming.PixelClock;
        m_CrtcEpoch = now.QuadPart;
        m_CrtcNextDueTicks = now.QuadPart + m_CrtcPeriodTicks;
    }
    const LONGLONG initialDelay = period > 0 && m_CrtcPeriodTicks > 0
                                    ? VioGpuVsyncDelay100ns(now.QuadPart, m_CrtcNextDueTicks, frequency.QuadPart)
                                    : 0;
    KeReleaseSpinLock(&m_CrtcTimingLock, oldIrql);
    if (initialDelay <= 0)
    {
        ExDeleteTimer(m_CrtcVsyncTimer, TRUE, TRUE, NULL);
        m_CrtcVsyncTimer = NULL;
        InterlockedExchange(&m_CrtcVsyncTimerArmed, 0);
        ExReleaseFastMutex(&m_CrtcTimerMutex);
        return STATUS_INVALID_PARAMETER;
    }
    RearmCrtcVsyncTimer(m_CrtcVsyncTimer);
    ExReleaseFastMutex(&m_CrtcTimerMutex);
    return STATUS_SUCCESS;
}

BOOLEAN VioGpuDod::CrtcVsyncDue(void)
{
    LARGE_INTEGER frequency;
    const LONGLONG now = KeQueryPerformanceCounter(&frequency).QuadPart;
    KIRQL oldIrql;
    KeAcquireSpinLock(&m_CrtcTimingLock, &oldIrql);
    const LONGLONG dueAt = m_CrtcNextDueTicks;
    const LONGLONG period = m_CrtcPeriodTicks;
    const BOOLEAN due = VioGpuVsyncDue(now, m_CrtcPeriodTicks, &m_CrtcNextDueTicks);
    ++m_CrtcVblankCadence.CallbackCount;
    if (due)
    {
        ++m_CrtcVblankCadence.DueCount;
        const ULONGLONG late = static_cast<ULONGLONG>(now) - static_cast<ULONGLONG>(dueAt);
        if (late > m_CrtcVblankCadence.MaxLatenessTicks)
        {
            m_CrtcVblankCadence.MaxLatenessTicks = late;
        }
        if (late >= static_cast<ULONGLONG>(period))
        {
            ++m_CrtcVblankCadence.ResyncCount;
            m_CrtcVblankCadence.MissedWholePeriods += late / period;
            // Count actual deadline advance beyond this one delivered period.
            // Grid-preserving skips lose whole periods, never fractional phase.
            const ULONGLONG skippedTicks = static_cast<ULONGLONG>(m_CrtcNextDueTicks) -
                                           static_cast<ULONGLONG>(dueAt) - static_cast<ULONGLONG>(period);
            m_CrtcVblankCadence.ResyncPhaseTicks += skippedTicks;
        }
    }
    else if (period <= 0 || now >= dueAt)
    {
        // Legacy field also covers an unrepresentable future grid deadline.
        ++m_CrtcVblankCadence.InvalidPeriodCount;
    }
    else
    {
        ++m_CrtcVblankCadence.EarlyCount;
    }
    KeReleaseSpinLock(&m_CrtcTimingLock, oldIrql);
    /* A late vsync delays every compositor frame that waits on it. */
    if (due && frequency.QuadPart > 0 &&
        static_cast<ULONGLONG>(now) - static_cast<ULONGLONG>(dueAt) >
            static_cast<ULONGLONG>(frequency.QuadPart / 1000))
    {
        CountDisplayEvent(VioGpuVsyncLateOver1ms);
    }
    return due;
}

VOID VioGpuDod::RearmCrtcVsyncTimer(_In_ PEX_TIMER timer)
{
    if (InterlockedCompareExchange(&m_CrtcVsyncTimerArmed, 0, 0) == 0)
    {
        return;
    }
    LARGE_INTEGER frequency;
    const LONGLONG now = KeQueryPerformanceCounter(&frequency).QuadPart;
    KIRQL oldIrql;
    KeAcquireSpinLock(&m_CrtcTimingLock, &oldIrql);
    const LONGLONG delay = VioGpuVsyncDelay100ns(now, m_CrtcNextDueTicks, frequency.QuadPart);
    KeReleaseSpinLock(&m_CrtcTimingLock, oldIrql);
    if (delay > 0)
    {
        // Rearm only this callback's Timer argument, never the adapter's
        // replaceable pointer. ExDeleteTimer disables new operations before
        // waiting for callbacks; Timer stays valid until this callback returns.
        // A concurrent delete either cancels this set or makes it a no-op.
        // Do not acquire m_CrtcTimerMutex here: deletion waits while holding it.
        (VOID)ExSetTimer(timer, -delay, 0, NULL);
    }
}

VOID VioGpuDod::DisarmCrtcVsyncTimer(void)
{
    PAGED_CODE();
    ExAcquireFastMutex(&m_CrtcTimerMutex);
    KIRQL oldIrql;
    KeAcquireSpinLock(&m_CrtcTimingLock, &oldIrql);
    if (InterlockedExchange(&m_CrtcVsyncTimerArmed, 0) == 0)
    {
        KeReleaseSpinLock(&m_CrtcTimingLock, oldIrql);
        ExReleaseFastMutex(&m_CrtcTimerMutex);
        return;
    }
    ++m_CrtcVblankCadence.DisarmCount;
    KeReleaseSpinLock(&m_CrtcTimingLock, oldIrql);
    // Cancel AND wait at APC_LEVEL while holding the fast mutex (supported
    // by ExDeleteTimer with Wait=TRUE); neither a queued nor an executing
    // callback may access the adapter/timing after a mode change or teardown.
    ExDeleteTimer(m_CrtcVsyncTimer, TRUE, TRUE, NULL);
    m_CrtcVsyncTimer = NULL;
    ExReleaseFastMutex(&m_CrtcTimerMutex);
}

NTSTATUS VioGpuDod::ControlInterrupt(_In_ DXGK_INTERRUPT_TYPE interruptType, _In_ BOOLEAN enableInterrupt)
{
    PAGED_CODE();

    switch (interruptType)
    {
        case DXGK_INTERRUPT_DMA_COMPLETED:
        case DXGK_INTERRUPT_DMA_PREEMPTED:
        case DXGK_INTERRUPT_DMA_FAULTED:
            break;

        case DXGK_INTERRUPT_CRTC_VSYNC:
        case DXGK_INTERRUPT_CRTC_VSYNC_WITH_MULTIPLANE_OVERLAY:
#if (DXGKDDI_INTERFACE_VERSION >= DXGKDDI_INTERFACE_VERSION_WDDM2_3)
        case DXGK_INTERRUPT_CRTC_VSYNC_WITH_MULTIPLANE_OVERLAY2:
#endif
        case DXGK_INTERRUPT_DISPLAYONLY_VSYNC:
            /* Dxgkrnl enables the CRTC vertical-blank interrupt for every D3D
             * device that asks for vsync on a display-capable adapter, and that
             * is the only adapter-scoped call the Direct3D device-creation path
             * makes which this driver did not model.  Refusing it returned
             * STATUS_NOT_SUPPORTED, which is not a status DxgkDdiControlInterrupt
             * may return: dxgkrnl reports "Driver returned an invalid NTSTATUS
             * code" and fails the device creation, so no D3D device could ever
             * open on this adapter.  The virtual scanout has no hardware
             * vblank, so a timer supplies one for as long as dxgkrnl
             * asks for the interrupt.  Merely recording the request was not
             * enough: with no vblank ever reported,
             * D3DKMTWaitForVerticalBlankEvent returned STATUS_TIMEOUT on every
             * call and the desktop compositor stopped presenting to this
             * adapter after its first few frames, freezing the last composed
             * frame on the scanout. */
            InterlockedExchange(&m_CrtcVsyncEnabled, enableInterrupt ? 1 : 0);
            if (enableInterrupt)
            {
                if (!NT_SUCCESS(ArmCrtcVsyncTimer()))
                {
                    InterlockedExchange(&m_CrtcVsyncEnabled, 0);
                    return STATUS_NOT_IMPLEMENTED;
                }
            }
            else
            {
                DisarmCrtcVsyncTimer();
            }
            return STATUS_SUCCESS;

        default:
            /* Report an unmodelled type with a status this DDI is allowed to
             * return, and publish it so it stays visible. */
            RecordNativeControlInterruptDiagnostic(static_cast<ULONG>(interruptType), enableInterrupt ? 1U : 0U);
            return STATUS_INVALID_PARAMETER;
    }

    if (!IsDriverActive() || !IsHardwareInit() || m_pHWDevice == NULL)
    {
        return STATUS_DEVICE_NOT_READY;
    }
    return m_pHWDevice->ControlInterrupt(enableInterrupt);
}

#if defined(VIOGPU_NATIVE_CONTEXT)
static NTSTATUS VioGpuQueryNativeDriverCaps(_In_ CONST DXGKARG_QUERYADAPTERINFO *queryAdapterInfo,
                                            _In_ BOOLEAN pointerEnabled,
                                            _In_ BOOLEAN renderOnly)
{
    /* The GPU engine topology and scheduler contract describe the render
     * engine, which exists in both the render-only and the display
     * registration.  Publishing them only for render-only left a display-mode
     * adapter advertising zero processing nodes, so dxgkrnl could not form a
     * valid node ordinal and CreateContext failed STATUS_INVALID_PARAMETER,
     * while Direct3D found no feature levels to bind.  Select the reply extent
     * from the buffer dxgkrnl actually supplied instead of from the mode:
     * WDDMVersion, SchedulingCaps and GpuEngineTopology all sit inside the
     * 528-byte Win7 prefix, while PreemptionCaps and SupportPerEngineTDR do
     * not and stay gated on the full structure. */
    const BOOLEAN fullCaps = queryAdapterInfo->OutputDataSize >= sizeof(DXGK_DRIVERCAPS);
    ULONG requiredSize = fullCaps ? (ULONG)sizeof(DXGK_DRIVERCAPS) : VIOGPU_WIN7_DRIVERCAPS_SIZE;
    if (queryAdapterInfo->OutputDataSize < requiredSize)
    {
        DbgPrint(TRACE_LEVEL_ERROR,
                 ("QueryAdapterInfo output size (0x%u) is smaller than the required DXGK_DRIVERCAPS size (0x%u)\n",
                  queryAdapterInfo->OutputDataSize,
                  requiredSize));
        return STATUS_BUFFER_TOO_SMALL;
    }

    DXGK_DRIVERCAPS *driverCaps = static_cast<DXGK_DRIVERCAPS *>(queryAdapterInfo->pOutputData);
    RtlZeroMemory(driverCaps, requiredSize);
    driverCaps->WDDMVersion = DXGKDDI_WDDMv2;
#if (DXGKDDI_INTERFACE_VERSION >= DXGKDDI_INTERFACE_VERSION_WDDM2_3) && defined(VIOGPU_REPORT_WDDM2_3)
    /* Separate experiment only. The Advanced Color DDIs and color caps are
     * selected by the 2.3 interface and DDI presence; reporting driver model
     * 2.3 additionally makes dxgkrnl validate the WDDM 2.1-2.3 mandatory
     * feature sets, which this physical-mode driver does not claim. */
    driverCaps->WDDMVersion = DXGKDDI_WDDMv2_3;
    /* A display adapter may claim 2.3 only while the MPO3 flip DDI is really
     * registered. dxgkrnl 10.0.26100 derives three things from the reported
     * model and that one slot (disassembled 2026-09-17):
     *   - IsLegacyDisplayStateSynchronization() is FALSE for WDDMVersion >=
     *     0x2300, with no check of the slot;
     *   - on that non-legacy path DxgkDestroyAllocationInternal calls
     *     DisableMPOPlanes(source, TRUE), which walks from plane 0 (dxgkrnl
     *     normalizes MaxOverlayPlanes to 1 for a non-MPO driver) and, because
     *     every single-plane present records plane 0 as enabled, calls
     *     DxgkDdiSetVidPnSourceAddressWithMultiPlaneOverlay3 through an
     *     unchecked pointer when DWM destroys the scanned-out primary;
     *   - every other MPO3 caller (SetVidPnSourceVisibility, the CDD primary
     *     present, SetTimingsFromVidPn) is gated on the slot being non-NULL.
     * Unarmed, the slot is empty, so 2.3 was a promise the table does not keep
     * and the guest bugchecked (0x3B, PC 0, dwm.exe) whenever the Android
     * display attached and DWM rebuilt its primary. 2.2 still satisfies the
     * WDDM 2.2+ requirement Advanced Color was reported for, and keeps dxgkrnl
     * on legacy synchronization, where DisableMPOPlanes starts at plane 1 and
     * never reaches the slot. Render-only registers no display DDIs and has no
     * primary to destroy, so it is unchanged. */
    if (!renderOnly && !VioGpuWddmIsMpo3Registration())
    {
        driverCaps->WDDMVersion = DXGKDDI_WDDMv2_2;
    }
#endif
    driverCaps->HighestAcceptableAddress.QuadPart = (ULONG64)-1;

    if (pointerEnabled && !renderOnly)
    {
        driverCaps->MaxPointerWidth = POINTER_SIZE;
        driverCaps->MaxPointerHeight = POINTER_SIZE;
        driverCaps->PointerCaps.Color = 1;
        driverCaps->PointerCaps.MaskedColor = 1;
    }

    /* WDDM 2.0 requires FlipOnVSyncMmIo on a display adapter: without it
     * dxgkrnl fails to create the render adapter and adapter start ends in
     * StartAdapter_AddAdapterFailed.  An earlier registration advertised the
     * cap while DxgkDdiSetVidPnSourceAddress still accepted only a PASSIVE_LEVEL
     * mode change, so every composed frame was refused and the desktop stayed
     * black.  Flips are now accepted at DIRQL: the flipped primary is reported
     * by the next CRTC vsync and bound to the Host scanout by the display
     * worker, because the virtqueue round trip must run at PASSIVE_LEVEL. */
    if (!renderOnly)
    {
        driverCaps->FlipCaps.FlipOnVSyncMmIo = 1;
        /* One RGB plane, advertised only while the one-shot overlay probe is
         * armed. Without any overlay plane dxgkrnl has no independent-flip path
         * and every frame -- fullscreen included -- goes through DWM, which is
         * the measured ~13 ms that halves the delivered rate. The flip itself is
         * still refused by CheckMultiPlaneOverlaySupport3, so this only lets the
         * OS ask the question. */
        if (VioGpuWddmIsOverlayProbeRegistration())
        {
            driverCaps->MaxOverlays = 1;
            driverCaps->SupportMultiPlaneOverlay = 1;
        }
        /* Measured 2026-09-17: NativeDisplayPresentCalls = 576441 with
         * NativeDisplayPresentRejectFlags = 0, so every present arrived as a
         * pure Blt (Flags.Value == 1, Blt set) and NativeDisplayFlipPresentCalls
         * stayed 0 -- the desktop runs in blt model and each DWM frame costs a
         * full-surface copy inside the guest. SupportDirectFlip is the cap that
         * lets dxgkrnl flip DWM's composition surface instead, and it is
         * mandatory for a full graphics driver; the segment must also carry
         * DXGK_SEGMENTFLAGS.DirectFlip (see QuerySegment). MaxQueuedFlipOnVSync
         * is the depth dxgkrnl may queue: one, matching the single scanout the
         * Host binds per vsync. */
        driverCaps->SupportDirectFlip = 1;
        driverCaps->MaxQueuedFlipOnVSync = 1;
    }
    driverCaps->SchedulingCaps.MultiEngineAware = 1;
    /* Physical-mode WDDM2 retains the allocation/patch-list scheduler.
     * Native Context has no Host primitive for preempting an in-flight command. */
    driverCaps->SchedulingCaps.PreemptionAware = 0;
    /* Command cancellation remains optional and unadvertised. Updating the
     * interface version does not add a host cancellation primitive. */
    driverCaps->SchedulingCaps.CancelCommandAware = 0;
    driverCaps->GpuEngineTopology.NbAsymetricProcessingNodes = 1;
    /* This is a physical-mode WDDM2 engine. VidMm owns the guest aperture
     * pages and the allocation/patch lists; Turnip/virgl own host GPU VA.
     * Neither GpuMmu nor IoMmu may be advertised without the corresponding
     * guest page-table and virtual-submit DDIs. */
    driverCaps->MemoryManagementCaps.VirtualAddressingSupported = 0;
    driverCaps->MemoryManagementCaps.GpuMmuSupported = 0;
    driverCaps->MemoryManagementCaps.IoMmuSupported = 0;

    if (fullCaps)
    {
        driverCaps->PreemptionCaps.GraphicsPreemptionGranularity = D3DKMDT_GRAPHICS_PREEMPTION_DMA_BUFFER_BOUNDARY;
        driverCaps->PreemptionCaps.ComputePreemptionGranularity = D3DKMDT_COMPUTE_PREEMPTION_DMA_BUFFER_BOUNDARY;
        driverCaps->SupportPerEngineTDR = 1;
    }

    DbgPrintEx(DPFLTR_DEFAULT_ID,
               DPFLTR_INFO_LEVEL,
               "viogpu Native DriverCaps: size=%u wddm=0x%04X renderOnly=%u nodes=%u pointerCaps=0x%08X\n",
               requiredSize,
               driverCaps->WDDMVersion,
               renderOnly,
               driverCaps->GpuEngineTopology.NbAsymetricProcessingNodes,
               driverCaps->PointerCaps.Value);
    return STATUS_SUCCESS;
}
#endif

NTSTATUS VioGpuDod::QueryAdapterInfo(_In_ CONST DXGKARG_QUERYADAPTERINFO *pQueryAdapterInfo)
{
    PAGED_CODE();

    VIOGPU_ASSERT(pQueryAdapterInfo != NULL);
    DbgPrint(TRACE_LEVEL_VERBOSE, ("---> %s\n", __FUNCTION__));

    NTSTATUS status;

    switch (pQueryAdapterInfo->Type)
    {
#if (DXGKDDI_INTERFACE_VERSION >= DXGKDDI_INTERFACE_VERSION_WDDM2_3)
        case DXGKQAITYPE_QUERYCOLORIMETRYOVERRIDES:
            {
                if (pQueryAdapterInfo->pInputData == NULL || pQueryAdapterInfo->pOutputData == NULL ||
                    pQueryAdapterInfo->InputDataSize != sizeof(DXGK_QUERYCOLORIMETRYOVERRIDESIN) ||
                    pQueryAdapterInfo->OutputDataSize < sizeof(DXGK_COLORIMETRY))
                {
                    return STATUS_INVALID_PARAMETER;
                }
                const auto input = static_cast<const DXGK_QUERYCOLORIMETRYOVERRIDESIN *>(pQueryAdapterInfo->pInputData);
                if (input->TargetId != 0 || IsRenderOnly())
                {
                    return STATUS_NOT_SUPPORTED;
                }
                auto output = static_cast<DXGK_COLORIMETRY *>(pQueryAdapterInfo->pOutputData);
                RtlZeroMemory(output, sizeof(*output));
                VIOGPU_DISPLAY_COLOR_RESPONSE caps = {};
                if (QueryDisplayColor(&caps) && IsNativeHdrModeAvailable())
                {
                    // WDK requires a complete override or an entirely zero
                    // structure. Unknown luminance cannot form an override.
                    if (caps.min_luminance == MAXULONG || caps.max_luminance == MAXULONG ||
                        caps.max_average_luminance == MAXULONG || caps.max_luminance == 0 ||
                        caps.max_average_luminance == 0 || caps.min_luminance >= caps.max_luminance ||
                        caps.max_average_luminance > caps.max_luminance)
                    {
                        return STATUS_SUCCESS;
                    }
                    output->FormatBitDepths.Rgb = D3DKMDT_BITS_PER_COMPONENT_08 | D3DKMDT_BITS_PER_COMPONENT_10;
                    output->StandardColorimetryFlags.BT2020RGB = 1;
                    output->StandardColorimetryFlags.ST2084 = 1;
                    // These are the virtual BT.2020/D65 transport endpoint,
                    // in EDID 10-bit xy units, NOT measured panel primaries.
                    // Android owns the final transport-to-panel gamut mapping.
                    output->RedPoint = {725, 299};
                    output->GreenPoint = {174, 816};
                    output->BluePoint = {134, 47};
                    output->WhitePoint = {320, 337};
                    output->MinLuminance = caps.min_luminance;
                    output->MaxLuminance = caps.max_luminance;
                    output->MaxFullFrameLuminance = caps.max_average_luminance;
                }
                return STATUS_SUCCESS;
            }
#endif
#if (DXGKDDI_INTERFACE_VERSION >= DXGKDDI_INTERFACE_VERSION_WDDM2_6)
        case DXGKQAITYPE_WDDMDEVICECAPS:
            {
                if (pQueryAdapterInfo->OutputDataSize < sizeof(DXGK_WDDMDEVICECAPS))
                {
                    status = STATUS_BUFFER_TOO_SMALL;
                    break;
                }

                DXGK_WDDMDEVICECAPS *pWddmDeviceCaps = (DXGK_WDDMDEVICECAPS *)pQueryAdapterInfo->pOutputData;
                RtlZeroMemory(pWddmDeviceCaps, pQueryAdapterInfo->OutputDataSize);
                /* The Native Context target is compiled against the Win8 DDI
                 * table, but deliberately reports the legacy WDDM profile
                 * until the WDDM 1.2 mandatory feature set is implemented. */
#if defined(VIOGPU_NATIVE_CONTEXT)
                pWddmDeviceCaps->WDDMVersion = DXGKDDI_WDDMv1;
#else
                pWddmDeviceCaps->WDDMVersion = DXGKDDI_WDDMv1_2;
#endif
                DbgPrintEx(DPFLTR_DEFAULT_ID,
                           DPFLTR_INFO_LEVEL,
                           "viogpu WddmDeviceCaps: wddm=0x%04X\n",
                           pWddmDeviceCaps->WDDMVersion);
                status = STATUS_SUCCESS;
                break;
            }
#endif

#if (DXGKDDI_INTERFACE_VERSION >= DXGKDDI_INTERFACE_VERSION_WDDM2_9)
        case DXGKQAITYPE_PHYSICAL_MEMORY_CAPS:
            {
                if (pQueryAdapterInfo->OutputDataSize < sizeof(DXGK_PHYSICAL_MEMORY_CAPS))
                {
                    status = STATUS_BUFFER_TOO_SMALL;
                    break;
                }

                DXGK_PHYSICAL_MEMORY_CAPS *pPhysicalMemoryCaps = (DXGK_PHYSICAL_MEMORY_CAPS *)pQueryAdapterInfo->pOutputData;
                RtlZeroMemory(pPhysicalMemoryCaps, pQueryAdapterInfo->OutputDataSize);
                pPhysicalMemoryCaps->HighestVisibleAddress.QuadPart = -1LL;
                status = STATUS_SUCCESS;
                break;
            }

        case DXGKQAITYPE_IOMMU_CAPS:
            {
                if (pQueryAdapterInfo->OutputDataSize < sizeof(DXGK_IOMMU_CAPS))
                {
                    status = STATUS_BUFFER_TOO_SMALL;
                    break;
                }

                DXGK_IOMMU_CAPS *pIommuCaps = (DXGK_IOMMU_CAPS *)pQueryAdapterInfo->pOutputData;
                RtlZeroMemory(pIommuCaps, pQueryAdapterInfo->OutputDataSize);
                status = STATUS_SUCCESS;
                break;
            }
#endif

        case DXGKQAITYPE_DRIVERCAPS:
            {
#if defined(VIOGPU_NATIVE_CONTEXT)
                status = VioGpuQueryNativeDriverCaps(pQueryAdapterInfo, IsPointerEnabled(), IsRenderOnly());
#if (DXGKDDI_INTERFACE_VERSION >= DXGKDDI_INTERFACE_VERSION_WDDM2_3)
                VIOGPU_DISPLAY_COLOR_RESPONSE colorCaps = {};
                /* DRIVERCAPS is queried once, at adapter start. Nothing has
                 * attached a Surface yet, so QueryDisplayColor fails and the
                 * admission gate publishes zero transform caps for the life of
                 * the adapter -- while the monitor link claim, which *is*
                 * re-queried after admission, goes on to promise
                 * Wide/HighColorSpace. The OS will not engage wide colour with
                 * only one half of that pair, which is the shape of the empty
                 * topology measured on 2026-09-16. These caps describe what
                 * this build implements, not what the Host has admitted this
                 * second, so publish them statically; the trial bit keeps the
                 * old admission-gated behaviour available for bisection. */
                if (NT_SUCCESS(status) && !IsRenderOnly() &&
                    pQueryAdapterInfo->OutputDataSize >= sizeof(DXGK_DRIVERCAPS) &&
                    (HdrTrialTransformCaps() || (QueryDisplayColor(&colorCaps) && IsNativeHdrModeAvailable())))
                {
                    auto driverCaps = static_cast<DXGK_DRIVERCAPS *>(pQueryAdapterInfo->pOutputData);
                    driverCaps->ColorTransformCaps.Gamma_Dxgi1 = 1;
                    driverCaps->ColorTransformCaps.Transform_3x4Matrix = 1;
                    driverCaps->ColorTransformCaps.Transform_3x4Matrix_WideColor = 1;
                    driverCaps->ColorTransformCaps.Transform_3x4Matrix_HighColor = 1;
                }
#endif
#else
                if (pQueryAdapterInfo->OutputDataSize < sizeof(DXGK_DRIVERCAPS))
                {
                    status = STATUS_BUFFER_TOO_SMALL;
                    DbgPrint(TRACE_LEVEL_ERROR,
                             ("pQueryAdapterInfo->OutputDataSize (0x%u) is smaller than sizeof(DXGK_DRIVERCAPS) "
                              "(0x%u)\n",
                              pQueryAdapterInfo->OutputDataSize,
                              sizeof(DXGK_DRIVERCAPS)));
                    break;
                }

                DXGK_DRIVERCAPS *pDriverCaps = (DXGK_DRIVERCAPS *)pQueryAdapterInfo->pOutputData;
                RtlZeroMemory(pDriverCaps, pQueryAdapterInfo->OutputDataSize);
                pDriverCaps->WDDMVersion = DXGKDDI_WDDMv1_2;
                pDriverCaps->HighestAcceptableAddress.QuadPart = (ULONG64)-1;

                if (IsPointerEnabled())
                {
                    pDriverCaps->MaxPointerWidth = POINTER_SIZE;
                    pDriverCaps->MaxPointerHeight = POINTER_SIZE;
                    pDriverCaps->PointerCaps.Color = 1;
                    pDriverCaps->PointerCaps.MaskedColor = 1;
                }
                pDriverCaps->SupportNonVGA = TRUE;
                pDriverCaps->SupportSmoothRotation = TRUE;
                DbgPrintEx(DPFLTR_DEFAULT_ID,
                           DPFLTR_INFO_LEVEL,
                           "viogpu DriverCaps: wddm=0x%04X vga=%u nonVga=%u smoothRotation=%u pointerCaps=0x%08X\n",
                           pDriverCaps->WDDMVersion,
                           IsVgaDevice(),
                           pDriverCaps->SupportNonVGA,
                           pDriverCaps->SupportSmoothRotation,
                           pDriverCaps->PointerCaps.Value);
                DbgPrint(TRACE_LEVEL_VERBOSE, ("<--- %s 1\n", __FUNCTION__));
                status = STATUS_SUCCESS;
#endif
                break;
            }

        default:
            {
                DbgPrint(TRACE_LEVEL_VERBOSE, ("<--- %s\n", __FUNCTION__));
                status = STATUS_NOT_SUPPORTED;
                break;
            }
    }

    DbgPrintEx(DPFLTR_DEFAULT_ID,
               NT_SUCCESS(status) ? DPFLTR_INFO_LEVEL : DPFLTR_ERROR_LEVEL,
               "viogpu QueryAdapterInfo: type=%u output=%u driverCaps=%u status=0x%08X\n",
               pQueryAdapterInfo->Type,
               pQueryAdapterInfo->OutputDataSize,
#if defined(VIOGPU_NATIVE_CONTEXT)
               pQueryAdapterInfo->OutputDataSize >= sizeof(DXGK_DRIVERCAPS) ? (ULONG)sizeof(DXGK_DRIVERCAPS)
                                                                            : VIOGPU_WIN7_DRIVERCAPS_SIZE,
#else
               (ULONG)sizeof(DXGK_DRIVERCAPS),
#endif
               status);
    return status;
}

NTSTATUS VioGpuDod::SetPointerPosition(_In_ CONST DXGKARG_SETPOINTERPOSITION *pSetPointerPosition)
{
    PAGED_CODE();

    DbgPrint(TRACE_LEVEL_VERBOSE, ("---> %s\n", __FUNCTION__));

    VIOGPU_ASSERT(pSetPointerPosition != NULL);
    VIOGPU_ASSERT(pSetPointerPosition->VidPnSourceId < MAX_VIEWS);
#if defined(VIOGPU_NATIVE_CONTEXT)
    if (KeGetCurrentIrql() == PASSIVE_LEVEL) RecordNativeDiagnosticCursor(pSetPointerPosition, NULL);
#endif
    if (IsPointerEnabled() && pSetPointerPosition->VidPnSourceId == 0)
    {
        return m_pHWDevice->SetPointerPosition(pSetPointerPosition, &m_CurrentMode);
    }
    return STATUS_SUCCESS;
}

NTSTATUS VioGpuDod::SetPointerShape(_In_ CONST DXGKARG_SETPOINTERSHAPE *pSetPointerShape)
{
    PAGED_CODE();

    VIOGPU_ASSERT(pSetPointerShape != NULL);
#if defined(VIOGPU_NATIVE_CONTEXT)
    if (KeGetCurrentIrql() == PASSIVE_LEVEL) RecordNativeDiagnosticCursor(NULL, pSetPointerShape);
#endif

    DbgPrint(TRACE_LEVEL_INFORMATION,
             ("<---> %s Height = %d, Width = %d, XHot= %d, YHot = %d SourceId = %d\n",
              __FUNCTION__,
              pSetPointerShape->Height,
              pSetPointerShape->Width,
              pSetPointerShape->XHot,
              pSetPointerShape->YHot,
              pSetPointerShape->VidPnSourceId));
    if (IsPointerEnabled() && pSetPointerShape->VidPnSourceId == 0)
    {
        return m_pHWDevice->SetPointerShape(pSetPointerShape, &m_CurrentMode);
    }
    return STATUS_SUCCESS;
}

NTSTATUS VioGpuDod::Escape(_In_ CONST DXGKARG_ESCAPE *pEscape)
{
    PAGED_CODE();

    VIOGPU_ASSERT(pEscape != NULL);

    DbgPrint(TRACE_LEVEL_INFORMATION, ("<---> %s Flags = %d\n", __FUNCTION__, pEscape->Flags.Value));

    return m_pHWDevice->Escape(pEscape);
}

NTSTATUS VioGpuDod::PresentDisplayOnly(_In_ CONST DXGKARG_PRESENT_DISPLAYONLY *pPresentDisplayOnly)
{
    PAGED_CODE();

    NTSTATUS Status = STATUS_SUCCESS;
    DbgPrint(TRACE_LEVEL_VERBOSE, ("---> %s\n", __FUNCTION__));
    VIOGPU_ASSERT(pPresentDisplayOnly != NULL);
    VIOGPU_ASSERT(pPresentDisplayOnly->VidPnSourceId < MAX_VIEWS);

    if (pPresentDisplayOnly->BytesPerPixel < 4 || pPresentDisplayOnly->VidPnSourceId != 0)
    {
        DbgPrint(TRACE_LEVEL_ERROR,
                 ("pPresentDisplayOnly->BytesPerPixel is 0x%d, which is lower than the allowed.\n",
                  pPresentDisplayOnly->BytesPerPixel));
        return STATUS_INVALID_PARAMETER;
    }

    if ((m_MonitorPowerState > PowerDeviceD0) || (m_CurrentMode.Flags.SourceNotVisible))
    {
        DbgPrint(TRACE_LEVEL_ERROR, ("<--- %s Source is not visiable\n", __FUNCTION__));
        return STATUS_SUCCESS;
    }

    if (!m_CurrentMode.Flags.FrameBufferIsActive)
    {
        DbgPrint(TRACE_LEVEL_WARNING, ("<--- %s Frame Buffer is Not active\n", __FUNCTION__));
        return STATUS_UNSUCCESSFUL;
    }

    D3DKMDT_VIDPN_PRESENT_PATH_ROTATION RotationNeededByFb = pPresentDisplayOnly->Flags.Rotate ? m_CurrentMode.Rotation
                                                                                               : D3DKMDT_VPPR_IDENTITY;
    BYTE *pDst = (BYTE *)m_CurrentMode.FrameBuffer;
    UINT DstBitPerPixel = BPPFromPixelFormat(m_CurrentMode.DispInfo.ColorFormat);
    if (m_CurrentMode.Scaling == D3DKMDT_VPPS_CENTERED)
    {
        UINT CenterShift = (m_CurrentMode.DispInfo.Height - m_CurrentMode.SrcModeHeight) * m_CurrentMode.DispInfo.Pitch;
        CenterShift += (m_CurrentMode.DispInfo.Width - m_CurrentMode.SrcModeWidth) * DstBitPerPixel / 8;
        pDst += (int)CenterShift / 2;
    }
    Status = m_pHWDevice->ExecutePresentDisplayOnly(pDst,
                                                    DstBitPerPixel,
                                                    (BYTE *)pPresentDisplayOnly->pSource,
                                                    pPresentDisplayOnly->BytesPerPixel,
                                                    pPresentDisplayOnly->Pitch,
                                                    pPresentDisplayOnly->NumMoves,
                                                    pPresentDisplayOnly->pMoves,
                                                    pPresentDisplayOnly->NumDirtyRects,
                                                    pPresentDisplayOnly->pDirtyRect,
                                                    RotationNeededByFb,
                                                    &m_CurrentMode);

    DbgPrint(TRACE_LEVEL_VERBOSE, ("<--- %s\n", __FUNCTION__));
    return Status;
}

NTSTATUS VioGpuDod::QueryInterface(_In_ CONST PQUERY_INTERFACE pQueryInterface)
{
    PAGED_CODE();

    VIOGPU_ASSERT(pQueryInterface != NULL);

    DbgPrint(TRACE_LEVEL_VERBOSE, ("<---> %s Version = %d\n", __FUNCTION__, pQueryInterface->Version));

    return STATUS_NOT_SUPPORTED;
}

NTSTATUS VioGpuDod::StopDeviceAndReleasePostDisplayOwnership(_In_ D3DDDI_VIDEO_PRESENT_TARGET_ID TargetId,
                                                             _Out_ DXGK_DISPLAY_INFORMATION *pDisplayInfo)
{
    PAGED_CODE();

    VIOGPU_ASSERT(TargetId < MAX_CHILDREN);

    // FIXME!!!
    if (m_MonitorPowerState > PowerDeviceD0)
    {
        SetPowerState(TargetId, PowerDeviceD0, PowerActionNone);
    }

    if (!ExAcquireRundownProtection(&m_HardwareOperations))
    {
        return STATUS_DEVICE_NOT_READY;
    }
    VioGpuAdapter *adapter = m_pHWDevice;
    if (IsHardwareResetRequested() || adapter == NULL)
    {
        ExReleaseRundownProtection(&m_HardwareOperations);
        return STATUS_DEVICE_NOT_READY;
    }
    adapter->BlackOutScreen(&m_CurrentMode);
    ExReleaseRundownProtection(&m_HardwareOperations);
    DbgPrint(TRACE_LEVEL_FATAL,
             ("StopDeviceAndReleasePostDisplayOwnership Width = %d Height = %d Pitch = %d ColorFormat = %dn",
              m_SystemDisplayInfo.Width,
              m_SystemDisplayInfo.Height,
              m_SystemDisplayInfo.Pitch,
              m_SystemDisplayInfo.ColorFormat));

    *pDisplayInfo = m_SystemDisplayInfo;
    pDisplayInfo->TargetId = TargetId;
    pDisplayInfo->AcpiId = m_CurrentMode.DispInfo.AcpiId;
    return StopDevice();
}

NTSTATUS VioGpuDod::QueryVidPnHWCapability(_Inout_ DXGKARG_QUERYVIDPNHWCAPABILITY *pVidPnHWCaps)
{
    PAGED_CODE();

    DbgPrint(TRACE_LEVEL_VERBOSE, ("---> %s\n", __FUNCTION__));

    VIOGPU_ASSERT(pVidPnHWCaps != NULL);
    VIOGPU_ASSERT(pVidPnHWCaps->SourceId < MAX_VIEWS);
    VIOGPU_ASSERT(pVidPnHWCaps->TargetId < MAX_CHILDREN);

#if defined(VIOGPU_NATIVE_CONTEXT)
    pVidPnHWCaps->VidPnHWCaps.DriverRotation = NativeScanoutDiagnosticEnabled() ? 1 : 0;
#else
    pVidPnHWCaps->VidPnHWCaps.DriverRotation = 1;
#endif
    pVidPnHWCaps->VidPnHWCaps.DriverScaling = 0;
    pVidPnHWCaps->VidPnHWCaps.DriverCloning = 0;
#if defined(VIOGPU_NATIVE_CONTEXT)
    pVidPnHWCaps->VidPnHWCaps.DriverColorConvert = 0;
#else
    pVidPnHWCaps->VidPnHWCaps.DriverColorConvert = 1;
#endif
    pVidPnHWCaps->VidPnHWCaps.DriverLinkedAdapaterOutput = 0;
    pVidPnHWCaps->VidPnHWCaps.DriverRemoteDisplay = 0;
    pVidPnHWCaps->VidPnHWCaps.Reserved = 0;

    DbgPrint(TRACE_LEVEL_VERBOSE, ("<--- %s\n", __FUNCTION__));
    return STATUS_SUCCESS;
}

static VOID VioGpuCaptureValidationInputs(VIOGPU_NATIVE_VALIDATION_RECORD *capture,
    const D3DKMDT_VIDPN_SOURCE_MODE *source, const D3DKMDT_VIDPN_PRESENT_PATH *path,
    const D3DKMDT_VIDEO_SIGNAL_INFO *signal)
{
    PAGED_CODE();
    auto &record = capture->Data;
    if (source != NULL)
    {
        record.Flags |= 1;
        capture->SourceType = source->Type;
        if (source->Type == D3DKMDT_RMT_GRAPHICS)
        {
            record.SourceWidth = source->Format.Graphics.PrimSurfSize.cx;
            record.SourceHeight = source->Format.Graphics.PrimSurfSize.cy;
            record.VisibleWidth = source->Format.Graphics.VisibleRegionSize.cx;
            record.VisibleHeight = source->Format.Graphics.VisibleRegionSize.cy;
            record.Stride = source->Format.Graphics.Stride;
            record.Format = source->Format.Graphics.PixelFormat;
            capture->SourceColorBasis = source->Format.Graphics.ColorBasis;
            capture->SourceAccessMode = source->Format.Graphics.PixelValueAccessMode;
        }
    }
    if (path != NULL)
    {
        record.Flags |= 2;
        record.SourceId = path->VidPnSourceId;
        record.TargetId = path->VidPnTargetId;
        record.Rotation = path->ContentTransformation.Rotation;
        record.Scaling = path->ContentTransformation.Scaling;
        static_assert(sizeof(capture->ScalingSupport) == sizeof(path->ContentTransformation.ScalingSupport),
            "scaling support capture");
        static_assert(sizeof(capture->RotationSupport) == sizeof(path->ContentTransformation.RotationSupport),
            "rotation support capture");
        RtlCopyMemory(&capture->ScalingSupport, &path->ContentTransformation.ScalingSupport, sizeof(capture->ScalingSupport));
        RtlCopyMemory(&capture->RotationSupport, &path->ContentTransformation.RotationSupport, sizeof(capture->RotationSupport));
    }
    if (signal != NULL)
    {
        record.Flags |= 4;
        record.TargetWidth = signal->ActiveSize.cx;
        record.TargetHeight = signal->ActiveSize.cy;
        record.TotalWidth = signal->TotalSize.cx;
        record.TotalHeight = signal->TotalSize.cy;
        record.PixelClock = signal->PixelRate;
        record.HSyncNumerator = signal->HSyncFreq.Numerator;
        record.HSyncDenominator = signal->HSyncFreq.Denominator;
        record.VSyncNumerator = signal->VSyncFreq.Numerator;
        record.VSyncDenominator = signal->VSyncFreq.Denominator;
        capture->TargetScanLineOrdering = signal->ScanLineOrdering;
    }
}

NTSTATUS VioGpuDod::IsSupportedVidPn(_Inout_ DXGKARG_ISSUPPORTEDVIDPN *pIsSupportedVidPn)
{
    PAGED_CODE();

    DbgPrint(TRACE_LEVEL_VERBOSE, ("---> %s\n", __FUNCTION__));

    VIOGPU_ASSERT(pIsSupportedVidPn != NULL);
    VIOGPU_NATIVE_VALIDATION_RECORD capture = {};
    capture.Ddi = 1;
    const auto complete = [&](NTSTATUS status)
    {
        capture.Result = pIsSupportedVidPn->IsVidPnSupported;
#if defined(VIOGPU_NATIVE_CONTEXT)
        RecordNativeValidation(&capture, status);
#endif
        return status;
    };

    if (pIsSupportedVidPn->hDesiredVidPn == 0)
    {
        pIsSupportedVidPn->IsVidPnSupported = TRUE;
        return complete(STATUS_SUCCESS);
    }

    pIsSupportedVidPn->IsVidPnSupported = FALSE;
#if defined(VIOGPU_NATIVE_CONTEXT)
    CountDisplayEvent(2);
#endif

    CONST DXGK_VIDPN_INTERFACE *pVidPnInterface;
    capture.Step = 1; // m_DxgkInterface.DxgkCbQueryVidPnInterface
    NTSTATUS Status = m_DxgkInterface.DxgkCbQueryVidPnInterface(pIsSupportedVidPn->hDesiredVidPn,
                                                                DXGK_VIDPN_INTERFACE_VERSION_V1,
                                                                &pVidPnInterface);
    if (!NT_SUCCESS(Status))
    {
        DbgPrint(TRACE_LEVEL_ERROR,
                 ("DxgkCbQueryVidPnInterface failed with Status = 0x%X, hDesiredVidPn = %llu\n",
                  Status,
                  LONG_PTR(pIsSupportedVidPn->hDesiredVidPn)));
        return complete(Status);
    }

    D3DKMDT_HVIDPNTOPOLOGY hVidPnTopology;
    CONST DXGK_VIDPNTOPOLOGY_INTERFACE *pVidPnTopologyInterface;
    capture.Step = 2; // pVidPnInterface->pfnGetTopology
    Status = pVidPnInterface->pfnGetTopology(pIsSupportedVidPn->hDesiredVidPn,
                                             &hVidPnTopology,
                                             &pVidPnTopologyInterface);
    if (!NT_SUCCESS(Status))
    {
        DbgPrint(TRACE_LEVEL_ERROR,
                 ("pfnGetTopology failed with Status = 0x%X, hDesiredVidPn = %llu\n",
                  Status,
                  LONG_PTR(pIsSupportedVidPn->hDesiredVidPn)));
        return complete(Status);
    }

    for (D3DDDI_VIDEO_PRESENT_SOURCE_ID SourceId = 0; SourceId < MAX_VIEWS; ++SourceId)
    {
        SIZE_T NumPathsFromSource = 0;
        capture.Data.SourceId = SourceId;
        capture.Step = 3; // pVidPnTopologyInterface->pfnGetNumPathsFromSource
        Status = pVidPnTopologyInterface->pfnGetNumPathsFromSource(hVidPnTopology, SourceId, &NumPathsFromSource);
        if (Status == STATUS_GRAPHICS_SOURCE_NOT_IN_TOPOLOGY)
        {
            continue;
        }
        else if (!NT_SUCCESS(Status))
        {
            DbgPrint(TRACE_LEVEL_ERROR,
                     ("pfnGetNumPathsFromSource failed with Status = 0x%X hVidPnTopology = %llu, SourceId = %llu",
                      Status,
                      LONG_PTR(hVidPnTopology),
                      LONG_PTR(SourceId)));
            return complete(Status);
        }
        else if (NumPathsFromSource > MAX_CHILDREN)
        {
            capture.PathCount += static_cast<UINT>(NumPathsFromSource);
            return complete(STATUS_SUCCESS);
        }

        capture.PathCount += static_cast<UINT>(NumPathsFromSource);
        // Check if resolution exceeds framebuffer segment capacity
        if (NumPathsFromSource == 0)
        {
            continue;
        }

        D3DKMDT_HVIDPNSOURCEMODESET hVidPnSourceModeSet;
        CONST DXGK_VIDPNSOURCEMODESET_INTERFACE *pVidPnSourceModeSetInterface;
        capture.Step = 4; // pVidPnInterface->pfnAcquireSourceModeSet
        Status = pVidPnInterface->pfnAcquireSourceModeSet(pIsSupportedVidPn->hDesiredVidPn,
                                                          SourceId,
                                                          &hVidPnSourceModeSet,
                                                          &pVidPnSourceModeSetInterface);
        if (!NT_SUCCESS(Status))
        {
            if (Status == STATUS_GRAPHICS_INVALID_VIDEO_PRESENT_SOURCE)
            {
                continue;
            }
            DbgPrint(TRACE_LEVEL_ERROR,
                     ("<--- %s pfnAcquireSourceModeSet failed with Status = 0x%X, SourceId = %llu\n",
                      __FUNCTION__,
                      Status,
                      LONG_PTR(SourceId)));
            return complete(Status);
        }

        CONST D3DKMDT_VIDPN_SOURCE_MODE *pPinnedVidPnSourceModeInfo = NULL;
        capture.Step = 5; // pVidPnSourceModeSetInterface->pfnAcquirePinnedModeInfo
        Status = pVidPnSourceModeSetInterface->pfnAcquirePinnedModeInfo(hVidPnSourceModeSet,
                                                                        &pPinnedVidPnSourceModeInfo);
        if (!NT_SUCCESS(Status))
        {
            pVidPnInterface->pfnReleaseSourceModeSet(pIsSupportedVidPn->hDesiredVidPn, hVidPnSourceModeSet);
            DbgPrint(TRACE_LEVEL_ERROR,
                     ("<--- %s pfnAcquirePinnedModeInfo failed with Status = 0x%X\n", __FUNCTION__, Status));
            return complete(Status);
        }

        VioGpuCaptureValidationInputs(&capture, pPinnedVidPnSourceModeInfo, NULL, NULL);
        BOOLEAN bReject = FALSE;
        if (pPinnedVidPnSourceModeInfo != NULL)
        {
            SIZE_T RequiredSize = (SIZE_T)pPinnedVidPnSourceModeInfo->Format.Graphics.PrimSurfSize.cx *
                                  pPinnedVidPnSourceModeInfo->Format.Graphics.PrimSurfSize.cy *
                                  (BPPFromPixelFormat(pPinnedVidPnSourceModeInfo->Format.Graphics.PixelFormat) /
                                   BITS_PER_BYTE);
            SIZE_T SegmentSize = m_pHWDevice->GetFrameSegmentSize();
            capture.RequiredSize = RequiredSize;
            capture.SegmentSize = SegmentSize;
            if (SegmentSize > 0 && RequiredSize > SegmentSize)
            {
                DbgPrint(TRACE_LEVEL_WARNING,
                         ("<--- %s Resolution requires %llu bytes, segment size is %llu\n",
                          __FUNCTION__,
                          (ULONGLONG)RequiredSize,
                          (ULONGLONG)SegmentSize));
                bReject = TRUE;
            }
            pVidPnSourceModeSetInterface->pfnReleaseModeInfo(hVidPnSourceModeSet, pPinnedVidPnSourceModeInfo);
        }
        pVidPnInterface->pfnReleaseSourceModeSet(pIsSupportedVidPn->hDesiredVidPn, hVidPnSourceModeSet);

        if (bReject)
        {
            return complete(STATUS_NO_MEMORY);
        }
    }

    pIsSupportedVidPn->IsVidPnSupported = TRUE;
    DbgPrint(TRACE_LEVEL_VERBOSE, ("<--- %s\n", __FUNCTION__));
    return complete(STATUS_SUCCESS);
}

NTSTATUS
VioGpuDod::RecommendFunctionalVidPn(_In_ CONST DXGKARG_RECOMMENDFUNCTIONALVIDPN *CONST pRecommendFunctionalVidPn)
{
    PAGED_CODE();

#if defined(VIOGPU_NATIVE_CONTEXT)
    CountDisplayEvent(13);
#endif
    DbgPrint(TRACE_LEVEL_VERBOSE, ("<---> %s\n", __FUNCTION__));

    VIOGPU_ASSERT(pRecommendFunctionalVidPn == NULL);

    return STATUS_GRAPHICS_NO_RECOMMENDED_FUNCTIONAL_VIDPN;
}

NTSTATUS VioGpuDod::RecommendVidPnTopology(_In_ CONST DXGKARG_RECOMMENDVIDPNTOPOLOGY *CONST pRecommendVidPnTopology)
{
    PAGED_CODE();

    DbgPrint(TRACE_LEVEL_VERBOSE, ("<---> %s\n", __FUNCTION__));

    VIOGPU_ASSERT(pRecommendVidPnTopology == NULL);

    return STATUS_GRAPHICS_NO_RECOMMENDED_FUNCTIONAL_VIDPN;
}

NTSTATUS VioGpuDod::RecommendMonitorModes(_In_ CONST DXGKARG_RECOMMENDMONITORMODES *CONST pRecommendMonitorModes)
{
    PAGED_CODE();

#if defined(VIOGPU_NATIVE_CONTEXT)
    CountDisplayEvent(12);
#endif
    DbgPrint(TRACE_LEVEL_VERBOSE, ("---> %s\n", __FUNCTION__));

    NTSTATUS status = AddSingleMonitorMode(pRecommendMonitorModes);
#if defined(VIOGPU_NATIVE_CONTEXT)
    if (NT_SUCCESS(status)) status = AddNativeDiagnosticMonitorMode(pRecommendMonitorModes);
#endif
    return status;
}

NTSTATUS VioGpuDod::AddSingleSourceMode(_In_ CONST DXGK_VIDPNSOURCEMODESET_INTERFACE *pVidPnSourceModeSetInterface,
                                        D3DKMDT_HVIDPNSOURCEMODESET hVidPnSourceModeSet,
                                        D3DDDI_VIDEO_PRESENT_SOURCE_ID SourceId,
                                        CONST D3DKMDT_VIDPN_TARGET_MODE *pPinnedTarget,
                                        CONST D3DKMDT_VIDPN_PRESENT_PATH *pPath)
{
    PAGED_CODE();

    DbgPrint(TRACE_LEVEL_VERBOSE, ("---> %s\n", __FUNCTION__));
    UNREFERENCED_PARAMETER(SourceId);

#if defined(VIOGPU_NATIVE_CONTEXT)
    // Ordinary framebuffer modes cannot implement the native rotated path.
    if (pPath->ContentTransformation.Rotation == D3DKMDT_VPPR_ROTATE90)
        return AddNativeDiagnosticSourceMode(pVidPnSourceModeSetInterface, hVidPnSourceModeSet,
            pPinnedTarget, pPath);
#else
    UNREFERENCED_PARAMETER(pPath);
#endif

    UINT formatCount = 1;
#if (DXGKDDI_INTERFACE_VERSION >= DXGKDDI_INTERFACE_VERSION_WDDM2_3)
    VIOGPU_DISPLAY_COLOR_RESPONSE colorCaps = {};
    if (QueryDisplayColor(&colorCaps) && IsNativeHdrModeAvailable())
    {
        formatCount = 2;
#if defined(VIOGPU_CANONICAL_FP16_SCANOUT)
        /* Windows composes Advanced Color in canonical scRGB FP16, so the mode
         * only exists where this build implements the transform and the Host
         * admits the PQ output it becomes. The same gate claims the link's
         * Wide/HighColorSpace, so a mode is never offered unadvertised. */
        if (VioGpuScRgbScanoutAdmitted(&colorCaps, true) && HdrTrialSourceModes())
        {
            formatCount = 3;
        }
#endif
    }
#endif

    for (ULONG idx = 0; idx < m_pHWDevice->GetModeCount(); ++idx)
    {
        D3DKMDT_VIDPN_SOURCE_MODE *pVidPnSourceModeInfo = NULL;
        PVIDEO_MODE_INFORMATION pModeInfo = m_pHWDevice->GetModeInfo(idx);
        if (pPinnedTarget != NULL && (pModeInfo->VisScreenWidth != pPinnedTarget->VideoSignalInfo.ActiveSize.cx ||
                                      pModeInfo->VisScreenHeight != pPinnedTarget->VideoSignalInfo.ActiveSize.cy))
        {
            continue;
        }
        for (UINT formatIndex = 0; formatIndex < formatCount; ++formatIndex)
        {
            NTSTATUS Status = pVidPnSourceModeSetInterface->pfnCreateNewModeInfo(hVidPnSourceModeSet,
                                                                                 &pVidPnSourceModeInfo);
            if (!NT_SUCCESS(Status))
            {
                DbgPrint(TRACE_LEVEL_ERROR,
                         ("pfnCreateNewModeInfo failed with Status = 0x%X, hVidPnSourceModeSet = %llu",
                          Status,
                          LONG_PTR(hVidPnSourceModeSet)));
                return Status;
            }

            pVidPnSourceModeInfo->Type = D3DKMDT_RMT_GRAPHICS;
            pVidPnSourceModeInfo->Format.Graphics.PrimSurfSize.cx = pModeInfo->VisScreenWidth;
            pVidPnSourceModeInfo->Format.Graphics.PrimSurfSize.cy = pModeInfo->VisScreenHeight;
            pVidPnSourceModeInfo->Format.Graphics.VisibleRegionSize = pVidPnSourceModeInfo->Format.Graphics.PrimSurfSize;
            pVidPnSourceModeInfo->Format.Graphics.Stride = pModeInfo->ScreenStride;
            pVidPnSourceModeInfo->Format.Graphics.PixelFormat = D3DDDIFMT_A8R8G8B8;
#if (DXGKDDI_INTERFACE_VERSION >= DXGKDDI_INTERFACE_VERSION_WDDM2_3)
            if (formatIndex == 1)
            {
                pVidPnSourceModeInfo->Format.Graphics.PixelFormat = D3DDDIFMT_A2B10G10R10;
            }
#if defined(VIOGPU_CANONICAL_FP16_SCANOUT)
            else if (formatIndex == 2)
            {
                pVidPnSourceModeInfo->Format.Graphics.PixelFormat = D3DDDIFMT_A16B16G16R16F;
            }
#endif
#endif
            /* The KMDOD sample publishes scRGB for its single 8-bit primary and
             * that is what shipped here, but a mode set whose every entry claims
             * canonical scRGB is a suspect once the link claims HighColorSpace.
             * Mode 1 publishes the basis each format really carries. */
            pVidPnSourceModeInfo->Format.Graphics.ColorBasis = D3DKMDT_CB_SCRGB;
#if (DXGKDDI_INTERFACE_VERSION >= DXGKDDI_INTERFACE_VERSION_WDDM2_3)
            pVidPnSourceModeInfo->Format.Graphics.ColorBasis =
                SourceColorBasisPerFormat() &&
                        pVidPnSourceModeInfo->Format.Graphics.PixelFormat != D3DDDIFMT_A16B16G16R16F
                    ? D3DKMDT_CB_SRGB
                    : D3DKMDT_CB_SCRGB;
#endif
            pVidPnSourceModeInfo->Format.Graphics.PixelValueAccessMode = D3DKMDT_PVAM_DIRECT;

            Status = pVidPnSourceModeSetInterface->pfnAddMode(hVidPnSourceModeSet, pVidPnSourceModeInfo);
            if (!NT_SUCCESS(Status))
            {
                NTSTATUS TempStatus = pVidPnSourceModeSetInterface->pfnReleaseModeInfo(hVidPnSourceModeSet,
                                                                                       pVidPnSourceModeInfo);
                UNREFERENCED_PARAMETER(TempStatus);
                NT_ASSERT(NT_SUCCESS(TempStatus));

                if (Status != STATUS_GRAPHICS_MODE_ALREADY_IN_MODESET)
                {
                    DbgPrint(TRACE_LEVEL_ERROR,
                             ("pfnAddMode failed with Status = 0x%X, hVidPnSourceModeSet = %llu, pVidPnSourceModeInfo "
                              "= %p",
                              Status,
                              LONG_PTR(hVidPnSourceModeSet),
                              pVidPnSourceModeInfo));
                    return Status;
                }
            }
        }
    }

    DbgPrint(TRACE_LEVEL_VERBOSE, ("<--- %s\n", __FUNCTION__));
#if defined(VIOGPU_NATIVE_CONTEXT)
    return AddNativeDiagnosticSourceMode(pVidPnSourceModeSetInterface, hVidPnSourceModeSet, pPinnedTarget, pPath);
#else
    return STATUS_SUCCESS;
#endif
}

VOID VioGpuDod::BuildVideoSignalInfo(D3DKMDT_VIDEO_SIGNAL_INFO *pVideoSignalInfo, PVIDEO_MODE_INFORMATION pModeInfo)
{
    PAGED_CODE();

    const VIOGPU_DISPLAY_TIMING &timing = m_pHWDevice->GetModeTiming(pModeInfo->ModeIndex);
    RtlZeroMemory(pVideoSignalInfo, sizeof(*pVideoSignalInfo));
    pVideoSignalInfo->VideoStandard = D3DKMDT_VSS_OTHER;
    pVideoSignalInfo->TotalSize.cx = timing.TotalWidth;
    pVideoSignalInfo->TotalSize.cy = timing.TotalHeight;
    pVideoSignalInfo->ActiveSize.cx = timing.Width;
    pVideoSignalInfo->ActiveSize.cy = timing.Height;
    // Every admitted timing has an exactly representable reduced frequency.
    // PixelRate is64bit; D3DDDI_RATIONAL components are only32bit.
    unsigned numerator = 0, denominator = 0;
    VioGpuTimingRational(timing.PixelClock,
                         static_cast<unsigned long long>(timing.TotalWidth) * timing.TotalHeight,
                         numerator,
                         denominator);
    pVideoSignalInfo->VSyncFreq.Numerator = numerator;
    pVideoSignalInfo->VSyncFreq.Denominator = denominator;
    VioGpuTimingRational(timing.PixelClock, timing.TotalWidth, numerator, denominator);
    pVideoSignalInfo->HSyncFreq.Numerator = numerator;
    pVideoSignalInfo->HSyncFreq.Denominator = denominator;
    pVideoSignalInfo->PixelRate = timing.PixelClock;
    pVideoSignalInfo->ScanLineOrdering = D3DDDI_VSSLO_PROGRESSIVE;
}

NTSTATUS VioGpuDod::AddSingleTargetMode(_In_ CONST DXGK_VIDPNTARGETMODESET_INTERFACE *pVidPnTargetModeSetInterface,
                                        D3DKMDT_HVIDPNTARGETMODESET hVidPnTargetModeSet,
                                        _In_opt_ CONST D3DKMDT_VIDPN_SOURCE_MODE *pVidPnPinnedSourceModeInfo,
                                        D3DDDI_VIDEO_PRESENT_SOURCE_ID SourceId,
                                        CONST D3DKMDT_VIDPN_PRESENT_PATH *pPath)
{
    PAGED_CODE();
    UNREFERENCED_PARAMETER(SourceId);
    if (pVidPnPinnedSourceModeInfo != NULL && pVidPnPinnedSourceModeInfo->Type != D3DKMDT_RMT_GRAPHICS)
    {
        return STATUS_GRAPHICS_VIDPN_MODALITY_NOT_SUPPORTED;
    }

#if defined(VIOGPU_NATIVE_CONTEXT)
    if (pPath->ContentTransformation.Rotation == D3DKMDT_VPPR_ROTATE90)
    {
        const NTSTATUS diagnostic = AddNativeDiagnosticTargetMode(pVidPnTargetModeSetInterface,
            hVidPnTargetModeSet, pVidPnPinnedSourceModeInfo, pPath);
        return diagnostic == STATUS_NOT_FOUND ? STATUS_GRAPHICS_VIDPN_MODALITY_NOT_SUPPORTED : diagnostic;
    }
#else
    UNREFERENCED_PARAMETER(pPath);
#endif

    bool found = false;
    for (UINT ModeIndex = 0; ModeIndex < m_pHWDevice->GetModeCount(); ++ModeIndex)
    {
        PVIDEO_MODE_INFORMATION candidate = m_pHWDevice->GetModeInfo(ModeIndex);
        if (pVidPnPinnedSourceModeInfo != NULL &&
            (candidate->VisScreenWidth != pVidPnPinnedSourceModeInfo->Format.Graphics.VisibleRegionSize.cx ||
             candidate->VisScreenHeight != pVidPnPinnedSourceModeInfo->Format.Graphics.VisibleRegionSize.cy))
        {
            continue;
        }
        D3DKMDT_VIDPN_TARGET_MODE *pVidPnTargetModeInfo = NULL;
        NTSTATUS Status = pVidPnTargetModeSetInterface->pfnCreateNewModeInfo(hVidPnTargetModeSet,
                                                                             &pVidPnTargetModeInfo);
        if (!NT_SUCCESS(Status))
        {
            return Status;
        }
        BuildVideoSignalInfo(&pVidPnTargetModeInfo->VideoSignalInfo, candidate);
        pVidPnTargetModeInfo->Preference = ModeIndex == m_pHWDevice->GetCurrentModeIndex() ? D3DKMDT_MP_PREFERRED
                                                                                           : D3DKMDT_MP_NOTPREFERRED;
#if (DXGKDDI_INTERFACE_VERSION >= DXGKDDI_INTERFACE_VERSION_WDDM2_3)
        pVidPnTargetModeInfo->WireFormatAndPreference.Rgb = D3DKMDT_BITS_PER_COMPONENT_08;
        if (IsNativeHdrModeAvailable())
        {
            pVidPnTargetModeInfo->WireFormatAndPreference.Rgb |= D3DKMDT_BITS_PER_COMPONENT_10;
        }
#endif
        Status = pVidPnTargetModeSetInterface->pfnAddMode(hVidPnTargetModeSet, pVidPnTargetModeInfo);
        if (!NT_SUCCESS(Status))
        {
            NTSTATUS releaseStatus = pVidPnTargetModeSetInterface->pfnReleaseModeInfo(hVidPnTargetModeSet,
                                                                                      pVidPnTargetModeInfo);
            NT_ASSERT(NT_SUCCESS(releaseStatus));
            UNREFERENCED_PARAMETER(releaseStatus);
            if (Status != STATUS_GRAPHICS_MODE_ALREADY_IN_MODESET)
            {
                return Status;
            }
        }
        found = true;
    }
#if defined(VIOGPU_NATIVE_CONTEXT)
    const NTSTATUS diagnostic = AddNativeDiagnosticTargetMode(pVidPnTargetModeSetInterface,
        hVidPnTargetModeSet, pVidPnPinnedSourceModeInfo, pPath);
    if (diagnostic != STATUS_NOT_FOUND) return diagnostic;
#endif
    return found ? STATUS_SUCCESS : STATUS_GRAPHICS_VIDPN_MODALITY_NOT_SUPPORTED;
}

#if defined(VIOGPU_NATIVE_CONTEXT)
BOOLEAN VioGpuDod::NativeDiagnosticConstraintsMatch(const VIOGPU_NATIVE_SCANOUT_MODE *mode,
    const D3DKMDT_VIDEO_SIGNAL_INFO *expected, const D3DKMDT_VIDPN_SOURCE_MODE *source,
    const D3DKMDT_VIDPN_TARGET_MODE *target, const D3DKMDT_VIDPN_PRESENT_PATH *path) const
{
    PAGED_CODE();
    if (path == NULL || path->VidPnSourceId != 0 || path->VidPnTargetId != 0) return FALSE;
    const auto rotation = path->ContentTransformation.Rotation;
    const auto scaling = path->ContentTransformation.Scaling;
    if ((rotation != D3DKMDT_VPPR_ROTATE90 && rotation != D3DKMDT_VPPR_UNPINNED &&
         rotation != D3DKMDT_VPPR_NOTSPECIFIED) ||
        (scaling != D3DKMDT_VPPS_IDENTITY && scaling != D3DKMDT_VPPS_UNPINNED &&
         scaling != D3DKMDT_VPPS_NOTSPECIFIED)) return FALSE;
    // Unpinned transformations may select the one implemented tuple. Pinned
    // modes must already be that tuple; enumeration must never transpose them.
    if (source != NULL && (source->Type != D3DKMDT_RMT_GRAPHICS ||
        source->Format.Graphics.PixelFormat != D3DDDIFMT_A8R8G8B8 ||
        !VioGpuNativeDiagnosticSourceMatches(mode,
            source->Format.Graphics.PrimSurfSize.cx, source->Format.Graphics.PrimSurfSize.cy,
            source->Format.Graphics.VisibleRegionSize.cx, source->Format.Graphics.VisibleRegionSize.cy,
            source->Format.Graphics.Stride, D3DKMDT_VPPR_ROTATE90, D3DKMDT_VPPS_IDENTITY))) return FALSE;
    if (target != NULL)
    {
        const auto &signal = target->VideoSignalInfo;
        if (signal.ActiveSize.cx != expected->ActiveSize.cx || signal.ActiveSize.cy != expected->ActiveSize.cy ||
            signal.TotalSize.cx != expected->TotalSize.cx || signal.TotalSize.cy != expected->TotalSize.cy ||
            signal.PixelRate != expected->PixelRate || signal.ScanLineOrdering != expected->ScanLineOrdering ||
            signal.VSyncFreq.Numerator != expected->VSyncFreq.Numerator ||
            signal.VSyncFreq.Denominator != expected->VSyncFreq.Denominator ||
            signal.HSyncFreq.Numerator != expected->HSyncFreq.Numerator ||
            signal.HSyncFreq.Denominator != expected->HSyncFreq.Denominator) return FALSE;
    }
    return TRUE;
}

BOOLEAN VioGpuDod::NativeDiagnosticModeCofunctional(const D3DKMDT_VIDPN_SOURCE_MODE *source,
    const D3DKMDT_VIDPN_TARGET_MODE *target, const D3DKMDT_VIDPN_PRESENT_PATH *path,
    VIOGPU_NATIVE_VALIDATION_RECORD *capture)
{
    PAGED_CODE();
    VIOGPU_NATIVE_SCANOUT_MODE mode = {};
    VIDEO_MODE_INFORMATION info = {};
    VIOGPU_DISPLAY_TIMING timing = {};
    D3DKMDT_VIDEO_SIGNAL_INFO signal = {};
    USHORT index = 0;
    const BOOLEAN prepared = PrepareNativeDiagnosticMode(&mode, &info, &timing, &signal, &index);
    const BOOLEAN matches = prepared && NativeDiagnosticConstraintsMatch(&mode, &signal, source, target, path);
    if (capture != NULL)
    {
        capture->Result = !prepared ? 1 : (matches ? 3 : 2);
        capture->Data.Mode = mode;
        capture->ExpectedWidth = signal.ActiveSize.cx;
        capture->ExpectedHeight = signal.ActiveSize.cy;
        capture->ExpectedTotalWidth = signal.TotalSize.cx;
        capture->ExpectedTotalHeight = signal.TotalSize.cy;
        capture->ExpectedPixelClock = signal.PixelRate;
        capture->ExpectedHSyncNumerator = signal.HSyncFreq.Numerator;
        capture->ExpectedHSyncDenominator = signal.HSyncFreq.Denominator;
        capture->ExpectedVSyncNumerator = signal.VSyncFreq.Numerator;
        capture->ExpectedVSyncDenominator = signal.VSyncFreq.Denominator;
        capture->ExpectedScanLineOrdering = signal.ScanLineOrdering;
    }
    return matches;
}

NTSTATUS VioGpuDod::AddNativeDiagnosticSourceMode(const DXGK_VIDPNSOURCEMODESET_INTERFACE *modeInterface,
    D3DKMDT_HVIDPNSOURCEMODESET set, const D3DKMDT_VIDPN_TARGET_MODE *target,
    const D3DKMDT_VIDPN_PRESENT_PATH *path)
{
    PAGED_CODE();
    VIOGPU_NATIVE_SCANOUT_MODE mode = {};
    VIDEO_MODE_INFORMATION info = {};
    VIOGPU_DISPLAY_TIMING timing = {};
    D3DKMDT_VIDEO_SIGNAL_INFO signal = {};
    USHORT index = 0;
    if (!PrepareNativeDiagnosticMode(&mode, &info, &timing, &signal, &index) ||
        !NativeDiagnosticConstraintsMatch(&mode, &signal, NULL, target, path)) return STATUS_SUCCESS;
    D3DKMDT_VIDPN_SOURCE_MODE *entry = NULL;
    NTSTATUS status = modeInterface->pfnCreateNewModeInfo(set, &entry);
    if (!NT_SUCCESS(status)) return status;
    entry->Type = D3DKMDT_RMT_GRAPHICS;
    entry->Format.Graphics.PrimSurfSize.cx = info.VisScreenWidth;
    entry->Format.Graphics.PrimSurfSize.cy = info.VisScreenHeight;
    entry->Format.Graphics.VisibleRegionSize = entry->Format.Graphics.PrimSurfSize;
    entry->Format.Graphics.Stride = info.ScreenStride;
    entry->Format.Graphics.PixelFormat = D3DDDIFMT_A8R8G8B8;
    entry->Format.Graphics.ColorBasis = D3DKMDT_CB_SCRGB;
    entry->Format.Graphics.PixelValueAccessMode = D3DKMDT_PVAM_DIRECT;
    status = modeInterface->pfnAddMode(set, entry);
    if (!NT_SUCCESS(status))
    {
        const NTSTATUS released = modeInterface->pfnReleaseModeInfo(set, entry);
        if (!NT_SUCCESS(released)) return released;
        if (status == STATUS_GRAPHICS_MODE_ALREADY_IN_MODESET) status = STATUS_SUCCESS;
    }
    return status;
}

NTSTATUS VioGpuDod::AddNativeDiagnosticTargetMode(const DXGK_VIDPNTARGETMODESET_INTERFACE *modeInterface,
    D3DKMDT_HVIDPNTARGETMODESET set, const D3DKMDT_VIDPN_SOURCE_MODE *source,
    const D3DKMDT_VIDPN_PRESENT_PATH *path)
{
    PAGED_CODE();
    VIOGPU_NATIVE_SCANOUT_MODE mode = {};
    VIDEO_MODE_INFORMATION info = {};
    VIOGPU_DISPLAY_TIMING timing = {};
    D3DKMDT_VIDEO_SIGNAL_INFO signal = {};
    USHORT index = 0;
    if (!PrepareNativeDiagnosticMode(&mode, &info, &timing, &signal, &index) ||
        !NativeDiagnosticConstraintsMatch(&mode, &signal, source, NULL, path)) return STATUS_NOT_FOUND;
    D3DKMDT_VIDPN_TARGET_MODE *entry = NULL;
    NTSTATUS status = modeInterface->pfnCreateNewModeInfo(set, &entry);
    if (!NT_SUCCESS(status)) return status;
    entry->VideoSignalInfo = signal;
    entry->Preference = D3DKMDT_MP_NOTPREFERRED;
#if (DXGKDDI_INTERFACE_VERSION >= DXGKDDI_INTERFACE_VERSION_WDDM2_3)
    entry->WireFormatAndPreference.Rgb = D3DKMDT_BITS_PER_COMPONENT_08;
#endif
    status = modeInterface->pfnAddMode(set, entry);
    if (!NT_SUCCESS(status))
    {
        const NTSTATUS released = modeInterface->pfnReleaseModeInfo(set, entry);
        if (!NT_SUCCESS(released)) return released;
        if (status == STATUS_GRAPHICS_MODE_ALREADY_IN_MODESET) status = STATUS_SUCCESS;
    }
    return status;
}

NTSTATUS VioGpuDod::AddNativeDiagnosticMonitorMode(const DXGKARG_RECOMMENDMONITORMODES *request)
{
    PAGED_CODE();
    if (!NativeScanoutDiagnosticEnabled() || !SupportsNativeScanoutGeometry()) return STATUS_SUCCESS;
    /* Windows caches monitor timings independently of later VidPN enumeration.
     * Describe the diagnostic transport's complete timing catalogue before an
     * Activity/profile exists, and regardless of the currently selected mode.
     * Live profile/primary checks still govern every source/target and Commit. */
    const auto modeInterface = request->pMonitorSourceModeSetInterface;
    const auto set = request->hMonitorSourceModeSet;
    for (UINT index = 0; index < m_pHWDevice->GetModeCount(); ++index)
    {
        const auto &logical = m_pHWDevice->GetModeTiming(index);
        const VIOGPU_DISPLAY_TIMING physical = {logical.Height, logical.Width,
            logical.TotalHeight, logical.TotalWidth, logical.PixelClock};
        if (!VioGpuTimingValid(logical) || !VioGpuTimingValid(physical)) continue;
        D3DKMDT_VIDEO_SIGNAL_INFO signal = {};
        BuildVideoSignalInfo(&signal, m_pHWDevice->GetModeInfo(index));
        signal.ActiveSize.cx = physical.Width;
        signal.ActiveSize.cy = physical.Height;
        signal.TotalSize.cx = physical.TotalWidth;
        signal.TotalSize.cy = physical.TotalHeight;
        unsigned numerator = 0, denominator = 0;
        if (!VioGpuTimingRational(physical.PixelClock, physical.TotalWidth, numerator, denominator)) continue;
        signal.HSyncFreq.Numerator = numerator;
        signal.HSyncFreq.Denominator = denominator;
        D3DKMDT_MONITOR_SOURCE_MODE *entry = NULL;
        NTSTATUS status = modeInterface->pfnCreateNewModeInfo(set, &entry);
        if (!NT_SUCCESS(status)) return status;
        entry->VideoSignalInfo = signal;
        entry->Origin = D3DKMDT_MCO_DRIVER;
        entry->Preference = D3DKMDT_MP_NOTPREFERRED;
        entry->ColorBasis = D3DKMDT_CB_SRGB;
        entry->ColorCoeffDynamicRanges.FirstChannel = 8;
        entry->ColorCoeffDynamicRanges.SecondChannel = 8;
        entry->ColorCoeffDynamicRanges.ThirdChannel = 8;
        entry->ColorCoeffDynamicRanges.FourthChannel = 8;
        status = modeInterface->pfnAddMode(set, entry);
        if (!NT_SUCCESS(status))
        {
            const NTSTATUS released = modeInterface->pfnReleaseModeInfo(set, entry);
            if (!NT_SUCCESS(released)) return released;
            if (status != STATUS_GRAPHICS_MODE_ALREADY_IN_MODESET) return status;
        }
    }
    return STATUS_SUCCESS;
}
#endif

NTSTATUS VioGpuDod::AddSingleMonitorMode(_In_ CONST DXGKARG_RECOMMENDMONITORMODES *CONST pRecommendMonitorModes)
{
    PAGED_CODE();

    NTSTATUS Status = STATUS_SUCCESS;
    D3DKMDT_MONITOR_SOURCE_MODE *pMonitorSourceMode = NULL;
    PVIDEO_MODE_INFORMATION pVbeModeInfo = NULL;

    DbgPrint(TRACE_LEVEL_VERBOSE, ("---> %s\n", __FUNCTION__));

    Status = pRecommendMonitorModes->pMonitorSourceModeSetInterface->pfnCreateNewModeInfo(pRecommendMonitorModes->hMonitorSourceModeSet,
                                                                                          &pMonitorSourceMode);
    if (!NT_SUCCESS(Status))
    {
        DbgPrint(TRACE_LEVEL_ERROR,
                 ("pfnCreateNewModeInfo failed with Status = 0x%X, hMonitorSourceModeSet = 0x%llu\n",
                  Status,
                  LONG_PTR(pRecommendMonitorModes->hMonitorSourceModeSet)));
        return Status;
    }

    pVbeModeInfo = m_pHWDevice->GetModeInfo(m_pHWDevice->GetCurrentModeIndex());

    BuildVideoSignalInfo(&pMonitorSourceMode->VideoSignalInfo, pVbeModeInfo);

    /* One colour description for the whole mode set, decided once. Applying it to
     * the preferred mode alone leaves the set self-contradictory: the loop below
     * publishes the same timing again with the default range, so the current
     * resolution appears twice, described two different ways, and dxgkrnl
     * composes no VidPn at all from that -- it commits an empty topology while
     * the last frame stays on screen, which reads as a live desktop. */
    /* Eight bits, whatever the Host admits. Widening this to ten under the scRGB
     * gate was measured on target as the thing that empties the topology: 58498
     * committed a path with eight-bit modes and failed only when Advanced Color
     * was enabled, while 58500 -- identical but for this value -- reaches the
     * desktop with no committed path at all. Whatever an Advanced Color VidPn
     * needs, dxgkrnl will not compose one against a monitor source mode
     * declaring a ten-bit dynamic range here. */
    /* Registry-selectable so the ten-bit case can be retried against a link that
     * actually claims HighColorSpace; the two were never testable together
     * before the Host admitted PQ. Default is unchanged at eight. */
#if (DXGKDDI_INTERFACE_VERSION >= DXGKDDI_INTERFACE_VERSION_WDDM2_3)
    const UINT monitorColorRange = MonitorColorRange();
#else
    const UINT monitorColorRange = 8;
#endif

    pMonitorSourceMode->Origin = D3DKMDT_MCO_DRIVER;
    pMonitorSourceMode->Preference = D3DKMDT_MP_PREFERRED;
    pMonitorSourceMode->ColorBasis = D3DKMDT_CB_SRGB;
    pMonitorSourceMode->ColorCoeffDynamicRanges.FirstChannel = monitorColorRange;
    pMonitorSourceMode->ColorCoeffDynamicRanges.SecondChannel = monitorColorRange;
    pMonitorSourceMode->ColorCoeffDynamicRanges.ThirdChannel = monitorColorRange;
    pMonitorSourceMode->ColorCoeffDynamicRanges.FourthChannel = monitorColorRange;

    Status = pRecommendMonitorModes->pMonitorSourceModeSetInterface->pfnAddMode(pRecommendMonitorModes->hMonitorSourceModeSet,
                                                                                pMonitorSourceMode);
    if (!NT_SUCCESS(Status))
    {
        if (Status != STATUS_GRAPHICS_MODE_ALREADY_IN_MODESET)
        {
            DbgPrint(TRACE_LEVEL_ERROR,
                     ("pfnAddMode failed with Status = 0x%X, hMonitorSourceModeSet = 0x%llu, pMonitorSourceMode = "
                      "0x%p\n",
                      Status,
                      LONG_PTR(pRecommendMonitorModes->hMonitorSourceModeSet),
                      pMonitorSourceMode));
        }
        else
        {
            Status = STATUS_SUCCESS;
        }

        NTSTATUS TempStatus = pRecommendMonitorModes->pMonitorSourceModeSetInterface->pfnReleaseModeInfo(pRecommendMonitorModes->hMonitorSourceModeSet,
                                                                                                         pMonitorSourceMode);
        UNREFERENCED_PARAMETER(TempStatus);
        NT_ASSERT(NT_SUCCESS(TempStatus));
        return Status;
    }

    for (UINT Idx = 0; Idx < m_pHWDevice->GetModeCount(); ++Idx)
    {
        pVbeModeInfo = m_pHWDevice->GetModeInfo(Idx);

        Status = pRecommendMonitorModes->pMonitorSourceModeSetInterface->pfnCreateNewModeInfo(pRecommendMonitorModes->hMonitorSourceModeSet,
                                                                                              &pMonitorSourceMode);
        if (!NT_SUCCESS(Status))
        {
            DbgPrint(TRACE_LEVEL_ERROR,
                     ("pfnCreateNewModeInfo failed with Status = 0x%X, hMonitorSourceModeSet = 0x%llu\n",
                      Status,
                      LONG_PTR(pRecommendMonitorModes->hMonitorSourceModeSet)));
            return Status;
        }

        DbgPrint(TRACE_LEVEL_INFORMATION,
                 ("%s: add pref mode, dimensions %ux%u, taken from DxgkCbAcquirePostDisplayOwnership at StartDevice\n",
                  __FUNCTION__,
                  pVbeModeInfo->VisScreenWidth,
                  pVbeModeInfo->VisScreenHeight));

        BuildVideoSignalInfo(&pMonitorSourceMode->VideoSignalInfo, pVbeModeInfo);

        pMonitorSourceMode->Origin = D3DKMDT_MCO_DRIVER;
        pMonitorSourceMode->ColorBasis = D3DKMDT_CB_SRGB;
        pMonitorSourceMode->ColorCoeffDynamicRanges.FirstChannel = monitorColorRange;
        pMonitorSourceMode->ColorCoeffDynamicRanges.SecondChannel = monitorColorRange;
        pMonitorSourceMode->ColorCoeffDynamicRanges.ThirdChannel = monitorColorRange;
        pMonitorSourceMode->ColorCoeffDynamicRanges.FourthChannel = monitorColorRange;
        if (Idx == m_pHWDevice->GetCurrentModeIndex())
        {
            pMonitorSourceMode->Preference = D3DKMDT_MP_PREFERRED;
        }
        else
        {
            pMonitorSourceMode->Preference = D3DKMDT_MP_NOTPREFERRED;
        }

        Status = pRecommendMonitorModes->pMonitorSourceModeSetInterface->pfnAddMode(pRecommendMonitorModes->hMonitorSourceModeSet,
                                                                                    pMonitorSourceMode);
        if (!NT_SUCCESS(Status))
        {
            if (Status != STATUS_GRAPHICS_MODE_ALREADY_IN_MODESET)
            {
                DbgPrint(TRACE_LEVEL_ERROR,
                         ("pfnAddMode failed with Status = 0x%X, hMonitorSourceModeSet = 0x%llu, pMonitorSourceMode = "
                          "0x%p\n",
                          Status,
                          LONG_PTR(pRecommendMonitorModes->hMonitorSourceModeSet),
                          pMonitorSourceMode));
            }

            Status = pRecommendMonitorModes->pMonitorSourceModeSetInterface->pfnReleaseModeInfo(pRecommendMonitorModes->hMonitorSourceModeSet,
                                                                                                pMonitorSourceMode);
            NT_ASSERT(NT_SUCCESS(Status));
        }
    }

    DbgPrint(TRACE_LEVEL_VERBOSE, ("<--- %s\n", __FUNCTION__));
    return Status;
}

NTSTATUS VioGpuDod::EnumVidPnCofuncModality(_In_ CONST DXGKARG_ENUMVIDPNCOFUNCMODALITY *CONST pEnumCofuncModality)
{
    PAGED_CODE();

#if defined(VIOGPU_NATIVE_CONTEXT)
    CountDisplayEvent(4);
#endif
    VIOGPU_ASSERT(pEnumCofuncModality != NULL);
    VIOGPU_NATIVE_VALIDATION_RECORD capture = {};
    capture.Ddi = 2;
    capture.PivotType = pEnumCofuncModality->EnumPivotType;
    capture.PivotSourceId = pEnumCofuncModality->EnumPivot.VidPnSourceId;
    capture.PivotTargetId = pEnumCofuncModality->EnumPivot.VidPnTargetId;
    const auto complete = [&](NTSTATUS status)
    {
#if defined(VIOGPU_NATIVE_CONTEXT)
        RecordNativeValidation(&capture, status);
#endif
        return status;
    };
    DbgPrint(TRACE_LEVEL_VERBOSE, ("---> %s\n", __FUNCTION__));

    D3DKMDT_HVIDPNTOPOLOGY hVidPnTopology = 0;
    D3DKMDT_HVIDPNSOURCEMODESET hVidPnSourceModeSet = 0;
    D3DKMDT_HVIDPNTARGETMODESET hVidPnTargetModeSet = 0;
    CONST DXGK_VIDPN_INTERFACE *pVidPnInterface = NULL;
    CONST DXGK_VIDPNTOPOLOGY_INTERFACE *pVidPnTopologyInterface = NULL;
    CONST DXGK_VIDPNSOURCEMODESET_INTERFACE *pVidPnSourceModeSetInterface = NULL;
    CONST DXGK_VIDPNTARGETMODESET_INTERFACE *pVidPnTargetModeSetInterface = NULL;
    CONST D3DKMDT_VIDPN_PRESENT_PATH *pVidPnPresentPath = NULL;
    CONST D3DKMDT_VIDPN_PRESENT_PATH *pVidPnPresentPathTemp = NULL;
    CONST D3DKMDT_VIDPN_SOURCE_MODE *pVidPnPinnedSourceModeInfo = NULL;
    CONST D3DKMDT_VIDPN_TARGET_MODE *pVidPnPinnedTargetModeInfo = NULL;

    capture.Step = 1; // m_DxgkInterface.DxgkCbQueryVidPnInterface
    NTSTATUS Status = m_DxgkInterface.DxgkCbQueryVidPnInterface(pEnumCofuncModality->hConstrainingVidPn,
                                                                DXGK_VIDPN_INTERFACE_VERSION_V1,
                                                                &pVidPnInterface);
    if (!NT_SUCCESS(Status))
    {
        DbgPrint(TRACE_LEVEL_ERROR,
                 ("DxgkCbQueryVidPnInterface failed with Status = 0x%X, hFunctionalVidPn = 0x%llu\n",
                  Status,
                  LONG_PTR(pEnumCofuncModality->hConstrainingVidPn)));
        return complete(Status);
    }

    capture.Step = 2; // pVidPnInterface->pfnGetTopology
    Status = pVidPnInterface->pfnGetTopology(pEnumCofuncModality->hConstrainingVidPn,
                                             &hVidPnTopology,
                                             &pVidPnTopologyInterface);
    if (!NT_SUCCESS(Status))
    {
        DbgPrint(TRACE_LEVEL_ERROR,
                 ("pfnGetTopology failed with Status = 0x%X, hFunctionalVidPn = 0x%llu\n",
                  Status,
                  LONG_PTR(pEnumCofuncModality->hConstrainingVidPn)));
        return complete(Status);
    }

    capture.Step = 3; // pVidPnTopologyInterface->pfnAcquireFirstPathInfo
    Status = pVidPnTopologyInterface->pfnAcquireFirstPathInfo(hVidPnTopology, &pVidPnPresentPath);
    if (!NT_SUCCESS(Status))
    {
        DbgPrint(TRACE_LEVEL_ERROR,
                 ("pfnAcquireFirstPathInfo failed with Status = 0x%X, hVidPnTopology = 0x%llu\n",
                  Status,
                  LONG_PTR(hVidPnTopology)));
        return complete(Status);
    }

    while (Status != STATUS_GRAPHICS_NO_MORE_ELEMENTS_IN_DATASET)
    {
        const UINT pathCount = capture.PathCount + 1;
        capture = {};
        capture.Ddi = 2;
        capture.PathCount = pathCount;
        capture.PivotType = pEnumCofuncModality->EnumPivotType;
        capture.PivotSourceId = pEnumCofuncModality->EnumPivot.VidPnSourceId;
        capture.PivotTargetId = pEnumCofuncModality->EnumPivot.VidPnTargetId;
        VioGpuCaptureValidationInputs(&capture, NULL, pVidPnPresentPath, NULL);
        capture.Step = 4; // pVidPnInterface->pfnAcquireSourceModeSet
        Status = pVidPnInterface->pfnAcquireSourceModeSet(pEnumCofuncModality->hConstrainingVidPn,
                                                          pVidPnPresentPath->VidPnSourceId,
                                                          &hVidPnSourceModeSet,
                                                          &pVidPnSourceModeSetInterface);
        if (!NT_SUCCESS(Status))
        {
            DbgPrint(TRACE_LEVEL_ERROR,
                     ("pfnAcquireSourceModeSet failed with Status = 0x%X, hConstrainingVidPn = 0x%llu, SourceId = "
                      "0x%llu\n",
                      Status,
                      LONG_PTR(pEnumCofuncModality->hConstrainingVidPn),
                      LONG_PTR(pVidPnPresentPath->VidPnSourceId)));
            break;
        }

        capture.Step = 5; // pVidPnSourceModeSetInterface->pfnAcquirePinnedModeInfo
        Status = pVidPnSourceModeSetInterface->pfnAcquirePinnedModeInfo(hVidPnSourceModeSet,
                                                                        &pVidPnPinnedSourceModeInfo);
        if (!NT_SUCCESS(Status))
        {
            DbgPrint(TRACE_LEVEL_ERROR,
                     ("pfnAcquirePinnedModeInfo failed with Status = 0x%X, hVidPnSourceModeSet = 0x%llu\n",
                      Status,
                      LONG_PTR(hVidPnSourceModeSet)));
            break;
        }

        VioGpuCaptureValidationInputs(&capture, pVidPnPinnedSourceModeInfo, NULL, NULL);
        if (!((pEnumCofuncModality->EnumPivotType == D3DKMDT_EPT_VIDPNSOURCE) &&
              (pEnumCofuncModality->EnumPivot.VidPnSourceId == pVidPnPresentPath->VidPnSourceId)))
        {
            if (pVidPnPinnedSourceModeInfo == NULL)
            {
                capture.Step = 6; // pVidPnInterface->pfnReleaseSourceModeSet
                Status = pVidPnInterface->pfnReleaseSourceModeSet(pEnumCofuncModality->hConstrainingVidPn,
                                                                  hVidPnSourceModeSet);
                if (!NT_SUCCESS(Status))
                {
                    DbgPrint(TRACE_LEVEL_ERROR,
                             ("pfnReleaseSourceModeSet failed with Status = 0x%X, hConstrainingVidPn = 0x%llu, "
                              "hVidPnSourceModeSet = 0x%llu\n",
                              Status,
                              LONG_PTR(pEnumCofuncModality->hConstrainingVidPn),
                              LONG_PTR(hVidPnSourceModeSet)));
                    break;
                }
                hVidPnSourceModeSet = 0;

                capture.Step = 7; // pVidPnInterface->pfnCreateNewSourceModeSet
                Status = pVidPnInterface->pfnCreateNewSourceModeSet(pEnumCofuncModality->hConstrainingVidPn,
                                                                    pVidPnPresentPath->VidPnSourceId,
                                                                    &hVidPnSourceModeSet,
                                                                    &pVidPnSourceModeSetInterface);
                if (!NT_SUCCESS(Status))
                {
                    DbgPrint(TRACE_LEVEL_ERROR,
                             ("pfnCreateNewSourceModeSet failed with Status = 0x%X, hConstrainingVidPn = 0x%llu, "
                              "SourceId = 0x%llu\n",
                              Status,
                              LONG_PTR(pEnumCofuncModality->hConstrainingVidPn),
                              LONG_PTR(pVidPnPresentPath->VidPnSourceId)));
                    break;
                }

                {
                    D3DKMDT_HVIDPNTARGETMODESET targetSet = 0;
                    CONST DXGK_VIDPNTARGETMODESET_INTERFACE *targetInterface = NULL;
                    CONST D3DKMDT_VIDPN_TARGET_MODE *target = NULL;
                    capture.Step = 8; // pVidPnInterface->pfnAcquireTargetModeSet
                    Status = pVidPnInterface->pfnAcquireTargetModeSet(pEnumCofuncModality->hConstrainingVidPn,
                                                                      pVidPnPresentPath->VidPnTargetId,
                                                                      &targetSet,
                                                                      &targetInterface);
                    if (NT_SUCCESS(Status))
                    {
                        capture.Step = 9; // targetInterface->pfnAcquirePinnedModeInfo
                        Status = targetInterface->pfnAcquirePinnedModeInfo(targetSet, &target);
                        if (NT_SUCCESS(Status))
                        {
                            capture.Step = 10; // AddSingleSourceMode
                            VioGpuCaptureValidationInputs(&capture, NULL, NULL,
                                target == NULL ? NULL : &target->VideoSignalInfo);
                            Status = AddSingleSourceMode(pVidPnSourceModeSetInterface,
                                                         hVidPnSourceModeSet,
                                                         pVidPnPresentPath->VidPnSourceId,
                                                         target,
                                                         pVidPnPresentPath);
                            capture.Operations |= 1;
                            capture.SourceModeStatus = static_cast<UINT>(Status);
                        }
                        if (target != NULL)
                        {
                            targetInterface->pfnReleaseModeInfo(targetSet, target);
                        }
                        pVidPnInterface->pfnReleaseTargetModeSet(pEnumCofuncModality->hConstrainingVidPn, targetSet);
                    }
                }

                if (!NT_SUCCESS(Status))
                {
                    DbgPrint(TRACE_LEVEL_ERROR,
                             ("AddSingleSourceMode failed with Status = 0x%X, hFunctionalVidPn = 0x%llu\n",
                              Status,
                              LONG_PTR(pEnumCofuncModality->hConstrainingVidPn)));
                    break;
                }

                capture.Step = 11; // pVidPnInterface->pfnAssignSourceModeSet
                Status = pVidPnInterface->pfnAssignSourceModeSet(pEnumCofuncModality->hConstrainingVidPn,
                                                                 pVidPnPresentPath->VidPnSourceId,
                                                                 hVidPnSourceModeSet);
                if (!NT_SUCCESS(Status))
                {
                    DbgPrint(TRACE_LEVEL_ERROR,
                             ("pfnAssignSourceModeSet failed with Status = 0x%X, hConstrainingVidPn = 0x%llu, SourceId "
                              "= 0x%llu, hVidPnSourceModeSet = 0x%llu\n",
                              Status,
                              LONG_PTR(pEnumCofuncModality->hConstrainingVidPn),
                              LONG_PTR(pVidPnPresentPath->VidPnSourceId),
                              LONG_PTR(hVidPnSourceModeSet)));
                    break;
                }
                hVidPnSourceModeSet = 0;
            }
        }

        if (!((pEnumCofuncModality->EnumPivotType == D3DKMDT_EPT_VIDPNTARGET) &&
              (pEnumCofuncModality->EnumPivot.VidPnTargetId == pVidPnPresentPath->VidPnTargetId)))
        {
            capture.Step = 12; // pVidPnInterface->pfnAcquireTargetModeSet
            Status = pVidPnInterface->pfnAcquireTargetModeSet(pEnumCofuncModality->hConstrainingVidPn,
                                                              pVidPnPresentPath->VidPnTargetId,
                                                              &hVidPnTargetModeSet,
                                                              &pVidPnTargetModeSetInterface);
            if (!NT_SUCCESS(Status))
            {
                DbgPrint(TRACE_LEVEL_ERROR,
                         ("pfnAcquireTargetModeSet failed with Status = 0x%X, hConstrainingVidPn = 0x%llu, TargetId = "
                          "0x%llu\n",
                          Status,
                          LONG_PTR(pEnumCofuncModality->hConstrainingVidPn),
                          LONG_PTR(pVidPnPresentPath->VidPnTargetId)));
                break;
            }

            capture.Step = 13; // pVidPnTargetModeSetInterface->pfnAcquirePinnedModeInfo
            Status = pVidPnTargetModeSetInterface->pfnAcquirePinnedModeInfo(hVidPnTargetModeSet,
                                                                            &pVidPnPinnedTargetModeInfo);
            if (!NT_SUCCESS(Status))
            {
                DbgPrint(TRACE_LEVEL_ERROR,
                         ("pfnAcquirePinnedModeInfo failed with Status = 0x%X, hVidPnTargetModeSet = 0x%llu\n",
                          Status,
                          LONG_PTR(hVidPnTargetModeSet)));
                break;
            }

            VioGpuCaptureValidationInputs(&capture, NULL, NULL,
                pVidPnPinnedTargetModeInfo == NULL ? NULL : &pVidPnPinnedTargetModeInfo->VideoSignalInfo);
            if (pVidPnPinnedTargetModeInfo == NULL)
            {
                capture.Step = 14; // pVidPnInterface->pfnReleaseTargetModeSet
                Status = pVidPnInterface->pfnReleaseTargetModeSet(pEnumCofuncModality->hConstrainingVidPn,
                                                                  hVidPnTargetModeSet);
                if (!NT_SUCCESS(Status))
                {
                    DbgPrint(TRACE_LEVEL_ERROR,
                             ("pfnReleaseTargetModeSet failed with Status = 0x%X, hConstrainingVidPn = 0x%llu, "
                              "hVidPnTargetModeSet = 0x%llu\n",
                              Status,
                              LONG_PTR(pEnumCofuncModality->hConstrainingVidPn),
                              LONG_PTR(hVidPnTargetModeSet)));
                    break;
                }
                hVidPnTargetModeSet = 0;

                capture.Step = 15; // pVidPnInterface->pfnCreateNewTargetModeSet
                Status = pVidPnInterface->pfnCreateNewTargetModeSet(pEnumCofuncModality->hConstrainingVidPn,
                                                                    pVidPnPresentPath->VidPnTargetId,
                                                                    &hVidPnTargetModeSet,
                                                                    &pVidPnTargetModeSetInterface);
                if (!NT_SUCCESS(Status))
                {
                    DbgPrint(TRACE_LEVEL_ERROR,
                             ("pfnCreateNewTargetModeSet failed with Status = 0x%X, hConstrainingVidPn = 0x%llu, "
                              "TargetId = 0x%llu\n",
                              Status,
                              LONG_PTR(pEnumCofuncModality->hConstrainingVidPn),
                              LONG_PTR(pVidPnPresentPath->VidPnTargetId)));
                    break;
                }

                capture.Step = 16; // AddSingleTargetMode
                Status = AddSingleTargetMode(pVidPnTargetModeSetInterface,
                                             hVidPnTargetModeSet,
                                             pVidPnPinnedSourceModeInfo,
                                             pVidPnPresentPath->VidPnSourceId,
                                             pVidPnPresentPath);
                capture.Operations |= 2;
                capture.TargetModeStatus = static_cast<UINT>(Status);

                if (!NT_SUCCESS(Status))
                {
                    DbgPrint(TRACE_LEVEL_ERROR,
                             ("AddSingleTargetMode failed with Status = 0x%X, hFunctionalVidPn = 0x%llu\n",
                              Status,
                              LONG_PTR(pEnumCofuncModality->hConstrainingVidPn)));
                    break;
                }

                capture.Step = 17; // pVidPnInterface->pfnAssignTargetModeSet
                Status = pVidPnInterface->pfnAssignTargetModeSet(pEnumCofuncModality->hConstrainingVidPn,
                                                                 pVidPnPresentPath->VidPnTargetId,
                                                                 hVidPnTargetModeSet);
                if (!NT_SUCCESS(Status))
                {
                    DbgPrint(TRACE_LEVEL_ERROR,
                             ("pfnAssignTargetModeSet failed with Status = 0x%X, hConstrainingVidPn = 0x%llu, TargetId "
                              "= 0x%llu, hVidPnTargetModeSet = 0x%llu\n",
                              Status,
                              LONG_PTR(pEnumCofuncModality->hConstrainingVidPn),
                              LONG_PTR(pVidPnPresentPath->VidPnTargetId),
                              LONG_PTR(hVidPnTargetModeSet)));
                    break;
                }
                hVidPnTargetModeSet = 0;
            }
            else
            {
                capture.Step = 18; // pVidPnTargetModeSetInterface->pfnReleaseModeInfo
                Status = pVidPnTargetModeSetInterface->pfnReleaseModeInfo(hVidPnTargetModeSet,
                                                                          pVidPnPinnedTargetModeInfo);
                if (!NT_SUCCESS(Status))
                {
                    DbgPrint(TRACE_LEVEL_ERROR,
                             ("pfnReleaseModeInfo failed with Status = 0x%X, hVidPnTargetModeSet = 0x%llu, "
                              "pVidPnPinnedTargetModeInfo = %p\n",
                              Status,
                              LONG_PTR(hVidPnTargetModeSet),
                              pVidPnPinnedTargetModeInfo));
                    break;
                }
                pVidPnPinnedTargetModeInfo = NULL;

                capture.Step = 19; // pVidPnInterface->pfnReleaseTargetModeSet
                Status = pVidPnInterface->pfnReleaseTargetModeSet(pEnumCofuncModality->hConstrainingVidPn,
                                                                  hVidPnTargetModeSet);
                if (!NT_SUCCESS(Status))
                {
                    DbgPrint(TRACE_LEVEL_ERROR,
                             ("pfnReleaseTargetModeSet failed with Status = 0x%X, hConstrainingVidPn = 0x%llu, "
                              "hVidPnTargetModeSet = 0x%llu\n",
                              Status,
                              LONG_PTR(pEnumCofuncModality->hConstrainingVidPn),
                              LONG_PTR(hVidPnTargetModeSet)));
                    break;
                }
                hVidPnTargetModeSet = 0;
            }
        }

        BOOLEAN diagnosticCofunctional = FALSE;
#if defined(VIOGPU_NATIVE_CONTEXT)
        if (NativeScanoutDiagnosticEnabled() && SupportsNativeScanoutGeometry())
        {
            // The target can be the enumeration pivot, so inspect it even
            // when its mode set was intentionally left untouched above.
            D3DKMDT_HVIDPNTARGETMODESET targetSet = 0;
            CONST DXGK_VIDPNTARGETMODESET_INTERFACE *targetInterface = NULL;
            CONST D3DKMDT_VIDPN_TARGET_MODE *target = NULL;
            capture.Step = 20; // pVidPnInterface->pfnAcquireTargetModeSet
            Status = pVidPnInterface->pfnAcquireTargetModeSet(pEnumCofuncModality->hConstrainingVidPn,
                pVidPnPresentPath->VidPnTargetId, &targetSet, &targetInterface);
            if (!NT_SUCCESS(Status)) break;
            capture.Step = 21; // targetInterface->pfnAcquirePinnedModeInfo
            Status = targetInterface->pfnAcquirePinnedModeInfo(targetSet, &target);
            if (NT_SUCCESS(Status))
            {
                VioGpuCaptureValidationInputs(&capture, NULL, NULL, target == NULL ? NULL : &target->VideoSignalInfo);
                diagnosticCofunctional = NativeDiagnosticModeCofunctional(pVidPnPinnedSourceModeInfo,
                    target, pVidPnPresentPath, &capture);
            }
            if (target != NULL)
            {
                const NTSTATUS released = targetInterface->pfnReleaseModeInfo(targetSet, target);
                if (NT_SUCCESS(Status))
                {
                    Status = released;
                    if (!NT_SUCCESS(Status)) capture.Step = 26; // cofunctionality target release
                }
            }
            const NTSTATUS released = pVidPnInterface->pfnReleaseTargetModeSet(
                pEnumCofuncModality->hConstrainingVidPn, targetSet);
            if (NT_SUCCESS(Status))
            {
                Status = released;
                if (!NT_SUCCESS(Status)) capture.Step = 27; // cofunctionality target set release
            }
            if (!NT_SUCCESS(Status)) break;
        }
#else
        UNREFERENCED_PARAMETER(diagnosticCofunctional);
#endif

        if (pVidPnPinnedSourceModeInfo != NULL)
        {
            capture.Step = 22; // pVidPnSourceModeSetInterface->pfnReleaseModeInfo
            Status = pVidPnSourceModeSetInterface->pfnReleaseModeInfo(hVidPnSourceModeSet, pVidPnPinnedSourceModeInfo);
            if (!NT_SUCCESS(Status))
            {
                DbgPrint(TRACE_LEVEL_ERROR,
                         ("pfnReleaseModeInfo failed with Status = 0x%X, hVidPnSourceModeSet = 0x%llu, "
                          "pVidPnPinnedSourceModeInfo = %p\n",
                          Status,
                          LONG_PTR(hVidPnSourceModeSet),
                          pVidPnPinnedSourceModeInfo));
                break;
            }
            pVidPnPinnedSourceModeInfo = NULL;
        }

        if (hVidPnSourceModeSet != 0)
        {
            capture.Step = 23; // pVidPnInterface->pfnReleaseSourceModeSet
            Status = pVidPnInterface->pfnReleaseSourceModeSet(pEnumCofuncModality->hConstrainingVidPn,
                                                              hVidPnSourceModeSet);
            if (!NT_SUCCESS(Status))
            {
                DbgPrint(TRACE_LEVEL_ERROR,
                         ("pfnReleaseSourceModeSet failed with Status = 0x%X, hConstrainingVidPn = 0x%llu, "
                          "hVidPnSourceModeSet = 0x%llu\n",
                          Status,
                          LONG_PTR(pEnumCofuncModality->hConstrainingVidPn),
                          LONG_PTR(hVidPnSourceModeSet)));
                break;
            }
            hVidPnSourceModeSet = 0;
        }

        D3DKMDT_VIDPN_PRESENT_PATH LocalVidPnPresentPath = *pVidPnPresentPath;
        BOOLEAN SupportFieldsModified = FALSE;

        if (!((pEnumCofuncModality->EnumPivotType == D3DKMDT_EPT_SCALING) &&
              (pEnumCofuncModality->EnumPivot.VidPnSourceId == pVidPnPresentPath->VidPnSourceId) &&
              (pEnumCofuncModality->EnumPivot.VidPnTargetId == pVidPnPresentPath->VidPnTargetId)))
        {
            if (pVidPnPresentPath->ContentTransformation.Scaling == D3DKMDT_VPPS_UNPINNED)
            {
                RtlZeroMemory(&(LocalVidPnPresentPath.ContentTransformation.ScalingSupport),
                              sizeof(D3DKMDT_VIDPN_PRESENT_PATH_SCALING_SUPPORT));
                LocalVidPnPresentPath.ContentTransformation.ScalingSupport.Identity = 1;
                LocalVidPnPresentPath.ContentTransformation.ScalingSupport.Centered = 1;
#if defined(VIOGPU_NATIVE_CONTEXT)
                if (pVidPnPresentPath->ContentTransformation.Rotation == D3DKMDT_VPPR_ROTATE90)
                {
                    LocalVidPnPresentPath.ContentTransformation.ScalingSupport.Identity = diagnosticCofunctional;
                    LocalVidPnPresentPath.ContentTransformation.ScalingSupport.Centered = 0;
                }
#endif
                SupportFieldsModified = TRUE;
            }
        }

        if (!((pEnumCofuncModality->EnumPivotType == D3DKMDT_EPT_ROTATION) &&
              (pEnumCofuncModality->EnumPivot.VidPnSourceId == pVidPnPresentPath->VidPnSourceId) &&
              (pEnumCofuncModality->EnumPivot.VidPnTargetId == pVidPnPresentPath->VidPnTargetId)))
        {
            if (pVidPnPresentPath->ContentTransformation.Rotation == D3DKMDT_VPPR_UNPINNED)
            {
                RtlZeroMemory(&LocalVidPnPresentPath.ContentTransformation.RotationSupport,
                              sizeof(LocalVidPnPresentPath.ContentTransformation.RotationSupport));
                LocalVidPnPresentPath.ContentTransformation.RotationSupport.Identity = 1;
#if (DXGKDDI_INTERFACE_VERSION >= DXGKDDI_INTERFACE_VERSION_WDDM1_3)
                // Windows requires a zero-offset primary path even when only
                // identity rotation is supported. Clearing every offset bit
                // triggers VIDEO_DXGKRNL_FATAL_ERROR (0x113/0x1c) in
                // UpdatePathSupportInfo on test-signed systems.
                LocalVidPnPresentPath.ContentTransformation.RotationSupport.Offset0 = 1;
#endif
#if defined(VIOGPU_NATIVE_CONTEXT)
                LocalVidPnPresentPath.ContentTransformation.RotationSupport.Rotate90 =
                    diagnosticCofunctional ? 1 : 0;
#else
                LocalVidPnPresentPath.ContentTransformation.RotationSupport.Rotate90 = 1;
#endif
                LocalVidPnPresentPath.ContentTransformation.RotationSupport.Rotate180 = 0;
                LocalVidPnPresentPath.ContentTransformation.RotationSupport.Rotate270 = 0;
                SupportFieldsModified = TRUE;
            }
        }

        if (SupportFieldsModified)
        {
            capture.Step = 24; // pVidPnTopologyInterface->pfnUpdatePathSupportInfo
            Status = pVidPnTopologyInterface->pfnUpdatePathSupportInfo(hVidPnTopology, &LocalVidPnPresentPath);
            if (!NT_SUCCESS(Status))
            {
                DbgPrint(TRACE_LEVEL_ERROR,
                         ("pfnUpdatePathSupportInfo failed with Status = 0x%X, hVidPnTopology = 0x%llu\n",
                          Status,
                          LONG_PTR(hVidPnTopology)));
                break;
            }
        }

        VioGpuCaptureValidationInputs(&capture, NULL, &LocalVidPnPresentPath, NULL);
        pVidPnPresentPathTemp = pVidPnPresentPath;
        capture.Step = 25; // pVidPnTopologyInterface->pfnAcquireNextPathInfo
        Status = pVidPnTopologyInterface->pfnAcquireNextPathInfo(hVidPnTopology,
                                                                 pVidPnPresentPathTemp,
                                                                 &pVidPnPresentPath);
        if (!NT_SUCCESS(Status))
        {
            DbgPrint(TRACE_LEVEL_ERROR,
                     ("pfnAcquireNextPathInfo failed with Status = 0x%X, hVidPnTopology = 0x%llu, "
                      "pVidPnPresentPathTemp = %p\n",
                      Status,
                      LONG_PTR(hVidPnTopology),
                      pVidPnPresentPathTemp));
            break;
        }

        NTSTATUS TempStatus = pVidPnTopologyInterface->pfnReleasePathInfo(hVidPnTopology, pVidPnPresentPathTemp);
        if (!NT_SUCCESS(TempStatus))
        {
            DbgPrint(TRACE_LEVEL_ERROR,
                     ("pfnReleasePathInfo failed with Status = 0x%X, hVidPnTopology = 0x%llu, pVidPnPresentPathTemp = "
                      "%p\n",
                      TempStatus,
                      LONG_PTR(hVidPnTopology),
                      pVidPnPresentPathTemp));
            Status = TempStatus;
            capture.Step = 28; // pfnReleasePathInfo
            break;
        }
        pVidPnPresentPathTemp = NULL;
    }

    if (Status == STATUS_GRAPHICS_NO_MORE_ELEMENTS_IN_DATASET)
    {
        Status = STATUS_SUCCESS;
    }

    NTSTATUS TempStatus = STATUS_NOT_FOUND;

    if ((pVidPnSourceModeSetInterface != NULL) && (pVidPnPinnedSourceModeInfo != NULL))
    {
        TempStatus = pVidPnSourceModeSetInterface->pfnReleaseModeInfo(hVidPnSourceModeSet, pVidPnPinnedSourceModeInfo);
        VIOGPU_ASSERT_CHK(NT_SUCCESS(TempStatus));
    }

    if ((pVidPnTargetModeSetInterface != NULL) && (pVidPnPinnedTargetModeInfo != NULL))
    {
        TempStatus = pVidPnTargetModeSetInterface->pfnReleaseModeInfo(hVidPnTargetModeSet, pVidPnPinnedTargetModeInfo);
        VIOGPU_ASSERT_CHK(NT_SUCCESS(TempStatus));
    }

    if (pVidPnPresentPath != NULL)
    {
        TempStatus = pVidPnTopologyInterface->pfnReleasePathInfo(hVidPnTopology, pVidPnPresentPath);
        VIOGPU_ASSERT_CHK(NT_SUCCESS(TempStatus));
    }

    if (pVidPnPresentPathTemp != NULL)
    {
        TempStatus = pVidPnTopologyInterface->pfnReleasePathInfo(hVidPnTopology, pVidPnPresentPathTemp);
        VIOGPU_ASSERT_CHK(NT_SUCCESS(TempStatus));
    }

    if (hVidPnSourceModeSet != 0)
    {
        TempStatus = pVidPnInterface->pfnReleaseSourceModeSet(pEnumCofuncModality->hConstrainingVidPn,
                                                              hVidPnSourceModeSet);
        VIOGPU_ASSERT_CHK(NT_SUCCESS(TempStatus));
    }

    if (hVidPnTargetModeSet != 0)
    {
        TempStatus = pVidPnInterface->pfnReleaseTargetModeSet(pEnumCofuncModality->hConstrainingVidPn,
                                                              hVidPnTargetModeSet);
        VIOGPU_ASSERT_CHK(NT_SUCCESS(TempStatus));
    }

    VIOGPU_ASSERT_CHK(TempStatus == STATUS_NOT_FOUND || Status != STATUS_SUCCESS);

    DbgPrint(TRACE_LEVEL_VERBOSE, ("<--- %s\n", __FUNCTION__));
    return complete(Status);
}

NTSTATUS VioGpuDod::SetVidPnSourceVisibility(_In_ CONST DXGKARG_SETVIDPNSOURCEVISIBILITY *pSetVidPnSourceVisibility)
{
    PAGED_CODE();

#if defined(VIOGPU_NATIVE_CONTEXT)
    CountDisplayEvent(17);
#endif
    DbgPrint(TRACE_LEVEL_VERBOSE, ("---> %s\n", __FUNCTION__));

    VIOGPU_ASSERT(pSetVidPnSourceVisibility != NULL);
    VIOGPU_ASSERT((pSetVidPnSourceVisibility->VidPnSourceId < MAX_VIEWS) ||
                  (pSetVidPnSourceVisibility->VidPnSourceId == D3DDDI_ID_ALL));

    if (pSetVidPnSourceVisibility->Visible)
    {
        m_CurrentMode.Flags.FullscreenPresent = TRUE;
    }
    else
    {
#if !defined(VIOGPU_NATIVE_CONTEXT)
        m_pHWDevice->BlackOutScreen(&m_CurrentMode);
#endif
    }

    m_CurrentMode.Flags.SourceNotVisible = !(pSetVidPnSourceVisibility->Visible);

    DbgPrint(TRACE_LEVEL_VERBOSE, ("<--- %s\n", __FUNCTION__));

    return STATUS_SUCCESS;
}

NTSTATUS VioGpuDod::CommitVidPn(_In_ CONST DXGKARG_COMMITVIDPN *CONST pCommitVidPn, D3DDDIFORMAT requiredOutputFormat)
{
    PAGED_CODE();

#if (DXGKDDI_INTERFACE_VERSION >= DXGKDDI_INTERFACE_VERSION_WDDM2_3)
    ColorStateOperation colorOperation(this);
    if (!colorOperation.Acquired())
    {
        return STATUS_DEVICE_NOT_READY;
    }
    ClearColorPresentCompletion();
#endif

#if defined(VIOGPU_NATIVE_CONTEXT)
    CountDisplayEvent(5);
    RecordDisplayValue(6, STATUS_PENDING);
#endif
    DbgPrint(TRACE_LEVEL_VERBOSE, ("---> %s\n", __FUNCTION__));

    VIOGPU_ASSERT(pCommitVidPn != NULL);
    // A whole-VidPN modeset uses ID_ALL, which is not an identifier accepted
    // by the per-source mode/topology callbacks. This adapter has one source
    // and one target, so the complete transaction resolves to source zero.
    static_assert(MAX_VIEWS == 1 && MAX_CHILDREN == 1, "CommitVidPn requires one-source transaction semantics");
    const D3DDDI_VIDEO_PRESENT_SOURCE_ID sourceId = pCommitVidPn->AffectedVidPnSourceId == D3DDDI_ID_ALL ? 0
                                                                                                         : pCommitVidPn->AffectedVidPnSourceId;
    if (sourceId >= MAX_VIEWS)
    {
#if defined(VIOGPU_NATIVE_CONTEXT)
        RecordDisplayValue(6, STATUS_GRAPHICS_INVALID_VIDEO_PRESENT_SOURCE);
#endif
        return STATUS_GRAPHICS_INVALID_VIDEO_PRESENT_SOURCE;
    }

    NTSTATUS Status;
    SIZE_T NumPaths = 0;
    SIZE_T NumPathsFromSource = 0;
    D3DKMDT_HVIDPNTOPOLOGY hVidPnTopology = 0;
    D3DKMDT_HVIDPNSOURCEMODESET hVidPnSourceModeSet = 0;
    CONST DXGK_VIDPN_INTERFACE *pVidPnInterface = NULL;
    CONST DXGK_VIDPNTOPOLOGY_INTERFACE *pVidPnTopologyInterface = NULL;
    CONST DXGK_VIDPNSOURCEMODESET_INTERFACE *pVidPnSourceModeSetInterface = NULL;
    CONST D3DKMDT_VIDPN_PRESENT_PATH *pVidPnPresentPath = NULL;
    CONST D3DKMDT_VIDPN_SOURCE_MODE *pPinnedVidPnSourceModeInfo = NULL;
    D3DKMDT_HVIDPNTARGETMODESET hTargetModeSet = 0;
    CONST DXGK_VIDPNTARGETMODESET_INTERFACE *pTargetInterface = NULL;
    CONST D3DKMDT_VIDPN_TARGET_MODE *pPinnedTarget = NULL;
    D3DKMDT_VIDPN_SOURCE_MODE preparedSource = {};
    D3DKMDT_VIDPN_PRESENT_PATH preparedPath = {};
    D3DKMDT_VIDEO_SIGNAL_INFO preparedSignal = {};
    bool applyPreparedMode = false;

    if (pCommitVidPn->Flags.PathPoweredOff)
    {
#if defined(VIOGPU_NATIVE_CONTEXT)
        CountDisplayEvent(16);
#endif
#if (DXGKDDI_INTERFACE_VERSION >= DXGKDDI_INTERFACE_VERSION_WDDM2_3)
        UINT previousResource = 0;
        // Powering the target off supersedes an unbound MMIO flip, which must
        // not rebind a primary behind the unbind below.
        AcquireFlipApply();
        (VOID) TakePendingFlip();
        const auto result = Set2DScanout(0, 0, 0, 0, &previousResource);
        ReleaseFlipApply();
        Status = result == VioGpuHostContextConfirmed ? STATUS_SUCCESS : STATUS_DEVICE_NOT_READY;
        if (NT_SUCCESS(Status))
        {
            m_ColorTargetPoweredOff = TRUE;
            DisarmCrtcVsyncTimer();
            SetCrtcVsyncPrimaryAddress(0);
        }
#else
        Status = STATUS_SUCCESS;
#endif
        goto CommitVidPnExit;
    }

    Status = m_DxgkInterface.DxgkCbQueryVidPnInterface(pCommitVidPn->hFunctionalVidPn,
                                                       DXGK_VIDPN_INTERFACE_VERSION_V1,
                                                       &pVidPnInterface);
    if (!NT_SUCCESS(Status))
    {
        DbgPrint(TRACE_LEVEL_ERROR,
                 ("DxgkCbQueryVidPnInterface failed with Status = 0x%X, hFunctionalVidPn = 0x%llu\n",
                  Status,
                  LONG_PTR(pCommitVidPn->hFunctionalVidPn)));
        goto CommitVidPnExit;
    }

    Status = pVidPnInterface->pfnGetTopology(pCommitVidPn->hFunctionalVidPn, &hVidPnTopology, &pVidPnTopologyInterface);
    if (!NT_SUCCESS(Status))
    {
        DbgPrint(TRACE_LEVEL_ERROR,
                 ("pfnGetTopology failed with Status = 0x%X, hFunctionalVidPn = 0x%llu\n",
                  Status,
                  LONG_PTR(pCommitVidPn->hFunctionalVidPn)));
        goto CommitVidPnExit;
    }

    Status = pVidPnTopologyInterface->pfnGetNumPaths(hVidPnTopology, &NumPaths);
#if defined(VIOGPU_NATIVE_CONTEXT)
    if (NT_SUCCESS(Status))
    {
        RecordDisplayValue(14, static_cast<LONG>(NumPaths));
    }
#endif
    if (!NT_SUCCESS(Status))
    {
        DbgPrint(TRACE_LEVEL_ERROR,
                 ("pfnGetNumPaths failed with Status = 0x%X, hVidPnTopology = 0x%llu\n",
                  Status,
                  LONG_PTR(hVidPnTopology)));
        goto CommitVidPnExit;
    }

    if (NumPaths > MAX_CHILDREN)
    {
        Status = STATUS_GRAPHICS_VIDPN_MODALITY_NOT_SUPPORTED;
        goto CommitVidPnExit;
    }
    if (NumPaths != 0)
    {
        Status = pVidPnInterface->pfnAcquireSourceModeSet(pCommitVidPn->hFunctionalVidPn,
                                                          sourceId,
                                                          &hVidPnSourceModeSet,
                                                          &pVidPnSourceModeSetInterface);
        if (!NT_SUCCESS(Status))
        {
            DbgPrint(TRACE_LEVEL_ERROR,
                     ("pfnAcquireSourceModeSet failed with Status = 0x%X, hFunctionalVidPn = 0x%llu, SourceId = "
                      "0x%I64x\n",
                      Status,
                      LONG_PTR(pCommitVidPn->hFunctionalVidPn),
                      sourceId));
            goto CommitVidPnExit;
        }

        Status = pVidPnSourceModeSetInterface->pfnAcquirePinnedModeInfo(hVidPnSourceModeSet,
                                                                        &pPinnedVidPnSourceModeInfo);
        if (!NT_SUCCESS(Status))
        {
            DbgPrint(TRACE_LEVEL_ERROR,
                     ("pfnAcquirePinnedModeInfo failed with Status = 0x%X, hFunctionalVidPn = 0x%llu\n",
                      Status,
                      LONG_PTR(pCommitVidPn->hFunctionalVidPn)));
            goto CommitVidPnExit;
        }
    }
    else
    {
        pPinnedVidPnSourceModeInfo = NULL;
    }

#if defined(VIOGPU_NATIVE_CONTEXT)
    RecordDisplayValue(15, pPinnedVidPnSourceModeInfo != NULL ? 1 : 0);
#endif
    if (pPinnedVidPnSourceModeInfo == NULL)
    {
        Status = requiredOutputFormat == D3DDDIFMT_UNKNOWN ? STATUS_SUCCESS
                                                           : STATUS_GRAPHICS_VIDPN_MODALITY_NOT_SUPPORTED;
        goto CommitVidPnExit;
    }

    Status = IsVidPnSourceModeFieldsValid(pPinnedVidPnSourceModeInfo);
    if (!NT_SUCCESS(Status))
    {
        goto CommitVidPnExit;
    }
    if (requiredOutputFormat != D3DDDIFMT_UNKNOWN &&
        pPinnedVidPnSourceModeInfo->Format.Graphics.PixelFormat != requiredOutputFormat)
    {
        // This single-plane path does not silently convert an eight-bit SDR
        // primary into a ten-bit PQ output, or vice versa.
        Status = STATUS_GRAPHICS_VIDPN_MODALITY_NOT_SUPPORTED;
        goto CommitVidPnExit;
    }

    Status = pVidPnTopologyInterface->pfnGetNumPathsFromSource(hVidPnTopology, sourceId, &NumPathsFromSource);
    if (!NT_SUCCESS(Status))
    {
        DbgPrint(TRACE_LEVEL_ERROR,
                 ("pfnGetNumPathsFromSource failed with Status = 0x%X, hVidPnTopology = 0x%llu\n",
                  Status,
                  LONG_PTR(hVidPnTopology)));
        goto CommitVidPnExit;
    }

    if (NumPathsFromSource > MAX_CHILDREN || NumPathsFromSource > NumPaths)
    {
        Status = STATUS_GRAPHICS_VIDPN_MODALITY_NOT_SUPPORTED;
        goto CommitVidPnExit;
    }
    for (SIZE_T PathIndex = 0; PathIndex < NumPathsFromSource; ++PathIndex)
    {
        D3DDDI_VIDEO_PRESENT_TARGET_ID TargetId = D3DDDI_ID_UNINITIALIZED;
        Status = pVidPnTopologyInterface->pfnEnumPathTargetsFromSource(hVidPnTopology, sourceId, PathIndex, &TargetId);
        if (!NT_SUCCESS(Status))
        {
            DbgPrint(TRACE_LEVEL_ERROR,
                     ("pfnEnumPathTargetsFromSource failed with Status = 0x%X, hVidPnTopology = 0x%llu, SourceId = "
                      "0x%I64x, PathIndex = 0x%I64x\n",
                      Status,
                      LONG_PTR(hVidPnTopology),
                      sourceId,
                      PathIndex));
            goto CommitVidPnExit;
        }

        Status = pVidPnTopologyInterface->pfnAcquirePathInfo(hVidPnTopology, sourceId, TargetId, &pVidPnPresentPath);
        if (!NT_SUCCESS(Status))
        {
            DbgPrint(TRACE_LEVEL_ERROR,
                     ("pfnAcquirePathInfo failed with Status = 0x%X, hVidPnTopology = 0x%llu, SourceId = 0x%I64x, "
                      "TargetId = 0x%I64x\n",
                      Status,
                      LONG_PTR(hVidPnTopology),
                      sourceId,
                      TargetId));
            goto CommitVidPnExit;
        }

        Status = pVidPnInterface->pfnAcquireTargetModeSet(pCommitVidPn->hFunctionalVidPn,
                                                          TargetId,
                                                          &hTargetModeSet,
                                                          &pTargetInterface);
        if (!NT_SUCCESS(Status))
        {
            goto CommitVidPnExit;
        }
        Status = pTargetInterface->pfnAcquirePinnedModeInfo(hTargetModeSet, &pPinnedTarget);
        if (!NT_SUCCESS(Status))
        {
            goto CommitVidPnExit;
        }
        if (pPinnedTarget == NULL)
        {
            Status = STATUS_GRAPHICS_VIDPN_MODALITY_NOT_SUPPORTED;
            goto CommitVidPnExit;
        }
#if defined(VIOGPU_NATIVE_CONTEXT)
        RecordNativeDiagnosticDdi(pPinnedVidPnSourceModeInfo, pVidPnPresentPath,
            &pPinnedTarget->VideoSignalInfo, pCommitVidPn->hPrimaryAllocation, 1, STATUS_PENDING);
#endif
        Status = IsVidPnPathFieldsValid(pVidPnPresentPath);
        if (!NT_SUCCESS(Status)) goto CommitVidPnExit;
        /* Borrowed VidPN records cannot outlive their mode sets. Copy the
         * validated one-path transaction, release every handle, then perform
         * the only hardware commit. Cleanup failure must not report a failed
         * CommitVidPn after a new mode has already become active. */
        preparedSource = *pPinnedVidPnSourceModeInfo;
        preparedPath = *pVidPnPresentPath;
        preparedSignal = pPinnedTarget->VideoSignalInfo;
        applyPreparedMode = true;
    }

CommitVidPnExit:

    NTSTATUS TempStatus = STATUS_SUCCESS;

    if (pPinnedTarget != NULL)
    {
        TempStatus = pTargetInterface->pfnReleaseModeInfo(hTargetModeSet, pPinnedTarget);
        if (NT_SUCCESS(Status) && !NT_SUCCESS(TempStatus)) Status = TempStatus;
    }
    if (hTargetModeSet != 0)
    {
        TempStatus = pVidPnInterface->pfnReleaseTargetModeSet(pCommitVidPn->hFunctionalVidPn, hTargetModeSet);
        if (NT_SUCCESS(Status) && !NT_SUCCESS(TempStatus)) Status = TempStatus;
    }

    if ((pVidPnSourceModeSetInterface != NULL) && (hVidPnSourceModeSet != 0) && (pPinnedVidPnSourceModeInfo != NULL))
    {
        TempStatus = pVidPnSourceModeSetInterface->pfnReleaseModeInfo(hVidPnSourceModeSet, pPinnedVidPnSourceModeInfo);
        if (NT_SUCCESS(Status) && !NT_SUCCESS(TempStatus)) Status = TempStatus;
    }

    if ((pVidPnInterface != NULL) && (pCommitVidPn->hFunctionalVidPn != 0) && (hVidPnSourceModeSet != 0))
    {
        TempStatus = pVidPnInterface->pfnReleaseSourceModeSet(pCommitVidPn->hFunctionalVidPn, hVidPnSourceModeSet);
        if (NT_SUCCESS(Status) && !NT_SUCCESS(TempStatus)) Status = TempStatus;
    }

    if ((pVidPnTopologyInterface != NULL) && (hVidPnTopology != 0) && (pVidPnPresentPath != NULL))
    {
        TempStatus = pVidPnTopologyInterface->pfnReleasePathInfo(hVidPnTopology, pVidPnPresentPath);
        if (NT_SUCCESS(Status) && !NT_SUCCESS(TempStatus)) Status = TempStatus;
    }

    if (NT_SUCCESS(Status) && applyPreparedMode)
        Status = SetSourceModeAndPath(&preparedSource, &preparedPath, &preparedSignal, pCommitVidPn->hPrimaryAllocation);

#if defined(VIOGPU_NATIVE_CONTEXT)
    RecordDisplayValue(6, Status);
#endif
    DbgPrint(TRACE_LEVEL_VERBOSE, ("<--- %s status=0x%08X source=%u\n", __FUNCTION__, Status, sourceId));

    return Status;
}

NTSTATUS VioGpuDod::SetSourceModeAndPath(CONST D3DKMDT_VIDPN_SOURCE_MODE *pSourceMode,
                                         CONST D3DKMDT_VIDPN_PRESENT_PATH *pPath,
                                         CONST D3DKMDT_VIDEO_SIGNAL_INFO *pTargetSignal,
                                         HANDLE hPrimaryAllocation)
{
    PAGED_CODE();
    VIOGPU_ASSERT(pPath->VidPnSourceId < MAX_VIEWS);

#if defined(VIOGPU_NATIVE_CONTEXT)
    static_assert(D3DKMDT_VPPR_IDENTITY == 1, "native committed rotation policy");
    if (pPath->ContentTransformation.Rotation == D3DKMDT_VPPR_ROTATE90 && NativeScanoutDiagnosticEnabled())
        return SetNativeDiagnosticModeAndPath(pSourceMode, pPath, pTargetSignal, hPrimaryAllocation);
    if (!VioGpuNativeCommittedRotationSupported(pPath->ContentTransformation.Rotation))
        return STATUS_GRAPHICS_VIDPN_MODALITY_NOT_SUPPORTED;
    /* An acknowledged physical profile has no scalar/CCD-only rollback.
     * Restoring identity requires a drained reset, then genuine mode0 bootstrap. */
    if (!NativeScanoutBindingCurrent(NULL)) return STATUS_GRAPHICS_VIDPN_MODALITY_NOT_SUPPORTED;
#else
    UNREFERENCED_PARAMETER(hPrimaryAllocation);
#endif

    // Validate the complete target signal before changing current geometry.
    USHORT selected = MAXUSHORT;
    for (USHORT index = 0; index < m_pHWDevice->GetModeCount(); ++index)
    {
        D3DKMDT_VIDEO_SIGNAL_INFO signal = {};
        BuildVideoSignalInfo(&signal, m_pHWDevice->GetModeInfo(index));
        if (signal.ActiveSize.cx == pSourceMode->Format.Graphics.PrimSurfSize.cx &&
            signal.ActiveSize.cy == pSourceMode->Format.Graphics.PrimSurfSize.cy &&
            signal.ActiveSize.cx == pTargetSignal->ActiveSize.cx &&
            signal.ActiveSize.cy == pTargetSignal->ActiveSize.cy &&
            signal.TotalSize.cx == pTargetSignal->TotalSize.cx && signal.TotalSize.cy == pTargetSignal->TotalSize.cy &&
            signal.PixelRate == pTargetSignal->PixelRate && pTargetSignal->ScanLineOrdering == D3DDDI_VSSLO_PROGRESSIVE)
        {
            selected = index;
            break;
        }
    }
    if (selected == MAXUSHORT)
    {
        return STATUS_GRAPHICS_VIDPN_MODALITY_NOT_SUPPORTED;
    }

    NTSTATUS Status = STATUS_SUCCESS;
#if defined(VIOGPU_NATIVE_CONTEXT)
    if (!AcquireNativeSubmissionOperation())
        return STATUS_DEVICE_NOT_READY;
    AcquireFlipApply();
    CURRENT_MODE candidate = m_CurrentMode;
    CURRENT_MODE *pCurrentMode = &candidate;
    VIOGPU_NATIVE_FRAMEBUFFER *prepared = NULL;
    KIRQL timingIrql;
    KeAcquireSpinLock(&m_CrtcTimingLock, &timingIrql);
    const VIOGPU_DISPLAY_TIMING previousTiming = m_CrtcTiming;
    const LONGLONG previousPeriod = m_CrtcPeriodTicks;
    const LONGLONG previousEpoch = m_CrtcEpoch;
    KeReleaseSpinLock(&m_CrtcTimingLock, timingIrql);
#else
    CURRENT_MODE *pCurrentMode = &m_CurrentMode;
#endif
#if (DXGKDDI_INTERFACE_VERSION >= DXGKDDI_INTERFACE_VERSION_WDDM2_3)
    // A ten-bit source mode owns real RGB10A2 storage. Every eight-bit source
    // mode keeps the X8R8G8B8 driver framebuffer of the SDR baseline, so an
    // unchanged SDR mode never recreates or re-formats the host resource.
    const D3DDDIFORMAT storageFormat =
        VioGpuIsHighPrecisionSourceFormat(pSourceMode->Format.Graphics.PixelFormat)
            ? pSourceMode->Format.Graphics.PixelFormat
            : D3DDDIFMT_X8R8G8B8;
#else
    // The default WDDM 2.0 build offers only the eight-bit source mode and
    // preserves the framebuffer storage format exactly as before.
    const D3DDDIFORMAT storageFormat = pCurrentMode->DispInfo.ColorFormat;
#endif
    const bool resize = !pCurrentMode->Flags.FrameBufferIsActive ||
                        pCurrentMode->DispInfo.ColorFormat != storageFormat ||
                        pCurrentMode->DispInfo.Width != pSourceMode->Format.Graphics.PrimSurfSize.cx ||
                        pCurrentMode->DispInfo.Height != pSourceMode->Format.Graphics.PrimSurfSize.cy;
    DbgPrint(TRACE_LEVEL_FATAL,
             ("---> %s (%dx%d)\n",
              __FUNCTION__,
              pSourceMode->Format.Graphics.VisibleRegionSize.cx,
              pSourceMode->Format.Graphics.VisibleRegionSize.cy));
    pCurrentMode->Scaling = pPath->ContentTransformation.Scaling;
    pCurrentMode->SrcModeWidth = pSourceMode->Format.Graphics.VisibleRegionSize.cx;
    pCurrentMode->SrcModeHeight = pSourceMode->Format.Graphics.VisibleRegionSize.cy;
    pCurrentMode->Rotation = pPath->ContentTransformation.Rotation;

    pCurrentMode->DispInfo.Width = pSourceMode->Format.Graphics.PrimSurfSize.cx;
    pCurrentMode->DispInfo.Height = pSourceMode->Format.Graphics.PrimSurfSize.cy;
    pCurrentMode->DispInfo.ColorFormat = storageFormat;
    pCurrentMode->DispInfo.Pitch = pSourceMode->Format.Graphics.PrimSurfSize.cx *
                                   BPPFromPixelFormat(pCurrentMode->DispInfo.ColorFormat) / BITS_PER_BYTE;

    pCurrentMode->Flags.FullscreenPresent = TRUE;
#if defined(VIOGPU_NATIVE_CONTEXT)
    /* Prepare first, then commit timing while the old framebuffer and mode
     * remain owned. The final acknowledged SET_SCANOUT is the only host
     * binding mutation. A refused transaction never publishes candidate. */
    if (resize)
        Status = m_pHWDevice->PrepareFrameBufferMode(m_pHWDevice->GetModeNumber(selected), pCurrentMode, &prepared);
    BOOLEAN timingChanged = FALSE;
    if (Status == STATUS_SUCCESS)
    {
        Status = SetCrtcTiming(m_pHWDevice->GetModeTiming(selected));
        timingChanged = Status == STATUS_SUCCESS;
    }
    if (Status == STATUS_SUCCESS && prepared != NULL)
    {
        Status = m_pHWDevice->CommitFrameBufferMode(prepared, pCurrentMode);
        if (Status == STATUS_SUCCESS)
            prepared = NULL; // The adapter now owns it, including deferred old retirement.
    }
#if (DXGKDDI_INTERFACE_VERSION >= DXGKDDI_INTERFACE_VERSION_WDDM2_3)
    else if (Status == STATUS_SUCCESS && m_ColorTargetPoweredOff)
        Status = m_pHWDevice->ResumeFrameBuffer(pCurrentMode);
#endif
    if (Status == STATUS_SUCCESS)
    {
        (VOID)TakePendingFlip();
        if (resize)
            SetCrtcVsyncPrimaryAddress(0);
        m_CurrentMode = candidate;
        m_pHWDevice->SetCurrentModeIndex(selected);
#if (DXGKDDI_INTERFACE_VERSION >= DXGKDDI_INTERFACE_VERSION_WDDM2_3)
        m_ColorTargetPoweredOff = FALSE;
#endif
    }
    else if (timingChanged)
    {
        if (VioGpuTimingValid(previousTiming))
        {
            if (!NT_SUCCESS(SetCrtcTiming(previousTiming)))
                RequestHardwareResetAtAnyIrql();
        }
        else
        {
            DisarmCrtcVsyncTimer();
            KeAcquireSpinLock(&m_CrtcTimingLock, &timingIrql);
            m_CrtcTiming = previousTiming;
            m_CrtcPeriodTicks = previousPeriod;
            m_CrtcEpoch = previousEpoch;
            KeReleaseSpinLock(&m_CrtcTimingLock, timingIrql);
        }
    }
    if (prepared != NULL)
        m_pHWDevice->RetireFrameBufferMode(prepared);
    ReleaseFlipApply();
    ReleaseNativeSubmissionOperation();
#else
    DisarmCrtcVsyncTimer();
    if (resize)
    {
        Status = m_pHWDevice->SetCurrentMode(m_pHWDevice->GetModeNumber(selected), pCurrentMode);
    }
#if (DXGKDDI_INTERFACE_VERSION >= DXGKDDI_INTERFACE_VERSION_WDDM2_3)
    else if (m_ColorTargetPoweredOff)
    {
        Status = m_pHWDevice->ResumeFrameBuffer(pCurrentMode);
    }
#endif
    if (NT_SUCCESS(Status))
    {
#if (DXGKDDI_INTERFACE_VERSION >= DXGKDDI_INTERFACE_VERSION_WDDM2_3)
        m_ColorTargetPoweredOff = FALSE;
#endif
        m_pHWDevice->SetCurrentModeIndex(selected);
        Status = SetCrtcTiming(m_pHWDevice->GetModeTiming(selected));
    }
    else if (InterlockedCompareExchange(&m_CrtcVsyncEnabled, 0, 0))
    {
        ArmCrtcVsyncTimer();
    }
#endif

    return Status;
}

NTSTATUS VioGpuDod::IsVidPnPathFieldsValid(CONST D3DKMDT_VIDPN_PRESENT_PATH *pPath) const
{
    PAGED_CODE();

    DbgPrint(TRACE_LEVEL_VERBOSE, ("---> %s\n", __FUNCTION__));

    if (pPath->VidPnSourceId >= MAX_VIEWS)
    {
        DbgPrint(TRACE_LEVEL_ERROR,
                 ("VidPnSourceId is 0x%I64x is too high (MAX_VIEWS is 0x%I64x)", pPath->VidPnSourceId, MAX_VIEWS));
        return STATUS_GRAPHICS_INVALID_VIDEO_PRESENT_SOURCE;
    }
    else if (pPath->VidPnTargetId >= MAX_CHILDREN)
    {
        DbgPrint(TRACE_LEVEL_ERROR,
                 ("VidPnTargetId is 0x%I64x is too high (MAX_CHILDREN is 0x%I64x)",
                  pPath->VidPnTargetId,
                  MAX_CHILDREN));
        return STATUS_GRAPHICS_INVALID_VIDEO_PRESENT_TARGET;
    }
    else if (pPath->GammaRamp.Type != D3DDDI_GAMMARAMP_DEFAULT)
    {
        DbgPrint(TRACE_LEVEL_ERROR, ("pPath contains a gamma ramp (0x%I64x)", pPath->GammaRamp.Type));
        return STATUS_GRAPHICS_GAMMA_RAMP_NOT_SUPPORTED;
    }
    else if ((pPath->ContentTransformation.Scaling != D3DKMDT_VPPS_IDENTITY) &&
             (pPath->ContentTransformation.Scaling != D3DKMDT_VPPS_CENTERED) &&
             (pPath->ContentTransformation.Scaling != D3DKMDT_VPPS_NOTSPECIFIED) &&
             (pPath->ContentTransformation.Scaling != D3DKMDT_VPPS_UNINITIALIZED))
    {
        DbgPrint(TRACE_LEVEL_ERROR,
                 ("pPath contains a non-identity scaling (0x%I64x)", pPath->ContentTransformation.Scaling));
        return STATUS_GRAPHICS_VIDPN_MODALITY_NOT_SUPPORTED;
    }
    else if ((pPath->ContentTransformation.Rotation != D3DKMDT_VPPR_IDENTITY) &&
#if defined(VIOGPU_NATIVE_CONTEXT)
             !(NativeScanoutDiagnosticEnabled() &&
               pPath->ContentTransformation.Rotation == D3DKMDT_VPPR_ROTATE90) &&
#endif
#if !defined(VIOGPU_NATIVE_CONTEXT)
             (pPath->ContentTransformation.Rotation != D3DKMDT_VPPR_ROTATE90) &&
#endif
             (pPath->ContentTransformation.Rotation != D3DKMDT_VPPR_NOTSPECIFIED) &&
             (pPath->ContentTransformation.Rotation != D3DKMDT_VPPR_UNINITIALIZED))
    {
        DbgPrint(TRACE_LEVEL_ERROR,
                 ("pPath contains a not-supported rotation (0x%I64x)", pPath->ContentTransformation.Rotation));
        return STATUS_GRAPHICS_VIDPN_MODALITY_NOT_SUPPORTED;
    }
    else if ((pPath->VidPnTargetColorBasis != D3DKMDT_CB_SCRGB) &&
             (pPath->VidPnTargetColorBasis != D3DKMDT_CB_UNINITIALIZED))
    {
        DbgPrint(TRACE_LEVEL_ERROR, ("pPath has a non-linear RGB color basis (0x%I64x)", pPath->VidPnTargetColorBasis));
        return STATUS_GRAPHICS_INVALID_VIDEO_PRESENT_SOURCE_MODE;
    }

    DbgPrint(TRACE_LEVEL_VERBOSE, ("<--- %s\n", __FUNCTION__));

    return STATUS_SUCCESS;
}

NTSTATUS VioGpuDod::IsVidPnSourceModeFieldsValid(CONST D3DKMDT_VIDPN_SOURCE_MODE *pSourceMode) const
{
    PAGED_CODE();

    DbgPrint(TRACE_LEVEL_VERBOSE, ("---> %s\n", __FUNCTION__));

    if (pSourceMode->Type != D3DKMDT_RMT_GRAPHICS)
    {
        DbgPrint(TRACE_LEVEL_ERROR, ("pSourceMode is a non-graphics mode (0x%I64x)", pSourceMode->Type));
        return STATUS_GRAPHICS_INVALID_VIDEO_PRESENT_SOURCE_MODE;
    }
    else if ((pSourceMode->Format.Graphics.ColorBasis != D3DKMDT_CB_SCRGB) &&
             (pSourceMode->Format.Graphics.ColorBasis != D3DKMDT_CB_UNINITIALIZED))
    {
        DbgPrint(TRACE_LEVEL_ERROR,
                 ("pSourceMode has a non-linear RGB color basis (0x%I64x)", pSourceMode->Format.Graphics.ColorBasis));
        return STATUS_GRAPHICS_INVALID_VIDEO_PRESENT_SOURCE_MODE;
    }
    else if (pSourceMode->Format.Graphics.PixelValueAccessMode != D3DKMDT_PVAM_DIRECT)
    {
        DbgPrint(TRACE_LEVEL_ERROR,
                 ("pSourceMode has a palettized access mode (0x%I64x)",
                  pSourceMode->Format.Graphics.PixelValueAccessMode));
        return STATUS_GRAPHICS_INVALID_VIDEO_PRESENT_SOURCE_MODE;
    }
    else
    {
        if (pSourceMode->Format.Graphics.PixelFormat == D3DDDIFMT_A8R8G8B8)
        {
            return STATUS_SUCCESS;
        }
#if (DXGKDDI_INTERFACE_VERSION >= DXGKDDI_INTERFACE_VERSION_WDDM2_3)
        if (VioGpuIsHighPrecisionSourceFormat(pSourceMode->Format.Graphics.PixelFormat) &&
            IsNativeHdrModeAvailable())
        {
            return STATUS_SUCCESS;
        }
#endif
    }

    DbgPrint(TRACE_LEVEL_ERROR,
             ("pSourceMode has an unknown pixel format (0x%I64x)", pSourceMode->Format.Graphics.PixelFormat));

    return STATUS_GRAPHICS_INVALID_VIDEO_PRESENT_SOURCE_MODE;
}

NTSTATUS
VioGpuDod::UpdateActiveVidPnPresentPath(_In_ CONST DXGKARG_UPDATEACTIVEVIDPNPRESENTPATH *CONST pUpdateActiveVidPnPresentPath)
{
    PAGED_CODE();

    DbgPrint(TRACE_LEVEL_VERBOSE, ("---> %s\n", __FUNCTION__));

    VIOGPU_ASSERT(pUpdateActiveVidPnPresentPath != NULL);
    VIOGPU_ASSERT(pUpdateActiveVidPnPresentPath->VidPnPresentPathInfo.VidPnSourceId == 0);

    NTSTATUS Status = IsVidPnPathFieldsValid(&(pUpdateActiveVidPnPresentPath->VidPnPresentPathInfo));
    if (!NT_SUCCESS(Status))
    {
        return Status;
    }

#if defined(VIOGPU_NATIVE_CONTEXT)
    if (pUpdateActiveVidPnPresentPath->VidPnPresentPathInfo.ContentTransformation.Rotation ==
            D3DKMDT_VPPR_ROTATE90 && NativeScanoutDiagnosticEnabled())
        return SetNativeDiagnosticModeAndPath(NULL, &pUpdateActiveVidPnPresentPath->VidPnPresentPathInfo, NULL, NULL);
    if (!VioGpuNativeCommittedRotationSupported(
            pUpdateActiveVidPnPresentPath->VidPnPresentPathInfo.ContentTransformation.Rotation))
        return STATUS_GRAPHICS_VIDPN_MODALITY_NOT_SUPPORTED;
    if (!NativeScanoutBindingCurrent(NULL)) return STATUS_GRAPHICS_VIDPN_MODALITY_NOT_SUPPORTED;
    if (!AcquireNativeSubmissionOperation())
        return STATUS_DEVICE_NOT_READY;
    AcquireFlipApply();
    CURRENT_MODE candidate = m_CurrentMode;
    candidate.Flags.FullscreenPresent = TRUE;
    candidate.Rotation = pUpdateActiveVidPnPresentPath->VidPnPresentPathInfo.ContentTransformation.Rotation;
    candidate.Scaling = pUpdateActiveVidPnPresentPath->VidPnPresentPathInfo.ContentTransformation.Scaling;
    m_CurrentMode = candidate;
    ReleaseFlipApply();
    ReleaseNativeSubmissionOperation();
#else
    m_CurrentMode.Flags.FullscreenPresent = TRUE;
    m_CurrentMode.Rotation = pUpdateActiveVidPnPresentPath->VidPnPresentPathInfo.ContentTransformation.Rotation;
#endif

    DbgPrint(TRACE_LEVEL_VERBOSE, ("<--- %s\n", __FUNCTION__));

    return STATUS_SUCCESS;
}

#if defined(VIOGPU_NATIVE_CONTEXT)
/* Passive entry still needs resident instructions while the timing lock raises IRQL. */
__declspec(code_seg(".text"))
NTSTATUS VioGpuDod::SetNativeDiagnosticModeAndPath(const D3DKMDT_VIDPN_SOURCE_MODE *source,
    const D3DKMDT_VIDPN_PRESENT_PATH *path, const D3DKMDT_VIDEO_SIGNAL_INFO *signal, HANDLE primary)
{
    PAGED_CODE();
    if (!NativeScanoutDiagnosticEnabled() || !AcquireNativeSubmissionOperation()) return STATUS_DEVICE_NOT_READY;
    AcquireFlipApply();
    VIOGPU_NATIVE_SCANOUT_MODE mode = {};
    VIDEO_MODE_INFORMATION info = {};
    VIOGPU_DISPLAY_TIMING timing = {};
    D3DKMDT_VIDEO_SIGNAL_INFO expected = {};
    USHORT selected = MAXUSHORT;
    NTSTATUS status = STATUS_GRAPHICS_VIDPN_MODALITY_NOT_SUPPORTED;
    do
    {
        if (!PrepareNativeDiagnosticMode(&mode, &info, &timing, &expected, &selected) ||
            path->VidPnSourceId != 0 || path->VidPnTargetId != 0) break;
        /* Optimized path update has no replacement primary/source/target.
         * It can only reaffirm the already committed physical representation;
         * the first logical-to-physical transition must take CommitVidPn. */
        if (source == NULL)
        {
            if (signal != NULL || primary != NULL ||
                !m_pHWDevice->NativeScanoutModeEligible(&mode, TRUE) ||
                !VioGpuNativeDiagnosticSourceMatches(&mode, m_CurrentMode.DispInfo.Width,
                    m_CurrentMode.DispInfo.Height, m_CurrentMode.SrcModeWidth, m_CurrentMode.SrcModeHeight,
                    m_CurrentMode.DispInfo.Pitch, path->ContentTransformation.Rotation,
                    path->ContentTransformation.Scaling) || !VioGpuSameTiming(m_CrtcTiming, timing)) break;
            m_CurrentMode.Rotation = path->ContentTransformation.Rotation;
            m_CurrentMode.Scaling = path->ContentTransformation.Scaling;
            m_CurrentMode.Flags.FullscreenPresent = TRUE;
            status = STATUS_SUCCESS;
            break;
        }
        if (signal == NULL || source->Format.Graphics.PixelFormat != D3DDDIFMT_A8R8G8B8 ||
            !VioGpuNativeDiagnosticSourceMatches(&mode, source->Format.Graphics.PrimSurfSize.cx,
                source->Format.Graphics.PrimSurfSize.cy, source->Format.Graphics.VisibleRegionSize.cx,
                source->Format.Graphics.VisibleRegionSize.cy, source->Format.Graphics.Stride,
                path->ContentTransformation.Rotation, path->ContentTransformation.Scaling) ||
            signal->ActiveSize.cx != expected.ActiveSize.cx || signal->ActiveSize.cy != expected.ActiveSize.cy ||
            signal->TotalSize.cx != expected.TotalSize.cx || signal->TotalSize.cy != expected.TotalSize.cy ||
            signal->PixelRate != expected.PixelRate || signal->ScanLineOrdering != expected.ScanLineOrdering ||
            signal->VSyncFreq.Numerator != expected.VSyncFreq.Numerator ||
            signal->VSyncFreq.Denominator != expected.VSyncFreq.Denominator ||
            signal->HSyncFreq.Numerator != expected.HSyncFreq.Numerator ||
            signal->HSyncFreq.Denominator != expected.HSyncFreq.Denominator ||
            !VioGpuWddmValidateDiagnosticPrimary(this, primary, &mode)) break;
        CURRENT_MODE candidate = m_CurrentMode;
        candidate.DispInfo.Width = info.VisScreenWidth;
        candidate.DispInfo.Height = info.VisScreenHeight;
        candidate.DispInfo.Pitch = info.ScreenStride;
        candidate.DispInfo.ColorFormat = D3DDDIFMT_A8R8G8B8;
        candidate.SrcModeWidth = info.VisScreenWidth;
        candidate.SrcModeHeight = info.VisScreenHeight;
        candidate.Rotation = path->ContentTransformation.Rotation;
        candidate.Scaling = path->ContentTransformation.Scaling;
        candidate.Flags.FullscreenPresent = TRUE;
        /* The old fallback owner remains owned until ordinary teardown. It
         * must not be exposed as CPU storage for this physical native mode. */
        candidate.FrameBuffer = NULL;
        candidate.Flags.FrameBufferIsActive = FALSE;
        KIRQL irql;
        KeAcquireSpinLock(&m_CrtcTimingLock, &irql);
        const VIOGPU_DISPLAY_TIMING previousTiming = m_CrtcTiming;
        const LONGLONG previousPeriod = m_CrtcPeriodTicks;
        const LONGLONG previousEpoch = m_CrtcEpoch;
        KeReleaseSpinLock(&m_CrtcTimingLock, irql);
        status = SetCrtcTiming(timing);
        if (status != STATUS_SUCCESS) break;
        const auto committed = m_pHWDevice->CommitNativeScanoutMode(&mode);
        if (committed == VioGpuHostContextConfirmed)
        {
            /* Configure was the last fallible action. No BIND, query or
             * framebuffer SET_SCANOUT can fail after this publication. */
            (VOID)TakePendingFlip();
            SetCrtcVsyncPrimaryAddress(0);
            m_CurrentMode = candidate;
            m_pHWDevice->SetCurrentModeIndex(selected);
            status = STATUS_SUCCESS;
        }
        else
        {
            status = STATUS_DEVICE_NOT_READY;
            if (VioGpuTimingValid(previousTiming))
            {
                if (!NT_SUCCESS(SetCrtcTiming(previousTiming))) RequestHardwareResetAtAnyIrql();
            }
            else
            {
                DisarmCrtcVsyncTimer();
                KeAcquireSpinLock(&m_CrtcTimingLock, &irql);
                m_CrtcTiming = previousTiming;
                m_CrtcPeriodTicks = previousPeriod;
                m_CrtcEpoch = previousEpoch;
                KeReleaseSpinLock(&m_CrtcTimingLock, irql);
            }
        }
    } while (false);
    RecordNativeDiagnosticDdi(source, path, signal, primary, 2, status, &mode);
    ReleaseFlipApply();
    ReleaseNativeSubmissionOperation();
    return status;
}
#endif

PAGED_CODE_SEG_END

//
// Non-Paged Code
//
#pragma code_seg(push)
#pragma code_seg()

#if defined(VIOGPU_NATIVE_CONTEXT)
static ULONG VioGpuReadSharedU32(_In_ const volatile ULONG *value)
{
    // The control blob is reached through a PCI BAR.  ARM64 exclusive atomics are not valid for
    // every MMIO memory type, so use one volatile access plus an explicit ordering barrier.
    ULONG result = *value;
    KeMemoryBarrier();
    return result;
}

static VOID VioGpuWriteSharedU32(_Out_ volatile ULONG *value, _In_ ULONG newValue)
{
    KeMemoryBarrier();
    *value = newValue;
    KeMemoryBarrier();
}

static BOOLEAN
VioGpuResolveNativeControlWindow(_In_ const VIOGPU_NATIVE_CONTEXT_OWNER *owner,
                                 _Out_ PMSM_SHMEM *shmem,
                                 _Out_ PUCHAR *response,
                                 _Out_ PULONG responseCapacity,
                                 _Inout_opt_ PVIOGPU_NATIVE_CONTEXT_PARAMETER_DIAGNOSTIC diagnostic = NULL)
{
    if (diagnostic != NULL)
    {
        diagnostic->WindowStatus = VioGpuNativeContextParameterWindowNotChecked;
        if (owner != NULL)
        {
            diagnostic->ControlBarOffset = owner->ControlBarOffset;
            diagnostic->ControlAddress = reinterpret_cast<ULONG_PTR>(owner->ControlAddress);
            diagnostic->ControlBlobSize = owner->ControlBlobSize;
        }
    }

    if (owner == NULL || shmem == NULL || response == NULL || responseCapacity == NULL)
    {
        if (diagnostic != NULL)
        {
            diagnostic->WindowStatus = VioGpuNativeContextParameterWindowInvalidOwner;
        }
        return FALSE;
    }
    if (!owner->ControlResourceCreated || !owner->ControlMapped || owner->ControlResourceId == 0)
    {
        if (diagnostic != NULL)
        {
            diagnostic->WindowStatus = VioGpuNativeContextParameterWindowInvalidResource;
        }
        return FALSE;
    }
    if (owner->ControlBlobSize != VIOGPU_NATIVE_CONTROL_BLOB_SIZE || owner->ControlBlobSize < sizeof(MSM_SHMEM))
    {
        if (diagnostic != NULL)
        {
            diagnostic->WindowStatus = VioGpuNativeContextParameterWindowInvalidSize;
        }
        return FALSE;
    }
    if ((owner->ControlBarOffset & (PAGE_SIZE - 1)) != 0)
    {
        if (diagnostic != NULL)
        {
            diagnostic->WindowStatus = VioGpuNativeContextParameterWindowInvalidOffset;
        }
        return FALSE;
    }
    if (owner->ControlAddress == NULL)
    {
        if (diagnostic != NULL)
        {
            diagnostic->WindowStatus = VioGpuNativeContextParameterWindowInvalidAddress;
        }
        return FALSE;
    }

    PUCHAR blob = static_cast<PUCHAR>(owner->ControlAddress);
    PMSM_SHMEM shared = reinterpret_cast<PMSM_SHMEM>(blob);
    // Capture the complete shared header before validating rsp_mem_offset.  A
    // bad offset is itself useful evidence: the other header words tell us
    // whether the BAR points at the host control page or at an unrelated
    // zeroed page.
    ULONG sharedSeqno = VioGpuReadSharedU32(&shared->base.seqno);
    ULONG sharedAsyncError = VioGpuReadSharedU32(&shared->async_error);
    ULONG sharedGlobalFaults = VioGpuReadSharedU32(&shared->global_faults);
    if (diagnostic != NULL)
    {
        diagnostic->SharedSeqno = sharedSeqno;
        diagnostic->SharedAsyncError = sharedAsyncError;
        diagnostic->SharedGlobalFaults = sharedGlobalFaults;
    }
    ULONG responseOffset = VioGpuReadSharedU32(&shared->base.rsp_mem_offset);
    ULONG responseCapacityValue = owner->ControlBlobSize - sizeof(MSM_SHMEM);
    if (diagnostic != NULL)
    {
        diagnostic->ResponseOffset = responseOffset;
        diagnostic->ResponseCapacity = responseCapacityValue;
    }
    if (responseOffset != sizeof(MSM_SHMEM) || responseOffset > owner->ControlBlobSize)
    {
        if (diagnostic != NULL)
        {
            diagnostic->WindowStatus = VioGpuNativeContextParameterWindowInvalidResponseOffset;
        }
        return FALSE;
    }

    *shmem = shared;
    *response = blob + responseOffset;
    *responseCapacity = owner->ControlBlobSize - responseOffset;
    if (diagnostic != NULL)
    {
        diagnostic->ResponseCapacity = *responseCapacity;
        diagnostic->WindowStatus = VioGpuNativeContextParameterWindowReady;
    }
    return TRUE;
}

static BOOLEAN
VioGpuSeedNativeControlResponse(_In_ VioGpuAdapter *adapter,
                                _Inout_ VIOGPU_NATIVE_CONTEXT_OWNER *owner,
                                _In_ ULONG sequence,
                                _In_ ULONG responseSize,
                                _Inout_opt_ PVIOGPU_NATIVE_CONTEXT_PARAMETER_DIAGNOSTIC diagnostic = NULL)
{
    if (diagnostic != NULL)
    {
        diagnostic->SeedResult = VioGpuNativeContextParameterSeedNotAttempted;
    }
    if (adapter == NULL || owner == NULL || sequence == 0 || responseSize < sizeof(MSM_CCMD_IOCTL_SIMPLE_RSP) ||
        (responseSize & (sizeof(ULONG) - 1)) != 0 || KeGetCurrentIrql() != PASSIVE_LEVEL)
    {
        if (diagnostic != NULL)
        {
            diagnostic->SeedResult = VioGpuNativeContextParameterSeedInvalidArguments;
        }
        return FALSE;
    }

    PMSM_SHMEM shmem = NULL;
    PUCHAR response = NULL;
    ULONG responseCapacity = 0;
    BOOLEAN resolved = VioGpuResolveNativeControlWindow(owner, &shmem, &response, &responseCapacity, diagnostic);
    if (!resolved)
    {
        if (diagnostic != NULL)
        {
            diagnostic->SeedResult = VioGpuNativeContextParameterSeedWindowUnavailable;
        }
        return FALSE;
    }
    ULONG sharedSeqno = VioGpuReadSharedU32(&shmem->base.seqno);
    ULONG sharedAsyncError = VioGpuReadSharedU32(&shmem->async_error);
    ULONG sharedGlobalFaults = VioGpuReadSharedU32(&shmem->global_faults);
    if (diagnostic != NULL)
    {
        diagnostic->SeedSharedSeqno = sharedSeqno;
        diagnostic->SharedSeqno = sharedSeqno;
        diagnostic->SharedAsyncError = sharedAsyncError;
        diagnostic->SharedGlobalFaults = sharedGlobalFaults;
    }
    if (responseSize > responseCapacity)
    {
        if (diagnostic != NULL)
        {
            diagnostic->SeedResult = VioGpuNativeContextParameterSeedResponseOutOfBounds;
        }
        return FALSE;
    }
    if ((reinterpret_cast<ULONG_PTR>(response) & (sizeof(ULONG) - 1)) != 0)
    {
        if (diagnostic != NULL)
        {
            diagnostic->SeedResult = VioGpuNativeContextParameterSeedInvalidArguments;
        }
        return FALSE;
    }
    if (sharedSeqno == sequence)
    {
        if (diagnostic != NULL)
        {
            diagnostic->SeedResult = VioGpuNativeContextParameterSeedSequenceBusy;
        }
        return FALSE;
    }

    // This host-visible BAR window only supports naturally aligned scalar
    // accesses. Keep each clear volatile so ARM64 cannot lower it to memset
    // vector stores that may cross the response window at an unaligned address.
    volatile ULONG *responseWords = reinterpret_cast<volatile ULONG *>(response);
    ULONG responseWordCount = responseSize / sizeof(ULONG);
    for (ULONG wordIndex = 0; wordIndex < responseWordCount; ++wordIndex)
    {
        VioGpuWriteSharedU32(&responseWords[wordIndex], 0);
    }
    PMSM_CCMD_IOCTL_SIMPLE_RSP responseHeader = reinterpret_cast<PMSM_CCMD_IOCTL_SIMPLE_RSP>(response);
    VioGpuWriteSharedU32(reinterpret_cast<volatile ULONG *>(&responseHeader->ret), MAXLONG);
    VioGpuWriteSharedU32(reinterpret_cast<volatile ULONG *>(&responseHeader->hdr.len), responseSize);
    if (diagnostic != NULL)
    {
        diagnostic->SeedResult = VioGpuNativeContextParameterSeedWritten;
    }
    return TRUE;
}

static BOOLEAN
VioGpuCopyNativeControlResponse(_In_ VioGpuAdapter *adapter,
                                _In_ const VIOGPU_NATIVE_CONTEXT_OWNER *owner,
                                _In_ ULONG sequence,
                                _Out_ PVOID response,
                                _In_ ULONG responseSize,
                                _Inout_opt_ PVIOGPU_NATIVE_CONTEXT_PARAMETER_DIAGNOSTIC diagnostic = NULL)
{
    if (diagnostic != NULL)
    {
        diagnostic->CopyResult = VioGpuNativeContextParameterCopyNotAttempted;
    }
    if (adapter == NULL || owner == NULL || sequence == 0 || response == NULL ||
        responseSize < sizeof(MSM_CCMD_IOCTL_SIMPLE_RSP) || (responseSize & (sizeof(ULONG) - 1)) != 0 ||
        (reinterpret_cast<ULONG_PTR>(response) & (sizeof(ULONG) - 1)) != 0 || KeGetCurrentIrql() != PASSIVE_LEVEL)
    {
        if (diagnostic != NULL)
        {
            diagnostic->CopyResult = VioGpuNativeContextParameterCopyInvalidArguments;
        }
        return FALSE;
    }
    RtlZeroMemory(response, responseSize);

    PMSM_SHMEM shmem = NULL;
    PUCHAR sharedResponse = NULL;
    ULONG responseCapacity = 0;
    BOOLEAN resolved = VioGpuResolveNativeControlWindow(owner, &shmem, &sharedResponse, &responseCapacity, diagnostic);
    if (!resolved)
    {
        if (diagnostic != NULL)
        {
            diagnostic->CopyResult = VioGpuNativeContextParameterCopyWindowUnavailable;
        }
        return FALSE;
    }
    if ((reinterpret_cast<ULONG_PTR>(sharedResponse) & (sizeof(ULONG) - 1)) != 0)
    {
        if (diagnostic != NULL)
        {
            diagnostic->CopyResult = VioGpuNativeContextParameterCopyMalformedResponse;
        }
        return FALSE;
    }
    ULONG sharedSeqno = VioGpuReadSharedU32(&shmem->base.seqno);
    ULONG sharedAsyncError = VioGpuReadSharedU32(&shmem->async_error);
    ULONG sharedGlobalFaults = VioGpuReadSharedU32(&shmem->global_faults);
    if (diagnostic != NULL)
    {
        diagnostic->SharedSeqno = sharedSeqno;
        diagnostic->SharedAsyncError = sharedAsyncError;
        diagnostic->SharedGlobalFaults = sharedGlobalFaults;
    }
    if (responseSize > responseCapacity)
    {
        if (diagnostic != NULL)
        {
            diagnostic->CopyResult = VioGpuNativeContextParameterCopyMalformedResponse;
        }
        return FALSE;
    }
    if (sharedSeqno != sequence)
    {
        if (diagnostic != NULL)
        {
            diagnostic->CopyResult = VioGpuNativeContextParameterCopySequenceMismatch;
        }
        return FALSE;
    }

    KeMemoryBarrier();
    volatile const ULONG *sharedResponseWords = reinterpret_cast<volatile const ULONG *>(sharedResponse);
    PULONG responseWords = static_cast<PULONG>(response);
    ULONG responseWordCount = responseSize / sizeof(ULONG);
    for (ULONG wordIndex = 0; wordIndex < responseWordCount; ++wordIndex)
    {
        responseWords[wordIndex] = VioGpuReadSharedU32(&sharedResponseWords[wordIndex]);
    }
    PVDRM_CCMD_RSP responseHeader = static_cast<PVDRM_CCMD_RSP>(response);
    sharedAsyncError = VioGpuReadSharedU32(&shmem->async_error);
    sharedGlobalFaults = VioGpuReadSharedU32(&shmem->global_faults);
    if (diagnostic != NULL)
    {
        diagnostic->InnerResponseLength = responseHeader->len;
        diagnostic->SharedAsyncError = sharedAsyncError;
        diagnostic->SharedGlobalFaults = sharedGlobalFaults;
    }
    /* async_error and global_faults are this context's cumulative GPU fault
     * counters, not response framing. A context whose GPU work faulted still
     * answers its control requests correctly, and its teardown depends on
     * reading those answers. Admission of new work checks the counters
     * separately (VioGpuNativeControlFaultsClear). */
    if (responseHeader->len != responseSize)
    {
        if (diagnostic != NULL)
        {
            diagnostic->CopyResult = VioGpuNativeContextParameterCopyMalformedResponse;
        }
        return FALSE;
    }
    if (diagnostic != NULL)
    {
        diagnostic->CopyResult = VioGpuNativeContextParameterCopyCompleted;
    }
    return TRUE;
}

static BOOLEAN
VioGpuConsumeNativeControlResponse(_In_ VioGpuAdapter *adapter,
                                   _In_ const VIOGPU_NATIVE_CONTEXT_OWNER *owner,
                                   _In_ ULONG sequence,
                                   _In_ ULONG parameter,
                                   _Out_ PULONGLONG value,
                                   _Inout_opt_ PVIOGPU_NATIVE_CONTEXT_PARAMETER_DIAGNOSTIC diagnostic = NULL)
{
    if (value == NULL)
    {
        return FALSE;
    }
    *value = 0;

    MSM_CCMD_IOCTL_SIMPLE_GET_PARAM_RSP response = {};
    BOOLEAN copied = VioGpuCopyNativeControlResponse(adapter, owner, sequence, &response, sizeof(response), diagnostic);
    if (diagnostic != NULL && copied)
    {
        diagnostic->InnerRet = static_cast<UINT>(response.ret);
        diagnostic->InnerPipe = response.param.pipe;
        diagnostic->InnerParameter = response.param.param;
        diagnostic->InnerValue = response.param.value;
        diagnostic->InnerValueLength = response.param.len;
        diagnostic->InnerPadding = response.param.pad;
    }
    if (!copied)
    {
        if (diagnostic != NULL)
        {
            diagnostic->Validation = VioGpuHostResponseMalformed;
        }
        return FALSE;
    }
    if (response.param.pipe != MSM_PIPE_3D0 || response.param.param != parameter || response.param.len != 0 ||
        response.param.pad != 0)
    {
        if (diagnostic != NULL)
        {
            diagnostic->Validation = VioGpuHostResponseMalformed;
        }
        return FALSE;
    }
    if (response.ret != 0)
    {
        if (diagnostic != NULL)
        {
            diagnostic->Validation = VioGpuHostResponseRejected;
        }
        return FALSE;
    }
    if (diagnostic != NULL)
    {
        diagnostic->Validation = VioGpuHostResponseConfirmed;
    }
    *value = response.param.value;
    return TRUE;
}

/* Quarantine one context without touching the shared transport.  The admission
 * gate below is the only reader, so a quarantined context simply stops being
 * allowed to take new Host ownership; Turnip sees its own allocations refused
 * and reports DEVICE_LOST for that application alone. */
/* The site tag is required, not defaulted, so the compiler refuses an
 * unclassified quarantine and check-contract.py refuses a duplicated or missing
 * one.  Same shape as FailNativeContextAtAnyIrql, and for the same reason: a
 * convention that only a checker enforces protects a tree exactly as well as the
 * discipline of whoever skips the checker. */
static VOID VioGpuQuarantineNativeContextOwner(_Inout_opt_ VIOGPU_NATIVE_CONTEXT_OWNER *owner, _In_ LONG site)
{
    UNREFERENCED_PARAMETER(site);
    if (owner != NULL)
    {
        InterlockedExchange(&owner->Quarantined, TRUE);
    }
}

static BOOLEAN VioGpuNativeControlFaultsClear(_In_ VioGpuAdapter *adapter,
                                              _In_ const VIOGPU_NATIVE_CONTEXT_OWNER *owner)
{
    /* A quarantined context is refused here rather than at the call sites: this
     * helper is already the single admission gate that CreateNativeGuestAllocation,
     * the import path and context readiness all consult, and extending it keeps
     * the pinned admission expression byte-identical. */
    if (adapter == NULL || owner == NULL || owner->Quarantined != 0 || KeGetCurrentIrql() != PASSIVE_LEVEL)
    {
        return FALSE;
    }

    PMSM_SHMEM shmem = NULL;
    PUCHAR response = NULL;
    ULONG responseCapacity = 0;
    BOOLEAN valid = VioGpuResolveNativeControlWindow(owner, &shmem, &response, &responseCapacity) &&
                    responseCapacity >= sizeof(MSM_CCMD_IOCTL_SIMPLE_RSP) &&
                    VioGpuReadSharedU32(&shmem->async_error) == 0 && VioGpuReadSharedU32(&shmem->global_faults) == 0;
    return valid;
}
#endif

__declspec(noinline) void VioGpuAdapter::FailNativeContextAtAnyIrql(_In_ LONG site)
{
#if defined(VIOGPU_NATIVE_CONTEXT)
    ULONG_PTR failImageBase = reinterpret_cast<ULONG_PTR>(&__ImageBase);
    ULONG_PTR failReturnAddress = reinterpret_cast<ULONG_PTR>(_ReturnAddress());
    ULONG_PTR failCallerRva = failReturnAddress >= failImageBase ? failReturnAddress - failImageBase : 0;
    if (m_pVioGpuDod != NULL)
    {
        m_pVioGpuDod->RecordNativeContextFailProvenance(failCallerRva, site);
    }
#else
    UNREFERENCED_PARAMETER(site);
#endif
    InterlockedIncrement(&m_NativeContextGeneration);
    InterlockedIncrement64(&m_NativeContextResetGeneration);
    InterlockedExchange(&m_InterruptDispatchEnabled, FALSE);
    LONG state = InterlockedCompareExchange(&m_NativeContextState,
                                            VioGpuNativeContextOffline,
                                            VioGpuNativeContextOffline);
    while (state != VioGpuNativeContextOffline && state != VioGpuNativeContextFailed)
    {
        LONG observed = InterlockedCompareExchange(&m_NativeContextState, VioGpuNativeContextFailed, state);
        if (observed == state)
        {
            state = VioGpuNativeContextFailed;
            break;
        }
        state = observed;
    }
    if (state != VioGpuNativeContextOffline)
    {
        /* Both channels, because this is an adapter-wide failure: it has already
         * bumped the adapter reset generation and disabled interrupt dispatch, so
         * there is nothing left for either epoch to carry.  Poisoning only the
         * adapter epoch here would also let the two drift apart in lifecycle
         * state, and UnwindFailedStart reaches CompleteSynchronousRequestTeardown
         * without a quiesce -- the shared teardown helper asserts that an epoch it
         * retires had already left Enabled, so the two must move together.
         * Per-context faults do not come through here any more: the unanswered
         * and rejected GEM_NEW paths, and since 58541 both generation-currency
         * checks in CreateNativeGuestAllocation, quarantine their own context
         * instead.  That claim was false between 58537 and 58540 -- the two
         * generation checks still called this function, and one of them latched
         * the adapter on 58539 from RVA 0x45718. */
        m_CtrlQueue.PoisonNativeSynchronousRequests();
        m_CtrlQueue.PoisonSynchronousRequests();
    }
    if (m_pVioGpuDod != NULL)
    {
        m_pVioGpuDod->RequestHardwareResetAtAnyIrql();
    }
}

/* A context whose generation went stale is quarantined, not failed, so this
 * never touches the adapter epoch, the reset generation or the reset latch.  It
 * exists only so the escalation is nameable in one diagnostics read: without it
 * a quarantine leaves no trace at all, because the GEM_NEW submit record is
 * Confirmed and NativeContextFailFirstCallerRva is only written by
 * FailNativeContextAtAnyIrql. */
__declspec(noinline) void VioGpuAdapter::RecordNativeContextGenerationStaleAtAnyIrql(_In_ LONG site)
{
#if defined(VIOGPU_NATIVE_CONTEXT)
    ULONG_PTR staleImageBase = reinterpret_cast<ULONG_PTR>(&__ImageBase);
    ULONG_PTR staleReturnAddress = reinterpret_cast<ULONG_PTR>(_ReturnAddress());
    ULONG_PTR staleCallerRva = staleReturnAddress >= staleImageBase ? staleReturnAddress - staleImageBase : 0;
    if (m_pVioGpuDod != NULL)
    {
        m_pVioGpuDod->RecordNativeContextGenerationStale(staleCallerRva, site);
    }
#else
    UNREFERENCED_PARAMETER(site);
#endif
}

__declspec(noinline) void VioGpuAdapter::RecordNativeOwnerUnprovenReleaseAtAnyIrql(_In_ LONG site)
{
#if defined(VIOGPU_NATIVE_CONTEXT)
    ULONG_PTR releaseImageBase = reinterpret_cast<ULONG_PTR>(&__ImageBase);
    ULONG_PTR releaseReturnAddress = reinterpret_cast<ULONG_PTR>(_ReturnAddress());
    ULONG_PTR releaseCallerRva =
        releaseReturnAddress >= releaseImageBase ? releaseReturnAddress - releaseImageBase : 0;
    if (m_pVioGpuDod != NULL)
    {
        m_pVioGpuDod->RecordNativeOwnerUnprovenRelease(releaseCallerRva, site);
    }
#else
    UNREFERENCED_PARAMETER(site);
#endif
}

#if defined(VIOGPU_NATIVE_CONTEXT)
__declspec(code_seg(".text")) VOID VioGpuDod::RecordFirstResetRequest(_In_ ULONG_PTR callerRva)
{
    if (InterlockedCompareExchange(&m_ResetRequestPublication, 1, 0) != 0)
        return;
    VIOGPU_RESET_REQUEST_DIAGNOSTIC diagnostic = {};
    const ULONGLONG time = KeQueryInterruptTime();
    diagnostic.CallerRva = callerRva <= MAXULONG ? static_cast<ULONG>(callerRva) : 0;
    diagnostic.HardwareState = ReadHardwareResetState();
    diagnostic.TimeLow = static_cast<ULONG>(time);
    diagnostic.TimeHigh = static_cast<ULONG>(time >> 32);
    m_FirstResetRequest = diagnostic;
    InterlockedExchange(&m_ResetRequestPublication, 2);
}

BOOLEAN VioGpuDod::GetFirstResetRequest(_Out_ VIOGPU_RESET_REQUEST_DIAGNOSTIC *diagnostic)
{
    if (diagnostic == NULL)
        return FALSE;
    RtlZeroMemory(diagnostic, sizeof(*diagnostic));
    if (InterlockedCompareExchange(&m_ResetRequestPublication, 0, 0) != 2)
        return FALSE;
    *diagnostic = m_FirstResetRequest;
    return TRUE;
}

VOID VioGpuDod::RecordNative2DDestroyFailure(_In_ ULONG stage, _In_ UINT resourceId, _In_ ULONG state,
                                           _In_ ULONGLONG resourceGeneration, _In_ ULONGLONG adapterGeneration,
                                           _In_ VIOGPU_HOST_CONTEXT_RESULT result)
{
    if (InterlockedCompareExchange(&m_2DDestroyPublication, 1, 0) != 0)
        return;
    VIOGPU_2D_DESTROY_DIAGNOSTIC diagnostic = {};
    const ULONGLONG time = KeQueryInterruptTime();
    diagnostic.Stage = stage;
    diagnostic.Result = static_cast<ULONG>(result);
    diagnostic.ResourceId = resourceId;
    diagnostic.ResourceState = state;
    diagnostic.ResourceGenerationLow = static_cast<ULONG>(resourceGeneration);
    diagnostic.ResourceGenerationHigh = static_cast<ULONG>(resourceGeneration >> 32);
    diagnostic.AdapterGenerationLow = static_cast<ULONG>(adapterGeneration);
    diagnostic.AdapterGenerationHigh = static_cast<ULONG>(adapterGeneration >> 32);
    diagnostic.TimeLow = static_cast<ULONG>(time);
    diagnostic.TimeHigh = static_cast<ULONG>(time >> 32);
    m_First2DDestroyFailure = diagnostic;
    InterlockedExchange(&m_2DDestroyPublication, 2);
}

BOOLEAN VioGpuDod::GetFirst2DDestroyFailure(_Out_ VIOGPU_2D_DESTROY_DIAGNOSTIC *diagnostic)
{
    if (diagnostic == NULL)
        return FALSE;
    RtlZeroMemory(diagnostic, sizeof(*diagnostic));
    if (InterlockedCompareExchange(&m_2DDestroyPublication, 0, 0) != 2)
        return FALSE;
    *diagnostic = m_First2DDestroyFailure;
    return TRUE;
}
#endif

__declspec(noinline) VOID VioGpuDod::RequestHardwareResetAtAnyIrql(void)
{
#if defined(VIOGPU_NATIVE_CONTEXT)
    ULONG_PTR imageBase = reinterpret_cast<ULONG_PTR>(&__ImageBase);
    ULONG_PTR returnAddress = reinterpret_cast<ULONG_PTR>(_ReturnAddress());
    ULONG_PTR callerRva = returnAddress >= imageBase ? returnAddress - imageBase : 0;
    RecordFirstResetRequest(callerRva);
#endif
    LONG previousState = InterlockedExchange(&m_HardwareResetState, VioGpuHardwareResetRequested);
#if defined(VIOGPU_NATIVE_CONTEXT)
    InvalidateNativeBltAtAnyIrql();
    UNREFERENCED_PARAMETER(previousState);
    if (callerRva != 0 && callerRva <= MAXULONG)
    {
        /* Publish the most recent requester rather than only the first one
         * observed while the adapter was still Active.  StartDevice and the
         * SetPowerState recovery both clear this field, and the direct state
         * writes in UnwindFailedStart and StopDevice do not record at all, so
         * the compare-exchange form left the field reading zero for exactly the
         * runtime resets whose origin has to be identified. */
        InterlockedExchange(&m_HardwareResetCallerRva, static_cast<LONG>(callerRva));
        InterlockedCompareExchange(&m_HardwareResetFirstCallerRva, static_cast<LONG>(callerRva), 0);
    }
    RequestWddmSubmissionDrainAtAnyIrql();
#else
    UNREFERENCED_PARAMETER(previousState);
#endif
}

VOID VioGpuDod::DpcRoutine(VOID)
{
    DbgPrint(TRACE_LEVEL_VERBOSE, ("---> %s\n", __FUNCTION__));
    if (ExAcquireRundownProtection(&m_HardwareOperations))
    {
        VioGpuAdapter *adapter = m_pHWDevice;
        if (IsHardwareInterruptDispatchAllowed() && adapter != NULL)
        {
            adapter->DpcRoutine(&m_DxgkInterface);
        }
        ExReleaseRundownProtection(&m_HardwareOperations);
    }
#if defined(VIOGPU_NATIVE_CONTEXT)
    if (!DrainNativeSoftwareSubmissionCompletionsFromDpc())
    {
        RequestHardwareResetAtAnyIrql();
    }
    if (InterlockedCompareExchange(&m_WddmDrainRequested, 0, 0) != 0)
    {
        QueueWddmSubmissionDrainWorker();
    }
#endif
    m_DxgkInterface.DxgkCbNotifyDpc((HANDLE)m_DxgkInterface.DeviceHandle);
    DbgPrint(TRACE_LEVEL_VERBOSE, ("<--- %s\n", __FUNCTION__));
}

BOOLEAN VioGpuDod::InterruptRoutine(_In_ ULONG MessageNumber)
{
    DbgPrint(TRACE_LEVEL_VERBOSE, ("<--> %s\n", __FUNCTION__));
    VioGpuAdapter *adapter = m_pHWDevice;
    return IsHardwareInterruptDispatchAllowed() && adapter != NULL ? adapter->InterruptRoutine(&m_DxgkInterface,
                                                                                               MessageNumber)
                                                                   : FALSE;
}

VOID VioGpuDod::ResetDevice(VOID)
{
    DbgPrint(TRACE_LEVEL_VERBOSE, ("<---> %s\n", __FUNCTION__));
    InterlockedExchange(&m_HardwareResetState, VioGpuHardwareResetRequested);
#if defined(VIOGPU_NATIVE_CONTEXT)
    RequestWddmSubmissionDrainAtAnyIrql();
#endif
    if (KeGetCurrentIrql() <= DISPATCH_LEVEL && ExAcquireRundownProtection(&m_HardwareOperations))
    {
        VioGpuAdapter *adapter = m_pHWDevice;
        if (adapter != NULL)
        {
            adapter->ResetDevice();
            InterlockedExchange(&m_HardwareResetState, VioGpuHardwareResetRequested);
        }
        ExReleaseRundownProtection(&m_HardwareOperations);
    }
}

NTSTATUS VioGpuDod::SystemDisplayEnable(_In_ D3DDDI_VIDEO_PRESENT_TARGET_ID TargetId,
                                        _In_ PDXGKARG_SYSTEM_DISPLAY_ENABLE_FLAGS Flags,
                                        _Out_ UINT *pWidth,
                                        _Out_ UINT *pHeight,
                                        _Out_ D3DDDIFORMAT *pColorFormat)
{
    UNREFERENCED_PARAMETER(Flags);

    DbgPrint(TRACE_LEVEL_VERBOSE, ("---> %s\n", __FUNCTION__));
    InterlockedExchange(&m_HardwareResetState, VioGpuHardwareResetRequested);
#if defined(VIOGPU_NATIVE_CONTEXT)
    RequestWddmSubmissionDrainAtAnyIrql();
#endif

    VIOGPU_ASSERT((TargetId < MAX_CHILDREN) || (TargetId == D3DDDI_ID_UNINITIALIZED));

    if (!IsVgaDevice())
    {
        return STATUS_UNSUCCESSFUL;
    }

    if (KeGetCurrentIrql() != PASSIVE_LEVEL)
    {
        return STATUS_DEVICE_NOT_READY;
    }
#if defined(VIOGPU_NATIVE_CONTEXT)
    if (!WaitForWddmSubmissionDrain())
    {
        return STATUS_DEVICE_NOT_READY;
    }
#endif
    if (!ExAcquireRundownProtection(&m_HardwareOperations))
    {
        return STATUS_DEVICE_NOT_READY;
    }
    VioGpuAdapter *adapter = m_pHWDevice;
    BOOLEAN reset = adapter != NULL && adapter->ResetToVgaMode();
    InterlockedExchange(&m_HardwareResetState, VioGpuHardwareResetRequested);
    ExReleaseRundownProtection(&m_HardwareOperations);
    if (!reset)
    {
        return STATUS_DEVICE_NOT_READY;
    }

    if (m_CurrentMode.RamFrameBuffer == nullptr)
    {
        return STATUS_UNSUCCESSFUL;
    }

    m_CurrentMode.FrameBuffer = m_CurrentMode.RamFrameBuffer;
    m_CurrentMode.Flags.FrameBufferIsActive = TRUE;
    m_CurrentMode.Rotation = D3DKMDT_VPPR_IDENTITY;
    *pWidth = m_CurrentMode.DispInfo.Width = m_SystemDisplayInfo.Width;
    *pHeight = m_CurrentMode.DispInfo.Height = m_SystemDisplayInfo.Height;
    *pColorFormat = m_CurrentMode.DispInfo.ColorFormat = m_SystemDisplayInfo.ColorFormat;
    m_CurrentMode.DispInfo.Pitch = m_SystemDisplayInfo.Pitch = (BPPFromPixelFormat(m_SystemDisplayInfo.ColorFormat) /
                                                                BITS_PER_BYTE) *
                                                               m_SystemDisplayInfo.Width;

    DbgPrint(TRACE_LEVEL_INFORMATION, ("<--- %s (%dx%dx%d)\n", __FUNCTION__, *pWidth, *pHeight, *pColorFormat));

    return STATUS_SUCCESS;
}

VOID VioGpuDod::SystemDisplayWrite(_In_reads_bytes_(SourceHeight *SourceStride) VOID *pSource,
                                   _In_ UINT SourceWidth,
                                   _In_ UINT SourceHeight,
                                   _In_ UINT SourceStride,
                                   _In_ INT PositionX,
                                   _In_ INT PositionY)
{
    if (m_CurrentMode.Flags.FrameBufferIsActive)
    {
        RECT Rect = {0};
        BLT_INFO SrcBltInfo = {0};
        BLT_INFO DstBltInfo = {0};

        Rect.left = PositionX;
        Rect.top = PositionY;
        Rect.right = Rect.left + SourceWidth;
        Rect.bottom = Rect.top + SourceHeight;

        DstBltInfo.pBits = m_CurrentMode.FrameBuffer;
        DstBltInfo.Pitch = m_CurrentMode.DispInfo.Pitch;
        DstBltInfo.BitsPerPel = BPPFromPixelFormat(m_CurrentMode.DispInfo.ColorFormat);
        DstBltInfo.Offset.x = 0;
        DstBltInfo.Offset.y = 0;
        DstBltInfo.Rotation = m_CurrentMode.Rotation;
        DstBltInfo.Width = m_CurrentMode.DispInfo.Width;
        DstBltInfo.Height = m_CurrentMode.DispInfo.Height;

        SrcBltInfo.pBits = pSource;
        SrcBltInfo.Pitch = SourceStride;
        SrcBltInfo.BitsPerPel = BPPFromPixelFormat(D3DDDIFMT_A8R8G8B8);
        SrcBltInfo.Offset.x = -PositionX;
        SrcBltInfo.Offset.y = -PositionY;
        SrcBltInfo.Rotation = D3DKMDT_VPPR_IDENTITY;
        SrcBltInfo.Width = SourceWidth;
        SrcBltInfo.Height = SourceHeight;

        BltBits(&DstBltInfo, &SrcBltInfo, &Rect);
    }
}

#pragma code_seg(pop) // End Non-Paged Code

PAGED_CODE_SEG_BEGIN
NTSTATUS VioGpuDod::WriteRegistryString(_In_ HANDLE DevInstRegKeyHandle, _In_ PCWSTR pszwValueName, _In_ PCSTR pszValue)
{
    PAGED_CODE();

    NTSTATUS Status = STATUS_SUCCESS;
    ANSI_STRING AnsiStrValue;
    UNICODE_STRING UnicodeStrValue;
    UNICODE_STRING UnicodeStrValueName;
    DbgPrint(TRACE_LEVEL_VERBOSE, ("---> %s\n", __FUNCTION__));

    RtlInitUnicodeString(&UnicodeStrValueName, pszwValueName);

    RtlInitAnsiString(&AnsiStrValue, pszValue);
    Status = RtlAnsiStringToUnicodeString(&UnicodeStrValue, &AnsiStrValue, TRUE);
    if (!NT_SUCCESS(Status))
    {
        DbgPrint(TRACE_LEVEL_ERROR, ("RtlAnsiStringToUnicodeString failed with Status: 0x%X\n", Status));
        return Status;
    }

    Status = ZwSetValueKey(DevInstRegKeyHandle,
                           &UnicodeStrValueName,
                           0,
                           REG_SZ,
                           UnicodeStrValue.Buffer,
                           UnicodeStrValue.MaximumLength);

    RtlFreeUnicodeString(&UnicodeStrValue);

    if (!NT_SUCCESS(Status))
    {
        DbgPrint(TRACE_LEVEL_ERROR, ("ZwSetValueKey failed with Status: 0x%X\n", Status));
    }

    DbgPrint(TRACE_LEVEL_VERBOSE, ("<--- %s\n", __FUNCTION__));
    return Status;
}

NTSTATUS VioGpuDod::WriteRegistryDWORD(_In_ HANDLE DevInstRegKeyHandle, _In_ PCWSTR pszwValueName, _In_ PDWORD pdwValue)
{
    PAGED_CODE();

    NTSTATUS Status = STATUS_SUCCESS;
    UNICODE_STRING UnicodeStrValueName;
    DbgPrint(TRACE_LEVEL_VERBOSE, ("---> %s\n", __FUNCTION__));

    RtlInitUnicodeString(&UnicodeStrValueName, pszwValueName);

    Status = ZwSetValueKey(DevInstRegKeyHandle, &UnicodeStrValueName, 0, REG_DWORD, pdwValue, sizeof(DWORD));

    if (!NT_SUCCESS(Status))
    {
        DbgPrint(TRACE_LEVEL_ERROR, ("ZwSetValueKey failed with Status: 0x%X\n", Status));
    }

    DbgPrint(TRACE_LEVEL_VERBOSE, ("<--- %s\n", __FUNCTION__));
    return Status;
}

#if defined(VIOGPU_NATIVE_CONTEXT)
VOID VioGpuDod::RecordNativeStartDiagnostic(_In_ VIOGPU_NATIVE_START_STAGE stage,
                                            _In_ NTSTATUS status,
                                            _In_ DWORD detail)
{
    PAGED_CODE();

    if (stage == VioGpuNativeStartEntered)
    {
        InitializeNativeActivationTrace();
        InterlockedExchange(&m_NativePresentDiagnosticRecorded, 2);
        InterlockedExchange(&m_NativePresentExecutionDiagnosticRecorded, 2);
        InterlockedExchange(&m_NativePresentCopyProbeState, 3);
        InterlockedExchange(&m_NativeSubmissionFaultDiagnosticRecorded, 2);
    }

    KeWaitForSingleObject(&m_NativeActivationTraceMutex, Executive, KernelMode, FALSE, NULL);
    VioGpuActivationStartStage(&m_NativeActivationTrace, static_cast<UINT>(stage), static_cast<UINT>(status), detail);
    PersistNativeActivationTrace();
    KeReleaseMutex(&m_NativeActivationTraceMutex, FALSE);

    HANDLE deviceKey = NULL;
    NTSTATUS openStatus = IoOpenDeviceRegistryKey(m_pPhysicalDevice,
                                                  PLUGPLAY_REGKEY_DRIVER,
                                                  KEY_QUERY_VALUE | KEY_SET_VALUE,
                                                  &deviceKey);
    if (!NT_SUCCESS(openStatus))
    {
        DbgPrintEx(DPFLTR_DEFAULT_ID,
                   DPFLTR_ERROR_LEVEL,
                   "viogpu native start diagnostic: registry open failed, stage=0x%04X status=0x%08X\n",
                   static_cast<DWORD>(stage),
                   openStatus);
        return;
    }

    NTSTATUS presentReasonWrite = STATUS_SUCCESS;
    NTSTATUS presentExecuteStageWrite = STATUS_SUCCESS;
    NTSTATUS presentEpochInvalidateWrite = STATUS_SUCCESS;
    NTSTATUS presentEpochCommitWrite = STATUS_SUCCESS;
    NTSTATUS parameterPhaseInvalidateWrite = STATUS_SUCCESS;
    NTSTATUS parameterWriteStatusInvalidateWrite = STATUS_SUCCESS;
    if (stage == VioGpuNativeStartEntered)
    {
        DWORD parameterPhaseZero = 0;
        parameterPhaseInvalidateWrite = WriteRegistryDWORD(deviceKey,
                                                           L"NativeContextGetParamPhase",
                                                           &parameterPhaseZero);
        DWORD parameterWriteStatus = static_cast<DWORD>(parameterPhaseInvalidateWrite);
        parameterWriteStatusInvalidateWrite = WriteRegistryDWORD(deviceKey,
                                                                 L"NativeContextGetParamWriteStatus",
                                                                 &parameterWriteStatus);

        DWORD previousPresentEpoch = 0;
        NTSTATUS presentEpochReadStatus = ReadRegistryDWORD(deviceKey,
                                                            L"NativePresentDiagnosticEpoch",
                                                            &previousPresentEpoch);
        BOOLEAN presentEpochReadAvailable = NT_SUCCESS(presentEpochReadStatus) ||
                                            presentEpochReadStatus == STATUS_OBJECT_NAME_NOT_FOUND;
        DWORD previousCommittedPresentEpoch = previousPresentEpoch & ~1UL;
        BOOLEAN presentEpochAvailable = presentEpochReadAvailable && previousCommittedPresentEpoch <= MAXULONG - 2;
        DWORD presentEpochInvalid = presentEpochAvailable ? previousCommittedPresentEpoch + 1 : MAXULONG;
        DWORD presentReason = 0;
        DWORD presentExecuteStage = 0;
        DWORD presentCopyProbeSequence = 0;
        DWORD presentEpochCommitted = presentEpochAvailable ? previousCommittedPresentEpoch + 2 : 0;
        presentEpochInvalidateWrite = presentEpochAvailable ? WriteRegistryDWORD(deviceKey,
                                                                                 L"NativePresentDiagnosticEpoch",
                                                                                 &presentEpochInvalid)
                                                            : STATUS_INTEGER_OVERFLOW;
        presentReasonWrite = presentEpochInvalidateWrite;
        if (NT_SUCCESS(presentReasonWrite))
        {
            presentReasonWrite = WriteRegistryDWORD(deviceKey, L"NativePresentReason", &presentReason);
        }
        presentExecuteStageWrite = presentReasonWrite;
        if (NT_SUCCESS(presentExecuteStageWrite))
        {
            presentExecuteStageWrite = WriteRegistryDWORD(deviceKey,
                                                          L"NativePresentExecuteStage",
                                                          &presentExecuteStage);
        }
        presentEpochCommitWrite = presentExecuteStageWrite;
        if (NT_SUCCESS(presentExecuteStageWrite))
        {
            presentEpochCommitWrite = WriteRegistryDWORD(deviceKey,
                                                         L"NativePresentCopyProbeSequence",
                                                         &presentCopyProbeSequence);
        }
        if (NT_SUCCESS(presentEpochCommitWrite))
        {
            presentEpochCommitWrite = WriteRegistryDWORD(deviceKey,
                                                         L"NativePresentDiagnosticEpoch",
                                                         &presentEpochCommitted);
        }
        if (NT_SUCCESS(presentEpochCommitWrite))
        {
            InterlockedExchange(&m_NativeSubmissionFaultCallerRva, 0);
            InterlockedExchange(&m_NativeSubmissionFaultExecutionDiagnosticState, 0);
            InterlockedExchange(&m_NativeSubmissionFaultPresentSubmitStage, 0);
            InterlockedExchange(&m_NativeSubmissionFaultPresentSubmitStatus, 0);
            InterlockedExchange(&m_NativeSubmissionFaultPresentSubmitDetail, 0);
            InterlockedExchange(&m_NativePresentDiagnosticRecorded, 0);
            InterlockedExchange(&m_NativePresentExecutionDiagnosticRecorded, 0);
            InterlockedExchange(&m_NativePresentCopyProbeSequence, 0);
            InterlockedExchange(&m_NativePresentCopyProbeState, 0);
            InterlockedExchange(&m_NativeSubmissionFaultDiagnosticRecorded, 0);
        }
    }

    DWORD statusValue = static_cast<DWORD>(status);
    DWORD stageValue = static_cast<DWORD>(stage);
    NTSTATUS statusWrite = WriteRegistryDWORD(deviceKey, L"NativeStartStatus", &statusValue);
    NTSTATUS detailWrite = WriteRegistryDWORD(deviceKey, L"NativeStartDetail", &detail);
    // Stage is the commit marker for the status/detail pair.
    NTSTATUS stageWrite = WriteRegistryDWORD(deviceKey, L"NativeStartStage", &stageValue);
    ZwClose(deviceKey);

    if (!NT_SUCCESS(parameterPhaseInvalidateWrite) || !NT_SUCCESS(parameterWriteStatusInvalidateWrite) ||
        !NT_SUCCESS(presentEpochInvalidateWrite) || !NT_SUCCESS(presentReasonWrite) ||
        !NT_SUCCESS(presentExecuteStageWrite) || !NT_SUCCESS(presentEpochCommitWrite) || !NT_SUCCESS(statusWrite) ||
        !NT_SUCCESS(detailWrite) || !NT_SUCCESS(stageWrite))
    {
        DbgPrintEx(DPFLTR_DEFAULT_ID,
                   DPFLTR_ERROR_LEVEL,
                   "viogpu native start diagnostic: write failed, stage=0x%04X status=0x%08X "
                   "writes=%08X/%08X/%08X/%08X/%08X/%08X/%08X/%08X/%08X\n",
                   stageValue,
                   statusValue,
                   parameterPhaseInvalidateWrite,
                   parameterWriteStatusInvalidateWrite,
                   presentEpochInvalidateWrite,
                   presentReasonWrite,
                   presentExecuteStageWrite,
                   presentEpochCommitWrite,
                   statusWrite,
                   detailWrite,
                   stageWrite);
        return;
    }

    DbgPrintEx(DPFLTR_DEFAULT_ID,
               DPFLTR_INFO_LEVEL,
               "viogpu native start diagnostic: stage=0x%04X status=0x%08X detail=0x%08X\n",
               stageValue,
               statusValue,
               detail);
}

VOID VioGpuDod::RecordNativeContextCreateDiagnostic(_In_ VIOGPU_NATIVE_CONTEXT_CREATE_STAGE stage,
                                                    _In_ NTSTATUS status,
                                                    _In_ DWORD detail)
{
    PAGED_CODE();

    HANDLE deviceKey = NULL;
    NTSTATUS openStatus = IoOpenDeviceRegistryKey(m_pPhysicalDevice, PLUGPLAY_REGKEY_DRIVER, KEY_SET_VALUE, &deviceKey);
    if (!NT_SUCCESS(openStatus))
    {
        DbgPrintEx(DPFLTR_DEFAULT_ID,
                   DPFLTR_ERROR_LEVEL,
                   "viogpu native context create diagnostic: registry open failed, stage=0x%04X "
                   "status=0x%08X open=0x%08X\n",
                   static_cast<DWORD>(stage),
                   status,
                   openStatus);
        return;
    }

    DWORD statusValue = static_cast<DWORD>(status);
    DWORD detailValue = detail;
    DWORD stageValue = static_cast<DWORD>(stage);
    NTSTATUS statusWrite = WriteRegistryDWORD(deviceKey, L"NativeContextCreateStatus", &statusValue);
    NTSTATUS detailWrite = WriteRegistryDWORD(deviceKey, L"NativeContextCreateDetail", &detailValue);
    /* Keep the first failing transport stage separate from the final Current
     * commit marker.  The latter is intentionally written during rollback and
     * otherwise hides whether blob creation, BAR mapping, VA discovery, or
     * submit-queue setup was the first rejected operation. */
    NTSTATUS failureWrite = STATUS_SUCCESS;
    if (stage == VioGpuNativeContextCreateEntered)
    {
        DWORD zero = 0;
        failureWrite = WriteRegistryDWORD(deviceKey, L"NativeContextCreateFailureStage", &zero);
        if (NT_SUCCESS(failureWrite))
        {
            failureWrite = WriteRegistryDWORD(deviceKey, L"NativeContextCreateFailureStatus", &zero);
        }
        if (NT_SUCCESS(failureWrite))
        {
            failureWrite = WriteRegistryDWORD(deviceKey, L"NativeContextCreateFailureDetail", &zero);
        }
    }
    else if (stage != VioGpuNativeContextCreateCurrent && stage != VioGpuNativeContextCreateComplete &&
             status != STATUS_SUCCESS && status != STATUS_PENDING)
    {
        DWORD failureStageValue = static_cast<DWORD>(stage);
        DWORD failureStatusValue = static_cast<DWORD>(status);
        failureWrite = WriteRegistryDWORD(deviceKey, L"NativeContextCreateFailureStage", &failureStageValue);
        if (NT_SUCCESS(failureWrite))
        {
            failureWrite = WriteRegistryDWORD(deviceKey, L"NativeContextCreateFailureStatus", &failureStatusValue);
        }
        if (NT_SUCCESS(failureWrite))
        {
            failureWrite = WriteRegistryDWORD(deviceKey, L"NativeContextCreateFailureDetail", &detailValue);
        }
    }
    /* Stage is the commit marker for the status/detail pair. */
    NTSTATUS stageWrite = WriteRegistryDWORD(deviceKey, L"NativeContextCreateStage", &stageValue);
    ZwClose(deviceKey);

    if (!NT_SUCCESS(statusWrite) || !NT_SUCCESS(detailWrite) || !NT_SUCCESS(failureWrite) || !NT_SUCCESS(stageWrite))
    {
        DbgPrintEx(DPFLTR_DEFAULT_ID,
                   DPFLTR_ERROR_LEVEL,
                   "viogpu native context create diagnostic: write failed, stage=0x%04X "
                   "status=0x%08X writes=%08X/%08X/%08X/%08X\n",
                   stageValue,
                   statusValue,
                   statusWrite,
                   detailWrite,
                   failureWrite,
                   stageWrite);
        return;
    }

    DbgPrintEx(DPFLTR_DEFAULT_ID,
               DPFLTR_INFO_LEVEL,
               "viogpu native context create diagnostic: stage=0x%04X status=0x%08X detail=0x%08X\n",
               stageValue,
               statusValue,
               detailValue);
}

VOID VioGpuDod::RecordNativeContextDestroyDiagnostic(_In_ VIOGPU_NATIVE_CONTEXT_DESTROY_STAGE stage,
                                                     _In_ NTSTATUS status,
                                                     _In_ DWORD detail,
                                                     _In_ DWORD hostResult,
                                                     _In_ UINT contextId,
                                                     _In_ DWORD contextState,
                                                     _In_ DWORD ownerState,
                                                     _In_ BOOLEAN released,
                                                     _In_ BOOLEAN retrying,
                                                     _In_ BOOLEAN ownerRetained)
{
    PAGED_CODE();

    /* The lifecycle mutex holder is DestroyNativeContext, so the stage it last
     * reported names the sub-step a waiter is blocked behind. */
    InterlockedExchange(&m_NativeContextDestroyCurrentStage, static_cast<LONG>(stage));

    LARGE_INTEGER timeout;
    timeout.QuadPart = -10LL * 1000 * 1000;
    NTSTATUS mutexStatus = KeWaitForSingleObject(&m_NativeContextDestroyDiagnosticMutex,
                                                 Executive,
                                                 KernelMode,
                                                 FALSE,
                                                 &timeout);
    if (mutexStatus != STATUS_SUCCESS)
    {
        DbgPrintEx(DPFLTR_DEFAULT_ID,
                   DPFLTR_ERROR_LEVEL,
                   "viogpu native context destroy diagnostic: mutex wait failed, stage=0x%04X "
                   "status=0x%08X wait=0x%08X\n",
                   static_cast<DWORD>(stage),
                   static_cast<DWORD>(status),
                   mutexStatus);
        return;
    }

    HANDLE deviceKey = NULL;
    NTSTATUS openStatus = IoOpenDeviceRegistryKey(m_pPhysicalDevice, PLUGPLAY_REGKEY_DRIVER, KEY_SET_VALUE, &deviceKey);
    if (!NT_SUCCESS(openStatus))
    {
        KeReleaseMutex(&m_NativeContextDestroyDiagnosticMutex, FALSE);
        DbgPrintEx(DPFLTR_DEFAULT_ID,
                   DPFLTR_ERROR_LEVEL,
                   "viogpu native context destroy diagnostic: registry open failed, stage=0x%04X "
                   "status=0x%08X open=0x%08X\n",
                   static_cast<DWORD>(stage),
                   static_cast<DWORD>(status),
                   openStatus);
        return;
    }

    DWORD attemptValue = static_cast<DWORD>(InterlockedIncrement(&m_NativeContextDestroyAttempt));
    DWORD invalidStageValue = 0;
    DWORD stageValue = static_cast<DWORD>(stage);
    DWORD statusValue = static_cast<DWORD>(status);
    DWORD contextIdValue = contextId;
    DWORD releasedValue = released ? 1U : 0U;
    DWORD retryingValue = retrying ? 1U : 0U;
    DWORD ownerRetainedValue = ownerRetained ? 1U : 0U;
    // Range formatting over-aligns these parallel local tables.
    // clang-format off
    PCWSTR valueSuffixes[] = {
        L"Attempt",
        L"Status",
        L"Detail",
        L"HostResult",
        L"ContextId",
        L"ContextState",
        L"OwnerState",
        L"Released",
        L"Retrying",
        L"OwnerRetained",
    };
    PDWORD values[] = {
        &attemptValue,
        &statusValue,
        &detail,
        &hostResult,
        &contextIdValue,
        &contextState,
        &ownerState,
        &releasedValue,
        &retryingValue,
        &ownerRetainedValue,
    };
    // clang-format on
    static_assert(ARRAYSIZE(valueSuffixes) == ARRAYSIZE(values), "destroy diagnostic value table mismatch");
    DWORD slot = contextId % VioGpuNativeContextDestroyDiagnosticSlotCount;
    DECLARE_UNICODE_STRING_SIZE(slotStageName, 96);
    NTSTATUS writeStatus = RtlUnicodeStringPrintf(&slotStageName, L"NativeContextDestroySlot%02uStage", slot);
    if (NT_SUCCESS(writeStatus))
    {
        writeStatus = WriteRegistryDWORD(deviceKey, slotStageName.Buffer, &invalidStageValue);
    }
    for (UINT index = 0; index < ARRAYSIZE(valueSuffixes); ++index)
    {
        if (!NT_SUCCESS(writeStatus))
        {
            break;
        }
        DECLARE_UNICODE_STRING_SIZE(slotValueName, 96);
        writeStatus = RtlUnicodeStringPrintf(&slotValueName,
                                             L"NativeContextDestroySlot%02u%ws",
                                             slot,
                                             valueSuffixes[index]);
        if (NT_SUCCESS(writeStatus))
        {
            writeStatus = WriteRegistryDWORD(deviceKey, slotValueName.Buffer, values[index]);
        }
        if (!NT_SUCCESS(writeStatus))
        {
            break;
        }
    }
    if (NT_SUCCESS(writeStatus))
    {
        // Stage is the commit marker for the rest of this context slot.
        writeStatus = WriteRegistryDWORD(deviceKey, slotStageName.Buffer, &stageValue);
    }
    ZwClose(deviceKey);
    KeReleaseMutex(&m_NativeContextDestroyDiagnosticMutex, FALSE);

    DbgPrintEx(DPFLTR_DEFAULT_ID,
               NT_SUCCESS(writeStatus) ? DPFLTR_INFO_LEVEL : DPFLTR_ERROR_LEVEL,
               "viogpu native context destroy diagnostic: attempt=%u stage=0x%04X status=0x%08X "
               "detail=0x%08X host=%u context=%u slot=%u state=%u owner=%u released=%u retrying=%u retained=%u "
               "write=0x%08X\n",
               attemptValue,
               stageValue,
               statusValue,
               detail,
               hostResult,
               contextId,
               slot,
               contextState,
               ownerState,
               releasedValue,
               retryingValue,
               ownerRetainedValue,
               writeStatus);
}

VOID VioGpuDod::RecordNativeAllocationRangeDiagnostic(_In_ NTSTATUS status,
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
                                                      _In_ DWORD allocationHostState)
{
    PAGED_CODE();

    HANDLE deviceKey = NULL;
    NTSTATUS openStatus = IoOpenDeviceRegistryKey(m_pPhysicalDevice, PLUGPLAY_REGKEY_DRIVER, KEY_SET_VALUE, &deviceKey);
    if (!NT_SUCCESS(openStatus))
    {
        DbgPrintEx(DPFLTR_DEFAULT_ID,
                   DPFLTR_ERROR_LEVEL,
                   "viogpu native allocation range diagnostic: registry open failed, status=0x%08X open=0x%08X\n",
                   status,
                   openStatus);
        return;
    }

    DWORD statusValue = static_cast<DWORD>(status);
    DWORD requestedLow = static_cast<DWORD>(requestedIova);
    DWORD requestedHigh = static_cast<DWORD>(requestedIova >> 32);
    DWORD collisionLow = static_cast<DWORD>(collisionIova);
    DWORD collisionHigh = static_cast<DWORD>(collisionIova >> 32);
    DWORD collisionResource = collisionResourceId;
    DWORD collisionContext = collisionContextId;
    DWORD destroying = allocationDestroying ? 1U : 0U;
    NTSTATUS writes[13] = {};
    writes[0] = WriteRegistryDWORD(deviceKey, L"NativeContextAllocationRangeStatus", &statusValue);
    writes[1] = WriteRegistryDWORD(deviceKey, L"NativeContextAllocationRangeRequestedIovaLow", &requestedLow);
    writes[2] = WriteRegistryDWORD(deviceKey, L"NativeContextAllocationRangeRequestedIovaHigh", &requestedHigh);
    writes[3] = WriteRegistryDWORD(deviceKey, L"NativeContextAllocationRangeCollisionIovaLow", &collisionLow);
    writes[4] = WriteRegistryDWORD(deviceKey, L"NativeContextAllocationRangeCollisionIovaHigh", &collisionHigh);
    writes[5] = WriteRegistryDWORD(deviceKey, L"NativeContextAllocationRangeCollisionLength", &collisionLength);
    writes[6] = WriteRegistryDWORD(deviceKey, L"NativeContextAllocationRangeCollisionResourceId", &collisionResource);
    writes[7] = WriteRegistryDWORD(deviceKey, L"NativeContextAllocationRangeCollisionContextId", &collisionContext);
    writes[8] = WriteRegistryDWORD(deviceKey, L"NativeContextAllocationRangeCount", &rangeCount);
    writes[9] = WriteRegistryDWORD(deviceKey, L"NativeContextAllocationRangeRegistrationState", &registrationState);
    writes[10] = WriteRegistryDWORD(deviceKey,
                                    L"NativeContextAllocationRangeRegistrationReferences",
                                    &registrationReferences);
    writes[11] = WriteRegistryDWORD(deviceKey, L"NativeContextAllocationRangeAllocationDestroying", &destroying);
    writes[12] = WriteRegistryDWORD(deviceKey,
                                    L"NativeContextAllocationRangeAllocationHostState",
                                    &allocationHostState);
    DWORD reasonValue = reason;
    NTSTATUS reasonWrite = STATUS_SUCCESS;
    for (UINT index = 0; index < ARRAYSIZE(writes); ++index)
    {
        if (!NT_SUCCESS(writes[index]))
        {
            reasonWrite = writes[index];
            break;
        }
    }
    if (NT_SUCCESS(reasonWrite))
    {
        reasonWrite = WriteRegistryDWORD(deviceKey, L"NativeContextAllocationRangeReason", &reasonValue);
    }
    ZwClose(deviceKey);

    DbgPrintEx(DPFLTR_DEFAULT_ID,
               NT_SUCCESS(reasonWrite) ? DPFLTR_INFO_LEVEL : DPFLTR_ERROR_LEVEL,
               "viogpu native allocation range diagnostic: status=0x%08X reason=%u ranges=%u "
               "requested=0x%llX collision=0x%llX/%u resource=%u context=%u registration=%u/%u destroying=%u host=%u "
               "writes=0x%08X\n",
               statusValue,
               reason,
               rangeCount,
               requestedIova,
               collisionIova,
               collisionLength,
               collisionResourceId,
               collisionContextId,
               registrationState,
               registrationReferences,
               destroying,
               allocationHostState,
               reasonWrite);
}

NTSTATUS VioGpuDod::PublishNativeRenderSubmitContractSnapshot(HANDLE deviceKey)
{
    PAGED_CODE();
    // DestroyAllocation can run concurrently. Serialize only this read/write
    // pair so an older unpublished exporter cannot overwrite complete evidence.
    NTSTATUS status = KeWaitForSingleObject(&m_NativeRenderSubmitPublishMutex, Executive, KernelMode, FALSE, NULL);
    if (!NT_SUCCESS(status))
    {
        return status;
    }
    // One atomic registry value: schema, published flag, then 26 immutable fields.
    DWORD snapshot[28] = {1, 0};
    snapshot[1] = ReadNativeRenderSubmitContract(&snapshot[2], 26);
    UNICODE_STRING name;
    RtlInitUnicodeString(&name, L"NativeRenderSubmitContractSnapshot");
    status = ZwSetValueKey(deviceKey, &name, 0, REG_BINARY, snapshot, sizeof(snapshot));
    if (NT_SUCCESS(status)) status = PublishNativeMmioFlipDiagnostics(deviceKey);
    const NTSTATUS pendingOwnerStatus = PublishNativePendingOwnerDiagnostic(deviceKey);
    if (NT_SUCCESS(status)) status = pendingOwnerStatus;
    const NTSTATUS preResetStatus = PublishFirstResetEngineSnapshot(deviceKey);
    if (NT_SUCCESS(status)) status = preResetStatus;
    KeReleaseMutex(&m_NativeRenderSubmitPublishMutex, FALSE);
    return status;
}

VOID VioGpuDod::RecordNativeAllocationDestroyDiagnostic(_In_ DWORD stage,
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
                                                        _In_ SIZE_T rangeLength)
{
    PAGED_CODE();

    HANDLE deviceKey = NULL;
    NTSTATUS openStatus = IoOpenDeviceRegistryKey(m_pPhysicalDevice, PLUGPLAY_REGKEY_DRIVER, KEY_SET_VALUE, &deviceKey);
    if (!NT_SUCCESS(openStatus))
    {
        DbgPrintEx(DPFLTR_DEFAULT_ID,
                   DPFLTR_ERROR_LEVEL,
                   "viogpu native allocation destroy diagnostic: registry open failed, stage=0x%04X "
                   "status=0x%08X open=0x%08X\n",
                   stage,
                   static_cast<DWORD>(status),
                   openStatus);
        return;
    }

    DWORD statusValue = static_cast<DWORD>(status);
    DWORD nativeContextValue = nativeContextPresent ? 1U : 0U;
    DWORD contextRangeValue = contextRangePresent ? 1U : 0U;
    DWORD contextRangeLinkedValue = contextRangeLinked ? 1U : 0U;
    DWORD destroyingValue = allocationDestroying ? 1U : 0U;
    DWORD contextIdValue = contextId;
    DWORD requestedLow = static_cast<DWORD>(requestedIova);
    DWORD requestedHigh = static_cast<DWORD>(requestedIova >> 32);
    DWORD rangeLow = static_cast<DWORD>(rangeIova);
    DWORD rangeHigh = static_cast<DWORD>(rangeIova >> 32);
    ULONGLONG length = static_cast<ULONGLONG>(rangeLength);
    DWORD lengthLow = static_cast<DWORD>(length);
    DWORD lengthHigh = static_cast<DWORD>(length >> 32);
    DWORD resourceIdValue = resourceId;
    /* Published here rather than from the present-execution diagnostic because
     * that one is claimed once per boot: an allocation destroy happens
     * constantly, so these three always carry the latest completion-notify
     * failure. */
    DWORD unansweredPresentRoundTrips = ReadUnansweredPresentRoundTrips();
    DWORD notifyFailureReason = ReadNativeNotifyFailureReason();
    DWORD notifyFailureStatus = ReadNativeNotifyFailureStatus();
    DWORD notifyFailureCount = ReadNativeNotifyFailureCount();
    DWORD crtcVsyncEnabled = ReadCrtcVsyncEnabled();
    DWORD crtcVsyncDelivered = ReadCrtcVsyncDeliveredCount();
    DWORD preemptDeferred = ReadNativePreemptDeferredCount();
    DWORD preemptReported = ReadNativePreemptReportedCount();
    DWORD preemptReset = ReadNativePreemptResetCount();
    DWORD completionDropped = ReadNativeCompletionDroppedCount();
    DWORD completionDroppedFence = ReadNativeCompletionDroppedFenceId();
    DWORD contextSwitchQueued = static_cast<DWORD>(InterlockedCompareExchange(&m_NativeContextSwitchQueued, 0, 0));
    DWORD contextSwitchRejected = static_cast<DWORD>(InterlockedCompareExchange(&m_NativeContextSwitchRejected, 0, 0));
    DWORD resetDeviceCallerRva = ReadResetDeviceCallerRva();
    DWORD resetDeviceCount = ReadResetDeviceCount();
    DWORD fenceTraceIndex = VioGpuReadFenceTraceIndex();
    DWORD fenceTraceLastEvent = VioGpuReadFenceTraceLastEvent();
    DWORD fenceTraceLastFenceId = VioGpuReadFenceTraceLastFenceId();
    DWORD fenceTraceLastSubmitted = VioGpuReadFenceTraceLastSubmitted();
    DWORD renderFailure[] = {ReadNativeRenderFailure(0),
                             ReadNativeRenderFailure(1),
                             ReadNativeRenderFailure(2),
                             ReadNativeRenderFailure(3),
                             ReadNativeRenderFailure(4),
                             ReadNativeRenderFailure(5)};
    DWORD apertureFailureStage = ReadNativeApertureFailureStage();
    DWORD apertureFailureStatus = ReadNativeApertureFailureStatus();
    DWORD apertureFailureDetail = ReadNativeApertureFailureDetail();
    DWORD apertureRetireCount = ReadNativeApertureRetireCount();
    DWORD apertureIdleCount = ReadNativeApertureIdleCount();
    DWORD apertureMapSkipCount = ReadNativeApertureMapSkipCount();
    DWORD hardwareResetState = ReadHardwareResetState();
    DWORD hardwareResetCallerRva = ReadHardwareResetCallerRva();
    DWORD hardwareResetFirstCallerRva = ReadHardwareResetFirstCallerRva();
    DWORD nativeContextFailFirstCallerRva = ReadNativeContextFailFirstCallerRva();
    DWORD nativeContextFailCount = ReadNativeContextFailCount();
    /* Which gate escalated, readable without a PDB.  FirstSite is the episode's
     * origin and LastSite whoever re-failed an already dead adapter; the caller
     * RVAs beside them separate several gates inside one function. */
    /* Read NativeOwnerUnprovenReleaseTotal before the two values beside it: zero
     * means the path never ran, not that no unproven release happened. */
    DWORD nativeOwnerUnprovenReleaseTotal = ReadNativeOwnerUnprovenReleaseTotal();
    DWORD nativeOwnerUnprovenReleaseFirstSite = ReadNativeOwnerUnprovenReleaseFirstSite();
    DWORD nativeOwnerUnprovenReleaseFirstCallerRva = ReadNativeOwnerUnprovenReleaseFirstCallerRva();
    DWORD nativeContextFailFirstSite = ReadNativeContextFailFirstSite();
    DWORD nativeContextFailLastSite = ReadNativeContextFailLastSite();
    DWORD nativeGenerationStaleCount = ReadNativeContextGenerationStaleCount();
    DWORD nativeGenerationStaleFirstSite = ReadNativeContextGenerationStaleFirstSite();
    DWORD nativeGenerationStaleFirstCallerRva = ReadNativeContextGenerationStaleFirstCallerRva();
    DWORD lifecycleTimeoutCount = ReadNativeContextLifecycleTimeoutCount();
    DWORD lifecycleGaveUpCount = ReadNativeContextLifecycleGaveUpCount();
    DWORD lifecycleHolderRva = ReadNativeContextLifecycleHolderRva();
    DWORD lifecycleTimeoutStage = ReadNativeContextLifecycleTimeoutStage();
    DWORD lifecycleHeldMs = ReadNativeContextLifecycleHeldMs();
    DWORD scanoutTimeoutCount = ReadScanoutWaitTimeoutCount();
    DWORD scanoutGaveUpCount = ReadScanoutWaitGaveUpCount();
    DWORD scanoutHolderRva = ReadScanoutWaitHolderRva();
    DWORD displayStartViews = ReadDisplayCounter(0);
    DWORD displayStartChildren = ReadDisplayCounter(1);
    DWORD displayIsSupportedCalls = ReadDisplayCounter(2);
    DWORD displayIsSupportedRejects = ReadDisplayCounter(3);
    DWORD displayEnumCofuncCalls = ReadDisplayCounter(4);
    DWORD displayCommitCalls = ReadDisplayCounter(5);
    DWORD displayCommitStatus = ReadDisplayCounter(6);
    DWORD displaySetSourceAddrCalls = ReadDisplayCounter(7);
    DWORD displayChildStatusCalls = ReadDisplayCounter(8);
    DWORD displayChildConnected = ReadDisplayCounter(9);
    DWORD displayDescriptorCalls = ReadDisplayCounter(10);
    DWORD displayDescriptorHasEdid = ReadDisplayCounter(11);
    DWORD displayMonitorModesCalls = ReadDisplayCounter(12);
    DWORD displayRecommendVidPnCalls = ReadDisplayCounter(13);
    DWORD displayCommitNumPaths = ReadDisplayCounter(14);
    DWORD displayCommitPinnedMode = ReadDisplayCounter(15);
    DWORD displayCommitPoweredOff = ReadDisplayCounter(16);
    DWORD displaySetSourceVisCalls = ReadDisplayCounter(17);
    DWORD displayFlipFlushCalls = ReadDisplayCounter(18);
    DWORD displayFlipFlushResult = ReadDisplayCounter(19);
    DWORD displayPrimaryNonZeroPages = ReadDisplayCounter(20);
    DWORD displayPrimaryFirstPixel = ReadDisplayCounter(21);
    DWORD displayPresentCalls = ReadDisplayCounter(22);
    DWORD displayPresentRejectFlags = ReadDisplayCounter(23);
    DWORD displayPresentRejectOther = ReadDisplayCounter(24);
    DWORD displayFlipRejectNative = ReadDisplayCounter(25);
    DWORD displayPresentLastRejectFlags = ReadDisplayCounter(26);
    DWORD displayFlipRejectKind = ReadDisplayCounter(27);
    DWORD displayPresentSrcStandard = ReadDisplayCounter(28);
    DWORD displayPresentSrcNative = ReadDisplayCounter(29);
    DWORD displayPresentSrcNativeMaxNonZero = ReadDisplayCounter(30);
    DWORD displayPresentSrcStandardMaxNonZero = ReadDisplayCounter(31);
    DWORD displayEscapeCalls = ReadDisplayCounter(32);
    DWORD displayPresentBlitCalls = ReadDisplayCounter(33);
    DWORD displayPresentBlitReject = ReadDisplayCounter(34);
    DWORD displayPresentBlitStatus = ReadDisplayCounter(35);
    DWORD displayPresentBlitWidth = ReadDisplayCounter(36);
    DWORD displayPresentBlitHeight = ReadDisplayCounter(37);
    DWORD displayPublishCalls = ReadDisplayCounter(38);
    DWORD displayPublishStatus = ReadDisplayCounter(39);
    DWORD displayTeardownDegraded = ReadDisplayCounter(40);
    DWORD displayTeardownDestroyFail = ReadDisplayCounter(41);
    DWORD displayStandardAllocCalls = ReadDisplayCounter(42);
    DWORD displayStandardAllocRejects = ReadDisplayCounter(43);
    DWORD displayStandardAllocStatus = ReadDisplayCounter(44);
    DWORD displayBlitKernelUsec = ReadDisplayCounter(45);
    DWORD displayBlitReadbackUsec = ReadDisplayCounter(46);
    DWORD displayBlitPayloadNonBlack = ReadDisplayCounter(47);
    DWORD displayScanoutRefreshes = ReadDisplayCounter(48);
    DWORD displayPresentGeometryRejects = ReadDisplayCounter(49);
    DWORD displayExpectedScanoutWidth = ReadDisplayCounter(50);
    DWORD displayExpectedScanoutHeight = ReadDisplayCounter(51);
    DWORD displayPresent2DStage = ReadDisplayCounter(52);
    DWORD displayPresent2DTransferStarts = ReadDisplayCounter(53);
    DWORD displayPresent2DTransferCompletions = ReadDisplayCounter(54);
    DWORD displayPresent2DTransferLastUsec = ReadDisplayCounter(55);
    DWORD displayPresent2DTransferMaxUsec = ReadDisplayCounter(56);
    DWORD displayPresent2DTransferResult = ReadDisplayCounter(57);
    DWORD displayPresent2DFlushStarts = ReadDisplayCounter(58);
    DWORD displayPresent2DFlushCompletions = ReadDisplayCounter(59);
    DWORD displayPresent2DFlushLastUsec = ReadDisplayCounter(60);
    DWORD displayPresent2DFlushMaxUsec = ReadDisplayCounter(61);
    DWORD displayPresent2DFlushResult = ReadDisplayCounter(62);
    DWORD displayPresent2DResourceId = ReadDisplayCounter(63);
    DWORD monitorLinkQueries = ReadDisplayCounter(VioGpuMonitorLinkQueries);
    DWORD monitorLinkLastValue = ReadDisplayCounter(VioGpuMonitorLinkLastValue);
    DWORD monitorLinkClaims = ReadDisplayCounter(VioGpuMonitorLinkClaims);
    /* These five used to be read out of m_DisplayCounters.  They now come from
     * the dedicated latches, so NativeGuestAllocUnanswered can no longer read 0
     * in the same publish that carries a post-failure
     * NativeContextFailFirstCallerRva.  NativeGuestAllocRecordCount is the
     * witness for that: zero means the recorder never ran, which is a different
     * fact from "no submit was ever unanswered". */
    DWORD guestAllocSubmitResult = ReadNativeGuestAllocLastResult();
    DWORD guestAllocSubmitted = ReadNativeGuestAllocLastSubmitted();
    DWORD guestAllocCompleted = ReadNativeGuestAllocLastCompleted();
    DWORD guestAllocUnanswered = ReadNativeGuestAllocUnansweredCount();
    DWORD synchronousLongestWaitSlices = ReadNativeSynchronousMaxWaitSlices();
    DWORD guestAllocRecordCount = ReadNativeGuestAllocRecordCount();
    DWORD guestAllocRejected = ReadNativeGuestAllocRejectedCount();
    DWORD guestAllocNotSubmitted = ReadNativeGuestAllocNotSubmittedCount();
    DWORD guestAllocFirstFailValid = ReadNativeGuestAllocFirstFailValid();
    DWORD guestAllocFirstFailResult = ReadNativeGuestAllocFirstFailResult();
    DWORD guestAllocFirstFailSubmitted = ReadNativeGuestAllocFirstFailSubmitted();
    DWORD guestAllocFirstFailCompleted = ReadNativeGuestAllocFirstFailCompleted();
    DWORD guestAllocFirstFailWaitSlices = ReadNativeGuestAllocFirstFailWaitSlices();
    DWORD guestAllocFirstFailCallerRva = ReadNativeGuestAllocFirstFailCallerRva();
    DWORD pagingResetSuppressedCount = ReadNativePagingResetSuppressedCount();
    /* The first synchronous timeout is already latched by the control queue with
     * its own publication protocol, but the only routine that wrote it to the
     * driver key did not run on 58535 -- no NativeSynchronousTimeout* value
     * appears in that boot's snapshot at all.  Carry it on the publish that does
     * run: Valid with WaitStatus STATUS_TIMEOUT means the 30 s budget ran out and
     * the refusal was ours, while Valid==0 next to a nonzero
     * NativeGuestAllocUnanswered means the Host answered with something the queue
     * could not classify instead of stalling.  That is the distinction the whole
     * diagnosis turns on. */
    /* Per-channel epoch state.  Read NativeAdapterEpochState first: a poisoned
     * adapter epoch means one application's control stall still reached the
     * display path and the channel split did not hold, so everything below is
     * describing a different failure. */
    DWORD adapterEpochState = m_pHWDevice != NULL ? m_pHWDevice->AdapterEpochState() : 0;
    DWORD adapterEpochGeneration = m_pHWDevice != NULL ? m_pHWDevice->AdapterEpochGeneration() : 0;
    DWORD adapterPoisonCallerRva = m_pHWDevice != NULL ? m_pHWDevice->AdapterPoisonCallerRva() : 0;
    DWORD adapterMaxWaitSlices = m_pHWDevice != NULL ? m_pHWDevice->AdapterMaxWaitSlices() : 0;
    DWORD nativeEpochState = m_pHWDevice != NULL ? m_pHWDevice->NativeChannelEpochState() : 0;
    DWORD nativeEpochGeneration = m_pHWDevice != NULL ? m_pHWDevice->NativeChannelEpochGeneration() : 0;
    DWORD nativePoisonCallerRva = m_pHWDevice != NULL ? m_pHWDevice->NativeChannelPoisonCallerRva() : 0;
    DWORD nativeMaxWaitSlices = m_pHWDevice != NULL ? m_pHWDevice->NativeChannelMaxWaitSlices() : 0;
    /* Both must stay zero.  A nonzero lock-order count means a thread holding the
     * native epoch asked for the adapter epoch and was refused instead of
     * deadlocking; a nonzero id count means a caller put a standard-2D resource on
     * the native channel, or the reverse, and the 16/9 assignment has drifted. */
    DWORD lockOrderRefusals = m_pHWDevice != NULL ? m_pHWDevice->SynchronousLockOrderRefusals() : 0;
    DWORD nativeResourceIdRefusals = m_pHWDevice != NULL ? m_pHWDevice->NativeResourceIdRefusals() : 0;
    VIOGPU_SYNCHRONOUS_TIMEOUT_DIAGNOSTIC firstTimeout = {};
    DWORD firstTimeoutValid =
        m_pHWDevice != NULL && m_pHWDevice->GetFirstSynchronousTimeout(&firstTimeout) ? 1U : 0U;
    DWORD firstTimeoutWaitStatus = firstTimeout.WaitStatus;
    DWORD firstTimeoutCallerRva = firstTimeout.CallerRva;
    DWORD firstTimeoutEpochGeneration = firstTimeout.EpochGeneration;
    DWORD firstTimeoutCommandBytes = firstTimeout.CommandBytes;
    VIOGPU_SYNCHRONOUS_ADMISSION_DIAGNOSTIC firstAdmission = {};
    DWORD firstAdmissionValid =
        m_pHWDevice != NULL && m_pHWDevice->GetFirstSynchronousAdmission(&firstAdmission) ? 1U : 0U;
    VIOGPU_QUEUE_FAILURE_DIAGNOSTIC firstQueueFailure = {};
    DWORD firstQueueFailureValid =
        m_pHWDevice != NULL && m_pHWDevice->GetFirstQueueFailure(&firstQueueFailure) ? 1U : 0U;
    VIOGPU_RESET_REQUEST_DIAGNOSTIC firstReset = {};
    DWORD firstResetValid = GetFirstResetRequest(&firstReset) ? 1U : 0U;
    VIOGPU_2D_DESTROY_DIAGNOSTIC firstDestroy = {};
    DWORD firstDestroyValid = GetFirst2DDestroyFailure(&firstDestroy) ? 1U : 0U;
    DWORD timingPathCalls = ReadDisplayCounter(VioGpuTimingPathCalls);
    DWORD timingPathLastStatus = ReadDisplayCounter(VioGpuTimingPathLastStatus);
    DWORD timingPathWireFormat = ReadDisplayCounter(VioGpuTimingPathWireFormat);
    DWORD timingPathColorSpace = ReadDisplayCounter(VioGpuTimingPathColorSpace);
    DWORD timingPathRejects = ReadDisplayCounter(VioGpuTimingPathRejects);
    DWORD overlayCapsQueries = ReadDisplayCounter(VioGpuOverlayCapsQueries);
    DWORD overlayCheckQueries = ReadDisplayCounter(VioGpuOverlayCheckQueries);
    DWORD overlayCheckAccepts = ReadDisplayCounter(VioGpuOverlayCheckAccepts);
    DWORD overlayFlipCalls = ReadDisplayCounter(VioGpuOverlayFlipCalls);
    DWORD overlayFlipRejects = ReadDisplayCounter(VioGpuOverlayFlipRejects);
    DWORD overlayFlipAccepts = ReadDisplayCounter(VioGpuOverlayFlipAccepts);
    DWORD displayMmioFlipCalls = ReadDisplayCounter(VioGpuDisplayMmioFlipCalls);
    DWORD displayMmioFlipRejects = ReadDisplayCounter(VioGpuDisplayMmioFlipRejects);
    DWORD displayMmioFlipRejectKind = ReadDisplayCounter(VioGpuDisplayMmioFlipRejectKind);
    DWORD displayMmioFlipLastFlags = ReadDisplayCounter(VioGpuDisplayMmioFlipLastFlags);
    DWORD displayMmioFlipApplied = ReadDisplayCounter(VioGpuDisplayMmioFlipApplied);
    DWORD displayMmioFlipApplyFailures = ReadDisplayCounter(VioGpuDisplayMmioFlipApplyFailures);
    DWORD displayMmioFlipLastApplyStatus = ReadDisplayCounter(VioGpuDisplayMmioFlipLastApplyStatus);
    DWORD displayFlipPresentCalls = ReadDisplayCounter(VioGpuDisplayFlipPresentCalls);
    DWORD displayFlipPresentRejects = ReadDisplayCounter(VioGpuDisplayFlipPresentRejects);
    DWORD flipDiagnostics[VioGpuDisplayCounterCount - VioGpuFlipLatencyOver3ms];
    for (ULONG i = 0; i < ARRAYSIZE(flipDiagnostics); ++i)
        flipDiagnostics[i] = ReadDisplayCounter(VioGpuFlipLatencyOver3ms + i);
    DWORD nativeContextFailCallerRva = ReadNativeContextFailCallerRva();
    DWORD submissionFaultCallerRva = ReadNativeSubmissionFaultCallerRva();
    DWORD submissionFaultPresentStage = ReadNativeSubmissionFaultPresentSubmitStage();
    DWORD submissionFaultPresentStatus = ReadNativeSubmissionFaultPresentSubmitStatus();
    DWORD submissionFaultPresentDetail = ReadNativeSubmissionFaultPresentSubmitDetail();
    DWORD fenceRetireMissCount = VioGpuCountFenceTraceEvent(VioGpuFenceTraceRetireMiss);
    DWORD fenceRenderRejectCount = VioGpuCountFenceTraceEvent(VioGpuFenceTraceRenderReject);
    DWORD fencePagingDropCount = VioGpuCountFenceTraceEvent(VioGpuFenceTracePagingDrop);
    DWORD apertureFailureCount = ReadNativeApertureFailureCount();
    DWORD pagingResetCount = ReadNativePagingResetCount();
    struct VALUE_WRITE
    {
        PCWSTR Name;
        PDWORD Value;
    } writes[] = {
                                                                                                        {L"NativeUnansw"
                                                                                                         L"eredPresentR"
                                                                                                         L"oundTrips",
                                                                                                         &unansweredPresentRoundTrips},
                                                                                                        {L"NativeNotify"
                                                                                                         L"FailureReaso"
                                                                                                         L"n",
                                                                                                         &notifyFailureReason},
                                                                                                        {L"NativeNotify"
                                                                                                         L"FailureStatu"
                                                                                                         L"s",
                                                                                                         &notifyFailureStatus},
                                                                                                        {L"NativeNotify"
                                                                                                         L"FailureCoun"
                                                                                                         L"t",
                                                                                                         &notifyFailureCount},
                                                                                                        {L"NativeCrtcVs"
                                                                                                         L"yncEnabled",
                                                                                                         &crtcVsyncEnabled},
                                                                                                        {L"NativeCrtcVs"
                                                                                                         L"yncDelivere"
                                                                                                         L"d",
                                                                                                         &crtcVsyncDelivered},
                                                                                                        {L"NativePreemp"
                                                                                                         L"tDeferred",
                                                                                                         &preemptDeferred},
                                                                                                        {L"NativePreemp"
                                                                                                         L"tReported",
                                                                                                         &preemptReported},
                                                                                                        {L"NativePreemp"
                                                                                                         L"tReset",
                                                                                                         &preemptReset},
                                                                                                        {L"NativeComple"
                                                                                                         L"tionDropped",
                                                                                                         &completionDropped},
                                                                                                        {L"NativeComple"
                                                                                                         L"tionDroppedF"
                                                                                                         L"enceId",
                                                                                                         &completionDroppedFence},
                                                                                                        {L"NativeContextSwitchQueued",
                                                                                                         &contextSwitchQueued},
                                                                                                        {L"NativeContextSwitchRejected",
                                                                                                         &contextSwitchRejected},
                                                                                                        {L"NativeResetD"
                                                                                                         L"eviceCallerR"
                                                                                                         L"va",
                                                                                                         &resetDeviceCallerRva},
                                                                                                        {L"NativeResetD"
                                                                                                         L"eviceCount",
                                                                                                         &resetDeviceCount},
                                                                                                        {L"NativeContex"
                                                                                                         L"tAllocationD"
                                                                                                         L"estroyStage",
                                                                                                         &stage},
                                                                                                        {L"NativeContex"
                                                                                                         L"tAllocationD"
                                                                                                         L"estroyStatu"
                                                                                                         L"s",
                                                                                                         &statusValue},
                                                                                                        {L"NativeContex"
                                                                                                         L"tAllocationD"
                                                                                                         L"estroyDetai"
                                                                                                         L"l",
                                                                                                         &detail},
                                                                                                        {L"NativeContex"
                                                                                                         L"tAllocationD"
                                                                                                         L"estroyNative"
                                                                                                         L"ContextPrese"
                                                                                                         L"nt",
                                                                                                         &nativeContextValue},
                                                                                                        {L"NativeContex"
                                                                                                         L"tAllocationD"
                                                                                                         L"estroyContex"
                                                                                                         L"tRangePresen"
                                                                                                         L"t",
                                                                                                         &contextRangeValue},
                                                                                                        {L"NativeContex"
                                                                                                         L"tAllocationD"
                                                                                                         L"estroyContex"
                                                                                                         L"tRangeLinke"
                                                                                                         L"d",
                                                                                                         &contextRangeLinkedValue},
                                                                                                        {L"NativeContex"
                                                                                                         L"tAllocationD"
                                                                                                         L"estroyRegist"
                                                                                                         L"rationState",
                                                                                                         &registrationState},
                                                                                                        {L"NativeContex"
                                                                                                         L"tAllocationD"
                                                                                                         L"estroyRegist"
                                                                                                         L"rationRefere"
                                                                                                         L"nces",
                                                                                                         &registrationReferences},
                                                                                                        {L"NativeContex"
                                                                                                         L"tAllocationD"
                                                                                                         L"estroyAlloca"
                                                                                                         L"tionDestroyi"
                                                                                                         L"ng",
                                                                                                         &destroyingValue},
                                                                                                        {L"NativeContex"
                                                                                                         L"tAllocationD"
                                                                                                         L"estroyAlloca"
                                                                                                         L"tionHostStat"
                                                                                                         L"e",
                                                                                                         &allocationHostState},
                                                                                                        {L"NativeContex"
                                                                                                         L"tAllocationD"
                                                                                                         L"estroyContex"
                                                                                                         L"tId",
                                                                                                         &contextIdValue},
                                                                                                        {L"NativeContex"
                                                                                                         L"tAllocationD"
                                                                                                         L"estroyResour"
                                                                                                         L"ceId",
                                                                                                         &resourceIdValue},
                                                                                                        {L"NativeContex"
                                                                                                         L"tAllocationD"
                                                                                                         L"estroyRangeC"
                                                                                                         L"ount",
                                                                                                         &rangeCount},
                                                                                                        {L"NativeContex"
                                                                                                         L"tAllocationD"
                                                                                                         L"estroyReques"
                                                                                                         L"tedIovaLow",
                                                                                                         &requestedLow},
                                                                                                        {L"NativeContex"
                                                                                                         L"tAllocationD"
                                                                                                         L"estroyReques"
                                                                                                         L"tedIovaHigh",
                                                                                                         &requestedHigh},
                                                                                                        {L"NativeContex"
                                                                                                         L"tAllocationD"
                                                                                                         L"estroyRangeI"
                                                                                                         L"ovaLow",
                                                                                                         &rangeLow},
                                                                                                        {L"NativeContex"
                                                                                                         L"tAllocationD"
                                                                                                         L"estroyRangeI"
                                                                                                         L"ovaHigh",
                                                                                                         &rangeHigh},
                                                                                                        {L"NativeContex"
                                                                                                         L"tAllocationD"
                                                                                                         L"estroyRangeL"
                                                                                                         L"engthLow",
                                                                                                         &lengthLow},
                                                                                                        {L"NativeContex"
                                                                                                         L"tAllocationD"
                                                                                                         L"estroyRangeL"
                                                                                                         L"engthHigh",
                                                                                                         &lengthHigh},
                                                                                                        {L"NativeFenceT"
                                                                                                         L"raceIndex",
                                                                                                         &fenceTraceIndex},
                                                                                                        {L"NativeFenceT"
                                                                                                         L"raceLastEven"
                                                                                                         L"t",
                                                                                                         &fenceTraceLastEvent},
                                                                                                        {L"NativeFenceT"
                                                                                                         L"raceLastFenc"
                                                                                                         L"e",
                                                                                                         &fenceTraceLastFenceId},
                                                                                                        {L"NativeFenceT"
                                                                                                         L"raceLastSubm"
                                                                                                         L"i"
                                                                                                         L"tted",
                                                                                                         &fenceTraceLastSubmitted},
                                                                                                        {L"NativeApertu"
                                                                                                         L"reFailStage",
                                                                                                         &apertureFailureStage},
                                                                                                        {L"NativeApertu"
                                                                                                         L"reFailStatu"
                                                                                                         L"s",
                                                                                                         &apertureFailureStatus},
                                                                                                        {L"NativeApertu"
                                                                                                         L"reFailDetai"
                                                                                                         L"l",
                                                                                                         &apertureFailureDetail},
                                                                                                        {L"NativeApertu"
                                                                                                         L"reFailCount",
                                                                                                         &apertureFailureCount},
                                                                                                        {L"NativePaging"
                                                                                                         L"ResetCount",
                                                                                                         &pagingResetCount},
                                                                                                        {L"NativeApertu"
                                                                                                         L"reRetireCoun"
                                                                                                         L"t",
                                                                                                         &apertureRetireCount},
                                                                                                        {L"NativeApertu"
                                                                                                         L"reIdleCount",
                                                                                                         &apertureIdleCount},
                                                                                                        {L"NativeApertu"
                                                                                                         L"reMapSkipCou"
                                                                                                         L"n"
                                                                                                         L"t",
                                                                                                         &apertureMapSkipCount},
                                                                                                        {L"NativeHardwa"
                                                                                                         L"reResetStat"
                                                                                                         L"e",
                                                                                                         &hardwareResetState},
                                                                                                        {L"NativeHardwa"
                                                                                                         L"reResetCalle"
                                                                                                         L"r"
                                                                                                         L"Rva",
                                                                                                         &hardwareResetCallerRva},
                                                                                                        {L"NativeContex"
                                                                                                         L"tFailCallerR"
                                                                                                         L"v"
                                                                                                         L"a",
                                                                                                         &nativeContextFailCallerRva},
                                                                                                        {L"NativeContex"
                                                                                                         L"tGenerationS"
                                                                                                         L"t"
                                                                                                         L"aleCount",
                                                                                                         &nativeGenerationStaleCount},
                                                                                                        {L"NativeContex"
                                                                                                         L"tGenerationS"
                                                                                                         L"t"
                                                                                                         L"aleFirstSite",
                                                                                                         &nativeGenerationStaleFirstSite},
                                                                                                        {L"NativeContex"
                                                                                                         L"tGenerationS"
                                                                                                         L"t"
                                                                                                         L"aleFirstCall"
                                                                                                         L"erRva",
                                                                                                         &nativeGenerationStaleFirstCallerRva},
                                                                                                        {L"NativeFenceR"
                                                                                                         L"etireMissCou"
                                                                                                         L"n"
                                                                                                         L"t",
                                                                                                         &fenceRetireMissCount},
                                                                                                        {L"NativeFenceR"
                                                                                                         L"enderRejectC"
                                                                                                         L"o"
                                                                                                         L"unt",
                                                                                                         &fenceRenderRejectCount},
                                                                                                        {L"NativeFenceP"
                                                                                                         L"agingDropCou"
                                                                                                         L"n"
                                                                                                         L"t",
                                                                                                         &fencePagingDropCount},
                                                                                                        {L"NativeSubmis"
                                                                                                         L"sionFaultCal"
                                                                                                         L"l"
                                                                                                         L"erRva",
                                                                                                         &submissionFaultCallerRva},
                                                                                                        {L"NativeHardwa"
                                                                                                         L"reResetFirst"
                                                                                                         L"C"
                                                                                                         L"allerRva",
                                                                                                         &hardwareResetFirstCallerRva},
                                                                                                        {L"NativeContex"
                                                                                                         L"tFailFirstCa"
                                                                                                         L"l"
                                                                                                         L"lerRva",
                                                                                                         &nativeContextFailFirstCallerRva},
                                                                                                        {L"NativeContex"
                                                                                                         L"tFailCount",
                                                                                                         &nativeContextFailCount},
                                                                                                        {L"NativeOwnerUnprovenReleaseTotal",
                                                                                                         &nativeOwnerUnprovenReleaseTotal},
                                                                                                        {L"NativeOwnerUnprovenReleaseFirstSite",
                                                                                                         &nativeOwnerUnprovenReleaseFirstSite},
                                                                                                        {L"NativeOwnerUnprovenReleaseFirstCallerRva",
                                                                                                         &nativeOwnerUnprovenReleaseFirstCallerRva},
                                                                                                        {L"NativeContextFailFirstSite",
                                                                                                         &nativeContextFailFirstSite},
                                                                                                        {L"NativeContextFailLastSite",
                                                                                                         &nativeContextFailLastSite},
                                                                                                        {L"NativeContex"
                                                                                                         L"tLifecycleTi"
                                                                                                         L"m"
                                                                                                         L"eoutCount",
                                                                                                         &lifecycleTimeoutCount},
                                                                                                        {L"NativeContex"
                                                                                                         L"tLifecycleGa"
                                                                                                         L"v"
                                                                                                         L"eUpCount",
                                                                                                         &lifecycleGaveUpCount},
                                                                                                        {L"NativeContex"
                                                                                                         L"tLifecycleHo"
                                                                                                         L"l"
                                                                                                         L"derRva",
                                                                                                         &lifecycleHolderRva},
                                                                                                        {L"NativeContex"
                                                                                                         L"tLifecycleTi"
                                                                                                         L"m"
                                                                                                         L"eoutStage",
                                                                                                         &lifecycleTimeoutStage},
                                                                                                        {L"NativeContex"
                                                                                                         L"tLifecycleHe"
                                                                                                         L"l"
                                                                                                         L"dMs",
                                                                                                         &lifecycleHeldMs},
                                                                                                        {L"NativeScanou"
                                                                                                         L"tWaitTimeout"
                                                                                                         L"C"
                                                                                                         L"ount",
                                                                                                         &scanoutTimeoutCount},
                                                                                                        {L"NativeScanou"
                                                                                                         L"tWaitGaveUpC"
                                                                                                         L"o"
                                                                                                         L"unt",
                                                                                                         &scanoutGaveUpCount},
                                                                                                        {L"NativeScanou"
                                                                                                         L"tWaitHolderR"
                                                                                                         L"v"
                                                                                                         L"a",
                                                                                                         &scanoutHolderRva},
                                                                                                        {L"NativeDispla"
                                                                                                         L"yStartViews",
                                                                                                         &displayStartViews},
                                                                                                        {L"NativeDispla"
                                                                                                         L"yStartChildr"
                                                                                                         L"en",
                                                                                                         &displayStartChildren},
                                                                                                        {L"NativeDispla"
                                                                                                         L"yIsSupported"
                                                                                                         L"Calls",
                                                                                                         &displayIsSupportedCalls},
                                                                                                        {L"NativeDispla"
                                                                                                         L"yIsSupported"
                                                                                                         L"Rejects",
                                                                                                         &displayIsSupportedRejects},
                                                                                                        {L"NativeDispla"
                                                                                                         L"yEnumCofuncC"
                                                                                                         L"alls",
                                                                                                         &displayEnumCofuncCalls},
                                                                                                        {L"NativeDispla"
                                                                                                         L"yCommitCall"
                                                                                                         L"s",
                                                                                                         &displayCommitCalls},
                                                                                                        {L"NativeDispla"
                                                                                                         L"yCommitStatu"
                                                                                                         L"s",
                                                                                                         &displayCommitStatus},
                                                                                                        {L"NativeDispla"
                                                                                                         L"ySetSourceAd"
                                                                                                         L"drCalls",
                                                                                                         &displaySetSourceAddrCalls},
                                                                                                        {L"NativeDispla"
                                                                                                         L"yChildStatus"
                                                                                                         L"Calls",
                                                                                                         &displayChildStatusCalls},
                                                                                                        {L"NativeDispla"
                                                                                                         L"yChildConnec"
                                                                                                         L"ted",
                                                                                                         &displayChildConnected},
                                                                                                        {L"NativeDispla"
                                                                                                         L"yDescriptorC"
                                                                                                         L"alls",
                                                                                                         &displayDescriptorCalls},
                                                                                                        {L"NativeDispla"
                                                                                                         L"yDescriptorH"
                                                                                                         L"asEdid",
                                                                                                         &displayDescriptorHasEdid},
                                                                                                        {L"NativeDispla"
                                                                                                         L"yMonitorMode"
                                                                                                         L"sCalls",
                                                                                                         &displayMonitorModesCalls},
                                                                                                        {L"NativeDispla"
                                                                                                         L"yRecommendVi"
                                                                                                         L"dPnCalls",
                                                                                                         &displayRecommendVidPnCalls},
                                                                                                        {L"NativeDispla"
                                                                                                         L"yCommitNumPa"
                                                                                                         L"ths",
                                                                                                         &displayCommitNumPaths},
                                                                                                        {L"NativeDispla"
                                                                                                         L"yCommitPinne"
                                                                                                         L"dMode",
                                                                                                         &displayCommitPinnedMode},
                                                                                                        {L"NativeDispla"
                                                                                                         L"yCommitPower"
                                                                                                         L"edOff",
                                                                                                         &displayCommitPoweredOff},
                                                                                                        {L"NativeDispla"
                                                                                                         L"ySetSourceVi"
                                                                                                         L"sCalls",
                                                                                                         &displaySetSourceVisCalls},
                                                                                                        {L"NativeDispla"
                                                                                                         L"yFlipFlushCa"
                                                                                                         L"lls",
                                                                                                         &displayFlipFlushCalls},
                                                                                                        {L"NativeDispla"
                                                                                                         L"yFlipFlushRe"
                                                                                                         L"sult",
                                                                                                         &displayFlipFlushResult},
                                                                                                        {L"NativeDispla"
                                                                                                         L"yPrimaryNonZ"
                                                                                                         L"eroPages",
                                                                                                         &displayPrimaryNonZeroPages},
                                                                                                        {L"NativeDispla"
                                                                                                         L"yPrimaryFirs"
                                                                                                         L"tPixel",
                                                                                                         &displayPrimaryFirstPixel},
                                                                                                        {L"NativeDispla"
                                                                                                         L"yPresentCall"
                                                                                                         L"s",
                                                                                                         &displayPresentCalls},
                                                                                                        {L"NativeDispla"
                                                                                                         L"yPresentReje"
                                                                                                         L"ctFlags",
                                                                                                         &displayPresentRejectFlags},
                                                                                                        {L"NativeDispla"
                                                                                                         L"yPresentReje"
                                                                                                         L"ctOther",
                                                                                                         &displayPresentRejectOther},
                                                                                                        {L"NativeDispla"
                                                                                                         L"yFlipRejectN"
                                                                                                         L"ative",
                                                                                                         &displayFlipRejectNative},
                                                                                                        {L"NativeDispla"
                                                                                                         L"yPresentLast"
                                                                                                         L"RejectFlags",
                                                                                                         &displayPresentLastRejectFlags},
                                                                                                        {L"NativeDispla"
                                                                                                         L"yFlipRejectK"
                                                                                                         L"ind",
                                                                                                         &displayFlipRejectKind},
                                                                                                        {L"NativeDispla"
                                                                                                         L"yPresentSrcS"
                                                                                                         L"tandard",
                                                                                                         &displayPresentSrcStandard},
                                                                                                        {L"NativeDispla"
                                                                                                         L"yPresentSrcN"
                                                                                                         L"ative",
                                                                                                         &displayPresentSrcNative},
                                                                                                        {L"NativeDispla"
                                                                                                         L"yPresentSrcN"
                                                                                                         L"ativeMaxNonZ"
                                                                                                         L"ero",
                                                                                                         &displayPresentSrcNativeMaxNonZero},
                                                                                                        {L"NativeDispla"
                                                                                                         L"yPresentSrcS"
                                                                                                         L"tandardMaxNo"
                                                                                                         L"nZero",
                                                                                                         &displayPresentSrcStandardMaxNonZero},
                                                                                                        {L"NativeDispla"
                                                                                                         L"yEscapeCall"
                                                                                                         L"s",
                                                                                                         &displayEscapeCalls},
                                                                                                        {L"NativeDispla"
                                                                                                         L"yPresentBlit"
                                                                                                         L"Calls",
                                                                                                         &displayPresentBlitCalls},
                                                                                                        {L"NativeDispla"
                                                                                                         L"yPresentBlit"
                                                                                                         L"Reject",
                                                                                                         &displayPresentBlitReject},
                                                                                                        {L"NativeDispla"
                                                                                                         L"yPresentBlit"
                                                                                                         L"Status",
                                                                                                         &displayPresentBlitStatus},
                                                                                                        {L"NativeDispla"
                                                                                                         L"yPresentBlit"
                                                                                                         L"Width",
                                                                                                         &displayPresentBlitWidth},
                                                                                                        {L"NativeDispla"
                                                                                                         L"yPresentBlit"
                                                                                                         L"Height",
                                                                                                         &displayPresentBlitHeight},
                                                                                                        {L"NativeDispla"
                                                                                                         L"yPublishCall"
                                                                                                         L"s",
                                                                                                         &displayPublishCalls},
                                                                                                        {L"NativeDispla"
                                                                                                         L"yPublishStat"
                                                                                                         L"us",
                                                                                                         &displayPublishStatus},
                                                                                                        {L"NativeDispla"
                                                                                                         L"yTeardownDeg"
                                                                                                         L"raded",
                                                                                                         &displayTeardownDegraded},
                                                                                                        {L"NativeDispla"
                                                                                                         L"yTeardownDes"
                                                                                                         L"troyFail",
                                                                                                         &displayTeardownDestroyFail},
                                                                                                        {L"NativeDispla"
                                                                                                         L"yStandardAll"
                                                                                                         L"ocCalls",
                                                                                                         &displayStandardAllocCalls},
                                                                                                        {L"NativeDispla"
                                                                                                         L"yStandardAll"
                                                                                                         L"ocRejects",
                                                                                                         &displayStandardAllocRejects},
                                                                                                        {L"NativeDispla"
                                                                                                         L"yStandardAll"
                                                                                                         L"ocStatus",
                                                                                                         &displayStandardAllocStatus},
                                                                                                        {L"NativeDispla"
                                                                                                         L"yBlitKernelU"
                                                                                                         L"sec",
                                                                                                         &displayBlitKernelUsec},
                                                                                                        {L"NativeDispla"
                                                                                                         L"yBlitReadbac"
                                                                                                         L"kUsec",
                                                                                                         &displayBlitReadbackUsec},
                                                                                                        {L"NativeDispla"
                                                                                                         L"yBlitPayload"
                                                                                                         L"NonBlack",
                                                                                                         &displayBlitPayloadNonBlack},
                                                                                                        {L"NativeDispla"
                                                                                                         L"yScanoutRefr"
                                                                                                         L"eshes",
                                                                                                         &displayScanoutRefreshes},
                                                                                                        {L"NativeDispla"
                                                                                                         L"yPresentGeom"
                                                                                                         L"etryRejects",
                                                                                                         &displayPresentGeometryRejects},
                                                                                                        {L"NativeDispla"
                                                                                                         L"yExpectedSca"
                                                                                                         L"noutWidth",
                                                                                                         &displayExpectedScanoutWidth},
                                                                                                        {L"NativeDispla"
                                                                                                         L"yExpectedSca"
                                                                                                         L"noutHeight",
                                                                                                         &displayExpectedScanoutHeight},
                                                                                                        {L"NativeDispla"
                                                                                                         L"yPresent2DSt"
                                                                                                         L"age",
                                                                                                         &displayPresent2DStage},
                                                                                                        {L"NativeDispla"
                                                                                                         L"yPresent2DTr"
                                                                                                         L"ansferStart"
                                                                                                         L"s",
                                                                                                         &displayPresent2DTransferStarts},
                                                                                                        {L"NativeDispla"
                                                                                                         L"yPresent2DTr"
                                                                                                         L"ansferComple"
                                                                                                         L"tions",
                                                                                                         &displayPresent2DTransferCompletions},
                                                                                                        {L"NativeDispla"
                                                                                                         L"yPresent2DTr"
                                                                                                         L"ansferLastUs"
                                                                                                         L"ec",
                                                                                                         &displayPresent2DTransferLastUsec},
                                                                                                        {L"NativeDispla"
                                                                                                         L"yPresent2DTr"
                                                                                                         L"ansferMaxUse"
                                                                                                         L"c",
                                                                                                         &displayPresent2DTransferMaxUsec},
                                                                                                        {L"NativeDispla"
                                                                                                         L"yPresent2DTr"
                                                                                                         L"ansferResul"
                                                                                                         L"t",
                                                                                                         &displayPresent2DTransferResult},
                                                                                                        {L"NativeDispla"
                                                                                                         L"yPresent2DFl"
                                                                                                         L"ushStarts",
                                                                                                         &displayPresent2DFlushStarts},
                                                                                                        {L"NativeDispla"
                                                                                                         L"yPresent2DFl"
                                                                                                         L"ushCompletio"
                                                                                                         L"ns",
                                                                                                         &displayPresent2DFlushCompletions},
                                                                                                        {L"NativeDispla"
                                                                                                         L"yPresent2DFl"
                                                                                                         L"ushLastUsec",
                                                                                                         &displayPresent2DFlushLastUsec},
                                                                                                        {L"NativeDispla"
                                                                                                         L"yPresent2DFl"
                                                                                                         L"ushMaxUsec",
                                                                                                         &displayPresent2DFlushMaxUsec},
                                                                                                        {L"NativeDispla"
                                                                                                         L"yPresent2DFl"
                                                                                                         L"ushResult",
                                                                                                         &displayPresent2DFlushResult},
                                                                                                        {L"NativeDispla"
                                                                                                         L"yPresent2DRe"
                                                                                                         L"sourceId",
                                                                                                         &displayPresent2DResourceId},
                                                                                                        {L"NativeMonitorLinkQueries",
                                                                                                         &monitorLinkQueries},
                                                                                                        {L"NativeMonitorLinkLastValue",
                                                                                                         &monitorLinkLastValue},
                                                                                                        {L"NativeMonitorLinkClaims",
                                                                                                         &monitorLinkClaims},
                                                                                                        {L"NativeGuestAllocSubmitResult",
                                                                                                         &guestAllocSubmitResult},
                                                                                                        {L"NativeGuestAllocSubmitted",
                                                                                                         &guestAllocSubmitted},
                                                                                                        {L"NativeGuestAllocCompleted",
                                                                                                         &guestAllocCompleted},
                                                                                                        {L"NativeGuestAllocUnanswered",
                                                                                                         &guestAllocUnanswered},
                                                                                                        {L"NativeSynchronousLongestWaitSlices",
                                                                                                         &synchronousLongestWaitSlices},
                                                                                                        {L"NativeAdapterEpochState",
                                                                                                         &adapterEpochState},
                                                                                                        {L"NativeAdapterEpochGeneration",
                                                                                                         &adapterEpochGeneration},
                                                                                                        {L"NativeAdapterPoisonCallerRva",
                                                                                                         &adapterPoisonCallerRva},
                                                                                                        {L"NativeAdapterMaxWaitSlices",
                                                                                                         &adapterMaxWaitSlices},
                                                                                                        {L"NativeContextEpochState",
                                                                                                         &nativeEpochState},
                                                                                                        {L"NativeContextEpochGeneration",
                                                                                                         &nativeEpochGeneration},
                                                                                                        {L"NativeContextPoisonCallerRva",
                                                                                                         &nativePoisonCallerRva},
                                                                                                        {L"NativeContextMaxWaitSlices",
                                                                                                         &nativeMaxWaitSlices},
                                                                                                        {L"NativeSynchronousLockOrderRefusals",
                                                                                                         &lockOrderRefusals},
                                                                                                        {L"NativeResourceIdRefusals",
                                                                                                         &nativeResourceIdRefusals},
                                                                                                        {L"NativeGuestAllocRecordCount",
                                                                                                         &guestAllocRecordCount},
                                                                                                        {L"NativeGuestAllocRejected",
                                                                                                         &guestAllocRejected},
                                                                                                        {L"NativeGuestAllocNotSubmitted",
                                                                                                         &guestAllocNotSubmitted},
                                                                                                        {L"NativeGuestAllocFirstFailValid",
                                                                                                         &guestAllocFirstFailValid},
                                                                                                        {L"NativeGuestAllocFirstFailResult",
                                                                                                         &guestAllocFirstFailResult},
                                                                                                        {L"NativeGuestAllocFirstFailSubmitted",
                                                                                                         &guestAllocFirstFailSubmitted},
                                                                                                        {L"NativeGuestAllocFirstFailCompleted",
                                                                                                         &guestAllocFirstFailCompleted},
                                                                                                        {L"NativeGuestAllocFirstFailWaitSlices",
                                                                                                         &guestAllocFirstFailWaitSlices},
                                                                                                        {L"NativeGuestAllocFirstFailCallerRva",
                                                                                                         &guestAllocFirstFailCallerRva},
                                                                                                        {L"NativePagingResetSuppressedCount",
                                                                                                         &pagingResetSuppressedCount},
                                                                                                        {L"NativeSynchronousFirstTimeoutValid",
                                                                                                         &firstTimeoutValid},
                                                                                                        {L"NativeSynchronousFirstTimeoutWaitStatus",
                                                                                                         &firstTimeoutWaitStatus},
                                                                                                        {L"NativeSynchronousFirstTimeoutCallerRva",
                                                                                                         &firstTimeoutCallerRva},
                                                                                                        {L"NativeSynchronousFirstTimeoutEpoch",
                                                                                                         &firstTimeoutEpochGeneration},
                                                                                                        {L"NativeSynchronousFirstTimeoutCommandBytes",
                                                                                                         &firstTimeoutCommandBytes},
                                                                                                        {L"NativeSynchronousFirstTimeoutTimeLow", &firstTimeout.TimeLow},
                                                                                                        {L"NativeSynchronousFirstTimeoutTimeHigh", &firstTimeout.TimeHigh},
                                                                                                        {L"NativeAdapterAdmissionValid", &firstAdmissionValid},
                                                                                                        {L"NativeAdapterAdmissionReason", &firstAdmission.Reason},
                                                                                                        {L"NativeAdapterAdmissionCallerRva", &firstAdmission.CallerRva},
                                                                                                        {L"NativeAdapterAdmissionWaitStatus", &firstAdmission.WaitStatus},
                                                                                                        {L"NativeAdapterAdmissionEpochState", &firstAdmission.EpochState},
                                                                                                        {L"NativeAdapterAdmissionEpochGeneration", &firstAdmission.EpochGeneration},
                                                                                                        {L"NativeAdapterAdmissionTimeLow", &firstAdmission.TimeLow},
                                                                                                        {L"NativeAdapterAdmissionTimeHigh", &firstAdmission.TimeHigh},
                                                                                                        {L"NativeQueueFailureValid", &firstQueueFailureValid},
                                                                                                        {L"NativeQueueFailureStage", &firstQueueFailure.Stage},
                                                                                                        {L"NativeQueueFailureResult", &firstQueueFailure.Result},
                                                                                                        {L"NativeQueueFailureQueueFlags", &firstQueueFailure.QueueFlags},
                                                                                                        {L"NativeQueueFailureDescriptorCapacity", &firstQueueFailure.DescriptorCapacity},
                                                                                                        {L"NativeQueueFailureOutCount", &firstQueueFailure.OutCount},
                                                                                                        {L"NativeQueueFailureInCount", &firstQueueFailure.InCount},
                                                                                                        {L"NativeQueueFailureCommandBytes", &firstQueueFailure.CommandBytes},
                                                                                                        {L"NativeQueueFailureDataBytes", &firstQueueFailure.DataBytes},
                                                                                                        {L"NativeQueueFailureResponseBytes", &firstQueueFailure.ResponseBytes},
                                                                                                        {L"NativeQueueFailureFlags", &firstQueueFailure.Flags},
                                                                                                        {L"NativeQueueFailureType", &firstQueueFailure.Type},
                                                                                                        {L"NativeQueueFailureContextId", &firstQueueFailure.ContextId},
                                                                                                        {L"NativeQueueFailureResourceId", &firstQueueFailure.ResourceId},
                                                                                                        {L"NativeQueueFailureEpochGeneration", &firstQueueFailure.EpochGeneration},
                                                                                                        {L"NativeQueueFailureTimeLow", &firstQueueFailure.TimeLow},
                                                                                                        {L"NativeQueueFailureTimeHigh", &firstQueueFailure.TimeHigh},
                                                                                                        {L"NativeResetRequestValid", &firstResetValid},
                                                                                                        {L"NativeResetRequestCallerRva", &firstReset.CallerRva},
                                                                                                        {L"NativeResetRequestHardwareState", &firstReset.HardwareState},
                                                                                                        {L"NativeResetRequestTimeLow", &firstReset.TimeLow},
                                                                                                        {L"NativeResetRequestTimeHigh", &firstReset.TimeHigh},
                                                                                                        {L"Native2DDestroyValid", &firstDestroyValid},
                                                                                                        {L"Native2DDestroyStage", &firstDestroy.Stage},
                                                                                                        {L"Native2DDestroyResult", &firstDestroy.Result},
                                                                                                        {L"Native2DDestroyResourceId", &firstDestroy.ResourceId},
                                                                                                        {L"Native2DDestroyResourceState", &firstDestroy.ResourceState},
                                                                                                        {L"Native2DDestroyResourceGenerationLow", &firstDestroy.ResourceGenerationLow},
                                                                                                        {L"Native2DDestroyResourceGenerationHigh", &firstDestroy.ResourceGenerationHigh},
                                                                                                        {L"Native2DDestroyAdapterGenerationLow", &firstDestroy.AdapterGenerationLow},
                                                                                                        {L"Native2DDestroyAdapterGenerationHigh", &firstDestroy.AdapterGenerationHigh},
                                                                                                        {L"Native2DDestroyTimeLow", &firstDestroy.TimeLow},
                                                                                                        {L"Native2DDestroyTimeHigh", &firstDestroy.TimeHigh},
                                                                                                        {L"NativeTimingPathCalls",
                                                                                                         &timingPathCalls},
                                                                                                        {L"NativeTimingPathLastStatus",
                                                                                                         &timingPathLastStatus},
                                                                                                        {L"NativeTimingPathWireFormat",
                                                                                                         &timingPathWireFormat},
                                                                                                        {L"NativeTimingPathColorSpace",
                                                                                                         &timingPathColorSpace},
                                                                                                        {L"NativeTimingPathRejects",
                                                                                                         &timingPathRejects},
                                                                                                        {L"NativeOverlayCapsQueries",
                                                                                                         &overlayCapsQueries},
                                                                                                        {L"NativeOverlayCheckQueries",
                                                                                                         &overlayCheckQueries},
                                                                                                        {L"NativeOverlayCheckAccepts",
                                                                                                         &overlayCheckAccepts},
                                                                                                        {L"NativeOverlayFlipCalls",
                                                                                                         &overlayFlipCalls},
                                                                                                        {L"NativeOverlayFlipRejects",
                                                                                                         &overlayFlipRejects},
                                                                                                        {L"NativeOverlayFlipAccepts",
                                                                                                         &overlayFlipAccepts},
                                                                                                        {L"NativeDispla"
                                                                                                         L"yMmioFlipCal"
                                                                                                         L"ls",
                                                                                                         &displayMmioFlipCalls},
                                                                                                        {L"NativeDispla"
                                                                                                         L"yMmioFlipRej"
                                                                                                         L"ects",
                                                                                                         &displayMmioFlipRejects},
                                                                                                        {L"NativeDispla"
                                                                                                         L"yMmioFlipRej"
                                                                                                         L"ectKind",
                                                                                                         &displayMmioFlipRejectKind},
                                                                                                        {L"NativeDispla"
                                                                                                         L"yMmioFlipLas"
                                                                                                         L"tFlags",
                                                                                                         &displayMmioFlipLastFlags},
                                                                                                        {L"NativeDispla"
                                                                                                         L"yMmioFlipApp"
                                                                                                         L"lied",
                                                                                                         &displayMmioFlipApplied},
                                                                                                        {L"NativeDispla"
                                                                                                         L"yMmioFlipApp"
                                                                                                         L"lyFailures",
                                                                                                         &displayMmioFlipApplyFailures},
                                                                                                        {L"NativeDispla"
                                                                                                         L"yMmioFlipLas"
                                                                                                         L"tApplyStatu"
                                                                                                         L"s",
                                                                                                         &displayMmioFlipLastApplyStatus},
                                                                                                        {L"NativeDispla"
                                                                                                         L"yFlipPresent"
                                                                                                         L"Calls",
                                                                                                         &displayFlipPresentCalls},
                                                                                                        {L"NativeDispla"
                                                                                                         L"yFlipPresent"
                                                                                                         L"Rejects",
                                                                                                         &displayFlipPresentRejects},
                                                                                                        {L"NativeFlipLatencyOver3ms",
                                                                                                         &flipDiagnostics[0]},
                                                                                                        {L"NativeFlipLatencyOver6ms",
                                                                                                         &flipDiagnostics[1]},
                                                                                                        {L"NativeFlipPickupOver2ms",
                                                                                                         &flipDiagnostics[2]},
                                                                                                        {L"NativeHostSurfaceReleaseWaitOver2ms",
                                                                                                         &flipDiagnostics[3]},
                                                                                                        {L"NativeHostSurfaceWriterWaits",
                                                                                                         &flipDiagnostics[4]},
                                                                                                        {L"NativeHostSurfaceIdleWaitOver1ms",
                                                                                                         &flipDiagnostics[5]},
                                                                                                        {L"NativeHostSurfaceScanoutOver2ms",
                                                                                                         &flipDiagnostics[6]},
                                                                                                        {L"NativeHostSurfaceAcceptOver2ms",
                                                                                                         &flipDiagnostics[7]},
                                                                                                        {L"NativeFlipLastSlowPickupUsec",
                                                                                                         &flipDiagnostics[8]},
                                                                                                        {L"NativeFlipLastSlowReleaseUsec",
                                                                                                         &flipDiagnostics[9]},
                                                                                                        {L"NativeFlipLastSlowScanoutUsec",
                                                                                                         &flipDiagnostics[10]},
                                                                                                        {L"NativeFlipLastSlowAcceptUsec",
                                                                                                         &flipDiagnostics[11]},
                                                                                                        {L"NativeFlipLastSlowTotalUsec",
                                                                                                         &flipDiagnostics[12]},
                                                                                                        {L"NativeFlipLatencyMaxUsec",
                                                                                                         &flipDiagnostics[13]},
                                                                                                        {L"NativeHostSurfaceAcceptSlowDelivery",
                                                                                                         &flipDiagnostics[14]},
                                                                                                        {L"NativeHostSurfaceAcceptSlowWake",
                                                                                                         &flipDiagnostics[15]},
                                                                                                        {L"NativeHostSurfaceLastSlowDeliveryUsec",
                                                                                                         &flipDiagnostics[16]},
                                                                                                        {L"NativeHostSurfaceLastSlowWakeUsec",
                                                                                                         &flipDiagnostics[17]},
                                                                                                        {L"NativeFlipArrivalOver4ms",
                                                                                                         &flipDiagnostics[18]},
                                                                                                        {L"NativeHostSurfaceControlPolls",
                                                                                                         &flipDiagnostics[19]},
                                                                                                        {L"NativeSurfaceWriterVidSchOver2ms",
                                                                                                         &flipDiagnostics[20]},
                                                                                                        {L"NativeSurfaceWriterDispatchOver1ms",
                                                                                                         &flipDiagnostics[21]},
                                                                                                        {L"NativeSurfaceWriterRetireOver2ms",
                                                                                                         &flipDiagnostics[22]},
                                                                                                        {L"NativeIsrToDpcOver1ms",
                                                                                                         &flipDiagnostics[23]},
                                                                                                        {L"NativeDpcRunOver1ms",
                                                                                                         &flipDiagnostics[24]},
                                                                                                        {L"NativeVsyncLateOver1ms",
                                                                                                         &flipDiagnostics[25]},
                                                                                                        {L"NativeRevokedImportsKept",
                                                                                                         &flipDiagnostics[26]},
                                                                                                        {L"NativeRevokedImportRefsSkipped",
                                                                                                         &flipDiagnostics[27]},
                                                                                                        {L"NativeSubmis"
                                                                                                         L"sionFaultPre"
                                                                                                         L"s"
                                                                                                         L"entStage",
                                                                                                         &submissionFaultPresentStage},
                                                                                                        {L"NativeSubmis"
                                                                                                         L"sionFaultPre"
                                                                                                         L"s"
                                                                                                         L"entStatus",
                                                                                                         &submissionFaultPresentStatus},
                                                                                                        {L"NativeSubmis"
                                                                                                         L"sionFaultPre"
                                                                                                         L"s"
                                                                                                         L"entDetail",
                                                                                                         &submissionFaultPresentDetail},
                                                                                                        {L"NativeRender"
                                                                                                         L"FailureStatu"
                                                                                                         L"s",
                                                                                                         &renderFailure[1]},
                                                                                                        {L"NativeRender"
                                                                                                         L"FailureDetai"
                                                                                                         L"l",
                                                                                                         &renderFailure[2]},
                                                                                                        {L"NativeRender"
                                                                                                         L"FailureInde"
                                                                                                         L"x",
                                                                                                         &renderFailure[3]},
                                                                                                        {L"NativeRender"
                                                                                                         L"FailureConte"
                                                                                                         L"xtId",
                                                                                                         &renderFailure[4]},
                                                                                                        {L"NativeRender"
                                                                                                         L"FailureResou"
                                                                                                         L"rceId",
                                                                                                         &renderFailure[5]},
                                                                                                        {L"NativeRender"
                                                                                                         L"FailureStag"
                                                                                                         L"e",
                                                                                                         &renderFailure[0]},
    };
    NTSTATUS writeStatus = STATUS_SUCCESS;
    for (UINT index = 0; index < ARRAYSIZE(writes); ++index)
    {
        writeStatus = WriteRegistryDWORD(deviceKey, writes[index].Name, writes[index].Value);
        if (!NT_SUCCESS(writeStatus))
        {
            break;
        }
    }
    if (NT_SUCCESS(writeStatus))
    {
        writeStatus = PublishCrtcVblankCadence(deviceKey);
    }
    if (NT_SUCCESS(writeStatus))
    {
        writeStatus = PublishNativeRenderSubmitContractSnapshot(deviceKey);
    }
    ZwClose(deviceKey);

    DbgPrintEx(DPFLTR_DEFAULT_ID,
               NT_SUCCESS(writeStatus) ? DPFLTR_INFO_LEVEL : DPFLTR_ERROR_LEVEL,
               "viogpu native allocation destroy diagnostic: stage=0x%04X status=0x%08X detail=%u "
               "native=%u range=%u/%u registration=%u/%u destroying=%u host=%u context=%u "
               "requested=0x%llX range=0x%llX/%llu writes=0x%08X\n",
               stage,
               statusValue,
               detail,
               nativeContextValue,
               contextRangeValue,
               contextRangeLinkedValue,
               registrationState,
               registrationReferences,
               destroyingValue,
               allocationHostState,
               contextId,
               requestedIova,
               rangeIova,
               length,
               writeStatus);
}

VOID VioGpuDod::RecordNativeContextCreateResponseDiagnostic(_In_ const VIOGPU_HOST_CONTEXT_RESPONSE_DIAGNOSTIC *diagnostic)
{
    PAGED_CODE();

    if (diagnostic == NULL)
    {
        return;
    }

    HANDLE deviceKey = NULL;
    NTSTATUS openStatus = IoOpenDeviceRegistryKey(m_pPhysicalDevice, PLUGPLAY_REGKEY_DRIVER, KEY_SET_VALUE, &deviceKey);
    if (!NT_SUCCESS(openStatus))
    {
        DbgPrintEx(DPFLTR_DEFAULT_ID,
                   DPFLTR_ERROR_LEVEL,
                   "viogpu native context response diagnostic: registry open failed, status=0x%08X\n",
                   openStatus);
        return;
    }

    DWORD responseSize = diagnostic->ResponseSize;
    DWORD type = diagnostic->Type;
    DWORD flags = diagnostic->Flags;
    DWORD fenceLow = static_cast<DWORD>(diagnostic->FenceId & 0xffffffffULL);
    DWORD fenceHigh = static_cast<DWORD>(diagnostic->FenceId >> 32);
    DWORD contextId = diagnostic->ContextId;
    DWORD ringIndex = diagnostic->RingIndex;
    DWORD padding = static_cast<DWORD>(diagnostic->Padding[0]) | (static_cast<DWORD>(diagnostic->Padding[1]) << 8) |
                    (static_cast<DWORD>(diagnostic->Padding[2]) << 16);
    DWORD submitted = diagnostic->Submitted ? 1U : 0U;
    DWORD completed = diagnostic->Completed ? 1U : 0U;
    DWORD validation = diagnostic->Validation;

    NTSTATUS writes[11] = {};
    writes[0] = WriteRegistryDWORD(deviceKey, L"NativeContextCreateResponseSize", &responseSize);
    writes[1] = WriteRegistryDWORD(deviceKey, L"NativeContextCreateResponseType", &type);
    writes[2] = WriteRegistryDWORD(deviceKey, L"NativeContextCreateResponseFlags", &flags);
    writes[3] = WriteRegistryDWORD(deviceKey, L"NativeContextCreateResponseFenceLow", &fenceLow);
    writes[4] = WriteRegistryDWORD(deviceKey, L"NativeContextCreateResponseFenceHigh", &fenceHigh);
    writes[5] = WriteRegistryDWORD(deviceKey, L"NativeContextCreateResponseContextId", &contextId);
    writes[6] = WriteRegistryDWORD(deviceKey, L"NativeContextCreateResponseRingIndex", &ringIndex);
    writes[7] = WriteRegistryDWORD(deviceKey, L"NativeContextCreateResponsePadding", &padding);
    writes[8] = WriteRegistryDWORD(deviceKey, L"NativeContextCreateResponseSubmitted", &submitted);
    writes[9] = WriteRegistryDWORD(deviceKey, L"NativeContextCreateResponseCompleted", &completed);
    writes[10] = WriteRegistryDWORD(deviceKey, L"NativeContextCreateResponseValidation", &validation);
    ZwClose(deviceKey);

    for (const NTSTATUS write : writes)
    {
        if (!NT_SUCCESS(write))
        {
            DbgPrintEx(DPFLTR_DEFAULT_ID,
                       DPFLTR_ERROR_LEVEL,
                       "viogpu native context response diagnostic: write failed, status=0x%08X\n",
                       write);
            return;
        }
    }

    DbgPrintEx(DPFLTR_DEFAULT_ID,
               DPFLTR_INFO_LEVEL,
               "viogpu native context response diagnostic: size=%u type=0x%08X flags=0x%08X "
               "fence=0x%016llX ctx=%u ring=%u padding=0x%06X submitted=%u completed=%u validation=%u\n",
               responseSize,
               type,
               flags,
               diagnostic->FenceId,
               contextId,
               ringIndex,
               padding,
               submitted,
               completed,
               validation);
}

VOID VioGpuDod::RecordNativeContextMapResponseDiagnostic(_In_ const VIOGPU_NATIVE_MAP_RESPONSE_DIAGNOSTIC *diagnostic)
{
    PAGED_CODE();

    if (diagnostic == NULL)
    {
        return;
    }

    HANDLE deviceKey = NULL;
    NTSTATUS openStatus = IoOpenDeviceRegistryKey(m_pPhysicalDevice, PLUGPLAY_REGKEY_DRIVER, KEY_SET_VALUE, &deviceKey);
    if (!NT_SUCCESS(openStatus))
    {
        DbgPrintEx(DPFLTR_DEFAULT_ID,
                   DPFLTR_ERROR_LEVEL,
                   "viogpu native context map response diagnostic: registry open failed, status=0x%08X\n",
                   openStatus);
        return;
    }

    DWORD responseSize = diagnostic->ResponseSize;
    DWORD type = diagnostic->Type;
    DWORD flags = diagnostic->Flags;
    DWORD fenceLow = static_cast<DWORD>(diagnostic->FenceId & 0xffffffffULL);
    DWORD fenceHigh = static_cast<DWORD>(diagnostic->FenceId >> 32);
    DWORD contextId = diagnostic->ContextId;
    DWORD ringIndex = diagnostic->RingIndex;
    DWORD headerPadding = static_cast<DWORD>(diagnostic->HeaderPadding[0]) |
                          (static_cast<DWORD>(diagnostic->HeaderPadding[1]) << 8) |
                          (static_cast<DWORD>(diagnostic->HeaderPadding[2]) << 16);
    DWORD mapInfo = diagnostic->MapInfo;
    DWORD mapPadding = diagnostic->MapPadding;
    DWORD submitted = diagnostic->Submitted ? 1U : 0U;
    DWORD completed = diagnostic->Completed ? 1U : 0U;
    DWORD validation = diagnostic->Validation;

    struct DIAGNOSTIC_VALUE
    {
        PCWSTR Name;
        DWORD Value;
    };
    // The validation value is the final commit marker for this response snapshot.
    // Keep the registry names as individual literals so offline readers and
    // setup diagnostics can discover them without evaluating concatenations.
    // clang-format off
    const DIAGNOSTIC_VALUE values[] = {
        {L"NativeContextCreateMapResponseSize", responseSize},
        {L"NativeContextCreateMapResponseType", type},
        {L"NativeContextCreateMapResponseFlags", flags},
        {L"NativeContextCreateMapResponseFenceLow", fenceLow},
        {L"NativeContextCreateMapResponseFenceHigh", fenceHigh},
        {L"NativeContextCreateMapResponseContextId", contextId},
        {L"NativeContextCreateMapResponseRingIndex", ringIndex},
        {L"NativeContextCreateMapResponseHeaderPadding", headerPadding},
        {L"NativeContextCreateMapResponseMapInfo", mapInfo},
        {L"NativeContextCreateMapResponseMapPadding", mapPadding},
        {L"NativeContextCreateMapResponseSubmitted", submitted},
        {L"NativeContextCreateMapResponseCompleted", completed},
        {L"NativeContextCreateMapResponseValidation", validation},
    };

    // clang-format on

    // Invalidate the previous snapshot before publishing a new one.  Validation
    // is written last and acts as the commit marker for all preceding fields.
    DWORD zero = 0;
    NTSTATUS markerClear = WriteRegistryDWORD(deviceKey, L"NativeContextCreateMapResponseValidation", &zero);
    NTSTATUS writeStatus = markerClear;
    for (UINT index = 0; index < ARRAYSIZE(values); ++index)
    {
        if (!NT_SUCCESS(writeStatus))
        {
            break;
        }
        DWORD value = values[index].Value;
        NTSTATUS currentStatus = WriteRegistryDWORD(deviceKey, values[index].Name, &value);
        if (!NT_SUCCESS(currentStatus))
        {
            writeStatus = currentStatus;
            break;
        }
    }
    ZwClose(deviceKey);

    if (!NT_SUCCESS(writeStatus))
    {
        DbgPrintEx(DPFLTR_DEFAULT_ID,
                   DPFLTR_ERROR_LEVEL,
                   "viogpu native context map response diagnostic: write failed, status=0x%08X\n",
                   writeStatus);
        return;
    }

    DbgPrintEx(DPFLTR_DEFAULT_ID,
               DPFLTR_INFO_LEVEL,
               "viogpu native context map response diagnostic: size=%u type=0x%08X flags=0x%08X "
               "fence=0x%016llX ctx=%u ring=%u header_padding=0x%06X map_info=0x%08X "
               "map_padding=0x%08X submitted=%u completed=%u validation=%u\n",
               responseSize,
               type,
               flags,
               diagnostic->FenceId,
               contextId,
               ringIndex,
               headerPadding,
               mapInfo,
               mapPadding,
               submitted,
               completed,
               validation);
}

VOID VioGpuDod::RecordNativeContextParameterDiagnostic(_Inout_ PVIOGPU_NATIVE_CONTEXT_PARAMETER_DIAGNOSTIC diagnostic)
{
    PAGED_CODE();

    if (diagnostic == NULL)
    {
        return;
    }

    const BOOLEAN physicalDeviceValid = m_pPhysicalDevice != NULL;
    diagnostic->PhysicalDeviceValid = physicalDeviceValid ? 1U : 0U;
    HANDLE deviceKey = NULL;
    NTSTATUS openStatus = physicalDeviceValid ? IoOpenDeviceRegistryKey(m_pPhysicalDevice,
                                                                        PLUGPLAY_REGKEY_DRIVER,
                                                                        KEY_SET_VALUE,
                                                                        &deviceKey)
                                              : STATUS_INVALID_DEVICE_STATE;
    diagnostic->RegistryOpenStatus = static_cast<UINT>(openStatus);
    if (!NT_SUCCESS(openStatus))
    {
        DbgPrintEx(DPFLTR_DEFAULT_ID,
                   DPFLTR_ERROR_LEVEL,
                   "viogpu native context GET_PARAM diagnostic: registry open failed, physical_device=%u "
                   "status=0x%08X\n",
                   physicalDeviceValid ? 1U : 0U,
                   openStatus);
        return;
    }

    DWORD contextId = diagnostic->ContextId;
    DWORD parameter = diagnostic->Parameter;
    DWORD sequence = diagnostic->Sequence;
    DWORD physicalDevice = physicalDeviceValid ? 1U : 0U;
    DWORD registryOpenStatus = static_cast<DWORD>(openStatus);
    DWORD windowStatus = diagnostic->WindowStatus;
    DWORD controlBarOffsetLow = static_cast<DWORD>(diagnostic->ControlBarOffset & 0xffffffffULL);
    DWORD controlBarOffsetHigh = static_cast<DWORD>(diagnostic->ControlBarOffset >> 32);
    DWORD controlAddressLow = static_cast<DWORD>(diagnostic->ControlAddress & 0xffffffffULL);
    DWORD controlAddressHigh = static_cast<DWORD>(diagnostic->ControlAddress >> 32);
    DWORD controlBlobSize = diagnostic->ControlBlobSize;
    DWORD responseOffset = diagnostic->ResponseOffset;
    DWORD responseCapacity = diagnostic->ResponseCapacity;
    DWORD seedResult = diagnostic->SeedResult;
    DWORD seedSharedSeqno = diagnostic->SeedSharedSeqno;
    DWORD sharedSeqno = diagnostic->SharedSeqno;
    DWORD sharedAsyncError = diagnostic->SharedAsyncError;
    DWORD sharedGlobalFaults = diagnostic->SharedGlobalFaults;
    DWORD outerResponseSize = diagnostic->OuterResponseSize;
    DWORD outerType = diagnostic->OuterType;
    DWORD outerSubmitted = diagnostic->OuterSubmitted;
    DWORD outerCompleted = diagnostic->OuterCompleted;
    DWORD outerValidation = diagnostic->OuterValidation;
    DWORD submitResult = diagnostic->SubmitResult;
    DWORD copyResult = diagnostic->CopyResult;
    DWORD innerResponseLength = diagnostic->InnerResponseLength;
    DWORD innerRet = diagnostic->InnerRet;
    DWORD innerPipe = diagnostic->InnerPipe;
    DWORD innerParameter = diagnostic->InnerParameter;
    DWORD innerValueLow = static_cast<DWORD>(diagnostic->InnerValue & 0xffffffffULL);
    DWORD innerValueHigh = static_cast<DWORD>(diagnostic->InnerValue >> 32);
    DWORD innerValueLength = diagnostic->InnerValueLength;
    DWORD innerPadding = diagnostic->InnerPadding;
    DWORD validation = diagnostic->Validation;
    DWORD result = diagnostic->Result;

    struct DIAGNOSTIC_VALUE
    {
        PCWSTR Name;
        DWORD Value;
    };
    // Keep the snapshot bounded and make the phase value the final commit marker.
    // clang-format off
    const DIAGNOSTIC_VALUE values[] = {
        {L"NativeContextGetParamContextId", contextId},
        {L"NativeContextGetParamParameter", parameter},
        {L"NativeContextGetParamSequence", sequence},
        {L"NativeContextGetParamPhysicalDevice", physicalDevice},
        {L"NativeContextGetParamRegistryOpenStatus", registryOpenStatus},
        {L"NativeContextGetParamWindowStatus", windowStatus},
        {L"NativeContextGetParamControlBarOffsetLow", controlBarOffsetLow},
        {L"NativeContextGetParamControlBarOffsetHigh", controlBarOffsetHigh},
        {L"NativeContextGetParamControlAddressLow", controlAddressLow},
        {L"NativeContextGetParamControlAddressHigh", controlAddressHigh},
        {L"NativeContextGetParamControlBlobSize", controlBlobSize},
        {L"NativeContextGetParamResponseOffset", responseOffset},
        {L"NativeContextGetParamResponseCapacity", responseCapacity},
        {L"NativeContextGetParamSeedResult", seedResult},
        {L"NativeContextGetParamSeedSharedSeqno", seedSharedSeqno},
        {L"NativeContextGetParamSharedSeqno", sharedSeqno},
        {L"NativeContextGetParamSharedAsyncError", sharedAsyncError},
        {L"NativeContextGetParamSharedGlobalFaults", sharedGlobalFaults},
        {L"NativeContextGetParamOuterResponseSize", outerResponseSize},
        {L"NativeContextGetParamOuterType", outerType},
        {L"NativeContextGetParamOuterSubmitted", outerSubmitted},
        {L"NativeContextGetParamOuterCompleted", outerCompleted},
        {L"NativeContextGetParamOuterValidation", outerValidation},
        {L"NativeContextGetParamSubmitResult", submitResult},
        {L"NativeContextGetParamCopyResult", copyResult},
        {L"NativeContextGetParamInnerResponseLength", innerResponseLength},
        {L"NativeContextGetParamInnerRet", innerRet},
        {L"NativeContextGetParamInnerPipe", innerPipe},
        {L"NativeContextGetParamInnerParameter", innerParameter},
        {L"NativeContextGetParamInnerValueLow", innerValueLow},
        {L"NativeContextGetParamInnerValueHigh", innerValueHigh},
        {L"NativeContextGetParamInnerValueLength", innerValueLength},
        {L"NativeContextGetParamInnerPadding", innerPadding},
        {L"NativeContextGetParamValidation", validation},
        {L"NativeContextGetParamResult", result},
    };
    // clang-format on

    DWORD zero = 0;
    NTSTATUS markerClear = WriteRegistryDWORD(deviceKey, L"NativeContextGetParamPhase", &zero);
    NTSTATUS writeStatus = markerClear;
    for (UINT index = 0; index < ARRAYSIZE(values); ++index)
    {
        if (!NT_SUCCESS(writeStatus))
        {
            break;
        }
        DWORD value = values[index].Value;
        writeStatus = WriteRegistryDWORD(deviceKey, values[index].Name, &value);
    }

    DWORD registryWriteStatus = NT_SUCCESS(writeStatus) ? static_cast<DWORD>(STATUS_SUCCESS)
                                                        : static_cast<DWORD>(writeStatus);
    diagnostic->RegistryWriteStatus = registryWriteStatus;
    NTSTATUS statusWrite = WriteRegistryDWORD(deviceKey, L"NativeContextGetParamWriteStatus", &registryWriteStatus);

    NTSTATUS markerWrite = STATUS_SUCCESS;
    if (NT_SUCCESS(writeStatus) && NT_SUCCESS(statusWrite))
    {
        DWORD phase = diagnostic->Phase;
        markerWrite = WriteRegistryDWORD(deviceKey, L"NativeContextGetParamPhase", &phase);
    }
    ZwClose(deviceKey);

    if (!NT_SUCCESS(writeStatus) || !NT_SUCCESS(statusWrite) || !NT_SUCCESS(markerWrite))
    {
        DbgPrintEx(DPFLTR_DEFAULT_ID,
                   DPFLTR_ERROR_LEVEL,
                   "viogpu native context GET_PARAM diagnostic: write failed, phase=%u data=0x%08X status=0x%08X "
                   "marker=0x%08X\n",
                   diagnostic->Phase,
                   writeStatus,
                   statusWrite,
                   markerWrite);
        return;
    }

    DbgPrintEx(DPFLTR_DEFAULT_ID,
               DPFLTR_INFO_LEVEL,
               "viogpu native context GET_PARAM diagnostic: ctx=%u param=0x%X seq=%u phase=%u "
               "window=%u rsp=0x%X/%u seed=%u seq=%u/%u outer=%u/%u type=0x%X submit=%u "
               "copy=%u inner_len=%u inner_ret=0x%X value=0x%016llX validation=%u result=%u\n",
               contextId,
               parameter,
               sequence,
               diagnostic->Phase,
               windowStatus,
               responseOffset,
               responseCapacity,
               seedResult,
               seedSharedSeqno,
               sharedSeqno,
               outerSubmitted,
               outerCompleted,
               outerType,
               submitResult,
               copyResult,
               innerResponseLength,
               innerRet,
               diagnostic->InnerValue,
               validation,
               result);
}
VOID VioGpuDod::RecordNativeContextMapMemoryDiagnostic(_In_ NTSTATUS status,
                                                       _In_ ULONGLONG physicalAddress,
                                                       _In_ ULONGLONG length,
                                                       _In_ UINT bar,
                                                       _In_ ULONGLONG regionOffset,
                                                       _In_ BOOLEAN attempted,
                                                       _In_ BOOLEAN mapped)
{
    PAGED_CODE();

    HANDLE deviceKey = NULL;
    NTSTATUS openStatus = IoOpenDeviceRegistryKey(m_pPhysicalDevice, PLUGPLAY_REGKEY_DRIVER, KEY_SET_VALUE, &deviceKey);
    if (!NT_SUCCESS(openStatus))
    {
        DbgPrintEx(DPFLTR_DEFAULT_ID,
                   DPFLTR_ERROR_LEVEL,
                   "viogpu native context map memory diagnostic: registry open failed, status=0x%08X\n",
                   openStatus);
        return;
    }

    DWORD statusValue = static_cast<DWORD>(status);
    DWORD physicalLow = static_cast<DWORD>(physicalAddress & 0xffffffffULL);
    DWORD physicalHigh = static_cast<DWORD>(physicalAddress >> 32);
    DWORD lengthLow = static_cast<DWORD>(length & 0xffffffffULL);
    DWORD lengthHigh = static_cast<DWORD>(length >> 32);
    DWORD barValue = bar;
    DWORD offsetLow = static_cast<DWORD>(regionOffset & 0xffffffffULL);
    DWORD offsetHigh = static_cast<DWORD>(regionOffset >> 32);
    DWORD mappedValue = mapped ? 1U : 0U;
    DWORD attemptedValue = attempted ? 1U : 0U;

    // Clear the commit marker before writing the request/result fields.  A reader must not
    // combine a new status with stale physical-address data from a previous context attempt.
    DWORD zero = 0;
    NTSTATUS markerClear = WriteRegistryDWORD(deviceKey, L"NativeContextCreateMapMemoryAttempted", &zero);
    NTSTATUS writes[] = {
                                                                                                        WriteRegistryDWORD(deviceKey,
                                                                                                                           L"NativeContextCreateMapMemoryStatus",
                                                                                                                           &statusValue),
                                                                                                        WriteRegistryDWORD(deviceKey,
                                                                                                                           L"NativeContextCreateMapMemoryPhysicalLow",
                                                                                                                           &physicalLow),
                                                                                                        WriteRegistryDWORD(deviceKey,
                                                                                                                           L"NativeContextCreateMapMemoryPhysicalHigh",
                                                                                                                           &physicalHigh),
                                                                                                        WriteRegistryDWORD(deviceKey,
                                                                                                                           L"NativeContextCreateMapMemoryLengthLow",
                                                                                                                           &lengthLow),
                                                                                                        WriteRegistryDWORD(deviceKey,
                                                                                                                           L"NativeContextCreateMapMemoryLengthHigh",
                                                                                                                           &lengthHigh),
                                                                                                        WriteRegistryDWORD(deviceKey,
                                                                                                                           L"NativeContextCreateMapMemoryBar",
                                                                                                                           &barValue),
                                                                                                        WriteRegistryDWORD(deviceKey,
                                                                                                                           L"NativeContextCreateMapMemoryRegionOffsetLow",
                                                                                                                           &offsetLow),
                                                                                                        WriteRegistryDWORD(deviceKey,
                                                                                                                           L"NativeContextCreateMapMemoryRegionOffsetHigh",
                                                                                                                           &offsetHigh),
                                                                                                        WriteRegistryDWORD(deviceKey,
                                                                                                                           L"NativeContextCreateMapMemoryMapped",
                                                                                                                           &mappedValue),
    };
    NTSTATUS markerWrite = STATUS_SUCCESS;
    NTSTATUS writeFailure = markerClear;
    BOOLEAN writesSucceeded = NT_SUCCESS(markerClear);
    for (const NTSTATUS write : writes)
    {
        if (!NT_SUCCESS(write))
        {
            writesSucceeded = FALSE;
            writeFailure = write;
            break;
        }
    }
    if (writesSucceeded)
    {
        markerWrite = WriteRegistryDWORD(deviceKey, L"NativeContextCreateMapMemoryAttempted", &attemptedValue);
    }
    ZwClose(deviceKey);

    if (!writesSucceeded || !NT_SUCCESS(markerWrite))
    {
        DbgPrintEx(DPFLTR_DEFAULT_ID,
                   DPFLTR_ERROR_LEVEL,
                   "viogpu native context map memory diagnostic: write failed, status=0x%08X marker=0x%08X\n",
                   status,
                   !writesSucceeded ? writeFailure : markerWrite);
        return;
    }

    DbgPrintEx(DPFLTR_DEFAULT_ID,
               DPFLTR_INFO_LEVEL,
               "viogpu native context map memory diagnostic: attempted=%u status=0x%08X "
               "physical=0x%016llX length=0x%016llX bar=%u region_offset=0x%016llX mapped=%u\n",
               attemptedValue,
               statusValue,
               physicalAddress,
               length,
               barValue,
               regionOffset,
               mappedValue);
}

VOID VioGpuDod::RecordNativeSubmitQueueCloseDiagnostic(_In_ ULONG queueId,
                                                       _In_ LONG hostResult,
                                                       _In_ ULONG stage,
                                                       _In_ ULONG detail)
{
    PAGED_CODE();

    HANDLE deviceKey = NULL;
    NTSTATUS openStatus = IoOpenDeviceRegistryKey(m_pPhysicalDevice, PLUGPLAY_REGKEY_DRIVER, KEY_SET_VALUE, &deviceKey);
    if (!NT_SUCCESS(openStatus))
    {
        DbgPrintEx(DPFLTR_DEFAULT_ID,
                   DPFLTR_ERROR_LEVEL,
                   "viogpu submitqueue close diagnostic: registry open failed, open=0x%08X\n",
                   openStatus);
        return;
    }

    DWORD resultValue = static_cast<DWORD>(hostResult);
    DWORD stageValue = stage;
    DWORD detailValue = detail;
    DWORD queueValue = queueId;
    NTSTATUS resultWrite = WriteRegistryDWORD(deviceKey, L"NativeSubmitQueueCloseHostResult", &resultValue);
    NTSTATUS stageWrite = WriteRegistryDWORD(deviceKey, L"NativeSubmitQueueCloseStage", &stageValue);
    NTSTATUS detailWrite = WriteRegistryDWORD(deviceKey, L"NativeSubmitQueueCloseDetail", &detailValue);
    // The queue id is the commit marker for the preceding result fields.
    NTSTATUS queueWrite = WriteRegistryDWORD(deviceKey, L"NativeSubmitQueueCloseQueueId", &queueValue);
    ZwClose(deviceKey);

    if (!NT_SUCCESS(resultWrite) || !NT_SUCCESS(stageWrite) || !NT_SUCCESS(detailWrite) || !NT_SUCCESS(queueWrite))
    {
        DbgPrintEx(DPFLTR_DEFAULT_ID,
                   DPFLTR_ERROR_LEVEL,
                   "viogpu submitqueue close diagnostic: write failed, writes=%08X/%08X/%08X/%08X\n",
                   resultWrite,
                   stageWrite,
                   detailWrite,
                   queueWrite);
    }
}

VOID VioGpuDod::RecordNativeSurfaceResourceDiagnostic(_In_ ULONG sequence, _In_ ULONG stage, _In_ NTSTATUS status)
{
    PAGED_CODE();
    if (sequence == 0 || sequence > 64)
        return;
    if (KeWaitForSingleObject(&m_NativeActivationTraceMutex, Executive, KernelMode, FALSE, NULL) != STATUS_SUCCESS)
        return;
    HANDLE deviceKey = NULL;
    if (NT_SUCCESS(IoOpenDeviceRegistryKey(m_pPhysicalDevice, PLUGPLAY_REGKEY_DRIVER, KEY_SET_VALUE, &deviceKey)))
    {
        DWORD marker = 0;
        DWORD stageValue = stage;
        DWORD statusValue = static_cast<DWORD>(status);
        if (NT_SUCCESS(WriteRegistryDWORD(deviceKey, L"NativeSurfaceResourceQuerySequence", &marker)) &&
            NT_SUCCESS(WriteRegistryDWORD(deviceKey, L"NativeSurfaceResourceQueryStage", &stageValue)) &&
            NT_SUCCESS(WriteRegistryDWORD(deviceKey, L"NativeSurfaceResourceQueryStatus", &statusValue)))
        {
            marker = sequence;
            WriteRegistryDWORD(deviceKey, L"NativeSurfaceResourceQuerySequence", &marker);
        }
        ZwClose(deviceKey);
    }
    KeReleaseMutex(&m_NativeActivationTraceMutex, FALSE);
}

VOID VioGpuDod::RecordNativeShareDiagnostic(_In_ ULONG opcode,
                                            _In_ NTSTATUS status,
                                            _In_ ULONG stage,
                                            _In_ ULONGLONG shareKey,
                                            _In_ ULONGLONG requestSize,
                                            _In_ ULONGLONG shareSize,
                                            _In_ ULONG hostResult,
                                            _In_ ULONG ownerContextId,
                                            _In_ ULONG resourceId,
                                            _In_ ULONG importerContextId)
{
    PAGED_CODE();

    const ULONG slot = opcode >= 5 && opcode <= 7 ? opcode - 5 : 2;
    const LONG count = NT_SUCCESS(status) ? InterlockedIncrement(&m_NativeShareOk[slot])
                                          : InterlockedIncrement(&m_NativeShareFailed[slot]);
    /* Successes publish only their first few counts; every refusal publishes. */
    if (NT_SUCCESS(status) && count > 8)
    {
        return;
    }
    HANDLE deviceKey = NULL;
    if (!NT_SUCCESS(IoOpenDeviceRegistryKey(m_pPhysicalDevice, PLUGPLAY_REGKEY_DRIVER, KEY_SET_VALUE, &deviceKey)))
    {
        return;
    }
    const struct
    {
        PCWSTR Name;
        DWORD Value;
    } counters[] = {
        {L"NativeShareExportOk", static_cast<DWORD>(InterlockedCompareExchange(&m_NativeShareOk[0], 0, 0))},
        {L"NativeShareImportOk", static_cast<DWORD>(InterlockedCompareExchange(&m_NativeShareOk[1], 0, 0))},
        {L"NativeShareReleaseOk", static_cast<DWORD>(InterlockedCompareExchange(&m_NativeShareOk[2], 0, 0))},
        {L"NativeShareExportFailed", static_cast<DWORD>(InterlockedCompareExchange(&m_NativeShareFailed[0], 0, 0))},
        {L"NativeShareImportFailed", static_cast<DWORD>(InterlockedCompareExchange(&m_NativeShareFailed[1], 0, 0))},
        {L"NativeShareReleaseFailed", static_cast<DWORD>(InterlockedCompareExchange(&m_NativeShareFailed[2], 0, 0))},
    };
    for (ULONG index = 0; index < ARRAYSIZE(counters); ++index)
    {
        DWORD value = counters[index].Value;
        (VOID) WriteRegistryDWORD(deviceKey, counters[index].Name, &value);
    }
    if (!NT_SUCCESS(status))
    {
        const struct
        {
            PCWSTR Name;
            DWORD Value;
        } failure[] = {
            {L"NativeShareFailOpcode", opcode},
            {L"NativeShareFailStatus", static_cast<DWORD>(status)},
            {L"NativeShareFailKey", static_cast<DWORD>(shareKey)},
            {L"NativeShareFailRequestSize", static_cast<DWORD>(requestSize)},
            {L"NativeShareFailShareSize", static_cast<DWORD>(shareSize)},
            {L"NativeShareFailHostResult", hostResult},
            {L"NativeShareFailOwnerContextId", ownerContextId},
            {L"NativeShareFailResourceId", resourceId},
            {L"NativeShareFailImporterContextId", importerContextId},
            // The stage is the commit marker for the fields above.
            {L"NativeShareFailStage", stage},
        };
        for (ULONG index = 0; index < ARRAYSIZE(failure); ++index)
        {
            DWORD value = failure[index].Value;
            (VOID) WriteRegistryDWORD(deviceKey, failure[index].Name, &value);
        }
    }
    ZwClose(deviceKey);
}

VOID VioGpuDod::RecordAdapterInfoTypeMap(void)
{
    PAGED_CODE();

    /* QueryAdapterInfo type 5 is refused as unsupported and Direct3D reports no
     * feature levels because of it, but DXGK_QUERYADAPTERINFOTYPE is a WDK enum
     * whose numeric values are not documented.  Publish the values this WDK
     * actually assigns so the failing type can be named instead of guessed. */
    HANDLE deviceKey = NULL;
    NTSTATUS openStatus = IoOpenDeviceRegistryKey(m_pPhysicalDevice, PLUGPLAY_REGKEY_DRIVER, KEY_SET_VALUE, &deviceKey);
    if (!NT_SUCCESS(openStatus))
    {
        return;
    }

    struct
    {
        PCWSTR Name;
        DWORD Value;
    } entries[] = {
                                                                                                        {L"NativeQaiTyp"
                                                                                                         L"eUmdPrivate",
                                                                                                         static_cast<DWORD>(DXGKQAITYPE_UMDRIVERPRIVATE)},
                                                                                                        {L"NativeQaiTyp"
                                                                                                         L"eDriverCaps",
                                                                                                         static_cast<DWORD>(DXGKQAITYPE_DRIVERCAPS)},
                                                                                                        {L"NativeQaiTyp"
                                                                                                         L"eQuerySegmen"
                                                                                                         L"t",
                                                                                                         static_cast<DWORD>(DXGKQAITYPE_QUERYSEGMENT)},
                                                                                                        {L"NativeQaiTyp"
                                                                                                         L"eQuerySegmen"
                                                                                                         L"t2",
                                                                                                         static_cast<DWORD>(DXGKQAITYPE_QUERYSEGMENT2)},
                                                                                                        {L"NativeQaiTyp"
                                                                                                         L"eQuerySegmen"
                                                                                                         L"t3",
                                                                                                         static_cast<DWORD>(DXGKQAITYPE_QUERYSEGMENT3)},
                                                                                                        {L"NativeQaiTyp"
                                                                                                         L"eNumPowerCom"
                                                                                                         L"ponents",
                                                                                                         static_cast<DWORD>(DXGKQAITYPE_NUMPOWERCOMPONENTS)},
                                                                                                        {L"NativeQaiTyp"
                                                                                                         L"e64BitOnlyCa"
                                                                                                         L"ps",
                                                                                                         static_cast<DWORD>(DXGKQAITYPE_64BITONLYCAPS)},
    };

    for (ULONG index = 0; index < ARRAYSIZE(entries); ++index)
    {
        DWORD value = entries[index].Value;
        UNICODE_STRING name;
        RtlInitUnicodeString(&name, entries[index].Name);
        ZwSetValueKey(deviceKey, &name, 0, REG_DWORD, &value, sizeof(value));
    }
    ZwClose(deviceKey);
}

VOID VioGpuDod::RecordNativeSynchronousPoisonDiagnostic(_In_ ULONG state,
                                                        _In_ ULONG generation,
                                                        _In_ ULONG callerRva,
                                                        _In_opt_ const VIOGPU_SYNCHRONOUS_TIMEOUT_DIAGNOSTIC *timeoutDiagnostic)
{
    PAGED_CODE();

    HANDLE deviceKey = NULL;
    NTSTATUS openStatus = IoOpenDeviceRegistryKey(m_pPhysicalDevice, PLUGPLAY_REGKEY_DRIVER, KEY_SET_VALUE, &deviceKey);
    if (!NT_SUCCESS(openStatus))
    {
        DbgPrintEx(DPFLTR_DEFAULT_ID,
                   DPFLTR_ERROR_LEVEL,
                   "viogpu synchronous poison diagnostic: registry open failed, state=%u open=0x%08X\n",
                   state,
                   openStatus);
        return;
    }

    DWORD stateValue = state;
    DWORD generationValue = generation;
    DWORD callerValue = callerRva;
    NTSTATUS stateWrite = WriteRegistryDWORD(deviceKey, L"NativeSynchronousEpochState", &stateValue);
    NTSTATUS generationWrite = WriteRegistryDWORD(deviceKey, L"NativeSynchronousEpochGeneration", &generationValue);
    /* Invalid first, then commit only a completely written snapshot. Like the
     * existing poison keys this is historical failure telemetry, not live state. */
    DWORD timeoutValid = 0;
    NTSTATUS timeoutWrite = WriteRegistryDWORD(deviceKey, L"NativeSynchronousTimeoutValid", &timeoutValid);
    if (NT_SUCCESS(timeoutWrite) && timeoutDiagnostic != NULL)
    {
        const struct
        {
            PCWSTR Name;
            DWORD Value;
        } fields[] = {
                                                                                                            {L"NativeSy"
                                                                                                             L"nchronou"
                                                                                                             L"sTimeout"
                                                                                                             L"Flags",
                                                                                                             timeoutDiagnostic->Flags},
                                                                                                            {L"NativeSy"
                                                                                                             L"nchronou"
                                                                                                             L"sTimeout"
                                                                                                             L"Type",
                                                                                                             timeoutDiagnostic->Type},
                                                                                                            {L"NativeSy"
                                                                                                             L"nchronou"
                                                                                                             L"sTimeout"
                                                                                                             L"ContextI"
                                                                                                             L"d",
                                                                                                             timeoutDiagnostic->ContextId},
                                                                                                            {L"NativeSy"
                                                                                                             L"nchronou"
                                                                                                             L"sTimeout"
                                                                                                             L"Resource"
                                                                                                             L"Id",
                                                                                                             timeoutDiagnostic->ResourceId},
                                                                                                            {L"NativeSy"
                                                                                                             L"nchronou"
                                                                                                             L"sTimeout"
                                                                                                             L"WaitStat"
                                                                                                             L"us",
                                                                                                             timeoutDiagnostic->WaitStatus},
                                                                                                            {L"NativeSy"
                                                                                                             L"nchronou"
                                                                                                             L"sTimeout"
                                                                                                             L"CallerRv"
                                                                                                             L"a",
                                                                                                             timeoutDiagnostic->CallerRva},
                                                                                                            {L"NativeSy"
                                                                                                             L"nchronou"
                                                                                                             L"sTimeout"
                                                                                                             L"CommandB"
                                                                                                             L"ytes",
                                                                                                             timeoutDiagnostic->CommandBytes},
                                                                                                            {L"NativeSy"
                                                                                                             L"nchronou"
                                                                                                             L"sTimeout"
                                                                                                             L"EpochGen"
                                                                                                             L"eration",
                                                                                                             timeoutDiagnostic->EpochGeneration},
        };
        for (ULONG index = 0; index < ARRAYSIZE(fields) && NT_SUCCESS(timeoutWrite); ++index)
        {
            DWORD value = fields[index].Value;
            timeoutWrite = WriteRegistryDWORD(deviceKey, fields[index].Name, &value);
        }
        if (NT_SUCCESS(timeoutWrite))
        {
            timeoutValid = 1;
            timeoutWrite = WriteRegistryDWORD(deviceKey, L"NativeSynchronousTimeoutValid", &timeoutValid);
        }
    }
    // The caller RVA is the commit marker for the preceding epoch fields.
    NTSTATUS callerWrite = WriteRegistryDWORD(deviceKey, L"NativeSynchronousPoisonCallerRva", &callerValue);
    ZwClose(deviceKey);

    if (!NT_SUCCESS(stateWrite) || !NT_SUCCESS(generationWrite) || !NT_SUCCESS(callerWrite) ||
        !NT_SUCCESS(timeoutWrite))
    {
        DbgPrintEx(DPFLTR_DEFAULT_ID,
                   DPFLTR_ERROR_LEVEL,
                   "viogpu synchronous poison diagnostic: write failed, writes=%08X/%08X/%08X/%08X\n",
                   stateWrite,
                   generationWrite,
                   callerWrite,
                   timeoutWrite);
    }
}

VOID VioGpuDod::InitializeNativeActivationTrace(void)
{
    PAGED_CODE();
    KeWaitForSingleObject(&m_NativeActivationTraceMutex, Executive, KernelMode, FALSE, NULL);
    RtlZeroMemory(&m_NativeActivationTrace, sizeof(m_NativeActivationTrace));
    HANDLE key = NULL;
    NTSTATUS status = IoOpenDeviceRegistryKey(m_pPhysicalDevice,
                                              PLUGPLAY_REGKEY_DRIVER,
                                              KEY_QUERY_VALUE | KEY_SET_VALUE,
                                              &key);
    if (NT_SUCCESS(status))
    {
        DWORD previous = 0;
        status = ReadRegistryDWORD(key, L"NativeActivationEpoch", &previous);
        UINT epoch = 0;
        if (NT_SUCCESS(status) || status == STATUS_OBJECT_NAME_NOT_FOUND)
        {
            status = VioGpuActivationNextEpoch(previous, &epoch) ? STATUS_SUCCESS : STATUS_INTEGER_OVERFLOW;
        }
        if (NT_SUCCESS(status))
        {
            DWORD pending = STATUS_PENDING;
            status = WriteRegistryDWORD(key, L"NativeActivationWriteStatus", &pending);
        }
        if (NT_SUCCESS(status))
        {
            // Odd epoch invalidates all previous records before any new write.
            DWORD invalid = epoch - 1;
            status = WriteRegistryDWORD(key, L"NativeActivationEpoch", &invalid);
        }
        if (NT_SUCCESS(status))
        {
            VioGpuActivationInitialize(&m_NativeActivationTrace,
                                       epoch,
                                       DXGKDDI_INTERFACE_VERSION,
                                       VioGpuWddmIsRenderOnlyRegistration() ? 1U : 0U);
            UNICODE_STRING name;
            RtlInitUnicodeString(&name, L"NativeActivationTrace");
            status = ZwSetValueKey(key,
                                   &name,
                                   0,
                                   REG_BINARY,
                                   &m_NativeActivationTrace,
                                   sizeof(m_NativeActivationTrace));
            if (NT_SUCCESS(status))
            {
                DWORD committed = epoch;
                status = WriteRegistryDWORD(key, L"NativeActivationEpoch", &committed);
            }
        }
        DWORD writeStatus = static_cast<DWORD>(status);
        NTSTATUS marker = WriteRegistryDWORD(key, L"NativeActivationWriteStatus", &writeStatus);
        if (NT_SUCCESS(status))
        {
            status = marker;
        }
        ZwClose(key);
    }
    if (!NT_SUCCESS(status))
    {
        m_NativeActivationTrace.Version = 0;
        DbgPrintEx(DPFLTR_DEFAULT_ID, DPFLTR_ERROR_LEVEL, "viogpu activation trace init failed 0x%08X\n", status);
    }
    KeReleaseMutex(&m_NativeActivationTraceMutex, FALSE);
}

VOID VioGpuDod::PersistNativeActivationTrace(void)
{
    PAGED_CODE();
    if (m_NativeActivationTrace.Version != 2)
    {
        return;
    }
    HANDLE key = NULL;
    NTSTATUS status = IoOpenDeviceRegistryKey(m_pPhysicalDevice, PLUGPLAY_REGKEY_DRIVER, KEY_SET_VALUE, &key);
    if (NT_SUCCESS(status))
    {
        UNICODE_STRING name;
        RtlInitUnicodeString(&name, L"NativeActivationTrace");
        DWORD pending = STATUS_PENDING;
        status = WriteRegistryDWORD(key, L"NativeActivationWriteStatus", &pending);
        if (NT_SUCCESS(status))
        {
            status = ZwSetValueKey(key,
                                   &name,
                                   0,
                                   REG_BINARY,
                                   &m_NativeActivationTrace,
                                   sizeof(m_NativeActivationTrace));
        }
        DWORD writeStatus = static_cast<DWORD>(status);
        NTSTATUS marker = WriteRegistryDWORD(key, L"NativeActivationWriteStatus", &writeStatus);
        if (NT_SUCCESS(status))
        {
            status = marker;
        }
        ZwClose(key);
    }
    if (!NT_SUCCESS(status))
    {
        DbgPrintEx(DPFLTR_DEFAULT_ID, DPFLTR_ERROR_LEVEL, "viogpu activation trace write failed 0x%08X\n", status);
    }
}

VOID VioGpuDod::RecordNativeActivationPhase(_In_ VioGpuActivationPhase phase)
{
    PAGED_CODE();
    KeWaitForSingleObject(&m_NativeActivationTraceMutex, Executive, KernelMode, FALSE, NULL);
    if (m_NativeActivationTrace.Version == 2)
    {
        m_NativeActivationTrace.Phase = phase;
        PersistNativeActivationTrace();
    }
    KeReleaseMutex(&m_NativeActivationTraceMutex, FALSE);
}

VOID VioGpuDod::RecordNativeActivationQuery(_In_ CONST DXGKARG_QUERYADAPTERINFO *query, _In_ NTSTATUS status)
{
    PAGED_CODE();
    if (query == NULL)
    {
        return;
    }
    VioGpuActivationQuery entry = {};
    entry.Type = static_cast<UINT>(query->Type);
    entry.Status = static_cast<UINT>(status);
    entry.InputSize = query->InputDataSize;
    entry.OutputSize = query->OutputDataSize;
    entry.Lifecycle = (IsDriverActive() ? 1U : 0U) | (IsHardwareInit() ? 2U : 0U) |
                      (IsHardwareResetRequested() ? 4U : 0U);
    // Readiness masks are sampled state, not necessarily this query's cause.
    // Do not dereference a hardware adapter without its lifetime reference.
    if (ExAcquireRundownProtection(&m_HardwareOperations))
    {
        entry.Lifecycle |= 8U;
        if (m_pHWDevice != NULL)
        {
            entry.Lifecycle |= 16U;
            entry.ReadinessMask = m_pHWDevice->NativeReadinessFailMask();
        }
        ExReleaseRundownProtection(&m_HardwareOperations);
    }
    entry.ReadinessMask |= static_cast<UINT>(InterlockedCompareExchange(&m_DodReadinessFailMask, 0, 0));
    // A failed query leaves its output undefined. Count-only segment queries
    // define just NbSegment, even when a poisoned descriptor pointer follows.
    if (NT_SUCCESS(status) && query->pOutputData != NULL)
    {
        if (query->Type == DXGKQAITYPE_DRIVERCAPS && query->OutputDataSize >= VIOGPU_WIN7_DRIVERCAPS_SIZE)
        {
            const auto caps = static_cast<const DXGK_DRIVERCAPS *>(query->pOutputData);
            entry.Values[0] = caps->WDDMVersion;
            entry.Values[1] = caps->SchedulingCaps.Value;
            entry.Values[2] = caps->MemoryManagementCaps.Value;
            entry.Values[3] = caps->GpuEngineTopology.NbAsymetricProcessingNodes;
            if (query->OutputDataSize >= sizeof(DXGK_DRIVERCAPS))
            {
                entry.Values[4] = caps->PreemptionCaps.GraphicsPreemptionGranularity;
                entry.Values[5] = caps->PreemptionCaps.ComputePreemptionGranularity;
                entry.Values[6] = caps->SupportPerEngineTDR;
            }
        }
        else if (query->Type == DXGKQAITYPE_QUERYSEGMENT4 && query->OutputDataSize >= sizeof(DXGK_QUERYSEGMENTOUT4))
        {
            entry.Values[0] = static_cast<const DXGK_QUERYSEGMENTOUT4 *>(query->pOutputData)->NbSegment;
        }
    }
    KeWaitForSingleObject(&m_NativeActivationTraceMutex, Executive, KernelMode, FALSE, NULL);
    if (VioGpuActivationAppend(&m_NativeActivationTrace, entry))
    {
        PersistNativeActivationTrace();
    }
    KeReleaseMutex(&m_NativeActivationTraceMutex, FALSE);
}

VOID VioGpuDod::LoadChildDescriptorMode(void)
{
    PAGED_CODE();
    const bool wddm2Interface = DXGKDDI_INTERFACE_VERSION >= DXGKDDI_INTERFACE_VERSION_WDDM2_0;
    DWORD value = 0;
    bool found = false;
    HANDLE key = NULL;
    if (NT_SUCCESS(IoOpenDeviceRegistryKey(m_pPhysicalDevice, PLUGPLAY_REGKEY_DRIVER, KEY_QUERY_VALUE, &key)))
    {
        found = NT_SUCCESS(ReadRegistryDWORD(key, L"VioGpuChildDescriptorMode", &value));
        ZwClose(key);
    }
    m_ChildDescriptorMode = VioGpuSelectChildDescriptorMode(found, value, wddm2Interface);
    DbgPrintEx(DPFLTR_DEFAULT_ID,
               DPFLTR_INFO_LEVEL,
               "viogpu child descriptor mode=%u registry=%u found=%u\n",
               static_cast<UINT>(m_ChildDescriptorMode),
               value,
               found ? 1U : 0U);
}

VOID VioGpuDod::LoadHdrTrialMask(void)
{
    PAGED_CODE();
    DWORD value = 0;
    bool found = false;
    HANDLE key = NULL;
    if (NT_SUCCESS(IoOpenDeviceRegistryKey(m_pPhysicalDevice, PLUGPLAY_REGKEY_DRIVER, KEY_QUERY_VALUE, &key)))
    {
        found = NT_SUCCESS(ReadRegistryDWORD(key, L"VioGpuHdrTrialMask", &value));
        ZwClose(key);
    }
    m_HdrTrialMask = VioGpuSelectHdrTrialMask(found, value);
    DbgPrintEx(DPFLTR_DEFAULT_ID,
               DPFLTR_INFO_LEVEL,
               "viogpu HDR trial mask=0x%X registry=0x%X found=%u\n",
               static_cast<UINT>(m_HdrTrialMask),
               value,
               found ? 1U : 0U);
}

VOID VioGpuDod::LoadColorTuning(void)
{
    PAGED_CODE();
    DWORD rangeValue = 0, basisValue = 0;
    bool rangeFound = false, basisFound = false;
    HANDLE key = NULL;
    if (NT_SUCCESS(IoOpenDeviceRegistryKey(m_pPhysicalDevice, PLUGPLAY_REGKEY_DRIVER, KEY_QUERY_VALUE, &key)))
    {
        rangeFound = NT_SUCCESS(ReadRegistryDWORD(key, L"VioGpuMonitorColorRange", &rangeValue));
        basisFound = NT_SUCCESS(ReadRegistryDWORD(key, L"VioGpuSourceColorBasis", &basisValue));
        ZwClose(key);
    }
    m_MonitorColorRange = VioGpuSelectMonitorColorRange(rangeFound, rangeValue);
    m_SourceColorBasisMode = VioGpuSelectSourceColorBasisMode(basisFound, basisValue);
    DbgPrintEx(DPFLTR_DEFAULT_ID,
               DPFLTR_INFO_LEVEL,
               "viogpu colour tuning monitorRange=%u (registry=%u found=%u) sourceBasis=%u (registry=%u found=%u)\n",
               static_cast<UINT>(m_MonitorColorRange),
               rangeValue,
               rangeFound ? 1U : 0U,
               static_cast<UINT>(m_SourceColorBasisMode),
               basisValue,
               basisFound ? 1U : 0U);
}

VOID VioGpuDod::RecordNativeActivationChild(_In_ UINT ddi,
                                            _In_ NTSTATUS status,
                                            _In_ UINT value0,
                                            _In_ UINT value1,
                                            _In_ UINT value2,
                                            _In_ UINT value3)
{
    PAGED_CODE();
    VioGpuActivationQuery entry = {};
    entry.Type = ddi;
    entry.Status = static_cast<UINT>(status);
    entry.Lifecycle = (IsDriverActive() ? 1U : 0U) | (IsHardwareInit() ? 2U : 0U) |
                      (IsHardwareResetRequested() ? 4U : 0U);
    // Failed entries must not carry output values (decoder contract).
    if (NT_SUCCESS(status))
    {
        entry.Values[0] = value0;
        entry.Values[1] = value1;
        entry.Values[2] = value2;
        entry.Values[3] = value3;
    }
    KeWaitForSingleObject(&m_NativeActivationTraceMutex, Executive, KernelMode, FALSE, NULL);
    if (VioGpuActivationAppend(&m_NativeActivationTrace, entry))
    {
        PersistNativeActivationTrace();
    }
    KeReleaseMutex(&m_NativeActivationTraceMutex, FALSE);
}

VOID VioGpuDod::RecordNativeReadinessDiagnostic(void)
{
    PAGED_CODE();

    VioGpuAdapter *adapter = m_pHWDevice;

    HANDLE deviceKey = NULL;
    NTSTATUS openStatus = IoOpenDeviceRegistryKey(m_pPhysicalDevice, PLUGPLAY_REGKEY_DRIVER, KEY_SET_VALUE, &deviceKey);
    if (!NT_SUCCESS(openStatus))
    {
        return;
    }

    /* A NULL m_pHWDevice is itself one of the readiness conditions, and it is the one
     * that used to make this function return without writing anything - which made a
     * refusal look identical to "readiness was never consulted". */
    DWORD stateValue = adapter != NULL ? adapter->NativeReadinessObservedState() : 0;
    DWORD maskValue = adapter != NULL ? adapter->NativeReadinessFailMask() : (DWORD)VIOGPU_READINESS_FAIL_NO_HW_DEVICE;
    maskValue |= static_cast<DWORD>(InterlockedCompareExchange(&m_DodReadinessFailMask, 0, 0));
    WriteRegistryDWORD(deviceKey, L"NativeReadinessObservedState", &stateValue);
    // Mask is written last so it commits the state value that belongs with it.
    WriteRegistryDWORD(deviceKey, L"NativeReadinessFailMask", &maskValue);
    ZwClose(deviceKey);
}

VOID VioGpuDod::RecordNativeQueryAdapterInfoDiagnostic(_In_ UINT type,
                                                       _In_ NTSTATUS status,
                                                       _In_ UINT inputDataSize,
                                                       _In_ UINT outputDataSize)
{
    PAGED_CODE();

    HANDLE deviceKey = NULL;
    NTSTATUS openStatus = IoOpenDeviceRegistryKey(m_pPhysicalDevice, PLUGPLAY_REGKEY_DRIVER, KEY_SET_VALUE, &deviceKey);
    if (!NT_SUCCESS(openStatus))
    {
        DbgPrintEx(DPFLTR_DEFAULT_ID,
                   DPFLTR_ERROR_LEVEL,
                   "viogpu QueryAdapterInfo diagnostic: registry open failed, type=%u status=0x%08X open=0x%08X\n",
                   type,
                   status,
                   openStatus);
        return;
    }

    DWORD statusValue = static_cast<DWORD>(status);
    DWORD inputSizeValue = inputDataSize;
    DWORD outputSizeValue = outputDataSize;
    DWORD typeValue = type;
    NTSTATUS statusWrite = WriteRegistryDWORD(deviceKey, L"NativeQueryAdapterInfoStatus", &statusValue);
    NTSTATUS inputWrite = WriteRegistryDWORD(deviceKey, L"NativeQueryAdapterInfoInputSize", &inputSizeValue);
    NTSTATUS outputWrite = WriteRegistryDWORD(deviceKey, L"NativeQueryAdapterInfoOutputSize", &outputSizeValue);
    // Type is the commit marker for the preceding status and size fields.
    NTSTATUS typeWrite = WriteRegistryDWORD(deviceKey, L"NativeQueryAdapterInfoType", &typeValue);
    ZwClose(deviceKey);

    if (!NT_SUCCESS(statusWrite) || !NT_SUCCESS(inputWrite) || !NT_SUCCESS(outputWrite) || !NT_SUCCESS(typeWrite))
    {
        DbgPrintEx(DPFLTR_DEFAULT_ID,
                   DPFLTR_ERROR_LEVEL,
                   "viogpu QueryAdapterInfo diagnostic: write failed, type=%u status=0x%08X "
                   "writes=%08X/%08X/%08X/%08X\n",
                   type,
                   statusValue,
                   statusWrite,
                   inputWrite,
                   outputWrite,
                   typeWrite);
    }
}

VOID VioGpuDod::RecordNativeCreateContextDiagnostic(_In_ ULONG flags,
                                                    _In_ UINT nodeOrdinal,
                                                    _In_ UINT engineAffinity,
                                                    _In_ UINT privateDataSize)
{
    PAGED_CODE();

    HANDLE deviceKey = NULL;
    NTSTATUS openStatus = IoOpenDeviceRegistryKey(m_pPhysicalDevice, PLUGPLAY_REGKEY_DRIVER, KEY_SET_VALUE, &deviceKey);
    if (!NT_SUCCESS(openStatus))
    {
        DbgPrintEx(DPFLTR_DEFAULT_ID,
                   DPFLTR_ERROR_LEVEL,
                   "viogpu CreateContext diagnostic: registry open failed, flags=0x%08X open=0x%08X\n",
                   flags,
                   openStatus);
        return;
    }

    DWORD nodeValue = nodeOrdinal;
    DWORD affinityValue = engineAffinity;
    DWORD privateSizeValue = privateDataSize;
    DWORD flagsValue = flags;
    (VOID) WriteRegistryDWORD(deviceKey, L"NativeCreateContextNode", &nodeValue);
    (VOID) WriteRegistryDWORD(deviceKey, L"NativeCreateContextAffinity", &affinityValue);
    (VOID) WriteRegistryDWORD(deviceKey, L"NativeCreateContextPrivateSize", &privateSizeValue);
    // Flags is the commit marker for the preceding fields.
    NTSTATUS flagsWrite = WriteRegistryDWORD(deviceKey, L"NativeCreateContextFlags", &flagsValue);
    ZwClose(deviceKey);

    if (!NT_SUCCESS(flagsWrite))
    {
        DbgPrintEx(DPFLTR_DEFAULT_ID,
                   DPFLTR_ERROR_LEVEL,
                   "viogpu CreateContext diagnostic: write failed, flags=0x%08X write=0x%08X\n",
                   flagsValue,
                   flagsWrite);
    }
}

VOID VioGpuDod::RecordNativeGdiIdentityDiagnostic(_In_ DWORD terms,
                                                  _In_ DWORD blobId,
                                                  _In_ DWORD contextId,
                                                  _In_ DWORD contextGeneration)
{
    PAGED_CODE();

    if (InterlockedCompareExchange(&m_NativeGdiIdentityDiagnosticRecorded, 1, 0) != 0)
    {
        return;
    }

    HANDLE deviceKey = NULL;
    NTSTATUS openStatus = IoOpenDeviceRegistryKey(m_pPhysicalDevice, PLUGPLAY_REGKEY_DRIVER, KEY_SET_VALUE, &deviceKey);
    if (!NT_SUCCESS(openStatus))
    {
        InterlockedExchange(&m_NativeGdiIdentityDiagnosticRecorded, 2);
        return;
    }

    DWORD blobValue = blobId;
    DWORD contextValue = contextId;
    DWORD generationValue = contextGeneration;
    DWORD termsValue = terms;
    NTSTATUS blobWrite = WriteRegistryDWORD(deviceKey, L"NativeGdiIdentityBlobId", &blobValue);
    NTSTATUS contextWrite = WriteRegistryDWORD(deviceKey, L"NativeGdiIdentityContextId", &contextValue);
    NTSTATUS generationWrite = WriteRegistryDWORD(deviceKey, L"NativeGdiIdentityContextGeneration", &generationValue);
    /* Terms last: a reader that sees a non-zero terms word has the whole record. */
    NTSTATUS termsWrite = NT_SUCCESS(blobWrite) && NT_SUCCESS(contextWrite) && NT_SUCCESS(generationWrite) ? WriteRegistryDWORD(deviceKey,
                                                                                                                                L"NativeGdiIdentityTerms",
                                                                                                                                &termsValue)
                                                                                                           : blobWrite;
    ZwClose(deviceKey);

    if (!NT_SUCCESS(termsWrite))
    {
        InterlockedExchange(&m_NativeGdiIdentityDiagnosticRecorded, 2);
        DbgPrintEx(DPFLTR_DEFAULT_ID,
                   DPFLTR_ERROR_LEVEL,
                   "viogpu GDI identity diagnostic: write failed, terms=0x%08X write=0x%08X\n",
                   terms,
                   termsWrite);
    }
}

VOID VioGpuDod::RecordNative2DBackingDiagnostic(_In_ DWORD stage,
                                                _In_ DWORD detail,
                                                _In_ DWORD resourceId,
                                                _In_ DWORD width,
                                                _In_ DWORD height,
                                                _In_ DWORD backingSize)
{
    PAGED_CODE();

    /* Presents run many times a second, so a write per present would flood the
     * device key and change timing.  But recording only the first failure latches
     * whatever went wrong during early boot and then misreports it as the current
     * state for the rest of the run - which is exactly how a stale stage 5 with
     * detail 0 outlived the condition that produced it.  Write whenever the
     * (stage, detail) pair changes instead: steady-state failures cost one write,
     * and the value always describes the most recent failure. */
    if (stage == 0)
    {
        return;
    }
    LONG stageValue32 = static_cast<LONG>(stage);
    LONG detailValue32 = static_cast<LONG>(detail);
    if (InterlockedExchange(&m_Native2DBackingLastStage, stageValue32) == stageValue32 &&
        InterlockedExchange(&m_Native2DBackingLastDetail, detailValue32) == detailValue32)
    {
        return;
    }
    InterlockedExchange(&m_Native2DBackingLastDetail, detailValue32);

    HANDLE deviceKey = NULL;
    NTSTATUS openStatus = IoOpenDeviceRegistryKey(m_pPhysicalDevice, PLUGPLAY_REGKEY_DRIVER, KEY_SET_VALUE, &deviceKey);
    if (!NT_SUCCESS(openStatus))
    {
        InterlockedExchange(&m_Native2DBackingDiagnosticRecorded, 2);
        return;
    }

    DWORD detailValue = detail;
    DWORD resourceValue = resourceId;
    DWORD stageValue = stage;
    NTSTATUS detailWrite = WriteRegistryDWORD(deviceKey, L"Native2DBackingDetail", &detailValue);
    NTSTATUS resourceWrite = WriteRegistryDWORD(deviceKey, L"Native2DBackingResourceId", &resourceValue);
    /* Create2DResourceBacking's entry guard rejects width or height of zero, and a
     * CPU-visible standard allocation is allowed to carry no surface layout at
     * all, so these are the terms that decide whether the request is submittable. */
    DWORD widthValue = width;
    DWORD heightValue = height;
    DWORD sizeValue = backingSize;
    NTSTATUS widthWrite = WriteRegistryDWORD(deviceKey, L"Native2DBackingWidth", &widthValue);
    NTSTATUS heightWrite = WriteRegistryDWORD(deviceKey, L"Native2DBackingHeight", &heightValue);
    NTSTATUS sizeWrite = WriteRegistryDWORD(deviceKey, L"Native2DBackingSizeLow", &sizeValue);
    /* Stage last: a reader that sees a non-zero stage has the whole record. */
    NTSTATUS stageWrite = NT_SUCCESS(detailWrite) && NT_SUCCESS(resourceWrite) && NT_SUCCESS(widthWrite) && NT_SUCCESS(heightWrite) && NT_SUCCESS(sizeWrite)
                                                                                                                              ? WriteRegistryDWORD(deviceKey,
                                                                                                                                                   L"Native2DBackingStage",
                                                                                                                                                   &stageValue)
                                                                                                                              : detailWrite;
    ZwClose(deviceKey);

    if (!NT_SUCCESS(stageWrite))
    {
        InterlockedExchange(&m_Native2DBackingDiagnosticRecorded, 2);
        DbgPrintEx(DPFLTR_DEFAULT_ID,
                   DPFLTR_ERROR_LEVEL,
                   "viogpu 2D backing diagnostic: write failed, stage=%u detail=0x%08X write=0x%08X\n",
                   stage,
                   detail,
                   stageWrite);
    }
}

VOID VioGpuDod::RecordNativeStandardAllocationDiagnostic(_In_ ULONG standardAllocationType)
{
    PAGED_CODE();

    HANDLE deviceKey = NULL;
    NTSTATUS openStatus = IoOpenDeviceRegistryKey(m_pPhysicalDevice, PLUGPLAY_REGKEY_DRIVER, KEY_SET_VALUE, &deviceKey);
    if (!NT_SUCCESS(openStatus))
    {
        return;
    }

    DWORD typeValue = standardAllocationType;
    NTSTATUS typeWrite = WriteRegistryDWORD(deviceKey, L"NativeStandardAllocationType", &typeValue);
    ZwClose(deviceKey);

    if (!NT_SUCCESS(typeWrite))
    {
        DbgPrintEx(DPFLTR_DEFAULT_ID,
                   DPFLTR_ERROR_LEVEL,
                   "viogpu standard allocation diagnostic: write failed, type=%u write=0x%08X\n",
                   typeValue,
                   typeWrite);
    }
}

VOID VioGpuDod::RecordNativeControlInterruptDiagnostic(_In_ ULONG interruptType, _In_ ULONG enable)
{
    PAGED_CODE();

    HANDLE deviceKey = NULL;
    NTSTATUS openStatus = IoOpenDeviceRegistryKey(m_pPhysicalDevice, PLUGPLAY_REGKEY_DRIVER, KEY_SET_VALUE, &deviceKey);
    if (!NT_SUCCESS(openStatus))
    {
        return;
    }

    DWORD enableValue = enable;
    DWORD typeValue = interruptType;
    (VOID) WriteRegistryDWORD(deviceKey, L"NativeControlInterruptEnable", &enableValue);
    // Type is the commit marker for the preceding field.
    (VOID) WriteRegistryDWORD(deviceKey, L"NativeControlInterruptType", &typeValue);
    ZwClose(deviceKey);
}

VOID VioGpuDod::RecordNativePresentDiagnostic(_In_ DWORD reason,
                                              _In_ NTSTATUS status,
                                              _In_ const VIOGPU_NATIVE_PRESENT_DIAGNOSTIC *diagnostic)
{
    PAGED_CODE();

    if (reason == 0 || diagnostic == NULL || InterlockedCompareExchange(&m_NativePresentDiagnosticRecorded, 1, 0) != 0)
    {
        return;
    }

    HANDLE deviceKey = NULL;
    NTSTATUS openStatus = IoOpenDeviceRegistryKey(m_pPhysicalDevice, PLUGPLAY_REGKEY_DRIVER, KEY_SET_VALUE, &deviceKey);
    if (!NT_SUCCESS(openStatus))
    {
        InterlockedExchange(&m_NativePresentDiagnosticRecorded, 2);
        DbgPrintEx(DPFLTR_DEFAULT_ID,
                   DPFLTR_ERROR_LEVEL,
                   "viogpu Present diagnostic: registry open failed, reason=%u status=0x%08X open=0x%08X\n",
                   reason,
                   status,
                   openStatus);
        return;
    }

    struct DIAGNOSTIC_VALUE
    {
        PCWSTR Name;
        DWORD Value;
    };
    DWORD statusValue = static_cast<DWORD>(status);
    DWORD hardwareResetState = static_cast<DWORD>(QueryHardwareResetState());
    DWORD hardwareResetCallerRva = static_cast<DWORD>(InterlockedCompareExchange(&m_HardwareResetCallerRva, 0, 0));
    DWORD submissionFaultProvenanceValid = InterlockedCompareExchange(&m_NativeSubmissionFaultDiagnosticRecorded, 2, 2) == 2 ? 1
                                                                                                                             : 0;
    DWORD submissionFaultCallerRva = submissionFaultProvenanceValid != 0 ? static_cast<DWORD>(InterlockedCompareExchange(&m_NativeSubmissionFaultCallerRva,
                                                                                                                         0,
                                                                                                                         0))
                                                                         : 0;
    DWORD submissionFaultExecutionDiagnosticState = submissionFaultProvenanceValid != 0 ? static_cast<DWORD>(InterlockedCompareExchange(&m_NativeSubmissionFaultExecutionDiagnosticState,
                                                                                                                                        0,
                                                                                                                                        0))
                                                                                        : 0;
    DWORD submissionFaultPresentSubmitStage = submissionFaultProvenanceValid != 0 ? static_cast<DWORD>(InterlockedCompareExchange(&m_NativeSubmissionFaultPresentSubmitStage,
                                                                                                                                  0,
                                                                                                                                  0))
                                                                                  : 0;
    DWORD submissionFaultPresentSubmitStatus = submissionFaultProvenanceValid != 0 ? static_cast<DWORD>(InterlockedCompareExchange(&m_NativeSubmissionFaultPresentSubmitStatus,
                                                                                                                                   0,
                                                                                                                                   0))
                                                                                   : 0;
    DWORD submissionFaultPresentSubmitDetail = submissionFaultProvenanceValid != 0 ? static_cast<DWORD>(InterlockedCompareExchange(&m_NativeSubmissionFaultPresentSubmitDetail,
                                                                                                                                   0,
                                                                                                                                   0))
                                                                                   : 0;
    // clang-format off
    const DIAGNOSTIC_VALUE values[] = {
        {L"NativePresentStatus", statusValue},
        {L"NativePresentHardwareResetState", hardwareResetState},
        {L"NativePresentHardwareResetCallerRva", hardwareResetCallerRva},
        {L"NativePresentSubmissionFaultProvenanceValid", submissionFaultProvenanceValid},
        {L"NativePresentSubmissionFaultCallerRva", submissionFaultCallerRva},
        {L"NativePresentSubmissionFaultExecutionDiagnosticState", submissionFaultExecutionDiagnosticState},
        {L"NativePresentSubmissionFaultPresentSubmitStage", submissionFaultPresentSubmitStage},
        {L"NativePresentSubmissionFaultPresentSubmitStatus", submissionFaultPresentSubmitStatus},
        {L"NativePresentSubmissionFaultPresentSubmitDetail", submissionFaultPresentSubmitDetail},
        {L"NativePresentContextType", diagnostic->ContextType},
        {L"NativePresentFlags", diagnostic->PresentFlags},
        {L"NativePresentSubRectCount", diagnostic->SubRectCount},
        {L"NativePresentMultipassOffset", diagnostic->MultipassOffset},
        {L"NativePresentSourceFlags", diagnostic->SourceFlags},
        {L"NativePresentDestinationFlags", diagnostic->DestinationFlags},
        {L"NativePresentSourceHostState", diagnostic->SourceHostState},
        {L"NativePresentDestinationHostState", diagnostic->DestinationHostState},
        {L"NativePresentSourceResource2DState", diagnostic->SourceResource2DState},
        {L"NativePresentDestinationResource2DState", diagnostic->DestinationResource2DState},
        {L"NativePresentSourcePlacementState", diagnostic->SourcePlacementState},
        {L"NativePresentDestinationPlacementState", diagnostic->DestinationPlacementState},
        {L"NativePresentSourceFormat", diagnostic->SourceFormat},
        {L"NativePresentDestinationFormat", diagnostic->DestinationFormat},
        {L"NativePresentSourceWidth", diagnostic->SourceWidth},
        {L"NativePresentSourceHeight", diagnostic->SourceHeight},
        {L"NativePresentSourcePitch", diagnostic->SourcePitch},
        {L"NativePresentDestinationWidth", diagnostic->DestinationWidth},
        {L"NativePresentDestinationHeight", diagnostic->DestinationHeight},
        {L"NativePresentDestinationPitch", diagnostic->DestinationPitch},
        {L"NativePresentSourceAllocationListValue", diagnostic->SourceAllocationListValue},
        {L"NativePresentDestinationAllocationListValue", diagnostic->DestinationAllocationListValue},
        {L"NativePresentSourceResourceId", diagnostic->SourceResourceId},
        {L"NativePresentDestinationResourceId", diagnostic->DestinationResourceId},
        {L"NativePresentSourceRectLeft", diagnostic->SourceRectLeft},
        {L"NativePresentSourceRectTop", diagnostic->SourceRectTop},
        {L"NativePresentSourceRectRight", diagnostic->SourceRectRight},
        {L"NativePresentSourceRectBottom", diagnostic->SourceRectBottom},
        {L"NativePresentDestinationRectLeft", diagnostic->DestinationRectLeft},
        {L"NativePresentDestinationRectTop", diagnostic->DestinationRectTop},
        {L"NativePresentDestinationRectRight", diagnostic->DestinationRectRight},
        {L"NativePresentDestinationRectBottom", diagnostic->DestinationRectBottom},
    };
    // clang-format on

    DWORD emptyReason = 0;
    NTSTATUS invalidateStatus = WriteRegistryDWORD(deviceKey, L"NativePresentReason", &emptyReason);
    NTSTATUS writeStatus = invalidateStatus;
    for (UINT index = 0; NT_SUCCESS(writeStatus) && index < ARRAYSIZE(values); ++index)
    {
        DWORD value = values[index].Value;
        NTSTATUS currentStatus = WriteRegistryDWORD(deviceKey, values[index].Name, &value);
        if (!NT_SUCCESS(currentStatus) && NT_SUCCESS(writeStatus))
        {
            writeStatus = currentStatus;
        }
    }

    DWORD reasonValue = reason;
    NTSTATUS reasonWrite = NT_SUCCESS(writeStatus) ? WriteRegistryDWORD(deviceKey, L"NativePresentReason", &reasonValue)
                                                   : writeStatus;
    ZwClose(deviceKey);

    if (!NT_SUCCESS(writeStatus) || !NT_SUCCESS(reasonWrite))
    {
        InterlockedExchange(&m_NativePresentDiagnosticRecorded, 2);
        DbgPrintEx(DPFLTR_DEFAULT_ID,
                   DPFLTR_ERROR_LEVEL,
                   "viogpu Present diagnostic: write failed, reason=%u status=0x%08X writes=%08X/%08X/%08X\n",
                   reason,
                   statusValue,
                   invalidateStatus,
                   writeStatus,
                   reasonWrite);
        return;
    }

    InterlockedExchange(&m_NativePresentDiagnosticRecorded, 2);
    DbgPrintEx(DPFLTR_DEFAULT_ID,
               DPFLTR_INFO_LEVEL,
               "viogpu Present diagnostic: reason=%u status=0x%08X context=%u flags=0x%08X\n",
               reason,
               statusValue,
               diagnostic->ContextType,
               diagnostic->PresentFlags);
}

BOOLEAN VioGpuDod::ClaimNativePresentExecutionDiagnostic(void)
{
    PAGED_CODE();

    return InterlockedCompareExchange(&m_NativePresentExecutionDiagnosticRecorded, 1, 0) == 0;
}

VOID VioGpuDod::RecordNativePresentExecutionDiagnostic(_In_ const VIOGPU_NATIVE_PRESENT_EXECUTION_DIAGNOSTIC *diagnostic)
{
    PAGED_CODE();

    if (diagnostic == NULL || diagnostic->Stage == 0 || diagnostic->Stage == 0x0FFF ||
        InterlockedCompareExchange(&m_NativePresentExecutionDiagnosticRecorded, 1, 1) != 1)
    {
        return;
    }

    HANDLE deviceKey = NULL;
    NTSTATUS openStatus = IoOpenDeviceRegistryKey(m_pPhysicalDevice, PLUGPLAY_REGKEY_DRIVER, KEY_SET_VALUE, &deviceKey);
    if (!NT_SUCCESS(openStatus))
    {
        InterlockedExchange(&m_NativePresentExecutionDiagnosticRecorded, 2);
        DbgPrintEx(DPFLTR_DEFAULT_ID,
                   DPFLTR_ERROR_LEVEL,
                   "viogpu Present execution diagnostic: registry open failed, stage=%u status=0x%08X open=0x%08X\n",
                   diagnostic->Stage,
                   diagnostic->Status,
                   openStatus);
        return;
    }

    struct DIAGNOSTIC_VALUE
    {
        PCWSTR Name;
        DWORD Value;
    };
    // clang-format off
    const DIAGNOSTIC_VALUE values[] = {
        {L"NativeContextFailCallerRva",
         static_cast<DWORD>(InterlockedCompareExchange(&m_NativeContextFailCallerRva, 0, 0))},
        {L"NativePresentExecuteStatus", diagnostic->Status},
        {L"NativePresentExecuteDetail", diagnostic->Detail},
        {L"NativePresentExecuteResetProvenanceValid", 0},
        {L"NativePresentExecuteFenceId", diagnostic->FenceId},
        {L"NativePresentExecuteTransactionState", diagnostic->TransactionState},
        {L"NativePresentExecuteContextType", diagnostic->ContextType},
        {L"NativePresentExecuteSourceResourceId", diagnostic->SourceResourceId},
        {L"NativePresentExecuteDestinationResourceId", diagnostic->DestinationResourceId},
        {L"NativePresentExecuteSourcePlacementState", diagnostic->SourcePlacementState},
        {L"NativePresentExecuteDestinationPlacementState", diagnostic->DestinationPlacementState},
        {L"NativePresentExecuteSourceResource2DState", diagnostic->SourceResource2DState},
        {L"NativePresentExecuteDestinationResource2DState", diagnostic->DestinationResource2DState},
        {L"NativePresentExecuteSourcePlacementOffsetLow", diagnostic->SourcePlacementOffsetLow},
        {L"NativePresentExecuteSourcePlacementOffsetHigh", diagnostic->SourcePlacementOffsetHigh},
        {L"NativePresentExecuteDestinationPlacementOffsetLow", diagnostic->DestinationPlacementOffsetLow},
        {L"NativePresentExecuteDestinationPlacementOffsetHigh", diagnostic->DestinationPlacementOffsetHigh},
        {L"NativePresentExecuteTransactionSourcePlacementOffsetLow", diagnostic->TransactionSourcePlacementOffsetLow},
        {L"NativePresentExecuteTransactionSourcePlacementOffsetHigh", diagnostic->TransactionSourcePlacementOffsetHigh},
        {L"NativePresentExecuteTransactionDestinationPlacementOffsetLow", diagnostic->TransactionDestinationPlacementOffsetLow},
        {L"NativePresentExecuteTransactionDestinationPlacementOffsetHigh", diagnostic->TransactionDestinationPlacementOffsetHigh},
        {L"NativePresentExecuteSourceResetGenerationLow", diagnostic->SourceResetGenerationLow},
        {L"NativePresentExecuteSourceResetGenerationHigh", diagnostic->SourceResetGenerationHigh},
        {L"NativePresentExecuteDestinationResetGenerationLow", diagnostic->DestinationResetGenerationLow},
        {L"NativePresentExecuteDestinationResetGenerationHigh", diagnostic->DestinationResetGenerationHigh},
        {L"NativePresentExecuteTransactionDestinationResetGenerationLow", diagnostic->TransactionDestinationResetGenerationLow},
        {L"NativePresentExecuteTransactionDestinationResetGenerationHigh", diagnostic->TransactionDestinationResetGenerationHigh},
    };
    // clang-format on

    DWORD emptyStage = 0;
    NTSTATUS invalidateStatus = WriteRegistryDWORD(deviceKey, L"NativePresentExecuteStage", &emptyStage);
    NTSTATUS writeStatus = invalidateStatus;
    for (UINT index = 0; NT_SUCCESS(writeStatus) && index < ARRAYSIZE(values); ++index)
    {
        DWORD value = values[index].Value;
        NTSTATUS currentStatus = WriteRegistryDWORD(deviceKey, values[index].Name, &value);
        if (!NT_SUCCESS(currentStatus) && NT_SUCCESS(writeStatus))
        {
            writeStatus = currentStatus;
        }
    }

    DWORD stageValue = diagnostic->Stage;
    NTSTATUS stageWrite = NT_SUCCESS(writeStatus) ? WriteRegistryDWORD(deviceKey,
                                                                       L"NativePresentExecuteStage",
                                                                       &stageValue)
                                                  : writeStatus;
    ZwClose(deviceKey);

    if (!NT_SUCCESS(writeStatus) || !NT_SUCCESS(stageWrite))
    {
        InterlockedExchange(&m_NativePresentExecutionDiagnosticRecorded, 2);
        DbgPrintEx(DPFLTR_DEFAULT_ID,
                   DPFLTR_ERROR_LEVEL,
                   "viogpu Present execution diagnostic: write failed, stage=%u status=0x%08X "
                   "writes=%08X/%08X/%08X\n",
                   diagnostic->Stage,
                   diagnostic->Status,
                   invalidateStatus,
                   writeStatus,
                   stageWrite);
        return;
    }

    InterlockedExchange(&m_NativePresentExecutionDiagnosticRecorded, 2);
    DbgPrintEx(DPFLTR_DEFAULT_ID,
               DPFLTR_INFO_LEVEL,
               "viogpu Present execution diagnostic: stage=%u status=0x%08X detail=0x%08X fence=%u\n",
               diagnostic->Stage,
               diagnostic->Status,
               diagnostic->Detail,
               diagnostic->FenceId);
}

VOID VioGpuDod::RecordNativePresentExecutionResetProvenance(void)
{
    PAGED_CODE();

    if (InterlockedCompareExchange(&m_NativePresentExecutionDiagnosticRecorded, 2, 2) != 2)
    {
        return;
    }

    HANDLE deviceKey = NULL;
    NTSTATUS openStatus = IoOpenDeviceRegistryKey(m_pPhysicalDevice, PLUGPLAY_REGKEY_DRIVER, KEY_SET_VALUE, &deviceKey);
    if (!NT_SUCCESS(openStatus))
    {
        DbgPrintEx(DPFLTR_DEFAULT_ID,
                   DPFLTR_ERROR_LEVEL,
                   "viogpu Present execution reset provenance: registry open failed, status=0x%08X\n",
                   openStatus);
        return;
    }

    DWORD unavailable = 0;
    DWORD hardwareResetState = static_cast<DWORD>(QueryHardwareResetState());
    DWORD hardwareResetCallerRva = static_cast<DWORD>(InterlockedCompareExchange(&m_HardwareResetCallerRva, 0, 0));
    DWORD available = 1;
    NTSTATUS invalidateStatus = WriteRegistryDWORD(deviceKey,
                                                   L"NativePresentExecuteResetProvenanceValid",
                                                   &unavailable);
    NTSTATUS stateWrite = NT_SUCCESS(invalidateStatus) ? WriteRegistryDWORD(deviceKey,
                                                                            L"NativePresentExecuteHardwareResetState",
                                                                            &hardwareResetState)
                                                       : invalidateStatus;
    NTSTATUS callerWrite = NT_SUCCESS(stateWrite) ? WriteRegistryDWORD(deviceKey,
                                                                       L"NativePresentExecuteHardwareResetCallerRva",
                                                                       &hardwareResetCallerRva)
                                                  : stateWrite;
    NTSTATUS commitWrite = NT_SUCCESS(callerWrite) ? WriteRegistryDWORD(deviceKey,
                                                                        L"NativePresentExecuteResetProvenanceValid",
                                                                        &available)
                                                   : callerWrite;
    ZwClose(deviceKey);

    if (!NT_SUCCESS(invalidateStatus) || !NT_SUCCESS(stateWrite) || !NT_SUCCESS(callerWrite) ||
        !NT_SUCCESS(commitWrite))
    {
        DbgPrintEx(DPFLTR_DEFAULT_ID,
                   DPFLTR_ERROR_LEVEL,
                   "viogpu Present execution reset provenance: write failed, writes=%08X/%08X/%08X/%08X\n",
                   invalidateStatus,
                   stateWrite,
                   callerWrite,
                   commitWrite);
    }
}

VOID VioGpuDod::RecordNativePresentCopyProbe(_In_ const VIOGPU_NATIVE_PRESENT_COPY_PROBE *probe)
{
    PAGED_CODE();

    if (probe == NULL || probe->SampleCount == 0 || probe->HostPresentCount == 0)
    {
        return;
    }

    LONG desiredState = probe->SourceRgbNonzero == 0 ? 1 : 2;
    LONG previousState = InterlockedCompareExchange(&m_NativePresentCopyProbeState, desiredState, 0);
    if (previousState != 0 && !(desiredState == 2 && previousState == 1 &&
                                InterlockedCompareExchange(&m_NativePresentCopyProbeState, desiredState, 1) == 1))
    {
        return;
    }

    HANDLE deviceKey = NULL;
    NTSTATUS openStatus = IoOpenDeviceRegistryKey(m_pPhysicalDevice, PLUGPLAY_REGKEY_DRIVER, KEY_SET_VALUE, &deviceKey);
    if (!NT_SUCCESS(openStatus))
    {
        InterlockedExchange(&m_NativePresentCopyProbeState, 3);
        return;
    }

    struct PROBE_VALUE
    {
        PCWSTR Name;
        DWORD Value;
    };
    DWORD sequence = static_cast<DWORD>(InterlockedIncrement(&m_NativePresentCopyProbeSequence));
    // clang-format off
    const PROBE_VALUE values[] = {
        {L"NativePresentCopyProbeFenceId", probe->FenceId},
        {L"NativePresentCopyProbeSampleCount", probe->SampleCount},
        {L"NativePresentCopyProbeSourceRgbNonzero", probe->SourceRgbNonzero},
        {L"NativePresentCopyProbeDestinationRgbNonzero", probe->DestinationRgbNonzero},
        {L"NativePresentCopyProbeSourceHash", probe->SourceHash},
        {L"NativePresentCopyProbeDestinationHash", probe->DestinationHash},
        {L"NativePresentCopyProbeSourceFirstPixel", probe->SourceFirstPixel},
        {L"NativePresentCopyProbeDestinationFirstPixel", probe->DestinationFirstPixel},
        {L"NativePresentCopyProbeSourceResourceId", probe->SourceResourceId},
        {L"NativePresentCopyProbeDestinationResourceId", probe->DestinationResourceId},
        {L"NativePresentCopyProbeRectCount", probe->RectCount},
        {L"NativePresentCopyProbeHostPresentCount", probe->HostPresentCount},
        {L"NativePresentCopyProbeHostPresentResult", probe->HostPresentResult},
        {L"NativePresentCopyProbeState", static_cast<DWORD>(desiredState)},
    };
    // clang-format on

    DWORD invalidSequence = 0;
    NTSTATUS writeStatus = WriteRegistryDWORD(deviceKey, L"NativePresentCopyProbeSequence", &invalidSequence);
    for (UINT index = 0; NT_SUCCESS(writeStatus) && index < ARRAYSIZE(values); ++index)
    {
        DWORD value = values[index].Value;
        writeStatus = WriteRegistryDWORD(deviceKey, values[index].Name, &value);
    }
    if (NT_SUCCESS(writeStatus))
    {
        writeStatus = WriteRegistryDWORD(deviceKey, L"NativePresentCopyProbeSequence", &sequence);
    }
    ZwClose(deviceKey);

    if (!NT_SUCCESS(writeStatus))
    {
        InterlockedExchange(&m_NativePresentCopyProbeState, 3);
    }
}
#endif

NTSTATUS VioGpuDod::ReadRegistryDWORD(_In_ HANDLE DevInstRegKeyHandle,
                                      _In_ PCWSTR pszwValueName,
                                      _Inout_ PDWORD pdwValue)
{
    PAGED_CODE();

    NTSTATUS Status = STATUS_SUCCESS;
    UNICODE_STRING UnicodeStrValueName;
    ULONG ulRes;
    UCHAR Buf[sizeof(KEY_VALUE_PARTIAL_INFORMATION) + sizeof(DWORD)];
    DbgPrint(TRACE_LEVEL_VERBOSE, ("---> %s\n", __FUNCTION__));

    RtlInitUnicodeString(&UnicodeStrValueName, pszwValueName);

    Status = ZwQueryValueKey(DevInstRegKeyHandle,
                             &UnicodeStrValueName,
                             KeyValuePartialInformation,
                             Buf,
                             sizeof(Buf),
                             &ulRes);

    if (Status == STATUS_SUCCESS)
    {
        if (((PKEY_VALUE_PARTIAL_INFORMATION)Buf)->Type == REG_DWORD &&
            (((PKEY_VALUE_PARTIAL_INFORMATION)Buf)->DataLength == sizeof(DWORD)))
        {
            *pdwValue = *((PDWORD) & (((PKEY_VALUE_PARTIAL_INFORMATION)Buf)->Data));
        }
        else
        {
            Status = STATUS_INVALID_PARAMETER;
            VioGpuDbgBreak();
        }
    }

    if (!NT_SUCCESS(Status))
    {
        DbgPrint(TRACE_LEVEL_ERROR, ("ZwQueryValueKey failed with Status: 0x%X\n", Status));
    }

    DbgPrint(TRACE_LEVEL_VERBOSE, ("<--- %s\n", __FUNCTION__));
    return Status;
}

NTSTATUS VioGpuDod::SetRegisterInfo(_In_ ULONG Id, _In_ DWORD MemSize)
{
    PAGED_CODE();

    NTSTATUS Status = STATUS_SUCCESS;
    DbgPrint(TRACE_LEVEL_VERBOSE, ("---> %s\n", __FUNCTION__));

    PCSTR StrHWInfoChipType = "QEMU VIRTIO GPU";
    PCSTR StrHWInfoDacType = "VIRTIO GPU";
    PCSTR StrHWInfoAdapterString = "VIRTIO GPU";
    PCSTR StrHWInfoBiosString = "SEABIOS VIRTIO GPU";

    HANDLE DevInstRegKeyHandle;
    Status = IoOpenDeviceRegistryKey(m_pPhysicalDevice, PLUGPLAY_REGKEY_DRIVER, KEY_SET_VALUE, &DevInstRegKeyHandle);
    if (!NT_SUCCESS(Status))
    {
        DbgPrint(TRACE_LEVEL_ERROR,
                 ("IoOpenDeviceRegistryKey failed for PDO: 0x%p, Status: 0x%X", m_pPhysicalDevice, Status));
        return Status;
    }

    do
    {
        Status = WriteRegistryString(DevInstRegKeyHandle, L"HardwareInformation.ChipType", StrHWInfoChipType);
        if (!NT_SUCCESS(Status))
        {
            DbgPrint(TRACE_LEVEL_ERROR, ("WriteRegistryString failed for ChipType with Status: 0x%X", Status));
            break;
        }

        Status = WriteRegistryString(DevInstRegKeyHandle, L"HardwareInformation.DacType", StrHWInfoDacType);
        if (!NT_SUCCESS(Status))
        {
            DbgPrint(TRACE_LEVEL_ERROR, ("WriteRegistryString failed DacType with Status: 0x%X", Status));
            break;
        }

        Status = WriteRegistryString(DevInstRegKeyHandle, L"HardwareInformation.AdapterString", StrHWInfoAdapterString);
        if (!NT_SUCCESS(Status))
        {
            DbgPrint(TRACE_LEVEL_ERROR, ("WriteRegistryString failed for AdapterString with Status: 0x%X", Status));
            break;
        }

        Status = WriteRegistryString(DevInstRegKeyHandle, L"HardwareInformation.BiosString", StrHWInfoBiosString);
        if (!NT_SUCCESS(Status))
        {
            DbgPrint(TRACE_LEVEL_ERROR, ("WriteRegistryString failed for BiosString with Status: 0x%X", Status));
            break;
        }

        DWORD MemorySize = MemSize;
        Status = WriteRegistryDWORD(DevInstRegKeyHandle, L"HardwareInformation.MemorySize", &MemorySize);
        if (!NT_SUCCESS(Status))
        {
            DbgPrint(TRACE_LEVEL_ERROR, ("WriteRegistryDWORD failed for MemorySize with Status: 0x%X", Status));
            break;
        }

        DWORD DeviceId = Id;
        Status = WriteRegistryDWORD(DevInstRegKeyHandle, L"VioGpuAdapterID", &DeviceId);
        if (!NT_SUCCESS(Status))
        {
            DbgPrint(TRACE_LEVEL_ERROR, ("WriteRegistryDWORD failed for VioGpuAdapterID with Status: 0x%X", Status));
        }
    } while (0);

    ZwClose(DevInstRegKeyHandle);

    DbgPrint(TRACE_LEVEL_VERBOSE, ("<--- %s\n", __FUNCTION__));
    return Status;
}

NTSTATUS VioGpuDod::SetRegisterConfigInfo()
{
    PAGED_CODE();

    NTSTATUS Status = STATUS_SUCCESS;
    DWORD value = 0;
    DbgPrint(TRACE_LEVEL_VERBOSE, ("---> %s\n", __FUNCTION__));

    HANDLE DevInstRegKeyHandle;
    Status = IoOpenDeviceRegistryKey(m_pPhysicalDevice, PLUGPLAY_REGKEY_DRIVER, KEY_SET_VALUE, &DevInstRegKeyHandle);
    if (!NT_SUCCESS(Status))
    {
        DbgPrint(TRACE_LEVEL_ERROR,
                 ("IoOpenDeviceRegistryKey failed for PDO: 0x%p, Status: 0x%X", m_pPhysicalDevice, Status));
        return Status;
    }

    do
    {
        if (IsPersistentDispMode0Set())
        {
            value = GetPersistentDispMode0Width();
            Status = WriteRegistryDWORD(DevInstRegKeyHandle, L"PersistentDispMode0Width", &value);
            if (!NT_SUCCESS(Status))
            {
                DbgPrint(TRACE_LEVEL_ERROR,
                         ("WriteRegistryDWORD failed for PersistentDispMode0Width with Status: 0x%X", Status));
                break;
            }

            value = GetPersistentDispMode0Height();
            Status = WriteRegistryDWORD(DevInstRegKeyHandle, L"PersistentDispMode0Height", &value);
            if (!NT_SUCCESS(Status))
            {
                DbgPrint(TRACE_LEVEL_ERROR,
                         ("WriteRegistryDWORD failed for PersistentDispMode0Height with Status: 0x%X", Status));
                break;
            }
        }
    } while (0);

    ZwClose(DevInstRegKeyHandle);

    DbgPrint(TRACE_LEVEL_VERBOSE, ("<--- %s\n", __FUNCTION__));
    return Status;
}

NTSTATUS VioGpuDod::GetRegisterInfo(void)
{
    PAGED_CODE();

    NTSTATUS Status = STATUS_SUCCESS;
    NTSTATUS StatusOptional = STATUS_SUCCESS;
    DbgPrint(TRACE_LEVEL_VERBOSE, ("---> %s\n", __FUNCTION__));
    HANDLE DevInstRegKeyHandle;
    Status = IoOpenDeviceRegistryKey(m_pPhysicalDevice, PLUGPLAY_REGKEY_DRIVER, KEY_READ, &DevInstRegKeyHandle);
    if (!NT_SUCCESS(Status))
    {
        DbgPrint(TRACE_LEVEL_ERROR,
                 ("IoOpenDeviceRegistryKey failed for PDO: 0x%p, Status: 0x%X", m_pPhysicalDevice, Status));
        return Status;
    }

    DWORD value = 0;
    Status = ReadRegistryDWORD(DevInstRegKeyHandle, L"HWCursor", &value);
    if (NT_SUCCESS(Status))
    {
        SetPointerEnabled(!!value);
    }

    value = 0;
    Status = ReadRegistryDWORD(DevInstRegKeyHandle, L"FlexResolution", &value);
    if (NT_SUCCESS(Status))
    {
        SetFlexResolution(!!value);
    }

    value = 0;
    Status = ReadRegistryDWORD(DevInstRegKeyHandle, L"UsePhysicalMemory", &value);
    if (NT_SUCCESS(Status))
    {
        SetUsePhysicalMemory(!!value);
    }

    value = 0;
    Status = ReadRegistryDWORD(DevInstRegKeyHandle, L"UsePresentProgress", &value);
    if (NT_SUCCESS(Status))
    {
        SetUsePresentProgress(!!value);
    }

#if defined(VIOGPU_NATIVE_CONTEXT)
    value = 1;
    StatusOptional = ReadRegistryDWORD(DevInstRegKeyHandle, L"RenderOnly", &value);
    SetRenderOnly(VioGpuWddmIsRenderOnlyRegistration() || !NT_SUCCESS(StatusOptional) || !!value);
    /* Activate only with the matched host guest-backing implementation. */
    value = 0;
    StatusOptional = ReadRegistryDWORD(DevInstRegKeyHandle, L"GuestBlobScanout", &value);
    m_Flags.GuestBlobScanout = NT_SUCCESS(StatusOptional) && value == 1 && !IsRenderOnly();
    StatusOptional = ReadRegistryDWORD(DevInstRegKeyHandle, L"ZeroCopyScanout", &value);
    m_Flags.ZeroCopyScanout = NT_SUCCESS(StatusOptional) && value == 1 && !IsRenderOnly();
    value = 0;
    StatusOptional = ReadRegistryDWORD(DevInstRegKeyHandle, L"NativeAhbScanout", &value);
    m_Flags.NativeAhbScanout = NT_SUCCESS(StatusOptional) && value == 1 && !IsRenderOnly();
    value = 0;
    StatusOptional = ReadRegistryDWORD(DevInstRegKeyHandle, L"NativeScanoutGeometryDiagnostic", &value);
    m_Flags.NativeScanoutGeometryDiagnostic =
        NT_SUCCESS(StatusOptional) && value == 1 && IsNativeAhbScanoutEnabled();
    /* A render-only adapter owns no VidPn target, so it must never service the
     * pointer DDIs.  SetPointerShape() reaches UpdateCursor() -> CreateCursor(),
     * which builds a cursor resource against CURRENT_MODE and shares
     * ColorFormat() with CreateFrameBufferObj() - display code that assumes a
     * scanout this adapter does not own.  A 0xD1 was taken with RenderOnly=1 at
     * an instruction inside ColorFormat(), whose only two callers are those
     * functions.  HWCursor is parsed earlier in this routine, so clear the
     * capability here, after RenderOnly is known, or the registry value would
     * re-enable a cursor on an adapter that cannot present one. */
    if (IsRenderOnly())
    {
        SetPointerEnabled(FALSE);
    }
#endif

    // The following keys are optional and no need to report error if them are missing
    value = 0;
    StatusOptional = ReadRegistryDWORD(DevInstRegKeyHandle, L"PersistentDispMode0Width", &value);
    if (NT_SUCCESS(StatusOptional))
    {
        SetPersistentDispMode0Width((USHORT)value);
    }

    value = 0;
    StatusOptional = ReadRegistryDWORD(DevInstRegKeyHandle, L"PersistentDispMode0Height", &value);
    if (NT_SUCCESS(StatusOptional))
    {
        SetPersistentDispMode0Height((USHORT)value);
    }

    ZwClose(DevInstRegKeyHandle);
    DbgPrint(TRACE_LEVEL_VERBOSE, ("<--- %s\n", __FUNCTION__));
    return Status;
}

VioGpuAdapter::VioGpuAdapter(_In_ VioGpuDod *pVioGpuDod)
{
    PAGED_CODE();
    RtlZeroMemory(&m_VioDev, sizeof(m_VioDev));
    m_pVioGpuDod = pVioGpuDod;
    m_CurrentModeIndex = 0;
    m_CustomModeIndex = 0;
    RtlZeroMemory(m_EDIDs, sizeof(m_EDIDs));
    m_bEDID = FALSE;
#if (DXGKDDI_INTERFACE_VERSION >= DXGKDDI_INTERFACE_VERSION_WDDM2_3)
#if defined(VIOGPU_CANONICAL_FP16_SCANOUT)
    RtlZeroMemory(m_HdrEdid, sizeof(m_HdrEdid));
    m_HdrEdidValid = FALSE;
#endif
#endif
    m_ModeInfo = NULL;
    m_ModeCount = 0;
    m_Id = g_InstanceId++;
    m_pFrameBuf = NULL;
    m_FrameBufWidth = 0;
    m_FrameBufHeight = 0;
#if defined(VIOGPU_NATIVE_CONTEXT)
    m_FrameBufferOwner = NULL;
    m_RetiredFrameBuffers = NULL;
#endif
    m_PublishedScanoutResourceId = 0;
    m_ActiveScanoutResourceId = 0;
    m_ExplicitPresentResourceId = 0;
    m_ActiveScanoutWidth = 0;
    m_ActiveScanoutHeight = 0;
    KeInitializeSpinLock(&m_ActiveScanoutLock);
    m_ActiveScanoutGuestBlob = FALSE;
    m_ActiveScanoutNative = FALSE;
    m_ActiveScanoutNativeAhb = FALSE;
    m_NativeAhbRefreshRequested = 0;
    m_ScanoutRefreshRequested = 0;
    m_pCursorBuf = NULL;
    m_CursorPositionSent = FALSE;
    m_CursorHidden = FALSE;
    m_CursorLastX = 0;
    m_CursorLastY = 0;
    m_CursorHotX = 0;
    m_CursorHotY = 0;
    m_PendingWorks = 0;
    m_DisplayIsrTicks = 0;
    m_bStopWorkThread = FALSE;
    m_pWorkThread = NULL;
    m_ResolutionEvent = NULL;
    m_ResolutionEventHandle = NULL;
    m_u64HostFeatures = 0;
    m_u64GuestFeatures = 0;
    m_u32NumCapsets = 0;
    m_u32NumScanouts = 0;
    KeInitializeSpinLock(&m_NativeContextReadinessLock);
    RtlZeroMemory(&m_NativeContextReadiness, sizeof(m_NativeContextReadiness));
    KeInitializeMutex(&m_NativeContextLifecycleMutex, 0);
    InitializeListHead(&m_NativeContextRegistry);
    ExInitializeRundownProtection(&m_NativeContextReferences);
    m_NextNativeContextId = 1;
#if defined(VIOGPU_NATIVE_CONTEXT)
    m_NextNativeResourceId = VIOGPU_NATIVE_RESOURCE_ID_START;
    KeInitializeMutex(&m_2DScanoutMutex, 0);
    KeInitializeMutex(&m_NativeScanoutModeMutex, 0);
    RtlZeroMemory(&m_NativeScanoutCandidate, sizeof(m_NativeScanoutCandidate));
    RtlZeroMemory(&m_NativeScanoutCommitted, sizeof(m_NativeScanoutCommitted));
    m_NativeScanoutReservedHostReset = 0;
    m_NativeScanoutReservedMode = 0;
    RtlZeroMemory(&m_NativeScanoutObservedProfile, sizeof(m_NativeScanoutObservedProfile));
    m_NativeScanoutObservedHostReset = 0;
    m_NativeScanoutObservedLocalReset = 0;
    m_NativeScanoutObservation = 0;
    m_NativeScanoutObservationValid = FALSE;
    m_NativeScanoutReconcilePending = FALSE;
    m_2DResourceIdsInitialized = FALSE;
    m_2DScanoutResourceId = 0;
    m_2DScanoutUnknown = FALSE;
    m_2DScanoutResetGeneration = 0;
    m_2DRetiredResetGeneration = 0;
    KeInitializeSpinLock(&m_NativeSubmitRundownLock);
    ExInitializeRundownProtection(&m_NativeSubmitRundown);
    m_NativeSubmitClosing = FALSE;
    m_NativeSubmitRundownCompleted = FALSE;
#endif
    m_NativeContextState = VioGpuNativeContextOffline;
    m_NativeContextGeneration = 0;
    /* The reset generation is a validity token, not a failure count: zero means
     * "no valid generation", and every 2D submission path plus
     * CompleteNativeContextInitialization refuses while it reads zero.  The only
     * writers that advance it are the failure paths, so starting at zero meant a
     * clean adapter could never declare the Native Context ready and could never
     * submit SET_SCANOUT, RESOURCE_CREATE_2D or TRANSFER/FLUSH - the 2D path only
     * came alive after something had already failed once.  Start at the first
     * valid generation so a healthy adapter is usable, and let the failure paths
     * advance it from there as they already do. */
    m_NativeContextResetGeneration = 1;
    m_NativeReadinessFailMask = 0;
    m_NativeReadinessObservedState = 0;
    m_InterruptDispatchEnabled = FALSE;
    m_bVirtioInitialized = FALSE;
    m_bQueuesInitialized = FALSE;
    m_WorkThreadHandle = NULL;

    KeInitializeEvent(&m_ConfigUpdateEvent, SynchronizationEvent, FALSE);
}

VioGpuAdapter::~VioGpuAdapter(void)
{
    PAGED_CODE();
    DbgPrint(TRACE_LEVEL_FATAL, ("---> %s 0x%p\n", __FUNCTION__, this));
    LONG state = InterlockedCompareExchange(&m_NativeContextState,
                                            VioGpuNativeContextOffline,
                                            VioGpuNativeContextOffline);
    if (state != VioGpuNativeContextOffline || !IsListEmpty(&m_NativeContextRegistry) || m_bVirtioInitialized ||
        m_bQueuesInitialized || m_pWorkThread != NULL || m_WorkThreadHandle != NULL || m_GpuBuf.HasAllocationOwner() ||
        m_FrameSegment.GetSize() != 0 || m_CursorSegment.GetSize() != 0)
    {
        NTSTATUS status = StopNativeContextTransport();
        if (!NT_SUCCESS(status))
        {
            DbgPrintEx(DPFLTR_DEFAULT_ID,
                       DPFLTR_ERROR_LEVEL,
                       "viogpu adapter destructor: StopNativeContextTransport failed, status=0x%08X\n",
                       status);
        }
        NT_ASSERT(NT_SUCCESS(status));
    }
    NT_ASSERT(InterlockedCompareExchange(&m_NativeContextState,
                                         VioGpuNativeContextOffline,
                                         VioGpuNativeContextOffline) == VioGpuNativeContextOffline);
    NT_ASSERT(IsListEmpty(&m_NativeContextRegistry));
    NT_ASSERT(!m_bVirtioInitialized && !m_bQueuesInitialized);
    NT_ASSERT(m_pWorkThread == NULL && m_WorkThreadHandle == NULL);
    NT_ASSERT(!m_GpuBuf.HasAllocationOwner());
    NT_ASSERT(m_FrameSegment.GetSize() == 0 && m_CursorSegment.GetSize() == 0);
    ExWaitForRundownProtectionRelease(&m_NativeContextReferences);
    ExRundownCompleted(&m_NativeContextReferences);
    CloseResolutionEvent();
    delete[] m_ModeInfo;
    m_ModeInfo = NULL;
    m_CurrentModeIndex = 0;
    m_ModeCount = 0;
    m_Id = 0;
    DbgPrint(TRACE_LEVEL_FATAL, ("<--- %s\n", __FUNCTION__));
}

#if (DXGKDDI_INTERFACE_VERSION >= DXGKDDI_INTERFACE_VERSION_WDDM2_3)
NTSTATUS VioGpuAdapter::ResumeFrameBuffer(CURRENT_MODE *pCurrentMode)
{
    PAGED_CODE();
    // The caller holds ColorStateOperation. Rebind the driver-owned fallback
    // primary after a target power-up even when the VidPn is unmodified.
    if (m_pFrameBuf == NULL || !pCurrentMode->Flags.FrameBufferIsActive ||
        m_FrameBufWidth != pCurrentMode->DispInfo.Width || m_FrameBufHeight != pCurrentMode->DispInfo.Height)
    {
        return STATUS_DEVICE_NOT_READY;
    }
    const UINT resource = m_pFrameBuf->GetId();
    VIOGPU_HOST_CONTEXT_RESULT result = VioGpuHostContextConfirmed;
    UINT wireFormat = 0;
    UINT wireEncoding = 0;
    if (VioGpuSourceColorTag(pCurrentMode->DispInfo.ColorFormat, &wireFormat, &wireEncoding))
    {
        VIOGPU_DISPLAY_COLOR_RESPONSE caps = {};
        // Both ten-bit PQ and canonical scRGB leave the Host as BT.2020 PQ, so
        // both wait on the same admitted output.
        if (!m_pVioGpuDod->QueryDisplayColor(&caps) || !(caps.usable_hdr_types & VIOGPU_DISPLAY_COLOR_PQ))
        {
            return STATUS_DEVICE_NOT_READY;
        }
        VIOGPU_SET_RESOURCE_COLOR color = {};
        color.resource_id = resource;
        color.format = wireFormat;
        color.encoding = wireEncoding;
        color.generation = caps.generation;
        result = m_CtrlQueue.SetResourceColor(&color);
    }
    if (result == VioGpuHostContextConfirmed)
    {
        result = m_CtrlQueue.TransferToHost2DSynchronous(resource, 0, m_FrameBufWidth, m_FrameBufHeight, 0, 0);
    }
    if (result == VioGpuHostContextConfirmed)
    {
        result = m_CtrlQueue.FlushResourceSynchronous(resource, m_FrameBufWidth, m_FrameBufHeight, 0, 0);
    }
    UINT previousResource = 0;
    if (result == VioGpuHostContextConfirmed)
        result = Set2DScanout(0, resource, m_FrameBufWidth, m_FrameBufHeight, &previousResource);
    if (result == VioGpuHostContextUnknown)
    {
        m_pVioGpuDod->RequestHardwareResetAtAnyIrql();
    }
    return result == VioGpuHostContextConfirmed ? STATUS_SUCCESS : STATUS_DEVICE_NOT_READY;
}
#endif

#if defined(VIOGPU_NATIVE_CONTEXT)
BOOLEAN VioGpuAdapter::ReleaseFrameBufferOwner(VIOGPU_NATIVE_FRAMEBUFFER *owner)
{
    PAGED_CODE();
    if (owner == NULL)
        return TRUE;
    const UINT resource = owner->Object == NULL ? 0 : owner->Object->GetId();
    if (resource != 0)
    {
        BOOLEAN released = FALSE;
        if (Destroy2DResource(resource, &owner->State, &owner->ResetGeneration, &released, TRUE) !=
                VioGpuHostContextConfirmed || !released)
            return FALSE;
        Release2DResourceId(resource);
    }
    delete owner->Object;
    delete owner;
    return TRUE;
}

VOID VioGpuAdapter::RetireFrameBufferMode(VIOGPU_NATIVE_FRAMEBUFFER *owner)
{
    PAGED_CODE();
    if (owner != NULL && !ReleaseFrameBufferOwner(owner))
    {
        owner->Next = m_RetiredFrameBuffers;
        m_RetiredFrameBuffers = owner;
    }
}

BOOLEAN VioGpuAdapter::CollectRetiredFrameBuffers()
{
    PAGED_CODE();
    auto link = &m_RetiredFrameBuffers;
    while (*link != NULL)
    {
        auto owner = *link;
        auto next = owner->Next;
        if (ReleaseFrameBufferOwner(owner))
            *link = next;
        else
            link = &owner->Next;
    }
    return m_RetiredFrameBuffers == NULL;
}

NTSTATUS VioGpuAdapter::PrepareFrameBufferMode(ULONG Mode, const CURRENT_MODE *candidate,
                                               VIOGPU_NATIVE_FRAMEBUFFER **prepared)
{
    PAGED_CODE();
    if (prepared == NULL)
        return STATUS_INVALID_PARAMETER;
    *prepared = NULL;
    if (candidate == NULL || KeGetCurrentIrql() != PASSIVE_LEVEL ||
        m_pVioGpuDod->IsHardwareResetRequested() || !CollectRetiredFrameBuffers())
        return STATUS_DEVICE_NOT_READY;
    PVIDEO_MODE_INFORMATION mode = NULL;
    for (ULONG i = 0; i < GetModeCount(); ++i)
    {
        if (m_ModeInfo[i].ModeIndex == Mode)
        {
            mode = &m_ModeInfo[i];
            break;
        }
    }
    if (mode == NULL || mode->VisScreenWidth == 0 || mode->VisScreenHeight == 0 || mode->ScreenStride == 0 ||
        mode->ScreenStride > MAXUINT / mode->VisScreenHeight ||
        mode->VisScreenWidth != candidate->DispInfo.Width || mode->VisScreenHeight != candidate->DispInfo.Height)
        return STATUS_INVALID_PARAMETER;
    const UINT format = ColorFormat(candidate->DispInfo.ColorFormat);
    const UINT bytes = mode->ScreenStride * mode->VisScreenHeight;
    if (format == 0 || bytes > MAXUINT - (PAGE_SIZE - 1))
        return STATUS_INVALID_PARAMETER;
    auto owner = new (NonPagedPoolNx) VIOGPU_NATIVE_FRAMEBUFFER;
    if (owner == NULL)
        return STATUS_NO_MEMORY;
    RtlZeroMemory(owner, sizeof(*owner));
    owner->Width = mode->VisScreenWidth;
    owner->Height = mode->VisScreenHeight;
    owner->Object = new (NonPagedPoolNx) VioGpuObj();
    if (owner->Object == NULL || !owner->Object->Init(bytes, &m_FrameSegment))
    {
        RetireFrameBufferMode(owner);
        return STATUS_NO_MEMORY;
    }
    const auto sgl = owner->Object->GetSGList();
    if (sgl == NULL || sgl->NumberOfElements == 0 ||
        sgl->NumberOfElements > VIOGPU_MAX_BACKING_ENTRIES)
    {
        RetireFrameBufferMode(owner);
        return STATUS_INVALID_PARAMETER;
    }
    auto entries = static_cast<PGPU_MEM_ENTRY>(m_GpuBuf.AllocateMemory(
        static_cast<SIZE_T>(sgl->NumberOfElements) * sizeof(GPU_MEM_ENTRY)));
    if (entries == NULL)
    {
        RetireFrameBufferMode(owner);
        return STATUS_NO_MEMORY;
    }
    for (UINT i = 0; i < sgl->NumberOfElements; ++i)
    {
        entries[i].addr = sgl->Elements[i].Address.QuadPart;
        entries[i].length = sgl->Elements[i].Length;
        entries[i].padding = 0;
    }
    const UINT resource = Allocate2DResourceId();
    owner->Object->SetId(resource);
    auto result = resource == 0 ? VioGpuHostContextNotSubmitted :
        Create2DResourceBacking(resource, format, owner->Width, owner->Height, owner->Object->GetSize(),
                                entries, sgl->NumberOfElements, &owner->State, &owner->ResetGeneration);
    m_GpuBuf.FreeMemory(entries); // The synchronous queue owns its copied descriptor storage.
#if (DXGKDDI_INTERFACE_VERSION >= DXGKDDI_INTERFACE_VERSION_WDDM2_3)
    UINT wireFormat = 0;
    UINT wireEncoding = 0;
    if (result == VioGpuHostContextConfirmed &&
        VioGpuSourceColorTag(candidate->DispInfo.ColorFormat, &wireFormat, &wireEncoding))
    {
        VIOGPU_DISPLAY_COLOR_RESPONSE caps = {};
        VIOGPU_SET_RESOURCE_COLOR color = {};
        color.resource_id = resource;
        color.format = wireFormat;
        color.encoding = wireEncoding;
        if (!m_pVioGpuDod->QueryDisplayColor(&caps) || !(caps.usable_hdr_types & VIOGPU_DISPLAY_COLOR_PQ))
            result = VioGpuHostContextNotSubmitted;
        else
        {
            color.generation = caps.generation;
            result = m_CtrlQueue.SetResourceColor(&color);
        }
    }
#endif
    /* No SET_SCANOUT or publication before every fallible preparation succeeds.
     * Old and new objects refer to the persistent framebuffer segment; it is
     * never freed while either host resource may still own a reference. */
    if (result == VioGpuHostContextConfirmed)
        result = m_CtrlQueue.TransferToHost2DSynchronous(resource, 0, owner->Width, owner->Height, 0, 0);
    if (result == VioGpuHostContextConfirmed)
        result = m_CtrlQueue.FlushResourceSynchronous(resource, owner->Width, owner->Height, 0, 0);
    if (result != VioGpuHostContextConfirmed)
    {
        if (result == VioGpuHostContextUnknown)
            m_pVioGpuDod->RequestHardwareResetAtAnyIrql();
        RetireFrameBufferMode(owner);
        return STATUS_DEVICE_NOT_READY;
    }
    *prepared = owner;
    return STATUS_SUCCESS;
}

NTSTATUS VioGpuAdapter::CommitFrameBufferMode(VIOGPU_NATIVE_FRAMEBUFFER *prepared, CURRENT_MODE *candidate)
{
    PAGED_CODE();
    if (prepared == NULL || candidate == NULL || prepared->Object == NULL ||
        prepared->State != VioGpu2DResourceBackingAttached ||
        prepared->Width != candidate->DispInfo.Width || prepared->Height != candidate->DispInfo.Height ||
        prepared->ResetGeneration == 0 || m_pVioGpuDod->IsHardwareResetRequested() ||
        prepared->ResetGeneration != static_cast<ULONGLONG>(InterlockedCompareExchange64(
            &m_NativeContextResetGeneration, 0, 0)))
        return STATUS_DEVICE_NOT_READY;
    UINT previous = 0;
    if (Set2DScanout(0, prepared->Object->GetId(), prepared->Width, prepared->Height, &previous) !=
        VioGpuHostContextConfirmed)
        return STATUS_DEVICE_NOT_READY;
    if (m_pVioGpuDod->IsHardwareResetRequested() ||
        prepared->ResetGeneration != static_cast<ULONGLONG>(InterlockedCompareExchange64(
            &m_NativeContextResetGeneration, 0, 0)))
    {
        m_pVioGpuDod->RequestHardwareResetAtAnyIrql();
        return STATUS_DEVICE_NOT_READY;
    }
    auto old = m_FrameBufferOwner;
    m_FrameBufferOwner = prepared;
    m_pFrameBuf = prepared->Object;
    m_FrameBufWidth = prepared->Width;
    m_FrameBufHeight = prepared->Height;
    candidate->FrameBuffer = prepared->Object->GetVirtualAddress();
    candidate->Flags.FrameBufferIsActive = TRUE;
    RetireFrameBufferMode(old);
    return STATUS_SUCCESS;
}
#endif

NTSTATUS VioGpuAdapter::SetCurrentMode(ULONG Mode, CURRENT_MODE *pCurrentMode)
{
    PAGED_CODE();
#if defined(VIOGPU_NATIVE_CONTEXT)
    VIOGPU_NATIVE_FRAMEBUFFER *prepared = NULL;
    NTSTATUS status = PrepareFrameBufferMode(Mode, pCurrentMode, &prepared);
    if (status == STATUS_SUCCESS)
    {
        status = CommitFrameBufferMode(prepared, pCurrentMode);
        if (status != STATUS_SUCCESS)
            RetireFrameBufferMode(prepared);
    }
    return status;
#else
    DbgPrint(TRACE_LEVEL_ERROR, ("---> %s - %d: Mode = %d\n", __FUNCTION__, m_Id, Mode));
    for (ULONG idx = 0; idx < GetModeCount(); idx++)
    {
        if (Mode == m_ModeInfo[idx].ModeIndex /*m_ModeNumbers[idx]*/)
        {
            if (pCurrentMode->Flags.FrameBufferIsActive)
            {
                DestroyFrameBufferObj(FALSE, FALSE);
                pCurrentMode->Flags.FrameBufferIsActive = FALSE;
            }
            if (CreateFrameBufferObj(&m_ModeInfo[idx], pCurrentMode))
            {
                DbgPrint(TRACE_LEVEL_ERROR,
                         ("%s device %d: setting current mode %d (%d x %d)\n",
                          __FUNCTION__,
                          m_Id,
                          Mode,
                          m_ModeInfo[idx].VisScreenWidth,
                          m_ModeInfo[idx].VisScreenHeight));
                return STATUS_SUCCESS;
            }
        }
    }
    DbgPrint(TRACE_LEVEL_ERROR, ("<--- %s failed\n", __FUNCTION__));
    return STATUS_UNSUCCESSFUL;
#endif
}

NTSTATUS VioGpuAdapter::VioGpuAdapterInit(DXGK_DISPLAY_INFORMATION *pDispInfo)
{
    PAGED_CODE();
    NTSTATUS status = STATUS_SUCCESS;

    DbgPrint(TRACE_LEVEL_VERBOSE, ("---> %s\n", __FUNCTION__));

    UNREFERENCED_PARAMETER(pDispInfo);
    VIOGPU_RECORD_NATIVE_START(m_pVioGpuDod,
                               VioGpuNativeStartVirtioPreconditions,
                               STATUS_PENDING,
                               VioGpuNativeStartDetailNone);
    if (m_pVioGpuDod->IsHardwareInit())
    {
        DbgPrint(TRACE_LEVEL_FATAL, ("Already Initialized\n"));
        VioGpuDbgBreak();
        VIOGPU_RECORD_NATIVE_START(m_pVioGpuDod,
                                   VioGpuNativeStartVirtioPreconditions,
                                   STATUS_ALREADY_INITIALIZED,
                                   VioGpuNativeStartDetailNone);
        return STATUS_ALREADY_INITIALIZED;
    }
    if (InterlockedCompareExchange(&m_NativeContextState,
                                   VioGpuNativeContextStarting,
                                   VioGpuNativeContextStarting) != VioGpuNativeContextStarting ||
        m_bVirtioInitialized || m_bQueuesInitialized)
    {
        DbgPrintEx(DPFLTR_DEFAULT_ID,
                   DPFLTR_ERROR_LEVEL,
                   "viogpu init: refusing to replace retained transport storage\n");
        VIOGPU_RECORD_NATIVE_START(m_pVioGpuDod,
                                   VioGpuNativeStartVirtioPreconditions,
                                   STATUS_DEVICE_NOT_READY,
                                   VioGpuNativeStartDetailNone);
        return STATUS_DEVICE_NOT_READY;
    }
    VIOGPU_RECORD_NATIVE_START(m_pVioGpuDod,
                               VioGpuNativeStartVirtioDevice,
                               STATUS_PENDING,
                               VioGpuNativeStartDetailNone);
    status = VirtIoDeviceInit();
    if (!NT_SUCCESS(status))
    {
        DbgPrintEx(DPFLTR_DEFAULT_ID,
                   DPFLTR_ERROR_LEVEL,
                   "viogpu HWInit: VirtIoDeviceInit failed, status=0x%08X\n",
                   status);
        DbgPrint(TRACE_LEVEL_FATAL, ("Failed to initialize virtio device, error %x\n", status));
        VioGpuDbgBreak();
        VIOGPU_RECORD_NATIVE_START(m_pVioGpuDod, VioGpuNativeStartVirtioDevice, status, VioGpuNativeStartDetailNone);
        return status;
    }
    m_bVirtioInitialized = TRUE;

    m_u64HostFeatures = virtio_get_features(&m_VioDev);
    m_u64GuestFeatures = 0;
    do
    {
        struct virtqueue *vqs[2];
        VIOGPU_RECORD_NATIVE_START(m_pVioGpuDod,
                                   VioGpuNativeStartVirtioVersion,
                                   STATUS_PENDING,
                                   VioGpuNativeStartDetailNone);
        if (!AckFeature(VIRTIO_F_VERSION_1))
        {
            status = STATUS_UNSUCCESSFUL;
            DbgPrintEx(DPFLTR_DEFAULT_ID,
                       DPFLTR_ERROR_LEVEL,
                       "viogpu HWInit: VIRTIO_F_VERSION_1 unavailable, status=0x%08X\n",
                       status);
            VIOGPU_RECORD_NATIVE_START(m_pVioGpuDod,
                                       VioGpuNativeStartVirtioVersion,
                                       status,
                                       VioGpuNativeStartDetailNone);
            break;
        }

        VIOGPU_RECORD_NATIVE_START(m_pVioGpuDod,
                                   VioGpuNativeStartVirtioNativeFeatures,
                                   STATUS_PENDING,
                                   VioGpuNativeStartDetailNone);
        status = NegotiateNativeContextFeatures();
        if (!NT_SUCCESS(status))
        {
            DWORD missingFeatures = VioGpuNativeStartDetailNone;
            if (!virtio_is_feature_enabled(m_u64HostFeatures, VIRTIO_GPU_F_VIRGL))
            {
                missingFeatures |= VioGpuNativeStartDetailMissingVirgl;
            }
            if (!virtio_is_feature_enabled(m_u64HostFeatures, VIRTIO_GPU_F_RESOURCE_BLOB))
            {
                missingFeatures |= VioGpuNativeStartDetailMissingResourceBlob;
            }
            if (!virtio_is_feature_enabled(m_u64HostFeatures, VIRTIO_GPU_F_CONTEXT_INIT))
            {
                missingFeatures |= VioGpuNativeStartDetailMissingContextInit;
            }
            if (!virtio_is_feature_enabled(m_u64HostFeatures, VIRTIO_GPU_F_CREATE_GUEST_HANDLE))
            {
                missingFeatures |= VioGpuNativeStartDetailMissingGuestHandle;
            }
            DbgPrintEx(DPFLTR_DEFAULT_ID,
                       DPFLTR_ERROR_LEVEL,
                       "viogpu native context: required VirtIO-GPU features unavailable, status=0x%08X\n",
                       status);
            VIOGPU_RECORD_NATIVE_START(m_pVioGpuDod, VioGpuNativeStartVirtioNativeFeatures, status, missingFeatures);
            break;
        }

        VIOGPU_RECORD_NATIVE_START(m_pVioGpuDod,
                                   VioGpuNativeStartVirtioSetFeatures,
                                   STATUS_PENDING,
                                   VioGpuNativeStartDetailNone);
        status = virtio_set_features(&m_VioDev, m_u64GuestFeatures);
        if (!NT_SUCCESS(status))
        {
            DbgPrintEx(DPFLTR_DEFAULT_ID,
                       DPFLTR_ERROR_LEVEL,
                       "viogpu HWInit: virtio_set_features failed, status=0x%08X\n",
                       status);
            DbgPrint(TRACE_LEVEL_FATAL, ("%s virtio_set_features failed with %x\n", __FUNCTION__, status));
            VioGpuDbgBreak();
            VIOGPU_RECORD_NATIVE_START(m_pVioGpuDod,
                                       VioGpuNativeStartVirtioSetFeatures,
                                       status,
                                       VioGpuNativeStartDetailNone);
            break;
        }

        VIOGPU_RECORD_NATIVE_START(m_pVioGpuDod,
                                   VioGpuNativeStartVirtioFindQueues,
                                   STATUS_PENDING,
                                   VioGpuNativeStartDetailNone);
        status = virtio_find_queues(&m_VioDev, 2, vqs);
        if (!NT_SUCCESS(status))
        {
            DbgPrintEx(DPFLTR_DEFAULT_ID,
                       DPFLTR_ERROR_LEVEL,
                       "viogpu HWInit: virtio_find_queues failed, status=0x%08X\n",
                       status);
            DbgPrint(TRACE_LEVEL_FATAL, ("virtio_find_queues failed with error %x\n", status));
            VioGpuDbgBreak();
            VIOGPU_RECORD_NATIVE_START(m_pVioGpuDod,
                                       VioGpuNativeStartVirtioFindQueues,
                                       status,
                                       VioGpuNativeStartDetailNone);
            break;
        }
        m_bQueuesInitialized = TRUE;

        VIOGPU_RECORD_NATIVE_START(m_pVioGpuDod,
                                   VioGpuNativeStartVirtioQueueObjects,
                                   STATUS_PENDING,
                                   VioGpuNativeStartDetailNone);
        if (!m_CtrlQueue.Init(&m_VioDev, vqs[0], 0) || !m_CursorQueue.Init(&m_VioDev, vqs[1], 1))
        {
            DbgPrint(TRACE_LEVEL_FATAL, ("Failed to initialize virtio queues\n"));
            status = STATUS_INSUFFICIENT_RESOURCES;
            DbgPrintEx(DPFLTR_DEFAULT_ID,
                       DPFLTR_ERROR_LEVEL,
                       "viogpu HWInit: queue initialization failed, status=0x%08X\n",
                       status);
            VioGpuDbgBreak();
            VIOGPU_RECORD_NATIVE_START(m_pVioGpuDod,
                                       VioGpuNativeStartVirtioQueueObjects,
                                       status,
                                       VioGpuNativeStartDetailNone);
            break;
        }
        VIOGPU_RECORD_NATIVE_START(m_pVioGpuDod,
                                   VioGpuNativeStartVirtioQueueBacklog,
                                   STATUS_PENDING,
                                   VioGpuNativeStartDetailNone);
        if (!m_CtrlQueue.ResetNativeSubmitBacklog())
        {
            DbgPrintEx(DPFLTR_DEFAULT_ID,
                       DPFLTR_ERROR_LEVEL,
                       "viogpu native submit: stale backlog survived transport teardown\n");
            status = STATUS_DEVICE_NOT_READY;
            VIOGPU_RECORD_NATIVE_START(m_pVioGpuDod,
                                       VioGpuNativeStartVirtioQueueBacklog,
                                       status,
                                       VioGpuNativeStartDetailNone);
            break;
        }

        VIOGPU_RECORD_NATIVE_START(m_pVioGpuDod,
                                   VioGpuNativeStartVirtioConfig,
                                   STATUS_PENDING,
                                   VioGpuNativeStartDetailNone);
        virtio_get_config(&m_VioDev,
                          FIELD_OFFSET(GPU_CONFIG, num_scanouts),
                          &m_u32NumScanouts,
                          sizeof(m_u32NumScanouts));

        if (m_u32NumScanouts > VIRTIO_GPU_MAX_SCANOUTS)
        {
            status = STATUS_NOT_SUPPORTED;
            DbgPrintEx(DPFLTR_DEFAULT_ID,
                       DPFLTR_ERROR_LEVEL,
                       "viogpu init: invalid scanout count %u, maximum %u\n",
                       m_u32NumScanouts,
                       VIRTIO_GPU_MAX_SCANOUTS);
            VIOGPU_RECORD_NATIVE_START(m_pVioGpuDod, VioGpuNativeStartVirtioConfig, status, m_u32NumScanouts);
            break;
        }

        virtio_get_config(&m_VioDev, FIELD_OFFSET(GPU_CONFIG, num_capsets), &m_u32NumCapsets, sizeof(m_u32NumCapsets));
        VIOGPU_RECORD_NATIVE_START(m_pVioGpuDod,
                                   VioGpuNativeStartVirtioConfig,
                                   STATUS_SUCCESS,
                                   ((m_u32NumCapsets & 0xFFFFU) << 16) | (m_u32NumScanouts & 0xFFFFU));
    } while (0);
    if (!NT_SUCCESS(status))
    {
        virtio_add_status(&m_VioDev, VIRTIO_CONFIG_S_FAILED);
        VioGpuDbgBreak();
    }

    DbgPrint(TRACE_LEVEL_VERBOSE, ("<--- %s\n", __FUNCTION__));

    return status;
}

NTSTATUS VioGpuAdapter::SetPowerState(DXGK_DEVICE_INFO *pDeviceInfo,
                                      DEVICE_POWER_STATE DevicePowerState,
                                      CURRENT_MODE *pCurrentMode)
{
    PAGED_CODE();

    DbgPrint(TRACE_LEVEL_FATAL, ("---> %s DevicePowerState = %d\n", __FUNCTION__, DevicePowerState));
    UNREFERENCED_PARAMETER(pDeviceInfo);

    switch (DevicePowerState)
    {
        case PowerDeviceUnspecified:
        case PowerDeviceD0:
            {
                if (pCurrentMode == NULL)
                {
                    return STATUS_INVALID_PARAMETER;
                }

                LONG state = InterlockedCompareExchange(&m_NativeContextState,
                                                        VioGpuNativeContextOffline,
                                                        VioGpuNativeContextOffline);
                if (state == VioGpuNativeContextReady)
                {
                    GPU_CAPSET_DRM capset = {};
                    if (!QueryNativeContextReadiness(&capset, NULL, NULL, NULL))
                    {
                        FailNativeContextAtAnyIrql(VioGpuNativeFailSitePowerStateReadiness);
                        NTSTATUS closeStatus = StopNativeContextTransport();
                        return NT_SUCCESS(closeStatus) ? STATUS_DEVICE_NOT_READY : closeStatus;
                    }
                    VIOGPU_RECORD_NATIVE_START(m_pVioGpuDod,
                                               VioGpuNativeStartComplete,
                                               STATUS_SUCCESS,
                                               VioGpuNativeStartDetailNone);
                    return STATUS_SUCCESS;
                }

                if (state != VioGpuNativeContextOffline)
                {
                    NTSTATUS closeStatus = StopNativeContextTransport();
                    if (!NT_SUCCESS(closeStatus))
                    {
                        return closeStatus;
                    }
                }
                if (!BeginNativeContextInitialization())
                {
                    return STATUS_DEVICE_NOT_READY;
                }
                NTSTATUS status = StartNativeContextTransport(&pCurrentMode->DispInfo);
                if (NT_SUCCESS(status))
                {
                    status = StartWorkThread();
                }
                if (!NT_SUCCESS(status))
                {
                    return FailNativeContextInitialization(status);
                }
                if (!CompleteNativeContextInitialization())
                {
                    VIOGPU_RECORD_NATIVE_START(m_pVioGpuDod,
                                               VioGpuNativeStartCompleteInitialization,
                                               STATUS_DEVICE_NOT_READY,
                                               VioGpuNativeStartDetailNone);
                    return FailNativeContextInitialization(STATUS_DEVICE_NOT_READY);
                }
                VIOGPU_RECORD_NATIVE_START(m_pVioGpuDod,
                                           VioGpuNativeStartComplete,
                                           STATUS_SUCCESS,
                                           VioGpuNativeStartDetailNone);
                return STATUS_SUCCESS;
            }
            break;
        case PowerDeviceD1:
        case PowerDeviceD2:
        case PowerDeviceD3:
            {
                NTSTATUS status = StopNativeContextTransport();
                if (!NT_SUCCESS(status))
                {
                    return status;
                }
                pCurrentMode->Flags.FrameBufferIsActive = FALSE;
                pCurrentMode->FrameBuffer = NULL;
                return STATUS_SUCCESS;
            }
            break;
    }
    DbgPrint(TRACE_LEVEL_FATAL, ("<--- %s\n", __FUNCTION__));
    return STATUS_SUCCESS;
}

#if defined(VIOGPU_NATIVE_CONTEXT)
__declspec(code_seg(".text")) BOOLEAN VioGpuAdapter::AcquireNativeSubmitOperation(void) const
{
    KIRQL oldIrql;
    KeAcquireSpinLock(&m_NativeSubmitRundownLock, &oldIrql);
    BOOLEAN acquired = !m_NativeSubmitClosing && ExAcquireRundownProtection(&m_NativeSubmitRundown);
    KeReleaseSpinLock(&m_NativeSubmitRundownLock, oldIrql);
    return acquired;
}

/* SubmitCommand releases this rundown at DISPATCH_LEVEL. Keep the helper
 * resident just like acquisition, despite the surrounding PAGE segment.
 * Retain the entry point so the final binary residency gate can audit it. */
__declspec(code_seg(".text")) __declspec(noinline) void VioGpuAdapter::ReleaseNativeSubmitOperation(void) const
{
    ExReleaseRundownProtection(&m_NativeSubmitRundown);
}

__declspec(code_seg(".text")) void VioGpuAdapter::CompleteNativeSubmitRundown(void)
{
    PAGED_CODE();

    KIRQL oldIrql;
    KeAcquireSpinLock(&m_NativeSubmitRundownLock, &oldIrql);
    if (m_NativeSubmitRundownCompleted)
    {
        KeReleaseSpinLock(&m_NativeSubmitRundownLock, oldIrql);
        return;
    }
    m_NativeSubmitClosing = TRUE;
    // No new Copy can capture the replacement epoch after this gate closes.
    // Existing callers retain the old epoch until their rundown is released.
    m_pVioGpuDod->InvalidateNativeBltAtAnyIrql();
    KeReleaseSpinLock(&m_NativeSubmitRundownLock, oldIrql);

    ExWaitForRundownProtectionRelease(&m_NativeSubmitRundown);
    ExRundownCompleted(&m_NativeSubmitRundown);

    KeAcquireSpinLock(&m_NativeSubmitRundownLock, &oldIrql);
    m_NativeSubmitRundownCompleted = TRUE;
    KeReleaseSpinLock(&m_NativeSubmitRundownLock, oldIrql);
}

__declspec(code_seg(".text")) BOOLEAN VioGpuAdapter::ReinitializeNativeSubmitRundown(void)
{
    PAGED_CODE();

    KIRQL oldIrql;
    KeAcquireSpinLock(&m_NativeSubmitRundownLock, &oldIrql);
    BOOLEAN completed = m_NativeSubmitRundownCompleted;
    BOOLEAN closing = m_NativeSubmitClosing;
    KeReleaseSpinLock(&m_NativeSubmitRundownLock, oldIrql);

    if (!completed)
    {
        return !closing;
    }

    /* The previous generation has drained and called ExRundownCompleted;
     * reinitialization is therefore legal.  Keep the closing bit set until
     * the new rundown object is ready so no submitter can enter the gap. */
    ExReInitializeRundownProtection(&m_NativeSubmitRundown);
    KeAcquireSpinLock(&m_NativeSubmitRundownLock, &oldIrql);
    m_NativeSubmitRundownCompleted = FALSE;
    m_NativeSubmitClosing = FALSE;
    KeReleaseSpinLock(&m_NativeSubmitRundownLock, oldIrql);
    return TRUE;
}
#endif

BOOLEAN VioGpuAdapter::AckFeature(UINT64 Feature)
{
    PAGED_CODE();

    if (virtio_is_feature_enabled(m_u64HostFeatures, Feature))
    {
        virtio_feature_enable(m_u64GuestFeatures, Feature);
        return TRUE;
    }
    return FALSE;
}

BOOLEAN VioGpuAdapter::BeginNativeContextInitialization(void)
{
    PAGED_CODE();

    if (KeGetCurrentIrql() != PASSIVE_LEVEL)
    {
        return FALSE;
    }
    NTSTATUS status = WaitNativeContextLifecycle();
    if (status != STATUS_SUCCESS)
    {
        return FALSE;
    }

    if (!IsListEmpty(&m_NativeContextRegistry) || m_bVirtioInitialized || m_bQueuesInitialized ||
        m_pWorkThread != NULL || m_WorkThreadHandle != NULL || m_GpuBuf.HasAllocationOwner() ||
        m_FrameSegment.GetSize() != 0 || m_CursorSegment.GetSize() != 0 ||
        InterlockedCompareExchange(&m_NativeContextState,
                                   VioGpuNativeContextStarting,
                                   VioGpuNativeContextOffline) != VioGpuNativeContextOffline)
    {
        KeReleaseMutex(&m_NativeContextLifecycleMutex, FALSE);
        return FALSE;
    }

#if defined(VIOGPU_NATIVE_CONTEXT)
    if (!ReinitializeNativeSubmitRundown())
    {
        InterlockedCompareExchange(&m_NativeContextState, VioGpuNativeContextOffline, VioGpuNativeContextStarting);
        KeReleaseMutex(&m_NativeContextLifecycleMutex, FALSE);
        return FALSE;
    }
#endif

    ClearNativeContextReadiness();
    InterlockedIncrement(&m_NativeContextGeneration);
    InterlockedIncrement64(&m_NativeContextResetGeneration);
    InterlockedExchange(&m_InterruptDispatchEnabled, FALSE);
    return TRUE;
}

/*
 * The readiness spin lock raises IRQL while this function is executing.
 * Keep the whole routine resident so the instruction immediately after
 * KeAcquireSpinLock cannot fault while the lock is held.
 */
__declspec(code_seg(".text")) BOOLEAN VioGpuAdapter::CompleteNativeContextInitialization(void)
{
    PAGED_CODE();

    KIRQL oldIrql;
    KeAcquireSpinLock(&m_NativeContextReadinessLock, &oldIrql);
    LONG generation = InterlockedCompareExchange(&m_NativeContextGeneration, 0, 0);
    ULONGLONG resetGeneration = (ULONGLONG)InterlockedCompareExchange64(&m_NativeContextResetGeneration, 0, 0);
    BOOLEAN ready = m_bVirtioInitialized && m_bQueuesInitialized && m_pVioGpuDod->IsHardwareInit() &&
                    InterlockedCompareExchange(&m_InterruptDispatchEnabled, FALSE, FALSE) != FALSE &&
                    m_pWorkThread != NULL && m_WorkThreadHandle == NULL && m_NativeContextReadiness.Ready &&
                    m_NativeContextReadiness.Generation == generation &&
                    m_NativeContextReadiness.ResetGeneration == resetGeneration && resetGeneration != 0 &&
                    m_CtrlQueue.IsSynchronousRequestsHealthy() &&
                    InterlockedCompareExchange(&m_NativeContextState,
                                               VioGpuNativeContextReady,
                                               VioGpuNativeContextStarting) == VioGpuNativeContextStarting;
    if (!ready)
    {
        RtlZeroMemory(&m_NativeContextReadiness, sizeof(m_NativeContextReadiness));
        KeReleaseSpinLock(&m_NativeContextReadinessLock, oldIrql);
        return FALSE;
    }
    KeReleaseSpinLock(&m_NativeContextReadinessLock, oldIrql);
    KeReleaseMutex(&m_NativeContextLifecycleMutex, FALSE);
    return TRUE;
}

NTSTATUS VioGpuAdapter::NegotiateNativeContextFeatures(void)
{
    PAGED_CODE();

    if (!AckFeature(VIRTIO_GPU_F_VIRGL) || !AckFeature(VIRTIO_GPU_F_RESOURCE_BLOB) ||
        !AckFeature(VIRTIO_GPU_F_CONTEXT_INIT) || !AckFeature(VIRTIO_GPU_F_CREATE_GUEST_HANDLE))
    {
        return STATUS_NOT_SUPPORTED;
    }

    /* Native AHB v2 is optional so older hosts retain the v1 protocol. */
    if (virtio_is_feature_enabled(m_u64HostFeatures, VIRTIO_GPU_F_NATIVE_AHB_V2) &&
        !AckFeature(VIRTIO_GPU_F_NATIVE_AHB_V2))
    {
        return STATUS_NOT_SUPPORTED;
    }

    if (virtio_is_feature_enabled(m_u64HostFeatures, VIRTIO_GPU_F_NATIVE_AHB_RELEASE) &&
        !AckFeature(VIRTIO_GPU_F_NATIVE_AHB_RELEASE))
    {
        return STATUS_NOT_SUPPORTED;
    }

    if (virtio_is_feature_enabled(m_u64HostFeatures, VIRTIO_GPU_F_NATIVE_AHB_PAGING) &&
        !AckFeature(VIRTIO_GPU_F_NATIVE_AHB_PAGING))
        return STATUS_NOT_SUPPORTED;

    if (m_pVioGpuDod->NativeScanoutDiagnosticEnabled() && SupportsNativeAhbPaging() &&
        virtio_is_feature_enabled(m_u64HostFeatures, VIRTIO_GPU_F_NATIVE_SCANOUT_GEOMETRY) &&
        !AckFeature(VIRTIO_GPU_F_NATIVE_SCANOUT_GEOMETRY))
        return STATUS_NOT_SUPPORTED;

    if (SupportsNativeAhbPaging() &&
        virtio_is_feature_enabled(m_u64HostFeatures, VIOGPU_NATIVE_BLT_FEATURE) &&
        !AckFeature(VIOGPU_NATIVE_BLT_FEATURE))
        return STATUS_NOT_SUPPORTED;

    return STATUS_SUCCESS;
}

NTSTATUS VioGpuAdapter::FailNativeContextInitialization(NTSTATUS status)
{
    PAGED_CODE();

    NTSTATUS closeStatus = StopNativeContextTransportLocked();
    KeReleaseMutex(&m_NativeContextLifecycleMutex, FALSE);
    return NT_SUCCESS(closeStatus) ? status : closeStatus;
}

#if defined(VIOGPU_NATIVE_CONTEXT)
/* QueueNativeAhbOperation permits DISPATCH_LEVEL even for unprofiled traffic.
 * Keep this feature predicate and its dependency resident at that call site. */
__declspec(code_seg(".text"))
BOOLEAN VioGpuAdapter::SupportsNativeAhbPaging() const
{
    return virtio_is_feature_enabled(m_u64GuestFeatures, VIRTIO_GPU_F_NATIVE_AHB_V2) &&
           virtio_is_feature_enabled(m_u64GuestFeatures, VIRTIO_GPU_F_NATIVE_AHB_RELEASE) &&
           virtio_is_feature_enabled(m_u64GuestFeatures, VIRTIO_GPU_F_NATIVE_AHB_PAGING);
}

__declspec(code_seg(".text"))
BOOLEAN VioGpuAdapter::SupportsNativeScanoutGeometry() const
{
    return SupportsNativeAhbPaging() &&
        virtio_is_feature_enabled(m_u64GuestFeatures, VIRTIO_GPU_F_NATIVE_SCANOUT_GEOMETRY);
}

__declspec(code_seg(".text"))
BOOLEAN VioGpuAdapter::SupportsNativeBlt() const
{
    return SupportsNativeAhbPaging() &&
        virtio_is_feature_enabled(m_u64GuestFeatures, VIOGPU_NATIVE_BLT_FEATURE);
}

VIOGPU_HOST_CONTEXT_RESULT VioGpuAdapter::QueryNativeBlt(UINT resourceId, ULONGLONG localReset,
    ULONGLONG cookie, VIOGPU_NATIVE_BLT_IDENTITY *identity)
{
    PAGED_CODE();
    if (identity == NULL) return VioGpuHostContextNotSubmitted;
    RtlZeroMemory(identity, sizeof(*identity));
    if (!SupportsNativeBlt() || localReset == 0 || m_pVioGpuDod->IsHardwareResetRequested() ||
        localReset != static_cast<ULONGLONG>(InterlockedCompareExchange64(&m_NativeContextResetGeneration, 0, 0)))
        return VioGpuHostContextNotSubmitted;
    const auto result = m_CtrlQueue.QueryNativeBltSynchronous(resourceId, cookie, TRUE, identity);
    if (m_pVioGpuDod->IsHardwareResetRequested() ||
        localReset != static_cast<ULONGLONG>(InterlockedCompareExchange64(&m_NativeContextResetGeneration, 0, 0)))
    {
        RtlZeroMemory(identity, sizeof(*identity));
        return VioGpuHostContextUnknown;
    }
    return result;
}

VIOGPU_HOST_CONTEXT_RESULT VioGpuAdapter::CopyNativeBlt(const VIOGPU_NATIVE_BLT_COMMAND *command,
    const VIOGPU_NATIVE_BLT_REGION *regions, ULONGLONG localReset,
    VIOGPU_NATIVE_BLT_RESPONSE *completed, UINT *rejectionType)
{
    PAGED_CODE();
    if (rejectionType != NULL) *rejectionType = 0;
    if (completed == NULL) return VioGpuHostContextNotSubmitted;
    RtlZeroMemory(completed, sizeof(*completed));
    if (!SupportsNativeBlt() || localReset == 0 || m_pVioGpuDod->IsHardwareResetRequested() ||
        localReset != static_cast<ULONGLONG>(InterlockedCompareExchange64(&m_NativeContextResetGeneration, 0, 0)))
        return VioGpuHostContextNotSubmitted;
    const auto result = m_CtrlQueue.CopyNativeBltSynchronous(command, regions, TRUE, completed, rejectionType);
    if (result == VioGpuHostContextConfirmed &&
        (command->Flags == VIOGPU_NATIVE_BLT_PUBLISH || command->Flags == VIOGPU_NATIVE_BLT_PUBLISH_ONLY ||
         command->Flags == VIOGPU_NATIVE_BLT_REFRESH_ONLY) && !m_pVioGpuDod->IsHardwareResetRequested() &&
        localReset == static_cast<ULONGLONG>(InterlockedCompareExchange64(&m_NativeContextResetGeneration, 0, 0)))
    {
        /* Keep the scanout latch in the same hardware rundown as the host
         * completion. Never borrow a replacement adapter after returning. */
        LatchFlippedScanout(command->Destination.ResourceId, command->Destination.Width, command->Destination.Height);
    }
    if (m_pVioGpuDod->IsHardwareResetRequested() ||
        localReset != static_cast<ULONGLONG>(InterlockedCompareExchange64(&m_NativeContextResetGeneration, 0, 0)))
    {
        RtlZeroMemory(completed, sizeof(*completed));
        if (rejectionType != NULL) *rejectionType = 0;
        return VioGpuHostContextUnknown;
    }
    return result;
}

BOOLEAN VioGpuAdapter::QueryNativeScanoutState(VIOGPU_SCANOUT_GEOMETRY *geometry,
                                              VIOGPU_SCANOUT_PROFILE *profile, ULONGLONG *localReset)
{
    PAGED_CODE();
    if (geometry == NULL || profile == NULL || localReset == NULL) return FALSE;
    RtlZeroMemory(geometry, sizeof(*geometry));
    RtlZeroMemory(profile, sizeof(*profile));
    *localReset = 0;
    if (!SupportsNativeScanoutGeometry() || m_pVioGpuDod->IsHardwareResetRequested()) return FALSE;
    const ULONGLONG generation = static_cast<ULONGLONG>(InterlockedCompareExchange64(
        &m_NativeContextResetGeneration, 0, 0));
    VIOGPU_SCANOUT_GEOMETRY_RESPONSE active = {};
    VIOGPU_SCANOUT_PROFILE_RESPONSE preferred = {};
    if (generation == 0 || !m_CtrlQueue.QueryScanoutGeometry(&active, TRUE) ||
        !m_CtrlQueue.QueryScanoutProfile(&preferred, TRUE) ||
        active.Geometry.HostResetGeneration != preferred.HostResetGeneration ||
        m_pVioGpuDod->IsHardwareResetRequested() || generation != static_cast<ULONGLONG>(
            InterlockedCompareExchange64(&m_NativeContextResetGeneration, 0, 0))) return FALSE;
    *geometry = active.Geometry;
    *profile = preferred.Profile;
    *localReset = generation;
    return TRUE;
}

BOOLEAN VioGpuAdapter::ReserveNativeScanoutMode(VIOGPU_NATIVE_SCANOUT_MODE *mode)
{
    PAGED_CODE();
    if (mode == NULL) return FALSE;
    RtlZeroMemory(mode, sizeof(*mode));
    if (!SupportsNativeScanoutGeometry() || !AcquireNativeSubmitOperation()) return FALSE;
    if (KeWaitForSingleObject(&m_NativeScanoutModeMutex, Executive, KernelMode, FALSE, NULL) != STATUS_SUCCESS)
    {
        ReleaseNativeSubmitOperation();
        return FALSE;
    }
    BOOLEAN reserved = FALSE;
    VIOGPU_SCANOUT_GEOMETRY active = {};
    VIOGPU_SCANOUT_PROFILE preferred = {};
    ULONGLONG localReset = 0;
    do
    {
        if (!QueryNativeScanoutState(&active, &preferred, &localReset) ||
            preferred.Flags != VIOGPU_SCANOUT_PROFILE_USABLE) break;
        /* Post-Commit allocations join the exact committed mode. Merely
         * observing equal host dimensions never authenticates a local commit. */
        if (m_NativeScanoutCommitted.LocalResetGeneration == localReset &&
            VioGpuScanoutGeometryEqual(&m_NativeScanoutCommitted.Geometry, &active) &&
            VioGpuScanoutProfileEqual(&m_NativeScanoutCommitted.Profile, &preferred))
        {
            *mode = m_NativeScanoutCommitted;
            reserved = TRUE;
            break;
        }
        if (VioGpuNativeScanoutModeValid(&m_NativeScanoutCandidate) &&
            m_NativeScanoutCandidate.LocalResetGeneration == localReset &&
            m_NativeScanoutCandidate.Geometry.HostResetGeneration == active.HostResetGeneration &&
            m_NativeScanoutCandidate.Geometry.ModeGeneration > active.ModeGeneration &&
            VioGpuScanoutProfileEqual(&m_NativeScanoutCandidate.Profile, &preferred))
        {
            *mode = m_NativeScanoutCandidate;
            reserved = TRUE;
            break;
        }
        ULONGLONG last = active.ModeGeneration;
        if (m_NativeScanoutReservedHostReset == active.HostResetGeneration && m_NativeScanoutReservedMode > last)
            last = m_NativeScanoutReservedMode;
        if (last == ~0ULL) break; // Never recycle an abandoned mode number.
        VIOGPU_NATIVE_SCANOUT_MODE candidate = {};
        candidate.LocalResetGeneration = localReset;
        candidate.Profile = preferred;
        candidate.Geometry.Version = VIOGPU_SCANOUT_GEOMETRY_VERSION;
        candidate.Geometry.Size = VIOGPU_SCANOUT_GEOMETRY_SIZE;
        candidate.Geometry.StorageWidth = preferred.StorageWidth;
        candidate.Geometry.StorageHeight = preferred.StorageHeight;
        candidate.Geometry.LogicalWidth = preferred.LogicalWidth;
        candidate.Geometry.LogicalHeight = preferred.LogicalHeight;
        candidate.Geometry.ContentRotationCw = preferred.ContentRotationCw;
        candidate.Geometry.HostResetGeneration = active.HostResetGeneration;
        candidate.Geometry.ModeGeneration = last + 1;
        if (!VioGpuNativeScanoutModeValid(&candidate)) break;
        m_NativeScanoutReservedHostReset = active.HostResetGeneration;
        m_NativeScanoutReservedMode = candidate.Geometry.ModeGeneration;
        m_NativeScanoutCandidate = candidate;
        *mode = candidate;
        reserved = TRUE;
    } while (false);
    KeReleaseMutex(&m_NativeScanoutModeMutex, FALSE);
    ReleaseNativeSubmitOperation();
    return reserved;
}

BOOLEAN VioGpuAdapter::NativeScanoutModeEligible(const VIOGPU_NATIVE_SCANOUT_MODE *mode, BOOLEAN committedOnly)
{
    PAGED_CODE();
    if (!VioGpuNativeScanoutModeValid(mode) || !SupportsNativeScanoutGeometry() ||
        !AcquireNativeSubmitOperation()) return FALSE;
    if (KeWaitForSingleObject(&m_NativeScanoutModeMutex, Executive, KernelMode, FALSE, NULL) != STATUS_SUCCESS)
    {
        ReleaseNativeSubmitOperation();
        return FALSE;
    }
    VIOGPU_SCANOUT_GEOMETRY active = {};
    VIOGPU_SCANOUT_PROFILE preferred = {};
    ULONGLONG localReset = 0;
    const BOOLEAN current = QueryNativeScanoutState(&active, &preferred, &localReset) &&
        mode->LocalResetGeneration == localReset && mode->Geometry.HostResetGeneration == active.HostResetGeneration &&
        VioGpuScanoutProfileEqual(&mode->Profile, &preferred);
    const BOOLEAN eligible = current &&
        ((VioGpuNativeScanoutModeEqual(mode, &m_NativeScanoutCommitted) &&
          VioGpuScanoutGeometryEqual(&mode->Geometry, &active)) ||
         (!committedOnly && VioGpuNativeScanoutModeEqual(mode, &m_NativeScanoutCandidate) &&
          mode->Geometry.ModeGeneration > active.ModeGeneration));
    KeReleaseMutex(&m_NativeScanoutModeMutex, FALSE);
    ReleaseNativeSubmitOperation();
    return eligible;
}

BOOLEAN VioGpuAdapter::QueryReservedNativeScanoutMode(VIOGPU_NATIVE_SCANOUT_MODE *mode, BOOLEAN *committed)
{
    PAGED_CODE();
    if (mode == NULL || committed == NULL) return FALSE;
    RtlZeroMemory(mode, sizeof(*mode));
    *committed = FALSE;
    if (!SupportsNativeScanoutGeometry() || !AcquireNativeSubmitOperation()) return FALSE;
    if (KeWaitForSingleObject(&m_NativeScanoutModeMutex, Executive, KernelMode, FALSE, NULL) != STATUS_SUCCESS)
    {
        ReleaseNativeSubmitOperation();
        return FALSE;
    }
    VIOGPU_SCANOUT_GEOMETRY active = {};
    VIOGPU_SCANOUT_PROFILE preferred = {};
    ULONGLONG localReset = 0;
    BOOLEAN found = FALSE;
    if (QueryNativeScanoutState(&active, &preferred, &localReset))
    {
        const VIOGPU_NATIVE_SCANOUT_MODE *record = &m_NativeScanoutCommitted;
        const BOOLEAN isCommitted = VioGpuNativeScanoutModeValid(record) &&
            record->LocalResetGeneration == localReset &&
            VioGpuScanoutGeometryEqual(&record->Geometry, &active) &&
            VioGpuScanoutProfileEqual(&record->Profile, &preferred);
        if (!isCommitted) record = &m_NativeScanoutCandidate;
        found = isCommitted || (active.ModeGeneration == 0 && VioGpuNativeScanoutModeValid(record) &&
            record->LocalResetGeneration == localReset &&
            record->Geometry.HostResetGeneration == active.HostResetGeneration &&
            record->Geometry.ModeGeneration > active.ModeGeneration &&
            VioGpuScanoutProfileEqual(&record->Profile, &preferred));
        if (found)
        {
            *mode = *record;
            *committed = isCommitted;
        }
    }
    /* Observation does not create a candidate or consume a mode number. */
    KeReleaseMutex(&m_NativeScanoutModeMutex, FALSE);
    ReleaseNativeSubmitOperation();
    return found;
}

VIOGPU_HOST_CONTEXT_RESULT VioGpuAdapter::CommitNativeScanoutMode(const VIOGPU_NATIVE_SCANOUT_MODE *mode)
{
    PAGED_CODE();
    if (!VioGpuNativeScanoutModeValid(mode) || !SupportsNativeScanoutGeometry() ||
        !AcquireNativeSubmitOperation()) return VioGpuHostContextNotSubmitted;
    if (KeWaitForSingleObject(&m_NativeScanoutModeMutex, Executive, KernelMode, FALSE, NULL) != STATUS_SUCCESS)
    {
        ReleaseNativeSubmitOperation();
        return VioGpuHostContextNotSubmitted;
    }
    VIOGPU_HOST_CONTEXT_RESULT result = VioGpuHostContextNotSubmitted;
    VIOGPU_SCANOUT_GEOMETRY active = {};
    VIOGPU_SCANOUT_PROFILE preferred = {};
    ULONGLONG localReset = 0;
    do
    {
        if (!QueryNativeScanoutState(&active, &preferred, &localReset) ||
            mode->LocalResetGeneration != localReset ||
            mode->Geometry.HostResetGeneration != active.HostResetGeneration ||
            !VioGpuScanoutProfileEqual(&mode->Profile, &preferred)) break;
        if (VioGpuNativeScanoutModeEqual(mode, &m_NativeScanoutCommitted) &&
            VioGpuScanoutGeometryEqual(&mode->Geometry, &active))
        {
            result = VioGpuHostContextConfirmed;
            break;
        }
        if (!VioGpuNativeScanoutModeEqual(mode, &m_NativeScanoutCandidate) ||
            mode->Geometry.ModeGeneration <= active.ModeGeneration) break;
        VIOGPU_SCANOUT_PROFILE_RESPONSE response = {};
        response.Header.Type = VIRTIO_GPU_RESP_OK_SCANOUT_PROFILE;
        response.Profile = preferred;
        response.HostResetGeneration = active.HostResetGeneration;
        /* The caller must finish all mode preparation, timing changes and
         * borrowed-handle releases before this call. CONFIGURE is the final
         * fallible commit: an ACK is never followed by a fallible query/BIND/
         * SET_SCANOUT or a claimed scalar rollback of the active host tuple. */
        result = m_CtrlQueue.ConfigureScanoutProfile(&mode->Geometry, &response, TRUE);
        if (result == VioGpuHostContextConfirmed)
        {
            m_NativeScanoutCommitted = *mode;
            RtlZeroMemory(&m_NativeScanoutCandidate, sizeof(m_NativeScanoutCandidate));
        }
        else if (result == VioGpuHostContextUnknown)
        {
            /* Host may have committed without a delivered ACK. Neither old
             * nor candidate mode can be advertised as known active now. */
            RtlZeroMemory(&m_NativeScanoutCommitted, sizeof(m_NativeScanoutCommitted));
            RtlZeroMemory(&m_NativeScanoutCandidate, sizeof(m_NativeScanoutCandidate));
            m_pVioGpuDod->RequestHardwareResetAtAnyIrql();
        }
    } while (false);
    KeReleaseMutex(&m_NativeScanoutModeMutex, FALSE);
    ReleaseNativeSubmitOperation();
    return result;
}

VOID VioGpuAdapter::ObserveNativeScanoutProfile(void)
{
    PAGED_CODE();
    if (!SupportsNativeScanoutGeometry() || !AcquireNativeSubmitOperation()) return;
    if (KeWaitForSingleObject(&m_NativeScanoutModeMutex, Executive, KernelMode, FALSE, NULL) != STATUS_SUCCESS)
    {
        ReleaseNativeSubmitOperation();
        return;
    }
    VIOGPU_SCANOUT_GEOMETRY active = {};
    VIOGPU_SCANOUT_PROFILE profile = {};
    ULONGLONG localReset = 0;
    const BOOLEAN queried = QueryNativeScanoutState(&active, &profile, &localReset);
    const BOOLEAN same = queried && m_NativeScanoutObservationValid &&
        localReset == m_NativeScanoutObservedLocalReset &&
        active.HostResetGeneration == m_NativeScanoutObservedHostReset &&
        ((profile.Flags == 0 && m_NativeScanoutObservedProfile.Flags == 0 &&
          profile.EndpointGeneration == m_NativeScanoutObservedProfile.EndpointGeneration &&
          profile.ProfileGeneration == m_NativeScanoutObservedProfile.ProfileGeneration) ||
         VioGpuScanoutProfileEqual(&profile, &m_NativeScanoutObservedProfile));
    if (!same)
    {
        m_NativeScanoutObservationValid = queried;
        m_NativeScanoutObservedProfile = profile;
        m_NativeScanoutObservedHostReset = queried ? active.HostResetGeneration : 0;
        m_NativeScanoutObservedLocalReset = queried ? localReset : 0;
        if (m_NativeScanoutObservation != ~0ULL) ++m_NativeScanoutObservation;
        m_NativeScanoutReconcilePending = TRUE;
        if (!queried || m_NativeScanoutCandidate.LocalResetGeneration != localReset ||
            m_NativeScanoutCandidate.Geometry.HostResetGeneration != active.HostResetGeneration ||
            !VioGpuScanoutProfileEqual(&m_NativeScanoutCandidate.Profile, &profile))
            RtlZeroMemory(&m_NativeScanoutCandidate, sizeof(m_NativeScanoutCandidate));
    }
    /* No old resource gets a new profile here. Reconciliation has its own
     * acknowledged user-mode transaction; observation alone grants no ready
     * flag, host BIND, mode Configure or presentation lease. This also works
     * before any share exists during headless boot. */
    KeReleaseMutex(&m_NativeScanoutModeMutex, FALSE);
    ReleaseNativeSubmitOperation();
}

BOOLEAN VioGpuAdapter::NativeScanoutBindingCurrent(const VIOGPU_SCANOUT_BINDING *binding)
{
    PAGED_CODE();
    /* Negotiation precedes the first oriented mode. Unconfigured mode zero
     * keeps the identity native-AHB bootstrap usable even with no Activity.
     * After Configure, no legacy allocation can enter the oriented route. */
    if (binding == NULL || binding->ResourceId == 0)
    {
        if (!SupportsNativeScanoutGeometry()) return TRUE;
        VIOGPU_SCANOUT_GEOMETRY bootstrap = {};
        VIOGPU_SCANOUT_PROFILE preferred = {};
        ULONGLONG localReset = 0;
        return QueryNativeScanoutState(&bootstrap, &preferred, &localReset) &&
            VioGpuScanoutGeometryValid(&bootstrap, false);
    }
    VIOGPU_SCANOUT_GEOMETRY active = {};
    VIOGPU_SCANOUT_PROFILE profile = {};
    ULONGLONG localReset = 0;
    return QueryNativeScanoutState(&active, &profile, &localReset) &&
        binding->LocalResetGeneration == localReset && binding->ShareKey != 0 &&
        VioGpuScanoutBindingProfileMatches(binding, &active, &profile);
}

VIOGPU_HOST_CONTEXT_RESULT VioGpuAdapter::BindNativeScanoutProfile(UINT resource, ULONGLONG key, ULONGLONG localReset,
    const VIOGPU_SCANOUT_GEOMETRY *geometry, const VIOGPU_SCANOUT_PROFILE *profile,
    VIOGPU_SCANOUT_BINDING *binding)
{
    PAGED_CODE();
    if (binding == NULL) return VioGpuHostContextNotSubmitted;
    RtlZeroMemory(binding, sizeof(*binding));
    VIOGPU_SCANOUT_GEOMETRY active = {};
    VIOGPU_SCANOUT_PROFILE preferred = {};
    ULONGLONG generation = 0;
    if (resource == 0 || key == 0 || localReset == 0 ||
        !VioGpuScanoutProfileMatches(profile, geometry) ||
        !QueryNativeScanoutState(&active, &preferred, &generation) || generation != localReset ||
        !VioGpuScanoutGeometryEqual(geometry, &active) || !VioGpuScanoutProfileEqual(profile, &preferred))
        return VioGpuHostContextNotSubmitted;
    const auto result = m_CtrlQueue.BindScanoutGeometry(resource, geometry, TRUE);
    if (result != VioGpuHostContextConfirmed) return result;
    VIOGPU_SCANOUT_BINDING candidate = {};
    candidate.ResourceId = resource;
    candidate.ShareKey = key;
    candidate.LocalResetGeneration = localReset;
    candidate.EndpointGeneration = profile->EndpointGeneration;
    candidate.ProfileGeneration = profile->ProfileGeneration;
    candidate.Geometry = *geometry;
    /* A successful BIND followed by revocation still owns a host resource.
     * Do not publish it; normal UNREF/reset retirement owns its lifetime. */
    if (!NativeScanoutBindingCurrent(&candidate)) return VioGpuHostContextUnknown;
    *binding = candidate;
    return VioGpuHostContextConfirmed;
}

VIOGPU_HOST_CONTEXT_RESULT VioGpuAdapter::PageNativeAhb(UINT resourceId, ULONGLONG generation, UINT operation,
                                                       ULONGLONG offset, UINT length, UINT pattern, PVOID data)
{
    PAGED_CODE();
    if (!SupportsNativeAhbPaging() || generation == 0 ||
        generation != static_cast<ULONGLONG>(InterlockedCompareExchange64(&m_NativeContextResetGeneration, 0, 0)))
        return VioGpuHostContextNotSubmitted;
    const auto result = m_CtrlQueue.PageNativeAhbSynchronous(resourceId, operation, offset, length, pattern, data);
    return generation == static_cast<ULONGLONG>(InterlockedCompareExchange64(&m_NativeContextResetGeneration, 0, 0))
               ? result : VioGpuHostContextUnknown;
}

__declspec(code_seg(".text"))
BOOLEAN VioGpuAdapter::QueueNativeAhbOperation(UINT resourceId, ULONGLONG expectedResetGeneration, ULONGLONG sequence,
                                              BOOLEAN present, VIOGPU_NATIVE_AHB_COMPLETION completion, PVOID context, BOOLEAN refresh,
                                              const VIOGPU_SCANOUT_GEOMETRY *geometry)
{
    if (expectedResetGeneration == 0 ||
        expectedResetGeneration != static_cast<ULONGLONG>(InterlockedCompareExchange64(&m_NativeContextResetGeneration,
                                                                                       0, 0)) ||
        !virtio_is_feature_enabled(m_u64GuestFeatures, VIRTIO_GPU_F_NATIVE_AHB_V2) ||
        !virtio_is_feature_enabled(m_u64GuestFeatures, VIRTIO_GPU_F_NATIVE_AHB_RELEASE))
    {
        return FALSE;
    }
    return m_CtrlQueue.QueueNativeAhbOperation(resourceId, sequence, present, completion, context, refresh,
                                               geometry, SupportsNativeScanoutGeometry());
}
#endif

#pragma code_seg(push)
#pragma code_seg()
_IRQL_requires_max_(DISPATCH_LEVEL) BOOLEAN VioGpuAdapter::QueryNativeContextReadiness(_Out_ PGPU_CAPSET_DRM capset,
                                                                                       _Out_opt_ UINT *capsetVersion,
                                                                                       _Out_opt_ UINT *capsetSize,
                                                                                       _Out_opt_ ULONGLONG *resetGeneration)
{
    if (capset == NULL)
    {
        return FALSE;
    }

    RtlZeroMemory(capset, sizeof(*capset));
    if (capsetVersion != NULL)
    {
        *capsetVersion = 0;
    }
    if (capsetSize != NULL)
    {
        *capsetSize = 0;
    }
    if (resetGeneration != NULL)
    {
        *resetGeneration = 0;
    }

    BOOLEAN ready = FALSE;
    KIRQL oldIrql;
    KeAcquireSpinLock(&m_NativeContextReadinessLock, &oldIrql);
    LONG generation = InterlockedCompareExchange(&m_NativeContextGeneration, 0, 0);
    ULONGLONG currentResetGeneration = (ULONGLONG)InterlockedCompareExchange64(&m_NativeContextResetGeneration, 0, 0);
    const LONG observedState = InterlockedCompareExchange(&m_NativeContextState,
                                                          VioGpuNativeContextOffline,
                                                          VioGpuNativeContextOffline);
    ready = observedState == VioGpuNativeContextReady && m_NativeContextReadiness.Ready &&
            m_NativeContextReadiness.Generation == generation &&
            m_NativeContextReadiness.ResetGeneration == currentResetGeneration && currentResetGeneration != 0 &&
            m_CtrlQueue.IsSynchronousRequestsHealthy();
    if (!ready)
    {
        /* Readiness is six independent conditions but the caller only sees one
         * BOOLEAN, so a STATUS_DEVICE_NOT_READY out of QueryUmdPrivateInfo could not
         * be attributed to any of them.  Latch which ones failed. */
        LONG mask = 0;
        if (observedState != VioGpuNativeContextReady)
        {
            mask |= VIOGPU_READINESS_FAIL_STATE;
        }
        if (!m_NativeContextReadiness.Ready)
        {
            mask |= VIOGPU_READINESS_FAIL_NOT_PUBLISHED;
        }
        if (m_NativeContextReadiness.Generation != generation)
        {
            mask |= VIOGPU_READINESS_FAIL_GENERATION;
        }
        if (m_NativeContextReadiness.ResetGeneration != currentResetGeneration)
        {
            mask |= VIOGPU_READINESS_FAIL_RESET_GENERATION;
        }
        if (currentResetGeneration == 0)
        {
            mask |= VIOGPU_READINESS_FAIL_RESET_ZERO;
        }
        if (!m_CtrlQueue.IsSynchronousRequestsHealthy())
        {
            mask |= VIOGPU_READINESS_FAIL_SYNC_UNHEALTHY;
        }
        InterlockedExchange(&m_NativeReadinessFailMask, mask);
        InterlockedExchange(&m_NativeReadinessObservedState, observedState);
    }
    if (ready)
    {
        *capset = m_NativeContextReadiness.Capset;
        if (capsetVersion != NULL)
        {
            *capsetVersion = m_NativeContextReadiness.CapsetVersion;
        }
        if (capsetSize != NULL)
        {
            *capsetSize = m_NativeContextReadiness.CapsetSize;
        }
        if (resetGeneration != NULL)
        {
            *resetGeneration = m_NativeContextReadiness.ResetGeneration;
        }
        const LONG recheckedState = InterlockedCompareExchange(&m_NativeContextState,
                                                               VioGpuNativeContextOffline,
                                                               VioGpuNativeContextOffline);
        const LONG recheckedGeneration = InterlockedCompareExchange(&m_NativeContextGeneration, 0, 0);
        const ULONGLONG recheckedResetGeneration = (ULONGLONG)InterlockedCompareExchange64(&m_NativeContextResetGeneration,
                                                                                           0,
                                                                                           0);
        const BOOLEAN recheckedSyncHealthy = m_CtrlQueue.IsSynchronousRequestsHealthy();
        ready = recheckedState == VioGpuNativeContextReady && recheckedGeneration == generation &&
                recheckedResetGeneration == currentResetGeneration && recheckedSyncHealthy;
        if (!ready)
        {
            /* Attribute this refusal too.  The first sample latched nothing because it
             * passed, so without this the caller sees STATUS_DEVICE_NOT_READY with an
             * empty NativeReadinessFailMask and no way to tell which fact moved. */
            LONG recheckMask = VIOGPU_READINESS_FAIL_REVALIDATE;
            if (recheckedState != VioGpuNativeContextReady)
            {
                recheckMask |= VIOGPU_READINESS_FAIL_STATE;
            }
            if (recheckedGeneration != generation)
            {
                recheckMask |= VIOGPU_READINESS_FAIL_GENERATION;
            }
            if (recheckedResetGeneration != currentResetGeneration)
            {
                recheckMask |= VIOGPU_READINESS_FAIL_RESET_GENERATION;
            }
            if (recheckedResetGeneration == 0)
            {
                recheckMask |= VIOGPU_READINESS_FAIL_RESET_ZERO;
            }
            if (!recheckedSyncHealthy)
            {
                recheckMask |= VIOGPU_READINESS_FAIL_SYNC_UNHEALTHY;
            }
            InterlockedExchange(&m_NativeReadinessFailMask, recheckMask);
            InterlockedExchange(&m_NativeReadinessObservedState, recheckedState);
            RtlZeroMemory(capset, sizeof(*capset));
            if (capsetVersion != NULL)
            {
                *capsetVersion = 0;
            }
            if (capsetSize != NULL)
            {
                *capsetSize = 0;
            }
            if (resetGeneration != NULL)
            {
                *resetGeneration = 0;
            }
        }
    }
    KeReleaseSpinLock(&m_NativeContextReadinessLock, oldIrql);
    return ready;
}
#pragma code_seg(pop)

UINT VioGpuAdapter::AllocateNativeContextIdLocked(void)
{
    PAGED_CODE();

    UINT contextId = m_NextNativeContextId;
    if (contextId == 0 || contextId == MAXUINT)
    {
        return 0;
    }
    ++m_NextNativeContextId;
    return contextId;
}

#if defined(VIOGPU_NATIVE_CONTEXT)
PAGED_CODE_SEG_END

void VioGpuAdapter::Reconcile2DScanoutAfterResetLocked(void)
{
    ULONGLONG retiredGeneration = static_cast<ULONGLONG>(InterlockedCompareExchange64(&m_2DRetiredResetGeneration,
                                                                                      0,
                                                                                      0));
    if (m_2DScanoutResetGeneration != 0 && m_2DScanoutResetGeneration <= retiredGeneration)
    {
        m_2DScanoutResourceId = 0;
        m_2DScanoutUnknown = FALSE;
        m_2DScanoutResetGeneration = 0;
    }
}

VIOGPU_HOST_CONTEXT_RESULT VioGpuAdapter::FlushNativeScanout(_In_ UINT resourceId, _In_ UINT width, _In_ UINT height)
{
    PAGED_CODE();

    if (resourceId < VIOGPU_NATIVE_RESOURCE_ID_START || resourceId == MAXUINT || width == 0 || height == 0 ||
        KeGetCurrentIrql() != PASSIVE_LEVEL)
    {
        return VioGpuHostContextNotSubmitted;
    }
    if (static_cast<ULONGLONG>(InterlockedCompareExchange64(&m_NativeContextResetGeneration, 0, 0)) == 0)
    {
        return VioGpuHostContextNotSubmitted;
    }
    return m_CtrlQueue.FlushResourceSynchronous(resourceId, width, height, 0, 0, TRUE);
}

VIOGPU_HOST_CONTEXT_RESULT VioGpuAdapter::Flush2DResource(_In_ UINT resourceId,
                                                          _In_ UINT width,
                                                          _In_ UINT height,
                                                          _Inout_ VIOGPU_2D_RESOURCE_STATE *resourceState,
                                                          _Inout_ ULONGLONG *resourceResetGeneration)
{
    PAGED_CODE();

    if (resourceState == NULL || resourceResetGeneration == NULL || resourceId == 0 ||
        resourceId >= VIOGPU_NATIVE_RESOURCE_ID_START || width == 0 || height == 0 ||
        KeGetCurrentIrql() != PASSIVE_LEVEL)
    {
        return VioGpuHostContextNotSubmitted;
    }

    BOOLEAN retired = FALSE;
    if (!Reconcile2DResourceAfterReset(resourceState, resourceResetGeneration, &retired) ||
        !VioGpuResourceBackingAttached(*resourceState))
    {
        return VioGpuHostContextNotSubmitted;
    }

    ULONGLONG operationGeneration = static_cast<ULONGLONG>(InterlockedCompareExchange64(&m_NativeContextResetGeneration,
                                                                                        0,
                                                                                        0));
    if (operationGeneration == 0 || *resourceResetGeneration != operationGeneration)
    {
        return VioGpuHostContextNotSubmitted;
    }

    return m_CtrlQueue.FlushResourceSynchronous(resourceId, width, height, 0, 0);
}

NTSTATUS VioGpuAdapter::PublishPresentBlit(_In_ UINT width,
                                           _In_ UINT height,
                                           _In_ UINT sourcePitch,
                                           _In_reads_bytes_(payloadSize) const BYTE *payload,
                                           _In_ UINT payloadSize)
{
    PAGED_CODE();

    if (payload == NULL || width == 0 || height == 0 || KeGetCurrentIrql() != PASSIVE_LEVEL)
    {
        return STATUS_INVALID_PARAMETER;
    }

    if (m_pFrameBuf == NULL || m_FrameBufWidth == 0 || m_FrameBufHeight == 0)
    {
        return STATUS_DEVICE_NOT_READY;
    }

    const UINT scanoutWidth = m_FrameBufWidth;
    const UINT scanoutHeight = m_FrameBufHeight;
    if (width > MAXUINT / 4U || scanoutWidth > MAXUINT / 4U)
    {
        return STATUS_INVALID_PARAMETER;
    }

    const UINT copyBytes = width * 4U;
    if (sourcePitch < copyBytes || payloadSize / height < sourcePitch)
    {
        return STATUS_INVALID_PARAMETER;
    }

    m_pVioGpuDod->RecordDisplayValue(50, static_cast<LONG>(scanoutWidth));
    m_pVioGpuDod->RecordDisplayValue(51, static_cast<LONG>(scanoutHeight));

    /* A swapchain present is not necessarily a composed desktop frame. Giving
     * a smaller application surface ownership of scanout 0 places it at the
     * origin and leaves stale pixels to its right and below. Treat that common
     * case as a successful no-op so it neither corrupts the desktop nor makes
     * the UMD reopen the adapter and back off future full-desktop frames. */
    if (width != scanoutWidth || height != scanoutHeight)
    {
        m_pVioGpuDod->CountDisplayEvent(49);
        return STATUS_SUCCESS;
    }

    const UINT destinationPitch = scanoutWidth * 4U;
    if (m_pFrameBuf->GetSize() / scanoutHeight < destinationPitch)
    {
        return STATUS_INVALID_PARAMETER;
    }

    BYTE *destination = static_cast<BYTE *>(m_pFrameBuf->GetVirtualAddress());
    if (destination == NULL)
    {
        return STATUS_DEVICE_NOT_READY;
    }

    m_pVioGpuDod->CountDisplayEvent(38);

    /* Sample what actually arrived.  A frame can publish, transfer and flush
     * cleanly and still leave the screen black, because the pixels the caller
     * read back were never written.  Counting the non-black samples separates
     * "the frame did not reach the scanout" from "the frame was empty". */
    {
        const SIZE_T sampleSpan = static_cast<SIZE_T>(payloadSize);
        SIZE_T sampleOffset = 0;
        UINT sampled = 0;
        UINT nonBlack = 0;
        while (sampleOffset + 4 <= sampleSpan && sampled < 4096)
        {
            if (payload[sampleOffset] || payload[sampleOffset + 1] || payload[sampleOffset + 2])
            {
                ++nonBlack;
            }
            ++sampled;
            sampleOffset += 4096;
        }
        m_pVioGpuDod->RecordDisplayValue(47, static_cast<LONG>(nonBlack));
    }

    LARGE_INTEGER frequency = {0};
    const LONGLONG startTicks = KeQueryPerformanceCounter(&frequency).QuadPart;

    for (UINT row = 0; row < height; ++row)
    {
        RtlCopyMemory(destination + static_cast<SIZE_T>(row) * destinationPitch,
                      payload + static_cast<SIZE_T>(row) * sourcePitch,
                      copyBytes);
    }

    /* Re-assert the scanout on every published frame.  Caching the binding and
     * skipping the re-bind saved a command the host answers in well under the
     * millisecond this whole routine costs, and it made the display depend on
     * a cached id being right: when it was not, the frames still published and
     * still reported success while the scanout stayed on whatever was bound
     * before them, so the screen kept the firmware's image. Correctness here is
     * worth far more than the command. */
    const UINT resourceId = m_pFrameBuf->GetId();
    if (m_PublishedScanoutResourceId != resourceId)
    {
        if (!m_CtrlQueue.SetScanout(0, resourceId, scanoutWidth, scanoutHeight, 0, 0))
        {
            return STATUS_DEVICE_NOT_READY;
        }
        m_PublishedScanoutResourceId = resourceId;
    }
    RecordActiveScanout(resourceId, scanoutWidth, scanoutHeight);
    if (!m_CtrlQueue.TransferToHost2D(resourceId, 0, scanoutWidth, scanoutHeight, 0, 0) ||
        !m_CtrlQueue.ResFlush(resourceId, scanoutWidth, scanoutHeight, 0, 0))
    {
        return STATUS_DEVICE_NOT_READY;
    }

    const LONGLONG endTicks = KeQueryPerformanceCounter(NULL).QuadPart;
    if (frequency.QuadPart > 0 && endTicks > startTicks)
    {
        m_pVioGpuDod->RecordDisplayValue(45,
                                         static_cast<LONG>(((endTicks - startTicks) * 1000000LL) / frequency.QuadPart));
    }

    return STATUS_SUCCESS;
}

VIOGPU_HOST_CONTEXT_RESULT VioGpuAdapter::SetTargetTransform(ULONGLONG generation,
                                                             const VIOGPU_DISPLAY_TRANSFORM *transform)
{
    if (KeGetCurrentIrql() != PASSIVE_LEVEL || generation == 0 || !VioGpuValidDisplayTransform(transform))
    {
        return VioGpuHostContextNotSubmitted;
    }
    if (WaitScanoutLifecycle() != STATUS_SUCCESS)
    {
        return VioGpuHostContextUnknown;
    }
    Reconcile2DScanoutAfterResetLocked();
    m_PublishedScanoutResourceId = 0;
    const auto result = m_2DScanoutUnknown ? VioGpuHostContextUnknown
                                           : m_CtrlQueue.SetTargetTransform(generation, transform);
    if (result == VioGpuHostContextUnknown)
    {
        FailNativeContextAtAnyIrql(VioGpuNativeFailSiteTargetTransform);
    }
    KeReleaseMutex(&m_2DScanoutMutex, FALSE);
    return result;
}

VIOGPU_HOST_CONTEXT_RESULT VioGpuAdapter::SetResourceColor(_In_ const VIOGPU_SET_RESOURCE_COLOR *color)
{
    if (color == NULL || KeGetCurrentIrql() != PASSIVE_LEVEL)
    {
        return VioGpuHostContextNotSubmitted;
    }
    if (WaitScanoutLifecycle() != STATUS_SUCCESS)
    {
        return VioGpuHostContextUnknown;
    }
    Reconcile2DScanoutAfterResetLocked();
    VIOGPU_HOST_CONTEXT_RESULT result = m_2DScanoutUnknown ? VioGpuHostContextUnknown
                                                           : m_CtrlQueue.SetResourceColor(color);
    if (result == VioGpuHostContextUnknown)
    {
        FailNativeContextAtAnyIrql(VioGpuNativeFailSiteResourceColor);
    }
    KeReleaseMutex(&m_2DScanoutMutex, FALSE);
    return result;
}

VIOGPU_HOST_CONTEXT_RESULT VioGpuAdapter::PresentColorResource(_In_ const VIOGPU_SET_RESOURCE_COLOR *color,
                                                               UINT width,
                                                               UINT height,
                                                               ULONGLONG resetGeneration,
                                                               BOOLEAN nativeAhb)
{
    if (color == NULL || KeGetCurrentIrql() != PASSIVE_LEVEL || width == 0 || height == 0 || resetGeneration == 0)
    {
        return VioGpuHostContextNotSubmitted;
    }
    if (WaitScanoutLifecycle() != STATUS_SUCCESS)
    {
        return VioGpuHostContextUnknown;
    }
    Reconcile2DScanoutAfterResetLocked();
    const ULONGLONG currentGeneration = static_cast<ULONGLONG>(InterlockedCompareExchange64(&m_NativeContextResetGeneration,
                                                                                            0,
                                                                                            0));
    if (m_2DScanoutUnknown || currentGeneration != resetGeneration)
    {
        KeReleaseMutex(&m_2DScanoutMutex, FALSE);
        return VioGpuHostContextNotSubmitted;
    }
    /* Metadata, binding and pixel publication share one scanout lifecycle. Host
     * RESOURCE_FLUSH completes only after every native reader fence retires. */
    m_PublishedScanoutResourceId = 0;
    VIOGPU_HOST_CONTEXT_RESULT result = m_CtrlQueue.SetResourceColor(color);
    if (result == VioGpuHostContextConfirmed)
    {
        result = m_CtrlQueue.SetScanoutSynchronous(0, color->resource_id, width, height, 0, 0);
    }
    if (result == VioGpuHostContextConfirmed && !nativeAhb)
    {
        result = m_CtrlQueue.TransferToHost2DSynchronous(color->resource_id, 0, width, height, 0, 0);
    }
    if (result == VioGpuHostContextConfirmed)
    {
        result = m_CtrlQueue.FlushResourceSynchronous(color->resource_id, width, height, 0, 0);
    }
    if (result == VioGpuHostContextConfirmed)
    {
        m_2DScanoutResourceId = color->resource_id;
        m_2DScanoutResetGeneration = resetGeneration;
        RecordActiveScanout(color->resource_id, width, height, TRUE, FALSE, nativeAhb);
    }
    else if (result == VioGpuHostContextUnknown)
    {
        m_2DScanoutUnknown = TRUE;
        m_2DScanoutResetGeneration = resetGeneration;
        FailNativeContextAtAnyIrql(VioGpuNativeFailSitePresentColor);
    }
    KeReleaseMutex(&m_2DScanoutMutex, FALSE);
    return result;
}

VIOGPU_HOST_CONTEXT_RESULT VioGpuAdapter::Set2DScanout(_In_ UINT scanoutId,
                                                       _In_ UINT resourceId,
                                                       _In_ UINT width,
                                                       _In_ UINT height,
                                                       _Out_ UINT *previousResourceId,
                                                       _In_opt_ const VIOGPU_PRIMARY_SCANOUT_LAYOUT *layout,
                                                       _In_ BOOLEAN nativeResource,
                                                       _In_ BOOLEAN nativeAhb)
{
    /* A native scanout names the owning context's own allocation, which lives
     * above the 2D id range and always carries a blob layout. */
    const BOOLEAN resourceIdValid = resourceId == 0 ? !nativeResource && width == 0 && height == 0
                                    : nativeResource
                                        ? resourceId >= VIOGPU_NATIVE_RESOURCE_ID_START && resourceId != MAXUINT &&
                                              layout != NULL && width != 0 && height != 0
                                        : resourceId < VIOGPU_NATIVE_RESOURCE_ID_START && width != 0 && height != 0;
    if (previousResourceId == NULL || scanoutId >= VIRTIO_GPU_MAX_SCANOUTS ||
        (layout != NULL && (resourceId == 0 || layout->Width != width || layout->Height != height)) ||
        !resourceIdValid || KeGetCurrentIrql() != PASSIVE_LEVEL)
    {
        return VioGpuHostContextNotSubmitted;
    }
    *previousResourceId = 0;

#if defined(VIOGPU_NATIVE_CONTEXT)
    VioGpuDod::NativePublicationScope publication(m_pVioGpuDod, SupportsNativeBlt());
#endif
    NTSTATUS status = WaitScanoutLifecycle();
    if (status != STATUS_SUCCESS)
    {
        return VioGpuHostContextUnknown;
    }
    Reconcile2DScanoutAfterResetLocked();
    *previousResourceId = m_2DScanoutResourceId;
    if (m_2DScanoutUnknown)
    {
        KeReleaseMutex(&m_2DScanoutMutex, FALSE);
        return VioGpuHostContextUnknown;
    }

    ULONGLONG operationGeneration = static_cast<ULONGLONG>(InterlockedCompareExchange64(&m_NativeContextResetGeneration,
                                                                                        0,
                                                                                        0));
    if (operationGeneration == 0)
    {
        KeReleaseMutex(&m_2DScanoutMutex, FALSE);
        return VioGpuHostContextNotSubmitted;
    }

    m_PublishedScanoutResourceId = 0;
    VIOGPU_HOST_CONTEXT_RESULT result = layout != NULL ? m_CtrlQueue.SetScanoutBlobSynchronous(scanoutId,
                                                                                               resourceId,
                                                                                               layout,
                                                                                               nativeResource)
                                                       : m_CtrlQueue.SetScanoutSynchronous(scanoutId,
                                                                                           resourceId,
                                                                                           width,
                                                                                           height,
                                                                                           0,
                                                                                           0);
    if (result == VioGpuHostContextConfirmed)
    {
        RecordActiveScanout(resourceId, width, height, layout != NULL, nativeResource, nativeAhb);
        m_2DScanoutResourceId = resourceId;
        m_2DScanoutResetGeneration = resourceId == 0 ? 0 : operationGeneration;
#if defined(VIOGPU_NATIVE_CONTEXT)
        if (resourceId == 0) m_pVioGpuDod->ForgetNativeBltScanout(0, operationGeneration);
#endif
    }
    else if (result == VioGpuHostContextUnknown)
    {
        RecordActiveScanout(0, 0, 0);
        m_2DScanoutUnknown = TRUE;
        m_2DScanoutResetGeneration = operationGeneration;
        FailNativeContextAtAnyIrql(VioGpuNativeFailSiteScanout2DSet);
    }
    KeReleaseMutex(&m_2DScanoutMutex, FALSE);
    return result;
}

VIOGPU_HOST_CONTEXT_RESULT VioGpuAdapter::Detach2DScanoutResource(_In_ UINT resourceId, _Out_ BOOLEAN *detached)
{
    if (detached == NULL || resourceId == 0 || resourceId >= VIOGPU_NATIVE_RESOURCE_ID_START ||
        KeGetCurrentIrql() != PASSIVE_LEVEL)
    {
        return VioGpuHostContextNotSubmitted;
    }
    *detached = FALSE;

#if defined(VIOGPU_NATIVE_CONTEXT)
    VioGpuDod::NativePublicationScope publication(m_pVioGpuDod, SupportsNativeBlt());
#endif
    NTSTATUS status = WaitScanoutLifecycle();
    if (status != STATUS_SUCCESS)
    {
        return VioGpuHostContextUnknown;
    }
    Reconcile2DScanoutAfterResetLocked();
    if (m_2DScanoutUnknown)
    {
        KeReleaseMutex(&m_2DScanoutMutex, FALSE);
        return VioGpuHostContextUnknown;
    }
    if (m_2DScanoutResourceId != resourceId)
    {
        *detached = TRUE;
        KeReleaseMutex(&m_2DScanoutMutex, FALSE);
        return VioGpuHostContextConfirmed;
    }

    ULONGLONG operationGeneration = static_cast<ULONGLONG>(InterlockedCompareExchange64(&m_NativeContextResetGeneration,
                                                                                        0,
                                                                                        0));
    if (operationGeneration == 0)
    {
        KeReleaseMutex(&m_2DScanoutMutex, FALSE);
        return VioGpuHostContextNotSubmitted;
    }

    m_PublishedScanoutResourceId = 0;
    RecordActiveScanout(0, 0, 0);
    VIOGPU_HOST_CONTEXT_RESULT result = m_CtrlQueue.SetScanoutSynchronous(0, 0, 0, 0, 0, 0);
    if (result == VioGpuHostContextConfirmed)
    {
#if defined(VIOGPU_NATIVE_CONTEXT)
        // Only this branch actually detached the current scanout.
        m_pVioGpuDod->ForgetNativeBltScanout(0, operationGeneration);
#endif
        m_2DScanoutResourceId = 0;
        m_2DScanoutResetGeneration = 0;
        *detached = TRUE;
    }
    else if (result == VioGpuHostContextUnknown)
    {
        m_2DScanoutUnknown = TRUE;
        m_2DScanoutResetGeneration = operationGeneration;
        FailNativeContextAtAnyIrql(VioGpuNativeFailSiteScanout2DDetach);
    }
    KeReleaseMutex(&m_2DScanoutMutex, FALSE);
    return result;
}

BOOLEAN VioGpuAdapter::Query2DScanoutResource(_In_ UINT resourceId, _Out_ BOOLEAN *active)
{
    if (active == NULL || resourceId == 0 || resourceId >= VIOGPU_NATIVE_RESOURCE_ID_START ||
        KeGetCurrentIrql() != PASSIVE_LEVEL)
    {
        return FALSE;
    }
    *active = FALSE;

    NTSTATUS status = WaitScanoutLifecycle();
    if (status != STATUS_SUCCESS)
    {
        return FALSE;
    }
    Reconcile2DScanoutAfterResetLocked();
    BOOLEAN valid = !m_2DScanoutUnknown;
    if (valid)
    {
        *active = m_2DScanoutResourceId == resourceId;
    }
    KeReleaseMutex(&m_2DScanoutMutex, FALSE);
    return valid;
}

PAGED_CODE_SEG_BEGIN

UINT VioGpuAdapter::Allocate2DResourceId(void)
{
    PAGED_CODE();

    if (KeGetCurrentIrql() != PASSIVE_LEVEL || !m_CtrlQueue.IsSynchronousRequestsHealthy())
    {
        return 0;
    }
    UINT resourceId = m_Idr.GetId();
    return resourceId < VIOGPU_NATIVE_RESOURCE_ID_START ? resourceId : 0;
}

BOOLEAN VioGpuAdapter::Release2DResourceId(_In_ UINT resourceId)
{
    PAGED_CODE();

    if (KeGetCurrentIrql() != PASSIVE_LEVEL || resourceId == 0 || resourceId >= VIOGPU_NATIVE_RESOURCE_ID_START)
    {
        return FALSE;
    }
    m_Idr.PutId(resourceId);
    return TRUE;
}

/* Both guest-blob and Native AHB creation can lose the synchronous ownership
 * epoch after the host has replied. Keep one escalation call site so the
 * failure-site census remains bijective while preserving the same fail-closed
 * adapter latch for either backing mode. */
static VOID FailNative2DCreateAtAnyIrql(_In_ VioGpuAdapter *adapter)
{
    adapter->FailNativeContextAtAnyIrql(VioGpuNativeFailSiteBacking2DCreate);
}

VIOGPU_HOST_CONTEXT_RESULT VioGpuAdapter::Create2DResourceBacking(_In_ UINT resourceId,
                                                                  _In_ UINT format,
                                                                  _In_ UINT width,
                                                                  _In_ UINT height,
                                                                  _In_ SIZE_T backingSize,
                                                                  _In_reads_(entryCount) const GPU_MEM_ENTRY *entries,
                                                                  _In_ UINT entryCount,
                                                                  _Inout_ VIOGPU_2D_RESOURCE_STATE *resourceState,
                                                                  _Inout_ ULONGLONG *resourceResetGeneration,
                                                                  _In_ BOOLEAN guestBlob,
                                                                  _In_ BOOLEAN nativeAhb,
                                                                  _Out_opt_ VIOGPU_PRIMARY_SCANOUT_LAYOUT *nativeLayout)
{
    PAGED_CODE();

    if (resourceState == NULL || resourceResetGeneration == NULL || resourceId == 0 ||
        resourceId >= VIOGPU_NATIVE_RESOURCE_ID_START || width == 0 || height == 0 ||
        (!nativeAhb && backingSize == 0) ||
        backingSize > MAXULONG || (backingSize & (PAGE_SIZE - 1)) != 0 ||
        (!nativeAhb && (entries == NULL || entryCount == 0)) || (nativeAhb && (entries != NULL || entryCount != 0)) ||
        (!nativeAhb && *resourceState != VioGpu2DResourceNone && *resourceState != VioGpu2DResourceCreated) ||
        (nativeAhb && *resourceState != VioGpu2DResourceNone) ||
        KeGetCurrentIrql() != PASSIVE_LEVEL)
    {
        return VioGpuHostContextNotSubmitted;
    }

    ULONGLONG operationGeneration = static_cast<ULONGLONG>(InterlockedCompareExchange64(&m_NativeContextResetGeneration,
                                                                                        0,
                                                                                        0));
    if (operationGeneration == 0 ||
        (*resourceState == VioGpu2DResourceNone ? *resourceResetGeneration != 0
                                                : *resourceResetGeneration != operationGeneration))
    {
        return VioGpuHostContextNotSubmitted;
    }

    if (nativeAhb)
    {
        if (guestBlob || nativeLayout == NULL || !virtio_is_feature_enabled(m_u64GuestFeatures, VIRTIO_GPU_F_RESOURCE_BLOB) ||
            !virtio_is_feature_enabled(m_u64GuestFeatures, VIRTIO_GPU_F_NATIVE_AHB_RELEASE) ||
            (backingSize == 0 && !virtio_is_feature_enabled(m_u64GuestFeatures, VIRTIO_GPU_F_NATIVE_AHB_V2)))
        {
            return VioGpuHostContextNotSubmitted;
        }
        VIOGPU_HOST_CONTEXT_RESULT result = m_CtrlQueue.CreateNativeAhbBlobSynchronous(resourceId,
                                                                                        backingSize,
                                                                                        width,
                                                                                        height,
                                                                                        format,
                                                                                        virtio_is_feature_enabled(m_u64GuestFeatures,
                                                                                                                  VIRTIO_GPU_F_NATIVE_AHB_V2),
                                                                                        nativeLayout);
        if (result == VioGpuHostContextConfirmed)
        {
            if (nativeLayout->Width != width || nativeLayout->Height != height || nativeLayout->Format != format ||
                nativeLayout->BackingSize == 0 || (backingSize != 0 && nativeLayout->BackingSize > backingSize) ||
                static_cast<ULONGLONG>(nativeLayout->Stride) < static_cast<ULONGLONG>(width) * 4 ||
                !VioGpuGuestScanoutBoundsValid(nativeLayout->Width,
                                                nativeLayout->Height,
                                                nativeLayout->Stride,
                                                nativeLayout->BackingSize))
            {
                result = VioGpuHostContextRejected;
            }
        }
        if (result == VioGpuHostContextConfirmed)
        {
            *resourceState = VioGpu2DResourceNativeAhbBackingAttached;
            *resourceResetGeneration = operationGeneration;
            if (static_cast<ULONGLONG>(InterlockedCompareExchange64(&m_NativeContextResetGeneration, 0, 0)) !=
                operationGeneration)
            {
                result = VioGpuHostContextUnknown;
            }
        }
        if (result == VioGpuHostContextUnknown)
        {
            *resourceState = VioGpu2DResourceUnknown;
            *resourceResetGeneration = operationGeneration;
            FailNative2DCreateAtAnyIrql(this);
        }
        return result;
    }

    if (guestBlob)
    {
        if (*resourceState != VioGpu2DResourceNone ||
            !virtio_is_feature_enabled(m_u64GuestFeatures, VIRTIO_GPU_F_RESOURCE_BLOB))
        {
            return VioGpuHostContextNotSubmitted;
        }
        VIOGPU_HOST_CONTEXT_RESULT result = m_CtrlQueue.CreateGuestBlobSynchronous(resourceId,
                                                                                   backingSize,
                                                                                   entries,
                                                                                   entryCount);
        if (result == VioGpuHostContextConfirmed)
        {
            *resourceState = VioGpu2DResourceGuestBlobBackingAttached;
            *resourceResetGeneration = operationGeneration;
            if (static_cast<ULONGLONG>(InterlockedCompareExchange64(&m_NativeContextResetGeneration, 0, 0)) !=
                operationGeneration)
            {
                result = VioGpuHostContextUnknown;
            }
        }
        if (result == VioGpuHostContextUnknown)
        {
            *resourceState = VioGpu2DResourceUnknown;
            *resourceResetGeneration = operationGeneration;
            FailNative2DCreateAtAnyIrql(this);
        }
        return result;
    }

    VIOGPU_HOST_CONTEXT_RESULT result = VioGpuHostContextConfirmed;
    if (*resourceState == VioGpu2DResourceNone)
    {
        result = m_CtrlQueue.CreateResource2DSynchronous(resourceId, format, width, height);
        if (result != VioGpuHostContextConfirmed)
        {
            if (result == VioGpuHostContextUnknown)
            {
                *resourceState = VioGpu2DResourceUnknown;
                *resourceResetGeneration = operationGeneration;
                FailNativeContextAtAnyIrql(VioGpuNativeFailSiteBacking2DAttach);
            }
            return result;
        }
        *resourceState = VioGpu2DResourceCreated;
        *resourceResetGeneration = operationGeneration;
    }

    result = m_CtrlQueue.AttachBackingSynchronous(resourceId, entries, entryCount);
    if (result != VioGpuHostContextConfirmed)
    {
        if (result != VioGpuHostContextUnknown)
        {
            VIOGPU_HOST_CONTEXT_RESULT rollback = m_CtrlQueue.UnrefResourceSynchronous(resourceId);
            if (rollback == VioGpuHostContextConfirmed)
            {
                *resourceState = VioGpu2DResourceNone;
                *resourceResetGeneration = 0;
                return result;
            }
            if (rollback == VioGpuHostContextNotSubmitted)
            {
                return result;
            }
        }
        *resourceState = VioGpu2DResourceUnknown;
        *resourceResetGeneration = operationGeneration;
        FailNativeContextAtAnyIrql(VioGpuNativeFailSiteBacking2DRollback);
        return VioGpuHostContextUnknown;
    }
    *resourceState = VioGpu2DResourceBackingAttached;
    *resourceResetGeneration = operationGeneration;

    ULONGLONG completedGeneration = static_cast<ULONGLONG>(InterlockedCompareExchange64(&m_NativeContextResetGeneration,
                                                                                        0,
                                                                                        0));
    if (completedGeneration != operationGeneration)
    {
        *resourceState = VioGpu2DResourceUnknown;
        *resourceResetGeneration = operationGeneration;
        FailNativeContextAtAnyIrql(VioGpuNativeFailSiteBacking2DGeneration);
        return VioGpuHostContextUnknown;
    }
    return VioGpuHostContextConfirmed;
}

VIOGPU_HOST_CONTEXT_RESULT VioGpuAdapter::MapNativeAhbBlob(_In_ UINT resourceId,
                                                           _In_ ULONGLONG offset,
                                                           _In_ SIZE_T length,
                                                           _Out_ BOOLEAN *hostMapped,
                                                           _Outptr_result_bytebuffer_(length) PVOID *address)
{
    PAGED_CODE();

    if (hostMapped == NULL || address == NULL || !IsStandard2DResourceId(resourceId) || length == 0 ||
        length > MAXULONG || (length & (PAGE_SIZE - 1)) != 0 || (offset & (PAGE_SIZE - 1)) != 0 ||
        KeGetCurrentIrql() != PASSIVE_LEVEL)
    {
        return VioGpuHostContextNotSubmitted;
    }
    *hostMapped = FALSE;
    *address = NULL;

    VIOGPU_HOST_CONTEXT_RESULT result = m_CtrlQueue.MapBlobSynchronous(resourceId, offset);
    if (result != VioGpuHostContextConfirmed)
    {
        return result;
    }
    *hostMapped = TRUE;

    NTSTATUS mapStatus = m_PciResources.MapHostVisibleAddress(offset, length, address);
    if (!NT_SUCCESS(mapStatus) || *address == NULL)
    {
        /* MapApertureAllocation owns the whole create/map transaction.  Leave
         * the confirmed resource-level mapping live here so its single
         * Destroy2DResource rollback emits exactly one UNMAP_BLOB followed by
         * RESOURCE_UNREF.  Unmapping in both layers would submit UNMAP_BLOB
         * twice and crosvm quite correctly rejects the second request. */
        *address = NULL;
        return VioGpuHostContextNotSubmitted;
    }
    return VioGpuHostContextConfirmed;
}

VIOGPU_HOST_CONTEXT_RESULT VioGpuAdapter::UnmapNativeAhbBlob(_In_ UINT resourceId)
{
    PAGED_CODE();

    if (!IsStandard2DResourceId(resourceId) || KeGetCurrentIrql() != PASSIVE_LEVEL)
    {
        return VioGpuHostContextNotSubmitted;
    }
    /* CPciResources keeps one suffix mapping for all users and releases it at
     * PCI close; the resource-level UNMAP is the operation that removes the
     * crosvm stage-2 mapping and must complete before RESOURCE_UNREF. */
    return m_CtrlQueue.UnmapBlobSynchronous(resourceId);
}

VIOGPU_HOST_CONTEXT_RESULT VioGpuAdapter::Destroy2DResource(_In_ UINT resourceId,
                                                            _Inout_ VIOGPU_2D_RESOURCE_STATE *resourceState,
                                                            _Inout_ ULONGLONG *resourceResetGeneration,
                                                            _Out_ BOOLEAN *released,
                                                            _In_ BOOLEAN retainIfBusy)
{
    PAGED_CODE();

    if (released == NULL)
    {
        if (m_pVioGpuDod != NULL)
            m_pVioGpuDod->RecordNative2DDestroyFailure(VioGpu2DDestroyArguments, resourceId, MAXULONG, 0, 0,
                                                     VioGpuHostContextNotSubmitted);
        return VioGpuHostContextNotSubmitted;
    }
    *released = FALSE;
    if (resourceState == NULL || resourceResetGeneration == NULL || resourceId == 0 ||
        resourceId >= VIOGPU_NATIVE_RESOURCE_ID_START || KeGetCurrentIrql() != PASSIVE_LEVEL)
    {
        if (m_pVioGpuDod != NULL)
            m_pVioGpuDod->RecordNative2DDestroyFailure(VioGpu2DDestroyArguments, resourceId, MAXULONG, 0, 0,
                                                     VioGpuHostContextNotSubmitted);
        return VioGpuHostContextNotSubmitted;
    }
#if defined(VIOGPU_NATIVE_CONTEXT)
    // Mandatory paging teardown waits only for a host publication, never for
    // FlipApply (which can be waiting for a producer that needs this paging).
    VioGpuDod::NativePublicationScope publication(m_pVioGpuDod, SupportsNativeBlt());
#endif
    auto recordFailure = [&](ULONG stage, VIOGPU_HOST_CONTEXT_RESULT result) {
        if (m_pVioGpuDod != NULL)
            m_pVioGpuDod->RecordNative2DDestroyFailure(
                stage, resourceId, static_cast<ULONG>(*resourceState), *resourceResetGeneration,
                static_cast<ULONGLONG>(InterlockedCompareExchange64(&m_NativeContextResetGeneration, 0, 0)), result);
    };
    const ULONGLONG originalResourceEpoch = *resourceResetGeneration;
    BOOLEAN retired = FALSE;
    if (!Reconcile2DResourceAfterReset(resourceState, resourceResetGeneration, &retired))
    {
        recordFailure(VioGpu2DDestroyReconcile, VioGpuHostContextNotSubmitted);
        return VioGpuHostContextNotSubmitted;
    }
    if (*resourceState == VioGpu2DResourceNone)
    {
#if defined(VIOGPU_NATIVE_CONTEXT)
        if (originalResourceEpoch != 0) m_pVioGpuDod->ForgetNativeBltScanout(resourceId, originalResourceEpoch);
#endif
        *released = TRUE;
        return VioGpuHostContextConfirmed;
    }
    if (*resourceState == VioGpu2DResourceUnknown ||
        (*resourceState != VioGpu2DResourceCreated && !VioGpuResourceBackingAttached(*resourceState)))
    {
        recordFailure(VioGpu2DDestroyLedger, VioGpuHostContextUnknown);
        FailNativeContextAtAnyIrql(VioGpuNativeFailSiteDestroy2DPreexisting);
        return VioGpuHostContextUnknown;
    }

    ULONGLONG operationGeneration = static_cast<ULONGLONG>(InterlockedCompareExchange64(&m_NativeContextResetGeneration,
                                                                                        0,
                                                                                        0));
    if (operationGeneration == 0 || *resourceResetGeneration != operationGeneration)
    {
        recordFailure(VioGpu2DDestroyLedger, VioGpuHostContextUnknown);
        *resourceState = VioGpu2DResourceUnknown;
        FailNativeContextAtAnyIrql(VioGpuNativeFailSiteDestroy2DGeneration);
        return VioGpuHostContextUnknown;
    }

    /* Native AHB resources are mapped through the host BAR rather than guest
     * backing.  crosvm rejects UNREF while that mapping is live, so make the
     * resource-level UNMAP part of the same synchronous destruction transaction
     * and fail closed if it cannot be acknowledged. */
    VIOGPU_HOST_CONTEXT_RESULT result = VioGpuHostContextConfirmed;
    ULONG failureStage = VioGpu2DDestroyUnref;
    if (VioGpuResourceNativeAhbMapped(*resourceState))
    {
        result = m_CtrlQueue.UnmapBlobSynchronous(resourceId);
        failureStage = VioGpu2DDestroyUnmap;
    }
    if (result == VioGpuHostContextConfirmed)
    {
        result = m_CtrlQueue.UnrefResourceSynchronous(resourceId);
        failureStage = VioGpu2DDestroyUnref;
    }
    if (result != VioGpuHostContextConfirmed)
        recordFailure(failureStage, result);
    if (result == VioGpuHostContextConfirmed)
    {
#if defined(VIOGPU_NATIVE_CONTEXT)
        m_pVioGpuDod->ForgetNativeBltScanout(resourceId, operationGeneration);
#endif
        *resourceState = VioGpu2DResourceNone;
        *resourceResetGeneration = 0;
        *released = TRUE;
    }
    else if (retainIfBusy && result == VioGpuHostContextRejected)
    {
        /* Checked Native AHB UNREF refuses live importer/display ownership.
         * Keep the ledger and retry after its last lease has retired. */
        return result;
    }
    else if (result == VioGpuHostContextUnknown || result == VioGpuHostContextRejected)
    {
        *resourceState = VioGpu2DResourceUnknown;
        FailNativeContextAtAnyIrql(VioGpuNativeFailSiteDestroy2DUnref);
        return VioGpuHostContextUnknown;
    }
    return result;
}

BOOLEAN VioGpuAdapter::Reconcile2DResourceAfterReset(_Inout_ VIOGPU_2D_RESOURCE_STATE *resourceState,
                                                     _Inout_ ULONGLONG *resourceResetGeneration,
                                                     _Out_ BOOLEAN *retired)
{
    PAGED_CODE();

    if (resourceState == NULL || resourceResetGeneration == NULL || retired == NULL ||
        KeGetCurrentIrql() != PASSIVE_LEVEL)
    {
        return FALSE;
    }
    *retired = FALSE;
    if (*resourceState == VioGpu2DResourceNone)
    {
        return *resourceResetGeneration == 0;
    }
    if (*resourceResetGeneration == 0)
    {
        return FALSE;
    }

    ULONGLONG retiredGeneration = static_cast<ULONGLONG>(InterlockedCompareExchange64(&m_2DRetiredResetGeneration,
                                                                                      0,
                                                                                      0));
    if (*resourceResetGeneration <= retiredGeneration)
    {
        *resourceState = VioGpu2DResourceNone;
        *resourceResetGeneration = 0;
        *retired = TRUE;
    }
    return TRUE;
}

BOOLEAN VioGpuAdapter::IsNativeContextResetRetired(_In_ ULONGLONG resetGeneration)
{
    PAGED_CODE();

    if (resetGeneration == 0 || KeGetCurrentIrql() != PASSIVE_LEVEL)
    {
        return FALSE;
    }

    ULONGLONG retiredGeneration = static_cast<ULONGLONG>(InterlockedCompareExchange64(&m_2DRetiredResetGeneration,
                                                                                      0,
                                                                                      0));
    return retiredGeneration != 0 && resetGeneration <= retiredGeneration;
}

VIOGPU_HOST_CONTEXT_RESULT VioGpuAdapter::Present2DResource(_In_ UINT resourceId,
                                                            _In_ ULONGLONG offset,
                                                            _In_ UINT width,
                                                            _In_ UINT height,
                                                            _In_ UINT x,
                                                            _In_ UINT y,
                                                            _Inout_ VIOGPU_2D_RESOURCE_STATE *resourceState,
                                                            _Inout_ ULONGLONG *resourceResetGeneration)
{
    PAGED_CODE();

    if (resourceState == NULL || resourceResetGeneration == NULL || resourceId == 0 ||
        resourceId >= VIOGPU_NATIVE_RESOURCE_ID_START || width == 0 || height == 0 || x > MAXUINT - width ||
        y > MAXUINT - height || KeGetCurrentIrql() != PASSIVE_LEVEL)
    {
        return VioGpuHostContextNotSubmitted;
    }

    BOOLEAN retired = FALSE;
    if (!Reconcile2DResourceAfterReset(resourceState, resourceResetGeneration, &retired) ||
        !VioGpuResourceBackingAttached(*resourceState))
    {
        return VioGpuHostContextNotSubmitted;
    }

    ULONGLONG operationGeneration = static_cast<ULONGLONG>(InterlockedCompareExchange64(&m_NativeContextResetGeneration,
                                                                                        0,
                                                                                        0));
    if (operationGeneration == 0 || *resourceResetGeneration != operationGeneration)
    {
        return VioGpuHostContextNotSubmitted;
    }

    LARGE_INTEGER frequency = {0};
    m_pVioGpuDod->RecordDisplayValue(63, static_cast<LONG>(resourceId));
    KeQueryPerformanceCounter(&frequency);
    VIOGPU_HOST_CONTEXT_RESULT result = VioGpuHostContextConfirmed;
    if (*resourceState != VioGpu2DResourceGuestBlobBackingAttached &&
        !VioGpuResourceNativeAhb(*resourceState))
    {
        m_pVioGpuDod->RecordDisplayValue(52, 1);
        m_pVioGpuDod->CountDisplayEvent(53);
        const LONGLONG transferStart = KeQueryPerformanceCounter(NULL).QuadPart;
        result = m_CtrlQueue.TransferToHost2DSynchronous(resourceId, offset, width, height, x, y);
        const LONGLONG transferEnd = KeQueryPerformanceCounter(NULL).QuadPart;
        LONG transferUsec = 0;
        if (frequency.QuadPart > 0 && transferEnd > transferStart)
        {
            const LONGLONG usec = ((transferEnd - transferStart) * 1000000LL) / frequency.QuadPart;
            transferUsec = static_cast<LONG>(usec > MAXLONG ? MAXLONG : usec);
        }
        m_pVioGpuDod->RecordDisplayValue(55, transferUsec);
        m_pVioGpuDod->RecordDisplayMaximum(56, transferUsec);
        m_pVioGpuDod->RecordDisplayValue(57, static_cast<LONG>(result));
        m_pVioGpuDod->CountDisplayEvent(54);
    }
    if (result == VioGpuHostContextConfirmed)
    {
        m_pVioGpuDod->RecordDisplayValue(52, 2);
        m_pVioGpuDod->CountDisplayEvent(58);
        const LONGLONG flushStart = KeQueryPerformanceCounter(&frequency).QuadPart;
        result = m_CtrlQueue.FlushResourceSynchronous(resourceId, width, height, x, y);
        const LONGLONG flushEnd = KeQueryPerformanceCounter(NULL).QuadPart;
        LONG flushUsec = 0;
        if (frequency.QuadPart > 0 && flushEnd > flushStart)
        {
            const LONGLONG usec = ((flushEnd - flushStart) * 1000000LL) / frequency.QuadPart;
            flushUsec = static_cast<LONG>(usec > MAXLONG ? MAXLONG : usec);
        }
        m_pVioGpuDod->RecordDisplayValue(60, flushUsec);
        m_pVioGpuDod->RecordDisplayMaximum(61, flushUsec);
        m_pVioGpuDod->RecordDisplayValue(62, static_cast<LONG>(result));
        m_pVioGpuDod->CountDisplayEvent(59);
    }
    if (result == VioGpuHostContextConfirmed && offset == 0 && x == 0 && y == 0 &&
        static_cast<UINT>(InterlockedCompareExchange(&m_ActiveScanoutResourceId, 0, 0)) == resourceId &&
        static_cast<UINT>(InterlockedCompareExchange(&m_ActiveScanoutWidth, 0, 0)) == width &&
        static_cast<UINT>(InterlockedCompareExchange(&m_ActiveScanoutHeight, 0, 0)) == height)
    {
        /* Every scheduled update transfers and flushes the complete primary.
         * Polling the same unchanged backing at each vblank only competes
         * with those updates on the control queue. Keep legacy refresh until
         * this binding has actually completed such a Present. */
        InterlockedExchange(&m_ExplicitPresentResourceId, static_cast<LONG>(resourceId));
    }
    m_pVioGpuDod->RecordDisplayValue(52, 0);
    if (result == VioGpuHostContextUnknown)
    {
        /* An unanswered 2D round trip has already poisoned the synchronous
         * queue inside SubmitSynchronousLocked, which is the safety this path
         * actually needs: the device still owns that descriptor and no further
         * synchronous request can reuse it.  Failing the whole native context
         * on top of that was measured to be terminal.  It latches the hardware
         * reset gate, whose only transition back to VioGpuHardwareActive lives
         * in SetPowerState's recovery arm, so nothing at runtime reopens it;
         * every later present then returns STATUS_DEVICE_NOT_READY and dxgkrnl
         * spins on a packet it can never retire.  It also takes the render
         * engine down with it, although the render path shares nothing with
         * this descriptor.  Mark the resource unknown, count the event, and
         * leave Direct3D and Vulkan running. */
        *resourceState = VioGpu2DResourceUnknown;
        if (m_pVioGpuDod != NULL)
        {
            m_pVioGpuDod->RecordUnansweredPresentRoundTrip();
        }
    }
    return result;
}

UINT VioGpuAdapter::AllocateNativeResourceIdLocked(void)
{
    PAGED_CODE();

    UINT resourceId = m_NextNativeResourceId;
    if (resourceId < VIOGPU_NATIVE_RESOURCE_ID_START || resourceId == MAXUINT)
    {
        return 0;
    }
    ++m_NextNativeResourceId;
    return resourceId;
}

UINT VioGpuAdapter::AllocateNativeResourceId(_In_ ULONGLONG expectedResetGeneration)
{
    PAGED_CODE();

    if (expectedResetGeneration == 0 || KeGetCurrentIrql() != PASSIVE_LEVEL)
    {
        return 0;
    }

    NTSTATUS status = WaitNativeContextLifecycle();
    if (status != STATUS_SUCCESS)
    {
        return 0;
    }

    GPU_CAPSET_DRM capset = {};
    ULONGLONG resetGeneration = 0;
    UINT resourceId = 0;
    if (QueryNativeContextReadiness(&capset, NULL, NULL, &resetGeneration) &&
        resetGeneration == expectedResetGeneration)
    {
        resourceId = AllocateNativeResourceIdLocked();
    }
    KeReleaseMutex(&m_NativeContextLifecycleMutex, FALSE);
    return resourceId;
}

VIOGPU_HOST_CONTEXT_RESULT
VioGpuAdapter::CreateNativeGuestAllocation(_In_ const VIOGPU_NATIVE_CONTEXT_SNAPSHOT *snapshot,
                                           _In_ UINT resourceId,
                                           _In_ UINT blobId,
                                           _In_ ULONGLONG logicalSize,
                                           _In_ SIZE_T backingSize,
                                           _In_ ULONGLONG requestedIova,
                                           _In_reads_(entryCount) const GPU_MEM_ENTRY *entries,
                                           _In_ UINT entryCount,
                                           _In_ UINT msmFlags,
                                           _In_ UINT blobFlags,
                                           _Out_ BOOLEAN *ownershipRetained)
{
    PAGED_CODE();

    const UINT validMsmFlags = MSM_BO_CACHED_COHERENT | MSM_BO_GPU_READONLY;
    const UINT validBlobFlags = VIRTIO_GPU_BLOB_FLAG_CREATE_GUEST_HANDLE | VIRTIO_GPU_BLOB_FLAG_USE_MAPPABLE;
    if (ownershipRetained == NULL)
    {
        return VioGpuHostContextNotSubmitted;
    }
    *ownershipRetained = FALSE;
    if (logicalSize == 0 || logicalSize > MAXULONGLONG - (PAGE_SIZE - 1))
    {
        return VioGpuHostContextNotSubmitted;
    }
    const ULONGLONG logicalAlignedSize = (logicalSize + PAGE_SIZE - 1) & ~((ULONGLONG)PAGE_SIZE - 1);
    GPU_CAPSET_DRM capset = {};
    ULONGLONG readyResetGeneration = 0;
    /* drm2kgsl rounds GEM_NEW.size to pages before matching the subsequent
     * HOST3D_GUEST blob.  Reject a mismatched logical extent before taking
     * host ownership; this path deliberately pairs the KMD resource and blob
     * identities so rollback cannot target an unrelated resource. */
    if (snapshot == NULL || snapshot->Adapter != this || snapshot->Owner == NULL || snapshot->Registration == NULL ||
        snapshot->Owner->Registration != snapshot->Registration || snapshot->ContextId == 0 ||
        snapshot->Generation <= 0 || snapshot->Owner->State != VioGpuNativeContextOwnerLive ||
        snapshot->Owner->Generation != snapshot->Generation ||
        snapshot->Owner->ResetGeneration != snapshot->ResetGeneration ||
        snapshot->Owner->ContextId != snapshot->ContextId || ReadNativeAllocationCount(snapshot->Owner) == MAXLONG ||
        snapshot->ResetGeneration == 0 || snapshot->VaStart == 0 || snapshot->VaSize == 0 ||
        resourceId < VIOGPU_NATIVE_RESOURCE_ID_START || resourceId == MAXUINT || blobId == 0 || resourceId != blobId ||
        backingSize == 0 || logicalSize > backingSize || backingSize < PAGE_SIZE || backingSize > MAXULONG ||
        (backingSize & (PAGE_SIZE - 1)) != 0 || logicalAlignedSize != (ULONGLONG)backingSize ||
        (ULONGLONG)backingSize > snapshot->VaSize || requestedIova == 0 || (requestedIova & (PAGE_SIZE - 1)) != 0 ||
        requestedIova > MAXULONGLONG - (backingSize - 1) || entries == NULL || entryCount == 0 ||
        (msmFlags & MSM_BO_CACHED_COHERENT) == 0 || (msmFlags & ~validMsmFlags) != 0 ||
        (blobFlags & VIRTIO_GPU_BLOB_FLAG_CREATE_GUEST_HANDLE) == 0 || (blobFlags & ~validBlobFlags) != 0 ||
        requestedIova < snapshot->VaStart || snapshot->VaStart > MAXULONGLONG - (snapshot->VaSize - 1) ||
        requestedIova > snapshot->VaStart + snapshot->VaSize - (ULONGLONG)backingSize ||
        !QueryNativeContextReadiness(&capset, NULL, NULL, &readyResetGeneration) ||
        readyResetGeneration != snapshot->ResetGeneration || capset.msm.has_cached_coherent == 0 ||
        !IsNativeContextGenerationCurrent(snapshot->Generation, snapshot->ResetGeneration) ||
        !VioGpuNativeControlFaultsClear(this, snapshot->Owner))
    {
        return VioGpuHostContextNotSubmitted;
    }

    if (!IsNativeContextGenerationCurrent(snapshot->Generation, snapshot->ResetGeneration))
    {
        return VioGpuHostContextNotSubmitted;
    }

    MSM_CCMD_GEM_NEW_REQ request = {};
    request.hdr.cmd = MSM_CCMD_GEM_NEW;
    request.hdr.len = sizeof(request);
    request.iova = requestedIova;
    request.size = logicalSize;
    request.flags = msmFlags | MSM_BO_GUEST_ALLOC;
    request.blob_id = blobId;

    if (!TryReferenceNativeAllocationCount(snapshot->Owner))
    {
        return VioGpuHostContextNotSubmitted;
    }

    /* Record how the Host answered before the latch hides it. A control that
     * was submitted but never completed (Unknown) and one the Host refused
     * (Rejected) both end the native context for this boot, so the counters are
     * the only way to tell a Host stall from a Host refusal afterwards. */
    VIOGPU_NATIVE_CONTEXT_PARAMETER_DIAGNOSTIC submitDiagnostic = {};
    VIOGPU_HOST_CONTEXT_RESULT result =
        m_CtrlQueue.SubmitNativeControl(snapshot->ContextId, &request, sizeof(request), &submitDiagnostic);
    if (m_pVioGpuDod != NULL)
    {
        /* Record the caller of CreateNativeGuestAllocation, not this line: which
         * WDDM path asked for the allocation (aperture map, allocation create)
         * is the part a snapshot cannot otherwise recover, and the submit site
         * itself is already named by NativeContextFailFirstCallerRva. */
        ULONG_PTR submitImageBase = reinterpret_cast<ULONG_PTR>(&__ImageBase);
        ULONG_PTR submitReturnAddress = reinterpret_cast<ULONG_PTR>(_ReturnAddress());
        ULONG_PTR submitCallerRva =
            submitReturnAddress >= submitImageBase ? submitReturnAddress - submitImageBase : 0;
        m_pVioGpuDod->RecordNativeGuestAllocSubmit(static_cast<LONG>(result),
                                                   static_cast<LONG>(submitDiagnostic.OuterSubmitted),
                                                   static_cast<LONG>(submitDiagnostic.OuterCompleted),
                                                   /* GEM_NEW rides the native channel, so report that channel's
                                                    * slices.  Reading the adapter counter here would have made
                                                    * NativeGuestAllocFirstFailWaitSlices describe a different
                                                    * channel from the submit it is attached to, and steps 3-4 of
                                                    * the read sequence turn on exactly that number. */
                                                   static_cast<LONG>(m_CtrlQueue.NativeSynchronousLongestWaitSlices()),
                                                   submitCallerRva);
    }
    if (result == VioGpuHostContextUnknown)
    {
        *ownershipRetained = TRUE;
        /* The GEM_NEW answer is unknowable, but that is a statement about this
         * context's allocation, not about the shared transport.  The queue layer
         * has already made the transport safe on its own: SubmitSynchronousLocked
         * poisons the synchronous epoch and clears *release_buffer so the
         * descriptor is never reused while the Host could still write it
         * (viogpu_queue.cpp:970-978).  FailNativeContextAtAnyIrql adds nothing to
         * that; what it adds is an adapter-wide m_NativeContextResetGeneration
         * bump, which Turnip compares against
         * adapter.private_info.ResetGeneration (tu_knl_wddm.cc:2201-2210), so
         * every other process's sync objects went stale at once.  Measured on
         * 58535: one Geekbench compute context took this branch and 376
         * unrelated aperture maps then answered STATUS_DEVICE_NOT_READY at stage
         * MapHost, each requesting an adapter reset.  Quarantine the owning
         * context instead, exactly as the confirmed-GEM_NEW generation path below
         * already does, and let Turnip report DEVICE_LOST for this application
         * alone. */
        VioGpuQuarantineNativeContextOwner(snapshot->Owner, VioGpuNativeQuarantineGuestAllocUnknown);
        return result;
    }
    if (result != VioGpuHostContextConfirmed)
    {
        BOOLEAN released = ReleaseNativeAllocationCount(snapshot->Owner);
        NT_ASSERT(released);
        UNREFERENCED_PARAMETER(released);
        if (result == VioGpuHostContextRejected)
        {
            /* A rejection is the Host answering, so the transport is proven
             * healthy here -- more clearly than on the Unknown path above, where
             * at least the answer was missing.  Latching the adapter for a refused
             * GEM_NEW is therefore even less defensible: the ownership count has
             * just been released, nothing is in flight, and the only thing the
             * adapter-wide latch would add is the reset-generation bump that
             * invalidates every other process's Turnip syncs.  Refuse this
             * context's next allocation instead. */
            VioGpuQuarantineNativeContextOwner(snapshot->Owner, VioGpuNativeQuarantineGuestAllocRejected);
        }
        return result;
    }
    *ownershipRetained = TRUE;
    /* A fault published by this context while GEM_NEW was in flight belongs to
     * that context's GPU work, not to the shared transport: complete the blob so
     * the allocation stays consistent, and let the admission check above refuse
     * the context's next allocation. Latching the adapter here turned one
     * application's GPU fault into a boot-long loss of every device.  Until
     * 58541 this comment described the intent while the code below still called
     * FailNativeContextAtAnyIrql, so the intent was never actually in force --
     * and the Unknown path above claimed this site "already does" quarantine,
     * which is why nobody re-read it. */
    if (!IsNativeContextGenerationCurrent(snapshot->Generation, snapshot->ResetGeneration))
    {
        RecordNativeContextGenerationStaleAtAnyIrql(VioGpuNativeGenerationStalePreBlob);
        VioGpuQuarantineNativeContextOwner(snapshot->Owner, VioGpuNativeQuarantineGuestAllocStalePreBlob);
        return VioGpuHostContextUnknown;
    }

    result = m_CtrlQueue.CreateNativeGuestBlob(snapshot->ContextId,
                                               resourceId,
                                               blobId,
                                               backingSize,
                                               blobFlags,
                                               entries,
                                               entryCount);
    if (result != VioGpuHostContextConfirmed)
    {
        /* GEM_NEW owns a host object before RESOURCE_CREATE_BLOB runs.  If
         * blob creation was rejected or never submitted, release that object
         * while the context is still live; otherwise retain the ownership
         * count and quarantine the transport because the host result is
         * unknowable. */
        if (result != VioGpuHostContextUnknown)
        {
            VIOGPU_HOST_CONTEXT_RESULT rollback = m_CtrlQueue.UnrefNativeResource(resourceId);
            /* INVALID_RESOURCE_ID cannot prove that the GEM_NEW blob-table
             * object was released: RESOURCE_CREATE_BLOB may fail before it
             * attaches that object to resourceId.  Only a confirmed UNREF is
             * a transactional rollback proof. */
            if (rollback == VioGpuHostContextConfirmed && ReleaseNativeAllocationCount(snapshot->Owner))
            {
                *ownershipRetained = FALSE;
                return result;
            }
        }
        /* The rollback UNREF could not be proven, so the Host may still hold the
         * GEM_NEW object.  That used to latch the adapter, on the argument that
         * keeping the allocation count would protect the object -- but the count
         * only gates context teardown, and CTX_DESTROY is precisely what frees a
         * context's remaining objects (kgsl_renderer_destroy ends in
         * drm_context_deinit).  Blocking teardown therefore turned a possible leak
         * into a certain and permanent one, plus a leaked control-BAR slot against
         * a 64-slot ceiling.
         *
         * What can honestly be asserted is not that the Host freed it -- that is
         * unknowable -- but that the guest is done with it: resource ids are
         * monotonic and never reused, and this allocation is being torn down.  So
         * release the guest's own reference, record that the Host side is unproven,
         * and quarantine this context.  Guest-side safety is unaffected: it is
         * carried by context->AllocationReferences and AllocationRanges, which are
         * separate gates and untouched here. */
        RecordNativeOwnerUnprovenReleaseAtAnyIrql(VioGpuNativeUnprovenReleaseBlobRollback);
        InterlockedIncrement(&snapshot->Owner->UnprovenReleaseCount);
        ReleaseNativeAllocationCount(snapshot->Owner);
        VioGpuQuarantineNativeContextOwner(snapshot->Owner, VioGpuNativeQuarantineGuestAllocBlobUnproven);
        return VioGpuHostContextUnknown;
    }

    /* The blob exists and the Host answered Confirmed: the allocation fully
     * succeeded and the only thing that went stale is this one context's
     * generation.  Measured on 58539 at RVA 0x45718 -- this site latched the
     * adapter after a completely successful allocation, which is exactly why the
     * GEM_NEW telemetry read clean (Submitted, Confirmed, Unanswered=0,
     * FirstFailValid=0) while NativeHardwareResetState went to 1 and every other
     * process lost its device.  A clean submit record beside a dead adapter is
     * the signature of this branch, not of a broken allocation path. */
    if (!IsNativeContextGenerationCurrent(snapshot->Generation, snapshot->ResetGeneration))
    {
        RecordNativeContextGenerationStaleAtAnyIrql(VioGpuNativeGenerationStalePostBlob);
        VioGpuQuarantineNativeContextOwner(snapshot->Owner, VioGpuNativeQuarantineGuestAllocStalePostBlob);
        return VioGpuHostContextUnknown;
    }
    return VioGpuHostContextConfirmed;
}

VIOGPU_HOST_CONTEXT_RESULT
VioGpuAdapter::DestroyNativeGuestAllocation(_In_ const VIOGPU_NATIVE_CONTEXT_SNAPSHOT *snapshot,
                                            _In_ UINT resourceId,
                                            _Out_ BOOLEAN *released)
{
    PAGED_CODE();

    if (released == NULL)
    {
        return VioGpuHostContextNotSubmitted;
    }
    *released = FALSE;
    if (snapshot == NULL || snapshot->Adapter != this || snapshot->Owner == NULL || snapshot->Registration == NULL ||
        snapshot->Owner->Registration != snapshot->Registration ||
        snapshot->Owner->State != VioGpuNativeContextOwnerLive || snapshot->Owner->Generation != snapshot->Generation ||
        snapshot->Owner->ResetGeneration != snapshot->ResetGeneration ||
        snapshot->Owner->ContextId != snapshot->ContextId || ReadNativeAllocationCount(snapshot->Owner) == 0 ||
        resourceId < VIOGPU_NATIVE_RESOURCE_ID_START || resourceId == MAXUINT || KeGetCurrentIrql() != PASSIVE_LEVEL ||
        !IsNativeContextGenerationCurrent(snapshot->Generation, snapshot->ResetGeneration))
    {
        return VioGpuHostContextNotSubmitted;
    }

    VIOGPU_HOST_CONTEXT_RESULT result = m_CtrlQueue.UnrefNativeResource(resourceId);
    if (result == VioGpuHostContextConfirmed)
    {
        BOOLEAN countReleased = ReleaseNativeAllocationCount(snapshot->Owner);
        if (!countReleased)
        {
            FailNativeContextAtAnyIrql(VioGpuNativeFailSiteGuestAllocCountUnderflow);
            return VioGpuHostContextUnknown;
        }
        *released = TRUE;
    }
    else if (result == VioGpuHostContextUnknown || result == VioGpuHostContextRejected)
    {
        /* Same reasoning as the blob rollback above.  *released stays FALSE
         * because that flag means "Host ownership proven released" and it was not;
         * the caller keeps recording the allocation's host state as unknown and
         * attributes the unmap stage accordingly.  Releasing the guest's own
         * reference is a different and certain fact. */
        RecordNativeOwnerUnprovenReleaseAtAnyIrql(VioGpuNativeUnprovenReleaseDestroyUnref);
        InterlockedIncrement(&snapshot->Owner->UnprovenReleaseCount);
        ReleaseNativeAllocationCount(snapshot->Owner);
        VioGpuQuarantineNativeContextOwner(snapshot->Owner, VioGpuNativeQuarantineGuestDestroyUnrefUnproven);
        return VioGpuHostContextUnknown;
    }
    return result;
}

static BOOLEAN IsLiveNativeImporter(_In_ VioGpuAdapter *adapter, _In_opt_ const VIOGPU_NATIVE_CONTEXT_SNAPSHOT *importer)
{
    return importer != NULL && importer->Adapter == adapter && importer->Owner != NULL &&
           importer->Registration != NULL && importer->Owner->Registration == importer->Registration &&
           importer->ContextId != 0 && importer->Generation > 0 && importer->ResetGeneration != 0 &&
           importer->Owner->State == VioGpuNativeContextOwnerLive &&
           importer->Owner->Generation == importer->Generation &&
           importer->Owner->ResetGeneration == importer->ResetGeneration &&
           importer->Owner->ContextId == importer->ContextId;
}

VIOGPU_HOST_CONTEXT_RESULT VioGpuAdapter::ImportNativeSharedResource(_In_ const VIOGPU_NATIVE_CONTEXT_SNAPSHOT *importer,
                                                                     _In_ UINT resourceId,
                                                                     _In_ ULONGLONG iova,
                                                                     _In_ BOOLEAN hostSurface)
{
    PAGED_CODE();

    if (!IsLiveNativeImporter(this, importer) ||
        (hostSurface ? resourceId == 0 || resourceId >= VIOGPU_NATIVE_RESOURCE_ID_START
                     : resourceId < VIOGPU_NATIVE_RESOURCE_ID_START) ||
        resourceId == MAXUINT || iova == 0 || (iova & (PAGE_SIZE - 1)) != 0 || KeGetCurrentIrql() != PASSIVE_LEVEL ||
        !IsNativeContextGenerationCurrent(importer->Generation, importer->ResetGeneration) ||
        !VioGpuNativeControlFaultsClear(this, importer->Owner))
    {
        return VioGpuHostContextNotSubmitted;
    }

    VIOGPU_HOST_CONTEXT_RESULT result = m_CtrlQueue.SetNativeResourceAttachment(importer->ContextId, resourceId, TRUE,
                                                                               hostSurface);
    if (result == VioGpuHostContextUnknown)
    {
        VioGpuQuarantineNativeContextOwner(importer->Owner, VioGpuNativeQuarantineImportAttach);
        return result;
    }
    if (result != VioGpuHostContextConfirmed)
    {
        return result;
    }

    MSM_CCMD_GEM_SET_IOVA_REQ request = {};
    request.hdr.cmd = MSM_CCMD_GEM_SET_IOVA;
    request.hdr.len = sizeof(request);
    request.iova = iova;
    request.res_id = resourceId;
    result = m_CtrlQueue.SubmitNativeControl(importer->ContextId, &request, sizeof(request));
    if (result == VioGpuHostContextConfirmed)
    {
        return result;
    }
    if (result == VioGpuHostContextUnknown)
    {
        VioGpuQuarantineNativeContextOwner(importer->Owner, VioGpuNativeQuarantineImportSubmit);
        return result;
    }
    /* The binding never happened: take the import back out again. */
    VIOGPU_HOST_CONTEXT_RESULT rollback = m_CtrlQueue.SetNativeResourceAttachment(importer->ContextId, resourceId, FALSE,
                                                                                 hostSurface);
    if (rollback == VioGpuHostContextUnknown || (hostSurface && rollback != VioGpuHostContextConfirmed))
    {
        VioGpuQuarantineNativeContextOwner(importer->Owner, VioGpuNativeQuarantineImportRollback);
        return VioGpuHostContextUnknown;
    }
    return result;
}

VIOGPU_HOST_CONTEXT_RESULT VioGpuAdapter::ReleaseNativeSharedResource(_In_ const VIOGPU_NATIVE_CONTEXT_SNAPSHOT *importer,
                                                                      _In_ UINT resourceId,
                                                                      _In_ BOOLEAN hostSurface)
{
    PAGED_CODE();

    if (!IsLiveNativeImporter(this, importer) ||
        (hostSurface ? resourceId == 0 || resourceId >= VIOGPU_NATIVE_RESOURCE_ID_START
                     : resourceId < VIOGPU_NATIVE_RESOURCE_ID_START) ||
        resourceId == MAXUINT || KeGetCurrentIrql() != PASSIVE_LEVEL ||
        !IsNativeContextGenerationCurrent(importer->Generation, importer->ResetGeneration))
    {
        return VioGpuHostContextNotSubmitted;
    }

    /* drm2kgsl never unbinds on GEM_SET_IOVA(0): the stale range stays mapped,
     * holding its pages, until the importer reuses the VA. Clearing the iova
     * only drops the object's recorded address before detach frees it. */
    MSM_CCMD_GEM_SET_IOVA_REQ request = {};
    request.hdr.cmd = MSM_CCMD_GEM_SET_IOVA;
    request.hdr.len = sizeof(request);
    request.iova = 0;
    request.res_id = resourceId;
    /* Both gates below are the mirror of ImportNativeSharedResource, scoped in
     * 58543 on the same argument.  Nothing adapter-wide is at risk here: this
     * function holds no allocation count, allocates no resource id, and both
     * operations are keyed on importer->ContextId.  What an unknowable answer
     * leaves uncertain is the importing context's own view of a resource the
     * exporter owns -- a stale iova or a stale attachment -- and both are bounded
     * by that context's lifetime, because tearing the context down releases its
     * attachments on the host.  Quarantine the importer and let Turnip report
     * DEVICE_LOST to that application alone. */
    VIOGPU_HOST_CONTEXT_RESULT result = m_CtrlQueue.SubmitNativeControl(importer->ContextId, &request, sizeof(request));
    if (result == VioGpuHostContextUnknown)
    {
        VioGpuQuarantineNativeContextOwner(importer->Owner, VioGpuNativeQuarantineReleaseDetach);
        return result;
    }
    if (hostSurface && result != VioGpuHostContextConfirmed)
    {
        return result;
    }
    result = m_CtrlQueue.SetNativeResourceAttachment(importer->ContextId, resourceId, FALSE, hostSurface);
    if (result == VioGpuHostContextUnknown)
    {
        VioGpuQuarantineNativeContextOwner(importer->Owner, VioGpuNativeQuarantineReleaseAttachment);
    }
    return result;
}

VIOGPU_HOST_CONTEXT_RESULT VioGpuAdapter::QueryNativeContextParameterLocked(_Inout_ VIOGPU_NATIVE_CONTEXT_OWNER *owner,
                                                                            _In_ ULONG parameter,
                                                                            _Out_ PULONGLONG value,
                                                                            _Out_opt_ PLONG hostError)
{
    PAGED_CODE();

    if (hostError != NULL)
    {
        *hostError = 0;
    }

    VIOGPU_NATIVE_CONTEXT_PARAMETER_DIAGNOSTIC diagnostic = {};
    diagnostic.Parameter = parameter;
    diagnostic.Validation = VioGpuHostResponseUnclassified;
    diagnostic.Result = VioGpuHostContextNotSubmitted;
    if (owner != NULL)
    {
        diagnostic.ContextId = owner->ContextId;
        diagnostic.ControlBarOffset = owner->ControlBarOffset;
        diagnostic.ControlAddress = reinterpret_cast<ULONG_PTR>(owner->ControlAddress);
        diagnostic.ControlBlobSize = owner->ControlBlobSize;
    }
    if (m_pVioGpuDod != NULL)
    {
        diagnostic.Phase = VioGpuNativeContextParameterPreconditions;
        m_pVioGpuDod->RecordNativeContextParameterDiagnostic(&diagnostic);
    }

    if (owner == NULL || value == NULL || owner->ContextId == 0 || !owner->ControlResourceCreated ||
        !owner->ControlMapped ||
        (parameter != MSM_PARAM_VA_START && parameter != MSM_PARAM_VA_SIZE && parameter != MSM_PARAM_TIMESTAMP) ||
        owner->LastControlSeqno == MAXULONG)
    {
        diagnostic.Result = VioGpuHostContextNotSubmitted;
        if (m_pVioGpuDod != NULL)
        {
            m_pVioGpuDod->RecordNativeContextParameterDiagnostic(&diagnostic);
        }
        return VioGpuHostContextNotSubmitted;
    }
    *value = 0;

    ULONG sequence = owner->LastControlSeqno + 1;
    diagnostic.ContextId = owner->ContextId;
    diagnostic.Sequence = sequence;

    if (m_pVioGpuDod != NULL)
    {
        diagnostic.Phase = VioGpuNativeContextParameterSeed;
        m_pVioGpuDod->RecordNativeContextParameterDiagnostic(&diagnostic);
    }
    if (!VioGpuSeedNativeControlResponse(this,
                                         owner,
                                         sequence,
                                         sizeof(MSM_CCMD_IOCTL_SIMPLE_GET_PARAM_RSP),
                                         &diagnostic))
    {
        diagnostic.Result = VioGpuHostContextUnknown;
        m_CtrlQueue.PoisonSynchronousRequests();
        if (m_pVioGpuDod != NULL)
        {
            m_pVioGpuDod->RecordNativeContextParameterDiagnostic(&diagnostic);
        }
        return VioGpuHostContextUnknown;
    }
    owner->LastControlSeqno = sequence;

    MSM_CCMD_IOCTL_SIMPLE_GET_PARAM_REQ request = {};
    request.hdr.cmd = MSM_CCMD_IOCTL_SIMPLE;
    request.hdr.len = sizeof(request);
    request.hdr.seqno = sequence;
    request.hdr.rsp_off = 0;
    request.ioctl_cmd = DRM_IOCTL_MSM_GET_PARAM;
    request.param.pipe = MSM_PIPE_3D0;
    request.param.param = parameter;

    if (m_pVioGpuDod != NULL)
    {
        diagnostic.Phase = VioGpuNativeContextParameterSubmitted;
        m_pVioGpuDod->RecordNativeContextParameterDiagnostic(&diagnostic);
    }
    VIOGPU_HOST_CONTEXT_RESULT result = m_CtrlQueue.SubmitNativeControl(owner->ContextId,
                                                                        &request,
                                                                        sizeof(request),
                                                                        &diagnostic);
    if (result != VioGpuHostContextConfirmed)
    {
        diagnostic.Result = result;
        diagnostic.Validation = static_cast<viogpu_host_context_response_validation>(diagnostic.OuterValidation);
        if (m_pVioGpuDod != NULL)
        {
            m_pVioGpuDod->RecordNativeContextParameterDiagnostic(&diagnostic);
        }
        return result;
    }
    if (m_pVioGpuDod != NULL)
    {
        diagnostic.Phase = VioGpuNativeContextParameterCopy;
        m_pVioGpuDod->RecordNativeContextParameterDiagnostic(&diagnostic);
    }
    if (!VioGpuConsumeNativeControlResponse(this, owner, sequence, parameter, value, &diagnostic))
    {
        // An echoed, completed timestamp rejection is an ordinary ioctl error.
        // Unsupported hosts must not poison the shared control transport.
        if (parameter == MSM_PARAM_TIMESTAMP && diagnostic.Validation == VioGpuHostResponseRejected)
        {
            if (hostError != NULL)
            {
                *hostError = static_cast<LONG>(diagnostic.InnerRet);
            }
            return VioGpuHostContextRejected;
        }
        diagnostic.Result = VioGpuHostContextUnknown;
        m_CtrlQueue.PoisonSynchronousRequests();
        if (m_pVioGpuDod != NULL)
        {
            diagnostic.Phase = VioGpuNativeContextParameterValidated;
            m_pVioGpuDod->RecordNativeContextParameterDiagnostic(&diagnostic);
        }
        return VioGpuHostContextUnknown;
    }
    diagnostic.Result = VioGpuHostContextConfirmed;
    diagnostic.Phase = VioGpuNativeContextParameterComplete;
    if (m_pVioGpuDod != NULL)
    {
        m_pVioGpuDod->RecordNativeContextParameterDiagnostic(&diagnostic);
    }
    return VioGpuHostContextConfirmed;
}

NTSTATUS VioGpuAdapter::QueryNativeGpuTimestamp(_In_ const VIOGPU_NATIVE_CONTEXT_SNAPSHOT *snapshot,
                                                _Out_ PULONGLONG timestamp)
{
    PAGED_CODE();
    if (timestamp == NULL || snapshot == NULL || snapshot->Adapter != this || snapshot->Owner == NULL ||
        KeGetCurrentIrql() != PASSIVE_LEVEL)
    {
        return STATUS_INVALID_PARAMETER;
    }
    *timestamp = 0;
    // AcquireNativeContextSnapshot holds the lifecycle mutex and adapter
    // reference until ReleaseNativeContextSnapshot. Use that ownership for
    // LastControlSeqno/response-window serialization, as allocation calls do.
    NTSTATUS status = STATUS_DEVICE_NOT_READY;
    VIOGPU_NATIVE_CONTEXT_OWNER *owner = snapshot->Owner;
    if (owner->State != VioGpuNativeContextOwnerLive || owner->Registration != snapshot->Registration ||
        owner->ContextId != snapshot->ContextId || owner->Generation != snapshot->Generation ||
        owner->ResetGeneration != snapshot->ResetGeneration ||
        !IsNativeContextGenerationCurrent(snapshot->Generation, snapshot->ResetGeneration) ||
        !VioGpuNativeControlFaultsClear(this, owner))
    {
        status = STATUS_DEVICE_NOT_READY;
    }
    else
    {
        LONG hostError = 0;
        ULONGLONG ticks = 0;
        VIOGPU_HOST_CONTEXT_RESULT result = QueryNativeContextParameterLocked(owner,
                                                                              MSM_PARAM_TIMESTAMP,
                                                                              &ticks,
                                                                              &hostError);
        if (result == VioGpuHostContextRejected && (hostError == -25 || hostError == -95 || hostError == -38))
        {
            status = STATUS_NOT_SUPPORTED; // ENOTTY, EOPNOTSUPP, ENOSYS
        }
        else if (result == VioGpuHostContextRejected && hostError == -12)
        {
            status = STATUS_INSUFFICIENT_RESOURCES;
        }
        else if (result != VioGpuHostContextConfirmed ||
                 !IsNativeContextGenerationCurrent(snapshot->Generation, snapshot->ResetGeneration) ||
                 !VioGpuNativeControlFaultsClear(this, owner))
        {
            status = STATUS_DEVICE_NOT_READY;
        }
        else if (ticks == 0)
        {
            status = STATUS_NOT_SUPPORTED; // Old drm2kgsl fabricated zero.
        }
        else
        {
            *timestamp = ticks & ((1ULL << 48) - 1);
            status = STATUS_SUCCESS;
        }
    }
    return status;
}

VIOGPU_HOST_CONTEXT_RESULT
VioGpuAdapter::CreateNativeSubmitQueueLocked(_Inout_ VIOGPU_NATIVE_CONTEXT_OWNER *owner, _Out_ PUINT queueId)
{
    PAGED_CODE();

    if (queueId == NULL)
    {
        return VioGpuHostContextNotSubmitted;
    }
    *queueId = 0;
    if (owner == NULL || owner->ContextId == 0 || !owner->ControlResourceCreated || !owner->ControlMapped ||
        owner->ControlAddress == NULL || owner->SubmitQueueCreated || owner->SubmitQueueId != 0 ||
        owner->LastControlSeqno == MAXULONG)
    {
        return VioGpuHostContextNotSubmitted;
    }

    ULONG sequence = owner->LastControlSeqno + 1;
    if (!VioGpuSeedNativeControlResponse(this, owner, sequence, sizeof(MSM_CCMD_IOCTL_SIMPLE_SUBMITQUEUE_NEW_RSP)))
    {
        m_CtrlQueue.PoisonSynchronousRequests();
        return VioGpuHostContextUnknown;
    }
    owner->LastControlSeqno = sequence;

    MSM_CCMD_IOCTL_SIMPLE_SUBMITQUEUE_NEW_REQ request = {};
    request.hdr.cmd = MSM_CCMD_IOCTL_SIMPLE;
    request.hdr.len = sizeof(request);
    request.hdr.seqno = sequence;
    request.hdr.rsp_off = 0;
    request.ioctl_cmd = DRM_IOCTL_MSM_SUBMITQUEUE_NEW;

    VIOGPU_HOST_CONTEXT_RESULT result = m_CtrlQueue.SubmitNativeControl(owner->ContextId, &request, sizeof(request));
    if (result != VioGpuHostContextConfirmed)
    {
        return result;
    }

    MSM_CCMD_IOCTL_SIMPLE_SUBMITQUEUE_NEW_RSP response = {};
    if (!VioGpuCopyNativeControlResponse(this, owner, sequence, &response, sizeof(response)))
    {
        m_CtrlQueue.PoisonSynchronousRequests();
        return VioGpuHostContextUnknown;
    }
    if (response.ret != 0)
    {
        return VioGpuHostContextRejected;
    }
    if (response.submitqueue.flags != 0 || response.submitqueue.prio != 0 || response.submitqueue.id == 0)
    {
        m_CtrlQueue.PoisonSynchronousRequests();
        return VioGpuHostContextUnknown;
    }

    owner->SubmitQueueId = response.submitqueue.id;
    owner->SubmitQueueCreated = TRUE;
    *queueId = owner->SubmitQueueId;
    return VioGpuHostContextConfirmed;
}

VIOGPU_HOST_CONTEXT_RESULT
VioGpuAdapter::CloseNativeSubmitQueueLocked(_Inout_ VIOGPU_NATIVE_CONTEXT_OWNER *owner)
{
    PAGED_CODE();

    if (owner == NULL || owner->ContextId == 0 || !owner->ControlResourceCreated || !owner->ControlMapped ||
        owner->ControlAddress == NULL || !owner->SubmitQueueCreated || owner->SubmitQueueId == 0 ||
        owner->LastControlSeqno == MAXULONG)
    {
        return VioGpuHostContextNotSubmitted;
    }

    ULONG sequence = owner->LastControlSeqno + 1;
    VIOGPU_NATIVE_CONTEXT_PARAMETER_DIAGNOSTIC closeDiagnostic = {};
    if (!VioGpuSeedNativeControlResponse(this,
                                         owner,
                                         sequence,
                                         sizeof(MSM_CCMD_IOCTL_SIMPLE_SUBMITQUEUE_CLOSE_RSP),
                                         &closeDiagnostic))
    {
        /* Seeding only touches this owner's control window, so a failure here
         * is scoped to this context exactly like the post-submit cases below. */
        if (m_pVioGpuDod != NULL)
        {
            m_pVioGpuDod->RecordNativeSubmitQueueCloseDiagnostic(owner->SubmitQueueId,
                                                                 0,
                                                                 VioGpuSubmitQueueCloseStageSeed,
                                                                 closeDiagnostic.SeedResult);
        }
        return VioGpuHostContextUnknown;
    }
    owner->LastControlSeqno = sequence;

    MSM_CCMD_IOCTL_SIMPLE_SUBMITQUEUE_CLOSE_REQ request = {};
    request.hdr.cmd = MSM_CCMD_IOCTL_SIMPLE;
    request.hdr.len = sizeof(request);
    request.hdr.seqno = sequence;
    request.hdr.rsp_off = 0;
    request.ioctl_cmd = DRM_IOCTL_MSM_SUBMITQUEUE_CLOSE;
    request.queue_id = owner->SubmitQueueId;

    VIOGPU_HOST_CONTEXT_RESULT result = m_CtrlQueue.SubmitNativeControl(owner->ContextId, &request, sizeof(request));
    if (result != VioGpuHostContextConfirmed)
    {
        return result;
    }

    MSM_CCMD_IOCTL_SIMPLE_SUBMITQUEUE_CLOSE_RSP response = {};
    BOOLEAN copied = VioGpuCopyNativeControlResponse(this,
                                                     owner,
                                                     sequence,
                                                     &response,
                                                     sizeof(response),
                                                     &closeDiagnostic);
    if (!copied || response.ret != 0)
    {
        /* Both failures are scoped to this context.  SubmitNativeControl has
         * already confirmed the shared virtqueue transaction, and the reply is
         * read from this owner's own control window, so neither case says
         * anything about request/response framing on the shared queue.
         * Poisoning here was observed on device to block every later context
         * teardown until the device restarts.  Fail only this teardown and keep
         * ownership, so the window stays mapped for the retry. */
        if (m_pVioGpuDod != NULL)
        {
            m_pVioGpuDod->RecordNativeSubmitQueueCloseDiagnostic(owner->SubmitQueueId,
                                                                 response.ret,
                                                                 VioGpuSubmitQueueCloseStageCopy,
                                                                 closeDiagnostic.CopyResult);
        }
        return VioGpuHostContextUnknown;
    }

    owner->SubmitQueueCreated = FALSE;
    owner->SubmitQueueId = 0;
    return VioGpuHostContextConfirmed;
}

VIOGPU_HOST_CONTEXT_RESULT
VioGpuAdapter::DestroyNativeContextHostObjectsLocked(_Inout_ VIOGPU_NATIVE_CONTEXT_OWNER *owner)
{
    PAGED_CODE();

    if (owner == NULL || owner->ContextId == 0)
    {
        return VioGpuHostContextUnknown;
    }

    /* The Host renderer owns only 64 native contexts.  Teardown used to stop at
     * the first stage the Host did not confirm, which left the context itself
     * alive: a client that died while a control request went unanswered leaked
     * a slice permanently, and after 64 of them every CtxCreate failed with
     * "out of VA slices" -- which reaches the guest as VK_ERROR_DEVICE_LOST and
     * takes the desktop down with it.  Every stage below is therefore best
     * effort: record that it did not complete, keep the ownership flag set so
     * nothing is double-freed, and go on to destroy the context. */
    BOOLEAN degraded = FALSE;

    if (owner->SubmitQueueCreated)
    {
        VIOGPU_HOST_CONTEXT_RESULT result = CloseNativeSubmitQueueLocked(owner);
        if (result != VioGpuHostContextConfirmed)
        {
            degraded = TRUE;
        }
    }
    else if (owner->SubmitQueueId != 0)
    {
        degraded = TRUE;
    }

    if (owner->ControlMapped)
    {
        VIOGPU_HOST_CONTEXT_RESULT result = m_CtrlQueue.UnmapNativeControlBlob(owner->ControlResourceId);
        if (result != VioGpuHostContextConfirmed && result != VioGpuHostContextRejected)
        {
            degraded = TRUE;
        }
        else
        {
            owner->ControlMapped = FALSE;
            if (result == VioGpuHostContextRejected)
            {
                owner->ControlResourceCreated = FALSE;
                owner->ControlResourceId = 0;
            }
        }
    }

    if (owner->ControlAddress != NULL)
    {
        NTSTATUS status = m_PciResources.UnmapHostVisibleAddress(owner->ControlAddress);
        if (!NT_SUCCESS(status))
        {
            degraded = TRUE;
        }
        else
        {
            owner->ControlBarOffset = 0;
            owner->ControlAddress = NULL;
        }
    }

    if (owner->ControlResourceCreated)
    {
        VIOGPU_HOST_CONTEXT_RESULT result = m_CtrlQueue.UnrefNativeResource(owner->ControlResourceId);
        if (result != VioGpuHostContextConfirmed && result != VioGpuHostContextRejected)
        {
            degraded = TRUE;
        }
        else
        {
            owner->ControlResourceCreated = FALSE;
            owner->ControlResourceId = 0;
        }
    }

    /* The context is the scarce Host resource: release it whatever happened
     * above.  Only a Host that will not answer this request keeps ownership. */
    VIOGPU_HOST_CONTEXT_RESULT result = m_CtrlQueue.DestroyNativeContext(owner->ContextId);
    if (result != VioGpuHostContextConfirmed && result != VioGpuHostContextRejected)
    {
        if (m_pVioGpuDod != NULL)
        {
            m_pVioGpuDod->CountDisplayEvent(41);
        }
        return VioGpuHostContextUnknown;
    }
    owner->ContextId = 0;
    if (degraded && m_pVioGpuDod != NULL)
    {
        m_pVioGpuDod->CountDisplayEvent(40);
    }
    return VioGpuHostContextConfirmed;
}

BOOLEAN VioGpuAdapter::AllocateNativeControlSlotLocked(_Out_ PULONGLONG offset, _Out_ PVOID *address)
{
    PAGED_CODE();

    if (offset == NULL || address == NULL || KeGetCurrentIrql() != PASSIVE_LEVEL)
    {
        return FALSE;
    }
    *offset = 0;
    *address = NULL;

    UINT bar = 0;
    ULONGLONG regionOffset = 0;
    ULONGLONG regionSize = 0;
    if (!m_PciResources.QueryHostVisibleRegion(&bar, &regionOffset, &regionSize) ||
        regionSize <= VIOGPU_NATIVE_CONTROL_BAR_GUARD_SIZE ||
        regionSize - VIOGPU_NATIVE_CONTROL_BAR_GUARD_SIZE < VIOGPU_NATIVE_CONTROL_BLOB_SIZE)
    {
        return FALSE;
    }

    ULONGLONG slotCount = (regionSize - VIOGPU_NATIVE_CONTROL_BAR_GUARD_SIZE) / VIOGPU_NATIVE_CONTROL_BLOB_SIZE;
    for (ULONGLONG slot = 0; slot < slotCount; ++slot)
    {
        ULONGLONG candidate = VIOGPU_NATIVE_CONTROL_BAR_GUARD_SIZE + slot * VIOGPU_NATIVE_CONTROL_BLOB_SIZE;
        BOOLEAN inUse = FALSE;
        for (PLIST_ENTRY link = m_NativeContextRegistry.Flink; link != &m_NativeContextRegistry; link = link->Flink)
        {
            VIOGPU_NATIVE_CONTEXT_OWNER *owner = CONTAINING_RECORD(link, VIOGPU_NATIVE_CONTEXT_OWNER, AdapterLink);
            if (owner->ControlAddress != NULL && owner->ControlBarOffset == candidate)
            {
                inUse = TRUE;
                break;
            }
        }
        if (inUse)
        {
            continue;
        }

        // Do not touch the BAR until RESOURCE_MAP_BLOB has installed the
        // backing at this guest offset.  On Gunyah the initial BAR mapping
        // can otherwise retain an unmapped stage-2 entry and fault on the
        // first CPU read even though the later host map succeeds.
        *offset = candidate;
        return TRUE;
    }
    return FALSE;
}
#endif

__declspec(code_seg(".text")) NTSTATUS VioGpuAdapter::CreateNativeContext(_Inout_ VIOGPU_NATIVE_CONTEXT_REGISTRATION *context,
                                                                          _In_ ULONGLONG expectedResetGeneration)
{
    PAGED_CODE();

    if (m_pVioGpuDod != NULL)
    {
        m_pVioGpuDod->RecordNativeContextCreateDiagnostic(VioGpuNativeContextCreateEntered, STATUS_PENDING, 0);
    }

    if (context == NULL || KeGetCurrentIrql() != PASSIVE_LEVEL ||
        InterlockedCompareExchange(&context->State,
                                   VioGpuNativeContextAllocated,
                                   VioGpuNativeContextAllocated) != VioGpuNativeContextAllocated ||
        context->Adapter != NULL || context->Owner != NULL || context->Registered || context->VaStart != 0 ||
        context->VaSize != 0 || context->SubmitQueueId != 0 || context->AllocationReferences != 0 ||
        !IsListEmpty(&context->AllocationRanges))
    {
        if (m_pVioGpuDod != NULL)
        {
            m_pVioGpuDod->RecordNativeContextCreateDiagnostic(VioGpuNativeContextCreatePreconditions,
                                                              STATUS_INVALID_PARAMETER,
                                                              0);
        }
        return STATUS_INVALID_PARAMETER;
    }

    NTSTATUS status = WaitNativeContextLifecycle();
    if (status != STATUS_SUCCESS)
    {
        if (m_pVioGpuDod != NULL)
        {
            m_pVioGpuDod->RecordNativeContextCreateDiagnostic(VioGpuNativeContextCreateMutex, status, 0);
        }
        return status;
    }

    LONG generation = InterlockedCompareExchange(&m_NativeContextGeneration, 0, 0);
    ULONGLONG resetGeneration = 0;
    GPU_CAPSET_DRM capset = {};
    if (InterlockedCompareExchange(&m_NativeContextState,
                                   VioGpuNativeContextOffline,
                                   VioGpuNativeContextOffline) != VioGpuNativeContextReady ||
        expectedResetGeneration == 0 || !QueryNativeContextReadiness(&capset, NULL, NULL, &resetGeneration) ||
        resetGeneration != expectedResetGeneration)
    {
        KeReleaseMutex(&m_NativeContextLifecycleMutex, FALSE);
        if (m_pVioGpuDod != NULL)
        {
            m_pVioGpuDod->RecordNativeContextCreateDiagnostic(VioGpuNativeContextCreateReadiness,
                                                              STATUS_DEVICE_NOT_READY,
                                                              static_cast<DWORD>(expectedResetGeneration));
        }
        return STATUS_DEVICE_NOT_READY;
    }

    UINT contextId = AllocateNativeContextIdLocked();
    if (contextId == 0)
    {
        KeReleaseMutex(&m_NativeContextLifecycleMutex, FALSE);
        if (m_pVioGpuDod != NULL)
        {
            m_pVioGpuDod->RecordNativeContextCreateDiagnostic(VioGpuNativeContextCreateIds, STATUS_NO_MEMORY, 0);
        }
        return STATUS_NO_MEMORY;
    }
#if defined(VIOGPU_NATIVE_CONTEXT)
    UINT resourceId = AllocateNativeResourceIdLocked();
    if (resourceId == 0)
    {
        KeReleaseMutex(&m_NativeContextLifecycleMutex, FALSE);
        if (m_pVioGpuDod != NULL)
        {
            m_pVioGpuDod->RecordNativeContextCreateDiagnostic(VioGpuNativeContextCreateIds,
                                                              STATUS_NO_MEMORY,
                                                              contextId);
        }
        return STATUS_NO_MEMORY;
    }
#endif

    VIOGPU_NATIVE_CONTEXT_OWNER *owner = new (NonPagedPoolNx) VIOGPU_NATIVE_CONTEXT_OWNER;
    if (owner == NULL)
    {
        KeReleaseMutex(&m_NativeContextLifecycleMutex, FALSE);
        if (m_pVioGpuDod != NULL)
        {
            m_pVioGpuDod->RecordNativeContextCreateDiagnostic(VioGpuNativeContextCreateOwner,
                                                              STATUS_NO_MEMORY,
                                                              contextId);
        }
        return STATUS_NO_MEMORY;
    }
    RtlZeroMemory(owner, sizeof(*owner));
    InitializeListHead(&owner->AdapterLink);
    owner->Registration = context;
    owner->State = VioGpuNativeContextOwnerCreating;
    owner->Generation = generation;
    owner->ResetGeneration = resetGeneration;
    owner->ContextId = contextId;
#if defined(VIOGPU_NATIVE_CONTEXT)
    owner->ControlResourceId = resourceId;
    owner->ControlBlobSize = VIOGPU_NATIVE_CONTROL_BLOB_SIZE;
#endif
    InsertTailList(&m_NativeContextRegistry, &owner->AdapterLink);

    KIRQL oldIrql;
    KeAcquireSpinLock(&context->BindingLock, &oldIrql);
    context->Adapter = this;
    context->Owner = owner;
    context->Generation = generation;
    context->ResetGeneration = resetGeneration;
    context->ContextId = contextId;
    InterlockedExchange(&context->State, VioGpuNativeContextCreating);
    KeReleaseSpinLock(&context->BindingLock, oldIrql);

    VIOGPU_HOST_CONTEXT_RESULT createResult = m_CtrlQueue.CreateNativeContext(contextId);
    VIOGPU_HOST_CONTEXT_RESPONSE_DIAGNOSTIC hostResponse = {};
    m_CtrlQueue.GetLastNativeContextResponseDiagnostic(&hostResponse);
    if (m_pVioGpuDod != NULL)
    {
        m_pVioGpuDod->RecordNativeContextCreateResponseDiagnostic(&hostResponse);
    }
    VIOGPU_HOST_CONTEXT_RESULT stageResult = createResult;
    BOOLEAN hostContextCreated = createResult == VioGpuHostContextConfirmed;
    if (m_pVioGpuDod != NULL)
    {
        m_pVioGpuDod->RecordNativeContextCreateDiagnostic(VioGpuNativeContextCreateHostContext,
                                                          createResult == VioGpuHostContextConfirmed ? STATUS_SUCCESS
                                                                                                     : STATUS_DEVICE_NOT_READY,
                                                          static_cast<DWORD>(createResult));
    }
#if defined(VIOGPU_NATIVE_CONTEXT)
    ULONGLONG vaStart = 0;
    ULONGLONG vaSize = 0;
    UINT submitQueueId = 0;
    if (stageResult == VioGpuHostContextConfirmed)
    {
        stageResult = m_CtrlQueue.CreateNativeControlBlob(contextId, resourceId);
        if (stageResult == VioGpuHostContextConfirmed)
        {
            owner->ControlResourceCreated = TRUE;
        }
        else if (stageResult == VioGpuHostContextNotSubmitted || stageResult == VioGpuHostContextRejected)
        {
            owner->ControlResourceId = 0;
        }
        if (m_pVioGpuDod != NULL)
        {
            m_pVioGpuDod->RecordNativeContextCreateDiagnostic(VioGpuNativeContextCreateControlBlob,
                                                              stageResult == VioGpuHostContextConfirmed ? STATUS_SUCCESS
                                                                                                        : STATUS_DEVICE_NOT_READY,
                                                              static_cast<DWORD>(stageResult));
        }
    }
    if (stageResult == VioGpuHostContextConfirmed)
    {
        ULONGLONG controlOffset = 0;
        PVOID controlAddress = NULL;
        if (!AllocateNativeControlSlotLocked(&controlOffset, &controlAddress))
        {
            stageResult = VioGpuHostContextNotSubmitted;
            if (m_pVioGpuDod != NULL)
            {
                m_pVioGpuDod->RecordNativeContextCreateDiagnostic(VioGpuNativeContextCreateControlMap,
                                                                  STATUS_DEVICE_NOT_READY,
                                                                  static_cast<DWORD>(stageResult));
            }
        }
        else
        {
            owner->ControlBarOffset = controlOffset;
            UINT hostVisibleBar = MAXUINT;
            ULONGLONG hostVisibleOffset = 0;
            ULONGLONG hostVisibleSize = 0;
            if (m_PciResources.QueryHostVisibleRegion(&hostVisibleBar, &hostVisibleOffset, &hostVisibleSize))
            {
                owner->ControlHostVisibleBar = hostVisibleBar;
                owner->ControlHostVisibleOffset = hostVisibleOffset;
                owner->ControlHostVisibleSize = hostVisibleSize;
            }
            stageResult = m_CtrlQueue.MapNativeControlBlob(resourceId, controlOffset);
            VIOGPU_NATIVE_MAP_RESPONSE_DIAGNOSTIC mapResponse = {};
            m_CtrlQueue.GetLastNativeMapResponseDiagnostic(&mapResponse);
            if (m_pVioGpuDod != NULL)
            {
                m_pVioGpuDod->RecordNativeContextMapResponseDiagnostic(&mapResponse);
            }
            DWORD controlMapDetail = static_cast<DWORD>(stageResult);
            if (stageResult == VioGpuHostContextConfirmed)
            {
                owner->ControlMapped = TRUE;
                NTSTATUS mapStatus = m_PciResources.MapHostVisibleAddress(controlOffset,
                                                                          VIOGPU_NATIVE_CONTROL_BLOB_SIZE,
                                                                          &controlAddress);
                owner->ControlMapStatus = static_cast<ULONG>(mapStatus);
                PHYSICAL_ADDRESS mappedPhysicalAddress = {};
                ULONGLONG mappedRegionOffset = 0;
                ULONGLONG mappedLength = 0;
                BOOLEAN mappingKnown = NT_SUCCESS(mapStatus) && controlAddress != NULL &&
                                       m_PciResources.QueryHostVisibleMapping(&mappedPhysicalAddress,
                                                                              &mappedRegionOffset,
                                                                              &mappedLength);
                if (m_pVioGpuDod != NULL)
                {
                    m_pVioGpuDod->RecordNativeContextMapMemoryDiagnostic(mapStatus,
                                                                         mappingKnown ? static_cast<ULONGLONG>(mappedPhysicalAddress.QuadPart)
                                                                                      : 0,
                                                                         mappingKnown ? mappedLength : 0,
                                                                         hostVisibleBar,
                                                                         mappingKnown ? mappedRegionOffset
                                                                                      : controlOffset,
                                                                         TRUE,
                                                                         NT_SUCCESS(mapStatus) && controlAddress != NULL);
                }
                if (!NT_SUCCESS(mapStatus) || controlAddress == NULL)
                {
                    controlMapDetail = static_cast<DWORD>(mapStatus);
                    stageResult = VioGpuHostContextNotSubmitted;
                }
                else
                {
                    owner->ControlAddress = controlAddress;
                }
            }
            else if (m_pVioGpuDod != NULL)
            {
                // A rejected host map never attempted DxgkCbMapMemory.  Clear the
                // commit marker so a reader cannot reuse an earlier local BAR map.
                m_pVioGpuDod->RecordNativeContextMapMemoryDiagnostic(STATUS_DEVICE_NOT_READY,
                                                                     0,
                                                                     0,
                                                                     hostVisibleBar,
                                                                     controlOffset,
                                                                     FALSE,
                                                                     FALSE);
            }
            if (m_pVioGpuDod != NULL)
            {
                m_pVioGpuDod->RecordNativeContextCreateDiagnostic(VioGpuNativeContextCreateControlMap,
                                                                  stageResult == VioGpuHostContextConfirmed ? STATUS_SUCCESS
                                                                                                            : STATUS_DEVICE_NOT_READY,
                                                                  stageResult == VioGpuHostContextConfirmed ? static_cast<DWORD>(stageResult)
                                                                                                            : controlMapDetail);
            }
        }
    }
    if (stageResult == VioGpuHostContextConfirmed)
    {
        stageResult = QueryNativeContextParameterLocked(owner, MSM_PARAM_VA_START, &vaStart);
        if (m_pVioGpuDod != NULL)
        {
            m_pVioGpuDod->RecordNativeContextCreateDiagnostic(VioGpuNativeContextCreateVaStart,
                                                              stageResult == VioGpuHostContextConfirmed ? STATUS_SUCCESS
                                                                                                        : STATUS_DEVICE_NOT_READY,
                                                              static_cast<DWORD>(stageResult));
        }
    }
    if (stageResult == VioGpuHostContextConfirmed)
    {
        stageResult = QueryNativeContextParameterLocked(owner, MSM_PARAM_VA_SIZE, &vaSize);
        if (m_pVioGpuDod != NULL)
        {
            m_pVioGpuDod->RecordNativeContextCreateDiagnostic(VioGpuNativeContextCreateVaSize,
                                                              stageResult == VioGpuHostContextConfirmed ? STATUS_SUCCESS
                                                                                                        : STATUS_DEVICE_NOT_READY,
                                                              static_cast<DWORD>(stageResult));
        }
    }
    if (stageResult == VioGpuHostContextConfirmed &&
        (vaStart == 0 || vaSize == 0 || (vaStart & (PAGE_SIZE - 1)) != 0 || (vaSize & (PAGE_SIZE - 1)) != 0 ||
         vaStart > MAXULONGLONG - vaSize))
    {
        m_CtrlQueue.PoisonSynchronousRequests();
        stageResult = VioGpuHostContextUnknown;
    }
    if (stageResult == VioGpuHostContextConfirmed)
    {
        stageResult = CreateNativeSubmitQueueLocked(owner, &submitQueueId);
        if (m_pVioGpuDod != NULL)
        {
            m_pVioGpuDod->RecordNativeContextCreateDiagnostic(VioGpuNativeContextCreateSubmitQueue,
                                                              stageResult == VioGpuHostContextConfirmed ? STATUS_SUCCESS
                                                                                                        : STATUS_DEVICE_NOT_READY,
                                                              static_cast<DWORD>(stageResult));
        }
    }
#endif

    BOOLEAN stillCurrent = stageResult == VioGpuHostContextConfirmed && m_CtrlQueue.IsSynchronousRequestsHealthy() &&
                           InterlockedCompareExchange(&m_NativeContextState,
                                                      VioGpuNativeContextOffline,
                                                      VioGpuNativeContextOffline) == VioGpuNativeContextReady &&
                           InterlockedCompareExchange(&m_NativeContextGeneration, 0, 0) == generation &&
                           (ULONGLONG)InterlockedCompareExchange64(&m_NativeContextResetGeneration,
                                                                   0,
                                                                   0) == resetGeneration;
    if (!stillCurrent)
    {
        if (m_pVioGpuDod != NULL)
        {
            m_pVioGpuDod->RecordNativeContextCreateDiagnostic(VioGpuNativeContextCreateCurrent,
                                                              STATUS_DEVICE_NOT_READY,
                                                              static_cast<DWORD>(stageResult));
        }
        BOOLEAN generationCurrent = InterlockedCompareExchange(&m_NativeContextGeneration, 0, 0) == generation &&
                                    (ULONGLONG)InterlockedCompareExchange64(&m_NativeContextResetGeneration,
                                                                            0,
                                                                            0) == resetGeneration &&
                                    InterlockedCompareExchange(&m_NativeContextState,
                                                               VioGpuNativeContextOffline,
                                                               VioGpuNativeContextOffline) == VioGpuNativeContextReady;
        BOOLEAN ownerRetired = FALSE;
        if (!hostContextCreated &&
            (createResult == VioGpuHostContextNotSubmitted || createResult == VioGpuHostContextRejected))
        {
            RetireNativeContextOwnerLocked(owner);
            ownerRetired = TRUE;
        }
        else if (hostContextCreated && stageResult != VioGpuHostContextUnknown &&
                 m_CtrlQueue.IsSynchronousRequestsHealthy() && generationCurrent)
        {
#if defined(VIOGPU_NATIVE_CONTEXT)
            VIOGPU_HOST_CONTEXT_RESULT cleanupResult = DestroyNativeContextHostObjectsLocked(owner);
#else
            VIOGPU_HOST_CONTEXT_RESULT cleanupResult = m_CtrlQueue.DestroyNativeContext(contextId);
#endif
            if (cleanupResult == VioGpuHostContextConfirmed || cleanupResult == VioGpuHostContextRejected)
            {
                RetireNativeContextOwnerLocked(owner);
                ownerRetired = TRUE;
            }
        }
        if (!ownerRetired)
        {
            owner->Registration = NULL;
            FailNativeContextAtAnyIrql(VioGpuNativeFailSiteControlSlotRetire);
        }
        KeAcquireSpinLock(&context->BindingLock, &oldIrql);
        context->Adapter = NULL;
        context->Owner = NULL;
        context->Generation = 0;
        context->ResetGeneration = 0;
        context->ContextId = 0;
        context->VaStart = 0;
        context->VaSize = 0;
        context->SubmitQueueId = 0;
        InterlockedExchange(&context->State, VioGpuNativeContextDead);
        KeReleaseSpinLock(&context->BindingLock, oldIrql);
        KeReleaseMutex(&m_NativeContextLifecycleMutex, FALSE);
        return STATUS_DEVICE_NOT_READY;
    }

    owner->State = VioGpuNativeContextOwnerLive;
    KeAcquireSpinLock(&context->BindingLock, &oldIrql);
#if defined(VIOGPU_NATIVE_CONTEXT)
    context->VaStart = vaStart;
    context->VaSize = vaSize;
    context->SubmitQueueId = submitQueueId;
#endif
    context->AllocationClosing = FALSE;
    context->Registered = TRUE;
    InterlockedExchange(&context->State, VioGpuNativeContextLive);
    KeReleaseSpinLock(&context->BindingLock, oldIrql);
    KeReleaseMutex(&m_NativeContextLifecycleMutex, FALSE);
    if (m_pVioGpuDod != NULL)
    {
        m_pVioGpuDod->RecordNativeContextCreateDiagnostic(VioGpuNativeContextCreateComplete, STATUS_SUCCESS, contextId);
    }
    return STATUS_SUCCESS;
}

__declspec(code_seg(".text")) NTSTATUS VioGpuAdapter::DestroyNativeContext(_Inout_ VIOGPU_NATIVE_CONTEXT_REGISTRATION *context,
                                                                           _Out_ BOOLEAN *released)
{
    PAGED_CODE();

    if (context == NULL || released == NULL || KeGetCurrentIrql() != PASSIVE_LEVEL)
    {
        return STATUS_INVALID_PARAMETER;
    }
    *released = FALSE;

#if defined(VIOGPU_NATIVE_CONTEXT)
    UINT initialContextId = 0;
    DWORD initialContextState = VioGpuNativeContextDead;
    DWORD initialOwnerState = VioGpuNativeContextOwnerCreating;
    BOOLEAN initialOwnerRetained = FALSE;
    KIRQL diagnosticIrql;
    KeAcquireSpinLock(&context->BindingLock, &diagnosticIrql);
    initialContextId = context->ContextId;
    initialContextState = static_cast<DWORD>(InterlockedCompareExchange(&context->State,
                                                                        VioGpuNativeContextDead,
                                                                        VioGpuNativeContextDead));
    if (context->Owner != NULL)
    {
        initialOwnerState = static_cast<DWORD>(context->Owner->State);
        initialOwnerRetained = TRUE;
    }
    KeReleaseSpinLock(&context->BindingLock, diagnosticIrql);

    if (m_pVioGpuDod != NULL)
    {
        m_pVioGpuDod->RecordNativeContextDestroyDiagnostic(VioGpuNativeContextDestroyEntered,
                                                           STATUS_PENDING,
                                                           0,
                                                           VioGpuHostContextUnknown,
                                                           initialContextId,
                                                           initialContextState,
                                                           initialOwnerState,
                                                           FALSE,
                                                           FALSE,
                                                           initialOwnerRetained);
    }
#endif

    NTSTATUS status = WaitNativeContextLifecycle();
    if (status != STATUS_SUCCESS)
    {
#if defined(VIOGPU_NATIVE_CONTEXT)
        if (m_pVioGpuDod != NULL)
        {
            m_pVioGpuDod->RecordNativeContextDestroyDiagnostic(VioGpuNativeContextDestroyRundown,
                                                               status,
                                                               0,
                                                               VioGpuHostContextUnknown,
                                                               initialContextId,
                                                               initialContextState,
                                                               initialOwnerState,
                                                               FALSE,
                                                               FALSE,
                                                               initialOwnerRetained);
        }
#endif
        return status;
    }

    KIRQL oldIrql;
    KeAcquireSpinLock(&context->BindingLock, &oldIrql);
    LONG objectState = InterlockedCompareExchange(&context->State, VioGpuNativeContextDead, VioGpuNativeContextDead);
    if (objectState == VioGpuNativeContextDead && context->Adapter == NULL && !context->Registered)
    {
        if (context->AllocationReferences != 0 || !IsListEmpty(&context->AllocationRanges))
        {
            UINT contextId = context->ContextId;
            DWORD ownerState = context->Owner == NULL ? VioGpuNativeContextOwnerCreating
                                                      : static_cast<DWORD>(context->Owner->State);
            BOOLEAN ownerRetained = context->Owner != NULL;
            KeReleaseSpinLock(&context->BindingLock, oldIrql);
            KeReleaseMutex(&m_NativeContextLifecycleMutex, FALSE);
#if defined(VIOGPU_NATIVE_CONTEXT)
            if (m_pVioGpuDod != NULL)
            {
                m_pVioGpuDod->RecordNativeContextDestroyDiagnostic(VioGpuNativeContextDestroyBusy,
                                                                   STATUS_DEVICE_BUSY,
                                                                   1,
                                                                   VioGpuHostContextUnknown,
                                                                   contextId,
                                                                   static_cast<DWORD>(objectState),
                                                                   ownerState,
                                                                   FALSE,
                                                                   FALSE,
                                                                   ownerRetained);
            }
#endif
            return STATUS_DEVICE_BUSY;
        }
        if (context->Owner != NULL || context->Generation != 0 || context->ResetGeneration != 0 ||
            context->ContextId != 0 || context->VaStart != 0 || context->VaSize != 0 || context->SubmitQueueId != 0)
        {
            UINT contextId = context->ContextId;
            DWORD ownerState = context->Owner == NULL ? VioGpuNativeContextOwnerCreating
                                                      : static_cast<DWORD>(context->Owner->State);
            BOOLEAN ownerRetained = context->Owner != NULL;
            KeReleaseSpinLock(&context->BindingLock, oldIrql);
            KeReleaseMutex(&m_NativeContextLifecycleMutex, FALSE);
            FailNativeContextAtAnyIrql(VioGpuNativeFailSiteControlSlotState);
#if defined(VIOGPU_NATIVE_CONTEXT)
            if (m_pVioGpuDod != NULL)
            {
                m_pVioGpuDod->RecordNativeContextDestroyDiagnostic(VioGpuNativeContextDestroyBusy,
                                                                   STATUS_INVALID_DEVICE_STATE,
                                                                   2,
                                                                   VioGpuHostContextUnknown,
                                                                   contextId,
                                                                   static_cast<DWORD>(objectState),
                                                                   ownerState,
                                                                   FALSE,
                                                                   FALSE,
                                                                   ownerRetained);
            }
#endif
            return STATUS_INVALID_DEVICE_STATE;
        }
        KeReleaseSpinLock(&context->BindingLock, oldIrql);
        *released = TRUE;
        KeReleaseMutex(&m_NativeContextLifecycleMutex, FALSE);
#if defined(VIOGPU_NATIVE_CONTEXT)
        if (m_pVioGpuDod != NULL)
        {
            m_pVioGpuDod->RecordNativeContextDestroyDiagnostic(VioGpuNativeContextDestroyComplete,
                                                               STATUS_SUCCESS,
                                                               0,
                                                               VioGpuHostContextConfirmed,
                                                               0,
                                                               VioGpuNativeContextDead,
                                                               VioGpuNativeContextOwnerCreating,
                                                               TRUE,
                                                               FALSE,
                                                               FALSE);
        }
#endif
        return STATUS_SUCCESS;
    }
    VIOGPU_NATIVE_CONTEXT_OWNER *owner = context->Owner;
    BOOLEAN liveContext = objectState == VioGpuNativeContextLive && context->Adapter == this && context->Registered &&
                          owner != NULL && owner->Registration == context &&
                          owner->State == VioGpuNativeContextOwnerLive && owner->Generation == context->Generation &&
                          owner->ResetGeneration == context->ResetGeneration && owner->ContextId == context->ContextId;
#if defined(VIOGPU_NATIVE_CONTEXT)
    liveContext = liveContext && owner->ControlResourceCreated && owner->ControlMapped &&
                  owner->ControlResourceId != 0 && owner->ControlBlobSize == VIOGPU_NATIVE_CONTROL_BLOB_SIZE &&
                  owner->ControlAddress != NULL && owner->SubmitQueueCreated && owner->SubmitQueueId != 0 &&
                  context->SubmitQueueId == owner->SubmitQueueId && context->VaStart != 0 && context->VaSize != 0;
#endif
    BOOLEAN retryingDestroy = objectState == VioGpuNativeContextDestroying && context->Adapter == this &&
                              !context->Registered && owner != NULL && owner->Registration == context &&
                              owner->State == VioGpuNativeContextOwnerDestroying &&
                              owner->Generation == context->Generation &&
                              owner->ResetGeneration == context->ResetGeneration &&
                              owner->ContextId == context->ContextId;
    if (!liveContext && !retryingDestroy)
    {
        UINT contextId = context->ContextId;
        DWORD ownerState = owner == NULL ? VioGpuNativeContextOwnerCreating : static_cast<DWORD>(owner->State);
        BOOLEAN ownerRetained = owner != NULL;
        KeReleaseSpinLock(&context->BindingLock, oldIrql);
        KeReleaseMutex(&m_NativeContextLifecycleMutex, FALSE);
#if defined(VIOGPU_NATIVE_CONTEXT)
        if (m_pVioGpuDod != NULL)
        {
            m_pVioGpuDod->RecordNativeContextDestroyDiagnostic(VioGpuNativeContextDestroyBusy,
                                                               STATUS_INVALID_HANDLE,
                                                               3,
                                                               VioGpuHostContextUnknown,
                                                               contextId,
                                                               static_cast<DWORD>(objectState),
                                                               ownerState,
                                                               FALSE,
                                                               FALSE,
                                                               ownerRetained);
        }
#endif
        return STATUS_INVALID_HANDLE;
    }
    if (ReadNativeAllocationCount(owner) != 0 || context->AllocationReferences != 0 ||
        !IsListEmpty(&context->AllocationRanges))
    {
        UINT contextId = context->ContextId;
        DWORD ownerState = owner == NULL ? VioGpuNativeContextOwnerCreating : static_cast<DWORD>(owner->State);
        BOOLEAN ownerRetained = owner != NULL;
        KeReleaseSpinLock(&context->BindingLock, oldIrql);
        KeReleaseMutex(&m_NativeContextLifecycleMutex, FALSE);
#if defined(VIOGPU_NATIVE_CONTEXT)
        if (m_pVioGpuDod != NULL)
        {
            m_pVioGpuDod->RecordNativeContextDestroyDiagnostic(VioGpuNativeContextDestroyBusy,
                                                               STATUS_DEVICE_BUSY,
                                                               4,
                                                               VioGpuHostContextUnknown,
                                                               contextId,
                                                               static_cast<DWORD>(objectState),
                                                               ownerState,
                                                               FALSE,
                                                               retryingDestroy,
                                                               ownerRetained);
        }
#endif
        return STATUS_DEVICE_BUSY;
    }

    LONG contextGeneration = context->Generation;
    ULONGLONG contextResetGeneration = context->ResetGeneration;
    UINT diagnosticContextId = context->ContextId;
#if !defined(VIOGPU_NATIVE_CONTEXT)
    UINT contextId = context->ContextId;
#endif
    if (!retryingDestroy)
    {
        InterlockedExchange(&context->State, VioGpuNativeContextDestroying);
        context->Registered = FALSE;
        owner->State = VioGpuNativeContextOwnerDestroying;
    }
    KeReleaseSpinLock(&context->BindingLock, oldIrql);

#if defined(VIOGPU_NATIVE_CONTEXT)
    if (m_pVioGpuDod != NULL)
    {
        m_pVioGpuDod->RecordNativeContextDestroyDiagnostic(VioGpuNativeContextDestroyMarked,
                                                           STATUS_PENDING,
                                                           0,
                                                           VioGpuHostContextUnknown,
                                                           diagnosticContextId,
                                                           VioGpuNativeContextDestroying,
                                                           VioGpuNativeContextOwnerDestroying,
                                                           FALSE,
                                                           retryingDestroy,
                                                           TRUE);
    }
#endif

    LONG generation = InterlockedCompareExchange(&m_NativeContextGeneration, 0, 0);
    /* Evaluate every currency term separately instead of short-circuiting.
     * A teardown that cannot reach the Host retains its owner for retry, and
     * the persisted diagnostic previously could not distinguish which term
     * blocked it.  Each term below is a side-effect-free atomic read, so
     * evaluating all of them is equivalent to the short-circuited predicate. */
    LONG nativeContextState = InterlockedCompareExchange(&m_NativeContextState,
                                                         VioGpuNativeContextOffline,
                                                         VioGpuNativeContextOffline);
    ULONGLONG adapterResetGeneration = (ULONGLONG)InterlockedCompareExchange64(&m_NativeContextResetGeneration, 0, 0);
    BOOLEAN generationCurrent = contextGeneration == generation;
    BOOLEAN contextResetGenerationValid = contextResetGeneration != 0;
    BOOLEAN resetGenerationCurrent = contextResetGeneration == adapterResetGeneration;
    BOOLEAN nativeContextReady = nativeContextState == VioGpuNativeContextReady;
    BOOLEAN synchronousRequestsHealthy = m_CtrlQueue.IsSynchronousRequestsHealthy();
#if defined(VIOGPU_NATIVE_CONTEXT)
    BOOLEAN hardwareResetRequested = m_pVioGpuDod != NULL && m_pVioGpuDod->IsHardwareResetRequested();
    DWORD currencyTerms = (generationCurrent ? (DWORD)VioGpuNativeContextCurrencyGeneration : 0U) |
                          (contextResetGenerationValid ? (DWORD)VioGpuNativeContextCurrencyResetGenerationValid : 0U) |
                          (resetGenerationCurrent ? (DWORD)VioGpuNativeContextCurrencyResetGeneration : 0U) |
                          (nativeContextReady ? (DWORD)VioGpuNativeContextCurrencyReady : 0U) |
                          (synchronousRequestsHealthy ? (DWORD)VioGpuNativeContextCurrencySynchronous : 0U) |
                          (hardwareResetRequested ? (DWORD)VioGpuNativeContextCurrencyHardwareResetRequested : 0U) |
                          ((((DWORD)nativeContextState) << VioGpuNativeContextCurrencyStateShift) &
                           (DWORD)VioGpuNativeContextCurrencyStateMask);
#endif
    BOOLEAN current = generationCurrent && contextResetGenerationValid && resetGenerationCurrent &&
                      nativeContextReady && synchronousRequestsHealthy;

    VIOGPU_HOST_CONTEXT_RESULT destroyResult = VioGpuHostContextUnknown;
#if defined(VIOGPU_NATIVE_CONTEXT)
    if (m_pVioGpuDod != NULL)
    {
        m_pVioGpuDod->RecordNativeContextDestroyDiagnostic(VioGpuNativeContextDestroyHostBegin,
                                                           STATUS_PENDING,
                                                           current ? 1U : 0U,
                                                           VioGpuHostContextUnknown,
                                                           diagnosticContextId,
                                                           VioGpuNativeContextDestroying,
                                                           VioGpuNativeContextOwnerDestroying,
                                                           FALSE,
                                                           retryingDestroy,
                                                           TRUE);
    }
#endif
    if (current)
    {
#if defined(VIOGPU_NATIVE_CONTEXT)
        destroyResult = DestroyNativeContextHostObjectsLocked(owner);
#else
        destroyResult = m_CtrlQueue.DestroyNativeContext(contextId);
#endif
    }
    if (destroyResult != VioGpuHostContextConfirmed && destroyResult != VioGpuHostContextRejected)
    {
        DbgPrintEx(DPFLTR_DEFAULT_ID,
                   DPFLTR_ERROR_LEVEL,
                   "viogpu context destroy: Host cleanup incomplete; owner retained for retry\n");
        status = STATUS_DEVICE_BUSY;
        KeReleaseMutex(&m_NativeContextLifecycleMutex, FALSE);
#if defined(VIOGPU_NATIVE_CONTEXT)
        if (m_pVioGpuDod != NULL)
        {
            if (!synchronousRequestsHealthy)
            {
                VIOGPU_SYNCHRONOUS_TIMEOUT_DIAGNOSTIC timeoutDiagnostic;
                BOOLEAN haveTimeout = m_CtrlQueue.GetFirstSynchronousTimeout(&timeoutDiagnostic);
                m_pVioGpuDod->RecordNativeSynchronousPoisonDiagnostic(m_CtrlQueue.SynchronousEpochStateValue(),
                                                                      m_CtrlQueue.SynchronousEpochGenerationValue(),
                                                                      m_CtrlQueue.SynchronousPoisonCallerRva(),
                                                                      haveTimeout ? &timeoutDiagnostic : NULL);
            }
            m_pVioGpuDod->RecordNativeContextDestroyDiagnostic(VioGpuNativeContextDestroyHostResult,
                                                               status,
                                                               currencyTerms,
                                                               static_cast<DWORD>(destroyResult),
                                                               diagnosticContextId,
                                                               VioGpuNativeContextDestroying,
                                                               VioGpuNativeContextOwnerDestroying,
                                                               FALSE,
                                                               retryingDestroy,
                                                               TRUE);
        }
#endif
        return status;
    }

#if defined(VIOGPU_NATIVE_CONTEXT)
    if (m_pVioGpuDod != NULL)
    {
        m_pVioGpuDod->RecordNativeContextDestroyDiagnostic(VioGpuNativeContextDestroyHostResult,
                                                           STATUS_SUCCESS,
                                                           0,
                                                           static_cast<DWORD>(destroyResult),
                                                           diagnosticContextId,
                                                           VioGpuNativeContextDestroying,
                                                           VioGpuNativeContextOwnerDestroying,
                                                           FALSE,
                                                           retryingDestroy,
                                                           TRUE);
    }
#endif
    RetireNativeContextOwnerLocked(owner);
#if defined(VIOGPU_NATIVE_CONTEXT)
    if (m_pVioGpuDod != NULL)
    {
        m_pVioGpuDod->RecordNativeContextDestroyDiagnostic(VioGpuNativeContextDestroyRetired,
                                                           STATUS_SUCCESS,
                                                           0,
                                                           static_cast<DWORD>(destroyResult),
                                                           diagnosticContextId,
                                                           VioGpuNativeContextDestroying,
                                                           VioGpuNativeContextOwnerDestroying,
                                                           FALSE,
                                                           retryingDestroy,
                                                           FALSE);
    }
#endif
    KeAcquireSpinLock(&context->BindingLock, &oldIrql);
    context->Adapter = NULL;
    context->Owner = NULL;
    context->Generation = 0;
    context->ResetGeneration = 0;
    context->ContextId = 0;
    context->VaStart = 0;
    context->VaSize = 0;
    context->SubmitQueueId = 0;
    context->AllocationClosing = FALSE;
    InterlockedExchange(&context->State, VioGpuNativeContextDead);
    KeReleaseSpinLock(&context->BindingLock, oldIrql);
    *released = TRUE;
    status = STATUS_SUCCESS;
    KeReleaseMutex(&m_NativeContextLifecycleMutex, FALSE);
#if defined(VIOGPU_NATIVE_CONTEXT)
    if (m_pVioGpuDod != NULL)
    {
        m_pVioGpuDod->RecordNativeContextDestroyDiagnostic(VioGpuNativeContextDestroyComplete,
                                                           status,
                                                           0,
                                                           static_cast<DWORD>(destroyResult),
                                                           diagnosticContextId,
                                                           VioGpuNativeContextDead,
                                                           VioGpuNativeContextOwnerDestroying,
                                                           TRUE,
                                                           retryingDestroy,
                                                           FALSE);
    }
#endif
    return status;
}

__declspec(code_seg(".text")) __declspec(noinline) NTSTATUS VioGpuAdapter::WaitScanoutLifecycle(void)
{
    ULONG_PTR imageBase = reinterpret_cast<ULONG_PTR>(&__ImageBase);
    ULONG_PTR returnAddress = reinterpret_cast<ULONG_PTR>(_ReturnAddress());
    ULONG_PTR callerRva = returnAddress >= imageBase ? returnAddress - imageBase : 0;
    for (UINT attempt = 0; attempt < 3; ++attempt)
    {
        LARGE_INTEGER scanoutTimeout;
        scanoutTimeout.QuadPart = -5LL * 10 * 1000 * 1000;
        NTSTATUS waitStatus = KeWaitForSingleObject(&m_2DScanoutMutex, Executive, KernelMode, FALSE, &scanoutTimeout);
        if (waitStatus == STATUS_SUCCESS)
        {
            if (m_pVioGpuDod != NULL)
            {
                m_pVioGpuDod->RecordScanoutWaitHolder(callerRva);
            }
            return waitStatus;
        }
        if (m_pVioGpuDod != NULL)
        {
            m_pVioGpuDod->RecordScanoutWaitTimeout();
        }
    }
    if (m_pVioGpuDod != NULL)
    {
        m_pVioGpuDod->RecordScanoutWaitGaveUp();
    }
    return STATUS_TIMEOUT;
}

__declspec(code_seg(".text")) __declspec(noinline) NTSTATUS VioGpuAdapter::WaitNativeContextLifecycle(void)
{
    ULONG_PTR imageBase = reinterpret_cast<ULONG_PTR>(&__ImageBase);
    ULONG_PTR returnAddress = reinterpret_cast<ULONG_PTR>(_ReturnAddress());
    ULONG_PTR callerRva = returnAddress >= imageBase ? returnAddress - imageBase : 0;
    for (UINT attempt = 0; attempt < 3; ++attempt)
    {
        LARGE_INTEGER lifecycleTimeout;
        lifecycleTimeout.QuadPart = -10LL * 10 * 1000 * 1000;
        NTSTATUS waitStatus = KeWaitForSingleObject(&m_NativeContextLifecycleMutex,
                                                    Executive,
                                                    KernelMode,
                                                    FALSE,
                                                    &lifecycleTimeout);
        if (waitStatus == STATUS_SUCCESS)
        {
            if (m_pVioGpuDod != NULL)
            {
                m_pVioGpuDod->RecordNativeContextLifecycleHolder(callerRva);
            }
            return waitStatus;
        }
        if (m_pVioGpuDod != NULL)
        {
            m_pVioGpuDod->RecordNativeContextLifecycleTimeout();
            m_pVioGpuDod->RecordNativeContextLifecycleTimeoutStage();
            m_pVioGpuDod->RecordNativeContextLifecycleHeld();
        }
    }
    if (m_pVioGpuDod != NULL)
    {
        m_pVioGpuDod->RecordNativeContextLifecycleGaveUp();
    }
    // STATUS_TIMEOUT is an NT_SUCCESS wait result, but no mutex was acquired.
    // This helper also feeds operation/DDI callers: never let an unsatisfied
    // wait masquerade as successful context construction at those boundaries.
    return STATUS_IO_TIMEOUT;
}

__declspec(code_seg(".text")) BOOLEAN VioGpuAdapter::AcquireNativeContextSnapshot(_Inout_ VIOGPU_NATIVE_CONTEXT_REGISTRATION *context,
                                                                                  _Out_ VIOGPU_NATIVE_CONTEXT_SNAPSHOT *snapshot)
{
    if (context == NULL || snapshot == NULL || KeGetCurrentIrql() != PASSIVE_LEVEL)
    {
        return FALSE;
    }

    RtlZeroMemory(snapshot, sizeof(*snapshot));
    VioGpuAdapter *adapter = ReferenceNativeContextAdapter(context);
    if (adapter == NULL)
    {
        return FALSE;
    }

    NTSTATUS status = adapter->WaitNativeContextLifecycle();
    if (status != STATUS_SUCCESS)
    {
        DereferenceNativeContextAdapter(adapter);
        return FALSE;
    }

    KIRQL oldIrql;
    KeAcquireSpinLock(&context->BindingLock, &oldIrql);
    BOOLEAN acquired = context->Adapter == adapter && context->Owner != NULL && context->Registered &&
                       context->Generation != 0 && context->ResetGeneration != 0 && context->ContextId != 0 &&
#if defined(VIOGPU_NATIVE_CONTEXT)
                       context->SubmitQueueId != 0 && context->Owner->SubmitQueueCreated &&
                       context->Owner->SubmitQueueId == context->SubmitQueueId &&
#endif
                       InterlockedCompareExchange(&context->State,
                                                  VioGpuNativeContextDead,
                                                  VioGpuNativeContextDead) == VioGpuNativeContextLive;
    if (acquired)
    {
        snapshot->Adapter = adapter;
        snapshot->Owner = context->Owner;
        snapshot->Registration = context;
        snapshot->Generation = context->Generation;
        snapshot->ResetGeneration = context->ResetGeneration;
        snapshot->ContextId = context->ContextId;
        snapshot->VaStart = context->VaStart;
        snapshot->VaSize = context->VaSize;
        snapshot->SubmitQueueId = context->SubmitQueueId;
    }
    KeReleaseSpinLock(&context->BindingLock, oldIrql);

    if (acquired && !adapter->IsNativeContextGenerationCurrent(snapshot->Generation, snapshot->ResetGeneration))
    {
        RtlZeroMemory(snapshot, sizeof(*snapshot));
        acquired = FALSE;
    }
    if (!acquired)
    {
        KeReleaseMutex(&adapter->m_NativeContextLifecycleMutex, FALSE);
        DereferenceNativeContextAdapter(adapter);
    }
    return acquired;
}

__declspec(code_seg(".text")) BOOLEAN VioGpuAdapter::AcquireNativeContextSnapshotForAllocation(_In_ ULONGLONG requestedIova,
                                                                                               _In_ SIZE_T backingSize,
                                                                                               _In_ ULONGLONG expectedResetGeneration,
                                                                                               _In_ UINT expectedContextId,
                                                                                               _Out_ VIOGPU_NATIVE_CONTEXT_SNAPSHOT *snapshot)
{
    PAGED_CODE();

    if (snapshot == NULL || requestedIova == 0 || backingSize == 0 || expectedResetGeneration == 0 ||
        expectedContextId == 0 || (requestedIova & (PAGE_SIZE - 1)) != 0 || (backingSize & (PAGE_SIZE - 1)) != 0 ||
        requestedIova > MAXULONGLONG - ((ULONGLONG)backingSize - 1) || KeGetCurrentIrql() != PASSIVE_LEVEL)
    {
        return FALSE;
    }
    RtlZeroMemory(snapshot, sizeof(*snapshot));

    if (!ExAcquireRundownProtection(&m_NativeContextReferences))
    {
        return FALSE;
    }

    NTSTATUS status = WaitNativeContextLifecycle();
    if (status != STATUS_SUCCESS)
    {
        ExReleaseRundownProtection(&m_NativeContextReferences);
        return FALSE;
    }

    LONG generation = InterlockedCompareExchange(&m_NativeContextGeneration, 0, 0);
    ULONGLONG resetGeneration = (ULONGLONG)InterlockedCompareExchange64(&m_NativeContextResetGeneration, 0, 0);
    BOOLEAN acquired = FALSE;
    BOOLEAN duplicate = FALSE;
    if (resetGeneration == expectedResetGeneration && IsNativeContextGenerationCurrent(generation, resetGeneration))
    {
        for (PLIST_ENTRY entry = m_NativeContextRegistry.Flink; entry != &m_NativeContextRegistry; entry = entry->Flink)
        {
            VIOGPU_NATIVE_CONTEXT_OWNER *owner = CONTAINING_RECORD(entry, VIOGPU_NATIVE_CONTEXT_OWNER, AdapterLink);
            VIOGPU_NATIVE_CONTEXT_REGISTRATION *context = owner->Registration;
            if (context == NULL || owner->State != VioGpuNativeContextOwnerLive || owner->Generation != generation ||
                owner->ResetGeneration != resetGeneration || owner->ContextId == 0 ||
                owner->ContextId != expectedContextId)
            {
                continue;
            }

            KIRQL oldIrql;
            KeAcquireSpinLock(&context->BindingLock, &oldIrql);
            BOOLEAN matches = context->Adapter == this && context->Owner == owner && context->Registered &&
                              !context->AllocationClosing && context->Generation == generation &&
                              context->ResetGeneration == resetGeneration && context->ContextId == owner->ContextId &&
                              context->VaStart != 0 && context->VaSize != 0 &&
#if defined(VIOGPU_NATIVE_CONTEXT)
                              context->SubmitQueueId != 0 && owner->SubmitQueueCreated &&
                              owner->SubmitQueueId == context->SubmitQueueId &&
#endif
                              (ULONGLONG)backingSize <= context->VaSize && requestedIova >= context->VaStart &&
                              context->VaStart <= MAXULONGLONG - (context->VaSize - 1) &&
                              requestedIova <= context->VaStart + context->VaSize - (ULONGLONG)backingSize &&
                              InterlockedCompareExchange(&context->State,
                                                         VioGpuNativeContextDead,
                                                         VioGpuNativeContextDead) == VioGpuNativeContextLive;
            if (matches && !acquired)
            {
                snapshot->Adapter = this;
                snapshot->Owner = owner;
                snapshot->Registration = context;
                snapshot->Generation = generation;
                snapshot->ResetGeneration = resetGeneration;
                snapshot->ContextId = context->ContextId;
                snapshot->VaStart = context->VaStart;
                snapshot->VaSize = context->VaSize;
                snapshot->SubmitQueueId = context->SubmitQueueId;
                acquired = TRUE;
            }
            else if (matches)
            {
                duplicate = TRUE;
            }
            KeReleaseSpinLock(&context->BindingLock, oldIrql);
            if (duplicate)
            {
                break;
            }
        }
    }

    if (!acquired || duplicate)
    {
        RtlZeroMemory(snapshot, sizeof(*snapshot));
        KeReleaseMutex(&m_NativeContextLifecycleMutex, FALSE);
        ExReleaseRundownProtection(&m_NativeContextReferences);
        if (duplicate)
        {
            FailNativeContextAtAnyIrql(VioGpuNativeFailSiteControlSlotDuplicate);
        }
        return FALSE;
    }
    return TRUE;
}

#pragma code_seg(pop)

BOOLEAN VioGpuAdapter::ReferenceNativeContextAllocation(_In_ const VIOGPU_NATIVE_CONTEXT_SNAPSHOT *snapshot,
                                                        _Out_ VIOGPU_NATIVE_CONTEXT_REGISTRATION **registration)
{
    if (registration == NULL)
    {
        return FALSE;
    }
    *registration = NULL;
    if (snapshot == NULL || snapshot->Adapter == NULL || snapshot->Owner == NULL || snapshot->Registration == NULL ||
        snapshot->Generation <= 0 || snapshot->ResetGeneration == 0 || snapshot->ContextId == 0 ||
        snapshot->SubmitQueueId == 0)
    {
        return FALSE;
    }

    VIOGPU_NATIVE_CONTEXT_REGISTRATION *context = snapshot->Registration;
    KIRQL oldIrql;
    KeAcquireSpinLock(&context->BindingLock, &oldIrql);
    BOOLEAN referenced = context->Adapter == snapshot->Adapter && context->Owner == snapshot->Owner &&
                         snapshot->Owner->Registration == context && context->Registered &&
                         !context->AllocationClosing && context->Generation == snapshot->Generation &&
                         context->ResetGeneration == snapshot->ResetGeneration &&
                         context->ContextId == snapshot->ContextId &&
                         context->SubmitQueueId == snapshot->SubmitQueueId &&
                         context->AllocationReferences != MAXULONG &&
                         InterlockedCompareExchange(&context->State,
                                                    VioGpuNativeContextDead,
                                                    VioGpuNativeContextDead) == VioGpuNativeContextLive;
    if (referenced)
    {
        ++context->AllocationReferences;
        *registration = context;
    }
    KeReleaseSpinLock(&context->BindingLock, oldIrql);
    return referenced;
}

BOOLEAN VioGpuAdapter::DereferenceNativeContextAllocation(_Inout_ VIOGPU_NATIVE_CONTEXT_REGISTRATION *registration)
{
    if (registration == NULL)
    {
        return FALSE;
    }

    KIRQL oldIrql;
    KeAcquireSpinLock(&registration->BindingLock, &oldIrql);
    BOOLEAN dereferenced = registration->AllocationReferences != 0;
    if (dereferenced)
    {
        --registration->AllocationReferences;
    }
    KeReleaseSpinLock(&registration->BindingLock, oldIrql);
    return dereferenced;
}

BOOLEAN VioGpuAdapter::IsNativeContextAllocationBindingRetired(_Inout_ VIOGPU_NATIVE_CONTEXT_REGISTRATION *registration)
{
    if (registration == NULL)
    {
        return FALSE;
    }

    KIRQL oldIrql;
    KeAcquireSpinLock(&registration->BindingLock, &oldIrql);
    BOOLEAN retired = registration->Adapter == NULL && registration->Owner == NULL && !registration->Registered &&
                      registration->Generation == 0 && registration->ResetGeneration == 0 &&
                      registration->ContextId == 0 && registration->VaStart == 0 && registration->VaSize == 0 &&
                      registration->SubmitQueueId == 0 &&
                      InterlockedCompareExchange(&registration->State,
                                                 VioGpuNativeContextDead,
                                                 VioGpuNativeContextDead) == VioGpuNativeContextDead;
    KeReleaseSpinLock(&registration->BindingLock, oldIrql);
    return retired;
}

void VioGpuAdapter::ReleaseNativeContextSnapshot(_Inout_ VIOGPU_NATIVE_CONTEXT_SNAPSHOT *snapshot)
{
    if (snapshot == NULL || snapshot->Adapter == NULL)
    {
        return;
    }
    VioGpuAdapter *adapter = snapshot->Adapter;
    RtlZeroMemory(snapshot, sizeof(*snapshot));
    KeReleaseMutex(&adapter->m_NativeContextLifecycleMutex, FALSE);
    DereferenceNativeContextAdapter(adapter);
}

VioGpuAdapter *VioGpuAdapter::ReferenceNativeContextAdapter(_Inout_ VIOGPU_NATIVE_CONTEXT_REGISTRATION *context)
{
    if (context == NULL)
    {
        return NULL;
    }

    KIRQL oldIrql;
    KeAcquireSpinLock(&context->BindingLock, &oldIrql);
    VioGpuAdapter *adapter = context->Adapter;
    if (adapter == NULL || context->Owner == NULL || !context->Registered || context->Generation == 0 ||
        context->ResetGeneration == 0 || context->ContextId == 0 ||
#if defined(VIOGPU_NATIVE_CONTEXT)
        context->SubmitQueueId == 0 || !context->Owner->SubmitQueueCreated ||
        context->Owner->SubmitQueueId != context->SubmitQueueId ||
#endif
        InterlockedCompareExchange(&context->State,
                                   VioGpuNativeContextDead,
                                   VioGpuNativeContextDead) != VioGpuNativeContextLive ||
        !ExAcquireRundownProtection(&adapter->m_NativeContextReferences))
    {
        adapter = NULL;
    }
    KeReleaseSpinLock(&context->BindingLock, oldIrql);
    return adapter;
}

void VioGpuAdapter::DereferenceNativeContextAdapter(_In_ VioGpuAdapter *adapter)
{
    ExReleaseRundownProtection(&adapter->m_NativeContextReferences);
}

BOOLEAN VioGpuAdapter::IsNativeContextReleased(_Inout_ VIOGPU_NATIVE_CONTEXT_REGISTRATION *context)
{
    if (context == NULL)
    {
        return FALSE;
    }

    KIRQL oldIrql;
    KeAcquireSpinLock(&context->BindingLock, &oldIrql);
    BOOLEAN released = context->Adapter == NULL && context->Owner == NULL && !context->Registered &&
                       context->Generation == 0 && context->ResetGeneration == 0 && context->ContextId == 0 &&
                       context->VaStart == 0 && context->VaSize == 0 && context->SubmitQueueId == 0 &&
                       context->AllocationReferences == 0 && IsListEmpty(&context->AllocationRanges) &&
                       InterlockedCompareExchange(&context->State,
                                                  VioGpuNativeContextDead,
                                                  VioGpuNativeContextDead) == VioGpuNativeContextDead;
    KeReleaseSpinLock(&context->BindingLock, oldIrql);
    return released;
}

BOOLEAN VioGpuAdapter::IsNativeContextGenerationCurrent(_In_ LONG generation, _In_ ULONGLONG resetGeneration)
{
    return !m_pVioGpuDod->IsHardwareResetRequested() &&
           generation == InterlockedCompareExchange(&m_NativeContextGeneration, 0, 0) && resetGeneration != 0 &&
           resetGeneration == (ULONGLONG)InterlockedCompareExchange64(&m_NativeContextResetGeneration, 0, 0) &&
           InterlockedCompareExchange(&m_NativeContextState,
                                      VioGpuNativeContextOffline,
                                      VioGpuNativeContextOffline) == VioGpuNativeContextReady &&
           m_CtrlQueue.IsSynchronousRequestsHealthy();
}

#pragma code_seg(push)
#pragma code_seg("PAGE")

__declspec(code_seg(".text")) void VioGpuAdapter::InvalidateNativeContextRegistrationsLocked(void)
{
    PAGED_CODE();

    for (PLIST_ENTRY entry = m_NativeContextRegistry.Flink; entry != &m_NativeContextRegistry; entry = entry->Flink)
    {
        VIOGPU_NATIVE_CONTEXT_OWNER *owner = CONTAINING_RECORD(entry, VIOGPU_NATIVE_CONTEXT_OWNER, AdapterLink);
        VIOGPU_NATIVE_CONTEXT_REGISTRATION *context = owner->Registration;
        if (context == NULL)
        {
            continue;
        }

        KIRQL oldIrql;
        KeAcquireSpinLock(&context->BindingLock, &oldIrql);
        if (context->Adapter == this && context->Owner == owner)
        {
            InterlockedExchange(&context->State, VioGpuNativeContextDestroying);
            context->Registered = FALSE;
            context->Adapter = NULL;
            context->Owner = NULL;
            context->Generation = 0;
            context->ResetGeneration = 0;
            context->ContextId = 0;
            context->VaStart = 0;
            context->VaSize = 0;
            context->SubmitQueueId = 0;
            InterlockedExchange(&context->State, VioGpuNativeContextDead);
        }
        KeReleaseSpinLock(&context->BindingLock, oldIrql);
        owner->Registration = NULL;
        owner->State = VioGpuNativeContextOwnerDestroying;
    }
}

NTSTATUS VioGpuAdapter::RetireAllNativeContextOwnersLocked(void)
{
    PAGED_CODE();

    while (!IsListEmpty(&m_NativeContextRegistry))
    {
        PLIST_ENTRY entry = m_NativeContextRegistry.Flink;
        VIOGPU_NATIVE_CONTEXT_OWNER *owner = CONTAINING_RECORD(entry, VIOGPU_NATIVE_CONTEXT_OWNER, AdapterLink);
#if defined(VIOGPU_NATIVE_CONTEXT)
        if (owner->ControlAddress != NULL)
        {
            NTSTATUS status = m_PciResources.UnmapHostVisibleAddress(owner->ControlAddress);
            if (!NT_SUCCESS(status))
            {
                return status;
            }
            owner->ControlAddress = NULL;
            owner->ControlBarOffset = 0;
        }
#endif
        RemoveEntryList(entry);
        InitializeListHead(&owner->AdapterLink);
        delete owner;
    }
    return STATUS_SUCCESS;
}

void VioGpuAdapter::Publish2DResetRetirementLocked(void)
{
    PAGED_CODE();

#if defined(VIOGPU_NATIVE_CONTEXT)
    ULONGLONG resetGeneration = static_cast<ULONGLONG>(InterlockedCompareExchange64(&m_NativeContextResetGeneration,
                                                                                    0,
                                                                                    0));
    ULONGLONG retiredGeneration = static_cast<ULONGLONG>(InterlockedCompareExchange64(&m_2DRetiredResetGeneration,
                                                                                      0,
                                                                                      0));
    if (resetGeneration == 0 || resetGeneration < retiredGeneration)
    {
        FailNativeContextAtAnyIrql(VioGpuNativeFailSiteResetRetireGeneration);
        return;
    }
    InterlockedExchange64(&m_2DRetiredResetGeneration, static_cast<LONG64>(resetGeneration));

    NTSTATUS status = KeWaitForSingleObject(&m_2DScanoutMutex, Executive, KernelMode, FALSE, NULL);
    if (status == STATUS_SUCCESS)
    {
        Reconcile2DScanoutAfterResetLocked();
        KeReleaseMutex(&m_2DScanoutMutex, FALSE);
    }
    else
    {
        FailNativeContextAtAnyIrql(VioGpuNativeFailSiteResetRetirePublish);
    }
#endif
}

void VioGpuAdapter::RetireNativeContextOwnerLocked(_Inout_ VIOGPU_NATIVE_CONTEXT_OWNER *owner)
{
    PAGED_CODE();

    RemoveEntryList(&owner->AdapterLink);
    InitializeListHead(&owner->AdapterLink);
    delete owner;
}

__declspec(code_seg(".text")) NTSTATUS VioGpuAdapter::ProbeNativeContextReadiness(void)
{
    PAGED_CODE();

    ClearNativeContextReadiness();
    LONG generation = InterlockedCompareExchange(&m_NativeContextGeneration, 0, 0);
    ULONGLONG resetGeneration = (ULONGLONG)InterlockedCompareExchange64(&m_NativeContextResetGeneration, 0, 0);

    VIOGPU_RECORD_NATIVE_START(m_pVioGpuDod,
                               VioGpuNativeStartCapsetFeatureState,
                               STATUS_PENDING,
                               VioGpuNativeStartDetailNone);
    DWORD missingFeatures = VioGpuNativeStartDetailNone;
    if (!virtio_is_feature_enabled(m_u64GuestFeatures, VIRTIO_GPU_F_VIRGL))
    {
        missingFeatures |= VioGpuNativeStartDetailMissingVirgl;
    }
    if (!virtio_is_feature_enabled(m_u64GuestFeatures, VIRTIO_GPU_F_RESOURCE_BLOB))
    {
        missingFeatures |= VioGpuNativeStartDetailMissingResourceBlob;
    }
    if (!virtio_is_feature_enabled(m_u64GuestFeatures, VIRTIO_GPU_F_CONTEXT_INIT))
    {
        missingFeatures |= VioGpuNativeStartDetailMissingContextInit;
    }
    if (!virtio_is_feature_enabled(m_u64GuestFeatures, VIRTIO_GPU_F_CREATE_GUEST_HANDLE))
    {
        missingFeatures |= VioGpuNativeStartDetailMissingGuestHandle;
    }
    if (missingFeatures != VioGpuNativeStartDetailNone)
    {
        VIOGPU_RECORD_NATIVE_START(m_pVioGpuDod,
                                   VioGpuNativeStartCapsetFeatureState,
                                   STATUS_NOT_SUPPORTED,
                                   missingFeatures);
        return STATUS_NOT_SUPPORTED;
    }

    VIOGPU_RECORD_NATIVE_START(m_pVioGpuDod, VioGpuNativeStartCapsetCount, STATUS_PENDING, m_u32NumCapsets);
    if (m_u32NumCapsets == 0 || m_u32NumCapsets > VIOGPU_MAX_CAPSETS)
    {
        VIOGPU_RECORD_NATIVE_START(m_pVioGpuDod, VioGpuNativeStartCapsetCount, STATUS_NOT_SUPPORTED, m_u32NumCapsets);
        return STATUS_NOT_SUPPORTED;
    }

    GPU_RESP_CAPSET_INFO selectedInfo = {};
    BOOLEAN found = FALSE;
    for (UINT capsetIndex = 0; capsetIndex < m_u32NumCapsets; ++capsetIndex)
    {
        GPU_RESP_CAPSET_INFO info = {};
        VIOGPU_RECORD_NATIVE_START(m_pVioGpuDod, VioGpuNativeStartCapsetInfoQuery, STATUS_PENDING, capsetIndex);
        if (!m_CtrlQueue.QueryCapsetInfo(capsetIndex, &info))
        {
            VIOGPU_RECORD_NATIVE_START(m_pVioGpuDod,
                                       VioGpuNativeStartCapsetInfoQuery,
                                       STATUS_DEVICE_NOT_READY,
                                       capsetIndex);
            return STATUS_DEVICE_NOT_READY;
        }
        if (info.capset_id != VIRTIO_GPU_CAPSET_DRM)
        {
            continue;
        }
        if (found)
        {
            VIOGPU_RECORD_NATIVE_START(m_pVioGpuDod,
                                       VioGpuNativeStartCapsetInfoUnique,
                                       STATUS_NOT_SUPPORTED,
                                       capsetIndex);
            return STATUS_NOT_SUPPORTED;
        }
        selectedInfo = info;
        found = TRUE;
    }

    if (!found)
    {
        VIOGPU_RECORD_NATIVE_START(m_pVioGpuDod,
                                   VioGpuNativeStartCapsetInfoUnique,
                                   STATUS_NOT_SUPPORTED,
                                   m_u32NumCapsets);
        return STATUS_NOT_SUPPORTED;
    }
    VIOGPU_RECORD_NATIVE_START(m_pVioGpuDod,
                               VioGpuNativeStartCapsetInfoLayout,
                               STATUS_PENDING,
                               selectedInfo.capset_max_size);
    if (selectedInfo.capset_max_size < sizeof(GPU_CAPSET_DRM) ||
        selectedInfo.capset_max_size > PAGE_SIZE - sizeof(GPU_CTRL_HDR))
    {
        VIOGPU_RECORD_NATIVE_START(m_pVioGpuDod,
                                   VioGpuNativeStartCapsetInfoLayout,
                                   STATUS_NOT_SUPPORTED,
                                   selectedInfo.capset_max_size);
        return STATUS_NOT_SUPPORTED;
    }

    GPU_CAPSET_DRM capset = {};
    VIOGPU_RECORD_NATIVE_START(m_pVioGpuDod,
                               VioGpuNativeStartCapsetPayloadQuery,
                               STATUS_PENDING,
                               selectedInfo.capset_max_version);
    if (!m_CtrlQueue.QueryCapset(VIRTIO_GPU_CAPSET_DRM,
                                 selectedInfo.capset_max_version,
                                 selectedInfo.capset_max_size,
                                 &capset))
    {
        VIOGPU_RECORD_NATIVE_START(m_pVioGpuDod,
                                   VioGpuNativeStartCapsetPayloadQuery,
                                   STATUS_DEVICE_NOT_READY,
                                   selectedInfo.capset_max_version);
        return STATUS_DEVICE_NOT_READY;
    }

    ULONGLONG vaEnd = capset.msm.va_start + capset.msm.va_size;
    DWORD invalidCapset = VioGpuNativeStartDetailNone;
    if (capset.wire_format_version != VIRTIO_GPU_DRM_WIRE_FORMAT_VERSION)
    {
        invalidCapset |= VioGpuNativeStartDetailInvalidWireVersion;
    }
    if (capset.context_type != VIRTIO_GPU_DRM_CONTEXT_MSM)
    {
        invalidCapset |= VioGpuNativeStartDetailInvalidContextType;
    }
    if (capset.padding != 0)
    {
        invalidCapset |= VioGpuNativeStartDetailInvalidPadding;
    }
    if (capset.version_major != 1 || capset.version_minor < VIOGPU_MINIMUM_MSM_VERSION_MINOR)
    {
        invalidCapset |= VioGpuNativeStartDetailInvalidMsmVersion;
    }
    if (capset.msm.priorities == 0)
    {
        invalidCapset |= VioGpuNativeStartDetailInvalidPriorities;
    }
    if (capset.msm.va_start == 0 || (capset.msm.va_start & (PAGE_SIZE - 1)) != 0)
    {
        invalidCapset |= VioGpuNativeStartDetailInvalidVaStart;
    }
    if (capset.msm.va_size == 0 || (capset.msm.va_size & (PAGE_SIZE - 1)) != 0)
    {
        invalidCapset |= VioGpuNativeStartDetailInvalidVaSize;
    }
    if (vaEnd < capset.msm.va_start)
    {
        invalidCapset |= VioGpuNativeStartDetailInvalidVaRange;
    }
    if (invalidCapset != VioGpuNativeStartDetailNone)
    {
        VIOGPU_RECORD_NATIVE_START(m_pVioGpuDod,
                                   VioGpuNativeStartCapsetPayloadValidation,
                                   STATUS_NOT_SUPPORTED,
                                   invalidCapset);
        return STATUS_NOT_SUPPORTED;
    }
    if (!m_CtrlQueue.IsSynchronousRequestsHealthy())
    {
        VIOGPU_RECORD_NATIVE_START(m_pVioGpuDod,
                                   VioGpuNativeStartCapsetPublish,
                                   STATUS_DEVICE_NOT_READY,
                                   VioGpuNativeStartDetailNone);
        return STATUS_DEVICE_NOT_READY;
    }

    VIOGPU_RECORD_NATIVE_START(m_pVioGpuDod,
                               VioGpuNativeStartCapsetPublish,
                               STATUS_PENDING,
                               VioGpuNativeStartDetailNone);
    KIRQL oldIrql;
    KeAcquireSpinLock(&m_NativeContextReadinessLock, &oldIrql);
    if (!m_CtrlQueue.IsSynchronousRequestsHealthy() ||
        InterlockedCompareExchange(&m_NativeContextGeneration, 0, 0) != generation ||
        (ULONGLONG)InterlockedCompareExchange64(&m_NativeContextResetGeneration, 0, 0) != resetGeneration ||
        resetGeneration == 0 ||
        InterlockedCompareExchange(&m_NativeContextState,
                                   VioGpuNativeContextStarting,
                                   VioGpuNativeContextStarting) != VioGpuNativeContextStarting)
    {
        KeReleaseSpinLock(&m_NativeContextReadinessLock, oldIrql);
        VIOGPU_RECORD_NATIVE_START(m_pVioGpuDod,
                                   VioGpuNativeStartCapsetPublish,
                                   STATUS_DEVICE_NOT_READY,
                                   VioGpuNativeStartDetailNone);
        return STATUS_DEVICE_NOT_READY;
    }
    m_NativeContextReadiness.Generation = generation;
    m_NativeContextReadiness.ResetGeneration = resetGeneration;
    m_NativeContextReadiness.CapsetVersion = selectedInfo.capset_max_version;
    m_NativeContextReadiness.CapsetSize = selectedInfo.capset_max_size;
    m_NativeContextReadiness.Capset = capset;
    m_NativeContextReadiness.Ready = TRUE;
    KeReleaseSpinLock(&m_NativeContextReadinessLock, oldIrql);
    VIOGPU_RECORD_NATIVE_START(m_pVioGpuDod,
                               VioGpuNativeStartCapsetPublish,
                               STATUS_SUCCESS,
                               VioGpuNativeStartDetailNone);

    DbgPrintEx(DPFLTR_DEFAULT_ID,
               DPFLTR_INFO_LEVEL,
               "viogpu native context: capset 6 ready, wire=%u msm=%u.%u va=0x%I64X+0x%I64X\n",
               capset.wire_format_version,
               capset.version_major,
               capset.version_minor,
               capset.msm.va_start,
               capset.msm.va_size);
    return STATUS_SUCCESS;
}

NTSTATUS VioGpuAdapter::VirtIoDeviceInit()
{
    PAGED_CODE();

    return virtio_device_initialize(&m_VioDev,
                                    &VioGpuSystemOps,
                                    reinterpret_cast<IVioGpuPCI *>(this),
                                    m_PciResources.IsMSIEnabled());
}

NTSTATUS VioGpuAdapter::StartNativeContextTransport(DXGK_DISPLAY_INFORMATION *pDispInfo)
{
    PAGED_CODE();

    if (pDispInfo == NULL || KeGetCurrentIrql() != PASSIVE_LEVEL)
    {
        VIOGPU_RECORD_NATIVE_START(m_pVioGpuDod,
                                   VioGpuNativeStartBeginInitialization,
                                   STATUS_INVALID_PARAMETER,
                                   static_cast<DWORD>(KeGetCurrentIrql()));
        return STATUS_INVALID_PARAMETER;
    }

    NTSTATUS status = STATUS_SUCCESS;

    status = VioGpuAdapterInit(pDispInfo);
    if (!NT_SUCCESS(status))
    {
        return status;
    }

#if defined(VIOGPU_NATIVE_CONTEXT)
    UINT hostVisibleBar = 0;
    ULONGLONG hostVisibleOffset = 0;
    ULONGLONG hostVisibleSize = 0;
    VIOGPU_RECORD_NATIVE_START(m_pVioGpuDod,
                               VioGpuNativeStartHostVisibleRegion,
                               STATUS_PENDING,
                               VioGpuNativeStartDetailNone);
    BOOLEAN hasHostVisibleRegion = m_PciResources.QueryHostVisibleRegion(&hostVisibleBar,
                                                                         &hostVisibleOffset,
                                                                         &hostVisibleSize);
    if (!hasHostVisibleRegion || hostVisibleSize < VIOGPU_NATIVE_CONTROL_BLOB_SIZE)
    {
        DWORD detail = hasHostVisibleRegion ? static_cast<DWORD>(min(hostVisibleSize, static_cast<ULONGLONG>(MAXULONG)))
                                            : VioGpuNativeStartDetailNone;
        VIOGPU_RECORD_NATIVE_START(m_pVioGpuDod, VioGpuNativeStartHostVisibleRegion, STATUS_DEVICE_NOT_READY, detail);
        return STATUS_DEVICE_NOT_READY;
    }
#endif

    UINT allocation = m_CtrlQueue.QueryAllocation() + m_CursorQueue.QueryAllocation();
    VIOGPU_RECORD_NATIVE_START(m_pVioGpuDod, VioGpuNativeStartQueueBuffer, STATUS_PENDING, allocation);
    if (allocation == 0 || !m_GpuBuf.Init(allocation))
    {
        VIOGPU_RECORD_NATIVE_START(m_pVioGpuDod,
                                   VioGpuNativeStartQueueBuffer,
                                   STATUS_INSUFFICIENT_RESOURCES,
                                   allocation);
        return STATUS_INSUFFICIENT_RESOURCES;
    }
    m_CtrlQueue.SetGpuBuf(&m_GpuBuf);
    m_CursorQueue.SetGpuBuf(&m_GpuBuf);

    BOOLEAN initializeResourceIds = TRUE;
#if defined(VIOGPU_NATIVE_CONTEXT)
    initializeResourceIds = !m_2DResourceIdsInitialized;
#endif
    VIOGPU_RECORD_NATIVE_START(m_pVioGpuDod, VioGpuNativeStartResourceIds, STATUS_PENDING, initializeResourceIds);
    if (initializeResourceIds && !m_Idr.Init(1, VIOGPU_NATIVE_RESOURCE_ID_START))
    {
        VIOGPU_RECORD_NATIVE_START(m_pVioGpuDod,
                                   VioGpuNativeStartResourceIds,
                                   STATUS_INSUFFICIENT_RESOURCES,
                                   initializeResourceIds);
        return STATUS_INSUFFICIENT_RESOURCES;
    }
#if defined(VIOGPU_NATIVE_CONTEXT)
    m_2DResourceIdsInitialized = TRUE;
#endif

    VIOGPU_RECORD_NATIVE_START(m_pVioGpuDod,
                               VioGpuNativeStartQueueInterrupts,
                               STATUS_PENDING,
                               VioGpuNativeStartDetailNone);
    if (!m_CtrlQueue.EnableInterrupt() || !m_CursorQueue.EnableInterrupt())
    {
        VIOGPU_RECORD_NATIVE_START(m_pVioGpuDod,
                                   VioGpuNativeStartQueueInterrupts,
                                   STATUS_DEVICE_NOT_READY,
                                   VioGpuNativeStartDetailNone);
        return STATUS_DEVICE_NOT_READY;
    }

    /* DRIVER_OK can synchronously raise a configuration interrupt, before the
     * MMIO write returns (the native profile is published at host activation).
     * The queues and DPC state are already initialized. Admit that interrupt
     * before publishing readiness, or an unacknowledged INTx config bit can
     * coalesce the first control response into an interrupt we discarded. */
    KeClearEvent(&m_ConfigUpdateEvent);
    InterlockedExchange(&m_InterruptDispatchEnabled, TRUE);
    VIOGPU_RECORD_NATIVE_START(m_pVioGpuDod, VioGpuNativeStartDriverReady, STATUS_PENDING, VioGpuNativeStartDetailNone);
    virtio_device_ready(&m_VioDev);
    if ((virtio_get_status(&m_VioDev) & VIRTIO_CONFIG_S_DRIVER_OK) == 0)
    {
        VIOGPU_RECORD_NATIVE_START(m_pVioGpuDod,
                                   VioGpuNativeStartDriverReady,
                                   STATUS_DEVICE_NOT_READY,
                                   virtio_get_status(&m_VioDev));
        return STATUS_DEVICE_NOT_READY;
    }
    m_pVioGpuDod->SetHardwareInit(TRUE);

    VIOGPU_RECORD_NATIVE_START(m_pVioGpuDod,
                               VioGpuNativeStartSynchronousRequests,
                               STATUS_PENDING,
                               VioGpuNativeStartDetailNone);
    /* Both synchronous channels come up here, explicitly and in lockstep.  They
     * are enabled together, quiesced together by QuiesceSynchronousRequests and
     * taken offline together by CompleteSynchronousRequestTeardown, so the two
     * epochs are never in different lifecycle states -- which is what lets the
     * shared teardown helper keep asserting that an epoch it retires had already
     * left Enabled.  Enabling them from inside EnableSynchronousRequests instead
     * would have hidden that coupling behind a call that reads as single-channel. */
    if (!m_CtrlQueue.EnableNativeSynchronousRequests() || !m_CtrlQueue.EnableSynchronousRequests())
    {
        VIOGPU_RECORD_NATIVE_START(m_pVioGpuDod,
                                   VioGpuNativeStartSynchronousRequests,
                                   STATUS_DEVICE_NOT_READY,
                                   VioGpuNativeStartDetailNone);
        return STATUS_DEVICE_NOT_READY;
    }
    status = ProbeNativeContextReadiness();
    if (!NT_SUCCESS(status))
    {
        return status;
    }

    VIOGPU_RECORD_NATIVE_START(m_pVioGpuDod, VioGpuNativeStartModeList, STATUS_PENDING, VioGpuNativeStartDetailNone);
    if (m_pVioGpuDod->IsRenderOnly())
    {
        delete[] m_ModeInfo;
        m_ModeInfo = NULL;
        m_ModeCount = 0;
        status = STATUS_SUCCESS;
    }
    else
    {
        status = BuildModeList(pDispInfo);
    }
    if (NT_SUCCESS(status) && !m_CtrlQueue.IsSynchronousRequestsHealthy())
    {
        status = STATUS_IO_TIMEOUT;
    }
    if (!NT_SUCCESS(status))
    {
        VIOGPU_RECORD_NATIVE_START(m_pVioGpuDod, VioGpuNativeStartModeList, status, m_ModeCount);
        return status;
    }

    PHYSICAL_ADDRESS fbPa = m_PciResources.GetPciBar(0)->GetPA();
    UINT fbSize = (UINT)m_PciResources.GetPciBar(0)->GetSize();
    UINT reqSize = pDispInfo->Pitch * pDispInfo->Height;
    reqSize = max(reqSize, 0x1000000U);

    UINT maxResSize = MIN_WIDTH_SIZE * MIN_HEIGHT_SIZE;
    for (UINT idx = 0; idx < m_ModeCount; ++idx)
    {
        UINT resSize = m_ModeInfo[idx].VisScreenWidth * m_ModeInfo[idx].VisScreenHeight;
        maxResSize = max(maxResSize, resSize);
    }
    reqSize = max(reqSize, maxResSize * 4U);

    if (fbPa.QuadPart != 0)
    {
        pDispInfo->PhysicAddress = fbPa;
    }
    if (fbSize < reqSize)
    {
        m_pVioGpuDod->SetUsePhysicalMemory(FALSE);
    }
    if (!m_pVioGpuDod->IsUsePhysicalMemory() || fbPa.QuadPart == 0 || fbSize < reqSize)
    {
        fbPa.QuadPart = 0;
        fbSize = max(reqSize, fbSize);
    }

    VIOGPU_RECORD_NATIVE_START(m_pVioGpuDod, VioGpuNativeStartFrameSegment, STATUS_PENDING, fbSize);
    if (!m_FrameSegment.Init(fbSize, &fbPa))
    {
        VIOGPU_RECORD_NATIVE_START(m_pVioGpuDod, VioGpuNativeStartFrameSegment, STATUS_INSUFFICIENT_RESOURCES, fbSize);
        return STATUS_INSUFFICIENT_RESOURCES;
    }
    VIOGPU_RECORD_NATIVE_START(m_pVioGpuDod,
                               VioGpuNativeStartCursorSegment,
                               STATUS_PENDING,
                               POINTER_SIZE * POINTER_SIZE * 4);
    if (!m_CursorSegment.Init(POINTER_SIZE * POINTER_SIZE * 4, NULL))
    {
        VIOGPU_RECORD_NATIVE_START(m_pVioGpuDod,
                                   VioGpuNativeStartCursorSegment,
                                   STATUS_INSUFFICIENT_RESOURCES,
                                   POINTER_SIZE * POINTER_SIZE * 4);
        return STATUS_INSUFFICIENT_RESOURCES;
    }
    return STATUS_SUCCESS;
}

#if (DXGKDDI_INTERFACE_VERSION >= DXGKDDI_INTERFACE_VERSION_WDDM2_3)
#if defined(VIOGPU_CANONICAL_FP16_SCANOUT)
/* Rebuild the HDR descriptor for the current admitted state. Windows decides a
 * target's Advanced Color support from what the monitor claims, so the CTA-861
 * extension exists exactly while the canonical scRGB scanout is admitted: an
 * unadmitting Host must keep the SDR-only descriptor it has today. */
BOOLEAN VioGpuAdapter::RefreshHdrEdid(void)
{
    PAGED_CODE();

    m_HdrEdidValid = FALSE;
    if (m_pVioGpuDod == NULL || m_pVioGpuDod->IsRenderOnly())
    {
        return FALSE;
    }
    VIOGPU_DISPLAY_COLOR_RESPONSE caps = {};
    if (!m_pVioGpuDod->QueryDisplayColor(&caps) || !VioGpuScRgbScanoutAdmitted(&caps, true) ||
        !m_pVioGpuDod->HdrTrialMonitorEdid())
    {
        return FALSE;
    }
    const PBYTE base = m_bEDID ? m_EDIDs : (PBYTE)(g_gpu_edid);
    const ULONG baseSize = m_bEDID ? (1U + m_EDIDs[126]) * EDID_V1_BLOCK_SIZE : EDID_V1_BLOCK_SIZE;
    m_HdrEdidValid = VioGpuBuildHdrEdid(base, baseSize, m_HdrEdid, sizeof(m_HdrEdid)) == VioGpuHdrEdidSize;
    return m_HdrEdidValid;
}
#endif
#endif

PBYTE VioGpuAdapter::GetEdidData()
{
    PAGED_CODE();

#if (DXGKDDI_INTERFACE_VERSION >= DXGKDDI_INTERFACE_VERSION_WDDM2_3)
#if defined(VIOGPU_CANONICAL_FP16_SCANOUT)
    if (RefreshHdrEdid())
    {
        return m_HdrEdid;
    }
#endif
#endif
    return m_bEDID ? m_EDIDs : (PBYTE)(g_gpu_edid);
}

ULONG VioGpuAdapter::GetEdidDataSize()
{
    PAGED_CODE();
#if (DXGKDDI_INTERFACE_VERSION >= DXGKDDI_INTERFACE_VERSION_WDDM2_3)
#if defined(VIOGPU_CANONICAL_FP16_SCANOUT)
    // GetEdidData refreshed the flag for this descriptor read.
    if (m_HdrEdidValid)
    {
        return VioGpuHdrEdidSize;
    }
#endif
#endif
    // QueryEdidInfo verifies all declared blocks arrived. The fallback is
    // exactly128bytes; never let a descriptor read walk past that array.
    return m_bEDID ? (1U + m_EDIDs[126]) * EDID_V1_BLOCK_SIZE : EDID_V1_BLOCK_SIZE;
}

PBYTE VioGpuAdapter::GetCTA861Data(void)
{
    PAGED_CODE();

    if (m_bEDID)
    {
        for (ULONG offset = EDID_V1_BLOCK_SIZE; offset < GetEdidDataSize(); offset += EDID_V1_BLOCK_SIZE)
        {
            PEDID_CTA_861 cta_data = (PEDID_CTA_861)(m_EDIDs + offset);
            if (cta_data->ExtentionTag[0] == 2 && cta_data->Revision[0] >= 3 &&
                VioGpuEdidBlockValid(reinterpret_cast<const unsigned char *>(cta_data)))
            {
                return (PBYTE)cta_data;
            }
        }
    }
    return NULL;
}

VOID VioGpuAdapter::CreateResolutionEvent(VOID)
{
    PAGED_CODE();

    if (m_ResolutionEvent != NULL && m_ResolutionEventHandle != NULL)
    {
        return;
    }
    DECLARE_UNICODE_STRING_SIZE(DeviceNumber, 10);
    DECLARE_UNICODE_STRING_SIZE(EventName, 256);

    RtlIntegerToUnicodeString(m_Id, 10, &DeviceNumber);
    NTSTATUS status = RtlUnicodeStringPrintf(&EventName,
                                             L"%ws%ws%ws",
                                             BASE_NAMED_OBJECTS,
                                             RESOLUTION_EVENT_NAME,
                                             DeviceNumber.Buffer);
    if (!NT_SUCCESS(status))
    {
        DbgPrint(TRACE_LEVEL_ERROR, ("RtlUnicodeStringPrintf failed 0x%x\n", status));
        return;
    }
    m_ResolutionEvent = IoCreateNotificationEvent(&EventName, &m_ResolutionEventHandle);
    if (m_ResolutionEvent == NULL)
    {
        DbgPrint(TRACE_LEVEL_FATAL, ("<--> %s\n", __FUNCTION__));
        return;
    }
    KeClearEvent(m_ResolutionEvent);
    ObReferenceObject(m_ResolutionEvent);
}

VOID VioGpuAdapter::NotifyResolutionEvent(VOID)
{
    PAGED_CODE();

    if (m_ResolutionEvent != NULL)
    {
        DbgPrint(TRACE_LEVEL_ERROR, ("NotifyResolutionEvent\n"));
        KeSetEvent(m_ResolutionEvent, IO_NO_INCREMENT, FALSE);
        KeClearEvent(m_ResolutionEvent);
    }
}

VOID VioGpuAdapter::CloseResolutionEvent(VOID)
{
    PAGED_CODE();

    if (m_ResolutionEventHandle != NULL)
    {
        ZwClose(m_ResolutionEventHandle);
        m_ResolutionEventHandle = NULL;
    }

    if (m_ResolutionEvent != NULL)
    {
        ObDereferenceObject(m_ResolutionEvent);
        m_ResolutionEvent = NULL;
    }
}

NTSTATUS VioGpuAdapter::HWInit(PCM_RESOURCE_LIST pResList, DXGK_DISPLAY_INFORMATION *pDispInfo)
{
    PAGED_CODE();

    NTSTATUS status;
    VIOGPU_RECORD_NATIVE_START(m_pVioGpuDod,
                               VioGpuNativeStartBeginInitialization,
                               STATUS_PENDING,
                               VioGpuNativeStartDetailNone);
    if (!BeginNativeContextInitialization())
    {
        VIOGPU_RECORD_NATIVE_START(m_pVioGpuDod,
                                   VioGpuNativeStartBeginInitialization,
                                   STATUS_DEVICE_NOT_READY,
                                   VioGpuNativeStartDetailNone);
        return STATUS_DEVICE_NOT_READY;
    }
    DbgPrint(TRACE_LEVEL_INFORMATION, ("---> %s\n", __FUNCTION__));

    VIOGPU_RECORD_NATIVE_START(m_pVioGpuDod,
                               VioGpuNativeStartPciResources,
                               STATUS_PENDING,
                               VioGpuNativeStartDetailNone);
    status = m_PciResources.Init(GetVioGpu()->GetDxgkInterface(), pResList) ? STATUS_SUCCESS
                                                                            : STATUS_INSUFFICIENT_RESOURCES;
    if (!NT_SUCCESS(status))
    {
        VIOGPU_RECORD_NATIVE_START(m_pVioGpuDod, VioGpuNativeStartPciResources, status, VioGpuNativeStartDetailNone);
    }

    if (NT_SUCCESS(status))
    {
        status = StartNativeContextTransport(pDispInfo);
    }
    if (NT_SUCCESS(status))
    {
        VIOGPU_RECORD_NATIVE_START(m_pVioGpuDod,
                                   VioGpuNativeStartWorkThread,
                                   STATUS_PENDING,
                                   VioGpuNativeStartDetailNone);
        status = StartWorkThread();
        if (!NT_SUCCESS(status))
        {
            VIOGPU_RECORD_NATIVE_START(m_pVioGpuDod, VioGpuNativeStartWorkThread, status, VioGpuNativeStartDetailNone);
        }
    }
    if (NT_SUCCESS(status))
    {
        VIOGPU_RECORD_NATIVE_START(m_pVioGpuDod,
                                   VioGpuNativeStartCompleteInitialization,
                                   STATUS_PENDING,
                                   VioGpuNativeStartDetailNone);
        if (!CompleteNativeContextInitialization())
        {
            status = STATUS_DEVICE_NOT_READY;
            VIOGPU_RECORD_NATIVE_START(m_pVioGpuDod,
                                       VioGpuNativeStartCompleteInitialization,
                                       status,
                                       VioGpuNativeStartDetailNone);
        }
    }
    if (!NT_SUCCESS(status))
    {
        return FailNativeContextInitialization(status);
    }

    DbgPrintEx(DPFLTR_DEFAULT_ID,
               DPFLTR_INFO_LEVEL,
               "viogpu HWInit: completed, modes=%u status=0x%08X\n",
               m_ModeCount,
               status);
    VIOGPU_RECORD_NATIVE_START(m_pVioGpuDod, VioGpuNativeStartCompleteInitialization, STATUS_SUCCESS, m_ModeCount);
    return status;
}

NTSTATUS VioGpuAdapter::StartWorkThread(void)
{
    PAGED_CODE();

    if (m_pWorkThread != NULL || m_WorkThreadHandle != NULL)
    {
        return m_bStopWorkThread ? STATUS_DEVICE_NOT_READY : STATUS_SUCCESS;
    }
    if (!m_CtrlQueue.IsSynchronousRequestsHealthy())
    {
        return STATUS_DEVICE_NOT_READY;
    }

    m_bStopWorkThread = FALSE;
    /* Preserve config notifications received after DRIVER_OK but before this
     * worker was created. HWInit cleared only the old activation's event. */
#if defined(VIOGPU_NATIVE_CONTEXT)
    ResumeDeferredScanoutRefresh();
#endif

    HANDLE threadHandle = NULL;
    NTSTATUS status = PsCreateSystemThread(&threadHandle,
                                           SYNCHRONIZE,
                                           NULL,
                                           (HANDLE)0,
                                           NULL,
                                           VioGpuAdapter::ThreadWork,
                                           this);
    if (!NT_SUCCESS(status))
    {
        DbgPrintEx(DPFLTR_DEFAULT_ID,
                   DPFLTR_ERROR_LEVEL,
                   "viogpu StartWorkThread: PsCreateSystemThread failed, status=0x%08X\n",
                   status);
        return status;
    }
    m_WorkThreadHandle = threadHandle;

    PETHREAD workThread = NULL;
    status = ObReferenceObjectByHandle(threadHandle,
                                       SYNCHRONIZE,
                                       *PsThreadType,
                                       KernelMode,
                                       reinterpret_cast<PVOID *>(&workThread),
                                       NULL);
    if (!NT_SUCCESS(status))
    {
        m_bStopWorkThread = TRUE;
        KeSetEvent(&m_ConfigUpdateEvent, IO_NO_INCREMENT, FALSE);
        DbgPrintEx(DPFLTR_DEFAULT_ID,
                   DPFLTR_ERROR_LEVEL,
                   "viogpu StartWorkThread: retaining worker handle after reference failure, status=0x%08X\n",
                   status);
        return status;
    }

    m_pWorkThread = workThread;
    ZwClose(m_WorkThreadHandle);
    m_WorkThreadHandle = NULL;
    return STATUS_SUCCESS;
}

NTSTATUS VioGpuAdapter::StopWorkThread(void)
{
    PAGED_CODE();

    if (m_pWorkThread == NULL && m_WorkThreadHandle == NULL)
    {
        m_bStopWorkThread = FALSE;
        return STATUS_SUCCESS;
    }

    m_bStopWorkThread = TRUE;
    KeSetEvent(&m_ConfigUpdateEvent, IO_NO_INCREMENT, FALSE);
    LARGE_INTEGER timeout;
    timeout.QuadPart = -10LL * 10 * 1000 * 1000;
    NTSTATUS status;
    if (m_pWorkThread == NULL)
    {
        PETHREAD workThread = NULL;
        status = ObReferenceObjectByHandle(m_WorkThreadHandle,
                                           SYNCHRONIZE,
                                           *PsThreadType,
                                           KernelMode,
                                           reinterpret_cast<PVOID *>(&workThread),
                                           NULL);
        if (!NT_SUCCESS(status))
        {
            DbgPrintEx(DPFLTR_DEFAULT_ID,
                       DPFLTR_ERROR_LEVEL,
                       "viogpu StopWorkThread: thread reference failed, status=0x%08X\n",
                       status);
            return status;
        }
        m_pWorkThread = workThread;
    }
    status = KeWaitForSingleObject(m_pWorkThread, Executive, KernelMode, FALSE, &timeout);
    if (status != STATUS_SUCCESS)
    {
        DbgPrintEx(DPFLTR_DEFAULT_ID,
                   DPFLTR_ERROR_LEVEL,
                   "viogpu StopWorkThread: worker did not exit, status=0x%08X\n",
                   status);
        return status;
    }
    if (m_pWorkThread != NULL)
    {
        ObDereferenceObject(m_pWorkThread);
        m_pWorkThread = NULL;
    }
    if (m_WorkThreadHandle != NULL)
    {
        ZwClose(m_WorkThreadHandle);
        m_WorkThreadHandle = NULL;
    }
    m_bStopWorkThread = FALSE;
    return STATUS_SUCCESS;
}

NTSTATUS VioGpuAdapter::HWClose(void)
{
    PAGED_CODE();
    DbgPrint(TRACE_LEVEL_INFORMATION, ("---> %s\n", __FUNCTION__));

    NTSTATUS status = StopNativeContextTransport();
    if (NT_SUCCESS(status))
    {
        InterlockedExchange(&m_InterruptDispatchEnabled, FALSE);
        status = SynchronizeInterruptMessages();
    }
    if (NT_SUCCESS(status))
    {
        KeFlushQueuedDpcs();
        status = m_PciResources.Close();
    }
    DbgPrint(TRACE_LEVEL_INFORMATION, ("<--- %s status=0x%08X\n", __FUNCTION__, status));
    return status;
}

BOOLEAN FindUpdateRect(_In_ ULONG NumMoves,
                       _In_ D3DKMT_MOVE_RECT *pMoves,
                       _In_ ULONG NumDirtyRects,
                       _In_ PRECT pDirtyRect,
                       _In_ D3DKMDT_VIDPN_PRESENT_PATH_ROTATION Rotation,
                       _Out_ PRECT pUpdateRect)
{
    PAGED_CODE();

    UNREFERENCED_PARAMETER(Rotation);
    BOOLEAN updated = FALSE;

    if (pUpdateRect == NULL)
    {
        return FALSE;
    }

    if (NumMoves == 0 && NumDirtyRects == 0)
    {
        pUpdateRect->bottom = 0;
        pUpdateRect->left = 0;
        pUpdateRect->right = 0;
        pUpdateRect->top = 0;
    }

    for (ULONG i = 0; i < NumMoves; i++)
    {
        PRECT pRect = &pMoves[i].DestRect;
        if (!updated)
        {
            *pUpdateRect = *pRect;
            updated = TRUE;
        }
        else
        {
            pUpdateRect->bottom = max(pRect->bottom, pUpdateRect->bottom);
            pUpdateRect->left = min(pRect->left, pUpdateRect->left);
            pUpdateRect->right = max(pRect->right, pUpdateRect->right);
            pUpdateRect->top = min(pRect->top, pUpdateRect->top);
        }
    }
    for (ULONG i = 0; i < NumDirtyRects; i++)
    {
        PRECT pRect = &pDirtyRect[i];
        if (!updated)
        {
            *pUpdateRect = *pRect;
            updated = TRUE;
        }
        else
        {
            pUpdateRect->bottom = max(pRect->bottom, pUpdateRect->bottom);
            pUpdateRect->left = min(pRect->left, pUpdateRect->left);
            pUpdateRect->right = max(pRect->right, pUpdateRect->right);
            pUpdateRect->top = min(pRect->top, pUpdateRect->top);
        }
    }
    if (Rotation == D3DKMDT_VPPR_ROTATE90 || Rotation == D3DKMDT_VPPR_ROTATE270)
    {
    }
    return updated;
}

NTSTATUS VioGpuAdapter::ExecutePresentDisplayOnly(_In_ BYTE *DstAddr,
                                                  _In_ UINT DstBitPerPixel,
                                                  _In_ BYTE *SrcAddr,
                                                  _In_ UINT SrcBytesPerPixel,
                                                  _In_ LONG SrcPitch,
                                                  _In_ ULONG NumMoves,
                                                  _In_ D3DKMT_MOVE_RECT *pMoves,
                                                  _In_ ULONG NumDirtyRects,
                                                  _In_ RECT *pDirtyRect,
                                                  _In_ D3DKMDT_VIDPN_PRESENT_PATH_ROTATION Rotation,
                                                  _In_ const CURRENT_MODE *pModeCur)
{
    PAGED_CODE();
    DbgPrint(TRACE_LEVEL_VERBOSE, ("---> %s\n", __FUNCTION__));

    BLT_INFO SrcBltInfo = {0};
    BLT_INFO DstBltInfo = {0};
    UINT resid = 0;
    RECT updrect = {0};
    ULONG offset = 0UL;

    DbgPrint(TRACE_LEVEL_VERBOSE,
             ("SrcBytesPerPixel = %d DstBitPerPixel = %d (%dx%d)\n",
              SrcBytesPerPixel,
              DstBitPerPixel,
              pModeCur->SrcModeWidth,
              pModeCur->SrcModeHeight));

    DstBltInfo.pBits = DstAddr;
    DstBltInfo.Pitch = pModeCur->DispInfo.Pitch;
    DstBltInfo.BitsPerPel = DstBitPerPixel;
    DstBltInfo.Offset.x = 0;
    DstBltInfo.Offset.y = 0;
    DstBltInfo.Rotation = Rotation;
    DstBltInfo.Width = pModeCur->SrcModeWidth;
    DstBltInfo.Height = pModeCur->SrcModeHeight;

    SrcBltInfo.pBits = SrcAddr;
    SrcBltInfo.Pitch = SrcPitch;
    SrcBltInfo.BitsPerPel = SrcBytesPerPixel * BITS_PER_BYTE;
    SrcBltInfo.Offset.x = 0;
    SrcBltInfo.Offset.y = 0;
    SrcBltInfo.Rotation = D3DKMDT_VPPR_IDENTITY;
    if (Rotation == D3DKMDT_VPPR_ROTATE90 || Rotation == D3DKMDT_VPPR_ROTATE270)
    {
        SrcBltInfo.Width = DstBltInfo.Height;
        SrcBltInfo.Height = DstBltInfo.Width;
    }
    else
    {
        SrcBltInfo.Width = DstBltInfo.Width;
        SrcBltInfo.Height = DstBltInfo.Height;
    }

    for (UINT i = 0; i < NumMoves; i++)
    {
        RECT *pDestRect = &pMoves[i].DestRect;
        BltBits(&DstBltInfo, &SrcBltInfo, pDestRect);
    }

    for (UINT i = 0; i < NumDirtyRects; i++)
    {
        RECT *pRect = &pDirtyRect[i];
        BltBits(&DstBltInfo, &SrcBltInfo, pRect);
    }
    if (!FindUpdateRect(NumMoves, pMoves, NumDirtyRects, pDirtyRect, Rotation, &updrect))
    {
        updrect.top = 0;
        updrect.left = 0;
        updrect.bottom = pModeCur->SrcModeHeight;
        updrect.right = pModeCur->SrcModeWidth;
    }
    // FIXME!!! rotation
    offset = (updrect.top * pModeCur->DispInfo.Pitch) +
             (updrect.left * ((DstBitPerPixel + BITS_PER_BYTE - 1) / BITS_PER_BYTE));

    resid = m_pFrameBuf->GetId();
    DbgPrint(TRACE_LEVEL_VERBOSE,
             ("offset = %lu (XxYxWxH) (%dx%dx%dx%d) vs (%dx%dx%dx%d)\n",
              offset,
              updrect.left,
              updrect.top,
              updrect.right - updrect.left,
              updrect.bottom - updrect.top,
              0,
              0,
              pModeCur->SrcModeWidth,
              pModeCur->SrcModeHeight));

    if (!m_CtrlQueue.TransferToHost2D(resid,
                                      offset,
                                      updrect.right - updrect.left,
                                      updrect.bottom - updrect.top,
                                      updrect.left,
                                      updrect.top))
    {
        DbgPrint(TRACE_LEVEL_ERROR, ("<--- %s failed to queue framebuffer transfer\n", __FUNCTION__));
        return STATUS_DEVICE_NOT_READY;
    }
    if (!m_CtrlQueue.ResFlush(resid,
                              updrect.right - updrect.left,
                              updrect.bottom - updrect.top,
                              updrect.left,
                              updrect.top))
    {
        DbgPrint(TRACE_LEVEL_ERROR, ("<--- %s failed to queue framebuffer flush\n", __FUNCTION__));
        return STATUS_DEVICE_NOT_READY;
    }

    return STATUS_SUCCESS;
}

VOID VioGpuAdapter::BlackOutScreen(CURRENT_MODE *pCurrentMod)
{
    PAGED_CODE();

    DbgPrint(TRACE_LEVEL_INFORMATION, ("---> %s\n", __FUNCTION__));

    if (pCurrentMod->Flags.FrameBufferIsActive)
    {
        UINT ScreenHeight = pCurrentMod->DispInfo.Height;
        UINT ScreenPitch = pCurrentMod->DispInfo.Pitch;
        BYTE *pDst = (BYTE *)pCurrentMod->FrameBuffer;

        UINT resid = 0;

        if (pDst)
        {
            RtlZeroMemory(pDst, (ULONGLONG)ScreenHeight * ScreenPitch);
        }

        // FIXME!!! rotation

        resid = m_pFrameBuf->GetId();

        m_CtrlQueue.TransferToHost2D(resid, 0UL, pCurrentMod->DispInfo.Width, pCurrentMod->DispInfo.Height, 0, 0);
        m_CtrlQueue.ResFlush(resid, pCurrentMod->DispInfo.Width, pCurrentMod->DispInfo.Height, 0, 0);
    }

    DbgPrint(TRACE_LEVEL_VERBOSE, ("<--- %s\n", __FUNCTION__));
}

NTSTATUS VioGpuAdapter::SetPointerShape(_In_ CONST DXGKARG_SETPOINTERSHAPE *pSetPointerShape,
                                        _In_ CONST CURRENT_MODE *pModeCur)
{
    PAGED_CODE();

    DbgPrint(TRACE_LEVEL_VERBOSE, ("---> %s\n", __FUNCTION__));
    DbgPrint(TRACE_LEVEL_INFORMATION,
             ("<--> %s flag = %d pitch = %d, pixels = %p, id = %d, w = %d, h = %d, x = %d, y = %d\n",
              __FUNCTION__,
              pSetPointerShape->Flags.Value,
              pSetPointerShape->Pitch,
              pSetPointerShape->pPixels,
              pSetPointerShape->VidPnSourceId,
              pSetPointerShape->Width,
              pSetPointerShape->Height,
              pSetPointerShape->XHot,
              pSetPointerShape->YHot));

    if (UpdateCursor(pSetPointerShape, pModeCur))
    {
        m_CursorHotX = pSetPointerShape->XHot;
        m_CursorHotY = pSetPointerShape->YHot;
        /* A hidden pointer gets its image when it is shown again; an
         * UPDATE_CURSOR now would make the host show it. */
        if (m_CursorHidden)
        {
            return STATUS_SUCCESS;
        }
        /* The shape carries no position: keep the pointer where it is rather
         * than jumping to the origin until the next move. */
        if (SendCursorUpdate(m_pCursorBuf->GetId(), m_CursorLastX, m_CursorLastY))
        {
            return STATUS_SUCCESS;
        }
    }
    /* Failing the DDI makes Windows draw this shape in software. */
    DbgPrint(TRACE_LEVEL_ERROR, ("<--- %s Failed to create cursor\n", __FUNCTION__));
    return STATUS_UNSUCCESSFUL;
}

BOOLEAN VioGpuAdapter::SendCursorUpdate(UINT resourceId, INT x, INT y)
{
    PAGED_CODE();

    PGPU_VBUFFER vbuf;
    PGPU_UPDATE_CURSOR crsr = (PGPU_UPDATE_CURSOR)m_CursorQueue.AllocCursor(&vbuf);
    if (crsr == NULL)
    {
        return FALSE;
    }
    RtlZeroMemory(crsr, sizeof(*crsr));

    crsr->hdr.type = VIRTIO_GPU_CMD_UPDATE_CURSOR;
    crsr->resource_id = resourceId;
    /* The host reads the position as the signed top-left corner of the image,
     * the same convention as DXGKARG_SETPOINTERPOSITION. */
    crsr->pos.x = static_cast<ULONG>(x);
    crsr->pos.y = static_cast<ULONG>(y);
    crsr->hot_x = m_CursorHotX;
    crsr->hot_y = m_CursorHotY;
    UINT ret = m_CursorQueue.QueueCursor(vbuf);
    DbgPrint(TRACE_LEVEL_INFORMATION,
             ("<--- %s res = %u (%d, %d) ret = %u\n", __FUNCTION__, resourceId, x, y, ret));
    return ret == 0;
}

NTSTATUS VioGpuAdapter::SetPointerPosition(_In_ CONST DXGKARG_SETPOINTERPOSITION *pSetPointerPosition,
                                           _In_ CONST CURRENT_MODE *pModeCur)
{
    PAGED_CODE();
    UNREFERENCED_PARAMETER(pModeCur);
    if (m_pCursorBuf == NULL)
    {
        return STATUS_UNSUCCESSFUL;
    }

    /* Resource 0 is virtio-gpu's hide. Sending the old (0,0) instead left a
     * visible pointer in the corner of the hardware plane. */
    if (!pSetPointerPosition->Flags.Visible)
    {
        if (!m_CursorHidden)
        {
            if (!SendCursorUpdate(0, 0, 0))
            {
                return STATUS_UNSUCCESSFUL;
            }
            m_CursorHidden = TRUE;
        }
        return STATUS_SUCCESS;
    }

    /* X and Y are the image's top-left corner and go negative when the
     * hotspot is near the left or top edge; the host takes them signed. */
    const INT x = pSetPointerPosition->X;
    const INT y = pSetPointerPosition->Y;
    if (m_CursorHidden)
    {
        if (!SendCursorUpdate(m_pCursorBuf->GetId(), x, y))
        {
            return STATUS_UNSUCCESSFUL;
        }
        m_CursorHidden = FALSE;
        m_CursorLastX = x;
        m_CursorLastY = y;
        m_CursorPositionSent = TRUE;
        return STATUS_SUCCESS;
    }

    /* Windows repeats unchanged positions; each one would otherwise cost a
     * queue kick, a VM exit and a host cursor commit. */
    if (m_CursorPositionSent && m_CursorLastX == x && m_CursorLastY == y)
    {
        return STATUS_SUCCESS;
    }

    PGPU_UPDATE_CURSOR crsr;
    PGPU_VBUFFER vbuf;
    crsr = (PGPU_UPDATE_CURSOR)m_CursorQueue.AllocCursor(&vbuf);
    if (crsr == NULL)
    {
        return STATUS_UNSUCCESSFUL;
    }
    RtlZeroMemory(crsr, sizeof(*crsr));

    crsr->hdr.type = VIRTIO_GPU_CMD_MOVE_CURSOR;
    crsr->resource_id = m_pCursorBuf->GetId();
    crsr->pos.x = static_cast<ULONG>(x);
    crsr->pos.y = static_cast<ULONG>(y);
    UINT ret = m_CursorQueue.QueueCursor(vbuf);
    DbgPrint(TRACE_LEVEL_VERBOSE, ("<--- %s (%d, %d) ret = %u\n", __FUNCTION__, x, y, ret));
    if (ret != 0)
    {
        m_CursorPositionSent = FALSE;
        return STATUS_UNSUCCESSFUL;
    }
    m_CursorLastX = x;
    m_CursorLastY = y;
    m_CursorPositionSent = TRUE;
    return STATUS_SUCCESS;
}

NTSTATUS VioGpuAdapter::Escape(_In_ CONST DXGKARG_ESCAPE *pEscape)
{
    PAGED_CODE();
    PVIOGPU_ESCAPE pVioGpuEscape = (PVIOGPU_ESCAPE)pEscape->pPrivateDriverData;
    NTSTATUS status = STATUS_SUCCESS;

    DbgPrint(TRACE_LEVEL_VERBOSE, ("---> %s\n", __FUNCTION__));

    UINT size = pEscape->PrivateDriverDataSize;
    if (size < sizeof(PVIOGPU_ESCAPE))
    {
        DbgPrint(TRACE_LEVEL_ERROR,
                 ("%s buffer too small %d, should be at least %d\n",
                  __FUNCTION__,
                  pEscape->PrivateDriverDataSize,
                  size));
        return STATUS_INVALID_BUFFER_SIZE;
    }

    switch (pVioGpuEscape->Type)
    {
        case VIOGPU_GET_DEVICE_ID:
            {
                CreateResolutionEvent();
                size = sizeof(ULONG);
                if (pVioGpuEscape->DataLength < size)
                {
                    DbgPrint(TRACE_LEVEL_ERROR,
                             ("%s buffer too small %d, should be at least %d\n",
                              __FUNCTION__,
                              pVioGpuEscape->DataLength,
                              size));
                    return STATUS_INVALID_BUFFER_SIZE;
                }
                pVioGpuEscape->Id = m_Id;
                break;
            }
        case VIOGPU_GET_CUSTOM_RESOLUTION:
            {
                size = sizeof(VIOGPU_DISP_MODE);
                if (pVioGpuEscape->DataLength < size)
                {
                    DbgPrint(TRACE_LEVEL_ERROR,
                             ("%s buffer too small %d, should be at least %d\n",
                              __FUNCTION__,
                              pVioGpuEscape->DataLength,
                              size));
                    return STATUS_INVALID_BUFFER_SIZE;
                }
                pVioGpuEscape->Resolution.XResolution = (USHORT)m_ModeInfo[m_CustomModeIndex].VisScreenWidth;
                pVioGpuEscape->Resolution.YResolution = (USHORT)m_ModeInfo[m_CustomModeIndex].VisScreenHeight;
                break;
            }
        case VIOGPU_SET_CUSTOM_RESOLUTION:
            {
                size = sizeof(VIOGPU_DISP_MODE);
                if (pVioGpuEscape->DataLength < size)
                {
                    DbgPrint(TRACE_LEVEL_ERROR,
                             ("%s buffer too small %d, should be at least %d\n",
                              __FUNCTION__,
                              pVioGpuEscape->DataLength,
                              size));
                    return STATUS_INVALID_BUFFER_SIZE;
                }
                if (pVioGpuEscape->Resolution.XResolution <= 0 || pVioGpuEscape->Resolution.YResolution <= 0)
                {
                    DbgPrint(TRACE_LEVEL_ERROR,
                             ("%s PersistentDispMode0 width %d and height %d should be > 0\n",
                              __FUNCTION__,
                              pVioGpuEscape->Resolution.XResolution,
                              pVioGpuEscape->Resolution.YResolution));
                    return STATUS_INVALID_PARAMETER;
                }

                DbgPrint(TRACE_LEVEL_INFORMATION,
                         ("%s PersistentDispMode0 width %d, height %d\n",
                          __FUNCTION__,
                          pVioGpuEscape->Resolution.XResolution,
                          pVioGpuEscape->Resolution.YResolution));

                m_pVioGpuDod->SetPersistentDispMode0Width(pVioGpuEscape->Resolution.XResolution);
                m_pVioGpuDod->SetPersistentDispMode0Height(pVioGpuEscape->Resolution.YResolution);
                m_pVioGpuDod->SetRegisterConfigInfo();
                SetCustomDisplay(pVioGpuEscape->Resolution.XResolution, pVioGpuEscape->Resolution.YResolution);
                SetCurrentModeIndex(m_CustomModeIndex);
                break;
            }
        default:
            DbgPrint(TRACE_LEVEL_ERROR, ("%s: invalid Escape type 0x%x\n", __FUNCTION__, pVioGpuEscape->Type));
            status = STATUS_INVALID_PARAMETER;
    }

    return status;
}

BOOLEAN VioGpuAdapter::GetDisplayInfo(void)
{
    PAGED_CODE();

    DbgPrint(TRACE_LEVEL_VERBOSE, ("---> %s\n", __FUNCTION__));

    ULONG xres = 0;
    ULONG yres = 0;
    for (UINT32 i = 0; i < m_u32NumScanouts; i++)
    {
        BOOLEAN success = m_CtrlQueue.QueryDisplayInfo(i, &xres, &yres);
        if (success)
        {
            if (xres && yres)
            {
                DbgPrint(TRACE_LEVEL_INFORMATION, ("---> %s (%dx%d)\n", __FUNCTION__, xres, yres));
                SetCustomDisplay((USHORT)xres, (USHORT)yres);
                SetCurrentModeIndex(m_CustomModeIndex);
                return TRUE;
            }
        }
    }
    xres = NOM_WIDTH_SIZE;
    yres = NOM_HEIGHT_SIZE;
    SetCustomDisplay((USHORT)xres, (USHORT)yres);
    DbgPrint(TRACE_LEVEL_VERBOSE, ("<--- %s\n", __FUNCTION__));
    return FALSE;
}

int VioGpuAdapter::ProcessEdid(void)
{
    PAGED_CODE();

    if (virtio_is_feature_enabled(m_u64HostFeatures, VIRTIO_GPU_F_EDID))
    {
        GetEdids();
    }
    else
    {
        FixEdid();
    }

    return AddEdidModes();
}

void VioGpuAdapter::FixEdid(void)
{
    PAGED_CODE();

    UCHAR Sum = 0;
    PUCHAR buf = GetEdidData();
    ;
    PEDID_DATA_V1 pdata = (PEDID_DATA_V1)buf;
    pdata->MaximumHorizontalImageSize[0] = 0;
    pdata->MaximumVerticallImageSize[0] = 0;
    pdata->ExtensionFlag[0] = 0;
    pdata->Checksum[0] = 0;
    for (ULONG i = 0; i < EDID_V1_BLOCK_SIZE; i++)
    {
        Sum += buf[i];
    }
    pdata->Checksum[0] = -Sum;
}

BOOLEAN VioGpuAdapter::GetEdids(void)
{
    PAGED_CODE();

    DbgPrint(TRACE_LEVEL_VERBOSE, ("---> %s\n", __FUNCTION__));

    // This miniport exposes target/scanout0. Do not overwrite its EDID with
    // an unused later scanout's empty reply.
    m_bEDID = m_u32NumScanouts != 0 && m_CtrlQueue.QueryEdidInfo(0, m_EDIDs);

    DbgPrint(TRACE_LEVEL_VERBOSE, ("<--- %s\n", __FUNCTION__));
    return m_bEDID;
}

int VioGpuAdapter::AddEdidModes(void)
{
    PAGED_CODE();
    RtlZeroMemory(m_ModeTimings, sizeof(m_ModeTimings));
    unsigned count = VioGpuReadEdidTimings(GetEdidData(), GetEdidDataSize(), m_ModeTimings, 64);
    // Keep recovery modes, but never let one displace the host's preferred DTD.
    VioGpuAppendTiming(m_ModeTimings, 64, count, VioGpuVirtualTiming(MIN_WIDTH_SIZE, MIN_HEIGHT_SIZE, 60));
    VioGpuAppendTiming(m_ModeTimings, 64, count, VioGpuVirtualTiming(NOM_WIDTH_SIZE, NOM_HEIGHT_SIZE, 60));
    return static_cast<int>(count);
}

void VioGpuAdapter::SetVideoModeInfo(UINT Idx, PVIOGPU_DISP_MODE pModeInfo)
{
    PAGED_CODE();

    PVIDEO_MODE_INFORMATION pMode = NULL;

    pMode = &m_ModeInfo[Idx];
    pMode->Length = sizeof(VIDEO_MODE_INFORMATION);
    pMode->ModeIndex = Idx;
    pMode->VisScreenWidth = pModeInfo->XResolution;
    pMode->VisScreenHeight = pModeInfo->YResolution;
    pMode->ScreenStride = (pModeInfo->XResolution * 4 + 3) & ~0x3;
    const VIOGPU_DISPLAY_TIMING &timing = m_ModeTimings[Idx];
    const ULONG total = timing.TotalWidth * timing.TotalHeight;
    pMode->Frequency = total ? static_cast<ULONG>((timing.PixelClock + total / 2) / total) : 0;
}

NTSTATUS VioGpuAdapter::UpdateChildStatus(BOOLEAN connect)
{
    PAGED_CODE();
    NTSTATUS Status(STATUS_SUCCESS);
    DXGK_CHILD_STATUS ChildStatus;
    PDXGKRNL_INTERFACE pDXGKInterface(m_pVioGpuDod->GetDxgkInterface());

    RtlZeroMemory(&ChildStatus, sizeof(ChildStatus));

    ChildStatus.Type = StatusConnection;
    ChildStatus.ChildUid = 0;
    ChildStatus.HotPlug.Connected = connect;
    Status = pDXGKInterface->DxgkCbIndicateChildStatus(pDXGKInterface->DeviceHandle, &ChildStatus);
    if (Status != STATUS_SUCCESS)
    {
        DbgPrint(TRACE_LEVEL_ERROR,
                 ("<--- %s DxgkCbIndicateChildStatus failed with status %x\n ", __FUNCTION__, Status));
    }
    return Status;
}

void VioGpuAdapter::SetCustomDisplay(_In_ USHORT xres, _In_ USHORT yres)
{
    PAGED_CODE();

    VIOGPU_DISP_MODE tmpModeInfo = {0};

    if (xres < MIN_WIDTH_SIZE || yres < MIN_HEIGHT_SIZE)
    {
        DbgPrint(TRACE_LEVEL_WARNING,
                 ("%s: (%dx%d) less than (%dx%d)\n", __FUNCTION__, xres, yres, MIN_WIDTH_SIZE, MIN_HEIGHT_SIZE));
    }
    tmpModeInfo.XResolution = m_pVioGpuDod->IsFlexResolution() ? xres : max(MIN_WIDTH_SIZE, xres);
    tmpModeInfo.YResolution = m_pVioGpuDod->IsFlexResolution() ? yres : max(MIN_HEIGHT_SIZE, yres);

    DbgPrint(TRACE_LEVEL_FATAL,
             ("%s - %d (%dx%d)\n", __FUNCTION__, m_CustomModeIndex, tmpModeInfo.XResolution, tmpModeInfo.YResolution));

    // Preserve host timing when display-info names a resolution also in EDID.
    // Custom escape modes have no refresh field; only these use virtual60Hz.
    m_ModeTimings[m_CustomModeIndex] = VioGpuVirtualTiming(tmpModeInfo.XResolution, tmpModeInfo.YResolution, 60);
    for (UINT index = 0; index < m_CustomModeIndex; ++index)
    {
        if (m_ModeTimings[index].Width == tmpModeInfo.XResolution &&
            m_ModeTimings[index].Height == tmpModeInfo.YResolution)
        {
            m_ModeTimings[m_CustomModeIndex] = m_ModeTimings[index];
            break;
        }
    }
    SetVideoModeInfo(m_CustomModeIndex, &tmpModeInfo);
}

NTSTATUS VioGpuAdapter::BuildModeList(DXGK_DISPLAY_INFORMATION *pDispInfo)
{
    PAGED_CODE();

    NTSTATUS Status = STATUS_SUCCESS;

    DbgPrint(TRACE_LEVEL_VERBOSE, ("---> %s\n", __FUNCTION__));

    delete[] m_ModeInfo;
    m_ModeInfo = NULL;
    m_ModeCount = 0;

    m_ModeCount = ProcessEdid() + 1;

    m_ModeInfo = new (PagedPool) VIDEO_MODE_INFORMATION[m_ModeCount];
    if (!m_ModeInfo)
    {
        Status = STATUS_NO_MEMORY;
        DbgPrint(TRACE_LEVEL_ERROR, ("VioGpuAdapter::GetModeList failed to allocate m_ModeInfo memory\n"));
        return Status;
    }
    RtlZeroMemory(m_ModeInfo, sizeof(VIDEO_MODE_INFORMATION) * m_ModeCount);

    SetCurrentModeIndex(0);

    pDispInfo->Height = max(pDispInfo->Height, MIN_HEIGHT_SIZE);
    pDispInfo->Width = max(pDispInfo->Width, MIN_WIDTH_SIZE);
    pDispInfo->ColorFormat = D3DDDIFMT_X8R8G8B8;
    pDispInfo->Pitch = (BPPFromPixelFormat(pDispInfo->ColorFormat) / BITS_PER_BYTE) * pDispInfo->Width;

    for (USHORT indx = 0; indx < m_ModeCount - 1; indx++)
    {

        VIOGPU_DISP_MODE geometry = {static_cast<USHORT>(m_ModeTimings[indx].Width),
                                     static_cast<USHORT>(m_ModeTimings[indx].Height)};
        PVIOGPU_DISP_MODE pModeInfo = &geometry;

        DbgPrint(TRACE_LEVEL_INFORMATION,
                 ("%s: modes[%d] x_res = %d, y_res = %d\n",
                  __FUNCTION__,
                  indx,
                  pModeInfo->XResolution,
                  pModeInfo->YResolution));

        SetVideoModeInfo(indx, pModeInfo);
        if (pModeInfo->XResolution == NOM_WIDTH_SIZE && pModeInfo->YResolution == NOM_HEIGHT_SIZE)
        {
            SetCurrentModeIndex(indx);
            DbgPrint(TRACE_LEVEL_FATAL,
                     ("%s: modes[%d] x_res = %d, y_res = %d\n",
                      __FUNCTION__,
                      m_CurrentModeIndex,
                      pModeInfo->XResolution,
                      pModeInfo->YResolution));
        }
    }

    m_CustomModeIndex = (USHORT)(m_ModeCount - 1);

    DbgPrint(TRACE_LEVEL_INFORMATION, ("ModeCount filtered %d\n", m_ModeCount));

    GetDisplayInfo();

    if (m_pVioGpuDod->IsPersistentDispMode0Set())
    {
        SetCustomDisplay(m_pVioGpuDod->GetPersistentDispMode0Width(), m_pVioGpuDod->GetPersistentDispMode0Height());
        SetCurrentModeIndex(m_CustomModeIndex);
    }

    for (UINT idx = 0; idx < m_ModeCount; idx++)
    {
        DbgPrint(TRACE_LEVEL_FATAL,
                 ("index %d, XRes = %d, YRes = %d\n",
                  m_ModeInfo[idx].ModeIndex,
                  m_ModeInfo[idx].VisScreenWidth,
                  m_ModeInfo[idx].VisScreenHeight));
    }

    DbgPrint(TRACE_LEVEL_VERBOSE, ("<--- %s\n", __FUNCTION__));
    return Status;
}
PAGED_CODE_SEG_END

void VioGpuAdapter::ClearNativeContextReadiness(void)
{
    KIRQL oldIrql;
    KeAcquireSpinLock(&m_NativeContextReadinessLock, &oldIrql);
    RtlZeroMemory(&m_NativeContextReadiness, sizeof(m_NativeContextReadiness));
    KeReleaseSpinLock(&m_NativeContextReadinessLock, oldIrql);
}

BOOLEAN VioGpuAdapter::ResetToVgaMode(void)
{
    return NT_SUCCESS(StopNativeContextTransport());
}

void VioGpuAdapter::DestroyFrameBufferObj(BOOLEAN bReset, BOOLEAN bKeepBuffer)
{
    DbgPrint(TRACE_LEVEL_VERBOSE, ("---> %s\n", __FUNCTION__));
    UINT resid = 0;

    if (m_pFrameBuf != NULL)
    {
        resid = (UINT)m_pFrameBuf->GetId();
        if (m_CtrlQueue.IsSynchronousRequestsHealthy())
        {
            m_CtrlQueue.DetachBacking(resid);
            m_CtrlQueue.DestroyResource(resid);
            if (bReset == TRUE)
            {
                m_CtrlQueue.SetScanout(0, 0, 0, 0, 0, 0);
                m_PublishedScanoutResourceId = 0;
            }
        }

        if (bKeepBuffer)
        {
            DbgPrint(TRACE_LEVEL_FATAL,
                     ("%s: Keeping frame buffer object. Don't use except in bugcheck flow!\n", __FUNCTION__));
        }
        else
        {
            delete m_pFrameBuf;
        }
        m_pFrameBuf = NULL;
        m_Idr.PutId(resid);
    }
    DbgPrint(TRACE_LEVEL_VERBOSE, ("<--- %s\n", __FUNCTION__));
}

NTSTATUS VioGpuAdapter::StopNativeContextTransport(void)
{
    PAGED_CODE();

    if (KeGetCurrentIrql() != PASSIVE_LEVEL)
    {
        FailNativeContextAtAnyIrql(VioGpuNativeFailSiteTransportStopIrql);
        return STATUS_DEVICE_NOT_READY;
    }

    NTSTATUS status = WaitNativeContextLifecycle();
    if (status != STATUS_SUCCESS)
    {
        FailNativeContextAtAnyIrql(VioGpuNativeFailSiteTransportStopStatus);
        return status;
    }

    status = StopNativeContextTransportLocked();
    KeReleaseMutex(&m_NativeContextLifecycleMutex, FALSE);
    return status;
}

NTSTATUS VioGpuAdapter::SynchronizeInterruptMessages(void)
{
    PAGED_CODE();

    ULONG messageCount = m_PciResources.GetInterruptMessageCount();
    if (messageCount == 0)
    {
        return STATUS_SUCCESS;
    }
    if (!m_PciResources.HasKnownInterruptMessageCount())
    {
        return STATUS_DEVICE_NOT_READY;
    }
    PDXGKRNL_INTERFACE dxgkInterface = GetDxgkInterface();
    if (dxgkInterface == NULL || dxgkInterface->DxgkCbSynchronizeExecution == NULL)
    {
        return STATUS_DEVICE_NOT_READY;
    }

    for (ULONG messageNumber = 0; messageNumber < messageCount; ++messageNumber)
    {
        BOOLEAN barrierResult = FALSE;
        NTSTATUS barrierStatus = dxgkInterface->DxgkCbSynchronizeExecution(dxgkInterface->DeviceHandle,
                                                                           VioGpuInterruptBarrier,
                                                                           this,
                                                                           messageNumber,
                                                                           &barrierResult);
        if (!NT_SUCCESS(barrierStatus) || !barrierResult)
        {
            DbgPrintEx(DPFLTR_DEFAULT_ID,
                       DPFLTR_ERROR_LEVEL,
                       "viogpu close: interrupt barrier %lu failed, status=0x%08X result=%u\n",
                       messageNumber,
                       barrierStatus,
                       barrierResult);
            return NT_SUCCESS(barrierStatus) ? STATUS_DEVICE_NOT_READY : barrierStatus;
        }
    }
    return STATUS_SUCCESS;
}

NTSTATUS VioGpuAdapter::StopNativeContextTransportLocked(void)
{
    PAGED_CODE();
    DbgPrint(TRACE_LEVEL_FATAL, ("---> %s\n", __FUNCTION__));

    LONG state = InterlockedCompareExchange(&m_NativeContextState,
                                            VioGpuNativeContextOffline,
                                            VioGpuNativeContextOffline);
    if (!IsListEmpty(&m_NativeContextRegistry) && !m_bVirtioInitialized)
    {
        InterlockedCompareExchange(&m_NativeContextState, VioGpuNativeContextFailed, VioGpuNativeContextOffline);
        FailNativeContextAtAnyIrql(VioGpuNativeFailSiteTransportRegistryLive);
        return STATUS_DEVICE_NOT_READY;
    }
    if (state == VioGpuNativeContextOffline)
    {
        if (!IsListEmpty(&m_NativeContextRegistry) || m_pWorkThread != NULL || m_WorkThreadHandle != NULL ||
            m_bVirtioInitialized || m_bQueuesInitialized || m_GpuBuf.HasAllocationOwner() ||
            m_FrameSegment.GetSize() != 0 || m_CursorSegment.GetSize() != 0)
        {
            state = InterlockedCompareExchange(&m_NativeContextState,
                                               VioGpuNativeContextFailed,
                                               VioGpuNativeContextOffline);
            if (state == VioGpuNativeContextOffline)
            {
                state = VioGpuNativeContextFailed;
            }
        }
        else
        {
            ClearNativeContextReadiness();
            return STATUS_SUCCESS;
        }
    }
    if (state == VioGpuNativeContextFailed)
    {
        LONG observed = InterlockedCompareExchange(&m_NativeContextState,
                                                   VioGpuNativeContextQuiescing,
                                                   VioGpuNativeContextFailed);
        if (observed == VioGpuNativeContextFailed)
        {
            InterlockedIncrement(&m_NativeContextGeneration);
            InterlockedIncrement64(&m_NativeContextResetGeneration);
            state = VioGpuNativeContextQuiescing;
        }
        else
        {
            state = observed;
        }
    }
    if (state == VioGpuNativeContextOffline)
    {
        return STATUS_SUCCESS;
    }

    while (state != VioGpuNativeContextQuiescing)
    {
        if (state != VioGpuNativeContextStarting && state != VioGpuNativeContextReady)
        {
            FailNativeContextAtAnyIrql(VioGpuNativeFailSiteTransportState);
            return STATUS_DEVICE_NOT_READY;
        }
        LONG observed = InterlockedCompareExchange(&m_NativeContextState, VioGpuNativeContextQuiescing, state);
        if (observed == state)
        {
            state = VioGpuNativeContextQuiescing;
            InterlockedIncrement(&m_NativeContextGeneration);
            InterlockedIncrement64(&m_NativeContextResetGeneration);
            break;
        }
        state = observed;
    }

    /* D-state and partial-start teardown do not complete the outer adapter
     * rundown used by SubmitCommand.  Close this transport generation under
     * the same lock as QueueNativeSubmit before resetting or deleting its
     * virtqueues.  A submitter already in that critical section has left it
     * when this call returns; later submitters fail closed. */
    m_CtrlQueue.PoisonNativeSubmitBacklog();
#if defined(VIOGPU_NATIVE_CONTEXT)
    CompleteNativeSubmitRundown();
#endif
    InvalidateNativeContextRegistrationsLocked();

    NTSTATUS status = m_CtrlQueue.QuiesceSynchronousRequests();
    if (!NT_SUCCESS(status))
    {
        FailNativeContextAtAnyIrql(VioGpuNativeFailSiteTransportQuiesce);
        return status;
    }

    status = StopWorkThread();
    if (!NT_SUCCESS(status))
    {
        FailNativeContextAtAnyIrql(VioGpuNativeFailSiteTransportStopWorkThread);
        return status;
    }

    m_pVioGpuDod->SetHardwareInit(FALSE);

    if (m_bQueuesInitialized && !m_bVirtioInitialized)
    {
        FailNativeContextAtAnyIrql(VioGpuNativeFailSiteTransportQueues);
        return STATUS_DEVICE_NOT_READY;
    }
    InterlockedExchange(&m_InterruptDispatchEnabled, FALSE);
    if (m_bVirtioInitialized)
    {
        status = SynchronizeInterruptMessages();
        if (!NT_SUCCESS(status))
        {
            FailNativeContextAtAnyIrql(VioGpuNativeFailSiteTransportSyncInterrupts);
            return status;
        }
        KeFlushQueuedDpcs();
    }
    if (m_bQueuesInitialized)
    {
        m_CtrlQueue.DisableInterrupt();
        m_CursorQueue.DisableInterrupt();
    }
    if (m_bVirtioInitialized)
    {
        // The ISR gate, per-message barriers, and DPC drain must precede any
        // queue or device mutation. A successful reset is the Host-owner proof.
        status = virtio_device_reset_checked(&m_VioDev);
        if (!NT_SUCCESS(status) || virtio_get_status(&m_VioDev) != 0)
        {
            FailNativeContextAtAnyIrql(VioGpuNativeFailSiteTransportStatus);
            return NT_SUCCESS(status) ? STATUS_DEVICE_NOT_READY : status;
        }
        /* A confirmed device reset is the Host-ownership boundary.  Publish
         * retirement before any later fallible teardown check so surviving
         * allocations never retain an unretirable pre-reset Host identity. */
        Publish2DResetRetirementLocked();
        status = RetireAllNativeContextOwnersLocked();
        if (!NT_SUCCESS(status))
        {
            FailNativeContextAtAnyIrql(VioGpuNativeFailSiteTransportRetireOwners);
            return status;
        }
        status = SynchronizeInterruptMessages();
        if (!NT_SUCCESS(status))
        {
            FailNativeContextAtAnyIrql(VioGpuNativeFailSiteTransportSyncInterruptsFinal);
            return status;
        }
    }
    if (m_bQueuesInitialized)
    {
        InterlockedExchange((PLONG)&m_PendingWorks, 0);
        virtio_delete_queues(&m_VioDev);
        /* Backlog links are separate from VioGpuBuf's ownership lists.  Drop
         * them while every GPU_VBUFFER is still owned by VioGpuBuf.  Close()
         * invokes cancellation callbacks and may free those buffers, so doing
         * this afterwards would traverse LIST_ENTRY nodes embedded in freed
         * memory. */
        m_CtrlQueue.DetachNativeSubmitBacklog();
        m_CtrlQueue.Close();
        m_CursorQueue.Close();
        m_bQueuesInitialized = FALSE;
    }
    else if (m_bVirtioInitialized)
    {
        InterlockedExchange((PLONG)&m_PendingWorks, 0);
    }
    else
    {
        InterlockedExchange((PLONG)&m_PendingWorks, 0);
    }
    if (m_bVirtioInitialized)
    {
        virtio_device_shutdown(&m_VioDev);
        m_bVirtioInitialized = FALSE;
    }
    m_CtrlQueue.CompleteSynchronousRequestTeardown();
    DestroyCursor();
#if defined(VIOGPU_NATIVE_CONTEXT)
    /* Stop has published confirmed reset retirement before reaching here.
     * Keep the segment and IDs if any owner still cannot prove retirement. */
    RetireFrameBufferMode(m_FrameBufferOwner);
    m_FrameBufferOwner = NULL;
    m_pFrameBuf = NULL;
    m_FrameBufWidth = 0;
    m_FrameBufHeight = 0;
    if (!CollectRetiredFrameBuffers())
    {
        return STATUS_DEVICE_NOT_READY;
    }
#else
    DestroyFrameBufferObj(TRUE, FALSE);
#endif
    m_FrameSegment.Close();
    m_CursorSegment.Close();
    if (!m_GpuBuf.Close())
    {
        FailNativeContextAtAnyIrql(VioGpuNativeFailSiteTransportBufClose);
        return STATUS_DEVICE_NOT_READY;
    }
    ClearNativeContextReadiness();
    m_u64HostFeatures = 0;
    m_u64GuestFeatures = 0;
    m_u32NumCapsets = 0;
    m_u32NumScanouts = 0;
    InterlockedExchange(&m_NativeContextState, VioGpuNativeContextOffline);
    DbgPrint(TRACE_LEVEL_FATAL, ("<--- %s\n", __FUNCTION__));
    return STATUS_SUCCESS;
}

NTSTATUS VioGpuAdapter::ControlInterrupt(_In_ BOOLEAN enableInterrupt)
{
    PAGED_CODE();

    if (!m_bVirtioInitialized || !m_bQueuesInitialized || m_pVioGpuDod == NULL || !m_pVioGpuDod->IsHardwareInit())
    {
        return STATUS_DEVICE_NOT_READY;
    }

    if (enableInterrupt)
    {
        PDXGKRNL_INTERFACE dxgkInterface = m_pVioGpuDod->GetDxgkInterface();
        if (!m_CtrlQueue.IsInitialized() || !m_CursorQueue.IsInitialized() ||
            dxgkInterface == NULL || dxgkInterface->DxgkCbQueueDpc == NULL)
        {
            m_CtrlQueue.DisableInterrupt();
            m_CursorQueue.DisableInterrupt();
            InterlockedExchange(&m_InterruptDispatchEnabled, FALSE);
            return STATUS_DEVICE_NOT_READY;
        }

        /* FALSE means callbacks are enabled with used buffers already pending,
         * not a failed queue. Enable both queues, then drain both once after
         * publishing the ISR gate. The unconditional drain also covers a used
         * entry arriving after enable_cb's check but before the gate opens;
         * its interrupt may have been discarded while dispatch was closed. */
        (VOID)m_CtrlQueue.EnableInterrupt();
        (VOID)m_CursorQueue.EnableInterrupt();
        InterlockedExchange(&m_InterruptDispatchEnabled, TRUE);
        InterlockedOr((PLONG)&m_PendingWorks, ISR_REASON_DISPLAY | ISR_REASON_CURSOR);
        dxgkInterface->DxgkCbQueueDpc(dxgkInterface->DeviceHandle);
        return STATUS_SUCCESS;
    }

    /* Match the transport teardown ordering: close the ISR publication gate,
     * synchronize every message, drain already queued DPCs, then mask queues. */
    InterlockedExchange(&m_InterruptDispatchEnabled, FALSE);
    NTSTATUS status = SynchronizeInterruptMessages();
    if (!NT_SUCCESS(status))
    {
        return status;
    }
    KeFlushQueuedDpcs();
    m_CtrlQueue.DisableInterrupt();
    m_CursorQueue.DisableInterrupt();
    return STATUS_SUCCESS;
}

BOOLEAN VioGpuAdapter::InterruptRoutine(_In_ PDXGKRNL_INTERFACE pDxgkInterface, _In_ ULONG MessageNumber)
{
    DbgPrint(TRACE_LEVEL_VERBOSE, ("---> %s MessageNumber = %d\n", __FUNCTION__, MessageNumber));
    if (InterlockedCompareExchange(&m_InterruptDispatchEnabled, FALSE, FALSE) == FALSE)
    {
        return FALSE;
    }
    ULONG intReason = 0;

    if (m_PciResources.IsMSIEnabled())
    {
        switch (MessageNumber)
        {
            case 0:
                intReason = ISR_REASON_CHANGE;
                break;
            case 1:
                intReason = ISR_REASON_DISPLAY;
                break;
            case 2:
                intReason = ISR_REASON_CURSOR;
                break;
            default:
                DbgPrint(TRACE_LEVEL_FATAL,
                         ("---> %s Unknown Interrupt Reason MessageNumber%d\n", __FUNCTION__, MessageNumber));
        }
    }
    else
    {
        UNREFERENCED_PARAMETER(MessageNumber);
        UCHAR isrstat = virtio_read_isr_status(&m_VioDev);

        if ((isrstat & 1U) != 0)
        {
            intReason |= ISR_REASON_DISPLAY | ISR_REASON_CURSOR;
        }
        if ((isrstat & VIRTIO_PCI_ISR_CONFIG) != 0)
        {
            intReason |= ISR_REASON_CHANGE;
        }
    }

    BOOLEAN serviced = intReason != 0;
    if (serviced)
    {
        if (!m_pVioGpuDod->IsRenderOnly() && m_pVioGpuDod->IsUsePresentProgress() &&
            (intReason & ISR_REASON_DISPLAY) == ISR_REASON_DISPLAY)
        {
            DXGKARGCB_NOTIFY_INTERRUPT_DATA NotifyInterrupt = {};
            NotifyInterrupt.InterruptType = DXGK_INTERRUPT_DISPLAYONLY_PRESENT_PROGRESS;
            NotifyInterrupt.DisplayOnlyPresentProgress.VidPnSourceId = 0;

            NotifyInterrupt.DisplayOnlyPresentProgress.ProgressId = DXGK_PRESENT_DISPLAYONLY_PROGRESS_ID_COMPLETE;
            pDxgkInterface->DxgkCbNotifyInterrupt(pDxgkInterface->DeviceHandle, &NotifyInterrupt);
        }

        InterlockedOr((PLONG)&m_PendingWorks, intReason);
        if ((intReason & ISR_REASON_DISPLAY) != 0)
        {
            (VOID) InterlockedCompareExchange64(&m_DisplayIsrTicks, KeQueryPerformanceCounter(NULL).QuadPart, 0);
        }
        pDxgkInterface->DxgkCbQueueDpc(pDxgkInterface->DeviceHandle);
    }

    DbgPrint(TRACE_LEVEL_VERBOSE, ("<--- %s\n", __FUNCTION__));

    return serviced;
}

void VioGpuAdapter::ThreadWork(_In_ PVOID Context)
{
    VioGpuAdapter *pdev = reinterpret_cast<VioGpuAdapter *>(Context);
    pdev->ThreadWorkRoutine();
}

VOID VioGpuAdapter::RecordActiveScanout(_In_ UINT resourceId,
                                        _In_ UINT width,
                                        _In_ UINT height,
                                        _In_ BOOLEAN guestBlob,
                                        _In_ BOOLEAN nativeResource,
                                        _In_ BOOLEAN nativeAhb)
{
    KIRQL oldIrql;
    KeAcquireSpinLock(&m_ActiveScanoutLock, &oldIrql);
    InterlockedExchange(&m_ExplicitPresentResourceId, 0);
    m_ActiveScanoutGuestBlob = guestBlob;
    m_ActiveScanoutNative = nativeResource;
    m_ActiveScanoutNativeAhb = nativeAhb;
    InterlockedExchange(&m_ActiveScanoutWidth, static_cast<LONG>(width));
    InterlockedExchange(&m_ActiveScanoutHeight, static_cast<LONG>(height));
    InterlockedExchange(&m_ActiveScanoutResourceId, static_cast<LONG>(resourceId));
    KeReleaseSpinLock(&m_ActiveScanoutLock, oldIrql);
}

VOID VioGpuAdapter::LatchFlippedScanout(_In_ UINT resourceId, _In_ UINT width, _In_ UINT height)
{
    /* Without this every MMIO flip re-armed the vsync republish: the bind's
     * SET_SCANOUT clears the latch and only a Present sets it again, so the
     * worker flushed the unchanged primary on every guest vblank (164.6/s
     * against 59.3 flips/s). Each of those was a host blit plus a reader
     * fence, and the Android layer counted the repeats as frames. */
    KIRQL oldIrql;
    KeAcquireSpinLock(&m_ActiveScanoutLock, &oldIrql);
    if (resourceId != 0 &&
        static_cast<UINT>(InterlockedCompareExchange(&m_ActiveScanoutResourceId, 0, 0)) == resourceId &&
        static_cast<UINT>(InterlockedCompareExchange(&m_ActiveScanoutWidth, 0, 0)) == width &&
        static_cast<UINT>(InterlockedCompareExchange(&m_ActiveScanoutHeight, 0, 0)) == height)
    {
        InterlockedExchange(&m_ExplicitPresentResourceId, static_cast<LONG>(resourceId));
    }
    KeReleaseSpinLock(&m_ActiveScanoutLock, oldIrql);
}

BOOLEAN VioGpuAdapter::IsActiveScanoutResource(_In_ UINT resourceId)
{
    return resourceId != 0 &&
           static_cast<UINT>(InterlockedCompareExchange(&m_ActiveScanoutResourceId, 0, 0)) == resourceId;
}

VOID VioGpuAdapter::RequestScanoutRefresh(void)
{
    const LONG resourceId = InterlockedCompareExchange(&m_ActiveScanoutResourceId, 0, 0);
#if defined(VIOGPU_NATIVE_CONTEXT)
    /* A published MMIO flip is bound by the worker; wake it regardless. */
    const BOOLEAN flipPending = m_pVioGpuDod != NULL && m_pVioGpuDod->HasPendingFlip();
#else
    const BOOLEAN flipPending = FALSE;
#endif
    if (!flipPending && resourceId != 0 && InterlockedCompareExchange(&m_ExplicitPresentResourceId, 0, 0) == resourceId)
    {
        return;
    }
    /* Called from the vsync DPC. Coalesce pending worker notifications,
     * including ticks while the worker waits for the prior host response. */
    const LONG alreadyPending = InterlockedCompareExchange(&m_ScanoutRefreshRequested, 1, 0);
    if (alreadyPending == 0 || flipPending)
    {
        KeSetEvent(&m_ConfigUpdateEvent, IO_NO_INCREMENT, FALSE);
    }
}

#if defined(VIOGPU_NATIVE_CONTEXT)
VOID VioGpuAdapter::ResumeDeferredScanoutRefresh(void)
{
    if (m_pVioGpuDod != NULL && m_pVioGpuDod->HasNativeAhbPagingTransfers())
        return;
    if (InterlockedCompareExchange(&m_ScanoutRefreshRequested, 0, 0) != 0)
        KeSetEvent(&m_ConfigUpdateEvent, IO_NO_INCREMENT, FALSE);
}
#endif

void VioGpuAdapter::RefreshActiveScanout(void)
{
#if defined(VIOGPU_NATIVE_CONTEXT)
    // Serialize the snapshot and host flush with mode bind + PUBLISH_ONLY.
    // A bind clears the explicit latch before owned publication completes.
    // This is the display worker, not the native submission dispatcher.
    // Waiting here also guarantees a pending refresh is not left unwoken.
    if (m_pVioGpuDod != NULL) m_pVioGpuDod->AcquireFlipApply();
    struct FlipApplyScope
    {
        VioGpuDod *Owner;
        ~FlipApplyScope() { if (Owner != NULL) Owner->ReleaseFlipApply(); }
    } flipApplyScope = {m_pVioGpuDod};
    /* Each AHB paging chunk reacquires the same synchronous queue mutex.
     * Repeated full-screen refreshes can starve that paging transaction.
     * Leave the pending bit set BEFORE checking out: the last paging owner
     * can then wake us even if it exits immediately after this load. Explicit
     * flips, consumer release work and config changes still run in the worker.
     * A refresh admitted before a new paging owner may finish normally. */
    if (m_pVioGpuDod != NULL && m_pVioGpuDod->HasNativeAhbPagingTransfers())
        return;
    // Paging detach/unref deliberately does not take FlipApply. Keep the
    // active identity and both raw refresh commands in one publication.
    VioGpuDod::NativePublicationScope publication(m_pVioGpuDod, TRUE);
#endif
    if (InterlockedExchange(&m_ScanoutRefreshRequested, 0) == 0)
    {
        return;
    }

    KIRQL oldIrql;
    KeAcquireSpinLock(&m_ActiveScanoutLock, &oldIrql);
    const UINT resourceId = static_cast<UINT>(InterlockedCompareExchange(&m_ActiveScanoutResourceId, 0, 0));
    const UINT width = static_cast<UINT>(InterlockedCompareExchange(&m_ActiveScanoutWidth, 0, 0));
    const UINT height = static_cast<UINT>(InterlockedCompareExchange(&m_ActiveScanoutHeight, 0, 0));
    const BOOLEAN guestBlob = m_ActiveScanoutGuestBlob;
    const BOOLEAN nativeScanout = m_ActiveScanoutNative;
    const BOOLEAN nativeAhb = m_ActiveScanoutNativeAhb;
    KeReleaseSpinLock(&m_ActiveScanoutLock, oldIrql);
    if (resourceId == 0 || width == 0 || height == 0 || m_pVioGpuDod == NULL || !m_pVioGpuDod->IsDriverActive() ||
        static_cast<UINT>(InterlockedCompareExchange(&m_ExplicitPresentResourceId, 0, 0)) == resourceId)
    {
        return;
    }

#if defined(VIOGPU_NATIVE_CONTEXT)
    // Feature 12 native AHB presentation is explicit (owned snapshot or
    // direct AHB protocol). A failed bind must never trigger a raw flush
    // which replaces the previous owned output with an unowned primary.
    if (nativeAhb && SupportsNativeBlt()) return;
    /* Transport teardown closes this rundown before stopping the worker.  Keep
     * the periodic refresh on the same submission lifetime as WDDM presents so
     * a synchronous Native AHB flush cannot race virtqueue reset. */
    const BOOLEAN operationAcquired = AcquireNativeSubmitOperation();
    if (!operationAcquired)
    {
        return;
    }
#endif

    /* The compositor can write the primary in place without another Present.
     * Keep one periodic command outstanding: otherwise each vsync queues a
     * full-screen transfer/flush while the host is still copying older ones,
     * delaying native context creation and paging behind that backlog.
     * Waiting here leaves the DPC free and coalesces later refresh requests.
     * Native AHB also needs the host response before reusing its presentation. */
    const BOOLEAN refreshed = nativeAhb
                                  ? m_CtrlQueue.FlushResourceSynchronous(resourceId, width, height, 0, 0, FALSE) ==
                                        VioGpuHostContextConfirmed
                                  : (guestBlob || nativeScanout ||
                                     m_CtrlQueue.TransferToHost2DSynchronous(resourceId, 0, width, height, 0, 0) ==
                                         VioGpuHostContextConfirmed) &&
                                        m_CtrlQueue.FlushResourceSynchronous(resourceId, width, height, 0, 0, nativeScanout) ==
                                            VioGpuHostContextConfirmed;
#if defined(VIOGPU_NATIVE_CONTEXT)
    ReleaseNativeSubmitOperation();
#endif
    if (refreshed)
    {
        m_pVioGpuDod->CountDisplayEvent(48);
    }
}

void VioGpuAdapter::ThreadWorkRoutine(void)
{
    KeSetPriorityThread(KeGetCurrentThread(), LOW_REALTIME_PRIORITY);
    /* The flip path polls the control queue with half-millisecond waits;
     * at the default 15.6 ms clock those would not poll at all. */
    (VOID) ExSetTimerResolution(5000, TRUE);

    for (;;)
    {
        LARGE_INTEGER refreshRetry = {};
        PLARGE_INTEGER waitTimeout = NULL;
#if defined(VIOGPU_NATIVE_CONTEXT)
        refreshRetry.QuadPart = m_pVioGpuDod->NativeBltRefreshWait();
        if (refreshRetry.QuadPart != 0) waitTimeout = &refreshRetry;
#endif
        KeWaitForSingleObject(&m_ConfigUpdateEvent, Executive, KernelMode, FALSE, waitTimeout);

        if (m_bStopWorkThread)
        {
            (VOID) ExSetTimerResolution(0, FALSE);
            PsTerminateSystemThread(STATUS_SUCCESS);
            break;
        }
#if defined(VIOGPU_NATIVE_CONTEXT)
        VioGpuWddmApplyPendingFlip(m_pVioGpuDod);
        if (InterlockedExchange(&m_NativeAhbRefreshRequested, 0) != 0 ||
            m_pVioGpuDod->NativeBltRefreshWait() == -1)
            VioGpuWddmRefreshNativeScanout(m_pVioGpuDod, FALSE);
#endif
        RefreshActiveScanout();
        ConfigChanged();
#if (DXGKDDI_INTERFACE_VERSION >= DXGKDDI_INTERFACE_VERSION_WDDM2_3)
        RefreshColorConnection();
#endif
        if (!m_pVioGpuDod->IsRenderOnly())
        {
            NotifyResolutionEvent();
        }
    }
}

void VioGpuAdapter::ConfigChanged(void)
{
    DbgPrint(TRACE_LEVEL_FATAL, ("<--> %s\n", __FUNCTION__));
    UINT32 events_read, events_clear = 0;
    virtio_get_config(&m_VioDev, FIELD_OFFSET(GPU_CONFIG, events_read), &events_read, sizeof(m_u32NumScanouts));
    if (events_read & VIRTIO_GPU_EVENT_NATIVE_SCANOUT_PROFILE)
    {
        /* Separate from REFRESH and any active resource. ACK before QUERY so
         * a racing replacement leaves a further authoritative query pending. */
        UINT32 profileClear = VIRTIO_GPU_EVENT_NATIVE_SCANOUT_PROFILE;
        virtio_set_config(&m_VioDev, FIELD_OFFSET(GPU_CONFIG, events_clear), &profileClear, sizeof(profileClear));
#if defined(VIOGPU_NATIVE_CONTEXT)
        ObserveNativeScanoutProfile();
#endif
    }
    if (events_read & VIRTIO_GPU_EVENT_NATIVE_AHB_REFRESH)
    {
        // Acknowledge before reserving/querying the current consumer. An attach
        // racing the async operation then leaves a new notification pending.
        UINT32 refreshClear = VIRTIO_GPU_EVENT_NATIVE_AHB_REFRESH;
        virtio_set_config(&m_VioDev, FIELD_OFFSET(GPU_CONFIG, events_clear), &refreshClear, sizeof(refreshClear));
#if defined(VIOGPU_NATIVE_CONTEXT)
        VioGpuWddmRefreshNativeScanout(m_pVioGpuDod, TRUE);
#endif
    }
    if (events_read & VIRTIO_GPU_EVENT_DISPLAY)
    {
        if (m_pVioGpuDod->IsRenderOnly())
        {
            events_clear |= VIRTIO_GPU_EVENT_DISPLAY;
            virtio_set_config(&m_VioDev,
                              FIELD_OFFSET(GPU_CONFIG, events_clear),
                              &events_clear,
                              sizeof(m_u32NumScanouts));
            return;
        }
        GetDisplayInfo();
        if (!m_CtrlQueue.IsSynchronousRequestsHealthy())
        {
            FailNativeContextAtAnyIrql(VioGpuNativeFailSiteConfigChangedHealth);
            ClearNativeContextReadiness();
            return;
        }
        events_clear |= VIRTIO_GPU_EVENT_DISPLAY;
        virtio_set_config(&m_VioDev, FIELD_OFFSET(GPU_CONFIG, events_clear), &events_clear, sizeof(m_u32NumScanouts));
#if (DXGKDDI_INTERFACE_VERSION >= DXGKDDI_INTERFACE_VERSION_WDDM2_3)
        // Keep the SDR display-event report of the default build unless a PQ
        // renegotiation pulse currently holds the monitor disconnected; the
        // color refresh that follows in the worker applies the HDR policy.
        if (InterlockedCompareExchange(&m_pVioGpuDod->m_ColorMonitorConnected, 0, 0) != 0)
        {
            UpdateChildStatus(TRUE);
        }
        InterlockedExchange(&m_ColorConnectionRefreshRequested, 1);
#else
        UpdateChildStatus(TRUE);
#endif
    }
}

#if (DXGKDDI_INTERFACE_VERSION >= DXGKDDI_INTERFACE_VERSION_WDDM2_3)
void VioGpuAdapter::RequestColorConnectionRefresh()
{
    InterlockedExchange(&m_ColorConnectionRefreshRequested, 1);
    KeSetEvent(&m_ConfigUpdateEvent, IO_NO_INCREMENT, FALSE);
}

void VioGpuAdapter::RefreshColorConnection()
{
    if (InterlockedExchange(&m_ColorConnectionRefreshRequested, 0) == 0 || m_pVioGpuDod->IsRenderOnly())
    {
        return;
    }
    VIOGPU_DISPLAY_COLOR_RESPONSE caps = {};
    BOOLEAN discovered = FALSE;
    {
        VioGpuDod::ColorStateOperation operation(m_pVioGpuDod);
        if (!operation.Acquired())
        {
            // Retry on the next configuration wake rather than drop the request.
            InterlockedExchange(&m_ColorConnectionRefreshRequested, 1);
            return;
        }
        // DVCL discovery refuses a detached/unknown Surface and an older host
        // refuses the command. Neither may remove the SDR monitor.
        discovered = m_pVioGpuDod->QueryDisplayColor(&caps) && caps.generation != 0;
        m_pVioGpuDod->ClearColorPresentCompletion();
    }
    // Only an interruptible child may be reported disconnected; the descriptor
    // is the registry-selected one QueryChildRelations reported.
    const bool interruptible = m_pVioGpuDod->ChildDescriptor().HpdAwareness == VioGpuHpdInterruptible &&
                               InterlockedCompareExchange(&m_pVioGpuDod->m_ColorHpdEnabled, 0, 0) != 0;
    const auto action = VioGpuColorConnectionAction(m_ColorConnectionInitialized != FALSE,
                                                    interruptible,
                                                    discovered != FALSE,
                                                    &m_ColorNotifiedCapabilities,
                                                    discovered ? &caps : nullptr);
    // Callbacks run outside ColorStateOperation: an OS callback may
    // immediately query the driver again.
    if (action == VioGpuColorConnectionReenumerate)
    {
        InterlockedExchange(&m_pVioGpuDod->m_ColorMonitorConnected, 0);
        if (!NT_SUCCESS(UpdateChildStatus(FALSE)))
        {
            InterlockedExchange(&m_pVioGpuDod->m_ColorMonitorConnected, 1);
            InterlockedExchange(&m_ColorConnectionRefreshRequested, 1);
            return;
        }
    }
    if (action != VioGpuColorConnectionNone)
    {
        InterlockedExchange(&m_pVioGpuDod->m_ColorMonitorConnected, 1);
        if (!NT_SUCCESS(UpdateChildStatus(TRUE)))
        {
            // QueryChildStatus keeps answering connected; retry the report.
            InterlockedExchange(&m_ColorConnectionRefreshRequested, 1);
            return;
        }
    }
    if (discovered)
    {
        m_ColorNotifiedCapabilities = caps;
    }
    else
    {
        RtlZeroMemory(&m_ColorNotifiedCapabilities, sizeof(m_ColorNotifiedCapabilities));
    }
    m_ColorConnectionInitialized = TRUE;
}
#endif

VOID VioGpuAdapter::DpcRoutine(_In_ PDXGKRNL_INTERFACE pDxgkInterface)
{
    DbgPrint(TRACE_LEVEL_VERBOSE, ("---> %s\n", __FUNCTION__));
    UNREFERENCED_PARAMETER(pDxgkInterface);
    PGPU_VBUFFER pvbuf = NULL;
    UINT len = 0;
    ULONG reason;
    /* Time from the control-queue interrupt to this DPC, and this DPC's own
     * run: every host answer and fence completion the guest waits on passes
     * through both. */
    LARGE_INTEGER frequency;
    const LONGLONG dpcStart = KeQueryPerformanceCounter(&frequency).QuadPart;
    const LONGLONG isrTicks = InterlockedExchange64(&m_DisplayIsrTicks, 0);
    if (isrTicks != 0 && dpcStart - isrTicks > frequency.QuadPart / 1000)
    {
        m_pVioGpuDod->CountDisplayEvent(VioGpuIsrToDpcOver1ms);
    }
    while ((reason = InterlockedExchange((PLONG)&m_PendingWorks, 0)) != 0)
    {
        if ((reason & ISR_REASON_DISPLAY))
        {
            while ((pvbuf = m_CtrlQueue.DequeueBuffer(&len)) != NULL)
            {
                DbgPrint(TRACE_LEVEL_VERBOSE, ("---> %s m_CtrlQueue pvbuf = %p len = %d\n", __FUNCTION__, pvbuf, len));
                pvbuf->response_size = len;
                PGPU_CTRL_HDR pcmd = (PGPU_CTRL_HDR)pvbuf->buf;
                PGPU_CTRL_HDR resp = (PGPU_CTRL_HDR)pvbuf->resp_buf;

                if (len < sizeof(GPU_CTRL_HDR))
                {
                    DbgPrint(TRACE_LEVEL_ERROR, ("<--- %s short response, bytes = %u\n", __FUNCTION__, len));
                }
                else if (resp->type >= VIRTIO_GPU_RESP_ERR_UNSPEC)
                {
                    DbgPrint(TRACE_LEVEL_FATAL, ("!!!!! Command failed %d", resp->type));
                }
                if (len >= sizeof(GPU_CTRL_HDR) && resp->type != VIRTIO_GPU_RESP_OK_NODATA)
                {
                    DbgPrint(TRACE_LEVEL_ERROR,
                             ("<--- %s type = %xlu flags = %lu fence_id = %llu ctx_id = %lu cmd_type = %lu\n",
                              __FUNCTION__,
                              resp->type,
                              resp->flags,
                              resp->fence_id,
                              resp->ctx_id,
                              pcmd->type));
                }
                VIOGPU_VBUFFER_TERMINAL_CLAIM terminalClaim = VioGpuClaimVbufferTerminalCallbacks(pvbuf);
                if (terminalClaim == VioGpuVbufferTerminalClaimLost)
                {
                    continue;
                }
                void (*completeCallback)(void *) = pvbuf->complete_cb;
                void *completeContext = pvbuf->complete_ctx;
                if (completeCallback != NULL)
                {
                    VioGpuDetachVbufferTerminalCallbacks(pvbuf);
                    completeCallback(completeContext);
                    continue;
                }
                if (terminalClaim == VioGpuVbufferTerminalClaimWon)
                {
                    VioGpuDetachVbufferTerminalCallbacks(pvbuf);
                    m_CtrlQueue.ReleaseBuffer(pvbuf);
                    FailNativeContextAtAnyIrql(VioGpuNativeFailSiteDpcUnexpectedCompletion);
                    continue;
                }
                if (pvbuf->auto_release)
                {
                    m_CtrlQueue.ReleaseBuffer(pvbuf);
                }
            };
            if (InterlockedCompareExchange(&m_InterruptDispatchEnabled, FALSE, FALSE) != FALSE &&
                !m_pVioGpuDod->IsHardwareResetRequested())
            {
                m_CtrlQueue.DrainNativeSubmitBacklog();
            }
        }
        if ((reason & ISR_REASON_CURSOR))
        {
            while ((pvbuf = m_CursorQueue.DequeueCursor(&len)) != NULL)
            {
                DbgPrint(TRACE_LEVEL_VERBOSE,
                         ("---> %s m_CursorQueue pvbuf = %p len = %u\n", __FUNCTION__, pvbuf, len));
                m_CursorQueue.ReleaseBuffer(pvbuf);
            };
        }
        if (reason & ISR_REASON_CHANGE)
        {
            DbgPrint(TRACE_LEVEL_FATAL, ("---> %s ConfigChanged\n", __FUNCTION__));
            KeSetEvent(&m_ConfigUpdateEvent, IO_NO_INCREMENT, FALSE);
        }
    }
    DbgPrint(TRACE_LEVEL_VERBOSE, ("<--- %s\n", __FUNCTION__));
    if (KeQueryPerformanceCounter(NULL).QuadPart - dpcStart > frequency.QuadPart / 1000)
    {
        m_pVioGpuDod->CountDisplayEvent(VioGpuDpcRunOver1ms);
    }
}

__declspec(noinline) VOID VioGpuAdapter::ResetDevice(VOID)
{
    DbgPrint(TRACE_LEVEL_INFORMATION, ("---> %s\n", __FUNCTION__));
#if defined(VIOGPU_NATIVE_CONTEXT)
    /* FailNativeContextAtAnyIrql already records its own caller, but every
     * ResetDevice() path names the same frame, so that provenance stops at
     * "ResetDevice+0x60" and cannot separate a scheduler preemption from a
     * power transition or a TDR.  Record who called ResetDevice itself. */
    ULONG_PTR resetImageBase = reinterpret_cast<ULONG_PTR>(&__ImageBase);
    ULONG_PTR resetReturnAddress = reinterpret_cast<ULONG_PTR>(_ReturnAddress());
    ULONG_PTR resetCallerRva = resetReturnAddress >= resetImageBase ? resetReturnAddress - resetImageBase : 0;
    if (m_pVioGpuDod != NULL)
    {
        m_pVioGpuDod->RecordResetDeviceProvenance(resetCallerRva);
    }
#endif
    FailNativeContextAtAnyIrql(VioGpuNativeFailSiteResetDeviceEntry);
    DbgPrint(TRACE_LEVEL_VERBOSE, ("<--- %s\n", __FUNCTION__));
}

UINT ColorFormat(UINT format)
{
    switch (format)
    {
        case D3DDDIFMT_A8R8G8B8:
            return VIRTIO_GPU_FORMAT_B8G8R8A8_UNORM;
        case D3DDDIFMT_X8R8G8B8:
            return VIRTIO_GPU_FORMAT_B8G8R8X8_UNORM;
        case D3DDDIFMT_A8B8G8R8:
            return VIRTIO_GPU_FORMAT_R8G8B8A8_UNORM;
        case D3DDDIFMT_X8B8G8R8:
            return VIRTIO_GPU_FORMAT_R8G8B8X8_UNORM;
#if (DXGKDDI_INTERFACE_VERSION >= DXGKDDI_INTERFACE_VERSION_WDDM2_3)
        case D3DDDIFMT_A2B10G10R10:
            return VIRTIO_GPU_FORMAT_R10G10B10A2_UNORM;
        case D3DDDIFMT_A2R10G10B10:
            return VIRTIO_GPU_FORMAT_B10G10R10A2_UNORM;
#if defined(VIOGPU_CANONICAL_FP16_SCANOUT)
        case D3DDDIFMT_A16B16G16R16F:
            return VIRTIO_GPU_FORMAT_R16G16B16A16_FLOAT;
#endif
#endif
    }
    DbgPrint(TRACE_LEVEL_ERROR, ("---> %s Unsupported color format %d\n", __FUNCTION__, format));
#if (DXGKDDI_INTERFACE_VERSION >= DXGKDDI_INTERFACE_VERSION_WDDM2_3)
    // With ten-bit storage available an unknown layout must never be guessed
    // as BGRA: CreateFrameBufferObj refuses it instead.
    return 0;
#else
    return VIRTIO_GPU_FORMAT_B8G8R8A8_UNORM;
#endif
}

PAGED_CODE_SEG_BEGIN
BOOLEAN VioGpuAdapter::CreateFrameBufferObj(PVIDEO_MODE_INFORMATION pModeInfo, CURRENT_MODE *pCurrentMode)
{
    UINT resid, format, size;
    VioGpuObj *obj;
    PAGED_CODE();
    DbgPrint(TRACE_LEVEL_INFORMATION,
             ("---> %s - %d: (%d x %d)\n", __FUNCTION__, m_Id, pModeInfo->VisScreenWidth, pModeInfo->VisScreenHeight));
    ASSERT(m_pFrameBuf == NULL);
    size = pModeInfo->ScreenStride * pModeInfo->VisScreenHeight;
    format = ColorFormat(pCurrentMode->DispInfo.ColorFormat);
    if (format == 0)
    {
        return FALSE;
    }
    DbgPrint(TRACE_LEVEL_INFORMATION,
             ("---> %s - (%d -> %d)\n", __FUNCTION__, pCurrentMode->DispInfo.ColorFormat, format));
    m_PublishedScanoutResourceId = 0;
    RecordActiveScanout(0, 0, 0);
    m_FrameBufWidth = 0;
    m_FrameBufHeight = 0;
    resid = m_Idr.GetId();
    if (!m_CtrlQueue.CreateResource(resid, format, pModeInfo->VisScreenWidth, pModeInfo->VisScreenHeight))
    {
        m_Idr.PutId(resid);
        DbgPrint(TRACE_LEVEL_FATAL, ("<--- %s Failed to queue resource creation\n", __FUNCTION__));
        return FALSE;
    }
    obj = new (NonPagedPoolNx) VioGpuObj();
    if (!obj->Init(size, &m_FrameSegment))
    {
        DbgPrint(TRACE_LEVEL_FATAL, ("<--- %s Failed to init obj size = %d\n", __FUNCTION__, size));
        m_CtrlQueue.DestroyResource(resid);
        m_Idr.PutId(resid);
        delete obj;
        return FALSE;
    }

    if (!GpuObjectAttach(resid, obj))
    {
        DbgPrint(TRACE_LEVEL_FATAL, ("<--- %s Failed to attach gpu object\n", __FUNCTION__));
        m_CtrlQueue.DestroyResource(resid);
        m_Idr.PutId(resid);
        delete obj;
        return FALSE;
    }
#if (DXGKDDI_INTERFACE_VERSION >= DXGKDDI_INTERFACE_VERSION_WDDM2_3)
    // A ten-bit fallback primary is real PQ storage too. Tag it before the
    // first binding/flush; an untagged import must never fall back to RGBA8.
    UINT fallbackFormat = 0;
    UINT fallbackEncoding = 0;
    if (VioGpuSourceColorTag(pCurrentMode->DispInfo.ColorFormat, &fallbackFormat, &fallbackEncoding))
    {
        VIOGPU_DISPLAY_COLOR_RESPONSE caps = {};
        VIOGPU_SET_RESOURCE_COLOR color = {};
        color.resource_id = resid;
        color.format = fallbackFormat;
        color.encoding = fallbackEncoding;
        const BOOLEAN available = m_pVioGpuDod->QueryDisplayColor(&caps) &&
                                  (caps.usable_hdr_types & VIOGPU_DISPLAY_COLOR_PQ) != 0;
        color.generation = caps.generation;
        if (!available || m_CtrlQueue.SetResourceColor(&color) != VioGpuHostContextConfirmed)
        {
            m_CtrlQueue.DetachBacking(resid);
            m_CtrlQueue.DestroyResource(resid);
            m_Idr.PutId(resid);
            delete obj;
            return FALSE;
        }
    }
#endif
    RecordActiveScanout(resid, pModeInfo->VisScreenWidth, pModeInfo->VisScreenHeight);
    if (!m_CtrlQueue.SetScanout(0, resid, pModeInfo->VisScreenWidth, pModeInfo->VisScreenHeight, 0, 0) ||
        !m_CtrlQueue.TransferToHost2D(resid, 0, pModeInfo->VisScreenWidth, pModeInfo->VisScreenHeight, 0, 0) ||
        !m_CtrlQueue.ResFlush(resid, pModeInfo->VisScreenWidth, pModeInfo->VisScreenHeight, 0, 0))
    {
        m_CtrlQueue.DetachBacking(resid);
        m_CtrlQueue.DestroyResource(resid);
        m_Idr.PutId(resid);
        delete obj;
        DbgPrint(TRACE_LEVEL_FATAL, ("<--- %s Failed to queue initial scanout\n", __FUNCTION__));
        return FALSE;
    }
    m_pFrameBuf = obj;
    pCurrentMode->FrameBuffer = obj->GetVirtualAddress();
    pCurrentMode->Flags.FrameBufferIsActive = TRUE;
    DbgPrint(TRACE_LEVEL_VERBOSE, ("<--- %s\n", __FUNCTION__));

    m_FrameBufWidth = pModeInfo->VisScreenWidth;
    m_FrameBufHeight = pModeInfo->VisScreenHeight;

    return TRUE;
}

BOOLEAN VioGpuAdapter::CreateCursor(_In_ CONST DXGKARG_SETPOINTERSHAPE *pSetPointerShape,
                                    _In_ CONST CURRENT_MODE *pCurrentMode)
{
    UINT resid, format, size;
    VioGpuObj *obj;
    BOOLEAN status = TRUE;
    PAGED_CODE();
    DbgPrint(TRACE_LEVEL_INFORMATION,
             ("---> %s - %d: (%d x %d - %d) (%d + %d)\n",
              __FUNCTION__,
              m_Id,
              pSetPointerShape->Width,
              pSetPointerShape->Height,
              pSetPointerShape->Pitch,
              pSetPointerShape->XHot,
              pSetPointerShape->YHot));

    size = POINTER_SIZE * POINTER_SIZE * 4;
    format = ColorFormat(D3DDDIFMT_A8R8G8B8);
    DbgPrint(TRACE_LEVEL_INFORMATION,
             ("---> %s - (%x -> %x)\n", __FUNCTION__, pCurrentMode->DispInfo.ColorFormat, format));
    resid = (UINT)m_Idr.GetId();
    if (!m_CtrlQueue.CreateResource(resid, format, POINTER_SIZE, POINTER_SIZE))
    {
        m_Idr.PutId(resid);
        DbgPrint(TRACE_LEVEL_FATAL, ("<--- %s Failed to queue resource creation\n", __FUNCTION__));
        return FALSE;
    }
    obj = new (NonPagedPoolNx) VioGpuObj();
    if (!obj->Init(size, &m_CursorSegment))
    {
        DbgPrint(TRACE_LEVEL_FATAL, ("<--- %s Failed to init obj size = %d\n", __FUNCTION__, size));
        status = FALSE;
    }
    else if (!GpuObjectAttach(resid, obj))
    {
        DbgPrint(TRACE_LEVEL_FATAL, ("<--- %s Failed to attach gpu object\n", __FUNCTION__));
        status = FALSE;
    }
    if (status)
    {
        m_pCursorBuf = obj;
    }
    else
    {
        VioGpuDbgBreak();
        m_CtrlQueue.DestroyResource(resid);
        m_Idr.PutId(resid);
        delete obj;
    }
    return status;
}

BOOLEAN VioGpuAdapter::UpdateCursor(_In_ CONST DXGKARG_SETPOINTERSHAPE *pSetPointerShape,
                                    _In_ CONST CURRENT_MODE *pCurrentMode)
{
    PAGED_CODE();

    if (pSetPointerShape == NULL || pCurrentMode == NULL || pSetPointerShape->pPixels == NULL ||
        pSetPointerShape->Width == 0 || pSetPointerShape->Height == 0 || pSetPointerShape->Width > POINTER_SIZE ||
        pSetPointerShape->Height > POINTER_SIZE)
    {
        return FALSE;
    }

    const UINT maskPitch = (pSetPointerShape->Width + 7U) / 8U;
    if (pSetPointerShape->Flags.Monochrome)
    {
        if (pSetPointerShape->Pitch < maskPitch ||
            static_cast<SIZE_T>(pSetPointerShape->Pitch) > (MAXULONG_PTR / 2U) / pSetPointerShape->Height)
        {
            return FALSE;
        }
    }
    else if (!pSetPointerShape->Flags.Color || pSetPointerShape->Pitch < pSetPointerShape->Width * 4U)
    {
        return FALSE;
    }

    RECT Rect;
    Rect.left = 0;
    Rect.top = 0;
    Rect.right = Rect.left + pSetPointerShape->Width;
    Rect.bottom = Rect.top + pSetPointerShape->Height;

    if ((m_pCursorBuf == NULL) && !CreateCursor(pSetPointerShape, pCurrentMode))
    {
        VioGpuDbgBreak();
        DbgPrint(TRACE_LEVEL_ERROR, ("<--- %s Cannot create cursor\n", __FUNCTION__));
        return FALSE;
    }

    BLT_INFO DstBltInfo;
    DstBltInfo.pBits = m_pCursorBuf->GetVirtualAddress();
    DstBltInfo.Pitch = POINTER_SIZE * 4;
    DstBltInfo.BitsPerPel = BPPFromPixelFormat(D3DDDIFMT_A8R8G8B8);
    DstBltInfo.Offset.x = 0;
    DstBltInfo.Offset.y = 0;
    DstBltInfo.Rotation = D3DKMDT_VPPR_IDENTITY;
    DstBltInfo.Width = POINTER_SIZE;
    DstBltInfo.Height = POINTER_SIZE;

    if (pSetPointerShape->Flags.Monochrome)
    {
        RtlZeroMemory(m_pCursorBuf->GetVirtualAddress(), POINTER_SIZE * POINTER_SIZE * sizeof(ULONG));
        const BYTE *andMask = static_cast<const BYTE *>(pSetPointerShape->pPixels);
        const BYTE *xorMask = andMask + static_cast<SIZE_T>(pSetPointerShape->Pitch) * pSetPointerShape->Height;
        ULONG *destination = static_cast<ULONG *>(m_pCursorBuf->GetVirtualAddress());
        for (UINT y = 0; y < pSetPointerShape->Height; ++y)
        {
            const BYTE *andRow = andMask + static_cast<SIZE_T>(y) * pSetPointerShape->Pitch;
            const BYTE *xorRow = xorMask + static_cast<SIZE_T>(y) * pSetPointerShape->Pitch;
            for (UINT x = 0; x < pSetPointerShape->Width; ++x)
            {
                const BYTE andBit = (andRow[x >> 3] >> (7U - (x & 7U))) & 1U;
                const BYTE xorBit = (xorRow[x >> 3] >> (7U - (x & 7U))) & 1U;
                destination[y * POINTER_SIZE + x] = andBit == 0 ? (xorBit != 0 ? 0xFFFFFFFFU : 0xFF000000U) : 0U;
            }
        }
    }
    else
    {
        BLT_INFO SrcBltInfo;
        SrcBltInfo.pBits = (PVOID)pSetPointerShape->pPixels;
        SrcBltInfo.Pitch = pSetPointerShape->Pitch;
        SrcBltInfo.BitsPerPel = BPPFromPixelFormat(D3DDDIFMT_A8R8G8B8);
        SrcBltInfo.Offset.x = 0;
        SrcBltInfo.Offset.y = 0;
        SrcBltInfo.Rotation = pCurrentMode->Rotation;
#if defined(VIOGPU_NATIVE_CONTEXT)
        /* The separate Host cursor plane remains in logical desktop space.
         * Its raw shape/hotspot must not inherit physical primary rotation. */
        if (m_pVioGpuDod->NativeScanoutDiagnosticEnabled()) SrcBltInfo.Rotation = D3DKMDT_VPPR_IDENTITY;
#endif
        SrcBltInfo.Width = pSetPointerShape->Width;
        SrcBltInfo.Height = pSetPointerShape->Height;

        BltBits(&DstBltInfo, &SrcBltInfo, &Rect);
    }

    /* The image travels on the control queue and UPDATE_CURSOR on the cursor
     * queue, which the host services independently. With a queued transfer the
     * host flushed the cursor before the new pixels arrived, so the plane always
     * showed the previous shape -- and kept a busy ring after the arrow came
     * back. Wait for the transfer before the caller sends UPDATE_CURSOR. */
    if (m_CtrlQueue.TransferToHost2DSynchronous(m_pCursorBuf->GetId(),
                                                0,
                                                pSetPointerShape->Width,
                                                pSetPointerShape->Height,
                                                0,
                                                0) != VioGpuHostContextConfirmed)
    {
        DbgPrint(TRACE_LEVEL_ERROR, ("<--- %s cursor transfer failed\n", __FUNCTION__));
        return FALSE;
    }

    DbgPrint(TRACE_LEVEL_VERBOSE, ("<--- %s\n", __FUNCTION__));
    return TRUE;
}

void VioGpuAdapter::DestroyCursor()
{
    PAGED_CODE();
    DbgPrint(TRACE_LEVEL_VERBOSE, ("---> %s\n", __FUNCTION__));
    if (m_pCursorBuf != NULL)
    {
        UINT id = (UINT)m_pCursorBuf->GetId();
        if (m_CtrlQueue.IsSynchronousRequestsHealthy())
        {
            m_CtrlQueue.DetachBacking(id);
            m_CtrlQueue.DestroyResource(id);
        }
        delete m_pCursorBuf;
        m_pCursorBuf = NULL;
        m_CursorPositionSent = FALSE;
        m_CursorHidden = FALSE;
        m_Idr.PutId(id);
    }
    DbgPrint(TRACE_LEVEL_VERBOSE, ("<--- %s\n", __FUNCTION__));
}

BOOLEAN VioGpuAdapter::GpuObjectAttach(UINT res_id, VioGpuObj *obj)
{
    PAGED_CODE();
    DbgPrint(TRACE_LEVEL_VERBOSE, ("---> %s\n", __FUNCTION__));
    PGPU_MEM_ENTRY ents = NULL;
    PSCATTER_GATHER_LIST sgl = NULL;
    UINT size = 0;
    if (obj == NULL)
    {
        DbgPrint(TRACE_LEVEL_ERROR, ("<--- %s object is null\n", __FUNCTION__));
        return FALSE;
    }
    sgl = obj->GetSGList();
    if (sgl == NULL || sgl->NumberOfElements == 0)
    {
        DbgPrint(TRACE_LEVEL_ERROR, ("<--- %s scatter-gather list is empty\n", __FUNCTION__));
        return FALSE;
    }
    size = sizeof(GPU_MEM_ENTRY) * sgl->NumberOfElements;
    ents = reinterpret_cast<PGPU_MEM_ENTRY>(m_GpuBuf.AllocateMemory(size));

    if (!ents)
    {
        DbgPrint(TRACE_LEVEL_FATAL,
                 ("<--- %s cannot allocate memory %x bytes numberofentries = %d\n",
                  __FUNCTION__,
                  size,
                  sgl->NumberOfElements));
        return FALSE;
    }
    RtlZeroMemory(ents, size);

    for (UINT i = 0; i < sgl->NumberOfElements; i++)
    {
        ents[i].addr = sgl->Elements[i].Address.QuadPart;
        ents[i].length = sgl->Elements[i].Length;
        ents[i].padding = 0;
    }

    if (!m_CtrlQueue.AttachBacking(res_id, ents, sgl->NumberOfElements))
    {
        m_GpuBuf.FreeMemory(ents);
        DbgPrint(TRACE_LEVEL_ERROR, ("<--- %s queue failed\n", __FUNCTION__));
        return FALSE;
    }
    obj->SetId(res_id);
    DbgPrint(TRACE_LEVEL_VERBOSE, ("<--- %s\n", __FUNCTION__));
    return TRUE;
}
PAGED_CODE_SEG_END

PDXGKRNL_INTERFACE VioGpuAdapter::GetDxgkInterface()
{
    return m_pVioGpuDod->GetDxgkInterface();
}
