"""Replay staged Switch 2 code allocations with distinct write and execute views."""
from pathlib import Path
import subprocess
import tempfile

root = Path(__file__).resolve().parents[1]
sdk = r'''
#include <assert.h>
#include <stdlib.h>
#include <string.h>
#define R_FAILED(rc) ((rc) != 0)
typedef struct { void *src_addr; char *rw, *rx; size_t size; } Jit;
static size_t reserved, limit, creates;
static int jitCreate(Jit *j, size_t size) {
    if (size > limit) return 1;
    assert(!posix_memalign((void **)&j->rw, 4096, size));
    assert(!posix_memalign((void **)&j->rx, 4096, size));
    j->size = size;
    reserved += size;
    ++creates;
    return 0;
}
static void *jitGetRwAddr(Jit *j) { return j->rw; }
static void *jitGetRxAddr(Jit *j) { return j->rx; }
static int jitClose(Jit *j) {
    reserved -= j->size;
    free(j->rw);
    free(j->rx);
    return 0;
}
static int kaihenPublishJitAlias(Jit *j, size_t off, void *src, size_t size) {
    assert(src == j->rw + off && off + size <= j->size);
    memcpy(j->rx + off, src, size);
    return 0;
}
static void armICacheInvalidate(void *addr, size_t size) { (void)addr; (void)size; }
'''
test = r'''
#include "fex_jit.c"
#define MIB (1024u * 1024u)
int main(void) {
    const size_t sizes[] = {16384, 16*MIB, 32*MIB, 64*MIB};
    void *rx[4], *rw[4];
    limit = 128*MIB;
    for (unsigned i = 0; i < 4; ++i) {
        size_t size = sizes[i];
        assert(!wine_nx_fex_jit_create(size, &rx[i], &rw[i]));
        assert(wine_nx_fex_jit_size(rx[i]) == size);
        char *end = (char *)rx[i] + size - 16;
        memset((char *)rw[i] + size - 16, i + 1, 16);
        assert(wine_nx_fex_jit_flush(end, 20) == EINVAL);
        assert(!wine_nx_fex_jit_flush(end, 16) && *end == (char)(i + 1));
        assert(wine_nx_fex_jit_flush(end, 16) == EBUSY);
    }
    assert(reserved == 112*MIB + 65536 && creates == 4);
    assert(!wine_nx_fex_jit_release() && !reserved);

    /* A managed generation reaching 84 MiB of code uses six separate objects.
     * Exercise both ends of each, including the first block after 80 MiB. */
    assert(!wine_nx_fex_jit_create(16384, rx, rw));
    for (unsigned i = 1; i <= 6; ++i) {
        assert(!wine_nx_fex_jit_create(16*MIB, rx, rw));
        assert(reserved == 65536 + i*16*MIB);
        memset(*rw, i, 16);
        assert(!wine_nx_fex_jit_flush(*rx, 16) && *(char *)*rx == (char)i);
        memset((char *)*rw + 16*MIB - 16, i, 16);
        assert(!wine_nx_fex_jit_flush((char *)*rx + 16*MIB - 16, 16));
    }
    assert(!wine_nx_fex_jit_release() && !reserved);

    /* A fresh session resets growth. Reuse an arena at a nonzero offset. */
    assert(!wine_nx_fex_jit_create(16384, rx, rw) && reserved == 65536);
    assert(!wine_nx_fex_jit_create(4096, rx+1, rw+1) && reserved == 65536);
    assert(!wine_nx_fex_jit_close(rx[0]));
    memset(rw[1], 42, 16);
    assert(!wine_nx_fex_jit_flush(rx[1], 16) && *(char *)rx[1] == 42);
    assert(!wine_nx_fex_jit_close(rx[1]) && !reserved);
    limit = 16384;
    assert(!wine_nx_fex_jit_create(16384, rx, rw) && reserved == limit);
    assert(!wine_nx_fex_jit_release() && !reserved);
}
'''
with tempfile.TemporaryDirectory() as tmp:
    path = Path(tmp)
    (path / 'switch.h').write_text(sdk)
    (path / 'kaihen.h').touch()
    exe = path / 'arenas'
    subprocess.run(['cc', '-std=gnu11', '-D__SWITCH__', '-D__SWITCH2__',
                    '-Wall', '-Wextra', '-Werror', '-fsanitize=address,undefined',
                    '-I', path, '-I', root / 'source', '-x', 'c', '-', '-o', exe],
                   input=test, text=True, check=True)
    subprocess.run([exe], check=True)
