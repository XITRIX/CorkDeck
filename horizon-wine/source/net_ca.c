/* The certificate authorities libcurl trusts.
 *
 * libcurl is built with mbedTLS rather than the console's own TLS service:
 * through the service, a connection was judged closed after about every
 * second request and opened again, and the service refused new connections
 * in bursts. mbedTLS has no store of its own, so the launcher carries
 * Mozilla's list (assets/cacert.pem, from curl.se) and puts it on the card,
 * at the path libcurl was configured to read by default. */
#include "net_ca.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#ifdef __SWITCH__
#include <pthread.h>
#include <switch.h>
#endif
#ifdef __SWITCH2__
#include <curl/curl.h>
#endif

extern const unsigned char corkdeck_cacert[] __attribute__((weak));
extern const size_t corkdeck_cacert_size __attribute__((weak));

#ifdef __SWITCH__
static pthread_once_t entropy_once = PTHREAD_ONCE_INIT;
static Result entropy_result;

static void open_entropy(void)
{
    unsigned char probe;

    entropy_result = csrngInitialize();
    if (R_SUCCEEDED(entropy_result)) entropy_result = csrngGetRandomBytes( &probe, sizeof(probe) );
}

/* The portlib's mbedTLS entropy hook does not propagate CSRNG errors. */
static int have_entropy(void)
{
    return !pthread_once( &entropy_once, open_entropy ) && R_SUCCEEDED(entropy_result);
}
#endif

#ifdef __SWITCH2__
extern CURL *__real_curl_easy_init(void);
extern void __real_curl_easy_reset( CURL *curl );

static CURLcode set_curl_ca( CURL *curl )
{
    if (!corkdeck_cacert || !&corkdeck_cacert_size || !corkdeck_cacert_size)
        return CURLE_SSL_CACERT_BADFILE;
    struct curl_blob bundle = { (void *)corkdeck_cacert, corkdeck_cacert_size, CURL_BLOB_NOCOPY };

    return curl_easy_setopt( curl, CURLOPT_CAINFO_BLOB, &bundle );
}

CURL *__wrap_curl_easy_init(void)
{
    CURL *curl;

    if (!have_entropy() || !(curl = __real_curl_easy_init())) return NULL;
    if (!set_curl_ca( curl )) return curl;
    curl_easy_cleanup( curl );
    return NULL;
}

void __wrap_curl_easy_reset( CURL *curl )
{
    __real_curl_easy_reset( curl );
    if (curl) set_curl_ca( curl );
}
#endif

/* Same bytes already there: nothing to write. */
static int same(const char *path, const unsigned char *data, size_t size)
{
    unsigned char block[4096];
    struct stat st;
    size_t done = 0, n;
    FILE *f;
    int equal = 1;

    if (stat( path, &st ) || (size_t)st.st_size != size) return 0;
    if (!(f = fopen( path, "rb" ))) return 0;
    while (equal && done < size && (n = fread( block, 1, sizeof(block), f )) > 0)
    {
        if (n > size - done || memcmp( block, data + done, n )) equal = 0;
        done += n;
    }
    fclose( f );
    return equal && done == size;
}

int corkdeck_ca_install(const char *path)
{
    char temporary[512];
    FILE *f;
    int ok;

    if (!corkdeck_cacert || !&corkdeck_cacert_size || !corkdeck_cacert_size) return 0;
#ifdef __SWITCH__
    if (!have_entropy())
    {
        remove( path );
        return 0;
    }
#endif
    if (same( path, corkdeck_cacert, corkdeck_cacert_size )) return 1;
    if (snprintf( temporary, sizeof(temporary), "%s.new", path ) >= (int)sizeof(temporary)) return 0;
    /* On a fresh card nothing has made the list's folder yet (issue #7). */
    {
        char *slash = strrchr( temporary, '/' );

        if (slash && slash != temporary)
        {
            *slash = 0;
            mkdir( temporary, 0777 );
            *slash = '/';
        }
    }
    if (!(f = fopen( temporary, "wb" ))) return 0;
    ok = fwrite( corkdeck_cacert, 1, corkdeck_cacert_size, f ) == corkdeck_cacert_size;
    if (fclose( f )) ok = 0;
    if (ok)
    {
        remove( path );
        ok = !rename( temporary, path );
    }
    if (!ok) remove( temporary );
    return ok;
}
