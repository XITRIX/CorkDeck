"""Map the linked PE's actual sections at a different backing address.

This tests the guest/host address contract without running x86 instructions.
The console run exercises FEX and Wine.
"""
import ctypes
import os
from pathlib import Path
import struct
import subprocess
import sys
import tempfile

root = Path(__file__).resolve().parents[1]
data = Path(sys.argv[1]).read_bytes()
u32 = lambda b, off: struct.unpack_from('<I', b, off)[0]
nt = u32(data, 0x3c)
assert data[nt:nt+4] == b'PE\0\0'
machine, count = struct.unpack_from('<HH', data, nt+4)
optlen, flags = struct.unpack_from('<HH', data, nt+20)
assert machine == 0x14c and flags & 1
opt = nt + 24
guest, size = u32(data, opt+28), u32(data, opt+56)
assert guest == 0x400000 and size <= 0x10000
entry = guest + u32(data, opt+16)
sections = {}
for i in range(count):
    off = opt + optlen + 40*i
    name = data[off:off+8].rstrip(b'\0')
    vsize, rva, rawsize, raw = struct.unpack_from('<IIII', data, off+8)
    assert rva + vsize <= size and raw + rawsize <= len(data)
    sections[name] = (guest+rva, data[raw:raw+min(rawsize,vsize)])

with tempfile.TemporaryDirectory() as tmp:
    so = Path(tmp)/'guest.so'
    subprocess.run([os.environ.get('CC','cc'), '-I', str(root/'fex'), '-x', 'c',
                    '-shared', '-fPIC', '-o', str(so), '-'], check=True, input=b'''
#include "guest_image.h"
static struct nx_guest_image a;
int setup(uint32_t guest, uint32_t host, uint32_t size) {
    a = (struct nx_guest_image){guest,host,size};
    return nx_image_valid(a);
}
uint64_t forward(uint64_t p) { return nx_image_host(a,p); }
uint64_t reverse(uint64_t p) { return nx_image_guest(a,p); }
''')
    lib = ctypes.CDLL(str(so))
    for fn in (lib.forward,lib.reverse):
        fn.restype = ctypes.c_uint64
        fn.argtypes = [ctypes.c_uint64]
    for host in (0x0dfa0000,0x74000000):
        assert lib.setup(guest,host,size)
        image = bytearray(size)
        for va,contents in sections.values():
            start = lib.forward(va)-host
            assert start == va-guest
            image[start:start+len(contents)] = contents
        def read32(p):
            return u32(image,lib.forward(p)-host)
        text,code = sections[b'.text']
        assert text <= entry < text+len(code)
        assert image[lib.forward(entry)-host] == code[entry-text]
        base,values = sections[b'.data']
        pointers = [read32(p) for p in range(base,base+len(values)-3,4)]
        counter, = [v for v in pointers if base <= v < base+len(values) and read32(v)==36]
        call, = [v for v in pointers if text <= v < text+len(code)]
        assert lib.reverse(lib.forward(call)) == call
        struct.pack_into('<I',image,lib.forward(counter)-host,42)
        assert read32(counter)==42 and lib.forward(0x7bc00000)==0x7bc00000
        assert lib.forward(guest+size)==guest+size and lib.forward(0)==0
        print(f'PE32 entry {entry:#x}, data {counter:#x}, function {call:#x}, backing {host:#x} passed')
