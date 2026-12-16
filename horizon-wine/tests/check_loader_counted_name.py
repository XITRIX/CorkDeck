"""Run Wine's counted DLL-name preparation against a real guard page."""
from pathlib import Path
import subprocess
import tempfile

source = (Path(__file__).resolve().parents[2] / "dlls/ntdll/loader.c").read_text()
fn = source[source.index("NTSTATUS WINAPI DECLSPEC_HOTPATCH LdrLoadDll("):]
body = fn[fn.index("    WCHAR local_name"):fn.index('    wine_nx_trace( "[NXLDR] enter')]
fixture = r"""
#include <assert.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <unistd.h>
typedef uint16_t WCHAR;
typedef void *HMODULE;
typedef struct { uint16_t Length; WCHAR *Buffer; } counted;
#define STATUS_NO_MEMORY 2
#define STATUS_INVALID_PARAMETER 1
#define wine_nx_restore_pe_teb() ((void)0)
static int fail;
#define RtlAllocateHeap(heap,flags,n) (fail ? NULL : malloc(n))
static int run(counted *libname) {
""" + body + r"""
    assert(name[libname->Length / sizeof(WCHAR)]==0);
    assert(!memcmp(name,libname->Buffer,libname->Length));
    if (name!=local_name) free(name);
    return 0;
}
int main(void) {
    size_t page=sysconf(_SC_PAGESIZE);
    char *p=mmap(NULL,2*page,PROT_READ|PROT_WRITE,MAP_ANON|MAP_PRIVATE,-1,0);
    assert(p!=MAP_FAILED && !mprotect(p+page,page,PROT_NONE));
    memset(p,65,page);
    unsigned lengths[]={24,254,256,512};
    for(unsigned i=0;i<4;i++) {
        counted s={lengths[i],(WCHAR *)(p+page-lengths[i])};
        fail=0;
        assert(!run(&s));
        fail=1;
        assert(run(&s)==(s.Length>=256 ? STATUS_NO_MEMORY : 0));
        s.Length++;
        assert(run(&s)==STATUS_INVALID_PARAMETER);
    }
    munmap(p,page*2);
}
"""
with tempfile.TemporaryDirectory() as d:
    subprocess.run(["cc","-x","c","-","-o","check"],cwd=d,input=fixture,text=True,check=True)
    subprocess.run(["./check"],cwd=d,check=True)
print("Counted PE names at guard page, stack/heap boundary and allocation failure passed")
