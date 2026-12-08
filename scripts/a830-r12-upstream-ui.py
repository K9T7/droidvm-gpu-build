"""Backport the tested UI fixes from Droid-VM/virtio-d3d11#1,
Gl1ch5/droidvm-win11-gpu-driver#1 and doitsujin/dxbc-spirv#109.
Keep R11 integer reconciliation and its system-value guard.
"""
from pathlib import Path
import sys
root = Path(sys.argv[1])
triton = root / "thirdparty/triton/src/virtio/neptune/triton/"
spv = root / "thirdparty/dxvk/subprojects/dxbc-spirv/dxbc/dxbc_signature.h"
def edit(path, old, new):
    s = path.read_text(encoding="utf-8")
    if s.count(new) == 1:
        return
    if s.count(old) != 1:
        raise SystemExit(f"R12 source anchor mismatch: {path}")
    path.write_text(s.replace(old, new, 1), encoding="utf-8")
edit(triton / "tritonDxbc.c", "        e->minPrec    = d.minPrecision;", "        e->minPrec    = (d.minPrecision == 2u) ? 1u : d.minPrecision;")
edit(triton / "tritonDxbc.c", "            synthMinPrec  = d.minPrecision;", "            synthMinPrec  = (d.minPrecision == 2u) ? 1u : d.minPrecision;")
edit(triton / "tritonState.c", "    if (e->pReconVS)  { ID3D11VertexShader_Release(e->pReconVS); e->pReconVS = NULL; }\n    if (e->pElements)", "    if (pD && e->pReconVS && pD->pBoundReconVS == e->pReconVS) tritonUnbindReconVs(pD);\n    if (e->pReconVS)  { ID3D11VertexShader_Release(e->pReconVS); e->pReconVS = NULL; }\n    if (e->pElements)")
edit(triton / "tritonShader.c", "    unsigned char compReg[32] = { 0 };\n    for (UINT i = 0; i < e->NumElements; ++i) {", "    unsigned char compReg[32] = { 0 };\n    BOOL hasIntFormat = FALSE;\n    for (UINT i = 0; i < e->NumElements; ++i) {")
edit(triton / "tritonShader.c", "        compReg[reg] = tritonDxgiFormatComp((UINT)e->pElements[i].Format);", "        compReg[reg] = tritonDxgiFormatComp((UINT)e->pElements[i].Format);\n        if (compReg[reg]) hasIntFormat = TRUE;")
edit(triton / "tritonShader.c", "    pRecon = tritonReconcileVsInputSig(vs->pBytecode, vs->cbBytecode,\n                                       compReg, &cbRecon);", "    if (hasIntFormat)\n        pRecon = tritonReconcileVsInputSig(vs->pBytecode, vs->cbBytecode,\n                                           compReg, &cbRecon);")
edit(triton / "tritonDDI.c", "                      D3D11DDICAPS_SHADER_TYPED_UAV_LOAD_ADDITIONAL_FORMATS |\n                      D3D11DDICAPS_SHADER_ROVS;", "                      D3D11DDICAPS_SHADER_TYPED_UAV_LOAD_ADDITIONAL_FORMATS;")
edit(triton / "tritonDDI.c", "        pCaps->PixelShaderMinPrecision    = D3D11_DDI_SHADER_MIN_PRECISION_16_BIT;\n        pCaps->AllOtherStagesMinPrecision = D3D11_DDI_SHADER_MIN_PRECISION_16_BIT;", "        /* Match upstream driver fix: ask runtime to promote min-precision. */\n        pCaps->PixelShaderMinPrecision    = 0;\n        pCaps->AllOtherStagesMinPrecision = 0;")
edit(triton / "tritonDDI.c", "            D3D11DDI_ENCODE_3DPIPELINESUPPORT_CAP(D3D11DDI_3DPIPELINELEVEL_11_0) |\n            D3D11DDI_ENCODE_3DPIPELINESUPPORT_CAP(D3D11_1DDI_3DPIPELINELEVEL_11_1);", "            D3D11DDI_ENCODE_3DPIPELINESUPPORT_CAP(D3D11DDI_3DPIPELINELEVEL_11_0);\n        TR_LOG_LIMITED(\"A830-R12-CAPS: FL11_0, no unsupported ROV or min-precision caps\");")
edit(spv, "      case ir::ScalarType::eMinF16: return ir::ScalarType::eF32;\n      default: return m_scalarType;", "      case ir::ScalarType::eMinF16: return ir::ScalarType::eF32;\n      case ir::ScalarType::eMinF10: return ir::ScalarType::eF32;\n      default: return m_scalarType;")
print("A830 R12: normalized min10float, fixed integer layout lifetime, and capped advertised capabilities")
