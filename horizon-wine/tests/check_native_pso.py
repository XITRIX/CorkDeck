"""Exercise the Switch 2 startup compiler with native pthreads and mocked libounce errors."""
from pathlib import Path
import tempfile
import subprocess

source = (Path(__file__).resolve().parents[1] / 'source/runtime.c').read_text()
def section(start, end):
    pos = source.index(start)
    return source[pos:source.index(end, pos)]

fixture = r'''
#include <assert.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#include <pthread.h>
typedef int Result;
typedef struct { pthread_t id; void (*func)(void *); void *arg; } Thread;
#define R_FAILED(x) ((x)!=0)
#define LAUNCHER_D3D_DXVK_VKD3D 2
#define log_line(...) ((void)0)
#define svcExitProcess() abort()
#define waiterForThread(t) (t)
static int runtime_d3d=2, present, quit, kai=1, fail, closed, calls;

static int startup_successful_presents(void) {return present;}
static int manual_quit(void) {return quit;}
static int horizon_uses_kaihen_guest_vm(void) {return kai;}
static int threadCreate(Thread *t, void (*fn)(void*), void *arg, void *mem, size_t size, int prio, int core) {
    assert(!mem && size==8388608 && prio==58 && core==-2);
    t->func=fn; t->arg=arg; return fail==1;
}
static void *entry(void *arg) {Thread *t=arg; t->func(t->arg); return NULL;}
static int threadStart(Thread *t) {return fail==2 || pthread_create(&t->id,NULL,entry,t);}
static int threadWaitForExit(Thread *t) {return fail==3 || pthread_join(t->id,NULL);}
static int waitSingle(Thread *t, uint64_t timeout) {assert(timeout==UINT64_MAX); return pthread_join(t->id,NULL);}
static void threadClose(Thread *t) {(void)t; closed++;}
static void compile(void *arg) {calls++; *(int*)arg=-4;}
''' + section('static int log_line_is_urgent(', '/* Diagnostics switched') + section(
    'int wine_nx_vk_compile_native(', 'void wine_nx_vk_pipeline_info(') + r'''
int main(void) {
    int result=0;
    assert(log_line_is_urgent("[VKPSO] #3") && log_line_is_urgent("[VKSTEP] entered"));
    assert(!log_line_is_urgent("[THREADS] sample"));
    assert(wine_nx_vk_compile_native(compile,&result) && result==-4 && calls==1 && closed==1);
    fail=1; assert(!wine_nx_vk_compile_native(compile,&result) && closed==1);
    fail=2; assert(!wine_nx_vk_compile_native(compile,&result) && closed==2);
    fail=3; assert(wine_nx_vk_compile_native(compile,&result) && closed==3 && calls==2);
    fail=0; present=1; assert(!wine_nx_vk_compile_native(compile,&result));
    present=0; quit=1; assert(!wine_nx_vk_compile_native(compile,&result));
    quit=0; kai=0; assert(!wine_nx_vk_compile_native(compile,&result));
    kai=1; runtime_d3d=1; assert(!wine_nx_vk_compile_native(compile,&result));
    assert(calls==2 && closed==3);
}
'''
with tempfile.TemporaryDirectory() as work:
    exe = Path(work) / 'native_pso'
    subprocess.run(['cc','-pthread','-std=gnu11','-Wall','-Wextra','-Werror','-fsanitize=address,undefined',
                    '-x','c','-','-o',exe],input=fixture,text=True,check=True)
    subprocess.run([exe],check=True)
