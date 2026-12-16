/*
 * Wine handle table for the in-process server.
 * SPDX-License-Identifier: LGPL-2.1-or-later
 *
 * Horizon has one guest process. Keep its reserved low handles outside
 * Wine's table. Permissions live in the stable per-handle metadata node.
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
    int count, last, free;
    struct handle_entry *entries;
};
struct process { struct handle_table *handles; unsigned int id; };
static struct handle_table *global_table;

/* The caller translates an allocation failure to a protocol error. */
#define set_error(status) ((void)0)
#define obj_handle_t unsigned int
#ifndef min
#define min(a,b) ((a) < (b) ? (a) : (b))
#define HORIZON_DEFINED_MIN
#endif
/* The request adapter checks pseudo-handles before translating the base. */
#define get_magic_handle(handle) 0
#include "wine_server_table.inc"
#undef get_magic_handle
#ifdef HORIZON_DEFINED_MIN
#undef min
#undef HORIZON_DEFINED_MIN
#endif
#undef obj_handle_t
#undef set_error

static struct handle_table horizon_handles = { .count = MIN_HANDLE_ENTRIES, .last = -1 };
static struct process horizon_process = { .handles = &horizon_handles };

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
