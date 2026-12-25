#!/usr/bin/env python3
"""Exercise Wine's embedded database startup and svcctl handlers with mock OS boundaries."""
from pathlib import Path
import subprocess
import tempfile

src = Path(__file__).resolve().parents[2] / 'programs/services'
services = (src / 'services.c').read_text()
rpc = (src / 'rpc.c').read_text()


def function(text, signature):
    start = text.index(signature)
    return text[start:text.index('\n}', start) + 2] + '\n'


fixture = r'''
#include <assert.h>
#include <stdlib.h>
#include <wchar.h>
#define WINAPI
#define __cdecl
#define WINE_NX_EMBED_SCM 1
#define WINE_TRACE(...) ((void)0)
#define WINE_ERR(...) ((void)0)
#define WINE_MESSAGE(...) ((void)0)
#define ERROR_SUCCESS 0
#define ERROR_INVALID_NAME 123
#define ERROR_NOT_SUPPORTED 50
#define ERROR_SERVICE_DOES_NOT_EXIST 1060
#define ERROR_SERVICE_DISABLED 1058
#define ERROR_DATABASE_DOES_NOT_EXIST 1065
#define ERROR_NOT_ENOUGH_SERVER_MEMORY 1130
#define SERVICE_DISABLED 4
#define SERVICE_START 16
#define MAXIMUM_ALLOWED 0x02000000
#define SC_HTYPE_MANAGER 1
#define SC_MANAGER_ALL_ACCESS 0xf003f
#define SERVICES_ACTIVE_DATABASEW L"ServicesActive"
#define SERVICES_FAILED_DATABASEW L"ServicesFailed"
#define lstrcmpW wcscmp
#define RtlMapGenericMask(...) ((void)0)
#define RPC_IF_AUTOLISTEN 1
#define RPC_C_LISTEN_MAX_CALLS_DEFAULT 1234
#define SVCCTL_TRANSPORT L"ncacn_np"
#define SVCCTL_ENDPOINT L"\\pipe\\svcctl"
#define svcctl_v2_0_s_ifspec 42
typedef unsigned long DWORD;
typedef int BOOL, LONG;
#define InterlockedIncrement(p) (++*(p))
typedef wchar_t WCHAR;
typedef const WCHAR *LPCWSTR, *MACHINE_HANDLEW;
typedef void *SC_RPC_HANDLE;
static int db, *active_database, *cleanup_group, failure, destroyed, closed, calls;
static void load_registry_parameters(void) {}
static DWORD scmdatabase_create(int **out) {
    if (failure==1) return 5;
    *out=&db;
    return 0;
}
static DWORD scmdatabase_load_services(int *p) { assert(p==&db); return failure==2?8:0; }
static void scmdatabase_destroy(int *p) { assert(p==&db); ++destroyed; }
#define GetLastError() 14
static int *CreateThreadpoolCleanupGroup(void) { return failure==3?NULL:&db; }
static void CloseThreadpoolCleanupGroup(int *p) { assert(p==&db); ++closed; }
static DWORD RpcServerUseProtseqEpW(WCHAR *t,int n,WCHAR *ep,void *sd) {
    assert(!wcscmp(t,SVCCTL_TRANSPORT) && !wcscmp(ep,SVCCTL_ENDPOINT) && !n && !sd);
    ++calls;
    return failure==4?1740:0;
}
static DWORD RpcServerRegisterIfEx(int iface,void *id,void *mgr,int flags,int max,void *callback) {
    assert(iface==42 && !id && !mgr && !callback && flags==RPC_IF_AUTOLISTEN && max==1234);
    ++calls;
    return failure==5?1711:0;
}
struct sc_manager_handle { struct { DWORD type,access; } hdr; int *db; };
struct service_entry { struct { DWORD dwStartType; } config; };
struct sc_service_handle { struct service_entry *service_entry; };
static struct service_entry registered;
static struct sc_service_handle handle;
static int locked;
static DWORD validate_scm_handle(void *h,DWORD access,struct sc_manager_handle **out) {
    if (!h || access) return 6;
    *out=h;
    return 0;
}
static int validate_service_name(LPCWSTR name) { return name && *name; }
static void scmdatabase_lock(int *p) { assert(p==&db && !locked); locked=1; }
static void scmdatabase_unlock(int *p) { assert(p==&db && locked); locked=0; }
static struct service_entry *scmdatabase_find_service(int *p,LPCWSTR name) {
    assert(p==&db && locked);
    return wcscmp(name,L"Installed")?NULL:&registered;
}
#define grab_service(entry) (entry)
static DWORD create_handle_for_service(struct service_entry *entry,DWORD access,void **out) {
    assert(entry==&registered && !locked && access==SERVICE_START);
    handle.service_entry=entry;
    *out=&handle;
    return 0;
}
static DWORD validate_service_handle(void *h,DWORD access,struct sc_service_handle **out) {
    if (h!=&handle || access!=SERVICE_START) return 5;
    *out=h;
    return 0;
}
'''
fixture += function(rpc, 'DWORD RPC_Init(void)')
fixture += function(services, 'DWORD WINAPI wine_nx_start_scm(void)')
for name in ['OpenSCManagerW', 'OpenServiceW', 'StartServiceW']:
    fixture += function(rpc, 'DWORD __cdecl svcctl_' + name + '(')
fixture += r'''
int main(void) {
    DWORD errors[]={0,5,8,14,1740,1711};
    for (failure=1;failure<=5;failure++) {
        closed=destroyed=calls=0;
        assert(wine_nx_start_scm()==errors[failure] && !active_database);
        assert(destroyed==(failure>=2) && closed==(failure>=4));
        assert(calls==(failure<4?0:failure-3));
    }
    calls=failure=0;
    assert(!wine_nx_start_scm() && active_database==&db && calls==2);
    void *mgr=NULL,*service=NULL;
    assert(svcctl_OpenSCManagerW(NULL,L"Invalid",0,&mgr)==ERROR_INVALID_NAME && !mgr);
    assert(!svcctl_OpenSCManagerW(NULL,NULL,MAXIMUM_ALLOWED,&mgr) && mgr);
    assert(svcctl_OpenServiceW(mgr,L"Missing",0,&service)==1060 && !service && !locked);
    assert(!svcctl_OpenServiceW(mgr,L"Installed",SERVICE_START,&service) && service);
    assert(svcctl_StartServiceW(NULL,0,NULL)==5);
    registered.config.dwStartType=SERVICE_DISABLED;
    assert(svcctl_StartServiceW(service,0,NULL)==ERROR_SERVICE_DISABLED);
    registered.config.dwStartType=3;
    assert(svcctl_StartServiceW(service,0,NULL)==ERROR_NOT_SUPPORTED);
    free(mgr);
}
'''
with tempfile.TemporaryDirectory() as work:
    subprocess.run(['cc', '-x', 'c', '-Wall', '-Wextra', '-Werror', '-Wno-unused-parameter', '-', '-o', 'test'],
                   input=fixture, text=True, cwd=work, check=True)
    subprocess.run(['./test'], cwd=work, check=True)
print('Embedded SCM startup, RPC registration, lookup and start error handling passed')
