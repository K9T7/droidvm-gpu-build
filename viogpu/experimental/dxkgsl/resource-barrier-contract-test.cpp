/* SPDX-License-Identifier: MIT */
#ifdef _WIN32
#include "runtime-resource-barriers.h"
#else
#include "host-resource-barriers.inc"
#endif
#include <cstdio>
#include <cstdlib>
#include <type_traits>

using namespace droidvm::adreno;
#ifdef _WIN32
static_assert(std::is_same_v<decltype(&record_barriers), PFND3D12DDI_RESOURCEBARRIER_0003>);
#endif
namespace {
unsigned checks = 0;
void check(bool value, const char *label)
{
   ++checks;
   if (!value) { std::fprintf(stderr, "FAIL %s\n", label); std::exit(1); }
}
struct Errors { Device *device; unsigned count = 0; HRESULT last = S_OK; };
void APIENTRY report(D3D12DDI_HRTCOMMANDLIST runtime, HRESULT status)
{
   auto &errors = *static_cast<Errors *>(runtime.handle);
   const bool unlocked = errors.device->mutex.try_lock();
   if (unlocked) errors.device->mutex.unlock();
   check(unlocked, "report callback occurs outside the device lock");
   ++errors.count; errors.last = status;
}
struct Fixture {
#ifdef _WIN32
   Device device{{}, {}, {}, {}};
#else
   Device device{};
#endif
   Errors errors{&device};
   Allocation allocation{0x10000, 65536, nullptr};
   HeapStorage backing{&device, &allocation, true};
   Resource buffer{&backing, 4096}, image{&backing, 4096, 16, 16, 256, DXGI_FORMAT_R8G8B8A8_UNORM};
   RuntimeList list{&device, {&errors}, D3D12DDI_COMMAND_QUEUE_FLAG_COPY, {}, 0, {}, {}};
   Fixture()
   {
      device.report_list_error = report;
      register_resource(device, buffer); register_resource(device, image);
   }
   D3D12DDIARG_RESOURCE_BARRIER_0003 transition(D3D12DDI_RESOURCE_STATES before,
                                              D3D12DDI_RESOURCE_STATES after)
   {
      D3D12DDIARG_RESOURCE_BARRIER_0003 result{};
      result.Type = D3D12DDI_RESOURCE_BARRIER_TYPE_TRANSITION;
      result.Transition = {{&buffer}, 0, before, after};
      return result;
   }
   void call(const D3D12DDIARG_RESOURCE_BARRIER_0003 *barriers, UINT count, HRESULT expected)
   {
      // Keep existing work as a canary: a barrier adds/reorders no operations.
      list.copies.emplace_back();
      const auto copies = list.copies.size(), operations = list.operations.size();
      record_barriers({&list}, count, barriers);
      check(list.status == expected && list.copies.size() == copies && list.operations.size() == operations,
            "barrier status and recorded work are exact");
      check(errors.count == (FAILED(expected) ? 1u : 0u), "exact error callback count");
      if (FAILED(expected)) {
         record_barriers({&list}, 1, nullptr);
         check(errors.count == 1 && errors.last == expected, "first failure remains sticky");
      }
   }
};
}
int main()
{
   constexpr D3D12DDI_RESOURCE_STATES copy_states[]{D3D12DDI_RESOURCE_STATE_COMMON,
      D3D12DDI_RESOURCE_STATE_COPY_SOURCE, D3D12DDI_RESOURCE_STATE_COPY_DEST};
   for (auto before : copy_states) for (auto after : copy_states) for (UINT sub : {0u, UINT32_MAX}) {
      Fixture f; auto b = f.transition(before, after); b.Transition.Subresource = sub;
      f.call(&b, 1, before == after ? E_INVALIDARG : S_OK);
   }
   for (UINT flags : {1u, 2u, 3u, 4u, 8u, 0x80000000u}) {
      Fixture f; auto b = f.transition(copy_states[1], copy_states[2]);
      b.Flags = static_cast<D3D12DDI_RESOURCE_BARRIER_FLAGS>(flags);
      f.call(&b, 1, DXGI_ERROR_UNSUPPORTED);
   }
   for (UINT state : {1u, 2u, 4u, 8u, 0x40u, 0x1000u, 0xc00u, 0x80000000u}) {
      Fixture f; auto b = f.transition(copy_states[0], static_cast<D3D12DDI_RESOURCE_STATES>(state));
      f.call(&b, 1, DXGI_ERROR_UNSUPPORTED);
   }
   for (void *handle : std::array<void *, 2>{nullptr, reinterpret_cast<void *>(uintptr_t{1})}) {
      Fixture f; auto b = f.transition(copy_states[0], copy_states[1]); b.Transition.hResource = {handle};
      f.call(&b, 1, E_INVALIDARG);
   }
   {
      Fixture f, foreign; auto b = f.transition(copy_states[0], copy_states[1]);
      b.Transition.hResource = {&foreign.buffer}; f.call(&b, 1, E_INVALIDARG);
   }
   {
      Fixture f; auto b = f.transition(copy_states[0], copy_states[1]);
      unregister_resource(f.device, f.buffer); f.call(&b, 1, E_INVALIDARG);
   }
   {
      Fixture f, foreign; auto b = f.transition(copy_states[0], copy_states[1]);
      f.backing.device = &foreign.device; f.call(&b, 1, E_INVALIDARG);
   }
   {
      Fixture f; auto b = f.transition(copy_states[0], copy_states[1]);
      f.backing.allocation = nullptr; f.call(&b, 1, E_INVALIDARG);
   }
   {
      Fixture f; auto b = f.transition(copy_states[0], copy_states[1]);
      b.Transition.Subresource = 1; f.call(&b, 1, E_INVALIDARG);
   }
   {
      Fixture f; auto b = f.transition(copy_states[0], copy_states[1]);
      f.list.closed = true; f.call(&b, 1, E_INVALIDARG);
   }
   {
      Fixture f; f.call(nullptr, 1, E_INVALIDARG);
   }
   {
      Fixture f; f.call(nullptr, 0, S_OK);
      f.list.closed = true; record_barriers({&f.list}, 0, nullptr);
      check(!f.errors.count, "zero-count barrier is an inert call");
      record_barriers({}, 1, nullptr);
   }
   {
      Fixture f; auto a = f.transition(copy_states[0], copy_states[1]); auto b = a;
      b.Transition.hResource = {reinterpret_cast<void *>(uintptr_t{1})};
      const D3D12DDIARG_RESOURCE_BARRIER_0003 array[]{a, b}; f.call(array, 2, E_INVALIDARG);
   }
   for (auto type : {D3D12DDI_RESOURCE_BARRIER_TYPE_ALIASING, D3D12DDI_RESOURCE_BARRIER_TYPE_0022_RANGED,
                    static_cast<D3D12DDI_RESOURCE_BARRIER_TYPE>(99)}) {
      Fixture f; auto b = f.transition(copy_states[0], copy_states[1]); b.Type = type;
      f.call(&b, 1, DXGI_ERROR_UNSUPPORTED);
   }
   for (auto flags : {D3D12DDI_COMMAND_QUEUE_FLAG_COPY, D3D12DDI_COMMAND_QUEUE_FLAG_COMPUTE,
                     D3D12DDI_COMMAND_QUEUE_FLAG_3D}) for (bool global : {false, true}) {
      Fixture f; f.list.flags = flags; f.allocation.uav_bytes = 4096;
      D3D12DDIARG_RESOURCE_BARRIER_0003 b{}; b.Type = D3D12DDI_RESOURCE_BARRIER_TYPE_UAV;
      b.UAV.hResource = {global ? nullptr : &f.buffer};
      f.call(&b, 1, flags == D3D12DDI_COMMAND_QUEUE_FLAG_COPY ? DXGI_ERROR_UNSUPPORTED : S_OK);
   }
   for (bool image : {false, true}) {
      Fixture f; f.list.flags = D3D12DDI_COMMAND_QUEUE_FLAG_COMPUTE;
      D3D12DDIARG_RESOURCE_BARRIER_0003 b{}; b.Type = D3D12DDI_RESOURCE_BARRIER_TYPE_UAV;
      b.UAV.hResource = {image ? &f.image : &f.buffer}; f.call(&b, 1, DXGI_ERROR_UNSUPPORTED);
   }
   {
      Fixture f; f.list.flags = D3D12DDI_COMMAND_QUEUE_FLAG_COMPUTE;
      D3D12DDIARG_RESOURCE_BARRIER_0003 b{}; b.Type = D3D12DDI_RESOURCE_BARRIER_TYPE_UAV;
      b.UAV.hResource = {reinterpret_cast<void *>(uintptr_t{1})}; f.call(&b, 1, E_INVALIDARG);
   }
   for (auto flags : {D3D12DDI_COMMAND_QUEUE_FLAG_COPY, D3D12DDI_COMMAND_QUEUE_FLAG_COMPUTE,
                     D3D12DDI_COMMAND_QUEUE_FLAG_3D}) {
      Fixture f; f.list.flags = flags;
      auto b = f.transition(D3D12DDI_RESOURCE_STATE_COPY_SOURCE, D3D12DDI_RESOURCE_STATE_RENDER_TARGET);
      b.Transition.hResource = {&f.image};
      f.call(&b, 1, flags == D3D12DDI_COMMAND_QUEUE_FLAG_3D ? S_OK : DXGI_ERROR_UNSUPPORTED);
      b = f.transition(D3D12DDI_RESOURCE_STATE_COMMON, D3D12DDI_RESOURCE_STATE_COPY_SOURCE);
      b.Transition.hResource = {&f.image};
      f.call(&b, 1, flags == D3D12DDI_COMMAND_QUEUE_FLAG_3D ? S_OK : DXGI_ERROR_UNSUPPORTED);
   }
   {
      Fixture f; f.list.flags = D3D12DDI_COMMAND_QUEUE_FLAG_COMPUTE; f.allocation.uav_bytes = 4096;
      auto b = f.transition(D3D12DDI_RESOURCE_STATE_COPY_DEST, D3D12DDI_RESOURCE_STATE_UNORDERED_ACCESS);
      f.call(&b, 1, S_OK);
   }
   {
      Fixture f; f.list.flags = static_cast<D3D12DDI_COMMAND_QUEUE_FLAGS>(0x8000);
      auto b = f.transition(copy_states[0], copy_states[1]); f.call(&b, 1, DXGI_ERROR_UNSUPPORTED);
   }
   std::printf("PASS native ResourceBarrier checks=%u; copy transitions, live handles, array atomicity and UAV gates\n", checks);
}
