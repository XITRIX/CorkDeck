#!/usr/bin/env python3
"""Descriptors sent to the in-process server reach the connection of the thread
that sent them, however the senders and takers interleave."""
from pathlib import Path
import subprocess
import tempfile

root = Path(__file__).resolve().parents[2]
source = (root / 'dlls/ntdll/unix/horizon.c').read_text()


def block(signature):
    start = source.index(signature)
    brace = source.index('{', start)
    end, depth = brace + 1, 1
    while depth:
        depth += (source[end] == '{') - (source[end] == '}')
        end += 1
    if source[end] == ';':
        end += 1
    return source[start:end]


message = block('struct horizon_fd_message\n')
queue = block('struct horizon_fd_queue\n')
push = block('static int horizon_fd_queue_push( struct horizon_fd_queue *queue')
transfer = block('static int horizon_fd_queue_try_dup(')
pop = block('static int horizon_fd_queue_pop( struct horizon_fd_queue *queue')
fixture = r'''
#include <assert.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <unistd.h>
#include <errno.h>
#define horizon_cond_wait_quit pthread_cond_wait
static int fail_dup;
static int mock_dup(int fd) {
    if (fail_dup) {if (fail_dup>0) errno=fail_dup; return -1;}
    return dup(fd);
}
#define dup mock_dup
''' + message + queue + push + transfer + pop + r'''
#undef dup
#define CLIENTS 24
#define ROUNDS 400
static struct horizon_fd_queue queue = { PTHREAD_MUTEX_INITIALIZER, PTHREAD_COND_INITIALIZER, NULL, NULL };
static char owners[CLIENTS];
/* One-shot start gate also works on macOS, which lacks pthread_barrier_t. */
static pthread_mutex_t gate = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t ready = PTHREAD_COND_INITIALIZER;
static unsigned arrived;
static void wait_start(void)
{
    pthread_mutex_lock(&gate);
    if (++arrived == 2*CLIENTS) pthread_cond_broadcast(&ready);
    while (arrived < 2*CLIENTS) pthread_cond_wait(&ready, &gate);
    pthread_mutex_unlock(&gate);
}

/* A client sends two descriptors, as a starting thread does; its values name it. */
static void *client( void *arg )
{
    int id = (int)(long)arg, round;

    wait_start();
    for (round = 0; round < ROUNDS; round++)
    {
        horizon_fd_queue_push( &queue, id * 100000 + round * 2, 0, &owners[id] );
        if (round % 7 == id % 7) sched_yield();
        horizon_fd_queue_push( &queue, id * 100000 + round * 2 + 1, 0, &owners[id] );
    }
    return NULL;
}

/* Its connection takes two and must get that client's, in the order sent. */
static void *server( void *arg )
{
    int id = (int)(long)arg, round;

    wait_start();
    for (round = 0; round < ROUNDS; round++)
    {
        unsigned int handle;
        int first = horizon_fd_queue_pop( &queue, &handle, &owners[id] );
        int second = horizon_fd_queue_pop( &queue, &handle, &owners[id] );

        assert( first == id * 100000 + round * 2 );
        assert( second == first + 1 );
    }
    return NULL;
}

int main(void)
{
    pthread_t clients[CLIENTS], servers[CLIENTS];
    unsigned int handle = 0;
    long i;

    int pair[2];
    assert(!pipe(pair));
    fail_dup=EMFILE;
    assert(horizon_fd_queue_try_dup(&queue,pair[0],42,NULL)==EMFILE);
    fail_dup=-1;
    errno=EBADF;
    assert(horizon_fd_queue_try_dup(&queue,pair[0],42,NULL)==EMFILE);
    fail_dup=EBADF;
    assert(horizon_fd_queue_try_dup(&queue,pair[0],42,NULL)==EBADF);
    assert(!queue.head && !queue.tail);
    fail_dup=0;
    assert(!horizon_fd_queue_try_dup(&queue,pair[0],43,NULL));
    int copy=horizon_fd_queue_pop(&queue,&handle,NULL);
    assert(copy>=0 && copy!=pair[0] && handle==43);
    close(copy); close(pair[0]); close(pair[1]);

    /* Without owners the queue is first in, first out, as it always was. */
    horizon_fd_queue_push( &queue, 11, 5, NULL );
    horizon_fd_queue_push( &queue, 12, 6, NULL );
    assert( horizon_fd_queue_pop( &queue, &handle, NULL ) == 11 && handle == 5 );
    assert( horizon_fd_queue_pop( &queue, &handle, &owners[0] ) == 12 && handle == 6 );
    /* One with an owner is skipped by another taker and found by its own. */
    horizon_fd_queue_push( &queue, 21, 0, &owners[1] );
    horizon_fd_queue_push( &queue, 22, 0, &owners[2] );
    horizon_fd_queue_push( &queue, 23, 0, NULL );
    assert( horizon_fd_queue_pop( &queue, &handle, &owners[2] ) == 22 );
    assert( horizon_fd_queue_pop( &queue, &handle, &owners[3] ) == 23 );
    assert( horizon_fd_queue_pop( &queue, &handle, &owners[1] ) == 21 );
    assert( !queue.head && !queue.tail );


    for (i = 0; i < CLIENTS; i++)
    {
        assert( !pthread_create( &servers[i], NULL, server, (void *)i ) );
        assert( !pthread_create( &clients[i], NULL, client, (void *)i ) );
    }
    for (i = 0; i < CLIENTS; i++)
    {
        assert( !pthread_join( clients[i], NULL ) );
        assert( !pthread_join( servers[i], NULL ) );
    }
    assert( !queue.head && !queue.tail );
    puts( "descriptor queue: order without owners, own descriptors under 24 concurrent senders, empty at the end" );
    return 0;
}
'''
with tempfile.TemporaryDirectory() as directory:
    path = Path(directory) / 'fd_owner.c'
    path.write_text(fixture)
    binary = Path(directory) / 'fd_owner'
    subprocess.run(['gcc', '-fsanitize=address,undefined', '-g', '-pthread', '-o', str(binary), str(path)], check=True)
    subprocess.run([str(binary)], check=True, timeout=120)
    # Again without instrumentation, where the threads really run at once.
    subprocess.run(['gcc', '-O2', '-pthread', '-o', str(binary), str(path)], check=True)
    for _ in range(5):
        subprocess.run([str(binary)], check=True, timeout=120, stdout=subprocess.DEVNULL)
