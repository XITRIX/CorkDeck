/* Read-only Horizon server queries. Included by horizon.c under __SWITCH2__.
 * Type rights and generic mappings follow the type_descr definitions in
 * the Wine server. They describe the type, never grant access to a handle. */
struct horizon_query_type
{
    const char *name;
    unsigned int valid;
    struct generic_map mapping;
};

static const struct horizon_query_type horizon_query_types[] =
{
    /* Name                  Valid       Generic read, write, execute and all */
    { "Directory",          0x000f000f, { 0x00020003, 0x0002000c, 0x00020003, 0x000f000f } },
    { "SymbolicLink",       0x000f0001, { 0x00020001, 0x00020000, 0x00020001, 0x000f0001 } },
    { "Token",              0x001f01ff, { 0x0002001a, 0x000201e0, 0x00020005, 0x000f01ff } },
    { "Process",            0x001fffff, { 0x00020410, 0x00020bea, 0x00121001, 0x001fffff } },
    { "Thread",             0x001fffff, { 0x00020048, 0x00020437, 0x00121800, 0x001fffff } },
    { "Event",              0x001f0003, { 0x00020001, 0x00020002, 0x00120000, 0x001f0003 } },
    { "Mutant",             0x001f0001, { 0x00020001, 0x00020000, 0x00120000, 0x001f0001 } },
    { "Semaphore",          0x001f0003, { 0x00020001, 0x00020002, 0x00120000, 0x001f0003 } },
    { "Timer",              0x001f0003, { 0x00020001, 0x00020002, 0x00120000, 0x001f0003 } },
    { "KeyedEvent",         0x001f0003, { 0x00020001, 0x00020002, 0x00020000, 0x000f0003 } },
    { "WindowStation",      0x000f037f, { 0x00020303, 0x0002001c, 0x00020060, 0x000f037f } },
    { "Desktop",            0x000f01ff, { 0x00020041, 0x000200be, 0x00020100, 0x000f01ff } },
    { "IoCompletion",       0x001f0003, { 0x00020001, 0x00020002, 0x00120000, 0x001f0003 } },
    { "File",               0x001f01ff, { 0x00120089, 0x00120116, 0x001200a0, 0x001f01ff } },
    { "Section",            0x001f001f, { 0x00020005, 0x00020002, 0x00020008, 0x000f001f } },
    { "Key",                0x001f003f, { 0x00020019, 0x00020006, 0x00020039, 0x000f003f } },
    { "UserApcReserve",     0x000f0003, { 0x00020001, 0x00020002, 0x00020000, 0x000f0003 } },
    { "IoCompletionReserve",0x000f0003, { 0x00020001, 0x00020002, 0x00020000, 0x000f0003 } },
    { "Queue",              SYNCHRONIZE, { 0, 0, SYNCHRONIZE, SYNCHRONIZE } },
};

static unsigned int horizon_query_type_index( int kind )
{
    switch (kind)
    {
    case HORIZON_SERVER_OBJECT_DIRECTORY:         return 0;
    case HORIZON_SERVER_OBJECT_SYMLINK:           return 1;
    case HORIZON_SERVER_OBJECT_TOKEN:             return 2;
    case HORIZON_SERVER_OBJECT_PROCESS:           return 3;
    case HORIZON_SERVER_OBJECT_THREAD:            return 4;
    case HORIZON_SERVER_OBJECT_EVENT:             return 5;
    case HORIZON_SERVER_OBJECT_MUTEX:             return 6;
    case HORIZON_SERVER_OBJECT_SEMAPHORE:         return 7;
    case HORIZON_SERVER_OBJECT_TIMER:             return 8;
    case HORIZON_SERVER_OBJECT_KEYED_EVENT:       return 9;
    case HORIZON_SERVER_OBJECT_WINSTATION:        return 10;
    case HORIZON_SERVER_OBJECT_DESKTOP:           return 11;
    case HORIZON_SERVER_OBJECT_COMPLETION_WAIT:
    case HORIZON_SERVER_OBJECT_COMPLETION:        return 12;
    case HORIZON_SERVER_OBJECT_NSI:
    case HORIZON_SERVER_OBJECT_SOCK:
    case HORIZON_SERVER_OBJECT_NAMED_PIPE:
    case HORIZON_SERVER_OBJECT_FILE:              return 13;
    case HORIZON_SERVER_OBJECT_MAPPING:           return 14;
    case HORIZON_SERVER_OBJECT_REG_KEY:           return 15;
    case HORIZON_SERVER_OBJECT_RESERVE:           return 16;
    case HORIZON_SERVER_OBJECT_IO_RESERVE:        return 17;
    case HORIZON_SERVER_OBJECT_MSG_QUEUE:         return 18;
    default: return ARRAY_SIZE(horizon_query_types);
    }
}

/* Use Wine's generic mapping on the same descriptors reported to clients. */
static unsigned int horizon_mapped_access( int type, unsigned int access )
{
    unsigned int i = horizon_query_type_index( type );
    if (i >= ARRAY_SIZE(horizon_query_types)) return access;
    if (access & MAXIMUM_ALLOWED) access = (access & ~MAXIMUM_ALLOWED) | GENERIC_ALL;
    return map_access( access, &horizon_query_types[i].mapping ) & horizon_query_types[i].valid;
}

/* Only count objects reachable through the handle table. Other refs belong
 * to server internals, including waiters, and must not inflate these totals. */
static struct object_type_info horizon_type_counts[ARRAY_SIZE(horizon_query_types)];

static void horizon_count_handle_locked( struct horizon_server_object *object, int add )
{
    unsigned int i = horizon_query_type_index( object->type );
    struct object_type_info *info;

    if (i >= ARRAY_SIZE(horizon_type_counts)) return;
    info = &horizon_type_counts[i];
    if (add)
    {
        if (horizon_handle_count( object ) == 1) ++info->obj_count;
        ++info->handle_count;
        if (info->obj_count > info->obj_max) info->obj_max = info->obj_count;
        if (info->handle_count > info->handle_max) info->handle_max = info->handle_count;
    }
    else
    {
        if (horizon_handle_count( object ) == 1) --info->obj_count;
        --info->handle_count;
    }
}

static int horizon_server_handle_system_handles( struct horizon_server_connection *connection,
                                                 const unsigned char *message )
{
    const struct get_system_handles_request *req = (const void *)message;
    struct get_system_handles_reply reply = {0};
    struct enum_handle_info info = {0};
    struct handle_info *data = NULL;
    struct process *owner;
    int result;

    /* Count and copy in one critical section. No host addresses on the wire. */
    pthread_mutex_lock( &horizon_server_objects_mutex );
    if (!horizon_root_process.id) horizon_root_process.id = connection->pid;
    for (owner = &horizon_root_process; owner; owner = owner->next) enum_handles( owner, &info );
    reply.count = info.count;
    if (reply.count > req->__header.reply_size / sizeof(*data))
        reply.__header.error = STATUS_BUFFER_TOO_SMALL;
    else if (reply.count && !(data = calloc( reply.count, sizeof(*data) )))
        reply.__header.error = STATUS_NO_MEMORY;
    else if (reply.count)
    {
        info.handle = data;
        for (owner = &horizon_root_process; owner; owner = owner->next)
        {
            struct handle_info *entry = info.handle;
            enum_handles( owner, &info );
            /* Numeric handles can coincide. Resolve each row in its owner's table. */
            for (; entry < info.handle; ++entry)
            {
                int index = handle_to_index( entry->handle );
                entry->access = horizon_reported_access( owner->handles->entries[index].node );
                entry->handle += HORIZON_HANDLE_BASE;
            }
        }
        reply.__header.reply_size = reply.count * sizeof(*data);
    }
    pthread_mutex_unlock( &horizon_server_objects_mutex );
    result = horizon_server_write_reply( connection->reply_fd, &reply, sizeof(reply), data, reply.__header.reply_size );
    free( data );
    return result;
}

static int horizon_server_handle_object_types( struct horizon_server_connection *connection,
                                               const unsigned char *message, int all )
{
    const struct get_object_type_request *req = (const void *)message;
    struct get_object_types_reply reply = {0};
    struct horizon_server_handle_entry *entry;
    unsigned int first = 0, end = ARRAY_SIZE(horizon_query_types), size = 0;
    /* The largest name is IoCompletionReserve. Pad each variable-length
     * record to four bytes for the next object_type_info. */
    unsigned int buffer[ARRAY_SIZE(horizon_query_types) * (sizeof(struct object_type_info) + 40) / 4] = {0};

    pthread_mutex_lock( &horizon_server_objects_mutex );
    if (!all)
    {
        if (req->handle == HORIZON_CURRENT_PROCESS_HANDLE)
            first = horizon_query_type_index( HORIZON_SERVER_OBJECT_PROCESS );
        else if (req->handle == HORIZON_CURRENT_THREAD_HANDLE)
            first = horizon_query_type_index( HORIZON_SERVER_OBJECT_THREAD );
        else if ((entry = horizon_server_find_handle_locked( req->handle )))
            first = horizon_query_type_index( entry->object->type );
        else first = end;
        if (first >= end) reply.__header.error = STATUS_INVALID_HANDLE;
        else end = first + 1;
    }
    for (unsigned int i = first; i < end; i++)
    {
        const struct horizon_query_type *type = &horizon_query_types[i];
        struct object_type_info info = horizon_type_counts[i];
        unsigned int len = strlen( type->name );
        WCHAR *name;
        info.name_len = len * sizeof(WCHAR);
        info.index = i;
        info.valid_access = type->valid;
        info.mapping = type->mapping;
        if (sizeof(info) + info.name_len > sizeof(buffer) - size)
        {
            reply.__header.error = STATUS_BUFFER_OVERFLOW;
            break;
        }
        memcpy( (char *)buffer + size, &info, sizeof(info) );
        size += sizeof(info);
        name = (WCHAR *)((char *)buffer + size);
        for (unsigned int j = 0; j < len; ++j) name[j] = type->name[j];
        size += all ? (info.name_len + 3) & ~3u : info.name_len;
    }
    pthread_mutex_unlock( &horizon_server_objects_mutex );
    if (size > req->__header.reply_size) reply.__header.error = STATUS_BUFFER_OVERFLOW;
    if (!reply.__header.error)
    {
        if (all) reply.count = end;
        reply.__header.reply_size = size;
    }
    return horizon_server_write_reply( connection->reply_fd, &reply,
                                       all ? sizeof(reply) : sizeof(struct get_object_type_reply),
                                       buffer, reply.__header.reply_size );
}

static unsigned int horizon_check_primary_token( unsigned int handle, unsigned int access )
{
    struct horizon_server_handle_entry *entry;
    unsigned int status = 0;

    /* Process and effective-token pseudo handles refer to the current
     * identity. There is no thread impersonation on this server. */
    if (access == TOKEN_QUERY && (handle == 0xfffffffcu || handle == 0xfffffffau)) return 0;
    pthread_mutex_lock( &horizon_server_objects_mutex );
    if (!(entry = horizon_server_find_handle_locked( handle ))) status = STATUS_INVALID_HANDLE;
    else if (entry->object->type != HORIZON_SERVER_OBJECT_TOKEN) status = STATUS_OBJECT_TYPE_MISMATCH;
    else if ((entry->access & access) != access) status = STATUS_ACCESS_DENIED;
    else if (entry->object != horizon_primary_token) status = STATUS_NOT_SUPPORTED;
    pthread_mutex_unlock( &horizon_server_objects_mutex );
    return status;
}

/* Adapt server/token.c get_token_groups to the single local identity.
 * Keep Wine's ordinary interactive groups and logon SID, without granting
 * the administrator membership or privileges of token_create_admin(). */
static int horizon_server_handle_token_groups( struct horizon_server_connection *connection,
                                               const unsigned char *message )
{
    const struct get_token_groups_request *req = (const void *)message;
    struct get_token_groups_reply reply = {0};
    enum { enabled = SE_GROUP_MANDATORY | SE_GROUP_ENABLED_BY_DEFAULT | SE_GROUP_ENABLED };
    static const struct { unsigned int attrs; struct sid sid; } groups[] =
    {
        { enabled, { SID_REVISION, 1, SECURITY_WORLD_SID_AUTHORITY, { SECURITY_WORLD_RID } } },
        { enabled, { SID_REVISION, 1, SECURITY_LOCAL_SID_AUTHORITY, { SECURITY_LOCAL_RID } } },
        { enabled, { SID_REVISION, 1, SECURITY_NT_AUTHORITY, { SECURITY_INTERACTIVE_RID } } },
        { enabled, { SID_REVISION, 1, SECURITY_NT_AUTHORITY, { SECURITY_AUTHENTICATED_USER_RID } } },
        { enabled | SE_GROUP_OWNER, { SID_REVISION, 5, SECURITY_NT_AUTHORITY,
                                     { SECURITY_NT_NON_UNIQUE, 0, 0, 0, DOMAIN_GROUP_RID_USERS } } },
        { enabled, { SID_REVISION, 2, SECURITY_NT_AUTHORITY, { SECURITY_BUILTIN_DOMAIN_RID, DOMAIN_ALIAS_RID_USERS } } },
        { enabled | SE_GROUP_LOGON_ID, { SID_REVISION, 3, SECURITY_NT_AUTHORITY, { SECURITY_LOGON_IDS_RID, 0, 0 } } }
    };
    unsigned int buffer[ARRAY_SIZE(groups) * (1 + sizeof(struct sid) / sizeof(unsigned int))], count = 0;

    reply.__header.error = horizon_check_primary_token( req->handle, TOKEN_QUERY );
    if (!reply.__header.error)
    {
        for (unsigned int i = 0; i < ARRAY_SIZE(groups); ++i)
        {
            if (req->attr_mask && !(groups[i].attrs & req->attr_mask)) continue;
            buffer[count++] = groups[i].attrs;
            reply.sid_len += offsetof( struct sid, sub_auth[groups[i].sid.sub_count] );
        }
        reply.attr_len = count * sizeof(*buffer);
        if (reply.attr_len + reply.sid_len > req->__header.reply_size)
            reply.__header.error = STATUS_BUFFER_TOO_SMALL;
        else
        {
            unsigned char *dest = (unsigned char *)(buffer + count);
            for (unsigned int i = 0; i < ARRAY_SIZE(groups); ++i)
            {
                const struct sid *sid = &groups[i].sid;
                unsigned int len = offsetof( struct sid, sub_auth[sid->sub_count] );
                if (req->attr_mask && !(groups[i].attrs & req->attr_mask)) continue;
                memcpy( dest, sid, len );
                dest += len;
            }
            reply.__header.reply_size = reply.attr_len + reply.sid_len;
        }
    }
    return horizon_server_write_reply( connection->reply_fd, &reply, sizeof(reply), buffer, reply.__header.reply_size );
}

static int horizon_server_handle_token_privileges( struct horizon_server_connection *connection,
                                                   const unsigned char *message )
{
    const struct get_token_privileges_request *req = (const void *)message;
    struct get_token_privileges_reply reply = {0};

    reply.__header.error = horizon_check_primary_token( req->handle, TOKEN_QUERY );
    return horizon_server_write_reply( connection->reply_fd, &reply, sizeof(reply), NULL, 0 );
}

static int horizon_server_handle_adjust_token_privileges( struct horizon_server_connection *connection,
                                                          const unsigned char *message )
{
    const struct adjust_token_privileges_request *req = (const void *)message;
    struct adjust_token_privileges_reply reply = {0};
    unsigned int access = TOKEN_ADJUST_PRIVILEGES;

    /* Match server/token.c for a token with no privileges. Disabling all is
     * a no-op. No requested LUID is present, so no previous entries exist. */
    if (req->get_modified_state) access |= TOKEN_QUERY;
    reply.__header.error = horizon_check_primary_token( req->handle, access );
    if (!reply.__header.error && !req->disable_all && req->__header.request_size)
        reply.__header.error = req->__header.request_size % sizeof(struct luid_attr) ?
                               STATUS_INVALID_PARAMETER : STATUS_NOT_ALL_ASSIGNED;
    return horizon_server_write_reply( connection->reply_fd, &reply, sizeof(reply), NULL, 0 );
}
