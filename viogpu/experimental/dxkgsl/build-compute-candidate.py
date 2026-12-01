#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
"""Workspace build using the retained native shader compiler objects/libraries."""
from pathlib import Path
import argparse
import hashlib
import json
import subprocess

here = Path(__file__).resolve().parent
parser = argparse.ArgumentParser(description=__doc__)
parser.add_argument("--output", type=Path, required=True)
parser.add_argument("--compiler", type=Path, required=True, help="LLVM-MinGW ARM64 compiler executable")
parser.add_argument("--wdk-include", type=Path, required=True)
parser.add_argument("--shader-artifacts", type=Path, required=True, help="Generated shader headers and ARM64 object files")
parser.add_argument("--mesa-build", type=Path, required=True, help="ARM64 Mesa static compiler build directory")
parser.add_argument("--dxbc-headers", type=Path, required=True, help="dxbc-spirv source include directory")
args = parser.parse_args()
out = args.output.resolve()
baseline = args.shader_artifacts.resolve(strict=True)
mesa = args.mesa_build.resolve(strict=True)
dxbc = args.dxbc_headers.resolve(strict=True)
compiler = args.compiler.absolute()
sdk = args.wdk_include.resolve(strict=True)
out.mkdir(parents=True, exist_ok=False)
flags = ["-std=c++17", "-O2", "-Wall", "-Wextra", "-fms-extensions", "-D_WIN32_WINNT=0x0A00",
         "-DNTDDI_VERSION=0x0A00000C", "-DDROIDVM_EXPERIMENTAL_COMPUTE", "-I", str(here),
         "-I", str(here / "transport"), "-I", str(baseline), "-isystem", str(sdk / "wdkum")]
for name in ("shared", "wdkshared", "um"):
    flags += ["-idirafter", str(sdk / name)]
transport = [here / "transport/tu_knl_wddm.cc", here / "transport/tu_wddm_dispatch.cc"]
libraries = [mesa / name for name in (
    "src/compiler/spirv/libvtn.a", "src/compiler/nir/libnir.a", "src/compiler/libcompiler.a",
    "src/compiler/isaspec/libisaspec.a", "src/freedreno/ir3/libfreedreno_ir3.a",
    "src/freedreno/isa/libir3decode.a", "src/freedreno/isa/libir3encode.a",
    "src/freedreno/common/libfreedreno_common.a", "src/util/libmesa_util.a",
    "src/util/libmesa_util_simd.a", "src/util/blake3/libblake3.a", "src/c11/impl/libmesa_util_c11.a",
    "subprojects/zlib-1.3.1/libz.a")]
libraries.append(baseline / "dxbc-arm64/libdxbc_spv.a")
objects = [baseline / "shader-compiler-probe.obj", baseline / "adreno-compute-packet.obj"]
receipt = {"boundary": "ARM64 cross-build with retained shader objects; no Windows/GPU execution",
           "commands": [], "outputs": {}, "status": "building"}
def run(name, arguments):
    command = [str(compiler), *flags, *map(str, arguments)]
    receipt["commands"].append(command)
    with (out / (name + ".log")).open("w") as log:
        subprocess.run(command, cwd=mesa, stdout=log, stderr=subprocess.STDOUT, check=True)

try:
    run("compute-umd", ["-I", dxbc, here / "adapter.cpp", here / "dxbc-compute.cpp", *transport, *objects,
        "-static", "-shared", "-o", out / "viogpud3d12_kgsl_compute.dll", "-Wl,--start-group", *libraries,
        "-Wl,--end-group", "-lsynchronization", "-ladvapi32"])
    run("compute-probe", [here / "runtime-queue-probe.cpp", *transport,
        "-static", "-o", out / "DxKgslDdiCompute1201.exe"])
    for file in (out / "viogpud3d12_kgsl_compute.dll", out / "DxKgslDdiCompute1201.exe"):
        result = subprocess.run([str(compiler.parent / "llvm-readobj"), "--file-headers", "--coff-imports", str(file)],
                                capture_output=True, text=True, check=True)
        (out / (file.name + ".pe.txt")).write_text(result.stdout)
        if "IMAGE_FILE_MACHINE_ARM64" not in result.stdout:
            raise ValueError("not ARM64: " + str(file))
        receipt["outputs"][file.name] = hashlib.sha256(file.read_bytes()).hexdigest()
    receipt["status"] = "built"
finally:
    files = [*here.glob("*.c"), *here.glob("*.h"), *here.glob("*.cpp"), *here.glob("*.inc"), *here.glob("*.py"),
             *transport, *objects, *libraries, sdk / "wdkum/d3d12umddi.h",
             baseline / "shader-probe-dxbc-tokens.h", baseline / "graphics-probe-dxbc-tokens.h",
             baseline / "root-data-shader-tokens.h"]
    receipt["input_sha256"] = {str(p): hashlib.sha256(p.read_bytes()).hexdigest() for p in files}
    (out / "build.json").write_text(json.dumps(receipt, indent=2) + "\n")
print(json.dumps(receipt["outputs"], indent=2))
