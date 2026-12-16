"""Run Wine's text hit testing with exactly one advance and no padding."""
import os
from pathlib import Path
import subprocess
import tempfile

root = Path(__file__).resolve().parents[2]
src = (root / "dlls/gdi32/uniscribe/usp10.c").read_text()
start = src.index("static inline BOOL get_cluster_data(")
end = src.index("\n}", src.index("HRESULT WINAPI ScriptXtoCP(", start)) + 2
test = r"""
#include <assert.h>
#include <stdlib.h>
#include <math.h>
#define WINAPI
#define TRUE 1
#define S_OK 0
#define TRACE(...)
#define FIXME(...)
typedef int HRESULT, BOOL;
typedef unsigned short WORD;
typedef struct { int fClusterStart; } SCRIPT_VISATTR;
typedef struct { int fRTL, fLogicalOrder, eScript; } SCRIPT_ANALYSIS;
static struct { struct { int fNeedsCaretInfo; } props; } scriptInformation[1];
""" + src[start:end] + r"""
static void check(int rtl, int x, int n, int cp, int trailing) {
    SCRIPT_ANALYSIS sa = {rtl,0,0};
    SCRIPT_VISATTR vis = {1};
    WORD cluster = 0;
    int width = 8, got = -2, tail = -2;
    assert(ScriptXtoCP(x,n,n,n?&cluster:NULL,&vis,n?&width:NULL,&sa,&got,&tail)==S_OK);
    assert(got == cp && tail == trailing);
}
int main(void) {
    check(0,8,1,1,0);
    check(0,99,1,1,0);
    check(0,0,1,0,0);
    check(0,7,1,0,1);
    check(1,0,1,1,0);
    check(1,9,1,-1,1);
    check(1,8,1,0,0);
    check(0,0,0,0,0);
    check(1,0,0,0,0);
    scriptInformation[0].props.fNeedsCaretInfo = 1;
    check(1,0,1,0,1);
}
"""
with tempfile.TemporaryDirectory() as d:
    exe = Path(d) / 'hit'
    subprocess.run([os.environ.get('CC','cc'), '-std=c11', '-fsanitize=address,undefined',
                    '-x', 'c', '-', '-o', exe], input=test, text=True, check=True)
    subprocess.run([exe], check=True)
print("GDI empty, LTR, RTL and caret edge tests passed")
