/* Host environment for Wine's atom server. LGPL-2.1-or-later. */
#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "ntstatus.h"
#define WIN32_NO_STATUS
#include "wine/server_protocol.h"
#include "winternl.h"
#include "horizon_atoms.h"

struct unicode_str { const WCHAR *str; data_size_t len; };
struct object { const struct object_ops *ops; };
struct object_ops
{
    size_t size;
    const void *type;
    void (*dump)( struct object *, int );
    void (*destroy)( struct object * );
};
static const char no_type;
struct atom_table;
atom_t add_atom( struct atom_table *, struct unicode_str );

/* Both tables are process-lifetime roots. The enclosing server serializes
 * requests, including callers which already hold the lock for a class. */
static struct
{
    unsigned int error;
    struct unicode_str input;
    void *output;
    data_size_t capacity, used;
} call;

static void set_error( unsigned int status ) { call.error = status; }
static void *mem_alloc( size_t size )
{
    void *ptr = malloc( size );
    if (!ptr) set_error( STATUS_NO_MEMORY );
    return ptr;
}
static void *alloc_object( const struct object_ops *ops )
{
    struct object *obj = mem_alloc( ops->size );
    if (obj) obj->ops = ops;
    return obj;
}
static void set_reply_data( const void *ptr, data_size_t size )
{
    assert( size <= call.capacity );
    if (size) memcpy( call.output, ptr, size );
    call.used = size;
}
static void dump_strW( const WCHAR *s, data_size_t len, FILE *file, const char *quotes )
{
    for (unsigned int i = 0; i < len / sizeof(*s); i++) fprintf( file, "\\u%04x", s[i] );
}

#define make_object_permanent(obj) ((void)(obj))
#define grab_object(obj) ((void)(obj))
#define get_req_unicode_str() call.input
#define get_reply_max_size() call.capacity
#define to_lower horizon_atom_lower
#define DECL_HANDLER(n) static void handle_##n( const struct n##_request *req, struct n##_reply *reply )
#include "wine_server_atom.inc"

/* Publish only a complete table. A failed initialization can be retried. */
static int ensure_table( int user )
{
    struct atom_table **table = user ? &user_table : &global_table;
    struct object *obj;
    if (*table) return 1;
    if (!(obj = create_atom_table())) return 0;
    if (user) set_user_atom_table( obj );
    else set_global_atom_table( obj );
    if (!call.error) return 1;
    obj->ops->destroy( obj );
    free( obj );
    *table = NULL;
    return 0;
}

unsigned int horizon_user_atom( const void *name, data_size_t len, int add, atom_t *atom )
{
    struct unicode_str str = {name, len};
    *atom = 0;
    if (len & 1) return STATUS_INVALID_PARAMETER;
    call.error = 0;
    if (ensure_table( 1 ))
        *atom = add ? add_atom( user_table, str ) : find_atom( user_table, str );
    return call.error;
}

unsigned int horizon_grab_user_atom( atom_t value, atom_t *atom )
{
    *atom = 0;
    call.error = 0;
    if (ensure_table( 1 )) *atom = grab_atom( user_table, value );
    return call.error;
}

void horizon_release_user_atom( atom_t atom )
{
    if (user_table) release_atom( user_table, atom );
}

void horizon_atom_request( const union generic_request *request, const void *data, data_size_t len,
                           union generic_reply *reply, WCHAR *name )
{
    int req = request->request_header.req;
    memset( &call, 0, sizeof(call) );
    call.input = (struct unicode_str){data, len};
    call.output = name;
    call.capacity = min( request->request_header.reply_size, MAX_ATOM_LEN * sizeof(WCHAR) );
    if (len & 1) set_error( STATUS_INVALID_PARAMETER );
    else if (ensure_table( req == REQ_add_user_atom || req == REQ_get_user_atom_name ))
    {
#define DISPATCH(n) case REQ_##n: handle_##n( &request->n##_request, &reply->n##_reply ); break
        switch (req)
        {
        DISPATCH(add_atom);
        DISPATCH(find_atom);
        DISPATCH(delete_atom);
        DISPATCH(get_atom_information);
        DISPATCH(add_user_atom);
        DISPATCH(get_user_atom_name);
        default: set_error( STATUS_INVALID_PARAMETER );
        }
#undef DISPATCH
    }
    reply->reply_header.error = call.error;
    reply->reply_header.reply_size = call.used;
    call.input.str = NULL;
    call.output = NULL;
}
