/* SPDX-License-Identifier: LGPL-2.1-or-later
 * Each worker maintains its own recent guest/native boundaries. Copy only
 * when that worker sets an event on which the game repeatedly blocked. */
struct worker_point { uint64_t ns,pc,target,calls; };
struct worker_history { struct nx_wait_edge wait; struct worker_point points[8]; uint64_t calls,next; unsigned count,tid; };
static __thread struct worker_history recent;
static unsigned watch_id,worker_busy,worker_drops;
static uint64_t watch_end;
struct worker_record {
    struct worker_history history;
    uint64_t ns,pc;
    unsigned id,tid;
};
static struct worker_record worker_records[16];
static unsigned worker_count;
void nx_worker_progress(unsigned tid,uint64_t ns,uint64_t guest,uint64_t target)
{
    if (recent.tid!=tid) { memset(&recent,0,sizeof(recent)); recent.tid=tid; }
    recent.calls++;
    if (ns<recent.next) return;
    recent.next=ns+20000000;
    recent.points[recent.count++%8]=(struct worker_point){ns,guest,target,recent.calls};
}
void nx_worker_wait(unsigned tid,const struct nx_wait_edge *edge)
{
    if (tid==recent.tid && edge->end-edge->start>=100000) recent.wait=*edge;
}
static void worker_watch(unsigned id,uint64_t ns)
{
    __atomic_store_n(&watch_end,ns+500000000,__ATOMIC_RELAXED);
    __atomic_store_n(&watch_id,id,__ATOMIC_RELEASE);
}
void nx_worker_signal(unsigned id,unsigned tid,uint64_t ns)
{
    if (!id || id!=__atomic_load_n(&watch_id,__ATOMIC_ACQUIRE) ||
        ns>__atomic_load_n(&watch_end,__ATOMIC_RELAXED)) return;
    if (__atomic_exchange_n(&worker_busy,1,__ATOMIC_ACQUIRE)) {
        __atomic_add_fetch(&worker_drops,1,__ATOMIC_RELAXED);
        return;
    }
    if (worker_count<16) {
        struct worker_record *r=&worker_records[worker_count++];
        *r=(struct worker_record){.ns=ns,.id=id,.tid=tid};
        if (tid && tid==nx_last_tid) {
            r->pc=nx_last_guest;
            if (recent.tid==tid) r->history=recent;
        }
    } else __atomic_add_fetch(&worker_drops,1,__ATOMIC_RELAXED);
    __atomic_store_n(&watch_id,0,__ATOMIC_RELEASE);
    __atomic_store_n(&worker_busy,0,__ATOMIC_RELEASE);
}
static void worker_report(void (*trace)(const char *))
{
    static struct worker_record copy[16];
    if (__atomic_exchange_n(&worker_busy,1,__ATOMIC_ACQUIRE)) return;
    unsigned count=worker_count;
    memcpy(copy,worker_records,count*sizeof(*copy));
    worker_count=0;
    __atomic_store_n(&worker_busy,0,__ATOMIC_RELEASE);
    for (unsigned i=0;i<count;i++) {
        struct worker_record *r=copy+i;
        struct worker_history *h=&r->history;
        char line[256];
        snprintf(line,sizeof(line),"[EVENT-SET] id=%u tid=%u ns=%llu guest=%llx calls=%llu drops=%u",
            r->id,r->tid,(unsigned long long)r->ns,(unsigned long long)r->pc,
            (unsigned long long)h->calls,__atomic_load_n(&worker_drops,__ATOMIC_RELAXED));
        trace(line);
        struct nx_wait_edge *w=&h->wait;
        if (w->end && r->ns>=w->end && r->ns-w->end<=1000000000) {
            snprintf(line,sizeof(line),"[EVENT-DEPENDENCY] id=%u tid=%u waited_id=%u kind=%s handle=%x "
                "wait_us=%llu before_us=%llu status=%x notifier=%u guest=%llx notifier_pc=%llx",
                r->id,r->tid,w->id,w->kind,w->handle,(unsigned long long)(w->end-w->start)/1000,
                (unsigned long long)(r->ns-w->end)/1000,w->status,w->notifier,
                (unsigned long long)w->rip,(unsigned long long)w->signal_rip);
            trace(line);
        }
        for (unsigned j=0;j<8 && j<h->count;j++) {
            struct worker_point *p=&h->points[(h->count-1-j)%8];
            if (p->ns>r->ns || r->ns-p->ns>1000000000) continue;
            snprintf(line,sizeof(line),"[EVENT-WORK] id=%u tid=%u before_us=%llu guest=%llx target=%llx calls_since=%llu",
                r->id,r->tid,(unsigned long long)(r->ns-p->ns)/1000,(unsigned long long)p->pc,
                (unsigned long long)p->target,(unsigned long long)(h->calls-p->calls));
            trace(line);
        }
    }
}
