#!/bin/sh
# Use the configured WoW64 build without changing its normal objects or DLL.
set -eu
cd "$(dirname "$0")"
export PATH="${WINE_NX_LLVM_MINGW:-$PWD/toolchains/llvm-mingw-20260505-ucrt-macos-universal}/bin:/opt/homebrew/opt/bison/bin:$PATH"
cd "${WINE_NX_PE_BUILD_DIR:-build-wine-amd64-pe}"
mkdir -p switch2/syswow64
sed -e 's|dlls/riched20/i386-windows/wrap\.o|dlls/riched20/i386-windows/wrap-switch2.o|g' \
    -e 's|dlls/riched20/i386-windows/editor\.o|dlls/riched20/i386-windows/editor-switch2.o|g' \
    -e 's|dlls/riched20/i386-windows/riched20\.dll|switch2/riched20.dll|g' Makefile > Makefile.riched20
echo 'dlls/riched20/i386-windows/wrap-switch2.o dlls/riched20/i386-windows/editor-switch2.o: i386_CFLAGS += -DWINE_NX_SIMPLE_RICHEDIT' >> Makefile.riched20
make -f Makefile.riched20 -j"${WINE_NX_JOBS:-8}" switch2/riched20.dll
llvm-strip --strip-debug -o switch2/syswow64/riched20.dll switch2/riched20.dll
