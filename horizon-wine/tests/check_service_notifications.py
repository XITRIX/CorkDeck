#!/usr/bin/env python3
"""Check local service and Plug and Play routing in the standalone Wine prefix."""
from pathlib import Path
import subprocess
import tempfile

root = Path(__file__).resolve().parents[2]
src = (root / 'dlls/sechost/service.c').read_text()
assert '"WINE_NX_NO_LOCAL_SCM=1\\0"' in (root / 'horizon-wine/source/runtime.c').read_text()
helper = src[src.index('static BOOL local_services_disabled('):]
helper = helper[:helper.index('\n}')+2]
scm = src[src.index('    /* The standalone Horizon runtime'):]
notify = src[src.index('    /* Standalone Horizon has no wine_plugplay service'):]
fixture = r'''
#include <assert.h>
#include <wchar.h>
typedef wchar_t WCHAR;
typedef int BOOL;
static int enabled, error, calls, device_notify_thread;
#define RPC_S_SERVER_UNAVAILABLE 1722
#define SetLastError(x) error=(x)
#define CreateThread(...) (++calls)
static int GetEnvironmentVariableW(const WCHAR *name,WCHAR *buf,int size){
    assert(!wcscmp(name,L"WINE_NX_NO_LOCAL_SCM") && size==2);
    buf[0]=enabled?'1':'0';
    return enabled;
}
''' + helper + r'''
static void *route(const WCHAR *machine){
''' + scm[:scm.index('    __TRY')] + r'''
    return &enabled;
}
static void registration(void){
''' + notify[:notify.index('    LeaveCriticalSection')] + r'''
}
int main(void){
    enabled=1;
    registration(); registration();
    assert(!calls && !device_notify_thread);
    assert(!route(NULL) && error==1722);
    assert(!route(L"") && !route(L"."));
    error=0;
    assert(route(L"remote") && route(L".other") && !error);
    enabled=0;
    assert(route(NULL) && route(L"") && route(L"."));
    registration(); registration();
    assert(calls==1 && device_notify_thread);
}
'''
with tempfile.TemporaryDirectory() as work:
    subprocess.run(['cc','-x','c','-Wall','-Wextra','-Werror','-','-o','test'],
                   input=fixture,text=True,cwd=work,check=True)
    subprocess.run(['./test'],cwd=work,check=True)
