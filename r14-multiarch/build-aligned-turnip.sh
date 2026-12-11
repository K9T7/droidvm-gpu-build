#!/usr/bin/env bash
set -euo pipefail
ROOT="$PWD"
. ./versions.env
M="$ROOT/aligned-src/mesa"
D="$ROOT/aligned-src/virtio-d3d11"
clone() {
  mkdir -p "$2"
  git -C "$2" init -q
  git -C "$2" fetch --depth=1 "$1" "$3"
  git -C "$2" checkout -q --detach FETCH_HEAD
  test "$(git -C "$2" rev-parse HEAD)" = "$3"
}
clone https://github.com/Droid-VM/mesa "$M" 1d9ddc7649aa373fe5d6521c6504bf924e6a7aea
clone https://github.com/Droid-VM/virtio-d3d11 "$D" cd7a29fb377a6280209d47317c1de6fb10179c95
for p in "$ROOT"/patches/mesa/*.patch; do git -C "$M" apply --check "$p"; git -C "$M" apply "$p"; done
python3 scripts/a830-fix.py "$M/src/freedreno/common/freedreno_devices.py"
python3 scripts/a830-r4-sync.py "$M"
PREFIX=x86_64-w64-mingw32
MINGWINC=$($PREFIX-clang -print-resource-dir | sed 's#/lib/clang/.*##')/generic-w64-mingw32/include
SDKINC="$ROOT/winsdk/sdk/Include/$SDKVER"
INC="$ROOT/aligned-inc"
mkdir -p "$INC" aligned
python3 scripts/collect-ddk-headers.py "$INC" "$MINGWINC" "$SDKINC/um" "$SDKINC/shared" -- d3d10umddi.h d3d12umddi.h d3dumddi.h d3dkmthk.h
cp "$D/include/virtio_wddm_uapi.h" "$INC/"
sed -e 's/aarch64-w64-mingw32/x86_64-w64-mingw32/g' -e "s/'aarch64'/'x86_64'/g" cross/aarch64.ini > "$ROOT/aligned-x64.ini"
meson setup "$M/build-x64" "$M" --cross-file "$ROOT/aligned-x64.ini" --buildtype release \
  -Dvulkan-drivers=freedreno -Dfreedreno-kmds=virtio -Dgallium-drivers= -Dplatforms=windows \
  -Dllvm=disabled -Dopengl=false -Dgles1=disabled -Dgles2=disabled -Degl=disabled -Dglx=disabled \
  -Dzstd=disabled -Dexpat=disabled -Dvalgrind=disabled -Dbuild-tests=false -Dmicrosoft-clc=disabled \
  -Dc_args="-I$INC" -Dcpp_args="-I$INC" \
  -Ddefault_library=static "-Dc_link_args=['-static','-lwinpthread']" "-Dcpp_link_args=['-static','-lwinpthread']"
ninja -C "$M/build-x64" -j "$(nproc)" src/freedreno/vulkan/libvulkan_freedreno.dll
cp "$M/build-x64/src/freedreno/vulkan/libvulkan_freedreno.dll" aligned/vulkan_freedreno.dll
$PREFIX-strip --strip-debug --strip-unneeded aligned/vulkan_freedreno.dll
bad=$(llvm-objdump -p aligned/vulkan_freedreno.dll | sed -n 's/^ *DLL Name: //p' | grep -viE '^(api-ms-win-.*|ext-ms-win-.*|kernel32|kernelbase|user32|gdi32|advapi32|version|cfgmgr32|ole32|oleaut32|shell32|shlwapi|ws2_32|dxgi|d3d11|d3d12|dxcore|gdi32full|ntdll|bcrypt|setupapi|winmm|dbghelp|msvcrt|ucrtbase)\.dll$' || true)
test -z "$bad" || { echo "Non-system imports: $bad"; exit 1; }
python3 - <<'PY'
import pathlib,hashlib,json,struct
p=pathlib.Path('aligned/vulkan_freedreno.dll')
b=p.read_bytes();pe=struct.unpack_from('<I',b,0x3c)[0]
assert b[:2]==b'MZ' and b[pe:pe+4]==b'PE\0\0' and struct.unpack_from('<H',b,pe+4)[0]==0x8664
assert b'A830-R4-SYNC host queue wait failed' in b
pathlib.Path('aligned/receipt.json').write_text(json.dumps({'mesa':'1d9ddc7649aa373fe5d6521c6504bf924e6a7aea','uapi':'cd7a29fb377a6280209d47317c1de6fb10179c95','arch':'x64','sha256':hashlib.sha256(b).hexdigest()},indent=2))
PY
