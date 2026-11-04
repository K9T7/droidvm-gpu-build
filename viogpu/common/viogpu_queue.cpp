/*
 * Copyright (C) 2019-2020 Red Hat, Inc.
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

#include "viogpu_queue.h"
#include "viogpu_native_ahb_format.h"
#include "viogpu_primary_scanout.h"
#include "baseobj.h"
#include "../../VirtIO/osdep.h"

extern "C" UCHAR __ImageBase;
#if !DBG
#include "viogpu_queue.tmh"
#endif

static VioGpuNativeTimingState g_VioGpuNativeTiming = {};
static volatile LONG64 g_VioGpuNativeTimingPacket = 0;
/* Dedicated Release-WPP diagnostic. TRACE_ALL alone never enables it. */
__declspec(code_seg(".text")) bool VioGpuNativeTimingEnabled()
{
#if DBG
    return false;
#else
    return g_VioGpuNativeTiming.Phase != 3 &&
           WPP_LEVEL_FLAGS_ENABLED(TRACE_LEVEL_INFORMATION, TRACE_NATIVE_TIMING) != 0;
#endif
}
struct VioGpuNativeTimingOs
{
    static bool enabled() { return VioGpuNativeTimingEnabled(); }
    static int load(volatile int *p) { return static_cast<int>(InterlockedCompareExchange(reinterpret_cast<volatile LONG *>(p), 0, 0)); }
    static int cas(volatile int *p, int next, int old) { return static_cast<int>(InterlockedCompareExchange(reinterpret_cast<volatile LONG *>(p), next, old)); }
    static int increment(volatile int *p) { return static_cast<int>(InterlockedIncrement(reinterpret_cast<volatile LONG *>(p))); }
    static unsigned long long clock(unsigned long long *hz)
    {
        LARGE_INTEGER frequency;
        const auto qpc = KeQueryPerformanceCounter(hz != NULL ? &frequency : NULL).QuadPart;
        if (hz != NULL) *hz = frequency.QuadPart > 0 ? static_cast<ULONGLONG>(frequency.QuadPart) : 0;
        return qpc > 0 ? static_cast<ULONGLONG>(qpc) : 0;
    }
    static unsigned int irql() { return KeGetCurrentIrql(); }
    static void write(const VioGpuNativeTimingRecord &r)
    {
#if !DBG
        VioGpuNativeTimingWpp("GNT1 e=%u st=%u qpc=%I64u hz=%I64u start=%I64u irql=%u skip=%u pkt=%I64u buf=%I64x alloc=%I64x ad=%I64x gen=%I64u cmd=%u r=%u gs=%I64u op=%I64u f=%I64u ctx=%u ring=%u fl=%u d=%u did=%u w=%u q=%u status=%u",
            r.Event, r.Stage, r.Qpc, r.Frequency, r.StartQpc, r.Irql, r.ArmingSkips,
            r.Id.Packet, r.Id.Buffer, r.Id.Allocation, r.Id.Adapter, r.Id.Generation,
            r.Id.Command, r.Id.Resource, r.Id.GuestSequence, r.Id.HostOperation,
            r.Id.Fence, r.Id.Context, r.Id.Ring, r.Id.Flags, r.Id.Descriptor,
            r.Id.DescriptorId, r.Id.Wrap, r.Id.Queue, r.Id.Status);
#else
        UNREFERENCED_PARAMETER(r);
#endif
    }
};
__declspec(code_seg(".text")) void VioGpuNativeTimingEmit(unsigned int stage, const VioGpuNativeTimingId &id)
{
    VioGpuNativeTimingCapture<VioGpuNativeTimingOs>(g_VioGpuNativeTiming).emit(stage, id);
}

BOOLEAN VioGpuArmVbufferTerminalCallbacks(_Inout_ PGPU_VBUFFER buffer)
{
    if (buffer == NULL)
    {
        return FALSE;
    }
    KeClearEvent(&buffer->terminal_callback_event);
    BOOLEAN armed = InterlockedCompareExchange(&buffer->terminal_callback_state,
                                               VioGpuVbufferTerminalArmed,
                                               VioGpuVbufferTerminalUnarmed) == VioGpuVbufferTerminalUnarmed;
    if (!armed)
    {
        KeSetEvent(&buffer->terminal_callback_event, IO_NO_INCREMENT, FALSE);
    }
    return armed;
}

VIOGPU_VBUFFER_TERMINAL_CLAIM VioGpuClaimVbufferTerminalCallbacks(_Inout_ PGPU_VBUFFER buffer)
{
    if (buffer == NULL)
    {
        return VioGpuVbufferTerminalClaimLost;
    }

    LONG previous = InterlockedCompareExchange(&buffer->terminal_callback_state,
                                               VioGpuVbufferTerminalClaimed,
                                               VioGpuVbufferTerminalArmed);
    if (previous == VioGpuVbufferTerminalArmed)
    {
        return VioGpuVbufferTerminalClaimWon;
    }
    return previous == VioGpuVbufferTerminalUnarmed ? VioGpuVbufferTerminalClaimUnarmed
                                                    : VioGpuVbufferTerminalClaimLost;
}

VOID VioGpuDetachVbufferTerminalCallbacks(_Inout_ PGPU_VBUFFER buffer)
{
    if (buffer == NULL)
    {
        return;
    }
    buffer->complete_cb = NULL;
    buffer->complete_ctx = NULL;
    buffer->cancel_cb = NULL;
    buffer->cancel_ctx = NULL;
    buffer->queue_error_cb = NULL;
    buffer->queue_error_ctx = NULL;
}

VOID VioGpuCompleteVbufferTerminalCallbacks(_Inout_ PGPU_VBUFFER buffer)
{
    if (buffer == NULL)
    {
        return;
    }
    LONG state = InterlockedCompareExchange(&buffer->terminal_callback_state,
                                            VioGpuVbufferTerminalCompleted,
                                            VioGpuVbufferTerminalClaimed);
    if (state == VioGpuVbufferTerminalClaimed || state == VioGpuVbufferTerminalCompleted)
    {
        KeSetEvent(&buffer->terminal_callback_event, IO_NO_INCREMENT, FALSE);
    }
}

BOOLEAN VioGpuWaitForVbufferTerminalCallbacks(_Inout_ PGPU_VBUFFER buffer)
{
    if (buffer == NULL)
    {
        return FALSE;
    }
    LONG state = InterlockedCompareExchange(&buffer->terminal_callback_state, 0, 0);
    if (state != VioGpuVbufferTerminalClaimed)
    {
        return state == VioGpuVbufferTerminalCompleted || state == VioGpuVbufferTerminalUnarmed;
    }
    if (KeGetCurrentIrql() != PASSIVE_LEVEL)
    {
        return FALSE;
    }

    LARGE_INTEGER timeout;
    timeout.QuadPart = -10LL * 10 * 1000 * 1000;
    return KeWaitForSingleObject(&buffer->terminal_callback_event,
                                 Executive,
                                 KernelMode,
                                 FALSE,
                                 &timeout) == STATUS_SUCCESS &&
           InterlockedCompareExchange(&buffer->terminal_callback_state, 0, 0) == VioGpuVbufferTerminalCompleted;
}

/*
 * VirtIOBufferDescriptor describes one physical page fragment.  VioGpuBuf
 * allocations are not page aligned, so a command or response can cross a
 * page boundary even though its total size is small.  Returning only the
 * first fragment silently truncates the DMA transfer; in particular, a
 * truncated response is indistinguishable from a completed but malformed
 * native-context response.  Build all fragments while keeping the caller's
 * out/in descriptor ordering intact.
 */
static UINT BuildSGElements(VirtIOBufferDescriptor *sg, UINT capacity, PVOID buf, ULONG size)
{
    if (sg == NULL || capacity == 0 || buf == NULL || size == 0)
    {
        return 0;
    }

    PUCHAR current = static_cast<PUCHAR>(buf);
    UINT count = 0;
    while (size != 0)
    {
        if (count >= capacity || !MmIsAddressValid(current))
        {
            return 0;
        }

        ULONG fragmentSize = min(size, static_cast<ULONG>(PAGE_SIZE - BYTE_OFFSET(current)));
        if (fragmentSize == 0)
        {
            return 0;
        }

        PHYSICAL_ADDRESS physicalAddress = MmGetPhysicalAddress(current);
        if (physicalAddress.QuadPart == 0)
        {
            return 0;
        }

        sg[count].length = fragmentSize;
        sg[count].physAddr = physicalAddress;
        ++count;
        current += fragmentSize;
        size -= fragmentSize;
    }
    return count;
}

static void NotifyEventCompleteCB(void *ctx)
{
    KeSetEvent((PKEVENT)ctx, IO_NO_INCREMENT, FALSE);
}

VioGpuQueue::VioGpuQueue()
{
    m_pBuf = NULL;
    m_Index = (UINT)-1;
    m_pVIODevice = NULL;
    m_pVirtQueue = NULL;
    KeInitializeSpinLock(&m_SpinLock);
}

VioGpuQueue::~VioGpuQueue()
{
    Close();
}

void VioGpuQueue::Close(void)
{
    KIRQL SavedIrql;
    Lock(&SavedIrql);
    m_pVirtQueue = NULL;
    Unlock(SavedIrql);
}

BOOLEAN VioGpuQueue::Init(_In_ VirtIODevice *pVIODevice, _In_ struct virtqueue *pVirtQueue, _In_ UINT index)
{
    if ((pVIODevice == NULL) || (pVirtQueue == NULL))
    {
        return FALSE;
    }
    m_pVIODevice = pVIODevice;
    m_pVirtQueue = pVirtQueue;
    m_Index = index;
    return TRUE;
}

_IRQL_requires_max_(DISPATCH_LEVEL) _IRQL_saves_global_(OldIrql, Irql) _IRQL_raises_(DISPATCH_LEVEL) void VioGpuQueue::
                                                                                                    Lock(KIRQL *Irql)
{
    KIRQL SavedIrql = KeGetCurrentIrql();
    DbgPrint(TRACE_LEVEL_VERBOSE, ("---> %s at IRQL %d\n", __FUNCTION__, SavedIrql));

    if (SavedIrql < DISPATCH_LEVEL)
    {
        KeAcquireSpinLock(&m_SpinLock, &SavedIrql);
    }
    else if (SavedIrql == DISPATCH_LEVEL)
    {
        KeAcquireSpinLockAtDpcLevel(&m_SpinLock);
    }
    else
    {
        // This is possible situation in case of bugcheck.
        // DxgkDdiSystemDisplayEnable can be called at any IRQL.
        // We need to allocate buffer for several command during this proccess.
        // VioGpuDbgBreak();
    }
    *Irql = SavedIrql;

    DbgPrint(TRACE_LEVEL_VERBOSE, ("<--- %s\n", __FUNCTION__));
}

_IRQL_requires_(DISPATCH_LEVEL) _IRQL_restores_global_(OldIrql, Irql) void VioGpuQueue::Unlock(KIRQL Irql)
{
    DbgPrint(TRACE_LEVEL_VERBOSE, ("---> %s at IRQL %d\n", __FUNCTION__, Irql));

    if (Irql < DISPATCH_LEVEL)
    {
        KeReleaseSpinLock(&m_SpinLock, Irql);
    }
    else if (Irql == DISPATCH_LEVEL)
    {
        KeReleaseSpinLockFromDpcLevel(&m_SpinLock);
    }
    else
    {
        // This is possible situation in case of bugcheck.
        // DxgkDdiSystemDisplayEnable can be called at any IRQL.
        // We need to allocate buffer for several command during this proccess.
        // VioGpuDbgBreak();
    }

    DbgPrint(TRACE_LEVEL_VERBOSE, ("<--- %s\n", __FUNCTION__));
}

PAGED_CODE_SEG_BEGIN

UINT VioGpuQueue::QueryAllocation()
{
    PAGED_CODE();

    DbgPrint(TRACE_LEVEL_VERBOSE, ("---> %s\n", __FUNCTION__));

    USHORT NumEntries;
    ULONG RingSize, HeapSize;

    NTSTATUS status = virtio_query_queue_allocation(m_pVIODevice, m_Index, &NumEntries, &RingSize, &HeapSize);
    if (!NT_SUCCESS(status))
    {
        DbgPrint(TRACE_LEVEL_FATAL,
                 ("[%s] virtio_query_queue_allocation(%d) failed with error %x\n", __FUNCTION__, m_Index, status));
        return 0;
    }

    DbgPrint(TRACE_LEVEL_VERBOSE, ("<--- %s\n", __FUNCTION__));

    return NumEntries;
}
PAGED_CODE_SEG_END

static LONG64 VioGpuMakeSynchronousEpochState(ULONG generation, VIOGPU_SYNCHRONOUS_STATE state)
{
    return static_cast<LONG64>((static_cast<ULONGLONG>(generation) << 32) | static_cast<ULONG>(state));
}

static ULONG VioGpuSynchronousGeneration(LONG64 epochState)
{
    return static_cast<ULONG>(static_cast<ULONGLONG>(epochState) >> 32);
}

static VIOGPU_SYNCHRONOUS_STATE VioGpuSynchronousState(LONG64 epochState)
{
    return static_cast<VIOGPU_SYNCHRONOUS_STATE>(static_cast<ULONG>(epochState));
}

static LONG64 VioGpuReadSynchronousEpochState(volatile LONG64 *epochState)
{
    return InterlockedCompareExchange64(epochState, 0, 0);
}

BOOLEAN CtrlQueue::IsSynchronousRequestsHealthy(void)
{
    return VioGpuSynchronousState(VioGpuReadSynchronousEpochState(&m_SynchronousEpochState)) ==
           VioGpuSynchronousEnabled;
}

__declspec(noinline) void CtrlQueue::PoisonSynchronousRequests(void)
{
    /* Record the first caller before poisoning.  The epoch cannot leave the
     * poisoned state while the device stays started, so this RVA is the only
     * evidence of which request path wedged it.  Resolve it against the
     * matching viogpuwddm.map. */
    ULONG_PTR imageBase = reinterpret_cast<ULONG_PTR>(&__ImageBase);
    ULONG_PTR returnAddress = reinterpret_cast<ULONG_PTR>(_ReturnAddress());
    ULONG_PTR callerRva = returnAddress >= imageBase ? returnAddress - imageBase : 0;
    if (callerRva != 0 && callerRva <= MAXULONG)
    {
        InterlockedCompareExchange(&m_SynchronousPoisonCallerRva, static_cast<LONG>(callerRva), 0);
    }

    LONG64 current = VioGpuReadSynchronousEpochState(&m_SynchronousEpochState);
    for (;;)
    {
        if (VioGpuSynchronousState(current) == VioGpuSynchronousPoisoned)
        {
            return;
        }
        ULONG generation = VioGpuSynchronousGeneration(current);
        if (generation != MAXULONG)
        {
            ++generation;
        }
        LONG64 poisoned = VioGpuMakeSynchronousEpochState(generation, VioGpuSynchronousPoisoned);
        LONG64 observed = InterlockedCompareExchange64(&m_SynchronousEpochState, poisoned, current);
        if (observed == current)
        {
            return;
        }
        current = observed;
    }
}

static BOOLEAN IsPlainControlResponse(PGPU_CTRL_HDR response, ULONG expectedType)
{
    return response != NULL && response->type == expectedType && response->flags == 0 && response->fence_id == 0 &&
           response->ctx_id == 0 && response->ring_idx == 0 && response->padding[0] == 0 && response->padding[1] == 0 &&
           response->padding[2] == 0;
}

static BOOLEAN IsPlainControlErrorResponse(PGPU_CTRL_HDR response)
{
    return response != NULL && response->type >= VIRTIO_GPU_RESP_ERR_UNSPEC &&
           response->type <= VIRTIO_GPU_RESP_ERR_INVALID_PARAMETER && response->flags == 0 && response->fence_id == 0 &&
           response->ctx_id == 0 && response->ring_idx == 0 && response->padding[0] == 0 && response->padding[1] == 0 &&
           response->padding[2] == 0;
}

struct VIOGPU_NATIVE_AHB_PENDING
{
    CtrlQueue *Queue;
    PGPU_VBUFFER Buffer;
    VIOGPU_NATIVE_AHB_COMPLETION Completion;
    PVOID Context;
    LONG64 Epoch;
    UINT ResourceId;
    ULONGLONG Sequence;
    BOOLEAN Present;
    BOOLEAN Refresh;
};

VOID CtrlQueue::CompleteNativeAhbOperation(PVOID context)
{
    auto pending = static_cast<VIOGPU_NATIVE_AHB_PENDING *>(context);
    CtrlQueue *queue = pending->Queue;
    PGPU_VBUFFER buffer = pending->Buffer;
    auto response = reinterpret_cast<PGPU_NATIVE_AHB_OPERATION>(buffer->resp_buf);
    VIOGPU_HOST_CONTEXT_RESULT result = VioGpuHostContextUnknown;
    ULONGLONG sequence = pending->Sequence;
    if (VioGpuReadSynchronousEpochState(&queue->m_SynchronousEpochState) == pending->Epoch)
    {
        if (buffer->response_size == sizeof(*response) && response != NULL &&
            IsPlainControlResponse(&response->hdr, VIRTIO_GPU_RESP_OK_NATIVE_AHB_OPERATION) &&
            response->resource_id == pending->ResourceId && response->reserved == 0 &&
            (pending->Refresh ? response->sequence >= pending->Sequence :
             pending->Present ? response->sequence != 0 : response->sequence == pending->Sequence))
        {
            sequence = response->sequence;
            result = VioGpuHostContextConfirmed;
        }
        else if (buffer->response_size == sizeof(GPU_CTRL_HDR) &&
                 IsPlainControlErrorResponse(reinterpret_cast<PGPU_CTRL_HDR>(buffer->resp_buf)))
        {
            result = VioGpuHostContextRejected;
        }
    }
    VIOGPU_NATIVE_AHB_COMPLETION completion = pending->Completion;
    PVOID callerContext = pending->Context;
    UINT resourceId = pending->ResourceId;
    if (VioGpuNativeTimingEnabled() && buffer->timing.Packet != 0)
    {
        auto id = buffer->timing;
        id.HostOperation = result == VioGpuHostContextConfirmed ? sequence : 0;
        id.Status = static_cast<UINT>(result);
        VioGpuNativeTimingEmit(VioGpuTimingNativeResponse, id);
    }
    delete pending;
    // Keep the terminal claim until the caller has finished. Reset teardown
    // must not retire the buffer/adapter while its completion still runs.
    completion(callerContext, result, resourceId, sequence);
    queue->ReleaseBuffer(buffer);
}

VOID CtrlQueue::CancelNativeAhbOperation(PVOID context)
{
    auto pending = static_cast<VIOGPU_NATIVE_AHB_PENDING *>(context);
    VIOGPU_NATIVE_AHB_COMPLETION completion = pending->Completion;
    PVOID callerContext = pending->Context;
    UINT resourceId = pending->ResourceId;
    ULONGLONG sequence = pending->Sequence;
    delete pending;
    // The reclaim/close owner frees the descriptor after this callback.
    completion(callerContext, VioGpuHostContextUnknown, resourceId, sequence);
}

BOOLEAN CtrlQueue::QueueNativeAhbOperation(UINT resourceId, ULONGLONG sequence, BOOLEAN present,
                                          VIOGPU_NATIVE_AHB_COMPLETION completion, PVOID context, BOOLEAN refresh,
                                          const VIOGPU_SCANOUT_GEOMETRY *geometry, BOOLEAN geometryNegotiated)
{
    if (KeGetCurrentIrql() > DISPATCH_LEVEL || !IsStandard2DResourceId(resourceId) ||
        (present && sequence != 0) || (refresh && (present || sequence == 0)) ||
        (geometry != NULL && (!geometryNegotiated || (!present && !refresh) ||
                              !VioGpuScanoutGeometryValid(geometry))) ||
        completion == NULL || m_pBuf == NULL)
    {
        return FALSE;
    }
    LONG64 epoch = VioGpuReadSynchronousEpochState(&m_SynchronousEpochState);
    if (VioGpuSynchronousState(epoch) != VioGpuSynchronousEnabled)
    {
        return FALSE;
    }
    auto pending = new (NonPagedPoolNx) VIOGPU_NATIVE_AHB_PENDING;
    if (pending == NULL)
    {
        return FALSE;
    }
    auto response = static_cast<PGPU_NATIVE_AHB_OPERATION>(m_pBuf->AllocateMemory(sizeof(GPU_NATIVE_AHB_OPERATION)));
    if (response == NULL)
    {
        delete pending;
        return FALSE;
    }
    PGPU_VBUFFER buffer = NULL;
    const UINT commandSize = geometry != NULL ? sizeof(VIOGPU_PRESENT_SCANOUT_GEOMETRY) : sizeof(*response);
    auto command = static_cast<PGPU_NATIVE_AHB_OPERATION>(AllocCmdResp(&buffer, commandSize, response,
                                                                     sizeof(*response)));
    if (command == NULL)
    {
        m_pBuf->FreeMemory(response);
        delete pending;
        return FALSE;
    }
    RtlZeroMemory(response, sizeof(*response));
    RtlZeroMemory(command, commandSize);
    command->hdr.type = refresh ? VIRTIO_GPU_CMD_REFRESH_NATIVE_AHB :
                        present ? VIRTIO_GPU_CMD_PRESENT_NATIVE_AHB : VIRTIO_GPU_CMD_WAIT_NATIVE_AHB_RELEASE;
    command->resource_id = resourceId;
    command->sequence = sequence;
    if (geometry != NULL)
    {
        /* The caller must pass the allocation's immutable binding, not the
         * current adapter tuple. The host checks both at actual admission. */
        auto oriented = reinterpret_cast<VIOGPU_PRESENT_SCANOUT_GEOMETRY *>(command);
        oriented->Header.Type = refresh ? VIRTIO_GPU_CMD_REFRESH_SCANOUT_GEOMETRY
                                       : VIRTIO_GPU_CMD_PRESENT_SCANOUT_GEOMETRY;
        oriented->HostResetGeneration = geometry->HostResetGeneration;
        oriented->ModeGeneration = geometry->ModeGeneration;
    }
    pending->Queue = this;
    pending->Buffer = buffer;
    pending->Completion = completion;
    pending->Context = context;
    pending->Epoch = epoch;
    pending->ResourceId = resourceId;
    pending->Sequence = sequence;
    pending->Present = present;
    pending->Refresh = refresh;
    buffer->complete_cb = CompleteNativeAhbOperation;
    buffer->complete_ctx = pending;
    buffer->cancel_cb = CancelNativeAhbOperation;
    buffer->cancel_ctx = pending;
    buffer->auto_release = FALSE;
    if (!VioGpuArmVbufferTerminalCallbacks(buffer))
    {
        VioGpuDetachVbufferTerminalCallbacks(buffer);
        ReleaseBuffer(buffer);
        delete pending;
        return FALSE;
    }
    // Caller holds adapter submission rundown only through this enqueue.
    // A WAIT has no idle deadline and owns neither synchronous queue mutex.
    if (VioGpuReadSynchronousEpochState(&m_SynchronousEpochState) != epoch || QueueBuffer(buffer) < 0)
    {
        VioGpuClaimVbufferTerminalCallbacks(buffer);
        VioGpuDetachVbufferTerminalCallbacks(buffer);
        ReleaseBuffer(buffer);
        delete pending;
        return FALSE;
    }
    // Completion may already have destroyed pending and buffer.
    return TRUE;
}

static BOOLEAN IsNativeResourceId(UINT resourceId)
{
    return resourceId >= VIOGPU_NATIVE_RESOURCE_ID_START && resourceId != MAXUINT;
}

static BOOLEAN IsSupported2DResourceFormat(UINT format)
{
    switch (format)
    {
        case VIRTIO_GPU_FORMAT_B8G8R8A8_UNORM:
        case VIRTIO_GPU_FORMAT_B8G8R8X8_UNORM:
        case VIRTIO_GPU_FORMAT_R8G8B8A8_UNORM:
        case VIRTIO_GPU_FORMAT_R8G8B8X8_UNORM:
        case VIRTIO_GPU_FORMAT_R10G10B10A2_UNORM:
        case VIRTIO_GPU_FORMAT_B10G10R10A2_UNORM:
            return TRUE;
        default:
            return FALSE;
    }
}

static BOOLEAN IsValid2DRectangle(UINT width, UINT height, UINT x, UINT y)
{
    return width != 0 && height != 0 && x <= MAXUINT - width && y <= MAXUINT - height;
}

__declspec(noinline) BOOLEAN CtrlQueue::BeginSynchronousRequest(void)
{
    PAGED_CODE();

    /* Adapter-then-native is the only legal order (see the owner fields in
     * viogpu_queue.h).  A thread already holding the native epoch asking for the
     * adapter epoch is the one way this split can deadlock, so refuse it here
     * instead of reasoning about it. */
    if (IsNativeSynchronousOwnedByCurrentThread())
    {
        InterlockedIncrement(&m_SynchronousLockOrderRefusals);
        RecordFirstSynchronousAdmission(VioGpuSynchronousAdmissionLockOrder, STATUS_DEVICE_NOT_READY,
                                       reinterpret_cast<ULONG_PTR>(_ReturnAddress()));
        NT_ASSERT(FALSE);
        return FALSE;
    }

    if (KeGetCurrentIrql() != PASSIVE_LEVEL)
    {
        RecordFirstSynchronousAdmission(VioGpuSynchronousAdmissionIrql, STATUS_DEVICE_NOT_READY,
                                       reinterpret_cast<ULONG_PTR>(_ReturnAddress()));
        return FALSE;
    }
    if (VioGpuSynchronousState(VioGpuReadSynchronousEpochState(&m_SynchronousEpochState)) != VioGpuSynchronousEnabled)
    {
        RecordFirstSynchronousAdmission(VioGpuSynchronousAdmissionEpoch, STATUS_DEVICE_NOT_READY,
                                       reinterpret_cast<ULONG_PTR>(_ReturnAddress()));
        return FALSE;
    }

    LARGE_INTEGER timeout;
    timeout.QuadPart = -5LL * 10 * 1000 * 1000;
    NTSTATUS status = STATUS_TIMEOUT;
    for (ULONG slice = 0; slice < VIOGPU_SYNCHRONOUS_MUTEX_WAIT_SLICES && status == STATUS_TIMEOUT; ++slice)
    {
        status = KeWaitForSingleObject(&m_SynchronousMutex, Executive, KernelMode, FALSE, &timeout);
    }
    if (status != STATUS_SUCCESS)
    {
        RecordFirstSynchronousAdmission(VioGpuSynchronousAdmissionMutex, status,
                                       reinterpret_cast<ULONG_PTR>(_ReturnAddress()));
        PoisonSynchronousRequests();
        return FALSE;
    }
    if (VioGpuSynchronousState(VioGpuReadSynchronousEpochState(&m_SynchronousEpochState)) != VioGpuSynchronousEnabled)
    {
        RecordFirstSynchronousAdmission(VioGpuSynchronousAdmissionEpochAfterWait, STATUS_DEVICE_NOT_READY,
                                       reinterpret_cast<ULONG_PTR>(_ReturnAddress()));
        KeReleaseMutex(&m_SynchronousMutex, FALSE);
        return FALSE;
    }
    return TRUE;
}

void CtrlQueue::EndSynchronousRequest(void)
{
    PAGED_CODE();
    KeReleaseMutex(&m_SynchronousMutex, FALSE);
}

/* The native (per-context) twin of BeginSynchronousRequest.  See the channel note
 * in viogpu_queue.h: the no-argument entry points are the adapter channel because
 * the contract pins them that way, so the second channel needs its own names. */
BOOLEAN CtrlQueue::BeginNativeSynchronousRequest(void)
{
    PAGED_CODE();

    if (KeGetCurrentIrql() != PASSIVE_LEVEL ||
        VioGpuSynchronousState(VioGpuReadSynchronousEpochState(&m_NativeSynchronousEpochState)) !=
            VioGpuSynchronousEnabled)
    {
        return FALSE;
    }

    LARGE_INTEGER timeout;
    timeout.QuadPart = -5LL * 10 * 1000 * 1000;
    NTSTATUS status = STATUS_TIMEOUT;
    for (ULONG slice = 0; slice < VIOGPU_SYNCHRONOUS_MUTEX_WAIT_SLICES && status == STATUS_TIMEOUT; ++slice)
    {
        status = KeWaitForSingleObject(&m_NativeSynchronousMutex, Executive, KernelMode, FALSE, &timeout);
    }
    if (status != STATUS_SUCCESS)
    {
        PoisonNativeSynchronousRequests();
        return FALSE;
    }
    if (VioGpuSynchronousState(VioGpuReadSynchronousEpochState(&m_NativeSynchronousEpochState)) !=
        VioGpuSynchronousEnabled)
    {
        KeReleaseMutex(&m_NativeSynchronousMutex, FALSE);
        return FALSE;
    }
    InterlockedExchange64(&m_NativeSynchronousOwner, reinterpret_cast<LONG64>(KeGetCurrentThread()));
    return TRUE;
}

void CtrlQueue::EndNativeSynchronousRequest(void)
{
    PAGED_CODE();
    InterlockedExchange64(&m_NativeSynchronousOwner, 0);
    KeReleaseMutex(&m_NativeSynchronousMutex, FALSE);
}

/* Refuse the inverse lock order rather than deadlock on it.  Adapter-then-native
 * is legal and happens: CreateNativeGuestAllocation consults
 * QueryNativeContextReadiness, whose capset queries take the adapter channel,
 * before it takes the native one.  Native-then-adapter has no legitimate caller,
 * so a thread that already holds the native epoch is refused the adapter epoch
 * and the refusal is counted rather than silently tolerated. */
BOOLEAN CtrlQueue::IsNativeSynchronousOwnedByCurrentThread(void)
{
    return InterlockedCompareExchange64(&m_NativeSynchronousOwner, 0, 0) ==
           reinterpret_cast<LONG64>(KeGetCurrentThread());
}

__declspec(noinline) void CtrlQueue::PoisonNativeSynchronousRequests(void)
{
    /* Same provenance discipline as PoisonSynchronousRequests: record the first
     * caller before the state changes, because the epoch cannot leave the
     * poisoned state while the device stays started. */
    ULONG_PTR imageBase = reinterpret_cast<ULONG_PTR>(&__ImageBase);
    ULONG_PTR returnAddress = reinterpret_cast<ULONG_PTR>(_ReturnAddress());
    ULONG_PTR callerRva = returnAddress >= imageBase ? returnAddress - imageBase : 0;
    if (callerRva != 0 && callerRva <= MAXULONG)
    {
        InterlockedCompareExchange(&m_NativeSynchronousPoisonCallerRva, static_cast<LONG>(callerRva), 0);
    }

    LONG64 current = VioGpuReadSynchronousEpochState(&m_NativeSynchronousEpochState);
    for (;;)
    {
        if (VioGpuSynchronousState(current) == VioGpuSynchronousPoisoned)
        {
            return;
        }
        ULONG generation = VioGpuSynchronousGeneration(current);
        if (generation != MAXULONG)
        {
            ++generation;
        }
        LONG64 poisoned = VioGpuMakeSynchronousEpochState(generation, VioGpuSynchronousPoisoned);
        LONG64 observed = InterlockedCompareExchange64(&m_NativeSynchronousEpochState, poisoned, current);
        if (observed == current)
        {
            return;
        }
        current = observed;
    }
}

BOOLEAN CtrlQueue::IsNativeSynchronousRequestsHealthy(void)
{
    return VioGpuSynchronousState(VioGpuReadSynchronousEpochState(&m_NativeSynchronousEpochState)) ==
           VioGpuSynchronousEnabled;
}

ULONG CtrlQueue::NativeSynchronousLongestWaitSlices(void)
{
    return static_cast<ULONG>(InterlockedCompareExchange(&m_NativeSynchronousLongestWaitSlices, 0, 0));
}

ULONG CtrlQueue::NativeSynchronousPoisonCallerRva(void)
{
    return static_cast<ULONG>(InterlockedCompareExchange(&m_NativeSynchronousPoisonCallerRva, 0, 0));
}

ULONG CtrlQueue::NativeSynchronousEpochStateValue(void)
{
    return static_cast<ULONG>(
        VioGpuSynchronousState(VioGpuReadSynchronousEpochState(&m_NativeSynchronousEpochState)));
}

ULONG CtrlQueue::NativeSynchronousEpochGenerationValue(void)
{
    return static_cast<ULONG>(
        VioGpuSynchronousGeneration(VioGpuReadSynchronousEpochState(&m_NativeSynchronousEpochState)));
}

ULONG CtrlQueue::SynchronousLockOrderRefusals(void)
{
    return static_cast<ULONG>(InterlockedCompareExchange(&m_SynchronousLockOrderRefusals, 0, 0));
}

ULONG CtrlQueue::NativeResourceIdRefusals(void)
{
    return static_cast<ULONG>(InterlockedCompareExchange(&m_NativeResourceIdRefusals, 0, 0));
}

/* Every native method that names a resource id asserts the native half of the id
 * space here.  The boundary is VIOGPU_NATIVE_RESOURCE_ID_START (0x80000000): the
 * adapter-scoped methods already assert IsStandard2DResourceId, so asserting the
 * complement on this channel makes the 16/9 assignment mechanically checkable
 * instead of a matter of care -- which matters because CreateGuestBlobSynchronous
 * (adapter) and CreateNativeGuestBlob (native) sit one word apart. */
BOOLEAN CtrlQueue::AdmitNativeResourceId(UINT resource_id)
{
    if (IsNativeResourceId(resource_id))
    {
        return TRUE;
    }
    InterlockedIncrement(&m_NativeResourceIdRefusals);
    NT_ASSERT(FALSE);
    return FALSE;
}

ULONG CtrlQueue::SynchronousPoisonCallerRva(void)
{
    return static_cast<ULONG>(InterlockedCompareExchange(&m_SynchronousPoisonCallerRva, 0, 0));
}

ULONG CtrlQueue::SynchronousEpochStateValue(void)
{
    return static_cast<ULONG>(VioGpuSynchronousState(VioGpuReadSynchronousEpochState(&m_SynchronousEpochState)));
}

ULONG CtrlQueue::SynchronousEpochGenerationValue(void)
{
    return static_cast<ULONG>(VioGpuSynchronousGeneration(VioGpuReadSynchronousEpochState(&m_SynchronousEpochState)));
}

static void VioGpuDecodeSynchronousTimeoutCommand(const GPU_VBUFFER *buf,
                                                  VIOGPU_SYNCHRONOUS_TIMEOUT_DIAGNOSTIC *diagnostic)
{
    if (buf == NULL || buf->buf == NULL || buf->size < static_cast<int>(sizeof(GPU_CTRL_HDR)))
    {
        return;
    }
    GPU_CTRL_HDR header;
    RtlCopyMemory(&header, buf->buf, sizeof(header));
    diagnostic->Flags |= 1;
    diagnostic->Type = header.type;
    diagnostic->ContextId = header.ctx_id;

    /* Accept only a complete known fixed command. Unknown command payloads,
     * SUBMIT_3D byte counts and response bytes are never resource identities. */
    SIZE_T requiredSize = 0;
    SIZE_T resourceOffset = 0;
#define VIOGPU_TIMEOUT_RESOURCE(command, wire)                                                                         \
    case command:                                                                                                      \
        requiredSize = sizeof(wire);                                                                                   \
        resourceOffset = FIELD_OFFSET(wire, resource_id);                                                              \
        break
    switch (header.type)
    {
        VIOGPU_TIMEOUT_RESOURCE(VIRTIO_GPU_CMD_RESOURCE_CREATE_2D, GPU_RES_CREATE_2D);
        VIOGPU_TIMEOUT_RESOURCE(VIRTIO_GPU_CMD_RESOURCE_UNREF, GPU_RES_UNREF);
        VIOGPU_TIMEOUT_RESOURCE(VIRTIO_GPU_CMD_SET_SCANOUT, GPU_SET_SCANOUT);
        VIOGPU_TIMEOUT_RESOURCE(VIRTIO_GPU_CMD_RESOURCE_FLUSH, GPU_RES_FLUSH);
        VIOGPU_TIMEOUT_RESOURCE(VIRTIO_GPU_CMD_TRANSFER_TO_HOST_2D, GPU_RES_TRANSF_TO_HOST_2D);
        VIOGPU_TIMEOUT_RESOURCE(VIRTIO_GPU_CMD_RESOURCE_ATTACH_BACKING, GPU_RES_ATTACH_BACKING);
        VIOGPU_TIMEOUT_RESOURCE(VIRTIO_GPU_CMD_RESOURCE_DETACH_BACKING, GPU_RES_DETACH_BACKING);
        VIOGPU_TIMEOUT_RESOURCE(VIRTIO_GPU_CMD_RESOURCE_CREATE_BLOB, GPU_CMD_RESOURCE_CREATE_BLOB);
        VIOGPU_TIMEOUT_RESOURCE(VIRTIO_GPU_CMD_SET_SCANOUT_BLOB, GPU_CMD_SET_SCANOUT_BLOB);
        VIOGPU_TIMEOUT_RESOURCE(VIRTIO_GPU_CMD_RESOURCE_MAP_BLOB, GPU_CMD_RESOURCE_MAP_BLOB);
        VIOGPU_TIMEOUT_RESOURCE(VIRTIO_GPU_CMD_RESOURCE_UNMAP_BLOB, GPU_CMD_RESOURCE_UNMAP_BLOB);
        default:
            return;
    }
#undef VIOGPU_TIMEOUT_RESOURCE
    if (static_cast<SIZE_T>(buf->size) >= requiredSize)
    {
        RtlCopyMemory(&diagnostic->ResourceId, buf->buf + resourceOffset, sizeof(diagnostic->ResourceId));
        diagnostic->Flags |= 2;
    }
}

void CtrlQueue::RecordFirstSynchronousTimeout(PGPU_VBUFFER buf, NTSTATUS status, LONG64 epochState, ULONG_PTR caller)
{
    /* No allocation, wait, registry I/O or ownership transition. Retain the
     * first record across poison/re-enable cycles, until this object dies.
     * Readers must observe publication 2; publication 1 is never readable. */
    if (InterlockedCompareExchange(&m_SynchronousTimeoutPublication, 1, 0) != 0)
    {
        return;
    }
    VIOGPU_SYNCHRONOUS_TIMEOUT_DIAGNOSTIC diagnostic = {};
    diagnostic.WaitStatus = static_cast<ULONG>(status);
    diagnostic.EpochGeneration = VioGpuSynchronousGeneration(epochState);
    diagnostic.CommandBytes = buf != NULL && buf->size > 0 ? static_cast<ULONG>(buf->size) : 0;
    const ULONGLONG time = KeQueryInterruptTime();
    diagnostic.TimeLow = static_cast<ULONG>(time);
    diagnostic.TimeHigh = static_cast<ULONG>(time >> 32);
    ULONG_PTR imageBase = reinterpret_cast<ULONG_PTR>(&__ImageBase);
    ULONG_PTR callerRva = caller >= imageBase ? caller - imageBase : 0;
    diagnostic.CallerRva = callerRva <= MAXULONG ? static_cast<ULONG>(callerRva) : 0;
    VioGpuDecodeSynchronousTimeoutCommand(buf, &diagnostic);
    m_FirstSynchronousTimeout = diagnostic;
    InterlockedExchange(&m_SynchronousTimeoutPublication, 2);
}

BOOLEAN CtrlQueue::GetFirstSynchronousTimeout(_Out_ VIOGPU_SYNCHRONOUS_TIMEOUT_DIAGNOSTIC *diagnostic)
{
    if (diagnostic == NULL)
    {
        return FALSE;
    }
    RtlZeroMemory(diagnostic, sizeof(*diagnostic));
    if (InterlockedCompareExchange(&m_SynchronousTimeoutPublication, 0, 0) != 2)
    {
        return FALSE;
    }
    *diagnostic = m_FirstSynchronousTimeout;
    return TRUE;
}

void CtrlQueue::RecordFirstSynchronousAdmission(ULONG reason, NTSTATUS status, ULONG_PTR caller)
{
    if (InterlockedCompareExchange(&m_SynchronousAdmissionPublication, 1, 0) != 0)
        return;
    VIOGPU_SYNCHRONOUS_ADMISSION_DIAGNOSTIC diagnostic = {};
    const ULONGLONG time = KeQueryInterruptTime();
    const LONG64 epoch = VioGpuReadSynchronousEpochState(&m_SynchronousEpochState);
    const ULONG_PTR imageBase = reinterpret_cast<ULONG_PTR>(&__ImageBase);
    const ULONG_PTR rva = caller >= imageBase ? caller - imageBase : 0;
    diagnostic.Reason = reason;
    diagnostic.CallerRva = rva <= MAXULONG ? static_cast<ULONG>(rva) : 0;
    diagnostic.WaitStatus = static_cast<ULONG>(status);
    diagnostic.EpochState = static_cast<ULONG>(VioGpuSynchronousState(epoch));
    diagnostic.EpochGeneration = VioGpuSynchronousGeneration(epoch);
    diagnostic.TimeLow = static_cast<ULONG>(time);
    diagnostic.TimeHigh = static_cast<ULONG>(time >> 32);
    m_FirstSynchronousAdmission = diagnostic;
    InterlockedExchange(&m_SynchronousAdmissionPublication, 2);
}

BOOLEAN CtrlQueue::GetFirstSynchronousAdmission(_Out_ VIOGPU_SYNCHRONOUS_ADMISSION_DIAGNOSTIC *diagnostic)
{
    if (diagnostic == NULL)
        return FALSE;
    RtlZeroMemory(diagnostic, sizeof(*diagnostic));
    if (InterlockedCompareExchange(&m_SynchronousAdmissionPublication, 0, 0) != 2)
        return FALSE;
    *diagnostic = m_FirstSynchronousAdmission;
    return TRUE;
}

ULONG CtrlQueue::SynchronousLongestWaitSlices(void)
{
    return static_cast<ULONG>(InterlockedCompareExchange(&m_SynchronousLongestWaitSlices, 0, 0));
}

BOOLEAN CtrlQueue::EnableSynchronousRequests(void)
{
    PAGED_CODE();

    if (KeGetCurrentIrql() != PASSIVE_LEVEL)
    {
        return FALSE;
    }
    LARGE_INTEGER timeout;
    timeout.QuadPart = -5LL * 10 * 1000 * 1000;
    NTSTATUS status = STATUS_TIMEOUT;
    for (ULONG slice = 0; slice < VIOGPU_SYNCHRONOUS_MUTEX_WAIT_SLICES && status == STATUS_TIMEOUT; ++slice)
    {
        status = KeWaitForSingleObject(&m_SynchronousMutex, Executive, KernelMode, FALSE, &timeout);
    }
    if (status != STATUS_SUCCESS)
    {
        PoisonSynchronousRequests();
        return FALSE;
    }
    LONG64 current = VioGpuReadSynchronousEpochState(&m_SynchronousEpochState);
    BOOLEAN enabled = FALSE;
    VIOGPU_SYNCHRONOUS_STATE state = VioGpuSynchronousState(current);
    /* Poisoned has to be recoverable here, not only Offline.
     *
     * StopNativeContextTransportLocked() poisons the synchronous path on its way
     * down.  While this accepted Offline alone, Poisoned was a one-way door: after
     * the transport had been stopped once, EnableSynchronousRequests() could never
     * succeed again, so IsSynchronousRequestsHealthy() stayed FALSE,
     * QueryNativeContextReadiness() kept failing, and QueryUmdPrivateInfo()
     * answered STATUS_DEVICE_NOT_READY for the rest of the boot.  Turnip then found
     * no physical device at all, Zink could not create one, and the desktop
     * composed black on a machine whose native context had actually started
     * cleanly (NativeStartStage=VioGpuNativeStartComplete, status 0).
     *
     * Recovering is safe at exactly this point: the caller holds
     * m_SynchronousMutex, so no synchronous request is in flight, and bumping the
     * generation invalidates every waiter that observed the poisoned epoch - the
     * same mechanism that already makes the Offline transition safe. */
    if (state == VioGpuSynchronousOffline || state == VioGpuSynchronousPoisoned)
    {
        ULONG generation = VioGpuSynchronousGeneration(current);
        if (generation != MAXULONG)
        {
            LONG64 next = VioGpuMakeSynchronousEpochState(generation + 1, VioGpuSynchronousEnabled);
            enabled = InterlockedCompareExchange64(&m_SynchronousEpochState, next, current) == current;
            if (enabled && state == VioGpuSynchronousPoisoned)
            {
                /* Keep the provenance of the poison that was just cleared, but let a
                 * later one record its own caller. */
                InterlockedExchange(&m_SynchronousPoisonCallerRva, 0);
            }
        }
    }
    KeReleaseMutex(&m_SynchronousMutex, FALSE);
    return enabled;
}

BOOLEAN CtrlQueue::EnableNativeSynchronousRequests(void)
{
    PAGED_CODE();

    if (KeGetCurrentIrql() != PASSIVE_LEVEL)
    {
        return FALSE;
    }
    LARGE_INTEGER timeout;
    /* Five seconds, matching the adapter twin EnableSynchronousRequests; the
     * six-second wait belongs to the quiesce paths on both channels. */
    timeout.QuadPart = -5LL * 10 * 1000 * 1000;
    if (KeWaitForSingleObject(&m_NativeSynchronousMutex, Executive, KernelMode, FALSE, &timeout) != STATUS_SUCCESS)
    {
        return FALSE;
    }
    LONG64 current = VioGpuReadSynchronousEpochState(&m_NativeSynchronousEpochState);
    BOOLEAN enabled = FALSE;
    VIOGPU_SYNCHRONOUS_STATE state = VioGpuSynchronousState(current);
    /* Poisoned is recoverable here for the same reason it is on the adapter
     * channel: this caller holds the channel mutex, so no request of this channel
     * is in flight, and bumping the generation invalidates every waiter that
     * observed the poisoned epoch. */
    if (state == VioGpuSynchronousOffline || state == VioGpuSynchronousPoisoned)
    {
        ULONG generation = VioGpuSynchronousGeneration(current);
        if (generation != MAXULONG)
        {
            LONG64 next = VioGpuMakeSynchronousEpochState(generation + 1, VioGpuSynchronousEnabled);
            enabled = InterlockedCompareExchange64(&m_NativeSynchronousEpochState, next, current) == current;
            if (enabled && state == VioGpuSynchronousPoisoned)
            {
                InterlockedExchange(&m_NativeSynchronousPoisonCallerRva, 0);
            }
        }
    }
    KeReleaseMutex(&m_NativeSynchronousMutex, FALSE);
    return enabled;
}

/* Native twin of the adapter quiesce: move Enabled -> Quiescing, then drain by
 * taking the channel mutex once, and poison on any failure so the epoch has
 * certainly left Enabled before teardown takes it Offline. */
NTSTATUS CtrlQueue::QuiesceNativeSynchronousRequests(void)
{
    PAGED_CODE();

    if (KeGetCurrentIrql() != PASSIVE_LEVEL)
    {
        PoisonNativeSynchronousRequests();
        return STATUS_DEVICE_NOT_READY;
    }
    for (;;)
    {
        LONG64 current = VioGpuReadSynchronousEpochState(&m_NativeSynchronousEpochState);
        VIOGPU_SYNCHRONOUS_STATE state = VioGpuSynchronousState(current);
        if (state == VioGpuSynchronousOffline)
        {
            return STATUS_SUCCESS;
        }
        if (state == VioGpuSynchronousQuiescing || state == VioGpuSynchronousPoisoned)
        {
            break;
        }
        if (state == VioGpuSynchronousEnabled)
        {
            LONG64 quiescing = VioGpuMakeSynchronousEpochState(VioGpuSynchronousGeneration(current),
                                                              VioGpuSynchronousQuiescing);
            if (InterlockedCompareExchange64(&m_NativeSynchronousEpochState, quiescing, current) == current)
            {
                break;
            }
            continue;
        }
        PoisonNativeSynchronousRequests();
        return STATUS_DEVICE_NOT_READY;
    }
    LARGE_INTEGER timeout;
    timeout.QuadPart = -6LL * 10 * 1000 * 1000;
    NTSTATUS status = KeWaitForSingleObject(&m_NativeSynchronousMutex, Executive, KernelMode, FALSE, &timeout);
    if (status != STATUS_SUCCESS)
    {
        PoisonNativeSynchronousRequests();
        // STATUS_TIMEOUT is success-severity but proves no mutex ownership.
        // Callers use NT_SUCCESS to decide whether queue teardown is safe.
        return NT_SUCCESS(status) ? STATUS_DEVICE_NOT_READY : status;
    }
    KeReleaseMutex(&m_NativeSynchronousMutex, FALSE);
    return STATUS_SUCCESS;
}

NTSTATUS CtrlQueue::QuiesceSynchronousRequests(void)
{
    PAGED_CODE();

    if (KeGetCurrentIrql() != PASSIVE_LEVEL)
    {
        PoisonNativeSynchronousRequests();
        PoisonSynchronousRequests();
        return STATUS_DEVICE_NOT_READY;
    }
    /* Quiesce the native channel first and unconditionally.  Every exit path
     * below may return early, and CompleteSynchronousRequestTeardown asserts that
     * each epoch it takes Offline was Quiescing or Poisoned -- so the native epoch
     * has to have left Enabled before any of those returns.  The two mutexes are
     * taken sequentially here, never nested, so this does not engage the
     * adapter-then-native order. */
    const NTSTATUS nativeStatus = QuiesceNativeSynchronousRequests();
    for (;;)
    {
        LONG64 current = VioGpuReadSynchronousEpochState(&m_SynchronousEpochState);
        VIOGPU_SYNCHRONOUS_STATE state = VioGpuSynchronousState(current);
        if (state == VioGpuSynchronousOffline)
        {
            return nativeStatus;
        }
        if (state == VioGpuSynchronousQuiescing || state == VioGpuSynchronousPoisoned)
        {
            break;
        }
        if (state == VioGpuSynchronousEnabled)
        {
            LONG64 quiescing = VioGpuMakeSynchronousEpochState(VioGpuSynchronousGeneration(current),
                                                               VioGpuSynchronousQuiescing);
            if (InterlockedCompareExchange64(&m_SynchronousEpochState, quiescing, current) == current)
            {
                break;
            }
            continue;
        }
        PoisonSynchronousRequests();
        return STATUS_DEVICE_NOT_READY;
    }
    LARGE_INTEGER timeout;
    timeout.QuadPart = -6LL * 10 * 1000 * 1000;
    NTSTATUS status = KeWaitForSingleObject(&m_SynchronousMutex, Executive, KernelMode, FALSE, &timeout);
    if (status != STATUS_SUCCESS)
    {
        PoisonSynchronousRequests();
        return NT_SUCCESS(status) ? STATUS_DEVICE_NOT_READY : status;
    }
    KeReleaseMutex(&m_SynchronousMutex, FALSE);
    // Always close both admission gates, but never hide a native waiter that
    // failed to drain merely because the adapter channel was idle.
    return nativeStatus;
}

/* Both channels go Offline together.  Factored on an epoch pointer because
 * nothing here is contract-pinned -- only the call expression
 * m_CtrlQueue.CompleteSynchronousRequestTeardown() is, in the ordered StopDevice
 * and UnwindFailedStart sequences -- so the teardown loop is shared rather than
 * duplicated the way the submit path had to be. */
static void VioGpuCompleteSynchronousEpochTeardown(_Inout_ volatile LONG64 *epoch)
{
    for (;;)
    {
        LONG64 current = VioGpuReadSynchronousEpochState(epoch);
        VIOGPU_SYNCHRONOUS_STATE state = VioGpuSynchronousState(current);
        if (state == VioGpuSynchronousOffline)
        {
            return;
        }
        if (state != VioGpuSynchronousQuiescing && state != VioGpuSynchronousPoisoned)
        {
            NT_ASSERT(FALSE);
            return;
        }
        LONG64 offline = VioGpuMakeSynchronousEpochState(VioGpuSynchronousGeneration(current),
                                                         VioGpuSynchronousOffline);
        if (InterlockedCompareExchange64(epoch, offline, current) == current)
        {
            return;
        }
    }
}

void CtrlQueue::CompleteSynchronousRequestTeardown(void)
{
    PAGED_CODE();

    VioGpuCompleteSynchronousEpochTeardown(&m_NativeSynchronousEpochState);
    for (;;)
    {
        LONG64 current = VioGpuReadSynchronousEpochState(&m_SynchronousEpochState);
        VIOGPU_SYNCHRONOUS_STATE state = VioGpuSynchronousState(current);
        if (state == VioGpuSynchronousOffline)
        {
            return;
        }
        if (state != VioGpuSynchronousQuiescing && state != VioGpuSynchronousPoisoned)
        {
            NT_ASSERT(FALSE);
            return;
        }
        LONG64 offline = VioGpuMakeSynchronousEpochState(VioGpuSynchronousGeneration(current),
                                                         VioGpuSynchronousOffline);
        if (InterlockedCompareExchange64(&m_SynchronousEpochState, offline, current) == current)
        {
            return;
        }
    }
}

PAGED_CODE_SEG_BEGIN

BOOLEAN CtrlQueue::QueryDisplayInfo(UINT id, _Out_ PULONG xres, _Out_ PULONG yres)
{
    PAGED_CODE();

    if (xres == NULL || yres == NULL || id >= VIRTIO_GPU_MAX_SCANOUTS)
    {
        return FALSE;
    }
    *xres = 0;
    *yres = 0;
    if (!BeginSynchronousRequest())
    {
        return FALSE;
    }

    PGPU_RESP_DISP_INFO response = reinterpret_cast<PGPU_RESP_DISP_INFO>(m_pBuf->AllocateMemory(sizeof(GPU_RESP_DISP_INFO)));
    if (response == NULL)
    {
        EndSynchronousRequest();
        return FALSE;
    }

    PGPU_VBUFFER vbuf = NULL;
    PGPU_CTRL_HDR command = static_cast<PGPU_CTRL_HDR>(AllocCmdResp(&vbuf,
                                                                    sizeof(GPU_CTRL_HDR),
                                                                    response,
                                                                    sizeof(GPU_RESP_DISP_INFO)));
    if (command == NULL)
    {
        m_pBuf->FreeMemory(response);
        EndSynchronousRequest();
        return FALSE;
    }
    RtlZeroMemory(command, sizeof(*command));
    command->type = VIRTIO_GPU_CMD_GET_DISPLAY_INFO;

    BOOLEAN releaseBuffer = TRUE;
    BOOLEAN success = SubmitSynchronousLocked(vbuf, &releaseBuffer) &&
                      vbuf->response_size == sizeof(GPU_RESP_DISP_INFO) &&
                      IsPlainControlResponse(&response->hdr, VIRTIO_GPU_RESP_OK_DISPLAY_INFO) &&
                      response->pmodes[id].enabled != 0;
    if (success)
    {
        *xres = response->pmodes[id].r.width;
        *yres = response->pmodes[id].r.height;
    }
    if (releaseBuffer)
    {
        ReleaseBuffer(vbuf);
    }
    EndSynchronousRequest();
    return success;
}

BOOLEAN CtrlQueue::QueryEdidInfo(UINT id, _Out_writes_bytes_(EDID_RAW_BLOCK_SIZE) PBYTE edid)
{
    PAGED_CODE();

    if (edid == NULL || id >= VIRTIO_GPU_MAX_SCANOUTS)
    {
        return FALSE;
    }
    RtlZeroMemory(edid, EDID_RAW_BLOCK_SIZE);
    if (!BeginSynchronousRequest())
    {
        return FALSE;
    }

    PGPU_RESP_EDID response = reinterpret_cast<PGPU_RESP_EDID>(m_pBuf->AllocateMemory(sizeof(GPU_RESP_EDID)));
    if (response == NULL)
    {
        EndSynchronousRequest();
        return FALSE;
    }

    PGPU_VBUFFER vbuf = NULL;
    PGPU_CMD_GET_EDID command = static_cast<PGPU_CMD_GET_EDID>(AllocCmdResp(&vbuf,
                                                                            sizeof(GPU_CMD_GET_EDID),
                                                                            response,
                                                                            sizeof(GPU_RESP_EDID)));
    if (command == NULL)
    {
        m_pBuf->FreeMemory(response);
        EndSynchronousRequest();
        return FALSE;
    }
    RtlZeroMemory(command, sizeof(*command));
    command->hdr.type = VIRTIO_GPU_CMD_GET_EDID;
    command->scanout = id;

    BOOLEAN releaseBuffer = TRUE;
    BOOLEAN success = SubmitSynchronousLocked(vbuf, &releaseBuffer) && vbuf->response_size == sizeof(GPU_RESP_EDID) &&
                      IsPlainControlResponse(&response->hdr, VIRTIO_GPU_RESP_OK_EDID) && response->padding == 0 &&
                      response->size >= EDID_V1_BLOCK_SIZE && response->size <= sizeof(response->edid) &&
                      response->size % EDID_V1_BLOCK_SIZE == 0 &&
                      (1U + response->edid[126]) * EDID_V1_BLOCK_SIZE <= response->size;
    if (success)
    {
        RtlCopyMemory(edid, response->edid, min(response->size, EDID_RAW_BLOCK_SIZE));
    }
    if (releaseBuffer)
    {
        ReleaseBuffer(vbuf);
    }
    EndSynchronousRequest();
    return success;
}

BOOLEAN CtrlQueue::CreateResource(UINT res_id, UINT format, UINT width, UINT height)
{
    PAGED_CODE();

    DbgPrint(TRACE_LEVEL_VERBOSE, ("---> %s\n", __FUNCTION__));

    PGPU_RES_CREATE_2D cmd;
    PGPU_VBUFFER vbuf;
    cmd = (PGPU_RES_CREATE_2D)AllocCmd(&vbuf, sizeof(*cmd));
    if (cmd == NULL || vbuf == NULL)
    {
        DbgPrint(TRACE_LEVEL_ERROR, ("<--- %s allocation failed\n", __FUNCTION__));
        return FALSE;
    }
    RtlZeroMemory(cmd, sizeof(*cmd));

    cmd->hdr.type = VIRTIO_GPU_CMD_RESOURCE_CREATE_2D;
    cmd->resource_id = res_id;
    cmd->format = format;
    cmd->width = width;
    cmd->height = height;

    if (QueueBuffer(vbuf) < 0)
    {
        ReleaseBuffer(vbuf);
        DbgPrint(TRACE_LEVEL_ERROR, ("<--- %s queue failed\n", __FUNCTION__));
        return FALSE;
    }

    DbgPrint(TRACE_LEVEL_VERBOSE, ("<--- %s\n", __FUNCTION__));
    return TRUE;
}

BOOLEAN CtrlQueue::ResFlush(UINT res_id, UINT width, UINT height, UINT x, UINT y, BOOLEAN nativeResource)
{
    PAGED_CODE();

    if (!(nativeResource ? IsNativeResourceId(res_id) : IsStandard2DResourceId(res_id)))
    {
        return FALSE;
    }
    DbgPrint(TRACE_LEVEL_VERBOSE, ("---> %s\n", __FUNCTION__));
    PGPU_RES_FLUSH cmd;
    PGPU_VBUFFER vbuf;
    cmd = (PGPU_RES_FLUSH)AllocCmd(&vbuf, sizeof(*cmd));
    if (cmd == NULL || vbuf == NULL)
    {
        DbgPrint(TRACE_LEVEL_ERROR, ("<--- %s allocation failed\n", __FUNCTION__));
        return FALSE;
    }
    RtlZeroMemory(cmd, sizeof(*cmd));

    cmd->hdr.type = VIRTIO_GPU_CMD_RESOURCE_FLUSH;
    cmd->resource_id = res_id;
    cmd->r.width = width;
    cmd->r.height = height;
    cmd->r.x = x;
    cmd->r.y = y;

    if (QueueBuffer(vbuf) < 0)
    {
        ReleaseBuffer(vbuf);
        DbgPrint(TRACE_LEVEL_ERROR, ("<--- %s queue failed\n", __FUNCTION__));
        return FALSE;
    }

    DbgPrint(TRACE_LEVEL_VERBOSE, ("<--- %s\n", __FUNCTION__));
    return TRUE;
}

BOOLEAN CtrlQueue::TransferToHost2D(UINT res_id, ULONG offset, UINT width, UINT height, UINT x, UINT y)
{
    PAGED_CODE();

    DbgPrint(TRACE_LEVEL_VERBOSE, ("---> %s\n", __FUNCTION__));
    PGPU_RES_TRANSF_TO_HOST_2D cmd;
    PGPU_VBUFFER vbuf;
    cmd = (PGPU_RES_TRANSF_TO_HOST_2D)AllocCmd(&vbuf, sizeof(*cmd));
    if (cmd == NULL || vbuf == NULL)
    {
        DbgPrint(TRACE_LEVEL_ERROR, ("<--- %s allocation failed\n", __FUNCTION__));
        return FALSE;
    }
    RtlZeroMemory(cmd, sizeof(*cmd));

    cmd->hdr.type = VIRTIO_GPU_CMD_TRANSFER_TO_HOST_2D;
    cmd->resource_id = res_id;
    cmd->offset = offset;
    cmd->r.width = width;
    cmd->r.height = height;
    cmd->r.x = x;
    cmd->r.y = y;

    if (QueueBuffer(vbuf) < 0)
    {
        ReleaseBuffer(vbuf);
        DbgPrint(TRACE_LEVEL_ERROR, ("<--- %s queue failed\n", __FUNCTION__));
        return FALSE;
    }

    DbgPrint(TRACE_LEVEL_VERBOSE, ("<--- %s\n", __FUNCTION__));
    return TRUE;
}

BOOLEAN CtrlQueue::AttachBacking(UINT res_id, PGPU_MEM_ENTRY ents, UINT nents)
{
    PAGED_CODE();

    DbgPrint(TRACE_LEVEL_VERBOSE, ("---> %s\n", __FUNCTION__));

    PGPU_RES_ATTACH_BACKING cmd;
    PGPU_VBUFFER vbuf;
    cmd = (PGPU_RES_ATTACH_BACKING)AllocCmd(&vbuf, sizeof(*cmd));
    if (cmd == NULL || vbuf == NULL)
    {
        DbgPrint(TRACE_LEVEL_ERROR, ("<--- %s allocation failed\n", __FUNCTION__));
        return FALSE;
    }
    RtlZeroMemory(cmd, sizeof(*cmd));

    cmd->hdr.type = VIRTIO_GPU_CMD_RESOURCE_ATTACH_BACKING;
    cmd->resource_id = res_id;
    cmd->nr_entries = nents;

    vbuf->data_buf = ents;
    vbuf->data_size = sizeof(*ents) * nents;

    if (QueueBuffer(vbuf) < 0)
    {
        ReleaseBuffer(vbuf);
        DbgPrint(TRACE_LEVEL_ERROR, ("<--- %s queue failed\n", __FUNCTION__));
        return FALSE;
    }

    DbgPrint(TRACE_LEVEL_VERBOSE, ("<--- %s\n", __FUNCTION__));
    return TRUE;
}

PAGED_CODE_SEG_END

int CtrlQueue::QueueSynchronousBuffer(PGPU_VBUFFER buf, volatile LONG64 *epoch, LONG64 expected)
{
    // A full ring has not accepted this descriptor. Wait for the DPC to free
    // space without holding the queue spin lock, then retry the same buffer.
    // The caller still owns it and keeps its original completion callback.
    // In particular, temporary pressure must not turn a paging Unref into a
    // hardware reset while already completed descriptors await their DPC.
    if (KeGetCurrentIrql() != PASSIVE_LEVEL)
        return -1;
    const ULONGLONG started = KeQueryInterruptTime();
    const ULONGLONG budget = 10ULL * 1000 * 1000; // One second, including retries.
    for (;;)
    {
        if (VioGpuReadSynchronousEpochState(epoch) != expected)
            return -1;
        const int result = QueueBuffer(buf);
        if (result != -ENOSPC)
            return result;
        const ULONGLONG elapsed = KeQueryInterruptTime() - started;
        if (elapsed >= budget || VioGpuReadSynchronousEpochState(epoch) != expected)
            return -ENOSPC;
        LARGE_INTEGER timeout;
        timeout.QuadPart = -static_cast<LONGLONG>(budget - elapsed);
        if (KeWaitForSingleObject(&m_SynchronousQueueSpace, Executive, KernelMode, FALSE, &timeout) != STATUS_SUCCESS)
            return -ENOSPC;
    }
}

BOOLEAN CtrlQueue::SubmitSynchronousLocked(PGPU_VBUFFER buf, _Out_ PBOOLEAN release_buffer)
{
    BOOLEAN submitted = FALSE;
    return SubmitSynchronousLocked(buf, release_buffer, &submitted);
}

__declspec(noinline) BOOLEAN CtrlQueue::SubmitSynchronousLocked(PGPU_VBUFFER buf,
                                                                _Out_ PBOOLEAN release_buffer,
                                                                _Out_ PBOOLEAN submitted)
{
    if (buf == NULL || release_buffer == NULL || submitted == NULL)
    {
        return FALSE;
    }

    *release_buffer = TRUE;
    *submitted = FALSE;
    LONG64 requestEpochState = VioGpuReadSynchronousEpochState(&m_SynchronousEpochState);
    if (VioGpuSynchronousState(requestEpochState) != VioGpuSynchronousEnabled)
    {
        return FALSE;
    }
    KeClearEvent(&buf->completion_event);
    buf->synchronous_epoch_state = requestEpochState;
    buf->complete_cb = NotifyEventCompleteCB;
    buf->complete_ctx = &buf->completion_event;
    buf->auto_release = false;

    if (QueueSynchronousBuffer(buf, &m_SynchronousEpochState, requestEpochState) < 0)
    {
        buf->complete_cb = NULL;
        buf->complete_ctx = NULL;
        buf->synchronous_epoch_state = 0;
        return FALSE;
    }
    *submitted = TRUE;

    LARGE_INTEGER timeout;
    timeout.QuadPart = -5LL * 10 * 1000 * 1000;
    NTSTATUS status = STATUS_TIMEOUT;
    LONG slices = 0;
    while (slices < VIOGPU_SYNCHRONOUS_COMPLETION_WAIT_SLICES && status == STATUS_TIMEOUT)
    {
        ++slices;
        status = KeWaitForSingleObject(&buf->completion_event, Executive, KernelMode, FALSE, &timeout);
    }
    for (LONG longest = InterlockedCompareExchange(&m_SynchronousLongestWaitSlices, 0, 0); slices > longest;)
    {
        LONG observed = InterlockedCompareExchange(&m_SynchronousLongestWaitSlices, slices, longest);
        if (observed == longest)
        {
            break;
        }
        longest = observed;
    }
    if (status != STATUS_SUCCESS)
    {
        // The device still owns the descriptor. The adapter reset path reclaims
        // it only after interrupts are disabled and queued DPCs are flushed.
        RecordFirstSynchronousTimeout(buf, status, requestEpochState, reinterpret_cast<ULONG_PTR>(_ReturnAddress()));
        PoisonSynchronousRequests();
        *release_buffer = FALSE;
        DbgPrint(TRACE_LEVEL_ERROR, ("%s timed out with status 0x%x\n", __FUNCTION__, status));
        return FALSE;
    }
    LONG64 completedEpochState = VioGpuReadSynchronousEpochState(&m_SynchronousEpochState);
    if (completedEpochState != requestEpochState || buf->synchronous_epoch_state != requestEpochState ||
        VioGpuSynchronousState(completedEpochState) != VioGpuSynchronousEnabled)
    {
        // A reset or quiesce raced the completion callback. Even if the DPC
        // dequeued this descriptor, retain it until reset reclamation proves
        // that no host or callback can still reference its storage.
        *release_buffer = FALSE;
        return FALSE;
    }
    return TRUE;
}

/* Deliberate twin of the three-parameter SubmitSynchronousLocked above.  It is a
 * copy and not shared code because check-contract.py resolves that function by its
 * exact three-parameter signature and then requires, inside that body, one literal
 * &m_SynchronousEpochState read, one inline KeWaitForSingleObject, and a timeout
 * block beginning with PoisonSynchronousRequests() -- none of which survives being
 * factored out or parameterized.  The only differences here are the epoch, the
 * poison and the wait-slice counter; RecordFirstSynchronousTimeout is shared on
 * purpose, so the driver keeps one first-timeout record across both channels.
 * Keep the two functions in step. */
__declspec(noinline) BOOLEAN CtrlQueue::SubmitNativeSynchronousLocked(PGPU_VBUFFER buf,
                                                                     _Out_ PBOOLEAN release_buffer,
                                                                     _Out_ PBOOLEAN submitted)
{
    if (buf == NULL || release_buffer == NULL || submitted == NULL)
    {
        return FALSE;
    }

    *release_buffer = TRUE;
    *submitted = FALSE;
    LONG64 requestEpochState = VioGpuReadSynchronousEpochState(&m_NativeSynchronousEpochState);
    if (VioGpuSynchronousState(requestEpochState) != VioGpuSynchronousEnabled)
    {
        return FALSE;
    }
    KeClearEvent(&buf->completion_event);
    buf->synchronous_epoch_state = requestEpochState;
    buf->complete_cb = NotifyEventCompleteCB;
    buf->complete_ctx = &buf->completion_event;
    buf->auto_release = false;

    if (QueueSynchronousBuffer(buf, &m_NativeSynchronousEpochState, requestEpochState) < 0)
    {
        buf->complete_cb = NULL;
        buf->complete_ctx = NULL;
        buf->synchronous_epoch_state = 0;
        return FALSE;
    }
    *submitted = TRUE;

    LARGE_INTEGER timeout;
    timeout.QuadPart = -5LL * 10 * 1000 * 1000;
    NTSTATUS status = STATUS_TIMEOUT;
    LONG slices = 0;
    while (slices < VIOGPU_SYNCHRONOUS_COMPLETION_WAIT_SLICES && status == STATUS_TIMEOUT)
    {
        ++slices;
        status = KeWaitForSingleObject(&buf->completion_event, Executive, KernelMode, FALSE, &timeout);
    }
    for (LONG longest = InterlockedCompareExchange(&m_NativeSynchronousLongestWaitSlices, 0, 0); slices > longest;)
    {
        LONG observed = InterlockedCompareExchange(&m_NativeSynchronousLongestWaitSlices, slices, longest);
        if (observed == longest)
        {
            break;
        }
        longest = observed;
    }
    if (status != STATUS_SUCCESS)
    {
        /* The device still owns the descriptor, so it is retained exactly as on
         * the adapter channel.  What is different, and is the entire point of the
         * split, is that only the native epoch is poisoned: the adapter channel
         * stays Enabled, so the standard-2D control that MapApertureAllocation
         * needs for DWM's primaries keeps working while this context is refused. */
        RecordFirstSynchronousTimeout(buf, status, requestEpochState, reinterpret_cast<ULONG_PTR>(_ReturnAddress()));
        PoisonNativeSynchronousRequests();
        *release_buffer = FALSE;
        DbgPrint(TRACE_LEVEL_ERROR, ("%s timed out with status 0x%x\n", __FUNCTION__, status));
        return FALSE;
    }
    LONG64 completedEpochState = VioGpuReadSynchronousEpochState(&m_NativeSynchronousEpochState);
    if (completedEpochState != requestEpochState || buf->synchronous_epoch_state != requestEpochState ||
        VioGpuSynchronousState(completedEpochState) != VioGpuSynchronousEnabled)
    {
        *release_buffer = FALSE;
        return FALSE;
    }
    return TRUE;
}

__declspec(noinline) VIOGPU_HOST_CONTEXT_RESULT CtrlQueue::SubmitSynchronousNoDataLocked(PGPU_VBUFFER buf)
{
    if (buf == NULL)
    {
        return VioGpuHostContextNotSubmitted;
    }

    BOOLEAN releaseBuffer = TRUE;
    BOOLEAN submitted = FALSE;
    BOOLEAN completed = SubmitSynchronousLocked(buf, &releaseBuffer, &submitted);
    PGPU_CTRL_HDR response = reinterpret_cast<PGPU_CTRL_HDR>(buf->resp_buf);
    VIOGPU_HOST_CONTEXT_RESULT result = VioGpuHostContextUnknown;
    if (!submitted)
    {
        RecordFirstSynchronousAdmission(VioGpuSynchronousAdmissionQueueSubmit, STATUS_DEVICE_NOT_READY,
                                       reinterpret_cast<ULONG_PTR>(_ReturnAddress()));
        result = VioGpuHostContextNotSubmitted;
    }
    else if (completed && buf->response_size == sizeof(GPU_CTRL_HDR))
    {
        if (IsPlainControlResponse(response, VIRTIO_GPU_RESP_OK_NODATA))
        {
            result = VioGpuHostContextConfirmed;
        }
        else if (IsPlainControlErrorResponse(response))
        {
            result = VioGpuHostContextRejected;
        }
        else
        {
            PoisonSynchronousRequests();
        }
    }
    else
    {
        PoisonSynchronousRequests();
    }
    if (releaseBuffer)
    {
        ReleaseBuffer(buf);
    }
    return result;
}

PAGED_CODE_SEG_BEGIN

VIOGPU_HOST_CONTEXT_RESULT CtrlQueue::CreateResource2DSynchronous(UINT resource_id,
                                                                  UINT format,
                                                                  UINT width,
                                                                  UINT height)
{
    PAGED_CODE();

    if (!IsStandard2DResourceId(resource_id) || !IsSupported2DResourceFormat(format) || width == 0 || height == 0 ||
        !BeginSynchronousRequest())
    {
        return VioGpuHostContextNotSubmitted;
    }

    PGPU_VBUFFER vbuf = NULL;
    PGPU_RES_CREATE_2D command = static_cast<PGPU_RES_CREATE_2D>(AllocCmd(&vbuf, sizeof(*command)));
    if (command == NULL)
    {
        EndSynchronousRequest();
        return VioGpuHostContextNotSubmitted;
    }
    RtlZeroMemory(command, sizeof(*command));
    command->hdr.type = VIRTIO_GPU_CMD_RESOURCE_CREATE_2D;
    command->resource_id = resource_id;
    command->format = format;
    command->width = width;
    command->height = height;

    VIOGPU_HOST_CONTEXT_RESULT result = SubmitSynchronousNoDataLocked(vbuf);
    EndSynchronousRequest();
    return result;
}

VIOGPU_HOST_CONTEXT_RESULT CtrlQueue::AttachBackingSynchronous(UINT resource_id,
                                                               const GPU_MEM_ENTRY *entries,
                                                               UINT entry_count)
{
    PAGED_CODE();

    if (!IsStandard2DResourceId(resource_id) || entries == NULL || entry_count == 0 ||
        entry_count > VIOGPU_MAX_BACKING_ENTRIES)
    {
        return VioGpuHostContextNotSubmitted;
    }
    for (UINT index = 0; index < entry_count; ++index)
    {
        if (entries[index].addr == 0 || entries[index].length == 0 || entries[index].padding != 0 ||
            entries[index].addr > MAXULONGLONG - (entries[index].length - 1))
        {
            return VioGpuHostContextNotSubmitted;
        }
    }
    if (!BeginSynchronousRequest())
    {
        return VioGpuHostContextNotSubmitted;
    }

    PGPU_VBUFFER vbuf = NULL;
    PGPU_RES_ATTACH_BACKING command = static_cast<PGPU_RES_ATTACH_BACKING>(AllocCmd(&vbuf, sizeof(*command)));
    if (command == NULL)
    {
        EndSynchronousRequest();
        return VioGpuHostContextNotSubmitted;
    }
    SIZE_T entriesSize = sizeof(*entries) * (SIZE_T)entry_count;
    PGPU_MEM_ENTRY ownedEntries = static_cast<PGPU_MEM_ENTRY>(m_pBuf->AllocateMemory(entriesSize));
    if (ownedEntries == NULL)
    {
        ReleaseBuffer(vbuf);
        EndSynchronousRequest();
        return VioGpuHostContextNotSubmitted;
    }
    RtlCopyMemory(ownedEntries, entries, entriesSize);

    RtlZeroMemory(command, sizeof(*command));
    command->hdr.type = VIRTIO_GPU_CMD_RESOURCE_ATTACH_BACKING;
    command->resource_id = resource_id;
    command->nr_entries = entry_count;
    vbuf->data_buf = ownedEntries;
    vbuf->data_size = (UINT)entriesSize;

    VIOGPU_HOST_CONTEXT_RESULT result = SubmitSynchronousNoDataLocked(vbuf);
    EndSynchronousRequest();
    return result;
}

VIOGPU_HOST_CONTEXT_RESULT CtrlQueue::CreateGuestBlobSynchronous(UINT resource_id,
                                                                 ULONGLONG size,
                                                                 const GPU_MEM_ENTRY *entries,
                                                                 UINT entry_count)
{
    PAGED_CODE();
    if (!IsStandard2DResourceId(resource_id) || size == 0 || entries == NULL || entry_count == 0 ||
        entry_count > VIOGPU_MAX_BACKING_ENTRIES)
    {
        return VioGpuHostContextNotSubmitted;
    }
    ULONGLONG covered = 0;
    for (UINT index = 0; index < entry_count; ++index)
    {
        const GPU_MEM_ENTRY &entry = entries[index];
        if (entry.addr == 0 || entry.length == 0 || entry.padding != 0 ||
            entry.addr > MAXULONGLONG - (entry.length - 1) || covered > MAXULONGLONG - entry.length)
        {
            return VioGpuHostContextNotSubmitted;
        }
        covered += entry.length;
    }
    if (covered < size || !BeginSynchronousRequest())
    {
        return VioGpuHostContextNotSubmitted;
    }
    PGPU_VBUFFER vbuf = NULL;
    PGPU_CMD_RESOURCE_CREATE_BLOB command = static_cast<PGPU_CMD_RESOURCE_CREATE_BLOB>(AllocCmd(&vbuf,
                                                                                                sizeof(*command)));
    if (command == NULL)
    {
        EndSynchronousRequest();
        return VioGpuHostContextNotSubmitted;
    }
    const SIZE_T entriesSize = sizeof(*entries) * (SIZE_T)entry_count;
    PGPU_MEM_ENTRY ownedEntries = static_cast<PGPU_MEM_ENTRY>(m_pBuf->AllocateMemory(entriesSize));
    if (ownedEntries == NULL)
    {
        ReleaseBuffer(vbuf);
        EndSynchronousRequest();
        return VioGpuHostContextNotSubmitted;
    }
    RtlCopyMemory(ownedEntries, entries, entriesSize);
    RtlZeroMemory(command, sizeof(*command));
    command->hdr.type = VIRTIO_GPU_CMD_RESOURCE_CREATE_BLOB;
    command->resource_id = resource_id;
    command->blob_mem = VIRTIO_GPU_BLOB_MEM_GUEST;
    command->nr_entries = entry_count;
    command->size = size;
    vbuf->data_buf = ownedEntries;
    vbuf->data_size = (UINT)entriesSize;
    const VIOGPU_HOST_CONTEXT_RESULT result = SubmitSynchronousNoDataLocked(vbuf);
    EndSynchronousRequest();
    return result;
}

VIOGPU_HOST_CONTEXT_RESULT CtrlQueue::CreateNativeAhbBlobSynchronous(UINT resource_id,
                                                                       ULONGLONG size,
                                                                       UINT width,
                                                                       UINT height,
                                                                       UINT format,
                                                                       BOOLEAN protocolV2,
                                                                       _Out_ VIOGPU_PRIMARY_SCANOUT_LAYOUT *layout)
{
    PAGED_CODE();

    if (layout != NULL)
    {
        RtlZeroMemory(layout, sizeof(*layout));
    }

    /* The host allocates the AHB.  No guest SG table is allowed: accepting one
     * here would silently turn a requested direct allocation into a guest blob
     * and break the resource-identity guarantee of Native Display. */
    const UINT flags = VIRTIO_GPU_BLOB_FLAG_USE_MAPPABLE | VIRTIO_GPU_BLOB_FLAG_USE_NATIVE_AHB;
    UINT requestedFourcc = 0;
    if (!IsStandard2DResourceId(resource_id) || layout == NULL || size > MAXULONG ||
        width == 0 || height == 0 || !VioGpuNativeAhbVirtioFormatToFourcc(format, &requestedFourcc) ||
        (size != 0 && (size & (PAGE_SIZE - 1)) != 0) || !BeginSynchronousRequest())
    {
        return VioGpuHostContextNotSubmitted;
    }

    PGPU_RESP_NATIVE_AHB response = static_cast<PGPU_RESP_NATIVE_AHB>(m_pBuf->AllocateMemory(sizeof(GPU_RESP_NATIVE_AHB)));
    if (response == NULL)
    {
        EndSynchronousRequest();
        return VioGpuHostContextNotSubmitted;
    }

    PGPU_VBUFFER vbuf = NULL;
    const UINT commandSize = protocolV2 ? sizeof(GPU_CMD_RESOURCE_CREATE_NATIVE_AHB)
                                        : sizeof(GPU_CMD_RESOURCE_CREATE_BLOB);
    PVOID commandMemory = AllocCmdResp(&vbuf, commandSize, response, sizeof(*response));
    PGPU_CMD_RESOURCE_CREATE_BLOB command = static_cast<PGPU_CMD_RESOURCE_CREATE_BLOB>(commandMemory);
    if (command == NULL)
    {
        m_pBuf->FreeMemory(response);
        EndSynchronousRequest();
        return VioGpuHostContextNotSubmitted;
    }
    RtlZeroMemory(commandMemory, commandSize);
    if (protocolV2)
    {
        PGPU_CMD_RESOURCE_CREATE_NATIVE_AHB nativeCommand =
            static_cast<PGPU_CMD_RESOURCE_CREATE_NATIVE_AHB>(commandMemory);
        nativeCommand->hdr.type = VIRTIO_GPU_CMD_RESOURCE_CREATE_NATIVE_AHB;
        nativeCommand->resource_id = resource_id;
        nativeCommand->version = VIRTIO_GPU_NATIVE_AHB_REQUEST_VERSION;
        nativeCommand->size = VIRTIO_GPU_NATIVE_AHB_REQUEST_BODY_SIZE;
        nativeCommand->width = width;
        nativeCommand->height = height;
        nativeCommand->fourcc = requestedFourcc;
        nativeCommand->flags = 0;
    }
    else
    {
        command->hdr.type = VIRTIO_GPU_CMD_RESOURCE_CREATE_BLOB;
        command->resource_id = resource_id;
        command->blob_mem = VIRTIO_GPU_BLOB_MEM_HOST3D;
        command->blob_flags = flags;
        command->nr_entries = 0;
        command->blob_id = 0;
        command->size = 0;
    }

    BOOLEAN releaseBuffer = TRUE;
    BOOLEAN submitted = FALSE;
    BOOLEAN completed = SubmitSynchronousLocked(vbuf, &releaseBuffer, &submitted);
    VIOGPU_HOST_CONTEXT_RESULT result = VioGpuHostContextUnknown;
    if (!submitted)
    {
        result = VioGpuHostContextNotSubmitted;
    }
    else if (completed && vbuf->response_size == sizeof(GPU_RESP_NATIVE_AHB))
    {
        const BOOLEAN plain = response->hdr.flags == 0 && response->hdr.fence_id == 0 && response->hdr.ctx_id == 0 &&
                              response->hdr.ring_idx == 0 && response->hdr.padding[0] == 0 &&
                              response->hdr.padding[1] == 0 && response->hdr.padding[2] == 0;
        const ULONGLONG allocationSize = response->allocation_size;
        const ULONGLONG visibleBytes = response->height == 0
                                           ? 0
                                           : (static_cast<ULONGLONG>(response->height - 1) * response->plane_stride);
        const BOOLEAN layoutValid = plain && response->hdr.type == VIRTIO_GPU_RESP_OK_NATIVE_AHB &&
                                    response->version == (protocolV2 ? VIRTIO_GPU_NATIVE_AHB_REQUEST_VERSION : 1U) &&
                                    response->size == 64 && response->buffer_id != 0 &&
                                    response->modifier == 0 && response->plane_offset == 0 && response->width != 0 &&
                                    response->height != 0 && response->width <= MAXULONG / 4 && response->plane_count == 1 &&
                                    response->layout_flags == 1 &&
                                    response->plane_stride % 4 == 0 &&
                                    response->plane_stride >= response->width * 4 && allocationSize != 0 &&
                                    allocationSize <= MAXULONG && (allocationSize & (PAGE_SIZE - 1)) == 0 &&
                                    visibleBytes <= allocationSize &&
                                    static_cast<ULONGLONG>(response->width) * 4 <= allocationSize - visibleBytes &&
                                    VioGpuGuestScanoutBoundsValid(response->width,
                                                                  response->height,
                                                                  response->plane_stride,
                                                                  allocationSize) &&
                                    (size == 0 || allocationSize <= size);
        unsigned int authenticatedFormat = 0;
        const BOOLEAN formatValid = VioGpuNativeAhbFourccToVirtioFormat(response->fourcc, &authenticatedFormat);
        const BOOLEAN requestMatches = !protocolV2 ||
                                       (response->width == width && response->height == height &&
                                        response->fourcc == requestedFourcc && authenticatedFormat == format);
        if (layoutValid && formatValid && requestMatches)
        {
            layout->Width = response->width;
            layout->Height = response->height;
            layout->Format = authenticatedFormat;
            layout->Stride = response->plane_stride;
            layout->BackingSize = allocationSize;
            result = VioGpuHostContextConfirmed;
        }
        else
        {
            PoisonSynchronousRequests();
        }
    }
    else if (completed && vbuf->response_size == sizeof(GPU_CTRL_HDR) &&
             IsPlainControlErrorResponse(reinterpret_cast<PGPU_CTRL_HDR>(response)))
    {
        result = VioGpuHostContextRejected;
    }
    else if (completed)
    {
        PoisonSynchronousRequests();
    }
    if (releaseBuffer)
    {
        ReleaseBuffer(vbuf);
    }
    EndSynchronousRequest();
    return result;
}

VIOGPU_HOST_CONTEXT_RESULT CtrlQueue::PageNativeAhbSynchronous(UINT resourceId, UINT operation,
                                                              ULONGLONG offset, UINT length,
                                                              UINT pattern, PVOID data)
{
    PAGED_CODE();
    const BOOLEAN read = operation == VIRTIO_GPU_NATIVE_AHB_PAGE_READ;
    const BOOLEAN write = operation == VIRTIO_GPU_NATIVE_AHB_PAGE_WRITE;
    const BOOLEAN fill = operation == VIRTIO_GPU_NATIVE_AHB_PAGE_FILL;
    if (!IsStandard2DResourceId(resourceId) || (!read && !write && !fill) || length == 0 ||
        length > VIRTIO_GPU_NATIVE_AHB_PAGING_MAX_BYTES || offset > MAXULONGLONG - length ||
        (fill ? data != NULL || ((offset | length) & 3) != 0 : data == NULL || pattern != 0) ||
        !BeginSynchronousRequest())
        return VioGpuHostContextNotSubmitted;

    const UINT responseSize = sizeof(GPU_NATIVE_AHB_PAGING) + (read ? length : 0);
    auto response = static_cast<PGPU_NATIVE_AHB_PAGING>(m_pBuf->AllocateMemory(responseSize));
    PGPU_VBUFFER buffer = NULL;
    auto command = response == NULL ? NULL : static_cast<PGPU_NATIVE_AHB_PAGING>(
        AllocCmdResp(&buffer, sizeof(GPU_NATIVE_AHB_PAGING), response, responseSize));
    if (command == NULL)
    {
        if (response != NULL)
            m_pBuf->FreeMemory(response);
        EndSynchronousRequest();
        return VioGpuHostContextNotSubmitted;
    }
    RtlZeroMemory(command, sizeof(*command));
    RtlZeroMemory(response, responseSize);
    command->hdr.type = VIRTIO_GPU_CMD_PAGE_NATIVE_AHB;
    command->resource_id = resourceId;
    command->operation = operation;
    command->offset = offset;
    command->length = length;
    command->pattern = pattern;
    if (write)
    {
        buffer->data_buf = m_pBuf->AllocateMemoryUninitialized(length);
        if (buffer->data_buf == NULL)
        {
            ReleaseBuffer(buffer);
            EndSynchronousRequest();
            return VioGpuHostContextNotSubmitted;
        }
        buffer->data_size = length;
        RtlCopyMemory(buffer->data_buf, data, length);
    }
    BOOLEAN releaseBuffer = FALSE;
    BOOLEAN submitted = FALSE;
    const BOOLEAN completed = SubmitSynchronousLocked(buffer, &releaseBuffer, &submitted);
    VIOGPU_HOST_CONTEXT_RESULT result = submitted ? VioGpuHostContextUnknown : VioGpuHostContextNotSubmitted;
    if (completed && buffer->response_size == responseSize &&
        IsPlainControlResponse(&response->hdr, VIRTIO_GPU_RESP_OK_NATIVE_AHB_PAGING) &&
        response->resource_id == resourceId && response->operation == operation &&
        response->offset == offset && response->length == length && response->pattern == pattern)
    {
        if (read)
            RtlCopyMemory(data, response + 1, length);
        result = VioGpuHostContextConfirmed;
    }
    else if (completed && buffer->response_size == sizeof(GPU_CTRL_HDR) &&
             IsPlainControlErrorResponse(&response->hdr))
        result = VioGpuHostContextRejected;
    else if (completed)
        PoisonSynchronousRequests();
    if (releaseBuffer)
        ReleaseBuffer(buffer);
    EndSynchronousRequest();
    return result;
}

VIOGPU_HOST_CONTEXT_RESULT CtrlQueue::QueryNativeBltSynchronous(UINT resourceId, ULONGLONG cookie,
                                                               BOOLEAN negotiated, VIOGPU_NATIVE_BLT_IDENTITY *identity)
{
    PAGED_CODE();
    if (identity == NULL) return VioGpuHostContextNotSubmitted;
    RtlZeroMemory(identity, sizeof(*identity));
    if (!negotiated || resourceId == 0 || cookie == 0 || !BeginSynchronousRequest())
        return VioGpuHostContextNotSubmitted;
    auto response = static_cast<VIOGPU_NATIVE_BLT_IDENTITY *>(m_pBuf->AllocateMemory(sizeof(*identity)));
    PGPU_VBUFFER buffer = NULL;
    auto command = response == NULL ? NULL : static_cast<VIOGPU_NATIVE_BLT_QUERY *>(
        AllocCmdResp(&buffer, sizeof(VIOGPU_NATIVE_BLT_QUERY), response, sizeof(*response)));
    if (command == NULL)
    {
        if (response != NULL) m_pBuf->FreeMemory(response);
        EndSynchronousRequest();
        return VioGpuHostContextNotSubmitted;
    }
    RtlZeroMemory(command, sizeof(*command));
    RtlZeroMemory(response, sizeof(*response));
    command->Header.Type = VIOGPU_NATIVE_BLT_QUERY_COMMAND;
    command->ResourceId = resourceId;
    command->Cookie = cookie;
    BOOLEAN releaseBuffer = FALSE, submitted = FALSE;
    const BOOLEAN done = SubmitSynchronousLocked(buffer, &releaseBuffer, &submitted);
    VIOGPU_HOST_CONTEXT_RESULT result = submitted ? VioGpuHostContextUnknown : VioGpuHostContextNotSubmitted;
    if (done && buffer->response_size == sizeof(*response) &&
        VioGpuNativeBltPlainHeader(response->Header, VIOGPU_NATIVE_BLT_IDENTITY_RESPONSE) &&
        response->ResourceId == resourceId && response->Cookie == cookie && response->Incarnation != 0 &&
        response->HostResetGeneration != 0 &&
        ((response->Kind == 1 && response->BufferId == 0) || (response->Kind == 2 && response->BufferId != 0)))
    {
        *identity = *response;
        result = VioGpuHostContextConfirmed;
    }
    else if (done && buffer->response_size == sizeof(GPU_CTRL_HDR) &&
             IsPlainControlErrorResponse(reinterpret_cast<PGPU_CTRL_HDR>(&response->Header)))
        result = VioGpuHostContextRejected;
    else if (done)
        PoisonSynchronousRequests();
    if (releaseBuffer) ReleaseBuffer(buffer);
    EndSynchronousRequest();
    return result;
}

VIOGPU_HOST_CONTEXT_RESULT CtrlQueue::CopyNativeBltSynchronous(const VIOGPU_NATIVE_BLT_COMMAND *request,
                                                              const VIOGPU_NATIVE_BLT_REGION *regions,
                                                              BOOLEAN negotiated, VIOGPU_NATIVE_BLT_RESPONSE *completed,
                                                              UINT *rejectionType)
{
    PAGED_CODE();
    if (rejectionType != NULL) *rejectionType = 0;
    if (completed == NULL) return VioGpuHostContextNotSubmitted;
    RtlZeroMemory(completed, sizeof(*completed));
    VIOGPU_NATIVE_BLT_TRANSFER_BYTES expected = {};
    if (!negotiated || !VioGpuNativeBltValidateCommand(request, regions, &expected) || !BeginSynchronousRequest())
        return VioGpuHostContextNotSubmitted;
    const UINT commandSize = sizeof(*request) + request->RegionCount * sizeof(VIOGPU_NATIVE_BLT_REGION);
    auto response = static_cast<VIOGPU_NATIVE_BLT_RESPONSE *>(m_pBuf->AllocateMemory(sizeof(*completed)));
    PGPU_VBUFFER buffer = NULL;
    auto command = response == NULL ? NULL : static_cast<VIOGPU_NATIVE_BLT_HEADER *>(
        AllocCmdResp(&buffer, sizeof(VIOGPU_NATIVE_BLT_HEADER), response, sizeof(*response)));
    if (command == NULL)
    {
        if (response != NULL) m_pBuf->FreeMemory(response);
        EndSynchronousRequest();
        return VioGpuHostContextNotSubmitted;
    }
    // GetBuf has only 96 inline bytes. The existing control SG builder emits
    // buf then data_buf, so put the fixed header inline and own the remaining
    // command plus every clip in this vbuffer until completion/cancellation.
    const UINT bodySize = commandSize - sizeof(*command);
    buffer->data_buf = m_pBuf->AllocateMemoryUninitialized(bodySize);
    if (buffer->data_buf == NULL)
    {
        ReleaseBuffer(buffer);
        EndSynchronousRequest();
        return VioGpuHostContextNotSubmitted;
    }
    buffer->data_size = bodySize;
    *command = request->Header;
    const UINT fixedBodySize = sizeof(*request) - sizeof(*command);
    RtlCopyMemory(buffer->data_buf, reinterpret_cast<const unsigned char *>(request) + sizeof(*command), fixedBodySize);
    if (request->RegionCount != 0)
        RtlCopyMemory(static_cast<unsigned char *>(buffer->data_buf) + fixedBodySize,
                      regions, request->RegionCount * sizeof(*regions));
    RtlZeroMemory(response, sizeof(*response));
    BOOLEAN releaseBuffer = FALSE, submitted = FALSE;
    const BOOLEAN done = SubmitSynchronousLocked(buffer, &releaseBuffer, &submitted);
    VIOGPU_HOST_CONTEXT_RESULT result = submitted ? VioGpuHostContextUnknown : VioGpuHostContextNotSubmitted;
    if (done && buffer->response_size == sizeof(*response) &&
        VioGpuNativeBltPlainHeader(response->Header, VIOGPU_NATIVE_BLT_COPY_RESPONSE) &&
        response->Cookie == request->Cookie && response->HostResetGeneration == request->HostResetGeneration &&
        response->SourceIncarnation == request->Source.Incarnation &&
        response->DestinationIncarnation == request->Destination.Incarnation &&
        response->CopiedBytes == expected.Copied && response->UploadedBytes == expected.Uploaded &&
        response->ReadbackBytes == expected.Readback)
    {
        *completed = *response;
        result = VioGpuHostContextConfirmed;
    }
    else if (done && buffer->response_size == sizeof(GPU_CTRL_HDR) &&
             VioGpuNativeBltPlainHeader(response->Header, response->Header.Type) &&
             (response->Header.Type == VIRTIO_GPU_RESP_ERR_OUT_OF_MEMORY ||
              response->Header.Type == VIRTIO_GPU_RESP_ERR_INVALID_RESOURCE_ID ||
              response->Header.Type == VIRTIO_GPU_RESP_ERR_INVALID_PARAMETER))
    {
        // Only these admission errors guarantee no destination mutation. An
        // UNSPEC can follow a partial GPU write or uncertain Android submit.
        if (rejectionType != NULL) *rejectionType = response->Header.Type;
        result = VioGpuHostContextRejected;
    }
    else if (done)
        PoisonSynchronousRequests();
    if (releaseBuffer) ReleaseBuffer(buffer);
    EndSynchronousRequest();
    return result;
}

VIOGPU_HOST_CONTEXT_RESULT CtrlQueue::MapBlobSynchronous(UINT resource_id, ULONGLONG offset)
{
    PAGED_CODE();

    if (!IsStandard2DResourceId(resource_id) || (offset & (PAGE_SIZE - 1)) != 0 || !BeginSynchronousRequest())
    {
        return VioGpuHostContextNotSubmitted;
    }

    PGPU_RESP_MAP_INFO response = static_cast<PGPU_RESP_MAP_INFO>(m_pBuf->AllocateMemory(sizeof(GPU_RESP_MAP_INFO)));
    if (response == NULL)
    {
        EndSynchronousRequest();
        return VioGpuHostContextNotSubmitted;
    }

    PGPU_VBUFFER vbuf = NULL;
    PGPU_CMD_RESOURCE_MAP_BLOB command = static_cast<PGPU_CMD_RESOURCE_MAP_BLOB>(AllocCmdResp(&vbuf,
                                                                                              sizeof(GPU_CMD_RESOURCE_MAP_BLOB),
                                                                                              response,
                                                                                              sizeof(GPU_RESP_MAP_INFO)));
    if (command == NULL)
    {
        m_pBuf->FreeMemory(response);
        EndSynchronousRequest();
        return VioGpuHostContextNotSubmitted;
    }
    RtlZeroMemory(command, sizeof(*command));
    command->hdr.type = VIRTIO_GPU_CMD_RESOURCE_MAP_BLOB;
    command->resource_id = resource_id;
    command->offset = offset;

    BOOLEAN releaseBuffer = TRUE;
    BOOLEAN submitted = FALSE;
    BOOLEAN completed = SubmitSynchronousLocked(vbuf, &releaseBuffer, &submitted);
    VIOGPU_HOST_CONTEXT_RESULT result = VioGpuHostContextUnknown;
    if (!submitted)
    {
        result = VioGpuHostContextNotSubmitted;
    }
    else if (completed && vbuf->response_size == sizeof(GPU_RESP_MAP_INFO))
    {
        PGPU_CTRL_HDR header = &response->hdr;
        const BOOLEAN plain = header->flags == 0 && header->fence_id == 0 && header->ctx_id == 0 &&
                              header->ring_idx == 0 && header->padding[0] == 0 && header->padding[1] == 0 &&
                              header->padding[2] == 0 && response->padding == 0;
        result = plain && header->type == VIRTIO_GPU_RESP_OK_MAP_INFO ? VioGpuHostContextConfirmed
                                                                       : VioGpuHostContextUnknown;
        if (result == VioGpuHostContextUnknown)
        {
            PoisonSynchronousRequests();
        }
    }
    else if (completed && vbuf->response_size == sizeof(GPU_CTRL_HDR) &&
             IsPlainControlErrorResponse(reinterpret_cast<PGPU_CTRL_HDR>(response)))
    {
        result = VioGpuHostContextRejected;
    }
    else if (completed)
    {
        PoisonSynchronousRequests();
    }
    if (releaseBuffer)
    {
        ReleaseBuffer(vbuf);
    }
    EndSynchronousRequest();
    return result;
}

VIOGPU_HOST_CONTEXT_RESULT CtrlQueue::UnmapBlobSynchronous(UINT resource_id)
{
    PAGED_CODE();

    if (!IsStandard2DResourceId(resource_id))
    {
        RecordFirstSynchronousAdmission(VioGpuSynchronousAdmissionResourceId, STATUS_DEVICE_NOT_READY,
                                       reinterpret_cast<ULONG_PTR>(_ReturnAddress()));
        return VioGpuHostContextNotSubmitted;
    }
    if (!BeginSynchronousRequest())
    {
        return VioGpuHostContextNotSubmitted;
    }

    PGPU_VBUFFER vbuf = NULL;
    PGPU_CMD_RESOURCE_UNMAP_BLOB command = static_cast<PGPU_CMD_RESOURCE_UNMAP_BLOB>(AllocCmd(&vbuf,
                                                                                                sizeof(*command)));
    if (command == NULL)
    {
        RecordFirstSynchronousAdmission(VioGpuSynchronousAdmissionCommandAllocation, STATUS_INSUFFICIENT_RESOURCES,
                                       reinterpret_cast<ULONG_PTR>(_ReturnAddress()));
        EndSynchronousRequest();
        return VioGpuHostContextNotSubmitted;
    }
    RtlZeroMemory(command, sizeof(*command));
    command->hdr.type = VIRTIO_GPU_CMD_RESOURCE_UNMAP_BLOB;
    command->resource_id = resource_id;

    VIOGPU_HOST_CONTEXT_RESULT result = SubmitSynchronousNoDataLocked(vbuf);
    EndSynchronousRequest();
    return result;
}

VIOGPU_HOST_CONTEXT_RESULT CtrlQueue::DetachBackingSynchronous(UINT resource_id)
{
    PAGED_CODE();

    if (!IsStandard2DResourceId(resource_id) || !BeginSynchronousRequest())
    {
        return VioGpuHostContextNotSubmitted;
    }

    PGPU_VBUFFER vbuf = NULL;
    PGPU_RES_DETACH_BACKING command = static_cast<PGPU_RES_DETACH_BACKING>(AllocCmd(&vbuf, sizeof(*command)));
    if (command == NULL)
    {
        EndSynchronousRequest();
        return VioGpuHostContextNotSubmitted;
    }
    RtlZeroMemory(command, sizeof(*command));
    command->hdr.type = VIRTIO_GPU_CMD_RESOURCE_DETACH_BACKING;
    command->resource_id = resource_id;

    VIOGPU_HOST_CONTEXT_RESULT result = SubmitSynchronousNoDataLocked(vbuf);
    EndSynchronousRequest();
    return result;
}

VIOGPU_HOST_CONTEXT_RESULT CtrlQueue::UnrefResourceSynchronous(UINT resource_id)
{
    PAGED_CODE();

    if (!IsStandard2DResourceId(resource_id))
    {
        RecordFirstSynchronousAdmission(VioGpuSynchronousAdmissionResourceId, STATUS_DEVICE_NOT_READY,
                                       reinterpret_cast<ULONG_PTR>(_ReturnAddress()));
        return VioGpuHostContextNotSubmitted;
    }
    if (!BeginSynchronousRequest())
    {
        return VioGpuHostContextNotSubmitted;
    }

    PGPU_VBUFFER vbuf = NULL;
    PGPU_RES_UNREF command = static_cast<PGPU_RES_UNREF>(AllocCmd(&vbuf, sizeof(*command)));
    if (command == NULL)
    {
        RecordFirstSynchronousAdmission(VioGpuSynchronousAdmissionCommandAllocation, STATUS_INSUFFICIENT_RESOURCES,
                                       reinterpret_cast<ULONG_PTR>(_ReturnAddress()));
        EndSynchronousRequest();
        return VioGpuHostContextNotSubmitted;
    }
    RtlZeroMemory(command, sizeof(*command));
    command->hdr.type = VIRTIO_GPU_CMD_RESOURCE_UNREF;
    command->resource_id = resource_id;

    VIOGPU_HOST_CONTEXT_RESULT result = SubmitSynchronousNoDataLocked(vbuf);
    EndSynchronousRequest();
    return result;
}

PAGED_CODE_SEG_END

VIOGPU_HOST_CONTEXT_RESULT CtrlQueue::SetScanoutSynchronous(UINT scanout_id,
                                                            UINT resource_id,
                                                            UINT width,
                                                            UINT height,
                                                            UINT x,
                                                            UINT y)
{
    BOOLEAN disable = resource_id == 0 && width == 0 && height == 0 && x == 0 && y == 0;
    if (scanout_id >= VIRTIO_GPU_MAX_SCANOUTS ||
        (!disable && (!IsStandard2DResourceId(resource_id) || !IsValid2DRectangle(width, height, x, y))) ||
        !BeginSynchronousRequest())
    {
        return VioGpuHostContextNotSubmitted;
    }

    PGPU_VBUFFER vbuf = NULL;
    PGPU_SET_SCANOUT command = static_cast<PGPU_SET_SCANOUT>(AllocCmd(&vbuf, sizeof(*command)));
    if (command == NULL)
    {
        EndSynchronousRequest();
        return VioGpuHostContextNotSubmitted;
    }
    RtlZeroMemory(command, sizeof(*command));
    command->hdr.type = VIRTIO_GPU_CMD_SET_SCANOUT;
    command->resource_id = resource_id;
    command->scanout_id = scanout_id;
    command->r.width = width;
    command->r.height = height;
    command->r.x = x;
    command->r.y = y;

    VIOGPU_HOST_CONTEXT_RESULT result = SubmitSynchronousNoDataLocked(vbuf);
    EndSynchronousRequest();
    return result;
}

VIOGPU_HOST_CONTEXT_RESULT CtrlQueue::SetScanoutBlobSynchronous(UINT scanout_id,
                                                                UINT resource_id,
                                                                const VIOGPU_PRIMARY_SCANOUT_LAYOUT *layout,
                                                                BOOLEAN nativeResource)
{
    const BOOLEAN resourceIdValid = nativeResource ? IsNativeResourceId(resource_id)
                                                   : IsStandard2DResourceId(resource_id);
    if (layout == NULL || scanout_id >= VIRTIO_GPU_MAX_SCANOUTS || !resourceIdValid ||
        (layout->Format != VIRTIO_GPU_FORMAT_B8G8R8A8_UNORM && layout->Format != VIRTIO_GPU_FORMAT_B8G8R8X8_UNORM &&
         layout->Format != VIRTIO_GPU_FORMAT_R8G8B8A8_UNORM) ||
        !VioGpuGuestScanoutBoundsValid(layout->Width, layout->Height, layout->Stride, layout->BackingSize) ||
        !BeginSynchronousRequest())
    {
        return VioGpuHostContextNotSubmitted;
    }
    PGPU_VBUFFER vbuf = NULL;
    PGPU_CMD_SET_SCANOUT_BLOB command = static_cast<PGPU_CMD_SET_SCANOUT_BLOB>(AllocCmd(&vbuf, sizeof(*command)));
    if (command == NULL)
    {
        EndSynchronousRequest();
        return VioGpuHostContextNotSubmitted;
    }
    RtlZeroMemory(command, sizeof(*command));
    command->hdr.type = VIRTIO_GPU_CMD_SET_SCANOUT_BLOB;
    command->resource_id = resource_id;
    command->scanout_id = scanout_id;
    command->r.width = command->width = layout->Width;
    command->r.height = command->height = layout->Height;
    command->format = layout->Format;
    command->strides[0] = layout->Stride;
    const VIOGPU_HOST_CONTEXT_RESULT result = SubmitSynchronousNoDataLocked(vbuf);
    EndSynchronousRequest();
    return result;
}

PAGED_CODE_SEG_BEGIN

VIOGPU_HOST_CONTEXT_RESULT CtrlQueue::TransferToHost2DSynchronous(UINT resource_id,
                                                                  ULONGLONG offset,
                                                                  UINT width,
                                                                  UINT height,
                                                                  UINT x,
                                                                  UINT y)
{
    PAGED_CODE();

    if (!IsStandard2DResourceId(resource_id) || !IsValid2DRectangle(width, height, x, y) || !BeginSynchronousRequest())
    {
        return VioGpuHostContextNotSubmitted;
    }

    PGPU_VBUFFER vbuf = NULL;
    PGPU_RES_TRANSF_TO_HOST_2D command = static_cast<PGPU_RES_TRANSF_TO_HOST_2D>(AllocCmd(&vbuf, sizeof(*command)));
    if (command == NULL)
    {
        EndSynchronousRequest();
        return VioGpuHostContextNotSubmitted;
    }
    RtlZeroMemory(command, sizeof(*command));
    command->hdr.type = VIRTIO_GPU_CMD_TRANSFER_TO_HOST_2D;
    command->resource_id = resource_id;
    command->offset = offset;
    command->r.width = width;
    command->r.height = height;
    command->r.x = x;
    command->r.y = y;

    VIOGPU_HOST_CONTEXT_RESULT result = SubmitSynchronousNoDataLocked(vbuf);
    EndSynchronousRequest();
    return result;
}

VIOGPU_HOST_CONTEXT_RESULT CtrlQueue::FlushResourceSynchronous(UINT resource_id,
                                                               UINT width,
                                                               UINT height,
                                                               UINT x,
                                                               UINT y,
                                                               BOOLEAN nativeResource)
{
    PAGED_CODE();

    const BOOLEAN resourceIdValid = nativeResource ? IsNativeResourceId(resource_id)
                                                   : IsStandard2DResourceId(resource_id);
    if (!resourceIdValid || !IsValid2DRectangle(width, height, x, y) || !BeginSynchronousRequest())
    {
        return VioGpuHostContextNotSubmitted;
    }

    PGPU_VBUFFER vbuf = NULL;
    PGPU_RES_FLUSH command = static_cast<PGPU_RES_FLUSH>(AllocCmd(&vbuf, sizeof(*command)));
    if (command == NULL)
    {
        EndSynchronousRequest();
        return VioGpuHostContextNotSubmitted;
    }
    RtlZeroMemory(command, sizeof(*command));
    command->hdr.type = VIRTIO_GPU_CMD_RESOURCE_FLUSH;
    command->resource_id = resource_id;
    command->r.width = width;
    command->r.height = height;
    command->r.x = x;
    command->r.y = y;

    VIOGPU_HOST_CONTEXT_RESULT result = SubmitSynchronousNoDataLocked(vbuf);
    EndSynchronousRequest();
    return result;
}

BOOLEAN CtrlQueue::QueryScanoutGeometry(VIOGPU_SCANOUT_GEOMETRY_RESPONSE *caps, BOOLEAN negotiated)
{
    PAGED_CODE();
    if (caps == NULL)
        return FALSE;
    RtlZeroMemory(caps, sizeof(*caps));
    if (!negotiated || m_pBuf == NULL || KeGetCurrentIrql() != PASSIVE_LEVEL || !BeginSynchronousRequest())
        return FALSE;
    auto response = static_cast<VIOGPU_SCANOUT_GEOMETRY_RESPONSE *>(m_pBuf->AllocateMemory(sizeof(*caps)));
    if (response == NULL)
    {
        EndSynchronousRequest();
        return FALSE;
    }
    PGPU_VBUFFER vbuf = NULL;
    auto command = static_cast<VIOGPU_QUERY_SCANOUT_GEOMETRY *>(
        AllocCmdResp(&vbuf, sizeof(VIOGPU_QUERY_SCANOUT_GEOMETRY), response, sizeof(*caps)));
    if (command == NULL)
    {
        m_pBuf->FreeMemory(response);
        EndSynchronousRequest();
        return FALSE;
    }
    RtlZeroMemory(command, sizeof(*command));
    RtlZeroMemory(response, sizeof(*response));
    command->Header.Type = VIRTIO_GPU_CMD_QUERY_SCANOUT_GEOMETRY;
    BOOLEAN releaseBuffer = TRUE;
    const BOOLEAN success = SubmitSynchronousLocked(vbuf, &releaseBuffer) &&
                            VioGpuScanoutGeometryResponseValid(response, vbuf->response_size);
    if (success)
        *caps = *response;
    if (releaseBuffer)
        ReleaseBuffer(vbuf);
    EndSynchronousRequest();
    return success;
}

BOOLEAN CtrlQueue::QueryScanoutProfile(VIOGPU_SCANOUT_PROFILE_RESPONSE *caps, BOOLEAN negotiated)
{
    PAGED_CODE();
    if (caps == NULL)
        return FALSE;
    RtlZeroMemory(caps, sizeof(*caps));
    if (!negotiated || m_pBuf == NULL || KeGetCurrentIrql() != PASSIVE_LEVEL || !BeginSynchronousRequest())
        return FALSE;
    auto response = static_cast<VIOGPU_SCANOUT_PROFILE_RESPONSE *>(m_pBuf->AllocateMemory(sizeof(*caps)));
    if (response == NULL)
    {
        EndSynchronousRequest();
        return FALSE;
    }
    PGPU_VBUFFER vbuf = NULL;
    auto command = static_cast<VIOGPU_QUERY_SCANOUT_PROFILE *>(
        AllocCmdResp(&vbuf, sizeof(VIOGPU_QUERY_SCANOUT_PROFILE), response, sizeof(*caps)));
    if (command == NULL)
    {
        m_pBuf->FreeMemory(response);
        EndSynchronousRequest();
        return FALSE;
    }
    RtlZeroMemory(command, sizeof(*command));
    RtlZeroMemory(response, sizeof(*response));
    command->Header.Type = VIRTIO_GPU_CMD_QUERY_SCANOUT_PROFILE;
    BOOLEAN releaseBuffer = TRUE;
    const BOOLEAN success = SubmitSynchronousLocked(vbuf, &releaseBuffer) &&
                            VioGpuScanoutProfileResponseValid(response, vbuf->response_size);
    if (success)
        *caps = *response;
    if (releaseBuffer)
        ReleaseBuffer(vbuf);
    EndSynchronousRequest();
    return success;
}

VIOGPU_HOST_CONTEXT_RESULT CtrlQueue::ConfigureScanoutProfile(const VIOGPU_SCANOUT_GEOMETRY *geometry,
                                                             const VIOGPU_SCANOUT_PROFILE_RESPONSE *profile,
                                                             BOOLEAN negotiated)
{
    PAGED_CODE();
    /* Validate the queried host reset independently from local allocation
     * reset. The host rechecks these preference tokens atomically at commit. */
    if (!negotiated || !VioGpuScanoutProfileResponseValid(profile, sizeof(*profile)) ||
        !VioGpuScanoutProfileMatches(&profile->Profile, geometry) ||
        profile->HostResetGeneration != geometry->HostResetGeneration || m_pBuf == NULL ||
        KeGetCurrentIrql() != PASSIVE_LEVEL || !BeginSynchronousRequest())
        return VioGpuHostContextNotSubmitted;
    PGPU_VBUFFER vbuf = NULL;
    auto command = static_cast<VIOGPU_CONFIGURE_SCANOUT_PROFILE *>(
        AllocCmd(&vbuf, sizeof(VIOGPU_CONFIGURE_SCANOUT_PROFILE)));
    if (command == NULL)
    {
        EndSynchronousRequest();
        return VioGpuHostContextNotSubmitted;
    }
    RtlZeroMemory(command, sizeof(*command));
    command->Header.Type = VIRTIO_GPU_CMD_CONFIGURE_SCANOUT_PROFILE;
    command->Geometry = *geometry;
    command->EndpointGeneration = profile->Profile.EndpointGeneration;
    command->ProfileGeneration = profile->Profile.ProfileGeneration;
    const auto result = SubmitSynchronousNoDataLocked(vbuf);
    EndSynchronousRequest();
    return result;
}

VIOGPU_HOST_CONTEXT_RESULT CtrlQueue::ConfigureScanoutGeometry(const VIOGPU_SCANOUT_GEOMETRY *geometry,
                                                              BOOLEAN negotiated)
{
    PAGED_CODE();
    if (!negotiated || !VioGpuScanoutGeometryValid(geometry) || m_pBuf == NULL ||
        KeGetCurrentIrql() != PASSIVE_LEVEL || !BeginSynchronousRequest())
        return VioGpuHostContextNotSubmitted;
    PGPU_VBUFFER vbuf = NULL;
    auto command = static_cast<VIOGPU_CONFIGURE_SCANOUT_GEOMETRY *>(
        AllocCmd(&vbuf, sizeof(VIOGPU_CONFIGURE_SCANOUT_GEOMETRY)));
    if (command == NULL)
    {
        EndSynchronousRequest();
        return VioGpuHostContextNotSubmitted;
    }
    RtlZeroMemory(command, sizeof(*command));
    command->Header.Type = VIRTIO_GPU_CMD_CONFIGURE_SCANOUT_GEOMETRY;
    command->Geometry = *geometry;
    const auto result = SubmitSynchronousNoDataLocked(vbuf);
    EndSynchronousRequest();
    return result;
}

VIOGPU_HOST_CONTEXT_RESULT CtrlQueue::BindScanoutGeometry(UINT resourceId,
                                                         const VIOGPU_SCANOUT_GEOMETRY *geometry,
                                                         BOOLEAN negotiated)
{
    PAGED_CODE();
    if (!negotiated || !IsStandard2DResourceId(resourceId) || !VioGpuScanoutGeometryValid(geometry) ||
        m_pBuf == NULL || KeGetCurrentIrql() != PASSIVE_LEVEL || !BeginSynchronousRequest())
        return VioGpuHostContextNotSubmitted;
    PGPU_VBUFFER vbuf = NULL;
    auto command = static_cast<VIOGPU_BIND_SCANOUT_GEOMETRY *>(
        AllocCmd(&vbuf, sizeof(VIOGPU_BIND_SCANOUT_GEOMETRY)));
    if (command == NULL)
    {
        EndSynchronousRequest();
        return VioGpuHostContextNotSubmitted;
    }
    RtlZeroMemory(command, sizeof(*command));
    command->Header.Type = VIRTIO_GPU_CMD_BIND_SCANOUT_GEOMETRY;
    command->ResourceId = resourceId;
    command->HostResetGeneration = geometry->HostResetGeneration;
    command->ModeGeneration = geometry->ModeGeneration;
    const auto result = SubmitSynchronousNoDataLocked(vbuf);
    EndSynchronousRequest();
    return result;
}

BOOLEAN CtrlQueue::QueryDisplayColor(_Out_ VIOGPU_DISPLAY_COLOR_RESPONSE *caps)
{
    PAGED_CODE();
    if (caps == NULL || m_pBuf == NULL || KeGetCurrentIrql() != PASSIVE_LEVEL)
    {
        return FALSE;
    }
    RtlZeroMemory(caps, sizeof(*caps));
    if (!BeginSynchronousRequest())
    {
        return FALSE;
    }
    auto response = static_cast<VIOGPU_DISPLAY_COLOR_RESPONSE *>(m_pBuf->AllocateMemory(sizeof(*caps)));
    if (response == NULL)
    {
        EndSynchronousRequest();
        return FALSE;
    }
    PGPU_VBUFFER vbuf = NULL;
    auto command = static_cast<VIOGPU_GET_DISPLAY_COLOR *>(AllocCmdResp(&vbuf,
                                                                        sizeof(VIOGPU_GET_DISPLAY_COLOR),
                                                                        response,
                                                                        sizeof(*caps)));
    if (command == NULL)
    {
        m_pBuf->FreeMemory(response);
        EndSynchronousRequest();
        return FALSE;
    }
    RtlZeroMemory(command, sizeof(*command));
    command->hdr.type = VIOGPU_CMD_GET_DISPLAY_COLOR;
    command->magic = VIOGPU_DISPLAY_COLOR_MAGIC;
    command->version = VIOGPU_DISPLAY_COLOR_VERSION;
    command->size = sizeof(*command);
    BOOLEAN releaseBuffer = TRUE;
    BOOLEAN success = SubmitSynchronousLocked(vbuf, &releaseBuffer) && vbuf->response_size == sizeof(*caps) &&
                      IsPlainControlResponse(reinterpret_cast<GPU_CTRL_HDR *>(&response->query.hdr),
                                             VIOGPU_RESP_DISPLAY_COLOR) &&
                      response->query.magic == VIOGPU_DISPLAY_COLOR_MAGIC &&
                      response->query.version == VIOGPU_DISPLAY_COLOR_VERSION &&
                      response->query.size == sizeof(*caps) && response->query.scanout_id == 0 &&
                      response->reserved == 0 && response->generation != 0 &&
                      (response->observed_hdr_types & ~3U) == 0 &&
                      (response->usable_hdr_types & ~response->observed_hdr_types) == 0;
    if (success)
    {
        *caps = *response;
    }
    if (releaseBuffer)
    {
        ReleaseBuffer(vbuf);
    }
    EndSynchronousRequest();
    return success;
}

VIOGPU_HOST_CONTEXT_RESULT CtrlQueue::SetResourceColor(_In_ const VIOGPU_SET_RESOURCE_COLOR *color)
{
    PAGED_CODE();
    if (color == NULL || KeGetCurrentIrql() != PASSIVE_LEVEL || !IsStandard2DResourceId(color->resource_id) ||
        color->query.scanout_id != 0 || color->generation == 0 || color->has_static_metadata > 1 ||
        (color->encoding != VIOGPU_DISPLAY_COLOR_PQ && color->encoding != VIOGPU_DISPLAY_COLOR_HLG) ||
        (color->format != VIOGPU_DISPLAY_FORMAT_AB30 && color->format != VIOGPU_DISPLAY_FORMAT_AR30) ||
        !BeginSynchronousRequest())
    {
        return VioGpuHostContextNotSubmitted;
    }
    PGPU_VBUFFER vbuf = NULL;
    // Only the fixed query belongs in the 96-byte inline command. The rest is
    // an owned descriptor payload, retained by VBUFFER through completion/reset.
    auto command = static_cast<VIOGPU_GET_DISPLAY_COLOR *>(AllocCmd(&vbuf, sizeof(color->query)));
    if (command == NULL)
    {
        EndSynchronousRequest();
        return VioGpuHostContextNotSubmitted;
    }
    const UINT payloadSize = sizeof(*color) - sizeof(color->query);
    vbuf->data_buf = static_cast<char *>(m_pBuf->AllocateMemory(payloadSize));
    if (vbuf->data_buf == NULL)
    {
        ReleaseBuffer(vbuf);
        EndSynchronousRequest();
        return VioGpuHostContextNotSubmitted;
    }
    vbuf->data_size = payloadSize;
    RtlCopyMemory(vbuf->data_buf, reinterpret_cast<const BYTE *>(color) + sizeof(color->query), payloadSize);
    RtlZeroMemory(command, sizeof(*command));
    command->hdr.type = VIOGPU_CMD_SET_RESOURCE_COLOR;
    command->magic = VIOGPU_DISPLAY_COLOR_MAGIC;
    command->version = VIOGPU_DISPLAY_COLOR_VERSION;
    command->size = sizeof(*color);
    VIOGPU_HOST_CONTEXT_RESULT result = SubmitSynchronousNoDataLocked(vbuf);
    EndSynchronousRequest();
    return result;
}

VIOGPU_HOST_CONTEXT_RESULT CtrlQueue::SetTargetTransform(ULONGLONG generation,
                                                         const VIOGPU_DISPLAY_TRANSFORM *transform)
{
    PAGED_CODE();
    if (KeGetCurrentIrql() != PASSIVE_LEVEL || generation == 0 || !VioGpuValidDisplayTransform(transform) ||
        !BeginSynchronousRequest())
    {
        return VioGpuHostContextNotSubmitted;
    }
    PGPU_VBUFFER vbuf = NULL;
    auto command = static_cast<VIOGPU_SET_TARGET_TRANSFORM *>(AllocCmd(&vbuf, sizeof(VIOGPU_SET_TARGET_TRANSFORM)));
    if (command == NULL)
    {
        EndSynchronousRequest();
        return VioGpuHostContextNotSubmitted;
    }
    vbuf->data_buf = m_pBuf->AllocateMemory(sizeof(*transform));
    if (vbuf->data_buf == NULL)
    {
        ReleaseBuffer(vbuf);
        EndSynchronousRequest();
        return VioGpuHostContextNotSubmitted;
    }
    vbuf->data_size = sizeof(*transform);
    RtlCopyMemory(vbuf->data_buf, transform, sizeof(*transform));
    RtlZeroMemory(command, sizeof(*command));
    command->query.hdr.type = VIOGPU_CMD_SET_TARGET_TRANSFORM;
    command->query.magic = VIOGPU_DISPLAY_COLOR_MAGIC;
    command->query.version = VIOGPU_DISPLAY_COLOR_VERSION;
    command->query.size = sizeof(*command) + sizeof(*transform);
    command->generation = generation;
    const auto result = SubmitSynchronousNoDataLocked(vbuf);
    EndSynchronousRequest();
    return result;
}

BOOLEAN CtrlQueue::QueryCapsetInfo(UINT capset_index, PGPU_RESP_CAPSET_INFO capset_info)
{
    PAGED_CODE();

    if (capset_info == NULL || m_pBuf == NULL)
    {
        return FALSE;
    }
    RtlZeroMemory(capset_info, sizeof(*capset_info));
    if (!BeginSynchronousRequest())
    {
        return FALSE;
    }

    PGPU_RESP_CAPSET_INFO response = static_cast<PGPU_RESP_CAPSET_INFO>(m_pBuf->AllocateMemory(sizeof(GPU_RESP_CAPSET_INFO)));
    if (response == NULL)
    {
        EndSynchronousRequest();
        return FALSE;
    }

    PGPU_VBUFFER vbuf = NULL;
    PGPU_CMD_GET_CAPSET_INFO command = static_cast<PGPU_CMD_GET_CAPSET_INFO>(AllocCmdResp(&vbuf,
                                                                                          sizeof(GPU_CMD_GET_CAPSET_INFO),
                                                                                          response,
                                                                                          sizeof(GPU_RESP_CAPSET_INFO)));
    if (command == NULL)
    {
        m_pBuf->FreeMemory(response);
        EndSynchronousRequest();
        return FALSE;
    }

    RtlZeroMemory(command, sizeof(*command));
    command->hdr.type = VIRTIO_GPU_CMD_GET_CAPSET_INFO;
    command->capset_index = capset_index;

    BOOLEAN releaseBuffer = TRUE;
    BOOLEAN success = SubmitSynchronousLocked(vbuf, &releaseBuffer) &&
                      vbuf->response_size == sizeof(GPU_RESP_CAPSET_INFO) &&
                      IsPlainControlResponse(&response->hdr, VIRTIO_GPU_RESP_OK_CAPSET_INFO) && response->padding == 0;
    if (success)
    {
        *capset_info = *response;
    }
    if (releaseBuffer)
    {
        ReleaseBuffer(vbuf);
    }
    EndSynchronousRequest();
    return success;
}

BOOLEAN CtrlQueue::QueryCapset(UINT capset_id, UINT capset_version, UINT capset_size, PGPU_CAPSET_DRM capset)
{
    PAGED_CODE();

    const UINT requiredSize = FIELD_OFFSET(GPU_CAPSET_DRM, msm.va_size) + sizeof(capset->msm.va_size);
    if (capset == NULL || m_pBuf == NULL || capset_size < requiredSize ||
        capset_size > PAGE_SIZE - sizeof(GPU_CTRL_HDR))
    {
        return FALSE;
    }
    RtlZeroMemory(capset, sizeof(*capset));
    if (!BeginSynchronousRequest())
    {
        return FALSE;
    }

    UINT responseSize = sizeof(GPU_CTRL_HDR) + capset_size;
    PGPU_CTRL_HDR response = static_cast<PGPU_CTRL_HDR>(m_pBuf->AllocateMemory(responseSize));
    if (response == NULL)
    {
        EndSynchronousRequest();
        return FALSE;
    }

    PGPU_VBUFFER vbuf = NULL;
    PGPU_CMD_GET_CAPSET command = static_cast<PGPU_CMD_GET_CAPSET>(AllocCmdResp(&vbuf,
                                                                                sizeof(GPU_CMD_GET_CAPSET),
                                                                                response,
                                                                                responseSize));
    if (command == NULL)
    {
        m_pBuf->FreeMemory(response);
        EndSynchronousRequest();
        return FALSE;
    }

    RtlZeroMemory(command, sizeof(*command));
    command->hdr.type = VIRTIO_GPU_CMD_GET_CAPSET;
    command->capset_id = capset_id;
    command->capset_version = capset_version;

    BOOLEAN releaseBuffer = TRUE;
    BOOLEAN success = SubmitSynchronousLocked(vbuf, &releaseBuffer) && vbuf->response_size == responseSize &&
                      IsPlainControlResponse(response, VIRTIO_GPU_RESP_OK_CAPSET);
    if (success)
    {
        RtlZeroMemory(capset, sizeof(*capset));
        RtlCopyMemory(capset,
                      reinterpret_cast<PUCHAR>(response) + sizeof(*response),
                      min((SIZE_T)capset_size, sizeof(*capset)));
    }
    if (releaseBuffer)
    {
        ReleaseBuffer(vbuf);
    }
    EndSynchronousRequest();
    return success;
}

void CtrlQueue::GetLastNativeContextResponseDiagnostic(_Out_ PVIOGPU_HOST_CONTEXT_RESPONSE_DIAGNOSTIC diagnostic) const
{
    if (diagnostic != NULL)
    {
        RtlCopyMemory(diagnostic, &m_LastNativeContextResponseDiagnostic, sizeof(*diagnostic));
    }
}

void CtrlQueue::GetLastNativeMapResponseDiagnostic(_Out_ PVIOGPU_NATIVE_MAP_RESPONSE_DIAGNOSTIC diagnostic) const
{
    if (diagnostic != NULL)
    {
        RtlCopyMemory(diagnostic, &m_LastNativeMapResponseDiagnostic, sizeof(*diagnostic));
    }
}

VIOGPU_HOST_CONTEXT_RESULT CtrlQueue::CreateNativeContext(UINT context_id,
                                                          _Out_opt_ PVIOGPU_HOST_CONTEXT_RESPONSE_DIAGNOSTIC diagnostic)
{
    PAGED_CODE();

    VIOGPU_HOST_CONTEXT_RESPONSE_DIAGNOSTIC captured = {};
    PVIOGPU_HOST_CONTEXT_RESPONSE_DIAGNOSTIC output = diagnostic != NULL ? diagnostic : &captured;
    RtlZeroMemory(&m_LastNativeContextResponseDiagnostic, sizeof(m_LastNativeContextResponseDiagnostic));
    RtlZeroMemory(output, sizeof(*output));
    output->Validation = VioGpuHostResponseNotSubmitted;
    RtlCopyMemory(&m_LastNativeContextResponseDiagnostic, output, sizeof(m_LastNativeContextResponseDiagnostic));

    if (context_id == 0)
    {
        return VioGpuHostContextNotSubmitted;
    }
    if (!BeginNativeSynchronousRequest())
    {
        return VioGpuHostContextNotSubmitted;
    }

    PGPU_VBUFFER vbuf = NULL;
    PGPU_CMD_CTX_CREATE command = static_cast<PGPU_CMD_CTX_CREATE>(AllocCmd(&vbuf, sizeof(GPU_CMD_CTX_CREATE)));
    if (command == NULL)
    {
        EndNativeSynchronousRequest();
        return VioGpuHostContextNotSubmitted;
    }

    static const UCHAR contextName[] = "viogpu-wddm";
    RtlZeroMemory(command, sizeof(*command));
    command->hdr.type = VIRTIO_GPU_CMD_CTX_CREATE;
    command->hdr.ctx_id = context_id;
    command->nlen = sizeof(contextName) - 1;
    command->context_init = VIRTIO_GPU_CAPSET_DRM & VIRTIO_GPU_CONTEXT_INIT_CAPSET_ID_MASK;
    RtlCopyMemory(command->debug_name, contextName, sizeof(contextName) - 1);

    BOOLEAN releaseBuffer = TRUE;
    BOOLEAN submitted = FALSE;
    BOOLEAN completed = SubmitNativeSynchronousLocked(vbuf, &releaseBuffer, &submitted);
    PGPU_CTRL_HDR response = reinterpret_cast<PGPU_CTRL_HDR>(vbuf->resp_buf);
    output->ResponseSize = vbuf->response_size;
    output->Submitted = submitted;
    output->Completed = completed;
    if (completed && vbuf->response_size >= sizeof(GPU_CTRL_HDR) && response != NULL)
    {
        output->Type = response->type;
        output->Flags = response->flags;
        output->FenceId = response->fence_id;
        output->ContextId = response->ctx_id;
        output->RingIndex = response->ring_idx;
        RtlCopyMemory(output->Padding, response->padding, sizeof(output->Padding));
    }
    VIOGPU_HOST_CONTEXT_RESULT result = VioGpuHostContextUnknown;
    output->Validation = VioGpuValidatePlainControlResponse(output->ResponseSize,
                                                            output->Submitted,
                                                            output->Completed,
                                                            output->Type,
                                                            output->Flags,
                                                            output->FenceId,
                                                            output->ContextId,
                                                            output->RingIndex,
                                                            output->Padding[0],
                                                            output->Padding[1],
                                                            output->Padding[2],
                                                            VIRTIO_GPU_RESP_OK_NODATA);
    if (output->Validation == VioGpuHostResponseNotSubmitted)
    {
        result = VioGpuHostContextNotSubmitted;
    }
    else if (output->Validation == VioGpuHostResponseConfirmed)
    {
        result = VioGpuHostContextConfirmed;
    }
    else if (output->Validation == VioGpuHostResponseRejected)
    {
        result = VioGpuHostContextRejected;
    }
    else
    {
        PoisonNativeSynchronousRequests();
    }
    RtlCopyMemory(&m_LastNativeContextResponseDiagnostic, output, sizeof(m_LastNativeContextResponseDiagnostic));
    if (releaseBuffer)
    {
        ReleaseBuffer(vbuf);
    }
    EndNativeSynchronousRequest();
    return result;
}

VIOGPU_HOST_CONTEXT_RESULT CtrlQueue::DestroyNativeContext(UINT context_id)
{
    PAGED_CODE();

    if (context_id == 0)
    {
        return VioGpuHostContextNotSubmitted;
    }
    if (!BeginNativeSynchronousRequest())
    {
        return VioGpuHostContextNotSubmitted;
    }

    PGPU_VBUFFER vbuf = NULL;
    PGPU_CMD_CTX_DESTROY command = static_cast<PGPU_CMD_CTX_DESTROY>(AllocCmd(&vbuf, sizeof(GPU_CMD_CTX_DESTROY)));
    if (command == NULL)
    {
        EndNativeSynchronousRequest();
        return VioGpuHostContextNotSubmitted;
    }

    RtlZeroMemory(command, sizeof(*command));
    command->hdr.type = VIRTIO_GPU_CMD_CTX_DESTROY;
    command->hdr.ctx_id = context_id;

    BOOLEAN releaseBuffer = TRUE;
    BOOLEAN submitted = FALSE;
    BOOLEAN completed = SubmitNativeSynchronousLocked(vbuf, &releaseBuffer, &submitted);
    PGPU_CTRL_HDR response = reinterpret_cast<PGPU_CTRL_HDR>(vbuf->resp_buf);
    VIOGPU_HOST_CONTEXT_RESULT result = VioGpuHostContextUnknown;
    if (!submitted)
    {
        result = VioGpuHostContextNotSubmitted;
    }
    else if (completed && vbuf->response_size == sizeof(GPU_CTRL_HDR))
    {
        if (IsPlainControlResponse(response, VIRTIO_GPU_RESP_OK_NODATA))
        {
            result = VioGpuHostContextConfirmed;
        }
        else if (IsPlainControlErrorResponse(response) && response->type == VIRTIO_GPU_RESP_ERR_INVALID_CONTEXT_ID)
        {
            result = VioGpuHostContextRejected;
        }
    }
    if (releaseBuffer)
    {
        ReleaseBuffer(vbuf);
    }
    EndNativeSynchronousRequest();
    return result;
}

VIOGPU_HOST_CONTEXT_RESULT CtrlQueue::CreateNativeControlBlob(UINT context_id, UINT resource_id)
{
    PAGED_CODE();

    if (context_id == 0 || !AdmitNativeResourceId(resource_id) || !BeginNativeSynchronousRequest())
    {
        return VioGpuHostContextNotSubmitted;
    }

    PGPU_VBUFFER vbuf = NULL;
    PGPU_CMD_RESOURCE_CREATE_BLOB command = static_cast<PGPU_CMD_RESOURCE_CREATE_BLOB>(AllocCmd(&vbuf,
                                                                                                sizeof(GPU_CMD_RESOURCE_CREATE_BLOB)));
    if (command == NULL)
    {
        EndNativeSynchronousRequest();
        return VioGpuHostContextNotSubmitted;
    }

    RtlZeroMemory(command, sizeof(*command));
    command->hdr.type = VIRTIO_GPU_CMD_RESOURCE_CREATE_BLOB;
    command->hdr.ctx_id = context_id;
    command->resource_id = resource_id;
    command->blob_mem = VIRTIO_GPU_BLOB_MEM_HOST3D;
    command->blob_flags = VIRTIO_GPU_BLOB_FLAG_USE_MAPPABLE;
    command->blob_id = 0;
    command->size = VIOGPU_NATIVE_CONTROL_BLOB_SIZE;

    BOOLEAN releaseBuffer = TRUE;
    BOOLEAN submitted = FALSE;
    BOOLEAN completed = SubmitNativeSynchronousLocked(vbuf, &releaseBuffer, &submitted);
    PGPU_CTRL_HDR response = reinterpret_cast<PGPU_CTRL_HDR>(vbuf->resp_buf);
    VIOGPU_HOST_CONTEXT_RESULT result = VioGpuHostContextUnknown;
    if (!submitted)
    {
        result = VioGpuHostContextNotSubmitted;
    }
    else if (completed && vbuf->response_size == sizeof(GPU_CTRL_HDR))
    {
        if (IsPlainControlResponse(response, VIRTIO_GPU_RESP_OK_NODATA))
        {
            result = VioGpuHostContextConfirmed;
        }
        else if (IsPlainControlErrorResponse(response))
        {
            result = VioGpuHostContextRejected;
        }
        else
        {
            PoisonNativeSynchronousRequests();
        }
    }
    else if (completed)
    {
        PoisonNativeSynchronousRequests();
    }
    if (releaseBuffer)
    {
        ReleaseBuffer(vbuf);
    }
    EndNativeSynchronousRequest();
    return result;
}

VIOGPU_HOST_CONTEXT_RESULT CtrlQueue::CreateNativeGuestBlob(UINT context_id,
                                                            UINT resource_id,
                                                            UINT blob_id,
                                                            ULONGLONG size,
                                                            UINT blob_flags,
                                                            const GPU_MEM_ENTRY *entries,
                                                            UINT entry_count)
{
    PAGED_CODE();

    const UINT validBlobFlags = VIRTIO_GPU_BLOB_FLAG_CREATE_GUEST_HANDLE | VIRTIO_GPU_BLOB_FLAG_USE_MAPPABLE;
    if (context_id == 0 || resource_id < VIOGPU_NATIVE_RESOURCE_ID_START || resource_id == MAXUINT || blob_id == 0 ||
        resource_id != blob_id || size == 0 || size > MAXULONG || (size & (PAGE_SIZE - 1)) != 0 ||
        (blob_flags & VIRTIO_GPU_BLOB_FLAG_CREATE_GUEST_HANDLE) == 0 || (blob_flags & ~validBlobFlags) != 0 ||
        entries == NULL || entry_count == 0 || entry_count > VIOGPU_MAX_BACKING_ENTRIES ||
        entry_count > MAXULONG / sizeof(GPU_MEM_ENTRY) || !BeginNativeSynchronousRequest())
    {
        return VioGpuHostContextNotSubmitted;
    }

    ULONGLONG entryBytes = 0;
    for (UINT index = 0; index < entry_count; ++index)
    {
        if (entries[index].addr == 0 || (entries[index].addr & (PAGE_SIZE - 1)) != 0 || entries[index].length == 0 ||
            (entries[index].length & (PAGE_SIZE - 1)) != 0 || entries[index].padding != 0 ||
            entries[index].addr > MAXULONGLONG - (entries[index].length - 1) || entryBytes > size ||
            entries[index].length > size - entryBytes)
        {
            EndNativeSynchronousRequest();
            return VioGpuHostContextNotSubmitted;
        }
        entryBytes += entries[index].length;
    }
    if (entryBytes != size)
    {
        EndNativeSynchronousRequest();
        return VioGpuHostContextNotSubmitted;
    }

    PGPU_VBUFFER vbuf = NULL;
    PGPU_CMD_RESOURCE_CREATE_BLOB command = static_cast<PGPU_CMD_RESOURCE_CREATE_BLOB>(AllocCmd(&vbuf,
                                                                                                sizeof(*command)));
    if (command == NULL)
    {
        EndNativeSynchronousRequest();
        return VioGpuHostContextNotSubmitted;
    }

    SIZE_T entriesSize = static_cast<SIZE_T>(entry_count) * sizeof(GPU_MEM_ENTRY);
    PGPU_MEM_ENTRY ownedEntries = static_cast<PGPU_MEM_ENTRY>(m_pBuf->AllocateMemory(entriesSize));
    if (ownedEntries == NULL)
    {
        ReleaseBuffer(vbuf);
        EndNativeSynchronousRequest();
        return VioGpuHostContextNotSubmitted;
    }
    RtlCopyMemory(ownedEntries, entries, entriesSize);

    RtlZeroMemory(command, sizeof(*command));
    command->hdr.type = VIRTIO_GPU_CMD_RESOURCE_CREATE_BLOB;
    command->hdr.ctx_id = context_id;
    command->resource_id = resource_id;
    command->blob_mem = VIRTIO_GPU_BLOB_MEM_HOST3D_GUEST;
    command->blob_flags = blob_flags;
    command->nr_entries = entry_count;
    command->blob_id = blob_id;
    command->size = size;
    vbuf->data_buf = ownedEntries;
    vbuf->data_size = static_cast<ULONG>(entriesSize);

    BOOLEAN releaseBuffer = TRUE;
    BOOLEAN submitted = FALSE;
    BOOLEAN completed = SubmitNativeSynchronousLocked(vbuf, &releaseBuffer, &submitted);
    PGPU_CTRL_HDR response = reinterpret_cast<PGPU_CTRL_HDR>(vbuf->resp_buf);
    VIOGPU_HOST_CONTEXT_RESULT result = VioGpuHostContextUnknown;
    if (!submitted)
    {
        result = VioGpuHostContextNotSubmitted;
    }
    else if (completed && vbuf->response_size == sizeof(GPU_CTRL_HDR))
    {
        if (IsPlainControlResponse(response, VIRTIO_GPU_RESP_OK_NODATA))
        {
            result = VioGpuHostContextConfirmed;
        }
        else if (IsPlainControlErrorResponse(response))
        {
            result = VioGpuHostContextRejected;
        }
        else
        {
            PoisonNativeSynchronousRequests();
        }
    }
    else if (completed)
    {
        PoisonNativeSynchronousRequests();
    }
    if (releaseBuffer)
    {
        ReleaseBuffer(vbuf);
    }
    EndNativeSynchronousRequest();
    return result;
}

VIOGPU_HOST_CONTEXT_RESULT CtrlQueue::MapNativeControlBlob(UINT resource_id, ULONGLONG offset)
{
    PAGED_CODE();

    VIOGPU_NATIVE_MAP_RESPONSE_DIAGNOSTIC captured = {};
    RtlZeroMemory(&m_LastNativeMapResponseDiagnostic, sizeof(m_LastNativeMapResponseDiagnostic));
    captured.Validation = VioGpuHostResponseNotSubmitted;
    RtlCopyMemory(&m_LastNativeMapResponseDiagnostic, &captured, sizeof(m_LastNativeMapResponseDiagnostic));

    if (!AdmitNativeResourceId(resource_id) || (offset & (PAGE_SIZE - 1)) != 0 || !BeginNativeSynchronousRequest())
    {
        return VioGpuHostContextNotSubmitted;
    }

    PGPU_RESP_MAP_INFO response = static_cast<PGPU_RESP_MAP_INFO>(m_pBuf->AllocateMemory(sizeof(GPU_RESP_MAP_INFO)));
    if (response == NULL)
    {
        EndNativeSynchronousRequest();
        return VioGpuHostContextNotSubmitted;
    }

    PGPU_VBUFFER vbuf = NULL;
    PGPU_CMD_RESOURCE_MAP_BLOB command = static_cast<PGPU_CMD_RESOURCE_MAP_BLOB>(AllocCmdResp(&vbuf,
                                                                                              sizeof(GPU_CMD_RESOURCE_MAP_BLOB),
                                                                                              response,
                                                                                              sizeof(GPU_RESP_MAP_INFO)));
    if (command == NULL)
    {
        m_pBuf->FreeMemory(response);
        EndNativeSynchronousRequest();
        return VioGpuHostContextNotSubmitted;
    }

    RtlZeroMemory(command, sizeof(*command));
    command->hdr.type = VIRTIO_GPU_CMD_RESOURCE_MAP_BLOB;
    command->resource_id = resource_id;
    command->offset = offset;

    BOOLEAN releaseBuffer = TRUE;
    BOOLEAN submitted = FALSE;
    BOOLEAN completed = SubmitNativeSynchronousLocked(vbuf, &releaseBuffer, &submitted);
    PGPU_CTRL_HDR header = reinterpret_cast<PGPU_CTRL_HDR>(&response->hdr);
    captured.ResponseSize = vbuf->response_size;
    captured.Submitted = submitted;
    captured.Completed = completed;
    if (completed && vbuf->response_size >= sizeof(GPU_CTRL_HDR) && header != NULL)
    {
        captured.Type = header->type;
        captured.Flags = header->flags;
        captured.FenceId = header->fence_id;
        captured.ContextId = header->ctx_id;
        captured.RingIndex = header->ring_idx;
        RtlCopyMemory(captured.HeaderPadding, header->padding, sizeof(captured.HeaderPadding));
    }
    if (completed && vbuf->response_size >= sizeof(GPU_RESP_MAP_INFO))
    {
        captured.MapInfo = response->map_info;
        captured.MapPadding = response->padding;
    }
    captured.Validation = VioGpuValidateMapInfoResponse(captured.ResponseSize,
                                                        captured.Submitted,
                                                        captured.Completed,
                                                        captured.Type,
                                                        captured.Flags,
                                                        captured.FenceId,
                                                        captured.ContextId,
                                                        captured.RingIndex,
                                                        captured.HeaderPadding[0],
                                                        captured.HeaderPadding[1],
                                                        captured.HeaderPadding[2],
                                                        captured.MapInfo,
                                                        captured.MapPadding);
    VIOGPU_HOST_CONTEXT_RESULT result = VioGpuHostContextUnknown;
    if (captured.Validation == VioGpuHostResponseNotSubmitted)
    {
        result = VioGpuHostContextNotSubmitted;
    }
    else if (captured.Validation == VioGpuHostResponseConfirmed)
    {
        result = VioGpuHostContextConfirmed;
    }
    else if (captured.Validation == VioGpuHostResponseRejected)
    {
        result = VioGpuHostContextRejected;
    }
    else if (completed)
    {
        PoisonNativeSynchronousRequests();
    }
    RtlCopyMemory(&m_LastNativeMapResponseDiagnostic, &captured, sizeof(m_LastNativeMapResponseDiagnostic));
    if (releaseBuffer)
    {
        ReleaseBuffer(vbuf);
    }
    EndNativeSynchronousRequest();
    return result;
}

VIOGPU_HOST_CONTEXT_RESULT CtrlQueue::UnmapNativeControlBlob(UINT resource_id)
{
    PAGED_CODE();

    if (!AdmitNativeResourceId(resource_id) || !BeginNativeSynchronousRequest())
    {
        return VioGpuHostContextNotSubmitted;
    }

    PGPU_VBUFFER vbuf = NULL;
    PGPU_CMD_RESOURCE_UNMAP_BLOB command = static_cast<PGPU_CMD_RESOURCE_UNMAP_BLOB>(AllocCmd(&vbuf,
                                                                                              sizeof(GPU_CMD_RESOURCE_UNMAP_BLOB)));
    if (command == NULL)
    {
        EndNativeSynchronousRequest();
        return VioGpuHostContextNotSubmitted;
    }

    RtlZeroMemory(command, sizeof(*command));
    command->hdr.type = VIRTIO_GPU_CMD_RESOURCE_UNMAP_BLOB;
    command->resource_id = resource_id;

    BOOLEAN releaseBuffer = TRUE;
    BOOLEAN submitted = FALSE;
    BOOLEAN completed = SubmitNativeSynchronousLocked(vbuf, &releaseBuffer, &submitted);
    PGPU_CTRL_HDR response = reinterpret_cast<PGPU_CTRL_HDR>(vbuf->resp_buf);
    VIOGPU_HOST_CONTEXT_RESULT result = VioGpuHostContextUnknown;
    if (!submitted)
    {
        result = VioGpuHostContextNotSubmitted;
    }
    else if (completed && vbuf->response_size == sizeof(GPU_CTRL_HDR) &&
             IsPlainControlResponse(response, VIRTIO_GPU_RESP_OK_NODATA))
    {
        result = VioGpuHostContextConfirmed;
    }
    else if (completed && vbuf->response_size == sizeof(GPU_CTRL_HDR) && IsPlainControlErrorResponse(response) &&
             response->type == VIRTIO_GPU_RESP_ERR_INVALID_RESOURCE_ID)
    {
        result = VioGpuHostContextRejected;
    }
    else if (completed)
    {
        PoisonNativeSynchronousRequests();
    }
    if (releaseBuffer)
    {
        ReleaseBuffer(vbuf);
    }
    EndNativeSynchronousRequest();
    return result;
}

VIOGPU_HOST_CONTEXT_RESULT CtrlQueue::UnrefNativeResource(UINT resource_id)
{
    PAGED_CODE();

    if (!AdmitNativeResourceId(resource_id) || !BeginNativeSynchronousRequest())
    {
        return VioGpuHostContextNotSubmitted;
    }

    PGPU_VBUFFER vbuf = NULL;
    PGPU_RES_UNREF command = static_cast<PGPU_RES_UNREF>(AllocCmd(&vbuf, sizeof(GPU_RES_UNREF)));
    if (command == NULL)
    {
        EndNativeSynchronousRequest();
        return VioGpuHostContextNotSubmitted;
    }

    RtlZeroMemory(command, sizeof(*command));
    command->hdr.type = VIRTIO_GPU_CMD_RESOURCE_UNREF;
    command->resource_id = resource_id;

    BOOLEAN releaseBuffer = TRUE;
    BOOLEAN submitted = FALSE;
    BOOLEAN completed = SubmitNativeSynchronousLocked(vbuf, &releaseBuffer, &submitted);
    PGPU_CTRL_HDR response = reinterpret_cast<PGPU_CTRL_HDR>(vbuf->resp_buf);
    VIOGPU_HOST_CONTEXT_RESULT result = VioGpuHostContextUnknown;
    if (!submitted)
    {
        result = VioGpuHostContextNotSubmitted;
    }
    else if (completed && vbuf->response_size == sizeof(GPU_CTRL_HDR) &&
             IsPlainControlResponse(response, VIRTIO_GPU_RESP_OK_NODATA))
    {
        result = VioGpuHostContextConfirmed;
    }
    else if (completed && vbuf->response_size == sizeof(GPU_CTRL_HDR) && IsPlainControlErrorResponse(response) &&
             response->type == VIRTIO_GPU_RESP_ERR_INVALID_RESOURCE_ID)
    {
        result = VioGpuHostContextRejected;
    }
    else if (completed)
    {
        PoisonNativeSynchronousRequests();
    }
    if (releaseBuffer)
    {
        ReleaseBuffer(vbuf);
    }
    EndNativeSynchronousRequest();
    return result;
}

VIOGPU_HOST_CONTEXT_RESULT CtrlQueue::SetNativeResourceAttachment(UINT context_id, UINT resource_id, BOOLEAN attach,
                                                                 BOOLEAN hostSurface)
{
    PAGED_CODE();

    if (context_id == 0 || !(hostSurface ? IsStandard2DResourceId(resource_id) : AdmitNativeResourceId(resource_id)) ||
        !BeginNativeSynchronousRequest())
    {
        return VioGpuHostContextNotSubmitted;
    }

    PGPU_VBUFFER vbuf = NULL;
    PGPU_CTX_RESOURCE command = static_cast<PGPU_CTX_RESOURCE>(AllocCmd(&vbuf, sizeof(GPU_CTX_RESOURCE)));
    if (command == NULL)
    {
        EndNativeSynchronousRequest();
        return VioGpuHostContextNotSubmitted;
    }

    RtlZeroMemory(command, sizeof(*command));
    command->hdr.type = attach ? VIRTIO_GPU_CMD_CTX_ATTACH_RESOURCE : VIRTIO_GPU_CMD_CTX_DETACH_RESOURCE;
    command->hdr.ctx_id = context_id;
    command->resource_id = resource_id;

    BOOLEAN releaseBuffer = TRUE;
    BOOLEAN submitted = FALSE;
    BOOLEAN completed = SubmitNativeSynchronousLocked(vbuf, &releaseBuffer, &submitted);
    PGPU_CTRL_HDR response = reinterpret_cast<PGPU_CTRL_HDR>(vbuf->resp_buf);
    VIOGPU_HOST_CONTEXT_RESULT result = VioGpuHostContextUnknown;
    if (!submitted)
    {
        result = VioGpuHostContextNotSubmitted;
    }
    else if (completed && vbuf->response_size == sizeof(GPU_CTRL_HDR) &&
             IsPlainControlResponse(response, VIRTIO_GPU_RESP_OK_NODATA))
    {
        result = VioGpuHostContextConfirmed;
    }
    else if (completed && vbuf->response_size == sizeof(GPU_CTRL_HDR) && IsPlainControlErrorResponse(response))
    {
        /* An unknown context or resource is refused without side effects. */
        result = VioGpuHostContextRejected;
    }
    else if (completed)
    {
        PoisonNativeSynchronousRequests();
    }
    if (releaseBuffer)
    {
        ReleaseBuffer(vbuf);
    }
    EndNativeSynchronousRequest();
    return result;
}

VIOGPU_HOST_CONTEXT_RESULT
CtrlQueue::SubmitNativeControl(UINT context_id,
                               const void *command,
                               UINT command_size,
                               _Inout_opt_ PVIOGPU_NATIVE_CONTEXT_PARAMETER_DIAGNOSTIC diagnostic)
{
    PAGED_CODE();

    if (diagnostic != NULL)
    {
        diagnostic->OuterResponseSize = 0;
        diagnostic->OuterType = 0;
        diagnostic->OuterSubmitted = 0;
        diagnostic->OuterCompleted = 0;
        diagnostic->OuterValidation = VioGpuHostResponseNotSubmitted;
        diagnostic->SubmitResult = VioGpuHostContextNotSubmitted;
    }

    if (context_id == 0 || command == NULL || command_size == 0 || !BeginNativeSynchronousRequest())
    {
        return VioGpuHostContextNotSubmitted;
    }

    PGPU_VBUFFER vbuf = PrepareNativeSubmit(context_id, command, command_size);
    if (vbuf == NULL)
    {
        EndNativeSynchronousRequest();
        return VioGpuHostContextNotSubmitted;
    }

    BOOLEAN releaseBuffer = TRUE;
    BOOLEAN submitted = FALSE;
    BOOLEAN completed = SubmitNativeSynchronousLocked(vbuf, &releaseBuffer, &submitted);
    PGPU_CTRL_HDR response = reinterpret_cast<PGPU_CTRL_HDR>(vbuf->resp_buf);
    UINT responseType = 0;
    UINT responseFlags = 0;
    ULONGLONG responseFenceId = 0;
    UINT responseContextId = 0;
    UCHAR responseRingIndex = 0;
    UCHAR responsePadding[3] = {};
    if (completed && vbuf->response_size >= sizeof(GPU_CTRL_HDR) && response != NULL)
    {
        responseType = response->type;
        responseFlags = response->flags;
        responseFenceId = response->fence_id;
        responseContextId = response->ctx_id;
        responseRingIndex = response->ring_idx;
        RtlCopyMemory(responsePadding, response->padding, sizeof(responsePadding));
    }
    if (diagnostic != NULL)
    {
        diagnostic->OuterResponseSize = vbuf->response_size;
        diagnostic->OuterType = responseType;
        diagnostic->OuterSubmitted = submitted ? 1U : 0U;
        diagnostic->OuterCompleted = completed ? 1U : 0U;
        diagnostic->OuterValidation = VioGpuValidatePlainControlResponse(diagnostic->OuterResponseSize,
                                                                         submitted,
                                                                         completed,
                                                                         responseType,
                                                                         responseFlags,
                                                                         responseFenceId,
                                                                         responseContextId,
                                                                         responseRingIndex,
                                                                         responsePadding[0],
                                                                         responsePadding[1],
                                                                         responsePadding[2],
                                                                         VIRTIO_GPU_RESP_OK_NODATA);
    }
    VIOGPU_HOST_CONTEXT_RESULT result = VioGpuHostContextUnknown;
    if (!submitted)
    {
        result = VioGpuHostContextNotSubmitted;
    }
    else if (completed && vbuf->response_size == sizeof(GPU_CTRL_HDR) &&
             IsPlainControlResponse(response, VIRTIO_GPU_RESP_OK_NODATA))
    {
        result = VioGpuHostContextConfirmed;
    }
    else if (completed && vbuf->response_size == sizeof(GPU_CTRL_HDR) && IsPlainControlErrorResponse(response))
    {
        result = VioGpuHostContextRejected;
    }
    else if (completed)
    {
        PoisonNativeSynchronousRequests();
    }
    if (releaseBuffer)
    {
        ReleaseBuffer(vbuf);
    }
    EndNativeSynchronousRequest();
    if (diagnostic != NULL)
    {
        diagnostic->SubmitResult = result;
    }
    return result;
}

PAGED_CODE_SEG_END

BOOLEAN CtrlQueue::DestroyResource(UINT res_id)
{
    DbgPrint(TRACE_LEVEL_VERBOSE, ("---> %s\n", __FUNCTION__));

    PGPU_RES_UNREF cmd;
    PGPU_VBUFFER vbuf;
    cmd = (PGPU_RES_UNREF)AllocCmd(&vbuf, sizeof(*cmd));
    if (cmd == NULL || vbuf == NULL)
    {
        DbgPrint(TRACE_LEVEL_ERROR, ("<--- %s allocation failed\n", __FUNCTION__));
        return FALSE;
    }
    RtlZeroMemory(cmd, sizeof(*cmd));

    cmd->hdr.type = VIRTIO_GPU_CMD_RESOURCE_UNREF;
    cmd->resource_id = res_id;

    if (QueueBuffer(vbuf) < 0)
    {
        ReleaseBuffer(vbuf);
        DbgPrint(TRACE_LEVEL_ERROR, ("<--- %s queue failed\n", __FUNCTION__));
        return FALSE;
    }

    DbgPrint(TRACE_LEVEL_VERBOSE, ("<--- %s\n", __FUNCTION__));
    return TRUE;
}

BOOLEAN CtrlQueue::DetachBacking(UINT res_id)
{
    DbgPrint(TRACE_LEVEL_VERBOSE, ("---> %s\n", __FUNCTION__));

    PGPU_RES_DETACH_BACKING cmd;
    PGPU_VBUFFER vbuf;
    cmd = (PGPU_RES_DETACH_BACKING)AllocCmd(&vbuf, sizeof(*cmd));
    if (cmd == NULL || vbuf == NULL)
    {
        DbgPrint(TRACE_LEVEL_ERROR, ("<--- %s allocation failed\n", __FUNCTION__));
        return FALSE;
    }
    RtlZeroMemory(cmd, sizeof(*cmd));

    cmd->hdr.type = VIRTIO_GPU_CMD_RESOURCE_DETACH_BACKING;
    cmd->resource_id = res_id;

    if (QueueBuffer(vbuf) < 0)
    {
        ReleaseBuffer(vbuf);
        DbgPrint(TRACE_LEVEL_ERROR, ("<--- %s queue failed\n", __FUNCTION__));
        return FALSE;
    }

    DbgPrint(TRACE_LEVEL_VERBOSE, ("<--- %s\n", __FUNCTION__));
    return TRUE;
}

PVOID CtrlQueue::AllocCmdResp(PGPU_VBUFFER *buf, int cmd_sz, PVOID resp_buf, int resp_sz)
{
    DbgPrint(TRACE_LEVEL_VERBOSE, ("---> %s\n", __FUNCTION__));

    PGPU_VBUFFER vbuf;
    vbuf = m_pBuf->GetBuf(cmd_sz, resp_sz, resp_buf);
    ASSERT(vbuf);
    *buf = vbuf;

    DbgPrint(TRACE_LEVEL_VERBOSE, ("<--- %s\n", __FUNCTION__));

    return vbuf ? vbuf->buf : NULL;
}

PVOID CtrlQueue::AllocCmd(PGPU_VBUFFER *buf, int sz)
{
    DbgPrint(TRACE_LEVEL_VERBOSE, ("---> %s\n", __FUNCTION__));

    if (buf == NULL || sz == 0)
    {
        return NULL;
    }

    PGPU_VBUFFER vbuf = m_pBuf->GetBuf(sz, sizeof(GPU_CTRL_HDR), NULL);
    ASSERT(vbuf);
    *buf = vbuf;

    DbgPrint(TRACE_LEVEL_VERBOSE, ("<--- %s  vbuf = %p\n", __FUNCTION__, vbuf));

    return vbuf ? vbuf->buf : NULL;
}

PGPU_VBUFFER CtrlQueue::PrepareNativeSubmit(UINT context_id, const void *command, UINT command_size)
{
    if (context_id == 0 || command == NULL || command_size == 0 || (command_size & (sizeof(ULONG) - 1)) != 0)
    {
        return NULL;
    }

    PGPU_VBUFFER vbuf = NULL;
    PGPU_CMD_SUBMIT_3D submit = static_cast<PGPU_CMD_SUBMIT_3D>(AllocCmd(&vbuf, sizeof(GPU_CMD_SUBMIT_3D)));
    if (submit == NULL)
    {
        return NULL;
    }

    /* The validated command stream overwrites the complete payload. */
    PVOID payload = m_pBuf->AllocateMemoryUninitialized(command_size);
    if (payload == NULL)
    {
        ReleaseBuffer(vbuf);
        return NULL;
    }

    RtlZeroMemory(submit, sizeof(*submit));
    submit->hdr.type = VIRTIO_GPU_CMD_SUBMIT_3D;
    submit->hdr.ctx_id = context_id;
    submit->size = command_size;
    RtlCopyMemory(payload, command, command_size);
    InitializeListHead(&vbuf->native_submit_link);
    vbuf->data_buf = payload;
    vbuf->data_size = command_size;
    return vbuf;
}

BOOLEAN CtrlQueue::RefreshNativeSubmit(PGPU_VBUFFER buf, const void *command, UINT command_size, BOOLEAN resize)
{
    if (buf == NULL || command == NULL || command_size == 0 || buf->size != sizeof(GPU_CMD_SUBMIT_3D) ||
        buf->buf == NULL || buf->data_buf == NULL || buf->native_submit_host_fence != 0 ||
        (!resize && buf->data_size != command_size))
    {
        return FALSE;
    }

    PGPU_CMD_SUBMIT_3D submit = reinterpret_cast<PGPU_CMD_SUBMIT_3D>(buf->buf);
    /* QueueNativeSubmit remaps the copied GEM timestamp when ownership passes
     * to the serialized native queue. Even a same-size refresh must not undo
     * that mapping while this packet is deferred or visible to the host. */
    if (submit->hdr.type != VIRTIO_GPU_CMD_SUBMIT_3D || submit->size != buf->data_size ||
        submit->hdr.fence_id != 0 || buf->native_submit_link.Flink != &buf->native_submit_link ||
        buf->native_submit_link.Blink != &buf->native_submit_link)
    {
        return FALSE;
    }

    if (resize && command_size != buf->data_size)
    {
        /* Only the dispatch owner may grow a not-yet-issued packet. */
        PVOID payload = m_pBuf->AllocateMemoryUninitialized(command_size);
        if (payload == NULL)
            return FALSE;
        m_pBuf->FreeMemory(buf->data_buf);
        buf->data_buf = payload;
        buf->data_size = command_size;
        submit->size = command_size;
    }

    RtlCopyMemory(buf->data_buf, command, command_size);
    return TRUE;
}

int CtrlQueue::QueueNativeSubmit(PGPU_VBUFFER buf, ULONGLONG fence_id)
{
    if (buf == NULL)
    {
        return -1;
    }

    /* DxgkDdiSubmitCommand is not allowed to return a transient queue-full
     * error: Dxgkrnl treats any error as a scheduler bugcheck.  Preserve
     * submission order and retain the already prepared nonpaged buffer until
     * a completed descriptor makes room. */
    KIRQL oldIrql;
    KeAcquireSpinLock(&m_NativeSubmitLock, &oldIrql);
    if (InterlockedCompareExchange(&m_NativeSubmitBacklogPoisoned, 0, 0) != 0)
    {
        KeReleaseSpinLock(&m_NativeSubmitLock, oldIrql);
        return -1;
    }
    /* Keep all buffer inspection and command-header publication inside the
     * same gate used by teardown.  Otherwise a D3/failed-start teardown could
     * reclaim this VioGpuBuf after the caller entered the function but before
     * it acquired m_NativeSubmitLock. */
    if (fence_id == 0 || fence_id > MAXUINT || buf->size != sizeof(GPU_CMD_SUBMIT_3D) ||
        buf->buf == NULL || buf->data_buf == NULL || buf->data_size < sizeof(MSM_CCMD_GEM_SUBMIT_REQ) ||
        (buf->data_size & (sizeof(ULONG) - 1)) != 0 || buf->native_submit_host_fence != 0 ||
        buf->native_submit_link.Flink != &buf->native_submit_link ||
        buf->native_submit_link.Blink != &buf->native_submit_link ||
        m_NativeSubmitSequence >= 0x7ffffffeULL)
    {
        KeReleaseSpinLock(&m_NativeSubmitLock, oldIrql);
        return -1;
    }
    PGPU_CMD_SUBMIT_3D submit = reinterpret_cast<PGPU_CMD_SUBMIT_3D>(buf->buf);
    PMSM_CCMD_GEM_SUBMIT_REQ request = static_cast<PMSM_CCMD_GEM_SUBMIT_REQ>(buf->data_buf);
    if (submit->hdr.type != VIRTIO_GPU_CMD_SUBMIT_3D || submit->hdr.ctx_id == 0 || submit->size == 0 ||
        submit->size != buf->data_size || submit->hdr.fence_id != 0 ||
        request->hdr.cmd != MSM_CCMD_GEM_SUBMIT || request->hdr.len != buf->data_size ||
        request->queue_id == 0 || request->fence == 0)
    {
        KeReleaseSpinLock(&m_NativeSubmitLock, oldIrql);
        return -1;
    }

    submit->hdr.flags = VIRTIO_GPU_FLAG_FENCE | VIRTIO_GPU_FLAG_INFO_RING_IDX;
    /* Deferred AHB admission can issue a later scheduler fence first. The
     * renderer timeline must follow actual enqueue order, never VidSch IDs. */
    buf->native_submit_host_fence = ++m_NativeSubmitSequence;
    submit->hdr.fence_id = buf->native_submit_host_fence;
    submit->hdr.ring_idx = 1;
    /* Runtime child contexts share one host KGSL submitqueue. Their original
     * UMD fences describe Render order, which may differ from this actual
     * serialized publication order. Remap only the transport-owned copy;
     * the WDDM submission retains the original UMD and VidSch completion IDs.
     *
     * The host biases this timestamp by +1 and KGSL compares signed modular
     * distances. Keep the entire queue-object lifetime below the half range,
     * including a newly created or long-idle host context whose last value is
     * zero. Never recycle on cancellation, failure or backlog reset. Exhaustion
     * stays refused until CtrlQueue object/PnP recreation establishes a fresh
     * lifetime; empty backlog alone does not prove new host contexts. */
    request->fence = static_cast<UINT>(buf->native_submit_host_fence);

    if (!IsListEmpty(&m_NativeSubmitBacklog))
    {
        InsertTailList(&m_NativeSubmitBacklog, &buf->native_submit_link);
        KeReleaseSpinLock(&m_NativeSubmitLock, oldIrql);
        return 0;
    }

    int result = QueueBuffer(buf);
    if (result == -ENOSPC)
    {
        InsertTailList(&m_NativeSubmitBacklog, &buf->native_submit_link);
        result = 0;
    }
    else if (result < 0)
    {
        /* QueueBuffer has proved that this transport generation cannot
         * accept this prepared command.  Do not let a concurrent caller
         * continue feeding the same broken queue while the adapter reports
         * the scheduler fault and begins reset. */
        InterlockedExchange(&m_NativeSubmitBacklogPoisoned, 1);
    }
    KeReleaseSpinLock(&m_NativeSubmitLock, oldIrql);
    return result;
}

void CtrlQueue::DrainNativeSubmitBacklog(void)
{
    LIST_ENTRY quarantined;
    InitializeListHead(&quarantined);
    KIRQL oldIrql;
    KeAcquireSpinLock(&m_NativeSubmitLock, &oldIrql);
    if (InterlockedCompareExchange(&m_NativeSubmitBacklogPoisoned, 0, 0) != 0)
    {
        KeReleaseSpinLock(&m_NativeSubmitLock, oldIrql);
        return;
    }
    while (!IsListEmpty(&m_NativeSubmitBacklog))
    {
        PLIST_ENTRY entry = RemoveHeadList(&m_NativeSubmitBacklog);
        PGPU_VBUFFER buffer = CONTAINING_RECORD(entry, GPU_VBUFFER, native_submit_link);
        InitializeListHead(&buffer->native_submit_link);

        /* Do not touch buffer after a successful QueueBuffer call: the host
         * may retire it and run the completion callback on another CPU before
         * this routine returns. */
        int result = QueueBuffer(buffer);
        if (result == -ENOSPC)
        {
            InsertHeadList(&m_NativeSubmitBacklog, &buffer->native_submit_link);
            break;
        }
        if (result < 0)
        {
            /* A non-ENOSPC result is a permanent enqueue failure for this
             * transport generation.  Poison the software queue and move the
             * failed entry plus every remaining entry to a local quarantine
             * list.  They remain VioGpuBuf-owned until callbacks have
             * released their higher-level submission records below. */
            InterlockedExchange(&m_NativeSubmitBacklogPoisoned, 1);
            InsertTailList(&quarantined, &buffer->native_submit_link);
            while (!IsListEmpty(&m_NativeSubmitBacklog))
            {
                PLIST_ENTRY remaining = RemoveHeadList(&m_NativeSubmitBacklog);
                InsertTailList(&quarantined, remaining);
            }
            break;
        }
    }
    KeReleaseSpinLock(&m_NativeSubmitLock, oldIrql);

    while (!IsListEmpty(&quarantined))
    {
        PLIST_ENTRY entry = RemoveHeadList(&quarantined);
        PGPU_VBUFFER failedBuffer = CONTAINING_RECORD(entry, GPU_VBUFFER, native_submit_link);
        InitializeListHead(&failedBuffer->native_submit_link);
        VIOGPU_VBUFFER_TERMINAL_CLAIM claim = VioGpuClaimVbufferTerminalCallbacks(failedBuffer);
        if (claim != VioGpuVbufferTerminalClaimLost)
        {
            void (*errorCallback)(void *) = failedBuffer->queue_error_cb;
            void *errorContext = failedBuffer->queue_error_ctx;
            VioGpuDetachVbufferTerminalCallbacks(failedBuffer);
            if (errorCallback != NULL)
            {
                errorCallback(errorContext);
            }
        }
        if (claim != VioGpuVbufferTerminalClaimLost)
        {
            ReleaseBuffer(failedBuffer);
        }
    }
}

void CtrlQueue::PoisonNativeSubmitBacklog(void)
{
    KIRQL oldIrql;
    KeAcquireSpinLock(&m_NativeSubmitLock, &oldIrql);
    InterlockedExchange(&m_NativeSubmitBacklogPoisoned, 1);
    KeReleaseSpinLock(&m_NativeSubmitLock, oldIrql);
}

void CtrlQueue::DetachNativeSubmitBacklog(void)
{
    KIRQL oldIrql;
    KeAcquireSpinLock(&m_NativeSubmitLock, &oldIrql);
    InterlockedExchange(&m_NativeSubmitBacklogPoisoned, 1);
    while (!IsListEmpty(&m_NativeSubmitBacklog))
    {
        PLIST_ENTRY entry = RemoveHeadList(&m_NativeSubmitBacklog);
        PGPU_VBUFFER buffer = CONTAINING_RECORD(entry, GPU_VBUFFER, native_submit_link);
        InitializeListHead(&buffer->native_submit_link);
    }
    KeReleaseSpinLock(&m_NativeSubmitLock, oldIrql);
}

BOOLEAN CtrlQueue::ResetNativeSubmitBacklog(void)
{
    KIRQL oldIrql;
    KeAcquireSpinLock(&m_NativeSubmitLock, &oldIrql);
    BOOLEAN empty = IsListEmpty(&m_NativeSubmitBacklog);
    if (empty)
    {
        InterlockedExchange(&m_NativeSubmitBacklogPoisoned, 0);
    }
    KeReleaseSpinLock(&m_NativeSubmitLock, oldIrql);
    return empty;
}

BOOLEAN CtrlQueue::SetScanout(UINT scan_id, UINT res_id, UINT width, UINT height, UINT x, UINT y)
{
    DbgPrint(TRACE_LEVEL_VERBOSE, ("---> %s\n", __FUNCTION__));

    PGPU_SET_SCANOUT cmd;
    PGPU_VBUFFER vbuf;
    cmd = (PGPU_SET_SCANOUT)AllocCmd(&vbuf, sizeof(*cmd));
    if (cmd == NULL || vbuf == NULL)
    {
        DbgPrint(TRACE_LEVEL_ERROR, ("<--- %s allocation failed\n", __FUNCTION__));
        return FALSE;
    }
    RtlZeroMemory(cmd, sizeof(*cmd));

    cmd->hdr.type = VIRTIO_GPU_CMD_SET_SCANOUT;
    cmd->resource_id = res_id;
    cmd->scanout_id = scan_id;
    cmd->r.width = width;
    cmd->r.height = height;
    cmd->r.x = x;
    cmd->r.y = y;

    if (QueueBuffer(vbuf) < 0)
    {
        ReleaseBuffer(vbuf);
        DbgPrint(TRACE_LEVEL_ERROR, ("<--- %s queue failed\n", __FUNCTION__));
        return FALSE;
    }

    DbgPrint(TRACE_LEVEL_VERBOSE, ("<--- %s\n", __FUNCTION__));
    return TRUE;
}

static const int VIOGPU_QUEUE_ERROR = -1;

static UINT ControlDescriptorCount(const GPU_VBUFFER *buf)
{
    if (buf == NULL || buf->buf == NULL || buf->size <= 0 || buf->size > static_cast<int>(PAGE_SIZE) ||
        buf->resp_size < 0 ||
        (buf->data_size != 0 && buf->data_buf == NULL) || (buf->resp_size != 0 && buf->resp_buf == NULL))
    {
        return 0;
    }

    // Only the bounded native paging READ has a response larger than a page.
    // Validate its complete command before allowing the larger DMA range.
    if (buf->resp_size > static_cast<int>(PAGE_SIZE))
    {
        if (buf->size != static_cast<int>(sizeof(GPU_NATIVE_AHB_PAGING)) || buf->data_size != 0)
            return 0;
        const auto command = reinterpret_cast<const GPU_NATIVE_AHB_PAGING *>(buf->buf);
        if (command->hdr.type != VIRTIO_GPU_CMD_PAGE_NATIVE_AHB || command->hdr.flags != 0 ||
            command->hdr.fence_id != 0 || command->hdr.ctx_id != 0 || command->hdr.ring_idx != 0 ||
            command->hdr.padding[0] != 0 || command->hdr.padding[1] != 0 || command->hdr.padding[2] != 0 ||
            command->resource_id == 0 || command->operation != VIRTIO_GPU_NATIVE_AHB_PAGE_READ ||
            command->pattern != 0 || command->length == 0 ||
            command->length > VIRTIO_GPU_NATIVE_AHB_PAGING_MAX_BYTES ||
            command->offset > MAXULONGLONG - command->length ||
            static_cast<UINT>(buf->resp_size) != sizeof(*command) + command->length)
            return 0;
    }

    // Use 64-bit arithmetic before the bound so a wrapped payload length
    // cannot select a small descriptor allocation.
    ULONGLONG count = (static_cast<ULONGLONG>(BYTE_OFFSET(buf->buf)) + buf->size + PAGE_SIZE - 1) / PAGE_SIZE;
    if (buf->data_size != 0)
    {
        count += (static_cast<ULONGLONG>(BYTE_OFFSET(buf->data_buf)) + buf->data_size + PAGE_SIZE - 1) / PAGE_SIZE;
    }
    if (buf->resp_size != 0)
    {
        count += (static_cast<ULONGLONG>(BYTE_OFFSET(buf->resp_buf)) + buf->resp_size + PAGE_SIZE - 1) / PAGE_SIZE;
    }
    return count <= VIOGPU_CONTROL_SG_CAPACITY ? static_cast<UINT>(count) : 0;
}

static BOOLEAN BuildControlSG(const GPU_VBUFFER *buf,
                              VirtIOBufferDescriptor *sg,
                              UINT capacity,
                              PUINT outcnt,
                              PUINT incnt)
{
    *outcnt = 0;
    *incnt = 0;
    UINT required = ControlDescriptorCount(buf);
    if (required == 0 || required > capacity || sg == NULL)
    {
        return FALSE;
    }

    UINT written = BuildSGElements(sg, capacity, buf->buf, static_cast<ULONG>(buf->size));
    if (written == 0)
    {
        return FALSE;
    }
    if (buf->data_size != 0)
    {
        UINT dataCount = BuildSGElements(sg + written, capacity - written, buf->data_buf, buf->data_size);
        if (dataCount == 0)
        {
            return FALSE;
        }
        written += dataCount;
    }
    UINT responseCount = 0;
    if (buf->resp_size != 0)
    {
        responseCount = BuildSGElements(sg + written,
                                        capacity - written,
                                        buf->resp_buf,
                                        static_cast<ULONG>(buf->resp_size));
        if (responseCount == 0)
        {
            return FALSE;
        }
    }
    *outcnt = written;
    *incnt = responseCount;
    return TRUE;
}

void CtrlQueue::RecordFirstQueueFailure(const GPU_VBUFFER *buf, ULONG stage, int result, ULONG queueFlags,
                                        UINT capacity, UINT outCount, UINT inCount)
{
    /* Preserve the first refused synchronous enqueue, even when its bounded
     * space wait later succeeds. This record alone is not a failed transaction.
     * Asynchronous backlog pressure has its own retry path. */
    if (buf == NULL || buf->synchronous_epoch_state == 0 ||
        InterlockedCompareExchange(&m_QueueFailurePublication, 1, 0) != 0)
    {
        return;
    }
    VIOGPU_QUEUE_FAILURE_DIAGNOSTIC diagnostic = {};
    diagnostic.Stage = stage;
    diagnostic.Result = static_cast<ULONG>(result);
    diagnostic.QueueFlags = queueFlags;
    diagnostic.DescriptorCapacity = capacity;
    diagnostic.OutCount = outCount;
    diagnostic.InCount = inCount;
    diagnostic.CommandBytes = buf->size > 0 ? static_cast<ULONG>(buf->size) : 0;
    diagnostic.DataBytes = buf->data_size;
    diagnostic.ResponseBytes = buf->resp_size > 0 ? static_cast<ULONG>(buf->resp_size) : 0;
    diagnostic.EpochGeneration = VioGpuSynchronousGeneration(buf->synchronous_epoch_state);
    const ULONGLONG time = KeQueryInterruptTime();
    diagnostic.TimeLow = static_cast<ULONG>(time);
    diagnostic.TimeHigh = static_cast<ULONG>(time >> 32);
    /* Decode only after BuildControlSG proved the complete command is resident.
     * An invalid SG must not cause another access fault in its diagnostic. */
    if (stage == VioGpuQueueFailureAdd)
    {
        VIOGPU_SYNCHRONOUS_TIMEOUT_DIAGNOSTIC command = {};
        VioGpuDecodeSynchronousTimeoutCommand(buf, &command);
        diagnostic.Flags = command.Flags;
        diagnostic.Type = command.Type;
        diagnostic.ContextId = command.ContextId;
        diagnostic.ResourceId = command.ResourceId;
    }
    m_FirstQueueFailure = diagnostic;
    InterlockedExchange(&m_QueueFailurePublication, 2);
}

BOOLEAN CtrlQueue::GetFirstQueueFailure(VIOGPU_QUEUE_FAILURE_DIAGNOSTIC *diagnostic)
{
    if (diagnostic == NULL)
        return FALSE;
    RtlZeroMemory(diagnostic, sizeof(*diagnostic));
    if (InterlockedCompareExchange(&m_QueueFailurePublication, 0, 0) != 2)
        return FALSE;
    *diagnostic = m_FirstQueueFailure;
    return TRUE;
}

int CtrlQueue::QueueBuffer(PGPU_VBUFFER buf)
{
    UINT capacity = ControlDescriptorCount(buf);
    if (capacity == 0 || m_pBuf == NULL)
    {
        RecordFirstQueueFailure(buf, capacity == 0 ? VioGpuQueueFailureCapacity : VioGpuQueueFailurePool,
                                VIOGPU_QUEUE_ERROR, 0, capacity, 0, 0);
        return VIOGPU_QUEUE_ERROR;
    }

    VirtIOBufferDescriptor inlineSg[VIOGPU_CONTROL_INLINE_SG_CAPACITY];
    VirtIOBufferDescriptor *sg = inlineSg;
    if (capacity > VIOGPU_CONTROL_INLINE_SG_CAPACITY)
    {
        if (KeGetCurrentIrql() > DISPATCH_LEVEL)
        {
            RecordFirstQueueFailure(buf, VioGpuQueueFailureIrql, VIOGPU_QUEUE_ERROR, 0, capacity, 0, 0);
            return VIOGPU_QUEUE_ERROR;
        }
        sg = static_cast<VirtIOBufferDescriptor *>(ExAllocatePoolUninitialized(NonPagedPoolNx,
                                                                               static_cast<SIZE_T>(capacity) * sizeof(*sg),
                                                                               'sCGV'));
        if (sg == NULL)
        {
            RecordFirstQueueFailure(buf, VioGpuQueueFailureSgAllocation, VIOGPU_QUEUE_ERROR, 0, capacity, 0, 0);
            return VIOGPU_QUEUE_ERROR;
        }
    }

    UINT outcnt = 0, incnt = 0;
    int ret = VIOGPU_QUEUE_ERROR;
    if (BuildControlSG(buf, sg, capacity, &outcnt, &incnt))
    {
        buf->response_size = 0;
        KIRQL savedIrql;
        Lock(&savedIrql);
        // Direct AddBuf copies the SG values into the negotiated virtqueue.
        // It refuses a full/smaller queue without retaining this temporary SG.
        const bool trace = VioGpuNativeTimingEnabled();
        VioGpuNativeTimingId traceId = {};
        if (trace)
        {
            traceId.Descriptor = traceId.DescriptorId = 0xffffffffU;
            VioGpuTimingDecode(buf->buf, static_cast<UINT>(buf->size), &traceId);
            traceId.Packet = static_cast<ULONGLONG>(InterlockedIncrement64(&g_VioGpuNativeTimingPacket));
            traceId.Buffer = reinterpret_cast<ULONG_PTR>(buf);
            if (traceId.Generation == 0)
                traceId.Generation = VioGpuSynchronousGeneration(VioGpuReadSynchronousEpochState(&m_SynchronousEpochState));
            // Existing queue lock prevents another AddBuf/GetBuf/reset between
            // this read-only snapshot and real publication. Packed head and
            // buffer-id differ; wrap includes a packed-format tag.
            SnapshotTimingHead(&traceId);
            buf->timing = traceId;
            // Host polling may observe the publication before AddBuf returns.
            // Only this pre-Add marker is a lower clock bracket for decode.
            VioGpuNativeTimingEmit(VioGpuTimingQueueAttempt, traceId);
        }
        ret = AddBuf(sg, outcnt, incnt, buf, NULL, 0);
        if (ret >= 0)
        {
            if (trace)
            {
                VioGpuNativeTimingEmit(VioGpuTimingPublish, traceId);
                VioGpuNativeTimingEmit(VioGpuTimingKickBegin, traceId);
            }
            Kick();
            if (trace) VioGpuNativeTimingEmit(VioGpuTimingKickEnd, traceId);
        }
        else
        {
            // Clear under the same lock as GetBuf. A completion between this
            // attempt and the waiter entering KeWait must remain signaled.
            if (ret == -ENOSPC)
                KeClearEvent(&m_SynchronousQueueSpace);
            RecordFirstQueueFailure(buf, VioGpuQueueFailureAdd, ret, ReadQueueDiagnosticFlags(),
                                    capacity, outcnt, incnt);
        }
        Unlock(savedIrql);
    }
    else
    {
        RecordFirstQueueFailure(buf, VioGpuQueueFailureSgBuild, VIOGPU_QUEUE_ERROR, 0, capacity, outcnt, incnt);
    }
    if (sg != inlineSg)
    {
        ExFreePoolWithTag(sg, 'sCGV');
    }
    return ret;
}

__declspec(noinline) PGPU_VBUFFER CtrlQueue::DequeueBuffer(_Out_ UINT *len)
{
    DbgPrint(TRACE_LEVEL_VERBOSE, ("---> %s\n", __FUNCTION__));

    PGPU_VBUFFER buf = NULL;
    KIRQL SavedIrql;
    Lock(&SavedIrql);
    buf = (PGPU_VBUFFER)GetBuf(len);
    if (buf != NULL)
    {
        if (VioGpuNativeTimingEnabled() && buf->timing.Packet != 0)
        {
            auto id = buf->timing;
            if (*len >= sizeof(GPU_CTRL_HDR) && buf->resp_size >= static_cast<int>(sizeof(GPU_CTRL_HDR)))
                id.Status = reinterpret_cast<PGPU_CTRL_HDR>(buf->resp_buf)->type;
            VioGpuNativeTimingEmit(VioGpuTimingResponse, id);
        }
        KeSetEvent(&m_SynchronousQueueSpace, IO_NO_INCREMENT, FALSE);
    }
    Unlock(SavedIrql);
    if (buf == NULL)
    {
        *len = 0;
    }
    DbgPrint(TRACE_LEVEL_VERBOSE, ("<--- %s\n", __FUNCTION__));

    return buf;
}

void VioGpuQueue::ReleaseBuffer(PGPU_VBUFFER buf)
{
    DbgPrint(TRACE_LEVEL_VERBOSE, ("---> %s\n", __FUNCTION__));

    m_pBuf->FreeBuf(buf);

    DbgPrint(TRACE_LEVEL_VERBOSE, ("<--- %s\n", __FUNCTION__));
}

BOOLEAN VioGpuBuf::Init(_In_ UINT cnt)
{
    KIRQL OldIrql;

    DbgPrint(TRACE_LEVEL_VERBOSE, ("---> %s\n", __FUNCTION__));

    if (cnt == 0)
    {
        return FALSE;
    }
    KeAcquireSpinLock(&m_SpinLock, &OldIrql);
    m_uCountMin = cnt;
    UINT allocateCount = m_uCount < cnt ? cnt - m_uCount : 0;
    KeReleaseSpinLock(&m_SpinLock, OldIrql);

    for (UINT i = 0; i < allocateCount; ++i)
    {
        PGPU_VBUFFER pvbuf = reinterpret_cast<PGPU_VBUFFER>(AllocateMemory(VBUFFER_SIZE));
        if (pvbuf)
        {
            RtlZeroMemory(pvbuf, VBUFFER_SIZE);
            KeAcquireSpinLock(&m_SpinLock, &OldIrql);
            InsertTailList(&m_FreeBufs, &pvbuf->list_entry);
            ++m_uCount;
            KeReleaseSpinLock(&m_SpinLock, OldIrql);
        }
    }
    ASSERT(m_uCount >= cnt);

    DbgPrint(TRACE_LEVEL_VERBOSE, ("<--- %s\n", __FUNCTION__));

    if (m_uCount < cnt)
    {
        return FALSE;
    }
    return TRUE;
}

BOOLEAN VioGpuBuf::Close(void)
{
    DbgPrint(TRACE_LEVEL_VERBOSE, ("---> %s\n", __FUNCTION__));

    LIST_ENTRY buffers;
    InitializeListHead(&buffers);
    BOOLEAN drained = TRUE;

    KIRQL oldIrql;
    KeAcquireSpinLock(&m_SpinLock, &oldIrql);
    while (!IsListEmpty(&m_InUseBufs))
    {
        LIST_ENTRY *entry = RemoveHeadList(&m_InUseBufs);
        PGPU_VBUFFER buffer = CONTAINING_RECORD(entry, GPU_VBUFFER, list_entry);
        buffer->response_size = 0;
        buffer->pool_in_use = FALSE;
        InsertTailList(&buffers, entry);
    }
    while (!IsListEmpty(&m_FreeBufs))
    {
        InsertTailList(&buffers, RemoveHeadList(&m_FreeBufs));
    }
    m_uCount = 0;
    m_uCountMin = 0;
    KeReleaseSpinLock(&m_SpinLock, oldIrql);

    // Callbacks and frees run after the lists are detached from the spin lock.
    while (!IsListEmpty(&buffers))
    {
        LIST_ENTRY *entry = RemoveHeadList(&buffers);
        PGPU_VBUFFER buffer = CONTAINING_RECORD(entry, GPU_VBUFFER, list_entry);
        VIOGPU_VBUFFER_TERMINAL_CLAIM claim = VioGpuClaimVbufferTerminalCallbacks(buffer);
        if (claim != VioGpuVbufferTerminalClaimLost)
        {
            void (*cancelCallback)(void *) = buffer->cancel_cb;
            void *cancelContext = buffer->cancel_ctx;
            VioGpuDetachVbufferTerminalCallbacks(buffer);
            if (cancelCallback != NULL)
            {
                cancelCallback(cancelContext);
            }
            VioGpuCompleteVbufferTerminalCallbacks(buffer);
        }
        else if (!VioGpuWaitForVbufferTerminalCallbacks(buffer))
        {
            KeAcquireSpinLock(&m_SpinLock, &oldIrql);
            buffer->pool_in_use = TRUE;
            InsertTailList(&m_InUseBufs, &buffer->list_entry);
            ++m_uCount;
            KeReleaseSpinLock(&m_SpinLock, oldIrql);
            drained = FALSE;
            continue;
        }
        if (buffer->resp_buf != NULL && buffer->resp_size > MAX_INLINE_RESP_SIZE)
        {
            FreeMemory(buffer->resp_buf);
        }
        if (buffer->data_buf != NULL && buffer->data_size != 0)
        {
            FreeMemory(buffer->data_buf);
        }
        FreeMemory(buffer);
    }

    DbgPrint(TRACE_LEVEL_VERBOSE, ("<--- %s\n", __FUNCTION__));
    return drained;
}

PGPU_VBUFFER VioGpuBuf::GetBuf(_In_ int size, _In_ int resp_size, _In_opt_ void *resp_buf)
{

    if (size <= 0 || size > MAX_INLINE_CMD_SIZE || resp_size <= 0 ||
        (resp_size > MAX_INLINE_RESP_SIZE && resp_buf == NULL))
    {
        return NULL;
    }

    DbgPrint(TRACE_LEVEL_VERBOSE, ("---> %s\n", __FUNCTION__));

    PGPU_VBUFFER pbuf = NULL;
    PLIST_ENTRY pListItem = NULL;
    KIRQL SavedIrql = KeGetCurrentIrql();

    if (SavedIrql < DISPATCH_LEVEL)
    {
        KeAcquireSpinLock(&m_SpinLock, &SavedIrql);
    }
    else if (SavedIrql == DISPATCH_LEVEL)
    {
        KeAcquireSpinLockAtDpcLevel(&m_SpinLock);
    }
    else
    {
        // This is possible situation in case of bugcheck.
        // DxgkDdiSystemDisplayEnable can be called at any IRQL.
        // We need to allocate buffer for several command during this proccess.
        // VioGpuDbgBreak();
    }

    if (IsListEmpty(&m_FreeBufs))
    {
        pbuf = reinterpret_cast<PGPU_VBUFFER>(AllocateMemory(VBUFFER_SIZE));
        if (pbuf != NULL)
        {
            ++m_uCount;
        }
    }
    else
    {
        pListItem = RemoveHeadList(&m_FreeBufs);
        pbuf = CONTAINING_RECORD(pListItem, GPU_VBUFFER, list_entry);
    }

    if (pbuf == NULL)
    {
        if (SavedIrql < DISPATCH_LEVEL)
        {
            KeReleaseSpinLock(&m_SpinLock, SavedIrql);
        }
        else if (SavedIrql == DISPATCH_LEVEL)
        {
            KeReleaseSpinLockFromDpcLevel(&m_SpinLock);
        }
        return NULL;
    }
    memset(pbuf, 0, VBUFFER_SIZE);
    KeInitializeEvent(&pbuf->completion_event, NotificationEvent, FALSE);
    KeInitializeEvent(&pbuf->terminal_callback_event, NotificationEvent, TRUE);
    ASSERT(size <= MAX_INLINE_CMD_SIZE);

    pbuf->buf = (char *)((ULONG_PTR)pbuf + sizeof(*pbuf));
    pbuf->size = size;
    pbuf->auto_release = true;

    pbuf->resp_size = resp_size;
    if (resp_size <= MAX_INLINE_RESP_SIZE)
    {
        pbuf->resp_buf = (char *)((ULONG_PTR)pbuf->buf + size);
    }
    else
    {
        pbuf->resp_buf = (char *)resp_buf;
    }
    ASSERT(pbuf->resp_buf);
    pbuf->pool_owner = this;
    pbuf->pool_in_use = TRUE;
    InsertTailList(&m_InUseBufs, &pbuf->list_entry);

    if (SavedIrql < DISPATCH_LEVEL)
    {
        KeReleaseSpinLock(&m_SpinLock, SavedIrql);
    }
    else if (SavedIrql == DISPATCH_LEVEL)
    {
        KeReleaseSpinLockFromDpcLevel(&m_SpinLock);
    }
    else
    {
        // This is possible situation in case of bugcheck.
        // DxgkDdiSystemDisplayEnable can be called at any IRQL.
        // We need to allocate buffer for several command during this proccess.
        // VioGpuDbgBreak();
    }

    DbgPrint(TRACE_LEVEL_VERBOSE, ("<--- %s buf = %p\n", __FUNCTION__, pbuf));

    return pbuf;
}

void VioGpuBuf::FreeBuf(_In_ PGPU_VBUFFER pbuf)
{
    if (pbuf == NULL)
    {
        return;
    }

    KIRQL OldIrql;
    PVOID response = NULL;
    PVOID data = NULL;
    BOOLEAN found = FALSE;
    BOOLEAN freeBuffer = FALSE;

    DbgPrint(TRACE_LEVEL_VERBOSE, ("---> %s buf = %p\n", __FUNCTION__, pbuf));
    KeAcquireSpinLock(&m_SpinLock, &OldIrql);

    if (pbuf->pool_owner == this && pbuf->pool_in_use)
    {
        RemoveEntryList(&pbuf->list_entry);
        InitializeListHead(&pbuf->list_entry);
        pbuf->pool_in_use = FALSE;
        found = TRUE;
    }

    if (found)
    {
        VioGpuDetachVbufferTerminalCallbacks(pbuf);
        if (pbuf->resp_buf != NULL && pbuf->resp_size > MAX_INLINE_RESP_SIZE)
        {
            response = pbuf->resp_buf;
            pbuf->resp_buf = NULL;
            pbuf->resp_size = 0;
        }
        if (pbuf->data_buf != NULL && pbuf->data_size != 0)
        {
            data = pbuf->data_buf;
            pbuf->data_buf = NULL;
            pbuf->data_size = 0;
        }
        freeBuffer = m_uCount > m_uCountMin;
        if (freeBuffer)
        {
            --m_uCount;
        }
    }
    KeReleaseSpinLock(&m_SpinLock, OldIrql);

    if (!found)
    {
        DbgPrint(TRACE_LEVEL_WARNING, ("<--- %s ignored unowned buf = %p\n", __FUNCTION__, pbuf));
        VioGpuCompleteVbufferTerminalCallbacks(pbuf);
        return;
    }

    FreeMemory(response);
    FreeMemory(data);

    if (freeBuffer)
    {
        VioGpuCompleteVbufferTerminalCallbacks(pbuf);
        FreeMemory(pbuf);
    }
    else
    {
        VioGpuCompleteVbufferTerminalCallbacks(pbuf);
        KeAcquireSpinLock(&m_SpinLock, &OldIrql);
        InsertTailList(&m_FreeBufs, &pbuf->list_entry);
        KeReleaseSpinLock(&m_SpinLock, OldIrql);
    }

    DbgPrint(TRACE_LEVEL_VERBOSE, ("<--- %s\n", __FUNCTION__));
}

void VioGpuBuf::ReclaimBuffers(void)
{
    const UINT keepCount = m_uCountMin;
    LIST_ENTRY reclaimed;
    LIST_ENTRY surplus;
    InitializeListHead(&reclaimed);
    InitializeListHead(&surplus);

    KIRQL oldIrql;
    KeAcquireSpinLock(&m_SpinLock, &oldIrql);
    while (!IsListEmpty(&m_InUseBufs))
    {
        LIST_ENTRY *entry = RemoveHeadList(&m_InUseBufs);
        PGPU_VBUFFER buffer = CONTAINING_RECORD(entry, GPU_VBUFFER, list_entry);
        buffer->response_size = 0;
        buffer->pool_in_use = FALSE;
        InsertTailList(&reclaimed, entry);
    }
    while (m_uCount > keepCount && !IsListEmpty(&m_FreeBufs))
    {
        LIST_ENTRY *entry = RemoveHeadList(&m_FreeBufs);
        InsertTailList(&surplus, entry);
        --m_uCount;
    }
    KeReleaseSpinLock(&m_SpinLock, oldIrql);

    while (!IsListEmpty(&reclaimed))
    {
        LIST_ENTRY *entry = RemoveHeadList(&reclaimed);
        PGPU_VBUFFER buffer = CONTAINING_RECORD(entry, GPU_VBUFFER, list_entry);
        VIOGPU_VBUFFER_TERMINAL_CLAIM claim = VioGpuClaimVbufferTerminalCallbacks(buffer);
        if (claim != VioGpuVbufferTerminalClaimLost)
        {
            void (*cancelCallback)(void *) = buffer->cancel_cb;
            void *cancelContext = buffer->cancel_ctx;
            VioGpuDetachVbufferTerminalCallbacks(buffer);
            if (cancelCallback != NULL)
            {
                cancelCallback(cancelContext);
            }
            VioGpuCompleteVbufferTerminalCallbacks(buffer);
        }
        else if (!VioGpuWaitForVbufferTerminalCallbacks(buffer))
        {
            KeAcquireSpinLock(&m_SpinLock, &oldIrql);
            buffer->pool_in_use = TRUE;
            InsertTailList(&m_InUseBufs, &buffer->list_entry);
            KeReleaseSpinLock(&m_SpinLock, oldIrql);
            continue;
        }
        if (buffer->resp_buf != NULL && buffer->resp_size > MAX_INLINE_RESP_SIZE)
        {
            FreeMemory(buffer->resp_buf);
            buffer->resp_buf = NULL;
            buffer->resp_size = 0;
        }
        if (buffer->data_buf != NULL && buffer->data_size != 0)
        {
            FreeMemory(buffer->data_buf);
            buffer->data_buf = NULL;
            buffer->data_size = 0;
        }

        BOOLEAN freeBuffer;
        KeAcquireSpinLock(&m_SpinLock, &oldIrql);
        freeBuffer = m_uCount > keepCount;
        if (freeBuffer)
        {
            --m_uCount;
        }
        else
        {
            InsertTailList(&m_FreeBufs, &buffer->list_entry);
        }
        KeReleaseSpinLock(&m_SpinLock, oldIrql);
        if (freeBuffer)
        {
            FreeMemory(buffer);
        }
    }

    while (!IsListEmpty(&surplus))
    {
        LIST_ENTRY *entry = RemoveHeadList(&surplus);
        PGPU_VBUFFER buffer = CONTAINING_RECORD(entry, GPU_VBUFFER, list_entry);
        FreeMemory(buffer);
    }
}

PAGED_CODE_SEG_BEGIN
VioGpuBuf::VioGpuBuf()
{
    PAGED_CODE();

    DbgPrint(TRACE_LEVEL_VERBOSE, ("---> %s\n", __FUNCTION__));

    InitializeListHead(&m_FreeBufs);
    InitializeListHead(&m_InUseBufs);
    KeInitializeSpinLock(&m_SpinLock);
    m_uCount = 0;

    DbgPrint(TRACE_LEVEL_VERBOSE, ("<--- %s\n", __FUNCTION__));
}

VioGpuBuf::~VioGpuBuf()
{
    PAGED_CODE();

    DbgPrint(TRACE_LEVEL_FATAL, ("---> %s 0x%p\n", __FUNCTION__, this));

    Close();

    DbgPrint(TRACE_LEVEL_FATAL, ("<--- %s\n", __FUNCTION__));
}

PAGED_CODE_SEG_END

// GetBuf allocates while holding m_SpinLock, and the completion DPC calls
// FreeBuf. Both pool helpers must remain resident even when their allocation
// is nonpaged: a PAGE function can fault before reaching ExFreePoolWithTag.
PVOID VioGpuBuf::AllocateMemoryUninitialized(SIZE_T size)
{
    if (size == 0)
    {
        return NULL;
    }
    return ExAllocatePoolUninitialized(NonPagedPoolNx, size, VIOGPUTAG);
}

PVOID VioGpuBuf::AllocateMemory(SIZE_T size, SIZE_T alignment)
{
    UNREFERENCED_PARAMETER(alignment);
    PVOID address = AllocateMemoryUninitialized(size);
    if (address != NULL)
    {
        RtlZeroMemory(address, size);
    }
    return address;
}

void VioGpuBuf::FreeMemory(PVOID address)
{
    if (address == NULL)
    {
        return;
    }
    ExFreePoolWithTag(address, VIOGPUTAG);
}

PAGED_CODE_SEG_BEGIN
VioGpuMemSegment::VioGpuMemSegment(void)
{
    PAGED_CODE();

    DbgPrint(TRACE_LEVEL_VERBOSE, ("---> %s\n", __FUNCTION__));

    m_pSGList = NULL;
    m_pVAddr = NULL;
    m_pMdl = NULL;
    m_bSystemMemory = FALSE;
    m_bMapped = FALSE;
    m_Size = 0;
    DbgPrint(TRACE_LEVEL_VERBOSE, ("<--- %s\n", __FUNCTION__));
}

VioGpuMemSegment::~VioGpuMemSegment(void)
{
    PAGED_CODE();

    DbgPrint(TRACE_LEVEL_VERBOSE, ("---> %s\n", __FUNCTION__));

    Close();

    DbgPrint(TRACE_LEVEL_VERBOSE, ("<--- %s\n", __FUNCTION__));
}

BOOLEAN VioGpuMemSegment::Init(_In_ UINT size, _In_opt_ PPHYSICAL_ADDRESS pPAddr)
{
    PAGED_CODE();

    DbgPrint(TRACE_LEVEL_VERBOSE, ("---> %s\n", __FUNCTION__));

    ASSERT(size);
    if (size == 0 || size > MAXUINT - (PAGE_SIZE - 1))
    {
        return FALSE;
    }
    PVOID buf = NULL;
    UINT pages = BYTES_TO_PAGES(size);
    SIZE_T sglsize = FIELD_OFFSET(SCATTER_GATHER_LIST, Elements) +
                     (sizeof(SCATTER_GATHER_ELEMENT) * static_cast<SIZE_T>(pages));
    size = pages * PAGE_SIZE;
    if ((pPAddr == NULL) || pPAddr->QuadPart == 0LL)
    {
        m_pVAddr = new (NonPagedPoolNx) BYTE[size];

        if (!m_pVAddr)
        {
            DbgPrint(TRACE_LEVEL_FATAL, ("%s insufficient resources to allocate %x bytes\n", __FUNCTION__, size));
            return FALSE;
        }
        RtlZeroMemory(m_pVAddr, size);
        m_bSystemMemory = TRUE;
    }
    else
    {
        NTSTATUS Status = MapFrameBuffer(*pPAddr, size, &m_pVAddr);
        if (!NT_SUCCESS(Status))
        {
            DbgPrint(TRACE_LEVEL_FATAL, ("<--- %s MapFrameBuffer failed with Status: 0x%X\n", __FUNCTION__, Status));
            return FALSE;
        }
        m_bMapped = TRUE;
    }
    // Close() needs the complete mapping extent even when a later MDL or SG
    // construction step fails.
    m_Size = size;

    {
        m_pMdl = IoAllocateMdl(m_pVAddr, size, FALSE, FALSE, NULL);
        if (!m_pMdl)
        {
            DbgPrint(TRACE_LEVEL_FATAL, ("%s insufficient resources to allocate MDLs\n", __FUNCTION__));
            Close();
            return FALSE;
        }
        if (m_bSystemMemory == TRUE)
        {
            __try
            {
                MmProbeAndLockPages(m_pMdl, KernelMode, IoWriteAccess);
            }
#pragma prefast(suppress : __WARNING_EXCEPTIONEXECUTEHANDLER, "try/except is only able to protect against user-mode errors and these are the only errors we try to catch here");
            __except (EXCEPTION_EXECUTE_HANDLER)
            {
                DbgPrint(TRACE_LEVEL_FATAL,
                         ("%s Failed to lock pages with error %x\n", __FUNCTION__, GetExceptionCode()));
                IoFreeMdl(m_pMdl);
                m_pMdl = NULL;
                Close();
                return FALSE;
            }
        }
    }
    m_pSGList = reinterpret_cast<PSCATTER_GATHER_LIST>(new (NonPagedPoolNx) BYTE[sglsize]);
    if (m_pSGList == NULL)
    {
        Close();
        return FALSE;
    }
    m_pSGList->NumberOfElements = 0;
    m_pSGList->Reserved = 0;
    //       m_pSAddr = reinterpret_cast<BYTE*>
    //    (MmGetSystemAddressForMdlSafe(m_pMdl, NormalPagePriority | MdlMappingNoExecute));

    RtlZeroMemory(m_pSGList, sglsize);
    buf = PAGE_ALIGN(m_pVAddr);

    for (UINT i = 0; i < pages; ++i)
    {
        PHYSICAL_ADDRESS pa = {0};
        ASSERT(MmIsAddressValid(buf));
        pa = MmGetPhysicalAddress(buf);
        if (pa.QuadPart == 0LL)
        {
            DbgPrint(TRACE_LEVEL_FATAL, ("%s Invalid PA buf = %p element %d\n", __FUNCTION__, buf, i));
            Close();
            return FALSE;
        }
        m_pSGList->Elements[i].Address = pa;
        m_pSGList->Elements[i].Length = PAGE_SIZE;
        buf = (PVOID)((LONG_PTR)(buf) + PAGE_SIZE);
        m_pSGList->NumberOfElements++;
    }
    if (m_pSGList->NumberOfElements != pages)
    {
        Close();
        return FALSE;
    }
    DbgPrint(TRACE_LEVEL_VERBOSE, ("<--- %s\n", __FUNCTION__));

    return TRUE;
}

PHYSICAL_ADDRESS VioGpuMemSegment::GetPhysicalAddress(void)
{
    PAGED_CODE();

    DbgPrint(TRACE_LEVEL_VERBOSE, ("---> %s\n", __FUNCTION__));

    PHYSICAL_ADDRESS pa = {0};
    if (m_pVAddr && MmIsAddressValid(m_pVAddr))
    {
        pa = MmGetPhysicalAddress(m_pVAddr);
    }

    DbgPrint(TRACE_LEVEL_VERBOSE, ("<--- %s\n", __FUNCTION__));

    return pa;
}

void VioGpuMemSegment::Close(void)
{
    PAGED_CODE();

    DbgPrint(TRACE_LEVEL_VERBOSE, ("---> %s\n", __FUNCTION__));

    if (m_pMdl)
    {
        if (m_bSystemMemory)
        {
            MmUnlockPages(m_pMdl);
        }
        IoFreeMdl(m_pMdl);
        m_pMdl = NULL;
    }

    if (m_pVAddr != NULL && m_bSystemMemory)
    {
        delete[] reinterpret_cast<PBYTE>(m_pVAddr);
    }
    else if (m_pVAddr != NULL && m_bMapped)
    {
        (void)UnmapFrameBuffer(m_pVAddr, (ULONG)m_Size);
    }
    m_pVAddr = NULL;

    delete[] reinterpret_cast<PBYTE>(m_pSGList);
    m_pSGList = NULL;
    m_bSystemMemory = FALSE;
    m_bMapped = FALSE;
    m_Size = 0;

    DbgPrint(TRACE_LEVEL_VERBOSE, ("<--- %s\n", __FUNCTION__));
}

VioGpuObj::VioGpuObj(void)
{
    PAGED_CODE();

    DbgPrint(TRACE_LEVEL_VERBOSE, ("---> %s\n", __FUNCTION__));

    m_uiHwRes = 0;
    m_pSegment = NULL;
    m_Size = 0;

    DbgPrint(TRACE_LEVEL_VERBOSE, ("<--- %s\n", __FUNCTION__));
}

VioGpuObj::~VioGpuObj(void)
{
    // Driver can destroy object in case of a bugcheck.
    // DxgkDdiSystemDisplayEnable can be called at any IRQL, so it must
    // be in nonpageable memory. DxgkDdiSystemDisplayEnable must not
    // call any code that is in pageable memory and must not manipulate
    // any data that is in pageable memory.
    // PAGED_CODE();

    DbgPrint(TRACE_LEVEL_VERBOSE, ("---> %s\n", __FUNCTION__));

    DbgPrint(TRACE_LEVEL_VERBOSE, ("<--- %s\n", __FUNCTION__));
}

BOOLEAN VioGpuObj::Init(_In_ UINT size, VioGpuMemSegment *pSegment)
{
    PAGED_CODE();

    DbgPrint(TRACE_LEVEL_VERBOSE, ("---> %s requested size = %d\n", __FUNCTION__, size));

    ASSERT(size);
    ASSERT(pSegment);
    UINT pages = BYTES_TO_PAGES(size);
    size = pages * PAGE_SIZE;
    if (size > pSegment->GetSize())
    {
        DbgPrint(TRACE_LEVEL_FATAL,
                 ("<--- %s segment size too small = %Iu (%u)\n", __FUNCTION__, pSegment->GetSize(), size));
        return FALSE;
    }
    m_pSegment = pSegment;
    m_Size = size;
    DbgPrint(TRACE_LEVEL_VERBOSE, ("<--- %s size = %Iu\n", __FUNCTION__, m_Size));
    return TRUE;
}

PVOID CrsrQueue::AllocCursor(PGPU_VBUFFER *buf)
{
    PAGED_CODE();

    DbgPrint(TRACE_LEVEL_VERBOSE, ("---> %s\n", __FUNCTION__));

    /* The cursor queue carries no response, but GetBuf refuses a zero response
     * size, so ask for a header-sized slot that is never posted to the host.
     * Passing 0 made every allocation fail, and both pointer DDIs then wrote
     * the command through a NULL buffer. */
    PGPU_VBUFFER vbuf;
    vbuf = m_pBuf->GetBuf(sizeof(GPU_UPDATE_CURSOR), sizeof(GPU_CTRL_HDR), NULL);
    *buf = vbuf;

    DbgPrint(TRACE_LEVEL_VERBOSE, ("<--- %s  vbuf = %p\n", __FUNCTION__, vbuf));

    return vbuf ? vbuf->buf : NULL;
}

PAGED_CODE_SEG_END

UINT CrsrQueue::QueueCursor(PGPU_VBUFFER buf)
{
    //    PAGED_CODE();

    DbgPrint(TRACE_LEVEL_VERBOSE, ("---> %s\n", __FUNCTION__));

    UINT res = 0;
    KIRQL SavedIrql;

    VirtIOBufferDescriptor sg[2];
    int ret = 0;

    ASSERT(buf->size <= PAGE_SIZE);
    UINT outcnt = BuildSGElements(sg, static_cast<UINT>(sizeof(sg) / sizeof(sg[0])), (PVOID)buf->buf, buf->size);
    if (outcnt == 0)
    {
        DbgPrint(TRACE_LEVEL_ERROR, ("<--> %s invalid cursor DMA address %p\n", __FUNCTION__, buf->buf));
        ReleaseBuffer(buf);
        return 1;
    }
    Lock(&SavedIrql);
    ret = AddBuf(&sg[0], outcnt, 0, buf, NULL, 0);
    if (ret >= 0)
    {
        Kick();
    }
    Unlock(SavedIrql);
    if (ret < 0)
    {
        /* A full ring never returns this buffer through DequeueCursor. */
        ReleaseBuffer(buf);
        res = 1;
    }

    DbgPrint(TRACE_LEVEL_VERBOSE, ("<--- %s vbuf = %p outcnt = %d, ret = %d\n", __FUNCTION__, buf, outcnt, ret));
    return res;
}

PGPU_VBUFFER CrsrQueue::DequeueCursor(_Out_ UINT *len)
{
    DbgPrint(TRACE_LEVEL_VERBOSE, ("---> %s\n", __FUNCTION__));

    PGPU_VBUFFER buf = NULL;
    KIRQL SavedIrql;
    Lock(&SavedIrql);
    buf = (PGPU_VBUFFER)GetBuf(len);
    Unlock(SavedIrql);
    if (buf == NULL)
    {
        *len = 0;
    }
    DbgPrint(TRACE_LEVEL_VERBOSE, ("<--- %s buf %p len = %u\n", __FUNCTION__, buf, *len));
    return buf;
}
