#!/usr/bin/env python3
"""Replay a VirtualQuery walk through the PE32 alias and its host mapping."""
from pathlib import Path
import subprocess
import tempfile

root = Path(__file__).resolve().parents[2]
src = (root / "dlls/wow64/virtual.c").read_text()
start = src.index("static void basic_memory_info_32(")
end = src.index("\n}", start) + 2
fixture = r'''
#include <assert.h>
#include <stdint.h>
#include <stdio.h>
#include "guest_image.h"
typedef uint32_t ULONG;
typedef uintptr_t ULONG_PTR;
typedef int BOOL;
typedef struct {
    void *BaseAddress, *AllocationBase;
    size_t RegionSize;
    ULONG State, AllocationProtect, Protect, Type;
} MEMORY_BASIC_INFORMATION;
typedef struct {
    ULONG BaseAddress, AllocationBase, AllocationProtect, RegionSize, State, Protect, Type;
} MEMORY_BASIC_INFORMATION32;
#define MEM_RESERVE 0x2000
#define min(a,b) ((a)<(b)?(a):(b))
#define __aarch64__ 1
struct nx_guest_image __wine_nx_guest_image_v1 = {0x400000,0xdfb0000,0xb26000};
static ULONG_PTR highest_user_address = 0x7ffeffff;
''' + src[start:end] + r'''
static MEMORY_BASIC_INFORMATION32 query(ULONG requested, int local)
{
    struct nx_guest_image a = __wine_nx_guest_image_v1;
    uintptr_t base = (local ? nx_image_host(a,requested) : requested) & ~(uintptr_t)4095;
    MEMORY_BASIC_INFORMATION info = {.BaseAddress=(void *)base, .State=MEM_RESERVE};
    MEMORY_BASIC_INFORMATION32 out;
    if (base < 0x8000000) info.RegionSize = 0x8000000-base;
    else if (base < a.host) info.RegionSize = a.host-base;
    else if (base < a.host+a.size)
    {
        info.State=0x1000;
        info.Type=0x1000000;
        info.AllocationBase=(void *)(uintptr_t)a.host;
        info.Protect=info.AllocationProtect=0x20;
        info.RegionSize=(base == a.host ? 4096 : a.host+a.size-base);
    }
    else info.RegionSize = 0x8000000000ULL-base;
    basic_memory_info_32(&out,&info,requested,local);
    return out;
}
int main(void)
{
    struct nx_guest_image a=__wine_nx_guest_image_v1;
    const ULONG starts[]={0,a.guest,a.guest+4096,a.guest+a.size,0x8000000,a.host,a.host+4096,a.host+a.size};
    uint64_t cursor=0;
    for (unsigned i=0;i<sizeof(starts)/sizeof(starts[0]);i++)
    {
        assert(cursor==starts[i]);
        MEMORY_BASIC_INFORMATION32 out=query(cursor+1,1);
        assert(out.BaseAddress==cursor && out.RegionSize && !(out.RegionSize%4096));
        if (i==1 || i==2 || i==5 || i==6) {
            assert(out.AllocationBase==(i<3?a.guest:a.host));
            assert(out.Protect==0x20 && out.AllocationProtect==0x20 && out.Type==0x1000000);
        }
        if (i==3) assert(out.AllocationBase==a.guest+a.size);
        cursor+=out.RegionSize;
    }
    assert(cursor==highest_user_address+1);
    assert(query(a.guest-1,1).RegionSize==4096);
    assert(query(a.guest+a.size-1,1).RegionSize==4096);
    assert(query(0,0).RegionSize==0x8000000);
    assert(query(a.host,0).BaseAddress==a.host);
    assert(query(highest_user_address,1).RegionSize==4096);
    __wine_nx_guest_image_v1.size=0;
    assert(query(0,1).RegionSize==0x8000000);
    puts("WoW64 forward walk, image boundaries, remote and unaliased queries passed");
}
'''
with tempfile.TemporaryDirectory() as tmp:
    path = Path(tmp) / "walk.c"
    path.write_text(fixture)
    subprocess.run(["cc", "-std=c11", "-Wall", "-Wextra", "-Werror", "-fsanitize=address,undefined",
                    "-I", str(root / "horizon-wine/fex"), str(path), "-o", str(path.with_suffix(""))], check=True)
    subprocess.run([str(path.with_suffix(""))], check=True)
