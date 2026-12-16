#!/usr/bin/env python3
"""Exercise Wine's full hook server through the Horizon queue adapter."""
from pathlib import Path
import subprocess
import tempfile

root = Path(__file__).resolve().parents[2]
unix = root / 'dlls/ntdll/unix'
fixture = r'''
#include <assert.h>
#include <string.h>
#include "ntstatus.h"
#define WIN32_NO_STATUS
#include "wine/server_protocol.h"
#include "horizon_hooks.h"

static unsigned int allocated, freed, fail;
unsigned int horizon_hook_alloc(user_handle_t *handle)
{
    if (fail) return STATUS_NO_MEMORY;
    *handle = 0x10000 + 2 * ++allocated;
    return 0;
}
void horizon_hook_free(user_handle_t handle)
{
    assert(handle > 0x10000);
    ++freed;
}
static struct horizon_hooks *hooks[2];
static queue_shm_t shm[2];
static WCHAR module[MAX_PATH];
static union generic_reply call(int queue, union generic_request r, const WCHAR *data, unsigned len, unsigned err)
{
    union generic_reply reply = {0};
    r.request_header.reply_size = sizeof(module);
    horizon_hook_request(&hooks[queue], 4 + 4*queue, &shm[queue], &r, data, len, &reply, module);
    assert(reply.reply_header.error == err);
    return reply;
}
static union generic_request install(int tid, client_ptr_t proc)
{
    union generic_request r = {0};
    r.request_header.req = REQ_set_hook;
    r.set_hook_request.tid = tid;
    r.set_hook_request.id = WH_CBT;
    r.set_hook_request.proc = proc;
    r.set_hook_request.unicode = 1;
    r.set_hook_request.flags = WINEVENT_INCONTEXT;
    r.set_hook_request.event_min = EVENT_MIN;
    r.set_hook_request.event_max = EVENT_MAX;
    return r;
}
int main(void)
{
    WCHAR name[] = {'m','o','d'};
    int index = WH_CBT - WH_MINHOOK;
    union generic_request start = {0}, finish = {0}, remove = {0}, next = {0};
    start.request_header.req = REQ_start_hook_chain;
    start.start_hook_chain_request.id = WH_CBT;
    start.start_hook_chain_request.event = EVENT_MIN;
    finish.request_header.req = REQ_finish_hook_chain;
    finish.finish_hook_chain_request.id = WH_CBT;
    remove.request_header.req = REQ_remove_hook;
    next.request_header.req = REQ_get_hook_info;
    next.get_hook_info_request.get_next = 1;
    next.get_hook_info_request.event = EVENT_MIN;
    assert(!call(0,start,0,0,0).start_hook_chain_reply.proc);
    call(0,install(8,1),0,0,STATUS_NOT_SUPPORTED);
    call(0,install(0,1),0,0,STATUS_NOT_SUPPORTED);
    call(0,install(4,1),name,1,STATUS_INVALID_PARAMETER);
    call(0,install(4,0),0,0,STATUS_INVALID_PARAMETER);
    fail=1;
    call(0,install(4,1),0,0,STATUS_NO_MEMORY);
    fail=0;
    assert(!shm[0].hooks_count[index]);
    unsigned a=call(0,install(4,0x111),name,sizeof(name),0).set_hook_reply.handle;
    unsigned b=call(0,install(4,0x222),0,0,0).set_hook_reply.handle;
    assert(a && b && a!=b && shm[0].hooks_count[index]==2);
    call(1,install(8,0x333),0,0,0);
    assert(shm[1].hooks_count[index]==1);
    assert(call(0,start,0,0,0).start_hook_chain_reply.handle==b);
    assert(call(0,start,0,0,0).start_hook_chain_reply.proc==0x222);
    remove.remove_hook_request.handle=b;
    call(1,remove,0,0,STATUS_INVALID_HANDLE);
    call(0,remove,0,0,0);
    call(0,remove,0,0,STATUS_INVALID_HANDLE);
    assert(!freed && shm[0].hooks_count[index]==1);
    next.get_hook_info_request.handle=b;
    union generic_reply found=call(0,next,0,0,0);
    assert(found.get_hook_info_reply.handle==a && found.get_hook_info_reply.proc==0x111);
    assert(found.reply_header.reply_size==sizeof(name) && !memcmp(module,name,sizeof(name)));
    call(0,finish,0,0,0);
    assert(!freed);
    call(0,finish,0,0,0);
    assert(freed==1);
    call(0,next,0,0,STATUS_INVALID_HANDLE);
    remove.remove_hook_request.handle=0;
    remove.remove_hook_request.id=WH_CBT;
    remove.remove_hook_request.proc=0x111;
    call(0,remove,0,0,0);
    assert(!shm[0].hooks_count[index] && !call(0,start,0,0,0).start_hook_chain_reply.handle);
    assert(call(1,start,0,0,0).start_hook_chain_reply.proc==0x333);
    horizon_hook_destroy(hooks[0]);
    horizon_hook_destroy(hooks[1]);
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
print('Wine hook server passed focus hooks, nested removal, queue isolation and teardown')
