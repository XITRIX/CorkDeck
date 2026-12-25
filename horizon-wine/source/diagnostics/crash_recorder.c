/* Switch 2 startup recorder. Producers never acquire a libc lock or perform I/O.
 * Reserve separate slots for terminal events even under heavy sampling. */
#include <switch.h>
#include <stdatomic.h>
#include <stdio.h>
#include <stdint.h>
#include <string.h>
#include "../thread_profile.h"
#include "crash_recorder.h"
#ifdef __SWITCH2__
#include "native_report.h"
#include "../wait_trace.h"
#include "../game_trace.h"
#endif

enum { DEPTH = 16, NORMAL = 64, FIRST_FAULT = NORMAL + 8, SLOTS = FIRST_FAULT + 1 };
enum { EMPTY, WRITING, READY };
enum { REGISTERS_ONLY = 3 };
struct record {
    atomic_uint state;
    const char *event;
    uint64_t tick, pc, sp, far, rip, instructions, calls, rsp, target, frames[DEPTH];
    unsigned int handle, tid, code, count, sequence;
    union {
        struct { uintptr_t file, buffer; };
        struct {
            uintptr_t address, mapped, size;
            unsigned type, prot, firstperm, lastperm, eip, esp;
        } vm;
        struct { uintptr_t low, high; unsigned guestlow, guesthigh; } stack;
    };
    unsigned requested, returned, elapsed_us;
};
static const char execution_event[] = "fex_exec";
static const char read_event[] = "gc_io";
static const char worker_event[] = "worker_start";
static const char alloc_event[] = "worker_alloc";
static const char startup_alloc_event[] = "startup_alloc";
static const char conflict_event[] = "vm_conflict", following_event[] = "vm_following";
static struct record ring[SLOTS];
static atomic_uint sequence, dropped;
static atomic_bool enabled, first_fault;
static uint64_t base, start;
static __thread uint64_t last_sample, guest_pc;
static __thread unsigned ec_tid, ec_calls, ec_blocks, ec_allocs;
static __thread unsigned ec_continues, startup_files;
static __thread unsigned ec_waits;
static atomic_bool ec_started;
static atomic_uint_fast64_t ec_first_wait;
/* Keep the whole bounded sample in native.log as well. The regular stack
 * ring can lose the last batch on an abrupt exit during the handoff. */
enum { EC_LAUNCH_CALLS = 64, EC_LAUNCH_BLOCKS = 48 };
static __thread unsigned ec_queued, launch_calls, launch_blocks;
static __thread unsigned launch_files, launch_reads, launch_results;
static int ec_launch_interval(uint64_t now);

/* Preserve the start of the handoff even if HOS ends the session before
 * the regular recorder drains. Zero denotes the initial thread here. */
static void launch_note(const char *step, uintptr_t value)
{
#ifdef __SWITCH2__
    nx_native_worker(0, step, value);
#else
    (void)step;
    (void)value;
#endif
}
static unsigned startup_handle;
static __thread uint64_t last_startup_alloc;
static __thread uintptr_t ec_entry;
static __thread int ec_translated;
static __thread uint64_t instructions, calls, guest_rsp, target, last_progress;
static AppletHookCookie cookie;
static FILE *output;
static int opened;
static uint64_t last_flush, last_drain;

/* Wine holds its VM lock here. Publish only immutable session data and
 * let the recorder thread handle formatting and SD writes. */
static struct {
    const char *name;
    uint64_t address, size, tick;
    atomic_bool ready;
} images[320];
static atomic_uint image_count;
static unsigned int next_image;
/* The native image table is published before runtime_describe_image knows
 * the alias. Keep both views without rewriting a published record. */
static _Atomic uint64_t alias_base, alias_size;
void nx_crash_guest_image(uint64_t guest, uint64_t size)
{
    atomic_store_explicit(&alias_base,guest,memory_order_relaxed);
    atomic_store_explicit(&alias_size,size,memory_order_release);
}


void nx_crash_image(const char *persistent_name, uint64_t address, uint64_t size)
{
    if (!atomic_load_explicit(&enabled, memory_order_acquire)) return;
    unsigned int i = atomic_fetch_add(&image_count, 1);
    if (i >= sizeof(images)/sizeof(images[0])) return;
    images[i].name = persistent_name;
    images[i].address = address;
    images[i].size = size;
    images[i].tick = armGetSystemTick();
    atomic_store_explicit(&images[i].ready, true, memory_order_release);
}

/* Short startup window. Keep producer slots separate from fault records. */
/* File reads arrive in bursts. Keep the capture open across decode gaps
 * without re-enabling the heavyweight syscall or FEX compilation hooks. */
static _Atomic uint64_t movie_tick, display_tick, vulkan_start_tick, first_present_tick;
static atomic_uint display_count;
static _Atomic uint64_t last_present_tick, slow_frame_tick;
static atomic_bool managed_startup;
static atomic_uint gc_events;
static _Atomic uint64_t gc_tick;
static _Atomic uint64_t worker_exit_tick;
unsigned int nx_fex_sampling;

void nx_crash_managed_start(void)
{
    atomic_store_explicit(&managed_startup,true,memory_order_relaxed);
}

/* Loading can finish long after the initial frames. Keep one bounded window
 * across the first worker exit after presentation, even if rendering stalls. */
static int display_recent(uint64_t now)
{
    uint64_t exit_tick=atomic_load_explicit(&worker_exit_tick,memory_order_relaxed);
    if (exit_tick && now>=exit_tick && armTicksToNs(now-exit_tick)<5000000000ULL) return 1;
    uint64_t tick=atomic_load_explicit(&display_tick,memory_order_relaxed);
    return tick && now>=tick && armTicksToNs(now-tick)<1000000000ULL;
}
/* A splash screen can finish before asset uploads and pipeline creation.
 * Bound this by wall time as well as frames so a static menu cannot keep
 * detailed capture active. Managed games have their own sampling window. */
static int loading_after_present(uint64_t now)
{
    if (atomic_load_explicit(&display_count,memory_order_relaxed) > 128) return 0;
    uint64_t tick = atomic_load_explicit(&first_present_tick,memory_order_relaxed);
    return tick && now >= tick && armTicksToNs(now - tick) < 10000000000ULL;
}

/* The counters run continuously. Poll faster for five seconds after a
 * long gameplay frame, at most once per 15 s.
 * Ignore pauses of a second or more, including suspend and HOME. */
static int after_slow_frame(uint64_t now)
{
    uint64_t tick = atomic_load_explicit(&slow_frame_tick,memory_order_relaxed);
    return tick && now >= tick && armTicksToNs(now - tick) < 5000000000ULL;
}

static void note_present_interval(unsigned frame, uint64_t now)
{
    uint64_t last = atomic_exchange_explicit(&last_present_tick,now,memory_order_relaxed);
    if (!last || frame <= 128 || now <= last) return;
    uint64_t gap = armTicksToNs(now - last);
    if (gap < 150000000ULL || gap >= 1000000000ULL) return;
    uint64_t prev = atomic_load_explicit(&slow_frame_tick,memory_order_relaxed);
    if (prev && (now <= prev || armTicksToNs(now - prev) < 15000000000ULL)) return;
    atomic_store_explicit(&slow_frame_tick,now,memory_order_relaxed);
}

int nx_gpu_detail_active(void)
{
    uint64_t now = armGetSystemTick();
    /* Limit fast polling before the first present for games that never draw. */
    if (!atomic_load_explicit(&display_count,memory_order_relaxed)) {
        uint64_t tick = atomic_load_explicit(&vulkan_start_tick,memory_order_relaxed);
        if (tick && now >= tick && armTicksToNs(now - tick) < 10000000000ULL) return 1;
    }
    return display_recent(now) || loading_after_present(now) || after_slow_frame(now);
}
void nx_crash_movie_read(void)
{
    atomic_store_explicit(&movie_tick,armGetSystemTick(),memory_order_relaxed);
}
static int movie_recent(uint64_t now)
{
    uint64_t tick=atomic_load_explicit(&movie_tick,memory_order_relaxed);
    return tick && now>=tick && armTicksToNs(now-tick)<3000000000ULL;
}
static int rapid_capture(uint64_t now)
{
    return movie_recent(now) || display_recent(now) || loading_after_present(now);
}
int nx_crash_movie_active(void) { return movie_recent(armGetSystemTick()); }

static _Atomic uint64_t focus_tick;
void nx_crash_focus(void)
{
    atomic_store(&focus_tick,armGetSystemTick());
}
static int focused(uint64_t now)
{
    uint64_t tick=atomic_load_explicit(&focus_tick,memory_order_relaxed);
    return tick && now>=tick && armTicksToNs(now-tick)<3000000000ULL;
}

/* Aliased PE32 launchers can enter guest code several seconds after
 * startup. Preserve short-lived activity after the initial DLL walk. */
static int alias_startup(uint64_t now)
{
    return atomic_load_explicit(&alias_size, memory_order_relaxed) &&
           now >= start && armTicksToNs(now - start) < 12000000000ULL;
}

static uint64_t sample_interval(uint64_t now)
{
    if (alias_startup(now)) return 10000000ULL;
    if (focused(now)) return 20000000ULL;
    if (atomic_load_explicit(&managed_startup,memory_order_relaxed) && display_recent(now)) return 100000000ULL;
    uint64_t elapsed = armTicksToNs(now-start);
    if (elapsed < 1000000000ULL) return 25000000ULL;
    /* ARM64EC can spend several seconds loading DLLs before the first guest block. */
    return elapsed < 10000000000ULL ? 100000000ULL : 2000000000ULL;
}

static uint64_t word(uint64_t p) { return *(const volatile uint64_t *)(uintptr_t)p; }

static struct record *claim_record(int urgent)
{
    if (!atomic_load_explicit(&enabled, memory_order_acquire)) return NULL;
    unsigned int n = atomic_fetch_add(&sequence, 1);
    /* Worker exits share the urgent queue. Keep the first hardware fault
     * independent and drain it first even when all other slots are full. */
    unsigned int first = urgent == REGISTERS_ONLY ? FIRST_FAULT : urgent ? NORMAL : 0;
    unsigned int limit = urgent == REGISTERS_ONLY ? 1 : urgent ? FIRST_FAULT - NORMAL : NORMAL;
    struct record *r = NULL;
    for (unsigned int i = 0; i < limit; i++) {
        unsigned int expected = EMPTY;
        struct record *slot = &ring[first + (n+i)%limit];
        if (atomic_compare_exchange_strong(&slot->state, &expected, WRITING)) { r = slot; break; }
    }
    if (!r) { atomic_fetch_add(&dropped, 1); return NULL; }
    r->sequence = n;
    r->tick = armGetSystemTick();
    return r;
}

extern unsigned wine_nx_saved_worker_context(unsigned *, unsigned *) __attribute__((weak));

static void capture_record(int service, const char *event, unsigned int tid, unsigned int code, uint64_t pc,
                    uint64_t lr, uint64_t fp, uint64_t sp, uint64_t far, int urgent)
{
    struct record *r = claim_record(urgent);
    if (!r) return;
    r->event = event;
    r->tid = tid;
    r->code = code;
    r->pc = pc;
    r->sp = sp;
    r->far = far;
    if (urgent == REGISTERS_ONLY) {
        /* No TLS, guest memory or stack queries on the first pass. */
        r->handle = 0;
        r->rip = r->instructions = r->calls = r->rsp = r->target = 0;
        r->frames[0] = lr;
        r->count = lr != 0;
    } else {
        r->handle = threadGetCurHandle();
        r->rip = guest_pc;
        r->instructions = instructions;
        r->calls = calls;
        r->rsp = guest_rsp;
        r->target = target;
        /* Service snapshots describe the last spilled CPU state. A compiled
         * block address on this thread need not have executed at all. */
        if (service && !ec_tid && wine_nx_saved_worker_context) {
            unsigned eip = 0, esp = 0;
            unsigned thread = wine_nx_saved_worker_context(&eip, &esp);
            if (thread) {
                r->tid = thread;
                r->rip = eip;
                r->rsp = esp;
                r->target = 0;
            }
        }
        MemoryInfo info;
        u32 page;
        uint64_t hi = 0;
        if (fp && sp && R_SUCCEEDED(svcQueryMemory(&info, &page, sp)) && (info.perm & Perm_R) &&
            sp >= info.addr && sp - info.addr < info.size) hi = info.addr + info.size;
        r->count = nx_prof_callers(lr, fp, sp, hi, word, r->frames, DEPTH);
    }
    atomic_store_explicit(&r->state, READY, memory_order_release);
    /* Allow the sender to run before a non-returning call. Never wait indefinitely. */
    if (urgent == 1 || urgent == REGISTERS_ONLY)
        for (int i = 0; i < 30 && atomic_load(&r->state) == READY; i++) svcSleepThread(5000000);
}

static void capture(const char *event, unsigned int tid, unsigned int code, uint64_t pc,
                    uint64_t lr, uint64_t fp, uint64_t sp, uint64_t far, int urgent)
{
    capture_record(0,event,tid,code,pc,lr,fp,sp,far,urgent);
}

static void capture_service(const char *event, unsigned code, uintptr_t fn, unsigned detail, int urgent)
{
    capture_record(1,event,ec_tid,code,0,fn,0,0,detail,urgent);
}

void nx_crash_managed_gc(const char *line)
{
    if (!atomic_load_explicit(&managed_startup, memory_order_relaxed) ||
        !atomic_load_explicit(&enabled, memory_order_relaxed)) return;
    const char *event;
    if (!strncmp(line,"Mono: GC_MINOR:",15)) event="gc_minor";
    else if (!strncmp(line,"Mono: GC_MAJOR:",15)) event="gc_major";
    else return; /* Sweep statistics do not indicate another collection. */
    unsigned n=atomic_fetch_add_explicit(&gc_events,1,memory_order_relaxed)+1;
    if (n>32 && (n & (n-1))) return;
    atomic_store_explicit(&gc_tick,armGetSystemTick(),memory_order_relaxed);
    if (atomic_load_explicit(&display_count,memory_order_relaxed))
        __atomic_store_n(&nx_fex_sampling,1,__ATOMIC_RELEASE);
    capture(event,0,atomic_load_explicit(&display_count,memory_order_relaxed),0,0,0,0,0,0);
}

/* One marker per thread and operation after a sampled collection. An
 * operation already in flight at collection time doesn't count as new work. */
static int after_collection(uint64_t started, uint64_t *previous)
{
    uint64_t tick=atomic_load_explicit(&gc_tick,memory_order_relaxed);
    if (!tick || tick==*previous || started<tick) return 0;
    *previous=tick;
    return armTicksToNs(started-tick)<1000000000ULL;
}

void nx_crash_managed_read(uintptr_t file, uintptr_t buffer, unsigned requested, unsigned returned, unsigned status)
{
    if (launch_calls && launch_reads < 8 && ec_launch_interval(armGetSystemTick())) {
        ++launch_reads;
        launch_note("EC read completed status/bytes", ((uint64_t)status << 32) | returned);
    }
    /* Sample actual regular-file completions independently of the syscall
     * throttle. Keep separate budgets for short reads and errors. */
    static __thread uint64_t previous;
    static __thread unsigned counts[3];
    uint64_t tick=atomic_load_explicit(&gc_tick,memory_order_relaxed);
    if (!tick || !atomic_load_explicit(&enabled,memory_order_relaxed)) return;
    uint64_t now=armGetSystemTick();
    if (now<tick || armTicksToNs(now-tick)>=1000000000ULL) return;
    if (previous!=tick) {
        previous=tick;
        counts[0]=counts[1]=counts[2]=0;
    }
    unsigned n=++counts[status ? 2 : returned<requested];
    if (n>4 && (n & (n-1))) return;
    struct record *r=claim_record(0);
    if (!r) return;
    r->event=read_event;
    r->handle=threadGetCurHandle();
    r->code=status;
    r->file=file;
    r->buffer=buffer;
    r->requested=requested;
    r->returned=returned;
    r->elapsed_us=armTicksToNs(now-tick)/1000;
    r->pc=0;
    atomic_store_explicit(&r->state,READY,memory_order_release);
}

void nx_crash_managed_page(const char *persistent_event, unsigned int page)
{
    /* Called with FEX locks held. No stack walk, blocking or file I/O. */
    capture(persistent_event,0,page,0,0,0,0,0,0);
}

int nx_crash_managed_invalidate(unsigned int page)
{
    /* A busy main thread must not hide a worker's first invalidation.
     * Keep occasional timeline samples between the sparse log messages. */
    static __thread unsigned int count;
    static __thread uint64_t last;
    uint64_t now = armGetSystemTick();
    ++count;
    int report = count <= 4 || !(count & (count - 1));
    if (report || armTicksToNs(now - last) >= 100000000ULL) {
        nx_crash_managed_page("fex_invalidate",page);
        last = now;
    }
    return report;
}

void nx_crash_wow64_suspend(int resumed)
{
    /* No stack walk, blocking or I/O while another guest thread is waiting. */
    static __thread unsigned requests;
    if (!atomic_load_explicit(&managed_startup,memory_order_relaxed)) return;
    if (!resumed && requests <= 8) requests++;
    if (requests > 8) return;
    capture(resumed ? "wow64_resume" : "wow64_suspend",0,requests,0,0,0,0,0,0);
}

#define HERE(name,tid,code,urgent) do { \
    uint64_t sp_; __asm__ volatile("mov %0, sp" : "=r"(sp_)); \
    capture(name,tid,code,0,(uintptr_t)__builtin_return_address(0), \
            (uintptr_t)__builtin_frame_address(0),sp_,0,urgent); \
} while (0)

/* The loader probes hundreds of function names through indices 1 and 2.
 * Sample the actual calls and keep SD I/O off the calling thread. */
unsigned int nx_crash_vk_enter(unsigned int index, uintptr_t fn)
{
    static atomic_uint count;
    static atomic_uint seen[32];
    if (index >= 1024 || index == 1 || index == 2 || !atomic_load_explicit(&enabled, memory_order_relaxed) ||
        atomic_load_explicit(&count, memory_order_relaxed) >= 96) return 0;
    unsigned int mask = 1u << (index % 32);
    if ((atomic_load_explicit(&seen[index / 32], memory_order_relaxed) & mask) ||
        (atomic_fetch_or_explicit(&seen[index / 32], mask, memory_order_relaxed) & mask)) return 0;
    unsigned int id = atomic_fetch_add_explicit(&count, 1, memory_order_relaxed) + 1;
    if (id > 96) return 0;
    if (id == 1) {
        atomic_store_explicit(&vulkan_start_tick,armGetSystemTick(),memory_order_relaxed);
        nx_crash_focus();
    }
    capture_service("vk_enter",index,fn,id,0);
    return id;
}

void nx_crash_vk_leave(unsigned int serial, unsigned int status, uintptr_t fn)
{
    capture_service("vk_leave",status,fn,serial,0);
}

void nx_crash_wine_continue(uintptr_t pc, uintptr_t sp, unsigned int flags, int route)
{
    static atomic_uint samples;
    extern int wine_nx_fex_active;
    if (!wine_nx_fex_active || !atomic_load_explicit(&enabled, memory_order_relaxed)) return;
    /* Earlier DLL threads can exhaust the process sample limit. Preserve
     * the first two continuations from each executable worker separately. */
    if (ec_continues && !atomic_load_explicit(&display_count,memory_order_relaxed)) {
        --ec_continues;
        if (ec_calls < 8) ec_calls = 8;
#ifdef __SWITCH2__
        nx_native_worker(ec_tid, route == 2 ? "EC continue local stack" :
                         route == 1 ? "EC continue guest stack" : "EC continue native", pc);
#endif
    } else if (atomic_fetch_add_explicit(&samples, 1, memory_order_relaxed) >= 32) return;
    capture("wine_continue", ec_tid, flags, pc, 0, 0, sp, route, 0);
}

void nx_crash_wine_raise(unsigned int code, uintptr_t address, int first_chance)
{
    static atomic_uint samples;
    extern int wine_nx_fex_active;
    if (!wine_nx_fex_active || !atomic_load_explicit(&enabled, memory_order_relaxed)) return;
    if (first_chance && atomic_fetch_add_explicit(&samples, 1, memory_order_relaxed) >= 32) return;
    capture(first_chance ? "wine_raise" : "wine_unhandled", 0, code, address,
            (uintptr_t)__builtin_return_address(0), 0, 0, 0, !first_chance);
}

/* The first translated DLL can run well before the first Vulkan call.
 * Keep this window independent of later Vulkan focus requests. */
static _Atomic uint64_t fex_start, fex_window = 12000000000ULL;
static atomic_uint startup_delay_ms;
static atomic_bool ec_rearmed, ec_entry_rearmed;
static atomic_uint ec_workers, vm_probes;
static __thread uint64_t pending_conflict;
void nx_crash_startup_delay(unsigned ms)
{
    atomic_store(&startup_delay_ms, ms > 9000 ? 9000 : ms);
}
void nx_crash_fex_start(void)
{
    if (!atomic_load(&enabled)) return;
    nx_crash_focus();
    atomic_store(&fex_window,12000000000ULL + 1000000ULL * atomic_exchange(&startup_delay_ms,0));
    atomic_store(&fex_start,armGetSystemTick());
    __atomic_store_n(&nx_fex_sampling,1,__ATOMIC_RELEASE);
}

/* The first native worker after a slow client startup can arrive after
 * the initial translation window. Reopen once, never for a running game. */
int nx_crash_ec_worker_start(unsigned tid, uintptr_t entry)
{
    if (!atomic_load_explicit(&enabled,memory_order_acquire) || atomic_load(&display_count) ||
        atomic_load(&managed_startup) || atomic_load(&ec_workers)>=64) return 0;
    uint64_t now=armGetSystemTick(), begin=atomic_load(&fex_start);
    if (now<start || armTicksToNs(now-start)>=60000000000ULL ||
        atomic_fetch_add(&ec_workers,1)>=64) return 0;
    ec_tid = tid;
    ec_queued = 0;
    ec_blocks = 0;
    ec_allocs = 0;
    ec_continues = 0;
    ec_waits = 0;
    ec_translated = 0;
    /* The main executable may start its first worker after dozens of
     * client and RPC threads. Reserve a short trace for those workers. */
    ec_entry = atomic_load_explicit(&images[0].ready,memory_order_acquire) &&
               entry - images[0].address < images[0].size ? entry : 0;
    ec_calls = ec_entry ? 4 : 0;
    if (begin && now>=begin && armTicksToNs(now-begin)>=atomic_load(&fex_window) &&
        !atomic_exchange(&ec_rearmed,true)) nx_crash_fex_start();
    return 1;
}

/* Called with the server lock held. Publish scalar values only. A blocked
 * worker can be healthy while the initial thread continues loading. */
void nx_crash_ec_wait(unsigned tid, const char *step, uintptr_t object)
{
    if (!ec_entry || !ec_translated || tid != ec_tid || ec_queued >= 4 ||
        !atomic_load_explicit(&enabled, memory_order_relaxed) ||
        atomic_load_explicit(&display_count, memory_order_relaxed)) return;
    ++ec_queued;
    uint_fast64_t expected = 0;
    atomic_compare_exchange_strong_explicit(&ec_first_wait, &expected, armGetSystemTick(),
                                            memory_order_relaxed, memory_order_relaxed);
#ifdef __SWITCH2__
    nx_native_worker(tid, step, object);
#else
    (void)step;
    (void)object;
#endif
}

/* The previous 25 ms sampling interval could miss the entire handoff.
 * Sample only the launching thread, for at most half a second once. */
static int ec_launch_interval(uint64_t now)
{
    uint64_t tick = atomic_load_explicit(&ec_first_wait, memory_order_relaxed);
    return tick && now >= tick && armTicksToNs(now - tick) < 500000000ULL &&
           atomic_load_explicit(&enabled, memory_order_relaxed) &&
           !atomic_load_explicit(&display_count, memory_order_relaxed) &&
           threadGetCurHandle() == startup_handle;
}

void nx_crash_ec_file(unsigned id, unsigned kind, unsigned bytes)
{
    if (!launch_calls || launch_files >= 12 || !ec_launch_interval(armGetSystemTick())) return;
    ++launch_files;
    if (id == 0x06)
        launch_note(kind ? "EC read high buffer bytes" : "EC read low buffer bytes", bytes);
    else
        launch_note(id == 0x11 ? "EC file query class/bytes" : "EC volume query class/bytes",
                    ((uint64_t)kind << 32) | bytes);
}

/* Single profiler producer, after resume. Never walk a different thread's
 * stack or report a compilation address as its executing guest PC. */
static int record_execution(unsigned handle, unsigned tid, uint64_t pc, uint64_t lr, uint64_t sp, uint64_t rip, unsigned precise, uint32_t esp_sample, uint64_t return_sp)
{
    struct record *r = claim_record(0);
    if (!r) return 0;
    r->event = execution_event;
    r->handle = handle;
    r->tid = tid;
    r->code = precise;
    r->pc = pc;
    r->sp = sp;
    r->rip = rip;
    r->far = r->instructions = r->calls = r->target = 0;
    /* A sampled static register can lag the instruction within a block. */
    const int pe32 = rip && (atomic_load_explicit(&alias_size, memory_order_relaxed) ||
                             atomic_load_explicit(&managed_startup, memory_order_relaxed));
    r->rsp = pe32 ? esp_sample : 0;
    /* For PE32 execution samples target records FEX's return predictor cursor. */
    r->target = pe32 ? return_sp : 0;
    r->frames[0] = lr;
    r->count = lr != 0;
    atomic_store_explicit(&r->state, READY, memory_order_release);
    return 1;
}

void nx_crash_execution(unsigned handle, unsigned tid, uint64_t pc, uint64_t lr, uint64_t sp, uint64_t rip, unsigned precise, uint32_t esp_sample, uint64_t return_sp)
{
    static uint64_t last;
    uint64_t now = armGetSystemTick(), begin = atomic_load(&fex_start);
    if (!begin || now < begin || !atomic_load_explicit(&enabled,memory_order_relaxed)) return;
    /* Reuse the profiler's existing post-resume samples during playback.
     * Do not turn per-syscall tracing back on after the startup burst. */
    int rolling = armTicksToNs(now-begin) >= atomic_load(&fex_window);
    uint64_t interval = rolling ? (rapid_capture(now) ? 20000000ULL : 200000000ULL) :
                                  alias_startup(now) ? 10000000ULL : focused(now) ? 20000000ULL : 100000000ULL;
    if (!rolling && atomic_load_explicit(&managed_startup,memory_order_relaxed) && display_recent(now))
        interval = 20000000ULL;
    if (last && armTicksToNs(now-last) < interval) return;
    if (record_execution(handle,tid,pc,lr,sp,rip,precise,esp_sample,return_sp)) last = now;
}

void nx_crash_worker_execution(unsigned handle, unsigned tid, uint64_t pc, uint64_t lr, uint64_t sp, uint64_t rip, unsigned precise, uint32_t esp_sample, uint64_t return_sp)
{
    /* Only the sampler calls this, after resuming the target. Bound worker
     * traffic independently so a busy pool cannot crowd out main samples. */
    static uint64_t last[64], last_any;
    uint64_t now = armGetSystemTick(), begin = atomic_load(&fex_start);
    if (!begin || now < begin || !atomic_load_explicit(&enabled,memory_order_relaxed)) return;
    int rolling = armTicksToNs(now-begin) >= atomic_load(&fex_window);
    if (!rolling && !focused(now) && !alias_startup(now) && !display_recent(now)) return;
    unsigned slot = (handle ^ (handle >> 15)) & 63;
    int movie = rolling && rapid_capture(now);
    uint64_t any_limit = !rolling ? 4000000ULL : movie ? 10000000ULL : 100000000ULL;
    uint64_t slot_limit = !rolling ? 30000000ULL : movie ? 60000000ULL : 500000000ULL;
    /* A compiler sample can otherwise hide the whole guest call between
     * two compilations. Keep the aggregate worker budget unchanged. */
    if (!rolling && rip && alias_startup(now)) slot_limit = any_limit;
    if ((last_any && armTicksToNs(now-last_any) < any_limit) ||
        (last[slot] && armTicksToNs(now-last[slot]) < slot_limit)) return;
    if (record_execution(handle,tid,pc,lr,sp,rip,precise,esp_sample,return_sp)) last[slot] = last_any = now;
}

/* Managed loading may outlast the initial syscall budget. Reopen only
 * around the sampled collection or first exit during presentation, with
 * no extension from subsequent workers or ordinary frames. */
static int managed_handoff(uint64_t now)
{
    if (!atomic_load_explicit(&managed_startup,memory_order_relaxed) ||
        !atomic_load_explicit(&display_count,memory_order_relaxed)) return 0;
    uint64_t gc=atomic_load_explicit(&gc_tick,memory_order_relaxed);
    uint64_t exited=atomic_load_explicit(&worker_exit_tick,memory_order_relaxed);
    return (gc && (now<gc || armTicksToNs(now-gc)<1000000000ULL)) ||
           (exited && (now<exited || armTicksToNs(now-exited)<5000000000ULL));
}

static __thread uint64_t managed_worker_tick;

/* Preserve the latest non-polling call on each thread between drains.
 * The ordinary ring samples the first call after a timeout, often a clock
 * query. No argument buffers, stack reads or file I/O on the caller. */
enum { RECENT_THREADS = 128, RECENT_LINES = 4096 };
struct recent_call {
    atomic_bool busy;
    const char *module;
    uintptr_t handler;
    uint64_t tick, written;
    unsigned handle, id;
};
static struct recent_call recent[RECENT_THREADS][2];
static atomic_uint recent_count, recent_lines;

static void remember_call(const char *module, unsigned id, uintptr_t handler, uint64_t now)
{
    static __thread unsigned slot;
    if (atomic_load_explicit(&recent_lines,memory_order_relaxed) >= RECENT_LINES) return;
    if (!slot) slot = atomic_fetch_add_explicit(&recent_count,1,memory_order_relaxed)+1;
    if (slot > RECENT_THREADS) return;
    struct recent_call *call = &recent[slot-1][module != NULL];
    if (atomic_exchange_explicit(&call->busy,true,memory_order_acquire)) return;
    call->module = module;
    call->handler = handler;
    call->tick = now;
    call->id = id;
    call->handle = threadGetCurHandle();
    atomic_store_explicit(&call->busy,false,memory_order_release);
}

void nx_crash_unix_call(const char *module, unsigned id, uintptr_t handler)
{
    if (!__atomic_load_n(&nx_fex_sampling,__ATOMIC_RELAXED) ||
        !atomic_load_explicit(&enabled,memory_order_relaxed)) return;
    remember_call(module,id,handler,armGetSystemTick());
}
static __thread unsigned worker_allocs, managed_worker_tid;

void nx_crash_managed_worker_start(unsigned tid, unsigned entry, uintptr_t low, uintptr_t high,
                                   unsigned guestlow, unsigned guesthigh)
{
    uint64_t now=armGetSystemTick();
    if (!managed_handoff(now) || !atomic_load_explicit(&enabled,memory_order_relaxed)) return;
    managed_worker_tick=now;
    managed_worker_tid=tid;
    worker_allocs=0;
    struct record *r=claim_record(0);
    if (!r) return;
    r->event=worker_event;
    r->handle=threadGetCurHandle();
    r->tid=tid;
    r->code=entry;
    r->sp=(uintptr_t)&now;
    r->stack.low=low;
    r->stack.high=high;
    r->stack.guestlow=guestlow;
    r->stack.guesthigh=guesthigh;
    atomic_store_explicit(&r->state,READY,memory_order_release);
}

/* Query the kernel after Wine releases the VM lock. Never touch the
 * allocated bytes. A failed query is distinct from a no-access page. */
static unsigned worker_permission(uintptr_t address)
{
    MemoryInfo info;
    u32 page;
    if (R_SUCCEEDED(svcQueryMemory(&info,&page,address)) &&
        address>=info.addr && address-info.addr<info.size) return info.perm;
    return UINT32_MAX;
}

/* Report the next allocation on the same thread, without assuming that
 * it retries the conflicting request. Never read or probe guest memory. */
static void record_conflict(uintptr_t requested, uintptr_t mapped, uintptr_t size,
                            unsigned type, unsigned prot, unsigned status)
{
    int conflict = requested && status==0xc0000018u;
    if (!pending_conflict && !conflict) return;
    uint64_t now=armGetSystemTick(), prior=pending_conflict;
    pending_conflict=0;
    if (!atomic_load_explicit(&enabled,memory_order_acquire) || atomic_load(&display_count) ||
        now<start || armTicksToNs(now-start)>=60000000000ULL) return;
    if (conflict && atomic_load(&vm_probes)<64 && atomic_fetch_add(&vm_probes,1)<64)
        pending_conflict=now;
    else if (!prior || prior<start || now<prior || armTicksToNs(now-prior)>100000000ULL) return;
    struct record *r=claim_record(0);
    if (!r) return;
    r->event=pending_conflict ? conflict_event : following_event;
    r->handle=threadGetCurHandle();
    r->code=status;
    r->vm.address=requested;
    r->vm.mapped=mapped;
    r->vm.size=size;
    r->vm.type=type;
    r->vm.prot=prot;
    atomic_store_explicit(&r->state,READY,memory_order_release);
}

/* Clock polls can take the last sample before a loader allocation. Record
 * its outcome independently and check the returned range after the VM lock
 * is released. Only the launch thread and newly translated EC entries are
 * eligible. A translation address is not a sampled instruction pointer. */
static void record_startup_alloc(uintptr_t requested, uintptr_t mapped, uintptr_t size,
                                 unsigned type, unsigned prot, unsigned status)
{
    if (!atomic_load_explicit(&enabled,memory_order_acquire) ||
        atomic_load_explicit(&display_count,memory_order_relaxed) ||
        atomic_load_explicit(&managed_startup,memory_order_relaxed) ||
        !atomic_load_explicit(&fex_start,memory_order_relaxed)) return;
    unsigned handle=threadGetCurHandle();
    if (handle!=startup_handle && !ec_allocs) return;
    uint64_t now=armGetSystemTick();
    if (now<start || armTicksToNs(now-start)>=60000000000ULL) return;
    if (handle==startup_handle) {
        if (last_startup_alloc && now>=last_startup_alloc &&
            armTicksToNs(now-last_startup_alloc)<25000000ULL) return;
        last_startup_alloc=now;
    } else --ec_allocs;
    struct record *r=claim_record(0);
    if (!r) return;
    r->event=startup_alloc_event;
    r->handle=handle;
    r->tid=ec_tid;
    r->code=status;
    r->vm.address=requested;
    r->vm.mapped=mapped;
    r->vm.size=size;
    r->vm.type=type;
    r->vm.prot=prot;
    r->vm.firstperm=r->vm.lastperm=UINT32_MAX;
    uintptr_t begin=requested ? requested : mapped;
    if (!status && mapped && size && size-1<=UINTPTR_MAX-begin) {
        r->vm.firstperm=worker_permission(begin);
        r->vm.lastperm=worker_permission(begin+size-1);
    }
    atomic_store_explicit(&r->state,READY,memory_order_release);
}

/* Sampling syscalls every 25 ms hides immediate allocation retries. Keep
 * bounded result records per late worker, without reading guest pointers. */
void nx_crash_managed_alloc(uintptr_t requested, uintptr_t mapped, uintptr_t size,
                            unsigned type, unsigned prot, unsigned status)
{
    if (!managed_worker_tick || worker_allocs>=16) {
        record_conflict(requested,mapped,size,type,prot,status);
        record_startup_alloc(requested,mapped,size,type,prot,status);
        return;
    }
    uint64_t now=armGetSystemTick();
    if (now<managed_worker_tick || armTicksToNs(now-managed_worker_tick)>=2000000000ULL) {
        managed_worker_tick=0;
        return;
    }
    ++worker_allocs;
    struct record *r=claim_record(0);
    if (!r) return;
    r->event=alloc_event;
    r->handle=threadGetCurHandle();
    r->code=status;
    r->vm.address=requested;
    r->vm.mapped=mapped;
    r->vm.size=size;
    r->vm.type=type;
    r->vm.prot=prot;
    r->sp=(uintptr_t)&now;
    r->vm.eip=r->vm.esp=0;
    if (wine_nx_saved_worker_context) wine_nx_saved_worker_context(&r->vm.eip,&r->vm.esp);
    r->vm.firstperm=r->vm.lastperm=UINT32_MAX;
    uintptr_t begin=requested ? requested : mapped;
    if (!status && mapped && size && size-1<=UINTPTR_MAX-begin) {
        r->vm.firstperm=worker_permission(begin);
        r->vm.lastperm=worker_permission(begin+size-1);
    }
    atomic_store_explicit(&r->state,READY,memory_order_release);
}

/* Keep late VM failures separate from the finite startup ring. A single
 * atomic word keeps the error and originating thread together. A noisy
 * address probe must not overwrite a failed decommit or protection change. */
static struct {
    _Atomic uint64_t latest;
    atomic_uint count;
    unsigned sent;
} vm_errors[5];
static uint64_t last_vm_report;

void nx_crash_vm_failure(unsigned id, unsigned status, unsigned tid)
{
    unsigned slot;
    if (!atomic_load_explicit(&enabled, memory_order_relaxed)) return;
    switch (id) {
    case 0x18: case 0x6b: slot=0; break;
    case 0x1e: slot=1; break;
    case 0x28: case 0xb0: slot=2; break;
    case 0x2a: case 0x104: slot=3; break;
    case 0x50: slot=4; break;
    default: return;
    }
    uint64_t value = ((uint64_t)(tid & 0xfffff) << 44) | ((uint64_t)id << 32) | status;
    atomic_store_explicit(&vm_errors[slot].latest,value,memory_order_relaxed);
    atomic_fetch_add_explicit(&vm_errors[slot].count,1,memory_order_release);
}

int nx_crash_sys_enter(unsigned int id, uintptr_t handler)
{
    static __thread uint64_t last;
    uint64_t now=armGetSystemTick(), begin=atomic_load(&fex_start);
    if (!begin || !atomic_load_explicit(&enabled, memory_order_relaxed)) return 0;
    /* Wine's ARM64 syscall IDs from ntdll/ntsyscalls.h. These can transfer
     * control without ever returning through the normal dispatcher. */
    if (id==0x2c || id==0xd5 || id==0xd6) {
        static atomic_uint seen;
        unsigned bit=id==0x2c ? 1 : id==0xd5 ? 2 : 4;
        if (atomic_fetch_or_explicit(&seen,bit,memory_order_relaxed)&bit) return 0;
        capture_service("sys_terminal",id,handler,0,1);
        return 1;
    }
    /* Workers can still be signing in after the initial loader burst. */
    uint64_t elapsed = now < begin ? 0 : armTicksToNs(now-begin);
    if (elapsed >= atomic_load(&fex_window) && !managed_handoff(now)) {
        /* Don't lose a concurrent rearm between checking and closing. */
        __atomic_exchange_n(&nx_fex_sampling,0,__ATOMIC_ACQ_REL);
        if (begin==atomic_load(&fex_start) && !managed_handoff(now)) return 0;
        __atomic_store_n(&nx_fex_sampling,1,__ATOMIC_RELEASE);
    }
    if (id!=0x31 && id!=0x34 && id!=0x04 && id!=0x5b && id!=0x46 && id!=0x5a)
        remember_call(NULL,id,handler,now);
    if (atomic_load_explicit(&managed_startup,memory_order_relaxed) &&
        atomic_load_explicit(&display_count,memory_order_relaxed)) {
        static __thread uint64_t last_gc_sys;
        if (after_collection(now,&last_gc_sys)) {
            /* Pair with the usual sys_leave, even for calls normally filtered. */
            capture_service("gc_sys",id,handler,0,0);
            return 1;
        }
        /* Timing queries from the JIT otherwise consume the entire sample
         * budget. Keep suspension and context calls separate from file I/O. */
        static atomic_uint context_events;
        if (id==0xfb || id==0x52 || id==0x9d || id==0xe4) {
            if (atomic_fetch_add_explicit(&context_events,1,memory_order_relaxed)>=64) return 0;
        } else if (id==0x25 || id==0x0d) {
            /* ThreadWow64Context requests are filtered in the dispatcher. */
            static atomic_uint wow64_events;
            if (atomic_fetch_add_explicit(&wow64_events,1,memory_order_relaxed)>=8) return 0;
        } else {
            if (id!=0x06 && id!=0x55 && id!=0x18 && id!=0x1e && id!=0x50 && id!=0x6b) return 0;
            if (last && armTicksToNs(now-last)<25000000ULL) return 0;
            last=now;
        }
        capture_service("sys_enter",id,handler,0,0);
        return 1;
    }
    if (id!=0x31 && id!=0x34 && launch_calls<EC_LAUNCH_CALLS && ec_launch_interval(now)) {
        ++launch_calls;
        launch_note("EC launch syscall", id);
        capture_service("sys_enter",id,handler,0,0);
        return 1;
    }
    /* Clock calls tend to win the launch thread's sampling interval. Pair
     * the first file calls after the worker starts, without reading paths. */
    if ((id==0x55 || id==0x33 || id==0x06) && startup_files<16 &&
        atomic_load_explicit(&ec_started,memory_order_relaxed) && threadGetCurHandle()==startup_handle &&
        !atomic_load_explicit(&display_count,memory_order_relaxed)) {
        ++startup_files;
        capture_service("sys_enter",id,handler,0,0);
        return 1;
    }
    if (ec_calls && !atomic_load_explicit(&display_count,memory_order_relaxed) &&
        id != 0x31 && id != 0x34) {
        --ec_calls;
#ifdef __SWITCH2__
        if (ec_translated && ec_calls >= 4)
            nx_native_worker(ec_tid, "EC syscall after translation", id);
#endif
        capture_service("sys_enter",id,handler,0,0);
        return 1;
    }
    /* A whole worker handoff can fit between two clock samples. Record
     * paired thread creation, suspension and context calls before display. */
    if ((id==0x4e || id==0x8b || id==0xfb || id==0x52 || id==0x9d || id==0xe4) &&
        !atomic_load_explicit(&display_count,memory_order_relaxed)) {
        static atomic_uint thread_events;
        if (atomic_fetch_add_explicit(&thread_events,1,memory_order_relaxed)<192) {
            capture_service("sys_enter",id,handler,0,0);
            return 1;
        }
    }
    /* Leave the sampling slot available for a loader call on the same thread.
     * The clock and alert waits otherwise dominate the splash-screen gap. */
    if ((id==0x31 || id==0x105 || id==0x67) && loading_after_present(now)) return 0;
    /* Once rendering starts, timing polls should not starve other services. */
    if (id==0x31 && alias_startup(now) && atomic_load_explicit(&display_count,memory_order_relaxed)) {
        static __thread uint64_t last_clock;
        if (last_clock && now>=last_clock && armTicksToNs(now-last_clock)<250000000ULL) return 0;
        last_clock=now;
        capture_service("sys_enter",id,handler,0,0);
        return 1;
    }
    /* Capture paired map/protect calls during early aliased image loading.
     * NtQuerySection is also invoked inside the WoW64 map notification. */
    if (elapsed < 3000000000ULL && atomic_load_explicit(&alias_size,memory_order_relaxed) &&
        (id == 0x28 || id == 0xb0 || id == 0x50 || id == 0x51)) {
        static atomic_uint events;
        if (atomic_fetch_add_explicit(&events,1,memory_order_relaxed) < 192) {
            capture_service("sys_enter",id,handler,0,0);
            return 1;
        }
    }
    uint64_t interval = alias_startup(now) ? 10000000ULL : elapsed < 3000000000ULL ? 25000000ULL : 100000000ULL;
    if (last && armTicksToNs(now-last)<interval) return 0;
    last=now;
    capture_service("sys_enter",id,handler,0,0);
    return 1;
}

void nx_crash_sys_leave(unsigned int id, uintptr_t handler, unsigned int result)
{
    if (launch_calls && launch_results < launch_calls && ec_launch_interval(armGetSystemTick())) {
        ++launch_results;
        launch_note("EC launch returned id/status", ((uint64_t)id << 32) | result);
    }
    capture_service("sys_leave",id,handler,result,0);
    /* The shared stack trace rotates on the next launch. Retain the result
     * of the first waits in the worker's own session report as well. */
    if (id==0x04 && ec_waits && !atomic_load_explicit(&display_count,memory_order_relaxed)) {
        --ec_waits;
#ifdef __SWITCH2__
        nx_native_worker(ec_tid,"EC single wait returned",result);
#endif
    }
    if (id==0x06 && !result) {
        /* First sampled successful NtReadFile per thread after the GC log.
         * No file names, buffer contents or extra calls into Wine. */
        static __thread uint64_t recorded;
        uint64_t tick=atomic_load_explicit(&gc_tick,memory_order_relaxed);
        if (tick && tick!=recorded) {
            uint64_t now=armGetSystemTick();
            recorded=tick;
            if (now>=tick && armTicksToNs(now-tick)<1000000000ULL)
                capture("gc_read",0,(unsigned)(armTicksToNs(now-tick)/1000),0,0,0,0,0,0);
        }
    }
}

/* A new PE32 worker may build hundreds of text and window blocks before
 * the main thread resumes. Bound the faster sampling to its first second. */
static __thread uint64_t worker_start;
void nx_crash_guest_worker_start(void)
{
    worker_start = armGetSystemTick();
}

void nx_crash_fex_compile(uint64_t rip, uint64_t block, uint32_t esp)
{
    if (!atomic_load_explicit(&enabled, memory_order_relaxed)) return;
    guest_pc = rip;
    guest_rsp = esp;
    target = block;
    /* Wine's loader can consume the whole first group of calls before FEX
     * publishes the entry block. Keep a separate, bounded view of the next
     * translations and calls. A cache hit need not publish a block at all. */
    if (ec_entry && (!ec_translated || ec_blocks) &&
        !atomic_load_explicit(&display_count,memory_order_relaxed)) {
        if (!ec_translated && rip == ec_entry) {
            ec_translated = 1;
            ec_calls = 8;
            ec_blocks = 12;
            ec_allocs = 8;
            ec_continues = 2;
            ec_waits = 4;
            atomic_store_explicit(&ec_started,true,memory_order_relaxed);
            if (!__atomic_load_n(&nx_fex_sampling,__ATOMIC_ACQUIRE) &&
                !atomic_exchange(&ec_entry_rearmed,true)) nx_crash_fex_start();
#ifdef __SWITCH2__
            nx_native_worker(ec_tid, "EC entry translated", rip);
#endif
        } else if (ec_blocks) {
            --ec_blocks;
#ifdef __SWITCH2__
            if (ec_blocks >= 8) nx_native_worker(ec_tid, "EC next translation", rip);
#endif
            HERE("fex_compile",ec_tid,0,0);
            last_sample = armGetSystemTick();
            return;
        }
    }
    /* Wine registers the main image before loading ntdll. Persist the first
     * translation in that range even if it falls between periodic samples. */
    static atomic_bool seen_main;
    uint64_t extent = atomic_load_explicit(&alias_size,memory_order_acquire);
    uint64_t guest = atomic_load_explicit(&alias_base,memory_order_relaxed);
    if (!atomic_load_explicit(&seen_main,memory_order_relaxed) &&
        atomic_load_explicit(&images[0].ready,memory_order_acquire) &&
        (rip-images[0].address < images[0].size || rip-guest < extent) &&
        !atomic_exchange_explicit(&seen_main,true,memory_order_relaxed)) {
#if defined(__SWITCH2__) && defined(WINE_NX_FEX)
        if (extent && rip - guest < extent) {
            /* The loader trace budget usually expires during DLL imports. */
            extern __thread unsigned int wine_nx_loader_blocks;
            extern __thread unsigned int wine_nx_loader_calls;
            wine_nx_loader_blocks = 48;
            wine_nx_loader_calls = 24;
        }
#endif
        HERE("fex_main",0,0,1);
        return;
    }
    uint64_t now = armGetSystemTick();
    if (launch_blocks < EC_LAUNCH_BLOCKS && ec_launch_interval(now) &&
        (!last_sample || now < last_sample || armTicksToNs(now - last_sample) >= 500000ULL)) {
        ++launch_blocks;
        launch_note("EC launch translation", rip);
        /* Do not walk guest stacks or mistake code publication for a fault. */
        capture("fex_compile",0,0,0,0,0,0,0,0);
        last_sample=now;
        return;
    }
    uint64_t interval = sample_interval(now);
    static __thread uint64_t last_gc_compile;
    if (after_collection(now,&last_gc_compile)) {
        /* Translation publication is distinct from executing this guest PC. */
        capture("gc_compile",managed_worker_tid,0,0,0,0,0,0,0);
        last_sample=now;
        return;
    }
    if (managed_worker_tick && now>=managed_worker_tick && armTicksToNs(now-managed_worker_tick)<1000000000ULL)
        interval = 5000000ULL;
    if (worker_start && alias_startup(now) && armTicksToNs(now - worker_start) < 1000000000ULL)
        interval = 1000000ULL;
    if (last_sample && armTicksToNs(now - last_sample) < interval) return;
    last_sample = now;
    HERE("fex_compile",ec_tid ? ec_tid : managed_worker_tid,0,0);
}

void nx_crash_sample(uint64_t rip)
{
    guest_pc = rip;
    uint64_t now = armGetSystemTick();
    if (last_sample && armTicksToNs(now - last_sample) < sample_interval(now)) return;
    last_sample = now;
    HERE("sample",0,0,0);
}

void nx_crash_progress(unsigned int tid, uint64_t entry, uint64_t rip, uint64_t rsp, uint64_t executed, int timeout)
{
    if (!atomic_load_explicit(&enabled, memory_order_relaxed)) return;
    instructions += executed;
    guest_rsp = rsp;
    guest_pc = timeout ? rip : entry;
    if (!timeout) { calls++; target = rip; }
    uint64_t now = armGetSystemTick();
#ifdef __SWITCH2__
    if (!nx_game_owner) nx_worker_progress(tid,armTicksToNs(now),guest_pc,timeout ? 0 : rip);
#endif
    if (last_progress && armTicksToNs(now - last_progress) < sample_interval(now)) return;
    last_progress = now;
    HERE("progress",tid,timeout,0);
}

void nx_crash_worker(unsigned int tid, int status)
{
    uint64_t expected = 0;
    if (atomic_load_explicit(&display_count,memory_order_relaxed) &&
        atomic_compare_exchange_strong(&worker_exit_tick,&expected,armGetSystemTick())) {
        if (atomic_load_explicit(&managed_startup,memory_order_relaxed))
            __atomic_store_n(&nx_fex_sampling,1,__ATOMIC_RELEASE);
        nx_crash_focus();
    }
    HERE("worker",tid,status,2);
}

void nx_crash_exception(uint64_t pc, uint64_t lr, uint64_t fp, uint64_t sp, uint64_t far, unsigned int esr)
{
    /* Give the independent sender one bounded chance to persist the
     * first fault. Later handled faults stay asynchronous. */
    int wait = atomic_exchange_explicit(&first_fault, false, memory_order_relaxed);
    if (wait) capture("fault_regs",0,esr,pc,lr,0,sp,far,REGISTERS_ONLY);
    capture("fault",0,esr,pc,lr,fp,sp,far,2);
}

static void applet_event(AppletHookType type, void *unused)
{
    (void)unused;
    if (type == AppletHookType_OnExitRequest) HERE("hos_exit",0,0,1);
#ifdef __SWITCH2__
    /* Queue only notifications delivered by the applet pump. The native
     * writer persists them without any SD calls from this callback. */
    if (type == AppletHookType_OnResume) nx_native_worker(0,"HOS resume",0);
    if (type == AppletHookType_OnFocusState) nx_native_worker(0,"HOS focus",appletGetFocusState());
    if (type == AppletHookType_OnOperationMode) nx_native_worker(0,"HOS mode",appletGetOperationMode());
#endif
}

void nx_crash_start(void)
{
    MemoryInfo info;
    u32 page;
    if (R_SUCCEEDED(svcQueryMemory(&info, &page, (uintptr_t)nx_crash_start))) base = info.addr;
    start = armGetSystemTick();
    appletHook(&cookie, applet_event, NULL);
    atomic_store(&movie_tick,0);
    atomic_store(&vulkan_start_tick,0);
    atomic_store(&first_present_tick,0);
    atomic_store(&last_present_tick,0);
    atomic_store(&slow_frame_tick,0);
    atomic_store(&display_count,0);
    atomic_store(&managed_startup,false);
    atomic_store(&gc_events,0);
    atomic_store(&gc_tick,0);
    atomic_store(&display_tick,0);
    atomic_store(&worker_exit_tick,0);
    atomic_store(&ec_rearmed,false);
    atomic_store(&ec_entry_rearmed,false);
    atomic_store(&ec_started,false);
    atomic_store(&ec_first_wait,0);
    ec_queued=launch_calls=launch_blocks=0;
    launch_files=launch_reads=launch_results=0;
    ec_waits=ec_continues=startup_files=0;
    atomic_store(&ec_workers,0);
    startup_handle=threadGetCurHandle();
    last_startup_alloc=ec_allocs=0;
    ec_tid=ec_calls=ec_blocks=ec_entry=ec_translated=0;
    atomic_store(&vm_probes,0);
    pending_conflict=0;
    last_vm_report = 0;
    for (unsigned i=0; i<sizeof(vm_errors)/sizeof(*vm_errors); ++i) {
        atomic_store(&vm_errors[i].count,0);
        vm_errors[i].sent = 0;
    }
    atomic_store(&first_fault, true);
    atomic_store(&enabled, true);
    HERE("start",0,0,0);
}

void nx_crash_stop(void)
{
    if (atomic_exchange(&enabled, false)) appletUnhook(&cookie);
}

/* Per-operation counters stay available even when a shader batch exceeds the
 * stack ring. Only the heartbeat thread formats and writes the summaries. */
#include "gpu_trace.h"
#define NX_GPU_NAME(op) #op,
static const char *const gpu_names[] = { NX_GPU_OPS(NX_GPU_NAME) };
#undef NX_GPU_NAME
struct gpu_stat {
    atomic_uint entered, returned, completed, failures, handle;
    atomic_int result, error;
    atomic_ullong detail, longest, latest;
    unsigned int sent_entered, sent_returned, sent_completed, sent_failures;
};
static struct gpu_stat gpu[NX_GPU_COUNT];
static atomic_bool gpu_pending;
extern unsigned long long wine_nx_vk_live_bytes(void);

/* A successful QueueSubmit2 only enqueues work. Track the values that the
 * application's own timeline waits subsequently confirm, without inserting
 * waits or polling the driver. Vulkan orders create/destroy against use.
 * The recorder can race both, so a new lifetime gets a fresh serial. */
enum { TIMELINE_SLOTS = 16 };
struct gpu_timeline {
    atomic_ullong handle, submitted, waited;
    atomic_uint serial, family;
    unsigned sent_serial;
    uint64_t sent_submit, sent_wait;
};
static struct gpu_timeline timelines[TIMELINE_SLOTS];

static struct gpu_timeline *find_timeline(unsigned long long handle)
{
    if (!handle) return NULL;
    for (unsigned i=0; i<TIMELINE_SLOTS; ++i)
        if (atomic_load_explicit(&timelines[i].handle,memory_order_relaxed)==handle)
            return &timelines[i];
    return NULL;
}

void nx_gpu_timeline_create(unsigned long long handle)
{
    static atomic_uint serial;
    if (!handle || !atomic_load(&enabled)) return;
    for (unsigned i=0; i<TIMELINE_SLOTS; ++i) {
        unsigned long long empty=0;
        if (!atomic_compare_exchange_strong(&timelines[i].handle,&empty,handle)) continue;
        atomic_store(&timelines[i].serial,atomic_fetch_add(&serial,1)+1);
        return;
    }
}

void nx_gpu_timeline_destroy(unsigned long long handle)
{
    struct gpu_timeline *t=find_timeline(handle);
    if (!t) return;
    atomic_store(&t->serial,0);
    atomic_store(&t->submitted,0);
    atomic_store(&t->waited,0);
    atomic_store(&t->handle,0);
}

static void timeline_advance(atomic_ullong *counter, unsigned long long value)
{
    unsigned long long old=atomic_load(counter);
    while (old<value && !atomic_compare_exchange_weak(counter,&old,value)) {}
}

void nx_gpu_timeline_submit(unsigned long long handle, unsigned long long value, unsigned family)
{
    struct gpu_timeline *t=find_timeline(handle);
    if (!t) return;
    atomic_store(&t->family,family);
    timeline_advance(&t->submitted,value);
}

void nx_gpu_timeline_wait(unsigned long long handle, unsigned long long value)
{
    struct gpu_timeline *t=find_timeline(handle);
    if (t) timeline_advance(&t->waited,value);
}

#if defined(__SWITCH2__) && defined(WINE_NX_VULKAN)
#include <ouncevk/profile.h>
/* Sample inside the present call while the device is live. The sender
 * copies a complete snapshot before formatting, never holding up presentation. */
struct nx_driver_stats {
    uint64_t execs, bytes, flushes, signals, syncs, joins, allocs, maps, unmaps;
    unsigned peak, frame;
};
static struct nx_driver_stats driver_stats;
static atomic_flag driver_busy = ATOMIC_FLAG_INIT;
static void sample_driver(unsigned frame)
{
    struct ouncevk_profile p;
    if (!ouncevk_profile_read(&p,false)) return;
    if (atomic_flag_test_and_set_explicit(&driver_busy,memory_order_acquire)) return;
    driver_stats=(struct nx_driver_stats){
        p.execs,p.exec_bytes,p.flushes,p.signals,p.syncs,p.timers[OUNCEVK_PROFILE_JOIN].count,
        p.timers[OUNCEVK_PROFILE_ALLOCATE].count,p.timers[OUNCEVK_PROFILE_SERVICE_MAP].count,
        p.timers[OUNCEVK_PROFILE_SERVICE_UNMAP].count,p.peak_inflight_submissions,frame
    };
    atomic_flag_clear_explicit(&driver_busy,memory_order_release);
}
static int driver_line(char *line,size_t capacity)
{
    static unsigned sent;
    if (atomic_flag_test_and_set_explicit(&driver_busy,memory_order_acquire)) return 0;
    struct nx_driver_stats d=driver_stats;
    atomic_flag_clear_explicit(&driver_busy,memory_order_release);
    if (!d.frame || d.frame==sent) return 0;
    sent=d.frame;
    int n=snprintf(line,capacity,"[GPU] op=vkDriverStats ms=%llu frame=%u execs=%llu bytes=%llu flushes=%llu signals=%llu syncs=%llu joins=%llu peak=%u allocs=%llu maps=%llu unmaps=%llu",
        (unsigned long long)(armTicksToNs(armGetSystemTick()-start)/1000000), d.frame,
        (unsigned long long)d.execs,(unsigned long long)d.bytes,(unsigned long long)d.flushes,
        (unsigned long long)d.signals,(unsigned long long)d.syncs,(unsigned long long)d.joins,d.peak,
        (unsigned long long)d.allocs,(unsigned long long)d.maps,(unsigned long long)d.unmaps);
    return n>0 && (size_t)n<capacity;
}
#endif

unsigned long long nx_gpu_begin(enum nx_gpu_op op, unsigned long long detail)
{
    if (!atomic_load_explicit(&enabled, memory_order_relaxed)) return 0;
    struct gpu_stat *g = &gpu[op];
    uint64_t now = armGetSystemTick();
    atomic_store(&g->detail,detail);
    atomic_store(&g->handle,threadGetCurHandle());
    atomic_store(&g->latest,now);
    if (!atomic_fetch_add(&g->entered,1)) atomic_store(&gpu_pending,true);
    return now;
}

void nx_gpu_end(enum nx_gpu_op op, unsigned long long tick, int result)
{
    struct gpu_stat *g = &gpu[op];
    unsigned long long elapsed = armTicksToNs(armGetSystemTick()-tick)/1000;
    unsigned long long old = atomic_load(&g->longest);
    while (old < elapsed && !atomic_compare_exchange_weak(&g->longest,&old,elapsed)) {}
    if (op == NX_GPU_vkQueuePresentKHR && result >= 0) {
        unsigned n=atomic_fetch_add_explicit(&display_count,1,memory_order_relaxed)+1;
        note_present_interval(n,armGetSystemTick());
        /* Mono keeps loading assets and compiling methods after the first present. */
        int managed = atomic_load_explicit(&managed_startup,memory_order_relaxed);
        static __thread uint64_t last_gc_present;
        if (managed && after_collection(tick,&last_gc_present))
            capture("gc_present",0,n,0,0,0,0,0,0);
        if (n==1 && !managed)
            atomic_store_explicit(&first_present_tick,armGetSystemTick(),memory_order_relaxed);
        if (n==1 && managed) {
            /* The initial JIT window may have ended long before the loader
             * worker starts. Reopen once, independently of code cache size. */
            nx_crash_fex_start();
            atomic_store(&fex_window,20000000000ULL);
        }
        if ((n<=1200 && managed) || (n>=1650 && n<=2150))
            atomic_store_explicit(&display_tick,armGetSystemTick(),memory_order_relaxed);
        if (n==1650) atomic_store(&gpu_pending,true);
#if defined(__SWITCH2__) && defined(WINE_NX_VULKAN)
        if (n==1 || !(n%16) || (n>=1650 && n<=2150)) sample_driver(n);
#endif
    }
    atomic_store(&g->result,result);
    if (result < 0) {
        atomic_store(&g->error,result);
        if (!atomic_fetch_add(&g->failures,1)) {
            HERE(gpu_names[op],0,result,2);
            atomic_store(&gpu_pending,true);
        }
    }
    atomic_fetch_add(&g->returned,1);
}

/* Called after output conversion, cleanup and Switch mapping cache sync. */
void nx_gpu_complete(enum nx_gpu_op op)
{
    atomic_fetch_add_explicit(&gpu[op].completed,1,memory_order_relaxed);
}

static void write_record(const char *line, void (*send_line)(const char *), int flush)
{
    if (send_line) send_line(line);
    if (!opened) { opened = 1; output = fopen("sdmc:/switch/wine/logs/crash-stacks.log","w"); }
    if (output) {
        fprintf(output,"%s\n",line);
        if (flush) fflush(output);
    }
}

static int drain_vm_errors(uint64_t now)
{
    int dirty = 0;
    if (last_vm_report && armTicksToNs(now-last_vm_report)<1000000000ULL && atomic_load(&enabled)) return 0;
    for (unsigned i=0; i<sizeof(vm_errors)/sizeof(*vm_errors); ++i) {
        unsigned count = atomic_load_explicit(&vm_errors[i].count,memory_order_acquire);
        if (count == vm_errors[i].sent) continue;
        uint64_t v = atomic_load_explicit(&vm_errors[i].latest,memory_order_relaxed);
        char line[160];
        snprintf(line,sizeof(line),"[VM-ERROR] ms=%llu id=%x status=%08x tid_low20=%x failures=%u",
                 (unsigned long long)(armTicksToNs(now-start)/1000000), (unsigned)(v>>32)&0xfff,
                 (unsigned)v,(unsigned)(v>>44),count);
        write_record(line,NULL,0);
        vm_errors[i].sent = count;
        dirty = 1;
    }
    if (dirty) last_vm_report = now;
    return dirty;
}

static int drain_recent(void (*send_line)(const char *))
{
    unsigned n = atomic_load_explicit(&recent_count,memory_order_relaxed);
    uint64_t now = armGetSystemTick();
    int dirty = 0;
    for (unsigned i=0; i<n && i<RECENT_THREADS; ++i) for (unsigned j=0; j<2; ++j) {
        struct recent_call *call = &recent[i][j];
        if (atomic_load_explicit(&recent_lines,memory_order_relaxed)>=RECENT_LINES) return dirty;
        if (call->written && armTicksToNs(now-call->written)<50000000ULL) continue;
        if (atomic_exchange_explicit(&call->busy,true,memory_order_acquire)) continue;
        uint64_t tick = call->tick;
        unsigned handle = call->handle, id = call->id;
        uintptr_t fn = call->handler;
        const char *module = call->module;
        call->tick = 0;
        atomic_store_explicit(&call->busy,false,memory_order_release);
        if (!tick || tick<start) continue;
        call->written = now;
        char line[160];
        snprintf(line,sizeof(line),"[LAST-CALL] ms=%llu handle=%x module=%s id=%x base=%llx handler=%llx",
                 (unsigned long long)(armTicksToNs(tick-start)/1000000),handle,
                 module ? module : "syscall",id,(unsigned long long)base,(unsigned long long)fn);
        write_record(line,send_line,0);
        atomic_fetch_add_explicit(&recent_lines,1,memory_order_relaxed);
        dirty = 1;
    }
    return dirty;
}

static int drain_gpu(void (*send_line)(const char *))
{
    int dirty = 0;
    atomic_store(&gpu_pending,false);
    for (unsigned i=0; i<TIMELINE_SLOTS; ++i) {
        struct gpu_timeline *t=&timelines[i];
        unsigned serial=atomic_load(&t->serial);
        if (!serial) continue;
        unsigned long long submitted=atomic_load(&t->submitted), waited=atomic_load(&t->waited);
        unsigned family=atomic_load(&t->family);
        if (!submitted || serial!=atomic_load(&t->serial)) continue;
        if (serial==t->sent_serial && submitted==t->sent_submit && waited==t->sent_wait) continue;
        char line[192];
        snprintf(line,sizeof(line),"[GPU] op=vkTimeline ms=%llu id=%u family=%u submitted=%llu waited=%llu",
                 (unsigned long long)(armTicksToNs(armGetSystemTick()-start)/1000000),serial,family,submitted,waited);
        write_record(line,send_line,0);
        t->sent_serial=serial;
        t->sent_submit=submitted;
        t->sent_wait=waited;
        dirty=1;
    }
#if defined(__SWITCH2__) && defined(WINE_NX_VULKAN)
    char profile_line[384];
    if (driver_line(profile_line,sizeof(profile_line))) {
        write_record(profile_line,send_line,0);
        dirty=1;
    }
#endif
    for (unsigned int i=0; i<NX_GPU_COUNT; i++) {
        struct gpu_stat *g = &gpu[i];
        unsigned int done = atomic_load(&g->returned), entered = atomic_load(&g->entered);
        unsigned int completed = atomic_load(&g->completed);
        unsigned int failures = atomic_load(&g->failures);
        if (g->sent_failures == failures && g->sent_entered == entered && g->sent_returned == done &&
            g->sent_completed == completed && completed == entered && done == entered) continue;
        char line[384];
        uint64_t latest = atomic_load(&g->latest), now = armGetSystemTick();
        snprintf(line,sizeof(line),
                 "[GPU] op=%s ms=%llu handle=%x entered=%u returned=%u failures=%u result=%d error=%d detail=%llu max_us=%llu last_start_ms=%llu live_bytes=%llu completed=%u",
                 gpu_names[i],(unsigned long long)(armTicksToNs(now-start)/1000000),atomic_load(&g->handle),
                 entered,done,failures,atomic_load(&g->result),atomic_load(&g->error),
                 atomic_load(&g->detail),atomic_load(&g->longest),
                 (unsigned long long)(armTicksToNs(latest-start)/1000000),wine_nx_vk_live_bytes(),completed);
        /* During streaming, a submit can be in flight at every poll. Batch
         * ordinary samples and still flush immediately on a new failure. */
        write_record(line,send_line,failures != g->sent_failures);
        g->sent_failures = failures;
        g->sent_entered = entered;
        g->sent_returned = done;
        g->sent_completed = completed;
        dirty = 1;
    }
    return dirty;
}

int nx_crash_pending(void)
{
    if (atomic_load(&gpu_pending)) return 1;
    uint64_t now = armGetSystemTick(), begin = atomic_load(&fex_start);
    if (focused(now) || (begin && now >= begin && armTicksToNs(now-begin)<atomic_load(&fex_window) &&
                         armTicksToNs(now-last_drain)>=(alias_startup(now) ? 10000000ULL : 100000000ULL)))
        for (int i=0;i<NORMAL;i++) if (atomic_load(&ring[i].state)==READY) return 1;
    for (int i = NORMAL; i < SLOTS; i++) if (atomic_load(&ring[i].state) == READY) return 1;
    return 0;
}

/* Single consumer. Batch periodic SD writes and flush critical records immediately. */
void nx_crash_drain(void (*send_line)(const char *))
{
    char line[768];
    /* Send urgent faults before any GPU logging can block on SD I/O. */
    int dirty = 0;
    for (int i = SLOTS - 1; i >= 0; --i) {
        if (i == NORMAL-1) dirty |= drain_gpu(send_line);
        struct record *r = &ring[i];
        if (atomic_load_explicit(&r->state, memory_order_acquire) != READY) continue;
        if (r->event == worker_event || r->event == alloc_event || r->event == startup_alloc_event || r->event == read_event ||
            r->event == conflict_event || r->event == following_event) {
            if (r->event == startup_alloc_event)
                snprintf(line,sizeof(line),
                    "[STACK] event=startup_alloc seq=%u ms=%llu handle=%x tid=%u code=%x base=%llx pc=0 requested=%llx mapped=%llx size=%llx type=%x prot=%x firstperm=%x lastperm=%x frames=",
                    r->sequence,(unsigned long long)(armTicksToNs(r->tick-start)/1000000),
                    r->handle,r->tid,r->code,(unsigned long long)base,(unsigned long long)r->vm.address,
                    (unsigned long long)r->vm.mapped,(unsigned long long)r->vm.size,r->vm.type,r->vm.prot,
                    r->vm.firstperm,r->vm.lastperm);
            else if (r->event == conflict_event || r->event == following_event)
                snprintf(line,sizeof(line),
                    "[STACK] event=%s seq=%u ms=%llu handle=%x code=%x base=%llx pc=0 requested=%llx mapped=%llx size=%llx type=%x prot=%x frames=",
                    r->event,r->sequence,(unsigned long long)(armTicksToNs(r->tick-start)/1000000),
                    r->handle,r->code,(unsigned long long)base,(unsigned long long)r->vm.address,
                    (unsigned long long)r->vm.mapped,(unsigned long long)r->vm.size,r->vm.type,r->vm.prot);
            else if (r->event == worker_event)
                snprintf(line,sizeof(line),
                    "[STACK] event=worker_start seq=%u ms=%llu handle=%x tid=%u code=%x base=%llx pc=0 stackptr=%llx low=%llx high=%llx guestlow=%x guesthigh=%x frames=",
                    r->sequence,(unsigned long long)(armTicksToNs(r->tick-start)/1000000),
                    r->handle,r->tid,r->code,(unsigned long long)base,(unsigned long long)r->sp,
                    (unsigned long long)r->stack.low,(unsigned long long)r->stack.high,r->stack.guestlow,r->stack.guesthigh);
            else if (r->event == alloc_event)
                snprintf(line,sizeof(line),
                    "[STACK] event=worker_alloc seq=%u ms=%llu handle=%x code=%x base=%llx pc=0 requested=%llx mapped=%llx size=%llx type=%x prot=%x firstperm=%x lastperm=%x stackptr=%llx savedeip=%x savedesp=%x frames=",
                    r->sequence,(unsigned long long)(armTicksToNs(r->tick-start)/1000000),
                    r->handle,r->code,(unsigned long long)base,(unsigned long long)r->vm.address,
                    (unsigned long long)r->vm.mapped,(unsigned long long)r->vm.size,r->vm.type,r->vm.prot,
                    r->vm.firstperm,r->vm.lastperm,(unsigned long long)r->sp,r->vm.eip,r->vm.esp);
            else snprintf(line,sizeof(line),
                "[STACK] event=gc_io seq=%u ms=%llu handle=%x code=%x base=%llx pc=0 file=%llx buffer=%llx requested=%u returned=%u us=%u frames=",
                r->sequence,(unsigned long long)(armTicksToNs(r->tick-start)/1000000),
                r->handle,r->code,(unsigned long long)base,(unsigned long long)r->file,
                (unsigned long long)r->buffer,r->requested,r->returned,r->elapsed_us);
            write_record(line,send_line,0);
            dirty=1;
            atomic_store_explicit(&r->state,EMPTY,memory_order_release);
            continue;
        }
        int n = snprintf(line, sizeof(line),
            "[STACK] event=%s seq=%u ms=%llu handle=%x tid=%u code=%x base=%llx pc=%llx sp=%llx far=%llx rip=%llx lost=%u ins=%llu calls=%llu rsp=%llx target=%llx frames=",
            r->event,r->sequence,(unsigned long long)(armTicksToNs(r->tick-start)/1000000),
            r->handle,r->tid,r->code,(unsigned long long)base,(unsigned long long)r->pc,
            (unsigned long long)r->sp,(unsigned long long)r->far,(unsigned long long)r->rip,atomic_load(&dropped),
            (unsigned long long)r->instructions,(unsigned long long)r->calls,
            (unsigned long long)r->rsp,(unsigned long long)r->target);
        for (unsigned int j = 0; j < r->count && n > 0 && (size_t)n < sizeof(line); ++j)
            n += snprintf(line+n,sizeof(line)-n,"%s%llx",j ? "," : "",(unsigned long long)r->frames[j]);
        write_record(line,send_line,i >= NORMAL || (r->pc && r->event != execution_event));
        dirty = 1;
        atomic_store_explicit(&r->state, EMPTY, memory_order_release);
    }
    while (next_image < sizeof(images)/sizeof(images[0]) &&
           atomic_load_explicit(&images[next_image].ready, memory_order_acquire)) {
        unsigned int i = next_image++;
        const char *name = images[i].name, *leaf = name;
        for (; *name; ++name) if (*name == '/' || *name == '\\') leaf = name + 1;
        snprintf(line,sizeof(line),"[IMAGE] ms=%llu base=%llx size=%llx file=%s",
                 (unsigned long long)(armTicksToNs(images[i].tick-start)/1000000),
                 (unsigned long long)images[i].address,(unsigned long long)images[i].size,leaf);
        write_record(line,NULL,0);
        dirty = 1;
    }
    uint64_t now = armGetSystemTick();
    dirty |= drain_vm_errors(now);
    dirty |= drain_recent(send_line);
    last_drain = now;
    int loading = loading_after_present(now) || (atomic_load(&managed_startup) && display_recent(now));
    uint64_t flush_interval = loading || after_slow_frame(now) ? 100000000ULL : 1000000000ULL;
    if (output && dirty && (!last_flush || armTicksToNs(now-start) < 15000000000ULL || armTicksToNs(now-last_flush) >= flush_interval)) {
        fflush(output);
        last_flush = now;
    }
    if (output && !atomic_load(&enabled)) { fclose(output); output = NULL; }
}

#include "native_report.h"
#define TERMINAL(fn,args,call,reason) \
    extern void NX_NORETURN __real_##fn args; \
    void NX_NORETURN __wrap_##fn args { \
        nx_native_terminal(#fn,reason,(uintptr_t)__builtin_return_address(0)); \
        HERE(#fn,0,reason,1); __real_##fn call; \
    }
/* A native panic may have no frame chain past abort_internal. Tag
 * synchronous compiler calls on the faulting thread only. */
extern __thread unsigned int wine_nx_vk_compiling;
TERMINAL(abort,(void),(),wine_nx_vk_compiling)
TERMINAL(exit,(int status),(status),status)
TERMINAL(_exit,(int status),(status),status)
TERMINAL(_Exit,(int status),(status),status)
TERMINAL(svcExitProcess,(void),(),0)
TERMINAL(diagAbortWithResult,(Result result),(result),result)
TERMINAL(__assert_func,(const char *file,int line,const char *func,const char *expr),(file,line,func,expr),line)
extern Result __real_svcBreak(u32,uintptr_t,uintptr_t);
Result __wrap_svcBreak(u32 reason,uintptr_t address,uintptr_t size)
{
    nx_native_terminal("svcBreak",reason,(uintptr_t)__builtin_return_address(0));
    HERE("svcBreak",0,reason,1);
    return __real_svcBreak(reason,address,size);
}
