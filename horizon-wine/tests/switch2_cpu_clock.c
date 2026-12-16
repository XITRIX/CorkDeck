/* Host fixture for the game-scoped clock request. */
#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
typedef unsigned u32, Result;
typedef int s32;
typedef enum { PcvClockRatesListType_Invalid, PcvClockRatesListType_Discrete, PcvClockRatesListType_Range } PcvClockRatesListType;
#define PcvModuleId_GPU 43
#define PcvModuleId_EMC 44
static unsigned reads[2], lists, gpu_hz=900000000, gpu_sets, scenario;
typedef struct { int open; } ClkrstSession;
#define PcvModuleId_CpuBus 42
#define R_FAILED(x) ((x)!=0)
#define log_line(...) do { printf(__VA_ARGS__); puts(""); } while(0)
static unsigned fail, hz, sets, sessions, refs, read_count;
static void (*cleanup)(void);
static int register_cleanup(void (*fn)(void)) { cleanup=fn; return fail==4; }
#define atexit register_cleanup
static Result clkrstInitialize(void) { if(fail==1) return 1; refs++; return 0; }
static Result clkrstOpenSession(ClkrstSession *s,unsigned id,unsigned arg)
{
    assert(refs==1 && id>=42 && id<=44 && arg==3);
    if(fail==2) return 2;
    sessions++; s->open=id; return 0;
}
static Result clkrstGetClockRate(ClkrstSession *s,u32 *out)
{
    assert(s->open);
    if(s->open!=42) { reads[s->open-43]++; *out=s->open==43?gpu_hz:2133000000; return fail==3?3:0; }
    read_count++;
    if (fail==3 || (fail==6 && read_count==2)) return fail;
    *out=hz; return 0;
}
static Result clkrstSetClockRate(ClkrstSession *s,u32 rate)
{
    if (s->open==43) {
        gpu_sets++;
        if (scenario==3 && rate==1389750000) return 7;
        if (scenario==5 && rate==561000000 && gpu_sets==2) return 8;
        gpu_hz=rate;
        if (scenario==1 && rate==1389750000) hz=1100800000;
        return 0;
    }
    assert(s->open==42); sets++;
    if(fail==5) return 5;
    hz=rate; return 0;
}
static Result clkrstGetPossibleClockRates(ClkrstSession *s,u32 *rates,int cap,PcvClockRatesListType *type,s32 *count)
{
    assert(s->open>42 && cap==64); lists++;
    if (scenario) {
        *type=PcvClockRatesListType_Range; *count=2;
        rates[0]=306000000; rates[1]=scenario==6?1020000000:1389750000;
        if (scenario==7) *count=65;
        if (scenario==8) { *type=PcvClockRatesListType_Discrete; rates[1]=918000000; }
        return 0;
    }
    rates[0]=900000000; rates[1]=100000000;
    *type=PcvClockRatesListType_Discrete; *count=s->open==43?70:-1;
    return 0;
}
static void clkrstCloseSession(ClkrstSession *s) { assert(s->open); s->open=0; sessions--; }
static void clkrstExit(void) { assert(refs==1 && !sessions); refs--; }
#include "../source/switch2_cpu_clock.h"

int main(void)
{
    for(fail=0;fail<=6;fail++){
        sets=read_count=0; hz=1100000000;
        nx_cpu_start(1);
        if (!fail || fail==6) {
            assert(hz==1700000000 && sets==1);
            nx_cpu_start(1);
            nx_cpu_report();
            assert(sets==1);
            if(fail==6) cleanup();
        }
        nx_cpu_stop(1);
        nx_cpu_stop(1);
        assert(!refs && !sessions && hz==1100000000);
        assert(sets==((!fail || fail==6)?2:fail==5?1:0));
    }
    fail=sets=0;
    u32 rates[]={0,1700000000,1800000000};
    for(unsigned i=0;i<3;i++){
        hz=rates[i]; nx_cpu_start(1); nx_cpu_report(); nx_cpu_stop(1);
        assert(hz==rates[i] && !sets && !refs && !sessions);
    }
    for(fail=0;fail<=3;fail++) {
        nx_graphics_report(1); nx_graphics_report(0); nx_cpu_stop(0);
        assert(!sets && !refs && !sessions);
    }
    assert(reads[0]==3 && reads[1]==3 && lists==4);
    fail=0; hz=1100000000;
    nx_cpu_start(1); nx_graphics_report(1); nx_graphics_report(0);
    assert(refs==1 && sessions==1 && sets==1);
    nx_cpu_stop(1); nx_graphics_report(0);
    assert(reads[0]==5 && reads[1]==5 && lists==6 && !refs && !sessions && sets==2);
    for (scenario=1;scenario<=10;scenario++) {
        hz=1100800000; gpu_hz=561000000; gpu_sets=0;
        nx_gpu_start(); assert(!gpu_sets);
        nx_cpu_start(1); hz=1689600000;
        if (scenario==9) hz=1100800000;
        nx_gpu_start();
        if (scenario==1 || scenario==3 || scenario==7 || scenario==9) {
            assert(!nx_gpu.active && gpu_hz==561000000);
            if (scenario==7 || scenario==9) assert(!gpu_sets);
        } else {
            assert(nx_gpu.active && gpu_sets==1);
            assert(gpu_hz==(scenario==6?1020000000:scenario==8?918000000:1389750000));
            nx_gpu_guard(); assert(gpu_sets==1);
            if (scenario==2 || scenario==5) hz=1100800000;
            if (scenario==4) fail=3;
            if (scenario==10) gpu_hz=510000000;
            nx_gpu_guard(); fail=0;
            if (scenario==5 || scenario==4) assert(nx_gpu.rollback);
            nx_gpu_guard();
            if (scenario==2 || scenario==4 || scenario==5)
                assert(!nx_gpu.active && gpu_hz==561000000);
            if (scenario==10) assert(gpu_hz==510000000 && gpu_sets==1);
        }
        nx_cpu_stop(1); nx_gpu_guard();
        assert(!refs && !sessions && !nx_gpu.active && hz==1100800000);
        assert(gpu_hz==(scenario==10?510000000:561000000));
    }
    /* Both boosts default on. Explicit opt-outs and the guard still win. */
    const struct { const char *json; int cpu, gpu; } profiles[] = {
        {"{}",1,1},
        {"{\"switch2-gpu-boost\":false}",1,0},
        {"{\"switch2-cpu-boost\":false}",0,0},
        {"{\"switch2-cpu-boost\":false,\"switch2-gpu-boost\":true}",0,0},
        {"{\"switch2-cpu-boost\":null,\"switch2-gpu-boost\":true}",1,1},
        {"{\"switch2-cpu-boost\":true,\"switch2-gpu-boost\":true}",1,1}
    };
    for (unsigned i=0;i<sizeof(profiles)/sizeof(profiles[0]);i++) for (int guard=0;guard<=1;guard++) {
        struct wine_nx_config config = {0};
        assert(wine_nx_config_parse(&config,profiles[i].json));
        fail=sets=gpu_sets=0; scenario=2; hz=1100800000; gpu_hz=561000000;
        nx_clocks_start(&config,guard);
        assert(sets==(unsigned)profiles[i].cpu && gpu_sets==(profiles[i].gpu && guard));
        if (!profiles[i].cpu) { hz=1020000000; gpu_hz=510000000; }
        nx_cpu_report(); nx_gpu_guard(); nx_graphics_report(0);
        nx_cpu_stop(1);
        assert(!refs && !sessions && !nx_gpu.active);
        if (!profiles[i].cpu) assert(!sets && !gpu_sets && hz==1020000000 && gpu_hz==510000000);
        else assert(hz==1100800000 && gpu_hz==561000000);
    }
    puts("CPU and graphics clock lifecycle passed");
}
