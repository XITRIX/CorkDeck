#!/bin/sh
# Native ARM64EC Switch 2 build. Never change the active AMD64 payload here.
set -eu
h=$(CDPATH= cd -- "$(dirname -- "$0")" && pwd)
if [ -n "${WINE_NX_LLVM_MINGW:-}" ]; then export PATH="$WINE_NX_LLVM_MINGW/bin:$PATH"; fi
src="$h/toolchains/dxvk-321"
build="$h/toolchains/build-dxvk-ec"
if [ ! -e "$src" ]; then
    git clone --depth 1 --branch v3.2.1 https://github.com/doitsujin/dxvk.git "$src"
fi
[ "$(git -C "$src" rev-parse HEAD)" = 83247ae03db742faee609d31619a86dcdbfe0a3e ] || { echo 'Unexpected DXVK revision' >&2; exit 1; }
git -C "$src" submodule update --init --recursive --depth 1
for patch in "$h/dxvk-arm64ec-queue.patch" "$h/dxvk-shared-texture.patch"; do
    if ! git -C "$src" apply --reverse --check "$patch" 2>/dev/null; then
        git -C "$src" apply --check "$patch"
        git -C "$src" apply "$patch"
    fi
done
# LLVM-MinGW emits pure EC without the second ARM64X view. Use a generic CPU.
cross="$h/toolchains/dxvk-ec-cross.txt"
sed -e "s/, '-marm64x'//g;s/'-marm64x'//g;s/cortex-x3/generic/g" "$src/build-arm64x.txt" > "$cross"
meson setup "$build" "$src" --cross-file "$cross" --buildtype release
ninja -C "$build" -j "${WINE_NX_JOBS:-4}"
python3 "$h/tests/check_dxvk_arm64ec.py" "$build"
python3 - "$build" <<'PYTHON'
import sys
from pathlib import Path
root = Path(sys.argv[1])
files = sorted((root / "src").glob("*/*.dll"),key=lambda p:p.name)
(root / "enabled").write_text("EC321 " + " ".join(str(p.stat().st_size) for p in files) + "\n")
PYTHON
