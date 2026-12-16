/* Switch 2 startup recorder. Producers never acquire a libc lock or perform I/O.
 * Reserve separate slots for terminal events even under heavy sampling. */
#include <switch.h>
#include <stdatomic.h>
#include <stdio.h>
#include <stdint.h>
#include "../thread_profile.h"
#include "crash_recorder.h"
#ifdef __SWITCH2__
#include "../wait_trace.h"
#include "../game_trace.h"
#endif

enum { DEPTH = 16, NORMAL = 64, SLOTS = NORMAL + 8 };
enum { EMPTY, WRITING, READY };
struct record {
    atomic_uint state;
    const char *event;
    uint64_t tick, pc, sp, far, rip, instructions, calls, rsp, target, frames[DEPTH];
    unsigned int handle, tid, code, count, sequence;
};
static struct record ring[SLOTS];
static atomic_uint sequence, dropped;
static atomic_bool enabled, first_fault;
static uint64_t base, start;
static __thread uint64_t last_sample, guest_pc;
static __thread uint64_t instructions, calls, guest_rsp, target, last_progress;
static AppletHookCookie cookie;
static FILE *output;
static int opened;
static uint64_t last_flush;

/* Wine holds its VM lock here. Publish only immutable session data and
 * let the recorder thread handle formatting and SD writes. */
static struct {
    const char *name;
    uint64_t address, size, tick;
    atomic_bool ready;
} images[320];
static atomic_uint image_count;
static unsigned int next_image;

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

static uint64_t sample_interval(uint64_t now)
{
    if (focused(now)) return 5000000ULL;
    uint64_t elapsed = armTicksToNs(now-start);
    if (elapsed < 1000000000ULL) return 25000000ULL;
    /* ARM64EC can spend several seconds loading DLLs before the first guest block. */
    return elapsed < 10000000000ULL ? 100000000ULL : 2000000000ULL;
}

static uint64_t word(uint64_t p) { return *(const volatile uint64_t *)(uintptr_t)p; }

static void capture(const char *event, unsigned int tid, unsigned int code, uint64_t pc,
                    uint64_t lr, uint64_t fp, uint64_t sp, uint64_t far, int urgent)
{
    if (!atomic_load_explicit(&enabled, memory_order_acquire)) return;
    unsigned int n = atomic_fetch_add(&sequence, 1);
    unsigned int limit = urgent ? SLOTS - NORMAL : NORMAL;
    struct record *r = NULL;
    for (unsigned int i = 0; i < limit; i++) {
        unsigned int expected = EMPTY;
        struct record *slot = &ring[(urgent ? NORMAL : 0) + (n+i)%limit];
        if (atomic_compare_exchange_strong(&slot->state, &expected, WRITING)) { r = slot; break; }
    }
    if (!r) { atomic_fetch_add(&dropped, 1); return; }
    r->event = event;
    r->sequence = n;
    r->tick = armGetSystemTick();
    r->handle = threadGetCurHandle();
    r->tid = tid;
    r->code = code;
    r->rip = guest_pc;
    r->instructions = instructions;
    r->calls = calls;
    r->rsp = guest_rsp;
    r->target = target;
    r->pc = pc;
    r->sp = sp;
    r->far = far;
    MemoryInfo info;
    u32 page;
    uint64_t hi = 0;
    if (sp && R_SUCCEEDED(svcQueryMemory(&info, &page, sp)) && (info.perm & Perm_R) &&
        sp >= info.addr && sp - info.addr < info.size) hi = info.addr + info.size;
    r->count = nx_prof_callers(lr, fp, sp, hi, word, r->frames, DEPTH);
    atomic_store_explicit(&r->state, READY, memory_order_release);
    /* Allow the sender to run before a non-returning call. Never wait indefinitely. */
    if (urgent == 1)
        for (int i = 0; i < 30 && atomic_load(&r->state) == READY; i++) svcSleepThread(5000000);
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
    if (id == 1) nx_crash_focus();
    capture("vk_enter", 0, index, 0, fn, 0, 0, id, 0);
    return id;
}

void nx_crash_vk_leave(unsigned int serial, unsigned int status, uintptr_t fn)
{
    capture("vk_leave", 0, status, 0, fn, 0, 0, serial, 0);
}

void nx_crash_wine_continue(uintptr_t pc, uintptr_t sp, unsigned int flags)
{
    static atomic_uint samples;
    extern int wine_nx_fex_active;
    if (!wine_nx_fex_active || !atomic_load_explicit(&enabled, memory_order_relaxed)) return;
    if (atomic_fetch_add_explicit(&samples, 1, memory_order_relaxed) >= 32) return;
    capture("wine_continue", 0, flags, pc, 0, 0, sp, 0, 0);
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

void nx_crash_fex_compile(uint64_t rip, uint64_t block)
{
    if (!atomic_load_explicit(&enabled, memory_order_relaxed)) return;
    guest_pc = rip;
    target = block;
    uint64_t now = armGetSystemTick();
    if (last_sample && armTicksToNs(now - last_sample) < sample_interval(now)) return;
    last_sample = now;
    HERE("fex_compile",0,0,0);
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

void nx_crash_worker(unsigned int tid, int status) { HERE("worker",tid,status,2); }

void nx_crash_exception(uint64_t pc, uint64_t lr, uint64_t fp, uint64_t sp, uint64_t far, unsigned int esr)
{
    /* Give the independent sender one bounded chance to persist the
     * first fault. Later handled faults stay asynchronous. */
    int wait = atomic_exchange_explicit(&first_fault, false, memory_order_relaxed);
    capture("fault",0,esr,pc,lr,fp,sp,far,wait ? 1 : 2);
}

static void applet_event(AppletHookType type, void *unused)
{
    (void)unused;
    if (type == AppletHookType_OnExitRequest) HERE("hos_exit",0,0,1);
}

void nx_crash_start(void)
{
    MemoryInfo info;
    u32 page;
    if (R_SUCCEEDED(svcQueryMemory(&info, &page, (uintptr_t)nx_crash_start))) base = info.addr;
    start = armGetSystemTick();
    appletHook(&cookie, applet_event, NULL);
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
    atomic_uint entered, returned, failures, handle;
    atomic_int result, error;
    atomic_ullong detail, longest, latest;
    unsigned int sent_entered, sent_returned;
};
static struct gpu_stat gpu[NX_GPU_COUNT];
static atomic_bool gpu_pending;
extern unsigned long long wine_nx_vk_live_bytes(void);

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

static void write_record(const char *line, void (*send_line)(const char *), int flush)
{
    if (send_line) send_line(line);
    if (!opened) { opened = 1; output = fopen("sdmc:/switch/wine/logs/crash-stacks.log","w"); }
    if (output) {
        fprintf(output,"%s\n",line);
        if (flush) fflush(output);
    }
}

static int drain_gpu(void (*send_line)(const char *))
{
    int dirty = 0;
    atomic_store(&gpu_pending,false);
    for (unsigned int i=0; i<NX_GPU_COUNT; i++) {
        struct gpu_stat *g = &gpu[i];
        unsigned int done = atomic_load(&g->returned), entered = atomic_load(&g->entered);
        if (g->sent_entered == entered && g->sent_returned == done && done == entered) continue;
        char line[384];
        uint64_t latest = atomic_load(&g->latest), now = armGetSystemTick();
        snprintf(line,sizeof(line),
                 "[GPU] op=%s ms=%llu handle=%x entered=%u returned=%u failures=%u result=%d error=%d detail=%llu max_us=%llu last_start_ms=%llu live_bytes=%llu",
                 gpu_names[i],(unsigned long long)(armTicksToNs(now-start)/1000000),atomic_load(&g->handle),
                 entered,done,atomic_load(&g->failures),atomic_load(&g->result),atomic_load(&g->error),
                 atomic_load(&g->detail),atomic_load(&g->longest),
                 (unsigned long long)(armTicksToNs(latest-start)/1000000),wine_nx_vk_live_bytes());
        write_record(line,send_line,done != entered || atomic_load(&g->failures));
        g->sent_entered = entered;
        g->sent_returned = done;
        dirty = 1;
    }
    return dirty;
}

int nx_crash_pending(void)
{
    if (atomic_load(&gpu_pending)) return 1;
    if (focused(armGetSystemTick()))
        for (int i=0;i<NORMAL;i++) if (atomic_load(&ring[i].state)==READY) return 1;
    for (int i = NORMAL; i < SLOTS; i++) if (atomic_load(&ring[i].state) == READY) return 1;
    return 0;
}

/* Single consumer. Batch periodic SD writes and flush critical records immediately. */
void nx_crash_drain(void (*send_line)(const char *))
{
    char line[768];
    int dirty = drain_gpu(send_line);
    for (int i = SLOTS - 1; i >= 0; --i) {
        struct record *r = &ring[i];
        if (atomic_load_explicit(&r->state, memory_order_acquire) != READY) continue;
        int n = snprintf(line, sizeof(line),
            "[STACK] event=%s seq=%u ms=%llu handle=%x tid=%u code=%x base=%llx pc=%llx sp=%llx far=%llx rip=%llx lost=%u ins=%llu calls=%llu rsp=%llx target=%llx frames=",
            r->event,r->sequence,(unsigned long long)(armTicksToNs(r->tick-start)/1000000),
            r->handle,r->tid,r->code,(unsigned long long)base,(unsigned long long)r->pc,
            (unsigned long long)r->sp,(unsigned long long)r->far,(unsigned long long)r->rip,atomic_load(&dropped),
            (unsigned long long)r->instructions,(unsigned long long)r->calls,
            (unsigned long long)r->rsp,(unsigned long long)r->target);
        for (unsigned int j = 0; j < r->count && n > 0 && (size_t)n < sizeof(line); ++j)
            n += snprintf(line+n,sizeof(line)-n,"%s%llx",j ? "," : "",(unsigned long long)r->frames[j]);
        write_record(line,send_line,i >= NORMAL || r->pc);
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
    if (output && dirty && (!last_flush || armTicksToNs(now-start) < 10000000000ULL || armTicksToNs(now-last_flush) >= 1000000000ULL)) {
        fflush(output);
        last_flush = now;
    }
    if (output && !atomic_load(&enabled)) { fclose(output); output = NULL; }
}

#define TERMINAL(fn,args,call,reason) \
    extern void NX_NORETURN __real_##fn args; \
    void NX_NORETURN __wrap_##fn args { HERE(#fn,0,reason,1); __real_##fn call; }
TERMINAL(abort,(void),(),0)
TERMINAL(exit,(int status),(status),status)
TERMINAL(_exit,(int status),(status),status)
TERMINAL(_Exit,(int status),(status),status)
TERMINAL(svcExitProcess,(void),(),0)
TERMINAL(diagAbortWithResult,(Result result),(result),result)
TERMINAL(__assert_func,(const char *file,int line,const char *func,const char *expr),(file,line,func,expr),line)
extern Result __real_svcBreak(u32,uintptr_t,uintptr_t);
Result __wrap_svcBreak(u32 reason,uintptr_t address,uintptr_t size)
{
    HERE("svcBreak",0,reason,1);
    return __real_svcBreak(reason,address,size);
}
