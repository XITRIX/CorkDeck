"""Exercise the Switch 2 startup compiler with native pthreads and mocked libounce errors."""
from pathlib import Path
import tempfile
import subprocess

source = (Path(__file__).resolve().parents[1] / 'source/runtime.c').read_text()
def section(start, end):
    pos = source.index(start)
    return source[pos:source.index(end, pos)]

perf = (Path(__file__).resolve().parents[2] / 'dlls/winevulkan/nx_performance.h').read_text()
cache = next(line for line in perf.splitlines() if line.startswith('#define NX_PIPELINE_CACHE(p)') and 'nx_pipeline_cache' in line)
fixture = cache + "\n" + r'''
#include <assert.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#include <pthread.h>
#include <unistd.h>
#include <stdatomic.h>
typedef int Result;
typedef struct { pthread_t id; void (*func)(void *); void *arg; } Thread;
#define R_FAILED(x) ((x)!=0)
#define LAUNCHER_D3D_DXVK_VKD3D 2
#define LAUNCHER_D3D_DXVK 1
typedef uint64_t u64;
#define armGetSystemTick() 0ULL
#define armTicksToNs(x) (x)
static void log_line(const char *fmt, ...) {(void)fmt;}

#define svcExitProcess() abort()
#define waiterForThread(t) (t)
static int runtime_d3d=2, present, quit, kai=1, fail, calls;
static atomic_uint closed;

static unsigned int startup_successful_presents(void) {return present;}
static int manual_quit(void) {return quit;}
static int horizon_uses_kaihen_guest_vm(void) {return kai;}
static int threadCreate(Thread *t, void (*fn)(void*), void *arg, void *mem, size_t size, int prio, int core) {
    assert(!mem && (size==8388608 || size==262144) && prio==58 && core==-2);
    t->func=fn; t->arg=arg; return fail==1;
}
static void *entry(void *arg) {Thread *t=arg; t->func(t->arg); return NULL;}
static int threadStart(Thread *t) {return fail==2 || pthread_create(&t->id,NULL,entry,t);}
static int threadWaitForExit(Thread *t) {return fail==3 || pthread_join(t->id,NULL);}
static int waitSingle(Thread *t, uint64_t timeout) {assert(timeout==UINT64_MAX); return pthread_join(t->id,NULL);}
static void threadClose(Thread *t) {(void)t; closed++;}
static void compile(void *arg) {calls++; *(int*)arg=-4;}
''' + section('static int log_line_is_urgent(', '/* Diagnostics switched') + section(
    'static Result run_native_job(', 'void wine_nx_vk_pipeline_info(') + r'''
static atomic_uint active, completed;
static void concurrent_compile(void *args)
{
    assert(wine_nx_vk_compiling && !wine_nx_vk_compile_native(compile,args));
    assert(atomic_fetch_add(&active,1)<2);
    for (unsigned i=0; __atomic_load_n(&pipeline_waits,__ATOMIC_RELAXED)<4 && i<3000; ++i)
        usleep(1000);
    assert(__atomic_load_n(&pipeline_waits,__ATOMIC_RELAXED)==4);
    ++*(int *)args;
    atomic_fetch_sub(&active,1);
    atomic_fetch_add(&completed,1);
}
static void *launch(void *args)
{
    assert(wine_nx_vk_compile_native(concurrent_compile,args));
    assert(!wine_nx_vk_compiling);
    return NULL;
}
struct device { unsigned nx_pipeline_cache; };
static struct device *vulkan_device_from_handle(struct device *d) { return d; }
int main(void) {
    struct device d = {0};
    struct { struct device *device; unsigned pipelineCache; } args = { &d, 0 };
    assert(!NX_PIPELINE_CACHE(&args));
    d.nx_pipeline_cache = 42;
    assert(NX_PIPELINE_CACHE(&args) == 42 && !args.pipelineCache);
    args.pipelineCache = 9;
    assert(NX_PIPELINE_CACHE(&args) == 9 && d.nx_pipeline_cache == 42);
    int result=0;
    assert(log_line_is_urgent("[VKPSO] #3") && log_line_is_urgent("[VKSTEP] entered"));
    assert(!log_line_is_urgent("[THREADS] sample"));
    assert(wine_nx_vk_compile_native(compile,&result) && result==-4 && calls==1 && closed==1);
    fail=1; assert(!wine_nx_vk_compile_native(compile,&result) && closed==1);
    fail=2; assert(!wine_nx_vk_compile_native(compile,&result) && closed==2);
    fail=3; assert(wine_nx_vk_compile_native(compile,&result) && closed==3 && calls==2);
    fail=0; present=1; result=0;
    assert(wine_nx_vk_compile_native(compile,&result) && result==-4 && calls==3 && closed==4);
    present=2; assert(!wine_nx_vk_compile_native(compile,&result));
    present=0; quit=1; assert(!wine_nx_vk_compile_native(compile,&result));
    quit=0; kai=0; assert(!wine_nx_vk_compile_native(compile,&result));
    runtime_d3d=LAUNCHER_D3D_DXVK; assert(!wine_nx_vk_compile_native(compile,&result));
    kai=1; runtime_d3d=0; assert(!wine_nx_vk_compile_native(compile,&result));
    assert(calls==3 && closed==4);
    fail=1; assert(!wine_nx_resolve_native(compile,&result));
    fail=2; assert(!wine_nx_resolve_native(compile,&result));
    assert(calls==3 && closed==5);
    fail=3; assert(wine_nx_resolve_native(compile,&result));
    fail=0; assert(wine_nx_resolve_native(compile,&result));
    assert(calls==5 && closed==7);
    runtime_d3d=2;
    limit_ue_pipelines=1;
    fail=1;
    assert(wine_nx_vk_compile_native(compile,&result) && calls==6 && closed==7 && !pipeline_active);
    fail=0;
    present=995;
    pthread_t workers[6];
    int results[6]={0};
    for (int i=0;i<6;i++) assert(!pthread_create(&workers[i],NULL,launch,&results[i]));
    for (int i=0;i<6;i++) assert(!pthread_join(workers[i],NULL) && results[i]==1);
    assert(completed==6 && !active && !pipeline_active && calls==6 && closed==7);
    runtime_d3d=LAUNCHER_D3D_DXVK;
    limit_ue_pipelines=0;
    present=0;
    assert(wine_nx_vk_compile_native(compile,&result) && calls==7 && closed==8 && !pipeline_active);
    fail=2;
    assert(wine_nx_vk_compile_native(compile,&result) && calls==8 && closed==9 && !pipeline_active);
    fail=0;
    present=1;
    assert(!wine_nx_vk_compile_native(compile,&result) && calls==8 && closed==9);
    present=0;
    pipeline_waits=0;
    for (int i=0;i<6;i++) assert(!pthread_create(&workers[i],NULL,launch,&results[i]));
    for (int i=0;i<6;i++) assert(!pthread_join(workers[i],NULL) && results[i]==2);
    assert(completed==12 && !active && !pipeline_active && calls==8 && closed==15);
    quit=1;
    assert(!wine_nx_vk_compile_native(compile,&result));
}
'''
with tempfile.TemporaryDirectory() as work:
    exe = Path(work) / 'native_pso'
    subprocess.run(['cc','-pthread','-std=gnu11','-Wall','-Wextra','-Werror','-fsanitize=address,undefined',
                    '-x','c','-','-o',exe],input=fixture,text=True,check=True)
    subprocess.run([exe],check=True)

# The packaged Windows DLL allocates the client objects. Host-only fields
# must never change physical-device stride or the embedded queue offset.
driver = (Path(__file__).resolve().parents[2] / 'include/wine/vulkan_driver.h').read_text()
client = driver[driver.index('struct vulkan_client_object\n'):driver.index('#ifdef WINE_UNIX_LIB', driver.index('struct VkDevice_T\n'))]
def client_layout(*flags):
    return subprocess.check_output(['cc', '-E', '-P', '-x', 'c', *flags, '-'], input=client, text=True)
assert client_layout() == client_layout('-D__SWITCH2__'), 'Switch 2 changed Windows Vulkan client ABI'
device = driver.split('struct vulkan_device\n{', 1)[1].split('};', 1)[0]
assert driver.count('VkPipelineCache nx_pipeline_cache;') == device.count('VkPipelineCache nx_pipeline_cache;') == 1
