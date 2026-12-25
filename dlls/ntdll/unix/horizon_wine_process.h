/*
 * Server-side process lifetime. The caller holds horizon_server_objects_mutex
 * and must drain a process's connections before dropping its table.
 * SPDX-License-Identifier: LGPL-2.1-or-later
 */
#ifndef HORIZON_WINE_PROCESS_H
#define HORIZON_WINE_PROCESS_H

/* Translate guest handle values before Wine indexes the parent's table.
 * Pseudo handles, global handles and the launcher's reserved slots are
 * never inherited by this backend. */
static unsigned int horizon_inherit_slot( unsigned int handle )
{
    if (handle <= HORIZON_HANDLE_BASE || handle_is_global( handle - HORIZON_HANDLE_BASE )) return 0;
    return handle - HORIZON_HANDLE_BASE;
}

/* NULL list means all inheritable handles. An empty explicit list means
 * standard handles only. Publish the child only after every slot is ready. */
static struct process *horizon_child_table_locked( struct process *parent, unsigned int id,
                                                  const unsigned int *list, unsigned int count,
                                                  const unsigned int *stdio_handles )
{
    unsigned int empty = 0, stdio[3] = {0}, *slots = NULL;
    struct process *child;
    struct handle_table *table;
    int i;

    if (!parent || !parent->handles || !id || horizon_find_process_locked( id ) ||
        (!list && count) || count > MAX_HANDLE_ENTRIES) return NULL;
    if (!(child = calloc( 1, sizeof(*child) ))) return NULL;
    child->id = id;
    child->parent_id = parent->id;
    child->session_id = parent->session_id;
    child->machine = parent->machine;
    child->affinity = parent->affinity;
    child->priority = parent->priority;
    child->base_priority = parent->base_priority;
    child->start_time = horizon_server_now();
    child->exit_code = HORIZON_STATUS_PENDING;
    if (list)
    {
        slots = &empty;
        if (count && !(slots = malloc( sizeof(*slots) * count ))) goto failed;
        for (unsigned int j = 0; j < count; ++j) slots[j] = horizon_inherit_slot( list[j] );
        if (stdio_handles)
            for (i = 0; i < 3; ++i) stdio[i] = horizon_inherit_slot( stdio_handles[i] );
    }
    child->handles = table = copy_handle_table( child, parent, slots, count, stdio );
    if (slots && slots != &empty) free( slots );
    if (!table) goto failed;

    /* Wine copied references and flags. The native enumeration nodes must
     * be distinct even when the underlying object and slot are shared. */
    for (i = 0; i <= table->last; ++i)
    {
        struct handle_entry *slot = &table->entries[i];
        struct horizon_server_handle_entry *src, *node;
        if (!slot->ptr) { slot->node = NULL; continue; }
        src = slot->node;
        if (!(node = calloc( 1, sizeof(*node) ))) goto rollback;
        node->object = src->object;
        node->access = src->access;
        node->handle = src->handle;
        slot->node = node;
    }
    for (i = 0; i <= table->last; ++i)
    {
        struct horizon_server_handle_entry *node = table->entries[i].node;
        if (!node) continue;
        if ((node->next = horizon_server_handles)) node->next->pprev = &node->next;
        node->pprev = &horizon_server_handles;
        horizon_server_handles = node;
#if defined(__SWITCH2__) && !defined(HORIZON_STANDALONE_SYNTAX)
        horizon_count_handle_locked( node->object, 1 );
#endif
    }
    child->next = horizon_root_process.next;
    horizon_root_process.next = child;
    return child;

rollback:
    while (i > 0) free( table->entries[--i].node );
    close_process_handles( child );
failed:
    free( child );
    return NULL;
}

/* The process has no live connections. Use the regular Horizon close path
 * for each slot, including protected handles, before releasing Wine's table. */
static void horizon_drop_child_locked( struct process *child, int exit_code )
{
    struct horizon_server_connection *previous = horizon_server_current;
    struct horizon_server_connection closing = { .owner = child };
    struct process **link = &horizon_root_process.next;
    while (*link && *link != child) link = &(*link)->next;
    if (!*link) return;
    child->exiting = 1;
    child->exit_code = exit_code;
    child->end_time = horizon_server_now();
    horizon_server_current = &closing;
    while (child->handles->last >= 0)
    {
        unsigned int handle = HORIZON_HANDLE_BASE + index_to_handle( child->handles->last );
        horizon_handle_flags_locked( handle, HANDLE_FLAG_PROTECT_FROM_CLOSE, 0 );
        horizon_server_close_object_handle_locked( handle );
    }
    horizon_drop_process_asyncs_locked( child->id );
#if defined(HORIZON_PROCESS_REQUESTS) && defined(HORIZON_X86_SPACE_H)
    horizon_x86_release( &child->x86 );
#endif
    horizon_server_current = previous;
    *link = child->next;
    child->next = NULL;
    close_process_handles( child );
    if (child->identity)
    {
        /* Wine's process_killed signals after the process handles close.
         * Waiters retain the same object until the last reference drops. */
        child->identity->signaled = 1;
        horizon_sync_notify_object_locked( child->identity, 1 );
        release_object( child->identity );
    }
    else free( child );
}

#if defined(HORIZON_PROCESS_REQUESTS) && defined(HORIZON_X86_SPACE_H)
/* Prepare a private bootstrap image outside the object lock, then exercise
 * ownership and teardown in an unpublished process. No entry point runs. */
unsigned int horizon_x86_process_probe( const char *path )
{
    const unsigned int pid = 0xffffffecu, tid = 0xffffffe8u;
    struct horizon_x86_space staged = {0};
    struct pe_image_info info = {0};
    struct process *child;
    unsigned int empty = 0, status;
    int fd = open( path, O_RDONLY );
    if (fd < 0) return horizon_server_errno_status( errno );
    status = horizon_x86_stage_image( fd, pid, tid, &staged, &info );
    close( fd );
    if (status) return status;

    pthread_mutex_lock( &horizon_server_objects_mutex );
    child = horizon_child_table_locked( &horizon_root_process, pid, &empty, 0, NULL );
    if (!child) status = HORIZON_STATUS_NO_MEMORY;
    else
    {
        child->machine = info.machine;
        child->image_info = info;
        child->x86 = staged;
        memset( &staged, 0, sizeof(staged) );
        child->peb = child->x86.peb;
        const TEB32 *teb = horizon_x86_translate( &child->x86, child->x86.teb, sizeof(*teb), HX_READ );
        const PEB32 *peb = horizon_x86_translate( &child->x86, child->peb, sizeof(*peb), HX_READ );
        if (!teb || !peb || teb->Peb != child->peb || teb->ClientId.UniqueProcess != child->id ||
            peb->ImageBaseAddress != info.base ||
            !horizon_x86_translate( &child->x86, child->x86.entry, 1, HX_EXEC ))
            status = STATUS_INVALID_IMAGE_FORMAT;
        horizon_drop_child_locked( child, 0 );
    }
    pthread_mutex_unlock( &horizon_server_objects_mutex );
    horizon_x86_release( &staged );
    return status;
}
#endif

/* Exercise the server before passing control to a Steam client. No guest
 * connection can see these temporary tables or ids. The check never creates
 * a process handle, runs a guest program or changes the root handle table. */
int horizon_process_table_probe(void)
{
    struct horizon_server_connection *previous = horizon_server_current;
    struct horizon_server_connection local = {0};
    struct process *parent = NULL, *child = NULL;
    struct horizon_server_handle_entry *shared, *private, *inherited, *observer, *alias;
    unsigned int empty = 0;
    int passed = 0;

    pthread_mutex_lock( &horizon_server_objects_mutex );
    parent = horizon_child_table_locked( &horizon_root_process, 0xfffffff0u, &empty, 0, NULL );
    if (!parent) goto done;
    local.owner = parent;
    horizon_server_current = &local;
    shared = horizon_server_create_handle_locked( HORIZON_SERVER_OBJECT_EVENT );
    private = horizon_server_create_handle_locked( HORIZON_SERVER_OBJECT_EVENT );
    if (!shared || !private) goto done;
    horizon_inherit_handle_locked( shared->handle, OBJ_INHERIT );
    child = horizon_child_table_locked( parent, 0xfffffff4u, NULL, 0, NULL );
    if (!child) goto done;
    if (!(observer = horizon_open_process_locked( child ))) goto done;
    local.owner = child;
    inherited = horizon_server_find_handle_locked( shared->handle );
    if (!inherited || inherited == shared || inherited->object != shared->object ||
        horizon_server_find_handle_locked( private->handle )) goto done;
    if (!(alias = horizon_open_current_process_locked()) ||
        alias->object != observer->object || observer->object->signaled) goto done;
    if (horizon_server_close_object_handle_locked( shared->handle )) goto done;
    local.owner = parent;
    horizon_drop_child_locked( child, 42 );
    child = NULL;
    passed = horizon_server_find_handle_locked( shared->handle ) == shared &&
             horizon_handle_count( shared->object ) == 1 && observer->object->signaled &&
             observer->object->process->exit_code == 42 && !observer->object->process->handles;
done:
    horizon_server_current = previous;
    horizon_drop_child_locked( child, 0 );
    horizon_drop_child_locked( parent, 0 );
    pthread_mutex_unlock( &horizon_server_objects_mutex );
    return passed;
}
#endif
