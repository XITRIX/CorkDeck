"""Simulate the Switch 2 Wine alert path with a deterministic kernel."""
from pathlib import Path
import subprocess
import tempfile

root=Path(__file__).resolve().parents[1]
src=(root.parent/'dlls/ntdll/unix/sync.c').read_text()
start=src.index('        /* Relative deadlines must survive')
body=src[start:src.index('#else',start)]
begin=src.index('enum { HORIZON_ALERT_SIGNAL')
interrupt=src[begin:src.index('unsigned int wine_nx_suspend_boundary',begin)]
interrupt+=src[src.index('void horizon_suspend_alert_wait(',begin):src.index('#endif',begin)]
fixture=r'''
#include <stdint.h>
#include <stddef.h>
#include <errno.h>
#include <assert.h>
#include "wait_trace.h"
#define TIMEOUT_INFINITE INT64_MAX
#define STATUS_ALERTED 1
#define STATUS_TIMEOUT 2
#define STATUS_UNSUCCESSFUL 3
#define InterlockedExchange(p,v) __atomic_exchange_n(p,v,__ATOMIC_SEQ_CST)
typedef int LONG;
static int nx_game_owner=1, mode, calls, wakes, parked;
union tid_alert_entry { LONG futex; };
static union tid_alert_entry alert_slot;
#define word alert_slot.futex
#define ULongToHandle(tid) (tid)
#define SELECT_INTERRUPTIBLE 2
static union tid_alert_entry *get_tid_alert_entry(unsigned tid) { assert(tid==28); return &alert_slot; }
static void futex_wake_one(LONG *p) { assert(p==&word); ++wakes; }
static void server_select(void *,unsigned,unsigned,int,void *,void *);
''' + interrupt + r'''
static unsigned result;
static uint64_t ticks;
static void server_select(void *op,unsigned size,unsigned flags,int timeout,void *ctx,void *apc) {
    assert(!op && !size && flags==SELECT_INTERRUPTIBLE && !timeout && !ctx && !apc);
    ++parked;
    ticks+=60;
    if (mode==7) __atomic_fetch_or(&word,HORIZON_ALERT_SIGNAL,__ATOMIC_SEQ_CST);
    horizon_suspend_alert_wait(28,0);
}
static uint64_t horizon_interrupt_time(void) { return ticks; }
static int64_t update_timeout(int64_t absolute) { return absolute>100 ? absolute-100 : 0; }
static int horizon_futex_wait(const int *ptr,int expected,long long ns) {
    assert(ptr==&word && !expected);
    calls++;
    assert(calls<4);
    if (mode==1) { word=1; errno=ETIMEDOUT; return -1; }
    if (mode==2) {
        if (calls==1) { assert(ns==10000); ticks+=80; errno=EAGAIN; return -1; }
        assert(ns==2000);
    }
    if (mode==3) { assert(ns==-1); word=1; return 0; }
    if (mode==4) { errno=EINVAL; return -1; }
    if (mode==5) assert(ns==INT64_MAX);
    if (mode==6 || mode==7 || mode==8) {
        if (calls==1) {
            horizon_suspend_alert_wait(28,1);
            assert(word==HORIZON_ALERT_SUSPEND);
            if (mode==8) { errno=ETIMEDOUT; return -1; }
            return 0;
        }
        assert(mode==6 && ns==4000);
    }
    errno=ETIMEDOUT; return -1;
}
void nx_alert_done(uintptr_t slot,uint64_t start,uint64_t end,uint64_t budget,unsigned outcome,unsigned retries) {
    assert(slot==(uintptr_t)&word);
    if (mode==2) assert(retries==1);
    result=outcome;
}
struct deadline { int64_t QuadPart; };
static int run(struct deadline *timeout) {
    int *futex=&word;
    calls=0;
'''
tests=r'''
}
int main(void) {
    struct deadline t={-100};
    mode=1; assert(run(&t)==1 && result==NX_ALERT_RACE && !word);
    mode=2; assert(run(&t)==2 && result==NX_ALERT_TIMEOUT && calls==2);
    mode=3; assert(run(0)==1 && !word);
    t.QuadPart=TIMEOUT_INFINITE; assert(run(&t)==1 && !word);
    mode=4; assert(run(0)==3 && calls==1);
    mode=5; t.QuadPart=INT64_MIN; assert(run(&t)==2 && calls==1);
    mode=0; t.QuadPart=50; assert(run(&t)==2 && !calls);
    word=1; assert(run(&t)==1 && !calls && !word);
    t.QuadPart=-100;
    mode=6; assert(run(&t)==2 && calls==2 && parked==1 && wakes==1 && !word);
    mode=7; assert(run(NULL)==1 && calls==1 && parked==2 && !word);
    mode=8; assert(run(&t)==2 && calls==1 && parked==3 && !word);
    mode=0;
    word=1; horizon_suspend_alert_wait(28,1);
    assert(word==3 && run(NULL)==1 && !calls && parked==4 && !word);
    horizon_suspend_alert_wait(28,1);
    __atomic_fetch_or(&word,HORIZON_ALERT_SIGNAL,__ATOMIC_SEQ_CST);
    horizon_suspend_alert_wait(28,0);
    assert(word==1 && run(NULL)==1 && !calls && parked==4 && !word);
}
'''
with tempfile.TemporaryDirectory() as d:
    exe=Path(d)/'alert'
    subprocess.run(['cc','-I',root/'source','-fsanitize=address,undefined','-x','c','-','-o',exe],
                   input=fixture+body+tests,text=True,check=True)
    subprocess.run([exe],check=True)
print('Alert suspension, resume, timeout races, remaining deadlines, pre-signals and infinite waits passed')
