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

#pragma once
#include "viogpu.h"
#include "native_timing.h"
#include "viogpu_scanout_geometry_wire.h"
#include "viogpu_native_blt_validate.h"
#include "../shared/viogpu_display_color.h"
#include "viogpu_pci.h"

/* Standard 2D resources are allocated from the low id range.  Keep this
 * predicate in the shared header so adapter-side BAR mapping and queue-side
 * command validation cannot drift apart. */
inline BOOLEAN IsStandard2DResourceId(UINT resourceId)
{
    return resourceId != 0 && resourceId < VIOGPU_NATIVE_RESOURCE_ID_START;
}

#pragma pack(1)
typedef struct virtio_gpu_config
{
    u32 events_read;
    u32 events_clear;
    u32 num_scanouts;
    u32 num_capsets;
} GPU_CONFIG, *PGPU_CONFIG;
#pragma pack()

// #pragma pack(1)
typedef struct virtio_gpu_vbuffer
{
    VioGpuNativeTimingId timing; /* reset by existing whole-vbuffer memset */
    char *buf;
    int size;

    void *data_buf;
    u32 data_size;

    char *resp_buf;
    int resp_size;
    LIST_ENTRY list_entry;
    /* Internal pool ownership, protected by the owning VioGpuBuf spin lock. */
    void *pool_owner;
    BOOLEAN pool_in_use;

    void (*complete_cb)(void *ctx);
    void *complete_ctx;

    /* Invoked when an in-flight buffer is reclaimed by queue reset/close.
     * The queue owns the buffer in this path, so the callback must release
     * only the higher-level command ownership and must not call FreeBuf(). */
    void (*cancel_cb)(void *ctx);
    void *cancel_ctx;

    /* Invoked if a prepared native submit encounters a permanent enqueue
     * failure while being drained from the software backlog. */
    void (*queue_error_cb)(void *ctx);
    void *queue_error_ctx;

    /* Completion, reset cancellation, and permanent backlog failure all race
     * for one higher-level submission owner.  Only the path which changes
     * Armed to Claimed may detach and invoke a terminal callback. */
    volatile LONG terminal_callback_state;
    KEVENT terminal_callback_event;

    /* A native submit may wait in the software backlog while the control
     * virtqueue has no free descriptor.  This link is owned by CtrlQueue,
     * not by VioGpuBuf's in-use/free lists. */
    LIST_ENTRY native_submit_link;
    ULONGLONG native_submit_host_fence;

    bool auto_release;
    KEVENT completion_event;
    UINT response_size;
    LONG64 synchronous_epoch_state;
} GPU_VBUFFER, *PGPU_VBUFFER;
// #pragma pack()

enum VIOGPU_VBUFFER_TERMINAL_STATE : LONG
{
    VioGpuVbufferTerminalUnarmed = 0,
    VioGpuVbufferTerminalArmed,
    VioGpuVbufferTerminalClaimed,
    VioGpuVbufferTerminalCompleted,
};

enum VIOGPU_VBUFFER_TERMINAL_CLAIM : LONG
{
    VioGpuVbufferTerminalClaimUnarmed = 0,
    VioGpuVbufferTerminalClaimWon,
    VioGpuVbufferTerminalClaimLost,
};

BOOLEAN VioGpuArmVbufferTerminalCallbacks(_Inout_ PGPU_VBUFFER buffer);
VIOGPU_VBUFFER_TERMINAL_CLAIM VioGpuClaimVbufferTerminalCallbacks(_Inout_ PGPU_VBUFFER buffer);
VOID VioGpuDetachVbufferTerminalCallbacks(_Inout_ PGPU_VBUFFER buffer);
VOID VioGpuCompleteVbufferTerminalCallbacks(_Inout_ PGPU_VBUFFER buffer);
BOOLEAN VioGpuWaitForVbufferTerminalCallbacks(_Inout_ PGPU_VBUFFER buffer);

enum VIOGPU_SYNCHRONOUS_STATE : LONG
{
    VioGpuSynchronousOffline = 0,
    VioGpuSynchronousEnabled,
    VioGpuSynchronousQuiescing,
    VioGpuSynchronousPoisoned,
};

/* First submitted completion-wait failure for this queue object's lifetime.
 * EpochGeneration is the submission epoch, before poisoning advances it.
 * Only Flags bit 0 validates Type/ContextId; bit 1 validates ResourceId.
 * This is internal diagnostic state, not a host or UMD wire contract. */
typedef struct viogpu_synchronous_timeout_diagnostic
{
    ULONG Flags;
    ULONG Type;
    ULONG ContextId;
    ULONG ResourceId;
    ULONG WaitStatus;
    ULONG CallerRva;
    ULONG CommandBytes;
    ULONG EpochGeneration;
    ULONG TimeLow;
    ULONG TimeHigh;
} VIOGPU_SYNCHRONOUS_TIMEOUT_DIAGNOSTIC;

enum VIOGPU_SYNCHRONOUS_ADMISSION_FAILURE : ULONG
{
    VioGpuSynchronousAdmissionLockOrder = 1,
    VioGpuSynchronousAdmissionIrql,
    VioGpuSynchronousAdmissionEpoch,
    VioGpuSynchronousAdmissionMutex,
    VioGpuSynchronousAdmissionEpochAfterWait,
    VioGpuSynchronousAdmissionResourceId,
    VioGpuSynchronousAdmissionCommandAllocation,
    VioGpuSynchronousAdmissionQueueSubmit,
};

typedef struct viogpu_synchronous_admission_diagnostic
{
    ULONG Reason;
    ULONG CallerRva;
    ULONG WaitStatus;
    ULONG EpochState;
    ULONG EpochGeneration;
    ULONG TimeLow;
    ULONG TimeHigh;
} VIOGPU_SYNCHRONOUS_ADMISSION_DIAGNOSTIC;

enum VIOGPU_QUEUE_FAILURE_STAGE : ULONG
{
    VioGpuQueueFailureCapacity = 1,
    VioGpuQueueFailurePool,
    VioGpuQueueFailureIrql,
    VioGpuQueueFailureSgAllocation,
    VioGpuQueueFailureSgBuild,
    VioGpuQueueFailureAdd,
};

/* First rejected synchronous enqueue, before any reset/poison reaction.
 * QueueFlags is valid only at Add: bit0 queue present, bit1 used buffer ready.
 * Flags validates the decoded command exactly as in the timeout record. */
typedef struct viogpu_queue_failure_diagnostic
{
    ULONG Stage;
    ULONG Result;
    ULONG QueueFlags;
    ULONG DescriptorCapacity;
    ULONG OutCount;
    ULONG InCount;
    ULONG CommandBytes;
    ULONG DataBytes;
    ULONG ResponseBytes;
    ULONG Flags;
    ULONG Type;
    ULONG ContextId;
    ULONG ResourceId;
    ULONG EpochGeneration;
    ULONG TimeLow;
    ULONG TimeHigh;
} VIOGPU_QUEUE_FAILURE_DIAGNOSTIC;

/* A synchronous control request waits in five second slices. A GPU fault or
 * hang on the host (KGSL snapshot and GMU restart) stalls the control queue
 * for longer than one slice while the host itself stays healthy, and a request
 * that is given up on quarantines the transport for the rest of the boot, so
 * the completion wait allows several slices. Mutex waiters must outlast one
 * such request. */
#define VIOGPU_SYNCHRONOUS_COMPLETION_WAIT_SLICES 6
#define VIOGPU_SYNCHRONOUS_MUTEX_WAIT_SLICES      7

enum VIOGPU_HOST_CONTEXT_RESULT : LONG
{
    VioGpuHostContextNotSubmitted = 0,
    VioGpuHostContextConfirmed,
    VioGpuHostContextRejected,
    VioGpuHostContextUnknown,
};

/* Invoked once at <= DISPATCH_LEVEL for an accepted asynchronous operation.
 * Confirmed PRESENT means accepted, not visible/reusable. Confirmed WAIT means
 * observed display release, not ownership of an exclusive GPU writer lease.
 * Unknown includes queue reset cancellation; it never grants reuse. Callbacks
 * must be nonpaged and cannot synchronously initiate adapter teardown. */
typedef VOID (*VIOGPU_NATIVE_AHB_COMPLETION)(_In_opt_ PVOID context,
                                           _In_ VIOGPU_HOST_CONTEXT_RESULT result,
                                           _In_ UINT resourceId,
                                           _In_ ULONGLONG sequence);

/* Captures the control-queue response before the reusable buffer is released.
 * This is diagnostic state only; it does not change the native-context wire
 * contract or the result classification. */
typedef struct viogpu_host_context_response_diagnostic
{
    UINT ResponseSize;
    UINT Type;
    UINT Flags;
    ULONGLONG FenceId;
    UINT ContextId;
    UCHAR RingIndex;
    UCHAR Padding[3];
    BOOLEAN Submitted;
    BOOLEAN Completed;
    viogpu_host_context_response_validation Validation;
} VIOGPU_HOST_CONTEXT_RESPONSE_DIAGNOSTIC, *PVIOGPU_HOST_CONTEXT_RESPONSE_DIAGNOSTIC;

/* Captures the two possible RESOURCE_MAP_BLOB response shapes.  The map
 * payload is kept separately from the control-header padding because crosvm's
 * second payload word is a pool-offset extension for non-native resources. */
typedef struct viogpu_native_map_response_diagnostic
{
    UINT ResponseSize;
    UINT Type;
    UINT Flags;
    ULONGLONG FenceId;
    UINT ContextId;
    UCHAR RingIndex;
    UCHAR HeaderPadding[3];
    UINT MapInfo;
    UINT MapPadding;
    BOOLEAN Submitted;
    BOOLEAN Completed;
    viogpu_host_context_response_validation Validation;
} VIOGPU_NATIVE_MAP_RESPONSE_DIAGNOSTIC, *PVIOGPU_NATIVE_MAP_RESPONSE_DIAGNOSTIC;

/* A GET_PARAM request crosses two independent interfaces: the outer VirtIO
 * control queue and the inner DRM response window in blob-0.  Keep one small
 * diagnostic snapshot for both sides so a failed native-context bring-up can
 * distinguish a bad BAR window, stale shared memory, and queue completion. */
enum VIOGPU_NATIVE_CONTEXT_PARAMETER_PHASE : UINT
{
    VioGpuNativeContextParameterNotStarted = 0,
    VioGpuNativeContextParameterPreconditions = 1,
    VioGpuNativeContextParameterSeed = 2,
    VioGpuNativeContextParameterSubmitted = 3,
    VioGpuNativeContextParameterCopy = 4,
    VioGpuNativeContextParameterValidated = 5,
    VioGpuNativeContextParameterComplete = 6,
};

enum VIOGPU_NATIVE_CONTEXT_PARAMETER_WINDOW_STATUS : UINT
{
    VioGpuNativeContextParameterWindowNotChecked = 0,
    VioGpuNativeContextParameterWindowInvalidOwner = 1,
    VioGpuNativeContextParameterWindowInvalidResource = 2,
    VioGpuNativeContextParameterWindowInvalidSize = 3,
    VioGpuNativeContextParameterWindowInvalidOffset = 4,
    VioGpuNativeContextParameterWindowInvalidAddress = 5,
    VioGpuNativeContextParameterWindowInvalidResponseOffset = 6,
    VioGpuNativeContextParameterWindowReady = 7,
};

enum VIOGPU_NATIVE_CONTEXT_PARAMETER_SEED_RESULT : UINT
{
    VioGpuNativeContextParameterSeedNotAttempted = 0,
    VioGpuNativeContextParameterSeedInvalidArguments = 1,
    VioGpuNativeContextParameterSeedWindowUnavailable = 2,
    VioGpuNativeContextParameterSeedResponseOutOfBounds = 3,
    VioGpuNativeContextParameterSeedSequenceBusy = 4,
    VioGpuNativeContextParameterSeedWritten = 5,
};

enum VIOGPU_NATIVE_CONTEXT_PARAMETER_COPY_RESULT : UINT
{
    VioGpuNativeContextParameterCopyNotAttempted = 0,
    VioGpuNativeContextParameterCopyInvalidArguments = 1,
    VioGpuNativeContextParameterCopyWindowUnavailable = 2,
    VioGpuNativeContextParameterCopySequenceMismatch = 3,
    VioGpuNativeContextParameterCopyMalformedResponse = 4,
    VioGpuNativeContextParameterCopyCompleted = 5,
};

typedef struct viogpu_native_context_parameter_diagnostic
{
    UINT ContextId;
    UINT Parameter;
    UINT Sequence;
    UINT PhysicalDeviceValid;
    UINT RegistryOpenStatus;
    UINT WindowStatus;
    ULONGLONG ControlBarOffset;
    ULONGLONG ControlAddress;
    UINT ControlBlobSize;
    UINT ResponseOffset;
    UINT ResponseCapacity;
    UINT SeedResult;
    UINT SeedSharedSeqno;
    UINT SharedSeqno;
    UINT SharedAsyncError;
    UINT SharedGlobalFaults;
    UINT OuterResponseSize;
    UINT OuterType;
    UINT OuterSubmitted;
    UINT OuterCompleted;
    UINT OuterValidation;
    UINT SubmitResult;
    UINT CopyResult;
    UINT InnerResponseLength;
    UINT InnerRet;
    UINT InnerPipe;
    UINT InnerParameter;
    ULONGLONG InnerValue;
    UINT InnerValueLength;
    UINT InnerPadding;
    viogpu_host_context_response_validation Validation;
    VIOGPU_HOST_CONTEXT_RESULT Result;
    UINT RegistryWriteStatus;
    UINT Phase;
} VIOGPU_NATIVE_CONTEXT_PARAMETER_DIAGNOSTIC, *PVIOGPU_NATIVE_CONTEXT_PARAMETER_DIAGNOSTIC;

enum VIOGPU_2D_RESOURCE_STATE : LONG
{
    VioGpu2DResourceNone = 0,
    VioGpu2DResourceCreated,
    VioGpu2DResourceBackingAttached,
    VioGpu2DResourceUnknown,
    VioGpu2DResourceGuestBlobBackingAttached,
    VioGpu2DResourceNativeAhbBackingAttached,
    VioGpu2DResourceNativeAhbMapped,
};

inline BOOLEAN VioGpuResourceBackingAttached(VIOGPU_2D_RESOURCE_STATE state)
{
    return state == VioGpu2DResourceBackingAttached || state == VioGpu2DResourceGuestBlobBackingAttached ||
           state == VioGpu2DResourceNativeAhbBackingAttached || state == VioGpu2DResourceNativeAhbMapped;
}

inline BOOLEAN VioGpuResourceNativeAhb(VIOGPU_2D_RESOURCE_STATE state)
{
    return state == VioGpu2DResourceNativeAhbBackingAttached || state == VioGpu2DResourceNativeAhbMapped;
}

inline BOOLEAN VioGpuResourceNativeAhbMapped(VIOGPU_2D_RESOURCE_STATE state)
{
    return state == VioGpu2DResourceNativeAhbMapped;
}

#define MAX_INLINE_CMD_SIZE               96
#define MAX_INLINE_RESP_SIZE              24
#define VBUFFER_SIZE                      (sizeof(GPU_VBUFFER) + MAX_INLINE_CMD_SIZE + MAX_INLINE_RESP_SIZE)
#define VIOGPU_NATIVE_CONTROL_BLOB_SIZE   0x4000U
#define VIOGPU_CONTROL_INLINE_SG_CAPACITY 256U
/* One GiB of fully fragmented 4 KiB backing. Large packets use a temporary
 * nonpaged SG array, never a larger kernel stack array. The Host must provide
 * a 2048-entry control queue and a matching udmabuf list limit. Reserve two
 * pages each for command/response and one for entry-array alignment. */
#define VIOGPU_MAX_BACKING_ENTRIES        (1U << 18)
#define VIOGPU_CONTROL_SG_CAPACITY        (VIOGPU_MAX_BACKING_ENTRIES * sizeof(GPU_MEM_ENTRY) / PAGE_SIZE + 5U)

class VioGpuBuf
{
  public:
    VioGpuBuf();
    ~VioGpuBuf();
    PGPU_VBUFFER GetBuf(_In_ int size, _In_ int resp_size, _In_opt_ void *resp_buf);
    void FreeBuf(_In_ PGPU_VBUFFER pbuf);
    BOOLEAN Init(_In_ UINT cnt);
    void ReclaimBuffers(void);
    BOOLEAN Close(void);
    BOOLEAN HasAllocationOwner(void) const
    {
        return m_uCount != 0;
    }
    PVOID AllocateMemoryUninitialized(SIZE_T size);
    PVOID AllocateMemory(SIZE_T size, SIZE_T alignment = PAGE_SIZE);
    void FreeMemory(PVOID address);

  private:
    LIST_ENTRY m_FreeBufs;
    LIST_ENTRY m_InUseBufs;
    KSPIN_LOCK m_SpinLock;
    UINT m_uCount;
    UINT m_uCountMin = 0;
};

class VioGpuMemSegment
{
  public:
    VioGpuMemSegment(void);
    ~VioGpuMemSegment(void);
    SIZE_T GetSize(void)
    {
        return m_Size;
    }
    PVOID GetVirtualAddress(void)
    {
        return m_pVAddr;
    }
    PHYSICAL_ADDRESS GetPhysicalAddress(void);
    PSCATTER_GATHER_LIST GetSGList(void)
    {
        return m_pSGList;
    }
    BOOLEAN Init(_In_ UINT size, _In_opt_ PPHYSICAL_ADDRESS pPAddr);
    BOOLEAN IsSystemMemory(void)
    {
        return m_bSystemMemory;
    }
    void Close(void);

  private:
    BOOLEAN m_bSystemMemory;
    BOOLEAN m_bMapped;
    PSCATTER_GATHER_LIST m_pSGList;
    PVOID m_pVAddr;
    PMDL m_pMdl;
    SIZE_T m_Size;
};

class VioGpuObj
{
  public:
    VioGpuObj(void);
    ~VioGpuObj(void);
    void SetId(_In_ UINT id)
    {
        m_uiHwRes = id;
    }
    UINT GetId(void)
    {
        return m_uiHwRes;
    }
    BOOLEAN Init(_In_ UINT size, VioGpuMemSegment *pSegment);
    SIZE_T GetSize(void)
    {
        return m_Size;
    }
    PSCATTER_GATHER_LIST GetSGList(void)
    {
        return m_pSegment ? m_pSegment->GetSGList() : NULL;
    }
    PHYSICAL_ADDRESS GetPhysicalAddress(void)
    {
        PHYSICAL_ADDRESS pa = {0};
        return m_pSegment ? m_pSegment->GetPhysicalAddress() : pa;
    }
    PVOID GetVirtualAddress(void)
    {
        return m_pSegment ? m_pSegment->GetVirtualAddress() : NULL;
    }

  private:
    UINT m_uiHwRes;
    SIZE_T m_Size;
    VioGpuMemSegment *m_pSegment;
};

class VioGpuQueue
{
  public:
    VioGpuQueue();
    ~VioGpuQueue();
    BOOLEAN Init(_In_ VirtIODevice *pVIODevice, _In_ struct virtqueue *pVirtQueue, _In_ UINT index);
    void Close(void);
    int AddBuf(_In_ struct VirtIOBufferDescriptor sg[],
               _In_ UINT out_num,
               _In_ UINT in_num,
               _In_ void *data,
               _In_opt_ void *va_indirect,
               _In_ ULONGLONG phys_indirect)
    {
        return m_pVirtQueue ? virtqueue_add_buf(m_pVirtQueue, sg, out_num, in_num, data, va_indirect, phys_indirect)
                            : -1;
    }
    void *GetBuf(_Out_ UINT *len)
    {
        if (m_pVirtQueue)
        {
            return virtqueue_get_buf(m_pVirtQueue, len);
        }
        *len = 0;
        return NULL;
    }
    void Kick()
    {
        if (m_pVirtQueue)
        {
            virtqueue_kick_always(m_pVirtQueue);
        }
    }
    // The queue lock raises IRQL even when a pageable startup/control caller
    // re-arms callbacks. Keep this critical section resident and out of line.
    __declspec(code_seg(".text")) __declspec(noinline) bool EnableInterrupt(void)
    {
        KIRQL savedIrql;
        Lock(&savedIrql);
        const bool idle = m_pVirtQueue ? virtqueue_enable_cb(m_pVirtQueue) : false;
        Unlock(savedIrql);
        return idle;
    }
    BOOLEAN IsInitialized(void) const
    {
        return m_pVirtQueue != NULL;
    }
    VOID DisableInterrupt(void)
    {
        if (m_pVirtQueue)
        {
            virtqueue_disable_cb(m_pVirtQueue);
        }
    }
    UINT QueryAllocation();
    void SetGpuBuf(_In_ VioGpuBuf *pbuf)
    {
        m_pBuf = pbuf;
    }
    void ReleaseBuffer(PGPU_VBUFFER buf);

  protected:
    _IRQL_requires_max_(DISPATCH_LEVEL) _IRQL_saves_global_(OldIrql,
                                                            Irql) _IRQL_raises_(DISPATCH_LEVEL) void Lock(KIRQL *Irql);
    _IRQL_requires_(DISPATCH_LEVEL) _IRQL_restores_global_(OldIrql, Irql) void Unlock(KIRQL Irql);

  private:
    struct virtqueue *m_pVirtQueue;
    VirtIODevice *m_pVIODevice;
    UINT m_Index;
    KSPIN_LOCK m_SpinLock;

  protected:
    VioGpuBuf *m_pBuf;
    /* Caller holds this queue lock across snapshot and successful AddBuf. */
    __declspec(code_seg(".text")) void SnapshotTimingHead(VioGpuNativeTimingId *id) const
    {
        id->Adapter = reinterpret_cast<ULONG_PTR>(m_pVIODevice);
        id->Queue = m_Index;
        if (m_pVirtQueue != NULL && m_pVirtQueue->peek_next_head != NULL)
            m_pVirtQueue->peek_next_head(m_pVirtQueue, &id->Descriptor, &id->Wrap, &id->DescriptorId);
    }
    /* Caller holds this queue's spin lock; diagnostic only, never dequeues. */
    ULONG ReadQueueDiagnosticFlags(void) const
    {
        return m_pVirtQueue != NULL ? (virtqueue_has_buf(m_pVirtQueue) ? 3U : 1U) : 0U;
    }
};

class CtrlQueue : public VioGpuQueue
{
  public:
    CtrlQueue() : VioGpuQueue()
    {
        m_FenceIdr = 0;
        KeInitializeMutex(&m_SynchronousMutex, 0);
        m_SynchronousEpochState = VioGpuSynchronousOffline;
        m_SynchronousPoisonCallerRva = 0;
        m_SynchronousTimeoutPublication = 0;
        m_SynchronousLongestWaitSlices = 0;
        KeInitializeMutex(&m_NativeSynchronousMutex, 0);
        m_NativeSynchronousEpochState = VioGpuSynchronousOffline;
        m_NativeSynchronousPoisonCallerRva = 0;
        m_NativeSynchronousLongestWaitSlices = 0;
        m_NativeSynchronousOwner = 0;
        m_SynchronousLockOrderRefusals = 0;
        m_NativeResourceIdRefusals = 0;
        RtlZeroMemory(&m_FirstSynchronousTimeout, sizeof(m_FirstSynchronousTimeout));
        m_SynchronousAdmissionPublication = 0;
        RtlZeroMemory(&m_FirstSynchronousAdmission, sizeof(m_FirstSynchronousAdmission));
        m_QueueFailurePublication = 0;
        RtlZeroMemory(&m_FirstQueueFailure, sizeof(m_FirstQueueFailure));
        KeInitializeEvent(&m_SynchronousQueueSpace, NotificationEvent, FALSE);
        KeInitializeSpinLock(&m_NativeSubmitLock);
        InitializeListHead(&m_NativeSubmitBacklog);
        m_NativeSubmitBacklogPoisoned = 0;
        m_NativeSubmitSequence = 0;
        RtlZeroMemory(&m_LastNativeContextResponseDiagnostic, sizeof(m_LastNativeContextResponseDiagnostic));
        RtlZeroMemory(&m_LastNativeMapResponseDiagnostic, sizeof(m_LastNativeMapResponseDiagnostic));
    };

    PVOID AllocCmd(PGPU_VBUFFER *buf, int sz);
    PVOID AllocCmdResp(PGPU_VBUFFER *buf, int cmd_sz, PVOID resp_buf, int resp_sz);

    int QueueBuffer(PGPU_VBUFFER buf);
    PGPU_VBUFFER DequeueBuffer(_Out_ UINT *len);

    PGPU_VBUFFER PrepareNativeSubmit(UINT context_id, const void *command, UINT command_size);
    BOOLEAN RefreshNativeSubmit(PGPU_VBUFFER buf, const void *command, UINT command_size, BOOLEAN resize = FALSE);
    int QueueNativeSubmit(PGPU_VBUFFER buf, ULONGLONG fence_id);
    void DrainNativeSubmitBacklog(void);
    /* Close the current transport generation to new submitters and wait for
     * any caller already inside QueueNativeSubmit/DrainNativeSubmitBacklog to
     * leave the software-queue critical section. */
    void PoisonNativeSubmitBacklog(void);
    void DetachNativeSubmitBacklog(void);
    /* Arm a newly initialized virtqueue after the previous generation was
     * detached.  A poisoned backlog must never silently carry into D0. */
    BOOLEAN ResetNativeSubmitBacklog(void);
    BOOLEAN QueryCapsetInfo(UINT capset_index, PGPU_RESP_CAPSET_INFO capset_info);
    BOOLEAN QueryCapset(UINT capset_id, UINT capset_version, UINT capset_size, PGPU_CAPSET_DRM capset);
    VIOGPU_HOST_CONTEXT_RESULT
    CreateNativeContext(UINT context_id, _Out_opt_ PVIOGPU_HOST_CONTEXT_RESPONSE_DIAGNOSTIC diagnostic = NULL);
    void GetLastNativeContextResponseDiagnostic(_Out_ PVIOGPU_HOST_CONTEXT_RESPONSE_DIAGNOSTIC diagnostic) const;
    void GetLastNativeMapResponseDiagnostic(_Out_ PVIOGPU_NATIVE_MAP_RESPONSE_DIAGNOSTIC diagnostic) const;
    VIOGPU_HOST_CONTEXT_RESULT DestroyNativeContext(UINT context_id);
    VIOGPU_HOST_CONTEXT_RESULT CreateNativeControlBlob(UINT context_id, UINT resource_id);
    VIOGPU_HOST_CONTEXT_RESULT CreateNativeGuestBlob(UINT context_id,
                                                     UINT resource_id,
                                                     UINT blob_id,
                                                     ULONGLONG size,
                                                     UINT blob_flags,
                                                     const GPU_MEM_ENTRY *entries,
                                                     UINT entry_count);
    VIOGPU_HOST_CONTEXT_RESULT MapNativeControlBlob(UINT resource_id, ULONGLONG offset);
    VIOGPU_HOST_CONTEXT_RESULT UnmapNativeControlBlob(UINT resource_id);
    VIOGPU_HOST_CONTEXT_RESULT UnrefNativeResource(UINT resource_id);
    /* Give (attach) or take away (detach) another native context's access to
     * an existing resource. The host imports the resource's backing into that
     * context; its GPU address still comes from a later GEM_SET_IOVA. */
    VIOGPU_HOST_CONTEXT_RESULT SetNativeResourceAttachment(UINT context_id, UINT resource_id, BOOLEAN attach,
                                                          BOOLEAN hostSurface = FALSE);
    VIOGPU_HOST_CONTEXT_RESULT
    SubmitNativeControl(UINT context_id,
                        const void *command,
                        UINT command_size,
                        _Inout_opt_ PVIOGPU_NATIVE_CONTEXT_PARAMETER_DIAGNOSTIC diagnostic = NULL);
    VIOGPU_HOST_CONTEXT_RESULT CreateResource2DSynchronous(UINT resource_id, UINT format, UINT width, UINT height);
    VIOGPU_HOST_CONTEXT_RESULT CreateGuestBlobSynchronous(UINT resource_id,
                                                          ULONGLONG size,
                                                          const GPU_MEM_ENTRY *entries,
                                                          UINT entry_count);
    VIOGPU_HOST_CONTEXT_RESULT CreateNativeAhbBlobSynchronous(UINT resource_id,
                                                              ULONGLONG size,
                                                              UINT width,
                                                              UINT height,
                                                              UINT format,
                                                              BOOLEAN protocolV2,
                                                              _Out_ VIOGPU_PRIMARY_SCANOUT_LAYOUT *layout);
    /* Caller holds transport submission rundown only through enqueue. FALSE
     * means nothing submitted and no callback. TRUE transfers callback-context
     * ownership until completion/cancellation, possibly before this returns. */
    BOOLEAN QueueNativeAhbOperation(UINT resourceId, ULONGLONG sequence, BOOLEAN present,
                                    VIOGPU_NATIVE_AHB_COMPLETION completion, PVOID context, BOOLEAN refresh = FALSE,
                                    const VIOGPU_SCANOUT_GEOMETRY *geometry = NULL, BOOLEAN geometryNegotiated = FALSE);
    /* Negotiated is explicit: the product currently never acknowledges
     * feature 11. QUERY is state, not a producer/readiness capability. */
    BOOLEAN QueryScanoutGeometry(VIOGPU_SCANOUT_GEOMETRY_RESPONSE *response, BOOLEAN negotiated);
    BOOLEAN QueryScanoutProfile(VIOGPU_SCANOUT_PROFILE_RESPONSE *response, BOOLEAN negotiated);
    VIOGPU_HOST_CONTEXT_RESULT ConfigureScanoutProfile(const VIOGPU_SCANOUT_GEOMETRY *geometry,
                                                      const VIOGPU_SCANOUT_PROFILE_RESPONSE *profile,
                                                      BOOLEAN negotiated);
    VIOGPU_HOST_CONTEXT_RESULT ConfigureScanoutGeometry(const VIOGPU_SCANOUT_GEOMETRY *geometry,
                                                       BOOLEAN negotiated);
    VIOGPU_HOST_CONTEXT_RESULT BindScanoutGeometry(UINT resourceId, const VIOGPU_SCANOUT_GEOMETRY *geometry,
                                                  BOOLEAN negotiated);
    VIOGPU_HOST_CONTEXT_RESULT PageNativeAhbSynchronous(UINT resourceId, UINT operation,
                                                       ULONGLONG offset, UINT length, UINT pattern, PVOID data);
    VIOGPU_HOST_CONTEXT_RESULT QueryNativeBltSynchronous(UINT resourceId, ULONGLONG cookie,
                                                        BOOLEAN negotiated, VIOGPU_NATIVE_BLT_IDENTITY *identity);
    VIOGPU_HOST_CONTEXT_RESULT CopyNativeBltSynchronous(const VIOGPU_NATIVE_BLT_COMMAND *request,
                                                       const VIOGPU_NATIVE_BLT_REGION *regions,
                                                       BOOLEAN negotiated, VIOGPU_NATIVE_BLT_RESPONSE *completed,
                                                       UINT *rejectionType);
    /* Standard-resource MAP_BLOB/UNMAP_BLOB used by the opt-in Native AHB
     * path.  These deliberately use the adapter synchronous channel; native
     * context resources use the separate MapNativeControlBlob APIs below. */
    VIOGPU_HOST_CONTEXT_RESULT MapBlobSynchronous(UINT resource_id, ULONGLONG offset);
    VIOGPU_HOST_CONTEXT_RESULT UnmapBlobSynchronous(UINT resource_id);
    /* nativeResource scans out a native context's own allocation: the pixels a
     * compositor rendered live there, so nothing has to be copied into a 2D
     * resource first. */
    VIOGPU_HOST_CONTEXT_RESULT SetScanoutBlobSynchronous(UINT scanout_id,
                                                         UINT resource_id,
                                                         const VIOGPU_PRIMARY_SCANOUT_LAYOUT *layout,
                                                         BOOLEAN nativeResource = FALSE);
    VIOGPU_HOST_CONTEXT_RESULT AttachBackingSynchronous(UINT resource_id,
                                                        const GPU_MEM_ENTRY *entries,
                                                        UINT entry_count);
    VIOGPU_HOST_CONTEXT_RESULT DetachBackingSynchronous(UINT resource_id);
    VIOGPU_HOST_CONTEXT_RESULT UnrefResourceSynchronous(UINT resource_id);
    BOOLEAN QueryDisplayColor(_Out_ VIOGPU_DISPLAY_COLOR_RESPONSE *caps);
    VIOGPU_HOST_CONTEXT_RESULT SetResourceColor(_In_ const VIOGPU_SET_RESOURCE_COLOR *color);
    VIOGPU_HOST_CONTEXT_RESULT SetTargetTransform(ULONGLONG generation, const VIOGPU_DISPLAY_TRANSFORM *transform);
    VIOGPU_HOST_CONTEXT_RESULT SetScanoutSynchronous(UINT scanout_id,
                                                     UINT resource_id,
                                                     UINT width,
                                                     UINT height,
                                                     UINT x,
                                                     UINT y);
    VIOGPU_HOST_CONTEXT_RESULT TransferToHost2DSynchronous(UINT resource_id,
                                                           ULONGLONG offset,
                                                           UINT width,
                                                           UINT height,
                                                           UINT x,
                                                           UINT y);
    VIOGPU_HOST_CONTEXT_RESULT FlushResourceSynchronous(UINT resource_id, UINT width, UINT height, UINT x, UINT y,
                                                        BOOLEAN nativeResource = FALSE);
    BOOLEAN EnableSynchronousRequests(void);
    BOOLEAN IsSynchronousRequestsHealthy(void);
    NTSTATUS QuiesceSynchronousRequests(void);
    void CompleteSynchronousRequestTeardown(void);
    __declspec(noinline) void PoisonSynchronousRequests(void);
    /* Provenance for the first poison of the synchronous epoch.  Poisoning is
     * terminal until the device is stopped, so the caller that caused it is
     * the only way to tell a genuine protocol failure from mere contention. */
    ULONG SynchronousPoisonCallerRva(void);
    ULONG SynchronousEpochStateValue(void);
    ULONG SynchronousEpochGenerationValue(void);
    BOOLEAN GetFirstSynchronousTimeout(_Out_ VIOGPU_SYNCHRONOUS_TIMEOUT_DIAGNOSTIC *diagnostic);
    BOOLEAN GetFirstSynchronousAdmission(_Out_ VIOGPU_SYNCHRONOUS_ADMISSION_DIAGNOSTIC *diagnostic);
    BOOLEAN GetFirstQueueFailure(_Out_ VIOGPU_QUEUE_FAILURE_DIAGNOSTIC *diagnostic);
    /* Most completion-wait slices any synchronous request has needed. More than
     * one means the host stalled past a single slice and was waited out. */
    ULONG SynchronousLongestWaitSlices(void);

    /* ---- Native (per-context) synchronous channel -------------------------
     * There are two synchronous epochs inside this one CtrlQueue, not two queue
     * objects and not one entry point with a channel parameter.  That shape is
     * forced, not stylistic, so do not "simplify" it:
     *
     *   - check-contract.py pins the exact call expressions
     *     m_CtrlQueue.CreateResource2DSynchronous(resourceId,format,width,height),
     *     m_CtrlQueue.AttachBackingSynchronous(resourceId,entries,entryCount) and
     *     rollback=m_CtrlQueue.UnrefResourceSynchronous(resourceId);, so a second
     *     queue object would rename every one of them.
     *   - it also requires body.count("BeginSynchronousRequest()") == 1, with
     *     empty parens, in seven adapter-scoped methods, so adding a channel
     *     argument to the existing entry point turns all seven red.
     *   - and it pins SubmitSynchronousLocked by its exact three-parameter
     *     signature, with a literal &m_SynchronousEpochState read, one inline
     *     KeWaitForSingleObject and a timeout block that must begin with
     *     PoisonSynchronousRequests(), so that function cannot be parameterized
     *     either -- which is why SubmitNativeSynchronousLocked is a deliberate
     *     twin rather than shared code.
     *
     * The no-argument entry points therefore *are* the adapter channel.  Why the
     * split exists at all: on 58535 one application's GEM_NEW timing out poisoned
     * this single epoch, and because nothing re-arms it except
     * StartNativeContextTransport, every later synchronous control failed --
     * including the standard-2D CreateResource2DSynchronous/AttachBackingSynchronous
     * that MapApertureAllocation uses for DWM's primaries.  That produced 376
     * stage-MapHost STATUS_DEVICE_NOT_READY refusals and an adapter reset. */
    /* Re-arming a poisoned epoch without an adapter reset was designed and then
     * deliberately shelved.  Read this before rebuilding it.
     *
     * A poison is still a boot-lifetime latch: about thirty sites can set one --
     * submit timeouts, malformed-response classification, the Begin/Quiesce mutex
     * waits, native bring-up, and FailNativeContextAtAnyIrql -- while these Enable
     * helpers have exactly one caller between them (StartNativeContextTransport).
     * So the latch is real and the single re-arm point is real.
     *
     * It was shelved anyway, on evidence rather than taste.  The original design
     * paired the re-arm with single-descriptor reclamation, to make it safe to
     * re-arm after a request had been abandoned mid-flight.  No such abandonment
     * has ever been observed: the one captured Geekbench hang reported
     * NativeSynchronousFirstTimeoutValid = 0, so nothing timed out, and the
     * failure was an escalation-policy bug instead.  Reclamation would have been
     * built for a failure mode with no field evidence -- and it was never the real
     * blocker either, because an abandoned descriptor is already safe: the buffer
     * is retained off the free list, the terminal-claim protocol arbitrates
     * ownership, and VioGpuBuf::GetBuf grows the pool on demand.
     *
     * Rebuild it when, and only when, a snapshot shows a poisoned epoch beside
     * NativeHardwareResetState == 0.  Today every observed poison arrives with the
     * reset latch already set, and the reset re-arms the epoch anyway, so the
     * re-arm would buy nothing.  A poison without a latch is the case it would
     * buy something for; NativeSynchronousFirstTimeoutValid == 1 in any later
     * capture separately reopens the reclamation half on its own terms.
     *
     * If that trigger fires, the narrow version is the one to build: a poison with
     * no request in flight needs no reclamation at all, only the generation bump
     * these helpers already perform. */
    BOOLEAN EnableNativeSynchronousRequests(void);
    NTSTATUS QuiesceNativeSynchronousRequests(void);
    BOOLEAN IsNativeSynchronousRequestsHealthy(void);
    __declspec(noinline) void PoisonNativeSynchronousRequests(void);
    ULONG NativeSynchronousPoisonCallerRva(void);
    ULONG NativeSynchronousEpochStateValue(void);
    ULONG NativeSynchronousEpochGenerationValue(void);
    /* Per-channel, so a stall can be attributed to a channel.  The GEM_NEW submit
     * telemetry added in 58537 reads this one, not the adapter counter. */
    ULONG NativeSynchronousLongestWaitSlices(void);
    ULONG SynchronousLockOrderRefusals(void);
    ULONG NativeResourceIdRefusals(void);

    BOOLEAN CreateResource(UINT res_id, UINT format, UINT width, UINT height);
    BOOLEAN DestroyResource(UINT id);
    BOOLEAN SetScanout(UINT scan_id, UINT res_id, UINT width, UINT height, UINT x, UINT y);
    BOOLEAN ResFlush(UINT res_id, UINT width, UINT height, UINT x, UINT y, BOOLEAN nativeResource = FALSE);
    BOOLEAN TransferToHost2D(UINT res_id, ULONG offset, UINT width, UINT height, UINT x, UINT y);
    BOOLEAN AttachBacking(UINT res_id, PGPU_MEM_ENTRY ents, UINT nents);
    BOOLEAN DetachBacking(UINT id);

    BOOLEAN QueryDisplayInfo(UINT id, _Out_ PULONG xres, _Out_ PULONG yres);
    BOOLEAN QueryEdidInfo(UINT id, _Out_writes_bytes_(EDID_RAW_BLOCK_SIZE) PBYTE edid);

  private:
    static VOID CompleteNativeAhbOperation(PVOID context);
    static VOID CancelNativeAhbOperation(PVOID context);
    __declspec(noinline) BOOLEAN BeginSynchronousRequest(void);
    void EndSynchronousRequest(void);
    BOOLEAN SubmitSynchronousLocked(PGPU_VBUFFER buf, _Out_ PBOOLEAN release_buffer);
    __declspec(noinline) BOOLEAN SubmitSynchronousLocked(PGPU_VBUFFER buf,
                                                         _Out_ PBOOLEAN release_buffer,
                                                         _Out_ PBOOLEAN submitted);
    void RecordFirstSynchronousTimeout(PGPU_VBUFFER buf, NTSTATUS status, LONG64 epochState, ULONG_PTR caller);
    void RecordFirstSynchronousAdmission(ULONG reason, NTSTATUS status, ULONG_PTR caller);
    int QueueSynchronousBuffer(PGPU_VBUFFER buf, volatile LONG64 *epoch, LONG64 expected);
    __declspec(noinline) VIOGPU_HOST_CONTEXT_RESULT SubmitSynchronousNoDataLocked(PGPU_VBUFFER buf);
    BOOLEAN BeginNativeSynchronousRequest(void);
    void EndNativeSynchronousRequest(void);
    BOOLEAN IsNativeSynchronousOwnedByCurrentThread(void);
    BOOLEAN AdmitNativeResourceId(UINT resource_id);
    /* Deliberate twin of the three-parameter SubmitSynchronousLocked above; see
     * the channel note in the public section for why it cannot be shared code.
     * Keep the two in step: any change to the wait/poison/epoch protocol in one
     * belongs in the other. */
    __declspec(noinline) BOOLEAN SubmitNativeSynchronousLocked(PGPU_VBUFFER buf,
                                                              _Out_ PBOOLEAN release_buffer,
                                                              _Out_ PBOOLEAN submitted);
    KMUTEX m_SynchronousMutex;
    DECLSPEC_ALIGN(8) volatile LONG64 m_SynchronousEpochState;
    volatile LONG m_SynchronousPoisonCallerRva;
    volatile LONG m_SynchronousTimeoutPublication;
    volatile LONG m_SynchronousLongestWaitSlices;
    KMUTEX m_NativeSynchronousMutex;
    DECLSPEC_ALIGN(8) volatile LONG64 m_NativeSynchronousEpochState;
    volatile LONG m_NativeSynchronousPoisonCallerRva;
    volatile LONG m_NativeSynchronousLongestWaitSlices;
    /* Lock order is adapter-then-native and never the reverse: the native
     * methods take only their own epoch, while CreateNativeGuestAllocation
     * consults QueryNativeContextReadiness (capset queries, adapter channel)
     * before it takes the native one.  Only the native holder has to be tracked:
     * the check asks whether this thread already holds the native epoch, and
     * refuses it the adapter epoch instead of deadlocking. */
    DECLSPEC_ALIGN(8) volatile LONG64 m_NativeSynchronousOwner;
    volatile LONG m_SynchronousLockOrderRefusals;
    volatile LONG m_NativeResourceIdRefusals;
    VIOGPU_SYNCHRONOUS_TIMEOUT_DIAGNOSTIC m_FirstSynchronousTimeout;
    volatile LONG m_SynchronousAdmissionPublication;
    VIOGPU_SYNCHRONOUS_ADMISSION_DIAGNOSTIC m_FirstSynchronousAdmission;
    void RecordFirstQueueFailure(const GPU_VBUFFER *buf, ULONG stage, int result, ULONG queueFlags,
                                 UINT capacity, UINT outCount, UINT inCount);
    volatile LONG m_QueueFailurePublication;
    VIOGPU_QUEUE_FAILURE_DIAGNOSTIC m_FirstQueueFailure;
    KEVENT m_SynchronousQueueSpace;
    volatile LONG m_FenceIdr;
    KSPIN_LOCK m_NativeSubmitLock;
    LIST_ENTRY m_NativeSubmitBacklog;
    volatile LONG m_NativeSubmitBacklogPoisoned;
    /* Outer renderer fence and copied inner GEM timestamp share publication
     * order. The host's +1 bias and KGSL half-range ordering cap admission at
     * 0x7ffffffe; reset/cancel never recycle it. New CtrlQueue lifetime only. */
    ULONGLONG m_NativeSubmitSequence;
    VIOGPU_HOST_CONTEXT_RESPONSE_DIAGNOSTIC m_LastNativeContextResponseDiagnostic;
    VIOGPU_NATIVE_MAP_RESPONSE_DIAGNOSTIC m_LastNativeMapResponseDiagnostic;
};

class CrsrQueue : public VioGpuQueue
{
  public:
    PVOID AllocCursor(PGPU_VBUFFER *buf);
    UINT QueueCursor(PGPU_VBUFFER buf);
    PGPU_VBUFFER DequeueCursor(_Out_ UINT *len);
};
