"""Check that the Switch 2 worker exit path only retires joined threads."""
from pathlib import Path
import tempfile
import subprocess

source = (Path(__file__).resolve().parents[2] / 'dlls/ntdll/unix/thread.c').read_text()
start = source.index('unsigned int wine_nx_worker_joins,')
helpers = source[start:source.index('#endif', start)]
exit_body = source[source.index("static DECLSPEC_NORETURN void exit_thread( int status )"):]
assert exit_body.index("virtual_detach_exiting_thread( get_thread_data() )") < exit_body.index("InterlockedExchangePointer( &prev_data")
assert helpers.index("pthread_join(") < helpers.index("virtual_detach")
fixture = r'''
#include <stddef.h>
#include <assert.h>
#include <errno.h>
#include <pthread.h>
#define pthread_join mock_join
#define ARRAY_SIZE(x) (sizeof(x)/sizeof(*(x)))
typedef int BOOL;
struct thread_data { int pthread_id, freed, exit_queued, detached; struct thread_data *abort_next; };
static void virtual_detach_exiting_thread(struct thread_data *data) { assert(!data->detached++); }
static struct { int worker_pthreads; } horizon_lifecycle;
static void worker_checkpoint(const char *step) { (void)step; }
static int pthread_join(int id, void *result) { (void)result; return id < 0 ? EINVAL : 0; }
static void virtual_free_thread_data(struct thread_data *data) { assert(!data->freed++); }
''' + helpers + r'''
#undef pthread_join
static void *retire_batch(void *base)
{
    struct thread_data *batch = base;
    for (int i = 0; i < 128; i++) {
        batch[i].pthread_id = i + 1;
        assert(join_switch2_worker(&batch[i]));
    }
    return NULL;
}
int main(void)
{
    struct thread_data workers[35] = {0}, failed = {.pthread_id=-1};
    horizon_lifecycle.worker_pthreads = 36;
    assert(!join_switch2_worker(&failed));
    assert(wine_nx_worker_join_error == EINVAL && !failed.freed && !wine_nx_worker_joins);
    for (int i = 0; i < 35; i++) {
        workers[i].pthread_id = i + 1;
        assert(join_switch2_worker(&workers[i]));
        assert(!workers[i].freed);
        for (int j = 0; j <= i; j++)
            assert(workers[j].freed == (i - j >= (int)ARRAY_SIZE(retired_workers)));
    }
    drain_switch2_workers();
    drain_switch2_workers();
    assert(horizon_lifecycle.worker_pthreads == 1 && wine_nx_worker_joins == 35);
    for (int i = 0; i < 35; i++) assert(workers[i].freed == 1);
    assert(!failed.freed);
    struct thread_data killed[33] = {0}, normal = {.pthread_id=88,.exit_queued=2};
    queue_aborted_worker(&normal);
    assert(!join_aborted_workers() && normal.exit_queued==2);
    horizon_lifecycle.worker_pthreads = 33;
    for (int i=0; i<33; i++) {
        killed[i].pthread_id=i+1;
        queue_aborted_worker(&killed[i]);
        queue_aborted_worker(&killed[i]);
    }
    assert(join_aborted_workers()==33 && !join_aborted_workers());
    drain_switch2_workers();
    for (int i=0; i<33; i++) assert(killed[i].detached && killed[i].freed);
    assert(!horizon_lifecycle.worker_pthreads);
    wine_nx_worker_joins=35;

    struct thread_data batches[8][128] = {0};
    pthread_t threads[8];
    wine_nx_worker_join_error = 0;
    horizon_lifecycle.worker_pthreads = 1024;
    for (int i = 0; i < 8; i++)
        assert(!pthread_create(&threads[i], NULL, retire_batch, batches[i]));
    for (int i = 0; i < 8; i++) assert(!pthread_join(threads[i], NULL));
    assert(!horizon_lifecycle.worker_pthreads && wine_nx_worker_joins == 35 + 1024);
    drain_switch2_workers();
    for (int i = 0; i < 8; i++)
        for (int j = 0; j < 128; j++)
            assert(batches[i][j].freed == 1);
}
'''
with tempfile.TemporaryDirectory() as tmp:
    exe = Path(tmp) / 'worker_exit'
    subprocess.run(['cc', '-pthread', '-std=gnu11', '-Wall', '-Wextra', '-Werror',
                    '-fsanitize=address,undefined', '-x', 'c', '-', '-o', exe],
                   input=fixture, text=True, check=True)
    subprocess.run([exe], check=True)
