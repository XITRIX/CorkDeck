"""Exercise the Switch 2 input hook registry with a mock user32 callback."""
import pathlib
import subprocess
import tempfile

src = (pathlib.Path(__file__).resolve().parents[2] / "dlls/win32u/hook.c").read_text()
registry = src[src.index("static __thread struct nx_input_hook"):].split("#endif")[0]
dispatch = src[src.index("static __thread INT nx_active_id"):].split("#endif")[0]
fixture = r"""
#include <assert.h>
#include <stdint.h>
#include <pthread.h>
#define ARRAY_SIZE(x) (sizeof(x)/sizeof(*x))
#define FALSE 0
#define TRUE 1
#define ERROR_INVALID_HOOK_HANDLE 1
#define ERROR_NOT_ENOUGH_MEMORY 2
#define WH_KEYBOARD 2
#define WH_MOUSE 7
typedef int BOOL, INT, LRESULT;
typedef unsigned UINT;
typedef uintptr_t ULONG_PTR, WPARAM, LPARAM;
typedef void *HHOOK;
typedef int (*HOOKPROC)(void);
struct win_hook_params { HHOOK handle; void *proc; int id,code; WPARAM wparam; LPARAM lparam; BOOL prev_unicode,next_unicode; };
static int error;
static void RtlSetLastWin32Error(int e){error=e;}
static LRESULT call_hook(struct win_hook_params *,void *,size_t,size_t,int);
""" + registry + dispatch + r"""
void wine_nx_runtime_trace(const char *msg){assert(msg);}
static int first(void){return 11;}
static int second(void){return 22;}
static int calls;
static LRESULT call_hook(struct win_hook_params *p,void *m,size_t size,size_t extra,int ansi){
    assert(p->code==1 && p->wparam==2 && p->lparam==3);
    assert(nx_active_id==2 && p->id==2);
    ++calls;
    if(p->proc==(void *)second){
        assert(!p->next_unicode);
        assert(nx_remove_hook(p->handle,0,NULL));
        nx_register_hook(2,second,TRUE);
        return nx_dispatch_hook(2,(UINT)(uintptr_t)p->handle,1,2,3,0,0);
    }
    assert(p->next_unicode && !p->prev_unicode);
    return ((HOOKPROC)p->proc)();
}
static void *other(void *arg){
    assert(!nx_find_hook(2,~0u,NULL));
    assert(!nx_remove_hook(arg,0,NULL));
    return NULL;
}
int main(void){
    pthread_t t;
    assert(nx_input_id(2)&&nx_input_id(7)&&!nx_input_id(3));
    HHOOK a=nx_register_hook(2,first,FALSE), b=nx_register_hook(2,second,TRUE);
    assert(a&&b&&a!=b);
    assert(!pthread_create(&t,NULL,other,a));
    assert(!pthread_join(t,NULL));
    assert(nx_dispatch_hook(2,~0u,1,2,3,TRUE,0)==11 && calls==2 && !nx_active_id);
    assert(!nx_remove_hook(b,0,NULL)&&error==1);
    assert(nx_remove_hook(NULL,2,second));
    assert(nx_remove_hook(a,0,NULL));
    assert(!nx_dispatch_hook(2,~0u,1,2,3,TRUE,0));
    for(unsigned i=0;i<16;i++)assert(nx_register_hook(7,first,TRUE));
    assert(!nx_register_hook(7,second,TRUE)&&error==2);
    assert(!nx_find_hook(2,~0u,NULL));
}
"""
with tempfile.TemporaryDirectory() as work:
    subprocess.run(["cc", "-x", "c", "-", "-pthread", "-fsanitize=address,undefined",
                    "-o", work + "/test"], input=fixture, text=True, check=True)
    subprocess.run([work + "/test"], check=True)
print("Input hook ordering, self-removal, thread isolation and capacity passed")
