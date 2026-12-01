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
static_assert(std::is_same_v<decltype(&set_compute_constant), PFND3D12DDI_SET_ROOT_32BIT_CONSTANT>);
static_assert(std::is_same_v<decltype(&set_compute_constants), PFND3D12DDI_SET_ROOT_32BIT_CONSTANTS_0003>);
static_assert(std::is_same_v<decltype(&set_compute_cbv), PFND3D12DDI_SET_ROOT_BUFFER_VIEW>);
#endif
namespace {
unsigned checks = 0, failures = 0, errors = 0;
void CALLBACK device_error(D3D10DDI_HRTDEVICE, HRESULT) { ++errors; }
void CALLBACK list_error_cb(D3D12DDI_HRTCOMMANDLIST, HRESULT) { ++errors; }
void check(bool value, const char *name)
{
   ++checks;
   if (!value) { ++failures; std::printf("FAIL %s\n", name); }
}
}

int main()
{
#ifdef _WIN32
   D3D12DDI_CORELAYER_DEVICECALLBACKS_0003 user{};
   user.pfnSetErrorCb = device_error; user.pfnSetCommandListErrorCb = list_error_cb;
   Device device({}, {}, user, {});
#else
   Device device{};
   device.report_error = device_error; device.report_list_error = list_error_cb;
#endif
   const D3D12DDI_HDEVICE handle{&device};
   auto &memory = device.allocations.emplace(0x100000, Allocation{0x100000, 65536, nullptr}).first->second;
   memory.handle = 1; memory.uav_bytes = memory.buffer_bytes = 4096;
   auto storage = std::make_shared<HeapStorage>(HeapStorage{&device, &memory, true});
   Resource resource{storage.get(), 4096, 4096, 1, 0, DXGI_FORMAT_UNKNOWN, storage};
   register_resource(device, resource);
   RuntimeRoot root{&device, true, false, RootDataKind::constants, 4};
   auto spirv = std::make_shared<std::vector<uint32_t>>(1, 0x07230203);
   RuntimePipeline pipeline{&device, &root, spirv, {}, {}};
   RuntimeList list{&device, {}, D3D12DDI_COMMAND_QUEUE_FLAG_COMPUTE, {}, 0, {}, {}};
   const D3D12DDI_HCOMMANDLIST command{&list};
   const auto bind = [&] {
      set_compute_root(command, {&root}); set_compute_pipeline(command, {&pipeline});
      set_compute_uav(command, 0, memory.address + 256);
   };
   const auto reject = [&](auto operation, const char *name) {
      const auto previous = errors;
      list.status = S_OK; operation();
      check(errors == previous + 1 && FAILED(list.status), name); list.status = S_OK;
   };
   bind();
   set_compute_constant(command, 1, 7, 0);
   reject([&] { record_dispatch(command, 1, 1, 1); }, "partial root constants cannot dispatch");
   const UINT remaining[]{0x12345678, 0x87654321, 9};
   set_compute_constants(command, 1, 3, remaining, 1);
   record_dispatch(command, 1, 1, 1);
   const auto *recorded = list.operations.empty() ? nullptr : std::get_if<RecordedDispatch>(&list.operations.back());
   check(recorded && recorded->root_data.constant_count == 4 && !recorded->input &&
         recorded->root_data.constants[0] == 7 && recorded->root_data.constants[1] == remaining[0] &&
         recorded->root_data.constants[3] == 9, "partial single and multiple updates compose exact root words");
   set_compute_constant(command, 1, 0xaabbccdd, 1);
   check(recorded && recorded->root_data.constants[1] == remaining[0], "Dispatch snapshot excludes later root updates");
   const auto constants_before = list.compute_constants;
   const auto valid_before = list.compute_constants_valid;
   reject([&] { set_compute_constants(command, 1, 2, remaining, 3); }, "root constant destination range");
   reject([&] { set_compute_constant(command, 1, 0, UINT32_MAX); }, "root constant offset overflow");
   reject([&] { set_compute_constants(command, 1, 1, nullptr, 0); }, "nonempty null source rejected");
   reject([&] { set_compute_constant(command, 0, 0, 0); }, "root constant parameter type");
   check(constants_before == list.compute_constants && valid_before == list.compute_constants_valid,
         "rejected root writes are atomic");
   const auto previous_errors = errors;
   set_compute_constants(command, 1, 0, nullptr, 4);
   check(errors == previous_errors && valid_before == list.compute_constants_valid, "empty constant update is no-op");
   clear_root_arguments(command);
   check(!list.compute_constants_valid && !list.compute_input && !list.compute_input_table,
         "clear root arguments resets all root data");
   bind();
   check(!list.compute_constants_valid, "root signature switch clears constant initialization");
   list.closed = true;
   const auto closed_root = list.compute_root;
   const auto closed_pipeline = list.pipeline;
   const auto closed_output = list.compute_output;
   const auto closed_errors = errors;
   set_compute_root(command, {&root});
   set_compute_pipeline(command, {&pipeline});
   set_compute_uav(command, 0, memory.address + 256);
   check(errors == closed_errors + 1 && FAILED(list.status) && list.compute_root == closed_root &&
         list.pipeline == closed_pipeline && list.compute_output == closed_output,
         "closed list rejects root, pipeline, and UAV writes");
   list.status = S_OK;
   reject([&] { set_compute_constant(command, 1, 0, 0); }, "closed list rejects root writes");
   list.closed = false;

   root.data_kind = RootDataKind::cbv; root.constant_count = 0;
   bind();
   set_compute_cbv(command, 1, memory.address + 512);
   record_dispatch(command, 1, 1, 1);
   const auto *cbv = std::get_if<RecordedDispatch>(&list.operations.back());
   check(cbv && cbv->input == &memory && cbv->root_data.address == memory.address + 512 &&
         cbv->root_data.bytes == 4096 - 512, "direct CBV records actual resource remainder and read allocation");
   reject([&] { set_compute_cbv(command, 1, memory.address + 1); }, "CBV root address alignment");
   reject([&] { set_compute_cbv(command, 0, memory.address); }, "CBV root parameter type");
   set_compute_cbv(command, 1, memory.address + 4096);
   reject([&] { record_dispatch(command, 1, 1, 1); }, "CBV root cannot cross logical resource");

   D3D12DDIARG_CREATE_DESCRIPTOR_HEAP_0001 heap_desc{
      D3D12DDI_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV, 2,
      D3D12DDI_DESCRIPTOR_HEAP_FLAG_CPU_VISIBLE | D3D12DDI_DESCRIPTOR_HEAP_FLAG_SHADER_VISIBLE, 1};
   alignas(BufferDescriptorHeap) unsigned char heap_slot[sizeof(BufferDescriptorHeap)];
   D3D12DDI_HDESCRIPTORHEAP heap{heap_slot};
   check(create_descriptor_heap(handle, &heap_desc, heap) == S_OK, "CBV descriptor table heap");
   const auto cpu = cpu_descriptor_start(handle, heap);
   const auto gpu = gpu_descriptor_start(handle, heap);
   D3D12DDI_CONSTANT_BUFFER_VIEW_DESC view{memory.address + 768, 256, 0};
   create_cbv(handle, &view, cpu);
   root.data_kind = RootDataKind::cbv_table; bind();
   set_descriptor_heaps(command, 1, &heap); set_compute_table(command, 1, gpu);
   record_dispatch(command, 1, 1, 1);
   const auto *table = std::get_if<RecordedDispatch>(&list.operations.back());
   check(table && table->input == &memory && table->root_data.address == view.BufferLocation &&
         table->root_data.bytes == 256, "CBV table records bounded descriptor and read allocation");
   clear_root_arguments(command);
   reject([&] { record_dispatch(command, 1, 1, 1); }, "clear invalidates CBV table and UAV output");
   bind(); set_descriptor_heaps(command, 1, &heap); set_compute_table(command, 1, gpu);
   destroy_descriptor_heap(handle, heap);
   reject([&] { record_dispatch(command, 1, 1, 1); }, "destroyed CBV table heap rejected");

   D3D12DDI_ROOT_PARAMETER parameters[2]{};
   parameters[0].ParameterType = D3D12DDI_ROOT_PARAMETER_TYPE_UAV;
   parameters[1].ParameterType = D3D12DDI_ROOT_PARAMETER_TYPE_32BIT_CONSTANTS;
   parameters[1].Constants.Num32BitValues = 16;
   D3D12DDI_ROOT_SIGNATURE signature{2, parameters, 0, nullptr, D3D12DDI_ROOT_SIGNATURE_FLAG_NONE};
   const D3D12DDIARG_CREATE_ROOT_SIGNATURE_0001 root_desc{&signature, 1};
   check(valid_compute_root(&root_desc), "two parameter root admits 16 constants at b0");
   parameters[1].Constants.Num32BitValues = 17;
   check(!valid_compute_root(&root_desc), "root DWORD budget guard");
   parameters[1].Constants.Num32BitValues = 4; parameters[1].Constants.ShaderRegister = 1;
   check(!valid_compute_root(&root_desc), "b1 remains unsupported");
   parameters[1].Constants.ShaderRegister = 0; parameters[1].ParameterType = D3D12DDI_ROOT_PARAMETER_TYPE_CBV;
   parameters[1].Descriptor = {};
   check(valid_compute_root(&root_desc), "direct b0 CBV root admission");
   signature.NumParameters = 1;
   check(valid_compute_root(&root_desc), "legacy u0 root admission preserved");
   std::printf("Root data WDK contract checks=%u failures=%u expected_errors=%u\n", checks, failures, errors);
   return failures ? 1 : 0;
}
