"""Test the actual PE reader with guest pages excluded from device I/O."""
from pathlib import Path
import subprocess
import tempfile
src = (Path(__file__).resolve().parents[2]/"dlls/ntdll/unix/virtual.c").read_text()
i = src.index("static NTSTATUS populate_kaihen_image_span(")
fn = src[src.index("static int kaihen_section_read_size("):src.index("\n}", i)+2]
horizon = (Path(__file__).resolve().parents[2]/"dlls/ntdll/unix/horizon.c").read_text()
start = horizon.index("BOOL horizon_back_image_data(")
back = horizon[start:horizon.index("\n}",start)+2]
fixture = r"""
#include <stdlib.h>
#include <unistd.h>
#include <errno.h>
#include <stdint.h>
#include <string.h>
#include <assert.h>
#include <sys/mman.h>
#define WINE_NX_KAIHEN_VM 1
#define ROUND_SIZE(a,b,m) (((b)+(m))&~(m))
enum { IMAGE_SCN_MEM_EXECUTE=1, IMAGE_SCN_MEM_SHARED=2, IMAGE_SCN_MEM_DISCARDABLE=4, IMAGE_SCN_CNT_CODE=8 };
typedef struct { unsigned VirtualAddress, SizeOfRawData, Characteristics; struct { unsigned VirtualSize; } Misc; } IMAGE_SECTION_HEADER;
typedef unsigned NTSTATUS;
typedef uint64_t ULONGLONG;
typedef size_t SIZE_T;
typedef uintptr_t ULONG_PTR;
enum {STATUS_SUCCESS,STATUS_NO_MEMORY,STATUS_INVALID_IMAGE_FORMAT,host_page_mask=4095};
#define min(a,b) ((a)<(b)?(a):(b))
#define anon_mmap_fixed(addr,span,p,f) memset(addr,0,span)
static unsigned char image[0xc0000] __attribute__((aligned(4096)));
static int calls;
static ssize_t test_read(int fd, void *p,size_t n,off_t off) {
    assert((uintptr_t)p-(uintptr_t)image>=sizeof(image));
    assert(n<=0x40000);
    if (!calls++) { errno=EINTR; return -1; }
    if (!fd) return 0;
    n=min(n,65531);
    for(size_t i=0;i<n;i++) ((unsigned char*)p)[i]=(off+i)%251;
    return n;
}
#define pread test_read
typedef int BOOL;
enum {TRUE=1,FALSE=0};
struct horizon_mapping { void *addr; size_t size; int reservation,file,section,prot; };
static struct horizon_mapping m={image,sizeof(image),1,0,0,PROT_NONE};
static int locked, reject, attempts;
#define pthread_mutex_lock(x) assert(!locked++)
#define pthread_mutex_unlock(x) assert(locked--==1)
static struct horizon_mapping *find_overlap_mapping(void *addr,size_t n) {assert(locked);return &m;}
static int replace_reservation_mapping(struct horizon_mapping *h,void *addr,size_t n,int prot,int map){
    assert(locked && h==&m && addr==image+4096 && n==8192 && prot==(PROT_READ|PROT_WRITE) && map);
    attempts++;
    return reject;
}
""" + back + fn + r"""
int main(void) {
    assert(!horizon_back_image_data(image+sizeof(image)-4096,8192));
    m.file=1; assert(!horizon_back_image_data(image+4096,8192)); m.file=0;
    m.section=1; assert(!horizon_back_image_data(image+4096,8192)); m.section=0;
    m.reservation=0; assert(!horizon_back_image_data(image+4096,8192)); m.reservation=1;
    assert(!attempts && !locked);
    reject=1; assert(!horizon_back_image_data(image+4096,8192));
    reject=0; assert(horizon_back_image_data(image+4096,8192));
    assert(attempts==2 && !locked);
    IMAGE_SECTION_HEADER sec[]={{4096,100,0,{0}},{8192,0,0,{4097}},{16384,10,1,{0}}};
    assert(kaihen_data_run(sec,3,20480,4095)==12288);
    assert(kaihen_data_run(sec,3,12288,4095)==4096);
    for(unsigned f=1;f<=8;f*=2){
        sec[1].Characteristics=f;
        assert(kaihen_data_run(sec,3,20480,4095)==4096);
        assert(!kaihen_data_run(sec+1,2,20480,4095));
    }
    sec[1].Characteristics=0;
    sec[1].VirtualAddress+=4096;
    assert(kaihen_data_run(sec,3,20480,4095)==4096);
    sec[1].VirtualAddress=8192;
    sec[1].Misc.VirtualSize=0x400000;
    assert(kaihen_data_run(sec,3,0x500000,4095)==4096);
    memset(image,0,sizeof(image));
    assert(!copy_kaihen_image_span(image,4096,1,1,100));
    assert(!copy_kaihen_image_span(image+4096,8192,1,101,4097));
    assert(image[0]==1 && image[99]==100 && !image[100] && image[4096]==101 && !image[8193]);
    calls=0;
    /* Real section geometry with an unpadded final sector. */
    SIZE_T bytes=0x39400, raw=0xa099800, declared=0x39248, eof=raw+declared;
    assert(kaihen_section_read_size(eof,raw,raw,declared,&bytes) && bytes==declared);
    assert(!populate_kaihen_image_span(image,0x3a000,1,raw,bytes));
    for(size_t i=0;i<0x3a000;i++) assert(image[i]==(i<declared?(raw+i)%251:0));
    bytes=0x39400;
    assert(!kaihen_section_read_size(eof-1,raw,raw,declared,&bytes));
    assert(!kaihen_section_read_size(raw,raw,raw,declared,&bytes));
    assert(kaihen_section_read_size(eof+440,raw,raw,declared,&bytes) && bytes==0x39400);
    bytes=512;
    assert(kaihen_section_read_size(547,512,515,32,&bytes) && bytes==35);
    bytes=0;
    assert(kaihen_section_read_size(0,0,0,0,&bytes));
    calls=0;
    assert(!populate_kaihen_image_span(image,sizeof(image),1,65536,sizeof(image)-17));
    for(size_t i=0;i<sizeof(image);i++)
        assert(image[i]==(i<sizeof(image)-17?(65536+i)%251:0));
    assert(populate_kaihen_image_span(image,sizeof(image),0,0,1)==STATUS_INVALID_IMAGE_FORMAT);
    assert(!populate_kaihen_image_span(image,sizeof(image),-1,0,0));
    assert(populate_kaihen_image_span(image,sizeof(image),1,0,sizeof(image)+1)==STATUS_INVALID_IMAGE_FORMAT);
}
"""
with tempfile.TemporaryDirectory() as work:
    subprocess.run(["cc","-fsanitize=address,undefined","-x","c","-","-o","read-test"],
                   input=fixture,text=True,cwd=work,check=True)
    subprocess.run(["./read-test"],cwd=work,check=True)
print("Native staging, short reads, EINTR, EOF, padding and size checks passed")
