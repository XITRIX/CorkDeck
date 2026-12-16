/* Host bindings for the Wine server image reader. See server/mapping.c.
 * Distributed under the GNU LGPL, version 2.1 or later. */
#ifndef HORIZON_PE_IMAGE_H
#define HORIZON_PE_IMAGE_H

struct mapping
{
    struct pe_image_info image;
    mem_size_t size;
    void *ver_res;
    char *exp_name;
    unsigned int ver_len, exp_len;
    unsigned int shared_status;
    struct horizon_server_object *shared;
};

static inline void horizon_image_cleanup( struct mapping *mapping )
{
    free( mapping->ver_res );
    free( mapping->exp_name );
}

static inline void *horizon_image_dup( const void *data, size_t size )
{
    void *copy = malloc( size );
    if (copy) memcpy( copy, data, size );
    return copy;
}

/* Return short reads at EOF and never expose negative counts to unsigned
 * resource directory arithmetic. A duplicated file may share a cursor. */
static ssize_t horizon_image_pread( int fd, void *data, size_t size, off_t pos )
{
    size_t done = 0;
    while (done < size)
    {
        ssize_t got = pread( fd, (char *)data + done, size - done, pos + done );
        if (got < 0 && errno == EINTR) continue;
        if (got <= 0) break;
        done += got;
    }
    return done;
}

static int build_shared_mapping( struct mapping *, size_t, int, IMAGE_SECTION_HEADER *, unsigned int );

/* Horizon loads only its native machine and the selected guest. Its image
 * addresses belong to the client VM, without wineserver's Unix fd cache. */
#define get_fd_map_address(fd) 0
#define is_machine_supported(m) ((m) == IMAGE_FILE_MACHINE_ARM64 || (m) == horizon_process_machine)
#define is_machine_32bit(m) ((m) == IMAGE_FILE_MACHINE_I386)
#define native_machine IMAGE_FILE_MACHINE_ARM64
#define page_mask ((size_t)0xfff)
#define memdup horizon_image_dup
#define pread horizon_image_pread
#pragma push_macro("RT_VERSION")
#undef RT_VERSION
#define RT_VERSION 16
#include "wine_server_image.inc"
#pragma pop_macro("RT_VERSION")
#undef pread
#undef memdup
#undef page_mask
#undef native_machine
#undef is_machine_32bit
#undef is_machine_supported
#undef get_fd_map_address

static unsigned int horizon_server_read_pe_image_info( int fd, struct mapping *mapping )
{
    struct stat st;
    unsigned int status;

    if (fstat( fd, &st ) == -1) return horizon_server_errno_status( errno );
    status = get_image_params( mapping, st.st_size, fd );
    if (mapping->shared_status) return mapping->shared_status;
    if (status == STATUS_INVALID_FILE_FOR_SECTION && !mapping->image.map_size && st.st_size)
        return STATUS_INVALID_IMAGE_FORMAT; /* rounded SizeOfImage overflow */
    if (!status && st.st_size > 0xffffffffu) mapping->image.file_size = 0xffffffffu;
    return status;
}
#endif
