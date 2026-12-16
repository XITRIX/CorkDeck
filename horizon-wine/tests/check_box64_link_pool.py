"""Exercise the real Switch 2 direct-link table pool on host pthreads."""
from pathlib import Path
import subprocess
import tempfile

root = Path(__file__).resolve().parents[1]
src = (root / 'source/wow64_box64_engine.c').read_text()
pool = src[src.index('enum { NX_LINK_TABLES'):src.index('void wine_nx_box64_learn(')]
test = r'''
#include <assert.h>
#include <pthread.h>
#include <stdlib.h>
#include <string.h>
#include "box64_links.h"
static int wine_nx_box64_recycle_enabled = 1;
static void wine_nx_box64_abandon_code(void) {}
unsigned long long wine_nx_box64_link_hits, wine_nx_box64_return_hits;
''' + pool + r'''
static void *worker(void *opaque)
{
    uintptr_t id = (uintptr_t)opaque;
    for (unsigned round = 0; round < 128; ++round) {
        struct nx_link_table *a = thread_links(0), *b = thread_links(1);
        assert(a && b && a != b && a == thread_links(0) && b == thread_links(1));
        assert(!a->entries[0][0].guest && !b->entries[NX_LINK_COUNT-1][1].target);
        assert(!a->pending_hits && !b->returns && !b->remaining);
        a->entries[0][0].guest = id;
        b->entries[NX_LINK_COUNT-1][1].target = id;
        a->pending_hits = 3;
        b->pending_returns = 2;
        b->remaining = 7;
        assert(a->entries[0][0].guest == id && b->entries[NX_LINK_COUNT-1][1].target == id);
        wine_nx_box64_release_links();
        wine_nx_box64_release_links();
    }
    return NULL;
}
int main(void)
{
    pthread_t workers[8];
    for (uintptr_t i=0; i<8; ++i) assert(!pthread_create(&workers[i],NULL,worker,(void *)(i+1)));
    for (unsigned i=0; i<8; ++i) assert(!pthread_join(workers[i],NULL));
    assert(!wine_nx_link_active && wine_nx_link_reuses >= 2048-16 && !wine_nx_link_fallbacks);
    assert(wine_nx_box64_link_hits == 3072 && wine_nx_box64_return_hits == 2048);
    for (unsigned i=0; i<NX_LINK_TABLES; ++i) link_slots[i].busy=1;
    assert(!thread_links(0) && wine_nx_link_fallbacks==1);
    link_slots[0].busy=0;
    for (int i=0; i<255; ++i) assert(!thread_links(0));
    assert(thread_links(0) && wine_nx_link_active==1);
    wine_nx_box64_free_links();
    assert(!wine_nx_link_active && !wine_nx_link_reuses && !wine_nx_link_fallbacks);
    for (unsigned i=0; i<NX_LINK_TABLES; ++i) assert(!link_slots[i].table && !link_slots[i].busy);
}
'''
with tempfile.TemporaryDirectory() as tmp:
    exe = Path(tmp) / 'pool'
    subprocess.run(['cc','-I',root/'source','-pthread','-fsanitize=address,undefined',
                    '-x','c','-','-o',exe], input=test, text=True, check=True)
    subprocess.run([exe], check=True, timeout=30)
print('Box64 link pool: 2048 concurrent acquisitions, isolation, clearing, saturation and recovery passed')
