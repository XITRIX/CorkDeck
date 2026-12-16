#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <pthread.h>
#include <assert.h>
static pthread_mutex_t fps_mutex = PTHREAD_MUTEX_INITIALIZER;
#include "../source/frame_stalls.h"
unsigned wine_nx_health_maps, wine_nx_box64_published;
unsigned long long wine_nx_guest_map_ns, wine_nx_publish_ns, wine_nx_translate_ns,
    wine_nx_translator_wait_ns, wine_nx_box64_purge_ns, wine_nx_sd_read_ns, wine_nx_sd_write_ns,
    wine_nx_box64_link_hits, wine_nx_box64_last_timeout_rip, wine_nx_video_ns;
struct game_trace nx_game;
__thread uint64_t nx_last_guest;
__thread unsigned nx_last_tid;
static int worker_lines;
__thread int nx_game_owner;
static int alert_lines, single_lines;
static int lines, found, summaries, waits, pcs, edges_seen;
static void *other(void *arg)
{
    game_pc(0xdead);
    game_pop(game_push(GT_DELAY, 0));
    return NULL;
}
static void check(const char *line)
{
    assert(!pthread_mutex_trylock(&fps_mutex));
    pthread_mutex_unlock(&fps_mutex);
    if (strstr(line,"[EVENT-SET]")) {
        assert(strstr(line,"id=422 tid=120") && strstr(line,"guest=141000888"));
        worker_lines++; return;
    }
    if (strstr(line,"[EVENT-DEPENDENCY]")) {
        assert(strstr(line,"waited_id=17 kind=auto-event") && strstr(line,"notifier=80"));
        worker_lines++; return;
    }
    if (strstr(line,"[EVENT-WORK]")) {
        assert(strstr(line,"before_us=10000 guest=141000444 target=180001000"));
        worker_lines++; return;
    }
    if (strstr(line,"[SINGLE-WAIT]")) {
        assert(strstr(line,"frame=2 calls=700 timeouts=700 polls=0 extra_yields_avoided=700"));
        assert(strstr(line,"total_us=700000 max_us=1000 max_handle=1928"));
        single_lines++;
        return;
    }
    if (strstr(line,"[SINGLE-OBJECT]")) {
        assert(strstr(line,"handle=1928 id=422 kind=auto-event queued=700 timeouts=700"));
        single_lines++;
        return;
    }
    if (strstr(line,"[FUTEX-ALERT]")) {
        assert(strstr(line,"frame=2 tid=4 slot=12345 calls=3 timed=2 timeouts=1 timeout_races=1"));
        assert(strstr(line,"paired=2 sender=80 sender_pc=feed max_wake_us=19"));
        assert(strstr(line,"max_late_us=1"));
        alert_lines++;
        return;
    }
    if (strstr(line, "[GAME-THREAD]")) {
        assert(strstr(line,"frame=2 tid=4 samples=3 span_us=40000 cpu_us=9000"));
        assert(strstr(line,"guest=1 host=0 single=1 multi=0 delay=0 jit_lock=0 translate=1"));
        summaries++;
        return;
    }
    if (strstr(line, "[GAME-PC]")) {
        assert(strstr(line,"guest_rip=141234567"));
        if (strstr(line, "state=single")) {
            assert(strstr(line,"detail=ab low=futex address=12345"));
            waits++;
        }
        pcs++;
        return;
    }
    if (strstr(line,"[WAIT-EDGE]")) {
        assert(strstr(line,"frame=2 handle=1934 id=421 kind=auto-event"));
        assert(strstr(line,"notifier=80") && strstr(line,"overlap_us=650000 wake_us=2000"));
        edges_seen++;
        return;
    }
    lines++;
    if (strstr(line, "frame=2 second=153 gap_us=813000 blocks=1019")) {
        assert(strstr(line, "maps=93 map_us=45") && strstr(line, "video_us=12"));
        found++;
    }
}
int main(void)
{
    wine_nx_box64_published=120000;
    stall_capture(152, 0, 1000000000);
    nx_game_owner=1;
    nx_game.tid=4;
    game_set(GT_GUEST,0x141234567);
    game_pc(0x141234567);
    for (unsigned i=0; i<128; ++i) game_record(900000000+i,1);
    pthread_t t;
    assert(!pthread_create(&t,NULL,other,NULL));
    pthread_join(t,NULL);
    game_record(1100000000,1000000);
    uint64_t saved=game_push(GT_TRANSLATE,0);
    game_record(1120000000,9000000);
    uint64_t nested=game_push(GT_SINGLE,0xab);
    nx_game.low_wait=(UINT64_C(1)<<56)|0x12345;
    game_record(1140000000,10000000);
    game_pop(nested);
    assert(nx_game.phase>>56==GT_TRANSLATE);
    game_pop(saved);
    assert(nx_game.phase>>56==GT_GUEST);
    wine_nx_box64_published+=1019;
    wine_nx_health_maps+=93;
    wine_nx_guest_map_ns=45000;
    wine_nx_video_ns=12000;
    nx_wait_submit(&(struct nx_wait_edge){.start=990000000,.signal=1648000000,.end=1650000000,
        .kind="auto-event",.handle=0x1934,.id=421,.notifier=80});
    nx_alert_done(0x12345,100,210,100,NX_ALERT_TIMEOUT,0);
    nx_alert_signal(20,0xab,310);
    nx_alert_done(0x12345,220,330,100,NX_ALERT_RACE,1);
    nx_alert_signal(80,0xfeed,400);
    nx_alert_done(0x12345,340,590,UINT64_MAX,NX_ALERT_OK,0);
    for (unsigned j=0;j<700;j++) {
        nx_single_done(0x1928,1000000,10000,1,1);
        nx_wait_submit(&(struct nx_wait_edge){.start=1000000000+j*1000000,.end=1001000000+j*1000000,
            .kind="auto-event",.handle=0x1928,.id=422,.status=0x102});
    }
    nx_last_tid=120; nx_last_guest=0x141000888;
    nx_worker_progress(120,1690000000,0x141000444,0x180001000);
    nx_worker_wait(120,&(struct nx_wait_edge){.start=1690000000,.end=1695000000,
        .kind="auto-event",.id=17,.notifier=80});
    nx_worker_signal(99,120,1699999999);
    nx_worker_signal(422,120,1700000000);
    stall_capture(153, 813000000, 1813000000);
    for (unsigned i=0; i<100; i++) stall_capture(154, 151000000+i, 2100000000+i);
    stall_report(check);
    stall_report(check);
    assert(worker_lines==3 && single_lines==2 && alert_lines==1 && lines==STALL_COUNT && found==1 && summaries==1 && waits==1 && pcs==3 && edges_seen==1);
}
