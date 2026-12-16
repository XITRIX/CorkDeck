#!/bin/sh
# Usage: WINE_NX_LLVM_MINGW=/path/to/llvm-mingw sh tests/check_guest_image.sh /path/to/output
set -eu
cd "$(dirname "$0")/.."
dest=${1:?Pass an output directory for the fixed PE32 test}
mkdir -p "$dest"
if [ -n "${WINE_NX_LLVM_MINGW:-}" ]; then export PATH="$WINE_NX_LLVM_MINGW/bin:$PATH"; fi
"${CC:-cc}" -std=c11 -Wall -Wextra -Werror -fsanitize=undefined tests/guest_image.c -o "$dest/guest-image-range"
"$dest/guest-image-range"
i686-w64-mingw32-clang -Os -nostdlib -fno-stack-protector \
    -Wl,--entry,_entry,--image-base,0x400000,--disable-dynamicbase,--disable-reloc-section,--subsystem,console \
    -o "$dest/guest-image-test.exe" tests/guest_image_win32.c -lkernel32
llvm-readobj --file-headers --coff-imports "$dest/guest-image-test.exe" > "$dest/guest-image-test.headers"
grep 'IMAGE_FILE_RELOCS_STRIPPED' "$dest/guest-image-test.headers"
grep 'ImageBase: 0x400000$' "$dest/guest-image-test.headers"
grep 'BaseRelocationTableSize: 0x0$' "$dest/guest-image-test.headers"
if grep -q IMAGE_DLLCHARACTERISTICS_DYNAMIC_BASE "$dest/guest-image-test.headers"; then exit 1; fi
echo 'On Switch, launch guest-image-test.exe with FEX. Expect GUEST-IMAGE PASS and exit code 0.'
python3 tests/check_guest_image_pe.py "$dest/guest-image-test.exe"
