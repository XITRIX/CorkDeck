/* SPDX-License-Identifier: LGPL-2.1-or-later
 * One producer (heartbeat), one consumer (present). Never wait on either.
 * The flusher formats only retained long frames. */
#include "game_trace.h"
enum { GT_RING = 64 };
struct game_sample { uint64_t ns, cpu, phase, rip, low; };
struct game_window { unsigned n, tid; struct game_sample points[GT_RING]; };
static struct game_sample history[GT_RING];
static unsigned head, available;
static pthread_mutex_t history_mutex = PTHREAD_MUTEX_INITIALIZER;

static void game_record(uint64_t ns, uint64_t cpu)
{
    struct game_sample s = { ns, cpu,
        __atomic_load_n(&nx_game.phase, __ATOMIC_RELAXED),
        __atomic_load_n(&nx_game.rip, __ATOMIC_RELAXED),
        __atomic_load_n(&nx_game.low_wait, __ATOMIC_RELAXED) };
    if (pthread_mutex_trylock(&history_mutex)) return;
    history[head] = s;
    head = (head + 1) % GT_RING;
    if (available < GT_RING) available++;
    pthread_mutex_unlock(&history_mutex);
}

static void game_window_read(struct game_window *w, uint64_t end, uint64_t gap)
{
    w->n = 0;
    w->tid = __atomic_load_n(&nx_game.tid, __ATOMIC_RELAXED);
    if (!w->tid || pthread_mutex_trylock(&history_mutex)) return;
    for (unsigned i = 0; i < available; i++) {
        struct game_sample *s = &history[(head + GT_RING - available + i) % GT_RING];
        if (s->ns > end - gap && s->ns <= end) w->points[w->n++] = *s;
    }
    pthread_mutex_unlock(&history_mutex);
}

static void game_report(const struct game_window *w, unsigned long long frame,
                        uint64_t begin, void (*trace)(const char *))
{
    static const char *names[] = {"unknown","guest","host","single","multi","delay",
                                  "jit-lock","translate","key","release"};
    char line[384];
    unsigned count[GT_PHASES] = {0}, low = 0;
    if (!w->n) return;
    const struct game_sample *a = w->points, *b = a + w->n - 1;
    for (unsigned i = 0; i < w->n; ++i) {
        count[a[i].phase >> 56]++;
        low += !!a[i].low;
    }
    snprintf(line,sizeof(line),"[GAME-THREAD] frame=%llu tid=%u samples=%u span_us=%llu cpu_us=%lld "
             "guest=%u host=%u single=%u multi=%u delay=%u jit_lock=%u translate=%u keyed=%u low_wait=%u",
             frame,w->tid,w->n,(unsigned long long)(b->ns-a->ns)/1000,
             a->cpu && b->cpu >= a->cpu ? (long long)(b->cpu-a->cpu)/1000 : -1LL,
             count[GT_GUEST],count[GT_HOST],count[GT_SINGLE],count[GT_MULTI],count[GT_DELAY],
             count[GT_LOCK],count[GT_TRANSLATE],count[GT_KEY]+count[GT_RELEASE],low);
    trace(line);
    /* Bound SD traffic. Keep endpoints and evenly spaced samples. */
    unsigned n = w->n < 8 ? w->n : 8;
    for (unsigned i = 0; i < n; ++i) {
        const struct game_sample *s = a + (n == 1 ? 0 : i*(w->n-1)/(n-1));
        snprintf(line,sizeof(line),"[GAME-PC] frame=%llu offset_us=%llu state=%s guest_rip=%llx "
                 "detail=%llx low=%s address=%llx",frame,(unsigned long long)(s->ns-begin)/1000,
                 names[s->phase >> 56],(unsigned long long)s->rip,
                 (unsigned long long)(s->phase & GT_VALUE_MASK),
                 !s->low ? "none" : (s->low >> 56) == 1 ? "futex" : "pipe",
                 (unsigned long long)(s->low & GT_VALUE_MASK));
        trace(line);
    }
}
