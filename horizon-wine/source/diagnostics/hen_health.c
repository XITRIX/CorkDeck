/* Switch 2 diagnostics. One outstanding public status request at most.
 * Keep networking independent so a stalled service can still be observed. */
#include <switch.h>
#include <assert.h>
#ifndef static_assert
#define static_assert _Static_assert
#endif
#include <kaihen.h>
#include <arpa/inet.h>
#include <fcntl.h>
#include <netinet/in.h>
#include <stdatomic.h>
#include <stdio.h>
#include <string.h>
#include <sys/socket.h>
#include <unistd.h>
#include "hen_health.h"
#include "native_report.h"
#include "../game_trace.h"
#include "crash_recorder.h"
#include "gpu_trace.h"
#include "../kaihen_jit.h"

extern void wine_nx_runtime_trace(const char *message);
extern unsigned long long wine_nx_box64_executed_total __attribute__((weak));
#ifdef WINE_NX_BOX64_DYNAREC
#include "../box64_links.h"
extern unsigned long long wine_nx_box64_native_entries, wine_nx_box64_block_instructions;
extern unsigned int wine_nx_box64_published, wine_nx_box64_publish_error;
#endif
extern unsigned int wine_nx_vk_presents __attribute__((weak));
extern unsigned int wine_nx_audio_underruns, wine_nx_audio_starves, wine_nx_audio_queued;
extern unsigned int wine_nx_audio_clips, wine_nx_audio_invalid, wine_nx_audio_jumps;
extern unsigned int wine_nx_health_maps, wine_nx_health_unmaps;
extern volatile int wine_nx_quit_requested;
extern unsigned int wine_nx_inline_closes, wine_nx_worker_joins, wine_nx_worker_join_error;
extern unsigned int wine_nx_fault_count, wine_nx_fault_esr;
extern unsigned long long wine_nx_fault_pc, wine_nx_box64_last_timeout_rip;

static Thread sampler, sender;
static int sampling, sending;
static atomic_bool stopping;
static atomic_uint shutdown_phase, flusher_stage;

void hen_health_flusher(unsigned int stage)
{
    atomic_store(&flusher_stage, stage);
}

void hen_health_phase(unsigned int phase)
{
    atomic_store(&shutdown_phase, phase);
}
static atomic_uint requests, replies, status_result, polls, pad_connected, quit_buttons;
static atomic_uint protocol, init_result;
static atomic_ullong last_reply;
static atomic_ullong started;
static struct sockaddr_in destination;

static void sample_hen(void *unused)
{
    (void)unused;
    Service ro = {0}, hen = {0};
    HenStatus status = {0};
    Result rc = kaihenGetRoSession(&ro);
    if (R_SUCCEEDED(rc)) rc = kaihenOpenHomebrewSession(&ro, &hen);
    while (R_SUCCEEDED(rc) && !atomic_load(&stopping))
    {
        atomic_fetch_add(&requests, 1);
        rc = henGetStatus(&hen, &status);
        if (R_FAILED(rc)) break;
        atomic_store(&protocol, status.protocol_version);
        atomic_store(&init_result, status.initialization_result);
        atomic_store(&last_reply, armGetSystemTick());
        atomic_fetch_add(&replies, 1);
        for (int i = 0; i < 20 && !atomic_load(&stopping); ++i) svcSleepThread(100000000);
    }
    atomic_store(&status_result, rc);
    if (serviceIsActive(&hen)) serviceClose(&hen);
}

void hen_health_input(unsigned int connected, unsigned int chord)
{
    atomic_store(&pad_connected, connected);
    atomic_store(&quit_buttons, chord);
    atomic_fetch_add(&polls, 1);
}

void hen_health_format(char *line, size_t capacity)
{
    extern u64 wine_nx_process_cores;
    extern Result wine_nx_process_cores_rc;
    extern unsigned int wine_nx_application_core_mask;
    u64 reply = atomic_load(&last_reply);
    u64 start = atomic_load(&started);
    if (!start || !capacity) { if (capacity) line[0] = 0; return; }
    u64 now = armGetSystemTick();
    snprintf(line, capacity, "[HEN] ms=%llu requests=%u replies=%u age_ms=%llu rc=%#x polls=%u pad=%u chord=%u quit=%d instructions=%llu presents=%u maps=%u unmaps=%u protocol=%u init=%#x phase=%u flusher=%u inline_closes=%u joins=%u joinerr=%u faults=%u esr=%#x pc=%#llx rip=%#llx jit_blocks=%u jit_ins=%llu",
             (unsigned long long)(armTicksToNs(now - start) / 1000000),
             atomic_load(&requests), atomic_load(&replies),
             (unsigned long long)(armTicksToNs(now - (reply ? reply : start)) / 1000000),
             atomic_load(&status_result), atomic_load(&polls), atomic_load(&pad_connected),
             atomic_load(&quit_buttons), __atomic_load_n(&wine_nx_quit_requested, __ATOMIC_RELAXED),
             &wine_nx_box64_executed_total ? __atomic_load_n(&wine_nx_box64_executed_total, __ATOMIC_RELAXED) : 0ULL,
             &wine_nx_vk_presents ? __atomic_load_n(&wine_nx_vk_presents, __ATOMIC_RELAXED) : 0,
             __atomic_load_n(&wine_nx_health_maps, __ATOMIC_RELAXED),
             __atomic_load_n(&wine_nx_health_unmaps, __ATOMIC_RELAXED),
             atomic_load(&protocol), atomic_load(&init_result), atomic_load(&shutdown_phase), atomic_load(&flusher_stage),
             __atomic_load_n(&wine_nx_inline_closes, __ATOMIC_ACQUIRE),
             __atomic_load_n(&wine_nx_worker_joins, __ATOMIC_RELAXED),
             __atomic_load_n(&wine_nx_worker_join_error, __ATOMIC_ACQUIRE),
             __atomic_load_n(&wine_nx_fault_count, __ATOMIC_ACQUIRE),
             __atomic_load_n(&wine_nx_fault_esr, __ATOMIC_RELAXED),
             __atomic_load_n(&wine_nx_fault_pc, __ATOMIC_RELAXED),
             __atomic_load_n(&wine_nx_box64_last_timeout_rip, __ATOMIC_RELAXED),
             nx_jit_blocks(), nx_jit_translated());
    {
        size_t n = strlen(line);
        snprintf(line+n, capacity-n, " core_mask=%#llx cores=%d core_rc=%#x app_mask=%#x",
                 (unsigned long long)wine_nx_process_cores,
                 R_SUCCEEDED(wine_nx_process_cores_rc) ? __builtin_popcountll(wine_nx_process_cores) : -1,
                 wine_nx_process_cores_rc, wine_nx_application_core_mask);
    }
#ifdef WINE_NX_BOX64_DYNAREC
    if (capacity)
    {
        size_t n = strlen(line);
        snprintf(line+n, capacity-n, " db_pub=%u db_entries=%llu db_static_ins=%llu db_error=%#x db_links=%llu db_returns=%llu",
                 __atomic_load_n(&wine_nx_box64_published, __ATOMIC_ACQUIRE),
                 __atomic_load_n(&wine_nx_box64_native_entries, __ATOMIC_RELAXED),
                 __atomic_load_n(&wine_nx_box64_block_instructions, __ATOMIC_RELAXED),
                 __atomic_load_n(&wine_nx_box64_publish_error, __ATOMIC_ACQUIRE),
                 __atomic_load_n(&wine_nx_box64_link_hits, __ATOMIC_RELAXED),
                 __atomic_load_n(&wine_nx_box64_return_hits, __ATOMIC_RELAXED));
    }
#endif
#if defined(WINE_NX_FEX) && defined(__SWITCH2__)
    if (capacity)
    {
        extern void wine_nx_server_stats(unsigned int *, unsigned int *, unsigned int *, unsigned int *);
        unsigned int live, deferred, parks, resumes;
        wine_nx_server_stats(&live, &deferred, &parks, &resumes);
        extern unsigned int wine_nx_fex_publications, wine_nx_fex_error;
        extern unsigned long long wine_nx_fex_bytes;
        extern unsigned int wine_nx_dns_started, wine_nx_dns_finished;
        extern unsigned int wine_nx_suspend_safe, wine_nx_suspend_fallback;
        extern unsigned int wine_nx_suspend_late, wine_nx_suspend_boundary;
        size_t n = strlen(line);
        snprintf(line+n, capacity-n, " fex_pub=%u fex_bytes=%llu fex_error=%u connections=%u deferred=%u parks=%u resumes=%u suspend_safe=%u suspend_fallback=%u suspend_late=%u suspend_boundary=%u dns_started=%u dns_finished=%u",
                 __atomic_load_n(&wine_nx_fex_publications, __ATOMIC_RELAXED),
                 __atomic_load_n(&wine_nx_fex_bytes, __ATOMIC_RELAXED),
                 __atomic_load_n(&wine_nx_fex_error, __ATOMIC_RELAXED), live, deferred, parks, resumes,
                 __atomic_load_n(&wine_nx_suspend_safe, __ATOMIC_RELAXED),
                 __atomic_load_n(&wine_nx_suspend_fallback, __ATOMIC_RELAXED),
                 __atomic_load_n(&wine_nx_suspend_late, __ATOMIC_RELAXED),
                 __atomic_load_n(&wine_nx_suspend_boundary, __ATOMIC_RELAXED),
                 __atomic_load_n(&wine_nx_dns_started, __ATOMIC_RELAXED),
                 __atomic_load_n(&wine_nx_dns_finished, __ATOMIC_RELAXED));
    }
#endif
    if (capacity)
    {
        size_t n = strlen(line);
        snprintf(line+n, capacity-n, " aud_q=%u aud_under=%u aud_empty=%u aud_clip=%u aud_bad=%u aud_jump=%u",
                 __atomic_load_n(&wine_nx_audio_queued, __ATOMIC_RELAXED),
                 __atomic_load_n(&wine_nx_audio_underruns, __ATOMIC_RELAXED),
                 __atomic_load_n(&wine_nx_audio_starves, __ATOMIC_RELAXED),
                 __atomic_load_n(&wine_nx_audio_clips, __ATOMIC_RELAXED),
                 __atomic_load_n(&wine_nx_audio_invalid, __ATOMIC_RELAXED),
                 __atomic_load_n(&wine_nx_audio_jumps, __ATOMIC_RELAXED));
    }
#ifdef __SWITCH2__
    {
        extern unsigned int wine_nx_image_bins[5], wine_nx_image_refusals;
        size_t n = strlen(line);
        snprintf(line+n, capacity-n, " img_lt64k=%u img_64k=%u img_to256k=%u img_to1m=%u img_gt1m=%u img_full=%u",
                 __atomic_load_n(&wine_nx_image_bins[0], __ATOMIC_RELAXED),
                 __atomic_load_n(&wine_nx_image_bins[1], __ATOMIC_RELAXED),
                 __atomic_load_n(&wine_nx_image_bins[2], __ATOMIC_RELAXED),
                 __atomic_load_n(&wine_nx_image_bins[3], __ATOMIC_RELAXED),
                 __atomic_load_n(&wine_nx_image_bins[4], __ATOMIC_RELAXED),
                 __atomic_load_n(&wine_nx_image_refusals, __ATOMIC_RELAXED));
    }
#endif
}

static int stack_fd;
static void send_stack(const char *line)
{
    if (stack_fd >= 0) sendto(stack_fd, line, strlen(line), 0, (struct sockaddr *)&destination, sizeof(destination));
}

static void send_health(void *unused)
{
    (void)unused;
    char line[HEN_HEALTH_LINE_SIZE];
    int fd = destination.sin_family == AF_INET ? socket(AF_INET, SOCK_DGRAM, 0) : -1;
    if (fd < 0 || fcntl(fd, F_SETFL, O_NONBLOCK) < 0)
    {
        if (fd >= 0) close(fd);
        wine_nx_runtime_trace("[HEN] Wi-Fi heartbeat socket unavailable");
        fd = -1;
    }
    stack_fd = fd;
    for (;;)
    {
        int final = atomic_load(&stopping);
        unsigned int phase = atomic_load(&shutdown_phase);
        unsigned int joins = __atomic_load_n(&wine_nx_worker_joins, __ATOMIC_RELAXED);
        unsigned int faults = __atomic_load_n(&wine_nx_fault_count, __ATOMIC_ACQUIRE);
        hen_health_format(line, sizeof(line));
        extern int wine_nx_dialog_active(void), wine_nx_ue_status(void);
        extern unsigned int wine_nx_movie_reads, wine_nx_movie_errors, wine_nx_movie_active;
        extern unsigned long long wine_nx_movie_bytes;
        unsigned movie_reads = __atomic_load_n(&wine_nx_movie_reads,__ATOMIC_RELAXED);
        size_t used = strlen(line);
        if (used < sizeof(line)) snprintf(line+used,sizeof(line)-used,
                " popup=%d ue_ini=%d movie_reads=%u movie_bytes=%llu movie_err=%u movie_busy=%u",
                wine_nx_dialog_active(),wine_nx_ue_status(),movie_reads,
                __atomic_load_n(&wine_nx_movie_bytes,__ATOMIC_RELAXED),
                __atomic_load_n(&wine_nx_movie_errors,__ATOMIC_RELAXED),
                __atomic_load_n(&wine_nx_movie_active,__ATOMIC_RELAXED));
        nx_crash_drain(send_stack);
        send_stack(line);
        if (final) break;
        /* Loader faults can precede the second normal heartbeat. */
        if (armTicksToNs(armGetSystemTick()-atomic_load(&started)) < 1000000000ULL) {
            svcSleepThread(20000000);
            continue;
        }
        int movie = nx_crash_movie_active() || nx_gpu_detail_active();
        for (int i = 0; i < (movie ? 1 : 5) && !atomic_load(&stopping) && phase == atomic_load(&shutdown_phase); ++i)
        {
            for (int j = 0; j < (movie ? 2 : 5) && !nx_crash_pending(); ++j) {
                svcSleepThread(20000000);
#ifdef WINE_NX_BOX64_DYNAREC
                nx_game_poll();
#endif
            }
            if (nx_crash_pending() || movie_reads != __atomic_load_n(&wine_nx_movie_reads,__ATOMIC_RELAXED)) break;
            if (joins != __atomic_load_n(&wine_nx_worker_joins, __ATOMIC_RELAXED) ||
                faults != __atomic_load_n(&wine_nx_fault_count, __ATOMIC_ACQUIRE)) break;
        }
    }
    if (fd >= 0) close(fd);
}

static int start_worker(Thread *thread, ThreadFunc entry)
{
    if (R_FAILED(threadCreate(thread, entry, NULL, NULL, 0x10000, 0x38, -2))) return 0;
    if (R_SUCCEEDED(threadStart(thread))) return 1;
    threadClose(thread);
    return 0;
}

void hen_health_start(const char *destination_file, const char *directory, const char *build)
{
    char address[32];
    FILE *file = fopen(destination_file, "r");
    int valid = file && fscanf(file, "%31s", address) == 1 && inet_pton(AF_INET, address, &destination.sin_addr) == 1;
    if (file) fclose(file);
    destination.sin_family = valid ? AF_INET : 0;
    destination.sin_port = htons(32145);
    started = armGetSystemTick();
    nx_game_owner = 1;
    nx_game.handle = threadGetCurHandle();
    nx_crash_start();
    sending = start_worker(&sender, send_health);
    if (!sending) nx_crash_stop();
    /* Keep the established recorder independent of optional report setup. */
    if (!nx_native_report_start(directory, build)) wine_nx_runtime_trace("[HEN] native report unavailable");
    else wine_nx_runtime_trace("[HEN] native report ready");
    sampling = valid && start_worker(&sampler, sample_hen);
    if ((valid && !sampling) || !sending) wine_nx_runtime_trace("[HEN] health worker startup incomplete");
}

static int stop_worker(Thread *thread, int *running)
{
    if (!*running) return 1;
    if (R_FAILED(waitSingle(waiterForThread(thread), 1000000000ULL))) return 0;
    threadClose(thread);
    *running = 0;
    return 1;
}

int hen_health_stop(void)
{
    nx_crash_stop();
    atomic_store(&stopping, true);
    int sent = stop_worker(&sender, &sending);
    int sampled = stop_worker(&sampler, &sampling);
    int reported = nx_native_report_stop();
    return sent && sampled && reported;
}
