"""Exercise the Switch 2 reader gate and sweep against real Box64 metadata and bins."""
from pathlib import Path
import subprocess
import tempfile

root = Path(__file__).resolve().parents[1]
src = (root / 'source/wow64_box64_dynarec.c').read_text()
chunk = src[src.index('static dynablock_t *chunk_block('):src.index('#ifdef __SWITCH2__\n#include "box64_staged_sweep.h"')]
pin = src[src.index('struct nx_code_gate wine_nx_code_gate;'):src.index('static void *flags_code;')]
engine = (root / 'source/wow64_box64_engine.c').read_text()
dispatch = engine[engine.index('static inline void pin_dispatch('):engine.index('#endif\nstruct nx_engine')]
test = r'''
#include <pthread.h>
#include <assert.h>
#include <sched.h>
#include <unistd.h>
#include "box64_recycle.h"
#include "box64_code_arena.h"
#include "box64_links.h"
#include "dynablock_private.h"
#define NX_MAX_ARENAS 1
static void svcSleepThread(int delay) { usleep(50); }
''' + pin + dispatch + r'''
static unsigned char rw[8192] __attribute__((aligned(16))), rx[8192], starts[64];
struct nx_arena { unsigned char *rw,*rx,*starts; struct code_arena alloc; };
static struct nx_arena arenas[1] = {{rw,rx,starts}};
static unsigned arena_count=1, arenas_full=1;
static void *flags_code;
static pthread_mutex_t arena_mutex=PTHREAD_MUTEX_INITIALIZER;
static struct { void *db_zombie[64]; int db_zombie_count,db_zombie_head; } ctx,*my_context=&ctx;
static struct { unsigned dynarec_purge_age; } box64env = {1000};
static unsigned wine_nx_box64_purges, wine_nx_box64_purged_blocks;
static unsigned long long wine_nx_box64_dynarec_bytes, wine_nx_box64_purged_bytes, wine_nx_box64_purge_ns;
static unsigned long long nx_now_ns(void) { return 100; }
static void native_next(void) {}
static uintptr_t cells[128];
static uintptr_t *jump_table_entry(uintptr_t addr, int create) {
    assert(!create && addr < 128);
    return cells+addr;
}
''' + chunk + r'''
#include "box64_staged_sweep.h"
static unsigned add(unsigned guest, unsigned stamp) {
    unsigned p=code_arena_alloc(&arenas[0].alloc,512);
    assert(p);
    code_chunk_at(&arenas[0].alloc,p-16)->next_free=stamp;
    dynablock_t *db=(void *)(rw+p+128);
    memset(db,0,sizeof(*db));
    *(dynablock_t **)(rw+p)=db;
    db->actual_block=rx+p;
    db->x64_addr=(void *)(uintptr_t)guest;
    db->x64_size=8;
    db->done=1;
    db->sep=(void *)(rw+p+64);
    db->sep_size=2;
    db->sep[0].x64_offs=1;
    db->sep[1].x64_offs=2;
    cells[guest]=(uintptr_t)(rx+p+8);
    cells[guest+1]=(uintptr_t)(rx+p+24);
    cells[guest+2]=(uintptr_t)(rx+p+48);
    starts[p/128]|=1u<<(p/16&7);
    wine_nx_box64_dynarec_bytes+=512;
    return p;
}
static unsigned pinned,leave;
static void *worker(void *arg) {
    wine_nx_box64_pin();
    wine_nx_box64_pin();
    wine_nx_box64_unpin();
    __atomic_store_n(&pinned,1,__ATOMIC_RELEASE);
    while (!__atomic_load_n(&leave,__ATOMIC_ACQUIRE)) sched_yield();
    wine_nx_box64_unpin();
    wine_nx_box64_abandon_code();
    return NULL;
}
static struct nx_link_table links;
int main(int argc, char **argv) {
    wine_nx_code_gate.legacy=argc>1;
    code_arena_init(&arenas[0].alloc,rw,sizeof(rw));
    /* No pin, reader wait, cache clear, generation lookup or pending
     * sweep when the profile disabled recycling at initialization. */
    recycle_requested=1;
    wine_nx_code_gate.state=NX_DRAIN;
    links.generation=42;
    links.entries[8][0].target=1;
    pin_dispatch(&links);
    assert(!code_depth && recycle_requested && !wine_nx_code_gate.deferred);
    assert(links.generation==42 && links.entries[8][0].target==1);
    wine_nx_code_gate.state=0;
    links.generation=0;
    recycle_requested=0;
    wine_nx_box64_recycle_enabled=1;
    recycle_tick=2001;
    flags_code=rx+add(4,1);
    unsigned old=add(8,1), gone=add(16,2000), hot=add(24,1999);
    unsigned partial=add(32,0);
    ctx.db_zombie[0]=chunk_block(arenas,gone);
    ctx.db_zombie_count=1;
    chunk_block(arenas,gone)->gone=1;
    cells[10]=cells[24]; /* secondary address taken by a newer owner */
    nx_link_record(&links,8,cells[8],&cells[8]);
    links.entries[9][1].target=1234; /* belongs to another arena */
    pthread_t t;
    assert(!pthread_create(&t,NULL,worker,NULL));
    while(!__atomic_load_n(&pinned,__ATOMIC_ACQUIRE)) sched_yield();
    recycle_requested=1;
    pin_dispatch(&links);
    assert(!wine_nx_box64_purges && wine_nx_code_gate.deferred==1 && cells[8]==(uintptr_t)(rx+old+8));
    wine_nx_box64_unpin();
    __atomic_store_n(&leave,1,__ATOMIC_RELEASE);
    pthread_join(t,NULL);
    recycle_requested=1;
    pin_dispatch(&links);
    assert(links.generation==1 && !links.entries[8][0].target);
    assert(links.entries[9][1].target==(wine_nx_code_gate.legacy ? 0 : 1234));
    assert(wine_nx_code_gate.state==wine_nx_code_gate.legacy);
    assert(wine_nx_box64_purged_blocks==2 && wine_nx_box64_purged_bytes==1024);
    assert(!arenas_full && !ctx.db_zombie_count && !ctx.db_zombie[0]);
    assert(cells[8]==(uintptr_t)native_next && cells[9]==cells[8] && cells[16]==cells[8]);
    assert(cells[10]==cells[24] && cells[24]==(uintptr_t)(rx+hot+8));
    assert(cells[4]==(uintptr_t)flags_code+8 && cells[32]==(uintptr_t)(rx+partial+8));
    assert(!(starts[old/128] & (1u<<(old/16&7))));
    assert(add(8,2001)==old && !links.entries[8][0].target);
    wine_nx_box64_unpin();
    wine_nx_box64_pin();
    wine_nx_box64_pin();
    wine_nx_box64_abandon_code();
    wine_nx_box64_abandon_code();
    for (unsigned i=0;i<NX_READERS;i++) {
        assert(!nx_readers[i].claimed && !nx_readers[i].active);
        nx_readers[i].claimed=1;
    }
    wine_nx_box64_pin();
    assert(!nx_local_reader && wine_nx_code_gate.state==1);
    wine_nx_box64_unpin();
    memset(nx_readers,0,sizeof(nx_readers));
    assert(nx_code_exclusive(&wine_nx_code_gate,recycle_pause));
    assert(!nx_code_try_pin(&wine_nx_code_gate));
    nx_code_resume(&wine_nx_code_gate,0);
    for(unsigned i=0;i<5000;i++) {
        chunk_block(arenas,old)->gone=1;
        recycle_requested=1;
        pin_dispatch(&links);
        assert(add(8,2001)==old);
        wine_nx_box64_unpin();
    }
    assert(wine_nx_box64_dynarec_bytes==2048 && wine_nx_box64_purged_blocks==5002);
}
'''
with tempfile.TemporaryDirectory() as tmp:
    exe = Path(tmp)/'recycle'
    subprocess.run(['cc','-I',root/'source','-I',root/'vendor/box64/src/dynarec',
                    '-O2','-pthread','-fsanitize=address,undefined','-x','c','-','-o',exe],
                   input=test,text=True,check=True)
    subprocess.run([exe],check=True,timeout=30)
    subprocess.run([exe,"legacy"],check=True,timeout=30)
print('Nested readers, deferred sweep, cold and retired code, SEP, ABA and 5000 reuses passed')
