"""Run Wine's GL thread detach and rebind code with a fake Unix driver."""
from pathlib import Path
import tempfile
import subprocess

source = (Path(__file__).resolve().parents[2] / "dlls/opengl32/wgl.c").read_text()
start = source.index('BOOL WINAPI wglMakeCurrent( HDC')
end = source.index('\n}', source.index('BOOL WINAPI wglMakeContextCurrentARB(', start)) + 2
detach = source.index('    case DLL_THREAD_DETACH:', source.index('BOOL WINAPI DllMain('))
fixture = r"""
#include <assert.h>
#include <stdlib.h>
#define WINAPI
#define TRUE 1
#define FALSE 0
#define TRACE(...)
#define WARN(...)
#define ERROR_INVALID_HANDLE 1
#define ERROR_BUSY 2
#define WINE_GL_RESERVED_FORMATS_PTR 2
#define DLL_PROCESS_DETACH 0
#define DLL_THREAD_DETACH 3
typedef void *HGLRC, *HDC;
typedef int BOOL, NTSTATUS;
typedef struct { HGLRC glCurrentRC; void *glReserved1[3]; } TEB;
struct opengl_client_context { unsigned current_tid; };
struct context { struct opengl_client_context base; } ctx;
struct wglMakeContextCurrentARB_params { TEB *teb; HDC hDrawDC,hReadDC; HGLRC hglrc; int ret; };
static TEB peers[3];
static unsigned tid=1, owner, calls, fail;
#define NtCurrentTeb() (&peers[tid])
#define GetCurrentThreadId() tid
#define SetLastError(e) ((void)0)
#define RtlSetLastWin32Error(e) ((void)0)
#define UNIX_CALL(op,args) driver(args)
static int driver(struct wglMakeContextCurrentARB_params *p) {
    ++calls;
    if (fail || (owner && owner!=tid)) return -1;
    owner=p->hglrc ? tid : 0;
    p->ret=TRUE;
    return 0;
}
static struct context *get_current_context(void) { return peers[tid].glCurrentRC; }
static int get_context_from_handle(HGLRC h,HGLRC *out) { *out=h; return TRUE; }
static struct opengl_client_context *opengl_client_context_from_handle(HGLRC h) {
    return h ? &ctx.base : NULL;
}
BOOL wglMakeContextCurrentARB(HDC,HDC,HGLRC);
""" + source[start:end] + """
static int detach(int reason) {
    struct context *context;
    switch(reason) {
    case DLL_PROCESS_DETACH:
""" + source[detach:source.index('\n}',detach)+2] + r"""
int main(void) {
    assert(wglMakeCurrent(&ctx,&ctx));
    tid=2;
    assert(!wglMakeCurrent(&ctx,&ctx));
    tid=1;
    assert(detach(DLL_THREAD_DETACH) && !ctx.base.current_tid && !owner && !peers[1].glCurrentRC);
    tid=2;
    assert(wglMakeCurrent(&ctx,&ctx) && owner==2);
    assert(detach(DLL_PROCESS_DETACH) && calls==3 && !ctx.base.current_tid);
    fail=1;
    ctx.base.current_tid=2;
    assert(detach(DLL_THREAD_DETACH) && calls==4 && !ctx.base.current_tid);
}
"""
with tempfile.TemporaryDirectory() as tmp:
    exe = Path(tmp) / 'detach'
    subprocess.run(['cc','-std=c11','-fsanitize=address,undefined','-x','c','-','-o',exe],
                   text=True, input=fixture, check=True)
    subprocess.run([exe], check=True)
print("GL detach, busy owner, driver unbind, peer rebind and shutdown passed")
