#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
"""Execute exact descriptor/root recorder bodies with a Linux platform model."""
from pathlib import Path
import argparse
import hashlib
import json
import os
import re
import subprocess

here = Path(__file__).resolve().parent
parser = argparse.ArgumentParser(description=__doc__)
parser.add_argument("--wdk-header", type=Path, required=True)
parser.add_argument("--output", type=Path, required=True)
parser.add_argument("--compiler", default="clang++")
parser.add_argument("--root-data", action="store_true")
args = parser.parse_args()
out = args.output.resolve()
out.mkdir(parents=True, exist_ok=False)
header = args.wdk_header.read_text()

def declaration(kind, name):
    match = re.search(r"typedef " + kind + r" " + name + r"\s*\{.*?\}\s*" + name + r";", header, re.S)
    if not match:
        raise ValueError("WDK declaration missing: " + name)
    return match.group() + "\n"

def function(source, name):
    match = re.search(r"^[^\n]*\b" + name + r"\([^;]+?\)\s*\n\{", source, re.M)
    if not match:
        raise ValueError("source function missing: " + name)
    brace = source.index("{", match.start())
    depth, end = 1, brace + 1
    while depth:
        depth += (source[end] == "{") - (source[end] == "}")
        end += 1
    return source[match.start():end] + "\n"

def without_includes(source):
    return "\n".join(line for line in source.splitlines()
                     if not line.startswith("#include") and not line.startswith("#pragma")) + "\n"

model = r'''
#include <algorithm>
#include <array>
#include <atomic>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <map>
#include <memory>
#include <mutex>
#include <new>
#include <type_traits>
#include <variant>
#include <vector>
#define APIENTRY
#define CALLBACK
#define CONST const
using UINT=unsigned; using UINT64=uint64_t; using SIZE_T=size_t;
using HANDLE=void*; using HRESULT=int32_t; using D3DKMT_HANDLE=uint32_t;
using DXGI_FORMAT=unsigned; using D3D12DDI_GPU_VIRTUAL_ADDRESS=uint64_t;
constexpr HRESULT S_OK=0, E_INVALIDARG=static_cast<HRESULT>(0x80070057u),
 E_OUTOFMEMORY=static_cast<HRESULT>(0x8007000eu), DXGI_ERROR_INVALID_CALL=static_cast<HRESULT>(0x887a0001u);
inline bool FAILED(HRESULT hr) { return hr<0; }
constexpr DXGI_FORMAT DXGI_FORMAT_UNKNOWN=0, DXGI_FORMAT_R8G8B8A8_UNORM=28,
 DXGI_FORMAT_B8G8R8A8_UNORM=87, DXGI_FORMAT_R32_UINT=42, DXGI_FORMAT_R32_TYPELESS=39;
struct D3D12DDI_HDEVICE {void*pDrvPrivate;}; struct D3D12DDI_HRESOURCE {void*pDrvPrivate;};
struct D3D12DDI_HDESCRIPTORHEAP {void*pDrvPrivate;}; struct D3D12DDI_HROOTSIGNATURE {void*pDrvPrivate;};
struct D3D12DDI_HPIPELINESTATE {void*pDrvPrivate;}; struct D3D12DDI_HCOMMANDLIST {void*pDrvPrivate;};
struct D3D10DDI_HRTDEVICE {HANDLE handle;}; struct D3D12DDI_HRTCOMMANDLIST {HANDLE handle;};
template<class E,typename std::enable_if_t<std::is_enum_v<E>,int> =0>
E operator|(E a,E b) {return static_cast<E>(static_cast<unsigned>(a)|static_cast<unsigned>(b));}
template<class E,typename std::enable_if_t<std::is_enum_v<E>,int> =0>
E operator&(E a,E b) {return static_cast<E>(static_cast<unsigned>(a)&static_cast<unsigned>(b));}
template<class E,typename std::enable_if_t<std::is_enum_v<E>,int> =0>
E operator~(E a) {return static_cast<E>(~static_cast<unsigned>(a));}
template<class E,typename std::enable_if_t<std::is_enum_v<E>,int> =0>
E &operator|=(E&a,E b) {return a=a|b;}
'''
for name in ("D3D12DDI_DESCRIPTOR_HEAP_TYPE", "D3D12DDI_DESCRIPTOR_HEAP_FLAGS", "D3D12DDI_RESOURCE_DIMENSION",
             "D3D12DDI_BUFFER_UAV_FLAGS", "D3D12DDI_DESCRIPTOR_RANGE_TYPE", "D3D12DDI_ROOT_PARAMETER_TYPE",
             "D3D12DDI_SHADER_VISIBILITY", "D3D12DDI_ROOT_SIGNATURE_FLAGS", "D3D12DDI_COMMAND_QUEUE_FLAGS"):
    model += declaration("enum", name)
model += "struct D3D12DDI_STATIC_SAMPLER;\n"
for name in ("D3D12DDI_CPU_DESCRIPTOR_HANDLE", "D3D12DDI_GPU_DESCRIPTOR_HANDLE",
             "D3D12DDIARG_CREATE_DESCRIPTOR_HEAP_0001", "D3D12DDI_CONSTANT_BUFFER_VIEW_DESC",
             "D3D12DDIARG_BUFFER_UNORDERED_ACCESS_VIEW", "D3D12DDIARG_TEX1D_UNORDERED_ACCESS_VIEW",
             "D3D12DDIARG_TEX2D_UNORDERED_ACCESS_VIEW_0002", "D3D12DDIARG_TEX3D_UNORDERED_ACCESS_VIEW",
             "D3D12DDIARG_CREATE_UNORDERED_ACCESS_VIEW_0002", "D3D12DDIARG_TEX1D_RENDER_TARGET_VIEW",
             "D3D12DDIARG_TEX2D_RENDER_TARGET_VIEW_0002", "D3D12DDIARG_TEX3D_RENDER_TARGET_VIEW",
             "D3D12DDIARG_BUFFER_RENDER_TARGET_VIEW", "D3D12DDIARG_TEXCUBE_RENDER_TARGET_VIEW",
             "D3D12DDIARG_CREATE_RENDER_TARGET_VIEW_0002",
             "D3D12DDI_DESCRIPTOR_RANGE", "D3D12DDI_ROOT_DESCRIPTOR_TABLE", "D3D12DDI_ROOT_CONSTANTS",
             "D3D12DDI_ROOT_DESCRIPTOR", "D3D12DDI_ROOT_PARAMETER", "D3D12DDI_ROOT_SIGNATURE",
             "D3D12DDIARG_CREATE_ROOT_SIGNATURE_0001"):
    model += declaration("struct", name)

copy = (here / "runtime-copy.h").read_text()
memory = (here / "runtime-memory.h").read_text()
compute = (here / "runtime-compute.h").read_text()
packet = (here / "adreno-compute-packet.h").read_text()
model += packet[packet.index("struct ComputeRootData {"):packet.index("};", packet.index("struct ComputeRootData {")) + 2] + "\n"
model += "namespace droidvm::adreno {\n"
model += memory[memory.index("struct Allocation {"):memory.index("struct RenderTargetHeap;")]
model += r'''
struct Heap; struct Resource; struct RenderTargetHeap; struct BufferDescriptorHeap;
struct Device {
 struct {HANDLE runtime_device=nullptr;}domain;
 std::mutex mutex; std::map<uint64_t,Allocation>allocations;
 Heap*heaps=nullptr; Resource*resources=nullptr;
 RenderTargetHeap*render_target_heaps=nullptr; BufferDescriptorHeap*buffer_descriptor_heaps=nullptr;
 void(*report_error)(D3D10DDI_HRTDEVICE,HRESULT)=nullptr;
 void(*report_list_error)(D3D12DDI_HRTCOMMANDLIST,HRESULT)=nullptr;
};
'''
model += copy[copy.index("struct Resource;\n"):copy.index("inline HRESULT release_heap_storage")]
model += function(copy, "supported_color_format") + "}\n"
model += without_includes((here / "runtime-rtv-descriptors.h").read_text())
model += without_includes((here / "runtime-buffer-descriptors.h").read_text())
model += "namespace droidvm::adreno {\n"
model += compute[compute.index("enum class RootDataKind"):compute.index("struct RuntimeShader")]
model += "struct GraphicsShader; struct GraphicsRasterState {};\n"
model += compute[compute.index("struct RuntimePipeline"):compute.index("inline bool root_table_range")]
model += copy[copy.index("struct RecordedDispatch"):copy.index("struct RecordedClear")]
model += r'''
struct AllocatorRecording;
struct RuntimeList {
 Device*device; D3D12DDI_HRTCOMMANDLIST runtime; D3D12DDI_COMMAND_QUEUE_FLAGS flags;
 std::shared_ptr<AllocatorRecording>recording; uint64_t generation;
 std::vector<int>copies; std::vector<std::variant<RecordedDispatch,int>>operations;
 const void*compute_root=nullptr; const void*pipeline=nullptr;
 uint64_t compute_output=0; const void*buffer_descriptor_heap=nullptr; uint64_t compute_table=0;
 uint64_t compute_input=0,compute_input_table=0; std::array<uint32_t,16>compute_constants{}; uint32_t compute_constants_valid=0;
 HRESULT status=S_OK; bool closed=false;
};
'''
model += function(copy, "list_error")
for name in ("root_table_range", "valid_compute_root", "compute_root_size", "create_compute_root", "set_compute_root",
             "set_compute_pipeline", "set_compute_uav", "set_descriptor_heaps", "set_compute_table",
             "set_compute_constants", "set_compute_constant", "set_compute_cbv", "compute_root_data",
             "clear_root_arguments", "record_dispatch"):
    model += function(compute, name)
model += "}\n"
(out / "host-buffer-descriptors.inc").write_text(model)
test_source = here / ("root-data-contract-test.cpp" if args.root_data else "buffer-descriptor-contract-test.cpp")
command = [args.compiler, "-std=c++17", "-O1", "-Wall", "-Wextra", "-Werror",
           "-Wno-missing-field-initializers", "-fsanitize=address,undefined", "-fno-omit-frame-pointer",
           "-I", str(out), str(test_source), "-o", str(out / "descriptor-host")]
commands = [command]
def run(name, command):
    result = subprocess.run(command, capture_output=True, text=True,
                            env={**os.environ, "UBSAN_OPTIONS": "halt_on_error=1"})
    (out / (name + ".stdout")).write_text(result.stdout)
    (out / (name + ".stderr")).write_text(result.stderr)
    if result.returncode:
        raise RuntimeError(name + " failed: " + result.stderr[-5000:] + result.stdout[-1000:])
    return result
run("build", command)
run("run", [str(out / "descriptor-host")])
negative_controls = {}
controls = (
    ("dropped-descriptor-bounds", "descriptor_bytes = view->bytes;", "descriptor_bytes = UINT64_MAX;",
     "native dispatch snapshots descriptor bounds rather than buffer remainder"),
    ("shader-visible-source", "if (source && (heap->flags & D3D12DDI_DESCRIPTOR_HEAP_FLAG_SHADER_VISIBLE))",
     "if (false && source && (heap->flags & D3D12DDI_DESCRIPTOR_HEAP_FLAG_SHADER_VISIBLE))",
     "shader-visible copy source rejected"),
    ("reused-gpu-token", "compare_exchange_weak(base, base + span)", "compare_exchange_weak(base, base)",
     "recreated heap gets fresh GPU token"),
)
if args.root_data:
    controls = (
       ("lost-root-snapshot", "std::copy_n(list.compute_constants.data(), root.constant_count, data.constants);",
        "std::fill_n(data.constants, root.constant_count, 0);",
        "partial single and multiple updates compose exact root words"),
       ("lost-cbv-bound", "data.bytes = static_cast<uint32_t>(view.bytes);", "data.bytes = 65536;",
        "CBV table records bounded descriptor and read allocation"),
    )
for name, original, replacement, oracle in controls:
    if model.count(original) != 1:
        raise ValueError("mutation no longer matches exact source: " + name)
    directory = out / name
    directory.mkdir()
    (directory / "host-buffer-descriptors.inc").write_text(model.replace(original, replacement))
    negative_command = [args.compiler, *command[1:command.index("-I")], "-I", str(directory),
                        str(test_source), "-o", str(directory / "control")]
    commands.append(negative_command)
    run(name + "-build", negative_command)
    result = subprocess.run([str(directory / "control")], capture_output=True, text=True,
                            env={**os.environ, "UBSAN_OPTIONS": "halt_on_error=1"})
    (directory / "run.stdout").write_text(result.stdout)
    (directory / "run.stderr").write_text(result.stderr)
    if result.returncode != 1 or "FAIL " + oracle not in result.stdout:
        raise RuntimeError("negative control missed its oracle: " + name + result.stdout + result.stderr)
    negative_controls[name] = {"exit_code": result.returncode, "oracle": oracle}
receipt = {"boundary": "Linux ASan/UBSan exact descriptor and root-recording bodies; modeled platform and WDK declarations; not Windows ABI or GPU acceptance",
           "commands": commands, "result": (out / "run.stdout").read_text(),
           "negative_controls": negative_controls,
           "inputs": {str(p): hashlib.sha256(p.read_bytes()).hexdigest() for p in
               [here / "runtime-copy.h", here / "runtime-memory.h", here / "runtime-compute.h",
                here / "runtime-rtv-descriptors.h", here / "runtime-buffer-descriptors.h",
                test_source, Path(__file__).resolve(), args.wdk_header]}}
(out / "receipt.json").write_text(json.dumps(receipt, indent=2) + "\n")
print(receipt["result"])
