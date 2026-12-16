#!/usr/bin/env python3
"""Exercise both DXVK texture APIs with a mock allocator and optional Win32 sharing."""
from pathlib import Path
import subprocess
import sys
import tempfile

root = Path(__file__).resolve().parents[1]
patch = root / 'dxvk-shared-texture.patch'
relative = Path('src/d3d11/d3d11_device.cpp')
sources = [Path(p) for p in sys.argv[1:]] or [root / 'vendor/dxvk', root / 'toolchains/dxvk-321']
for source in sources:
    with tempfile.TemporaryDirectory() as tmp:
        work = Path(tmp)
        path = work / relative
        path.parent.mkdir(parents=True)
        path.write_bytes(subprocess.check_output(['git', 'show', 'HEAD:' + str(relative)], cwd=source))
        subprocess.run(['git', 'apply', str(patch)], cwd=work, check=True)
        text = path.read_text()
        start = text.index('D3D11Device::CreateTexture2D(')
        end = text.index('D3D11Device::CreateTexture3D(', start)
        methods = text[start:end]
        assert methods.count('InitReturnPtr(ppTexture2D);') == 2
        assert methods.count('CreateTexture2DBase(') == 3
        check = methods[methods.index('if (FAILED(hr))', methods.index('::CreateTexture2DBase(')):
                        methods.index('try {', methods.index('::CreateTexture2DBase('))]
        fixture = r'''
#include <cassert>
using UINT = unsigned;
enum { D3D11_RESOURCE_MISC_SHARED=2, D3D11_RESOURCE_MISC_SHARED_KEYEDMUTEX=256,
       D3D11_RESOURCE_MISC_SHARED_NTHANDLE=2048, DXGI_ERROR_UNSUPPORTED=-2, S_FALSE=1 };
struct Logger { static void warn(const char*) {} };
struct Device {
    bool khrExternalMemoryWin32;
    Device& features() { return *this; }
};
#define FAILED(hr) ((hr)<0)
int allocate(Device *m_dxvkDevice, UINT flags, bool ppTexture2D, int hr) {
    struct { UINT MiscFlags; } desc = {flags};
''' + check + r'''
    return 0; // would allocate
}
int main() {
    for (int capable=0; capable<2; ++capable)
    for (int output=0; output<2; ++output)
    for (int bits=0; bits<8; ++bits) {
        Device device{bool(capable)};
        UINT flags = 1 | (bits&1 ? 2 : 0) | (bits&2 ? 256 : 0) | (bits&4 ? 2048 : 0);
        assert(allocate(&device, flags, output, -9) == -9);
        assert(allocate(&device, flags, output, 0) ==
               (bits && !capable ? DXGI_ERROR_UNSUPPORTED : output ? 0 : S_FALSE));
    }
}
'''
        subprocess.run(['c++', '-std=c++17', '-Wall', '-Werror', '-x', 'c++', '-', '-o', 'check'],
                       input=fixture, text=True, cwd=work, check=True)
        subprocess.run([work / 'check'], check=True)
        print(source.name, '64 texture validation cases passed')
