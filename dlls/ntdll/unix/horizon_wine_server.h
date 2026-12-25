/*
 * In-process host for the Wine server routines selected by wine_server_core.py.
 * SPDX-License-Identifier: LGPL-2.1-or-later
 *
 * All entry points run under horizon_server_objects_mutex. Each active select
 * owns one Wine thread_wait. The outer select loop owns deadlines, APCs, guest
 * suspension and the native condition variable. It passes no APC flags and
 * an infinite deadline to Wine. Neither a Unix daemon nor a second object
 * table is needed.
 */
#ifndef HORIZON_WINE_SERVER_H
#define HORIZON_WINE_SERVER_H

#include <assert.h>
#include <limits.h>
#include "../../../include/wine/list.h"

struct object;
struct process;
struct wait_queue_entry;
struct horizon_sync_waiter;
struct horizon_server_object;

/* Only the server operations implemented by this host. Wine private structs
 * do not cross the client/server wire. */
struct type_descr { unsigned int index, obj_count, obj_max, handle_count, handle_max; };
struct object_ops
{
    size_t size;
    struct type_descr *type;
    int (*add_queue)(struct object *, struct wait_queue_entry *);
    void (*remove_queue)(struct object *, struct wait_queue_entry *);
    int (*signaled)(struct object *, struct wait_queue_entry *);
    void (*satisfied)(struct object *, struct wait_queue_entry *);
    struct object *(*get_sync)(struct object *);
    int (*close_handle)(struct object *, struct process *, unsigned int);
    void (*destroy)(struct object *);
};

struct thread
{
    struct thread_wait *wait;
    struct horizon_sync_waiter *owner;
    struct horizon_wait_binding *binding;
    struct list system_apc, user_apc, mutex_list;
    struct { int cooperative; } *context;
};

static struct object_ops event_sync_ops, semaphore_sync_ops, mutex_sync_ops;
static int wake_thread( struct thread *thread );
static int is_thread_suspended( struct thread *thread );
static struct thread *wine_select_current;
static void *mem_alloc( size_t size ) { return calloc( 1, size ); }

/* The native payload owns names and resources. There are no kernel drivers,
 * server namespace entries or Unix timeout users attached to this header. */
#define free_kernel_objects(obj) ((void)0)
#define abandon_inproc_mutexes(tid) ((void)0)
#define unlink_named_object(obj) assert(!(obj)->name)
#define remove_timeout_user(user) assert(!(user))
#define set_error(status) ((void)0)
#define get_error() STATUS_OBJECT_TYPE_MISMATCH
#define current wine_select_current
#define current_time 0
#define monotonic_time 0
#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Wunused-parameter"
#pragma GCC diagnostic ignored "-Wsign-compare"
#include "wine_server_core.inc"
#pragma GCC diagnostic pop
#undef current
#undef current_time
#undef monotonic_time
#undef free_kernel_objects
#undef abandon_inproc_mutexes
#undef unlink_named_object
#undef remove_timeout_user
#undef set_error
#undef get_error

static struct horizon_server_object *horizon_new_object( int type );
static void horizon_server_free_object( struct horizon_server_object *object );
static inline unsigned int horizon_ref_count( const void *object )
{
    return ((const struct object *)object)->refcount;
}
static inline unsigned int horizon_handle_count( const void *object )
{
    return ((const struct object *)object)->handle_count;
}
#endif
