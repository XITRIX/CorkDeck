"""Use the production Wine handle table even in tests with a small payload."""
from pathlib import Path
import runpy

root = Path(__file__).resolve().parents[2]
generate = runpy.run_path(str(root / 'horizon-wine/tools/wine_server_core.py'))['generate']
header = (root / 'dlls/ntdll/unix/horizon_wine_handles.h').read_text()
object_header = r'''
struct process;
struct object;
struct type_descr { unsigned index; };
struct object_ops {
    int (*close_handle)(struct object *, struct process *, unsigned);
    struct type_descr *type;
};
struct object { const struct object_ops *ops; };
#ifdef __SWITCH2__
static unsigned int horizon_query_type_index(int kind);
static struct type_descr fixture_types[64];
static struct object_ops fixture_ops[64];
#else
static const struct object_ops fixture_ops = {0};
#endif
'''


def table(destroy):
    return r'''
#ifndef STATUS_SUCCESS
#define STATUS_SUCCESS 0
#define STATUS_INVALID_HANDLE HORIZON_STATUS_INVALID_HANDLE
#define STATUS_HANDLE_NOT_CLOSABLE 0xc0000235u
#define HANDLE_FLAG_PROTECT_FROM_CLOSE 2
#define HANDLE_FLAG_INHERIT 1
#ifndef OBJ_INHERIT
#define OBJ_INHERIT 2
#endif
#endif
static struct object *grab_object_for_handle(void *ptr)
{
    struct horizon_server_object *object = ptr;
#ifdef __SWITCH2__
    assert((unsigned)object->type < 64);
    fixture_types[object->type].index = horizon_query_type_index(object->type);
    fixture_ops[object->type].type = &fixture_types[object->type];
    object->wine.ops = &fixture_ops[object->type];
#else
    object->wine.ops = &fixture_ops;
#endif
    object->linked_handles++;
    object->refs++;
    return &object->wine;
}
static void release_object_from_handle(struct object *ptr)
{
    struct horizon_server_object *object = (void *)ptr;
    assert(object->linked_handles && object->refs);
    object->linked_handles--;
    if (!--object->refs) { ''' + destroy + ''' }
}
''' + header.replace('#include "wine_server_table.inc"', generate(table=True))
