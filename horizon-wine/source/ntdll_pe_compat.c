#include <ctype.h>
#include <setjmp.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

#include "ntstatus.h"
#define WIN32_NO_STATUS
#include "windef.h"
#include "winbase.h"
#include "winnt.h"
#include "winternl.h"
#include "wine/exception.h"

struct heap_block
{
    SIZE_T size;
};

HANDLE WINAPI RtlCreateHeap( ULONG flags, void *addr, SIZE_T total_size, SIZE_T commit_size,
                             void *lock, PRTL_HEAP_PARAMETERS params )
{
    (void)flags;
    (void)addr;
    (void)total_size;
    (void)commit_size;
    (void)lock;
    (void)params;
    return (HANDLE)(uintptr_t)0x1000;
}

void *WINAPI RtlAllocateHeap( HANDLE heap, ULONG flags, SIZE_T size )
{
    struct heap_block *block;

    (void)heap;
    block = (flags & HEAP_ZERO_MEMORY) ? calloc( 1, sizeof(*block) + size )
                                       : malloc( sizeof(*block) + size );
    if (!block) return NULL;
    block->size = size;
    return block + 1;
}

BOOLEAN WINAPI RtlFreeHeap( HANDLE heap, ULONG flags, void *ptr )
{
    (void)heap;
    (void)flags;
    if (ptr) free( ((struct heap_block *)ptr) - 1 );
    return TRUE;
}

void *WINAPI RtlReAllocateHeap( HANDLE heap, ULONG flags, void *ptr, SIZE_T size )
{
    struct heap_block *old_block, *new_block;
    SIZE_T old_size = 0;

    (void)heap;
    if (!ptr) return RtlAllocateHeap( heap, flags, size );
    old_block = ((struct heap_block *)ptr) - 1;
    old_size = old_block->size;
    new_block = realloc( old_block, sizeof(*new_block) + size );
    if (!new_block) return NULL;
    if ((flags & HEAP_ZERO_MEMORY) && size > old_size)
        memset( (char *)(new_block + 1) + old_size, 0, size - old_size );
    new_block->size = size;
    return new_block + 1;
}

SIZE_T WINAPI RtlSizeHeap( HANDLE heap, ULONG flags, const void *ptr )
{
    (void)heap;
    (void)flags;
    if (!ptr) return ~(SIZE_T)0;
    return (((const struct heap_block *)ptr) - 1)->size;
}

NTSTATUS WINAPI RtlActivateActivationContext( DWORD flags, struct _ACTIVATION_CONTEXT *ctx,
                                              ULONG_PTR *cookie )
{
    (void)flags;
    (void)ctx;
    if (cookie) *cookie = 0;
    return STATUS_SUCCESS;
}

void WINAPI RtlDeactivateActivationContext( DWORD flags, ULONG_PTR cookie )
{
    (void)flags;
    (void)cookie;
}

NTSTATUS WINAPI RtlCreateActivationContext( struct _ACTIVATION_CONTEXT **ctx, const void *ptr )
{
    (void)ctx;
    (void)ptr;
    return STATUS_SXS_KEY_NOT_FOUND;
}

void WINAPI RtlReleaseActivationContext( struct _ACTIVATION_CONTEXT *ctx )
{
    (void)ctx;
}

NTSTATUS WINAPI RtlFindActivationContextSectionString( ULONG flags, const GUID *guid,
                                                       ULONG section, const UNICODE_STRING *name,
                                                       void *data )
{
    (void)flags;
    (void)guid;
    (void)section;
    (void)name;
    (void)data;
    return STATUS_SXS_KEY_NOT_FOUND;
}

NTSTATUS WINAPI RtlQueryInformationActivationContext( ULONG flags, struct _ACTIVATION_CONTEXT *ctx,
                                                      void *subinst, ULONG class, void *buffer,
                                                      SIZE_T size, SIZE_T *needed )
{
    (void)flags;
    (void)ctx;
    (void)subinst;
    (void)class;
    (void)buffer;
    if (needed) *needed = size;
    return STATUS_SXS_KEY_NOT_FOUND;
}

NTSTATUS WINAPI LdrFindResource_U( HMODULE module, const LDR_RESOURCE_INFO *info,
                                   ULONG level, const IMAGE_RESOURCE_DATA_ENTRY **entry )
{
    (void)module;
    (void)info;
    (void)level;
    (void)entry;
    return STATUS_RESOURCE_DATA_NOT_FOUND;
}

NTSTATUS WINAPI RtlWow64EnableFsRedirectionEx( ULONG disable, ULONG *old_value )
{
    (void)disable;
    if (old_value) *old_value = 0;
    return STATUS_SUCCESS;
}

void register_module_exception_directory( void *module )
{
    (void)module;
}

void unregister_module_exception_directory( void *module )
{
    (void)module;
}

int __cdecl __wine_setjmpex( __wine_jmp_buf *buf, EXCEPTION_REGISTRATION_RECORD *frame )
{
    (void)buf;
    (void)frame;
    return 0;
}

DWORD __cdecl __wine_exception_handler_page_fault( EXCEPTION_RECORD *record,
                                                   EXCEPTION_REGISTRATION_RECORD *frame,
                                                   CONTEXT *context,
                                                   EXCEPTION_REGISTRATION_RECORD **dispatcher )
{
    (void)record;
    (void)frame;
    (void)context;
    (void)dispatcher;
    return ExceptionContinueSearch;
}

DWORD __cdecl __wine_exception_handler_all( EXCEPTION_RECORD *record,
                                            EXCEPTION_REGISTRATION_RECORD *frame,
                                            CONTEXT *context,
                                            EXCEPTION_REGISTRATION_RECORD **dispatcher )
{
    (void)record;
    (void)frame;
    (void)context;
    (void)dispatcher;
    return ExceptionContinueSearch;
}

void WINAPI LdrInitializeThunk( CONTEXT *context, ULONG_PTR unk2, ULONG_PTR unk3, ULONG_PTR unk4 )
{
    (void)context;
    (void)unk2;
    (void)unk3;
    (void)unk4;
}
