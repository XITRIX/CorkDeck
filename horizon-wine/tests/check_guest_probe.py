"""Model the conflicting low heap and test the actual kaiHEN preflight."""
from pathlib import Path
import tempfile, subprocess

source = (Path(__file__).resolve().parents[2] / "dlls/ntdll/unix/horizon.c").read_text()
start = source.index('static char guest_probe_error')
end = source.index('\n#endif', start)
code = r'''
#include <stdio.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#include <assert.h>
typedef unsigned Result, u32, BOOL, VirtmemReservation;
typedef struct { unsigned type; } MemoryInfo;
typedef struct { unsigned offset,size,perm,attr; } KaihenJitImageRange;
enum { FALSE, TRUE, Perm_None=0, Perm_Rw=3, MemType_Unmapped=0, MemType_Heap=5 };
static unsigned type, map_rc, permission_rc, mock_unmap_rc, calls, reservations;
static void *memory;
#define R_FAILED(x) ((x)!=0)
#define R_SUCCEEDED(x) ((x)==0)
#define svcQueryMemory(m,p,a) ((m)->type=type,0)
#define envIsSyscallHinted(n) 1
#define memalign(a,b) (memory=malloc(b))
#define reserve_fixed_range(a,n) (++reservations,&reservations)
#define remove_reservation(r) (--reservations)
#define armDCacheFlush(a,n) ((void)0)
#define kaihenMapJitImage(a,s,n,r,c) (++calls,map_rc)
#define kaihenUnmapJitImage(a,s,n) mock_unmap_rc
#define svcSetMemoryPermission(a,n,p) permission_rc
''' + source[start:end] + r'''
int main(void) {
    type=MemType_Heap;
    assert(!probe_kaihen_guest_vm() && !calls && !reservations && strstr(guest_probe_error,"heap"));
    type=0;map_rc=0x416;
    assert(!probe_kaihen_guest_vm() && !reservations && strstr(guest_probe_error,"0x416"));
    map_rc=0;permission_rc=17;
    assert(!probe_kaihen_guest_vm() && !reservations && strstr(guest_probe_error,"permission"));
    permission_rc=0;
    assert(probe_kaihen_guest_vm() && !reservations && !guest_probe_error[0]);
    mock_unmap_rc=44;
    assert(!probe_kaihen_guest_vm() && reservations==1 && calls==4);
    assert(!probe_kaihen_guest_vm() && reservations==1 && calls==4 && strstr(guest_probe_error,"unmapping"));
    free(memory);
}
'''
with tempfile.TemporaryDirectory() as d:
    subprocess.run(['cc','-fsanitize=address,undefined','-x','c','-','-o','test'],cwd=d,input=code,text=True,check=True)
    subprocess.run(['./test'],cwd=d,check=True)
