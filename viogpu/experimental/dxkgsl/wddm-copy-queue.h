/* SPDX-License-Identifier: MIT */
#pragma once

#include <cstring>
#include "wddm-copy-command.h"

namespace droidvm::adreno {

/* The WDDM transport validates these structures against the MSM native wire
 * ABI and patches each BO address from its exact WDDM allocation. */
#pragma pack(push, 1)
template <unsigned Count>
struct NativeSubmission {
   struct {
      uint32_t command, length, sequence, response_offset, flags;
      uint32_t queue_id, bo_count, command_count, fence;
   } request;
   struct Buffer {
      uint32_t flags, handle;
      uint64_t presumed;
   } buffers[Count];
   struct {
      uint32_t type, submit_index, submit_offset, size, padding, relocation_count;
      uint64_t iova;
   } command;
};
#pragma pack(pop)

using CopySubmission = NativeSubmission<3>;
static_assert(sizeof(CopySubmission) == 116);
static_assert(offsetof(CopySubmission, buffers) == 36);
static_assert(offsetof(CopySubmission, command) == 84);

template <unsigned Count>
inline NativeSubmission<Count> make_submission(uint32_t queue_id, uint32_t fence,
                                               uint32_t command_bytes)
{
   NativeSubmission<Count> packet{};
   packet.request.command = 7; /* MSM_CCMD_GEM_SUBMIT */
   packet.request.length = sizeof(packet);
   packet.request.sequence = fence;
   packet.request.flags = 0x80000010; /* MSM_SUBMIT_NO_IMPLICIT | MSM_PIPE_3D0 */
   packet.request.queue_id = queue_id;
   packet.request.bo_count = Count;
   packet.request.command_count = 1;
   packet.request.fence = fence;
   packet.command.type = 1; /* MSM_SUBMIT_CMD_BUF */
   packet.command.size = command_bytes;
   return packet;
}

inline CopySubmission make_copy_submission(uint32_t queue_id, uint32_t fence, uint32_t command_bytes)
{
   auto packet = make_submission<3>(queue_id, fence, command_bytes);
   for (unsigned i = 0; i < 3; ++i)
      packet.buffers[i].flags = i == 2 ? 0x000a : 0x0009;
   return packet;
}

constexpr uint32_t copy_patch_offset(unsigned index)
{
   return offsetof(CopySubmission, buffers) + index * sizeof(CopySubmission::Buffer) +
          offsetof(CopySubmission::Buffer, presumed);
}

struct CopyQueue {
   tu_wddm_context *context;
   tu_wddm_allocation *indirect_buffer;
   HRESULT status = S_OK;
   uint32_t submitted = 0;
   uint32_t completed = 0;
};

/* This transfer queue serializes one indirect buffer through real retirement.
 * A failed or timed-out submit blocks reuse until context teardown. */
inline void APIENTRY execute_copy_lists(D3D12DDI_HCOMMANDQUEUE handle, UINT count,
                                        const D3D12DDI_HCOMMANDLIST *lists)
{
   auto *queue = static_cast<CopyQueue *>(handle.pDrvPrivate);
   if (!queue || FAILED(queue->status) || !count)
      return;
   const auto *list = count == 1 && lists ?
      static_cast<const CopyCommandList *>(lists[0].pDrvPrivate) : nullptr;
   if (!list || !list->closed || !list->recorded || FAILED(list->status) ||
       list->context != queue->context || !queue->indirect_buffer ||
       queue->indirect_buffer->context != queue->context ||
       queue->indirect_buffer == list->source || queue->indirect_buffer == list->destination ||
       !queue->indirect_buffer->handle || !list->source->handle || !list->destination->handle ||
       queue->indirect_buffer->private_info.Size < sizeof(list->commands)) {
      queue->status = E_INVALIDARG;
      return;
   }

   auto &context = *queue->context;
   void *mapped = nullptr;
   if (!tu_wddm_allocation_lock(queue->indirect_buffer, &mapped) || !mapped) {
      queue->status = E_FAIL;
      return;
   }
   std::memcpy(mapped, list->commands.data(), sizeof(list->commands));
   if (!tu_wddm_allocation_unlock(queue->indirect_buffer)) {
      queue->status = E_FAIL;
      return;
   }

   uint32_t fence = context.last_submitted_fence + 1;
   if (!fence)
      fence = 1;
   const auto packet = make_copy_submission(context.info.SubmitQueueId, fence, sizeof(list->commands));

   tu_wddm_allocation *const allocations[] = {queue->indirect_buffer, list->source, list->destination};
   tu_wddm_render_reference references[3]{};
   for (unsigned i = 0; i < 3; ++i) {
      const bool write = i == 2;
      references[i].allocation = allocations[i];
      references[i].flags = write ? VIOGPU_WDDM_REFERENCE_WRITE : VIOGPU_WDDM_REFERENCE_READ;
      references[i].length = allocations[i]->private_info.Size;
      references[i].patch_offset = copy_patch_offset(i);
   }

   if (!tu_wddm_context_render(&context, &packet, sizeof(packet), references, 3)) {
      queue->status = E_FAIL;
      return;
   }
   queue->submitted = fence;
   uint32_t completed = 0;
   if (!tu_wddm_context_wait_fence(&context, fence, UINT64_C(5000000000)) ||
       !tu_wddm_context_get_completed_fence(&context, &completed) || completed != fence) {
      queue->status = E_FAIL;
      return;
   }
   queue->completed = completed;
}

static_assert(std::is_same_v<decltype(&execute_copy_lists), PFND3D12DDI_EXECUTECOMMANDLISTS>);

}
