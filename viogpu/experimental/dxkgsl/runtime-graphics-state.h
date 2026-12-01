/* SPDX-License-Identifier: MIT */
#pragma once

#include "runtime-copy.h"

namespace droidvm::adreno {

template<typename Desc>
struct GraphicsState {
   Device *device;
   Desc desc;
};

template<typename Desc>
SIZE_T APIENTRY graphics_state_size(D3D12DDI_HDEVICE handle, const Desc *desc)
{
   return handle.pDrvPrivate && desc ? sizeof(GraphicsState<Desc>) : 0;
}

template<typename Desc, typename Handle>
void APIENTRY create_graphics_state(D3D12DDI_HDEVICE handle, const Desc *desc, Handle state)
{
   auto *device = static_cast<Device *>(handle.pDrvPrivate);
   if (!device || !state.pDrvPrivate)
      return;
   if (!desc) {
      device->report_error({device->domain.runtime_device}, E_INVALIDARG);
      return;
   }
   new (state.pDrvPrivate) GraphicsState<Desc>{device, *desc};
}

template<typename Desc, typename Handle>
void APIENTRY destroy_graphics_state(D3D12DDI_HDEVICE, Handle state)
{
   if (state.pDrvPrivate)
      static_cast<GraphicsState<Desc> *>(state.pDrvPrivate)->~GraphicsState<Desc>();
}

inline bool pipeline_rasterization(Device &device, const D3D12DDIARG_CREATE_PIPELINE_STATE_0001 &request,
                                    GraphicsRasterState &out)
{
   out = {0, 0, 0, 1, 0xf};
   if (const auto *blend = static_cast<const GraphicsState<D3D12DDI_BLEND_DESC> *>(request.hBlendState.pDrvPrivate)) {
      const auto &target = blend->desc.RenderTarget[0];
      if (blend->device != &device || blend->desc.AlphaToCoverageEnable ||
          target.BlendEnable || target.LogicOpEnable || (target.RenderTargetWriteMask & ~0xf))
         return false;
      out.write_mask = target.RenderTargetWriteMask;
   }
   if (const auto *depth = static_cast<const GraphicsState<D3D12DDI_DEPTH_STENCIL_DESC> *>(
         request.hDepthStencilState.pDrvPrivate)) {
      if (depth->device != &device || depth->desc.DepthEnable || depth->desc.StencilEnable)
         return false;
   }
   if (const auto *raster = static_cast<const GraphicsState<D3D12DDI_RASTERIZER_DESC> *>(
         request.hRasterizerState.pDrvPrivate)) {
      const auto &desc = raster->desc;
      if (raster->device != &device || desc.FillMode != D3D12DDI_FILL_MODE_SOLID ||
          desc.CullMode < D3D12DDI_CULL_MODE_NONE || desc.CullMode > D3D12DDI_CULL_MODE_BACK ||
          desc.DepthBias || desc.DepthBiasClamp || desc.SlopeScaledDepthBias || desc.MultisampleEnable ||
          desc.AntialiasedLineEnable || desc.ForcedSampleCount || desc.ConservativeRasterizationMode)
         return false;
      out.front_clockwise = !desc.FrontCounterClockwise;
      out.cull_front = desc.CullMode == D3D12DDI_CULL_MODE_FRONT;
      out.cull_back = desc.CullMode == D3D12DDI_CULL_MODE_BACK;
      out.depth_clip = !!desc.DepthClipEnable;
   }
   if (const auto *layout = static_cast<const GraphicsState<D3D12DDIARG_CREATEELEMENTLAYOUT> *>(
         request.hElementLayout.pDrvPrivate)) {
      if (layout->device != &device || layout->desc.NumElements)
         return false;
   }
   return true;
}

}
