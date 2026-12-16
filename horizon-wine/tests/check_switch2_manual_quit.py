#!/usr/bin/env python3
"""Exercise the actual Switch 2 quit request, watchdog and parking timeout."""
from pathlib import Path
import subprocess
import tempfile

runtime = (Path(__file__).resolve().parents[1] / 'source/runtime.c').read_text()

def section(start, end):
    first = runtime.index(start)
    return runtime[first:runtime.index(end, first)]

source = r'''
#include <assert.h>
#include <stdint.h>
#include <stdlib.h>
#include <setjmp.h>
#define __SWITCH2__ 1
typedef uint64_t u64;
static u64 now = 123;
static volatile int wine_nx_quit_requested;
static int phase, wakes, writes, stopped;
static jmp_buf exited;
static u64 armGetSystemTick(void) { return now; }
static u64 armTicksToNs(u64 ticks) { return ticks; }
static void svcExitProcess(void) { longjmp(exited, 1); }
static void hen_health_phase(int value) { phase = value; }
static void wine_nx_threads_report_unparked(void) { assert(phase == 9); }
static void wine_nx_threads_wake(void) { wakes++; }
static void wine_nx_sd_cache_flush(void) { writes++; }
static int health_error, watch_error, sockets, watches, __nx_applet_exit_mode;
static int hen_health_stop(void) { stopped++; return !health_error; }
static void socketExit(void) { assert(stopped == 1); sockets++; }
static int stop_stall_watch(void) { assert(sockets == 1); watches++; return !watch_error; }
static void exit_host_process(int rc) { assert(rc == 0); svcExitProcess(); }
static void (*fallback)(int);
static void envSetExitFuncPtr(void (*fn)(int)) { fallback = fn; }
#define log_line(...) ((void)0)
static int log_flusher_thread, closed, wait_error;
#define R_FAILED(rc) ((rc) != 0)
static int waiterForThread(int *thread) { assert(thread == &log_flusher_thread); return 42; }
static int waitSingle(int handle, u64 timeout) {
    assert(handle == 42 && timeout == 2000000000ULL);
    return wait_error;
}
static void threadClose(int *thread) { assert(thread == &log_flusher_thread); closed++; }
static void log_step(const char *reason) { assert(reason && *reason); }
''' + section('static int finish_host_application(', '#endif') + '''
static int finish_game(int still_lent) {
''' + section('    if (still_lent)\n        return finish_host_application(', '#endif') + '''
    return 2;
}
''' + section(
    'static void join_switch2_flusher( void )', '#endif') + section('static u64 manual_quit_tick;', '#endif') + section(
    'static void request_shutdown(', '/* Wine calls this where') + '''
static void watch(void) {
    do {
''' + section('            u64 requested = __atomic_load_n( &manual_quit_tick', '            if (!__atomic_load_n( &game_diagnostics_active') + '''
    } while (0);
}
static void timeout(void) {
''' + section('        if (manual_quit())\n        {\n            /* Never tear down images', '#endif') + '''
}
#define QUIT_JOIN_MAX 256
static int quit_release_limit, batches;
static int wine_nx_threads_program(void) { return quit_release_limit < 72; }
static void svcSleepThread(u64 ns) {
    ++batches;
    assert(ns == 10000000 && quit_release_limit == batches * 4);
}
static void release_workers(void) {
    int i;
''' + section('    for (i = 0; i < 200 && wine_nx_threads_program();', '    if (manual_quit()) hen_health_phase( 12 );') + '''
#endif
    assert(batches == 18 && quit_release_limit == QUIT_JOIN_MAX);
}
int main(int argc, char **argv) {
    if (argc == 2 && argv[1][0] == 'g') {
        assert(finish_game(0) == 2 && !__nx_applet_exit_mode && !fallback && !writes);
        assert(finish_game(1) == 0 && __nx_applet_exit_mode == 1);
        assert(fallback == exit_host_process && writes == 1);
        assert(!sockets && !stopped && !watches);
        return 0;
    }
    if (argc == 2 && argv[1][0] != 'd') {
        int failed = argv[1][0] == 'u';
        health_error = argv[1][0] == 'h';
        watch_error = argv[1][0] == 'w';
        if (!setjmp(exited)) {
            assert(finish_manual_quit(failed) == 0);
            assert(!failed && !health_error && !watch_error);
            assert(phase == 7 && stopped == 1 && sockets == 1 && watches == 1);
            assert(__nx_applet_exit_mode == 1 && fallback == exit_host_process && writes == 1);
        } else {
            assert(failed || health_error || watch_error);
            assert(phase == (failed ? 11 : 7) && stopped == 1);
            assert(sockets == watch_error && watches == watch_error);
            assert(!__nx_applet_exit_mode && !fallback && !writes);
        }
        return 0;
    }
    if (argc == 4) {
        join_switch2_flusher();
        assert(closed == 1 && !phase && !stopped);
        wait_error = 1;
        if (!setjmp(exited)) {
            join_switch2_flusher();
            abort();
        }
        assert(closed == 1 && phase == 10 && stopped == 1 && !writes);
        return 0;
    }
    if (argc == 1) {
        request_shutdown("natural", 0);
        wine_nx_request_quit("late chord");
        assert(!manual_quit() && wakes == 1 && wine_nx_quit_requested);
        timeout();
        assert(!writes && !stopped);
        return 0;
    }
    wine_nx_request_quit("chord");
    assert(manual_quit() && phase == 1 && wine_nx_quit_requested && !wakes);
    release_workers();
    now += 14999999999ULL;
    wine_nx_request_quit("repeated poll");
    watch();
    if (!setjmp(exited)) {
        if (argc == 2) { now++; watch(); }
        else timeout();
        abort();
    }
    if (argc == 2) assert(!writes && !stopped);
    else assert(phase == 9 && writes == 1 && stopped == 1);
}
'''
with tempfile.TemporaryDirectory() as tmp:
    exe = Path(tmp) / 'manual-quit'
    subprocess.run(['cc', '-std=gnu11', '-x', 'c', '-', '-o', exe],
                   text=True, input=source, check=True)
    for args in ([], ['deadline'], ['parking', 'timeout'], ['flusher', 'wait', 'timeout'],
                 ['clean'], ['game'], ['unmap'], ['health'], ['watch']):
        subprocess.run([exe, *args], check=True)
