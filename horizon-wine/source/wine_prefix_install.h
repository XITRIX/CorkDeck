/* Switch bootstrap adapter for SetupAPI's registration queue and Wine Mono's
 * WineFakeDlls list. There is no wineboot process on this platform. */
struct nx_prefix_copy
{
    int wide;
    const char *src, *directory, *dest, *xml;
};

struct nx_framework_copy
{
    int wide;
    const char *src, *dest;
};

#include "wine_prefix.h"

#define NX_SXS WINE_NX_RUNTIME_WINDOWS "/winsxs"

static int prefix_parent( char *path )
{
    char *end = strrchr( path, '/' );
    int ok;

    *end = 0;
    ok = install_script_make_folders( path, strlen( WINE_NX_RUNTIME_WINDOWS ) );
    *end = '/';
    return ok;
}

/* Keep preinstalled files. A failed transfer leaves only a .part file. */
static int prefix_copy( int wide, const char *src, char *dest )
{
    char source[768];
    struct stat st;

    if (!stat( dest, &st )) return S_ISREG( st.st_mode ) && st.st_size > 0;
    if (errno != ENOENT) return 0;
    if (snprintf( source, sizeof(source), "%s/%s", wide ? WINE_SYSTEM_DIR : WINE_NX_RUNTIME_SYSWOW64,
                  src ) >= (int)sizeof(source)) return 0;
    if (stat( source, &st ) || !S_ISREG( st.st_mode ) || !st.st_size) return 0;
    return prefix_parent( dest ) && install_script_copy_file( source, dest );
}

static int prefix_manifest( const char *directory, const char *xml )
{
    char path[768], part[800];
    struct stat st;
    FILE *out;
    int ok;

    if (snprintf( path, sizeof(path), NX_SXS "/manifests/%s.manifest", directory ) >= (int)sizeof(path)) return 0;
    if (!stat( path, &st )) return S_ISREG( st.st_mode ) && st.st_size > 0;
    if (errno != ENOENT || !prefix_parent( path )) return 0;
    snprintf( part, sizeof(part), "%s.part", path );
    if (!(out = fopen( part, "wb" ))) return 0;
    ok = fwrite( xml, 1, strlen(xml), out ) == strlen(xml);
    if (fclose( out ) || !ok || rename( part, path ))
    {
        remove( part );
        return 0;
    }
    return 1;
}

static void runtime_install_assemblies( int wide )
{
    unsigned int ready = 0, count = 0;
    char path[768];
    int complete = 1;

    for (size_t i = 0; i < ARRAY_SIZE(nx_assemblies); i++)
    {
        const struct nx_prefix_copy *row = &nx_assemblies[i];
        if (row->wide != wide) continue;
        if (row->src)
        {
            if (snprintf( path, sizeof(path), NX_SXS "/%s/%s", row->directory, row->dest ) >= (int)sizeof(path)
                || !prefix_copy( wide, row->src, path )) complete = 0;
            continue;
        }
        /* The registrar ends each assembly with its manifest. Never expose
         * a new identity before all members of that assembly are available. */
        count++;
        if (complete && prefix_manifest( row->directory, row->xml )) ready++;
        else log_line( "[SXS] incomplete %s", row->directory );
        complete = 1;
    }
    log_line( "[SXS] %s ready=%u/%u", wide ? "amd64" : "x86", ready, count );
}

static int runtime_install_framework_files( int wide )
{
    char path[768];

    for (size_t i = 0; i < ARRAY_SIZE(nx_framework_files); i++)
    {
        const struct nx_framework_copy *row = &nx_framework_files[i];
        if (row->wide != wide) continue;
        if (snprintf( path, sizeof(path), WINE_NX_RUNTIME_WINDOWS "/%s", row->dest ) >= (int)sizeof(path)
            || !prefix_copy( wide, row->src, path ))
        {
            log_line( "[MONO] incomplete Framework file %s", row->dest );
            return 0;
        }
    }
    return 1;
}
