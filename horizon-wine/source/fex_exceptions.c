#include <errno.h>
#include <pthread.h>
#include <stdint.h>
#include <stdlib.h>
/* Native service and graphics threads can fault before any Wine attachment.
 * Keep their exception storage until libnx finishes thread TLS cleanup. */
#if defined(WINE_NX_SWAP_POC) || defined(__SWITCH2__)
#define NX_NATIVE_EXCEPTION_TLS
#include <switch.h>
#endif

#define FEX_EXCEPTION_SLOTS 256
#define FEX_EXCEPTION_STACK 0x10000

struct fex_exception_slot
{
    uintptr_t tls;
    void *dump;
    void *stack_top;
};

struct fex_exception_slot wine_nx_fex_exception_slots[FEX_EXCEPTION_SLOTS];
static pthread_mutex_t slots_lock = PTHREAD_MUTEX_INITIALIZER;
#ifdef NX_NATIVE_EXCEPTION_TLS
static int slot_key = -1;
/* Wrapped threads have a close owner. Only externally created threads
 * need a TLS destructor to reclaim their exception storage. */
static __thread struct fex_exception_slot *wrapped_slot;
#define get_slot() (wrapped_slot ? wrapped_slot : threadTlsGet( slot_key ))
static int set_slot( void *slot ) { threadTlsSet( slot_key, slot ); return 0; }
#else
static pthread_key_t slot_key;
#define get_slot() pthread_getspecific( slot_key )
static int set_slot( void *slot ) { return pthread_setspecific( slot_key, slot ); }
#endif
static pthread_once_t slot_once = PTHREAD_ONCE_INIT;
static int key_error;

static void detach( void *pointer )
{
    struct fex_exception_slot *slot = pointer;
    pthread_mutex_lock( &slots_lock );
    __atomic_store_n( &slot->tls, 0, __ATOMIC_RELEASE );
    free( slot->dump );
    slot->dump = slot->stack_top = NULL;
    pthread_mutex_unlock( &slots_lock );
}

/* Caller holds slots_lock. The kernel can recycle TLS addresses before a
 * zombie is joined. Retire that association before publishing its successor.
 * The old owner still holds the allocation until its own threadClose. */
static void publish_slot( struct fex_exception_slot *slot, uintptr_t tls )
{
#ifdef NX_NATIVE_EXCEPTION_TLS
    for (unsigned int i = 0; i < FEX_EXCEPTION_SLOTS; i++)
    {
        struct fex_exception_slot *old = &wine_nx_fex_exception_slots[i];
        if (__atomic_load_n( &old->tls, __ATOMIC_RELAXED ) == tls)
            __atomic_store_n( &old->tls, UINTPTR_MAX, __ATOMIC_RELEASE );
    }
#endif
    __atomic_store_n( &slot->tls, tls, __ATOMIC_RELEASE );
}

static void make_key(void)
{
#ifdef NX_NATIVE_EXCEPTION_TLS
    if ((slot_key = threadTlsAlloc( detach )) < 0) key_error = ENOMEM;
#else
    key_error = pthread_key_create( &slot_key, detach );
#endif
}

int wine_nx_fex_exception_attach(void)
{
    uintptr_t tls;
    unsigned int i;
    int error = ENOMEM;

    pthread_once( &slot_once, make_key );
    if (key_error) return key_error;
    if (get_slot()) return 0;
    __asm__( "mrs %0, tpidrro_el0" : "=r"(tls) );
    pthread_mutex_lock( &slots_lock );
    for (i = 0; i < FEX_EXCEPTION_SLOTS; i++)
    {
        struct fex_exception_slot *slot = &wine_nx_fex_exception_slots[i];
        if (__atomic_load_n( &slot->tls, __ATOMIC_RELAXED )) continue;
        if (!(slot->dump = malloc( FEX_EXCEPTION_STACK + 0x400 ))) break;
        slot->stack_top = (char *)slot->dump + FEX_EXCEPTION_STACK + 0x400;
        if ((error = set_slot( slot )))
        {
            free( slot->dump );
            slot->dump = slot->stack_top = NULL;
            break;
        }
        publish_slot( slot, tls );
        error = 0;
        break;
    }
    pthread_mutex_unlock( &slots_lock );
    return error;
}

void wine_nx_fex_exception_detach(void)
{
    /* Native wrappers retain the context through thread TLS teardown. */
#ifndef NX_NATIVE_EXCEPTION_TLS
    void *slot;
    pthread_once( &slot_once, make_key );
    if (key_error || !(slot = get_slot())) return;
    set_slot( NULL );
    detach( slot );
#endif
}

_Static_assert( sizeof(struct fex_exception_slot) == 24, "exception slot ABI" );

#ifdef NX_NATIVE_EXCEPTION_TLS
struct exception_thread
{
    Thread *thread;
    ThreadFunc entry;
    void *arg;
#ifdef __SWITCH2__
    uintptr_t backing;
    size_t stack_size;
    unsigned handle;
    void *(*pthread_entry)(void *);
    pthread_t tid;
    int started;
#endif
    struct fex_exception_slot *slot;
    struct exception_thread *next;
};
static struct exception_thread *exception_threads;

#ifdef __SWITCH2__
/* libounce creates a native Thread synchronously in pthread_create. Tag only
 * those creations, never infer pthread ownership from stack size or Thread
 * layout. The SDK's trampoline otherwise hides the actual worker entry. */
static __thread void *(*creating_pthread)(void *);
extern int __real_pthread_create( pthread_t *, const pthread_attr_t *, void *(*)(void *), void * );

int __wrap_pthread_create( pthread_t *tid, const pthread_attr_t *attr, void *(*entry)(void *), void *arg )
{
    void *(*previous)(void *) = creating_pthread;
    int result;
    creating_pthread = entry;
    result = __real_pthread_create( tid, attr, entry, arg );
    creating_pthread = previous;
    return result;
}

/* Terminal loader handoff only. Normal Wine, driver and worker joins have
 * already finished. libounce lacks pthread_detach, so a library dropping
 * its last pthread_t still holds a kernel stack loan. Don't touch any if a
 * live thread could still own a join. Never hold slots_lock across join. */
int wine_nx_join_finished_pthreads(void)
{
    pthread_t pending[FEX_EXCEPTION_SLOTS];
    unsigned count = 0;
    int joined = 0;
    if (pthread_mutex_trylock( &slots_lock )) return -1;
    for (struct exception_thread *p = exception_threads; p; p = p->next)
    {
        int index;
        if (R_FAILED( svcWaitSynchronization( &index, &p->handle, 1, 0 ) ))
        {
            pthread_mutex_unlock( &slots_lock );
            return -1;
        }
        if (p->pthread_entry && p->started && !pthread_equal( p->tid, pthread_self() ))
            pending[count++] = p->tid;
    }
    pthread_mutex_unlock( &slots_lock );
    for (unsigned i = 0; i < count; ++i)
        if (!pthread_join( pending[i], NULL )) ++joined;
    return joined;
}

/* At shutdown, distinguish still-borrowed native stacks from other heap
 * loans. Only inspect our snapshots. A caller-owned Thread can be gone
 * by the time the final memory report runs. Never wait on a parked owner. */
int wine_nx_borrowed_stack( uintptr_t base, size_t size, unsigned *handle,
                            uintptr_t *entry, size_t *stack_size )
{
    struct exception_thread *owner;
    if (!size || pthread_mutex_trylock( &slots_lock )) return 0;
    for (owner = exception_threads; owner; owner = owner->next)
        if (owner->backing && owner->backing >= base && owner->backing - base < size)
        {
            *handle = owner->handle;
            *entry = owner->pthread_entry ? (uintptr_t)owner->pthread_entry : (uintptr_t)owner->entry;
            *stack_size = owner->stack_size;
            break;
        }
    int found = owner != NULL;
    pthread_mutex_unlock( &slots_lock );
    return found;
}
#endif

static void exception_thread_entry( void *arg )
{
    struct exception_thread *start = arg;
    uintptr_t tls;
    wrapped_slot = start->slot;
    __asm__( "mrs %0, tpidrro_el0" : "=r"(tls) );
    pthread_mutex_lock( &slots_lock );
#ifdef __SWITCH2__
    if (start->pthread_entry)
    {
        start->tid = pthread_self();
        start->started = 1;
    }
#endif
    publish_slot( start->slot, tls );
    pthread_mutex_unlock( &slots_lock );
    start->entry( start->arg );
}

extern Result __real_threadCreate( Thread *, ThreadFunc, void *, void *, size_t, int, int );
extern Result __real_threadClose( Thread * );

Result __wrap_threadCreate( Thread *thread, ThreadFunc entry, void *arg, void *stack,
                            size_t size, int priority, int core )
{
    struct exception_thread *start;
    unsigned int i;
    Result rc;
    pthread_once( &slot_once, make_key );
    if (key_error || !(start = calloc( 1, sizeof(*start) )))
        return MAKERESULT( Module_Libnx, LibnxError_OutOfMemory );
    pthread_mutex_lock( &slots_lock );
    for (i = 0; i < FEX_EXCEPTION_SLOTS; i++)
    {
        struct fex_exception_slot *slot = &wine_nx_fex_exception_slots[i];
        if (__atomic_load_n( &slot->tls, __ATOMIC_RELAXED )) continue;
        if (!(slot->dump = malloc( FEX_EXCEPTION_STACK + 0x400 ))) break;
        slot->stack_top = (char *)slot->dump + FEX_EXCEPTION_STACK + 0x400;
        __atomic_store_n( &slot->tls, UINTPTR_MAX, __ATOMIC_RELEASE );
        start->slot = slot;
        break;
    }
    pthread_mutex_unlock( &slots_lock );
    if (!start->slot) { free( start ); return MAKERESULT( Module_Libnx, LibnxError_OutOfMemory ); }
    start->thread = thread;
#ifdef __SWITCH2__
    start->pthread_entry = creating_pthread;
#endif
    start->entry = entry;
    start->arg = arg;
    rc = __real_threadCreate( thread, exception_thread_entry, start, stack, size, priority, core );
    if (R_FAILED(rc)) { detach( start->slot ); free( start ); return rc; }
#ifdef __SWITCH2__
    start->backing = (uintptr_t)thread->stack_mem;
    start->stack_size = thread->stack_sz;
    start->handle = thread->handle;
#endif
    pthread_mutex_lock( &slots_lock );
    start->next = exception_threads;
    exception_threads = start;
    pthread_mutex_unlock( &slots_lock );
    return rc;
}

Result __wrap_threadClose( Thread *thread )
{
    struct exception_thread **link, *start = NULL;
    Result rc;

    /* Take the exact record before threadClose permits reuse of Thread *.
     * Do not hold the list lock across a join or any native teardown. */
    pthread_mutex_lock( &slots_lock );
    for (link = &exception_threads; *link; link = &(*link)->next)
        if ((*link)->thread == thread) { start = *link; *link = start->next; break; }
    pthread_mutex_unlock( &slots_lock );
    rc = __real_threadClose( thread );
    if (start && R_FAILED(rc))
    {
        pthread_mutex_lock( &slots_lock );
        start->next = exception_threads;
        exception_threads = start;
        pthread_mutex_unlock( &slots_lock );
    }
    else if (start)
    {
        detach( start->slot );
        free( start );
    }
    return rc;
}
#endif
