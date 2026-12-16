#!/usr/bin/env python3
"""Quit requests must let a thread leave all uninterrupted sections first."""
from pathlib import Path
import subprocess
import tempfile

root = Path(__file__).resolve().parents[2]
server = (root / 'dlls/ntdll/unix/server.c').read_text()
runtime = (root / 'horizon-wine/source/runtime.c').read_text()
start = server.index('#ifdef __SWITCH__\nstatic __thread unsigned int uninterrupted_section_depth;')
end = server.index(' *              wait_select_reply', start)
sections = server[start:server.rindex('/***********************************************************************', start, end)]
start = runtime.index('void wine_nx_quit_point( void )\n{')
quit_guard = runtime[start:runtime.index('    if (!quit_jump_ready', start)]

fixture = r'''
#include <assert.h>
#include <pthread.h>
#include <signal.h>
typedef int BOOL;
#define wine_pthread_sigmask pthread_sigmask
#define mutex_lock pthread_mutex_lock
#define mutex_unlock pthread_mutex_unlock
static sigset_t server_block_set;
static volatile int wine_nx_quit_requested;
static __thread int quit_points;
''' + sections + quit_guard + r'''
    (void)left;
    (void)i;
    quit_points++;
}
static void *other_thread(void *arg)
{
    (void)arg;
    wine_nx_quit_point();
    assert(quit_points == 1);
    return NULL;
}
int main(void)
{
    pthread_mutex_t outer = PTHREAD_MUTEX_INITIALIZER, inner = PTHREAD_MUTEX_INITIALIZER;
    sigset_t outer_signals, inner_signals;
    pthread_t thread;
    sigemptyset(&server_block_set);
    wine_nx_quit_point();
    assert(!quit_points);
    wine_nx_quit_requested = 1;
    server_enter_uninterrupted_section(&outer, &outer_signals);
    server_enter_uninterrupted_section(&inner, &inner_signals);
    wine_nx_quit_point();
    assert(!quit_points);
    assert(!pthread_create(&thread, NULL, other_thread, NULL));
    assert(!pthread_join(thread, NULL));
    server_leave_uninterrupted_section(&inner, &inner_signals);
    wine_nx_quit_point();
    assert(!quit_points);
    server_leave_uninterrupted_section(&outer, &outer_signals);
    wine_nx_quit_point();
    assert(quit_points == 1);
}
'''

with tempfile.TemporaryDirectory() as tmp:
    source = Path(tmp) / 'quit.c'
    executable = Path(tmp) / 'quit'
    source.write_text(fixture)
    subprocess.run(['cc', '-std=gnu11', '-Wall', '-Wextra', '-Werror', '-pthread',
                    '-D__SWITCH__', str(source), '-o', str(executable)], check=True)
    subprocess.run([str(executable)], check=True)

# A helper not in the program registry must not satisfy the barrier.
profile = (root / 'horizon-wine/source/thread_profile.c').read_text()
start = profile.index('void wine_nx_thread_parked( int parked )')
end = profile.index('unsigned int wine_nx_threads_program( void )', start)
barrier = r'''
#include <assert.h>
#include <pthread.h>
typedef unsigned int Handle;
#define NX_PROF_MAX_THREADS 5
static Handle current;
static Handle threadGetCurHandle(void) { return current; }
static pthread_mutex_t registry_mutex = PTHREAD_MUTEX_INITIALIZER;
static struct { Handle handle; char kind; int parked; } registry[] = {
    {1,'w',0}, {2,'w',0}, {3,'s',0}, {4,'c',0}, {0,0,0}
};
''' + profile[start:end] + r'''
int main(void)
{
    unsigned total = 0;
    current = 2; wine_nx_thread_parked(1);
    current = 4; wine_nx_thread_parked(1);
    current = 5; wine_nx_thread_parked(1);
    current = 1;
    assert(wine_nx_threads_parked(&total) == 1 && total == 2);
    current = 3; wine_nx_thread_parked(1);
    current = 1;
    assert(wine_nx_threads_parked(&total) == 2 && total == 2);
    pthread_mutex_lock(&registry_mutex);
    assert(wine_nx_threads_parked(&total) == -1);
    pthread_mutex_unlock(&registry_mutex);
    current = 2; wine_nx_thread_parked(0);
    current = 1;
    assert(wine_nx_threads_parked(&total) == 1 && total == 2);
}
'''
with tempfile.TemporaryDirectory() as tmp:
    source = Path(tmp) / 'barrier.c'
    executable = Path(tmp) / 'barrier'
    source.write_text(barrier)
    subprocess.run(['cc', '-std=gnu11', '-Wall', '-Wextra', '-Werror', '-pthread',
                    str(source), '-o', str(executable)], check=True)
    subprocess.run([str(executable)], check=True)
print('Quit guard and registry parking barrier passed')
