"""Run the Windows version prefix initializer against a mock registry."""
from pathlib import Path
import tempfile, subprocess

source = (Path(__file__).resolve().parents[1] / 'source/runtime.c').read_text()
start = source.index('static void runtime_seed_windows_version(void)')
end = source.index('#endif', start)
code = r'''
#include <assert.h>
#include <stdint.h>
#include <string.h>
typedef unsigned int DWORD, ULONG, NTSTATUS, KEY_VALUE_PARTIAL_INFORMATION;
typedef uint16_t WCHAR;
typedef void *HANDLE;
typedef struct { WCHAR *Buffer; unsigned Length,MaximumLength; } UNICODE_STRING;
#define ARRAY_SIZE(x) (sizeof(x)/sizeof(*(x)))
enum {STATUS_SUCCESS, STATUS_BUFFER_OVERFLOW, STATUS_BUFFER_TOO_SMALL,
      STATUS_OBJECT_NAME_NOT_FOUND, KeyValuePartialInformation, REG_SZ, REG_DWORD};
static int added, pass, closed, checked;
#define NtClose(k) (++closed)
#define log_line(fmt,n,s) assert((s)==0 && (n)==(pass ? 0 : 7))
static int runtime_create_registry_path(const char *p,HANDLE *k) {
    assert(strstr(p,"ProductOptions") || strstr(p,"Windows NT\\CurrentVersion"));
    *k=(void *)p; return 0;
}
static unsigned ntdll_umbstowcs(const char *p,unsigned n,WCHAR *w,unsigned limit) {
    assert(n<=limit); for(unsigned i=0;i<n;i++) w[i]=p[i]; return n;
}
static int NtQueryValueKey(HANDLE k,UNICODE_STRING *v,int c,void *info,unsigned size,ULONG *bytes) {
    checked++;
    if (pass || v->Buffer[0]=='D') return STATUS_BUFFER_OVERFLOW;
    return STATUS_OBJECT_NAME_NOT_FOUND;
}
static int install_script_set_value(HANDLE k,const char *name,int type,const void *data,unsigned bytes) {
    assert(strcmp(name,"DisplayVersion"));
    if(type==REG_SZ) {
        const WCHAR *w=data;
        assert(bytes>=4 && !w[bytes/2-1]);
        if(!strncmp(name,"CurrentBuild",12)) {
            assert(bytes==12);
            for(int i=0;i<5;i++) assert(w[i]=="19045"[i]);
        }
    } else assert(bytes==4 && *(const DWORD *)data==(!strcmp(name,"CurrentMajorVersionNumber")?10:0));
    added++; return 0;
}
''' + source[start:end] + r'''
int main(void) {
    runtime_seed_windows_version();
    pass=1;
    runtime_seed_windows_version();
    assert(checked==16 && added==7 && closed==4);
}
'''
with tempfile.TemporaryDirectory() as d:
    subprocess.run(['cc','-fsanitize=address,undefined','-x','c','-','-o','test'],cwd=d,input=code,text=True,check=True)
    subprocess.run(['./test'],cwd=d,check=True)
