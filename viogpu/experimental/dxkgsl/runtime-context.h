/* SPDX-License-Identifier: MIT */
#pragma once

#include "wddm-copy-command.h"

namespace droidvm::adreno {

struct RuntimeContext {
   HANDLE runtime_adapter;
   HANDLE runtime_device;
   D3D12DDI_HRTCOMMANDQUEUE runtime_queue;
   PFND3D12DDI_CREATECONTEXT_CB create;
   PFND3D12DDI_DESTROYCONTEXT_CB destroy;
   PFND3DDDI_ESCAPECB escape;
   uint64_t generation;
   D3DDDICB_CREATECONTEXT buffers{};
   VIOGPU_WDDM_CONTEXT_INFO native{};
};

struct SharedContextCreate {
   VIOGPU_WDDM_CONTEXT_CREATE base;
   uint32_t allocation_context_id;
   uint32_t reserved;
};

static_assert(sizeof(SharedContextCreate) == 40);
static_assert(offsetof(SharedContextCreate, allocation_context_id) == 32);

inline HRESULT context_escape(const RuntimeContext &context, void *data, UINT size)
{
   D3DDDICB_ESCAPE request{};
   request.hDevice = context.runtime_device;
   request.hContext = context.buffers.hContext;
   request.pPrivateDriverData = data;
   request.PrivateDriverDataSize = size;
   return context.escape(context.runtime_adapter, &request);
}

inline HRESULT query_runtime_context(RuntimeContext &context, uint32_t domain_id = 0)
{
   const auto &buffers = context.buffers;
   if (!buffers.hContext || !buffers.pCommandBuffer ||
       buffers.CommandBufferSize < sizeof(VIOGPU_WDDM_RENDER_COMMAND) ||
       buffers.CommandBufferSize > TU_WDDM_MAX_RENDER_COMMAND_SIZE ||
       !buffers.pAllocationList || !buffers.AllocationListSize ||
       buffers.AllocationListSize > TU_WDDM_MAX_RENDER_ALLOCATIONS ||
       !buffers.pPatchLocationList || !buffers.PatchLocationListSize ||
       buffers.PatchLocationListSize > TU_WDDM_MAX_RENDER_ALLOCATIONS)
      return E_FAIL;
   VIOGPU_WDDM_CONTEXT_INFO info{};
   info.Header = {VIOGPU_WDDM_ABI_MAGIC, VIOGPU_WDDM_ABI_VERSION, sizeof(info), 0};
   info.Opcode = VIOGPU_WDDM_ESCAPE_GET_CONTEXT_INFO;
   info.ExpectedResetGeneration = context.generation;
   const HRESULT status = context_escape(context, &info, sizeof(info));
   if (FAILED(status))
      return status;
   if (!tu_wddm_validate_context_info(&info, context.generation) ||
       (domain_id && info.ContextId != domain_id))
      return E_FAIL;
   context.native = info;
   return S_OK;
}

inline HRESULT close_runtime_context(RuntimeContext &context)
{
   if (!context.buffers.hContext)
      return S_OK;
   D3DDDICB_DESTROYCONTEXT request{};
   request.hContext = context.buffers.hContext;
   const HRESULT status = context.destroy(context.runtime_queue, &request);
   if (SUCCEEDED(status)) {
      context.buffers = {};
      context.native = {};
   }
   return status;
}

inline HRESULT open_runtime_context(RuntimeContext &context, uint32_t domain_id)
{
   if (context.buffers.hContext || !context.runtime_device || !context.runtime_adapter ||
       !context.runtime_queue.handle || !context.create || !context.destroy || !context.escape ||
       !context.generation)
      return E_INVALIDARG;

   constexpr uint32_t shared_domain = 1; // VIOGPU_WDDM_CONTEXT_SHARED_DOMAIN
   SharedContextCreate data{};
   data.base.Header = {VIOGPU_WDDM_ABI_MAGIC, VIOGPU_WDDM_ABI_VERSION, sizeof(data), 0};
   data.base.ExpectedResetGeneration = context.generation;
   data.base.Flags = shared_domain;
   data.allocation_context_id = domain_id;
   D3DDDICB_CREATECONTEXT request{};
   request.EngineAffinity = 1;
   request.pPrivateDriverData = &data;
   request.PrivateDriverDataSize = sizeof(data);
   const HRESULT status = context.create(context.runtime_queue, &request);
   request.pPrivateDriverData = nullptr;
   request.PrivateDriverDataSize = 0;
   context.buffers = request;

   return FAILED(status) ? status : query_runtime_context(context, domain_id);
}

}
