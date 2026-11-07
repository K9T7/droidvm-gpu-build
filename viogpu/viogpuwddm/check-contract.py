#!/usr/bin/env python3

import os
import re
import subprocess
import sys
import xml.etree.ElementTree as ET
from pathlib import Path
from typing import Optional


PROJECT_DIR = Path(__file__).resolve().parent
DRIVER_SOURCE_PATH = (PROJECT_DIR / "driver_entry.cpp").resolve()
DRIVER_SOURCE = DRIVER_SOURCE_PATH.read_text(encoding="utf-8")
WDDM_DDI_SOURCE_PATH = (PROJECT_DIR / "wddmddi.cpp").resolve()
WDDM_DDI_SOURCE = WDDM_DDI_SOURCE_PATH.read_text(encoding="utf-8")
WDDM_DDI_HEADER_PATH = (PROJECT_DIR / "wddmddi.h").resolve()
WDDM_DDI_HEADER_SOURCE = WDDM_DDI_HEADER_PATH.read_text(encoding="utf-8")
VIOGPU_SOURCE_PATH = (PROJECT_DIR.parent / "viogpudo" / "viogpudo.cpp").resolve()
MMIO_FLIP_HEADER = PROJECT_DIR.parent / "common" / "mmio_flip.h"
VIOGPU_HEADER_PATH = (PROJECT_DIR.parent / "viogpudo" / "viogpudo.h").resolve()
DOD_DRIVER_SOURCE_PATH = (PROJECT_DIR.parent / "viogpudo" / "driver.cpp").resolve()
QUEUE_HEADER_PATH = (PROJECT_DIR.parent / "common" / "viogpu_queue.h").resolve()
WIRE_HEADER_PATH = (PROJECT_DIR.parent / "common" / "viogpu_3d_wire.h").resolve()
RESOURCE_HEADER_PATH = (PROJECT_DIR.parent / "common" / "viogpu.h").resolve()
IDR_SOURCE_PATH = (PROJECT_DIR.parent / "common" / "viogpu_idr.cpp").resolve()
IDR_HEADER_PATH = (PROJECT_DIR.parent / "common" / "viogpu_idr.h").resolve()
WDDM_ABI_HEADER_PATH = (PROJECT_DIR.parent / "shared" / "viogpu_wddm_abi.h").resolve()
WDDM_ABI_FIXTURE_DIR = (PROJECT_DIR.parent / "tests" / "wddm-private-abi").resolve()
QUEUE_SOURCE_PATH = (PROJECT_DIR.parent / "common" / "viogpu_queue.cpp").resolve()
PCI_SOURCE_PATH = (PROJECT_DIR.parent / "common" / "viogpu_pci.cpp").resolve()
PCI_HEADER_PATH = (PROJECT_DIR.parent / "common" / "viogpu_pci.h").resolve()
VIRTIO_DIR = (PROJECT_DIR.parent.parent / "VirtIO").resolve()
VIRTIO_HEADER_PATH = VIRTIO_DIR / "virtio_pci.h"
VIRTIO_COMMON_PATH = VIRTIO_DIR / "VirtIOPCICommon.c"
VIRTIO_MODERN_PATH = VIRTIO_DIR / "VirtIOPCIModern.c"
VIRTIO_LEGACY_PATH = VIRTIO_DIR / "VirtIOPCILegacy.c"
PROJECT = PROJECT_DIR / "viogpuwddm.vcxproj"
INF_TEMPLATE = PROJECT_DIR / "viogpuwddm.inx"
WPP_NON_OWNER_TEMPLATE = PROJECT_DIR / "wpp-non-owner.tpl"
UMD_PROJECT_DIR = (PROJECT_DIR.parent / "viogpud3d").resolve()
UMD_PROJECT = UMD_PROJECT_DIR / "viogpud3d.vcxproj"
UMD_SOURCE_PATH = UMD_PROJECT_DIR / "viogpud3d.cpp"
UMD_DEF_PATH = UMD_PROJECT_DIR / "viogpud3d.def"
UMD_HEADER_PATH = UMD_PROJECT_DIR / "d3dumddi_compat.h"
NAMESPACE = {"msbuild": "http://schemas.microsoft.com/developer/msbuild/2003"}
REGISTRATION_HELPER = "VioGpuWddmInitializeMiniport"
WORKFLOW_PATH = (PROJECT_DIR.parent.parent / ".github" / "workflows" / "viogpuwddm-arm64-ci.yml").resolve()
PRODUCT_WORKFLOW_PATH = (PROJECT_DIR.parent.parent / ".github" / "workflows" / "build-arm64-drivers.yml").resolve()
WINDOWS_KIT_SCRIPT_PATH = (PROJECT_DIR.parent.parent / ".github" / "scripts" / "locate-windows-kit.ps1").resolve()
START_DIAGNOSTIC_SCRIPT_PATH = (
    PROJECT_DIR.parent.parent / ".install_scripts" / "viogpu-native-start-diagnostics.ps1"
).resolve()
PRESENT_DIAGNOSTIC_SCRIPT_PATH = (
    PROJECT_DIR.parent.parent / ".install_scripts" / "viogpu-native-present-diagnostics.ps1"
).resolve()
PRESENT_DIAGNOSTIC_TEST_PATH = (
    PROJECT_DIR.parent.parent / ".install_scripts" / "test-viogpu-native-present-diagnostics.ps1"
).resolve()
CONTEXT_DESTROY_DIAGNOSTIC_SCRIPT_PATH = (
    PROJECT_DIR.parent.parent / ".install_scripts" / "viogpu-native-context-destroy-diagnostics.ps1"
).resolve()
CONTEXT_DESTROY_DIAGNOSTIC_TEST_PATH = (
    PROJECT_DIR.parent.parent / ".install_scripts" / "test-viogpu-native-context-destroy-diagnostics.ps1"
).resolve()


def strip_cpp_comments_and_literals(source: str) -> str:
    result = list(source)

    def blank(start: int, end: int) -> None:
        for offset in range(start, end):
            if result[offset] not in "\r\n":
                result[offset] = " "

    offset = 0
    while offset < len(source):
        if source.startswith("//", offset):
            end = source.find("\n", offset + 2)
            end = len(source) if end == -1 else end
            blank(offset, end)
            offset = end
            continue

        if source.startswith("/*", offset):
            end = source.find("*/", offset + 2)
            end = len(source) if end == -1 else end + 2
            blank(offset, end)
            offset = end
            continue

        raw_string = re.match(r'(?:u8|u|U|L)?R"([^ ()\\\t\r\n]{0,16})\(', source[offset:])
        if raw_string is not None:
            delimiter = raw_string.group(1)
            marker = ")" + delimiter + '"'
            end = source.find(marker, offset + raw_string.end())
            end = len(source) if end == -1 else end + len(marker)
            blank(offset, end)
            offset = end
            continue

        if source[offset] in "\"'":
            quote = source[offset]
            end = offset + 1
            while end < len(source):
                if source[end] == "\\":
                    end = min(end + 2, len(source))
                    continue
                if source[end] == quote:
                    end += 1
                    break
                end += 1
            if source[offset:end] != '"C"':
                blank(offset, end)
            offset = end
            continue

        offset += 1

    return "".join(result)


DRIVER_CODE = strip_cpp_comments_and_literals(DRIVER_SOURCE)
WDDM_DDI_CODE = strip_cpp_comments_and_literals(WDDM_DDI_SOURCE)
WDDM_DDI_HEADER_CODE = strip_cpp_comments_and_literals(WDDM_DDI_HEADER_SOURCE)
VIOGPU_SOURCE = VIOGPU_SOURCE_PATH.read_text(encoding="utf-8")
VIOGPU_HEADER_SOURCE = VIOGPU_HEADER_PATH.read_text(encoding="utf-8")
DOD_DRIVER_SOURCE = DOD_DRIVER_SOURCE_PATH.read_text(encoding="utf-8")
QUEUE_HEADER_SOURCE = QUEUE_HEADER_PATH.read_text(encoding="utf-8")
PCI_SOURCE = PCI_SOURCE_PATH.read_text(encoding="utf-8")
PCI_HEADER_SOURCE = PCI_HEADER_PATH.read_text(encoding="utf-8")
VIRTIO_HEADER_SOURCE = VIRTIO_HEADER_PATH.read_text(encoding="utf-8")
VIRTIO_COMMON_SOURCE = VIRTIO_COMMON_PATH.read_text(encoding="utf-8")
VIRTIO_MODERN_SOURCE = VIRTIO_MODERN_PATH.read_text(encoding="utf-8")
VIRTIO_LEGACY_SOURCE = VIRTIO_LEGACY_PATH.read_text(encoding="utf-8")
VIOGPU_CODE = strip_cpp_comments_and_literals(VIOGPU_SOURCE)
VIOGPU_HEADER_CODE = strip_cpp_comments_and_literals(VIOGPU_HEADER_SOURCE)
DOD_DRIVER_CODE = strip_cpp_comments_and_literals(DOD_DRIVER_SOURCE)
WIRE_HEADER_CODE = strip_cpp_comments_and_literals(WIRE_HEADER_PATH.read_text(encoding="utf-8"))
RESOURCE_HEADER_CODE = strip_cpp_comments_and_literals(RESOURCE_HEADER_PATH.read_text(encoding="utf-8"))
IDR_CODE = strip_cpp_comments_and_literals(IDR_SOURCE_PATH.read_text(encoding="utf-8"))
IDR_HEADER_CODE = strip_cpp_comments_and_literals(IDR_HEADER_PATH.read_text(encoding="utf-8"))
WDDM_ABI_HEADER_SOURCE = WDDM_ABI_HEADER_PATH.read_text(encoding="utf-8")
WDDM_ABI_HEADER_CODE = strip_cpp_comments_and_literals(WDDM_ABI_HEADER_SOURCE)
QUEUE_HEADER_CODE = strip_cpp_comments_and_literals(QUEUE_HEADER_SOURCE)
QUEUE_CODE = strip_cpp_comments_and_literals(QUEUE_SOURCE_PATH.read_text(encoding="utf-8"))
PCI_CODE = strip_cpp_comments_and_literals(PCI_SOURCE)
PCI_HEADER_CODE = strip_cpp_comments_and_literals(PCI_HEADER_SOURCE)
VIRTIO_HEADER_CODE = strip_cpp_comments_and_literals(VIRTIO_HEADER_SOURCE)
VIRTIO_COMMON_CODE = strip_cpp_comments_and_literals(VIRTIO_COMMON_SOURCE)
VIRTIO_MODERN_CODE = strip_cpp_comments_and_literals(VIRTIO_MODERN_SOURCE)
VIRTIO_LEGACY_CODE = strip_cpp_comments_and_literals(VIRTIO_LEGACY_SOURCE)


def fail(message: str) -> None:
    print(f"viogpuwddm contract failure: {message}", file=sys.stderr)
    raise SystemExit(1)


def function_body_span(name: str, source: Optional[str] = None) -> tuple[str, int, int]:
    if source is None:
        source = DRIVER_CODE

    matches = list(
        re.finditer(
            rf"\b{re.escape(name)}\s*\([^;{{}}]*?\)\s*(?:const\s*)?\{{",
            source,
            re.DOTALL,
        )
    )
    if len(matches) != 1:
        fail(f"expected one definition of {name}, found {len(matches)}")

    match = matches[0]
    start = match.end() - 1
    depth = 0
    for offset, character in enumerate(source[start:], start=start):
        if character == "{":
            depth += 1
        elif character == "}":
            depth -= 1
            if depth == 0:
                return source[start + 1 : offset], start + 1, offset

    fail(f"unterminated function {name}")
    return "", 0, 0


def function_body(name: str, source: Optional[str] = None) -> str:
    return function_body_span(name, source)[0]


def function_body_with_parameters(name: str, parameters: str, source: str) -> str:
    expected = compact_code(parameters)
    matches = [
        match
        for match in re.finditer(
            rf"\b{re.escape(name)}\s*\((?P<parameters>[^;{{}}]*?)\)\s*(?:const\s*)?\{{",
            source,
            re.DOTALL,
        )
        if compact_code(match.group("parameters")) == expected
    ]
    if len(matches) != 1:
        fail(f"expected one definition of {name}({parameters}), found {len(matches)}")

    start = matches[0].end() - 1
    depth = 0
    for offset, character in enumerate(source[start:], start=start):
        if character == "{":
            depth += 1
        elif character == "}":
            depth -= 1
            if depth == 0:
                return source[start + 1 : offset]

    fail(f"unterminated function {name}({parameters})")
    return ""


def compact_code(source: str) -> str:
    return re.sub(r"\s+", "", source)


def canonical_code(source: str) -> str:
    # Fold only adjacent, escape-free wide identifier literals emitted by the formatter.
    # Spelling, encoding, operators and counter indices remain part of the contract.
    pattern = r'\bL"([A-Za-z0-9_]*)"\s+L"([A-Za-z0-9_]*)"'
    while True:
        source, replacements = re.subn(pattern, r'L"\1\2"', source)
        if replacements == 0:
            break
    code = compact_code(source)
    code = re.sub(r"\bnullptr\b", "NULL", code)
    code = re.sub(r"\bfalse\b", "FALSE", code)
    code = re.sub(r"\btrue\b", "TRUE", code)
    code = re.sub(r"(?<![A-Za-z0-9_])(0[xX][0-9A-Fa-f]+|[0-9]+)[uU]\b", r"\1", code)
    return code


def is_failure_condition(condition: str, status: str) -> bool:
    condition = canonical_code(condition)
    escaped = re.escape(status)
    return any(
        re.fullmatch(pattern, condition) is not None
        for pattern in (
            rf"!NT_SUCCESS\({escaped}\)",
            rf"NT_SUCCESS\({escaped}\)==FALSE",
            rf"FALSE==NT_SUCCESS\({escaped}\)",
        )
    )


def is_success_condition(condition: str, status: str) -> bool:
    condition = canonical_code(condition)
    escaped = re.escape(status)
    return any(
        re.fullmatch(pattern, condition) is not None
        for pattern in (
            rf"NT_SUCCESS\({escaped}\)",
            rf"NT_SUCCESS\({escaped}\)!=FALSE",
            rf"FALSE!=NT_SUCCESS\({escaped}\)",
        )
    )


def is_equality_condition(condition: str, left: str, right: str) -> bool:
    condition = canonical_code(condition)
    return condition in (f"{left}=={right}", f"{right}=={left}")


def if_blocks(source: str) -> list[tuple[str, str, int, int]]:
    blocks: list[tuple[str, str, int, int]] = []
    for match in re.finditer(r"\bif\s*\(", source):
        condition_start = source.find("(", match.start())
        depth = 0
        condition_end = -1
        for offset in range(condition_start, len(source)):
            if source[offset] == "(":
                depth += 1
            elif source[offset] == ")":
                depth -= 1
                if depth == 0:
                    condition_end = offset
                    break
        if condition_end < 0:
            continue

        body_start = condition_end + 1
        while body_start < len(source) and source[body_start].isspace():
            body_start += 1
        if body_start >= len(source) or source[body_start] != "{":
            continue

        depth = 0
        body_end = -1
        for offset in range(body_start, len(source)):
            if source[offset] == "{":
                depth += 1
            elif source[offset] == "}":
                depth -= 1
                if depth == 0:
                    body_end = offset
                    break
        if body_end >= 0:
            blocks.append(
                (
                    source[condition_start + 1 : condition_end],
                    source[body_start + 1 : body_end],
                    match.start(),
                    body_end + 1,
                )
            )
    return blocks


def else_block_after(source: str, if_end: int) -> Optional[str]:
    match = re.match(r"\s*else\s*", source[if_end:])
    if match is None:
        return None
    body_start = if_end + match.end()
    if body_start >= len(source) or source[body_start] != "{":
        return None

    depth = 0
    for offset in range(body_start, len(source)):
        if source[offset] == "{":
            depth += 1
        elif source[offset] == "}":
            depth -= 1
            if depth == 0:
                return source[body_start + 1 : offset]
    return None


def require_order(code: str, fragments: tuple[str, ...], message: str) -> None:
    offsets = [code.find(fragment) for fragment in fragments]
    if min(offsets) < 0 or offsets != sorted(offsets):
        missing = [fragment for fragment, offset in zip(fragments, offsets) if offset < 0]
        fail(f"{message}; missing={missing}, offsets={offsets}")


def check_virtio_reset_contract() -> None:
    """Require a bounded, status-returning reset path without constraining legacy callers."""
    public_checked = set(
        re.findall(
            r"\bNTSTATUS\s+(virtio_[A-Za-z0-9_]*reset[A-Za-z0-9_]*)\s*\(",
            VIRTIO_HEADER_CODE,
        )
    )
    if not public_checked:
        fail("VirtIO must expose a checked NTSTATUS reset API")

    initialize = canonical_code(function_body("virtio_device_initialize", VIRTIO_COMMON_CODE))
    init_calls = re.findall(
        r"\b(virtio_[A-Za-z0-9_]*reset[A-Za-z0-9_]*)\s*\(\s*vdev\s*\)",
        initialize,
    )
    init_calls = [name for name in init_calls if name in public_checked]
    if len(init_calls) != 1:
        fail("virtio_device_initialize must use exactly one checked reset API")
    checked_name = init_calls[0]
    reset_assignment = f"status={checked_name}(vdev);"
    reset_failure = "if(!NT_SUCCESS(status)){returnstatus;}"
    acknowledge = "virtio_add_status(vdev,VIRTIO_CONFIG_S_ACKNOWLEDGE);"
    if (
        initialize.count(reset_assignment) != 1
        or initialize.count(reset_failure) != 1
        or initialize.find(reset_assignment) > initialize.find(reset_failure)
        or initialize.find(reset_failure) > initialize.find(acknowledge)
    ):
        fail("virtio_device_initialize must propagate checked reset failure before acknowledging the device")

    checked_definition = canonical_code(function_body(checked_name, VIRTIO_COMMON_CODE))
    if not re.search(r"\breturn(?:\s+|vdev->)", checked_definition):
        fail("checked VirtIO reset API must return a reset status")
    if not re.search(r"returnvdev->device->reset_checked\(vdev\);", checked_definition):
        fail("checked VirtIO reset API must expose the transport reset result")

    stop = canonical_code(function_body("VioGpuAdapter::StopNativeContextTransportLocked", VIOGPU_CODE))
    stop_calls = re.findall(
        r"\b(virtio_[A-Za-z0-9_]*reset[A-Za-z0-9_]*)\s*\(\s*&m_VioDev\s*\)",
        stop,
    )
    stop_calls = [name for name in stop_calls if name in public_checked]
    if len(stop_calls) != 1 or stop_calls[0] != checked_name:
        fail("native-context teardown must consume the same checked reset API")
    if stop.count(f"status={checked_name}(&m_VioDev);") != 1:
        fail("native-context teardown must consume checked reset status before queue teardown")

    for source, transport in (
        (VIRTIO_MODERN_CODE, "modern"),
        (VIRTIO_LEGACY_CODE, "legacy"),
    ):
        candidates = re.findall(
            rf"\b(?:static\s+)?NTSTATUS\s+([A-Za-z_][A-Za-z0-9_]*{transport}[A-Za-z0-9_]*reset[A-Za-z0-9_]*)\s*"
            rf"\(\s*VirtIODevice\s*\*\s*vdev\s*\)\s*\{{",
            source,
        )
        if len(candidates) != 1:
            fail(f"{transport} VirtIO transport must expose one checked bounded reset implementation")
        name = candidates[0]
        definition = canonical_code(function_body(name, source))
        poll_limits = re.findall(
            rf"#define\s+(VIRTIO_[A-Z0-9_]*{transport.upper()}[A-Z0-9_]*RESET_POLL_LIMIT)\s+([0-9]+U?)",
            source,
        )
        if len(poll_limits) != 1 or int(poll_limits[0][1].rstrip("U")) <= 0:
            fail(f"{transport} VirtIO reset must define one finite poll limit")
        poll_limit = poll_limits[0][0]
        loop = re.search(
            rf"for\(poll=0;poll<{re.escape(poll_limit)};\+\+poll\)\{{",
            definition,
        )
        if loop is None:
            fail(f"{name} must use a bounded reset poll loop")
        if definition.count("vdev_sleep(vdev,1);") != 1:
            fail(f"{name} must sleep once per unsuccessful reset poll")
        for result in ("STATUS_SUCCESS", "STATUS_DEVICE_NOT_CONNECTED", "STATUS_IO_TIMEOUT"):
            if definition.count(f"return{result};") != 1:
                fail(f"{name} must report {result} exactly once")
        if len(re.findall(rf"\.reset_checked\s*=\s*{re.escape(name)}\s*,", source)) != 1:
            fail(f"{transport} VirtIO ops must wire its checked reset callback")


def check_virtio_queue_allocation_cleanup() -> None:
    """Require modern queue setup to release every allocation on failure."""
    setup_body = function_body("vio_modern_setup_vq", VIRTIO_MODERN_CODE)
    setup = canonical_code(setup_body)
    allocation = "vq_addr=mem_alloc_nonpaged_block(vdev,heap_size);"
    allocation_offset = setup.find(allocation)
    allocation_failures = [
        canonical_code(body)
        for condition, body, start, _ in if_blocks(setup_body)
        if canonical_code(condition) == "vq_addr==NULL"
        and len(canonical_code(setup_body[:start])) > allocation_offset
    ]
    expected_failure = (
        "mem_free_contiguous_pages(vdev,info->queue);"
        "info->queue=NULL;"
        "returnSTATUS_INSUFFICIENT_RESOURCES;"
    )
    if allocation_offset < 0 or allocation_failures != [expected_failure]:
        fail("modern queue setup must release its contiguous ring when control-block allocation fails")

    shared_failure = (
        "mem_free_nonpaged_block(vdev,vq_addr);"
        "mem_free_contiguous_pages(vdev,info->queue);"
        "info->queue=NULL;"
        "returnstatus;"
    )
    if setup.count(shared_failure) != 1:
        fail("modern queue setup must clear the ring owner after every later setup failure")

    delete = canonical_code(function_body("vio_modern_del_vq", VIRTIO_MODERN_CODE))
    delete_release = (
        "mem_free_nonpaged_block(vdev,vq);"
        "mem_free_contiguous_pages(vdev,info->queue);"
        "info->queue=NULL;"
    )
    if delete.count(delete_release) != 1:
        fail("modern queue deletion must clear the ring owner after releasing both allocations")


def check_dod_reset_entrypoints() -> None:
    """Check reset callbacks before they dereference the replaceable adapter."""
    reset_state = canonical_code(VIOGPU_HEADER_CODE)
    reset_state_contract = (
        "enumVIOGPU_HARDWARE_RESET_STATE:LONG{"
        "VioGpuHardwareActive=0,VioGpuHardwareResetRequested,VioGpuHardwareRecovering,};"
    )
    if reset_state.count(reset_state_contract) != 1:
        fail("DOD reset state must expose exactly Active, ResetRequested, and Recovering")

    dpc = canonical_code(function_body("VioGpuDod::DpcRoutine", VIOGPU_CODE))
    dpc_acquire = dpc.find("if(ExAcquireRundownProtection(&m_HardwareOperations))")
    dpc_adapter = dpc.find("VioGpuAdapter*adapter=m_pHWDevice;", dpc_acquire)
    dpc_call = dpc.find("adapter->DpcRoutine(&m_DxgkInterface);", dpc_adapter)
    dpc_release = dpc.find("ExReleaseRundownProtection(&m_HardwareOperations);", dpc_call)
    dpc_software = dpc.find("if(!DrainNativeSoftwareSubmissionCompletionsFromDpc())", dpc_release)
    dpc_reset = dpc.find("RequestHardwareResetAtAnyIrql();", dpc_software)
    dpc_notify = dpc.find("m_DxgkInterface.DxgkCbNotifyDpc((HANDLE)m_DxgkInterface.DeviceHandle);", dpc_reset)
    if min(dpc_acquire, dpc_adapter, dpc_call, dpc_release, dpc_notify) < 0 or not (
        dpc_acquire < dpc_adapter < dpc_call < dpc_release < dpc_software < dpc_reset < dpc_notify
    ):
        fail("DpcRoutine must defer software fence retirement until after hardware dispatch and before notifying DxgK")
    if (
        dpc.count("ExAcquireRundownProtection(&m_HardwareOperations)") != 1
        or dpc.count("ExReleaseRundownProtection(&m_HardwareOperations);") != 1
        or dpc.count("adapter->DpcRoutine(&m_DxgkInterface);") != 1
        or "m_pHWDevice->DpcRoutine" in dpc
        or dpc.count("IsHardwareInterruptDispatchAllowed()") != 1
    ):
        fail("DpcRoutine must use one balanced protected hardware snapshot during active or recovery dispatch")

    interrupt = canonical_code(function_body("VioGpuDod::InterruptRoutine", VIOGPU_CODE))
    expected_interrupt_tail = (
        "VioGpuAdapter*adapter=m_pHWDevice;"
        "returnIsHardwareInterruptDispatchAllowed()&&adapter!=NULL?"
        "adapter->InterruptRoutine(&m_DxgkInterface,MessageNumber):FALSE;"
    )
    if not interrupt.endswith(expected_interrupt_tail) or interrupt.count("m_pHWDevice") != 1:
        fail("ISR wrapper must use one raw adapter snapshot only while active or recovering")

    reset = canonical_code(function_body("VioGpuDod::ResetDevice", VIOGPU_CODE))
    reset_gate = "InterlockedExchange(&m_HardwareResetState,VioGpuHardwareResetRequested);"
    reset_acquire = "ExAcquireRundownProtection(&m_HardwareOperations)"
    reset_release = "ExReleaseRundownProtection(&m_HardwareOperations);"
    reset_adapter = "VioGpuAdapter*adapter=m_pHWDevice;"
    reset_gate_offsets = [match.start() for match in re.finditer(re.escape(reset_gate), reset)]
    if (
        len(reset_gate_offsets) != 2
        or reset.count(reset_acquire) != 1
        or reset.count(reset_release) != 1
    ):
        fail("ResetDevice must publish before and after reset work and balance hardware rundown protection")
    reset_acquire_gate = (
        "if(KeGetCurrentIrql()<=DISPATCH_LEVEL&&"
        "ExAcquireRundownProtection(&m_HardwareOperations)){"
    )
    if reset.count(reset_acquire_gate) != 1:
        fail("ResetDevice must acquire nonpaged hardware rundown only at or below DISPATCH_LEVEL")
    reset_stages = (
        (reset_gate_offsets[0], "initial reset gate publication"),
        (reset.find(reset_acquire_gate), "IRQL and rundown gate"),
        (reset.find(reset_acquire), "hardware rundown acquire"),
        (reset.find(reset_adapter), "adapter snapshot"),
        (reset.find("adapter->ResetDevice();"), "adapter reset"),
        (reset_gate_offsets[1], "post-reset gate publication"),
        (reset.find(reset_release), "hardware rundown release"),
    )
    for (offset, description), (next_offset, next_description) in zip(reset_stages, reset_stages[1:]):
        if offset < 0 or next_offset < 0 or offset > next_offset:
            fail(f"ResetDevice must perform {description} before {next_description}")

    display = canonical_code(function_body("VioGpuDod::SystemDisplayEnable", VIOGPU_CODE))
    display_gate = "InterlockedExchange(&m_HardwareResetState,VioGpuHardwareResetRequested);"
    display_acquire = "ExAcquireRundownProtection(&m_HardwareOperations)"
    display_release = "ExReleaseRundownProtection(&m_HardwareOperations);"
    display_adapter = "VioGpuAdapter*adapter=m_pHWDevice;"
    display_gate_offsets = [match.start() for match in re.finditer(re.escape(display_gate), display)]
    if (
        len(display_gate_offsets) != 2
        or display.count(display_acquire) != 1
        or display.count(display_release) != 1
    ):
        fail("SystemDisplayEnable must publish before and after reset work and balance hardware rundown protection")
    if "KeGetCurrentIrql()!=PASSIVE_LEVEL" not in display:
        fail("SystemDisplayEnable must require PASSIVE_LEVEL before its hardware rundown acquire")
    first_return = display.find("return")
    if first_return >= 0 and display.find(display_gate) > first_return:
        fail("SystemDisplayEnable must publish its reset gate before every early return")
    display_stages = (
        (display_gate_offsets[0], "initial reset gate publication"),
        (display.find("if(KeGetCurrentIrql()!=PASSIVE_LEVEL)"), "IRQL gate"),
        (display.find(display_acquire), "hardware rundown acquire"),
        (display.find(display_adapter), "adapter snapshot"),
        (display.find("adapter->ResetToVgaMode()"), "VGA reset"),
        (display_gate_offsets[1], "post-reset gate publication"),
        (display.find(display_release), "hardware rundown release"),
    )
    for (offset, description), (next_offset, next_description) in zip(display_stages, display_stages[1:]):
        if offset < 0 or next_offset < 0 or offset > next_offset:
            fail(f"SystemDisplayEnable must perform {description} before {next_description}")


def check_adapter_line_interrupt_bitmap() -> None:
    """Require one read-and-ack and independent decoding of both line ISR bits."""
    require_integer_define(
        VIRTIO_HEADER_SOURCE,
        "VIRTIO_PCI_ISR_CONFIG",
        2,
        "VirtIO PCI ISR bitmap",
    )
    interrupt = canonical_code(function_body("VioGpuAdapter::InterruptRoutine", VIOGPU_CODE))
    reason_init = "ULONGintReason=0;"
    line_decode = (
        "UNREFERENCED_PARAMETER(MessageNumber);"
        "UCHARisrstat=virtio_read_isr_status(&m_VioDev);"
        "if((isrstat&1)!=0){intReason|=ISR_REASON_DISPLAY|ISR_REASON_CURSOR;}"
        "if((isrstat&VIRTIO_PCI_ISR_CONFIG)!=0){intReason|=ISR_REASON_CHANGE;}}"
    )
    serviced = "BOOLEANserviced=intReason!=0;"
    publish = "if(serviced){"
    returned = "returnserviced;"

    reason_offset = interrupt.find(reason_init)
    line_offset = interrupt.find(line_decode, reason_offset)
    serviced_offset = interrupt.find(serviced, line_offset)
    publish_offset = interrupt.find(publish, serviced_offset)
    return_offset = interrupt.rfind(returned)
    if (
        min(reason_offset, line_offset, serviced_offset, publish_offset, return_offset) < 0
        or not (reason_offset < line_offset < serviced_offset < publish_offset < return_offset)
        or serviced_offset != line_offset + len(line_decode)
    ):
        fail("line ISR must independently accumulate queue and configuration bits before deciding service")
    if (
        interrupt.count("virtio_read_isr_status(&m_VioDev)") != 1
        or interrupt.count(line_decode) != 1
        or interrupt.count(serviced) != 1
        or interrupt.count(publish) != 1
        or interrupt.count(returned) != 1
        or "switch(isrstat)" in interrupt
    ):
        fail("line ISR must read-and-ack once, decode a bitmap, and reject zero or unknown-only status")


def variable_write_offsets(source: str, expression: str) -> list[int]:
    """Find direct, compound, increment, and Rtl memory-helper writes."""
    target = re.escape(expression)
    assignment = rf"(?<![A-Za-z0-9_]){target}\s*(?:<<=|>>=|[+\-*/%&|^]=|=(?!=)|\+\+|--)"
    prefix_increment = rf"(?:\+\+|--)\s*{target}(?![A-Za-z0-9_])"
    memory_write = (
        rf"\bRtl(?:Zero|Copy|Move|Fill)Memory\s*\(\s*&\s*{target}"
        rf"(?![A-Za-z0-9_])"
    )
    return sorted(
        match.start()
        for pattern in (assignment, prefix_increment, memory_write)
        for match in re.finditer(pattern, source)
    )


def aliases_of(source: str, expression: str) -> set[str]:
    """Resolve simple local pointer/reference aliases used by lifecycle code."""
    aliases = {expression}
    while True:
        changed = False
        rhs = "|".join(re.escape(alias) for alias in sorted(aliases, key=len, reverse=True))
        pattern = rf"\b([A-Za-z_]\w*)\s*=\s*&?\s*(?:{rhs})(?![A-Za-z0-9_])\s*;"
        for match in re.finditer(pattern, source):
            alias = match.group(1)
            if alias not in aliases:
                aliases.add(alias)
                changed = True
        if not changed:
            return aliases


def method_call_offsets(source: str, receivers: set[str], method: str) -> list[int]:
    receiver = "|".join(re.escape(name) for name in sorted(receivers, key=len, reverse=True))
    return [
        match.start()
        for match in re.finditer(rf"(?<![A-Za-z0-9_])(?:{receiver})\s*(?:\.|->)\s*{re.escape(method)}\s*\(", source)
    ]


def top_level_control_transfers(source: str) -> list[tuple[str, int]]:
    """Return function-body return/goto tokens outside nested brace scopes."""
    transfers: list[tuple[str, int]] = []
    depth = 0
    for match in re.finditer(r"[{}]|\breturn\b|\bgoto\b", source):
        token = match.group(0)
        if token == "{":
            depth += 1
        elif token == "}":
            depth -= 1
        elif depth == 0:
            transfers.append((token, match.start()))
    return transfers


def require_single_final_return(body: str, expected: str, owner: str) -> None:
    transfers = top_level_control_transfers(body)
    if [token for token, _ in transfers] != ["return"] or not canonical_code(body).endswith(canonical_code(expected)):
        fail(f"{owner} must have only its required final top-level return")


def require_call_count(body: str, name: str, expected: int, owner: str) -> None:
    count = len(re.findall(rf"\b{re.escape(name)}\s*\(", body))
    if count != expected:
        fail(f"{owner} must call {name} exactly {expected} time(s), found {count}")


def require_integer_define(source: str, name: str, expected: int, owner: str) -> None:
    definitions = re.findall(
        rf"^[ \t]*#[ \t]*define[ \t]+{re.escape(name)}[ \t]+([^\r\n]+)$",
        source,
        re.MULTILINE,
    )
    if len(definitions) != 1:
        fail(f"{owner} must define {name} exactly once")

    value = definitions[0].strip()
    match = re.fullmatch(r"\(*\s*(0[xX][0-9a-fA-F]+|[0-9]+)(?:[uUlL]+)?\s*\)*", value)
    if match is None or int(match.group(1), 0) != expected:
        fail(f"{owner} must define {name} as {expected}, found {value}")


def require_alias_define(source: str, name: str, expected: str, owner: str) -> None:
    definitions = re.findall(
        rf"^[ \t]*#[ \t]*define[ \t]+{re.escape(name)}[ \t]+([^\r\n]+)$",
        source,
        re.MULTILINE,
    )
    if len(definitions) != 1 or compact_code(definitions[0]) != expected:
        fail(f"{owner} must define {name} only as {expected}")


def project_compile_sources(root: ET.Element, project: Path = PROJECT) -> dict[Path, str]:
    sources: dict[Path, str] = {}
    for element in root.findall(".//msbuild:ClCompile[@Include]", NAMESPACE):
        include = element.attrib["Include"].replace("\\", "/")
        path = (project.parent / include).resolve()
        if not path.is_file():
            fail(f"project ClCompile input does not exist: {include}")
        if path in sources:
            fail(f"project contains duplicate ClCompile input: {include}")
        sources[path] = strip_cpp_comments_and_literals(path.read_text(encoding="utf-8"))

    if not sources:
        fail("project contains no ClCompile inputs")
    return sources


def source_occurrences(sources: dict[Path, str], pattern: str) -> list[tuple[Path, int]]:
    return [
        (path, match.start())
        for path, source in sources.items()
        for match in re.finditer(pattern, source)
    ]


def check_driver_entry_gate() -> None:
    body = function_body("DriverEntry")
    normalized = re.sub(r"\s+", " ", body).strip()
    expected = (
        "PAGED_CODE(); "
        "return VioGpuWddmInitializeMiniport(driverObject, registryPath);"
    )
    if normalized != expected:
        fail("DriverEntry must contain only the exact full-miniport registration call")


def check_viogpudo_code_segment_contract() -> None:
    # MSVC treats code_seg() with no argument as a switch back to the default
    # .text section.  code_seg(push) alone only saves the surrounding PAGE
    # section, so both directives are required for these DISPATCH/DPC paths
    # and for readiness code that executes while holding a spin lock.
    push_default_pattern = re.compile(
        r"(?m)^[ \t]*#pragma[ \t]+code_seg[ \t]*\([ \t]*push[ \t]*\)[ \t]*$\r?\n"
        r"[ \t]*#pragma[ \t]+code_seg[ \t]*\([ \t]*\)[ \t]*$"
    )
    empty_default_pattern = re.compile(
        r"(?m)^[ \t]*#pragma[ \t]+code_seg[ \t]*\([ \t]*\)[ \t]*$"
    )
    pop_pattern = re.compile(
        r"(?m)^[ \t]*#pragma[ \t]+code_seg[ \t]*\([ \t]*pop[ \t]*\)[^\r\n]*$"
    )
    ranges = list(push_default_pattern.finditer(VIOGPU_SOURCE))
    if len(ranges) != 4 or len(list(empty_default_pattern.finditer(VIOGPU_SOURCE))) != 4:
        fail("viogpudo must declare exactly four explicit default-.text nonpaged code ranges")

    first_open, dod_readiness_open, dpc_open, adapter_readiness_open = ranges
    first_close = pop_pattern.search(VIOGPU_SOURCE, first_open.end())
    dod_readiness_close = pop_pattern.search(VIOGPU_SOURCE, dod_readiness_open.end())
    dpc_close = pop_pattern.search(VIOGPU_SOURCE, dpc_open.end())
    adapter_readiness_close = pop_pattern.search(VIOGPU_SOURCE, adapter_readiness_open.end())
    if (
        first_close is None
        or dod_readiness_close is None
        or dpc_close is None
        or adapter_readiness_close is None
        or not (
            first_close.start()
            < dod_readiness_open.start()
            < dod_readiness_close.start()
            < dpc_open.start()
            < dpc_close.start()
            < adapter_readiness_open.start()
            < adapter_readiness_close.start()
        )
    ):
        fail("viogpudo default-.text ranges must each close with the next code_seg(pop)")

    first_declaration = VIOGPU_CODE.find("BOOLEAN VioGpuDod::QueueNativeAhbOperation", first_open.end())
    _, _, first_last_end = function_body_span("VioGpuDod::AllocateNativeResourceId", VIOGPU_CODE)
    if (
        first_declaration < 0
        or not first_open.end() <= first_declaration < first_last_end < first_close.start()
        or VIOGPU_CODE[first_open.end() : first_declaration].strip()
        or VIOGPU_CODE[first_last_end + 1 : first_close.start()].strip()
    ):
        fail("the WDDM Native Context bridge must occupy the complete first default-.text range")
    for function_name in (
        "VioGpuDod::PrepareNativeSubmit",
        "VioGpuDod::RefreshNativeSubmit",
        "VioGpuDod::QueueNativeSubmit",
        "VioGpuDod::ReleaseNativeSubmitBuffer",
        "VioGpuDod::NotifyNativeSchedulerInterrupt",
        "VioGpuDod::QueueNativePassiveWork",
        "VioGpuDod::RequestWddmSubmissionDrainAtAnyIrql",
        "VioGpuDod::NativePassiveWorker",
        "VioGpuDod::AllocateNativeResourceId",
    ):
        _, function_start, function_end = function_body_span(function_name, VIOGPU_CODE)
        if not first_open.end() < function_start < function_end < first_close.start():
            fail(f"WDDM Native Context bridge routine must remain in default .text: {function_name}")

    readiness_annotation = "_IRQL_requires_max_(DISPATCH_LEVEL)"
    annotated_declaration = readiness_annotation + "BOOLEANQueryNativeContextReadiness("
    if canonical_code(VIOGPU_HEADER_CODE).count(annotated_declaration) != 2:
        fail("both Native Context readiness declarations must permit at most DISPATCH_LEVEL")
    for function_name, range_open, range_close in (
        ("VioGpuDod::QueryNativeContextReadiness", dod_readiness_open, dod_readiness_close),
        ("VioGpuAdapter::QueryNativeContextReadiness", adapter_readiness_open, adapter_readiness_close),
    ):
        _, function_start, function_end = function_body_span(function_name, VIOGPU_CODE)
        declaration_start = VIOGPU_CODE.find(f"BOOLEAN {function_name}", range_open.end(), function_start)
        if (
            declaration_start < 0
            or not range_open.end() < declaration_start < function_start < function_end < range_close.start()
            or canonical_code(VIOGPU_CODE[range_open.end() : declaration_start]) != readiness_annotation
            or VIOGPU_CODE[function_end + 1 : range_close.start()].strip()
        ):
            fail(f"{function_name} must exclusively occupy an annotated default-.text range")

    dpc_declaration = VIOGPU_CODE.find("static ULONG VioGpuReadSharedU32", dpc_open.end())
    _, _, dpc_last_end = function_body_span("VioGpuDod::SystemDisplayWrite", VIOGPU_CODE)
    dpc_prefix = VIOGPU_CODE[dpc_open.end() : dpc_declaration]
    if (
        dpc_declaration < 0
        or compact_code(dpc_prefix) != "#ifdefined(VIOGPU_NATIVE_CONTEXT)"
        or not dpc_open.end() < dpc_declaration < dpc_last_end < dpc_close.start()
        or VIOGPU_CODE[dpc_last_end + 1 : dpc_close.start()].strip()
    ):
        fail("the DPC/ISR bridge must occupy the complete second default-.text range")
    for function_name in (
        "VioGpuAdapter::FailNativeContextAtAnyIrql",
        "VioGpuDod::DpcRoutine",
        "VioGpuDod::InterruptRoutine",
        "VioGpuDod::ResetDevice",
        "VioGpuDod::SystemDisplayEnable",
        "VioGpuDod::SystemDisplayWrite",
    ):
        _, function_start, function_end = function_body_span(function_name, VIOGPU_CODE)
        if not dpc_open.end() < function_start < function_end < dpc_close.start():
            fail(f"DPC/ISR bridge routine must remain in default .text: {function_name}")


def check_arm64_workflow_contract() -> None:
    workflows = {
        "Native Context full-miniport": WORKFLOW_PATH,
        "product drivers": PRODUCT_WORKFLOW_PATH,
    }
    sources: dict[str, str] = {}
    if not WINDOWS_KIT_SCRIPT_PATH.is_file():
        fail(f"missing shared Windows SDK/WDK locator: {WINDOWS_KIT_SCRIPT_PATH}")
    kit_script = WINDOWS_KIT_SCRIPT_PATH.read_text(encoding="utf-8")
    required_toolchain_fragments = (
        "runs-on: windows-2022",
        "Locate preinstalled Windows SDK and WDK",
        ".github/scripts/locate-windows-kit.ps1",
    )
    for label, path in workflows.items():
        if not path.is_file():
            fail(f"missing {label} ARM64 workflow: {path}")
        source = path.read_text(encoding="utf-8")
        sources[label] = source
        for fragment in required_toolchain_fragments:
            if source.count(fragment) != 1:
                fail(
                    f"{label} workflow must discover and verify one preinstalled ARM64 "
                    f"Windows SDK/WDK: {fragment}"
                )

        if re.search(r"winget\s+install\s+--id\s+Microsoft\.Windows(?:SDK|WDK)", source, re.I):
            fail(f"{label} workflow must not install the runner's preinstalled Windows SDK/WDK")

        if r"Tools\x64\infverif.exe" in source:
            fail(f"{label} workflow must discover the versioned InfVerif.exe path")

        has_hdr_candidate = "name: viogpuwddm-arm64-hdr-candidate" in source
        expected_inf_checks = 2 if has_hdr_candidate else 1
        if (source.count("& $infverif /w /v") != expected_inf_checks or
                (has_hdr_candidate and
                 (source.count("& $infverif /w /v $inf\n") != 1 or
                  source.count("& $infverif /w /v $hdrInf\n") != 1))):
            fail(f"{label} workflow must validate each distinct Native Context INF exactly once")

    required_locator_fragments = (
        "Join-Path ${env:ProgramFiles(x86)} 'Windows Kits\\10'",
        "Join-Path ${env:ProgramFiles} 'Windows Kits\\10'",
        "$env:KitsRoot10",
        "Get-ChildItem -LiteralPath $includeRoot -Directory",
        "[version]$include.Name",
        "'km\\ntddk.h'",
        "'ntoskrnl.lib'",
        r"'\\km\\arm64\\'",
        "Sort-Object Version -Descending",
        "DROIDVM_KIT_VERSION",
        "INFVERIF_PATH",
    )
    for fragment in required_locator_fragments:
        if kit_script.count(fragment) < 1:
            fail(f"shared Windows SDK/WDK locator must contain {fragment!r}")
    if kit_script.count("'tracewpp.exe'") < 1:
        fail("shared Windows SDK/WDK locator must probe tracewpp in the selected version root")
    if kit_script.count("'InfVerif.exe'") < 2:
        fail("shared Windows SDK/WDK locator must probe InfVerif in both versioned and Tools roots")
    if "winget install" in kit_script.lower() or "Invoke-WebRequest" in kit_script:
        fail("shared Windows SDK/WDK locator must not install or download a kit")
    if kit_script.count("RequirePackagingTools") < 1:
        fail("shared Windows SDK/WDK locator must expose one packaging-tools switch")

    contract_platforms = re.findall(r"\bPlatform\s*=\s*'([^']+)'", sources["Native Context full-miniport"])
    product_platforms = re.findall(r"\bplat\s*=\s*'([^']+)'", sources["product drivers"])
    if not contract_platforms or set(contract_platforms) != {"ARM64"}:
        fail(f"full-miniport workflow driver projects must all target ARM64: {contract_platforms or ['none']}")
    if not product_platforms or set(product_platforms) != {"ARM64"}:
        fail(f"product workflow driver projects must all target ARM64: {product_platforms or ['none']}")
    if sources["Native Context full-miniport"].count("/p:Platform=ARM64") != 5:
        fail("the full WDDM contract, UMD, and opt-in test targets must be built explicitly for ARM64")
    experimental_workflow = sources["Native Context full-miniport"]
    if experimental_workflow.count("/p:VIOGPU_ADVANCED_COLOR=1") != 2 or "objhdr_win11_arm64/arm64/" not in experimental_workflow or \
            experimental_workflow.count("/p:VIOGPU_ADVANCED_COLOR=1 /p:VIOGPU_ADVANCED_COLOR_MPO3=1 /p:VIOGPU_ADVANCED_COLOR_CONNECTION_DDIS=1") != 1 or \
            "objhdrx_win11_arm64/arm64/" not in experimental_workflow:
        fail("the opt-in 2.3 candidate and its unpackaged experiments must each compile once into independent ARM64 trees")
    if experimental_workflow.count("Compile opt-in WDDM test implementations") != 1:
        fail("the full WDDM workflow must compile the opt-in test implementations exactly once")
    if experimental_workflow.count("/p:VIOGPU_WDDM_TEST_IMPLEMENTATIONS=1") != 2:
        fail("the opt-in WDDM workflow must compile both guarded UMD and KMD implementations")
    for fragment in (
        "/p:OutDir=\"$testOutDir\"",
        "/p:IntDir=\"$testOutDir\"",
        "$testUmdOutDir = [IO.Path]::GetFullPath('viogpu/viogpuwddm/objtest_umd_win11_arm64/arm64/')",
        "objtest_umd_win11_arm64/arm64/",
        "$testUmd = Join-Path $testUmdOutDir 'viogpud3d.dll'",
        "experimental UMD build did not produce",
        "Copy-Item -LiteralPath $testUmd -Destination (Join-Path $testOutDir 'viogpud3d.dll') -Force",
        "$testOutDir = [IO.Path]::GetFullPath('viogpu/viogpuwddm/objtest_win11_arm64/arm64/')",
        "objtest_win11_arm64/arm64/",
        "experimental WDDM build did not produce",
        "experimental WDDM output is missing the matching UMD",
    ):
        if experimental_workflow.count(fragment) != 1:
            fail(f"the opt-in WDDM workflow must isolate and verify its test output: {fragment}")
    for label, source in sources.items():
        if source.count("$reader.ReadUInt16() -ne 0xaa64") != 1:
            fail(f"{label} workflow must verify both Native Context PEs as ARM64")
        if source.count("$expectedExports = @('OpenAdapter', 'OpenAdapter10', 'OpenAdapter10_2')") != 1:
            fail(f"{label} workflow must verify the exact legacy D3D UMD exports")
        if source.count("$expectedExports += @('VioGpuVideoOpen', 'VioGpuVideoControl', 'VioGpuVideoAllocate', 'VioGpuVideoQueue', 'VioGpuVideoDequeue', 'VioGpuVideoCopy', 'VioGpuVideoStream', 'VioGpuVideoClose')") != 1:
            fail(f"{label} workflow must verify exactly eight explicit video bridge exports")

        for fragment in (
            "$exportNames = @(",
            "Compare-Object -ReferenceObject $expectedExports -DifferenceObject $exportNames",
            "$exportNames.Count -ne $expectedExports.Count",
        ):
            if source.count(fragment) != 1:
                fail(f"{label} workflow must parse and compare the exact UMD export table: {fragment}")
        if source.count("'legacy UMD shim must not export OpenAdapter12'") != 1:
            fail(f"{label} workflow must reject a D3D12 export from the legacy UMD shim")
        if source.count("Assert-Arm64Pe $driver") != 1 or source.count("Assert-Arm64Pe $umd") != 1:
            fail(f"{label} workflow must apply the AA64 gate to the SYS and D3D UMD DLL")
        for fragment in (
            "$sectionRows = @(",
            "$_.Name.StartsWith('.text', [System.StringComparison]::Ordinal)",
            "$requiredTextSymbols = @(",
            "'?SupportsNativeScanoutGeometry@VioGpuAdapter@@'",
            "'?SupportsNativeAhbPaging@VioGpuAdapter@@'",
            "$symbolLines.Count -eq 0 -and $symbol.MayInline",
            "'?QueryNativeContextReadiness@VioGpuDod@@'",
            "'?QueryNativeContextReadiness@VioGpuAdapter@@'",
            "'?NativeAhbRefreshCompleted@?A0x'",
            "'?RequestNativeAhbRefreshWork@VioGpuDod@@'",
            "'?DisarmCrtcVsyncTimer@VioGpuDod@@'",
            "'?RecordCrtcVblankDelivery@VioGpuDod@@'",
            "'?ReadCrtcVblankCadence@VioGpuDod@@'",
            "'?AllocateMemory@VioGpuBuf@@'",
            "'?FreeMemory@VioGpuBuf@@'",
            "$textSectionIds -notcontains $sectionId",
            "$tokens[-1] -notlike $symbol.Object",
        ):
            if source.count(fragment) != 1:
                fail(f"{label} workflow must prove DISPATCH routines are linked into default .text: {fragment}")
        for fragment in (
            "python viogpu/tests/native-ahb-release/ownership.py",
            "python viogpu/tests/native-ahb-release/run.py --negative-controls",
        ):
            if source.count(fragment) != 1:
                fail(f"{label} workflow must execute native AHB refresh ownership gates: {fragment}")
    if not PRESENT_DIAGNOSTIC_TEST_PATH.is_file():
        fail("Native Present diagnostic decoder fixture is missing")
    if sources["Native Context full-miniport"].count(
        ".install_scripts/test-viogpu-native-present-diagnostics.ps1"
    ) != 1:
        fail("full-miniport workflow must execute the Native Present diagnostic decoder fixture")
    if sources["Native Context full-miniport"].count("viogpu/viogpud3d/viogpud3d.vcxproj") != 2:
        fail("the full WDDM contract workflow must build the normal and opt-in ARM64 D3D UMD targets")
    if sources["product drivers"].count("viogpu/viogpud3d/viogpud3d.vcxproj") != 1:
        fail("the signed ARM64 product workflow must build the D3D UMD shim exactly once")
    if sources["product drivers"].count("viogpu/viogpuwddm/viogpuwddm.vcxproj") != 1:
        fail("the signed ARM64 product workflow must build the Native Context full miniport exactly once")
    if "viogpu/viogpudo/viogpudo.vcxproj" in sources["product drivers"]:
        fail("the signed ARM64 product workflow must not build a second display-only viogpu SYS")
    product_package = (
        "@{ n='viogpu'; root='viogpu/viogpuwddm'; "
        "bins=@('viogpuwddm.sys','viogpud3d.dll'); inf='viogpuwddm.inf' }"
    )
    if sources["product drivers"].count(product_package) != 1:
        fail("the signed ARM64 product workflow must stage one integrated viogpu SYS/D3D-UMD/INF package")
    if "n='viogpuwddm'" in sources["product drivers"]:
        fail("the signed ARM64 product workflow must not stage a second viogpuwddm package")
    for label, source in sources.items():
        for display_only_name in ("viogpudo.sys", "viogpudo.inf", "viogpudo.cat"):
            if display_only_name in source:
                fail(f"{label} workflow must not emit the retired display-only package {display_only_name}")
    product_debug_fragments = (
        "$nativeDebugRoot = 'viogpu/viogpuwddm/objfre_win11_arm64/arm64'",
        "$nativeDebugFiles = @('viogpuwddm.pdb', 'viogpuwddm.map')",
        "$debugSource = Join-Path $nativeDebugRoot $debugFile",
        'throw "Native Context product debug file is missing or empty: $debugSource"',
        "Copy-Item -LiteralPath $debugSource -Destination $dest -Force",
        "$mesaPdb = Join-Path $env:GITHUB_WORKSPACE 'mesa-umd/viogpud3d.pdb'",
        "Copy-Item -LiteralPath $mesaPdb -Destination $dest -Force",
        "throw 'Packaged Mesa UMD/PDB identity mismatch'",
    )
    for fragment in product_debug_fragments:
        if sources["product drivers"].count(fragment) != 1:
            fail(f"the signed ARM64 product workflow must stage exact-build debug evidence: {fragment}")
    product_version_fragments = (
        "$minor = 58640",
        '"DROIDVM_DRIVER_MINOR=$minor" | Out-File -FilePath $env:GITHUB_ENV',
        "[int]$env:DROIDVM_DRIVER_MINOR -ne 58640",
        'Native Context INF does not contain expected DriverVer $infVersion',
    )
    for fragment in product_version_fragments:
        if sources["product drivers"].count(fragment) != 1:
            fail(f"the signed ARM64 product workflow must enforce monotonic package versioning: {fragment}")
    if "fetch-depth: 0" in sources["product drivers"] or "git rev-list --count" in sources["product drivers"]:
        fail("the reserved DisplayID timing candidate must build from a depth-one checkout")


def check_d3d_umd_shim_contract() -> None:
    for path in (UMD_PROJECT, UMD_SOURCE_PATH, UMD_DEF_PATH, UMD_HEADER_PATH):
        if not path.is_file():
            fail(f"missing ARM64 D3D UMD shim input: {path}")

    source = UMD_SOURCE_PATH.read_text(encoding="utf-8")
    code = strip_cpp_comments_and_literals(source)
    if source.count("#include <windows.h>") != 1:
        fail("D3D UMD shim must use the Windows ABI declarations")
    header = UMD_HEADER_PATH.read_text(encoding="utf-8")
    if source.count('#include "d3dumddi_compat.h"') != 1:
        fail("D3D UMD shim must isolate the user-mode DDI declarations in its compatibility header")
    if header.count("#include <d3d10umddi.h>") != 1 or header.count("#include <d3d11.h>") != 1:
        fail("D3D UMD compatibility header must include the Windows D3D10/11 declarations exactly once")
    if "d3dkmddi.h" in header or "viogpuwddm" in header:
        fail("D3D UMD compatibility header must not depend on the kernel miniport implementation")

    signatures = {
        "OpenAdapter": "D3DDDIARG_OPENADAPTER",
        "OpenAdapter10": "D3D10DDIARG_OPENADAPTER",
        "OpenAdapter10_2": "D3D10DDIARG_OPENADAPTER",
    }
    for function_name, argument_type in signatures.items():
        signature = (
            rf'\bextern\s+"C"\s+HRESULT\s+APIENTRY\s+{function_name}\s*\('
            rf'\s*_Inout_\s+{argument_type}\s*\*\s*openData\s*\)'
        )
        if len(re.findall(signature, source)) != 1:
            fail(f"D3D UMD shim must expose one ABI-shaped {function_name} definition")

    if canonical_code(function_body("OpenAdapter", code)) != "UNREFERENCED_PARAMETER(openData);returnE_NOTIMPL;":
        fail("legacy D3D9 OpenAdapter must remain fail closed")
    if "returnOpenAdapter10Common(openData);" not in canonical_code(function_body("OpenAdapter10", code)):
        fail("OpenAdapter10 must route through the activation adapter contract")
    open10_2 = canonical_code(function_body("OpenAdapter10_2", code))
    for fragment in (
        "openData->pAdapterFuncs_2",
        "OpenAdapter10Common(openData)",
        "functions.pfnGetSupportedVersions=ActivationGetSupportedVersions",
        "functions.pfnGetCaps=ActivationGetCaps",
        "returnS_OK",
    ):
        if fragment not in open10_2:
            fail(f"OpenAdapter10_2 must publish the activation adapter table: {fragment}")
    if "OpenAdapter12" in source:
        fail("legacy WDDMv1 D3D UMD shim must not imply D3D12 support")
    create_device = canonical_code(function_body("ActivationCreateDevice", code))
    if "returnE_NOTIMPL" not in create_device:
        fail("activation-only D3D UMD must keep the product CreateDevice path fail closed")
    if source.count("#if defined(VIOGPU_WDDM_TEST_IMPLEMENTATIONS)") != 4:
        fail("D3D UMD test lifecycle/capability paths must use one explicit opt-in macro for each guarded block")
    calc_private_device_size = canonical_code(function_body("ActivationCalcPrivateDeviceSize", code))
    for fragment in (
        "returnsizeof(ACTIVATION_DEVICE);",
        "return0;",
    ):
        if fragment not in calc_private_device_size:
            fail(f"D3D UMD test lifecycle size gate is missing: {fragment}")
    for fragment in (
        "arguments==NULL||arguments->pDeviceFuncs==NULL||arguments->hDrvDevice.pDrvPrivate==NULL",
        "state->Signature=ACTIVATION_DEVICE_SIGNATURE;",
        "state->CallCount=0;",
        "state->LastCall=0;",
        "functions.pfnDraw=ActivationDraw;",
        "functions.pfnDrawIndexed=ActivationDrawIndexed;",
        "functions.pfnDrawInstanced=ActivationDrawInstanced;",
        "functions.pfnDrawIndexedInstanced=ActivationDrawIndexedInstanced;",
        "functions.pfnDrawAuto=ActivationDrawAuto;",
        "functions.pfnDynamicIABufferMapNoOverwrite=ActivationResourceMap;",
        "functions.pfnDynamicIABufferUnmap=ActivationResourceUnmap;",
        "functions.pfnDynamicConstantBufferMapDiscard=ActivationResourceMap;",
        "functions.pfnDynamicIABufferMapDiscard=ActivationResourceMap;",
        "functions.pfnDynamicConstantBufferUnmap=ActivationResourceUnmap;",
        "functions.pfnDynamicResourceMapDiscard=ActivationResourceMap;",
        "functions.pfnDynamicResourceUnmap=ActivationResourceUnmap;",
        "functions.pfnIaSetInputLayout=ActivationIaSetInputLayout;",
        "functions.pfnIaSetVertexBuffers=ActivationIaSetVertexBuffers;",
        "functions.pfnIaSetIndexBuffer=ActivationIaSetIndexBuffer;",
        "functions.pfnIaSetTopology=ActivationIaSetTopology;",
        "functions.pfnVsSetShader=ActivationVsSetShader;",
        "functions.pfnPsSetShader=ActivationPsSetShader;",
        "functions.pfnGsSetShader=ActivationGsSetShader;",
        "functions.pfnVsSetConstantBuffers=ActivationVsSetConstantBuffers;",
        "functions.pfnPsSetConstantBuffers=ActivationPsSetConstantBuffers;",
        "functions.pfnGsSetConstantBuffers=ActivationGsSetConstantBuffers;",
        "functions.pfnVsSetShaderResources=ActivationVsSetShaderResources;",
        "functions.pfnPsSetShaderResources=ActivationPsSetShaderResources;",
        "functions.pfnGsSetShaderResources=ActivationGsSetShaderResources;",
        "functions.pfnVsSetSamplers=ActivationVsSetSamplers;",
        "functions.pfnPsSetSamplers=ActivationPsSetSamplers;",
        "functions.pfnGsSetSamplers=ActivationGsSetSamplers;",
        "functions.pfnSetRenderTargets=ActivationSetRenderTargets;",
        "functions.pfnSetBlendState=ActivationSetBlendState;",
        "functions.pfnSetDepthStencilState=ActivationSetDepthStencilState;",
        "functions.pfnSetRasterizerState=ActivationSetRasterizerState;",
        "functions.pfnSetViewports=ActivationSetViewports;",
        "functions.pfnSetScissorRects=ActivationSetScissorRects;",
        "functions.pfnSetPredication=ActivationSetPredication;",
        "functions.pfnClearRenderTargetView=ActivationClearRenderTargetView;",
        "functions.pfnClearDepthStencilView=ActivationClearDepthStencilView;",
        "functions.pfnResourceCopyRegion=ActivationResourceCopyRegion;",
        "functions.pfnResourceCopy=ActivationResourceCopy;",
        "functions.pfnResourceUpdateSubresourceUP=ActivationResourceUpdateSubresourceUP;",
        "functions.pfnDefaultConstantBufferUpdateSubresourceUP=ActivationDefaultConstantBufferUpdateSubresourceUP;",
        "functions.pfnGenMips=ActivationGenerateMips;",
        "functions.pfnSoSetTargets=ActivationSetStreamOutputTargets;",
        "functions.pfnResourceResolveSubresource=ActivationResolveSubresource;",
        "functions.pfnResourceMap=ActivationResourceMap;",
        "functions.pfnResourceUnmap=ActivationResourceUnmap;",
        "functions.pfnStagingResourceMap=ActivationResourceMap;",
        "functions.pfnStagingResourceUnmap=ActivationResourceUnmap;",
        "functions.pfnSetTextFilterSize=ActivationSetTextFilterSize;",
        "functions.pfnDestroyDevice=ActivationDestroyDevice;",
        "functions.pfnCalcPrivateResourceSize=ActivationCalcPrivateResourceSize;",
        "functions.pfnCreateResource=ActivationCreateResource;",
        "functions.pfnDestroyResource=ActivationDestroyResource;",
        "functions.pfnFlush=ActivationFlush;",
        "functions.pfnResourceReadAfterWriteHazard=ActivationResourceReadAfterWriteHazard;",
        "functions.pfnResourceIsStagingBusy=ActivationResourceIsStagingBusy;",
        "functions.pfnShaderResourceViewReadAfterWriteHazard=ActivationShaderResourceViewReadAfterWriteHazard;",
        "functions.pfnRelocateDeviceFuncs=ActivationRelocateDeviceFuncs;",
        "returnS_OK;",
    ):
        if fragment not in create_device:
            fail(f"D3D UMD test lifecycle is missing guarded implementation fragment: {fragment}")
    destroy_device = canonical_code(function_body("ActivationDestroyDevice", code))
    if "state==NULL||state->Signature!=ACTIVATION_DEVICE_SIGNATURE" not in destroy_device:
        fail("D3D UMD test lifecycle destroy must validate its private record")
    for fragment in ("state->Signature=0;", "state->CallCount=0;", "state->LastCall=0;"):
        if fragment not in destroy_device:
            fail(f"D3D UMD test lifecycle destroy must clear its private record: {fragment}")
    deferred_record = canonical_code(function_body("ActivationRecordDeferredContextCall", code))
    for fragment in (
        "state==NULL||state->Signature!=ACTIVATION_DEFERRED_CONTEXT_SIGNATURE",
        "InterlockedExchange(&state->LastCall,static_cast<LONG>(call));",
        "InterlockedIncrement(&state->CallCount);",
    ):
        if fragment not in deferred_record:
            fail(f"D3D UMD test deferred-context call recorder is missing: {fragment}")
    deferred_size = canonical_code(function_body("ActivationCalcPrivateDeferredContextSize", code))
    for fragment in (
        "arguments==NULL||arguments->Flags!=0",
        "returnsizeof(ACTIVATION_DEFERRED_CONTEXT);",
        "return0;",
    ):
        if fragment not in deferred_size:
            fail(f"D3D UMD test deferred-context size gate is missing: {fragment}")
    deferred_create = canonical_code(function_body("ActivationCreateDeferredContext", code))
    for fragment in (
        "arguments==NULL||arguments->Flags!=0||arguments->hDrvContext.pDrvPrivate==NULL",
        "state->Signature=ACTIVATION_DEFERRED_CONTEXT_SIGNATURE;",
        "state->RuntimeCoreLayer=arguments->hRTCoreLayer;",
        "state->Flags=arguments->Flags;",
        "state->CallCount=0;",
        "state->LastCall=0;",
        "if(arguments->p11ContextFuncs!=NULL)",
        "functions->pfnCheckDeferredContextHandleSizes=ActivationCheckDeferredContextHandleSizes;",
        "functions->pfnCalcDeferredContextHandleSize=ActivationCalcDeferredContextHandleSize;",
        "functions->pfnCalcPrivateDeferredContextSize=ActivationCalcPrivateDeferredContextSize;",
        "functions->pfnCreateDeferredContext=ActivationCreateDeferredContext;",
        "functions->pfnAbandonCommandList=ActivationAbandonCommandList;",
        "functions->pfnCalcPrivateCommandListSize=ActivationCalcPrivateCommandListSize;",
        "functions->pfnCreateCommandList=ActivationCreateCommandList;",
        "functions->pfnCommandListExecute=ActivationCommandListExecute;",
        "functions->pfnDestroyCommandList=ActivationDestroyCommandList;",
        "functions->pfnRecycleCommandList=ActivationRecycleCommandList;",
        "functions->pfnRecycleCreateCommandList=ActivationRecycleCreateCommandList;",
        "functions->pfnRecycleCreateDeferredContext=ActivationRecycleCreateDeferredContext;",
        "functions->pfnRecycleDestroyCommandList=ActivationRecycleDestroyCommandList;",
        "ActivationRecordDeviceCall(device,ActivationCallCreateDeferredContext);",
    ):
        if fragment not in deferred_create:
            fail(f"D3D UMD test deferred-context creation is missing: {fragment}")
    abandon = canonical_code(function_body("ActivationAbandonCommandList", code))
    for fragment in (
        "state==NULL||state->Signature!=ACTIVATION_DEFERRED_CONTEXT_SIGNATURE",
        "state->Flags=0;",
        "ActivationRecordDeferredContextCall(device,ActivationCallAbandonCommandList);",
    ):
        if fragment not in abandon:
            fail(f"D3D UMD test deferred-context abandon is missing: {fragment}")
    recycle_deferred = canonical_code(function_body("ActivationRecycleCreateDeferredContext", code))
    for fragment in (
        "arguments==NULL||arguments->Flags!=0||arguments->hDrvContext.pDrvPrivate==NULL",
        "state->Signature=ACTIVATION_DEFERRED_CONTEXT_SIGNATURE;",
        "state->RuntimeCoreLayer=arguments->hRTCoreLayer;",
        "state->Flags=arguments->Flags;",
        "state->CallCount=0;",
        "state->LastCall=0;",
        "ActivationRecordDeviceCall(device,ActivationCallRecycleCreateDeferredContext);",
        "returnS_OK;",
    ):
        if fragment not in recycle_deferred:
            fail(f"D3D UMD test deferred-context recycle-create is missing: {fragment}")
    recycle_object = canonical_code(function_body("ActivationRecycleObject", code))
    for fragment in (
        "state==NULL||state->Signature!=signature",
        "state->RuntimeHandle=NULL;",
    ):
        if fragment not in recycle_object:
            fail(f"D3D UMD test recycle owner is missing: {fragment}")
    recycle_command_list = canonical_code(function_body("ActivationRecycleCommandList", code))
    if "ActivationRecycleObject(commandList.pDrvPrivate,ACTIVATION_COMMAND_LIST_SIGNATURE);" not in recycle_command_list:
        fail("D3D UMD test command-list recycle must retain its private allocation")
    recycle_create_command_list = canonical_code(function_body("ActivationRecycleCreateCommandList", code))
    for fragment in (
        "arguments==NULL||commandList.pDrvPrivate==NULL||runtimeCommandList.handle==NULL",
        "ActivationInitializeObject(commandList.pDrvPrivate,runtimeCommandList.handle,ACTIVATION_COMMAND_LIST_SIGNATURE);",
        "ActivationRecordDeviceCall(device,ActivationCallRecycleCreateCommandList);",
        "returnS_OK;",
    ):
        if fragment not in recycle_create_command_list:
            fail(f"D3D UMD test command-list recycle-create is missing: {fragment}")
    recycle_destroy_command_list = canonical_code(function_body("ActivationRecycleDestroyCommandList", code))
    if "ActivationRecycleObject(commandList.pDrvPrivate,ACTIVATION_COMMAND_LIST_SIGNATURE);" not in recycle_destroy_command_list:
        fail("D3D UMD test command-list recycle-destroy must retain its private allocation")
    handle_sizes = canonical_code(function_body("ActivationCheckDeferredContextHandleSizes", code))
    for fragment in (
        "if(handleSizeArray!=NULL){*handleSizeArray=0;}",
        "ActivationRecordDeviceCall(device,ActivationCallCheckDeferredContextHandleSizes);",
    ):
        if fragment not in handle_sizes:
            fail(f"D3D UMD test deferred handle-size query is missing: {fragment}")
    handle_size = canonical_code(function_body("ActivationCalcDeferredContextHandleSize", code))
    for fragment in (
        "ActivationRecordDeviceCall(device,ActivationCallCalcDeferredContextHandleSize);",
        "return0;",
    ):
        if fragment not in handle_size:
            fail(f"D3D UMD test deferred handle-size calculation is missing: {fragment}")
    resource_size = canonical_code(function_body("ActivationCalcPrivateResourceSize", code))
    if "returnsizeof(ACTIVATION_RESOURCE);" not in resource_size:
        fail("D3D UMD test resource lifecycle size gate is missing")
    resource_create = canonical_code(function_body("ActivationCreateResource", code))
    for fragment in (
        "arguments==NULL||arguments->pMipInfoList==NULL||arguments->MipLevels==0||arguments->ArraySize==0||resource.pDrvPrivate==NULL||runtimeResource.handle==NULL",
        "state->Signature=ACTIVATION_RESOURCE_SIGNATURE;",
        "state->RuntimeResource=runtimeResource;",
    ):
        if fragment not in resource_create:
            fail(f"D3D UMD test resource creation is missing guarded implementation fragment: {fragment}")
    resource_destroy = canonical_code(function_body("ActivationDestroyResource", code))
    if "state==NULL||state->Signature!=ACTIVATION_RESOURCE_SIGNATURE" not in resource_destroy:
        fail("D3D UMD test resource destroy must validate its private record")
    for fragment in ("state->Signature=0;", "state->RuntimeResource.handle=NULL;"):
        if fragment not in resource_destroy:
            fail(f"D3D UMD test resource destroy must clear its private record: {fragment}")
    d3d11_resource_size = canonical_code(function_body("ActivationCalcPrivateResourceSize11", code))
    if "returnsizeof(ACTIVATION_RESOURCE);" not in d3d11_resource_size:
        fail("D3D11 UMD test resource lifecycle size gate is missing")
    d3d11_resource_create = canonical_code(function_body("ActivationCreateResource11", code))
    for fragment in (
        "arguments==NULL||arguments->pMipInfoList==NULL||arguments->MipLevels==0||arguments->ArraySize==0||resource.pDrvPrivate==NULL||runtimeResource.handle==NULL",
        "state->Signature=ACTIVATION_RESOURCE_SIGNATURE;",
        "state->RuntimeResource=runtimeResource;",
    ):
        if fragment not in d3d11_resource_create:
            fail(f"D3D11 UMD test resource creation is missing guarded implementation fragment: {fragment}")
    d3d11_object_wrappers = (
        ("ActivationCalcPrivateShaderResourceViewSize11", "returnsizeof(ACTIVATION_OBJECT);"),
        ("ActivationCalcPrivateDepthStencilViewSize11", "returnsizeof(ACTIVATION_OBJECT);"),
        ("ActivationCalcPrivateBlendStateSize11", "returnsizeof(ACTIVATION_OBJECT);"),
        ("ActivationCalcPrivateGeometryShaderWithStreamOutput11", "returnsizeof(ACTIVATION_OBJECT);"),
    )
    for callback, fragment in d3d11_object_wrappers:
        if fragment not in canonical_code(function_body(callback, code)):
            fail(f"D3D11 UMD test object size callback is missing: {callback}")
    d3d11_create_wrappers = (
        ("ActivationCreateShaderResourceView11", "ActivationInitializeObject(view.pDrvPrivate,runtimeView.handle,ACTIVATION_SHADER_VIEW_SIGNATURE);"),
        ("ActivationCreateDepthStencilView11", "ActivationInitializeObject(view.pDrvPrivate,runtimeView.handle,ACTIVATION_DEPTH_STENCIL_VIEW_SIGNATURE);"),
        ("ActivationCreateBlendState11", "ActivationInitializeObject(state.pDrvPrivate,runtimeState.handle,ACTIVATION_BLEND_STATE_SIGNATURE);"),
        ("ActivationCreateGeometryShaderWithStreamOutput11", "ActivationCreateShader(shader,runtimeShader);"),
    )
    for callback, fragment in d3d11_create_wrappers:
        if fragment not in canonical_code(function_body(callback, code)):
            fail(f"D3D11 UMD test object creation callback is missing: {callback}")
    create_device_fragments = (
        "functions.pfnCalcPrivateOpenedResourceSize=ActivationCalcPrivateOpenedResourceSize;",
        "functions.pfnOpenResource=ActivationOpenResource;",
        "functions.pfnCalcPrivateQuerySize=ActivationCalcPrivateQuerySize;",
        "functions.pfnCreateQuery=ActivationCreateQuery;",
        "functions.pfnDestroyQuery=ActivationDestroyQuery;",
        "functions.pfnQueryBegin=ActivationQueryBegin;",
        "functions.pfnQueryEnd=ActivationQueryEnd;",
        "functions.pfnQueryGetData=ActivationQueryGetData;",
        "functions.pfnCheckCounterInfo=ActivationCheckCounterInfo;",
        "functions.pfnCheckCounter=ActivationCheckCounter;",
        "functions.pfnCheckFormatSupport=ActivationCheckFormatSupport;",
        "functions.pfnCheckMultisampleQualityLevels=ActivationCheckMultisampleQualityLevels;",
        "functions.pfnCalcPrivateElementLayoutSize=ActivationCalcPrivateElementLayoutSize;",
        "functions.pfnCreateElementLayout=ActivationCreateElementLayout;",
        "functions.pfnDestroyElementLayout=ActivationDestroyElementLayout;",
        "functions.pfnCalcPrivateSamplerSize=ActivationCalcPrivateSamplerSize;",
        "functions.pfnCreateSampler=ActivationCreateSampler;",
        "functions.pfnDestroySampler=ActivationDestroySampler;",
        "functions.pfnCalcPrivateShaderSize=ActivationCalcPrivateShaderSize;",
        "functions.pfnCreateVertexShader=ActivationCreateVertexShader;",
        "functions.pfnCreateGeometryShader=ActivationCreateGeometryShader;",
        "functions.pfnCreatePixelShader=ActivationCreatePixelShader;",
        "functions.pfnCalcPrivateGeometryShaderWithStreamOutput=ActivationCalcPrivateGeometryShaderWithStreamOutput;",
        "functions.pfnCreateGeometryShaderWithStreamOutput=ActivationCreateGeometryShaderWithStreamOutput;",
        "functions.pfnDestroyShader=ActivationDestroyShader;",
        "functions.pfnCalcPrivateShaderResourceViewSize=ActivationCalcPrivateShaderResourceViewSize;",
        "functions.pfnCreateShaderResourceView=ActivationCreateShaderResourceView;",
        "functions.pfnDestroyShaderResourceView=ActivationDestroyShaderResourceView;",
        "functions.pfnCalcPrivateRenderTargetViewSize=ActivationCalcPrivateRenderTargetViewSize;",
        "functions.pfnCreateRenderTargetView=ActivationCreateRenderTargetView;",
        "functions.pfnDestroyRenderTargetView=ActivationDestroyRenderTargetView;",
        "functions.pfnCalcPrivateDepthStencilViewSize=ActivationCalcPrivateDepthStencilViewSize;",
        "functions.pfnCreateDepthStencilView=ActivationCreateDepthStencilView;",
        "functions.pfnDestroyDepthStencilView=ActivationDestroyDepthStencilView;",
        "functions.pfnCalcPrivateBlendStateSize=ActivationCalcPrivateBlendStateSize;",
        "functions.pfnCreateBlendState=ActivationCreateBlendState;",
        "functions.pfnDestroyBlendState=ActivationDestroyBlendState;",
        "functions.pfnCalcPrivateDepthStencilStateSize=ActivationCalcPrivateDepthStencilStateSize;",
        "functions.pfnCreateDepthStencilState=ActivationCreateDepthStencilState;",
        "functions.pfnDestroyDepthStencilState=ActivationDestroyDepthStencilState;",
        "functions.pfnCalcPrivateRasterizerStateSize=ActivationCalcPrivateRasterizerStateSize;",
        "functions.pfnCreateRasterizerState=ActivationCreateRasterizerState;",
        "functions.pfnDestroyRasterizerState=ActivationDestroyRasterizerState;",
    )
    for fragment in create_device_fragments:
        if fragment not in create_device:
            fail(f"D3D UMD test device table is missing guarded callback: {fragment}")
    d3d11_fragments = (
        "arguments->Interface==D3D11_0_DDI_INTERFACE_VERSION&&arguments->p11DeviceFuncs!=NULL",
        "ZeroMemory(functions11,sizeof(*functions11));",
        "functions11->pfnDefaultConstantBufferUpdateSubresourceUP=ActivationDefaultConstantBufferUpdateSubresourceUP;",
        "functions11->pfnVsSetConstantBuffers=ActivationVsSetConstantBuffers;",
        "functions11->pfnPsSetShaderResources=ActivationPsSetShaderResources;",
        "functions11->pfnPsSetShader=ActivationPsSetShader;",
        "functions11->pfnPsSetSamplers=ActivationPsSetSamplers;",
        "functions11->pfnVsSetShader=ActivationVsSetShader;",
        "functions11->pfnDrawIndexed=ActivationDrawIndexed;",
        "functions11->pfnDraw=ActivationDraw;",
        "functions11->pfnDynamicIABufferMapNoOverwrite=ActivationResourceMap;",
        "functions11->pfnDynamicIABufferUnmap=ActivationResourceUnmap;",
        "functions11->pfnDynamicConstantBufferMapDiscard=ActivationResourceMap;",
        "functions11->pfnDynamicIABufferMapDiscard=ActivationResourceMap;",
        "functions11->pfnDynamicConstantBufferUnmap=ActivationResourceUnmap;",
        "functions11->pfnPsSetConstantBuffers=ActivationPsSetConstantBuffers;",
        "functions11->pfnIaSetInputLayout=ActivationIaSetInputLayout;",
        "functions11->pfnIaSetVertexBuffers=ActivationIaSetVertexBuffers;",
        "functions11->pfnIaSetIndexBuffer=ActivationIaSetIndexBuffer;",
        "functions11->pfnDrawIndexedInstanced=ActivationDrawIndexedInstanced;",
        "functions11->pfnDrawInstanced=ActivationDrawInstanced;",
        "functions11->pfnDynamicResourceMapDiscard=ActivationResourceMap;",
        "functions11->pfnDynamicResourceUnmap=ActivationResourceUnmap;",
        "functions11->pfnGsSetConstantBuffers=ActivationGsSetConstantBuffers;",
        "functions11->pfnGsSetShader=ActivationGsSetShader;",
        "functions11->pfnIaSetTopology=ActivationIaSetTopology;",
        "functions11->pfnStagingResourceMap=ActivationResourceMap;",
        "functions11->pfnStagingResourceUnmap=ActivationResourceUnmap;",
        "functions11->pfnVsSetShaderResources=ActivationVsSetShaderResources;",
        "functions11->pfnVsSetSamplers=ActivationVsSetSamplers;",
        "functions11->pfnGsSetShaderResources=ActivationGsSetShaderResources;",
        "functions11->pfnGsSetSamplers=ActivationGsSetSamplers;",
        "functions11->pfnSetRenderTargets=ActivationSetRenderTargets11;",
        "functions11->pfnShaderResourceViewReadAfterWriteHazard=ActivationShaderResourceViewReadAfterWriteHazard;",
        "functions11->pfnResourceReadAfterWriteHazard=ActivationResourceReadAfterWriteHazard;",
        "functions11->pfnSetBlendState=ActivationSetBlendState;",
        "functions11->pfnSetDepthStencilState=ActivationSetDepthStencilState;",
        "functions11->pfnSetRasterizerState=ActivationSetRasterizerState;",
        "functions11->pfnQueryEnd=ActivationQueryEnd;",
        "functions11->pfnQueryBegin=ActivationQueryBegin;",
        "functions11->pfnResourceCopyRegion=ActivationResourceCopyRegion;",
        "functions11->pfnResourceUpdateSubresourceUP=ActivationResourceUpdateSubresourceUP;",
        "functions11->pfnSoSetTargets=ActivationSetStreamOutputTargets;",
        "functions11->pfnDrawAuto=ActivationDrawAuto;",
        "functions11->pfnSetViewports=ActivationSetViewports;",
        "functions11->pfnSetScissorRects=ActivationSetScissorRects;",
        "functions11->pfnClearRenderTargetView=ActivationClearRenderTargetView;",
        "functions11->pfnClearDepthStencilView=ActivationClearDepthStencilView;",
        "functions11->pfnSetPredication=ActivationSetPredication;",
        "functions11->pfnQueryGetData=ActivationQueryGetData;",
        "functions11->pfnFlush=ActivationFlush;",
        "functions11->pfnGenMips=ActivationGenerateMips;",
        "functions11->pfnResourceCopy=ActivationResourceCopy;",
        "functions11->pfnResourceResolveSubresource=ActivationResolveSubresource;",
        "functions11->pfnResourceMap=ActivationResourceMap;",
        "functions11->pfnResourceUnmap=ActivationResourceUnmap;",
        "functions11->pfnResourceIsStagingBusy=ActivationResourceIsStagingBusy;",
        "functions11->pfnRelocateDeviceFuncs=ActivationRelocateDeviceFuncs11;",
        "functions11->pfnCalcPrivateResourceSize=ActivationCalcPrivateResourceSize11;",
        "functions11->pfnCalcPrivateOpenedResourceSize=ActivationCalcPrivateOpenedResourceSize;",
        "functions11->pfnCreateResource=ActivationCreateResource11;",
        "functions11->pfnOpenResource=ActivationOpenResource;",
        "functions11->pfnDestroyResource=ActivationDestroyResource;",
        "functions11->pfnCalcPrivateShaderResourceViewSize=ActivationCalcPrivateShaderResourceViewSize11;",
        "functions11->pfnCreateShaderResourceView=ActivationCreateShaderResourceView11;",
        "functions11->pfnDestroyShaderResourceView=ActivationDestroyShaderResourceView;",
        "functions11->pfnCalcPrivateRenderTargetViewSize=ActivationCalcPrivateRenderTargetViewSize;",
        "functions11->pfnCreateRenderTargetView=ActivationCreateRenderTargetView;",
        "functions11->pfnDestroyRenderTargetView=ActivationDestroyRenderTargetView;",
        "functions11->pfnCalcPrivateDepthStencilViewSize=ActivationCalcPrivateDepthStencilViewSize11;",
        "functions11->pfnCreateDepthStencilView=ActivationCreateDepthStencilView11;",
        "functions11->pfnDestroyDepthStencilView=ActivationDestroyDepthStencilView;",
        "functions11->pfnCalcPrivateElementLayoutSize=ActivationCalcPrivateElementLayoutSize;",
        "functions11->pfnCreateElementLayout=ActivationCreateElementLayout;",
        "functions11->pfnDestroyElementLayout=ActivationDestroyElementLayout;",
        "functions11->pfnCalcPrivateBlendStateSize=ActivationCalcPrivateBlendStateSize11;",
        "functions11->pfnCreateBlendState=ActivationCreateBlendState11;",
        "functions11->pfnDestroyBlendState=ActivationDestroyBlendState;",
        "functions11->pfnCalcPrivateDepthStencilStateSize=ActivationCalcPrivateDepthStencilStateSize;",
        "functions11->pfnCreateDepthStencilState=ActivationCreateDepthStencilState;",
        "functions11->pfnDestroyDepthStencilState=ActivationDestroyDepthStencilState;",
        "functions11->pfnCalcPrivateRasterizerStateSize=ActivationCalcPrivateRasterizerStateSize;",
        "functions11->pfnCreateRasterizerState=ActivationCreateRasterizerState;",
        "functions11->pfnDestroyRasterizerState=ActivationDestroyRasterizerState;",
        "functions11->pfnCalcPrivateShaderSize=ActivationCalcPrivateShaderSize;",
        "functions11->pfnCreateVertexShader=ActivationCreateVertexShader;",
        "functions11->pfnCreateGeometryShader=ActivationCreateGeometryShader;",
        "functions11->pfnCreatePixelShader=ActivationCreatePixelShader;",
        "functions11->pfnCalcPrivateGeometryShaderWithStreamOutput=ActivationCalcPrivateGeometryShaderWithStreamOutput11;",
        "functions11->pfnCreateGeometryShaderWithStreamOutput=ActivationCreateGeometryShaderWithStreamOutput11;",
        "functions11->pfnDestroyShader=ActivationDestroyShader;",
        "functions11->pfnCalcPrivateSamplerSize=ActivationCalcPrivateSamplerSize;",
        "functions11->pfnCreateSampler=ActivationCreateSampler;",
        "functions11->pfnDestroySampler=ActivationDestroySampler;",
        "functions11->pfnCalcPrivateQuerySize=ActivationCalcPrivateQuerySize;",
        "functions11->pfnCreateQuery=ActivationCreateQuery;",
        "functions11->pfnDestroyQuery=ActivationDestroyQuery;",
        "functions11->pfnCheckFormatSupport=ActivationCheckFormatSupport;",
        "functions11->pfnCheckMultisampleQualityLevels=ActivationCheckMultisampleQualityLevels;",
        "functions11->pfnCheckCounterInfo=ActivationCheckCounterInfo;",
        "functions11->pfnCheckCounter=ActivationCheckCounter;",
        "functions11->pfnDestroyDevice=ActivationDestroyDevice;",
        "functions11->pfnSetTextFilterSize=ActivationSetTextFilterSize;",
        "functions11->pfnResourceConvert=ActivationResourceCopy;",
        "functions11->pfnResourceConvertRegion=ActivationResourceCopyRegion;",
        "functions11->pfnVsSetShaderWithIfaces=ActivationVsSetShaderWithIfaces;",
        "functions11->pfnPsSetShaderWithIfaces=ActivationPsSetShaderWithIfaces;",
        "functions11->pfnGsSetShaderWithIfaces=ActivationGsSetShaderWithIfaces;",
        "functions11->pfnCreateComputeShader=ActivationCreateComputeShader;",
        "functions11->pfnCsSetShader=ActivationCsSetShader;",
        "functions11->pfnCsSetShaderWithIfaces=ActivationCsSetShaderWithIfaces;",
        "functions11->pfnCsSetShaderResources=ActivationCsSetShaderResources;",
        "functions11->pfnCsSetSamplers=ActivationCsSetSamplers;",
        "functions11->pfnCsSetConstantBuffers=ActivationCsSetConstantBuffers;",
        "functions11->pfnHsSetShaderResources=ActivationHsSetShaderResources;",
        "functions11->pfnHsSetShader=ActivationHsSetShader;",
        "functions11->pfnHsSetShaderWithIfaces=ActivationHsSetShaderWithIfaces;",
        "functions11->pfnHsSetSamplers=ActivationHsSetSamplers;",
        "functions11->pfnHsSetConstantBuffers=ActivationHsSetConstantBuffers;",
        "functions11->pfnDsSetShaderResources=ActivationDsSetShaderResources;",
        "functions11->pfnDsSetShader=ActivationDsSetShader;",
        "functions11->pfnDsSetShaderWithIfaces=ActivationDsSetShaderWithIfaces;",
        "functions11->pfnDsSetSamplers=ActivationDsSetSamplers;",
        "functions11->pfnDsSetConstantBuffers=ActivationDsSetConstantBuffers;",
        "functions11->pfnCreateHullShader=ActivationCreateHullShader;",
        "functions11->pfnCreateDomainShader=ActivationCreateDomainShader;",
        "functions11->pfnCalcPrivateTessellationShaderSize=ActivationCalcPrivateTessellationShaderSize;",
        "functions11->pfnCalcPrivateUnorderedAccessViewSize=ActivationCalcPrivateUnorderedAccessViewSize;",
        "functions11->pfnCreateUnorderedAccessView=ActivationCreateUnorderedAccessView;",
        "functions11->pfnDestroyUnorderedAccessView=ActivationDestroyUnorderedAccessView;",
        "functions11->pfnClearUnorderedAccessViewUint=ActivationClearUnorderedAccessViewUint;",
        "functions11->pfnClearUnorderedAccessViewFloat=ActivationClearUnorderedAccessViewFloat;",
        "functions11->pfnCsSetUnorderedAccessViews=ActivationCsSetUnorderedAccessViews;",
        "functions11->pfnResourceConvert=ActivationResourceCopy;",
        "functions11->pfnResourceConvertRegion=ActivationResourceCopyRegion;",
        "functions11->pfnDispatch=ActivationDispatch;",
        "functions11->pfnDispatchIndirect=ActivationDispatchIndirect;",
        "functions11->pfnDrawIndexedInstancedIndirect=ActivationDrawIndexedInstancedIndirect;",
        "functions11->pfnDrawInstancedIndirect=ActivationDrawInstancedIndirect;",
        "functions11->pfnSetResourceMinLOD=ActivationSetResourceMinLOD;",
        "functions11->pfnCopyStructureCount=ActivationCopyStructureCount;",
        "functions11->pfnCommandListExecute=ActivationCommandListExecute;",
        "functions11->pfnCalcPrivateCommandListSize=ActivationCalcPrivateCommandListSize;",
        "functions11->pfnCreateCommandList=ActivationCreateCommandList;",
        "functions11->pfnDestroyCommandList=ActivationDestroyCommandList;",
        "functions11->pfnCheckDeferredContextHandleSizes=ActivationCheckDeferredContextHandleSizes;",
        "functions11->pfnCalcDeferredContextHandleSize=ActivationCalcDeferredContextHandleSize;",
        "functions11->pfnCalcPrivateDeferredContextSize=ActivationCalcPrivateDeferredContextSize;",
        "functions11->pfnCreateDeferredContext=ActivationCreateDeferredContext;",
        "functions11->pfnAbandonCommandList=ActivationAbandonCommandList;",
        "functions11->pfnRecycleCommandList=ActivationRecycleCommandList;",
        "functions11->pfnRecycleCreateCommandList=ActivationRecycleCreateCommandList;",
        "functions11->pfnRecycleCreateDeferredContext=ActivationRecycleCreateDeferredContext;",
        "functions11->pfnRecycleDestroyCommandList=ActivationRecycleDestroyCommandList;",
    )
    for fragment in d3d11_fragments:
        if fragment not in create_device:
            fail(f"D3D UMD test D3D11 table is missing guarded callback: {fragment}")
    object_helper = canonical_code(function_body("ActivationInitializeObject", code))
    for fragment in (
        "if(privateData==NULL||runtimeHandle==NULL){return;}",
        "state->Signature=signature;",
        "state->RuntimeHandle=runtimeHandle;",
    ):
        if fragment not in object_helper:
            fail(f"D3D UMD test object initialization is missing: {fragment}")
    object_destroy = canonical_code(function_body("ActivationDestroyObject", code))
    for fragment in (
        "state==NULL||state->Signature!=signature",
        "state->RuntimeHandle=NULL;",
        "state->Signature=0;",
    ):
        if fragment not in object_destroy:
            fail(f"D3D UMD test object destruction is missing: {fragment}")
    object_callbacks = (
        "ActivationCreateElementLayout",
        "ActivationDestroyElementLayout",
        "ActivationCreateSampler",
        "ActivationDestroySampler",
        "ActivationCreateVertexShader",
        "ActivationCreateGeometryShader",
        "ActivationCreatePixelShader",
        "ActivationCreateGeometryShaderWithStreamOutput",
        "ActivationDestroyShader",
        "ActivationCreateShaderResourceView",
        "ActivationDestroyShaderResourceView",
        "ActivationCreateRenderTargetView",
        "ActivationDestroyRenderTargetView",
        "ActivationCreateDepthStencilView",
        "ActivationDestroyDepthStencilView",
        "ActivationCreateBlendState",
        "ActivationDestroyBlendState",
        "ActivationCreateDepthStencilState",
        "ActivationDestroyDepthStencilState",
        "ActivationCreateRasterizerState",
        "ActivationDestroyRasterizerState",
        "ActivationCreateHullShader",
        "ActivationCreateDomainShader",
        "ActivationCreateUnorderedAccessView",
        "ActivationDestroyUnorderedAccessView",
        "ActivationCreateCommandList",
        "ActivationDestroyCommandList",
    )
    for callback in object_callbacks:
        if len(re.findall(rf"\b{callback}\s*\(", source)) != 1:
            fail(f"D3D UMD test object callback must have one implementation: {callback}")
    for callback in (
        "ActivationResourceMap",
        "ActivationResourceUnmap",
        "ActivationSetStreamOutputTargets",
        "ActivationResolveSubresource",
        "ActivationSetTextFilterSize",
        "ActivationDispatch",
        "ActivationDispatchIndirect",
        "ActivationDrawIndexedInstancedIndirect",
        "ActivationDrawInstancedIndirect",
        "ActivationSetResourceMinLOD",
        "ActivationCreateComputeShader",
        "ActivationCsSetShader",
        "ActivationCsSetShaderResources",
        "ActivationCsSetSamplers",
        "ActivationCsSetConstantBuffers",
        "ActivationSetRenderTargets11",
        "ActivationRelocateDeviceFuncs11",
        "ActivationHsSetShaderResources",
        "ActivationHsSetShader",
        "ActivationHsSetSamplers",
        "ActivationHsSetConstantBuffers",
        "ActivationDsSetShaderResources",
        "ActivationDsSetShader",
        "ActivationDsSetSamplers",
        "ActivationDsSetConstantBuffers",
        "ActivationVsSetShaderWithIfaces",
        "ActivationPsSetShaderWithIfaces",
        "ActivationGsSetShaderWithIfaces",
        "ActivationHsSetShaderWithIfaces",
        "ActivationDsSetShaderWithIfaces",
        "ActivationCsSetShaderWithIfaces",
        "ActivationClearUnorderedAccessViewUint",
        "ActivationClearUnorderedAccessViewFloat",
        "ActivationCsSetUnorderedAccessViews",
        "ActivationCopyStructureCount",
        "ActivationCommandListExecute",
        "ActivationCalcPrivateCommandListSize",
        "ActivationCheckDeferredContextHandleSizes",
        "ActivationCalcDeferredContextHandleSize",
        "ActivationCalcPrivateTessellationShaderSize",
        "ActivationCalcPrivateUnorderedAccessViewSize",
    ):
        # Match the function body rather than every token occurrence: a few
        # deferred-context callbacks are intentionally forward-declared before
        # CreateDeferredContext wires their table.
        function_body(callback, code)
    shader_with_ifaces = canonical_code(function_body("ActivationSetShaderWithIfaces", code))
    for fragment in (
        "!ActivationIsObject(shader.pDrvPrivate,ACTIVATION_SHADER_SIGNATURE)",
        "classInstanceCount!=0&&(classInstances==NULL||interfacePointerData==NULL)",
        "ActivationRecordDeviceCall(device,call);",
    ):
        if fragment not in shader_with_ifaces:
            fail(f"D3D UMD test shader-with-interfaces validation is missing: {fragment}")
    for callback, call in (
        ("ActivationVsSetShaderWithIfaces", "ActivationCallVsSetShaderWithIfaces"),
        ("ActivationPsSetShaderWithIfaces", "ActivationCallPsSetShaderWithIfaces"),
        ("ActivationGsSetShaderWithIfaces", "ActivationCallGsSetShaderWithIfaces"),
        ("ActivationHsSetShaderWithIfaces", "ActivationCallHsSetShaderWithIfaces"),
        ("ActivationDsSetShaderWithIfaces", "ActivationCallDsSetShaderWithIfaces"),
        ("ActivationCsSetShaderWithIfaces", "ActivationCallCsSetShaderWithIfaces"),
    ):
        callback_body = canonical_code(function_body(callback, code))
        if f"ActivationSetShaderWithIfaces(device,shader,classInstanceCount,classInstances,interfacePointerData,{call});" not in callback_body:
            fail(f"D3D UMD test shader-with-interfaces callback is not wired: {callback}")
    resource_map = canonical_code(function_body("ActivationResourceMap", code))
    for fragment in (
        "state==NULL||state->Signature!=ACTIVATION_RESOURCE_SIGNATURE",
        "if(mappedResource!=NULL){ZeroMemory(mappedResource,sizeof(*mappedResource));}",
        "ActivationRecordDeviceCall(device,ActivationCallResourceMap);",
    ):
        if fragment not in resource_map:
            fail(f"D3D UMD test resource map callback is missing: {fragment}")
    resource_unmap = canonical_code(function_body("ActivationResourceUnmap", code))
    for fragment in (
        "state==NULL||state->Signature!=ACTIVATION_RESOURCE_SIGNATURE",
        "ActivationRecordDeviceCall(device,ActivationCallResourceUnmap);",
    ):
        if fragment not in resource_unmap:
            fail(f"D3D UMD test resource unmap callback is missing: {fragment}")
    opened_size = canonical_code(function_body("ActivationCalcPrivateOpenedResourceSize", code))
    if "returnsizeof(ACTIVATION_RESOURCE);" not in opened_size:
        fail("D3D UMD test opened-resource size gate is missing")
    opened = canonical_code(function_body("ActivationOpenResource", code))
    for fragment in (
        "arguments==NULL||resource.pDrvPrivate==NULL||runtimeResource.handle==NULL",
        "state->Signature=ACTIVATION_RESOURCE_SIGNATURE;",
        "state->RuntimeResource=runtimeResource;",
    ):
        if fragment not in opened:
            fail(f"D3D UMD test opened-resource lifecycle is missing: {fragment}")
    query_size = canonical_code(function_body("ActivationCalcPrivateQuerySize", code))
    if "returnsizeof(ACTIVATION_QUERY);" not in query_size:
        fail("D3D UMD test query lifecycle size gate is missing")
    query_create = canonical_code(function_body("ActivationCreateQuery", code))
    for fragment in (
        "arguments==NULL||query.pDrvPrivate==NULL||runtimeQuery.handle==NULL",
        "state->Signature=ACTIVATION_QUERY_SIGNATURE;",
        "state->RuntimeQuery=runtimeQuery;",
    ):
        if fragment not in query_create:
            fail(f"D3D UMD test query creation is missing: {fragment}")
    query_destroy = canonical_code(function_body("ActivationDestroyQuery", code))
    if "state==NULL||state->Signature!=ACTIVATION_QUERY_SIGNATURE" not in query_destroy:
        fail("D3D UMD test query destroy must validate its private record")
    for fragment in ("state->Signature=0;", "state->RuntimeQuery.handle=NULL;"):
        if fragment not in query_destroy:
            fail(f"D3D UMD test query destroy must clear its private record: {fragment}")
    query_data = canonical_code(function_body("ActivationQueryGetData", code))
    for callback in ("ActivationQueryBegin", "ActivationQueryEnd", "ActivationQueryGetData"):
        callback_body = canonical_code(function_body(callback, code))
        if "state==NULL||state->Signature!=ACTIVATION_QUERY_SIGNATURE" not in callback_body:
            fail(f"D3D UMD test {callback} must validate its private query record")
    if "if(data!=NULL&&dataSize!=0){ZeroMemory(data,dataSize);}" not in query_data:
        fail("D3D UMD test query data callback must initialize optional output")
    counter_info = canonical_code(function_body("ActivationCheckCounterInfo", code))
    if "if(counterInfo!=NULL){ZeroMemory(counterInfo,sizeof(*counterInfo));}" not in counter_info:
        fail("D3D UMD test counter info callback must initialize its output")
    counter = canonical_code(function_body("ActivationCheckCounter", code))
    for fragment in (
        "if(counterType!=NULL){*counterType=static_cast<D3D10DDI_COUNTER_TYPE>(0);}",
        "if(activeCounters!=NULL){*activeCounters=0;}",
        "if(nameLength!=NULL){*nameLength=0;}",
        "if(unitsLength!=NULL){*unitsLength=0;}",
        "if(descriptionLength!=NULL){*descriptionLength=0;}",
    ):
        if fragment not in counter:
            fail(f"D3D UMD test counter query must clear its output: {fragment}")
    format_support = canonical_code(function_body("ActivationCheckFormatSupport", code))
    if "if(formatSupport!=NULL){*formatSupport=0;}" not in format_support:
        fail("D3D UMD test format-support query must publish an empty capability mask")
    multisample = canonical_code(function_body("ActivationCheckMultisampleQualityLevels", code))
    if "if(qualityLevels!=NULL){*qualityLevels=0;}" not in multisample:
        fail("D3D UMD test multisample query must publish zero quality levels")
    caps = canonical_code(function_body("ActivationGetCaps", code))
    for fragment in (
        "if(arguments->DataSize==0){returnarguments->pData==NULL?S_OK:E_INVALIDARG;}",
        "if(arguments->pData==NULL){returnE_INVALIDARG;}",
        "switch(arguments->Type)",
        "caseD3D11DDICAPS_THREADING:",
        "caseD3D11DDICAPS_3DPIPELINESUPPORT:",
        "caseD3D11DDICAPS_SHADER:",
        "caseD3D11_1DDICAPS_D3D11_OPTIONS:",
        "caseD3D11_1DDICAPS_ARCHITECTURE_INFO:",
        "caseD3D11_1DDICAPS_SHADER_MIN_PRECISION_SUPPORT:",
        "ZeroMemory(arguments->pData,arguments->DataSize);",
        "default:returnE_NOTIMPL;",
    ):
        if fragment not in caps:
            fail(f"opt-in D3D capability negotiation is missing: {fragment}")
    compact_umd = re.sub(r"\s+", "", code)
    if "HeapAlloc(GetProcessHeap(),HEAP_ZERO_MEMORY,sizeof(ACTIVATION_ADAPTER))" not in compact_umd:
        fail("activation adapter must use a bounded process-heap owner")
    if "HeapFree(GetProcessHeap(),0,state)" not in compact_umd:
        fail("activation adapter must release its owner through CloseAdapter")
    if re.search(r"\bOpenAdapter12\b", source):
        fail("legacy WDDMv1 D3D UMD shim must not imply D3D12 support")

    dll_main = canonical_code(function_body("DllMain", code))
    expected_dll_main = (
        "UNREFERENCED_PARAMETER(instance);UNREFERENCED_PARAMETER(reason);"
        "UNREFERENCED_PARAMETER(reserved);returnTRUE;"
    )
    if dll_main != expected_dll_main:
        fail("D3D UMD DllMain must remain a side-effect-free loader entry point")

    definition = UMD_DEF_PATH.read_text(encoding="utf-8")
    definition_lines = [line.strip() for line in definition.splitlines() if line.strip()]
    if definition_lines != [
        'LIBRARY "viogpud3d"',
        "EXPORTS",
        "OpenAdapter",
        "OpenAdapter10",
        "OpenAdapter10_2",
        "VioGpuVideoOpen",
        "VioGpuVideoControl",
        "VioGpuVideoAllocate",
        "VioGpuVideoQueue",
        "VioGpuVideoDequeue",
        "VioGpuVideoCopy",
        "VioGpuVideoStream",
        "VioGpuVideoClose",
    ]:
        fail("D3D UMD module definition must export exactly the three legacy entry points and eight explicit video bridge functions")

    root = ET.parse(UMD_PROJECT).getroot()
    configurations = [
        element.attrib.get("Include", "")
        for element in root.findall(".//msbuild:ProjectConfiguration", NAMESPACE)
    ]
    if configurations != ["Win11 Release|ARM64"]:
        fail(f"D3D UMD project must remain ARM64-only: {configurations or ['none']}")
    test_definition_groups = [
        element
        for element in root.findall(".//msbuild:ItemDefinitionGroup", NAMESPACE)
        if element.attrib.get("Condition") == "'$(VIOGPU_WDDM_TEST_IMPLEMENTATIONS)'=='1'"
    ]
    if len(test_definition_groups) != 1:
        fail("D3D UMD project must contain exactly one opt-in lifecycle test property group")
    test_definitions = [
        (element.text or "")
        for element in test_definition_groups[0].findall(
            "msbuild:ClCompile/msbuild:PreprocessorDefinitions", NAMESPACE
        )
    ]
    if len(test_definitions) != 1 or "VIOGPU_WDDM_TEST_IMPLEMENTATIONS=1" not in test_definitions[0].split(";"):
        fail("D3D UMD lifecycle test property group must define its macro exactly once")
    scalar_contract = {
        "ConfigurationType": "DynamicLibrary",
        "PlatformToolset": "WindowsApplicationForDrivers10.0",
        "TargetName": "viogpud3d",
        "ModuleDefinitionFile": "viogpud3d.def",
    }
    for tag, expected in scalar_contract.items():
        values = [(element.text or "").strip() for element in root.findall(f".//msbuild:{tag}", NAMESPACE)]
        if values != [expected]:
            fail(f"D3D UMD project {tag} must be {expected}: {values or ['none']}")
    path_contract = {
        "OutDir": "../viogpuwddm/objfre_win11_arm64/arm64/",
        "IntDir": "objfre_win11_arm64/arm64/",
    }
    for tag, expected in path_contract.items():
        values = [
            (element.text or "").strip().replace(chr(92), "/")
            for element in root.findall(f".//msbuild:{tag}", NAMESPACE)
        ]
        if values != [expected]:
            fail(f"D3D UMD project {tag} must be {expected}: {values or ['none']}")
    compile_inputs = [
        element.attrib.get("Include", "").replace("\\", "/")
        for element in root.findall(".//msbuild:ClCompile[@Include]", NAMESPACE)
    ]
    if compile_inputs != ["viogpud3d.cpp", "../video/video_client.cpp"]:
        fail(f"D3D UMD project must compile exactly its activation source and explicit video bridge: {compile_inputs}")


def check_retired_pool_absence() -> None:
    repository_root = PROJECT_DIR.parent.parent
    tracked_result = subprocess.run(
        ["git", "ls-files", "-z"],
        cwd=repository_root,
        check=False,
        capture_output=True,
    )
    tracked_paths = None
    if tracked_result.returncode == 0:
        tracked_paths = {
            Path(entry.decode("utf-8")).as_posix()
            for entry in tracked_result.stdout.split(b"\0")
            if entry
        }
    retired_paths = (
        repository_root / "rdmapool",
        repository_root / "droidvmpool",
        repository_root / "viogpu" / "common" / "viogpu_rdma.cpp",
        repository_root / "viogpu" / "common" / "viogpu_rdma.h",
        repository_root / "viogpu" / "common" / "viogpu_named_pool.cpp",
        repository_root / "viogpu" / "common" / "viogpu_named_pool.h",
        repository_root / "viogpu" / "viogpuwddm" / "check-named-pool.py",
        repository_root / "viogpu" / "viogpuwddm" / "test-rdma-contract.py",
        repository_root / "NetKVM" / "Common" / "ParaNdis_RdmaPool.cpp",
        repository_root / "NetKVM" / "Common" / "ParaNdis_RdmaPool.h",
    )
    present = [path.relative_to(repository_root).as_posix() for path in retired_paths if path.exists()]
    if present:
        fail(f"protected/restricted DMA pool sources must remain removed: {present}")

    source_roots = (
        repository_root / ".github" / "workflows",
        repository_root / ".install_scripts",
        repository_root / "VirtIO",
        repository_root / "NetKVM",
        repository_root / "viogpu",
        repository_root / "vioscsi",
        repository_root / "viostor",
        repository_root / "pvmpower",
    )
    source_suffixes = {
        ".c",
        ".cc",
        ".cmd",
        ".cpp",
        ".h",
        ".hpp",
        ".inf",
        ".inx",
        ".props",
        ".ps1",
        ".sln",
        ".targets",
        ".vcxproj",
        ".yaml",
        ".yml",
    }
    retired_token = re.compile(
        r"(?i)rdma[_-]?pool|rdmapool|viogpu_rdma|droidvmpool|drvm0001|"
        r"viogpu_named_pool|named[ _-]?pool|drm2kgsl_host|gpu_guest"
    )
    references = []
    for source_root in source_roots:
        if not source_root.exists():
            continue
        for path in source_root.rglob("*"):
            if not path.is_file() or path.suffix.lower() not in source_suffixes or path == Path(__file__).resolve():
                continue
            relative_path = path.relative_to(repository_root).as_posix()
            if tracked_paths is not None and relative_path not in tracked_paths:
                continue
            text = path.read_text(encoding="utf-8", errors="ignore")
            if relative_path.startswith(".install_scripts/"):
                # Installer scripts are allowed to *name* a retired pool inside a
                # rejection guard -- that is how they refuse to publish an INF
                # that carries one -- so only an unguarded mention is a
                # violation there.  Driver and build wiring stay under the flat
                # token scan.
                text = "\n".join(
                    line
                    for line in text.splitlines()
                    if "-match" not in line and "-notmatch" not in line
                )
            if retired_token.search(text):
                references.append(relative_path)
    if references:
        fail(f"production source/build wiring must not reference retired Windows pools: {references}")


def check_native_start_diagnostics() -> None:
    expected_stages = {
        "VioGpuNativeStartEntered": 0x0100,
        "VioGpuNativeStartPreconditions": 0x0110,
        "VioGpuNativeStartDeviceInformation": 0x0120,
        "VioGpuNativeStartHardwareIdentity": 0x0130,
        "VioGpuNativeStartAdapterAllocation": 0x0140,
        "VioGpuNativeStartRegistryConfiguration": 0x0150,
        "VioGpuNativeStartBeginInitialization": 0x0200,
        "VioGpuNativeStartPciResources": 0x0210,
        "VioGpuNativeStartVirtioPreconditions": 0x0300,
        "VioGpuNativeStartVirtioDevice": 0x0310,
        "VioGpuNativeStartVirtioVersion": 0x0320,
        "VioGpuNativeStartVirtioNativeFeatures": 0x0330,
        "VioGpuNativeStartVirtioSetFeatures": 0x0340,
        "VioGpuNativeStartVirtioFindQueues": 0x0350,
        "VioGpuNativeStartVirtioQueueObjects": 0x0360,
        "VioGpuNativeStartVirtioQueueBacklog": 0x0370,
        "VioGpuNativeStartVirtioConfig": 0x0380,
        "VioGpuNativeStartHostVisibleRegion": 0x0400,
        "VioGpuNativeStartQueueBuffer": 0x0410,
        "VioGpuNativeStartResourceIds": 0x0420,
        "VioGpuNativeStartQueueInterrupts": 0x0430,
        "VioGpuNativeStartDriverReady": 0x0440,
        "VioGpuNativeStartSynchronousRequests": 0x0450,
        "VioGpuNativeStartCapsetFeatureState": 0x0500,
        "VioGpuNativeStartCapsetCount": 0x0510,
        "VioGpuNativeStartCapsetInfoQuery": 0x0520,
        "VioGpuNativeStartCapsetInfoUnique": 0x0530,
        "VioGpuNativeStartCapsetInfoLayout": 0x0540,
        "VioGpuNativeStartCapsetPayloadQuery": 0x0550,
        "VioGpuNativeStartCapsetPayloadValidation": 0x0560,
        "VioGpuNativeStartCapsetPublish": 0x0570,
        "VioGpuNativeStartModeList": 0x0600,
        "VioGpuNativeStartFrameSegment": 0x0610,
        "VioGpuNativeStartCursorSegment": 0x0620,
        "VioGpuNativeStartWorkThread": 0x0700,
        "VioGpuNativeStartCompleteInitialization": 0x0710,
        "VioGpuNativeStartHardwareInformation": 0x0800,
        "VioGpuNativeStartPostDisplayOwnership": 0x0810,
        "VioGpuNativeStartFinalState": 0x0820,
        "VioGpuNativeStartComplete": 0x0FFF,
    }
    observed_stages = {
        name: int(value, 16)
        for name, value in re.findall(
            r"\b(VioGpuNativeStart[A-Za-z0-9]+)\s*=\s*(0x[0-9A-Fa-f]+)\s*,",
            VIOGPU_HEADER_SOURCE,
        )
        if not name.startswith("VioGpuNativeStartDetail")
    }
    if observed_stages != expected_stages:
        fail(f"native StartDevice diagnostic stage ABI drifted: {observed_stages}")
    if len(set(observed_stages.values())) != len(observed_stages):
        fail("native StartDevice diagnostic stage values must remain unique")
    for stage in expected_stages:
        if len(re.findall(rf"\b{stage}\b", VIOGPU_SOURCE + VIOGPU_HEADER_SOURCE)) < 2:
            fail(f"native StartDevice diagnostic stage is defined but not recorded: {stage}")

    required_details = (
        "VioGpuNativeStartDetailMissingVirgl",
        "VioGpuNativeStartDetailMissingResourceBlob",
        "VioGpuNativeStartDetailMissingContextInit",
        "VioGpuNativeStartDetailMissingGuestHandle",
        "VioGpuNativeStartDetailInvalidWireVersion",
        "VioGpuNativeStartDetailInvalidContextType",
        "VioGpuNativeStartDetailInvalidPadding",
        "VioGpuNativeStartDetailInvalidMsmVersion",
        "VioGpuNativeStartDetailInvalidPriorities",
        "VioGpuNativeStartDetailInvalidVaStart",
        "VioGpuNativeStartDetailInvalidVaSize",
        "VioGpuNativeStartDetailInvalidVaRange",
    )
    for detail in required_details:
        if len(re.findall(rf"\b{detail}\b", VIOGPU_SOURCE + VIOGPU_HEADER_SOURCE)) < 2:
            fail(f"native StartDevice diagnostic detail is not populated: {detail}")

    recorder = function_body("VioGpuDod::RecordNativeStartDiagnostic", VIOGPU_SOURCE)
    if "IoOpenDeviceRegistryKey" not in recorder or "PLUGPLAY_REGKEY_DRIVER" not in recorder:
        fail("native StartDevice diagnostics must persist on the device driver registry key")
    writes = (
        'WriteRegistryDWORD(deviceKey, L"NativeStartStatus", &statusValue)',
        'WriteRegistryDWORD(deviceKey, L"NativeStartDetail", &detail)',
        'WriteRegistryDWORD(deviceKey, L"NativeStartStage", &stageValue)',
    )
    write_offsets = [compact_code(recorder).find(compact_code(write)) for write in writes]
    if any(offset < 0 for offset in write_offsets) or write_offsets != sorted(write_offsets):
        fail("native StartDevice diagnostic must write status/detail before the stage commit marker")
    if recorder.count("ZwClose(deviceKey)") != 1:
        fail("native StartDevice diagnostic must close exactly one device registry handle")
    if not re.search(
        r"\bVOID\s+VioGpuDod::RecordNativeStartDiagnostic\s*\(", VIOGPU_SOURCE
    ):
        fail("native StartDevice diagnostic must remain a best-effort void operation")

    start = function_body("VioGpuDod::StartDevice", VIOGPU_CODE)
    if not re.search(
        r"VIOGPU_RECORD_NATIVE_START\s*\(\s*this\s*,\s*VioGpuNativeStartComplete\s*,"
        r"\s*STATUS_SUCCESS\s*,\s*VioGpuNativeStartDetailNone\s*\)",
        start,
        re.DOTALL,
    ):
        fail("successful StartDevice must publish the terminal native-start breadcrumb")
    unwind = function_body("VioGpuDod::UnwindFailedStart", VIOGPU_CODE)
    if "VIOGPU_RECORD_NATIVE_START" in unwind:
        fail("failed-start unwind must not overwrite the root-cause native-start breadcrumb")

    if not START_DIAGNOSTIC_SCRIPT_PATH.is_file():
        fail("native StartDevice diagnostic reader is missing")
    reader = START_DIAGNOSTIC_SCRIPT_PATH.read_text(encoding="utf-8")
    reader_stage_block = re.search(
        r"^\$stageNames\s*=\s*@\{(?P<body>.*?)^\}", reader, re.MULTILINE | re.DOTALL
    )
    if reader_stage_block is None:
        fail("native StartDevice diagnostic reader stage map is missing")
    reader_stages = {
        int(value, 16): name
        for value, name in re.findall(
            r"^\s*(0x[0-9A-Fa-f]+)\s*=\s*'([A-Za-z0-9]+)'\s*$",
            reader_stage_block.group("body"),
            re.MULTILINE,
        )
    }
    expected_reader_stages = {
        value: name.removeprefix("VioGpuNativeStart") for name, value in expected_stages.items()
    }
    if reader_stages != expected_reader_stages:
        fail(f"native StartDevice diagnostic reader stage map drifted: {reader_stages}")
    for value_name in ("NativeStartStage", "NativeStartStatus", "NativeStartDetail"):
        if reader.count(value_name) < 2:
            fail(f"native StartDevice diagnostic reader must require and report {value_name}")
    if re.search(r"\b(?:Set-ItemProperty|New-ItemProperty|Remove-ItemProperty|pnputil|devcon)\b", reader, re.IGNORECASE):
        fail("native StartDevice diagnostic reader must remain read-only")


def check_native_query_adapter_info_diagnostics() -> None:
    declaration = canonical_code(VIOGPU_HEADER_SOURCE)
    expected_declaration = (
        "VOIDRecordNativeQueryAdapterInfoDiagnostic(_In_UINTtype,_In_NTSTATUSstatus,"
        "_In_UINTinputDataSize,_In_UINToutputDataSize);"
    )
    if declaration.count(expected_declaration) != 1:
        fail("adapter must declare exactly one persistent QueryAdapterInfo diagnostic recorder")

    recorder = function_body("VioGpuDod::RecordNativeQueryAdapterInfoDiagnostic", VIOGPU_SOURCE)
    if "IoOpenDeviceRegistryKey" not in recorder or "PLUGPLAY_REGKEY_DRIVER" not in recorder:
        fail("QueryAdapterInfo diagnostics must persist on the device driver registry key")
    writes = (
        'WriteRegistryDWORD(deviceKey, L"NativeQueryAdapterInfoStatus", &statusValue)',
        'WriteRegistryDWORD(deviceKey, L"NativeQueryAdapterInfoInputSize", &inputSizeValue)',
        'WriteRegistryDWORD(deviceKey, L"NativeQueryAdapterInfoOutputSize", &outputSizeValue)',
        'WriteRegistryDWORD(deviceKey, L"NativeQueryAdapterInfoType", &typeValue)',
    )
    write_offsets = [compact_code(recorder).find(compact_code(write)) for write in writes]
    if any(offset < 0 for offset in write_offsets) or write_offsets != sorted(write_offsets):
        fail("QueryAdapterInfo diagnostics must write status/sizes before the type commit marker")
    if recorder.count("ZwClose(deviceKey)") != 1:
        fail("QueryAdapterInfo diagnostics must close exactly one device registry handle")
    if not re.search(
        r"\bVOID\s+VioGpuDod::RecordNativeQueryAdapterInfoDiagnostic\s*\(", VIOGPU_SOURCE
    ):
        fail("QueryAdapterInfo diagnostics must remain a best-effort void operation")

    query_body = function_body("VioGpuWddmQueryAdapterInfo", WDDM_DDI_CODE)
    query = canonical_code(query_body)
    for fragment in (
        "NTSTATUSstatus=STATUS_NOT_SUPPORTED;",
        "status=QueryUmdPrivateInfo(adapter,pQueryAdapterInfo);",
        "status=QuerySegment(adapter,pQueryAdapterInfo);",
        "static_cast<UINT>(pQueryAdapterInfo->Type)==24||static_cast<UINT>(pQueryAdapterInfo->Type)==25",
        "if(pQueryAdapterInfo->OutputDataSize!=0&&pQueryAdapterInfo->pOutputData==NULL){status=STATUS_INVALID_PARAMETER;}",
        "if(pQueryAdapterInfo->OutputDataSize!=0){RtlZeroMemory(pQueryAdapterInfo->pOutputData,pQueryAdapterInfo->OutputDataSize);}",
        "status=STATUS_SUCCESS;",
        "status=VioGpuDodQueryAdapterInfo(hAdapter,pQueryAdapterInfo);",
        "if(!NT_SUCCESS(status)){adapter->RecordNativeQueryAdapterInfoDiagnostic("
        "pQueryAdapterInfo->Type,status,pQueryAdapterInfo->InputDataSize,"
        "pQueryAdapterInfo->OutputDataSize);}",
        "returnstatus;",
    ):
        if query.count(fragment) != 1:
            fail(f"QueryAdapterInfo must retain one routed and diagnosed result path: {fragment}")
    if query.count("return") != 2:
        fail("QueryAdapterInfo may return early only for an invalid adapter/argument pair")

    reader = START_DIAGNOSTIC_SCRIPT_PATH.read_text(encoding="utf-8")
    for value_name in (
        "NativeQueryAdapterInfoType",
        "NativeQueryAdapterInfoStatus",
        "NativeQueryAdapterInfoInputSize",
        "NativeQueryAdapterInfoOutputSize",
    ):
        if reader.count(value_name) < 2:
            fail(f"native diagnostic reader must optionally report {value_name}")


def check_native_present_diagnostics() -> None:
    expected_reasons = {
        "VioGpuWddmPresentDiagnosticNone": 0,
        "VioGpuWddmPresentDiagnosticNativeSourceIdentity": 1,
        "VioGpuWddmPresentDiagnosticGdiSourcePlacement": 2,
        "VioGpuWddmPresentDiagnosticGdiSourceIdentity": 3,
        "VioGpuWddmPresentDiagnosticSourceObject": 4,
        "VioGpuWddmPresentDiagnosticDestinationObject": 5,
        "VioGpuWddmPresentDiagnosticSourcePlacement": 6,
        "VioGpuWddmPresentDiagnosticDestinationBacking": 7,
        "VioGpuWddmPresentDiagnosticDestinationPlacement": 8,
        "VioGpuWddmPresentDiagnosticGeometry": 9,
        "VioGpuWddmPresentDiagnosticSourcePrepatch": 10,
        "VioGpuWddmPresentDiagnosticDestinationPrepatch": 11,
        "VioGpuWddmPresentDiagnosticContextReference": 12,
        "VioGpuWddmPresentDiagnosticSourceReference": 13,
        "VioGpuWddmPresentDiagnosticDestinationReference": 14,
        "VioGpuWddmPresentDiagnosticSourceLifecycle": 15,
        "VioGpuWddmPresentDiagnosticDestinationLifecycle": 16,
        "VioGpuWddmPresentDiagnosticTransactionReference": 17,
        "VioGpuWddmPresentDiagnosticTransactionRegistration": 18,
        "VioGpuWddmPresentDiagnosticContextPublication": 19,
        # The entry guard refuses a present before allocations resolve, so it
        # reports only the argument shape; without it a refused flag word is
        # invisible and the desktop just stays black.
        "VioGpuWddmPresentDiagnosticEntryRejected": 20,
    }
    observed_reasons = {
        name: int(value)
        for name, value in re.findall(
            r"\b(VioGpuWddmPresentDiagnostic[A-Za-z0-9]+)\s*=\s*([0-9]+)\s*,",
            WDDM_DDI_HEADER_SOURCE,
        )
    }
    if observed_reasons != expected_reasons:
        fail(f"Present diagnostic reason ABI drifted: {observed_reasons}")

    expected_fields = [
        "ContextType",
        "PresentFlags",
        "SubRectCount",
        "MultipassOffset",
        "SourceFlags",
        "DestinationFlags",
        "SourceHostState",
        "DestinationHostState",
        "SourceResource2DState",
        "DestinationResource2DState",
        "SourcePlacementState",
        "DestinationPlacementState",
        "SourceFormat",
        "DestinationFormat",
        "SourceWidth",
        "SourceHeight",
        "SourcePitch",
        "DestinationWidth",
        "DestinationHeight",
        "DestinationPitch",
        "SourceAllocationListValue",
        "DestinationAllocationListValue",
        "SourceResourceId",
        "DestinationResourceId",
        "SourceRectLeft",
        "SourceRectTop",
        "SourceRectRight",
        "SourceRectBottom",
        "DestinationRectLeft",
        "DestinationRectTop",
        "DestinationRectRight",
        "DestinationRectBottom",
    ]
    diagnostic_matches = re.findall(
        r"\bstruct\s+VIOGPU_NATIVE_PRESENT_DIAGNOSTIC\s*\{(?P<body>.*?)\}\s*;",
        VIOGPU_HEADER_SOURCE,
        re.DOTALL,
    )
    if len(diagnostic_matches) != 1:
        fail("adapter must expose exactly one persistent Present diagnostic record")
    observed_fields = re.findall(r"\bDWORD\s+([A-Za-z0-9_]+)\s*;", diagnostic_matches[0])
    if observed_fields != expected_fields:
        fail(f"Present diagnostic record ABI drifted: {observed_fields}")

    adapter_header = canonical_code(VIOGPU_HEADER_SOURCE)
    declaration = (
        "VOIDRecordNativePresentDiagnostic(_In_DWORDreason,_In_NTSTATUSstatus,"
        "_In_constVIOGPU_NATIVE_PRESENT_DIAGNOSTIC*diagnostic);"
    )
    if adapter_header.count(declaration) != 1 or \
       adapter_header.count("volatileLONGm_NativePresentDiagnosticRecorded;") != 1 or \
       adapter_header.count("volatileLONGm_HardwareResetCallerRva;") != 1 or \
       adapter_header.count("volatileLONGm_NativeSubmissionFaultDiagnosticRecorded;") != 1 or \
       adapter_header.count("volatileLONGm_NativeSubmissionFaultCallerRva;") != 1 or \
       adapter_header.count("volatileLONGm_NativeSubmissionFaultExecutionDiagnosticState;") != 1 or \
       adapter_header.count("volatileLONGm_NativeSubmissionFaultPresentSubmitStage;") != 1 or \
       adapter_header.count("volatileLONGm_NativeSubmissionFaultPresentSubmitStatus;") != 1 or \
       adapter_header.count("volatileLONGm_NativeSubmissionFaultPresentSubmitDetail;") != 1:
        fail("adapter must retain one first-failure Present diagnostic recorder")
    constructor = canonical_code(function_body("VioGpuDod::VioGpuDod", VIOGPU_CODE))
    if constructor.count("m_NativePresentDiagnosticRecorded=0;") != 1 or \
       constructor.count("m_HardwareResetCallerRva=0;") != 1 or \
       constructor.count("m_NativeSubmissionFaultDiagnosticRecorded=0;") != 1 or \
       constructor.count("m_NativeSubmissionFaultCallerRva=0;") != 1 or \
       constructor.count("m_NativeSubmissionFaultExecutionDiagnosticState=0;") != 1 or \
       constructor.count("m_NativeSubmissionFaultPresentSubmitStage=0;") != 1 or \
       constructor.count("m_NativeSubmissionFaultPresentSubmitStatus=0;") != 1 or \
       constructor.count("m_NativeSubmissionFaultPresentSubmitDetail=0;") != 1:
        fail("adapter construction must reset the first-failure Present diagnostic claim")
    start_recorder = canonical_code(function_body("VioGpuDod::RecordNativeStartDiagnostic", VIOGPU_SOURCE))
    require_order(
        start_recorder,
        (
            "stage==VioGpuNativeStartEntered",
            "InterlockedExchange(&m_NativePresentDiagnosticRecorded,2);",
            "InterlockedExchange(&m_NativePresentExecutionDiagnosticRecorded,2);",
            "InterlockedExchange(&m_NativeSubmissionFaultDiagnosticRecorded,2);",
            'ReadRegistryDWORD(deviceKey,L"NativePresentDiagnosticEpoch",&previousPresentEpoch)',
            'WriteRegistryDWORD(deviceKey,L"NativePresentDiagnosticEpoch",&presentEpochInvalid)',
            'WriteRegistryDWORD(deviceKey,L"NativePresentReason",&presentReason)',
            'WriteRegistryDWORD(deviceKey,L"NativePresentExecuteStage",&presentExecuteStage)',
            'WriteRegistryDWORD(deviceKey,L"NativePresentDiagnosticEpoch",&presentEpochCommitted)',
            "InterlockedExchange(&m_NativeSubmissionFaultCallerRva,0);",
            "InterlockedExchange(&m_NativeSubmissionFaultExecutionDiagnosticState,0);",
            "InterlockedExchange(&m_NativeSubmissionFaultPresentSubmitStage,0);",
            "InterlockedExchange(&m_NativeSubmissionFaultPresentSubmitStatus,0);",
            "InterlockedExchange(&m_NativeSubmissionFaultPresentSubmitDetail,0);",
            "InterlockedExchange(&m_NativePresentDiagnosticRecorded,0);",
            "InterlockedExchange(&m_NativePresentExecutionDiagnosticRecorded,0);",
            "InterlockedExchange(&m_NativeSubmissionFaultDiagnosticRecorded,0);",
            'WriteRegistryDWORD(deviceKey,L"NativeStartStatus",&statusValue)',
            'WriteRegistryDWORD(deviceKey,L"NativeStartStage",&stageValue)',
        ),
        "StartDevice entry must disable diagnostics until both stale markers have been invalidated",
    )
    if start_recorder.count("if(NT_SUCCESS(presentEpochCommitWrite))") != 2 or \
       start_recorder.count('L"NativePresentDiagnosticEpoch"') != 3 or \
       "DWORDpreviousCommittedPresentEpoch=previousPresentEpoch&~1UL;" not in start_recorder or \
       "NT_SUCCESS(presentEpochReadStatus)||presentEpochReadStatus==STATUS_OBJECT_NAME_NOT_FOUND" not in start_recorder or \
       "previousCommittedPresentEpoch<=MAXULONG-2" not in start_recorder or \
       "previousCommittedPresentEpoch+1" not in start_recorder or \
       "previousCommittedPresentEpoch+2" not in start_recorder:
        fail("StartDevice must publish a monotonic odd-to-even Present diagnostic epoch before enabling writers")

    recorder_body = function_body("VioGpuDod::RecordNativePresentDiagnostic", VIOGPU_SOURCE)
    recorder = canonical_code(recorder_body)
    for fragment in (
        "InterlockedCompareExchange(&m_NativePresentDiagnosticRecorded,1,0)!=0",
        "IoOpenDeviceRegistryKey(m_pPhysicalDevice,PLUGPLAY_REGKEY_DRIVER,KEY_SET_VALUE,&deviceKey)",
        'WriteRegistryDWORD(deviceKey,L"NativePresentReason",&emptyReason)',
        "for(UINTindex=0;NT_SUCCESS(writeStatus)&&index<ARRAYSIZE(values);++index)",
        "WriteRegistryDWORD(deviceKey,values[index].Name,&value)",
        "NTSTATUSreasonWrite=NT_SUCCESS(writeStatus)?WriteRegistryDWORD(deviceKey,",
    ):
        if recorder.count(fragment) != 1:
            fail(f"Present diagnostics must retain one first-failure registry transaction: {fragment}")
    if recorder.count("InterlockedExchange(&m_NativePresentDiagnosticRecorded,2);") != 3 or \
       "InterlockedExchange(&m_NativePresentDiagnosticRecorded,0);" in recorder:
        fail("Present diagnostics must permanently consume the first-failure claim even when persistence fails")
    if recorder_body.count("ZwClose(deviceKey)") != 1:
        fail("Present diagnostics must close exactly one device registry handle")
    if not re.search(r"\bVOID\s+VioGpuDod::RecordNativePresentDiagnostic\s*\(", VIOGPU_SOURCE):
        fail("Present diagnostics must remain a best-effort void operation")

    for fragment in (
        "DWORDhardwareResetState=static_cast<DWORD>(QueryHardwareResetState());",
        "DWORDhardwareResetCallerRva="
        "static_cast<DWORD>(InterlockedCompareExchange(&m_HardwareResetCallerRva,0,0));",
        "InterlockedCompareExchange(&m_NativeSubmissionFaultDiagnosticRecorded,2,2)==2?1:0;",
        "InterlockedCompareExchange(&m_NativeSubmissionFaultCallerRva,0,0)",
        "InterlockedCompareExchange(&m_NativeSubmissionFaultExecutionDiagnosticState,0,0)",
        "InterlockedCompareExchange(&m_NativeSubmissionFaultPresentSubmitStage,0,0)",
        "InterlockedCompareExchange(&m_NativeSubmissionFaultPresentSubmitStatus,0,0)",
        "InterlockedCompareExchange(&m_NativeSubmissionFaultPresentSubmitDetail,0,0)",
    ):
        if recorder.count(fragment) != 1:
            fail(f"Present diagnostics must snapshot reset and first-fault provenance: {fragment}")

    value_names = [
        "NativePresentStatus",
        "NativePresentHardwareResetState",
        "NativePresentHardwareResetCallerRva",
        "NativePresentSubmissionFaultProvenanceValid",
        "NativePresentSubmissionFaultCallerRva",
        "NativePresentSubmissionFaultExecutionDiagnosticState",
        "NativePresentSubmissionFaultPresentSubmitStage",
        "NativePresentSubmissionFaultPresentSubmitStatus",
        "NativePresentSubmissionFaultPresentSubmitDetail",
    ] + [
        f"NativePresent{field.removeprefix('Present')}" for field in expected_fields
    ]
    for value_name in value_names:
        if recorder_body.count(f'L"{value_name}"') != 1:
            fail(f"Present diagnostic recorder must write exactly one {value_name} value")
    reason_write = compact_code('WriteRegistryDWORD(deviceKey, L"NativePresentReason", &reasonValue)')
    if recorder.count(reason_write) != 1:
        fail("Present diagnostic reason must be the single commit marker")
    require_order(
        recorder,
        (
            'WriteRegistryDWORD(deviceKey,L"NativePresentReason",&emptyReason)',
            "for(UINTindex=0;NT_SUCCESS(writeStatus)&&index<ARRAYSIZE(values);++index)",
            reason_write,
            "ZwClose(deviceKey);",
        ),
        "Present diagnostics must publish all values before their reason commit marker",
    )

    execution_fields = [
        "Stage",
        "Status",
        "Detail",
        "FenceId",
        "TransactionState",
        "ContextType",
        "SourceResourceId",
        "DestinationResourceId",
        "SourcePlacementState",
        "DestinationPlacementState",
        "SourceResource2DState",
        "DestinationResource2DState",
        "SourcePlacementOffsetLow",
        "SourcePlacementOffsetHigh",
        "DestinationPlacementOffsetLow",
        "DestinationPlacementOffsetHigh",
        "TransactionSourcePlacementOffsetLow",
        "TransactionSourcePlacementOffsetHigh",
        "TransactionDestinationPlacementOffsetLow",
        "TransactionDestinationPlacementOffsetHigh",
        "SourceResetGenerationLow",
        "SourceResetGenerationHigh",
        "DestinationResetGenerationLow",
        "DestinationResetGenerationHigh",
        "TransactionDestinationResetGenerationLow",
        "TransactionDestinationResetGenerationHigh",
    ]
    execution_matches = re.findall(
        r"\bstruct\s+VIOGPU_NATIVE_PRESENT_EXECUTION_DIAGNOSTIC\s*\{(?P<body>.*?)\}\s*;",
        VIOGPU_HEADER_SOURCE,
        re.DOTALL,
    )
    if len(execution_matches) != 1:
        fail("adapter must expose exactly one persistent Present execution diagnostic record")
    observed_execution_fields = re.findall(r"\bDWORD\s+([A-Za-z0-9_]+)\s*;", execution_matches[0])
    if observed_execution_fields != execution_fields:
        fail(f"Present execution diagnostic record ABI drifted: {observed_execution_fields}")

    execution_declaration = (
        "VOIDRecordNativePresentExecutionDiagnostic("
        "_In_constVIOGPU_NATIVE_PRESENT_EXECUTION_DIAGNOSTIC*diagnostic);"
    )
    reset_provenance_declaration = "VOIDRecordNativePresentExecutionResetProvenance(void);"
    if adapter_header.count("BOOLEANClaimNativePresentExecutionDiagnostic(void);") != 1 or \
       adapter_header.count(execution_declaration) != 1 or \
       adapter_header.count(reset_provenance_declaration) != 1 or \
       adapter_header.count("volatileLONGm_NativePresentExecutionDiagnosticRecorded;") != 1:
        fail("adapter must retain one first-failure Present execution diagnostic claim and recorder")
    if constructor.count("m_NativePresentExecutionDiagnosticRecorded=0;") != 1:
        fail("adapter construction must reset the Present execution diagnostic claim")
    execution_claim = canonical_code(
        function_body("VioGpuDod::ClaimNativePresentExecutionDiagnostic", VIOGPU_SOURCE)
    )
    if execution_claim.count(
        "returnInterlockedCompareExchange(&m_NativePresentExecutionDiagnosticRecorded,1,0)==0;"
    ) != 1:
        fail("Present execution diagnostics must claim the first failure before requesting reset")

    execution_recorder_body = function_body("VioGpuDod::RecordNativePresentExecutionDiagnostic", VIOGPU_SOURCE)
    execution_recorder = canonical_code(execution_recorder_body)
    for fragment in (
        "InterlockedCompareExchange(&m_NativePresentExecutionDiagnosticRecorded,1,1)!=1",
        "IoOpenDeviceRegistryKey(m_pPhysicalDevice,PLUGPLAY_REGKEY_DRIVER,KEY_SET_VALUE,&deviceKey)",
        'WriteRegistryDWORD(deviceKey,L"NativePresentExecuteStage",&emptyStage)',
        "for(UINTindex=0;NT_SUCCESS(writeStatus)&&index<ARRAYSIZE(values);++index)",
        "WriteRegistryDWORD(deviceKey,values[index].Name,&value)",
    ):
        if execution_recorder.count(fragment) != 1:
            fail(f"Present execution diagnostics must retain one first-failure registry transaction: {fragment}")
    if execution_recorder.count("InterlockedExchange(&m_NativePresentExecutionDiagnosticRecorded,2);") != 3 or \
       "InterlockedExchange(&m_NativePresentExecutionDiagnosticRecorded,0);" in execution_recorder:
        fail("Present execution diagnostics must permanently consume the first-failure claim after persistence failure")
    if execution_recorder_body.count("ZwClose(deviceKey)") != 1:
        fail("Present execution diagnostics must close exactly one device registry handle")
    execution_value_names = [f"NativePresentExecute{field}" for field in execution_fields]
    for value_name in execution_value_names[1:]:
        if execution_recorder_body.count(f'L"{value_name}"') != 1:
            fail(f"Present execution diagnostic recorder must write exactly one {value_name} value")
    if execution_recorder_body.count('L"NativePresentExecuteResetProvenanceValid"') != 1 or \
       "QueryHardwareResetState()" in execution_recorder_body or \
       "m_HardwareResetCallerRva" in execution_recorder_body:
        fail("Present execution core transaction must invalidate, but not wait for, reset provenance")
    execution_stage_write = compact_code(
        'WriteRegistryDWORD(deviceKey, L"NativePresentExecuteStage", &stageValue)'
    )
    if execution_recorder.count(execution_stage_write) != 1:
        fail("Present execution stage must be the single commit marker")
    require_order(
        execution_recorder,
        (
            'WriteRegistryDWORD(deviceKey,L"NativePresentExecuteStage",&emptyStage)',
            "for(UINTindex=0;NT_SUCCESS(writeStatus)&&index<ARRAYSIZE(values);++index)",
            execution_stage_write,
            "ZwClose(deviceKey);",
        ),
        "Present execution diagnostics must publish all values before their stage commit marker",
    )

    reset_provenance_body = function_body("VioGpuDod::RecordNativePresentExecutionResetProvenance", VIOGPU_SOURCE)
    reset_provenance = canonical_code(reset_provenance_body)
    for fragment in (
        "InterlockedCompareExchange(&m_NativePresentExecutionDiagnosticRecorded,2,2)!=2",
        "IoOpenDeviceRegistryKey(m_pPhysicalDevice,PLUGPLAY_REGKEY_DRIVER,KEY_SET_VALUE,&deviceKey)",
        "QueryHardwareResetState()",
        "InterlockedCompareExchange(&m_HardwareResetCallerRva,0,0)",
        'WriteRegistryDWORD(deviceKey,L"NativePresentExecuteHardwareResetState",&hardwareResetState)',
        'WriteRegistryDWORD(deviceKey,L"NativePresentExecuteHardwareResetCallerRva",&hardwareResetCallerRva)',
    ):
        if reset_provenance.count(fragment) != 1:
            fail(f"Present execution reset provenance must retain its optional transaction: {fragment}")
    if reset_provenance_body.count('L"NativePresentExecuteResetProvenanceValid"') != 2 or \
       reset_provenance_body.count("ZwClose(deviceKey)") != 1:
        fail("Present execution reset provenance must have one independent commit marker and one registry handle")
    require_order(
        reset_provenance,
        (
            'WriteRegistryDWORD(deviceKey,L"NativePresentExecuteResetProvenanceValid",&unavailable)',
            'WriteRegistryDWORD(deviceKey,L"NativePresentExecuteHardwareResetState",&hardwareResetState)',
            'WriteRegistryDWORD(deviceKey,L"NativePresentExecuteHardwareResetCallerRva",&hardwareResetCallerRva)',
            'WriteRegistryDWORD(deviceKey,L"NativePresentExecuteResetProvenanceValid",&available)',
            "ZwClose(deviceKey);",
        ),
        "Present execution reset provenance must publish its payload before its optional commit marker",
    )

    copy_probe_fields = [
        "FenceId",
        "SampleCount",
        "SourceRgbNonzero",
        "DestinationRgbNonzero",
        "SourceHash",
        "DestinationHash",
        "SourceFirstPixel",
        "DestinationFirstPixel",
        "SourceResourceId",
        "DestinationResourceId",
        "RectCount",
        "HostPresentCount",
        "HostPresentResult",
    ]
    copy_probe_matches = re.findall(
        r"\bstruct\s+VIOGPU_NATIVE_PRESENT_COPY_PROBE\s*\{(?P<body>.*?)\}\s*;",
        VIOGPU_HEADER_SOURCE,
        re.DOTALL,
    )
    if len(copy_probe_matches) != 1 or \
       re.findall(r"\bDWORD\s+([A-Za-z0-9_]+)\s*;", copy_probe_matches[0]) != copy_probe_fields:
        fail("adapter must expose one stable Present copy-probe record")
    copy_probe_declaration = (
        "VOIDRecordNativePresentCopyProbe(_In_constVIOGPU_NATIVE_PRESENT_COPY_PROBE*probe);"
    )
    for fragment in (
        copy_probe_declaration,
        "volatileLONGm_NativePresentCopyProbeState;",
        "volatileLONGm_NativePresentCopyProbeSequence;",
    ):
        if adapter_header.count(fragment) != 1:
            fail(f"adapter must retain one low-frequency Present copy probe: {fragment}")
    for fragment in (
        "m_NativePresentCopyProbeState=0;",
        "m_NativePresentCopyProbeSequence=0;",
    ):
        if constructor.count(fragment) != 1:
            fail(f"adapter construction must reset Present copy-probe state: {fragment}")
    for fragment in (
        "InterlockedExchange(&m_NativePresentCopyProbeState,3);",
        'WriteRegistryDWORD(deviceKey,L"NativePresentCopyProbeSequence",&presentCopyProbeSequence)',
        "InterlockedExchange(&m_NativePresentCopyProbeSequence,0);",
        "InterlockedExchange(&m_NativePresentCopyProbeState,0);",
    ):
        if start_recorder.count(fragment) != 1:
            fail(f"StartDevice must invalidate and reopen the Present copy probe: {fragment}")

    copy_probe_body = function_body("VioGpuDod::RecordNativePresentCopyProbe", VIOGPU_SOURCE)
    copy_probe = canonical_code(copy_probe_body)
    for fragment in (
        "probe==NULL||probe->SampleCount==0||probe->HostPresentCount==0",
        "LONGdesiredState=probe->SourceRgbNonzero==0?1:2;",
        "InterlockedCompareExchange(&m_NativePresentCopyProbeState,desiredState,0)",
        "InterlockedCompareExchange(&m_NativePresentCopyProbeState,desiredState,1)==1",
        "InterlockedIncrement(&m_NativePresentCopyProbeSequence)",
        'WriteRegistryDWORD(deviceKey,L"NativePresentCopyProbeSequence",&invalidSequence)',
        'WriteRegistryDWORD(deviceKey,L"NativePresentCopyProbeSequence",&sequence)',
    ):
        if copy_probe.count(fragment) != 1:
            fail(f"Present copy probe must retain one black-to-color registry transaction: {fragment}")
    for field in copy_probe_fields:
        if copy_probe_body.count(f'L"NativePresentCopyProbe{field}"') != 1:
            fail(f"Present copy probe must write exactly one NativePresentCopyProbe{field} value")
    if copy_probe_body.count('L"NativePresentCopyProbeState"') != 1 or \
       copy_probe_body.count("ZwClose(deviceKey)") != 1:
        fail("Present copy probe must publish one state payload and close one registry handle")
    require_order(
        copy_probe,
        (
            'WriteRegistryDWORD(deviceKey,L"NativePresentCopyProbeSequence",&invalidSequence)',
            "for(UINTindex=0;NT_SUCCESS(writeStatus)&&index<ARRAYSIZE(values);++index)",
            'WriteRegistryDWORD(deviceKey,L"NativePresentCopyProbeSequence",&sequence)',
            "ZwClose(deviceKey);",
        ),
        "Present copy probe must commit its sequence after every sampled value",
    )

    fault_notify_body = function_body("VioGpuDod::NotifyNativeSubmissionFault", VIOGPU_SOURCE)
    fault_notify = canonical_code(fault_notify_body)
    for fragment in (
        "InterlockedCompareExchange(&m_NativeSubmissionFaultDiagnosticRecorded,1,0)==0",
        "reinterpret_cast<ULONG_PTR>(_ReturnAddress())",
        "InterlockedCompareExchange(&m_NativePresentExecutionDiagnosticRecorded,0,0)",
        "InterlockedExchange(&m_NativeSubmissionFaultCallerRva,",
        "InterlockedExchange(&m_NativeSubmissionFaultExecutionDiagnosticState,executionDiagnosticState);",
        "InterlockedExchange(&m_NativeSubmissionFaultPresentSubmitStage,static_cast<LONG>(presentSubmitStage));",
        "InterlockedExchange(&m_NativeSubmissionFaultPresentSubmitStatus,static_cast<LONG>(presentSubmitStatus));",
        "InterlockedExchange(&m_NativeSubmissionFaultPresentSubmitDetail,static_cast<LONG>(presentSubmitDetail));",
        "KeMemoryBarrier();",
        "InterlockedExchange(&m_NativeSubmissionFaultDiagnosticRecorded,2);",
    ):
        if fault_notify.count(fragment) != 1:
            fail(f"submission-fault provenance must retain one nonpaged first-caller transaction: {fragment}")
    require_order(
        fault_notify,
        (
            "InterlockedCompareExchange(&m_NativeSubmissionFaultDiagnosticRecorded,1,0)==0",
            "InterlockedExchange(&m_NativeSubmissionFaultExecutionDiagnosticState,executionDiagnosticState);",
            "InterlockedExchange(&m_NativeSubmissionFaultPresentSubmitStage,static_cast<LONG>(presentSubmitStage));",
            "InterlockedExchange(&m_NativeSubmissionFaultPresentSubmitStatus,static_cast<LONG>(presentSubmitStatus));",
            "InterlockedExchange(&m_NativeSubmissionFaultPresentSubmitDetail,static_cast<LONG>(presentSubmitDetail));",
            "KeMemoryBarrier();",
            "InterlockedExchange(&m_NativeSubmissionFaultDiagnosticRecorded,2);",
            "RequestHardwareResetAtAnyIrql();",
        ),
        "submission-fault caller and claim provenance must commit before reset publication",
    )
    if "PAGED_CODE()" in fault_notify_body or "WriteRegistryDWORD(" in fault_notify_body or \
       VIOGPU_HEADER_SOURCE.count("__declspec(noinline) void NotifyNativeSubmissionFault(") != 1:
        fail("submission-fault provenance capture must remain nonpaged and preserve its caller frame")

    present = canonical_code(function_body("BuildAllocationBlit", WDDM_DDI_CODE))
    if "STATUS_NOT_SUPPORTED" in present:
        fail(
            "Present must not return STATUS_NOT_SUPPORTED: dxgkrnl rejects it as an "
            "invalid NTSTATUS and stops presenting on the adapter"
        )
    for reason_name in tuple(expected_reasons)[1:]:
        if present.count(reason_name) != 1:
            fail(f"Present must map one rejection path to {reason_name}")
    if present.count("RecordPresentDiagnostic(context,present,source,destination,reason,status);") != 1 or \
       present.count("RecordPresentDiagnostic(context,present,source,destination,lateReason,status);") != 1:
        fail("Present must persist the first classified rejection before returning it")

    if not PRESENT_DIAGNOSTIC_SCRIPT_PATH.is_file():
        fail("native Present diagnostic reader is missing")
    reader = PRESENT_DIAGNOSTIC_SCRIPT_PATH.read_text(encoding="utf-8")
    reset_provenance_value_names = [
        "NativePresentExecuteResetProvenanceValid",
        "NativePresentExecuteHardwareResetState",
        "NativePresentExecuteHardwareResetCallerRva",
    ]
    for value_name in ["NativePresentDiagnosticEpoch", "NativePresentReason"] + value_names + \
            execution_value_names + reset_provenance_value_names:
        if reader.count(value_name) < 2:
            fail(f"native Present diagnostic reader must require and report {value_name}")
    reader_reason_block = re.search(
        r"^\$reasonNames\s*=\s*@\{(?P<body>.*?)^\}", reader, re.MULTILINE | re.DOTALL
    )
    if reader_reason_block is None:
        fail("native Present diagnostic reader reason map is missing")
    reader_reasons = {
        int(value): name
        for value, name in re.findall(
            r"^\s*([0-9]+)\s*=\s*'([A-Za-z0-9]+)'\s*$",
            reader_reason_block.group("body"),
            re.MULTILINE,
        )
    }
    expected_reader_reasons = {
        value: name.removeprefix("VioGpuWddmPresentDiagnostic")
        for name, value in expected_reasons.items()
        if value != 0
    }
    if reader_reasons != expected_reader_reasons:
        fail(f"native Present diagnostic reader reason map drifted: {reader_reasons}")
    for fragment in (
        "Get-ItemPropertyValue -LiteralPath $registryPath -Name 'NativePresentDiagnosticEpoch'",
        "if ($epoch -eq 0 -or ($epoch -band 1) -ne 0 -or",
        "$epochBefore -ne $epoch -or $epochAfter -ne $epoch",
        "$reasonBefore -ne $reason -or $reasonAfter -ne $reason",
        "$executeStageBefore -ne $executeStage -or $executeStageAfter -ne $executeStage",
        "if ($reason -eq 0 -and $executeStage -eq 0)",
        "if ($reason -ne 0)",
        "if ($submissionFaultProvenanceAvailable)",
        "if ($executeStage -ne 0)",
        "if ($resetProvenanceAvailable)",
    ):
        if reader.count(fragment) < 1:
            fail(f"native Present diagnostic reader must honor independent commit markers: {fragment}")
    fixture = PRESENT_DIAGNOSTIC_TEST_PATH.read_text(encoding="utf-8")
    for fragment in (
        "$values['NativePresentDiagnosticEpoch'] = 2",
        "$values['NativePresentSubmissionFaultCallerRva'] = 0x4321",
        "$result.SubmissionFaultExecutionDiagnosticState -ne 'Consumed (2)'",
        "$values['NativePresentSubmissionFaultPresentSubmitStage'] = 7",
        "$result.SubmissionFaultPresentSubmitStage -ne 'PassiveQueue (7)'",
        "$result.SubmissionFaultPresentSubmitStatus -ne '0xC00000A3'",
        "$result.SubmissionFaultPresentSubmitDetail -ne '0x00030201'",
        "$presentOnlyValues['NativePresentExecuteStage'] = 0",
        "NativePresentDiagnosticEpoch = 2",
        "NativePresentReason = 0",
        "$null -ne $presentOnly.PSObject.Properties['ExecuteStage']",
        "$null -ne $executionOnly.PSObject.Properties['Reason']",
        "$executionOnly.ExecuteResetProvenanceAvailable",
        "$null -ne $executionOnly.PSObject.Properties['ExecuteHardwareResetState']",
        "$stateTransitionValues['NativePresentExecuteStage'] = 22",
        "$stateTransition.ExecuteStage -ne 'StateTransition (22)'",
        "$staleEpochValues['NativePresentDiagnosticEpoch'] = 3",
        "throw 'Stale Present diagnostic epoch was not rejected.'",
        "EpochBefore = 2",
        "EpochAfter = 4",
        "throw 'Racing Present diagnostic marker snapshot was not rejected.'",
    ):
        if fixture.count(fragment) != 1:
            fail(f"Native Present decoder fixture must cover independent marker generations: {fragment}")
    if re.search(r"\b(?:Set-ItemProperty|New-ItemProperty|Remove-ItemProperty|pnputil|devcon)\b", reader, re.IGNORECASE):
        fail("native Present diagnostic reader must remain read-only")


def check_native_driver_caps_contract() -> None:
    viogpu = canonical_code(VIOGPU_CODE)
    for fragment in (
        "staticconstULONGVIOGPU_WIN7_DRIVERCAPS_SIZE=FIELD_OFFSET(DXGK_DRIVERCAPS,PreemptionCaps);",
        "static_assert(VIOGPU_WIN7_DRIVERCAPS_SIZE==528,",
    ):
        if viogpu.count(fragment) != 1:
            fail(f"Native Context must pin the 528-byte Win7 DXGK_DRIVERCAPS prefix: {fragment}")

    helper = canonical_code(function_body("VioGpuQueryNativeDriverCaps", VIOGPU_CODE))
    for fragment in (
        # The reply extent follows the buffer dxgkrnl supplied, not the mode.
        "constBOOLEANfullCaps=queryAdapterInfo->OutputDataSize>=sizeof(DXGK_DRIVERCAPS);",
        "ULONGrequiredSize=fullCaps?(ULONG)sizeof(DXGK_DRIVERCAPS):VIOGPU_WIN7_DRIVERCAPS_SIZE;",
        "queryAdapterInfo->OutputDataSize<requiredSize",
        "returnSTATUS_BUFFER_TOO_SMALL;",
        "RtlZeroMemory(driverCaps,requiredSize);",
        # WDDM 1.2 and the render engine topology are unconditional: the render
        # engine exists in both registrations, and a display-mode adapter that
        # advertised zero nodes broke CreateContext and left D3D no feature levels.
        "driverCaps->WDDMVersion=DXGKDDI_WDDMv2;",
        "driverCaps->HighestAcceptableAddress.QuadPart=(ULONG64)-1;",
        "if(pointerEnabled&&!renderOnly)",
        "driverCaps->MaxPointerWidth=POINTER_SIZE;",
        "driverCaps->MaxPointerHeight=POINTER_SIZE;",
        "driverCaps->PointerCaps.Color=1;",
        "driverCaps->PointerCaps.MaskedColor=1;",
        "driverCaps->SchedulingCaps.MultiEngineAware=1;",
        "driverCaps->SchedulingCaps.PreemptionAware=0;",
        "driverCaps->SchedulingCaps.CancelCommandAware=0;",
        "driverCaps->GpuEngineTopology.NbAsymetricProcessingNodes=1;",
        "driverCaps->MemoryManagementCaps.VirtualAddressingSupported=0;",
        "driverCaps->MemoryManagementCaps.GpuMmuSupported=0;",
        "driverCaps->MemoryManagementCaps.IoMmuSupported=0;",
        # These two live past the Win7 prefix, so they need the full structure.
        "if(fullCaps)",
        "driverCaps->PreemptionCaps.GraphicsPreemptionGranularity=D3DKMDT_GRAPHICS_PREEMPTION_DMA_BUFFER_BOUNDARY;",
        "driverCaps->PreemptionCaps.ComputePreemptionGranularity=D3DKMDT_COMPUTE_PREEMPTION_DMA_BUFFER_BOUNDARY;",
        "driverCaps->SupportPerEngineTDR=1;",
    ):
        if helper.count(fragment) != 1:
            fail(f"Native Context DriverCaps must publish the render engine in both modes: {fragment}")

    # The mode must no longer gate scheduling or topology.
    topology = helper.find("driverCaps->GpuEngineTopology.NbAsymetricProcessingNodes=1;")
    preempt_guard = helper.find("if(fullCaps)")
    if topology < 0 or preempt_guard < 0 or topology > preempt_guard:
        fail("Native Context DriverCaps must publish engine topology before the full-structure guard")
    if "if(renderOnly)" in helper:
        fail("Native Context DriverCaps must not gate GPU scheduling caps on render-only mode")
    if helper.count("RtlZeroMemory(") != 1:
        fail("Native Context DriverCaps must zero exactly the selected versioned structure extent")

    # Match before whitespace compaction: #endif followed by driverCaps is still
    # a token boundary in C++, though compact_code joins their spelling.
    helper_fields = set(re.findall(r"\bdriverCaps\s*->\s*([A-Za-z_][A-Za-z0-9_]*)",
                                  function_body("VioGpuQueryNativeDriverCaps", VIOGPU_CODE)))
    expected_helper_fields = {
        "WDDMVersion",
        "HighestAcceptableAddress",
        "MaxPointerWidth",
        "MaxPointerHeight",
        "PointerCaps",
        "SchedulingCaps",
        "GpuEngineTopology",
        "PreemptionCaps",
        "SupportPerEngineTDR",
        "MemoryManagementCaps",
        "FlipCaps",
        # Overlay caps exist only while the one-shot MultiPlaneOverlayProbe switch
        # is armed. Without an overlay plane dxgkrnl has no independent-flip path,
        # so every frame goes through DWM; the probe lets the OS ask about MPO
        # while CheckMultiPlaneOverlaySupport3 still refuses every plane.
        "MaxOverlays",
        "SupportMultiPlaneOverlay",
        # Measured 2026-09-17: every present arrived as a pure Blt and
        # NativeDisplayFlipPresentCalls stayed 0, so the desktop composites in
        # blt model and each DWM frame costs a full-surface copy in the guest.
        # SupportDirectFlip is the documented cap that lets dxgkrnl flip DWM's
        # surface instead; MaxQueuedFlipOnVSync is the queue depth it may use.
        "SupportDirectFlip",
        "MaxQueuedFlipOnVSync",
    }
    if helper_fields != expected_helper_fields:
        fail(f"Native Context DriverCaps helper writes an unexpected capability field: {helper_fields}")
    # WDDM 2.0 refuses a display adapter without FlipOnVSyncMmIo; no other flip
    # capability has a DIRQL implementation behind it.
    if helper.count("driverCaps->FlipCaps.") != 1 or \
       "if(!renderOnly){driverCaps->FlipCaps.FlipOnVSyncMmIo=1;" not in helper:
        fail("Native Context DriverCaps must advertise exactly FlipOnVSyncMmIo, and only for a display adapter")
    # The overlay plane may only appear for a display adapter and only while the
    # one-shot probe is armed -- an unconditional overlay cap would promise
    # dxgkrnl a flip path that CheckMultiPlaneOverlaySupport3 refuses.
    if "if(VioGpuWddmIsOverlayProbeRegistration()){driverCaps->MaxOverlays=1;driverCaps->SupportMultiPlaneOverlay=1;}" \
            not in helper:
        fail("overlay caps must be gated on the one-shot overlay probe, inside the display-adapter branch")
    # Direct flip promises dxgkrnl this adapter can scan out a flipped primary.
    # It may only appear for a display adapter, and both scanout segments must
    # carry the matching DirectFlip flag or dxgkrnl refuses the path anyway.
    if "driverCaps->SupportDirectFlip=1;driverCaps->MaxQueuedFlipOnVSync=1;}" not in helper:
        fail("direct-flip caps must be set inside the display-adapter branch")
    if "VioGpuWddmIsDirectFlipTrial" in helper:
        fail("direct-flip caps must not depend on a one-shot trial")
    # dxgkrnl 10.0.26100 leaves legacy display-state synchronization for any
    # adapter reporting WDDMVersion >= 2.3 and then, when DWM destroys the
    # scanned-out primary, calls DxgkDdiSetVidPnSourceAddressWithMultiPlaneOverlay3
    # for plane 0 without a NULL check (0x3B, PC 0, dwm.exe on 58505). A display
    # adapter may therefore claim 2.3 only while that slot is really registered,
    # and must fall back to 2.2 -- still Advanced Color's floor -- otherwise.
    mpo3_fallback = "if(!renderOnly&&!VioGpuWddmIsMpo3Registration()){driverCaps->WDDMVersion=DXGKDDI_WDDMv2_2;}"
    claim_23 = helper.find("driverCaps->WDDMVersion=DXGKDDI_WDDMv2_3;")
    if helper.count(mpo3_fallback) != 1 or claim_23 < 0 or helper.find(mpo3_fallback) < claim_23:
        fail("a display adapter may report WDDM 2.3 only while the MPO3 flip DDI is registered")
    if canonical_code(function_body("VioGpuWddmRegistersMpo3", DRIVER_CODE)) != (
            "PAGED_CODE();#if(DXGKDDI_INTERFACE_VERSION>=DXGKDDI_INTERFACE_VERSION_WDDM2_3)"
            "returninitialData->DxgkDdiSetVidPnSourceAddressWithMultiPlaneOverlay3!=NULL;"
            "#elseUNREFERENCED_PARAMETER(initialData);returnFALSE;#endif"):
        fail("the MPO3 registration flag must be read from the built DRIVER_INITIALIZATION_DATA slot")
    if canonical_code(function_body("VioGpuWddmIsMpo3Registration", DRIVER_CODE)) != \
            "returng_VioGpuWddmMpo3Registration;":
        fail("VioGpuWddmIsMpo3Registration must report only the recorded table slot")
    segment = canonical_code(function_body("InitializeSegmentDescriptor", WDDM_DDI_CODE))
    if segment.count("descriptor->Flags.DirectFlip=TRUE;") != 1 or "VioGpuWddmIsDirectFlipTrial" in segment:
        fail("shared segment descriptor initializer must enable DirectFlip for both scanout segments")
    for segment_query in ("QuerySegment", "QuerySegmentVersioned", "QuerySegment4"):
        if "InitializeSegmentDescriptor" not in function_body(segment_query, WDDM_DDI_CODE):
            fail(f"{segment_query} must use the shared segment descriptor initializer")

    query_body = function_body("VioGpuDod::QueryAdapterInfo", VIOGPU_CODE)
    driver_caps_case = re.search(
        r"case\s+DXGKQAITYPE_DRIVERCAPS\s*:\s*\{\s*"
        r"#if\s+defined\(VIOGPU_NATIVE_CONTEXT\)\s*"
        r"status\s*=\s*VioGpuQueryNativeDriverCaps\(pQueryAdapterInfo,\s*IsPointerEnabled\(\),\s*IsRenderOnly\(\)\);\s*"
        r"#if\s*\(DXGKDDI_INTERFACE_VERSION\s*>=\s*DXGKDDI_INTERFACE_VERSION_WDDM2_3\)\s*(?P<color>.*?)#endif\s*"
        r"#else(?P<display>.*?)#endif\s*break\s*;\s*\}",
        query_body,
        re.DOTALL,
    )
    if driver_caps_case is None:
        fail("DriverCaps dispatch must isolate the conditional Native Context output from the display-only structure")
    color_caps = canonical_code(driver_caps_case.group("color"))
    require_order(color_caps, ("pQueryAdapterInfo->OutputDataSize>=sizeof(DXGK_DRIVERCAPS)",
                  "QueryDisplayColor(&colorCaps)&&IsNativeHdrModeAvailable()",
                  "driverCaps->ColorTransformCaps.Gamma_Dxgi1=1;",
                  "driverCaps->ColorTransformCaps.Transform_3x4Matrix_HighColor=1;"),
                  "Advanced Color caps require a full reply and negotiated native HDR")
    display_caps = canonical_code(driver_caps_case.group("display"))
    for fragment in (
        "pQueryAdapterInfo->OutputDataSize<sizeof(DXGK_DRIVERCAPS)",
        "RtlZeroMemory(pDriverCaps,pQueryAdapterInfo->OutputDataSize);",
        "pDriverCaps->WDDMVersion=DXGKDDI_WDDMv1_2;",
        "pDriverCaps->SupportNonVGA=TRUE;",
        "pDriverCaps->SupportSmoothRotation=TRUE;",
    ):
        if display_caps.count(fragment) != 1:
            fail(f"display-only DriverCaps behavior must remain unchanged: {fragment}")

    wddm_query = function_body("VioGpuWddmQueryAdapterInfo", WDDM_DDI_CODE)
    if re.search(r"\bdriverCaps\s*->", wddm_query):
        fail("the WDDM QueryAdapterInfo wrapper must not overwrite the versioned DriverCaps helper")


def check_registration_helper(sources: dict[Path, str]) -> None:
    helper_definitions = list(
        re.finditer(
            rf'\bextern\s+"C"\s+NTSTATUS\s+{REGISTRATION_HELPER}\s*\(', DRIVER_CODE
        )
    )
    if len(helper_definitions) != 1:
        fail("registration helper must have exactly one C-linkage definition")

    body, helper_start, helper_end = function_body_span(REGISTRATION_HELPER)
    normalized = re.sub(r"\s+", " ", body).strip()
    expected = (
        "PAGED_CODE(); "
        "BOOLEAN renderOnly = VioGpuWddmReadRenderOnly(registryPath); "
        "g_VioGpuWddmRenderOnlyRegistration = renderOnly; "
        "g_VioGpuWddmConnectorTimingModel = VioGpuWddmReadConnectorTimingModel(registryPath); "
        "g_VioGpuWddmOverlayProbe = VioGpuWddmReadOverlayProbe(registryPath); "
        "DRIVER_INITIALIZATION_DATA initialData; "
        "VioGpuWddmBuildInitializationData(&initialData, renderOnly); "
        # DriverCaps reports the 2.3 model only when the MPO3 flip slot is filled;
        # the flag is read back from the table actually handed to DxgkInitialize.
        "g_VioGpuWddmMpo3Registration = VioGpuWddmRegistersMpo3(&initialData); "
        "WPP_INIT_TRACING(driverObject, registryPath); "
        "NTSTATUS status = DxgkInitialize(driverObject, registryPath, &initialData); "
        "if (!NT_SUCCESS(status)) { WPP_CLEANUP(NULL); } "
        "return status;"
    )
    if normalized != expected:
        fail("registration helper must contain only the exact initialization and cleanup sequence")

    helper_occurrences = source_occurrences(sources, rf"\b{REGISTRATION_HELPER}\b")
    if len(helper_occurrences) != 2 or any(path != DRIVER_SOURCE_PATH for path, _ in helper_occurrences):
        locations = ", ".join(path.as_posix() for path, _ in helper_occurrences)
        fail(f"registration helper must occur only at its definition and DriverEntry call; found: {locations or 'none'}")

    driver_entry = canonical_code(function_body("DriverEntry"))
    if driver_entry != "PAGED_CODE();returnVioGpuWddmInitializeMiniport(driverObject,registryPath);":
        fail("DriverEntry must call the registration helper exactly once")

    initialize_calls = source_occurrences(sources, r"\bDxgkInitialize\s*\(")
    if len(initialize_calls) != 1:
        locations = ", ".join(path.as_posix() for path, _ in initialize_calls)
        fail(f"target must contain exactly one DxgkInitialize call; found: {locations or 'none'}")

    call_path, call_offset = initialize_calls[0]
    if call_path != DRIVER_SOURCE_PATH or not helper_start <= call_offset < helper_end:
        fail("the target's only DxgkInitialize call must be inside the registration helper")

    unload_definitions = [
        (path, source)
        for path, source in sources.items()
        if re.search(r"\bVioGpuDodUnload\s*\([^;{}]*\)\s*\{", source, re.DOTALL)
    ]
    if len(unload_definitions) != 1:
        fail(f"target must contain exactly one VioGpuDodUnload definition; found {len(unload_definitions)}")
    unload_body = function_body("VioGpuDodUnload", unload_definitions[0][1])
    if len(re.findall(r"\bWPP_CLEANUP\s*\(\s*NULL\s*\)\s*;", unload_body)) != 1:
        fail("registered unload callback must clean up WPP exactly once after successful initialization")
def check_callback_table() -> None:
    body = function_body("VioGpuWddmBuildInitializationData")
    # Check the opt-in branch exactly, then run the unchanged WDDM2.0 sequence
    # contract against its default branch. Neither branch may add unreviewed DDIs.
    advanced_version = re.compile(
        r"#if\s*\(DXGKDDI_INTERFACE_VERSION\s*>=\s*DXGKDDI_INTERFACE_VERSION_WDDM2_3\)\s*"
        r"initialData->Version\s*=\s*DXGKDDI_INTERFACE_VERSION_WDDM2_3;\s*#else\s*"
        r"initialData->Version\s*=\s*DXGKDDI_INTERFACE_VERSION_WDDM2_0;\s*#endif"
    )
    body, count = advanced_version.subn("initialData->Version = DXGKDDI_INTERFACE_VERSION_WDDM2_0;", body)
    if count != 1:
        fail("Advanced Color registration must preserve the exact default2.0/opt-in2.3 version selection")
    advanced_callbacks = re.compile(
        r"#if\s*\(DXGKDDI_INTERFACE_VERSION\s*>=\s*DXGKDDI_INTERFACE_VERSION_WDDM2_3\)\s*"
        r"initialData->DxgkDdiSetTargetAdjustedColorimetry\s*=\s*VioGpuWddmSetTargetAdjustedColorimetry;\s*"
        r"initialData->DxgkDdiSetTargetGamma\s*=\s*VioGpuWddmSetTargetGamma;\s*"
        r"initialData->DxgkDdiSetTimingsFromVidPn\s*=\s*VioGpuWddmSetTimingsFromVidPn;\s*"
        r"initialData->DxgkDdiUpdateMonitorLinkInfo\s*=\s*VioGpuWddmUpdateMonitorLinkInfo;\s*"
        # The MPO set is registered whole or not at all: dxgkrnl fails adapter
        # start (CM_PROB_FAILED_POST_START) when the caps are advertised without
        # the check and flip DDIs, so all three share the one-shot probe gate.
        r"if\s*\(g_VioGpuWddmOverlayProbe\)\s*\{\s*"
        r"initialData->DxgkDdiGetMultiPlaneOverlayCaps\s*=\s*VioGpuWddmGetMultiPlaneOverlayCaps;\s*"
        r"initialData->DxgkDdiCheckMultiPlaneOverlaySupport3\s*=\s*VioGpuWddmCheckMultiPlaneOverlaySupport3;\s*"
        r"initialData->DxgkDdiSetVidPnSourceAddressWithMultiPlaneOverlay3\s*=\s*VioGpuWddmSetVidPnSourceAddressMpo3;\s*\}\s*"
        r"#if\s+defined\(VIOGPU_ADVANCED_COLOR_CONNECTION_DDIS\)\s*"
        r"initialData->DxgkDdiDisplayDetectControl\s*=\s*VioGpuWddmDisplayDetectControl;\s*"
        r"initialData->DxgkDdiQueryConnectionChange\s*=\s*VioGpuWddmQueryConnectionChange;\s*#endif\s*#endif"
    )
    body, count = advanced_callbacks.subn("", body)
    if count != 1:
        fail("Advanced Color callbacks must remain an exact conditional display-only registration")
    # CommitVidPn is withheld only under the connector timing model, because
    # DXGKDDI_SETTIMINGSFROMVIDPN replaces it and offering both leaves dxgkrnl
    # reporting SupportSetTimingsFromVidPn=0. The guard must be exactly this:
    # anything else risks a build that registers neither way to set a mode.
    commit_guard = re.compile(
        r"if\s*\(\s*!\s*g_VioGpuWddmConnectorTimingModel\s*\)\s*\{\s*"
        r"initialData->DxgkDdiCommitVidPn\s*=\s*VioGpuDodCommitVidPn;\s*\}"
    )
    body, count = commit_guard.subn("initialData->DxgkDdiCommitVidPn = VioGpuDodCommitVidPn;", body)
    if count != 1:
        fail("CommitVidPn must be registered unless the connector timing model is selected")
    zero_initialization = re.findall(
        r"\bRtlZeroMemory\s*\(\s*initialData\s*,\s*sizeof\s*\(\s*\*\s*initialData\s*\)\s*\)\s*;",
        body,
    )
    if len(zero_initialization) != 1:
        fail("callback table must zero DRIVER_INITIALIZATION_DATA exactly once")

    # DriverCaps publishes WDDM 1.2 and the render engine in both modes, so the
    # registered interface must be WDDM 1.2 in both modes.  A WIN7 table paired
    # with 1.2 capabilities is self-contradictory and the D3D runtime rejects
    # the adapter before loading any user-mode driver.
    version_assignment = re.findall(
        r"\binitialData\s*->\s*Version\s*=\s*DXGKDDI_INTERFACE_VERSION_WDDM2_0\s*;",
        body,
    )
    if len(version_assignment) != 1:
        fail("the callback table must register WDDM 2.0 in both modes to match DriverCaps")

    callbacks = {
        "DxgkDdiAddDevice": "VioGpuDodAddDevice",
        "DxgkDdiStartDevice": "VioGpuDodStartDevice",
        "DxgkDdiStopDevice": "VioGpuDodStopDevice",
        "DxgkDdiResetDevice": "VioGpuDodResetDevice",
        "DxgkDdiRemoveDevice": "VioGpuDodRemoveDevice",
        "DxgkDdiDispatchIoRequest": "VioGpuDodDispatchIoRequest",
        "DxgkDdiInterruptRoutine": "VioGpuDodInterruptRoutine",
        "DxgkDdiDpcRoutine": "VioGpuDodDpcRoutine",
        "DxgkDdiQueryChildRelations": "VioGpuDodQueryChildRelations",
        "DxgkDdiQueryChildStatus": "VioGpuDodQueryChildStatus",
        "DxgkDdiQueryDeviceDescriptor": "VioGpuDodQueryDeviceDescriptor",
        "DxgkDdiSetPowerState": "VioGpuDodSetPowerState",
        "DxgkDdiNotifyAcpiEvent": "VioGpuWddmNotifyAcpiEvent",
        "DxgkDdiUnload": "VioGpuDodUnload",
        "DxgkDdiQueryInterface": "VioGpuDodQueryInterface",
        "DxgkDdiControlEtwLogging": "VioGpuWddmControlEtwLogging",
        "DxgkDdiQueryAdapterInfo": "VioGpuWddmQueryAdapterInfo",
        "DxgkDdiCreateDevice": "VioGpuWddmCreateDevice",
        "DxgkDdiDestroyDevice": "VioGpuWddmDestroyDevice",
        "DxgkDdiCreateAllocation": "VioGpuWddmCreateAllocation",
        "DxgkDdiDestroyAllocation": "VioGpuWddmDestroyAllocation",
        "DxgkDdiDescribeAllocation": "VioGpuWddmDescribeAllocation",
        "DxgkDdiGetStandardAllocationDriverData": "VioGpuWddmGetStandardAllocationDriverData",
        "DxgkDdiOpenAllocation": "VioGpuWddmOpenAllocation",
        "DxgkDdiCloseAllocation": "VioGpuWddmCloseAllocation",
        "DxgkDdiCreateContext": "VioGpuWddmCreateContext",
        "DxgkDdiDestroyContext": "VioGpuWddmDestroyContext",
        "DxgkDdiBuildPagingBuffer": "VioGpuWddmBuildPagingBuffer",
        "DxgkDdiRender": "VioGpuWddmRender",
        "DxgkDdiRenderKm": "VioGpuWddmRenderKm",
        "DxgkDdiPresent": "VioGpuWddmPresent",
        "DxgkDdiPatch": "VioGpuWddmPatch",
        "DxgkDdiSubmitCommand": "VioGpuWddmSubmitCommand",
        "DxgkDdiPreemptCommand": "VioGpuWddmPreemptCommand",
        "DxgkDdiQueryCurrentFence": "VioGpuWddmQueryCurrentFence",
        "DxgkDdiResetFromTimeout": "VioGpuWddmResetFromTimeout",
        "DxgkDdiRestartFromTimeout": "VioGpuWddmRestartFromTimeout",
        "DxgkDdiCollectDbgInfo": "VioGpuWddmCollectDbgInfo",
        "DxgkDdiControlInterrupt": "VioGpuWddmControlInterrupt",
        "DxgkDdiEscape": "VioGpuWddmEscape",
    }
    display_callbacks = {
        "DxgkDdiSetPalette": "VioGpuWddmSetPalette",
        "DxgkDdiSetPointerPosition": "VioGpuDodSetPointerPosition",
        "DxgkDdiSetPointerShape": "VioGpuDodSetPointerShape",
        "DxgkDdiIsSupportedVidPn": "VioGpuDodIsSupportedVidPn",
        "DxgkDdiRecommendFunctionalVidPn": "VioGpuDodRecommendFunctionalVidPn",
        "DxgkDdiEnumVidPnCofuncModality": "VioGpuDodEnumVidPnCofuncModality",
        "DxgkDdiSetVidPnSourceAddress": "VioGpuWddmSetVidPnSourceAddress",
        "DxgkDdiSetVidPnSourceVisibility": "VioGpuDodSetVidPnSourceVisibility",
        "DxgkDdiCommitVidPn": "VioGpuDodCommitVidPn",
        "DxgkDdiUpdateActiveVidPnPresentPath": "VioGpuDodUpdateActiveVidPnPresentPath",
        "DxgkDdiRecommendMonitorModes": "VioGpuDodRecommendMonitorModes",
        "DxgkDdiGetScanLine": "VioGpuWddmGetScanLine",
        "DxgkDdiQueryVidPnHWCapability": "VioGpuDodQueryVidPnHWCapability",
    }
    # Engine/scheduler DDIs, owed in both modes because SchedulingCaps
    # advertises MultiEngineAware unconditionally.  DxgkDdiCancelCommand stays
    # registered even though CancelCommandAware is now 0: dxgkrnl ignores the
    # slot at DXGKDDI_INTERFACE_VERSION_WIN8, and keeping the assignment means
    # raising the registered version later needs no second change here.
    engine_callbacks = {
        "DxgkDdiCancelCommand": "VioGpuWddmCancelCommand",
        "DxgkDdiQueryDependentEngineGroup": "VioGpuWddmQueryDependentEngineGroup",
        "DxgkDdiQueryEngineStatus": "VioGpuWddmQueryEngineStatus",
        "DxgkDdiResetEngine": "VioGpuWddmResetEngine",
        "DxgkDdiGetNodeMetadata": "VioGpuWddmGetNodeMetadata",
        "DxgkDdiCalibrateGpuClock": "VioGpuWddmCalibrateGpuClock",
        "DxgkDdiSetStablePowerState": "VioGpuWddmSetStablePowerState",
    }
    all_callbacks = {**callbacks, **engine_callbacks, **display_callbacks}
    for member, callback in all_callbacks.items():
        assignments = re.findall(
            rf"\binitialData\s*->\s*{re.escape(member)}\s*=\s*{re.escape(callback)}\s*;", body
        )
        if len(assignments) != 1:
            fail(f"callback table must assign {member} to {callback} exactly once")

    assignment_members = re.findall(r"\binitialData\s*->\s*(\w+)\s*=", body)
    expected_members = ["Version", *all_callbacks]
    if sorted(assignment_members) != sorted(expected_members):
        fail("callback table contains an unexpected, missing, or duplicate initialData assignment")

    expected_statements = [
        "RtlZeroMemory(initialData, sizeof(*initialData));",
        "initialData->Version = DXGKDDI_INTERFACE_VERSION_WDDM2_0;",
        *(f"initialData->{member} = {callback};" for member, callback in callbacks.items()),
        *(f"initialData->{member} = {callback};" for member, callback in engine_callbacks.items()),
        "if (!renderOnly) {",
        *(f"initialData->{member} = {callback};" for member, callback in display_callbacks.items()),
        "}",
    ]
    if re.sub(r"\s+", " ", body).strip() != " ".join(expected_statements):
        fail("callback table must contain only the exact expected initialization statement sequence")

    if re.search(r"\bDxgkDdiPresentDisplayOnly\b", body):
        fail("full miniport must not register the KMDOD-only PresentDisplayOnly callback")

    for forbidden in (
        "DxgkDdiStopDeviceAndReleasePostDisplayOwnership",
        "DxgkDdiSystemDisplayEnable",
        "DxgkDdiSystemDisplayWrite",
    ):
        if forbidden in body:
            fail(f"render-only registration must not expose display ownership callback {forbidden}")


def check_render_only_contract() -> None:
    header = canonical_code(VIOGPU_HEADER_CODE)
    for fragment in (
        "UINTRenderOnly:1;",
        "BOOLEANIsRenderOnly()const{returnm_Flags.RenderOnly;}",
        "voidSetRenderOnly(BOOLEANenable){m_Flags.RenderOnly=enable;}",
    ):
        if header.count(fragment) != 1:
            fail(f"render-only mode must have one exact adapter-state contract: {fragment}")

    constructor = canonical_code(function_body("VioGpuDod::VioGpuDod", VIOGPU_CODE))
    if constructor.count("SetRenderOnly(TRUE);") != 1:
        fail("Native Context adapter construction must fail safe to render-only mode")

    registry = canonical_code(function_body("VioGpuDod::GetRegisterInfo", VIOGPU_SOURCE))
    require_order(
        registry,
        (
            "value=1;",
            'StatusOptional=ReadRegistryDWORD(DevInstRegKeyHandle,L"RenderOnly",&value);',
            "SetRenderOnly(VioGpuWddmIsRenderOnlyRegistration()||!NT_SUCCESS(StatusOptional)||!!value);",
        ),
        "device RenderOnly parsing must agree with the registration-time switch before allowing display mode",
    )
    if registry.count('L"RenderOnly"') != 1:
        fail("RenderOnly registry state must be read exactly once")

    if DRIVER_SOURCE.count("static BOOLEAN g_VioGpuWddmRenderOnlyRegistration = TRUE;") != 1:
        fail("registration-time RenderOnly state must fail safe to enabled")
    registration_query = canonical_code(function_body("VioGpuWddmReadRenderOnly", DRIVER_SOURCE))
    require_order(
        registration_query,
        (
            "BOOLEANrenderOnly=TRUE;",
            "NTSTATUSstatus=ZwOpenKey(&serviceKey,KEY_READ,&attributes);",
            "if(!NT_SUCCESS(status)){returnTRUE;}",
            'RtlInitUnicodeString(&parametersName,L"Parameters");',
            "InitializeObjectAttributes(&attributes,&parametersName,",
            "serviceKey,NULL);",
            "status=ZwOpenKey(&parametersKey,KEY_QUERY_VALUE,&attributes);",
            "ZwClose(serviceKey);if(!NT_SUCCESS(status)){returnTRUE;}",
            'RtlInitUnicodeString(&valueName,L"RenderOnly");',
            "status=ZwQueryValueKey(parametersKey,&valueName,KeyValuePartialInformation,",
            "valueInfo.Info.Type==REG_DWORD",
            "valueInfo.Info.DataLength==sizeof(ULONG)",
            "renderOnly=value!=0;",
            "ZwClose(parametersKey);",
            "returnrenderOnly;",
        ),
        "DriverEntry must read Parameters\\RenderOnly with an enabled fail-safe default",
    )
    if registration_query.count("if(!NT_SUCCESS(status)){returnTRUE;}") != 2:
        fail("DriverEntry must fail safe after both service and Parameters key opens")
    registration_state = canonical_code(function_body("VioGpuWddmIsRenderOnlyRegistration"))
    if registration_state != "returng_VioGpuWddmRenderOnlyRegistration;":
        fail("adapter startup must consume the exact registration-time RenderOnly decision")

    start = function_body("VioGpuDod::StartDevice", VIOGPU_CODE)
    start_canonical = canonical_code(start)
    display_blocks = [
        canonical_code(body)
        for condition, body, _, _ in if_blocks(start)
        if canonical_code(condition) == "!IsRenderOnly()"
    ]
    if len(display_blocks) != 1:
        fail("StartDevice must contain one explicit non-render-only display branch")
    display = display_blocks[0]
    for fragment in (
        "DxgkCbAcquirePostDisplayOwnership",
        "m_SystemDisplayInfo.Width",
        "m_CurrentMode.DispInfo.Width",
        "m_CurrentMode.DispInfo.TargetId=0;",
    ):
        if fragment not in display:
            fail(f"the RenderOnly=0 display path must preserve its ownership and mode setup: {fragment}")
        if start_canonical.count(fragment) != display.count(fragment):
            fail(f"render-only startup must isolate all display setup inside the opt-out branch: {fragment}")
    for fragment in (
        "*pNumberOfViews=IsRenderOnly()?0:MAX_VIEWS;",
        "*pNumberOfChildren=IsRenderOnly()?0:MAX_CHILDREN;",
    ):
        if start_canonical.count(fragment) != 1:
            fail(f"StartDevice must report zero display topology only in render-only mode: {fragment}")
    require_order(
        start_canonical,
        (
            "Status=GetRegisterInfo();",
            "Status=m_pHWDevice->HWInit(m_DeviceInfo.TranslatedResourceList,&m_CurrentMode.DispInfo);",
            "if(!IsRenderOnly())",
            "*pNumberOfViews=IsRenderOnly()?0:MAX_VIEWS;",
            "*pNumberOfChildren=IsRenderOnly()?0:MAX_CHILDREN;",
        ),
        "render-only selection must precede transport startup and topology publication",
    )

    transport = function_body("VioGpuAdapter::StartNativeContextTransport", VIOGPU_CODE)
    mode_blocks = [
        (canonical_code(body), end)
        for condition, body, _, end in if_blocks(transport)
        if canonical_code(condition) == "m_pVioGpuDod->IsRenderOnly()"
    ]
    if len(mode_blocks) != 1:
        fail("Native Context transport must contain one render-only mode-list branch")
    render_modes, branch_end = mode_blocks[0]
    expected_render_modes = "delete[]m_ModeInfo;m_ModeInfo=NULL;m_ModeCount=0;status=STATUS_SUCCESS;"
    if render_modes != expected_render_modes:
        fail("render-only transport must discard display modes and continue initialization")
    display_modes = else_block_after(transport, branch_end)
    if display_modes is None or canonical_code(display_modes) != "status=BuildModeList(pDispInfo);":
        fail("RenderOnly=0 must preserve the complete VioGPU display-mode discovery path")

    interrupt = canonical_code(function_body("VioGpuAdapter::InterruptRoutine", VIOGPU_CODE))
    present_guard = (
        "if(!m_pVioGpuDod->IsRenderOnly()&&m_pVioGpuDod->IsUsePresentProgress()&&"
        "(intReason&ISR_REASON_DISPLAY)==ISR_REASON_DISPLAY)"
    )
    if interrupt.count(present_guard) != 1:
        fail("render-only interrupts must not publish display present progress")

    worker = canonical_code(function_body("VioGpuAdapter::ThreadWorkRoutine", VIOGPU_CODE))
    if worker.count("if(!m_pVioGpuDod->IsRenderOnly()){NotifyResolutionEvent();}") != 1:
        fail("render-only worker activity must not publish resolution events")

    config = function_body("VioGpuAdapter::ConfigChanged", VIOGPU_CODE)
    config_canonical = canonical_code(config)
    render_config_blocks = [
        (canonical_code(body), end)
        for condition, body, _, end in if_blocks(config)
        if canonical_code(condition) == "m_pVioGpuDod->IsRenderOnly()"
    ]
    if len(render_config_blocks) != 1:
        fail("display configuration changes must contain one render-only isolation branch")
    render_config, _ = render_config_blocks[0]
    for fragment in (
        "events_clear|=VIRTIO_GPU_EVENT_DISPLAY;",
        "virtio_set_config(&m_VioDev,FIELD_OFFSET(GPU_CONFIG,events_clear),&events_clear,sizeof(m_u32NumScanouts));",
        "return;",
    ):
        if render_config.count(fragment) != 1:
            fail(f"render-only configuration handling must acknowledge and discard display events: {fragment}")
    require_order(
        config_canonical,
        (
            f"if(m_pVioGpuDod->IsRenderOnly()){{{render_config}}}",
            "GetDisplayInfo();",
            "UpdateChildStatus(TRUE);",
        ),
        "RenderOnly=0 must preserve display discovery and child-status publication",
    )

    wddm = canonical_code(WDDM_DDI_CODE)
    for fragment in (
        "static_assert(static_cast<UINT>(DXGKQAITYPE_64BITONLYCAPS)==47,",
        "static_assert(sizeof(DXGK_64_BIT_ONLY_CAPS)==sizeof(UINT),",
    ):
        if wddm.count(fragment) != 1:
            fail(f"render-only startup must pin the Windows 11 24H2 type-47 ABI: {fragment}")

    caps = canonical_code(function_body("Query64BitOnlyCaps", WDDM_DDI_CODE))
    require_order(
        caps,
        (
            "queryAdapterInfo->OutputDataSize<sizeof(DXGK_64_BIT_ONLY_CAPS)",
            "returnSTATUS_BUFFER_TOO_SMALL;",
            "queryAdapterInfo->pOutputData==NULL",
            "returnSTATUS_INVALID_PARAMETER;",
            "DXGK_64_BIT_ONLY_CAPS*caps=static_cast<DXGK_64_BIT_ONLY_CAPS*>(queryAdapterInfo->pOutputData);",
            "RtlZeroMemory(caps,sizeof(*caps));",
            "returnSTATUS_SUCCESS;",
        ),
        "type-47 capability handling must validate, zero, and succeed without advertising bits",
    )
    if caps.count("RtlZeroMemory(") != 1:
        fail("type-47 capability handling must contain one exact zero operation")

    query = canonical_code(function_body("VioGpuWddmQueryAdapterInfo", WDDM_DDI_CODE))
    dispatch = (
        "elseif(pQueryAdapterInfo->Type==DXGKQAITYPE_64BITONLYCAPS)"
        "{status=Query64BitOnlyCaps(pQueryAdapterInfo);}"
    )
    if query.count(dispatch) != 1:
        fail("the WDDM query wrapper must dispatch type 47 to its zero-capability helper exactly once")


def check_vidpn_mode_contract() -> None:
    signal_info = canonical_code(function_body("BuildVideoSignalInfo", VIOGPU_CODE))
    for required in (
        "m_pHWDevice->GetModeTiming(pModeInfo->ModeIndex)",
        "pVideoSignalInfo->TotalSize.cx=timing.TotalWidth;",
        "pVideoSignalInfo->TotalSize.cy=timing.TotalHeight;",
        "pVideoSignalInfo->ActiveSize.cx=timing.Width;",
        "pVideoSignalInfo->ActiveSize.cy=timing.Height;",
        "VioGpuTimingRational(timing.PixelClock,static_cast<unsignedlonglong>(timing.TotalWidth)*timing.TotalHeight,numerator,denominator);",
        "pVideoSignalInfo->VSyncFreq.Numerator=numerator;",
        "pVideoSignalInfo->VSyncFreq.Denominator=denominator;",
        "VioGpuTimingRational(timing.PixelClock,timing.TotalWidth,numerator,denominator);",
        "pVideoSignalInfo->HSyncFreq.Numerator=numerator;",
        "pVideoSignalInfo->HSyncFreq.Denominator=denominator;",
        "pVideoSignalInfo->PixelRate=timing.PixelClock;",
    ):
        if required not in signal_info:
            fail(f"signal must preserve the selected EDID timing: {required}")
    for forbidden in ("VIOGPU_DEFAULT_REFRESH_HZ", "D3DKMDT_FREQUENCY_NOTSPECIFIED"):
        if forbidden in signal_info:
            fail("monitor/target timing must not replace the host timing with a constant")

    target_modes = canonical_code(function_body("AddSingleTargetMode", VIOGPU_CODE))
    for required in (
        "ModeIndex<m_pHWDevice->GetModeCount()",
        "pVidPnPinnedSourceModeInfo->Type!=D3DKMDT_RMT_GRAPHICS",
        "candidate->VisScreenWidth!=pVidPnPinnedSourceModeInfo->Format.Graphics.VisibleRegionSize.cx",
        "candidate->VisScreenHeight!=pVidPnPinnedSourceModeInfo->Format.Graphics.VisibleRegionSize.cy",
        "BuildVideoSignalInfo(&pVidPnTargetModeInfo->VideoSignalInfo,candidate);",
        "D3DKMDT_MP_NOTPREFERRED", "STATUS_GRAPHICS_MODE_ALREADY_IN_MODESET",
    ):
        if required not in target_modes:
            fail(f"target enumeration must retain all cofunctional rates: {required}")

    commit = canonical_code(function_body("VioGpuDod::CommitVidPn", VIOGPU_CODE))
    for required in ("pfnAcquireTargetModeSet(", "pfnAcquirePinnedModeInfo(hTargetModeSet,&pPinnedTarget)",
                     "preparedSource=*pPinnedVidPnSourceModeInfo;", "preparedPath=*pVidPnPresentPath;",
                     "preparedSignal=pPinnedTarget->VideoSignalInfo;", "pfnReleaseTargetModeSet(",
                     "if(NT_SUCCESS(Status)&&applyPreparedMode)Status=SetSourceModeAndPath(&preparedSource,&preparedPath,&preparedSignal,pCommitVidPn->hPrimaryAllocation);"):
        if required not in commit:
            fail(f"commit must consume and release pinned target timing: {required}")
    if commit.count("SetSourceModeAndPath(") != 1:
        fail("CommitVidPn must have one final prepared mode commit")
    commit_position = commit.index("SetSourceModeAndPath(")
    for release in ("pfnReleaseModeInfo(", "pfnReleaseTargetModeSet(", "pfnReleaseSourceModeSet(", "pfnReleasePathInfo("):
        if commit.rfind(release) > commit_position:
            fail("CommitVidPn must release all borrowed records before hardware commit")
    mode_set = canonical_code(function_body("VioGpuDod::SetSourceModeAndPath", VIOGPU_CODE))
    for required in ("signal.PixelRate==pTargetSignal->PixelRate", "signal.TotalSize.cx==pTargetSignal->TotalSize.cx",
                     "signal.TotalSize.cy==pTargetSignal->TotalSize.cy",
                     "SetCrtcTiming(m_pHWDevice->GetModeTiming(selected));"):
        if required not in mode_set:
            fail(f"mode selection must distinguish refresh rates: {required}")

    monitor_modes = canonical_code(function_body("AddSingleMonitorMode", VIOGPU_CODE))
    for required in (
        "pVbeModeInfo=m_pHWDevice->GetModeInfo(m_pHWDevice->GetCurrentModeIndex());",
        "if(Idx==m_pHWDevice->GetCurrentModeIndex())",
        "pMonitorSourceMode->Preference=D3DKMDT_MP_PREFERRED;",
        "pMonitorSourceMode->Preference=D3DKMDT_MP_NOTPREFERRED;",
    ):
        if required not in monitor_modes:
            fail(f"monitor mode selection must prefer the selected current host mode: {required}")
    if "VisScreenWidth==NOM_WIDTH_SIZE" in monitor_modes or "VisScreenHeight==NOM_HEIGHT_SIZE" in monitor_modes:
        fail("monitor mode preference must not be hard-coded to the nominal resolution")

    display_info = canonical_code(function_body("VioGpuAdapter::GetDisplayInfo", VIOGPU_CODE))
    require_order(
        display_info,
        (
            "SetCustomDisplay((USHORT)xres,(USHORT)yres);",
            "SetCurrentModeIndex(m_CustomModeIndex);",
            "returnTRUE;",
        ),
        "a valid host scanout must become the selected current custom mode",
    )

    build_modes = canonical_code(function_body("VioGpuAdapter::BuildModeList", VIOGPU_CODE))
    persistent = "SetCustomDisplay(m_pVioGpuDod->GetPersistentDispMode0Width(),m_pVioGpuDod->GetPersistentDispMode0Height());SetCurrentModeIndex(m_CustomModeIndex);"
    if build_modes.count(persistent) != 1:
        fail("a persistent display override must select the custom mode slot")

    escape = canonical_code(function_body("VioGpuAdapter::Escape", VIOGPU_CODE))
    custom_escape = "SetCustomDisplay(pVioGpuEscape->Resolution.XResolution,pVioGpuEscape->Resolution.YResolution);SetCurrentModeIndex(m_CustomModeIndex);"
    if escape.count(custom_escape) != 1:
        fail("a runtime custom display override must select the custom mode slot")

    is_supported = function_body("VioGpuDodIsSupportedVidPn", DOD_DRIVER_CODE)
    inactive_blocks = [
        body
        for condition, body, _, _ in if_blocks(is_supported)
        if canonical_code(condition) == "!pVioGpuDod->IsDriverActive()"
    ]
    if len(inactive_blocks) != 1:
        fail("IsSupportedVidPn must contain exactly one inactive-adapter branch")
    inactive = canonical_code(inactive_blocks[0])
    require_order(
        inactive,
        (
            "pIsSupportedVidPn->IsVidPnSupported=FALSE;",
            "returnSTATUS_SUCCESS;",
        ),
        "inactive IsSupportedVidPn must report unsupported without failing the DDI",
    )
    if "returnSTATUS_UNSUCCESSFUL;" in inactive:
        fail("inactive IsSupportedVidPn must not return generic failure")

    for ddi_name in (
        "VioGpuDodSetPointerPosition",
        "VioGpuDodSetPointerShape",
        "VioGpuDodEnumVidPnCofuncModality",
    ):
        ddi = function_body(ddi_name, DOD_DRIVER_CODE)
        inactive_blocks = [
            body
            for condition, body, _, _ in if_blocks(ddi)
            if canonical_code(condition) == "!pVioGpuDod->IsDriverActive()"
        ]
        if len(inactive_blocks) != 1:
            fail(f"{ddi_name} must contain exactly one inactive-adapter branch")
        inactive = canonical_code(inactive_blocks[0])
        if "returnSTATUS_SUCCESS;" not in inactive or "returnSTATUS_UNSUCCESSFUL;" in inactive:
            fail(f"{ddi_name} must drop transient inactive-adapter work without failing the DDI")

    for method_name in ("VioGpuDod::SetPointerPosition", "VioGpuDod::SetPointerShape"):
        pointer = canonical_code(function_body(method_name, VIOGPU_CODE))
        if "returnSTATUS_NOT_IMPLEMENTED;" in pointer or not pointer.endswith("returnSTATUS_SUCCESS;"):
            fail(f"{method_name} must accept updates when hardware pointer support is not advertised")

    update_cursor = canonical_code(function_body("VioGpuAdapter::UpdateCursor", VIOGPU_CODE))
    for fragment in (
        "pSetPointerShape==NULL||pCurrentMode==NULL||pSetPointerShape->pPixels==NULL",
        "pSetPointerShape->Flags.Monochrome",
        "RtlZeroMemory(m_pCursorBuf->GetVirtualAddress(),POINTER_SIZE*POINTER_SIZE*sizeof(ULONG));",
        "constBYTE*xorMask=andMask+static_cast<SIZE_T>(pSetPointerShape->Pitch)*pSetPointerShape->Height;",
        "destination[y*POINTER_SIZE+x]=andBit==0?(xorBit!=0?0xFFFFFFFF:0xFF000000):0;",
    ):
        if fragment not in update_cursor:
            fail(f"UpdateCursor must convert bounded monochrome AND/XOR masks: {fragment}")

    # A software cursor makes DWM compose and present a full frame for every
    # mouse move; the hardware plane turns a move into one cursor-queue command.
    if not re.search(r"^HKR,,HWCursor,%REG_DWORD%,1\s*$", INF_TEMPLATE.read_text(encoding="utf-8"), re.M):
        fail("the display INF must enable the hardware cursor plane (HWCursor=1)")
    alloc_cursor = canonical_code(function_body("CrsrQueue::AllocCursor", QUEUE_CODE))
    if "GetBuf(sizeof(GPU_UPDATE_CURSOR),sizeof(GPU_CTRL_HDR),NULL)" not in alloc_cursor:
        fail("AllocCursor must request a nonzero response size, which GetBuf requires")
    queue_cursor = canonical_code(function_body("CrsrQueue::QueueCursor", QUEUE_CODE))
    if queue_cursor.count("ReleaseBuffer(buf);") != 2:
        fail("QueueCursor must return a buffer the ring refused to its pool")
    for method_name in ("VioGpuAdapter::SendCursorUpdate", "VioGpuAdapter::SetPointerPosition"):
        pointer = canonical_code(function_body(method_name, VIOGPU_CODE))
        if "if(crsr==NULL)" not in pointer:
            fail(f"{method_name} must fail, not write through, when no cursor buffer is available")
    shape = canonical_code(function_body("VioGpuAdapter::SetPointerShape", VIOGPU_CODE))
    if "VioGpuDbgBreak();" in shape or "SendCursorUpdate(m_pCursorBuf->GetId(),m_CursorLastX,m_CursorLastY)" not in shape:
        fail("SetPointerShape must restate the current position and fail over to a software cursor")
    if "m_CtrlQueue.TransferToHost2DSynchronous(m_pCursorBuf->GetId()," not in update_cursor:
        fail("UpdateCursor must land the image on the host before UPDATE_CURSOR flushes it")
    position = canonical_code(function_body("VioGpuAdapter::SetPointerPosition", VIOGPU_CODE))
    if "VioGpuDbgBreak();" in position:
        fail("SetPointerPosition must fail over to a software cursor, not break")
    if "if(!pSetPointerPosition->Flags.Visible)" not in position or "SendCursorUpdate(0,0,0)" not in position:
        fail("SetPointerPosition must hide the hardware cursor with resource 0, not park it at the origin")
    if "if(m_CursorPositionSent&&m_CursorLastX==x&&m_CursorLastY==y)" not in position:
        fail("SetPointerPosition must not resend an unchanged position")


def check_legacy_runtime_callback_contract() -> None:
    header = canonical_code(WDDM_DDI_HEADER_CODE)
    for declaration in (
        "DXGKDDI_NOTIFY_ACPI_EVENTVioGpuWddmNotifyAcpiEvent;",
        "DXGKDDI_CONTROL_ETW_LOGGINGVioGpuWddmControlEtwLogging;",
        "DXGKDDI_SETPALETTEVioGpuWddmSetPalette;",
        "DXGKDDI_GETSCANLINEVioGpuWddmGetScanLine;",
        "DXGKDDI_CONTROLINTERRUPTVioGpuWddmControlInterrupt;",
        "DXGKDDI_RENDERKMVioGpuWddmRenderKm;",
    ):
        if header.count(declaration) != 1:
            fail(f"legacy runtime callback must have one WDK-typed declaration: {declaration}")

    notify_acpi = canonical_code(function_body("VioGpuWddmNotifyAcpiEvent", WDDM_DDI_CODE))
    for fragment in (
        "PAGED_CODE();",
        "miniportDeviceContext==NULL||acpiFlags==NULL",
        "*acpiFlags=0;",
        "returnSTATUS_SUCCESS;",
    ):
        if notify_acpi.count(fragment) != 1:
            fail(f"legacy ACPI callback must acknowledge after clearing flags: {fragment}")

    etw = canonical_code(function_body("VioGpuWddmControlEtwLogging", WDDM_DDI_CODE))
    for fragment in (
        "PAGED_CODE();",
        "UNREFERENCED_PARAMETER(enable);",
        "UNREFERENCED_PARAMETER(flags);",
        "UNREFERENCED_PARAMETER(level);",
    ):
        if etw.count(fragment) != 1:
            fail(f"legacy ETW callback must remain a side-effect-free no-op: {fragment}")

    set_palette = canonical_code(function_body("VioGpuWddmSetPalette", WDDM_DDI_CODE))
    for fragment in (
        "hAdapter==NULL||setPalette==NULL",
        "setPalette->VidPnSourceId!=0",
        "returnSTATUS_SUCCESS;",
    ):
        if set_palette.count(fragment) != 1:
            fail(f"true-color-only palette callback must validate the source and acknowledge the no-op: {fragment}")

    get_scan_line = canonical_code(function_body("VioGpuWddmGetScanLine", WDDM_DDI_CODE))
    for fragment in (
        "hAdapter==NULL||getScanLine==NULL",
        "getScanLine->InVerticalBlank=FALSE;",
        "getScanLine->ScanLine=0;",
        "VioGpuDod*adapter=reinterpret_cast<VioGpuDod*>(hAdapter);",
        "returnadapter->GetScanLine(getScanLine);",
    ):
        if get_scan_line.count(fragment) != 1:
            fail(f"scanline callback must initialize output and use the active mode timing path: {fragment}")

    control_interrupt = canonical_code(function_body("VioGpuWddmControlInterrupt", WDDM_DDI_CODE))
    for fragment in (
        "hAdapter==NULL",
        "VioGpuDod*adapter=reinterpret_cast<VioGpuDod*>(hAdapter);",
        "returnadapter->ControlInterrupt(interruptType,enableInterrupt);",
    ):
        if control_interrupt.count(fragment) != 1:
            fail(f"interrupt-control callback must route supported DMA interrupt control: {fragment}")

    scanline = canonical_code(function_body("VioGpuDod::GetScanLine", VIOGPU_CODE))
    for fragment in (
        "pGetScanLine==NULL||pGetScanLine->VidPnTargetId!=0",
        "KeQueryPerformanceCounter(NULL)",
        "constLONGLONGepoch=m_CrtcEpoch;",
        "constLONGLONGperiod=m_CrtcPeriodTicks;",
        "pGetScanLine->InVerticalBlank=scanLine>=timing.Height;",
        "pGetScanLine->ScanLine=scanLine;",
        "returnSTATUS_SUCCESS;",
    ):
        if fragment not in scanline:
            fail(f"VioGpuDod::GetScanLine must publish bounded software timing: {fragment}")

    dod_interrupt = canonical_code(function_body("VioGpuDod::ControlInterrupt", VIOGPU_CODE))
    for fragment in (
        "InterlockedExchange(&m_CrtcVsyncEnabled,enableInterrupt?1:0);",
        "ArmCrtcVsyncTimer()",
        "DisarmCrtcVsyncTimer();",
    ):
        if fragment not in dod_interrupt:
            fail(f"vsync interrupt control must drive the software vertical-blank source: {fragment}")
    if "STATUS_NOT_SUPPORTED" in dod_interrupt:
        fail("interrupt control must not return a status DxgkDdiControlInterrupt may not return")

    # The virtual scanout raises no hardware vblank.  Reporting none at all made
    # D3DKMTWaitForVerticalBlankEvent return STATUS_TIMEOUT on every call, and the
    # desktop compositor stopped presenting to this adapter after its first few
    # frames. A phase-aligned timer has to stand in for the CRTC interrupt.
    deliver_vsync = canonical_code(function_body("VioGpuDod::DeliverCrtcVsync", VIOGPU_CODE))
    for fragment in (
        "if(InterlockedCompareExchange(&m_CrtcVsyncEnabled,0,0)==0){RecordCrtcVblankDelivery(VioGpuVblankDisabled);return;}",
        "if(!IsHardwareInterruptDispatchAllowed()){RecordCrtcVblankDelivery(VioGpuVblankHardwareGated);return;}",
        "notify.InterruptType=DXGK_INTERRUPT_CRTC_VSYNC;",
        "notify.CrtcVsync.VidPnTargetId=0;",
        "notify.CrtcVsync.PhysicalAddress.QuadPart=InterlockedCompareExchange64(&m_CrtcVsyncPrimaryAddress,0,0);",
        "NotifyNativeSchedulerInterrupt(&notify,TRUE,notificationEpoch)",
    ):
        if fragment not in deliver_vsync:
            fail(f"vsync delivery must report a gated CRTC vertical blank for the programmed primary: {fragment}")

    for label, path in (("product", PROJECT_DIR.parents[1] / ".github/workflows/build-arm64-drivers.yml"),
                        ("WDDM", PROJECT_DIR.parents[1] / ".github/workflows/viogpuwddm-arm64-ci.yml")):
        workflow = path.read_text(encoding="utf-8")
        if workflow.count("--negative-control-phase-grid") != 1:
            fail(f"{label} workflow must run the vblank phase-grid semantic negative")
        for control in ("resync", "gates", "snapshot", "publish"):
            if workflow.count("--negative-control-cadence-" + control) != 1:
                fail(f"{label} workflow must run vblank cadence {control} semantic negative")

    arm_vsync = canonical_code(function_body("VioGpuDod::ArmCrtcVsyncTimer", VIOGPU_CODE))
    for method in ("DisarmCrtcVsyncTimer", "RecordCrtcVblankDelivery", "ReadCrtcVblankCadence"):
        annotation = '__declspec(noinline)__declspec(code_seg(".text"))VOID' + method + '('
        if annotation not in canonical_code(VIOGPU_HEADER_SOURCE):
            fail(f"vblank cadence spinlock routine must stay noinline and nonpaged: {method}")
    cadence = canonical_code(function_body("VioGpuDod::ReadCrtcVblankCadence", VIOGPU_CODE))
    for fragment in ("snapshot.SnapshotQpc=KeQueryPerformanceCounter(&frequency).QuadPart;",
                     "snapshot.Counters=m_CrtcVblankCadence;",
                     "snapshot.PeriodTicks=m_CrtcPeriodTicks;"):
        if not (0 <= cadence.find("KeAcquireSpinLock") < cadence.find(fragment) < cadence.find("KeReleaseSpinLock")):
            fail("vblank cadence timestamp, period and counters must use one timing-lock snapshot")
    publication = canonical_code(function_body("VioGpuDod::PublishCrtcVblankCadence", VIOGPU_CODE))
    if "returnZwSetValueKey(deviceKey,&name,0,REG_BINARY,&snapshot,sizeof(snapshot));" not in publication:
        fail("vblank cadence publication must atomically write one full binary snapshot and return its status")
    if "InterlockedExchange(&m_CrtcVsyncTimerArmed,1)==1" not in arm_vsync:
        fail("arming the software vertical-blank source must be idempotent")
    for fragment in ("EX_TIMER_HIGH_RESOLUTION", "VioGpuTimingPeriod100ns(m_CrtcTiming)",
                     "m_CrtcNextDueTicks=now.QuadPart+m_CrtcPeriodTicks;",
                     "VioGpuVsyncDelay100ns(now.QuadPart,m_CrtcNextDueTicks,frequency.QuadPart)",
                     "RearmCrtcVsyncTimer(m_CrtcVsyncTimer);"):
        if fragment not in arm_vsync:
            fail(f"vblank must use the selected timing at high resolution: {fragment}")

    vsync_dpc = canonical_code(function_body("VioGpuCrtcVsyncDpcRoutine", VIOGPU_CODE))
    if "if(dod!=NULL){if(dod->CrtcVsyncDue()){dod->DeliverCrtcVsync();}dod->RearmCrtcVsyncTimer(timer);}" not in vsync_dpc:
        fail("vblanks must preserve QPC phase and rearm the callback's own timer, including early wakes")
    rearm_vsync = canonical_code(function_body("VioGpuDod::RearmCrtcVsyncTimer", VIOGPU_CODE))
    for fragment in (
        "InterlockedCompareExchange(&m_CrtcVsyncTimerArmed,0,0)==0",
        "VioGpuVsyncDelay100ns(now,m_CrtcNextDueTicks,frequency.QuadPart)",
        "ExSetTimer(timer,-delay,0,NULL)",
    ):
        if fragment not in rearm_vsync:
            fail(f"vblank rearm must use a gated, relative one-shot delay to the existing phase: {fragment}")
    if "ExAcquireFastMutex" in rearm_vsync or "m_CrtcVsyncTimer," in rearm_vsync:
        fail("callback rearm must not acquire the delete mutex or read a replaceable timer pointer")
    disarm_vsync = canonical_code(function_body("VioGpuDod::DisarmCrtcVsyncTimer", VIOGPU_CODE))
    for fragment in (
        "InterlockedExchange(&m_CrtcVsyncTimerArmed,0)==0",
        "ExDeleteTimer(m_CrtcVsyncTimer,TRUE,TRUE,NULL);",
    ):
        if fragment not in disarm_vsync:
            fail(f"disarming the software vertical-blank source must drain its queued DPC: {fragment}")

    stop_device = canonical_code(function_body("VioGpuDod::StopDevice", VIOGPU_CODE))
    if "DisarmCrtcVsyncTimer();" not in stop_device:
        fail("StopDevice must stop the software vertical-blank source before hardware teardown")

    dod_destructor = canonical_code(function_body("VioGpuDod::~VioGpuDod", VIOGPU_CODE))
    for fragment in ("DisarmCrtcVsyncTimer();",):
        if fragment not in dod_destructor:
            fail(f"adapter teardown must not leave a queued vsync DPC behind: {fragment}")

    adapter_interrupt = canonical_code(function_body("VioGpuAdapter::ControlInterrupt", VIOGPU_CODE))
    for fragment in (
        "if(!m_bVirtioInitialized||!m_bQueuesInitialized||m_pVioGpuDod==NULL||!m_pVioGpuDod->IsHardwareInit())",
        "if(enableInterrupt)",
        "m_CtrlQueue.EnableInterrupt()",
        "m_CursorQueue.EnableInterrupt()",
        "InterlockedExchange(&m_InterruptDispatchEnabled,FALSE);",
        "status=SynchronizeInterruptMessages();",
        "KeFlushQueuedDpcs();",
        "m_CtrlQueue.DisableInterrupt();",
        "m_CursorQueue.DisableInterrupt();",
    ):
        if fragment not in adapter_interrupt:
            fail(f"VioGpuAdapter::ControlInterrupt must gate and synchronize queue interrupts: {fragment}")

    render_km = canonical_code(function_body("VioGpuWddmRenderKm", WDDM_DDI_CODE))
    for fragment in (
        "hContext==NULL||render==NULL",
        "returnSTATUS_ILLEGAL_INSTRUCTION;",
    ):
        if render_km.count(fragment) != 1:
            fail(f"kernel GDI command buffer callback must not enter the MSM parser: {fragment}")

    if WDDM_DDI_SOURCE.count("#if defined(VIOGPU_WDDM_TEST_IMPLEMENTATIONS)") != 2:
        fail("experimental RenderKm/reset implementations must use one explicit opt-in macro")
    if "return VioGpuWddmRender(hContext, render);" not in WDDM_DDI_SOURCE:
        fail("RenderKm experiment must exercise the existing Native Render validator")
    reset_experiment = canonical_code(function_body("VioGpuWddmResetEngine", WDDM_DDI_CODE))
    if reset_experiment.count("returnadapter->ResetFromTimeout();") != 1:
        fail("ResetEngine experiment must exercise adapter-wide recovery exactly once")


def check_wddm_handle_ownership() -> None:
    create_context = canonical_code(function_body("VioGpuWddmCreateContext", WDDM_DDI_CODE))
    if "device==NULL||device->Signature!=VIOGPU_WDDM_DEVICE_SIGNATURE||createContext==NULL" not in create_context:
        fail("CreateContext must validate the WDDM device signature before dereferencing the handle")
    if create_context.count("createContext==NULL||device->Adapter==NULL") != 1:
        fail("CreateContext must reject a device handle with no adapter before entering the lifecycle")

    open_allocation = canonical_code(function_body("VioGpuWddmOpenAllocation", WDDM_DDI_CODE))
    if open_allocation.count("openAllocation==NULL||device->Adapter==NULL") != 1:
        fail("OpenAllocation must reject a device handle with no adapter before querying dxgkrnl")

    describe = canonical_code(function_body("VioGpuWddmDescribeAllocation", WDDM_DDI_CODE))
    for fragment in (
        "VioGpuDod*adapter=reinterpret_cast<VioGpuDod*>(hAdapter);",
        "adapter==NULL||describeAllocation==NULL",
        "allocation->Signature!=VIOGPU_WDDM_ALLOCATION_SIGNATURE||allocation->Adapter!=adapter",
    ):
        if fragment not in describe:
            fail(f"DescribeAllocation must enforce adapter ownership before reading allocation metadata: {fragment}")


def check_native_context_readiness(
    viogpu_code: Optional[str] = None,
    viogpu_header_code: Optional[str] = None,
    wire_header_code: Optional[str] = None,
) -> None:
    if viogpu_code is None:
        viogpu_code = VIOGPU_CODE
    if viogpu_header_code is None:
        viogpu_header_code = VIOGPU_HEADER_CODE
    if wire_header_code is None:
        wire_header_code = WIRE_HEADER_CODE

    required_features = (
        "VIRTIO_GPU_F_VIRGL",
        "VIRTIO_GPU_F_RESOURCE_BLOB",
        "VIRTIO_GPU_F_CONTEXT_INIT",
        # The product Native Context data path needs the guest-handle contract
        # exposed only by crosvm when udmabuf=true. StartDevice must fail closed
        # if that feature is absent.
        "VIRTIO_GPU_F_CREATE_GUEST_HANDLE",
    )

    require_integer_define(wire_header_code, "VIRTGPU_DRM_CAPSET_DRM", 6, "wire header")
    require_integer_define(wire_header_code, "VIRTGPU_DRM_CONTEXT_MSM", 1, "wire header")
    require_integer_define(wire_header_code, "VIRTGPU_DRM_WIRE_FORMAT_VERSION", 2, "wire header")
    require_integer_define(wire_header_code, "VIRTIO_GPU_F_NATIVE_AHB_V2", 7, "wire header")
    require_integer_define(wire_header_code, "VIRTIO_GPU_CMD_RESOURCE_CREATE_NATIVE_AHB", 0xD211, "wire header")
    require_integer_define(wire_header_code, "VIRTIO_GPU_NATIVE_AHB_REQUEST_BODY_SIZE", 24, "wire header")
    require_integer_define(wire_header_code, "VIRTIO_GPU_NATIVE_AHB_REQUEST_WIRE_SIZE", 52, "wire header")
    require_integer_define(wire_header_code, "VIRTIO_GPU_F_NATIVE_AHB_RELEASE", 8, "wire header")
    require_integer_define(wire_header_code, "VIRTIO_GPU_CMD_PRESENT_NATIVE_AHB", 0xD213, "wire header")
    require_integer_define(wire_header_code, "VIRTIO_GPU_CMD_WAIT_NATIVE_AHB_RELEASE", 0xD214, "wire header")
    require_integer_define(wire_header_code, "VIRTIO_GPU_RESP_OK_NATIVE_AHB_OPERATION", 0xD215, "wire header")
    require_integer_define(wire_header_code, "VIRTIO_GPU_NATIVE_AHB_OPERATION_WIRE_SIZE", 40, "wire header")
    require_integer_define(wire_header_code, "VIRTGPU_CAP_BOOL_UNSUPPORTED_BY_HOST", 0, "wire header")
    require_integer_define(wire_header_code, "VIRTGPU_CAP_BOOL_FALSE", 0xFFFFFFFF, "wire header")
    require_integer_define(wire_header_code, "VIRTGPU_CAP_BOOL_TRUE", 1, "wire header")
    require_alias_define(wire_header_code, "VIRTIO_GPU_CAPSET_DRM", "VIRTGPU_DRM_CAPSET_DRM", "wire header")
    require_alias_define(
        wire_header_code,
        "VIRTIO_GPU_DRM_CONTEXT_MSM",
        "VIRTGPU_DRM_CONTEXT_MSM",
        "wire header",
    )
    require_alias_define(
        wire_header_code,
        "VIRTIO_GPU_DRM_WIRE_FORMAT_VERSION",
        "VIRTGPU_DRM_WIRE_FORMAT_VERSION",
        "wire header",
    )
    if len(
        re.findall(
            r"\bVIOGPU_WIRE_ASSERT_SIZE\s*\(\s*virgl_renderer_capset_drm\s*,\s*112\s*\)\s*;",
            wire_header_code,
        )
    ) != 1:
        fail("wire header must assert the GPU_CAPSET_DRM prefix size as exactly 112 bytes")

    require_integer_define(viogpu_code, "VIOGPU_MAX_CAPSETS", 64, "viogpudo.cpp")
    require_integer_define(viogpu_code, "VIOGPU_MINIMUM_MSM_VERSION_MINOR", 9, "viogpudo.cpp")

    negotiation = function_body("VioGpuAdapter::NegotiateNativeContextFeatures", viogpu_code)
    probe = function_body("VioGpuAdapter::ProbeNativeContextReadiness", viogpu_code)

    negotiation_compact = compact_code(negotiation)
    expected_negotiation = "if(" + "||".join(f"!AckFeature({feature})" for feature in required_features) + ")"
    if expected_negotiation not in negotiation_compact:
        fail("native-context feature negotiation must fail closed on the exact required feature set")
    optional_native_ahb_v2 = (
        "if(virtio_is_feature_enabled(m_u64HostFeatures,VIRTIO_GPU_F_NATIVE_AHB_V2)&&"
        "!AckFeature(VIRTIO_GPU_F_NATIVE_AHB_V2))"
    )
    if optional_native_ahb_v2 not in negotiation_compact:
        fail("Native AHB v2 must be acknowledged only when the host advertises it")
    if ("if(virtio_is_feature_enabled(m_u64HostFeatures,VIRTIO_GPU_F_NATIVE_AHB_RELEASE)&&"
        "!AckFeature(VIRTIO_GPU_F_NATIVE_AHB_RELEASE))") not in negotiation_compact:
        fail("Native AHB release observation must be negotiated independently")
    native_ahb_queue = function_body("CtrlQueue::QueueNativeAhbOperation", QUEUE_CODE)
    for forbidden in ("BeginSynchronousRequest", "BeginNativeSynchronousRequest", "KeWaitForSingleObject",
                      "SubmitSynchronousLocked", "SubmitNativeSynchronousLocked", "PoisonSynchronousRequests"):
        if forbidden in native_ahb_queue:
            fail(f"Native AHB release must not wait or serialize other buffers: {forbidden}")
    for required in ("QueueBuffer", "VioGpuArmVbufferTerminalCallbacks"):
        require_call_count(native_ahb_queue, required, 1, "asynchronous Native AHB operation")
    for feature in required_features:
        count = len(re.findall(rf"\b{re.escape(feature)}\b", negotiation))
        if count != 1:
            fail(f"feature negotiation must require {feature} exactly once, found {count}")
        if len(re.findall(rf"\bAckFeature\s*\(\s*{re.escape(feature)}\s*\)", negotiation)) != 1:
            fail(f"feature negotiation must acknowledge {feature} through AckFeature exactly once")

    probe_compact = compact_code(probe)
    for feature in required_features:
        expected_probe = f"!virtio_is_feature_enabled(m_u64GuestFeatures,{feature})"
        if expected_probe not in probe_compact:
            fail(f"readiness probe must revalidate negotiated feature {feature}")
    require_call_count(probe, "ClearNativeContextReadiness", 1, "readiness probe")
    if probe.find("ClearNativeContextReadiness") > probe.find("virtio_is_feature_enabled"):
        fail("readiness probe must clear stale readiness before validation")

    probe_requirements = {
        "a nonzero capset count": "m_u32NumCapsets==0",
        "the capset count limit": "m_u32NumCapsets>VIOGPU_MAX_CAPSETS",
        "bounded enumeration of every advertised capset":
            "for(UINTcapsetIndex=0;capsetIndex<m_u32NumCapsets;++capsetIndex)",
        "capset information queries by enumerated index": "QueryCapsetInfo(capsetIndex,&info)",
        "capset ID 6 selection": "info.capset_id!=VIRTIO_GPU_CAPSET_DRM",
        "duplicate capset ID 6 rejection": "if(found)",
        "a selected capset": "!found",
        "the 112-byte capset prefix lower bound": "selectedInfo.capset_max_size<sizeof(GPU_CAPSET_DRM)",
        "the capset response allocation upper bound":
            "selectedInfo.capset_max_size>PAGE_SIZE-sizeof(GPU_CTRL_HDR)",
        "a capset ID 6 query": "QueryCapset(VIRTIO_GPU_CAPSET_DRM,selectedInfo.capset_max_version,"
            "selectedInfo.capset_max_size,&capset)",
        "wire format version 2 validation":
            "capset.wire_format_version!=VIRTIO_GPU_DRM_WIRE_FORMAT_VERSION",
        "MSM context type 1 validation": "capset.context_type!=VIRTIO_GPU_DRM_CONTEXT_MSM",
        "MSM major version 1 validation": "capset.version_major!=1",
        "the MSM minor version floor": "capset.version_minor<VIOGPU_MINIMUM_MSM_VERSION_MINOR",
        "nonzero priorities validation": "capset.msm.priorities==0",
        "nonzero VA size validation": "capset.msm.va_size==0",
        "VA start page alignment validation": "(capset.msm.va_start&(PAGE_SIZE-1))!=0",
        "VA size page alignment validation": "(capset.msm.va_size&(PAGE_SIZE-1))!=0",
        "VA range overflow validation": "vaEnd<capset.msm.va_start",
    }
    for description, fragment in probe_requirements.items():
        count = probe_compact.count(fragment)
        if count != 1:
            fail(f"readiness probe must contain {description} exactly once, found {count}")

    if re.search(
        r"\bselectedInfo\s*\.\s*capset_max_size\s*(?:==|!=)\s*sizeof\s*\(\s*GPU_CAPSET_DRM\s*\)",
        probe,
    ):
        fail("readiness probe must accept host capsets larger than the 112-byte Windows prefix")

    selection = re.search(
        r"if\(info\.capset_id!=VIRTIO_GPU_CAPSET_DRM\)\{continue;\}"
        r"if\(found\)\{(?P<duplicate>.*?)returnSTATUS_NOT_SUPPORTED;\}"
        r"selectedInfo=info;found=TRUE;",
        probe_compact,
    )
    if selection is None:
        fail("readiness probe must select exactly one capset ID 6")
    if "VioGpuNativeStartCapsetInfoUnique" not in selection.group("duplicate"):
        fail("duplicate capset ID 6 rejection must retain its diagnostic stage")

    ready_assignments = re.findall(r"\bm_NativeContextReadiness\s*\.\s*Ready\s*=\s*TRUE\s*;", viogpu_code)
    if len(ready_assignments) != 1:
        fail("the target must publish native-context Ready = TRUE exactly once")
    ready_offset = probe_compact.find("m_NativeContextReadiness.Ready=TRUE;")
    acquire_offset = probe_compact.rfind("KeAcquireSpinLock(&m_NativeContextReadinessLock,&oldIrql);", 0, ready_offset)
    release_offset = probe_compact.find("KeReleaseSpinLock(&m_NativeContextReadinessLock,oldIrql);", ready_offset)
    success_offset = probe_compact.find("returnSTATUS_SUCCESS;", ready_offset)
    if min(ready_offset, acquire_offset, release_offset, success_offset) < 0 or not (
        acquire_offset < ready_offset < release_offset < success_offset
    ):
        fail("readiness must be published under its spin lock only after all validation")
    if any(probe_compact.find(fragment) >= acquire_offset for fragment in probe_requirements.values()):
        fail("all readiness validation must complete before readiness is published")
    if re.search(r"\bReady\s*=\s*TRUE\s*;", probe[:acquire_offset]):
        fail("readiness probe must not publish readiness before final validation")
    publish_sequence = (
        "m_NativeContextReadiness.Generation=generation;"
        "m_NativeContextReadiness.ResetGeneration=resetGeneration;"
        "m_NativeContextReadiness.CapsetVersion=selectedInfo.capset_max_version;"
        "m_NativeContextReadiness.CapsetSize=selectedInfo.capset_max_size;"
        "m_NativeContextReadiness.Capset=capset;"
        "m_NativeContextReadiness.Ready=TRUE;"
    )
    if publish_sequence not in probe_compact:
        fail("readiness probe must atomically publish the fully validated capset")
    publish_offset = probe_compact.find(publish_sequence)
    if not (
        acquire_offset < publish_offset
        and publish_offset < release_offset
        and probe_compact.find("if(!m_CtrlQueue.IsSynchronousRequestsHealthy()", acquire_offset, publish_offset)
        >= 0
    ):
        fail("readiness publication must remain under the lock after the final generation/queue guard")

    readiness_members = (
        "BOOLEAN Ready;",
        "LONG Generation;",
        "ULONGLONG ResetGeneration;",
        "UINT CapsetVersion;",
        "UINT CapsetSize;",
        "GPU_CAPSET_DRM Capset;",
    )
    for member in readiness_members:
        if compact_code(member) not in compact_code(viogpu_header_code):
            fail(f"readiness state is missing {member}")

    paired_generation_advance = (
        "InterlockedIncrement(&m_NativeContextGeneration);"
        "InterlockedIncrement64(&m_NativeContextResetGeneration);"
    )
    if (
        canonical_code(viogpu_code).count(paired_generation_advance) != 4
        or len(re.findall(r"\bInterlockedIncrement\s*\(\s*&m_NativeContextGeneration\s*\)", viogpu_code)) != 4
        or len(re.findall(r"\bInterlockedIncrement64\s*\(\s*&m_NativeContextResetGeneration\s*\)", viogpu_code)) != 4
    ):
        fail("every internal generation advance must immediately advance the 64-bit reset generation")
    # The reset generation is a validity token, not a failure count: zero means
    # "no valid generation" and every 2D submission path plus
    # CompleteNativeContextInitialization refuses while it reads zero.  Since only
    # the failure paths advance it, initializing to zero left a clean adapter
    # unable to submit any 2D work until something had already failed.
    if canonical_code(viogpu_code).count("m_NativeContextResetGeneration=1;") != 1 or \
       "m_NativeContextResetGeneration=0;" in canonical_code(viogpu_code):
        fail(
            "the adapter must initialize its 64-bit reset generation exactly once, "
            "to the first valid generation and never to zero"
        )
    if compact_code("DECLSPEC_ALIGN(8) volatile LONG64 m_NativeContextResetGeneration;") not in compact_code(
        viogpu_header_code
    ):
        fail("the interlocked 64-bit reset generation must have explicit 8-byte alignment")

    hw_init = function_body("VioGpuAdapter::HWInit", viogpu_code)
    adapter_init = function_body("VioGpuAdapter::VioGpuAdapterInit", viogpu_code)
    d0_power = function_body("VioGpuAdapter::SetPowerState", viogpu_code)
    reset = function_body("VioGpuAdapter::ResetDevice", viogpu_code)
    fail_at_any_irql = canonical_code(function_body("VioGpuAdapter::FailNativeContextAtAnyIrql", viogpu_code))
    failure = function_body("VioGpuAdapter::FailNativeContextInitialization", viogpu_code)
    hw_close = function_body("VioGpuAdapter::HWClose", viogpu_code)
    stop = function_body("VioGpuAdapter::StopNativeContextTransportLocked", viogpu_code)
    destructor = function_body("VioGpuAdapter::~VioGpuAdapter", viogpu_code)
    buffer_close = function_body("VioGpuBuf::Close", QUEUE_CODE)
    segment_close = function_body("VioGpuMemSegment::Close", QUEUE_CODE)

    require_order(
        fail_at_any_irql,
        (
            "InterlockedIncrement(&m_NativeContextGeneration);",
            "InterlockedIncrement64(&m_NativeContextResetGeneration);",
            "InterlockedExchange(&m_InterruptDispatchEnabled,FALSE);",
            "m_CtrlQueue.PoisonSynchronousRequests();",
            "m_pVioGpuDod->RequestHardwareResetAtAnyIrql();",
        ),
        "an inner Native Context failure must close publication before requesting the outer reset/drain",
    )
    if fail_at_any_irql.count("m_pVioGpuDod->RequestHardwareResetAtAnyIrql();") != 1:
        fail("every Native Context failure must request exactly one outer hardware reset/drain")

    require_single_final_return(stop, "return STATUS_SUCCESS;", "native-context transport teardown")
    if re.search(r"\bgoto\b", stop):
        fail("native-context transport teardown must not jump around ownership transitions")
    if any(canonical_code(condition) in ("FALSE", "0", "!TRUE") for condition, _, _, _ in if_blocks(stop)):
        fail("native-context transport teardown must not hide required work in constant-false control flow")

    probe_occurrences = len(re.findall(r"\bProbeNativeContextReadiness\s*\(", viogpu_code))
    if probe_occurrences != 2:
        fail("ProbeNativeContextReadiness must have one definition and only the transport call site")
    transport_start = function_body("VioGpuAdapter::StartNativeContextTransport", viogpu_code)
    require_call_count(transport_start, "ProbeNativeContextReadiness", 1, "transport start")
    transport_start_compact = compact_code(transport_start)
    virtio_init_offset = transport_start_compact.find("status=VioGpuAdapterInit(pDispInfo);")
    shared_memory_offset = transport_start_compact.find(
        "m_PciResources.QueryHostVisibleRegion(&hostVisibleBar,&hostVisibleOffset,&hostVisibleSize)"
    )
    buffer_offset = transport_start_compact.find("m_GpuBuf.Init(allocation)")
    if min(virtio_init_offset, shared_memory_offset, buffer_offset) < 0 or not (
        virtio_init_offset < shared_memory_offset < buffer_offset
    ):
        fail("Native Context transport must validate the standard host-visible BAR after VirtIO PCI initialization")
    hw_init_compact = compact_code(hw_init)
    probe_offset = compact_code(transport_start).find("status=ProbeNativeContextReadiness();")
    idr_offset = compact_code(transport_start).find("m_Idr.Init(1,VIOGPU_NATIVE_RESOURCE_ID_START)")
    if min(probe_offset, buffer_offset, idr_offset) < 0 or not (buffer_offset < idr_offset < probe_offset):
        fail("HWInit must probe only after control buffers and the ID allocator are initialized")
    if compact_code(transport_start).count("BOOLEANinitializeResourceIds=TRUE;") != 1:
        fail("transport start must keep a single allocator initialization gate for DOD and Native Context")
    require_call_count(hw_init, "StartWorkThread", 1, "HWInit")
    if probe_offset > transport_start_compact.find("returnSTATUS_SUCCESS;"):
        fail("transport start must complete readiness probing before returning success")
    if hw_init_compact.count("returnFailNativeContextInitialization(status);") != 1:
        fail("HWInit must use one complete native-context failure unwind")
    adapter_init_compact = compact_code(adapter_init)
    if adapter_init_compact.count("m_bVirtioInitialized=TRUE;") != 1:
        fail("adapter initialization must retain the transport ownership flag exactly once")
    if adapter_init_compact.count("m_bQueuesInitialized=TRUE;") != 1:
        fail("adapter initialization must retain the queue ownership flag exactly once")

    d0_compact = compact_code(d0_power)
    for fragment, description in (
        ("BeginNativeContextInitialization()", "D0 initialization begin"),
        ("StartNativeContextTransport(&pCurrentMode->DispInfo)", "D0 transport start"),
        ("StartWorkThread()", "D0 worker start"),
        ("CompleteNativeContextInitialization()", "D0 readiness completion"),
    ):
        if d0_compact.count(compact_code(fragment)) != 1:
            fail(f"D0 must perform {description} exactly once")
    if d0_compact.find("BeginNativeContextInitialization()") > d0_compact.find("StartNativeContextTransport(&pCurrentMode->DispInfo)"):
        fail("D0 must begin lifecycle before starting transport")
    if d0_compact.find("StartNativeContextTransport(&pCurrentMode->DispInfo)") > d0_compact.find("StartWorkThread()"):
        fail("D0 must start transport before its worker")
    if d0_compact.find("StartWorkThread()") > d0_compact.find("CompleteNativeContextInitialization()"):
        fail("D0 must publish readiness only after its worker starts")
    if d0_compact.count("returnFailNativeContextInitialization(") != 2:
        fail("D0 must use the native-context failure unwind for transport and readiness failures")
    for power_state in ("PowerDeviceD1", "PowerDeviceD2", "PowerDeviceD3"):
        if len(re.findall(rf"\bcase\s+{power_state}\s*:", d0_power)) != 1:
            fail(f"power teardown must handle {power_state} exactly once")
    teardown_start = d0_compact.find("casePowerDeviceD1:casePowerDeviceD2:casePowerDeviceD3:")
    teardown_end = d0_compact.find("break;", teardown_start)
    teardown = d0_compact[teardown_start:teardown_end]
    if teardown_start < 0 or teardown.count("StopNativeContextTransport()") != 1:
        fail("D1/D2/D3 teardown must stop the native-context transport exactly once")
    d123_failure = (
        "NTSTATUSstatus=StopNativeContextTransport();"
        "if(!NT_SUCCESS(status)){returnstatus;}"
        "pCurrentMode->Flags.FrameBufferIsActive=FALSE;"
    )
    if d123_failure not in teardown:
        fail("D1/D2/D3 teardown must propagate stop failure before clearing display ownership")

    if "StopNativeContextTransportLocked()" not in compact_code(failure):
        fail("initialization failure must use the locked native-context teardown")
    if "KeReleaseMutex(&m_NativeContextLifecycleMutex,FALSE);" not in compact_code(failure):
        fail("initialization failure must release the lifecycle mutex")
    if "StopNativeContextTransport()" not in compact_code(hw_close):
        fail("HWClose must use the complete native-context transport unwind")
    stop_compact = compact_code(stop)
    for fragment, description in (
        ("InvalidateNativeContextRegistrationsLocked()", "runtime context invalidation"),
        ("m_CtrlQueue.QuiesceSynchronousRequests()", "synchronous queue quiesce"),
        ("StopWorkThread()", "worker stop"),
        ("InterlockedExchange(&m_InterruptDispatchEnabled,FALSE)", "ISR publication gate"),
        ("m_CtrlQueue.DisableInterrupt()", "control-queue interrupt disable"),
        ("m_CursorQueue.DisableInterrupt()", "cursor-queue interrupt disable"),
        ("virtio_device_reset_checked(&m_VioDev)", "VirtIO reset"),
        ("virtio_get_status(&m_VioDev)", "VirtIO reset-status proof"),
        ("RetireAllNativeContextOwnersLocked()", "Host context retirement"),
        ("KeFlushQueuedDpcs()", "DPC drain"),
        ("virtio_delete_queues(&m_VioDev)", "VirtIO queue deletion"),
        ("m_CtrlQueue.CompleteSynchronousRequestTeardown()", "synchronous queue teardown"),
        ("m_FrameSegment.Close()", "frame segment teardown"),
        ("m_CursorSegment.Close()", "cursor segment teardown"),
        ("m_GpuBuf.Close()", "control-buffer allocator teardown"),
        ("InterlockedExchange(&m_NativeContextState,VioGpuNativeContextOffline)", "offline publication"),
    ):
        if fragment not in stop_compact:
            fail(f"transport teardown must include {description}")

    quiescing_publications = (
        stop_compact.find(
            "InterlockedCompareExchange(&m_NativeContextState,VioGpuNativeContextQuiescing,VioGpuNativeContextFailed)"
        ),
        stop_compact.find(
            "InterlockedCompareExchange(&m_NativeContextState,VioGpuNativeContextQuiescing,state)"
        ),
    )
    generation_advances = [
        match.start()
        for match in re.finditer(
            re.escape("InterlockedIncrement(&m_NativeContextGeneration)"),
            stop_compact,
        )
    ]
    reset_generation_advances = [
        match.start()
        for match in re.finditer(
            re.escape("InterlockedIncrement64(&m_NativeContextResetGeneration)"),
            stop_compact,
        )
    ]
    invalidate_offset = stop_compact.find("InvalidateNativeContextRegistrationsLocked()")
    if (
        min(quiescing_publications) < 0
        or len(generation_advances) != 2
        or len(reset_generation_advances) != 2
        or max(*quiescing_publications, *generation_advances, *reset_generation_advances) > invalidate_offset
    ):
        fail("every teardown path must publish Quiescing and advance both generations before invalidating registrations")
    quiesce_offset = stop_compact.find("m_CtrlQueue.QuiesceSynchronousRequests()")
    worker_offset = stop_compact.find("StopWorkThread()")
    gate_offset = stop_compact.find("InterlockedExchange(&m_InterruptDispatchEnabled,FALSE)", worker_offset)
    reset_offset = stop_compact.find("virtio_device_reset_checked(&m_VioDev)")
    reset_status_offset = stop_compact.find("virtio_get_status(&m_VioDev)", reset_offset)
    retire_offset = stop_compact.find("RetireAllNativeContextOwnersLocked()", reset_status_offset)
    delete_queue_offset = stop_compact.find("virtio_delete_queues(&m_VioDev)", retire_offset)
    ordered_offsets = (
        (max(quiescing_publications), "quiescing publication"),
        (invalidate_offset, "runtime context invalidation"),
        (quiesce_offset, "synchronous queue quiesce"),
        (worker_offset, "worker stop"),
        (gate_offset, "ISR publication gate"),
        (reset_offset, "VirtIO reset"),
        (reset_status_offset, "VirtIO reset-status proof"),
        (retire_offset, "Host context retirement"),
        (delete_queue_offset, "VirtIO queue deletion"),
    )
    for (offset, description), (next_offset, next_description) in zip(ordered_offsets, ordered_offsets[1:]):
        if offset < 0 or next_offset < 0 or offset > next_offset:
            fail(f"transport teardown must perform {description} before {next_description}")

    no_reset_blocks = [
        canonical_code(body)
        for condition, body, _, _ in if_blocks(stop)
        if set(canonical_code(condition).split("&&"))
        == {"!IsListEmpty(&m_NativeContextRegistry)", "!m_bVirtioInitialized"}
    ]
    no_reset_failure = "FailNativeContextAtAnyIrql(VioGpuNativeFailSiteTransportRegistryLive);returnSTATUS_DEVICE_NOT_READY;"
    if len(no_reset_blocks) != 1 or no_reset_failure not in no_reset_blocks[0]:
        fail("transport teardown must retain Host ownership when no VirtIO reset can prove retirement")

    reset_guard_blocks = [
        (canonical_code(condition), canonical_code(body))
        for condition, body, _, _ in if_blocks(stop)
        if "virtio_get_status(&m_VioDev)" in canonical_code(condition)
    ]
    expected_reset_guard = "!NT_SUCCESS(status)||virtio_get_status(&m_VioDev)!=0"
    reset_failure_body = "FailNativeContextAtAnyIrql(VioGpuNativeFailSiteTransportStatus);returnNT_SUCCESS(status)?STATUS_DEVICE_NOT_READY:status;"
    if (
        len(reset_guard_blocks) != 1
        or reset_guard_blocks[0][0] != expected_reset_guard
        or reset_guard_blocks[0][1] != reset_failure_body
    ):
        fail("transport teardown must retire Host ownership only after successful reset and exact zero device status")

    gate_offset = stop_compact.find("InterlockedExchange(&m_InterruptDispatchEnabled,FALSE)")
    first_barrier_offset = stop_compact.find("status=SynchronizeInterruptMessages();", gate_offset)
    flush_offset = stop_compact.find("KeFlushQueuedDpcs()", first_barrier_offset)
    disable_control_offset = stop_compact.find("m_CtrlQueue.DisableInterrupt()", flush_offset)
    disable_cursor_offset = stop_compact.find("m_CursorQueue.DisableInterrupt()", disable_control_offset)
    if not (
        0 <= gate_offset < first_barrier_offset < flush_offset < disable_control_offset < disable_cursor_offset
    ):
        fail("queue teardown must gate, barrier, drain DPCs, and disable both queue interrupts in order")

    teardown_order = (
        ("RetireAllNativeContextOwnersLocked()", "Host context retirement"),
        ("virtio_delete_queues(&m_VioDev)", "VirtIO queue deletion"),
        ("virtio_device_shutdown(&m_VioDev)", "VirtIO shutdown"),
        ("m_CtrlQueue.CompleteSynchronousRequestTeardown()", "synchronous queue teardown"),
        ("m_FrameSegment.Close()", "frame segment teardown"),
        ("m_CursorSegment.Close()", "cursor segment teardown"),
        ("m_GpuBuf.Close()", "control-buffer allocator teardown"),
        ("InterlockedExchange(&m_NativeContextState,VioGpuNativeContextOffline)", "offline publication"),
    )
    teardown_offsets = [(stop_compact.find(fragment), description) for fragment, description in teardown_order]
    for (offset, description), (next_offset, next_description) in zip(teardown_offsets, teardown_offsets[1:]):
        if offset > next_offset:
            fail(f"transport teardown must perform {description} before {next_description}")
    offline_publish = stop_compact.find("InterlockedExchange(&m_NativeContextState,VioGpuNativeContextOffline)")
    buffer_drain = stop_compact.find("if(!m_GpuBuf.Close())")
    buffer_drain_failure = stop_compact.find(
        "FailNativeContextAtAnyIrql(VioGpuNativeFailSiteTransportBufClose);returnSTATUS_DEVICE_NOT_READY;", buffer_drain
    )
    if min(buffer_drain, buffer_drain_failure, offline_publish) < 0 or not (
        buffer_drain < buffer_drain_failure < offline_publish
    ):
        fail("transport teardown must retain the adapter when terminal control-buffer ownership cannot drain")
    failed_path = stop_compact.find("if(state==VioGpuNativeContextFailed)")
    failed_transition = stop_compact.find(
        "InterlockedCompareExchange(&m_NativeContextState,VioGpuNativeContextQuiescing,VioGpuNativeContextFailed)"
    )
    if failed_path < 0 or failed_transition < failed_path:
        fail("failed transport state must transition to quiescing instead of returning early")
    if stop_compact[:failed_path].count(no_reset_failure) != 1:
        fail("only the no-reset Host-ownership guard may fail before processing retained Failed state")
    failed_block_end = stop_compact.find("if(state==VioGpuNativeContextOffline)", failed_path)
    if failed_block_end < 0 or "return" in stop_compact[failed_path:failed_transition]:
        fail("failed transport state must not return before transitioning to quiescing")

    helper = canonical_code(function_body("VioGpuAdapter::SynchronizeInterruptMessages", VIOGPU_CODE))
    message_count = "ULONGmessageCount=m_PciResources.GetInterruptMessageCount();"
    empty_success = "if(messageCount==0){returnSTATUS_SUCCESS;}"
    trusted_count = (
        "if(!m_PciResources.HasKnownInterruptMessageCount())"
        "{returnSTATUS_DEVICE_NOT_READY;}"
    )
    interface_guard = (
        "if(dxgkInterface==NULL||dxgkInterface->DxgkCbSynchronizeExecution==NULL)"
        "{returnSTATUS_DEVICE_NOT_READY;}"
    )
    barrier_loop = "for(ULONGmessageNumber=0;messageNumber<messageCount;++messageNumber)"
    barrier_failure = "if(!NT_SUCCESS(barrierStatus)||!barrierResult)"
    barrier_return = "returnNT_SUCCESS(barrierStatus)?STATUS_DEVICE_NOT_READY:barrierStatus;"
    message_offset = helper.find(message_count)
    empty_offset = helper.find(empty_success, message_offset)
    trusted_offset = helper.find(trusted_count, empty_offset)
    interface_offset = helper.find(interface_guard, trusted_offset)
    loop_offset = helper.find(barrier_loop, interface_offset)
    failure_offset = helper.find(barrier_failure, loop_offset)
    return_offset = helper.find(barrier_return, failure_offset)
    if min(message_offset, empty_offset, trusted_offset, interface_offset, loop_offset, failure_offset, return_offset) < 0 or not (
        message_offset < empty_offset < trusted_offset < interface_offset < loop_offset < failure_offset < return_offset
    ):
        fail("ISR barrier helper must require a complete count, synchronize every retained message, and fail closed")
    if (
        helper.count("GetInterruptMessageCount()") != 1
        or helper.count("HasKnownInterruptMessageCount()") != 1
        or "IsMSIEnabled()" in helper
        or "m_bQueuesInitialized" in helper
        or helper.count("barrierStatus=") != 1
        or helper.count("barrierResult=") != 1
        or "&barrierResult);if(!NT_SUCCESS(barrierStatus)||!barrierResult)" not in helper
    ):
        fail("ISR barrier status and result must be validated immediately after synchronization")
    stop_canonical = canonical_code(stop)
    helper_calls = [match.start() for match in re.finditer(r"\bSynchronizeInterruptMessages\s*\(\s*\)", stop_canonical)]
    final_barrier = helper_calls[1] if len(helper_calls) == 2 else -1
    reset_status_canonical_offset = stop_canonical.find("virtio_get_status(&m_VioDev)", reset_offset)
    publish_2d_retirement = stop_canonical.find("Publish2DResetRetirementLocked()", reset_status_canonical_offset)
    retire_native_owners = stop_canonical.find("RetireAllNativeContextOwnersLocked()", publish_2d_retirement)
    delete_queues = stop_canonical.find("virtio_delete_queues(&m_VioDev)", retire_native_owners)
    if (
        len(helper_calls) != 2
        or min(reset_status_canonical_offset, publish_2d_retirement, retire_native_owners, final_barrier, delete_queues) < 0
        or not reset_status_canonical_offset < publish_2d_retirement < retire_native_owners < final_barrier < delete_queues
    ):
        fail("transport teardown must publish reset-proven retirement before the final barrier and queue deletion")

    retire_all = canonical_code(function_body("VioGpuAdapter::RetireAllNativeContextOwnersLocked", VIOGPU_CODE))
    require_order(
        retire_all,
        (
            "PLIST_ENTRYentry=m_NativeContextRegistry.Flink;",
            "if(owner->ControlAddress!=NULL)",
            "m_PciResources.UnmapHostVisibleAddress(owner->ControlAddress)",
            "if(!NT_SUCCESS(status)){returnstatus;}",
            "owner->ControlAddress=NULL;",
            "owner->ControlBarOffset=0;",
            "RemoveEntryList(entry);",
            "deleteowner;",
            "returnSTATUS_SUCCESS;",
        ),
        "reset retirement must unmap each retained control BAR slot before deleting its owner",
    )
    retire_call = stop_canonical.find("status=RetireAllNativeContextOwnersLocked();", publish_2d_retirement)
    retire_failure = stop_canonical.find(
        "if(!NT_SUCCESS(status)){FailNativeContextAtAnyIrql(VioGpuNativeFailSiteTransportRetireOwners);returnstatus;}", retire_call
    )
    if min(retire_call, retire_failure, final_barrier) < 0 or not retire_call < retire_failure < final_barrier:
        fail("transport teardown must preserve owners and stop before queue deletion when BAR-slot unmap fails")
    if compact_code(reset).count("FailNativeContextAtAnyIrql(VioGpuNativeFailSiteResetDeviceEntry)") != 1:
        fail("ResetDevice must fail closed through the nonpaged native-context failure path exactly once")
    destructor_compact = compact_code(destructor)
    if "StopNativeContextTransport()" not in destructor_compact:
        fail("adapter destruction must use the native-context transport teardown")

    terminal_parameters = "_Inout_ PGPU_VBUFFER buffer"
    terminal_arm = canonical_code(
        function_body_with_parameters("VioGpuArmVbufferTerminalCallbacks", terminal_parameters, QUEUE_CODE)
    )
    require_order(
        terminal_arm,
        (
            "KeClearEvent(&buffer->terminal_callback_event);",
            "InterlockedCompareExchange(&buffer->terminal_callback_state,VioGpuVbufferTerminalArmed,"
            "VioGpuVbufferTerminalUnarmed)==VioGpuVbufferTerminalUnarmed",
            "if(!armed)",
            "KeSetEvent(&buffer->terminal_callback_event,IO_NO_INCREMENT,FALSE);",
            "returnarmed;",
        ),
        "terminal callback arming must clear the event only for the Unarmed-to-Armed owner",
    )
    terminal_claim = canonical_code(
        function_body_with_parameters("VioGpuClaimVbufferTerminalCallbacks", terminal_parameters, QUEUE_CODE)
    )
    for fragment in (
        "InterlockedCompareExchange(&buffer->terminal_callback_state,VioGpuVbufferTerminalClaimed,"
        "VioGpuVbufferTerminalArmed)",
        "returnVioGpuVbufferTerminalClaimWon;",
        "previous==VioGpuVbufferTerminalUnarmed?VioGpuVbufferTerminalClaimUnarmed:"
        "VioGpuVbufferTerminalClaimLost",
    ):
        if fragment not in terminal_claim:
            fail(f"terminal callbacks must have one Armed-to-Claimed owner: {fragment}")
    terminal_complete = canonical_code(
        function_body_with_parameters("VioGpuCompleteVbufferTerminalCallbacks", terminal_parameters, QUEUE_CODE)
    )
    require_order(
        terminal_complete,
        (
            "InterlockedCompareExchange(&buffer->terminal_callback_state,VioGpuVbufferTerminalCompleted,"
            "VioGpuVbufferTerminalClaimed);",
            "state==VioGpuVbufferTerminalClaimed||state==VioGpuVbufferTerminalCompleted",
            "KeSetEvent(&buffer->terminal_callback_event,IO_NO_INCREMENT,FALSE);",
        ),
        "terminal completion must publish Completed before waking teardown waiters",
    )
    terminal_wait = canonical_code(
        function_body_with_parameters("VioGpuWaitForVbufferTerminalCallbacks", terminal_parameters, QUEUE_CODE)
    )
    require_order(
        terminal_wait,
        (
            "state!=VioGpuVbufferTerminalClaimed",
            "state==VioGpuVbufferTerminalCompleted||state==VioGpuVbufferTerminalUnarmed",
            "KeGetCurrentIrql()!=PASSIVE_LEVEL",
            "KeWaitForSingleObject(&buffer->terminal_callback_event,Executive,KernelMode,FALSE,&timeout)==STATUS_SUCCESS",
            "InterlockedCompareExchange(&buffer->terminal_callback_state,0,0)==VioGpuVbufferTerminalCompleted",
        ),
        "terminal waiting must block only at PASSIVE_LEVEL and require a final Completed observation",
    )
    get_buffer = canonical_code(function_body("VioGpuBuf::GetBuf", QUEUE_CODE))
    require_order(
        get_buffer,
        (
            "memset(pbuf,0,VBUFFER_SIZE);",
            "KeInitializeEvent(&pbuf->completion_event,NotificationEvent,FALSE);",
            "KeInitializeEvent(&pbuf->terminal_callback_event,NotificationEvent,TRUE);",
            "InsertTailList(&m_InUseBufs,&pbuf->list_entry);",
        ),
        "every recycled GPU_VBUFFER must start terminal-unarmed with a signaled terminal event",
    )

    lock_offsets = [match.start() for match in re.finditer(r"\bKeAcquireSpinLock\s*\(", buffer_close)]
    unlock_offsets = [match.start() for match in re.finditer(r"\bKeReleaseSpinLock\s*\(", buffer_close)]
    free_offsets = [match.start() for match in re.finditer(r"\bFreeMemory\s*\(", buffer_close)]
    if len(lock_offsets) != 2 or len(unlock_offsets) != 2 or len(free_offsets) != 3:
        fail("control-buffer teardown must detach once, support one failed-wait reinsertion, and free three buffer stores")
    if not lock_offsets[0] < unlock_offsets[0] < lock_offsets[1] < unlock_offsets[1] < free_offsets[-1]:
        fail("control-buffer teardown must keep detach and failed-wait reinsertion under separate spin-lock regions")
    if any(offset < unlock_offsets[0] for offset in free_offsets):
        fail("control-buffer teardown must detach every buffer before freeing allocations outside the spin lock")
    for list_name in ("m_InUseBufs", "m_FreeBufs"):
        drain = rf"\bwhile\s*\(\s*!\s*IsListEmpty\s*\(\s*&{list_name}\s*\)\s*\)"
        if len(re.findall(drain, buffer_close)) != 1:
            fail(f"control-buffer teardown must detach {list_name} exactly once")
    for member in ("m_uCount", "m_uCountMin"):
        writes = variable_write_offsets(buffer_close, member)
        expected_writes = 2 if member == "m_uCount" else 1
        if len(writes) != expected_writes or not lock_offsets[0] < writes[0] < unlock_offsets[0]:
            fail(f"control-buffer teardown must clear {member} while holding the detach lock")
    if not lock_offsets[1] < variable_write_offsets(buffer_close, "m_uCount")[1] < unlock_offsets[1]:
        fail("a terminal-callback wait failure must restore the in-use buffer count under the spin lock")
    require_order(
        canonical_code(buffer_close),
        (
            "VIOGPU_VBUFFER_TERMINAL_CLAIMclaim=VioGpuClaimVbufferTerminalCallbacks(buffer);",
            "claim!=VioGpuVbufferTerminalClaimLost",
            "VioGpuDetachVbufferTerminalCallbacks(buffer);",
            "cancelCallback(cancelContext);",
            "VioGpuCompleteVbufferTerminalCallbacks(buffer);",
            "elseif(!VioGpuWaitForVbufferTerminalCallbacks(buffer))",
            "InsertTailList(&m_InUseBufs,&buffer->list_entry);",
            "++m_uCount;",
            "drained=FALSE;",
            "continue;",
            "returndrained;",
        ),
        "control-buffer teardown must claim terminal callbacks or retain a buffer whose terminal owner did not drain",
    )
    for argument in ("buffer->resp_buf", "buffer->data_buf", "buffer"):
        if len(re.findall(rf"\bFreeMemory\s*\(\s*{re.escape(argument)}\s*\)\s*;", buffer_close)) != 1:
            fail(f"control-buffer teardown must free exactly {argument}")

    segment_close_compact = compact_code(segment_close)
    for fragment, description in (
        ("if(m_pVAddr!=NULL&&m_bSystemMemory)", "owned-memory guard"),
        ("delete[]reinterpret_cast<PBYTE>(m_pVAddr);", "owned-memory release"),
        ("elseif(m_pVAddr!=NULL&&m_bMapped)", "mapped-framebuffer guard"),
        ("(void)UnmapFrameBuffer(m_pVAddr,(ULONG)m_Size);", "mapped-framebuffer release"),
        ("m_pVAddr=NULL;", "address clear"),
        ("delete[]reinterpret_cast<PBYTE>(m_pSGList);", "scatter-gather release"),
        ("m_pSGList=NULL;", "scatter-gather clear"),
        ("m_bSystemMemory=FALSE;", "system-memory clear"),
        ("m_bMapped=FALSE;", "mapping clear"),
        ("m_Size=0;", "size clear"),
    ):
        if segment_close_compact.count(fragment) != 1:
            fail(f"memory-segment teardown must contain exactly one {description}")
    for member in (
        "m_pVAddr",
        "m_pSGList",
        "m_bSystemMemory",
        "m_bMapped",
        "m_Size",
    ):
        if len(variable_write_offsets(segment_close, member)) != 1:
            fail(f"memory-segment teardown must publish exactly one final write to {member}")


def check_no_retired_variant_contract(sources: dict[Path, str]) -> None:
    """Keep compiled sources independent of the retired split variant."""
    retired_tokens = ("VIOGPU_FULL_WDDM",)
    compiled_source = "\n".join(sources.values())
    for token in retired_tokens:
        if token in compiled_source:
            fail(f"compiled source must not retain retired variant machinery: {token}")


def check_queue_failure_semantics() -> None:
    queue_header = strip_cpp_comments_and_literals(QUEUE_HEADER_SOURCE)
    add_buf = function_body("AddBuf", queue_header)
    if len(re.findall(r"\bvirtqueue_add_buf\s*\(", add_buf)) != 1:
        fail("AddBuf must submit exactly once when the virtqueue exists")
    add_buf_compact = compact_code(add_buf)
    conditional_return = re.search(
        r"\breturn\s+m_pVirtQueue\s*\?\s*virtqueue_add_buf\s*\([^;]+\)\s*:\s*-1\s*;",
        add_buf,
        re.DOTALL,
    )
    guarded_return = re.search(
        r"\bif\s*\(\s*m_pVirtQueue\s*==\s*(?:NULL|nullptr)\s*\)\s*\{\s*return\s+-1\s*;\s*\}"
        r"\s*return\s+virtqueue_add_buf\s*\(",
        add_buf,
        re.DOTALL,
    )
    if conditional_return is None and guarded_return is None:
        fail("AddBuf must return a negative error when no virtqueue is initialized")

    for name in ("CtrlQueue::QueueBuffer", "CrsrQueue::QueueCursor"):
        body = compact_code(function_body(name, QUEUE_CODE))
        enqueue = "ret=AddBuf("
        guarded_kick = "if(ret>=0){Kick();}"
        if body.count(enqueue) != 1 or body.count(guarded_kick) != 1:
            fail(f"{name} must kick exactly once and only after AddBuf succeeds")

    close_body = function_body("VioGpuQueue::Close", QUEUE_CODE)
    close = canonical_code(close_body)
    close_match = re.search(
        r"Lock\(&(?P<irql>\w+)\);m_pVirtQueue=NULL;Unlock\((?P=irql)\);",
        close,
    )
    if (
        close.count("m_pVirtQueue=NULL;") != 1
        or len(variable_write_offsets(close_body, "m_pVirtQueue")) != 1
        or close_match is None
    ):
        fail("queue close must clear the virtqueue while holding the queue lock")

    submit_body = function_body_with_parameters(
        "CtrlQueue::SubmitSynchronousLocked",
        "PGPU_VBUFFER buf, _Out_ PBOOLEAN release_buffer, _Out_ PBOOLEAN submitted",
        QUEUE_CODE,
    )
    submit = compact_code(submit_body)
    require_single_final_return(submit_body, "return TRUE;", "synchronous submit")
    initial_epoch = "requestEpochState=VioGpuReadSynchronousEpochState(&m_SynchronousEpochState)"
    finite_wait = "KeWaitForSingleObject(&buf->completion_event,Executive,KernelMode,FALSE,&timeout)"
    if submit.count(initial_epoch) != 1 or submit.count(finite_wait) != 1:
        fail("synchronous submit must capture one epoch and use one finite descriptor wait")
    timeout_blocks = [
        body
        for condition, body, _, _ in if_blocks(submit_body)
        if canonical_code(condition) in ("status!=STATUS_SUCCESS", "STATUS_SUCCESS!=status")
    ]
    if len(timeout_blocks) != 1 or not canonical_code(timeout_blocks[0]).startswith(
        "RecordFirstSynchronousTimeout(buf,status,requestEpochState,reinterpret_cast<ULONG_PTR>(_ReturnAddress()));"
        "PoisonSynchronousRequests();*release_buffer=FALSE;"
    ):
        fail("synchronous submit timeout must poison the epoch and retain the device-owned descriptor")
    epoch_terms = {
        "completedEpochState!=requestEpochState",
        "buf->synchronous_epoch_state!=requestEpochState",
        "VioGpuSynchronousState(completedEpochState)!=VioGpuSynchronousEnabled",
    }
    epoch_blocks = [
        (condition, body, start)
        for condition, body, start, _ in if_blocks(submit_body)
        if set(canonical_code(condition).split("||")) == epoch_terms
    ]
    if len(epoch_blocks) != 1:
        fail("synchronous submit must reject completion from a raced epoch")
    if "*release_buffer=FALSE;" not in canonical_code(epoch_blocks[0][1]):
        fail("synchronous submit must retain a descriptor whose completion epoch raced teardown")
    release_writes = re.findall(
        r"\*\s*release_buffer\s*=(?!=)\s*(TRUE|FALSE|true|false)\s*;",
        submit_body,
    )
    release_writes = [canonical_code(value) for value in release_writes]
    if (
        release_writes.count("TRUE") != 1
        or release_writes.count("FALSE") != 2
        or len(release_writes) != 3
        or len(variable_write_offsets(submit_body, "*release_buffer")) != 3
    ):
        fail("synchronous submit must publish one initial and two failure-path descriptor ownership decisions")

    submitted_writes = re.findall(
        r"\*\s*submitted\s*=(?!=)\s*(TRUE|FALSE|true|false)\s*;",
        submit_body,
    )
    submitted_writes = [canonical_code(value) for value in submitted_writes]
    queue_call = submit.find("if(QueueSynchronousBuffer(buf,&m_SynchronousEpochState,requestEpochState)<0)")
    submitted_true = submit.find("*submitted=TRUE;")
    if (
        submitted_writes != ["FALSE", "TRUE"]
        or len(variable_write_offsets(submit_body, "*submitted")) != 2
        or queue_call < 0
        or submitted_true < queue_call
    ):
        fail("synchronous submit must publish Submitted only after the descriptor enters the queue")

    for name in (
        "CtrlQueue::CreateResource",
        "CtrlQueue::ResFlush",
        "CtrlQueue::TransferToHost2D",
        "CtrlQueue::DestroyResource",
        "CtrlQueue::DetachBacking",
        "CtrlQueue::SetScanout",
    ):
        asynchronous = canonical_code(function_body(name, QUEUE_CODE))
        if "if(cmd==NULL||vbuf==NULL)" not in asynchronous:
            fail(f"{name} must fail safely when its command buffer cannot be allocated")
        queue_failure = asynchronous.find("if(QueueBuffer(vbuf)<0)")
        release = asynchronous.find("ReleaseBuffer(vbuf)", queue_failure)
        if queue_failure < 0 or release < queue_failure:
            fail(f"{name} must release an asynchronous command buffer after queue failure")

    attach = canonical_code(function_body("CtrlQueue::AttachBacking", QUEUE_CODE))
    if "returnFALSE;" not in attach or not attach.endswith("returnTRUE;"):
        fail("CtrlQueue::AttachBacking must report asynchronous enqueue failure to its caller")


def check_control_queue_dma_and_response_contract() -> None:
    """Require page-complete SG lists and an exact CTX_CREATE response classifier."""
    sg_body = canonical_code(function_body("BuildSGElements", QUEUE_CODE))
    for fragment in (
        "while(size!=0)",
        "count>=capacity",
        "!MmIsAddressValid(current)",
        "fragmentSize=min(size,static_cast<ULONG>(PAGE_SIZE-BYTE_OFFSET(current)))",
        "physicalAddress=MmGetPhysicalAddress(current)",
        "sg[count].length=fragmentSize",
        "sg[count].physAddr=physicalAddress",
        "current+=fragmentSize",
        "size-=fragmentSize",
    ):
        if sg_body.count(fragment) != 1:
            fail(f"control DMA SG builder must contain exactly one page-fragment contract: {fragment}")

    queue = canonical_code(function_body("CtrlQueue::QueueBuffer", QUEUE_CODE))
    control = canonical_code(function_body_with_parameters(
        "BuildControlSG",
        "const GPU_VBUFFER *buf, VirtIOBufferDescriptor *sg, UINT capacity, PUINT outcnt, PUINT incnt",
        QUEUE_CODE,
    ))
    if control.count("BuildSGElements(") != 3:
        fail("control queue must fragment command, payload, and response DMA ranges independently")
    require_order(
        control,
        (
            "UINTrequired=ControlDescriptorCount(buf);",
            "required==0||required>capacity||sg==NULL",
            "BuildSGElements(sg,capacity,buf->buf,static_cast<ULONG>(buf->size))",
            "if(written==0){returnFALSE;}",
            "BuildSGElements(sg+written,capacity-written,buf->data_buf,buf->data_size)",
            "if(dataCount==0){returnFALSE;}",
            "written+=dataCount;",
            "BuildSGElements(sg+written,capacity-written,buf->resp_buf,static_cast<ULONG>(buf->resp_size))",
            "if(responseCount==0){returnFALSE;}",
            "*outcnt=written;*incnt=responseCount;returnTRUE;",
        ),
        "control queue must bound and account for each output/input range before enqueue",
    )
    require_order(
        queue,
        (
            "UINTcapacity=ControlDescriptorCount(buf);",
            "if(capacity==0||m_pBuf==NULL)",
            "VirtIOBufferDescriptorinlineSg[VIOGPU_CONTROL_INLINE_SG_CAPACITY];",
            "if(capacity>VIOGPU_CONTROL_INLINE_SG_CAPACITY)",
            "if(KeGetCurrentIrql()>DISPATCH_LEVEL)",
            "ExAllocatePoolUninitialized(NonPagedPoolNx,static_cast<SIZE_T>(capacity)*sizeof(*sg),)",
            "if(sg==NULL)",
            "if(BuildControlSG(buf,sg,capacity,&outcnt,&incnt))",
            "Lock(&savedIrql);",
            "ret=AddBuf(sg,outcnt,incnt,buf,NULL,0);",
            "if(ret>=0){Kick();}",
            "Unlock(savedIrql);",
            "if(sg!=inlineSg){ExFreePoolWithTag(sg,);}",
            "returnret;",
        ),
        "large control SG storage must be bounded, allocated before locking, and freed after direct enqueue",
    )
    count = canonical_code(function_body("ControlDescriptorCount", QUEUE_CODE))
    if count.count("static_cast<ULONGLONG>(BYTE_OFFSET(") != 3 or (
        "returncount<=VIOGPU_CONTROL_SG_CAPACITY?static_cast<UINT>(count):0;" not in count
    ):
        fail("control descriptor sizing must use wide page counts and reject oversized packets")

    cursor = canonical_code(function_body("CrsrQueue::QueueCursor", QUEUE_CODE))
    if "VirtIOBufferDescriptorsg[2];" not in cursor or cursor.count("BuildSGElements(") != 1:
        fail("cursor queue must permit both page fragments of its at-most-one-page command")
    if re.search(r"\bBuildSGElement\s*\(", QUEUE_CODE):
        fail("no queue may retain the truncating single-fragment DMA helper")

    validator = canonical_code(function_body("VioGpuValidatePlainControlResponse", WIRE_HEADER_CODE))
    validation_returns = (
        "returnVioGpuHostResponseNotSubmitted;",
        "returnVioGpuHostResponseNotCompleted;",
        "returnVioGpuHostResponseTooShort;",
        "returnVioGpuHostResponseWrongSize;",
        "returnVioGpuHostResponseConfirmed;",
        "returnVioGpuHostResponseRejected;",
        "returnVioGpuHostResponseMalformed;",
    )
    require_order(
        validator,
        validation_returns,
        "CTX_CREATE response validation must distinguish transport, size, success, rejection, and malformed replies",
    )
    for fragment in validation_returns:
        if validator.count(fragment) != 1:
            fail(f"CTX_CREATE response validator must publish exactly one classification: {fragment}")
    if validator.count("response_size!=VIRTIO_GPU_CTRL_HDR_WIRE_SIZE") != 1:
        fail("CTX_CREATE response validator must require the exact 24-byte control response")
    if validator.count("type>=VIRTIO_GPU_RESP_ERR_UNSPEC") != 1 or validator.count(
        "type<=VIRTIO_GPU_RESP_ERR_INVALID_PARAMETER"
    ) != 1:
        fail("CTX_CREATE response validator must accept only the standard VirtIO-GPU error range as rejection")

    create = canonical_code(function_body("CtrlQueue::CreateNativeContext", QUEUE_CODE))
    if create.count("VioGpuValidatePlainControlResponse(") != 1:
        fail("CTX_CREATE must use the focused shared response validator exactly once")
    if create.count("PoisonNativeSynchronousRequests();") != 1:
        fail("ambiguous CTX_CREATE completion must poison the synchronous transport generation")
    if create.count("RtlCopyMemory(&m_LastNativeContextResponseDiagnostic,output,sizeof(m_LastNativeContextResponseDiagnostic));") != 2:
        fail("CTX_CREATE must publish both pre-submit and final response diagnostics")
    if VIOGPU_SOURCE.count('L"NativeContextCreateResponseValidation"') != 1:
        fail("runtime diagnostics must persist exactly one CTX_CREATE response validation category")


def check_synchronous_2d_control_transactions() -> None:
    queue_header = canonical_code(QUEUE_HEADER_CODE)
    method_names = (
        "CreateResource2DSynchronous",
        "AttachBackingSynchronous",
        "DetachBackingSynchronous",
        "UnrefResourceSynchronous",
        "SetScanoutSynchronous",
        "TransferToHost2DSynchronous",
        "FlushResourceSynchronous",
    )
    for method_name in method_names:
        if queue_header.count(f"VIOGPU_HOST_CONTEXT_RESULT{method_name}(") != 1:
            fail(f"full-WDDM 2D control API must declare exactly one {method_name} transaction")

    helper_body = function_body("CtrlQueue::SubmitSynchronousNoDataLocked", QUEUE_CODE)
    helper = canonical_code(helper_body)
    helper_requirements = (
        "BOOLEANreleaseBuffer=TRUE;",
        "BOOLEANsubmitted=FALSE;",
        "BOOLEANcompleted=SubmitSynchronousLocked(buf,&releaseBuffer,&submitted);",
        "VIOGPU_HOST_CONTEXT_RESULTresult=VioGpuHostContextUnknown;",
        "if(!submitted){RecordFirstSynchronousAdmission(VioGpuSynchronousAdmissionQueueSubmit,"
        "STATUS_DEVICE_NOT_READY,reinterpret_cast<ULONG_PTR>(_ReturnAddress()));result=VioGpuHostContextNotSubmitted;}",
        "elseif(completed&&buf->response_size==sizeof(GPU_CTRL_HDR))",
        "if(IsPlainControlResponse(response,VIRTIO_GPU_RESP_OK_NODATA))",
        "result=VioGpuHostContextConfirmed;",
        "elseif(IsPlainControlErrorResponse(response))",
        "result=VioGpuHostContextRejected;",
        "if(releaseBuffer){ReleaseBuffer(buf);}",
        "returnresult;",
    )
    for fragment in helper_requirements:
        if helper.count(fragment) != 1:
            fail(f"synchronous 2D response classification must retain exactly one: {fragment}")
    if helper.count("PoisonSynchronousRequests();") != 2:
        fail("synchronous 2D responses must poison both malformed-header and malformed-size completions")
    if helper.find("if(!submitted)") > helper.find("elseif(completed&&buf->response_size==sizeof(GPU_CTRL_HDR))"):
        fail("synchronous 2D response classification must resolve non-submission before reading a response")

    command_contracts = {
        "CreateResource2DSynchronous": (
            "VIRTIO_GPU_CMD_RESOURCE_CREATE_2D",
            "command->resource_id=resource_id;",
            "command->format=format;",
            "command->width=width;",
            "command->height=height;",
        ),
        "DetachBackingSynchronous": (
            "VIRTIO_GPU_CMD_RESOURCE_DETACH_BACKING",
            "command->resource_id=resource_id;",
        ),
        "UnrefResourceSynchronous": (
            "VIRTIO_GPU_CMD_RESOURCE_UNREF",
            "command->resource_id=resource_id;",
        ),
        "SetScanoutSynchronous": (
            "VIRTIO_GPU_CMD_SET_SCANOUT",
            "command->resource_id=resource_id;",
            "command->scanout_id=scanout_id;",
            "command->r.width=width;",
            "command->r.height=height;",
            "command->r.x=x;",
            "command->r.y=y;",
        ),
        "TransferToHost2DSynchronous": (
            "VIRTIO_GPU_CMD_TRANSFER_TO_HOST_2D",
            "command->resource_id=resource_id;",
            "command->offset=offset;",
            "command->r.width=width;",
            "command->r.height=height;",
            "command->r.x=x;",
            "command->r.y=y;",
        ),
        "FlushResourceSynchronous": (
            "VIRTIO_GPU_CMD_RESOURCE_FLUSH",
            "command->resource_id=resource_id;",
            "command->r.width=width;",
            "command->r.height=height;",
            "command->r.x=x;",
            "command->r.y=y;",
        ),
    }
    for method_name, required_fragments in command_contracts.items():
        body = canonical_code(function_body(f"CtrlQueue::{method_name}", QUEUE_CODE))
        if body.count("BeginSynchronousRequest()") != 1 or body.count("EndSynchronousRequest();") != 2:
            fail(f"{method_name} must hold one synchronous epoch and release it on allocation failure and completion")
        if body.count("SubmitSynchronousNoDataLocked(vbuf)") != 1:
            fail(f"{method_name} must classify exactly one synchronous no-data transaction")
        if "IsStandard2DResourceId(resource_id)" not in body:
            fail(f"{method_name} must keep standard 2D IDs disjoint from Native Context resource IDs")
        for fragment in required_fragments:
            if body.count(fragment) != 1:
                fail(f"{method_name} must retain exactly one wire field: {fragment}")

    attach = canonical_code(function_body("CtrlQueue::AttachBackingSynchronous", QUEUE_CODE))
    attach_sequence = (
        attach.find("entry_count>VIOGPU_MAX_BACKING_ENTRIES"),
        attach.find("PGPU_MEM_ENTRYownedEntries="),
        attach.find("RtlCopyMemory(ownedEntries,entries,entriesSize);"),
        attach.find("command->hdr.type=VIRTIO_GPU_CMD_RESOURCE_ATTACH_BACKING;"),
        attach.find("vbuf->data_buf=ownedEntries;"),
        attach.find("SubmitSynchronousNoDataLocked(vbuf)"),
    )
    if min(attach_sequence) < 0 or list(attach_sequence) != sorted(attach_sequence):
        fail("synchronous 2D attach must submit one bounded queue-owned backing table")
    if attach.count("BeginSynchronousRequest()") != 1 or attach.count("EndSynchronousRequest();") != 3:
        fail("synchronous 2D attach must release its epoch on both allocation failures and completion")
    for fragment in (
        "entries[index].addr==0",
        "entries[index].length==0",
        "entries[index].padding!=0",
        "entries[index].addr>MAXULONGLONG-(entries[index].length-1)",
        "command->nr_entries=entry_count;",
        "vbuf->data_size=(UINT)entriesSize;",
    ):
        if attach.count(fragment) != 1:
            fail(f"synchronous 2D attach must validate and retain exact backing data: {fragment}")

    scanout = canonical_code(function_body("CtrlQueue::SetScanoutSynchronous", QUEUE_CODE))
    disable = "BOOLEANdisable=resource_id==0&&width==0&&height==0&&x==0&&y==0;"
    if scanout.count(disable) != 1 or "scanout_id>=VIRTIO_GPU_MAX_SCANOUTS" not in scanout:
        fail("synchronous scanout must allow only an all-zero disable or a bounded standard 2D resource")


def check_wddm_2d_resource_ownership() -> None:
    queue_header = canonical_code(QUEUE_HEADER_CODE)
    expected_states = (
        "VioGpu2DResourceNone=0,"
        "VioGpu2DResourceCreated,"
        "VioGpu2DResourceBackingAttached,"
        "VioGpu2DResourceUnknown,"
        "VioGpu2DResourceGuestBlobBackingAttached,"
        "VioGpu2DResourceNativeAhbBackingAttached,"
        "VioGpu2DResourceNativeAhbMapped,"
    )
    if queue_header.count(expected_states) != 1:
        fail("2D primary resources must retain explicit none, created, attached, and unknown Host states")

    attached = canonical_code(function_body("VioGpuResourceBackingAttached", QUEUE_HEADER_CODE))
    if attached != ("returnstate==VioGpu2DResourceBackingAttached||"
                    "state==VioGpu2DResourceGuestBlobBackingAttached||"
                    "state==VioGpu2DResourceNativeAhbBackingAttached||"
                    "state==VioGpu2DResourceNativeAhbMapped;"):
        fail("only confirmed legacy, guest-blob, and Native AHB backing states may count as attached")
    native_ahb = canonical_code(function_body("VioGpuResourceNativeAhb", QUEUE_HEADER_CODE))
    if native_ahb != ("returnstate==VioGpu2DResourceNativeAhbBackingAttached||"
                      "state==VioGpu2DResourceNativeAhbMapped;"):
        fail("Native AHB ownership must include both created and mapped states")
    native_ahb_mapped = canonical_code(function_body("VioGpuResourceNativeAhbMapped", QUEUE_HEADER_CODE))
    if native_ahb_mapped != "returnstate==VioGpu2DResourceNativeAhbMapped;":
        fail("Native AHB mapped ownership must have one exact state")
    guest_create = canonical_code(function_body("CtrlQueue::CreateGuestBlobSynchronous", QUEUE_CODE))
    for fragment in (
        "!IsStandard2DResourceId(resource_id)",
        "covered<size",
        "RtlCopyMemory(ownedEntries,entries,entriesSize);",
        "RtlZeroMemory(command,sizeof(*command));",
        "command->blob_mem=VIRTIO_GPU_BLOB_MEM_GUEST;",
        "vbuf->data_buf=ownedEntries;",
        "SubmitSynchronousNoDataLocked(vbuf)",
    ):
        if guest_create.count(fragment) != 1:
            fail(f"primary guest-blob creation must retain its bounded context-zero backing contract: {fragment}")
    if "command->hdr.ctx_id=" in guest_create or "command->blob_flags=" in guest_create:
        fail("primary guest backing must not gain renderer context or sharing flags")
    guest_scanout = canonical_code(function_body("CtrlQueue::SetScanoutBlobSynchronous", QUEUE_CODE))
    if "VioGpuGuestScanoutBoundsValid(layout->Width,layout->Height,layout->Stride,layout->BackingSize)" not in guest_scanout:
        fail("guest scanout must validate the complete visible layout before queuing it")

    native_create = canonical_code(function_body("CtrlQueue::CreateNativeAhbBlobSynchronous", QUEUE_CODE))
    for fragment in (
        "!IsStandard2DResourceId(resource_id)",
        "VIRTIO_GPU_BLOB_MEM_HOST3D",
        "VIRTIO_GPU_BLOB_FLAG_USE_NATIVE_AHB",
        "command->nr_entries=0;",
        "command->size=0;",
        "nativeCommand->hdr.type=VIRTIO_GPU_CMD_RESOURCE_CREATE_NATIVE_AHB;",
        "nativeCommand->version=VIRTIO_GPU_NATIVE_AHB_REQUEST_VERSION;",
        "nativeCommand->size=VIRTIO_GPU_NATIVE_AHB_REQUEST_BODY_SIZE;",
        "nativeCommand->width=width;",
        "nativeCommand->height=height;",
        "nativeCommand->fourcc=requestedFourcc;",
        "nativeCommand->flags=0;",
        "response->width==width&&response->height==height",
        "response->fourcc==requestedFourcc&&authenticatedFormat==format",
        "VIRTIO_GPU_RESP_OK_NATIVE_AHB",
        "layout->BackingSize=allocationSize;",
    ):
        if native_create.count(fragment) != 1:
            fail(f"Native AHB creation must use a host-owned standard blob without SG entries: {fragment}")
    if "VIRTIO_GPU_BLOB_MEM_GUEST" in native_create:
        fail("Native AHB creation must not use guest blob memory")

    allocate_id = canonical_code(function_body("VioGpuAdapter::Allocate2DResourceId", VIOGPU_CODE))
    for fragment in (
        "KeGetCurrentIrql()!=PASSIVE_LEVEL",
        "!m_CtrlQueue.IsSynchronousRequestsHealthy()",
        "UINTresourceId=m_Idr.GetId();",
        "returnresourceId<VIOGPU_NATIVE_RESOURCE_ID_START?resourceId:0;",
    ):
        if allocate_id.count(fragment) != 1:
            fail(f"2D primary ID allocation must remain in the standard resource range: {fragment}")

    create_host = canonical_code(function_body("VioGpuAdapter::Create2DResourceBacking", VIOGPU_CODE))
    native_create_host = create_host.find("if(nativeAhb)")
    native_create_call = create_host.find("m_CtrlQueue.CreateNativeAhbBlobSynchronous(resourceId,backingSize,width,height,format,")
    native_create_state = create_host.find("*resourceState=VioGpu2DResourceNativeAhbBackingAttached;", native_create_call)
    if min(native_create_host, native_create_call, native_create_state) < 0 or not (
        native_create_host < native_create_call < native_create_state
    ):
        fail("Native AHB backing must have its own host-owned create branch and state transition")

    native_map = canonical_code(function_body("VioGpuAdapter::MapNativeAhbBlob", VIOGPU_CODE))
    for fragment in (
        "!IsStandard2DResourceId(resourceId)",
        "m_CtrlQueue.MapBlobSynchronous(resourceId,offset)",
        "*hostMapped=TRUE;",
        "m_PciResources.MapHostVisibleAddress(offset,length,address)",
    ):
        if native_map.count(fragment) != 1:
            fail(f"Native AHB mapping must use the standard blob BAR alias: {fragment}")
    if "m_CtrlQueue.UnmapBlobSynchronous(resourceId)" in native_map:
        fail("Native AHB map helper must not roll back a confirmed map; its caller owns the single UNMAP+UNREF transaction")
    native_unmap = canonical_code(function_body("VioGpuAdapter::UnmapNativeAhbBlob", VIOGPU_CODE))
    for fragment in ("!IsStandard2DResourceId(resourceId)", "m_CtrlQueue.UnmapBlobSynchronous(resourceId)"):
        if native_unmap.count(fragment) != 1:
            fail(f"Native AHB unmap must retire the resource-level BAR mapping: {fragment}")
    create_sequence = (
        create_host.find("entries==NULL||entryCount==0"),
        create_host.find("m_CtrlQueue.CreateResource2DSynchronous(resourceId,format,width,height)"),
        create_host.find("*resourceState=VioGpu2DResourceCreated;"),
        create_host.find("m_CtrlQueue.AttachBackingSynchronous(resourceId,entries,entryCount)"),
        create_host.find("*resourceState=VioGpu2DResourceBackingAttached;"),
    )
    if min(create_sequence) < 0 or list(create_sequence) != sorted(create_sequence):
        fail("2D primary creation must validate VidMm SG backing before ordered create and attach ownership")
    for fragment in (
        "backingSize>MAXULONG",
        "(backingSize&(PAGE_SIZE-1))!=0",
        "rollback=m_CtrlQueue.UnrefResourceSynchronous(resourceId);",
        "if(rollback==VioGpuHostContextConfirmed)",
        "*resourceState=VioGpu2DResourceNone;",
        "*resourceState=VioGpu2DResourceUnknown;",
        "FailNativeContextAtAnyIrql(",
    ):
        if fragment not in create_host:
            fail(f"2D primary creation must retain transactional Host ownership: {fragment}")
    rollback_call = create_host.find("rollback=m_CtrlQueue.UnrefResourceSynchronous(resourceId);")
    rollback_confirmed = create_host.find("if(rollback==VioGpuHostContextConfirmed)", rollback_call)
    rollback_none = create_host.find("*resourceState=VioGpu2DResourceNone;", rollback_confirmed)
    if min(rollback_call, rollback_confirmed, rollback_none) < 0 or not rollback_call < rollback_confirmed < rollback_none:
        fail("2D primary rollback may release ownership only after a confirmed UNREF")

    destroy_host = canonical_code(function_body("VioGpuAdapter::Destroy2DResource", VIOGPU_CODE))
    for fragment in (
        "result=m_CtrlQueue.UnrefResourceSynchronous(resourceId);",
        "*resourceState=VioGpu2DResourceNone;",
        "*resourceResetGeneration=0;",
        "elseif(result==VioGpuHostContextUnknown||result==VioGpuHostContextRejected)",
    ):
        if destroy_host.count(fragment) != 1:
            fail(f"2D primary teardown must retain confirmed-only UNREF ownership: {fragment}")
    confirmed_destroy_checks = destroy_host.count("if(result==VioGpuHostContextConfirmed)")
    if confirmed_destroy_checks not in (1, 2):
        fail("2D primary teardown must gate UNREF and final release on confirmed Host responses")
    if destroy_host.count("*resourceState=VioGpu2DResourceUnknown;") != 2:
        fail("2D primary teardown must quarantine generation mismatch and uncertain UNREF ownership")
    if destroy_host.count("*released=TRUE;") != 2:
        fail("2D primary teardown may release only an already-empty or confirmed-UNREF owner")
    if destroy_host.count("FailNativeContextAtAnyIrql(") != 3:
        fail("2D primary teardown must quarantine preexisting, generation-mismatched, and response-derived unknown ownership")
    if "result==VioGpuHostContextConfirmed||result==VioGpuHostContextRejected" in destroy_host:
        fail("2D primary teardown must not interpret INVALID_RESOURCE_ID as released ownership")
    native_destroy_gate = destroy_host.find("VioGpuResourceNativeAhbMapped(*resourceState)")
    native_destroy_unmap = destroy_host.find("m_CtrlQueue.UnmapBlobSynchronous(resourceId)", native_destroy_gate)
    native_destroy_unref = destroy_host.find("m_CtrlQueue.UnrefResourceSynchronous(resourceId)", native_destroy_unmap)
    if min(native_destroy_gate, native_destroy_unmap, native_destroy_unref) < 0 or not (
        native_destroy_gate < native_destroy_unmap < native_destroy_unref
    ):
        fail("Native AHB teardown must acknowledge UNMAP_BLOB before RESOURCE_UNREF")

    allocation_header = canonical_code(WDDM_DDI_HEADER_CODE)
    if allocation_header.count("VIOGPU_2D_RESOURCE_STATEResource2DState;") != 1:
        fail("each WDDM allocation must retain its exact 2D Host ownership state")
    if allocation_header.count("ULONGLONGResource2DResetGeneration;") != 1:
        fail("each WDDM allocation must retain the reset generation that owns its 2D Host state")
    create_allocation = canonical_code(function_body("VioGpuWddmCreateAllocation", WDDM_DDI_CODE))
    for fragment in (
        "else{standardResourceId=adapter->Allocate2DResourceId();",
        "standardResourceId=adapter->Allocate2DResourceId();",
        "allocation->ResourceId=nativeContext!=NULL?nativeResourceId:standardResourceId;",
        "allocation->BlobId=nativeResourceId;",
        "allocation->Resource2DState=VioGpu2DResourceNone;",
        "allocation->Resource2DResetGeneration=0;",
    ):
        if create_allocation.count(fragment) != 1:
            fail(f"every standard allocation must publish one disjoint local 2D identity: {fragment}")

    rollback = canonical_code(function_body("DestroyCreatedAllocations", WDDM_DDI_CODE))
    if rollback.count("allocation->Adapter->Release2DResourceId(allocation->ResourceId)") != 1:
        fail("CreateAllocation batch rollback must return every unpublished standard 2D ID")

    destroy_allocation = canonical_code(function_body("VioGpuWddmDestroyAllocation", WDDM_DDI_CODE))
    destroy_call = destroy_allocation.find("result=adapter->Destroy2DResource(allocation->ResourceId,")
    release_call = destroy_allocation.find("adapter->Release2DResourceId(allocation->ResourceId)")
    clear_id = destroy_allocation.find("allocation->ResourceId=0;", release_call)
    delete_allocation = destroy_allocation.find("deleteallocation;")
    if min(destroy_call, release_call, clear_id, delete_allocation) < 0 or not (
        destroy_call < release_call < clear_id < delete_allocation
    ):
        fail("DestroyAllocation must release Host 2D ownership and its local ID before deleting the allocation")

    reconcile = canonical_code(function_body("VioGpuAdapter::Reconcile2DResourceAfterReset", VIOGPU_CODE))
    for fragment in (
        "InterlockedCompareExchange64(&m_2DRetiredResetGeneration,0,0)",
        "if(*resourceResetGeneration<=retiredGeneration)",
        "*resourceState=VioGpu2DResourceNone;",
        "*resourceResetGeneration=0;",
        "*retired=TRUE;",
    ):
        if fragment not in reconcile:
            fail(f"2D Host ownership must retire only across a confirmed reset generation: {fragment}")

    native_reset_retired = canonical_code(function_body("VioGpuAdapter::IsNativeContextResetRetired", VIOGPU_CODE))
    for fragment in (
        "KeGetCurrentIrql()!=PASSIVE_LEVEL",
        "InterlockedCompareExchange64(&m_2DRetiredResetGeneration,0,0)",
        "retiredGeneration!=0&&resetGeneration<=retiredGeneration",
    ):
        if fragment not in native_reset_retired:
            fail(f"Native Context reset retirement must use the confirmed adapter generation: {fragment}")

    native_reset_retired_wrapper = canonical_code(
        function_body("VioGpuDod::IsNativeContextResetRetired", VIOGPU_CODE)
    )
    for fragment in (
        "ExAcquireRundownProtection(&m_HardwareOperations)",
        "VioGpuAdapter*adapter=m_pHWDevice",
        "adapter->IsNativeContextResetRetired(resetGeneration)",
        "ExReleaseRundownProtection(&m_HardwareOperations)",
    ):
        if fragment not in native_reset_retired_wrapper:
            fail(f"Native Context reset retirement wrapper must protect the adapter lifetime: {fragment}")

    publish = canonical_code(function_body("VioGpuAdapter::Publish2DResetRetirementLocked", VIOGPU_CODE))
    require_order(
        publish,
        (
            "InterlockedCompareExchange64(&m_NativeContextResetGeneration,0,0)",
            "InterlockedCompareExchange64(&m_2DRetiredResetGeneration,0,0)",
            "if(resetGeneration==0||resetGeneration<retiredGeneration)",
            "InterlockedExchange64(&m_2DRetiredResetGeneration,static_cast<LONG64>(resetGeneration));",
            "KeWaitForSingleObject(&m_2DScanoutMutex,Executive,KernelMode,FALSE,NULL)",
            "Reconcile2DScanoutAfterResetLocked();",
            "KeReleaseMutex(&m_2DScanoutMutex,FALSE);",
        ),
        "2D reset retirement must publish one monotonic confirmed generation before reconciling scanout under its mutex",
    )

    scanout_reconcile = canonical_code(
        function_body("VioGpuAdapter::Reconcile2DScanoutAfterResetLocked", VIOGPU_CODE)
    )
    for fragment in (
        "InterlockedCompareExchange64(&m_2DRetiredResetGeneration,0,0)",
        "m_2DScanoutResetGeneration!=0&&m_2DScanoutResetGeneration<=retiredGeneration",
        "m_2DScanoutResourceId=0;",
        "m_2DScanoutUnknown=FALSE;",
        "m_2DScanoutResetGeneration=0;",
    ):
        if scanout_reconcile.count(fragment) != 1:
            fail(f"scanout reset reconciliation must clear one retired Host identity: {fragment}")

    stop = canonical_code(function_body("VioGpuAdapter::StopNativeContextTransportLocked", VIOGPU_CODE))
    rundown = stop.find("CompleteNativeSubmitRundown();")
    reset = stop.find("virtio_device_reset_checked(&m_VioDev)", rundown)
    publish = stop.find("Publish2DResetRetirementLocked();", reset)
    retire = stop.find("RetireAllNativeContextOwnersLocked();", publish)
    final_barrier = stop.find("SynchronizeInterruptMessages();", retire)
    delete_queues = stop.find("virtio_delete_queues(&m_VioDev)", final_barrier)
    if min(rundown, reset, publish, retire, final_barrier, delete_queues) < 0 or not (
        rundown < reset < publish < retire < final_barrier < delete_queues
    ):
        fail("confirmed VirtIO reset must retire 2D and native owners before the final barrier and queue deletion")


def check_wddm_standard_paging() -> None:
    allocation_info = canonical_code(function_body("InitializeAllocationInfo", WDDM_DDI_CODE))
    for fragment in (
        "BOOLEANcpuVisible=!allocation->HostSurface&&(allocation->Flags&VIOGPU_WDDM_ALLOCATION_CPU_VISIBLE)!=0;",
        "allocationInfo->FlagsWddm2.CpuVisible=cpuVisible;",
        "allocationInfo->FlagsWddm2.Cached=cpuVisible;",
        "allocationInfo->FlagsWddm2.AccessedPhysically=TRUE;",
        "allocationInfo->PhysicalAdapterIndex=0;",
    ):
        if allocation_info.count(fragment) != 1:
            fail(f"ordinary VidMm allocation backing must retain its exact visibility contract: {fragment}")
    if "PermanentSysMem" in allocation_info:
        fail("CPU-visible Present sources must remain pageable into the aperture segment")

    query_segment = canonical_code(function_body("InitializeSegmentDescriptor", WDDM_DDI_CODE))
    for fragment in (
        "RtlZeroMemory(descriptor,sizeof(*descriptor));",
        "descriptor->Size=hostSurface?VIOGPU_WDDM_HOST_SURFACE_BUDGET:VIOGPU_WDDM_APERTURE_SIZE;",
        "descriptor->CommitLimit=descriptor->Size;",
        "descriptor->Flags.CpuVisible=!hostSurface;",
        "descriptor->Flags.Aperture=!hostSurface;",
        "descriptor->Flags.CacheCoherent=!hostSurface;",
    ):
        if query_segment.count(fragment) != 1:
            fail(f"VidMm must distinguish the CPU-visible aperture from host-local memory: {fragment}")

    placement = canonical_code(
        function_body_with_parameters(
            "ValidateNativePlacement",
            "VIOGPU_WDDM_ALLOCATION *allocation, LARGE_INTEGER segmentAddress, ULONGLONG *offset",
            WDDM_DDI_CODE,
        )
    )
    if "allocation->BackingSize==0" not in placement:
        fail("placement validation must reject zero-sized allocations before its end-address subtraction")

    validator = canonical_code(function_body("ValidatePagingDmaPacket", WDDM_DDI_CODE))
    for fragment in (
        "BOOLEANhasContext=packet->ContextId!=0;",
        "if(hasContext?packet->ResourceId<VIOGPU_NATIVE_RESOURCE_ID_START:packet->ResourceId>=VIOGPU_NATIVE_RESOURCE_ID_START)",
        "packet->ResourceId==0",
        "packet->ResourceId==MAXUINT",
    ):
        if validator.count(fragment) != 1:
            fail(f"paging packets must keep standard and native resource identity disjoint: {fragment}")
    if "(!pageIn&&!pageOut)||!hasContext" in validator:
        fail("paging packet validation must allow context-zero standard transfers")
    if "VioGpuWddmPagingFlagAllocationIdle)==0&&hasContext" in validator:
        fail("paging packet validation must allow context-zero standard fills")

    build = canonical_code(function_body("VioGpuWddmBuildPagingBuffer", WDDM_DDI_CODE))
    for fragment in (
        "pagingBuffer->Operation==DXGK_OPERATION_MAP_APERTURE_SEGMENT",
        "pagingBuffer->MapApertureSegment.SegmentId!=VIOGPU_WDDM_SEGMENT_ID",
        "(pagingBuffer->MapApertureSegment.Flags.Value&~1)!=0",
        "MapApertureAllocation(adapter,allocation,",
        "pagingBuffer->MapApertureSegment.pMdl",
        "pagingBuffer->MapApertureSegment.MdlOffset",
        "pagingBuffer->Operation==DXGK_OPERATION_UNMAP_APERTURE_SEGMENT",
        "NTSTATUSstatus=UnmapApertureAllocation(adapter,allocation,",
        "pagingBuffer->UnmapApertureSegment.DummyPage",
        "adapter->RequestHardwareResetAtAnyIrql();",
        "returnSTATUS_GRAPHICS_INSUFFICIENT_DMA_BUFFER;",
        "(pagingBuffer->Transfer.Flags.Value&~0x1C)!=0",
        "(pagingBuffer->DiscardContent.Flags.Value&~1)!=0",
        "BuildSoftwarePagingTransaction(adapter,",
    ):
        if fragment not in build:
            fail(f"aperture paging must use VidMm MDLs and the shared software transaction path: {fragment}")
    unmap_dispatch_start = build.find("if(pagingBuffer->Operation==DXGK_OPERATION_UNMAP_APERTURE_SEGMENT)")
    unmap_dispatch_end = build.find("if(pagingBuffer->pDmaBuffer==NULL", unmap_dispatch_start)
    if min(unmap_dispatch_start, unmap_dispatch_end) < 0 or \
       "STATUS_GRAPHICS_ALLOCATION_BUSY" in build[unmap_dispatch_start:unmap_dispatch_end]:
        fail("UNMAP_APERTURE must return only success or a retryable paging-buffer status")

    map_allocation = canonical_code(function_body("MapApertureAllocation", WDDM_DDI_CODE))
    # Every way of reaching stage 8 must say which way it was.  Stage 8 conflates
    # four conditions across two branches, and recording detail 0 for all of them
    # is why a Geekbench run's 353 stage-8 failures could only be attributed by
    # correlating a host log.  A third branch added later without packing its
    # detail would silently restore that, so the count of DEVICE_NOT_READY
    # verdicts and the count of packed details are pinned equal rather than
    # pinned individually.
    not_ready_verdicts = map_allocation.count(":STATUS_DEVICE_NOT_READY;")
    packed_details = map_allocation.count("hostDetail=VioGpuPackApertureHostDetail(")
    if not_ready_verdicts == 0 or packed_details != not_ready_verdicts:
        fail("every stage-8 host verdict must pack its own detail: "
             f"{not_ready_verdicts} DEVICE_NOT_READY verdicts against {packed_details} packed details")
    if "elseif(hostAttempted){detail=hostDetail;}" not in map_allocation:
        fail("the packed stage-8 detail must reach the aperture failure record")
    for aperture_name in ("MapApertureAllocation", "UnmapApertureAllocation"):
        aperture_body = canonical_code(function_body(aperture_name, WDDM_DDI_CODE))
        require_order(
            aperture_body,
            (
                "status=AcquireAllocationLifecycle(allocation);",
                "BOOLEANnativeAllocation=IsNativeAllocation(allocation);",
                "BOOLEANsnapshotAcquired=nativeAllocation&&AcquireAllocationNativeContextSnapshot(allocation,&snapshot);",
            ),
            f"{aperture_name} must serialize allocation teardown before taking a Native Context snapshot",
        )
    for fragment in (
        "ADDRESS_AND_SIZE_TO_SPAN_PAGES(MmGetMdlVirtualAddress(mdl),MmGetMdlByteCount(mdl))",
        "SIZE_TallocationPage=static_cast<SIZE_T>(mdlOffset);",
        "BOOLEANbaseResolved=offsetInPages>=allocationPage;",
        "SIZE_TbasePage=baseResolved?offsetInPages-allocationPage:0;",
        "allocationPageCount<=aperturePageCount-basePage",
        "allocation->ApertureBaseValid?allocation->ApertureBasePage==basePage",
        "BOOLEANhostPlacementConsistent=",
        "allocation->HostState==VioGpuWddmAllocationHostNone&&!allocation->PlacementValid",
        "allocation->HostState==VioGpuWddmAllocationHostLive&&allocation->PlacementValid",
        "PFN_NUMBERpfn=mdlPfns[static_cast<SIZE_T>(mdlOffset)+page];",
        "currentState==VioGpuWddmAperturePageMapped",
        "currentState!=VioGpuWddmAperturePageMapped",
        "allocation->AperturePfns[allocationPageIndex]=mdlPfns[static_cast<SIZE_T>(mdlOffset)+page];",
        "allocation->ApertureMappedPages[allocationPageIndex]=VioGpuWddmAperturePageMapped;",
        "allocation->ApertureMappedPageCount+=pagesBecomingMapped;",
        "allocation->ApertureMappedPageCount!=allocation->AperturePageCount",
        "AllocateApertureBackingEntries(allocation,&entries,&entryCount)",
        "EnsureApertureCpuMapping(allocation)",
        "nativeIdentity.Adapter->CreateNativeGuestAllocation(",
        "adapter->Create2DResourceBacking(",
    ):
        if fragment not in map_allocation:
            fail(f"aperture map must attach ordinary VidMm page backing: {fragment}")
    if "if(nativeAllocation&&!snapshotAcquired)" not in map_allocation or "resetRetired" in map_allocation:
        fail("aperture map must remain fail-closed when a Native Context snapshot is unavailable")
    if "RtlMoveMemory(allocation->AperturePfns" in map_allocation or "rebasePages" in map_allocation:
        fail("aperture page identity must derive from MdlOffset, not mutate with partial-map call order")
    sg = canonical_code(function_body("BuildPfnEntries", WDDM_DDI_CODE))
    for fragment in (
        "static_cast<ULONGLONG>(pfn)>(MAXULONGLONG>>PAGE_SHIFT)",
        "ULONGLONGphysicalAddress=static_cast<ULONGLONG>(pfn)<<PAGE_SHIFT;",
        "physicalAddress>MAXULONGLONG-(PAGE_SIZE-1)",
        "previous->addr+previous->length==physicalAddress",
        "entries[*entryCount].addr=physicalAddress;",
        "entries[*entryCount].length=PAGE_SIZE;",
        "entries[*entryCount].padding=0;",
    ):
        if fragment not in sg:
            fail(f"VidMm PFN backing must become bounded VirtIO SG entries: {fragment}")

    page_state = canonical_code(
        function_body_with_parameters(
            "ValidateAperturePageState",
            "_In_ const VIOGPU_WDDM_ALLOCATION *allocation, _In_ BOOLEAN requireComplete",
            WDDM_DDI_CODE,
        )
    )
    for fragment in (
        "allocation->AperturePfns==NULL||allocation->ApertureMappedPages==NULL",
        "allocation->ApertureMappedPageCount>allocation->AperturePageCount",
        "pageState>VioGpuWddmAperturePageDummy",
        "static_cast<ULONGLONG>(pfn)>(MAXULONGLONG>>PAGE_SHIFT)",
        "observedMappedPages!=allocation->ApertureMappedPageCount",
        "!requireComplete||observedMappedPages==allocation->AperturePageCount",
    ):
        if fragment not in page_state:
            fail(f"aperture page-state validation must reject inconsistent PFN metadata: {fragment}")
    if canonical_code(WDDM_DDI_CODE).count("ValidateAperturePageState(allocation,TRUE)") != 2 or \
       canonical_code(WDDM_DDI_CODE).count("ValidateAperturePageState(allocation,FALSE)") != 1:
        fail("full backing consumers and partial unmap must use the shared aperture page-state validator")

    allocate_sg = canonical_code(function_body("AllocateApertureBackingEntries", WDDM_DDI_CODE))
    for fragment in (
        "allocation->ApertureMappedPageCount!=allocation->AperturePageCount",
        "allocation->ApertureMappedPages[page]!=VioGpuWddmAperturePageMapped",
        "VIOGPU_MAX_BACKING_ENTRIES",
        "BuildPfnEntries(allocation->AperturePfns,allocation->AperturePageCount,newEntries,entryCapacity,entryCount)",
        "ExFreePoolWithTag(newEntries,);",
    ):
        if fragment not in allocate_sg:
            fail(f"allocation SG ownership must remain bounded and complete: {fragment}")

    cpu_mapping = canonical_code(function_body("EnsureApertureCpuMapping", WDDM_DDI_CODE))
    for fragment in (
        "IoAllocateMdl(NULL,static_cast<ULONG>(allocation->BackingSize),FALSE,FALSE,NULL)",
        "RtlCopyMemory(MmGetMdlPfnArray(mdl),allocation->AperturePfns,",
        "mdl->MdlFlags|=MDL_PAGES_LOCKED;",
        "MmMapLockedPagesSpecifyCache(mdl,KernelMode,MmCached,NULL,FALSE,NormalPagePriority|MdlMappingNoExecute)",
        "allocation->ApertureMdl=mdl;",
        "allocation->ApertureAddress=address;",
    ):
        if fragment not in cpu_mapping:
            fail(f"CPU aperture access must use one driver-owned PFN MDL mapping: {fragment}")

    release_cpu = canonical_code(function_body("ReleaseApertureCpuMapping", WDDM_DDI_CODE))
    require_order(
        release_cpu,
        (
            "MmUnmapLockedPages(allocation->ApertureAddress,allocation->ApertureMdl);",
            "allocation->ApertureMdl->MdlFlags&=~MDL_PAGES_LOCKED;",
            "IoFreeMdl(allocation->ApertureMdl);",
        ),
        "driver-owned CPU aperture mapping must unmap before freeing its synthetic MDL",
    )

    unmap_allocation = canonical_code(function_body("UnmapApertureAllocation", WDDM_DDI_CODE))
    for fragment in (
        "dummyPage.QuadPart<0",
        "numberOfPages>(VIOGPU_WDDM_APERTURE_SIZE>>PAGE_SHIFT)-offsetInPages",
        "nativeIdentity.Adapter->DestroyNativeGuestAllocation(",
        "adapter->Destroy2DResource(",
        "adapter->Detach2DScanoutResource(allocation->ResourceId,&detached)",
        "nativeAllocation&&allocation->HostState!=VioGpuWddmAllocationHostNone&&!snapshotAcquired",
        "BOOLEANresetRetired=nativeAllocation&&AllocationResetRetired(allocation);",
        "BOOLEANcontextRetired=nativeAllocation&&!snapshotAcquired;",
        "BOOLEANreleased=FALSE;",
        "if(allocation->HostState==VioGpuWddmAllocationHostNone){released=TRUE;}",
        "elseif(resetRetired||contextRetired){ClearAllocationHostBinding(allocation);released=TRUE;}",
        "if(allocation->Resource2DState==VioGpu2DResourceNone){released=TRUE;}",
        "ReleaseApertureCpuMapping(allocation);",
        "static_cast<ULONGLONG>(dummyPage.QuadPart)>>PAGE_SHIFT",
        "allocation->ApertureMappedPages[allocationPageIndex]=VioGpuWddmAperturePageDummy;",
        "allocation->ApertureMappedPageCount-=mappedPagesToRemove;",
        "allocation->AperturePfns[allocationPageIndex]=dummyPfn;",
        "allocation->ApertureMappedPageCount==0",
        "allocation->ApertureBaseValid=FALSE;",
    ):
        if fragment not in unmap_allocation:
            fail(f"partial aperture unmap must retire host ownership and install DummyPage state: {fragment}")
    require_order(
        unmap_allocation,
        (
            "BOOLEANsnapshotAcquired=nativeAllocation&&AcquireAllocationNativeContextSnapshot(allocation,&snapshot);",
            "BOOLEANresetRetired=nativeAllocation&&AllocationResetRetired(allocation);",
            "BOOLEANcontextRetired=nativeAllocation&&!snapshotAcquired;",
        ),
        "aperture unmap must classify a dead registration as retired before releasing ownership",
    )
    for aperture_name, aperture_body, host_call in (
        ("map", map_allocation, "nativeIdentity.Adapter->CreateNativeGuestAllocation(&nativeIdentity,"),
        ("unmap", unmap_allocation, "nativeIdentity.Adapter->DestroyNativeGuestAllocation(&nativeIdentity,"),
    ):
        operation = aperture_body.find("BOOLEANnativeOperation=adapter->AcquireNativeSubmissionOperation();")
        identity = aperture_body.find("VIOGPU_NATIVE_CONTEXT_SNAPSHOTnativeIdentity=snapshot;", operation)
        release_snapshot = aperture_body.find("VioGpuAdapter::ReleaseNativeContextSnapshot(&snapshot);", identity)
        clear_snapshot = aperture_body.find("snapshotAcquired=FALSE;", release_snapshot)
        host = aperture_body.find(host_call, clear_snapshot)
        release_operation = aperture_body.find("adapter->ReleaseNativeSubmissionOperation();", host)
        handoff = (operation, identity, release_snapshot, clear_snapshot, host, release_operation)
        if min(handoff) < 0 or list(handoff) != sorted(handoff):
            fail(f"aperture {aperture_name} must hand lifecycle ownership to submit rundown before its Host request")
    for aperture_name, aperture_body in (
        ("map", map_allocation),
        ("unmap", unmap_allocation),
    ):
        if aperture_body.count("AcquireNativeSubmissionOperation()") != 1 or aperture_body.count(
            "ReleaseNativeSubmissionOperation();"
        ) != 1:
            fail(f"aperture {aperture_name} must balance exactly one Host-operation rundown handoff")
    # VidMm's UNMAP_APERTURE_SEGMENT is a notification, not a request: the pages
    # are already gone from the allocation.  Refusing one only returns an
    # illegal status from DxgkDdiBuildPagingBuffer, which bugchecks 0x10E.
    if "returnSTATUS_GRAPHICS_ALLOCATION_BUSY;" in unmap_allocation[
        unmap_allocation.find("BOOLEANcontextRetired") : unmap_allocation.find("BOOLEANreleased=FALSE;")
    ]:
        fail("aperture unmap must not reject a dead registration: VidMm cannot accept a refusal here")

    allocation_retirement = canonical_code(
        function_body_with_parameters(
            "AllocationResetRetired",
            "VIOGPU_WDDM_ALLOCATION *allocation",
            WDDM_DDI_CODE,
        )
    )
    for fragment in (
        "VioGpuAdapter::IsNativeContextAllocationBindingRetired(allocation->NativeContext)",
        "allocation->Adapter->IsNativeContextResetRetired(allocation->ContextResetGeneration)",
    ):
        if fragment not in allocation_retirement:
            fail(f"Native allocation reset retirement must require confirmed generation proof: {fragment}")
    host_release = min(
        unmap_allocation.find("nativeIdentity.Adapter->DestroyNativeGuestAllocation("),
        unmap_allocation.find("adapter->Destroy2DResource("),
    )
    release_mapping = unmap_allocation.find("ReleaseApertureCpuMapping(allocation);", host_release)
    replace_pfn = unmap_allocation.find("allocation->AperturePfns[allocationPageIndex]=dummyPfn;", release_mapping)
    if min(host_release, release_mapping, replace_pfn) < 0 or not host_release < release_mapping < replace_pfn:
        fail("aperture unmap must retire host ownership before changing retained PFNs")
    if "BOOLEANreleased=NT_SUCCESS(status);" in unmap_allocation:
        fail("aperture unmap must not publish DummyPage state after a failed Host retirement")

    destroy_allocation = canonical_code(function_body("VioGpuWddmDestroyAllocation", WDDM_DDI_CODE))
    destroy_required = destroy_allocation.find("BOOLEANhostReleaseRequired=snapshotAcquired&&")
    destroy_operation = destroy_allocation.find("nativeOperation=adapter->AcquireNativeSubmissionOperation();",
                                                destroy_required)
    destroy_identity = destroy_allocation.find("nativeIdentity=snapshot;", destroy_operation)
    destroy_release_snapshot = destroy_allocation.find("VioGpuAdapter::ReleaseNativeContextSnapshot(&snapshot);",
                                                       destroy_identity)
    destroy_clear_snapshot = destroy_allocation.find("snapshotAcquired=FALSE;", destroy_release_snapshot)
    destroy_handoff = (
        destroy_required,
        destroy_operation,
        destroy_identity,
        destroy_release_snapshot,
        destroy_clear_snapshot,
    )
    destroy_host = destroy_allocation.find("status=ReleaseAllocationHostOwnership(allocation,",
                                           destroy_clear_snapshot)
    destroy_placement = destroy_allocation.find("ClearNativePlacement(allocation);", destroy_host)
    destroy_mapping = destroy_allocation.find("ReleaseApertureMapping(allocation);", destroy_placement)
    destroy_release_operation = destroy_allocation.find("adapter->ReleaseNativeSubmissionOperation();", destroy_host)
    if min(*destroy_handoff, destroy_host, destroy_release_operation, destroy_placement, destroy_mapping) < 0 or not (
        list(destroy_handoff) == sorted(destroy_handoff)
        and destroy_handoff[-1] < destroy_host < destroy_release_operation < destroy_placement < destroy_mapping
    ):
        fail("native allocation destroy must hand off lifecycle ownership before Host release and retained-state cleanup")

    software = canonical_code(function_body("BuildSoftwarePagingTransaction", WDDM_DDI_CODE))
    for fragment in (
        "ResolveTransferMdlAddress(transferMdl,mdlOffset,transferSize,&systemAddress);",
        "CopyAperturePlacement(allocation,",
        "FillAperturePlacement(allocation,transferSize,fillPattern);",
        "packet->ContextId=nativeAllocation?allocation->ContextId:0;",
        "transaction->ContextId=packet->ContextId;",
        "transaction->TransferDataComplete=transferDataComplete;",
        "AcquireAllocationSubmissionReference(allocation,adapter);",
        "InterlockedExchange(&transaction->ReferenceHeld,1);",
        "InterlockedExchange(&transaction->State,VioGpuWddmPagingTransactionBuilt);",
    ):
        if fragment not in software:
            fail(f"software paging must retain exact MDL transfer ownership: {fragment}")
    for fragment in (
        "BOOLEANnativeAhb=FALSE;",
        "nativeAhb=IsNativeAhbPrimaryAllocation(allocation);",
        "BOOLEANtransferDataComplete=!hostSurface&&(!transfer||nativeAhb);",
        "if(status==STATUS_SUCCESS&&transfer&&nativeAhb)",
        "elseif(status==STATUS_SUCCESS&&transfer)",
    ):
        if fragment not in software:
            fail(f"legacy mapped AHB paging must keep its existing transfer gate: {fragment}")
    host_paging = canonical_code(function_body("ExecuteHostSurfacePaging", WDDM_DDI_CODE))
    for fragment in ("adapter->PageNativeAhb(", "VIRTIO_GPU_NATIVE_AHB_PAGE_READ",
                     "VIRTIO_GPU_NATIVE_AHB_PAGE_WRITE", "VIRTIO_GPU_NATIVE_AHB_PAGE_FILL",
                     "share->Access.Poisoned=TRUE;", "transaction->TransferDataComplete=TRUE;",
                     "share->SurfaceResident=pageIn;", "share->Access.Writer=TRUE;",
                     "share->Access.Writer=FALSE;", "adapter->QueueNativeAhbOperation("):
        if fragment not in host_paging:
            fail(f"host-local paging must preserve contents and ownership: {fragment}")
    if "transaction->TransferAddress=hostTransferAddress;" not in software or \
       "ResolveTransferMdlAddress(transferMdl,mdlOffset,transferSize,&hostTransferAddress);" not in software:
        fail("host-local paging must retain the VidMm MDL range until its scheduled fence")
    require_order(
        software,
        (
            "AcquireAllocationSubmissionReference(allocation,adapter);",
            "InterlockedExchange(&transaction->ReferenceHeld,1);",
            "InterlockedExchange(&transaction->State,VioGpuWddmPagingTransactionBuilt);",
        ),
        "a paging record must acquire its allocation owner before publishing Built",
    )


def check_wddm_standard_primary_scanout() -> None:
    queue_source = QUEUE_SOURCE_PATH.read_text(encoding="utf-8")
    queue = canonical_code(QUEUE_CODE)
    set_scanout_start = queue_source.find("VIOGPU_HOST_CONTEXT_RESULT CtrlQueue::SetScanoutSynchronous")
    if set_scanout_start < 0:
        fail("standard primary scanout must expose one synchronous control transaction")
    previous_page_end = queue_source.rfind("PAGED_CODE_SEG_END", 0, set_scanout_start)
    previous_page_begin = queue_source.rfind("PAGED_CODE_SEG_BEGIN", 0, set_scanout_start)
    next_page_begin = queue_source.find("PAGED_CODE_SEG_BEGIN", set_scanout_start)
    if previous_page_end < previous_page_begin or next_page_begin < set_scanout_start:
        fail("SetScanoutSynchronous must stay in the nonpaged code segment")
    nonpaged_bodies = {
        "SubmitSynchronousLocked(three arguments)": function_body_with_parameters(
            "CtrlQueue::SubmitSynchronousLocked",
            "PGPU_VBUFFER buf, _Out_ PBOOLEAN release_buffer, _Out_ PBOOLEAN submitted",
            QUEUE_CODE,
        ),
        "SubmitSynchronousNoDataLocked": function_body("CtrlQueue::SubmitSynchronousNoDataLocked", QUEUE_CODE),
        "SetScanoutSynchronous": function_body("CtrlQueue::SetScanoutSynchronous", QUEUE_CODE),
    }
    for method_name, body in nonpaged_bodies.items():
        if "PAGED_CODE();" in body:
            fail(f"nonpaged source-address path must not call a pageable queue method: {method_name}")
    set_queue = canonical_code(function_body("CtrlQueue::SetScanoutSynchronous", QUEUE_CODE))
    if set_queue.count("SubmitSynchronousNoDataLocked(vbuf)") != 1:
        fail("nonpaged scanout must retain exact synchronous response classification")

    adapter_header = canonical_code(VIOGPU_HEADER_CODE)
    for fragment in (
        "KMUTEXm_2DScanoutMutex;",
        "BOOLEANm_2DResourceIdsInitialized;",
        "UINTm_2DScanoutResourceId;",
        "BOOLEANm_2DScanoutUnknown;",
        "ULONGLONGm_2DScanoutResetGeneration;",
        "volatileLONG64m_2DRetiredResetGeneration;",
    ):
        if adapter_header.count(fragment) != 1:
            fail(f"adapter must retain one serialized 2D scanout owner: {fragment}")

    set_host = canonical_code(function_body("VioGpuAdapter::Set2DScanout", VIOGPU_CODE))
    for fragment in (
        "KeGetCurrentIrql()!=PASSIVE_LEVEL",
        "WaitScanoutLifecycle()",
        "Reconcile2DScanoutAfterResetLocked();",
        "*previousResourceId=m_2DScanoutResourceId;",
        "if(m_2DScanoutUnknown)",
        "m_CtrlQueue.SetScanoutSynchronous(scanoutId,resourceId,width,height,0,0)",
        "if(result==VioGpuHostContextConfirmed)",
        "m_2DScanoutResourceId=resourceId;",
        "m_2DScanoutResetGeneration=resourceId==0?0:operationGeneration;",
        "elseif(result==VioGpuHostContextUnknown)",
        "m_2DScanoutUnknown=TRUE;",
        "m_2DScanoutResetGeneration=operationGeneration;",
        "FailNativeContextAtAnyIrql(",
        "KeReleaseMutex(&m_2DScanoutMutex,FALSE);",
    ):
        if fragment not in set_host:
            fail(f"2D scanout switch must retain confirmed-only serialized ownership: {fragment}")
    if "m_2DScanoutResourceId=resourceId;" in set_host.split("if(result==VioGpuHostContextConfirmed)", 1)[0]:
        fail("2D scanout ownership must not publish before Host confirmation")

    detach_host = canonical_code(function_body("VioGpuAdapter::Detach2DScanoutResource", VIOGPU_CODE))
    for fragment in (
        "WaitScanoutLifecycle()",
        "Reconcile2DScanoutAfterResetLocked();",
        "if(m_2DScanoutResourceId!=resourceId)",
        "m_CtrlQueue.SetScanoutSynchronous(0,0,0,0,0,0)",
        "if(result==VioGpuHostContextConfirmed)",
        "m_2DScanoutResourceId=0;",
        "m_2DScanoutResetGeneration=0;",
        "*detached=TRUE;",
        "elseif(result==VioGpuHostContextUnknown)",
        "m_2DScanoutUnknown=TRUE;",
        "FailNativeContextAtAnyIrql(",
        "KeReleaseMutex(&m_2DScanoutMutex,FALSE);",
    ):
        if fragment not in detach_host:
            fail(f"primary retirement must atomically detach only its own scanout: {fragment}")
    detach_decision = detach_host.find("if(m_2DScanoutResourceId!=resourceId)")
    detach_command = detach_host.find("m_CtrlQueue.SetScanoutSynchronous(0,0,0,0,0,0)")
    if min(detach_decision, detach_command) < 0 or detach_decision > detach_command:
        fail("primary retirement must identify the current owner before disabling the scanout")

    detach_dod = canonical_code(function_body("VioGpuDod::Detach2DScanoutResource", VIOGPU_CODE))
    for fragment in (
        "*detached=FALSE;",
        "AcquireNativeSubmissionOperation()",
        "adapter->Detach2DScanoutResource(resourceId,detached)",
        "ReleaseNativeSubmissionOperation();",
    ):
        if fragment not in detach_dod:
            fail(f"primary detach must retain the outer transport rundown: {fragment}")

    visibility = canonical_code(function_body("VioGpuDod::SetVidPnSourceVisibility", VIOGPU_CODE))
    visibility_publish = visibility.find("m_CurrentMode.Flags.SourceNotVisible=!(pSetVidPnSourceVisibility->Visible);")
    if visibility_publish < 0 or "#if!defined(VIOGPU_NATIVE_CONTEXT)" not in visibility:
        fail("Native Context visibility changes must preserve the programmed primary scanout")
    if "Set2DScanout(" in visibility or "Detach2DScanoutResource(" in visibility:
        fail("visibility changes must not retire the primary scanout programmed by SetVidPnSourceAddress")

    query_host = canonical_code(function_body("VioGpuAdapter::Query2DScanoutResource", VIOGPU_CODE))
    for fragment in (
        "Reconcile2DScanoutAfterResetLocked();",
        "BOOLEANvalid=!m_2DScanoutUnknown;",
        "*active=m_2DScanoutResourceId==resourceId;",
        "KeReleaseMutex(&m_2DScanoutMutex,FALSE);",
    ):
        if query_host.count(fragment) != 1:
            fail(f"2D scanout ownership query must fail closed: {fragment}")

    set_ddi = canonical_code(function_body("VioGpuWddmSetVidPnSourceAddress", WDDM_DDI_CODE))
    bind_primary = canonical_code(function_body("BindStandardPrimaryScanout", WDDM_DDI_CODE))
    for fragment in (
        "KeGetCurrentIrql()!=PASSIVE_LEVEL",
        "setVidPnSourceAddress->VidPnSourceId!=0",
        "setVidPnSourceAddress->ContextCount!=0",
        "setVidPnSourceAddress->Flags.Value!=1",
        "setVidPnSourceAddress->PrimarySegment!=AllocationSegmentId("
        "reinterpret_cast<constVIOGPU_WDDM_ALLOCATION*>(setVidPnSourceAddress->hAllocation))",
        "result==VioGpuHostContextConfirmed?STATUS_SUCCESS:STATUS_DEVICE_NOT_READY",
    ):
        if fragment not in set_ddi:
            fail(f"SetVidPnSourceAddress must retain the exact mode-change primary contract: {fragment}")
    for fragment in (
        "IsStandardPrimaryAllocation(allocation)",
        "EnsureStandard2DAllocationBacking(allocation)",
        "!VioGpuResourceBackingAttached(allocation->Resource2DState)",
        "!allocation->PlacementValid",
        "static_cast<ULONGLONG>(primaryAddress)!=allocation->PlacementOffset",
        "status=result==VioGpuHostContextConfirmed?STATUS_SUCCESS:STATUS_DEVICE_NOT_READY;",
    ):
        if fragment not in bind_primary:
            fail(f"the shared primary bind must retain the exact standard primary contract: {fragment}")
    if "adapter->Set2DScanout(0,allocation->ResourceId,allocation->Width,allocation->Height,&previousResourceId," not in bind_primary or \
       "guestBlob||nativeAhb" not in bind_primary or "?&guestLayout:NULL" not in bind_primary:
        fail("the shared primary bind must select SET_SCANOUT_BLOB for guest-blob and Native AHB primaries")
    # The shared bind (mode change and MMIO flip worker) scans out a ten-bit
    # primary only while Advanced Color is usable, and only after tagging the
    # Host resource with the negotiated color. dxgkrnl never calls MPO3 without
    # overlay caps, so this is the compositor's only high-precision path.
    # STATUS_NOT_SUPPORTED is not a legal status for these DDIs.
    hdr_legacy_guard = (
        "constBOOLEANhighPrecision=allocation->Format==D3DDDIFMT_A2B10G10R10||"
        "allocation->Format==D3DDDIFMT_A2R10G10B10;"
        "if(highPrecision&&!adapter->IsNativeHdrModeAvailable()){returnSTATUS_INVALID_PARAMETER;}"
    )
    if bind_primary.count(hdr_legacy_guard) != 1:
        fail("a ten-bit primary must be refused with a legal status unless Advanced Color is usable")
    if "STATUS_NOT_SUPPORTED" in bind_primary:
        fail("the shared primary bind must not return STATUS_NOT_SUPPORTED")
    tag_order = [bind_primary.find(fragment) for fragment in (
        "constBOOLEANcolorTagged=!highPrecision||TagHighPrecisionPrimaryColor(adapter,allocation);",
        "if(!colorTagged){KeReleaseMutex(&allocation->LifecycleMutex,FALSE);returnSTATUS_INVALID_PARAMETER;}",
        "adapter->Set2DScanout(0,allocation->ResourceId,",
    )]
    if min(tag_order) < 0 or tag_order != sorted(tag_order):
        fail("a ten-bit primary must be tagged with its Host color before the scanout binds it")
    tagger = canonical_code(function_body("TagHighPrecisionPrimaryColor", WDDM_DDI_CODE))
    for fragment in (
        "adapter->MatchesNativeHdrMode(allocation->Width,allocation->Height)",
        "caps.usable_hdr_types&VIOGPU_DISPLAY_COLOR_PQ",
        "allocation->ColorTaggedGeneration==caps.generation",
        # The tag states the allocation's own storage, so it is derived from the
        # format rather than hard-coded; an untaggable format must refuse.
        "VioGpuSourceColorTag(allocation->Format,&wireFormat,&wireEncoding)",
        "color.format=wireFormat;",
        "color.encoding=wireEncoding;",
        "color.generation=caps.generation;",
        "allocation->ColorTaggedGeneration=caps.generation;",
    ):
        if fragment not in tagger:
            fail(f"the high-precision color tag must stay bound to the negotiated mode: {fragment}")
    if "ColorStateOperation" in tagger:
        fail("the color tag runs inside the caller's color state operation; the slot is not recursive")
    apply_flip = canonical_code(function_body("VioGpuWddmApplyPendingFlip", WDDM_DDI_CODE))
    flip_order = [apply_flip.find(fragment) for fragment in (
        "VioGpuDod::ColorStateOperationcolorOperation(adapter);",
        "adapter->AcquireFlipApply();",
    )]
    if min(flip_order) < 0 or flip_order != sorted(flip_order):
        fail("the flip worker must take the color slot before the flip-apply mutex")
    if "STATUS_NOT_SUPPORTED" in set_ddi or "STATUS_NOT_SUPPORTED" in bind_primary.replace(hdr_legacy_guard, ""):
        fail("SetVidPnSourceAddress must no longer reject the completed standard primary mode-change path")

    destroy_allocation = canonical_code(function_body("VioGpuWddmDestroyAllocation", WDDM_DDI_CODE))
    unmap_allocation = canonical_code(function_body("UnmapApertureAllocation", WDDM_DDI_CODE))
    if destroy_allocation.count("Detach2DScanoutResource(allocation->ResourceId,&detached)") != 1:
        fail("DestroyAllocation must detach its exact scanout before unref")
    if unmap_allocation.count("Detach2DScanoutResource(allocation->ResourceId,&detached)") < 1:
        fail("standard primary aperture unmap must detach its exact scanout before unref")
    if "Query2DScanoutResource(allocation->ResourceId" in destroy_allocation or \
       "Query2DScanoutResource(allocation->ResourceId" in unmap_allocation:
        fail("primary retirement must not use a racy query-then-disable scanout sequence")

    query_caps = canonical_code(function_body("VioGpuDod::QueryAdapterInfo", VIOGPU_CODE))
    wddm_query_caps = canonical_code(function_body("VioGpuWddmQueryAdapterInfo", WDDM_DDI_CODE))
    # The Native Context caps moved into their own helper, so the prohibition has
    # to name that helper too; checking only the two DDI bodies let the flip
    # capability reappear behind the refactor.
    native_caps = canonical_code(function_body("VioGpuQueryNativeDriverCaps", VIOGPU_CODE))
    if "RtlZeroMemory(pDriverCaps,pQueryAdapterInfo->OutputDataSize);" not in query_caps or \
       "FlipOnVSyncMmIo" in query_caps or "FlipOnVSyncMmIo" in wddm_query_caps:
        fail("only the Native Context DriverCaps helper may advertise MMIO flip capability")
    check_mmio_flip_contract(native_caps)
    check_wddm2_start_queries()


def check_wddm2_start_queries() -> None:
    """WDDM 2.0 AddAdapter rejects STATUS_NOT_SUPPORTED for its start queries."""

    query = canonical_code(function_body("VioGpuWddmQueryAdapterInfo", WDDM_DDI_CODE))
    for query_type, handler in (
        ("DXGKQAITYPE_PHYSICALADAPTERCAPS", "QueryPhysicalAdapterCaps(adapter,pQueryAdapterInfo)"),
        ("DXGKQAITYPE_64BITONLYCAPS", "Query64BitOnlyCaps(pQueryAdapterInfo)"),
        ("DXGKQAITYPE_QUERYSEGMENT4", "QuerySegment4(adapter,pQueryAdapterInfo)"),
        ("DXGKQAITYPE_HISTORYBUFFERPRECISION", "QueryHistoryBufferPrecision(pQueryAdapterInfo)"),
        ("DXGKQAITYPE_DISPLAY_DRIVERCAPS_EXTENSION", "QueryDisplayDriverCapsExtension(pQueryAdapterInfo)"),
    ):
        dispatch = f"pQueryAdapterInfo->Type=={query_type}){{status={handler};}}"
        if query.count(dispatch) != 1:
            fail(f"WDDM 2.0 start query must be answered by its handler: {query_type}")
    for handler in ("QueryHistoryBufferPrecision", "QueryDisplayDriverCapsExtension"):
        if "STATUS_NOT_SUPPORTED" in canonical_code(function_body(handler, WDDM_DDI_CODE)):
            fail(f"{handler} must not return a status WDDM 2.0 start rejects")

def check_mmio_flip_contract(native_caps: str) -> None:
    """FlipOnVSyncMmIo: validate and queue at DIRQL, complete only after Host bind."""

    if "if(!renderOnly){driverCaps->FlipCaps.FlipOnVSyncMmIo=1;" not in native_caps:
        fail("a WDDM 2.0 display adapter must advertise FlipOnVSyncMmIo")

    set_ddi = canonical_code(function_body("VioGpuWddmSetVidPnSourceAddress", WDDM_DDI_CODE))
    dispatch = set_ddi.find("returnQueueMmioFlip(adapter,setVidPnSourceAddress);")
    passive_gate = set_ddi.find("KeGetCurrentIrql()!=PASSIVE_LEVEL")
    if "VioGpuClassifySourceAddress(setVidPnSourceAddress->Flags.Value,setVidPnSourceAddress->ContextCount)==VioGpuSourceAddressFlip" not in set_ddi or \
       dispatch < 0 or passive_gate < 0 or dispatch > passive_gate:
        fail("MMIO flips must be dispatched before the PASSIVE_LEVEL mode-change gate")
    for fragment in ("adapter->AcquireFlipApply();", "(VOID)adapter->TakePendingFlip();", "adapter->ReleaseFlipApply();"):
        if set_ddi.count(fragment) != 1:
            fail(f"a mode change must supersede an unbound flip under the flip-apply mutex: {fragment}")

    queue = canonical_code(function_body("QueueMmioFlip", WDDM_DDI_CODE))
    qualified = re.findall(r"^BOOLEAN IsQualifiedScanoutPrimaryAllocation\([^)]*\)\s*\{([^{}]*)\}",
                           WDDM_DDI_CODE, re.MULTILINE)
    if len(qualified) != 1 or canonical_code(qualified[0]) != "returnIsScanoutPrimaryAllocation(allocation)&&(allocation->Flags&VIOGPU_WDDM_ALLOCATION_PRIMARY)!=0;":
        fail("scanout admission requires PRIMARY independently of native backing permission")
    scanout_primary = re.findall(
        r"\bBOOLEAN\s+IsScanoutPrimaryAllocation\s*\([^)]*\)\s*\{([^{}]*)\}", WDDM_DDI_CODE
    )
    if len(scanout_primary) != 1 or canonical_code(scanout_primary[0]) != (
            "returnIsStandardPrimaryAllocation(allocation)||(allocation!=NULL&&allocation->HostSurface);"):
        fail("backing classification must preserve nonprimary HostSurface residency and teardown")
    if "target.ScanoutPrimary=target.OwnedByAdapter&&IsQualifiedScanoutPrimaryAllocation(allocation);" not in queue:
        fail("the DIRQL flip half must require owned PRIMARY scanout allocations")
    for fragment in (
        "VioGpuValidateFlipTarget(target)",
        "adapter->PublishPendingFlip(setVidPnSourceAddress->hAllocation);",
    ):
        if queue.count(fragment) != 1:
            fail(f"the DIRQL flip half must validate and publish exactly once: {fragment}")
    if "SetCrtcVsyncPrimaryAddress" in queue:
        fail("a DIRQL flip must not complete before Host acceptance")
    if queue.find("VioGpuValidateFlipTarget(target)") > queue.find("adapter->PublishPendingFlip("):
        fail("the DIRQL flip half must validate before publishing")
    kick = "if(allocation!=NULL&&allocation->HostSurface){adapter->KickPendingFlip();}"
    if queue.count(kick) != 1 or queue.find(kick) < queue.find("adapter->PublishPendingFlip("):
        fail("a published HostSurface flip must wake the display worker, not wait for the next guest vsync")
    for forbidden in ("KeWaitForSingleObject", "KeAcquireSpinLock", "AcquireAllocationLifecycle", "Set2DScanout",
                      "Flush2DResource", "AcquireFlipApply", "IsOwnedAllocation", "ExAcquireRundownProtection"):
        if forbidden in queue:
            fail(f"the DIRQL flip half must not wait, lock or reach the virtqueue: {forbidden}")
    header = MMIO_FLIP_HEADER.read_text()
    if "KeAcquire" in header or "KeWait" in header:
        fail("the MMIO flip policy header must stay lock-free")

    apply_flip = canonical_code(function_body("VioGpuWddmApplyPendingFlip", WDDM_DDI_CODE))
    order = [apply_flip.find(fragment) for fragment in (
        "KeGetCurrentIrql()!=PASSIVE_LEVEL",
        "adapter->AcquireFlipApply();",
        "adapter->TakePendingFlip()",
        "BindStandardPrimaryScanout(adapter,allocation,static_cast<LONGLONG>(address),FALSE)",
        "adapter->ReleaseFlipApply();",
    )]
    if any(position < 0 for position in order) or order != sorted(order):
        fail("the flip worker must take and bind the mailbox under the flip-apply mutex at PASSIVE_LEVEL")
    bind_position = apply_flip.find("BindStandardPrimaryScanout(adapter,allocation,static_cast<LONGLONG>(address),FALSE)")
    reset_position = apply_flip.find("adapter->IsHardwareResetRequested()||adapter->QueryNativeFenceEpoch()!=epoch")
    publish_position = apply_flip.find("adapter->SetCrtcVsyncPrimaryAddress(address);")
    release_position = apply_flip.find("adapter->ReleaseFlipApply();")
    if min(bind_position, reset_position, publish_position, release_position) < 0 or not (
            bind_position < reset_position < publish_position < release_position):
        fail("the worker must publish the CRTC address only after Host acceptance and reset validation")

    bind = canonical_code(function_body("BindStandardPrimaryScanout", WDDM_DDI_CODE))
    if "if(modeChange&&flush==VioGpuHostContextConfirmed){adapter->SetCrtcVsyncPrimaryAddress(static_cast<ULONGLONG>(primaryAddress));}" not in bind:
        fail("a mode change may republish the vsync address only after a confirmed flush")
    flush_position = bind.find("VIOGPU_HOST_CONTEXT_RESULTflush=")
    result_position = bind.find("result=flush;")
    publish_position = bind.find("adapter->SetCrtcVsyncPrimaryAddress(static_cast<ULONGLONG>(primaryAddress));")
    if min(flush_position, result_position, publish_position) < 0 or not (
            flush_position < result_position < publish_position):
        fail("a failed primary flush must fail the bind before publishing the address")

    destroy = canonical_code(function_body("VioGpuWddmDestroyAllocation", WDDM_DDI_CODE))
    cancel = destroy.find("adapter->CancelPendingFlip(allocation);")
    detach = destroy.find("Detach2DScanoutResource(allocation->ResourceId,&detached)")
    if cancel < 0 or detach < 0 or cancel > detach or "if(IsScanoutPrimaryAllocation(allocation))" not in destroy:
        fail("DestroyAllocation must drain the flip mailbox before standard or HostSurface primary teardown")

    cancel_body = canonical_code(function_body("VioGpuDod::CancelPendingFlip", VIOGPU_CODE))
    if cancel_body != ("AcquireFlipApply();(VOID)InterlockedCompareExchangePointer(&m_PendingFlipAllocation,NULL,allocation);"
                       "ReleaseFlipApply();"):
        fail("CancelPendingFlip must drain only its own allocation under the flip-apply mutex")

    worker = canonical_code(function_body("VioGpuAdapter::ThreadWorkRoutine", VIOGPU_CODE))
    if worker.find("VioGpuWddmApplyPendingFlip(m_pVioGpuDod);") < 0 or \
       worker.find("VioGpuWddmApplyPendingFlip(m_pVioGpuDod);") > worker.find("RefreshActiveScanout();"):
        fail("the display worker must bind a pending flip before refreshing the bound scanout")
    refresh = canonical_code(function_body("VioGpuAdapter::RequestScanoutRefresh", VIOGPU_CODE))
    if "m_pVioGpuDod->HasPendingFlip()" not in refresh or "if(!flipPending&&resourceId!=0" not in refresh:
        fail("the vsync wake must reach the worker whenever a flip is pending")

    flip_present = canonical_code(function_body("ValidateMmioFlipPresent", WDDM_DDI_CODE))
    for fragment in (
        "KeGetCurrentIrql()!=PASSIVE_LEVEL",
        "ExAcquireRundownProtection(&context->Operations)",
        "present->pAllocationList[DXGK_PRESENT_SOURCE_INDEX].hDeviceSpecificAllocation",
        "IsOwnedAllocation(sourceOpen->Allocation,adapter)",
        "IsQualifiedScanoutPrimaryAllocation(sourceOpen->Allocation)",
        "ExReleaseRundownProtection(&context->Operations);",
    ):
        if fragment not in flip_present:
            fail(f"a DMA-less flip present must validate its primary: {fragment}")
    if "pDmaBuffer" in flip_present or "pPatchLocationListOut" in flip_present:
        fail("a DMA-less flip present must not touch DMA or patch output")


def check_shared_allocation_copy_contract() -> None:
    wrapper = canonical_code(function_body("VioGpuWddmPresent", WDDM_DDI_CODE))
    if wrapper != ("if(present!=NULL&&VioGpuIsMmioFlipPresent(present->Flags.Value,present->pDmaBuffer==NULL))"
                   "{returnValidateMmioFlipPresent(hContext,present);}"
                   "returnBuildAllocationBlit(hContext,present,FALSE);"):
        fail("display DDI must select scanout publication for every present that carries a DMA buffer")
    copy = canonical_code(function_body("TryBuildAllocationCopy", WDDM_DDI_CODE))
    for fragment in (
        "ProbeForRead(const_cast<PVOID>(render->pCommand),sizeof(copy),1);",
        "RtlCopyMemory(&copy,render->pCommand,sizeof(copy));",
        "!IsCurrentAbiHeader(&copy.Header,sizeof(copy))",
        "copy.Flags!=0", "copy.Width==0||copy.Width>MAXLONG",
        "copy.Height==0||copy.Height>MAXLONG", "copy.Reserved[index]!=0",
        "render->AllocationListSize!=2", "render->PatchLocationListInSize!=0",
        "render->MultipassOffset!=0", "BuildAllocationBlit(hContext,&blit,TRUE)",
        "allocations[DXGK_PRESENT_SOURCE_INDEX]=render->pAllocationList[0];",
        "allocations[DXGK_PRESENT_DESTINATION_INDEX]=render->pAllocationList[1];",
        "blit.pAllocationList=allocations;",
        "if(status==STATUS_SUCCESS)",
    ):
        if fragment not in copy:
            fail(f"scheduled allocation copy must validate its untrusted command: {fragment}")
    build = canonical_code(function_body("BuildAllocationBlit", WDDM_DDI_CODE))
    for fragment in (
        "copyOnly&&context->Type!=VioGpuWddmContextGdi",
        "copyOnly&&!IsGdiSourceAllocation(sourceOpen->Allocation)&&!IsStandardPrimaryAllocation(sourceOpen->Allocation)",
        "IsStandardPresentSurface(destination)",
        "destinationOpen->ReadOnly", "transaction->CopyOnly=copyOnly;",
        "packet->Flags=copyOnly?2:present->Flags.Value;", "privateData->Flags=packet->Flags;",
        "transaction->SourceAllocationIndex=copyOnly?0:DXGK_PRESENT_SOURCE_INDEX;",
        "transaction->DestinationAllocationIndex=copyOnly?1:DXGK_PRESENT_DESTINATION_INDEX;",
        "sourcePatch->AllocationIndex=transaction->SourceAllocationIndex;",
        "destinationPatch->AllocationIndex=transaction->DestinationAllocationIndex;",
    ):
        if fragment not in build:
            fail(f"copy builder must preserve allocation access and display separation: {fragment}")
    execute = canonical_code(function_body("ExecutePresentTransaction", WDDM_DDI_CODE))
    patch = canonical_code(function_body("VioGpuWddmPatch", WDDM_DDI_CODE))
    for stage in (execute, patch):
        if "IsStandardPresentSurface(destination)" not in stage:
            fail("scheduled Present and copies must accept CPU-visible redirection destinations through Patch and Execute")
    require_order(execute, (
        "AcquirePresentAllocationLifecycles(", "AllocationBackingAddress(source)==NULL",
        "CopyPresentRow(destinationBase+destinationOffset,sourceBase+sourceOffset,rowBytes,source->Format,destination->Format);",
        "KeFlushIoBuffers(destination->ApertureMdl,FALSE,TRUE);",
        "if(NT_SUCCESS(status)&&!transaction->CopyOnly&&IsStandardPrimaryAllocation(destination))",
        "transaction->Adapter->Present2DResource(",
    ), "redirection and shared copies must execute against pinned backing; only Present to a primary publishes scanout")
    validate = canonical_code(function_body_with_parameters(
        "ValidatePresentDmaPacket",
        "_In_ const VIOGPU_WDDM_KMD_DMA_PRIVATE *privateData, "
        "_In_ const VIOGPU_WDDM_PRESENT_DMA_PACKET *packet, "
        "_In_ const VIOGPU_WDDM_PRESENT_TRANSACTION *transaction",
        WDDM_DDI_CODE,
    ))
    for fragment in ("privateData->Flags!=(transaction->CopyOnly?2:1)",
                     "packet->Flags!=privateData->Flags"):
        if fragment not in validate:
            fail("DMA packet mode must match the KMD-owned transaction")


def check_wddm_present_contract() -> None:
    header = canonical_code(WDDM_DDI_HEADER_CODE)
    present_display = canonical_code(function_body("VioGpuAdapter::ExecutePresentDisplayOnly", VIOGPU_CODE))
    for fragment in (
        "if(!m_CtrlQueue.TransferToHost2D",
        "if(!m_CtrlQueue.ResFlush",
        "returnSTATUS_DEVICE_NOT_READY;",
    ):
        if present_display.count(fragment) != (2 if fragment == "returnSTATUS_DEVICE_NOT_READY;" else 1):
            fail(f"display-only Present must propagate 2D queue failure: {fragment}")
    packet_matches = re.findall(
        r"\bstruct\s+VIOGPU_WDDM_PRESENT_DMA_PACKET\s*\{(.*?)\}\s*;",
        WDDM_DDI_HEADER_CODE,
        re.DOTALL,
    )
    transaction_matches = re.findall(
        r"\bstruct\s+VIOGPU_WDDM_PRESENT_TRANSACTION\s*\{(.*?)\}\s*;",
        WDDM_DDI_HEADER_CODE,
        re.DOTALL,
    )
    if len(packet_matches) != 1 or len(transaction_matches) != 1:
        fail("Present must expose exactly one DMA packet and one transaction record")
    packet = canonical_code(packet_matches[0])
    transaction = canonical_code(transaction_matches[0])
    for fragment in (
        "VioGpuWddmDmaKindPresent=3,",
        "static_assert(sizeof(VIOGPU_WDDM_PRESENT_DMA_PACKET)==56,",
        "VioGpuWddmContextNative=0,VioGpuWddmContextSystem,VioGpuWddmContextGdi,",
        "VioGpuWddmPresentInvalid=0,VioGpuWddmPresentBuilt,VioGpuWddmPresentPatched,"
        "VioGpuWddmPresentQueued,VioGpuWddmPresentExecuting,VioGpuWddmPresentFinished,"
        "VioGpuWddmPresentCancelled,",
    ):
        if header.count(fragment) != 1:
            fail(f"Present ABI must retain its exact kind, context, and state values: {fragment}")
    for field in (
        "ULONGSignature;",
        "USHORTVersion;",
        "USHORTSize;",
        "UINTFlags;",
        "UINTSourceResourceId;",
        "UINTDestinationResourceId;",
        "UINTRectCount;",
        "UINTReserved;",
        "ULONGLONGSourcePlacementOffset;",
        "ULONGLONGDestinationPlacementOffset;",
        "ULONGLONGDestinationResetGeneration;",
    ):
        if packet.count(field) != 1:
            fail(f"Present DMA packet must retain one exact field: {field}")
    for field in (
        "volatileLONGReferenceCount;",
        "volatileLONGState;",
        "volatileLONGCancelRequested;",
        "volatileLONGWorkReferenceHeld;",
        "VIOGPU_WDDM_CONTEXT_SUBMISSION_ENTRYContextEntry;",
        "LIST_ENTRYAdapterLink;",
        "VIOGPU_NATIVE_PASSIVE_WORKWork;",
        "VIOGPU_WDDM_CONTEXT*Context;",
        "VIOGPU_WDDM_ALLOCATION*Source;",
        "VIOGPU_WDDM_ALLOCATION*Destination;",
        "RECT*DestinationSubRects;",
        "UINTRectCount;",
        "ULONGLONGDestinationResetGeneration;",
        "UINTFenceId;",
        "BOOLEANFullyPrepatched;",
    ):
        if transaction.count(field) != 1:
            fail(f"Present transaction must retain one exact ownership field: {field}")

    validate_packet = canonical_code(
        function_body_with_parameters(
            "ValidatePresentDmaPacket",
            "_In_ const VIOGPU_WDDM_KMD_DMA_PRIVATE *privateData, "
            "_In_ const VIOGPU_WDDM_PRESENT_DMA_PACKET *packet, "
            "_In_ const VIOGPU_WDDM_PRESENT_TRANSACTION *transaction",
            WDDM_DDI_CODE,
        )
    )
    for fragment in (
        "privateData->Kind!=VioGpuWddmDmaKindPresent",
        "privateData->Submission!=transaction",
        "transaction->Source==transaction->Destination",
        "state!=VioGpuWddmPresentBuilt&&state!=VioGpuWddmPresentPatched&&"
        "state!=VioGpuWddmPresentQueued&&state!=VioGpuWddmPresentExecuting",
        "packet->Signature!=VIOGPU_WDDM_PRESENT_DMA_SIGNATURE",
        "packet->Version!=VioGpuWddmDmaPrivateVersion",
        "packet->Size!=sizeof(*packet)",
        "packet->SourceResourceId!=transaction->Source->ResourceId",
        "packet->DestinationResourceId!=transaction->Destination->ResourceId",
        "packet->RectCount!=transaction->RectCount",
        "packet->SourcePlacementOffset!=transaction->SourcePlacementOffset",
        "packet->DestinationPlacementOffset!=transaction->DestinationPlacementOffset",
        "packet->DestinationResetGeneration!=transaction->DestinationResetGeneration",
    ):
        if fragment not in validate_packet:
            fail(f"Present DMA validation must bind the packet to one live transaction: {fragment}")

    gdi_source = canonical_code(
        function_body_with_parameters(
            "IsGdiSourceAllocation",
            "const VIOGPU_WDDM_ALLOCATION *allocation",
            WDDM_DDI_CODE,
        )
    )
    if gdi_source != (
        "returnIsStandardAllocation(allocation)&&!IsStandardPrimaryAllocation(allocation)&&"
        "(allocation->Flags&VIOGPU_WDDM_ALLOCATION_CPU_VISIBLE)!=0;"
    ):
        fail("GDI Present must accept only a CPU-visible non-primary standard allocation")
    native_identity = canonical_code(function_body("HasLiveNativePresentIdentity", WDDM_DDI_CODE))
    for fragment in (
        "context->Type==VioGpuWddmContextNative",
        "IsNativeAllocation(allocation)",
        "allocation->NativeContext==NativeRegistration(context)",
        "allocation->HostState==VioGpuWddmAllocationHostLive",
        "allocation->BlobId==allocation->ResourceId",
        "allocation->BoundContextId==allocation->ContextId",
        "allocation->BoundGeneration==allocation->ContextGeneration",
        "allocation->BoundResetGeneration==allocation->ContextResetGeneration",
    ):
        if native_identity.count(fragment) != 1:
            fail(f"Native Present source must retain its exact live identity: {fragment}")
    gdi_identity = canonical_code(function_body("HasGdiPresentIdentity", WDDM_DDI_CODE))
    for fragment in (
        "context->Type==VioGpuWddmContextGdi",
        "IsGdiSourceAllocation(allocation)",
        "allocation->HostState==VioGpuWddmAllocationHostNone",
        "allocation->BlobId==0",
        "allocation->ResourceId!=0",
        "allocation->ResourceId<VIOGPU_NATIVE_RESOURCE_ID_START",
        "allocation->ContextId==0",
        "allocation->ContextGeneration==0",
        "allocation->ContextResetGeneration==0",
    ):
        if gdi_identity.count(fragment) != 1:
            fail(f"GDI Present source must retain its exact allocation identity: {fragment}")
    live_gdi_identity = canonical_code(function_body("HasLiveGdiPresentIdentity", WDDM_DDI_CODE))
    for fragment in (
        "HasGdiPresentIdentity(allocation,context,adapter)",
        "VioGpuResourceBackingAttached(allocation->Resource2DState)",
        "allocation->Resource2DResetGeneration!=0",
        "HasResidentAllocationBacking(allocation)",
    ):
        if live_gdi_identity.count(fragment) != 1:
            fail(f"GDI Present source must retain its exact live standard-2D identity: {fragment}")
    for retired_fragment in (
        "allocation->Resource2DState==VioGpu2DResourceNone",
        "allocation->Resource2DResetGeneration==0",
    ):
        if retired_fragment in live_gdi_identity:
            fail(f"paged-in GDI Present source must not require retired 2D identity: {retired_fragment}")

    allocation_parameter = "VIOGPU_WDDM_ALLOCATION *allocation"
    ensure_primary = canonical_code(
        function_body_with_parameters("EnsureStandard2DAllocationBacking", allocation_parameter, WDDM_DDI_CODE)
    )
    reconcile_gdi = canonical_code(
        function_body_with_parameters("ReconcileGdiSourcePlacementAfterReset", allocation_parameter, WDDM_DDI_CODE)
    )
    if "allocation->ApertureMdl!=NULL" not in ensure_primary or \
       "allocation->ApertureAddress!=NULL" not in ensure_primary or \
       "HasResidentAllocationBacking(allocation)" not in reconcile_gdi or \
       "EnsureStandard2DAllocationBacking(allocation)" not in reconcile_gdi or \
       "VioGpuResourceBackingAttached(allocation->Resource2DState)" not in reconcile_gdi or \
       "allocation->Resource2DResetGeneration!=0" not in reconcile_gdi:
        fail("Present reset reconciliation must retain the current attached VidMm-backed 2D identity")

    geometry = canonical_code(
        function_body_with_parameters(
            "ValidatePresentGeometry",
            "_In_ const VIOGPU_WDDM_ALLOCATION *source, _In_ const VIOGPU_WDDM_ALLOCATION *destination, "
            "_In_ const RECT *sourceRect, _In_ const RECT *destinationRect, "
            "_In_reads_(rectCount) const RECT *destinationSubRects, _In_ UINT rectCount",
            WDDM_DDI_CODE,
        )
    )
    prepatch_entry = canonical_code(
        function_body_with_parameters(
            "ValidatePresentPrepatchEntry",
            "_In_ const DXGK_ALLOCATIONLIST *entry, _In_ const VIOGPU_WDDM_ALLOCATION *allocation, "
            "_In_ BOOLEAN writeOperation, _Out_ BOOLEAN *prepatched",
            WDDM_DDI_CODE,
        )
    )
    if canonical_code(WDDM_DDI_CODE).count("constUINTVIOGPU_WDDM_PRESENT_RECTS_PER_PASS=256;") != 1:
        fail("Present multipass must retain one bounded subrectangle chunk size")
    for fragment in (
        "rectCount==0||rectCount>VIOGPU_WDDM_PRESENT_RECTS_PER_PASS",
        "!IsPresentFormatPairSupported(source->Format,destination->Format)",
        "static_cast<ULONGLONG>(source->Pitch)*source->Height>source->BackingSize",
        "static_cast<ULONGLONG>(destination->Pitch)*destination->Height>destination->BackingSize",
        "sourceRect->right-sourceRect->left!=destinationRect->right-destinationRect->left",
        "LONGLONGsourceLeft=",
        "rect->left<destinationRect->left",
        "sourceRight>sourceRect->right",
        "sourceBottom>sourceRect->bottom",
    ):
        if fragment not in geometry:
            fail(f"Present geometry must remain bounded before any aperture copy: {fragment}")
    for fragment in (
        "*prepatched=FALSE;",
        "entry->Reserved!=0",
        "(entry->WriteOperation!=0)!=(writeOperation!=FALSE)",
        "entry->SegmentId==0",
        "entry->SegmentId!=AllocationSegmentId(allocation)",
        "static_cast<ULONGLONG>(entry->PhysicalAddress.QuadPart)!=allocation->PlacementOffset",
        "*prepatched=TRUE;",
    ):
        if fragment not in prepatch_entry:
            fail(f"Present prepatch input must retain its exact placement gate: {fragment}")

    dereference = canonical_code(function_body("DereferencePresentTransaction", WDDM_DDI_CODE))
    require_order(
        dereference,
        (
            "LONGreferences=InterlockedDecrement(&transaction->ReferenceCount);",
            "VIOGPU_WDDM_CONTEXT*context=transaction->Context;",
            "ReleaseAllocationSubmissionReference(transaction->Source);",
            "ReleaseAllocationSubmissionReference(transaction->Destination);",
            "ReleaseContextSubmissionReference(context);",
            "InterlockedCompareExchange(&transaction->WorkReferenceHeld,0,0)==0",
            "deletetransaction;",
        ),
        "final Present release must drop allocation, context, and work owners exactly once",
    )
    register = canonical_code(function_body("RegisterPresentTransaction", WDDM_DDI_CODE))
    unregister = canonical_code(function_body("UnregisterPresentTransaction", WDDM_DDI_CODE))
    if register.count("ReferencePresentTransaction(transaction)") != 1 or \
       register.count("RegisterWddmPresentTransaction(&transaction->AdapterLink)") != 1 or \
       register.count("DereferencePresentTransaction(transaction);") != 1:
        fail("Present registry insertion must reserve and roll back one adapter-list reference")
    require_order(
        unregister,
        (
            "UnregisterWddmPresentTransaction(&transaction->AdapterLink)",
            "DereferencePresentTransaction(transaction);",
        ),
        "Present registry removal must release its transferred list reference",
    )

    resolve = canonical_code(
        function_body_with_parameters(
            "ResolvePresentTransaction",
            "PVOID privateDataBase, UINT privateDataSize, UINT submissionStart, UINT submissionEnd, "
            "VioGpuDod *adapter, HANDLE runtimeContext, LONG expectedState, "
            "VIOGPU_WDDM_PRESENT_TRANSACTION **transactionOut, DWORD *failureDetail = NULL",
            WDDM_DDI_CODE,
        )
    )
    for fragment in (
        "KeAcquireSpinLock(&context->SubmissionLock,&oldIrql);",
        "entry->Kind==VioGpuWddmContextSubmissionPresent",
        "entry->Owner==privateData->Submission",
        "ReferencePresentTransaction(candidate)",
        "HasLiveNativePresentIdentity(transaction->Source,context,adapter)",
        "HasGdiPresentIdentity(transaction->Source,context,adapter)",
        "privateData->ContextId==0&&privateData->Generation==0&&privateData->ResetGeneration==0",
        "transaction->Source->ContextId==0",
        "transaction->Source->ContextGeneration==0",
        "transaction->Source->ContextResetGeneration==0",
        "ValidatePresentDmaPacket(privateData,packet,transaction)",
        "DereferencePresentTransaction(transaction);",
    ):
        if fragment not in resolve:
            fail(f"Present resolution must retain exact linked and Native/GDI identity: {fragment}")

    retire = canonical_code(function_body("RetirePresentTransaction", WDDM_DDI_CODE))
    require_order(
        retire,
        (
            "KeAcquireSpinLock(&context->SubmissionLock,&oldIrql);",
            "InterlockedCompareExchange(&transaction->State,finalState,expectedState)==expectedState",
            "RemoveEntryList(&transaction->ContextEntry.Link);",
            "transaction->PrivateData->Submission=NULL;",
            "KeReleaseSpinLock(&context->SubmissionLock,oldIrql);",
            "UnregisterPresentTransaction(transaction);",
            "DereferencePresentTransaction(transaction);",
        ),
        "Present retirement must detach context and adapter owners before its terminal release",
    )

    adapter_header = canonical_code(VIOGPU_HEADER_CODE)
    for field in (
        "KSPIN_LOCKm_WddmPresentLock;",
        "LIST_ENTRYm_WddmPresentTransactions;",
        "volatileLONGm_WddmPresentClosing;",
        "WORK_QUEUE_ITEMm_WddmDrainWorkItem;",
        "volatileLONGm_WddmDrainWorkerQueued;",
        "volatileLONGm_WddmDrainRequested;",
        "KEVENTm_WddmDrainIdleEvent;",
    ):
        if adapter_header.count(field) != 1:
            fail(f"adapter must retain one Present reset registry field: {field}")
    constructor = canonical_code(function_body("VioGpuDod::VioGpuDod", VIOGPU_CODE))
    destructor = canonical_code(function_body("VioGpuDod::~VioGpuDod", VIOGPU_CODE))
    for fragment in (
        "KeInitializeSpinLock(&m_WddmPresentLock);",
        "InitializeListHead(&m_WddmPresentTransactions);",
        "m_WddmPresentClosing=TRUE;",
        "ExInitializeWorkItem(&m_WddmDrainWorkItem,WddmSubmissionDrainWorker,this);",
        "m_WddmDrainWorkerQueued=FALSE;",
        "m_WddmDrainRequested=FALSE;",
        "KeInitializeEvent(&m_WddmDrainIdleEvent,NotificationEvent,TRUE);",
    ):
        if constructor.count(fragment) != 1:
            fail(f"adapter construction must start with Present publication closed: {fragment}")
    if "NT_ASSERT(IsListEmpty(&m_WddmPresentTransactions));" not in destructor or \
       "NT_ASSERT(m_WddmPresentClosing);" not in destructor or \
       "NT_ASSERT(InterlockedCompareExchange(&m_WddmDrainWorkerQueued,0,0)==0);" not in destructor or \
       "NT_ASSERT(InterlockedCompareExchange(&m_WddmDrainRequested,0,0)==0);" not in destructor:
        fail("adapter destruction must require a closed and empty Present registry")

    open_present = canonical_code(function_body("VioGpuDod::OpenWddmPresentTransactions", VIOGPU_CODE))
    register_present = canonical_code(function_body("VioGpuDod::RegisterWddmPresentTransaction", VIOGPU_CODE))
    pop_present = canonical_code(function_body("VioGpuDod::PopWddmPresentTransactionForReset", VIOGPU_CODE))
    for fragment in (
        "!IsHardwareResetRequested()&&InterlockedCompareExchange(&m_WddmDrainRequested,0,0)==0&&"
        "InterlockedCompareExchange(&m_WddmDrainWorkerQueued,0,0)==0",
        "InterlockedCompareExchange(&m_WddmPresentClosing,0,0)==0",
        "IsListEmpty(&m_WddmPresentTransactions)",
        "InterlockedExchange(&m_WddmPresentClosing,FALSE);",
    ):
        if open_present.count(fragment) != 1:
            fail(f"Present publication must be idempotent when open and may leave closed only in an empty Active epoch: {fragment}")
    if register_present.count(
        "InterlockedCompareExchange(&m_WddmPresentClosing,0,0)==0&&!IsHardwareResetRequested()&&"
        "link->Flink==link&&link->Blink==link"
    ) != 1:
        fail("Present registry insertion must atomically reject close and reset epochs")
    require_order(
        pop_present,
        ("RemoveHeadList(&m_WddmPresentTransactions)", "InitializeListHead(link);"),
        "reset drain must transfer one detached adapter-list reference",
    )

    drain = canonical_code(function_body("VioGpuWddmDrainPresentTransactions", WDDM_DDI_CODE))
    require_order(
        drain,
        (
            "adapter->CloseWddmPresentTransactions();",
            "adapter->PopWddmPresentTransactionForReset();",
            "InterlockedExchange(&transaction->CancelRequested,1);",
            "adapter->CancelNativePassiveWork(&transaction->Work);",
            "RetirePresentTransaction(transaction,VioGpuWddmPresentQueued,VioGpuWddmPresentCancelled);",
            "!adapter->IsHardwareResetRequested()",
            "adapter->NotifyNativeSubmissionFault(",
            "DereferencePresentTransaction(transaction);",
        ),
        "Present reset drain must close publication, cancel work, and release the transferred registry owner",
    )
    if drain.count("state==VioGpuWddmPresentBuilt||state==VioGpuWddmPresentPatched") != 1:
        fail("Present reset drain must retire both scheduler-unsubmitted states")

    request_drain = canonical_code(function_body("VioGpuDod::RequestWddmSubmissionDrainAtAnyIrql", VIOGPU_CODE))
    require_order(
        request_drain,
        (
            "InterlockedExchange(&m_NativePassiveClosing,TRUE);",
            "InterlockedExchange(&m_WddmPresentClosing,TRUE);",
            "InterlockedExchange(&m_WddmDrainRequested,TRUE);",
            "if(KeGetCurrentIrql()<=DISPATCH_LEVEL)",
            "QueueWddmSubmissionDrainWorker();",
            "elseif(m_DxgkInterface.DxgkCbQueueDpc!=NULL)",
            "m_DxgkInterface.DxgkCbQueueDpc(m_DxgkInterface.DeviceHandle);",
        ),
        "any-IRQL submission drain must close both publication gates before deferring passive cleanup",
    )
    queue_drain = canonical_code(function_body("VioGpuDod::QueueWddmSubmissionDrainWorker", VIOGPU_CODE))
    require_order(
        queue_drain,
        (
            "KeGetCurrentIrql()>DISPATCH_LEVEL",
            "InterlockedCompareExchange(&m_WddmDrainWorkerQueued,TRUE,FALSE)!=FALSE",
            "KeClearEvent(&m_WddmDrainIdleEvent);",
            "ExAcquireRundownProtection(&m_HardwareOperations)",
            "ExQueueWorkItem(&m_WddmDrainWorkItem,DelayedWorkQueue);",
        ),
        "deferred drain publication must reserve one worker and one hardware-rundown reference before queueing",
    )
    rundown_failure_blocks = [
        canonical_code(body)
        for condition, body, _, _ in if_blocks(function_body("VioGpuDod::QueueWddmSubmissionDrainWorker", VIOGPU_CODE))
        if canonical_code(condition) == "!ExAcquireRundownProtection(&m_HardwareOperations)"
    ]
    if rundown_failure_blocks != [
        "InterlockedExchange(&m_WddmDrainRequested,FALSE);"
        "InterlockedExchange(&m_WddmDrainWorkerQueued,FALSE);"
        "KeSetEvent(&m_WddmDrainIdleEvent,IO_NO_INCREMENT,FALSE);return;"
    ]:
        fail("a deferred-drain rundown failure must release the worker reservation and wake passive waiters")
    drain_worker = canonical_code(function_body("VioGpuDod::RunWddmSubmissionDrainWorker", VIOGPU_CODE))
    require_order(
        drain_worker,
        (
            "InterlockedExchange(&m_WddmDrainRequested,FALSE);",
            "CloseNativePassiveQueue();",
            "VioGpuWddmDrainPresentTransactions(this);",
            "if(IsHardwareResetRequested())",
            "InvalidateNativeFenceTracker();",
            "InterlockedCompareExchange(&m_WddmDrainRequested,0,0)!=0",
            "KeSetEvent(&m_WddmDrainIdleEvent,IO_NO_INCREMENT,FALSE);",
            "InterlockedExchange(&m_WddmDrainWorkerQueued,FALSE);",
            "ExReleaseRundownProtection(&m_HardwareOperations);",
        ),
        "the passive drain worker must close the queue, retire Present, publish idle, and release rundown ownership",
    )
    for fragment in (
        "if(InterlockedCompareExchange(&m_WddmDrainRequested,0,0)==0){break;}",
        "if(InterlockedCompareExchange(&m_WddmDrainWorkerQueued,TRUE,FALSE)==FALSE)",
        "KeClearEvent(&m_WddmDrainIdleEvent);continue;",
        "ExReleaseRundownProtection(&m_HardwareOperations);",
    ):
        if fragment not in drain_worker:
            fail(f"the passive drain worker must close the final request/publication race: {fragment}")
    wait_drain = canonical_code(function_body("VioGpuDod::WaitForWddmSubmissionDrain", VIOGPU_CODE))
    for fragment in (
        "KeGetCurrentIrql()!=PASSIVE_LEVEL",
        "InterlockedCompareExchange(&m_WddmDrainRequested,0,0)!=0&&"
        "InterlockedCompareExchange(&m_WddmDrainWorkerQueued,0,0)==0",
        "QueueWddmSubmissionDrainWorker();",
        "InterlockedCompareExchange(&m_WddmDrainRequested,0,0)==0&&"
        "InterlockedCompareExchange(&m_WddmDrainWorkerQueued,0,0)==0",
        "KeWaitForSingleObject(&m_WddmDrainIdleEvent,Executive,KernelMode,FALSE,NULL);",
    ):
        if fragment not in wait_drain:
            fail(f"passive submission-drain wait must retain its request/worker handshake: {fragment}")
    reset_declaration = "__declspec(noinline)VOIDRequestHardwareResetAtAnyIrql(void);"
    if canonical_code(VIOGPU_HEADER_CODE).count(reset_declaration) != 1:
        fail("the any-IRQL reset request entry must remain an out-of-line noinline provenance boundary")
    if len(re.findall(r"\b__declspec\s*\(\s*noinline\s*\)\s+VOID\s+"
                      r"VioGpuDod::RequestHardwareResetAtAnyIrql\s*\(", VIOGPU_SOURCE)) != 1:
        fail("the any-IRQL reset request definition must remain noinline")
    reset_request = canonical_code(function_body("VioGpuDod::RequestHardwareResetAtAnyIrql", VIOGPU_CODE))
    require_order(
        reset_request,
        (
            "ULONG_PTRimageBase=reinterpret_cast<ULONG_PTR>(&__ImageBase);",
            "ULONG_PTRreturnAddress=reinterpret_cast<ULONG_PTR>(_ReturnAddress());",
            "ULONG_PTRcallerRva=returnAddress>=imageBase?returnAddress-imageBase:0;",
            "InterlockedExchange(&m_HardwareResetState,VioGpuHardwareResetRequested);",
            "callerRva!=0&&callerRva<=MAXULONG",
            "InterlockedExchange(&m_HardwareResetCallerRva,static_cast<LONG>(callerRva));",
            "RequestWddmSubmissionDrainAtAnyIrql();",
        ),
        "every hardware reset request must publish the most recent provenance before deferred drain",
    )
    if reset_request.count("InterlockedExchange(&m_HardwareResetState,VioGpuHardwareResetRequested);") != 1 or \
       reset_request.count("_ReturnAddress()") != 1 or reset_request.count("&__ImageBase") != 1:
        fail("reset provenance must retain one state publication and one module-relative caller sample")
    dpc = canonical_code(function_body("VioGpuDod::DpcRoutine", VIOGPU_CODE))
    if (
        "InterlockedCompareExchange(&m_WddmDrainRequested,0,0)!=0" not in dpc
        or "QueueWddmSubmissionDrainWorker();" not in dpc
    ):
        fail("the display DPC must convert a DIRQL drain request into a passive worker")

    present_body = function_body("BuildAllocationBlit", WDDM_DDI_CODE)
    present = canonical_code(present_body)
    present_lifecycle = canonical_code(function_body("AcquirePresentAllocationLifecycles", WDDM_DDI_CODE))
    require_order(
        present_lifecycle,
        (
            "source==NULL||destination==NULL||source==destination||sourceLocked==NULL||destinationLocked==NULL||KeGetCurrentIrql()!=PASSIVE_LEVEL",
            "BOOLEANsourceFirst=reinterpret_cast<ULONG_PTR>(source)<reinterpret_cast<ULONG_PTR>(destination);",
            "VIOGPU_WDDM_ALLOCATION*first=sourceFirst?source:destination;",
            "VIOGPU_WDDM_ALLOCATION*second=sourceFirst?destination:source;",
            "status=AcquireAllocationLifecycle(first);",
            "status=AcquireAllocationLifecycle(second);",
        ),
        "Present allocation lifetimes must be acquired in one deterministic address order",
    )
    if present_lifecycle.count("returnstatus;") != 2:
        fail("Present allocation lifetime helper must retain both failure exits with the first lock owned by its caller")
    for fragment in (
        "KeGetCurrentIrql()!=PASSIVE_LEVEL",
        "present->SubRectCnt==0&&present->MultipassOffset!=0",
        "present->MultipassOffset>=present->SubRectCnt",
        "present->DmaSize<sizeof(VIOGPU_WDDM_PRESENT_DMA_PACKET)||present->PatchLocationListOutSize<2",
        "returnSTATUS_GRAPHICS_INSUFFICIENT_DMA_BUFFER;",
        "UINTrectOffset=present->SubRectCnt==0?0:present->MultipassOffset;",
        "present->SubRectCnt-rectOffset",
        "remainingRectCount<VIOGPU_WDDM_PRESENT_RECTS_PER_PASS",
        "present->pDstSubRects+rectOffset",
        "context->Type!=VioGpuWddmContextNative&&context->Type!=VioGpuWddmContextGdi",
        "ExAcquireRundownProtection(&context->Operations)",
        "AcquireContextSubmissionReference(context)",
        "AcquireAllocationSubmissionReference(source,context->Device->Adapter)",
        "AcquireAllocationSubmissionReference(destination,context->Device->Adapter)",
        "AcquirePresentAllocationLifecycles(source,destination,&sourceLocked,&destinationLocked)",
        "HasLiveNativePresentIdentity(source,context,context->Device->Adapter)",
        "gdiCandidate&&HasGdiPresentIdentity(source,context,context->Device->Adapter)",
        "IsStandardPresentSurface(destination)",
        "EnsureStandard2DAllocationBacking(destination)",
        "ValidatePresentGeometry(source,destination,",
        "destinationOpen->ReadOnly",
        "ValidatePresentPrepatchEntry(&present->pAllocationList[DXGK_PRESENT_SOURCE_INDEX],source,FALSE,&sourcePrepatched)",
        "ValidatePresentPrepatchEntry(&present->pAllocationList[DXGK_PRESENT_DESTINATION_INDEX],destination,TRUE,&destinationPrepatched)",
        "BOOLEANsourcePrepatchValid=ValidatePresentPrepatchEntry(",
        "BOOLEANdestinationPrepatchValid=ValidatePresentPrepatchEntry(",
        "sourcePrepatchValid&&sourcePrepatched&&gdiSource",
        "gdiSourcePrepatchLive=ReconcileGdiSourcePlacementAfterReset(source)&&"
        "HasLiveGdiPresentIdentity(source,context,context->Device->Adapter);",
        "sourcePrepatched&&gdiSource&&!gdiSourcePrepatchLive",
        "sourcePrepatched&&!HasResidentAllocationBacking(source)",
        "destinationPrepatched&&!HasResidentAllocationBacking(destination)",
        "destinationPrepatched&&(!EnsureStandard2DAllocationBacking(destination)",
        "transaction->State=VioGpuWddmPresentBuilt;",
        "transaction->FullyPrepatched=sourcePrepatched&&destinationPrepatched;",
        "packet->SourcePlacementOffset=transaction->SourcePlacementOffset;",
        "packet->DestinationPlacementOffset=transaction->DestinationPlacementOffset;",
        "privateData->Kind=VioGpuWddmDmaKindPresent;",
        "privateData->ContextId=source->ContextId;",
        "privateData->Generation=source->ContextGeneration;",
        "privateData->ResetGeneration=source->ContextResetGeneration;",
        "RegisterPresentTransaction(transaction)",
        "InsertTailList(&context->PendingSubmissions,&transaction->ContextEntry.Link);",
        "present->pDmaBuffer=static_cast<BYTE*>(present->pDmaBuffer)+sizeof(VIOGPU_WDDM_PRESENT_DMA_PACKET);",
        "present->pDmaBufferPrivateData=static_cast<BYTE*>(present->pDmaBufferPrivateData)+sizeof(VIOGPU_WDDM_KMD_DMA_PRIVATE);",
        "present->DmaBufferPrivateDataSize-=sizeof(VIOGPU_WDDM_KMD_DMA_PRIVATE);",
        "present->MultipassOffset=present->SubRectCnt==0?0:rectOffset+rectCount;",
        "present->MultipassOffset<present->SubRectCnt",
        "RetirePresentTransaction(transaction,VioGpuWddmPresentBuilt,VioGpuWddmPresentCancelled);",
        "ExReleaseRundownProtection(&context->Operations);",
    ):
        if fragment not in present:
            fail(f"Present build must retain its exact Native/GDI and ownership contract: {fragment}")
    require_order(
        present,
        (
            "BOOLEANsourcePrepatchValid=ValidatePresentPrepatchEntry(",
            "BOOLEANdestinationPrepatchValid=ValidatePresentPrepatchEntry(",
            "gdiSourcePrepatchLive=ReconcileGdiSourcePlacementAfterReset(source)&&"
            "HasLiveGdiPresentIdentity(source,context,context->Device->Adapter);",
            "destinationPrepatched&&(!EnsureStandard2DAllocationBacking(destination)",
        ),
        "Present build must defer SegmentId-zero residency and Host-backing checks to Patch",
    )
    private_zero = present.find("RtlZeroMemory(privateData,sizeof(*privateData));")
    if private_zero < 0 or "privateData->Submission" in present[:private_zero]:
        fail("Present must treat KMD private data as an uninitialized output until its success publication")
    private_pointer_writes = variable_write_offsets(present_body, "present->pDmaBufferPrivateData")
    private_size_writes = variable_write_offsets(present_body, "present->DmaBufferPrivateDataSize")
    publication = present_body.find("if (published)")
    if len(private_pointer_writes) != 1 or len(private_size_writes) != 1 or publication < 0 or \
       private_pointer_writes[0] < publication or private_size_writes[0] < publication:
        fail("Present must consume exactly one private-data record only after publishing its transaction")

    patch_body = function_body("VioGpuWddmPatch", WDDM_DDI_CODE)
    patch = canonical_code(patch_body)
    if "NotifyPatchSubmissionFault" in WDDM_DDI_CODE or "NotifyNativeSubmission" in patch or \
       "NotifyNativeSoftwareCompletion" in patch or "NotifyNativeSchedulerInterrupt" in patch:
        fail("Patch must not notify the scheduler before SubmitCommand accepts the submission fence")
    non_success_patch_returns = [
        match.group(0)
        for match in re.finditer(r"return\s+[^;]+;", patch_body)
        if canonical_code(match.group(0)) != "returnSTATUS_SUCCESS;"
    ]
    if non_success_patch_returns:
        fail("Patch must never return an error because Dxgkrnl converts every Patch failure into bugcheck 0x119/3")
    require_order(
        patch,
        (
            "candidatePrivate->Kind==VioGpuWddmDmaKindPresent",
            "ResolvePresentTransaction(",
            "VioGpuWddmPresentBuilt,",
            "candidatePrivateLength!=transaction->PrivateDataSize",
            "AcquirePresentAllocationLifecycles(source,destination,&sourceLocked,&destinationLocked)",
            "HasLiveNativePresentIdentity(source,transaction->Context,adapter)",
            "ReconcileGdiSourcePlacementAfterReset(source)",
            "HasLiveGdiPresentIdentity(source,transaction->Context,adapter)",
            "!destinationOpen->ReadOnly",
            "IsStandardPresentSurface(destination)",
            "EnsureStandard2DAllocationBacking(destination)",
            "transaction->FenceId=patchArguments->SubmissionFenceId;",
            "KeMemoryBarrier();",
            "InterlockedCompareExchange(&transaction->State,VioGpuWddmPresentPatched,VioGpuWddmPresentBuilt)",
            "InterlockedCompareExchange(&transaction->CancelRequested,0,0)!=0",
        ),
        "Present Patch must revalidate placement before publishing fence and Patched state",
    )
    if patch.count("RetirePatchDmaOwner(adapter,patchArguments);") != 4:
        fail("Patch must retire every recoverable Built DMA owner on validation or operation-acquisition failure")
    retire_patch_owner = canonical_code(function_body("RetirePatchDmaOwner", WDDM_DDI_CODE))
    if "HANDLEruntimeContext=patchArguments->Flags.Paging?NULL:patchArguments->hContext;" not in retire_patch_owner:
        fail("Patch retirement must not reinterpret a paging hDevice as a render context")

    retire_owner = canonical_code(function_body("RetireDmaOwner", WDDM_DDI_CODE))
    for fragment in (
        "privateData->Kind==VioGpuWddmDmaKindPaging",
        "if(!resolved&&count==0)",
        "CancelRecognizedPagingTransaction(pagingPrivate,adapter);",
        "if(!cancelled)",
        "privateData->Kind==VioGpuWddmDmaKindPresent",
        "state==VioGpuWddmPresentBuilt||state==VioGpuWddmPresentPatched",
        "transaction->PrivateDataSize==privateEnd-privateStart",
        "dmaBuffer==NULL?ValidatePresentSubmitDmaRange(transaction,dmaBufferSize,dmaStart,dmaEnd):"
        "ValidatePresentDmaSubmissionRange(transaction,dmaBuffer,dmaBufferSize,dmaStart,dmaEnd)",
        "RetirePresentTransaction(transaction,state,VioGpuWddmPresentCancelled);",
        "if(!retired)",
        "privateData->Kind==VioGpuWddmDmaKindRender",
        "dmaBuffer==NULL?ValidateRenderSubmitDmaRange(submission,dmaBufferSize,dmaStart,dmaEnd):"
        "ValidateRenderDmaSubmissionRange(submission,dmaBuffer,dmaBufferSize,dmaStart,dmaEnd)",
        "submission->DmaPrivateDataSize==privateEnd-privateStart",
        "QuarantineSubmission(submission,state,TRUE);",
        "if(!quarantined)",
    ):
        if fragment not in retire_owner:
            fail(f"generic DMA retirement must cover each pre-submit owner: {fragment}")

    submit = canonical_code(function_body("VioGpuWddmSubmitCommand", WDDM_DDI_CODE))
    retire_submit_owner = canonical_code(function_body("RetireUnsubmittedDmaOwner", WDDM_DDI_CODE))
    if "RetireDmaOwner(adapter,NULL,submitCommand->DmaBufferSize" not in retire_submit_owner:
        fail("Submit retirement must use private owner state without a nonexistent CPU DMA base")
    if submit.count("RetireUnsubmittedDmaOwner(adapter,submitCommand);") != 3:
        fail("SubmitCommand must retire every recoverable owner on validation, operation, or Render publication failure")
    operation_gate = submit.find("if(!adapter->AcquireNativeSubmissionOperation())")
    operation_retire = submit.find("RetireUnsubmittedDmaOwner(adapter,submitCommand);", operation_gate)
    present_start = submit.find("elseif(NT_SUCCESS(status)&&privateData->Kind==VioGpuWddmDmaKindPresent)")
    present_end = submit.find("elseif(NT_SUCCESS(status)&&privateData->Kind!=VioGpuWddmDmaKindRender)", present_start)
    if min(operation_gate, operation_retire, present_start, present_end) < 0 or not operation_gate < operation_retire < present_start:
        fail("SubmitCommand must retire its DMA owner before entering kind-specific dispatch")
    present_submit = submit[present_start:present_end]
    require_order(
        present_submit,
        (
            "privateData->Kind==VioGpuWddmDmaKindPresent",
            "-1,&transaction,&submitFailureDetail);",
            "transaction->FullyPrepatched",
            "ValidatePresentSubmitDmaRange(transaction,",
            "transaction->FenceId=submitCommand->SubmissionFenceId;",
            "InterlockedCompareExchange(&transaction->State,VioGpuWddmPresentPatched,VioGpuWddmPresentBuilt)",
            "AcquirePresentWorkReference(transaction)",
            "InterlockedCompareExchange(&transaction->State,VioGpuWddmPresentQueued,VioGpuWddmPresentPatched)",
            "adapter->QueueNativePassiveWork(&transaction->Work,submitCommand->SubmissionFenceId)",
            "RetirePresentTransaction(transaction,state,VioGpuWddmPresentCancelled);",
            "adapter->NotifyNativeSubmissionFault(",
            "ReleasePresentWorkReference(transaction);",
        ),
        "Present Submit must promote only a fully prepatched Built owner before Queued publication",
    )
    expected_submit_stages = {
        "VioGpuWddmPresentSubmitNone": "0",
        "VioGpuWddmPresentSubmitResolveTransaction": "1",
        "VioGpuWddmPresentSubmitContract": "2",
        "VioGpuWddmPresentSubmitPrepatchTransition": "3",
        "VioGpuWddmPresentSubmitCancelled": "4",
        "VioGpuWddmPresentSubmitWorkReference": "5",
        "VioGpuWddmPresentSubmitQueueTransition": "6",
        "VioGpuWddmPresentSubmitPassiveQueue": "7",
        "VioGpuWddmPresentSubmitUnexpected": "0x0FFF",
    }
    for stage, value in expected_submit_stages.items():
        if len(re.findall(rf"\b{stage}\s*=\s*{value}\s*[,}}]", WDDM_DDI_HEADER_SOURCE)) != 1:
            fail(f"Present Submit diagnostic stage ABI drifted: {stage}")
    for fragment in (
        "submitFailureStage=VioGpuWddmPresentSubmitResolveTransaction;",
        "submitFailureStage=VioGpuWddmPresentSubmitContract;",
        "submitFailureStage=VioGpuWddmPresentSubmitPrepatchTransition;",
        "submitFailureStage=VioGpuWddmPresentSubmitCancelled;",
        "submitFailureStage=VioGpuWddmPresentSubmitWorkReference;",
        "submitFailureStage=VioGpuWddmPresentSubmitQueueTransition;",
        "submitFailureStage=VioGpuWddmPresentSubmitPassiveQueue;",
        "submitFailureStage=VioGpuWddmPresentSubmitUnexpected;",
        "static_cast<DWORD>(submitFailureStage),status,submitFailureDetail);",
    ):
        if present_submit.count(fragment) != 1:
            fail(f"Present Submit must publish one exact pre-worker failure stage: {fragment}")
    for bit in range(12):
        if len(re.findall(rf"1<<{bit}(?![0-9])", present_submit)) != 1:
            fail(f"Present Submit contract failure mask must retain bit {bit}")
    scheduler_flags = canonical_code(function_body_with_parameters(
        "ValidateAllocationBlitSchedulerFlags", "UINT flags, BOOLEAN copyOnly", WDDM_DDI_CODE))
    if "returnflags==0||(!copyOnly&&(flags&2)!=0&&(flags&~6)==0);" not in scheduler_flags or \
       "ValidateAllocationBlitSchedulerFlags(submitCommand->Flags.Value,transaction->CopyOnly)" not in present_submit or \
       "ValidateAllocationBlitSchedulerFlags(patchArguments->Flags.Value,transaction->CopyOnly)" not in patch or \
       "ValidateAllocationBlitSchedulerFlags(patchArguments->Flags.Value,FALSE)" not in patch or \
       "if(submitFailureDetail!=0){submitFailureDetail|=(submitCommand->Flags.Value&0xFFFF)<<16;" not in present_submit or \
       "submitFailureDetail|=!presentFlagsValid?1<<1:0" not in present_submit:
        fail("Present Patch and Submit must agree on display flags and require zero flags for allocation copies")

    worker = canonical_code(function_body("NativePresentWorker", WDDM_DDI_CODE))
    executing_claim = worker.find(
        "InterlockedCompareExchange(&transaction->State,VioGpuWddmPresentExecuting,VioGpuWddmPresentQueued)"
    )
    worker_main_start = worker.find("BOOLEANoperationAcquired=adapter->AcquireNativeSubmissionOperation();")
    if min(executing_claim, worker_main_start) < 0 or executing_claim >= worker_main_start:
        fail("Present worker must claim Queued-to-Executing before entering its Host operation")
    worker_main = worker[worker_main_start:]
    require_order(
        worker_main,
        (
            "operationAcquired=adapter->AcquireNativeSubmissionOperation();",
            "ExecutePresentTransaction(transaction,&failureStage,&failureDetail,&executionDiagnostic)",
            "RetirePresentTransaction(transaction,VioGpuWddmPresentExecuting,finalState);",
            "adapter->NotifyNativeSoftwareCompletion(",
            "adapter->CompleteNativePassiveWork(&transaction->Work);",
            "adapter->ReleaseNativeSubmissionOperation();",
            "ReleasePresentWorkReference(transaction);",
        ),
        "Present worker must own Executing through terminal retirement and scheduler notification",
    )
    for fragment in (
        "VIOGPU_WDDM_PRESENT_EXECUTION_STAGEfailureStage=VioGpuWddmPresentExecuteSubmissionOperation;",
        "InitializePresentExecutionDiagnostic(transaction,failureStage,status,failureDetail,&executionDiagnostic);",
        "executionDiagnostic.Stage=VioGpuWddmPresentExecuteTransactionRetire;",
        "executionDiagnostic.Status=static_cast<DWORD>(STATUS_DEVICE_NOT_READY);",
        "executionDiagnostic.TransactionState="
        "static_cast<DWORD>(InterlockedCompareExchange(&transaction->State,0,0));",
        "adapter->RequestHardwareResetAtAnyIrql();",
        "adapter->NotifyNativeSubmissionFault(",
        "adapter->ClaimNativePresentExecutionDiagnostic();",
        "adapter->RecordNativePresentExecutionDiagnostic(&executionDiagnostic);",
        "adapter->RecordNativePresentExecutionResetProvenance();",
    ):
        if fragment not in worker_main:
            fail(f"Present worker must persist its first execution failure before reset notification: {fragment}")
    if worker_main.count("adapter->RecordNativePresentExecutionDiagnostic(&executionDiagnostic);") != 2:
        fail("Present worker must record exactly the retire and execution-fault failure paths")
    if worker_main.count("adapter->ClaimNativePresentExecutionDiagnostic();") != 2:
        fail("Present worker must claim exactly the retire and execution-fault diagnostic paths")
    retire_stage = worker_main.find("executionDiagnostic.Stage=VioGpuWddmPresentExecuteTransactionRetire;")
    retire_claim = worker_main.find("adapter->ClaimNativePresentExecutionDiagnostic();", retire_stage)
    retire_record = worker_main.find(
        "adapter->RecordNativePresentExecutionDiagnostic(&executionDiagnostic);",
        retire_claim,
    )
    retire_reset = worker_main.find("adapter->RequestHardwareResetAtAnyIrql();", retire_record)
    retire_provenance = worker_main.find("adapter->RecordNativePresentExecutionResetProvenance();", retire_reset)
    fault_claim = worker_main.find("adapter->ClaimNativePresentExecutionDiagnostic();", retire_claim + 1)
    fault_record = worker_main.find("adapter->RecordNativePresentExecutionDiagnostic(&executionDiagnostic);", retire_record + 1)
    fault_notify = worker_main.find("adapter->NotifyNativeSubmissionFault(", fault_record)
    fault_provenance = worker_main.find("adapter->RecordNativePresentExecutionResetProvenance();", fault_notify)
    if min(retire_stage,
           retire_claim,
           retire_record,
           retire_reset,
           retire_provenance,
           fault_claim,
           fault_record,
           fault_notify,
           fault_provenance) < 0 or \
       not retire_stage < retire_claim < retire_record < retire_reset < retire_provenance < fault_claim < fault_record < \
       fault_notify < fault_provenance:
        fail("Present execution core diagnostics must commit before reset and optional reset provenance after return")

    worker_prefix = worker[:worker_main_start]
    for fragment in (
        "VioGpuWddmPresentExecuteInvalidTransaction",
        "VioGpuWddmPresentExecuteStateTransition",
        "InitializePresentExecutionDiagnostic(transaction,",
        "RecordNativePresentExecutionDiagnostic(&executionDiagnostic);",
        "RequestHardwareResetAtAnyIrql();",
        "RecordNativePresentExecutionResetProvenance();",
    ):
        if fragment not in worker_prefix:
            fail(f"Present worker early reset paths must retain pre-reset execution evidence: {fragment}")
    if worker.count("RecordNativePresentExecutionDiagnostic(&executionDiagnostic);") != 4 or \
       worker.count("ClaimNativePresentExecutionDiagnostic();") != 4 or \
       worker.count("RecordNativePresentExecutionResetProvenance();") != 4:
        fail("Present worker must diagnose exactly its two early and two terminal reset paths")

    expected_execution_stages = {
        "VioGpuWddmPresentExecuteNone": "0",
        "VioGpuWddmPresentExecuteInvalidTransaction": "1",
        "VioGpuWddmPresentExecuteSourceLifecycle": "2",
        "VioGpuWddmPresentExecuteDestinationLifecycle": "3",
        "VioGpuWddmPresentExecuteGdiSourceReconcile": "4",
        "VioGpuWddmPresentExecuteSourceIdentity": "5",
        "VioGpuWddmPresentExecuteSourceObject": "6",
        "VioGpuWddmPresentExecuteDestinationObject": "7",
        "VioGpuWddmPresentExecuteAliasedAllocations": "8",
        "VioGpuWddmPresentExecuteDestinationPrimary": "9",
        "VioGpuWddmPresentExecuteSourcePlacement": "10",
        "VioGpuWddmPresentExecuteDestinationBacking": "11",
        "VioGpuWddmPresentExecuteDestinationPlacement": "12",
        "VioGpuWddmPresentExecuteGeometry": "13",
        "VioGpuWddmPresentExecuteSourcePlacementOffset": "14",
        "VioGpuWddmPresentExecuteDestinationPlacementOffset": "15",
        "VioGpuWddmPresentExecuteDestinationResetGeneration": "16",
        "VioGpuWddmPresentExecuteCopyAddress": "17",
        "VioGpuWddmPresentExecuteCancelled": "18",
        "VioGpuWddmPresentExecuteHostPresent": "19",
        "VioGpuWddmPresentExecuteSubmissionOperation": "20",
        "VioGpuWddmPresentExecuteTransactionRetire": "21",
        "VioGpuWddmPresentExecuteStateTransition": "22",
        "VioGpuWddmPresentExecuteHostSurfaceProtocol": "23",
        "VioGpuWddmPresentExecuteScanoutProfile": "24",
        "VioGpuWddmPresentExecuteComplete": "0x0FFF",
    }
    execution_stage_match = re.search(
        r"\benum\s+VIOGPU_WDDM_PRESENT_EXECUTION_STAGE\s*:\s*DWORD\s*\{(?P<body>.*?)\}\s*;",
        WDDM_DDI_HEADER_SOURCE,
        re.DOTALL,
    )
    if execution_stage_match is None:
        fail("Present execution stage ABI is missing")
    execution_stage_body = canonical_code(execution_stage_match.group("body"))
    for stage_name, stage_value in expected_execution_stages.items():
        if execution_stage_body.count(f"{stage_name}={stage_value}") != 1:
            fail(f"Present execution stage ABI drifted at {stage_name}")

    execute_body = function_body("ExecutePresentTransaction", WDDM_DDI_CODE)
    execute = canonical_code(execute_body)
    for fragment in (
        "source==destination",
        "AcquirePresentAllocationLifecycles(source,destination,&sourceLocked,&destinationLocked)",
        "ReconcileGdiSourcePlacementAfterReset(source)",
        "HasLiveGdiPresentIdentity(source,transaction->Context,transaction->Adapter)",
        "AllocationBackingAddress(source)==NULL||AllocationBackingAddress(destination)==NULL",
        "CopyPresentRow(destinationBase+destinationOffset,sourceBase+sourceOffset,rowBytes,source->Format,destination->Format);",
        "ProbePresentCopy(transaction,&copyProbe);",
        "transaction->Adapter->Present2DResource(destination->ResourceId,0,destination->Width,"
        "destination->Height,0,0,",
        "result!=VioGpuHostContextConfirmed",
        "InterlockedCompareExchange(&transaction->CancelRequested,0,0)!=0",
        "BuildPresentExecutionDiagnostic(transaction,*failureStage,status,*failureDetail,executionDiagnostic);",
        "if(sourceLocked){KeReleaseMutex(&source->LifecycleMutex,FALSE);}",
    ):
        if fragment not in execute:
            fail(f"Present execution must keep the copy and Host flush in one validated ownership epoch: {fragment}")
    for stage_name in tuple(expected_execution_stages)[1:]:
        expected_count = 3 if stage_name == "VioGpuWddmPresentExecuteCancelled" else 1
        observed_count = len(re.findall(rf"\b{re.escape(stage_name)}\b", execute_body))
        if stage_name == "VioGpuWddmPresentExecuteHostSurfaceProtocol":
            native_blt = strip_cpp_comments_and_literals((PROJECT_DIR / "native_blt_present.inl").read_text())
            native_execute = function_body("ExecuteNativeBltPresent", native_blt)
            if 'returnExecuteNativeBltPresent(transaction,failureStage,failureDetail,executionDiagnostic);' not in execute:
                fail("HostSurface Present must delegate to the native Blt executor")
            observed_count += len(re.findall(rf"\b{re.escape(stage_name)}\b", native_execute))
        if observed_count != expected_count and stage_name not in (
            "VioGpuWddmPresentExecuteSubmissionOperation",
            "VioGpuWddmPresentExecuteTransactionRetire",
            "VioGpuWddmPresentExecuteStateTransition",
        ):
            fail(f"Present execution must classify its first failure at {stage_name}")
    source_acquire = execute.find(
        "sourceSnapshotAcquired=nativeSource&&AcquireAllocationNativeContextSnapshot(source,&sourceSnapshot);"
    )
    source_release = execute.find("VioGpuAdapter::ReleaseNativeContextSnapshot(&sourceSnapshot);", source_acquire)
    source_clear = execute.find("sourceSnapshotAcquired=FALSE;", source_release)
    present_sequence = (
        source_acquire,
        source_release,
        source_clear,
        execute.find("CopyPresentRow(destinationBase+destinationOffset,sourceBase+sourceOffset,rowBytes,source->Format,destination->Format);", source_clear),
        execute.find("KeMemoryBarrier();", source_clear),
        execute.find("KeFlushIoBuffers(destination->ApertureMdl,FALSE,TRUE);", source_clear),
        execute.find("ProbePresentCopy(transaction,&copyProbe);", source_clear),
        execute.find("transaction->Adapter->Present2DResource(", source_clear),
        execute.find("transaction->Adapter->RecordNativePresentCopyProbe(&copyProbe);", source_clear),
        execute.find("BuildPresentExecutionDiagnostic(transaction,*failureStage,status,*failureDetail,executionDiagnostic);",
                     source_clear),
        execute.find("KeReleaseMutex(&destination->LifecycleMutex,FALSE);", source_clear),
    )
    if min(present_sequence) < 0 or list(present_sequence) != sorted(present_sequence):
        fail("Present must release context ownership before publishing CPU rows and notifying Host under allocation locks")
    if execute.count("VioGpuAdapter::ReleaseNativeContextSnapshot(&sourceSnapshot);") != 2:
        fail("Present must release its source snapshot through the early handoff or fallback cleanup")
    if execute.count("KeMemoryBarrier();") != 1:
        fail("Present must retain exactly one CPU-to-Host ordering barrier after its row-copy batch")
    if execute.count("KeFlushIoBuffers(destination->ApertureMdl,FALSE,TRUE);") != 1:
        fail("Present must flush the CPU-written primary backing before Host transfer")
    if "transferOffset" in execute_body or execute.count("Present2DResource(") != 1:
        fail("Present must publish exactly one full-primary transfer for classic virglrenderer")

    probe_copy = canonical_code(function_body("ProbePresentCopy", WDDM_DDI_CODE))
    for fragment in (
        "probe->SourceHash=2166136261;",
        "probe->DestinationHash=2166136261;",
        "probe->SampleCount<256",
        "RtlCopyMemory(&sourcePixel,sourceBase+sourceOffset,sizeof(sourcePixel));",
        "RtlCopyMemory(&destinationPixel,destinationBase+destinationOffset,sizeof(destinationPixel));",
        "probe->SourceRgbNonzero+=(sourcePixel&0x00FFFFFF)!=0?1:0;",
        "probe->DestinationRgbNonzero+=(destinationPixel&0x00FFFFFF)!=0?1:0;",
    ):
        if fragment not in probe_copy:
            fail(f"Present copy probe must compare bounded source and destination samples: {fragment}")

    cancel = canonical_code(function_body("VioGpuWddmCancelCommand", WDDM_DDI_CODE))
    dma_range_parameters = (
        "_In_ const {owner_type} *{owner}, _In_ PVOID dmaBuffer, _In_ UINT dmaBufferSize, "
        "_In_ UINT submissionStart, _In_ UINT submissionEnd"
    )
    exact_present_range = canonical_code(
        function_body_with_parameters(
            "ValidatePresentDmaSubmissionRange",
            dma_range_parameters.format(
                owner_type="VIOGPU_WDDM_PRESENT_TRANSACTION",
                owner="transaction",
            ),
            WDDM_DDI_CODE,
        )
    )
    exact_render_range = canonical_code(
        function_body_with_parameters(
            "ValidateRenderDmaSubmissionRange",
            dma_range_parameters.format(
                owner_type="VIOGPU_WDDM_SUBMISSION",
                owner="submission",
            ),
            WDDM_DDI_CODE,
        )
    )
    submit_range_parameters = (
        "_In_ const {owner_type} *{owner}, _In_ UINT dmaBufferSize, "
        "_In_ UINT submissionStart, _In_ UINT submissionEnd"
    )
    submit_present_range = canonical_code(
        function_body_with_parameters(
            "ValidatePresentSubmitDmaRange",
            submit_range_parameters.format(
                owner_type="VIOGPU_WDDM_PRESENT_TRANSACTION",
                owner="transaction",
            ),
            WDDM_DDI_CODE,
        )
    )
    submit_render_range = canonical_code(
        function_body_with_parameters(
            "ValidateRenderSubmitDmaRange",
            submit_range_parameters.format(
                owner_type="VIOGPU_WDDM_SUBMISSION",
                owner="submission",
            ),
            WDDM_DDI_CODE,
        )
    )
    for fragment in (
        "submissionEnd-submissionStart==sizeof(VIOGPU_WDDM_PRESENT_DMA_PACKET)",
        "transaction->DmaBuffer==static_cast<BYTE*>(dmaBuffer)+submissionStart",
        "transaction->DmaBufferSize==dmaBufferSize-submissionStart",
    ):
        if fragment not in exact_present_range:
            fail(f"Present Cancel DMA range validation must remain exact: {fragment}")
    for fragment in (
        "submissionEnd-submissionStart==submission->CommandLength",
        "submission->DmaBuffer==static_cast<BYTE*>(dmaBuffer)+submissionStart",
        "submission->DmaBufferSize==dmaBufferSize-submissionStart",
    ):
        if fragment not in exact_render_range:
            fail(f"Render Cancel DMA range validation must remain exact: {fragment}")
    for fragment in (
        "transaction->DmaBuffer!=NULL",
        "submissionEnd-submissionStart==sizeof(VIOGPU_WDDM_PRESENT_DMA_PACKET)",
        "transaction->DmaBufferSize==dmaBufferSize-submissionStart",
    ):
        if fragment not in submit_present_range:
            fail(f"Present Submit DMA range validation must not require a missing CPU base: {fragment}")
    for fragment in (
        "submission->DmaBuffer!=NULL",
        "submissionEnd-submissionStart==submission->CommandLength",
        "submission->DmaBufferSize==dmaBufferSize-submissionStart",
    ):
        if fragment not in submit_render_range:
            fail(f"Render Submit DMA range validation must not require a missing CPU base: {fragment}")
    for fragment in (
        "privateData->Kind==VioGpuWddmDmaKindRender",
        "submission->DmaPrivateDataSize==privateLength",
        "ValidateRenderDmaSubmissionRange(submission,",
        "state==VioGpuWddmSubmissionPrepared||state==VioGpuWddmSubmissionPatched",
        "QuarantineSubmission(submission,state,TRUE)",
        "privateData->Kind==VioGpuWddmDmaKindPresent",
        "transaction->PrivateDataSize==privateLength",
        "ValidatePresentDmaSubmissionRange(transaction,",
        "state==VioGpuWddmPresentBuilt||state==VioGpuWddmPresentPatched",
        "state==VioGpuWddmPresentQueued||state==VioGpuWddmPresentExecuting",
        "InterlockedExchange(&transaction->CancelRequested,1);",
        "adapter->CancelNativePassiveWork(&transaction->Work)",
        "ownership==VioGpuNativePassiveWorkRemoved",
        "adapter->NotifyNativeSubmissionFault(",
    ):
        if fragment not in cancel:
            fail(f"CancelCommand must retain Present terminal ownership semantics: {fragment}")

    stop = canonical_code(function_body("VioGpuDod::StopDevice", VIOGPU_CODE))
    require_order(
        stop,
        (
            "InterlockedExchange(&m_HardwareResetState,VioGpuHardwareResetRequested);",
            "RequestWddmSubmissionDrainAtAnyIrql();",
            "WaitForWddmSubmissionDrain()",
            "ExWaitForRundownProtectionRelease(&m_HardwareOperations);",
            "m_pHWDevice->HWClose();",
        ),
        "StopDevice must drain Present before transport teardown",
    )
    power = canonical_code(function_body("VioGpuDod::SetPowerState", VIOGPU_CODE))
    reset_recovery = power.find("if(resetState==VioGpuHardwareResetRequested)")
    d0_reset_drain = power.find("RequestWddmSubmissionDrainAtAnyIrql();", reset_recovery)
    d0_reset_wait = power.find("WaitForWddmSubmissionDrain()", d0_reset_drain)
    d0_reset_adapter = power.find(
        "Status=m_pHWDevice->SetPowerState(&m_DeviceInfo,PowerDeviceD3,&m_CurrentMode);", d0_reset_wait
    )
    d_state_condition = power.find(
        "if(DevicePowerState==PowerDeviceD1||DevicePowerState==PowerDeviceD2||"
        "DevicePowerState==PowerDeviceD3)",
        d0_reset_adapter,
    )
    d_state_drain = power.find("RequestHardwareResetAtAnyIrql();", d_state_condition)
    d_state_wait = power.find("WaitForWddmSubmissionDrain()", d_state_drain)
    transport_transition = power.find(
        "Status=m_pHWDevice->SetPowerState(&m_DeviceInfo,DevicePowerState,&m_CurrentMode);"
    )
    d_state_failure = power.find(
        "if(!NT_SUCCESS(Status)&&(DevicePowerState==PowerDeviceD1||DevicePowerState==PowerDeviceD2||"
        "DevicePowerState==PowerDeviceD3))",
        transport_transition,
    )
    d_state_failure_reset = power.find("RequestHardwareResetAtAnyIrql();", d_state_failure)
    d0_passive_idle = power.find("WaitForNativePassiveQueueIdle()", d_state_failure_reset)
    d0_active = power.find("VioGpuHardwareActive,VioGpuHardwareRecovering", d_state_failure_reset)
    d0_recheck = power.find("VioGpuHardwareActive,VioGpuHardwareActive", d0_active)
    d0_reset_fence = power.find("CompleteNativeFenceReset();", d0_recheck)
    d0_open = power.find("OpenWddmPresentTransactions()", d0_reset_fence)
    d0_open_failure_reset = power.find("RequestHardwareResetAtAnyIrql();", d0_open)
    publish_power = power.find("m_AdapterPowerState=DevicePowerState;", d0_open)
    power_stages = (
        reset_recovery,
        d0_reset_drain,
        d0_reset_wait,
        d0_reset_adapter,
        d_state_condition,
        d_state_drain,
        d_state_wait,
        transport_transition,
        d_state_failure,
        d_state_failure_reset,
        d0_passive_idle,
        d0_active,
        d0_recheck,
        d0_reset_fence,
        d0_open,
        d0_open_failure_reset,
        publish_power,
    )
    if min(power_stages) < 0 or tuple(sorted(power_stages)) != power_stages:
        fail("D0 recovery must drain before reset; failed D-state teardown must close the reset gate; reopen must fail closed")
    idle_wait_blocks = [
        canonical_code(body)
        for condition, body, _, _ in if_blocks(function_body("VioGpuDod::SetPowerState", VIOGPU_CODE))
        if canonical_code(condition) == "!WaitForNativePassiveQueueIdle()"
    ]
    if idle_wait_blocks != [
        "InterlockedCompareExchange(&m_HardwareResetState,VioGpuHardwareResetRequested,"
        "VioGpuHardwareRecovering);returnSTATUS_DEVICE_NOT_READY;"
    ]:
        fail("D0 recovery must keep the reset gate closed when the passive queue cannot prove idle")
    open_failure_blocks = [
        canonical_code(body)
        for condition, body, _, _ in if_blocks(function_body("VioGpuDod::SetPowerState", VIOGPU_CODE))
        if canonical_code(condition) == "!OpenNativePassiveQueue()||!OpenWddmPresentTransactions()"
    ]
    if open_failure_blocks != [
        "RequestWddmSubmissionDrainAtAnyIrql();RequestHardwareResetAtAnyIrql();returnSTATUS_DEVICE_NOT_READY;"
    ]:
        fail("D0 must restore the outer reset gate when Present publication cannot reopen")
    reset_timeout = canonical_code(function_body("VioGpuDod::ResetFromTimeout", VIOGPU_CODE))
    require_order(
        reset_timeout,
        (
            "InterlockedExchange(&m_HardwareResetState,VioGpuHardwareResetRequested);",
            "RequestWddmSubmissionDrainAtAnyIrql();",
            "WaitForWddmSubmissionDrain()",
            "ExAcquireRundownProtection(&m_HardwareOperations)",
            "adapter->SetPowerState(&m_DeviceInfo,PowerDeviceD3,&m_CurrentMode);",
        ),
        "TDR must drain Present before stopping the transport",
    )
    system_display = canonical_code(function_body("VioGpuDod::SystemDisplayEnable", VIOGPU_CODE))
    require_order(
        system_display,
        (
            "InterlockedExchange(&m_HardwareResetState,VioGpuHardwareResetRequested);",
            "RequestWddmSubmissionDrainAtAnyIrql();",
            "WaitForWddmSubmissionDrain()",
            "ExAcquireRundownProtection(&m_HardwareOperations)",
            "adapter->ResetToVgaMode();",
        ),
        "system-display takeover must drain Present before VGA reset",
    )


def check_native_context_ownership() -> None:
    queue_header = canonical_code(strip_cpp_comments_and_literals(QUEUE_HEADER_SOURCE))
    wire_header = canonical_code(WIRE_HEADER_CODE)
    expected_results = (
        "VioGpuHostContextNotSubmitted=0,"
        "VioGpuHostContextConfirmed,"
        "VioGpuHostContextRejected,"
        "VioGpuHostContextUnknown,"
    )
    if queue_header.count(expected_results) != 1:
        fail("Host context queue results must keep the four distinct ownership outcomes")
    if queue_header.count("VIOGPU_NATIVE_MAP_RESPONSE_DIAGNOSTIC") != 4:
        fail("Host map response diagnostics must have one type declaration, storage, and getter surface")
    if queue_header.count("GetLastNativeMapResponseDiagnostic") != 1:
        fail("Host map response diagnostics must expose one const queue getter")

    create_queue = canonical_code(function_body("CtrlQueue::CreateNativeContext", QUEUE_CODE))
    destroy_queue = canonical_code(function_body("CtrlQueue::DestroyNativeContext", QUEUE_CODE))
    create_required = (
        "BOOLEANsubmitted=FALSE;",
        "SubmitNativeSynchronousLocked(vbuf,&releaseBuffer,&submitted)",
        "VioGpuValidatePlainControlResponse(",
        "VIOGPU_HOST_CONTEXT_RESULTresult=VioGpuHostContextUnknown;",
        "if(output->Validation==VioGpuHostResponseNotSubmitted){result=VioGpuHostContextNotSubmitted;}",
        "elseif(output->Validation==VioGpuHostResponseConfirmed){result=VioGpuHostContextConfirmed;}",
        "elseif(output->Validation==VioGpuHostResponseRejected){result=VioGpuHostContextRejected;}",
        "else{PoisonNativeSynchronousRequests();}",
        "returnresult;",
    )
    if any(create_queue.count(fragment) != 1 for fragment in create_required):
        fail("Host context create must map each focused response classification to one ownership outcome")
    if create_queue.find("VioGpuHostContextUnknown") > create_queue.find("VioGpuValidatePlainControlResponse("):
        fail("Host context create must default to Unknown before interpreting focused validation")

    destroy_required = (
        "BOOLEANsubmitted=FALSE;",
        "SubmitNativeSynchronousLocked(vbuf,&releaseBuffer,&submitted)",
        "VIOGPU_HOST_CONTEXT_RESULTresult=VioGpuHostContextUnknown;",
        "if(!submitted){result=VioGpuHostContextNotSubmitted;}",
        "result=VioGpuHostContextConfirmed;",
        "returnresult;",
    )
    if any(destroy_queue.count(fragment) != 1 for fragment in destroy_required):
        fail("Host context destroy must classify NotSubmitted, Confirmed, and Unknown separately")
    if destroy_queue.find("VioGpuHostContextUnknown") > destroy_queue.find("if(!submitted)"):
        fail("Host context destroy must default to Unknown before interpreting completion")
    if destroy_queue.find("if(!submitted)") > destroy_queue.find(
        "elseif(completed&&vbuf->response_size==sizeof(GPU_CTRL_HDR))"
    ):
        fail("Host context destroy must classify non-submission before any response")

    destroy_rejected = (
        "elseif(IsPlainControlErrorResponse(response)&&"
        "response->type==VIRTIO_GPU_RESP_ERR_INVALID_CONTEXT_ID)"
        "{result=VioGpuHostContextRejected;}"
    )
    if destroy_queue.count(destroy_rejected) != 1:
        fail("Host destroy may classify Rejected only from exact INVALID_CONTEXT_ID acknowledgement")
    if destroy_queue.count("VioGpuHostContextRejected") != 1:
        fail("Host destroy must leave every other submitted non-success response Unknown")

    wire_requirements = (
        "#defineVIRTIO_GPU_MAP_INFO_RESPONSE_WIRE_SIZE32",
        "VioGpuValidateMapInfoResponse(",
        "map_info!=VIRTIO_GPU_MAP_CACHE_CACHED||map_padding!=0",
        "#defineMSM_PIPE_3D00x10",
        "#defineMSM_PARAM_VA_START0x0eU",
        "#defineMSM_PARAM_VA_SIZE0x0fU",
        "#defineDRM_IOCTL_MSM_GET_PARAM0xc0186440",
        "#defineMSM_SUBMITQUEUE_ALLOW_PREEMPT0x00000001",
        "#defineDRM_IOCTL_MSM_SUBMITQUEUE_NEW0xc00c644aU",
        "#defineDRM_IOCTL_MSM_SUBMITQUEUE_CLOSE0x4004644bU",
        "VIOGPU_WIRE_ASSERT_SIZE(drm_msm_param,24);",
        "VIOGPU_WIRE_ASSERT_SIZE(msm_ccmd_ioctl_simple_get_param_req,44);",
        "VIOGPU_WIRE_ASSERT_SIZE(msm_ccmd_ioctl_simple_get_param_rsp,32);",
        "VIOGPU_WIRE_ASSERT_OFFSET(msm_ccmd_ioctl_simple_get_param_rsp,ret,4);",
        "VIOGPU_WIRE_ASSERT_OFFSET(msm_ccmd_ioctl_simple_get_param_rsp,param,8);",
        "VIOGPU_WIRE_ASSERT_SIZE(drm_msm_submitqueue,12);",
        "VIOGPU_WIRE_ASSERT_OFFSET(drm_msm_submitqueue,flags,0);",
        "VIOGPU_WIRE_ASSERT_OFFSET(drm_msm_submitqueue,prio,4);",
        "VIOGPU_WIRE_ASSERT_OFFSET(drm_msm_submitqueue,id,8);",
        "VIOGPU_WIRE_ASSERT_SIZE(msm_ccmd_ioctl_simple_submitqueue_new_req,32);",
        "VIOGPU_WIRE_ASSERT_OFFSET(msm_ccmd_ioctl_simple_submitqueue_new_req,ioctl_cmd,16);",
        "VIOGPU_WIRE_ASSERT_OFFSET(msm_ccmd_ioctl_simple_submitqueue_new_req,submitqueue,20);",
        "VIOGPU_WIRE_ASSERT_SIZE(msm_ccmd_ioctl_simple_submitqueue_new_rsp,20);",
        "VIOGPU_WIRE_ASSERT_OFFSET(msm_ccmd_ioctl_simple_submitqueue_new_rsp,ret,4);",
        "VIOGPU_WIRE_ASSERT_OFFSET(msm_ccmd_ioctl_simple_submitqueue_new_rsp,submitqueue,8);",
        "VIOGPU_WIRE_ASSERT_SIZE(msm_ccmd_ioctl_simple_submitqueue_close_req,24);",
        "VIOGPU_WIRE_ASSERT_OFFSET(msm_ccmd_ioctl_simple_submitqueue_close_req,ioctl_cmd,16);",
        "VIOGPU_WIRE_ASSERT_OFFSET(msm_ccmd_ioctl_simple_submitqueue_close_req,queue_id,20);",
        "VIOGPU_WIRE_ASSERT_SIZE(msm_ccmd_ioctl_simple_submitqueue_close_rsp,8);",
        "VIOGPU_WIRE_ASSERT_OFFSET(msm_ccmd_ioctl_simple_submitqueue_close_rsp,ret,4);",
    )
    for fragment in wire_requirements:
        if wire_header.count(fragment) != 1:
            fail(f"native GET_PARAM wire contract is missing its exact ABI assertion: {fragment}")

    create_blob = canonical_code(function_body("CtrlQueue::CreateNativeControlBlob", QUEUE_CODE))
    for fragment in (
        "command->hdr.type=VIRTIO_GPU_CMD_RESOURCE_CREATE_BLOB;",
        "command->hdr.ctx_id=context_id;",
        "command->resource_id=resource_id;",
        "command->blob_mem=VIRTIO_GPU_BLOB_MEM_HOST3D;",
        "command->blob_flags=VIRTIO_GPU_BLOB_FLAG_USE_MAPPABLE;",
        "command->blob_id=0;",
        "command->size=VIOGPU_NATIVE_CONTROL_BLOB_SIZE;",
    ):
        if create_blob.count(fragment) != 1:
            fail(f"control blob create must use the exact blob-0 HOST3D contract: {fragment}")

    map_blob = canonical_code(function_body("CtrlQueue::MapNativeControlBlob", QUEUE_CODE))
    for fragment in (
        "command->offset=offset;",
        "VIOGPU_NATIVE_MAP_RESPONSE_DIAGNOSTICcaptured={};",
        "captured.ResponseSize=vbuf->response_size;",
        "captured.MapInfo=response->map_info;",
        "captured.MapPadding=response->padding;",
        "captured.Validation=VioGpuValidateMapInfoResponse(",
        "if(captured.Validation==VioGpuHostResponseNotSubmitted){result=VioGpuHostContextNotSubmitted;}",
        "elseif(captured.Validation==VioGpuHostResponseConfirmed){result=VioGpuHostContextConfirmed;}",
        "elseif(captured.Validation==VioGpuHostResponseRejected){result=VioGpuHostContextRejected;}",
        "elseif(completed){PoisonNativeSynchronousRequests();}",
    ):
        if map_blob.count(fragment) != 1:
            fail(f"control blob map must retain and classify its complete host response: {fragment}")
    if map_blob.count("RtlCopyMemory(&m_LastNativeMapResponseDiagnostic,&captured,sizeof(m_LastNativeMapResponseDiagnostic));") != 2:
        fail("control blob map must initialize and publish one complete diagnostic snapshot")
    if map_blob.find("captured.Validation=VioGpuValidateMapInfoResponse(") < map_blob.find(
        "SubmitNativeSynchronousLocked(vbuf,&releaseBuffer,&submitted)"
    ):
        fail("control blob map must validate the response only after synchronous completion")

    resource_header = canonical_code(RESOURCE_HEADER_CODE)
    for fragment in ("ULONGmap_info;ULONGpadding;}GPU_RESP_MAP_INFO",):
        if resource_header.count(fragment) != 1:
            fail(f"control blob map response must retain its reserved response word: {fragment}")

    native_header = canonical_code(VIOGPU_HEADER_CODE)
    for field in (
        "UINTControlResourceId;",
        "ULONGLONGControlBarOffset;",
        "PVOIDControlAddress;",
        "ULONGControlBlobSize;",
        "ULONGLastControlSeqno;",
        "BOOLEANControlResourceCreated;",
        "BOOLEANControlMapped;",
        "BOOLEANSubmitQueueCreated;",
    ):
        if native_header.count(field) != 1:
            fail(f"native owner must retain one control-resource field: {field}")
    if native_header.count("VIOGPU_NATIVE_MAP_RESPONSE_DIAGNOSTIC") != 1:
        fail("native map diagnostics must be declared once on the DOD recorder surface")
    if native_header.count("UINTm_NextNativeResourceId;") != 1:
        fail("native control resources must use one adapter-owned high-range allocator")

    if resource_header.count("#defineVIOGPU_NATIVE_RESOURCE_ID_START0x80000000") != 1:
        fail("VirtIO resource IDs must define one exact low/high namespace boundary")
    idr_header = canonical_code(IDR_HEADER_CODE)
    for fragment in ("BOOLEANInit(_In_ULONGstart,_In_ULONGend);", "ULONGm_endId;"):
        if idr_header.count(fragment) != 1:
            fail(f"legacy resource ID allocator must retain its exclusive upper bound: {fragment}")
    idr_init = canonical_code(function_body("VioGpuIdr::Init", IDR_CODE))
    for fragment in (
        "if(start==0||start>=end){returnFALSE;}",
        "m_nextId=start;",
        "m_endId=end;",
    ):
        if idr_init.count(fragment) != 1:
            fail(f"legacy resource ID initialization must validate and publish its bounded range: {fragment}")
    idr_get = canonical_code(function_body("VioGpuIdr::GetId", IDR_CODE))
    idr_get_sequence = (
        idr_get.find("KeAcquireSpinLock(&m_lock,&oldIrql);"),
        idr_get.find("if(m_nextId!=0&&m_nextId<m_endId)"),
        idr_get.find("id=m_nextId++;"),
        idr_get.find("elseif(m_endId!=0&&!IsListEmpty(&m_freeList))"),
        idr_get.find("KeReleaseSpinLock(&m_lock,oldIrql);"),
    )
    if min(idr_get_sequence) < 0 or list(idr_get_sequence) != sorted(idr_get_sequence):
        fail("legacy resource ID allocation must increment under lock and stop before the native high range")
    # The host can hold a released ID reserved while Android still reads its
    # buffer; recycling before the fresh range is spent collides with it.
    if idr_get.count("elseif(m_nextId!=0&&m_nextId<m_endId)") != 0:
        fail("legacy resource ID allocation must prefer never-used IDs over recycled ones")
    if "ExInterlocked" in IDR_CODE:
        fail("legacy resource ID list and sequential counter must use one shared locking domain")
    native_resource_allocator = canonical_code(
        function_body("VioGpuAdapter::AllocateNativeResourceIdLocked", VIOGPU_CODE)
    )
    for fragment in (
        "UINTresourceId=m_NextNativeResourceId;",
        "if(resourceId<VIOGPU_NATIVE_RESOURCE_ID_START||resourceId==MAXUINT){return0;}",
        "++m_NextNativeResourceId;",
    ):
        if native_resource_allocator.count(fragment) != 1:
            fail(f"native resource ID allocation must remain inside the reserved high range: {fragment}")
    if canonical_code(VIOGPU_CODE).count("m_NextNativeResourceId=VIOGPU_NATIVE_RESOURCE_ID_START;") != 1:
        fail("native resource ID allocation must begin exactly at the reserved high-range boundary")
    native_context_allocator = canonical_code(
        function_body("VioGpuAdapter::AllocateNativeContextIdLocked", VIOGPU_CODE)
    )
    if native_context_allocator.count("if(contextId==0||contextId==MAXUINT){return0;}") != 1:
        fail("native context ID allocation must reject the exhausted MAXUINT sentinel before incrementing")

    seed = canonical_code(
        function_body_with_parameters(
            "VioGpuSeedNativeControlResponse",
            "_In_ VioGpuAdapter *adapter, _Inout_ VIOGPU_NATIVE_CONTEXT_OWNER *owner, _In_ ULONG sequence, "
            "_In_ ULONG responseSize, _Inout_opt_ PVIOGPU_NATIVE_CONTEXT_PARAMETER_DIAGNOSTIC diagnostic = NULL",
            VIOGPU_CODE,
        )
    )
    copy = canonical_code(
        function_body_with_parameters(
            "VioGpuCopyNativeControlResponse",
            "_In_ VioGpuAdapter *adapter, _In_ const VIOGPU_NATIVE_CONTEXT_OWNER *owner, _In_ ULONG sequence, "
            "_Out_ PVOID response, _In_ ULONG responseSize, "
            "_Inout_opt_ PVIOGPU_NATIVE_CONTEXT_PARAMETER_DIAGNOSTIC diagnostic = NULL",
            VIOGPU_CODE,
        )
    )
    consume = canonical_code(
        function_body_with_parameters(
            "VioGpuConsumeNativeControlResponse",
            "_In_ VioGpuAdapter *adapter, _In_ const VIOGPU_NATIVE_CONTEXT_OWNER *owner, _In_ ULONG sequence, "
            "_In_ ULONG parameter, _Out_ PULONGLONG value, "
            "_Inout_opt_ PVIOGPU_NATIVE_CONTEXT_PARAMETER_DIAGNOSTIC diagnostic = NULL",
            VIOGPU_CODE,
        )
    )
    faults_clear = canonical_code(
        function_body_with_parameters(
            "VioGpuNativeControlFaultsClear",
            "_In_ VioGpuAdapter *adapter, _In_ const VIOGPU_NATIVE_CONTEXT_OWNER *owner",
            VIOGPU_CODE,
        )
    )
    for owner, body in (("seed", seed), ("copy", copy), ("fault snapshot", faults_clear)):
        if body.count("VioGpuResolveNativeControlWindow(owner,") != 1:
            fail(f"native response {owner} must resolve exactly one mapped host-visible BAR window")
        if "KeWaitForSingleObject" in body or "SubmitNativeControl" in body or "PAGED_CODE" in body:
            fail(f"native response {owner} must remain non-waiting and nonpageable")
    for bulk_clear in ("RtlZeroMemory(", "RtlFillMemory(", "memset("):
        if bulk_clear in seed:
            fail("native response seed must not use bulk memory operations on the mapped BAR window")
    for fragment in (
        "(responseSize&(sizeof(ULONG)-1))!=0",
        "(reinterpret_cast<ULONG_PTR>(response)&(sizeof(ULONG)-1))!=0",
        "volatileULONG*responseWords=reinterpret_cast<volatileULONG*>(response);",
        "ULONGresponseWordCount=responseSize/sizeof(ULONG);",
        "for(ULONGwordIndex=0;wordIndex<responseWordCount;++wordIndex){VioGpuWriteSharedU32(&responseWords[wordIndex],0);}",
    ):
        if seed.count(fragment) != 1:
            fail(f"native response seed must use aligned volatile 32-bit BAR writes: {fragment}")
    seed_order = (
        seed.find("for(ULONGwordIndex=0;wordIndex<responseWordCount;++wordIndex)"),
        seed.find("VioGpuWriteSharedU32(reinterpret_cast<volatileULONG*>(&responseHeader->ret),MAXLONG);"),
        seed.find("VioGpuWriteSharedU32(reinterpret_cast<volatileULONG*>(&responseHeader->hdr.len),responseSize);"),
    )
    if min(seed_order) < 0 or list(seed_order) != sorted(seed_order):
        fail("native response seed must install an invalid return sentinel before publishing the exact length")
    if re.search(r"(?:RtlCopyMemory|RtlMoveMemory|memcpy|memmove)\([^;]*,sharedResponse[^;]*\)", copy):
        fail("native response copy must not use a bulk read from the mapped BAR window")
    for fragment in (
        "(responseSize&(sizeof(ULONG)-1))!=0",
        "(reinterpret_cast<ULONG_PTR>(response)&(sizeof(ULONG)-1))!=0",
        "(reinterpret_cast<ULONG_PTR>(sharedResponse)&(sizeof(ULONG)-1))!=0",
        "volatileconstULONG*sharedResponseWords=reinterpret_cast<volatileconstULONG*>(sharedResponse);",
        "PULONGresponseWords=static_cast<PULONG>(response);",
        "ULONGresponseWordCount=responseSize/sizeof(ULONG);",
        "for(ULONGwordIndex=0;wordIndex<responseWordCount;++wordIndex){responseWords[wordIndex]=VioGpuReadSharedU32(&sharedResponseWords[wordIndex]);}",
    ):
        if copy.count(fragment) != 1:
            fail(f"native response copy must use aligned scalar 32-bit BAR reads: {fragment}")
    copy_sequence = (
        copy.find("(responseSize&(sizeof(ULONG)-1))!=0"),
        copy.find("(reinterpret_cast<ULONG_PTR>(response)&(sizeof(ULONG)-1))!=0"),
        copy.find("RtlZeroMemory(response,responseSize);"),
        copy.find("(reinterpret_cast<ULONG_PTR>(sharedResponse)&(sizeof(ULONG)-1))!=0"),
        copy.find("ULONGsharedSeqno=VioGpuReadSharedU32(&shmem->base.seqno);"),
        copy.find("if(responseSize>responseCapacity)"),
        copy.find("if(sharedSeqno!=sequence)"),
        copy.find("KeMemoryBarrier();"),
        copy.find("volatileconstULONG*sharedResponseWords=reinterpret_cast<volatileconstULONG*>(sharedResponse);"),
        copy.find("PULONGresponseWords=static_cast<PULONG>(response);"),
        copy.find("ULONGresponseWordCount=responseSize/sizeof(ULONG);"),
        copy.find("for(ULONGwordIndex=0;wordIndex<responseWordCount;++wordIndex){responseWords[wordIndex]=VioGpuReadSharedU32(&sharedResponseWords[wordIndex]);}"),
        copy.find("if(responseHeader->len!=responseSize)"),
    )
    if min(copy_sequence) < 0 or list(copy_sequence) != sorted(copy_sequence):
        fail("native response copy must acquire seqno before copying and validating the response")
    # The fault counters are this context's GPU fault status, not response
    # framing: rejecting a reply because of them made a faulted context's
    # teardown impossible and poisoned the shared synchronous queue.
    if "sharedAsyncError!=0" in copy or "sharedGlobalFaults!=0" in copy:
        fail("native response copy must not treat context fault counters as a malformed response")
    for fragment in (
        "VioGpuReadSharedU32(&shmem->async_error)==0",
        "VioGpuReadSharedU32(&shmem->global_faults)==0",
    ):
        if faults_clear.count(fragment) != 1:
            fail(f"native fault snapshot must validate its mapped control state: {fragment}")

    resolve = canonical_code(function_body("VioGpuResolveNativeControlWindow", VIOGPU_CODE))
    for fragment in (
        "owner->ControlAddress==NULL",
        "(owner->ControlBarOffset&(PAGE_SIZE-1))!=0",
        "PUCHARblob=static_cast<PUCHAR>(owner->ControlAddress);",
    ):
        if resolve.count(fragment) != 1:
            fail(f"control responses must stay inside the assigned host-visible BAR slot: {fragment}")

    shared_read = canonical_code(
        function_body_with_parameters(
            "VioGpuReadSharedU32", "_In_ const volatile ULONG *value", VIOGPU_CODE
        )
    )
    shared_write = canonical_code(
        function_body_with_parameters(
            "VioGpuWriteSharedU32", "_Out_ volatile ULONG *value, _In_ ULONG newValue", VIOGPU_CODE
        )
    )
    if "Interlocked" in shared_read or "Interlocked" in shared_write or "Interlocked" in seed:
        fail("native control BAR accesses must not issue ARM64 exclusive atomic operations")
    if shared_read != "ULONGresult=*value;KeMemoryBarrier();returnresult;":
        fail("native control BAR reads must use one volatile load followed by an ordering barrier")
    if shared_write != "KeMemoryBarrier();*value=newValue;KeMemoryBarrier();":
        fail("native control BAR writes must bracket one volatile store with ordering barriers")

    query_param = canonical_code(function_body("VioGpuAdapter::QueryNativeContextParameterLocked", VIOGPU_CODE))
    query_sequence = (
        query_param.find(
            "VioGpuSeedNativeControlResponse(this,owner,sequence,sizeof(MSM_CCMD_IOCTL_SIMPLE_GET_PARAM_RSP),&diagnostic)"
        ),
        query_param.find(
            "m_CtrlQueue.SubmitNativeControl(owner->ContextId,&request,sizeof(request),&diagnostic)"
        ),
        query_param.find("VioGpuConsumeNativeControlResponse(this,owner,sequence,parameter,value,&diagnostic)"),
    )
    if min(query_sequence) < 0 or list(query_sequence) != sorted(query_sequence):
        fail("GET_PARAM must seed the BAR response before submit and consume it only after VirtIO completion")
    if query_param.count("m_CtrlQueue.PoisonSynchronousRequests();") != 2:
        fail("GET_PARAM must poison malformed shared-memory state")
    for fragment in (
        "request.hdr.cmd=MSM_CCMD_IOCTL_SIMPLE;",
        "request.hdr.len=sizeof(request);",
        "request.hdr.seqno=sequence;",
        "request.hdr.rsp_off=0;",
        "request.ioctl_cmd=DRM_IOCTL_MSM_GET_PARAM;",
        "request.param.pipe=MSM_PIPE_3D0;",
        "request.param.param=parameter;",
    ):
        if query_param.count(fragment) != 1:
            fail(f"GET_PARAM request must use its exact 44-byte IOCTL_SIMPLE encoding: {fragment}")

    create_queue = canonical_code(
        function_body_with_parameters(
            "VioGpuAdapter::CreateNativeSubmitQueueLocked",
            "_Inout_ VIOGPU_NATIVE_CONTEXT_OWNER *owner, _Out_ PUINT queueId",
            VIOGPU_CODE,
        )
    )
    close_queue = canonical_code(
        function_body_with_parameters(
            "VioGpuAdapter::CloseNativeSubmitQueueLocked",
            "_Inout_ VIOGPU_NATIVE_CONTEXT_OWNER *owner",
            VIOGPU_CODE,
        )
    )
    new_request = (
        "MSM_CCMD_IOCTL_SIMPLE_SUBMITQUEUE_NEW_REQrequest={};",
        "request.hdr.cmd=MSM_CCMD_IOCTL_SIMPLE;",
        "request.hdr.len=sizeof(request);",
        "request.hdr.seqno=sequence;",
        "request.hdr.rsp_off=0;",
        "request.ioctl_cmd=DRM_IOCTL_MSM_SUBMITQUEUE_NEW;",
    )
    for fragment in new_request:
        if create_queue.count(fragment) != 1:
            fail(f"submitqueue NEW must use its exact 32-byte IOCTL_SIMPLE request: {fragment}")
    new_sequence = (
        create_queue.find(
            "VioGpuSeedNativeControlResponse(this,owner,sequence,sizeof(MSM_CCMD_IOCTL_SIMPLE_SUBMITQUEUE_NEW_RSP))"
        ),
        create_queue.find("owner->LastControlSeqno=sequence;"),
        create_queue.find("m_CtrlQueue.SubmitNativeControl(owner->ContextId,&request,sizeof(request))"),
        create_queue.find(
            "VioGpuCopyNativeControlResponse(this,owner,sequence,&response,sizeof(response))"
        ),
    )
    if min(new_sequence) < 0 or list(new_sequence) != sorted(new_sequence):
        fail("submitqueue NEW must release the response lease before VirtIO submit and reacquire it after completion")
    if create_queue.count("if(response.ret!=0){returnVioGpuHostContextRejected;}") != 1:
        fail("submitqueue NEW must classify only a complete nonzero return as rejected")
    response_shape = "response.submitqueue.flags!=0||response.submitqueue.prio!=0||response.submitqueue.id==0"
    if create_queue.count(response_shape) != 1:
        fail("submitqueue NEW must accept only flags=0, prio=0, and a nonzero returned queue id")
    ret_check = create_queue.find("if(response.ret!=0){returnVioGpuHostContextRejected;}")
    shape_check = create_queue.find(response_shape)
    publish_id = create_queue.find("owner->SubmitQueueId=response.submitqueue.id;")
    publish_created = create_queue.find("owner->SubmitQueueCreated=TRUE;")
    publish_output = create_queue.find("*queueId=owner->SubmitQueueId;")
    if min(ret_check, shape_check, publish_id, publish_created, publish_output) < 0 or not (
        ret_check < shape_check < publish_id < publish_created < publish_output
    ):
        fail("submitqueue NEW must publish ownership only after ret and returned-shape validation")

    close_request = (
        "MSM_CCMD_IOCTL_SIMPLE_SUBMITQUEUE_CLOSE_REQrequest={};",
        "request.hdr.cmd=MSM_CCMD_IOCTL_SIMPLE;",
        "request.hdr.len=sizeof(request);",
        "request.hdr.seqno=sequence;",
        "request.hdr.rsp_off=0;",
        "request.ioctl_cmd=DRM_IOCTL_MSM_SUBMITQUEUE_CLOSE;",
        "request.queue_id=owner->SubmitQueueId;",
    )
    for fragment in close_request:
        if close_queue.count(fragment) != 1:
            fail(f"submitqueue CLOSE must use its exact 24-byte request and owner queue id: {fragment}")
    close_sequence = (
        close_queue.find(
            "VioGpuSeedNativeControlResponse(this,owner,sequence,sizeof(MSM_CCMD_IOCTL_SIMPLE_SUBMITQUEUE_CLOSE_RSP),&closeDiagnostic)"
        ),
        close_queue.find("owner->LastControlSeqno=sequence;"),
        close_queue.find("m_CtrlQueue.SubmitNativeControl(owner->ContextId,&request,sizeof(request))"),
        close_queue.find(
            "VioGpuCopyNativeControlResponse(this,owner,sequence,&response,sizeof(response),&closeDiagnostic)"
        ),
    )
    if min(close_sequence) < 0 or list(close_sequence) != sorted(close_sequence):
        fail("submitqueue CLOSE must release the response lease before VirtIO submit and reacquire it after completion")
    # Neither close failure is queue-wide.  SubmitNativeControl has already
    # confirmed the shared virtqueue transaction, and the reply is read from
    # this owner's own control window, so an unreadable reply or a nonzero Host
    # ret says nothing about shared request/response framing.  Poisoning there
    # was observed on device to block every later context teardown until the
    # device restarts, so the close path must fail only this context.
    close_guard_start = close_queue.find("if(!copied||response.ret!=0){")
    if close_guard_start < 0:
        fail("submitqueue CLOSE must treat an unreadable reply and a nonzero Host return alike")
    close_guard_end = close_queue.find("returnVioGpuHostContextUnknown;}", close_guard_start)
    if close_guard_end < 0:
        fail("submitqueue CLOSE must retain ownership on any incomplete response")
    close_guard_body = close_queue[close_guard_start:close_guard_end]
    if "PoisonSynchronousRequests" in close_guard_body:
        fail("a submitqueue CLOSE failure must not poison the shared synchronous queue")
    if "RecordNativeSubmitQueueCloseDiagnostic(owner->SubmitQueueId,response.ret,VioGpuSubmitQueueCloseStageCopy,closeDiagnostic.CopyResult)" not in close_guard_body:
        fail("a submitqueue CLOSE failure must persist the Host result and the copy result")
    # The seed leg is scoped to the owner's window exactly like the copy leg,
    # so the whole close path must be free of shared-queue poisoning.
    seed_guard_start = close_queue.find("if(!VioGpuSeedNativeControlResponse(")
    if seed_guard_start < 0:
        fail("submitqueue CLOSE must seed its response lease before submitting")
    seed_guard_end = close_queue.find("returnVioGpuHostContextUnknown;}", seed_guard_start)
    if seed_guard_end < 0:
        fail("submitqueue CLOSE must retain ownership when seeding fails")
    seed_guard = close_queue[seed_guard_start:seed_guard_end]
    if "RecordNativeSubmitQueueCloseDiagnostic(owner->SubmitQueueId,0,VioGpuSubmitQueueCloseStageSeed,closeDiagnostic.SeedResult)" not in seed_guard:
        fail("a submitqueue CLOSE seed failure must persist its seed result")
    if close_queue.count("m_CtrlQueue.PoisonSynchronousRequests();") != 0:
        fail("no submitqueue CLOSE failure may poison the shared synchronous queue")
    clear_created = close_queue.find("owner->SubmitQueueCreated=FALSE;")
    clear_id = close_queue.find("owner->SubmitQueueId=0;")
    if min(close_guard_end, clear_created, clear_id) < 0 or not close_guard_end < clear_created < clear_id:
        fail("submitqueue CLOSE must clear ownership only after successful response validation")

    create = canonical_code(function_body("VioGpuAdapter::CreateNativeContext", VIOGPU_CODE))
    registry_insert = create.find("InsertTailList(&m_NativeContextRegistry,&owner->AdapterLink);")
    host_create = create.find("m_CtrlQueue.CreateNativeContext(contextId)")
    if registry_insert < 0 or host_create < 0 or registry_insert > host_create:
        fail("adapter must record Creating Host ownership before submitting CTX_CREATE")
    if create.count("owner->State=VioGpuNativeContextOwnerCreating;") != 1 or create.count(
        "owner->State=VioGpuNativeContextOwnerLive;"
    ) != 1:
        fail("adapter create must publish one Creating-to-Live Host-owner transition")
    creation_sequence = (
        create.find("m_CtrlQueue.CreateNativeContext(contextId)"),
        create.find("m_CtrlQueue.CreateNativeControlBlob(contextId,resourceId)"),
        create.find("AllocateNativeControlSlotLocked(&controlOffset,&controlAddress)"),
        create.find("owner->ControlBarOffset=controlOffset;"),
        create.find("m_CtrlQueue.MapNativeControlBlob(resourceId,controlOffset)"),
        create.find("m_CtrlQueue.GetLastNativeMapResponseDiagnostic(&mapResponse)"),
        create.find("m_pVioGpuDod->RecordNativeContextMapResponseDiagnostic(&mapResponse)"),
        create.find("owner->ControlMapped=TRUE;"),
        create.find("m_PciResources.MapHostVisibleAddress(controlOffset,VIOGPU_NATIVE_CONTROL_BLOB_SIZE,&controlAddress)"),
        create.find("m_PciResources.QueryHostVisibleMapping(&mappedPhysicalAddress,&mappedRegionOffset,&mappedLength)"),
        create.find("m_pVioGpuDod->RecordNativeContextMapMemoryDiagnostic("),
        create.find("owner->ControlAddress=controlAddress;"),
        create.find("QueryNativeContextParameterLocked(owner,MSM_PARAM_VA_START,&vaStart)"),
        create.find("QueryNativeContextParameterLocked(owner,MSM_PARAM_VA_SIZE,&vaSize)"),
        create.find("CreateNativeSubmitQueueLocked(owner,&submitQueueId)"),
        create.find("context->VaStart=vaStart;"),
        create.find("context->VaSize=vaSize;"),
        create.find("context->SubmitQueueId=submitQueueId;"),
        create.find("context->Registered=TRUE;"),
    )
    if min(creation_sequence) < 0 or list(creation_sequence) != sorted(creation_sequence):
        fail("native create must create/map blob-0, query both VA parameters, then publish the live registration")
    if create.count("m_pVioGpuDod->RecordNativeContextMapMemoryDiagnostic(STATUS_DEVICE_NOT_READY,0,0,hostVisibleBar,controlOffset,FALSE,FALSE);") != 1:
        fail("native create must invalidate stale BAR mapping diagnostics when the host map is rejected")

    map_slot = canonical_code(function_body("VioGpuAdapter::AllocateNativeControlSlotLocked", VIOGPU_CODE))
    for fragment in (
        "*offset=0;",
        "*address=NULL;",
        "regionSize<=VIOGPU_NATIVE_CONTROL_BAR_GUARD_SIZE||regionSize-VIOGPU_NATIVE_CONTROL_BAR_GUARD_SIZE<VIOGPU_NATIVE_CONTROL_BLOB_SIZE",
        "ULONGLONGslotCount=(regionSize-VIOGPU_NATIVE_CONTROL_BAR_GUARD_SIZE)/VIOGPU_NATIVE_CONTROL_BLOB_SIZE;",
        "owner->ControlAddress!=NULL&&owner->ControlBarOffset==candidate",
        "*offset=candidate;",
        "*address=NULL;",
    ):
        if map_slot.count(fragment) != 1:
            fail(f"native control BAR allocator must select one free mapped slot: {fragment}")
    if map_slot.count(
        "ULONGLONGcandidate=VIOGPU_NATIVE_CONTROL_BAR_GUARD_SIZE+slot*VIOGPU_NATIVE_CONTROL_BLOB_SIZE;"
    ) != 1:
        fail("native control BAR allocator must skip crosvm's drm2kgsl base guard")
    if create.count("owner->Registration=NULL;FailNativeContextAtAnyIrql(VioGpuNativeFailSiteControlSlotRetire);") != 1:
        fail("native create must retain every unresolved Host owner until reset")
    va_validation = (
        "vaStart==0||vaSize==0||(vaStart&(PAGE_SIZE-1))!=0||(vaSize&(PAGE_SIZE-1))!=0||"
        "vaStart>MAXULONGLONG-vaSize"
    )
    if create.count(va_validation) != 1:
        fail("native create must reject zero, unaligned, or overflowing Host VA ranges")

    for field in ("VaStart", "VaSize"):
        if native_header.count(f"ULONGLONG{field};") != 2:
            fail(f"native registration and protected snapshot must each retain one Host address-space field: {field}")
        assignments = re.findall(rf"\bcontext\s*->\s*{field}\s*=(?!=)\s*([^;]+);", VIOGPU_SOURCE)
        published_value = "vaStart" if field == "VaStart" else "vaSize"
        if [canonical_code(value) for value in assignments] != ["0", published_value, "0", "0"]:
            fail(f"{field} must have one success-only Host publisher and three lifecycle clears")
        acquire_snapshot = canonical_code(function_body("VioGpuAdapter::AcquireNativeContextSnapshot", VIOGPU_CODE))
        acquire_allocation_snapshot = canonical_code(
            function_body("VioGpuAdapter::AcquireNativeContextSnapshotForAllocation", VIOGPU_CODE)
        )
        if acquire_snapshot.count(f"snapshot->{field}=context->{field};") != 1:
            fail(f"native-context snapshot must copy {field} once under lifecycle protection")
        if acquire_allocation_snapshot.count(f"snapshot->{field}=context->{field};") != 1:
            fail(f"allocation lookup must copy {field} once from its unique matching context")
    if create.count("context->VaStart!=0") != 1 or create.count("context->VaSize!=0") != 1:
        fail("native context creation must reject stale Host address-space state")
    if create.count("context->SubmitQueueId!=0") != 1:
        fail("native context creation must reject stale submit-queue state")
    if native_header.count("UINTSubmitQueueId;") != 3:
        fail("native owner, registration, and protected snapshot must each retain one submit-queue identity")
    submit_queue_assignments = re.findall(r"\bcontext\s*->\s*SubmitQueueId\s*=(?!=)\s*([^;]+);", VIOGPU_SOURCE)
    if [canonical_code(value) for value in submit_queue_assignments] != ["0", "submitQueueId", "0", "0"]:
        fail("SubmitQueueId must have one success-only publisher and three lifecycle clears")
    for snapshot_function in ("VioGpuAdapter::AcquireNativeContextSnapshot", "VioGpuAdapter::AcquireNativeContextSnapshotForAllocation"):
        snapshot_body = canonical_code(function_body(snapshot_function, VIOGPU_CODE))
        if snapshot_body.count("snapshot->SubmitQueueId=context->SubmitQueueId;") != 1:
            fail("native snapshots must copy the submit-queue identity under lifecycle protection")

    released = canonical_code(function_body("VioGpuAdapter::IsNativeContextReleased", VIOGPU_CODE))
    if released.count("context->VaStart==0") != 1 or released.count("context->VaSize==0") != 1:
        fail("native context release proof must require both Host address-space fields to be cleared")
    if released.count("context->SubmitQueueId==0") != 1:
        fail("native context release proof must require submit-queue identity to be cleared")

    destroy = canonical_code(function_body("VioGpuAdapter::DestroyNativeContext", VIOGPU_CODE))
    for fragment in (
        "BOOLEANliveContext=objectState==VioGpuNativeContextLive&&context->Adapter==this&&context->Registered&&",
        "BOOLEANretryingDestroy=objectState==VioGpuNativeContextDestroying&&context->Adapter==this&&",
        "!context->Registered&&owner!=NULL&&owner->Registration==context&&",
        "owner->State==VioGpuNativeContextOwnerDestroying&&",
        "if(!liveContext&&!retryingDestroy)",
        "if(!retryingDestroy){InterlockedExchange(&context->State,VioGpuNativeContextDestroying);"
        "context->Registered=FALSE;owner->State=VioGpuNativeContextOwnerDestroying;}",
    ):
        if destroy.count(fragment) != 1:
            fail(f"adapter destroy must recognize exactly one retained partial-cleanup retry state: {fragment}")
    mark_destroying = destroy.find("owner->State=VioGpuNativeContextOwnerDestroying;")
    host_destroy = destroy.find("DestroyNativeContextHostObjectsLocked(owner)")
    if mark_destroying < 0 or host_destroy < 0 or mark_destroying > host_destroy:
        fail("adapter must retain and mark Host ownership Destroying before resource/context teardown")

    cleanup = canonical_code(function_body("VioGpuAdapter::DestroyNativeContextHostObjectsLocked", VIOGPU_CODE))
    cleanup_sequence = (
        cleanup.find("CloseNativeSubmitQueueLocked(owner)"),
        cleanup.find("m_CtrlQueue.UnmapNativeControlBlob(owner->ControlResourceId)"),
        cleanup.find("m_PciResources.UnmapHostVisibleAddress(owner->ControlAddress)"),
        cleanup.find("m_CtrlQueue.UnrefNativeResource(owner->ControlResourceId)"),
        cleanup.find("m_CtrlQueue.DestroyNativeContext(owner->ContextId)"),
    )
    if min(cleanup_sequence) < 0 or list(cleanup_sequence) != sorted(cleanup_sequence):
        fail("normal native teardown must close submitqueue, unmap blob and BAR, unref, then destroy the Host context")
    # The Host renderer owns only 64 native contexts. Teardown that stops at the
    # first unconfirmed stage leaks the context itself, and 64 leaks take the GPU
    # down for every client, so each stage is best effort and only an unanswered
    # context destroy may retain ownership.
    if cleanup.count("returnVioGpuHostContextUnknown;") != 2 or cleanup.count(
        "returnVioGpuHostContextConfirmed;"
    ) != 1:
        fail("native teardown must reach the Host context destroy from every cleanup stage")
    destroy_call = cleanup.find("m_CtrlQueue.DestroyNativeContext(owner->ContextId)")
    for stage in (
        "CloseNativeSubmitQueueLocked(owner)",
        "m_CtrlQueue.UnmapNativeControlBlob(owner->ControlResourceId)",
        "m_PciResources.UnmapHostVisibleAddress(owner->ControlAddress)",
        "m_CtrlQueue.UnrefNativeResource(owner->ControlResourceId)",
    ):
        offset = cleanup.find(stage)
        if cleanup.find("returnVioGpuHostContextUnknown;", offset, destroy_call) >= 0:
            fail(f"a cleanup stage must not abandon the Host context destroy: {stage}")

    partial_cleanup_stages = (
        (
            "if(owner->SubmitQueueCreated)",
            "CloseNativeSubmitQueueLocked(owner)",
            "elseif(owner->SubmitQueueId!=0)",
        ),
        (
            "if(owner->ControlMapped)",
            "m_CtrlQueue.UnmapNativeControlBlob(owner->ControlResourceId)",
            "owner->ControlMapped=FALSE;",
        ),
        (
            "if(owner->ControlAddress!=NULL)",
            "m_PciResources.UnmapHostVisibleAddress(owner->ControlAddress)",
            "owner->ControlAddress=NULL;",
        ),
        (
            "if(owner->ControlResourceCreated)",
            "m_CtrlQueue.UnrefNativeResource(owner->ControlResourceId)",
            "owner->ControlResourceCreated=FALSE;",
        ),
        (
            "m_CtrlQueue.DestroyNativeContext(owner->ContextId)",
            "if(result!=VioGpuHostContextConfirmed&&result!=VioGpuHostContextRejected)",
            "owner->ContextId=0;",
        ),
    )
    for guard, operation, completion in partial_cleanup_stages:
        guard_offset = cleanup.find(guard)
        operation_offset = cleanup.find(operation, guard_offset)
        completion_offset = cleanup.find(completion, operation_offset)
        if min(guard_offset, operation_offset, completion_offset) < 0 or not (
            guard_offset <= operation_offset < completion_offset
        ):
            fail(f"partial Native Context cleanup must guard and record each completed stage: {operation}")

    close_queue = canonical_code(function_body("VioGpuAdapter::CloseNativeSubmitQueueLocked", VIOGPU_CODE))
    close_response = close_queue.find("VioGpuCopyNativeControlResponse(")
    close_created = close_queue.find("owner->SubmitQueueCreated=FALSE;", close_response)
    close_id = close_queue.find("owner->SubmitQueueId=0;", close_created)
    if min(close_response, close_created, close_id) < 0 or not close_response < close_created < close_id:
        fail("submit-queue cleanup must retain its stage identity until confirmed completion")

    uncertain_guard = destroy.find(
        "if(destroyResult!=VioGpuHostContextConfirmed&&destroyResult!=VioGpuHostContextRejected)"
    )
    retry_status = destroy.find("status=STATUS_DEVICE_BUSY;", uncertain_guard)
    retry_return = destroy.find("returnstatus;", retry_status)
    retire_owner = destroy.find("RetireNativeContextOwnerLocked(owner);", retry_return)
    clear_registration = destroy.find("context->Adapter=NULL;", retire_owner)
    report_released = destroy.find("*released=TRUE;", clear_registration)
    if min(uncertain_guard, retry_status, retry_return, retire_owner, clear_registration, report_released) < 0 or not (
        uncertain_guard < retry_status < retry_return < retire_owner < clear_registration < report_released
    ):
        fail("adapter destroy must retain uncertain ownership and clear it only after confirmed Host absence")
    if "owner->Registration=NULL;" in destroy:
        fail("retryable Native Context teardown must not detach the retained owner from its registration")


def check_native_context_destroy_diagnostics() -> None:
    expected_stages = {
        "VioGpuNativeContextDestroyEntered": 0x0100,
        "VioGpuNativeContextDestroyRundown": 0x0110,
        "VioGpuNativeContextDestroyBusy": 0x0120,
        "VioGpuNativeContextDestroyAdapter": 0x0130,
        "VioGpuNativeContextDestroyMarked": 0x0140,
        "VioGpuNativeContextDestroyHostBegin": 0x0200,
        "VioGpuNativeContextDestroyHostResult": 0x0210,
        "VioGpuNativeContextDestroyRetired": 0x0300,
        "VioGpuNativeContextDestroyComplete": 0x0FFF,
    }
    observed_stages = {
        name: int(value, 16)
        for name, value in re.findall(
            r"\b(VioGpuNativeContextDestroy[A-Za-z0-9]+)\s*=\s*(0x[0-9A-Fa-f]+)\s*,",
            VIOGPU_HEADER_SOURCE,
        )
    }
    if observed_stages != expected_stages:
        fail(f"native Context destroy diagnostic stage ABI drifted: {observed_stages}")
    if len(set(observed_stages.values())) != len(observed_stages):
        fail("native Context destroy diagnostic stage values must remain unique")
    for stage in expected_stages:
        if len(re.findall(rf"\b{stage}\b", VIOGPU_SOURCE + WDDM_DDI_SOURCE + VIOGPU_HEADER_SOURCE)) < 2:
            fail(f"native Context destroy diagnostic stage is defined but not recorded: {stage}")

    declaration = canonical_code(VIOGPU_HEADER_SOURCE)
    expected_declaration = (
        "VOIDRecordNativeContextDestroyDiagnostic(_In_VIOGPU_NATIVE_CONTEXT_DESTROY_STAGEstage,_In_NTSTATUSstatus,"
        "_In_DWORDdetail,_In_DWORDhostResult,_In_UINTcontextId,_In_DWORDcontextState,_In_DWORDownerState,"
        "_In_BOOLEANreleased,_In_BOOLEANretrying,_In_BOOLEANownerRetained);"
    )
    if declaration.count(expected_declaration) != 1:
        fail("DOD must declare exactly one Native Context destroy diagnostic recorder")
    if declaration.count("KMUTEXm_NativeContextDestroyDiagnosticMutex;") != 1:
        fail("DOD must own exactly one passive Native Context destroy diagnostic mutex")
    if declaration.count("VioGpuNativeContextDestroyDiagnosticSlotCount=64") != 1:
        fail("Native Context destroy diagnostics must retain exactly 64 bounded context slots")

    constructor = canonical_code(function_body("VioGpuDod::VioGpuDod", VIOGPU_SOURCE))
    if constructor.count("KeInitializeMutex(&m_NativeContextDestroyDiagnosticMutex,0);") != 1:
        fail("DOD must initialize the Native Context destroy diagnostic mutex exactly once")

    recorder = canonical_code(function_body("VioGpuDod::RecordNativeContextDestroyDiagnostic", VIOGPU_SOURCE))
    if "IoOpenDeviceRegistryKey(m_pPhysicalDevice,PLUGPLAY_REGKEY_DRIVER,KEY_SET_VALUE,&deviceKey)" not in recorder:
        fail("Native Context destroy diagnostics must persist on the device driver registry key")
    value_suffixes = (
        "Attempt",
        "Status",
        "Detail",
        "HostResult",
        "ContextId",
        "ContextState",
        "OwnerState",
        "Released",
        "Retrying",
        "OwnerRetained",
    )
    for value_suffix in value_suffixes:
        if recorder.count(f'L"{value_suffix}"') != 1:
            fail(f"Native Context destroy diagnostics must write exactly one {value_suffix} slot value")
    for fragment in (
        "DWORDslot=contextId%VioGpuNativeContextDestroyDiagnosticSlotCount;",
        "static_assert(ARRAYSIZE(valueSuffixes)==ARRAYSIZE(values)",
        'RtlUnicodeStringPrintf(&slotValueName,L"NativeContextDestroySlot%02u%ws",slot,valueSuffixes[index])',
        "WriteRegistryDWORD(deviceKey,slotValueName.Buffer,values[index])",
        'RtlUnicodeStringPrintf(&slotStageName,L"NativeContextDestroySlot%02uStage",slot)',
    ):
        if recorder.count(canonical_code(fragment)) != 1:
            fail(f"Native Context destroy diagnostics must use one bounded slot formatter: {fragment}")
    stage_write = recorder.find("WriteRegistryDWORD(deviceKey,slotStageName.Buffer,&stageValue)")
    stage_invalidate = recorder.find("WriteRegistryDWORD(deviceKey,slotStageName.Buffer,&invalidStageValue)")
    payload_write = recorder.find("WriteRegistryDWORD(deviceKey,slotValueName.Buffer,values[index])")
    if (
        min(stage_invalidate, payload_write, stage_write) < 0
        or not stage_invalidate < payload_write < stage_write
        or recorder.count("WriteRegistryDWORD(deviceKey,slotStageName.Buffer,&invalidStageValue)") != 1
        or recorder.count("WriteRegistryDWORD(deviceKey,slotStageName.Buffer,&stageValue)") != 1
    ):
        fail("Native Context destroy slot must invalidate its stage before payload and publish the final stage last")
    if recorder.count("ZwClose(deviceKey)") != 1 or "InterlockedIncrement(&m_NativeContextDestroyAttempt)" not in recorder:
        fail("Native Context destroy diagnostics must close the key and number every attempt")
    require_order(
        recorder,
        (
            "KeWaitForSingleObject(&m_NativeContextDestroyDiagnosticMutex",
            "IoOpenDeviceRegistryKey(m_pPhysicalDevice,PLUGPLAY_REGKEY_DRIVER,KEY_SET_VALUE,&deviceKey)",
            "WriteRegistryDWORD(deviceKey,slotStageName.Buffer,&invalidStageValue)",
            "WriteRegistryDWORD(deviceKey,slotValueName.Buffer,values[index])",
            "WriteRegistryDWORD(deviceKey,slotStageName.Buffer,&stageValue)",
            "ZwClose(deviceKey)",
        ),
        "Native Context destroy registry snapshots must be serialized through the stage commit",
    )
    diagnostic_release = "KeReleaseMutex(&m_NativeContextDestroyDiagnosticMutex,FALSE)"
    open_key = recorder.find(
        "IoOpenDeviceRegistryKey(m_pPhysicalDevice,PLUGPLAY_REGKEY_DRIVER,KEY_SET_VALUE,&deviceKey)"
    )
    failure_release = recorder.find(diagnostic_release, open_key)
    close_key = recorder.find("ZwClose(deviceKey)")
    success_release = recorder.find(diagnostic_release, close_key)
    if (
        recorder.count(diagnostic_release) != 2
        or min(open_key, failure_release, stage_write, close_key, success_release) < 0
        or not open_key < failure_release < stage_write < close_key < success_release
    ):
        fail("Native Context destroy diagnostics must release serialization after open failure and registry close")
    if (
        "DWORDcontextIdValue=contextId;" not in recorder
        or recorder.count("&contextIdValue") != 1
        or re.search(r"&contextId(?:,|\})", recorder)
    ):
        fail("Native Context destroy diagnostics must convert UINT context IDs to a DWORD registry value")

    destroy = canonical_code(function_body("VioGpuAdapter::DestroyNativeContext", VIOGPU_CODE))
    require_order(
        destroy,
        (
            "KeAcquireSpinLock(&context->BindingLock,&diagnosticIrql)",
            "initialContextId=context->ContextId;",
            "initialContextState=static_cast<DWORD>(InterlockedCompareExchange(&context->State",
            "initialOwnerState=static_cast<DWORD>(context->Owner->State);",
            "KeReleaseSpinLock(&context->BindingLock,diagnosticIrql)",
            "RecordNativeContextDestroyDiagnostic(VioGpuNativeContextDestroyEntered",
            "WaitNativeContextLifecycle()",
            "RecordNativeContextDestroyDiagnostic(VioGpuNativeContextDestroyRundown",
        ),
        "adapter destroy must snapshot early ownership under the binding lock before diagnostics",
    )
    for fragment in (
        "VioGpuNativeContextDestroyEntered,STATUS_PENDING,0,VioGpuHostContextUnknown,initialContextId,"
        "initialContextState,initialOwnerState,FALSE,FALSE,initialOwnerRetained",
        "VioGpuNativeContextDestroyRundown,status,0,VioGpuHostContextUnknown,initialContextId,"
        "initialContextState,initialOwnerState,FALSE,FALSE,initialOwnerRetained",
    ):
        if fragment not in destroy:
            fail("adapter early destroy diagnostics must use only the locked scalar snapshot")
    for fragment in (
        "RecordNativeContextDestroyDiagnostic(VioGpuNativeContextDestroyEntered",
        "RecordNativeContextDestroyDiagnostic(VioGpuNativeContextDestroyMarked",
        "RecordNativeContextDestroyDiagnostic(VioGpuNativeContextDestroyHostBegin",
        "RecordNativeContextDestroyDiagnostic(VioGpuNativeContextDestroyHostResult",
        "RecordNativeContextDestroyDiagnostic(VioGpuNativeContextDestroyRetired",
        "RecordNativeContextDestroyDiagnostic(VioGpuNativeContextDestroyComplete",
        "retryingDestroy",
        "static_cast<DWORD>(destroyResult)",
        "ownerRetained",
        "*released=TRUE;",
    ):
        if fragment not in destroy:
            fail(f"adapter destroy diagnostic is missing required ownership evidence: {fragment}")
    destroy_sequence_start = destroy.find(
        "RecordNativeContextDestroyDiagnostic(VioGpuNativeContextDestroyMarked"
    )
    if destroy_sequence_start < 0:
        fail("adapter destroy diagnostics are missing the mark stage")
    require_order(
        destroy[destroy_sequence_start:],
        (
            "RecordNativeContextDestroyDiagnostic(VioGpuNativeContextDestroyMarked",
            "RecordNativeContextDestroyDiagnostic(VioGpuNativeContextDestroyHostBegin",
            "RecordNativeContextDestroyDiagnostic(VioGpuNativeContextDestroyHostResult",
            "RetireNativeContextOwnerLocked(owner);",
            "RecordNativeContextDestroyDiagnostic(VioGpuNativeContextDestroyRetired",
            "RecordNativeContextDestroyDiagnostic(VioGpuNativeContextDestroyComplete",
        ),
        "adapter destroy diagnostics must publish mark, Host result, retirement, and release in order",
    )
    wddm_destroy = canonical_code(function_body("VioGpuWddmDestroyContext", WDDM_DDI_CODE))
    require_order(
        wddm_destroy,
        (
            "RecordWddmNativeContextDestroyDiagnostic(context,VioGpuNativeContextDestroyEntered",
            "BeginContextSubmissionRundown(context)",
            "RecordWddmNativeContextDestroyDiagnostic(context,VioGpuNativeContextDestroyBusy",
        ),
        "WDDM destroy diagnostics must record entry before an early busy return",
    )
    for path in (CONTEXT_DESTROY_DIAGNOSTIC_SCRIPT_PATH, CONTEXT_DESTROY_DIAGNOSTIC_TEST_PATH):
        if not path.is_file():
            fail(f"Native Context destroy diagnostic fixture is missing: {path}")
        source = path.read_text(encoding="utf-8")
        if re.search(r"\b(?:Set-ItemProperty|New-ItemProperty|Remove-ItemProperty|pnputil|devcon)\b", source, re.IGNORECASE):
            fail("Native Context destroy diagnostic decoder/fixture must remain read-only")
    decoder = CONTEXT_DESTROY_DIAGNOSTIC_SCRIPT_PATH.read_text(encoding="utf-8")
    for value_suffix in value_suffixes + ("Stage",):
        if decoder.count(f"Get-DiagnosticValue '{value_suffix}'") != 1:
            fail(f"Native Context destroy decoder must read exactly one {value_suffix} slot value")
    for fragment in (
        "[Parameter(Mandatory = $true)]",
        "[uint32]$ContextId",
        "$slot = [uint32]($ContextId % 64)",
        "$valuePrefix = 'NativeContextDestroySlot{0:D2}' -f $slot",
        "$storedContextId = ConvertTo-DwordValue (Get-DiagnosticValue 'ContextId')",
        "if ($storedContextId -ne $ContextId)",
        "$name = $Names[(Format-Dword $number)]",
        "[switch]$RejectUnknown",
        "Stage = Decode-Value $stage $stageNames 'Stage' -RejectUnknown",
        "Slot = $slot",
        "ContextId = $storedContextId",
    ):
        if decoder.count(fragment) != 1:
            fail(f"Native Context destroy decoder must validate one exact bounded slot: {fragment}")
    fixture = CONTEXT_DESTROY_DIAGNOSTIC_TEST_PATH.read_text(encoding="utf-8")
    if "-ContextId 66" not in fixture or "accepted a colliding context slot" not in fixture:
        fail("Native Context destroy decoder fixture must reject a modulo slot collision")
    if "NativeContextDestroySlot02Stage'] = 0" not in fixture or "accepted an uncommitted slot" not in fixture:
        fail("Native Context destroy decoder fixture must reject an uncommitted slot")


def check_native_context_currency_diagnostics() -> None:
    """The retained-owner teardown path must name the term that blocked it."""
    expected_terms = {
        "VioGpuNativeContextCurrencyGeneration": 0x00000001,
        "VioGpuNativeContextCurrencyResetGenerationValid": 0x00000002,
        "VioGpuNativeContextCurrencyResetGeneration": 0x00000004,
        "VioGpuNativeContextCurrencyReady": 0x00000008,
        "VioGpuNativeContextCurrencySynchronous": 0x00000010,
        "VioGpuNativeContextCurrencyHardwareResetRequested": 0x00000020,
        "VioGpuNativeContextCurrencyStateShift": 8,
        "VioGpuNativeContextCurrencyStateMask": 0x0000FF00,
    }
    declared = {
        name: int(value, 0)
        for name, value in re.findall(
            r"\b(VioGpuNativeContextCurrency[A-Za-z0-9]+)\s*=\s*(0x[0-9A-Fa-f]+|[0-9]+)\s*,",
            VIOGPU_HEADER_SOURCE,
        )
    }
    if declared != expected_terms:
        fail(f"currency diagnostics must declare exactly {expected_terms}, found {declared}")

    destroy = canonical_code(function_body("VioGpuAdapter::DestroyNativeContext", VIOGPU_CODE))
    # Each term is read once, without short-circuiting, so the persisted Detail
    # field describes every term rather than only the first failing one.
    for fragment in (
        "BOOLEANgenerationCurrent=contextGeneration==generation;",
        "BOOLEANcontextResetGenerationValid=contextResetGeneration!=0;",
        "BOOLEANresetGenerationCurrent=contextResetGeneration==adapterResetGeneration;",
        "BOOLEANnativeContextReady=nativeContextState==VioGpuNativeContextReady;",
        "BOOLEANsynchronousRequestsHealthy=m_CtrlQueue.IsSynchronousRequestsHealthy();",
        "BOOLEANhardwareResetRequested=m_pVioGpuDod!=NULL&&m_pVioGpuDod->IsHardwareResetRequested();",
        "BOOLEANcurrent=generationCurrent&&contextResetGenerationValid&&resetGenerationCurrent&&"
        "nativeContextReady&&synchronousRequestsHealthy;",
    ):
        if destroy.count(fragment) != 1:
            fail(f"teardown currency must evaluate exactly one unconditional term: {fragment}")

    if destroy.count("DWORDcurrencyTerms=") != 1:
        fail("teardown currency must build exactly one persisted term bitmask")

    terms_offset = destroy.find("DWORDcurrencyTerms=")
    current_offset = destroy.find("BOOLEANcurrent=generationCurrent")
    host_destroy = destroy.find("DestroyNativeContextHostObjectsLocked(owner)")
    if terms_offset < 0 or current_offset < 0 or host_destroy < 0:
        fail("teardown currency must compute its terms before the Host teardown attempt")
    if not terms_offset < current_offset < host_destroy:
        fail("teardown currency bitmask must be built before the predicate and the Host attempt")

    # The retained-owner record is the only one that carries the bitmask; the
    # success record stays at zero so the two remain distinguishable.
    busy_record = (
        "RecordNativeContextDestroyDiagnostic(VioGpuNativeContextDestroyHostResult,status,currencyTerms,"
        "static_cast<DWORD>(destroyResult),"
    )
    if destroy.count(busy_record) != 1:
        fail("the retained-owner teardown record must persist the currency bitmask in Detail")
    if destroy.count(
        "RecordNativeContextDestroyDiagnostic(VioGpuNativeContextDestroyHostResult,STATUS_SUCCESS,0,"
    ) != 1:
        fail("the successful teardown record must keep a zero Detail field")


def check_native_fail_site_census() -> None:
    """Every adapter-wide escalation names itself, and the per-context ones shrink.

    FailNativeContextAtAnyIrql bumps the adapter-wide reset generation, poisons
    both synchronous epochs and latches RequestHardwareReset for the boot.  It had
    forty-three call sites sharing one first-caller RVA, so when one of them fired
    on 58539 the snapshot said only "0x45718" and naming it needed a PDB and hours.

    What a zero means, written down before the fact so it cannot be reinterpreted
    after it.  NativeContextFailFirstSite == 0 means no adapter-wide escalation
    happened at all -- it does NOT mean the instrument failed to run, because the
    site is latched by the same interlocked write as NativeContextFailCount and the
    two move together.  If a symptom persists while both read zero, the escalation
    is not coming through this helper and the census has said something real by
    staying silent; look elsewhere rather than assuming the counter is broken.  An
    absent registry value is a different fact again, and means the driver under test
    is older than the census -- check the loaded .sys by hash before reading any of
    these as a verification.

    Why these are censuses and not lists of pins.  Auditing 58546 by deleting each
    quarantine in turn and re-running found two of eleven unprotected: the 58537
    unknowable-GEM_NEW gate, which had survived four versions, and the 58543
    rejected-GEM_NEW gate.  Both sat in functions whose other gates were pinned, by
    checks whose messages named those neighbours, so the region read as covered
    while nothing asserted anything about the site next to them.  Adjacent coverage
    reads as complete coverage -- that is how a list-based guard rots without
    anyone noticing, and "a pin exists somewhere in this function" was never the
    property anyone wanted.  A bijection cannot rot that way, which is why both
    censuses enforce one and why both tags are required parameters rather than
    defaulted: the compiler refuses an unclassified site before the checker is even
    run.

    What this check does NOT verify, stated so nobody mistakes it for verified:
    the classification below is enforced for completeness, not for honesty.  Every
    site must appear in exactly one of the two sets, but nothing stops an entry
    being moved from CONTEXT_PENDING to ADAPTER_WIDE to silence the ratchet.  That
    move is a judgement and belongs in review of the diff.  Do not replace this
    paragraph with a cleverer checker: a check that claims to verify a judgement it
    cannot verify is worse than an honest gap.

    A fix must stay in the shape its own audit can see.  The 2026-09-19 mutation
    audit of every negative clause -- a guard that fails because forbidden text is
    present, which is the class that goes quiet rather than red when its needle
    rots -- found the Advanced Color 2.3 guard passing an unsanctioned
    driverCaps->WDDMVersion write.  The first repair was correct and expressed the
    invariant as span arithmetic over re.finditer offsets, which the enumerator no
    longer recognised as a negative clause at all: the next run of the audit that
    found the defect would not have examined the fix for it.  Restating it as a
    plain absence requirement over a narrowed region put it back in view.  A repair
    that makes itself invisible to the check that discovered the defect is a new
    defect wearing the old one's fix as cover, so when a guard changes shape,
    re-run the enumeration and confirm the guard is still counted.

    The tag is the diagnostic and the audit at once.  The classification below has
    to list every enumerator, so a new escalation cannot be added without deciding
    whether escalating the whole adapter is defensible for it; and CONTEXT_PENDING
    can only shrink, so the remaining instances of the 58537/58541 bug class are
    tracked rather than rediscovered.  Reading the call sites rather than the
    comments is the point: the 58541 fix was claimed by two comments while the code
    still latched, and a third comment repeated the claim.
    """

    ADAPTER_WIDE = {
        # transport lifecycle
        "TransportStopIrql", "TransportStopStatus", "TransportRegistryLive", "TransportState",
        "TransportQuiesce", "TransportStopWorkThread", "TransportQueues", "TransportSyncInterrupts",
        "TransportStatus", "TransportRetireOwners", "TransportSyncInterruptsFinal", "TransportBufClose",
        # adapter lifecycle, power, config, the DPC/fence bridge
        "ResetDeviceEntry", "PowerStateReadiness", "ConfigChangedHealth",
        "DpcUnexpectedCompletion", "FenceNotify", "SubmissionFault",
        # the shared control-slot registry
        "ControlSlotRetire", "ControlSlotState", "ControlSlotDuplicate",
        # 2D/display: these resources are the adapter's own, not one application's
        "TargetTransform", "ResourceColor", "PresentColor", "Scanout2DSet", "Scanout2DDetach",
        "Backing2DCreate", "Backing2DAttach", "Backing2DRollback", "Backing2DGeneration",
        "Destroy2DPreexisting", "Destroy2DGeneration", "Destroy2DUnref",
        "ResetRetireGeneration", "ResetRetirePublish",
        # GuestAllocCountUnderflow is the one guest-allocation gate that stays
        # adapter-wide, and for a reason independent of teardown: entry validation
        # requires the allocation count non-zero and ReleaseNativeAllocationCount
        # then reports it already zero, which is the only way that helper can fail.
        # The driver contradicts itself between two lines; there is no per-context
        # story for that.  Its former neighbour GuestAllocBlobUnknown left in 58546
        # once the argument it rested on -- that containment strands an
        # undestroyable context -- was shown to be backwards.
        "GuestAllocCountUnderflow",
    }
    # Known-wrong and pending: each escalates one context's unknowable answer into
    # an adapter-wide latch, exactly as the GEM_NEW Unknown path did before 58537
    # and the generation checks did before 58541.  Removing an entry here is the
    # commit that scopes it; adding one is a regression.
    # Empty, and deliberately kept.  A ratchet with nowhere to put the next
    # escalation stops being a ratchet: an escalation added to a per-context path
    # must land here and be argued out, not be waved through because the set
    # looked finished.  Both former members left in 58546 -- not by
    # reclassification, but because the sites no longer escalate at all.
    # set(), not {}, which would be an empty dict.
    CONTEXT_PENDING: set = set()

    header = VIOGPU_HEADER_SOURCE
    enum_match = re.search(r"enum\s+VIOGPU_NATIVE_FAIL_SITE\s*:\s*LONG\s*\{(.*?)\};", header, re.DOTALL)
    if enum_match is None:
        fail("the adapter-wide escalation must declare a site enumeration")
    declared = [name for name in re.findall(r"VioGpuNativeFailSite(\w+)", enum_match.group(1)) if name != "None"]
    if len(declared) != len(set(declared)):
        fail("each escalation site must have exactly one enumerator")
    classified = ADAPTER_WIDE | CONTEXT_PENDING
    if set(declared) != classified:
        unclassified = sorted(set(declared) - classified)
        stale = sorted(classified - set(declared))
        fail(
            "every escalation site must be classified adapter-wide or context-pending: "
            f"unclassified={unclassified} stale={stale}"
        )

    source = VIOGPU_SOURCE
    if re.search(r"FailNativeContextAtAnyIrql\s*\(\s*\)", source):
        fail("an adapter-wide escalation must name its site; the untagged form is gone")
    if "FailNativeContextAtAnyIrql(VioGpuNativeFailSiteNone)" in compact_code(source):
        fail("VioGpuNativeFailSiteNone is the unset value and may not be passed by a call site")
    used = re.findall(r"FailNativeContextAtAnyIrql\(VioGpuNativeFailSite(\w+)\)", source)
    for name in declared:
        if used.count(name) != 1:
            fail(f"escalation site {name} must appear at exactly one call site, found {used.count(name)}")
    if len(used) != len(declared):
        fail("every escalation call site must pass a declared site tag")
    declaration = canonical_code(VIOGPU_HEADER_SOURCE)
    if "voidFailNativeContextAtAnyIrql(_In_LONGsite);" not in declaration:
        fail("the escalation site must be a required parameter so the compiler refuses an unclassified call")

    # ImportNativeSharedResource's three gates were the verified instance of the
    # bug class: all three keyed on importer->ContextId and latched the adapter for
    # one importing context's unknowable answer.
    importer = canonical_code(function_body("VioGpuAdapter::ImportNativeSharedResource", source))
    if "FailNativeContextAtAnyIrql(" in importer:
        fail("a shared-resource import must quarantine the importing context, not the adapter")
    if importer.count("VioGpuQuarantineNativeContextOwner(importer->Owner,") != 3:
        fail("all three shared-resource import gates must quarantine the importing context")
    # Quarantine census, the per-context counterpart of the escalation census.
    # Auditing 58546 by deleting each quarantine in turn found two of eleven
    # unprotected -- the 58537 unknowable-GEM_NEW gate, which had survived four
    # versions, and the 58543 rejected-GEM_NEW gate -- because coverage was a list
    # of pins that named some sites and not others, and a list rots.  A bijection
    # cannot: adding, removing or duplicating a quarantine fails here.
    quarantine_enum = re.search(
        r"enum\s+VIOGPU_NATIVE_QUARANTINE_SITE\s*:\s*LONG\s*\{(.*?)\};", VIOGPU_HEADER_SOURCE, re.DOTALL
    )
    if quarantine_enum is None:
        fail("per-context quarantine must declare a site enumeration")
    quarantine_declared = [
        name for name in re.findall(r"VioGpuNativeQuarantine(\w+)", quarantine_enum.group(1)) if name != "None"
    ]
    if len(quarantine_declared) != len(set(quarantine_declared)):
        fail("each quarantine site must have exactly one enumerator")
    if re.search(r"VioGpuQuarantineNativeContextOwner\([^,)]*\)", source):
        fail("a per-context quarantine must name its site; the untagged form is gone")
    quarantine_used = re.findall(
        r"VioGpuQuarantineNativeContextOwner\([^,]+,\s*VioGpuNativeQuarantine(\w+)\)", source
    )
    for name in quarantine_declared:
        if quarantine_used.count(name) != 1:
            fail(f"quarantine site {name} must appear at exactly one call site, found {quarantine_used.count(name)}")
    if len(quarantine_used) != len(quarantine_declared):
        fail("every quarantine call site must pass a declared site tag")
    if "VioGpuNativeQuarantineNone" in compact_code(source):
        fail("VioGpuNativeQuarantineNone is the unset value and may not be passed by a call site")
    quarantine_declaration = canonical_code(VIOGPU_CODE)
    if "VioGpuQuarantineNativeContextOwner(_Inout_opt_VIOGPU_NATIVE_CONTEXT_OWNER*owner,_In_LONGsite)" not in \
            quarantine_declaration:
        fail("the quarantine site must be a required parameter so the compiler refuses an unclassified call")

    # UnprovenReleaseCount is a fact, not a lock.  It exists because refusing
    # teardown over an unproven UNREF blocks CTX_DESTROY, which is the Host-side
    # backstop that frees a context's remaining objects -- so gating on it would
    # restore precisely the behaviour 58546 removed, while looking like caution.
    # It may therefore only ever be incremented, never compared.
    unproven_uses = re.findall(r"[^\n]*UnprovenReleaseCount[^\n]*", source)
    if len(unproven_uses) != 2:
        fail(f"the unproven-release fact must be written at exactly two sites, found {len(unproven_uses)}")
    for use in unproven_uses:
        if "InterlockedIncrement(&snapshot->Owner->UnprovenReleaseCount);" not in use.strip():
            fail(f"the unproven-release fact may only be incremented, never consulted: {use.strip()[:70]}")
    # Both gates release the guest's own reference and quarantine the owning
    # context rather than escalating.  Recording precedes releasing at both, so a
    # snapshot taken between them cannot show a released count with no reason.
    for function_name, site, quarantine in (
        ("VioGpuAdapter::CreateNativeGuestAllocation", "VioGpuNativeUnprovenReleaseBlobRollback",
         "GuestAllocBlobUnproven"),
        ("VioGpuAdapter::DestroyNativeGuestAllocation", "VioGpuNativeUnprovenReleaseDestroyUnref",
         "GuestDestroyUnrefUnproven"),
    ):
        body = canonical_code(function_body(function_name, source))
        expected = (
            f"RecordNativeOwnerUnprovenReleaseAtAnyIrql({site});"
            "InterlockedIncrement(&snapshot->Owner->UnprovenReleaseCount);"
            "ReleaseNativeAllocationCount(snapshot->Owner);"
            f"VioGpuQuarantineNativeContextOwner(snapshot->Owner,VioGpuNativeQuarantine{quarantine});"
            "returnVioGpuHostContextUnknown;"
        )
        if body.count(expected) != 1:
            fail(f"{function_name} must record, release and quarantine an unproven UNREF in that order")

    # The original 58537 gate: an unknowable GEM_NEW answer quarantines its own
    # context.  It was never pinned, which a mutation test for 58546 exposed --
    # deleting the quarantine left every check green while letting a context with
    # an unknowable Host answer carry on allocating.  Pinned now, in the function
    # whose other three gates already are.
    # VIOGPU_CODE, not source: canonical_code does not strip comments, and this
    # gate carries a comment block between the two statements being pinned.
    create_unknown = canonical_code(function_body("VioGpuAdapter::CreateNativeGuestAllocation", VIOGPU_CODE))
    if create_unknown.count(
        "if(result==VioGpuHostContextUnknown){*ownershipRetained=TRUE;"
        "VioGpuQuarantineNativeContextOwner(snapshot->Owner,"
        "VioGpuNativeQuarantineGuestAllocUnknown);returnresult;}"
    ) != 1:
        fail("an unknowable GEM_NEW answer must retain ownership and quarantine its own context")

    releaser = canonical_code(function_body("VioGpuAdapter::ReleaseNativeSharedResource", source))
    if "FailNativeContextAtAnyIrql(" in releaser:
        fail("a shared-resource release must quarantine the importing context, not the adapter")
    if releaser.count("VioGpuQuarantineNativeContextOwner(importer->Owner,") != 2:
        fail("both shared-resource release gates must quarantine the importing context")


def check_synchronous_channel_split() -> None:
    """The per-context and adapter-scoped synchronous channels stay separate.

    On 58535 there was one synchronous epoch.  A single application's GEM_NEW
    timing out poisoned it, nothing re-arms a poisoned epoch except
    StartNativeContextTransport, and so every later synchronous control failed --
    including the standard-2D CreateResource2DSynchronous/AttachBackingSynchronous
    that MapApertureAllocation uses for DWM's primaries.  That produced 376
    stage-MapHost STATUS_DEVICE_NOT_READY refusals and drove an adapter reset.

    The split is only worth having while the two channels cannot leak into each
    other, and the leak is a one-word edit in either direction
    (CreateGuestBlobSynchronous is adapter, CreateNativeGuestBlob is native), so
    the assignment is pinned rather than trusted.
    """

    queue = QUEUE_CODE
    native_methods = (
        "CreateNativeContext",
        "DestroyNativeContext",
        "CreateNativeControlBlob",
        "CreateNativeGuestBlob",
        "MapNativeControlBlob",
        "UnmapNativeControlBlob",
        "UnrefNativeResource",
        "SetNativeResourceAttachment",
        "SubmitNativeControl",
    )
    adapter_methods = (
        "CreateResource2DSynchronous",
        "AttachBackingSynchronous",
        "CreateGuestBlobSynchronous",
        "DetachBackingSynchronous",
        "UnrefResourceSynchronous",
        "SetScanoutSynchronous",
        "SetScanoutBlobSynchronous",
        "TransferToHost2DSynchronous",
        "FlushResourceSynchronous",
        "QueryDisplayColor",
        "SetResourceColor",
        "SetTargetTransform",
        "QueryCapsetInfo",
        "QueryCapset",
        "QueryDisplayInfo",
        "QueryEdidInfo",
    )
    for name in native_methods:
        body = canonical_code(function_body(f"CtrlQueue::{name}", queue))
        if body.count("BeginNativeSynchronousRequest()") != 1:
            fail(f"{name} must hold exactly one native synchronous epoch: BeginNativeSynchronousRequest")
        if "BeginSynchronousRequest()" in body or "EndSynchronousRequest();" in body:
            fail(f"{name} is per-context and must not take the adapter synchronous channel")
    for name in adapter_methods:
        body = canonical_code(function_body(f"CtrlQueue::{name}", queue))
        if body.count("BeginSynchronousRequest()") != 1:
            fail(f"{name} must hold exactly one adapter synchronous epoch: BeginSynchronousRequest")
        if "BeginNativeSynchronousRequest()" in body or "EndNativeSynchronousRequest();" in body:
            fail(f"{name} is adapter-scoped and must not take the per-context synchronous channel")

    # The load-bearing pin: a native timeout may poison only the native epoch.
    # Reconnecting it to the adapter epoch here would restore the 58535 behaviour
    # exactly, with every other symptom unchanged.
    native_submit = canonical_code(
        function_body_with_parameters(
            "CtrlQueue::SubmitNativeSynchronousLocked",
            "PGPU_VBUFFER buf, _Out_ PBOOLEAN release_buffer, _Out_ PBOOLEAN submitted",
            queue,
        )
    )
    if native_submit.count("PoisonNativeSynchronousRequests();") != 1:
        fail("the native synchronous submit must poison its own epoch exactly once")
    if "PoisonSynchronousRequests();" in native_submit or "&m_SynchronousEpochState" in native_submit:
        fail("the native synchronous submit must never touch the adapter epoch")
    if native_submit.count("&m_NativeSynchronousEpochState") < 2:
        fail("the native synchronous submit must read and re-verify its own epoch")
    if "PoisonNativeSynchronousRequests();*release_buffer=FALSE;" not in native_submit:
        fail("the native synchronous submit must retain the device-owned descriptor when it poisons")

    # Lock order is the only way this split can deadlock, so it is refused rather
    # than reasoned about: adapter-then-native is legal, the inverse is not.
    begin_adapter = canonical_code(function_body("CtrlQueue::BeginSynchronousRequest", queue))
    if "IsNativeSynchronousOwnedByCurrentThread()" not in begin_adapter:
        fail("the adapter synchronous channel must refuse a caller already holding the native epoch")
    if "InterlockedIncrement(&m_SynchronousLockOrderRefusals);" not in begin_adapter:
        fail("a refused synchronous lock order must be counted, not silently tolerated")

    # Every native method that names a resource id asserts the native half of the
    # id space.  CreateNativeGuestBlob is excluded because its own explicit
    # VIOGPU_NATIVE_RESOURCE_ID_START/MAXUINT pair is already pinned above.
    for name in (
        "CreateNativeControlBlob",
        "MapNativeControlBlob",
        "UnmapNativeControlBlob",
        "UnrefNativeResource",
    ):
        body = canonical_code(function_body(f"CtrlQueue::{name}", queue))
        if body.count("!AdmitNativeResourceId(resource_id)") != 1:
            fail(f"{name} must admit only native-half resource identities: {name}")
    attachment = canonical_code(function_body("CtrlQueue::SetNativeResourceAttachment", queue))
    if "!(hostSurface?IsStandard2DResourceId(resource_id):AdmitNativeResourceId(resource_id))" not in attachment:
        fail("native attachment must select standard IDs only for a registry-authenticated host surface")
    admit = canonical_code(function_body("CtrlQueue::AdmitNativeResourceId", queue))
    if "IsNativeResourceId(resource_id)" not in admit or "InterlockedIncrement(&m_NativeResourceIdRefusals);" not in admit:
        fail("the native resource-id gate must test the id space and count every refusal")


def check_native_synchronous_poison_diagnostics() -> None:
    """Poisoning the synchronous epoch is terminal, so record who caused it."""
    queue = QUEUE_CODE
    poison = function_body("CtrlQueue::PoisonSynchronousRequests", queue)
    compact_poison = compact_code(poison)
    # The RVA must be captured before the state changes: once poisoned the
    # function returns early, so a later capture would miss repeat callers.
    capture = compact_poison.find("InterlockedCompareExchange(&m_SynchronousPoisonCallerRva")
    mutate = compact_poison.find("InterlockedCompareExchange64(&m_SynchronousEpochState")
    if capture < 0 or mutate < 0 or capture > mutate:
        fail("synchronous poison must record its caller RVA before mutating the epoch")
    if not re.search(
        r"__declspec\(noinline\)\s+void\s+CtrlQueue::PoisonSynchronousRequests\s*\(", queue
    ):
        fail("synchronous poison must stay noinline so the captured return address is its caller")
    if queue.count("_ReturnAddress()") < 1 or queue.count("__ImageBase") < 1:
        fail("synchronous poison provenance must be an image-relative return address")

    declaration = canonical_code(VIOGPU_HEADER_SOURCE)
    expected_declaration = (
        "VOIDRecordNativeSynchronousPoisonDiagnostic(_In_ULONGstate,_In_ULONGgeneration,"
        "_In_ULONGcallerRva,_In_opt_constVIOGPU_SYNCHRONOUS_TIMEOUT_DIAGNOSTIC*timeoutDiagnostic);"
    )
    if declaration.count(expected_declaration) != 1:
        fail("adapter must declare exactly one persistent synchronous poison recorder")

    recorder = function_body("VioGpuDod::RecordNativeSynchronousPoisonDiagnostic", VIOGPU_SOURCE)
    if "IoOpenDeviceRegistryKey" not in recorder or "PLUGPLAY_REGKEY_DRIVER" not in recorder:
        fail("synchronous poison diagnostics must persist on the device driver registry key")
    writes = (
        'WriteRegistryDWORD(deviceKey, L"NativeSynchronousEpochState", &stateValue)',
        'WriteRegistryDWORD(deviceKey, L"NativeSynchronousEpochGeneration", &generationValue)',
        'WriteRegistryDWORD(deviceKey, L"NativeSynchronousPoisonCallerRva", &callerValue)',
    )
    offsets = [compact_code(recorder).find(compact_code(w)) for w in writes]
    if any(o < 0 for o in offsets) or offsets != sorted(offsets):
        fail("synchronous poison diagnostics must write epoch fields before the caller commit marker")
    if recorder.count("ZwClose(deviceKey)") != 1:
        fail("synchronous poison diagnostics must close exactly one device registry handle")

    destroy = canonical_code(function_body("VioGpuAdapter::DestroyNativeContext", VIOGPU_CODE))
    call = (
        "if(!synchronousRequestsHealthy){VIOGPU_SYNCHRONOUS_TIMEOUT_DIAGNOSTICtimeoutDiagnostic;"
        "BOOLEANhaveTimeout=m_CtrlQueue.GetFirstSynchronousTimeout(&timeoutDiagnostic);"
        "m_pVioGpuDod->RecordNativeSynchronousPoisonDiagnostic("
        "m_CtrlQueue.SynchronousEpochStateValue(),m_CtrlQueue.SynchronousEpochGenerationValue(),"
        "m_CtrlQueue.SynchronousPoisonCallerRva(),haveTimeout?&timeoutDiagnostic:NULL);}"
    )
    if destroy.count(call) != 1:
        fail("blocked teardown must publish poison provenance only for an unhealthy epoch")


def check_versioned_segment_query_contract() -> None:
    """D3D asks for segments through the versioned types; all three must answer."""
    query = canonical_code(function_body("VioGpuWddmQueryAdapterInfo", WDDM_DDI_CODE))
    for fragment in (
        "status=QuerySegment(adapter,pQueryAdapterInfo);",
        "status=QuerySegmentVersioned<DXGK_QUERYSEGMENTOUT3,DXGK_SEGMENTDESCRIPTOR3>(adapter,pQueryAdapterInfo);",
    ):
        if query.count(fragment) != 1:
            fail(f"QueryAdapterInfo must answer the QUERYSEGMENT and QUERYSEGMENT3 forms: {fragment}")

    helper = canonical_code(function_body("QuerySegmentVersioned", WDDM_DDI_CODE))
    for fragment in (
        "queryAdapterInfo->OutputDataSize<sizeof(SegmentOut)",
        "returnSTATUS_BUFFER_TOO_SMALL;",
        "returnSTATUS_DEVICE_NOT_READY;",
        "segmentInfo->NbSegment=adapter->SupportsNativeAhbPaging()?2:1;",
        "segmentInfo->PagingBufferPrivateDataSize=sizeof(VIOGPU_WDDM_PAGING_PRIVATE);",
        # Two-pass protocol: dxgkrnl first asks for the count with a null pointer.
        "if(segmentInfo->pSegmentDescriptor!=NULL)",
        "InitializeSegmentDescriptor(descriptor,FALSE);",
        "if(segmentInfo->NbSegment==2)InitializeSegmentDescriptor(descriptor+1,TRUE);",
    ):
        if helper.count(fragment) != 1:
            fail(f"versioned segment query must describe the same aperture segment: {fragment}")


def check_native_map_diagnostics() -> None:
    dod_header = canonical_code(VIOGPU_HEADER_SOURCE)
    for fragment in (
        "VOIDRecordNativeContextMapResponseDiagnostic(_In_constVIOGPU_NATIVE_MAP_RESPONSE_DIAGNOSTIC*diagnostic);",
        "VOIDRecordNativeContextMapMemoryDiagnostic(_In_NTSTATUSstatus,_In_ULONGLONGphysicalAddress,_In_ULONGLONGlength,"
        "_In_UINTbar,_In_ULONGLONGregionOffset,_In_BOOLEANattempted,_In_BOOLEANmapped);",
    ):
        if dod_header.count(fragment) != 1:
            fail(f"DOD must expose one native map diagnostic recorder: {fragment}")

    source = VIOGPU_SOURCE
    response_names = (
        "NativeContextCreateMapResponseSize",
        "NativeContextCreateMapResponseType",
        "NativeContextCreateMapResponseFlags",
        "NativeContextCreateMapResponseFenceLow",
        "NativeContextCreateMapResponseFenceHigh",
        "NativeContextCreateMapResponseContextId",
        "NativeContextCreateMapResponseRingIndex",
        "NativeContextCreateMapResponseHeaderPadding",
        "NativeContextCreateMapResponseMapInfo",
        "NativeContextCreateMapResponseMapPadding",
        "NativeContextCreateMapResponseSubmitted",
        "NativeContextCreateMapResponseCompleted",
    )
    for name in response_names:
        if source.count(f'L"{name}"') != 1:
            fail(f"native map response diagnostic must write one {name} value")
    if source.count('L"NativeContextCreateMapResponseValidation"') != 2:
        fail("native map response validation must be cleared and then committed")

    memory_names = (
        "NativeContextCreateMapMemoryStatus",
        "NativeContextCreateMapMemoryPhysicalLow",
        "NativeContextCreateMapMemoryPhysicalHigh",
        "NativeContextCreateMapMemoryLengthLow",
        "NativeContextCreateMapMemoryLengthHigh",
        "NativeContextCreateMapMemoryBar",
        "NativeContextCreateMapMemoryRegionOffsetLow",
        "NativeContextCreateMapMemoryRegionOffsetHigh",
        "NativeContextCreateMapMemoryMapped",
    )
    for name in memory_names:
        if source.count(f'L"{name}"') != 1:
            fail(f"native map memory diagnostic must write one {name} value")
    if source.count('L"NativeContextCreateMapMemoryAttempted"') != 2:
        fail("native map memory attempted must be cleared and then committed")

    response = canonical_code(function_body("VioGpuDod::RecordNativeContextMapResponseDiagnostic", VIOGPU_CODE))
    response_sequence = (
        response.find("NTSTATUSmarkerClear=WriteRegistryDWORD(deviceKey,L,&zero)"),
        response.find("NTSTATUSwriteStatus=markerClear;"),
        response.find("for(UINTindex=0;index<ARRAYSIZE(values);++index)"),
        response.find("DWORDvalue=values[index].Value;"),
        response.find("WriteRegistryDWORD(deviceKey,values[index].Name,&value)"),
        response.find("ZwClose(deviceKey);"),
    )
    if min(response_sequence) < 0 or list(response_sequence) != sorted(response_sequence):
        fail("native map response diagnostics must clear, publish, and close one ordered snapshot")

    memory = canonical_code(function_body("VioGpuDod::RecordNativeContextMapMemoryDiagnostic", VIOGPU_CODE))
    memory_sequence = (
        memory.find("NTSTATUSmarkerClear=WriteRegistryDWORD(deviceKey,L,&zero)"),
        memory.find("NTSTATUSwrites[]={"),
        memory.find("BOOLEANwritesSucceeded=NT_SUCCESS(markerClear);"),
        memory.find("for(constNTSTATUSwrite:writes)"),
        memory.find("markerWrite=WriteRegistryDWORD(deviceKey,L,&attemptedValue)"),
        memory.find("ZwClose(deviceKey);"),
    )
    if min(memory_sequence) < 0 or list(memory_sequence) != sorted(memory_sequence):
        fail("native map memory diagnostics must commit the attempted marker after all fields")


def check_native_parameter_diagnostics() -> None:
    """Keep the bounded GET_PARAM diagnostic snapshot transactional."""
    queue_header = canonical_code(strip_cpp_comments_and_literals(QUEUE_HEADER_SOURCE))
    expected_phases = (
        "VioGpuNativeContextParameterNotStarted=0,"
        "VioGpuNativeContextParameterPreconditions=1,"
        "VioGpuNativeContextParameterSeed=2,"
        "VioGpuNativeContextParameterSubmitted=3,"
        "VioGpuNativeContextParameterCopy=4,"
        "VioGpuNativeContextParameterValidated=5,"
        "VioGpuNativeContextParameterComplete=6,"
    )
    if queue_header.count(expected_phases) != 1:
        fail("GET_PARAM diagnostics must keep one stable phase ABI")
    for enum_fragment in (
        "VioGpuNativeContextParameterWindowInvalidOwner=1,",
        "VioGpuNativeContextParameterWindowInvalidResponseOffset=6,",
        "VioGpuNativeContextParameterWindowReady=7,",
        "VioGpuNativeContextParameterSeedResponseOutOfBounds=3,",
        "VioGpuNativeContextParameterSeedWritten=5,",
        "VioGpuNativeContextParameterCopySequenceMismatch=3,",
        "VioGpuNativeContextParameterCopyCompleted=5,",
    ):
        if queue_header.count(enum_fragment) != 1:
            fail(f"GET_PARAM diagnostics must keep one stable result ABI: {enum_fragment}")

    diagnostic_struct_match = re.search(
        r"typedef\s+struct\s+viogpu_native_context_parameter_diagnostic\s*\{(?P<body>.*?)\}\s*"
        r"VIOGPU_NATIVE_CONTEXT_PARAMETER_DIAGNOSTIC(?:\s*,\s*\*\w+)?\s*;",
        QUEUE_HEADER_SOURCE,
        re.DOTALL,
    )
    if diagnostic_struct_match is None:
        fail("GET_PARAM diagnostic struct definition is missing")
    diagnostic_struct = diagnostic_struct_match.group("body")
    fields = (
        "ContextId",
        "Parameter",
        "Sequence",
        "PhysicalDeviceValid",
        "RegistryOpenStatus",
        "WindowStatus",
        "ControlBarOffset",
        "ControlAddress",
        "ControlBlobSize",
        "ResponseOffset",
        "ResponseCapacity",
        "SeedResult",
        "SeedSharedSeqno",
        "SharedSeqno",
        "SharedAsyncError",
        "SharedGlobalFaults",
        "OuterResponseSize",
        "OuterType",
        "OuterSubmitted",
        "OuterCompleted",
        "OuterValidation",
        "SubmitResult",
        "CopyResult",
        "InnerResponseLength",
        "InnerRet",
        "InnerPipe",
        "InnerParameter",
        "InnerValue",
        "InnerValueLength",
        "InnerPadding",
        "Validation",
        "Result",
        "RegistryWriteStatus",
        "Phase",
    )
    for field in fields:
        if len(re.findall(rf"\b{re.escape(field)}\b", diagnostic_struct)) != 1:
            fail(f"GET_PARAM diagnostic must declare one {field} field")

    dod_header = canonical_code(VIOGPU_HEADER_SOURCE)
    declaration = (
        "VOIDRecordNativeContextParameterDiagnostic"
        "(_Inout_PVIOGPU_NATIVE_CONTEXT_PARAMETER_DIAGNOSTICdiagnostic);"
    )
    if dod_header.count(declaration) != 1:
        fail("DOD must expose exactly one GET_PARAM diagnostic recorder")

    recorder_source = function_body("VioGpuDod::RecordNativeContextParameterDiagnostic", VIOGPU_SOURCE)
    recorder = canonical_code(function_body("VioGpuDod::RecordNativeContextParameterDiagnostic", VIOGPU_CODE))
    registry_names = (
        "NativeContextGetParamContextId",
        "NativeContextGetParamParameter",
        "NativeContextGetParamSequence",
        "NativeContextGetParamPhysicalDevice",
        "NativeContextGetParamRegistryOpenStatus",
        "NativeContextGetParamWindowStatus",
        "NativeContextGetParamControlBarOffsetLow",
        "NativeContextGetParamControlBarOffsetHigh",
        "NativeContextGetParamControlAddressLow",
        "NativeContextGetParamControlAddressHigh",
        "NativeContextGetParamControlBlobSize",
        "NativeContextGetParamResponseOffset",
        "NativeContextGetParamResponseCapacity",
        "NativeContextGetParamSeedResult",
        "NativeContextGetParamSeedSharedSeqno",
        "NativeContextGetParamSharedSeqno",
        "NativeContextGetParamSharedAsyncError",
        "NativeContextGetParamSharedGlobalFaults",
        "NativeContextGetParamOuterResponseSize",
        "NativeContextGetParamOuterType",
        "NativeContextGetParamOuterSubmitted",
        "NativeContextGetParamOuterCompleted",
        "NativeContextGetParamOuterValidation",
        "NativeContextGetParamSubmitResult",
        "NativeContextGetParamCopyResult",
        "NativeContextGetParamInnerResponseLength",
        "NativeContextGetParamInnerRet",
        "NativeContextGetParamInnerPipe",
        "NativeContextGetParamInnerParameter",
        "NativeContextGetParamInnerValueLow",
        "NativeContextGetParamInnerValueHigh",
        "NativeContextGetParamInnerValueLength",
        "NativeContextGetParamInnerPadding",
        "NativeContextGetParamValidation",
        "NativeContextGetParamResult",
        "NativeContextGetParamWriteStatus",
    )
    literal_stream = "".join(re.findall(r'L\"([^\"\\]*(?:\\.[^\"\\]*)*)\"', recorder_source))
    for name in registry_names:
        if literal_stream.count(name) != 1:
            fail(f"GET_PARAM diagnostic must write one {name} value")
    if literal_stream.count("NativeContextGetParamPhase") != 2:
        fail("GET_PARAM phase marker must be cleared and committed exactly once")

    reader = START_DIAGNOSTIC_SCRIPT_PATH.read_text(encoding="utf-8")
    for name in registry_names + ("NativeContextGetParamPhase",):
        if reader.count(name) < 1:
            fail(f"GET_PARAM diagnostic reader must expose {name}")
    if reader.count("foreach ($name in $parameterDiagnosticNames)") != 1 or reader.count(
        "$parameterSnapshot[$name] = ConvertTo-DwordValue $diagnostic.$name"
    ) != 1:
        fail("GET_PARAM diagnostic reader must consume every declared snapshot field")
    if reader.count("contains a partial GET_PARAM diagnostic") != 1:
        fail("GET_PARAM diagnostic reader must reject partial snapshots")
    if reader.count("NativeContextGetParamCommitted = $parameterSnapshotCommitted") != 1:
        fail("GET_PARAM diagnostic reader must expose commit state")
    if reader.count("$parameterPhase -ge 1 -and $parameterPhase -le 6") != 1:
        fail("GET_PARAM diagnostic reader must require a committed phase")
    if reader.count("$parameterWriteStatus -eq 0") != 1:
        fail("GET_PARAM diagnostic reader must reject registry-write failures")
    if reader.count("NativeContextGetParam = $parameterSnapshot") != 1:
        fail("GET_PARAM diagnostic reader must return one complete snapshot object")

    recorder_sequence = (
        recorder.find("NTSTATUSmarkerClear=WriteRegistryDWORD(deviceKey,L,&zero)"),
        recorder.find("NTSTATUSwriteStatus=markerClear;"),
        recorder.find("for(UINTindex=0;index<ARRAYSIZE(values);++index)"),
        recorder.find("DWORDregistryWriteStatus=NT_SUCCESS(writeStatus)?"),
        recorder.find("NTSTATUSstatusWrite=WriteRegistryDWORD(deviceKey,L,&registryWriteStatus)"),
        recorder.find("markerWrite=WriteRegistryDWORD(deviceKey,L,&phase)"),
        recorder.find("ZwClose(deviceKey);"),
    )
    if min(recorder_sequence) < 0 or list(recorder_sequence) != sorted(recorder_sequence):
        fail("GET_PARAM diagnostics must clear, publish, write status, commit, and close in order")

    submit = canonical_code(function_body("CtrlQueue::SubmitNativeControl", QUEUE_CODE))
    submit_sequence = (
        submit.find("diagnostic->OuterResponseSize=0;"),
        submit.find("SubmitNativeSynchronousLocked(vbuf,&releaseBuffer,&submitted)"),
        submit.find("diagnostic->OuterResponseSize=vbuf->response_size;"),
        submit.find("ReleaseBuffer(vbuf);"),
        submit.find("diagnostic->SubmitResult=result;"),
    )
    if min(submit_sequence) < 0 or list(submit_sequence) != sorted(submit_sequence):
        fail("GET_PARAM outer diagnostics must capture completion before buffer release and publish the result last")
    for fragment in (
        "diagnostic->OuterSubmitted=submitted?1:0;",
        "diagnostic->OuterCompleted=completed?1:0;",
        "diagnostic->OuterValidation=VioGpuValidatePlainControlResponse(",
    ):
        if submit.count(fragment) != 1:
            fail(f"GET_PARAM outer diagnostics must retain {fragment}")

    query = canonical_code(function_body("VioGpuAdapter::QueryNativeContextParameterLocked", VIOGPU_CODE))
    query_sequence = (
        query.find("diagnostic.Phase=VioGpuNativeContextParameterPreconditions;"),
        query.find("diagnostic.Phase=VioGpuNativeContextParameterSeed;"),
        query.find("diagnostic.Phase=VioGpuNativeContextParameterSubmitted;"),
        query.find("diagnostic.Phase=VioGpuNativeContextParameterCopy;"),
        query.find("diagnostic.Phase=VioGpuNativeContextParameterValidated;"),
        query.find("diagnostic.Phase=VioGpuNativeContextParameterComplete;"),
    )
    if min(query_sequence) < 0 or list(query_sequence) != sorted(query_sequence):
        fail("GET_PARAM diagnostic phases must advance monotonically through the lifecycle")
    if query.count("m_pVioGpuDod->RecordNativeContextParameterDiagnostic(&diagnostic)") != 9:
        fail("GET_PARAM must persist each precondition/seed/submit/copy/failure/complete phase")
    if query.count("diagnostic.Result=VioGpuHostContextNotSubmitted;") != 2:
        fail("GET_PARAM must classify the precondition path as not submitted")
    if query.count("diagnostic.Result=VioGpuHostContextUnknown;") != 2:
        fail("GET_PARAM must classify seed and shared-response failures as unknown")
    if query.count("diagnostic.Result=VioGpuHostContextConfirmed;") != 1:
        fail("GET_PARAM must publish one confirmed result")

    start = canonical_code(function_body("VioGpuDod::RecordNativeStartDiagnostic", VIOGPU_CODE))
    invalidate_sequence = (
        start.find("if(stage==VioGpuNativeStartEntered)"),
        start.find("parameterPhaseInvalidateWrite=WriteRegistryDWORD(deviceKey,L,&parameterPhaseZero)"),
        start.find("parameterWriteStatusInvalidateWrite=WriteRegistryDWORD(deviceKey,L,&parameterWriteStatus)"),
    )
    if min(invalidate_sequence) < 0 or list(invalidate_sequence) != sorted(invalidate_sequence):
        fail("GET_PARAM diagnostics must be invalidated at the beginning of each native start")
    if "!NT_SUCCESS(parameterPhaseInvalidateWrite)" not in start or "!NT_SUCCESS(parameterWriteStatusInvalidateWrite)" not in start:
        fail("native start must surface GET_PARAM diagnostic invalidation failures")


def check_wddm_private_abi(root: ET.Element) -> None:
    abi = canonical_code(WDDM_ABI_HEADER_CODE)
    require_integer_define(WDDM_ABI_HEADER_CODE, "VIOGPU_WDDM_ABI_MAGIC", 0x504D5644, "WDDM private ABI")
    require_integer_define(WDDM_ABI_HEADER_CODE, "VIOGPU_WDDM_ABI_VERSION", 0, "WDDM private ABI")
    require_integer_define(WDDM_ABI_HEADER_CODE, "VIOGPU_WDDM_CAPABILITIES_NONE", 0, "WDDM private ABI")
    require_integer_define(WDDM_ABI_HEADER_CODE, "VIOGPU_WDDM_ESCAPE_FLAGS_NONE", 0, "WDDM private ABI")
    require_integer_define(WDDM_ABI_HEADER_CODE, "VIOGPU_WDDM_RESOURCE_SHARE_NATIVE_SURFACE", 1, "WDDM private ABI")
    require_integer_define(WDDM_ABI_HEADER_CODE, "VIOGPU_WDDM_NATIVE_SURFACE_CAP_BLT", 1, "WDDM private ABI")

    surface_escape = canonical_code(function_body("HandleNativeSurfaceEscape", WDDM_DDI_CODE))
    for fragment in (
        "escape->hDevice!=NULL||escape->hContext!=NULL",
        "!VioGpuNativeSurfaceRequestValid(&request)",
        "share->OwnerProcess!=PsGetCurrentProcess()",
        "!VioGpuNativeSurfaceIdentityMatches(&request,&share->Surface)",
        "share->OwnerReleased=TRUE;",
        "request.ResetGeneration=generation;",
    ):
        if fragment not in surface_escape:
            fail(f"Native AHB escape must retain adapter-only allocation and exact creator authority: {fragment}")
    collect = canonical_code(function_body("CollectNativeSurfacesLocked", WDDM_DDI_CODE))
    if "VioGpuNativeSurfaceMayRetire(share->OwnerReleased!=FALSE,share->ImportReferences,share->AllocationReferences)" not in collect:
        fail("native surface UNREF must wait for creator, importer and WDDM leases")
    release_share = canonical_code(function_body("ReleaseNativeShareLocked", WDDM_DDI_CODE))
    if "if(!entry->HostSurface||result==VioGpuHostContextConfirmed)" not in release_share:
        fail("failed native surface detach must retain the importer lease")
    primary = canonical_code(function_body("BindStandardPrimaryScanout", WDDM_DDI_CODE))
    if "PresentResidentHostSurface(adapter,allocation,static_cast<ULONGLONG>(primaryAddress),modeChange)" not in primary:
        fail("native surface scanout must use per-buffer producer and release ownership")
    resident_present = canonical_code(function_body("PresentResidentHostSurface", WDDM_DDI_CODE))
    require_order(resident_present, (
        "AcquireAllocationLifecycle(allocation)",
        "AcquireAllocationSubmissionReference(allocation,adapter)",
        "KeReleaseMutex(&allocation->LifecycleMutex,FALSE);",
        "PresentHostSurface(adapter,allocation)",
        "ReleaseAllocationSubmissionReference(allocation)",
    ), "native surface Present must pin then release lifecycle before waiting for a paging producer")
    host_present = canonical_code(function_body("PresentHostSurface", WDDM_DDI_CODE))
    if "IsQualifiedScanoutPrimaryAllocation(allocation)" not in resident_present or \
       "!IsQualifiedScanoutPrimaryAllocation(allocation)" not in host_present:
        fail("both passive native bind entries must require an explicit PRIMARY allocation")
    require_order(host_present, (
        "share->Access.PresentPending=TRUE;",
        "KeWaitForSingleObject(&share->ProducersIdle",
        "adapter->Set2DScanout(",
        "adapter->QueueNativeAhbOperation(share->ResourceId,share->SurfaceResetGeneration,0,TRUE,",
    ), "native surface publication must reserve ownership, retire producers and bind before PRESENT")
    for fragment in (
        "constBOOLEANheld=share->Access.Sequence!=share->Access.ReleasedSequence;",
        "constBOOLEANfront=usable&&held&&adapter->IsActiveScanoutResource(share->ResourceId);",
        "elseif(usable&&!held&&!share->Access.WaitPending)",
    ):
        if fragment not in host_present:
            fail("native surface Present must not re-present a buffer Android still reads: " + fragment)
    if "Flush2DResource" in host_present or "CopyPresentRow" in host_present:
        fail("native surface publication cannot copy pixels or wait for front-buffer release")
    present = canonical_code(function_body("ExecutePresentTransaction", WDDM_DDI_CODE))
    if "if(source->HostSurface||destination->HostSurface)" not in present or \
       present.find("if(source->HostSurface||destination->HostSurface)") > present.find("CopyPresentRow("):
        fail("native surface pixels must never enter the CPU Present copy")

    if "Experimental pre-v1 snapshot" not in WDDM_ABI_HEADER_SOURCE or (
        "Version 1 must not be published until the" not in WDDM_ABI_HEADER_SOURCE
    ):
        fail("WDDM private ABI must remain explicitly experimental pre-v1")

    if WDDM_ABI_HEADER_SOURCE.count("#pragma pack(push, 4)") != 1 or WDDM_ABI_HEADER_SOURCE.count(
        "#pragma pack(pop)"
    ) != 1:
        fail("WDDM private ABI must use one balanced pack(4) region")
    if re.search(r"\b[A-Z0-9_]*(?:MIN|MAX|FULL|FORWARD|COMPAT)[A-Z0-9_]*VERSION\b", WDDM_ABI_HEADER_CODE):
        fail("WDDM private ABI must use exact current-version matching without compatibility macros")
    for integer_type in (
        "typedefunsignedintVIOGPU_WDDM_UINT32;",
        "typedefunsignedlonglongVIOGPU_WDDM_UINT64;",
    ):
        if abi.count(integer_type) != 1:
            fail(f"WDDM private ABI must declare its WDK-independent integer type exactly once: {integer_type}")
    if "#include<stdint.h>" in abi:
        fail("WDDM private ABI must not pull user CRT integer headers into the WDK kernel build")

    expected_structs = {
        "VIOGPU_WDDM_ABI_HEADER": """
            VIOGPU_WDDM_UINT32 Magic;
            VIOGPU_WDDM_UINT32 Version;
            VIOGPU_WDDM_UINT32 Size;
            VIOGPU_WDDM_UINT32 Reserved;
        """,
        "VIOGPU_WDDM_ADAPTER_INFO": """
            VIOGPU_WDDM_ABI_HEADER Header;
            VIOGPU_WDDM_UINT64 Capabilities;
            VIOGPU_WDDM_UINT64 ResetGeneration;
            VIOGPU_WDDM_UINT32 MsmMajorVersion;
            VIOGPU_WDDM_UINT32 MsmMinorVersion;
            VIOGPU_WDDM_UINT32 MsmPatchVersion;
            VIOGPU_WDDM_UINT32 GpuId;
            VIOGPU_WDDM_UINT64 ChipId;
            VIOGPU_WDDM_UINT32 GmemSize;
            VIOGPU_WDDM_UINT32 PriorityCount;
            VIOGPU_WDDM_UINT64 GmemBase;
            VIOGPU_WDDM_UINT32 HighestBankBit;
            VIOGPU_WDDM_UINT32 HasCachedCoherentMemory;
            VIOGPU_WDDM_UINT64 UbwcSwizzle;
            VIOGPU_WDDM_UINT64 MacrotileMode;
            VIOGPU_WDDM_UINT64 UcheTrapBase;
            VIOGPU_WDDM_UINT32 HasRayTracing;
            VIOGPU_WDDM_UINT32 MaxFrequency;
            VIOGPU_WDDM_UINT64 Reserved[2];
        """,
        "VIOGPU_WDDM_ALLOCATION_INFO": """
            VIOGPU_WDDM_ABI_HEADER Header;
            VIOGPU_WDDM_UINT64 Size;
            VIOGPU_WDDM_UINT64 Alignment;
            VIOGPU_WDDM_UINT64 RequestedIova;
            VIOGPU_WDDM_UINT64 ExpectedResetGeneration;
            VIOGPU_WDDM_UINT32 Flags;
            VIOGPU_WDDM_UINT32 Format;
            VIOGPU_WDDM_UINT32 Width;
            VIOGPU_WDDM_UINT32 Height;
            VIOGPU_WDDM_UINT32 Pitch;
            VIOGPU_WDDM_UINT32 RefreshRateNumerator;
            VIOGPU_WDDM_UINT32 RefreshRateDenominator;
            VIOGPU_WDDM_UINT32 ContextId;
        """,
        "VIOGPU_WDDM_CONTEXT_CREATE_SHARED": """
            VIOGPU_WDDM_CONTEXT_CREATE Base;
            VIOGPU_WDDM_UINT32 AllocationContextId;
            VIOGPU_WDDM_UINT32 Reserved;
        """,
        "VIOGPU_WDDM_CONTEXT_CREATE": """
            VIOGPU_WDDM_ABI_HEADER Header;
            VIOGPU_WDDM_UINT64 ExpectedResetGeneration;
            VIOGPU_WDDM_UINT32 Flags;
            VIOGPU_WDDM_UINT32 Reserved;
        """,
        "VIOGPU_WDDM_CONTEXT_INFO": """
            VIOGPU_WDDM_ABI_HEADER Header;
            VIOGPU_WDDM_UINT32 Opcode;
            VIOGPU_WDDM_UINT32 Flags;
            VIOGPU_WDDM_UINT64 ExpectedResetGeneration;
            VIOGPU_WDDM_UINT64 VaStart;
            VIOGPU_WDDM_UINT64 VaSize;
            VIOGPU_WDDM_UINT64 ResetGeneration;
            VIOGPU_WDDM_UINT32 ContextId;
            VIOGPU_WDDM_UINT32 SubmitQueueId;
        """,
        "VIOGPU_WDDM_FENCE_INFO": """
            VIOGPU_WDDM_ABI_HEADER Header;
            VIOGPU_WDDM_UINT32 Opcode;
            VIOGPU_WDDM_UINT32 Flags;
            VIOGPU_WDDM_UINT64 ExpectedResetGeneration;
            VIOGPU_WDDM_UINT64 CompletedFence;
            VIOGPU_WDDM_UINT64 ResetGeneration;
            VIOGPU_WDDM_UINT32 ContextId;
            VIOGPU_WDDM_UINT32 Reserved;
        """,
        "VIOGPU_WDDM_TIMESTAMP_INFO": """
            VIOGPU_WDDM_ABI_HEADER Header;
            VIOGPU_WDDM_UINT32 Opcode;
            VIOGPU_WDDM_UINT32 Flags;
            VIOGPU_WDDM_UINT64 ExpectedResetGeneration;
            VIOGPU_WDDM_UINT64 GpuTimestamp;
            VIOGPU_WDDM_UINT64 ResetGeneration;
            VIOGPU_WDDM_UINT32 ContextId;
            VIOGPU_WDDM_UINT32 TimestampValidBits;
            VIOGPU_WDDM_UINT64 TimestampFrequency;
            VIOGPU_WDDM_UINT64 Reserved[2];
        """,
        "VIOGPU_WDDM_RENDER_COMMAND": """
            VIOGPU_WDDM_ABI_HEADER Header;
            VIOGPU_WDDM_UINT32 Opcode;
            VIOGPU_WDDM_UINT32 Flags;
            VIOGPU_WDDM_UINT64 ExpectedResetGeneration;
            VIOGPU_WDDM_UINT32 AllocationReferencesOffset;
            VIOGPU_WDDM_UINT32 AllocationReferenceCount;
            VIOGPU_WDDM_UINT32 CommandStreamOffset;
            VIOGPU_WDDM_UINT32 CommandStreamSize;
            VIOGPU_WDDM_UINT32 Reserved[4];
        """,
        "VIOGPU_WDDM_ALLOCATION_COPY": """
            VIOGPU_WDDM_ABI_HEADER Header;
            VIOGPU_WDDM_UINT32 Opcode;
            VIOGPU_WDDM_UINT32 Flags;
            VIOGPU_WDDM_UINT32 Width;
            VIOGPU_WDDM_UINT32 Height;
            VIOGPU_WDDM_UINT32 Reserved[8];
        """,
        "VIOGPU_WDDM_PRESENT_BLIT": """
            VIOGPU_WDDM_ABI_HEADER Header;
            VIOGPU_WDDM_UINT32 Opcode;
            VIOGPU_WDDM_UINT32 Flags;
            VIOGPU_WDDM_UINT32 Width;
            VIOGPU_WDDM_UINT32 Height;
            VIOGPU_WDDM_UINT32 SourcePitch;
            VIOGPU_WDDM_UINT32 Format;
            VIOGPU_WDDM_UINT32 PayloadSize;
            VIOGPU_WDDM_UINT32 ReadbackUsec;
        """,
        "VIOGPU_WDDM_NATIVE_SHARE": """
            VIOGPU_WDDM_ABI_HEADER Header;
            VIOGPU_WDDM_UINT32 Opcode;
            VIOGPU_WDDM_UINT32 Flags;
            VIOGPU_WDDM_UINT64 ExpectedResetGeneration;
            VIOGPU_WDDM_UINT64 ShareKey;
            VIOGPU_WDDM_UINT64 Iova;
            VIOGPU_WDDM_UINT64 Size;
            VIOGPU_WDDM_UINT32 ContextId;
            VIOGPU_WDDM_UINT32 Reserved;
            VIOGPU_WDDM_UINT64 Reserved2[3];
        """,
        "VIOGPU_WDDM_RESOURCE_SHARE": """
            VIOGPU_WDDM_ABI_HEADER Header;
            VIOGPU_WDDM_UINT64 ShareKey;
            VIOGPU_WDDM_UINT32 Stride;
            VIOGPU_WDDM_UINT32 Flags;
            VIOGPU_WDDM_UINT64 Reserved[2];
        """,
        "VIOGPU_WDDM_NATIVE_SURFACE": """
            VIOGPU_WDDM_ABI_HEADER Header;
            VIOGPU_WDDM_UINT32 Opcode;
            VIOGPU_WDDM_UINT32 Flags;
            VIOGPU_WDDM_UINT64 ExpectedResetGeneration;
            VIOGPU_WDDM_UINT64 ShareKey;
            VIOGPU_WDDM_UINT64 Size;
            VIOGPU_WDDM_UINT64 ResetGeneration;
            VIOGPU_WDDM_UINT64 Modifier;
            VIOGPU_WDDM_UINT64 PlaneOffset;
            VIOGPU_WDDM_UINT32 ResourceId;
            VIOGPU_WDDM_UINT32 ContextId;
            VIOGPU_WDDM_UINT32 Width;
            VIOGPU_WDDM_UINT32 Height;
            VIOGPU_WDDM_UINT32 Fourcc;
            VIOGPU_WDDM_UINT32 Stride;
            VIOGPU_WDDM_UINT32 PlaneCount;
            VIOGPU_WDDM_UINT32 LayoutFlags;
            VIOGPU_WDDM_UINT64 Reserved[3];
        """,
        "VIOGPU_WDDM_NATIVE_SURFACE_RESOURCE": """
            VIOGPU_WDDM_ABI_HEADER Header;
            VIOGPU_WDDM_UINT32 Opcode;
            VIOGPU_WDDM_UINT32 Flags;
            VIOGPU_WDDM_UINT32 AllocationHandle;
            VIOGPU_WDDM_UINT32 ResourceHandle;
            VIOGPU_WDDM_UINT64 ShareKey;
            VIOGPU_WDDM_UINT64 Size;
            VIOGPU_WDDM_UINT64 ResetGeneration;
            VIOGPU_WDDM_UINT64 Reserved;
        """,
        "VIOGPU_WDDM_ALLOCATION_REFERENCE": """
            VIOGPU_WDDM_UINT32 AllocationIndex;
            VIOGPU_WDDM_UINT32 Flags;
            VIOGPU_WDDM_UINT64 AllocationOffset;
            VIOGPU_WDDM_UINT64 Length;
            VIOGPU_WDDM_UINT32 PatchOffset;
            VIOGPU_WDDM_UINT32 Reserved;
        """,
        "VIOGPU_WDDM_IMPORTED_REFERENCE": """
            VIOGPU_WDDM_UINT64 ShareKey;
            VIOGPU_WDDM_UINT64 Iova;
            VIOGPU_WDDM_UINT64 Size;
            VIOGPU_WDDM_UINT64 ResetGeneration;
            VIOGPU_WDDM_UINT32 Access;
            VIOGPU_WDDM_UINT32 Reserved;
        """,
        "VIOGPU_WDDM_NATIVE_PUBLISH": """
            VIOGPU_WDDM_ABI_HEADER Header;
            VIOGPU_WDDM_UINT32 Opcode;
            VIOGPU_WDDM_UINT32 Flags;
            VIOGPU_WDDM_UINT64 ShareKey;
            VIOGPU_WDDM_UINT64 Reserved;
        """,
        "VIOGPU_WDDM_NATIVE_SURFACE_CAPABILITIES": """
            VIOGPU_WDDM_ABI_HEADER Header;
            VIOGPU_WDDM_UINT32 Opcode;
            VIOGPU_WDDM_UINT32 Flags;
            VIOGPU_WDDM_UINT64 ResetGeneration;
            VIOGPU_WDDM_UINT32 Capabilities;
            VIOGPU_WDDM_UINT32 Reserved;
        """,
    }
    declared_structs = re.findall(
        r"\btypedef\s+struct\s+(VIOGPU_WDDM_[A-Z0-9_]+)\s*\{.*?\}\s*\1\s*;",
        WDDM_ABI_HEADER_CODE,
        re.DOTALL,
    )
    if sorted(declared_structs) != sorted(expected_structs):
        fail("WDDM private ABI must match the current pre-v1 validation snapshot")
    for name, expected_body in expected_structs.items():
        matches = re.findall(
            rf"\btypedef\s+struct\s+{re.escape(name)}\s*\{{(.*?)\}}\s*{re.escape(name)}\s*;",
            WDDM_ABI_HEADER_CODE,
            re.DOTALL,
        )
        if len(matches) != 1 or canonical_code(matches[0]) != canonical_code(expected_body):
            fail(f"WDDM private ABI structure {name} must keep its current pre-v1 field contract")

    forbidden_identifiers = (
        "HANDLE",
        "PVOID",
        "PHYSICAL_ADDRESS",
        "GPA",
        "IOVA",
        "VIRTIO",
        "KGSL",
        "KMD_CONTEXT",
        "BlobId",
    )
    if "*" in abi or any(re.search(rf"\b{re.escape(token)}\b", WDDM_ABI_HEADER_CODE) for token in forbidden_identifiers):
        fail("WDDM private ABI must not expose pointers, Windows handles, physical addresses, or transport/KMD identities")
    # Native-surface ResourceId is an echoed identity, never user-selected
    # authority. Its one declaration is pinned by the exact schema above.
    if len(re.findall(r"\bResourceId\b", WDDM_ABI_HEADER_CODE)) != 1:
        fail("only the authoritative native-surface reply may expose ResourceId")

    expected_fixture_files = {
        ".gitattributes",
        "README.md",
        "abi_manifest.cpp",
        "abi_manifest_entries.h",
        "expected-pre-v1.txt",
        "run-local.sh",
        "run-msvc.cmd",
    }
    if not WDDM_ABI_FIXTURE_DIR.is_dir() or {
        path.name for path in WDDM_ABI_FIXTURE_DIR.iterdir() if path.is_file()
    } != expected_fixture_files:
        fail("WDDM private ABI fixture must contain the exact dual-endpoint manifest file set")
    fixture_attributes = (WDDM_ABI_FIXTURE_DIR / ".gitattributes").read_text(encoding="utf-8")
    if fixture_attributes != "expected-pre-v1.txt -text\n":
        fail("WDDM private ABI fixture must preserve byte-exact LF manifest data on Windows checkout")
    manifest = (WDDM_ABI_FIXTURE_DIR / "abi_manifest.cpp").read_text(encoding="utf-8")
    manifest_entries = (WDDM_ABI_FIXTURE_DIR / "abi_manifest_entries.h").read_text(encoding="utf-8")
    for width_assertion in (
        "ABI_SIZE(size.uint32, VIOGPU_WDDM_UINT32, 4);",
        "ABI_SIZE(size.uint64, VIOGPU_WDDM_UINT64, 8);",
    ):
        if manifest_entries.count(width_assertion) != 1:
            fail(f"WDDM private ABI fixture must assert each local integer width exactly once: {width_assertion}")
    for context_info_assertion in (
        "ABI_VALUE(escape.opcode.get_context_info, VIOGPU_WDDM_ESCAPE_GET_CONTEXT_INFO, 1);",
        "ABI_VALUE(escape.flags.none, VIOGPU_WDDM_ESCAPE_FLAGS_NONE, 0);",
        "ABI_SIZE(size.context_info, VIOGPU_WDDM_CONTEXT_INFO, 64);",
        "ABI_OFFSET(offset.context_info.va_start, VIOGPU_WDDM_CONTEXT_INFO, VaStart, 32);",
        "ABI_OFFSET(offset.context_info.va_size, VIOGPU_WDDM_CONTEXT_INFO, VaSize, 40);",
        "ABI_OFFSET(offset.context_info.reset_generation, VIOGPU_WDDM_CONTEXT_INFO, ResetGeneration, 48);",
        "ABI_OFFSET(offset.context_info.context_id, VIOGPU_WDDM_CONTEXT_INFO, ContextId, 56);",
        "ABI_OFFSET(offset.context_info.submit_queue_id, VIOGPU_WDDM_CONTEXT_INFO, SubmitQueueId, 60);",
    ):
        if manifest_entries.count(context_info_assertion) != 1:
            fail(f"WDDM private ABI fixture must lock the context-info contract: {context_info_assertion}")
    for fence_info_assertion in (
        "ABI_VALUE(escape.opcode.get_completed_fence, VIOGPU_WDDM_ESCAPE_GET_COMPLETED_FENCE, 2);",
        "ABI_SIZE(size.fence_info, VIOGPU_WDDM_FENCE_INFO, 56);",
        "ABI_OFFSET(offset.fence_info.completed_fence, VIOGPU_WDDM_FENCE_INFO, CompletedFence, 32);",
        "ABI_OFFSET(offset.fence_info.reset_generation, VIOGPU_WDDM_FENCE_INFO, ResetGeneration, 40);",
        "ABI_OFFSET(offset.fence_info.context_id, VIOGPU_WDDM_FENCE_INFO, ContextId, 48);",
    ):
        if manifest_entries.count(fence_info_assertion) != 1:
            fail(f"WDDM private ABI fixture must lock the fence-info contract: {fence_info_assertion}")
    for present_blit_assertion in (
        "ABI_VALUE(escape.opcode.present_blit, VIOGPU_WDDM_ESCAPE_PRESENT_BLIT, 3);",
        "ABI_SIZE(size.present_blit, VIOGPU_WDDM_PRESENT_BLIT, 48);",
        "ABI_OFFSET(offset.present_blit.payload_size, VIOGPU_WDDM_PRESENT_BLIT, PayloadSize, 40);",
        "ABI_OFFSET(offset.present_blit.readback_usec, VIOGPU_WDDM_PRESENT_BLIT, ReadbackUsec, 44);",
    ):
        if manifest_entries.count(present_blit_assertion) != 1:
            fail(f"WDDM private ABI fixture must lock the present-blit contract: {present_blit_assertion}")
    local_runner_path = WDDM_ABI_FIXTURE_DIR / "run-local.sh"
    local_runner = local_runner_path.read_text(encoding="utf-8")
    msvc_runner = (WDDM_ABI_FIXTURE_DIR / "run-msvc.cmd").read_text(encoding="utf-8")
    if os.name != "nt" and local_runner_path.stat().st_mode & 0o111 == 0:
        fail("local WDDM private ABI runner must be executable")
    if msvc_runner.count(r'fc /b "%SCRIPT_DIR%\expected-pre-v1.txt" "%OUT_DIR%\%%E.txt" >nul') != 1 or (
        r'fc "%SCRIPT_DIR%\expected-pre-v1.txt" "%OUT_DIR%\%%E.txt"' not in msvc_runner
    ):
        fail("MSVC WDDM private ABI runner must compare and diagnose each endpoint inside its loop")
    for endpoint in ("KMD", "UMD"):
        if manifest.count(f"ABI_ENDPOINT_{endpoint}") != 2:
            fail(f"WDDM private ABI manifest must enforce one {endpoint} endpoint selection")
        if local_runner.count(f"-DABI_ENDPOINT_{endpoint}") != 2:
            fail(f"local WDDM private ABI runner must compile the {endpoint} endpoint once with GCC and Clang")
        if msvc_runner.count(f"/DABI_ENDPOINT_%%E") != 1:
            fail("MSVC WDDM private ABI runner must compile each endpoint through one shared loop")

    project_headers = [
        element.attrib.get("Include", "").replace("\\", "/")
        for element in root.findall(".//msbuild:ClInclude[@Include]", NAMESPACE)
    ]
    if project_headers.count("../shared/viogpu_wddm_abi.h") != 1:
        fail("full WDDM project must track the shared private ABI header exactly once")
    workflow = WORKFLOW_PATH.read_text(encoding="utf-8")
    if workflow.count('"viogpu/shared/viogpu_wddm_abi.h"') != 2 or workflow.count(
        '"viogpu/tests/wddm-private-abi/**"'
    ) != 2:
        fail("ARM64 workflow must trigger on the shared WDDM ABI and its fixture")
    if workflow.count(r"viogpu\tests\wddm-private-abi\run-msvc.cmd") != 1:
        fail("ARM64 workflow must run the WDDM private ABI MSVC endpoint gate exactly once")

    query = canonical_code(function_body("QueryUmdPrivateInfo", WDDM_DDI_CODE))
    # An exact output-size test rejected every user-mode driver not compiled
    # against this revision of VIOGPU_WDDM_ADAPTER_INFO - including the shipped
    # Mesa d3d10umd/Zink build - with STATUS_GRAPHICS_DRIVER_MISMATCH, so no D3D
    # device could ever open on this adapter.  Require only that the caller can
    # hold the self-describing ABI header.
    query_guard = (
        "adapter==NULL||queryAdapterInfo->pInputData!=NULL||queryAdapterInfo->InputDataSize!=0||"
        "queryAdapterInfo->pOutputData==NULL||"
        "queryAdapterInfo->OutputDataSize<sizeof(VIOGPU_WDDM_ABI_HEADER)"
    )
    if query.count(query_guard) != 1 or query.count("adapterInfo->Capabilities=VIOGPU_WDDM_CAPABILITIES_NONE;") != 1:
        fail("UMDRIVERPRIVATE must require zero input, a header-sized output, and zero capabilities")
    if "OutputDataSize!=sizeof(VIOGPU_WDDM_ADAPTER_INFO)" in query:
        fail("UMDRIVERPRIVATE must not demand an exact VIOGPU_WDDM_ADAPTER_INFO output size")
    # The reply is built locally and copied at the caller's length, so a short
    # buffer cannot be overrun through a full-structure pointer.
    for fragment in (
        "VIOGPU_WDDM_ADAPTER_INFO_WITH_QUEUE_DOMAINSlocal={};",
        "VIOGPU_WDDM_ADAPTER_INFO*adapterInfo=&local.AdapterInfo;",
        "InitializeAbiHeader(&adapterInfo->Header,sizeof(*adapterInfo));",
        "RtlCopyMemory(queryAdapterInfo->pOutputData,&local,copyLength);",
    ):
        if query.count(fragment) != 1:
            fail(f"UMDRIVERPRIVATE must build its reply locally and copy the fitting prefix: {fragment}")
    # The local reply is zero-initialized at declaration, which covers the whole
    # structure including any padding, before the header is stamped.
    zero_output = query.find("VIOGPU_WDDM_ADAPTER_INFO_WITH_QUEUE_DOMAINSlocal={};")
    initialize_header = query.find("InitializeAbiHeader(&adapterInfo->Header,sizeof(*adapterInfo));")
    if min(zero_output, initialize_header) < 0 or zero_output > initialize_header:
        fail("UMDRIVERPRIVATE must zero the complete reply before stamping the ABI header")
    if query.count("adapterInfo->ResetGeneration=resetGeneration;") != 1 or query.count(
        "adapter->QueryNativeContextReadiness(&capset,NULL,NULL,&resetGeneration,includeIdentity?&adapterLuid:NULL)"
    ) != 1:
        fail("UMDRIVERPRIVATE must publish the stable 64-bit readiness reset generation")
    for fragment in (
        "constBOOLEANincludeIdentity=queryAdapterInfo->OutputDataSize>=sizeof(VIOGPU_WDDM_ADAPTER_INFO_WITH_IDENTITY);",
        "constBOOLEANincludeQueueDomains=queryAdapterInfo->OutputDataSize>=sizeof(VIOGPU_WDDM_ADAPTER_INFO_WITH_QUEUE_DOMAINS);",
        "constsize_treplySize=includeQueueDomains?sizeof(local):includeIdentity?sizeof(VIOGPU_WDDM_ADAPTER_INFO_WITH_IDENTITY):sizeof(local.AdapterInfo);",
        "size_tcopyLength=queryAdapterInfo->OutputDataSize<replySize?queryAdapterInfo->OutputDataSize:replySize;",
        "local.Identity.Flags=VIOGPU_WDDM_ADAPTER_IDENTITY_VALID;",
        "local.Identity.AdapterLuidLowPart=adapterLuid.LowPart;",
        "local.Identity.AdapterLuidHighPart=static_cast<UINT>(adapterLuid.HighPart);",
        "local.Identity.NodeMask=1;",
    ):
        if query.count(fragment) != 1:
            fail(f"UMDRIVERPRIVATE must preserve the prefix and bound its optional OS identity: {fragment}")
    for fragment in (
        "FIELD_OFFSET(VIOGPU_WDDM_ADAPTER_INFO_WITH_QUEUE_DOMAINS,Identity)==128",
        "FIELD_OFFSET(VIOGPU_WDDM_ADAPTER_INFO_WITH_QUEUE_DOMAINS,QueueDomains)==160",
        "sizeof(local.QueueDomains)==32&&sizeof(local)==192",
        "if(includeQueueDomains){local.QueueDomains.Magic=VIOGPU_WDDM_QUEUE_DOMAIN_MAGIC;",
        "local.QueueDomains.Version=VIOGPU_WDDM_QUEUE_DOMAIN_VERSION;",
        "local.QueueDomains.Size=sizeof(local.QueueDomains);",
        "local.QueueDomains.Flags=VIOGPU_WDDM_QUEUE_DOMAIN_OWNED_ALLOCATIONS;",
        "local.QueueDomains.OwnerCreateSize=sizeof(VIOGPU_WDDM_CONTEXT_CREATE);",
        "local.QueueDomains.SharedCreateSize=sizeof(VIOGPU_WDDM_CONTEXT_CREATE_SHARED);",
        "local.QueueDomains.ContextInfoSize=sizeof(VIOGPU_WDDM_CONTEXT_INFO);",
    ):
        if query.count(fragment) != 1:
            fail(f"UMDRIVERPRIVATE must publish a complete owned-allocation domain trailer: {fragment}")
    if "local.QueueDomains.Reserved=" in query:
        fail("queue-domain reserved fields must remain zero in the initialized reply")
    if (
        query.count("adapterInfo->PriorityCount=1;") != 1
        or "adapterInfo->PriorityCount=capset.msm.priorities;" in query
    ):
        fail("UMDRIVERPRIVATE must expose only the context-owned priority-zero submitqueue")
    for fragment in (
        "switch(capset.msm.has_raytracing)",
        "caseVIRTGPU_CAP_BOOL_TRUE:hasRayTracing=1;break;",
        "caseVIRTGPU_CAP_BOOL_UNSUPPORTED_BY_HOST:caseVIRTGPU_CAP_BOOL_FALSE:break;",
        "default:returnSTATUS_GRAPHICS_DRIVER_MISMATCH;",
        "adapterInfo->HasRayTracing=hasRayTracing;",
    ):
        if query.count(fragment) != 1:
            fail(f"UMDRIVERPRIVATE must normalize the optional ray-tracing wire boolean: {fragment}")
    if "adapterInfo->HasRayTracing=capset.msm.has_raytracing;" in query:
        fail("UMDRIVERPRIVATE must not publish the optional wire boolean without normalization")
    if any(token in query for token in ("va_start", "va_size", "ContextId", "ResourceId", "PhysicalAddress")):
        fail("UMDRIVERPRIVATE must not expose VA ranges or KMD/transport identities")
    query_dispatch = canonical_code(function_body("VioGpuWddmQueryAdapterInfo", WDDM_DDI_CODE))
    if query_dispatch.count("if(pQueryAdapterInfo->Type==DXGKQAITYPE_UMDRIVERPRIVATE)") != 1 or query_dispatch.count(
        "status=QueryUmdPrivateInfo(adapter,pQueryAdapterInfo);"
    ) != 1:
        fail("QueryAdapterInfo must dispatch UMDRIVERPRIVATE through the current pre-v1 endpoint")

    if canonical_code(WDDM_DDI_HEADER_CODE).count("DXGKDDI_ESCAPEVioGpuWddmEscape;") != 1:
        fail("full WDDM must declare one dedicated Escape wrapper")
    escape_dispatch = canonical_code(function_body("VioGpuWddmEscape", WDDM_DDI_CODE))
    for fragment in (
        "hAdapter==NULL",
        "escape==NULL",
        "KeGetCurrentIrql()!=PASSIVE_LEVEL",
        "escape->hContext!=NULL||escape->PrivateDriverDataSize==sizeof(VIOGPU_WDDM_CONTEXT_INFO)",
        "returnQueryContextInfo(reinterpret_cast<VioGpuDod*>(hAdapter),escape);",
        "returnVioGpuDodEscape(hAdapter,escape);",
    ):
        if escape_dispatch.count(fragment) != 1:
            fail(f"full WDDM Escape dispatch must keep its context/private fallback boundary: {fragment}")
    for fragment in (
        "escape->PrivateDriverDataSize==sizeof(VIOGPU_WDDM_FENCE_INFO)",
        "returnQueryCompletedFenceInfo(reinterpret_cast<VioGpuDod*>(hAdapter),escape);",
    ):
        if escape_dispatch.count(fragment) != 1:
            fail(f"Escape must dispatch the exact context completion endpoint: {fragment}")
    for fragment in (
        "constBOOLEANpresentBlit=IsPresentBlitRequest(escape);",
        "if(presentBlit)",
        "returnPresentBlit(reinterpret_cast<VioGpuDod*>(hAdapter),escape);",
    ):
        if escape_dispatch.count(fragment) != 1:
            fail(f"Escape must dispatch the frame publication endpoint exactly once: {fragment}")
    blit_probe = canonical_code(function_body("IsPresentBlitRequest", WDDM_DDI_CODE))
    for fragment in (
        "IsCurrentAbiHeader(&probe.Header,sizeof(probe))&&probe.Opcode==VIOGPU_WDDM_ESCAPE_PRESENT_BLIT;",
    ):
        if blit_probe.count(fragment) != 1:
            fail(f"an escape may only be claimed as frame publication by its own header: {fragment}")
    present_blit = canonical_code(function_body("PresentBlit", WDDM_DDI_CODE))
    for fragment in (
        "escape->hContext!=NULL",
        "escape->Flags.Value!=0",
        "escape->PrivateDriverDataSize<=sizeof(VIOGPU_WDDM_PRESENT_BLIT)",
        "RtlCopyMemory(&request,escape->pPrivateDriverData,sizeof(request));",
        "request.Opcode!=VIOGPU_WDDM_ESCAPE_PRESENT_BLIT",
        "request.Format!=VIOGPU_WDDM_FORMAT_B8G8R8A8_UNORM",
        "request.PayloadSize!=escape->PrivateDriverDataSize-sizeof(VIOGPU_WDDM_PRESENT_BLIT)",
        "adapter->PublishPresentBlit(request.Width,request.Height,request.SourcePitch,payload,request.PayloadSize);",
    ):
        if present_blit.count(fragment) != 1:
            fail(f"frame publication endpoint must validate its request before publishing: {fragment}")
    # Only a composed frame matching the complete scanout may own it. A smaller
    # application swapchain is a successful no-op: failing it makes the UMD
    # reopen/back off the adapter, while copying it at the origin corrupts the
    # desktop with stale right/bottom bands.
    publish = canonical_code(function_body("VioGpuAdapter::PublishPresentBlit", VIOGPU_SOURCE))
    for fragment in (
        "constUINTscanoutWidth=m_FrameBufWidth;",
        "constUINTscanoutHeight=m_FrameBufHeight;",
        "m_pVioGpuDod->RecordDisplayValue(50,static_cast<LONG>(scanoutWidth));",
        "m_pVioGpuDod->RecordDisplayValue(51,static_cast<LONG>(scanoutHeight));",
        "if(width!=scanoutWidth||height!=scanoutHeight)",
        "m_pVioGpuDod->CountDisplayEvent(49);",
        "m_PublishedScanoutResourceId!=resourceId",
        "m_CtrlQueue.SetScanout(0,resourceId,scanoutWidth,scanoutHeight,0,0)",
        "m_PublishedScanoutResourceId=resourceId;",
        "m_CtrlQueue.TransferToHost2D(resourceId,0,scanoutWidth,scanoutHeight,0,0)",
        "m_CtrlQueue.ResFlush(resourceId,scanoutWidth,scanoutHeight,0,0)",
    ):
        if publish.count(fragment) != 1:
            fail(f"frame publication must target the scanned-out surface: {fragment}")
    geometry_reject = publish.find("if(width!=scanoutWidth||height!=scanoutHeight)")
    geometry_count = publish.find("m_pVioGpuDod->CountDisplayEvent(49);", geometry_reject)
    geometry_success = publish.find("returnSTATUS_SUCCESS;", geometry_count)
    first_copy = publish.find("RtlCopyMemory(")
    if geometry_reject < 0 or geometry_count < geometry_reject or \
       geometry_success < geometry_count or first_copy < geometry_success:
        fail("mismatched present geometry must succeed without copying or publishing")
    if "volatileLONGm_DisplayCounters[VioGpuDisplayCounterCount];" not in canonical_code(VIOGPU_HEADER_CODE) or \
       "VioGpuDisplayMmioFlipCalls=64," not in canonical_code(strip_cpp_comments_and_literals(MMIO_FLIP_HEADER.read_text())):
        fail("display diagnostics must keep independent slots for geometry and timing")
    for fragment in (
        "adapter->RecordDisplayValue(46,static_cast<LONG>(request.ReadbackUsec>MAXLONG?MAXLONG:request.ReadbackUsec));",
        "CountDisplayEvent(48);",
        'L"NativeDisplayBlitReadbackUsec"',
        'L"NativeDisplayScanoutRefreshes"',
        'L"NativeDisplayPresentGeometryRejects"',
        'L"NativeDisplayExpectedScanoutWidth"',
        'L"NativeDisplayExpectedScanoutHeight"',
        'L"NativeDisplayPresent2DStage"',
        'L"NativeDisplayPresent2DTransferStarts"',
        'L"NativeDisplayPresent2DTransferCompletions"',
        'L"NativeDisplayPresent2DTransferLastUsec"',
        'L"NativeDisplayPresent2DTransferMaxUsec"',
        'L"NativeDisplayPresent2DTransferResult"',
        'L"NativeDisplayPresent2DFlushStarts"',
        'L"NativeDisplayPresent2DFlushCompletions"',
        'L"NativeDisplayPresent2DFlushLastUsec"',
        'L"NativeDisplayPresent2DFlushMaxUsec"',
        'L"NativeDisplayPresent2DFlushResult"',
        'L"NativeDisplayPresent2DResourceId"',
    ):
        if fragment not in canonical_code(WDDM_DDI_CODE + VIOGPU_SOURCE):
            fail(f"display diagnostics must keep distinct counter ownership: {fragment}")
    present_2d = canonical_code(function_body("VioGpuAdapter::Present2DResource", VIOGPU_SOURCE))
    if "VioGpuResourceNativeAhb(*resourceState)" not in present_2d:
        fail("Native AHB Present2D must skip guest-to-host transfer before flushing")
    for fragment in (
        "m_pVioGpuDod->RecordDisplayValue(52,1);",
        "m_pVioGpuDod->CountDisplayEvent(53);",
        "m_CtrlQueue.TransferToHost2DSynchronous(",
        "m_pVioGpuDod->RecordDisplayValue(55,transferUsec);",
        "m_pVioGpuDod->RecordDisplayMaximum(56,transferUsec);",
        "m_pVioGpuDod->RecordDisplayValue(57,static_cast<LONG>(result));",
        "m_pVioGpuDod->CountDisplayEvent(54);",
        "m_pVioGpuDod->RecordDisplayValue(52,2);",
        "m_pVioGpuDod->CountDisplayEvent(58);",
        "m_CtrlQueue.FlushResourceSynchronous(",
        "m_pVioGpuDod->RecordDisplayValue(60,flushUsec);",
        "m_pVioGpuDod->RecordDisplayMaximum(61,flushUsec);",
        "m_pVioGpuDod->RecordDisplayValue(62,static_cast<LONG>(result));",
        "m_pVioGpuDod->CountDisplayEvent(59);",
        "m_pVioGpuDod->RecordDisplayValue(52,0);",
        "m_pVioGpuDod->RecordDisplayValue(63,static_cast<LONG>(resourceId));",
    ):
        if present_2d.count(fragment) != 1:
            fail(f"Present2D timing must retain exactly one stage marker: {fragment}")
    # The cached binding skips a scanout rebuild per frame, but only stays safe
    # while it starts at zero and every other path that re-points scanout 0
    # drops it: an uninitialised value that matched the framebuffer once made
    # the first publication skip its bind and paint onto the firmware's image.
    if canonical_code(function_body("VioGpuAdapter::VioGpuAdapter", VIOGPU_SOURCE)).count(
            "m_PublishedScanoutResourceId=0;") != 1:
        fail("the cached scanout binding must be initialised in the constructor")
    if VIOGPU_SOURCE.count("m_PublishedScanoutResourceId = 0;") != 7:
        fail("every scanout re-bind outside the publication path must drop the cached binding")
    color_present = canonical_code(function_body("VioGpuAdapter::PresentColorResource", VIOGPU_CODE))
    if color_present.count("m_PublishedScanoutResourceId=0;") != 1 or color_present.index("m_PublishedScanoutResourceId=0;") > color_present.index("m_CtrlQueue.SetScanoutSynchronous("):
        fail("the color present transaction must invalidate cached binding before changing scanout")
    target_transform = canonical_code(function_body("VioGpuAdapter::SetTargetTransform", VIOGPU_CODE))
    require_order(target_transform, ("WaitScanoutLifecycle()", "m_PublishedScanoutResourceId=0;",
                  "m_CtrlQueue.SetTargetTransform(", "KeReleaseMutex(&m_2DScanoutMutex,FALSE);"),
                  "a target transform must serialize and invalidate publication before host application")
    # The compositor programs its primary once and then draws into that memory
    # every frame. Nothing else moves those pixels, so the binding is recorded
    # wherever scanout 0 is pointed and republished on the display's cadence.
    if VIOGPU_SOURCE.count("RecordActiveScanout(") < 5:
        fail("every scanout binding must be recorded for the periodic refresh")
    refresh = canonical_code(function_body("VioGpuAdapter::RefreshActiveScanout", VIOGPU_SOURCE))
    request_refresh = canonical_code(function_body("VioGpuAdapter::RequestScanoutRefresh", VIOGPU_SOURCE))
    record_scanout = canonical_code(function_body("VioGpuAdapter::RecordActiveScanout", VIOGPU_SOURCE))
    scanout_constructor = canonical_code(function_body("VioGpuAdapter::VioGpuAdapter", VIOGPU_SOURCE))
    if "m_ExplicitPresentResourceId=0;" not in scanout_constructor or \
       "m_ActiveScanoutNativeAhb=FALSE;" not in scanout_constructor or \
       "InterlockedExchange(&m_ExplicitPresentResourceId,0);" not in record_scanout:
        fail("a new scanout binding must retain legacy refresh until a confirmed explicit Present")
    if "m_ActiveScanoutNativeAhb=nativeAhb;" not in record_scanout:
        fail("the active scanout record must retain the Native AHB discriminator")
    if "result==VioGpuHostContextConfirmed&&offset==0&&x==0&&y==0&&static_cast<UINT>(InterlockedCompareExchange(&m_ActiveScanoutResourceId,0,0))==resourceId&&static_cast<UINT>(InterlockedCompareExchange(&m_ActiveScanoutWidth,0,0))==width&&static_cast<UINT>(InterlockedCompareExchange(&m_ActiveScanoutHeight,0,0))==height" not in present_2d or \
       "InterlockedExchange(&m_ExplicitPresentResourceId,static_cast<LONG>(resourceId));" not in present_2d:
        fail("only a confirmed Present to the active binding may suppress duplicate refresh")
    for body in (request_refresh, refresh):
        if "InterlockedCompareExchange(&m_ExplicitPresentResourceId,0,0)" not in body:
            fail("both refresh scheduling and its queued worker must honor explicit primary publication")
    for fragment in (
        "InterlockedExchange(&m_ScanoutRefreshRequested,0)==0",
        "m_CtrlQueue.TransferToHost2DSynchronous(resourceId,0,width,height,0,0)",
        "m_CtrlQueue.FlushResourceSynchronous(resourceId,width,height,0,0,nativeScanout)==VioGpuHostContextConfirmed",
        "constBOOLEANnativeAhb=m_ActiveScanoutNativeAhb;",
        "constBOOLEANrefreshed=nativeAhb?",
        "m_CtrlQueue.FlushResourceSynchronous(resourceId,width,height,0,0,FALSE)==VioGpuHostContextConfirmed",
        "constBOOLEANoperationAcquired=AcquireNativeSubmitOperation();",
        "if(!operationAcquired){return;}",
        "ReleaseNativeSubmitOperation();",
    ):
        if refresh.count(fragment) != 1:
            fail(f"the periodic scanout refresh must move and lifetime-gate the bound surface: {fragment}")
    native_refresh = refresh.find("m_CtrlQueue.FlushResourceSynchronous(resourceId,width,height,0,0,FALSE)")
    native_transfer = refresh.find("m_CtrlQueue.TransferToHost2DSynchronous(resourceId,0,width,height,0,0)")
    if native_refresh < 0 or native_transfer < 0 or native_refresh > native_transfer:
        fail("Native AHB refresh must synchronously flush before the legacy transfer branch")
    # A native scanout is written by the owning context's GPU work, so the
    # refresh flushes it without a transfer.
    if "guestBlob||nativeScanout||m_CtrlQueue.TransferToHost2DSynchronous(" not in refresh:
        fail("the periodic scanout refresh must skip the transfer for a guest blob or a native scanout")
    if "m_CtrlQueue.TransferToHost2D(" in refresh or "m_CtrlQueue.ResFlush(" in refresh:
        fail("periodic refresh must not accumulate asynchronous descriptors ahead of native control")
    if canonical_code(function_body("VioGpuDod::DeliverCrtcVsync", VIOGPU_SOURCE)).count(
            "adapter->RequestScanoutRefresh();") != 1:
        fail("the scanout refresh must run on the display's own cadence")
    set_source_address = canonical_code(function_body("BindStandardPrimaryScanout", WDDM_DDI_CODE))
    # The compositor owns the scanout whenever it flips; latching it to the
    # user-mode driver's published surface froze the desktop on the last frame
    # an application published.
    if set_source_address.count("adapter->HasPublishedFrame();") != 1 or \
       set_source_address.count("keepPublishedFrame") != 3:
        fail("a flip must not replace a published frame with an empty primary")
    if "&nativeLayout,TRUE,FALSE)" not in set_source_address or \
       "(guestBlob||nativeAhb)?&guestLayout:NULL,FALSE,nativeAhb)" not in set_source_address:
        fail("primary binding must pass Native AHB identity through Set2DScanout")
    completed_fence_query = canonical_code(function_body("QueryCompletedFenceInfo", WDDM_DDI_CODE))
    for fragment in (
        "escape->hDevice==NULL",
        "escape->hContext==NULL",
        "escape->Flags.Value!=0",
        "escape->PrivateDriverDataSize!=sizeof(VIOGPU_WDDM_FENCE_INFO)",
        "RtlCopyMemory(&request,escape->pPrivateDriverData,sizeof(request));",
        "request.Opcode!=VIOGPU_WDDM_ESCAPE_GET_COMPLETED_FENCE",
        "request.CompletedFence!=0",
        "request.ResetGeneration!=0",
        "request.ContextId!=0",
        "!ExAcquireRundownProtection(&context->Operations)",
        "context->Device!=device",
        "!adapter->IsDriverActive()",
        "VioGpuAdapter::AcquireNativeContextSnapshot(NativeRegistration(context),&snapshot)",
        "snapshot.ResetGeneration!=request.ExpectedResetGeneration",
        "response.CompletedFence=QueryContextCompletedUmdFence(context);",
        "RtlCopyMemory(escape->pPrivateDriverData,&response,sizeof(response));",
        "VioGpuAdapter::ReleaseNativeContextSnapshot(&snapshot);",
        "ExReleaseRundownProtection(&context->Operations);",
    ):
        if fragment not in completed_fence_query:
            fail(f"completed-fence Escape must keep its exact context/generation contract: {fragment}")
    completion_order = (
        "ExAcquireRundownProtection(&context->Operations)",
        "VioGpuAdapter::AcquireNativeContextSnapshot(NativeRegistration(context),&snapshot)",
        "response.CompletedFence=QueryContextCompletedUmdFence(context);",
        "RtlCopyMemory(escape->pPrivateDriverData,&response,sizeof(response));",
        "VioGpuAdapter::ReleaseNativeContextSnapshot(&snapshot);",
        "ExReleaseRundownProtection(&context->Operations);",
    )
    completion_positions = [completed_fence_query.find(fragment) for fragment in completion_order]
    if any(position < 0 for position in completion_positions) or completion_positions != sorted(completion_positions):
        fail("completed-fence query must publish only while context and Native Context ownership are held")

    context_query_body = function_body("QueryContextInfo", WDDM_DDI_CODE)
    context_query = canonical_code(context_query_body)
    query_requirements = (
        "KeGetCurrentIrql()!=PASSIVE_LEVEL",
        "escape->hDevice==NULL",
        "escape->hContext==NULL",
        "escape->Flags.Value!=0",
        "escape->pPrivateDriverData==NULL",
        "escape->PrivateDriverDataSize!=sizeof(VIOGPU_WDDM_CONTEXT_INFO)",
        "RtlCopyMemory(&request,escape->pPrivateDriverData,sizeof(request));",
        "!IsCurrentAbiHeader(&request.Header,sizeof(request))",
        "request.Opcode!=VIOGPU_WDDM_ESCAPE_GET_CONTEXT_INFO",
        "request.Flags!=VIOGPU_WDDM_ESCAPE_FLAGS_NONE",
        "request.ExpectedResetGeneration==0",
        "request.VaStart!=0",
        "request.VaSize!=0",
        "request.ResetGeneration!=0",
        "request.ContextId!=0",
        "context->Device!=device",
        "device->Adapter!=adapter",
        "!adapter->IsDriverActive()",
        "snapshot.ResetGeneration!=request.ExpectedResetGeneration",
        "snapshot.VaStart==0",
        "snapshot.VaSize==0",
        "(snapshot.VaStart&(PAGE_SIZE-1))!=0",
        "(snapshot.VaSize&(PAGE_SIZE-1))!=0",
        "vaEnd<snapshot.VaStart",
    )
    for fragment in query_requirements:
        if context_query.count(fragment) != 1:
            fail(f"GET_CONTEXT_INFO must enforce its exact context-scoped input/output contract: {fragment}")
    if any(
        token in context_query
        for token in (
            "QueryNativeContextReadiness",
            "capset",
            "ResourceId",
            "BlobId",
            "PhysicalAddress",
        )
    ):
        fail("GET_CONTEXT_INFO must not substitute adapter-wide data or expose KMD/transport identities")

    acquire_context = context_query.find("if(!ExAcquireRundownProtection(&context->Operations))")
    validate_identity = context_query.find("context->Signature!=VIOGPU_WDDM_CONTEXT_SIGNATURE")
    acquire_snapshot = context_query.find(
        "VioGpuAdapter::AcquireNativeContextSnapshot(NativeRegistration(context),&snapshot)"
    )
    validate_va = context_query.find("snapshot.ResetGeneration!=request.ExpectedResetGeneration")
    publish = context_query.find("RtlCopyMemory(escape->pPrivateDriverData,&response,sizeof(response));")
    release_snapshot = context_query.find("VioGpuAdapter::ReleaseNativeContextSnapshot(&snapshot);")
    release_context = context_query.find("ExReleaseRundownProtection(&context->Operations);")
    query_sequence = (
        acquire_context,
        validate_identity,
        acquire_snapshot,
        validate_va,
        publish,
        release_snapshot,
        release_context,
    )
    if min(query_sequence) < 0 or list(query_sequence) != sorted(query_sequence):
        fail("GET_CONTEXT_INFO must hold context and native snapshots through final response publication")
    if context_query.count("ExAcquireRundownProtection(&context->Operations)") != 1 or context_query.count(
        "ExReleaseRundownProtection(&context->Operations);"
    ) != 1:
        fail("GET_CONTEXT_INFO must use one balanced context rundown interval")
    if context_query.count("VioGpuAdapter::AcquireNativeContextSnapshot(") != 1 or context_query.count(
        "VioGpuAdapter::ReleaseNativeContextSnapshot(&snapshot);"
    ) != 1:
        fail("GET_CONTEXT_INFO must use one balanced native-context snapshot")
    response_assignments = (
        "InitializeAbiHeader(&response.Header,sizeof(response));",
        "response.Opcode=VIOGPU_WDDM_ESCAPE_GET_CONTEXT_INFO;",
        "response.Flags=VIOGPU_WDDM_ESCAPE_FLAGS_NONE;",
        "response.ExpectedResetGeneration=request.ExpectedResetGeneration;",
        "response.VaStart=snapshot.VaStart;",
        "response.VaSize=snapshot.VaSize;",
        "response.ResetGeneration=snapshot.ResetGeneration;",
        "response.ContextId=snapshot.ContextId;",
    )
    for fragment in response_assignments:
        if context_query.count(fragment) != 1:
            fail(f"GET_CONTEXT_INFO may publish only the exact zero-initialized response: {fragment}")
    if context_query.count("RtlCopyMemory(escape->pPrivateDriverData,&response,sizeof(response));") != 1:
        fail("GET_CONTEXT_INFO must publish one immutable local response snapshot")

    create = canonical_code(function_body("VioGpuWddmCreateContext", WDDM_DDI_CODE))
    create_requirements = (
        "KeGetCurrentIrql()!=PASSIVE_LEVEL",
        "createContext->EngineAffinity!=1",
        "constULONGcontextClassFlags=createContext->Flags.Value&~VIOGPU_WDDM_CONTEXT_CLASS_FLAG_MASK;",
        "constBOOLEANsystemContext=createContext->Flags.SystemContext!=0;",
        "constBOOLEANgdiContext=createContext->Flags.GdiContext!=0;",
        "constBOOLEANhasPrivateData=createContext->pPrivateDriverData!=NULL||createContext->PrivateDriverDataSize!=0;",
        "device->Adapter->RecordNativeCreateContextDiagnostic(createContext->Flags.Value,createContext->NodeOrdinal,createContext->EngineAffinity,createContext->PrivateDriverDataSize);",
        "if(systemContext&&gdiContext){returnSTATUS_INVALID_PARAMETER;}",
        "contextType=VioGpuWddmContextSystem;",
        "contextType=VioGpuWddmContextGdi;",
        "contextType=hasPrivateData?VioGpuWddmContextNative:VioGpuWddmContextGdi;",
        "createContext->pPrivateDriverData==NULL",
        "createContext->PrivateDriverDataSize!=sizeof(VIOGPU_WDDM_CONTEXT_CREATE)",
        "RtlCopyMemory(&privateData,createContext->pPrivateDriverData,sizeof(privateData));",
        "!IsCurrentAbiHeader(&privateData.Header,sharedDomain?sizeof(sharedData):sizeof(privateData))",
        "privateData.ExpectedResetGeneration==0",
        "privateData.Flags!=(sharedDomain?VIOGPU_WDDM_CONTEXT_SHARED_DOMAIN:VIOGPU_WDDM_CONTEXT_FLAGS_NONE)",
        "createContext->PrivateDriverDataSize!=sizeof(VIOGPU_WDDM_CONTEXT_CREATE_SHARED)",
        "sharedData.AllocationContextId==0||sharedData.Reserved!=0",
        "AttachNativeDomain(context,sharedData.AllocationContextId,privateData.ExpectedResetGeneration)",
        "PublishNativeDomain(context);",
        "privateData.Reserved!=0",
        "elseif(createContext->pPrivateDriverData!=NULL||createContext->PrivateDriverDataSize!=0)",
        "context->RuntimeContext=NULL;",
        "context->Type=contextType;",
        "context->NativeContext.State=contextType==VioGpuWddmContextNative?VioGpuNativeContextAllocated:VioGpuNativeContextDead;",
        "device->Adapter->CreateNativeContext(&context->NativeContext,privateData.ExpectedResetGeneration)",
        "contextType==VioGpuWddmContextGdi?256:VIOGPU_WDDM_ALLOCATION_LIST_SIZE",
        "contextType==VioGpuWddmContextGdi?256:VIOGPU_WDDM_PATCH_LIST_SIZE",
    )
    for fragment in create_requirements:
        if create.count(fragment) != 1:
            fail(f"CreateContext must enforce exact native, system, and GDI context contracts: {fragment}")
    if "returnSTATUS_NOT_SUPPORTED;" in create:
        fail(
            "CreateContext must not return STATUS_NOT_SUPPORTED: dxgkrnl rejects it as an "
            "invalid NTSTATUS and fails the owning D3D device creation"
        )
    if "ProbeForRead(" in create:
        fail("CreateContext must snapshot dxgkrnl-owned private data without probing it as a user address")
    create_snapshot = create.find("RtlCopyMemory(&privateData,createContext->pPrivateDriverData,sizeof(privateData));")
    create_validation = create.find("!IsCurrentAbiHeader(&privateData.Header,sharedDomain?sizeof(sharedData):sizeof(privateData))")
    if create_snapshot < 0 or create_validation < 0 or create_snapshot > create_validation:
        fail("CreateContext must snapshot its private data before validating the current pre-v1 contract")
    domain_destroy = canonical_code(function_body("VioGpuWddmDestroyContext", WDDM_DDI_CODE))
    if not 0 <= domain_destroy.find("CloseNativeDomain(context)") < domain_destroy.find("BeginContextSubmissionRundown(context)"):
        fail("owner domain references must gate destruction before scheduler rundown")
    child_retirement = (
        "if(InterlockedCompareExchange(&context->UnconfirmedHostUse,0,0)!=0&&"
        "!adapter->IsNativeContextResetRetired(context->DomainResetGeneration))"
        "{adapter->RequestHardwareResetAtAnyIrql();returnSTATUS_GRAPHICS_ALLOCATION_BUSY;}"
    )
    if domain_destroy.count(child_retirement) != 1 or not (
        0 <= domain_destroy.find(child_retirement) <
        domain_destroy.find("DetachNativeDomain(context);") <
        domain_destroy.find("DeferNativeContextDestroy(context,adapter,&deferred)") <
        domain_destroy.find("DestroyNativeContext(&context->NativeContext,&released)") <
        domain_destroy.find("RemoveNativeImportsForContext(context);")
    ):
        fail("child detach needs confirmed retirement; only real owner teardown may remove imports")
    if domain_destroy.count("RemoveNativeImportsForContext(context);") != 1:
        fail("child teardown must not discard import records for a live shared host context")
    quarantine = canonical_code(function_body("QuarantineSubmission", WDDM_DDI_CODE))
    sticky_host_use = (
        "if(context->DomainOwner!=NULL&&submission->ImportsHostIssued&&!submission->ImportsGpuRetired)"
        "{InterlockedExchange(&context->UnconfirmedHostUse,1);}"
    )
    if quarantine.count(sticky_host_use) != 1 or not (
        quarantine.find("KeAcquireSpinLock(&context->SubmissionLock,&oldIrql)") <
        quarantine.find(sticky_host_use) < quarantine.find("RemoveEntryList(&submission->ContextEntry.Link)")
    ):
        fail("quarantine must preserve uncertain child host use before draining its software references")
    if create.count("context->UnconfirmedHostUse=0;") != 1 or "UnconfirmedHostUse" in canonical_code(
        function_body("InvalidateContextUmdFenceTracker", WDDM_DDI_CODE)
    ):
        fail("only construction may clear uncertain child host use, never fence invalidation")
    share = canonical_code(function_body("HandleNativeShareEscapeLocked", WDDM_DDI_CODE))
    child_share_gate = "elseif((status=AdmitNativeDomainShareUse(context))!=STATUS_SUCCESS){*stage=12;}"
    if share.count(child_share_gate) != 1 or not (
        share.find("*stage=6;status=STATUS_INVALID_HANDLE;") < share.find(child_share_gate) <
        share.find("AcquireNativeShareRegistry(TRUE)")
    ):
        fail("owned-allocation child domains must reject native share escapes before registry or host use")
    domain_code = strip_cpp_comments_and_literals((PROJECT_DIR / "wddm_runtime_domain.inc").read_text())
    domain_share = canonical_code(function_body("AdmitNativeDomainShareUse", domain_code))
    for fragment in (
        "KeAcquireSpinLock(&context->Device->DomainLock,&oldIrql);",
        "if(context->DomainOwner!=NULL||context->DomainEverShared){status=STATUS_NOT_SUPPORTED;}",
        "elseif(context->DomainClosing){status=STATUS_DEVICE_NOT_READY;}",
        "else{context->DomainExternalUse=TRUE;}",
        "KeReleaseSpinLock(&context->Device->DomainLock,oldIrql);",
    ):
        if domain_share.count(fragment) != 1:
            fail(f"native sharing and multi-context owned domains must be mutually exclusive: {fragment}")
    domain_attach = canonical_code(function_body("AttachNativeDomain", domain_code))
    for fragment in (
        "owner->DomainOwner!=NULL||owner->DomainExternalUse||owner->DomainChildren==MAXULONG",
        "++owner->DomainChildren;owner->DomainEverShared=TRUE;child->DomainOwner=owner;",
        "child->DomainContextId=owner->DomainContextId;child->DomainResetGeneration=owner->DomainResetGeneration;",
    ):
        if domain_attach.count(fragment) != 1:
            fail(f"domain child admission must reserve owned-only scope and capture its immutable epoch: {fragment}")
    if any(token in canonical_code(function_body("DetachNativeDomain", domain_code)) for token in (
        "DomainEverShared=", "DomainExternalUse=", "DomainResetGeneration="
    )):
        fail("child detach must not reopen native sharing or discard its captured retirement epoch")
    domain_render = canonical_code(function_body("VioGpuWddmRender", WDDM_DDI_CODE))
    imported_render_gate = (
        "if(NT_SUCCESS(status)&&context->DomainOwner!=NULL&&"
        "(command->Flags&VIOGPU_WDDM_RENDER_IMPORTED_REFERENCES)!=0){status=STATUS_NOT_SUPPORTED;}"
    )
    if domain_render.count(imported_render_gate) != 1 or not (
        domain_render.find("status=ValidateCommandHeader(") < domain_render.find(imported_render_gate) <
        domain_render.find("status=ValidateNativeSubmitPacket(") <
        domain_render.find("status=AcquireRenderAllocationReferences(")
    ):
        fail("owned-allocation child domains must reject imported Render before pinning or publication")

    allocation_header = canonical_code(WDDM_DDI_HEADER_CODE)
    if allocation_header.count("VIOGPU_WDDM_ALLOCATION_INFOPrivateData;") != 1:
        fail("each KMD allocation must retain one exact private-data snapshot")
    if allocation_header.count("SIZE_TBackingSize;") != 1 or "SIZE_TSize;" in allocation_header:
        fail("each KMD allocation must distinguish its page-aligned backing from the logical private-data size")
    open_wrapper_matches = re.findall(
        r"\bstruct\s+VIOGPU_WDDM_OPEN_ALLOCATION\s*\{(.*?)\}\s*;",
        WDDM_DDI_HEADER_CODE,
        re.DOTALL,
    )
    open_wrapper = canonical_code(open_wrapper_matches[0]) if len(open_wrapper_matches) == 1 else ""
    for required in (
        "VIOGPU_WDDM_DEVICE*Device;",
        "BOOLEANReadOnly;",
    ):
        if open_wrapper.count(required) != 1:
            fail(f"each open allocation must retain its owning device and access contract: {required}")

    create_allocation = canonical_code(function_body("VioGpuWddmCreateAllocation", WDDM_DDI_CODE))
    create_resource_guard = (
        "constBOOLEANresourceShareValid=createAllocation!=NULL&&"
        "IsValidResourceSharePrivateData(createAllocation->pPrivateDriverData,createAllocation->PrivateDriverDataSize);"
    )
    if create_allocation.count(create_resource_guard) != 1 or create_allocation.count("||!resourceShareValid)") != 1:
        fail("CreateAllocation must accept only absent or zero-copy share resource-private data")
    resource_share_validator = canonical_code(function_body("IsValidResourceSharePrivateData", WDDM_DDI_CODE))
    for fragment in (
        "if(data==NULL&&size==0){returnTRUE;}",
        "if(data==NULL||size!=sizeof(VIOGPU_WDDM_RESOURCE_SHARE)){returnFALSE;}",
        "__try{RtlCopyMemory(&share,data,sizeof(share));}__except(EXCEPTION_EXECUTE_HANDLER){returnFALSE;}",
        "IsCurrentAbiHeader(&share.Header,sizeof(share))",
        "share.ShareKey!=0",
        "(share.Flags&~VIOGPU_WDDM_RESOURCE_SHARE_NATIVE_SURFACE)==0&&share.Reserved[0]==0&&share.Reserved[1]==0",
    ):
        if resource_share_validator.count(fragment) != 1:
            fail(f"resource-private share data must be validated exactly: {fragment}")
    create_private_copy_guard = (
        "__try{RtlCopyMemory(&privateData,allocationInfo->pPrivateDriverData,sizeof(privateData));}"
        "__except(EXCEPTION_EXECUTE_HANDLER){status=STATUS_INVALID_USER_BUFFER;break;}"
    )
    if create_allocation.count(create_private_copy_guard) != 1:
        fail("CreateAllocation must convert an invalid UMD private-data pointer into STATUS_INVALID_USER_BUFFER")
    create_allocation_sequence = (
        "allocationInfo->PrivateDriverDataSize!=sizeof(VIOGPU_WDDM_ALLOCATION_INFO)",
        "VIOGPU_WDDM_ALLOCATION_INFOprivateData={};",
        "RtlCopyMemory(&privateData,allocationInfo->pPrivateDriverData,sizeof(privateData));",
        "status=ValidateAllocationPrivate(&privateData,&alignedSize);",
        "allocation->PrivateData=privateData;",
        "allocation->BackingSize=alignedSize;",
        "InitializeAllocationInfo(allocationInfo,allocation,alignedSize);",
    )
    create_allocation_offsets = [create_allocation.find(fragment) for fragment in create_allocation_sequence]
    if min(create_allocation_offsets) < 0 or create_allocation_offsets != sorted(create_allocation_offsets):
        fail("CreateAllocation must validate and retain the exact UMD private-data snapshot before publication")
    for fragment in create_allocation_sequence:
        if create_allocation.count(fragment) != 1:
            fail(f"CreateAllocation private-data identity must be unique: {fragment}")

    open_allocation = canonical_code(function_body("VioGpuWddmOpenAllocation", WDDM_DDI_CODE))
    open_guard = (
        "openAllocation->SubresourceIndex!=0||(openAllocation->Flags.Value&~3)!=0||"
        "!IsValidOpenResourceShare(openAllocation))"
    )
    if open_allocation.count(open_guard) != 1:
        fail("OpenAllocation must reject unknown flags and accept only zero-copy share resource-private data")
    open_private_copy_guard = (
        "__try{RtlCopyMemory(&privateData,openInfo->pPrivateDriverData,sizeof(privateData));}"
        "__except(EXCEPTION_EXECUTE_HANDLER){status=STATUS_INVALID_USER_BUFFER;break;}"
    )
    if open_allocation.count(open_private_copy_guard) != 1:
        fail("OpenAllocation must convert an invalid UMD private-data pointer into STATUS_INVALID_USER_BUFFER")
    open_allocation_sequence = (
        "openInfo->PrivateDriverDataSize!=sizeof(VIOGPU_WDDM_ALLOCATION_INFO)",
        "VIOGPU_WDDM_ALLOCATION_INFOprivateData={};",
        "RtlCopyMemory(&privateData,openInfo->pPrivateDriverData,sizeof(privateData));",
        "allocation=static_cast<VIOGPU_WDDM_ALLOCATION*>(dxgkInterface->DxgkCbAcquireHandleData(&getHandleData,&releaseHandle));",
        "RtlCompareMemory(&privateData,&allocation->PrivateData,sizeof(privateData))!=sizeof(privateData)",
        "if(!ReferenceDevice(device))",
        "deviceAllocation->Device=device;",
        "deviceAllocation->ReadOnly=openAllocation->Flags.ReadOnly;",
        "openInfo->hDeviceSpecificAllocation=deviceAllocation;",
    )
    open_allocation_offsets = [open_allocation.find(fragment) for fragment in open_allocation_sequence]
    if min(open_allocation_offsets) < 0 or open_allocation_offsets != sorted(open_allocation_offsets):
        fail("OpenAllocation must resolve the KMD object and compare its exact private-data snapshot before publication")
    for fragment in open_allocation_sequence:
        if open_allocation.count(fragment) != 1:
            fail(f"OpenAllocation private-data identity must be unique: {fragment}")
    # WDDM 2.0 rejects the WDDM 1.x handle lookup outright; every acquired pin
    # is released once, before the iteration can break out of the loop.
    if "DxgkCbGetHandleData" in WDDM_DDI_CODE or "DxgkCbGetHandleData" in VIOGPU_CODE:
        fail("a WDDM 2.0 miniport must not call the WDDM 1.x DxgkCbGetHandleData callback")
    require_order(
        open_allocation,
        (
            "DXGKARG_RELEASE_HANDLEreleaseHandle=NULL;",
            "dxgkInterface->DxgkCbAcquireHandleData(&getHandleData,&releaseHandle)",
            "status=ReferenceAllocationOpen(allocation,device->Adapter);",
            "if(releaseHandle!=NULL){DXGKARGCB_RELEASEHANDLEDATArelease={};release.ReleaseHandle=releaseHandle;"
            "release.Type=DXGK_HANDLE_ALLOCATION;dxgkInterface->DxgkCbReleaseHandleData(release);}"
            "if(status!=STATUS_SUCCESS){break;}",
            "openInfo->hDeviceSpecificAllocation=deviceAllocation;",
        ),
        "OpenAllocation must release its dxgkrnl handle pin exactly once before leaving the iteration",
    )
    if open_allocation.count("DxgkCbReleaseHandleData(") != 1 or open_allocation.count("break;") != 3:
        fail("OpenAllocation must have one release and no break path that skips it")
    if re.search(r"(?:openAllocation|mutableOpenAllocation)->(?:SubresourceOffset|Pitch)=", open_allocation):
        fail("OpenAllocation must not publish conditional GDI aperture outputs for the current segment")
    rollback_sequence = (
        "deviceAllocation->Signature=0;",
        "DereferenceDevice(deviceAllocation->Device);",
        "deletedeviceAllocation;",
        "openAllocation->pOpenAllocation[index].hDeviceSpecificAllocation=NULL;",
    )
    rollback_start = open_allocation.find("if(!NT_SUCCESS(status))")
    rollback = open_allocation[rollback_start:] if rollback_start >= 0 else ""
    rollback_offsets = [rollback.find(fragment) for fragment in rollback_sequence]
    if min(rollback_offsets) < 0 or rollback_offsets != sorted(rollback_offsets):
        fail("OpenAllocation rollback must release every published wrapper and its device reference symmetrically")
    if open_allocation.count("ReferenceDevice(device)") != 1 or open_allocation.count(
        "DereferenceDevice(deviceAllocation->Device);"
    ) != 1:
        fail("OpenAllocation must hold exactly one device reference per published wrapper")

    close_body = function_body("VioGpuWddmCloseAllocation", WDDM_DDI_CODE)
    close_allocation = canonical_code(close_body)
    close_owner_guard = (
        "deviceAllocation==NULL||deviceAllocation->Signature!=VIOGPU_WDDM_OPEN_ALLOCATION_SIGNATURE||"
        "deviceAllocation->Device!=device"
    )
    close_duplicate_guard = (
        "closeAllocation->pOpenHandleList[previousIndex]==closeAllocation->pOpenHandleList[index]"
    )
    close_validate = close_allocation.find(close_owner_guard)
    close_duplicate = close_allocation.find(close_duplicate_guard)
    close_validation_loop_end = close_allocation.find(
        "for(UINTindex=0;index<closeAllocation->NumAllocations;++index)",
        close_duplicate + len(close_duplicate_guard),
    )
    close_invalidate = close_allocation.find("deviceAllocation->Signature=0;", close_validation_loop_end)
    close_release = close_allocation.find("DereferenceDevice(deviceAllocation->Device);", close_invalidate)
    close_delete = close_allocation.find("deletedeviceAllocation;", close_release)
    if min(close_validate, close_duplicate, close_validation_loop_end, close_invalidate, close_release, close_delete) < 0 or not (
        close_validate < close_duplicate < close_validation_loop_end < close_invalidate < close_release < close_delete
    ):
        fail("CloseAllocation must validate ownership and uniqueness before releasing wrappers and device references")
    if close_allocation.count(close_duplicate_guard) != 1 or close_allocation.count(
        "DereferenceDevice(deviceAllocation->Device);"
    ) != 1:
        fail("CloseAllocation must reject duplicate handles and release each wrapper reference exactly once")
    if close_allocation.count(
        "deviceAllocation->Device!=device||!IsOwnedAllocation(deviceAllocation->Allocation,device->Adapter)"
    ) != 1:
        fail("CloseAllocation must validate the wrapped allocation and resource ownership before releasing it")

    destroy_allocation = canonical_code(function_body("VioGpuWddmDestroyAllocation", WDDM_DDI_CODE))
    if destroy_allocation.count("!IsOwnedAllocation(allocation,adapter)") != 1:
        fail("DestroyAllocation must validate allocation resource ownership before using the batch")
    detach_allocation = canonical_code(function_body("DetachAllocationNativeContext", WDDM_DDI_CODE))
    if (
        destroy_allocation.count("DetachAllocationNativeContext(allocation)") != 1
        or "UnregisterNativeAllocationRange(allocation)" in destroy_allocation
        or "UnregisterNativeAllocationRange(allocation)" in detach_allocation
        or "DereferenceNativeContextAllocation" in detach_allocation
    ):
        fail("DestroyAllocation must route each native owner detach through one atomic retry-safe helper")
    destroy_duplicate_guard = (
        "destroyAllocation->pAllocationList[previousIndex]==destroyAllocation->pAllocationList[index]"
    )
    destroy_duplicate = destroy_allocation.find(destroy_duplicate_guard)
    destroy_validation_loop_end = destroy_allocation.find(
        "VIOGPU_WDDM_RESOURCE*resource=NULL;",
        destroy_duplicate + len(destroy_duplicate_guard),
    )
    destroy_delete = destroy_allocation.find("deleteallocation;", destroy_validation_loop_end)
    if (
        destroy_allocation.count(destroy_duplicate_guard) != 1
        or min(destroy_duplicate, destroy_validation_loop_end, destroy_delete) < 0
        or not destroy_duplicate < destroy_validation_loop_end < destroy_delete
    ):
        fail("DestroyAllocation must reject duplicate handles before deleting any allocation")

    validate = canonical_code(function_body("ValidateCommandHeader", WDDM_DDI_CODE))
    validate_requirements = (
        "header->ExpectedResetGeneration!=resetGeneration",
        "header->AllocationReferenceCount==0",
        "header->AllocationReferenceCount!=patchListSize",
        "header->AllocationReferencesOffset!=sizeof(*header)",
        "!VioGpuNativeImportTableValid(header,referencesEnd,commandLength)",
        "header->CommandStreamSize<sizeof(ULONGLONG)",
        "reference->AllocationIndex>=allocationListSize",
        "reference->AllocationIndex!=patch->AllocationIndex",
        "reference->AllocationOffset+reference->Length<reference->AllocationOffset",
        "reference->AllocationOffset!=patch->AllocationOffset",
        "reference->PatchOffset!=patch->PatchOffset-header->CommandStreamOffset",
        "(reference->PatchOffset&(sizeof(ULONG)-1))!=0",
        "patch->Reserved!=0",
        "deviceAllocation->Device!=device",
        "allocation->NativeContext==nativeContext->Registration",
        "allocation->ContextGeneration==nativeContext->Generation",
        "allocation->ContextResetGeneration==nativeContext->ResetGeneration",
        "allocation->ContextId==nativeContext->ContextId",
        "reference->AllocationOffset>deviceAllocation->Allocation->PrivateData.Size",
        "reference->Length>deviceAllocation->Allocation->PrivateData.Size-reference->AllocationOffset",
        "allocationEntry->Reserved!=0",
        "deviceAllocation->ReadOnly&&(reference->Flags&VIOGPU_WDDM_REFERENCE_WRITE)!=0",
    )
    for fragment in validate_requirements:
        if validate.count(fragment) != 1:
            fail(f"Render private ABI validation is missing its bounded identity check: {fragment}")
    for forbidden in (
        "HostState",
        "PlacementValid",
        "ResourceId",
        "BlobId",
        "BoundGeneration",
        "BoundResetGeneration",
        "BoundContextId",
        "SegmentId",
        "PhysicalAddress",
    ):
        if forbidden in validate:
            fail(f"Render must not require pre-Patch residency or placement state: {forbidden}")
    if "patch->Value" in validate:
        fail("Render must accept UMD-selected SlotId values while rejecting the reserved patch bits")
    if validate.find("header->CommandStreamSize<sizeof(ULONGLONG)") > validate.find(
        "header->CommandStreamSize-sizeof(ULONGLONG)"
    ):
        fail("Render must prove the command stream can hold a patch before subtracting patch width")

    overlap_condition = (
        "patch->PatchOffset<previousPatch->PatchOffset+sizeof(ULONGLONG)&&"
        "previousPatch->PatchOffset<patch->PatchOffset+sizeof(ULONGLONG)"
    )
    overlap_blocks = [
        canonical_code(body)
        for condition, body, _, _ in if_blocks(function_body("ValidateCommandHeader", WDDM_DDI_CODE))
        if canonical_code(condition) == overlap_condition
    ]
    if validate.count("for(UINTpreviousIndex=0;previousIndex<index;++previousIndex)") != 1 or overlap_blocks != [
        "returnSTATUS_INVALID_PARAMETER;"
    ]:
        fail("Render must reject duplicate or overlapping 8-byte patch slots")

    render_body = function_body("VioGpuWddmRender", WDDM_DDI_CODE)
    render = canonical_code(render_body)
    render_requirements = (
        "render->CommandLength>VIOGPU_WDDM_DMA_BUFFER_SIZE",
        "BYTE*commandSnapshot=NULL;",
        "D3DDDI_PATCHLOCATIONLIST*patchSnapshot=NULL;",
        "commandSnapshot=new(NonPagedPoolNx)BYTE[render->CommandLength];",
        "patchSnapshot=new(NonPagedPoolNx)D3DDDI_PATCHLOCATIONLIST[render->PatchLocationListInSize];",
    )
    for fragment in render_requirements:
        if render.count(fragment) != 1:
            fail(f"Render must bound and allocate its nonpaged input snapshots exactly once: {fragment}")

    probe_command = render.find("ProbeForRead(const_cast<PVOID>(render->pCommand),render->CommandLength,1);")
    copy_command = render.find("RtlCopyMemory(commandSnapshot,render->pCommand,render->CommandLength);")
    probe_patch = render.find("ProbeForRead(render->pPatchLocationListIn,patchBytes,__alignof(D3DDDI_PATCHLOCATIONLIST));")
    copy_patch = render.find("RtlCopyMemory(patchSnapshot,render->pPatchLocationListIn,patchBytes);")
    snapshot_command = render.find(
        "constVIOGPU_WDDM_RENDER_COMMAND*command="
        "reinterpret_cast<constVIOGPU_WDDM_RENDER_COMMAND*>(commandSnapshot);"
    )
    validate_call = render.find(
        "status=ValidateCommandHeader(command,render->CommandLength,context->Device,render->pAllocationList,"
        "render->AllocationListSize,patchSnapshot,render->PatchLocationListInSize,&nativeContext);"
    )
    snapshot_sequence = (probe_command, copy_command, probe_patch, copy_patch, snapshot_command, validate_call)
    if min(snapshot_sequence) < 0 or list(snapshot_sequence) != sorted(snapshot_sequence):
        fail("Render must snapshot command and patch inputs before validating their shared identity")
    for fragment in (
        "RtlCopyMemory(commandSnapshot,render->pCommand,render->CommandLength);",
        "RtlCopyMemory(patchSnapshot,render->pPatchLocationListIn,patchBytes);",
    ):
        if render.count(fragment) != 1:
            fail(f"Render input snapshot must be unique: {fragment}")

    generation_check = render.find(
        "if(NT_SUCCESS(status)&&"
        "!nativeContext.Adapter->IsNativeContextGenerationCurrent(nativeContext.Generation,nativeContext.ResetGeneration))"
    )
    if generation_check < 0 or generation_check < validate_call:
        fail("Render must revalidate its reset generation after private ABI validation")

    publication_blocks = [
        (canonical_code(condition), canonical_code(body), start)
        for condition, body, start, _ in if_blocks(render_body)
        if "RtlCopyMemory(dmaBuffer,commandSnapshot,render->CommandLength);" in canonical_code(body)
    ]
    if len(publication_blocks) != 1 or publication_blocks[0][0] != "NT_SUCCESS(status)":
        fail("Render must publish all outputs through one success-only block")
    publication, publication_start = publication_blocks[0][1:]
    publication_sequence = (
        "PVOIDdmaBuffer=render->pDmaBuffer;",
        "D3DDDI_PATCHLOCATIONLIST*patchOutput=render->pPatchLocationListOut;",
        "RtlCopyMemory(dmaBuffer,commandSnapshot,render->CommandLength);",
        "RtlCopyMemory(patchOutput,patchSnapshot,patchBytes);",
        "RtlZeroMemory(privateData,sizeof(*privateData));",
        "privateData->Signature=VIOGPU_WDDM_DMA_SIGNATURE;",
        "privateData->DmaBuffer=dmaBuffer;",
        "privateData->ResetGeneration=nativeContext.ResetGeneration;",
        "render->pDmaBuffer=static_cast<BYTE*>(dmaBuffer)+render->CommandLength;",
        "render->pPatchLocationListOut=patchOutput+render->PatchLocationListInSize;",
        "render->MultipassOffset=render->CommandLength;",
    )
    publication_offsets = [publication.find(fragment) for fragment in publication_sequence]
    if min(publication_offsets) < 0 or publication_offsets != sorted(publication_offsets):
        fail("Render success publication must keep DMA, patch, metadata, and cursor updates ordered")
    for fragment in publication_sequence:
        if render.count(fragment) != 1:
            fail(f"Render output publication must be unique and success-only: {fragment}")
    publication_absolute = len(canonical_code(render_body[:publication_start]))
    if publication_absolute <= generation_check:
        fail("Render must complete the final reset-generation check before publishing outputs")
    if any(
        fragment in render
        for fragment in (
            "RtlCopyMemory(render->pDmaBuffer,render->pCommand",
            "RtlCopyMemory(render->pPatchLocationListOut,render->pPatchLocationListIn",
        )
    ):
        fail("Render must never publish directly from mutable UMD input")
    if render.count("nativeContext.ResetGeneration") != 2 or render.count(
        "privateData->ResetGeneration=nativeContext.ResetGeneration;"
    ) != 1:
        fail("Render must validate and retain the exact context reset generation")


def check_wddm_paging_transaction_gate() -> None:
    """Native paging is reachable only through an owned, cancellable transaction."""
    namespace_end = WDDM_DDI_SOURCE.find("} // namespace")
    cancel_forward = WDDM_DDI_SOURCE.find("VOID NativePagingBatchCancelled(_In_ PVOID callbackContext);")
    cancel_definition = WDDM_DDI_SOURCE.find("_Use_decl_annotations_ VOID NativePagingBatchCancelled(PVOID callbackContext)")
    if min(namespace_end, cancel_forward, cancel_definition) < 0 or not namespace_end < cancel_forward < cancel_definition:
        fail("paging cancel callback declaration and definition must share global linkage")
    create = canonical_code(function_body("VioGpuWddmCreateAllocation", WDDM_DDI_CODE))
    gate = "if((privateData.Flags&VIOGPU_WDDM_ALLOCATION_NATIVE)!=0){status=STATUS_GRAPHICS_DRIVER_MISMATCH;break;}"
    if gate in create:
        fail("CreateAllocation must not retain the old native paging gate after transaction ownership exists")
    if "AcquireNativeContextSnapshotForAllocation(" not in create:
        fail("CreateAllocation must retain native context ownership after removing the paging gate")
    paging_header = canonical_code(WDDM_DDI_HEADER_CODE)
    for fragment in (
        "VIOGPU_WDDM_PAGING_TRANSACTION_STATE",
        "VIOGPU_WDDM_PAGING_TRANSACTION",
        "VIOGPU_WDDM_PAGING_PRIVATE",
        "VioGpuWddmPagingTransactionBuilt",
        "VioGpuWddmPagingTransactionQueued",
        "VioGpuWddmPagingTransactionExecuting",
        "volatileLONGReferenceHeld;",
        "volatileLONGExecutionStarted;",
        "volatileLONGCancelRequested;",
    ):
        if fragment not in paging_header:
            fail(f"paging transaction ABI must expose {fragment}")
    build_dispatch = canonical_code(function_body("VioGpuWddmBuildPagingBuffer", WDDM_DDI_CODE))
    if "BuildSoftwarePagingTransaction(adapter," not in build_dispatch:
        fail("BuildPagingBuffer must route standard and native software records through one ownership helper")
    build = canonical_code(function_body("BuildSoftwarePagingTransaction", WDDM_DDI_CODE))
    if build.count("AcquireAllocationSubmissionReference(allocation,adapter)") != 1:
        fail("native BuildPagingBuffer must acquire one allocation submission reference before publication")
    if "InterlockedExchange(&transaction->State,VioGpuWddmPagingTransactionBuilt);" not in build:
        fail("BuildPagingBuffer must publish the Built transaction state only after initialization")
    build_state_sequence = (
        build.find("AcquireAllocationSubmissionReference(allocation,adapter)"),
        build.find("InterlockedExchange(&transaction->ReferenceHeld,1);"),
        build.find("InterlockedExchange(&transaction->State,VioGpuWddmPagingTransactionBuilt);"),
    )
    if min(build_state_sequence) < 0 or list(build_state_sequence) != sorted(build_state_sequence):
        fail("BuildPagingBuffer must acquire and initialize ownership before publishing Built")
    if "NativePagingBatchWorker" not in build:
        fail("BuildPagingBuffer must initialize the passive paging worker owner")
    build_copy = build.find("CopyAperturePlacement(allocation,")
    build_publish = build.find("InterlockedExchange(&transaction->State,VioGpuWddmPagingTransactionBuilt);")
    if min(build_copy, build_publish) < 0 or build_copy > build_publish:
        fail("BuildPagingBuffer must consume the transfer MDL before publishing Built")
    if "ResolveTransferMdlAddress(" in canonical_code(function_body("ExecutePagingTransaction", WDDM_DDI_CODE)):
        fail("passive paging execution must not dereference a BuildPagingBuffer-owned MDL")
    cancel = canonical_code(function_body("VioGpuWddmCancelCommand", WDDM_DDI_CODE))
    for fragment in (
        "CancelRecognizedPagingTransaction(pagingPrivate,adapter)",
        "adapter->CancelNativePassiveWork(&firstPrivate->Work)",
        "state==VioGpuWddmSubmissionPrepared||state==VioGpuWddmSubmissionPatched",
        "QuarantineSubmission(submission,state,TRUE)",
        "returnSTATUS_SUCCESS;",
    ):
        if fragment not in cancel:
            fail(f"CancelCommand must retain safe cleanup and success semantics: {fragment}")
    paging_cancel_end = cancel.find("elseif(cancelCommand->hContext!=NULL")
    if paging_cancel_end < 0:
        fail("CancelCommand must separate paging cleanup from client-context cleanup")
    paging_cancel = cancel[:paging_cancel_end]
    if paging_cancel.count("adapter->CompleteNativeSystemSubmission(") != 2 or \
       paging_cancel.count("adapter->RequestHardwareResetAtAnyIrql();") != 2 or \
       "NotifyNativeSubmissionFault(" in paging_cancel:
        fail("removed paging work must retire its system fence and request reset without DMA_FAULTED")
    submit = canonical_code(function_body("VioGpuWddmSubmitCommand", WDDM_DDI_CODE))
    for fragment in (
        "ResolvePagingBatch(",
        "ValidatePagingTransactionReference(&pagingPrivate->Transaction,adapter)",
        "InterlockedCompareExchange(&pagingPrivate->Transaction.State,VioGpuWddmPagingTransactionQueued,VioGpuWddmPagingTransactionBuilt)",
        "adapter->QueueNativePassiveWork(&firstPrivate->Work,submitCommand->SubmissionFenceId)",
        "CancelRecognizedPagingTransaction(pagingPrivate,adapter)",
    ):
        if fragment not in submit:
            fail(f"SubmitCommand must transfer paging ownership to a passive worker: {fragment}")
    paging_submit_start = submit.find("if(pagingSubmission)", submit.find("VIOGPU_WDDM_KMD_DMA_PRIVATE*privateData="))
    paging_submit_end = submit.find("elseif(NT_SUCCESS(status)&&privateData->Kind==VioGpuWddmDmaKindPresent)", paging_submit_start)
    if min(paging_submit_start, paging_submit_end) < 0 or "NotifyNativeSubmissionFault(" in submit[paging_submit_start:paging_submit_end]:
        fail("nonempty paging SubmitCommand must never fault a scheduler system command")
    require_order(
        submit,
        (
            "ValidatePagingTransactionReference(&pagingPrivate->Transaction,adapter)",
            "InterlockedCompareExchange(&pagingPrivate->Transaction.State,VioGpuWddmPagingTransactionQueued,"
            "VioGpuWddmPagingTransactionBuilt)",
            "adapter->QueueNativePassiveWork(&firstPrivate->Work,submitCommand->SubmissionFenceId)",
        ),
        "SubmitCommand must validate every Build-owned paging allocation before publishing the batch to the passive FIFO",
    )
    validate_reference = canonical_code(
        function_body_with_parameters(
            "ValidatePagingTransactionReference",
            "_Inout_ VIOGPU_WDDM_PAGING_TRANSACTION *transaction, _In_ VioGpuDod *adapter",
            WDDM_DDI_CODE,
        )
    )
    for fragment in (
        "transaction->Signature!=VIOGPU_WDDM_PAGING_TRANSACTION_SIGNATURE",
        "transaction->Adapter!=adapter",
        "transaction->Allocation==NULL",
        "InterlockedCompareExchange(&transaction->State,0,0)!=VioGpuWddmPagingTransactionBuilt",
        "InterlockedCompareExchange(&transaction->ReferenceHeld,0,0)!=1",
    ):
        if fragment not in validate_reference:
            fail(f"Submit paging reference validation must retain the Built owner gate: {fragment}")
    driver_caps = canonical_code(function_body("VioGpuQueryNativeDriverCaps", VIOGPU_CODE))
    if driver_caps.count("driverCaps->SchedulingCaps.CancelCommandAware=0;") != 1:
        fail(
            "the WDDM 1.2 contract must keep CancelCommandAware clear: dxgkrnl only "
            "copies the DxgkDdiCancelCommand slot for drivers registering 0x7002 or "
            "later, so at DXGKDDI_INTERFACE_VERSION_WIN8 advertising it makes "
            "dxgkrnl!ADAPTER_RENDER::DdiCancelCommand branch to a NULL pointer"
        )

    finish = canonical_code(
        function_body_with_parameters(
            "FinishPagingTransaction",
            "_Inout_ VIOGPU_WDDM_PAGING_TRANSACTION *transaction, "
            "_In_ VIOGPU_WDDM_PAGING_TRANSACTION_STATE expectedState, "
            "_In_ VIOGPU_WDDM_PAGING_TRANSACTION_STATE finalState",
            WDDM_DDI_CODE,
        )
    )
    if "ReleasePagingTransactionReference(" in finish:
        fail("an executed paging record must retain its allocation reference until worker terminal handling")
    release = canonical_code(function_body("ReleasePagingTransactionReference", WDDM_DDI_CODE))
    if "InterlockedCompareExchange(&transaction->ReferenceHeld,0,1)==1" not in release:
        fail("paging terminal paths must converge on one allocation-reference release")
    cancel_transaction = canonical_code(function_body("CancelPagingTransaction", WDDM_DDI_CODE))
    for fragment in (
        "state==VioGpuWddmPagingTransactionExecuting",
        "InterlockedExchange(&transaction->CancelRequested,1);",
        "state!=VioGpuWddmPagingTransactionBuilt&&state!=VioGpuWddmPagingTransactionQueued",
        "ReleasePagingTransactionReference(transaction);",
    ):
        if fragment not in cancel_transaction:
            fail(f"paging cancellation must cover built, queued, and executing ownership: {fragment}")

    recognized_owner = canonical_code(
        function_body_with_parameters(
            "IsRecognizedPagingOwner",
            "_In_ const VIOGPU_WDDM_PAGING_PRIVATE *pagingPrivate, _In_ VioGpuDod *adapter",
            WDDM_DDI_CODE,
        )
    )
    for fragment in (
        "pagingPrivate->Header.Signature==VIOGPU_WDDM_DMA_SIGNATURE",
        "pagingPrivate->Header.Version==VioGpuWddmDmaPrivateVersion",
        "pagingPrivate->Header.Kind==VioGpuWddmDmaKindPaging",
        "pagingPrivate->Header.Submission==pagingPrivate",
        "pagingPrivate->Transaction.Signature==VIOGPU_WDDM_PAGING_TRANSACTION_SIGNATURE",
        "pagingPrivate->Transaction.Adapter==adapter",
        "pagingPrivate->Work.Routine==NativePagingBatchWorker",
        "pagingPrivate->Work.Context==pagingPrivate",
    ):
        if fragment not in recognized_owner:
            fail(f"malformed paging cleanup must prove KMD owner identity before cancellation: {fragment}")
    cancel_recognized = canonical_code(
        function_body_with_parameters(
            "CancelRecognizedPagingTransaction",
            "_Inout_ VIOGPU_WDDM_PAGING_PRIVATE *pagingPrivate, _In_ VioGpuDod *adapter",
            WDDM_DDI_CODE,
        )
    )
    if (
        "IsRecognizedPagingOwner(pagingPrivate,adapter)" not in cancel_recognized
        or "CancelPagingTransaction(&pagingPrivate->Transaction)" not in cancel_recognized
    ):
        fail("recognized paging cleanup must gate the terminal reference release on owner identity")

    batch_worker = canonical_code(function_body("NativePagingBatchWorker", WDDM_DDI_CODE))
    for fragment in (
        "VioGpuWddmPagingTransactionExecuting,VioGpuWddmPagingTransactionQueued",
        "InterlockedExchange(&pagingPrivate->Transaction.ExecutionStarted,1);",
        "VioGpuWddmPagingTransactionExecuting,VioGpuWddmPagingTransactionCancelled",
        "VioGpuWddmPagingTransactionExecuting,VioGpuWddmPagingTransactionFinished",
        "ReleasePagingTransactionReference(&pagingPrivate->Transaction);",
        "adapter->CompleteNativePassiveWork(&first->Work);",
        "adapter->ReleaseNativeSubmissionOperation();",
    ):
        if fragment not in batch_worker:
            fail(f"paging worker must retain claim and terminal ownership: {fragment}")
    if batch_worker.count(
        "InterlockedCompareExchange(&pagingPrivate->Transaction.CancelRequested,0,0)!=0"
    ) != 2:
        fail("paging worker must observe cancellation both before and after passive execution")
    worker_claim = batch_worker.find(
        "VioGpuWddmPagingTransactionExecuting,VioGpuWddmPagingTransactionQueued"
    )
    worker_execute = batch_worker.find("status=ExecutePagingTransaction(&pagingPrivate->Transaction,&first->Work);")
    worker_release = batch_worker.find("ReleasePagingTransactionReference(&pagingPrivate->Transaction);")
    if min(worker_claim, worker_execute, worker_release) < 0 or not worker_claim < worker_execute < worker_release:
        fail("paging worker must claim before execution and retain references through terminal cleanup")
    resolve = canonical_code(
        function_body_with_parameters(
            "ResolvePagingBatch",
            "_In_opt_ PVOID dmaBuffer, _In_ UINT dmaBufferSize, _In_ UINT dmaStart, _In_ UINT dmaEnd, "
            "_In_ PVOID privateBuffer, _In_ UINT privateBufferSize, _In_ UINT privateStart, "
            "_In_ UINT privateEnd, _In_ VioGpuDod *adapter, "
            "_In_ VIOGPU_WDDM_PAGING_TRANSACTION_STATE expectedState, "
            "_Out_ VIOGPU_WDDM_PAGING_PRIVATE **firstPrivate, _Out_ UINT *recordCount",
            WDDM_DDI_CODE,
        )
    )
    resolve_offset = canonical_code(
        function_body_with_parameters(
            "ResolvePagingBatchOffset",
            "_In_ UINT base, _In_ UINT index, _In_ SIZE_T stride, _In_ UINT limit, _Out_ UINT *offset",
            WDDM_DDI_CODE,
        )
    )
    if resolve.count("ResolvePagingBatchOffset(") != 2 or "ULONGLONGcandidate=" not in resolve_offset:
        fail("paging batch offsets must use checked wide arithmetic for DMA and private records")
    count_publish = resolve.find("*recordCount=count;")
    deep_validation = resolve.find("for(UINTindex=0;index<count;++index)")
    if resolve.count("*recordCount=count;") != 1 or min(count_publish, deep_validation) < 0 or count_publish > deep_validation:
        fail("paging batch shape must publish its unwind count before per-record validation")
    if "expectedState==VioGpuWddmPagingTransactionAny" not in resolve:
        fail("CancelCommand must be able to resolve a batch across ownership-state races")
    if "dmaBuffer==NULL?static_cast<VIOGPU_WDDM_PAGING_DMA_PACKET*>(header->Packet)" not in resolve:
        fail("SubmitCommand paging resolution must use private packet ownership without a CPU DMA pointer")
    if re.search(r"submitCommand->pDmaBuffer(?!PrivateData)", submit):
        fail("SubmitCommand must not read a nonexistent pDmaBuffer member")
    if "ResolvePagingBatch(NULL,submitCommand->DmaBufferSize" not in submit:
        fail("SubmitCommand paging resolution must use its private packet pointer")
    if "VioGpuWddmPagingTransactionAny" not in cancel:
        fail("CancelCommand must resolve both Built and Queued paging records")
    if "ownership!=VioGpuNativePassiveOwnershipWorkerOwned" in cancel:
        fail("worker-owned paging cancellation must still publish transaction cancel state")
    if cancel.count("CancelRecognizedPagingTransaction(pagingPrivate,adapter)") != 2:
        fail("CancelCommand must cancel recognized records in both exact and fallback paging resolution")
    exact_work_cancel = cancel.find("adapter->CancelNativePassiveWork(&firstPrivate->Work)")
    exact_transaction_cancel = cancel.find(
        "CancelRecognizedPagingTransaction(pagingPrivate,adapter)", exact_work_cancel
    )
    exact_removed = cancel.find("if(ownership==VioGpuNativePassiveWorkRemoved)", exact_transaction_cancel)
    fallback_owner = cancel.find("IsRecognizedPagingOwner(fallbackFirstPrivate,adapter)", exact_removed)
    fallback_work_cancel = cancel.find(
        "adapter->CancelNativePassiveWork(&fallbackFirstPrivate->Work)", fallback_owner
    )
    fallback_transaction_cancel = cancel.find(
        "CancelRecognizedPagingTransaction(pagingPrivate,adapter)", fallback_work_cancel
    )
    fallback_removed = cancel.find("if(ownership==VioGpuNativePassiveWorkRemoved)", fallback_transaction_cancel)
    cancel_stages = (
        exact_work_cancel,
        exact_transaction_cancel,
        exact_removed,
        fallback_owner,
        fallback_work_cancel,
        fallback_transaction_cancel,
        fallback_removed,
    )
    if min(cancel_stages) < 0 or tuple(sorted(cancel_stages)) != cancel_stages:
        fail("paging cancellation must signal every recognized transaction before removed-work notification and release")

    retire_owner = canonical_code(function_body("RetireDmaOwner", WDDM_DDI_CODE))
    retire_resolve = retire_owner.find("ResolvePagingBatch(")
    retire_cancel = retire_owner.find("CancelRecognizedPagingTransaction(pagingPrivate,adapter)", retire_resolve)
    if min(retire_resolve, retire_cancel) < 0 or retire_resolve > retire_cancel or "if(ResolvePagingBatch(" in retire_owner:
        fail("generic paging retirement must unwind recognized records after full batch validation fails")

    passive_header = canonical_code(VIOGPU_HEADER_CODE)
    deferred_fence_states = (
        "enumVIOGPU_NATIVE_FENCE_STATE:LONG{VioGpuNativeFenceFree=0,VioGpuNativeFencePending,"
        "VioGpuNativeFenceSoftwarePending,VioGpuNativeFenceRetired,};"
    )
    if passive_header.count(deferred_fence_states) != 1:
        fail("native fence state must distinguish deferred software completion from Host-pending work")
    for fragment in (
        "volatileLONGState;",
        "volatileLONGRetired;",
        "UINTFenceId;",
        "VIOGPU_NATIVE_PASSIVE_ROUTINECancelRoutine;",
        "volatileLONG*CancelRequested;",
        "VIOGPU_NATIVE_PASSIVE_WORK_OWNERSHIPCancelNativePassiveWork",
    ):
        if fragment not in passive_header:
            fail(f"passive work ownership ABI must expose {fragment}")
    passive_queue = canonical_code(function_body("QueueNativePassiveWork", VIOGPU_CODE))
    software_submission = canonical_code(
        function_body("VioGpuDod::QueueNativeSoftwareSubmissionCompletion", VIOGPU_CODE)
    )
    software_drain = canonical_code(
        function_body("VioGpuDod::DrainNativeSoftwareSubmissionCompletionsFromDpc", VIOGPU_CODE)
    )
    system_submission = canonical_code(function_body("CompleteNativeSystemSubmission", VIOGPU_CODE))
    completed_fence = canonical_code(function_body("NotifyNativeCompletedFence", VIOGPU_CODE))
    passive_cancel = canonical_code(function_body("CancelNativePassiveWork", VIOGPU_CODE))
    passive_worker = canonical_code(function_body("RunNativePassiveWorker", VIOGPU_CODE))
    for fragment in (
        "InterlockedExchange(&work->State,VioGpuNativePassiveWorkQueued);",
        "InterlockedCompareExchange(&work->Retired,0,0)==0",
        "RecordNativeSubmissionFence(fenceId)",
        "work->FenceId=fenceId;",
    ):
        if fragment not in passive_queue:
            fail(f"passive queueing must retain retirement ownership: {fragment}")
    require_order(
        passive_queue,
        (
            "KeAcquireSpinLock(&m_NativePassiveLock,&oldIrql);",
            "BOOLEANneedsWorker=!m_NativePassiveWorkerQueued&&!m_NativePassiveWorkerRunning&&NativePassiveDispatchReadyLocked(work);",
            "BOOLEANworkerReference=!needsWorker||ExAcquireRundownProtection(&m_HardwareOperations);",
            "if(workerReference&&RecordNativeSubmissionFence(fenceId))",
            "KeClearEvent(&m_NativePassiveIdleEvent);",
            "work->FenceId=fenceId;",
            "InterlockedExchange(&work->State,VioGpuNativePassiveWorkQueued);",
            "InsertTailList(&m_NativePassiveQueue,&work->Link);",
            "inserted=TRUE;",
            "KeReleaseSpinLock(&m_NativePassiveLock,oldIrql);",
            "if(releaseWorkerReference)",
            "ExReleaseRundownProtection(&m_HardwareOperations);",
            "if(queueWorker)",
            "ExQueueWorkItem(&m_NativePassiveWorkItem,DelayedWorkQueue);",
            "returninserted;",
        ),
        "passive FIFO publication must atomically reserve rundown and fence ownership before linking work",
    )
    if passive_queue.count("RecordNativeSubmissionFence(fenceId)") != 1 or \
       "RecordNativeSubmissionFence(" in software_submission or \
       "RecordNativeSubmissionFence(" in WDDM_DDI_CODE:
        fail("passive work must reserve a hardware fence while deferred software completion owns its tracker insertion")
    require_order(
        software_submission,
        (
            "KeGetCurrentIrql()!=DISPATCH_LEVEL",
            "m_DxgkInterface.DxgkCbQueueDpc==NULL",
            "KeAcquireSpinLock(&m_NativeFenceLock,&oldIrql);",
            "!IsHardwareResetRequested()",
            "!InterlockedCompareExchange(&m_NativeFenceNotificationClosed,0,0)",
            "m_NativeFenceCount<VioGpuNativeFenceTrackerCapacity",
            "static_cast<LONG>(fenceId-submitted)>0",
            "m_NativeFences[tail].State=VioGpuNativeFenceSoftwarePending;",
            "InterlockedExchange(&m_NativeSubmittedFence,static_cast<LONG>(fenceId));",
            "KeReleaseSpinLock(&m_NativeFenceLock,oldIrql);",
            "m_DxgkInterface.DxgkCbQueueDpc(m_DxgkInterface.DeviceHandle);",
            "returnvalid;",
        ),
        "software completion must publish a pending fence before requesting the asynchronous Dxgk DPC",
    )
    if any(
        fragment in software_submission
        for fragment in (
            "VioGpuNativeFenceRetired",
            "NotifyNativeCompletedFence(",
            "NotifyNativeSchedulerInterrupt(",
            "DxgkCbSynchronizeExecution(",
            "NotifyNativeSubmissionFault(",
        )
    ):
        fail("SubmitCommand software completion must only publish SoftwarePending state and queue a DPC")
    software_reset_exit = (
        "if(IsHardwareResetRequested()||InterlockedCompareExchange(&m_NativeFenceNotificationClosed,0,0)){"
        "KeReleaseSpinLock(&m_NativeFenceLock,oldIrql);returnTRUE;}"
    )
    if software_drain.count(software_reset_exit) != 1:
        fail("software fence drain must preserve pending fences and its endpoint while either reset gate is closed")
    require_order(
        software_drain,
        ("KeAcquireSpinLock(&m_NativeFenceLock,&oldIrql);", software_reset_exit,
         "m_NativeFences[index].State=VioGpuNativeFenceRetired;"),
        "software retirement must test both reset gates while holding the tracker lock",
    )
    require_order(
        software_drain.replace(software_reset_exit, ""),
        (
            "KeGetCurrentIrql()!=DISPATCH_LEVEL",
            "KeAcquireSpinLock(&m_NativeFenceLock,&oldIrql);",
            "m_NativeFences[index].State==VioGpuNativeFenceSoftwarePending",
            "m_NativeFences[index].State=VioGpuNativeFenceRetired;",
            "m_NativeFences[m_NativeFenceHead].State==VioGpuNativeFenceRetired",
            "InterlockedExchange(&m_NativeCompletedFence,static_cast<LONG>(completedFence));",
            "KeReleaseSpinLock(&m_NativeFenceLock,oldIrql);",
            "NotifyNativeCompletedFence(completedFence,0,0,FALSE)",
        ),
        "the Dxgk DPC must retire software fences and publish only the contiguous completed prefix",
    )
    if "DxgkCbQueueDpc(" in software_drain or "NotifyNativeSubmissionFault(" in software_drain:
        fail("software fence DPC drain must neither recursively queue itself nor emit DMA_FAULTED")
    require_order(
        system_submission,
        (
            "RetireNativeSubmissionFence(fenceId,&completedFence)",
            "NotifyNativeCompletedFence(completedFence,nodeOrdinal,engineOrdinal,TRUE)",
        ),
        "queued system completion must retire its pre-recorded fence without using the generic fault path",
    )
    if "NotifyNativeSubmissionFault(" in system_submission or "NotifyNativeSubmissionFault(" in completed_fence:
        fail("system-command fence retirement and completion publication must never emit DMA_FAULTED")
    for fragment in (
        "notify.InterruptType=DXGK_INTERRUPT_DMA_COMPLETED;",
        "notify.DmaCompleted.SubmissionFenceId=completedFence;",
        "NotifyNativeSchedulerInterrupt(&notify,queueDpc)",
        "RequestHardwareResetAtAnyIrql();",
    ):
        if fragment not in completed_fence:
            fail(f"system-safe completion publication must retain: {fragment}")
    for fragment in (
        "InterlockedExchange(&work->Retired,1);",
        "RemoveEntryList(&work->Link);",
        "ownership=VioGpuNativePassiveWorkRemoved;",
        "ownership=VioGpuNativePassiveOwnershipWorkerOwned;",
    ):
        if fragment not in passive_cancel:
            fail(f"passive cancellation must remove queued work or transfer worker ownership: {fragment}")
    if "InterlockedExchange(&work->State,VioGpuNativePassiveWorkWorkerOwned);" not in passive_worker:
        fail("passive worker dequeue must publish worker ownership before callback execution")

    validation = create.find("status=ValidateAllocationPrivate(&privateData,&alignedSize);")
    native_lookup = create.find("AcquireNativeContextSnapshotForAllocation(")
    if min(validation, native_lookup) < 0 or not validation < native_lookup:
        fail("native allocation context ownership must follow private-data validation")
    if "DestroyCreatedAllocations(createAllocation->pAllocationInfo,createdCount);" not in create:
        fail("CreateAllocation must retain batch rollback for earlier allocations")


def check_wddm_guest_allocation_lifecycle() -> None:
    allocation_matches = re.findall(
        r"\bstruct\s+VIOGPU_WDDM_ALLOCATION\s*\{(.*?)\}\s*;",
        WDDM_DDI_HEADER_CODE,
        re.DOTALL,
    )
    allocation_header = canonical_code(allocation_matches[0]) if len(allocation_matches) == 1 else ""
    for field in (
        "VIOGPU_NATIVE_CONTEXT_REGISTRATION*NativeContext;",
        "LONGContextGeneration;",
        "ULONGLONGContextResetGeneration;",
        "UINTContextId;",
        "PMDLApertureMdl;",
        "PVOIDApertureAddress;",
        "VIOGPU_WDDM_ALLOCATION_RANGE*ContextRange;",
    ):
        if allocation_header.count(field) != 1:
            fail(f"native allocation must retain one fixed context/paging identity field: {field}")

    owner_matches = re.findall(
        r"\bstruct\s+VIOGPU_NATIVE_CONTEXT_OWNER\s*\{(.*?)\}\s*;",
        VIOGPU_HEADER_CODE,
        re.DOTALL,
    )
    owner_header = canonical_code(owner_matches[0]) if len(owner_matches) == 1 else ""
    if owner_header.count("volatileLONGAllocationCount;") != 1:
        fail("native context Host ownership must use one volatile atomic allocation count")
    for helper_name, fragments in (
        (
            "TryReferenceNativeAllocationCount",
            (
                "observed<MAXLONG",
                "InterlockedCompareExchange(&owner->AllocationCount,observed+1,observed)",
            ),
        ),
        (
            "ReleaseNativeAllocationCount",
            (
                "observed>0",
                "InterlockedCompareExchange(&owner->AllocationCount,observed-1,observed)",
            ),
        ),
    ):
        helper_parameters = {
            "TryReferenceNativeAllocationCount": "_In_ VIOGPU_NATIVE_CONTEXT_OWNER *owner",
            "ReleaseNativeAllocationCount": "_In_ VIOGPU_NATIVE_CONTEXT_OWNER *owner",
        }[helper_name]
        helper = canonical_code(function_body_with_parameters(helper_name, helper_parameters, VIOGPU_CODE))
        for fragment in fragments:
            if helper.count(fragment) != 1:
                fail(f"{helper_name} must retain its bounded atomic count transition: {fragment}")

    registration_matches = re.findall(
        r"\bstruct\s+VIOGPU_NATIVE_CONTEXT_REGISTRATION\s*\{(.*?)\}\s*;",
        VIOGPU_HEADER_CODE,
        re.DOTALL,
    )
    snapshot_matches = re.findall(
        r"\bstruct\s+VIOGPU_NATIVE_CONTEXT_SNAPSHOT\s*\{(.*?)\}\s*;",
        VIOGPU_HEADER_CODE,
        re.DOTALL,
    )
    registration_header = canonical_code(registration_matches[0]) if len(registration_matches) == 1 else ""
    snapshot_header = canonical_code(snapshot_matches[0]) if len(snapshot_matches) == 1 else ""
    if registration_header.count("ULONGAllocationReferences;") != 1:
        fail("native registration must retain one KMD allocation reference count")
    if snapshot_header.count("VIOGPU_NATIVE_CONTEXT_REGISTRATION*Registration;") != 1:
        fail("protected context snapshots must retain their exact registration identity")
    if registration_header.count("LIST_ENTRYAllocationRanges;") != 1:
        fail("native registration must own the per-context IOVA range registry")
    if registration_header.count("BOOLEANAllocationClosing;") != 1:
        fail("native registration must close new allocation publication before deferred destroy")

    resource_matches = re.findall(
        r"\bstruct\s+VIOGPU_WDDM_RESOURCE\s*\{(.*?)\}\s*;",
        WDDM_DDI_HEADER_CODE,
        re.DOTALL,
    )
    resource_header = canonical_code(resource_matches[0]) if len(resource_matches) == 1 else ""
    if resource_header.count("volatileLONGAllocationCount;") != 1:
        fail("WDDM resource ownership must use one volatile atomic allocation count")
    if canonical_code(WDDM_DDI_CODE).count("ReadResourceAllocationCount(resource)") < 3:
        fail("WDDM resource allocation count reads must use the atomic snapshot helper")

    validate_allocation = canonical_code(function_body("ValidateAllocationPrivate", WDDM_DDI_CODE))
    for fragment in (
        "localAlignedSize>MAXULONG",
        "privateData->RequestedIova==0",
        "(privateData->RequestedIova&(PAGE_SIZE-1))!=0",
        "privateData->ExpectedResetGeneration==0",
        "privateData->ContextId==0",
        "privateData->RequestedIova>MAXULONGLONG-((ULONGLONG)localAlignedSize-1)",
    ):
        if validate_allocation.count(fragment) != 1:
            fail(f"native allocation validation must reject an unrepresentable IOVA/backing: {fragment}")

    create = canonical_code(function_body("VioGpuWddmCreateAllocation", WDDM_DDI_CODE))
    context_generation = create.find("contextGeneration=snapshot.Generation;")
    create_sequence = (
        create.find("adapter->AcquireNativeContextSnapshotForAllocation("),
        create.find("VioGpuAdapter::ReferenceNativeContextAllocation(&snapshot,&nativeContext)"),
        context_generation,
        create.find("VioGpuAdapter::ReleaseNativeContextSnapshot(&snapshot);", context_generation),
        create.find("nativeResourceId=adapter->AllocateNativeResourceId(privateData.ExpectedResetGeneration);"),
        create.find("allocation->NativeContext=nativeContext;"),
        create.find("allocation->ContextId=contextId;"),
        create.find("InitializeAllocationInfo(allocationInfo,allocation,alignedSize);"),
    )
    if min(create_sequence) < 0 or list(create_sequence) != sorted(create_sequence):
        fail("CreateAllocation must pin its unique context before releasing the lookup snapshot and publishing the allocation")
    if canonical_code(WDDM_DDI_CODE).count("AcquireNativeContextSnapshotForAllocation(") != 1:
        fail("range-based context lookup is allowed only while initially creating an allocation")
    if "privateData.ContextId" not in create:
        fail("native allocation creation must pass its explicit context identity to the range lookup")
    if create.count("RegisterNativeAllocationRange(allocation)") != 1:
        fail("native allocation creation must reserve one non-overlapping context IOVA range")
    allocation_lookup = canonical_code(function_body("VioGpuAdapter::AcquireNativeContextSnapshotForAllocation", VIOGPU_CODE))
    for fragment in ("expectedContextId==0", "owner->ContextId!=expectedContextId"):
        if allocation_lookup.count(fragment) != 1:
            fail(f"range-based allocation lookup must require the caller's context identity: {fragment}")
    if allocation_lookup.count("!context->AllocationClosing") != 1:
        fail("range-based allocation lookup must reject a closing Native Context")

    acquire_bound = canonical_code(function_body("AcquireAllocationNativeContextSnapshot", WDDM_DDI_CODE))
    for fragment in (
        "VioGpuAdapter::AcquireNativeContextSnapshot(allocation->NativeContext,snapshot)",
        "snapshot->Registration==allocation->NativeContext",
        "snapshot->Generation==allocation->ContextGeneration",
        "snapshot->ResetGeneration==allocation->ContextResetGeneration",
        "snapshot->ContextId==allocation->ContextId",
        "snapshot->ResetGeneration==allocation->PrivateData.ExpectedResetGeneration",
    ):
        if acquire_bound.count(fragment) != 1:
            fail(f"resident allocation lookup must use its immutable context binding: {fragment}")

    reference = canonical_code(function_body("VioGpuAdapter::ReferenceNativeContextAllocation", VIOGPU_CODE))
    for fragment in (
        "snapshot->Owner->Registration==context",
        "context->Generation==snapshot->Generation",
        "context->ResetGeneration==snapshot->ResetGeneration",
        "context->ContextId==snapshot->ContextId",
        "context->AllocationReferences!=MAXULONG",
        "!context->AllocationClosing",
        "++context->AllocationReferences;",
    ):
        if reference.count(fragment) != 1:
            fail(f"allocation context pin must validate and increment one live registration: {fragment}")

    destroy_context = canonical_code(function_body("VioGpuAdapter::DestroyNativeContext", VIOGPU_CODE))
    released_context = canonical_code(function_body("VioGpuAdapter::IsNativeContextReleased", VIOGPU_CODE))
    if destroy_context.count("context->AllocationReferences!=0") != 2:
        fail("context destroy must reject both live and reset-retired registrations with allocation references")
    dead_state = destroy_context.find("if(objectState==VioGpuNativeContextDead&&context->Adapter==NULL&&!context->Registered)")
    dead_state_guard = destroy_context.find(
        "if(context->Owner!=NULL||context->Generation!=0||context->ResetGeneration!=0||context->ContextId!=0||"
        "context->VaStart!=0||context->VaSize!=0||context->SubmitQueueId!=0)",
        dead_state,
    )
    dead_state_failure = destroy_context.find("FailNativeContextAtAnyIrql(", dead_state_guard)
    dead_state_return = destroy_context.find("returnSTATUS_INVALID_DEVICE_STATE;", dead_state_failure)
    dead_state_success = destroy_context.find("*released=TRUE;", dead_state_return)
    if min(dead_state, dead_state_guard, dead_state_failure, dead_state_return, dead_state_success) < 0 or not (
        dead_state < dead_state_guard < dead_state_failure < dead_state_return < dead_state_success
    ):
        fail("dead Native Context destroy must prove every identity field is cleared before reporting release")
    if released_context.count("context->AllocationReferences==0") != 1:
        fail("context release proof must wait for every KMD allocation reference")
    range_register = canonical_code(function_body("RegisterNativeAllocationRange", WDDM_DDI_CODE))
    if range_register.count("InsertTailList(&registration->AllocationRanges,&range->Link)") != 1 or range_register.count(
        "range->Iova<=existingEnd&&existing->Iova<=rangeEnd"
    ) != 1:
        fail("native allocation range registration must reject overlapping context IOVA intervals")
    for fragment in (
        "existing->Registration!=registration",
        "!existing->Linked",
        "existing->Iova==0",
        "existing->Length==0",
        "existing->Iova>MAXULONGLONG-((ULONGLONG)existing->Length-1)",
    ):
        if range_register.count(fragment) != 1:
            fail(f"native allocation range registration must reject malformed existing metadata: {fragment}")
    if "AllocationClosing" in range_register:
        fail("a Native Context close must let an allocation with an existing reference finish range publication")
    range_unregister = canonical_code(function_body("UnregisterNativeAllocationRange", WDDM_DDI_CODE))
    if range_unregister.count("RemoveEntryList(&range->Link)") != 1:
        fail("native allocation teardown must unregister its context IOVA range")

    destroy_allocation = canonical_code(function_body("VioGpuWddmDestroyAllocation", WDDM_DDI_CODE))
    detach_allocation = canonical_code(function_body("DetachAllocationNativeContext", WDDM_DDI_CODE))
    unlink_binding = detach_allocation.find("RemoveEntryList(&range->Link)")
    release_binding = detach_allocation.find("--registration->AllocationReferences;", unlink_binding)
    clear_binding = detach_allocation.find("allocation->NativeContext=NULL;", release_binding)
    detach_call = destroy_allocation.find("DetachAllocationNativeContext(allocation)")
    delete_allocation = destroy_allocation.find("deleteallocation;", detach_call)
    if min(unlink_binding, release_binding, clear_binding, detach_call, delete_allocation) < 0 or not (
        unlink_binding < release_binding < clear_binding and detach_call < delete_allocation
    ):
        fail("DestroyAllocation must drop its context pin before deleting the KMD allocation")

    deferred_finalize = canonical_code(function_body("FinalizeDeferredNativeContextDestroy", WDDM_DDI_CODE))
    canonical_wddm_ddi = canonical_code(WDDM_DDI_CODE)
    for fragment in (
        "constULONGVIOGPU_WDDM_DEFERRED_CONTEXT_DESTROY_MAX_ATTEMPTS=64;",
        "constLONGLONGVIOGPU_WDDM_DEFERRED_CONTEXT_DESTROY_RETRY_DELAY_100NS=10LL*1000*10;",
    ):
        if canonical_wddm_ddi.count(fragment) != 1:
            fail(f"deferred context destroy must retain its bounded retry constant: {fragment}")
    require_order(
        deferred_finalize,
        (
            "context=allocation->DeferredContext;",
            "if(context==NULL)",
            "context->Device!=NULL||context->DeferredAdapter==NULL",
            "InterlockedCompareExchange(&context->DestroyState,VioGpuWddmContextDestroyFinalizing,VioGpuWddmContextDestroyDeferred)",
            "for(ULONGattempt=0;attempt<VIOGPU_WDDM_DEFERRED_CONTEXT_DESTROY_MAX_ATTEMPTS;++attempt)",
            "context->DeferredAdapter->DestroyNativeContext(&context->NativeContext,&released);",
            "VioGpuAdapter::IsNativeContextReleased(&context->NativeContext)",
            "released||status!=STATUS_DEVICE_BUSY",
            "retryDelay.QuadPart=-VIOGPU_WDDM_DEFERRED_CONTEXT_DESTROY_RETRY_DELAY_100NS;",
            "KeDelayExecutionThread(KernelMode,FALSE,&retryDelay);",
            "if(!released)",
            "InterlockedExchange(&context->DestroyState,VioGpuWddmContextDestroyDeferred);",
            "allocation->DeferredContext=NULL;",
            "context->Signature=0;",
            "deletecontext;",
        ),
        "deferred context finalization must remain retryable until Host ownership is proven released",
    )
    if deferred_finalize.count("KeGetCurrentIrql()!=PASSIVE_LEVEL") != 1:
        fail("deferred context destroy retry must run only at PASSIVE_LEVEL")
    if deferred_finalize.count("context->DeferredAdapter->DestroyNativeContext(&context->NativeContext,&released)") != 1:
        fail("deferred context destroy must use one bounded retry-loop call site")
    if deferred_finalize.count("attempt+1==VIOGPU_WDDM_DEFERRED_CONTEXT_DESTROY_MAX_ATTEMPTS") != 1:
        fail("deferred context destroy retry must stop before delaying beyond its final attempt")
    if deferred_finalize.find("allocation->DeferredContext=NULL;") < deferred_finalize.find("if(!released)"):
        fail("failed deferred context finalization must retain its allocation retry anchor")

    invalidate_registrations = canonical_code(
        function_body("VioGpuAdapter::InvalidateNativeContextRegistrationsLocked", VIOGPU_CODE)
    )
    if "AllocationClosing" in invalidate_registrations:
        fail("adapter reset must preserve a deferred context close until its last allocation detach")

    create_host = canonical_code(function_body("VioGpuAdapter::CreateNativeGuestAllocation", VIOGPU_CODE))
    host_sequence = (
        create_host.find("entries==NULL||entryCount==0"),
        create_host.find("request.flags=msmFlags|MSM_BO_GUEST_ALLOC;"),
        create_host.find("TryReferenceNativeAllocationCount(snapshot->Owner)"),
        # The submit now carries a diagnostic so a Host stall can be told from a
        # Host refusal after the latch; the ordering it anchors is unchanged.
        create_host.find("m_CtrlQueue.SubmitNativeControl(snapshot->ContextId,&request,sizeof(request),&submitDiagnostic)"),
        create_host.find("m_CtrlQueue.CreateNativeGuestBlob("),
    )
    if min(host_sequence) < 0 or list(host_sequence) != sorted(host_sequence):
        fail("guest-backed BO creation must bind GEM_NEW ownership before creating its guest-memory blob")
    # Admission refuses a faulted context before GEM_NEW; once GEM_NEW is
    # confirmed only a transport generation change may latch the adapter.
    submit_at = create_host.find("m_CtrlQueue.SubmitNativeControl(snapshot->ContextId,&request,sizeof(request),&submitDiagnostic)")
    if create_host.find("!VioGpuNativeControlFaultsClear(this,snapshot->Owner))", 0, submit_at) < 0:
        fail("guest-backed BO creation must refuse a faulted context before GEM_NEW")
    if create_host.find("VioGpuNativeControlFaultsClear", submit_at) >= 0:
        fail("a context fault after a confirmed GEM_NEW must not latch the adapter")
    for fragment in (
        "resourceId!=blobId",
        "resourceId==MAXUINT",
        "backingSize>MAXULONG",
        "backingSize<PAGE_SIZE",
        "logicalSize>MAXULONGLONG-(PAGE_SIZE-1)",
        "constULONGLONGlogicalAlignedSize=(logicalSize+PAGE_SIZE-1)&~((ULONGLONG)PAGE_SIZE-1);",
        "logicalAlignedSize!=(ULONGLONG)backingSize",
        "entries==NULL||entryCount==0",
        "capset.msm.has_cached_coherent==0",
        "(msmFlags&MSM_BO_CACHED_COHERENT)==0",
        "(blobFlags&VIRTIO_GPU_BLOB_FLAG_CREATE_GUEST_HANDLE)==0",
    ):
        if create_host.count(fragment) != 1:
            fail(f"guest-backed BO creation must preserve its WB/SG/guest-handle contract: {fragment}")

    create_blob_call = create_host.find("result=m_CtrlQueue.CreateNativeGuestBlob(")
    blob_failure = create_host.find("if(result!=VioGpuHostContextConfirmed)", create_blob_call)
    rollback_gate = create_host.find("if(result!=VioGpuHostContextUnknown)", blob_failure)
    rollback_unref = create_host.find("rollback=m_CtrlQueue.UnrefNativeResource(resourceId);", rollback_gate)
    rollback_proof = create_host.find(
        "if(rollback==VioGpuHostContextConfirmed&&ReleaseNativeAllocationCount(snapshot->Owner))", rollback_unref
    )
    release_count = rollback_proof
    release_ownership = create_host.find("*ownershipRetained=FALSE;", release_count)
    preserve_result = create_host.find("returnresult;", release_ownership)
    # The unproven tail no longer escalates.  It records the unproven Host side,
    # releases the guest's own reference and quarantines the owning context, in
    # that order -- recording before releasing, so a snapshot taken between them
    # cannot show a released count with no reason attached.
    unproven_record = create_host.find(
        "RecordNativeOwnerUnprovenReleaseAtAnyIrql(VioGpuNativeUnprovenReleaseBlobRollback);", preserve_result
    )
    unproven_release = create_host.find("ReleaseNativeAllocationCount(snapshot->Owner);", unproven_record)
    poison = create_host.find("VioGpuQuarantineNativeContextOwner(snapshot->Owner,", unproven_release)
    unknown_result = create_host.find("returnVioGpuHostContextUnknown;", poison)
    rollback_sequence = (
        create_blob_call,
        blob_failure,
        rollback_gate,
        rollback_unref,
        rollback_proof,
        release_count,
        release_ownership,
        preserve_result,
        unproven_record,
        unproven_release,
        poison,
        unknown_result,
    )
    if min(rollback_sequence) < 0 or list(rollback_sequence) != sorted(rollback_sequence):
        fail("failed blob creation must roll back confirmed GEM_NEW ownership or release it as unproven")
    if "FailNativeContextAtAnyIrql(" in create_host:
        fail("guest-backed BO creation must never escalate to the adapter: CTX_DESTROY is the Host-side backstop")
    if create_host.count("m_CtrlQueue.UnrefNativeResource(resourceId)") != 1:
        fail("failed blob creation must attempt exactly one GEM_NEW resource rollback")
    if "rollback==VioGpuHostContextRejected" in create_host:
        fail("INVALID_RESOURCE_ID cannot prove that an unattached GEM_NEW blob object was released")

    # A stale context generation is one context's problem.  Both currency checks
    # carried a comment saying so while still calling FailNativeContextAtAnyIrql;
    # on 58539 the post-blob one latched the adapter from RVA 0x45718 after a
    # fully successful allocation and cost every process its device.  Pin the
    # behaviour, not the comment: the only adapter-wide escalation left in this
    # function is the unknowable-transport path after failed blob creation.
    for fragment in (
        "RecordNativeContextGenerationStaleAtAnyIrql(VioGpuNativeGenerationStalePreBlob);"
        "VioGpuQuarantineNativeContextOwner(snapshot->Owner,VioGpuNativeQuarantineGuestAllocStalePreBlob);"
        "returnVioGpuHostContextUnknown;",
        "RecordNativeContextGenerationStaleAtAnyIrql(VioGpuNativeGenerationStalePostBlob);"
        "VioGpuQuarantineNativeContextOwner(snapshot->Owner,VioGpuNativeQuarantineGuestAllocStalePostBlob);"
        "returnVioGpuHostContextUnknown;",
    ):
        if create_host.count(fragment) != 1:
            fail(f"a stale context generation must quarantine its own context, not the adapter: {fragment}")
    # Four: two in the pre-GEM_NEW admission condition, then the pre-blob and
    # post-blob checks pinned above.  Counted so a check cannot be deleted to
    # make the two fragments above vacuously true.
    if create_host.count("IsNativeContextGenerationCurrent(snapshot->Generation,snapshot->ResetGeneration)") != 4:
        fail("guest-backed BO creation must keep all four generation-currency checks")
    # Superseded by 58546: this function no longer escalates at all, which the
    # "must never escalate" check above enforces.  The count that used to justify
    # the surviving escalation only gates context teardown, and CTX_DESTROY is
    # what frees a context's remaining objects, so blocking teardown made a
    # possible leak certain.
    destroy_host = canonical_code(function_body("VioGpuAdapter::DestroyNativeGuestAllocation", VIOGPU_CODE))
    if "result==VioGpuHostContextConfirmed||result==VioGpuHostContextRejected" in destroy_host:
        fail("guest allocation teardown cannot treat INVALID_RESOURCE_ID as released ownership")
    for fragment in (
        "if(result==VioGpuHostContextConfirmed)",
        "resourceId==MAXUINT",
        "elseif(result==VioGpuHostContextUnknown||result==VioGpuHostContextRejected)",
        "returnVioGpuHostContextUnknown;",
    ):
        if fragment == "returnVioGpuHostContextUnknown;":
            if destroy_host.count(fragment) < 1:
                fail(f"guest allocation teardown must quarantine unproven UNREF ownership: {fragment}")
        elif destroy_host.count(fragment) != 1:
            fail(f"guest allocation teardown must quarantine unproven UNREF ownership: {fragment}")
    # Twice now: once on a confirmed UNREF, once on an unproven one.  Both release
    # the guest's own reference, which is certain either way; only the Host side
    # differs, and that is recorded rather than used to block teardown.
    if destroy_host.count("ReleaseNativeAllocationCount(snapshot->Owner)") != 2:
        fail("guest allocation teardown must release the guest reference on both the proven and unproven paths")
    # The only escalation left here is the count underflow, which is the driver
    # contradicting its own entry validation rather than anything about the Host.
    if destroy_host.count("FailNativeContextAtAnyIrql(") != 1:
        fail("guest allocation teardown may escalate only for an allocation-count underflow")
    if "FailNativeContextAtAnyIrql(VioGpuNativeFailSiteGuestAllocCountUnderflow)" not in destroy_host:
        fail("the surviving teardown escalation must be the allocation-count underflow")

    release_ownership = canonical_code(function_body("ReleaseAllocationHostOwnership", WDDM_DDI_CODE))
    for fragment in (
        "allocation==NULL||!IsNativeAllocation(allocation)",
        "allocation->ResourceId<VIOGPU_NATIVE_RESOURCE_ID_START",
        "allocation->ResourceId==MAXUINT",
        "allocation->BlobId!=allocation->ResourceId",
    ):
        if fragment not in release_ownership:
            fail(f"Host ownership release must reject an unpaired Native resource identity: {fragment}")

    create_blob = canonical_code(function_body("CtrlQueue::CreateNativeGuestBlob", QUEUE_CODE))
    for fragment in (
        "resource_id==MAXUINT",
        "resource_id!=blob_id",
        "entries[index].addr==0",
        "entries[index].addr>MAXULONGLONG-(entries[index].length-1)",
    ):
        if create_blob.count(fragment) != 1:
            fail(f"guest blob creation must reject an unpaired or exhausted resource identity: {fragment}")
    blob_sequence = (
        create_blob.find("for(UINTindex=0;index<entry_count;++index)"),
        create_blob.find("entryBytes+=entries[index].length;"),
        create_blob.find("if(entryBytes!=size)"),
        create_blob.find("PGPU_MEM_ENTRYownedEntries="),
        create_blob.find("RtlCopyMemory(ownedEntries,entries,entriesSize);"),
        create_blob.find("command->blob_mem=VIRTIO_GPU_BLOB_MEM_HOST3D_GUEST;"),
        create_blob.find("command->blob_flags=blob_flags;"),
        create_blob.find("command->nr_entries=entry_count;"),
        create_blob.find("vbuf->data_buf=ownedEntries;"),
        create_blob.find("SubmitNativeSynchronousLocked(vbuf,&releaseBuffer,&submitted)"),
    )
    if min(blob_sequence) < 0 or list(blob_sequence) != sorted(blob_sequence):
        fail("RESOURCE_CREATE_BLOB must validate and submit the complete queue-owned HOST3D_GUEST SG table")

    paging = canonical_code(function_body("VioGpuWddmBuildPagingBuffer", WDDM_DDI_CODE))
    if "pagingBuffer->Transfer.TransferOffset!=0" in paging or "TransferSize!=allocation->BackingSize" in paging:
        fail("BuildPagingBuffer must accept VidMm sub-transfers instead of requiring a whole allocation")
    worker = canonical_code(function_body("ExecutePagingTransaction", WDDM_DDI_CODE))
    for fragment in (
        "HasMappedAllocationBacking(allocation)",
        "EnsureStandard2DAllocationBacking(allocation)",
        "VioGpuResourceBackingAttached(allocation->Resource2DState)",
        "allocation->Resource2DResetGeneration!=0",
        "!transaction->Adapter->IsHardwareResetRequested()",
        "!transaction->TransferDataComplete",
        "transaction->Adapter->IsHardwareResetRequested()",
        "allocation->ResourceId>=VIOGPU_NATIVE_RESOURCE_ID_START",
        "allocation->ResourceId!=MAXUINT",
        "allocation->BlobId==allocation->ResourceId",
    ):
        if fragment not in worker:
            fail(f"passive paging execution must validate the retained VidMm backing: {fragment}")
    if "pagingBuffer->MultipassOffset!=0" in paging or "pagingBuffer->MultipassOffset=" in paging:
        fail("atomic paging markers must leave MultipassOffset unchanged")
    software_paging = canonical_code(function_body("BuildSoftwarePagingTransaction", WDDM_DDI_CODE))
    if "ResolveTransferMdlAddress(transferMdl,mdlOffset,transferSize,&systemAddress);" not in software_paging or \
       "CopyAperturePlacement(allocation," not in software_paging:
        fail("BuildPagingBuffer transfers must copy through the retained VidMm MDL mapping")

    transfer_mdl = canonical_code(function_body("ResolveTransferMdlAddress", WDDM_DDI_CODE))
    for fragment in (
        "MmGetMdlByteOffset(mdl)!=0",
        "(mdl->MdlFlags&MDL_PAGES_LOCKED)==0",
    ):
        if fragment not in transfer_mdl:
            fail(f"paging transfers must reject non-page-locked MDLs before system mapping: {fragment}")

    map_aperture = canonical_code(function_body("MapApertureAllocation", WDDM_DDI_CODE))
    for fragment in (
        "MmGetMdlByteOffset(mdl)!=0",
        "(mdl->MdlFlags&MDL_PAGES_LOCKED)==0",
    ):
        if fragment not in map_aperture:
            fail(f"aperture mapping must reject non-page-locked MDLs before treating PFNs as guest backing: {fragment}")
    for fragment in (
        "constBOOLEANnativeAhbPrimary=!allocation->HostSurface&&IsNativeAhbPrimaryAllocation(allocation);",
        "if(!nativeAhbPrimary&&(mdl==NULL||MmGetMdlByteCount(mdl)==0||MmGetMdlByteOffset(mdl)!=0||(mdl->MdlFlags&MDL_PAGES_LOCKED)==0))",
        "if(nativeAhbPrimary)",
        "SIZE_TbasePage=offsetInPages;",
        "numberOfPages<=allocationPageCount",
    ):
        if fragment not in map_aperture:
            fail(f"Native AHB aperture mapping must use placement arithmetic without a guest MDL: {fragment}")

    color_present = canonical_code(function_body("VioGpuAdapter::PresentColorResource", VIOGPU_CODE))
    if "if(result==VioGpuHostContextConfirmed&&!nativeAhb)" not in color_present:
        fail("Native AHB color publication must skip TRANSFER_TO_HOST_2D")
    color_worker = canonical_code(function_body("VioGpuColorPresentWorker", WDDM_DDI_CODE))
    if "VioGpuResourceNativeAhbMapped(allocation->Resource2DState)" not in color_worker or \
       "allocation->Resource2DResetGeneration,nativeAhb" not in color_worker:
        fail("Native AHB color publication must reach PresentColorResource without a guest backing assumption")

    private_matches = re.findall(
        r"\bstruct\s+VIOGPU_WDDM_KMD_DMA_PRIVATE\s*\{(.*?)\}\s*;",
        WDDM_DDI_HEADER_CODE,
        re.DOTALL,
    )
    private_header = canonical_code(private_matches[0]) if len(private_matches) == 1 else ""
    for field in (
        "ULONGSignature;",
        "USHORTVersion;",
        "USHORTKind;",
        "PVOIDDmaBuffer;",
        "UINTDmaBufferSize;",
        "UINTCommandLength;",
        "UINTContextId;",
        "LONGGeneration;",
        "ULONGLONGResetGeneration;",
        "UINTFlags;",
        "PVOIDPacket;",
        "UINTPacketLength;",
        "UINTReserved;",
    ):
        if private_header.count(field) != 1:
            fail(f"WDDM DMA private data must retain one exact field: {field}")

    packet_matches = re.findall(
        r"\bstruct\s+VIOGPU_WDDM_PAGING_DMA_PACKET\s*\{(.*?)\}\s*;",
        WDDM_DDI_HEADER_CODE,
        re.DOTALL,
    )
    packet_header = canonical_code(packet_matches[0]) if len(packet_matches) == 1 else ""
    for field in (
        "ULONGSignature;",
        "USHORTVersion;",
        "USHORTSize;",
        "UINTOperation;",
        "UINTFlags;",
        "UINTResourceId;",
        "UINTContextId;",
        "LONGContextGeneration;",
        "UINTReserved;",
        "ULONGLONGResetGeneration;",
        "ULONGLONGPlacementOffset;",
        "ULONGLONGTransferOffset;",
        "ULONGLONGTransferSize;",
    ):
        if packet_header.count(field) != 1:
            fail(f"paging DMA packet must retain one exact field: {field}")
    for fragment in (
        "VioGpuWddmDmaPrivateVersion=1",
        "VioGpuWddmDmaKindRender=1",
        "VioGpuWddmDmaKindPaging=2",
        "VioGpuWddmPagingFlagSoftwareCompleted=1<<7",
    ):
        if canonical_code(WDDM_DDI_HEADER_CODE).count(fragment) != 1:
            fail(f"paging DMA contract must expose one fixed revision/kind marker: {fragment}")

    paging_validator = canonical_code(function_body("ValidatePagingDmaPacket", WDDM_DDI_CODE))
    for fragment in (
        "privateData->Kind!=VioGpuWddmDmaKindPaging",
        "privateData->Packet!=privateData->DmaBuffer",
        "privateData->Submission!=pagingPrivate",
        "BOOLEANhasContext=packet->ContextId!=0;",
        "packet->ResourceId<VIOGPU_NATIVE_RESOURCE_ID_START",
        "packet->ResourceId>=VIOGPU_NATIVE_RESOURCE_ID_START",
        "packet->ResourceId==MAXUINT",
        "packet->TransferOffset>MAXUINT",
        "packet->TransferSize>MAXULONG",
        "(packet->PlacementOffset&(PAGE_SIZE-1))!=0",
        "(packet->Flags&~allowedFlags)!=0",
        "((packet->Flags&VioGpuWddmPagingFlagSoftwareCompleted)!=0)==hostSurface",
        "hostSurface!=(transaction->Allocation->HostSurface!=FALSE)",
        "packet->Operation==DXGK_OPERATION_TRANSFER",
        "operationFlags==VioGpuWddmPagingFlagPageIn",
        "operationFlags==VioGpuWddmPagingFlagPageOut",
        "pageOut&&!hostSurface&&(packet->Flags&VioGpuWddmPagingFlagAllocationIdle)==0",
        "packet->Operation==DXGK_OPERATION_FILL",
        "operationFlags==VioGpuWddmPagingFlagFill",
        "packet->Operation==DXGK_OPERATION_DISCARD_CONTENT",
        "operationFlags==VioGpuWddmPagingFlagDiscard",
        "packet->TransferOffset>MAXULONGLONG-packet->TransferSize",
        "packet->PlacementOffset>MAXULONGLONG-packet->TransferOffset",
    ):
        if fragment not in paging_validator:
            fail(f"paging DMA validation must reject stale or malformed packet state: {fragment}")
    if paging_validator.count("packet->TransferSize-1<=MAXULONGLONG-") != 2:
        fail("paging DMA validation must bound both transfer and fill placement extents")

    if "pagingBuffer->MultipassOffset!=0" in paging or "pagingBuffer->MultipassOffset=" in paging:
        fail("atomic paging markers must leave MultipassOffset unchanged")
    capacity = paging.find(
        "pagingBuffer->DmaSize<sizeof(VIOGPU_WDDM_PAGING_DMA_PACKET)||"
        "pagingBuffer->DmaBufferPrivateDataSize<sizeof(VIOGPU_WDDM_PAGING_PRIVATE)"
    )
    if capacity < 0:
        fail("BuildPagingBuffer must snapshot and check both DMA capacities")
    publication = software_paging.find("RtlZeroMemory(packet,sizeof(*packet));")
    private_publication = software_paging.find("RtlZeroMemory(pagingPrivate,sizeof(*pagingPrivate));", publication)
    cursor_publication = software_paging.find(
        "pagingBuffer->pDmaBuffer=static_cast<BYTE*>(dmaBuffer)+sizeof(*packet);", private_publication
    )
    private_cursor = software_paging.find(
        "pagingBuffer->pDmaBufferPrivateData=static_cast<BYTE*>(privateBuffer)+sizeof(*pagingPrivate);",
        cursor_publication,
    )
    if min(publication, private_publication, cursor_publication, private_cursor) < 0:
        fail("BuildPagingBuffer must publish one packet/private record and advance both cursors")
    for fragment in (
        "packet->Signature=VIOGPU_WDDM_PAGING_DMA_SIGNATURE;",
        "packet->Version=VioGpuWddmDmaPrivateVersion;",
        "packet->Size=static_cast<USHORT>(sizeof(*packet));",
        "packet->Operation=static_cast<UINT>(pagingBuffer->Operation);",
        "packet->Flags=packetFlags;",
        "packet->ResourceId=allocation->ResourceId;",
        "packet->Reserved=0;",
        "privateData->Signature=VIOGPU_WDDM_DMA_SIGNATURE;",
        "privateData->Version=VioGpuWddmDmaPrivateVersion;",
        "privateData->Kind=VioGpuWddmDmaKindPaging;",
        "privateData->Packet=packet;",
        "privateData->PacketLength=sizeof(*packet);",
        "privateData->Reserved=0;",
        "pagingBuffer->DmaSize=dmaSize-sizeof(*packet);",
        "pagingBuffer->DmaBufferPrivateDataSize=privateSize-sizeof(*pagingPrivate);",
    ):
        if software_paging.count(fragment) != 1:
            fail(f"BuildPagingBuffer packet publication must retain exact metadata/cursors: {fragment}")
    if not (0 <= capacity and 0 <= publication < private_publication < cursor_publication < private_cursor):
        fail("BuildPagingBuffer must publish metadata only after operation success and in cursor order")

    render_body = function_body("VioGpuWddmRender", WDDM_DDI_CODE)
    render = canonical_code(render_body)
    for fragment in (
        "privateData->Version=VioGpuWddmDmaPrivateVersion;",
        "privateData->Kind=VioGpuWddmDmaKindRender;",
        "privateData->Packet=dmaBuffer;",
        "privateData->PacketLength=render->CommandLength;",
        "privateData->Reserved=0;",
        "privateData,sizeof(*privateData),render->CommandLength",
        "render->pDmaBufferPrivateData=static_cast<BYTE*>(render->pDmaBufferPrivateData)+sizeof(*privateData);",
        "render->DmaBufferPrivateDataSize-=sizeof(*privateData);",
    ):
        if render.count(fragment) != 1:
            fail(f"Render private data must identify its exact DMA kind and payload: {fragment}")
    render_private_pointer_writes = variable_write_offsets(render_body, "render->pDmaBufferPrivateData")
    render_private_size_writes = variable_write_offsets(render_body, "render->DmaBufferPrivateDataSize")
    render_publication = render_body.find("submissionPublished = TRUE;")
    if len(render_private_pointer_writes) != 1 or len(render_private_size_writes) != 1 or render_publication < 0 or \
       render_private_pointer_writes[0] < render_publication or render_private_size_writes[0] < render_publication:
        fail("Render must consume exactly one private-data record only after publishing its submission")


def check_native_guest_allocation_extent_math() -> None:
    page_size = 4096
    max_u64 = (1 << 64) - 1

    def page_round(logical_size: int) -> Optional[int]:
        if logical_size == 0 or logical_size > max_u64 - (page_size - 1):
            return None
        return (logical_size + page_size - 1) & ~(page_size - 1)

    for logical_size, backing_size in (
        (page_size, page_size),
        (page_size + 1, page_size * 2),
        (page_size * 2 - 1, page_size * 2),
    ):
        rounded = page_round(logical_size)
        if rounded != backing_size:
            fail(f"page-rounded logical extent must accept matching backing: {logical_size}, {backing_size}")

    for logical_size, backing_size in (
        (0, page_size),
        (page_size, page_size * 2),
        (page_size + 1, page_size),
        (max_u64 - (page_size - 2), max_u64),
    ):
        rounded = page_round(logical_size)
        if rounded is not None and rounded == backing_size:
            fail(f"page-rounded logical extent must reject mismatched backing: {logical_size}, {backing_size}")


def check_allocation_lifecycle_wait_status_contract() -> None:
    """Every mutex wait must require the exact STATUS_SUCCESS result.

    KeWaitForSingleObject can return a positive STATUS_TIMEOUT.  NT_SUCCESS
    therefore cannot be used as the ownership test for these lifecycle
    wrappers; accepting it would execute callback code without holding the
    allocation mutex and could release an unowned mutex on the unwind path.
    """

    present_helper = canonical_code(function_body("AcquirePresentAllocationLifecycles", WDDM_DDI_CODE))
    if present_helper.count("if(status!=STATUS_SUCCESS)") != 2 or present_helper.count(
        "if(NT_SUCCESS(status)){status=STATUS_GRAPHICS_ALLOCATION_BUSY;}"
    ) != 2:
        fail("Present lifecycle waits must reject positive wait statuses and normalize them before returning")

    exact_guards = (
        ("ValidateCommandHeader", "allocationStatus=AcquireAllocationLifecycle(allocation);", "if(allocationStatus!=STATUS_SUCCESS)"),
        ("ApplyRenderPrepatches", "status=AcquireAllocationLifecycle(allocation);", "if(status!=STATUS_SUCCESS)"),
        ("VioGpuWddmOpenAllocation", "status=AcquireAllocationLifecycle(allocation);", "if(status==STATUS_SUCCESS)"),
        ("ExecutePagingTransaction", "status=AcquireAllocationLifecycle(allocation);", "if(status!=STATUS_SUCCESS)"),
        ("MapApertureAllocation", "status=AcquireAllocationLifecycle(allocation);", "if(status!=STATUS_SUCCESS)"),
        ("UnmapApertureAllocation", "status=AcquireAllocationLifecycle(allocation);", "if(status!=STATUS_SUCCESS)"),
        ("VioGpuWddmPatch", "status=AcquireAllocationLifecycle(allocation);", "if(status!=STATUS_SUCCESS)"),
        ("BindStandardPrimaryScanout", "status=AcquireAllocationLifecycle(allocation);", "if(status!=STATUS_SUCCESS)"),
    )
    for function_name, acquisition, guard in exact_guards:
        body = canonical_code(function_body(function_name, WDDM_DDI_CODE))
        call = body.find(acquisition)
        guarded = body.find(guard, call + len(acquisition)) if call >= 0 else -1
        if call < 0 or guarded < 0:
            fail(f"{function_name} must test lifecycle acquisition with exact STATUS_SUCCESS")

    software = canonical_code(function_body("BuildSoftwarePagingTransaction", WDDM_DDI_CODE))
    for fragment in (
        "BOOLEANlifecycleAcquired=status==STATUS_SUCCESS;",
        "if(status==STATUS_SUCCESS)",
    ):
        if software.count(fragment) == 0:
            fail(f"BuildSoftwarePagingTransaction must keep mutex ownership exact: {fragment}")

    for function_name in ("ExecutePresentTransaction", "BuildAllocationBlit"):
        body = canonical_code(function_body(function_name, WDDM_DDI_CODE))
        call = body.find("AcquirePresentAllocationLifecycles(")
        if call < 0 or body.find("status!=STATUS_SUCCESS", call) < 0:
            fail(f"{function_name} must reject a positive Present lifecycle wait status")

    render_references = canonical_code(function_body("AcquireRenderAllocationReferences", WDDM_DDI_CODE))
    call = render_references.find("NTSTATUSstatus=AcquireAllocationLifecycle(allocation);")
    if call < 0:
        fail("AcquireRenderAllocationReferences must acquire each allocation lifecycle")
    if render_references.find("if(status==STATUS_SUCCESS)", call) < 0:
        fail("AcquireRenderAllocationReferences must release the mutex only after exact acquisition")
    if render_references.find("elseif(NT_SUCCESS(status)){status=STATUS_GRAPHICS_ALLOCATION_BUSY;}", call) < 0:
        fail("AcquireRenderAllocationReferences must normalize a positive wait result")
    if render_references.find("if(status!=STATUS_SUCCESS)", call) < 0:
        fail("AcquireRenderAllocationReferences must reject any non-success lifecycle result")

    software_return = canonical_code(function_body("BuildSoftwarePagingTransaction", WDDM_DDI_CODE))
    if "returnstatus==STATUS_SUCCESS?STATUS_SUCCESS:STATUS_GRAPHICS_ALLOCATION_BUSY;" not in software_return:
        fail("BuildSoftwarePagingTransaction must not convert a positive wait result into success")


def check_paging_buffer_status_contract() -> None:
    """DxgkDdiBuildPagingBuffer may answer only success or a DMA-buffer retry.

    dxgmms1!VIDMM_GLOBAL::CompleteBuildPagingBufferIteration tests the value the
    miniport returned: an NT_SUCCESS status completes the iteration, exactly
    STATUS_GRAPHICS_INSUFFICIENT_DMA_BUFFER enlarges the paging buffer and
    reissues the same operation, and every other status reaches
    KeBugCheckEx(0x0000010E, 0xB, pagingBuffer, status, ...).  The miniport has
    already returned by then, so no driver frame appears in the dump.  Route
    every refusal through the sanitizing helper instead, which reports the
    operation complete and drives the adapter into reset.
    """

    dispatch = canonical_code(function_body("VioGpuWddmBuildPagingBuffer", WDDM_DDI_CODE))
    if "STATUS_GRAPHICS_ALLOCATION_BUSY" in dispatch:
        fail("BuildPagingBuffer must never return STATUS_GRAPHICS_ALLOCATION_BUSY: VidMm bugchecks 0x10E on it")
    for returned in re.findall(r"return([A-Za-z0-9_]+)[;(]", dispatch):
        if returned in ("STATUS_SUCCESS", "STATUS_GRAPHICS_INSUFFICIENT_DMA_BUFFER", "CompletePagingBufferOperation"):
            continue
        fail(f"BuildPagingBuffer returned an unvetted status: {returned}")

    helper = canonical_code(function_body("CompletePagingBufferOperation", WDDM_DDI_CODE))
    for fragment in (
        "if(NT_SUCCESS(status)||status==STATUS_GRAPHICS_INSUFFICIENT_DMA_BUFFER)",
        "returnstatus;",
        "adapter->RecordNativeApertureFailure(stage,status);",
        "adapter->CountNativePagingReset();",
        "adapter->RequestHardwareResetAtAnyIrql();",
        "returnSTATUS_SUCCESS;",
    ):
        if fragment not in helper:
            fail(f"the paging-buffer status helper must fail closed into a reset: {fragment}")

    aperture = canonical_code(function_body("MapApertureAllocation", WDDM_DDI_CODE))
    # Four genuine refusal exits remain: arguments, lifecycle, placement and the
    # combined validate/backing/host tail.  The snapshot gate is no longer one of
    # them -- a dead owning context is reported as mapped and counted under
    # CountNativeApertureMapSkip, because refusing costs the whole boot.
    if aperture.count("adapter->RecordNativeApertureFailure(") < 4:
        fail("MapApertureAllocation must attribute every refusal to a stage")
    if "adapter->CountNativeApertureMapSkip();" not in aperture:
        fail("MapApertureAllocation must count every map refused for a non-live owning context")
    # Reporting the map done without performing it was measured worse, not
    # better: 0/40 against 23/40, because the skipped mappings are ones the
    # adapter needs (see report section 44).  The refusal stands until the
    # non-live-context window itself is fixed; a0e38b46 keeps it from
    # bugchecking either way.
    if "DescribeAllocationNativeContextSnapshotFailure(allocation)" not in aperture:
        fail("a refused map must record which snapshot condition failed")


def check_wddm_context_lifetime() -> None:
    context_header = canonical_code(WDDM_DDI_HEADER_CODE)
    for required in (
        "EX_RUNDOWN_REFOperations;",
        "BOOLEANOperationsRundownCompleted;",
    ):
        if context_header.count(required) != 1:
            fail(f"WDDM context must expose one retry-safe operations rundown field: {required}")

    closing_definitions = re.findall(
        r"\bconst\s+LONG\s+VIOGPU_WDDM_DEVICE_CLOSING\s*=\s*"
        r"static_cast\s*<\s*LONG\s*>\s*\(\s*0x80000000UL\s*\)\s*;",
        WDDM_DDI_CODE,
    )
    mask_definitions = re.findall(
        r"\bconst\s+LONG\s+VIOGPU_WDDM_DEVICE_REFERENCE_MASK\s*=\s*0x7FFFFFFF\s*;",
        WDDM_DDI_CODE,
    )
    if len(closing_definitions) != 1 or len(mask_definitions) != 1:
        fail("device lifetime must reserve the high bit for closing and low 31 bits for references")

    reference = canonical_code(
        function_body_with_parameters(
            "ReferenceDevice",
            "VIOGPU_WDDM_DEVICE *device",
            WDDM_DDI_CODE,
        )
    )
    reference_stages = (
        (reference.find("LONGstate=InterlockedCompareExchange(&device->ReferenceState,0,0);"), "state snapshot"),
        (
            reference.find(
                "while((state&VIOGPU_WDDM_DEVICE_CLOSING)==0&&state<VIOGPU_WDDM_DEVICE_REFERENCE_MASK)"
            ),
            "closing gate",
        ),
        (
            reference.find(
                "LONGobserved=InterlockedCompareExchange(&device->ReferenceState,state+1,state);"
            ),
            "reference acquisition",
        ),
        (reference.find("if(device->Signature==VIOGPU_WDDM_DEVICE_SIGNATURE)"), "signature validation"),
        (reference.find("DereferenceDevice(device);", 0), "failed-signature release"),
    )
    for (offset, description), (next_offset, next_description) in zip(reference_stages, reference_stages[1:]):
        if offset < 0 or next_offset < 0 or offset > next_offset:
            fail(f"device reference must perform {description} before {next_description}")
    if reference.count("InterlockedCompareExchange(&device->ReferenceState,state+1,state)") != 1:
        fail("device reference must use one closing-aware atomic acquisition")

    dereference = canonical_code(
        function_body_with_parameters(
            "DereferenceDevice",
            "VIOGPU_WDDM_DEVICE *device",
            WDDM_DDI_CODE,
        )
    )
    expected_dereference = (
        "LONGstate=InterlockedDecrement(&device->ReferenceState);"
        "NT_ASSERT((state&VIOGPU_WDDM_DEVICE_REFERENCE_MASK)!=VIOGPU_WDDM_DEVICE_REFERENCE_MASK);"
        "UNREFERENCED_PARAMETER(state);"
    )
    if dereference != expected_dereference:
        fail("device dereference must preserve the closing bit while decrementing one low-bit reference")

    create_device = canonical_code(function_body("VioGpuWddmCreateDevice", WDDM_DDI_CODE))
    if create_device.count("device->ReferenceState=0;") != 1:
        fail("CreateDevice must initialize one open zero-reference state")

    destroy_device = canonical_code(function_body("VioGpuWddmDestroyDevice", WDDM_DDI_CODE))
    destroy_stages = (
        (destroy_device.find("LONGstate=InterlockedCompareExchange(&device->ReferenceState,0,0);"), "state snapshot"),
        (destroy_device.find("LONGclosingState=state|VIOGPU_WDDM_DEVICE_CLOSING;"), "closing state construction"),
        (
            destroy_device.find(
                "InterlockedCompareExchange(&device->ReferenceState,closingState,state)"
            ),
            "closing publication",
        ),
        (
            destroy_device.find("if((state&VIOGPU_WDDM_DEVICE_REFERENCE_MASK)!=0)"),
            "reference drain check",
        ),
        (destroy_device.find("returnSTATUS_DEVICE_BUSY;"), "busy retention"),
        (destroy_device.find("device->Signature=0;"), "signature invalidation"),
        (destroy_device.find("deletedevice;"), "device deletion"),
    )
    for (offset, description), (next_offset, next_description) in zip(destroy_stages, destroy_stages[1:]):
        if offset < 0 or next_offset < 0 or offset > next_offset:
            fail(f"DestroyDevice must perform {description} before {next_description}")
    if destroy_device.count(
        "InterlockedCompareExchange(&device->ReferenceState,closingState,state)"
    ) != 1:
        fail("DestroyDevice must publish closing exactly once and retain it across busy retry")

    create = canonical_code(function_body("VioGpuWddmCreateContext", WDDM_DDI_CODE))
    reserve = create.find("if(!ReferenceDevice(device))")
    allocate = create.find("context=new(NonPagedPoolNx)VIOGPU_WDDM_CONTEXT;")
    initialize_rundown = create.find("ExInitializeRundownProtection(&context->Operations);")
    publish_open = create.find("context->OperationsRundownCompleted=FALSE;")
    binding_lock = create.find("KeInitializeSpinLock(&context->NativeContext.BindingLock);")
    publish_type = create.find("context->Type=contextType;")
    publish_native_state = create.find(
        "context->NativeContext.State=contextType==VioGpuWddmContextNative?"
        "VioGpuNativeContextAllocated:VioGpuNativeContextDead;"
    )
    host_create = create.find(
        "status=device->Adapter->CreateNativeContext(&context->NativeContext,privateData.ExpectedResetGeneration);"
    )
    publish = create.find("createContext->hContext=context;")
    if min(
        reserve,
        allocate,
        initialize_rundown,
        publish_open,
        binding_lock,
        publish_type,
        publish_native_state,
        host_create,
        publish,
    ) < 0 or not (
        reserve < allocate < initialize_rundown < publish_open < publish_type < binding_lock <
        publish_native_state < host_create < publish
    ):
        fail("CreateContext must initialize the typed context before conditional Host creation and publication")
    if create.count("ExInitializeRundownProtection(&context->Operations)") != 1 or create.count(
        "context->OperationsRundownCompleted=FALSE;"
    ) != 1:
        fail("CreateContext must publish exactly one initialized open operations rundown")
    if create.count("ReferenceDevice(device)") != 1 or create.count("DereferenceDevice(device)") != 2:
        fail("CreateContext must release its device reservation on both post-reservation failure paths")
    for condition, required_prefix in (
        (
            "context==NULL",
            "DereferenceDevice(device);returnSTATUS_NO_MEMORY;",
        ),
        (
            "status!=STATUS_SUCCESS",
            "context->Signature=0;deletecontext;DereferenceDevice(device);returnSTATUS_NO_MEMORY;",
        ),
    ):
        blocks = [
            canonical_code(body)
            for candidate, body, _, _ in if_blocks(function_body("VioGpuWddmCreateContext", WDDM_DDI_CODE))
            if canonical_code(candidate) == condition
        ]
        expected_blocks = [required_prefix]
        if condition == "status!=STATUS_SUCCESS":
            expected_blocks.append("DetachNativeDomain(context);")
        if sorted(blocks) != sorted(expected_blocks):
            fail("CreateContext must release the device reservation on every failed construction")

    destroy_body = function_body("VioGpuWddmDestroyContext", WDDM_DDI_CODE)
    destroy = canonical_code(destroy_body)
    rundown_blocks = [
        canonical_code(body)
        for condition, body, _, _ in if_blocks(destroy_body)
        if canonical_code(condition) == "!context->OperationsRundownCompleted"
    ]
    expected_rundown_close = (
        "ExWaitForRundownProtectionRelease(&context->Operations);"
        "ExRundownCompleted(&context->Operations);"
        "context->OperationsRundownCompleted=TRUE;"
    )
    if len(rundown_blocks) != 1 or rundown_blocks[0] != expected_rundown_close:
        fail("DestroyContext must wait and complete operations rundown exactly once across retries")
    release_default = destroy.find("BOOLEANreleased=context->Type!=VioGpuWddmContextNative;")
    native_destroy = destroy.find("context->Device->Adapter->DestroyNativeContext(")
    rundown_close = destroy.find(expected_rundown_close)
    release_guard = destroy.find("if(!released){returnNT_SUCCESS(status)?STATUS_DEVICE_NOT_READY:status;}", native_destroy)
    if min(rundown_close, release_default, native_destroy, release_guard) < 0 or not (
        rundown_close < release_default < native_destroy < release_guard
    ):
        fail("DestroyContext must close operations, bypass Host teardown for non-Native contexts, and prove release")
    if destroy.count("context->Type!=VioGpuWddmContextNative") != 1 or destroy.count(
        "if(!released&&context->Device!=NULL&&context->Device->Adapter!=NULL)"
    ) != 1:
        fail("DestroyContext must issue Host teardown only for an unreleased Native context")
    if (
        destroy.count("ExWaitForRundownProtectionRelease(&context->Operations)") != 1
        or destroy.count("ExRundownCompleted(&context->Operations)") != 1
        or destroy.count("context->OperationsRundownCompleted=TRUE;") != 1
        or "ExReInitializeRundownProtection(&context->Operations)" in WDDM_DDI_CODE
        or len(variable_write_offsets(destroy_body, "context->OperationsRundownCompleted")) != 1
    ):
        fail("context operations rundown must close once, stay closed on failure, and never reopen")
    destroy_sequence = (
        "VIOGPU_WDDM_DEVICE*device=context->Device;"
        "context->Signature=0;deletecontext;DereferenceDevice(device);returnSTATUS_SUCCESS;"
    )
    if destroy.count(destroy_sequence) != 1:
        fail("DestroyContext must release its device reservation only after context destruction is proven safe")

    drain_wait = canonical_code(
        function_body_with_parameters(
            "WaitForContextSubmissionProgress",
            "_In_ VIOGPU_WDDM_CONTEXT *context, _Inout_ ULONGLONG *stallDeadline",
            WDDM_DDI_CODE,
        )
    )
    for fragment in (
        "context==NULL||stallDeadline==NULL||KeGetCurrentIrql()!=PASSIVE_LEVEL",
        "ULONGLONGnow=KeQueryInterruptTime();",
        "delay.QuadPart=now>=*stallDeadline?0:-static_cast<LONGLONG>(*stallDeadline-now);",
        "KeWaitForSingleObject(&context->SubmissionProgressEvent,Executive,KernelMode,FALSE,&delay);",
        "if(status!=STATUS_SUCCESS){returnFALSE;}",
        "*stallDeadline=KeQueryInterruptTime()+VIOGPU_WDDM_CONTEXT_DESTROY_STALL_TIMEOUT_100NS;",
    ):
        if drain_wait.count(fragment) != 1:
            fail(f"context submission drain must use one bounded progress wait: {fragment}")
    if "KeDelayExecutionThread" in drain_wait or "NT_SUCCESS(status)" in drain_wait:
        fail("context submission drain must wait on its event and accept only exact wait success")
    if canonical_code(WDDM_DDI_CODE).count(
        "VIOGPU_WDDM_CONTEXT_DESTROY_STALL_TIMEOUT_100NS=10ULL*1000*1000"
    ) != 1:
        fail("context destroy must define one one-second no-progress deadline")

    stall_deadline = destroy.find(
        "ULONGLONGsubmissionStallDeadline=KeQueryInterruptTime()+"
        "VIOGPU_WDDM_CONTEXT_DESTROY_STALL_TIMEOUT_100NS;"
    )
    pending_retry = destroy.find(
        "if((asynchronous||submissionReferences!=0)&&"
        "WaitForContextSubmissionProgress(context,&submissionStallDeadline)){continue;}"
    )
    pending_invariant = destroy.find(
        "BOOLEANinvariantFailure=(empty&&submissionReferences!=0)||(!empty&&!asynchronous);",
        pending_retry,
    )
    pending_reset = destroy.find("if(invariantFailure){adapter->RequestHardwareResetAtAnyIrql();}", pending_invariant)
    owner_retry = destroy.find(
        "if(WaitForContextSubmissionProgress(context,&submissionStallDeadline)){continue;}",
        pending_reset,
    )
    owner_busy = destroy.find("returnSTATUS_GRAPHICS_ALLOCATION_BUSY;", owner_retry)
    if min(stall_deadline, pending_retry, pending_invariant, pending_reset, owner_retry, owner_busy) < 0 or not (
        stall_deadline < pending_retry < pending_invariant < pending_reset < owner_retry < owner_busy
    ):
        fail("DestroyContext must preserve completion dispatch for well-formed owners after the bounded deadline")
    if "adapter->RequestHardwareResetAtAnyIrql();" in destroy[owner_retry:owner_busy]:
        fail("DestroyContext must not suppress completion dispatch for a well-formed owner at the deadline")
    defer_failure = destroy.find("if(deferStatus!=STATUS_SUCCESS)")
    defer_busy = destroy.find("if(deferStatus!=STATUS_DEVICE_BUSY)", defer_failure)
    defer_reset = destroy.find("adapter->RequestHardwareResetAtAnyIrql();", defer_busy)
    defer_return = destroy.find("returndeferStatus;", defer_reset)
    if (
        destroy.count("adapter->RequestHardwareResetAtAnyIrql();") != 4
        or min(defer_failure, defer_busy, defer_reset, defer_return) < 0
        or not owner_busy < defer_failure < defer_busy < defer_reset < defer_return
    ):
        fail("DestroyContext must preserve retryable in-flight allocation close without requesting reset")

    deferred_destroy = canonical_code(function_body("DeferNativeContextDestroy", WDDM_DDI_CODE))
    require_order(
        deferred_destroy,
        (
            "KeAcquireSpinLock(&context->NativeContext.BindingLock,&oldIrql);",
            "references=context->NativeContext.AllocationReferences;",
            "registrationState=InterlockedCompareExchange(&context->NativeContext.State",
            "context->NativeContext.Registered&&context->NativeContext.Adapter!=NULL",
            "context->NativeContext.Adapter->GetVioGpu()==adapter",
            "owner->Registration==&context->NativeContext",
            "owner->Generation==context->NativeContext.Generation",
            "owner->ResetGeneration==context->NativeContext.ResetGeneration",
            "owner->ContextId==context->NativeContext.ContextId",
            "owner->ControlResourceCreated&&owner->ControlMapped&&owner->ControlResourceId!=0",
            "context->NativeContext.SubmitQueueId==owner->SubmitQueueId",
            "retired=!context->NativeContext.Registered&&context->NativeContext.Adapter==NULL&&owner==NULL",
            "context->NativeContext.SubmitQueueId==0&&registrationState==VioGpuNativeContextDead;",
            "valid=(live||retired)",
            "context->NativeContext.AllocationClosing=TRUE;",
            "rangeCount=0;",
            "entry=context->NativeContext.AllocationRanges.Flink;",
            "range->Registration!=&context->NativeContext||!range->Linked||rangeCount==MAXULONG",
            "if(!rangesValid||references<rangeCount)",
            "if(references>rangeCount)",
            "returnSTATUS_DEVICE_BUSY;",
            "if(references==0)",
            "context->DeferredAdapter=adapter;",
            "context->RuntimeContext=NULL;",
            "context->Device=NULL;",
            "InterlockedExchange(&context->DestroyState,VioGpuWddmContextDestroyDeferred);",
            "DereferenceDevice(device);",
        ),
        "context destroy must close allocation publication, drain in-flight creates, and defer balanced ownership",
    )
    if deferred_destroy.count("context->NativeContext.AllocationClosing=TRUE;") != 1:
        fail("Native Context destroy must publish allocation close exactly once under the binding lock")
    if deferred_destroy.count("returnSTATUS_DEVICE_BUSY;") != 1:
        fail("only an in-flight allocation reference/range mismatch may make Native Context close retryable")
    release_lock = "KeReleaseSpinLock(&context->NativeContext.BindingLock,oldIrql);"
    invalid_state = deferred_destroy.find("if(!valid)")
    invalid_state_release = deferred_destroy.find(release_lock, invalid_state)
    invalid_ranges = deferred_destroy.find("if(!rangesValid||references<rangeCount)", invalid_state_release)
    invalid_ranges_release = deferred_destroy.find(release_lock, invalid_ranges)
    busy_reference = deferred_destroy.find("if(references>rangeCount)", invalid_ranges_release)
    busy_reference_release = deferred_destroy.find(release_lock, busy_reference)
    zero_reference = deferred_destroy.find("if(references==0)", busy_reference_release)
    zero_reference_release = deferred_destroy.find(release_lock, zero_reference)
    device_release = deferred_destroy.find("DereferenceDevice(device);")
    final_reference_release = deferred_destroy.find(release_lock, device_release)
    release_sequence = (
        invalid_state,
        invalid_state_release,
        invalid_ranges,
        invalid_ranges_release,
        busy_reference,
        busy_reference_release,
        zero_reference,
        zero_reference_release,
        device_release,
        final_reference_release,
    )
    if (
        deferred_destroy.count(release_lock) != 5
        or min(release_sequence) < 0
        or list(release_sequence) != sorted(release_sequence)
    ):
        fail("Native Context close must unlock every invalid, in-flight, immediate, and deferred exit")
    defer_call = destroy.find("DeferNativeContextDestroy(context,adapter,&deferred)")
    defer_success = destroy.find("if(deferred){returnSTATUS_SUCCESS;}", defer_call)
    immediate_destroy = destroy.find("context->Device->Adapter->DestroyNativeContext(", defer_success)
    if min(defer_call, defer_success, immediate_destroy) < 0 or not defer_call < defer_success < immediate_destroy:
        fail("DestroyContext must publish deferred logical success before the immediate no-allocation Host path")

    for owner_type, reference_call in (
        ("Render", "ReferenceRenderSubmission(submission)"),
        ("Present", "ReferencePresentTransaction(transaction)"),
    ):
        reference_failure = canonical_code(
            f"if(!{reference_call}){{referenceFailed=TRUE;break;}}"
        )
        if destroy.count(reference_failure) != 1:
            fail(f"DestroyContext must fail closed when a linked {owner_type} owner cannot be referenced")
    if (
        destroy.count("BOOLEANreferenceFailed=FALSE;") != 1
        or destroy.count("if(malformed||referenceFailed)") != 1
        or "owner=referenced?" in destroy
    ):
        fail("DestroyContext must distinguish pending-owner reference failure from an empty submission list")

    snapshot = function_body("VioGpuAdapter::AcquireNativeContextSnapshot", VIOGPU_CODE)
    snapshot_compact = canonical_code(snapshot)
    irql_guard = snapshot_compact.find("KeGetCurrentIrql()!=PASSIVE_LEVEL")
    wait = snapshot_compact.find("adapter->WaitNativeContextLifecycle()")
    if irql_guard < 0 or wait < 0 or irql_guard > wait:
        fail("native-context snapshot acquisition must reject non-PASSIVE callers before waiting")

    # A lifecycle-mutex wait timeout means the current holder is slow, not that
    # the GPU is gone.  Failing the native context there increments the context
    # generation, poisons the control queue and sets the boot-lifetime reset
    # latch, which made every later AcquireNativeContextSnapshot refuse with
    # detail 0x200 and killed D3D11 for the rest of the boot.  The bounded wait
    # must retry and then fail only the operation that asked.
    lifecycle_wait = canonical_code(function_body("VioGpuAdapter::WaitNativeContextLifecycle", VIOGPU_CODE))
    if "FailNativeContextAtAnyIrql" in lifecycle_wait:
        fail("the bounded lifecycle wait must not fail the native context on a wait timeout")
    if "KeWaitForSingleObject(&m_NativeContextLifecycleMutex" not in lifecycle_wait:
        fail("the bounded lifecycle wait must be the only place that waits on the lifecycle mutex")
    if lifecycle_wait.count("RecordNativeContextLifecycleTimeout()") != 1 or \
       lifecycle_wait.count("RecordNativeContextLifecycleGaveUp()") != 1:
        fail("the bounded lifecycle wait must count its timeouts and its give-ups")

    generation_current = canonical_code(
        function_body("VioGpuAdapter::IsNativeContextGenerationCurrent", VIOGPU_CODE)
    )
    reset_gate = "!m_pVioGpuDod->IsHardwareResetRequested()"
    if generation_current.count(reset_gate) != 1:
        fail("native-context generation validation must fail closed while hardware reset is requested")
    state_check = "InterlockedCompareExchange(&m_NativeContextState,VioGpuNativeContextOffline,VioGpuNativeContextOffline)"
    if generation_current.find(reset_gate) > generation_current.find(state_check):
        fail("native-context generation validation must check the hardware reset gate before publishing Ready state")

    render_body = function_body("VioGpuWddmRender", WDDM_DDI_CODE)
    render = canonical_code(render_body)
    acquire_rundown = render.find("if(!ExAcquireRundownProtection(&context->Operations))")
    render_context_gate = (
        "context->Signature!=VIOGPU_WDDM_CONTEXT_SIGNATURE||context->Type!=VioGpuWddmContextNative"
    )
    signature_check = render.find(f"if({render_context_gate})")
    acquire = render.find("VioGpuAdapter::AcquireNativeContextSnapshot(NativeRegistration(context),&snapshot)")
    if min(acquire_rundown, signature_check, acquire) < 0 or not acquire_rundown < signature_check < acquire:
        fail("Render must acquire context operations before signature validation and native snapshot use")
    if (
        render.count("ExAcquireRundownProtection(&context->Operations)") != 1
        or render.count("VioGpuAdapter::AcquireNativeContextSnapshot(") != 1
    ):
        fail("Render must acquire exactly one context rundown and one native-context snapshot")
    acquire_failure = [
        canonical_code(body)
        for condition, body, _, _ in if_blocks(render_body)
        if canonical_code(condition) == "!ExAcquireRundownProtection(&context->Operations)"
    ]
    signature_failure = [
        canonical_code(body)
        for condition, body, _, _ in if_blocks(render_body)
        if canonical_code(condition) == render_context_gate
    ]
    if acquire_failure != ["returnSTATUS_DEVICE_NOT_READY;"] or signature_failure != [
        "ExReleaseRundownProtection(&context->Operations);returnSTATUS_INVALID_HANDLE;"
    ]:
        fail("Render must fail closed on rundown acquisition and release it after a bad signature")
    if render.count("VioGpuAdapter::ReleaseNativeContextSnapshot(&snapshot);") != 2:
        fail("Render must release its native-context snapshot through the rundown handoff or fallback cleanup")
    if render.count("ExReleaseRundownProtection(&context->Operations);") != 4:
        fail("Render must release context operations on both acquisition failures and unified cleanup")
    cleanup_start = render.find("NTSTATUSstatus=STATUS_SUCCESS;")
    render_cleanup = (
        "if(allocationSubmissionReferences!=0){"
        "ReleaseRenderAllocationReferences(validatedCommand,render->pAllocationList,render->AllocationListSize,"
        "allocationSubmissionReferences);}"
        "if(contextSubmissionReference){ReleaseContextSubmissionReference(context);}"
        "delete[]patchSnapshot;"
        "delete[]commandSnapshot;"
        "if(snapshotAcquired){VioGpuAdapter::ReleaseNativeContextSnapshot(&snapshot);}"
        "if(hardwareOperation){context->Device->Adapter->ReleaseNativeSubmissionOperation();}"
        "ExReleaseRundownProtection(&context->Operations);returnstatus;"
    )
    if cleanup_start < acquire or render[cleanup_start:].count("return") != 1 or not render.endswith(render_cleanup):
        fail("Render must free both snapshots and release both lifetime guards through one tail path")
    require_order(
        render,
        (
            "BOOLEANhardwareOperation=context->Device->Adapter->AcquireNativeSubmissionOperation();",
            "VioGpuAdapter::ReleaseNativeContextSnapshot(&snapshot);",
            "snapshotAcquired=FALSE;",
            "ProbeForRead(const_cast<PVOID>(render->pCommand),render->CommandLength,1);",
        ),
        "Render must hand lifecycle ownership to hardware rundown before touching pageable UMD input",
    )


def check_wddm_submission_lifetime() -> None:
    resolve_submission_parameters = (
        "PVOID privateDataBase, UINT privateDataSize, UINT submissionStart, UINT submissionEnd, "
        "VioGpuDod *adapter, HANDLE runtimeContext, VIOGPU_WDDM_SUBMISSION **submissionOut"
    )
    allocation_matches = re.findall(
        r"\bstruct\s+VIOGPU_WDDM_ALLOCATION\s*\{(.*?)\}\s*;", WDDM_DDI_HEADER_CODE, re.DOTALL
    )
    context_matches = re.findall(
        r"\bstruct\s+VIOGPU_WDDM_CONTEXT\s*\{(.*?)\}\s*;", WDDM_DDI_HEADER_CODE, re.DOTALL
    )
    submission_matches = re.findall(
        r"\bstruct\s+VIOGPU_WDDM_SUBMISSION\s*\{(.*?)\}\s*;", WDDM_DDI_HEADER_CODE, re.DOTALL
    )
    allocation_header = canonical_code(allocation_matches[0]) if len(allocation_matches) == 1 else ""
    context_header = canonical_code(context_matches[0]) if len(context_matches) == 1 else ""
    submission_header = canonical_code(submission_matches[0]) if len(submission_matches) == 1 else ""
    for field in (
        "KSPIN_LOCKSubmissionLock;",
        "volatileLONGSubmissionReferences;",
        "volatileLONGOpenReferences;",
        "BOOLEANDestroying;",
    ):
        if allocation_header.count(field) != 1:
            fail(f"allocation lifetime must retain exactly one internal ownership field: {field}")
    for field in (
        "KSPIN_LOCKSubmissionLock;",
        "volatileLONGSubmissionReferences;",
        "BOOLEANSubmissionClosing;",
        "KEVENTSubmissionProgressEvent;",
        "LIST_ENTRYPendingSubmissions;",
        "UINTUmdFenceHead;",
        "UINTUmdFenceCount;",
        "VIOGPU_WDDM_CONTEXT_FENCE_ENTRYUmdFences[VioGpuWddmContextFenceTrackerCapacity];",
    ):
        if context_header.count(field) != 1:
            fail(f"context lifetime must retain exactly one internal submission field: {field}")
    for field in (
        "ULONGSignature;",
        "volatileLONGReferenceCount;",
        "volatileLONGCancelRequested;",
        "volatileLONGWorkReferenceHeld;",
        "VIOGPU_WDDM_CONTEXT_SUBMISSION_ENTRYContextEntry;",
        "VIOGPU_NATIVE_PASSIVE_WORKWork;",
        "VIOGPU_WDDM_CONTEXT*Context;",
        "PVOIDDmaBuffer;",
        "PVOIDDmaPrivateData;",
        "UINTContextId;",
        "LONGGeneration;",
        "ULONGLONGResetGeneration;",
        "ULONGLONGFenceId;",
        "PGPU_VBUFFERVirtioBuffer;",
        "VioGpuDod*Adapter;",
        "PVOIDCommandStream;",
        "BOOLEANPatchApplied;",
        "BOOLEANFullyPrepatched;",
        "volatileLONGState;",
        "VIOGPU_WDDM_SUBMISSION_REFERENCE*References;",
    ):
        if submission_header.count(field) != 1:
            fail(f"submission record must retain exactly one nonpaged ownership field: {field}")
    header = canonical_code(WDDM_DDI_HEADER_CODE)
    if header.count("VioGpuWddmSubmissionAllocationLimit=1024,") != 1:
        fail("submission record must use the bounded allocation-reference limit")
    source = canonical_code(WDDM_DDI_SOURCE)
    if source.count(
        "constUINTVIOGPU_WDDM_ALLOCATION_LIST_SIZE=VioGpuWddmSubmissionAllocationLimit;"
    ) != 1:
        fail("the VidSch allocation list must match the bounded submission-reference limit")
    if source.count(
        "constUINTVIOGPU_WDDM_PATCH_LIST_SIZE=VioGpuWddmSubmissionAllocationLimit;"
    ) != 1:
        fail("the VidSch patch list must match the bounded submission-reference limit")
    if WDDM_DDI_SOURCE.count("const ULONG VIOGPU_WDDM_SUBMISSION_SIGNATURE = 'sWGV';") != 1:
        fail("submission record must have one private signature")

    queue_header = canonical_code(QUEUE_HEADER_CODE)
    for field in (
        "void(*cancel_cb)(void*ctx);",
        "void*cancel_ctx;",
        "void(*queue_error_cb)(void*ctx);",
        "void*queue_error_ctx;",
        "volatileLONGterminal_callback_state;",
        "KEVENTterminal_callback_event;",
        "LIST_ENTRYnative_submit_link;",
    ):
        if queue_header.count(field) != 1:
            fail(f"native queue buffer must retain one reset/backlog ownership field: {field}")

    create_allocation = canonical_code(function_body("VioGpuWddmCreateAllocation", WDDM_DDI_CODE))
    require_order(
        create_allocation,
        (
            "KeInitializeMutex(&allocation->LifecycleMutex,0);",
            "KeInitializeSpinLock(&allocation->SubmissionLock);",
            "allocation->SubmissionReferences=0;",
            "allocation->OpenReferences=0;",
            "allocation->Destroying=FALSE;",
        ),
        "CreateAllocation must initialize internal ownership before publishing the allocation",
    )
    wddm_ddi = canonical_code(WDDM_DDI_CODE)
    if wddm_ddi.count("allocation->Destroying=FALSE;") != 1 or "CancelAllocationDestroy(" in wddm_ddi:
        fail("allocation destruction must never reopen a published allocation")
    create_context = canonical_code(function_body("VioGpuWddmCreateContext", WDDM_DDI_CODE))
    require_order(
        create_context,
        (
            "ExInitializeRundownProtection(&context->Operations);",
            "KeInitializeSpinLock(&context->SubmissionLock);",
            "context->SubmissionReferences=0;",
            "context->SubmissionClosing=FALSE;",
            "KeInitializeEvent(&context->SubmissionProgressEvent,SynchronizationEvent,FALSE);",
            "InitializeListHead(&context->PendingSubmissions);",
        ),
        "CreateContext must initialize submission ownership before Host context creation",
    )

    acquire_context = canonical_code(function_body("AcquireContextSubmissionReference", WDDM_DDI_CODE))
    if acquire_context.count("!context->SubmissionClosing") != 1 or acquire_context.count(
        "++context->SubmissionReferences;"
    ) != 1:
        fail("Render context ownership must reject closing and increment exactly once")
    release_context = canonical_code(function_body("ReleaseContextSubmissionReference", WDDM_DDI_CODE))
    require_order(
        release_context,
        (
            "KeAcquireSpinLock(&context->SubmissionLock,&oldIrql);",
            "BOOLEANreleased=context->SubmissionReferences!=0;",
            "--context->SubmissionReferences;",
            "if(context->SubmissionClosing){",
            "KeSetEvent(&context->SubmissionProgressEvent,IO_NO_INCREMENT,FALSE);",
            "KeReleaseSpinLock(&context->SubmissionLock,oldIrql);",
        ),
        "terminal submission release must publish teardown progress before exposing its final reference drop",
    )
    if release_context.count(
        "if(context->SubmissionClosing){KeSetEvent(&context->SubmissionProgressEvent,IO_NO_INCREMENT,FALSE);}"
    ) != 1:
        fail("terminal submission release must signal exactly one context progress event")
    release_unlock_fragment = "KeReleaseSpinLock(&context->SubmissionLock,oldIrql);"
    release_unlock = release_context.find(release_unlock_fragment)
    if release_unlock < 0 or "context->" in release_context[release_unlock + len(release_unlock_fragment):]:
        fail("terminal submission release must not touch context storage after dropping its final reference lock")
    begin_context = canonical_code(function_body("BeginContextSubmissionRundown", WDDM_DDI_CODE))
    require_order(
        begin_context,
        (
            "context->SubmissionClosing=TRUE;",
            "KeClearEvent(&context->SubmissionProgressEvent);",
            "KeReleaseSpinLock(&context->SubmissionLock,oldIrql);",
        ),
        "context rundown must close publication and clear stale progress under the submission lock",
    )
    if begin_context.count("context->SubmissionClosing=TRUE;") != 1 or \
       begin_context.count("KeClearEvent(&context->SubmissionProgressEvent);") != 1 or \
       "context->SubmissionReferences" in begin_context or \
       "STATUS_GRAPHICS_ALLOCATION_BUSY" in begin_context:
        fail("context destruction must close publication before the DestroyContext owner drains live submissions")
    context_header = canonical_code(WDDM_DDI_HEADER_CODE)
    for field in ("volatileLONGSubmittedUmdFence;", "volatileLONGCompletedUmdFence;"):
        if context_header.count(field) != 1:
            fail(f"each Native Context must retain one UMD fence endpoint: {field}")
    record_context_fence = canonical_code(function_body("RecordContextUmdFence", WDDM_DDI_CODE))
    for fragment in (
        "fenceId==0",
        "KeAcquireSpinLock(&context->SubmissionLock,&oldIrql);",
        "!context->SubmissionClosing",
        "static_cast<LONG>(fenceId-submitted)>0",
        "InterlockedExchange(&context->SubmittedUmdFence,static_cast<LONG>(fenceId));",
    ):
        if fragment not in record_context_fence:
            fail(f"UMD submit fence recording must be context-scoped and monotonic: {fragment}")
    retire_context_fence = canonical_code(
        function_body_with_parameters(
            "RetireContextUmdFence",
            "VIOGPU_WDDM_CONTEXT *context, UINT fenceId, UINT *newlyCompleted",
            WDDM_DDI_CODE,
        )
    )
    require_order(
        retire_context_fence,
        (
            "KeAcquireSpinLock(&context->SubmissionLock,&oldIrql);",
            "context->UmdFenceCount!=0",
            "context->UmdFences[index].State==VioGpuWddmContextFencePending",
            "match->State=VioGpuWddmContextFenceRetired;",
            "context->UmdFences[context->UmdFenceHead].State==VioGpuWddmContextFenceRetired",
            "--context->UmdFenceCount;",
            "*newlyCompleted=completed;",
            "KeReleaseSpinLock(&context->SubmissionLock,oldIrql);",
        ),
        "UMD completion must retire only tracked context fences and report a contiguous prefix",
    )
    # Retirement must not publish the UMD-visible endpoint.  Publishing before
    # DXGK_INTERRUPT_DMA_COMPLETED lets a user-mode driver observe completion
    # while VidMm still holds the allocation, and the destroy that follows is
    # answered STATUS_GRAPHICS_ALLOCATION_BUSY - the 0x10E signature on the test
    # guest.
    if "InterlockedExchange(&context->CompletedUmdFence" in retire_context_fence:
        fail("UMD fence retirement must not publish CompletedUmdFence; publication belongs after the VidSch notification")
    publish_context_fence = canonical_code(function_body("PublishContextCompletedUmdFence", WDDM_DDI_CODE))
    require_order(
        publish_context_fence,
        (
            "KeAcquireSpinLock(&context->SubmissionLock,&oldIrql);",
            "context->Signature==VIOGPU_WDDM_CONTEXT_SIGNATURE",
            "static_cast<INT32>(completed-current)>0",
            "InterlockedExchange(&context->CompletedUmdFence,static_cast<LONG>(completed));",
            "KeReleaseSpinLock(&context->SubmissionLock,oldIrql);",
        ),
        "the UMD-visible completion endpoint must advance monotonically under the context lock",
    )
    query_context_fence = canonical_code(function_body("QueryContextCompletedUmdFence", WDDM_DDI_CODE))
    if "context->Signature==VIOGPU_WDDM_CONTEXT_SIGNATURE" not in query_context_fence or "context->CompletedUmdFence" not in query_context_fence:
        fail("completed-fence query must read the context-owned endpoint under its lock")
    invalidate_context_fence = canonical_code(function_body("InvalidateContextUmdFenceTracker", WDDM_DDI_CODE))
    require_order(
        invalidate_context_fence,
        (
            "context->UmdFenceHead=0;",
            "context->UmdFenceCount=0;",
            "RtlZeroMemory(context->UmdFences,sizeof(context->UmdFences));",
            "InterlockedExchange(&context->SubmittedUmdFence,static_cast<LONG>(completed));",
        ),
        "a failed native enqueue must invalidate unaccepted context UMD fences without publishing completion",
    )
    acquire_allocation = canonical_code(
        function_body_with_parameters(
            "AcquireAllocationSubmissionReference",
            "VIOGPU_WDDM_ALLOCATION *allocation, VioGpuDod *adapter",
            WDDM_DDI_CODE,
        )
    )
    for fragment in (
        "allocation->Adapter==adapter",
        "!allocation->Destroying",
        "++allocation->SubmissionReferences;",
    ):
        if acquire_allocation.count(fragment) != 1:
            fail(f"allocation submission acquisition must retain its destroy gate: {fragment}")
    acquire_destroy_lifecycle = canonical_code(
        function_body("AcquireAllocationLifecycleForDestroy", WDDM_DDI_CODE)
    )
    require_order(
        acquire_destroy_lifecycle,
        (
            "allocation==NULL||KeGetCurrentIrql()!=PASSIVE_LEVEL",
            "timeout.QuadPart=-10LL*10*1000*1000;",
            "returnKeWaitForSingleObject(&allocation->LifecycleMutex,Executive,KernelMode,FALSE,&timeout);",
        ),
        "destroy retry must acquire the allocation lifecycle mutex at PASSIVE_LEVEL",
    )
    if "allocation->Destroying" in acquire_destroy_lifecycle or "KeReleaseMutex(" in acquire_destroy_lifecycle:
        fail("destroy retry must preserve the close gate and retain the lifecycle mutex")
    acquire_lifecycle = canonical_code(function_body("AcquireAllocationLifecycle", WDDM_DDI_CODE))
    require_order(
        acquire_lifecycle,
        (
            "status=AcquireAllocationLifecycleForDestroy(allocation);",
            "if(status!=STATUS_SUCCESS)",
            "KeAcquireSpinLock(&allocation->SubmissionLock,&oldIrql);",
            "destroying=allocation->Destroying;",
            "KeReleaseSpinLock(&allocation->SubmissionLock,oldIrql);",
            "if(destroying)",
            "KeReleaseMutex(&allocation->LifecycleMutex,FALSE);",
            "returnSTATUS_GRAPHICS_ALLOCATION_BUSY;",
        ),
        "ordinary allocation lifecycle acquisition must reject the closed destroy state",
    )
    begin_allocation = canonical_code(function_body("BeginAllocationDestroy", WDDM_DDI_CODE))
    require_order(
        begin_allocation,
        ("allocation->Destroying=TRUE;", "allocation->SubmissionReferences!=0||allocation->OpenReferences!=0"),
        "allocation destruction must close new references before reporting busy",
    )
    validate_destroy_state = canonical_code(
        function_body("ValidateNativeAllocationDestroyState", WDDM_DDI_CODE)
    )
    require_order(
        validate_destroy_state,
        (
            "if(!IsNativeAllocation(allocation))",
            "allocation->NativeContext!=NULL&&allocation->ContextRange!=NULL",
            "ValidateNativeAllocationRange(allocation)",
            "allocation->Destroying&&allocation->NativeContext==NULL&&allocation->ContextRange==NULL&&allocation->HostState==VioGpuWddmAllocationHostNone",
        ),
        "destroy retry must accept only a live range or a closed fully detached Native allocation",
    )
    detach_native = canonical_code(function_body("DetachAllocationNativeContext", WDDM_DDI_CODE))
    require_order(
        detach_native,
        (
            "registration=allocation->NativeContext;",
            "range=allocation->ContextRange;",
            "if(registration==NULL||range==NULL)",
            "registration==NULL&&range==NULL?STATUS_SUCCESS:STATUS_DEVICE_NOT_READY",
            "KeAcquireSpinLock(&registration->BindingLock,&oldIrql);",
            "range->Registration==registration&&range->Linked&&registration->AllocationReferences!=0",
            "RemoveEntryList(&range->Link);",
            "allocation->ContextRange=NULL;",
            "--registration->AllocationReferences;",
            "allocation->NativeContext=NULL;",
            "KeReleaseSpinLock(&registration->BindingLock,oldIrql);",
            "deleterange;",
        ),
        "Native allocation detach must atomically release its range and context reference",
    )
    require_order(
        detach_native,
        (
            "registration->AllocationClosing&&registration->AllocationReferences==1",
            "onlyRange=registration->AllocationRanges.Flink==&range->Link&&registration->AllocationRanges.Blink==&range->Link;",
            "CONTAINING_RECORD(registration,VIOGPU_WDDM_CONTEXT,NativeContext)",
            "allocation->DeferredContext=deferredContext;",
            "KeReleaseSpinLock(&registration->BindingLock,oldIrql);",
            "deleterange;",
        ),
        "the last closing allocation must transfer a retry anchor before finalizing its Native Context",
    )
    delete_range = detach_native.find("deleterange;")
    last_finalize = detach_native.find("status=FinalizeDeferredNativeContextDestroy(allocation);", delete_range)
    last_finalize_failure = detach_native.find("if(status!=STATUS_SUCCESS)", last_finalize)
    if min(delete_range, last_finalize, last_finalize_failure) < 0 or not (
        delete_range < last_finalize < last_finalize_failure
    ):
        fail("the final range detach must prove deferred Host teardown before returning success")
    null_detach = detach_native.find("if(registration==NULL||range==NULL)")
    retry_finalize = detach_native.find("status=FinalizeDeferredNativeContextDestroy(allocation);", null_detach)
    first_binding_lock = detach_native.find("KeAcquireSpinLock(&registration->BindingLock,&oldIrql);", retry_finalize)
    if min(null_detach, retry_finalize, first_binding_lock) < 0 or not null_detach < retry_finalize < first_binding_lock:
        fail("a detached allocation retry must finish its retained deferred context before returning success")

    open_allocation = canonical_code(function_body("VioGpuWddmOpenAllocation", WDDM_DDI_CODE))
    require_order(
        open_allocation,
        (
            "status=AcquireAllocationLifecycle(allocation);",
            "status=ReferenceAllocationOpen(allocation,device->Adapter);",
            "KeReleaseMutex(&allocation->LifecycleMutex,FALSE);",
            "openInfo->hDeviceSpecificAllocation=deviceAllocation;",
        ),
        "OpenAllocation must acquire a serialized strong reference before publishing its wrapper",
    )
    close_allocation = canonical_code(function_body("VioGpuWddmCloseAllocation", WDDM_DDI_CODE))
    require_order(
        close_allocation,
        ("ReleaseAllocationOpen(deviceAllocation->Allocation);", "DereferenceDevice(deviceAllocation->Device);"),
        "CloseAllocation must release allocation ownership before device ownership",
    )
    destroy_allocation = canonical_code(function_body("VioGpuWddmDestroyAllocation", WDDM_DDI_CODE))
    if (
        wddm_ddi.count("AcquireAllocationLifecycleForDestroy(") != 3
        or acquire_lifecycle.count("AcquireAllocationLifecycleForDestroy(allocation)") != 1
        or destroy_allocation.count("AcquireAllocationLifecycleForDestroy(allocation)") != 1
    ):
        fail("the raw destroy-retry lifecycle acquisition must only serve the gated wrapper and DestroyAllocation")
    require_order(
        destroy_allocation,
        (
            "status=AcquireAllocationLifecycleForDestroy(allocation);",
            "if(status==STATUS_SUCCESS)",
            "ValidateNativeAllocationDestroyState(allocation)",
            "snapshotAcquired=AcquireAllocationNativeContextSnapshot(allocation,&snapshot);",
            "status=BeginAllocationDestroy(allocation);",
            "status=ReleaseAllocationHostOwnership(allocation,",
            "if(status!=STATUS_SUCCESS)",
            "status=DetachAllocationNativeContext(allocation);",
            "InterlockedDecrement(&allocation->Resource->AllocationCount);",
            "deleteallocation;",
        ),
        "DestroyAllocation must complete all fallible detaches before deleting any allocation",
    )
    detach_call = destroy_allocation.find("status=DetachAllocationNativeContext(allocation);")
    detach_failure = destroy_allocation.find("if(status!=STATUS_SUCCESS)", detach_call)
    delete_allocation = destroy_allocation.find("deleteallocation;", detach_failure)
    if min(detach_call, detach_failure, delete_allocation) < 0 or not detach_call < detach_failure < delete_allocation:
        fail("DestroyAllocation must retain the whole allocation list after any detach failure")
    if "NT_SUCCESS(status)" in destroy_allocation:
        fail("DestroyAllocation must not treat positive wait statuses as successful mutex acquisition")
    destroy_context = canonical_code(function_body("VioGpuWddmDestroyContext", WDDM_DDI_CODE))
    require_order(
        destroy_context,
        (
            "BeginContextSubmissionRundown(context);",
            "if(!context->OperationsRundownCompleted)",
            "for(PLIST_ENTRYlink=context->PendingSubmissions.Flink;",
        ),
        "DestroyContext must close submissions and drain callback operations before retiring pending owners",
    )

    publish = canonical_code(function_body("PublishPreparedSubmission", WDDM_DDI_CODE))
    require_order(
        publish,
        (
            "RtlZeroMemory(submission,sizeof(*submission));",
            "submission->Signature=VIOGPU_WDDM_SUBMISSION_SIGNATURE;",
            "submission->ReferenceCount=1;",
            "submission->State=VioGpuWddmSubmissionPrepared;",
            "submission->WorkReferenceHeld=0;",
            "InitializeListHead(&submission->ContextEntry.Link);",
            "submission->ContextEntry.Kind=VioGpuWddmContextSubmissionRender;",
            "submission->FullyPrepatched=fullyPrepatched;",
            "submission->References=new(NonPagedPoolNx)VIOGPU_WDDM_SUBMISSION_REFERENCE[allocationCount];",
            "for(UINTindex=0;index<allocationCount;++index)",
            "KeAcquireSpinLock(&context->SubmissionLock,&oldIrql);",
            "privateData->Submission=submission;",
            "virtioBuffer->complete_cb=NativeSubmissionComplete;",
            "virtioBuffer->cancel_cb=NativeSubmissionCancelled;",
            "virtioBuffer->queue_error_cb=NativeSubmissionQueueFailed;",
            "virtioBuffer->auto_release=FALSE;",
            "VioGpuArmVbufferTerminalCallbacks(virtioBuffer)",
            "InsertTailList(&context->PendingSubmissions,&submission->ContextEntry.Link);",
        ),
        "prepared submission must publish private-data identity and all callbacks under the context lock",
    )
    publish_body = function_body("PublishPreparedSubmission", WDDM_DDI_CODE)
    free_submission_storage = canonical_code(function_body("FreeRenderSubmissionStorage", WDDM_DDI_CODE))
    require_order(
        free_submission_storage,
        (
            "delete[]submission->References;",
            "submission->References=NULL;",
        ),
        "Render submission variable storage must have one idempotent cleanup helper",
    )
    if publish.count("FreeRenderSubmissionStorage(submission);") != 5:
        fail("prepared submission publication must release variable storage on every post-allocation failure")
    resolve_submission = canonical_code(
        function_body_with_parameters(
            "ResolveSubmissionPrivateData", resolve_submission_parameters, WDDM_DDI_CODE
        )
    )
    for fragment in ("submission->References==NULL",):
        if fragment not in resolve_submission:
            fail(f"submission resolution must validate variable reference storage: {fragment}")
    arm_blocks = []
    for condition, body, _, block_end in if_blocks(publish_body):
        if canonical_code(condition) != "VioGpuArmVbufferTerminalCallbacks(virtioBuffer)":
            continue
        else_body = else_block_after(publish_body, block_end)
        if else_body is not None:
            arm_blocks.append((canonical_code(body), canonical_code(else_body)))
    if arm_blocks != [
        (
            "InsertTailList(&context->PendingSubmissions,&submission->ContextEntry.Link);",
            "VioGpuDetachVbufferTerminalCallbacks(virtioBuffer);privateData->Submission=NULL;valid=FALSE;",
        )
    ]:
        fail("prepared Render publication must link only an armed terminal owner and clear identity on arm failure")
    for fragment in (
        "header->CommandStreamSize<sizeof(MSM_CCMD_GEM_SUBMIT_REQ)",
        "submission->UmdFenceId=submitRequest->fence;",
        "submission->UmdFenceId==0",
    ):
        if fragment not in publish:
            fail(f"prepared Native submission must retain its validated UMD fence token: {fragment}")
    quarantine = canonical_code(
        function_body_with_parameters(
            "QuarantineSubmission",
            "VIOGPU_WDDM_SUBMISSION *submission, LONG expectedState, BOOLEAN releaseBuffer, "
            "BOOLEAN terminalCallbackOwned = FALSE",
            WDDM_DDI_CODE,
        )
    )
    require_order(
        quarantine,
        (
            "InterlockedCompareExchange(&submission->State,expectedState,expectedState)",
            "BOOLEANterminalOwned=virtioBuffer==NULL||terminalCallbackOwned;",
            "if(linked&&!terminalOwned)",
            "VioGpuClaimVbufferTerminalCallbacks(virtioBuffer)",
            "==VioGpuVbufferTerminalClaimWon",
            "if(linked&&terminalOwned)",
            "RemoveEntryList(&submission->ContextEntry.Link);",
            "InterlockedExchange(&submission->State,VioGpuWddmSubmissionQuarantined);",
            "VioGpuDetachVbufferTerminalCallbacks(virtioBuffer);",
            "elseif(linked)",
            "linked=FALSE;",
            "if(!linked)",
            "privateData->Submission=NULL;",
            "adapter->ReleaseNativeSubmitBuffer(virtioBuffer);",
            "VioGpuCompleteVbufferTerminalCallbacks(virtioBuffer);",
            "DereferenceRenderSubmission(submission);",
        ),
        "submission quarantine must unpublish one terminal owner before dropping its registry reference",
    )
    not_linked = quarantine.find("if(!linked)")
    not_linked_return = quarantine.find("returnFALSE;", not_linked)
    private_unpublish = quarantine.find("privateData->Submission=NULL;", not_linked_return)
    if min(not_linked, not_linked_return, private_unpublish) < 0 or not (
        not_linked < not_linked_return < private_unpublish
    ):
        fail("submission quarantine must reject an owner it could not unlink before clearing private identity")
    for forbidden in (
        "ReleaseAllocationSubmissionReference(",
        "ReleaseContextSubmissionReference(",
        "submission->Context=NULL;",
        "submission->Signature=0;",
        "deletesubmission;",
    ):
        if forbidden in quarantine:
            fail(f"submission quarantine must leave dependencies alive for temporary references: {forbidden}")
    terminal_quarantine = canonical_code(
        function_body_with_parameters(
            "QuarantineTerminalSubmission",
            "VIOGPU_WDDM_SUBMISSION *submission, BOOLEAN releaseBuffer",
            WDDM_DDI_CODE,
        )
    )
    for fragment in (
        "state>=VioGpuWddmSubmissionPrepared",
        "state<=VioGpuWddmSubmissionHostIssued",
        "QuarantineSubmission(submission,state,releaseBuffer,TRUE)",
    ):
        if fragment not in terminal_quarantine:
            fail(f"terminal Render callbacks must claim only the published state range: {fragment}")
    render_submission_parameter = "_Inout_ VIOGPU_WDDM_SUBMISSION *submission"
    dereference_render = canonical_code(
        function_body_with_parameters("DereferenceRenderSubmission", render_submission_parameter, WDDM_DDI_CODE)
    )
    require_order(
        dereference_render,
        (
            "LONGreferences=InterlockedDecrement(&submission->ReferenceCount);",
            "references==0",
            "VioGpuWddmSubmissionQuarantined",
            "ReleaseAllocationSubmissionReference(submission->References[index].Allocation);",
            "FreeRenderSubmissionStorage(submission);",
            "ReleaseContextSubmissionReference(context);",
            "submission->Context=NULL;",
            "submission->Signature=0;",
            "deletesubmission;",
        ),
        "final Render dereference must retain Context and allocations until every temporary owner exits",
    )
    reference_render = canonical_code(
        function_body_with_parameters("ReferenceRenderSubmission", render_submission_parameter, WDDM_DDI_CODE)
    )
    require_order(
        reference_render,
        (
            "LONGreferences=InterlockedCompareExchange(&submission->ReferenceCount,0,0);",
            "while(references>0&&references<MAXLONG)",
            "InterlockedCompareExchange(&submission->ReferenceCount,references+1,references);",
            "if(observed==references)",
            "returnTRUE;",
        ),
        "temporary Render owners must increment only a live bounded reference count",
    )
    acquire_render_work = canonical_code(
        function_body_with_parameters("AcquireRenderWorkReference", render_submission_parameter, WDDM_DDI_CODE)
    )
    require_order(
        acquire_render_work,
        (
            "if(!ReferenceRenderSubmission(submission))",
            "InterlockedCompareExchange(&submission->WorkReferenceHeld,1,0)==0",
            "DereferenceRenderSubmission(submission);",
        ),
        "Render worker ownership must transfer one reference through the 0-to-1 work flag",
    )
    release_render_work = canonical_code(
        function_body_with_parameters("ReleaseRenderWorkReference", render_submission_parameter, WDDM_DDI_CODE)
    )
    if (
        "InterlockedCompareExchange(&submission->WorkReferenceHeld,0,1)==1" not in release_render_work
        or release_render_work.count("DereferenceRenderSubmission(submission);") != 1
    ):
        fail("Render worker release must drop exactly the reference whose work flag changes from 1 to 0")
    resolve_render = canonical_code(
        function_body_with_parameters(
            "ResolveSubmissionPrivateData",
            resolve_submission_parameters,
            WDDM_DDI_CODE,
        )
    )
    require_order(
        resolve_render,
        (
            "KeAcquireSpinLock(&context->SubmissionLock,&oldIrql);",
            "entry->Kind==VioGpuWddmContextSubmissionRender",
            "entry->Owner==privateData->Submission",
            "ReferenceRenderSubmission(candidate)",
            "KeReleaseSpinLock(&context->SubmissionLock,oldIrql);",
            "if(submission==NULL)",
            "DereferenceRenderSubmission(submission);",
            "*submissionOut=submission;",
        ),
        "Render private-data resolution must acquire its temporary owner while the context registry is locked",
    )

    validate_packet = canonical_code(function_body("ValidateNativeSubmitPacket", WDDM_DDI_CODE))
    for fragment in (
        "request->hdr.cmd!=MSM_CCMD_GEM_SUBMIT",
        "request->hdr.len!=header->CommandStreamSize",
        "request->queue_id!=nativeContext->SubmitQueueId",
        "request->nr_bos!=header->AllocationReferenceCount",
        "expectedSize!=header->CommandStreamSize",
        "bos[index].Handle!=0",
        "bos[index].Presumed!=0",
        "previousOpen->Allocation==allocation",
        "command->SubmitIndex>=request->nr_bos",
        "command->RelocationCount!=0",
        "command->Iova!=0",
        "command->Size>allocation->PrivateData.Size-command->SubmitOffset",
    ):
        if fragment not in validate_packet:
            fail(f"Render must validate the exact bounded MSM GEM_SUBMIT packet: {fragment}")
    if "bos[index].Handle!=allocation->ResourceId" in validate_packet:
        fail("Render must not require the UMD to know a KMD-owned native resource ID")

    render_prepatch = canonical_code(function_body("ApplyRenderPrepatches", WDDM_DDI_CODE))
    for fragment in (
        "*fullyPrepatched=TRUE;",
        "allocationEntry->SegmentId==0",
        "*fullyPrepatched=FALSE;",
        "allocation->NativeContext==nativeContext->Registration",
        "allocation->ContextResetGeneration==nativeContext->ResetGeneration",
        "allocation->ResourceId!=MAXUINT",
        "allocation->BlobId==allocation->ResourceId",
        "allocationEntry->SegmentId==VIOGPU_WDDM_SEGMENT_ID",
        "allocationEntry->PhysicalAddress.QuadPart>=0",
        "allocation->PrivateData.RequestedIova<=MAXULONGLONG-reference->AllocationOffset",
        "(reference->PatchOffset&(sizeof(ULONG)-1))!=0",
        "RtlCopyMemory(&bos[index].Handle,&resourceId,sizeof(resourceId));",
        "RtlCopyMemory(commandStream+reference->PatchOffset,&iova,sizeof(iova));",
    ):
        if fragment not in render_prepatch:
            fail(f"Render prepatch must retain stable identity and bounded address translation: {fragment}")

    render_bindings = canonical_code(function_body("ValidateNativeRenderBindings", WDDM_DDI_CODE))
    for fragment in (
        "allocation->NativeContext==NativeRegistration(submission->Context)",
        "allocation->ContextResetGeneration==submission->ResetGeneration",
        "allocation->PrivateData.ExpectedResetGeneration==submission->ResetGeneration",
        "allocation->HostState==VioGpuWddmAllocationHostLive",
        "allocation->PlacementValid",
        "allocation->ApertureMdl!=NULL",
        "allocation->ApertureAddress!=NULL",
        "allocation->BoundContextId==submission->ContextId",
        "allocation->BoundGeneration==submission->Generation",
        "allocation->BoundResetGeneration==submission->ResetGeneration",
        "bos[index].Handle==allocation->ResourceId",
        "allocation->BlobId==allocation->ResourceId",
        "patchedIova==allocation->PrivateData.RequestedIova+reference->AllocationOffset",
    ):
        if fragment not in render_bindings:
            fail(f"Final Render dispatch must validate every live binding and translated address: {fragment}")

    acquire_render = canonical_code(function_body("AcquireRenderAllocationReferences", WDDM_DDI_CODE))
    require_order(
        acquire_render,
        (
            "status=AcquireAllocationLifecycle(allocation);",
            "status=AcquireAllocationSubmissionReference(allocation,device->Adapter);",
            "KeReleaseMutex(&allocation->LifecycleMutex,FALSE);",
        ),
        "Render allocation references must serialize against allocation destruction",
    )
    render = canonical_code(function_body("VioGpuWddmRender", WDDM_DDI_CODE))
    require_order(
        render,
        (
            "ValidateNativeSubmitPacket(command,context->Device,render->pAllocationList,render->AllocationListSize,&nativeContext)",
            "!nativeContext.Adapter->IsNativeContextGenerationCurrent(nativeContext.Generation,nativeContext.ResetGeneration)",
            "status=AcquireContextSubmissionReference(context);",
            "status=AcquireRenderAllocationReferences(validatedCommand,",
            "status=ApplyRenderPrepatches(reinterpret_cast<VIOGPU_WDDM_RENDER_COMMAND*>(commandSnapshot),",
            "PrepareNativeSubmit(nativeContext.ContextId,commandStream,validatedCommand->CommandStreamSize)",
            "submission=new(NonPagedPoolNx)VIOGPU_WDDM_SUBMISSION;",
            "RtlCopyMemory(dmaBuffer,commandSnapshot,render->CommandLength);",
            "status=PublishPreparedSubmission(submission,",
            "submissionPublished=TRUE;",
            "submission=NULL;virtioBuffer=NULL;allocationSubmissionReferences=0;contextSubmissionReference=FALSE;",
        ),
        "Render must validate, retain, prepare and publish one asynchronously owned submission",
    )
    for cleanup in (
        "ReleasePreparedSubmission(submission);",
        "ReleaseNativeSubmitBuffer(virtioBuffer);",
        "ReleaseRenderAllocationReferences(validatedCommand,",
        "ReleaseContextSubmissionReference(context);",
        "ReleaseNativeContextSnapshot(&snapshot);",
        "ReleaseNativeSubmissionOperation();",
    ):
        if cleanup not in render:
            fail(f"Render unified cleanup must release every untransferred owner: {cleanup}")

    release_buffer = canonical_code(function_body("VioGpuDod::ReleaseNativeSubmitBuffer", VIOGPU_CODE))
    require_order(
        release_buffer,
        (
            "if(buffer==NULL)",
            "if(!ExAcquireRundownProtection(&m_HardwareOperations))",
            "VioGpuCompleteVbufferTerminalCallbacks(buffer);",
            "VioGpuAdapter*adapter=m_pHWDevice;",
            "BOOLEANreleased=adapter!=NULL;",
            "adapter->ReleaseNativeSubmitBuffer(buffer);",
            "ExReleaseRundownProtection(&m_HardwareOperations);",
            "if(!released)",
            "returnreleased;",
        ),
        "buffer release must complete a claimed terminal owner when adapter rundown or ownership is unavailable",
    )
    if release_buffer.count("VioGpuCompleteVbufferTerminalCallbacks(buffer);") != 2:
        fail("buffer release must complete terminal ownership on both rundown and missing-adapter failures")
    rundown_failure = release_buffer.find("if(!ExAcquireRundownProtection(&m_HardwareOperations))")
    rundown_completion = release_buffer.find("VioGpuCompleteVbufferTerminalCallbacks(buffer);", rundown_failure)
    adapter_load = release_buffer.find("VioGpuAdapter*adapter=m_pHWDevice;", rundown_completion)
    missing_adapter = release_buffer.find("if(!released)", adapter_load)
    missing_completion = release_buffer.find("VioGpuCompleteVbufferTerminalCallbacks(buffer);", missing_adapter)
    final_return = release_buffer.find("returnreleased;", missing_completion)
    if min(rundown_failure, rundown_completion, adapter_load, missing_adapter, missing_completion, final_return) < 0 or not (
        rundown_failure < rundown_completion < adapter_load < missing_adapter < missing_completion < final_return
    ):
        fail("buffer release must complete each failed terminal owner before returning")

    patch = canonical_code(function_body("VioGpuWddmPatch", WDDM_DDI_CODE))
    patch_offset_helper = canonical_code(
        function_body_with_parameters(
            "IsPatchOffsetForSubmission",
            "_In_ UINT patchOffset, _In_ UINT expectedRelativeOffset, _In_ UINT submissionStartOffset",
            WDDM_DDI_CODE,
        )
    )
    for fragment in (
        "patchOffset==expectedRelativeOffset",
        "submissionStartOffset<=MAXUINT-expectedRelativeOffset",
        "patchOffset==submissionStartOffset+expectedRelativeOffset",
    ):
        if patch_offset_helper.count(fragment) != 1:
            fail(f"PatchOffset validation must accept one bounded relative or full-DMA representation: {fragment}")
    for fragment in (
        "IsPatchOffsetForSubmission(sourcePatch->PatchOffset,FIELD_OFFSET(VIOGPU_WDDM_PRESENT_DMA_PACKET,SourcePlacementOffset),patchArguments->DmaBufferSubmissionStartOffset)",
        "IsPatchOffsetForSubmission(destinationPatch->PatchOffset,FIELD_OFFSET(VIOGPU_WDDM_PRESENT_DMA_PACKET,DestinationPlacementOffset),patchArguments->DmaBufferSubmissionStartOffset)",
    ):
        if patch.count(fragment) != 1:
            fail(f"Present Patch must use the bounded PatchOffset representation helper: {fragment}")
    for fragment in (
        "allocation->HostState==VioGpuWddmAllocationHostLive",
        "allocation->PlacementValid",
        "allocation->ApertureMdl!=NULL",
        "allocation->ApertureAddress!=NULL",
        "allocation->ResourceId>=VIOGPU_NATIVE_RESOURCE_ID_START",
        "allocation->ResourceId!=MAXUINT",
        "allocation->BlobId==allocation->ResourceId",
        "allocation->BoundContextId==submission->ContextId",
        "allocation->BoundGeneration==submission->Generation",
        "allocation->BoundResetGeneration==submission->ResetGeneration",
        "allocationEntry->SegmentId==VIOGPU_WDDM_SEGMENT_ID",
        "static_cast<ULONGLONG>(allocationEntry->PhysicalAddress.QuadPart)==allocation->PlacementOffset",
    ):
        if patch.count(fragment) != 1:
            fail(f"Patch must retain the post-paging residency and placement gate: {fragment}")
    paging_patch_blocks = [
        canonical_code(body)
        for condition, body, _, _ in if_blocks(function_body("VioGpuWddmPatch", WDDM_DDI_CODE))
        if canonical_code(condition) == "patchArguments->Flags.Value==1"
    ]
    if len(paging_patch_blocks) != 1:
        fail("Patch must expose one exact paging no-op branch")
    paging_patch = paging_patch_blocks[0]
    for fragment in (
        "ReferencePagingContext(adapter,patchArguments->hContext,&pagingContext)",
        "contextValid",
        "patchArguments->DmaBufferSubmissionStartOffset==patchArguments->DmaBufferSubmissionEndOffset",
        "patchArguments->DmaBufferPrivateDataSubmissionStartOffset==patchArguments->DmaBufferPrivateDataSubmissionEndOffset",
        "emptySubmission=emptyDmaRange&&emptyPrivateRange",
        "patchArguments->pAllocationList==NULL",
        "patchArguments->AllocationListSize==0",
        "patchArguments->pPatchLocationList==NULL",
        "patchArguments->PatchLocationListSize==0",
        "patchArguments->PatchLocationListSubmissionStart==0",
        "patchArguments->PatchLocationListSubmissionLength==0",
        "emptySubmission||ResolvePagingBatch(",
        "ResolvePagingBatch(",
        "VioGpuWddmPagingTransactionBuilt",
        "if(pagingContext!=NULL)",
        "ExReleaseRundownProtection(&pagingContext->Operations);",
        "if(!exact)",
        "RetirePatchDmaOwner(adapter,patchArguments);",
        "returnSTATUS_SUCCESS;",
    ):
        if fragment not in paging_patch:
            fail(f"paging Patch must validate one exact no-op submission range: {fragment}")
    if "AcquireNativeSubmissionOperation" in paging_patch or "RecordNativeSubmissionFence" in paging_patch or \
       "NotifyNativeSubmission" in paging_patch:
        fail("paging Patch must remain a validation-and-retirement-only no-op")
    require_order(
        paging_patch,
        (
            "contextValid=ReferencePagingContext(adapter,patchArguments->hContext,&pagingContext);",
            "BOOLEANexact=contextValid",
            "emptySubmission||ResolvePagingBatch(",
            "if(pagingContext!=NULL)",
            "ExReleaseRundownProtection(&pagingContext->Operations);",
            "if(!exact)",
            "RetirePatchDmaOwner(adapter,patchArguments);",
        ),
        "paging Patch must pin a supplied context through batch validation and retire invalid KMD ownership afterward",
    )
    require_order(
        patch,
        (
            "ResolveSubmissionPrivateData(",
            "IsPatchOffsetForSubmission(patch->PatchOffset,expectedPatchOffset,patchArguments->DmaBufferSubmissionStartOffset)",
            "allocation->PrivateData.RequestedIova<=MAXULONGLONG-reference->AllocationOffset",
            "reference->PatchedResourceId=allocation->ResourceId;",
            "reference->PatchedIova=allocation->PrivateData.RequestedIova+reference->AllocationOffset;",
            "RtlCopyMemory(&submitBo->Handle,&reference->PatchedResourceId,sizeof(reference->PatchedResourceId));",
            "RtlCopyMemory(patchAddress,&reference->PatchedIova,sizeof(reference->PatchedIova));",
            "adapter->RefreshNativeSubmit(submission->VirtioBuffer,submission->CommandStream,submission->CommandStreamSize)",
            "submission->FenceId=patchArguments->SubmissionFenceId;KeMemoryBarrier();submission->PatchApplied=TRUE;",
        ),
        "Patch must validate placement, write resource IDs and requested IOVAs, refresh payload and publish the WDDM fence",
    )
    if "ReleasePreparedSubmission(submission);" not in patch:
        fail("Patch failure must quarantine the prepared submission")
    if not patch.endswith(
        "DereferenceRenderSubmission(submission);}"
        "adapter->ReleaseNativeSubmissionOperation();returnSTATUS_SUCCESS;"
    ):
        fail("Patch must release its resolver reference after success or quarantine failure")

    submit_body = function_body("VioGpuWddmSubmitCommand", WDDM_DDI_CODE)
    submit = canonical_code(submit_body)
    if "KeGetCurrentIrql()!=DISPATCH_LEVEL" not in submit:
        fail("SubmitCommand must enforce its DISPATCH_LEVEL contract")
    if "submitCommand->SubmissionFenceId>MAXUINT" not in submit:
        fail("SubmitCommand must reject fence values that the bounded tracker cannot represent")
    for forbidden in ("KeWaitForSingleObject", "PAGED_CODE", "new(", "ExAllocatePool"):
        if forbidden in submit_body:
            fail(f"SubmitCommand must not wait or allocate pageable state at DISPATCH_LEVEL: {forbidden}")
    empty_paging_blocks = [
        canonical_code(body)
        for condition, body, _, _ in if_blocks(submit_body)
        if canonical_code(condition) == "emptyPagingSubmission"
    ]
    if len(empty_paging_blocks) != 1:
        fail("SubmitCommand must expose one empty paging completion path")
    empty_paging = empty_paging_blocks[0]
    for fragment in (
        "pagingSubmission=submitCommand!=NULL&&submitCommand->Flags.Paging!=0",
        "submitCommand->Flags.Value==1",
        "submitCommand->DmaBufferSubmissionStartOffset==submitCommand->DmaBufferSubmissionEndOffset",
        "submitCommand->DmaBufferPrivateDataSubmissionStartOffset==submitCommand->DmaBufferPrivateDataSubmissionEndOffset",
        "adapter->QueueNativeSoftwareSubmissionCompletion(submitCommand->SubmissionFenceId,submitCommand->NodeOrdinal,submitCommand->EngineOrdinal)",
        "adapter->RequestHardwareResetAtAnyIrql();",
        "returnSTATUS_SUCCESS;",
    ):
        if fragment not in submit and fragment not in empty_paging:
            fail(f"empty paging SubmitCommand must publish a system-safe tracked completion: {fragment}")
    validation_failure_blocks = [
        canonical_code(body)
        for condition, body, _, _ in if_blocks(submit_body)
        if "adapter == NULL || submitCommand == NULL" in condition
    ]
    if len(validation_failure_blocks) != 1:
        fail("SubmitCommand must expose one top-level argument validation block")
    validation_failure = validation_failure_blocks[0]
    for fragment in (
        "if(adapter!=NULL&&submitCommand!=NULL&&KeGetCurrentIrql()==DISPATCH_LEVEL&&pagingSubmission)",
        "adapter->QueueNativeSoftwareSubmissionCompletion(submitCommand->SubmissionFenceId,submitCommand->NodeOrdinal,submitCommand->EngineOrdinal);",
        "adapter->RequestHardwareResetAtAnyIrql();",
        "returnSTATUS_SUCCESS;",
        "returnSTATUS_INVALID_PARAMETER;",
    ):
        if fragment not in validation_failure:
            fail(f"malformed paging validation must fail closed without failing a system command: {fragment}")
    if "NotifyNativeSubmissionFault(" in empty_paging or "ReleaseNativeSubmissionOperation" in empty_paging:
        fail("empty paging completion must run before the hardware operation gate and never fault the system command")
    empty_branch = submit.find("if(emptyPagingSubmission)")
    operation_gate = submit.find("if(!adapter->AcquireNativeSubmissionOperation())")
    private_dereference = submit.find("VIOGPU_WDDM_KMD_DMA_PRIVATE*privateData=")
    if min(empty_branch, operation_gate, private_dereference) < 0 or not empty_branch < operation_gate < private_dereference:
        fail("empty paging SubmitCommand must complete before both the hardware gate and private-data dereference")
    operation_gate_blocks = [
        canonical_code(body)
        for condition, body, _, _ in if_blocks(submit_body)
        if canonical_code(condition) == "!adapter->AcquireNativeSubmissionOperation()"
    ]
    if len(operation_gate_blocks) != 1:
        fail("SubmitCommand must expose one hardware operation gate")
    operation_failure = operation_gate_blocks[0]
    for fragment in (
        "RetireUnsubmittedDmaOwner(adapter,submitCommand);",
        "if(pagingSubmission)",
        "adapter->QueueNativeSoftwareSubmissionCompletion(submitCommand->SubmissionFenceId,submitCommand->NodeOrdinal,submitCommand->EngineOrdinal)",
        "adapter->RequestHardwareResetAtAnyIrql();",
        "else{adapter->NotifyNativeSubmissionFault(",
        "returnSTATUS_SUCCESS;",
    ):
        if fragment not in operation_failure:
            fail(f"operation-gate failure must separate system and client command recovery: {fragment}")
    require_order(
        submit,
        (
            "status=ResolveSubmissionPrivateData(",
            "submission->PatchApplied",
            "submission->FullyPrepatched",
            "ValidateRenderSubmitDmaRange(submission,",
            "VioGpuWddmSubmissionSubmitClaimed",
            "submission->FenceId=submitCommand->SubmissionFenceId;KeMemoryBarrier();",
            "RecordContextUmdFence(submission->Context,submission->UmdFenceId)",
            "AcquireRenderWorkReference(submission)",
            "VioGpuWddmSubmissionEngineQueued",
            "adapter->QueueNativePassiveWork(&submission->Work,submitCommand->SubmissionFenceId)",
            "InvalidateContextUmdFenceTracker(submission->Context)",
        ),
        "SubmitCommand must require Patch or a full Render prepatch before FIFO publication",
    )
    paging_worker = canonical_code(function_body("NativePagingBatchWorker", WDDM_DDI_CODE))
    for fragment in (
        "privateData->Kind==VioGpuWddmDmaKindPaging",
        "ReferencePagingContext(adapter,submitCommand->hContext,&pagingContext)",
        "submitCommand->Flags.Value==1&&contextValid",
        "ResolvePagingBatch(",
        "packet->ContextId!=0&&!adapter->IsNativeContextGenerationCurrent(packet->ContextGeneration,packet->ResetGeneration)",
        "adapter->QueueNativePassiveWork(&firstPrivate->Work,submitCommand->SubmissionFenceId)",
        "adapter->QueueNativeSoftwareSubmissionCompletion(",
        "adapter->CompleteNativeSystemSubmission(",
        "adapter->RequestHardwareResetAtAnyIrql();",
    ):
        if fragment not in submit and fragment not in paging_worker:
            fail(f"SubmitCommand must retain paging completion and reset semantics: {fragment}")
    if "NotifyNativeSubmissionFault(" in paging_worker:
        fail("paging worker must complete the system fence and request reset without emitting DMA_FAULTED")
    if not submit.endswith("returnSTATUS_SUCCESS;") or "returnSTATUS_NOT_SUPPORTED;" in submit:
        fail("SubmitCommand must convert post-validation scheduler failures into fault notification plus success")
    submit_queue = submit.find("adapter->QueueNativePassiveWork(&submission->Work,submitCommand->SubmissionFenceId)")
    submit_success_release = submit.find("DereferenceRenderSubmission(submission);", submit_queue)
    submit_success_return = submit.find("returnSTATUS_SUCCESS;", submit_success_release)
    submit_failure_work_release = submit.find("ReleaseRenderWorkReference(submission);", submit_success_return)
    submit_failure_release = submit.find("DereferenceRenderSubmission(submission);", submit_failure_work_release)
    if min(
        submit_queue,
        submit_success_release,
        submit_success_return,
        submit_failure_work_release,
        submit_failure_release,
    ) < 0 or not (
        submit_queue
        < submit_success_release
        < submit_success_return
        < submit_failure_work_release
        < submit_failure_release
    ):
        fail("SubmitCommand must release its resolver reference on both FIFO publication and every failure unwind")

    complete = canonical_code(function_body("NativeSubmissionComplete", WDDM_DDI_CODE))
    for fragment in (
        "response->type==VIRTIO_GPU_RESP_OK_NODATA",
        "response->flags==expectedFlags",
        "response->fence_id==buffer->native_submit_host_fence",
        "response->ctx_id==submission->ContextId",
        "response->ring_idx==1",
        "adapter->IsNativeContextGenerationCurrent(submission->Generation,submission->ResetGeneration)",
        "RetireContextUmdFence(context,submission->UmdFenceId,&newlyCompletedUmdFence)",
        "QuarantineTerminalSubmission(submission,TRUE)",
        "adapter->NotifyNativeSubmissionCompletion(fenceId,nodeOrdinal,engineOrdinal,FALSE);",
        "PublishContextCompletedUmdFence(context,newlyCompletedUmdFence);",
        "adapter->CompleteNativePassiveWork(&submission->Work);",
        "ReleaseRenderWorkReference(submission);",
        "adapter->NotifyNativeSubmissionFault(",
    ):
        if fragment not in complete:
            fail(f"native completion must validate Host retirement before VidSch notification: {fragment}")
    if "!ReferenceRenderSubmission(submission)" not in complete or \
       complete.count("DereferenceRenderSubmission(submission);") != 3 or \
       not complete.endswith("DereferenceRenderSubmission(submission);"):
        fail("native completion callback must retain one temporary reference through every terminal path")
    cancelled = canonical_code(function_body("NativeSubmissionCancelled", WDDM_DDI_CODE))
    if "QuarantineTerminalSubmission(submission,FALSE)" not in cancelled or (
        "NotifyNativeSubmissionCompletion" in cancelled
    ):
        fail("reset cancellation must release ownership without fabricating a completed fence")
    if "ReferenceRenderSubmission(submission)" not in cancelled or \
       cancelled.count("DereferenceRenderSubmission(submission);") != 1 or \
       not cancelled.endswith("DereferenceRenderSubmission(submission);"):
        fail("native cancellation callback must retain and release one temporary Render reference")
    queue_failed = canonical_code(function_body("NativeSubmissionQueueFailed", WDDM_DDI_CODE))
    queue_failed_main_start = queue_failed.find("UINTfenceId=static_cast<UINT>(submission->FenceId);")
    if queue_failed_main_start < 0:
        fail("permanent backlog failure must enter its terminal path only after validating the scheduler fence")
    queue_failed_main = queue_failed[queue_failed_main_start:]
    require_order(
        queue_failed_main,
        (
            "InvalidateContextUmdFenceTracker(submission->Context);",
            "QuarantineTerminalSubmission(submission,FALSE)",
            "adapter->NotifyNativeSubmissionFault(",
            "adapter->CompleteNativePassiveWork(&submission->Work);",
            "ReleaseRenderWorkReference(submission);",
        ),
        "permanent backlog enqueue failure must release ownership and fault the scheduler",
    )
    if "!ReferenceRenderSubmission(submission)" not in queue_failed or \
       queue_failed.count("DereferenceRenderSubmission(submission);") != 2 or \
       not queue_failed.endswith("DereferenceRenderSubmission(submission);"):
        fail("native queue-failure callback must retain one temporary reference through every terminal path")
    render_worker_body = function_body("NativeRenderDispatchWorker", WDDM_DDI_CODE)
    render_worker = canonical_code(render_worker_body)
    dispatch = canonical_code(function_body("QueueAdmittedNativeSubmission", WDDM_DDI_CODE))
    require_order(
        dispatch,
        (
            "adapter->AcquireNativeSubmissionOperation();",
            "ValidateNativeRenderBindings(submission)",
            "AdmitNativeSubmitImports(submission)",
            "RepackNativeSubmitImports(submission)",
            "adapter->QueueNativeSubmit(submission->VirtioBuffer,fenceId)",
        ),
        "Render must authenticate residency, admit exact imports and repack before issuing GPU work",
    )
    render_issue_claim = (
        "InterlockedCompareExchange(&submission->State,VioGpuWddmSubmissionHostIssued,"
        "VioGpuWddmSubmissionEngineQueued)!=VioGpuWddmSubmissionEngineQueued"
    )
    if render_worker.count(render_issue_claim) != 1:
        fail("the Render FIFO worker must claim EngineQueued-to-HostIssued exactly once")
    admission_failure_blocks = [
        canonical_code(body)
        for condition, body, _, _ in if_blocks(render_worker_body)
        if render_issue_claim in canonical_code(condition)
    ]
    if len(admission_failure_blocks) != 1:
        fail("the Render FIFO worker must expose one exact Host-issue claim failure block")
    require_order(
        admission_failure_blocks[0],
        (
            "QuarantineSubmission(submission,VioGpuWddmSubmissionEngineQueued,TRUE);",
            "adapter->RequestHardwareResetAtAnyIrql();",
            "adapter->CompleteNativePassiveWork(&submission->Work);",
            "ReleaseRenderWorkReference(submission);",
        ),
        "a failed Render Host-issue claim must quarantine, reset, complete passive work, and release its work owner",
    )
    for fragment in (
        "QuarantineSubmission(submission,VioGpuWddmSubmissionEngineQueued,TRUE);",
        "adapter->RequestHardwareResetAtAnyIrql();",
        "QueueAdmittedNativeSubmission(submission);",
    ):
        if render_worker.count(fragment) != 1:
            fail(f"the Render FIFO worker must retain one exact dispatch operation: {fragment}")
    for fragment in (
        "adapter->AcquireNativeSubmissionOperation();",
        "adapter->QueueNativeSubmit(submission->VirtioBuffer,fenceId)",
        "InvalidateContextUmdFenceTracker(submission->Context);",
        "QuarantineSubmission(submission,VioGpuWddmSubmissionHostIssued,TRUE);",
        "adapter->NotifyNativeSubmissionFault(",
    ):
        if dispatch.count(fragment) != 1:
            fail(f"the admitted Render dispatcher must retain one exact operation: {fragment}")
    if render_worker.count("adapter->CompleteNativePassiveWork(&submission->Work);") != 1 or \
       render_worker.count("ReleaseRenderWorkReference(submission);") != 1 or \
       dispatch.count("adapter->CompleteNativePassiveWork(&submission->Work);") != 1 or \
       dispatch.count("ReleaseRenderWorkReference(submission);") != 1:
        fail("both Render dispatch failure paths must complete passive work and release the work reference")
    dispatch_failure = dispatch[dispatch.find("InvalidateContextUmdFenceTracker(submission->Context);") :]
    require_order(
        dispatch_failure,
        (
            "InvalidateContextUmdFenceTracker(submission->Context);",
            "QuarantineSubmission(submission,VioGpuWddmSubmissionHostIssued,TRUE);",
            "adapter->NotifyNativeSubmissionFault(",
            "adapter->CompleteNativePassiveWork(&submission->Work);",
            "ReleaseRenderWorkReference(submission);",
        ),
        "a failed Host enqueue must quarantine before fault publication and passive-work retirement",
    )
    if "!ReferenceRenderSubmission(submission)" not in render_worker or \
       render_worker.count("DereferenceRenderSubmission(submission);") != 2:
        fail("Render worker must hold a separate temporary owner through inline host completion and all exits")
    handoff = canonical_code(function_body("VioGpuDod::ReleaseNativePassiveDispatch", VIOGPU_CODE))
    admission = canonical_code(function_body("VioGpuDod::NativePassiveDispatchReadyLocked", VIOGPU_CODE))
    idle = canonical_code(function_body("VioGpuDod::NativePassiveIdleLocked", VIOGPU_CODE))
    retire = canonical_code(function_body("VioGpuDod::CompleteNativePassiveWork", VIOGPU_CODE))
    for fragment in ("gpuPending>=VIOGPU_NATIVE_PIPELINE_WINDOW",
                     "next->PipelineEligible||gpuPending==0",
                     "InterlockedCompareExchange(&work->DisplayReleaseWait,0,0)==0"):
        if fragment not in admission:
            fail(f"bounded Render admission and drain barriers must retain: {fragment}")
    require_order(handoff, (
        "KeAcquireSpinLock(&m_NativePassiveLock,&oldIrql);",
        "m_NativePassiveActiveWork==work",
        "m_NativePassiveActiveWork=NULL;",
        "InterlockedExchange(&work->State,VioGpuNativePassiveWorkHostPending);",
        "InsertTailList(&m_NativePassiveHostPending,&work->Link);",
        "++m_NativePassiveHostPendingCount;",
        "KeReleaseSpinLock(&m_NativePassiveLock,oldIrql);",
    ), "dispatch handoff must transfer ownership under the passive lock")
    if "ReleaseRenderWorkReference" in handoff or "work->Retired" in handoff:
        fail("dispatch handoff must not release or retire the host-owned submission")
    if "IsListEmpty(&m_NativePassiveHostPending)" not in idle or \
       "!m_NativePassiveWorkerRunning" not in idle:
        fail("reset idle must include host ownership and the executing worker")
    for fragment in ("VioGpuNativePassiveWorkHostPending", "--m_NativePassiveHostPendingCount;"):
        if fragment not in retire:
            fail(f"terminal retirement must drain host ownership: {fragment}")
    render_dispatch_cancelled = canonical_code(function_body("NativeRenderDispatchCancelled", WDDM_DDI_CODE))
    require_order(
        render_dispatch_cancelled,
        (
            "InterlockedExchange(&submission->CancelRequested,1);",
            "InvalidateContextUmdFenceTracker(submission->Context);",
            "QuarantineSubmission(submission,VioGpuWddmSubmissionEngineQueued,TRUE);",
            "ReleaseRenderWorkReference(submission);",
        ),
        "a FIFO-removed Render must quarantine the registry owner before releasing its work reference",
    )
    for fragment in (
        "InterlockedExchange(&submission->CancelRequested,1);",
        "InvalidateContextUmdFenceTracker(submission->Context);",
        "QuarantineSubmission(submission,VioGpuWddmSubmissionEngineQueued,TRUE);",
        "ReleaseRenderWorkReference(submission);",
    ):
        if render_dispatch_cancelled.count(fragment) != 1:
            fail(f"Render FIFO cancellation must perform exactly one terminal operation: {fragment}")
    if "CompleteNativePassiveWork" in render_dispatch_cancelled:
        fail("a FIFO-removed Render must not complete work that no worker owns")
    fault = canonical_code(function_body("VioGpuDod::NotifyNativeSubmissionFault", VIOGPU_CODE))
    if "InvalidateNativeFenceTracker();" not in fault or "ResetNativeFenceTracker();" in fault:
        fail("a native submission fault must clear pending fences while preserving the submitted reset endpoint")
    require_order(
        fault,
        (
            "RequestHardwareResetAtAnyIrql();",
            "InvalidateNativeFenceTracker();",
            "adapter->FailNativeContextAtAnyIrql(",
        ),
        "every fault identity must close outer and inner publication before waiting for scheduler recovery",
    )
    if "NotifyNativeSchedulerInterrupt(" in fault or "CompleteNativeFenceReset(" in fault:
        fail("a submission fault must leave the packet incomplete for TDR, without reserved fault interrupts or fake completion")

    invalidate = canonical_code(function_body("VioGpuDod::InvalidateNativeFenceTracker", VIOGPU_CODE))
    if (
        "m_NativeFenceHead=0;" not in invalidate
        or "m_NativeFenceCount=0;" not in invalidate
        or "RtlZeroMemory(m_NativeFences,sizeof(m_NativeFences));" not in invalidate
        or "m_NativeSubmittedFence" in invalidate
        or "m_NativeCompletedFence" in invalidate
    ):
        fail("fault invalidation must discard pending entries without publishing a fence endpoint")

    complete_reset = canonical_code(function_body("VioGpuDod::CompleteNativeFenceReset", VIOGPU_CODE))
    require_order(
        complete_reset,
        (
            "submitted=static_cast<UINT>(InterlockedCompareExchange(&m_NativeSubmittedFence,0,0));",
            "m_NativeFenceCount=0;",
            "InterlockedExchange(&m_NativeCompletedFence,static_cast<LONG>(submitted));",
        ),
        "a successful adapter reset must advance completed fence to the last submitted endpoint",
    )

    preempt = canonical_code(function_body("VioGpuWddmPreemptCommand", WDDM_DDI_CODE))
    if "returnSTATUS_NOT_SUPPORTED;" in preempt or not preempt.endswith("returnSTATUS_SUCCESS;"):
        fail("PreemptCommand must remain a non-failing scheduler callback")
    require_order(
        preempt,
        (
            "preemptCommand->PreemptionFenceId!=0",
            "adapter->ResetDevice();",
            "adapter->IsHardwareResetRequested()",
            "adapter->IsNativeFenceQueueEmpty()",
            "adapter->DeferNativePreemption(preemptCommand->PreemptionFenceId,fenceEpoch)",
            "notify.InterruptType=DXGK_INTERRUPT_DMA_PREEMPTED;",
            "notify.DmaPreempted.PreemptionFenceId=preemptCommand->PreemptionFenceId;",
            "notify.DmaPreempted.LastCompletedFenceId=adapter->QueryNativeCompletedFence();",
            "adapter->NotifyNativeSchedulerInterrupt(&notify,TRUE,fenceEpoch)",
        ),
        "preemption must reset only a malformed request, defer an in-flight queue, and notify an idle queue",
    )
    # A preemption on a busy engine is the scheduler reclaiming a live adapter,
    # not a transport fault.  Resetting there latched a gate only SetPowerState
    # clears, so every later present returned STATUS_DEVICE_NOT_READY and the
    # desktop froze after its first frames with the cursor plane still live.
    if "!adapter->IsNativeFenceQueueEmpty()" not in preempt:
        fail("PreemptCommand must branch on an in-flight native queue rather than fold it into the fault test")
    busy_branch = preempt.split("!adapter->IsNativeFenceQueueEmpty()", 1)[1]
    if "adapter->DeferNativePreemption(" not in busy_branch:
        fail("a preemption against in-flight native work must be deferred, never reset unconditionally")
    defer = canonical_code(function_body("DeferNativePreemption", VIOGPU_CODE))
    require_order(
        defer,
        (
            "preemptionFence==0",
            "KeAcquireSpinLock(&m_NativeFenceLock,&oldIrql);",
            "fenceEpoch!=QueryNativeFenceEpoch()||IsHardwareResetRequested()",
            "m_NativePendingPreemptionFence!=0",
            "m_NativePendingPreemptionEpoch=fenceEpoch;",
            "InterlockedExchange(&m_NativePendingPreemptionFence,static_cast<LONG>(preemptionFence));",
            "InterlockedIncrement(&m_NativePreemptDeferredCount);",
            "returnReportDeferredNativePreemption();",
        ),
        "a deferred preemption must latch exactly one fence and re-check an already drained queue",
    )
    report = canonical_code(function_body("ReportDeferredNativePreemption", VIOGPU_CODE))
    require_order(
        report,
        (
            "KeAcquireSpinLock(&m_NativeFenceLock,&oldIrql);",
            "pending==0||m_NativeFenceCount!=0",
            "ULONGfenceEpoch=m_NativePendingPreemptionEpoch;",
            "InterlockedExchange(&m_NativePendingPreemptionFence,0);",
            "m_NativePendingPreemptionEpoch=0;KeReleaseSpinLock(&m_NativeFenceLock,oldIrql);",
            "notify.InterruptType=DXGK_INTERRUPT_DMA_PREEMPTED;",
            "notify.DmaPreempted.PreemptionFenceId=static_cast<UINT>(pending);",
            "NotifyNativeSchedulerInterrupt(&notify,TRUE,fenceEpoch)",
            "InterlockedIncrement(&m_NativePreemptReportedCount);",
        ),
        "a deferred preemption may only be reported once, and only after the native queue drains",
    )
    for name in (
        "VioGpuDod::DrainNativeSoftwareSubmissionCompletionsFromDpc",
        "CompleteNativeSystemSubmission",
    ):
        if "returnReportDeferredNativePreemption();" not in canonical_code(function_body(name, VIOGPU_CODE)):
            fail(f"{name} must report a deferred preemption once it drains the native queue")
    if "preemptCommand->Flags.Value==0" not in preempt:
        fail("PreemptCommand must reject reserved preemption flags without returning an error")
    preempt_blocks = [
        canonical_code(body)
        for condition, body, _, _ in if_blocks(function_body("VioGpuWddmPreemptCommand", WDDM_DDI_CODE))
        if "!adapter->IsNativeFenceQueueEmpty()" in canonical_code(condition)
    ]
    if len(preempt_blocks) != 1 or "adapter->ResetDevice();" not in preempt_blocks[0]:
        fail("an in-flight preemption request must gate the adapter before TDR")
    notify_failure_blocks = [
        canonical_code(body)
        for condition, body, _, _ in if_blocks(function_body("VioGpuWddmPreemptCommand", WDDM_DDI_CODE))
        if "!adapter->NotifyNativeSchedulerInterrupt(&notify,TRUE,fenceEpoch)" in canonical_code(condition)
    ]
    if len(notify_failure_blocks) != 1 or "adapter->ResetDevice();" not in notify_failure_blocks[0]:
        fail("a failed preemption interrupt notification must gate the adapter for TDR")
    driver_caps = canonical_code(function_body("VioGpuQueryNativeDriverCaps", VIOGPU_CODE))
    for fragment in (
        "driverCaps->WDDMVersion=DXGKDDI_WDDMv2;",
        "driverCaps->SchedulingCaps.PreemptionAware=0;",
        "driverCaps->SupportPerEngineTDR=1;",
    ):
        if driver_caps.count(fragment) != 1:
            fail(f"the WDDM 2.0 physical scheduler/TDR contract is incomplete: {fragment}")
    if "driverCaps->SupportSmoothRotation" in driver_caps:
        fail("render-only DriverCaps must not advertise the display-only smooth-rotation capability")

    reset_timeout = canonical_code(function_body("VioGpuDod::ResetFromTimeout", VIOGPU_CODE))
    require_order(
        reset_timeout,
        (
            "InterlockedExchange(&m_HardwareResetState,VioGpuHardwareResetRequested);",
            "RequestWddmSubmissionDrainAtAnyIrql();",
            "if(!WaitForWddmSubmissionDrain())",
            "ExAcquireRundownProtection(&m_HardwareOperations)",
            "adapter->ResetDevice();",
            "adapter->SetPowerState(&m_DeviceInfo,PowerDeviceD3,&m_CurrentMode);",
            "InvalidateNativeFenceTracker();",
            "CompleteNativeFenceReset();",
        ),
        "ResetFromTimeout must gate, drain submitters, tear down, and publish the reset fence only after transport stop",
    )
    reset_success_blocks = [
        canonical_code(body)
        for condition, body, _, _ in if_blocks(function_body("VioGpuDod::ResetFromTimeout", VIOGPU_CODE))
        if is_success_condition(condition, "status")
    ]
    if len(reset_success_blocks) != 1 or "CompleteNativeFenceReset();" not in reset_success_blocks[0]:
        fail("ResetFromTimeout may publish the reset fence only on a successful transport stop")
    set_power_body = function_body("VioGpuDod::SetPowerState", VIOGPU_CODE)
    d0_fence_blocks = [
        canonical_code(body)
        for condition, body, _, _ in if_blocks(set_power_body)
        if canonical_code(condition) == "resetRecovery" and "CompleteNativeFenceReset();" in canonical_code(body)
    ]
    if d0_fence_blocks != ["CompleteNativeFenceReset();"]:
        fail("the D0 recovery path must condition reset-fence publication on its Recovering claim")
    require_order(
        canonical_code(set_power_body),
        (
            "WaitForNativePassiveQueueIdle()",
            "InterlockedCompareExchange(&m_HardwareResetState,VioGpuHardwareActive,VioGpuHardwareRecovering)",
            "CompleteNativeFenceReset();",
            "OpenNativePassiveQueue()",
            "OpenWddmPresentTransactions()",
        ),
        "D0 recovery must claim Active before publishing the reset fence and reopening submission",
    )
    restart_timeout = canonical_code(function_body("VioGpuDod::RestartFromTimeout", VIOGPU_CODE))
    if "SetPowerState(DISPLAY_ADAPTER_HW_ID,PowerDeviceD0,PowerActionNone,FALSE)" not in restart_timeout:
        fail("RestartFromTimeout must reuse checked D0 recovery without POST display handoff")
    post_handoff_blocks = [
        canonical_code(condition)
        for condition, body, _, _ in if_blocks(set_power_body)
        if "Status=m_DxgkInterface.DxgkCbAcquirePostDisplayOwnership(" in canonical_code(body)
        and canonical_code(condition) != "DevicePowerState==PowerDeviceD0"
        and canonical_code(condition) != "HardwareUid==DISPLAY_ADAPTER_HW_ID"
    ]
    if post_handoff_blocks != ["acquirePostDisplayOwnership&&m_DxgkInterface.DxgkCbAcquirePostDisplayOwnership"]:
        fail("POST display ownership must be conditional on the caller's actual power-transition context")
    if "ExAcquireRundownProtection(&m_HardwareOperations)" not in restart_timeout:
        fail("RestartFromTimeout must hold hardware rundown while recovering the adapter")
    if "InterlockedExchange(&m_HardwareResetState,VioGpuHardwareResetRequested);" not in restart_timeout:
        fail("failed TDR restart must remain fail-closed")
    reset_ddi = canonical_code(function_body("VioGpuWddmResetFromTimeout", WDDM_DDI_CODE))
    restart_ddi = canonical_code(function_body("VioGpuWddmRestartFromTimeout", WDDM_DDI_CODE))
    if (
        "PAGED_CODE();" not in reset_ddi
        or "adapter->ResetFromTimeout()" not in reset_ddi
        or "STATUS_NOT_SUPPORTED" in reset_ddi
    ):
        fail("the pageable reset DDI must dispatch to the adapter-wide TDR teardown")
    if (
        "PAGED_CODE();" not in restart_ddi
        or "adapter->RestartFromTimeout()" not in restart_ddi
        or "STATUS_NOT_SUPPORTED" in restart_ddi
    ):
        fail("the pageable restart DDI must dispatch to the checked D0 recovery path")

    tdr_header = canonical_code(WDDM_DDI_HEADER_CODE)
    for fragment in (
        "VioGpuWddmDebugSnapshotVersion=1,",
        "structVIOGPU_WDDM_DEBUG_SNAPSHOT",
        "ULONGSignature;USHORTVersion;USHORTSize;UINTReason;LONGHardwareResetState;"
        "UINTSubmittedFence;UINTCompletedFence;UINTCurrentIrql;UINTReserved;",
        "static_assert(sizeof(VIOGPU_WDDM_DEBUG_SNAPSHOT)==32,",
    ):
        if tdr_header.count(fragment) != 1:
            fail(f"TDR debug collection must retain one fixed snapshot contract: {fragment}")

    collect_debug = canonical_code(function_body("VioGpuWddmCollectDbgInfo", WDDM_DDI_CODE))
    for fragment in (
        "if(collectDbgInfo==NULL){returnSTATUS_UNSUCCESSFUL;}",
        "RtlZeroMemory(collectDbgInfo->pExtension,sizeof(*collectDbgInfo->pExtension));",
        "if(collectDbgInfo->pBuffer==NULL||collectDbgInfo->BufferSize==0){returnSTATUS_SUCCESS;}",
        "snapshot.Signature=VIOGPU_WDDM_DEBUG_SIGNATURE;",
        "snapshot.Version=VioGpuWddmDebugSnapshotVersion;",
        "snapshot.Size=static_cast<USHORT>(sizeof(snapshot));",
        "snapshot.Reason=collectDbgInfo->Reason;",
        "snapshot.HardwareResetState=adapter->QueryHardwareResetState();",
        "snapshot.SubmittedFence=adapter->QueryNativeSubmittedFence();",
        "snapshot.CompletedFence=adapter->QueryNativeCompletedFence();",
        "snapshot.CurrentIrql=static_cast<UINT>(KeGetCurrentIrql());",
        "SIZE_TcopySize=collectDbgInfo->BufferSize<sizeof(snapshot)?collectDbgInfo->BufferSize:sizeof(snapshot);",
        "RtlCopyMemory(collectDbgInfo->pBuffer,&snapshot,copySize);",
    ):
        if collect_debug.count(fragment) != 1:
            fail(f"CollectDbgInfo must publish one bounded atomic debug snapshot: {fragment}")

    dependent_group = canonical_code(function_body("VioGpuWddmQueryDependentEngineGroup", WDDM_DDI_CODE))
    for fragment in (
        "PAGED_CODE();",
        "queryDependentEngineGroup->NodeOrdinal==0",
        "queryDependentEngineGroup->EngineOrdinal==0",
        "queryDependentEngineGroup->DependentNodeOrdinalMask=valid?1ULL:0ULL;",
        "returnSTATUS_SUCCESS;",
    ):
        if dependent_group.count(fragment) != 1:
            fail(f"dependent-engine query must retain the single-node fail-closed contract: {fragment}")

    engine_status = canonical_code(function_body("VioGpuWddmQueryEngineStatus", WDDM_DDI_CODE))
    for fragment in (
        "PAGED_CODE();",
        "queryEngineStatus->EngineStatus.Value=0;",
        "queryEngineStatus->NodeOrdinal==0",
        "queryEngineStatus->EngineOrdinal==0",
        "queryEngineStatus->EngineStatus.Responsive=!adapter->IsHardwareResetRequested();",
        "returnSTATUS_SUCCESS;",
    ):
        if engine_status.count(fragment) != 1:
            fail(f"engine status must report only the single adapter reset state: {fragment}")
    if "IsNativeFenceQueueEmpty" in engine_status:
        fail("pending fences must not be misreported as an unresponsive engine")

    reset_engine = canonical_code(function_body("VioGpuWddmResetEngine", WDDM_DDI_CODE))
    require_order(
        reset_engine,
        (
            "PAGED_CODE();",
            "resetEngine->LastAbortedFenceId=adapter==NULL?0:adapter->QueryNativeCompletedFence();",
            "resetEngine->NodeOrdinal!=0||resetEngine->EngineOrdinal!=0",
            "adapter->RequestHardwareResetAtAnyIrql();",
            "returnSTATUS_NOT_SUPPORTED;",
        ),
        "ResetEngine must request adapter-wide recovery and fail to promote TDR when Host cannot reset one engine",
    )

    tracker_header = canonical_code(VIOGPU_HEADER_CODE)
    for field in (
        "VioGpuNativeFenceTrackerCapacity=4096,",
        "KSPIN_LOCKm_NativeFenceLock;",
        "UINTm_NativeFenceHead;",
        "UINTm_NativeFenceCount;",
        "VIOGPU_NATIVE_FENCE_ENTRYm_NativeFences[VioGpuNativeFenceTrackerCapacity];",
    ):
        if tracker_header.count(field) != 1:
            fail(f"node fence retirement must retain one bounded ordered tracker field: {field}")
    record_fence = canonical_code(function_body("VioGpuDod::RecordNativeSubmissionFence", VIOGPU_CODE))
    for fragment in (
        "m_NativeFenceCount<VioGpuNativeFenceTrackerCapacity",
        "static_cast<LONG>(fenceId-submitted)>0",
        "m_NativeFences[index].FenceId==fenceId",
        "m_NativeFences[tail].State=VioGpuNativeFencePending;",
        "++m_NativeFenceCount;",
    ):
        if fragment not in record_fence:
            fail(f"fence publication must reject duplicates and preserve submit order: {fragment}")
    retire_fence = canonical_code(function_body("VioGpuDod::RetireNativeSubmissionFence", VIOGPU_CODE))
    require_order(
        retire_fence,
        (
            "match->State=VioGpuNativeFenceRetired;",
            "m_NativeFences[m_NativeFenceHead].State==VioGpuNativeFenceRetired",
            "*completedFence=head->FenceId;",
            "--m_NativeFenceCount;",
        ),
        "completed fence publication must drain only the contiguous retired prefix",
    )
    if (
        "InterlockedExchange(&m_NativeCompletedFence,static_cast<LONG>(*completedFence));" not in retire_fence
        and "InterlockedExchange(reinterpret_cast<PLONG>(&m_NativeCompletedFence),static_cast<LONG>(*completedFence));"
        not in retire_fence
    ):
        fail("completed fence publication must use an atomic store after draining the contiguous retired prefix")
    notify = canonical_code(function_body("VioGpuDod::NotifyNativeSchedulerInterrupt", VIOGPU_CODE))
    if "DxgkCbSynchronizeExecution(" not in notify or "DxgkCbNotifyInterrupt(" in notify:
        fail("DPC/Submit completion must synchronize the actual interrupt notification to DIRQL")
    dirql = canonical_code(function_body("VioGpuNotifyNativeSchedulerAtDirql", VIOGPU_CODE))
    if dirql.count("DxgkCbNotifyInterrupt(") != 1:
        fail("the synchronized DIRQL callback must own the only native scheduler interrupt call")
    require_order(
        dirql,
        ("PrepareNativeSchedulerNotificationAtDirql(&notification->Data,notification->FenceEpoch)",
         "DxgkCbNotifyInterrupt(notification->Interface->DeviceHandle,&notification->Data)"),
        "fence ordering must be decided under the same interrupt lock as scheduler publication",
    )
    prepare = canonical_code(function_body("VioGpuDod::PrepareNativeSchedulerNotificationAtDirql", VIOGPU_CODE))
    require_order(
        prepare,
        ("IsHardwareResetRequested()", "activeEpoch=QueryNativeFenceEpoch();",
         "completed=QueryNativeCompletedFence();", "m_NativeFencePublication.Prepare(",
         "notification->DmaCompleted.SubmissionFenceId=reported;",
         "notification->DmaPreempted.LastCompletedFenceId=reported;"),
        "completion and preemption must publish the actual contiguous prefix without regression",
    )
    if "KeAcquireSpinLock(" in prepare or "QueryNativeSubmittedFence" in prepare:
        fail("DIRQL publication must neither take the DPC tracker lock nor substitute submitted work")
    dma_prepare = prepare[prepare.index("if(!completion&&!preemption)"):]
    if "activeEpoch!=QueryNativeFenceEpoch()" not in dma_prepare or \
       dma_prepare.count("InterlockedCompareExchange(&m_NativeFenceNotificationClosed,0,0)") != 2:
        fail("DIRQL must reject a reset-gated or changing epoch snapshot without spinning")
    for fragment in ("DXGK_INTERRUPT_CRTC_VSYNC_WITH_MULTIPLANE_OVERLAY2",
                     "fenceEpoch==QueryNativeFenceEpoch()",
                     "InterlockedCompareExchange(&m_ColorPresentCompletedEpoch,0,0)",
                     "vsync.MultiPlaneOverlayVsyncInfoCount==1",
                     "InterlockedCompareExchange64(&m_ColorPresentCompletedId,0,0)"):
        if fragment not in prepare:
            fail(f"MPO completion must validate its epoch and exact PresentId: {fragment}")
    require_order(
        complete_reset,
        ("InterlockedExchange(&m_NativeFenceNotificationClosed,1);",
         "InterlockedExchange(&m_NativeFenceResetFloor,static_cast<LONG>(submitted));",
         "InterlockedIncrement(&m_NativeFenceEpoch);", "DiscardDeferredNativePreemption();",
         "InterlockedExchange(&m_NativeFenceNotificationClosed,0);"),
        "reset must publish its floor and epoch and discard old preemption before reopening notifications",
    )
    current_fence = canonical_code(function_body("VioGpuWddmQueryCurrentFence", WDDM_DDI_CODE))
    if "currentFence->CurrentFence=adapter->QueryNativeCompletedFence();" not in current_fence:
        fail("QueryCurrentFence must return the contiguous Host-retired node fence")

    queue_submit = canonical_code(function_body("CtrlQueue::QueueNativeSubmit", QUEUE_CODE))
    if queue_submit.count("result==-ENOSPC") != 1 or "InsertTailList(&m_NativeSubmitBacklog,&buf->native_submit_link);" not in queue_submit:
        fail("native submit may backlog only transient virtqueue ENOSPC")
    if "elseif(result<0)" not in queue_submit or "InterlockedExchange(&m_NativeSubmitBacklogPoisoned,1);" not in queue_submit:
        fail("permanent direct enqueue failure must poison the native submit generation")
    for fragment in (
        "buf->data_size<sizeof(MSM_CCMD_GEM_SUBMIT_REQ)",
        "buf->native_submit_host_fence!=0",
        "m_NativeSubmitSequence>=0x7ffffffeULL",
        "request->hdr.cmd!=MSM_CCMD_GEM_SUBMIT||request->hdr.len!=buf->data_size",
        "request->queue_id==0||request->fence==0",
    ):
        if queue_submit.count(fragment) != 1:
            fail(f"shared-domain transport must validate its copied GEM packet and bounded lifetime: {fragment}")
    require_order(
        queue_submit,
        (
            "KeAcquireSpinLock(&m_NativeSubmitLock,&oldIrql);",
            "m_NativeSubmitSequence>=0x7ffffffeULL",
            "PMSM_CCMD_GEM_SUBMIT_REQrequest=static_cast<PMSM_CCMD_GEM_SUBMIT_REQ>(buf->data_buf);",
            "buf->native_submit_host_fence=++m_NativeSubmitSequence;",
            "submit->hdr.fence_id=buf->native_submit_host_fence;",
            "request->fence=static_cast<UINT>(buf->native_submit_host_fence);",
            "if(!IsListEmpty(&m_NativeSubmitBacklog))",
            "intresult=QueueBuffer(buf);",
        ),
        "copied host timestamps must follow serialized publication before direct or backlog enqueue",
    )
    for name in ("CtrlQueue::DetachNativeSubmitBacklog", "CtrlQueue::ResetNativeSubmitBacklog"):
        if "m_NativeSubmitSequence" in canonical_code(function_body(name, QUEUE_CODE)):
            fail("cancel/backlog reset must not recycle host timestamps without a new CtrlQueue lifetime")
    refresh_submit = canonical_code(function_body("CtrlQueue::RefreshNativeSubmit", QUEUE_CODE))
    if not 0 <= refresh_submit.find("buf->native_submit_host_fence!=0") < refresh_submit.find("if(resize&&command_size!=buf->data_size)"):
        fail("a published host timestamp must forbid both same-size and resizing submit refresh")
    drain = canonical_code(function_body("CtrlQueue::DrainNativeSubmitBacklog", QUEUE_CODE))
    require_order(
        drain,
        (
            "if(InterlockedCompareExchange(&m_NativeSubmitBacklogPoisoned,0,0)!=0)",
            "KeReleaseSpinLock(&m_NativeSubmitLock,oldIrql);return;",
            "while(!IsListEmpty(&m_NativeSubmitBacklog))",
            "if(result==-ENOSPC)",
            "InsertHeadList(&m_NativeSubmitBacklog,&buffer->native_submit_link);",
            "if(result<0)",
            "InterlockedExchange(&m_NativeSubmitBacklogPoisoned,1);",
            "while(!IsListEmpty(&m_NativeSubmitBacklog)){PLIST_ENTRYremaining=RemoveHeadList(&m_NativeSubmitBacklog);",
            "while(!IsListEmpty(&quarantined))",
            "errorCallback(errorContext);",
            "ReleaseBuffer(failedBuffer);",
        ),
        "backlog drain must preserve ENOSPC order and quarantine every permanent enqueue failure",
    )
    adapter_submit_acquire = canonical_code(function_body("VioGpuAdapter::AcquireNativeSubmitOperation", VIOGPU_CODE))
    if (
        "KeAcquireSpinLock(&m_NativeSubmitRundownLock,&oldIrql);" not in adapter_submit_acquire
        or "!m_NativeSubmitClosing" not in adapter_submit_acquire
        or "ExAcquireRundownProtection(&m_NativeSubmitRundown)" not in adapter_submit_acquire
        or "KeReleaseSpinLock(&m_NativeSubmitRundownLock,oldIrql);" not in adapter_submit_acquire
    ):
        fail("native submit acquisition must gate rundown admission under the closing lock")
    adapter_submit_release = canonical_code(function_body("VioGpuAdapter::ReleaseNativeSubmitOperation", VIOGPU_CODE))
    if adapter_submit_release.count("ExReleaseRundownProtection(&m_NativeSubmitRundown)") != 1:
        fail("native submit release must drop the independent adapter rundown")
    complete_submit = canonical_code(function_body("VioGpuAdapter::CompleteNativeSubmitRundown", VIOGPU_CODE))
    require_order(
        complete_submit,
        (
            "m_NativeSubmitClosing=TRUE;",
            "ExWaitForRundownProtectionRelease(&m_NativeSubmitRundown);",
            "ExRundownCompleted(&m_NativeSubmitRundown);",
            "m_NativeSubmitRundownCompleted=TRUE;",
        ),
        "transport teardown must close and drain the independent native submit rundown",
    )
    reinit_submit = canonical_code(function_body("VioGpuAdapter::ReinitializeNativeSubmitRundown", VIOGPU_CODE))
    require_order(
        reinit_submit,
        (
            "ExReInitializeRundownProtection(&m_NativeSubmitRundown);",
            "m_NativeSubmitRundownCompleted=FALSE;",
            "m_NativeSubmitClosing=FALSE;",
        ),
        "a new transport generation must reinitialize native submit rundown admission",
    )
    dod_submit_acquire = canonical_code(function_body("VioGpuDod::AcquireNativeSubmissionOperation", VIOGPU_CODE))
    if "adapter->AcquireNativeSubmitOperation()" not in dod_submit_acquire:
        fail("WDDM native operations must acquire the adapter submit rundown after hardware lifetime")
    dod_submit_release = canonical_code(function_body("VioGpuDod::ReleaseNativeSubmissionOperation", VIOGPU_CODE))
    if "adapter->ReleaseNativeSubmitOperation()" not in dod_submit_release:
        fail("WDDM native operations must release the adapter submit rundown before hardware lifetime")
    begin = canonical_code(function_body("VioGpuAdapter::BeginNativeContextInitialization", VIOGPU_CODE))
    if "ReinitializeNativeSubmitRundown()" not in begin:
        fail("transport initialization must reinitialize native submit rundown admission")
    stop = canonical_code(function_body("VioGpuAdapter::StopNativeContextTransportLocked", VIOGPU_CODE))
    poison = canonical_code(function_body("CtrlQueue::PoisonNativeSubmitBacklog", QUEUE_CODE))
    require_order(
        poison,
        (
            "KeAcquireSpinLock(&m_NativeSubmitLock,&oldIrql);",
            "InterlockedExchange(&m_NativeSubmitBacklogPoisoned,1);",
            "KeReleaseSpinLock(&m_NativeSubmitLock,oldIrql);",
        ),
        "transport submit poison must synchronize with active queue/backlog publication",
    )
    require_order(
        stop,
        (
            "m_CtrlQueue.PoisonNativeSubmitBacklog();",
            "CompleteNativeSubmitRundown();",
            "InvalidateNativeContextRegistrationsLocked();",
            "virtio_device_reset_checked(&m_VioDev)",
            "virtio_delete_queues(&m_VioDev);",
        ),
        "teardown must close native submit publication before context and virtqueue teardown",
    )
    require_order(
        stop,
        (
            "m_CtrlQueue.DetachNativeSubmitBacklog();",
            "m_CtrlQueue.Close();",
            "if(!m_GpuBuf.Close())",
        ),
        "teardown must detach software backlog links before buffer cancellation and queue backing close",
    )


def check_deferred_software_fence_model() -> None:
    """Exercise deterministic Host/software retirement interleavings."""

    def run(steps: tuple[tuple[str, int], ...]) -> tuple[list[int], list[tuple[int, str]]]:
        entries: list[list[object]] = []
        notifications: list[int] = []
        submitted = 0

        def drain_prefix() -> None:
            completed = 0
            while entries and entries[0][1] == "retired":
                completed = int(entries.pop(0)[0])
            if completed != 0:
                notifications.append(completed)

        for operation, fence in steps:
            if operation in ("host", "software"):
                if fence == 0 or (submitted != 0 and fence - submitted <= 0):
                    fail("deferred software fence model accepted a non-monotonic submission")
                state = "host-pending" if operation == "host" else "software-pending"
                entries.append([fence, state])
                submitted = fence
            elif operation == "dpc":
                for entry in entries:
                    if entry[1] == "software-pending":
                        entry[1] = "retired"
                drain_prefix()
            elif operation == "complete-host":
                matches = [entry for entry in entries if entry[0] == fence and entry[1] == "host-pending"]
                if len(matches) != 1:
                    fail("deferred software fence model lost Host completion ownership")
                matches[0][1] = "retired"
                drain_prefix()
            else:
                fail(f"deferred software fence model received an unknown operation: {operation}")

        return notifications, [(int(entry[0]), str(entry[1])) for entry in entries]

    cases = (
        ("software-only", (("software", 1), ("dpc", 0)), [1], []),
        (
            "Host-before-software",
            (("host", 1), ("software", 2), ("dpc", 0), ("complete-host", 1)),
            [2],
            [],
        ),
        (
            "software-before-Host",
            (("software", 1), ("host", 2), ("dpc", 0), ("complete-host", 2)),
            [1, 2],
            [],
        ),
        (
            "two-software-behind-Host",
            (
                ("host", 1),
                ("software", 2),
                ("software", 3),
                ("dpc", 0),
                ("complete-host", 1),
            ),
            [3],
            [],
        ),
        (
            "software-around-Host",
            (
                ("software", 1),
                ("host", 2),
                ("software", 3),
                ("dpc", 0),
                ("complete-host", 2),
            ),
            [1, 3],
            [],
        ),
    )
    for name, steps, expected_notifications, expected_entries in cases:
        notifications, entries = run(steps)
        if notifications != expected_notifications or entries != expected_entries:
            fail(
                f"deferred software fence fake-dispatch case {name} produced "
                f"notifications={notifications}, entries={entries}"
            )


def check_dpc_completion_semantics() -> None:
    dpc_body = function_body("VioGpuAdapter::DpcRoutine", VIOGPU_CODE)
    dpc = compact_code(dpc_body)
    if top_level_control_transfers(dpc_body):
        fail("DPC must not return or jump before draining queued completions")
    lost_claim_blocks = [
        canonical_code(body)
        for condition, body, _, _ in if_blocks(dpc_body)
        if canonical_code(condition) == "terminalClaim==VioGpuVbufferTerminalClaimLost"
    ]
    if lost_claim_blocks != ["continue;"]:
        fail("a DPC which lost terminal callback ownership must not touch or release the buffer")
    callback_blocks = [
        (body, start, end)
        for condition, body, start, end in if_blocks(dpc_body)
        if canonical_code(condition) in ("completeCallback!=NULL", "completeCallback")
    ]
    callback_body = canonical_code(callback_blocks[0][0]) if len(callback_blocks) == 1 else ""
    callback_actions = (
        "VioGpuDetachVbufferTerminalCallbacks(pvbuf);"
        "completeCallback(completeContext);"
        "continue;"
    )
    require_order(
        dpc,
        (
            "VIOGPU_VBUFFER_TERMINAL_CLAIMterminalClaim=VioGpuClaimVbufferTerminalCallbacks(pvbuf);",
            "if(terminalClaim==VioGpuVbufferTerminalClaimLost){continue;}",
            "void(*completeCallback)(void*)=pvbuf->complete_cb;",
            "void*completeContext=pvbuf->complete_ctx;",
            "if(completeCallback!=NULL)",
        ),
        "DPC completion must claim terminal ownership before reading callback state",
    )
    if len(callback_blocks) != 1 or callback_actions not in callback_body:
        fail("DPC must claim, detach, and invoke one terminal callback before considering release")
    control_release_calls = method_call_offsets(dpc_body, aliases_of(dpc_body, "m_CtrlQueue"), "ReleaseBuffer")
    release_match = re.search(r"\bm_CtrlQueue\s*\.\s*ReleaseBuffer\s*\(\s*pvbuf\s*\)", dpc_body)
    release_offset = release_match.start() if release_match is not None else -1
    if release_offset < callback_blocks[0][2]:
        fail("DPC must not release a control buffer before the callback path continues")
    if len(control_release_calls) != 2:
        fail("DPC must release only malformed claimed buffers and ordinary post-callback auto-release buffers")
    malformed_terminal = canonical_code(
        """
        if (terminalClaim == VioGpuVbufferTerminalClaimWon)
        {
            VioGpuDetachVbufferTerminalCallbacks(pvbuf);
            m_CtrlQueue.ReleaseBuffer(pvbuf);
            FailNativeContextAtAnyIrql(VioGpuNativeFailSiteDpcUnexpectedCompletion);
            continue;
        }
        """
    )
    if malformed_terminal not in canonical_code(dpc_body):
        fail("a claimed buffer without its terminal callback must be released and fail the transport")


def check_segment_failure_semantics() -> None:
    init_body = function_body("VioGpuMemSegment::Init", QUEUE_CODE)
    init = compact_code(init_body)
    require_single_final_return(init_body, "return TRUE;", "memory-segment initialization")
    size_candidates = ("m_Size=size;", "m_Size=pages*PAGE_SIZE;")
    size_offsets = [init.find(candidate) for candidate in size_candidates if candidate in init]
    size_offset = size_offsets[0] if len(size_offsets) == 1 else -1
    mdl_offset = init.find("m_pMdl=IoAllocateMdl(")
    sg_offset = init.find("m_pSGList=reinterpret_cast<PSCATTER_GATHER_LIST>(new(")
    if min(size_offset, mdl_offset, sg_offset) < 0 or not (size_offset < mdl_offset < sg_offset):
        fail("memory-segment initialization must retain the rounded extent before fallible MDL and SG setup")

    rollback_paths = (
        "if(!m_pMdl)",
        "__except(EXCEPTION_EXECUTE_HANDLER)",
        "if(m_pSGList==NULL)",
        "if(pa.QuadPart==0LL)",
        "if(m_pSGList->NumberOfElements!=pages)",
    )
    for guard in rollback_paths:
        guard_offset = init.find(guard)
        if guard_offset < 0:
            fail(f"memory-segment initialization is missing rollback guard {guard}")
        return_offset = init.find("returnFALSE;", guard_offset)
        close_offset = init.find("Close();", guard_offset, return_offset)
        if (
            return_offset < 0
            or close_offset < 0
            or init[close_offset : return_offset + len("returnFALSE;")] != "Close();returnFALSE;"
        ):
            fail(f"memory-segment initialization must call Close before failing {guard}")
    sg_construction = (
        "for(UINTi=0;i<pages;++i){"
        "PHYSICAL_ADDRESSpa={0};"
        "ASSERT(MmIsAddressValid(buf));"
        "pa=MmGetPhysicalAddress(buf);"
    )
    sg_publish = (
        "m_pSGList->Elements[i].Address=pa;"
        "m_pSGList->Elements[i].Length=PAGE_SIZE;"
        "buf=(PVOID)((LONG_PTR)(buf)+PAGE_SIZE);"
        "m_pSGList->NumberOfElements++;"
    )
    exact_count = "if(m_pSGList->NumberOfElements!=pages){Close();returnFALSE;}"
    if sg_construction not in init or sg_publish not in init or exact_count not in init:
        fail("memory-segment initialization must construct and validate one exact SG element per page")


def check_pci_resource_lifetime() -> None:
    pci_header = canonical_code(PCI_HEADER_CODE)
    for member in (
        "USHORTm_InterruptFlags;",
        "ULONGm_InterruptMessageCount;",
        "BOOLEANm_InterruptMessageCountKnown;",
        "UINTm_HostVisibleBar;",
        "ULONGLONGm_HostVisibleOffset;",
        "ULONGLONGm_HostVisibleSize;",
        "PVOIDm_HostVisibleMappedVA;",
        "PHYSICAL_ADDRESSm_HostVisibleMappedPA;",
        "ULONGLONGm_HostVisibleMappedOffset;",
        "ULONGLONGm_HostVisibleMappedSize;",
    ):
        if pci_header.count(member) != 1:
            fail(f"PCI resources must retain exactly one ownership field: {member}")
    constructor = (
        "CPciResources():m_pDxgkInterface(NULL),m_InterruptFlags(0),"
        "m_InterruptMessageCount(0),m_InterruptMessageCountKnown(FALSE),"
        "m_HostVisibleBar(MAXUINT),m_HostVisibleOffset(0),m_HostVisibleSize(0),"
        "m_HostVisibleMappedVA(NULL),m_HostVisibleMappedPA(),m_HostVisibleMappedOffset(0),m_HostVisibleMappedSize(0){}"
    )
    getter = "ULONGGetInterruptMessageCount(){returnm_InterruptMessageCount;}"
    known_getter = "BOOLEANHasKnownInterruptMessageCount(){returnm_InterruptMessageCountKnown;}"
    if (
        pci_header.count(constructor) != 1
        or pci_header.count(getter) != 1
        or pci_header.count(known_getter) != 1
    ):
        fail("PCI resources must initialize and expose retained interrupt count knowledge exactly once")

    unmap_body = function_body("CPciBar::Unmap", PCI_CODE)
    unmap = canonical_code(unmap_body)
    require_single_final_return(unmap_body, "return STATUS_SUCCESS;", "PCI BAR unmap")
    mapping_guard = "if(!m_bPortSpace||m_bIoMapped)"
    unmap_call = "status=pDxgkInterface->DxgkCbUnmapMemory(pDxgkInterface->DeviceHandle,m_BaseVA);"
    clear_mapping = "m_BaseVA=NULL;"
    failure_blocks = [
        (body, start, end)
        for condition, body, start, end in if_blocks(unmap_body)
        if is_failure_condition(condition, "status") and canonical_code(body) == "returnstatus;"
    ]
    guard_offset = unmap.find(mapping_guard)
    call_offset = unmap.find(unmap_call)
    failure_offset = len(canonical_code(unmap_body[: failure_blocks[0][1]])) if len(failure_blocks) == 1 else -1
    clear_offset = unmap.find(clear_mapping, call_offset)
    if min(guard_offset, call_offset, failure_offset, clear_offset) < 0 or not (
        guard_offset < call_offset < failure_offset < clear_offset
    ):
        fail("PCI BAR unmap must retain its mapping until Dxgk confirms unmap success")
    if len(re.findall(r"\bstatus\s*=(?!=)", unmap_body)) != 1:
        fail("PCI BAR unmap status must flow directly from Dxgk into its failure guard")
    raw_call_start = unmap_body.find("NTSTATUS status = pDxgkInterface->DxgkCbUnmapMemory")
    raw_call_end = unmap_body.find(";", raw_call_start) + 1
    if len(failure_blocks) != 1 or canonical_code(unmap_body[raw_call_end : failure_blocks[0][1]]) != "":
        fail("PCI BAR unmap status must be validated immediately after the Dxgk callback")

    close_body = function_body("CPciResources::Close", PCI_CODE)
    close = canonical_code(close_body)
    require_single_final_return(close_body, "return STATUS_SUCCESS;", "PCI resource close")
    unmap_bar = "status=m_Bars[bar].Unmap(m_pDxgkInterface);"
    record_failure = "if(!NT_SUCCESS(status)&&NT_SUCCESS(firstFailure)){firstFailure=status;}"
    failure_return = "if(!NT_SUCCESS(firstFailure)){returnfirstFailure;}"
    reset_bar = "m_Bars[bar]=CPciBar();"
    clear_flags = "m_InterruptFlags=0;"
    clear_messages = "m_InterruptMessageCount=0;"
    clear_message_trust = "m_InterruptMessageCountKnown=FALSE;"
    clear_host_bar = "m_HostVisibleBar=MAXUINT;"
    clear_host_offset = "m_HostVisibleOffset=0;"
    clear_host_size = "m_HostVisibleSize=0;"
    clear_host_mapped_va = "m_HostVisibleMappedVA=NULL;"
    clear_host_mapped_pa = "m_HostVisibleMappedPA=PHYSICAL_ADDRESS();"
    clear_host_mapped_offset = "m_HostVisibleMappedOffset=0;"
    clear_host_mapped_size = "m_HostVisibleMappedSize=0;"
    clear_owner = "m_pDxgkInterface=NULL;"
    loops = list(re.finditer(r"for\(UINTbar=0;bar<PCI_TYPE0_ADDRESSES;(?:\+\+bar|bar\+\+)\)", close))
    loop_offset = loops[0].start() if len(loops) == 2 else -1
    unmap_offset = close.find(unmap_bar, loop_offset)
    record_offset = close.find(record_failure, unmap_offset)
    failure_offset = close.find(failure_return, record_offset)
    reset_offset = close.find(reset_bar, failure_offset)
    flags_offset = close.find(clear_flags, reset_offset)
    messages_offset = close.find(clear_messages, flags_offset)
    message_trust_offset = close.find(clear_message_trust, messages_offset)
    host_bar_offset = close.find(clear_host_bar, message_trust_offset)
    host_offset_offset = close.find(clear_host_offset, host_bar_offset)
    host_size_offset = close.find(clear_host_size, host_offset_offset)
    host_mapped_va_offset = close.find(clear_host_mapped_va, host_size_offset)
    host_mapped_pa_offset = close.find(clear_host_mapped_pa, host_mapped_va_offset)
    host_mapped_offset_offset = close.find(clear_host_mapped_offset, host_mapped_pa_offset)
    host_mapped_size_offset = close.find(clear_host_mapped_size, host_mapped_offset_offset)
    owner_offset = close.find(clear_owner, host_mapped_size_offset)
    if min(
        loop_offset,
        unmap_offset,
        record_offset,
        failure_offset,
        reset_offset,
        flags_offset,
        messages_offset,
        message_trust_offset,
        host_bar_offset,
        host_offset_offset,
        host_size_offset,
        host_mapped_va_offset,
        host_mapped_pa_offset,
        host_mapped_offset_offset,
        host_mapped_size_offset,
        owner_offset,
    ) < 0 or not (
        loop_offset
        < unmap_offset
        < record_offset
        < failure_offset
        < reset_offset
        < flags_offset
        < messages_offset
        < message_trust_offset
        < host_bar_offset
        < host_offset_offset
        < host_size_offset
        < host_mapped_va_offset
        < host_mapped_pa_offset
        < host_mapped_offset_offset
        < host_mapped_size_offset
        < owner_offset
    ):
        fail("PCI close must retain interrupt ownership until every BAR unmap succeeds")
    if (
        close.count(unmap_bar) != 1
        or len(loops) != 2
        or close.count(clear_flags) != 1
        or close.count(clear_messages) != 1
        or close.count(clear_message_trust) != 1
        or close.count(clear_host_bar) != 1
        or close.count(clear_host_offset) != 1
        or close.count(clear_host_size) != 1
        or close.count(clear_host_mapped_va) != 2
        or close.count(clear_host_mapped_pa) != 2
        or close.count(clear_host_mapped_offset) != 2
        or close.count(clear_host_mapped_size) != 2
        or close.count(clear_owner) != 1
    ):
        fail("PCI close must use one full unmap pass followed by one metadata reset pass")
    if len(variable_write_offsets(close_body, "firstFailure")) != 2:
        fail("PCI close must preserve the first BAR unmap failure until it is returned")

    init = function_body("CPciResources::Init", PCI_CODE)
    init_compact = canonical_code(init)
    owner_assign = init_compact.find("m_pDxgkInterface=pDxgkInterface;")
    interrupt_loop = init_compact.find("for(ULONGi=0;i<pResList->Count;++i)", owner_assign)
    interrupt_filter = init_compact.find("if(pResDescriptor->Type!=CmResourceTypeInterrupt)", interrupt_loop)
    first_flags = init_compact.find("m_InterruptFlags=pResDescriptor->Flags;", interrupt_filter)
    mixed_guard = (
        "elseif(messageSignaled!=IsMSIEnabled())"
        "{interrupt_resources_valid=FALSE;}"
    )
    line_guard = (
        "if(!messageSignaled&&m_InterruptMessageCount!=1)"
        "{interrupt_resources_valid=FALSE;}"
    )
    mixed_guard_offset = init_compact.find(mixed_guard, first_flags)
    count_increment = init_compact.find("++m_InterruptMessageCount;", mixed_guard_offset)
    line_guard_offset = init_compact.find(line_guard, count_increment)
    publish_trust = (
        "m_InterruptMessageCountKnown=interrupt_found&&interrupt_resources_valid&&"
        "((!IsMSIEnabled()&&m_InterruptMessageCount==1)||"
        "(IsMSIEnabled()&&m_InterruptMessageCount>=2));"
    )
    known_offset = init_compact.find(publish_trust, line_guard_offset)
    config_read = init_compact.find("Status=m_pDxgkInterface->DxgkCbReadDeviceSpace", known_offset)
    success_return = init_compact.rfind("returntrue;")
    if min(
        owner_assign,
        interrupt_loop,
        interrupt_filter,
        first_flags,
        mixed_guard_offset,
        count_increment,
        line_guard_offset,
        known_offset,
        config_read,
    ) < 0 or not (
        owner_assign
        < interrupt_loop
        < interrupt_filter
        < first_flags
        < mixed_guard_offset
        < count_increment
        < line_guard_offset
        < known_offset
        < config_read
        < success_return
    ):
        fail("PCI initialization must validate and retain interrupt count knowledge before PCI operations can fail")
    failure_tail = init_compact[owner_assign:success_return]
    if failure_tail.count("returnfalse;") != 3 or "Close()" in failure_tail:
        fail("PCI initialization failures must retain interrupt and DXGK ownership for final HWClose")
    if len(variable_write_offsets(init, "m_pDxgkInterface")) != 1:
        fail("PCI initialization must acquire its DXGK owner exactly once")
    if (
        len(variable_write_offsets(init, "m_InterruptFlags")) != 1
        or len(variable_write_offsets(init, "m_InterruptMessageCount")) != 1
        or len(variable_write_offsets(init, "m_InterruptMessageCountKnown")) != 1
        or len(variable_write_offsets(PCI_SOURCE, "m_InterruptFlags")) != 2
        or len(variable_write_offsets(PCI_SOURCE, "m_InterruptMessageCount")) != 2
        or len(variable_write_offsets(PCI_SOURCE, "m_InterruptMessageCountKnown")) != 2
    ):
        fail("interrupt ownership metadata may only be acquired in Init and cleared by successful Close")

    capability_contract = (
        "structvirtio_pci_cap64capability={};",
        "capability.cap.cap_vndr==PCI_CAPABILITY_ID_VENDOR_SPECIFIC",
        "capability.cap.cfg_type==VIRTIO_PCI_CAP_SHARED_MEMORY_CFG",
        "capability.cap.id==1",
        "capability.cap.bar<PCI_TYPE0_ADDRESSES",
        "regionSize>=PAGE_SIZE",
        "regionOffset<=barSize",
        "regionSize<=barSize-regionOffset",
        "m_HostVisibleBar=capability.cap.bar;",
        "m_HostVisibleOffset=regionOffset;",
        "m_HostVisibleSize=regionSize;",
    )
    for fragment in capability_contract:
        if init_compact.count(fragment) != 1:
            fail(f"PCI initialization must discover one bounded standard host-visible region: {fragment}")
    for field in ("m_HostVisibleBar", "m_HostVisibleOffset", "m_HostVisibleSize"):
        if len(variable_write_offsets(init, field)) != 1 or len(variable_write_offsets(PCI_SOURCE, field)) != 2:
            fail(f"host-visible PCI metadata may only be acquired in Init and cleared by successful Close: {field}")

    for fragment in (
        "caseCmResourceTypeMemoryLarge:",
        "pResDescriptor->Flags&CM_RESOURCE_MEMORY_LARGE",
        "caseCM_RESOURCE_MEMORY_LARGE_40:",
        "static_cast<ULONGLONG>(pResDescriptor->u.Memory40.Length40)<<8",
        "caseCM_RESOURCE_MEMORY_LARGE_48:",
        "static_cast<ULONGLONG>(pResDescriptor->u.Memory48.Length48)<<16",
        "caseCM_RESOURCE_MEMORY_LARGE_64:",
        "static_cast<ULONGLONG>(pResDescriptor->u.Memory64.Length64)<<32",
    ):
        if init_compact.count(fragment) != 1:
            fail(f"PCI initialization must preserve each WDK large-memory resource width: {fragment}")

    pci_header = canonical_code(PCI_HEADER_CODE)
    for fragment in (
        "CPciBar(PHYSICAL_ADDRESSBasePA,ULONGLONGuSize,boolbPortSpace,boolbIoMapped)",
        "ULONGLONGGetSize()const",
        "ULONGLONGm_uSize;",
    ):
        if pci_header.count(fragment) != 1:
            fail(f"PCI BAR ownership must retain 64-bit resource lengths: {fragment}")
    get_bar_va = canonical_code(function_body("CPciBar::GetVA", PCI_CODE))
    if "m_uSize==0||m_uSize>MAXULONG" not in get_bar_va:
        fail("legacy whole-BAR mapping must reject a 4 GiB or larger resource instead of truncating it")

    map_host_visible = canonical_code(function_body("CPciResources::MapHostVisibleAddress", PCI_CODE))
    for fragment in (
        "length>MAXULONG",
        "length>m_HostVisibleSize-regionOffset",
        "CPciBar*bar=&m_Bars[m_HostVisibleBar];",
        "barSize>MAXULONG",
        "ULONGLONGmappedSize=m_HostVisibleSize-regionOffset;",
        "PVOIDmappedVA=NULL;",
        "m_pDxgkInterface->DxgkCbMapMemory(m_pDxgkInterface->DeviceHandle",
        "MmNonCached",
        "m_HostVisibleMappedVA=mappedVA;",
        "m_HostVisibleMappedPA=mappedPA;",
        "m_HostVisibleMappedOffset=regionOffset;",
        "m_HostVisibleMappedSize=mappedSize;",
        "*address=static_cast<PUCHAR>(m_HostVisibleMappedVA)+(regionOffset-m_HostVisibleMappedOffset);",
    ):
        if map_host_visible.count(fragment) != 1:
            fail(f"host-visible blob slots must share a bounded suffix mapping: {fragment}")
    unmap_host_visible = canonical_code(function_body("CPciResources::UnmapHostVisibleAddress", PCI_CODE))
    if "DxgkCbUnmapMemory" in unmap_host_visible or "GetMappedVA()" in unmap_host_visible:
        fail("host-visible blob aliases must not independently unmap the suffix mapping")

    query_host_visible = canonical_code(function_body("CPciResources::QueryHostVisibleMapping", PCI_CODE))
    query_contract = (
        "if(physicalAddress==NULL||regionOffset==NULL||size==NULL||m_HostVisibleMappedVA==NULL||"
        "m_HostVisibleMappedSize==0){returnFALSE;}"
        "*physicalAddress=m_HostVisibleMappedPA;"
        "*regionOffset=m_HostVisibleMappedOffset;"
        "*size=m_HostVisibleMappedSize;"
        "returnTRUE;"
    )
    if query_host_visible != query_contract:
        fail("host-visible mapping diagnostics must expose only the active suffix mapping")

    virtio_header = canonical_code(VIRTIO_HEADER_CODE)
    for fragment in (
        "#defineVIRTIO_PCI_CAP_SHARED_MEMORY_CFG8",
        "__u8id;",
        "__u8padding[2];",
        "structvirtio_pci_cap64{structvirtio_pci_capcap;__le32offset_hi;__le32length_hi;};",
    ):
        if virtio_header.count(fragment) != 1:
            fail(f"VirtIO PCI headers must retain the standard 64-bit shared-memory capability layout: {fragment}")

    accepted_layout = (
        "boolinterrupt_layout_accepted=m_InterruptMessageCountKnown&&"
        "(!IsMSIEnabled()||(m_InterruptMessageCount>=3&&m_InterruptMessageCount<=4));"
    )
    resource_guard = "if(bar<0||!interrupt_layout_accepted)"
    if (
        init_compact.count(mixed_guard) != 1
        or init_compact.count(line_guard) != 1
        or len(variable_write_offsets(init, "interrupt_resources_valid")) != 3
        or init_compact.count(accepted_layout) != 1
        or init_compact.count(resource_guard) != 1
    ):
        fail("PCI initialization must reject mixed, multi-line, ordinary-MSI, or unaccepted MSI-X resource shapes")

    vector_helper = canonical_code(function_body("vdev_get_msix_vector", PCI_CODE))
    vector_contract = (
        "IVioGpuPCI*pdev=static_cast<IVioGpuPCI*>(context);"
        "u16vector=VIRTIO_MSI_NO_VECTOR;"
        "if(pdev->IsMSIEnabled()){"
        "if(queue>=0){vector=(u16)(queue+1);}"
        "else{vector=VIRTIO_GPU_MSIX_CONFIG_VECTOR;}}"
        "returnvector;"
    )
    if vector_helper != vector_contract:
        fail("VirtIO vector selection must leave config and queue vectors unprogrammed for line interrupts")


def check_adapter_lifecycle() -> None:
    adapter_header = canonical_code(VIOGPU_HEADER_CODE)
    for required in (
        "mutableEX_RUNDOWN_REFm_HardwareOperations;",
        "BOOLEANm_HardwareRundownCompleted;",
        "mutablevolatileLONGm_HardwareResetState;",
    ):
        if adapter_header.count(required) != 1:
            fail(f"DOD adapter must expose one retry-safe hardware rundown field: {required}")

    start = function_body("VioGpuDod::StartDevice", VIOGPU_CODE)
    start_compact = canonical_code(start)
    allocation = "m_pHWDevice=new(NonPagedPoolNx)VioGpuAdapter(this);"
    active_blocks = [
        (body, start_offset)
        for condition, body, start_offset, _ in if_blocks(start)
        if canonical_code(condition) == "IsDriverActive()"
        and canonical_code(body).endswith("returnSTATUS_ALREADY_INITIALIZED;")
    ]
    retained_blocks = [
        start_offset
        for condition, body, start_offset, _ in if_blocks(start)
        if canonical_code(condition) in ("m_pHWDevice!=NULL", "m_pHWDevice")
        and canonical_code(body).endswith("returnSTATUS_DEVICE_NOT_READY;")
    ]
    if len(active_blocks) != 1 or "VioGpuNativeStartPreconditions" not in active_blocks[0][0]:
        fail("StartDevice must reject reentry while the retained adapter is still active")
    if len(retained_blocks) != 1 or start_compact.count(allocation) != 1:
        fail("StartDevice must reject a retained adapter before allocating its replacement")
    mode_reset = start_compact.find("RtlZeroMemory(&m_CurrentMode,sizeof(m_CurrentMode))")
    interface_copy = start_compact.find("RtlCopyMemory(&m_DxgkInterface")
    allocation_offset = start_compact.find(allocation)
    active_offset = len(canonical_code(start[: active_blocks[0][1]]))
    retained_offset = len(canonical_code(start[: retained_blocks[0]]))
    if min(mode_reset, interface_copy, allocation_offset) < 0 or not (
        active_offset < retained_offset < interface_copy < mode_reset < allocation_offset
    ):
        fail("StartDevice must reject retained ownership before replacing DXGK or mode state")

    initial_recovery = (
        "LONGstartResetState=InterlockedCompareExchange(&m_HardwareResetState,"
        "VioGpuHardwareRecovering,VioGpuHardwareActive);"
    )
    stopped_recovery = (
        "if(startResetState==VioGpuHardwareResetRequested){"
        "startResetState=InterlockedCompareExchange(&m_HardwareResetState,"
        "VioGpuHardwareRecovering,VioGpuHardwareResetRequested);}"
    )
    recovery_reject_condition = (
        "startResetState!=VioGpuHardwareActive&&startResetState!=VioGpuHardwareResetRequested"
    )
    recovery_reject_blocks = [
        (body, start_offset)
        for condition, body, start_offset, _ in if_blocks(start)
        if canonical_code(condition) == recovery_reject_condition
        and canonical_code(body).endswith("returnSTATUS_DEVICE_NOT_READY;")
    ]
    rollback_recovery = (
        "InterlockedCompareExchange(&m_HardwareResetState,startResetState,"
        "VioGpuHardwareRecovering);"
    )
    final_publish = (
        "InterlockedCompareExchange(&m_HardwareResetState,VioGpuHardwareActive,"
        "VioGpuHardwareRecovering)!=VioGpuHardwareRecovering"
    )
    reset_caller_clear = "InterlockedExchange(&m_HardwareResetCallerRva,0);"
    reset_caller_clear_offset = start_compact.find(reset_caller_clear, allocation_offset)
    final_publish_offset = start_compact.find(final_publish, allocation_offset)
    started_offset = start_compact.find("m_Flags.DriverStarted=TRUE;", final_publish_offset)
    initial_recovery_offset = start_compact.find(initial_recovery)
    stopped_recovery_offset = start_compact.find(stopped_recovery, initial_recovery_offset)
    recovery_reject_offset = (
        len(canonical_code(start[: recovery_reject_blocks[0][1]])) if len(recovery_reject_blocks) == 1 else -1
    )
    if (
        start_compact.count(initial_recovery) != 1
        or start_compact.count(stopped_recovery) != 1
        or len(recovery_reject_blocks) != 1
        or start_compact.count(rollback_recovery) != 3
        or start_compact.count(reset_caller_clear) != 1
        or start_compact.count(final_publish) != 1
        or not retained_offset < initial_recovery_offset < stopped_recovery_offset < recovery_reject_offset < interface_copy
        or not allocation_offset < reset_caller_clear_offset < final_publish_offset
        or started_offset < final_publish_offset
    ):
        fail("StartDevice must claim initial or stopped recovery, roll back to its source state, and publish only a complete adapter")

    allocation_failure_end = start.find("Status = GetRegisterInfo()")
    pre_adapter_failures = start[:allocation_failure_end]
    rollback_offsets = [
        match.start()
        for match in re.finditer(
            r"\bInterlockedCompareExchange\s*\(\s*&m_HardwareResetState\s*,\s*startResetState\s*,\s*"
            r"VioGpuHardwareRecovering\s*\)\s*;",
            pre_adapter_failures,
            re.DOTALL,
        )
    ]
    rollback_returns = []
    for offset in rollback_offsets:
        return_match = re.search(
            r"\breturn\s+(?:Status|STATUS_GRAPHICS_DRIVER_MISMATCH)\s*;",
            pre_adapter_failures[offset:],
        )
        if return_match is not None:
            rollback_returns.append(return_match.group(0))
    if len(rollback_offsets) != 3 or len(rollback_returns) != 3:
        fail("every pre-adapter StartDevice failure must roll back only its own Recovering claim")

    failed_start_cleanup = re.findall(
        r"\breturn\s+UnwindFailedStart\s*\(\s*"
        r"(?:Status|STATUS_UNSUCCESSFUL|STATUS_DEVICE_NOT_READY)\s*\)\s*;",
        start,
    )
    if len(failed_start_cleanup) != 5 or start_compact.count("UnwindFailedStart(") != 5:
        fail("every post-allocation StartDevice failure must use the shared ownership-safe unwind")
    require_order(
        start_compact,
        (
            final_publish,
            "OpenNativePassiveQueue()",
            "OpenWddmPresentTransactions()",
            "m_Flags.DriverStarted=TRUE;",
        ),
        "StartDevice must publish Active before opening initial submission and reporting the adapter started",
    )
    initial_open_failure_blocks = [
        canonical_code(body)
        for condition, body, _, _ in if_blocks(start)
        if canonical_code(condition) == "!OpenNativePassiveQueue()||!OpenWddmPresentTransactions()"
    ]
    if initial_open_failure_blocks != [
        "RequestWddmSubmissionDrainAtAnyIrql();"
        "WaitForWddmSubmissionDrain();"
        "VIOGPU_RECORD_NATIVE_START(this,VioGpuNativeStartFinalState,STATUS_DEVICE_NOT_READY,"
        "VioGpuNativeStartDetailNone);returnUnwindFailedStart(STATUS_DEVICE_NOT_READY);"
    ]:
        fail("StartDevice must close and unwind when initial submission publication cannot open")
    if len(variable_write_offsets(start, "m_pHWDevice")) != 1 or re.search(r"\bdelete\s+m_pHWDevice\s*;", start):
        fail("StartDevice must only allocate its adapter and delegate every deletion to the checked unwind")

    unwind_body = function_body("VioGpuDod::UnwindFailedStart", VIOGPU_CODE)
    unwind = canonical_code(unwind_body)
    gate = unwind.find("InterlockedExchange(&m_HardwareResetState,VioGpuHardwareResetRequested);")
    wait = unwind.find("ExWaitForRundownProtectionRelease(&m_HardwareOperations);", gate)
    complete = unwind.find("ExRundownCompleted(&m_HardwareOperations);", wait)
    mark_completed = unwind.find("m_HardwareRundownCompleted=TRUE;", complete)
    close_adapter = unwind.find("NTSTATUScloseStatus=m_pHWDevice->HWClose();", mark_completed)
    delete_adapter = unwind.find("deletem_pHWDevice;", close_adapter)
    clear_adapter = unwind.find("m_pHWDevice=NULL;", delete_adapter)
    reopen = unwind.find("ExReInitializeRundownProtection(&m_HardwareOperations);", clear_adapter)
    mark_open = unwind.find("m_HardwareRundownCompleted=FALSE;", reopen)
    return_failure = unwind.find("returnNT_SUCCESS(closeStatus)?failureStatus:closeStatus;", mark_open)
    unwind_stages = (
        gate,
        wait,
        complete,
        mark_completed,
        close_adapter,
        delete_adapter,
        clear_adapter,
        reopen,
        mark_open,
        return_failure,
    )
    if min(unwind_stages) < 0 or tuple(sorted(unwind_stages)) != unwind_stages:
        fail("failed StartDevice unwind must gate, close rundown, close and delete the adapter, then reopen")
    close_rundown_blocks = [
        canonical_code(body)
        for condition, body, _, _ in if_blocks(unwind_body)
        if canonical_code(condition) == "!m_HardwareRundownCompleted"
    ]
    expected_close_rundown = (
        "ExWaitForRundownProtectionRelease(&m_HardwareOperations);"
        "ExRundownCompleted(&m_HardwareOperations);"
        "m_HardwareRundownCompleted=TRUE;"
    )
    success_blocks = [
        canonical_code(body)
        for condition, body, _, _ in if_blocks(unwind_body)
        if is_success_condition(condition, "closeStatus")
    ]
    expected_success = (
        "deletem_pHWDevice;m_pHWDevice=NULL;"
        "ExReInitializeRundownProtection(&m_HardwareOperations);"
        "m_HardwareRundownCompleted=FALSE;"
    )
    if close_rundown_blocks != [expected_close_rundown] or success_blocks != [expected_success]:
        fail("failed StartDevice unwind must retain a completed rundown and adapter after HWClose failure")
    if (
        unwind.count("ExWaitForRundownProtectionRelease(&m_HardwareOperations);") != 1
        or unwind.count("ExRundownCompleted(&m_HardwareOperations);") != 1
        or unwind.count("ExReInitializeRundownProtection(&m_HardwareOperations);") != 1
        or len(variable_write_offsets(unwind_body, "m_HardwareRundownCompleted")) != 2
        or len(variable_write_offsets(unwind_body, "m_pHWDevice")) != 1
    ):
        fail("failed StartDevice unwind must have one balanced ownership epoch")

    constructor = canonical_code(function_body("VioGpuDod::VioGpuDod", VIOGPU_CODE))
    constructor_definition = re.findall(
        r"\bVioGpuDod\s*::\s*VioGpuDod\s*\([^{};]*\)\s*"
        r":\s*[^{};]*\bm_HardwareRundownCompleted\s*\(\s*FALSE\s*\)[^{};]*\{",
        VIOGPU_CODE,
        re.DOTALL,
    )
    initialize_rundown = constructor.find("ExInitializeRundownProtection(&m_HardwareOperations);")
    if len(constructor_definition) != 1 or constructor.count(
        "ExInitializeRundownProtection(&m_HardwareOperations);"
    ) != 1 or initialize_rundown < 0:
        fail("DOD constructor must initialize one open hardware rundown epoch")

    hardware_close = (
        "ExWaitForRundownProtectionRelease(&m_HardwareOperations);"
        "ExRundownCompleted(&m_HardwareOperations);"
        "m_HardwareRundownCompleted=TRUE;"
    )
    destructor_body = function_body("VioGpuDod::~VioGpuDod", VIOGPU_CODE)
    destructor = canonical_code(destructor_body)
    destructor_close_blocks = [
        canonical_code(body)
        for condition, body, _, _ in if_blocks(destructor_body)
        if canonical_code(condition) == "!m_HardwareRundownCompleted"
    ]
    adapter_assert = destructor.find("NT_ASSERT(m_pHWDevice==NULL);", destructor.find(hardware_close))
    if (
        destructor_close_blocks != [hardware_close]
        or destructor.count("ExWaitForRundownProtectionRelease(&m_HardwareOperations)") != 1
        or destructor.count("ExRundownCompleted(&m_HardwareOperations)") != 1
        or adapter_assert < destructor.find(hardware_close)
        or re.search(r"\bdelete\s+m_pHWDevice\s*;", destructor_body)
        or len(variable_write_offsets(destructor_body, "m_pHWDevice")) != 0
    ):
        fail("DOD destructor must close rundown, require a cleared adapter, and never bypass HWClose")

    adapter_destructor_body = function_body("VioGpuAdapter::~VioGpuAdapter", VIOGPU_CODE)
    adapter_destructor = canonical_code(adapter_destructor_body)
    native_wait = adapter_destructor.find("ExWaitForRundownProtectionRelease(&m_NativeContextReferences);")
    native_complete = adapter_destructor.find("ExRundownCompleted(&m_NativeContextReferences);", native_wait)
    native_cleanup = adapter_destructor.find("CloseResolutionEvent();", native_complete)
    if (
        min(native_wait, native_complete, native_cleanup) < 0
        or not native_wait < native_complete < native_cleanup
        or adapter_destructor.count("ExWaitForRundownProtectionRelease(&m_NativeContextReferences);") != 1
        or adapter_destructor.count("ExRundownCompleted(&m_NativeContextReferences);") != 1
    ):
        fail("adapter destructor must complete native-context rundown before releasing remaining state")

    stop_body = function_body("VioGpuDod::StopDevice", VIOGPU_CODE)
    stop = canonical_code(stop_body)
    stop_close_blocks = [
        canonical_code(body)
        for condition, body, _, _ in if_blocks(stop_body)
        if canonical_code(condition) == "!m_HardwareRundownCompleted"
    ]
    hw_close = stop.find("status=m_pHWDevice->HWClose();")
    delete_hardware = stop.find("deletem_pHWDevice;", hw_close)
    clear_hardware = stop.find("m_pHWDevice=NULL;", delete_hardware)
    clear_started = stop.find("m_Flags.DriverStarted=FALSE;", clear_hardware)
    reinitialize = stop.find("ExReInitializeRundownProtection(&m_HardwareOperations);", clear_started)
    publish_open = stop.find("m_HardwareRundownCompleted=FALSE;", reinitialize)
    stop_stages = (stop.find(hardware_close), hw_close, delete_hardware, clear_hardware, clear_started, reinitialize, publish_open)
    if stop_close_blocks != [hardware_close] or min(stop_stages) < 0 or tuple(sorted(stop_stages)) != stop_stages:
        fail("StopDevice must close hardware once and reopen only after complete adapter teardown")
    reopen_blocks = [
        canonical_code(body)
        for condition, body, _, _ in if_blocks(stop_body)
        if is_success_condition(condition, "status")
        and "ExReInitializeRundownProtection(&m_HardwareOperations)" in canonical_code(body)
    ]
    expected_reopen = (
        "ExReInitializeRundownProtection(&m_HardwareOperations);"
        "m_HardwareRundownCompleted=FALSE;"
    )
    if reopen_blocks != [expected_reopen]:
        fail("StopDevice may publish an open hardware rundown only on complete teardown success")
    if (
        stop.count("ExWaitForRundownProtectionRelease(&m_HardwareOperations)") != 1
        or stop.count("ExRundownCompleted(&m_HardwareOperations)") != 1
        or stop.count("ExReInitializeRundownProtection(&m_HardwareOperations)") != 1
        or len(variable_write_offsets(stop_body, "m_HardwareRundownCompleted")) != 2
    ):
        fail("StopDevice must retain a completed rundown across failure and skip repeated waits")
    if len(variable_write_offsets(stop_body, "m_pHWDevice")) != 1 or stop.count("deletem_pHWDevice;") != 1:
        fail("StopDevice must delete and clear the hardware adapter only on the checked success path")

    post_display_body = function_body("VioGpuDod::StopDeviceAndReleasePostDisplayOwnership", VIOGPU_CODE)
    post_display = canonical_code(post_display_body)
    acquire_hardware = post_display.find("if(!ExAcquireRundownProtection(&m_HardwareOperations))")
    snapshot_hardware = post_display.find("VioGpuAdapter*adapter=m_pHWDevice;", acquire_hardware)
    reject_unavailable = post_display.find("if(IsHardwareResetRequested()||adapter==NULL)", snapshot_hardware)
    blackout = post_display.find("adapter->BlackOutScreen(&m_CurrentMode);", reject_unavailable)
    stop_device = post_display.find("returnStopDevice();", blackout)
    if min(acquire_hardware, snapshot_hardware, reject_unavailable, blackout, stop_device) < 0 or not (
        acquire_hardware < snapshot_hardware < reject_unavailable < blackout < stop_device
    ):
        fail("post-display ownership release must hold hardware rundown across screen blackout")
    reject_blocks = [
        canonical_code(body)
        for condition, body, _, _ in if_blocks(post_display_body)
        if canonical_code(condition) == "IsHardwareResetRequested()||adapter==NULL"
    ]
    if reject_blocks != [
        "ExReleaseRundownProtection(&m_HardwareOperations);returnSTATUS_DEVICE_NOT_READY;"
    ]:
        fail("post-display ownership release must balance hardware rundown when the adapter is unavailable")
    if (
        post_display.count("ExAcquireRundownProtection(&m_HardwareOperations)") != 1
        or post_display.count("ExReleaseRundownProtection(&m_HardwareOperations);") != 2
        or post_display.count("adapter->BlackOutScreen(&m_CurrentMode);") != 1
        or "m_pHWDevice->BlackOutScreen" in post_display
    ):
        fail("post-display ownership release must use one balanced protected hardware snapshot")

    wrapper_contracts = (
        (
            "VioGpuDod::QueryNativeContextReadiness",
            # The failure arm latches why before returning; the rundown invariant is
            # unchanged because nothing here touches m_pHWDevice.
            "InterlockedExchange(&m_DodReadinessFailMask,VIOGPU_READINESS_FAIL_RUNDOWN);returnFALSE;",
            "VioGpuAdapter*adapter=m_pHWDevice;"
            "constBOOLEANresetRequested=IsHardwareResetRequested();"
            "BOOLEANready=!resetRequested&&adapter!=NULL&&"
            "adapter->QueryNativeContextReadiness(capset,capsetVersion,capsetSize,resetGeneration);"
            "if(ready&&adapterLuid!=NULL){"
            "LONG64identity=InterlockedCompareExchange64(&m_RuntimeAdapterLuid,0,0);"
            "ready=identity!=0;"
            "if(ready){RtlCopyMemory(adapterLuid,&identity,sizeof(identity));}"
            "}"
            # Attribution of a wrapper-level refusal, still inside the rundown window.
            "LONGdodMask=0;"
            "if(!ready){"
            "if(resetRequested){dodMask|=VIOGPU_READINESS_FAIL_RESET_REQUESTED;}"
            "if(adapter==NULL){dodMask|=VIOGPU_READINESS_FAIL_NO_HW_DEVICE;}"
            "}"
            "InterlockedExchange(&m_DodReadinessFailMask,dodMask);"
            "ExReleaseRundownProtection(&m_HardwareOperations);returnready;",
        ),
        (
            "VioGpuDod::CreateNativeContext",
            "returnSTATUS_DEVICE_NOT_READY;",
            "VioGpuAdapter*adapter=m_pHWDevice;"
            "NTSTATUSstatus=!IsHardwareResetRequested()&&adapter!=NULL?"
            "adapter->CreateNativeContext(context,expectedResetGeneration):STATUS_DEVICE_NOT_READY;"
            "ExReleaseRundownProtection(&m_HardwareOperations);returnstatus;",
        ),
    )
    acquire_prefix = "if(!ExAcquireRundownProtection(&m_HardwareOperations)){"
    for wrapper_name, failure, protected_tail in wrapper_contracts:
        wrapper = canonical_code(function_body(wrapper_name, VIOGPU_CODE))
        expected = acquire_prefix + failure + "}" + protected_tail
        if wrapper_name == "VioGpuDod::QueryNativeContextReadiness":
            expected = "if(adapterLuid!=NULL){RtlZeroMemory(adapterLuid,sizeof(*adapterLuid));}" + expected
        if wrapper != expected:
            fail(f"{wrapper_name} must hold hardware rundown across every m_pHWDevice use")

    destroy_wrapper = canonical_code(function_body("VioGpuDod::DestroyNativeContext", VIOGPU_CODE))
    expected_destroy_wrapper = (
        "if(released==NULL){returnSTATUS_INVALID_PARAMETER;}"
        "*released=FALSE;"
        + acquire_prefix
        + "returnSTATUS_DEVICE_NOT_READY;}"
        "VioGpuAdapter*adapter=m_pHWDevice;"
        "NTSTATUSstatus=!IsHardwareResetRequested()&&adapter!=NULL?"
        "adapter->DestroyNativeContext(context,released):STATUS_DEVICE_NOT_READY;"
        "ExReleaseRundownProtection(&m_HardwareOperations);returnstatus;"
    )
    if destroy_wrapper != expected_destroy_wrapper:
        fail("DestroyNativeContext must initialize release state and hold hardware rundown across adapter use")

    hw_close_body = function_body("VioGpuAdapter::HWClose", VIOGPU_CODE)
    hw_close = canonical_code(hw_close_body)
    transport_stop = hw_close.find("NTSTATUSstatus=StopNativeContextTransport();")
    final_gate = hw_close.find("InterlockedExchange(&m_InterruptDispatchEnabled,FALSE);", transport_stop)
    final_barrier = hw_close.find("status=SynchronizeInterruptMessages();", final_gate)
    final_drain = hw_close.find("KeFlushQueuedDpcs();", final_barrier)
    pci_close = hw_close.find("status=m_PciResources.Close();", final_drain)
    close_return = hw_close.find("returnstatus;", pci_close)
    if min(transport_stop, final_gate, final_barrier, final_drain, pci_close, close_return) < 0 or not (
        transport_stop < final_gate < final_barrier < final_drain < pci_close < close_return
    ):
        fail("HWClose must stop transport, gate ISR work, synchronize all messages, drain DPCs, then close PCI")
    success_blocks = [
        canonical_code(body)
        for condition, body, _, _ in if_blocks(hw_close_body)
        if is_success_condition(condition, "status")
    ]
    if success_blocks != [
        "InterlockedExchange(&m_InterruptDispatchEnabled,FALSE);status=SynchronizeInterruptMessages();",
        "KeFlushQueuedDpcs();status=m_PciResources.Close();",
    ]:
        fail("HWClose final interrupt barrier and PCI close must be success-gated without transport-state shortcuts")
    if any(fragment in hw_close for fragment in ("m_NativeContextState", "m_bVirtioInitialized", "m_bQueuesInitialized")):
        fail("HWClose final interrupt barrier must also cover Offline and partial-init transport state")
    if len(variable_write_offsets(hw_close_body, "status")) != 3:
        fail("HWClose must preserve the first teardown, barrier, or PCI-close failure")

    destructor = canonical_code(function_body("VioGpuAdapter::~VioGpuAdapter", VIOGPU_CODE))
    destructor_stop = destructor.find("NTSTATUSstatus=StopNativeContextTransport();")
    destructor_failure = destructor.find("if(!NT_SUCCESS(status)){DbgPrintEx(", destructor_stop)
    destructor_assert = destructor.find("NT_ASSERT(NT_SUCCESS(status));", destructor_failure)
    if min(destructor_stop, destructor_failure, destructor_assert) < 0 or not (
        destructor_stop < destructor_failure < destructor_assert
    ):
        fail("adapter destructor must execute transport teardown and consume failures in release builds")

    transport_close = function_body("VioGpuAdapter::StopNativeContextTransportLocked", VIOGPU_CODE)
    if method_call_offsets(transport_close, aliases_of(transport_close, "m_PciResources"), "Close"):
        fail("restartable D-state transport teardown must preserve PCI resources")

    power = function_body("VioGpuDod::SetPowerState", VIOGPU_CODE)
    power_compact = canonical_code(power)
    transition = "Status=m_pHWDevice->SetPowerState(&m_DeviceInfo,DevicePowerState,&m_CurrentMode);"
    reset_claim = (
        "LONGresetState=InterlockedCompareExchange(&m_HardwareResetState,"
        "VioGpuHardwareRecovering,VioGpuHardwareResetRequested);"
    )
    reset_consume = "if(resetState==VioGpuHardwareResetRequested)"
    reset_flag = "resetRecovery=TRUE;"
    reset_drain = "RequestWddmSubmissionDrainAtAnyIrql();"
    reset_wait = "if(!WaitForWddmSubmissionDrain())"
    reset_adapter = (
        "Status=m_pHWDevice->SetPowerState(&m_DeviceInfo,PowerDeviceD3,&m_CurrentMode);"
        "if(!NT_SUCCESS(Status)){"
        "InterlockedCompareExchange(&m_HardwareResetState,VioGpuHardwareResetRequested,"
        "VioGpuHardwareRecovering);returnStatus;}"
    )
    reset_reject = "elseif(resetState!=VioGpuHardwareActive){returnSTATUS_DEVICE_NOT_READY;}"
    reset_failure = (
        "if(!NT_SUCCESS(Status)&&resetRecovery){"
        "InterlockedCompareExchange(&m_HardwareResetState,VioGpuHardwareResetRequested,"
        "VioGpuHardwareRecovering);}"
    )
    d_state_failure = (
        "if(!NT_SUCCESS(Status)&&(DevicePowerState==PowerDeviceD1||"
        "DevicePowerState==PowerDeviceD2||DevicePowerState==PowerDeviceD3)){"
        "RequestHardwareResetAtAnyIrql();}"
    )
    reset_publish = (
        "if(InterlockedCompareExchange(&m_HardwareResetState,VioGpuHardwareActive,"
        "VioGpuHardwareRecovering)!=VioGpuHardwareRecovering){returnSTATUS_DEVICE_NOT_READY;}"
    )
    active_recheck = (
        "elseif(InterlockedCompareExchange(&m_HardwareResetState,VioGpuHardwareActive,"
        "VioGpuHardwareActive)!=VioGpuHardwareActive){returnSTATUS_DEVICE_NOT_READY;}"
    )
    reset_claim_offset = power_compact.find(reset_claim)
    reset_consume_offset = power_compact.find(reset_consume, reset_claim_offset)
    reset_flag_offset = power_compact.find(reset_flag, reset_consume_offset)
    reset_drain_offset = power_compact.find(reset_drain, reset_flag_offset)
    reset_wait_offset = power_compact.find(reset_wait, reset_drain_offset)
    reset_adapter_offset = power_compact.find(reset_adapter, reset_wait_offset)
    reset_reject_offset = power_compact.find(reset_reject, reset_adapter_offset)
    transition_offset = power_compact.find(transition, reset_reject_offset)
    reset_failure_offset = power_compact.find(reset_failure, transition_offset)
    d_state_failure_offset = power_compact.find(d_state_failure, reset_failure_offset)
    reset_caller_clear_offset = power_compact.find(reset_caller_clear, d_state_failure_offset)
    reset_publish_offset = power_compact.find(reset_publish, reset_caller_clear_offset)
    active_recheck_offset = power_compact.find(active_recheck, reset_publish_offset)
    if min(
        reset_claim_offset,
        reset_consume_offset,
        reset_flag_offset,
        reset_drain_offset,
        reset_wait_offset,
        reset_adapter_offset,
        reset_reject_offset,
        transition_offset,
        reset_failure_offset,
        d_state_failure_offset,
        reset_caller_clear_offset,
        reset_publish_offset,
        active_recheck_offset,
    ) < 0 or not (
        reset_claim_offset
        < reset_consume_offset
        < reset_flag_offset
        < reset_drain_offset
        < reset_wait_offset
        < reset_adapter_offset
        < reset_reject_offset
        < transition_offset
        < reset_failure_offset
        < d_state_failure_offset
        < reset_caller_clear_offset
        < reset_publish_offset
        < active_recheck_offset
    ):
        fail("power transitions must fail closed before D0 rebuild publishes the Active reset epoch")
    if (
        power_compact.count("BOOLEANresetRecovery=FALSE;") != 1
        or power_compact.count(reset_caller_clear) != 1
        or power_compact.count("InterlockedCompareExchange(&m_HardwareResetState") != 7
        or "m_pHWDevice->ResetDevice();" in power_compact
        or "InterlockedExchange(&m_HardwareResetState" in power_compact
    ):
        fail("D0 reset recovery must use checked teardown and seven three-state CAS operations without re-requesting reset")

    publish_blocks = [
        (body, start_offset, end_offset)
        for condition, body, start_offset, end_offset in if_blocks(power)
        if is_success_condition(condition, "Status")
        and canonical_code(body) == "m_AdapterPowerState=DevicePowerState;"
    ]
    if power_compact.count(transition) != 1 or len(publish_blocks) != 1:
        fail("adapter power state must be published only after the hardware transition succeeds")
    publish_offset = len(canonical_code(power[: publish_blocks[0][1]]))
    if power_compact.find(transition) > publish_offset:
        fail("adapter power state publication must follow the hardware transition")
    publish_assignments = list(re.finditer(r"\bm_AdapterPowerState\s*=\s*DevicePowerState\s*;", power))
    if len(publish_assignments) != 1 or len(variable_write_offsets(power, "m_AdapterPowerState")) != 1:
        fail("adapter power state must have one success-gated publication")
    if re.search(r"&\s*m_AdapterPowerState\b", power):
        fail("adapter power state storage must not be exposed for publication through an alias")

    remove = function_body("VioGpuDodRemoveDevice", DOD_DRIVER_CODE)
    if len(re.findall(r"\bpVioGpuDod\s*->\s*StopDevice\s*\(\s*\)", remove)) != 1:
        fail("RemoveDevice must stop the adapter exactly once before deletion")
    if len(re.findall(r"\bdelete\s+pVioGpuDod\s*;", remove)) != 1:
        fail("RemoveDevice must delete the adapter exactly once")
    stop_call = re.search(r"\bNTSTATUS\s+status\s*=\s*pVioGpuDod\s*->\s*StopDevice\s*\(\s*\)\s*;", remove)
    remove_failure = [
        (body, start_offset, end_offset)
        for condition, body, start_offset, end_offset in if_blocks(remove)
        if is_failure_condition(condition, "status") and "returnstatus;" in canonical_code(body)
    ]
    delete_offset = re.search(r"\bdelete\s+pVioGpuDod\s*;", remove)
    if (
        stop_call is None
        or len(remove_failure) != 1
        or delete_offset is None
        or not stop_call.end() <= remove_failure[0][1] < remove_failure[0][2] < delete_offset.start()
    ):
        fail("RemoveDevice must retain the complete adapter when transport teardown fails")
    if re.search(r"\bdelete\b|->\s*~\s*VioGpuDod\s*\(", remove_failure[0][0]):
        fail("RemoveDevice failure path must not delete the retained adapter through any alias")
    if re.search(r"\bExFreePool(?:WithTag)?\s*\(", remove):
        fail("RemoveDevice must not bypass adapter destructors with pool deallocation")


def check_worker_thread_lifetime() -> None:
    start = canonical_code(function_body("VioGpuAdapter::StartWorkThread", VIOGPU_CODE))
    stop = canonical_code(function_body("VioGpuAdapter::StopWorkThread", VIOGPU_CODE))

    retained_handle = "m_WorkThreadHandle=threadHandle;"
    typed_start_reference = (
        "status=ObReferenceObjectByHandle(threadHandle,SYNCHRONIZE,*PsThreadType,KernelMode,"
        "reinterpret_cast<PVOID*>(&workThread),NULL);"
    )
    reference_failure = (
        "if(!NT_SUCCESS(status)){m_bStopWorkThread=TRUE;"
        "KeSetEvent(&m_ConfigUpdateEvent,IO_NO_INCREMENT,FALSE);"
    )
    retained_offset = start.find(retained_handle)
    reference_offset = start.find(typed_start_reference, retained_offset)
    failure_offset = start.find(reference_failure, reference_offset)
    if start.count(retained_handle) != 1 or min(retained_offset, reference_offset, failure_offset) < 0:
        fail("worker start must retain its handle and acquire a typed thread-object reference")

    typed_fallback_reference = (
        "if(m_pWorkThread==NULL){PETHREADworkThread=NULL;"
        "status=ObReferenceObjectByHandle(m_WorkThreadHandle,SYNCHRONIZE,*PsThreadType,KernelMode,"
        "reinterpret_cast<PVOID*>(&workThread),NULL);"
    )
    publish_reference = "m_pWorkThread=workThread;"
    object_wait = (
        "status=KeWaitForSingleObject(m_pWorkThread,Executive,KernelMode,FALSE,&timeout);"
    )
    failure_return = "if(status!=STATUS_SUCCESS){"
    dereference = "ObDereferenceObject(m_pWorkThread);"
    handle_close = "ZwClose(m_WorkThreadHandle);"
    fallback_offset = stop.find(typed_fallback_reference)
    publish_offset = stop.find(publish_reference, fallback_offset)
    object_wait_offset = stop.find(object_wait, publish_offset)
    failure_offset = stop.find(failure_return, object_wait_offset)
    dereference_offset = stop.find(dereference, failure_offset)
    close_offset = stop.find(handle_close, dereference_offset)
    if min(fallback_offset, publish_offset, object_wait_offset, failure_offset, dereference_offset, close_offset) < 0 or not (
        fallback_offset < publish_offset < object_wait_offset < failure_offset < dereference_offset < close_offset
    ):
        fail("worker stop must retain a typed thread reference through termination before releasing owners")
    if "ZwWaitForSingleObject" in VIOGPU_CODE or "m_WorkThreadExited" in VIOGPU_SOURCE + VIOGPU_HEADER_SOURCE:
        fail("worker teardown must wait on the thread dispatcher object, not a handle or pre-termination event")


def check_project_safety(root: ET.Element) -> None:
    definitions = [
        token.strip()
        for element in root.findall(".//msbuild:PreprocessorDefinitions", NAMESPACE)
        for token in (element.text or "").split(";")
        if token.strip()
    ]
    for required in (
        "VIOGPU_NATIVE_CONTEXT=1",
        "VIOGPU_EXTERNAL_DRIVER_ENTRY=1",
    ):
        if definitions.count(required) != 1:
            fail(f"project must define {required} exactly once")

    test_definition_groups = [
        element
        for element in root.findall(".//msbuild:ItemDefinitionGroup", NAMESPACE)
        if element.attrib.get("Condition") == "'$(VIOGPU_WDDM_TEST_IMPLEMENTATIONS)'=='1'"
    ]
    if len(test_definition_groups) != 1:
        fail("project must contain exactly one opt-in WDDM test implementation property group")
    test_definitions = [
        (element.text or "")
        for element in test_definition_groups[0].findall(
            "msbuild:ClCompile/msbuild:PreprocessorDefinitions", NAMESPACE
        )
    ]
    if len(test_definitions) != 1 or "VIOGPU_WDDM_TEST_IMPLEMENTATIONS=1" not in test_definitions[0].split(";"):
        fail("opt-in WDDM test implementation property group must define its macro exactly once")

    expected_interface = "DXGKDDI_INTERFACE_VERSION=$(VioGpuDdiInterface)"
    interface_definitions = [
        definition for definition in definitions if definition.startswith("DXGKDDI_INTERFACE_VERSION=")
    ]
    if interface_definitions != [expected_interface]:
        fail(f"project must fix the interface version only as {expected_interface}")
    interfaces = root.findall(".//msbuild:VioGpuDdiInterface", NAMESPACE)
    if [(element.attrib.get("Condition"), element.text) for element in interfaces] != [
        (None, "DXGKDDI_INTERFACE_VERSION_WDDM2_0"),
        ("'$(VIOGPU_ADVANCED_COLOR)'=='1'", "DXGKDDI_INTERFACE_VERSION_WDDM2_3"),
    ]:
        fail("WDDM2.0 must remain the default and2.3 must require the explicit Advanced Color build property")

    static_asserts = re.findall(
        r"\bstatic_assert\s*\(\s*DXGKDDI_INTERFACE_VERSION\s*==\s*"
        r"DXGKDDI_INTERFACE_VERSION_WDDM2_0\s*\|\|\s*"
        r"DXGKDDI_INTERFACE_VERSION\s*==\s*DXGKDDI_INTERFACE_VERSION_WDDM2_3\s*,",
        DRIVER_CODE,
    )
    if len(static_asserts) != 1:
        fail("driver_entry.cpp must assert the WDDM2 physical-engine declaration surface exactly once")

    sign_modes = [
        (element.text or "").strip() for element in root.findall(".//msbuild:SignMode", NAMESPACE)
    ]
    if not sign_modes or any(sign_mode != "Off" for sign_mode in sign_modes):
        fail(f"driver build must remain unsigned before package signing; found SignMode: {sign_modes or ['none']}")

    adjust_inf = [
        (element.text or "").strip()
        for element in root.findall(".//msbuild:Feature_AdjustInf", NAMESPACE)
    ]
    if adjust_inf != ["true"]:
        fail("full-miniport project must enable WDK INF token substitution")

    inf_arch = [
        (element.text or "").strip()
        for element in root.findall(".//msbuild:InfArch", NAMESPACE)
    ]
    if inf_arch != ["$(TargetArch).10.0...22621"]:
        fail("full-miniport project must keep the Win11 22621 InfArch decoration")

    optimize_references = [
        (element.text or "").strip()
        for element in root.findall(".//msbuild:Link/msbuild:OptimizeReferences", NAMESPACE)
    ]
    if optimize_references != ["true"]:
        fail("registered full-miniport project must enable reference optimization")

    forced_symbols = [
        (element.text or "").strip()
        for element in root.findall(".//msbuild:Link/msbuild:ForceSymbolReferences", NAMESPACE)
    ]
    if forced_symbols:
        fail("registered full-miniport project must not force-link an unreachable registration helper")

    generate_map_files = [
        (element.text or "").strip()
        for element in root.findall(".//msbuild:Link/msbuild:GenerateMapFile", NAMESPACE)
    ]
    if generate_map_files != ["true"]:
        fail("full-miniport project must generate one linker map for provenance evidence")

    map_file_names = [
        (element.text or "").strip()
        for element in root.findall(".//msbuild:Link/msbuild:MapFileName", NAMESPACE)
    ]
    if map_file_names != [r"$(OutDir)$(TargetName).map"]:
        fail("full-miniport project must emit its linker map beside the driver")

    target_names = [
        (element.text or "").strip()
        for element in root.findall(".//msbuild:TargetName", NAMESPACE)
    ]
    if target_names != ["viogpuwddm"]:
        fail("the Native Context composition target must retain its non-DOD viogpuwddm name")

    driver_items = [
        element
        for element in root.findall(".//msbuild:ClCompile[@Include]", NAMESPACE)
        if element.attrib["Include"].replace("\\", "/").endswith("/viogpudo/driver.cpp")
    ]
    if len(driver_items) != 1:
        fail("full-miniport project must contain exactly one inherited viogpudo driver.cpp input")

    non_owner_templates = driver_items[0].findall(
        "msbuild:WppGenerateUsingTemplateFile", NAMESPACE
    )
    expected_template = r"{$(MSBuildProjectDirectory)\wpp-non-owner.tpl}*.tmh"
    if [element.text for element in non_owner_templates] != [expected_template]:
        fail("inherited driver.cpp must use the project-local WPP non-owner template")

    if not WPP_NON_OWNER_TEMPLATE.is_file():
        fail("project-local WPP non-owner template is missing")
    expected_template_source = (
        "`INCLUDE km-header.tpl`\n"
        "`INCLUDE control.tpl`\n"
        "`INCLUDE tracemacro.tpl`\n"
    )
    if WPP_NON_OWNER_TEMPLATE.read_text(encoding="utf-8") != expected_template_source:
        fail("WPP non-owner template must contain only declarations, control data, and trace macros")

    template_inputs = [
        element.attrib.get("Include", "").replace("\\", "/")
        for element in root.findall(".//msbuild:None[@Include]", NAMESPACE)
    ]
    if template_inputs.count("wpp-non-owner.tpl") != 1:
        fail("full-miniport project must track the WPP non-owner template exactly once")

    inf_inputs = [
        element.attrib.get("Include", "").replace("\\", "/")
        for element in root.findall(".//msbuild:Inf[@Include]", NAMESPACE)
    ]
    if inf_inputs != ["viogpuwddm.inx"]:
        fail("full-miniport project must contain exactly the ARM64 viogpuwddm INX input")

    package_inputs = [
        element.attrib.get("Include", "")
        for element in root.findall(".//msbuild:FilesToPackage[@Include]", NAMESPACE)
    ]
    if package_inputs != ["$(TargetPath)", "$(OutDir)viogpud3d.dll"]:
        fail("full-miniport project must package its linked SYS and ARM64 D3D UMD DLL")

    output_dirs = [
        (element.text or "").strip()
        for element in root.findall(".//msbuild:OutDir", NAMESPACE)
    ]
    if output_dirs != ["objfre_win11_arm64\\arm64\\"]:
        fail(f"full-miniport project must use the product ARM64 output directory: {output_dirs or ['none']}")


def check_installation_contract() -> None:
    if not INF_TEMPLATE.is_file():
        fail("full-miniport ARM64 INX is missing")
    source = INF_TEMPLATE.read_text(encoding="utf-8")
    compact = canonical_code(source)
    required = (
        'Signature="$WindowsNT$"',
        "Class=Display",
        "ClassGuid={4d36e968-e325-11ce-bfc1-08002be10318}",
        "DriverVer=08/22/2026,0.1.0.0",
        "CatalogFile=viogpuwddm.cat",
        "viogpud3d.dll=1,,",
        "%DroidVM%=VioGpuWddm,NT$ARCH$",
        "%VioGpuWddm.DeviceDesc%=VioGpuWddm_Install,PCI\\VEN_1AF4&DEV_1050",
        "Include=msdv.inf",
        "FeatureScore=F8",
        "viogpud3d.dll,,,2",
        "DelReg=VioGpuWddm_RetiredDeviceSettings",
        "[VioGpuWddm_RetiredDeviceSettings]HKR,,RequireRestrictedDma",
        "AddService=VioGpuWddm,%SPSVCINST_ASSOCSERVICE%,VioGpuWddm_Service,VioGpuWddm_EventLog",
        "ServiceBinary=%INX_PLATFORM_DRIVERS_DIR%\\viogpuwddm.sys",
        "AddReg=VioGpuWddm_ServiceSettings",
        "[VioGpuWddm_ServiceSettings]HKR,Parameters,RenderOnly,%REG_DWORD%,0",
        "MSISupported,%REG_DWORD%,1",
        "MessageNumberLimit,%REG_DWORD%,4",
        'UserModeDriverName,%REG_MULTI_SZ%,"%13%\\viogpud3d.dll",'
        '"%13%\\viogpud3d.dll","%13%\\viogpud3d.dll"',
        "InstalledDisplayDrivers,%REG_MULTI_SZ%,viogpud3d,viogpud3d,viogpud3d",
        "REG_MULTI_SZ=0x00010000",
    )
    for fragment in required:
        if compact.count(fragment) != 1:
            fail(f"full-miniport INX must contain exactly one installation contract fragment: {fragment}")
    # The shipped default enables the display path: the goal is a VioGPU that
    # both scans out and renders, and the registration-time switch plus the
    # device value still allow a render-only install. Both values must agree,
    # or DriverCaps and the VidPn topology describe different adapters.
    render_only_defaults = re.findall(
        r"(?im)^HKR\s*,\s*(?:Parameters)?\s*,\s*RenderOnly\s*,\s*%REG_DWORD%\s*,\s*(0|1)\s*$",
        source,
    )
    if len(render_only_defaults) != 2 or len(set(render_only_defaults)) != 1:
        fail("full-miniport INX must give the service and device RenderOnly values the same default")
    device_section = re.search(
        r"(?ims)^\[VioGpuWddm_DeviceSettings\]\s*$([\s\S]*?)(?=^\[|\Z)", source
    )
    if device_section is None or len(
        re.findall(r"(?im)^HKR\s*,\s*,\s*RenderOnly\b", device_section.group(1))
    ) != 1:
        fail("device settings must contain one RenderOnly default")
    service_section = re.search(
        r"(?ims)^\[VioGpuWddm_ServiceSettings\]\s*$([\s\S]*?)(?=^\[|\Z)", source
    )
    if service_section is None or len(
        re.findall(r"(?im)^HKR\s*,\s*Parameters\s*,\s*RenderOnly\b", service_section.group(1))
    ) != 1:
        fail("service settings must contain one Parameters\\RenderOnly default")
    if re.search(r"NT\$ARCH\$\.\d+\.\d+\.\.\.\d+", source):
        fail("full-miniport INX must leave TargetOSVersion decoration to InfArch")
    if re.search(r"(?i)nt(?:amd64|x86)|viogpudo\.sys", source):
        fail("full-miniport INX must remain ARM64-tokenized and independent of the display-only binary")
    if re.search(r"(?i)HKR\s*,\s*,\s*RequireRestrictedDma\s*,", source):
        fail("full-miniport INX must delete, never configure, the retired restricted-DMA value")
    if re.search(r"(?i)UserModeDriverNameWow|OpenAdapter12", source):
        fail("ARM64-only legacy package must not claim WoW64 or D3D12 UMD support")


ADVANCED_COLOR_DDI_PATH = PROJECT_DIR / "advanced_color_ddi.inc"
SHARED_DISPLAY_COLOR_PATH = (PROJECT_DIR.parent / "shared" / "viogpu_display_color.h").resolve()
ADVANCED_COLOR_IF = re.compile(
    r"#\s*if\s*\(\s*DXGKDDI_INTERFACE_VERSION\s*>=\s*DXGKDDI_INTERFACE_VERSION_WDDM2_3\s*\)\s*$")
ADVANCED_COLOR_IF_AND = re.compile(
    r"#\s*if\s*\(\s*DXGKDDI_INTERFACE_VERSION\s*>=\s*DXGKDDI_INTERFACE_VERSION_WDDM2_3\s*\)\s*&&")


STRIPPED_SOURCE_CACHE: dict[str, str] = {}


def interface_view(code: str, advanced: bool) -> str:
    """Blank the branches one DDI interface selection excludes.

    Only the WDDM2.3 Advanced Color selector is evaluated. Every other
    conditional keeps all of its branches, so an absence requirement on the
    default view can only err toward failing, never toward passing.
    """
    lines = code.split("\n")
    stack: list[tuple[Optional[bool], bool]] = []
    active = True
    view = []
    for line in lines:
        stripped = line.strip()
        if re.match(r"#\s*if", stripped):
            if ADVANCED_COLOR_IF.match(stripped):
                value: Optional[bool] = advanced
            elif ADVANCED_COLOR_IF_AND.match(stripped):
                value = False if not advanced else None
            else:
                value = None
            stack.append((value, active))
            if value is not None:
                active = active and value
            view.append("")
            continue
        if re.match(r"#\s*elif", stripped):
            if stack and stack[-1][0] is not None:
                return "#elif-after-advanced-color-selector"
            view.append("")
            continue
        if re.match(r"#\s*else", stripped):
            if stack and stack[-1][0] is not None:
                active = stack[-1][1] and not stack[-1][0]
            view.append("")
            continue
        if re.match(r"#\s*endif", stripped):
            if stack:
                active = stack.pop()[1]
            view.append("")
            continue
        view.append(line if active else "")
    return "\n".join(view)


def advanced_color_violations(sources: dict[str, str]) -> list[str]:
    """Return every broken default-build or HDR-admission requirement.

    sources maps viogpudo.cpp, viogpudo.h, wddmddi.cpp, driver_entry.cpp,
    advanced_color_ddi.inc, viogpu_display_color.h and viogpuwddm.vcxproj to
    their text. Comments and literals are stripped here.
    """
    violations: list[str] = []
    code = {name: STRIPPED_SOURCE_CACHE.setdefault(text, strip_cpp_comments_and_literals(text))
            if text not in STRIPPED_SOURCE_CACHE else STRIPPED_SOURCE_CACHE[text]
            for name, text in sources.items() if not name.endswith(".vcxproj")}

    def body(name: str, text: str) -> str:
        try:
            return canonical_code(function_body(name, text))
        except SystemExit:
            violations.append(f"missing definition {name}")
            return ""

    def need(fragment: str, text: str, message: str) -> None:
        if fragment not in text:
            violations.append(f"{message}: {fragment}")

    # Default WDDM 2.0 build: a superset of the SDR baseline, with nothing HDR
    # reachable. DVCL wrappers may exist but must have no caller.
    ten_bit = re.compile(r"\bD3DDDIFMT_A2(?:B10G10R10|R10G10B10)\b")
    dvcl_calls = re.compile(r"\b(?:QueryDisplayColor|SetResourceColor|SetTargetTransform|PresentColorResource)\s*\(")
    wrappers = ("VioGpuDod::QueryDisplayColor", "VioGpuDod::SetTargetTransform", "VioGpuDod::SetResourceColor",
                "VioGpuDod::PresentColorResource", "VioGpuAdapter::SetTargetTransform",
                "VioGpuAdapter::SetResourceColor", "VioGpuAdapter::PresentColorResource")
    for name in ("viogpudo.cpp", "wddmddi.cpp", "driver_entry.cpp"):
        default = interface_view(code[name], advanced=False)
        if ten_bit.search(default):
            violations.append(f"default WDDM2.0 {name} references a ten-bit format")
        if name == "viogpudo.cpp":
            for wrapper in wrappers:
                try:
                    _, start, end = function_body_span(wrapper, default)
                    signature = default.rfind(wrapper, 0, start)
                    default = default[:signature] + default[end + 1:]
                except SystemExit:
                    violations.append(f"missing default DVCL wrapper {wrapper}")
        if dvcl_calls.search(default):
            violations.append(f"default WDDM2.0 {name} issues a DVCL display color command")
        for token in ("RequestColorConnectionRefresh", "RefreshColorConnection", "ColorTransformCaps", "DXGKDDI_WDDMv2_3",
                      "VioGpuWddmUpdateMonitorLinkInfo", "VioGpuWddmDisplayDetectControl", "VioGpuWddmQueryConnectionChange",
                      "DXGKQAITYPE_QUERYCOLORIMETRYOVERRIDES", "advanced_color_ddi", "VioGpuWddmSetTimingsFromVidPn",
                      "VioGpuWddmSetTargetGamma", "VioGpuWddmSetVidPnSourceAddressMpo3",
                      "DXGKDDI_INTERFACE_VERSION_WDDM2_3;"):
            if token in default:
                violations.append(f"default WDDM2.0 {name} exposes {token}")
    dod_default = interface_view(code["viogpudo.cpp"], advanced=False)
    relations_default = body("VioGpuDod::QueryChildRelations", dod_default)
    need("constVioGpuChildDescriptordescriptor=VioGpuChildDescriptorFor(m_ChildDescriptorMode);", relations_default,
         "default WDDM2.0 child must come from the selected descriptor")
    need("constD3DDDIFORMATstorageFormat=pCurrentMode->DispInfo.ColorFormat;",
         body("VioGpuDod::SetSourceModeAndPath", dod_default),
         "default WDDM2.0 mode set must preserve framebuffer storage")
    if not body("ColorFormat", dod_default).endswith("returnVIRTIO_GPU_FORMAT_B8G8R8A8_UNORM;"):
        violations.append("default WDDM2.0 framebuffer format fallback must be unchanged")
    ddi_default = interface_view(code["wddmddi.cpp"], advanced=False)

    def exact_body(name: str, parameters: str, text: str) -> str:
        try:
            return canonical_code(function_body_with_parameters(name, parameters, text))
        except SystemExit:
            violations.append(f"missing definition {name}({parameters})")
            return ""

    if exact_body("IsHighPrecisionSurfaceFormat", "D3DDDIFORMAT format", ddi_default) != "(void)format;returnFALSE;":
        violations.append("default WDDM2.0 build must refuse ten-bit surfaces")
    entry_default = canonical_code(interface_view(code["driver_entry.cpp"], advanced=False))
    if entry_default.count("initialData->Version=DXGKDDI_INTERFACE_VERSION_WDDM2_0;") != 1:
        violations.append("default registration must remain exactly WDDM2.0")

    # Both builds: legacy Present never reinterprets ten-bit pixels.
    geometry = code["wddmddi.cpp"]
    geometry = canonical_code(geometry[geometry.find("BOOLEAN ValidatePresentGeometry("):])
    need("!IsPresentFormatPairSupported(source->Format,destination->Format)", geometry[:geometry.find("}")],
         "Present must validate the format pair")
    need("if(IsHighPrecisionSurfaceFormat(source)||IsHighPrecisionSurfaceFormat(destination)){returnsource==destination;}",
         exact_body("IsPresentFormatPairSupported", "D3DDDIFORMAT source, D3DDDIFORMAT destination", code["wddmddi.cpp"]),
         "ten-bit Present must be an exact same-format copy")

    # Advanced Color candidate: every HDR exposure requires negotiated PQ.
    dod = interface_view(code["viogpudo.cpp"], advanced=True)
    header = interface_view(code["viogpudo.h"], advanced=True)
    acdi = canonical_code(code["advanced_color_ddi.inc"])
    need("result&&caps->generation!=0&&(caps->usable_hdr_types&VIOGPU_DISPLAY_COLOR_PQ)?1:0",
         body("VioGpuDod::QueryDisplayColor", dod), "HDR mode availability must require usable PQ")
    available = body("IsNativeHdrModeAvailable", header)
    for fragment in ("!IsHardwareResetRequested()", "m_ColorMonitorConnected", "m_ColorModeAvailable",
                     "==QueryNativeFenceEpoch()"):
        need(fragment, available, "native HDR availability must be current and negotiated")
    need("volatileLONGm_ColorMonitorConnected=1;", canonical_code(header),
         "the SDR monitor must be connected before the first DVCL refresh")
    # The default build stops at formatCount=2; the canonical FP16 mode is a
    # separate, admission-gated step inside the same branch.
    need("if(QueryDisplayColor(&colorCaps)&&IsNativeHdrModeAvailable()){formatCount=2;",
         body("VioGpuDod::AddSingleSourceMode", dod), "ten-bit source modes must require native HDR")
    need("VioGpuIsHighPrecisionSourceFormat(pSourceMode->Format.Graphics.PixelFormat)&&IsNativeHdrModeAvailable()",
         body("VioGpuDod::IsVidPnSourceModeFieldsValid", dod),
         "high-precision source validation must require native HDR")
    # The canonical FP16 mode and the monitor link claim share one gate, so the
    # mode can never be offered on a link that does not advertise it.
    # The monitor's own claim is what Windows reads, so the CTA-861 HDR
    # descriptor exists exactly while the same scanout gate holds.
    need("VioGpuScRgbScanoutAdmitted(&caps,TRUE)", body("VioGpuAdapter::RefreshHdrEdid", dod),
         "the HDR monitor descriptor must require an admitted scRGB scanout")
    # The monitor mode is the last gate dxgkrnl checks before composing a VidPn:
    # an 8-bit sRGB monitor mode makes an Advanced Color path uncomposable, and
    # dxgkrnl then commits an empty topology instead of asking for one.
    monitor_mode = body("VioGpuDod::AddSingleMonitorMode", dod)
    # Eight bits by default, and not conditional on colour admission: a ten-bit
    # dynamic range here was measured as the thing that leaves dxgkrnl with
    # nothing to commit -- but that was measured against a link that never
    # claimed HighColorSpace, because the Host never admitted PQ. It is now
    # registry-selectable so the pair can be swept on target; the default stays
    # eight, and the selector is the tested one. Every channel of every mode in
    # the set must still carry the same value, from one symbol -- describing the
    # preferred mode alone publishes the current resolution twice, two different
    # ways, which is its own failure.
    need("constUINTmonitorColorRange=MonitorColorRange();", monitor_mode,
         "the monitor source mode dynamic range must come from the registry selector")
    need("returnfound&&value>=VIOGPU_MONITOR_COLOR_RANGE_MIN&&value<=VIOGPU_MONITOR_COLOR_RANGE_MAX?value:VIOGPU_MONITOR_COLOR_RANGE_DEFAULT;",
         canonical_code(SHARED_DISPLAY_COLOR_PATH.read_text(encoding="utf-8")),
         "an out-of-range or absent monitor colour range must fall back to the default")
    if "#define VIOGPU_MONITOR_COLOR_RANGE_DEFAULT 8U" not in SHARED_DISPLAY_COLOR_PATH.read_text(encoding="utf-8"):
        violations.append("the monitor source mode dynamic range must still default to eight bits")
    if monitor_mode.count("=monitorColorRange;") != 8:
        violations.append("every monitor source mode must carry the same dynamic range")
    if "VioGpuScRgbScanoutAdmitted(&monitorCaps" in monitor_mode:
        violations.append("the monitor source mode must not vary with colour admission")
    need("pMonitorSourceMode->ColorCoeffDynamicRanges.FirstChannel=monitorColorRange;", monitor_mode,
         "an admitted HDR monitor mode must carry ten-bit dynamic range")
    need("VioGpuBuildHdrEdid(base,baseSize,m_HdrEdid,sizeof(m_HdrEdid))==VioGpuHdrEdidSize",
         body("VioGpuAdapter::RefreshHdrEdid", dod),
         "the HDR descriptor must come from the tested builder, not hand-written bytes")
    need("if(VioGpuScRgbScanoutAdmitted(&colorCaps,TRUE)&&HdrTrialSourceModes()){formatCount=3;}",
         body("VioGpuDod::AddSingleSourceMode", dod),
         "the canonical FP16 source mode must require an admitted scRGB scanout")
    # The trial mask may only subtract from what the build would claim, so each
    # of the three claims has to consult it in addition to its own gate, never
    # instead of it. A mask bit that could turn a claim *on* would make every
    # bisection with it meaningless.
    link_body = body("VioGpuWddmUpdateMonitorLinkInfo", code["advanced_color_ddi.inc"])
    need("adapter->HdrTrialLinkCaps()", link_body,
         "the monitor link claim must consult the HDR trial mask")
    need("m_pVioGpuDod->HdrTrialMonitorEdid()", body("VioGpuAdapter::RefreshHdrEdid", dod),
         "the HDR monitor descriptor must consult the HDR trial mask")
    need("VioGpuScRgbScanoutAdmitted(caps,canonicalFp16Scanout)", canonical_code(code["viogpu_display_color.h"]),
         "the link claim must use the same scRGB scanout gate as the source mode")
    need("if(IsNativeHdrModeAvailable()){pVidPnTargetModeInfo->WireFormatAndPreference.Rgb|=D3DKMDT_BITS_PER_COMPONENT_10;}",
         body("VioGpuDod::AddSingleTargetMode", dod), "ten-bit wire modes must require native HDR")
    query = body("VioGpuDod::QueryAdapterInfo", dod)
    colorimetry = query[query.find("caseDXGKQAITYPE_QUERYCOLORIMETRYOVERRIDES:"):]
    require_gate = "if(QueryDisplayColor(&caps)&&IsNativeHdrModeAvailable())"
    if require_gate not in colorimetry or colorimetry.find(require_gate) > colorimetry.find("StandardColorimetryFlags.ST2084=1;"):
        violations.append("colorimetry overrides must require native HDR before ST2084")
    # ColorTransformCaps is read once at adapter start, before any Surface can
    # admit PQ, so an admission gate here publishes zero for the adapter's life
    # while the link claim (re-queried after admission) promises wide colour.
    # The caps describe the build, so they are published statically under the
    # trial bit, with the old admission gate retained behind it for bisection.
    caps_gate = ("(HdrTrialTransformCaps()||(QueryDisplayColor(&colorCaps)&&IsNativeHdrModeAvailable()))")
    if caps_gate not in query or query.find(caps_gate) > query.find("ColorTransformCaps.Transform_3x4Matrix_HighColor=1;"):
        violations.append("color transform caps must be published statically or behind the native-HDR gate")
    storage = body("VioGpuDod::SetSourceModeAndPath", dod)
    need("VioGpuIsHighPrecisionSourceFormat(pSourceMode->Format.Graphics.PixelFormat)?pSourceMode->Format.Graphics.PixelFormat:D3DDDIFMT_X8R8G8B8;", storage,
         "candidate SDR modes must keep X8R8G8B8 framebuffer storage")
    need("pCurrentMode->DispInfo.ColorFormat=storageFormat;", storage, "mode storage must use the selected format")
    need("args->Supported=adapter->QueryDisplayColor(&caps)&&(caps.usable_hdr_types&VIOGPU_DISPLAY_COLOR_PQ)!=0&&",
         acdi, "CheckMPO3 must require usable PQ")
    need("if(!adapter->QueryDisplayColor(&caps)||!(caps.usable_hdr_types&VIOGPU_DISPLAY_COLOR_PQ)){"
         "returnVioGpuTimingPathResult(adapter,STATUS_NOT_SUPPORTED);}",
         acdi, "an HDR timing must require usable PQ")
    # The timing path is where dxgkrnl states the wire format it chose, and it
    # refuses several ways. Every refusal must leave a record, or a refusal and
    # a call that never happened read the same from outside.
    timing = body("VioGpuWddmSetTimingsFromVidPn", code["advanced_color_ddi.inc"])
    need("adapter->CountDisplayEvent(VioGpuTimingPathCalls);", timing,
         "the timing path must record that it was called")
    need("adapter->RecordDisplayValue(VioGpuTimingPathWireFormat,", timing,
         "the timing path must record the wire format it was asked for")
    # A counter that is incremented but never published is not a measurement.
    # Every timing slot needs a name in the registry publish table as well.
    publish = re.sub(r"\s+", "", sources["viogpudo.cpp"])
    for name in ("NativeTimingPathCalls", "NativeTimingPathLastStatus", "NativeTimingPathWireFormat",
                 "NativeTimingPathColorSpace", "NativeTimingPathRejects"):
        if f'L"{name}"' not in publish:
            violations.append(f"the timing path counter {name} must be published to the driver key")
    # The argument guard runs before the adapter pointer is known good, so it
    # cannot record anything; every exit after the call is recorded must.
    marker = "adapter->CountDisplayEvent(VioGpuTimingPathCalls);"
    if marker in timing and "returnSTATUS_" in timing.split(marker, 1)[1]:
        violations.append("every timing path exit after the call is recorded must go through "
                          "VioGpuTimingPathResult")
    need("if(caps.generation==0||!(caps.usable_hdr_types&VIOGPU_DISPLAY_COLOR_PQ)){returnSTATUS_NOT_SUPPORTED;}",
         acdi, "an MPO3 PQ plane must require usable PQ")
    # PreserveInherited is a request, not an option: this backend cannot keep a
    # firmware-owned scanout across the virtio device reset, and the DDI contract
    # reserves failure for bad parameters, so SetTimingsFromVidPn applies such a
    # request as a normal timing set (see advanced_color_ddi.inc). That decision
    # is implemented by never consulting the flag, so any code reference to it
    # means the decision changed and must be re-stated here deliberately.
    #
    # Audited 2026-09-19: the previous form was
    #   if "PreserveInherited" in acdi and "STATUS_NOT_SUPPORTED" in acdi[
    #           acdi.find("PreserveInherited") - 40:acdi.find("PreserveInherited") + 80]
    # and could never run. acdi is the comment-stripped view, the token lives
    # only in that rationale comment, so the left conjunct was always False --
    # the one guard of 222 never reached on a clean run. Had it ever activated,
    # find() - 40 on an early match wraps to the end of the string.
    if "PreserveInherited" in acdi:
        violations.append("PreserveInherited must be applied as a normal timing set, never consulted or refused")
    # MMIO flips (FlipOnVSyncMmIo): a legacy flip never scans out ten-bit pixels,
    # ends any queued color presentation, and serializes with color state.
    ddi = interface_view(code["wddmddi.cpp"], advanced=True)
    queue = body("QueueMmioFlip", ddi)
    offsets = [queue.find(fragment) for fragment in (
        "target.HighPrecision=target.ScanoutPrimary&&IsHighPrecisionSurfaceFormat(allocation->Format);",
        "VioGpuValidateFlipTarget(target)",
        "adapter->ClearColorPresentCompletion();",
        "adapter->PublishPendingFlip(setVidPnSourceAddress->hAllocation);")]
    if min(offsets) < 0 or offsets != sorted(offsets):
        violations.append("an MMIO flip must refuse ten-bit primaries and end color presentation before publishing")
    mode_change = body("VioGpuWddmSetVidPnSourceAddress", ddi)
    offsets = [mode_change.find(fragment) for fragment in (
        "VioGpuDod::ColorStateOperationcolorOperation(adapter);", "adapter->ClearColorPresentCompletion();",
        "adapter->AcquireFlipApply();")]
    if min(offsets) < 0 or offsets != sorted(offsets):
        violations.append("a mode change must take the color slot before the flip-apply mutex")
    flip_present_body = body("ValidateMmioFlipPresent", code["wddmddi.cpp"])
    need("constBOOLEANsourceColorAcceptable=sourceOpen!=NULL&&sourceOpen->Allocation!=NULL&&"
         "FlipSourceColorAcceptable(adapter,sourceOpen->Allocation);", flip_present_body,
         "a flip present must decide its source color before validating")
    need("IsQualifiedScanoutPrimaryAllocation(sourceOpen->Allocation)&&sourceColorAcceptable", flip_present_body,
         "a flip present must refuse a ten-bit source unless Advanced Color is usable")
    need("!IsHighPrecisionSurfaceFormat(allocation->Format)||adapter->IsNativeHdrModeAvailable()",
         body("FlipSourceColorAcceptable", code["wddmddi.cpp"]),
         "the flip source color gate must consult Advanced Color availability")
    need("AcquireFlipApply();(VOID)TakePendingFlip();constautoresult=Set2DScanout(0,0,0,0,&previousResource);ReleaseFlipApply();",
         body("VioGpuDod::CommitVidPn", dod), "target power-off must supersede an unbound flip")
    # The compositor's ten-bit primary reaches the shared bind, not MPO3. It may
    # only be scanned out while Advanced Color is usable, and only after the Host
    # resource carries the negotiated color.
    bind = body("BindStandardPrimaryScanout", code["wddmddi.cpp"])
    need("if(highPrecision&&!adapter->IsNativeHdrModeAvailable()){returnSTATUS_INVALID_PARAMETER;}", bind,
         "a ten-bit primary must be refused with a legal status unless Advanced Color is usable")
    if "STATUS_NOT_SUPPORTED" in bind:
        violations.append("the shared primary bind must not return STATUS_NOT_SUPPORTED")
    offsets = [bind.find(fragment) for fragment in (
        "constBOOLEANcolorTagged=!highPrecision||TagHighPrecisionPrimaryColor(adapter,allocation);",
        "if(!colorTagged){KeReleaseMutex(&allocation->LifecycleMutex,FALSE);returnSTATUS_INVALID_PARAMETER;}",
        "adapter->Set2DScanout(0,allocation->ResourceId,")]
    if min(offsets) < 0 or offsets != sorted(offsets):
        violations.append("a ten-bit primary must be tagged with its Host color before the scanout binds it")
    tagger = body("TagHighPrecisionPrimaryColor", code["wddmddi.cpp"])
    for fragment in ("adapter->MatchesNativeHdrMode(allocation->Width,allocation->Height)",
                     "caps.usable_hdr_types&VIOGPU_DISPLAY_COLOR_PQ",
                     # The tag states the allocation's own storage, so it is derived from the
                     # format rather than hard-coded; an untaggable format must refuse.
                     "VioGpuSourceColorTag(allocation->Format,&wireFormat,&wireEncoding)",
                     "color.format=wireFormat;", "color.encoding=wireEncoding;",
                     "color.generation=caps.generation;", "allocation->ColorTaggedGeneration=caps.generation;"):
        need(fragment, tagger, "the high-precision color tag must stay bound to the negotiated mode")
    if "ColorStateOperation" in tagger:
        violations.append("the color tag runs inside the caller's color state operation; the slot is not recursive")
    offsets = [body("VioGpuWddmApplyPendingFlip", code["wddmddi.cpp"]).find(fragment) for fragment in (
        "VioGpuDod::ColorStateOperationcolorOperation(adapter);", "adapter->AcquireFlipApply();")]
    if min(offsets) < 0 or offsets != sorted(offsets):
        violations.append("the flip worker must take the color slot before the flip-apply mutex")
    flip_policy = canonical_code(code["mmio_flip.h"])
    need("if(!target.ScanoutPrimary){returnVioGpuFlipTargetNotPrimary;}"
         "if(target.HighPrecision&&!target.HighPrecisionAdmitted){returnVioGpuFlipTargetHighPrecision;}",
         flip_policy,
         "the flip policy must refuse unadmitted ten-bit primaries after ownership and type")
    relations = body("VioGpuDod::QueryChildRelations", dod)
    for fragment in ("ChildCapabilities.HpdAwareness=static_cast<DXGK_CHILD_DEVICE_HPD_AWARENESS>(descriptor.HpdAwareness);",
                     "InterfaceTechnology=static_cast<D3DKMDT_VIDEO_OUTPUT_TECHNOLOGY>(descriptor.InterfaceTechnology);"):
        need(fragment, relations, "the Advanced Color child must keep the selected descriptor")
    if re.search(r"HpdAwareness=HpdAwareness|InterfaceTechnology=D3DKMDT_VOT_", relations):
        violations.append("the Advanced Color candidate must not hard-code the child descriptor")
    need("LinkTargetType=static_cast<D3DKMDT_VIDEO_OUTPUT_TECHNOLOGY>(adapter->ChildDescriptor().InterfaceTechnology);",
         acdi, "timing target state must report the selected connector technology")
    config = body("VioGpuAdapter::ConfigChanged", dod)
    need("if(InterlockedCompareExchange(&m_pVioGpuDod->m_ColorMonitorConnected,0,0)!=0){UpdateChildStatus(TRUE);}"
         "InterlockedExchange(&m_ColorConnectionRefreshRequested,1);", config,
         "a display event must keep the SDR connected report before the HDR refresh")
    refresh = body("VioGpuAdapter::RefreshColorConnection", dod)
    need("constboolinterruptible=m_pVioGpuDod->ChildDescriptor().HpdAwareness==VioGpuHpdInterruptible&&"
         "InterlockedCompareExchange(&m_pVioGpuDod->m_ColorHpdEnabled,0,0)!=0;", refresh,
         "only an interruptible child with HPD enabled may be pulsed")
    # WDDM 2.1/2.2 display DDIs added for Advanced Color.
    need("#if defined(VIOGPU_CANONICAL_FP16_SCANOUT)", code["advanced_color_ddi.inc"].replace("  ", " "),
         "monitor link color capabilities must require canonical FP16 scanout")
    link = body("VioGpuWddmUpdateMonitorLinkInfo", interface_view(code["advanced_color_ddi.inc"], advanced=True))
    need("args->MonitorLinkInfo.Capabilities.Value=VioGpuMonitorLinkCapabilities(NULL,FALSE);", link,
         "without canonical FP16 scanout no monitor link color capability may be claimed")
    colour_header = canonical_code(code["viogpu_display_color.h"])
    need("if(!VioGpuScRgbScanoutAdmitted(caps,canonicalFp16Scanout)){return0U;}", colour_header,
         "Wide/HighColorSpace require canonical FP16 scanout and admitted PQ")
    # Wide is the floor of any claim and High is the only part the trial bit may
    # drop, so a mask can narrow the claim and never invent one.
    need("returnVIOGPU_LINK_CAP_WIDE_COLOR_SPACE|(claimHighColor?VIOGPU_LINK_CAP_HIGH_COLOR_SPACE:0);",
         colour_header, "the high-colour claim must be the only part the trial bit drops")
    need("adapter->HdrTrialHighColor()", body("VioGpuWddmUpdateMonitorLinkInfo", code["advanced_color_ddi.inc"]),
         "the monitor link claim must pass the high-colour trial bit")
    detect = body("VioGpuWddmDisplayDetectControl", code["advanced_color_ddi.inc"])
    need("VioGpuDisplayDetectControl(&hpdEnabled,", detect, "detect control must use the tested HPD policy")
    need("if(result==VioGpuDetectInvalid){returnSTATUS_INVALID_PARAMETER;}", detect, "invalid detect control must fail")
    need("returnSTATUS_ALREADY_COMPLETE;", body("VioGpuWddmQueryConnectionChange", code["advanced_color_ddi.inc"]),
         "no numbered connection change is ever queued")
    for name in ("VIOGPU_ADVANCED_COLOR_MPO3", "VIOGPU_ADVANCED_COLOR_CONNECTION_DDIS"):
        if sources["viogpuwddm.vcxproj"].count(f"{name}=1") != 1 or \
                f"Condition=\"'$(VIOGPU_ADVANCED_COLOR)'=='1' and '$({name})'=='1'\"" not in sources["viogpuwddm.vcxproj"]:
            violations.append(f"{name} must require both explicit build properties")
    require_fragments = ("discovered=m_pVioGpuDod->QueryDisplayColor(&caps)&&caps.generation!=0;",
                         "VioGpuColorConnectionAction(", "if(action==VioGpuColorConnectionReenumerate)",
                         "UpdateChildStatus(FALSE)", "if(action!=VioGpuColorConnectionNone)", "UpdateChildStatus(TRUE)")
    offsets = [refresh.find(fragment) for fragment in require_fragments]
    if min(offsets) < 0 or offsets != sorted(offsets):
        violations.append("monitor refresh must follow the SDR-preserving connection policy")
    policy = canonical_code(code["viogpu_display_color.h"])
    need("if(!discovered||current==NULL){returnwasAdmitted?VioGpuColorConnectionReenumerate:VioGpuColorConnectionNone;}",
         policy, "lost discovery may only withdraw an admitted HDR monitor")
    need("if(!interruptible){returnVioGpuColorConnectionNone;}", policy,
         "an always-connected child must never be reported disconnected")
    need("if(!isAdmitted){returnVioGpuColorConnectionNone;}", policy, "SDR generations must never pulse the monitor")
    # Every occurrence must be the sanctioned write, not merely one of them.
    #
    # Audited 2026-09-19: the previous form was
    #   if re.search("DXGKDDI_WDDMv2_3", ...) and not re.search(<sanctioned>, ...)
    # which reads "the token appears somewhere AND the sanctioned block is
    # absent". The sanctioned block permanently exists, so the second conjunct
    # was always False and an added unsanctioned occurrence was invisible. A
    # driverCaps->WDDMVersion = DXGKDDI_WDDMv2_3 placed inside a plain
    # #if (DXGKDDI_INTERFACE_VERSION >= ...WDDM2_3) branch -- with no
    # VIOGPU_REPORT_WDDM2_3 -- passed the whole contract; the default-view token
    # scan above cannot see it either, because it is not in the default view.
    # Cut the one sanctioned span out and forbid the token in what is left, so
    # this stays a plain absence requirement over a narrowed region -- the shape
    # a mutation audit can enumerate and exercise -- rather than span arithmetic.
    # If the sanctioned block is missing entirely, nothing is cut and the
    # surviving write reports itself.
    unsanctioned_wddm23 = code["viogpudo.cpp"]
    sanctioned_wddm23 = re.search(
        r"#\s*if\s*\(\s*DXGKDDI_INTERFACE_VERSION\s*>=\s*DXGKDDI_INTERFACE_VERSION_WDDM2_3\s*\)\s*&&\s*"
        r"defined\s*\(\s*VIOGPU_REPORT_WDDM2_3\s*\)\s*/?\*?[^\n]*\n(?:[^\n]*\n)*?\s*driverCaps->WDDMVersion\s*=\s*DXGKDDI_WDDMv2_3\s*;",
        unsanctioned_wddm23)
    if sanctioned_wddm23 is not None:
        unsanctioned_wddm23 = (unsanctioned_wddm23[:sanctioned_wddm23.start()]
                               + unsanctioned_wddm23[sanctioned_wddm23.end():])
    if "DXGKDDI_WDDMv2_3" in unsanctioned_wddm23:
        violations.append("driver model 2.3 may be reported only by the explicit VIOGPU_REPORT_WDDM2_3 experiment")
    project = sources["viogpuwddm.vcxproj"]
    if project.count("VIOGPU_REPORT_WDDM2_3=1") != 1 or \
            "Condition=\"'$(VIOGPU_ADVANCED_COLOR)'=='1' and '$(VIOGPU_REPORT_WDDM2_3)'=='1'\"" not in project:
        violations.append("the reported 2.3 model must require both explicit build properties")
    return violations


def check_advanced_color_admission_contract() -> None:
    sources = {
        "viogpudo.cpp": VIOGPU_SOURCE,
        "viogpudo.h": VIOGPU_HEADER_SOURCE,
        "wddmddi.cpp": WDDM_DDI_SOURCE,
        "driver_entry.cpp": DRIVER_SOURCE,
        "advanced_color_ddi.inc": ADVANCED_COLOR_DDI_PATH.read_text(encoding="utf-8"),
        "viogpu_display_color.h": SHARED_DISPLAY_COLOR_PATH.read_text(encoding="utf-8"),
        "mmio_flip.h": MMIO_FLIP_HEADER.read_text(encoding="utf-8"),
        "viogpuwddm.vcxproj": PROJECT.read_text(encoding="utf-8"),
    }
    violations = advanced_color_violations(sources)
    product = PRODUCT_WORKFLOW_PATH.read_text(encoding="utf-8")
    # 58495 is the canonical scRGB FP16 scanout trial, so the package builds the
    # Advanced Color candidate plus that flag, the reported-2.3 model and -- since
    # 2026-09-16 -- the WDDM 2.2 connection DDIs. Measured on target: with the Host
    # admitting PQ and the link claiming WideColorSpace only, Windows still answers
    # GET_ADVANCED_COLOR_INFO with supported=0, and adding the HighColorSpace claim
    # empties the topology instead (QueryDisplayConfig returns zero paths for every
    # filter) while DxgkDdiSetTimingsFromVidPn is never called. Registering the rest
    # of the connection set is what lets dxgkrnl leave the legacy CommitVidPn path.
    # MPO3 remains a separate experiment and must stay out of the signed package.
    if (product.count("@{ p='viogpu/viogpuwddm/viogpuwddm.vcxproj';    c='Win11 Release'; plat='ARM64' ; hdr=$true },") != 1 or
            product.count("hdr=$true") != 1 or product.count("$projectFlags += '/p:VIOGPU_ADVANCED_COLOR=1'") != 1 or
            product.count("$projectFlags += '/p:VIOGPU_CANONICAL_FP16_SCANOUT=1'") != 1 or
            product.count("$projectFlags += '/p:VIOGPU_REPORT_WDDM2_3=1'") != 1 or
            product.count("$projectFlags += '/p:VIOGPU_ADVANCED_COLOR_CONNECTION_DDIS=1'") != 1 or
            "VIOGPU_ADVANCED_COLOR_MPO3" in product):
        violations.append("the signed 58503 package must build the Advanced Color candidate with the canonical "
                          "FP16 scanout, reported-2.3 and connection-DDI trials and no other experiment")
    if violations:
        fail("Advanced Color default-build/admission contract: " + "; ".join(violations))


def main() -> None:
    root = ET.parse(PROJECT).getroot()
    sources = project_compile_sources(root)
    check_driver_entry_gate()
    check_viogpudo_code_segment_contract()
    check_arm64_workflow_contract()
    check_d3d_umd_shim_contract()
    check_retired_pool_absence()
    check_native_start_diagnostics()
    check_native_query_adapter_info_diagnostics()
    check_native_present_diagnostics()
    check_native_driver_caps_contract()
    check_registration_helper(sources)
    check_callback_table()
    check_render_only_contract()
    check_vidpn_mode_contract()
    check_legacy_runtime_callback_contract()
    check_wddm_handle_ownership()
    check_virtio_reset_contract()
    check_virtio_queue_allocation_cleanup()
    check_dod_reset_entrypoints()
    check_adapter_line_interrupt_bitmap()
    check_native_context_readiness()
    check_no_retired_variant_contract(sources)
    check_queue_failure_semantics()
    check_control_queue_dma_and_response_contract()
    check_synchronous_2d_control_transactions()
    check_wddm_2d_resource_ownership()
    check_wddm_standard_paging()
    check_wddm_standard_primary_scanout()
    check_shared_allocation_copy_contract()
    check_wddm_present_contract()
    check_native_context_ownership()
    check_native_context_destroy_diagnostics()
    check_native_context_currency_diagnostics()
    check_native_fail_site_census()
    check_synchronous_channel_split()
    check_native_synchronous_poison_diagnostics()
    check_versioned_segment_query_contract()
    check_native_map_diagnostics()
    check_native_parameter_diagnostics()
    check_wddm_private_abi(root)
    check_wddm_paging_transaction_gate()
    check_native_guest_allocation_extent_math()
    check_wddm_guest_allocation_lifecycle()
    check_allocation_lifecycle_wait_status_contract()
    check_paging_buffer_status_contract()
    check_wddm_context_lifetime()
    check_wddm_submission_lifetime()
    check_deferred_software_fence_model()
    check_dpc_completion_semantics()
    check_segment_failure_semantics()
    check_pci_resource_lifetime()
    check_adapter_lifecycle()
    check_worker_thread_lifetime()
    check_project_safety(root)
    check_advanced_color_admission_contract()
    check_installation_contract()
    print("viogpuwddm Native Context full-miniport contract: PASS")


if __name__ == "__main__":
    main()
