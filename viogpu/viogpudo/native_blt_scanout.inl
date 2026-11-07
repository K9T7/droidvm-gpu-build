/* Owned output identity contains no allocation or hardware pointer. Every
 * field is protected by m_NativeBltScanoutLock. DIRQL reset invalidates it
 * through an atomic epoch, including a publication already returning. */
__declspec(code_seg(".text"))
ULONGLONG VioGpuDod::QueryNativeBltInvalidationEpoch()
{
    return static_cast<ULONGLONG>(InterlockedCompareExchange64(&m_NativeBltInvalidationEpoch, 0, 0));
}

__declspec(code_seg(".text"))
VOID VioGpuDod::InvalidateNativeBltAtAnyIrql()
{
    InterlockedIncrement64(&m_NativeBltInvalidationEpoch);
}

__declspec(code_seg(".text"))
VOID VioGpuDod::ForgetNativeBltScanout(UINT resourceId, ULONGLONG localReset)
{
    KIRQL irql;
    KeAcquireSpinLock(&m_NativeBltScanoutLock, &irql);
    if ((resourceId == 0 || m_NativeBltScanout.Endpoint.ResourceId == resourceId) &&
        (localReset == 0 || m_NativeBltScanout.LocalReset == localReset))
    {
        const ULONGLONG revision = m_NativeBltScanout.Revision + 1;
        RtlZeroMemory(&m_NativeBltScanout, sizeof(m_NativeBltScanout));
        m_NativeBltScanout.Revision = revision;
        InterlockedExchange64(&m_NativeBltRefreshRetryEpoch, 0);
    }
    KeReleaseSpinLock(&m_NativeBltScanoutLock, irql);
}

__declspec(code_seg(".text"))
BOOLEAN VioGpuDod::HasNativeBltRefreshRetry()
{
    const ULONGLONG epoch = QueryNativeBltInvalidationEpoch();
    return !IsHardwareResetRequested() && epoch != 0 && epoch == static_cast<ULONGLONG>(
        InterlockedCompareExchange64(&m_NativeBltRefreshRetryEpoch, 0, 0));
}

__declspec(code_seg(".text"))
LONGLONG VioGpuDod::NativeBltRefreshWait()
{
    if (!HasNativeBltRefreshRetry()) return 0;
    const ULONGLONG due = static_cast<ULONGLONG>(InterlockedCompareExchange64(&m_NativeBltRefreshRetryDue, 0, 0));
    const ULONGLONG now = KeQueryInterruptTime();
    return due <= now ? -1 : -static_cast<LONGLONG>(due - now);
}

BOOLEAN VioGpuDod::RefreshNativeBltScanout(BOOLEAN requested)
{
    PAGED_CODE();
    // Android owns the immutable output, not the guest primary. The short
    // publication lock excludes teardown without waiting for guest producers.
    if (!IsNativeAhbScanoutEnabled()) return FALSE;
    if (!AcquireNativeSubmissionOperation()) return TRUE;
    NativePublicationScope publication(this, TRUE);
    const ULONGLONG epoch = QueryNativeBltInvalidationEpoch();
    VIOGPU_NATIVE_BLT_SCANOUT snapshot = {};
    KIRQL irql;
    KeAcquireSpinLock(&m_NativeBltScanoutLock, &irql);
    const BOOLEAN owned = m_NativeBltScanout.Valid && m_NativeBltScanout.Epoch == epoch &&
        !IsHardwareResetRequested() && m_pHWDevice->NativeBltResetCurrent(m_NativeBltScanout.LocalReset);
    if (owned)
    {
        if (requested) m_NativeBltScanout.RefreshRequested = TRUE;
        snapshot = m_NativeBltScanout;
    }
    else
    {
        m_NativeBltScanout.Valid = FALSE;
        m_NativeBltScanout.RefreshRequested = FALSE;
        ++m_NativeBltScanout.Revision;
        InterlockedExchange64(&m_NativeBltRefreshRetryEpoch, 0);
    }
    KeReleaseSpinLock(&m_NativeBltScanoutLock, irql);
    if (!owned || !snapshot.RefreshRequested)
    {
        ReleaseNativeSubmissionOperation();
        return owned;
    }
    VIOGPU_NATIVE_BLT_COMMAND command = {};
    command.Header.Type = VIOGPU_NATIVE_BLT_COPY_COMMAND;
    command.Cookie = snapshot.Revision;
    command.HostResetGeneration = snapshot.HostReset;
    command.Flags = VIOGPU_NATIVE_BLT_REFRESH_ONLY;
    command.Destination = snapshot.Endpoint;
    VIOGPU_NATIVE_BLT_RESPONSE response = {};
    UINT rejection = 0;
    const auto result = m_pHWDevice->CopyNativeBlt(&command, NULL, snapshot.LocalReset, &response, &rejection);
    BOOLEAN recover = FALSE;
    KeAcquireSpinLock(&m_NativeBltScanoutLock, &irql);
    if (epoch == QueryNativeBltInvalidationEpoch() && m_NativeBltScanout.Valid &&
        m_NativeBltScanout.Epoch == epoch && m_NativeBltScanout.Revision == snapshot.Revision)
    {
        if (result == VioGpuHostContextConfirmed && !IsHardwareResetRequested() &&
            m_pHWDevice->NativeBltResetCurrent(snapshot.LocalReset))
        {
            m_NativeBltScanout.RefreshRequested = FALSE;
            InterlockedExchange64(&m_NativeBltRefreshRetryEpoch, 0);
        }
        else if (result == VioGpuHostContextRejected && rejection == 0x1201U &&
                 !IsHardwareResetRequested() && m_pHWDevice->NativeBltResetCurrent(snapshot.LocalReset))
        {
            // The old consumer has not released its output yet. No mutation
            // occurred. The worker's conditional 16 ms timeout retries this.
            InterlockedExchange64(&m_NativeBltRefreshRetryDue, static_cast<LONG64>(KeQueryInterruptTime() + 16ULL * 1000 * 10));
            InterlockedExchange64(&m_NativeBltRefreshRetryEpoch, static_cast<LONG64>(epoch));
        }
        else
        {
            m_NativeBltScanout.Valid = FALSE;
            m_NativeBltScanout.RefreshRequested = FALSE;
            ++m_NativeBltScanout.Revision;
            InterlockedExchange64(&m_NativeBltRefreshRetryEpoch, 0);
            recover = TRUE;
        }
    }
    KeReleaseSpinLock(&m_NativeBltScanoutLock, irql);
    if (recover) RequestHardwareResetAtAnyIrql();
    ReleaseNativeSubmissionOperation();
    return TRUE;
}
