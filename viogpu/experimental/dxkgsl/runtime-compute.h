/* SPDX-License-Identifier: MIT */
#pragma once

#include "adreno-compute-packet.h"
#include "dxbc-compute.h"
#include "runtime-copy.h"
#include "runtime-buffer-descriptors.h"
#include "runtime-graphics-state.h"

namespace droidvm::adreno {

enum class RootDataKind { none, constants, cbv, cbv_table };
struct RuntimeRoot {
   Device *device;
   bool compute;
   bool table = false;
   RootDataKind data_kind = RootDataKind::none;
   UINT constant_count = 0;
};
struct RuntimeShader {
   Device *device;
   const RuntimeRoot *root;
   std::shared_ptr<const std::vector<uint32_t>> spirv;
   std::shared_ptr<const GraphicsShader> graphics;
   bool vertex = false;
};
struct RuntimePipeline {
   Device *device;
   const RuntimeRoot *root;
   std::shared_ptr<const std::vector<uint32_t>> spirv;
   std::shared_ptr<const GraphicsShader> vertex;
   std::shared_ptr<const GraphicsShader> pixel;
   GraphicsRasterState raster{};
   DXGI_FORMAT color_format = DXGI_FORMAT_UNKNOWN;
};

inline bool root_table_range(const D3D12DDI_ROOT_PARAMETER &parameter, D3D12DDI_DESCRIPTOR_RANGE_TYPE type)
{
   if (parameter.ParameterType != D3D12DDI_ROOT_PARAMETER_TYPE_DESCRIPTOR_TABLE ||
       parameter.DescriptorTable.NumDescriptorRanges != 1 || !parameter.DescriptorTable.pDescriptorRanges)
      return false;
   const auto &range = parameter.DescriptorTable.pDescriptorRanges[0];
   return range.RangeType == type && range.NumDescriptors == 1 && !range.BaseShaderRegister && !range.RegisterSpace &&
      (!range.OffsetInDescriptorsFromTableStart || range.OffsetInDescriptorsFromTableStart == UINT32_MAX);
}

inline bool valid_compute_root(const D3D12DDIARG_CREATE_ROOT_SIGNATURE_0001 *request)
{
   if (!request || request->NodeMask > 1 || !request->pRootSignature)
      return false;
   const auto &desc = *request->pRootSignature;
   if (desc.NumStaticSamplers)
      return false;
   if (!desc.NumParameters)
      return !(static_cast<UINT>(desc.Flags) &
         ~static_cast<UINT>(D3D12DDI_ROOT_SIGNATURE_FLAG_ALLOW_INPUT_ASSEMBLER_INPUT_LAYOUT));
   if (desc.Flags || desc.NumParameters > 2 || !desc.pRootParameters)
      return false;
   const auto &output = desc.pRootParameters[0];
   if (output.ShaderVisibility != D3D12DDI_SHADER_VISIBILITY_ALL ||
       !((output.ParameterType == D3D12DDI_ROOT_PARAMETER_TYPE_UAV &&
          !output.Descriptor.ShaderRegister && !output.Descriptor.RegisterSpace) ||
         root_table_range(output, D3D12DDI_DESCRIPTOR_RANGE_TYPE_UAV)))
      return false;
   if (desc.NumParameters == 1)
      return true;
   const auto &input = desc.pRootParameters[1];
   if (input.ShaderVisibility != D3D12DDI_SHADER_VISIBILITY_ALL)
      return false;
   if (input.ParameterType == D3D12DDI_ROOT_PARAMETER_TYPE_32BIT_CONSTANTS)
      return !input.Constants.ShaderRegister && !input.Constants.RegisterSpace &&
         input.Constants.Num32BitValues && input.Constants.Num32BitValues <= 16;
   return (input.ParameterType == D3D12DDI_ROOT_PARAMETER_TYPE_CBV &&
           !input.Descriptor.ShaderRegister && !input.Descriptor.RegisterSpace) ||
      root_table_range(input, D3D12DDI_DESCRIPTOR_RANGE_TYPE_CBV);
}

inline SIZE_T APIENTRY compute_root_size(D3D12DDI_HDEVICE handle,
   const D3D12DDIARG_CREATE_ROOT_SIGNATURE_0001 *request)
{
   return handle.pDrvPrivate && valid_compute_root(request) ? sizeof(RuntimeRoot) : 0;
}

inline HRESULT APIENTRY create_compute_root(D3D12DDI_HDEVICE handle,
   const D3D12DDIARG_CREATE_ROOT_SIGNATURE_0001 *request, D3D12DDI_HROOTSIGNATURE root)
{
   if (!root.pDrvPrivate || !compute_root_size(handle, request))
      return E_INVALIDARG;
   const auto &signature = *request->pRootSignature;
   auto *created = new (root.pDrvPrivate) RuntimeRoot{
      static_cast<Device *>(handle.pDrvPrivate), signature.NumParameters != 0,
      signature.NumParameters && signature.pRootParameters[0].ParameterType ==
         D3D12DDI_ROOT_PARAMETER_TYPE_DESCRIPTOR_TABLE};
   if (signature.NumParameters == 2) {
      const auto &input = signature.pRootParameters[1];
      if (input.ParameterType == D3D12DDI_ROOT_PARAMETER_TYPE_32BIT_CONSTANTS) {
         created->data_kind = RootDataKind::constants;
         created->constant_count = input.Constants.Num32BitValues;
      } else {
         created->data_kind = input.ParameterType == D3D12DDI_ROOT_PARAMETER_TYPE_CBV ?
            RootDataKind::cbv : RootDataKind::cbv_table;
      }
   }
   return S_OK;
}

inline SIZE_T APIENTRY compute_shader_size(D3D12DDI_HDEVICE handle, const UINT *,
   D3D12DDI_HROOTSIGNATURE, const D3D12DDIARG_STAGE_IO_SIGNATURES *)
{
   return handle.pDrvPrivate ? sizeof(RuntimeShader) : 0;
}

inline void APIENTRY create_compute_shader(D3D12DDI_HDEVICE handle, const UINT *tokens,
   D3D12DDI_HROOTSIGNATURE root_handle, D3D12DDI_HSHADER shader_handle,
   D3D12DDI_CREATE_SHADER_FLAGS flags)
{
   auto *device = static_cast<Device *>(handle.pDrvPrivate);
   const auto *root = static_cast<const RuntimeRoot *>(root_handle.pDrvPrivate);
   if (!device || !shader_handle.pDrvPrivate)
      return;
   auto *shader = new (shader_handle.pDrvPrivate) RuntimeShader{device, nullptr, {}};
   if (!tokens || flags || !root || root->device != device || !root->compute) {
      device->report_error({device->domain.runtime_device}, DXGI_ERROR_UNSUPPORTED);
      return;
   }
   try {
      auto spirv = std::make_shared<std::vector<uint32_t>>();
      if (translate_compute_tokens(tokens, tokens[1], *spirv)) {
         shader->root = root;
         shader->spirv = std::move(spirv);
         return;
      }
   } catch (const std::bad_alloc &) {
      device->report_error({device->domain.runtime_device}, E_OUTOFMEMORY);
      return;
   }
   device->report_error({device->domain.runtime_device}, DXGI_ERROR_UNSUPPORTED);
}

inline SIZE_T APIENTRY compute_pipeline_size(D3D12DDI_HDEVICE handle,
   const D3D12DDIARG_CREATE_PIPELINE_STATE_0001 *request)
{
   return handle.pDrvPrivate && request && (request->hComputeShader.pDrvPrivate ||
      (request->hVertexShader.pDrvPrivate && request->hPixelShader.pDrvPrivate))
      ? sizeof(RuntimePipeline) : 0;
}

inline HRESULT APIENTRY create_compute_pipeline(D3D12DDI_HDEVICE handle,
   const D3D12DDIARG_CREATE_PIPELINE_STATE_0001 *request)
{
   if (!compute_pipeline_size(handle, request) || !request->hDrvPipelineState.pDrvPrivate || request->NodeMask > 1)
      return E_INVALIDARG;
   auto *device = static_cast<Device *>(handle.pDrvPrivate);
   const auto *root = static_cast<const RuntimeRoot *>(request->hRootSignature.pDrvPrivate);
   if (!root || root->device != device || request->hGeometryShader.pDrvPrivate ||
       request->hDomainShader.pDrvPrivate || request->hHullShader.pDrvPrivate)
      return E_INVALIDARG;
   const auto *cs = static_cast<const RuntimeShader *>(request->hComputeShader.pDrvPrivate);
   const auto *vs = static_cast<const RuntimeShader *>(request->hVertexShader.pDrvPrivate);
   const auto *ps = static_cast<const RuntimeShader *>(request->hPixelShader.pDrvPrivate);
   if (cs) {
      if (!root->compute || cs->root != root || cs->device != device || !cs->spirv || vs || ps)
         return E_INVALIDARG;
      new (request->hDrvPipelineState.pDrvPrivate) RuntimePipeline{device, root, cs->spirv, {}, {}};
      return S_OK;
   }
   if (root->compute || !vs || !ps || vs->device != device || ps->device != device ||
       vs->root != root || ps->root != root || !vs->vertex || ps->vertex || !vs->graphics || !ps->graphics ||
       request->NumRenderTargets != 1 || !supported_color_format(request->RTVFormats[0]) ||
       request->DSVFormat != DXGI_FORMAT_UNKNOWN || request->SampleDesc.Count != 1 || request->SampleDesc.Quality ||
       request->PrimitiveTopologyType != D3D12DDI_PRIMITIVE_TOPOLOGY_TYPE_TRIANGLE)
      return DXGI_ERROR_UNSUPPORTED;
   GraphicsRasterState raster{};
   if (!pipeline_rasterization(*device, *request, raster))
      return DXGI_ERROR_UNSUPPORTED;
   if (!(request->SampleMask & 1))
      raster.write_mask = 0;
   new (request->hDrvPipelineState.pDrvPrivate)
      RuntimePipeline{device, root, {}, vs->graphics, ps->graphics, raster, request->RTVFormats[0]};
   return S_OK;
}

inline void APIENTRY set_compute_root(D3D12DDI_HCOMMANDLIST handle, D3D12DDI_HROOTSIGNATURE root_handle)
{
   auto *list = static_cast<RuntimeList *>(handle.pDrvPrivate);
   const auto *root = static_cast<const RuntimeRoot *>(root_handle.pDrvPrivate);
   if (!list || FAILED(list->status))
      return;
   if (list->closed) {
      list_error(*list, E_INVALIDARG);
      return;
   }
   if (root && (root->device != list->device || !root->compute)) {
      list_error(*list, E_INVALIDARG);
      return;
   }
   list->compute_root = root;
   list->compute_output = 0;
   list->compute_table = 0;
   list->compute_input = 0;
   list->compute_input_table = 0;
   list->compute_constants = {};
   list->compute_constants_valid = 0;
}

inline void APIENTRY set_compute_pipeline(D3D12DDI_HCOMMANDLIST handle, D3D12DDI_HPIPELINESTATE pipeline_handle)
{
   auto *list = static_cast<RuntimeList *>(handle.pDrvPrivate);
   const auto *pipeline = static_cast<const RuntimePipeline *>(pipeline_handle.pDrvPrivate);
   if (!list || FAILED(list->status))
      return;
   if (list->closed) {
      list_error(*list, E_INVALIDARG);
      return;
   }
   if (pipeline && pipeline->device != list->device) {
      list_error(*list, E_INVALIDARG);
      return;
   }
   list->pipeline = pipeline;
}

inline void APIENTRY set_compute_uav(D3D12DDI_HCOMMANDLIST handle, UINT index, D3D12DDI_GPU_VIRTUAL_ADDRESS address)
{
   auto *list = static_cast<RuntimeList *>(handle.pDrvPrivate);
   if (!list || FAILED(list->status))
      return;
   if (list->closed) {
      list_error(*list, E_INVALIDARG);
      return;
   }
   const auto *root = static_cast<const RuntimeRoot *>(list->compute_root);
   if (!root || root->table || index || (address & 3)) {
      list_error(*list, E_INVALIDARG);
      return;
   }
   list->compute_output = address;
}

inline void APIENTRY set_descriptor_heaps(D3D12DDI_HCOMMANDLIST handle, UINT count,
   D3D12DDI_HDESCRIPTORHEAP *heaps)
{
   auto *list = static_cast<RuntimeList *>(handle.pDrvPrivate);
   if (!list || FAILED(list->status))
      return;
   bool valid = !list->closed && count <= 1 && (!count || heaps);
   {
      const std::lock_guard<std::mutex> lock(list->device->mutex);
      const auto *heap = valid && count ? find_buffer_descriptor_heap(*list->device, heaps[0].pDrvPrivate) : nullptr;
      valid = valid && (!count || (heap && (heap->flags & D3D12DDI_DESCRIPTOR_HEAP_FLAG_SHADER_VISIBLE)));
      if (valid) {
         if (list->buffer_descriptor_heap != heap) {
            list->compute_table = 0;
            list->compute_input_table = 0;
         }
         list->buffer_descriptor_heap = heap;
      }
   }
   if (!valid)
      list_error(*list, E_INVALIDARG);
}

inline void APIENTRY set_compute_table(D3D12DDI_HCOMMANDLIST handle, UINT index,
   D3D12DDI_GPU_DESCRIPTOR_HANDLE descriptor)
{
   auto *list = static_cast<RuntimeList *>(handle.pDrvPrivate);
   if (!list || FAILED(list->status))
      return;
   const auto *root = static_cast<const RuntimeRoot *>(list->compute_root);
   bool valid = !list->closed && root &&
      ((!index && root->table) || (index == 1 && root->data_kind == RootDataKind::cbv_table));
   {
      const std::lock_guard<std::mutex> lock(list->device->mutex);
      auto *heap = find_buffer_descriptor_heap(*list->device, list->buffer_descriptor_heap);
      valid = valid && heap && gpu_buffer_descriptor(*heap, descriptor.ptr);
      if (valid) {
         if (!index)
            list->compute_table = descriptor.ptr;
         else
            list->compute_input_table = descriptor.ptr;
      }
   }
   if (!valid)
      list_error(*list, E_INVALIDARG);
}

inline void APIENTRY set_compute_constants(D3D12DDI_HCOMMANDLIST handle, UINT index,
   UINT count, const void *values, UINT offset)
{
   auto *list = static_cast<RuntimeList *>(handle.pDrvPrivate);
   if (!list || FAILED(list->status))
      return;
   const auto *root = static_cast<const RuntimeRoot *>(list->compute_root);
   if (list->closed || !root || root->data_kind != RootDataKind::constants || index != 1 ||
       offset > root->constant_count || count > root->constant_count - offset || (count && !values)) {
      list_error(*list, E_INVALIDARG);
      return;
   }
   if (count) {
      std::memcpy(list->compute_constants.data() + offset, values, count * sizeof(uint32_t));
      list->compute_constants_valid |= ((1u << count) - 1) << offset;
   }
}

inline void APIENTRY set_compute_constant(D3D12DDI_HCOMMANDLIST handle, UINT index, UINT value, UINT offset)
{
   set_compute_constants(handle, index, 1, &value, offset);
}

inline void APIENTRY set_compute_cbv(D3D12DDI_HCOMMANDLIST handle, UINT index,
   D3D12DDI_GPU_VIRTUAL_ADDRESS address)
{
   auto *list = static_cast<RuntimeList *>(handle.pDrvPrivate);
   if (!list || FAILED(list->status))
      return;
   const auto *root = static_cast<const RuntimeRoot *>(list->compute_root);
   if (list->closed || !root || root->data_kind != RootDataKind::cbv || index != 1 || !address || address % 256) {
      list_error(*list, E_INVALIDARG);
      return;
   }
   list->compute_input = address;
}

inline bool compute_root_data(Device &device, const RuntimeRoot &root, const RuntimeList &list,
                              ComputeRootData &data, Allocation *&input)
{
   input = nullptr;
   if (root.data_kind == RootDataKind::none)
      return true;
   if (root.data_kind == RootDataKind::constants) {
      const uint32_t mask = (1u << root.constant_count) - 1;
      if ((list.compute_constants_valid & mask) != mask)
         return false;
      data.constant_count = root.constant_count;
      std::copy_n(list.compute_constants.data(), root.constant_count, data.constants);
      return true;
   }
   BufferDescriptor view{};
   if (root.data_kind == RootDataKind::cbv_table) {
      auto *heap = find_buffer_descriptor_heap(device, list.buffer_descriptor_heap);
      const auto *descriptor = heap ? gpu_buffer_descriptor(*heap, list.compute_input_table) : nullptr;
      if (!descriptor || descriptor->kind != BufferDescriptorKind::cbv)
         return false;
      view = *descriptor;
   } else {
      if (!list.compute_input)
         return false;
      for (auto *resource = device.resources; resource; resource = resource->next) {
         if (!resource->heap || !resource->heap->allocation || resource->pitch)
            continue;
         const uint64_t base = resource->heap->allocation->address + resource->offset;
         if (list.compute_input >= base && list.compute_input - base < resource->bytes) {
            const uint64_t offset = list.compute_input - base;
            view = buffer_view(BufferDescriptorKind::cbv, *resource, offset,
                               std::min<uint64_t>(resource->bytes - offset, 65536));
            if (live_buffer_descriptor(device, view))
               break;
         }
      }
   }
   if (!live_buffer_descriptor(device, view))
      return false;
   const auto owner = view.storage.lock();
   input = owner->allocation;
   data.address = view.address;
   data.bytes = static_cast<uint32_t>(view.bytes);
   return true;
}

inline void APIENTRY clear_root_arguments(D3D12DDI_HCOMMANDLIST handle)
{
   auto *list = static_cast<RuntimeList *>(handle.pDrvPrivate);
   if (!list || FAILED(list->status))
      return;
   if (list->closed) {
      list_error(*list, DXGI_ERROR_INVALID_CALL);
      return;
   }
   list->compute_output = 0;
   list->compute_table = 0;
   list->compute_input = 0;
   list->compute_input_table = 0;
   list->compute_constants = {};
   list->compute_constants_valid = 0;
}

inline void APIENTRY record_dispatch(D3D12DDI_HCOMMANDLIST handle, UINT x, UINT y, UINT z)
{
   auto *list = static_cast<RuntimeList *>(handle.pDrvPrivate);
   if (!list || FAILED(list->status) || !x || !y || !z)
      return;
   const auto *pipeline = static_cast<const RuntimePipeline *>(list->pipeline);
   if (list->closed || !pipeline || !pipeline->spirv || pipeline->root != list->compute_root || (!list->compute_output && !list->compute_table) ||
       (list->flags != D3D12DDI_COMMAND_QUEUE_FLAG_COMPUTE &&
        list->flags != D3D12DDI_COMMAND_QUEUE_FLAG_3D) || x > 65535 || y > 65535 || z > 65535) {
      list_error(*list, E_INVALIDARG);
      return;
   }
   auto &device = *list->device;
   uint64_t address = list->compute_output;
   uint64_t descriptor_bytes = UINT64_MAX;
   HRESULT status = E_INVALIDARG;
   {
      const std::lock_guard<std::mutex> lock(device.mutex);
      if (pipeline->root->table) {
         auto *heap = find_buffer_descriptor_heap(device, list->buffer_descriptor_heap);
         const auto *view = heap ? gpu_buffer_descriptor(*heap, list->compute_table) : nullptr;
         if (!view || view->kind != BufferDescriptorKind::uav || view->stride != 4 ||
             !live_buffer_descriptor(device, *view)) {
            // Report outside the device lock, like the root-UAV address path.
            address = 0;
         } else {
            address = view->address;
            descriptor_bytes = view->bytes;
         }
      }
      ComputeRootData root_data{};
      Allocation *input = nullptr;
      if (!compute_root_data(device, *pipeline->root, *list, root_data, input))
         address = 0;
      auto after = device.allocations.upper_bound(address);
      if (after != device.allocations.begin()) {
         auto &allocation = std::prev(after)->second;
         const uint64_t offset = address - allocation.address;
         if (offset < allocation.uav_bytes && allocation.uav_bytes - offset >= sizeof(uint32_t)) {
            try {
               const auto bytes = static_cast<uint32_t>(std::min(allocation.uav_bytes - offset, descriptor_bytes));
               list->operations.emplace_back(RecordedDispatch{
                  list->copies.size(), &allocation, address, bytes, {x, y, z}, pipeline->spirv, input, root_data});
               status = S_OK;
            } catch (const std::bad_alloc &) {
               status = E_OUTOFMEMORY;
            }
         }
      }
   }
   if (FAILED(status))
      list_error(*list, status);
}

inline HRESULT upload_compute_bytes(Device &device, Allocation &allocation, const void *source, size_t bytes)
{
   void *map = nullptr;
   const HRESULT status = lock_allocation(device, allocation, &map);
   if (FAILED(status))
      return status;
   std::memcpy(map, source, bytes);
   return unlock_allocation(device, allocation);
}

inline HRESULT submit_dispatch(RuntimeQueue &queue, const RecordedDispatch &dispatch)
{
   auto &device = *queue.device;
   HRESULT status = command_allocation(queue);
   if (SUCCEEDED(status) && !queue.compute_program)
      status = allocate(device, native_page, native_page, nullptr, &queue.compute_program);
   if (SUCCEEDED(status) && !queue.compute_completion)
      status = allocate(device, native_page, native_page, nullptr, &queue.compute_completion);
   if (FAILED(status))
      return status;

   if (queue.dispatch_shader != dispatch.spirv || queue.dispatch_address != dispatch.address ||
       queue.dispatch_bytes != dispatch.bytes || queue.dispatch_groups != dispatch.groups ||
       std::memcmp(&queue.dispatch_root_data, &dispatch.root_data, sizeof(dispatch.root_data))) {
      uint8_t binary[native_page];
      size_t binary_size;
      const size_t words = compile_compute_kernel_with_root_data(dispatch.spirv->data(), dispatch.spirv->size(),
         device.gpu_id, device.chip_id, dispatch.address, dispatch.bytes, &dispatch.root_data,
         queue.compute_program->address, queue.compute_completion->address, dispatch.groups.data(),
         queue.dispatch_commands.data(), queue.dispatch_commands.size(), binary, sizeof(binary), &binary_size);
      if (!words)
         return DXGI_ERROR_UNSUPPORTED;
      status = upload_compute_bytes(device, *queue.compute_program, binary, binary_size);
      if (FAILED(status))
         return status;
      queue.dispatch_words = words;
      queue.dispatch_shader = dispatch.spirv;
      queue.dispatch_address = dispatch.address;
      queue.dispatch_bytes = dispatch.bytes;
      queue.dispatch_groups = dispatch.groups;
      queue.dispatch_root_data = dispatch.root_data;
   }
   const auto command_bytes = static_cast<uint32_t>(queue.dispatch_words * sizeof(uint32_t));
   status = upload_compute_bytes(device, *queue.command, queue.dispatch_commands.data(), command_bytes);
   constexpr uint64_t zero = 0;
   if (SUCCEEDED(status))
      status = upload_compute_bytes(device, *queue.compute_completion, &zero, sizeof(zero));
   if (FAILED(status))
      return status;
   if (dispatch.input && dispatch.input != dispatch.output) {
      const RenderReference refs[]{
         {queue.command, VIOGPU_WDDM_REFERENCE_READ}, {queue.compute_program, VIOGPU_WDDM_REFERENCE_READ},
         {dispatch.output, VIOGPU_WDDM_REFERENCE_WRITE}, {queue.compute_completion, VIOGPU_WDDM_REFERENCE_WRITE},
         {dispatch.input, VIOGPU_WDDM_REFERENCE_READ}};
      return render_references<5>(queue, refs, command_bytes);
   }
   if (dispatch.input) {
      const RenderReference refs[]{
         {queue.command, VIOGPU_WDDM_REFERENCE_READ}, {queue.compute_program, VIOGPU_WDDM_REFERENCE_READ},
         {dispatch.output, VIOGPU_WDDM_REFERENCE_READ | VIOGPU_WDDM_REFERENCE_WRITE},
         {queue.compute_completion, VIOGPU_WDDM_REFERENCE_WRITE}};
      return render_references<4>(queue, refs, command_bytes);
   }
   const Allocation *refs[] = {queue.command, queue.compute_program, dispatch.output, queue.compute_completion};
   return render_indirect(queue, refs, command_bytes);
}

}
