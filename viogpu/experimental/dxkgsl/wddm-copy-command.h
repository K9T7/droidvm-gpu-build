/* SPDX-License-Identifier: MIT */
#pragma once

#include <type_traits>
#include "tu_knl_wddm.h"
#include "adreno-buffer-copy.h"

/* Scope the WDK's legacy SAL spelling to this include for MinGW. */
#if defined(__MINGW32__) && !defined(__out)
#define DROIDVM_DEFINE_LEGACY_SAL_OUT
#define __out
#endif
#include <d3d12umddi.h>
#ifdef DROIDVM_DEFINE_LEGACY_SAL_OUT
#undef __out
#undef DROIDVM_DEFINE_LEGACY_SAL_OUT
#endif

namespace droidvm::adreno {

struct CopyCommandList {
   tu_wddm_context *context;
   tu_wddm_allocation *source = nullptr;
   tu_wddm_allocation *destination = nullptr;
   BufferCopyPacket commands{};
   HRESULT status = S_OK;
   bool recorded = false;
   bool closed = false;
};

/* The transfer-only command list stores one copy. Lifetime of the command
 * list and the resource private storage is owned by its context. */
inline void APIENTRY record_copy(D3D12DDI_HCOMMANDLIST command_list,
                                D3D12DDIARG_BUFFER_PLACEMENT destination,
                                D3D12DDIARG_BUFFER_PLACEMENT source,
                                UINT64 bytes)
{
   auto *list = static_cast<CopyCommandList *>(command_list.pDrvPrivate);
   if (!list || FAILED(list->status) || !bytes)
      return;

   auto *src = static_cast<tu_wddm_allocation *>(source.BaseAddress.UMD.hResource.pDrvPrivate);
   auto *dst = static_cast<tu_wddm_allocation *>(destination.BaseAddress.UMD.hResource.pDrvPrivate);
   if (list->recorded || list->closed || !src || !dst || !src->handle || !dst->handle ||
       src->context != list->context || dst->context != list->context ||
       !encode_buffer_copy(
          {src->private_info.RequestedIova, src->private_info.Size, source.BaseAddress.UMD.Offset},
          {dst->private_info.RequestedIova, dst->private_info.Size, destination.BaseAddress.UMD.Offset},
          bytes, list->commands)) {
      list->status = E_INVALIDARG;
      return;
   }

   list->source = src;
   list->destination = dst;
   list->recorded = true;
}

inline void APIENTRY close_copy_list(D3D12DDI_HCOMMANDLIST command_list)
{
   auto *list = static_cast<CopyCommandList *>(command_list.pDrvPrivate);
   if (list)
      list->closed = true;
}

inline void APIENTRY reset_copy_list(D3D12DDI_HCOMMANDLIST command_list,
                                   const D3D12DDIARG_RESETCOMMANDLIST *)
{
   auto *list = static_cast<CopyCommandList *>(command_list.pDrvPrivate);
   if (list)
      *list = CopyCommandList{list->context};
}

static_assert(std::is_same_v<decltype(&record_copy), PFND3D12DDI_COPYBUFFERREGION_0003>);
static_assert(std::is_same_v<decltype(&close_copy_list), PFND3D12DDI_CLOSECOMMANDLIST>);
static_assert(std::is_same_v<decltype(&reset_copy_list), PFND3D12DDI_RESETCOMMANDLIST>);

}
