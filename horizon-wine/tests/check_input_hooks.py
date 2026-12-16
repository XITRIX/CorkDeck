"""Run Wine win32u input hook calls against the production Horizon server."""
from pathlib import Path
import subprocess
import tempfile

root = Path(__file__).resolve().parents[2]
unix = root / 'dlls/ntdll/unix'
source = (root / 'dlls/win32u/hook.c').read_text()


def function(signature):
    start = source.index(signature)
    return source[start:source.index('\n}', start) + 2] + '\n'


fixture = r'''
#include <assert.h>
#include <stdint.h>
#include <string.h>
#include "ntstatus.h"
#define WIN32_NO_STATUS
#include "wine/server_protocol.h"
#include "horizon_hooks.h"
static unsigned allocated, freed, calls, error;
static struct horizon_hooks *hooks;
static queue_shm_t shm;
static struct user_thread_info { HHOOK hook; BOOL hook_unicode; } state;
unsigned horizon_hook_alloc(user_handle_t *handle) { *handle = 0x10000 + 2 * ++allocated; return 0; }
void horizon_hook_free(user_handle_t handle) { ++freed; }
#define get_user_thread_info() (&state)
#define TRACE(...) ((void)0)
#define RtlSetLastWin32Error(e) (error=(e))
#define user_check_not_lock() ((void)0)
#define is_hooked(id) (shm.hooks_count[(id)-WH_MINHOOK] > 0)
#define SERVER_START_REQ(n) do { \
    union generic_request r = {0}; union generic_reply out = {0}; \
    struct n##_request *req = &r.n##_request; \
    struct n##_reply *reply = &out.n##_reply; (void)reply; \
    WCHAR *result = NULL; r.request_header.req = REQ_##n;
#define SERVER_END_REQ } while(0)
#define wine_server_user_handle(h) ((user_handle_t)(uintptr_t)(h))
#define wine_server_ptr_handle(h) ((HHOOK)(uintptr_t)(h))
#define wine_server_client_ptr(p) ((client_ptr_t)(uintptr_t)(p))
#define wine_server_get_ptr(p) ((void *)(uintptr_t)(p))
#define wine_server_add_data(...) assert(0)
#define wine_server_set_reply(req,m,len) (result=(m), r.request_header.reply_size=(len))
#define wine_server_reply_size(req) out.reply_header.reply_size
static unsigned send_request(union generic_request *r, union generic_reply *out, WCHAR *result)
{
    horizon_hook_request(&hooks, 4, &shm, r, NULL, 0, out, result);
    return out->reply_header.error;
}
#define wine_server_call(req) send_request(&r,&out,result)
#define wine_server_call_err(req) wine_server_call(req)
static LRESULT call_hook(struct win_hook_params *p, WCHAR *m, size_t size, size_t extra, BOOL ansi);
''' + ''.join(function(s) for s in (
    'HHOOK WINAPI NtUserSetWindowsHookEx(', 'BOOL WINAPI NtUserUnhookWindowsHookEx(',
    'LRESULT WINAPI NtUserCallNextHookEx(', 'LRESULT call_message_hooks(')) + r'''
static HHOOK replacement;
static LRESULT WINAPI first(INT code, WPARAM w, LPARAM l) { return 11; }
static LRESULT WINAPI second(INT code, WPARAM w, LPARAM l)
{
    assert(NtUserUnhookWindowsHookEx(state.hook));
    replacement=NtUserSetWindowsHookEx(NULL,NULL,4,WH_KEYBOARD,second,TRUE);
    assert(replacement);
    return NtUserCallNextHookEx(NULL,code,w,l);
}
static LRESULT call_hook(struct win_hook_params *p, WCHAR *m, size_t size, size_t extra, BOOL ansi)
{
    if (!p->proc) return 0;
    assert(p->code==1 && p->wparam==2 && p->lparam==3);
    assert(p->prev_unicode == (p->proc==(void*)second));
    assert(p->next_unicode == (p->proc==(void*)first));
    struct user_thread_info prev=state;
    state=(struct user_thread_info){p->handle,p->next_unicode};
    ++calls;
    LRESULT result=((HOOKPROC)p->proc)(p->code,p->wparam,p->lparam);
    state=prev;
    return result;
}
int main(void)
{
    HHOOK a=NtUserSetWindowsHookEx(NULL,NULL,4,WH_KEYBOARD,first,FALSE);
    HHOOK b=NtUserSetWindowsHookEx(NULL,NULL,4,WH_KEYBOARD,second,TRUE);
    assert(a && b && a!=b);
    assert(!call_message_hooks(WH_MOUSE,1,2,3,0,0,FALSE));
    assert(call_message_hooks(WH_KEYBOARD,1,2,3,0,0,FALSE)==11 && calls==2 && !state.hook);
    assert(!NtUserUnhookWindowsHookEx(b) && error==ERROR_INVALID_HOOK_HANDLE);
    assert(NtUserUnhookWindowsHookEx(a) && NtUserUnhookWindowsHookEx(replacement));
    assert(!is_hooked(WH_KEYBOARD));
    for (int i=0;i<32;i++) assert(NtUserSetWindowsHookEx(NULL,NULL,4,WH_MOUSE,first,FALSE));
    horizon_hook_destroy(hooks);
    assert(allocated==freed);
}
'''
with tempfile.TemporaryDirectory() as tmp:
    path = Path(tmp)
    subprocess.run(['python3', root / 'horizon-wine/tools/wine_server_hook.py', path / 'wine_server_hook.inc'], check=True)
    (path / 'test.c').write_text(fixture)
    subprocess.run(['cc', '-std=gnu11', '-D__WINESRC__', '-DWINE_UNIX_LIB', '-D_WIN64',
                    '-Wall', '-Wextra', '-Werror', '-Wno-unused-parameter', '-Wno-sign-compare',
                    '-fsanitize=address,undefined', '-fno-sanitize-recover=all',
                    '-I',root / 'include','-I',unix,'-I',path,unix / 'horizon_hooks.c',
                    path / 'test.c','-o',path / 'test'], check=True)
    subprocess.run([path / 'test'], check=True)
print('Wine input hooks passed callback removal, replacement, chaining, Unicode flags and 32 registrations')
