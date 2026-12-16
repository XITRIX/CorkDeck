"""Check that the Switch 2 worker exit path only retires joined threads."""
from pathlib import Path
import tempfile
import subprocess

source = (Path(__file__).resolve().parents[2] / 'dlls/ntdll/unix/thread.c').read_text()
start = source.index('unsigned int wine_nx_worker_joins,')
helpers = source[start:source.index('#endif', start)]
fixture = r'''
#include <stddef.h>
#include <assert.h>
#include <errno.h>
#include <pthread.h>
#define pthread_join mock_join
#define ARRAY_SIZE(x) (sizeof(x)/sizeof(*(x)))
typedef int BOOL;
struct thread_data { int pthread_id, freed, detached; };
static struct { int worker_pthreads; } horizon_lifecycle;
static void worker_checkpoint(const char *step) { (void)step; }
static int pthread_join(int id, void *result) { (void)result; return id < 0 ? EINVAL : 0; }
static void virtual_detach_joined_thread(struct thread_data *data) { assert(!data->detached++); }
static void virtual_free_thread_data(struct thread_data *data) { assert(data->detached && !data->freed++); }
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
    struct thread_data workers[35] = {0}, failed = {-1, 0, 0};
    horizon_lifecycle.worker_pthreads = 36;
    assert(!join_switch2_worker(&failed));
    assert(wine_nx_worker_join_error == EINVAL && !failed.freed && !wine_nx_worker_joins);
    for (int i = 0; i < 35; i++) {
        workers[i].pthread_id = i + 1;
        assert(join_switch2_worker(&workers[i]));
        assert(workers[i].detached && !workers[i].freed);
        for (int j = 0; j <= i; j++)
            assert(workers[j].freed == (i - j >= (int)ARRAY_SIZE(retired_workers)));
    }
    drain_switch2_workers();
    drain_switch2_workers();
    assert(horizon_lifecycle.worker_pthreads == 1 && wine_nx_worker_joins == 35);
    for (int i = 0; i < 35; i++) assert(workers[i].freed == 1);
    assert(!failed.freed && !failed.detached);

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
            assert(batches[i][j].detached == 1 && batches[i][j].freed == 1);
}
'''
with tempfile.TemporaryDirectory() as tmp:
    exe = Path(tmp) / 'worker_exit'
    subprocess.run(['cc', '-pthread', '-std=gnu11', '-Wall', '-Wextra', '-Werror',
                    '-fsanitize=address,undefined', '-x', 'c', '-', '-o', exe],
                   input=fixture, text=True, check=True)
    subprocess.run([exe], check=True)
