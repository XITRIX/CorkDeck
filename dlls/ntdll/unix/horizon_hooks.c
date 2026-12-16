/* Host for Wine's server/hook.c. One thread-local table per message queue.
 * SPDX-License-Identifier: LGPL-2.1-or-later */
#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "ntstatus.h"
#define WIN32_NO_STATUS
#include "wine/server_protocol.h"
#include "wine/list.h"
#include "horizon_hooks.h"

struct object { const struct object_ops *ops; };
struct object_ops
{
    size_t size;
    const void *type;
    void (*dump)( struct object *, int );
    void (*destroy)( struct object * );
};
static const char no_type;

/* The queue owns the thread, desktop and process for the full lifetime
 * of its hooks. Cross-thread registrations require separate lifetimes. */
struct process { unsigned int suspend; };
struct desktop { struct hook_table *global_hooks; struct list threads; };
struct thread
{
    struct process *process;
    struct desktop *desktop;
    struct list desktop_entry;
    int desktop_users;
    thread_id_t tid;
    struct hook_table *table;
};
struct horizon_hooks
{
    struct process process;
    struct desktop desktop;
    struct thread thread;
};
static struct thread *current;
static struct
{
    queue_shm_t *shm;
    unsigned int error;
    const void *input;
    void *output;
    data_size_t len, capacity, used;
} call;

static void set_error( unsigned int status ) { call.error = status; }
static void *mem_alloc( size_t size )
{
    void *p = malloc( size );
    if (!p) set_error( STATUS_NO_MEMORY );
    return p;
}
static void *memdup( const void *src, size_t size )
{
    void *p = mem_alloc( size );
    if (p && size) memcpy( p, src, size );
    return p;
}
static void *alloc_object( const struct object_ops *ops )
{
    struct object *obj = mem_alloc( ops->size );
    if (obj) obj->ops = ops;
    return obj;
}
static void set_reply_data( const void *data, data_size_t size )
{
    call.used = min( call.capacity, size );
    if (call.used) memcpy( call.output, data, call.used );
}
static void add_queue_hook_count( struct thread *thread, int index, int delta )
{
    assert( thread == current );
    call.shm->hooks_count[index] += delta;
}
static user_handle_t alloc_user_handle( void *ptr, void *shared, int type )
{
    user_handle_t handle;
    unsigned int status = horizon_hook_alloc( &handle );
    if (status) set_error( status );
    return status ? 0 : handle;
}
static void *get_user_object( user_handle_t handle, int type );
#define grab_object(obj) (obj)
#define release_object(obj) ((void)(obj))
#define get_queue_hooks(thread) ((thread)->table)
#define set_queue_hooks(thread,t) ((thread)->table = (t))
#define get_thread_desktop(thread,access) ((thread)->desktop)
#define get_thread_from_id(id) ((id) == current->tid ? current : NULL)
#define get_process_from_id(id) ((struct process *)NULL)
#define get_process_id(p) 0
#define get_thread_id(t) ((t)->tid)
#define free_user_handle(handle) horizon_hook_free(handle)
#define get_req_data_size() call.len
#define get_req_data() call.input
#define get_reply_max_size() call.capacity
/* Out-of-context event hooks are rejected at admission. */
#define post_win_event(...) set_error(STATUS_NOT_SUPPORTED)
#define DECL_HANDLER(n) static void handle_##n( const struct n##_request *req, struct n##_reply *reply )
#include "wine_server_hook.inc"

static void *get_user_object( user_handle_t handle, int type )
{
    struct hook *hook;
    if (type == NTUSER_OBJ_HOOK && current->table)
        for (int i = 0; i < NB_HOOKS; i++)
            LIST_FOR_EACH_ENTRY( hook, &current->table->hooks[i], struct hook, chain )
                if (hook->handle == handle) return hook;
    set_error( STATUS_INVALID_HANDLE );
    return NULL;
}

void horizon_hook_destroy( struct horizon_hooks *hooks )
{
    if (!hooks) return;
    if (hooks->thread.table)
    {
        hook_table_destroy( &hooks->thread.table->obj );
        free( hooks->thread.table );
    }
    free( hooks );
}

void horizon_hook_request( struct horizon_hooks **slot, unsigned int tid, queue_shm_t *shm,
                           const union generic_request *request, const void *data, data_size_t len,
                           union generic_reply *reply, WCHAR *module )
{
    struct horizon_hooks *hooks = *slot;
    int req = request->request_header.req;
    if (req == REQ_set_hook)
    {
        const struct set_hook_request *set = &request->set_hook_request;
        if (!tid || set->tid != tid || set->pid || !(set->flags & WINEVENT_INCONTEXT) ||
            set->id == WH_WINEVENT || set->id == WH_MOUSE_LL || set->id == WH_KEYBOARD_LL)
        {
            reply->reply_header.error = STATUS_NOT_SUPPORTED;
            return;
        }
        if (len % sizeof(WCHAR) || len > (MAX_PATH - 1) * sizeof(WCHAR) || (len && !data))
        {
            reply->reply_header.error = STATUS_INVALID_PARAMETER;
            return;
        }
        if (!hooks)
        {
            if (!(hooks = calloc( 1, sizeof(*hooks) )))
            {
                reply->reply_header.error = STATUS_NO_MEMORY;
                return;
            }
            list_init( &hooks->desktop.threads );
            hooks->thread.tid = tid;
            hooks->thread.process = &hooks->process;
            hooks->thread.desktop = &hooks->desktop;
            *slot = hooks;
        }
    }
    if (!hooks || hooks->thread.tid != tid)
    {
        if (req != REQ_start_hook_chain) reply->reply_header.error = STATUS_INVALID_HANDLE;
        return;
    }
    current = &hooks->thread;
    memset( &call, 0, sizeof(call) );
    call.shm = shm;
    call.input = data;
    call.len = len;
    call.output = module;
    call.capacity = min( request->request_header.reply_size, (MAX_PATH - 1) * sizeof(WCHAR) );
#define DISPATCH(n) case REQ_##n: handle_##n( &request->n##_request, &reply->n##_reply ); break
    switch (req)
    {
    DISPATCH(set_hook);
    DISPATCH(start_hook_chain);
    DISPATCH(get_hook_info);
    DISPATCH(finish_hook_chain);
    case REQ_remove_hook:
    {
        /* Wine retains a tombstone until the last nested chain finishes.
         * CallNextHookEx still needs that handle, a second removal must fail. */
        const struct remove_hook_request *remove = &request->remove_hook_request;
        struct hook *hook = remove->handle ? get_user_object( remove->handle, NTUSER_OBJ_HOOK ) : NULL;
        if (hook && !hook->proc) set_error( STATUS_INVALID_HANDLE );
        else handle_remove_hook( remove, &reply->remove_hook_reply );
        break;
    }
    default: set_error( STATUS_INVALID_PARAMETER );
    }
#undef DISPATCH
    reply->reply_header.error = call.error;
    reply->reply_header.reply_size = call.used;
    current = NULL;
    memset( &call, 0, sizeof(call) );
}
