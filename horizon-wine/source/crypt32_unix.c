/* Switch crypt32 unix calls and the runtime certificate bundle. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "ntstatus.h"
#define WIN32_NO_STATUS
#include "windef.h"
#include "winternl.h"
#include "wine/unixlib.h"

static NTSTATUS stub_not_implemented( void *args )
{
    (void)args;
    return STATUS_NOT_IMPLEMENTED;
}

/* For DllMain process_attach hooks: returning SUCCESS without doing anything
 * is correct for "feature not available". The PE DllMain treats SUCCESS as
 * "subsystem initialized" and proceeds. Failures from later calls fail at
 * the API boundary instead of breaking DllMain. */
static NTSTATUS stub_success( void *args )
{
    (void)args;
    return STATUS_SUCCESS;
}

/* crypt32's trusted roots. On a desktop, Wine fills the Root store from the
 * system's certificate bundle (dlls/crypt32/unixlib.c, enum_root_certs); the
 * console has none, so the store held only the few Microsoft roots crypt32
 * adds itself, and every program that checks a server's certificate through
 * CryptoAPI (CertGetCertificateChain) failed its HTTPS connections. The roots
 * come from the Mozilla list the runtime carries for libcurl (net_ca.c), one
 * DER certificate per call, as on a desktop: each call hands out the next one
 * and the list is given out once per process. */
extern const unsigned char corkdeck_cacert[] __attribute__((weak));
extern const size_t corkdeck_cacert_size __attribute__((weak));

struct enum_root_certs_params
{
    void  *buffer;
    DWORD  size;
    DWORD *needed;
};

static size_t root_cert_pos;

static int base64_value( unsigned char c )
{
    if (c >= 'A' && c <= 'Z') return c - 'A';
    if (c >= 'a' && c <= 'z') return c - 'a' + 26;
    if (c >= '0' && c <= '9') return c - '0' + 52;
    if (c == '+') return 62;
    if (c == '/') return 63;
    return -1;
}

/* The next certificate of the list from *pos, decoded into der (or only
 * measured when der is NULL); *end is where the one after it starts. */
static size_t next_root_cert( size_t pos, unsigned char *der, size_t *end )
{
    static const char begin_mark[] = "-----BEGIN CERTIFICATE-----";
    static const char end_mark[] = "-----END CERTIFICATE-----";
    const char *text = (const char *)corkdeck_cacert, *limit = text + corkdeck_cacert_size, *p, *q;
    unsigned int bits = 0, value = 0;
    size_t len = 0;
    int v;

    for (p = text + pos; p + sizeof(begin_mark) - 1 <= limit; p++)
        if (!memcmp( p, begin_mark, sizeof(begin_mark) - 1 )) break;
    if (p + sizeof(begin_mark) - 1 > limit) return 0;
    p += sizeof(begin_mark) - 1;
    for (q = p; q + sizeof(end_mark) - 1 <= limit; q++)
        if (!memcmp( q, end_mark, sizeof(end_mark) - 1 )) break;
    if (q + sizeof(end_mark) - 1 > limit) return 0;
    for (; p < q; p++)
    {
        if ((v = base64_value( (unsigned char)*p )) < 0) continue;  /* line ends, padding */
        value = (value << 6) | (unsigned int)v;
        if ((bits += 6) >= 8)
        {
            bits -= 8;
            if (der) der[len] = (unsigned char)(value >> bits);
            len++;
        }
    }
    *end = (size_t)(q + sizeof(end_mark) - 1 - text);
    return len;
}

static NTSTATUS crypt32_enum_root_certs( void *args )
{
    struct enum_root_certs_params *params = args;
    size_t len, end;

    if (!corkdeck_cacert || !&corkdeck_cacert_size) return STATUS_NO_MORE_ENTRIES;
    for (;;)
    {
        if (!(len = next_root_cert( root_cert_pos, NULL, &end ))) return STATUS_NO_MORE_ENTRIES;
        if (len < 32) { root_cert_pos = end; continue; }  /* not a certificate */
        break;
    }
    *params->needed = (DWORD)len;
    if (len <= params->size)
    {
        next_root_cert( root_cert_pos, params->buffer, &end );
        root_cert_pos = end;
    }
    return STATUS_SUCCESS;
}

static NTSTATUS crypt32_wow64_enum_root_certs( void *args )
{
    const struct { ULONG buffer; DWORD size; ULONG needed; } *params32 = args;
    struct enum_root_certs_params params =
    {
        ULongToPtr( params32->buffer ), params32->size, ULongToPtr( params32->needed )
    };
    return crypt32_enum_root_certs( &params );
}

/* crypt32: enum unix_funcs in
 * dlls/crypt32/crypt32_private.h. process_attach must succeed for DllMain
 * to complete (it does global setup). The rest can fail until we have a
 * crypto backend. */
const unixlib_entry_t wine_nx_crypt32_unix_funcs[] =
{
    stub_success,          /* unix_process_attach */
    stub_success,          /* unix_process_detach */
    stub_not_implemented,  /* unix_open_cert_store */
    stub_not_implemented,  /* unix_import_store_key */
    stub_not_implemented,  /* unix_import_store_cert */
    stub_not_implemented,  /* unix_close_cert_store */
    crypt32_enum_root_certs, /* unix_enum_root_certs */
    stub_not_implemented,  /* unix_export_cert_store */
};

/* The same for the 32-bit crypt32 a WoW64 program loads. Its DllMain returns
 * FALSE when the unix side is missing (dlls/crypt32/main.c), and a failed
 * DllMain of a statically imported DLL ends the process before it starts:
 * Quake III Arena imports crypt32 and stopped with c0000142. */
const unixlib_entry_t wine_nx_crypt32_wow64_unix_funcs[8] =
{
    stub_success,          /* unix_process_attach */
    stub_success,          /* unix_process_detach */
    stub_not_implemented,  /* unix_open_cert_store */
    stub_not_implemented,  /* unix_import_store_key */
    stub_not_implemented,  /* unix_import_store_cert */
    stub_not_implemented,  /* unix_close_cert_store */
    crypt32_wow64_enum_root_certs, /* unix_enum_root_certs */
    stub_not_implemented,  /* unix_export_cert_store */
};

const unsigned int wine_nx_crypt32_wow64_unix_count = ARRAY_SIZE(wine_nx_crypt32_wow64_unix_funcs);
