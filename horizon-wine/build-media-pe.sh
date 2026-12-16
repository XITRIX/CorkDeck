#!/bin/sh
# Build the ARM64X Media Foundation transforms without the Unix GStreamer
# plugin. CorkDeck supplies their Unix call table in media_unix.c.
set -eu
root=$(CDPATH= cd -- "$(dirname -- "$0")/.." && pwd)
if [ -n "${WINE_NX_LLVM_MINGW:-}" ]; then
    export PATH="$WINE_NX_LLVM_MINGW/bin:$PATH"
fi
if [ -d /opt/homebrew/opt/bison/bin ]; then
    export PATH="/opt/homebrew/opt/bison/bin:$PATH"
fi
for tool in arm64ec-w64-mingw32-clang aarch64-w64-mingw32-clang llvm-strip; do
    command -v "$tool" >/dev/null || { echo "Missing $tool, set WINE_NX_LLVM_MINGW" >&2; exit 1; }
done
mkdir -p "$root/horizon-wine/build-media-pe"
cd "$root/horizon-wine/build-media-pe"
if [ ! -f Makefile ]; then
    ../../configure --enable-archs=aarch64,arm64ec --enable-winegstreamer \
        --disable-tests --without-x --without-freetype --without-alsa --without-pulse \
        --without-dbus --without-fontconfig --without-udev --without-usb \
        --without-gstreamer --without-vulkan
fi
dll=dlls/winegstreamer/aarch64-windows/winegstreamer.dll
make -j"${WINE_NX_JOBS:-8}" "$dll"
mkdir -p system32
llvm-strip --strip-debug -o system32/winegstreamer.dll "$dll"
echo "$PWD/system32/winegstreamer.dll"
