"""Shared section alignment must trim reservations, never live kaiHEN images."""
from pathlib import Path
import tempfile, subprocess
source = (Path(__file__).resolve().parents[2]/'dlls/ntdll/unix/virtual.c').read_text()
a = source.index('    /* map_file_into_view installs writable shared sections')
code = r'''
#include <assert.h>
#include <sys/mman.h>
enum { SEC_FILE=1, SEC_COMMIT=2, SEC_RESERVE=4, VPROT_WRITE=8, VPROT_SYSTEM=16,
       VPROT_PLACEHOLDER=32, VPROT_WRITEWATCH=64 };
static int kai;
static int horizon_uses_kaihen_guest_vm(void) { return kai; }
static int reserve(int vprot) {
    int unix_prot = PROT_READ|PROT_WRITE;
''' + source[a:source.index('#endif',a)] + r'''
    return unix_prot == PROT_NONE;
}
int main(void) {
    assert(!reserve(SEC_COMMIT | VPROT_WRITE));
    kai=1;
    for (int section=1;section<=4;section*=2) {
        assert(reserve(section | VPROT_WRITE));
        assert(!reserve(section));
        for (int skip=16;skip<=64;skip*=2) assert(!reserve(section | VPROT_WRITE | skip));
    }
    assert(!reserve(VPROT_WRITE));
}
'''
with tempfile.TemporaryDirectory() as d:
    exe = Path(d)/'check'
    subprocess.run(['cc','-x','c','-','-o',exe],input=code,text=True,check=True)
    subprocess.run([exe],check=True)
