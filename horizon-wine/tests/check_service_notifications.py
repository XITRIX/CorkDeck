#!/usr/bin/env python3
"""Check local service and Plug and Play routing in the standalone Wine prefix."""
from pathlib import Path
import subprocess
import tempfile

root = Path(__file__).resolve().parents[2]
src = (root / 'dlls/sechost/service.c').read_text()
runtime = (root / 'horizon-wine/source/runtime.c').read_text()
assert '"WINE_NX_EMBED_SCM=1\\0"' in runtime and '"WINE_NX_NO_LOCAL_SCM=1\\0"' not in runtime
helper = src[src.index('static BOOL local_services_disabled('):src.index('static void report_scm_result(')]
scm = src[src.index('    /* Explicit remote bindings'):]
notify = src[src.index('    /* Standalone Horizon has no wine_plugplay service'):]
fixture = r'''
#include <assert.h>
#include <string.h>
#include <wchar.h>
typedef wchar_t WCHAR;
typedef int BOOL, INIT_ONCE, RTL_CRITICAL_SECTION;
typedef unsigned long DWORD;
typedef void *HMODULE;
static RTL_CRITICAL_SECTION locked;
static struct peb { RTL_CRITICAL_SECTION *LoaderLock; } peb = {&locked};
static struct teb { struct peb *Peb; } teb = {&peb};
#define NtCurrentTeb() (&teb)
#define RtlIsCriticalSectionLockedByThread(lock) (*(lock))
#define WINAPI
#define CALLBACK
#define MESSAGE(...) ((void)0)
#define TRUE 1
#define INIT_ONCE_STATIC_INIT 0
#define ERROR_SUCCESS 0
#define ERROR_PROC_NOT_FOUND 127
#define LOAD_LIBRARY_SEARCH_SYSTEM32 2048
#define GetLastError() error
#define FreeLibrary(x) ((void)(x))
static int embedded, starts, loads, failure;
static DWORD start(void) { ++starts; return failure; }
static HMODULE LoadLibraryExW(const WCHAR *name,void *file,int mode) {
    assert(!wcscmp(name,L"nxscm.dll") && !file && mode==LOAD_LIBRARY_SEARCH_SYSTEM32);
    ++loads;
    return &starts;
}
static void *GetProcAddress(HMODULE mod,const char *name) {
    assert(mod==&starts && !strcmp(name,"wine_nx_start_scm"));
    return (void *)start;
}
static BOOL InitOnceExecuteOnce(INIT_ONCE *once,BOOL (*run)(INIT_ONCE *,void *,void **),void *arg,void **out) {
    if (!*once) *once=run(once,arg,out);
    return *once;
}
static int enabled, error, calls, device_notify_thread;
#define RPC_S_SERVER_UNAVAILABLE 1722
#define SetLastError(x) error=(x)
#define CreateThread(...) (++calls)
static int GetEnvironmentVariableW(const WCHAR *name,WCHAR *buf,int size){
    assert(size==2);
    int flag = !wcscmp(name,L"WINE_NX_NO_LOCAL_SCM") ? enabled : embedded;
    buf[0]=flag?'1':'0';
    return flag;
}
''' + helper + r'''
static void *route(const WCHAR *machine){
    DWORD err;
''' + scm[:scm.index('    __TRY')] + r'''
    return &enabled;
}
static void registration(void){
''' + notify[:notify.index('    LeaveCriticalSection')] + r'''
}
int main(int argc,char **argv){
    enabled=1;
    registration(); registration();
    assert(!calls && !device_notify_thread);
    assert(!route(NULL) && error==1722);
    assert(!route(L"") && !route(L"."));
    error=0;
    assert(route(L"remote") && route(L".other") && !error);
    enabled=0;
    assert(route(NULL) && route(L"") && route(L"."));
    embedded=1;
    registration();
    assert(!calls && route(L"remote") && !loads);
    locked=1;
    assert(!route(NULL) && error==1722 && !loads);
    locked=0;
    failure=argc>1 ? 5 : 0;
    if (failure) {
        assert(!route(NULL) && error==5 && !route(L".") && error==5);
    } else assert(route(NULL) && route(L"") && route(L"."));
    assert(starts==1 && loads==1 && route(L"remote"));
    embedded=0;
    registration(); registration();
    assert(calls==1 && device_notify_thread);
}
'''
with tempfile.TemporaryDirectory() as work:
    subprocess.run(['cc','-x','c','-Wall','-Wextra','-Werror','-Wno-unused-parameter','-','-o','test'],
                   input=fixture,text=True,cwd=work,check=True)
    subprocess.run(['./test'],cwd=work,check=True)
    subprocess.run(['./test','failure'],cwd=work,check=True)
