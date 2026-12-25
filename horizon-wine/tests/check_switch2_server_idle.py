"""Exercise the actual server parking loop with deterministic timed wakes."""
from pathlib import Path
import tempfile, subprocess

src = (Path(__file__).resolve().parents[2] / 'dlls/ntdll/unix/horizon.c').read_text()
start = src.index('#define HORIZON_SERVER_IDLE_MS')
end = src.index('static void horizon_server_resume(', start)
fixture = r'''
#include <assert.h>
#include <pthread.h>
#include <stdint.h>
#define __SWITCH2__ 1
typedef uint64_t u64;
typedef int LONG;
struct horizon_server_connection;
struct horizon_pipe {
    pthread_mutex_t mutex;
    pthread_cond_t can_read;
    int write_open, used, read_waiters;
    struct horizon_server_connection *parked;
};
struct horizon_server_connection {int thread; struct horizon_pipe *request_pipe;u64 parked_at,resumed_at;};
static struct horizon_pipe pipe_state = {PTHREAD_MUTEX_INITIALIZER, PTHREAD_COND_INITIALIZER, 1};
static struct {unsigned connections;} horizon_lifecycle = {21};
static u64 now;
static int fex, pressure, wake, grow;
static u64 armGetSystemTick(void) {return now;}
static u64 armTicksToNs(u64 t) {return t;}
static int horizon_uses_fex(void) {return fex;}
static void horizon_cond_wait_quit(pthread_cond_t *cond, pthread_mutex_t *mutex) {
    assert(pipe_state.read_waiters==1 && now < 20000000000ULL);
    now += 250000000;
    if (pressure && now>=2500000000ULL) horizon_lifecycle.connections=24;
    if (grow && now>=13000000000ULL) horizon_lifecycle.connections=9;
    if (wake && now>=4000000000ULL) pipe_state.used=1;
}
''' + src[start:end] + r'''
int main(void) {
    struct horizon_server_connection c={1,&pipe_state};
    unsigned live, deferred, parks, resumes;
    assert(horizon_server_idle(&c) && now==1000000000ULL && pipe_state.parked==&c);
    pipe_state.parked=NULL;
    fex=pressure=1;
    assert(horizon_server_idle(&c) && now==2500000000ULL && pipe_state.parked==&c);
    pipe_state.parked=NULL;
    pressure=0; wake=1; horizon_lifecycle.connections=21;
    assert(!horizon_server_idle(&c) && !pipe_state.parked && !pipe_state.read_waiters);
    wake=0; pipe_state.used=0;
    assert(horizon_server_idle(&c) && now==8000000000ULL);
    pipe_state.parked=NULL;
    assert(horizon_server_idle(&c) && now==9000000000ULL);
    pipe_state.parked=NULL;
    horizon_lifecycle.connections=5;
    grow=1;
    assert(horizon_server_idle(&c) && now==13000000000ULL && pipe_state.parked==&c);
    wine_nx_server_stats(&live,&deferred,&parks,&resumes);
    assert(live==9 && deferred>0 && !parks && !resumes);
    grow=0;horizon_lifecycle.connections=26;
    assert(c.parked_at==now);
    pipe_state.parked=NULL;c.resumed_at=now;
    assert(horizon_server_idle(&c) && now==16000000000ULL);
    pipe_state.parked=NULL;c.resumed_at=now;
    horizon_lifecycle.connections=32;
    assert(horizon_server_idle(&c) && now==17000000000ULL);
    pipe_state.parked=NULL;c.resumed_at=now;
    horizon_lifecycle.connections=26;fex=0;
    assert(horizon_server_idle(&c) && now==18000000000ULL);
}
'''
with tempfile.TemporaryDirectory() as tmp:
    exe = Path(tmp) / 'server-idle'
    subprocess.run(['cc','-fsanitize=address,undefined','-pthread','-x','c','-','-o',str(exe)],
                   input=fixture,text=True,check=True)
    subprocess.run([exe],check=True)
