"""Test bounded syscall diagnostics with numeric classes and aggregate access flags."""
from pathlib import Path
import tempfile, subprocess
source=(Path(__file__).resolve().parents[2]/'dlls/ntdll/unix/signal_arm64.c').read_text()
fixture=r'''
#include <stdio.h>
#include <assert.h>
#include <string.h>
#include <pthread.h>
static int seen, errors, successes, protect_reports, opens, tokens, ioctls, first;
static void wine_nx_runtime_trace(const char *line) {
    if (strstr(line,"[NT-IOCTL-FIRST]")) {
        if (!first) assert(strstr(line,"code=80001234 status=c0000002"));
        ++first;
        return;
    }
    if (strstr(line,"[NT-IOCTL]")) {
        if (!ioctls) assert(strstr(line,"code=80001234 status=c0000002 count=4000"));
        if (ioctls==1) assert(strstr(line,"code=00001234 status=c0000002 count=1"));
        if (ioctls==2) assert(strstr(line,"code=80001234 status=c0000043 count=1"));
        ++ioctls;
        return;
    }
    if (strstr(line,"[NT-OPEN]")) {
        assert(strstr(line,"event_ok=1 mutex_ok=2 denied_token_access_union=00020028"));
        ++opens;
        return;
    }
    if (strstr(line,"[NT-TOKEN]")) {
        assert(strstr(line,"adjust_open_ok=2 adjust_ok=1 not_all_assigned=2"));
        ++tokens;
        return;
    }
    if (strstr(line,"[NT-PROTECT]")) {
        assert(strstr(line,"ok=1 null_addr=1 null_size=1 null_old_prot=2 other_errors=1"));
        ++protect_reports;
        return;
    }
    if (strstr(line,"[NT-QUERY]")) {
        assert(strstr(line,successes ? "syscall=21 class=3 succeeded=2" : "syscall=21 class=2 succeeded=1"));
        ++successes;
        return;
    }
    if (strstr(line,"[NT-STARTUP]")) {
        if (errors==0) assert(strstr(line,"syscall=14 status=c0000034 count=2"));
        if (errors==1) assert(strstr(line,"syscall=23 status=c0000002 count=4000 class=0"));
        if (errors==2) assert(strstr(line,"syscall=23 status=c000000d count=1"));
        if (errors==0) assert(!strstr(line,"class="));
        if (errors==3) assert(strstr(line,"syscall=23 status=c0000002 count=1 class=2"));
        if (errors==4) assert(strstr(line,"syscall=19 status=c0000002 count=1 class=7"));
        if (errors==5) assert(strstr(line,"syscall=36 status=c0000002 count=1 class=9"));
        if (errors==6) assert(strstr(line,"syscall=5b status=c00000ef count=1 handles=0"));
        if (errors==48) assert(strstr(line,"untracked errors=8"));
        ++errors;
        return;
    }
    if (!seen) assert(strstr(line,"prior=16 syscall=5 result=00000000 count=1"));
    if (seen==15) assert(strstr(line,"prior=1 syscall=14 result=c0000034 count=2"));
    ++seen;
}
''' + source[source.index('struct nx_sys_result'):source.index('extern int nx_crash_sys_enter')] + r'''
static void *worker(void *unused) {
    (void)unused;
    for (unsigned i=0;i<1000;i++) {
        nx_note_result(0x23,0xc0000002,0,0,0);
        nx_note_ioctl_error(0xc0000002,0x80001234);
    }
    return NULL;
}
int main(void) {
    for (unsigned i=0;i<20;i++) nx_note_result(i,0,0,0,0);
    nx_note_result(20,0xc0000034,0,0,0);
    nx_note_result(0x31,0,0,0,0);
    nx_note_result(0x1000,1,0,0,0);
    nx_note_result(20,0xc0000034,0,0,0);
    nx_report_results(53);
    nx_report_results(53);
    assert(seen==16);
    pthread_t workers[4];
    for (unsigned i=0;i<4;i++) assert(!pthread_create(&workers[i],NULL,worker,NULL));
    for (unsigned i=0;i<4;i++) assert(!pthread_join(workers[i],NULL));
    nx_note_result(0x1000,0xc0000002,0,0,0);
    nx_note_result(0x31,0xc0000002,0,0,0);
    nx_note_result(0x23,0x80000005,0,0,0);
    nx_note_result(0x23,0xc000000d,0,0,0);
    nx_note_result(0x23,0xc0000002,0xffff,0xdeadbeef,2);
    nx_note_result(0x19,0xc0000002,1234,7,0xf00);
    nx_note_result(0x36,0xc0000002,9,0xabc,0xdef);
    assert(nx_query_class(0x10,1,2,3)==3 && nx_query_class(0x21,1,2,3)==3);
    assert(!nx_query_class(0x10,1,0xffff,3) && !nx_query_class(0x50,1,2,3));
    nx_note_result(0x5b,0xc00000ef,0,0,0);
    nx_note_ioctl_error(0xc0000002,0x1234);
    nx_note_ioctl_error(0xc0000043,0x80001234);
    for (unsigned i=0;i<24;i++) nx_note_ioctl_error(0xc00000a3,i);
    for (unsigned i=1;i<NX_STARTUP_ERRORS;i++) nx_note_result(0x100+i,0xc0000022,0,0,0);
    assert(!errors);
    nx_note_result(0x40,0,0,0,0);
    nx_note_result(0xba,0,0,0,0);
    nx_note_result(0xba,0,0,0,0);
    nx_note_result(0xbb,0xc0000022,0xffff,0x20008,0xff);
    nx_note_result(0x30,0xc0000022,0xff,0x20,0xff);
    nx_note_result(0xbb,0,0xff,0x20,0);
    nx_note_result(0x30,0,0xff,0x28,0);
    nx_note_result(0x30,0,0xff,8,0);
    nx_note_result(0x41,0,0,0,0);
    nx_note_result(0x41,0x106,0,0,0);
    nx_note_result(0x41,0x106,0,0,0);
    nx_note_protect(0,1,1,1);
    nx_note_protect(0xc0000005,0,1,1);
    nx_note_protect(0xc0000005,1,0,1);
    nx_note_protect(0xc0000005,1,1,0);
    nx_note_protect(0xc0000005,1,1,0);
    nx_note_protect(0xc0000022,1,1,1);
    nx_note_result(0x21,0,12,2,7);
    nx_note_result(0x21,0,12,3,7);
    nx_note_result(0x21,0,22,3,11);
    nx_note_result(0x21,0,22,1,11);
    assert(first==16 && !ioctls);
    wine_nx_report_startup_errors();
    assert(successes==2 && protect_reports==1 && opens==1 && tokens==1);
    assert(errors==NX_STARTUP_ERRORS+1);
    assert(ioctls==16);
}
'''
with tempfile.TemporaryDirectory() as d:
    subprocess.run(['cc','-pthread','-fsanitize=address,undefined','-x','c','-','-o','test'],cwd=d,input=fixture,text=True,check=True)
    subprocess.run(['./test'],cwd=d,check=True)
