/* SPDX-License-Identifier: MIT */
#include "runtime-copy.h"
#include "runtime-color.h"

#include <cstdio>
#include <cstdlib>
#include <type_traits>

using namespace droidvm::adreno;

static_assert(std::is_same_v<decltype(&runtime_copy_buffer_resource), PFND3D12DDI_RESOURCECOPY>);
static_assert(std::is_same_v<decltype(&record_resource_copy), PFND3D12DDI_RESOURCECOPY>);
static_assert(std::is_same_v<decltype(&runtime_record_copy), PFND3D12DDI_COPYBUFFERREGION_0003>);
static_assert(std::is_same_v<decltype(&runtime_execute), PFND3D12DDI_EXECUTECOMMANDLISTS>);
static_assert(std::is_same_v<decltype(&record_barriers), PFND3D12DDI_RESOURCEBARRIER_0003>);

namespace {
struct Submission {
   D3DKMT_HANDLE source, destination;
   uint32_t fence;
   std::vector<BufferCopyPacket> packets;
};

struct Transport {
   std::array<uint8_t, native_page> indirect{};
   std::vector<Submission> submissions;
   unsigned locks = 0, unlocks = 0, renders = 0, retires = 0;
   uint32_t pending = 0;
   unsigned reject_render = 0;
   bool reject_retire = false;
   unsigned list_errors = 0;
};

unsigned checks = 0;
void check(bool value, const char *label)
{
   ++checks;
   if (!value) {
      std::fprintf(stderr, "FAIL %s\n", label);
      std::exit(1);
   }
}

HRESULT APIENTRY mock_lock(HANDLE context, D3DDDICB_LOCK2 *request)
{
   auto &transport = *static_cast<Transport *>(context);
   check(!transport.pending && request->hAllocation == 1, "lock only a retired command buffer");
   ++transport.locks;
   request->pData = transport.indirect.data();
   return S_OK;
}

HRESULT APIENTRY mock_unlock(HANDLE context, const D3DDDICB_UNLOCK2 *request)
{
   auto &transport = *static_cast<Transport *>(context);
   check(!transport.pending && request->hAllocation == 1, "unlock only the command buffer");
   ++transport.unlocks;
   return S_OK;
}

template <unsigned Count>
HRESULT record_submission(Transport &transport, D3DDDICB_RENDER &request)
{
   check(!transport.pending && transport.locks == transport.unlocks, "submission follows unlock and retirement");
   check(request.NumPatchLocations == Count, "one patch per allocation");
   const auto *buffer = static_cast<const unsigned char *>(request.pNewCommandBuffer);
   VIOGPU_WDDM_RENDER_COMMAND header{};
   std::memcpy(&header, buffer, sizeof(header));
   check(header.Opcode == VIOGPU_WDDM_RENDER_NATIVE_SUBMIT &&
         header.AllocationReferenceCount == Count &&
         header.CommandStreamOffset <= request.CommandLength &&
         sizeof(NativeSubmission<Count>) == request.CommandLength - header.CommandStreamOffset, "native packet framing");
   NativeSubmission<Count> native{};
   std::memcpy(&native, buffer + header.CommandStreamOffset, sizeof(native));
   check(native.request.queue_id == 7 && native.request.fence != 0 && native.request.bo_count == Count,
         "queue, BO count and nonzero fence");
   const auto *allocations = request.pNewAllocationList;
   check(allocations[0].hAllocation == 1 && !allocations[0].WriteOperation && native.buffers[0].flags == 0x9,
         "command buffer is read-only");
   if constexpr (Count == 2) {
      check(allocations[1].WriteOperation && native.buffers[1].flags == 0xb,
            "one shared BO carries read and write access");
   } else {
      check(!allocations[1].WriteOperation && allocations[2].WriteOperation &&
            native.buffers[1].flags == 0x9 && native.buffers[2].flags == 0xa,
            "distinct source and destination access");
   }
   const unsigned bytes = native.command.size;
   check(bytes && bytes <= transport.indirect.size() && bytes % sizeof(BufferCopyPacket) == 0,
         "indirect packet count fits the mapped page");
   if (++transport.renders == transport.reject_render)
      return E_FAIL;
   Submission result{allocations[1].hAllocation, allocations[Count - 1].hAllocation, native.request.fence,
      std::vector<BufferCopyPacket>(bytes / sizeof(BufferCopyPacket))};
   std::memcpy(result.packets.data(), transport.indirect.data(), bytes);
   transport.submissions.push_back(std::move(result));
   transport.pending = native.request.fence;
   return S_OK;
}

HRESULT APIENTRY mock_render(HANDLE context, D3DDDICB_RENDER *request)
{
   auto &transport = *static_cast<Transport *>(context);
   check(request->NumAllocations == 2 || request->NumAllocations == 3, "unique BO references");
   return request->NumAllocations == 2 ? record_submission<2>(transport, *request)
                                        : record_submission<3>(transport, *request);
}

void APIENTRY mock_list_error(D3D12DDI_HRTCOMMANDLIST list, HRESULT status)
{
   check(status == E_INVALIDARG, "invalid copy rejected at record time");
   ++static_cast<Transport *>(list.handle)->list_errors;
}

HRESULT APIENTRY mock_escape(HANDLE context, const D3DDDICB_ESCAPE *request)
{
   auto &transport = *static_cast<Transport *>(context);
   auto &fence = *static_cast<VIOGPU_WDDM_FENCE_INFO *>(request->pPrivateDriverData);
   check(transport.pending && request->PrivateDriverDataSize == sizeof(fence) &&
         fence.Opcode == VIOGPU_WDDM_ESCAPE_GET_COMPLETED_FENCE, "exact retirement query");
   if (transport.reject_retire)
      return E_ACCESSDENIED;
   fence.ResetGeneration = fence.ExpectedResetGeneration;
   fence.ContextId = 5;
   fence.CompletedFence = transport.pending;
   transport.pending = 0;
   ++transport.retires;
   return S_OK;
}

D3DDDI_DEVICECALLBACKS callbacks()
{
   D3DDDI_DEVICECALLBACKS result{};
   result.pfnLock2Cb = mock_lock;
   result.pfnUnlock2Cb = mock_unlock;
   result.pfnRenderCb = mock_render;
   return result;
}

struct Fixture {
   explicit Fixture(D3D12DDI_COMMAND_QUEUE_FLAGS flags = D3D12DDI_COMMAND_QUEUE_FLAG_COPY)
      : device({}, callbacks(), {}, {}), queue{&device, {}, flags}
   {
      device.domain.runtime_device = &transport;
      device.report_list_error = mock_list_error;
      queue.context.runtime_device = &transport;
      queue.context.runtime_adapter = &transport;
      queue.context.escape = mock_escape;
      queue.context.generation = 3;
      queue.context.native.ContextId = 5;
      queue.context.native.SubmitQueueId = 7;
      queue.context.buffers.pCommandBuffer = command.data();
      queue.context.buffers.CommandBufferSize = command.size();
      queue.context.buffers.pAllocationList = allocations.data();
      queue.context.buffers.AllocationListSize = allocations.size();
      queue.context.buffers.pPatchLocationList = patches.data();
      queue.context.buffers.PatchLocationListSize = patches.size();
      queue.command = &command_bo;
   }

   RuntimeList list(std::vector<RecordedCopy> recorded = {})
   {
      RuntimeList result{&device, {&transport}, queue.flags, std::make_shared<AllocatorRecording>(), 1,
         std::move(recorded), {}};
      result.closed = true;
      return result;
   }

   RecordedCopy copy(unsigned word, bool other_destination = false)
   {
      RecordedCopy result{&source, other_destination ? &other : &destination, {}};
      check(encode_buffer_copy({source.address, source.bytes, word * 4},
                               {result.destination->address, result.destination->bytes, word * 4},
                               4, result.commands), "fixture packet encoding");
      return result;
   }

   Transport transport;
   Device device;
   RuntimeQueue queue;
   Allocation command_bo{0x10000, native_page, nullptr, 1, false, true};
   Allocation source{0x20000, native_page, nullptr, 2, false, true};
   Allocation destination{0x30000, native_page, nullptr, 3, false, true};
   Allocation other{0x40000, native_page, nullptr, 4, false, true};
   std::array<uint8_t, 512> command;
   std::array<D3DDDI_ALLOCATIONLIST, 3> allocations;
   std::array<D3DDDI_PATCHLOCATIONLIST, 3> patches;
};
}

int main()
{
   {
      Fixture f;
      HeapStorage backing{&f.device, &f.source, true};
      Resource from{&backing, 64}, via{&backing, 64}, to{&backing, 64};
      via.offset = 128; to.offset = 256;
      for (auto *resource : {&from, &via, &to}) register_resource(f.device, *resource);
      auto list = f.list(); list.closed = false;
      runtime_copy_buffer_resource({&list}, {&via}, {&from});
      D3D12DDIARG_RESOURCE_BARRIER_0003 barrier{};
      barrier.Type = D3D12DDI_RESOURCE_BARRIER_TYPE_TRANSITION;
      barrier.Transition = {{&via}, UINT32_MAX, D3D12DDI_RESOURCE_STATE_COPY_DEST,
         D3D12DDI_RESOURCE_STATE_COPY_SOURCE};
      record_barriers({&list}, 1, &barrier);
      runtime_copy_buffer_resource({&list}, {&to}, {&via});
      list.closed = true;
      const D3D12DDI_HCOMMANDLIST handles[]{{&list}};
      check(execute(f.queue, 1, handles) == S_OK && f.transport.renders == 1 && f.transport.retires == 1,
            "dependent same-BO copies across a transition share one retired batch");
      const auto &packets = f.transport.submissions.front().packets;
      check(packets.size() == 2 && packets[0][2] == f.source.address &&
            packets[0][4] == f.source.address + 128 && packets[1][2] == f.source.address + 128 &&
            packets[1][4] == f.source.address + 256 && packets[0][6] == type7(0x12, 0) &&
            packets[1][6] == type7(0x12, 0), "transition retains producer wait and dependent packet order");
      auto invalid = f.list(); invalid.closed = false;
      runtime_copy_buffer_resource({&invalid}, {&via}, {&from});
      barrier.Transition.hResource = {reinterpret_cast<void *>(uintptr_t{1})};
      record_barriers({&invalid}, 1, &barrier);
      invalid.closed = true;
      const D3D12DDI_HCOMMANDLIST rejected[]{{&invalid}};
      check(execute(f.queue, 1, rejected) == E_INVALIDARG && f.transport.renders == 1 &&
            f.transport.list_errors == 1, "invalid barrier blocks already-recorded copies from submission");
   }

   {
      Fixture f;
      HeapStorage backing{&f.device, &f.source, true};
      Resource from{&backing, 64}, to{&backing, 64}, overlapping{&backing, 64}, shorter{&backing, 32};
      to.offset = 128;
      overlapping.offset = 32;
      shorter.offset = 256;
      for (auto *resource : {&from, &to, &overlapping, &shorter})
         register_resource(f.device, *resource);
      auto first = f.list(), second = f.list();
      first.closed = second.closed = false;
      runtime_copy_buffer_resource({&first}, {&to}, {&from});
      const D3D12DDIARG_BUFFER_PLACEMENT src{{{{&from}, 4}}}, dst{{{{&to}, 40}}};
      runtime_record_copy({&second}, dst, src, 16);
      first.closed = second.closed = true;
      const D3D12DDI_HCOMMANDLIST lists[]{{&first}, {&second}};
      check(first.copies.size() == 1 && second.copies.size() == 1 &&
            execute(f.queue, 2, lists) == S_OK && f.transport.retires == 1,
            "disjoint aliases share one native submission");
      const auto &sent = f.transport.submissions.front();
      const auto &full = sent.packets[0];
      const auto &region = sent.packets[1];
      check(sent.packets.size() == 2 && sent.source == 2 && sent.destination == 2 &&
            full[1] == 16 && full[2] == f.source.address && full[4] == f.source.address + 128 &&
            region[1] == 4 && region[2] == f.source.address + 4 && region[4] == f.source.address + 168,
            "full and partial packet addresses honor logical offsets");
      auto reject = [&](D3D12DDI_HRESOURCE destination, D3D12DDI_HRESOURCE source) {
         auto list = f.list();
         list.closed = false;
         runtime_copy_buffer_resource({&list}, destination, source);
         check(list.status == E_INVALIDARG && list.copies.empty(), "invalid full-resource copy leaves the list empty");
      };
      reject({&overlapping}, {&from});
      reject({&from}, {&from});
      reject({&shorter}, {&from});
      reject({&to}, {reinterpret_cast<void *>(uintptr_t{1})});
      check(f.transport.list_errors == 4 && f.transport.renders == 1, "invalid copies never write the command page");
      auto stale = f.list();
      stale.closed = false;
      record_resource_copy({&stale}, {reinterpret_cast<void *>(uintptr_t{1})}, {&from});
      check(stale.status == E_INVALIDARG && stale.copies.empty(), "foreign ResourceCopy handle is rejected");
      auto same = f.list();
      same.closed = false;
      const D3D12DDIARG_BUFFER_PLACEMENT same_src{{{{&from}, 0}}}, same_dst{{{{&from}, 32}}};
      runtime_record_copy({&same}, same_dst, same_src, 32);
      check(same.status == S_OK && same.copies.size() == 1 &&
            same.copies.front().commands[2] == f.source.address &&
            same.copies.front().commands[4] == f.source.address + 32,
            "same-resource adjacent CopyBufferRegion is recorded");
      same.closed = true;
      const D3D12DDI_HCOMMANDLIST same_list[]{{&same}};
      check(execute(f.queue, 1, same_list) == S_OK && f.transport.retires == 2,
            "same-resource adjacent CopyBufferRegion executes");
      auto overlap = f.list();
      overlap.closed = false;
      const D3D12DDIARG_BUFFER_PLACEMENT overlap_src{{{{&from}, 0}}}, overlap_dst{{{{&from}, 16}}};
      runtime_record_copy({&overlap}, overlap_dst, overlap_src, 32);
      check(overlap.status == E_INVALIDARG && overlap.copies.empty(),
            "same-resource overlapping CopyBufferRegion is rejected");
   }
   {
      Fixture f;
      const auto a = f.copy(10), b = f.copy(20), c = f.copy(30), d = f.copy(40);
      auto first = f.list({a, b}), empty = f.list(), second = f.list({c}), third = f.list({d});
      const D3D12DDI_HCOMMANDLIST lists[]{{&first}, {&empty}, {&second}, {&third}};
      check(execute(f.queue, 4, lists) == S_OK, "adjacent copy lists execute");
      check(f.transport.renders == 1 && f.transport.retires == 1 &&
            f.transport.locks == 1 && f.transport.unlocks == 1, "one transport round trip for three lists");
      auto &record = f.transport.submissions.front();
      check(record.source == 2 && record.destination == 3 && record.fence == 1 &&
            record.packets == std::vector{a.commands, b.commands, c.commands, d.commands},
            "same resource pair and exact packet order");
      check(execute(f.queue, 1, lists) == S_OK && f.transport.renders == 2 &&
            f.transport.submissions.back().fence == 2, "separate calls have separate retirement");
   }
   {
      Fixture f;
      auto first = f.list({f.copy(10)}), second = f.list({f.copy(20, true)}), third = f.list({f.copy(30)});
      const D3D12DDI_HCOMMANDLIST lists[]{{&first}, {&second}, {&third}};
      check(execute(f.queue, 3, lists) == S_OK && f.transport.retires == 3 &&
            f.transport.submissions[0].destination == 3 && f.transport.submissions[1].destination == 4 &&
            f.transport.submissions[2].destination == 3, "resource changes split ordered submissions");
   }
   {
      Fixture f;
      constexpr size_t capacity = native_page / sizeof(BufferCopyPacket);
      const auto a = f.copy(10), b = f.copy(20);
      auto first = f.list(std::vector<RecordedCopy>(capacity - 1, a)), second = f.list({a, b});
      const D3D12DDI_HCOMMANDLIST lists[]{{&first}, {&second}};
      check(execute(f.queue, 2, lists) == S_OK && f.transport.retires == 2 &&
            f.transport.submissions[0].packets == std::vector<BufferCopyPacket>(capacity, a.commands) &&
            f.transport.submissions[1].packets == std::vector{b.commands}, "page split preserves all packets");
   }
   {
      Fixture f(D3D12DDI_COMMAND_QUEUE_FLAG_3D);
      auto first = f.list({f.copy(10)}), second = f.list({f.copy(20)});
      const D3D12DDI_HCOMMANDLIST lists[]{{&first}, {&second}};
      check(execute(f.queue, 2, lists) == S_OK && f.transport.retires == 2, "direct queues retain list boundaries");
   }
   {
      Fixture f;
      auto first = f.list({f.copy(10)}), second = f.list({f.copy(20)});
      const D3D12DDI_HCOMMANDLIST lists[]{{&first}, {&second}};
      second.closed = false;
      check(execute(f.queue, 2, lists) == E_INVALIDARG && f.transport.locks == 0,
            "all lists validated before command writes");
      second.closed = true;
      ++second.recording->generation;
      check(execute(f.queue, 2, lists) == DXGI_ERROR_INVALID_CALL && f.transport.locks == 0,
            "invalidated allocator prevents partial submission");
      check(execute(f.queue, 0, nullptr) == S_OK, "zero lists perform no work");
   }
   {
      Fixture f;
      auto first = f.list({f.copy(10)}), second = f.list({f.copy(20, true)}), third = f.list({f.copy(30)});
      const D3D12DDI_HCOMMANDLIST lists[]{{&first}, {&second}, {&third}};
      f.transport.reject_render = 2;
      check(execute(f.queue, 3, lists) == E_FAIL && f.transport.renders == 2 && f.transport.retires == 1,
            "failed submission stops remaining work");
      check(execute(f.queue, 1, lists) == E_FAIL && f.transport.locks == 2, "submission error blocks reuse");
   }
   {
      Fixture f;
      auto first = f.list({f.copy(10)}), second = f.list({f.copy(20, true)});
      const D3D12DDI_HCOMMANDLIST lists[]{{&first}, {&second}};
      f.transport.reject_retire = true;
      check(execute(f.queue, 2, lists) == E_ACCESSDENIED && f.transport.renders == 1 &&
            f.queue.pending == 1 && f.device.submitted_work_pending, "unknown retirement preserves pending work");
      check(execute(f.queue, 1, lists) == E_ACCESSDENIED && f.transport.locks == 1, "pending command page cannot be reused");
   }
   std::printf("PASS native copy batching checks=%u, 3 adjacent lists -> 1 render and retirement\n", checks);
}
