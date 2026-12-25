#!/usr/bin/env python3
"""Exercise the Horizon file-open callback and bounded startup report."""
from pathlib import Path
import os
import subprocess
import tempfile

root = Path(__file__).resolve().parents[2]
runtime = (root / "horizon-wine/source/runtime.c").read_text()
files = (root / "dlls/ntdll/unix/file.c").read_text()
hook = files[files.index("static void nx_failed_file_probe("):files.index("/* Only trace manifest operations")]
start = runtime.index("static pthread_mutex_t probe_mutex")
collector = runtime[start:runtime.index("\n#endif", start)]

fixture = r'''
#include <assert.h>
#include <pthread.h>
#include <stdarg.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <strings.h>
typedef uint16_t WCHAR;
typedef unsigned DWORD;
typedef uint64_t u64;
typedef struct { unsigned Length; const WCHAR *Buffer; } UNICODE_STRING;
#define ARRAY_SIZE(x) (sizeof(x)/sizeof(*(x)))
#define min(a,b) ((a)<(b)?(a):(b))
#define NT_SUCCESS(s) ((int32_t)(s)>=0)
#define STATUS_OBJECT_NAME_NOT_FOUND 0xc0000034u
static unsigned frames, runtime_log_failures_only, lines;
static u64 startup_started=1, tick=100;
static unsigned startup_successful_presents(void) { return frames; }
static u64 armGetSystemTick(void) { return tick; }
static u64 armTicksToNs(u64 t) { return t*1000000; }
static char output[33][384];
static void log_line(const char *fmt,...) {
    va_list ap;
    va_start(ap,fmt);
    assert(lines<ARRAY_SIZE(output));
    vsnprintf(output[lines++],sizeof(output[0]),fmt,ap);
    va_end(ap);
}
static void RtlUnicodeToUTF8N(char *dst, DWORD size, DWORD *written, const WCHAR *src, DWORD bytes) {
    *written=bytes/sizeof(WCHAR);
    assert(*written<=size);
    for (DWORD i=0;i<*written;i++) dst[i]=(char)src[i];
}
'''
tests = r'''
#define NAME(s) &(UNICODE_STRING){sizeof(u##s)-2,u##s}
int main(void) {
    const unsigned missing=0xc0000034;
    nx_failed_file_probe(NAME("ok"),0,1);
    nx_failed_file_probe(NAME("attr.dat"),missing,-1);
    frames=1;
    nx_failed_file_probe(NAME("post-frame"),missing,1);
    frames=0; runtime_log_failures_only=1;
    nx_failed_file_probe(NAME("private"),missing,1);
    runtime_log_failures_only=0;
    assert(!probe_count);
    nx_failed_file_probe(NAME("C:\\folder\\config.ini"),missing,1);
    tick=121;
    nx_failed_file_probe(NAME("C:\\folder\\config.ini"),missing,1);
    nx_failed_file_probe(NAME("folder/lib.DLL"),missing,-1);
    nx_failed_file_probe(NAME("D:a\nb"),missing,1);
    assert(probe_count==3 && !lines);
    report_file_probes();
    assert(lines==3);
    assert(strstr(output[0],"name=config.ini status=c0000034 op=open disp=1 ms=120 count=2"));
    assert(strstr(output[1],"name=lib.DLL") && strstr(output[1],"op=attributes"));
    assert(strstr(output[2],"name=a?b"));
    for (unsigned i=0;i<lines;i++) assert(!strstr(output[i],"folder"));
    lines=0;
    nx_failed_file_probe(NAME("foo.dll"),missing,1);
    note_mapped_file_probe("unrelated.dll");
    assert(probe_count==4);
    note_mapped_file_probe("FOO.DLL");
    assert(probe_count==3 && mapped_probes==1);
    nx_failed_file_probe(NAME("bar.dll"),0xc0000022,1);
    note_mapped_file_probe("bar.dll");
    assert(probe_count==4);
    for (unsigned i=0;i<40;i++) nx_failed_file_probe(NAME("file"),missing+i,1);
    report_file_probes();
    assert(lines==33 && strstr(output[0],"mapped_after_miss=1 dropped=12"));
    assert(strstr(output[1],"status=c000003c") && strstr(output[32],"status=c000005b"));
    lines=0;
    nx_failed_file_probe(NAME("new.dll"),missing,1);
    note_mapped_file_probe("new.dll");
    report_file_probes();
    assert(lines==32 && strstr(output[0],"mapped_after_miss=2 dropped=13"));
    assert(strstr(output[1],"status=c000003d") && strstr(output[31],"status=c000005b"));
    probe_first=probe_count=lines=dropped_probes=mapped_probes=0;
    nx_failed_file_probe(NAME("C:\\Private\\Common Files\\Steam\\logs\\service_log.txt"),missing,3);
    nx_failed_file_probe(NAME("Z:/private/valve-client/logs/service_log.txt"),missing,3);
    nx_failed_file_probe(NAME("C:\\private\\service_log.txt"),missing,3);
    nx_failed_file_probe(NAME("Z:/private/valve-client/BIN/logs/service_log.txt"),missing,3);
    nx_failed_file_probe(NAME("C:\\Windows\\System32\\logs\\service_log.txt"),missing,3);
    report_file_probes();
    assert(lines==5 && strstr(output[0],"folder=common files") && strstr(output[1],"folder=valve-client"));
    assert(strstr(output[2],"folder=other"));
    assert(strstr(output[3],"folder=valve-client\\bin") && strstr(output[4],"folder=windows\\system32"));
    for (unsigned i=0;i<lines;i++) assert(!strstr(output[i],"private") && !strstr(output[i],"Private"));
    puts("Startup file probes passed");
}
'''
with tempfile.TemporaryDirectory() as tmp:
    src = Path(tmp) / "probes.c"
    exe = Path(tmp) / "probes"
    src.write_text(fixture + hook + collector + tests)
    subprocess.run([os.environ.get("CC", "cc"), "-std=gnu11", "-Wall", "-Wextra", "-Werror",
                    "-pthread", "-fsanitize=address,undefined", str(src), "-o", str(exe)], check=True)
    subprocess.run([str(exe)], check=True)
