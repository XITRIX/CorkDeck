#!/bin/sh
# Stage the Switch 2 CPU callbacks, GL clients, gamepad, SCM and security providers.
set -eu
cd "$(dirname "$0")"
export PATH="${WINE_NX_LLVM_MINGW:-$PWD/toolchains/llvm-mingw-20260505-ucrt-macos-universal}/bin:/opt/homebrew/opt/bison/bin:$PATH"
scm_makefile="$PWD/tools/switch2-scm.mk"
cd "${WINE_NX_PE_BUILD_DIR:-build-wine-amd64-pe}"
make -j"${WINE_NX_JOBS:-6}" -f Makefile -f "$scm_makefile" nxscm \
    dlls/sechost/i386-windows/sechost.dll \
    dlls/ntdll/aarch64-windows/ntdll.dll dlls/wow64/aarch64-windows/wow64.dll \
    dlls/opengl32/aarch64-windows/opengl32.dll dlls/opengl32/i386-windows/opengl32.dll \
    dlls/dinput/aarch64-windows/dinput.dll dlls/dinput/i386-windows/dinput.dll \
    dlls/dinput8/aarch64-windows/dinput8.dll dlls/dinput8/i386-windows/dinput8.dll \
    dlls/windows.gaming.input/aarch64-windows/windows.gaming.input.dll dlls/windows.gaming.input/i386-windows/windows.gaming.input.dll \
    dlls/secur32/aarch64-windows/secur32.dll dlls/secur32/i386-windows/secur32.dll
mkdir -p switch2/system32 switch2/syswow64
llvm-strip --strip-debug -o switch2/system32/nxscm.dll switch2/scm/aarch64/nxscm.dll
llvm-strip --strip-debug -o switch2/syswow64/nxscm.dll switch2/scm/i386/nxscm.dll
llvm-strip --strip-debug -o switch2/system32/sechost.dll switch2/scm/aarch64/sechost.dll
for name in ntdll wow64 opengl32 secur32 dinput dinput8 windows.gaming.input; do
    llvm-strip --strip-debug -o "switch2/system32/$name.dll" "dlls/$name/aarch64-windows/$name.dll"
done
for name in opengl32 secur32 sechost dinput dinput8 windows.gaming.input; do
    llvm-strip --strip-debug -o "switch2/syswow64/$name.dll" "dlls/$name/i386-windows/$name.dll"
done
