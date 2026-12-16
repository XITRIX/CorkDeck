/* SPDX-License-Identifier: LGPL-2.1-or-later
 * Included by performance.c. Under fps_mutex, capture counter deltas only.
 * Durations count completed operations across threads and can overlap. */
extern unsigned wine_nx_health_maps, wine_nx_box64_published;
extern unsigned long long wine_nx_guest_map_ns, wine_nx_publish_ns, wine_nx_translate_ns,
    wine_nx_translator_wait_ns, wine_nx_box64_purge_ns, wine_nx_sd_read_ns, wine_nx_sd_write_ns,
    wine_nx_box64_link_hits, wine_nx_box64_last_timeout_rip;
extern unsigned long long wine_nx_video_ns __attribute__((weak));
struct stall {
    uint64_t frame, second, gap, blocks, maps, links, map, publish, translate, wait,
             sweep, read, write, video, rip;
};
#include "game_samples.h"
#define STALL_COUNT 16
#include "wait_report.h"
#include "alert_report.h"
static struct game_window windows[STALL_COUNT];
static uint64_t beginnings[STALL_COUNT];
static struct stall previous_frame, stalls[STALL_COUNT];
static unsigned stall_count;

static void stall_capture(uint64_t second, uint64_t gap, uint64_t now)
{
    struct alert_stats *dest=NULL;
#define READ_COUNTER(x) __atomic_load_n(&wine_nx_##x, __ATOMIC_RELAXED)
    struct stall cur = {
        .frame = previous_frame.frame + 1, .second = second, .gap = gap,
        .blocks = READ_COUNTER(box64_published), .maps = READ_COUNTER(health_maps),
        .links = READ_COUNTER(box64_link_hits), .map = READ_COUNTER(guest_map_ns),
        .publish = READ_COUNTER(publish_ns), .translate = READ_COUNTER(translate_ns),
        .wait = READ_COUNTER(translator_wait_ns), .sweep = READ_COUNTER(box64_purge_ns),
        .read = READ_COUNTER(sd_read_ns), .write = READ_COUNTER(sd_write_ns),
        .video = &wine_nx_video_ns ? READ_COUNTER(video_ns) : 0,
        .rip = READ_COUNTER(box64_last_timeout_rip)
    };
#undef READ_COUNTER
    if (gap >= 150000000 && previous_frame.frame) {
        unsigned i = stall_count;
        if (i == STALL_COUNT) {
            /* Preserve the longest gaps even during a very slow scene. */
            i = 0;
            for (unsigned j = 1; j < STALL_COUNT; j++)
                if (stalls[j].gap < stalls[i].gap) i = j;
            if (gap <= stalls[i].gap) goto done;
        } else ++stall_count;
        struct stall *s = &stalls[i];
        dest=&alert_frames[i];
        game_window_read(&windows[i], now, gap);
        beginnings[i] = now - gap;
        *s = cur;
#define DELTA(field) s->field -= previous_frame.field
        DELTA(blocks); DELTA(maps); DELTA(links); DELTA(map); DELTA(publish);
        DELTA(translate); DELTA(wait); DELTA(sweep); DELTA(read); DELTA(write); DELTA(video);
#undef DELTA
    }
done:
    single_snapshot(dest ? single_frames+(dest-alert_frames) : NULL);
    alert_snapshot(dest);
    previous_frame = cur;
}

static void stall_report(void (*trace)(const char *))
{
    static struct stall batch[STALL_COUNT]; /* single flusher */
    static struct single_frame singles[STALL_COUNT];
    static struct alert_stats reports[STALL_COUNT];
    static struct game_window samples[STALL_COUNT];
    static uint64_t starts[STALL_COUNT];
    char line[448];
    if (pthread_mutex_trylock(&fps_mutex)) return;
    unsigned n = stall_count;
    memcpy(singles,single_frames,n*sizeof(*singles));
    memcpy(reports,alert_frames,n*sizeof(*reports));
    memcpy(batch, stalls, n * sizeof(*batch));
    memcpy(samples, windows, n * sizeof(*samples));
    memcpy(starts, beginnings, n * sizeof(*starts));
    stall_count = 0;
    pthread_mutex_unlock(&fps_mutex);
    worker_report(trace);
    for (unsigned i = 0; i < n; ++i) {
        struct stall *s = batch+i;
#define US(field) (unsigned long long)(s->field / 1000)
        snprintf(line, sizeof(line), "[FRAME-STALL] frame=%llu second=%llu gap_us=%llu blocks=%llu "
                 "translator_us=%llu lock_wait_us=%llu publish_us=%llu sweep_us=%llu maps=%llu "
                 "map_us=%llu read_us=%llu write_us=%llu video_us=%llu links=%llu last_timeout_rip=%llx",
                 (unsigned long long)s->frame, (unsigned long long)s->second, US(gap),
                 (unsigned long long)s->blocks, US(translate), US(wait), US(publish), US(sweep),
                 (unsigned long long)s->maps, US(map), US(read), US(write), US(video),
                 (unsigned long long)s->links, (unsigned long long)s->rip);
#undef US
        trace(line);
        single_report(&singles[i],s->frame,trace);
        alert_report(&reports[i],s->frame,trace);
        edge_report(starts[i],starts[i]+s->gap,s->frame,trace);
        game_report(&samples[i], s->frame, starts[i], trace);
    }
}
