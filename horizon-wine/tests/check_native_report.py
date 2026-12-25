#!/usr/bin/env python3
"""Exercise the native exception writer with a real pthread and mock libounce services."""
from pathlib import Path
import subprocess
import sys
import tempfile

src = Path(__file__).resolve().parents[1] / 'source/diagnostics'
# An SDK mock that returns a failure from eventCreate cannot model the
# system terminating the process before the call returns. Check the actual
# linked runtime (or report object) as well when a build is available.
if len(sys.argv) > 1:
    symbols = subprocess.check_output(['aarch64-none-elf-nm',sys.argv[1]],text=True)
    names = {line.split()[-1] for line in symbols.splitlines() if line.strip()}
    assert 'nx_native_report_start' in names
    forbidden = names & {'eventCreate','eventFire','svcCreateEvent','svcSignalEvent'}
    if forbidden:
        raise SystemExit('Privileged event calls in Switch application: ' + ', '.join(sorted(forbidden)))
    assert {'svcWaitForAddress','svcSignalToAddress'} <= names
    print('Switch application uses address arbitration without privileged event calls')

sdk = r'''
#include <assert.h>
#include <pthread.h>
#include <stdbool.h>
#include <stdatomic.h>
#include <stdint.h>
#include <string.h>
#include <unistd.h>
typedef unsigned u32;
typedef int Result;
#define R_SUCCEEDED(x) ((x)==0)
#define R_FAILED(x) ((x)!=0)
#define FS_MAX_PATH 0x301
enum { FsOpenMode_Write=2, FsOpenMode_Append=4, FsWriteOption_Flush=1 };
typedef struct { unsigned session, object_id, own_handle; } Service;
typedef struct { Service s; } FsFileSystem;
typedef struct { int alive; } FsFile;
typedef struct { uint64_t addr; } MemoryInfo;
typedef struct { uint64_t x; } Register;
typedef struct { Register cpu_gprs[29], lr, pc, fp, sp, far; unsigned esr, error_desc; } ThreadExceptionDump;
typedef struct { pthread_t id; void (*fn)(void*); void *arg; } Thread;
/* Intentionally no kernel Event declarations in the application SDK. */
enum { SignalType_Signal, ArbitrationType_WaitIfEqual, KernelError_InvalidState, KernelError_TimedOut };
#define R_DESCRIPTION(x) (x)
static pthread_mutex_t lock=PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t cv=PTHREAD_COND_INITIALIZER;
static atomic_int delay_start, sleeping, signal_count;
static Service fs = {1,1,1};
static FsFileSystem device = {{1,2,1}};
static char logdata[65536];
static int handles, fail, writes;
static pthread_t caller;
static uint64_t armGetSystemTick(void) { return 1000000; }
static uint64_t armTicksToNs(uint64_t tick) { return tick; }
static void svcSleepThread(int delay) { usleep(delay/1000); }
static int svcQueryMemory(MemoryInfo *info,u32 *page,uintptr_t addr) { info->addr = 0x8000000; return 0; }
static Service *fsGetServiceSession(void) { return &fs; }
static int fsdevTranslatePath(const char *path,FsFileSystem **dev,char *out) {
    assert(!strcmp(path,"sdmc:/run/native.log"));
    if(fail==4) return -1;
    *dev=&device; strcpy(out,path+5); return 0;
}
static int serviceClone(Service *f, Service *s) {
    if (fail==1) return -1;
    s->session=7; handles++; return 0;
}
static void serviceClose(Service *s) { assert(s->session==7); handles--; }
static int fsFsCreateFile(FsFileSystem *d,const char *p,int n,int mode) {
    assert(d->s.session==7 && !strcmp(p,"/run/native.log") && !n); return fail==2;
}
static int fsFsOpenFile(FsFileSystem *d,const char *p,int mode,FsFile *file) {
    assert(d->s.session==7 && mode==6);
    if(fail==3) return -1;
    file->alive=1; handles++; return 0;
}
static void fsFileClose(FsFile *f) { assert(f->alive); f->alive=0; handles--; }
static int fsFileWrite(FsFile *f,size_t off,const char *line,size_t size,int mode) {
    assert(mode==1 && f->alive && off+size < sizeof(logdata));
    if(fail==5) return -1;
    if(off) assert(!pthread_equal(caller,pthread_self()));
    memcpy(logdata+off,line,size); logdata[off+size]=0; ++writes; return 0;
}
static int svcSignalToAddress(void *addr, u32 type, int value, int count) {
    assert(type==SignalType_Signal && !value && count==1);
    atomic_fetch_add(&signal_count,1);
    pthread_mutex_lock(&lock);
    pthread_cond_signal(&cv);
    pthread_mutex_unlock(&lock);
    return 0;
}
static int svcWaitForAddress(void *addr, u32 type, int64_t value, int64_t timeout) {
    assert(type==ArbitrationType_WaitIfEqual && !value && timeout>0);
    pthread_mutex_lock(&lock);
    if (atomic_load((atomic_uint *)addr)!=value) {
        pthread_mutex_unlock(&lock);
        return KernelError_InvalidState;
    }
    atomic_store(&sleeping,1);
    while(atomic_load((atomic_uint *)addr)==value) pthread_cond_wait(&cv,&lock);
    atomic_store(&sleeping,0);
    pthread_mutex_unlock(&lock);
    return 0;
}
static int threadCreate(Thread *t,void (*fn)(void*),void *arg,void *stack,size_t sz,int prio,int core) {
    if(fail==6) return -1;
    t->fn=fn; t->arg=arg; handles++; return 0;
}
static void *run(void *arg) {
    Thread *t=arg;
    while(atomic_load(&delay_start)) usleep(100);
    t->fn(t->arg);
    return NULL;
}
static int threadStart(Thread *t) { return fail==7 ? -1 : pthread_create(&t->id,NULL,run,t); }
static Thread *waiterForThread(Thread *t) { return t; }
static int waitSingle(Thread *t,uint64_t timeout) { return pthread_join(t->id,NULL); }
static void threadClose(Thread *t) { handles--; }
'''
test = r'''
#include "native_report.c"
int main(void)
{
    caller=pthread_self();
    ThreadExceptionDump d={.pc.x=0x8123456,.lr.x=0x8234567,.far.x=0xaabb,.esr=0x96000045};
    d.cpu_gprs[28].x=0xdeadbeef;
    for(fail=1;fail<=7;fail++) {
        assert(!nx_native_report_start("sdmc:/run","test"));
        nx_native_fault(&d);
        assert(nx_native_report_stop() && !handles);
    }
    fail=0; writes=0;
    assert(nx_native_report_start("sdmc:/run","test"));
    while(!atomic_load(&sleeping)) usleep(100);
    nx_native_fault(&d);
    d.pc.x=0x999;
    nx_native_fault(&d);
    nx_native_terminal("abort",12,0x444);
    nx_native_terminal("svcBreak",0,0x555);
    assert(nx_native_report_stop() && nx_native_report_stop());
    nx_native_terminal("exit",0,0);
    assert(!handles && writes==4);
    assert(strstr(logdata,"build=test base=8000000") && strstr(logdata,"code=96000045 lr=8234567"));
    assert(strstr(logdata,"pc=8123456") && strstr(logdata,"far=aabb") && strstr(logdata,"x28=deadbeef"));
    assert(strstr(logdata,"event=abort ms=0 code=c lr=444") && !strstr(logdata,"pc=999"));
    assert(signal_count==3 && strstr(logdata,"event=writer-ready"));
    /* Both notifications precede the writer's first wait. The producer's
     * bounded grace period must expire and both records must survive. */
    delay_start=1;
    writes=0;
    assert(nx_native_report_start("sdmc:/run","test"));
    nx_native_fault(&d);
    nx_native_terminal("exit",42,0xaaa);
    assert(writes==1 && signal_count==5);
    delay_start=0;
    assert(nx_native_report_stop() && !handles && writes==4);
    assert(strstr(logdata,"pc=999") && strstr(logdata,"event=exit ms=0 code=2a lr=aaa"));
    writes=0;
    delay_start=1;
    assert(nx_native_report_start("sdmc:/run","test"));
    char step[]="leaving";
    nx_native_worker(100,step,0x765);
    step[0]='X';
    for (int i=1;i<WORKER_LIMIT;i++) nx_native_worker(i,"retired",0);
    nx_native_worker(888,"over limit",0);
    nx_native_terminal("exit",42,0xbbb);
    assert(writes==1);
    delay_start=0;
    assert(nx_native_report_stop() && !handles);
    assert(strstr(logdata,"tid=100 value=765 step=leaving") && !strstr(logdata,"over limit"));
    assert(strstr(logdata,"tid=511 value=0 step=retired") && strstr(logdata,"lr=bbb"));
    puts("Native report: isolated writes, early and coalesced wakes, shutdown and seven startup failures passed");
}
'''
with tempfile.TemporaryDirectory() as directory:
    tmp = Path(directory)
    (tmp / 'switch.h').write_text(sdk)
    (tmp / 'test.c').write_text(test)
    subprocess.run(['cc', '-std=gnu11', '-pthread', '-Wall', '-Wextra', '-Wno-unused-parameter', '-Werror',
                    '-fsanitize=address,undefined', '-I', tmp, '-I', src, tmp / 'test.c', '-o', tmp / 'test'], check=True)
    subprocess.run([tmp / 'test'], check=True, timeout=10)
