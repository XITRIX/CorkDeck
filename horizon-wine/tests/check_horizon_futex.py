#!/usr/bin/env python3
"""Exercise the actual Horizon wait loop with a deterministic clock."""
from pathlib import Path
import subprocess
import tempfile

source = (Path(__file__).resolve().parents[2] / "dlls/ntdll/unix/horizon.c").read_text()
start = source.index("int horizon_futex_wait(")
wait = source[start:source.index("void horizon_futex_wake(", start)]
fixture = r"""
#include <assert.h>
#include <errno.h>
typedef int Result;
#define Module_Kernel 1
#define R_MODULE(r) ((r)!=0)
#define R_DESCRIPTION(r) (r)
#define KernelError_TimedOut 1
#define KernelError_InvalidState 2
#define R_SUCCEEDED(r) (!(r))
#define ArbitrationType_WaitIfEqual 0
static long long now, last;
static int calls, wake, result, checks;
volatile int wine_nx_quit_requested;
static long long armGetSystemTick(void) { return now; }
static long long armTicksToNs(long long t) { return t; }
static int svcWaitForAddress(void *p,int op,int val,long long ns) {
    last=ns;
    if (++calls==wake) return result;
    assert(calls<10);
    now+=ns;
    if (calls==1 && ns==250000000) wine_nx_quit_requested=1;
    return KernelError_TimedOut;
}
"""
tests = r"""
void wine_nx_quit_point(void) { checks++; wine_nx_quit_requested=0; }
void wine_nx_wait_begin(const void *p, int v, int k) {}
void wine_nx_wait_end(void) {}
int main(void) {
    int word=0;
    assert(horizon_futex_wait(&word,0,600000001)==-1 && errno==ETIMEDOUT);
    assert(now==600000001);
#ifdef __SWITCH2__
    assert(calls==3 && last==100000001 && checks==1);
    calls=checks=0; wake=2;
    assert(!horizon_futex_wait(&word,0,60000000000LL) && checks==1);
#else
    assert(calls==1);
#endif
    calls=checks=0; wake=2;
    assert(!horizon_futex_wait(&word,0,-1) && checks==1);
    calls=0; result=KernelError_InvalidState;
    assert(horizon_futex_wait(&word,0,-1)==-1 && errno==EAGAIN);
    calls=0; wake=0;
    assert(horizon_futex_wait(&word,0,0)==-1 && errno==ETIMEDOUT && last==0);
}
"""
with tempfile.TemporaryDirectory() as tmp:
    exe = Path(tmp) / "wait"
    for flags in ([], ["-D__SWITCH2__"]):
        subprocess.run(["cc", *flags, "-std=c11", "-x", "c", "-", "-o", exe],
                       input=fixture + wait + tests, text=True, check=True)
        subprocess.run([exe], check=True)
print("Horizon futex deadlines, wake, quit polling and value changes passed")
