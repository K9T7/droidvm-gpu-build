#!/usr/bin/env bash
set -euo pipefail
ROOT=$(cd "$(dirname "$0")/.." && pwd)
cd "$ROOT"
. versions.env
ARCH=${ARCH:?}
FAMILY=${FAMILY:?}
case "$ARCH" in
 x64) PREFIX=x86_64-w64-mingw32; sed -e 's/aarch64-w64-mingw32/x86_64-w64-mingw32/g' -e "s/'aarch64'/'x86_64'/g" cross/aarch64.ini > /tmp/r161-cross.ini ;;
 x86) PREFIX=i686-w64-mingw32; cp cross/i686.ini /tmp/r161-cross.ini ;;
 *) exit 2 ;;
esac
D11="$ROOT/src/virtio-d3d11"
D12="$ROOT/src/virtio-d3d12"
VK="$ROOT/src/vkd3d-proton"
VKB="$VK/build.umd-$ARCH"
SDKINC="$ROOT/winsdk/sdk/Include/$SDKVER"
MINGWINC=$($PREFIX-clang -print-resource-dir | sed 's#/lib/clang/.*##')/generic-w64-mingw32/include
python3 r161/patch-bootstrap.py "$D11/vk_bootstrap.c"
ddk() {
  python3 scripts/collect-ddk-headers.py "$1" "$MINGWINC" "$SDKINC/um" "$SDKINC/shared" -- d3d10umddi.h d3d12umddi.h d3dumddi.h d3dkmthk.h
}
ddk "$D11/include/winddk"
mkdir -p dist
if [ "$FAMILY" = d3d11 ]; then
  make -C "$D11" -j"$(nproc)" PREFIX="$PREFIX" CC="$PREFIX-clang" CXX="$PREFIX-clang++" BUILD_DIR="build-$ARCH" LTO=
  input="$D11/build-$ARCH/dist/dx11um_virtio.dll"
  name=dx11um_virtio
  exportname=OpenAdapter10_2
  python3 - "$input" <<'PY'
import sys
from pathlib import Path
b=Path(sys.argv[1]).read_bytes()
for marker in (b'A830-R8-SHARED: ResolveSharedResource',b'A830-R9-OWNER:',b'A830-R10-OPEN:',b'A830-R11-IA-TYPE:',b'A830-R12-CAPS:'):
    assert marker in b,marker
PY
elif [ "$FAMILY" = d3d12 ]; then
  ddk "$D12/include/winddk"
  meson setup "$VKB" "$VK" --cross-file /tmp/r161-cross.ini --buildtype release -Denable_umd=true -Denable_tests=false -Denable_extras=false -Denable_trace=false
  ninja -C "$VKB" -j "$(nproc)" libs/vkd3d/libvkd3d-proton.a libs/vkd3d-shader/libvkd3d-shader.a libs/vkd3d-common/libvkd3d_common.a subprojects/dxil-spirv/libdxil-spirv.a subprojects/dxil-spirv/libdxbc_spv_module.a subprojects/dxil-spirv/subprojects/dxbc-spirv/libdxbc_spv.a
  make -C "$D12" -j"$(nproc)" PREFIX="$PREFIX" BUILD_DIR="build-$ARCH" VKD3D_SRC="$VK" VKD3D_BUILD="$VKB" D3D11_DIR="$D11"
  input="$D12/build-$ARCH/dist/dx12um_virtio.dll"
  name=dx12um_virtio
  exportname=OpenAdapter12
else exit 2; fi
file="dist/${name}_${ARCH}.dll"
cp "$input" "$file"
llvm-readobj --file-headers --coff-exports --coff-imports "$file" > "dist/inspection.txt"
grep -Eq "Name: $exportname$" dist/inspection.txt
python3 - "$file" "$ARCH" "$FAMILY" <<'PY'
import hashlib,json,struct,sys
from pathlib import Path
p=Path(sys.argv[1]); a=sys.argv[2]; family=sys.argv[3]; b=p.read_bytes()
off=struct.unpack_from('<I',b,60)[0]
assert b[:2]==b'MZ' and b[off:off+4]==b'PE\0\0'
assert struct.unpack_from('<H',b,off+4)[0]=={'x64':0x8664,'x86':0x14c}[a]
for name in ('viogpu_gl_loader','viogpu_gl_vk'):
    assert (name+'_'+a+'.dll').encode('utf-16le') in b, name
Path('dist/receipt.json').write_text(json.dumps({'arch':a,'family':family,'filename':p.name,'sha256':hashlib.sha256(b).hexdigest(),'status':'compiled-unsigned-not-installable','d3d11':'cd7a29fb377a6280209d47317c1de6fb10179c95','d3d12':'bc7fe59d518e57d9ae7d0bfc62022ff82dc4159b','baseline_zip_sha256':'4cb5c5327b4becce400d75d44ff6acaec0f980492c172b9dab28617fff85abc3'},indent=2))
PY
cp src/REVISIONS.md dist/
git -C "$D11" diff > dist/d3d11-source.diff
git -C "$D12" diff > dist/d3d12-source.diff
(cd dist && sha256sum *.dll > SHA256SUMS.txt)
