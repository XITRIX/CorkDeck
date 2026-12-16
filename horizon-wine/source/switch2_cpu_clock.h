/* Game-scoped CPU and CPU-guarded GPU requests. libounce clkrst, like Pukey's Switch 2 port.
 * The flusher observes the configured rate without fighting system changes.
 * Never enter the logger while holding the session lock. */
#pragma once
#include <pthread.h>
#include <stdlib.h>
#include "config_json.h"

#define NX_CPU_TARGET_HZ 1700000000u
#define NX_GPU_TESTED_HZ 1389750000u
#define NX_CPU_BOOST_HZ 1689600000u
static struct {
    pthread_mutex_t lock;
    ClkrstSession session;
    u32 original;
    int active, changed, monitor_graphics;
} nx_cpu = { .lock = PTHREAD_MUTEX_INITIALIZER };

/* Protected by nx_cpu.lock. Keep the GPU session until rollback or exit.
 * Never reapply a boost after a change by the system. */
static struct {
    ClkrstSession session;
    u32 original, baseline, target;
    int active, rollback;
} nx_gpu;

struct nx_gpu_restore {
    u32 original, actual;
    Result set_rc, read_rc;
};

static void nx_gpu_restore_locked(struct nx_gpu_restore *r, int exiting)
{
    r->original=nx_gpu.original;
    r->set_rc=clkrstSetClockRate(&nx_gpu.session,nx_gpu.original);
    r->read_rc=clkrstGetClockRate(&nx_gpu.session,&r->actual);
    nx_gpu.rollback=1;
    if (exiting || (!R_FAILED(r->read_rc) && r->actual && r->actual<=nx_gpu.original)) {
        clkrstCloseSession(&nx_gpu.session);
        nx_gpu.active=0;
    }
}

static void nx_gpu_log_restore(const struct nx_gpu_restore *r)
{
    if (r->original)
        log_line("[GPU-BOOST] restore original_hz=%u actual_hz=%u set_rc=%08x read_rc=%08x",
                 r->original,r->actual,r->set_rc,r->read_rc);
}

static void nx_gpu_start(void)
{
    u32 rates[64]={0}, original=0, baseline=0, target=0, actual=0, cpu=0;
    PcvClockRatesListType type=PcvClockRatesListType_Invalid;
    s32 total=0;
    struct nx_gpu_restore restore={0};
    const char *stage="cpu";
    Result rc;
    pthread_mutex_lock(&nx_cpu.lock);
    if (!nx_cpu.active || nx_gpu.active) {
        pthread_mutex_unlock(&nx_cpu.lock);
        return;
    }
    rc=clkrstGetClockRate(&nx_cpu.session,&baseline);
    if (R_FAILED(rc) || baseline<NX_CPU_BOOST_HZ || baseline<nx_cpu.original) goto done;
    stage="open";
    rc=clkrstOpenSession(&nx_gpu.session,PcvModuleId_GPU,3);
    if (R_FAILED(rc)) goto done;
    stage="original";
    rc=clkrstGetClockRate(&nx_gpu.session,&original);
    if (R_FAILED(rc) || !original) goto close;
    stage="limits";
    rc=clkrstGetPossibleClockRates(&nx_gpu.session,rates,64,&type,&total);
    if (R_FAILED(rc) || total<=0 || total>64) goto close;
    if (type==PcvClockRatesListType_Range && total==2 && rates[0]<=original && original<=rates[1])
        target=rates[1]<NX_GPU_TESTED_HZ ? rates[1] : NX_GPU_TESTED_HZ;
    if (type==PcvClockRatesListType_Discrete)
        for (int i=0;i<total;i++)
            if (rates[i]<=NX_GPU_TESTED_HZ && rates[i]>target) target=rates[i];
    if (target<=original) goto close;
    stage="request";
    rc=clkrstSetClockRate(&nx_gpu.session,target);
    if (R_FAILED(rc)) goto close;
    nx_gpu.original=original;
    nx_gpu.baseline=baseline;
    nx_gpu.target=target;
    nx_gpu.active=1;
    nx_gpu.rollback=0;
    stage="verify";
    rc=clkrstGetClockRate(&nx_gpu.session,&actual);
    if (!R_FAILED(rc)) rc=clkrstGetClockRate(&nx_cpu.session,&cpu);
    if (R_FAILED(rc) || cpu<baseline || actual!=target)
        nx_gpu_restore_locked(&restore,0);
    else stage="active";
    goto done;
close:
    clkrstCloseSession(&nx_gpu.session);
done:
    pthread_mutex_unlock(&nx_cpu.lock);
    log_line("[GPU-BOOST] stage=%s rc=%08x original_hz=%u target_hz=%u actual_hz=%u baseline_cpu=%u cpu=%u",
             stage,rc,original,target,actual,baseline,cpu);
    nx_gpu_log_restore(&restore);
}

static void nx_gpu_guard(void)
{
    struct nx_gpu_restore restore={0};
    u32 cpu=0, gpu=0, baseline;
    if (pthread_mutex_trylock(&nx_cpu.lock)) return;
    if (!nx_gpu.active) {
        pthread_mutex_unlock(&nx_cpu.lock);
        return;
    }
    baseline=nx_gpu.baseline;
    Result cpu_rc=clkrstGetClockRate(&nx_cpu.session,&cpu);
    Result gpu_rc=clkrstGetClockRate(&nx_gpu.session,&gpu);
    if (nx_gpu.rollback || R_FAILED(cpu_rc) || cpu<baseline || R_FAILED(gpu_rc) || gpu!=nx_gpu.target) {
        /* Do not raise a rate the system has already reduced below stock. */
        if (!R_FAILED(gpu_rc) && gpu && gpu<=nx_gpu.original) {
            clkrstCloseSession(&nx_gpu.session);
            nx_gpu.active=0;
        } else nx_gpu_restore_locked(&restore,0);
    } else {
        pthread_mutex_unlock(&nx_cpu.lock);
        return;
    }
    pthread_mutex_unlock(&nx_cpu.lock);
    log_line("[GPU-BOOST] fallback baseline_cpu=%u cpu=%u gpu=%u cpu_rc=%08x gpu_rc=%08x",
             baseline,cpu,gpu,cpu_rc,gpu_rc);
    nx_gpu_log_restore(&restore);
}

static void nx_cpu_stop(int report)
{
    u32 actual=0, original;
    Result rc=0, read_rc;
    pthread_mutex_lock(&nx_cpu.lock);
    nx_cpu.monitor_graphics=0;
    if (!nx_cpu.active) {
        pthread_mutex_unlock(&nx_cpu.lock);
        return;
    }
    struct nx_gpu_restore restore={0};
    if (nx_gpu.active) nx_gpu_restore_locked(&restore,1);
    original=nx_cpu.original;
    if (nx_cpu.changed) rc=clkrstSetClockRate(&nx_cpu.session,original);
    read_rc=clkrstGetClockRate(&nx_cpu.session,&actual);
    clkrstCloseSession(&nx_cpu.session);
    clkrstExit();
    nx_cpu.active=nx_cpu.changed=0;
    pthread_mutex_unlock(&nx_cpu.lock);
    if (report) nx_gpu_log_restore(&restore);
    if (report)
        log_line("[CPU-CLOCK] exit original_hz=%u actual_hz=%u restore_rc=%08x read_rc=%08x",
                 original,actual,rc,read_rc);
}

static void nx_cpu_atexit(void)
{
    nx_cpu_stop(0);
}

static void nx_cpu_start(int boost)
{
    const char *stage="init";
    u32 original=0, actual=0;
    Result rc, read_rc;
    pthread_mutex_lock(&nx_cpu.lock);
    if (nx_cpu.active) {
        pthread_mutex_unlock(&nx_cpu.lock);
        return;
    }
    rc=clkrstInitialize();
    if (R_FAILED(rc)) goto fail;
    stage="open";
    rc=clkrstOpenSession(&nx_cpu.session,PcvModuleId_CpuBus,3);
    if (R_FAILED(rc)) goto shutdown;
    stage="original";
    rc=clkrstGetClockRate(&nx_cpu.session,&original);
    if (R_FAILED(rc) || !original) goto close;
    stage="exit handler";
    if (atexit(nx_cpu_atexit)) goto close;
    nx_cpu.original=original;
    if (boost && original<NX_CPU_TARGET_HZ) {
        stage="set";
        rc=clkrstSetClockRate(&nx_cpu.session,NX_CPU_TARGET_HZ);
        if (R_FAILED(rc)) goto close;
        nx_cpu.changed=1;
    }
    nx_cpu.active=1;
    read_rc=clkrstGetClockRate(&nx_cpu.session,&actual);
    pthread_mutex_unlock(&nx_cpu.lock);
    log_line("[CPU-CLOCK] original_hz=%u target_hz=%u requested=%u actual_hz=%u read_rc=%08x",
             original,boost ? NX_CPU_TARGET_HZ : original,(unsigned)(boost && original<NX_CPU_TARGET_HZ),actual,read_rc);
    return;
close:
    clkrstCloseSession(&nx_cpu.session);
shutdown:
    clkrstExit();
fail:
    pthread_mutex_unlock(&nx_cpu.lock);
    log_line("[CPU-CLOCK] skipped stage=%s rc=%08x original_hz=%u",stage,rc,original);
}

static void nx_cpu_report(void)
{
    u32 actual=0;
    if (pthread_mutex_trylock(&nx_cpu.lock)) return;
    if (!nx_cpu.active) {
        pthread_mutex_unlock(&nx_cpu.lock);
        return;
    }
    Result rc=clkrstGetClockRate(&nx_cpu.session,&actual);
    pthread_mutex_unlock(&nx_cpu.lock);
    log_line("[CPU-CLOCK] actual_hz=%u read_rc=%08x",actual,rc);
}

/* Match Moonlight's module IDs. Memory remains read-only. */
static void nx_graphics_report(int startup)
{
    struct reading { u32 hz, min, max; Result rc, list_rc; int count; } r[2] = {0};
    if (startup) pthread_mutex_lock(&nx_cpu.lock);
    else if (pthread_mutex_trylock(&nx_cpu.lock)) return;
    if (!startup && !nx_cpu.monitor_graphics) {
        pthread_mutex_unlock(&nx_cpu.lock);
        return;
    }
    int init = !nx_cpu.active;
    Result rc = init ? clkrstInitialize() : 0;
    if (R_FAILED(rc)) {
        pthread_mutex_unlock(&nx_cpu.lock);
        log_line("[GPU-CLOCK] init_rc=%08x",rc);
        return;
    }
    for (int i=0; i<2; ++i) {
        ClkrstSession session;
        r[i].rc=clkrstOpenSession(&session,i ? PcvModuleId_EMC : PcvModuleId_GPU,3);
        if (R_FAILED(r[i].rc)) continue;
        r[i].rc=clkrstGetClockRate(&session,&r[i].hz);
        if (startup) {
            u32 rates[64]={0};
            s32 total=0;
            PcvClockRatesListType type=PcvClockRatesListType_Invalid;
            r[i].list_rc=clkrstGetPossibleClockRates(&session,rates,64,&type,&total);
            if (!R_FAILED(r[i].list_rc) && (type==PcvClockRatesListType_Discrete || type==PcvClockRatesListType_Range)) {
                for (int j=0; j<total && j<64; ++j) {
                    if (!rates[j]) continue;
                    if (!r[i].count || rates[j]<r[i].min) r[i].min=rates[j];
                    if (rates[j]>r[i].max) r[i].max=rates[j];
                    ++r[i].count;
                }
            }
        }
        clkrstCloseSession(&session);
    }
    if (init) clkrstExit();
    nx_cpu.monitor_graphics=!R_FAILED(r[0].rc) || !R_FAILED(r[1].rc);
    pthread_mutex_unlock(&nx_cpu.lock);
    for (int i=0; i<2; ++i) {
        const char *name=i ? "emc" : "gpu";
        log_line("[GPU-CLOCK] module=%s hz=%u read_rc=%08x",name,r[i].hz,r[i].rc);
        if (startup && !R_FAILED(r[i].rc))
            log_line("[GPU-CLOCK] module=%s rate_entries=%d min_hz=%u max_hz=%u list_rc=%08x",
                     name,r[i].count,r[i].min,r[i].max,r[i].list_rc);
    }
}

/* Default to the game clock profile. A GPU request requires both the
 * CPU profile and a running guard to detect a system rate change. */
static void nx_clocks_start(const struct wine_nx_config *config, int have_guard)
{
    int cpu = wine_nx_config_bool(config,"switch2-cpu-boost",1);
    int gpu = cpu && have_guard && wine_nx_config_bool(config,"switch2-gpu-boost",1);
    log_line("[CLOCKS] cpu_boost=%d gpu_boost=%d",cpu,gpu);
    nx_cpu_start(cpu);
    if (gpu) nx_gpu_start();
    nx_graphics_report(1);
}
