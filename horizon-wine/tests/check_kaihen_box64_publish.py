"""Exercise the staged Box64 publisher with distinct mock RW and RX buffers."""
from pathlib import Path
import subprocess
import tempfile

root = Path(__file__).resolve().parents[1]
src = (root / 'source/wow64_box64_dynarec.c').read_text()
publish = src[src.index('int wine_nx_box64_publish('):src.index('#endif\n\nstatic void init_jump_tables')]
fixture = r'''
#include <stdint.h>
#include <stddef.h>
#include <string.h>
#include <assert.h>
#include <pthread.h>
typedef unsigned Result;
#define R_SUCCEEDED(rc) ((rc)==0)
#include "box64_code_arena.h"
#include "box64_recycle.h"
struct nx_code_gate wine_nx_code_gate;
static unsigned wine_nx_box64_recycle_enabled, recycle_tick;
struct nx_arena { unsigned char *rw, *rx; size_t size; int jit; struct code_arena alloc; };
static unsigned char rw[512],rx[512];
static struct nx_arena arena={rw,rx,sizeof(rw)};
static struct nx_arena *find_arena(void *p,size_t *off) {
    *off=(uintptr_t)p-(uintptr_t)rw;
    if (*off >= sizeof(rw)) *off=(uintptr_t)p-(uintptr_t)rx;
    return *off<sizeof(rw)?&arena:NULL;
}
static unsigned wine_nx_box64_publish_error,wine_nx_box64_published;
static unsigned long long wine_nx_box64_block_instructions, wine_nx_box64_native_entries;
static void *flags_code;
static size_t flags_length;
static unsigned calls,mode;
static unsigned long long wine_nx_publish_ns;
static unsigned long long nx_now_ns(void) { return calls; }
static __thread int invalidations;
static void wine_nx_runtime_trace(const char *msg) {}
static Result kaihenPublishJitAlias(int *jit,size_t off,const void *p,size_t size) {
    calls++;
    assert(p==rw+off && size<=sizeof(rx)-off);
    if(mode==1) return 99;
    memcpy(rx+off,p,size);
    if(mode==2) rx[off]^=1;
    return 0;
}
static void armICacheInvalidate(void *p,size_t n) {
    size_t off=(uintptr_t)p-(uintptr_t)rx;
    assert(off<sizeof(rx) && n<=sizeof(rx)-off);
    invalidations++;
}
''' + publish + r'''
static void *reader(void *unused) {
    assert(!invalidations);
    wine_nx_box64_enter(rx+128,256,7);
    assert(invalidations==2);
    wine_nx_box64_enter(rx+128,256,7);
    assert(invalidations==2);
    for (unsigned i=0; i<583; ++i) wine_nx_box64_enter(rx+128,256,7);
    wine_nx_box64_enter(rx+128,256,1);
    /* Force both the 256-entry and instruction-count publication paths. */
    wine_nx_box64_enter(rx+128,256,4096);
    assert(invalidations==2);
    return NULL;
}
int main(void) {
    for(int i=0;i<512;i++) rw[i]=i+1;
    assert(wine_nx_box64_publish(rw+16,64));
    assert(wine_nx_box64_publish(rw+128,256));
    assert(!memcmp(rx+128,rw+128,256) && !rx[127] && !rx[384]);
    assert(flags_code==rx+16 && flags_length==64 && wine_nx_box64_published==2);
    pthread_t a,b;
    assert(!pthread_create(&a,NULL,reader,NULL) && !pthread_create(&b,NULL,reader,NULL));
    pthread_join(a,NULL); pthread_join(b,NULL);
    assert(wine_nx_box64_block_instructions==16384 && wine_nx_box64_native_entries==1174);
    /* A disabled recycler has no generation traffic or cache flushes. */
    wine_nx_box64_enter(rx+128,256,7);
    ++wine_nx_code_gate.generation;
    wine_nx_box64_enter(rx+128,256,7);
    assert(invalidations == 4);
    arena.alloc.base = rw;
    wine_nx_box64_recycle_enabled = 1;
    recycle_tick = 5;
    wine_nx_box64_enter(rx+128,256,7);
    assert(invalidations == 5);
    ++wine_nx_code_gate.generation;
    recycle_tick = 7;
    wine_nx_box64_enter(rx+128,256,7);
    assert(invalidations == 6 && code_chunk_at(&arena.alloc,112)->next_free == 7);
    assert(!wine_nx_box64_publish(rw+480,33) && calls==2);
    assert(!wine_nx_box64_publish(rw+400,32) && calls==2);
    for(mode=1;mode<=2;mode++) {
        wine_nx_box64_publish_error=0;
        assert(!wine_nx_box64_publish(rw+400,32));
        assert(wine_nx_box64_publish_error==(mode==1?99:2));
        assert(wine_nx_box64_published==2);
    }
}
'''
with tempfile.TemporaryDirectory() as tmp:
    exe = Path(tmp)/'publisher'
    subprocess.run(['cc','-I',root/'source','-fsanitize=address,undefined','-pthread','-x','c','-','-o',exe],
                   input=fixture,text=True,check=True)
    subprocess.run([exe],check=True)
print('Staged writes, per-thread invalidation, bounds, failed IPC and corrupted readback passed')
