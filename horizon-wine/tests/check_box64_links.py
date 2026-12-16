"""Run CorkDeck's real ARM64 link stub with mock targets and jump-table cells."""
from pathlib import Path
import platform
import subprocess
import tempfile

root = Path(__file__).resolve().parents[1]
if platform.machine() not in ('arm64','aarch64'):
    raise SystemExit('Requires an ARM64 host')
prefix = '_' if platform.system() == 'Darwin' else ''
assembly = (root/'source/box64_link.S').read_text() + r'''
.globl PREFIXinvoke_row
PREFIXinvoke_row:
    stp x26,x27,[sp,#-16]!
    mov x7,#0
    mov w4,w3
    mov x3,x0
    mov x27,x1
    mov x26,x2
    cmp xzr,xzr
#if FAST_DIRECT
    cbz x27,wine_nx_box64_link
    b wine_nx_box64_direct
#else
    b wine_nx_box64_link
#endif
.globl PREFIXhit
PREFIXhit:
    b.ne corrupt
    cmp x1,x27
    b.ne corrupt
    cbnz x7,linked_return
    mov w0,#1
    b finish
arm64_epilog:
    cbnz x7,missed_return
    b.ne corrupt
    mov w0,#0
    b finish
corrupt:
    mov w0,#2
finish:
    ldp x26,x27,[sp],#16
    ret
// x0 table, x1 guest RIP, x2 saved guest, x3 live cell, x4 flags, x5 depth
#if FAST_RET
#define TEST_RETURN wine_nx_box64_ret_fast
#else
#define TEST_RETURN wine_nx_box64_ret
#endif
.globl PREFIXcheck_ret
PREFIXcheck_ret:
    stp x28,x30,[sp,#-16]!
    stp x26,x27,[sp,#-16]!
    mov x28,sp
    stp xzr,xzr,[sp,#-16]!
    mov x27,x1
    mov x26,x4
    mov x7,#1
    adr x4,returned
    mov x6,#42
    cbz x5,ready
again:
    stp x3,x6,[sp,#-16]!
    stp x4,x2,[sp,#-16]!
    subs x5,x5,#1
    b.ne again
ready:
    mov x3,x0
    cmp xzr,xzr
    b TEST_RETURN
returned:
    b.ne bad_return
    add x2,sp,#16
    cmp x2,x28
    b.eq direct
    mov x3,x0
    cmp xzr,xzr
    b TEST_RETURN
direct:
    mov w0,#1
    b done
linked_return:
    mov w0,#2
    b done
missed_return:
    b.ne bad_return
    mov w0,#0
    b done
bad_return:
    mov w0,#3
done:
    mov sp,x28
    ldp x26,x27,[sp],#16
    ldp x28,x30,[sp],#16
    ret
'''.replace('PREFIX',prefix)
test = r'''
#include <assert.h>
#include "box64_links.h"
extern int invoke_row(struct nx_link_table *,uintptr_t,uintptr_t,unsigned);
static int invoke(struct nx_link_table *t,uintptr_t pc,uintptr_t flags) {
    return invoke_row(t,pc,flags,(pc ^ (pc >> 12)) & 4095);
}
extern void hit(void);
extern int check_ret(struct nx_link_table *,uintptr_t,uintptr_t,uintptr_t *,uintptr_t,unsigned);
static struct nx_link_table a,b;
int main(void) {
    uintptr_t pc=0x140006770ull, other=pc^(1u<<24), slot=(uintptr_t)hit;
    uintptr_t caller=42;
    nx_link_refill(&a,0,NX_LINK_BUDGET);
    assert(a.granted==256 && a.remaining==256);
    nx_link_refill(&a,NX_DISPATCH_LIMIT-13,NX_LINK_BUDGET);
    assert(a.granted==13 && a.remaining==13);
    nx_link_refill(&a,NX_DISPATCH_LIMIT,NX_LINK_BUDGET);
    assert(!a.remaining && !a.granted);
    nx_link_refill(&a,0,NX_LINK_BUDGET);
    assert(!check_ret(NULL,pc,pc,&caller,0,1));
    assert(!check_ret(&a,pc,pc,&caller,0,0));
    assert(!check_ret(&a,pc,other,&caller,0,1));
    assert(!check_ret(&a,pc,pc,NULL,0,1));
    assert(!check_ret(&a,pc,pc,&caller,256,1));
    assert(check_ret(&a,pc,pc,&caller,0,8)==1);
    assert(a.remaining==NX_LINK_BUDGET-8 && a.returns==8);
    __atomic_store_n(&caller,43,__ATOMIC_RELEASE);
    assert(!check_ret(&a,pc,pc,&caller,0,1));
    nx_link_record(&a,pc,(uintptr_t)hit,&slot);
    assert(check_ret(&a,pc,pc,&caller,0,1)==2);
    assert(check_ret(&a,pc,other,&caller,0,2)==2);
    assert(a.remaining==NX_LINK_BUDGET-10 && a.returns==8);
    a.remaining=0;
    caller=42;
    assert(!check_ret(&a,pc,pc,&caller,0,1));
    a=(struct nx_link_table){0};
    a.remaining=b.remaining=NX_LINK_BUDGET;
    assert(!invoke(NULL,pc,0));
    assert(!invoke(&a,pc,0));
    nx_link_record(&a,pc,(uintptr_t)hit,&slot);
    assert(!invoke(&b,pc,0)); /* no synchronization on this thread yet */
    assert(!invoke(&a,0,0));
    assert(!invoke(&a,pc,256));
    assert(!invoke(&a,other,0)); /* collision */
    assert(invoke(&a,pc,0)==1);
    __atomic_store_n(&slot,42,__ATOMIC_RELEASE); /* redirect/retire */
    assert(!invoke(&a,pc,0));
    nx_link_record(&b,pc,(uintptr_t)hit,&slot);
    __atomic_store_n(&slot,(uintptr_t)hit,__ATOMIC_RELEASE);
    assert(!invoke(&b,pc,0));
    uintptr_t second=(uintptr_t)hit;
    nx_link_record(&a,other,(uintptr_t)hit,&second);
    assert(invoke(&a,pc,0)==1);
    assert(!invoke(&a,pc,256));
    __atomic_store_n(&slot,42,__ATOMIC_RELEASE);
    assert(!invoke(&a,pc,0)); /* secondary cell invalidated */
    assert(invoke(&a,other,0)==1);
    __atomic_store_n(&slot,(uintptr_t)hit,__ATOMIC_RELEASE);
    uintptr_t third=pc^(2u<<24);
    nx_link_record(&a,third,(uintptr_t)hit,&slot);
    assert(!invoke(&a,pc,0)); /* oldest entry evicted */
    for(unsigned i=3;i<NX_LINK_BUDGET;i++) assert(invoke(&a,other,0)==1);
    assert(!a.remaining && !invoke(&a,other,0));
    for(unsigned i=1;i<=65536;i++) {
        uintptr_t key=pc+i;
        a.remaining=1;
        nx_link_record(&a,key,(uintptr_t)hit,&slot);
        assert(invoke(&a,key,0)==1 && !a.remaining);
    }
}
'''
# Exercise independent rollback switches, including the mixed cases.
for fast_direct in (False, True):
    for fast_ret in (False, True):
        with tempfile.TemporaryDirectory() as tmp:
            t=Path(tmp)
            (t/'link.S').write_text(assembly)
            (t/'test.c').write_text(test)
            subprocess.run(['cc',f'-DFAST_DIRECT={int(fast_direct)}',f'-DFAST_RET={int(fast_ret)}',
                            '-I',root/'source','-fsanitize=address,undefined',t/'link.S',t/'test.c',
                            '-o',t/'link'],check=True)
            subprocess.run([t/'link'],check=True)
        print(f'ARM64 direct={fast_direct} returns={fast_ret}: 65536 targets, invalidation, collision, isolation, flags, stepping and budget passed')
