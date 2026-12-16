/* Included by virtual.c with virtual_mutex held. Each small VirtualAlloc
 * needs a 64 KiB-aligned address. Share a host image, never a Windows view.
 * Inactive slots occupy their granule in the free-range tree, with no access. */
enum { KH_STRIDE = 0x10000, KH_PAGE = 0x1000, KH_INITIAL = 16, KH_SLOTS = 64, KH_MEDIUM_AT = 128, KH_GROW_AT = 1024, KH_MAX_VIEW = 8 * KH_STRIDE, KH_EMU_STACK = 16 * KH_STRIDE };
struct kh_slab
{
    char *base;
    struct file_view *slot[KH_SLOTS];
    unsigned long long live;
    unsigned capacity, stride;
    ULONG_PTR guest_end; /* Exclusive WoW64 limit, zero for native slabs. */
    unsigned short pages[KH_SLOTS];
    unsigned char fragments[KH_SLOTS];
};
static struct kh_slab kh_slabs[512];
/* Idle slots have zero page protections. Use SEC_COMMIT as the non-valloc
 * marker because SEC_RESERVE requires a server section for VirtualQuery. */
static unsigned kh_active, kh_views, kh_peak, kh_medium, kh_high_created;

/* The mapping lock can be taken independently of virtual_mutex. Publish
 * only the threshold crossing, without acquiring the locks in reverse. */
static unsigned kh_many;
enum { KH_MANY_VIEWS = 2048 };

BOOL horizon_many_small_views(void)
{
    return __atomic_load_n( &kh_many, __ATOMIC_RELAXED );
}

static void kh_discard( struct kh_slab *s )
{
    unsigned i;
    for (i = 0; i < s->capacity && s->slot[i]; ++i)
    {
        unregister_view( s->slot[i] );
        free_view( s->slot[i] );
    }
    unmap_area( s->base, s->stride * s->capacity );
    memset( s, 0, sizeof(*s) );
}

/* Keep the initial layout stable. For sustained allocation bursts, put
 * more granules in each new image. A fragmented range or backing pool can
 * still use the original 1 MiB image. Never resize a live image. */
static BOOL kh_new_slab( struct kh_slab *s, unsigned capacity, unsigned stride, ULONG_PTR guest_end )
{
    unsigned i;
    size_t span = stride * capacity;
    if (guest_end)
    {
        /* Use Wine's reserved-area search within the same bounds as map_view.
         * Never fall through to a native address for a 32-bit pointer. */
        if (guest_end <= (ULONG_PTR)address_space_start || span > guest_end - (ULONG_PTR)address_space_start)
            return FALSE;
        s->base = map_reserved_area( address_space_start, (void *)guest_end, span, 0, PROT_NONE, KH_STRIDE - 1 );
        if (!s->base) return FALSE;
        s->guest_end = guest_end;
    }
    else
    {
        /* ARM64EC emulator stacks have a hard 4 GiB lower bound. */
        s->base = stride == KH_EMU_STACK ? NULL : map_reserved_area( (void *)0x80000000ULL, (void *)0x100000000ULL,
                                     span, 0, PROT_NONE, KH_STRIDE - 1 );
    }
    /* Only unconstrained allocations reach this pool. A fragmented low
     * arena must not force every subsequent view into its own image.
     * Use Wine's collision-checked search above 4 GiB, still reserving
     * the entire span before attaching one shared backing. */
    BOOL high = !s->base;
    if (high)
    {
        ULONG_PTR limit = (ULONG_PTR)min( user_space_limit, host_addr_space_limit );
        if (limit < 0x100000000ULL + span) return FALSE;
        s->base = map_free_area( (void *)0x100000000ULL, (void *)limit, span, 0,
                                 PROT_NONE, KH_STRIDE - 1 );
        if (!s->base) return FALSE;
    }
    s->capacity = capacity;
    s->stride = stride;
    if (!horizon_back_small_views( s->base, span )) { kh_discard( s ); return FALSE; }
    for (i = 0; i < capacity; ++i)
        if (create_view( &s->slot[i], s->base + i * stride, stride, VPROT_SYSTEM | SEC_COMMIT ))
        {
            kh_discard( s );
            return FALSE;
        }
    if (high && (++kh_high_created == 1 || !(kh_high_created % 16)) && wine_nx_runtime_trace)
    {
        char msg[128];
        snprintf( msg, sizeof(msg), "[HMAP] high slabs created=%u span=%lu stride=%u views=%u",
                  kh_high_created, (unsigned long)span, stride, kh_views );
        wine_nx_runtime_trace( msg );
    }
    ++kh_active;
    return TRUE;
}

static BOOL kh_alloc_bounded_view( struct file_view **out, size_t size, unsigned vprot, ULONG_PTR guest_end )
{
    struct kh_slab *s = NULL, *empty = NULL;
    unsigned i, n, stride;
    BOOL reserve = guest_end && !(vprot & VPROT_COMMITTED);
    if (!size || size % KH_PAGE || size > KH_EMU_STACK ||
        (!guest_end && size > KH_MAX_VIEW && size != KH_EMU_STACK)) return FALSE;
    stride = (size + KH_STRIDE - 1) & ~(KH_STRIDE - 1);
    /* Native startup uses independent medium views until the first burst. */
    if (!guest_end && stride > KH_STRIDE && stride != KH_EMU_STACK && kh_views < KH_MEDIUM_AT) return FALSE;
    for (n = 0; n < ARRAY_SIZE(kh_slabs); ++n)
    {
        struct kh_slab *candidate = kh_slabs + n;
        if (!candidate->base) { if (!empty) empty = candidate; continue; }
        if (candidate->stride != stride || candidate->guest_end != guest_end) continue;
        if (candidate->live == (~0ULL >> (64 - candidate->capacity))) continue;
        /* Reservation-only requests must start inaccessible and zero-filled.
         * The backing is zeroed on creation. A recycled slot can still contain
         * data, so only reuse it on a commit, which clears it below. */
        for (i = 0; i < candidate->capacity; ++i)
            if (!(candidate->live & (1ULL << i)) && (!reserve || !candidate->pages[i])) break;
        if (i < candidate->capacity) { s = candidate; break; }
    }
    if (!s)
    {
        if (!(s = empty) || !horizon_small_view_pressure()) return FALSE;
        i = 0;
        if (guest_end)
        {
            /* Bound address-space overhead and leave room for fixed images.
             * If no whole slab fits, let Wine place the individual view. */
            unsigned capacity = min( KH_INITIAL, 0x200000u / stride );
            if (!kh_new_slab( s, capacity, stride, guest_end )) return FALSE;
        }
        else if (stride == KH_EMU_STACK)
        {
            if (!kh_new_slab( s, 4, stride, 0 )) return FALSE;
        }
        else if (stride > KH_STRIDE)
        {
            /* Under sustained pressure, share one image across twice as
             * many views. Keep the smaller slab for fragmented heaps. */
            if ((kh_views < 4096 || !kh_new_slab( s, 0x400000 / stride, stride, 0 )) &&
                !kh_new_slab( s, 0x200000 / stride, stride, 0 )) return FALSE;
        }
        else if ((kh_views < KH_GROW_AT || !kh_new_slab( s, KH_SLOTS, stride, 0 )) &&
                 !kh_new_slab( s, KH_INITIAL, stride, 0 )) return FALSE;
    }
    struct file_view *v = s->slot[i];
    if (!reserve && mprotect( v->base, size, PROT_READ | PROT_WRITE ))
    {
        if (!s->live) { kh_discard( s ); --kh_active; }
        return FALSE;
    }
    if (!reserve) memset( v->base, 0, size );
    /* Both sizes occupy the same allocation granules in free_ranges. */
    v->size = size;
    v->protect = vprot;
    set_page_vprot( v->base, size, vprot );
    s->pages[i] = size / KH_PAGE;
    if (stride > KH_STRIDE) ++kh_medium;
    s->fragments[i] = 1;
    s->live |= 1ULL << i;
    if (++kh_views == KH_MANY_VIEWS) __atomic_store_n( &kh_many, 1, __ATOMIC_RELAXED );
    if (kh_views > kh_peak)
    {
        char msg[100];
        kh_peak = kh_views;
        if ((kh_peak == 1 || !(kh_peak % 64)) && wine_nx_runtime_trace)
        {
            snprintf( msg, sizeof(msg), "[HMAP] pooled views=%u images=%u medium=%u", kh_views, kh_active, kh_medium );
            wine_nx_runtime_trace( msg );
        }
    }
    *out = v;
    return TRUE;
}

static BOOL kh_alloc_view( struct file_view **out, size_t size, unsigned vprot )
{
    return kh_alloc_bounded_view( out, size, vprot, 0 );
}

/* Keep the slot occupied until the final fragment is gone. Wine may
 * release either edge or punch a hole. Never unmap the shared host image
 * for a partial release, and reserve split metadata before changing access. */
static BOOL kh_release_view( struct file_view *v, char *base, size_t size, unsigned int *status )
{
    unsigned i;
    if (!kh_views) return FALSE;
    for (i = 0; i < ARRAY_SIZE(kh_slabs); ++i)
    {
        struct kh_slab *s = kh_slabs + i;
        ULONG_PTR delta = (ULONG_PTR)v->base - (ULONG_PTR)s->base;
        unsigned n;
        struct file_view *guard = NULL;
        struct file_view *spare = NULL;
        char *slot;
        if (!s->base || delta >= s->stride * s->capacity) continue;
        n = delta / s->stride;
        if (!(s->live & (1ULL << n))) continue;
        slot = s->base + n * s->stride;
        /* Unlike a single granule, a partial release can expose whole
         * granules to the free-range tree. Hold them as inaccessible system
         * views until all fragments have been returned. */
        if (s->stride > KH_STRIDE && size != v->size && !(guard = alloc_view()))
        {
            *status = STATUS_NO_MEMORY;
            return TRUE;
        }
        if (base != v->base && base + size != (char *)v->base + v->size && !(spare = alloc_view()))
        {
            if (guard) free_view( guard );
            *status = STATUS_NO_MEMORY;
            return TRUE;
        }
        if (mprotect( base, size, PROT_NONE ))
        {
            if (guard) free_view( guard );
            if (spare) free_view( spare );
            *status = STATUS_UNABLE_TO_FREE_VM;
            return TRUE;
        }
        set_page_vprot( base, size, 0 );
        if (size != v->size)
        {
            *status = remove_pages_from_view( v, base, size, spare );
            if (guard)
            {
                guard->base = base;
                guard->size = size;
                guard->protect = VPROT_SYSTEM | SEC_COMMIT;
                register_view( guard );
            }
            if (spare) ++s->fragments[n];
            return TRUE;
        }
        if (s->stride > KH_STRIDE)
        {
            char *cursor = slot, *end = slot + s->pages[n] * KH_PAGE;
            v->protect = VPROT_SYSTEM | SEC_COMMIT;
            if (--s->fragments[n])
            {
                *status = STATUS_SUCCESS;
                return TRUE;
            }
            /* Every piece is now a guard. Retain one descriptor for reuse. */
            if (v->size != (size_t)(end - slot))
            {
                while (cursor < end)
                {
                    struct file_view *piece = find_view( cursor, 0 );
                    assert( piece && piece->base == cursor && piece->protect == (VPROT_SYSTEM | SEC_COMMIT) );
                    cursor += piece->size;
                    unregister_view( piece );
                    if (piece != v) free_view( piece );
                }
                v->base = slot;
                v->size = s->stride;
                register_view( v );
            }
            --kh_medium;
        }
        else if (--s->fragments[n])
        {
            unregister_view( v );
            free_view( v );
            s->slot[n] = NULL;
            *status = STATUS_SUCCESS;
            return TRUE;
        }
        /* The last piece may start inside the granule. Reindex it before
         * returning the whole slot to the pool. */
        if (v->base != slot)
        {
            unregister_view( v );
            v->base = slot;
            v->size = s->stride;
            register_view( v );
        }
        s->slot[n] = v;
        v->size = s->stride;
        v->protect = VPROT_SYSTEM | SEC_COMMIT;
        if (kh_views-- == KH_MANY_VIEWS) __atomic_store_n( &kh_many, 0, __ATOMIC_RELAXED );
        s->live &= ~(1ULL << n);
        if (!s->live) { kh_discard( s ); --kh_active; }
        *status = STATUS_SUCCESS;
        return TRUE;
    }
    return FALSE;
}
