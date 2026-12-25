#!/usr/bin/env python3
"""Exercise the actual Horizon close handler with host files and a handle fixture,
and the handle table it goes through: the list and Wine table of
horizon_server_link_handle_locked, horizon_server_unlink_handle_locked and
horizon_server_find_handle_locked."""
from pathlib import Path
from wine_handle_fixture import object_header, table
import subprocess
import tempfile
root = Path(__file__).resolve().parents[2]
source = (root / 'dlls/ntdll/unix/horizon.c').read_text()

def function(name):
    start = source.index(name)
    brace = source.index('{', start)
    depth = 1
    end = brace + 1
    while depth:
        depth += (source[end] == '{') - (source[end] == '}')
        end += 1
    return source[start:end]

fixture = r'''
#include <assert.h>
#define horizon_ref_count(o) ((o)->refs)
#define horizon_handle_count(o) ((o)->refs)
#include <errno.h>
#include <fcntl.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#define HORIZON_STATUS_SUCCESS 0
#define HORIZON_STATUS_INVALID_HANDLE 0xc0000008u
#define HORIZON_SERVER_OBJECT_DESKTOP 4
#define HORIZON_SERVER_OBJECT_WINSTATION 5
#define HORIZON_STATUS_DEVICE_BUSY 0x80000011u
#define HORIZON_STATUS_ACCESS_DENIED 0xc0000022u
#define HORIZON_STATUS_OBJECT_TYPE_MISMATCH 0xc0000024u
static unsigned horizon_thread_desktop, horizon_process_winstation;
#define HORIZON_SERVER_OBJECT_FILE 1
#define HORIZON_SERVER_OBJECT_COMPLETION 2
#define HORIZON_SERVER_OBJECT_SOCK 3
#define HORIZON_SERVER_OBJECT_NAMED_PIPE 12
/* Closing a socket ends what waits on it (check_horizon_async_sockets.py); no socket here. */
static struct { void *head; } horizon_asyncs;
static unsigned long long horizon_async_now(void) { return 0; }
static unsigned horizon_async_cancel(void *list, unsigned pid, unsigned sock, unsigned long long iosb, unsigned tid,
                                     unsigned long long now, int closing) {
    (void)list; (void)pid; (void)sock; (void)iosb; (void)tid; (void)now; (void)closing; return 0; }
#define horizon_trace(...) ((void)0)
''' + object_header + r'''
struct horizon_server_object {
    struct object wine; unsigned refs, linked_handles, file_options; int type; char *file_name; int file_is_dir, file_fd, file_delete, completion_closed; void *reg_key; };
struct horizon_server_handle_entry { unsigned handle; struct horizon_server_object *object; struct horizon_server_handle_entry *next, **pprev; };
static struct horizon_server_handle_entry *horizon_server_handles;

static pthread_mutex_t horizon_server_objects_mutex = PTHREAD_MUTEX_INITIALIZER;
static int horizon_registry;
static void horizon_reg_handle_closed(int *reg, void *key, unsigned handle) { (void)reg; (void)key; (void)handle; }
static void horizon_sync_notify_async_locked(void) {}
static void horizon_sync_notify_object_locked(struct horizon_server_object *o, int satisfy) {
    (void)o; assert(!satisfy);
}
static unsigned horizon_server_errno_status(int e) { return 0xc0000000u | e; }
static void horizon_server_free_object(struct horizon_server_object *o) { if (o->file_fd != -1) close(o->file_fd); free(o->file_name); free(o); }
static int expected_closed_fd = -1;
static int checked_unlink(const char *path) {
    if (expected_closed_fd != -1) assert(fcntl(expected_closed_fd, F_GETFD) == -1 && errno == EBADF);
    return unlink(path);
}
#define unlink checked_unlink
'''
fixture += table('horizon_server_free_object(object);')
helpers = '\n'.join(function(name) for name in (
    'static struct horizon_server_handle_entry *horizon_server_find_handle_locked(',
    'static int horizon_server_link_handle_locked(',
    'static void horizon_server_unlink_handle_locked(',
    'static int horizon_server_object_has_handles_locked(',
    'static unsigned int horizon_server_close_object_handle_locked(',
    'static unsigned int horizon_close_user_handle(')) + '\n'
setup = r'''
static void setup(const char *name, unsigned options, int directory, int duplicates)
{
    struct horizon_server_object *o = calloc(1, sizeof(*o));
    o->file_fd = open(name, O_RDONLY); expected_closed_fd = o->file_fd; o->type = HORIZON_SERVER_OBJECT_FILE;
    o->file_options = options; o->file_name = strdup(name); o->file_is_dir = directory;
    for (int i = 1; i <= duplicates; i++) {
        struct horizon_server_handle_entry *h = calloc(1, sizeof(*h));
        h->object = o; assert(horizon_server_link_handle_locked(h)); assert(h->handle == HORIZON_HANDLE_BASE + 4u * i);
    }
}

/* Every entry is in the list once, in the table once, and the back links agree. */
static unsigned check_table(void)
{
    unsigned count = 0, occupied = 0, i;
    struct horizon_server_handle_entry *e, **pprev = &horizon_server_handles;

    for (e = horizon_server_handles; e; pprev = &e->next, e = e->next, count++) {
        assert(e->pprev == pprev);
        assert(horizon_server_find_handle_locked(e->handle) == e);
    }
    for (i = 0; (int)i <= horizon_handles.last; i++)
        if (horizon_handles.entries[i].ptr) {
            assert(horizon_handles.entries[i].node->handle == HORIZON_HANDLE_BASE + index_to_handle(i));
            occupied++;
        }
    assert(count == occupied);
    return count;
}

/* Handles as the server allocates them (recycling slots), added and removed
 * in a random order, as a long session opens and closes them. */
static void stress_table(void)
{
    enum { SLOTS = 20000 };
    static struct horizon_server_handle_entry *live[SLOTS];
    static struct horizon_server_object object = {.refs=1};
    unsigned rng = 1, live_count = 0, i;

    for (i = 0; i < 40 * SLOTS; i++) {
        unsigned slot;
        rng = rng * 1103515245 + 12345;
        slot = (rng >> 8) % SLOTS;
        if (live[slot]) {
            horizon_server_unlink_handle_locked(live[slot]);
            assert(!horizon_server_find_handle_locked(live[slot]->handle));
            free(live[slot]);
            live[slot] = NULL;
            live_count--;
        } else {
            live[slot] = calloc(1, sizeof(*live[slot]));
            live[slot]->object = &object;
            assert(horizon_server_link_handle_locked(live[slot]));
            live_count++;
        }
        if (i % 50000 == 0) assert(check_table() == live_count);
    }
    assert(check_table() == live_count);
    for (i = 0; i < SLOTS; i++) if (live[i]) { horizon_server_unlink_handle_locked(live[i]); free(live[i]); }
    assert(!horizon_server_handles && check_table() == 0);
    assert(object.refs == 1 && !object.linked_handles && horizon_handles.last == -1);
}
'''
tests = r'''
int main(void)
{
    assert(horizon_find_process_locked(0) == &horizon_root_process);
    char path[] = "/tmp/wine-nx-delete-XXXXXX";
    stress_table();
    int fd = mkstemp(path); assert(fd >= 0); close(fd);
    setup(path, 0, 0, 1);
    assert(!horizon_server_close_object_handle(0x104) && access(path, F_OK) == 0);
    setup(path, 0, 0, 2);
    struct horizon_server_object *desktop = horizon_server_find_handle_locked(0x104)->object;
    desktop->type = HORIZON_SERVER_OBJECT_DESKTOP;
    horizon_thread_desktop = 0x104;
    assert(horizon_close_user_handle(0x104, HORIZON_SERVER_OBJECT_WINSTATION) == HORIZON_STATUS_OBJECT_TYPE_MISMATCH);
    assert(horizon_close_user_handle(0x104, HORIZON_SERVER_OBJECT_DESKTOP) == HORIZON_STATUS_DEVICE_BUSY);
    assert(horizon_server_close_object_handle(0x104) == STATUS_HANDLE_NOT_CLOSABLE);
    assert(horizon_server_close_object_handle(0x107) == STATUS_HANDLE_NOT_CLOSABLE);
    assert(!horizon_close_user_handle(0x108, HORIZON_SERVER_OBJECT_DESKTOP));
    horizon_thread_desktop = 0;
    assert(!horizon_close_user_handle(0x104, HORIZON_SERVER_OBJECT_DESKTOP));
    setup(path, 0, 0, 1);
    horizon_server_find_handle_locked(0x104)->object->type = HORIZON_SERVER_OBJECT_WINSTATION;
    horizon_process_winstation = 0x104;
    assert(horizon_close_user_handle(0x104, HORIZON_SERVER_OBJECT_WINSTATION) == HORIZON_STATUS_ACCESS_DENIED);
    horizon_process_winstation = 0;
    assert(!horizon_close_user_handle(0x104, HORIZON_SERVER_OBJECT_WINSTATION));
    setup(path, 0x1000, 0, 2);
    horizon_inherit_handle_locked(0x104, OBJ_INHERIT);
    assert(horizon_handle_flags_locked(0x104, ~0u, HANDLE_FLAG_PROTECT_FROM_CLOSE) == HANDLE_FLAG_INHERIT);
    assert(horizon_server_close_object_handle(0x104) == STATUS_HANDLE_NOT_CLOSABLE);
    assert(check_table() == 2 && access(path, F_OK) == 0);
    assert(horizon_handle_flags_locked(0x105, ~0u, 0) == HANDLE_FLAG_PROTECT_FROM_CLOSE);
    assert(!horizon_server_close_object_handle(0x106) && access(path, F_OK) == 0);
    assert(!horizon_server_close_object_handle(0x108) && access(path, F_OK) == -1 && errno == ENOENT);
    assert(horizon_server_close_object_handle(0x108) == HORIZON_STATUS_INVALID_HANDLE);
    /* Trying file unlink on a directory must not silently succeed. */
    assert(mkdir(path, 0700) == 0);
    setup(path, 0x1000, 0, 1);
    assert(horizon_server_close_object_handle(0x104) != 0 && access(path, F_OK) == 0);
    setup(path, 0x1000, 1, 1);
    assert(!horizon_server_close_object_handle(0x104) && access(path, F_OK) == -1);
    assert(check_table() == 0);
    puts("Horizon close: handle table under random opens and closes, normal close, final duplicate deletion, error propagation and directory deletion passed");
}
'''
with tempfile.TemporaryDirectory(prefix='wine-nx-delete-test-') as tmp:
    c = Path(tmp) / 'test.c'
    exe = Path(tmp) / 'test'
    c.write_text('#include <sys/stat.h>\n' + fixture + helpers + setup + function('static unsigned int horizon_server_close_object_handle(') + tests)
    subprocess.run(['clang', '-Wall', '-Wextra', '-Werror', '-fsanitize=address,undefined', str(c), '-o', str(exe)], check=True)
    subprocess.run([str(exe)], check=True)
