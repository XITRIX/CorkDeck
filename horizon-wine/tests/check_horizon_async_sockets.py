#!/usr/bin/env python3
"""Run the Horizon server's overlapped socket path (dlls/ntdll/unix/horizon.c)
against real host sockets: listen, AcceptEx with and without the first data,
accept(), a recv that goes pending and completes when data comes, a completion
routine, cancelling by closing, and an ioctl done at once.

The Sims 2 Legacy's launcher emulation (anadius) and the game's own LSX client
are written on Asio, which on Windows is nothing but overlapped sockets on an
I/O completion port: it ties each socket to the port, queues AcceptEx and
WSARecv, and waits in GetQueuedCompletionStatus. Every case here is one where a
missing or extra packet leaves it waiting for good."""
from pathlib import Path
from wine_protocol import declarations, wire_struct
import re
import subprocess
import tempfile

root = Path(__file__).resolve().parents[2]
source = (root / 'dlls/ntdll/unix/horizon.c').read_text(errors='surrogateescape')
header = (root / 'dlls/ntdll/unix/horizon_async.h').read_text()
sockaddr_header = (root / 'dlls/ntdll/unix/horizon_sockaddr.h').read_text()


def definition(name):
    """The body of a static function, skipping its forward declaration."""
    for match in re.finditer(r'^static [^;{]*?\b' + name + r'\(', source, re.M):
        brace = source.index('{', match.end())
        if ';' in source[match.end():brace]:
            continue
        end, depth = brace + 1, 1
        while depth:
            depth += (source[end] == '{') - (source[end] == '}')
            end += 1
        return source[match.start():end]
    raise SystemExit(f'{name} not found')


defines = '\n'.join(line for line in source.splitlines()
                    if re.match(r'#define HORIZON_(STATUS_\w+ |APC_|ASYNC_STALE|NT_ERROR|WS_AF_INET6?\b|'
                                r'NAMED_PIPE_|AFD_POLL_(READ|OOB|WRITE)\b|IOCTL_AFD_WINE_(GET_INFO|[GS]ET_IPV6_V6ONLY)\b)', line))

# The select handler takes a result before anything else, and hands out a
# system APC before it would wait, but not before a signal-and-wait signals.
select = definition('horizon_server_handle_select')
assert select.index('horizon_server_async_result_locked') < select.index('for (int initial')
assert select.index('horizon_server_async_apc_locked') < select.index('HORIZON_SELECT_ALERTABLE')
assert select.index('horizon_server_signal_object_locked') < select.index('horizon_server_async_apc_locked')
# Closing a socket cancels what waits on it; the ioctl handler tells what ends at once.
assert 'horizon_async_cancel( &horizon_asyncs, horizon_process.id, handle' in definition('horizon_server_close_object_handle_locked')
ioctl = definition('horizon_server_handle_ioctl')
assert 'horizon_server_ioctl_start' in ioctl and 'horizon_server_ioctl_done' in ioctl
for code in ('LISTEN', 'WINE_ACCEPT', 'WINE_ACCEPT_INTO', 'WINE_SET_SO_REUSEADDR', 'WINE_SET_TCP_NODELAY'):
    assert f'case HORIZON_IOCTL_AFD_{code}:' in ioctl, code
# Ports can be tied to sockets.
assert 'HORIZON_SERVER_OBJECT_SOCK' in definition('horizon_server_find_io_object_locked')
assert 'horizon_server_find_io_object_locked' in definition('horizon_server_handle_set_completion_info')

functions = '\n\n'.join(definition(name) for name in (
    'horizon_sock_errno_status', 'horizon_ws_sockaddr_to_unix_for', 'horizon_ws_sockaddr_from_unix_as',
    'horizon_server_get_sock_fd', 'horizon_sock_ioctl_create',
    'horizon_sock_ioctl_family',
    'horizon_server_async_create_locked', 'horizon_server_async_free_locked',
    'horizon_pipe_message_take', 'horizon_pipe_stream_take', 'horizon_pipe_poll_read_locked', 'horizon_pipe_queue', 'horizon_pipe_connected_locked',
    'horizon_server_handle_socket_io', 'horizon_server_handle_set_async_direct_result',
    'horizon_server_handle_get_async_result',
    'horizon_sock_ioctl_connect',
    'horizon_server_accepted_sock_locked', 'horizon_sock_accept_output_locked',
    'horizon_sock_accept_async_locked', 'horizon_sock_connect_async_locked', 'horizon_sock_poll_asyncs_locked',
    'horizon_drop_process_asyncs_locked', 'horizon_sock_poll_process_asyncs_locked', 'horizon_sock_poll_all_asyncs_locked',
    'horizon_sock_ioctl_listen', 'horizon_sock_ioctl_accept', 'horizon_sock_ioctl_accept_into',
    'horizon_server_ioctl_start', 'horizon_server_ioctl_done', 'horizon_server_select_signals',
    'horizon_async_finish_locked', 'horizon_server_async_result_locked', 'horizon_server_async_apc_locked'))

fixture = r'''
#include <assert.h>
#define grab_object(o) (++(o)->refs)
#define release_object(o) do { if (!--(o)->refs) horizon_server_free_object(o); } while (0)
#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <stdint.h>
#include <string.h>
#include <unistd.h>
#include <sys/socket.h>
#include <netinet/in.h>
#include <arpa/inet.h>

#if defined(__linux__) || defined(__CYGWIN__)
#define sin_len sin_zero[0]
#endif

@DEFINES@
#define HORIZON_FILE_SKIP_COMPLETION_PORT_ON_SUCCESS 0x1
#define LONG int

@HEADER@
@SOCKADDR@
#define min(a,b) ((a)<(b)?(a):(b))
#define FILE_READ_DATA 1
#define FILE_SHARE_READ 1
#define FILE_SHARE_WRITE 2
@PIPE@
static struct horizon_pipe channel = { .mutex=PTHREAD_MUTEX_INITIALIZER, .can_read=PTHREAD_COND_INITIALIZER,
    .can_write=PTHREAD_COND_INITIALIZER, .duplex=1, .messages=1, .write_open=1 };
static struct horizon_pipe *horizon_pipe_from_fd(int fd) { assert(fd==123); return &channel; }
static void horizon_sync_notify_async_locked(void) {}

enum { HORIZON_SERVER_OBJECT_EVENT = 1, HORIZON_SERVER_OBJECT_COMPLETION, HORIZON_SERVER_OBJECT_SOCK,
       HORIZON_SERVER_OBJECT_NAMED_PIPE };
enum { HORIZON_SELECT_NONE, HORIZON_SELECT_WAIT, HORIZON_SELECT_WAIT_ALL, HORIZON_SELECT_SIGNAL_AND_WAIT };

struct horizon_server_request_header { int req; unsigned int request_size; unsigned int reply_size; };
@SELECT@

struct horizon_server_object
{
    int type, refs, file_fd;
    int file_peer_fd;
    unsigned int pipe_flags;
    struct { int signaled; } event;
    unsigned int file_access, file_options, file_sharing;
    int sock_bound, sock_nonblocking;
    int sock_family, sock_type, sock_protocol, sock_v6only;
    struct horizon_server_object *sock_event;
    int sock_event_mask, sock_pending_events;
    struct horizon_server_object *file_completion;
    unsigned long long file_completion_key;
    unsigned int file_completion_flags;
    struct { unsigned int tid; } thread;
    struct horizon_server_object *thread_next;
};
struct horizon_server_handle_entry { unsigned int handle; struct horizon_server_object *object; };
struct process { unsigned int id; struct process *next; };
static struct process horizon_root_process;
struct horizon_server_connection { unsigned int tid; int reply_fd; unsigned int pid; struct process *owner; };
static struct horizon_server_connection *horizon_server_current;
#define horizon_process (*(horizon_server_current ? horizon_server_current->owner : &horizon_root_process))
#ifndef ARRAY_SIZE
#define ARRAY_SIZE(x) (sizeof(x)/sizeof(*(x)))
#endif
static struct recv_socket_reply io_reply;
static const void *expected_data;
static unsigned char returned_data[128];
static int horizon_server_write_reply( int fd, const void *reply, size_t size, const void *data, size_t bytes )
{
    assert( size <= sizeof(io_reply) && data == expected_data && bytes <= sizeof(returned_data) );
    if (bytes) memcpy(returned_data, data, bytes);
    memset( &io_reply, 0, sizeof(io_reply) );
    memcpy( &io_reply, reply, size );
    return 0;
}

static pthread_mutex_t horizon_server_objects_mutex = PTHREAD_MUTEX_INITIALIZER;
static struct horizon_async_list horizon_asyncs;
static unsigned int horizon_async_apc_ids;
static struct horizon_server_object *horizon_server_threads;
static struct horizon_server_object objects[32];
static struct horizon_server_handle_entry entries[32], peer_entries[32];
static unsigned int next_handle = 1;
static unsigned long long fake_now = 1000000;
static int woken, freed, forgotten[8], nforgotten;
static struct { void *port; unsigned long long key, value; unsigned int status; unsigned long long info; } posts[32];
static int nposts;
static struct { unsigned int tid; unsigned char call[64]; } user_apcs[4];
static int nuser_apcs;

static void horizon_trace( const char *format, ... ) { (void)format; }
static void wine_nx_runtime_trace( const char *message ) { (void)message; }
static void horizon_report_async( const char *what, const struct horizon_async *async, unsigned int status )
{ (void)what; (void)async; (void)status; }
static unsigned long long horizon_async_now( void ) { return fake_now; }
static void horizon_sock_poller_start( void ) {}
static void horizon_signal_event_locked(struct horizon_server_object *o) { o->event.signaled = 1; woken++; }
static void horizon_server_free_object( struct horizon_server_object *object ) { (void)object; freed++; }
static void horizon_client_forget_fd( unsigned int handle ) { forgotten[nforgotten++] = handle; }

static struct horizon_server_handle_entry *horizon_server_find_handle_locked( unsigned int handle )
{
    struct horizon_server_handle_entry *table = horizon_process.id == 80 ? peer_entries : entries;
    if (!handle || handle >= next_handle || !table[handle].object) return NULL;
    return &table[handle];
}

static struct horizon_server_handle_entry *horizon_server_create_handle_locked( int type )
{
    unsigned int handle = next_handle++;

    entries[handle].handle = handle;
    entries[handle].object = &objects[handle];
    memset( &objects[handle], 0, sizeof(objects[handle]) );
    objects[handle].type = type;
    objects[handle].refs = 1;
    objects[handle].file_fd = -1;
    return &entries[handle];
}

static unsigned int horizon_server_find_sock_locked( unsigned int handle, struct horizon_server_object **object )
{
    struct horizon_server_handle_entry *entry = horizon_server_find_handle_locked( handle );

    *object = NULL;
    if (!entry) return HORIZON_STATUS_INVALID_HANDLE;
    if (entry->object->type != HORIZON_SERVER_OBJECT_SOCK) return HORIZON_STATUS_OBJECT_TYPE_MISMATCH;
    *object = entry->object;
    return HORIZON_STATUS_SUCCESS;
}

static unsigned int horizon_server_find_io_object_locked( unsigned int handle, struct horizon_server_object **object )
{
    return horizon_server_find_sock_locked( handle, object );
}

static void horizon_server_post_completion_locked( struct horizon_server_object *port, unsigned long long ckey,
                                                   unsigned long long cvalue, unsigned int status,
                                                   unsigned long long information )
{
    posts[nposts].port = port;
    posts[nposts].key = ckey;
    posts[nposts].value = cvalue;
    posts[nposts].status = status;
    posts[nposts].info = information;
    nposts++;
}

static unsigned int horizon_server_queue_user_apc_locked( struct horizon_server_object *thread,
                                                          const unsigned char *call, unsigned int size )
{
    assert( size == 64 );
    user_apcs[nuser_apcs].tid = thread->thread.tid;
    memcpy( user_apcs[nuser_apcs].call, call, size );
    nuser_apcs++;
    return HORIZON_STATUS_SUCCESS;
}

static void horizon_async_finish_locked( struct horizon_async *async, unsigned int status,
                                         unsigned long long total );

@FUNCTIONS@

static unsigned int u32( const unsigned char *p ) { unsigned int v; memcpy( &v, p, 4 ); return v; }
static unsigned long long u64( const unsigned char *p ) { unsigned long long v; memcpy( &v, p, 8 ); return v; }
static unsigned int ws_port( const unsigned char *ws ) { unsigned short v; memcpy( &v, ws + 2, 2 ); return ntohs( v ); }

static unsigned int new_sock( int bind_it, struct sockaddr_in *addr )
{
    struct horizon_server_handle_entry *entry = horizon_server_create_handle_locked( HORIZON_SERVER_OBJECT_SOCK );
    int fd = socket( AF_INET, SOCK_STREAM, 0 );

    fcntl( fd, F_SETFL, O_NONBLOCK );
    entry->object->file_fd = fd;
    if (bind_it)
    {
        socklen_t len = sizeof(*addr);

        memset( addr, 0, sizeof(*addr) );
        addr->sin_family = AF_INET;
        addr->sin_addr.s_addr = htonl( INADDR_LOOPBACK );
        assert( !bind( fd, (struct sockaddr *)addr, sizeof(*addr) ) );
        getsockname( fd, (struct sockaddr *)addr, &len );
    }
    return entry->handle;
}

static int connect_to( const struct sockaddr_in *addr, unsigned int *local_port )
{
    struct sockaddr_in local;
    socklen_t len = sizeof(local);
    int fd = socket( AF_INET, SOCK_STREAM, 0 );

    assert( !connect( fd, (const struct sockaddr *)addr, sizeof(*addr) ) );
    getsockname( fd, (struct sockaddr *)&local, &len );
    *local_port = ntohs( local.sin_port );
    return fd;
}

/* connect() passes synchronous, ConnectEx does not. */
static unsigned int connect_call( unsigned int handle, unsigned char *params, unsigned int size, int synchronous )
{
    struct horizon_server_connection self = { 0x20 };
    struct async_data data;

    memset( &data, 0, sizeof(data) );
    data.handle = handle; data.user = 0x71; data.apc_context = 0xc000;
    memcpy( params + 4, &synchronous, sizeof(synchronous) );
    return horizon_sock_ioctl_connect( &self, &data, params, size );
}

/* What server_select sends after running an APC: the result, then the wait. */
static void send_result( unsigned int apc, unsigned int status, unsigned int total )
{
    struct select_request request;
    unsigned char data[HORIZON_APC_RESULT_SIZE];
    unsigned int type = HORIZON_APC_ASYNC_IO;

    memset( &request, 0, sizeof(request) );
    request.prev_apc = apc;
    memset( data, 0, sizeof(data) );
    memcpy( data, &type, 4 );
    memcpy( data + 4, &status, 4 );
    memcpy( data + 8, &total, 4 );
    horizon_server_async_result_locked( &request, data, sizeof(data) );
}

/* Poll until the socket's operation is ready, as the poller does every 5 ms. */
static int poll_ready( unsigned int handle )
{
    int i;

    for (i = 0; i < 200; i++)
    {
        if (horizon_sock_poll_asyncs_locked( handle, entries[handle].object )) return 1;
        usleep( 1000 );
    }
    return 0;
}

int main( void )
{
    struct horizon_server_connection owner = { 0x20 }, other = { 0x30 };
    struct horizon_server_object owner_thread;
    struct horizon_server_object *port, *listener;
    struct async_data data;
    struct horizon_async *async;
    struct sockaddr_in listen_addr;
    unsigned char call[64], out[16], buffer[16];
    unsigned int listener_h, target_h, target2_h, event_h, params[3], apc, client_port, out_size;
    int client, client2, client3, old_fd, backlog[3] = { 0, 5, 0 };

    memset( &owner_thread, 0, sizeof(owner_thread) );
    owner_thread.thread.tid = owner.tid;
    horizon_server_threads = &owner_thread;
    port = horizon_server_create_handle_locked( HORIZON_SERVER_OBJECT_COMPLETION )->object;
    event_h = horizon_server_create_handle_locked( HORIZON_SERVER_OBJECT_EVENT )->handle;

    /* listen: refused before bind, as server/sock.c does. */
    listener_h = new_sock( 0, &listen_addr );
    listener = entries[listener_h].object;
    assert( horizon_sock_ioctl_listen( listener_h, (unsigned char *)backlog, sizeof(backlog) ) ==
            HORIZON_STATUS_INVALID_PARAMETER );
    close( listener->file_fd );
    listener_h = new_sock( 1, &listen_addr );
    listener = entries[listener_h].object;
    listener->sock_bound = 1;
    assert( !horizon_sock_ioctl_listen( listener_h, (unsigned char *)backlog, sizeof(backlog) ) );
    /* CreateIoCompletionPort( listener, port, 0x77 ). */
    listener->file_completion = port;
    listener->file_completion_key = 0x77;
    port->refs++;

    /* AcceptEx with no data asked for: pending until someone connects. */
    target_h = new_sock( 0, NULL );
    old_fd = entries[target_h].object->file_fd;
    memset( &data, 0, sizeof(data) );
    data.handle = listener_h; data.iosb = 0x1000; data.user = 0xa1; data.apc_context = 0x2000;
    params[0] = target_h; params[1] = 0; params[2] = 32;
    assert( horizon_sock_ioctl_accept_into( &owner, &data, (unsigned char *)params, sizeof(params), 16 ) ==
            HORIZON_STATUS_BUFFER_TOO_SMALL );
    assert( horizon_sock_ioctl_accept_into( &owner, &data, (unsigned char *)params, sizeof(params), 64 ) ==
            HORIZON_STATUS_PENDING );
    async = horizon_async_find_user( &horizon_asyncs, 0, 0xa1 );
    assert( async && async->state == HORIZON_ASYNC_QUEUED && async->pending && async->port == port );
    assert( port->refs == 3 );
    assert( !horizon_sock_poll_asyncs_locked( listener_h, listener ) );
    client = connect_to( &listen_addr, &client_port );
    assert( poll_ready( listener_h ) );
    assert( async->state == HORIZON_ASYNC_READY && async->status == HORIZON_STATUS_ALERTED );
    /* The connection went into the socket given, whose old descriptor the client forgets. */
    assert( entries[target_h].object->file_fd != -1 && nforgotten == 1 && forgotten[0] == target_h );
    assert( entries[target_h].object->sock_bound );
    (void)old_fd;
    /* What GetAcceptExSockaddrs reads: [len][local] [len][remote]. */
    assert( async->out && async->out_size == 64 && async->out_info == 0 );
    assert( u32( async->out ) == 16 && ws_port( async->out + 4 ) == ntohs( listen_addr.sin_port ) );
    assert( u32( async->out + 32 ) == 16 && ws_port( async->out + 36 ) == client_port );
    /* Another thread waits for its turn; the one that started it runs it. */
    assert( !horizon_server_async_apc_locked( &other, call ) );
    apc = horizon_server_async_apc_locked( &owner, call );
    assert( apc && async->state == HORIZON_ASYNC_RUNNING );
    assert( u32( call ) == HORIZON_APC_ASYNC_IO && u32( call + 4 ) == HORIZON_STATUS_ALERTED );
    assert( u64( call + 8 ) == 0xa1 && u64( call + 16 ) == 0x1000 && u32( call + 24 ) == 0 );
    send_result( apc, HORIZON_STATUS_SUCCESS, 0 );
    assert( !horizon_asyncs.head && nposts == 1 );
    assert( posts[0].port == port && posts[0].key == 0x77 && posts[0].value == 0x2000 && !posts[0].status );
    assert( port->refs == 2 );
    /* The accepted socket carries the connection. */
    assert( send( client, "x", 1, 0 ) == 1 );
    usleep( 20000 );
    assert( recv( entries[target_h].object->file_fd, buffer, 1, 0 ) == 1 && buffer[0] == 'x' );

    /* WSARecv with nothing there: the client tried, got EAGAIN, went pending. */
    entries[target_h].object->file_completion = port;
    entries[target_h].object->file_completion_key = 0x88;
    port->refs++;
    entries[event_h].object->event.signaled = 1;
    memset( &data, 0, sizeof(data) );
    data.handle = target_h; data.iosb = 0x3000; data.user = 0xb1; data.apc_context = 0x4000; data.event = event_h;
    async = horizon_server_async_create_locked( &owner, &data, HORIZON_ASYNC_READ, HORIZON_ASYNC_IO );
    assert( async->id && async->state == HORIZON_ASYNC_DIRECT && !entries[event_h].object->event.signaled );
    struct horizon_server_object recycled = { .type = HORIZON_SERVER_OBJECT_EVENT, .refs = 1 };
    struct horizon_server_object *original = entries[event_h].object;
    assert( original->refs == 2 );
    entries[event_h].object = &recycled;
    async->state = HORIZON_ASYNC_QUEUED;   /* set_async_direct_result( STATUS_PENDING ) */
    async->pending = 1;
    assert( !horizon_sock_poll_asyncs_locked( target_h, entries[target_h].object ) );
    assert( send( client, "hello", 5, 0 ) == 5 );
    assert( poll_ready( target_h ) );
    apc = horizon_server_async_apc_locked( &owner, call );
    assert( apc && u32( call + 4 ) == HORIZON_STATUS_ALERTED && u64( call + 8 ) == 0xb1 );
    /* Not ready after all: it waits for the socket again. */
    send_result( apc, HORIZON_STATUS_PENDING, 0 );
    assert( async->state == HORIZON_ASYNC_QUEUED && nposts == 1 );
    assert( poll_ready( target_h ) );
    apc = horizon_server_async_apc_locked( &owner, call );
    send_result( apc, HORIZON_STATUS_SUCCESS, 5 );
    assert( nposts == 2 && posts[1].key == 0x88 && posts[1].value == 0x4000 && posts[1].info == 5 );
    assert( !recycled.event.signaled && original->event.signaled && original->refs == 1 );
    entries[event_h].object = original;
    recv( entries[target_h].object->file_fd, buffer, sizeof(buffer), 0 );

    /* A ready operation whose thread never waits goes to one that does. */
    data.user = 0xb2; data.event = 0;
    async = horizon_server_async_create_locked( &owner, &data, HORIZON_ASYNC_READ, HORIZON_ASYNC_IO );
    async->state = HORIZON_ASYNC_QUEUED;
    async->pending = 1;
    assert( send( client, "later", 5, 0 ) == 5 );
    assert( poll_ready( target_h ) );
    assert( !horizon_server_async_apc_locked( &other, call ) );
    fake_now += HORIZON_ASYNC_STALE;
    apc = horizon_server_async_apc_locked( &other, call );
    assert( apc && u64( call + 8 ) == 0xb2 );
    send_result( apc, HORIZON_STATUS_SUCCESS, 5 );
    assert( nposts == 3 && posts[2].info == 5 );
    recv( entries[target_h].object->file_fd, buffer, sizeof(buffer), 0 );

    /* A completion routine instead of the port, on the thread that started it. */
    data.user = 0xc1; data.apc = 0x5000; data.apc_context = 0x6000; data.iosb = 0x7000;
    async = horizon_server_async_create_locked( &owner, &data, HORIZON_ASYNC_READ, HORIZON_ASYNC_IO );
    async->state = HORIZON_ASYNC_QUEUED;
    async->pending = 1;
    assert( send( client, "apc", 3, 0 ) == 3 );
    assert( poll_ready( target_h ) );
    apc = horizon_server_async_apc_locked( &owner, call );
    send_result( apc, HORIZON_STATUS_SUCCESS, 3 );
    assert( nposts == 3 && nuser_apcs == 1 && user_apcs[0].tid == owner.tid );
    assert( u32( user_apcs[0].call ) == HORIZON_APC_USER && u64( user_apcs[0].call + 8 ) == 0x5000 );
    assert( u64( user_apcs[0].call + 16 ) == 0x6000 && u64( user_apcs[0].call + 24 ) == 0x7000 );
    recv( entries[target_h].object->file_fd, buffer, sizeof(buffer), 0 );

    /* Closing the socket: what waits ends, through the client, as wineserver ends it. */
    data.user = 0xd1; data.apc = 0; data.apc_context = 0x8000;
    async = horizon_server_async_create_locked( &owner, &data, HORIZON_ASYNC_READ, HORIZON_ASYNC_IO );
    async->state = HORIZON_ASYNC_QUEUED;
    async->pending = 1;
    assert( horizon_async_cancel( &horizon_asyncs, 0, target_h, 0, 0, fake_now, 1 ) == 1 );
    apc = horizon_server_async_apc_locked( &owner, call );
    assert( u32( call + 4 ) == HORIZON_ASYNC_STATUS_HANDLES_CLOSED && u32( call + 24 ) == 0 );
    send_result( apc, HORIZON_ASYNC_STATUS_HANDLES_CLOSED, 0 );
    /* A warning, not an error: GetQueuedCompletionStatus says 676, as desktop Wine does. */
    assert( nposts == 4 && posts[3].status == HORIZON_ASYNC_STATUS_HANDLES_CLOSED && posts[3].value == 0x8000 );

    /* AcceptEx asking for the first 8 bytes: it has its connection, then waits for them. */
    target2_h = new_sock( 0, NULL );
    memset( &data, 0, sizeof(data) );
    data.handle = listener_h; data.user = 0xe1; data.apc_context = 0x9000;
    params[0] = target2_h; params[1] = 8; params[2] = 32;
    assert( horizon_sock_ioctl_accept_into( &owner, &data, (unsigned char *)params, sizeof(params), 8 + 64 ) ==
            HORIZON_STATUS_PENDING );
    async = horizon_async_find_user( &horizon_asyncs, 0, 0xe1 );
    client2 = connect_to( &listen_addr, &client_port );
    usleep( 20000 );
    assert( !horizon_sock_poll_asyncs_locked( listener_h, listener ) );
    assert( async->accepted && async->state == HORIZON_ASYNC_QUEUED && nforgotten == 2 );
    assert( send( client2, "ABCDEFGHIJ", 10, 0 ) == 10 );
    assert( poll_ready( listener_h ) );
    assert( async->out_info == 8 && !memcmp( async->out, "ABCDEFGH", 8 ) );
    assert( ws_port( async->out + 8 + 4 ) == ntohs( listen_addr.sin_port ) );
    assert( ws_port( async->out + 8 + 32 + 4 ) == client_port );
    apc = horizon_server_async_apc_locked( &owner, call );
    assert( u32( call + 24 ) == 8 );   /* the status block's Information */
    send_result( apc, HORIZON_STATUS_SUCCESS, 8 );
    assert( nposts == 5 && posts[4].info == 8 && posts[4].key == 0x77 );

    /* accept(): nonblocking says so, blocking waits, and a waiting connection is taken at once. */
    listener->sock_event_mask = 0x10;
    memset( &data, 0, sizeof(data) );
    data.handle = listener_h; data.user = 0xf1; data.event = event_h;
    listener->sock_nonblocking = 1;
    out_size = 0;
    assert( horizon_sock_ioctl_accept( &owner, &data, out, sizeof(out), &out_size ) ==
            HORIZON_STATUS_DEVICE_NOT_READY );
    listener->sock_nonblocking = 0;
    assert( horizon_sock_ioctl_accept( &owner, &data, out, sizeof(out), &out_size ) == HORIZON_STATUS_PENDING );
    async = horizon_async_find_user( &horizon_asyncs, 0, 0xf1 );
    client3 = connect_to( &listen_addr, &client_port );
    assert( poll_ready( listener_h ) );
    assert( async->out_size == 4 && async->out_status == HORIZON_STATUS_SUCCESS );
    {
        unsigned int accepted = u32( async->out );

        assert( entries[accepted].object->type == HORIZON_SERVER_OBJECT_SOCK );
        assert( entries[accepted].object->file_fd != -1 && entries[accepted].object->sock_bound );
        assert( entries[accepted].object->sock_event_mask == 0x10 );
    }
    entries[event_h].object->event.signaled = 0;
    apc = horizon_server_async_apc_locked( &owner, call );
    send_result( apc, HORIZON_STATUS_SUCCESS, 4 );
    assert( entries[event_h].object->event.signaled );   /* what ws2_32's accept waits on */
    close( client3 );
    client3 = connect_to( &listen_addr, &client_port );
    usleep( 20000 );
    out_size = 0;
    assert( !horizon_sock_ioctl_accept( &owner, &data, out, sizeof(out), &out_size ) && out_size == 4 );

    /* ConnectEx that connects at once: its packet still goes to the port. */
    memset( &data, 0, sizeof(data) );
    data.handle = listener_h; data.apc_context = 0xa000; data.event = event_h;
    entries[event_h].object->event.signaled = 1;
    horizon_server_ioctl_start( &data );
    assert( !entries[event_h].object->event.signaled );
    horizon_server_ioctl_done( owner.tid, &data, HORIZON_STATUS_SUCCESS, 0 );
    assert( nposts == 6 && posts[5].value == 0xa000 && entries[event_h].object->event.signaled );
    horizon_server_ioctl_done( owner.tid, &data, HORIZON_STATUS_DEVICE_NOT_READY, 0 );
    listener->file_completion_flags = HORIZON_FILE_SKIP_COMPLETION_PORT_ON_SUCCESS;
    horizon_server_ioctl_done( owner.tid, &data, HORIZON_STATUS_SUCCESS, 0 );
    assert( nposts == 6 );
    /* ws2_32's own calls pass no context: nothing to post. */
    listener->file_completion_flags = 0;
    data.apc_context = 0; data.event = 0;
    horizon_server_ioctl_done( owner.tid, &data, HORIZON_STATUS_SUCCESS, 0 );
    assert( nposts == 6 );

    /* A signal-and-wait is recognised with or without the APC result before it. */
    {
        struct select_request request;
        unsigned char select_data[HORIZON_APC_RESULT_SIZE + 16];
        int op = HORIZON_SELECT_SIGNAL_AND_WAIT;

        memset( &request, 0, sizeof(request) );
        memset( select_data, 0, sizeof(select_data) );
        request.size = 16;
        memcpy( select_data + HORIZON_APC_RESULT_SIZE, &op, sizeof(op) );
        assert( horizon_server_select_signals( &request, select_data, sizeof(select_data) ) );
        op = HORIZON_SELECT_WAIT;
        memcpy( select_data + HORIZON_APC_RESULT_SIZE, &op, sizeof(op) );
        assert( !horizon_server_select_signals( &request, select_data, sizeof(select_data) ) );
    }

    /* DirtySock, which The Sims 2 Legacy reaches its launcher with: an AF_INET6
     * stream socket, IPv4 underneath, V6ONLY cleared, connected to
     * ::ffff:127.0.0.1 -- anadius's IPv4 listener. */
    {
        unsigned int v6_h = horizon_server_create_handle_locked( HORIZON_SERVER_OBJECT_SOCK )->handle;
        unsigned int into_h, got, value;
        int create[4] = { HORIZON_WS_AF_INET6, 1, 0, 0 }, info[3];
        unsigned char connect6[8 + 28];
        struct horizon_async *accept6;

        assert( !horizon_sock_ioctl_create( v6_h, (unsigned char *)create, sizeof(create) ) );
        assert( entries[v6_h].object->sock_family == HORIZON_WS_AF_INET6 && entries[v6_h].object->sock_v6only );
        got = 0;
        assert( !horizon_sock_ioctl_family( HORIZON_IOCTL_AFD_WINE_GET_INFO, v6_h, NULL, 0,
                                            (unsigned char *)info, sizeof(info), &got ) );
        assert( got == 12 && info[0] == HORIZON_WS_AF_INET6 && info[1] == 1 && info[2] == 0 );

        memset( connect6, 0, sizeof(connect6) );
        connect6[0] = 28;                                   /* afd_connect_params.addr_len */
        connect6[8] = HORIZON_WS_AF_INET6;
        memcpy( connect6 + 8 + 2, &listen_addr.sin_port, 2 );
        connect6[8 + 18] = connect6[8 + 19] = 0xff;
        connect6[8 + 20] = 127; connect6[8 + 23] = 1;
        /* IPv6 only, as Windows makes one: IPv4 written the IPv6 way is not reached. */
        assert( connect_call( v6_h, connect6, sizeof(connect6), 1 ) == HORIZON_STATUS_NETWORK_UNREACHABLE );
        value = 0;
        got = 0;
        assert( !horizon_sock_ioctl_family( HORIZON_IOCTL_AFD_WINE_SET_IPV6_V6ONLY, v6_h,
                                            (unsigned char *)&value, sizeof(value), NULL, 0, &got ) );
        value = 1;
        assert( !horizon_sock_ioctl_family( HORIZON_IOCTL_AFD_WINE_GET_IPV6_V6ONLY, v6_h, NULL, 0,
                                            (unsigned char *)&value, sizeof(value), &got ) && got == 4 && !value );
        /* An IPv4 socket has no V6ONLY to read. */
        assert( horizon_sock_ioctl_family( HORIZON_IOCTL_AFD_WINE_GET_IPV6_V6ONLY, target_h, NULL, 0,
                                           (unsigned char *)&value, sizeof(value), &got ) ==
                HORIZON_STATUS_INVALID_PARAMETER );

        /* The listener's AcceptEx, into a socket made the same way as the listener: IPv6. */
        into_h = new_sock( 0, NULL );
        entries[into_h].object->sock_family = HORIZON_WS_AF_INET6;
        memset( &data, 0, sizeof(data) );
        data.handle = listener_h; data.user = 0x61; data.apc_context = 0xb000;
        params[0] = into_h; params[1] = 0; params[2] = 28 + 16;
        assert( horizon_sock_ioctl_accept_into( &owner, &data, (unsigned char *)params, sizeof(params),
                                                2 * (28 + 16) ) == HORIZON_STATUS_PENDING );
        accept6 = horizon_async_find_user( &horizon_asyncs, 0, 0x61 );
        assert( !connect_call( v6_h, connect6, sizeof(connect6), 1 ) );
        assert( poll_ready( listener_h ) );
        /* [len][sockaddr_in6 ::ffff:127.0.0.1:listener] [len][sockaddr_in6 ::ffff:127.0.0.1:client] */
        assert( u32( accept6->out ) == 28 && accept6->out[4] == HORIZON_WS_AF_INET6 );
        assert( ws_port( accept6->out + 4 ) == ntohs( listen_addr.sin_port ) );
        assert( accept6->out[4 + 8 + 10] == 0xff && accept6->out[4 + 8 + 12] == 127 );
        assert( u32( accept6->out + 44 ) == 28 && accept6->out[48] == HORIZON_WS_AF_INET6 );
        apc = horizon_server_async_apc_locked( &owner, call );
        send_result( apc, HORIZON_STATUS_SUCCESS, 0 );
        assert( nposts == 7 && posts[6].value == 0xb000 );
        /* Too late to change once bound. */
        entries[v6_h].object->sock_bound = 1;
        assert( horizon_sock_ioctl_family( HORIZON_IOCTL_AFD_WINE_SET_IPV6_V6ONLY, v6_h,
                                           (unsigned char *)&value, sizeof(value), NULL, 0, &got ) ==
                HORIZON_STATUS_INVALID_PARAMETER );
        close( entries[v6_h].object->file_fd );
        close( entries[into_h].object->file_fd );
    }

    /* A nonblocking connect must return to ws2_32 while it is in progress. */
    {
        struct sockaddr_in connect_addr;
        unsigned char connect4[8 + 16] = {0};
        unsigned int connect_h, connect_listener_h;
        int addr_len = 16;

        connect_listener_h = new_sock( 1, &connect_addr );
        entries[connect_listener_h].object->sock_bound = 1;
        assert( !listen( entries[connect_listener_h].object->file_fd, 1 ) );
        connect_h = new_sock( 0, NULL );
        entries[connect_h].object->sock_nonblocking = 1;
        memcpy( connect4, &addr_len, sizeof(addr_len) );
        connect4[8] = HORIZON_WS_AF_INET;
        memcpy( connect4 + 10, &connect_addr.sin_port, sizeof(connect_addr.sin_port) );
        connect4[12] = 127;
        connect4[15] = 1;
        assert( connect_call( connect_h, connect4, sizeof(connect4), 1 ) == HORIZON_STATUS_DEVICE_NOT_READY );
        close( entries[connect_h].object->file_fd );

        /* ConnectEx: a connection still being made goes pending and the
         * poller finishes it once the socket has its peer. */
        connect_h = new_sock( 0, NULL );
        {
            unsigned int status = connect_call( connect_h, connect4, sizeof(connect4), 0 );

            assert( status == HORIZON_STATUS_PENDING || status == HORIZON_STATUS_SUCCESS );
            if (status == HORIZON_STATUS_PENDING)
            {
                async = horizon_async_find_user( &horizon_asyncs, 0, 0x71 );
                assert( async && async->kind == HORIZON_ASYNC_CONNECT && async->pending );
                assert( poll_ready( connect_h ) );
                assert( async->state == HORIZON_ASYNC_READY && async->status == HORIZON_STATUS_SUCCESS );
                apc = horizon_server_async_apc_locked( &owner, call );
                assert( apc );
                send_result( apc, HORIZON_STATUS_SUCCESS, 0 );
            }
        }
        assert( !horizon_asyncs.head );
        close( entries[connect_h].object->file_fd );
        close( entries[connect_listener_h].object->file_fd );
    }

    /* Two reads with data already in flight. A later WSARecv must not run
     * directly while the first is still with ntdll, queued or in an APC. */
    {
        struct recv_socket_request read_req = {0};
        struct send_socket_request write_req = {0};
        struct set_async_direct_result_request result = {0};
        int pair[2], before = nposts;
        unsigned int h = horizon_server_create_handle_locked( HORIZON_SERVER_OBJECT_SOCK )->handle;
        struct horizon_server_object *s = entries[h].object;
        assert( !socketpair( AF_UNIX, SOCK_STREAM, 0, pair ) );
        s->file_fd = pair[0];
        s->file_completion = port;
        s->file_completion_flags = HORIZON_FILE_SKIP_COMPLETION_PORT_ON_SUCCESS;
        read_req.__header.req = REQ_recv_socket;
        read_req.async.handle = h;
        read_req.async.user = read_req.async.apc_context = 0x501;
        read_req.force_async = 1;
        horizon_server_handle_socket_io( &owner, (const void *)&read_req );
        assert( io_reply.__header.error == HORIZON_STATUS_ALERTED && io_reply.wait );
        result.handle = io_reply.wait;
        assert( send( pair[1], "ABC", 3, 0 ) == 3 );
        read_req.async.user = read_req.async.apc_context = 0x502;
        horizon_server_handle_socket_io( &other, (const void *)&read_req );
        assert( io_reply.__header.error == HORIZON_STATUS_PENDING && !io_reply.wait );
        assert( !horizon_sock_poll_asyncs_locked( h, s ) );
        result.status = HORIZON_STATUS_PENDING;
        horizon_server_handle_set_async_direct_result( &owner, (const void *)&result );
        read_req.force_async = 0;
        horizon_server_handle_socket_io( &other, (const void *)&read_req );
        assert( io_reply.__header.error == HORIZON_STATUS_DEVICE_NOT_READY && !io_reply.wait );
        /* Writes are independent of pending reads. */
        write_req.__header.req = REQ_send_socket;
        write_req.async.handle = h;
        horizon_server_handle_socket_io( &other, (const void *)&write_req );
        assert( io_reply.__header.error == HORIZON_STATUS_ALERTED && io_reply.wait );
        result.handle = io_reply.wait;
        result.status = HORIZON_STATUS_SUCCESS;
        horizon_server_handle_set_async_direct_result( &other, (const void *)&result );
        for (int i = 0; i < 3; i++)
        {
            assert( poll_ready( h ) );
            apc = horizon_server_async_apc_locked( i ? &other : &owner, call );
            assert( apc && u64( call + 8 ) == 0x501+i );
            if (!i)
            {
                read_req.force_async = 1;
                read_req.async.user = read_req.async.apc_context = 0x503;
                horizon_server_handle_socket_io( &other, (const void *)&read_req );
                assert( io_reply.__header.error == HORIZON_STATUS_PENDING && !io_reply.wait );
            }
            assert( !horizon_sock_poll_asyncs_locked( h, s ) );
            assert( recv( pair[0], buffer, 1, 0 ) == 1 && buffer[0] == 'A'+i );
            send_result( apc, HORIZON_STATUS_SUCCESS, 1 );
            assert( nposts == before+i+1 && posts[before+i].value == 0x501+i );
        }
        /* ntdll can enqueue the remainder of a short send before reporting
         * the direct result. Keep the remainder behind that first send. */
        write_req.async.user = write_req.async.apc_context = 0x601;
        horizon_server_handle_socket_io( &owner, (const void *)&write_req );
        assert( io_reply.__header.error == HORIZON_STATUS_ALERTED && io_reply.wait );
        result.handle = io_reply.wait;
        write_req.async.user = write_req.async.apc_context = 0x602;
        write_req.flags = SERVER_SOCKET_IO_FORCE_ASYNC;
        horizon_server_handle_socket_io( &other, (const void *)&write_req );
        assert( io_reply.__header.error == HORIZON_STATUS_PENDING && !io_reply.wait );
        assert( !horizon_sock_poll_asyncs_locked( h, s ) );
        result.information = 1;
        horizon_server_handle_set_async_direct_result( &owner, (const void *)&result );
        assert( nposts == before+3 && poll_ready( h ) );
        apc = horizon_server_async_apc_locked( &other, call );
        assert( apc && u64( call + 8 ) == 0x602 );
        send_result( apc, HORIZON_STATUS_SUCCESS, 1 );
        assert( nposts == before+4 && posts[before+3].value == 0x602 );
        read_req.async.handle = 0;
        horizon_server_handle_socket_io( &owner, (const void *)&read_req );
        assert( io_reply.__header.error == HORIZON_STATUS_INVALID_HANDLE && !io_reply.wait );
        close( pair[0] );
        close( pair[1] );
    }
    /* Wine RPC listens with an event, then uses a zero-length read before
     * taking the header and payload from one message. */
    {
        unsigned int h = horizon_server_create_handle_locked( HORIZON_SERVER_OBJECT_NAMED_PIPE )->handle;
        struct horizon_server_object *s = entries[h].object;
        struct async_data req = { .handle=h, .user=0x700, .iosb=0x900, .event=event_h };
        s->file_access = FILE_READ_DATA;
        s->file_fd = 123;
        s->file_peer_fd = 124;
        s->file_sharing = FILE_SHARE_READ | FILE_SHARE_WRITE;
        s->pipe_flags = HORIZON_NAMED_PIPE_SERVER_END | 3;
        assert( horizon_pipe_queue( &owner, &req, HORIZON_ASYNC_PIPE_LISTEN, 0 ) == HORIZON_STATUS_PENDING );
        assert( !entries[event_h].object->event.signaled && !horizon_async_any_queued(&horizon_asyncs) );
        s->file_peer_fd = -1;
        /* Client's table has an unrelated endpoint in the same slot. */
        struct process peer={.id=80};
        struct horizon_server_object second=*s;
        struct async_data same=req;
        same.event=0;
        second.file_peer_fd=125;
        peer_entries[h]=(struct horizon_server_handle_entry){h,&second};
        horizon_root_process.next=&peer;
        other.pid=peer.id;
        other.owner=&peer;
        horizon_server_current=&other;
        assert(!horizon_async_cancel(&horizon_asyncs,80,h,0,0,1,1));
        assert(!horizon_async_find_user(&horizon_asyncs,80,req.user));
        assert(!horizon_async_find_id(&horizon_asyncs,80,horizon_asyncs.head->id));
        assert(!horizon_async_next_queued(&horizon_asyncs,80,h,HORIZON_ASYNC_READ));
        /* Both clients use the same handle, IOSB and callback address. */
        assert(horizon_pipe_queue(&other,&same,HORIZON_ASYNC_PIPE_LISTEN,0)==HORIZON_STATUS_PENDING);
        struct horizon_async *peer_op=horizon_async_find_user(&horizon_asyncs,80,req.user);
        assert(peer_op && peer_op!=horizon_asyncs.head);
        horizon_pipe_connected_locked(s);
        assert(peer_op->state==HORIZON_ASYNC_QUEUED);
        assert(!horizon_async_ready_for(&horizon_asyncs,80,owner.tid,~0ull,1));
        assert(!horizon_server_async_apc_locked(&other,call));
        assert(horizon_async_cancel(&horizon_asyncs,80,h,req.iosb,0,1,1)==1);
        assert(peer_op->status==HORIZON_ASYNC_STATUS_CANCELLED && horizon_asyncs.ready==2);
        horizon_drop_process_asyncs_locked(80);
        assert(horizon_asyncs.ready==1 && !horizon_asyncs.head->next);
        horizon_server_current=NULL;
        other.pid=0;
        apc = horizon_server_async_apc_locked( &owner, call );
        assert( apc && u32(call+4)==HORIZON_STATUS_SUCCESS && u64(call+16)==req.iosb );
        send_result( apc, HORIZON_STATUS_SUCCESS, 0 );
        assert( entries[event_h].object->event.signaled );
        assert( horizon_pipe_queue( &owner, &req, HORIZON_ASYNC_PIPE_LISTEN, 0 ) == HORIZON_STATUS_PIPE_CONNECTED );
        assert( horizon_pipe_queue( &owner, &req, HORIZON_ASYNC_PIPE_READ, 0 ) == HORIZON_STATUS_PENDING );
        assert( !horizon_server_async_apc_locked( &owner, call ) );
        memcpy(channel.buffer,"\x05\0\0\0hello",9);
        channel.used=channel.tail=9;
        assert( horizon_sock_poll_all_asyncs_locked() && channel.used==9 );
        assert(!horizon_server_current);
        apc = horizon_server_async_apc_locked( &owner, call );
        assert( apc && u32(call+4)==HORIZON_STATUS_SUCCESS && !u32(call+24) );
        send_result( apc, HORIZON_STATUS_SUCCESS, 0 );
        for (int i=0;i<2;i++)
        {
            assert( horizon_pipe_queue( &owner, &req, HORIZON_ASYNC_PIPE_READ, i ? 5840 : 2 ) == HORIZON_STATUS_PENDING );
            apc = horizon_server_async_apc_locked( &owner, call );
            async = horizon_async_find_apc(&horizon_asyncs,0, apc);
            assert( async && u32(call+4)==HORIZON_STATUS_ALERTED && u32(call+24)==(i ? 3 : 2) );
            assert( async->out_status==(i ? HORIZON_STATUS_SUCCESS : HORIZON_STATUS_BUFFER_OVERFLOW) );
            assert( !memcmp(async->out,i ? "llo" : "he",async->out_info) );
            struct get_async_result_request fetch = { .user_arg=req.user, .__header.reply_size=5840 };
            expected_data = async->out;
            assert(!horizon_server_handle_get_async_result(&owner, (const unsigned char *)&fetch));
            expected_data = NULL;
            assert(!async->out && io_reply.__header.error==async->out_status);
            assert(io_reply.__header.reply_size==async->out_info);
            assert(!memcmp(returned_data,i ? "llo" : "he",async->out_info));
            send_result( apc, async->out_status, async->out_info );
        }
        assert( !channel.used && !channel.message_left );
        assert( horizon_pipe_queue( &owner, &req, HORIZON_ASYNC_PIPE_READ, 10 ) == HORIZON_STATUS_PENDING );
        assert( horizon_async_cancel(&horizon_asyncs,0, h,req.iosb,0,fake_now,0)==1 );
        apc = horizon_server_async_apc_locked( &owner, call );
        assert( apc && u32(call+4)==HORIZON_ASYNC_STATUS_CANCELLED );
        send_result( apc, HORIZON_ASYNC_STATUS_CANCELLED, 0 );
        /* SCM uses a byte-mode control pipe. A short reply must complete
         * without consuming bytes from a subsequent control request. */
        s->pipe_flags=HORIZON_NAMED_PIPE_SERVER_END;
        s->file_peer_fd=124;
        channel.messages=0;
        assert(horizon_pipe_queue(&owner,&req,HORIZON_ASYNC_PIPE_LISTEN,0)==HORIZON_STATUS_PENDING);
        s->file_peer_fd=-1;
        horizon_pipe_connected_locked(s);
        apc=horizon_server_async_apc_locked(&owner,call);
        assert(apc && u32(call+4)==HORIZON_STATUS_SUCCESS);
        send_result(apc,HORIZON_STATUS_SUCCESS,0);
        assert(horizon_pipe_queue(&owner,&req,HORIZON_ASYNC_PIPE_READ,256)==HORIZON_STATUS_PENDING);
        assert(!horizon_pipe_poll_read_locked(horizon_asyncs.head));
        channel.head=HORIZON_PIPE_BUFFER_SIZE-2;
        memcpy(channel.buffer+channel.head,"ab",2);
        memcpy(channel.buffer,"cd",2);
        channel.used=4; channel.tail=2;
        assert(horizon_pipe_poll_read_locked(horizon_asyncs.head));
        apc=horizon_server_async_apc_locked(&owner,call);
        async=horizon_async_find_apc(&horizon_asyncs,0,apc);
        assert(async && async->out_info==4 && !memcmp(async->out,"abcd",4));
        assert(!async->out_status && !channel.used && channel.head==channel.tail);
        send_result(apc,HORIZON_STATUS_SUCCESS,4);
        /* The poller has to select the peer's table even from the root. */
        second.file_peer_fd=-1;
        s->file_fd=-1;
        other.pid=peer.id;
        horizon_server_current=&other;
        assert(horizon_pipe_queue(&other,&same,HORIZON_ASYNC_PIPE_READ,256)==HORIZON_STATUS_PENDING);
        horizon_server_current=NULL;
        memcpy(channel.buffer,"pong",4);
        channel.head=0; channel.tail=channel.used=4;
        assert(horizon_sock_poll_all_asyncs_locked() && !horizon_server_current);
        assert(!horizon_async_find_user(&horizon_asyncs,0,req.user));
        peer_op=horizon_async_find_user(&horizon_asyncs,80,req.user);
        assert(peer_op && peer_op->out_size==4 && !memcmp(peer_op->out,"pong",4));
        horizon_drop_process_asyncs_locked(80);
        assert(!horizon_asyncs.ready && !horizon_asyncs.head);
        horizon_root_process.next=NULL;
        other.owner=NULL;
        other.pid=0;
        s->file_fd=123;
        channel.write_open=0;
        assert( horizon_pipe_queue( &owner, &req, HORIZON_ASYNC_PIPE_READ, 10 ) == HORIZON_STATUS_PENDING );
        apc = horizon_server_async_apc_locked( &owner, call );
        assert( apc && u32(call+4)==HORIZON_STATUS_PIPE_BROKEN );
        send_result( apc, HORIZON_STATUS_PIPE_BROKEN, 0 );
        assert( entries[event_h].object->refs==1 );
    }
    assert( !horizon_asyncs.head && port->refs == 3 );
    close( client ); close( client2 ); close( client3 );
    printf( "overlapped sockets: AcceptEx, accept, pending recv, completion routine, cancel and ConnectEx "
            "passed; IPv6, nonblocking connect, ordered reads and writes, and completion counts passed\n" );
    return 0;
}
'''

fixture = (fixture.replace('@DEFINES@', defines)
                  .replace('@HEADER@', declarations() + wire_struct('async_data') + '\n' + header)
                  .replace('@SOCKADDR@', sockaddr_header)
                  .replace('@PIPE@', source[source.index('#define HORIZON_PIPE_BUFFER_SIZE'):source.index('struct horizon_pipe_file\n')])
                  .replace('@SELECT@', '\n'.join(wire_struct(name) for name in
                           ('select_request', 'recv_socket_request', 'recv_socket_reply', 'send_socket_request',
                            'set_async_direct_result_request', 'set_async_direct_result_reply', 'get_async_result_request')) +
                           '\n#define SERVER_SOCKET_IO_FORCE_ASYNC 0x01\n')
                  .replace('@FUNCTIONS@', functions))

with tempfile.TemporaryDirectory(prefix='wine-nx-async-sockets-') as tmp:
    tmp = Path(tmp)
    (tmp / 'test.c').write_text(fixture, errors='surrogateescape')
    subprocess.run(['cc', '-g', '-Wall', '-Werror', '-Wno-unused-function', '-fsanitize=address,undefined',
                    str(tmp / 'test.c'), '-o', str(tmp / 'test')], check=True)
    subprocess.run([str(tmp / 'test')], check=True)
