from pathlib import Path
import os
import subprocess
import tempfile

horizon_wine = Path(__file__).resolve().parents[1]
source = (horizon_wine / 'source/fex_exceptions.c').read_text().replace(
    '__asm__( "mrs %0, tpidrro_el0" : "=r"(tls) );', 'tls = (uintptr_t)pthread_self();').replace(
    'pthread_join( pending[i], NULL )', 'mock_join( pending[i], NULL )')
tests = r'''
#include <assert.h>
#include <stdio.h>
static int fail_create, fail_close;
int threadTlsAlloc(void (*destroy)(void *))
{
    pthread_key_t key;
    return pthread_key_create(&key, destroy) ? -1 : (int)key;
}
void *threadTlsGet(int key) { return pthread_getspecific(key); }
void threadTlsSet(int key, void *value) { assert(!pthread_setspecific(key, value)); }
Result __real_threadCreate(Thread *t, ThreadFunc entry, void *arg, void *stack, size_t size, int priority, int core)
{
    (void)stack; (void)size; (void)priority; (void)core;
    if (fail_create) return 1;
    *t = (Thread){.entry = entry, .arg = arg, .stack_mem=t, .stack_sz=size, .handle=7};
    return 0;
}
Result __real_threadClose(Thread *t)
{
    if (fail_close) return 1;
    if (t->started)
    {
        int rc = pthread_join(t->native, NULL);
        struct exception_thread *owner = t->arg;
        /* All TLS destructors have returned. Storage must still be live. */
        assert(owner->slot->dump && owner->slot->stack_top && owner->slot->tls);
        return rc;
    }
    return 0;
}
static void *run(void *arg)
{
    Thread *t = arg;
    t->entry(t->arg);
    return NULL;
}
static void entry(void *arg)
{
    struct fex_exception_slot *slot = get_slot();
    (void)arg;
    assert(slot && slot->tls == (uintptr_t)pthread_self());
    assert(slot->dump && slot->stack_top);
    assert(!wine_nx_fex_exception_attach() && get_slot() == slot);
    wine_nx_fex_exception_detach();
    assert(get_slot() == slot && slot->tls);
}
static void empty(void)
{
    unsigned int i;
    assert(!exception_threads);
    for (i = 0; i < FEX_EXCEPTION_SLOTS; i++)
        assert(!wine_nx_fex_exception_slots[i].tls && !wine_nx_fex_exception_slots[i].dump);
}
#ifdef __SWITCH2__
static int signaled, finished;
Result svcWaitSynchronization(int *idx, const unsigned *handle, int count, uint64_t timeout)
{
    assert(count==1 && *handle==7 && timeout==0);
    *idx=0;
    return !signaled;
}
static void *library_worker(void *arg) { return arg; }
static void trampoline(void *arg)
{
    assert(library_worker(arg)==arg);
    __atomic_add_fetch(&finished,1,__ATOMIC_RELEASE);
}
int __real_pthread_create(pthread_t *tid, const pthread_attr_t *attr, void *(*fn)(void *), void *arg)
{
    Thread *t=arg;
    assert(!attr && fn==library_worker);
    if (__wrap_threadCreate(t, trampoline, arg, NULL, 131072, 0, 0)) return 1;
    t->started=1;
    assert(!pthread_create(&t->native, NULL, run, t));
    *tid=t->native;
    return 0;
}
int mock_join(pthread_t tid, void **result)
{
    assert(!result && !pthread_mutex_trylock(&slots_lock));
    pthread_mutex_unlock(&slots_lock);
    for (struct exception_thread *p=exception_threads;p;p=p->next)
        if (p->started && pthread_equal(p->tid,tid))
            return __wrap_threadClose(p->thread);
    abort();
}
#endif
int main(void)
{
    Thread threads[FEX_EXCEPTION_SLOTS + 1];
    unsigned int i, n;
    fail_create = 1;
    assert(__wrap_threadCreate(&threads[0], entry, NULL, NULL, 16384, 0, 0));
    fail_create = 0;
    empty();
    for (i = 0; i < FEX_EXCEPTION_SLOTS; i++)
        assert(!__wrap_threadCreate(&threads[i], entry, NULL, NULL, 16384, 0, 0));
    assert(__wrap_threadCreate(&threads[i], entry, NULL, NULL, 16384, 0, 0));
    for (i = 0; i < FEX_EXCEPTION_SLOTS; i++) assert(!__wrap_threadClose(&threads[i]));
    empty();
    for (i = 0; i < 2; i++)
        assert(!__wrap_threadCreate(&threads[i], entry, NULL, NULL, 16384, 0, 0));
    struct fex_exception_slot *a = ((struct exception_thread *)threads[0].arg)->slot;
    struct fex_exception_slot *b = ((struct exception_thread *)threads[1].arg)->slot;
    pthread_mutex_lock(&slots_lock);
    publish_slot(a, 1234);
    publish_slot(b, 1234);
    pthread_mutex_unlock(&slots_lock);
    assert(a->tls == UINTPTR_MAX && a->dump && b->tls == 1234);
#ifdef __SWITCH2__
    unsigned handle;
    uintptr_t fn;
    size_t size;
    assert(wine_nx_borrowed_stack((uintptr_t)threads,1,&handle,&fn,&size));
    assert(handle==7 && fn==(uintptr_t)entry && size==16384);
    assert(!wine_nx_borrowed_stack((uintptr_t)threads-1,1,&handle,&fn,&size));
    pthread_mutex_lock(&slots_lock);
    assert(!wine_nx_borrowed_stack((uintptr_t)threads,1,&handle,&fn,&size));
    pthread_mutex_unlock(&slots_lock);
#endif
    fail_close = 1;
    assert(__wrap_threadClose(&threads[0]) && a->dump && b->dump);
    fail_close = 0;
    assert(!__wrap_threadClose(&threads[0]) && b->tls == 1234 && b->dump);
#ifdef __SWITCH2__
    assert(!wine_nx_borrowed_stack((uintptr_t)threads,1,&handle,&fn,&size));
#endif
    assert(!__wrap_threadClose(&threads[1]));
    empty();
#ifdef __SWITCH2__
    pthread_t tid;
    fail_create=1;
    assert(__wrap_pthread_create(&tid,NULL,library_worker,threads) && !creating_pthread);
    fail_create=0;
    for (i=0;i<4;i++) assert(!__wrap_pthread_create(&tid,NULL,library_worker,&threads[i]));
    while (__atomic_load_n(&finished,__ATOMIC_ACQUIRE)!=4) sched_yield();
    assert(!mock_join(tid,NULL)); /* an ordinary library join */
    assert(!__wrap_threadCreate(&threads[4],entry,NULL,NULL,16384,0,0));
    assert(wine_nx_borrowed_stack((uintptr_t)threads,1,&handle,&fn,&size));
    assert(fn==(uintptr_t)library_worker);
    assert(wine_nx_join_finished_pthreads()==-1);
    signaled=1;
    assert(wine_nx_join_finished_pthreads()==3);
    assert(wine_nx_join_finished_pthreads()==0);
    assert(!__wrap_threadClose(&threads[4]));
    empty();
#endif
    for (n = 0; n < 128; n++)
    {
        for (i = 0; i < 4; i++)
        {
            assert(!__wrap_threadCreate(&threads[i], entry, NULL, NULL, 16384, 0, 0));
            threads[i].started = 1;
            assert(!pthread_create(&threads[i].native, NULL, run, &threads[i]));
        }
        for (i = 0; i < 4; i++) assert(!__wrap_threadClose(&threads[i]));
        empty();
    }
    puts("native thread contexts: creation failure, slot exhaustion, unstarted cleanup and 512 thread lifetimes passed");
}
'''
with tempfile.TemporaryDirectory(prefix='autorun-swap-threads-') as directory:
    unit = Path(directory) / 'threads.c'
    binary = Path(directory) / 'threads'
    unit.write_text(source + tests)
    for platform in ('WINE_NX_SWAP_POC', '__SWITCH2__'):
        subprocess.run([os.environ.get('CC', 'clang'), '-std=gnu11', '-pthread', '-D' + platform,
                        '-Wall', '-Wextra', '-Werror', '-fsanitize=address,undefined', '-fno-sanitize-recover=undefined',
                        '-I' + str(horizon_wine / 'tests/swap_threads'), str(unit), '-o', str(binary)], check=True)
        subprocess.run([str(binary)], check=True)
