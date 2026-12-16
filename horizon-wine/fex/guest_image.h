#pragma once
#include <stdint.h>
/* One immutable, page-aligned PE32 alias per process. A zero size selects
 * direct addressing. Neither side owns storage or changes PE headers. */
struct nx_guest_image {
    uint32_t guest, host, size;
};
static inline int nx_image_valid(struct nx_guest_image a)
{
    return a.size && !((a.guest | a.host | a.size) & 4095) && a.guest >= 65536 &&
           (uint64_t)a.guest + a.size <= a.host && (uint64_t)a.host + a.size <= 0x100000000ull;
}
static inline uint64_t nx_image_host(struct nx_guest_image a, uint64_t p)
{
    return p - a.guest < a.size ? a.host + (p - a.guest) : p;
}
static inline uint64_t nx_image_guest(struct nx_guest_image a, uint64_t p)
{
    return p - a.host < a.size ? a.guest + (p - a.host) : p;
}
#if defined(FEX_NX_GUEST_IMAGE) && defined(__cplusplus)
/* Set once by the WoW64 module before creating the FEX context. The return
 * policy must agree across the dispatcher, DLLs and all generated methods. */
inline bool nx_managed_x86;
#endif
/* Cached host PCs can outlive shared translations, including managed
 * methods whose call sites are patched after their first invocation. */
static inline int nx_image_use_callret_stack(struct nx_guest_image a)
{
#if defined(FEX_NX_GUEST_IMAGE) && defined(__cplusplus)
    /* WoW64 shares translations between threads. A direct link can skip
     * the local lookup, leaving no local page entry to invalidate a saved
     * host return PC. Use the guest return address for every PE32 image.
     * ARM64EC uses its own dispatcher and does not define this macro. */
    (void)a;
    return 0;
#else
    return !a.size;
#endif
}
#ifdef __cplusplus
extern "C" {
#endif
extern struct nx_guest_image __wine_nx_guest_image_v1;
#ifdef __cplusplus
}
#endif
