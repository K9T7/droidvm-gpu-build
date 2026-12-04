#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
"""Check exact DIRECT dispatch recording and operation order with modeled transport."""
from pathlib import Path
import argparse
import hashlib
import json
import os
import subprocess
import sys

here = Path(__file__).resolve().parent
parser = argparse.ArgumentParser(description=__doc__)
parser.add_argument("--wdk-header", type=Path, required=True)
parser.add_argument("--output", type=Path, required=True)
parser.add_argument("--compiler", default="clang++")
args = parser.parse_args()
out = args.output.resolve()
out.mkdir(parents=True, exist_ok=False)
# Reuse the existing exact WDK declaration / production recorder extraction and
# descriptor mutations. All changes below affect generated platform models only.
subprocess.run([sys.executable, str(here / "build-host-descriptor-checks.py"),
                "--wdk-header", str(args.wdk_header), "--compiler", args.compiler,
                "--output", str(out / "descriptors")], check=True)
model = (out / "descriptors/host-buffer-descriptors.inc").read_text()
copy = (here / "runtime-copy.h").read_text()
packet = (here / "adreno-compute-packet.h").read_text()
operations = (here / "runtime-operations.h").read_text()

def replace_once(before, after):
    global model
    if model.count(before) != 1:
        raise ValueError("generated model anchor differs: " + before)
    model = model.replace(before, after)

def function(source, name):
    import re
    match = re.search(r"^[^\n]*\b" + name + r"\([^;]+?\)\s*\n\{", source, re.M)
    if not match:
        raise ValueError("source function missing: " + name)
    brace = source.index("{", match.start())
    depth, end = 1, brace + 1
    while depth:
        depth += (source[end] == "{") - (source[end] == "}")
        end += 1
    return source[match.start():end] + "\n"

replace_once("#include <algorithm>", '#include "adreno-buffer-copy.h"\n#include <algorithm>')
replace_once("struct GraphicsShader; struct GraphicsRasterState {};",
             "struct GraphicsShader;\n" +
             packet[packet.index("struct GraphicsShaderState {"):packet.index("#ifdef __cplusplus")])
replace_once(copy[copy.index("struct RecordedDispatch"):copy.index("struct RecordedClear")],
             copy[copy.index("struct RecordedCopy"):copy.index("struct RuntimeQueue")])
replace_once("struct AllocatorRecording;", "struct AllocatorRecording {uint64_t generation=1; bool alive=true;};")
replace_once("std::vector<int>copies; std::vector<std::variant<RecordedDispatch,int>>operations;",
             "std::vector<RecordedCopy>copies; std::vector<std::variant<RecordedDispatch,RecordedClear,RecordedDraw>>operations;")
replace_once("std::mutex mutex; std::map<uint64_t,Allocation>allocations;",
             "std::mutex mutex; std::map<uint64_t,Allocation>allocations; HRESULT submit_status=S_OK; "
             "uint32_t gpu_id=0,gmem_bytes=0; uint64_t chip_id=0;")
model += r"""
namespace droidvm::adreno {
constexpr uint64_t native_page=4096;
constexpr size_t graphics_completion_offset=native_page-8;
constexpr HRESULT E_FAIL=static_cast<HRESULT>(0x80004005u),
 DXGI_ERROR_UNSUPPORTED=static_cast<HRESULT>(0x887a0004u);
inline bool SUCCEEDED(HRESULT status) { return !FAILED(status); }
struct RuntimeQueue {
 Device*device; D3D12DDI_COMMAND_QUEUE_FLAGS flags; Allocation*command;
 Allocation*graphics_program=nullptr;
 std::shared_ptr<const GraphicsShader>graphics_vertex,graphics_pixel;
};
struct RenderReference {const Allocation*allocation; uint32_t access;};
constexpr uint32_t VIOGPU_WDDM_REFERENCE_READ=1,VIOGPU_WDDM_REFERENCE_WRITE=2;
HRESULT test_render(RuntimeQueue&,const RenderReference*,size_t,uint32_t);
HRESULT submit_dispatch(RuntimeQueue&,const RecordedDispatch&);
inline HRESULT command_allocation(RuntimeQueue &queue) { return queue.command ? S_OK : E_FAIL; }
inline HRESULT lock_allocation(Device&,Allocation &allocation,void **out) {
 *out=allocation.map; return *out ? S_OK : E_FAIL;
}
inline HRESULT unlock_allocation(Device&,Allocation&) { return S_OK; }
template<unsigned Count>
inline HRESULT render_references(RuntimeQueue &queue,const RenderReference*refs,uint32_t bytes) {
 return test_render(queue,refs,Count,bytes);
}
template<class... T> size_t encode_color_clear(uint32_t*,size_t,T...) { return 0; }
template<class... T> size_t encode_triangle(uint32_t*,size_t,T...) { return 0; }
inline HRESULT upload_graphics_program(RuntimeQueue&,const RecordedDraw&,uint64_t&) {
 return DXGI_ERROR_UNSUPPORTED;
}
"""
model += "template<unsigned Count>\n" + function(copy, "render_indirect") + "}\n"
model += "\n".join(line for line in operations.splitlines()
                     if not line.startswith(("#include", "#pragma"))) + "\n"
model += "namespace droidvm::adreno {\n" + copy[copy.index("class CopyBatch {"):copy.index("inline void APIENTRY runtime_execute")] + "}\n"
model_path = out / "host-operation-order.inc"
model_path.write_text(model)
source = here / "direct-dispatch-contract-test.cpp"
receipt = {"boundary": "Exact record_dispatch, GraphicsBatch, execute_operations, CopyBatch and execute bodies; WDK declarations; modeled Linux platform, shader and transport; no Windows or GPU acceptance",
           "runs": [], "mutations": [], "inputs": {}}
for p in (here / "runtime-copy.h", here / "runtime-compute.h", here / "runtime-operations.h",
          here / "adreno-compute-packet.h", here / "adreno-buffer-copy.h", source,
          here / "build-host-descriptor-checks.py", Path(__file__).resolve(), args.wdk_header):
    receipt["inputs"][str(p)] = hashlib.sha256(p.read_bytes()).hexdigest()

def run(name, extra, expected=None):
    command = [args.compiler, "-std=c++17", "-Wall", "-Wextra", "-Werror",
               "-Wno-missing-field-initializers", "-DDROIDVM_EXPERIMENTAL_COMPUTE",
               *extra, "-I", str(out), "-I", str(here), str(source), "-o", str(out / name)]
    built = subprocess.run(command, capture_output=True, text=True)
    (out / (name + ".build.log")).write_text(built.stdout + built.stderr)
    if built.returncode:
        raise RuntimeError("compile failed: " + name + built.stderr[-4000:])
    result = subprocess.run([str(out / name)], capture_output=True, text=True,
                            env={**os.environ, "UBSAN_OPTIONS": "halt_on_error=1"})
    (out / (name + ".stdout")).write_text(result.stdout)
    (out / (name + ".stderr")).write_text(result.stderr)
    receipt["mutations" if expected else "runs"].append(
        {"name": name, "command": command, "exit": result.returncode, "stdout": result.stdout.strip()})
    if expected:
        if result.returncode != 1 or "FAIL " + expected not in result.stdout:
            raise RuntimeError("mutation missed independent oracle: " + name + result.stdout + result.stderr)
    elif result.returncode:
        raise RuntimeError("test failed: " + name + result.stdout + result.stderr)

sanitizers = ["-O1", "-g", "-fsanitize=address,undefined", "-fno-omit-frame-pointer"]
try:
    run("release", ["-O2"])
    run("sanitizers", sanitizers)
    controls = (
        ("direct-refused", "list->flags != D3D12DDI_COMMAND_QUEUE_FLAG_3D", "true",
         "DIRECT records copy-dispatch-copy"),
        ("dispatch-before-copy", "const HRESULT status = submit();\n      return FAILED(status) ? status : submit_dispatch(queue, dispatch);",
         "return submit_dispatch(queue, dispatch);", "copy-dispatch-copy order and guarded result"),
        ("trailing-copy-lost", "const HRESULT status = append_copies(list.copies.size());",
         "const HRESULT status = S_OK;", "copy-dispatch-copy order and guarded result"),
    )
    for name, original, replacement, oracle in controls:
        if model.count(original) != 1:
            raise ValueError("mutation target differs: " + name)
        model_path.write_text(model.replace(original, replacement))
        run(name, sanitizers, oracle)
    receipt["passed"] = True
finally:
    model_path.write_text(model)
    (out / "receipt.json").write_text(json.dumps(receipt, indent=2) + "\n")
print(json.dumps({"passed": receipt["passed"], "runs": receipt["runs"],
                  "mutations": receipt["mutations"]}, indent=2))
