#include "config.h"
#include <errno.h>
#include <pthread.h>
#include <stdlib.h>
#include "ntstatus.h"
#define WIN32_NO_STATUS
#include "windef.h"
#include "winternl.h"
#include "wine/unixlib.h"
#include "../fex/unixlib.h"
#include "fex_jit.h"
#ifdef __SWITCH2__
#include "../fex/kaihen_abi.h"
#include "diagnostics/crash_recorder.h"
#include "diagnostics/native_report.h"
#include "diagnostics/hot_profile.h"
#include <string.h>
extern void wine_nx_fex_boot(const char *, unsigned int, unsigned long long);
extern void wine_nx_fex_range(const void *, size_t);
#define FEX_REQUIRED_ABI WINE_NX_FEX_STAGED_ABI_VERSION
unsigned int wine_nx_fex_publications, wine_nx_fex_error;
unsigned long long wine_nx_fex_bytes;
#else
#define FEX_REQUIRED_ABI WINE_NX_FEX_ABI_VERSION
#endif

extern NTSTATUS wine_nx_set_fex_code_range( void *base, SIZE_T size, BOOL enable );
extern NTSTATUS wine_nx_fex_protect_code( void *base, BOOL enable );
extern int wine_nx_fex_exception_attach(void);
static pthread_mutex_t allocation_lock = PTHREAD_MUTEX_INITIALIZER;

static NTSTATUS unsupported( void *args )
{
    (void)args;
    return STATUS_NOT_SUPPORTED;
}

static NTSTATUS query( void *args )
{
    struct wine_nx_fex_query *p = args;
#ifdef __SWITCH2__
    if (p && p->version == FEX_REQUIRED_ABI && p->size == sizeof(struct wine_nx_fex_retire_query))
    {
        const struct wine_nx_fex_retire_query *retire = args;
        extern NTSTATUS horizon_retire_fex_area( ULONG_PTR, BOOL );
        NTSTATUS status;
        if (retire->reserved || retire->wow64 > 1) return STATUS_INVALID_PARAMETER;
        status = horizon_retire_fex_area( retire->area, retire->wow64 );
        nx_native_worker( HandleToULong(NtCurrentTeb()->ClientId.UniqueThread),
                          retire->wow64 ? "WoW64 CPU detach" : "EC CPU detach", (unsigned int)status );
        return status;
    }
    if (p && p->version == FEX_REQUIRED_ABI && p->size == sizeof(struct wine_nx_fex_exception_query))
    {
        extern void wine_nx_fex_exception_trace(unsigned, unsigned, unsigned, unsigned, unsigned long long);
        const struct wine_nx_fex_exception_query *e = args;
        wine_nx_fex_exception_trace(e->code, e->eip, e->esp, e->first_chance, e->address);
        return STATUS_SUCCESS;
    }
    if (p && p->version == FEX_REQUIRED_ABI && p->size == sizeof(struct wine_nx_fex_boot_query))
    {
        unsigned int step = ((struct wine_nx_fex_boot_query *)p)->step;
        if (step & 0x80000000u)
        {
            extern void wine_nx_fex_map_stage(unsigned int, unsigned int);
            wine_nx_fex_map_stage(step & 0x7ffff000u, step & 4095u);
            return STATUS_SUCCESS;
        }
        static const char *const steps[] = {
            "unknown", "environment ready", "constructors ready", "CRT ready",
            "core ready", "memory scan complete", "image tracker ready", "main image ready",
            "ntdll ready", "CPU features ready", "return page ready", "process ready",
            "thread attached", "emulator stack ready", "thread created", "call stack ready", "thread ready"
        };
        wine_nx_fex_boot(step >= 100 ? "constructor" : steps[step < sizeof(steps) / sizeof(*steps) ? step : 0],
                         0, step >= 100 ? step - 100 : step);
        return STATUS_SUCCESS;
    }
#endif
    if (!p || p->size != sizeof(*p) || p->version != FEX_REQUIRED_ABI)
        return STATUS_REVISION_MISMATCH;
    NTSTATUS result = wine_nx_fex_exception_attach() ? STATUS_NO_MEMORY : STATUS_SUCCESS;
#ifdef __SWITCH2__
    wine_nx_fex_boot("ABI query", result, p->version);
#endif
    return result;
}

static NTSTATUS attach_thread( void *args )
{
    (void)args;
    return wine_nx_fex_exception_attach() ? STATUS_NO_MEMORY : STATUS_SUCCESS;
}

static NTSTATUS protect_code( void *args )
{
    struct wine_nx_fex_protection *p = args;
    if (!p || p->enable > 1) return STATUS_INVALID_PARAMETER;
    return wine_nx_fex_protect_code( (void *)(uintptr_t)p->address, p->enable );
}

static NTSTATUS allocate( void *args )
{
    struct wine_nx_fex_memory *p = args;
    void *rx, *rw;
    NTSTATUS status;
    int error;

    if (!p || !p->size || (p->size & 4095)) return STATUS_INVALID_PARAMETER;
    p->rx = p->rw = 0;
#ifdef __SWITCH2__
    wine_nx_fex_boot("allocate", 0, p->size);
#endif
    pthread_mutex_lock( &allocation_lock );
    error = wine_nx_fex_jit_create( p->size, &rx, &rw );
#ifdef __SWITCH2__
    wine_nx_fex_boot("JIT arena", error, p->size);
#endif
    if (error)
    {
        pthread_mutex_unlock( &allocation_lock );
        return error == EINVAL ? STATUS_INVALID_PARAMETER : STATUS_NO_MEMORY;
    }
    status = wine_nx_set_fex_code_range( rx, p->size, TRUE );
#ifdef __SWITCH2__
    if (status) wine_nx_fex_boot("code bitmap", status, p->size);
#endif
    if (status)
    {
        wine_nx_fex_jit_close( rx );
        pthread_mutex_unlock( &allocation_lock );
        return status;
    }
    p->rx = (ULONG_PTR)rx;
    p->rw = (ULONG_PTR)rw;
    pthread_mutex_unlock( &allocation_lock );
#ifdef __SWITCH2__
    wine_nx_fex_range(rx, p->size);
#endif
    return STATUS_SUCCESS;
}

static NTSTATUS release( void *args )
{
    struct wine_nx_fex_memory *p = args;
    NTSTATUS status = STATUS_INVALID_PARAMETER;
    void *rx;
    if (!p || !p->size || !p->rx) return STATUS_INVALID_PARAMETER;
    rx = (void *)(ULONG_PTR)p->rx;
    pthread_mutex_lock( &allocation_lock );
    if (wine_nx_fex_jit_size( rx ) != p->size) goto done;
    if ((status = wine_nx_set_fex_code_range( rx, p->size, FALSE ))) goto done;
#ifdef __SWITCH2__
    nx_hot_release((uintptr_t)rx,p->size);
#endif
    if (wine_nx_fex_jit_close( rx ))
    {
        wine_nx_set_fex_code_range( rx, p->size, TRUE );
        status = STATUS_UNSUCCESSFUL;
    }
done:
    pthread_mutex_unlock( &allocation_lock );
    return status;
}

static NTSTATUS flush( void *args )
{
    struct wine_nx_fex_memory *p = args;
    if (!p) return STATUS_INVALID_PARAMETER;
#ifdef __SWITCH2__
    uint64_t tail[2] = {0};
    unsigned int n = 0;
    /* release() removes the profiler entry and closes the RX alias under
     * this lock. Keep it live through registration and the last RX read.
     * Only the copied metadata may escape to the trace callbacks. */
    pthread_mutex_lock( &allocation_lock );
#endif
    int err = wine_nx_fex_jit_flush( (void *)(ULONG_PTR)p->rx, p->size );
#ifdef __SWITCH2__
    if (!err)
    {
        n = __atomic_add_fetch(&wine_nx_fex_publications, 1, __ATOMIC_RELAXED);
        nx_hot_publish(p->rx,p->size);
        /* FEX 2612.1 JITCodeHeader points to a tail starting with size and
         * guest RIP. Record compile activity, not an execution sample. */
        if (n > 1 && p->size >= 24)
        {
            const unsigned char *block = (const unsigned char *)(uintptr_t)p->rx;
            uint32_t off;
            memcpy(&off, block, sizeof(off));
            if (off >= 8 && !(off & 7) && off <= p->size - sizeof(tail))
                memcpy(tail, block + off, sizeof(tail));
        }
    }
    pthread_mutex_unlock( &allocation_lock );
    if (err)
    {
        __atomic_store_n(&wine_nx_fex_error, err, __ATOMIC_RELAXED);
        wine_nx_fex_boot("publish failed", err, p->size);
    }
    else
    {
        static __thread unsigned int publications;
        if (!(publications++ % 256)) nx_hot_watch_current_worker();
        if (n == 2) nx_crash_fex_start();
        if (n <= 2) wine_nx_fex_boot(n == 1 ? "dispatcher" : "first block", 0, p->size);
        if (tail[0] && tail[0] == p->size)
        {
            extern __thread unsigned int wine_nx_loader_blocks;
            extern void wine_nx_fex_loader_block(unsigned long long, unsigned long long);
            nx_crash_fex_compile(tail[1], p->rx, (uint32_t)p->rw);
            if (wine_nx_loader_blocks)
            {
                wine_nx_loader_blocks--;
                wine_nx_fex_loader_block(tail[1], p->size);
            }
        }
        /* Capture the first busy handoff from loader to game, including
         * syscalls even if the initial sampling window has expired. */
        const unsigned long long threshold = 15ull << 20;
        unsigned long long prior = __atomic_fetch_add(&wine_nx_fex_bytes, p->size, __ATOMIC_RELAXED);
        /* Large applications can still be initializing after two 64 MiB
         * code buffers. Reopen one bounded sample window on that crossing. */
        const unsigned long long late = 128ull << 20;
        if ((prior < threshold && prior + p->size >= threshold) ||
            (prior < late && prior + p->size >= late)) nx_crash_fex_start();
    }
#endif
    if (err) return STATUS_INVALID_PARAMETER;
    return STATUS_SUCCESS;
}

static NTSTATUS heap_allocate( void *args )
{
    struct wine_nx_fex_heap *p = args;
    void *pointer;
    if (!p || !p->size || p->size > SIZE_MAX || p->zero > 1) return STATUS_INVALID_PARAMETER;
#ifdef __SWITCH2__
    static unsigned first_heap;
    if (!__atomic_load_n(&first_heap, __ATOMIC_RELAXED) &&
        !__atomic_exchange_n(&first_heap, 1, __ATOMIC_RELAXED)) wine_nx_fex_boot("first heap request", 0, p->size);
#endif
    pointer = p->zero ? calloc( 1, p->size ) : malloc( p->size );
    p->pointer = (ULONG_PTR)pointer;
    return pointer ? STATUS_SUCCESS : STATUS_NO_MEMORY;
}

static NTSTATUS heap_reallocate( void *args )
{
    struct wine_nx_fex_heap *p = args;
    void *pointer;
    if (!p || !p->size || p->size > SIZE_MAX || p->zero) return STATUS_INVALID_PARAMETER;
    pointer = realloc( (void *)(ULONG_PTR)p->pointer, p->size );
    if (!pointer) return STATUS_NO_MEMORY;
    p->pointer = (ULONG_PTR)pointer;
    return STATUS_SUCCESS;
}

static NTSTATUS heap_free( void *args )
{
    struct wine_nx_fex_heap *p = args;
    if (!p) return STATUS_INVALID_PARAMETER;
    free( (void *)(ULONG_PTR)p->pointer );
    p->pointer = 0;
    return STATUS_SUCCESS;
}

const unixlib_entry_t wine_nx_fex_unix_funcs[] =
{
    unsupported, unsupported, unsupported, unsupported, unsupported, unsupported, unsupported,
    query, allocate, release, flush, attach_thread, heap_allocate, heap_reallocate, heap_free, protect_code
};

C_ASSERT( sizeof(struct wine_nx_fex_query) == 8 );
C_ASSERT( sizeof(struct wine_nx_fex_retire_query) == 24 );
C_ASSERT( sizeof(struct wine_nx_fex_memory) == 24 );
C_ASSERT( sizeof(struct wine_nx_fex_heap) == 24 );
C_ASSERT( sizeof(struct wine_nx_fex_protection) == 16 );
