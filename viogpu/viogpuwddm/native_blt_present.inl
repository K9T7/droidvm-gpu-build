/* Included after the native share registry/binding definitions. These helpers
 * operate on the actual Present transaction and host-authenticated identities.
 * The wire never carries a guest pointer or an inferred AHB handle. */
static BOOLEAN BuildNativeBltEndpoint(const VIOGPU_WDDM_ALLOCATION *allocation,
    const VIOGPU_NATIVE_BLT_IDENTITY *identity, VIOGPU_NATIVE_BLT_ENDPOINT *endpoint)
{
    if (allocation == NULL || identity == NULL || endpoint == NULL) return FALSE;
    *endpoint = {};
    if (identity->ResourceId != allocation->ResourceId || identity->Incarnation == 0 ||
        identity->HostResetGeneration == 0 || identity->Kind != (allocation->HostSurface ? 2U : 1U) ||
        (identity->BufferId != 0) != (allocation->HostSurface != FALSE)) return FALSE;
    UINT fourcc = 0;
    if (allocation->Format == D3DDDIFMT_A8R8G8B8)
        fourcc = 0x34325241U;
    else if (allocation->Format == D3DDDIFMT_X8R8G8B8)
        fourcc = 0x34325258U; // Match the actual CREATE_2D XRGB identity.
    else if (allocation->Format == D3DDDIFMT_A8B8G8R8)
        fourcc = 0x34324241U;
    else return FALSE;
    endpoint->ResourceId = allocation->ResourceId;
    endpoint->Width = allocation->Width;
    endpoint->Height = allocation->Height;
    endpoint->Stride = allocation->Pitch;
    endpoint->Fourcc = fourcc;
    endpoint->Incarnation = identity->Incarnation;
    endpoint->Size = allocation->BackingSize;
    endpoint->BufferId = identity->BufferId;
    return VioGpuNativeBltEndpointValid(*endpoint);
}

static BOOLEAN BuildNativeBltPresentCommand(const VIOGPU_WDDM_PRESENT_TRANSACTION *transaction,
    const VIOGPU_NATIVE_BLT_IDENTITY *identities, ULONGLONG cookie,
    VIOGPU_NATIVE_BLT_COMMAND *command, VIOGPU_NATIVE_BLT_REGION *regions)
{
    if (transaction == NULL || identities == NULL || command == NULL || regions == NULL || cookie == 0 ||
        transaction->Source == transaction->Destination || transaction->RectCount == 0 ||
        transaction->RectCount > VIOGPU_NATIVE_BLT_MAX_REGIONS || transaction->DestinationSubRects == NULL)
        return FALSE;
    *command = {};
    VIOGPU_NATIVE_BLT_COMMAND candidate = {};
    if (!BuildNativeBltEndpoint(transaction->Source, &identities[0], &candidate.Source) ||
        !BuildNativeBltEndpoint(transaction->Destination, &identities[1], &candidate.Destination) ||
        identities[0].HostResetGeneration != identities[1].HostResetGeneration ||
        /* A raw GPU copy cannot synthesize X8's implicit alpha. */
        (transaction->Source->Format == D3DDDIFMT_X8R8G8B8 &&
         transaction->Destination->Format != D3DDDIFMT_X8R8G8B8)) return FALSE;
    const auto &s = transaction->SourceRect;
    const auto &d = transaction->DestinationRect;
    if (s.left < 0 || s.top < 0 || d.left < 0 || d.top < 0 || s.right <= s.left || s.bottom <= s.top ||
        d.right <= d.left || d.bottom <= d.top || static_cast<UINT>(s.right) > candidate.Source.Width ||
        static_cast<UINT>(s.bottom) > candidate.Source.Height || static_cast<UINT>(d.right) > candidate.Destination.Width ||
        static_cast<UINT>(d.bottom) > candidate.Destination.Height || s.right - s.left != d.right - d.left ||
        s.bottom - s.top != d.bottom - d.top) return FALSE;
    for (UINT i = 0; i < transaction->RectCount; ++i)
    {
        const auto &r = transaction->DestinationSubRects[i];
        if (r.left < d.left || r.top < d.top || r.right > d.right || r.bottom > d.bottom ||
            r.right <= r.left || r.bottom <= r.top) return FALSE;
        regions[i] = {static_cast<UINT>(s.left + r.left - d.left), static_cast<UINT>(s.top + r.top - d.top),
                      static_cast<UINT>(r.left), static_cast<UINT>(r.top),
                      static_cast<UINT>(r.right - r.left), static_cast<UINT>(r.bottom - r.top)};
    }
    candidate.Header.Type = VIOGPU_NATIVE_BLT_COPY_COMMAND;
    candidate.Cookie = cookie;
    candidate.HostResetGeneration = identities[0].HostResetGeneration;
    candidate.Flags = !transaction->CopyOnly && IsQualifiedScanoutPrimaryAllocation(transaction->Destination)
        ? VIOGPU_NATIVE_BLT_PUBLISH : VIOGPU_NATIVE_BLT_COPY_ONLY;
    candidate.RegionCount = transaction->RectCount;
    VIOGPU_NATIVE_BLT_TRANSFER_BYTES bytes = {};
    if (!VioGpuNativeBltValidateCommand(&candidate, regions, &bytes)) return FALSE;
    *command = candidate;
    return TRUE;
}

/* Caller holds g_VioGpuNativeAccessLock. A Vulkan FOREIGN acquire changes
 * ownership even when reading the source, so both native endpoints require
 * Writer, never a shared read lease. No partial acquisition can escape. */
__declspec(code_seg(".text"))
static NTSTATUS TryAcquireNativeBltLeasesLocked(VIOGPU_WDDM_NATIVE_SHARE_ENTRY *source,
                                               VIOGPU_WDDM_NATIVE_SHARE_ENTRY *destination)
{
    if ((source == NULL && destination == NULL) || source == destination)
        return STATUS_INVALID_PARAMETER;
    VIOGPU_WDDM_NATIVE_SHARE_ENTRY *shares[2] = {source, destination};
    for (UINT i = 0; i < 2; ++i)
    {
        auto share = shares[i];
        if (share != NULL && (share->Access.Poisoned || !share->SurfaceResident || share->PagingDirection != 0))
            return STATUS_DEVICE_NOT_READY;
    }
    for (UINT i = 0; i < 2; ++i)
    {
        auto share = shares[i];
        if (share != NULL && (share->PendingSurfaceUsers != 0 || share->PendingSurfaceWriters != 0 ||
            share->Access.WaitPending ||
            !VioGpuNativeAhbCanAccess(&share->Access, VIOGPU_WDDM_REFERENCE_WRITE))) return STATUS_PENDING;
    }
    for (UINT i = 0; i < 2; ++i)
    {
        auto share = shares[i];
        if (share != NULL)
        {
            share->Access.Writer = true;
            KeClearEvent(&share->ProducersIdle);
        }
    }
    return STATUS_SUCCESS;
}

/* A failed/short/uncertain completion must poison both endpoints before a
 * writer is woken. Confirmed pre-mutation refusal leaves healthy leases usable. */
__declspec(code_seg(".text"))
static VOID ReleaseNativeBltLeasesLocked(VioGpuDod *adapter, VIOGPU_WDDM_NATIVE_SHARE_ENTRY *source,
    VIOGPU_WDDM_NATIVE_SHARE_ENTRY *destination, BOOLEAN uncertain)
{
    VIOGPU_WDDM_NATIVE_SHARE_ENTRY *shares[2] = {source, destination};
    for (UINT i = 0; i < 2; ++i)
    {
        auto share = shares[i];
        if (share != NULL)
        {
            if (uncertain) share->Access.Poisoned = true;
            share->Access.Writer = false;
            KeSetEvent(&share->ProducersIdle, IO_NO_INCREMENT, FALSE);
            SignalNativeAccessChangedLocked(share);
            if (share->RefreshRequested) share->Adapter->RequestNativeAhbRefreshWork();
        }
    }
    WakeNativeImportWaitersLocked(adapter);
}

/* Caller owns both allocation lifecycles and both native Writer leases. The
 * region storage is nonpaged packet-owned memory, not a 6 KiB kernel stack
 * array. This routine never waits for a producer or Android reader. */
static NTSTATUS SubmitNativeBltCopy(VIOGPU_WDDM_PRESENT_TRANSACTION *transaction,
    ULONGLONG localReset, ULONGLONG cookie, VIOGPU_NATIVE_BLT_REGION *regions,
    DWORD *failureDetail, BOOLEAN *uncertain)
{
    if (failureDetail == NULL || uncertain == NULL) return STATUS_INVALID_PARAMETER;
    *failureDetail = 0;
    *uncertain = FALSE;
    if (transaction == NULL || transaction->Adapter == NULL || transaction->Source == NULL ||
        transaction->Destination == NULL || localReset == 0 || cookie == 0 || regions == NULL ||
        transaction->Source->Resource2DResetGeneration != localReset ||
        transaction->Destination->Resource2DResetGeneration != localReset)
        return STATUS_DEVICE_NOT_READY;
    if (InterlockedCompareExchange(&transaction->CancelRequested, 0, 0) != 0) return STATUS_CANCELLED;
    VIOGPU_NATIVE_BLT_IDENTITY identities[2] = {};
    const UINT resources[2] = {transaction->Source->ResourceId, transaction->Destination->ResourceId};
    for (UINT i = 0; i < 2; ++i)
    {
        const auto result = transaction->Adapter->QueryNativeBlt(resources[i], localReset, cookie, &identities[i]);
        if (result != VioGpuHostContextConfirmed)
        {
            *failureDetail = ((i + 1U) << 8) | static_cast<DWORD>(result);
            *uncertain = result == VioGpuHostContextUnknown;
            return STATUS_DEVICE_NOT_READY;
        }
    }
    VIOGPU_NATIVE_BLT_COMMAND command = {};
    if (!BuildNativeBltPresentCommand(transaction, identities, cookie, &command, regions))
    {
        *failureDetail = 3U << 8;
        return STATUS_INVALID_PARAMETER;
    }
    if (InterlockedCompareExchange(&transaction->CancelRequested, 0, 0) != 0) return STATUS_CANCELLED;
    VIOGPU_NATIVE_BLT_RESPONSE completed = {};
    UINT rejection = 0;
    const auto result = transaction->Adapter->CopyNativeBlt(&command, regions, localReset, &completed, &rejection);
    *failureDetail = (4U << 8) | static_cast<DWORD>(result);
    *uncertain = result == VioGpuHostContextUnknown;
    if (result != VioGpuHostContextConfirmed)
        return result == VioGpuHostContextRejected && rejection == 0x1201U
            ? STATUS_INSUFFICIENT_RESOURCES : STATUS_DEVICE_NOT_READY;
    // The adapter latched PUBLISH inside the same reset-checked rundown.
    *failureDetail = 0;
    return InterlockedCompareExchange(&transaction->CancelRequested, 0, 0) == 0 ? STATUS_SUCCESS : STATUS_CANCELLED;
}

static BOOLEAN NativeBltAllocationReady(const VIOGPU_WDDM_ALLOCATION *allocation,
                                        VioGpuDod *adapter, ULONGLONG placement)
{
    if (allocation == NULL || allocation->Signature != VIOGPU_WDDM_ALLOCATION_SIGNATURE ||
        allocation->Adapter != adapter || allocation->Destroying || !IsStandardPresentSurface(allocation) ||
        allocation->HostState != VioGpuWddmAllocationHostNone || allocation->BlobId != 0 ||
        allocation->NativeContext != NULL || allocation->ContextId != 0 || allocation->ContextGeneration != 0 ||
        allocation->ContextResetGeneration != 0 || allocation->ResourceId == 0 ||
        allocation->ResourceId >= VIOGPU_NATIVE_RESOURCE_ID_START || allocation->Resource2DResetGeneration == 0 ||
        !allocation->PlacementValid || allocation->PlacementOffset != placement || !allocation->BackingSize ||
        !HasResidentAllocationBacking(allocation)) return FALSE;
    // The host grants ordinary transfer authority only to classic CREATE_2D
    // plus SG backing, never to native-context or guest-blob resources.
    return allocation->HostSurface ? VioGpuResourceNativeAhb(allocation->Resource2DState)
        : allocation->Resource2DState == VioGpu2DResourceBackingAttached;
}

/* Caller holds allocation lifecycle and the registry. AsyncReferences pins
 * the exact share after the registry is released for the host round trip. */
static BOOLEAN PinNativeBltShareLocked(VioGpuDod *adapter, VIOGPU_WDDM_ALLOCATION *allocation,
                                       BOOLEAN publish, VIOGPU_WDDM_NATIVE_SHARE_ENTRY **pinned)
{
    *pinned = NULL;
    if (!allocation->HostSurface) return TRUE;
    auto share = FindNativeShareByKeyLocked(adapter, allocation->ShareKey);
    const UINT fourcc = allocation->Format == D3DDDIFMT_A8B8G8R8 ? 0x34324241U :
        allocation->Format == D3DDDIFMT_A8R8G8B8 || allocation->Format == D3DDDIFMT_X8R8G8B8 ? 0x34325241U : 0;
    if (share == NULL || share->Adapter != adapter || !share->HostSurface ||
        share->ResourceId != allocation->ResourceId || share->SurfaceResetGeneration != allocation->Resource2DResetGeneration ||
        share->AllocationReferences == 0 || share->SurfaceAllocation != allocation ||
        share->Size != allocation->BackingSize || share->Surface.Width != allocation->Width ||
        share->Surface.Height != allocation->Height || share->Surface.Stride != allocation->Pitch ||
        fourcc == 0 || share->Surface.Fourcc != fourcc ||
        share->ScanoutBinding.ResourceId != allocation->ScanoutBinding.ResourceId ||
        (share->ScanoutBinding.ResourceId != 0 &&
         (!VioGpuScanoutBindingMatches(&allocation->ScanoutBinding, &share->ScanoutBinding.Geometry,
              share->ResourceId, share->Key, share->SurfaceResetGeneration, allocation->Width, allocation->Height) ||
          allocation->ScanoutBinding.EndpointGeneration != share->ScanoutBinding.EndpointGeneration ||
          allocation->ScanoutBinding.ProfileGeneration != share->ScanoutBinding.ProfileGeneration)) ||
        (publish && !EnsureNativeHostSurfaceBinding(share))) return FALSE;
    InterlockedIncrement(&share->AsyncReferences);
    *pinned = share;
    return TRUE;
}

/* The scheduled idle path never waits for a producer or a display reader.
 * The UMD completes its own native access before Present. Other users still
 * cause explicit failure; there is no claim of automatic runtime retry. */
__declspec(code_seg(".text"))
static NTSTATUS ExecuteNativeBltPresent(VIOGPU_WDDM_PRESENT_TRANSACTION *transaction,
    VIOGPU_WDDM_PRESENT_EXECUTION_STAGE *failureStage, DWORD *failureDetail,
    VIOGPU_NATIVE_PRESENT_EXECUTION_DIAGNOSTIC *executionDiagnostic)
{
    PAGED_CODE();
    if (transaction == NULL || transaction->Adapter == NULL || transaction->Source == NULL ||
        transaction->Destination == NULL || failureStage == NULL || failureDetail == NULL ||
        executionDiagnostic == NULL) return STATUS_INVALID_PARAMETER;
    *failureStage = VioGpuWddmPresentExecuteHostSurfaceProtocol;
    *failureDetail = 0;
    auto adapter = transaction->Adapter;
    auto source = transaction->Source;
    auto destination = transaction->Destination;
    BOOLEAN sourceLocked = FALSE, destinationLocked = FALSE, flipHeld = FALSE, registryHeld = FALSE;
    BOOLEAN leasesHeld = FALSE, uncertain = FALSE;
    VIOGPU_WDDM_NATIVE_SHARE_ENTRY *sourceShare = NULL, *destinationShare = NULL;
    VIOGPU_NATIVE_BLT_REGION *regions = NULL;
    NTSTATUS status = STATUS_DEVICE_NOT_READY;
    const BOOLEAN publish = !transaction->CopyOnly && IsQualifiedScanoutPrimaryAllocation(destination);
    do
    {
        *failureDetail = 1U << 16;
        if (!adapter->SupportsNativeBlt()) { status = STATUS_NOT_SUPPORTED; break; }
        if (source == destination || (!source->HostSurface && !destination->HostSurface) ||
            transaction->FenceId == 0 || transaction->RectCount == 0 ||
            transaction->RectCount > VIOGPU_NATIVE_BLT_MAX_REGIONS) { status = STATUS_INVALID_PARAMETER; break; }
        if (InterlockedCompareExchange(&transaction->CancelRequested, 0, 0) != 0)
        { status = STATUS_CANCELLED; break; }
        regions = new (NonPagedPoolNx) VIOGPU_NATIVE_BLT_REGION[transaction->RectCount];
        if (regions == NULL) { status = STATUS_INSUFFICIENT_RESOURCES; break; }
        *failureDetail = 2U << 16;
        if (publish)
        {
            // A mode-bind can own FlipApply while waiting for a producer on
            // this dispatcher. Waiting here would stop that producer forever.
            if (!adapter->TryAcquireFlipApply()) break;
            flipHeld = TRUE;
            if (!adapter->IsActiveScanoutResource(destination->ResourceId)) break;
        }
        *failureDetail = 3U << 16;
        status = AcquirePresentAllocationLifecycles(source, destination, &sourceLocked, &destinationLocked);
        if (status != STATUS_SUCCESS) break;
        status = STATUS_DEVICE_NOT_READY;
        *failureDetail = 4U << 16;
        if (!NativeBltAllocationReady(source, adapter, transaction->SourcePlacementOffset) ||
            !NativeBltAllocationReady(destination, adapter, transaction->DestinationPlacementOffset) ||
            !HasGdiPresentIdentity(source, transaction->Context, adapter) ||
            source->ResourceId == destination->ResourceId ||
            source->Resource2DResetGeneration != destination->Resource2DResetGeneration ||
            destination->Resource2DResetGeneration != transaction->DestinationResetGeneration ||
            !ValidatePresentGeometry(source, destination, &transaction->SourceRect, &transaction->DestinationRect,
                                     transaction->DestinationSubRects, transaction->RectCount)) break;
        *failureDetail = 5U << 16;
        if (!AcquireNativeShareRegistry(FALSE)) break;
        registryHeld = TRUE;
        if (!PinNativeBltShareLocked(adapter, source, FALSE, &sourceShare) ||
            !PinNativeBltShareLocked(adapter, destination, publish, &destinationShare)) break;
        *failureDetail = 6U << 16;
        KIRQL irql;
        KeAcquireSpinLock(&g_VioGpuNativeAccessLock, &irql);
        const auto admitted = TryAcquireNativeBltLeasesLocked(sourceShare, destinationShare);
        leasesHeld = admitted == STATUS_SUCCESS;
        KeReleaseSpinLock(&g_VioGpuNativeAccessLock, irql);
        if (!leasesHeld) break; // STATUS_PENDING must never reach NT_SUCCESS at the worker.
        ReleaseNativeShareRegistry();
        registryHeld = FALSE;
        status = SubmitNativeBltCopy(transaction, destination->Resource2DResetGeneration,
            static_cast<ULONGLONG>(transaction->FenceId), regions, failureDetail, &uncertain);
    } while (FALSE);
    if (registryHeld) ReleaseNativeShareRegistry();
    if (leasesHeld)
    {
        KIRQL irql;
        KeAcquireSpinLock(&g_VioGpuNativeAccessLock, &irql);
        ReleaseNativeBltLeasesLocked(adapter, sourceShare, destinationShare, uncertain);
        KeReleaseSpinLock(&g_VioGpuNativeAccessLock, irql);
        if (uncertain)
        {
            if (!source->HostSurface) source->Resource2DState = VioGpu2DResourceUnknown;
            if (!destination->HostSurface) destination->Resource2DState = VioGpu2DResourceUnknown;
        }
    }
    if (sourceShare != NULL) InterlockedDecrement(&sourceShare->AsyncReferences);
    if (destinationShare != NULL) InterlockedDecrement(&destinationShare->AsyncReferences);
    if (status == STATUS_SUCCESS) { *failureStage = VioGpuWddmPresentExecuteComplete; *failureDetail = 0; }
    else if (status >= 0) status = STATUS_DEVICE_NOT_READY;
    if (sourceLocked && destinationLocked)
        BuildPresentExecutionDiagnostic(transaction, *failureStage, status, *failureDetail, executionDiagnostic);
    else
        InitializePresentExecutionDiagnostic(transaction, *failureStage, status, *failureDetail, executionDiagnostic);
    if (destinationLocked) KeReleaseMutex(&destination->LifecycleMutex, FALSE);
    if (sourceLocked) KeReleaseMutex(&source->LifecycleMutex, FALSE);
    if (flipHeld) adapter->ReleaseFlipApply();
    delete[] regions;
    return status;
}

/* The initial mode binding owns a snapshot before any direct AHB PRESENT.
 * Caller owns FlipApply. A previously held direct front is explicitly busy:
 * no foreign-ownership acquire is attempted on an Android reader. */
static NTSTATUS PublishResidentNativeBltScanout(VioGpuDod *adapter,
    VIOGPU_WDDM_ALLOCATION *allocation, ULONGLONG expectedPlacement)
{
    PAGED_CODE();
    if (!adapter->SupportsNativeBlt() || adapter->IsHardwareResetRequested()) return STATUS_DEVICE_NOT_READY;
    NTSTATUS status = AcquireAllocationLifecycle(allocation);
    if (status != STATUS_SUCCESS) return status < 0 ? status : STATUS_DEVICE_NOT_READY;
    VIOGPU_WDDM_NATIVE_SHARE_ENTRY *share = NULL;
    BOOLEAN registryHeld = FALSE, leaseHeld = FALSE, uncertain = FALSE;
    do
    {
        status = STATUS_DEVICE_NOT_READY;
        if (!allocation->HostSurface || !IsQualifiedScanoutPrimaryAllocation(allocation) ||
            !EnsureStandard2DAllocationBacking(allocation) ||
            !NativeBltAllocationReady(allocation, adapter, expectedPlacement)) break;
        if (!AcquireNativeShareRegistry(FALSE)) break;
        registryHeld = TRUE;
        if (!PinNativeBltShareLocked(adapter, allocation, TRUE, &share)) break;
        KIRQL irql;
        KeAcquireSpinLock(&g_VioGpuNativeAccessLock, &irql);
        leaseHeld = TryAcquireNativeBltLeasesLocked(NULL, share) == STATUS_SUCCESS;
        KeReleaseSpinLock(&g_VioGpuNativeAccessLock, irql);
        if (!leaseHeld) break;
        ReleaseNativeShareRegistry();
        registryHeld = FALSE;
        VioGpuDod::NativePublicationScope publication(adapter, TRUE);
        VIOGPU_NATIVE_BLT_IDENTITY identity = {};
        const ULONGLONG localReset = allocation->Resource2DResetGeneration;
        if (adapter->QueryNativeBlt(allocation->ResourceId, localReset, share->Key, &identity) !=
            VioGpuHostContextConfirmed) break;
        VIOGPU_NATIVE_BLT_COMMAND command = {};
        if (!BuildNativeBltEndpoint(allocation, &identity, &command.Destination)) break;
        command.Header.Type = VIOGPU_NATIVE_BLT_COPY_COMMAND;
        command.Cookie = share->Key;
        command.HostResetGeneration = identity.HostResetGeneration;
        command.Flags = VIOGPU_NATIVE_BLT_PUBLISH_ONLY;
        VIOGPU_NATIVE_BLT_TRANSFER_BYTES bytes = {};
        if (!VioGpuNativeBltValidateCommand(&command, NULL, &bytes)) break;
        UINT format = 0, previous = 0;
        if (!VioGpuNativeAhbFourccToVirtioFormat(share->Surface.Fourcc, &format)) break;
        VIOGPU_PRIMARY_SCANOUT_LAYOUT layout = {share->Surface.Width, share->Surface.Height, format,
                                               share->Surface.Stride, static_cast<SIZE_T>(share->Size)};
        const auto bound = adapter->Set2DScanout(0, share->ResourceId, layout.Width, layout.Height,
                                                &previous, &layout, FALSE, TRUE);
        uncertain = bound == VioGpuHostContextUnknown;
        if (bound != VioGpuHostContextConfirmed) break;
        VIOGPU_NATIVE_BLT_RESPONSE completed = {};
        UINT rejection = 0;
        const auto copied = adapter->CopyNativeBlt(&command, NULL, localReset, &completed, &rejection);
        uncertain = copied == VioGpuHostContextUnknown;
        if (copied != VioGpuHostContextConfirmed)
        {
            if (copied == VioGpuHostContextRejected && rejection == 0x1201U)
                status = STATUS_INSUFFICIENT_RESOURCES;
            break;
        }
        if (adapter->IsHardwareResetRequested()) break;
        adapter->SetCrtcVsyncPrimaryAddress(expectedPlacement);
        status = STATUS_SUCCESS;
    } while (FALSE);
    if (registryHeld) ReleaseNativeShareRegistry();
    if (leaseHeld)
    {
        KIRQL irql;
        KeAcquireSpinLock(&g_VioGpuNativeAccessLock, &irql);
        ReleaseNativeBltLeasesLocked(adapter, NULL, share, uncertain);
        KeReleaseSpinLock(&g_VioGpuNativeAccessLock, irql);
    }
    if (share != NULL) InterlockedDecrement(&share->AsyncReferences);
    KeReleaseMutex(&allocation->LifecycleMutex, FALSE);
    return status;
}
