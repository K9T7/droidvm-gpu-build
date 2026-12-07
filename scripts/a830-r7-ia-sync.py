from pathlib import Path
import sys
p = Path(sys.argv[1]) / 'src/d3d11/d3d11_context_imm.cpp'
s = p.read_text()
old = "    } else if (likely(MapType == D3D11_MAP_WRITE_NO_OVERWRITE)) {\n      // Put this on a fast path without any extra checks since it's"
new = "    } else if (likely(MapType == D3D11_MAP_WRITE_NO_OVERWRITE)) {\n      // R7: experimental synchronization for dynamic input-assembler buffers.\n      // The guest/host GPU transport may not preserve fine-grained disjoint\n      // updates while prior draws are still consuming the same backing.\n      const auto* desc = pResource->Desc();\n      if (desc->Usage == D3D11_USAGE_DYNAMIC\n       && (desc->BindFlags & (D3D11_BIND_VERTEX_BUFFER | D3D11_BIND_INDEX_BUFFER))) {\n        static const bool logged = [] {\n          Logger::info(\"A830-R7-IA-SYNC: wait before NO_OVERWRITE\");\n          return true;\n        }();\n        (void)logged;\n        auto buffer = pResource->GetBuffer();\n        if (!WaitForResource(*buffer, pResource->GetSequenceNumber(), MapType, MapFlags)) {\n          pMappedResource->pData = nullptr;\n          return DXGI_ERROR_WAS_STILL_DRAWING;\n        }\n      }\n      // Put this on a fast path without any extra checks since it's"
marker = 'A830-R7-IA-SYNC: wait before NO_OVERWRITE'
if marker in s:
    if s.count(new) != 1:
        raise SystemExit('R7: partial or unexpected patch')
    print('R7 already applied')
    sys.exit(0)
if s.count(old) != 1:
    raise SystemExit('R7: exact DXVK anchor missing or ambiguous')
p.write_text(s.replace(old, new, 1))
print(marker)
