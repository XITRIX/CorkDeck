"""Exercise the RichEdit paragraph and split paths with mock shaping calls."""
from pathlib import Path
import subprocess
import tempfile

source = (Path(__file__).resolve().parents[2] / "dlls/riched20/wrap.c").read_text()


def function(signature):
    start = source.index(signature)
    return source[start:source.index("\n}", start) + 2]


fixture = r"""
#include <assert.h>
#include <stdint.h>
#define SUCCEEDED(x) ((x) >= 0)
#define FAILED(x) ((x) < 0)
#define PFM_RTLPARA 1
#define PFE_RTLPARA 1
#define MEPF_COMPLEX 32
#define ME_CheckCharOffsets(e)
#define TRACE(...)
typedef uint16_t WCHAR;
typedef struct { int password_char; } ME_TextEditor;
typedef struct { ME_TextEditor *editor; } ME_Context;
typedef struct { int nLen; WCHAR *szData; } Text;
typedef struct { int nFlags; struct { int dwMask, wEffects; } fmt; Text *text; } ME_Paragraph;
typedef struct { int nCharOfs, script_analysis, nWidth; struct { int x,y; } pt; } ME_Run;
typedef struct { ME_Paragraph *para; ME_Run *run; int offset; } ME_Cursor;
typedef struct { ME_Context *context; ME_Paragraph *para; int nRow,nLeftMargin,nFirstMargin; } ME_WrapContext;
static int fail_items, shaped, fail_split, splits;
static ME_Run second;
static int itemize_para(ME_Context *c, ME_Paragraph *p) {
    if (fail_items) return -1;
    p->nFlags |= MEPF_COMPLEX;
    return 0;
}
static void shape_para(ME_Context *c, ME_Paragraph *p) { ++shaped; }
static void run_split(ME_TextEditor *e, ME_Cursor *cur) { cur->run = &second; }
static int shape_run(ME_Context *c, ME_Run *r) { return ++splits == fail_split ? -1 : 0; }
static void calc_run_extent(ME_Context *c, ME_Paragraph *p, int x, ME_Run *r) { r->nWidth = 12; }
""" + function("static void prepare_run_layout(") + "\n" + function("static ME_Run *split_run_extents(") + r"""
int main(void) {
    WCHAR ascii[] = {'T','e','x','t','\t','2','\r','\n'};
    Text text = {8, ascii};
    ME_Paragraph p = {MEPF_COMPLEX | 1, {0,0}, &text};
    ME_TextEditor editor = {0};
    ME_Context c = {&editor};
    ME_WrapContext wc = {&c,&p};
    ME_Run first = {0,17,0,{3,4}};
    prepare_run_layout(&c,&p);
#ifdef WINE_NX_SIMPLE_RICHEDIT
    assert(!shaped && p.nFlags == 1);
    assert(split_run_extents(&wc,&first,2) == &second);
    assert(!splits && second.pt.x == 15 && second.pt.y == 4);
#else
    assert(shaped && (p.nFlags & MEPF_COMPLEX));
#endif
    p.fmt.dwMask = p.fmt.wEffects = 1;
    prepare_run_layout(&c,&p);
    assert(p.nFlags & MEPF_COMPLEX);
    p.fmt.dwMask = 0;
    ascii[2] = 0x301;
    prepare_run_layout(&c,&p);
    assert(p.nFlags & MEPF_COMPLEX);
    split_run_extents(&wc,&first,2);
    assert(splits == 2 && second.script_analysis == 17);
    fail_split = 4;
    split_run_extents(&wc,&first,2);
    assert(splits == 4 && p.nFlags == 1);
    p.nFlags |= MEPF_COMPLEX;
    fail_items = 1;
    prepare_run_layout(&c,&p);
    assert(p.nFlags == 1);
    fail_items = 0;
    editor.password_char = 1;
    prepare_run_layout(&c,&p);
    assert(p.nFlags == 1);
}
"""
with tempfile.TemporaryDirectory() as d:
    for flags in ([], ["-DWINE_NX_SIMPLE_RICHEDIT"]):
        subprocess.run(["cc", "-std=c11", "-fsanitize=address,undefined", *flags,
                        "-x", "c", "-", "-o", "layout"], cwd=d, input=fixture, text=True, check=True)
        subprocess.run(["./layout"], cwd=d, check=True)
print("RichEdit simple, RTL, combining, password, rewrap and split paths passed")
