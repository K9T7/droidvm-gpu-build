/* SPDX-License-Identifier: MIT */
#pragma once

#include "runtime-memory.h"
#include "wddm-copy-queue.h"
#include "adreno-compute-packet.h"

#include <vector>
#include <memory>
#include <variant>

namespace droidvm::adreno {

struct Resource;

// Stable allocation metadata outlives the runtime-owned heap slot when a
// resource-only buffer captures part of a committed buffer's GPU VA.
struct HeapStorage {
   Device *device;
   Allocation *allocation;
   bool cpu_visible;
};

struct Heap : HeapStorage {
   Heap(Device *owner, Allocation *memory, bool visible, Resource *paired = nullptr,
        Heap *following = nullptr, std::shared_ptr<HeapStorage> backing = {})
      : HeapStorage{owner, memory, visible}, resource(paired), next(following), storage(std::move(backing)) {}
   Resource *resource = nullptr;
   Heap *next = nullptr;
   std::shared_ptr<HeapStorage> storage{};
};

struct Resource {
   HeapStorage *heap;
   uint64_t bytes;
   uint32_t width = 0;
   uint32_t height = 0;
   uint32_t pitch = 0;
   DXGI_FORMAT format = DXGI_FORMAT_UNKNOWN;
   std::shared_ptr<HeapStorage> storage{};
   uint64_t offset = 0;
   bool captured = false;
   Resource *next = nullptr;
};

// The caller holds device.mutex. Compare raw UMD handles to live registered
// objects before dereferencing them; resource aliases have independent slots.
inline Heap *find_heap(Device &device, const void *handle)
{
   for (auto *heap = device.heaps; heap; heap = heap->next)
      if (heap == handle)
         return heap;
   return nullptr;
}

inline Resource *find_resource(Device &device, const void *handle)
{
   for (auto *resource = device.resources; resource; resource = resource->next)
      if (resource == handle)
         return resource;
   return nullptr;
}

inline void register_resource(Device &device, Resource &resource)
{
   resource.next = device.resources;
   device.resources = &resource;
}

inline void unregister_resource(Device &device, Resource &resource)
{
   for (auto **slot = &device.resources; *slot; slot = &(*slot)->next)
      if (*slot == &resource) {
         *slot = resource.next;
         return;
      }
}

inline HRESULT release_heap_storage(std::shared_ptr<HeapStorage> &storage)
{
   if (!storage || storage.use_count() != 1)
      return S_OK;
   const HRESULT status = free_allocation(*storage->device, *storage->allocation);
   if (FAILED(status))
      storage->allocation->associated = false;
   return status;
}

inline bool supported_color_format(DXGI_FORMAT format)
{
   return format == DXGI_FORMAT_R8G8B8A8_UNORM || format == DXGI_FORMAT_B8G8R8A8_UNORM;
}

struct RecordedCopy {
   Allocation *source;
   Allocation *destination;
   BufferCopyPacket commands;
};

struct RecordedDispatch {
   size_t preceding_copies;
   Allocation *output;
   uint64_t address;
   uint32_t bytes;
   std::array<uint32_t, 3> groups;
   std::shared_ptr<const std::vector<uint32_t>> spirv;
};

struct RecordedClear {
   size_t preceding_copies;
   Allocation *destination;
   uint32_t pitch;
   DXGI_FORMAT format;
   std::array<uint32_t, 4> rect;
   std::array<uint32_t, 4> color;
};

struct GraphicsShader {
   GraphicsShaderState registers;
   std::vector<uint32_t> machine_code;
};

struct RecordedDraw {
   size_t preceding_copies;
   Allocation *destination;
   uint32_t pitch;
   DXGI_FORMAT format;
   std::array<uint32_t, 4> rect;
   std::array<float, 6> viewport;
   GraphicsRasterState raster;
   std::shared_ptr<const GraphicsShader> vertex;
   std::shared_ptr<const GraphicsShader> pixel;
   const Allocation *index_allocation = nullptr;
   GraphicsDrawIndex index{};
};

struct RuntimeQueue {
   Device *device;
   RuntimeContext context;
   D3D12DDI_COMMAND_QUEUE_FLAGS flags;
   Allocation *command = nullptr;
   Allocation *compute_program = nullptr;
   Allocation *compute_completion = nullptr;
   Allocation *graphics_program = nullptr;
   HANDLE retirement_event = nullptr;
   uint32_t pending = 0;
   bool event_queued = false;
#ifdef DROIDVM_EXPERIMENTAL_COMPUTE
   std::shared_ptr<const GraphicsShader> graphics_vertex;
   std::shared_ptr<const GraphicsShader> graphics_pixel;
   std::array<uint32_t, 256> dispatch_commands{};
   size_t dispatch_words = 0;
   uint64_t dispatch_address = 0;
   uint32_t dispatch_bytes = 0;
   std::array<uint32_t, 3> dispatch_groups{};
   std::shared_ptr<const std::vector<uint32_t>> dispatch_shader;
#endif
};

struct RenderReference {
   const Allocation *allocation;
   uint32_t access;
};

struct RuntimeList;

struct AllocatorRecording {
   const RuntimeList *active = nullptr;
   uint64_t generation = 1;
   bool alive = true;
};

struct Allocator {
   Device *device;
   D3D12DDI_COMMAND_QUEUE_FLAGS flags;
   std::shared_ptr<AllocatorRecording> recording;
};

struct Fence {
   Device *device;
};

struct RuntimeList {
   Device *device;
   D3D12DDI_HRTCOMMANDLIST runtime;
   D3D12DDI_COMMAND_QUEUE_FLAGS flags;
   std::shared_ptr<AllocatorRecording> recording;
   uint64_t generation;
   std::vector<RecordedCopy> copies;
   std::vector<std::variant<RecordedDispatch, RecordedClear, RecordedDraw>> operations;
   const void *compute_root = nullptr;
   const void *pipeline = nullptr;
   uint64_t compute_output = 0;
   const void *buffer_descriptor_heap = nullptr;
   uint64_t compute_table = 0;
   const void *graphics_root = nullptr;
   const Resource *render_target = nullptr;
   D3D12DDI_PRIMITIVE_TOPOLOGY topology = D3D12DDI_PRIMITIVE_TOPOLOGY_UNDEFINED;
   D3D12DDI_VIEWPORT viewport{};
   D3D12DDI_RECT scissor{};
   D3D12DDI_INDEX_BUFFER_VIEW index{};
   HRESULT status = S_OK;
   bool closed = false;
};

inline HRESULT retire(RuntimeQueue &queue)
{
   if (!queue.pending)
      return S_OK;
   const auto &context = queue.context;
   const ULONGLONG start = GetTickCount64();
   if (queue.event_queued) {
      constexpr DWORD signaled = 0; // WAIT_OBJECT_0 in the Win32 ABI
      if (WaitForSingleObject(queue.retirement_event, 20) != signaled) {
         // A later signal on an unconsumed event must not wake a new submission.
         CloseHandle(queue.retirement_event);
         queue.retirement_event = nullptr;
      }
      queue.event_queued = false;
   }
   do {
      VIOGPU_WDDM_FENCE_INFO info{};
      info.Header = {VIOGPU_WDDM_ABI_MAGIC, VIOGPU_WDDM_ABI_VERSION, sizeof(info), 0};
      info.Opcode = VIOGPU_WDDM_ESCAPE_GET_COMPLETED_FENCE;
      info.ExpectedResetGeneration = context.generation;
      const HRESULT status = context_escape(context, &info, sizeof(info));
      if (FAILED(status))
         return status;
      if (!tu_wddm_validate_fence_info(&info, context.generation, context.native.ContextId))
         return DXGI_ERROR_DEVICE_REMOVED;
      if (info.CompletedFence == queue.pending) {
         queue.pending = 0;
         queue.device->submitted_work_pending = false;
         return S_OK;
      }
      Sleep(1);
   } while (GetTickCount64() - start < 5000);
   return DXGI_ERROR_DEVICE_HUNG;
}

inline void notify_retirement(RuntimeQueue &queue)
{
   const auto signal = queue.device->kernel.pfnSignalSynchronizationObject2Cb;
   if (!signal || queue.event_queued)
      return;
   if (!queue.retirement_event)
      queue.retirement_event = CreateEventW(nullptr, FALSE, FALSE, nullptr);
   if (!queue.retirement_event)
      return;
   D3DDDICB_SIGNALSYNCHRONIZATIONOBJECT2 request{};
   request.hContext = queue.context.buffers.hContext;
   request.Flags.EnqueueCpuEvent = 1;
   request.CpuEventHandle = queue.retirement_event;
   queue.event_queued = signal(queue.context.runtime_device, &request) == S_OK;
   if (!queue.event_queued) {
      CloseHandle(queue.retirement_event);
      queue.retirement_event = nullptr;
   }
}

template <unsigned Count>
inline HRESULT render_references(RuntimeQueue &queue, const RenderReference *references,
                                 uint32_t indirect_bytes)
{
   auto &device = *queue.device;
   auto &context = queue.context;

   struct RenderPacket {
      VIOGPU_WDDM_RENDER_COMMAND header;
      VIOGPU_WDDM_ALLOCATION_REFERENCE references[Count];
      NativeSubmission<Count> native;
   };
   constexpr UINT command_offset = offsetof(RenderPacket, native);
   constexpr UINT command_bytes = command_offset + sizeof(NativeSubmission<Count>);
   auto &buffers = context.buffers;
   if (!buffers.pCommandBuffer || buffers.CommandBufferSize < command_bytes ||
       !buffers.pAllocationList || buffers.AllocationListSize < Count ||
       !buffers.pPatchLocationList || buffers.PatchLocationListSize < Count)
      return E_FAIL;

   const uint32_t fence = device.submitted == UINT32_MAX ? 1 : device.submitted + 1;
   RenderPacket packet{};
   packet.header.Header = {VIOGPU_WDDM_ABI_MAGIC, VIOGPU_WDDM_ABI_VERSION, command_bytes, 0};
   packet.header.Opcode = VIOGPU_WDDM_RENDER_NATIVE_SUBMIT;
   packet.header.ExpectedResetGeneration = context.generation;
   packet.header.AllocationReferencesOffset = offsetof(RenderPacket, references);
   packet.header.AllocationReferenceCount = Count;
   packet.header.CommandStreamOffset = command_offset;
   packet.header.CommandStreamSize = sizeof(packet.native);
   packet.native = make_submission<Count>(context.native.SubmitQueueId, fence, indirect_bytes);

   for (unsigned i = 0; i < Count; ++i) {
      const auto &reference = references[i];
      if (!reference.allocation->resident)
         return DXGI_ERROR_INVALID_CALL;
      const bool read = reference.access & VIOGPU_WDDM_REFERENCE_READ;
      const bool write = reference.access & VIOGPU_WDDM_REFERENCE_WRITE;
      packet.native.buffers[i].flags = 0x0008 | (read ? 0x0001 : 0) | (write ? 0x0002 : 0);
      auto &entry = buffers.pAllocationList[i];
      entry = {};
      entry.hAllocation = reference.allocation->handle;
      entry.WriteOperation = write;
      auto &patch = buffers.pPatchLocationList[i];
      patch = {};
      patch.AllocationIndex = i;
      patch.PatchOffset = command_offset + copy_patch_offset(i);
      packet.references[i] = {i, reference.access, 0, reference.allocation->bytes, copy_patch_offset(i), 0};
   }
   std::memcpy(buffers.pCommandBuffer, &packet, command_bytes);

   D3DDDICB_RENDER render{};
   render.hContext = buffers.hContext;
   render.CommandLength = command_bytes;
   render.NumAllocations = render.NumPatchLocations = Count;
   render.pNewCommandBuffer = buffers.pCommandBuffer;
   render.NewCommandBufferSize = buffers.CommandBufferSize;
   render.pNewAllocationList = buffers.pAllocationList;
   render.NewAllocationListSize = buffers.AllocationListSize;
   render.pNewPatchLocationList = buffers.pPatchLocationList;
   render.NewPatchLocationListSize = buffers.PatchLocationListSize;
   const HRESULT status = device.kernel.pfnRenderCb(context.runtime_device, &render);
   buffers.pCommandBuffer = render.pNewCommandBuffer;
   buffers.CommandBufferSize = render.NewCommandBufferSize;
   buffers.pAllocationList = render.pNewAllocationList;
   buffers.AllocationListSize = render.NewAllocationListSize;
   buffers.pPatchLocationList = render.pNewPatchLocationList;
   buffers.PatchLocationListSize = render.NewPatchLocationListSize;
   if (FAILED(status))
      return status;
   device.submitted = queue.pending = fence;
   device.submitted_work_pending = true;
   notify_retirement(queue);
   return retire(queue);
}

template <unsigned Count>
inline HRESULT render_indirect(RuntimeQueue &queue, const Allocation *const (&allocations)[Count],
                               uint32_t indirect_bytes)
{
   RenderReference refs[Count];
   for (unsigned i = 0; i < Count; ++i)
      refs[i] = {allocations[i], i >= 2 ? VIOGPU_WDDM_REFERENCE_WRITE : VIOGPU_WDDM_REFERENCE_READ};
   return render_references<Count>(queue, refs, indirect_bytes);
}

inline HRESULT command_allocation(RuntimeQueue &queue)
{
   return queue.command ? S_OK : allocate(*queue.device, native_page, native_page, nullptr, &queue.command);
}

inline HRESULT submit_copies(RuntimeQueue &queue, const RecordedCopy *copies, size_t count)
{
   auto &device = *queue.device;
   HRESULT status = command_allocation(queue);
   if (FAILED(status))
      return status;
   void *map = nullptr;
   status = lock_allocation(device, *queue.command, &map);
   if (FAILED(status))
      return status;
   auto *indirect = static_cast<unsigned char *>(map);
   for (size_t i = 0; i < count; ++i)
      std::memcpy(indirect + i * sizeof(BufferCopyPacket), copies[i].commands.data(), sizeof(BufferCopyPacket));
   status = unlock_allocation(device, *queue.command);
   if (FAILED(status))
      return status;
   const Allocation *refs[] = {queue.command, copies[0].source, copies[0].destination};
   return render_indirect(queue, refs, count * sizeof(BufferCopyPacket));
}

inline HRESULT execute_copies(RuntimeQueue &queue, const std::vector<RecordedCopy> &copies, size_t first, size_t count)
{
   constexpr size_t max_batch = native_page / sizeof(BufferCopyPacket);
   while (first < count) {
      size_t end = first + 1;
      while (end < count && end - first < max_batch &&
             copies[end].source == copies[first].source &&
             copies[end].destination == copies[first].destination)
         ++end;
      const HRESULT status = submit_copies(queue, copies.data() + first, end - first);
      if (FAILED(status))
         return status;
      first = end;
   }
   return S_OK;
}

#ifdef DROIDVM_EXPERIMENTAL_COMPUTE
inline HRESULT execute_operations(RuntimeQueue &queue, const RuntimeList &list);
#endif

inline HRESULT execute(RuntimeQueue &queue, UINT count, const D3D12DDI_HCOMMANDLIST *lists)
{
   auto &device = *queue.device;
   const std::lock_guard<std::mutex> lock(device.mutex);
   if (FAILED(device.submit_status))
      return device.submit_status;
   if (count && !lists)
      return E_INVALIDARG;
   for (UINT i = 0; i < count; ++i) {
      const auto *list = static_cast<RuntimeList *>(lists[i].pDrvPrivate);
      if (!list || list->device != &device || list->flags != queue.flags || !list->closed || FAILED(list->status))
         return E_INVALIDARG;
      if (!list->recording->alive || list->generation != list->recording->generation)
         return DXGI_ERROR_INVALID_CALL;
   }
   for (UINT i = 0; i < count; ++i) {
      const auto &list = *static_cast<RuntimeList *>(lists[i].pDrvPrivate);
#ifdef DROIDVM_EXPERIMENTAL_COMPUTE
      if (!list.operations.empty()) {
         const HRESULT status = execute_operations(queue, list);
         if (FAILED(status))
            return device.submit_status = status;
         continue;
      }
#endif
      const HRESULT status = execute_copies(queue, list.copies, 0, list.copies.size());
      if (FAILED(status))
         return device.submit_status = status;
   }
   return S_OK;
}

inline void APIENTRY runtime_execute(D3D12DDI_HCOMMANDQUEUE handle, UINT count,
                                    const D3D12DDI_HCOMMANDLIST *lists)
{
   auto *queue = static_cast<RuntimeQueue *>(handle.pDrvPrivate);
   if (!queue)
      return;
   const HRESULT status = execute(*queue, count, lists);
   if (FAILED(status))
      queue->device->report_error({queue->context.runtime_device}, status);
}

inline void APIENTRY runtime_fence_operation(D3D12DDI_HCOMMANDQUEUE handle,
                                             D3D12DDIARG_FENCE_OPERATION *request)
{
   if (request)
      request->PhysicalAdapterMask = 0;
   auto *queue = static_cast<RuntimeQueue *>(handle.pDrvPrivate);
   if (!queue)
      return;
   auto &device = *queue->device;
   const auto *fence = request ? static_cast<const Fence *>(request->Fence.pDrvPrivate) : nullptr;
   HRESULT status = E_INVALIDARG;
   if (fence && fence->device == &device) {
      const std::lock_guard<std::mutex> lock(device.mutex);
      status = device.submit_status;
      if (SUCCEEDED(status)) {
         // Windows emits the synchronization packet on this runtime queue.
         // Our synchronous copy has already retired on its scheduler context.
         request->PhysicalAdapterMask = 1;
      }
   }
   if (FAILED(status))
      device.report_error({queue->context.runtime_device}, status);
}

inline void list_error(RuntimeList &list, HRESULT status)
{
   if (FAILED(list.status))
      return;
   list.status = status;
   list.device->report_list_error(list.runtime, status);
}

inline void APIENTRY runtime_record_copy(D3D12DDI_HCOMMANDLIST handle,
                                         D3D12DDIARG_BUFFER_PLACEMENT destination,
                                         D3D12DDIARG_BUFFER_PLACEMENT source, UINT64 bytes)
{
   auto *list = static_cast<RuntimeList *>(handle.pDrvPrivate);
   if (!list || FAILED(list->status) || !bytes)
      return;
   const auto &src = source.BaseAddress.UMD;
   const auto &dst = destination.BaseAddress.UMD;
   HRESULT status = E_INVALIDARG;
   {
      const std::lock_guard<std::mutex> lock(list->device->mutex);
      const auto *from = find_resource(*list->device, src.hResource.pDrvPrivate);
      const auto *to = find_resource(*list->device, dst.hResource.pDrvPrivate);
      if (!list->closed && from && to && !from->pitch && !to->pitch &&
          from->heap->allocation != to->heap->allocation) {
         RecordedCopy copy{from->heap->allocation, to->heap->allocation, {}};
         if (encode_buffer_copy({copy.source->address + from->offset, from->bytes, src.Offset},
                                {copy.destination->address + to->offset, to->bytes, dst.Offset}, bytes, copy.commands)) {
            try {
               list->copies.push_back(copy);
               status = S_OK;
            } catch (const std::bad_alloc &) { status = E_OUTOFMEMORY; }
         }
      }
   }
   if (FAILED(status))
      list_error(*list, status);
}

inline void APIENTRY runtime_close_list(D3D12DDI_HCOMMANDLIST handle)
{
   auto *list = static_cast<RuntimeList *>(handle.pDrvPrivate);
   if (!list)
      return;
   {
      const std::lock_guard<std::mutex> lock(list->device->mutex);
      if (list->recording->alive && list->recording->active == list) {
         list->recording->active = nullptr;
         list->closed = true;
         return;
      }
   }
   list->device->report_list_error(list->runtime, DXGI_ERROR_INVALID_CALL);
}

inline void APIENTRY runtime_reset_list(D3D12DDI_HCOMMANDLIST handle,
                                       const D3D12DDIARG_RESETCOMMANDLIST *request)
{
   auto *list = static_cast<RuntimeList *>(handle.pDrvPrivate);
   if (!list)
      return;
   auto *allocator = request ? static_cast<Allocator *>(request->hDrvCommandAllocator.pDrvPrivate) : nullptr;
   if (!allocator || allocator->device != list->device || allocator->flags != list->flags ||
       request->CommandListFlags) {
      list->device->report_list_error(list->runtime, E_INVALIDARG);
      return;
   }
   {
      const std::lock_guard<std::mutex> lock(list->device->mutex);
      if (list->closed && !allocator->recording->active) {
         auto copies = std::move(list->copies);
         auto operations = std::move(list->operations);
         copies.clear();
         operations.clear();
         *list = RuntimeList{list->device, list->runtime, list->flags, allocator->recording,
                             allocator->recording->generation, std::move(copies), std::move(operations)};
         allocator->recording->active = list;
         return;
      }
   }
   list->device->report_list_error(list->runtime, DXGI_ERROR_INVALID_CALL);
}

}
