#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
"""Compile current native compiler source using an existing Mesa build."""
from pathlib import Path
import argparse
import hashlib
import json
import re
import shlex
import subprocess

here = Path(__file__).resolve().parent
root = here.parents[2]
parser = argparse.ArgumentParser(description=__doc__)
parser.add_argument("--mesa-build", type=Path, required=True)
parser.add_argument("--shader-artifacts", type=Path, required=True)
parser.add_argument("--dxbc-source", type=Path, required=True)
parser.add_argument("--dxbc-library", type=Path, required=True)
parser.add_argument("--output", type=Path, required=True)
args = parser.parse_args()
mesa = args.mesa_build.resolve(); out = args.output.resolve()
out.mkdir(parents=True, exist_ok=False)
baseline = args.shader_artifacts.resolve()
fixture = root / "vkd3d-umd-port/tests/shaders/command/headers/conditional_rendering.h"
data = [int(v, 16) for v in re.findall(r"0x[0-9a-fA-F]+", fixture.read_text().split("{", 1)[1].split("};", 1)[0])]
code = data.index(0x58454853) + 2
tokens = data[code:code + data[code + 1]]
(out / "root-data-shader-tokens.h").write_text("#pragma once\nstatic const unsigned root_data_tokens[]={" +
    ",".join(f"0x{v:08x}" for v in tokens) + "};\n")
commands = json.loads((mesa / "compile_commands.json").read_text())
original = shlex.split(next(row["command"] for row in commands if row["file"].endswith("/ir3_compiler.c")))
cc = original[0]; flags = original[1:original.index("-o")]
flags += ["-DDROIDVM_DXBC_FIXTURE", "-DDROIDVM_COMPUTE_RUNTIME", "-I", str(baseline), "-I", str(here)]
receipt = {"commands": [], "status": "building", "outputs": {}}
def run(name, command):
    receipt["commands"].append(command)
    result = subprocess.run(command, cwd=mesa, capture_output=True, text=True)
    (out / (name + ".stdout")).write_text(result.stdout); (out / (name + ".stderr")).write_text(result.stderr)
    if result.returncode:
        raise RuntimeError(name + " failed: " + result.stderr[-4000:])
try:
    shader = out / "shader-compiler-probe.obj"; packet = out / "adreno-compute-packet.obj"
    run("compiler", [cc, *flags, "-c", str(here / "shader-compiler-probe.c"), "-o", str(shader)])
    cpp = [f for f in flags if f not in ("-std=c11", "-Werror=implicit-function-declaration", "-Werror=missing-prototypes")]
    run("packet", [cc + "++", *cpp, "-std=c++20", "-c", str(here / "adreno-compute-packet.cpp"), "-o", str(packet)])
    libraries = [mesa / name for name in (
        "src/compiler/spirv/libvtn.a", "src/compiler/nir/libnir.a", "src/compiler/libcompiler.a",
        "src/compiler/isaspec/libisaspec.a", "src/freedreno/ir3/libfreedreno_ir3.a",
        "src/freedreno/isa/libir3decode.a", "src/freedreno/isa/libir3encode.a",
        "src/freedreno/common/libfreedreno_common.a", "src/util/libmesa_util.a", "src/util/libmesa_util_simd.a",
        "src/util/blake3/libblake3.a", "src/c11/impl/libmesa_util_c11.a", "subprojects/zlib-1.3.1/libz.a")]
    exe = out / "DxKgslRootDataCompiler1201.exe"
    run("test", [cc + "++", "-std=c++17", "-O2", "-static", "-I", str(out), "-I", str(here),
        "-I", str(baseline), "-I", str(args.dxbc_source.resolve()), str(here / "root-data-compiler-test.cpp"),
        str(here / "dxbc-compute.cpp"), str(shader), str(packet), "-o", str(exe), "-Wl,--start-group",
        *map(str, libraries), str(args.dxbc_library.resolve()), "-Wl,--end-group", "-lsynchronization", "-ladvapi32"])
    receipt["outputs"] = {str(p): hashlib.sha256(p.read_bytes()).hexdigest() for p in (exe, shader, packet, out / "root-data-shader-tokens.h")}
    receipt["status"] = "built"
finally:
    receipt["input_sha256"] = {str(p): hashlib.sha256(p.read_bytes()).hexdigest() for p in
        (here / "shader-compiler-probe.c", here / "adreno-compute-packet.h", here / "adreno-compute-packet.cpp",
         here / "dxbc-compute.cpp", here / "root-data-compiler-test.cpp", Path(__file__).resolve(), fixture,
         args.dxbc_library.resolve(), Path(cc), *locals().get("libraries", []))}
    (out / "build.json").write_text(json.dumps(receipt, indent=2) + "\n")
print(json.dumps(receipt["outputs"], indent=2))
