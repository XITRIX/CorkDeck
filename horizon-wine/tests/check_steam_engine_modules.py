"""Check client module repair decisions without an account or a connection."""
from pathlib import Path
import subprocess
import tempfile

src = Path(__file__).resolve().parents[1] / "source"
shell = (src / "shell/shell.inc").read_text()
start = shell.index("static int sh_steam_engine( struct launcher *l, struct program *p )\n{")
body = shell[start:shell.index("\n}", start) + 2]
local = (src / "steam/steam_local.c").read_text()
table = local[local.index("const struct steam_engine_file steam_engine_files["):]
table = table[:table.index("};") + 2]
service = local[local.index("const struct steam_engine_file steam_engine_service_files["):]
service = service[:service.index("\n}") + 3] + "\n"
fixture = r'''
#include <assert.h>
#include <stdio.h>
#include <string.h>
#include "steam_local.h"
struct ui { int unused; };
struct options { const char *runtime_dir; };
struct launcher { struct ui ui; struct options *options; };
struct program { unsigned machine; const char *title, *path; };
enum { STEAM_PREREQ_STEAM_ENGINE, STEAM_PREREQ_CANCELLED, STEAM_PREREQ_PATH,
       STEAM_PREREQ_PROBE_MISSING };
static int installed, sdl, downloads, core_writes, optional_writes, fetch_error;
static int pending_files=15, service_writes, service_error;
#define steam_engine_service_missing(folder,create) pending_files
#define launcher_log(...) ((void)0)
#define sh_tr(x) (x)
#define ui_toast(...) ((void)0)
#define ui_confirm(...) 0
#define launcher_steam_engine_choice(root,path) 1
#define steam_engine_program(path) 1
#define steam_engine_ready_for(root,x64) installed
#define steam_engine_folder(root,out) (strcpy(out,"client"),1)
#define steam_engine_sdl64_ready(folder) sdl
#define steam_engine_sdl64_target(folder,out,create) (strcpy(out,"client/bin64/SDL3.dll"),1)
#define steam_prerequisites_fetch_ui(ui,root,kind) (downloads++,fetch_error)
#define steam_prereq_discard(...) ((void)0)
''' + table + service + r'''
const struct steam_engine_file steam_engine_sdl64 = {"SDL3.dll",3,"test"};
static unsigned steam_prereq_extract(const char *root, int kind, const char *name,
                                    const char *target, unsigned long long size, const char *hash) {
    if (!strncmp(name,"bin/",4)) {
        int i=0;
        while (i<STEAM_ENGINE_SERVICE_FILES && !(pending_files & (1<<i))) ++i;
        assert(i<STEAM_ENGINE_SERVICE_FILES && pending_files>0);
        const struct steam_engine_file *f=&steam_engine_service_files[i];
        assert(!strcmp(name,f->name) && size==f->size && !strcmp(hash,f->sha256));
        assert(!strncmp(target,"client/",7) && !strcmp(target+7,name));
        service_writes++;
        if (service_error) return service_error;
        pending_files &= ~(1<<i);
    } else if (!strcmp(name,"SDL3.dll")) {
        assert(!strcmp(target,"client/bin64/SDL3.dll"));
        assert(size==3 && !strcmp(hash,"test"));
        optional_writes++;
        sdl=1;
    } else {
        if (++core_writes == STEAM_ENGINE_FILES) installed=1;
    }
    return 0;
}
''' + body + r'''
int main(void) {
    struct options opt={"runtime"};
    struct launcher l={{0},&opt};
    struct program p={0x014c,"Example","example.exe"};
    assert(!sh_steam_engine(&l,&p) && installed && !optional_writes);
    assert(!pending_files && service_writes==4);
    pending_files=12;
    assert(!sh_steam_engine(&l,&p) && downloads==1);
    p.machine=0x8664;
    fetch_error=99;
    assert(!sh_steam_engine(&l,&p) && downloads==2 && !optional_writes);
    assert(service_writes==4);
    fetch_error=STEAM_PREREQ_CANCELLED;
    assert(sh_steam_engine(&l,&p)==-1 && downloads==3);
    fetch_error=0;
    assert(!sh_steam_engine(&l,&p) && downloads==4 && optional_writes==1);
    assert(!pending_files && service_writes==6);
    assert(!sh_steam_engine(&l,&p) && downloads==4 && core_writes==STEAM_ENGINE_FILES);
    installed=sdl=core_writes=0;
    pending_files=12;
    service_error=99;
    assert(!sh_steam_engine(&l,&p) && installed && optional_writes==2 && downloads==5);
    assert(pending_files==12 && service_writes==7);
    pending_files=-1; sdl=0;
    assert(!sh_steam_engine(&l,&p) && service_writes==7 && sdl);
}
'''
with tempfile.TemporaryDirectory() as d:
    subprocess.run(["cc", "-std=c11", "-D__SWITCH2__", "-fsanitize=address,undefined",
                    "-I", str(src / "steam"), "-x", "c", "-", "-o", "test"],
                   input=fixture, text=True, cwd=d, check=True)
    subprocess.run(["./test"], cwd=d, check=True)
