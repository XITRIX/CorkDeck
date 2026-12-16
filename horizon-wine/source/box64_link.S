/* Box64 ARM64 exit ABI: x0 = emulator, x27 = guest RIP, x3 = private
 * writable table. Keep NZCV, guest registers, x18 and the stack intact.
 * A hit jumps directly to the synchronized native entry, including SEP.
 * A miss uses the original prolog's matching epilog. */
.text
.p2align 4
.global wine_nx_box64_link
wine_nx_box64_link:
    bti j
    cbz x3, 1f
    cbz x27, 1f
    tbnz x26, #8, 1f
    eor x2, x27, x27, lsr #12
    ubfx x2, x2, #0, #12
    add x2, x3, x2, lsl #6
    ldr x6, [x3]
    ldp x4, x5, [x2, #16]
    cbz x6, 1f
    eor x4, x4, x27
    cbz x4, .Lvalidate
.Lsecond:
    add x2, x2, #32
    ldp x4, x5, [x2, #16]
    eor x4, x4, x27
    cbnz x4, 1f
.Lvalidate:
    ldr x2, [x2, #32]
    ldar x4, [x2]
    eor x4, x4, x5
    cbnz x4, 1f
    sub x6, x6, #1
    str x6, [x3]
    br x5
1:  b arm64_epilog

/* Staged Box64 returns. The prolog leaves a single zero pair below x28.
 * A real CALL also pushed the caller's permanent jump-table cell and its
 * expected RX entry. Never read a second pair for the sentinel. Nothing
 * here patches executable memory or dereferences a block descriptor. */
.p2align 4
.global wine_nx_box64_ret
wine_nx_box64_ret:
    bti j
    ldp x30, x6, [sp], #16
    cbz x6, .Lreset
    eor x6, x6, x27
    cbnz x6, .Lreset
    ldp x4, x5, [sp], #16
    cbz x3, .Lout
    cbz x4, wine_nx_box64_link
    tbnz x26, #8, .Lout
    ldr x6, [x3]
    cbz x6, .Lout
    ldar x4, [x4]
    eor x4, x4, x5
    cbnz x4, wine_nx_box64_link
    ldr x2, [x3, #8]
    sub x6, x6, #1
    add x2, x2, #1
    stp x6, x2, [x3]
    ret x30
.Lreset:
    sub sp, x28, #16
    b wine_nx_box64_link
.Lout:
    b arm64_epilog

/* A constant nonzero guest exit carries its folded row in w4. The row
 * belongs to this worker. Keep the tag check for collisions and share
 * the legacy second-way path. The hot first way falls through. */
.p2align 4
.global wine_nx_box64_direct
wine_nx_box64_direct:
    bti j
    cbz x3, .Lout
    add x2, x3, x4, lsl #6
    ldr x6, [x3]
    ldp x4, x5, [x2, #16]
    tbnz x26, #8, .Lout
    cbz x6, .Lout
    eor x4, x4, x27
    cbnz x4, .Lsecond
    ldr x2, [x2, #32]
    ldar x4, [x2]
    eor x4, x4, x5
    cbnz x4, .Lout
    sub x6, x6, #1
    str x6, [x3]
    br x5

/* The two saved pairs have a common base. Only read the second after
 * excluding the one-pair sentinel. Keep the guest PC, trap flag, current
 * caller cell and execution budget checks before returning natively. */
.p2align 4
.global wine_nx_box64_ret_fast
wine_nx_box64_ret_fast:
    bti j
    cbz x3, wine_nx_box64_ret
    ldp x30, x6, [sp]
    cbz x6, .Lreset
    ldp x4, x5, [sp, #16]
    eor x6, x6, x27
    cbnz x6, .Lreset
    add sp, sp, #32
    ldp x6, x2, [x3]
    cbz x4, wine_nx_box64_link
    tbnz x26, #8, .Lout
    cbz x6, .Lout
    ldar x4, [x4]
    eor x4, x4, x5
    cbnz x4, wine_nx_box64_link
    sub x6, x6, #1
    add x2, x2, #1
    stp x6, x2, [x3]
    ret x30
