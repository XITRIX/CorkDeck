"""Run Wine's generated assembly and Framework queues against a temporary prefix."""
import json
from pathlib import Path
import shutil
import subprocess
import sys
import tempfile
import xml.etree.ElementTree as ET

root = Path(__file__).resolve().parents[1]
src = (root/'source/runtime.c').read_text()
start = src.index('static int install_script_make_folders(')
end = src.index('struct install_script_copy\n', start)
code = r'''
#include <stdio.h>
#include <sys/stat.h>
#include <errno.h>
#include <assert.h>
#include <stdint.h>
#include <stdlib.h>
#include <unistd.h>
#include <string.h>
#define __SWITCH2__ 1
#define WINE_NX_RUNTIME_WINDOWS "windows"
#define WINE_SYSTEM_DIR "windows/system32"
#define WINE_NX_RUNTIME_SYSWOW64 "windows/syswow64"
#define ARRAY_SIZE(x) (sizeof(x)/sizeof(*(x)))
#define log_line(...) ((void)0)
typedef unsigned int DWORD, ULONG, NTSTATUS;
typedef uint16_t WCHAR;
typedef void *HANDLE;
typedef struct { WCHAR *Buffer; unsigned Length,MaximumLength; } UNICODE_STRING;
enum {STATUS_SUCCESS, STATUS_OBJECT_NAME_NOT_FOUND, KeyValuePartialInformation, REG_SZ};
#define INSTALL_SCRIPT_MARKS "marks"
static char root[64];
static int owned, writes;
static int runtime_create_registry_path(const char *p,HANDLE *k) {
    assert(strstr(p,"Microsoft\\.NETFramework"));
    *k=(void *)p; return 0;
}
static unsigned ntdll_umbstowcs(const char *p,unsigned n,WCHAR *w,unsigned limit) {
    assert(n<=limit); for(unsigned i=0;i<n;i++) w[i]=p[i]; return n;
}
#define NtClose(k) ((void)0)
static int NtQueryValueKey(HANDLE k,UNICODE_STRING *v,int c,void *info,unsigned size,ULONG *bytes) {
    assert(v->Length==22);
    if (!root[0]) return STATUS_OBJECT_NAME_NOT_FOUND;
    unsigned n = strlen(root)+1;
    *bytes = 12 + 2*n;
    assert(size>=*bytes);
    ULONG header[] = {0,REG_SZ,2*n};
    memcpy(info,header,12);
    ntdll_umbstowcs(root,n,(WCHAR*)((char*)info+12),64);
    return 0;
}
static int install_script_marked(const char *name,const char *label) { return owned; }
static int install_script_set_string(const char *path,const char *name,const char *text) {
    if (!strcmp(path,INSTALL_SCRIPT_MARKS)) owned=1;
    else {
        assert(!strcmp(name,"InstallRoot") && strlen(text)<sizeof(root));
        strcpy(root,text);
        writes++;
    }
    return 0;
}
''' + src[start:end] + r'''
int main(int argc, char **argv) {
    if (argc>1) {
        runtime_install_assemblies(atoi(argv[1]));
        runtime_install_framework(atoi(argv[1]));
        return !writes;
    }
    strcpy(root,"D:\\custom\\");
    runtime_install_framework(0);
    assert(!writes && !owned);
    root[0]=0;
    runtime_install_framework(0);
    assert(writes==1 && strstr(root,"Framework\\"));
    runtime_install_framework(0);
    assert(writes==1);
    runtime_install_framework(1);
    assert(writes==2 && strstr(root,"Framework64\\"));
    runtime_install_framework(0);
    assert(writes==3 && strstr(root,"Framework\\"));
    strcpy(root,"D:\\custom\\");
    runtime_install_framework(1);
    assert(writes==3);
}
'''
with tempfile.TemporaryDirectory() as d:
    p = Path(d)
    modules = ('atl80','atl90','comctl32_v6','gdiplus','msvcr80','msvcr90','msxml3','msxml4','msxml6')
    manifests = [f for m in modules for f in (root.parent/'dlls'/m).glob('*.manifest')]
    header = p/'wine_prefix.h'
    subprocess.run([sys.executable, root/'tools/wine_prefix.py', header, *manifests], check=True)
    subprocess.run(['cc','-fsanitize=address,undefined','-I',root/'source','-I',p,'-x','c','-','-o','test'],
                   cwd=p,input=code,text=True,check=True)
    for wide, arch in enumerate(('x86','amd64')):
        def run(ok=True):
            assert subprocess.run(['./test', str(wide)], cwd=p).returncode == (0 if ok else 1)
        system = 'system32' if wide else 'syswow64'
        folder = p/'windows'/system
        folder.mkdir(parents=True)
        sxs = p/'windows/winsxs'
        def registered():
            return list(sxs.glob(f'manifests/{arch}_*.manifest'))
        run(False)
        assert not registered()
        mono = p/'windows/mono/mono-2.0/bin'/('libmono-2.0-x86_64.dll' if wide else 'libmono-2.0-x86.dll')
        mono.parent.mkdir(parents=True,exist_ok=True)
        mono.write_bytes(b'mono')
        rows = [json.loads('[' + line.strip()[1:-2].removesuffix(", NULL") + ']') for line in header.read_text().splitlines()
                if line.startswith('    {'+str(wide)+', "')]
        for name in {row[1] for row in rows}:
            source = folder/name
            if len(sys.argv)>1 and Path(sys.argv[1]).is_dir():
                shutil.copyfile(Path(sys.argv[1])/system/name,source)
            elif len(sys.argv)>1 and name=='comctl32_v6.dll' and wide:
                shutil.copyfile(sys.argv[1],source)
            else:
                source.write_bytes((name+arch).encode()*2000)
        for name in ('msvcp90.dll','fusion.dll'):
            (folder/name).rename(folder/(name+'.missing'))
        run(False)
        assert len(registered()) == len(manifests)-1
        assert not any('vc90.crt' in f.name for f in registered())
        for name in ('msvcp90.dll','fusion.dll'):
            (folder/(name+'.missing')).rename(folder/name)
        run()
        assert len(registered()) == len(manifests) == 10
        for manifest in registered():
            identity = ET.parse(manifest).getroot().find('{*}assemblyIdentity').attrib
            assert identity['processorArchitecture'] == arch
            for file in ET.parse(manifest).getroot().findall('{*}file'):
                assert (sxs/manifest.stem/file.get('name')).is_file()
        manifest, = (m for m in registered() if 'common-controls' in m.name)
        assert 'Edit' in [c.text for c in ET.parse(manifest).iter() if c.tag.endswith('windowClass')]
        assert '6595b64144ccf1df_6.0.2600.2982' in manifest.name
        target = sxs/manifest.stem/'comctl32.dll'
        for row in rows:
            dest = p/'windows'/row[2] if len(row)==3 else sxs/row[2]/row[3]
            assert dest.read_bytes() == (folder/row[1]).read_bytes()
        stamp = target.stat().st_mtime_ns
        run()
        assert target.stat().st_mtime_ns==stamp
        target.unlink()
        run()
        assert target.read_bytes()==(folder/'comctl32_v6.dll').read_bytes()
        manifest.unlink()
        manifest.with_suffix('.manifest.part').write_bytes(b'partial')
        run()
        ET.parse(manifest)
        assert not list(p.rglob('*.part'))
        manifest.write_bytes(b'supplied')
        target.write_bytes(b'supplied')
        run()
        assert manifest.read_bytes()==target.read_bytes()==b'supplied'
        print(arch, len(registered()), 'assemblies,', len(rows), 'file destinations verified')
    subprocess.run(['./test'],cwd=p,check=True)
