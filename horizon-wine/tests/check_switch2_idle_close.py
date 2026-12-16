"""Closing an idle client consumes its parked Wine connection exactly once."""
from pathlib import Path
import subprocess
import tempfile

source = (Path(__file__).resolve().parents[2] / 'dlls/ntdll/unix/horizon.c').read_text()
start = source.index('static void horizon_finish_connection(')
fixture = r'''
#include <assert.h>
#include <pthread.h>
#include <stdlib.h>
#define __SWITCH2__ 1
struct horizon_server_connection { int request_fd, reply_fd, wait_fd, thread; };
struct horizon_pipe {
    pthread_mutex_t mutex;
    int write_open, used;
    struct horizon_server_connection *parked;
};
static struct horizon_pipe pipe_state = {PTHREAD_MUTEX_INITIALIZER, 1, 0, NULL};
static pthread_mutex_t horizon_server_objects_mutex = PTHREAD_MUTEX_INITIALIZER;
static struct horizon_server_connection *horizon_server_current;
static struct { int connections; } horizon_lifecycle = {1};
static int closed, resumed, finished;
static struct horizon_pipe *horizon_pipe_from_fd(int fd) { return fd == 1 ? &pipe_state : NULL; }
static int close(int fd) {
    assert(!pthread_mutex_trylock(&pipe_state.mutex));
    if (fd == 1 && pipe_state.parked) resumed++;
    assert(!(closed & (1 << fd)));
    closed |= 1 << fd;
    pthread_mutex_unlock(&pipe_state.mutex);
    return 0;
}
static void horizon_server_end_thread_locked(struct horizon_server_connection *c) {
    assert(c == horizon_server_current && closed == 30);
    finished++;
}
''' + source[start:source.index('static void *horizon_server_thread( void *param )\n{',start)] + r'''
int main(void) {
    struct horizon_server_connection prev = {0};
    struct horizon_server_connection *c = malloc(sizeof(*c));
    *c = (struct horizon_server_connection){2, 3, 4, 1};
    horizon_server_current = &prev;
    assert(!horizon_close_worker_request(1) && closed == 2 && !finished);
    closed = 0;
    pipe_state.used = 1;
    pipe_state.parked = c;
    assert(!horizon_close_worker_request(1) && resumed == 1 && !finished);
    closed = resumed = pipe_state.used = 0;
    assert(horizon_close_worker_request(1));
    assert(wine_nx_inline_closes == 1 && finished == 1 && !resumed && !pipe_state.parked);
    assert(!horizon_lifecycle.connections && horizon_server_current == &prev);
}
'''
with tempfile.TemporaryDirectory() as tmp:
    exe = Path(tmp) / 'idle-close'
    subprocess.run(['cc','-std=gnu11','-pthread','-Wall','-Wextra','-Werror',
                    '-fsanitize=address,undefined','-x','c','-','-o',exe],
                   input=fixture,text=True,check=True)
    subprocess.run([exe],check=True)
