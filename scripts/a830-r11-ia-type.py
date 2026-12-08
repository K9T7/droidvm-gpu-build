"""R11: restore integer IA type reconciliation for the DXVK common layer."""
from pathlib import Path
import sys

root = Path(sys.argv[1]) / "thirdparty/triton/src/virtio/neptune/triton/"
def edit(path, old, new):
    p = root / path
    s = p.read_text(encoding="utf-8")
    if s.count(new) == 1:
        return
    if s.count(old) != 1:
        raise SystemExit(f"R11 source anchor mismatch: {path}")
    p.write_text(s.replace(old, new, 1), encoding="utf-8")

edit("tritonShader.c", "#ifndef TRITON_BUILD_COMMON_TRANSLATION_LAYER\n    SIZE_T cbRecon = 0;\n    void *pRecon = NULL;\n    if (npt_host_workaround_flags() & NPT_WA_TYPE_VS_INPUT_FROM_VERTEX_FORMAT)\n        pRecon = tritonReconcileVsInputSig(vs->pBytecode, vs->cbBytecode,\n                                           compReg, &cbRecon);", "    SIZE_T cbRecon = 0;\n    void *pRecon = NULL;\n#ifdef TRITON_BUILD_COMMON_TRANSLATION_LAYER\n    /* DDI vertex signature types may be UNKNOWN. The reconstructed DXBC\n     * otherwise declares integer IA inputs as FLOAT32. dxbc-spirv uses\n     * the signature's scalar type, including for relative CB indices. */\n    pRecon = tritonReconcileVsInputSig(vs->pBytecode, vs->cbBytecode,\n                                       compReg, &cbRecon);\n#else\n    if (npt_host_workaround_flags() & NPT_WA_TYPE_VS_INPUT_FROM_VERTEX_FORMAT)\n        pRecon = tritonReconcileVsInputSig(vs->pBytecode, vs->cbBytecode,\n                                           compReg, &cbRecon);\n#endif")
edit("tritonShader.c", "            e->pReconVS = NULL;\n        }\n        HeapFree(GetProcessHeap(), 0, pRecon);\n    }\n#endif\n    /* CreateInputLayout", "            e->pReconVS = NULL;\n        }\n#ifdef TRITON_BUILD_COMMON_TRANSLATION_LAYER\n        else {\n            TR_LOG_LIMITED(\"A830-R11-IA-TYPE: corrected VS signature cookie=%llu\", (unsigned long long)vs->cookie);\n            for (UINT reg = 0; reg < 32; ++reg) {\n                if (compReg[reg])\n                    TR_SHADER_DIAG(\"A830-R11-IA-TYPE: cookie=%llu reg=%u formatType=%u\",\n                        (unsigned long long)vs->cookie, reg, compReg[reg]);\n            }\n        }\n#endif\n        HeapFree(GetProcessHeap(), 0, pRecon);\n    }\n    /* CreateInputLayout")
edit("tritonDxbc.c", "        if (reg >= 32) continue;\n        unsigned char want = compReg[reg];", "        if (reg >= 32) continue;\n#ifdef TRITON_BUILD_COMMON_TRANSLATION_LAYER\n        /* IA format inference must never modify a system-value input. */\n        if (*(const UINT *)(e + offBase + 8) != 0)\n            continue;\n        /* Do not rewrite explicitly reduced-precision float/integer\n         * declarations: this fix targets full-width generic IA inputs. */\n        if (fMinPrec && *(const UINT *)(e + 28) != 0)\n            continue;\n#endif\n        unsigned char want = compReg[reg];")
print("A830 R11: enabled format-derived integer VS signature for common DXVK layer")
