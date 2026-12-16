/* SPDX-License-Identifier: LGPL-2.1-or-later
 * One per-thread alert slot is shared by many WaitOnAddress calls. Aggregate
 * completed game-thread waits between presents, including sub-sample waits.
 * Diagnostics never hold a lock while sleeping, waking or writing logs. */
struct alert_stats {
    uint64_t slot, total, longest, requested, rip, signal_pc, latency, overshoot;
    unsigned owner, calls, timed, expired, races, retries, errors, signals, sender, failed, rc, paired;
};
static struct alert_stats alerts, alert_frames[STALL_COUNT];
static unsigned alert_busy, alert_drops;
static uint64_t alert_signal_time;
static unsigned alert_sender;
static uint64_t alert_pc;

static int alert_enter(void)
{
    if (!__atomic_exchange_n(&alert_busy,1,__ATOMIC_ACQUIRE)) return 1;
    __atomic_add_fetch(&alert_drops,1,__ATOMIC_RELAXED);
    return 0;
}
static void alert_leave(void) { __atomic_store_n(&alert_busy,0,__ATOMIC_RELEASE); }

void nx_alert_signal(unsigned sender, uint64_t pc, uint64_t now)
{
    if (!alert_enter()) return;
    alerts.signals++;
    alert_signal_time=now;
    alert_sender=sender;
    alert_pc=pc;
    alert_leave();
}
void nx_alert_failure(unsigned rc)
{
    if (!alert_enter()) return;
    alerts.failed++;
    alerts.rc=rc;
    alert_leave();
}
void nx_alert_done(uintptr_t slot, uint64_t start, uint64_t end, uint64_t budget,
                   unsigned outcome, unsigned retries)
{
    if (!alert_enter()) return;
    uint64_t elapsed=end-start;
    alerts.calls++;
    alerts.slot=slot;
    alerts.owner=__atomic_load_n(&nx_game.tid,__ATOMIC_RELAXED);
    alerts.total+=elapsed;
    alerts.retries+=retries;
    if (budget!=UINT64_MAX) alerts.timed++;
    if (outcome==NX_ALERT_TIMEOUT) {
        alerts.expired++;
        if (elapsed>budget && elapsed-budget>alerts.overshoot) alerts.overshoot=elapsed-budget;
    } else if (outcome==NX_ALERT_ERROR) alerts.errors++;
    else {
        if (outcome==NX_ALERT_RACE) alerts.races++;
        if (alert_signal_time && alert_signal_time>=start && alert_signal_time<=end) {
            alerts.paired++;
            if (end-alert_signal_time>=alerts.latency) {
                alerts.latency=end-alert_signal_time;
                alerts.sender=alert_sender;
                alerts.signal_pc=alert_pc;
            }
        }
        alert_signal_time=0;
    }
    if (elapsed>=alerts.longest) {
        alerts.longest=elapsed;
        alerts.rip=__atomic_load_n(&nx_game.rip,__ATOMIC_RELAXED);
        alerts.requested=budget;
    }
    alert_leave();
}
static void alert_snapshot(struct alert_stats *out)
{
    if (out) memset(out,0,sizeof(*out));
    if (!alert_enter()) return;
    if (out) *out=alerts;
    memset(&alerts,0,sizeof(alerts));
    alert_leave();
}
static void alert_report(const struct alert_stats *a, unsigned long long frame, void (*trace)(const char *))
{
    if (!a->calls && !a->signals && !a->failed) return;
    char line[512];
    snprintf(line,sizeof(line),"[FUTEX-ALERT] frame=%llu tid=%u slot=%llx calls=%u timed=%u timeouts=%u "
        "timeout_races=%u retries=%u errors=%u signals=%u all_wake_failed=%u rc=%x paired=%u sender=%u "
        "sender_pc=%llx max_wake_us=%llu total_us=%llu max_us=%llu requested_us=%lld "
        "max_late_us=%llu guest_rip=%llx drops_total=%u",
        frame,a->owner,(unsigned long long)a->slot,a->calls,a->timed,a->expired,a->races,a->retries,a->errors,
        a->signals,a->failed,a->rc,a->paired,a->sender,(unsigned long long)a->signal_pc,
        (unsigned long long)a->latency/10,(unsigned long long)a->total/10,(unsigned long long)a->longest/10,
        a->requested==UINT64_MAX ? -1LL : (long long)(a->requested/10),
        (unsigned long long)a->overshoot/10,(unsigned long long)a->rip,__atomic_load_n(&alert_drops,__ATOMIC_RELAXED));
    trace(line);
}
