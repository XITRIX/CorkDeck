"""Check the real client directory registrations against a mock NT registry."""
from pathlib import Path
import os
import subprocess
import tempfile

root = Path(__file__).resolve().parents[1]
src = (root / 'source/runtime.c').read_text()
legacy = (root / 'source/steam/steam_legacy_registry.h').read_text()
definitions = legacy[legacy.index('struct steam_legacy_value_info'):legacy.index('/* A 64-bit program')]
functions = src[src.index('static NTSTATUS steam_engine_path_default('):src.index('\n#endif', src.index('static NTSTATUS steam_engine_path_default('))]
fixture = r'''
#include <assert.h>
#include <stdint.h>
#include <string.h>
typedef unsigned short WCHAR;
typedef unsigned ULONG;
typedef int NTSTATUS, HANDLE;
typedef struct { WCHAR *Buffer; unsigned Length, MaximumLength; } UNICODE_STRING;
enum { KeyValuePartialInformation, STATUS_OBJECT_NAME_NOT_FOUND, REG_SZ };
static int opens, queries, writes, status, fail_open;
static const WCHAR dir[] = u"Z:\\sample\\valve-client";
static int runtime_create_registry_path(const char *path, HANDLE *key) {
    *key = ++opens;
    const char *keys[] = {
        "\\Registry\\User\\S-1-5-21-0-0-0-1000\\Software\\Valve\\Steam",
        "\\Registry\\Machine\\Software\\Valve\\Steam",
        "\\Registry\\Machine\\Software\\Wow6432Node\\Valve\\Steam",
    };
    assert(!strcmp(path,keys[(opens-1)%3]));
    return fail_open;
}
static int NtQueryValueKey(int key, UNICODE_STRING *name, int cls, void *data, unsigned len, ULONG *bytes) {
    assert(key==opens && cls==KeyValuePartialInformation && data && len && bytes);
    const WCHAR *want = (key-1)%3 ? u"InstallPath" : u"SteamPath";
    assert(name->Length==((key-1)%3 ? 22 : 18) && !memcmp(name->Buffer,want,name->Length+2));
    queries++;
    return status;
}
static int NtSetValueKey(int key, UNICODE_STRING *name, int reserved,int type,void *data,unsigned len) {
    assert(key==opens && name && !reserved && type==REG_SZ);
    assert(len==sizeof(dir) && !memcmp(data,dir,len));
    writes++;
    return 0;
}
#define NtClose(key) assert(key==opens)
#define log_line(fmt, u, m, w) assert(u==m && m==w)
'''
test = r'''
int main(void) {
    steam_engine_register_folder(u"Z:\\sample\\valve-client\\steamclient-local.dll");
    steam_engine_register_folder(u"relative\\steamclient64.dll");
    assert(!opens);
    status=STATUS_OBJECT_NAME_NOT_FOUND;
    steam_engine_register_folder(u"Z:\\sample\\valve-client\\steamclient64.dll");
    steam_engine_register_folder(u"Z:\\sample\\valve-client\\SteamClient.DLL");
    assert(writes==6);
    status=0;
    steam_engine_register_folder(u"Z:\\sample\\valve-client\\steamclient.dll");
    status=-1;
    steam_engine_register_folder(u"Z:\\sample\\valve-client\\steamclient.dll");
    fail_open=-1;
    steam_engine_register_folder(u"Z:\\sample\\valve-client\\steamclient.dll");
    assert(writes==6 && queries==12 && opens==15);
}
'''
with tempfile.TemporaryDirectory() as tmp:
    source = Path(tmp) / 'paths.c'
    exe = Path(tmp) / 'paths'
    source.write_text(fixture + definitions + functions + test)
    subprocess.run([os.environ.get('CC','cc'), '-std=gnu11', '-Wall', '-Wextra', '-Werror',
                    '-fsanitize=address,undefined', str(source), '-o', str(exe)], check=True)
    subprocess.run([str(exe)], check=True)
