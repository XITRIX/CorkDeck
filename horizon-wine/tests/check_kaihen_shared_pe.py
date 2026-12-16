#!/usr/bin/env python3
"""Exercise the Switch PE section loop and Wine's file mapper on a 4 KiB guest."""
from pathlib import Path
import subprocess
import tempfile

src = (Path(__file__).resolve().parents[2] / "dlls/ntdll/unix/virtual.c").read_text()


def function(name):
    start = src.index(name)
    return src[start:src.index("\n}", start) + 2]


start = src.index("    for (i = pos = 0;", src.index("/* map all the sections */"))
loop = src[start:src.index("\n        if ((sec[i].Characteristics & IMAGE_SCN_MEM_SHARED)", start)]
fixture = r"""
#include <assert.h>
#include <stdint.h>
#include <string.h>
#include <errno.h>
#include <unistd.h>
#include <sys/mman.h>
#include <sys/stat.h>
#define __SWITCH__ 1
#define WARN_(x) ERR
#define ERR(...) ((void)0)
#define horizon_trace(...) ((void)0)
#define ROUND_SIZE(a,b,m) (((b)+((uintptr_t)(a)&(m))+(m))&~(uintptr_t)(m))
#define ROUND_ADDR(a,m) ((char *)((uintptr_t)(a)&~(uintptr_t)(m)))
#define min(a,b) ((a)<(b)?(a):(b))
typedef unsigned NTSTATUS;
typedef int BOOL;
typedef size_t SIZE_T;
typedef uint64_t ULONGLONG;
typedef struct { unsigned VirtualAddress, Size; } IMAGE_DATA_DIRECTORY;
typedef struct {
    unsigned VirtualAddress, PointerToRawData, SizeOfRawData, Characteristics;
    struct { unsigned VirtualSize; } Misc;
} IMAGE_SECTION_HEADER;
enum { FALSE, STATUS_INVALID_IMAGE_FORMAT, STATUS_NOT_SUPPORTED, STATUS_ACCESS_DENIED,
       STATUS_NO_MEMORY, STATUS_INVALID_PARAMETER, STATUS_SUCCESS=0 };
enum { IMAGE_SCN_MEM_SHARED=0x10000000, IMAGE_SCN_MEM_WRITE=0x80000000u,
       VPROT_COMMITTED=1, VPROT_READ=2, VPROT_WRITE=4, VPROT_WRITECOPY=8,
       P=4096, page_mask=P-1, host_page_mask=P-1 };
struct file_view { char *base; size_t size; };
static char image[P*12] __attribute__((aligned(P))), packed[P*5];
static int calls, fail_at, private_pages, occupied;
static void *test_map(char *addr, size_t size, int prot, int flags, int fd, off_t off)
{
    assert(fd==7 && off>=0 && off+size<=sizeof(packed));
    assert(prot==(PROT_READ|PROT_WRITE) && (flags&MAP_FIXED));
    assert(!(size%P) && !(off%P) && !((uintptr_t)addr%P));
    assert(addr>=image && addr+size<=image+sizeof(image));
    if (++calls==fail_at) { errno=ENOMEM; return MAP_FAILED; }
    for (size_t i=0; i<size; i+=P) {
        int bit=1<<((addr-image+i)/P);
        assert(!(occupied & bit)); /* no replacing part of an image */
        occupied |= bit;
        if (flags&MAP_PRIVATE) private_pages |= bit;
        else assert(flags&MAP_SHARED);
    }
    memcpy(addr,packed+off,size);
    return addr;
}
#define mmap test_map
static NTSTATUS populate_kaihen_image_span(char *addr, size_t size, int fd, off_t off, size_t bytes)
{
    assert(addr>=image && addr+size<=image+sizeof(image));
    memset(addr,fd==-1 ? 0 : 42,size);
    return STATUS_SUCCESS;
}
""" + function("static NTSTATUS map_file_into_view(") + function("static int kaihen_section_read_size(") + function(
    "static NTSTATUS map_kaihen_shared_section(") + r"""
static NTSTATUS run(IMAGE_SECTION_HEADER *sec, int count, int shared_fd, IMAGE_DATA_DIRECTORY *imports)
{
    struct { struct { int NumberOfSections; } FileHeader; } header={{count}}, *nt=&header;
    struct file_view v={image,sizeof(image)}, *view=&v;
    struct stat st={.st_size=0x2000};
    char *ptr=image;
    int i, kaihen_vm=1, fd=6;
    size_t align_mask=P-1, total_size=sizeof(image), kaihen_image_end=P;
    off_t pos;
    NTSTATUS status=STATUS_INVALID_IMAGE_FORMAT;
    calls=occupied=private_pages=0;
""" + loop + r"""
        assert(0);
    }
    return STATUS_SUCCESS;
done:
    return status;
}
int main(void)
{
    const unsigned shared=IMAGE_SCN_MEM_SHARED|IMAGE_SCN_MEM_WRITE;
    IMAGE_SECTION_HEADER sec[]={
        {P,0x400,0x200,0xd0000040u,{8}},
        {2*P,0x600,0x200,IMAGE_SCN_MEM_SHARED,{12}},
        {4*P,0,0,shared,{4*P}},
        {8*P,0,0,IMAGE_SCN_MEM_WRITE,{P}},
    };
    memset(image,1,sizeof(image));
    for (int i=0;i<5;i++) packed[i*P]=10+i;
    IMAGE_DATA_DIRECTORY imports={6*P-8,16};
    assert(!run(sec,4,7,&imports));
    assert(calls==4 && private_pages==((1<<5)|(1<<6)));
    assert(image[P]==10 && image[P+8]==0 && image[2*P]==42 && image[3*P]==0);
    for (int i=0;i<4;i++) assert(image[(4+i)*P]==11+i);
    assert(image[8*P]==42);
    assert(!run(sec,4,7,NULL) && calls==2 && !private_pages);
    imports=(IMAGE_DATA_DIRECTORY){4*P,UINT32_MAX};
    assert(!run(sec,4,7,&imports) && private_pages==0xf0);
    imports=(IMAGE_DATA_DIRECTORY){5*P,8};
    for (fail_at=1;fail_at<=4;fail_at++)
        assert(run(sec,4,7,&imports)==STATUS_NO_MEMORY && calls==fail_at);
    fail_at=0;
    assert(run(sec,4,-1,NULL)==STATUS_INVALID_IMAGE_FORMAT && !calls);
    sec[0].PointerToRawData=0x1e01;
    assert(run(sec,4,7,NULL)==STATUS_INVALID_IMAGE_FORMAT && !calls);
    sec[0].PointerToRawData=0x400;
    sec[1].VirtualAddress=P;
    assert(run(sec,4,7,NULL)==STATUS_INVALID_IMAGE_FORMAT && calls==1);
}
"""
with tempfile.TemporaryDirectory() as work:
    subprocess.run(["cc", "-fsanitize=address,undefined", "-x", "c", "-", "-o", "sections"],
                   cwd=work, input=fixture, text=True, check=True)
    subprocess.run(["./sections"], cwd=work, check=True)
print("PE shared section offsets, gaps, import isolation, bounds and mapping failures passed")
