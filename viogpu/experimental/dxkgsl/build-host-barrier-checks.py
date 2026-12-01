#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
"""Run the actual barrier recorder with WDK declarations and a Linux platform model."""
from pathlib import Path
import argparse
import hashlib
import json
import re
import subprocess

here = Path(__file__).resolve().parent
parser = argparse.ArgumentParser(description=__doc__)
parser.add_argument("--wdk-header", type=Path, required=True)
parser.add_argument("--output", type=Path, required=True)
parser.add_argument("--compiler", default="clang++")
args = parser.parse_args()
out = args.output.resolve()
out.mkdir(parents=True, exist_ok=False)
header = args.wdk_header.read_text()
copy = (here / "runtime-copy.h").read_text()
memory = (here / "runtime-memory.h").read_text()
barriers = (here / "runtime-resource-barriers.h").read_text()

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

model = r"""
#include <array>
#include <cstdint>
#include <memory>
#include <mutex>
#include <vector>
#define APIENTRY
using UINT=unsigned; using HANDLE=void*; using D3DKMT_HANDLE=uint32_t; using HRESULT=int32_t;
using DXGI_FORMAT=unsigned;
constexpr DXGI_FORMAT DXGI_FORMAT_UNKNOWN=0, DXGI_FORMAT_R8G8B8A8_UNORM=28;
constexpr HRESULT S_OK=0, E_INVALIDARG=static_cast<HRESULT>(0x80070057u),
 DXGI_ERROR_UNSUPPORTED=static_cast<HRESULT>(0x887a0004u);
inline bool FAILED(HRESULT hr) { return hr<0; }
struct D3D12DDI_HRESOURCE {void*pDrvPrivate;};
struct D3D12DDI_HCOMMANDLIST {void*pDrvPrivate;};
struct D3D12DDI_HRTCOMMANDLIST {void*handle;};
"""
for name in ("D3D12DDI_RESOURCE_STATES", "D3D12DDI_COMMAND_QUEUE_FLAGS", "D3D12DDI_RESOURCE_BARRIER_TYPE",
             "D3D12DDI_RESOURCE_BARRIER_FLAGS"):
    model += declaration("enum", name)
for name in ("D3D12DDI_RESOURCE_TRANSITION_BARRIER_0003", "D3D12DDI_RESOURCE_ALIASING_BARRIER",
             "D3D12DDI_RESOURCE_UAV_BARRIER", "D3D12DDIARG_RESOURCE_BARRIER_0003"):
    model += declaration("struct", name)
model += "namespace droidvm::adreno {\nstruct Resource;\nstruct Device {std::mutex mutex; Resource*resources=nullptr; void(*report_list_error)(D3D12DDI_HRTCOMMANDLIST,HRESULT)=nullptr;};\n"
model += memory[memory.index("struct Allocation {"):memory.index("struct RenderTargetHeap;")]
for name in ("HeapStorage", "Resource"):
    start = copy.index("struct " + name + " {")
    model += copy[start:copy.index("\n};", start) + 3] + "\n"
for name in ("find_resource", "register_resource", "unregister_resource"):
    model += function(copy, name)
model += r"""
struct RuntimeList {
 Device*device; D3D12DDI_HRTCOMMANDLIST runtime; D3D12DDI_COMMAND_QUEUE_FLAGS flags;
 std::shared_ptr<int>recording; uint64_t generation; std::vector<int>copies,operations;
 HRESULT status=S_OK; bool closed=false;
};
"""
model += function(copy, "list_error") + "}\n"
model += "\n".join(line for line in barriers.splitlines() if not line.startswith(("#include", "#pragma"))) + "\n"
model_path = out / "host-resource-barriers.inc"
model_path.write_text(model)
receipt = {"boundary": "Exact recorder/registry source and WDK declarations; Linux platform model only; no KMT/GPU execution",
           "inputs": {}, "runs": [], "mutations": []}
for path in (here / "runtime-copy.h", here / "runtime-memory.h", here / "runtime-resource-barriers.h",
             here / "resource-barrier-contract-test.cpp", args.wdk_header):
    receipt["inputs"][str(path)] = hashlib.sha256(path.read_bytes()).hexdigest()

def run(name, extra, expected_pass=True):
    executable = out / name
    command = [args.compiler, "-std=c++17", "-Wall", "-Wextra", "-Werror", "-Wno-missing-field-initializers",
               "-pthread", *extra, "-I", str(out), str(here / "resource-barrier-contract-test.cpp"), "-o", str(executable)]
    built = subprocess.run(command, capture_output=True, text=True)
    (out / (name + ".build.log")).write_text(built.stdout + built.stderr)
    if built.returncode:
        raise RuntimeError("compile failed: " + name)
    tested = subprocess.run([str(executable)], capture_output=True, text=True)
    (out / (name + ".stdout")).write_text(tested.stdout)
    (out / (name + ".stderr")).write_text(tested.stderr)
    row = {"name": name, "exit": tested.returncode, "stdout": tested.stdout.strip(), "command": command}
    receipt["runs" if expected_pass else "mutations"].append(row)
    if (tested.returncode == 0) != expected_pass:
        raise RuntimeError("unexpected result: " + name)

try:
    run("release", ["-O2"])
    run("sanitizers", ["-O1", "-g", "-fsanitize=address,undefined", "-fno-omit-frame-pointer"])
    mutations = {
        "unchecked-resource": ("find_resource(*list.device, handle.pDrvPrivate)", "static_cast<const Resource *>(handle.pDrvPrivate)"),
        "ignored-flags": ("barrier.Flags != D3D12DDI_RESOURCE_BARRIER_FLAG_NONE", "false"),
        "closed-list": ("list.closed || !barriers", "!barriers"),
        "unknown-state": ("   default:\n      return false;", "   default:\n      return true;"),
    }
    for name, (before, after) in mutations.items():
        if model.count(before) != 1:
            raise ValueError("mutation target ambiguous: " + name)
        model_path.write_text(model.replace(before, after))
        run(name, ["-O1", "-g", "-fsanitize=address,undefined", "-fno-omit-frame-pointer"], False)
    receipt["passed"] = True
finally:
    model_path.write_text(model)
    (out / "receipt.json").write_text(json.dumps(receipt, indent=2) + "\n")
print(json.dumps(receipt, indent=2))
