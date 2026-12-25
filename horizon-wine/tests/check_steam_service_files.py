"""Check the real client bin directory policy. Optionally test Valve's pinned ZIP."""
from pathlib import Path
import hashlib
import re
import subprocess
import sys
import tempfile

src = Path(__file__).resolve().parents[1] / "source/steam"
local = (src / "steam_local.c").read_text()
installer = (src / "steam_prerequisites.c").read_text()
files = local[local.index("const struct steam_engine_file steam_engine_service_files["):]
files = files[:files.index("\n}\n")+3]
fixture = r'''
#include <assert.h>
#include <errno.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/stat.h>
#include <unistd.h>
#include "steam_local.h"
''' + local[local.index("static int join("):local.index("static int regular(")] + \
    local[local.index("static int directories("):local.index("static int hash_file(")] + r'''
static int hash_file(const char *path, char hex[65]);
''' + files + r'''
/* Use a marker for filesystem tests. In archive mode Python also checks
 * the complete extracted bytes against every pinned digest. */
static int hash_file(const char *path, char hex[65])
{
    FILE *f=fopen(path,"rb");
    if (!f) return 0;
    int first=fgetc(f);
    fclose(f);
    if (!first) return 0;
    for (unsigned i=0;i<STEAM_ENGINE_SERVICE_FILES;++i) {
        const struct steam_engine_file *file=&steam_engine_service_files[i];
        if (strstr(path,file->name)) { strcpy(hex,file->sha256); return 1; }
    }
    return 0;
}
#include <zlib.h>
#define CAB_LIMIT (96u * 1024u * 1024u)
#define steam_file_replace(src,dst) (!rename(src,dst))
enum { STEAM_PREREQ_INTEGRITY=1, STEAM_PREREQ_PATH, STEAM_PREREQ_FILESYSTEM };
struct steam_prereq_catalog { const char *sha256; uint64_t size; };
static int hash(const char *path,const struct steam_prereq_catalog *c) {
    char hex[65];
    return hash_file(path,hex) && !strcmp(hex,c->sha256);
}
''' + installer[installer.index("static unsigned int zip16("):installer.index("unsigned int steam_prereq_extract(")] + r'''
int main(int argc, char **argv)
{
    assert(!mkdir("client",0700));
    assert(steam_engine_service_missing("client",0)==15 && access("client/bin",F_OK));
    assert(!symlink(".","client/bin"));
    assert(steam_engine_service_missing("client",1)<0);
    assert(!unlink("client/bin"));
    assert(steam_engine_service_missing("client",1)==15);
    for (unsigned i=0;i<STEAM_ENGINE_SERVICE_FILES;++i) {
        const struct steam_engine_file *file=&steam_engine_service_files[i];
        char path[1024];
        assert(join(path,"client",file->name));
        if (argc>1) assert(!zip_member(argv[1],file->name,path,file->size,file->sha256));
        else {
            FILE *f=fopen(path,"wb");
            assert(f && fputc('M',f)=='M' && !fclose(f));
            assert(steam_engine_service_missing("client",0)<0);
            assert(!truncate(path,file->size));
        }
        assert(steam_engine_service_missing("client",0)==(15 & ~((2<<i)-1)));
    }
    if (argc==1) {
        const char *path="client/bin/SteamService.dll";
        FILE *f=fopen(path,"r+b");
        assert(f && !fputc(0,f) && !fclose(f));
        assert(steam_engine_service_missing("client",1)<0);
        assert(!unlink(path) && steam_engine_service_missing("client",0)==4);
        assert(!symlink("SteamService.exe",path) && steam_engine_service_missing("client",1)<0);
    }
}
'''
with tempfile.TemporaryDirectory() as d:
    subprocess.run(["cc", "-std=gnu11", "-D__SWITCH2__", "-fsanitize=address,undefined",
                    "-I", str(src), "-x", "c", "-", "-lz", "-o", "test"],
                   input=fixture, text=True, cwd=d, check=True)
    subprocess.run(["./test"], cwd=d, check=True)
    if len(sys.argv)>1:
        archive = Path(sys.argv[1]).resolve()
        assert hashlib.sha256(archive.read_bytes()).hexdigest() in installer
        members = re.findall(r'\{"(bin/[^"]+)",(\d+)u,"([0-9a-f]{64})"\}', files)
        assert len(members)==4 and members[-1][0]=="bin/SteamService.exe"
        with tempfile.TemporaryDirectory() as folder:
            subprocess.run([Path(d)/"test",archive],cwd=folder,check=True)
            for name,size,digest in members:
                data = (Path(folder)/"client"/name).read_bytes()
                assert len(data)==int(size) and hashlib.sha256(data).hexdigest()==digest
        print("Verified 4 service members from Valve package")
