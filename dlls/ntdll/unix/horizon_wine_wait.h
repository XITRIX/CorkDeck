/*
 * Wine object operations for Horizon payloads. Called under the object lock.
 * SPDX-License-Identifier: LGPL-2.1-or-later
 */
_Static_assert( offsetof(struct horizon_server_object, wine) == 0, "Wine object header" );

/* A direct select can run on a Windows stack. Never publish its stack
 * address as a Horizon arbitration key or make a notifying thread follow
 * pointers into that stack. Only blocking requests allocate this storage.
 * The connection pins the Wine thread through unqueue and reply. */
struct horizon_wait_binding
{
    struct horizon_sync_waiter waiter;
    struct horizon_server_connection connection;
    struct select_request request;
    struct horizon_sync_link links[MAXIMUM_WAIT_OBJECTS];
};

static void horizon_release_wait_binding( struct thread *thread )
{
    if (!thread->binding) return;
    assert( !thread->owner && !thread->wait && !thread->binding->waiter.queued );
    pthread_cond_destroy( &thread->binding->waiter.cond );
    free( thread->binding );
    thread->binding = NULL;
}

static struct horizon_sync_waiter *horizon_bind_wait_locked( struct thread *thread,
                                                             const struct horizon_sync_waiter *pending )
{
    struct horizon_wait_binding *binding = thread->binding;
    struct horizon_server_connection *caller = pending->connection;
    assert( !thread->owner && !thread->wait );
    if (!binding)
    {
        if (!(binding = calloc( 1, sizeof(*binding) ))) return NULL;
        if (pthread_cond_init( &binding->waiter.cond, NULL ))
        {
            free( binding );
            return NULL;
        }
        thread->binding = binding;
    }
    /* Leave the native condition variable initialized across waits. */
    memset( &binding->waiter, 0, offsetof( struct horizon_sync_waiter, cond ) );
    binding->connection.owner = caller->owner;
    binding->connection.pid = caller->pid;
    binding->connection.tid = caller->tid;
    binding->connection.thread = caller->thread;
    binding->request = *pending->request;
    binding->waiter.connection = &binding->connection;
    binding->waiter.request = &binding->request;
    binding->waiter.links = binding->links;
    return &binding->waiter;
}

static struct horizon_sync_link *horizon_wait_link( struct wait_queue_entry *entry )
{
    return &entry->wait->thread->owner->links[entry - entry->wait->queues];
}

/* A completion waiter consumes a message on its own object, but queues on
 * the port. Remember the original port for removal even if it is rebound. */
static int horizon_add_queue( struct object *obj, struct wait_queue_entry *entry )
{
    struct object *source = &horizon_wait_link( entry )->source->wine;
    if (source != obj) grab_object( source );
    return add_queue( source, entry );
}

static void horizon_remove_queue( struct object *obj, struct wait_queue_entry *entry )
{
    struct object *source = &horizon_wait_link( entry )->source->wine;
    remove_queue( source, entry );
    if (source != obj) release_object( source );
}

static int horizon_wait_signaled( struct object *obj, struct wait_queue_entry *entry )
{
    struct horizon_server_object *object = (void *)obj;
    (void)entry;
    if (object->type == HORIZON_SERVER_OBJECT_MSG_QUEUE)
    {
        struct horizon_msgq *queue = horizon_msgq_find( &horizon_msg_queues, object->queue_tid );
        if (queue) horizon_server_refresh_wait_queue_locked( queue );
    }
    return horizon_server_object_is_signaled( object );
}

static void horizon_wait_satisfied( struct object *obj, struct wait_queue_entry *entry )
{
    if (horizon_server_consume_signal( (void *)obj )) make_wait_abandoned( entry );
}

static void horizon_destroy_payload( struct object *obj )
{
    struct horizon_server_object *object = (void *)obj;
    if (object->type == HORIZON_SERVER_OBJECT_THREAD) horizon_release_wait_binding( &object->sync_thread );
    if (obj->ops == &mutex_sync_ops) mutex_sync_destroy( obj );
    if (object->type == HORIZON_SERVER_OBJECT_PROCESS && object->process &&
        object->process != &horizon_root_process)
    {
        assert( object->process->exiting && !object->process->handles );
        free( object->process );
    }
    horizon_server_free_object( (void *)obj );
}

static const struct object_ops *horizon_object_ops( int type )
{
    static struct type_descr types[HORIZON_SERVER_OBJECT_IO_RESERVE + 1];
    static struct object_ops ops[HORIZON_SERVER_OBJECT_IO_RESERVE + 1];
    assert( type > 0 && type <= HORIZON_SERVER_OBJECT_IO_RESERVE );
    struct object_ops *dispatch = type == HORIZON_SERVER_OBJECT_EVENT ? &event_sync_ops :
                                  type == HORIZON_SERVER_OBJECT_SEMAPHORE ? &semaphore_sync_ops :
                                  type == HORIZON_SERVER_OBJECT_MUTEX ? &mutex_sync_ops : &ops[type];
    if (!dispatch->size)
    {
#if defined(__SWITCH2__) && !defined(HORIZON_STANDALONE_SYNTAX)
        types[type].index = horizon_query_type_index( type );
#endif
        *dispatch = (struct object_ops){
            .size = sizeof(struct horizon_server_object), .type = &types[type],
            .add_queue = horizon_add_queue, .remove_queue = horizon_remove_queue,
            .signaled = horizon_wait_signaled, .satisfied = horizon_wait_satisfied,
            .destroy = horizon_destroy_payload
        };
        if (dispatch != &ops[type])
        {
            dispatch->add_queue = add_queue;
            dispatch->remove_queue = remove_queue;
            dispatch->signaled = type == HORIZON_SERVER_OBJECT_MUTEX ? mutex_sync_signaled :
                                 type == HORIZON_SERVER_OBJECT_EVENT ? event_sync_signaled : semaphore_sync_signaled;
            dispatch->satisfied = type == HORIZON_SERVER_OBJECT_MUTEX ? mutex_sync_satisfied :
                                  type == HORIZON_SERVER_OBJECT_EVENT ? event_sync_satisfied : semaphore_sync_satisfied;
        }
    }
    return dispatch;
}

static struct horizon_server_object *horizon_new_object( int type )
{
    struct horizon_server_object *object = alloc_object( horizon_object_ops( type ) );
    if (object)
    {
        object->type = type;
        if (type == HORIZON_SERVER_OBJECT_THREAD) list_init( &object->sync_thread.mutex_list );
        object->file_fd = object->file_peer_fd = -1;
    }
    return object;
}

static int is_thread_suspended( struct thread *thread )
{
    return thread->owner->connection->thread->thread.suspend != 0;
}

/* Check the objects Wine retained at registration, even if a numeric
 * handle has since closed. No handle lookup or second consumption. */
static unsigned int horizon_sync_check_locked( struct horizon_sync_waiter *waiter )
{
    int status = check_wait( waiter->wine_thread );

    if (status == -1) return HORIZON_STATUS_TIMEOUT;
#ifdef NX_WAIT_TRACE
    if (waiter->edge.start)
    {
        waiter->edge.setter = waiter->links[0].object->event_setter;
        waiter->edge.sets = waiter->links[0].object->event_sets;
    }
#endif
    waiter->count = 0;
    return end_wait( waiter->wine_thread, status );
}

/* Wine wake_up() restarts traversal on success. A positive result must
 * therefore have already detached every entry via end_wait(). */
static int wake_thread( struct thread *thread )
{
    struct horizon_sync_waiter *waiter = thread->owner;
    struct horizon_server_connection *previous = horizon_server_current;
    struct horizon_server_object *target = waiter->connection->thread;

    if (is_thread_suspended( thread ) ||
        ((waiter->request->flags & HORIZON_SELECT_ALERTABLE) && target->apc_first) ||
        (horizon_asyncs.head && horizon_async_ready_for( &horizon_asyncs, waiter->connection->pid, waiter->connection->tid,
                                                       horizon_async_now(), HORIZON_ASYNC_STALE )))
    {
        horizon_sync_notify_locked( waiter );
        return 0;
    }
    horizon_server_current = waiter->connection;
    waiter->status = horizon_sync_check_locked( waiter );
    horizon_server_current = previous;
    if (waiter->status == HORIZON_STATUS_TIMEOUT) return 0;
#ifdef NX_WAIT_TRACE
    if (waiter->edge.start)
    {
        waiter->edge.notifier = previous ? previous->tid : 0;
        waiter->edge.signal = armTicksToNs(armGetSystemTick());
        if (waiter->edge.notifier && nx_last_tid == waiter->edge.notifier)
            waiter->edge.signal_rip = nx_last_guest;
    }
#endif
    waiter->completed = 1;
    horizon_sync_notify_locked( waiter );
    return 1;
}
