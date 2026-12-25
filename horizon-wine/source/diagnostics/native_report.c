/* Capture on the exception stack without Wine, stdio, guest memory or a
 * stack walk. The writer owns a separate filesystem session and never
 * competes for the regular recorder's queue or waits on its heartbeat. */
#include <switch.h>
#include <stdatomic.h>
#include <stdio.h>
#include <string.h>
#include "native_report.h"

enum { AVAILABLE, WRITING, READY, FINISHED };
struct native_event {
    atomic_uint state;
    const char *name;
    uint64_t tick, pc, lr, fp, sp, far, regs[29];
    unsigned int code, desc;
};
static struct native_event first_fault, first_terminal;
static atomic_bool active, stopping;
static atomic_uint producers;
static Thread writer;
/* As in Horizon's Wine futex implementation, use address arbitration.
 * Kernel event creation and signaling require privileges unavailable to
 * ordinary applications. Keep the exception-side notification lock-free. */
static atomic_uint wake;
_Static_assert(sizeof(wake) == 4 && ATOMIC_INT_LOCK_FREE == 2, "32-bit address arbitration");
static Service session;
static FsFile output;
static int running;
static uint64_t start_tick;
static size_t offset;

/* Single-use slots keep thread startup and teardown independent of SD
 * latency. A stalled producer must never block the fault/terminal slots. */
/* Allow a full EC launch sample after client initialization and teardown
 * records. Exception and terminal records always have separate slots. */
enum { WORKER_LIMIT = 512 };
static struct worker_event {
    atomic_bool ready;
    unsigned int tid;
    uint64_t tick;
    uintptr_t value;
    char step[80];
} workers[WORKER_LIMIT];
static atomic_uint worker_count;
static unsigned int drained;

static struct native_event *claim(struct native_event *slot)
{
    unsigned expected = AVAILABLE;
    atomic_fetch_add(&producers, 1);
    if (!atomic_load(&active) || !atomic_compare_exchange_strong(&slot->state, &expected, WRITING)) {
        atomic_fetch_sub(&producers, 1);
        return NULL;
    }
    slot->tick = armGetSystemTick();
    return slot;
}

static Result wake_writer(void)
{
    atomic_store_explicit(&wake, 1, memory_order_release);
    return svcSignalToAddress(&wake, SignalType_Signal, 0, 1);
}

void nx_native_worker(unsigned int tid, const char *step, uintptr_t value)
{
    atomic_fetch_add(&producers, 1);
    if (atomic_load(&active) && atomic_load(&worker_count) < WORKER_LIMIT) {
        unsigned int i = atomic_fetch_add(&worker_count, 1);
        if (i < WORKER_LIMIT) {
            struct worker_event *w = &workers[i];
            w->tick = armGetSystemTick();
            w->tid = tid;
            w->value = value;
            size_t len = strnlen(step, sizeof(w->step) - 1);
            memcpy(w->step, step, len);
            w->step[len] = 0;
            atomic_store_explicit(&w->ready, true, memory_order_release);
            wake_writer();
        }
    }
    atomic_fetch_sub(&producers, 1);
}

static void publish(struct native_event *slot)
{
    atomic_store_explicit(&slot->state, READY, memory_order_release);
    Result rc = wake_writer();
    atomic_fetch_sub(&producers, 1);
    /* A fault on the writer itself cannot make progress here. */
    if (R_SUCCEEDED(rc))
        for (int i = 0; i < 50 && atomic_load(&slot->state) == READY; ++i) svcSleepThread(2000000);
}

void nx_native_fault(const void *dump)
{
    const ThreadExceptionDump *ctx = dump;
    struct native_event *slot = claim(&first_fault);
    if (!slot) return;
    slot->name = "exception";
    slot->code = ctx->esr;
    slot->desc = ctx->error_desc;
    slot->pc = ctx->pc.x;
    slot->sp = ctx->sp.x;
    slot->lr = ctx->lr.x;
    slot->fp = ctx->fp.x;
    slot->far = ctx->far.x;
    for (unsigned i = 0; i < 29; ++i) slot->regs[i] = ctx->cpu_gprs[i].x;
    publish(slot);
}

void nx_native_terminal(const char *name, unsigned int code, uintptr_t caller)
{
    struct native_event *slot = claim(&first_terminal);
    if (!slot) return;
    slot->name = name;
    slot->code = code;
    slot->lr = caller;
    publish(slot);
}

static int append(const char *line, size_t size)
{
    if (R_FAILED(fsFileWrite(&output, offset, line, size, FsWriteOption_Flush))) return 0;
    offset += size;
    return 1;
}

static void save(struct native_event *slot)
{
    if (atomic_load_explicit(&slot->state, memory_order_acquire) != READY) return;
    char line[1024];
    unsigned long long ms = armTicksToNs(slot->tick - start_tick) / 1000000;
    int n = snprintf(line, sizeof(line), "event=%s ms=%llu code=%x lr=%llx", slot->name, ms,
                     slot->code, (unsigned long long)slot->lr);
    if (slot == &first_fault && n > 0 && (size_t)n < sizeof(line)) {
        n += snprintf(line+n, sizeof(line)-n, " desc=%x pc=%llx fp=%llx sp=%llx far=%llx",
                      slot->desc, (unsigned long long)slot->pc, (unsigned long long)slot->fp,
                      (unsigned long long)slot->sp, (unsigned long long)slot->far);
        for (unsigned i = 0; i < 29 && n > 0 && (size_t)n < sizeof(line); ++i)
            n += snprintf(line+n, sizeof(line)-n, " x%u=%llx", i, (unsigned long long)slot->regs[i]);
    }
    if (n > 0 && (size_t)n < sizeof(line)) {
        line[n++] = '\n';
        append(line, n);
    }
    atomic_store(&slot->state, FINISHED);
}

static void save_workers(void)
{
    char batch[2048];
    size_t used = 0;
    while (drained < WORKER_LIMIT) {
        struct worker_event *w = &workers[drained];
        if (!atomic_load_explicit(&w->ready, memory_order_acquire)) break;
        unsigned long long ms = armTicksToNs(w->tick - start_tick) / 1000000;
        int n = snprintf(batch + used, sizeof(batch) - used,
                         "event=worker ms=%llu tid=%u value=%llx step=%s\n",
                         ms, w->tid, (unsigned long long)w->value, w->step);
        if (n <= 0 || (size_t)n >= sizeof(batch) - used) break;
        used += n;
        drained++;
        if (sizeof(batch) - used < 192) {
            append(batch, used);
            used = 0;
        }
    }
    if (used) append(batch, used);
}

static void write_events(void *unused)
{
    (void)unused;
    static const char ready[] = "event=writer-ready\n";
    append(ready, sizeof(ready) - 1);
    for (;;) {
        /* A notification can precede threadStart returning or land between
         * exchange and sleep. WaitIfEqual closes that race. Both slots are
         * drained per wake, including the final notification on shutdown. */
        if (!atomic_exchange_explicit(&wake, 0, memory_order_acquire)) {
            Result rc = svcWaitForAddress(&wake, ArbitrationType_WaitIfEqual, 0, 250000000);
            if (R_FAILED(rc) && R_DESCRIPTION(rc) != KernelError_InvalidState &&
                R_DESCRIPTION(rc) != KernelError_TimedOut) svcSleepThread(10000000);
            continue;
        }
        int final = atomic_load(&stopping);
        save(&first_fault);
        save(&first_terminal);
        save_workers();
        if (final) break;
    }
}

static void close_report(void)
{
    fsFileClose(&output);
    serviceClose(&session);
}

int nx_native_report_start(const char *directory, const char *build)
{
    char path[768], translated[FS_MAX_PATH], line[160];
    FsFileSystem *device, isolated;
    MemoryInfo info;
    u32 page;
    if (running || !directory || !*directory) return 0;
    int n = snprintf(path, sizeof(path), "%s/native.log", directory);
    if (n <= 0 || (size_t)n >= sizeof(path) || fsdevTranslatePath(path, &device, translated)) return 0;
    Service *fs = fsGetServiceSession();
    if (device->s.session != fs->session || !device->s.object_id || R_FAILED(serviceClone(fs, &session))) return 0;
    isolated = *device;
    isolated.s.session = session.session;
    isolated.s.own_handle = 0;
    if (R_FAILED(fsFsCreateFile(&isolated, translated, 0, 0)) ||
        R_FAILED(fsFsOpenFile(&isolated, translated, FsOpenMode_Write | FsOpenMode_Append, &output))) {
        serviceClose(&session);
        return 0;
    }
    drained = 0;
    atomic_store(&worker_count, 0);
    for (unsigned int i = 0; i < WORKER_LIMIT; i++) atomic_store(&workers[i].ready, false);
    atomic_store(&wake, 0);
    start_tick = armGetSystemTick();
    offset = 0;
    uint64_t base = R_SUCCEEDED(svcQueryMemory(&info, &page, (uintptr_t)nx_native_report_start)) ? info.addr : 0;
    n = snprintf(line, sizeof(line), "build=%s base=%llx tick=%llu\n", build,
                 (unsigned long long)base, (unsigned long long)start_tick);
    atomic_store(&first_fault.state, AVAILABLE);
    atomic_store(&first_terminal.state, AVAILABLE);
    atomic_store(&stopping, false);
    if (n <= 0 || (size_t)n >= sizeof(line) || !append(line, n) ||
        R_FAILED(threadCreate(&writer, write_events, NULL, NULL, 0x8000, 0x37, -2))) {
        close_report();
        return 0;
    }
    if (R_FAILED(threadStart(&writer))) {
        threadClose(&writer);
        close_report();
        return 0;
    }
    running = 1;
    atomic_store(&active, true);
    return 1;
}

int nx_native_report_stop(void)
{
    if (!running) return 1;
    atomic_store(&active, false);
    for (int i = 0; i < 50 && atomic_load(&producers); ++i) svcSleepThread(2000000);
    if (atomic_load(&producers)) return 0;
    atomic_store(&stopping, true);
    wake_writer();
    if (R_FAILED(waitSingle(waiterForThread(&writer), 1000000000ULL))) return 0;
    threadClose(&writer);
    close_report();
    running = 0;
    return 1;
}
