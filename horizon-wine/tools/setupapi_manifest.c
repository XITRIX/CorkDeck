/* Host bindings for Wine's SetupAPI manifest registrar. Only the build's
 * trusted, ASCII WINE_MANIFEST resources pass through this program. */
#include <assert.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <wchar.h>
#include "wine/list.h"

typedef wchar_t WCHAR;
typedef int BOOL;
typedef unsigned int DWORD;
typedef size_t SIZE_T;
typedef intptr_t LONG_PTR;
typedef const char *HMODULE, *HRSRC;
#define CALLBACK
#define TRUE 1
#define FALSE 0
#define ARRAY_SIZE(x) (sizeof(x) / sizeof((x)[0]))
#define IS_INTRESOURCE(p) ((uintptr_t)(p) <= 65535)
#define lstrlenW wcslen
#define lstrcatW wcscat
#define lstrcpyW wcscpy
#define FindResourceW(module,name,type) (module)
#define LoadResource(module,rsrc) (rsrc)
#define SizeofResource(module,rsrc) strlen(rsrc)
#define CP_UTF8 65001

static char current_arch[8];
static DWORD GetWindowsDirectoryW(WCHAR *out, DWORD len)
{
    if (out && len) *out = 0;
    return 1;
}
static void wcslwr(WCHAR *s)
{
    for (; *s; ++s) if (*s >= L'A' && *s <= L'Z') *s += L'a' - L'A';
}
static int MultiByteToWideChar(int cp, int flags, const char *in, int len, WCHAR *out, int room)
{
    if (out) {
        assert(room >= len);
        for (int i = 0; i < len; ++i) out[i] = in[i];
    }
    return len;
}

#include "wine_manifest_reader.inc"

/* Emit the manifest first and the copy list last. The runtime publishes
 * the manifest only after it has resolved every required file. */
static BOOL create_manifest(const xmlstr_t *arch, const xmlstr_t *name, const xmlstr_t *key,
                            const xmlstr_t *version, const xmlstr_t *lang, const void *data, DWORD len)
{
    printf("%u\n", len);
    return fwrite(data, 1, len, stdout) == len;
}

#include "wine_manifest_registration.inc"

int main(int argc, char **argv)
{
    char xml[65536];
    WCHAR source[256];
    struct list copies = LIST_INIT(copies);
    struct dll_data dll = { &copies, source };
    if (argc != 3 || strlen(argv[1]) >= sizeof(current_arch) || strlen(argv[2]) >= ARRAY_SIZE(source)) return 1;
    strcpy(current_arch, argv[1]);
    if (mbstowcs(source, argv[2], ARRAY_SIZE(source)) == (size_t)-1) return 1;
    size_t len = fread(xml, 1, sizeof(xml), stdin);
    if (!len || len == sizeof(xml) || ferror(stdin)) return 1;
    xml[len] = 0;
    if (!register_manifest(xml, NULL, L"WINE_MANIFEST", (LONG_PTR)&dll) || list_empty(&copies)) return 1;
    while (!list_empty(&copies)) {
        struct delay_copy *copy = LIST_ENTRY(list_head(&copies), struct delay_copy, entry);
        printf("%ls\t%ls\n", copy->src, copy->dest);
        list_remove(&copy->entry);
        free(copy);
    }
    return ferror(stdout);
}
