#!/usr/bin/env python3
"""Exercise local script discovery and missing-only registry writes with a mock hive."""
from pathlib import Path
import os
import subprocess
import tempfile

root = Path(__file__).resolve().parents[1]
runtime = (root / "source/runtime.c").read_text()
start = runtime.index("static int local_install_script_path(")
helpers = runtime[start:runtime.index("static void runtime_apply_install_script(", start)]

fixture = r'''
#include <assert.h>
#include <dirent.h>
#include <stdio.h>
#include <string.h>
#include <strings.h>
#include "steam_install_script.h"
typedef unsigned DWORD, ULONG;
typedef int NTSTATUS, KEY_VALUE_PARTIAL_INFORMATION, HANDLE;
typedef uint16_t WCHAR;
typedef struct { DWORD Length, MaximumLength; WCHAR *Buffer; } UNICODE_STRING;
#define ARRAY_SIZE(a) (sizeof(a)/sizeof((a)[0]))
#define STATUS_BUFFER_OVERFLOW 1
#define STATUS_BUFFER_TOO_SMALL 2
#define STATUS_SUCCESS 0
#define STATUS_OBJECT_NAME_NOT_FOUND 3
#define KeyValuePartialInformation 1
#define REG_SZ 1
#define log_line printf
static int writes, queries, opens, closed, deny;
static char stored[2][520];
static DWORD ntdll_umbstowcs(const char *s, DWORD n, WCHAR *out, DWORD cap)
{
    assert(n<=cap);
    for (DWORD i=0;i<n;++i) out[i]=(unsigned char)s[i];
    return n;
}
static int runtime_create_registry_path(const char *path, HANDLE *h)
{
    assert(strstr(path,"\\Registry\\Machine\\Software\\"));
    ++opens;
    *h=7;
    return 0;
}
static void NtClose(HANDLE h) { assert(h==7); ++closed; }
static int NtQueryValueKey(HANDLE h, UNICODE_STRING *name, int cls,
                           int *info, size_t size, ULONG *bytes)
{
    assert(h==7 && cls==1 && info && size==sizeof(int) && bytes);
    ++queries;
    if (deny) return 5;
    return stored[name->Length==16][0] ? STATUS_BUFFER_OVERFLOW : STATUS_OBJECT_NAME_NOT_FOUND;
}
static int install_script_set_value(HANDLE h,const char *name,int type,const WCHAR *s,DWORD bytes)
{
    assert(h==7 && type==REG_SZ && bytes>=2 && bytes<=sizeof(stored[0])*2);
    int idx=!strcasecmp(name,"language");
    assert(idx || !strcasecmp(name,"path_application"));
    assert(!stored[idx][0]);
    for (unsigned i=0;i<bytes/2;++i) stored[idx][i]=s[i];
    ++writes;
    return 0;
}
'''
tests = r'''
int main(int argc, char **argv)
{
    static struct steam_script_plan plan;
    static char text[STEAM_SCRIPT_MAX_BYTES];
    struct steam_script_places places={.install_dir=argv[3], .language="english"};
    char script[600];
    assert(argc==5);
    assert(local_install_script_path(argv[1],script,sizeof(script)));
    FILE *f=fopen(script,"rb");
    assert(f);
    size_t n=fread(text,1,sizeof(text),f);
    fclose(f);
    assert(steam_install_script_plan(text,n,&places,&plan));
    runtime_seed_local_install(&plan,"another.exe",places.install_dir);
    runtime_seed_local_install(&plan,argv[2],"Z:\\different");
    assert(!opens);
    runtime_seed_local_install(&plan,argv[2],places.install_dir);
    assert(writes==2 && queries==2 && closed==1);
    assert(!strcmp(stored[0],places.install_dir) && !strcmp(stored[1],argv[4]));
    strcpy(stored[1],"user-choice");
    runtime_seed_local_install(&plan,argv[2],places.install_dir);
    assert(writes==2 && queries==4 && !strcmp(stored[1],"user-choice"));
    deny=1;
    runtime_seed_local_install(&plan,argv[2],places.install_dir);
    assert(writes==2 && queries==5 && closed==opens);
    assert(!local_install_script_path(argv[1],script,5));
    puts("Local install metadata passed");
}
'''
script = r'''
"InstallScript" {
  "Registry" {
    "HKLM\\Software\\Example\\Racer" {
      "string" { "PATH_APPLICATION" "%INSTALLDIR%" "english" { "LANGUAGE" "eng" } "other" "ignored" }
      "dword" { "Value" "3" }
    }
    "HKLM\\Software\\Other\\Unrelated" { "string" { "LANGUAGE" "deu" } }
  }
  "Run Process" { "Installer" { "Process 1" "ignored.exe" } }
}
'''
with tempfile.TemporaryDirectory() as tmp:
    folder = Path(tmp)
    src, exe = folder / "test.c", folder / "test"
    src.write_text(fixture + helpers + tests)
    steam = root / "source/steam"
    subprocess.run([os.environ.get("CC", "cc"), "-std=gnu11", "-Wall", "-Wextra", "-Werror",
                    "-fsanitize=address,undefined", "-I", str(steam), str(src),
                    str(steam / "steam_install_script.c"), "-o", str(exe)], check=True)
    (folder / "123_install.vdf").write_text(script)
    subprocess.run([str(exe), tmp, "racer.exe", r"Z:\games\Racer", "eng"], check=True)
    if os.environ.get("CORKDECK_TEST_DIRT2_VDF"):
        game = folder / "Dirt 2"
        game.mkdir()
        (game / "12840_install.vdf").write_bytes(Path(os.environ["CORKDECK_TEST_DIRT2_VDF"]).read_bytes())
        subprocess.run([str(exe), str(game), "dirt2.exe", r"Z:\switch\dirt2\Dirt 2", "eng"], check=True)
