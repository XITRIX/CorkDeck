"""Steam library projection, conflict handling and Wine path boundaries."""
from pathlib import Path
import tempfile, subprocess

root = Path(__file__).resolve().parents[1]
src = root / 'source/steam'
local = (src / 'steam_local.c').read_text()
def extract(start, end):
    return local[local.index(start):local.index(end,local.index(start))]
fixture = r'''
#include <assert.h>
#include <stdint.h>
#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>
''' + extract('static int join(', 'static int hash_file(') + extract('static int legacy_number(', 'static int legacy_word(') + extract('unsigned steam_install_app_id(', '#ifdef __SWITCH2__') + r'''
#include "steam_engine_library.h"
static void put(const char *name,const char *text){
    FILE *f=fopen(name,"wb"); assert(f); assert(fputs(text,f)>=0); assert(!fclose(f));
}
static const char *lookup(const char *s, unsigned *skip){
    uint16_t w[256];
    for(size_t i=0;i<strlen(s);i++)w[i]=s[i];
    return wine_nx_engine_mount(w,strlen(s),skip);
}
int main(void){
    const char *exe="Library/Game/Bin/Game.exe";
    const char *ini="Library/Game/autorun-steam-install.ini";
    const char *acf="client/steamapps/appmanifest_123.acf";
    const char *base="SWITCH\\wine\\steamworks-local\\valve-client\\steamapps\\common\\corkdeck-123";
    char path[256];
    unsigned skip;
    mkdir("Library",0700);mkdir("Library/Game",0700);mkdir("Library/Game/Bin",0700);
    mkdir("client",0700); mkdir("client/steamapps",0700);
    assert(steam_engine_settle_ms("client")==9000);
    mkdir("client/appcache",0700);
    put("client/appcache/appinfo.vdf","");
    assert(steam_engine_settle_ms("client")==9000);
    put("client/appcache/appinfo.vdf","cache");
    assert(steam_engine_settle_ms("client")==3000);
    put(exe,"original");
    assert(!lookup(base,&skip));
    put(ini,"autorun_steam_install=1\nappid=123\nsize=100\n");
    assert(!steam_engine_library_open("client",exe,123));
    put(ini,"autorun_steam_install=1\nappid=123\nsize=100\ndepot.1=22\ndepot.1=23\n");
    assert(!steam_engine_library_open("client",exe,123));
    put(ini,"autorun_steam_install=1\nappid=123\nlanguage=english\nsize=141130021014\ndepot.1=22\ndepot.2=18446744073709551614\n");
    assert(!steam_engine_library_open("client",exe,124));
    put(acf,"existing");
    assert(!steam_engine_library_open("client",exe,123));
    assert(!access(acf,F_OK));unlink(acf);
    assert(steam_engine_library_open("client",exe,123)==2);
    assert(engine_manifest_matches(acf));
    assert(strstr(engine_manifest,"\"Universe\" \"1\""));
    assert(strstr(engine_manifest,"\"MountedConfig\"") && strstr(engine_manifest,"\"language\" \"english\""));
    assert(engine_empty_mount());
    DIR *d=opendir("client/steamapps/common"); assert(d);
    struct dirent *de;
    while ((de=readdir(d)) && strcmp(de->d_name,"CorkDeck-123")) {}
    assert(de); closedir(d);
    assert(strstr(engine_manifest,"\"18446744073709551614\""));
    assert(!strcmp(lookup(base,&skip),"Library/Game") && skip==strlen(base));
    snprintf(path,sizeof(path),"%s0",base);assert(!lookup(path,&skip));
    snprintf(path,sizeof(path),"%s\\Bin\\Game.exe",base);
    assert(!strcmp(lookup(path,&skip),"Library/Game") && !strcmp(path+skip,"Bin\\Game.exe"));
    assert(steam_engine_library_close()==2 && !lookup(base,&skip));
    assert(access(acf,F_OK) && !access(exe,F_OK));
    assert(access(engine_mount_dir,F_OK));
    assert(!mkdir(engine_mount_dir,0700));
    assert(!steam_engine_library_open("client",exe,123) && access(acf,F_OK));
    put(acf,engine_manifest);
    put("client/steamapps/common/CorkDeck-123/real","data");
    assert(!steam_engine_library_open("client",exe,123));
    assert(!unlink("client/steamapps/common/CorkDeck-123/real"));
    assert(steam_engine_library_open("client",exe,123)==2);
    steam_engine_library_close();assert(!access(acf,F_OK));unlink(acf);
    const char *rewritten =
        "\"AppState\"\n{\n\"Universe\"\t\"1\"\n\"appid\" \"123\" \"StateFlags\" \"4\" "
        "\"installdir\" \"CorkDeck-123\" \"SizeOnDisk\" \"141130021014\" "
        "\"buildid\" \"0\" \"InstalledDepots\" { "
        "\"2\" {\"manifest\" \"18446744073709551614\" \"size\" \"0\"} "
        "\"1\" {\"manifest\" \"22\" \"size\" \"0\"} } "
        "\"MountedConfig\" {\"language\" \"english\"} }";
    put(acf,rewritten);
    assert(steam_engine_library_open("client",exe,123)==2);
    steam_engine_library_close();
    assert(!access(acf,F_OK));
    char changed[1024];strcpy(changed,rewritten);
    *strstr(changed,"18446744073709551614")='2';
    put(acf,changed);
    assert(!steam_engine_library_open("client",exe,123));
    strcpy(changed,rewritten);*strstr(changed,"CorkDeck-123")='X';
    put(acf,changed);
    assert(!steam_engine_library_open("client",exe,123));
    put(acf,"\"AppState\" { \"InstalledDepots\" { \"1\" { } } }");
    assert(!steam_engine_library_open("client",exe,123));
    unlink(acf);
    assert(!rmdir(engine_mount_dir));
    assert(steam_engine_library_open("client",exe,123)==2);
    put(acf,"client changes");steam_engine_library_close();assert(!access(acf,F_OK));
}
'''
with tempfile.TemporaryDirectory() as d:
    subprocess.run(['cc','-fsanitize=address,undefined','-I',str(src),'-x','c','-','-o','test'],
                   cwd=d,input=fixture,text=True,check=True)
    subprocess.run(['./test'],cwd=d,check=True)
print('Install metadata, large manifests, mount boundaries and cleanup passed')
