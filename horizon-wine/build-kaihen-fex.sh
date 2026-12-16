#!/bin/sh
# Switch 2 CPU modules. The original Switch package still uses horizon.patch.
set -eu
h=$(CDPATH= cd -- "$(dirname -- "$0")" && pwd)
revision=89de358992ff7d14a789010f320d067866d9697d
source_dir=${WINE_NX_FEX_DIR:-$h/toolchains/fex-2612}
out=${WINE_NX_FEX_BUILD_DIR:-$h/toolchains}
patch="$h/fex/kaihen-2612.1.patch"
if [ -n "${WINE_NX_LLVM_MINGW:-}" ]; then export PATH="$WINE_NX_LLVM_MINGW/bin:$PATH"; fi
for tool in git ninja cmake llvm-readobj llvm-strip python3 arm64ec-w64-mingw32-clang aarch64-w64-mingw32-clang; do
    command -v "$tool" >/dev/null || { echo "Missing $tool" >&2; exit 1; }
done
if [ ! -e "$source_dir" ]; then
    git clone --depth 1 --branch FEX-2612.1 https://github.com/FEX-Emu/FEX.git "$source_dir"
fi
[ "$(git -C "$source_dir" rev-parse HEAD)" = "$revision" ] || { echo 'Unexpected FEX revision' >&2; exit 1; }
if ! git -C "$source_dir" apply --reverse --check "$patch" 2>/dev/null; then
    [ -z "$(git -C "$source_dir" status --porcelain)" ] || { echo 'FEX checkout has unrelated changes' >&2; exit 1; }
    git -C "$source_dir" apply "$patch"
fi
git -C "$source_dir" submodule update --init --depth 1 External/fmt External/xxhash External/range-v3 \
    External/unordered_dense External/rpmalloc Source/Common/cpp-optparse
dest="$out/kaihen-fex-2612.1"
mkdir -p "$dest"
build() {
    b="$out/build-fex-$1"
    cmake -S "$source_dir" -B "$b" -G Ninja \
        -DCMAKE_TOOLCHAIN_FILE="$source_dir/Data/CMake/toolchain_mingw.cmake" \
        -DMINGW_TRIPLE="$1-w64-mingw32" -DCMAKE_BUILD_TYPE=Release \
        -DOVERRIDE_VERSION=FEX-2612.1 -DOVERRIDE_HASH="$revision" -DENABLE_CCACHE=OFF \
        -DENABLE_LTO=OFF -DBUILD_TESTING=OFF -DBUILD_FEXCONFIG=OFF \
        -DENABLE_JEMALLOC_GLIBC_ALLOC=OFF -DENABLE_OFFLINE_TELEMETRY=OFF -DTUNE_CPU=none \
        -DFEX_HORIZON=ON -DFEX_HORIZON_ABI_DIR="$h/fex"
    cmake --build "$b" --target "$2" -j "${WINE_NX_JOBS:-6}"
    llvm-strip --strip-debug -o "$dest/lib$2.dll" "$b/Bin/lib$2.dll"
    python3 - "$h/fex/kaihen_abi.h" "$dest/lib$2.dll" <<'PY'
import re,sys,pathlib
tag=re.search(r'#define WINE_NX_FEX_STAGED_TAG "([^"]+)"',pathlib.Path(sys.argv[1]).read_text())[1]
with open(sys.argv[2],'ab') as out:
    out.write(tag.encode('ascii')+b'\0')
PY
}
build arm64ec arm64ecfex
build aarch64 wow64fex
AUTORUN="$h/.." python3 "$h/tests/check_fex_contract.py" "$dest/libarm64ecfex.dll" "$dest/libwow64fex.dll" "$@"
