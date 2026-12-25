"""Run the Switch 2 recorder against mock clocks, stacks and applet hooks."""
from pathlib import Path
import tempfile
import subprocess
import runpy

root = Path(__file__).resolve().parents[1]
receiver = runpy.run_path(str(root / 'tools/crash_receiver.py'))
src = root / 'source/diagnostics'
perf = (root.parent / 'dlls/winevulkan/nx_performance.h').read_text()
begin = perf.index('#define NX_GPU_BEGIN(op, detail) static')
gpu_macros = perf[begin:perf.index('#else',begin)]
thunks = (root.parent / 'dlls/winevulkan/vulkan_thunks.c').read_text()
for suffix in ('','KHR'):
    assert thunks.count('NX_GPU_END(vkWaitSemaphores' + suffix + ', params->result);\n'
                        '    NX_GPU_WAITED(pWaitInfo_host, params->result);\n'
                        '    free_conversion_context(ctx);') == 2
code = (src / 'crash_recorder.c').read_text().split('#define TERMINAL')[0]
code = code.replace('#include <switch.h>', '').replace('__asm__ volatile("mov %0, sp" : "=r"(sp_))', 'sp_ = 0')
fixture = r'''
#include <stdint.h>
#include <stdbool.h>
#include <assert.h>
#include <pthread.h>
typedef unsigned int u32;
typedef struct { uint64_t addr,size; int perm; } MemoryInfo;
typedef int AppletHookType, AppletHookCookie;
#define AppletHookType_OnExitRequest 1
#define Perm_R 1
#define R_SUCCEEDED(x) (!(x))
#define armTicksToNs(t) (t)
static uint64_t now = 1, stack[4] __attribute__((aligned(16)));
static uint64_t armGetSystemTick(void) { return now; }
static unsigned handle_now=12;
static unsigned threadGetCurHandle(void) { return handle_now; }
static void svcSleepThread(int delay) { now += delay; }
static int svcQueryMemory(MemoryInfo *m,u32 *page,uint64_t addr) {
    (void)page;
    if (addr==0x1b440000 || addr==0x1b44ffff) {
        *m = (MemoryInfo){addr & ~(uintptr_t)4095,4096,addr==0x1b440000 ? 3 : 1};
        return 0;
    }
    *m = (MemoryInfo){(uintptr_t)stack,sizeof(stack),1}; return 0;
}
static void appletHook(int *c, void (*fn)(int,void *), void *p) { (void)c;(void)fn;(void)p; }
static void appletUnhook(int *c) { (void)c; }
''' + code + gpu_macros + r'''
#define wine_nx_vk_boot_trace_enabled() 0
#define nx_vk_checkpoint_needed(op,serial) ((void)(serial),0)
#define wine_nx_vk_checkpoint(...) ((void)0)
#define VK_SUCCESS 0
#define VK_SEMAPHORE_WAIT_ANY_BIT 1
int wine_nx_fex_active = 1;
unsigned wine_nx_saved_worker_context(unsigned *eip, unsigned *esp) {
    *eip=0x123456; *esp=0x109000; return 72;
}
unsigned long long wine_nx_vk_live_bytes(void) { return 123456; }
static void emit(const char *line) { puts(line); }
static void *worker_invalidation(void *unused) {
    (void)unused;
    assert(nx_crash_managed_invalidate(0x5000));
    return NULL;
}
int main(int argc, char **argv) {
    nx_crash_start();
    if (argc > 1 && !strcmp(argv[1],"ec-wait")) {
        nx_crash_fex_start();
        handle_now=13;
        nx_crash_image("Example.exe",0x140000000,0x20000);
        assert(nx_crash_ec_worker_start(148,0x140012340));
        nx_crash_ec_wait(148,"early",42);
        assert(!atomic_load(&ec_first_wait));
        nx_crash_fex_compile(0x140012340,0x9876,0);
        nx_crash_ec_wait(7,"wrong",42);
        assert(!atomic_load(&ec_first_wait));
        uint64_t first=now;
        for (int i=0;i<10;i++,now++) nx_crash_ec_wait(148,"queued",42);
        assert(ec_queued==4 && atomic_load(&ec_first_wait)==first);
        assert(!ec_launch_interval(now));
        handle_now=12;
        ec_entry=ec_tid=ec_calls=ec_blocks=0;
        assert(ec_launch_interval(now));
        for (int i=0;i<EC_LAUNCH_CALLS;i++) {
            assert(nx_crash_sys_enter(0x18,0x444));
            nx_crash_ec_file(0x06,1,4096);
            nx_crash_managed_read(0x112,0x100000001,4096,1024,0);
            nx_crash_sys_leave(0x18,0x444,0);
            now+=600000;
            nx_crash_fex_compile(0x140000000+i,0x8000,0);
        }
        assert(launch_calls==64 && launch_blocks==48);
        nx_crash_sys_leave(0x20,0x444,0); // Unpaired sample after the last result.
        assert(launch_files==12 && launch_reads==8 && launch_results==64);
        atomic_store(&display_count,1);
        assert(!ec_launch_interval(now));
        atomic_store(&display_count,0);
        assert(!ec_launch_interval(first+500000000));
        nx_crash_stop();
        nx_crash_drain(NULL);
        return 0;
    }
    if (argc > 1 && !strcmp(argv[1],"ec-continue")) {
        nx_crash_fex_start();
        for (int i=0;i<32;i++) nx_crash_wine_continue(0x700000,0x200000,0x400007,0);
        nx_crash_drain(NULL);
        handle_now=13;
        nx_crash_image("Example.exe",0x140000000,0x20000);
        assert(nx_crash_ec_worker_start(148,0x140012340));
        nx_crash_fex_compile(0x140012340,0x9876,0);
        ec_calls=0;
        nx_crash_wine_continue(0x140012600,0x100000,0x400007,2);
        assert(ec_calls==8 && ec_continues==1);
        assert(nx_crash_sys_enter(4,0x444));
        nx_crash_sys_leave(4,0x444,0x102);
        assert(ec_waits==3);
        nx_crash_wine_continue(0x140012610,0x100000,0x400007,1);
        nx_crash_wine_continue(0x140012620,0x100000,0x400007,0);
        assert(!ec_continues);
        nx_crash_drain(emit);
        handle_now=12;
        ec_calls=ec_tid=0;
        if (nx_crash_sys_enter(0x31,0x555)) nx_crash_sys_leave(0x31,0x555,0);
        for (int i=0;i<16;i++) {
            assert(nx_crash_sys_enter(0x55,0x666));
            nx_crash_sys_leave(0x55,0x666,0xc0000034);
        }
        assert(!nx_crash_sys_enter(0x55,0x666));
        nx_crash_drain(emit);
        nx_crash_stop();
        nx_crash_drain(NULL);
        return 0;
    }
    if (argc > 1 && !strcmp(argv[1],"early-alloc")) {
        nx_crash_fex_start();
        nx_crash_managed_alloc(0,0x1b440000,0x10000,0x3000,4,0);
        nx_crash_managed_alloc(0,0x20000,0x2000,0x3000,4,0);
        now+=25000000ULL;
        nx_crash_managed_alloc(UINTPTR_MAX,0,1,0x2000,1,0xc000000du);
        handle_now=13;
        nx_crash_image("Example.exe",0x140000000,0x20000);
        assert(nx_crash_ec_worker_start(144,0x140012340));
        nx_crash_fex_compile(0x140012340,0x9876,0);
        for (int i=0;i<9;i++) nx_crash_managed_alloc(0,0x20000,0x2000,0x3000,4,0);
        assert(!ec_allocs);
        atomic_store(&display_count,1);
        handle_now=12;
        now+=25000000ULL;
        nx_crash_managed_alloc(0,0x20000,0x2000,0x3000,4,0);
        nx_crash_drain(emit);
        nx_crash_stop();
        nx_crash_drain(NULL);
        return 0;
    }
    if (argc > 1 && !strcmp(argv[1],"ec-worker")) {
        nx_crash_fex_start();
        now+=13000000000ULL;
        assert(!nx_crash_sys_enter(0x18,0x444) && !nx_fex_sampling);
        nx_crash_image("Example.exe",0x140000000,0x20000);
        assert(nx_crash_ec_worker_start(148,0x140012340) && nx_fex_sampling);
        assert(ec_tid==148 && ec_calls==4 && !ec_translated);
        /* Loader calls seen before an ARM64EC executable worker's entry. */
        const unsigned before_entry[] = {0x6b,0x18,0x18,0x3c,0x18};
        for (int i=0;i<5;i++)
            if (nx_crash_sys_enter(before_entry[i],0x444))
                nx_crash_sys_leave(before_entry[i],0x444,0);
        assert(!ec_calls && !ec_translated);
        now+=13000000000ULL;
        assert(!nx_crash_sys_enter(0x18,0x444) && !nx_fex_sampling);
        nx_crash_fex_compile(0x140012340,0x9876,0);
        assert(ec_translated && nx_fex_sampling && ec_calls==8 && ec_blocks==12);
        for (unsigned i=0;i<12;i++)
            nx_crash_fex_compile(0x140012340+i,0x9876,0);
        assert(!ec_blocks && ec_calls==8);
        for (unsigned i=0;i<8;i++) {
            assert(nx_crash_sys_enter(0x18,0x444));
            nx_crash_sys_leave(0x18,0x444,0);
        }
        assert(!ec_calls);
        nx_crash_fex_compile(0x140012340,0x9876,0);
        assert(!ec_calls && !ec_blocks);
        assert(nx_crash_sys_enter(0x8b,0x444));
        nx_crash_sys_leave(0x8b,0x444,0);
        nx_crash_managed_alloc(0x8f2c8000,0,0x3000,0x3000,4,0xc0000018u);
        now+=10000;
        nx_crash_managed_alloc(0,0x90000000,0x3000,0x3000,4,0);
        nx_crash_managed_alloc(0x81000000,0,0x3000,0x3000,4,0xc0000018u);
        now+=101000000ULL;
        nx_crash_managed_alloc(0,0x91000000,0x3000,0x3000,4,0);
        nx_crash_drain(emit);
        now+=13000000000ULL;
        assert(!nx_crash_sys_enter(0x18,0x444) && !nx_fex_sampling);
        assert(nx_crash_ec_worker_start(152,0x150000000) && !nx_fex_sampling);
        assert(!ec_calls && ec_tid==152);
        atomic_store(&display_count,1);
        assert(!nx_crash_ec_worker_start(148,0x140012340));
        nx_crash_managed_alloc(0x81000000,0,0x3000,0x3000,4,0xc0000018u);
        assert(!pending_conflict);
        atomic_store(&display_count,0);
        now+=60000000000ULL;
        assert(!nx_crash_ec_worker_start(148,0x140012340));
        nx_crash_stop();
        nx_crash_drain(NULL);
        return 0;
    }
    if (argc > 1 && !strcmp(argv[1],"late-vm")) {
        now += 4740000000000ULL;
        atomic_store(&recent_lines,RECENT_LINES);
        nx_crash_vm_failure(0x1e,0xc000001a,4);
        for (int i=0;i<1000;i++) nx_crash_vm_failure(0x18,0xc0000018,136);
        nx_crash_vm_failure(0x31,0xc0000001,12);
        nx_crash_drain(NULL);
        nx_crash_vm_failure(0x104,0xc0000019,0x34567);
        nx_crash_drain(NULL);
        assert(vm_errors[3].sent == 0);
        now += 1000000000ULL;
        nx_crash_drain(NULL);
        nx_crash_drain(NULL);
        nx_crash_stop();
        nx_crash_drain(NULL);
        return 0;
    }
    if (argc > 1 && !strcmp(argv[1],"gpu-timeline")) {
        unsigned long long nx_tick=1;
        struct {
            unsigned flags, semaphoreCount;
            uintptr_t pSemaphores[2];
            uint64_t pValues[2];
        } info = {0,2,{100,200},{73,12}};
        nx_gpu_timeline_create(100);
        nx_gpu_timeline_create(200);
        nx_gpu_timeline_submit(100,75,0);
        nx_gpu_timeline_submit(200,13,1);
        nx_gpu_timeline_submit(300,88,0); /* untracked semaphore */
        NX_GPU_WAITED(info,2); /* timeout */
        info.flags=VK_SEMAPHORE_WAIT_ANY_BIT;
        NX_GPU_WAITED(info,VK_SUCCESS);
        nx_crash_drain(emit);
        info.flags=0;
        NX_GPU_WAITED(info,VK_SUCCESS);
        nx_gpu_timeline_wait(100,65); /* concurrent older wait returned later */
        nx_crash_drain(emit);
        nx_gpu_timeline_destroy(100);
        nx_gpu_timeline_create(100);
        nx_gpu_timeline_submit(100,1,1);
        nx_crash_drain(emit);
        nx_crash_drain(emit);
        nx_crash_stop();
        return 0;
    }
    if (argc > 1 && !strcmp(argv[1],"gpu-gameplay")) {
        atomic_store(&display_count,5395);
        now += 171752000000ULL;
        assert(!nx_gpu_detail_active());
        {
            NX_GPU_BEGIN(vkWaitSemaphores,UINT64_MAX);
            now += 27055000ULL;
            NX_GPU_END(vkWaitSemaphores,0);
            NX_GPU_COMPLETE(vkWaitSemaphores);
        }
        {
            NX_GPU_BEGIN(vkEndCommandBuffer,0);
            NX_GPU_END(vkEndCommandBuffer,0);
            NX_GPU_COMPLETE(vkEndCommandBuffer);
        }
        {
            NX_GPU_BEGIN(vkCreateGraphicsPipelines,3);
            NX_GPU_END(vkCreateGraphicsPipelines,0);
            NX_GPU_COMPLETE(vkCreateGraphicsPipelines);
        }
        nx_crash_drain(emit);
        nx_crash_stop();
        {
            NX_GPU_BEGIN(vkWaitSemaphores,1);
            NX_GPU_END(vkWaitSemaphores,0);
            NX_GPU_COMPLETE(vkWaitSemaphores);
            assert(!nx_tick && atomic_load(&gpu[NX_GPU_vkWaitSemaphores].entered)==1);
        }
        return 0;
    }
    if (argc > 1 && !strcmp(argv[1],"slow-frame")) {
        for (int i=0;i<129;i++) nx_gpu_end(NX_GPU_vkQueuePresentKHR,now,0);
        now += 149999999ULL;
        nx_gpu_end(NX_GPU_vkQueuePresentKHR,now,0);
        assert(!nx_gpu_detail_active());
        now += 268198000ULL;
        nx_gpu_end(NX_GPU_vkQueuePresentKHR,now,0);
        assert(nx_gpu_detail_active() && !rapid_capture(now));
        now += 4999999999ULL;
        assert(nx_gpu_detail_active());
        ++now;
        assert(!nx_gpu_detail_active());
        nx_gpu_end(NX_GPU_vkQueuePresentKHR,now,0);
        now += 250000000ULL;
        nx_gpu_end(NX_GPU_vkQueuePresentKHR,now,0);
        assert(!nx_gpu_detail_active());
        now += 20000000000ULL;
        nx_gpu_end(NX_GPU_vkQueuePresentKHR,now,0);
        assert(!nx_gpu_detail_active());
        now += 150000000ULL;
        nx_gpu_end(NX_GPU_vkQueuePresentKHR,now,0);
        assert(nx_gpu_detail_active());
        nx_crash_stop();
        nx_crash_start();
        assert(!nx_gpu_detail_active());
        return 0;
    }
    if (argc > 1 && !strcmp(argv[1],"gpu-startup")) {
        assert(!nx_gpu_detail_active());
        now += 90000000000ULL;
        assert(nx_crash_vk_enter(0,0x100) && nx_gpu_detail_active());
        now += 9999999999ULL;
        assert(nx_crash_vk_enter(9,0x200) && nx_gpu_detail_active());
        ++now;
        assert(!nx_gpu_detail_active());
        nx_crash_fex_start();
        for (int i=0;i<65;i++) nx_gpu_end(NX_GPU_vkQueuePresentKHR,now,0);
        now += 4000000000ULL;
        assert(nx_gpu_detail_active() && rapid_capture(now));
        assert(!nx_crash_sys_enter(0x31,0x444));
        assert(!nx_crash_sys_enter(0x105,0x444));
        assert(!nx_crash_sys_enter(0x67,0x444));
        assert(nx_crash_sys_enter(0x06,0x444));
        nx_crash_sys_leave(0x06,0x444,0);
        nx_crash_drain(NULL);
        assert(last_flush==now);
        now += 100000000ULL;
        nx_crash_sys_leave(0x06,0x444,0);
        nx_crash_drain(NULL);
        assert(last_flush==now);
        now += 5900000000ULL;
        assert(!nx_gpu_detail_active() && !rapid_capture(now));
        nx_crash_stop();
        nx_crash_start();
        for (int i=0;i<128;i++) nx_gpu_end(NX_GPU_vkQueuePresentKHR,now,0);
        assert(nx_gpu_detail_active());
        nx_gpu_end(NX_GPU_vkQueuePresentKHR,now,0);
        assert(!nx_gpu_detail_active());
        return 0;
    }
    if (argc > 1 && !strcmp(argv[1],"saturated")) {
        for (int i=0; i<FIRST_FAULT; ++i) atomic_store(&ring[i].state,WRITING);
        nx_crash_exception(0x321,0x678,0,0,0,0x55);
        assert(atomic_load(&ring[FIRST_FAULT].state)==READY && ring[FIRST_FAULT].pc==0x321);
        nx_crash_drain(emit);
        return 0;
    }
    if (argc > 1) {
        nx_crash_fex_start();
        nx_crash_image("fixed.exe",0xdfa0000,0x5000);
        nx_crash_guest_image(0x400000,0x5000);
        nx_crash_execution(99,4,0xabc,0x345,0x666,0x401000,1,0xf18f888,0x1234ffe0);
        nx_crash_worker_execution(100,8,0xbbb,0x111,0x888,0x402000,1,0x1069ce58,0xff8e1000);
        now += 5000000ULL;
        nx_crash_worker_execution(100,8,0xbad,0,0,0,0,0,0);
        nx_crash_worker_execution(100,8,0xccc,0,0,0x403000,1,0x1069ce30,0xff8e1010);
        nx_crash_worker_execution(101,12,0xbad,0,0,0x404000,1,0,0);
        nx_crash_fex_compile(0x405000,0x111,0);
        nx_crash_fex_compile(0x401000,0x222,0);
        nx_crash_fex_compile(0x401001,0x333,0);
        assert(nx_crash_sys_enter(0x28,0x123));
        nx_crash_sys_leave(0x28,0x123,0);
        assert(nx_crash_sys_enter(0x51,0x124));
        nx_crash_sys_leave(0x51,0x124,0);
        nx_crash_drain(emit);
        const unsigned calls[] = {0x8b, 0x52, 0xfb, 0x9d, 0xe4, 0x52};
        for (unsigned i=0; i<sizeof(calls)/sizeof(*calls); ++i) {
            assert(nx_crash_sys_enter(calls[i],0x125));
            nx_crash_sys_leave(calls[i],0x125,0);
        }
        nx_crash_drain(emit);
        atomic_store(&display_count,1);
        assert(nx_crash_sys_enter(0x31,0x111));
        assert(!nx_crash_sys_enter(0x31,0x111));
        assert(nx_crash_sys_enter(0x06,0x111));
        nx_crash_stop();
        return 0;
    }
    nx_crash_execution(99,4,0xdead,0,0,0,0,0,0);
    nx_crash_fex_start();
    nx_crash_execution(99,4,0xabc,0x345,0x666,0x140012345,1,0,0);
    nx_crash_worker_execution(100,8,0xbbb,0x111,0x888,0x140012346,1,0,0);
    nx_crash_worker_execution(100,8,0xbad,0,0,0,0,0,0);
    nx_crash_execution(99,4,0xdef,0,0,0,0,0,0);
    assert(nx_fex_sampling && nx_crash_sys_enter(0x123,0x444));
    nx_crash_sys_leave(0x123,0x444,0xc0000005);
    assert(!nx_crash_sys_enter(0x124,0x444));
    nx_crash_unix_call("opengl32.dll",12,0x678);
    nx_crash_unix_call("opengl32.dll",13,0xabc);
    assert(sample_interval(now)==20000000ULL);
    nx_crash_sample(0x140006b98);
    nx_crash_sample(0x140006b99);
    assert(nx_crash_pending());
    assert(sample_interval(now+3000000000ULL)==100000000ULL);
    nx_crash_progress(4,0x1400888d5,0x7ffc01234,0x1234,98,0);
    nx_crash_progress(4,0x1400888d6,0x7ffc01238,0x1238,99,0);
    now+=2000000000ULL;
    nx_crash_progress(4,0x1400888d7,0x1400888d9,0x1240,1000000,1);
    images[0].address=0x140000000;
    images[0].size=0x10000;
    images[0].name="test.exe";
    atomic_store(&images[0].ready,true);
    nx_crash_fex_compile(0x140000001,0x444,0);
    last_sample=now;
    nx_crash_fex_compile(0x140000002,0x445,0);
    assert(nx_crash_sys_enter(0xd5,0x111));
    assert(!nx_crash_sys_enter(0xd5,0x111));
    nx_crash_drain(emit);
    now+=4000000000ULL;
    nx_crash_worker_execution(100,8,0xbad,0,0,0,0,0,0);
    assert(nx_crash_sys_enter(0x125,0x444));
    nx_crash_sys_leave(0x125,0x444,0);
    now+=50000000ULL;
    assert(!nx_crash_sys_enter(0x125,0x444));
    now+=50000000ULL;
    assert(nx_crash_pending());
    nx_crash_drain(emit);
    for (int i=0; i<NORMAL+1; i++) { now+=2000000000ULL; nx_crash_sample(i); }
    assert(atomic_load(&dropped)==1);
    stack[0]=(uintptr_t)&stack[2]; stack[1]=0x1234;
    stack[2]=(uintptr_t)&stack[0]; stack[3]=0x5678;
    assert(!nx_crash_sys_enter(0x125,0x444) && !nx_fex_sampling);
    assert(nx_crash_sys_enter(0x2c,0x444));
    assert(!nx_crash_sys_enter(0x2c,0x444));
    nx_crash_exception(0x123,0x444,(uintptr_t)stack,(uintptr_t)stack,0x66,0x77);
    nx_crash_worker(128,0);
    applet_event(1,NULL);
    assert(nx_crash_pending());
    nx_crash_drain(emit);
    assert(!nx_crash_pending());
    uint64_t tick=nx_gpu_begin(NX_GPU_vkQueueSubmit2,2);
    assert(nx_crash_pending());
    nx_crash_drain(emit);
    now+=140000;
    nx_gpu_end(NX_GPU_vkQueueSubmit2,tick,-4);
    nx_crash_drain(emit);
    nx_gpu_complete(NX_GPU_vkQueueSubmit2);
    nx_gpu_end(NX_GPU_vkAllocateMemory,nx_gpu_begin(NX_GPU_vkAllocateMemory,16777216),-2);
    nx_gpu_complete(NX_GPU_vkAllocateMemory);
    nx_gpu_end(NX_GPU_vkCreateGraphicsPipelines,nx_gpu_begin(NX_GPU_vkCreateGraphicsPipelines,3),1000297000);
    nx_gpu_complete(NX_GPU_vkCreateGraphicsPipelines);
    nx_gpu_end(NX_GPU_vkCreateShaderModule,nx_gpu_begin(NX_GPU_vkCreateShaderModule,512),0);
    nx_gpu_complete(NX_GPU_vkCreateShaderModule);
    nx_crash_drain(emit);
    /* After startup, active samples continue at a bounded rate. */
    nx_crash_execution(99,4,0xf00,0,0,0,0,0,0);
    nx_crash_worker_execution(100,8,0xf01,0,0,0,0,0,0);
    nx_crash_execution(99,4,0xbad,0,0,0,0,0,0);
    nx_crash_worker_execution(101,12,0xbad,0,0,0,0,0,0);
    nx_crash_drain(emit);
    assert(!nx_crash_movie_active());
    nx_crash_movie_read();
    assert(nx_crash_movie_active() && !nx_fex_sampling);
    now+=20000000ULL;
    nx_crash_execution(99,4,0xf02,0,0,0,0,0,0);
    nx_crash_worker_execution(100,8,0xbad,0,0,0,0,0,0);
    now+=40000000ULL;
    nx_crash_worker_execution(100,8,0xf03,0,0,0,0,0,0);
    nx_crash_drain(emit);
    now+=3000000000ULL;
    assert(!nx_crash_movie_active() && !nx_fex_sampling);
    nx_crash_startup_delay(9000);
    nx_crash_fex_start();
    assert(atomic_load(&fex_window)==21000000000ULL);
    nx_crash_fex_start();
    assert(atomic_load(&fex_window)==12000000000ULL);
    nx_crash_worker(100,0);
    nx_crash_stop();
    nx_crash_drain(NULL);
    assert(!output);
    nx_crash_start();
    nx_crash_managed_gc("Mono: GC_MINOR: (Nursery full)");
    assert(!atomic_load(&gc_tick));
    unsigned quiet=atomic_load(&sequence);
    nx_crash_managed_read(0x24,0x3100,32,32,0);
    assert(atomic_load(&sequence)==quiet);
    nx_crash_managed_start();
    unsigned gc_base=atomic_load(&sequence);
    nx_crash_managed_gc("Mono: GC_MAJOR_SWEEP: major size: 2912K");
    assert(atomic_load(&sequence)==gc_base);
    nx_crash_managed_gc("Mono: GC_MAJOR: (user request)");
    assert(!strcmp(ring[gc_base%NORMAL].event,"gc_major"));
    nx_crash_managed_gc("Mono: GC_MINOR: (Nursery full)");
    assert(!strcmp(ring[(gc_base+1)%NORMAL].event,"gc_minor"));
    now+=2300000ULL;
    nx_crash_sys_leave(0x06,0x444,0xc0000005);
    nx_crash_sys_leave(0x06,0x444,0);
    nx_crash_sys_leave(0x06,0x444,0);
    assert(atomic_load(&sequence)==gc_base+6);
    assert(!strcmp(ring[(gc_base+4)%NORMAL].event,"gc_read"));
    assert(ring[(gc_base+4)%NORMAL].code==2300);
    nx_crash_drain(NULL);
    unsigned io_base=atomic_load(&sequence);
    for (unsigned i=0;i<8;i++) nx_crash_managed_read(0x24,0x3100,32,32,0);
    assert(atomic_load(&sequence)==io_base+5);
    nx_crash_managed_read(0x24,0x3100,32,12,0);
    nx_crash_managed_read(0x24,0x3100,32,0,0xc0000011);
    assert(atomic_load(&sequence)==io_base+7);
    nx_crash_drain(emit);
    now+=1000000000ULL;
    nx_crash_managed_read(0x24,0x3100,32,0,0xc0000011);
    assert(atomic_load(&sequence)==io_base+7);
    nx_crash_managed_gc("Mono: GC_MINOR: (Nursery full)");
    nx_crash_managed_read(0x24,0x3100,32,32,0);
    assert(atomic_load(&sequence)==io_base+9);
    nx_crash_drain(NULL);
    now+=30000000000ULL;
    assert(!nx_crash_sys_enter(0x06,0x444) && !nx_fex_sampling);
    nx_gpu_end(NX_GPU_vkQueuePresentKHR,now,0);
    assert(nx_fex_sampling && atomic_load(&fex_window)==20000000000ULL);
    now+=9500000000ULL;
    for (unsigned i=1;i<571;i++) nx_gpu_end(NX_GPU_vkQueuePresentKHR,now,0);
    assert(!nx_crash_sys_enter(0x31,0x444));
    assert(nx_crash_sys_enter(0x06,0x444));
    nx_crash_sys_leave(0x06,0x444,0);
    assert(!nx_crash_sys_enter(0x06,0x444));
    for (unsigned i=0;i<8;i++) {
        unsigned id = i%2 ? 0x25 : 0x0d;
        assert(nx_crash_sys_enter(id,0x444));
        nx_crash_sys_leave(id,0x444,0);
    }
    assert(!nx_crash_sys_enter(0x25,0x444));
    assert(nx_crash_sys_enter(0xfb,0x444));
    nx_crash_sys_leave(0xfb,0x444,0);
    unsigned seq=atomic_load(&sequence);
    assert(nx_crash_managed_invalidate(0x1a4aa000));
    assert(atomic_load(&sequence)==seq+1);
    assert(!strcmp(ring[seq%NORMAL].event,"fex_invalidate"));
    assert(ring[seq%NORMAL].code==0x1a4aa000 && !ring[seq%NORMAL].count);
    for (unsigned i=2;i<=4;i++) assert(nx_crash_managed_invalidate(0x1000));
    assert(!nx_crash_managed_invalidate(0x1000));
    assert(atomic_load(&sequence)==seq+4);
    now+=100000000ULL;
    assert(!nx_crash_managed_invalidate(0x2000));
    assert(atomic_load(&sequence)==seq+5 && ring[(seq+4)%NORMAL].code==0x2000);
    assert(!nx_crash_managed_invalidate(0x3000));
    assert(nx_crash_managed_invalidate(0x4000));
    assert(atomic_load(&sequence)==seq+6);
    pthread_t worker;
    assert(!pthread_create(&worker,NULL,worker_invalidation,NULL));
    assert(!pthread_join(worker,NULL));
    assert(!nx_crash_managed_invalidate(0x6000));
    assert(atomic_load(&sequence)==seq+7 && ring[(seq+6)%NORMAL].code==0x5000);
    seq=atomic_load(&sequence);
    nx_crash_worker_execution(100,60,0x1234,0,0,0x1a4ae697,1,0x123000,0x456000);
    assert(atomic_load(&sequence)==seq+1);
    assert(ring[seq%NORMAL].rsp==0x123000 && ring[seq%NORMAL].target==0x456000);
    seq=atomic_load(&sequence);
    for (unsigned i=0;i<10;i++) {
        nx_crash_wow64_suspend(0);
        nx_crash_wow64_suspend(1);
    }
    assert(atomic_load(&sequence)==seq+16);
    assert(!strcmp(ring[seq%NORMAL].event,"wow64_suspend"));
    assert(!strcmp(ring[(seq+1)%NORMAL].event,"wow64_resume"));
    for (unsigned i=571;i<1200;i++) nx_gpu_end(NX_GPU_vkQueuePresentKHR,now,0);
    assert(nx_gpu_detail_active());
    now+=1000000000ULL;
    nx_gpu_end(NX_GPU_vkQueuePresentKHR,now,0);
    assert(!nx_gpu_detail_active());
    now+=9500000000ULL;
    assert(!nx_crash_sys_enter(0x06,0x444) && !nx_fex_sampling);
    nx_crash_stop();
    nx_crash_drain(NULL);
    /* Late presentation focus does not require movie I/O and expires
     * even if a dialog stops further presents. */
    nx_crash_start();
    for (unsigned i=0;i<1649;i++) nx_gpu_end(NX_GPU_vkQueuePresentKHR,now,0);
    assert(!nx_gpu_detail_active());
    nx_gpu_end(NX_GPU_vkQueuePresentKHR,now,0);
    assert(nx_gpu_detail_active() && !nx_crash_movie_active());
    now+=1000000000ULL;
    assert(!nx_gpu_detail_active());
    for (unsigned i=1651;i<=2150;i++) nx_gpu_end(NX_GPU_vkQueuePresentKHR,now,0);
    assert(nx_gpu_detail_active());
    now+=1000000000ULL;
    nx_gpu_end(NX_GPU_vkQueuePresentKHR,now,0);
    assert(!nx_gpu_detail_active());
    nx_crash_worker(60,0);
    assert(nx_gpu_detail_active());
    now+=4999000000ULL;
    nx_crash_worker(100,0);
    assert(nx_gpu_detail_active());
    now+=1000000ULL;
    assert(!nx_gpu_detail_active());
    nx_crash_stop();
    nx_crash_drain(NULL);
    nx_crash_start();
    nx_crash_managed_start();
    nx_gpu_end(NX_GPU_vkQueuePresentKHR,now,0);
    uint64_t in_flight=now++;
    nx_crash_managed_gc("Mono: GC_MINOR: (Nursery full)");
    seq=atomic_load(&sequence);
    nx_gpu_end(NX_GPU_vkQueuePresentKHR,in_flight,0);
    assert(atomic_load(&sequence)==seq);
    assert(nx_crash_sys_enter(0x31,0x444));
    nx_crash_sys_leave(0x31,0x444,0);
    assert(!nx_crash_sys_enter(0x31,0x444));
    nx_crash_fex_compile(0x125008,0x888,0x10f020);
    nx_crash_fex_compile(0x125018,0x999,0);
    nx_gpu_end(NX_GPU_vkQueuePresentKHR,now,0);
    nx_gpu_end(NX_GPU_vkQueuePresentKHR,now,0);
    assert(atomic_load(&sequence)==seq+4);
    assert(!strcmp(ring[seq%NORMAL].event,"gc_sys") && ring[seq%NORMAL].code==0x31);
    assert(!strcmp(ring[(seq+1)%NORMAL].event,"sys_leave"));
    assert(!strcmp(ring[(seq+2)%NORMAL].event,"gc_compile"));
    assert(ring[(seq+2)%NORMAL].rip==0x125008 && ring[(seq+2)%NORMAL].target==0x888);
    assert(ring[(seq+2)%NORMAL].rsp==0x10f020 && guest_rsp==0);
    assert(!strcmp(ring[(seq+3)%NORMAL].event,"gc_present") && ring[(seq+3)%NORMAL].code==3);
    now++;
    nx_crash_managed_gc("Mono: GC_MINOR: (Nursery full)");
    nx_gpu_end(NX_GPU_vkQueuePresentKHR,now,0);
    assert(atomic_load(&sequence)==seq+6);
    now+=1000000000ULL;
    assert(!nx_crash_sys_enter(0x31,0x444));
    /* The original 20 s window expires before late loading workers exit. */
    now+=21000000000ULL;
    assert(!nx_crash_sys_enter(0x06,0x444) && !nx_fex_sampling);
    nx_crash_managed_gc("Mono: GC_MINOR: (Nursery full)");
    assert(nx_fex_sampling && nx_crash_sys_enter(0x31,0x444));
    nx_crash_sys_leave(0x31,0x444,0);
    now+=1000000000ULL;
    assert(!nx_crash_sys_enter(0x06,0x444) && !nx_fex_sampling);
    nx_crash_worker(60,0);
    assert(nx_fex_sampling);
    now+=450000000ULL;
    nx_crash_drain(NULL);
    seq=atomic_load(&sequence);
    nx_crash_managed_alloc(0,0x10000,0x1000,0x3000,4,0);
    assert(atomic_load(&sequence)==seq);
    nx_crash_managed_worker_start(72,0x7eb20000,0x100000000ULL,0x100100000ULL,0x12000,0x110000);
    assert(!strcmp(ring[seq%NORMAL].event,"worker_start"));
    assert(ring[seq%NORMAL].tid==72 && ring[seq%NORMAL].code==0x7eb20000);
    assert(nx_crash_sys_enter(0x18,0x444));
    assert(ring[(seq+1)%NORMAL].tid==72 && ring[(seq+1)%NORMAL].rip==0x123456);
    assert(ring[(seq+1)%NORMAL].rsp==0x109000 && !ring[(seq+1)%NORMAL].target);
    nx_crash_managed_alloc(0x1bb10000,0,0x10000,0x3000,0x40,0xc0000018);
    nx_crash_sys_leave(0x18,0x444,0xc0000018);
    assert(!nx_crash_sys_enter(0x18,0x444));
    nx_crash_managed_alloc(0,0x1b440000,0x10000,0x3000,0x40,0);
    assert(atomic_load(&sequence)==seq+5);
    now+=6000000;
    nx_crash_fex_compile(0x1b444de8,0x111222000ULL,0x10ee00);
    assert(ring[(seq+5)%NORMAL].tid==72 && ring[(seq+5)%NORMAL].rsp==0x10ee00);
    nx_crash_drain(emit);
    seq=atomic_load(&sequence);
    for (unsigned i=0;i<32;i++) nx_crash_managed_alloc(0,0x20000,0x1000,0x3000,4,0);
    assert(atomic_load(&sequence)==seq+14);
    nx_crash_managed_worker_start(80,0x7eb20000,0,0,0,0);
    now+=2000000000ULL;
    nx_crash_managed_alloc(0,0x30000,0x1000,0x3000,4,0);
    assert(atomic_load(&sequence)==seq+15);
    now+=2500000000ULL;
    nx_crash_worker(72,0);
    now+=50000000ULL;
    assert(!nx_crash_sys_enter(0x06,0x444) && !nx_fex_sampling);
    seq=atomic_load(&sequence);
    nx_crash_managed_worker_start(76,0x7eb20000,0,0,0,0);
    assert(atomic_load(&sequence)==seq);
    nx_crash_stop();
}
'''
with tempfile.TemporaryDirectory() as tmp:
    path = Path(tmp)
    log = path/'sdmc:/switch/wine/logs/crash-stacks.log'
    log.parent.mkdir(parents=True)
    subprocess.run(['cc','-std=gnu11','-pthread','-I',str(src),'-fsanitize=address,undefined',
                    '-x','c','-','-o',str(path/'test')],input=fixture,text=True,check=True)
    subprocess.run([str(path/'test'),'ec-wait'],cwd=path,check=True)
    resume = subprocess.check_output([str(path/'test'),'ec-continue'],cwd=path).splitlines()
    worker = [row for row in resume if b'event=wine_continue ' in row and b'tid=148 ' in row]
    assert len(worker)==2 and all(receiver['STACK'].fullmatch(row) for row in worker),worker
    assert any(b'pc=140012600 ' in row and b'far=2 ' in row for row in worker)
    assert sum(b'event=sys_leave ' in row and b'code=55 ' in row and b'far=c0000034 ' in row for row in resume)==16
    startup = [row for row in subprocess.check_output([str(path/'test'),'early-alloc'],cwd=path).splitlines()
               if b'event=startup_alloc ' in row]
    assert len(startup)==10 and all(receiver['STACK'].fullmatch(row) for row in startup),startup
    assert sum(b'handle=d tid=144 ' in row for row in startup)==8
    assert any(b'mapped=1b440000 ' in row and b'firstperm=3 lastperm=1 ' in row for row in startup)
    assert any(b'code=c000000d ' in row and b'firstperm=ffffffff lastperm=ffffffff ' in row for row in startup)
    ec = subprocess.check_output([str(path/'test'),'ec-worker'],cwd=path).splitlines()
    assert sum(b'event=fex_compile ' in row and b'tid=148 ' in row for row in ec)==12
    assert sum(b'event=sys_leave ' in row and b'tid=148 ' in row and b'rip=14001234b ' in row for row in ec)==8
    probes = [r for r in ec if b'event=vm_' in r]
    assert len(probes)==3 and all(receiver['STACK'].fullmatch(row) for row in probes)
    assert sum(b'event=vm_conflict ' in r for r in probes)==2
    assert any(b'event=vm_following ' in r and b'mapped=90000000 ' in r for r in probes)
    timeline = subprocess.check_output([str(path/'test'),'gpu-timeline'],cwd=path).splitlines()
    timeline = [row for row in timeline if row.startswith(b'[GPU]')]
    assert all(receiver['GPU'].fullmatch(row) for row in timeline)
    assert [row.split(b' id=')[1] for row in timeline] == [
        b'1 family=0 submitted=75 waited=0', b'2 family=1 submitted=13 waited=0',
        b'1 family=0 submitted=75 waited=73', b'2 family=1 submitted=13 waited=12',
        b'3 family=1 submitted=1 waited=0']
    gameplay = subprocess.check_output([str(path/'test'),'gpu-gameplay'],cwd=path).splitlines()
    ops = {row.split()[1] for row in gameplay if receiver['GPU'].fullmatch(row)}
    assert ops == {b'op=vkWaitSemaphores', b'op=vkEndCommandBuffer', b'op=vkCreateGraphicsPipelines'}
    assert all(b'entered=1 returned=1 failures=0 ' in r and r.endswith(b'completed=1')
               for r in gameplay if r.startswith(b'[GPU]'))
    assert any(b'op=vkWaitSemaphores ' in r and b'max_us=27055 ' in r for r in gameplay)
    subprocess.run([str(path/'test'),'slow-frame'],cwd=path,check=True)
    subprocess.run([str(path/'test'),'gpu-startup'],cwd=path,check=True)
    subprocess.run([str(path/'test'),'late-vm'],cwd=path,check=True)
    vm = [r for r in log.read_bytes().splitlines() if r.startswith(b'[VM-ERROR]')]
    assert len(vm)==3 and b'ms=4740000 id=18 status=c0000018 tid_low20=88 failures=1000' in vm[0]
    assert b'id=1e status=c000001a tid_low20=4 failures=1' in vm[1]
    assert b'ms=4741000 id=104 status=c0000019 tid_low20=34567 failures=1' in vm[2]
    saturated = subprocess.check_output([str(path/'test'),'saturated'],cwd=path).splitlines()
    assert len(saturated)==1 and b'event=fault_regs ' in saturated[0] and b'pc=321 ' in saturated[0]
    rows = subprocess.check_output([str(path/'test')],cwd=path).splitlines()
    calls = [r for r in rows if r.startswith(b'[LAST-CALL]')]
    assert calls and all(receiver['LAST_CALL'].fullmatch(r) for r in calls)
    assert any(b'module=opengl32.dll id=d ' in r and r.endswith(b'handler=abc') for r in calls)
    assert not any(b'module=opengl32.dll id=c ' in r or b'module=syscall id=31 ' in r for r in calls)
    rows = [r for r in rows if not r.startswith(b'[LAST-CALL]')]
    late = [r for r in rows if b'event=worker_alloc ' in r or b'event=worker_start ' in r]
    assert len(late)==3 and all(receiver['STACK'].fullmatch(r) for r in late)
    assert any(b'low=100000000 high=100100000 guestlow=12000 guesthigh=110000 ' in r for r in late)
    assert any(b'code=c0000018 ' in r and b'requested=1bb10000 mapped=0 size=10000 type=3000 prot=40 ' in r for r in late)
    assert any(b'code=0 ' in r and b'requested=0 mapped=1b440000 size=10000 type=3000 prot=40 ' in r for r in late)
    assert all(b'savedeip=123456 savedesp=109000 ' in r for r in late if b'worker_alloc ' in r)
    assert any(b'code=c0000018 ' in r and b'firstperm=ffffffff lastperm=ffffffff ' in r for r in late)
    assert any(b'mapped=1b440000 ' in r and b'firstperm=3 lastperm=1 ' in r for r in late)
    assert len(rows)==107 and all(receiver['STACK'].fullmatch(r) or receiver['GPU'].fullmatch(r) for r in rows)
    samples = [r for r in rows[-6:] if b'event=fex_compile ' in r]
    assert len(samples)==1 and b'tid=72 ' in samples[0]
    assert b'rsp=10ee00 target=111222000 ' in samples[0]
    assert all(r in rows[-6:] for r in late)
    assert any(b'event=sys_leave ' in r and b'far=c0000018 ' in r for r in rows[-6:])
    assert rows[-7].startswith(b"[GPU] op=vkQueuePresentKHR ")
    rows=rows[:-7]
    io = [r for r in rows if b'event=gc_io ' in r]
    assert len(io)==7 and all(b'file=24 buffer=3100 requested=32 ' in r and b'us=2300 ' in r for r in io)
    assert sum(b'returned=32 ' in r for r in io)==5
    assert any(b'code=0 ' in r and b'returned=12 ' in r for r in io)
    assert any(b'code=c0000011 ' in r and b'returned=0 ' in r for r in io)
    assert any(b'op=vkQueueSubmit2 ' in r and b'entered=1 returned=0 ' in r for r in rows)
    assert any(b'op=vkQueueSubmit2 ' in r and b'returned=1 ' in r and b'completed=0' in r for r in rows)
    assert any(b'op=vkQueueSubmit2 ' in r and b'returned=1 ' in r and b'completed=1' in r for r in rows)
    assert any(b'event=vkQueueSubmit2 ' in r and b'code=fffffffc' in r for r in rows)
    assert any(b'error=-4 detail=2 max_us=140' in r for r in rows)
    assert any(b'error=-2 detail=16777216 ' in r and b'live_bytes=123456' in r for r in rows)
    assert any(b'failures=0 result=1000297000' in r for r in rows)
    assert any(b'event=sys_enter ' in r and b'code=123 ' in r for r in rows)
    assert any(b'event=sys_leave ' in r and b'far=c0000005 ' in r for r in rows)
    executed = [r for r in rows if b'event=fex_exec ' in r]
    assert sum(b'pc=f00 ' in r or b'pc=f01 ' in r for r in executed)==2
    assert not any(b'pc=bad ' in r for r in executed)
    assert sum(b'pc=f02 ' in r or b'pc=f03 ' in r for r in executed)==2
    executed = [r for r in executed if b'pc=f02 ' not in r and b'pc=f03 ' not in r]
    executed = [r for r in executed if b'pc=f00 ' not in r and b'pc=f01 ' not in r]
    workers = [r for r in executed if b'tid=8 ' in r]
    assert len(workers)==1 and b'pc=bbb sp=888 far=0 rip=140012346 ' in workers[0]
    executed = [r for r in executed if b'tid=4 ' in r]
    assert len(executed)==1 and b'handle=63 tid=4 code=1 ' in executed[0]
    assert b'pc=abc sp=666 far=0 rip=140012345 ' in executed[0] and executed[0].endswith(b'frames=345')
    progress = [r for r in rows if b'event=progress' in r]
    assert len(progress)==2 and all(b'tid=4 ' in r for r in progress)
    assert any(b'rip=1400888d5 ' in r and b'ins=98 calls=1 ' in r for r in progress)
    assert any(b'ins=1000197 calls=2 rsp=1240 target=7ffc01238' in r for r in progress)
    assert any(b'event=fault_regs ' in r and b'handle=0 ' in r and b'pc=123 ' in r and r.endswith(b'frames=444') for r in rows)
    assert any(b'event=fault ' in r and b'frames=444,1234,5678' in r for r in rows)
    assert any(b'event=hos_exit' in r for r in rows)
    assert sum(b'event=fex_main ' in r for r in rows)==1
    assert sum(b'event=sys_terminal ' in r for r in rows)==2
    # The first stop closes the SD stream. The second session tests the sender only.
    assert rows[-7:]==io
    assert [r for r in log.read_bytes().splitlines()[:-1] if not r.startswith((b'[IMAGE]',b'[LAST-CALL]'))] == rows[:-7]
    assert b'tid=100 ' in log.read_bytes().splitlines()[-1]
    alias = subprocess.check_output([str(path/'test'),'alias'],cwd=path).splitlines()
    assert any(b'module=syscall id=51 ' in r for r in alias)
    alias = [r for r in alias if not r.startswith(b'[LAST-CALL]')]
    assert any(b'event=fex_exec ' in r and b'rsp=f18f888 target=1234ffe0 ' in r for r in alias)
    assert any(b'rip=402000 ' in r and b'rsp=1069ce58 target=ff8e1000 ' in r for r in alias)
    assert any(b'rip=403000 ' in r and b'rsp=1069ce30 target=ff8e1010 ' in r for r in alias)
    assert not any(b'pc=bad ' in r for r in alias)
    main = [r for r in alias if b'event=fex_main ' in r]
    assert len(main)==1 and b'rip=401000 ' in main[0] and b'target=222 ' in main[0]
    for event in (b'sys_enter', b'sys_leave'):
        paired = [r.split(b' code=')[1].split()[0] for r in alias if b'event='+event+b' ' in r]
        assert sorted(paired) == sorted(b'28 51 8b 52 fb 9d e4 52'.split())
    print('Guest image alias and paired mapping calls passed')
    print('Sampling, ring overflow, priority events, bounded frame walk, packet validation and SD fallback passed')
