"""Standalone prefixes have no SamSs service. Normal Wine keeps its RPC path."""
from pathlib import Path
import subprocess
import tempfile

root = Path(__file__).resolve().parents[2]
src = (root / 'dlls/secur32/lsa.c').read_text()
helper = src[src.index('static BOOL local_lsass_unavailable('):src.index('static RPC_BINDING_HANDLE get_lsass_handle(')]
load = src[src.index('void load_auth_packages(void)'):]
fixture = r'''
#include <assert.h>
#include <wchar.h>
typedef wchar_t WCHAR;
typedef int BOOL;
typedef unsigned DWORD;
#define SEC_E_INTERNAL_ERROR 0x80090304u
#define RPC_S_SERVER_UNAVAILABLE 1722
#define __TRY if (!failure)
#define __EXCEPT(filter) else
#define __ENDTRY
#define GetExceptionCode() RPC_S_SERVER_UNAVAILABLE
#define TRACE(...) ((void)0)
static int failure, starts, called, probed, embedded;
static const WCHAR *value;
static int GetEnvironmentVariableW(const WCHAR *name, WCHAR *buf, int size) {
    assert(size == 2);
    if (!wcscmp(name,L"WINE_NX_EMBED_SCM")) {
        buf[0] = embedded ? '1' : '0';
        return 1;
    }
    assert(!wcscmp(name, L"WINE_NX_NO_LOCAL_SCM"));
    if (!value) return 0;
    if (wcslen(value) >= 2) return wcslen(value)+1;
    wcscpy(buf, value);
    return wcslen(value);
}
static int start_samss(void) { ++starts; return 0; }
''' + helper + r'''
static DWORD request(void) {
    DWORD status = 0;
    LSASS_CALL_START
    ++called;
    LSASS_CALL_END
    return status;
}
static void load(void) {
''' + load[load.index('    if (local_lsass_unavailable()'):load.index('    LSASS_CALL_START')] + r'''
    ++probed;
}
int main(void) {
    value = L"1";
    load();
    assert(request() == SEC_E_INTERNAL_ERROR && !called && !probed && !starts);
    value = NULL;
    embedded = 1;
    load();
    assert(request() == SEC_E_INTERNAL_ERROR && !called && !probed && !starts);
    embedded = 0;
    load();
    assert(request() == 0 && called == 1 && probed == 1);
    value = L"10";
    assert(request() == 0 && called == 2);
    value = L"0";
    failure = 1;
    assert(request() == SEC_E_INTERNAL_ERROR && starts == 1 && called == 2);
}
'''
with tempfile.TemporaryDirectory() as work:
    subprocess.run(['cc','-x','c','-Wall','-Wextra','-Werror','-','-o','test'],
                   input=fixture,text=True,cwd=work,check=True)
    subprocess.run(['./test'],cwd=work,check=True)
print('LSASS availability and error propagation passed')
