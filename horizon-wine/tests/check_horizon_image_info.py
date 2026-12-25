#!/usr/bin/env python3
"""Run the Horizon server's PE image reader (horizon_server_read_pe_image_info)
on synthetic images and the ARM64X ntdll produced by the multi-arch build.

It must size images as wineserver's get_image_params does: SizeOfImage rounded
up to the section alignment, at least a page, and the header mapping ending at
the first section. NFS Most Wanted Black Edition's speed.exe has a SizeOfImage
that ends inside its last section's page, and loading it failed with
STATUS_INVALID_IMAGE_FORMAT."""
from pathlib import Path
import os
import struct
import subprocess
import tempfile

root = Path(__file__).resolve().parents[2]
source = (root / 'dlls/ntdll/unix/horizon.c').read_text()


def block(marker):
    start = source.index(marker)
    end = source.index('{', start) + 1
    depth = 1
    while depth:
        depth += (source[end] == '{') - (source[end] == '}')
        end += 1
    return source[start:end]


fixture = f'''
#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <fcntl.h>
#include <unistd.h>
#include <sys/stat.h>
#include "ntstatus.h"
#define WIN32_NO_STATUS
#include "wine/server_protocol.h"
#include "winternl.h"
static unsigned short horizon_process_machine = IMAGE_FILE_MACHINE_I386;
static unsigned int horizon_server_errno_status( int error ) {{ return 0xc0000000u | (unsigned int)error; }}
static int is_machine_64bit( WORD m ) {{ return m == IMAGE_FILE_MACHINE_ARM64 || m == IMAGE_FILE_MACHINE_AMD64; }}
#include "horizon_pe_image.h"
static int build_shared_mapping( struct mapping *pe, size_t mask, int fd, IMAGE_SECTION_HEADER *sec, unsigned count )
{{
    return 1;
}}
{block('static unsigned int horizon_server_utf16_name_len(')}
{block('static void horizon_server_write_utf16_name(')}
{block('static unsigned char *horizon_image_reply(')}
#include <assert.h>
static void test_reply(void)
{{
    struct mapping pe = {{ .ver_len = 4, .ver_res = "abcd", .exp_len = 2, .exp_name = "ef" }};
    unsigned int base = sizeof(pe.image);
    for (unsigned int limit = 0; limit <= base + 14; limit++)
    {{
        struct get_mapping_info_reply r = {{0}};
        unsigned char *data = horizon_image_reply( &pe, "xy", limit, &r );
        assert( r.total == base + 10 && r.__header.reply_size <= limit );
        assert( r.ver_len == (limit >= base + 4 ? 4 : 0) );
        assert( r.name_len == (limit >= base + 8 ? 4 : 0) );
        if (r.ver_len) assert( !memcmp( data + base, "abcd", 4 ) );
        if (r.name_len) assert( !memcmp( data + base + 4, "x\\0y\\0", 4 ) );
        if (limit >= r.total) assert( !memcmp( data + base + 8, "ef", 2 ) );
        free( data );
    }}
}}
static void test_private_image( const char *path, const char *invalid )
{{
    struct horizon_x86_space a = {{0}}, b = {{0}};
    struct pe_image_info info = {{0}};
    int fd = open( path, O_RDONLY );
    assert( fd != -1 && lseek( fd, 7, SEEK_SET ) == 7 );
    horizon_process_machine = IMAGE_FILE_MACHINE_AMD64;
    unsigned int status = horizon_x86_stage_image( fd, 76, 80, &a, &info );
    if (status) fprintf(stderr, "stage failed %08x\\n",status);
    assert(!status);
    assert(!horizon_x86_stage_image( fd, 84, 88, &b, &info ));
    assert(lseek(fd,0,SEEK_CUR)==7);
    close(fd);
    assert(horizon_process_machine==IMAGE_FILE_MACHINE_AMD64 && info.machine==IMAGE_FILE_MACHINE_I386);
    assert(a.image.base==b.image.base && a.image.data!=b.image.data && !memcmp(a.image.data,"MZ",2));
    assert(!memcmp(a.image.data,b.image.data,a.image.size));
    assert(horizon_x86_translate(&a,a.entry,1,HX_EXEC));
    assert(!horizon_x86_translate(&a,a.image.base,1,HX_WRITE));
    assert(!horizon_x86_translate(&a,0x100000000ull+a.entry,1,HX_READ));
    assert(!horizon_x86_translate(&a,a.entry,(size_t)-1,HX_READ));
    assert(!horizon_x86_translate(&a,a.stack_top-1,2,HX_WRITE));
    assert(!horizon_x86_translate(&a,a.stack.base-1,1,HX_WRITE));
    TEB32 *ta=horizon_x86_translate(&a,a.teb,sizeof(TEB32),HX_WRITE);
    TEB32 *tb=horizon_x86_translate(&b,b.teb,sizeof(TEB32),HX_WRITE);
    assert(ta && tb && ta!=tb && ta->Peb==tb->Peb && ta->Tib.Self==a.teb);
    assert(ta->ClientId.UniqueProcess==76 && tb->ClientId.UniqueProcess==84);
    PEB32 *peb=horizon_x86_translate(&a,ta->Peb,sizeof(PEB32),HX_READ);
    assert(peb && peb->ImageBaseAddress==info.base);
    ta->LastErrorValue=1234;
    assert(!tb->LastErrorValue);
    unsigned *sa=horizon_x86_translate(&a,a.stack_top-4,4,HX_WRITE);
    unsigned *sb=horizon_x86_translate(&b,b.stack_top-4,4,HX_READ);
    assert(sa && sb && sa!=sb && !*sb);
    *sa=0x5a5a;
    assert(!*sb);
    fd=open(invalid,O_RDONLY);
    assert(fd!=-1 && horizon_x86_stage_image(fd,76,80,&a,&info));
    close(fd);
    assert(*sa==0x5a5a && ta->LastErrorValue==1234);
    horizon_x86_release(&a);
    assert(!horizon_x86_translate(&a,0x400000,1,HX_READ));
    assert(horizon_x86_translate(&b,b.entry,1,HX_EXEC));
    horizon_x86_release(&b);
}}
int main( int argc, char **argv )
{{
    int i;

    test_reply();
    if (argc < 2) return 2;
    if (argc==4 && !strcmp(argv[1],"private")) {{ test_private_image(argv[2],argv[3]); return 0; }}
    horizon_process_machine = strtoul( argv[1], NULL, 16 );
    for (i = 2; i < argc; i++)
    {{
        struct mapping pe = {{0}};
        int fd = open( argv[i], O_RDONLY );
        assert( lseek(fd, 7, SEEK_SET) == 7 );
        unsigned int status = horizon_server_read_pe_image_info( fd, &pe );
        struct pe_image_info info = pe.image;
        assert( lseek(fd, 0, SEEK_CUR) == 7 );

        printf( "%d %08x %x %x %x %x %x %x %x %x %x %x %x\\n", i - 2, status,
                info.map_size, info.header_map_size, info.image_flags, info.alignment, info.machine,
                info.is_hybrid, info.contains_code, info.loader_flags, info.header_size,
                info.wine_builtin, info.wine_fakedll );
        horizon_image_cleanup( &pe );
        close( fd );
    }}
    return 0;
}}
'''


def pe32(path, size_of_image, sections, section_alignment=0x1000, size_of_headers=0x1000):
    """An i386 PE: sections are (virtual address, virtual size, raw pointer, raw size)."""
    opt = bytearray(224)
    struct.pack_into('<H', opt, 0, 0x10b)
    struct.pack_into('<I', opt, 16, 0x1000)                      # entry point
    struct.pack_into('<I', opt, 28, 0x400000)                    # image base
    struct.pack_into('<II', opt, 32, section_alignment, 0x200)  # section, file alignment
    struct.pack_into('<III', opt, 56, size_of_image, size_of_headers, 0)
    struct.pack_into('<H', opt, 68, 2)
    struct.pack_into('<I', opt, 92, 16)
    headers = bytearray(0x40)
    headers[0:2] = b'MZ'
    struct.pack_into('<I', headers, 0x3c, 0x40)
    headers += b'PE\0\0' + struct.pack('<HHIIIHH', 0x14c, len(sections), 0, 0, 0, len(opt), 0x10f) + opt
    for i, (va, vsize, raw, rawsize) in enumerate(sections):
        headers += struct.pack('<8sIIIIIIHHI', b'.s%d' % i, vsize, va, rawsize, raw, 0, 0, 0, 0,
                               0x60000020 if i == 0 else 0x40000040)
    end = max([0x1000] + [raw + rawsize for _, _, raw, rawsize in sections])
    path.write_bytes(bytes(headers) + bytes(end - len(headers)))


def pe64(path, machine, hybrid=False, truncate_cfg=False, builtin=False):
    """A PE32+ image with one section and optional ARM64X load-config metadata."""
    pe_offset = 0x80
    opt = bytearray(240)
    struct.pack_into('<H', opt, 0, 0x20b)
    struct.pack_into('<I', opt, 4, 0x100)
    struct.pack_into('<I', opt, 16, 0x1000)
    struct.pack_into('<Q', opt, 24, 0x180000000)
    struct.pack_into('<II', opt, 32, 0x1000, 0x200)
    struct.pack_into('<II', opt, 56, 0x2000, 0x400)
    struct.pack_into('<HH', opt, 68, 2, 0x140)
    struct.pack_into('<QQ', opt, 72, 0x100000, 0x1000)
    struct.pack_into('<I', opt, 108, 16)
    struct.pack_into('<II', opt, 112 + 5 * 8, 0x1200, 0x10)
    if hybrid:
        struct.pack_into('<II', opt, 112 + 10 * 8, 0x1100, 0xd0)

    headers = bytearray(pe_offset)
    headers[0:2] = b'MZ'
    struct.pack_into('<I', headers, 0x3c, pe_offset)
    if builtin:
        headers[0x40:0x51] = b'Wine builtin DLL\0'
    headers += b'PE\0\0' + struct.pack('<HHIIIHH', machine, 1, 0, 0, 0, len(opt), 0x2022) + opt
    headers += struct.pack('<8sIIIIIIHHI', b'.text', 0x1000, 0x1000, 0x400, 0x400,
                           0, 0, 0, 0, 0x60000020)
    image = headers + bytes(0x800 - len(headers))
    if hybrid:
        cfg = bytearray(0xd0)
        struct.pack_into('<I', cfg, 0, len(cfg))
        struct.pack_into('<Q', cfg, 0xc8, 0x180001800)
        image[0x500:0x500 + len(cfg)] = cfg
        if truncate_cfg:
            image = image[:0x540]
    path.write_bytes(image)


with tempfile.TemporaryDirectory(prefix='wine-nx-image-info-') as tmp:
    tmp = Path(tmp)
    (tmp / 'test.c').write_text(fixture)
    subprocess.run(['python3', root / 'horizon-wine/tools/wine_server_image.py', tmp / 'wine_server_image.inc'], check=True)
    subprocess.run(['cc', '-D__WINESRC__', '-DWINE_UNIX_LIB', '-I', str(root / 'include'), '-I', str(tmp),
                    '-I', str(root / 'dlls/ntdll/unix'), '-fno-sanitize-recover=all', '-g', '-Wall', '-Werror', '-Wno-unused-function', '-fsanitize=address,undefined',
                    str(tmp / 'test.c'), '-o', str(tmp / 'test')], check=True)

    # SizeOfImage 0x678e4e: the last section's page runs to 0x679000 (speed.exe's layout).
    pe32(tmp / 'unaligned.exe', 0x678e4e, [(0x1000, 0x48e2a5, 0x1000, 0x1000), (0x638000, 0x40e4e, 0x2000, 0x1000)])
    pe32(tmp / 'aligned.exe', 0x532000, [(0x1000, 0x1000, 0x1000, 0x1000)])
    pe32(tmp / 'align64k.exe', 0x21000, [(0x10000, 0x1000, 0x1000, 0x1000)], section_alignment=0x10000)
    pe32(tmp / 'late-section.exe', 0x4000, [(0x2000, 0x1000, 0x400, 0x200)], size_of_headers=0x400)
    pe32(tmp / 'flat.exe', 0x3000, [(0x400, 0x200, 0x400, 0x200)], section_alignment=0x200)
    pe32(tmp / 'wraps.exe', 0xfffff001, [(0x1000, 0x1000, 0x1000, 0x1000)])
    pe64(tmp / 'amd64.dll', 0x8664, builtin=True)
    pe64(tmp / 'arm64x.dll', 0xaa64, hybrid=True, builtin=True)
    pe64(tmp / 'truncated-cfg.dll', 0xaa64, hybrid=True, truncate_cfg=True)

    damaged = (tmp / 'aligned.exe').read_bytes()[:-512]
    (tmp / 'short.exe').write_bytes(damaged)
    for invalid in ('short.exe', 'amd64.dll', 'wraps.exe', 'flat.exe'):
        subprocess.run([tmp / 'test', 'private', tmp / 'aligned.exe', tmp / invalid],check=True)
    if real := os.environ.get('WINE_NX_PE32_HELPER'):
        subprocess.run([tmp / 'test', 'private', real, tmp / 'short.exe'],check=True)
        print("Private x86 helper image and independent process environments passed")

    def run(machine, labels, paths):
        out = subprocess.run([str(tmp / 'test'), f'{machine:x}'] + [str(p) for p in paths], check=True,
                             capture_output=True, text=True).stdout.splitlines()
        return {labels[int(line.split()[0])]: [int(v, 16) for v in line.split()[1:]] for line in out}

    for name, flags in [('il', 1), ('required', 3), ('preferred', 0x20001), ('mixed', 0)]:
        path = tmp / (name + '.exe')
        image = bytearray((tmp / 'aligned.exe').read_bytes())
        struct.pack_into('<II', image, 0x40 + 24 + 96 + 14 * 8, 0x1100, 72)
        struct.pack_into('<IHHIII', image, 0x1100, 72, 2, 5, 0, 0, flags)
        path.write_bytes(image)
    managed = ['il', 'required', 'preferred', 'mixed']
    rows = run(0x14c, managed, [tmp / (n + '.exe') for n in managed])
    for name, expected in zip(managed, (3, 2, 0x23, 0)):
        assert rows[name][0] == 0 and rows[name][8] == 1 and rows[name][3] == expected, rows[name]

    if samples := os.environ.get('WINE_NX_PE32_SAMPLES'):
        for name, row in run(0x14c, samples.split(os.pathsep), samples.split(os.pathsep)).items():
            assert row[0] == 0, (name, row)
            print(Path(name).name, 'size', hex(row[1]), 'flags', hex(row[3]), 'CLR', row[8])

    names = ['unaligned', 'aligned', 'align64k', 'late-section', 'flat', 'wraps']
    rows = run(0x14c, names, [tmp / (n + '.exe') for n in names])

    assert rows['unaligned'][:3] == [0, 0x679000, 0x1000], rows['unaligned']
    assert rows['aligned'][:3] == [0, 0x532000, 0x1000], rows['aligned']
    assert rows['align64k'][:3] == [0, 0x30000, 0x10000], rows['align64k']
    assert rows['late-section'][:3] == [0, 0x4000, 0x2000], rows['late-section']
    assert rows['flat'][0] == 0 and rows['flat'][3] & 0x08, rows['flat']
    assert rows['wraps'][0] == 0xc000007b, rows['wraps']

    rows = run(0x8664, ['amd64', 'arm64x', 'truncated'],
               [tmp / 'amd64.dll', tmp / 'arm64x.dll', tmp / 'truncated-cfg.dll'])
    assert rows['amd64'][0] == 0 and rows['amd64'][5] == 0x8664, rows['amd64']
    assert rows['amd64'][3] & 0x04 and rows['amd64'][10] == 1, rows['amd64']
    assert rows['arm64x'][0] == 0 and rows['arm64x'][5:8] == [0xaa64, 1, 1], rows['arm64x']
    assert rows['arm64x'][3] & 0x04 and rows['arm64x'][10] == 1, rows['arm64x']
    assert rows['truncated'][0] == 0 and rows['truncated'][6] == 0, rows['truncated']
    assert run(0x14c, ['amd64'], [tmp / 'amd64.dll'])['amd64'][0] == 0xc000007b

    default_real = root / 'horizon-wine/toolchains/build-wine-amd64-pe/dlls/ntdll/aarch64-windows/ntdll.dll'
    real = Path(os.environ.get('WINE_NX_IMAGE_INFO_EXE', default_real))
    if real.is_file():
        row = run(0x8664, ['real'], [real])['real']
        status, map_size, header_map_size = row[:3]
        assert status == 0 and map_size % 0x1000 == 0 and header_map_size <= map_size, row
        assert row[3] & 0x04 and row[5:8] == [0xaa64, 1, 1] and row[10] == 1, row
        print(f'{real}: map size {map_size:#x}, header map {header_map_size:#x}, ARM64X metadata found')

print('Image info: range, machine, ARM64X, signatures, truncation and overflow passed')
