/* SPDX-License-Identifier: MIT */
#include "runtime-rtv-descriptors.h"
#include <cstdio>
#include <type_traits>

using namespace droidvm::adreno;

static_assert(std::is_same_v<decltype(&copy_rtv_descriptors), PFND3D12DDI_COPY_DESCRIPTORS_0003>);
static_assert(std::is_same_v<decltype(&copy_rtv_descriptors_simple), PFND3D12DDI_COPY_DESCRIPTORS_SIMPLE_0003>);

namespace {
unsigned errors = 0;
HRESULT last_error = S_OK;
void CALLBACK error(D3D10DDI_HRTDEVICE, HRESULT status) { ++errors; last_error = status; }

struct Slot {
   alignas(RenderTargetHeap) unsigned char bytes[sizeof(RenderTargetHeap)];
   D3D12DDI_HDESCRIPTORHEAP handle() { return {bytes}; }
};
}

int main()
{
   D3D12DDI_CORELAYER_DEVICECALLBACKS_0003 callbacks{};
   callbacks.pfnSetErrorCb = error;
   Device device({}, {}, callbacks, {}), foreign({}, {}, callbacks, {});
   const D3D12DDI_HDEVICE handle{&device}, foreign_handle{&foreign};
   D3D12DDIARG_CREATE_DESCRIPTOR_HEAP_0001 desc{
      D3D12DDI_DESCRIPTOR_HEAP_TYPE_RTV, 8, D3D12DDI_DESCRIPTOR_HEAP_FLAG_CPU_VISIBLE, 1};
   Slot first, second, other;
   unsigned checks = 0, failures = 0;
   const auto check = [&](bool value, const char *name) {
      ++checks;
      if (!value) { ++failures; std::printf("FAIL %s\n", name); }
   };
   check(create_rtv_heap(handle, &desc, first.handle()) == S_OK &&
         create_rtv_heap(handle, &desc, second.handle()) == S_OK &&
         create_rtv_heap(foreign_handle, &desc, other.handle()) == S_OK, "heap creation");
   const auto a = rtv_start(handle, first.handle()), b = rtv_start(handle, second.handle());
   const auto c = rtv_start(foreign_handle, other.handle());
   const auto at = [](D3D12DDI_CPU_DESCRIPTOR_HANDLE start, UINT i) {
      return D3D12DDI_CPU_DESCRIPTOR_HANDLE{start.ptr + i * sizeof(RenderTargetView)};
   };
   const auto read = [&](D3D12DDI_CPU_DESCRIPTOR_HANDLE start, Resource *expected) {
      RenderTargetView value{};
      return read_rtv(device, start, value) && value.resource == expected;
   };
   Allocation allocation{};
   Heap heap{&device, &allocation, false};
   Resource resources[] = {{&heap, 256, 8, 1, 256, DXGI_FORMAT_R8G8B8A8_UNORM},
                           {&heap, 256, 8, 1, 256, DXGI_FORMAT_B8G8R8A8_UNORM}};
   const auto create = [&](UINT index, Resource *resource) {
      D3D12DDIARG_CREATE_RENDER_TARGET_VIEW_0002 view{};
      view.hDrvResource = {resource};
      view.ResourceDimension = D3D12DDI_RD_TEXTURE2D;
      view.Format = resource->format;
      view.Tex2D.ArraySize = 1;
      create_rtv(handle, &view, at(a, index));
   };
   create(0, &resources[0]); create(1, &resources[1]); create(3, &resources[0]);
   copy_rtv_descriptors_simple(handle, 3, b, a, D3D12DDI_DESCRIPTOR_HEAP_TYPE_RTV);
   check(!errors && read(b, &resources[0]) && read(at(b, 1), &resources[1]) && read(at(b, 2), nullptr),
         "simple copy RGBA BGRA and null");
   create_rtv(handle, nullptr, a);
   check(read(a, nullptr) && read(b, &resources[0]), "copy independent of source overwrite");
   const D3D12DDI_CPU_DESCRIPTOR_HANDLE src[]{at(a, 1), at(a, 3)}, dst[]{at(b, 4), at(b, 7)};
   const UINT src_sizes[]{1, 2}, dst_sizes[]{2, 1};
   copy_rtv_descriptors(handle, 2, dst, dst_sizes, 2, src, src_sizes, D3D12DDI_DESCRIPTOR_HEAP_TYPE_RTV);
   check(!errors && read(at(b, 4), &resources[1]) && read(at(b, 5), &resources[0]) && read(at(b, 7), nullptr),
         "scatter gather with uneven explicit ranges");
   const D3D12DDI_CPU_DESCRIPTOR_HANDLE implicit_src[]{at(b, 4), at(b, 5)};
   const D3D12DDI_CPU_DESCRIPTOR_HANDLE implicit_dst[]{a, at(a, 7)};
   copy_rtv_descriptors(handle, 2, implicit_dst, nullptr, 2, implicit_src, nullptr,
                        D3D12DDI_DESCRIPTOR_HEAP_TYPE_RTV);
   check(!errors && read(a, &resources[1]) && read(at(a, 7), &resources[0]), "implicit one-element sizes");
   const auto reject = [&](auto operation, const char *name) {
      const auto before = errors;
      RenderTargetView saved[8]{};
      bool snapshots = true;
      for (UINT i = 0; i < 8; ++i)
         snapshots = read_rtv(device, at(b, i), saved[i]) && snapshots;
      operation();
      bool unchanged = snapshots;
      for (UINT i = 0; i < 8; ++i)
         unchanged = read(at(b, i), saved[i].resource) && unchanged;
      const bool rejected = errors == before + 1 && last_error == E_INVALIDARG;
      if (!rejected || !unchanged)
         std::printf("Reject detail errors_before=%u errors_after=%u status=0x%08lx unchanged=%u\n",
                     before, errors, static_cast<unsigned long>(last_error), unchanged);
      check(rejected && unchanged, name);
   };
   reject([&] { copy_rtv_descriptors_simple(handle, 1, b, c, D3D12DDI_DESCRIPTOR_HEAP_TYPE_RTV); },
          "foreign source rejected");
   reject([&] { copy_rtv_descriptors_simple(handle, 1, c, a, D3D12DDI_DESCRIPTOR_HEAP_TYPE_RTV); },
          "foreign destination rejected");
   reject([&] { copy_rtv_descriptors_simple(handle, 2, b, at(a, 7), D3D12DDI_DESCRIPTOR_HEAP_TYPE_RTV); },
          "source overrun rejected");
   reject([&] { copy_rtv_descriptors_simple(handle, 2, at(b, 7), a, D3D12DDI_DESCRIPTOR_HEAP_TYPE_RTV); },
          "destination overrun rejected");
   reject([&] { copy_rtv_descriptors_simple(handle, 1, b, {a.ptr + 1}, D3D12DDI_DESCRIPTOR_HEAP_TYPE_RTV); },
          "misaligned source rejected");
   reject([&] { copy_rtv_descriptors_simple(handle, 1, b, {SIZE_MAX}, D3D12DDI_DESCRIPTOR_HEAP_TYPE_RTV); },
          "overflowing handle rejected");
   reject([&] { copy_rtv_descriptors_simple(handle, 1, b, a, D3D12DDI_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV); },
          "unsupported heap rejected");
   const UINT two = 2;
   reject([&] { copy_rtv_descriptors(handle, 1, &b, nullptr, 1, &a, &two, D3D12DDI_DESCRIPTOR_HEAP_TYPE_RTV); },
          "unequal totals rejected");
   // A one-past address can equal another live heap's first descriptor. Raw
   // CPU handles have no source-heap provenance. A two-element range starting
   // at the final valid slot is guaranteed to overrun the containing heap.
   const UINT three = 3;
   const UINT late_sizes[]{1, 2};
   const D3D12DDI_CPU_DESCRIPTOR_HANDLE late_invalid[]{at(a, 1), at(a, 7)};
   reject([&] { copy_rtv_descriptors(handle, 1, &b, &three, 2, late_invalid, late_sizes,
                                    D3D12DDI_DESCRIPTOR_HEAP_TYPE_RTV); },
          "invalid later source leaves first destination unchanged");
   const D3D12DDI_CPU_DESCRIPTOR_HANDLE late_destination[]{b, at(b, 7)};
   reject([&] { copy_rtv_descriptors(handle, 2, late_destination, late_sizes, 1, &a, &three,
                                    D3D12DDI_DESCRIPTOR_HEAP_TYPE_RTV); },
          "invalid later destination leaves first destination unchanged");
   reject([&] { copy_rtv_descriptors(handle, 1, nullptr, nullptr, 1, &a, nullptr,
                                    D3D12DDI_DESCRIPTOR_HEAP_TYPE_RTV); },
          "null range array rejected");
   const auto before = errors;
   copy_rtv_descriptors_simple(handle, 0, {}, {}, D3D12DDI_DESCRIPTOR_HEAP_TYPE_RTV);
   copy_rtv_descriptors(handle, 0, nullptr, nullptr, 0, nullptr, nullptr, D3D12DDI_DESCRIPTOR_HEAP_TYPE_RTV);
   check(errors == before, "empty copies accepted");
   check(!rtv_start(handle, other.handle()).ptr, "foreign heap start rejected");
   check(create_rtv_heap(handle, &desc, first.handle()) == E_INVALIDARG, "duplicate heap create rejected");
   destroy_rtv_heap(handle, first.handle());
   reject([&] { copy_rtv_descriptors_simple(handle, 1, b, a, D3D12DDI_DESCRIPTOR_HEAP_TYPE_RTV); },
          "destroyed heap source rejected");
   destroy_rtv_heap(handle, second.handle());
   destroy_rtv_heap(foreign_handle, other.handle());
   check(!device.render_target_heaps && !foreign.render_target_heaps, "registry cleanup");
   std::printf("RTV descriptor WDK contract checks=%u failures=%u expected_errors=%u\n", checks, failures, errors);
   return failures ? 1 : 0;
}
