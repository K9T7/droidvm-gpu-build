/* SPDX-License-Identifier: MIT */
#ifdef _WIN32
#include "runtime-operations.h"
#else
#include "host-buffer-descriptors.inc"
#endif
#include <cstdio>
#include <type_traits>

using namespace droidvm::adreno;
#ifdef _WIN32
static_assert(std::is_same_v<decltype(&create_cbv), PFND3D12DDI_CREATE_CONSTANT_BUFFER_VIEW>);
static_assert(std::is_same_v<decltype(&create_buffer_uav), PFND3D12DDI_CREATE_UNORDERED_ACCESS_VIEW_0002>);
static_assert(std::is_same_v<decltype(&set_descriptor_heaps), PFND3D12DDI_SET_DESCRIPTOR_HEAPS_0003>);
static_assert(std::is_same_v<decltype(&set_compute_table), PFND3D12DDI_SET_ROOT_DESCRIPTOR_TABLE>);
#endif

namespace {
unsigned errors = 0, list_errors = 0, checks = 0, failures = 0;
HRESULT last_error = S_OK;
void CALLBACK error(D3D10DDI_HRTDEVICE, HRESULT status) { ++errors; last_error = status; }
void CALLBACK list_error_cb(D3D12DDI_HRTCOMMANDLIST, HRESULT) { ++list_errors; }
void check(bool value, const char *name)
{
   ++checks;
   if (!value) { ++failures; std::printf("FAIL %s\n", name); }
}
template<typename T> struct Slot {
   alignas(T) unsigned char bytes[sizeof(T)];
   D3D12DDI_HDESCRIPTORHEAP handle() { return {bytes}; }
};
bool same(const BufferDescriptor &a, const BufferDescriptor &b)
{
   return a.kind == b.kind && a.address == b.address && a.bytes == b.bytes &&
      a.allocation == b.allocation && a.stride == b.stride && a.format == b.format &&
      !a.storage.owner_before(b.storage) && !b.storage.owner_before(a.storage);
}
}

int main()
{
#ifdef _WIN32
   D3D12DDI_CORELAYER_DEVICECALLBACKS_0003 callbacks{};
   callbacks.pfnSetErrorCb = error;
   callbacks.pfnSetCommandListErrorCb = list_error_cb;
   Device device({}, {}, callbacks, {}), foreign({}, {}, callbacks, {});
#else
   Device device{}, foreign{};
   device.report_error = foreign.report_error = error;
   device.report_list_error = foreign.report_list_error = list_error_cb;
#endif
   const D3D12DDI_HDEVICE handle{&device}, other{&foreign};
   auto &allocation = device.allocations.emplace(0x100000, Allocation{0x100000, 65536, nullptr}).first->second;
   allocation.handle = 7; allocation.uav_bytes = 4096; allocation.buffer_bytes = 4096;
   auto storage = std::make_shared<HeapStorage>(HeapStorage{&device, &allocation, true});
   Resource resource{storage.get(), 4096, 4096, 1, 0, DXGI_FORMAT_UNKNOWN, storage};
   register_resource(device, resource);

   D3D12DDIARG_CREATE_DESCRIPTOR_HEAP_0001 desc{
      D3D12DDI_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV, 8, D3D12DDI_DESCRIPTOR_HEAP_FLAG_CPU_VISIBLE, 1};
   Slot<BufferDescriptorHeap> cpu_slot, gpu_slot, foreign_slot;
   Slot<RenderTargetHeap> rtv_slot;
   check(descriptor_heap_size(handle, &desc) == sizeof(BufferDescriptorHeap) &&
         create_descriptor_heap(handle, &desc, cpu_slot.handle()) == S_OK &&
         create_descriptor_heap(other, &desc, foreign_slot.handle()) == S_OK, "owned CPU heaps");
   desc.Flags |= D3D12DDI_DESCRIPTOR_HEAP_FLAG_SHADER_VISIBLE;
   check(create_descriptor_heap(handle, &desc, gpu_slot.handle()) == S_OK, "shader visible heap");
   auto rtv_desc = desc;
   rtv_desc.Type = D3D12DDI_DESCRIPTOR_HEAP_TYPE_RTV;
   rtv_desc.Flags = D3D12DDI_DESCRIPTOR_HEAP_FLAG_CPU_VISIBLE;
   check(create_descriptor_heap(handle, &rtv_desc, rtv_slot.handle()) == S_OK, "RTV delegation");
   const auto cpu = cpu_descriptor_start(handle, cpu_slot.handle());
   const auto gpu_cpu = cpu_descriptor_start(handle, gpu_slot.handle());
   const auto foreign_cpu = cpu_descriptor_start(other, foreign_slot.handle());
   const auto rtv = cpu_descriptor_start(handle, rtv_slot.handle());
   const auto gpu = gpu_descriptor_start(handle, gpu_slot.handle());
   const UINT stride = descriptor_stride(handle, desc.Type);
   const auto at = [stride](auto base, UINT index) {
      return D3D12DDI_CPU_DESCRIPTOR_HANDLE{base.ptr + uint64_t(index) * stride};
   };
   const auto get = [&](D3D12DDI_CPU_DESCRIPTOR_HANDLE start) {
      const auto *view = buffer_descriptor_range(device, start, 1);
      return view ? *view : BufferDescriptor{};
   };
   check(stride == sizeof(BufferDescriptor) && gpu.ptr && gpu.ptr != gpu_cpu.ptr &&
         !gpu_descriptor_start(handle, cpu_slot.handle()).ptr && !gpu_descriptor_start(other, gpu_slot.handle()).ptr,
         "separate typed CPU GPU and foreign handle domains");
   D3D12DDI_CONSTANT_BUFFER_VIEW_DESC cbv{allocation.address + 256, 256, 0};
   create_cbv(handle, &cbv, cpu);
   check(!errors && get(cpu).kind == BufferDescriptorKind::cbv && get(cpu).address == cbv.BufferLocation &&
         get(cpu).bytes == 256, "CBV stores exact bounded range");
   D3D12DDIARG_CREATE_UNORDERED_ACCESS_VIEW_0002 uav{};
   uav.hDrvResource = {&resource}; uav.ResourceDimension = D3D12DDI_RD_BUFFER;
   uav.Buffer.FirstElement = 64; uav.Buffer.NumElements = 6; uav.Buffer.StructureByteStride = 4;
   create_buffer_uav(handle, &uav, at(cpu, 1));
   check(!errors && get(at(cpu, 1)).kind == BufferDescriptorKind::uav &&
         get(at(cpu, 1)).address == allocation.address + 256 && get(at(cpu, 1)).bytes == 24 &&
         get(at(cpu, 1)).stride == 4, "structured UAV stores actual six-element bounds");
   copy_descriptors_simple(handle, 2, gpu_cpu, cpu, desc.Type);
   check(!errors && same(get(gpu_cpu), get(cpu)) && same(get(at(gpu_cpu, 1)), get(at(cpu, 1))),
         "CBV and UAV copy into shader heap");
   const D3D12DDI_CPU_DESCRIPTOR_HANDLE sources[]{at(cpu, 1), cpu}, targets[]{at(gpu_cpu, 4), at(gpu_cpu, 7)};
   const UINT source_sizes[]{1, 2}, target_sizes[]{2, 1};
   copy_descriptors(handle, 2, targets, target_sizes, 2, sources, source_sizes, desc.Type);
   check(!errors && same(get(at(gpu_cpu, 4)), get(at(cpu, 1))) &&
         same(get(at(gpu_cpu, 5)), get(cpu)) && same(get(at(gpu_cpu, 7)), get(at(cpu, 1))),
         "mixed scatter gather preserves payload types");
   const auto copied = get(at(gpu_cpu, 1));
   create_cbv(handle, nullptr, cpu);
   check(get(cpu).kind == BufferDescriptorKind::cbv && !get(cpu).address &&
         same(get(at(gpu_cpu, 1)), copied), "typed null and independent copy");
   const auto reject = [&](auto operation, const char *name) {
      BufferDescriptor before[8], after[8];
      for (UINT i = 0; i < 8; ++i) { before[i] = get(at(cpu, i)); after[i] = get(at(gpu_cpu, i)); }
      const UINT previous = errors;
      operation();
      bool unchanged = true;
      for (UINT i = 0; i < 8; ++i)
         unchanged = same(before[i], get(at(cpu, i))) && same(after[i], get(at(gpu_cpu, i))) && unchanged;
      check(errors == previous + 1 && last_error == E_INVALIDARG && unchanged, name);
   };
   reject([&] { create_cbv(handle, &cbv, rtv); }, "CBV cannot write RTV heap");
   reject([&] { create_cbv(handle, &cbv, foreign_cpu); }, "foreign CPU destination rejected");
   reject([&] { create_cbv(handle, &cbv, {gpu.ptr}); }, "GPU token is not CPU handle");
   reject([&] { create_cbv(handle, &cbv, {cpu.ptr + 1}); }, "misaligned CPU handle rejected");
   reject([&] { auto bad = cbv; ++bad.BufferLocation; create_cbv(handle, &bad, cpu); }, "CBV alignment");
   reject([&] { auto bad = cbv; bad.SizeInBytes = 257; create_cbv(handle, &bad, cpu); }, "CBV size alignment");
   reject([&] { auto bad = cbv; bad.BufferLocation = allocation.address + 4096; create_cbv(handle, &bad, cpu); },
          "CBV cannot read heap rounding beyond resource");
   reject([&] { auto bad = uav; bad.hDrvResource = {reinterpret_cast<void *>(uintptr_t(1))};
               create_buffer_uav(handle, &bad, cpu); }, "unknown resource handle not dereferenced");
   reject([&] { auto bad = uav; bad.Buffer.FirstElement = UINT64_MAX; create_buffer_uav(handle, &bad, cpu); },
          "UAV overflow rejected");
   reject([&] { auto bad = uav; bad.Buffer.FirstElement = 1023; bad.Buffer.NumElements = 2;
               create_buffer_uav(handle, &bad, cpu); }, "UAV logical range overrun");
   reject([&] { auto bad = uav; bad.Buffer.CounterOffsetInBytes = 4; create_buffer_uav(handle, &bad, cpu); },
          "counter UAV rejected");
   reject([&] { auto bad = uav; bad.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
               create_buffer_uav(handle, &bad, cpu); }, "unimplemented typed format rejected");
   reject([&] { copy_descriptors_simple(handle, 1, gpu_cpu, foreign_cpu, desc.Type); }, "foreign copy source");
   reject([&] { copy_descriptors_simple(handle, 1, cpu, gpu_cpu, desc.Type); }, "shader-visible copy source rejected");
   reject([&] { copy_descriptors_simple(handle, 1, gpu_cpu, rtv, desc.Type); }, "copy source heap type");
   const D3D12DDI_CPU_DESCRIPTOR_HANDLE invalid_sources[]{cpu, at(cpu, 7)};
   const UINT later_sizes[]{1, 2}, three = 3;
   reject([&] { copy_descriptors(handle, 1, &gpu_cpu, &three, 2, invalid_sources, later_sizes, desc.Type); },
          "invalid later range has atomic failure");
   auto raw = uav; raw.Format = DXGI_FORMAT_R32_TYPELESS; raw.Buffer.StructureByteStride = 0;
   raw.Buffer.Flags = D3D12DDI_BUFFER_UAV_FLAG_RAW;
   create_buffer_uav(handle, &raw, at(cpu, 2));
   auto typed = raw; typed.Format = DXGI_FORMAT_R32_UINT; typed.Buffer.Flags = D3D12DDI_BUFFER_UAV_FLAG_NONE;
   create_buffer_uav(handle, &typed, at(cpu, 3));
   check(get(at(cpu, 2)).format == DXGI_FORMAT_R32_TYPELESS && get(at(cpu, 3)).format == DXGI_FORMAT_R32_UINT,
         "raw and R32_UINT payloads");

   auto &alias_allocation = device.allocations.emplace(0x200000, Allocation{0x200000, 65536, nullptr}).first->second;
   alias_allocation.handle = 8;
   auto alias_storage = std::make_shared<HeapStorage>(HeapStorage{&device, &alias_allocation, true});
   Resource alias{alias_storage.get(), 512, 512, 1, 0, DXGI_FORMAT_UNKNOWN, alias_storage, 1024, true};
   register_resource(device, alias);
   D3D12DDI_CONSTANT_BUFFER_VIEW_DESC alias_cbv{0x200000 + 1024 + 256, 256, 0};
   create_cbv(handle, &alias_cbv, at(cpu, 6));
   check(get(at(cpu, 6)).address == alias_cbv.BufferLocation && get(at(cpu, 6)).bytes == 256,
         "CBV alias applies composed offset and logical span");
   reject([&] { auto bad = alias_cbv; bad.BufferLocation += 256;
               create_cbv(handle, &bad, at(cpu, 6)); }, "CBV alias excludes backing remainder");
   unregister_resource(device, alias);
   alias.storage.reset(); alias_storage.reset();
   check(get(at(cpu, 6)).storage.expired(), "alias descriptor expires with last backing owner");

   D3D12DDI_DESCRIPTOR_RANGE range{D3D12DDI_DESCRIPTOR_RANGE_TYPE_UAV, 1, 0, 0, 0};
   D3D12DDI_ROOT_PARAMETER parameter{};
   parameter.ParameterType = D3D12DDI_ROOT_PARAMETER_TYPE_DESCRIPTOR_TABLE;
   parameter.DescriptorTable = {1, &range};
   D3D12DDI_ROOT_SIGNATURE signature{1, &parameter, 0, nullptr, D3D12DDI_ROOT_SIGNATURE_FLAG_NONE};
   const D3D12DDIARG_CREATE_ROOT_SIGNATURE_0001 root_desc{&signature, 1};
   alignas(RuntimeRoot) unsigned char root_slot[sizeof(RuntimeRoot)];
   const D3D12DDI_HROOTSIGNATURE root_handle{root_slot};
   check(valid_compute_root(&root_desc) && create_compute_root(handle, &root_desc, root_handle) == S_OK,
         "single u0 descriptor table root");
   const auto *root = reinterpret_cast<RuntimeRoot *>(root_slot);
   auto spirv = std::make_shared<std::vector<uint32_t>>(1, 0x07230203);
   RuntimePipeline pipeline{&device, root, spirv, {}, {}};
   RuntimeList list{&device, {}, D3D12DDI_COMMAND_QUEUE_FLAG_COMPUTE, {}, 0, {}, {}};
   const D3D12DDI_HCOMMANDLIST list_handle{&list};
   set_compute_root(list_handle, root_handle);
   set_compute_pipeline(list_handle, {&pipeline});
   auto shader_heap = gpu_slot.handle();
   set_descriptor_heaps(list_handle, 1, &shader_heap);
   const D3D12DDI_GPU_DESCRIPTOR_HANDLE table{gpu.ptr + stride};
   set_compute_table(list_handle, 0, table);
   record_dispatch(list_handle, 2, 3, 2);
   const auto *dispatch = list.operations.empty() ? nullptr : std::get_if<RecordedDispatch>(&list.operations.back());
   check(!list_errors && dispatch && dispatch->address == allocation.address + 256 && dispatch->bytes == 24,
         "native dispatch snapshots descriptor bounds rather than buffer remainder");
   RuntimeRoot direct_root{&device, true, false};
   RuntimePipeline direct_pipeline{&device, &direct_root, spirv, {}, {}};
   set_compute_root(list_handle, {&direct_root});
   set_compute_pipeline(list_handle, {&direct_pipeline});
   set_compute_uav(list_handle, 0, allocation.address + 256);
   record_dispatch(list_handle, 2, 3, 2);
   const auto *direct_dispatch = std::get_if<RecordedDispatch>(&list.operations.back());
   check(!list_errors && direct_dispatch && direct_dispatch->bytes == 4096 - 256 &&
         direct_dispatch->address == allocation.address + 256, "direct root UAV baseline keeps resource bounds");
   for (auto flags : {D3D12DDI_COMMAND_QUEUE_FLAG_COMPUTE, D3D12DDI_COMMAND_QUEUE_FLAG_3D,
                     D3D12DDI_COMMAND_QUEUE_FLAG_COPY, static_cast<D3D12DDI_COMMAND_QUEUE_FLAGS>(3)}) {
      for (bool use_table : {false, true}) {
         RuntimeList candidate{&device, {}, flags, {}, 0, {}, {}};
         const D3D12DDI_HCOMMANDLIST command{&candidate};
         set_compute_root(command, use_table ? root_handle : D3D12DDI_HROOTSIGNATURE{&direct_root});
         set_compute_pipeline(command, {use_table ? &pipeline : &direct_pipeline});
         if (use_table) {
            set_descriptor_heaps(command, 1, &shader_heap);
            set_compute_table(command, 0, table);
         } else {
            set_compute_uav(command, 0, allocation.address + 256);
         }
         const auto previous = list_errors;
         record_dispatch(command, 2, 3, 2);
         const bool supported = flags == D3D12DDI_COMMAND_QUEUE_FLAG_COMPUTE ||
                                flags == D3D12DDI_COMMAND_QUEUE_FLAG_3D;
         const auto *entry = candidate.operations.empty() ? nullptr :
            std::get_if<RecordedDispatch>(&candidate.operations.back());
         check(supported ? candidate.status == S_OK && list_errors == previous && entry &&
                           entry->address == allocation.address + 256 &&
                           entry->bytes == (use_table ? 24 : 4096 - 256) :
                           candidate.status == E_INVALIDARG && list_errors == previous + 1 &&
                           candidate.operations.empty(),
               "compute and direct dispatch preserve bounds; copy and unknown queues reject atomically");
      }
   }
   set_compute_root(list_handle, root_handle);
   set_compute_pipeline(list_handle, {&pipeline});
   check(!list.compute_table && !list.compute_output, "root signature switch invalidates both arguments");
   set_compute_table(list_handle, 0, table);
   clear_root_arguments(list_handle);
   check(!list.compute_table && !list.compute_output, "clear root arguments invalidates table");
   const auto bad_list = [&](auto operation, const char *name) {
      const auto previous = list_errors;
      list.status = S_OK; list.closed = false;
      operation();
      check(list_errors == previous + 1 && FAILED(list.status), name);
      list.status = S_OK;
   };
   bad_list([&] { set_compute_table(list_handle, 0, {gpu_cpu.ptr}); }, "CPU handle cannot bind GPU table");
   bad_list([&] { set_compute_table(list_handle, 1, table); }, "wrong root parameter rejected");
   auto cpu_heap = cpu_slot.handle();
   bad_list([&] { set_descriptor_heaps(list_handle, 1, &cpu_heap); }, "CPU-only bound heap rejected");
   auto foreign_heap = foreign_slot.handle();
   bad_list([&] { set_descriptor_heaps(list_handle, 1, &foreign_heap); }, "foreign bound heap rejected");
   set_compute_table(list_handle, 0, {gpu.ptr});
   bad_list([&] { record_dispatch(list_handle, 1, 1, 1); }, "CBV cannot execute as UAV");
   set_compute_table(list_handle, 0, table);
   unregister_resource(device, resource);
   resource.storage.reset(); storage.reset();
   check(copied.storage.expired(), "descriptor payload does not pin destroyed backing");
   bad_list([&] { record_dispatch(list_handle, 1, 1, 1); }, "destroyed backing cannot dispatch");
   destroy_descriptor_heap(handle, gpu_slot.handle());
   bad_list([&] { set_compute_table(list_handle, 0, table); }, "destroyed heap GPU token rejected");
   check(create_descriptor_heap(handle, &desc, gpu_slot.handle()) == S_OK &&
         gpu_descriptor_start(handle, gpu_slot.handle()).ptr != gpu.ptr,
         "recreated heap gets fresh GPU token");
   bad_list([&] { set_compute_table(list_handle, 0, table); }, "old token cannot alias recreated heap");
   destroy_descriptor_heap(handle, gpu_slot.handle());
   destroy_descriptor_heap(handle, cpu_slot.handle());
   destroy_descriptor_heap(other, foreign_slot.handle());
   destroy_descriptor_heap(handle, rtv_slot.handle());
   check(!device.buffer_descriptor_heaps && !device.render_target_heaps && !foreign.buffer_descriptor_heaps,
         "descriptor heap registry cleanup");
   std::printf("Buffer descriptor WDK contract checks=%u failures=%u expected_device_errors=%u expected_list_errors=%u\n",
               checks, failures, errors, list_errors);
   return failures ? 1 : 0;
}
