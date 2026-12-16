/*
 * The object-manager directories the Horizon server provides.
 *
 * wineserver keeps a whole object namespace. Programs reach two parts of it
 * directly: \?? (also \DosDevices), whose entries GetLogicalDrives and
 * QueryDosDevice list, and BaseNamedObjects, which kernelbase opens before it
 * creates a named object. The server answers for those two.
 */

#ifndef __WINE_HORIZON_OBJECT_DIRS_H
#define __WINE_HORIZON_OBJECT_DIRS_H

#include <string.h>
#include "horizon_runtime_paths.h"

enum horizon_object_dir
{
    HORIZON_OBJECT_DIR_NONE,
    HORIZON_OBJECT_DIR_DOS_DEVICES,   /* \??, \DosDevices, \GLOBAL?? */
    HORIZON_OBJECT_DIR_NAMED_OBJECTS, /* session-local BaseNamedObjects */
    HORIZON_OBJECT_DIR_GLOBAL_NAMED_OBJECTS
};

#define HORIZON_OBJECT_DIR_STATUS_SUCCESS         0x00000000u
#define HORIZON_OBJECT_DIR_STATUS_MORE_ENTRIES    0x00000105u
#define HORIZON_OBJECT_DIR_STATUS_NO_MORE_ENTRIES 0x8000001au

/* Compares UTF-16LE name bytes with an ASCII path, ignoring ASCII case. A '#'
 * in the path stands for one or more decimal digits. */
static inline int horizon_object_dir_path_is( const unsigned char *name, unsigned int len, const char *path )
{
    unsigned int pos = 0;

    if (len % 2) return 0;
    for (; *path; path++)
    {
        unsigned int c, want = (unsigned char)*path;

        if (want == '#')
        {
            unsigned int start = pos;

            while (pos < len && !name[pos + 1] && name[pos] >= '0' && name[pos] <= '9') pos += 2;
            if (pos == start) return 0;
            continue;
        }
        if (pos >= len) return 0;
        c = name[pos] | name[pos + 1] << 8;
        if (c >= 'a' && c <= 'z') c -= 'a' - 'A';
        if (want >= 'a' && want <= 'z') want -= 'a' - 'A';
        if (c != want) return 0;
        pos += 2;
    }
    return pos == len;
}

/* Local is relative to the containing directory. Global always refers to
 * the root BaseNamedObjects directory, as in server/directory.c. */
static inline int horizon_named_subdir( int dir, const unsigned char *name, unsigned int len )
{
    if (dir != HORIZON_OBJECT_DIR_NAMED_OBJECTS && dir != HORIZON_OBJECT_DIR_GLOBAL_NAMED_OBJECTS)
        return HORIZON_OBJECT_DIR_NONE;
    if (horizon_object_dir_path_is( name, len, "Local" )) return dir;
    if (horizon_object_dir_path_is( name, len, "Global" )) return HORIZON_OBJECT_DIR_GLOBAL_NAMED_OBJECTS;
    return HORIZON_OBJECT_DIR_NONE;
}

static inline int horizon_object_dir_base( const unsigned char *name, unsigned int len )
{
    if (horizon_object_dir_path_is( name, len, "\\??" ) ||
        horizon_object_dir_path_is( name, len, "\\DosDevices" ) ||
        horizon_object_dir_path_is( name, len, "\\GLOBAL??" ))
        return HORIZON_OBJECT_DIR_DOS_DEVICES;
#ifdef __SWITCH2__
    /* The Horizon server creates the process in session 1. */
    if (horizon_object_dir_path_is( name, len, "\\BaseNamedObjects" ) ||
        horizon_object_dir_path_is( name, len, "\\Sessions\\0\\BaseNamedObjects" ))
        return HORIZON_OBJECT_DIR_GLOBAL_NAMED_OBJECTS;
    if (horizon_object_dir_path_is( name, len, "\\Sessions\\1\\BaseNamedObjects" ))
#else
    if (horizon_object_dir_path_is( name, len, "\\BaseNamedObjects" ) ||
        horizon_object_dir_path_is( name, len, "\\Sessions\\#\\BaseNamedObjects" ))
#endif
        return HORIZON_OBJECT_DIR_NAMED_OBJECTS;
    return HORIZON_OBJECT_DIR_NONE;
}

static inline int horizon_object_dir_from_path( const unsigned char *name, unsigned int len )
{
    int dir = horizon_object_dir_base( name, len );
#ifdef __SWITCH2__
    if (!dir && !(len & 1))
    {
        unsigned int pos = len;
        while (pos && (name[pos - 2] != '\\' || name[pos - 1])) pos -= 2;
        if (!pos) return HORIZON_OBJECT_DIR_NONE;
        dir = horizon_object_dir_base( name, pos - 2 );
        if (dir == HORIZON_OBJECT_DIR_DOS_DEVICES && horizon_object_dir_path_is( name + pos, len - pos, "Global" ))
            return dir;
        return horizon_named_subdir( dir, name + pos, len - pos );
    }
#endif
    return dir;
}

struct horizon_object_dir_entry
{
    const char *name;
    const char *type;
    const char *target;
};

static const struct horizon_object_dir_entry horizon_object_dir_dos_devices[] =
{
    /* file.c strips unix_prefixW before passing a native path to devoptab. */
    { "C:", "SymbolicLink", "\\??\\unix" WINE_NX_RUNTIME_DRIVE_C },
    { "D:", "SymbolicLink", "\\??\\unixums0:" },
    { "E:", "SymbolicLink", "\\??\\unixums1:" },
    { "F:", "SymbolicLink", "\\??\\unixums2:" },
    { "G:", "SymbolicLink", "\\??\\unixums3:" },
    { "H:", "SymbolicLink", "\\??\\unixums4:" },
    { "Z:", "SymbolicLink", "\\??\\unixsdmc:" },
#ifdef __SWITCH2__
    /* server/directory.c creates GLOBALROOT with an empty target. */
    { "Global", "SymbolicLink", "\\??" },
    { "GLOBALROOT", "SymbolicLink", "" },
    { "PIPE", "SymbolicLink", "\\Device\\NamedPipe" },
#endif
};

#ifdef __SWITCH2__
static const struct horizon_object_dir_entry horizon_local_links[] =
{
    { "Local", "SymbolicLink", "\\Sessions\\1\\BaseNamedObjects" },
    { "Global", "SymbolicLink", "\\BaseNamedObjects" },
};
static const struct horizon_object_dir_entry horizon_global_links[] =
{
    { "Local", "SymbolicLink", "\\BaseNamedObjects" },
    { "Global", "SymbolicLink", "\\BaseNamedObjects" },
};
#endif

/* Writes get_directory_entries records - struct directory_entry (name_len,
 * type_len), then the UTF-16 name and type, padded to 4 bytes - starting at
 * index, at most max_count of them in at most reply_max bytes, with
 * wineserver's statuses: SUCCESS when some fit, MORE_ENTRIES when the next one
 * does not, NO_MORE_ENTRIES when there is none to send. total_len counts the
 * name and type bytes of every entry looked at, sent or not. */
static inline unsigned int horizon_object_dir_entries( int dir, unsigned int drive_mask,
                                                       unsigned int index, unsigned int max_count,
                                                       unsigned int reply_max, unsigned char *out,
                                                       unsigned int *out_size, unsigned int *count,
                                                       unsigned int *total_len )
{
    const struct horizon_object_dir_entry *entries = NULL;
    unsigned int entry_count = 0, status = HORIZON_OBJECT_DIR_STATUS_NO_MORE_ENTRIES, size = 0, i, k, ordinal = 0;

    if (dir == HORIZON_OBJECT_DIR_DOS_DEVICES)
    {
        entries = horizon_object_dir_dos_devices;
        entry_count = sizeof(horizon_object_dir_dos_devices) / sizeof(horizon_object_dir_dos_devices[0]);
    }
#ifdef __SWITCH2__
    else if (dir == HORIZON_OBJECT_DIR_NAMED_OBJECTS || dir == HORIZON_OBJECT_DIR_GLOBAL_NAMED_OBJECTS)
    {
        entries = dir == HORIZON_OBJECT_DIR_NAMED_OBJECTS ? horizon_local_links : horizon_global_links;
        entry_count = sizeof(horizon_local_links) / sizeof(horizon_local_links[0]);
    }
#endif
    *count = *total_len = 0;
    for (i = 0; i < entry_count && *count < max_count; i++)
    {
        const struct horizon_object_dir_entry *entry = &entries[i];
        unsigned int name_len = 2 * (unsigned int)strlen( entry->name );
        unsigned int type_len = 2 * (unsigned int)strlen( entry->type );
        unsigned int entry_size = (8 + name_len + type_len + 3) & ~3u;

        if (entry->name[1] == ':' && !(drive_mask & (1u << (entry->name[0] - 'A')))) continue;
        if (ordinal++ < index) continue;
        *total_len += name_len + type_len;
        if (size + entry_size > reply_max)
        {
            status = HORIZON_OBJECT_DIR_STATUS_MORE_ENTRIES;
            break;
        }
        memset( out + size, 0, entry_size );
        memcpy( out + size, &name_len, 4 );
        memcpy( out + size + 4, &type_len, 4 );
        for (k = 0; entry->name[k]; k++) out[size + 8 + 2 * k] = (unsigned char)entry->name[k];
        for (k = 0; entry->type[k]; k++) out[size + 8 + name_len + 2 * k] = (unsigned char)entry->type[k];
        size += entry_size;
        (*count)++;
        status = HORIZON_OBJECT_DIR_STATUS_SUCCESS;
    }
    *out_size = size;
    return status;
}

#endif /* __WINE_HORIZON_OBJECT_DIRS_H */
