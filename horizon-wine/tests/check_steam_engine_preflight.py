"""Offline Steam launch decisions with a fake vault and no real account."""
from pathlib import Path
import tempfile, subprocess
src=Path(__file__).resolve().parents[1]/"source"
source=(src/"steam/steam_ui.c").read_text()
i=source.index("int steam_ui_engine_preflight(")
body=source[i:source.index("\n}",i)+2]
runtime=(src/"runtime.c").read_text()
unlock=runtime[runtime.index("static struct steam_auth *launch_auth;"):runtime.index("#endif\nstatic int runtime_engine_active;")]
fixture=r"""
#include <assert.h>
#include <stdlib.h>
#include <string.h>
struct ui { int unused; };
struct steam_session_view {int present,automatic,saving,error;} state;
struct steam_auth {int valid;};
static int provider=1,mock_choice,entered_mock,clears,asked,settings,load_error;
#define RUNTIME_DIR "fixture"
static unsigned steam_session_load(const char *root,const char *pass,struct steam_auth *a){
    assert(!strcmp(root,RUNTIME_DIR) && !strcmp(pass,"fixture"));
    a->valid=1;
    return load_error;
}
static void steam_auth_clear(struct steam_auth *a){a->valid=0;}
static void steam_secret_clear(void *p,size_t n){memset(p,0,n);clears++;}
#define steam_ui_prepare(root) ((void)0)
#define steam_provider_session_status(p,v) (*(v)=state)
#define ui_message(...) ((void)0)
#define ui_menu(...) (asked++,mock_choice)
#define steam_ui_settings(...) settings++
#define prompt(h,s,p,n) (strcpy(p,"fixture"),entered_mock)
""" +unlock+body+r"""
int main(void){
#define play() steam_ui_engine_preflight(0,0,"game.exe",unlock_engine_once)
    mock_choice=-1;assert(!play() && !launch_auth);
    mock_choice=1;assert(play() && !launch_auth);
    mock_choice=0;assert(!play() && settings==1);
    state.present=1;assert(!play() && !launch_auth && clears==1);
    entered_mock=1;load_error=3403;
    assert(!play() && !launch_auth && clears==2);
    load_error=0;assert(play() && clears==3);
    assert(!take_engine_unlock("different.exe") && !launch_auth);
    assert(play());
    struct steam_auth *a=take_engine_unlock("game.exe");
    assert(a && a->valid && !take_engine_unlock("game.exe"));
    steam_auth_clear(a);free(a);
    assert(play());clear_engine_unlock();assert(!launch_auth);
    state.automatic=1;asked=0;assert(play() && !asked && !launch_auth);
    state.saving=1;assert(!play() && !asked);
}
"""
with tempfile.TemporaryDirectory() as d:
    exe=Path(d)/'check'
    subprocess.run(['cc','-fsanitize=address,undefined','-x','c','-','-o',exe],input=fixture,text=True,check=True)
    subprocess.run([exe],check=True)
print("One-launch unlock, wrong passphrase, cancellation, target mismatch, cleanup and automatic sign-in passed")
