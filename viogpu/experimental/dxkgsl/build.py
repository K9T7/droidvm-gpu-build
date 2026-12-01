#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
"""Cross-build the unadvertised native copy DLL and its WDK callback probes.

Only tracked sources and an explicit LLVM-MinGW + WDK installation are used.
The shader compiler snapshot is deliberately outside this standalone target.
"""
from __future__ import annotations

import argparse
import hashlib
import json
from pathlib import Path
import re
import subprocess

HERE = Path(__file__).resolve().parent


def digest(path: Path) -> str:
    return hashlib.sha256(path.read_bytes()).hexdigest()


def validate_sources(lock: dict, sdk: Path) -> dict[str, str]:
    checked = {}
    rows = lock["prototype"]["source_files"] + lock["transport"]["files"]
    for row in rows:
        path = HERE / row["file"]
        if digest(path) != row["sha256"]:
            raise ValueError("checkpoint source differs from dependencies.json: " + row["file"])
        checked[row["file"]] = row["sha256"]
    for name, expected in lock["wdk"]["headers"].items():
        path = sdk / name
        if not path.is_file() or digest(path) != expected:
            raise ValueError("WDK header does not match the validated input: " + str(path))
        checked["wdk/" + name] = expected
    source = (HERE / "adapter.cpp").read_text()
    versions = re.search(r"HRESULT APIENTRY versions\([^}]+\}", source)
    if not versions or not re.search(r"\*count\s*=\s*0;", versions.group()):
        raise ValueError("the experiment must advertise zero public DDI versions")
    return checked


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--compiler", type=Path, required=True,
                        help="LLVM-MinGW aarch64-w64-mingw32-clang++")
    parser.add_argument("--wdk-include", type=Path, required=True,
                        help="include root containing wdkum, shared, wdkshared and um")
    parser.add_argument("--output", type=Path, required=True, help="new build/evidence directory")
    parser.add_argument("--check-only", action="store_true", help="check source/WDK pins without building")
    args = parser.parse_args()
    # LLVM-MinGW selects its target from the invoked symlink's filename.
    compiler, sdk, out = args.compiler.absolute(), args.wdk_include.resolve(), args.output.resolve()
    lock = json.loads((HERE / "dependencies.json").read_text())
    checked = validate_sources(lock, sdk)
    if args.check_only:
        print(json.dumps({"status": "checked", "files": len(checked), "advertised_versions": 0}))
        return 0
    if out.exists():
        raise ValueError("output directory must be new; preserve previous build receipts")
    out.mkdir(parents=True)
    receipt = {"schema": 1, "boundary": "ARM64 compile/link and PE checks only; no Windows or device execution",
               "advertised_versions": 0, "checked_inputs": checked,
               "compiler": str(compiler), "compiler_version": "", "commands": [], "outputs": {}}

    def run(name: str, command: list[str]) -> str:
        receipt["commands"].append(command)
        result = subprocess.run(command, capture_output=True, text=True)
        (out / (name + ".stdout")).write_text(result.stdout)
        (out / (name + ".stderr")).write_text(result.stderr)
        if result.returncode:
            raise RuntimeError(name + " failed; see " + str(out / (name + ".stderr")))
        return result.stdout

    try:
        receipt["compiler_version"] = run("compiler-version", [str(compiler), "--version"])
        transport = HERE / "transport"
        flags = [str(compiler), "-std=c++17", "-O2", "-Wall", "-Wextra",
                 "-fms-extensions", "-D_WIN32_WINNT=0x0A00", "-DNTDDI_VERSION=0x0A00000C",
                 "-I", str(HERE), "-I", str(transport), "-isystem", str(sdk / "wdkum")]
        for name in ("shared", "wdkshared", "um"):
            flags += ["-idirafter", str(sdk / name)]
        sources = [str(transport / "tu_knl_wddm.cc"), str(transport / "tu_wddm_dispatch.cc")]
        targets = [
            ("copy-umd", [str(HERE / "adapter.cpp"), *sources, "-shared"], "viogpud3d12_kgsl.dll"),
            ("copy-probe", [str(HERE / "runtime-queue-probe.cpp"), *sources], "DxKgslRuntimeQueue1201.exe"),
            ("rtv-contract", [str(HERE / "rtv-descriptor-contract-test.cpp")], "DxKgslRtvContract1201.exe"),
            ("buffer-descriptor-contract", [str(HERE / "buffer-descriptor-contract-test.cpp")], "DxKgslBufferDescriptorContract1201.exe"),
            ("root-data-contract", [str(HERE / "root-data-contract-test.cpp")], "DxKgslRootDataContract1201.exe"),
            ("heap-contract", [str(HERE / "heap-contract-test.cpp"), *sources], "DxKgslHeapContract1201.exe"),
            ("alias-contract", [str(HERE / "alias-contract-test.cpp"), *sources], "DxKgslAliasContract1201.exe"),
            ("barrier-contract", [str(HERE / "resource-barrier-contract-test.cpp")], "DxKgslBarrierContract1202.exe"),
            ("copy-batch-contract", [str(HERE / "copy-batch-contract-test.cpp"), *sources],
             "DxKgslCopyBatchContract1201.exe"),
        ]
        readobj = compiler.parent / "llvm-readobj"
        for name, inputs, filename in targets:
            output = out / filename
            strict = ["-Werror"] if name in ("rtv-contract", "buffer-descriptor-contract", "root-data-contract") else []
            if name in ("buffer-descriptor-contract", "root-data-contract"):
                strict += ["-Wno-missing-field-initializers", "-DDROIDVM_EXPERIMENTAL_COMPUTE"]
            run(name, [*flags, *strict, *inputs, "-static", "-o", str(output)])
            pe = run(name + "-pe", [str(readobj), "--file-headers", "--coff-imports", "--coff-exports", str(output)])
            if "Machine: IMAGE_FILE_MACHINE_ARM64 (0xAA64)" not in pe:
                raise ValueError(filename + " is not ARM64")
            imports = re.findall(r"Import \{\s+Name: ([^\n]+)", pe)
            if any(any(token in item.lower() for token in ("vulkan", "vkd3d", "dxvk")) for item in imports):
                raise ValueError(filename + " unexpectedly imports a translation runtime")
            receipt["outputs"][filename] = {"sha256": digest(output), "imports": imports}
        receipt["status"] = "built"
    finally:
        (out / "build.json").write_text(json.dumps(receipt, indent=2) + "\n")
    print(json.dumps({"status": receipt["status"], "output": str(out), "advertised_versions": 0}, indent=2))
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
