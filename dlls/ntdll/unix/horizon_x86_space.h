/*
 * Isolated PE32 bootstrap memory. Each process owns its backing allocations.
 * Never pass a guest address to host code as a pointer. Page rights are
 * guest metadata only. These allocations are never made host executable.
 * SPDX-License-Identifier: LGPL-2.1-or-later
 */
#ifndef HORIZON_X86_SPACE_H
#define HORIZON_X86_SPACE_H

#define HX_READ  1u
#define HX_WRITE 2u
#define HX_EXEC  4u
#define HX_PAGE  4096u

struct horizon_x86_region
{
    unsigned int base, size;
    unsigned char *data, *rights;
};

struct horizon_x86_space
{
    struct horizon_x86_region image, stack, environment;
    unsigned int entry, peb, teb, stack_top;
};

static inline void horizon_x86_release( struct horizon_x86_space *space )
{
    struct horizon_x86_region *regions[] = { &space->image, &space->stack, &space->environment };
    for (unsigned int i = 0; i < 3; ++i)
    {
        free( regions[i]->data );
        free( regions[i]->rights );
    }
    memset( space, 0, sizeof(*space) );
}

static inline unsigned int horizon_x86_region_init( struct horizon_x86_region *r, unsigned int base,
                                                     unsigned int size )
{
    if (r->data || r->rights || !size || base < 0x10000 || ((base | size) & (HX_PAGE - 1)) ||
        (unsigned long long)base + size > 0x100000000ull) return STATUS_INVALID_PARAMETER;
    r->base = base;
    r->size = size;
    if (!(r->rights = calloc( size / HX_PAGE, 1 )) || !(r->data = calloc( size, 1 )))
        return STATUS_NO_MEMORY;
    return STATUS_SUCCESS;
}

/* A request must fit one region and every touched page must permit it.
 * Bound the length before adding, even for an untrusted guest pointer. */
static inline void *horizon_x86_translate( const struct horizon_x86_space *space, unsigned long long addr,
                                          size_t length, unsigned int rights )
{
    const struct horizon_x86_region *regions[] = { &space->image, &space->stack, &space->environment };
    if (!length || !rights || addr > 0xffffffffu) return NULL;
    for (unsigned int i = 0; i < 3; ++i)
    {
        const struct horizon_x86_region *r = regions[i];
        if (addr < r->base || length > r->size || addr - r->base > r->size - length) continue;
        unsigned int offset = addr - r->base;
        for (size_t page = offset / HX_PAGE; page <= (offset + length - 1) / HX_PAGE; ++page)
            if ((r->rights[page] & rights) != rights) return NULL;
        return r->data + offset;
    }
    return NULL;
}

static unsigned int horizon_x86_map_sections( struct horizon_x86_space *space, const struct pe_image_info *info,
                                             int fd, const IMAGE_SECTION_HEADER *sections, unsigned int count )
{
    unsigned int status, last;
    struct horizon_x86_region *image = &space->image;
    /* This backend handles ordinary page-aligned, fixed-base PE32 programs.
     * Reserve the upper window for thread state and reject collisions. */
    if (info->machine != IMAGE_FILE_MACHINE_I386 || (info->image_charact & IMAGE_FILE_DLL) ||
        info->alignment < HX_PAGE || !info->header_size || info->header_size > info->map_size ||
        info->map_size > 64u * 1024 * 1024 || info->base > 0x70000000u - info->map_size ||
        info->entry_point >= info->map_size) return STATUS_INVALID_IMAGE_FORMAT;
    if ((status = horizon_x86_region_init( image, info->base, info->map_size ))) return status;
    if (horizon_image_pread( fd, image->data, info->header_size, 0 ) != info->header_size)
        return STATUS_INVALID_IMAGE_FORMAT;
    last = (info->header_size + HX_PAGE - 1) & ~(HX_PAGE - 1);
    memset( image->rights, HX_READ, last / HX_PAGE );
    for (unsigned int i = 0; i < count; ++i)
    {
        const IMAGE_SECTION_HEADER *sec = sections + i;
        unsigned int pos = sec->VirtualAddress, flags = sec->Characteristics;
        unsigned int size = sec->Misc.VirtualSize ? sec->Misc.VirtualSize : sec->SizeOfRawData;
        unsigned int raw = sec->SizeOfRawData < size ? sec->SizeOfRawData : size;
        unsigned int rights = 0;
        if (!size) continue;
        if (pos < last || (pos & (HX_PAGE - 1)) || pos > image->size || size > image->size - pos)
            return STATUS_INVALID_IMAGE_FORMAT;
        if ((flags & IMAGE_SCN_MEM_SHARED) && (flags & IMAGE_SCN_MEM_WRITE)) return STATUS_NOT_SUPPORTED;
        if (flags & IMAGE_SCN_MEM_READ) rights |= HX_READ;
        if (flags & IMAGE_SCN_MEM_WRITE) rights |= HX_WRITE | HX_READ;
        if (flags & IMAGE_SCN_MEM_EXECUTE) rights |= HX_EXEC;
        if (raw && (!sec->PointerToRawData ||
            horizon_image_pread( fd, image->data + pos, raw, sec->PointerToRawData ) != raw))
            return STATUS_INVALID_IMAGE_FORMAT;
        last = (pos + size + HX_PAGE - 1) & ~(HX_PAGE - 1);
        memset( image->rights + pos / HX_PAGE, rights, (last - pos) / HX_PAGE );
    }
    space->entry = image->base + info->entry_point;
    return horizon_x86_translate( space, space->entry, 1, HX_EXEC ) ? STATUS_SUCCESS : STATUS_INVALID_IMAGE_FORMAT;
}

static unsigned int horizon_x86_init_thread( struct horizon_x86_space *space, const struct pe_image_info *info,
                                            unsigned int pid, unsigned int tid )
{
    unsigned int status, reserve, commit;
    PEB32 *peb;
    TEB32 *teb;
    if (!pid || !tid || info->stack_size > 16u * 1024 * 1024 || info->stack_commit > 16u * 1024 * 1024)
        return STATUS_INVALID_PARAMETER;
    reserve = info->stack_size ? (info->stack_size + HX_PAGE - 1) & ~(HX_PAGE - 1) : 0x100000;
    commit = info->stack_commit ? (info->stack_commit + HX_PAGE - 1) & ~(HX_PAGE - 1) : HX_PAGE;
    if (commit > reserve) return STATUS_INVALID_PARAMETER;
    space->stack_top = 0x78000000;
    space->teb = 0x7ffde000;
    space->peb = space->teb + HX_PAGE;
    if ((status = horizon_x86_region_init( &space->stack, space->stack_top - reserve, reserve ))) return status;
    if ((status = horizon_x86_region_init( &space->environment, space->teb, 2 * HX_PAGE ))) return status;
    memset( space->stack.rights + (reserve - commit) / HX_PAGE, HX_READ | HX_WRITE, commit / HX_PAGE );
    memset( space->environment.rights, HX_READ | HX_WRITE, 2 );
    peb = horizon_x86_translate( space, space->peb, sizeof(*peb), HX_WRITE );
    teb = horizon_x86_translate( space, space->teb, sizeof(*teb), HX_WRITE );
    if (!peb || !teb) return STATUS_INVALID_PARAMETER;
    peb->ImageBaseAddress = space->image.base;
    teb->Peb = space->peb;
    teb->Tib.Self = space->teb;
    teb->Tib.ExceptionList = 0xffffffffu;
    teb->Tib.StackBase = space->stack_top;
    teb->Tib.StackLimit = space->stack_top - commit;
    teb->ClientId.UniqueProcess = pid;
    teb->ClientId.UniqueThread = tid;
    return STATUS_SUCCESS;
}
#endif
