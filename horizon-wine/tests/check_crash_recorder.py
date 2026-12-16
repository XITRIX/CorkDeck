"""Run the Switch 2 recorder against mock clocks, stacks and applet hooks."""
from pathlib import Path
import tempfile
import subprocess
import runpy

root = Path(__file__).resolve().parents[1]
receiver = runpy.run_path(str(root / 'tools/crash_receiver.py'))
src = root / 'source/diagnostics'
code = (src / 'crash_recorder.c').read_text().split('#define TERMINAL')[0]
code = code.replace('#include <switch.h>', '').replace('__asm__ volatile("mov %0, sp" : "=r"(sp_))', 'sp_ = 0')
fixture = r'''
#include <stdint.h>
#include <stdbool.h>
#include <assert.h>
typedef unsigned int u32;
typedef struct { uint64_t addr,size; int perm; } MemoryInfo;
typedef int AppletHookType, AppletHookCookie;
#define AppletHookType_OnExitRequest 1
#define Perm_R 1
#define R_SUCCEEDED(x) (!(x))
#define armTicksToNs(t) (t)
static uint64_t now = 1, stack[4] __attribute__((aligned(16)));
static uint64_t armGetSystemTick(void) { return now; }
static unsigned threadGetCurHandle(void) { return 12; }
static void svcSleepThread(int delay) { now += delay; }
static int svcQueryMemory(MemoryInfo *m,u32 *page,uint64_t addr) {
    (void)page; (void)addr;
    *m = (MemoryInfo){(uintptr_t)stack,sizeof(stack),1}; return 0;
}
static void appletHook(int *c, void (*fn)(int,void *), void *p) { (void)c;(void)fn;(void)p; }
static void appletUnhook(int *c) { (void)c; }
''' + code + r'''
unsigned long long wine_nx_vk_live_bytes(void) { return 123456; }
static void emit(const char *line) { puts(line); }
int main(void) {
    nx_crash_start();
    nx_crash_focus();
    assert(sample_interval(now)==5000000ULL);
    nx_crash_sample(0x140006b98);
    nx_crash_sample(0x140006b99);
    assert(nx_crash_pending());
    assert(sample_interval(now+3000000000ULL)==100000000ULL);
    nx_crash_progress(4,0x1400888d5,0x7ffc01234,0x1234,98,0);
    nx_crash_progress(4,0x1400888d6,0x7ffc01238,0x1238,99,0);
    now+=2000000000ULL;
    nx_crash_progress(4,0x1400888d7,0x1400888d9,0x1240,1000000,1);
    nx_crash_drain(emit);
    for (int i=0; i<NORMAL+1; i++) { now+=2000000000ULL; nx_crash_sample(i); }
    assert(atomic_load(&dropped)==1);
    stack[0]=(uintptr_t)&stack[2]; stack[1]=0x1234;
    stack[2]=(uintptr_t)&stack[0]; stack[3]=0x5678;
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
    nx_gpu_end(NX_GPU_vkAllocateMemory,nx_gpu_begin(NX_GPU_vkAllocateMemory,16777216),-2);
    nx_gpu_end(NX_GPU_vkCreateGraphicsPipelines,nx_gpu_begin(NX_GPU_vkCreateGraphicsPipelines,3),1000297000);
    nx_gpu_end(NX_GPU_vkCreateShaderModule,nx_gpu_begin(NX_GPU_vkCreateShaderModule,512),0);
    nx_crash_drain(emit);
    nx_crash_worker(100,0);
    nx_crash_stop();
    nx_crash_drain(NULL);
    assert(!output);
}
'''
with tempfile.TemporaryDirectory() as tmp:
    path = Path(tmp)
    log = path/'sdmc:/switch/wine/logs/crash-stacks.log'
    log.parent.mkdir(parents=True)
    subprocess.run(['cc','-std=gnu11','-I',str(src),'-fsanitize=address,undefined',
                    '-x','c','-','-o',str(path/'test')],input=fixture,text=True,check=True)
    rows = subprocess.check_output([str(path/'test')],cwd=path).splitlines()
    assert len(rows)==78 and all(receiver['STACK'].fullmatch(r) or receiver['GPU'].fullmatch(r) for r in rows)
    assert any(b'op=vkQueueSubmit2 ' in r and b'entered=1 returned=0 ' in r for r in rows)
    assert any(b'event=vkQueueSubmit2 ' in r and b'code=fffffffc' in r for r in rows)
    assert any(b'error=-4 detail=2 max_us=140' in r for r in rows)
    assert any(b'error=-2 detail=16777216 ' in r and b'live_bytes=123456' in r for r in rows)
    assert any(b'failures=0 result=1000297000' in r for r in rows)
    progress = [r for r in rows if b'event=progress' in r]
    assert len(progress)==2 and all(b'tid=4 ' in r for r in progress)
    assert any(b'rip=1400888d5 ' in r and b'ins=98 calls=1 ' in r for r in progress)
    assert any(b'ins=1000197 calls=2 rsp=1240 target=7ffc01238' in r for r in progress)
    assert any(b'event=fault' in r and b'frames=444,1234,5678' in r for r in rows)
    assert any(b'event=hos_exit' in r for r in rows)
    assert log.read_bytes().splitlines()[:-1] == rows
    assert b'tid=100 ' in log.read_bytes().splitlines()[-1]
    print('Sampling, ring overflow, priority events, bounded frame walk, packet validation and SD fallback passed')
