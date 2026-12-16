"""Exercise the actual startup dialog guard and framebuffer failure handling."""
from pathlib import Path
import tempfile, subprocess

source = (Path(__file__).resolve().parents[1] / "source/runtime.c").read_text()
start = source.index("#define LOAD_DIALOG_NOTICE")
end = source.index("/* Acquire the back buffer", start)
code = r'''
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <pthread.h>
#include <assert.h>
#include <unistd.h>
#define __SWITCH2__ 1
#define RUNTIME_LOGS "."
#define log_line(...) ((void)0)
#define startup_set(x) ((void)0)
#define consoleExit(x) ((void)0)
#define R_FAILED(x) ((x)!=0)
#define armTicksToNs(x) (x)
#define armGetSystemTick() tick
#define framebufferCreate(...) (++attempts,create_rc)
#define framebufferMakeLinear(...) linear_rc
#define framebufferClose(...) (++closed)
#define wine_nx_request_quit(x) (++quit)
#define startup_successful_presents() presents
#define wine_nx_compositor_frames_fast() compositor
typedef uint64_t u64;
typedef unsigned Result;
static u64 tick=1;
static int wine_nx_fb_ready,wine_nx_gl_window,wine_nx_fb_frames,wine_nx_console_active;
#define WINE_NX_FB_W 1280
#define WINE_NX_FB_H 720
static int runtime_steam_load_failed;
static int presents,compositor,attempts,create_rc,linear_rc,closed,quit;
static pthread_mutex_t wine_nx_fb_mutex=PTHREAD_MUTEX_INITIALIZER;
#ifdef __SWITCH2__
''' + source[start:end] + r'''
int main(void) {
    void *win=(void *)1;
    const char *error="Steam Error | OK | Application load error 6:0000065432";
    create_rc=0x2559;
    assert(wine_nx_fb_init()==-1 && wine_nx_fb_init()==-1 && attempts==1);
    wine_nx_note_load_dialog(win,"Other dialog",0);
    assert(!popup_needs_presenter(win));
    wine_nx_note_load_dialog(win,"Message | OK",1);
    assert(popup_needs_presenter(win) && !popup_needs_presenter((void *)2));
    wine_nx_gl_window=1;assert(!popup_needs_presenter(win));wine_nx_gl_window=0;
    compositor=1;assert(!popup_needs_presenter(win));compositor=0;
    popup_presenter=1;tick+=500000000;
    assert(wine_nx_fb_init()==-1 && attempts==1);
    popup_presenter=0;
    wine_nx_dialog_hidden(win);
    assert(!popup_needs_presenter(win));
    wine_nx_failed_dialog_frame(win);
    wine_nx_note_load_dialog(win,error,1);
    wine_nx_failed_dialog_frame((void *)2);
    wine_nx_gl_window=1;wine_nx_failed_dialog_frame(win);wine_nx_gl_window=0;
    presents=1;wine_nx_failed_dialog_frame(win);presents=0;
    compositor=1;wine_nx_failed_dialog_frame(win);compositor=0;
    assert(!quit && access(LOAD_DIALOG_NOTICE,F_OK));
    wine_nx_failed_dialog_frame(win);wine_nx_failed_dialog_frame(win);
    assert(!popup_needs_presenter(win));
    assert(runtime_steam_load_failed && quit==1 && !access(LOAD_DIALOG_NOTICE,F_OK));
    assert(!unlink(LOAD_DIALOG_NOTICE));
    tick+=500000000;
    assert(wine_nx_fb_init()==-1 && attempts==1);
    wine_nx_dialog_hidden(win);
    assert(quit==1);
    runtime_steam_load_failed=0;
    wine_nx_failed_dialog_frame(win);
    assert(quit==1 && access(LOAD_DIALOG_NOTICE,F_OK));
    wine_nx_note_load_dialog(win,error,1);
    wine_nx_dialog_hidden((void *)2);
    wine_nx_failed_dialog_frame(win);
    assert(quit==2 && !unlink(LOAD_DIALOG_NOTICE));
    runtime_steam_load_failed=0;
    tick+=500000000;create_rc=0;linear_rc=1;
    assert(wine_nx_fb_init()==-1 && closed==1 && !wine_nx_fb_ready);
    tick+=500000000;linear_rc=0;
    assert(!wine_nx_fb_init() && wine_nx_fb_ready && !fb_failure_tick);
    wine_nx_note_load_dialog(win,error,1);wine_nx_failed_dialog_frame(win);
    assert(quit==2);
}
'''
with tempfile.TemporaryDirectory() as d:
    subprocess.run(['cc','-fsanitize=address,undefined','-x','c','-','-o','test'],cwd=d,input=code,text=True,check=True)
    subprocess.run(['./test'],cwd=d,check=True)
