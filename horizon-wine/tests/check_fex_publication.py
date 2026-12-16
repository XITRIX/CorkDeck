"""Race a JIT release against publication and verify trace callback lifetime."""
from pathlib import Path
import subprocess
import tempfile

root = Path(__file__).resolve().parents[1]
src = (root / 'source/fex_unix.c').read_text()
ops = src[src.index('static NTSTATUS release('):src.index('static NTSTATUS heap_allocate(')]
fixture = r'''
#include <assert.h>
#include <errno.h>
#include <pthread.h>
#include <sched.h>
#include <stdatomic.h>
#include <stdint.h>
#include <string.h>
#include "unixlib.h"
#define __SWITCH2__ 1
typedef int NTSTATUS;
typedef uintptr_t ULONG_PTR;
enum { FALSE, TRUE, STATUS_INVALID_PARAMETER, STATUS_UNSUCCESSFUL, STATUS_SUCCESS = 0 };
static pthread_mutex_t allocation_lock = PTHREAD_MUTEX_INITIALIZER;
static pthread_t closer;
static atomic_int attempted;
static unsigned wine_nx_fex_publications = 1, wine_nx_fex_error, traced, closed, registered;
static unsigned long long wine_nx_fex_bytes;
__thread unsigned int wine_nx_loader_blocks;
static uint64_t block[] = {8, 24, 0x12345678};
static struct wine_nx_fex_memory args;
static int wine_nx_set_fex_code_range(void *rx, size_t n, int on) { return 0; }
static size_t wine_nx_fex_jit_size(void *rx) { return closed ? 0 : sizeof(block); }
static int wine_nx_fex_jit_close(void *rx) {
    assert(!registered);
    memset(rx,0,sizeof(block));
    closed = 1;
    return 0;
}
static void nx_hot_release(uintptr_t rx, size_t n) {
    assert(registered);
    registered = 0;
}
static int wine_nx_fex_jit_flush(void *rx, size_t n) { return closed ? EINVAL : 0; }
static void *try_release(void *unused);
static void nx_hot_publish(uintptr_t rx, size_t n) {
    assert(!closed);
    registered = 1;
    assert(!pthread_create(&closer,NULL,try_release,NULL));
    while (!atomic_load(&attempted)) sched_yield();
}
static void nx_hot_watch_current_worker(void) {
    /* The callback must be able to wait for teardown outside the lock. */
    assert(!pthread_join(closer,NULL));
}
static void nx_crash_fex_compile(uint64_t guest, uint64_t rx, uint32_t esp) {
    assert(esp==0x1d97f7e4);
    assert(closed && !registered && block[2]==0);
    assert(guest==0x12345678 && rx==args.rx);
    traced++;
}
static void wine_nx_fex_boot(const char *msg, unsigned err, unsigned long long n) {}
void wine_nx_fex_loader_block(unsigned long long rip, unsigned long long size) {}
static void nx_crash_fex_start(void) {}
''' + ops + r'''
static void *try_release(void *unused) {
    assert(pthread_mutex_trylock(&allocation_lock)==EBUSY);
    atomic_store(&attempted,1);
    assert(!release(&args));
    return NULL;
}
int main(void) {
    args.rx = (uintptr_t)block;
    args.rw = 0x1d97f7e4;
    args.size = sizeof(block);
    assert(!flush(&args));
    assert(traced==1 && closed && !registered);
    assert(flush(&args)==STATUS_INVALID_PARAMETER && wine_nx_fex_error==EINVAL);
    assert(!pthread_mutex_trylock(&allocation_lock));
    pthread_mutex_unlock(&allocation_lock);
    assert(traced==1 && !registered);
}
'''
with tempfile.TemporaryDirectory() as tmp:
    for sanitizer in ('address,undefined', 'thread'):
        subprocess.run(['cc','-std=gnu11','-pthread','-I',root / 'fex','-fsanitize='+sanitizer,
                        '-x','c','-','-o','test'], input=fixture, text=True, cwd=tmp, check=True)
        subprocess.run(['./test'], cwd=tmp, timeout=15, check=True)
print('JIT publication, concurrent release, trace lifetime and error cleanup passed')
