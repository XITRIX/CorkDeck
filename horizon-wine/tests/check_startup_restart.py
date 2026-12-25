#!/usr/bin/env python3
"""Exercise startup self-replacement and persistence using the runtime's own code."""
from pathlib import Path
import subprocess
import tempfile

source = (Path(__file__).resolve().parents[1] / 'source/runtime.c').read_text()
chain = source[source.index('#define CHAIN_FILE'):source.index('static int read_bool_file(')]
trim = source[source.index('static void trim_line( char *line )\n{'):]
trim = trim[:trim.index('\n}') + 2]
fixture = r'''
#include <assert.h>
#include <errno.h>
#include <pthread.h>
#include <stdio.h>
#include <string.h>
#include <strings.h>
#include <unistd.h>
#define __SWITCH2__ 1
#define WINE_NX_RUNTIME_ROOT "."
#define log_line(...) ((void)0)
typedef unsigned short WCHAR;
static unsigned draws, manual, flushed;
unsigned wine_nx_program_exited, wine_nx_program_exit_code;
static unsigned startup_successful_presents(void) { return draws; }
static int manual_quit(void) { return manual; }
static void wine_nx_sd_cache_flush(void) { flushed++; }
''' + trim + '\n' + chain + r'''
static int request(const char *target, const char *line)
{
    WCHAR text[1100];
    size_t i;
    for (i = 0; line[i]; i++) text[i] = (unsigned char)line[i];
    return wine_nx_note_child_program(target, text, i);
}
int main(void)
{
    char line[1400], overlong[850];
    const char *cmd = "\"Z:\\Game Folder\\game.exe\" /mode \"test case\"";
    assert(!chain_args[0]);
    strcpy(chain_target, "Game Folder/game.exe");
    assert(write_line(chain_target, "test"));
    assert(!request(chain_target, "game.exe"));
    memset(overlong, 'a', sizeof(overlong));
    memcpy(overlong, "game.exe ", 9); overlong[849] = 0;
    assert(!request(chain_target, overlong));
    assert(!request(chain_target, "game.exe /invalid\n"));
    draws = 1; assert(!request(chain_target, cmd)); draws = 0;
    chain_depth = 1; assert(!request(chain_target, cmd)); chain_depth = 0;
    assert(request("other.exe", "other.exe --start"));
    assert(request("switch/wine/steamworks-local/valve-client/bin/STEAMSERVICE.EXE","SteamService.exe")==-1);
    assert(request("steamworks-local/valve-client/bin/SteamService.exe","")==-1);
    assert(!strcmp(chain_child,"other.exe"));
    assert(!request(chain_target, "game.exe") && !strcmp(chain_child,"other.exe"));
    assert(request(chain_target, cmd));
    assert(!strcmp(chain_child_args, "/mode \"test case\""));
    assert(!strcmp(settings_owner(chain_target),chain_target));
    queue_self_restart();
    wine_nx_program_exited = 1; wine_nx_program_exit_code = 7; queue_self_restart();
    wine_nx_program_exit_code = 0; manual = 1; queue_self_restart();
    manual = 0; draws = 1; queue_self_restart(); draws = 0;
    assert(!flushed && access(CHAIN_FILE,F_OK) && access(RUN_NEXT_FILE,F_OK));
    assert(write_line(RUN_NEXT_FILE,"unrelated.exe")); queue_self_restart();
    assert(read_first_line(RUN_NEXT_FILE,line,sizeof(line)) && !strcmp(line,"unrelated.exe"));
    assert(!remove(RUN_NEXT_FILE));
    queue_self_restart(); queue_self_restart();
    assert(chain_restart_queued && flushed == 1);
    assert(read_first_line(RUN_NEXT_FILE,line,sizeof(line)) && !strcmp(line,chain_target));
    assert(read_first_line(CHAIN_FILE,line,sizeof(line)));
    assert(!strcmp(line,"1\tGame Folder/game.exe\t/mode \"test case\""));
    assert(!request("later.exe","later.exe"));
}
'''
with tempfile.TemporaryDirectory() as work:
    Path(work, 'Game Folder').mkdir()
    subprocess.run(['cc','-x','c','-Wall','-Wextra','-Werror','-pthread','-fsanitize=address,undefined',
                    '-', '-o','test'], input=fixture,text=True,cwd=work,check=True)
    subprocess.run(['./test'],cwd=work,check=True)
