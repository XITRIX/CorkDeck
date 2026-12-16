"""Test the actual PE reader with guest pages excluded from device I/O."""
from pathlib import Path
import subprocess
import tempfile
src = (Path(__file__).resolve().parents[2]/"dlls/ntdll/unix/virtual.c").read_text()
i = src.index("static NTSTATUS populate_kaihen_image_span(")
fn = src[i:src.index("\n}", i)+2]
fixture = r"""
#include <stdlib.h>
#include <unistd.h>
#include <errno.h>
#include <stdint.h>
#include <string.h>
#include <assert.h>
#include <sys/mman.h>
typedef unsigned NTSTATUS;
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
""" + fn + r"""
int main(void) {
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
