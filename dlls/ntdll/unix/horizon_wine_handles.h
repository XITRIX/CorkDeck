/*
 * Wine handle table for the in-process server.
 * SPDX-License-Identifier: LGPL-2.1-or-later
 *
 * The server shares objects, not numeric handle slots, across processes.
 * The native launcher reserves low handles in every process.
 */
#define HORIZON_HANDLE_BASE 0x100u
struct handle_entry
{
    struct object *ptr;
    unsigned int access;
    struct horizon_server_handle_entry *node;
};
struct handle_table
{
#ifdef HORIZON_WINE_SERVER_H
    struct object obj;
    struct process *process;
#endif
    int count, last, free;
    struct handle_entry *entries;
};
struct process
{
    struct handle_table *handles;
    unsigned int id, parent_id;
    unsigned long long affinity, peb;
    long long start_time, end_time;
    int exiting, exit_code;
    unsigned int session_id;
    unsigned short machine, priority, base_priority, disable_boost;
#ifdef HORIZON_PROCESS_REQUESTS
    struct pe_image_info image_info;
#ifdef HORIZON_X86_SPACE_H
    struct horizon_x86_space x86;
#endif
#endif
    /* A live process owns one reference. External handles and queued waits
     * may keep the identity (and its exit status) alive after teardown. */
    struct horizon_server_object *identity;
    struct process *next;
};
static struct handle_table *global_table;
#ifdef HORIZON_WINE_SERVER_H
static void handle_table_destroy( struct object *obj );
static struct type_descr horizon_table_type;
static const struct object_ops handle_table_ops = {
    .size = sizeof(struct handle_table), .type = &horizon_table_type, .destroy = handle_table_destroy
};
#endif

/* The caller translates an allocation failure to a protocol error. */
#define set_error(status) ((void)0)
#define obj_handle_t unsigned int
#ifndef min
#define min(a,b) ((a) < (b) ? (a) : (b))
#define HORIZON_DEFINED_MIN
#endif
/* The request adapter checks pseudo-handles before translating the base. */
#define get_magic_handle(handle) 0
#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Wsign-compare"
#include "wine_server_table.inc"
#pragma GCC diagnostic pop
#undef get_magic_handle
#ifdef HORIZON_DEFINED_MIN
#undef min
#undef HORIZON_DEFINED_MIN
#endif
#undef obj_handle_t
#undef set_error

static struct handle_table horizon_handles = {
#ifdef HORIZON_WINE_SERVER_H
    .obj = { .ops = &handle_table_ops },
#endif
    .count = MIN_HANDLE_ENTRIES, .last = -1
};
static struct process horizon_root_process = { .handles = &horizon_handles };

/* Bound by the server, never by a pid supplied in a client request. */
static inline struct process *horizon_request_process(void)
{
#ifdef HORIZON_REQUEST_OWNER
    struct process *owner = HORIZON_REQUEST_OWNER();
    if (owner) return owner;
#endif
    return &horizon_root_process;
}
#define horizon_process (*horizon_request_process())

static inline struct process *horizon_find_process_locked( unsigned int id )
{
    struct process *p;
    for (p = &horizon_root_process; p; p = p->next)
        if (p->id == id) return p;
    return NULL;
}

static inline int horizon_handle_flags_locked( unsigned int handle, unsigned int mask, unsigned int flags )
{
    if (handle <= HORIZON_HANDLE_BASE) return -1;
    return set_handle_flags( &horizon_process, handle - HORIZON_HANDLE_BASE, mask, flags );
}

static inline void horizon_inherit_handle_locked( unsigned int handle, unsigned int attributes )
{
    if (attributes & OBJ_INHERIT)
        horizon_handle_flags_locked( handle, HANDLE_FLAG_INHERIT, HANDLE_FLAG_INHERIT );
}
