"""Exercise the actual RichEdit overflow path on shaped and ordinary dialog text."""
from pathlib import Path
import subprocess
import tempfile

root = Path(__file__).resolve().parents[2]
src = (root / "dlls/riched20/wrap.c").read_text()
gdi = (root / "dlls/gdi32/uniscribe/usp10.c").read_text()
editor = (root / "dlls/riched20/editor.c").read_text()
repair = editor.index("while (candidateEnd.nOffset >= candidateEnd.run->len)")
repair_end = editor.index("modified = TRUE;", repair)


def function(signature):
    start = src.index(signature)
    return src[start:src.index("\n}", start) + 2]


code = r"""
#include <assert.h>
#include <stdlib.h>
#include <math.h>
#define WINAPI
#define TRUE 1
#define FALSE 0
#define S_OK 0
#define TRACE(...)
#define FIXME(...)
#define NX_RICH_STEP(...)
typedef int HRESULT, BOOL;
typedef unsigned short WORD, WCHAR;
typedef struct { int fClusterStart; } SCRIPT_VISATTR;
typedef struct { int fRTL, fLogicalOrder, eScript; } SCRIPT_ANALYSIS;
static struct { struct { int fNeedsCaretInfo; } props; } scriptInformation[1];
""" + gdi[gdi.index("static inline BOOL get_cluster_data("):gdi.index("\n}",gdi.index("HRESULT WINAPI ScriptXtoCP("))+2] + r"""
enum { MEPF_COMPLEX=1, MERF_GRAPHICS=2, MERF_TAB=4, MERF_SPLITTABLE=8, MERF_NONTEXT=6 };
typedef struct { int nFlags; } ME_Paragraph;
typedef struct { int x,y; } POINT;
typedef struct {
    ME_Paragraph *para; int len, nFlags, num_glyphs;
    WORD *clusters; int *advances; SCRIPT_ANALYSIS script_analysis; POINT pt;
} ME_Run;
typedef struct { int editor; } ME_Context;
typedef struct {
    ME_Context *context; ME_Run *pRowStart,*pLastSplittableRun;
    POINT pt; int bOverflown;
} ME_WrapContext;
static int split, fit;
static ME_Run second;
static int ME_CharFromPointContext(ME_Context *c,int cx,ME_Run *r,int a,int b) {
    int pos, tail;
    SCRIPT_VISATTR vis[4] = {{1},{1},{1},{1}};
    if (!r->para->nFlags) return fit;
    ScriptXtoCP(cx,r->len,r->num_glyphs,r->clusters,vis,r->advances,&r->script_analysis,&pos,&tail);
    return pos;
}
static ME_Run *split_run_extents(ME_WrapContext *w,ME_Run *r,int i) {
    assert(i>0 && i<r->len);
    split=i;
    return &second;
}
#define ME_UpdateRunFlags(...)
#define get_text(...) NULL
#define reverse_find_whitespace(s,i) 0
#define reverse_find_non_whitespace(s,i) 0
#define ME_MaximizeSplit(w,r,i) NULL
""" + function("static int find_split_point(") + "\n" + function("static ME_Run *ME_SplitByBacktracking(") + r"""
typedef struct { ME_Paragraph *para; ME_Run *run; int nOffset; } ME_Cursor;
static BOOL cursor_next_run(ME_Cursor *cur, BOOL all) {
    assert(all);
    if (cur->run == &second) return FALSE;
    *cur=(ME_Cursor){second.para,&second,0};
    return TRUE;
}
static ME_Cursor repair_after_format(ME_Cursor candidateEnd) {
""" + editor[repair:repair_end] + r"""
    return candidateEnd;
}
int main(void) {
    ME_Paragraph para={MEPF_COMPLEX};
    WORD clusters[]={0,0,1,2};
    int widths[]={10,5,4};
    ME_Run r={&para,4,0,3,clusters,widths,{0,1,0}};
    ME_WrapContext wc={NULL,&r};
    ME_Paragraph next={0};
    ME_Cursor end;
    second.len=3;
    second.para=&next;
    end=repair_after_format((ME_Cursor){&para,&r,6});
    assert(end.run==&second && end.para==&next && end.nOffset==2);
    end=repair_after_format((ME_Cursor){&para,&r,7});
    assert(end.run==&second && end.para==&next && end.nOffset==3);
    assert(ME_CharFromPointContext(NULL,7,&r,0,0)==1);
    /* No space left for a full first cluster after earlier text. */
    wc.pRowStart=&second;
    assert(ME_SplitByBacktracking(&wc,&r,7)==&r && !split && wc.bOverflown);
    wc.pRowStart=&r;
    wc.bOverflown=0;
    assert(ME_SplitByBacktracking(&wc,&r,7)==&second && split==2);
    assert(ME_SplitByBacktracking(&wc,&r,0)==&second && split==2);
    assert(ME_SplitByBacktracking(&wc,&r,10)==&second && split==2);
    assert(ME_SplitByBacktracking(&wc,&r,15)==&second && split==3);
    clusters[2]=2; clusters[3]=3; r.num_glyphs=4;
    int multi[]={4,6,5,4};
    r.advances=multi;
    assert(ME_SplitByBacktracking(&wc,&r,12)==&second && split==2);
    r.len=2; r.num_glyphs=1;
    assert(ME_SplitByBacktracking(&wc,&r,1)==&r);
    r.len=4; r.num_glyphs=3; para.nFlags=0;
    fit=4;
    assert(ME_SplitByBacktracking(&wc,&r,5)==&second && split==3);
    fit=-1;
    assert(ME_SplitByBacktracking(&wc,&r,5)==&second && split==1);
    fit=2;
    assert(ME_SplitByBacktracking(&wc,&r,5)==&second && split==2);
}
"""
with tempfile.TemporaryDirectory() as d:
    subprocess.run(["cc", "-std=c11", "-fsanitize=address,undefined", "-DWINE_NX_SIMPLE_RICHEDIT",
                    "-x", "c", "-", "-o", "wrap"], cwd=d, input=code, text=True, check=True)
    subprocess.run(["./wrap"], cwd=d, check=True)
print("RichEdit link cursor repair, cluster boundaries, forced wrapping and inconsistent fit results passed")
