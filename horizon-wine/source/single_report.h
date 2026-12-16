/* SPDX-License-Identifier: LGPL-2.1-or-later
 * Aggregate short waits before the edge ring can overwrite them. Only the
 * launch thread produces these observations. Never hold the guard over Wine. */
#include "worker_trace.h"
struct single_summary {
    struct nx_wait_edge edge;
    uint64_t queued, wake, max_wake, longest;
    unsigned count, timed_out, signaled;
};
struct single_frame {
    struct single_summary slots[8];
    uint64_t total, max, request;
    unsigned calls, timeouts, polls, handle, skipped, overflow;
};
static struct single_frame single_live, single_frames[STALL_COUNT];
static unsigned single_busy, single_lost;
static int single_enter(void)
{
    if (!__atomic_exchange_n(&single_busy,1,__ATOMIC_ACQUIRE)) return 1;
    __atomic_add_fetch(&single_lost,1,__ATOMIC_RELAXED);
    return 0;
}
static void single_leave(void) { __atomic_store_n(&single_busy,0,__ATOMIC_RELEASE); }

void nx_single_done(unsigned handle,uint64_t elapsed,uint64_t request,int timeout,int skipped)
{
    if (!single_enter()) return;
    single_live.calls++;
    single_live.total+=elapsed;
    single_live.timeouts+=timeout;
    single_live.polls+=!request;
    single_live.skipped+=skipped;
    if (elapsed>=single_live.max) {
        single_live.max=elapsed;
        single_live.handle=handle;
        single_live.request=request;
    }
    single_leave();
}

static void single_edge(const struct nx_wait_edge *e)
{
    if (!single_enter()) return;
    unsigned i=0;
    for (;i<8;i++) {
        struct single_summary *s=single_live.slots+i;
        if (s->count && (s->edge.id!=e->id || s->edge.handle!=e->handle)) continue;
        uint64_t ns=e->end-e->start;
        s->count++;
        s->timed_out+=e->status==0x102;
        s->queued+=ns;
        if (s->timed_out>=16 && e->status==0x102 &&
            !(s->timed_out%16) && !strcmp(e->kind,"auto-event")) worker_watch(e->id,e->end);
        if (ns>=s->longest) { s->edge=*e; s->longest=ns; }
        if (e->signal && e->signal<=e->end) {
            uint64_t delay=e->end-e->signal;
            s->signaled++;
            s->wake+=delay;
            if (delay>s->max_wake) s->max_wake=delay;
        }
        break;
    }
    if (i==8) single_live.overflow++;
    single_leave();
}
static void single_snapshot(struct single_frame *out)
{
    if (out) memset(out,0,sizeof(*out));
    if (!single_enter()) return;
    if (out) *out=single_live;
    memset(&single_live,0,sizeof(single_live));
    single_leave();
}
static void single_report(const struct single_frame *f,unsigned long long frame,void (*trace)(const char *))
{
    if (!f->calls && !f->slots[0].count) return;
    char line[440];
#define US64(v) ((unsigned long long)(v)/1000)
    snprintf(line,sizeof(line),"[SINGLE-WAIT] frame=%llu calls=%u timeouts=%u polls=%u extra_yields_avoided=%u "
        "total_us=%llu max_us=%llu max_handle=%x max_requested_us=%lld overflow=%u drops_total=%u",
        frame,f->calls,f->timeouts,f->polls,f->skipped,US64(f->total),US64(f->max),f->handle,
        f->request==UINT64_MAX ? -1LL : (long long)(f->request/10),f->overflow,
        __atomic_load_n(&single_lost,__ATOMIC_RELAXED));
    trace(line);
    const struct single_summary *s=f->slots;
    for (unsigned j=1;j<8;j++) if (f->slots[j].queued>s->queued) s=f->slots+j;
    if (!s->count) return;
    const struct nx_wait_edge *e=&s->edge;
    snprintf(line,sizeof(line),"[SINGLE-OBJECT] frame=%llu handle=%x id=%u kind=%s queued=%u timeouts=%u "
        "signals=%u total_us=%llu max_us=%llu wake_total_us=%llu max_wake_us=%llu owner=%u creator=%u "
        "last_setter=%u notifier=%u guest_rip=%llx notifier_rip=%llx",frame,e->handle,e->id,e->kind,
        s->count,s->timed_out,s->signaled,US64(s->queued),US64(s->longest),US64(s->wake),US64(s->max_wake),
        e->owner,e->creator,e->setter,e->notifier,(unsigned long long)e->rip,(unsigned long long)e->signal_rip);
    trace(line);
#undef US64
}
