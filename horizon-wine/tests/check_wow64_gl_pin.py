"""Inject GL_INVALID_OPERATION at each step of the real WoW64 pin probe."""
from pathlib import Path
import tempfile
import subprocess

source = (Path(__file__).resolve().parents[2] / "dlls/opengl32/unix_wgl.c").read_text()
a = source.index('static BOOL pinned_memory_works(')
probe = source[a:source.index('\n}',a)+2]
fixture = r"""
#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#define TRUE 1
#define FALSE 0
#define GL_NO_ERROR 0
#define GL_OUT_OF_MEMORY 0x505
#define GL_EXTERNAL_VIRTUAL_MEMORY_BUFFER_AMD 1
#define GL_DYNAMIC_COPY 2
#define ERR(...) ((void)0)
#define NX_GL_PROC(f,n) ((f)->p_##n)
#define NtAllocateVirtualMemory(p,ptr,z,s,t,a) (!(*(ptr)=malloc(*(s))))
#define NtFreeVirtualMemory(p,ptr,s,t) free(*(ptr))
typedef int BOOL;
typedef unsigned int GLuint, GLenum;
typedef size_t SIZE_T;
typedef void (*PFN_glGenBuffers)(int,GLuint*);
typedef void (*PFN_glBindBuffer)(GLenum,GLuint);
typedef void (*PFN_glBufferData)(GLenum,SIZE_T,void*,GLenum);
typedef void (*PFN_glDeleteBuffers)(int,GLuint*);
struct opengl_funcs {
    PFN_glGenBuffers p_glGenBuffers;
    PFN_glBindBuffer p_glBindBuffer;
    PFN_glBufferData p_glBufferData;
    PFN_glDeleteBuffers p_glDeleteBuffers;
    GLenum (*p_glGetError)(void);
};
static char line[128];
static int wine_nx_gl_pinned_memory, failure, deleted, calls, bound;
static GLenum error;
static void wine_nx_runtime_trace(const char *s) { strcpy(line,s); }
static GLenum last(void) { GLenum e=error; error=0; return e; }
static void create(int n, GLuint *name) {
    if (failure==1) error=0x502;
    else *name=5;
}
static void bind(GLenum target, GLuint name) {
    if (failure==2) error=0x502;
    else bound=name;
}
static void store(GLenum t,SIZE_T size,void *ptr,GLenum mode) {
    assert(bound==5 && size==4096 && ptr);
    ++calls;
    if (failure==3) error=0x502;
}
static void destroy(int n,GLuint *name) { assert(*name==5); ++deleted; }
""" + probe + r"""
int main(void) {
    struct opengl_funcs gl={create,bind,store,destroy,last};
    const char *stages[]={"storage","generate","bind","storage"};
    for (failure=0;failure<4;++failure) {
        wine_nx_gl_pinned_memory=deleted=calls=0;
        assert(pinned_memory_works(&gl)==!failure);
        assert(pinned_memory_works(&gl)==!failure);
        assert(!bound && deleted==(failure!=1));
        assert(calls==(!failure || failure==3));
        assert(strstr(line,stages[failure]));
    }
}
"""
with tempfile.TemporaryDirectory() as d:
    exe = Path(d) / 'probe'
    subprocess.run(['cc','-std=c11','-fsanitize=address,undefined','-x','c','-','-o',exe],
                   text=True,input=fixture,check=True)
    subprocess.run([exe],check=True)
print('WoW64 GL pin generation, bind and storage errors, cleanup and cached decisions passed')
