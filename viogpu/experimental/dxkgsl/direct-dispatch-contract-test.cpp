/* SPDX-License-Identifier: MIT */
// Host-only scheduler contract. build-host-operation-checks.py extracts the
// production recorder and batching bodies; shader execution and KMT are modeled.
#include "host-operation-order.inc"
#include <cstdlib>

using namespace droidvm::adreno;

namespace {
unsigned checks = 0;
void check(bool value, const char *name)
{
   ++checks;
   if (!value) {
      std::printf("FAIL %s\n", name);
      std::exit(1);
   }
}
struct Transport {
   std::vector<int> events;
   unsigned copies = 0, dispatches = 0;
   unsigned fail_copy = 0, fail_dispatch = 0;
};
void list_error_cb(D3D12DDI_HRTCOMMANDLIST, HRESULT) {}

struct Fixture {
   explicit Fixture(D3D12DDI_COMMAND_QUEUE_FLAGS flags)
      : queue{&device, flags, &command},
        list{&device, {}, flags, std::make_shared<AllocatorRecording>(), 1, {}, {}},
        root{&device, true}, pipeline{&device, &root, std::make_shared<std::vector<uint32_t>>(1, 0x07230203), {}, {}}
   {
      device.domain.runtime_device = &transport;
      device.report_list_error = list_error_cb;
      command.map = commands.data();
      input.fill(0xc0ffee01); output.fill(0xdeadbeef); readback.fill(0x12345678);
      for (unsigned i = 0; i < 4; ++i) input[1 + i] = 7 + i;
      source = &device.allocations.emplace(0x20000, Allocation{0x20000, 4096, nullptr}).first->second;
      target = &device.allocations.emplace(0x30000, Allocation{0x30000, 4096, nullptr}).first->second;
      final = &device.allocations.emplace(0x40000, Allocation{0x40000, 4096, nullptr}).first->second;
      source->map = input.data(); target->map = output.data(); final->map = readback.data();
      target->uav_bytes = 4096;
      set_compute_root({&list}, {&root});
      set_compute_pipeline({&list}, {&pipeline});
      set_compute_uav({&list}, 0, target->address + 256);
   }
   void copy(Allocation &from, uint64_t from_offset, Allocation &to, uint64_t to_offset)
   {
      RecordedCopy copy{&from, &to, {}};
      check(encode_buffer_copy({from.address, from.bytes, from_offset},
                               {to.address, to.bytes, to_offset}, 16, copy.commands), "fixture copy packet");
      list.copies.push_back(copy);
   }
   void record()
   {
      copy(*source, 4, *target, 256);
      record_dispatch({&list}, 1, 1, 1);
      copy(*target, 256, *final, 512);
      list.closed = true;
   }
   HRESULT execute_list()
   {
      const D3D12DDI_HCOMMANDLIST handles[]{{&list}};
      return execute(queue, 1, handles);
   }
   bool guarded_result() const
   {
      for (unsigned i = 0; i < input.size(); ++i) {
         const auto input_expected = i >= 1 && i < 5 ? 7 + i - 1 : 0xc0ffee01;
         const auto output_expected = i >= 64 && i < 68 ? (i == 64 ? 22 : 7 + i - 64) : 0xdeadbeef;
         const auto readback_expected = i >= 128 && i < 132 ? (i == 128 ? 22 : 7 + i - 128) : 0x12345678;
         if (input[i] != input_expected || output[i] != output_expected || readback[i] != readback_expected)
            return false;
      }
      return true;
   }
   Transport transport;
   Device device{};
   Allocation command{0x10000, 4096, nullptr};
   RuntimeQueue queue;
   RuntimeList list;
   RuntimeRoot root;
   RuntimePipeline pipeline;
   Allocation *source, *target, *final;
   std::array<uint32_t, 1024> commands{}, input{}, output{}, readback{};
};
}

namespace droidvm::adreno {
HRESULT test_render(RuntimeQueue &queue, const RenderReference *refs, size_t count, uint32_t bytes)
{
   auto &trace = *static_cast<Transport *>(queue.device->domain.runtime_device);
   trace.events.push_back(1);
   if (++trace.copies == trace.fail_copy)
      return E_FAIL;
   check(bytes && bytes % sizeof(BufferCopyPacket) == 0 && bytes <= native_page, "copy batch packet bounds");
   const auto *commands = static_cast<const uint32_t *>(queue.command->map);
   const auto resolve = [&](uint64_t address, uint64_t length) -> unsigned char * {
      for (size_t i = 1; i < count; ++i) {
         const auto &allocation = *refs[i].allocation;
         if (address >= allocation.address && address - allocation.address <= allocation.bytes &&
             length <= allocation.bytes - (address - allocation.address))
            return static_cast<unsigned char *>(allocation.map) + address - allocation.address;
      }
      return nullptr;
   };
   for (size_t offset = 0; offset < bytes / 4; offset += BufferCopyPacket{}.size()) {
      const auto *packet = commands + offset;
      check(packet[0] == type7(0x75, 5) && packet[6] == type7(0x12, 0), "producer wait remains in copy packet");
      const auto length = uint64_t(packet[1]) * 4;
      auto *from = resolve(packet[2] | uint64_t(packet[3]) << 32, length);
      auto *to = resolve(packet[4] | uint64_t(packet[5]) << 32, length);
      check(from && to, "copy addresses resolve only through submitted references");
      std::memcpy(to, from, length);
   }
   return S_OK;
}
HRESULT submit_dispatch(RuntimeQueue &queue, const RecordedDispatch &dispatch)
{
   auto &trace = *static_cast<Transport *>(queue.device->domain.runtime_device);
   trace.events.push_back(2);
   if (++trace.dispatches == trace.fail_dispatch)
      return E_FAIL;
   check(dispatch.address >= dispatch.output->address && dispatch.bytes >= 4 &&
         dispatch.address - dispatch.output->address <= dispatch.output->bytes - 4,
         "modeled dispatch stays in recorded output range");
   auto *word = reinterpret_cast<uint32_t *>(static_cast<unsigned char *>(dispatch.output->map) +
                                           dispatch.address - dispatch.output->address);
   *word = *word * 3 + 1;
   return S_OK;
}
}

int main()
{
   for (auto flags : {D3D12DDI_COMMAND_QUEUE_FLAG_3D, D3D12DDI_COMMAND_QUEUE_FLAG_COMPUTE}) {
      Fixture f(flags); f.record();
      check(f.list.status == S_OK && f.list.operations.size() == 1 &&
            std::get<RecordedDispatch>(f.list.operations[0]).preceding_copies == 1,
            "DIRECT records copy-dispatch-copy");
      check(f.execute_list() == S_OK && f.transport.events == std::vector<int>{1, 2, 1} && f.guarded_result(),
            "copy-dispatch-copy order and guarded result");
      check(f.execute_list() == S_OK && f.transport.events == std::vector<int>{1, 2, 1, 1, 2, 1} && f.guarded_result(),
            "closed mixed list replay preserves order and guards");
   }
   {
      Fixture f(D3D12DDI_COMMAND_QUEUE_FLAG_3D); f.record(); f.transport.fail_copy = 1;
      check(f.execute_list() == E_FAIL && f.transport.events == std::vector<int>{1} && !f.transport.dispatches,
            "failed preceding copy prevents dispatch and trailing copy");
      check(f.execute_list() == E_FAIL && f.transport.events == std::vector<int>{1}, "failed mixed queue blocks reuse");
   }
   {
      Fixture f(D3D12DDI_COMMAND_QUEUE_FLAG_3D); f.record(); f.transport.fail_dispatch = 1;
      check(f.execute_list() == E_FAIL && f.transport.events == std::vector<int>{1, 2} &&
            f.readback[128] == 0x12345678, "failed dispatch prevents trailing readback copy");
   }
   {
      Fixture f(D3D12DDI_COMMAND_QUEUE_FLAG_3D); f.record(); f.list.flags = D3D12DDI_COMMAND_QUEUE_FLAG_COMPUTE;
      check(f.execute_list() == E_INVALIDARG && f.transport.events.empty(), "queue list mismatch rejects before submission");
   }
   std::printf("PASS native DIRECT dispatch and mixed operation ordering checks=%u\n", checks);
}
