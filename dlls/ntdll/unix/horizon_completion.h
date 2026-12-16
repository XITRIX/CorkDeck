/*
 * I/O completion ports for the Horizon server, after server/completion.c.
 *
 * A port queues messages: NtSetIoCompletion adds them, and so does I/O on a
 * file associated with the port. NtRemoveIoCompletion takes them. A thread
 * that finds the queue empty waits on its own completion wait object, which
 * takes the next message for it once the port has one, or abandons the wait
 * once the port's last handle is closed. This header holds the queue, those
 * rules and the queue lifetime. Use wine/server_protocol.h for the requests.
 */

#ifndef __WINE_HORIZON_COMPLETION_H
#define __WINE_HORIZON_COMPLETION_H

#include <stdlib.h>


#define HORIZON_FILE_SYNCHRONOUS_IO_ALERT            0x10
#define HORIZON_FILE_SYNCHRONOUS_IO_NONALERT         0x20
#define HORIZON_FILE_SKIP_COMPLETION_PORT_ON_SUCCESS 0x1
#define HORIZON_FILE_SKIP_SET_EVENT_ON_HANDLE        0x2
#define HORIZON_FILE_SKIP_SET_USER_EVENT_ON_FAST_IO  0x4

struct horizon_completion_msg
{
    struct horizon_completion_msg *next;
    unsigned long long ckey;
    unsigned long long cvalue;
    unsigned long long information;
    unsigned int status;
};

struct horizon_completion_queue
{
    struct horizon_completion_msg *head;
    struct horizon_completion_msg *tail;
    unsigned int depth;
};

/* Queues a message at the tail. Returns 0 when out of memory, which drops the
 * message as the server does. */
static inline int horizon_completion_add( struct horizon_completion_queue *queue, unsigned long long ckey,
                                          unsigned long long cvalue, unsigned int status,
                                          unsigned long long information )
{
    struct horizon_completion_msg *msg = malloc( sizeof(*msg) );

    if (!msg) return 0;
    msg->next = NULL;
    msg->ckey = ckey;
    msg->cvalue = cvalue;
    msg->information = information;
    msg->status = status;
    if (queue->tail) queue->tail->next = msg;
    else queue->head = msg;
    queue->tail = msg;
    queue->depth++;
    return 1;
}

/* Moves the message at the head into *msg. Returns 0 when the queue is empty. */
static inline int horizon_completion_take( struct horizon_completion_queue *queue,
                                           struct horizon_completion_msg *msg )
{
    struct horizon_completion_msg *head = queue->head;

    if (!head) return 0;
    if (!(queue->head = head->next)) queue->tail = NULL;
    queue->depth--;
    *msg = *head;
    msg->next = NULL;
    free( head );
    return 1;
}

static inline void horizon_completion_clear( struct horizon_completion_queue *queue )
{
    struct horizon_completion_msg msg;

    while (horizon_completion_take( queue, &msg )) ;
}

/* A completion wait is signaled once its port holds a message, or when it has
 * no port to wait on: none yet, or the port's last handle was closed. */
static inline int horizon_completion_wait_signaled( const struct horizon_completion_queue *port, int closed )
{
    return !port || closed || port->depth;
}

/* A signaled wait takes its message. Returns 1 when the wait is abandoned. */
static inline int horizon_completion_wait_satisfy( struct horizon_completion_queue *port, int closed,
                                                   struct horizon_completion_msg *msg, int *has_msg )
{
    if (!port || closed) return 1;
    *has_msg = horizon_completion_take( port, msg );
    return 0;
}

/* server/fd.c's is_fd_overlapped: only a handle opened for asynchronous I/O
 * can be associated with a port. */
static inline int horizon_completion_file_overlapped( unsigned int options )
{
    return !(options & (HORIZON_FILE_SYNCHRONOUS_IO_ALERT | HORIZON_FILE_SYNCHRONOUS_IO_NONALERT));
}

/* add_fd_completion: an I/O result reaches the file's port when it completed
 * asynchronously, or at once without FILE_SKIP_COMPLETION_PORT_ON_SUCCESS. */
static inline int horizon_completion_file_posts( int async, unsigned int flags )
{
    return async || !(flags & HORIZON_FILE_SKIP_COMPLETION_PORT_ON_SUCCESS);
}

/* set_fd_completion_mode: flags are added, never removed. */
static inline unsigned int horizon_completion_file_mode( unsigned int flags, unsigned int request )
{
    return flags | (request & (HORIZON_FILE_SKIP_COMPLETION_PORT_ON_SUCCESS |
                               HORIZON_FILE_SKIP_SET_EVENT_ON_HANDLE |
                               HORIZON_FILE_SKIP_SET_USER_EVENT_ON_FAST_IO));
}

#endif /* __WINE_HORIZON_COMPLETION_H */
