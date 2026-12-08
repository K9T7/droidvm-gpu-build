#!/usr/bin/env bash
# Clone all driver sources into $SRC (default: ./src).
set -euo pipefail
ROOT=$(cd "$(dirname "$0")/.." && pwd)
. "$ROOT/versions.env"
SRC=${SRC:-$ROOT/src}
mkdir -p "$SRC" && cd "$SRC"

clone() { # use the exact revisions from the reference build, not moving wingpu branches
  local sha
  sha=$(awk -v d="$2" '$1==d {print $2}' "$ROOT/scripts/a830-pins.txt")
  test "${#sha}" = 40
  if [ ! -d "$2/.git" ]; then
    mkdir -p "$2"
    git -C "$2" init -q
    git -C "$2" remote add origin "$1"
    git -C "$2" fetch -q --depth=1 origin "$sha"
    git -C "$2" checkout -q --detach FETCH_HEAD
  fi
  test "$(git -C "$2" rev-parse HEAD)" = "$sha"
}
for r in virtio-drivers-windows-rs virtio-d3d11 virtio-d3d12 vkd3d-proton mesa; do
  clone "https://github.com/Droid-VM/$r" "$r" "$DROIDVM_BRANCH"
done

# mesa: local patches (idempotent: skip if already applied)
for r in mesa virtio-drivers-windows-rs virtio-d3d11; do
  for p in "$ROOT"/patches/$r/*.patch; do
    [ -f "$p" ] || continue
    if git -C $r apply --check "$p" 2>/dev/null; then git -C $r apply "$p"
    elif git -C $r apply --reverse --check "$p" 2>/dev/null; then :  # already applied
    else echo "ERROR: patch $p does not apply"; exit 1; fi
  done
done

python3 "$ROOT/scripts/a830-fix.py" "$SRC/mesa/src/freedreno/common/freedreno_devices.py"
python3 "$ROOT/scripts/a830-r4-sync.py" "$SRC/mesa"
# virtio-d3d11: its dxvk submodule commit only exists in the Droid-VM fork.
if [ ! -f virtio-d3d11/thirdparty/dxvk/meson.build ]; then
  rm -rf virtio-d3d11/thirdparty/dxvk
  clone https://github.com/Droid-VM/dxvk virtio-d3d11/thirdparty/dxvk
  git -C virtio-d3d11/thirdparty/dxvk submodule update -q --init --recursive --depth 1
fi

# vkd3d-proton: public submodules + dxil-spirv at a public commit with patch.
git -C vkd3d-proton submodule update -q --init --depth 1 khronos/SPIRV-Headers khronos/Vulkan-Headers
D=vkd3d-proton/subprojects/dxil-spirv
if [ ! -f "$D/meson.build" ]; then
  rm -rf "$D"
  git clone -q https://github.com/HansKristian-Work/dxil-spirv "$D"
  git -C "$D" checkout -q "$DXIL_SPIRV_COMMIT"
  git -C "$D" submodule update -q --init --recursive --depth 1
  for p in "$ROOT"/patches/dxil-spirv/*.patch; do git -C "$D" apply "$p"; done
fi

clone https://github.com/KhronosGroup/Vulkan-Headers Vulkan-Headers "$VULKAN_SDK_TAG"
clone https://github.com/KhronosGroup/Vulkan-Loader Vulkan-Loader "$VULKAN_SDK_TAG"

while read -r dir sha; do
  test "$(git -C "$dir" rev-parse HEAD)" = "$sha"
done < "$ROOT/scripts/a830-pins.txt"
test "$(git -C "$D" rev-parse HEAD)" = "$DXIL_SPIRV_COMMIT"
grep -Fq 'GPUId(chip_id=0x44050000, name="Adreno (TM) 830")' mesa/src/freedreno/common/freedreno_devices.py
python3 "$ROOT/scripts/a830-r6-staging.py" "$SRC/virtio-d3d11/thirdparty/dxvk"
python3 "$ROOT/scripts/a830-r8-shared.py" "$SRC/virtio-d3d11"
python3 "$ROOT/scripts/a830-r9-owner.py" "$SRC/virtio-d3d11"
python3 "$ROOT/scripts/a830-r10-open.py" "$SRC/virtio-d3d11"
python3 "$ROOT/scripts/a830-r11-ia-type.py" "$SRC/virtio-d3d11"
python3 "$ROOT/scripts/a830-r12-upstream-ui.py" "$SRC/virtio-d3d11"
# Record exact revisions for the release notes.
{
  for d in virtio-drivers-windows-rs virtio-d3d11 virtio-d3d11/thirdparty/dxvk virtio-d3d12 \
           vkd3d-proton "$D" mesa Vulkan-Loader Vulkan-Headers; do
    echo "- $d: $(git -C "$d" remote get-url origin) @ $(git -C "$d" rev-parse --short=12 HEAD)"
  done
} > "$SRC/REVISIONS.md"
cat "$SRC/REVISIONS.md"
