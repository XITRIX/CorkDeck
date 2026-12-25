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
#include <strings.h>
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
    char dos[256]="C:\\Library\\Game\\Bin\\Game.exe";
    char cmd[512]="C:\\Library\\Game\\Bin\\Game.exe  --title \"Game™\"";
    assert(!steam_engine_library_launch("Library/Game2/Game.exe",dos,sizeof(dos),cmd,sizeof(cmd)));
    assert(!steam_engine_library_launch("Library/Game/../Game.exe",dos,sizeof(dos),cmd,sizeof(cmd)));
    assert(!steam_engine_library_launch(exe,dos,sizeof(dos),cmd,48));
    assert(!strcmp(dos,"C:\\Library\\Game\\Bin\\Game.exe"));
    assert(access("Library/Game/Bin/logs",F_OK));
    assert(steam_engine_library_launch(exe,dos,sizeof(dos),cmd,sizeof(cmd)));
    assert(!access("Library/Game/Bin/logs",F_OK));
    assert(!strncmp(dos,"Z:\\",3) && !strcmp(lookup(dos+3,&skip),"Library/Game"));
    assert(!strcmp(dos+3+skip,"Bin\\Game.exe"));
    assert(cmd[0]=='"' && !strncmp(cmd+1,dos,strlen(dos)));
    assert(!strcmp(cmd+1+strlen(dos),"\"  --title \"Game™\""));
    assert(steam_engine_library_close()==3 && !lookup(base,&skip));
    assert(access("Library/Game/Bin/logs",F_OK));
    assert(!mkdir("Library/Game/Bin/logs",0700));
    engine_prepare_working_logs(exe);
    assert(!engine_created_logs[0]);
    assert(!rmdir("Library/Game/Bin/logs"));
    assert(steam_engine_library_open("client",exe,123)==2);
    engine_prepare_working_logs(exe);
    put("Library/Game/Bin/logs/service_log.txt","keep");
    steam_engine_library_close();
    assert(!access("Library/Game/Bin/logs/service_log.txt",F_OK));
    assert(!steam_engine_library_launch(exe,dos,sizeof(dos),cmd,sizeof(cmd)));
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
    assert(!unlink(acf));
    /* Valve moves the common redistributables into SharedDepots on first run. */
    put(ini,"autorun_steam_install=1\nappid=123\nsize=100\ndepot.228986=22\ndepot.228990=23\ndepot.77=24\n");
    assert(steam_engine_library_open("client",exe,123)==3);
    assert(strstr(engine_manifest,"\"SharedDepots\"") && strstr(engine_manifest,"\"228990\" \"228980\""));
    steam_engine_library_close();
    const char *shared =
        "\"AppState\" {\"appid\" \"123\" \"Universe\" \"1\" \"SizeOnDisk\" \"100\" "
        "\"installdir\" \"CorkDeck-123\" \"InstalledDepots\" {\"77\" {\"manifest\" \"24\"}} "
        "\"SharedDepots\" {\"228990\" \"228980\" \"228986\" \"228980\"}}";
    put(acf,shared);
    assert(steam_engine_library_open("client",exe,123)==3);
    steam_engine_library_close();
    assert(!access(acf,F_OK));
    strcpy(changed,shared); *strstr(changed,"228980")='9'; put(acf,changed);
    assert(!steam_engine_library_open("client",exe,123));
    strcpy(changed,shared); *strstr(changed,"228986")='9'; put(acf,changed);
    assert(!steam_engine_library_open("client",exe,123));
    strcpy(changed,shared); memcpy(strstr(changed,"228986"),"228990",6); put(acf,changed);
    assert(!steam_engine_library_open("client",exe,123));
    strcpy(changed,shared); memcpy(strstr(changed,"228986"),"333333",6); put(acf,changed);
    put(ini,"autorun_steam_install=1\nappid=123\nsize=100\ndepot.333333=22\ndepot_source.333333=228980\ndepot.228990=23\ndepot.77=24\n");
    assert(steam_engine_library_open("client",exe,123)==3);
    steam_engine_library_close();
}
'''
with tempfile.TemporaryDirectory() as d:
    subprocess.run(['cc','-fsanitize=address,undefined','-I',str(src),'-x','c','-','-o','test'],
                   cwd=d,input=fixture,text=True,check=True)
    subprocess.run(['./test'],cwd=d,check=True)
print('Install metadata, large manifests, mount boundaries and cleanup passed')
