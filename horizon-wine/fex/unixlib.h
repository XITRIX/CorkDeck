#ifndef WINE_NX_FEX_UNIXLIB_H
#define WINE_NX_FEX_UNIXLIB_H

#include <stdint.h>

#define WINE_NX_FEX_ABI_VERSION 3
#define WINE_NX_FEX_QUERY 7
#define WINE_NX_FEX_ALLOC 8
#define WINE_NX_FEX_FREE 9
#define WINE_NX_FEX_FLUSH 10
#define WINE_NX_FEX_ATTACH_THREAD 11
#define WINE_NX_FEX_HEAP_ALLOC 12
#define WINE_NX_FEX_HEAP_REALLOC 13
#define WINE_NX_FEX_HEAP_FREE 14
#define WINE_NX_FEX_PROTECT_CODE 15

struct wine_nx_fex_query { uint32_t version, size; };
/* For FLUSH, rw is unused as an address. Staged WoW64 modules can
 * supply the zero-extended managed ESP there. Older senders pass zero. */
struct wine_nx_fex_memory { uint64_t size, rx, rw; };
struct wine_nx_fex_heap { uint64_t size, pointer, zero; };
struct wine_nx_fex_protection { uint64_t address, enable; };

struct wine_nx_fex_boot_query { struct wine_nx_fex_query query; uint32_t step; };

/* Release the server's suspend pointer before freeing the FEX CPU state.
 * Keep the size distinct from other queries for older ABI 4 runtimes. */
struct wine_nx_fex_retire_query {
    struct wine_nx_fex_query query;
    uint64_t area;
    uint32_t wow64, reserved;
};

struct wine_nx_fex_exception_query {
    struct wine_nx_fex_query query;
    uint32_t code, eip, esp, first_chance;
    uint64_t address;
};
#endif
