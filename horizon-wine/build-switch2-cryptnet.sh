#!/bin/sh
# Use Wine's ARM64X tools and import libraries from the media PE build.
set -eu
cd "$(dirname "$0")"
export PATH="${WINE_NX_LLVM_MINGW:-$PWD/toolchains/llvm-mingw-20260505-ucrt-macos-universal}/bin:/opt/homebrew/opt/bison/bin:$PATH"
test -f build-media-pe/Makefile || sh build-media-pe.sh
cd build-media-pe
mkdir -p switch2
dll=switch2/cryptnet.dll
# Bind WinINet at load time instead of crossing the AMD64 delay thunk
# for each new request function. Leave the normal Wine recipe intact.
sed -e '/^dlls\/cryptnet\/aarch64-windows\/cryptnet.dll:/,/^dlls\/cryptnet\/aarch64-windows\/libcryptnet.a:/s/-Wl,-delayload,wininet.dll //' \
    -e 's|dlls/cryptnet/aarch64-windows/cryptnet.dll|switch2/cryptnet.dll|g' \
    -e 's|/cryptnet_main\.o|/cryptnet_main-switch2.o|g' Makefile > Makefile.cryptnet
cat >> Makefile.cryptnet <<'EOF'
dlls/cryptnet/aarch64-windows/cryptnet_main-switch2.o: aarch64_CFLAGS += -DWINE_NX_SYNC_CRYPTNET
dlls/cryptnet/arm64ec-windows/cryptnet_main-switch2.o: arm64ec_CFLAGS += -DWINE_NX_SYNC_CRYPTNET
EOF
make -f Makefile.cryptnet -j8 -W ../../dlls/cryptnet/cryptnet_main.c "$dll"
mkdir -p system32
llvm-strip --strip-debug -o system32/cryptnet.dll "$dll"
