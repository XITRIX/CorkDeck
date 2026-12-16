"""Replay WoW64 dialog text, geometry and callback conversion on the host."""
from pathlib import Path
import re
import subprocess
import tempfile

root = Path(__file__).resolve().parents[2]
src = (root / 'dlls/wow64win/user.c').read_text()
hdr = (root / 'dlls/wow64win/wow64win_private.h').read_text()
bridge = (root / 'dlls/wow64win/syscall.c').read_text()

def section(s, start, end):
    a = s.index(start)
    return s[a:s.index(end, a)]

policy = section(src, 'static BOOL message_buffer_lparam', 'static void win_proc_params_64to32')
callback = section(src, 'static void win_proc_params_64to32', 'static void createstruct_32to64')
message = section(src, 'static LRESULT message_call_32to64', '    case WM_NCCREATE:')
geometry = section(src, 'NTSTATUS WINAPI wow64_NtUserCallHwndParam(', '    case NtUserCallHwndParam_SendHardwareInput:')
constants = re.findall(r'case (\w+):', policy + geometry)
fixture = r'''
#include <stdint.h>
#include <string.h>
#include <assert.h>
#include "guest_image.h"
typedef uint32_t ULONG, UINT, DWORD, BOOL;
typedef uintptr_t ULONG_PTR, DWORD_PTR, UINT_PTR, HWND, WPARAM, LPARAM, LRESULT, NTSTATUS;
#define TRUE 1
#define FALSE 0
#define WINAPI
#define HandleToUlong(x) ((ULONG)(x))
#define PtrToUlong(x) ((ULONG)(uintptr_t)(x))
#define LongToHandle(x) ((uintptr_t)(x))
struct win_proc_params { void *func; HWND hwnd; UINT msg; WPARAM wparam; LPARAM lparam;
    UINT ansi, ansi_dst, mapping, dpi_context; void *procA, *procW; };
struct win_proc_params32 { ULONG func, hwnd, msg, wparam, lparam, ansi, ansi_dst, mapping, dpi_context, procA, procW; };
struct get_window_rects_params { void *rect; UINT dpi; };
struct get_scroll_info_params { int bar; void *info; };
struct map_window_points_params { HWND hwnd_to; void *points; UINT count, dpi; };
static UINT get_ulong(UINT **p) { return *(*p)++; }
static HWND get_handle(UINT **p) { return *(*p)++; }
struct nx_guest_image __wine_nx_guest_image_v1;
''' + 'enum { WM_COMMAND=1000, WM_USER, ' + ','.join(constants) + ' };\n'
fixture += section(bridge,'void *nx_guest_ptr( ULONG p )','\n#endif')
fixture += section(hdr,'static inline ULONG nx_guest_addr(', '#else')
fixture += policy + callback + message + r'''
    default: return lparam;
    }
}
static NTSTATUS NtUserCallHwndParam(HWND hwnd, UINT_PTR param, DWORD code) {
    if (code == NtUserCallHwndParam_GetWindowRect) {
        struct get_window_rects_params *r = (void *)param;
        assert(r->dpi == 96);
        return (uintptr_t)r->rect;
    }
    return param;
}
''' + geometry + r'''
    default: return NtUserCallHwndParam(hwnd, param, code);
    }
}
static ULONG round_trip(UINT msg, ULONG input, uintptr_t expected) {
    struct win_proc_params native = {0};
    struct win_proc_params32 guest;
    native.msg = msg;
    native.lparam = message_call_32to64(0x10042, msg, 0, input, 0, 0, 1);
    assert(native.lparam == expected);
    win_proc_params_64to32(&native, &guest);
    return guest.lparam;
}
int main(void) {
    const ULONG p = 0x726286, real = 0xe2c6286;
    assert(round_trip(WM_SETTEXT,p,p)==p);
    __wine_nx_guest_image_v1=(struct nx_guest_image){0x400000,0xdfa0000,0xb26000};
    assert(round_trip(WM_SETTEXT,p,real)==p);
    assert(round_trip(WM_GETTEXT,p,real)==p);
    assert(round_trip(EM_REPLACESEL,p,real)==p);
    assert(round_trip(WM_SETTEXT,0,0)==0);
    assert(round_trip(WM_GETTEXT,0x1069dc44,0x1069dc44)==0x1069dc44);
    assert(round_trip(WM_COMMAND,p,p)==p && round_trip(WM_USER,p,p)==p);
    UINT args[] = {0x10042,p,NtUserCallHwndParam_GetWindowThread};
    assert(wow64_NtUserCallHwndParam(args)==real);
    args[2]=0xffff;
    assert(wow64_NtUserCallHwndParam(args)==p);
    return 0;
}
'''
with tempfile.TemporaryDirectory() as d:
    exe = Path(d) / 'dialog'
    subprocess.run(['cc','-std=c11','-fsanitize=address,undefined','-I',str(root/'horizon-wine/fex'),
                    '-x','c','-','-o',str(exe)],input=fixture,text=True,check=True)
    subprocess.run([exe],check=True)
print('WoW64 dialog buffers, callbacks, scalar messages and window output pointers passed')
