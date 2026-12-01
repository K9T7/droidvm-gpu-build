/* SPDX-License-Identifier: MIT */
#pragma once

#include "adreno-compute-packet.h"
#include "dxbc-compute.h"
#include "runtime-copy.h"
#include "runtime-graphics-state.h"

namespace droidvm::adreno {

struct RuntimeRoot { Device *device; bool compute; };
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

inline bool valid_compute_root(const D3D12DDIARG_CREATE_ROOT_SIGNATURE_0001 *request)
{
   if (!request || request->NodeMask > 1 || !request->pRootSignature)
      return false;
   const auto &desc = *request->pRootSignature;
   if (desc.NumStaticSamplers)
      return false;
   if (!desc.NumParameters)
      return !(desc.Flags & ~D3D12DDI_ROOT_SIGNATURE_FLAG_ALLOW_INPUT_ASSEMBLER_INPUT_LAYOUT);
   if (desc.Flags || desc.NumParameters != 1 || !desc.pRootParameters)
      return false;
   const auto &parameter = *desc.pRootParameters;
   return parameter.ParameterType == D3D12DDI_ROOT_PARAMETER_TYPE_UAV &&
      parameter.ShaderVisibility == D3D12DDI_SHADER_VISIBILITY_ALL &&
      !parameter.Descriptor.ShaderRegister && !parameter.Descriptor.RegisterSpace;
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
   new (root.pDrvPrivate) RuntimeRoot{
      static_cast<Device *>(handle.pDrvPrivate), request->pRootSignature->NumParameters == 1};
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
   if (!list)
      return;
   if (root && (root->device != list->device || !root->compute)) {
      list_error(*list, E_INVALIDARG);
      return;
   }
   list->compute_root = root;
   list->compute_output = 0;
}

inline void APIENTRY set_compute_pipeline(D3D12DDI_HCOMMANDLIST handle, D3D12DDI_HPIPELINESTATE pipeline_handle)
{
   auto *list = static_cast<RuntimeList *>(handle.pDrvPrivate);
   const auto *pipeline = static_cast<const RuntimePipeline *>(pipeline_handle.pDrvPrivate);
   if (!list)
      return;
   if (pipeline && pipeline->device != list->device) {
      list_error(*list, E_INVALIDARG);
      return;
   }
   list->pipeline = pipeline;
}

inline void APIENTRY set_compute_uav(D3D12DDI_HCOMMANDLIST handle, UINT index, D3D12DDI_GPU_VIRTUAL_ADDRESS address)
{
   auto *list = static_cast<RuntimeList *>(handle.pDrvPrivate);
   if (!list)
      return;
   if (!list->compute_root || index || (address & 3)) {
      list_error(*list, E_INVALIDARG);
      return;
   }
   list->compute_output = address;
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
}

inline void APIENTRY record_dispatch(D3D12DDI_HCOMMANDLIST handle, UINT x, UINT y, UINT z)
{
   auto *list = static_cast<RuntimeList *>(handle.pDrvPrivate);
   if (!list || FAILED(list->status) || !x || !y || !z)
      return;
   const auto *pipeline = static_cast<const RuntimePipeline *>(list->pipeline);
   if (list->closed || !pipeline || !pipeline->spirv || pipeline->root != list->compute_root || !list->compute_output ||
       list->flags != D3D12DDI_COMMAND_QUEUE_FLAG_COMPUTE || x > 65535 || y > 65535 || z > 65535) {
      list_error(*list, E_INVALIDARG);
      return;
   }
   auto &device = *list->device;
   const uint64_t address = list->compute_output;
   HRESULT status = E_INVALIDARG;
   {
      const std::lock_guard<std::mutex> lock(device.mutex);
      auto after = device.allocations.upper_bound(address);
      if (after != device.allocations.begin()) {
         auto &allocation = std::prev(after)->second;
         const uint64_t offset = address - allocation.address;
         if (offset < allocation.uav_bytes && allocation.uav_bytes - offset >= sizeof(uint32_t)) {
            try {
               const auto bytes = static_cast<uint32_t>(allocation.uav_bytes - offset);
               list->operations.emplace_back(RecordedDispatch{
                  list->copies.size(), &allocation, address, bytes, {x, y, z}, pipeline->spirv});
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
       queue.dispatch_bytes != dispatch.bytes || queue.dispatch_groups != dispatch.groups) {
      uint8_t binary[native_page];
      size_t binary_size;
      const size_t words = compile_compute_kernel(dispatch.spirv->data(), dispatch.spirv->size(),
         device.gpu_id, device.chip_id, dispatch.address, dispatch.bytes,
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
   }
   const auto command_bytes = static_cast<uint32_t>(queue.dispatch_words * sizeof(uint32_t));
   status = upload_compute_bytes(device, *queue.command, queue.dispatch_commands.data(), command_bytes);
   constexpr uint64_t zero = 0;
   if (SUCCEEDED(status))
      status = upload_compute_bytes(device, *queue.compute_completion, &zero, sizeof(zero));
   if (FAILED(status))
      return status;
   const Allocation *refs[] = {queue.command, queue.compute_program, dispatch.output, queue.compute_completion};
   return render_indirect(queue, refs, command_bytes);
}

}
