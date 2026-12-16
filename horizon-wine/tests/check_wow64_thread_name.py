"""Check the first-chance WoW64 legacy thread naming path with bounded guest reads."""
from pathlib import Path
import tempfile
import subprocess

source = (Path(__file__).resolve().parents[2] / "dlls/ntdll/unix/thread.c").read_text()
start = source.index("static BOOL horizon_wow64_thread_name(")
helper = source[start:source.index("\n}", source.index("static BOOL horizon_wow64_name_frame(", start))+2]
fixture = r'''
#include <assert.h>
#include <stdint.h>
#include <string.h>
#define BOOL int
#define TRUE 1
#define FALSE 0
#define EXCEPTION_WINE_NAME_THREAD 0x406d1388
#define min(a,b) ((a)<(b)?(a):(b))
#define CONTEXT_ARM64_FULL 0x400007
#define NtCurrentTeb() (&teb)
#define GetCurrentThreadId() 17
typedef uintptr_t ULONG_PTR;
typedef unsigned DWORD;
typedef size_t SIZE_T;
typedef struct { DWORD ExceptionCode, ExceptionFlags, NumberParameters; ULONG_PTR ExceptionInformation[4]; } EXCEPTION_RECORD;
typedef struct { unsigned ContextFlags; ULONG_PTR Pc, Sp; } CONTEXT;
static struct { int BeingDebugged; } process,*peb=&process;
static struct { int WowTebOffset; } teb={1};
static int read_error, calls;
static unsigned target;
static char label[32];
static size_t virtual_uninterrupted_read_memory(const char *p, char *out, size_t n) {
    assert(n<=31 && (uintptr_t)p+n<=0x111000);
    if(read_error)return 0;
    memset(out,'X',n);
    return n;
}
static void apply(unsigned tid, const char *name) {
    assert(strlen(name)<32);
    strcpy(label,name); target=tid; calls++;
}
static void (*wine_nx_thread_set_name)(unsigned,const char*)=apply;
''' + helper + r'''
int main(void) {
    EXCEPTION_RECORD r={EXCEPTION_WINE_NAME_THREAD,0,4,{0x1000,0x110000,0xffffffff,0}};
    assert(horizon_wow64_thread_name(&r,1) && target==17 && strlen(label)==31);
    r.ExceptionInformation[2]=24; r.ExceptionInformation[1]=0x110ffc;
    assert(horizon_wow64_thread_name(&r,1) && target==24 && !strcmp(label,"XXXX"));
    assert(!horizon_wow64_thread_name(&r,0));
    process.BeingDebugged=1; assert(!horizon_wow64_thread_name(&r,1));process.BeingDebugged=0;
    teb.WowTebOffset=0;assert(!horizon_wow64_thread_name(&r,1));teb.WowTebOffset=1;
    r.NumberParameters=3;assert(!horizon_wow64_thread_name(&r,1));r.NumberParameters=4;
    r.ExceptionFlags=1;assert(!horizon_wow64_thread_name(&r,1));r.ExceptionFlags=0;
    r.ExceptionInformation[3]=1;assert(!horizon_wow64_thread_name(&r,1));r.ExceptionInformation[3]=0;
    r.ExceptionInformation[1]=0x100000000ull;assert(!horizon_wow64_thread_name(&r,1));
    r.ExceptionInformation[1]=0x110000;
    read_error=1;assert(!horizon_wow64_thread_name(&r,1));read_error=0;
    r.ExceptionCode=0xc0000005;assert(!horizon_wow64_thread_name(&r,1));
    assert(calls==2);
    _Alignas(16) CONTEXT ctx = {CONTEXT_ARM64_FULL,0x7ffff9ad58ull,(uintptr_t)&ctx-48};
    assert(!horizon_wow64_name_frame(NULL));
    assert(horizon_wow64_name_frame(&ctx));
    ctx.Sp-=16;assert(!horizon_wow64_name_frame(&ctx));ctx.Sp+=16;
    ctx.ContextFlags=0;assert(!horizon_wow64_name_frame(&ctx));ctx.ContextFlags=CONTEXT_ARM64_FULL;
    ctx.Pc++;assert(!horizon_wow64_name_frame(&ctx));
    ctx.Pc=0x7b012f28;assert(!horizon_wow64_name_frame(&ctx));
}
'''
with tempfile.TemporaryDirectory() as work:
    subprocess.run(["cc", "-Wall", "-Wextra", "-Werror", "-fsanitize=address,undefined",
                    "-x", "c", "-", "-o", "test"], cwd=work, input=fixture, text=True, check=True)
    subprocess.run(["./test"], cwd=work, check=True)
