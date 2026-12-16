"""Check the actual runtime predicate for initial x64 Wine stub allocations."""
from pathlib import Path
import tempfile
import subprocess
source=(Path(__file__).resolve().parents[2]/"dlls/ntdll/unix/virtual.c").read_text()
i=source.index("static BOOL kaihen_guest_stub_page(")
fn=source[i:source.index("\n}",i)+2]
fixture=r"""
#include <assert.h>
#include <stddef.h>
typedef unsigned int BOOL, ULONG;
typedef size_t SIZE_T;
enum { FALSE=0,MEM_COMMIT=4096, MEM_RESERVE=8192, PAGE_EXECUTE_READWRITE=64,SEC_IMAGE=0x1000000 };
typedef size_t ULONG_PTR;
static void *slot;
static ULONG_PTR kaihen_ntdll_base;
static SIZE_T kaihen_ntdll_size;
static int guest=1;
static int horizon_uses_kaihen_guest_vm(void) {return guest;}
""" + fn + r"""
#define check() kaihen_guest_stub_page(&slot,65536,4096,64,0)
int main(void) {
    assert(!check());
    kaihen_ntdll_base=(ULONG_PTR)&slot-0x166ae8;
    kaihen_ntdll_size=0x1c0000;
    assert(check());
    /* Wreckfest loader trace: slot 0x180166ae8, size 0x10000, type 0x3000. */
    assert(kaihen_guest_stub_page(&slot,0x10000,0x3000,64,0));
    assert(!kaihen_guest_stub_page(&slot,0x10000,MEM_RESERVE,64,0));
    assert(!kaihen_guest_stub_page(&slot,0x10000,0x3000|0x200000,64,0));
    guest=0;assert(!check());guest=1;
    slot=&slot;assert(!check());slot=NULL;

    assert(!kaihen_guest_stub_page(&slot,65536,4096,64,1));
    assert(!kaihen_guest_stub_page(&slot,65536,4096|0x200000,64,0));
    assert(!kaihen_guest_stub_page(&slot,65536,4096,32,0));
    assert(!kaihen_guest_stub_page(&slot,4096,4096,64,0));
    kaihen_ntdll_base=(ULONG_PTR)&slot+1;assert(!check());
    kaihen_ntdll_base=(ULONG_PTR)&slot;
    kaihen_ntdll_size=sizeof(slot);assert(check());
    kaihen_ntdll_size--;assert(!check());
}
"""
with tempfile.TemporaryDirectory() as work:
    subprocess.run(["cc","-fsanitize=address,undefined","-x","c","-","-o","check"],
                   input=fixture,text=True,cwd=work,check=True)
    subprocess.run(["./check"],cwd=work,check=True)
print("Wine stub selection and exclusion checks passed")
