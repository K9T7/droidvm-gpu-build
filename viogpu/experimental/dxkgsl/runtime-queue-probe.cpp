/* SPDX-License-Identifier: MIT */
#include "runtime-context.h"
#include "wddm-copy-queue.h"

#include <algorithm>
#include <cstddef>
#include <cstdio>
#include <cstring>
#include <map>
#include <vector>

#ifdef DROIDVM_EXPERIMENTAL_COMPUTE
#include "shader-probe-dxbc-tokens.h"
#include "root-data-shader-tokens.h"
#include "graphics-probe-dxbc-tokens.h"
#endif

namespace {

struct Runtime;
struct Queue {
   Runtime *runtime;
   D3DKMT_HANDLE kernel_context = 0;
   VIOGPU_WDDM_CONTEXT_INFO native{};
   unsigned created = 0;
   unsigned destroyed = 0;
   unsigned rendered = 0;
   uint32_t retired = 0;
   unsigned notifications = 0;
   unsigned completion_queries = 0;
   unsigned last_indirect_bytes = 0;
};

struct Runtime {
   struct ResourceHandles {
      D3DKMT_HANDLE resource;
      D3DKMT_HANDLE allocation;
   };
   tu_wddm_device device;
   Queue owner{this};
   std::map<HANDLE, ResourceHandles> resources;
   std::map<D3DKMT_HANDLE, bool> individual_allocations;
   unsigned individual_created = 0;
   unsigned individual_released = 0;
   unsigned allocated = 0;
   unsigned released = 0;
   unsigned paged = 0;
   unsigned evicted = 0;
   unsigned errors = 0;
   bool reject_escape = false;
   bool heap_only = false;
   bool buffer_alias = false;
   bool split_alias_copies = false;
   bool shared_alias_copy = false;
   bool barrier_alias_copy = false;
   bool use_events = true;
   bool measure = false;
   bool small_grid = false;
   bool variant_shader = false;
   bool bounded_view = false;
   bool descriptor_table = false;
   unsigned root_data_mode = 0;
   bool repeat_dispatch = false;
   bool direct_dispatch = false;
   bool color_clear = false;
   bool graphics_shader = false;
   bool graphics_draw = false;
   unsigned index_stride = 0;
   bool residency = false;
   bool bgra = false;
   bool packed_color = false;
   bool padded_color_readback = false;
};

struct Probe {
   tu_wddm_runtime *kernel;
   PFND3D12DDI_OPENADAPTER open_adapter;
   unsigned adapters = 0;
   bool heap_only = false;
   bool buffer_alias = false;
   bool split_alias_copies = false;
   bool shared_alias_copy = false;
   bool barrier_alias_copy = false;
   bool use_events = true;
   bool measure = false;
   bool small_grid = false;
   bool variant_shader = false;
   bool bounded_view = false;
   bool descriptor_table = false;
   unsigned root_data_mode = 0;
   bool repeat_dispatch = false;
   bool direct_dispatch = false;
   bool color_clear = false;
   bool graphics_shader = false;
   bool graphics_draw = false;
   unsigned index_stride = 0;
   bool residency = false;
   bool bgra = false;
   bool packed_color = false;
   bool padded_color_readback = false;
};

HRESULT kmt_status(NTSTATUS status)
{
   return status == 0 ? S_OK : HRESULT_FROM_NT(status);
}

HRESULT CALLBACK query(HANDLE handle, const D3DDDICB_QUERYADAPTERINFO *request)
{
   auto &adapter = static_cast<Runtime *>(handle)->device.adapter;
   D3DKMT_QUERYADAPTERINFO query{};
   query.hAdapter = adapter.handle;
   query.Type = KMTQAITYPE_UMDRIVERPRIVATE;
   query.pPrivateDriverData = request->pPrivateDriverData;
   query.PrivateDriverDataSize = request->PrivateDriverDataSize;
   return kmt_status(adapter.runtime->dispatch.QueryAdapterInfo(&query));
}

HRESULT CALLBACK create(D3D12DDI_HRTCOMMANDQUEUE handle, D3DDDICB_CREATECONTEXT *request)
{
   auto &queue = *static_cast<Queue *>(handle.handle);
   auto &device = queue.runtime->device;
   if (queue.kernel_context)
      return E_UNEXPECTED;
   D3DKMT_CREATECONTEXT context{};
   context.hDevice = device.handle;
   context.NodeOrdinal = request->NodeOrdinal;
   context.EngineAffinity = request->EngineAffinity;
   context.Flags = request->Flags;
   context.ClientHint = D3DKMT_CLIENTHINT_DX12;
   context.pPrivateDriverData = request->pPrivateDriverData;
   context.PrivateDriverDataSize = request->PrivateDriverDataSize;
   const HRESULT status = kmt_status(device.adapter.runtime->dispatch.CreateContext(&context));
   if (context.hContext) {
      ++queue.created;
      queue.kernel_context = context.hContext;
      request->hContext = &queue;
      request->pCommandBuffer = context.pCommandBuffer;
      request->CommandBufferSize = context.CommandBufferSize;
      request->pAllocationList = context.pAllocationList;
      request->AllocationListSize = context.AllocationListSize;
      request->pPatchLocationList = context.pPatchLocationList;
      request->PatchLocationListSize = context.PatchLocationListSize;
   }
   return status;
}

HRESULT CALLBACK destroy(D3D12DDI_HRTCOMMANDQUEUE handle, const D3DDDICB_DESTROYCONTEXT *request)
{
   auto &queue = *static_cast<Queue *>(handle.handle);
   if (request->hContext != &queue || !queue.kernel_context)
      return E_INVALIDARG;
   D3DKMT_DESTROYCONTEXT context{};
   context.hContext = queue.kernel_context;
   const HRESULT status = kmt_status(queue.runtime->device.adapter.runtime->dispatch.DestroyContext(&context));
   if (SUCCEEDED(status)) {
      ++queue.destroyed;
      queue.kernel_context = 0;
   }
   return status;
}

HRESULT CALLBACK escape(HANDLE handle, const D3DDDICB_ESCAPE *request)
{
   auto &runtime = *static_cast<Runtime *>(handle);
   auto *queue = static_cast<Queue *>(request->hContext);
   const bool context_info = request->PrivateDriverDataSize == sizeof(queue->native);
   const bool fence_info = request->PrivateDriverDataSize == sizeof(VIOGPU_WDDM_FENCE_INFO);
   if (request->hDevice != &runtime || !queue || queue->runtime != &runtime || !queue->kernel_context ||
       (!context_info && !fence_info))
      return E_INVALIDARG;
   if (runtime.reject_escape)
      return E_ACCESSDENIED;
   D3DKMT_ESCAPE call{};
   call.hAdapter = runtime.device.adapter.handle;
   call.hDevice = runtime.device.handle;
   call.Type = D3DKMT_ESCAPE_DRIVERPRIVATE;
   call.Flags = request->Flags;
   call.pPrivateDriverData = request->pPrivateDriverData;
   call.PrivateDriverDataSize = request->PrivateDriverDataSize;
   call.hContext = queue->kernel_context;
   const HRESULT status = kmt_status(runtime.device.adapter.runtime->dispatch.Escape(&call));
   if (SUCCEEDED(status) && context_info)
      queue->native = *static_cast<VIOGPU_WDDM_CONTEXT_INFO *>(request->pPrivateDriverData);
   if (SUCCEEDED(status) && fence_info) {
      ++queue->completion_queries;
      queue->retired = static_cast<const VIOGPU_WDDM_FENCE_INFO *>(request->pPrivateDriverData)->CompletedFence;
   }
   return status;
}

HRESULT CALLBACK create_owner(HANDLE handle, D3DDDICB_CREATECONTEXT *request)
{
   return create({&static_cast<Runtime *>(handle)->owner}, request);
}

HRESULT CALLBACK destroy_owner(HANDLE handle, const D3DDDICB_DESTROYCONTEXT *request)
{
   return destroy({&static_cast<Runtime *>(handle)->owner}, request);
}

HRESULT CALLBACK allocate(HANDLE handle, D3DDDICB_ALLOCATE *request)
{
   auto &runtime = *static_cast<Runtime *>(handle);
   auto &device = runtime.device;
   D3DKMT_CREATEALLOCATION call{};
   call.hDevice = device.handle;
   call.NumAllocations = request->NumAllocations;
   call.pAllocationInfo = request->pAllocationInfo;
   call.Flags.NonSecure = 1;
   call.Flags.CreateResource = request->hResource != nullptr;
   const HRESULT status = kmt_status(device.adapter.runtime->dispatch.CreateAllocation(&call));
   if (call.hResource)
      runtime.resources.emplace(request->hResource,
         Runtime::ResourceHandles{call.hResource, call.pAllocationInfo[0].hAllocation});
   if (!request->hResource) {
      for (UINT i = 0; i < call.NumAllocations; ++i) {
         const auto allocation = call.pAllocationInfo[i].hAllocation;
         if (allocation && runtime.individual_allocations.emplace(allocation, true).second)
            ++runtime.individual_created;
      }
   }
   request->hKMResource = call.hResource;
   if (SUCCEEDED(status))
      runtime.allocated += call.NumAllocations;
   return status;
}

HRESULT CALLBACK deallocate(HANDLE handle, const D3DDDICB_DEALLOCATE *request)
{
   auto &runtime = *static_cast<Runtime *>(handle);
   auto &device = runtime.device;
   D3DKMT_DESTROYALLOCATION2 call{};
   call.hDevice = device.handle;
   if (request->hResource) {
      const auto found = runtime.resources.find(request->hResource);
      if (found == runtime.resources.end())
         return E_INVALIDARG;
      call.hResource = found->second.resource;
   } else {
      call.AllocationCount = request->NumAllocations;
      call.phAllocationList = request->HandleList;
   }
   const HRESULT status = kmt_status(device.adapter.runtime->dispatch.DestroyAllocation2(&call));
   if (SUCCEEDED(status)) {
      runtime.resources.erase(request->hResource);
      if (!request->hResource)
         for (UINT i = 0; i < request->NumAllocations; ++i)
            runtime.individual_released += runtime.individual_allocations.erase(request->HandleList[i]);
      runtime.released += request->NumAllocations;
   }
   return status;
}

HRESULT CALLBACK create_paging(HANDLE handle, D3DDDICB_CREATEPAGINGQUEUE *request)
{
   auto &device = static_cast<Runtime *>(handle)->device;
   D3DKMT_CREATEPAGINGQUEUE call{};
   call.hDevice = device.handle;
   call.Priority = request->Priority;
   call.PhysicalAdapterIndex = request->PhysicalAdapterIndex;
   const HRESULT status = kmt_status(device.adapter.runtime->dispatch.CreatePagingQueue(&call));
   request->hPagingQueue = call.hPagingQueue;
   request->hSyncObject = call.hSyncObject;
   request->FenceValueCPUVirtualAddress = call.FenceValueCPUVirtualAddress;
   return status;
}

HRESULT CALLBACK destroy_paging(HANDLE handle, const D3DDDI_DESTROYPAGINGQUEUE *request)
{
   auto &device = static_cast<Runtime *>(handle)->device;
   auto call = *request;
   return kmt_status(device.adapter.runtime->dispatch.DestroyPagingQueue(&call));
}

HRESULT CALLBACK page_in(HANDLE handle, D3DDDI_MAKERESIDENT *request)
{
   auto &runtime = *static_cast<Runtime *>(handle);
   const NTSTATUS status = runtime.device.adapter.runtime->dispatch.MakeResident(request);
   if (status == 0 || status == 0x103)
      runtime.paged += request->NumAllocations;
   return status == 0x103 ? E_PENDING : kmt_status(status);
}

HRESULT CALLBACK page_out(HANDLE handle, D3DDDICB_EVICT *request)
{
   auto &runtime = *static_cast<Runtime *>(handle);
   auto &device = runtime.device;
   D3DKMT_EVICT call{};
   call.hDevice = device.handle;
   call.NumAllocations = request->NumAllocations;
   call.AllocationList = request->AllocationList;
   call.Flags = request->Flags;
   const HRESULT status = kmt_status(device.adapter.runtime->dispatch.Evict(&call));
   request->NumBytesToTrim = call.NumBytesToTrim;
   if (SUCCEEDED(status))
      runtime.evicted += call.NumAllocations;
   return status;
}

HRESULT CALLBACK wait_paging(HANDLE handle, const D3DDDICB_WAITFORSYNCHRONIZATIONOBJECTFROMCPU *request)
{
   auto &device = static_cast<Runtime *>(handle)->device;
   D3DKMT_WAITFORSYNCHRONIZATIONOBJECTFROMCPU call{};
   call.hDevice = device.handle;
   call.ObjectCount = request->ObjectCount;
   call.ObjectHandleArray = request->ObjectHandleArray;
   call.FenceValueArray = request->FenceValueArray;
   call.hAsyncEvent = request->hAsyncEvent;
   call.Flags = request->Flags;
   return kmt_status(device.adapter.runtime->dispatch.WaitForSynchronizationObjectFromCpu(&call));
}

HRESULT CALLBACK runtime_page_in(D3D12DDI_HRTDEVICE handle, D3D12DDI_HRTPAGINGQUEUE queue,
                                 D3DDDI_MAKERESIDENT *request)
{
   const auto *owned = static_cast<const D3DDDICB_CREATEPAGINGQUEUE *>(queue.handle);
   if (!owned || !owned->hPagingQueue || request->hPagingQueue)
      return E_INVALIDARG;
   request->hPagingQueue = owned->hPagingQueue;
   return page_in(handle.handle, request);
}

HRESULT CALLBACK runtime_evict(D3D12DDI_HRTDEVICE handle, const D3DDDICB_EVICT *request)
{
   auto evict = *request;
   return page_out(handle.handle, &evict);
}

HRESULT CALLBACK lock(HANDLE handle, D3DDDICB_LOCK2 *request)
{
   auto &device = static_cast<Runtime *>(handle)->device;
   auto *call = reinterpret_cast<PFND3DKMT_LOCK2>(
      GetProcAddress(device.adapter.runtime->dispatch.gdi32, "D3DKMTLock2"));
   if (!call)
      return E_NOTIMPL;
   D3DKMT_LOCK2 args{device.handle, request->hAllocation, request->Flags, nullptr};
   const HRESULT status = kmt_status(call(&args));
   request->pData = args.pData;
   return status;
}

HRESULT CALLBACK unlock(HANDLE handle, const D3DDDICB_UNLOCK2 *request)
{
   auto &device = static_cast<Runtime *>(handle)->device;
   auto *call = reinterpret_cast<PFND3DKMT_UNLOCK2>(
      GetProcAddress(device.adapter.runtime->dispatch.gdi32, "D3DKMTUnlock2"));
   if (!call)
      return E_NOTIMPL;
   D3DKMT_UNLOCK2 args{device.handle, request->hAllocation};
   return kmt_status(call(&args));
}

HRESULT CALLBACK render(HANDLE handle, D3DDDICB_RENDER *request)
{
   auto &runtime = *static_cast<Runtime *>(handle);
   auto *queue = static_cast<Queue *>(request->hContext);
   if (!queue || queue->runtime != &runtime || !queue->kernel_context)
      return E_INVALIDARG;
   D3DKMT_RENDER call{};
   call.hContext = queue->kernel_context;
   call.CommandLength = request->CommandLength;
   call.CommandOffset = request->CommandOffset;
   call.AllocationCount = request->NumAllocations;
   call.PatchLocationCount = request->NumPatchLocations;
   call.pNewCommandBuffer = request->pNewCommandBuffer;
   call.NewCommandBufferSize = request->NewCommandBufferSize;
   call.pNewAllocationList = request->pNewAllocationList;
   call.NewAllocationListSize = request->NewAllocationListSize;
   call.pNewPatchLocationList = request->pNewPatchLocationList;
   call.NewPatchLocationListSize = request->NewPatchLocationListSize;
   VIOGPU_WDDM_RENDER_COMMAND header{};
   if (request->CommandLength < sizeof(header) || !request->pNewCommandBuffer)
      return E_INVALIDARG;
   const auto *stream = static_cast<const unsigned char *>(request->pNewCommandBuffer);
   std::memcpy(&header, stream, sizeof(header));
   droidvm::adreno::CopySubmission packet{};
   if (header.CommandStreamOffset > request->CommandLength)
      return E_INVALIDARG;
   const auto *command = stream + header.CommandStreamOffset;
   const size_t remaining = request->CommandLength - header.CommandStreamOffset;
   uint32_t indirect_bytes = 0;
   if (header.AllocationReferenceCount == 2) {
      droidvm::adreno::NativeSubmission<2> clear{};
      if (sizeof(clear) > remaining)
         return E_INVALIDARG;
      std::memcpy(&clear, command, sizeof(clear));
      indirect_bytes = clear.command.size;
   } else if (header.AllocationReferenceCount == 5) {
      droidvm::adreno::NativeSubmission<5> indexed{};
      if (sizeof(indexed) > remaining)
         return E_INVALIDARG;
      std::memcpy(&indexed, command, sizeof(indexed));
      indirect_bytes = indexed.command.size;
   } else if (header.AllocationReferenceCount == 4) {
      droidvm::adreno::NativeSubmission<4> compute{};
      if (sizeof(compute) > remaining)
         return E_INVALIDARG;
      std::memcpy(&compute, command, sizeof(compute));
      indirect_bytes = compute.command.size;
   } else {
      if (header.AllocationReferenceCount != 3 || sizeof(packet) > remaining)
         return E_INVALIDARG;
      std::memcpy(&packet, command, sizeof(packet));
      indirect_bytes = packet.command.size;
   }
   if (runtime.graphics_draw && queue->rendered == 2 && indirect_bytes && indirect_bytes <= 4096) {
      D3DDDICB_LOCK2 indirect{request->pNewAllocationList[0].hAllocation};
      if (SUCCEEDED(lock(handle, &indirect))) {
         if (indirect.pData) {
            std::printf("draw_pm4");
            const auto *words = static_cast<const uint32_t *>(indirect.pData);
            for (unsigned i = 0; i < indirect_bytes / sizeof(uint32_t); ++i)
               std::printf(" %08x", words[i]);
            std::printf("\n");
         }
         const D3DDDICB_UNLOCK2 release{indirect.hAllocation};
         const HRESULT unlocked = unlock(handle, &release);
         if (FAILED(unlocked))
            return unlocked;
      }
   }
   const HRESULT status = kmt_status(runtime.device.adapter.runtime->dispatch.Render(&call));
   request->pNewCommandBuffer = call.pNewCommandBuffer;
   request->NewCommandBufferSize = call.NewCommandBufferSize;
   request->pNewAllocationList = call.pNewAllocationList;
   request->NewAllocationListSize = call.NewAllocationListSize;
   request->pNewPatchLocationList = call.pNewPatchLocationList;
   request->NewPatchLocationListSize = call.NewPatchLocationListSize;
   if (SUCCEEDED(status)) {
      ++queue->rendered;
      queue->last_indirect_bytes = indirect_bytes;
   }
   std::printf("Render handle=%u status=0x%08lx\n", queue->kernel_context, static_cast<unsigned long>(status));
   return status;
}

HRESULT CALLBACK signal_retirement(HANDLE handle, const D3DDDICB_SIGNALSYNCHRONIZATIONOBJECT2 *request)
{
   auto &runtime = *static_cast<Runtime *>(handle);
   auto *queue = static_cast<Queue *>(request->hContext);
   if (!queue || queue->runtime != &runtime || !queue->kernel_context || request->ObjectCount ||
       request->BroadcastContextCount || !request->Flags.EnqueueCpuEvent || !request->CpuEventHandle)
      return E_INVALIDARG;
   const auto signal = reinterpret_cast<PFND3DKMT_SIGNALSYNCHRONIZATIONOBJECT2>(
      GetProcAddress(runtime.device.adapter.runtime->dispatch.gdi32, "D3DKMTSignalSynchronizationObject2"));
   if (!signal)
      return E_NOTIMPL;
   D3DKMT_SIGNALSYNCHRONIZATIONOBJECT2 call{};
   call.hContext = queue->kernel_context;
   call.Flags = request->Flags;
   call.CpuEventHandle = request->CpuEventHandle;
   const HRESULT status = kmt_status(signal(&call));
   if (status == S_OK)
      ++queue->notifications;
   return status;
}

void CALLBACK report_error(D3D10DDI_HRTDEVICE handle, HRESULT status)
{
   ++static_cast<Runtime *>(handle.handle)->errors;
   std::printf("SetErrorCb 0x%08lx\n", static_cast<unsigned long>(status));
}

void CALLBACK report_list_error(D3D12DDI_HRTCOMMANDLIST handle, HRESULT status)
{
   report_error({handle.handle}, status);
}

using Storage = std::vector<std::max_align_t>;

Storage storage(SIZE_T size)
{
   return Storage((size + sizeof(std::max_align_t) - 1) / sizeof(std::max_align_t));
}

#ifdef DROIDVM_EXPERIMENTAL_COMPUTE
template <typename Run>
bool with_graphics_shaders(Runtime &runtime, D3D12DDI_HDEVICE device,
                           const D3D12DDI_DEVICE_FUNCS_CORE_0003 &core, Run run)
{
   D3D12DDI_ROOT_SIGNATURE signature{};
   const D3D12DDIARG_CREATE_ROOT_SIGNATURE_0001 root_desc{&signature, 1};
   auto root_slot = storage(core.pfnCalcPrivateRootSignatureSize(device, &root_desc));
   const D3D12DDI_HROOTSIGNATURE root{root_slot.data()};
   if (FAILED(core.pfnCreateRootSignature(device, &root_desc, root)))
      return false;

   D3D12DDIARG_SIGNATURE_ENTRY vertex_input{D3D10_SB_NAME_VERTEX_ID, 0, 1,
      D3D10_SB_REGISTER_COMPONENT_UINT32, {}};
   D3D12DDIARG_SIGNATURE_ENTRY position{D3D10_SB_NAME_POSITION, 0, 0xf,
      D3D10_SB_REGISTER_COMPONENT_FLOAT32, {}};
   D3D12DDIARG_SIGNATURE_ENTRY target{D3D10_SB_NAME_UNDEFINED, 0, 0xf,
      D3D10_SB_REGISTER_COMPONENT_FLOAT32, {}};
   D3D12DDIARG_STAGE_IO_SIGNATURES vs{}, ps{};
   vs.pInputSignatureDeprecated = &vertex_input;
   vs.NumInputSignatureEntries = 1;
   vs.pOutputSignatureDeprecated = &position;
   vs.NumOutputSignatureEntries = ps.NumOutputSignatureEntries = 1;
   ps.pOutputSignatureDeprecated = &target;
   const UINT *tokens[] = {vertex_tokens, pixel_tokens};
   const D3D12DDIARG_STAGE_IO_SIGNATURES *io[] = {&vs, &ps};
   const auto callbacks = {core.pfnCreateVertexShader, core.pfnCreatePixelShader};
   Storage slots[2];
   D3D12DDI_HSHADER shaders[2];
   unsigned stage = 0;
   bool pass = true;
   for (const auto create : callbacks) {
      slots[stage] = storage(core.pfnCalcPrivateShaderSize(device, tokens[stage], root, io[stage]));
      shaders[stage] = {slots[stage].data()};
      const unsigned errors = runtime.errors;
      create(device, tokens[stage], root, shaders[stage], io[stage], {});
      pass = pass && runtime.errors == errors;
      ++stage;
   }
   std::printf("Native graphics shader stages=%u errors=%u compile_pass=%u\n", stage, runtime.errors, pass);
   if (pass)
      pass = run(root, shaders[0], shaders[1]);
   for (const auto shader : shaders)
      core.pfnDestroyShader(device, shader);
   core.pfnDestroyRootSignature(device, root);
   return pass;
}

#include "color-probe.inc"

bool compute_and_read(Runtime &runtime, D3D12DDI_HDEVICE device, const D3D12DDI_DEVICE_FUNCS_CORE_0003 &core,
                      const D3D12DDI_COMMAND_LIST_FUNCS_3D_0003 &commands,
                      const D3D12DDI_COMMAND_QUEUE_FUNCS_CORE_0001 &queue_funcs)
{
   constexpr UINT page = 4096;
   constexpr uint32_t guard = 0xdeaddead;
   constexpr uint32_t offset = 256;
   D3D12DDIARG_CREATERESOURCE_0003 buffer{};
   buffer.ResourceType = D3D12DDI_RT_BUFFER;
   buffer.Width = runtime.bounded_view && !runtime.descriptor_table ? offset + 6 * sizeof(uint32_t) : page;
   buffer.Height = buffer.DepthOrArraySize = buffer.MipLevels = buffer.SampleDesc.Count = 1;
   buffer.Layout = D3D12DDI_TL_ROW_MAJOR;
   buffer.Flags = D3D12DDI_RESOURCE_FLAG_0022_UNORDERED_ACCESS;
   buffer.InitialResourceState = D3D12DDI_RESOURCE_STATE_UNORDERED_ACCESS;
   D3D12DDIARG_CREATEHEAP_0001 heap_desc{};
   heap_desc.Flags = D3D12DDI_HEAP_FLAG_BUFFERS;
   heap_desc.CPUPageProperty = D3D12DDI_CPU_PAGE_PROPERTY_WRITE_BACK;
   heap_desc.CreationNodeMask = heap_desc.VisibleNodeMask = 1;
   const auto sizes = core.pfnCalcPrivateHeapAndResourceSizes(device, &heap_desc, &buffer);
   auto heap_slot = storage(sizes.Heap);
   auto resource_slot = storage(sizes.Resource);
   const D3D12DDI_HHEAP heap{heap_slot.data()};
   const D3D12DDI_HRESOURCE resource{resource_slot.data()};
   const HRESULT heap_status = core.pfnCreateHeapAndResource(device, &heap_desc, heap, {&resource_slot},
                                                              &buffer, nullptr, resource);
   if (FAILED(heap_status)) {
      std::printf("Compute heap status=0x%08lx\n", static_cast<unsigned long>(heap_status));
      return false;
   }

   Storage input_heap_slot = storage(sizes.Heap), input_resource_slot = storage(sizes.Resource);
   const D3D12DDI_HHEAP input_heap{input_heap_slot.data()};
   const D3D12DDI_HRESOURCE input_resource{input_resource_slot.data()};
   HRESULT input_status = S_OK;
   bool input_created = false;
   constexpr UINT input_offset = 256, input_index = 7, input_value = 0x1357abcd;
   uint64_t input_address = 0;
   if (runtime.root_data_mode >= 2) {
      auto input_desc = buffer;
      input_desc.Flags = {};
      input_desc.Width = page;
      input_desc.InitialResourceState = D3D12DDI_RESOURCE_STATE_VERTEX_AND_CONSTANT_BUFFER;
      input_status = core.pfnCreateHeapAndResource(device, &heap_desc, input_heap, {&input_resource_slot},
                                                  &input_desc, nullptr, input_resource);
      input_created = input_status == S_OK;
      void *input_map = nullptr;
      if (input_status == S_OK && core.pfnMapHeap(device, input_heap, &input_map) == S_OK && input_map) {
         std::fill_n(static_cast<uint32_t *>(input_map), page / 4, 0xc0ffee01);
         auto *words = reinterpret_cast<uint32_t *>(static_cast<unsigned char *>(input_map) + input_offset);
         words[0] = input_index; words[1] = input_value;
         core.pfnUnmapHeap(device, input_heap);
         input_address = core.pfnCheckResourceVirtualAddress(device, input_resource) + input_offset;
      } else {
         input_status = E_FAIL;
      }
   }

   Queue physical{&runtime};
   D3D12DDIARG_CREATECOMMANDQUEUE_0001 queue{};
   queue.QueueFlags = runtime.direct_dispatch ? D3D12DDI_COMMAND_QUEUE_FLAG_3D : D3D12DDI_COMMAND_QUEUE_FLAG_COMPUTE;
   queue.hRTCommandQueue = {&physical};
   auto queue_slot = storage(core.pfnCalcPrivateCommandQueueSize(device, &queue));
   queue.hDrvCommandQueue = {queue_slot.data()};
   const HRESULT queue_status = core.pfnCreateCommandQueue(device, &queue);
   D3D12DDIARG_CREATECOMMANDALLOCATOR allocator{};
   allocator.QueueFlags = queue.QueueFlags;
   auto allocator_slot = storage(core.pfnCalcPrivateCommandAllocatorSize(device, &allocator));
   allocator.hDrvCommandAllocator = {allocator_slot.data()};
   const HRESULT allocator_status = core.pfnCreateCommandAllocator(device, &allocator);
   D3D12DDIARG_CREATE_COMMAND_LIST_0001 list{};
   list.hDrvCommandAllocator = allocator.hDrvCommandAllocator;
   list.QueueFlags = queue.QueueFlags;
   list.hRTCommandList = {&runtime};
   auto list_slot = storage(core.pfnCalcPrivateCommandListSize(device, &list));
   list.hDrvCommandList = {list_slot.data()};
   const HRESULT list_status = SUCCEEDED(allocator_status) ? core.pfnCreateCommandList(device, &list) : E_FAIL;

   D3D12DDI_ROOT_PARAMETER parameters[2]{};
   auto &parameter = parameters[0];
   parameter.ParameterType = D3D12DDI_ROOT_PARAMETER_TYPE_UAV;
   D3D12DDI_DESCRIPTOR_RANGE uav_range{D3D12DDI_DESCRIPTOR_RANGE_TYPE_UAV, 1, 0, 0, 0};
   if (runtime.descriptor_table) {
      parameter.ParameterType = D3D12DDI_ROOT_PARAMETER_TYPE_DESCRIPTOR_TABLE;
      parameter.DescriptorTable = {1, &uav_range};
   }
   D3D12DDI_ROOT_SIGNATURE signature{};
   signature.NumParameters = runtime.root_data_mode ? 2 : 1;
   signature.pRootParameters = parameters;
   D3D12DDI_DESCRIPTOR_RANGE cbv_range{D3D12DDI_DESCRIPTOR_RANGE_TYPE_CBV, 1, 0, 0, 0};
   if (runtime.root_data_mode == 1) {
      parameters[1].ParameterType = D3D12DDI_ROOT_PARAMETER_TYPE_32BIT_CONSTANTS;
      parameters[1].Constants.Num32BitValues = 4;
   } else if (runtime.root_data_mode == 2) {
      parameters[1].ParameterType = D3D12DDI_ROOT_PARAMETER_TYPE_CBV;
   } else if (runtime.root_data_mode == 3) {
      parameters[1].ParameterType = D3D12DDI_ROOT_PARAMETER_TYPE_DESCRIPTOR_TABLE;
      parameters[1].DescriptorTable = {1, &cbv_range};
   }
   const D3D12DDIARG_CREATE_ROOT_SIGNATURE_0001 root_desc{&signature, 1};
   auto root_slot = storage(core.pfnCalcPrivateRootSignatureSize(device, &root_desc));
   const D3D12DDI_HROOTSIGNATURE root{root_slot.data()};
   const HRESULT root_status = core.pfnCreateRootSignature(device, &root_desc, root);
   std::vector<uint32_t> shader_tokens = runtime.root_data_mode
      ? std::vector<uint32_t>(std::begin(root_data_tokens), std::end(root_data_tokens))
      : std::vector<uint32_t>(std::begin(probe_tokens), std::end(probe_tokens));
   if (runtime.variant_shader && !runtime.root_data_mode)
      shader_tokens[31] = 7; // Use a different stride between Z workgroup planes.
   auto shader_slot = storage(core.pfnCalcPrivateShaderSize(device, shader_tokens.data(), root, nullptr));
   const D3D12DDI_HSHADER shader{shader_slot.data()};
   if (SUCCEEDED(root_status))
      core.pfnCreateComputeShader(device, shader_tokens.data(), root, shader, D3D12DDI_CREATE_SHADER_FLAG_NONE);
   D3D12DDIARG_CREATE_PIPELINE_STATE_0001 pipeline{};
   pipeline.hComputeShader = shader;
   pipeline.hRootSignature = root;
   auto pipeline_slot = storage(core.pfnCalcPrivatePipelineStateSize(device, &pipeline));
   pipeline.hDrvPipelineState = {pipeline_slot.data()};
   const HRESULT pipeline_status = SUCCEEDED(root_status) && !runtime.errors
      ? core.pfnCreatePipelineState(device, &pipeline) : E_FAIL;
   std::printf("Compute queue status=0x%08lx context=%u queue=%u allocator=0x%08lx list=0x%08lx "
               "root=0x%08lx pipeline=0x%08lx\n", static_cast<unsigned long>(queue_status),
               physical.native.ContextId, physical.native.SubmitQueueId, static_cast<unsigned long>(allocator_status),
               static_cast<unsigned long>(list_status), static_cast<unsigned long>(root_status),
               static_cast<unsigned long>(pipeline_status));

   bool descriptors_ok = !runtime.descriptor_table;
   D3D12DDIARG_CREATE_DESCRIPTOR_HEAP_0001 descriptor_desc{
      D3D12DDI_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV, 4, D3D12DDI_DESCRIPTOR_HEAP_FLAG_CPU_VISIBLE, 1};
   Storage descriptor_slots[2];
   D3D12DDI_HDESCRIPTORHEAP descriptor_heaps[2]{};
   bool descriptor_created[2]{};
   D3D12DDI_GPU_DESCRIPTOR_HANDLE table{}, input_table{};
   if (runtime.descriptor_table) {
      for (unsigned i = 0; i < 2; ++i) {
         if (i)
            descriptor_desc.Flags |= D3D12DDI_DESCRIPTOR_HEAP_FLAG_SHADER_VISIBLE;
         descriptor_slots[i] = storage(core.pfnCalcPrivateDescriptorHeapSize(device, &descriptor_desc));
         descriptor_heaps[i] = {descriptor_slots[i].data()};
         descriptor_created[i] = !descriptor_slots[i].empty() &&
            core.pfnCreateDescriptorHeap(device, &descriptor_desc, descriptor_heaps[i]) == S_OK;
      }
      if (descriptor_created[0] && descriptor_created[1]) {
         const auto source = core.pfnGetCPUDescriptorHandleForHeapStart(device, descriptor_heaps[0]);
         const auto target = core.pfnGetCPUDescriptorHandleForHeapStart(device, descriptor_heaps[1]);
         const auto gpu = core.pfnGetGPUDescriptorHandleForHeapStart(device, descriptor_heaps[1]);
         const auto stride = core.pfnGetDescriptorSizeInBytes(device, descriptor_desc.Type);
         D3D12DDIARG_CREATE_UNORDERED_ACCESS_VIEW_0002 uav{};
         uav.hDrvResource = resource;
         uav.ResourceDimension = D3D12DDI_RD_BUFFER;
         uav.Buffer.FirstElement = offset / 4;
         uav.Buffer.NumElements = runtime.bounded_view ? 6 : (page - offset) / 4;
         uav.Buffer.StructureByteStride = 4;
         if (runtime.root_data_mode) {
            uav.Format = DXGI_FORMAT_R32_TYPELESS;
            uav.Buffer.StructureByteStride = 0;
            uav.Buffer.Flags = D3D12DDI_BUFFER_UAV_FLAG_RAW;
         }
         core.pfnCreateUnorderedAccessView(device, &uav, source);
         const D3D12DDI_CPU_DESCRIPTOR_HANDLE middle{source.ptr + stride};
         core.pfnCopyDescriptorsSimple(device, 1, middle, source, descriptor_desc.Type);
         const D3D12DDI_CPU_DESCRIPTOR_HANDLE final{target.ptr + 2 * stride};
         core.pfnCopyDescriptors(device, 1, &final, nullptr, 1, &middle, nullptr, descriptor_desc.Type);
         // Source slot replacement must not change the descriptor copy.
         uav.hDrvResource = {};
         core.pfnCreateUnorderedAccessView(device, &uav, source);
         core.pfnCreateUnorderedAccessView(device, &uav, middle);
         table = {gpu.ptr + 2 * stride};
         if (runtime.root_data_mode == 3 && input_address) {
            const D3D12DDI_CONSTANT_BUFFER_VIEW_DESC cbv{input_address, 256, 0};
            core.pfnCreateConstantBufferView(device, &cbv, middle);
            const D3D12DDI_CPU_DESCRIPTOR_HANDLE input_target{target.ptr + 3 * stride};
            core.pfnCopyDescriptorsSimple(device, 1, input_target, middle, descriptor_desc.Type);
            input_table = {gpu.ptr + 3 * stride};
         }
         descriptors_ok = gpu.ptr && stride && !runtime.errors;
         std::printf("Compute descriptor table elements=%u buffer_bytes=%llu copied=2 sources_null=2 pass=%u\n",
                     runtime.bounded_view ? 6u : (page - offset) / 4,
                     static_cast<unsigned long long>(buffer.Width), descriptors_ok);
      }
   }
   bool exact = false;
   void *mapped = nullptr;
   const auto address = core.pfnCheckResourceVirtualAddress(device, resource);
   const uint32_t depth = runtime.root_data_mode || runtime.small_grid ? 1 : 2;
   const uint32_t written = runtime.root_data_mode ? (runtime.bounded_view ? 0 : 1) :
      runtime.bounded_view ? 6 : 6 * depth;
   const unsigned dispatch_count = runtime.repeat_dispatch ? 12 : 1;
   if (SUCCEEDED(queue_status) && SUCCEEDED(list_status) && SUCCEEDED(pipeline_status) && SUCCEEDED(input_status) && descriptors_ok && address &&
       SUCCEEDED(core.pfnMapHeap(device, heap, &mapped)) && mapped) {
      std::fill_n(static_cast<uint32_t *>(mapped), page / 4, guard);
      core.pfnUnmapHeap(device, heap);
      commands.pfnSetComputeRootSignature(list.hDrvCommandList, root);
      commands.pfnSetPipelineState(list.hDrvCommandList, pipeline.hDrvPipelineState);
      const auto bind_output = [&] {
         if (runtime.descriptor_table) {
            commands.pfnSetDescriptorHeaps(list.hDrvCommandList, 1, &descriptor_heaps[1]);
            commands.pfnSetComputeRootDescriptorTable(list.hDrvCommandList, 0, table);
         } else {
            commands.pfnSetComputeRootUnorderedAccessView(list.hDrvCommandList, 0, address + offset);
         }
      };
      const auto bind_input = [&] {
         if (runtime.root_data_mode == 1) {
            const UINT tail[]{input_value, 0, 0};
            commands.pfnSetComputeRoot32BitConstant(list.hDrvCommandList, 1, input_index, 0);
            commands.pfnSetComputeRoot32BitConstants(list.hDrvCommandList, 1, 3, tail, 1);
         } else if (runtime.root_data_mode == 2) {
            commands.pfnSetComputeRootConstantBufferView(list.hDrvCommandList, 1, input_address);
         } else if (runtime.root_data_mode == 3) {
            commands.pfnSetComputeRootDescriptorTable(list.hDrvCommandList, 1, input_table);
         }
      };
      bind_output(); bind_input();
      if (commands.pfnClearRootArguments) {
         commands.pfnClearRootArguments(list.hDrvCommandList);
         bind_output(); bind_input();
      }
      commands.pfnDispatch(list.hDrvCommandList, runtime.root_data_mode ? 1 : 2,
                            runtime.root_data_mode ? 1 : 3, depth);
      commands.pfnCloseCommandList(list.hDrvCommandList);
      LARGE_INTEGER frequency{}, start{}, end{};
      QueryPerformanceFrequency(&frequency);
      QueryPerformanceCounter(&start);
      for (unsigned i = 0; i < dispatch_count && !runtime.errors; ++i)
         queue_funcs.pfnExecuteCommandLists(queue.hDrvCommandQueue, 1, &list.hDrvCommandList);
      QueryPerformanceCounter(&end);
      if (frequency.QuadPart)
         std::printf("Compute executions=%u elapsed_ms=%.3f\n", dispatch_count,
            1000.0 * (end.QuadPart - start.QuadPart) / frequency.QuadPart);
      if (physical.retired == dispatch_count && SUCCEEDED(core.pfnMapHeap(device, heap, &mapped)) && mapped) {
         exact = true;
         const auto *data = static_cast<const uint32_t *>(mapped);
         for (uint32_t i = 0; i < page / 4; ++i) {
            const uint32_t thread = i - offset / 4;
            const bool first_plane = thread < 6;
            const uint32_t stride = runtime.variant_shader ? 7 : 6;
            const bool second_plane = depth == 2 && !runtime.bounded_view &&
               thread >= stride && thread - stride < 6;
            const uint32_t expected = runtime.root_data_mode ?
               (thread == input_index && !runtime.bounded_view ? input_value : guard) : first_plane || second_plane ? thread : guard;
            if (data[i] != expected) {
               std::printf("Compute mismatch offset=%u actual=%x\n", i * 4, data[i]);
               exact = false;
               break;
            }
         }
         core.pfnUnmapHeap(device, heap);
      }
   }
   bool input_exact = true;
   if (input_created) {
      void *input_map = nullptr;
      input_exact = core.pfnMapHeap(device, input_heap, &input_map) == S_OK && input_map;
      if (input_map) {
         const auto *words = static_cast<const uint32_t *>(input_map);
         for (UINT i = 0; i < page / 4; ++i) {
            const auto expected = i == input_offset / 4 ? input_index :
               i == input_offset / 4 + 1 ? input_value : 0xc0ffee01u;
            input_exact = input_exact && words[i] == expected;
         }
         core.pfnUnmapHeap(device, input_heap);
      }
      std::printf("Native CBV input source_and_guards=%u bytes=%u\n", input_exact, page);
   }
   if (SUCCEEDED(list_status))
      core.pfnDestroyCommandList(device, list.hDrvCommandList);
   if (SUCCEEDED(pipeline_status))
      core.pfnDestroyPipelineState(device, pipeline.hDrvPipelineState);
   if (SUCCEEDED(root_status)) {
      core.pfnDestroyShader(device, shader);
      core.pfnDestroyRootSignature(device, root);
   }
   if (SUCCEEDED(allocator_status))
      core.pfnDestroyCommandAllocator(device, allocator.hDrvCommandAllocator);
   if (SUCCEEDED(queue_status))
      core.pfnDestroyCommandQueue(device, queue.hDrvCommandQueue);
   for (unsigned i = 2; i-- > 0;)
      if (descriptor_created[i])
         core.pfnDestroyDescriptorHeap(device, descriptor_heaps[i]);
   if (input_created)
      core.pfnDestroyHeapAndResource(device, input_heap, input_resource);
   core.pfnDestroyHeapAndResource(device, heap, resource);
   const bool passed = exact && input_exact && physical.rendered == dispatch_count && physical.retired == dispatch_count &&
      physical.notifications == dispatch_count && physical.created == 1 && physical.destroyed == 1 && !physical.kernel_context;
   std::printf("DDI Dispatch readback words=%u guards=%u rendered=%u retired=%u cleanup=%u pass=%u\n",
      written, exact, physical.rendered, physical.retired, physical.destroyed, passed);
   std::printf("Dispatch fixture grid=%ux%ux%u variant=%u bounded=%u root_data=%u\n",
      runtime.root_data_mode ? 1u : 2u, runtime.root_data_mode ? 1u : 3u,
      depth, runtime.variant_shader, runtime.bounded_view, runtime.root_data_mode);
   std::printf("Dispatch queue flags=%u direct=%u\n", static_cast<unsigned>(queue.QueueFlags), runtime.direct_dispatch);
   return passed;
}
#endif

bool monitor_fence(Runtime &runtime, D3D12DDI_HDEVICE device,
   const D3D12DDI_DEVICE_FUNCS_CORE_0003 &core, const D3D12DDI_COMMAND_QUEUE_FUNCS_CORE_0001 &queue_funcs,
   D3D12DDI_HCOMMANDQUEUE producer_handle, const Queue &producer,
   D3D12DDI_HCOMMANDQUEUE consumer_handle, const Queue &consumer)
{
   const HMODULE gdi = runtime.device.adapter.runtime->dispatch.gdi32;
   const auto create_sync = reinterpret_cast<PFND3DKMT_CREATESYNCHRONIZATIONOBJECT2>(
      GetProcAddress(gdi, "D3DKMTCreateSynchronizationObject2"));
   const auto destroy_sync = reinterpret_cast<PFND3DKMT_DESTROYSYNCHRONIZATIONOBJECT>(
      GetProcAddress(gdi, "D3DKMTDestroySynchronizationObject"));
   const auto signal_gpu = reinterpret_cast<PFND3DKMT_SIGNALSYNCHRONIZATIONOBJECTFROMGPU>(
      GetProcAddress(gdi, "D3DKMTSignalSynchronizationObjectFromGpu"));
   const auto wait_gpu = reinterpret_cast<PFND3DKMT_WAITFORSYNCHRONIZATIONOBJECTFROMGPU>(
      GetProcAddress(gdi, "D3DKMTWaitForSynchronizationObjectFromGpu"));
   if (!create_sync || !destroy_sync || !signal_gpu || !wait_gpu)
      return false;
   D3DKMT_CREATESYNCHRONIZATIONOBJECT2 sync{};
   sync.hDevice = runtime.device.handle;
   sync.Info.Type = D3DDDI_MONITORED_FENCE;
   sync.Info.MonitoredFence.EngineAffinity = 1;
   const HRESULT created = kmt_status(create_sync(&sync));
   if (FAILED(created) || !sync.hSyncObject || !sync.Info.MonitoredFence.FenceValueCPUVirtualAddress) {
      if (sync.hSyncObject) {
         const D3DKMT_DESTROYSYNCHRONIZATIONOBJECT cleanup{sync.hSyncObject};
         destroy_sync(&cleanup);
      }
      std::printf("Fence create KMT 0x%08lx\n", static_cast<unsigned long>(created));
      return false;
   }
   D3D12DDI_FENCE description{};
   description.FenceValue.BaseAddress = sync.Info.MonitoredFence.FenceValueGPUVirtualAddress;
   description.Flags = D3D12DDI_FENCE_FLAG_BOTTOM_OF_PIPE;
   const D3D12DDIARG_CREATE_FENCE request{1, &description};
   auto slot = storage(core.pfnCalcPrivateFenceSize(device, &request));
   const D3D12DDI_HFENCE fence{slot.data()};
   const HRESULT driver_created = slot.empty() ? E_FAIL : core.pfnCreateFence(device, fence, &request);
   bool completed = false;
   if (SUCCEEDED(driver_created)) {
      constexpr UINT64 target = 23;
      D3D12DDIARG_FENCE_OPERATION signal{fence, target, 0};
      queue_funcs.pfnSignalFence(producer_handle, &signal);
      D3DKMT_SIGNALSYNCHRONIZATIONOBJECTFROMGPU publish{};
      publish.hContext = producer.kernel_context;
      publish.ObjectCount = 1;
      publish.ObjectHandleArray = &sync.hSyncObject;
      publish.MonitoredFenceValueArray = &target;
      const HRESULT signalled = signal.PhysicalAdapterMask == 1 && signal.Value == target
         ? kmt_status(signal_gpu(&publish)) : E_FAIL;
      D3D12DDIARG_FENCE_OPERATION wait{fence, target, 0};
      queue_funcs.pfnWaitForFence(consumer_handle, &wait);
      D3DKMT_WAITFORSYNCHRONIZATIONOBJECTFROMGPU dependency{};
      dependency.hContext = consumer.kernel_context;
      dependency.ObjectCount = 1;
      dependency.ObjectHandleArray = &sync.hSyncObject;
      dependency.MonitoredFenceValueArray = &target;
      const HRESULT waited = SUCCEEDED(signalled) && wait.PhysicalAdapterMask == 1 && wait.Value == target
         ? kmt_status(wait_gpu(&dependency)) : E_FAIL;
      const auto *published = static_cast<const volatile UINT64 *>(sync.Info.MonitoredFence.FenceValueCPUVirtualAddress);
      if (SUCCEEDED(waited)) {
         const ULONGLONG start = GetTickCount64();
         while (*published < target && GetTickCount64() - start < 5000)
            Sleep(1);
         completed = *published == target;
      }
      std::printf("Fence signal=0x%08lx wait=0x%08lx completed=%llu\n",
                  static_cast<unsigned long>(signalled), static_cast<unsigned long>(waited),
                  static_cast<unsigned long long>(*published));
      core.pfnDestroyFence(device, fence);
   }
   const D3DKMT_DESTROYSYNCHRONIZATIONOBJECT cleanup{sync.hSyncObject};
   return SUCCEEDED(kmt_status(destroy_sync(&cleanup))) && completed;
}

#include "heap-only-probe.inc"
#include "buffer-alias-probe.inc"

bool copy_and_read(Runtime &runtime, D3D12DDI_HDEVICE device, const D3D12DDI_DEVICE_FUNCS_CORE_0003 &core,
                   const D3D12DDI_COMMAND_LIST_FUNCS_3D_0003 &commands,
                   const D3D12DDI_COMMAND_QUEUE_FUNCS_CORE_0001 &queue_funcs)
{
   constexpr UINT page = 4096;
   constexpr uint32_t guard = 0xcafed00d;
   const auto pattern = [](uint32_t index) { return 0x1456bc00u ^ (index * 0x9e3779b9u); };
   D3D12DDIARG_CREATERESOURCE_0003 buffer{};
   buffer.ResourceType = D3D12DDI_RT_BUFFER;
   buffer.Width = page;
   buffer.Height = buffer.DepthOrArraySize = buffer.MipLevels = buffer.SampleDesc.Count = 1;
   buffer.Layout = D3D12DDI_TL_ROW_MAJOR;
   D3D12DDIARG_CREATEHEAP_0001 desc{};
   desc.Flags = D3D12DDI_HEAP_FLAG_BUFFERS;
   desc.CPUPageProperty = D3D12DDI_CPU_PAGE_PROPERTY_WRITE_BACK;
   desc.ByteSize = UINT64_MAX;
   const auto sizes = core.pfnCalcPrivateHeapAndResourceSizes(device, &desc, &buffer);
   if (!sizes.Heap || !sizes.Resource)
      return false;
   Storage heaps[] = {storage(sizes.Heap), storage(sizes.Heap)};
   Storage resources[] = {storage(sizes.Resource), storage(sizes.Resource)};
   bool created[2]{};
   bool prepared = true;
   for (unsigned i = 0; i < 2 && prepared; ++i) {
      buffer.InitialResourceState = i == 0 ? D3D12DDI_RESOURCE_STATE_COPY_SOURCE : D3D12DDI_RESOURCE_STATE_COPY_DEST;
      HRESULT status = core.pfnCreateHeapAndResource(device, &desc, {heaps[i].data()}, {&resources[i]},
                                                     &buffer, nullptr, {resources[i].data()});
      created[i] = SUCCEEDED(status);
      if (created[i]) {
         void *map = nullptr;
         status = core.pfnMapHeap(device, {heaps[i].data()}, &map);
         if (SUCCEEDED(status) && map) {
            auto *words = static_cast<uint32_t *>(map);
            for (unsigned j = 0; j < page / sizeof(*words); ++j)
               words[j] = i == 0 ? pattern(j) : guard;
            core.pfnUnmapHeap(device, {heaps[i].data()});
         }
         prepared = SUCCEEDED(status) && map;
      } else {
         prepared = false;
      }
      std::printf("Heap[%u] created=%u initialized=%u status=0x%08lx\n", i, created[i], prepared,
                  static_cast<unsigned long>(status));
   }
   prepared = prepared && runtime.owner.created == 1 && runtime.allocated == 2;

   D3D12DDIARG_CREATECOMMANDQUEUE_0001 queue_request{};
   queue_request.QueueFlags = D3D12DDI_COMMAND_QUEUE_FLAG_COPY;
   const SIZE_T queue_bytes = core.pfnCalcPrivateCommandQueueSize(device, &queue_request);
   Storage queue_storage[] = {storage(queue_bytes), storage(queue_bytes), storage(queue_bytes)};
   Queue queues[] = {{&runtime}, {&runtime}, {&runtime}};
   bool queue_created[3]{};
   bool queues_ok = prepared && queue_bytes;
   for (unsigned i = 0; prepared && queue_bytes && i < 3; ++i) {
      queue_request.hDrvCommandQueue = {queue_storage[i].data()};
      queue_request.hRTCommandQueue = {&queues[i]};
      runtime.reject_escape = i == 2;
      const HRESULT status = core.pfnCreateCommandQueue(device, &queue_request);
      runtime.reject_escape = false;
      queue_created[i] = SUCCEEDED(status);
      queues_ok = queues_ok && (i == 2 ? status == E_ACCESSDENIED : queue_created[i]);
      std::printf("Queue[%u] status=0x%08lx context=%u kernel=%u queue=%u\n", i,
                  static_cast<unsigned long>(status), queues[i].native.ContextId,
                  queues[i].kernel_context, queues[i].native.SubmitQueueId);
   }
   queues_ok = queues_ok && queues[0].kernel_context != queues[1].kernel_context &&
      queues[0].native.ContextId == runtime.owner.native.ContextId &&
      queues[1].native.ContextId == runtime.owner.native.ContextId &&
      queues[0].native.SubmitQueueId == runtime.owner.native.SubmitQueueId &&
      queues[1].native.SubmitQueueId == runtime.owner.native.SubmitQueueId;

   D3D12DDIARG_CREATECOMMANDALLOCATOR allocator_request{};
   allocator_request.QueueFlags = queue_request.QueueFlags;
   auto allocator = storage(core.pfnCalcPrivateCommandAllocatorSize(device, &allocator_request));
   allocator_request.hDrvCommandAllocator = {allocator.data()};
   const bool allocator_ok = queues_ok && !allocator.empty() &&
      SUCCEEDED(core.pfnCreateCommandAllocator(device, &allocator_request));
   D3D12DDIARG_CREATE_COMMAND_LIST_0001 list_request{};
   list_request.QueueFlags = queue_request.QueueFlags;
   list_request.hDrvCommandAllocator = allocator_request.hDrvCommandAllocator;
   list_request.hRTCommandList = {&runtime};
   auto list = storage(core.pfnCalcPrivateCommandListSize(device, &list_request));
   list_request.hDrvCommandList = {list.data()};
   const bool list_ok = allocator_ok && !list.empty() && SUCCEEDED(core.pfnCreateCommandList(device, &list_request));
   bool allocator_ok_after_reset = false;
   constexpr UINT src_offsets[] = {128, 2048};
   constexpr UINT dst_offsets[] = {256, 2304};
   constexpr UINT bytes[] = {1024, 512};
   bool exact = false;
   bool fence_ok = false;
   constexpr unsigned measured_rounds = 48;
   LARGE_INTEGER frequency{};
   QueryPerformanceFrequency(&frequency);
   std::vector<double> latency;
   if (runtime.measure)
      latency.reserve(measured_rounds);
   if (list_ok) {
      const auto list_handle = list_request.hDrvCommandList;
      const unsigned errors_before = runtime.errors;
      auto competing_list = storage(core.pfnCalcPrivateCommandListSize(device, &list_request));
      auto competing_request = list_request;
      competing_request.hDrvCommandList = {competing_list.data()};
      const HRESULT competing = competing_list.empty() ? E_OUTOFMEMORY :
         core.pfnCreateCommandList(device, &competing_request);
      if (SUCCEEDED(competing))
         core.pfnDestroyCommandList(device, competing_request.hDrvCommandList);
      core.pfnResetCommandAllocator(allocator_request.hDrvCommandAllocator);
      commands.pfnCloseCommandList(list_handle);
      core.pfnResetCommandAllocator(allocator_request.hDrvCommandAllocator);
      queue_funcs.pfnExecuteCommandLists({queue_storage[0].data()}, 1, &list_handle);
      allocator_ok_after_reset = competing == DXGI_ERROR_INVALID_CALL &&
         runtime.errors == errors_before + 2 && queues[0].rendered == 0;
      std::printf("Allocator contention=0x%08lx reset_errors=%u stale_submissions=%u pass=%u\n",
                  static_cast<unsigned long>(competing), runtime.errors - errors_before, queues[0].rendered,
                  allocator_ok_after_reset);
      if (allocator_ok_after_reset)
         runtime.errors = errors_before;
      const D3D12DDIARG_RESETCOMMANDLIST reset{allocator_request.hDrvCommandAllocator};
      commands.pfnResetCommandList(list_handle, &reset);
      for (unsigned i = 0; i < 2; ++i) {
         const UINT half = bytes[i] / 2;
         for (unsigned part = 0; part < 2; ++part) {
            D3D12DDIARG_BUFFER_PLACEMENT src{}, dst{};
            src.BaseAddress.UMD = {{resources[0].data()}, src_offsets[i] + half * part};
            dst.BaseAddress.UMD = {{resources[1].data()}, dst_offsets[i] + half * part};
            commands.pfnCopyBufferRegion(list_handle, dst, src, half);
         }
         commands.pfnCloseCommandList(list_handle);
         queue_funcs.pfnExecuteCommandLists({queue_storage[i].data()}, 1, &list_handle);
         if (i == 0 && queues[i].retired == 1)
            fence_ok = monitor_fence(runtime, device, core, queue_funcs, {queue_storage[0].data()}, queues[0],
                                    {queue_storage[1].data()}, queues[1]);
         if (runtime.measure && i == 1 && frequency.QuadPart) {
            for (unsigned round = 0; round < measured_rounds && !runtime.errors; ++round) {
               LARGE_INTEGER start{}, end{};
               QueryPerformanceCounter(&start);
               queue_funcs.pfnExecuteCommandLists({queue_storage[1].data()}, 1, &list_handle);
               QueryPerformanceCounter(&end);
               latency.push_back((end.QuadPart - start.QuadPart) * 1000000.0 / frequency.QuadPart);
            }
         }
         core.pfnResetCommandAllocator(allocator_request.hDrvCommandAllocator);
         commands.pfnResetCommandList(list_handle, &reset);
      }
      void *map = nullptr;
      exact = SUCCEEDED(core.pfnMapHeap(device, {heaps[1].data()}, &map)) && map;
      if (exact) {
         const auto *words = static_cast<const uint32_t *>(map);
         for (unsigned j = 0; j < page / sizeof(*words); ++j) {
            const unsigned offset = j * sizeof(*words);
            uint32_t expected = guard;
            for (unsigned i = 0; i < 2; ++i) {
               if (offset >= dst_offsets[i] && offset - dst_offsets[i] < bytes[i])
                  expected = pattern((src_offsets[i] + offset - dst_offsets[i]) / sizeof(*words));
            }
            if (words[j] != expected) {
               std::printf("readback offset=%u actual=%08x expected=%08x\n", offset, words[j], expected);
               exact = false;
               break;
            }
         }
         core.pfnUnmapHeap(device, {heaps[1].data()});
      }
      core.pfnDestroyCommandList(device, list_handle);
   }
   if (allocator_ok)
      core.pfnDestroyCommandAllocator(device, allocator_request.hDrvCommandAllocator);
   bool retired = true;
   bool closed = true;
   for (unsigned i = 3; i-- > 0;) {
      if (queue_created[i])
         core.pfnDestroyCommandQueue(device, {queue_storage[i].data()});
      const unsigned submissions = i == 2 ? 0 : 1 + (i == 1 && runtime.measure ? measured_rounds : 0);
      const unsigned last_fence = i == 0 ? 1 : i == 1 ? submissions + 1 : 0;
      const unsigned indirect_bytes = i == 2 ? 0 : 2 * sizeof(droidvm::adreno::BufferCopyPacket);
      retired = retired && queues[i].rendered == submissions && queues[i].retired == last_fence &&
         queues[i].notifications == (runtime.use_events ? submissions : 0) &&
         queues[i].last_indirect_bytes == indirect_bytes;
      closed = closed && queues[i].created == 1 && queues[i].destroyed == 1 && !queues[i].kernel_context;
      std::printf("Queue[%u] rendered=%u retired=%u created=%u destroyed=%u handle=%u\n",
                  i, queues[i].rendered, queues[i].retired, queues[i].created, queues[i].destroyed, queues[i].kernel_context);
      std::printf("Queue[%u] scheduler_events=%u completion_queries=%u indirect_bytes=%u\n",
                  i, queues[i].notifications, queues[i].completion_queries, queues[i].last_indirect_bytes);
      if (queues[i].kernel_context) {
         const D3DDDICB_DESTROYCONTEXT cleanup{&queues[i]};
         destroy({&queues[i]}, &cleanup);
      }
   }
   for (unsigned i = 2; i-- > 0;)
      if (created[i])
         core.pfnDestroyHeapAndResource(device, {heaps[i].data()}, {resources[i].data()});
   std::printf("Readback bytes=1536 page_guards=%u retired=%u child_cleanup=%u\n", exact, retired, closed);
   if (runtime.measure && latency.size() == measured_rounds) {
      std::sort(latency.begin(), latency.end());
      std::printf("Execute latency mode=%s rounds=%u median_us=%.1f p95_us=%.1f queries=%u\n",
                  runtime.use_events ? "event" : "poll", measured_rounds,
                  (latency[23] + latency[24]) / 2, latency[45], queues[1].completion_queries);
   }
   return list_ok && allocator_ok_after_reset && exact && retired && closed && fence_ok;
}

bool exercise(Runtime &runtime, PFND3D12DDI_OPENADAPTER open_adapter)
{
   D3DDDI_ADAPTERCALLBACKS adapter_callbacks{};
   adapter_callbacks.pfnQueryAdapterInfoCb = query;
   D3D12DDI_ADAPTERFUNCS adapter{};
   D3D12DDIARG_OPENADAPTER open{{&runtime}, {}, &adapter_callbacks, &adapter};
   const HRESULT open_status = open_adapter(&open);
   std::printf("OpenAdapter12 0x%08lx\n", static_cast<unsigned long>(open_status));
   if (FAILED(open_status))
      return false;

   UINT32 versions = 1;
   UINT64 version_value = UINT64_MAX;
   const bool admission_ok = SUCCEEDED(adapter.pfnGetSupportedVersions(open.hAdapter, &versions, &version_value)) &&
                             versions == 0 && version_value == UINT64_MAX;
   D3D12DDI_DEVICE_FUNCS_CORE_0003 core{};
   const bool table_ok = SUCCEEDED(adapter.pfnFillDDITable(open.hAdapter, D3D12DDI_TABLE_TYPE_DEVICE_CORE,
                                                         &core, sizeof(core), 0, {})) &&
      core.pfnCalcPrivateCommandQueueSize && core.pfnCreateCommandQueue && core.pfnDestroyCommandQueue;
   D3D12DDI_COMMAND_LIST_FUNCS_3D_0003 commands{};
   D3D12DDI_COMMAND_QUEUE_FUNCS_CORE_0001 queues{};
   const bool commands_ok = SUCCEEDED(adapter.pfnFillDDITable(open.hAdapter, D3D12DDI_TABLE_TYPE_COMMAND_LIST_3D,
      &commands, sizeof(commands), 0, {})) && SUCCEEDED(adapter.pfnFillDDITable(open.hAdapter,
      D3D12DDI_TABLE_TYPE_COMMAND_QUEUE_3D, &queues, sizeof(queues), 0, {}));

   D3DDDI_DEVICECALLBACKS kernel{};
   kernel.pfnEscapeCb = escape;
   kernel.pfnCreateContextCb = create_owner;
   kernel.pfnDestroyContextCb = destroy_owner;
   kernel.pfnAllocateCb = allocate;
   kernel.pfnDeallocateCb = deallocate;
   kernel.pfnLock2Cb = lock;
   kernel.pfnUnlock2Cb = unlock;
   kernel.pfnRenderCb = render;
   if (runtime.use_events)
      kernel.pfnSignalSynchronizationObject2Cb = signal_retirement;
   kernel.pfnCreatePagingQueueCb = create_paging;
   kernel.pfnDestroyPagingQueueCb = destroy_paging;
   kernel.pfnMakeResidentCb = page_in;
   kernel.pfnEvictCb = page_out;
   kernel.pfnWaitForSynchronizationObjectFromCpuCb = wait_paging;
   D3D12DDI_CORELAYER_DEVICECALLBACKS_0003 user{};
   user.pfnCreateContextCb = create;
   user.pfnDestroyContextCb = destroy;
   user.pfnSetErrorCb = report_error;
   user.pfnSetCommandListErrorCb = report_list_error;
   user.pfnMakeResidentCb = runtime_page_in;
   user.pfnEvictCb = runtime_evict;
   D3D12DDIARG_CREATEDEVICE_0003 request{};
   request.hRTDevice = {&runtime};
   request.Interface = D3D12DDI_INTERFACE_VERSION_R0;
   request.Version = D3D12DDI_BUILD_VERSION << 16;
   request.pKTCallbacks = &kernel;
   request.p12UMCallbacks = &user;
   const D3D12DDIARG_CALCPRIVATEDEVICESIZE size_request{request.Interface, request.Version, request.Flags};
   const SIZE_T device_bytes = adapter.pfnCalcPrivateDeviceSize(open.hAdapter, &size_request);
   std::vector<std::max_align_t> device_storage((device_bytes + sizeof(std::max_align_t) - 1) / sizeof(std::max_align_t));
   request.hDrvDevice = {device_storage.data()};
   const HRESULT device_status = device_bytes ? adapter.pfnCreateDevice(open.hAdapter, &request) : E_FAIL;
   std::printf("CreateDevice 0x%08lx, versions=%u, device_core=%u\n",
               static_cast<unsigned long>(device_status), versions, static_cast<unsigned>(table_ok));
   UINT node = 0, map = UINT32_MAX;
   D3D12DDI_MEMORY_ARCHITECTURE_CAPS memory{};
   D3D12DDIARG_GETCAPS capacity{D3D12DDICAPS_TYPE_MEMORY_ARCHITECTURE, &node, &memory, sizeof(memory)};
   const auto memory_status = adapter.pfnGetCaps(open.hAdapter, &capacity);
   const auto physical_mask = SUCCEEDED(device_status) && table_ok
      ? core.pfnGetImplicitPhysicalAdapterMask(request.hDrvDevice) : 0;
   if (physical_mask == 1)
      core.pfnQueryNodeMap(request.hDrvDevice, 1, &map);
   const bool metadata_ok = memory_status == S_OK && memory.UMA && memory.IOCoherent && memory.CacheCoherent &&
      physical_mask == 1 && map == 0;
   std::printf("Adapter memory UMA=%u IOCoherent=%u CacheCoherent=%u physical_mask=%u node=%u pass=%u\n",
               memory.UMA, memory.IOCoherent, memory.CacheCoherent, physical_mask, map, metadata_ok);
   const bool pass = SUCCEEDED(device_status) && table_ok && commands_ok && metadata_ok &&
      (runtime.buffer_alias ? buffer_alias_and_read(runtime, request.hDrvDevice, core, commands, queues) :
       runtime.heap_only ? independent_heaps(runtime, request.hDrvDevice, core) :
#ifdef DROIDVM_EXPERIMENTAL_COMPUTE
      (runtime.graphics_shader ? with_graphics_shaders(runtime, request.hDrvDevice, core,
         [](D3D12DDI_HROOTSIGNATURE, D3D12DDI_HSHADER, D3D12DDI_HSHADER) { return true; }) :
         runtime.color_clear || runtime.graphics_draw ? clear_and_read(runtime, request.hDrvDevice, core, commands, queues) :
                                                        compute_and_read(runtime, request.hDrvDevice, core, commands, queues)));
#else
      copy_and_read(runtime, request.hDrvDevice, core, commands, queues));
#endif
   if (SUCCEEDED(device_status))
      adapter.pfnDestroyDevice(request.hDrvDevice);
   const HRESULT closed = adapter.pfnCloseAdapter(open.hAdapter);
   unsigned allocations = runtime.buffer_alias ? 3 : runtime.heap_only ? 2 : runtime.root_data_mode >= 2 ? 5 : 4;
   if (runtime.graphics_shader)
      allocations = 0;
   else if (runtime.color_clear)
      allocations = 3;
   else if (runtime.index_stride)
      allocations = 5;
   const unsigned contexts = runtime.graphics_shader ? 0 : 1;
   const bool clean = runtime.owner.created == contexts && runtime.owner.destroyed == contexts &&
      !runtime.owner.kernel_context &&
      runtime.allocated == allocations && runtime.released == allocations &&
      runtime.paged == allocations + (runtime.heap_only || runtime.residency ? 2 : 0) &&
      runtime.evicted == allocations + (runtime.heap_only || runtime.residency ? 2 : 0) &&
      runtime.resources.empty() && runtime.individual_allocations.empty() && !runtime.errors;
   std::printf("Owner created=%u destroyed=%u allocated=%u released=%u paged=%u evicted=%u errors=%u\n",
               runtime.owner.created, runtime.owner.destroyed, runtime.allocated, runtime.released,
               runtime.paged, runtime.evicted, runtime.errors);
   return admission_ok && pass && clean && SUCCEEDED(closed);
}

bool test_adapter(const tu_wddm_adapter_info *identity, void *opaque)
{
   auto &probe = *static_cast<Probe *>(opaque);
   ++probe.adapters;
   Runtime runtime{};
   runtime.heap_only = probe.heap_only;
   runtime.buffer_alias = probe.buffer_alias;
   runtime.split_alias_copies = probe.split_alias_copies;
   runtime.shared_alias_copy = probe.shared_alias_copy;
   runtime.barrier_alias_copy = probe.barrier_alias_copy;
   runtime.use_events = probe.use_events;
   runtime.measure = probe.measure;
   runtime.small_grid = probe.small_grid;
   runtime.variant_shader = probe.variant_shader;
   runtime.bounded_view = probe.bounded_view;
   runtime.descriptor_table = probe.descriptor_table;
   runtime.root_data_mode = probe.root_data_mode;
   runtime.repeat_dispatch = probe.repeat_dispatch;
   runtime.direct_dispatch = probe.direct_dispatch;
   runtime.color_clear = probe.color_clear;
   runtime.graphics_shader = probe.graphics_shader;
   runtime.graphics_draw = probe.graphics_draw;
   runtime.index_stride = probe.index_stride;
   runtime.residency = probe.residency;
   runtime.bgra = probe.bgra;
   runtime.packed_color = probe.packed_color;
   runtime.padded_color_readback = probe.padded_color_readback;
   if (!tu_wddm_device_open(probe.kernel, identity, &runtime.device))
      return false;
   const bool pass = exercise(runtime, probe.open_adapter);
   return tu_wddm_device_close(&runtime.device) && pass;
}

}

int main(int argc, char **argv)
{
#ifdef DROIDVM_EXPERIMENTAL_COMPUTE
   HMODULE module = LoadLibraryExW(L"viogpud3d12_kgsl_compute.dll", nullptr, LOAD_LIBRARY_SEARCH_APPLICATION_DIR);
#else
   HMODULE module = LoadLibraryExW(L"viogpud3d12_kgsl.dll", nullptr, LOAD_LIBRARY_SEARCH_APPLICATION_DIR);
#endif
   const auto entry = module
      ? reinterpret_cast<PFND3D12DDI_OPENADAPTER>(GetProcAddress(module, "OpenAdapter12")) : nullptr;
   if (!entry) {
      std::printf("Load OpenAdapter12 failed with Win32 error %lu\n", GetLastError());
      if (module)
         FreeLibrary(module);
      return 1;
   }
   tu_wddm_runtime kernel{};
   Probe probe{&kernel, entry};
   unsigned repetitions = 1;
   for (int i = 1; i < argc; ++i) {
      if (!std::strcmp(argv[i], "--buffer-alias"))
         probe.buffer_alias = true;
      if (!std::strcmp(argv[i], "--buffer-alias-batch"))
         probe.buffer_alias = probe.split_alias_copies = true;
      if (!std::strcmp(argv[i], "--buffer-alias-shared"))
         probe.buffer_alias = probe.shared_alias_copy = true;
      if (!std::strcmp(argv[i], "--buffer-alias-barriers"))
         probe.buffer_alias = probe.shared_alias_copy = probe.barrier_alias_copy = true;
      if (!std::strcmp(argv[i], "--heap-only"))
         probe.heap_only = true;
      if (!std::strcmp(argv[i], "--poll"))
         probe.use_events = false;
      if (!std::strcmp(argv[i], "--measure"))
         probe.measure = true;
      if (!std::strcmp(argv[i], "--compute-small"))
         probe.small_grid = true;
      if (!std::strcmp(argv[i], "--compute-variant"))
         probe.variant_shader = true;
      if (!std::strcmp(argv[i], "--compute-root-constants"))
         probe.root_data_mode = 1;
      if (!std::strcmp(argv[i], "--compute-cbv"))
         probe.root_data_mode = 2;
      if (!std::strcmp(argv[i], "--compute-cbv-table")) {
         probe.root_data_mode = 3;
         probe.descriptor_table = true;
      }
      if (!std::strcmp(argv[i], "--compute-descriptor-table"))
         probe.descriptor_table = true;
      if (!std::strcmp(argv[i], "--compute-bounded"))
         probe.bounded_view = true;
      if (!std::strcmp(argv[i], "--compute-repeat"))
         probe.repeat_dispatch = true;
      if (!std::strcmp(argv[i], "--compute-direct"))
         probe.direct_dispatch = true;
      if (!std::strcmp(argv[i], "--color-clear"))
         probe.color_clear = true;
      if (!std::strcmp(argv[i], "--graphics-shader"))
         probe.graphics_shader = true;
      if (!std::strcmp(argv[i], "--graphics-draw"))
         probe.graphics_draw = true;
      if (!std::strcmp(argv[i], "--graphics-residency")) {
         probe.graphics_draw = true;
         probe.residency = true;
      }
      if (!std::strcmp(argv[i], "--bgra"))
         probe.bgra = true;
      if (!std::strcmp(argv[i], "--packed-color"))
         probe.packed_color = true;
      if (!std::strcmp(argv[i], "--padded-color-readback"))
         probe.padded_color_readback = true;
      if (!std::strcmp(argv[i], "--repeat-packed-color")) {
         probe.color_clear = true;
         probe.bgra = true;
         probe.packed_color = true;
         repetitions = 16;
      }
      if (!std::strcmp(argv[i], "--graphics-indexed") || !std::strcmp(argv[i], "--graphics-indexed32")) {
         probe.graphics_draw = true;
         probe.index_stride = !std::strcmp(argv[i], "--graphics-indexed32") ? 4 : 2;
      }
   }
   if (probe.buffer_alias && (probe.heap_only || probe.measure || argc != 2)) {
      std::fputs("A buffer-alias option must be the sole option for the native copy-profile DLL\n", stderr);
      FreeLibrary(module);
      return 2;
   }
#ifdef DROIDVM_EXPERIMENTAL_COMPUTE
   if (probe.buffer_alias) {
      std::fputs("Buffer-alias options require the native copy-profile DLL\n", stderr);
      FreeLibrary(module);
      return 2;
   }
#endif
   const bool initialized = tu_wddm_runtime_init(&kernel);
   bool pass = initialized;
   for (unsigned i = 0; pass && i < repetitions; ++i) {
      probe.adapters = 0;
      pass = tu_wddm_runtime_foreach_adapter(&kernel, test_adapter, &probe) && probe.adapters > 0;
      if (repetitions > 1)
         std::printf("Packed color iteration=%u pass=%u\n", i + 1, static_cast<unsigned>(pass));
   }
   if (initialized)
      tu_wddm_runtime_finish(&kernel);
   FreeLibrary(module);
#ifdef DROIDVM_EXPERIMENTAL_COMPUTE
   std::printf("Native DDI %s pass=%u\n", probe.graphics_shader ? "graphics shader" :
               probe.residency ? "graphics residency" :
               probe.index_stride ? "graphics indexed" :
               probe.graphics_draw ? "graphics draw" : probe.color_clear ? "color" : "compute",
               static_cast<unsigned>(pass));
#else
   std::printf("Native DDI %s pass=%u\n", probe.buffer_alias ? "buffer alias" : probe.heap_only ? "independent heaps" : "copy", static_cast<unsigned>(pass));
#endif
   return pass ? 0 : 1;
}
