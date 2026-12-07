from pathlib import Path
import sys
root = Path(sys.argv[1]) / 'src/d3d11'
p = root / 'd3d11_texture.cpp'
q = root / 'd3d11_context_imm.cpp'
s, t = p.read_text(), q.read_text()
marker1 = 'A830-R6-STAGING: coherent memory without cached requirement'
marker2 = 'A830-R6-STAGING: wait instead of renaming'
if marker1 in s or marker2 in t:
    if marker1 not in s or marker2 not in t:
        raise SystemExit('R6 partial patch')
    print('R6 already applied')
    sys.exit(0)
def once(text, old, new):
    if text.count(old) != 1:
        raise SystemExit('R6 anchor missing or ambiguous: ' + old[:100])
    return text.replace(old, new, 1)
# Only CPU-writable, small BGRA8 staging textures; no pitch or format changes.
s = once(s, '''    if (m_desc.Usage == D3D11_USAGE_STAGING || useCached)
      memType |= VK_MEMORY_PROPERTY_HOST_CACHED_BIT;''', '''    const bool a830R6Small = m_desc.Usage == D3D11_USAGE_STAGING
      && (m_desc.CPUAccessFlags & D3D11_CPU_ACCESS_WRITE)
      && m_desc.Width <= 256u && m_desc.Height <= 256u && m_desc.Depth == 1u
      && m_desc.Format == DXGI_FORMAT_B8G8R8A8_UNORM;
    if (!a830R6Small && (m_desc.Usage == D3D11_USAGE_STAGING || useCached))
      memType |= VK_MEMORY_PROPERTY_HOST_CACHED_BIT;
    if (a830R6Small) {
      static const bool logged = [] {
        Logger::info("A830-R6-STAGING: coherent memory without cached requirement");
        return true;
      }();
      (void)logged;
    }''')
# Respect DO_NOT_WAIT via the existing WaitForResource implementation.
# Only change legitimate WRITE / READ_WRITE staging maps, not DISCARD/NO_OVERWRITE.
start = t.index('HRESULT D3D11ImmediateContext::MapImage(')
end = t.index('void D3D11ImmediateContext::UnmapImage(', start)
body = t[start:end]
body = once(body, '      if (doFlags & DoInvalidate) {', '''      const auto* a830R6Desc = pResource->Desc();
      if (mapMode == D3D11_COMMON_TEXTURE_MAP_MODE_STAGING
       && (MapType == D3D11_MAP_WRITE || MapType == D3D11_MAP_READ_WRITE)
       && (a830R6Desc->CPUAccessFlags & D3D11_CPU_ACCESS_WRITE)
       && a830R6Desc->Width <= 256u && a830R6Desc->Height <= 256u
       && a830R6Desc->Depth == 1u
       && a830R6Desc->Format == DXGI_FORMAT_B8G8R8A8_UNORM) {
        doFlags = DoWait;
        static const bool logged = [] {
          Logger::info("A830-R6-STAGING: wait instead of renaming");
          return true;
        }();
        (void)logged;
      }
      if (doFlags & DoInvalidate) {''')
t = t[:start] + body + t[end:]
p.write_text(s); q.write_text(t)
print('R6: staging allocation and MapImage patch applied')
