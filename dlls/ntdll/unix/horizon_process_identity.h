/* A process has one waitable identity independent of the number of handles.
 * The server object lock protects both the process and its handle table.
 * SPDX-License-Identifier: LGPL-2.1-or-later
 */
static struct horizon_server_handle_entry *horizon_open_process_locked( struct process *target )
{
    struct horizon_server_object *object = target->identity;

    if (!object)
    {
        if (!(object = horizon_new_object( HORIZON_SERVER_OBJECT_PROCESS ))) return NULL;
        object->id = target->id;
        object->process = target;
        target->identity = object;
    }
    return horizon_server_create_handle_for_object_locked( object );
}

static struct horizon_server_handle_entry *horizon_open_current_process_locked(void)
{
    return horizon_open_process_locked( &horizon_process );
}

#ifdef HORIZON_PROCESS_REQUESTS
static int horizon_server_handle_get_process_info( struct horizon_server_connection *connection,
                                                   const unsigned char *message )
{
    const struct get_process_info_request *request = (const void *)message;
    struct get_process_info_reply reply = {0};
    struct pe_image_info image;
    struct horizon_server_handle_entry *entry;
    struct process *target = NULL;

    pthread_mutex_lock( &horizon_server_objects_mutex );
    if (request->handle == HORIZON_CURRENT_PROCESS_HANDLE) target = &horizon_process;
    else if (!(entry = horizon_server_find_handle_locked( request->handle )))
        reply.__header.error = HORIZON_STATUS_INVALID_HANDLE;
    else if (entry->object->type != HORIZON_SERVER_OBJECT_PROCESS)
        reply.__header.error = HORIZON_STATUS_OBJECT_TYPE_MISMATCH;
    else if (!(entry->access & HORIZON_PROCESS_QUERY_LIMITED_INFORMATION))
        reply.__header.error = HORIZON_STATUS_ACCESS_DENIED;
    else if (!(target = entry->object->process))
        reply.__header.error = HORIZON_STATUS_INVALID_HANDLE;

    if (target)
    {
        horizon_fill_process_info( target, &reply );
        if (request->__header.reply_size)
        {
            if (target->exiting) reply.__header.error = HORIZON_STATUS_PROCESS_IS_TERMINATING;
            else if (!target->image_info.machine) reply.__header.error = HORIZON_STATUS_NOT_SUPPORTED;
            else
            {
                image = target->image_info;
                reply.__header.reply_size = request->__header.reply_size < sizeof(image) ?
                                            request->__header.reply_size : sizeof(image);
            }
        }
    }
    pthread_mutex_unlock( &horizon_server_objects_mutex );
    return horizon_server_write_reply( connection->reply_fd, &reply, sizeof(reply),
                                       reply.__header.reply_size ? &image : NULL, reply.__header.reply_size );
}
#endif
