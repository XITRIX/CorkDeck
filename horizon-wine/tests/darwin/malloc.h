/* Host equivalent of the Switch aligned allocation used by steam_engine.c. */
#pragma once
#include <stdlib.h>
#include <malloc/malloc.h>
static inline void *memalign(size_t alignment, size_t size)
{
    void *result;
    return posix_memalign(&result, alignment, size) ? NULL : result;
}

/* The launcher's card probe reports the heap in use in MiB. */
struct mallinfo { size_t uordblks; };
static inline struct mallinfo mallinfo(void)
{
    malloc_statistics_t stats = {0};
    malloc_zone_statistics(NULL, &stats);
    return (struct mallinfo){stats.size_in_use};
}
