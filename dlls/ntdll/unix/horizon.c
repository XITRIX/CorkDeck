/*
 * ntdll Horizon host support
 *
 * Copyright 2026 Diogo Silva
 *
 * This library is free software; you can redistribute it and/or
 * modify it under the terms of the GNU Lesser General Public
 * License as published by the Free Software Foundation; either
 * version 2.1 of the License, or (at your option) any later version.
 */

#if 0
#pragma makedep unix
#endif

#include "config.h"

#ifdef __SWITCH__

#include <errno.h>
#include <dirent.h>
#include <fcntl.h>
#include <malloc.h>
#include <poll.h>
#include <pthread.h>
#include <setjmp.h>
#include <stdarg.h>
#include <stddef.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/socket.h>
#include <netinet/in.h>
#include <netinet/tcp.h>
#include <sys/stat.h>
#include <unistd.h>

#include "ntstatus.h"
#define WIN32_NO_STATUS
#include "windef.h"
#include "winbase.h"
#include "wine/asm.h"
#include "wine/debug.h"
#include "wine/rbtree.h"
#include "unix_private.h"
#include "horizon_mman.h"
#include "horizon_private.h"
#include "horizon_runtime_paths.h"

#include <switch.h>
#ifdef WINE_NX_KAIHEN_VM
#include <kaihen.h>
#endif

#include "horizon_atoms.h"
#include "horizon_hooks.h"
#include "horizon_clipboard.h"
#include "horizon_file_access.h"
#include "horizon_message_queue.h"
#include "horizon_msg_queue.h"
#include "horizon_win_timers.h"
#include "horizon_threads.h"
#if defined(__SWITCH2__) && !defined(HORIZON_STANDALONE_SYNTAX)
#include "../../../horizon-wine/source/game_trace.h"
#include "../../../horizon-wine/source/wait_trace.h"
#define NX_WAIT_TRACE 1
__thread unsigned nx_wait_sleeps, nx_wait_skipped;
#endif
#include "horizon_registry.h"
#include "horizon_read_redirect.h"
#include "horizon_object_dirs.h"
#include "horizon_nsi.h"
#include "horizon_keyboard.h"
#include "horizon_mouse.h"
#include "horizon_free_range.h"
#ifdef WINE_NX_SWAP_POC
#include "horizon_swap.h"
#endif

#include <errno.h>
#include <dirent.h>
#include <fcntl.h>
#include <poll.h>
#include <sys/socket.h>
#include <netinet/in.h>
#include <netinet/tcp.h>

#include <sys/iosupport.h>

/* PE entry points and callbacks currently execute on the libnx host stack.
 * Keep the native TIB truthful; the WoW64 guest stack and allocation ownership
 * remain in their original fields. */
void horizon_bind_native_stack( TEB *teb )
{
    Thread *thread = threadGetSelf();
    ULONG_PTR current = (ULONG_PTR)&thread;
    ULONG_PTR low, high;

    if (!teb || !thread) return;
    low = (ULONG_PTR)thread->stack_mirror;
    high = low + thread->stack_sz;
    if (!low || high <= low || current < low || current >= high) return;
    if ((ULONG_PTR)teb->Tib.StackLimit == low && (ULONG_PTR)teb->Tib.StackBase == high) return;
    horizon_trace( "[NXSTACK] native TEB=%p stack=%p-%p -> %p-%p current=%p\n",
                   teb, teb->Tib.StackLimit, teb->Tib.StackBase,
                   (void *)low, (void *)high, (void *)current );
    teb->Tib.StackLimit = (void *)low;
    teb->Tib.StackBase = (void *)high;
#ifdef __SWITCH2__
    virtual_register_native_stack( teb, low, high );
#endif
}

BOOL horizon_is_native_stack_range( const void *address, size_t size )
{
    Thread *thread = threadGetSelf();
    ULONG_PTR base = thread ? (ULONG_PTR)thread->stack_mirror : 0;
    ULONG_PTR offset = (ULONG_PTR)address - base;

    if (!base || thread->stack_sz > ~(ULONG_PTR)0 - base) return FALSE;
    return offset < thread->stack_sz && size <= thread->stack_sz - offset;
}

WINE_DEFAULT_DEBUG_CHANNEL(horizon);

extern int wine_nx_fex_active __attribute__((weak));
extern void wine_nx_fex_continue_context( const CONTEXT *context ) __attribute__((weak, noreturn));

static BOOL horizon_uses_fex(void)
{
    return &wine_nx_fex_active && wine_nx_fex_active && wine_nx_fex_continue_context;
}

#if defined(__aarch64__) && !defined(HORIZON_NO_LIBNX_EXCEPTION_HANDLER)
typedef char horizon_exception_dump_cpu_gprs_offset[
    offsetof(ThreadExceptionDump, cpu_gprs) == 16 ? 1 : -1];
typedef char horizon_exception_dump_fp_offset[
    offsetof(ThreadExceptionDump, fp) == 248 ? 1 : -1];
typedef char horizon_exception_dump_pc_offset[
    offsetof(ThreadExceptionDump, pc) == 272 ? 1 : -1];
typedef char horizon_exception_dump_fpu_gprs_offset[
    offsetof(ThreadExceptionDump, fpu_gprs) == 288 ? 1 : -1];
typedef char horizon_exception_dump_pstate_offset[
    offsetof(ThreadExceptionDump, pstate) == 800 ? 1 : -1];

/* The resumed stack may border a guard page or contain live data below SP.
 * Keep the dump in x21 until we have loaded both SP and the branch target.
 * Neither restore path needs scratch space on the destination stack. */
static void horizon_restore_exception_context( ThreadExceptionDump *ctx ) __attribute__((noreturn));

static void horizon_restore_exception_context( ThreadExceptionDump *ctx )
{
    __asm__ __volatile__(
        "mov x21, %0\n"
        "ldp q0,  q1,  [x21, #288]\n"
        "ldp q2,  q3,  [x21, #320]\n"
        "ldp q4,  q5,  [x21, #352]\n"
        "ldp q6,  q7,  [x21, #384]\n"
        "ldp q8,  q9,  [x21, #416]\n"
        "ldp q10, q11, [x21, #448]\n"
        "ldp q12, q13, [x21, #480]\n"
        "ldp q14, q15, [x21, #512]\n"
        "ldp q16, q17, [x21, #544]\n"
        "ldp q18, q19, [x21, #576]\n"
        "ldp q20, q21, [x21, #608]\n"
        "ldp q22, q23, [x21, #640]\n"
        "ldp q24, q25, [x21, #672]\n"
        "ldp q26, q27, [x21, #704]\n"
        "ldp q28, q29, [x21, #736]\n"
        "ldp q30, q31, [x21, #768]\n"
        "ldr w16, [x21, #800]\n"
        "msr nzcv, x16\n"
        "ldr x30, [x21, #256]\n"
        "ldr x29, [x21, #248]\n"
        "ldp x0,  x1,  [x21, #16]\n"
        "ldp x2,  x3,  [x21, #32]\n"
        "ldp x4,  x5,  [x21, #48]\n"
        "ldp x6,  x7,  [x21, #64]\n"
        "ldp x8,  x9,  [x21, #80]\n"
        "ldp x10, x11, [x21, #96]\n"
        "ldp x12, x13, [x21, #112]\n"
        "ldp x14, x15, [x21, #128]\n"
        "ldr x16, [x21, #144]\n"
        "ldp x18, x19, [x21, #160]\n"
        "ldr x20, [x21, #176]\n"
        "ldp x22, x23, [x21, #192]\n"
        "ldp x24, x25, [x21, #208]\n"
        "ldp x26, x27, [x21, #224]\n"
        "ldr x28, [x21, #240]\n"
        "ldr x17, [x21, #264]\n"
        "mov sp, x17\n"
        "ldr x17, [x21, #272]\n"
        "ldr x21, [x21, #184]\n"
        "br x17\n"
        :
        : "r"(ctx)
        : "memory");

    __builtin_unreachable();
}

/* The same restore giving up x9 instead of x17, for a fault in Box64's
 * translated code. Box64 keeps the guest's ESI and EDI in x16 and x17
 * (vendor/box64/src/dynarec/arm64/arm64_mapping.h) and never uses x8 or x9, so
 * resuming there through x17 left EDI holding the fault address - build 62's
 * freeze. tico-dolphin resumes its JIT through x17 and keeps x17 out of the
 * JIT's register pool for this reason. */
static void horizon_restore_exception_context_x9( ThreadExceptionDump *ctx ) __attribute__((noreturn));

static void horizon_restore_exception_context_x9( ThreadExceptionDump *ctx )
{
    __asm__ __volatile__(
        "mov x21, %0\n"
        "ldp q0,  q1,  [x21, #288]\n"
        "ldp q2,  q3,  [x21, #320]\n"
        "ldp q4,  q5,  [x21, #352]\n"
        "ldp q6,  q7,  [x21, #384]\n"
        "ldp q8,  q9,  [x21, #416]\n"
        "ldp q10, q11, [x21, #448]\n"
        "ldp q12, q13, [x21, #480]\n"
        "ldp q14, q15, [x21, #512]\n"
        "ldp q16, q17, [x21, #544]\n"
        "ldp q18, q19, [x21, #576]\n"
        "ldp q20, q21, [x21, #608]\n"
        "ldp q22, q23, [x21, #640]\n"
        "ldp q24, q25, [x21, #672]\n"
        "ldp q26, q27, [x21, #704]\n"
        "ldp q28, q29, [x21, #736]\n"
        "ldp q30, q31, [x21, #768]\n"
        "ldr w16, [x21, #800]\n"
        "msr nzcv, x16\n"
        "ldr x30, [x21, #256]\n"
        "ldr x29, [x21, #248]\n"
        "ldp x0,  x1,  [x21, #16]\n"
        "ldp x2,  x3,  [x21, #32]\n"
        "ldp x4,  x5,  [x21, #48]\n"
        "ldp x6,  x7,  [x21, #64]\n"
        "ldr x8,  [x21, #80]\n"
        "ldp x10, x11, [x21, #96]\n"
        "ldp x12, x13, [x21, #112]\n"
        "ldp x14, x15, [x21, #128]\n"
        "ldp x16, x17, [x21, #144]\n"
        "ldp x18, x19, [x21, #160]\n"
        "ldr x20, [x21, #176]\n"
        "ldp x22, x23, [x21, #192]\n"
        "ldp x24, x25, [x21, #208]\n"
        "ldp x26, x27, [x21, #224]\n"
        "ldr x28, [x21, #240]\n"
        "ldr x9, [x21, #264]\n"
        "mov sp, x9\n"
        "ldr x9, [x21, #272]\n"
        "ldr x21, [x21, #184]\n"
        "br x9\n"
        :
        : "r"(ctx)
        : "memory");

    __builtin_unreachable();
}

/* Dynarec builds: whether pc lies in Box64's translated code. */
extern int wine_nx_box64_is_translated_pc( ULONG_PTR pc ) __attribute__((weak));

static BOOL horizon_fex_exception( const ThreadExceptionDump *dump )
{
    return horizon_uses_fex() && ((const unsigned int *)dump)[3] == 0xfec0;
}

static void horizon_exception_context( const ThreadExceptionDump *dump, CONTEXT *context )
{
    const unsigned int *header = (const unsigned int *)dump;
    unsigned int i;

    memset( context, 0, sizeof(*context) );
    context->ContextFlags = CONTEXT_ARM64_FULL | CONTEXT_ARM64_X18;
    for (i = 0; i < 29; i++) context->X[i] = dump->cpu_gprs[i].x;
    context->Fp = dump->fp.x;
    context->Lr = dump->lr.x;
    context->Sp = dump->sp.x;
    context->Pc = dump->pc.x;
    context->Cpsr = dump->pstate;
    memcpy( context->V, dump->fpu_gprs, sizeof(context->V) );
    if (header[3] == 0xfec0)
    {
        context->Fpcr = header[1];
        context->Fpsr = header[2];
    }
}

/* Resume a handled fault: through x9 in translated code, through x17 elsewhere,
 * where the ARM64 ABI lets veneers clobber it. */
static void horizon_resume_exception( ThreadExceptionDump *ctx ) __attribute__((noreturn));

static void horizon_resume_exception( ThreadExceptionDump *ctx )
{
#ifdef WINE_NX_SWAP_POC
    if (wine_nx_fex_continue_context && ((const unsigned int *)ctx)[3] == 0xfec0)
#else
    if (horizon_fex_exception( ctx ))
#endif
    {
        CONTEXT context;
        horizon_exception_context( ctx, &context );
        wine_nx_fex_continue_context( &context );
    }
    if (wine_nx_box64_is_translated_pc && wine_nx_box64_is_translated_pc( ctx->pc.x ))
        horizon_restore_exception_context_x9( ctx );
    horizon_restore_exception_context( ctx );
}

/* The other half of the restore below: a context of this thread as it is here,
 * which continuing returns to. Windows takes one on the way into an APC so the
 * routine can say where to carry on, and wow64's NtContinue hands it back when
 * the program's 32-bit routine has run. Everything the restore puts back has to
 * be here, the callee-saved q registers included, or it would come back as
 * zeroes. Returns 0 when taken and 1 when continued, as setjmp does. */
extern int horizon_capture_context( CONTEXT *context );

C_ASSERT( offsetof(CONTEXT, ContextFlags) == 0x00 );
C_ASSERT( offsetof(CONTEXT, Cpsr) == 0x04 );
C_ASSERT( offsetof(CONTEXT, X0) == 0x08 );
C_ASSERT( offsetof(CONTEXT, Fp) == 0xf0 );
C_ASSERT( offsetof(CONTEXT, Lr) == 0xf8 );
C_ASSERT( offsetof(CONTEXT, Sp) == 0x100 );
C_ASSERT( offsetof(CONTEXT, Pc) == 0x108 );
C_ASSERT( offsetof(CONTEXT, V) == 0x110 );
C_ASSERT( offsetof(CONTEXT, Fpcr) == 0x310 );
C_ASSERT( offsetof(CONTEXT, Fpsr) == 0x314 );
C_ASSERT( CONTEXT_ARM64_FULL == 0x400007 );

__ASM_GLOBAL_FUNC( horizon_capture_context,
                   "stp x0,  x1,  [x0, #0x08]\n\t"
                   "stp x2,  x3,  [x0, #0x18]\n\t"
                   "stp x4,  x5,  [x0, #0x28]\n\t"
                   "stp x6,  x7,  [x0, #0x38]\n\t"
                   "stp x8,  x9,  [x0, #0x48]\n\t"
                   "stp x10, x11, [x0, #0x58]\n\t"
                   "stp x12, x13, [x0, #0x68]\n\t"
                   "stp x14, x15, [x0, #0x78]\n\t"
                   "stp x16, x17, [x0, #0x88]\n\t"
                   "stp x18, x19, [x0, #0x98]\n\t"
                   "stp x20, x21, [x0, #0xa8]\n\t"
                   "stp x22, x23, [x0, #0xb8]\n\t"
                   "stp x24, x25, [x0, #0xc8]\n\t"
                   "stp x26, x27, [x0, #0xd8]\n\t"
                   "stp x28, x29, [x0, #0xe8]\n\t"
                   "str x30,      [x0, #0xf8]\n\t"
                   "mov x1, sp\n\t"
                   "str x1,       [x0, #0x100]\n\t"
                   "adr x1, 1f\n\t"
                   "str x1,       [x0, #0x108]\n\t"
                   "stp q0,  q1,  [x0, #0x110]\n\t"
                   "stp q2,  q3,  [x0, #0x130]\n\t"
                   "stp q4,  q5,  [x0, #0x150]\n\t"
                   "stp q6,  q7,  [x0, #0x170]\n\t"
                   "stp q8,  q9,  [x0, #0x190]\n\t"
                   "stp q10, q11, [x0, #0x1b0]\n\t"
                   "stp q12, q13, [x0, #0x1d0]\n\t"
                   "stp q14, q15, [x0, #0x1f0]\n\t"
                   "stp q16, q17, [x0, #0x210]\n\t"
                   "stp q18, q19, [x0, #0x230]\n\t"
                   "stp q20, q21, [x0, #0x250]\n\t"
                   "stp q22, q23, [x0, #0x270]\n\t"
                   "stp q24, q25, [x0, #0x290]\n\t"
                   "stp q26, q27, [x0, #0x2b0]\n\t"
                   "stp q28, q29, [x0, #0x2d0]\n\t"
                   "stp q30, q31, [x0, #0x2f0]\n\t"
                   "mrs x1, nzcv\n\t"
                   "str w1,       [x0, #0x04]\n\t"
                   "mrs x1, fpcr\n\t"
                   "str w1,       [x0, #0x310]\n\t"
                   "mrs x1, fpsr\n\t"
                   "str w1,       [x0, #0x314]\n\t"
                   "mov w1, #1\n\t"
                   "str x1,       [x0, #0x08]\n\t"   /* x0 is 1 on the way back */
                   "mov w1, #7\n\t"
                   "movk w1, #0x40, lsl #16\n\t"
                   "str w1,       [x0]\n\t"           /* CONTEXT_ARM64_FULL */
                   "mov w0, #0\n\t"
                   "ret\n"
                   "1:\tmov w0, #1\n\t"
                   "ret" )

/* Cooperative ARM64 return to a native landing pad. The branch consumes
 * x17, so this must never be used to resume an interrupted translated block. */
void horizon_continue_native_context( const CONTEXT *context )
{
    ThreadExceptionDump dump = {0};
    unsigned int i;

    for (i = 0; i < 29; ++i) dump.cpu_gprs[i].x = context->X[i];
    /* Windows treats x18 separately from CONTEXT_FULL. Keep the active TEB
     * unless the caller explicitly supplies CONTEXT_ARM64_X18. */
    if (!(context->ContextFlags & (CONTEXT_ARM64_X18 & ~CONTEXT_ARM64)))
        dump.cpu_gprs[18].x = (uintptr_t)NtCurrentTeb();
    dump.fp.x = context->Fp;
    dump.lr.x = context->Lr;
    dump.sp.x = context->Sp;
    dump.pc.x = context->Pc;
    dump.pstate = context->Cpsr;
    memcpy( dump.fpu_gprs, context->V, sizeof(context->V) );
    __asm__ volatile( "msr fpcr, %0\nmsr fpsr, %1"
                      : : "r"((uint64_t)context->Fpcr), "r"((uint64_t)context->Fpsr) : "memory" );
    horizon_restore_exception_context( &dump );
}

void horizon_continue_context( const CONTEXT *context )
{
    /* ARM64EC cooperative continuations target native code or the emulation
     * dispatcher (signal_set_full_context put guest registers on the stack).
     * Resume them directly on Switch 2, including RtlUnwindEx landing pads.
     * A synthetic fault here can terminate a handled RPC exception. Actual
     * interrupted JIT blocks use horizon_resume_exception instead. */
    if (horizon_uses_fex()
#ifdef __SWITCH2__
        && !is_arm64ec() && context->Pc != (ULONG_PTR)pLdrInitializeThunk &&
        context->Pc != (ULONG_PTR)pRtlUserThreadStart
#endif
       )
    {
        CONTEXT resume = *context;
        if (!(context->ContextFlags & (CONTEXT_ARM64_X18 & ~CONTEXT_ARM64)))
            resume.X18 = (ULONG_PTR)NtCurrentTeb();
        wine_nx_fex_continue_context( &resume );
    }

    horizon_continue_native_context( context );
}
#endif

/* __nx_exception_stack / __nx_exception_stack_size are provided by each
 * executable's top-level source (runtime.c, the smoke main.c files, etc.).
 * We deliberately do NOT define them here to avoid multiple-definition link
 * errors. */

static ULONG_PTR cached_affinity_mask;
static LONG next_core_index;
static pthread_mutex_t mapping_mutex = PTHREAD_MUTEX_INITIALIZER;

#define HORIZON_PIPE_BUFFER_SIZE 0x10000

struct horizon_pipe
{
    pthread_mutex_t mutex;
    pthread_cond_t can_read;
    pthread_cond_t can_write;
    unsigned int refs;
    int read_open;
    int write_open;
    size_t head;
    size_t tail;
    size_t used;
    unsigned int duplex, messages, message_left;
    unsigned int read_waiters;  /* threads waiting in can_read, so only they are signaled */
    unsigned int write_waiters; /* threads waiting in can_write */
    unsigned int client_cores;  /* request pipes: the cores their client thread is pinned to */
    /* Request pipes: the connection whose server thread left while the client
     * was quiet. The next request, or the client closing the pipe, starts one again. */
    struct horizon_server_connection *parked;
    unsigned char buffer[HORIZON_PIPE_BUFFER_SIZE];
};

struct horizon_pipe_file
{
    struct horizon_pipe *pipe;
    struct horizon_pipe *outgoing; /* duplex only, pipe is the incoming channel */
    int write_end;
};

struct horizon_fd_message
{
    int fd;
    unsigned int handle;
    /* Whose descriptor this is: the request pipe of the client thread that
     * sent it, which is also the pipe its connection thread reads. NULL when
     * the sender has none yet, and for descriptors going to clients, which
     * are told apart by their handle. */
    const void *owner;
    struct horizon_fd_message *next;
};

struct horizon_fd_queue
{
    pthread_mutex_t mutex;
    pthread_cond_t cond;
    struct horizon_fd_message *head;
    struct horizon_fd_message *tail;
};

#define HORIZON_SERVER_FIXED_MESSAGE_SIZE 64
_Static_assert( sizeof(struct request_max_size) == HORIZON_SERVER_FIXED_MESSAGE_SIZE, "Wine server frame" );
#define HORIZON_STATUS_SUCCESS 0
#define HORIZON_STATUS_OBJECT_NAME_EXISTS 0x40000000u
#define HORIZON_STATUS_KERNEL_APC 0x00000100u
#define HORIZON_STATUS_ALERTED 0x00000101u
#define HORIZON_STATUS_USER_APC 0x000000c0u
#define HORIZON_STATUS_TIMEOUT 0x00000102u
#define HORIZON_STATUS_PENDING 0x00000103u
#define HORIZON_STATUS_FILE_LOCK_CONFLICT 0xc0000054u
#define HORIZON_STATUS_NOT_LOCKED 0xc000002au
#define HORIZON_STATUS_INVALID_DEVICE_REQUEST 0xc0000010u
#define HORIZON_STATUS_UNSUCCESSFUL 0xc0000001u
#define HORIZON_STATUS_PROCESS_IS_TERMINATING 0xc000010au
#define HORIZON_STATUS_BUFFER_OVERFLOW 0x80000005u
#define HORIZON_STATUS_BUFFER_TOO_SMALL 0xc0000023u
#define HORIZON_STATUS_DEVICE_NOT_READY 0xc00000a3u
#define HORIZON_STATUS_IO_TIMEOUT 0xc00000b5u
#define HORIZON_STATUS_NOT_SUPPORTED 0xc00000bbu
#define HORIZON_STATUS_DEVICE_BUSY 0x80000011u
#define HORIZON_STATUS_NETWORK_BUSY 0xc00000bfu
#define HORIZON_STATUS_INVALID_CONNECTION 0xc0000140u
#define HORIZON_STATUS_CONNECTION_RESET 0xc000020du
#define HORIZON_STATUS_CONNECTION_ABORTED 0xc0000241u
#define HORIZON_STATUS_CONNECTION_REFUSED 0xc0000236u
#define HORIZON_STATUS_CONNECTION_ACTIVE 0xc000023bu
#define HORIZON_STATUS_NETWORK_UNREACHABLE 0xc000023cu
#define HORIZON_STATUS_HOST_UNREACHABLE 0xc000023du
#define HORIZON_STATUS_ADDRESS_ALREADY_ASSOCIATED 0xc0000238u
#define HORIZON_STATUS_INVALID_ADDRESS_COMPONENT 0xc0000207u
#define HORIZON_STATUS_SHARING_VIOLATION 0xc0000043u
#define HORIZON_STATUS_INSTANCE_NOT_AVAILABLE 0xc00000abu
#define HORIZON_STATUS_PIPE_NOT_AVAILABLE 0xc00000acu
#define HORIZON_STATUS_PIPE_DISCONNECTED 0xc00000b0u
#define HORIZON_STATUS_PIPE_CONNECTED    0xc00000b2u
#define HORIZON_STATUS_PIPE_BROKEN       0xc000014bu
#define HORIZON_FSCTL_PIPE_GET_CONNECTION_ATTRIBUTE 0x00110030u
#define HORIZON_FSCTL_PIPE_PEEK          0x0011400cu
#define HORIZON_FSCTL_PIPE_LISTEN        0x00110008u
#define HORIZON_STATUS_NOT_IMPLEMENTED 0xc0000002u
#define HORIZON_STATUS_INVALID_HANDLE 0xc0000008u
#define HORIZON_STATUS_NOT_MAPPED_VIEW 0xc0000019u
#define HORIZON_STATUS_NOT_SAME_DEVICE 0xc00000d4u
#define HORIZON_STATUS_INVALID_PARAMETER 0xc000000du
#define HORIZON_STATUS_INVALID_IMAGE_FORMAT 0xc000007bu
#define HORIZON_STATUS_NO_SUCH_FILE 0xc000000fu
#define HORIZON_STATUS_ACCESS_DENIED 0xc0000022u
#define HORIZON_STATUS_NO_MEMORY 0xc0000017u
#define HORIZON_STATUS_OBJECT_TYPE_MISMATCH 0xc0000024u
#define HORIZON_STATUS_ACCESS_VIOLATION 0xc0000005u
#define HORIZON_STATUS_OBJECT_NAME_NOT_FOUND 0xc0000034u
#define HORIZON_STATUS_OBJECT_NAME_COLLISION 0xc0000035u
#define HORIZON_STATUS_FILE_IS_A_DIRECTORY 0xc00000bau
#define HORIZON_STATUS_DIRECTORY_NOT_EMPTY 0xc0000101u
#define HORIZON_ERROR_INVALID_WINDOW_HANDLE 0xc0010578u
#define HORIZON_STATUS_OBJECT_PATH_SYNTAX_BAD 0xc000003bu
#define HORIZON_STATUS_OBJECT_PATH_NOT_FOUND 0xc000003au
#define HORIZON_STATUS_MUTANT_NOT_OWNED 0xc0000046u
#define HORIZON_STATUS_SEMAPHORE_LIMIT_EXCEEDED 0xc0000047u
#define HORIZON_STATUS_BAD_DEVICE_TYPE 0xc00000cbu
#define HORIZON_STATUS_TOO_MANY_OPENED_FILES 0xc000011fu
#define HORIZON_STATUS_INFO_LENGTH_MISMATCH 0xc0000004u
#define HORIZON_STATUS_NO_MORE_FILES 0x80000006u
#define HORIZON_STATUS_NO_MORE_ENTRIES 0x8000001au
#define HORIZON_STATUS_NOT_SAME_OBJECT 0xc00001acu
#define HORIZON_STATUS_INVALID_CID 0xc000000bu
#define HORIZON_STATUS_ABANDONED_WAIT_0 0x00000080u
#define HORIZON_CURRENT_THREAD_HANDLE 0xfffffffeu
#define HORIZON_CURRENT_PROCESS_HANDLE 0xffffffffu
#define HORIZON_PROCESS_ALL_ACCESS 0x001fffffu
#define HORIZON_PROCESS_QUERY_LIMITED_INFORMATION 0x1000u
#define HORIZON_THREAD_CREATE_SUSPENDED 0x00000001u
#define HORIZON_SET_THREAD_INFO_PRIORITY 0x01u
#define HORIZON_SET_THREAD_INFO_BASE_PRIORITY 0x02u
#define HORIZON_SET_THREAD_INFO_AFFINITY 0x04u
#define HORIZON_SET_THREAD_INFO_ENTRYPOINT 0x10u
#define HORIZON_IMAGE_FILE_MACHINE_ARM64 0xaa64
#define HORIZON_IMAGE_FILE_MACHINE_AMD64 0x8664
#define HORIZON_IMAGE_FILE_MACHINE_I386 0x014c
static unsigned short horizon_process_machine = HORIZON_IMAGE_FILE_MACHINE_ARM64;
unsigned int horizon_set_process_machine( unsigned short machine )
{
    if (machine != HORIZON_IMAGE_FILE_MACHINE_ARM64 &&
        machine != HORIZON_IMAGE_FILE_MACHINE_AMD64 &&
        machine != HORIZON_IMAGE_FILE_MACHINE_I386)
        return 0xc000007b; /* STATUS_INVALID_IMAGE_FORMAT */
    horizon_process_machine = machine;
    return 0;
}

#define HORIZON_SEC_IMAGE 0x01000000u
#define HORIZON_SECTION_MAP_WRITE 0x0002u
#define HORIZON_SECTION_MAP_READ 0x0004u
#define HORIZON_FILE_DIRECTORY_FILE 0x00000001u
#define HORIZON_FILE_NON_DIRECTORY_FILE 0x00000040u
#define HORIZON_APC_RESULT_SIZE 40
#define HORIZON_FD_TYPE_FILE 1
#define HORIZON_FD_TYPE_DIR 2
#define HORIZON_FD_TYPE_SOCKET 3
#define HORIZON_FD_TYPE_CHAR 5
#define HORIZON_FIRST_USER_HANDLE 0x0020
#define HORIZON_LAST_USER_HANDLE 0xffef
#define HORIZON_MAX_USER_HANDLES ((HORIZON_LAST_USER_HANDLE - HORIZON_FIRST_USER_HANDLE + 1) >> 1)
#define HORIZON_SESSION_MAPPING_SIZE 0x200000
#define HORIZON_DESKTOP_ATOM 32769
#define HORIZON_NTUSER_OBJ_WINDOW 0x01
#define HORIZON_NTUSER_DPI_PER_MONITOR_AWARE 0x12
#define HORIZON_SET_USER_OBJECT_SET_FLAGS 1
#define HORIZON_WSF_VISIBLE 1
#define HORIZON_GWL_EXSTYLE (-20)
#define HORIZON_GWL_STYLE (-16)
#define HORIZON_GWLP_ID (-12)
#define HORIZON_GWLP_HINSTANCE (-6)
#define HORIZON_GWLP_WNDPROC (-4)
#define HORIZON_GWLP_USERDATA (-21)
#define HORIZON_GCL_STYLE (-26)
#define HORIZON_GCL_CBWNDEXTRA (-18)
#define HORIZON_GCLP_HMODULE (-16)
#define HORIZON_GCLP_WNDPROC (-24)
#define HORIZON_GCLP_HCURSOR (-12)
#define HORIZON_GCLP_HBRBACKGROUND (-10)
#define HORIZON_GCLP_HICON (-14)
#define HORIZON_GCLP_HICONSM (-34)
#define HORIZON_GCLP_MENUNAME (-8)
#define HORIZON_NTUSER_WNDPROC_DIALOG 10
#define HORIZON_NTUSER_WNDPROC_MDICLIENT 13
#define HORIZON_NTUSER_NB_PROCS 17
#define HORIZON_WS_VISIBLE 0x10000000u
#define HORIZON_WS_DISABLED 0x08000000u
#define HORIZON_DCX_WINDOW 0x00000001u
#define HORIZON_SWP_NOREDRAW 0x0008
#define HORIZON_SWP_SHOWWINDOW 0x0040
#define HORIZON_SWP_HIDEWINDOW 0x0080
#define HORIZON_SWP_NOZORDER 0x0004
#define HORIZON_WS_EX_TOPMOST 0x00000008u
#define HORIZON_WS_EX_TRANSPARENT 0x00000020u
#define HORIZON_WS_EX_LAYERED 0x00080000u
#define HORIZON_WS_EX_LAYOUTRTL 0x00400000u
#define HORIZON_LWA_ALPHA 0x00000002u
#define HORIZON_SET_WINPOS_PAINT_SURFACE 0x01
#define HORIZON_COORDS_CLIENT 0
#define HORIZON_COORDS_WINDOW 1
#define HORIZON_COORDS_PARENT 2
#define HORIZON_COORDS_SCREEN 3
#define HORIZON_RDW_INVALIDATE 0x0001
#define HORIZON_RDW_INTERNALPAINT 0x0002
#define HORIZON_RDW_ERASE 0x0004
#define HORIZON_RDW_VALIDATE 0x0008
#define HORIZON_RDW_NOINTERNALPAINT 0x0010
#define HORIZON_RDW_NOCHILDREN 0x0040
#define HORIZON_RDW_ALLCHILDREN 0x0080
#define HORIZON_RDW_FRAME 0x0400
#define HORIZON_UPDATE_NONCLIENT 0x001
#define HORIZON_UPDATE_ERASE 0x002
#define HORIZON_UPDATE_PAINT 0x004
#define HORIZON_UPDATE_INTERNALPAINT 0x008
#define HORIZON_UPDATE_ALLCHILDREN 0x010
#define HORIZON_UPDATE_NOCHILDREN 0x020
#define HORIZON_UPDATE_NOREGION 0x040
#define HORIZON_WS_MINIMIZE 0x20000000u
#define HORIZON_WS_CLIPCHILDREN 0x02000000u
#define HORIZON_WM_PAINT 0x000f
#define HORIZON_WM_MOUSEMOVE 0x0200
#define HORIZON_WM_LBUTTONDOWN 0x0201
#define HORIZON_WM_LBUTTONUP 0x0202
#define HORIZON_WM_LBUTTONDBLCLK 0x0203
#define HORIZON_WM_NCLBUTTONDBLCLK 0x00a3
#define HORIZON_WM_RBUTTONDOWN 0x0204
#define HORIZON_WM_RBUTTONUP 0x0205
#define HORIZON_WM_NCMOUSEFIRST 0x00a0
#define HORIZON_WM_MOUSEFIRST 0x0200
#define HORIZON_MK_LBUTTON 0x0001
#define HORIZON_MK_RBUTTON 0x0002
#define HORIZON_VK_LBUTTON 0x01
#define HORIZON_VK_RBUTTON 0x02
#define HORIZON_MSG_POSTED 6
#define HORIZON_MSG_HARDWARE 7
#define HORIZON_PM_REMOVE 0x0001
#define HORIZON_QS_POSTMESSAGE 0x0008
#define HORIZON_QS_TIMER 0x0010
#define HORIZON_QS_ALLINPUT 0x04ff
#define HORIZON_INPUT_MOUSE 0
#define HORIZON_IMDT_MOUSE 0x02
#define HORIZON_IMO_HARDWARE 0x01
#define HORIZON_INPUT_KEYBOARD 1
#define HORIZON_IMDT_KEYBOARD 0x01
#define HORIZON_WM_INPUT 0x00ff
#define HORIZON_RIM_INPUT 0
/* The MOUSEEVENTF_* a hardware message carries are in horizon_mouse.h. */
#define HORIZON_SET_CARET_POS 0x01
#define HORIZON_SET_CARET_HIDE 0x02
#define HORIZON_SET_CARET_STATE 0x04
#define HORIZON_CARET_STATE_OFF 0
#define HORIZON_CARET_STATE_ON 1
#define HORIZON_CARET_STATE_TOGGLE 2
#define HORIZON_CARET_STATE_ON_IF_MOVED 3
#define HORIZON_CAPTURE_MENU 0x01
#define HORIZON_CAPTURE_MOVESIZE 0x02
#define HORIZON_SET_CURSOR_HANDLE 0x01
#define HORIZON_SET_CURSOR_COUNT 0x02
#define HORIZON_SET_CURSOR_POS 0x04
#define HORIZON_SET_CURSOR_CLIP 0x08
#define HORIZON_SET_CURSOR_NOCLIP 0x10

#ifndef FILE_READ_DATA
#define FILE_READ_DATA 0x0001
#endif
#ifndef FILE_WRITE_DATA
#define FILE_WRITE_DATA 0x0002
#endif
#ifndef FILE_APPEND_DATA
#define FILE_APPEND_DATA 0x0004
#endif
#ifndef FILE_SUPERSEDE
#define FILE_SUPERSEDE 0
#define FILE_OPEN 1
#define FILE_CREATE 2
#define FILE_OPEN_IF 3
#define FILE_OVERWRITE 4
#define FILE_OVERWRITE_IF 5
#endif

/* Keep the local select adapter tied to Wine's wire opcodes. */
#define HORIZON_SELECT_NONE SELECT_NONE
#define HORIZON_SELECT_WAIT SELECT_WAIT
#define HORIZON_SELECT_WAIT_ALL SELECT_WAIT_ALL
#define HORIZON_SELECT_SIGNAL_AND_WAIT SELECT_SIGNAL_AND_WAIT
#define HORIZON_SELECT_KEYED_EVENT_WAIT SELECT_KEYED_EVENT_WAIT
#define HORIZON_SELECT_KEYED_EVENT_RELEASE SELECT_KEYED_EVENT_RELEASE

enum horizon_server_object_type
{
    HORIZON_SERVER_OBJECT_RESERVE = 1,
    HORIZON_SERVER_OBJECT_REG_KEY,
    HORIZON_SERVER_OBJECT_EVENT,
    HORIZON_SERVER_OBJECT_KEYED_EVENT,
    HORIZON_SERVER_OBJECT_MUTEX,
    HORIZON_SERVER_OBJECT_SEMAPHORE,
    HORIZON_SERVER_OBJECT_TIMER,
    HORIZON_SERVER_OBJECT_FILE,
    HORIZON_SERVER_OBJECT_MAPPING,
    HORIZON_SERVER_OBJECT_PROCESS,
    HORIZON_SERVER_OBJECT_THREAD,
    HORIZON_SERVER_OBJECT_SOCK,
    HORIZON_SERVER_OBJECT_WINSTATION,
    HORIZON_SERVER_OBJECT_DESKTOP,
    HORIZON_SERVER_OBJECT_MSG_QUEUE,
    HORIZON_SERVER_OBJECT_DIRECTORY,
    HORIZON_SERVER_OBJECT_COMPLETION,
    HORIZON_SERVER_OBJECT_COMPLETION_WAIT,
    HORIZON_SERVER_OBJECT_NAMED_PIPE,
    HORIZON_SERVER_OBJECT_NSI,
    HORIZON_SERVER_OBJECT_TOKEN,
    HORIZON_SERVER_OBJECT_SYMLINK,
    HORIZON_SERVER_OBJECT_IO_RESERVE
};

/* Wire types come from wine/server_protocol.h. */
#include "horizon_completion.h"

C_ASSERT( offsetof(struct get_thread_context_request, handle) == 12 );
C_ASSERT( offsetof(struct get_thread_context_request, context) == 16 );
C_ASSERT( offsetof(struct get_thread_context_request, machine) == 28 );
C_ASSERT( sizeof(struct get_thread_context_request) == 32 );
C_ASSERT( sizeof(struct get_thread_context_reply) == 16 );
C_ASSERT( offsetof(struct set_thread_context_request, handle) == 12 );
C_ASSERT( sizeof(struct set_thread_context_request) == 24 );
C_ASSERT( sizeof(struct set_thread_context_reply) == 16 );

/* The wait is alertable: a user APC waiting for this thread runs instead. */
#define HORIZON_SELECT_ALERTABLE SELECT_ALERTABLE

struct horizon_object_name
{
    unsigned int rootdir, attributes, global_name, access;
    const unsigned char *name;
    unsigned int name_len;
};

C_ASSERT( offsetof(struct create_named_pipe_request, access) == 12 );
C_ASSERT( offsetof(struct create_named_pipe_request, timeout) == 40 );
C_ASSERT( offsetof(struct create_named_pipe_request, flags) == 48 );
C_ASSERT( sizeof(struct create_named_pipe_request) == 56 );
C_ASSERT( sizeof(struct create_named_pipe_reply) == 16 );
C_ASSERT( offsetof(struct set_named_pipe_info_request, handle) == 12 );
C_ASSERT( sizeof(struct set_named_pipe_info_request) == 24 );

#define HORIZON_NAMED_PIPE_MESSAGE_STREAM_WRITE 0x0001
#define HORIZON_NAMED_PIPE_MESSAGE_STREAM_READ  0x0002
#define HORIZON_NAMED_PIPE_NONBLOCKING_MODE     0x0004
#define HORIZON_NAMED_PIPE_SERVER_END           0x8000

#include "horizon_async.h"
#include "horizon_sockaddr.h"

/* The wire layouts these are read from are server_protocol.h's. */
typedef char horizon_recv_socket_async_offset[
    offsetof( struct recv_socket_request, async ) == 16 ? 1 : -1];
typedef char horizon_send_socket_async_offset[
    offsetof( struct send_socket_request, async ) == 16 ? 1 : -1];
typedef char horizon_ioctl_async_offset[offsetof( struct ioctl_request, async ) == 16 ? 1 : -1];
typedef char horizon_get_async_result_user_offset[
    offsetof( struct get_async_result_request, user_arg ) == 16 ? 1 : -1];
typedef char horizon_cancel_async_iosb_offset[
    offsetof( struct cancel_async_request, iosb ) == 16 ? 1 : -1];
typedef char horizon_set_async_direct_result_status_offset[
    offsetof( struct set_async_direct_result_request, status ) == 24 ? 1 : -1];

/* The operations on sockets that wait, and the system APCs that run them. */
static struct horizon_async_list horizon_asyncs;
static unsigned int horizon_async_apc_ids;

#define HORIZON_APC_USER      1
#define HORIZON_APC_ASYNC_IO  2
#define HORIZON_APC_CALL_SIZE 64  /* union apc_call */
#define HORIZON_STATUS_NOT_FOUND 0xc0000225u
#define HORIZON_NT_ERROR(status) (((status) >> 30) == 3)
/* How long, in performance-counter ticks, a ready operation waits for the
 * thread that started it before any waiting thread may run it. */
#define HORIZON_ASYNC_STALE 200000ULL  /* 20 ms */

struct horizon_server_connection;
static struct horizon_async *horizon_server_async_create_locked( struct horizon_server_connection *connection,
                                                                 const struct async_data *data,
                                                                 int direction, int kind );
static void horizon_server_async_free_locked( struct horizon_async *async );
static void horizon_async_finish_locked( struct horizon_async *async, unsigned int status,
                                         unsigned long long total );
static unsigned long long horizon_async_now(void);
static void horizon_report_async( const char *what, const struct horizon_async *async, unsigned int status );
static void horizon_sock_poller_start(void);
/* The client's cached copy of a socket's fd, which accepting into the socket
 * replaces (server.c). */
extern void horizon_client_forget_fd( unsigned int handle );

/* Wine's server_protocol.h layouts. */
_Static_assert( offsetof(struct get_mapping_committed_range_request, offset) == 24,
                "get_mapping_committed_range_request layout" );
_Static_assert( offsetof(struct get_mapping_committed_range_reply, committed) == 16,
                "get_mapping_committed_range_reply layout" );
_Static_assert( offsetof(struct add_mapping_committed_range_request, size) == 32,
                "add_mapping_committed_range_request layout" );
_Static_assert( offsetof(struct is_same_mapping_request, base1) == 16,
                "is_same_mapping_request layout" );
_Static_assert( sizeof(struct is_same_mapping_request) == 32,
                "is_same_mapping_request size" );

static unsigned int horizon_server_errno_status( int error );
struct horizon_server_object;
#include "horizon_pe_image.h"

C_ASSERT( sizeof(struct get_window_text_request) == 16 );
C_ASSERT( sizeof(struct get_window_text_reply) == 16 );
C_ASSERT( sizeof(struct set_window_text_request) == 16 );
C_ASSERT( sizeof(struct get_windows_offset_request) == 24 );
C_ASSERT( sizeof(struct get_windows_offset_reply) == 24 );
C_ASSERT( sizeof(struct get_window_region_request) == 24 );
C_ASSERT( sizeof(struct get_window_region_reply) == 32 );
C_ASSERT( sizeof(struct set_window_region_request) == 24 );
C_ASSERT( sizeof(struct get_window_layered_info_request) == 16 );
C_ASSERT( sizeof(struct get_window_layered_info_reply) == 24 );
C_ASSERT( sizeof(struct set_window_layered_info_request) == 32 );

/* Use Wine's member types. The wire payload may contain fewer handles
 * than the fixed capacity of select_op.wait. Check size before access. */
typedef __typeof__(((union select_op *)0)->wait) horizon_select_wait_op;
typedef __typeof__(((union select_op *)0)->signal_and_wait) horizon_select_signal_and_wait_op;

struct horizon_user_class
{
    int local;
    unsigned int fnid;
    unsigned int ansi;
    unsigned int atom;
    unsigned int base_atom;
    unsigned int style;
    unsigned long long instance;
    unsigned long long client_ptr;
    int cls_extra;
    int win_extra;
    unsigned int name_len;
    unsigned char *name;
    struct obj_locator locator;
    struct horizon_user_class *next;
};

struct horizon_window_property
{
    unsigned short atom;
    unsigned int string;
    unsigned long long data;
    struct horizon_window_property *next;
};

struct horizon_input_message
{
    unsigned int id;
    unsigned int tid;
    unsigned int win;
    unsigned int msg;
    unsigned long long wparam;
    unsigned long long lparam;
    int x;
    int y;
    unsigned int time;
    unsigned long long info;
    unsigned int device;             /* HORIZON_IMDT_*; 0 is the mouse */
    unsigned int data_flags;         /* hardware_msg_data.flags */
    int raw_keyboard;                /* WM_INPUT, carrying raw */
    struct horizon_raw_keyboard raw;
    int raw_mouse;                   /* WM_INPUT, carrying raw_m */
    struct horizon_raw_mouse raw_m;
    struct horizon_input_message *next;
};

struct horizon_user_window
{
    unsigned int handle;
    unsigned int parent;
    unsigned int owner;
    unsigned int pid;
    unsigned int tid;
    unsigned int atom;
    unsigned int style;
    unsigned int ex_style;
    unsigned int is_unicode;
    unsigned int id;
    unsigned int monitor_dpi;
    unsigned long long instance;
    unsigned long long user_data;
    unsigned int last_active;
    unsigned int desktop_handle;
    struct rectangle window_rect;
    struct rectangle client_rect;
    struct rectangle visible_rect;
    struct rectangle surface_rect;
    struct rectangle update_rect;
    unsigned int paint_flags;
    unsigned int has_update_rect;
    unsigned int has_internal_paint;
    unsigned int needs_erase;
    unsigned int needs_nonclient;
    unsigned int color_key;
    unsigned int alpha;
    unsigned int layered_flags;
    unsigned int is_layered;
    unsigned short *text;
    unsigned int text_len;
    struct rectangle *win_region;
    unsigned int win_region_count;
    struct horizon_user_class *class;
    struct horizon_window_property *properties;
    struct obj_locator locator;
    struct horizon_user_window *next;
};

struct horizon_session_view
{
    unsigned long long base;
    unsigned long long offset;
    unsigned long long size;
    struct horizon_session_view *next;
};

#include "horizon_wine_server.h"

struct horizon_sync_link
{
    struct horizon_server_object *object;
    struct horizon_server_object *source;
};

struct horizon_server_connection
{
    struct process *owner;
    int request_fd;
    int reply_fd;
    int wait_fd;
    unsigned int pid;
    unsigned int tid;
    /* Thread object of the client; the connection holds one reference until
     * the client's request pipe closes, which is when the thread terminates. */
    struct horizon_server_object *thread;
    /* The client's request pipe, and the cores this thread last followed it to. */
    struct horizon_pipe *request_pipe;
    unsigned int core_mask;
#ifdef __SWITCH2__
    u64 parked_at, resumed_at;
#endif
    /* The completion wait object remove_completion gave this client (one
     * reference) and the handle the client selects on; server/completion.c
     * keeps both in the thread. */
    struct horizon_server_object *completion_wait;
    unsigned int completion_wait_handle;
    void *direct_reply;
    void *direct_data;
    const void *direct_contexts;
    size_t direct_size;
};

struct horizon_sync_waiter
{
    struct thread *wine_thread;
    struct horizon_sync_waiter *next, **prev;
    struct horizon_server_connection *connection;
    const struct select_request *request;
    const unsigned char *data;
    unsigned int data_size, count, status;
    int queued, notified, completed;
#ifdef NX_WAIT_TRACE
    struct nx_wait_edge edge;
#endif
    pthread_cond_t cond;
    struct horizon_sync_link *links;
};

/* An apc_call is a few dozen bytes; anything larger is not one. */
#define HORIZON_USER_APC_MAX 512

/* A user APC a thread has been given and has not yet waited alertably for:
 * ReadFileEx's completion routine, QueueUserAPC's function. The call is the
 * client's own apc_call, kept as it arrived and handed back untouched, so the
 * server needs to know nothing of its shape. */
struct horizon_user_apc
{
    struct horizon_user_apc *next;
    unsigned int size;
    unsigned char call[1];
};

struct horizon_server_object
{
    /* These Wine sync objects already start with the object header. Keep
     * the header, wait list and reference counts in one allocation. */
    union
    {
        struct object wine;
        struct event_sync event;
        struct semaphore_sync semaphore;
        struct mutex_sync mutex;
        /* Both direct calls and pipe requests refer to this same owner. */
        struct { struct object thread_header; struct thread sync_thread; };
    };
    unsigned int id;
    int type;
    struct process *process; /* only for HORIZON_SERVER_OBJECT_PROCESS */
#ifdef __SWITCH2__
    unsigned int event_creator, event_setter, event_resetter, event_sets, event_resets;
#endif
    unsigned int monitor_serial;
    int manual_reset; /* timers */
    int signaled;     /* timers and message queues */
    struct horizon_thread_state thread;
    union
    {
        struct horizon_server_object *thread_next;
        struct horizon_server_object *timer_next;
    };
#ifndef HORIZON_STANDALONE_SYNTAX
    struct context_data *thread_contexts;
#endif
    unsigned int thread_context_count;
    int thread_context_valid;
    unsigned int context_readers; /* temporary stops, independent of SuspendThread */
    struct horizon_user_apc *apc_first, *apc_last;
    unsigned int rootdir, global_name;
    unsigned int name_len;
    unsigned char *name;
    long long timer_when;
    unsigned int timer_period;
    int file_fd;
    int file_peer_fd;
    char *file_name;
    unsigned int file_access;
    unsigned int file_options;
    int file_delete;                /* FileDispositionInformation asked for deletion at last close */
    unsigned int file_sharing;      /* FILE_SHARE_* it was opened with, when file_shared */
    int file_shared;                /* opened by create_file, whose sharing mode is known */
    int file_is_dir;
    unsigned int pipe_flags, pipe_maxinstances, pipe_client_pid, pipe_server_pid;
    unsigned int dir_enum_index;
    int dir_queried;                /* a directory query has run on this handle */
    char *dir_mask;
#ifdef __SWITCH2__
    DIR *dir_cursor;
#endif
    int sock_nonblocking;
    int sock_bound;                 /* bind() succeeded; Windows fails a second bind */
    int sock_family;                /* what the program asked for: WS AF_INET, or AF_INET6 on IPv4 */
    int sock_type, sock_protocol;
    int sock_v6only;                /* IPV6_V6ONLY: an IPv6 socket does not reach ::ffff:a.b.c.d */
    struct horizon_server_object *sock_event; /* event signaled by the poller (WSAEventSelect) */
    int sock_event_mask;            /* AFD_POLL_* bits the app asked for */
    int sock_pending_events;        /* accumulated AFD_POLL_* bits not yet fetched */
    int sock_connect_status;        /* NTSTATUS for AFD_POLL_CONNECT_ERR */
    int sock_err_ticks;             /* consecutive poller ticks with SO_ERROR set */
    unsigned int sock_rcvtimeo, sock_sndtimeo; /* SO_RCVTIMEO and SO_SNDTIMEO, in ms, as given */
    unsigned int mapping_flags;
    unsigned int mapping_access;
    unsigned int mapping_file_access;
    unsigned long long mapping_size;
    int mapping_has_image;
    int mapping_is_session;
    struct mapping pe;
    unsigned int user_flags;
    unsigned int desktop_top_window;
    unsigned int desktop_msg_window;
    struct obj_locator desktop_locator;
    struct horizon_reg_key *reg_key;
    int std_stream;                 /* 1 stdout, 2 stderr: writes are echoed to the log */
    unsigned int queue_tid;         /* message queue object: its thread, 0 once the thread ended */
    int directory;                  /* directory object: enum horizon_object_dir */
    const char *link_target;        /* immutable NT name from the DOS link table */
    struct horizon_completion_queue completion; /* completion port: queued messages */
    int completion_closed;          /* completion port: its last handle was closed */
    struct horizon_server_object *wait_port; /* completion wait: the port it waits on, referenced */
    struct horizon_completion_msg wait_msg;  /* completion wait: the message the wait took */
    int wait_has_msg;
    struct horizon_server_object *file_completion; /* file: the port its I/O results go to, referenced */
    unsigned long long file_completion_key;
    unsigned int file_completion_flags;  /* FILE_SKIP_* */
    struct horizon_memfile *mapping_memfile; /* mapping: a section with no file, kept by file_fd */
};

struct horizon_server_handle_entry
{
    unsigned int handle;
    unsigned int access;
    struct horizon_server_object *object;
    struct horizon_server_handle_entry *next;
    struct horizon_server_handle_entry **pprev;     /* what points at it in horizon_server_handles */
};

static struct horizon_reg horizon_registry;

static pthread_mutex_t horizon_server_objects_mutex = PTHREAD_MUTEX_INITIALIZER;
/* Pending selects and thread start gates sleep here, releasing the object lock;
 * each change that can signal an object wakes them. */
static pthread_cond_t horizon_server_objects_cond = PTHREAD_COND_INITIALIZER;
static unsigned int horizon_server_sleepers;  /* guarded by horizon_server_objects_mutex */
static struct horizon_sync_waiter *horizon_sync_waiters;
static void horizon_sync_notify_object_locked( struct horizon_server_object *object, int satisfy );
static void horizon_sync_notify_async_locked(void);

static void horizon_sync_notify_legacy_locked(void)
{
    if (!horizon_server_sleepers) return;
    pthread_cond_broadcast( &horizon_server_objects_cond );
}

static void horizon_sync_notify_locked( struct horizon_sync_waiter *waiter )
{
    if (waiter->notified) return;
    waiter->notified = 1;
    pthread_cond_signal( &waiter->cond );
}

static void horizon_server_sync_lock( const struct horizon_server_connection *connection )
{
    if (!connection->direct_reply) pthread_mutex_lock( &horizon_server_objects_mutex );
}

/* Longest sleep between rechecks, a safety net for changes nothing wakes (100ns). */
#define HORIZON_SERVER_WAIT_SLICE    200000LL
/* Legacy message and timer waits recheck every millisecond (100ns units). */
#define HORIZON_SERVER_POLL_INTERVAL 10000LL

/* Called with horizon_server_objects_mutex held after an object may have become
 * signaled or a suspended thread may start. */
static void horizon_server_signal_changed_locked(void)
{
    struct horizon_sync_waiter *waiter;

    horizon_sync_notify_legacy_locked();
    for (waiter = horizon_sync_waiters; waiter; waiter = waiter->next) horizon_sync_notify_locked( waiter );
}

#ifdef __SWITCH2__
/* NtTerminateProcess can be issued by the worker the main thread is
 * waiting for. That worker parks instead of signalling its thread object.
 * Publish the irreversible exit even if the wake races the object lock.
 * Manual quit may be cancelled and must not set this flag. */
static int horizon_process_ending;
void horizon_wake_shutdown_waiters(void)
{
    __atomic_store_n( &horizon_process_ending, 1, __ATOMIC_RELEASE );
    if (pthread_mutex_trylock( &horizon_server_objects_mutex )) return;
    horizon_server_signal_changed_locked();
    pthread_mutex_unlock( &horizon_server_objects_mutex );
}
#endif

/* Sleeps with horizon_server_objects_mutex held until an object changes or
 * timeout (100ns, at most HORIZON_SERVER_WAIT_SLICE) passes. */
static void horizon_server_sleep_locked( long long timeout )
{
    if (timeout > HORIZON_SERVER_WAIT_SLICE) timeout = HORIZON_SERVER_WAIT_SLICE;
    horizon_server_sleepers++;
    /* libnx's relative wait: newlib's pthread_cond_timedwait reads the realtime
     * clock, which fails until the time service has set the boot time. */
    condvarWaitTimeout( &horizon_server_objects_cond.cond, &horizon_server_objects_mutex.normal,
                        (u64)timeout * 100 );
    horizon_server_sleepers--;
}
static __thread struct horizon_server_connection *horizon_server_current;
/* A thread parked at a quit safe point must not retain the object lock. */
static void horizon_server_quit_check_locked( void )
{
    extern volatile int wine_nx_quit_requested __attribute__((weak));
    extern void wine_nx_quit_point( void ) __attribute__((weak));

    if (!&wine_nx_quit_requested || !wine_nx_quit_requested || !&wine_nx_quit_point) return;
    /* Manual quit can unwind the caller's stack without returning here. */
    struct horizon_server_connection *saved = horizon_server_current;
    horizon_server_current = NULL;
    pthread_mutex_unlock( &horizon_server_objects_mutex );
    wine_nx_quit_point();
    pthread_mutex_lock( &horizon_server_objects_mutex );
    horizon_server_current = saved;
}

static struct horizon_server_handle_entry *horizon_server_handles;
static struct horizon_server_object *horizon_server_timers;
/* Weak cache: open handles own the immutable local primary token. */
static struct horizon_server_object *horizon_primary_token;
/* Every thread object, running or terminated, while referenced (open_thread). */
static struct horizon_server_object *horizon_server_threads;
static unsigned int horizon_server_running_threads;
/* Each client connection is served by its own pthread. */
int horizon_fast_sync_enabled;
static struct horizon_zombie_list horizon_server_zombies = { .lock = PTHREAD_MUTEX_INITIALIZER };
struct horizon_lifecycle_counters horizon_lifecycle;
static unsigned int horizon_process_winstation;
static unsigned int horizon_thread_desktop;
/* Weak, as in server/winstation.c. Handle values can be recycled. */
static struct horizon_server_object *horizon_input_desktop;
static int horizon_session_fd = -1;
static unsigned char *horizon_session_data;
static unsigned long long horizon_session_used = sizeof(session_shm_t);
static unsigned long long horizon_session_next_id;
static unsigned int horizon_user_handle_count;
static struct horizon_user_class *horizon_classes;
static struct horizon_user_window *horizon_windows;
static struct horizon_session_view *horizon_session_views;
struct horizon_thread_input
{
    unsigned int tid;
    struct obj_locator locator;
    input_shm_t *shared;
    int caret_hide, caret_state;
    unsigned char desktop_keystate[256];
    struct horizon_thread_input *next;
};
static struct horizon_thread_input *horizon_thread_inputs, *horizon_foreground_input;
static struct horizon_input_message *horizon_input_messages;
static struct horizon_input_message **horizon_input_messages_tail = &horizon_input_messages;
/* update_rawinput_devices: the registrations of the one process that runs. */
static struct horizon_rawinput_device *horizon_rawinput_devices;
static unsigned int horizon_rawinput_device_count;
static int horizon_alt_pressed;  /* wineserver's desktop->alt_pressed */
static unsigned int horizon_next_input_message_id = 1;
static unsigned int horizon_mouse_buttons;
/* The last place a touch pointed at, which the next one is a movement from. */
#define HORIZON_NOWHERE 0x7fffffff
static int horizon_pointed_at_x = HORIZON_NOWHERE, horizon_pointed_at_y = HORIZON_NOWHERE;
static struct horizon_message_queue horizon_posted_messages = { NULL, &horizon_posted_messages.head };
static struct horizon_win_timers horizon_timers;
static struct horizon_msgqs horizon_msg_queues;
static struct horizon_clipboard horizon_clipboard;
static void horizon_server_clipboard_notify_locked(void);

static int horizon_pipe_open_r( struct _reent *r, void *fdptr, const char *path, int flags, int mode );
static int horizon_pipe_close_r( struct _reent *r, void *fdptr );
static ssize_t horizon_pipe_write_r( struct _reent *r, void *fdptr, const char *ptr, size_t len );
static ssize_t horizon_pipe_read_r( struct _reent *r, void *fdptr, char *ptr, size_t len );
static int horizon_pipe_fstat_r( struct _reent *r, void *fdptr, struct stat *st );

static const devoptab_t horizon_pipe_devoptab =
{
    .name         = "winepipe",
    .structSize   = sizeof(struct horizon_pipe_file *),
    .open_r       = horizon_pipe_open_r,
    .close_r      = horizon_pipe_close_r,
    .write_r      = horizon_pipe_write_r,
    .read_r       = horizon_pipe_read_r,
    .seek_r       = NULL,
    .fstat_r      = horizon_pipe_fstat_r,
    .stat_r       = NULL,
    .link_r       = NULL,
    .unlink_r     = NULL,
    .chdir_r      = NULL,
    .rename_r     = NULL,
    .mkdir_r      = NULL,
    .dirStateSize = 0,
    .diropen_r    = NULL,
    .dirreset_r   = NULL,
    .dirnext_r    = NULL,
    .dirclose_r   = NULL,
    .statvfs_r    = NULL,
    .ftruncate_r  = NULL,
    .fsync_r      = NULL,
    .deviceData   = NULL,
    .chmod_r      = NULL,
    .fchmod_r     = NULL,
    .rmdir_r      = NULL,
    .lstat_r      = NULL,
    .utimes_r     = NULL,
    .fpathconf_r  = NULL,
    .pathconf_r   = NULL,
    .symlink_r    = NULL,
    .readlink_r   = NULL,
};

static pthread_mutex_t horizon_pipe_device_mutex = PTHREAD_MUTEX_INITIALIZER;
static int horizon_pipe_device = -1;
static struct horizon_fd_queue horizon_server_to_client_fds =
{
    PTHREAD_MUTEX_INITIALIZER,
    PTHREAD_COND_INITIALIZER,
    NULL,
    NULL
};
static struct horizon_fd_queue horizon_client_to_server_fds =
{
    PTHREAD_MUTEX_INITIALIZER,
    PTHREAD_COND_INITIALIZER,
    NULL,
    NULL
};

struct horizon_backing
{
    void *heap_addr;
    void *code_addr;
    VirtmemReservation *code_reservation;
    size_t size;
    unsigned int refs;
    int fd;
    off_t file_offset;
    BOOL write_back;
#ifdef WINE_NX_SWAP_POC
    struct horizon_swap_entry swap;
    unsigned char swap_private, swap_managed, swap_excluded;
    unsigned long long swap_report_epoch, swap_out_tick;
#endif
};

/* What a mapping of a section with no file is (horizon_memfile.h). */
enum horizon_section_state
{
    SECTION_NONE,     /* not one: a reservation, or backed memory */
    SECTION_ALIASED,  /* a range of a view, its pages mapped from the section's anchors */
    SECTION_HOLE,     /* a range of a view, unmapped while PROT_NONE */
    SECTION_ANCHOR,   /* section pages code-mapped for views to map from */
    SECTION_NATIVE,
};

struct horizon_mapping
{
    void *addr;
    size_t size;
    size_t source_offset;
    int prot;
    struct horizon_backing *backing;
    VirtmemReservation *reservation;
    struct horizon_memfile *section;  /* SECTION_ALIASED and SECTION_HOLE */
    void *anchor_source;              /* SECTION_ANCHOR: the pages it was mapped from */
    size_t section_offset;
    unsigned char section_state;
#ifdef WINE_NX_SWAP_POC
    unsigned char swap_unmapped, swap_managed, swap_excluded;
#endif
    /* A reservation that stands for a read-only view of a file, read on demand
     * (horizon_lazy_file_view_wanted): where its first byte comes from. */
    struct horizon_file_source *file;
    off_t file_offset;
    struct rb_entry entry;
};

/* The file behind lazily read views, shared by every piece a view is split into
 * and closed with the last of them. Only touched under mapping_mutex. */
struct horizon_file_source
{
    int fd;
    unsigned int refs;
};

#include "horizon_pool.h"

/* A section's pages are code-mapped as anchors, so they are alias sources too
 * and come from arenas of their own. Memfiles allocate outside mapping_mutex,
 * and a page pool is not itself thread safe. */
static pthread_mutex_t section_pages_mutex = PTHREAD_MUTEX_INITIALIZER;
static struct horizon_page_pool section_pages;

static void *section_pages_alloc( size_t size )
{
    void *ptr;

    pthread_mutex_lock( &section_pages_mutex );
    ptr = horizon_pages_alloc_any( &section_pages, size );
    pthread_mutex_unlock( &section_pages_mutex );
    return ptr;
}

static void section_pages_free( void *ptr, size_t size )
{
    int pooled;

    pthread_mutex_lock( &section_pages_mutex );
    pooled = horizon_pages_free( &section_pages, ptr, size );
    pthread_mutex_unlock( &section_pages_mutex );
    if (!pooled) free( ptr );
}

#define HORIZON_MEMFILE_ALLOC_PAGES(size) section_pages_alloc( size )
#define HORIZON_MEMFILE_FREE_PAGES(ptr, size) section_pages_free( ptr, size )
#include "horizon_memfile.h"

/* These freelists are protected by mapping_mutex, like the mapping tree. */
static struct horizon_backing backing_slots[4096];
/* Ranges, mapped or only reserved. A program that commits and protects its
 * heap a page at a time (Mono, Unity) splits them into thousands; at 8192
 * Catlateral Damage ran out with 640 MB of memory still free. Looked up
 * through a tree, so the number costs only the table. */
#ifdef WINE_NX_KAIHEN_VM
/* A pooled slot can split one image into an accessible range and an
 * inaccessible tail. Keep room for both and for independent reservations. */
static struct horizon_mapping mapping_slots[32768];
#else
static struct horizon_mapping mapping_slots[16384];
#endif
static struct horizon_object_pool backing_pool = { backing_slots, NULL, sizeof(backing_slots[0]), 4096, 0 };
static struct horizon_object_pool mapping_pool = { mapping_slots, NULL, sizeof(mapping_slots[0]), ARRAY_SIZE(mapping_slots), 0 };
static struct horizon_page_pool backing_pages;
#ifdef WINE_NX_SWAP_POC
#include "horizon_swap_index.h"
static struct horizon_swap_storage swap_storage;
static int swap_active;
static uintptr_t swap_cursor;
static struct horizon_swap_pin *swap_pins, *swap_locks;
static struct horizon_swap_index swap_index;
static struct horizon_swap_index swap_fault_index;
static unsigned long long swap_stored_bytes, swap_out_bytes, swap_in_bytes, swap_errors;
static unsigned long long swap_out_ticks, swap_in_ticks, swap_max_restore_ticks;
static int swap_last_error;
static struct
{
    unsigned long long tracked_mappings, tracked_bytes;
    unsigned long long reclaim_calls, reclaim_ticks, scanned, candidates, pinned, full, empty;
    unsigned long long pressure, native_calls, native_busy, native_trim_bytes;
    unsigned long long pressure_fast, pressure_cached, pressure_scans, pressure_scan_ticks, pressure_scan_max_ticks;
    unsigned long long backing_retries, backing_failures;
    unsigned long long out_count, restore_count, restore_failures;
    unsigned long long heap_release_bytes;
    unsigned long long faults, refaults, fault_unhandled, fault_wait_ticks, fault_max_wait_ticks;
    unsigned long long quick_refaults, quick_refault_bytes;
} swap_profile;
static size_t swap_reclaim_locked( size_t size );
static int swap_restore_locked( struct horizon_backing *backing );
static int swap_resident_locked( const void *addr, size_t size );
#endif
/* Views of sections with no file (horizon_mmap_section), under mapping_mutex. */
static unsigned long long section_view_maps, section_anchor_bytes;
static unsigned int section_anchors, section_failures;

/*
 * The pages this process has given the kernel as the source of an alias.
 *
 * svcMapProcessCodeMemory and svcMapProcessMemory reprotect their source to
 * Perm_None and mark it MemAttr_IsBorrowed, so a write to one of those pages
 * faults as an unmapped page -- an ESR translation fault, not a protection
 * fault -- for as long as the alias lives. Afterwards svcQueryMemory reports
 * ordinary read-write heap again, and a map that fails after reprotecting the
 * source restores it without the attribute ever being recorded, so the kernel
 * alone cannot tell a fault handler that it hit an alias source. A bit a page
 * can, and the last unmaps say whether one had just gone away.
 */
#ifdef __SWITCH2__
#define HORIZON_ALIAS_PAGES (3u << 20)  /* 12 GiB heap region, at 4 KB a page */
#else
#define HORIZON_ALIAS_PAGES (1u << 20)  /* 4 GiB of heap, at 4 KB a page */
#endif
#define HORIZON_ALIAS_RECENT 64
static unsigned char alias_source_bits[HORIZON_ALIAS_PAGES / 8];
static const char *alias_source_base;
static unsigned int alias_source_seq;
static struct
{
    const void *source;
    const void *addr;
    size_t size;
    unsigned int seq;
} alias_source_recent[HORIZON_ALIAS_RECENT];

static void alias_source_init(void)
{
#ifdef __SWITCH2__
    /* libounce's allocator does not use newlib's fake_heap_start. */
    u64 base;
    if (R_SUCCEEDED( svcGetInfo( &base, InfoType_HeapRegionAddress, CUR_PROCESS_HANDLE, 0 ) ))
        alias_source_base = (const char *)(uintptr_t)base;
#else
    extern char *fake_heap_start;

    alias_source_base = fake_heap_start;
#endif
}

/* The page's bit index, or ~0 for an address outside the window: an anchor
 * aliased onto a second address is not itself heap, and is not tracked. */
static size_t alias_source_page( const void *addr )
{
    size_t page;

    if (!alias_source_base || (uintptr_t)addr < (uintptr_t)alias_source_base) return ~(size_t)0;
    page = ((uintptr_t)addr - (uintptr_t)alias_source_base) / 0x1000;
    return page < HORIZON_ALIAS_PAGES ? page : ~(size_t)0;
}

/* Records a range as the source of an alias, or as one no longer aliased.
 * Called after the kernel agrees, from any thread. */
static void note_alias_source( const void *source, const void *addr, size_t size, BOOL mapped )
{
    static pthread_once_t once = PTHREAD_ONCE_INIT;
    size_t page, i, pages = size / 0x1000;

    pthread_once( &once, alias_source_init );
    if ((page = alias_source_page( source )) == ~(size_t)0) return;
    if (page + pages > HORIZON_ALIAS_PAGES) return;

    for (i = 0; i < pages; i++)
    {
        unsigned char mask = 1u << ((page + i) & 7);
        unsigned char *byte = &alias_source_bits[(page + i) >> 3];

        if (mapped) __atomic_or_fetch( byte, mask, __ATOMIC_RELAXED );
        else __atomic_and_fetch( byte, (unsigned char)~mask, __ATOMIC_RELAXED );
    }
    if (!mapped)
    {
        unsigned int slot = __atomic_fetch_add( &alias_source_seq, 1, __ATOMIC_RELAXED ), i = slot % HORIZON_ALIAS_RECENT;

        /* A fault handler reads these while another thread writes them, so the
         * source, which is what it matches on, is published last. */
        __atomic_store_n( &alias_source_recent[i].source, NULL, __ATOMIC_RELAXED );
        alias_source_recent[i].addr = addr;
        alias_source_recent[i].size = size;
        alias_source_recent[i].seq = slot;
        __atomic_store_n( &alias_source_recent[i].source, source, __ATOMIC_RELEASE );
    }
}

/* Whether any page of the range is the source of an alias right now. */
static BOOL alias_source_range_live( const void *addr, size_t size )
{
    size_t page = alias_source_page( addr ), i, pages = size / 0x1000;

    if (page == ~(size_t)0 || page + pages > HORIZON_ALIAS_PAGES) return FALSE;
    for (i = 0; i < pages; i++)
        if (alias_source_bits[(page + i) >> 3] & (1u << ((page + i) & 7))) return TRUE;
    return FALSE;
}

/* Appends what the faulting address was to a trace line. */
static void alias_source_report( const void *addr, char *buffer, size_t size )
{
    size_t page = alias_source_page( addr ), len = strlen( buffer );
    unsigned int seq, i;

    if (page == ~(size_t)0)
    {
        snprintf( buffer + len, size - len, " alias=untracked" );
        return;
    }
    if (alias_source_bits[page >> 3] & (1u << (page & 7)))
    {
        snprintf( buffer + len, size - len, " alias=live" );
        return;
    }
    seq = __atomic_load_n( &alias_source_seq, __ATOMIC_RELAXED );
    for (i = 0; i < HORIZON_ALIAS_RECENT; i++)
    {
        const void *source = __atomic_load_n( &alias_source_recent[i].source, __ATOMIC_ACQUIRE );

        if (!source) continue;
        if ((uintptr_t)addr - (uintptr_t)source >= alias_source_recent[i].size) continue;
        /* Unmaps since this one: the alias the fault most likely raced went
         * away last, at age zero. */
        snprintf( buffer + len, size - len, " alias=unmapped src=%p dst=%p size=%#lx age=%u",
                  source, alias_source_recent[i].addr,
                  (unsigned long)alias_source_recent[i].size,
                  seq - 1 - alias_source_recent[i].seq );
        return;
    }
    snprintf( buffer + len, size - len, " alias=none" );
}

/* Where the address space the program asked for stands, by kind: what has
 * memory behind it now, what gets it on first use, what is only reserved and
 * what is a view of a section. Beside the heap's total this says how much of
 * it is the program's own and how much went elsewhere (driver, translator). */
static struct rb_tree mappings;
/* Cumulative under mapping_mutex. Count successful exact mappings and
 * successful growth after a temporary backing allocation failure. */
static unsigned int high_exact_views, anon_regrows, half_commits, wow64_commit_groups;
void horizon_memory_account( char *buffer, size_t size )
{
    unsigned long long backed = 0, lazy = 0, reserved = 0, sections = 0, low = 0;
    unsigned int ranges = 0, backed_ranges = 0, small_low = 0, small_high = 0;
    struct rb_entry *entry;

    buffer[0] = 0;
    if (pthread_mutex_trylock( &mapping_mutex )) return;
    for (entry = rb_head( mappings.root ); entry; entry = rb_next( entry ))
    {
        struct horizon_mapping *mapping = RB_ENTRY_VALUE( entry, struct horizon_mapping, entry );

        ranges++;
        if (mapping->section || mapping->section_state) sections += mapping->size;
        else if (mapping->backing)
        {
            backed += mapping->size;
            backed_ranges++;
            /* Permission splits share a backing. Count just its first range. */
            if (!mapping->source_offset && mapping->backing->size <= 0x10000)
            {
                if ((uintptr_t)mapping->addr < 0x100000000ull) small_low++;
                else small_high++;
            }
            if ((uintptr_t)mapping->addr < 0x100000000ull) low += mapping->size;
        }
        else if (mapping->reservation && mapping->prot != PROT_NONE) lazy += mapping->size;
        else reserved += mapping->size;
    }
    unsigned int exact = high_exact_views, regrows = anon_regrows, halves = half_commits;
    unsigned int groups = wow64_commit_groups;
    pthread_mutex_unlock( &mapping_mutex );
    snprintf( buffer, size, "[MEM-ACCOUNT] backed_mb=%llu backed_low4g_mb=%llu on_demand_mb=%llu reserved_mb=%llu"
              " section_mb=%llu ranges=%u backed_ranges=%u small_low=%u small_high=%u high_exact=%u regrows=%u half_commits=%u wow64_groups=%u",
              backed >> 20, low >> 20, lazy >> 20, reserved >> 20, sections >> 20, ranges, backed_ranges,
              small_low, small_high, exact, regrows, halves, groups );
}

extern unsigned int horizon_lazy_file_views, horizon_lazy_file_chunks;

void horizon_memory_pool_stats( char *buffer, size_t size )
{
    /* The log flusher must still run when a mapping operation is blocked. */
    if (!size) return;
    buffer[0] = 0;
    if (pthread_mutex_trylock( &mapping_mutex )) return;
    if (pthread_mutex_trylock( &section_pages_mutex ))
    {
        pthread_mutex_unlock( &mapping_mutex );
        return;
    }
    snprintf( buffer, size, "[MEMPOOL] arena_mb=%u arena_peak_mb=%u arena_reclaims=%llu pooled_allocs=%llu"
              " block_allocs=%llu shared_allocs=%llu backing_slots=%zu mapping_slots=%zu section_views=%llu"
              " anchors=%u anchor_mb=%llu section_failures=%u file_views_on_demand=%u file_chunks_read=%u",
              (backing_pages.active_arenas + section_pages.active_arenas) * 2,
              (backing_pages.peak_arenas + section_pages.peak_arenas) * 2,
              backing_pages.reclaims + section_pages.reclaims,
              backing_pages.hits + section_pages.hits,
              backing_pages.blocks + section_pages.blocks,
              backing_pages.shared + section_pages.shared,
              backing_pool.used, mapping_pool.used, section_view_maps, section_anchors,
              section_anchor_bytes >> 20, section_failures, horizon_lazy_file_views, horizon_lazy_file_chunks );
    pthread_mutex_unlock( &section_pages_mutex );
    pthread_mutex_unlock( &mapping_mutex );
}

static int compare_mapping( const void *addr, const struct rb_entry *entry )
{
    struct horizon_mapping *mapping = RB_ENTRY_VALUE( entry, struct horizon_mapping, entry );

    if (addr < mapping->addr) return -1;
    if (addr > mapping->addr) return 1;
    return 0;
}

/* The mappings by address. They never overlap, so their ends are in the order
 * of their starts. */
static struct rb_tree mappings = { compare_mapping, NULL };

static int lowest_set_core( ULONG_PTR mask )
{
    int i;

    for (i = 0; i < (int)(sizeof(mask) * 8); i++)
        if (mask & ((ULONG_PTR)1 << i)) return i;

    return 0;
}

static ULONG_PTR nth_core_mask( ULONG_PTR mask, LONG index )
{
    LONG seen = 0;
    int i;

    for (i = 0; i < (int)(sizeof(mask) * 8); i++)
    {
        ULONG_PTR bit = (ULONG_PTR)1 << i;

        if (!(mask & bit)) continue;
        if (seen++ == index) return bit;
    }

    return (ULONG_PTR)1 << lowest_set_core( mask );
}

static unsigned int count_mask_bits( ULONG_PTR mask )
{
    unsigned int count = 0;

    while (mask)
    {
        count += mask & 1;
        mask >>= 1;
    }

    return count;
}

ULONG_PTR horizon_get_system_affinity_mask(void)
{
    u64 mask = 0;
    Result rc;

    extern unsigned int wine_nx_application_core_mask;
    if (cached_affinity_mask) return cached_affinity_mask & wine_nx_application_core_mask;

    rc = svcGetInfo( &mask, InfoType_CoreMask, CUR_PROCESS_HANDLE, 0 );
#ifdef __SWITCH2__
    mask &= 0x3f;
#else
    mask &= 0xf;
#endif
    if (R_FAILED(rc) || !mask)
    {
        WARN( "svcGetInfo(InfoType_CoreMask) failed %#x, falling back to applet cores.\n", rc );
        mask = 0x7;
    }

    cached_affinity_mask = (ULONG_PTR)mask;
    TRACE( "Horizon system affinity mask %#lx.\n", (unsigned long)cached_affinity_mask );
    return cached_affinity_mask & wine_nx_application_core_mask;
}

unsigned int horizon_get_processor_count(void)
{
    unsigned int count = count_mask_bits( horizon_get_system_affinity_mask() );

    return count ? count : 1;
}

/* There is no sysinfo or /proc/meminfo on Horizon. The memory this process may
 * use is the meaningful "physical memory" for Windows programs, which size
 * caches, dictionaries and thread counts from GlobalMemoryStatusEx. */
void horizon_get_memory_info( unsigned long long *total, unsigned long long *used )
{
#ifndef __SWITCH2__
    extern char *fake_heap_start, *fake_heap_end;
    unsigned long long heap_size;
    struct mallinfo heap;
#endif
    unsigned long long heap_free;
    u64 value;

    *total = R_SUCCEEDED( svcGetInfo( &value, InfoType_TotalMemorySize, CUR_PROCESS_HANDLE, 0 ) ) ? value : 0;
    *used = R_SUCCEEDED( svcGetInfo( &value, InfoType_UsedMemorySize, CUR_PROCESS_HANDLE, 0 ) ) ? value : 0;
    if (*used > *total) *used = *total;

    /* InfoType_UsedMemorySize counts the whole heap, which libnx claims from
     * Horizon at startup, so it reports a few megabytes free however little the
     * process has allocated. What a program can still get is what malloc holds
     * unused plus what it has not taken from the heap, the same figure the
     * runtime prints as heap_free_mb. Without this, GlobalMemoryStatusEx
     * reported 4 MB of AvailPageFile and Fallout New Vegas, which wants 512 MB,
     * quit with "Not enough memory to run application." */
#ifdef __SWITCH2__
    heap_free = heapGetFreeSize();
#else
    heap = mallinfo();
    heap_size = fake_heap_end > fake_heap_start ? (unsigned long long)(fake_heap_end - fake_heap_start) : 0;
    heap_free = (unsigned long long)heap.fordblks +
                (heap_size > (unsigned long long)heap.arena ? heap_size - (unsigned long long)heap.arena : 0);
    /* mallinfo's fields are narrower than the heap on a 32-bit address space,
     * so bound the result by the heap and by what Horizon reports. */
    if (heap_free > heap_size) heap_free = heap_size;
#endif
    if (heap_free > *total) heap_free = *total;
    if (*total - heap_free < *used) *used = *total - heap_free;
}

/* The pipe behind a descriptor from horizon_pipe, or NULL. */
static struct horizon_pipe *horizon_pipe_from_fd( int fd )
{
    struct horizon_pipe_file *file;
    __handle *handle;

    if (fd < 0 || horizon_pipe_device == -1 || !(handle = __get_handle( fd ))) return NULL;
    if (handle->device != (unsigned int)horizon_pipe_device || !handle->fileStruct) return NULL;
    file = *(struct horizon_pipe_file **)handle->fileStruct;
    return file ? file->pipe : NULL;
}

int horizon_duplex_pipe_fd( int fd )
{
    struct horizon_pipe *pipe = horizon_pipe_from_fd( fd );
    return pipe && pipe->duplex;
}

void horizon_pin_current_thread( ULONG_PTR requested_mask )
{
    extern int wine_nx_thread_distributed_hints( void ) __attribute__((weak));
    ULONG_PTR system_mask = horizon_get_system_affinity_mask();
    ULONG_PTR mask = requested_mask & system_mask;
    int hints = !mask && wine_nx_thread_distributed_hints && wine_nx_thread_distributed_hints();
    struct horizon_pipe *pipe;
    LONG index = 0;
    int preferred;
    Result rc;

    if (!mask)
    {
        unsigned int count = horizon_get_processor_count();

        index = InterlockedIncrement( &next_core_index ) - 1;
        mask = (hints || (system_mask & 8)) ? system_mask : nth_core_mask( system_mask, index % count );
    }

    preferred = lowest_set_core( mask );
    if (hints)
    {
        /* Hints go round the application's own cores. Core 3 is shared with the
         * system and is where the background workers are sent, so a thread that
         * turns out busy does not start there; its mask still lets it run there. */
        ULONG_PTR own = (system_mask > 15 || !(mask & 7)) ? mask : (mask & 7);

        preferred = lowest_set_core( nth_core_mask( own, index % count_mask_bits( own ) ) );
    }
    rc = svcSetThreadCoreMask( CUR_THREAD_HANDLE, preferred, (u32)mask );
    if (R_FAILED(rc))
    {
        WARN( "svcSetThreadCoreMask(preferred %u, mask %#lx) failed %#x.\n",
              preferred, (unsigned long)mask, rc );
        return;
    }
    TRACE( "pinned current thread to preferred %u, mask %#lx.\n", preferred, (unsigned long)mask );
    if ((requested_mask & system_mask) && wine_nx_thread_affinity_fixed) wine_nx_thread_affinity_fixed();
    /* Its server connection thread follows it (horizon_server_follow_client). */
    if ((pipe = horizon_pipe_from_fd( get_thread_data()->request_fd )))
        __atomic_store_n( &pipe->client_cores, (unsigned int)mask | ((unsigned int)preferred + 1) << 8,
                          __ATOMIC_RELAXED );
}

/* The runtime's core balancer moved a Wine thread (wine_nx_thread_balance,
 * which holds the thread registered, so its TEB is there): its connection
 * thread follows it from the next request. */
void horizon_follow_thread_cores( void *teb, unsigned int mask )
{
    struct thread_data *thread_data = ((struct teb_data *)&((TEB *)teb)->GdiTebBatch)->thread;
    struct horizon_pipe *pipe;

    if (thread_data && (pipe = horizon_pipe_from_fd( thread_data->request_fd )))
        __atomic_store_n( &pipe->client_cores, mask, __ATOMIC_RELAXED );
}

static void horizon_set_reent_errno( struct _reent *r, int error )
{
    if (r) r->_errno = error;
    else errno = error;
}

/* The descriptors of sections with no file (horizon_memfile.h). */
static int horizon_memfile_open_r( struct _reent *r, void *fdptr, const char *path, int flags, int mode )
{
    (void)fdptr;
    (void)path;
    (void)flags;
    (void)mode;
    horizon_set_reent_errno( r, ENOSYS );
    return -1;
}

/* newlib calls this once the last descriptor duplicated from one is closed;
 * views keep the memory for as long as they need it. */
static int horizon_memfile_close_r( struct _reent *r, void *fdptr )
{
    struct horizon_memfile *file = *(struct horizon_memfile **)fdptr;

    (void)r;
    if (file) horizon_memfile_unref( file );
    *(struct horizon_memfile **)fdptr = NULL;
    return 0;
}

static ssize_t horizon_memfile_write_r( struct _reent *r, void *fdptr, const char *ptr, size_t len )
{
    struct horizon_memfile *file = *(struct horizon_memfile **)fdptr;
    ssize_t ret;

    if (!file) ret = -EBADF;
    else ret = horizon_memfile_write( file, ptr, len );
    if (ret >= 0) return ret;
    horizon_set_reent_errno( r, -ret );
    return -1;
}

static ssize_t horizon_memfile_read_r( struct _reent *r, void *fdptr, char *ptr, size_t len )
{
    struct horizon_memfile *file = *(struct horizon_memfile **)fdptr;
    ssize_t ret;

    if (!file) ret = -EBADF;
    else ret = horizon_memfile_read( file, ptr, len );
    if (ret >= 0) return ret;
    horizon_set_reent_errno( r, -ret );
    return -1;
}

static off_t horizon_memfile_seek_r( struct _reent *r, void *fdptr, off_t pos, int dir )
{
    struct horizon_memfile *file = *(struct horizon_memfile **)fdptr;
    off_t ret;

    if (!file) ret = -EBADF;
    else ret = horizon_memfile_seek( file, pos, dir );
    if (ret >= 0) return ret;
    horizon_set_reent_errno( r, -ret );
    return -1;
}

static int horizon_memfile_fstat_r( struct _reent *r, void *fdptr, struct stat *st )
{
    struct horizon_memfile *file = *(struct horizon_memfile **)fdptr;

    if (!file)
    {
        horizon_set_reent_errno( r, EBADF );
        return -1;
    }
    horizon_memfile_stat( file, st );
    return 0;
}

static int horizon_memfile_ftruncate_r( struct _reent *r, void *fdptr, off_t len )
{
    struct horizon_memfile *file = *(struct horizon_memfile **)fdptr;
    int ret;

    if (!file) ret = -EBADF;
    else ret = horizon_memfile_truncate( file, len );
    if (!ret) return 0;
    horizon_set_reent_errno( r, -ret );
    return -1;
}

static const devoptab_t horizon_memfile_devoptab =
{
    .name        = "winemem",
    .structSize  = sizeof(struct horizon_memfile *),
    .open_r      = horizon_memfile_open_r,
    .close_r     = horizon_memfile_close_r,
    .write_r     = horizon_memfile_write_r,
    .read_r      = horizon_memfile_read_r,
    .seek_r      = horizon_memfile_seek_r,
    .fstat_r     = horizon_memfile_fstat_r,
    .ftruncate_r = horizon_memfile_ftruncate_r,
};

static pthread_mutex_t horizon_memfile_device_mutex = PTHREAD_MUTEX_INITIALIZER;
static int horizon_memfile_device = -1;

/* The kernel side of views of sections (horizon_section_anchor and below). */
static void *horizon_section_anchor( void *source, size_t size, void **token );
static int horizon_section_unanchor( void *addr, void *source, size_t size, void *token );
static int horizon_section_alias( void *dst, void *src, size_t size );
static int horizon_section_unalias( void *dst, void *src, size_t size );

static const struct horizon_memfile_ops horizon_section_ops =
{
    horizon_section_anchor,
    horizon_section_unanchor,
    horizon_section_alias,
    horizon_section_unalias,
};

/* A descriptor on size zeroed bytes, whole pages, or -1 with errno set. */
static int horizon_memfile_create( unsigned long long size, int reserve )
{
    struct horizon_memfile *file;
    int fd;

    pthread_mutex_lock( &horizon_memfile_device_mutex );
    if (horizon_memfile_device == -1)
    {
        horizon_memfile_device = FindDevice( "winemem:" );
        if (horizon_memfile_device == -1)
            horizon_memfile_device = AddDevice( &horizon_memfile_devoptab );
    }
    pthread_mutex_unlock( &horizon_memfile_device_mutex );

    if (horizon_memfile_device == -1)
    {
        errno = EMFILE;
        return -1;
    }
    if (!(file = horizon_memfile_alloc( size, reserve, &horizon_section_ops ))) return -1;
    if ((fd = __alloc_handle( horizon_memfile_device )) == -1)
    {
        horizon_memfile_unref( file );
        errno = EMFILE;
        return -1;
    }
    *(struct horizon_memfile **)__get_handle( fd )->fileStruct = file;
    return fd;
}

/* The section behind a descriptor from horizon_memfile_create, or NULL. */
static struct horizon_memfile *horizon_memfile_from_fd( int fd )
{
    __handle *handle;

    if (fd < 0 || horizon_memfile_device == -1 || !(handle = __get_handle( fd ))) return NULL;
    if (handle->device != (unsigned int)horizon_memfile_device || !handle->fileStruct) return NULL;
    return *(struct horizon_memfile **)handle->fileStruct;
}

static int horizon_pipe_open_r( struct _reent *r, void *fdptr, const char *path, int flags, int mode )
{
    (void)fdptr;
    (void)path;
    (void)flags;
    (void)mode;
    horizon_set_reent_errno( r, ENOSYS );
    return -1;
}

static void horizon_pipe_destroy( struct horizon_pipe *pipe )
{
    pthread_cond_destroy( &pipe->can_write );
    pthread_cond_destroy( &pipe->can_read );
    pthread_mutex_destroy( &pipe->mutex );
    free( pipe );
    __atomic_sub_fetch( &horizon_lifecycle.pipes, 1, __ATOMIC_RELAXED );
}

static void horizon_server_resume( struct horizon_server_connection *connection );

static void horizon_pipe_release( struct horizon_pipe *pipe )
{
    int destroy = 0;

    pthread_mutex_lock( &pipe->mutex );
    destroy = --pipe->refs == 0;
    pthread_mutex_unlock( &pipe->mutex );

    if (destroy) horizon_pipe_destroy( pipe );
}

static void horizon_pipe_close_end( struct horizon_pipe *pipe, int writer )
{
    struct horizon_server_connection *resume = NULL;

    pthread_mutex_lock( &pipe->mutex );
    if (writer)
    {
        pipe->write_open = 0;
        /* The connection's server thread ends it when it sees the pipe closed. */
        resume = pipe->parked;
        pipe->parked = NULL;
    }
    else pipe->read_open = 0;
    pthread_cond_broadcast( &pipe->can_read );
    pthread_cond_broadcast( &pipe->can_write );
    pthread_mutex_unlock( &pipe->mutex );
    if (resume) horizon_server_resume( resume );

    horizon_pipe_release( pipe );
}

static int horizon_pipe_close_r( struct _reent *r, void *fdptr )
{
    struct horizon_pipe_file *file = *(struct horizon_pipe_file **)fdptr;

    (void)r;
    if (!file) return 0;
    /* Never acquire both channel mutexes together, even on simultaneous close. */
    horizon_pipe_close_end( file->pipe, file->write_end );
    if (file->outgoing) horizon_pipe_close_end( file->outgoing, 1 );
    free( file );
    *(struct horizon_pipe_file **)fdptr = NULL;
    return 0;
}

/* Horizon's condition variables cannot be interrupted, so a thread asked to stop
 * would wait in one for ever. Wait in slices, and look between them, holding
 * nothing while it does: a thread that parked or ended with the lock would stop
 * the others from reaching their own quit point. */
static void horizon_cond_wait_quit( pthread_cond_t *cond, pthread_mutex_t *mutex )
{
    extern volatile int wine_nx_quit_requested __attribute__((weak));
    extern void wine_nx_quit_point( void ) __attribute__((weak));
    struct timespec deadline;

    if (!&wine_nx_quit_requested || !&wine_nx_quit_point)
    {
        pthread_cond_wait( cond, mutex );
        return;
    }
    clock_gettime( CLOCK_REALTIME, &deadline );
    deadline.tv_nsec += 250000000L;
    if (deadline.tv_nsec >= 1000000000L)
    {
        deadline.tv_sec++;
        deadline.tv_nsec -= 1000000000L;
    }
    pthread_cond_timedwait( cond, mutex, &deadline );
    if (wine_nx_quit_requested)
    {
        pthread_mutex_unlock( mutex );
        wine_nx_quit_point();
        pthread_mutex_lock( mutex );
    }
}

/* A synchronous message is committed under one channel lock, including
 * its length. Neither a wrapped header nor concurrent writers can split it.
 * The private Wine protocol and byte-mode pipes retain their own framing. */
static ssize_t horizon_pipe_message_write( struct _reent *r, struct horizon_pipe *pipe,
                                           const char *ptr, size_t len )
{
    uint32_t size = len;
    if (len > HORIZON_PIPE_BUFFER_SIZE - sizeof(size))
    {
        horizon_set_reent_errno( r, EMSGSIZE );
        return -1;
    }
    pthread_mutex_lock( &pipe->mutex );
    while (pipe->read_open && HORIZON_PIPE_BUFFER_SIZE - pipe->used < len + sizeof(size))
        horizon_cond_wait_quit( &pipe->can_write, &pipe->mutex );
    if (!pipe->read_open)
    {
        pthread_mutex_unlock( &pipe->mutex );
        horizon_set_reent_errno( r, EPIPE );
        return -1;
    }
    for (unsigned int i = 0; i < sizeof(size); i++)
    {
        pipe->buffer[pipe->tail] = (unsigned char)(size >> (8*i));
        pipe->tail = (pipe->tail + 1) % HORIZON_PIPE_BUFFER_SIZE;
    }
    size_t first = min( len, HORIZON_PIPE_BUFFER_SIZE - pipe->tail );
    memcpy( pipe->buffer + pipe->tail, ptr, first );
    memcpy( pipe->buffer, ptr + first, len - first );
    pipe->tail = (pipe->tail + len) % HORIZON_PIPE_BUFFER_SIZE;
    pipe->used += len + sizeof(size);
    pthread_cond_signal( &pipe->can_read );
    pthread_mutex_unlock( &pipe->mutex );
    return len;
}

/* Consume at most one message with the channel mutex held. */
static size_t horizon_pipe_message_take( struct horizon_pipe *pipe, char *ptr, size_t len )
{
    if (!pipe->message_left)
    {
        for (unsigned int i = 0; i < sizeof(uint32_t); i++)
        {
            pipe->message_left |= (uint32_t)pipe->buffer[pipe->head] << (8*i);
            pipe->head = (pipe->head + 1) % HORIZON_PIPE_BUFFER_SIZE;
        }
        pipe->used -= sizeof(uint32_t);
    }
    len = min( len, pipe->message_left );
    size_t first = min( len, HORIZON_PIPE_BUFFER_SIZE - pipe->head );
    memcpy( ptr, pipe->buffer + pipe->head, first );
    memcpy( ptr + first, pipe->buffer, len - first );
    pipe->head = (pipe->head + len) % HORIZON_PIPE_BUFFER_SIZE;
    pipe->used -= len;
    pipe->message_left -= len;
    if (pipe->used) pthread_cond_signal( &pipe->can_read );
    pthread_cond_broadcast( &pipe->can_write );
    return len;
}

static ssize_t horizon_pipe_message_read( struct horizon_pipe *pipe, char *ptr, size_t len )
{
    pthread_mutex_lock( &pipe->mutex );
    while (pipe->write_open && !pipe->used)
        horizon_cond_wait_quit( &pipe->can_read, &pipe->mutex );
    len = pipe->used ? horizon_pipe_message_take( pipe, ptr, len ) : 0;
    pthread_mutex_unlock( &pipe->mutex );
    return len;
}

static ssize_t horizon_pipe_write_r( struct _reent *r, void *fdptr, const char *ptr, size_t len )
{
    struct horizon_server_connection *resume;
    struct horizon_pipe_file *file = *(struct horizon_pipe_file **)fdptr;
    struct horizon_pipe *pipe;
    unsigned int wake;
    size_t total = 0;

    if (!file || (!file->write_end && !file->outgoing))
    {
        horizon_set_reent_errno( r, EBADF );
        return -1;
    }
    if (!len) return 0;

    pipe = file->outgoing ? file->outgoing : file->pipe;
    if (pipe->messages) return horizon_pipe_message_write( r, pipe, ptr, len );
    pthread_mutex_lock( &pipe->mutex );
    while (total < len)
    {
        size_t chunk, space;

        while (pipe->read_open && pipe->used == HORIZON_PIPE_BUFFER_SIZE)
        {
            /* A write larger than the ring cannot wait until the end of
             * the write to restart the only reader. Transfer ownership
             * once and recheck both space and close after the restart. */
            if (pipe->parked)
            {
                resume = pipe->parked;
                pipe->parked = NULL;
                pthread_mutex_unlock( &pipe->mutex );
                horizon_server_resume( resume );
                pthread_mutex_lock( &pipe->mutex );
                continue;
            }
            /* The reader has to make room first. */
            if (pipe->read_waiters) pthread_cond_signal( &pipe->can_read );
            pipe->write_waiters++;
            horizon_cond_wait_quit( &pipe->can_write, &pipe->mutex );
            pipe->write_waiters--;
        }

        if (!pipe->read_open)
        {
            pthread_mutex_unlock( &pipe->mutex );
            if (total) return total;
            horizon_set_reent_errno( r, EPIPE );
            return -1;
        }

        space = HORIZON_PIPE_BUFFER_SIZE - pipe->used;
        chunk = min( len - total, space );
        chunk = min( chunk, HORIZON_PIPE_BUFFER_SIZE - pipe->tail );
        memcpy( pipe->buffer + pipe->tail, ptr + total, chunk );
        pipe->tail = (pipe->tail + chunk) % HORIZON_PIPE_BUFFER_SIZE;
        pipe->used += chunk;
        total += chunk;
    }
    wake = pipe->read_waiters;
    resume = pipe->parked;
    pipe->parked = NULL;
    pthread_mutex_unlock( &pipe->mutex );
    if (resume) horizon_server_resume( resume );
    /* A signal is a system call on Horizon, so only for a waiting reader, and
     * after unlocking, or the reader wakes straight into this thread's lock and
     * the unlock becomes a second system call (2% of NFSU2's main thread). */
    if (wake) pthread_cond_signal( &pipe->can_read );
    return total;
}

static ssize_t horizon_pipe_read_r( struct _reent *r, void *fdptr, char *ptr, size_t len )
{
    extern void wine_nx_wait_begin(const void *, int, int) __attribute__((weak));
    extern void wine_nx_wait_end(void) __attribute__((weak));
    struct horizon_pipe_file *file = *(struct horizon_pipe_file **)fdptr;
    struct horizon_pipe *pipe;
    unsigned int wake;
    size_t total = 0;

    if (!file || file->write_end)
    {
        horizon_set_reent_errno( r, EBADF );
        return -1;
    }
    if (!len) return 0;

    pipe = file->pipe;
    if (pipe->messages) return horizon_pipe_message_read( pipe, ptr, len );
    pthread_mutex_lock( &pipe->mutex );
    while (total < len)
    {
        size_t chunk;

        /* Named byte streams return available bytes. Internal Wine request
         * pipes still wait for the full protocol record. */
        if (file->outgoing && total && !pipe->used) break;
        if (pipe->write_open && !pipe->used && wine_nx_wait_begin) wine_nx_wait_begin(pipe, 0, 2);
        while (pipe->write_open && !pipe->used)
        {
            /* A writer waiting for room can go on with what this took. */
            if (total && pipe->write_waiters) pthread_cond_signal( &pipe->can_write );
            pipe->read_waiters++;
            horizon_cond_wait_quit( &pipe->can_read, &pipe->mutex );
            pipe->read_waiters--;
        }
        if (wine_nx_wait_end) wine_nx_wait_end();

        if (!pipe->used)
        {
            pthread_mutex_unlock( &pipe->mutex );
            return total;
        }

        chunk = min( len - total, pipe->used );
        chunk = min( chunk, HORIZON_PIPE_BUFFER_SIZE - pipe->head );
        memcpy( ptr + total, pipe->buffer + pipe->head, chunk );
        pipe->head = (pipe->head + chunk) % HORIZON_PIPE_BUFFER_SIZE;
        pipe->used -= chunk;
        total += chunk;
    }
    wake = pipe->write_waiters;
    pthread_mutex_unlock( &pipe->mutex );
    if (wake) pthread_cond_signal( &pipe->can_write );
    return total;
}

static int horizon_pipe_fstat_r( struct _reent *r, void *fdptr, struct stat *st )
{
    struct horizon_pipe_file *file = *(struct horizon_pipe_file **)fdptr;

    if (!file)
    {
        horizon_set_reent_errno( r, EBADF );
        return -1;
    }
    memset( st, 0, sizeof(*st) );
    st->st_mode = S_IFIFO | 0600;
    return 0;
}

static int horizon_pipe_install_device(void)
{
    pthread_mutex_lock( &horizon_pipe_device_mutex );
    if (horizon_pipe_device == -1)
    {
        horizon_pipe_device = FindDevice( "winepipe:" );
        if (horizon_pipe_device == -1)
            horizon_pipe_device = AddDevice( &horizon_pipe_devoptab );
    }
    pthread_mutex_unlock( &horizon_pipe_device_mutex );

    if (horizon_pipe_device == -1)
    {
        errno = EMFILE;
        return -1;
    }
    return horizon_pipe_device;
}

static void horizon_pipe_init_channel( struct horizon_pipe *pipe )
{
    pthread_mutex_init( &pipe->mutex, NULL );
    pthread_cond_init( &pipe->can_read, NULL );
    pthread_cond_init( &pipe->can_write, NULL );
    __atomic_add_fetch( &horizon_lifecycle.pipes, 1, __ATOMIC_RELAXED );
    pipe->refs = 2;
    pipe->read_open = 1;
    pipe->write_open = 1;
}

static int horizon_pipe_pair( int fd[2], int duplex, int messages )
{
    struct horizon_pipe_file *read_file = NULL;
    struct horizon_pipe_file *write_file = NULL;
    struct horizon_pipe *pipe = NULL, *reverse = NULL;
    int dev;

    fd[0] = -1;
    fd[1] = -1;

    if ((dev = horizon_pipe_install_device()) == -1) return -1;
    if (!(pipe = calloc( 1, sizeof(*pipe) )) ||
        (duplex && !(reverse = calloc( 1, sizeof(*reverse) ))) ||
        !(read_file = calloc( 1, sizeof(*read_file) )) ||
        !(write_file = calloc( 1, sizeof(*write_file) )))
    {
        free( write_file );
        free( read_file );
        free( reverse );
        free( pipe );
        errno = ENOMEM;
        return -1;
    }

    horizon_pipe_init_channel( pipe );
    pipe->messages = messages;
    if (reverse)
    {
        horizon_pipe_init_channel( reverse );
        pipe->duplex = reverse->duplex = 1;
        reverse->messages = messages;
    }
    read_file->pipe = pipe;
    read_file->write_end = 0;
    read_file->outgoing = reverse;
    write_file->pipe = reverse ? reverse : pipe;
    write_file->outgoing = reverse ? pipe : NULL;
    write_file->write_end = !reverse;

    if ((fd[0] = __alloc_handle( dev )) == -1)
        goto fail;
    *(struct horizon_pipe_file **)__get_handle( fd[0] )->fileStruct = read_file;
    read_file = NULL;

    if ((fd[1] = __alloc_handle( dev )) == -1)
        goto fail;
    *(struct horizon_pipe_file **)__get_handle( fd[1] )->fileStruct = write_file;
    write_file = NULL;

    return 0;

fail:
    for (int i = 0; i < 2; i++)
    {
        if (fd[i] != -1) close( fd[i] );
        else
        {
            horizon_pipe_release( pipe );
            if (reverse) horizon_pipe_release( reverse );
        }
        fd[i] = -1;
    }
    free( write_file );
    free( read_file );
    errno = EMFILE;
    return -1;
}

int horizon_pipe( int fd[2] )
{
    return horizon_pipe_pair( fd, 0, 0 );
}

static int horizon_fd_queue_push( struct horizon_fd_queue *queue, int fd, unsigned int handle,
                                   const void *owner )
{
    struct horizon_fd_message *message = malloc( sizeof(*message) );

    if (!message)
    {
        close( fd );
        return ENOMEM;
    }

    message->fd = fd;
    message->handle = handle;
    message->owner = owner;
    message->next = NULL;

    pthread_mutex_lock( &queue->mutex );
    if (queue->tail) queue->tail->next = message;
    else queue->head = message;
    queue->tail = message;
    /* Every waiter: each looks for its own descriptor. */
    pthread_cond_broadcast( &queue->cond );
    pthread_mutex_unlock( &queue->mutex );
    return 0;
}

/* Return an errno to the request handler. A failed transfer must not
 * enqueue anything, since the client skips receive_fd on an error reply. */
static int horizon_fd_queue_try_dup( struct horizon_fd_queue *queue, int fd, unsigned int handle,
                                     const void *owner )
{
    int passed_fd;
    errno = 0; /* newlib can leave errno unchanged on a full handle table */
    passed_fd = dup( fd );
    if (passed_fd == -1) return errno ? errno : EMFILE;
    return horizon_fd_queue_push( queue, passed_fd, handle, owner );
}

static void horizon_fd_queue_push_dup( struct horizon_fd_queue *queue, int fd, unsigned int handle,
                                       const void *owner )
{
    int error = horizon_fd_queue_try_dup( queue, fd, handle, owner );
    if (error)
    {
        fprintf( stderr, "wine: failed to transfer Horizon protocol fd: %s\n", strerror(error) );
        exit(1);
    }
}

/* The oldest descriptor meant for this taker. Client threads send theirs at
 * the same time -- two creating threads, one starting, another opening a file
 * -- and each connection thread takes its own client's: handed out in arrival
 * order alone, a new thread could be given another's pipes and wait for ever
 * for a reply that went elsewhere. One without an owner, or a taker without
 * one, is matched in order as before. */
static int horizon_fd_queue_pop( struct horizon_fd_queue *queue, unsigned int *handle, const void *owner )
{
    struct horizon_fd_message *message, *previous;
    int fd;

    pthread_mutex_lock( &queue->mutex );
    for (;;)
    {
        for (previous = NULL, message = queue->head; message; previous = message, message = message->next)
            if (!owner || !message->owner || message->owner == owner) break;
        if (message) break;
        horizon_cond_wait_quit( &queue->cond, &queue->mutex );
    }
    if (previous) previous->next = message->next;
    else queue->head = message->next;
    if (queue->tail == message) queue->tail = previous;
    pthread_mutex_unlock( &queue->mutex );

    fd = message->fd;
    if (handle) *handle = message->handle;
    free( message );
    return fd;
}

void horizon_server_queue_fd( int fd, unsigned int handle )
{
    horizon_fd_queue_push_dup( &horizon_server_to_client_fds, fd, handle, NULL );
}

int horizon_server_take_client_fd( unsigned int *handle )
{
    return horizon_fd_queue_pop( &horizon_client_to_server_fds, handle,
                                 horizon_server_current ? horizon_server_current->request_pipe : NULL );
}

static int horizon_read_exact( int fd, void *buffer, size_t size )
{
    extern volatile int wine_nx_quit_requested __attribute__((weak));
    extern void wine_nx_quit_point( void ) __attribute__((weak));
    char *ptr = buffer;

    while (size)
    {
        ssize_t ret;

        if (&wine_nx_quit_requested && wine_nx_quit_requested && &wine_nx_quit_point) wine_nx_quit_point();
        ret = read( fd, ptr, size );

        if (ret > 0)
        {
            ptr += ret;
            size -= ret;
            continue;
        }
        if (!ret) return 0;
        if (errno == EINTR) continue;
        return -1;
    }
    return 1;
}

static int horizon_write_exact( int fd, const void *buffer, size_t size )
{
    const char *ptr = buffer;

    while (size)
    {
        ssize_t ret = write( fd, ptr, size );

        if (ret > 0)
        {
            ptr += ret;
            size -= ret;
            continue;
        }
        if (!ret) return 0;
        if (errno == EINTR) continue;
        return -1;
    }
    return 1;
}

static int horizon_server_write_reply( int fd, const void *reply, size_t reply_size,
                                       const void *data, size_t data_size )
{
    unsigned char message[HORIZON_SERVER_FIXED_MESSAGE_SIZE] = {0};

    if (reply_size > sizeof(message))
    {
        errno = EOVERFLOW;
        return -1;
    }

    memcpy( message, reply, reply_size );
    if (horizon_write_exact( fd, message, sizeof(message) ) <= 0) return -1;
    if (data_size && horizon_write_exact( fd, data, data_size ) <= 0) return -1;
    return 0;
}

static int horizon_server_write_status( int fd, unsigned int status )
{
    struct reply_header reply = { status, 0 };

    return horizon_server_write_reply( fd, &reply, sizeof(reply), NULL, 0 );
}

static int horizon_server_sync_reply( struct horizon_server_connection *connection,
                                      const void *reply, size_t reply_size,
                                      const void *data, size_t data_size )
{
    if (!connection->direct_reply)
        return horizon_server_write_reply( connection->reply_fd, reply, reply_size, data, data_size );
    if (reply_size > HORIZON_SERVER_FIXED_MESSAGE_SIZE || data_size > connection->direct_size) return -1;
    memset( connection->direct_reply, 0, HORIZON_SERVER_FIXED_MESSAGE_SIZE );
    memcpy( connection->direct_reply, reply, reply_size );
    if (data_size) memcpy( connection->direct_data, data, data_size );
    return 0;
}

#define HORIZON_REQUEST_OWNER() (horizon_server_current ? horizon_server_current->owner : NULL)
#if defined(__SWITCH2__) && !defined(HORIZON_STANDALONE_SYNTAX)
#define HORIZON_PROCESS_REQUESTS
#endif
#include "horizon_wine_handles.h"

static struct horizon_server_handle_entry *horizon_server_find_handle_locked( unsigned int handle )
{
    struct handle_entry *slot;

    /* Wine's handle_to_index discards the two application tag bits. */
    if (handle <= HORIZON_HANDLE_BASE) return NULL;
    slot = get_handle( &horizon_process, handle - HORIZON_HANDLE_BASE );
    return slot ? slot->node : NULL;
}

static unsigned int horizon_reported_access( const struct horizon_server_handle_entry *entry )
{
    const struct horizon_server_object *object = entry->object;
    switch (object->type)
    {
    case HORIZON_SERVER_OBJECT_MAPPING: return object->mapping_access;
    case HORIZON_SERVER_OBJECT_FILE:
    case HORIZON_SERVER_OBJECT_SOCK:
    case HORIZON_SERVER_OBJECT_NAMED_PIPE:
    case HORIZON_SERVER_OBJECT_NSI: return object->file_access;
    default: return entry->access;
    }
}

#if defined(__SWITCH2__) && !defined(HORIZON_STANDALONE_SYNTAX)
#include "horizon_query_server.h"
#else
static unsigned int horizon_mapped_access( int type, unsigned int access )
{
    (void)type;
    return access;
}
#endif

/* Keep stable nodes for enumeration and access rights across table growth. */
static int horizon_server_link_handle_locked( struct horizon_server_handle_entry *entry )
{
    struct handle_table *table = horizon_process.handles;
    unsigned int handle;

    if (!table->entries && !(table->entries = calloc( table->count, sizeof(*table->entries) ))) return 0;
    if (!(handle = alloc_entry( table, entry->object, 0 ))) return 0;
    table->entries[handle_to_index( handle )].node = entry;
    entry->handle = HORIZON_HANDLE_BASE + handle;
    if ((entry->next = horizon_server_handles)) entry->next->pprev = &entry->next;
    entry->pprev = &horizon_server_handles;
    horizon_server_handles = entry;
#if defined(__SWITCH2__) && !defined(HORIZON_STANDALONE_SYNTAX)
    horizon_count_handle_locked( entry->object, 1 );
#endif
    return 1;
}

static void horizon_server_unlink_handle_locked( struct horizon_server_handle_entry *entry )
{
    unsigned int status;

    if ((*entry->pprev = entry->next)) entry->next->pprev = entry->pprev;
#if defined(__SWITCH2__) && !defined(HORIZON_STANDALONE_SYNTAX)
    horizon_count_handle_locked( entry->object, 0 );
#endif
    status = close_handle( &horizon_process, entry->handle - HORIZON_HANDLE_BASE );
    assert( status == STATUS_SUCCESS );
    (void)status;
}

static struct horizon_server_handle_entry *horizon_server_create_handle_for_object_locked(
    struct horizon_server_object *object )
{
    struct horizon_server_handle_entry *entry = calloc( 1, sizeof(*entry) );

    if (!entry) return NULL;
    entry->object = object;
    if (!horizon_server_link_handle_locked( entry ))
    {
        free( entry );
        return NULL;
    }
    if (object->type == HORIZON_SERVER_OBJECT_COMPLETION) object->completion_closed = 0;
    return entry;
}

static struct horizon_server_handle_entry *horizon_server_create_handle_locked( int type )
{
    static unsigned int serial = HORIZON_HANDLE_BASE;
    struct horizon_server_object *object = horizon_new_object( type );
    struct horizon_server_handle_entry *entry;

    if (!object) return NULL;
    object->id = serial += 4;
    entry = horizon_server_create_handle_for_object_locked( object );
    release_object( object );
    return entry;
}

static void horizon_server_unlink_timer_locked( struct horizon_server_object *timer )
{
    struct horizon_server_object **ptr;

    for (ptr = &horizon_server_timers; *ptr; ptr = &(*ptr)->timer_next)
        if (*ptr == timer)
        {
            *ptr = timer->timer_next;
            timer->timer_next = NULL;
            return;
        }
}

/* Byte-range locks, server/fd.c's: held by a file object, on the file its
 * path names, and gone with the object. CorkDeck runs one process, so they
 * only have to hold between the program's own handles. Under
 * horizon_server_objects_mutex. */
struct horizon_file_lock
{
    struct horizon_file_lock *next;
    struct horizon_server_object *owner;
    unsigned long long start, end;  /* end 0: to the end of every file */
    int shared;
};
static struct horizon_file_lock *horizon_file_locks;

static int horizon_file_locks_overlap( const struct horizon_file_lock *lock,
                                       unsigned long long start, unsigned long long end )
{
    if (lock->end && start >= lock->end) return 0;
    if (end && lock->start >= end) return 0;
    return 1;
}

static int horizon_file_lock_same_file( const struct horizon_server_object *a, const struct horizon_server_object *b )
{
    return a == b || (a->file_name && b->file_name && !strcasecmp( a->file_name, b->file_name ));
}

static void horizon_file_locks_release_locked( struct horizon_server_object *owner )
{
    struct horizon_file_lock **ptr = &horizon_file_locks, *lock;

    while ((lock = *ptr))
    {
        if (lock->owner != owner) { ptr = &lock->next; continue; }
        *ptr = lock->next;
        free( lock );
    }
}

static int horizon_server_handle_lock_file( struct horizon_server_connection *connection,
                                            const unsigned char *message )
{
    const struct lock_file_request *request = (const void *)message;
    unsigned long long start = request->offset, end = request->offset + request->count;
    struct lock_file_reply reply = {0};
    struct horizon_server_handle_entry *entry;
    struct horizon_file_lock *lock;
    struct horizon_server_object *object;

    pthread_mutex_lock( &horizon_server_objects_mutex );
    entry = horizon_server_find_handle_locked( request->handle );
    if (!entry) reply.__header.error = HORIZON_STATUS_INVALID_HANDLE;
    else if (entry->object->type != HORIZON_SERVER_OBJECT_FILE) reply.__header.error = HORIZON_STATUS_OBJECT_TYPE_MISMATCH;
    else if (entry->object->file_is_dir || !entry->object->file_name)
        reply.__header.error = HORIZON_STATUS_INVALID_DEVICE_REQUEST;  /* not a regular file */
    else if (end && end < start) reply.__header.error = HORIZON_STATUS_INVALID_PARAMETER;
    else
    {
        object = entry->object;
        for (lock = horizon_file_locks; lock; lock = lock->next)
        {
            if (!horizon_file_lock_same_file( lock->owner, object ) ||
                !horizon_file_locks_overlap( lock, start, end )) continue;
            if (request->shared && (lock->shared || lock->owner == object)) continue;
            /* No object to wait on: STATUS_PENDING with no handle has the
             * client sleep and ask again, as for a Unix lock conflict. */
            reply.__header.error = request->wait ? HORIZON_STATUS_PENDING : HORIZON_STATUS_FILE_LOCK_CONFLICT;
            break;
        }
        if (!lock)
        {
            if (!(lock = calloc( 1, sizeof(*lock) ))) reply.__header.error = HORIZON_STATUS_NO_MEMORY;
            else
            {
                lock->owner = object;
                lock->start = start;
                lock->end = end;
                lock->shared = request->shared;
                lock->next = horizon_file_locks;
                horizon_file_locks = lock;
            }
        }
    }
    pthread_mutex_unlock( &horizon_server_objects_mutex );
    return horizon_server_write_reply( connection->reply_fd, &reply, sizeof(reply), NULL, 0 );
}

static int horizon_server_handle_unlock_file( struct horizon_server_connection *connection,
                                              const unsigned char *message )
{
    const struct unlock_file_request *request = (const void *)message;
    unsigned long long start = request->offset, end = request->offset + request->count;
    struct horizon_server_handle_entry *entry;
    struct horizon_file_lock **ptr, *lock;
    unsigned int status = HORIZON_STATUS_NOT_LOCKED;

    pthread_mutex_lock( &horizon_server_objects_mutex );
    entry = horizon_server_find_handle_locked( request->handle );
    if (!entry) status = HORIZON_STATUS_INVALID_HANDLE;
    else if (entry->object->type != HORIZON_SERVER_OBJECT_FILE) status = HORIZON_STATUS_OBJECT_TYPE_MISMATCH;
    else
    {
        /* the exact range this object locked */
        for (ptr = &horizon_file_locks; (lock = *ptr); ptr = &lock->next)
        {
            if (lock->owner != entry->object || lock->start != start || lock->end != end) continue;
            *ptr = lock->next;
            free( lock );
            status = HORIZON_STATUS_SUCCESS;
            break;
        }
    }
    pthread_mutex_unlock( &horizon_server_objects_mutex );
    return horizon_server_write_status( connection->reply_fd, status );
}

/* Callers hold horizon_server_objects_mutex. */
#ifdef __SWITCH2__
/* Protected by the object lock, just like dir_enum_index. Retain a
 * bounded number of streams so recursive searches leave room for file
 * opens. A non-retained stream can resume by index as before. */
static unsigned horizon_open_cursors;

static void horizon_close_cursor( struct horizon_server_object *object )
{
    if (!object->dir_cursor) return;
    closedir( object->dir_cursor );
    object->dir_cursor = NULL;
    --horizon_open_cursors;
}
#endif

static void horizon_server_free_object( struct horizon_server_object *object )
{
    if (!object) return;
    if (object == horizon_primary_token) horizon_primary_token = NULL;
    if (object == horizon_input_desktop) horizon_input_desktop = NULL;
    if (object->type == HORIZON_SERVER_OBJECT_FILE) horizon_file_locks_release_locked( object );
    if (object->type == HORIZON_SERVER_OBJECT_TIMER) horizon_server_unlink_timer_locked( object );
    if (object->type == HORIZON_SERVER_OBJECT_THREAD)
    {
        struct horizon_server_object **ptr;

        for (ptr = &horizon_server_threads; *ptr; ptr = &(*ptr)->thread_next)
        {
            if (*ptr != object) continue;
            *ptr = object->thread_next;
            __atomic_sub_fetch( &horizon_lifecycle.thread_objects, 1, __ATOMIC_RELAXED );
            break;
        }
    }
    while (object->apc_first)
    {
        struct horizon_user_apc *apc = object->apc_first;

        object->apc_first = apc->next;
        free( apc );
    }
    object->apc_last = NULL;
    horizon_completion_clear( &object->completion );
    if (object->wait_port) release_object( object->wait_port );
    if (object->sock_event) release_object( object->sock_event );
    if (object->file_completion) release_object( object->file_completion );
    horizon_image_cleanup( &object->pe );
    if (object->pe.shared) release_object( object->pe.shared );
    if (object->reg_key) horizon_reg_release( &horizon_registry, object->reg_key );
    if (object->file_fd != -1) close( object->file_fd );
    if (object->file_peer_fd != -1) close( object->file_peer_fd );
#ifdef __SWITCH2__
    horizon_close_cursor( object );
#endif
    free( object->file_name );
    free( object->dir_mask );
    free( object->name ); /* Wine free_object releases the allocation. */
}

static pthread_key_t horizon_sync_thread_key;
static pthread_once_t horizon_sync_thread_once = PTHREAD_ONCE_INIT;
static int horizon_sync_thread_key_valid;
static __thread struct horizon_server_object *horizon_sync_thread;

static void horizon_sync_release_thread( void *ptr )
{
    struct horizon_server_object *thread = ptr;

    horizon_sync_thread = NULL;
    pthread_mutex_lock( &horizon_server_objects_mutex );
    release_object( thread );
    pthread_mutex_unlock( &horizon_server_objects_mutex );
}

#ifdef __SWITCH2__
int horizon_release_worker_sync(void)
{
    if (!horizon_sync_thread) return 0;
    /* On failure the key destructor still owns the reference. */
    if (pthread_setspecific( horizon_sync_thread_key, NULL )) return -1;
    horizon_sync_release_thread( horizon_sync_thread );
    return 0;
}
#endif

static void horizon_sync_init_thread_key(void)
{
    horizon_sync_thread_key_valid = !pthread_key_create( &horizon_sync_thread_key, horizon_sync_release_thread );
}

static struct horizon_server_object *horizon_sync_get_thread_locked( unsigned int tid )
{
    struct horizon_server_object *thread = horizon_sync_thread;

    if (thread && thread->thread.tid == tid) return thread->thread.terminated ? NULL : thread;
    if (thread)
    {
        if (pthread_setspecific( horizon_sync_thread_key, NULL )) return NULL;
        horizon_sync_thread = NULL;
        release_object( thread );
    }
    for (thread = horizon_server_threads; thread; thread = thread->thread_next)
        if (thread->thread.tid == tid && !thread->thread.terminated) break;
    if (!thread || pthread_setspecific( horizon_sync_thread_key, thread )) return NULL;
    grab_object( thread );
    return horizon_sync_thread = thread;
}

static unsigned int horizon_server_errno_status( int error );

static int horizon_server_object_has_handles_locked( const struct horizon_server_object *object )
{
    /* The closing handle stays pinned through the last-handle callback. */
    return horizon_handle_count( object ) > 1;
}

static unsigned int horizon_server_close_object_handle_locked( unsigned int handle )
{
    struct horizon_server_handle_entry *entry;
    struct horizon_server_object *object;
    unsigned int status = HORIZON_STATUS_SUCCESS;

    if (!handle) return HORIZON_STATUS_INVALID_HANDLE;

    if ((entry = horizon_server_find_handle_locked( handle )))
    {
        handle = entry->handle; /* close callbacks use the canonical table value */
        /* Active Win32 desktop and station handles are not closable. */
        if (!horizon_process.exiting && (handle == horizon_thread_desktop || handle == horizon_process_winstation ||
            (horizon_handle_flags_locked( handle, 0, 0 ) & HANDLE_FLAG_PROTECT_FROM_CLOSE)))
            return STATUS_HANDLE_NOT_CLOSABLE;
        object = entry->object;
        if (object) horizon_sync_notify_object_locked( object, 0 );
        /* What waits on a socket that is closed ends, as wineserver ends it. */
        if (object && (object->type == HORIZON_SERVER_OBJECT_SOCK ||
                       object->type == HORIZON_SERVER_OBJECT_NAMED_PIPE) && horizon_asyncs.head &&
            horizon_async_cancel( &horizon_asyncs, horizon_process.id, handle, 0, 0, horizon_async_now(), 1 ))
            horizon_sync_notify_async_locked();
        /* server/completion.c's close_handle: closing a port's last handle
         * abandons the waits on it. */
        if (object && object->type == HORIZON_SERVER_OBJECT_COMPLETION &&
            !horizon_server_object_has_handles_locked( object ))
        {
            object->completion_closed = 1;
            horizon_sync_notify_object_locked( object, 1 );
        }
        if (object && object->reg_key)
            horizon_reg_handle_closed( &horizon_registry, object->reg_key, handle );
        if (object && horizon_ref_count( object ) == 1)
        {
            /* DeleteFileW opens with DELETE_ON_CLOSE, then closes. Defer until
             * the last duplicate handle releases this file object. */
            if (object->type == HORIZON_SERVER_OBJECT_FILE &&
                ((object->file_options & 0x00001000u) || object->file_delete) && object->file_name)
            {
                int ret, error;
                /* Horizon's filesystem cannot delete an open file. Release
                 * this object's descriptor before removing its path. */
                if (object->file_fd != -1)
                {
                    ret = close( object->file_fd );
                    object->file_fd = -1;
                    if (ret == -1) status = horizon_server_errno_status( errno );
                }
                ret = object->file_is_dir ? rmdir( object->file_name ) : unlink( object->file_name );
                error = ret == -1 ? errno : 0;
                if (error && error != ENOENT) status = horizon_server_errno_status( error );
                horizon_trace( "[HZFILE] delete result=%d errno=%d", ret, error );
                horizon_trace( "[HZFILE] delete-on-close path=%s status=%08x",
                               object->file_name, status );
            }
        }
        horizon_server_unlink_handle_locked( entry );
        free( entry );
        return status;
    }
    return HORIZON_STATUS_INVALID_HANDLE;
}

#include "horizon_process_identity.h"
#ifdef __SWITCH2__
static long long horizon_server_now(void);
/* The last connection is gone. No guest can collect pending APCs. */
static void horizon_drop_process_asyncs_locked( unsigned int pid )
{
    struct horizon_async *async, *next;
    for (async = horizon_asyncs.head; async; async = next)
    {
        next = async->next;
        if (async->owner_pid != pid) continue;
        if (async->state == HORIZON_ASYNC_READY)
            __atomic_sub_fetch( &horizon_asyncs.ready, 1, __ATOMIC_RELAXED );
        horizon_async_remove( &horizon_asyncs, async );
        horizon_server_async_free_locked( async );
    }
}

#include "horizon_wine_process.h"
#endif

static unsigned int horizon_server_close_object_handle( unsigned int handle )
{
    unsigned int status;
    pthread_mutex_lock( &horizon_server_objects_mutex );
    status = horizon_server_close_object_handle_locked( handle );
    pthread_mutex_unlock( &horizon_server_objects_mutex );
    return status;
}

/* Generic mapping and implied rights from server/process.c. */
static unsigned int horizon_process_map_access( unsigned int access )
{
    if (access & 0x80000000u) access |= 0x00020410u;
    if (access & 0x40000000u) access |= 0x00020beau;
    if (access & 0x20000000u) access |= 0x00121001u;
    if (access & 0x12000000u) access |= HORIZON_PROCESS_ALL_ACCESS;
    access &= ~0xf2000000u;
    if (access & 0x0400u) access |= HORIZON_PROCESS_QUERY_LIMITED_INFORMATION;
    if (access & 0x0200u) access |= 0x2000u;
    if ((access & 0x0028u) == 0x0028u) access |= HORIZON_PROCESS_QUERY_LIMITED_INFORMATION;
    return access;
}

static unsigned int horizon_check_process_access( unsigned int handle, unsigned int access )
{
    struct horizon_server_handle_entry *entry;
    unsigned int status = HORIZON_STATUS_SUCCESS;

    pthread_mutex_lock( &horizon_server_objects_mutex );
    if (handle != HORIZON_CURRENT_PROCESS_HANDLE)
    {
        if (!(entry = horizon_server_find_handle_locked( handle ))) status = HORIZON_STATUS_INVALID_HANDLE;
        else if (entry->object->type != HORIZON_SERVER_OBJECT_PROCESS) status = HORIZON_STATUS_OBJECT_TYPE_MISMATCH;
        else if ((entry->access & access) != access) status = HORIZON_STATUS_ACCESS_DENIED;
        /* These callers use local memory, image paths or debugger state. */
        else if (entry->object->process != &horizon_process) status = HORIZON_STATUS_NOT_SUPPORTED;
    }
    pthread_mutex_unlock( &horizon_server_objects_mutex );
    return status;
}

static unsigned int horizon_check_process_query( unsigned int handle )
{
    return horizon_check_process_access( handle, HORIZON_PROCESS_QUERY_LIMITED_INFORMATION );
}

unsigned int horizon_query_process_affinity( unsigned int handle, ULONG_PTR *mask )
{
    unsigned int status;
    if (!mask) return HORIZON_STATUS_ACCESS_VIOLATION;
    status = horizon_check_process_query( handle );
    if (!status) *mask = horizon_get_system_affinity_mask();
    return status;
}

#if defined(__SWITCH2__) && !defined(HORIZON_STANDALONE_SYNTAX)
/* The launcher creates one root process. As in server/process.c, it starts
 * with child debugging enabled. This policy is separate from attachment. */
unsigned int horizon_query_process_debug( unsigned int handle, PROCESSINFOCLASS cls, void *out )
{
    unsigned int status = horizon_check_process_query( handle );
    u64 attached;

    if (status) return status;
    if (cls == ProcessDebugFlags)
    {
        *(DWORD *)out = TRUE; /* root process, no PROCESS_CREATE_FLAGS_NO_DEBUG_INHERIT */
        return STATUS_SUCCESS;
    }
    if (cls != ProcessDebugPort) return STATUS_INVALID_INFO_CLASS;
    /* A native debugger can be attached independently of the Wine PEB.
     * Propagate kernel errors instead of guessing the attachment state. */
    if (R_FAILED( svcGetInfo( &attached, InfoType_DebuggerAttached, INVALID_HANDLE, 0 ) ))
        return STATUS_UNSUCCESSFUL;
    *(DWORD_PTR *)out = attached || (peb && peb->BeingDebugged) ? ~(DWORD_PTR)0 : 0;
    return STATUS_SUCCESS;
}
#endif

#ifdef __SWITCH2__
/* Take the thread and handle census under one lock. Never read a caller's
 * image name or write a guest buffer while holding the server object lock. */
unsigned int horizon_process_snapshot( unsigned int pid, const WCHAR *name, unsigned int chars,
                                       BOOL extended, void *info, ULONG size, ULONG *length )
{
    const size_t stride = extended ? sizeof(SYSTEM_EXTENDED_THREAD_INFORMATION) : sizeof(SYSTEM_THREAD_INFORMATION);
    struct horizon_server_object *obj;
    struct process *owner;
    SYSTEM_PROCESS_INFORMATION *proc;
    unsigned int count = 0, index = 0;
    size_t bytes;
    WCHAR *dest;

    *length = 0;
    if (chars > 32766 || (chars && !name)) return STATUS_INVALID_PARAMETER;
    pthread_mutex_lock( &horizon_server_objects_mutex );
    for (obj = horizon_server_threads; obj; obj = obj->thread_next)
        if (obj->thread.pid == pid && !obj->thread.is_system && !obj->thread.terminated) count++;
    bytes = (offsetof(SYSTEM_PROCESS_INFORMATION,ti) + count * stride + (chars + 1) * sizeof(WCHAR) + 7) & ~(size_t)7;
    *length = bytes;
    if (bytes > size || !info)
    {
        pthread_mutex_unlock( &horizon_server_objects_mutex );
        return bytes > size ? STATUS_INFO_LENGTH_MISMATCH : STATUS_ACCESS_VIOLATION;
    }
    if (!(proc = calloc( 1, bytes )))
    {
        pthread_mutex_unlock( &horizon_server_objects_mutex );
        return STATUS_NO_MEMORY;
    }
    proc->UniqueProcessId = ULongToHandle( pid );
    proc->SessionId = 1;
    proc->dwBasePriority = 8;
    proc->dwThreadCount = count;
    owner = horizon_find_process_locked( pid );
    if (!owner && !horizon_root_process.id) owner = &horizon_root_process;
    if (owner)
    {
        proc->ParentProcessId = ULongToHandle( owner->parent_id );
        for (int i = 0; i <= owner->handles->last; ++i)
            if (owner->handles->entries[i].ptr) proc->HandleCount++;
    }
    for (obj = horizon_server_threads; obj; obj = obj->thread_next)
    {
        struct horizon_thread_state *t = &obj->thread;
        SYSTEM_THREAD_INFORMATION *ti;
        if (t->pid != pid || t->is_system || t->terminated) continue;
        /* Threads are linked newest first. Return the initial thread first. */
        ti = (SYSTEM_THREAD_INFORMATION *)((BYTE *)proc->ti + (count - ++index) * stride);
        ti->ClientId.UniqueProcess = proc->UniqueProcessId;
        ti->ClientId.UniqueThread = ULongToHandle( t->tid );
        ti->CreateTime.QuadPart = t->creation_time;
        ti->StartAddress = (void *)(ULONG_PTR)t->entry;
        ti->dwBasePriority = t->base_priority;
        ti->dwCurrentPriority = t->priority;
        if (extended)
        {
            SYSTEM_EXTENDED_THREAD_INFORMATION *ext = (void *)ti;
            ext->Win32StartAddress = ti->StartAddress;
            ext->TebBase = (void *)(ULONG_PTR)t->teb;
        }
    }
    pthread_mutex_unlock( &horizon_server_objects_mutex );
    if (count) proc->CreationTime = proc->ti[0].CreateTime;
    dest = (WCHAR *)((BYTE *)proc->ti + count * stride);
    proc->ProcessName.Buffer = (WCHAR *)((BYTE *)info + ((BYTE *)dest - (BYTE *)proc));
    proc->ProcessName.Length = chars * sizeof(WCHAR);
    proc->ProcessName.MaximumLength = (chars + 1) * sizeof(WCHAR);
    if (chars) memcpy( dest, name, chars * sizeof(WCHAR) );
    memcpy( info, proc, bytes );
    free( proc );
    return STATUS_SUCCESS;
}
#endif

static unsigned int horizon_link_read_access( unsigned int access, unsigned int *mapped )
{
    /* GENERIC_READ / MAXIMUM_ALLOWED -> READ_CONTROL | SYMBOLIC_LINK_QUERY */
    if (access & 0x82000000u) access = (access & ~0x82000000u) | 0x20001;
    if (access & ~0x20001u) return HORIZON_STATUS_ACCESS_DENIED;
    *mapped = access;
    return 0;
}

static unsigned int horizon_token_map_access( unsigned int access, unsigned int *mapped )
{
    const unsigned int read = 0x00020008u; /* READ_CONTROL | TOKEN_QUERY */
    unsigned int supported = read;
#if defined(__SWITCH2__) && !defined(HORIZON_STANDALONE_SYNTAX)
    supported |= 0x20u; /* TOKEN_ADJUST_PRIVILEGES on the empty guest token */
#endif
    if (access & 0x80000000u) access = (access & ~0x80000000u) | read;
    if (access & 0x02000000u) access = (access & ~0x02000000u) | supported;
    if (access & ~supported) return HORIZON_STATUS_ACCESS_DENIED;
    *mapped = access;
    return 0;
}

static unsigned int horizon_server_duplicate_object_handle_locked( unsigned int handle, unsigned int access,
                                                             unsigned int options, unsigned int *new_handle )
{
    struct horizon_server_handle_entry *entry;
    struct horizon_server_handle_entry *duplicate;
    unsigned int source_access = HORIZON_THREAD_ALL_ACCESS;

    *new_handle = 0;
    if (!handle) return HORIZON_STATUS_INVALID_HANDLE;

    duplicate = calloc( 1, sizeof(*duplicate) );
    if (!duplicate) return HORIZON_STATUS_NO_MEMORY;

    if (handle == HORIZON_CURRENT_PROCESS_HANDLE)
    {
        if ((entry = horizon_open_current_process_locked()))
        {
            entry->access = options & DUPLICATE_SAME_ACCESS ? HORIZON_PROCESS_ALL_ACCESS : horizon_process_map_access( access );
            *new_handle = entry->handle;
        }
        free( duplicate );
        return entry ? HORIZON_STATUS_SUCCESS : HORIZON_STATUS_NO_MEMORY;
    }
    if (handle == HORIZON_CURRENT_THREAD_HANDLE && horizon_server_current &&
        horizon_server_current->thread)
    {
        duplicate->object = horizon_server_current->thread;
    }
    else if (!(entry = horizon_server_find_handle_locked( handle )))
    {
        free( duplicate );
        return HORIZON_STATUS_INVALID_HANDLE;
    }
    else
    {
        duplicate->object = entry->object;
        source_access = entry->access;
        duplicate->access = options & DUPLICATE_SAME_ACCESS ? source_access : access;
    }

    if (duplicate->object->type == HORIZON_SERVER_OBJECT_THREAD)
        duplicate->access = options & DUPLICATE_SAME_ACCESS ? source_access :
                                   horizon_thread_map_access( access );
    else if (duplicate->object->type == HORIZON_SERVER_OBJECT_PROCESS)
        duplicate->access = options & DUPLICATE_SAME_ACCESS ? source_access : horizon_process_map_access( access );
    else if (duplicate->object->type == HORIZON_SERVER_OBJECT_TOKEN ||
             duplicate->object->type == HORIZON_SERVER_OBJECT_SYMLINK)
    {
        unsigned int requested = options & DUPLICATE_SAME_ACCESS ? source_access : access;
        unsigned int status = duplicate->object->type == HORIZON_SERVER_OBJECT_TOKEN ?
                              horizon_token_map_access( requested, &duplicate->access ) :
                              horizon_link_read_access( requested, &duplicate->access );
        if (!status && duplicate->object->type == HORIZON_SERVER_OBJECT_TOKEN &&
            (duplicate->access & ~source_access)) status = HORIZON_STATUS_ACCESS_DENIED;
        if (status)
        {
            free( duplicate );
            return status;
        }
    }
    else if (!(options & DUPLICATE_SAME_ACCESS) &&
             (duplicate->object->type == HORIZON_SERVER_OBJECT_EVENT ||
              duplicate->object->type == HORIZON_SERVER_OBJECT_MUTEX ||
              duplicate->object->type == HORIZON_SERVER_OBJECT_SEMAPHORE ||
              duplicate->object->type == HORIZON_SERVER_OBJECT_TIMER))
        duplicate->access = horizon_mapped_access( duplicate->object->type, access );
    if (!horizon_server_link_handle_locked( duplicate ))
    {
        free( duplicate );
        return HORIZON_STATUS_NO_MEMORY;
    }
    *new_handle = duplicate->handle;
    return HORIZON_STATUS_SUCCESS;
}

static unsigned int horizon_server_parse_object_attributes( const unsigned char *data,
                                                            unsigned int data_size,
                                                            struct horizon_object_name *name )
{
    const struct object_attributes *attributes;
    unsigned int name_offset;

    memset( name, 0, sizeof(*name) );
    if (!data_size) return HORIZON_STATUS_SUCCESS;
    if (data_size < sizeof(*attributes)) return HORIZON_STATUS_INVALID_PARAMETER;

    attributes = (const void *)data;
    if (attributes->sd_len > data_size - sizeof(*attributes))
        return HORIZON_STATUS_INVALID_PARAMETER;
    name_offset = sizeof(*attributes) + attributes->sd_len;
    if (attributes->name_len > data_size - name_offset)
        return HORIZON_STATUS_INVALID_PARAMETER;

    name->rootdir = attributes->rootdir;
    name->attributes = attributes->attributes;
    name->name = data + name_offset;
    name->name_len = attributes->name_len;
    return HORIZON_STATUS_SUCCESS;
}

static unsigned int horizon_server_parse_open_name( const unsigned char *message,
                                                    const unsigned char *data,
                                                    unsigned int data_size,
                                                    struct horizon_object_name *name )
{
    const struct open_event_request *request = (const void *)message;

    memset( name, 0, sizeof(*name) );
    name->rootdir = request->rootdir;
    name->attributes = request->attributes;
    name->access = request->access;
    name->name = data;
    name->name_len = data_size;
    return HORIZON_STATUS_SUCCESS;
}

static unsigned int horizon_server_object_attributes_size( const unsigned char *data,
                                                           unsigned int data_size,
                                                           unsigned int *attr_size )
{
    const struct object_attributes *attributes;
    unsigned int size;

    *attr_size = 0;
    if (!data_size) return HORIZON_STATUS_SUCCESS;
    if (data_size < sizeof(*attributes)) return HORIZON_STATUS_INVALID_PARAMETER;

    attributes = (const void *)data;
    if (attributes->sd_len > data_size - sizeof(*attributes))
        return HORIZON_STATUS_INVALID_PARAMETER;
    size = sizeof(*attributes) + attributes->sd_len;
    if (attributes->name_len > data_size - size)
        return HORIZON_STATUS_INVALID_PARAMETER;
    size = (size + attributes->name_len + 3) & ~3u;
    if (size > data_size) return HORIZON_STATUS_INVALID_PARAMETER;

    *attr_size = size;
    return HORIZON_STATUS_SUCCESS;
}

static unsigned int horizon_server_errno_status( int error )
{
    switch (error)
    {
    case 0:
        return HORIZON_STATUS_SUCCESS;
    case EACCES:
    case EPERM:
        return HORIZON_STATUS_ACCESS_DENIED;
    case EEXIST:
        return HORIZON_STATUS_OBJECT_NAME_COLLISION;
    case ENOENT:
        return HORIZON_STATUS_NO_SUCH_FILE;
    case ENOTDIR:
        return HORIZON_STATUS_OBJECT_PATH_NOT_FOUND;
    case EMFILE:
    case ENFILE:
        return HORIZON_STATUS_TOO_MANY_OPENED_FILES;
    case ENOMEM:
        return HORIZON_STATUS_NO_MEMORY;
    default:
        return HORIZON_STATUS_INVALID_PARAMETER;
    }
}

/* Shared images live in Horizon memory files. Use Wine section sizing and
 * the server's packed layout, with bounded native buffers for SD I/O. */
static unsigned int horizon_create_shared_image( struct mapping *mapping, size_t align_mask,
                                                  int fd, IMAGE_SECTION_HEADER *sec, unsigned int count )
{
    struct horizon_server_object *object;
    struct horizon_memfile *memfile;
    size_t total = 0, pos = 0, span, bytes;
    off_t offset;
    char *buffer = NULL;
    unsigned int i, status = STATUS_SUCCESS;
    int shared_fd;
    const unsigned int flags = IMAGE_SCN_MEM_SHARED | IMAGE_SCN_MEM_WRITE;

    for (i = 0; i < count; ++i)
    {
        if ((sec[i].Characteristics & flags) != flags) continue;
        get_section_sizes( &sec[i], align_mask, &span, &offset, &bytes );
        if (!span || span > mapping->image.map_size - total) return STATUS_INVALID_IMAGE_FORMAT;
        total += span;
    }
    if (!total) return STATUS_SUCCESS;
    if ((shared_fd = horizon_memfile_create( total, 0 )) == -1)
        return horizon_server_errno_status( errno );
    if (!(memfile = horizon_memfile_from_fd( shared_fd )) || !(buffer = malloc( 0x10000 )))
    {
        status = STATUS_NO_MEMORY;
        goto done;
    }
    for (i = 0; i < count; ++i)
    {
        size_t copied = 0;
        if ((sec[i].Characteristics & flags) != flags) continue;
        get_section_sizes( &sec[i], align_mask, &span, &offset, &bytes );
        while (sec[i].PointerToRawData && copied < bytes)
        {
            size_t chunk = min( bytes - copied, 0x10000 );
            ssize_t n = horizon_image_pread( fd, buffer, chunk, offset + copied );
            if (!n && bytes - copied < 0x200) break;
            if (n <= 0)
            {
                status = STATUS_INVALID_IMAGE_FORMAT;
                goto done;
            }
            if (horizon_memfile_pwrite( memfile, buffer, n, pos + copied ) != n)
            {
                status = STATUS_NO_MEMORY;
                goto done;
            }
            copied += n;
        }
        pos += span;
    }

    pthread_mutex_lock( &horizon_server_objects_mutex );
    object = horizon_new_object( HORIZON_SERVER_OBJECT_FILE );
    pthread_mutex_unlock( &horizon_server_objects_mutex );
    if (!object)
    {
        status = HORIZON_STATUS_NO_MEMORY;
        goto done;
    }
    object->file_fd = shared_fd;
    object->file_peer_fd = -1;
    object->file_access = FILE_READ_DATA | FILE_WRITE_DATA;
    mapping->shared = object;
    shared_fd = -1;

done:
    free( buffer );
    if (shared_fd != -1) close( shared_fd );
    return status;
}

static int build_shared_mapping( struct mapping *mapping, size_t align_mask, int fd,
                                 IMAGE_SECTION_HEADER *sec, unsigned int count )
{
    mapping->shared_status = horizon_create_shared_image( mapping, align_mask, fd, sec, count );
    return !mapping->shared_status;
}

static unsigned int horizon_server_utf16_name_len( const char *name )
{
    return name ? strlen( name ) * sizeof(unsigned short) : 0;
}

static void horizon_server_write_utf16_name( unsigned char *dst, const char *name )
{
    unsigned short *wide = (unsigned short *)dst;

    for (; name && *name; name++, wide++)
        *wide = (unsigned char)*name;
}

static unsigned int horizon_server_file_open_flags( const struct create_file_request *request,
                                                    int *flags )
{
    *flags = horizon_file_access_mode( request->access );

    switch (request->create)
    {
    case FILE_CREATE:
        *flags |= O_CREAT | O_EXCL;
        break;
    case FILE_OPEN:
        break;
    case FILE_OPEN_IF:
        *flags |= O_CREAT;
        break;
    case FILE_OVERWRITE:
        *flags |= O_TRUNC;
        break;
    case FILE_OVERWRITE_IF:
    case FILE_SUPERSEDE:
        *flags |= O_CREAT | O_TRUNC;
        break;
    default:
        return HORIZON_STATUS_INVALID_PARAMETER;
    }

    return HORIZON_STATUS_SUCCESS;
}

static int horizon_utf16_name_equals( const unsigned char *, unsigned int,
                                      const unsigned char *, unsigned int );

/* Resolve directory handles and absolute NT paths to the same (scope, leaf)
 * pair on create and open. Do not retain a numeric directory handle after
 * the caller closes it. Bare Win32 names refer to the current session. */
static struct horizon_object_name horizon_canonical_name_locked( int type,
                                                                 const struct horizon_object_name *input )
{
    struct horizon_object_name name = *input;
    struct horizon_server_handle_entry *entry;
    int dir = HORIZON_OBJECT_DIR_NONE;

    if (!name.name_len) return name;
    if (name.rootdir && (entry = horizon_server_find_handle_locked( name.rootdir )) &&
        entry->object->type == HORIZON_SERVER_OBJECT_DIRECTORY)
        dir = entry->object->directory;
#ifdef __SWITCH2__
    if (type == HORIZON_SERVER_OBJECT_NAMED_PIPE || type == HORIZON_SERVER_OBJECT_DESKTOP ||
        type == HORIZON_SERVER_OBJECT_WINSTATION || (name.name_len & 1)) return name;
    if (!name.rootdir && name.name[0] == '\\' && !name.name[1])
    {
        unsigned int pos = name.name_len;
        while (pos && (name.name[pos - 2] != '\\' || name.name[pos - 1])) pos -= 2;
        if (!pos || pos == name.name_len) return name;
        dir = horizon_object_dir_from_path( name.name, pos - 2 );
        if (dir != HORIZON_OBJECT_DIR_NAMED_OBJECTS && dir != HORIZON_OBJECT_DIR_GLOBAL_NAMED_OBJECTS)
            return name;
        name.name += pos;
        name.name_len -= pos;
    }
    else
    {
        unsigned int pos = 0;
        if (!name.rootdir) dir = HORIZON_OBJECT_DIR_NAMED_OBJECTS;
        while (pos < name.name_len && (name.name[pos] != '\\' || name.name[pos + 1])) pos += 2;
        if (pos + 2 < name.name_len)
        {
            int subdir = horizon_named_subdir( dir, name.name, pos );
            if (subdir)
            {
                dir = subdir;
                name.name += pos + 2;
                name.name_len -= pos + 2;
            }
        }
    }
    name.global_name = dir == HORIZON_OBJECT_DIR_GLOBAL_NAMED_OBJECTS;
#else
    (void)type;
#endif
    if (dir == HORIZON_OBJECT_DIR_NAMED_OBJECTS || dir == HORIZON_OBJECT_DIR_GLOBAL_NAMED_OBJECTS)
        name.rootdir = 0;
    return name;
}

static struct horizon_server_object *horizon_server_find_named_object_any_locked(
    int type, const struct horizon_object_name *input )
{
    struct horizon_server_handle_entry *entry;
    struct horizon_object_name name = horizon_canonical_name_locked( type, input );

    if (!name.name_len) return NULL;
    for (entry = horizon_server_handles; entry; entry = entry->next)
    {
        struct horizon_server_object *object = entry->object;
        if (object->rootdir != name.rootdir || object->global_name != name.global_name ||
            object->name_len != name.name_len) continue;
#ifdef __SWITCH2__
        if (name.attributes & 0x40 /* OBJ_CASE_INSENSITIVE */)
        {
            if (horizon_utf16_name_equals( object->name, object->name_len, name.name, name.name_len )) return object;
            continue;
        }
#endif
        if (!memcmp( object->name, name.name, name.name_len )) return object;
    }
    return NULL;
}

static unsigned int horizon_server_set_object_name( struct horizon_server_object *object,
                                                    const struct horizon_object_name *input )
{
    struct horizon_object_name name = horizon_canonical_name_locked( object->type, input );
    if (!name.name_len) return HORIZON_STATUS_SUCCESS;

    object->name = malloc( name.name_len );
    if (!object->name) return HORIZON_STATUS_NO_MEMORY;
    memcpy( object->name, name.name, name.name_len );
    object->name_len = name.name_len;
    object->rootdir = name.rootdir;
    object->global_name = name.global_name;
    return HORIZON_STATUS_SUCCESS;
}

static unsigned int horizon_server_create_named_object_handle_locked(
    int type, const struct horizon_object_name *name, struct horizon_server_handle_entry **entry )
{
    struct horizon_server_object *object;

    *entry = NULL;
    if ((object = horizon_server_find_named_object_any_locked( type, name )))
    {
        if (object->type != type) return HORIZON_STATUS_OBJECT_TYPE_MISMATCH;
        if (!(*entry = horizon_server_create_handle_for_object_locked( object )))
            return HORIZON_STATUS_NO_MEMORY;
        horizon_inherit_handle_locked( (*entry)->handle, name->attributes );
        return HORIZON_STATUS_OBJECT_NAME_EXISTS;
    }

    if (!(*entry = horizon_server_create_handle_locked( type )))
        return HORIZON_STATUS_NO_MEMORY;
    if (horizon_server_set_object_name( (*entry)->object, name ) != HORIZON_STATUS_SUCCESS)
    {
        struct horizon_server_handle_entry *failed = *entry;

        horizon_server_unlink_handle_locked( failed );
        free( failed );
        *entry = NULL;
        return HORIZON_STATUS_NO_MEMORY;
    }
    horizon_inherit_handle_locked( (*entry)->handle, name->attributes );
    return HORIZON_STATUS_SUCCESS;
}

static unsigned int horizon_server_open_named_object_handle( int type,
                                                            const struct horizon_object_name *name,
                                                            unsigned int *handle )
{
    struct horizon_server_object *object;
    struct horizon_server_handle_entry *entry;

    *handle = 0;
    if (!name->name_len) return HORIZON_STATUS_OBJECT_NAME_NOT_FOUND;

    pthread_mutex_lock( &horizon_server_objects_mutex );
    object = horizon_server_find_named_object_any_locked( type, name );
    if (!object || object->type != type)
    {
        pthread_mutex_unlock( &horizon_server_objects_mutex );
        return object ? HORIZON_STATUS_OBJECT_TYPE_MISMATCH : HORIZON_STATUS_OBJECT_NAME_NOT_FOUND;
    }
    entry = horizon_server_create_handle_for_object_locked( object );
    if (entry)
    {
        horizon_inherit_handle_locked( entry->handle, name->attributes );
        entry->access = horizon_mapped_access( type, name->access );
        *handle = entry->handle;
    }
    pthread_mutex_unlock( &horizon_server_objects_mutex );
    return entry ? HORIZON_STATUS_SUCCESS : HORIZON_STATUS_NO_MEMORY;
}

static unsigned int horizon_server_create_object_handle( int type, unsigned int *handle )
{
    struct horizon_server_handle_entry *entry;

    *handle = 0;
    pthread_mutex_lock( &horizon_server_objects_mutex );
    entry = horizon_server_create_handle_locked( type );
    if (entry) *handle = entry->handle;
    pthread_mutex_unlock( &horizon_server_objects_mutex );
    return entry ? HORIZON_STATUS_SUCCESS : HORIZON_STATUS_NO_MEMORY;
}

static unsigned char horizon_ascii_tolower( unsigned char ch )
{
    if (ch >= 'A' && ch <= 'Z') return ch - 'A' + 'a';
    return ch;
}

static int horizon_utf16_name_equals( const unsigned char *left, unsigned int left_len,
                                      const unsigned char *right, unsigned int right_len )
{
    unsigned int i;

    if (left_len != right_len) return 0;
    if (left_len & 1) return 0;
    for (i = 0; i < left_len; i += 2)
    {
        if (left[i + 1] || right[i + 1])
        {
            if (left[i] != right[i] || left[i + 1] != right[i + 1]) return 0;
        }
        else if (horizon_ascii_tolower( left[i] ) != horizon_ascii_tolower( right[i] ))
            return 0;
    }
    return 1;
}

static int horizon_utf16_name_equals_ascii( const unsigned char *name, unsigned int name_len,
                                            const char *ascii )
{
    unsigned int i;

    for (i = 0; ascii[i]; i++) {}
    if (name_len != i * sizeof(unsigned short)) return 0;
    for (i = 0; ascii[i]; i++)
    {
        if (name[i * 2 + 1]) return 0;
        if (horizon_ascii_tolower( name[i * 2] ) != horizon_ascii_tolower( ascii[i] )) return 0;
    }
    return 1;
}

static int horizon_utf16_name_has_ascii_suffix( const unsigned char *name, unsigned int name_len,
                                                const char *suffix )
{
    unsigned int suffix_len, offset;

    for (suffix_len = 0; suffix[suffix_len]; suffix_len++) {}
    suffix_len *= sizeof(unsigned short);
    if (name_len < suffix_len) return 0;
    offset = name_len - suffix_len;
    return horizon_utf16_name_equals_ascii( name + offset, suffix_len, suffix );
}

static unsigned int horizon_utf16_from_ascii( unsigned char *buffer, unsigned int buffer_size,
                                              const char *ascii )
{
    unsigned int i;

    for (i = 0; ascii[i] && i * 2 + 1 < buffer_size; i++)
    {
        buffer[i * 2] = ascii[i];
        buffer[i * 2 + 1] = 0;
    }
    return i * sizeof(unsigned short);
}

WCHAR horizon_atom_lower( WCHAR ch )
{
    return ntdll_towlower( ch );
}

static unsigned int horizon_server_ensure_session_locked(void)
{
    char path[128];
    int fd;

    if (horizon_session_fd != -1) return HORIZON_STATUS_SUCCESS;
    if (!(horizon_session_data = calloc( 1, HORIZON_SESSION_MAPPING_SIZE )))
        return HORIZON_STATUS_NO_MEMORY;

    snprintf( path, sizeof(path), "sdmc:/switch/wine/wine-nx-session-%u.shm", (unsigned int)getpid() );
    fd = open( path, O_RDWR | O_CREAT | O_TRUNC, 0600 );
    if (fd == -1)
    {
        snprintf( path, sizeof(path), "wine-nx-session-%u.shm", (unsigned int)getpid() );
        fd = open( path, O_RDWR | O_CREAT | O_TRUNC, 0600 );
    }
    if (fd == -1)
    {
        free( horizon_session_data );
        horizon_session_data = NULL;
        return horizon_server_errno_status( errno );
    }
    if (ftruncate( fd, HORIZON_SESSION_MAPPING_SIZE ) == -1)
    {
        static const char zero;

        if (lseek( fd, HORIZON_SESSION_MAPPING_SIZE - 1, SEEK_SET ) == (off_t)-1 ||
            write( fd, &zero, 1 ) != 1)
        {
            unsigned int status = horizon_server_errno_status( errno );

            close( fd );
            free( horizon_session_data );
            horizon_session_data = NULL;
            return status;
        }
    }
    horizon_session_fd = fd;
    return HORIZON_STATUS_SUCCESS;
}

static unsigned int horizon_server_flush_session_range_locked( unsigned long long offset,
                                                               unsigned long long size )
{
    struct horizon_session_view *view;
    shared_object_t *object = NULL;

    if (!size) return HORIZON_STATUS_SUCCESS;
    if (offset > HORIZON_SESSION_MAPPING_SIZE || size > HORIZON_SESSION_MAPPING_SIZE - offset)
        return HORIZON_STATUS_INVALID_PARAMETER;
    if (offset >= sizeof(session_shm_t))
    {
        if (size < offsetof(shared_object_t, shm)) return HORIZON_STATUS_INVALID_PARAMETER;
        object = (shared_object_t *)(horizon_session_data + offset);
        object->seq += 2;
    }
    /* Horizon cannot share the mapping, so each client view gets a copy. The
     * backing file is not updated: views are filled from memory when they
     * register (horizon_server_note_session_view_locked), and writing the SD
     * card on every cursor move or queue change was slow. */
    for (view = horizon_session_views; view; view = view->next)
    {
        unsigned long long start = offset > view->offset ? offset : view->offset;
        unsigned long long end = offset + size < view->offset + view->size ? offset + size : view->offset + view->size;

        if (start >= end) continue;
        if (object)
        {
            shared_object_t *dest;

            if (start != offset || end != offset + size) continue;
            dest = (void *)(ULONG_PTR)(view->base + offset - view->offset);
            __atomic_store_n( &dest->seq, object->seq - 1, __ATOMIC_RELAXED );
            __atomic_thread_fence( __ATOMIC_SEQ_CST );
            memcpy( (char *)dest + sizeof(dest->seq), (char *)object + sizeof(object->seq),
                    size - sizeof(object->seq) );
            __atomic_store_n( &dest->seq, object->seq, __ATOMIC_RELEASE );
        }
        else memcpy( (void *)(ULONG_PTR)(view->base + start - view->offset),
                     horizon_session_data + start, end - start );
    }
    return HORIZON_STATUS_SUCCESS;
}

static unsigned int horizon_server_alloc_shared_object_locked( unsigned long long shm_size,
                                                               struct obj_locator *locator )
{
    shared_object_t *object;
    unsigned long long offset, size;
    unsigned int status;

    memset( locator, 0, sizeof(*locator) );
    if ((status = horizon_server_ensure_session_locked())) return status;

    offset = (horizon_session_used + 7) & ~7ull;
    size = offsetof( shared_object_t, shm ) + max( shm_size, sizeof(object_shm_t) );
    size = (size + 7) & ~7ull;
    if (!shm_size || offset + size > HORIZON_SESSION_MAPPING_SIZE)
        return HORIZON_STATUS_NO_MEMORY;

    object = (shared_object_t *)(horizon_session_data + offset);
    memset( (void *)object, 0, size );
    object->id = ++horizon_session_next_id;
    horizon_session_used = offset + size;
    locator->id = object->id;
    locator->offset = offset;
    return horizon_server_flush_session_range_locked( offset, size );
}

static shared_object_t *horizon_server_shared_object_locked( struct obj_locator locator )
{
    if (!locator.id || locator.offset + sizeof(shared_object_t) > HORIZON_SESSION_MAPPING_SIZE)
        return NULL;
    return (shared_object_t *)(horizon_session_data + locator.offset);
}

static unsigned int horizon_server_flush_input_locked( input_shm_t *input )
{
    return horizon_server_flush_session_range_locked(
        (unsigned char *)input - horizon_session_data - offsetof( shared_object_t, shm ),
        offsetof( shared_object_t, shm ) + sizeof(input_shm_t) );
}

static struct horizon_thread_input *horizon_server_thread_input_locked( unsigned int tid, int create )
{
    struct horizon_thread_input *input, *free_input = NULL;
    shared_object_t *shared;

    if (!tid) return horizon_foreground_input;
    for (input = horizon_thread_inputs; input; input = input->next)
    {
        if (input->tid == tid) return input;
        if (!input->tid) free_input = input;
    }
    if (!create) return NULL;
    if (!(input = free_input))
    {
        if (!(input = calloc( 1, sizeof(*input) ))) return NULL;
        if (horizon_server_alloc_shared_object_locked( sizeof(input_shm_t), &input->locator ))
        {
            free( input );
            return NULL;
        }
        input->shared = &horizon_server_shared_object_locked( input->locator )->shm.input;
        input->next = horizon_thread_inputs;
        horizon_thread_inputs = input;
    }
    else
    {
        shared = horizon_server_shared_object_locked( input->locator );
        shared->id = input->locator.id = ++horizon_session_next_id;
    }
    input->tid = tid;
    horizon_server_flush_input_locked( input->shared );
    return input;
}

static input_shm_t *horizon_server_input_shared_locked( unsigned int tid )
{
    struct horizon_thread_input *input = horizon_server_thread_input_locked( tid, !!tid );
    return input ? input->shared : NULL;
}

static struct horizon_thread_input *horizon_server_input_state_locked( const input_shm_t *shared )
{
    struct horizon_thread_input *input;

    for (input = horizon_thread_inputs; input; input = input->next)
        if (input->shared == shared) return input;
    return NULL;
}

static void horizon_server_release_input_locked( unsigned int tid )
{
    struct horizon_thread_input *input;

    if (!tid || !(input = horizon_server_thread_input_locked( tid, 0 ))) return;
    if (horizon_foreground_input == input) horizon_foreground_input = NULL;
    memset( (void *)input->shared, 0, sizeof(*input->shared) );
    memset( input->desktop_keystate, 0, sizeof(input->desktop_keystate) );
    input->tid = input->caret_hide = input->caret_state = 0;
    horizon_server_shared_object_locked( input->locator )->id = 0;
    horizon_server_flush_input_locked( input->shared );
}

/* CreateCaret and DestroyCaret: a new caret window starts at 0,0, hidden. */
static void horizon_server_set_caret_window_locked( input_shm_t *input, unsigned int win,
                                                    int width, int height )
{
    struct horizon_thread_input *owner = horizon_server_input_state_locked( input );

    if (!win || win != input->caret) memset( (void *)&input->caret_rect, 0, sizeof(input->caret_rect) );
    input->caret = win;
    input->caret_rect.right = input->caret_rect.left + width;
    input->caret_rect.bottom = input->caret_rect.top + height;
    owner->caret_hide = 1;
    owner->caret_state = 0;
}

/* SetCaretPos, ShowCaret, HideCaret and the blink timer. The caller reports
 * the values from before the change; win32u draws the caret from them. */
static unsigned int horizon_server_set_caret_info_locked( input_shm_t *input, unsigned int flags,
                                                          unsigned int handle, int x, int y, int hide,
                                                          int state )
{
    struct horizon_thread_input *owner = horizon_server_input_state_locked( input );
    struct rectangle old = input->caret_rect;

    if (handle && handle != input->caret) return HORIZON_STATUS_ACCESS_DENIED;
    if (flags & HORIZON_SET_CARET_POS)
    {
        input->caret_rect.right += x - old.left;
        input->caret_rect.bottom += y - old.top;
        input->caret_rect.left = x;
        input->caret_rect.top = y;
    }
    if (flags & HORIZON_SET_CARET_HIDE)
    {
        owner->caret_hide += hide;
        if (owner->caret_hide < 0) owner->caret_hide = 0;
    }
    if (flags & HORIZON_SET_CARET_STATE)
    {
        switch (state)
        {
        case HORIZON_CARET_STATE_OFF: owner->caret_state = 0; break;
        case HORIZON_CARET_STATE_ON: owner->caret_state = 1; break;
        case HORIZON_CARET_STATE_TOGGLE: owner->caret_state = !owner->caret_state; break;
        case HORIZON_CARET_STATE_ON_IF_MOVED:
            if (x != old.left || y != old.top) owner->caret_state = 1;
            break;
        }
    }
    return HORIZON_STATUS_SUCCESS;
}

static unsigned long long horizon_server_timer_clock(void)
{
    return armTicksToNs( armGetSystemTick() ) / 1000000ull;
}

/* Shared queue data of ended threads, for reuse. */
static struct obj_locator horizon_free_queue_shm[32];
static unsigned int horizon_free_queue_shm_count;

/* The thread's message queue, created with its shared data and waitable
 * object on first use. */
static struct horizon_msgq *horizon_server_queue_locked( unsigned int tid )
{
    struct obj_locator locator;
    shared_object_t *shared;
    struct horizon_server_object *sync;
    struct horizon_msgq *queue;
    int created;

    if (!(queue = horizon_msgq_get( &horizon_msg_queues, tid, &created )) || !created) return queue;
    if (horizon_free_queue_shm_count &&
        (shared = horizon_server_shared_object_locked( horizon_free_queue_shm[horizon_free_queue_shm_count - 1] )))
    {
        locator = horizon_free_queue_shm[--horizon_free_queue_shm_count];
        memset( (void *)&shared->shm.queue, 0, sizeof(shared->shm.queue) );
        shared->id = locator.id = ++horizon_session_next_id;
        horizon_server_flush_session_range_locked(
            locator.offset, offsetof( shared_object_t, shm ) + sizeof(queue_shm_t) );
    }
    else if (horizon_server_alloc_shared_object_locked( sizeof(queue_shm_t), &locator ))
    {
        horizon_msgq_destroy( &horizon_msg_queues, queue );
        return NULL;
    }
    if (!(sync = horizon_new_object( HORIZON_SERVER_OBJECT_MSG_QUEUE )))
    {
        if (horizon_free_queue_shm_count < ARRAY_SIZE(horizon_free_queue_shm))
            horizon_free_queue_shm[horizon_free_queue_shm_count++] = locator;
        horizon_msgq_destroy( &horizon_msg_queues, queue );
        return NULL;
    }
    sync->file_fd = -1;
    sync->file_peer_fd = -1;
    sync->queue_tid = tid;
    queue->sync = sync;
    queue->shm_id = locator.id;
    queue->shm_offset = locator.offset;
    return queue;
}

/* Recompute the wake bits from what is pending for the thread and publish
 * them, with the wait masks, in the shared queue data. */
static void horizon_server_refresh_queue_locked( struct horizon_msgq *queue, unsigned long long now )
{
    struct obj_locator locator = { queue->shm_id, queue->shm_offset };
    struct horizon_input_message *input;
    struct horizon_user_window *window;
    shared_object_t *shared;
    queue_shm_t *shm;
    unsigned int external = 0;

    if (horizon_message_queue_find( &horizon_posted_messages, queue->tid, 0, 0, 0, NULL, NULL ))
        external |= HORIZON_MSGQ_QS_POSTMESSAGE | HORIZON_MSGQ_QS_ALLPOSTMESSAGE;
    for (input = horizon_input_messages; input; input = input->next)
        if (input->tid == queue->tid)
            external |= input->msg == HORIZON_WM_MOUSEMOVE ? HORIZON_MSGQ_QS_MOUSEMOVE : HORIZON_MSGQ_QS_MOUSEBUTTON;
    for (window = horizon_windows; window; window = window->next)
    {
        if (window->tid != queue->tid || !(window->style & HORIZON_WS_VISIBLE)) continue;
        if (!window->has_update_rect && !window->has_internal_paint) continue;
        external |= HORIZON_MSGQ_QS_PAINT;
        break;
    }
    if (horizon_win_timers_expired( &horizon_timers, queue->tid, 0, 0, 0, now, 0 ))
        external |= HORIZON_MSGQ_QS_TIMER;
    horizon_msgq_update( queue, external );

    if (queue->sync)
    {
        struct horizon_server_object *sync = queue->sync;
        int signaled = !!horizon_msgq_signaled( queue );

        if (signaled && !sync->signaled) horizon_sync_notify_object_locked( sync, 0 );
        sync->signaled = signaled;
    }

    if (!(shared = horizon_server_shared_object_locked( locator )) || shared->id != queue->shm_id) return;
    shm = &shared->shm.queue;
    if (shm->wake_bits == queue->wake_bits && shm->changed_bits == queue->changed_bits &&
        shm->wake_mask == queue->wake_mask && shm->changed_mask == queue->changed_mask)
        return;
    shm->wake_bits = queue->wake_bits;
    shm->changed_bits = queue->changed_bits;
    shm->wake_mask = queue->wake_mask;
    shm->changed_mask = queue->changed_mask;
    horizon_server_flush_session_range_locked(
        queue->shm_offset, offsetof( shared_object_t, shm ) + sizeof(queue_shm_t) );
}

/* Time out sent messages, then refresh every queue: a reply or timeout wakes
 * another thread's queue, and timers and paints need no event to fall due. */
static void horizon_server_refresh_queues_locked(void)
{
    unsigned long long now = horizon_server_timer_clock();
    struct horizon_msgq *queue;

    horizon_msgq_expire( &horizon_msg_queues, now );
    for (queue = horizon_msg_queues.head; queue; queue = queue->next)
        horizon_server_refresh_queue_locked( queue, now );
}

static void horizon_server_refresh_wait_queue_locked( struct horizon_msgq *queue )
{
    unsigned long long now = horizon_server_timer_clock();

    if (horizon_msgq_expire( &horizon_msg_queues, now )) horizon_server_refresh_queues_locked();
    else horizon_server_refresh_queue_locked( queue, now );
}

static void horizon_server_destroy_queue_locked( unsigned int tid )
{
    struct horizon_msgq *queue = horizon_msgq_find( &horizon_msg_queues, tid );
    struct horizon_server_object *sync;

    horizon_server_release_input_locked( tid );
    if (!queue) return;
    sync = queue->sync;
    horizon_hook_destroy( queue->hooks );
    if (horizon_free_queue_shm_count < ARRAY_SIZE(horizon_free_queue_shm))
    {
        struct obj_locator locator = { queue->shm_id, queue->shm_offset };
        horizon_free_queue_shm[horizon_free_queue_shm_count++] = locator;
    }
    horizon_msgq_destroy( &horizon_msg_queues, queue );
    if (sync)
    {
        sync->queue_tid = 0;
        horizon_sync_notify_object_locked( sync, 0 );
        release_object( sync );
    }
    horizon_server_refresh_queues_locked();
}

static unsigned int horizon_server_note_session_view_locked( unsigned long long base,
                                                             unsigned long long offset,
                                                             unsigned long long size )
{
    struct horizon_session_view *view;

    if (!base || !size) return HORIZON_STATUS_SUCCESS;
    if (offset + size > HORIZON_SESSION_MAPPING_SIZE) return HORIZON_STATUS_INVALID_PARAMETER;
    for (view = horizon_session_views; view; view = view->next)
    {
        if (view->base != base) continue;
        view->offset = offset;
        view->size = size;
        horizon_mprotect( (void *)(ULONG_PTR)base, size, PROT_READ | PROT_WRITE );
        memcpy( (void *)(ULONG_PTR)base, horizon_session_data + offset, size );
        return HORIZON_STATUS_SUCCESS;
    }
    if (!(view = calloc( 1, sizeof(*view) ))) return HORIZON_STATUS_NO_MEMORY;
    view->base = base;
    view->offset = offset;
    view->size = size;
    view->next = horizon_session_views;
    horizon_session_views = view;
    horizon_mprotect( (void *)(ULONG_PTR)base, size, PROT_READ | PROT_WRITE );
    /* The client filled the view from the backing file, which is not kept current. */
    memcpy( (void *)(ULONG_PTR)base, horizon_session_data + offset, size );
    return HORIZON_STATUS_SUCCESS;
}

static void horizon_server_remove_session_view_locked( unsigned long long base )
{
    struct horizon_session_view **ptr;

    for (ptr = &horizon_session_views; *ptr; ptr = &(*ptr)->next)
    {
        struct horizon_session_view *view = *ptr;

        if (view->base != base) continue;
        *ptr = view->next;
        free( view );
        return;
    }
}

/* virtual_set_force_exec re-protects every view from Wine's bookkeeping, where
 * a client's session view is read-only, but this server copies session updates
 * into those views: loading a DLL without NX_COMPAT into an NX process (regsvr32
 * registering blizzard.ax) left them read-only and the next copy faulted in the
 * server thread. It holds the lock across its loop, so no copy lands until the
 * views are writable again. Called with virtual_mutex held; the server never
 * takes virtual_mutex. */
void horizon_lock_session_views( void )
{
    pthread_mutex_lock( &horizon_server_objects_mutex );
}

void horizon_unlock_session_views( void )
{
    struct horizon_session_view *view;

    for (view = horizon_session_views; view; view = view->next)
        horizon_mprotect( (void *)(ULONG_PTR)view->base, view->size, PROT_READ | PROT_WRITE );
    pthread_mutex_unlock( &horizon_server_objects_mutex );
}

static unsigned int horizon_server_alloc_user_handle_locked( unsigned short type,
                                                             struct obj_locator locator,
                                                             unsigned int pid, unsigned int tid,
                                                             unsigned int *handle )
{
    volatile struct user_entry *entry;
    unsigned int index;
    unsigned short generation;
    unsigned long long entry_offset;

    *handle = 0;
    if (!horizon_session_data)
    {
        unsigned int status = horizon_server_ensure_session_locked();
        if (status) return status;
    }

    for (index = 0; index < horizon_user_handle_count; index++)
    {
        entry = &((session_shm_t *)horizon_session_data)->user_entries[index];
        if (!entry->type) break;
    }
    if (index == HORIZON_MAX_USER_HANDLES) return HORIZON_STATUS_NO_MEMORY;
    if (index == horizon_user_handle_count) horizon_user_handle_count++;
    entry = &((session_shm_t *)horizon_session_data)->user_entries[index];
    generation = entry->generation + 1;
    if (!generation || generation == 0xffff) generation = 1;
    entry->offset = locator.offset;
    /* Zero identifies server-owned handles with no local client object.
     * Replacing it with process 1 makes win32u look up a nonexistent WND. */
    entry->tid = tid;
    entry->pid = pid;
    entry->id = locator.id;
    entry->uniq = ((unsigned int)generation << 16) | type;
    *handle = (index << 1) + HORIZON_FIRST_USER_HANDLE + ((unsigned int)generation << 16);
    entry_offset = offsetof( session_shm_t, user_entries ) + index * sizeof(*entry);
    return horizon_server_flush_session_range_locked( entry_offset, sizeof(*entry) );
}

static int horizon_server_handle_alloc_user_handle( struct horizon_server_connection *connection,
                                                    const unsigned char *message )
{
    const struct alloc_user_handle_request *request = (const void *)message;
    struct alloc_user_handle_reply reply;
    struct obj_locator locator = {0};

    memset( &reply, 0, sizeof(reply) );
    pthread_mutex_lock( &horizon_server_objects_mutex );
    reply.__header.error = horizon_server_alloc_user_handle_locked( request->type, locator,
                                                                  connection->pid, connection->tid,
                                                                  &reply.handle );
    pthread_mutex_unlock( &horizon_server_objects_mutex );
    horizon_trace( "[HZUSER] alloc_user_handle type=%u -> %08x err=%08x\n",
                   request->type, reply.handle, reply.__header.error );
    return horizon_server_write_reply( connection->reply_fd, &reply, sizeof(reply), NULL, 0 );
}

static unsigned int horizon_free_user_handle_locked( unsigned int handle, unsigned int type )
{
    volatile struct user_entry *entry = NULL;
    unsigned int low = handle & 0xffff;
    unsigned int index = HORIZON_MAX_USER_HANDLES;
    unsigned long long entry_offset;

    if (low >= HORIZON_FIRST_USER_HANDLE && !((low - HORIZON_FIRST_USER_HANDLE) & 1))
        index = (low - HORIZON_FIRST_USER_HANDLE) >> 1;
    if (index < horizon_user_handle_count && horizon_session_data)
        entry = &((session_shm_t *)horizon_session_data)->user_entries[index];
    if (!entry || entry->type != type ||
        entry->generation != (handle >> 16))
        return HORIZON_STATUS_INVALID_HANDLE;
    else
    {
        entry->offset = 0;
        entry->tid = 0;
        entry->pid = 0;
        entry->id = 0;
        entry->uniq = (unsigned int)entry->generation << 16;
        entry_offset = offsetof( session_shm_t, user_entries ) + index * sizeof(*entry);
        return horizon_server_flush_session_range_locked( entry_offset, sizeof(*entry) );
    }
}

unsigned int horizon_hook_alloc( user_handle_t *handle )
{
    struct obj_locator locator = {0};
    unsigned int status = horizon_server_alloc_user_handle_locked( NTUSER_OBJ_HOOK, locator, 0, 0, handle );
    if (status && *handle) horizon_hook_free( *handle );
    return status;
}

void horizon_hook_free( user_handle_t handle )
{
    horizon_free_user_handle_locked( handle, NTUSER_OBJ_HOOK );
}

static int horizon_server_handle_hooks( struct horizon_server_connection *connection,
                                        const unsigned char *message, const void *data, unsigned int len )
{
    const union generic_request *request = (const void *)message;
    union generic_reply reply = {0};
    WCHAR module[MAX_PATH];
    struct horizon_msgq *queue;
    shared_object_t *shared;

    pthread_mutex_lock( &horizon_server_objects_mutex );
    queue = horizon_server_queue_locked( connection->tid );
    if (!queue) reply.reply_header.error = HORIZON_STATUS_NO_MEMORY;
    else
    {
        struct obj_locator locator = {queue->shm_id, queue->shm_offset};
        shared = horizon_server_shared_object_locked( locator );
        if (!shared || shared->id != locator.id) reply.reply_header.error = HORIZON_STATUS_INVALID_HANDLE;
        else
        {
            horizon_hook_request( &queue->hooks, connection->tid, &shared->shm.queue, request, data, len,
                                  &reply, module );
            if (request->request_header.req == REQ_set_hook || request->request_header.req == REQ_remove_hook)
                horizon_server_flush_session_range_locked(
                    locator.offset, offsetof( shared_object_t, shm ) + sizeof(queue_shm_t) );
        }
    }
    pthread_mutex_unlock( &horizon_server_objects_mutex );
    return horizon_server_write_reply( connection->reply_fd, &reply, sizeof(reply), module,
                                       reply.reply_header.reply_size );
}

static int horizon_server_handle_free_user_handle( struct horizon_server_connection *connection,
                                                   const unsigned char *message )
{
    const struct free_user_handle_request *request = (const void *)message;
    struct reply_header reply;

    memset( &reply, 0, sizeof(reply) );
    pthread_mutex_lock( &horizon_server_objects_mutex );
    reply.error = request->type == NTUSER_OBJ_HOOK ? HORIZON_STATUS_INVALID_HANDLE :
                  horizon_free_user_handle_locked( request->handle, request->type );
    pthread_mutex_unlock( &horizon_server_objects_mutex );
    horizon_trace( "[HZUSER] free_user_handle type=%u hwnd=%08x err=%08x\n",
                   request->type, request->handle, reply.error );
    return horizon_server_write_reply( connection->reply_fd, &reply, sizeof(reply), NULL, 0 );
}

static struct horizon_user_window *horizon_server_find_window_locked( unsigned int handle )
{
    struct horizon_user_window *window;

    for (window = horizon_windows; window; window = window->next)
        if (window->handle == handle) return window;
    return NULL;
}

static struct horizon_server_object *horizon_server_find_handle_object_locked( unsigned int handle,
                                                                               int type )
{
    struct horizon_server_handle_entry *entry;
    struct horizon_server_object *object;

    if (!handle) return NULL;
    if (handle == HORIZON_CURRENT_THREAD_HANDLE)
        object = horizon_server_current ? horizon_server_current->thread : NULL;
    else
    {
        if (!(entry = horizon_server_find_handle_locked( handle ))) return NULL;
        object = entry->object;
    }
    if (!object || (type && object->type != type)) return NULL;
    return object;
}

void wine_nx_runtime_trace( const char *msg );  /* weak, defined below */

#ifdef __SWITCH2__
static unsigned int horizon_mutex_owner_tid( const struct mutex_sync *mutex )
{
    return mutex->owner ? LIST_ENTRY( mutex->owner, struct horizon_server_object, sync_thread )->thread.tid : 0;
}

/* Resolve only handles copied from a pending client select. Never wait for
 * the server lock or retain its pointers while doing diagnostic I/O. */
void horizon_describe_pending_wait( unsigned int tid, unsigned int code, const unsigned int *words )
{
    unsigned int limit, i;
    if (code != REQ_select) return;
    if (words[0] == HORIZON_SELECT_SIGNAL_AND_WAIT) limit = 1;
    else if (words[0] == HORIZON_SELECT_WAIT || words[0] == HORIZON_SELECT_WAIT_ALL) limit = 4;
    else return;
    for (i = 1; i <= limit && words[i]; ++i)
    {
        struct horizon_server_object *object;
        unsigned int id, owner = 0, signaled;
        const char *kind;
        char line[240];
        unsigned int creator = 0, setter = 0, resetter = 0, sets = 0, resets = 0;

        if (pthread_mutex_trylock( &horizon_server_objects_mutex )) return;
        object = horizon_server_find_handle_object_locked( words[i], 0 );
        if (!object) { pthread_mutex_unlock( &horizon_server_objects_mutex ); continue; }
        id = object->id;
        signaled = object->signaled;
        switch (object->type)
        {
        case HORIZON_SERVER_OBJECT_THREAD:
            kind = "thread"; owner = object->thread.tid; signaled = object->thread.terminated; break;
        case HORIZON_SERVER_OBJECT_MUTEX:
            kind = "mutex"; owner = horizon_mutex_owner_tid( &object->mutex ); signaled = !object->mutex.count; break;
        case HORIZON_SERVER_OBJECT_EVENT:
            signaled = object->event.signaled;
            kind = object->event.manual ? "manual-event" : "auto-event";
            creator = object->event_creator;
            setter = object->event_setter;
            resetter = object->event_resetter;
            sets = object->event_sets;
            resets = object->event_resets;
            break;
        case HORIZON_SERVER_OBJECT_SEMAPHORE: kind = "semaphore"; signaled = object->semaphore.count != 0; break;
        case HORIZON_SERVER_OBJECT_TIMER: kind = "timer"; break;
        case HORIZON_SERVER_OBJECT_MSG_QUEUE: kind = "message-queue"; break;
        default: kind = "other"; break;
        }
        pthread_mutex_unlock( &horizon_server_objects_mutex );
        snprintf( line, sizeof(line), "[WAIT-OBJECT] tid=%u handle=%x id=%u kind=%s target_tid=%u signaled=%u",
                  tid, words[i], id, kind, owner, signaled );
        if (creator)
        {
            size_t used = strlen( line );
            snprintf( line + used, sizeof(line) - used, " creator=%u sets=%u last_set_tid=%u resets=%u last_reset_tid=%u",
                      creator, sets, setter, resets, resetter );
        }
        wine_nx_runtime_trace( line );
    }
}
#endif

static unsigned int horizon_server_compare_object_handles( unsigned int first, unsigned int second )
{
    struct horizon_server_object *first_object;
    struct horizon_server_object *second_object;
    unsigned int status;

    if (!first || !second) return HORIZON_STATUS_INVALID_HANDLE;
    if (first == HORIZON_CURRENT_PROCESS_HANDLE && second == first) return HORIZON_STATUS_SUCCESS;

    pthread_mutex_lock( &horizon_server_objects_mutex );
    first_object = first == HORIZON_CURRENT_PROCESS_HANDLE ? horizon_process.identity :
                   horizon_server_find_handle_object_locked( first, 0 );
    second_object = second == HORIZON_CURRENT_PROCESS_HANDLE ? horizon_process.identity :
                    horizon_server_find_handle_object_locked( second, 0 );
    if (!first_object || !second_object) status = HORIZON_STATUS_INVALID_HANDLE;
    else if (first_object == second_object) status = HORIZON_STATUS_SUCCESS;
    else status = HORIZON_STATUS_NOT_SAME_OBJECT;
    pthread_mutex_unlock( &horizon_server_objects_mutex );
    return status;
}

static unsigned int horizon_server_find_typed_object_locked( unsigned int handle, int type,
                                                             struct horizon_server_object **object )
{
    struct horizon_server_handle_entry *entry;

    if (!handle) return HORIZON_STATUS_INVALID_HANDLE;
    if (!(entry = horizon_server_find_handle_locked( handle ))) return HORIZON_STATUS_INVALID_HANDLE;
    if (entry->object->type != type) return HORIZON_STATUS_OBJECT_TYPE_MISMATCH;
    *object = entry->object;
    return HORIZON_STATUS_SUCCESS;
}

/* Identity of the Wine thread whose request is being handled. */
static unsigned int horizon_server_current_tid(void)
{
    return horizon_server_current ? horizon_server_current->tid : 0;
}

/* Signal expired timers and advance periodic deadlines. */
static void horizon_server_update_timers_locked(void)
{
    struct horizon_server_object **ptr = &horizon_server_timers, *object;
    LARGE_INTEGER now;

    if (!*ptr) return;
    NtQuerySystemTime( &now );
    while ((object = *ptr))
    {
        if (object->timer_when > now.QuadPart)
        {
            ptr = &object->timer_next;
            continue;
        }
        object->signaled = 1;
        if (!object->timer_period)
        {
            *ptr = object->timer_next;
            object->timer_next = NULL;
            object->timer_when = 0;
        }
        else
        {
            long long period = (long long)object->timer_period * 10000;

            object->timer_when += ((now.QuadPart - object->timer_when) / period + 1) * period;
            ptr = &object->timer_next;
        }
        horizon_sync_notify_object_locked( object, 1 );
        /* Satisfying a multi-wait can destroy any timer in the list. */
        ptr = &horizon_server_timers;
    }
}

static int horizon_server_object_is_signaled( const struct horizon_server_object *object )
{
    switch (object->type)
    {
    case HORIZON_SERVER_OBJECT_EVENT:
        return object->event.signaled;
    case HORIZON_SERVER_OBJECT_MUTEX:
        return horizon_server_current && horizon_server_current->thread &&
               (!object->mutex.count || object->mutex.owner == &horizon_server_current->thread->sync_thread);
    case HORIZON_SERVER_OBJECT_SEMAPHORE:
        return object->semaphore.count > 0;
    case HORIZON_SERVER_OBJECT_TIMER:
        return object->signaled;
    case HORIZON_SERVER_OBJECT_THREAD:
        return object->thread.terminated;
    case HORIZON_SERVER_OBJECT_MSG_QUEUE:
    {
        struct horizon_msgq *queue = horizon_msgq_find( &horizon_msg_queues, object->queue_tid );
        return queue && horizon_msgq_signaled( queue );
    }
    case HORIZON_SERVER_OBJECT_COMPLETION:
        return object->completion.depth > 0;
    case HORIZON_SERVER_OBJECT_COMPLETION_WAIT:
        return horizon_completion_wait_signaled( object->wait_port ? &object->wait_port->completion : NULL,
                                                 object->wait_port && object->wait_port->completion_closed );
    case HORIZON_SERVER_OBJECT_PROCESS:
        return object->signaled;
    case HORIZON_SERVER_OBJECT_RESERVE:
    case HORIZON_SERVER_OBJECT_IO_RESERVE:
    case HORIZON_SERVER_OBJECT_KEYED_EVENT:
        return 1;
    default:
        return 0;
    }
}

/* Returns 1 when the wait acquired an abandoned mutex. */
static int horizon_server_consume_signal( struct horizon_server_object *object )
{
    switch (object->type)
    {
    case HORIZON_SERVER_OBJECT_EVENT:
        event_sync_satisfied( &object->wine, NULL );
        break;
    case HORIZON_SERVER_OBJECT_MUTEX:
    {
        int abandoned = object->mutex.abandoned;
        do_grab( &object->mutex, &horizon_server_current->thread->sync_thread );
        object->mutex.abandoned = 0;
        return abandoned;
    }
    case HORIZON_SERVER_OBJECT_SEMAPHORE:
        semaphore_sync_satisfied( &object->wine, NULL );
        break;
    case HORIZON_SERVER_OBJECT_TIMER:
        if (!object->manual_reset) object->signaled = 0;
        break;
    case HORIZON_SERVER_OBJECT_COMPLETION_WAIT:
        return horizon_completion_wait_satisfy( object->wait_port ? &object->wait_port->completion : NULL,
                                                object->wait_port && object->wait_port->completion_closed,
                                                &object->wait_msg, &object->wait_has_msg );
    default:
        break;
    }
    return 0;
}

/* Resolve a thread handle, including the current-thread pseudo-handle. */
static struct horizon_server_object *horizon_server_get_thread_locked( unsigned int handle,
                                                                       unsigned int *status )
{
    struct horizon_server_object *object = NULL;

    if (handle == HORIZON_CURRENT_THREAD_HANDLE)
    {
        object = horizon_server_current ? horizon_server_current->thread : NULL;
        *status = object ? HORIZON_STATUS_SUCCESS : HORIZON_STATUS_INVALID_HANDLE;
        return object;
    }
    *status = horizon_server_find_typed_object_locked( handle, HORIZON_SERVER_OBJECT_THREAD, &object );
    return *status == HORIZON_STATUS_SUCCESS ? object : NULL;
}

static long long horizon_server_now(void)
{
    LARGE_INTEGER now;

    NtQuerySystemTime( &now );
    return now.QuadPart;
}

/* The initial reference belongs to the connection. */
static struct horizon_server_object *horizon_server_alloc_thread_locked( unsigned int tid, unsigned int pid )
{
    struct horizon_server_object *object = horizon_new_object( HORIZON_SERVER_OBJECT_THREAD );

    if (!object) return NULL;
    object->id = tid;
    object->file_fd = -1;
    object->file_peer_fd = -1;
    horizon_thread_init( &object->thread, tid, pid, horizon_get_system_affinity_mask(),
                         horizon_server_now() );
    object->thread_next = horizon_server_threads;
    horizon_server_threads = object;
    horizon_server_running_threads++;
    __atomic_add_fetch( &horizon_lifecycle.thread_objects, 1, __ATOMIC_RELAXED );
    return object;
}

/* Drops a client's completion wait object and the handle it was given. */
static void horizon_server_end_completion_wait_locked( struct horizon_server_connection *connection )
{
    struct horizon_server_object *wait = connection->completion_wait;
    struct horizon_server_handle_entry *entry;

    if (!wait) return;
    if ((entry = horizon_server_find_handle_locked( connection->completion_wait_handle )) && entry->object == wait)
    {
        /* Private handle teardown is unconditional when its client exits. */
        horizon_handle_flags_locked( entry->handle, HANDLE_FLAG_PROTECT_FROM_CLOSE, 0 );
        horizon_server_unlink_handle_locked( entry );
        free( entry );
    }
    connection->completion_wait = NULL;
    connection->completion_wait_handle = 0;
    release_object( wait );
}

/* The client's request pipe closed: it can no longer run Windows code. Mark it
 * terminated (waiters wake), abandon its mutexes and drop the connection's
 * reference. Callers hold horizon_server_objects_mutex. */
static void horizon_server_end_thread_locked( struct horizon_server_connection *connection )
{
    struct horizon_server_object *thread = connection->thread;

    horizon_server_end_completion_wait_locked( connection );
    if (!thread) return;
    connection->thread = NULL;
    if (horizon_thread_mark_terminated( &thread->thread, horizon_server_now() ))
        horizon_server_running_threads--;
    horizon_message_queue_drop( &horizon_posted_messages, thread->thread.tid, 0 );
    horizon_win_timers_drop( &horizon_timers, thread->thread.tid, 0 );
    if (horizon_clip_thread_ended( &horizon_clipboard, thread->thread.tid )) horizon_server_clipboard_notify_locked();
    horizon_server_destroy_queue_locked( thread->thread.tid );
    abandon_mutexes( &thread->sync_thread );
    horizon_sync_notify_object_locked( thread, 1 );
    horizon_server_signal_changed_locked();
    release_object( thread );
}

static void horizon_signal_event_locked( struct horizon_server_object *object )
{
#ifdef __SWITCH2__
    object->event_setter = horizon_server_current_tid();
    object->event_sets++;
#ifdef NX_WAIT_TRACE
    nx_worker_signal(object->id,object->event_setter,armTicksToNs(armGetSystemTick()));
#endif
#endif
    event_sync_signal( &object->wine, 0, 1 );
    horizon_sync_notify_legacy_locked();
}

static unsigned int horizon_release_semaphore_locked( struct horizon_server_object *object,
                                                      unsigned int count, unsigned int *previous )
{
    if (!count) return HORIZON_STATUS_INVALID_PARAMETER;
    if (!release_semaphore( &object->semaphore, count, previous ))
        return HORIZON_STATUS_SEMAPHORE_LIMIT_EXCEEDED;
    horizon_sync_notify_legacy_locked();
    return HORIZON_STATUS_SUCCESS;
}

static unsigned int horizon_release_mutex_locked( struct horizon_server_object *object,
                                                  struct horizon_server_connection *connection,
                                                  unsigned int *previous )
{
    unsigned int count = object->mutex.count;
    if (previous) *previous = count;
    if (!connection || !connection->thread || !do_release( &object->mutex, &connection->thread->sync_thread, 1 ))
        return HORIZON_STATUS_MUTANT_NOT_OWNED;
    if (count == 1) horizon_sync_notify_legacy_locked();
    return HORIZON_STATUS_SUCCESS;
}

static unsigned int horizon_server_signal_object_locked( unsigned int handle )
{
    struct horizon_server_handle_entry *entry;
    struct horizon_server_object *object;

    if (!handle) return HORIZON_STATUS_INVALID_HANDLE;
    if (!(entry = horizon_server_find_handle_locked( handle ))) return HORIZON_STATUS_INVALID_HANDLE;

    object = entry->object;
    switch (object->type)
    {
    case HORIZON_SERVER_OBJECT_EVENT:
        horizon_signal_event_locked( object );
        return HORIZON_STATUS_SUCCESS;
    case HORIZON_SERVER_OBJECT_MUTEX:
        return horizon_release_mutex_locked( object, horizon_server_current, NULL );
    case HORIZON_SERVER_OBJECT_SEMAPHORE:
        return horizon_release_semaphore_locked( object, 1, NULL );
    default:
        return HORIZON_STATUS_OBJECT_TYPE_MISMATCH;
    }
}

/* Returns SUCCESS, ABANDONED_WAIT_0 (inherited an abandoned mutex), TIMEOUT
 * (not signaled) or an error. */
static unsigned int horizon_server_wait_object_locked( unsigned int handle, int consume )
{
    struct horizon_server_handle_entry *entry;
    struct horizon_server_object *object;
    unsigned int status;

    if (!handle) return HORIZON_STATUS_INVALID_HANDLE;
    if (handle == HORIZON_CURRENT_PROCESS_HANDLE) return HORIZON_STATUS_TIMEOUT;
    if (handle == HORIZON_CURRENT_THREAD_HANDLE)
    {
        /* The calling thread cannot terminate while it waits on itself. */
        return horizon_server_get_thread_locked( handle, &status ) ? HORIZON_STATUS_TIMEOUT : status;
    }
    if (!(entry = horizon_server_find_handle_locked( handle ))) return HORIZON_STATUS_INVALID_HANDLE;
    object = entry->object;
    if (object->type == HORIZON_SERVER_OBJECT_MSG_QUEUE)
    {
        struct horizon_msgq *queue = horizon_msgq_find( &horizon_msg_queues, object->queue_tid );

        if (queue) horizon_server_refresh_wait_queue_locked( queue );
    }
    if (!horizon_server_object_is_signaled( object )) return HORIZON_STATUS_TIMEOUT;
    if (consume && horizon_server_consume_signal( object )) return HORIZON_STATUS_ABANDONED_WAIT_0;
    return HORIZON_STATUS_SUCCESS;
}

static int horizon_server_handle_init_first_thread( struct horizon_server_connection *connection,
                                                   const unsigned char *message )
{
    const struct init_first_thread_request *request = (const void *)message;
    struct init_first_thread_reply reply;
    unsigned short machines[] = { HORIZON_IMAGE_FILE_MACHINE_ARM64, horizon_process_machine };
    unsigned int machine_size = horizon_process_machine == HORIZON_IMAGE_FILE_MACHINE_ARM64 ?
                                sizeof(machines[0]) : sizeof(machines);
    unsigned int handle;
    int reply_fd, wait_fd;

    reply_fd = horizon_server_take_client_fd( &handle );
    wait_fd = request->wait_fd == -1 ? -1 : horizon_server_take_client_fd( &handle );
    connection->reply_fd = reply_fd;
    connection->wait_fd = wait_fd;

    memset( &reply, 0, sizeof(reply) );
    reply.__header.error = HORIZON_STATUS_SUCCESS;
    reply.__header.reply_size = machine_size;
    reply.pid = request->unix_pid > 0 ? request->unix_pid : 1;
    /* Windows thread ids come from one counter: 4 here, then 8, 12, ... in
     * new_thread. A kernel-derived id could equal a later worker's id or share
     * its NtWaitForAlertByThreadId slot ((tid >> 2) - 1) and lose wakeups. */
    reply.tid = 4;
    reply.session_id = 1;
    connection->pid = reply.pid;
    connection->tid = reply.tid;

    pthread_mutex_lock( &horizon_server_objects_mutex );
    connection->owner = &horizon_root_process;
    horizon_root_process.id = reply.pid;
    horizon_root_process.session_id = reply.session_id;
    horizon_root_process.priority = 2; /* PROCESS_PRIOCLASS_NORMAL */
    horizon_root_process.base_priority = 8;
    horizon_root_process.machine = horizon_process_machine;
    horizon_root_process.affinity = horizon_get_system_affinity_mask();
    horizon_root_process.start_time = horizon_server_now();
    horizon_root_process.exit_code = HORIZON_STATUS_PENDING;
    if (!connection->thread &&
        (connection->thread = horizon_server_alloc_thread_locked( reply.tid, reply.pid )))
    {
        connection->thread->thread.started = 1;
        __atomic_add_fetch( &horizon_lifecycle.connections, 1, __ATOMIC_RELAXED );
    }
    pthread_mutex_unlock( &horizon_server_objects_mutex );

    TRACE( "Horizon server init_first_thread pid %u tid %u reply fd %d/%d wait fd %d/%d.\n",
           reply.pid, reply.tid, reply_fd, request->reply_fd, wait_fd, request->wait_fd );
    return horizon_server_write_reply( connection->reply_fd, &reply, sizeof(reply),
                                       machines, machine_size );
}

static int horizon_server_handle_init_process_done( struct horizon_server_connection *connection,
                                                   const unsigned char *message )
{
    const struct init_process_done_request *request = (const void *)message;
    struct init_process_done_reply reply;

    if (connection->reply_fd == -1)
    {
        errno = EPIPE;
        return -1;
    }

    pthread_mutex_lock( &horizon_server_objects_mutex );
    if (connection->thread) connection->thread->thread.teb = request->teb;
    horizon_process.peb = request->peb;
#ifdef HORIZON_PROCESS_REQUESTS
    if (&horizon_process == &horizon_root_process)
    {
        /* CorkDeck maps the main PE before init_process_done. Preserve the
         * loader's values for Wine's virtual_fill_image_information(). */
        struct pe_image_info *image = &horizon_process.image_info;
        image->base = wine_server_client_ptr( main_module );
        image->entry_point = wine_server_client_ptr( main_image_info.TransferAddress ) - image->base;
        image->zerobits = main_image_info.ZeroBits;
        image->stack_size = main_image_info.MaximumStackSize;
        image->stack_commit = main_image_info.CommittedStackSize;
        image->subsystem = main_image_info.SubSystemType;
        image->subsystem_minor = main_image_info.MinorSubsystemVersion;
        image->subsystem_major = main_image_info.MajorSubsystemVersion;
        image->osversion_major = main_image_info.MajorOperatingSystemVersion;
        image->osversion_minor = main_image_info.MinorOperatingSystemVersion;
        image->image_charact = main_image_info.ImageCharacteristics;
        image->dll_charact = main_image_info.DllCharacteristics;
        image->machine = main_image_info.Machine;
        image->contains_code = main_image_info.ImageContainsCode;
        image->image_flags = main_image_info.ImageFlags;
        image->loader_flags = main_image_info.LoaderFlags;
        image->file_size = main_image_info.ImageFileSize;
        image->checksum = main_image_info.CheckSum;
    }
#endif
    pthread_mutex_unlock( &horizon_server_objects_mutex );

    memset( &reply, 0, sizeof(reply) );
    reply.__header.error = HORIZON_STATUS_SUCCESS;
    return horizon_server_write_reply( connection->reply_fd, &reply, sizeof(reply), NULL, 0 );
}

/* Only PE startup paths with a Wine context can enter wait_suspend().
 * Native service threads have no TEB and still need the host start gate. */
static int horizon_thread_start_context( const struct horizon_thread_state *thread )
{
#if defined(__SWITCH2__) && !defined(HORIZON_STANDALONE_SYNTAX)
    return !thread->is_system && (main_image_info.Machine == IMAGE_FILE_MACHINE_I386 || is_arm64ec());
#else
    (void)thread;
    return 0;
#endif
}

static int horizon_server_handle_init_thread( struct horizon_server_connection *connection,
                                              const unsigned char *message )
{
    const struct init_thread_request *request = (const void *)message;
    struct init_thread_reply reply;
    unsigned int handle;
    int reply_fd, wait_fd;

    reply_fd = horizon_server_take_client_fd( &handle );
    wait_fd = request->wait_fd == -1 ? -1 : horizon_server_take_client_fd( &handle );

    if (connection->reply_fd != -1) close( connection->reply_fd );
    if (connection->wait_fd != -1) close( connection->wait_fd );
    connection->reply_fd = reply_fd;
    connection->wait_fd = wait_fd;
    if (!connection->pid) connection->pid = getpid();
    if (!connection->tid) connection->tid = request->unix_tid > 0 ? request->unix_tid : 1;

    memset( &reply, 0, sizeof(reply) );
    pthread_mutex_lock( &horizon_server_objects_mutex );
    if (connection->thread)
    {
        struct horizon_thread_state *thread = &connection->thread->thread;
        thread->teb = request->teb;
        thread->entry = request->entry;
        /* Return the suspend state as server/thread.c does. Waiting here
         * would prevent Wine from publishing the initial guest context. */
        if (request->teb && horizon_thread_start_context( thread ))
            reply.suspend = !!thread->suspend;
        else while (connection->thread && !horizon_thread_may_start( &connection->thread->thread ))
        {
            horizon_server_sleep_locked( HORIZON_SERVER_WAIT_SLICE );
            horizon_server_quit_check_locked();
        }
        if (connection->thread) connection->thread->thread.started = 1;
    }
    pthread_mutex_unlock( &horizon_server_objects_mutex );

    reply.__header.error = HORIZON_STATUS_SUCCESS;
    return horizon_server_write_reply( connection->reply_fd, &reply, sizeof(reply), NULL, 0 );
}

static int horizon_server_handle_close_handle( struct horizon_server_connection *connection,
                                               const unsigned char *message )
{
    const struct close_handle_request *request = (const void *)message;
    unsigned int status = horizon_server_close_object_handle( request->handle );

    return horizon_server_write_status( connection->reply_fd, status );
}

/* Like Wine close_desktop and close_winstation, check the type first and
 * report the Win32-specific status for an attached or protected handle. */
static unsigned int horizon_close_user_handle( unsigned int handle, int type )
{
    struct horizon_server_handle_entry *entry;
    unsigned int status;

    pthread_mutex_lock( &horizon_server_objects_mutex );
    if (!(entry = horizon_server_find_handle_locked( handle ))) status = HORIZON_STATUS_INVALID_HANDLE;
    else if (entry->object->type != type) status = HORIZON_STATUS_OBJECT_TYPE_MISMATCH;
    else
    {
        status = horizon_server_close_object_handle_locked( handle );
        if (status == STATUS_HANDLE_NOT_CLOSABLE)
            status = type == HORIZON_SERVER_OBJECT_DESKTOP ? HORIZON_STATUS_DEVICE_BUSY : HORIZON_STATUS_ACCESS_DENIED;
    }
    pthread_mutex_unlock( &horizon_server_objects_mutex );
    return status;
}

static int horizon_server_handle_set_handle_info( struct horizon_server_connection *connection,
                                                  const unsigned char *message )
{
    const struct set_handle_info_request *request = (const void *)message;
    struct set_handle_info_reply reply = {0};

    if (request->handle == HORIZON_CURRENT_PROCESS_HANDLE || request->handle == HORIZON_CURRENT_THREAD_HANDLE)
    {
        if (request->mask) reply.__header.error = HORIZON_STATUS_ACCESS_DENIED;
    }
    else
    {
        pthread_mutex_lock( &horizon_server_objects_mutex );
        reply.old_flags = horizon_handle_flags_locked( request->handle, request->mask, request->flags );
        if (reply.old_flags < 0) reply.__header.error = HORIZON_STATUS_INVALID_HANDLE;
        pthread_mutex_unlock( &horizon_server_objects_mutex );
    }
    return horizon_server_write_reply( connection->reply_fd, &reply, sizeof(reply), NULL, 0 );
}

static int horizon_server_handle_dup_handle( struct horizon_server_connection *connection,
                                             const unsigned char *message )
{
    const struct dup_handle_request *request = (const void *)message;
    struct dup_handle_reply reply = {0};
    unsigned int options = request->options, source = request->src_handle;
    int flags;

    pthread_mutex_lock( &horizon_server_objects_mutex );
    flags = horizon_handle_flags_locked( source, 0, 0 );
    /* Wine reuses the slot for an unprotected same-process transfer with
     * unchanged access. Preserve the underlying object and pending I/O. */
    if (flags >= 0 && !(flags & HANDLE_FLAG_PROTECT_FROM_CLOSE) &&
        (options & DUPLICATE_CLOSE_SOURCE) && (options & DUPLICATE_SAME_ACCESS) &&
        request->src_process == request->dst_process)
        reply.handle = source;
    else
        reply.__header.error = horizon_server_duplicate_object_handle_locked(
            source, request->access, options, &reply.handle );

    if (reply.handle)
    {
        unsigned int new_flags = (request->attributes & OBJ_INHERIT) ? HANDLE_FLAG_INHERIT : 0;
        if (options & DUPLICATE_SAME_ATTRIBUTES) new_flags = flags >= 0 ? flags : 0;
        horizon_handle_flags_locked( reply.handle, ~0u, new_flags );
    }
    if ((options & DUPLICATE_CLOSE_SOURCE) && source != reply.handle && flags >= 0)
        horizon_server_close_object_handle_locked( source );
    pthread_mutex_unlock( &horizon_server_objects_mutex );
    return horizon_server_write_reply( connection->reply_fd, &reply, sizeof(reply), NULL, 0 );
}

static int horizon_server_handle_allocate_reserve_object( struct horizon_server_connection *connection,
                                                          const unsigned char *message )
{
    const struct allocate_reserve_object_request *request = (const void *)message;
    struct allocate_reserve_object_reply reply;

    memset( &reply, 0, sizeof(reply) );
    reply.__header.error = horizon_server_create_object_handle( request->type == 1 ?
                          HORIZON_SERVER_OBJECT_IO_RESERVE : HORIZON_SERVER_OBJECT_RESERVE, &reply.handle );

    TRACE( "Horizon server allocate_reserve_object type %d -> %08x.\n",
           request->type, reply.handle );
    return horizon_server_write_reply( connection->reply_fd, &reply, sizeof(reply), NULL, 0 );
}

static int horizon_server_handle_compare_objects( struct horizon_server_connection *connection,
                                                  const unsigned char *message )
{
    const struct compare_objects_request *request = (const void *)message;
    unsigned int status = horizon_server_compare_object_handles( request->first, request->second );

    return horizon_server_write_status( connection->reply_fd, status );
}

static int horizon_server_handle_get_object_info( struct horizon_server_connection *connection,
                                                  const unsigned char *message )
{
    const struct get_object_info_request *request = (const void *)message;
    struct get_object_info_reply reply = {0};
    struct horizon_server_handle_entry *entry;
    struct horizon_server_object *object;

    pthread_mutex_lock( &horizon_server_objects_mutex );
    object = horizon_server_find_handle_object_locked( request->handle, 0 );
    if (!object) reply.__header.error = HORIZON_STATUS_INVALID_HANDLE;
    else
    {
        /* Wine's get_handle_obj pins the queried object for the reply. */
        grab_object( object );
        entry = horizon_server_find_handle_locked( request->handle );
        reply.access = entry ? horizon_reported_access( entry ) : HORIZON_THREAD_ALL_ACCESS;
        reply.ref_count = horizon_ref_count( object );
        reply.handle_count = horizon_handle_count( object );
        release_object( object );
    }
    pthread_mutex_unlock( &horizon_server_objects_mutex );
    return horizon_server_write_reply( connection->reply_fd, &reply, sizeof(reply), NULL, 0 );
}

#if defined(__SWITCH2__) && !defined(HORIZON_STANDALONE_SYNTAX)
/* The launcher creates the root process without Wine's new_process request.
 * Save its original NT name before the guest can edit its PEB. */
static WCHAR horizon_process_image[HORIZON_PROCESS_IMAGE_CHARS];
static unsigned int horizon_process_image_bytes;

void horizon_record_process_image( const UNICODE_STRING *name )
{
    pthread_mutex_lock( &horizon_server_objects_mutex );
    horizon_process_image_bytes = 0;
    if (name->Length <= sizeof(horizon_process_image) && !(name->Length % sizeof(WCHAR)))
    {
        memcpy( horizon_process_image, name->Buffer, name->Length );
        horizon_process_image_bytes = name->Length;
    }
    pthread_mutex_unlock( &horizon_server_objects_mutex );
}

/* Match server/process.c get_process_image_name for the one live process.
 * The wire payload excludes the terminator. ntdll appends it on receipt. */
static int horizon_server_handle_get_process_image_name( struct horizon_server_connection *connection,
                                                        const unsigned char *message )
{
    const struct get_process_image_name_request *request = (const void *)message;
    struct get_process_image_name_reply reply = {0};
    WCHAR name[HORIZON_PROCESS_IMAGE_CHARS];

    if (request->pid)
    {
        if (request->pid != connection->pid) reply.__header.error = HORIZON_STATUS_INVALID_CID;
    }
    else reply.__header.error = horizon_check_process_query( request->handle );
    if (!reply.__header.error)
    {
        pthread_mutex_lock( &horizon_server_objects_mutex );
        unsigned int skip = request->win32 && horizon_process_image_bytes > 6 * sizeof(WCHAR) &&
                            horizon_process_image[5] == ':' ? 4 : 0;
        reply.len = horizon_process_image_bytes - skip * sizeof(WCHAR);
        if (!reply.len) reply.__header.error = HORIZON_STATUS_INVALID_HANDLE;
        else if (reply.len > request->__header.reply_size) reply.__header.error = HORIZON_STATUS_BUFFER_TOO_SMALL;
        else
        {
            memcpy( name, horizon_process_image + skip, reply.len );
            if (request->win32 && reply.len > sizeof(WCHAR) && name[1] == '?') name[1] = '\\';
            reply.__header.reply_size = reply.len;
        }
        pthread_mutex_unlock( &horizon_server_objects_mutex );
    }
    return horizon_server_write_reply( connection->reply_fd, &reply, sizeof(reply), name, reply.__header.reply_size );
}

/* OpenProcess handles take the server path even for the current process.
 * Use Wine's view-locked reader and publish only complete replies. */
static int horizon_server_handle_read_process_memory( struct horizon_server_connection *connection,
                                                      const unsigned char *message )
{
    const struct read_process_memory_request *request = (const void *)message;
    struct read_process_memory_reply reply = {0};
    static unsigned int samples;
    unsigned int size = request->__header.reply_size;
    void *data = NULL;
    int ret;

    reply.__header.error = horizon_check_process_access( request->handle, PROCESS_VM_READ );
    if (!reply.__header.error && size)
    {
        if (!request->addr || request->addr > UINTPTR_MAX - size) reply.__header.error = STATUS_PARTIAL_COPY;
        else if (!(data = malloc( size ))) reply.__header.error = HORIZON_STATUS_NO_MEMORY;
        else if (virtual_uninterrupted_read_memory( (const void *)(uintptr_t)request->addr, data, size ) != size)
            reply.__header.error = STATUS_PARTIAL_COPY;
        else reply.__header.reply_size = size;
    }
    ret = horizon_server_write_reply( connection->reply_fd, &reply, sizeof(reply), data, reply.__header.reply_size );
    free( data );
    if (__atomic_fetch_add( &samples, 1, __ATOMIC_RELAXED ) < 8)
    {
        char line[112];
        snprintf( line, sizeof(line), "[NXPROC] read requested=%u returned=%u status=%08x",
                  size, reply.__header.reply_size, reply.__header.error );
        wine_nx_runtime_trace( line );
    }
    return ret;
}
#endif

static int horizon_server_handle_open_process( struct horizon_server_connection *connection,
                                               const unsigned char *message )
{
    const struct open_process_request *request = (const void *)message;
    struct open_process_reply reply = {0};
    struct horizon_server_handle_entry *entry;

    struct process *target;
    unsigned int access = horizon_process_map_access( request->access );

    pthread_mutex_lock( &horizon_server_objects_mutex );
    target = horizon_find_process_locked( request->pid );
    if (!request->pid || !target || target->exiting) reply.__header.error = HORIZON_STATUS_INVALID_CID;
    /* Only identity, query and wait are backed by the shared process object.
     * Host address space operations remain strictly local. */
    else if (target != &horizon_process && access & ~(0x00100000u | 0x0400u | HORIZON_PROCESS_QUERY_LIMITED_INFORMATION))
        reply.__header.error = HORIZON_STATUS_ACCESS_DENIED;
    else if (!(entry = horizon_open_process_locked( target )))
        reply.__header.error = HORIZON_STATUS_NO_MEMORY;
    else
    {
        entry->access = access;
        horizon_inherit_handle_locked( entry->handle, request->attributes );
        reply.handle = entry->handle;
    }
    pthread_mutex_unlock( &horizon_server_objects_mutex );
#ifdef __SWITCH2__
    {
        static unsigned int samples[2];
        unsigned int which = request->pid != connection->pid;
        if (__atomic_fetch_add( &samples[which], 1, __ATOMIC_RELAXED ) < 8)
        {
            char line[144];
            snprintf( line, sizeof(line), "[NXPROC] open caller=%u target=%u access=%#x status=%08x",
                      connection->pid, request->pid, request->access, reply.__header.error );
            wine_nx_runtime_trace( line );
        }
    }
#endif
    return horizon_server_write_reply( connection->reply_fd, &reply, sizeof(reply), NULL, 0 );
}

static int horizon_server_handle_open_named_object( struct horizon_server_connection *connection,
                                                    const unsigned char *message,
                                                    const unsigned char *data, unsigned int data_size,
                                                    int type )
{
    struct open_process_reply reply;
    struct horizon_object_name name;

    memset( &reply, 0, sizeof(reply) );
    reply.__header.error = horizon_server_parse_open_name( message, data, data_size, &name );
    if (reply.__header.error == HORIZON_STATUS_SUCCESS)
        reply.__header.error = horizon_server_open_named_object_handle( type, &name, &reply.handle );
    return horizon_server_write_reply( connection->reply_fd, &reply, sizeof(reply), NULL, 0 );
}

/* NtOpenDirectoryObject: \?? and BaseNamedObjects (horizon_object_dirs.h). */
static int horizon_server_handle_open_directory( struct horizon_server_connection *connection,
                                                 const unsigned char *message,
                                                 const unsigned char *data, unsigned int data_size )
{
    const struct open_directory_request *request = (const void *)message;
    struct open_directory_reply reply;
    struct horizon_server_handle_entry *entry;
    int dir = request->rootdir ? HORIZON_OBJECT_DIR_NONE : horizon_object_dir_from_path( data, data_size );
    char name[64];
    unsigned int i;

    memset( &reply, 0, sizeof(reply) );
    pthread_mutex_lock( &horizon_server_objects_mutex );
#ifdef __SWITCH2__
    if (request->rootdir)
    {
        if (!(entry = horizon_server_find_handle_locked( request->rootdir )))
            reply.__header.error = HORIZON_STATUS_INVALID_HANDLE;
        else if (entry->object->type != HORIZON_SERVER_OBJECT_DIRECTORY)
            reply.__header.error = HORIZON_STATUS_OBJECT_TYPE_MISMATCH;
        else dir = horizon_named_subdir( entry->object->directory, data, data_size );
    }
#endif
    if (!dir && !reply.__header.error) reply.__header.error = HORIZON_STATUS_OBJECT_NAME_NOT_FOUND;
    if (dir)
    {
        if ((entry = horizon_server_create_handle_locked( HORIZON_SERVER_OBJECT_DIRECTORY )))
        {
            entry->object->directory = dir;
            reply.handle = entry->handle;
        }
        else reply.__header.error = HORIZON_STATUS_NO_MEMORY;
    }
    pthread_mutex_unlock( &horizon_server_objects_mutex );

    for (i = 0; i < data_size / 2 && i < sizeof(name) - 1; i++)
        name[i] = data[2 * i + 1] || data[2 * i] < 0x20 || data[2 * i] > 0x7e ? '?' : data[2 * i];
    name[i] = 0;
    horizon_trace( "[HZOBJ] open_directory %s rootdir=0x%x -> handle=0x%x err=0x%x",
                   name, request->rootdir, reply.handle, reply.__header.error );
    return horizon_server_write_reply( connection->reply_fd, &reply, sizeof(reply), NULL, 0 );
}

static unsigned int horizon_drive_mask(void)
{
    unsigned int mask = (1u << ('C' - 'A')) | (1u << ('Z' - 'A'));
    char root[] = "ums0:";
    for (unsigned int i = 0; i < 5; i++)
    {
        root[3] = '0' + i;
        if (FindDevice( root ) >= 0) mask |= 1u << ('D' - 'A' + i);
    }
    return mask;
}

#if defined(__SWITCH2__) && !defined(HORIZON_STANDALONE_SYNTAX)
/* Keep only the final object name and its namespace. Writes are serialized
 * by the object lock. Publish each immutable name before its first count so
 * report_finish can read it without taking that lock or doing I/O under it. */
static unsigned int horizon_missing_drives, horizon_other_link_misses, horizon_dropped_link_misses;
static struct { char label[96]; unsigned int count; } horizon_link_misses[16];

static void horizon_note_link_miss_locked( const char *space, const unsigned char *leaf, unsigned int len )
{
    char label[sizeof(horizon_link_misses[0].label)];
    unsigned int pos = snprintf( label, sizeof(label), "%s name=", space );

    __atomic_add_fetch( &horizon_other_link_misses, 1, __ATOMIC_RELAXED );
    if (!len || (len & 1)) snprintf( label + pos, sizeof(label) - pos, "%s", len ? "<odd-length>" : "<empty>" );
    else
    {
        while (len && pos < sizeof(label) - 4)
        {
            label[pos++] = !leaf[1] && leaf[0] >= 0x20 && leaf[0] <= 0x7e ? leaf[0] : '?';
            leaf += 2;
            len -= 2;
        }
        if (len) memcpy( label + pos, "...", 4 );
        else label[pos] = 0;
    }
    for (unsigned int i = 0; i < ARRAY_SIZE(horizon_link_misses); i++)
    {
        if (!__atomic_load_n( &horizon_link_misses[i].count, __ATOMIC_RELAXED ))
            strcpy( horizon_link_misses[i].label, label );
        else if (strcmp( horizon_link_misses[i].label, label )) continue;
        __atomic_add_fetch( &horizon_link_misses[i].count, 1, __ATOMIC_RELEASE );
        return;
    }
    __atomic_add_fetch( &horizon_dropped_link_misses, 1, __ATOMIC_RELAXED );
}

void wine_nx_report_startup_links(void)
{
    unsigned int mask = __atomic_load_n( &horizon_missing_drives, __ATOMIC_RELAXED );
    unsigned int other = __atomic_load_n( &horizon_other_link_misses, __ATOMIC_RELAXED );
    unsigned int dropped = __atomic_load_n( &horizon_dropped_link_misses, __ATOMIC_RELAXED );
    char drives[27], line[160];
    unsigned int n = 0;
    if (!mask && !other) return;
    for (unsigned int i = 0; i < 26; i++) if (mask & (1u << i)) drives[n++] = 'A' + i;
    drives[n] = 0;
    snprintf( line, sizeof(line), "[NT-LINK] missing_drives=%s other_misses=%u dropped=%u", n ? drives : "-", other, dropped );
    wine_nx_runtime_trace( line );
    for (unsigned int i = 0; i < ARRAY_SIZE(horizon_link_misses); i++)
    {
        unsigned int count = __atomic_load_n( &horizon_link_misses[i].count, __ATOMIC_ACQUIRE );
        if (!count) break;
        snprintf( line, sizeof(line), "[NT-LINK-MISS] count=%u namespace=%s", count, horizon_link_misses[i].label );
        wine_nx_runtime_trace( line );
    }
}

/* A relative name uses its directory handle. Split absolute NT names at the
 * last separator, independently of the length of the requested device. */
static const char *horizon_link_target_locked( int dir, const unsigned char *name,
                                               unsigned int len, unsigned int mask )
{
    const char *space = "other";
    unsigned int pos = len & ~1u;

    if (!dir && horizon_object_dir_path_is( name, len, "\\DosDevices" )) return "\\??";
    while (pos && (name[pos - 2] != '\\' || name[pos - 1])) pos -= 2;
    if (pos)
    {
        if (!dir)
        {
            dir = horizon_object_dir_from_path( name, pos - 2 );
            if (pos == 2) space = "root";
            else if (horizon_object_dir_path_is( name, pos - 2, "\\Device" )) space = "Device";
        }
        else if (dir != HORIZON_OBJECT_DIR_DOS_DEVICES ||
                 !horizon_object_dir_path_is( name, pos - 2, "Global" ))
            dir = HORIZON_OBJECT_DIR_NONE;
        name += pos;
        len -= pos;
    }
    if (dir == HORIZON_OBJECT_DIR_DOS_DEVICES)
    {
        space = "DosDevices";
        if (len == 4 && !name[1] && name[2] == ':' && !name[3])
        {
            unsigned int drive = horizon_ascii_tolower( name[0] ) - 'a';
            if (drive < 26 && !(mask & (1u << drive)))
            {
                __atomic_fetch_or( &horizon_missing_drives, 1u << drive, __ATOMIC_RELAXED );
                return NULL;
            }
        }
        for (unsigned int i = 0; i < ARRAY_SIZE(horizon_object_dir_dos_devices); i++)
        {
            const struct horizon_object_dir_entry *link = &horizon_object_dir_dos_devices[i];
            if (horizon_object_dir_path_is( name, len, link->name )) return link->target;
        }
    }
    else if (dir == HORIZON_OBJECT_DIR_NAMED_OBJECTS || dir == HORIZON_OBJECT_DIR_GLOBAL_NAMED_OBJECTS)
    {
        const struct horizon_object_dir_entry *links =
            dir == HORIZON_OBJECT_DIR_NAMED_OBJECTS ? horizon_local_links : horizon_global_links;
        space = "BaseNamedObjects";
        for (unsigned int i = 0; i < ARRAY_SIZE(horizon_local_links); i++)
            if (horizon_object_dir_path_is( name, len, links[i].name )) return links[i].target;
    }
    horizon_note_link_miss_locked( space, name, len );
    return NULL;
}

static int horizon_server_handle_open_symlink( struct horizon_server_connection *connection,
                                               const unsigned char *message,
                                               const unsigned char *name, unsigned int len )
{
    const struct open_symlink_request *req = (const void *)message;
    struct open_symlink_reply reply = {0};
    struct horizon_server_handle_entry *entry;
    unsigned int access, mask = horizon_drive_mask();
    int dir = HORIZON_OBJECT_DIR_NONE;
    const char *target;

    pthread_mutex_lock( &horizon_server_objects_mutex );
    if (req->rootdir)
    {
        if (!(entry = horizon_server_find_handle_locked( req->rootdir )))
            reply.__header.error = STATUS_INVALID_HANDLE;
        else if (entry->object->type != HORIZON_SERVER_OBJECT_DIRECTORY)
            reply.__header.error = STATUS_OBJECT_TYPE_MISMATCH;
        else dir = entry->object->directory;
    }
    if (!reply.__header.error)
    {
        if (!(target = horizon_link_target_locked( dir, name, len, mask )))
            reply.__header.error = STATUS_OBJECT_NAME_NOT_FOUND;
        else if (!(reply.__header.error = horizon_link_read_access( req->access, &access )))
        {
            if ((entry = horizon_server_create_handle_locked( HORIZON_SERVER_OBJECT_SYMLINK )))
            {
                entry->object->link_target = target;
                entry->access = access;
                reply.handle = entry->handle;
            }
            else reply.__header.error = STATUS_NO_MEMORY;
        }
    }
    pthread_mutex_unlock( &horizon_server_objects_mutex );
    return horizon_server_write_reply( connection->reply_fd, &reply, sizeof(reply), NULL, 0 );
}

static int horizon_server_handle_query_symlink( struct horizon_server_connection *connection,
                                                const unsigned char *message )
{
    const struct query_symlink_request *req = (const void *)message;
    struct query_symlink_reply reply = {0};
    struct horizon_server_handle_entry *entry;
    WCHAR target[128];
    const char *path = NULL;

    pthread_mutex_lock( &horizon_server_objects_mutex );
    if (!(entry = horizon_server_find_handle_locked( req->handle )))
        reply.__header.error = STATUS_INVALID_HANDLE;
    else if (entry->object->type != HORIZON_SERVER_OBJECT_SYMLINK)
        reply.__header.error = STATUS_OBJECT_TYPE_MISMATCH;
    else if (!(entry->access & 1)) reply.__header.error = STATUS_ACCESS_DENIED;
    else path = entry->object->link_target;
    pthread_mutex_unlock( &horizon_server_objects_mutex );

    if (path)
    {
        size_t chars = strlen( path );
        reply.total = chars * sizeof(WCHAR);
        if (chars > ARRAY_SIZE(target)) reply.__header.error = STATUS_NAME_TOO_LONG;
        else if (req->__header.reply_size < reply.total) reply.__header.error = STATUS_BUFFER_TOO_SMALL;
        else
        {
            for (size_t i = 0; i < chars; i++) target[i] = path[i] == '/' ? '\\' : path[i];
            reply.__header.reply_size = reply.total;
        }
    }
    return horizon_server_write_reply( connection->reply_fd, &reply, sizeof(reply), target, reply.__header.reply_size );
}
#endif

/* NtQueryDirectoryObject */
static int horizon_server_handle_get_directory_entries( struct horizon_server_connection *connection,
                                                        const unsigned char *message )
{
    const struct get_directory_entries_request *request = (const void *)message;
    struct get_directory_entries_reply reply;
    struct horizon_server_handle_entry *entry;
    unsigned char data[512];
    unsigned int size = 0, max = request->__header.reply_size;
    unsigned int drive_mask = 0;
    int dir = HORIZON_OBJECT_DIR_NONE;

    memset( &reply, 0, sizeof(reply) );
    pthread_mutex_lock( &horizon_server_objects_mutex );
    if (!(entry = horizon_server_find_handle_locked( request->handle )))
        reply.__header.error = HORIZON_STATUS_INVALID_HANDLE;
    else if (entry->object->type != HORIZON_SERVER_OBJECT_DIRECTORY)
        reply.__header.error = HORIZON_STATUS_OBJECT_TYPE_MISMATCH;
    else
        dir = entry->object->directory;
    pthread_mutex_unlock( &horizon_server_objects_mutex );

    if (!reply.__header.error)
    {
        if (dir == HORIZON_OBJECT_DIR_DOS_DEVICES) drive_mask = horizon_drive_mask();
        reply.__header.error = horizon_object_dir_entries( dir, drive_mask, request->index, request->max_count,
                                                         max < sizeof(data) ? max : sizeof(data), data,
                                                         &size, &reply.count, &reply.total_len );
    }
    reply.__header.reply_size = size;
    return horizon_server_write_reply( connection->reply_fd, &reply, sizeof(reply), data, size );
}

static int horizon_server_handle_open_mapping( struct horizon_server_connection *connection,
                                               const unsigned char *message,
                                               const unsigned char *data, unsigned int data_size )
{
    struct open_mapping_reply reply;
    struct horizon_object_name name;
    struct horizon_server_object *object;
    struct horizon_server_handle_entry *entry = NULL;

    memset( &reply, 0, sizeof(reply) );
    reply.__header.error = horizon_server_parse_open_name( message, data, data_size, &name );
    if (reply.__header.error) return horizon_server_write_reply( connection->reply_fd, &reply, sizeof(reply), NULL, 0 );

    pthread_mutex_lock( &horizon_server_objects_mutex );
    object = horizon_server_find_named_object_any_locked( HORIZON_SERVER_OBJECT_MAPPING, &name );
    if (object && object->type != HORIZON_SERVER_OBJECT_MAPPING)
    {
        pthread_mutex_unlock( &horizon_server_objects_mutex );
        return horizon_server_write_status( connection->reply_fd, HORIZON_STATUS_OBJECT_TYPE_MISMATCH );
    }
    if (!object &&
        horizon_utf16_name_has_ascii_suffix( name.name, name.name_len, "__wine_session" ))
    {
        reply.__header.error = horizon_server_ensure_session_locked();
        if (!reply.__header.error)
        {
            if ((entry = horizon_server_create_handle_locked( HORIZON_SERVER_OBJECT_MAPPING )))
            {
                entry->object->file_fd = dup( horizon_session_fd );
                if (entry->object->file_fd == -1)
                    reply.__header.error = horizon_server_errno_status( errno );
                else
                {
                    entry->object->mapping_size = HORIZON_SESSION_MAPPING_SIZE;
                    entry->object->mapping_access = FILE_READ_DATA | FILE_WRITE_DATA;
                    entry->object->mapping_file_access = FILE_READ_DATA | FILE_WRITE_DATA;
                    entry->object->file_access = FILE_READ_DATA | FILE_WRITE_DATA;
                    entry->object->mapping_is_session = 1;
                    reply.__header.error = horizon_server_set_object_name( entry->object, &name );
                    if (!reply.__header.error) reply.handle = entry->handle;
                }

                if (reply.__header.error)
                {
                    horizon_server_unlink_handle_locked( entry );
                    free( entry );
                    entry = NULL;
                }
            }
            else reply.__header.error = HORIZON_STATUS_NO_MEMORY;
        }
    }
    else if (object)
    {
        if ((entry = horizon_server_create_handle_for_object_locked( object ))) reply.handle = entry->handle;
        else reply.__header.error = HORIZON_STATUS_NO_MEMORY;
    }
    else reply.__header.error = HORIZON_STATUS_OBJECT_NAME_NOT_FOUND;
    pthread_mutex_unlock( &horizon_server_objects_mutex );

    return horizon_server_write_reply( connection->reply_fd, &reply, sizeof(reply), NULL, 0 );
}

static int horizon_server_handle_atoms( struct horizon_server_connection *connection,
                                        const unsigned char *message, const void *data, unsigned int len )
{
    union generic_reply reply = {0};
    WCHAR name[MAX_ATOM_LEN];

    pthread_mutex_lock( &horizon_server_objects_mutex );
    horizon_atom_request( (const void *)message, data, len, &reply, name );
    pthread_mutex_unlock( &horizon_server_objects_mutex );
    return horizon_server_write_reply( connection->reply_fd, &reply, sizeof(reply), name,
                                       reply.reply_header.reply_size );
}

static unsigned int horizon_server_create_winstation_locked( const struct horizon_object_name *name,
                                                             unsigned int flags, unsigned int *handle )
{
    struct horizon_server_handle_entry *entry;
    unsigned int status;

    *handle = 0;
    status = horizon_server_create_named_object_handle_locked( HORIZON_SERVER_OBJECT_WINSTATION, name, &entry );
    if (entry)
    {
        if (status == HORIZON_STATUS_SUCCESS) entry->object->user_flags = flags;
        *handle = entry->handle;
    }
    return status;
}

static int horizon_server_handle_create_winstation( struct horizon_server_connection *connection,
                                                    const unsigned char *message,
                                                    const unsigned char *data, unsigned int data_size )
{
    const struct create_winstation_request *request = (const void *)message;
    struct create_winstation_reply reply;
    struct horizon_object_name name;

    memset( &reply, 0, sizeof(reply) );
    reply.__header.error = horizon_server_parse_object_attributes( data, data_size, &name );

    pthread_mutex_lock( &horizon_server_objects_mutex );
    if (!reply.__header.error)
        reply.__header.error = horizon_server_create_winstation_locked( &name, request->flags, &reply.handle );
    pthread_mutex_unlock( &horizon_server_objects_mutex );
    return horizon_server_write_reply( connection->reply_fd, &reply, sizeof(reply), NULL, 0 );
}

static int horizon_server_handle_open_winstation( struct horizon_server_connection *connection,
                                                  const unsigned char *message,
                                                  const unsigned char *data, unsigned int data_size )
{
    return horizon_server_handle_open_named_object( connection, message, data, data_size,
                                                   HORIZON_SERVER_OBJECT_WINSTATION );
}

static int horizon_server_handle_get_process_winstation( struct horizon_server_connection *connection )
{
    struct get_process_winstation_reply reply;

    memset( &reply, 0, sizeof(reply) );
    pthread_mutex_lock( &horizon_server_objects_mutex );
    reply.handle = horizon_process_winstation;
    pthread_mutex_unlock( &horizon_server_objects_mutex );
    return horizon_server_write_reply( connection->reply_fd, &reply, sizeof(reply), NULL, 0 );
}

static int horizon_server_handle_set_process_winstation( struct horizon_server_connection *connection,
                                                         const unsigned char *message )
{
    const struct set_process_winstation_request *request = (const void *)message;
    unsigned int status = HORIZON_STATUS_SUCCESS;

    pthread_mutex_lock( &horizon_server_objects_mutex );
    if (!horizon_server_find_handle_object_locked( request->handle, HORIZON_SERVER_OBJECT_WINSTATION ))
        status = HORIZON_STATUS_INVALID_HANDLE;
    else horizon_process_winstation = request->handle & ~3u;
    pthread_mutex_unlock( &horizon_server_objects_mutex );
    return horizon_server_write_status( connection->reply_fd, status );
}

static int horizon_server_handle_set_winstation_monitors( struct horizon_server_connection *connection,
                                                          const unsigned char *message )
{
    const struct set_winstation_monitors_request *request = (const void *)message;
    struct set_winstation_monitors_reply reply;
    struct horizon_server_object *winstation;

    memset( &reply, 0, sizeof(reply) );
    pthread_mutex_lock( &horizon_server_objects_mutex );
    if (!(winstation = horizon_server_find_handle_object_locked( horizon_process_winstation,
                                                                 HORIZON_SERVER_OBJECT_WINSTATION )))
        reply.__header.error = HORIZON_STATUS_INVALID_HANDLE;
    else
    {
        if (request->increment) winstation->monitor_serial++;
        reply.serial = winstation->monitor_serial;
    }
    pthread_mutex_unlock( &horizon_server_objects_mutex );
    return horizon_server_write_reply( connection->reply_fd, &reply, sizeof(reply), NULL, 0 );
}

static int horizon_server_handle_enum_winstation( struct horizon_server_connection *connection )
{
    struct enum_winstation_reply reply;

    memset( &reply, 0, sizeof(reply) );
    return horizon_server_write_reply( connection->reply_fd, &reply, sizeof(reply), NULL, 0 );
}

static unsigned int horizon_server_create_desktop_locked( const struct horizon_object_name *name,
                                                          unsigned int flags, unsigned int *handle )
{
    struct horizon_server_handle_entry *entry;
    shared_object_t *shared;
    struct obj_locator locator;
    unsigned int status;

    *handle = 0;
    if (!horizon_process_winstation) return HORIZON_STATUS_INVALID_HANDLE;
    if (!name->name_len) return HORIZON_STATUS_INVALID_HANDLE;

    status = horizon_server_create_named_object_handle_locked( HORIZON_SERVER_OBJECT_DESKTOP, name, &entry );
    if (!entry) return status;
    *handle = entry->handle;
    if (status != HORIZON_STATUS_SUCCESS) return status;

    if ((status = horizon_server_alloc_shared_object_locked( sizeof(desktop_shm_t), &locator )))
        return status;
    shared = horizon_server_shared_object_locked( locator );
    shared->shm.desktop.flags = flags;
    shared->shm.desktop.cursor.clip.right = 1280;
    shared->shm.desktop.cursor.clip.bottom = 720;
    if ((status = horizon_server_flush_session_range_locked( locator.offset, sizeof(*shared) )))
        return status;

    entry->object->desktop_locator = locator;
    entry->object->user_flags = flags;
    if (!horizon_input_desktop) horizon_input_desktop = entry->object;
    return HORIZON_STATUS_SUCCESS;
}

static int horizon_server_handle_create_desktop( struct horizon_server_connection *connection,
                                                 const unsigned char *message,
                                                 const unsigned char *data, unsigned int data_size )
{
    const struct create_desktop_request *request = (const void *)message;
    struct create_desktop_reply reply;
    struct horizon_object_name name;

    memset( &reply, 0, sizeof(reply) );
    reply.__header.error = horizon_server_parse_object_attributes( data, data_size, &name );

    pthread_mutex_lock( &horizon_server_objects_mutex );
    if (!reply.__header.error)
    {
        name.rootdir = horizon_process_winstation;
        reply.__header.error = horizon_server_create_desktop_locked( &name, request->flags, &reply.handle );
    }
    pthread_mutex_unlock( &horizon_server_objects_mutex );
    return horizon_server_write_reply( connection->reply_fd, &reply, sizeof(reply), NULL, 0 );
}

static int horizon_server_handle_open_desktop( struct horizon_server_connection *connection,
                                               const unsigned char *message,
                                               const unsigned char *data, unsigned int data_size )
{
    const struct open_desktop_request *request = (const void *)message;
    struct open_desktop_reply reply;
    struct horizon_object_name name;

    memset( &reply, 0, sizeof(reply) );
    memset( &name, 0, sizeof(name) );
    name.rootdir = request->winsta ? request->winsta : horizon_process_winstation;
    name.name = data;
    name.name_len = data_size;
    reply.__header.error = horizon_server_open_named_object_handle( HORIZON_SERVER_OBJECT_DESKTOP,
                                                                  &name, &reply.handle );
    return horizon_server_write_reply( connection->reply_fd, &reply, sizeof(reply), NULL, 0 );
}

static int horizon_server_handle_open_input_desktop( struct horizon_server_connection *connection )
{
    struct open_input_desktop_reply reply;

    memset( &reply, 0, sizeof(reply) );
    pthread_mutex_lock( &horizon_server_objects_mutex );
    if (!horizon_input_desktop) reply.__header.error = HORIZON_STATUS_INVALID_HANDLE;
    else
    {
        struct horizon_server_handle_entry *entry;

        if ((entry = horizon_server_create_handle_for_object_locked( horizon_input_desktop ))) reply.handle = entry->handle;
        else reply.__header.error = HORIZON_STATUS_NO_MEMORY;
    }
    pthread_mutex_unlock( &horizon_server_objects_mutex );
    return horizon_server_write_reply( connection->reply_fd, &reply, sizeof(reply), NULL, 0 );
}

static int horizon_server_handle_set_input_desktop( struct horizon_server_connection *connection,
                                                    const unsigned char *message )
{
    const struct set_input_desktop_request *request = (const void *)message;
    unsigned int status = HORIZON_STATUS_SUCCESS;
    struct horizon_server_object *desktop;

    pthread_mutex_lock( &horizon_server_objects_mutex );
    if (!(desktop = horizon_server_find_handle_object_locked( request->handle, HORIZON_SERVER_OBJECT_DESKTOP )))
        status = HORIZON_STATUS_INVALID_HANDLE;
    else horizon_input_desktop = desktop;
    pthread_mutex_unlock( &horizon_server_objects_mutex );
    return horizon_server_write_status( connection->reply_fd, status );
}

static int horizon_server_handle_get_thread_desktop( struct horizon_server_connection *connection,
                                                     const unsigned char *message )
{
    const struct get_thread_desktop_request *request = (const void *)message;
    struct get_thread_desktop_reply reply;
    struct horizon_server_object *desktop;

    (void)request;
    memset( &reply, 0, sizeof(reply) );
    pthread_mutex_lock( &horizon_server_objects_mutex );
    reply.handle = horizon_thread_desktop;
    if (reply.handle &&
        (desktop = horizon_server_find_handle_object_locked( reply.handle, HORIZON_SERVER_OBJECT_DESKTOP )))
        reply.locator = desktop->desktop_locator;
    pthread_mutex_unlock( &horizon_server_objects_mutex );
    return horizon_server_write_reply( connection->reply_fd, &reply, sizeof(reply), NULL, 0 );
}

static int horizon_server_handle_set_thread_desktop( struct horizon_server_connection *connection,
                                                     const unsigned char *message )
{
    const struct set_thread_desktop_request *request = (const void *)message;
    struct set_thread_desktop_reply reply;
    struct horizon_server_object *desktop;

    memset( &reply, 0, sizeof(reply) );
    (void)request;
    pthread_mutex_lock( &horizon_server_objects_mutex );
    if (!(desktop = horizon_server_find_handle_object_locked( request->handle, HORIZON_SERVER_OBJECT_DESKTOP )))
        reply.__header.error = HORIZON_STATUS_INVALID_HANDLE;
    else
    {
        horizon_thread_desktop = request->handle & ~3u;
        reply.locator = desktop->desktop_locator;
    }
    pthread_mutex_unlock( &horizon_server_objects_mutex );
    return horizon_server_write_reply( connection->reply_fd, &reply, sizeof(reply), NULL, 0 );
}

static int horizon_server_handle_set_user_object_info( struct horizon_server_connection *connection,
                                                       const unsigned char *message )
{
    const struct set_user_object_info_request *request = (const void *)message;
    struct set_user_object_info_reply reply;
    struct horizon_server_handle_entry *entry;

    memset( &reply, 0, sizeof(reply) );
    pthread_mutex_lock( &horizon_server_objects_mutex );
    if (!(entry = horizon_server_find_handle_locked( request->handle )))
        reply.__header.error = HORIZON_STATUS_INVALID_HANDLE;
    else if (entry->object->type != HORIZON_SERVER_OBJECT_WINSTATION &&
             entry->object->type != HORIZON_SERVER_OBJECT_DESKTOP)
        reply.__header.error = HORIZON_STATUS_OBJECT_TYPE_MISMATCH;
    else
    {
        reply.is_desktop = entry->object->type == HORIZON_SERVER_OBJECT_DESKTOP;
        reply.old_obj_flags = entry->object->user_flags;
        if (request->flags & HORIZON_SET_USER_OBJECT_SET_FLAGS)
            entry->object->user_flags = request->obj_flags;
    }
    pthread_mutex_unlock( &horizon_server_objects_mutex );
    return horizon_server_write_reply( connection->reply_fd, &reply, sizeof(reply), NULL, 0 );
}

static struct horizon_user_class *horizon_server_find_class_locked( unsigned int atom,
                                                                    unsigned long long instance )
{
    struct horizon_user_class *class;

    for (class = horizon_classes; class; class = class->next)
    {
        if (class->atom != atom) continue;
        if (!instance || !class->local || class->instance == instance) return class;
    }
    return NULL;
}

static int horizon_server_is_desktop_class( const struct horizon_user_class *class )
{
    return class && !class->local && class->base_atom == HORIZON_DESKTOP_ATOM;
}

static int horizon_server_is_message_class( const struct horizon_user_class *class )
{
    return class && !class->local && class->name &&
           horizon_utf16_name_equals_ascii( class->name, class->name_len, "Message" );
}

static unsigned int horizon_server_class_name_from_request_locked( const struct create_class_request *request,
                                                                   const unsigned char *data,
                                                                   unsigned int data_size,
                                                                   unsigned char *buffer,
                                                                   unsigned int buffer_size,
                                                                   const unsigned char **name,
                                                                   unsigned int *name_len )
{
    char atom_name[32];

    *name = data;
    *name_len = data_size;
    if (*name_len) return HORIZON_STATUS_SUCCESS;
    if (!request->atom) return HORIZON_STATUS_INVALID_PARAMETER;

    snprintf( atom_name, sizeof(atom_name), "#%u", request->atom );
    *name_len = horizon_utf16_from_ascii( buffer, buffer_size, atom_name );
    *name = buffer;
    return *name_len ? HORIZON_STATUS_SUCCESS : HORIZON_STATUS_INVALID_PARAMETER;
}

static int horizon_server_handle_create_class( struct horizon_server_connection *connection,
                                               const unsigned char *message,
                                               const unsigned char *data, unsigned int data_size )
{
    const struct create_class_request *request = (const void *)message;
    struct create_class_reply reply;
    struct horizon_user_class *class;
    shared_object_t *shared;
    struct obj_locator locator;
    const unsigned char *name;
    unsigned char atom_name[32];
    unsigned int name_len, atom = 0, base_atom = 0, base_offset = 0;
    unsigned long long shm_size;
    struct class_info info;
    int local;

    memset( &reply, 0, sizeof(reply) );
    if (data_size < sizeof(info))
        return horizon_server_write_status( connection->reply_fd, HORIZON_STATUS_INVALID_PARAMETER );
    memcpy( &info, data, sizeof(info) );
    data += sizeof(info);
    data_size -= sizeof(info);
    local = !request->fnid && !(info.style & 0x4000);

    pthread_mutex_lock( &horizon_server_objects_mutex );
    reply.__header.error = horizon_server_class_name_from_request_locked( request, data, data_size,
                                                                        atom_name, sizeof(atom_name),
                                                                        &name, &name_len );
    if (!reply.__header.error)
    {
        if (request->atom) reply.__header.error = horizon_grab_user_atom( request->atom, &atom );
        else reply.__header.error = horizon_user_atom( name, name_len, 1, &atom );
    }
    if (!reply.__header.error)
    {
        if (request->name_offset && request->name_offset < name_len / sizeof(WCHAR))
        {
            base_offset = request->name_offset;
            reply.__header.error = horizon_user_atom( name + base_offset * sizeof(WCHAR),
                                                      name_len - base_offset * sizeof(WCHAR), 1, &base_atom );
        }
        else reply.__header.error = horizon_grab_user_atom( atom, &base_atom );
    }
    if (!reply.__header.error)
    {
        struct horizon_user_class *existing = horizon_server_find_class_locked( atom, info.instance );

        /* As Wine's server: callers such as quartz's video window check for this
         * error to reuse a class they registered before; a local and a global
         * class may share a name. */
        if (existing && !existing->local == !local)
            reply.__header.error = 0xc0010582u;  /* ERROR_CLASS_ALREADY_EXISTS */
    }
    if (!reply.__header.error &&
        (info.cls_extra > 4096 || info.win_extra > 4096 ||
         name_len > MAX_ATOM_LEN * sizeof(unsigned short)))
        reply.__header.error = HORIZON_STATUS_INVALID_PARAMETER;
    if (!reply.__header.error)
    {
        shm_size = offsetof( class_shm_t, extra ) + info.cls_extra;
        reply.__header.error = horizon_server_alloc_shared_object_locked( shm_size, &locator );
    }
    if (!reply.__header.error)
    {
        if (!(class = calloc( 1, sizeof(*class) ))) reply.__header.error = HORIZON_STATUS_NO_MEMORY;
        else if (!(class->name = malloc( name_len )))
        {
            free( class );
            reply.__header.error = HORIZON_STATUS_NO_MEMORY;
        }
        else
        {
            memcpy( class->name, name, name_len );
            class->name_len = name_len;
            class->local = local;
            class->atom = atom;
            class->base_atom = base_atom;
            class->style = info.style;
            class->instance = info.instance;
            class->client_ptr = request->client_ptr;
            class->cls_extra = info.cls_extra;
            class->win_extra = info.win_extra;
            class->fnid = request->fnid;
            class->ansi = !!request->ansi;
            class->locator = locator;
            class->next = horizon_classes;
            horizon_classes = class;

            shared = horizon_server_shared_object_locked( locator );
            info.atom = base_atom;
            shared->shm.class.info = info;
            shared->shm.class.local = local;
            shared->shm.class.name_offset = base_offset;
            shared->shm.class.name_len = name_len;
            memcpy( (void *)shared->shm.class.name, name, name_len );
            memset( (void *)shared->shm.class.extra, 0, info.cls_extra );
            reply.__header.error = horizon_server_flush_session_range_locked(
                locator.offset, offsetof( shared_object_t, shm ) + shm_size );
            reply.locator = locator;
            reply.atom = base_atom;
            atom = base_atom = 0; /* owned by the linked class */
        }
    }
    horizon_release_user_atom( atom );
    horizon_release_user_atom( base_atom );
    pthread_mutex_unlock( &horizon_server_objects_mutex );

    TRACE( "Horizon server create_class atom %x base %x len %u status %08x.\n",
           request->atom, reply.atom, data_size, reply.__header.error );
    return horizon_server_write_reply( connection->reply_fd, &reply, sizeof(reply), NULL, 0 );
}

static int horizon_server_handle_destroy_class( struct horizon_server_connection *connection,
                                                const unsigned char *message,
                                                const unsigned char *data, unsigned int data_size )
{
    const struct destroy_class_request *request = (const void *)message;
    struct reply_header reply;
    struct horizon_user_class **ptr;
    unsigned int atom = request->atom;

    memset( &reply, 0, sizeof(reply) );
    pthread_mutex_lock( &horizon_server_objects_mutex );
    if (!atom) horizon_user_atom( data, data_size, 0, &atom );
    for (ptr = &horizon_classes; *ptr; ptr = &(*ptr)->next)
    {
        struct horizon_user_class *class = *ptr;

        if (class->atom != atom) continue;
        if (request->instance && class->local && class->instance != request->instance) continue;
        *ptr = class->next;
        horizon_release_user_atom( class->atom );
        horizon_release_user_atom( class->base_atom );
        free( class->name );
        free( class );
        pthread_mutex_unlock( &horizon_server_objects_mutex );
        return horizon_server_write_reply( connection->reply_fd, &reply, sizeof(reply), NULL, 0 );
    }
    reply.error = HORIZON_STATUS_INVALID_HANDLE;
    pthread_mutex_unlock( &horizon_server_objects_mutex );
    return horizon_server_write_reply( connection->reply_fd, &reply, sizeof(reply), NULL, 0 );
}

static unsigned int horizon_server_class_private_size( const struct horizon_user_class *class )
{
    if ((class->fnid & ~0x7fff) != 0x8000) return 0;
    if ((class->fnid & 0x7fff) == HORIZON_NTUSER_WNDPROC_DIALOG ||
        (class->fnid & 0x7fff) == HORIZON_NTUSER_WNDPROC_MDICLIENT) return 0;
    return class->win_extra;
}

static unsigned long long horizon_server_class_wndproc( const struct horizon_user_class *class,
                                                       volatile unsigned int *ansi )
{
    unsigned long long wndproc = horizon_server_shared_object_locked( class->locator )->shm.class.info.wndproc;
    unsigned int index = wndproc & 0xffff;

    if (wndproc != (0xffff0000u | index) || index >= HORIZON_NTUSER_NB_PROCS) *ansi = class->ansi;
    return wndproc;
}

static int horizon_server_handle_set_class_info( struct horizon_server_connection *connection,
                                                 const unsigned char *message )
{
    const struct set_class_info_request *request = (const void *)message;
    struct set_class_info_reply reply = {0};
    struct horizon_user_window *window;
    struct horizon_user_class *class;
    class_shm_t *shared;

    pthread_mutex_lock( &horizon_server_objects_mutex );
    if (!(window = horizon_server_find_window_locked( request->window )))
        reply.__header.error = HORIZON_STATUS_INVALID_HANDLE;
    else
    {
        class = window->class;
        shared = &horizon_server_shared_object_locked( class->locator )->shm.class;
        switch (request->offset)
        {
        case HORIZON_GCL_STYLE:
            reply.old_info = shared->info.style;
            shared->info.style = class->style = request->new_info;
            break;
        case HORIZON_GCL_CBWNDEXTRA:
            if (request->new_info > 4096) reply.__header.error = HORIZON_STATUS_INVALID_PARAMETER;
            else
            {
                reply.old_info = shared->info.win_extra;
                shared->info.win_extra = class->win_extra = request->new_info;
            }
            break;
        case HORIZON_GCLP_HMODULE:
            reply.old_info = shared->info.instance;
            shared->info.instance = class->instance = request->new_info;
            break;
        case HORIZON_GCLP_WNDPROC:
            reply.old_info = shared->info.wndproc;
            shared->info.wndproc = request->new_info;
            class->ansi = !!request->ansi;
            break;
        case HORIZON_GCLP_HCURSOR:
            reply.old_info = shared->info.cursor;
            shared->info.cursor = request->new_info;
            break;
        case HORIZON_GCLP_HBRBACKGROUND:
            reply.old_info = shared->info.background;
            shared->info.background = request->new_info;
            break;
        case HORIZON_GCLP_HICON:
            reply.old_info = shared->info.icon;
            shared->info.icon = request->new_info;
            break;
        case HORIZON_GCLP_HICONSM:
            reply.old_info = shared->info.icon_small;
            shared->info.icon_small = request->new_info;
            break;
        case HORIZON_GCLP_MENUNAME:
            reply.old_info = shared->info.menu_name;
            shared->info.menu_name = request->new_info;
            break;
        default:
            if (request->size > sizeof(request->new_info) || request->offset < 0 ||
                request->offset > (int)shared->info.cls_extra - (int)request->size)
                reply.__header.error = HORIZON_STATUS_INVALID_PARAMETER;
            else
            {
                memcpy( &reply.old_info, (const char *)shared->extra + request->offset, request->size );
                memcpy( (char *)shared->extra + request->offset, &request->new_info, request->size );
            }
            break;
        }
        if (!reply.__header.error)
            reply.__header.error = horizon_server_flush_session_range_locked( class->locator.offset,
                offsetof( shared_object_t, shm ) + sizeof(*shared) + shared->info.cls_extra );
    }
    pthread_mutex_unlock( &horizon_server_objects_mutex );
    return horizon_server_write_reply( connection->reply_fd, &reply, sizeof(reply), NULL, 0 );
}

static int horizon_server_handle_set_window_fnid( struct horizon_server_connection *connection,
                                                  const unsigned char *message )
{
    const struct set_window_fnid_request *request = (const void *)message;
    struct horizon_user_window *window;
    struct horizon_user_class *class;
    window_shm_t *shared;
    unsigned int status = HORIZON_STATUS_SUCCESS;

    pthread_mutex_lock( &horizon_server_objects_mutex );
    if (!(window = horizon_server_find_window_locked( request->handle )) ||
        !(class = horizon_server_find_class_locked( request->atom, 0 )))
        status = HORIZON_STATUS_INVALID_HANDLE;
    else
    {
        shared = &horizon_server_shared_object_locked( window->locator )->shm.window;
        if (shared->fnid && shared->fnid != class->fnid) status = HORIZON_STATUS_INVALID_PARAMETER;
        else
        {
            shared->fnid = class->fnid;
            shared->private_size = horizon_server_class_private_size( class );
            status = horizon_server_flush_session_range_locked( window->locator.offset,
                offsetof( shared_object_t, shm ) + sizeof(*shared) );
        }
    }
    pthread_mutex_unlock( &horizon_server_objects_mutex );
    return horizon_server_write_status( connection->reply_fd, status );
}

static unsigned int horizon_server_create_window_locked( unsigned int parent_handle,
                                                         unsigned int owner_handle,
                                                         unsigned int atom,
                                                         unsigned long long class_instance,
                                                         unsigned long long instance,
                                                         unsigned int dpi_context,
                                                         unsigned int style,
                                                         unsigned int ex_style,
                                                         unsigned int pid,
                                                         unsigned int tid,
                                                         struct horizon_user_window **ret )
{
    struct horizon_server_object *desktop;
    struct horizon_user_window *parent = NULL;
    struct horizon_user_window *window;
    struct horizon_user_class *class;
    shared_object_t *shared;
    struct obj_locator locator;
    unsigned int desktop_handle = horizon_thread_desktop;
    unsigned int status, handle;

    *ret = NULL;
    if (!desktop_handle) return HORIZON_STATUS_ACCESS_DENIED;
    if (!(desktop = horizon_server_find_handle_object_locked( desktop_handle, HORIZON_SERVER_OBJECT_DESKTOP )))
        return HORIZON_STATUS_INVALID_HANDLE;
    if (!(class = horizon_server_find_class_locked( atom, class_instance )))
        return HORIZON_STATUS_INVALID_HANDLE;
    if (parent_handle && !(parent = horizon_server_find_window_locked( parent_handle )))
        return HORIZON_STATUS_INVALID_HANDLE;

    if (!parent_handle)
    {
        if (horizon_server_is_desktop_class( class )) parent_handle = desktop->desktop_top_window;
        else if (horizon_server_is_message_class( class ))
            parent_handle = desktop->desktop_msg_window ? desktop->desktop_top_window : 0;
        else if (!(parent_handle = desktop->desktop_top_window))
            return HORIZON_STATUS_ACCESS_DENIED;
        if (parent_handle && !(parent = horizon_server_find_window_locked( parent_handle )))
            return HORIZON_STATUS_INVALID_HANDLE;
    }

    if ((status = horizon_server_alloc_shared_object_locked( sizeof(window_shm_t) + class->win_extra,
                                                              &locator )))
        return status;
    if (!(window = calloc( 1, sizeof(*window) ))) return HORIZON_STATUS_NO_MEMORY;
    if ((status = horizon_server_alloc_user_handle_locked( HORIZON_NTUSER_OBJ_WINDOW, locator,
                                                           pid, tid, &handle )))
    {
        free( window );
        return status;
    }

    shared = horizon_server_shared_object_locked( locator );
    shared->shm.window.class = class->locator;
    shared->shm.window.dpi_context = dpi_context ? dpi_context : HORIZON_NTUSER_DPI_PER_MONITOR_AWARE;
    if (parent && parent->parent)
        shared->shm.window.dpi_context = horizon_server_shared_object_locked( parent->locator )->shm.window.dpi_context;
    shared->shm.window.fnid = class->fnid;
    shared->shm.window.ansi = class->ansi;
    shared->shm.window.dpi = (struct ratio){ 96, 1 };
    shared->shm.window.raw_dpi = shared->shm.window.dpi;
    shared->shm.window.extra_size = class->win_extra;
    shared->shm.window.private_size = horizon_server_class_private_size( class );
    shared->shm.window.info.instance = instance;
    shared->shm.window.info.wndproc = horizon_server_shared_object_locked( class->locator )->shm.class.info.wndproc;
    if ((status = horizon_server_flush_session_range_locked(
             locator.offset, offsetof( shared_object_t, shm ) +
             sizeof(window_shm_t) + class->win_extra )))
    {
        free( window );
        return status;
    }

    window->handle = handle;
    window->parent = parent_handle;
    window->owner = owner_handle;
    window->pid = pid;
    window->tid = tid;
    window->atom = atom;
    window->style = style;
    window->ex_style = ex_style;
    window->is_unicode = 1;
    window->monitor_dpi = 96;
    window->instance = instance;
    window->last_active = handle;
    window->desktop_handle = desktop_handle;
    window->class = class;
    window->locator = locator;
    window->next = horizon_windows;
    horizon_windows = window;

    if (!parent)
    {
        if (horizon_server_is_desktop_class( class )) desktop->desktop_top_window = handle;
        else if (horizon_server_is_message_class( class )) desktop->desktop_msg_window = handle;
    }

    *ret = window;
    return HORIZON_STATUS_SUCCESS;
}

static int horizon_server_handle_create_window( struct horizon_server_connection *connection,
                                                const unsigned char *message,
                                                const unsigned char *data, unsigned int data_size )
{
    const struct create_window_request *request = (const void *)message;
    struct create_window_reply reply;
    struct horizon_user_window *window = NULL;
    unsigned int atom = request->atom;

    memset( &reply, 0, sizeof(reply) );
    pthread_mutex_lock( &horizon_server_objects_mutex );
    if (!atom) horizon_user_atom( data, data_size, 0, &atom );
    if (!atom) reply.__header.error = HORIZON_STATUS_INVALID_HANDLE;
    else
    {
        reply.__header.error = horizon_server_create_window_locked( request->parent, request->owner,
                                                                  atom, request->class_instance,
                                                                  request->instance, request->dpi_context,
                                                                  request->style, request->ex_style,
                                                                  connection->pid, connection->tid,
                                                                  &window );
        if (!reply.__header.error && window)
        {
            shared_object_t *shared = horizon_server_shared_object_locked( window->locator );
            shared->shm.window.ansi = !!request->ansi;
            shared->shm.window.info.wndproc = horizon_server_class_wndproc( window->class, &shared->shm.window.ansi );
            shared->shm.window.dpi = request->dpi;
            shared->shm.window.raw_dpi = request->raw_dpi;
            window->monitor_dpi = request->dpi.den ? request->dpi.num / request->dpi.den : 96;
            window->is_unicode = !shared->shm.window.ansi;
            reply.__header.error = horizon_server_flush_session_range_locked(
                window->locator.offset, offsetof( shared_object_t, shm ) + sizeof(shared->shm.window) );
            reply.handle = window->handle;
            reply.parent = window->parent;
            reply.owner = window->owner;
            reply.class_ptr = window->class->client_ptr;
        }
    }
    pthread_mutex_unlock( &horizon_server_objects_mutex );

    TRACE( "Horizon server create_window atom %x parent %08x -> %08x status %08x.\n",
           atom, request->parent, reply.handle, reply.__header.error );
    horizon_trace( "[HZUSER] create_window atom=%#x parent=%08x pid=%u tid=%u -> hwnd=%08x err=%08x\n",
                   atom, request->parent, connection->pid, connection->tid,
                   reply.handle, reply.__header.error );
    return horizon_server_write_reply( connection->reply_fd, &reply, sizeof(reply), NULL, 0 );
}

static int horizon_server_handle_destroy_window( struct horizon_server_connection *connection,
                                                 const unsigned char *message )
{
    const struct destroy_window_request *request = (const void *)message;
    struct horizon_user_window **ptr;
    input_shm_t *input;
    unsigned int status = HORIZON_STATUS_INVALID_HANDLE;

    pthread_mutex_lock( &horizon_server_objects_mutex );
    for (ptr = &horizon_windows; *ptr;)
    {
        struct horizon_user_window *window = *ptr;
        struct horizon_window_property *property;

        if (request->handle ? window->handle != request->handle :
            window->pid != connection->pid || window->tid != connection->tid)
        {
            ptr = &window->next;
            continue;
        }
        *ptr = window->next;
        horizon_message_queue_drop( &horizon_posted_messages, window->tid, window->handle );
        horizon_win_timers_drop( &horizon_timers, window->tid, window->handle );
        if (horizon_clip_window_destroyed( &horizon_clipboard, window->handle )) horizon_server_clipboard_notify_locked();
        if ((input = horizon_server_input_shared_locked( window->tid )) &&
            (input->active == window->handle || input->focus == window->handle ||
             input->capture == window->handle || input->menu_owner == window->handle ||
             input->move_size == window->handle || input->caret == window->handle))
        {
            if (input->active == window->handle) input->active = 0;
            if (input->focus == window->handle) input->focus = 0;
            if (input->capture == window->handle) input->capture = 0;
            if (input->menu_owner == window->handle) input->menu_owner = 0;
            if (input->move_size == window->handle) input->move_size = 0;
            if (input->caret == window->handle) horizon_server_set_caret_window_locked( input, 0, 0, 0 );
            horizon_server_flush_input_locked( input );
        }
        while ((property = window->properties))
        {
            window->properties = property->next;
            horizon_release_user_atom( property->atom );
            free( property );
        }
        free( window->text );
        free( window->win_region );
        free( window );
        status = HORIZON_STATUS_SUCCESS;
        if (request->handle) break;
    }
    if (!request->handle) status = HORIZON_STATUS_SUCCESS;
    horizon_server_refresh_queues_locked();
    pthread_mutex_unlock( &horizon_server_objects_mutex );
    return horizon_server_write_status( connection->reply_fd, status );
}

static void horizon_server_window_screen_rects_locked( const struct horizon_user_window *window,
                                                       struct rectangle *window_rect,
                                                       struct rectangle *client_rect );

static void horizon_server_offset_rect( struct rectangle *rect, int x, int y )
{
    rect->left += x;
    rect->right += x;
    rect->top += y;
    rect->bottom += y;
}

static int horizon_server_rect_empty( const struct rectangle *rect )
{
    return rect->left >= rect->right || rect->top >= rect->bottom;
}

static struct rectangle horizon_server_intersect_rect( struct rectangle a,
                                                               struct rectangle b )
{
    struct rectangle ret;

    ret.left = a.left > b.left ? a.left : b.left;
    ret.top = a.top > b.top ? a.top : b.top;
    ret.right = a.right < b.right ? a.right : b.right;
    ret.bottom = a.bottom < b.bottom ? a.bottom : b.bottom;
    if (horizon_server_rect_empty( &ret ))
        ret.left = ret.top = ret.right = ret.bottom = 0;
    return ret;
}

static struct rectangle horizon_server_union_rect( struct rectangle a,
                                                           struct rectangle b )
{
    if (horizon_server_rect_empty( &a )) return b;
    if (horizon_server_rect_empty( &b )) return a;
    if (b.left < a.left) a.left = b.left;
    if (b.top < a.top) a.top = b.top;
    if (b.right > a.right) a.right = b.right;
    if (b.bottom > a.bottom) a.bottom = b.bottom;
    return a;
}

static void horizon_server_window_screen_rects_locked( const struct horizon_user_window *window,
                                                       struct rectangle *window_rect,
                                                       struct rectangle *client_rect );

static void horizon_server_mark_window_update_locked( struct horizon_user_window *window,
                                                      struct rectangle dirty,
                                                      int erase )
{
    if (horizon_server_rect_empty( &dirty )) return;

    if (window->has_update_rect)
        window->update_rect = horizon_server_union_rect( window->update_rect, dirty );
    else
        window->update_rect = dirty;
    window->has_update_rect = 1;
    if (erase) window->needs_erase = 1;
}

static void horizon_server_redraw_children_locked( struct horizon_user_window *parent,
                                                   struct rectangle dirty,
                                                   unsigned int flags )
{
    struct horizon_user_window *child;

    if (flags & HORIZON_RDW_NOCHILDREN) return;
    if (parent->style & HORIZON_WS_MINIMIZE) return;
    if ((parent->style & HORIZON_WS_CLIPCHILDREN) &&
        !(flags & HORIZON_RDW_ALLCHILDREN)) return;

    for (child = horizon_windows; child; child = child->next)
    {
        struct rectangle child_window, child_client, child_dirty;

        if (child->parent != parent->handle || !(child->style & HORIZON_WS_VISIBLE)) continue;
        horizon_server_window_screen_rects_locked( child, &child_window, &child_client );
        child_dirty = horizon_server_intersect_rect( dirty, child_window );
        if (horizon_server_rect_empty( &child_dirty )) continue;

        horizon_server_mark_window_update_locked( child, child_dirty, 1 );
        child->needs_nonclient = 1;
        horizon_server_redraw_children_locked( child, child_dirty,
                                               flags | HORIZON_RDW_FRAME | HORIZON_RDW_ERASE );
    }
}

static unsigned int horizon_server_window_update_flags_locked( const struct horizon_user_window *window,
                                                               unsigned int flags )
{
    unsigned int ret = 0;

    if ((flags & HORIZON_UPDATE_NONCLIENT) && window->has_update_rect && window->needs_nonclient)
        ret |= HORIZON_UPDATE_NONCLIENT;
    if ((flags & HORIZON_UPDATE_ERASE) && window->has_update_rect && window->needs_erase)
        ret |= HORIZON_UPDATE_ERASE;
    if ((flags & HORIZON_UPDATE_PAINT) && window->has_update_rect)
        ret |= HORIZON_UPDATE_PAINT;
    if ((flags & HORIZON_UPDATE_INTERNALPAINT) && window->has_internal_paint)
        ret |= HORIZON_UPDATE_INTERNALPAINT;
    return ret;
}

static unsigned int horizon_server_find_window_update_locked( struct horizon_user_window *window,
                                                              struct horizon_user_window *from_child,
                                                              unsigned int flags, int *past_from,
                                                              struct horizon_user_window **found )
{
    struct horizon_user_window *child;
    unsigned int ret;

    if (!*past_from)
    {
        if (window == from_child) *past_from = 1;
    }
    else if ((ret = horizon_server_window_update_flags_locked( window, flags )))
    {
        *found = window;
        return ret;
    }

    if (flags & HORIZON_UPDATE_NOCHILDREN) return 0;
    if (window->style & HORIZON_WS_MINIMIZE) return 0;
    if (!(flags & HORIZON_UPDATE_ALLCHILDREN) &&
        !(window->style & HORIZON_WS_CLIPCHILDREN)) return 0;

    for (child = horizon_windows; child; child = child->next)
    {
        if (child->parent != window->handle || !(child->style & HORIZON_WS_VISIBLE)) continue;
        if ((ret = horizon_server_find_window_update_locked( child, from_child, flags,
                                                             past_from, found )))
            return ret;
    }
    return 0;
}

static unsigned long long horizon_server_get_window_info_locked( const struct horizon_user_window *window,
                                                                 int offset, unsigned int size,
                                                                 unsigned int *status )
{
    window_shm_t *shared = &horizon_server_shared_object_locked( window->locator )->shm.window;
    unsigned long long value = 0;
    *status = HORIZON_STATUS_SUCCESS;
    switch (offset)
    {
    case HORIZON_GWL_STYLE:
        return window->style;
    case HORIZON_GWL_EXSTYLE:
        return window->ex_style;
    case HORIZON_GWLP_ID:
        return shared->info.id;
    case HORIZON_GWLP_HINSTANCE:
        return shared->info.instance;
    case HORIZON_GWLP_WNDPROC:
        return shared->info.wndproc;
    case HORIZON_GWLP_USERDATA:
        return shared->info.user_data;
    default:
        if (size > sizeof(unsigned long long) ||
            offset < 0 || offset > (int)shared->extra_size - (int)size)
            *status = HORIZON_STATUS_INVALID_PARAMETER;
        else memcpy( &value, (const char *)shared->extra + offset, size );
        return value;
    }
}

static void horizon_server_set_window_info_locked( struct horizon_user_window *window, int offset,
                                                   unsigned long long value, unsigned int size,
                                                   unsigned int ansi, unsigned int internal,
                                                   lparam_t *old_value,
                                                   unsigned int *status )
{
    window_shm_t *shared = &horizon_server_shared_object_locked( window->locator )->shm.window;
    *old_value = horizon_server_get_window_info_locked( window, offset, size, status );
    if (*status) return;
    if (offset >= 0 && !internal && offset < shared->private_size)
    {
        *status = HORIZON_STATUS_INVALID_PARAMETER;
        return;
    }

    switch (offset)
    {
    case HORIZON_GWL_STYLE:
        window->style = value;
        break;
    case HORIZON_GWL_EXSTYLE:
        window->ex_style = value;
        break;
    case HORIZON_GWLP_ID:
        shared->info.id = window->id = value;
        break;
    case HORIZON_GWLP_HINSTANCE:
        shared->info.instance = window->instance = value;
        break;
    case HORIZON_GWLP_WNDPROC:
        shared->info.wndproc = value ? value : horizon_server_class_wndproc( window->class, &ansi );
        shared->ansi = !!ansi;
        window->is_unicode = !ansi;
        break;
    case HORIZON_GWLP_USERDATA:
        if (size <= sizeof(unsigned short)) value = (shared->info.user_data & ~0xffffull) | (value & 0xffff);
        shared->info.user_data = window->user_data = value;
        break;
    default:
        memcpy( (char *)shared->extra + offset, &value, size );
        break;
    }
    *status = horizon_server_flush_session_range_locked( window->locator.offset,
        offsetof( shared_object_t, shm ) + sizeof(*shared) + shared->extra_size );
}

static int horizon_server_handle_set_window_owner( struct horizon_server_connection *connection,
                                                   const unsigned char *message )
{
    const struct set_window_owner_request *request = (const void *)message;
    struct set_window_owner_reply reply;
    struct horizon_user_window *window;

    memset( &reply, 0, sizeof(reply) );
    pthread_mutex_lock( &horizon_server_objects_mutex );
    if (!(window = horizon_server_find_window_locked( request->handle )))
        reply.__header.error = HORIZON_STATUS_INVALID_HANDLE;
    else if (request->owner && !horizon_server_find_window_locked( request->owner ))
        reply.__header.error = HORIZON_STATUS_INVALID_HANDLE;
    else
    {
        reply.prev_owner = window->owner;
        reply.full_owner = window->owner = request->owner;
    }
    pthread_mutex_unlock( &horizon_server_objects_mutex );
    return horizon_server_write_reply( connection->reply_fd, &reply, sizeof(reply), NULL, 0 );
}

static int horizon_server_handle_get_window_info( struct horizon_server_connection *connection,
                                                  const unsigned char *message )
{
    const struct get_window_info_request *request = (const void *)message;
    struct get_window_info_reply reply;
    struct horizon_user_window *window;

    memset( &reply, 0, sizeof(reply) );
    pthread_mutex_lock( &horizon_server_objects_mutex );
    if (!(window = horizon_server_find_window_locked( request->handle )))
        reply.__header.error = HORIZON_STATUS_INVALID_HANDLE;
    else
    {
        reply.last_active = window->last_active ? window->last_active : window->handle;
        reply.info = horizon_server_get_window_info_locked( window, request->offset,
                                                            request->size, &reply.__header.error );
    }
    pthread_mutex_unlock( &horizon_server_objects_mutex );
    return horizon_server_write_reply( connection->reply_fd, &reply, sizeof(reply), NULL, 0 );
}

static int horizon_server_handle_init_window_info( struct horizon_server_connection *connection,
                                                   const unsigned char *message )
{
    const struct init_window_info_request *request = (const void *)message;
    struct horizon_user_window *window;
    unsigned int status = HORIZON_STATUS_SUCCESS;

    pthread_mutex_lock( &horizon_server_objects_mutex );
    if (!(window = horizon_server_find_window_locked( request->handle )))
        status = HORIZON_STATUS_INVALID_HANDLE;
    else
    {
        window->style = request->style;
        window->ex_style = request->ex_style;
    }
    pthread_mutex_unlock( &horizon_server_objects_mutex );
    return horizon_server_write_status( connection->reply_fd, status );
}

static int horizon_server_handle_set_window_info( struct horizon_server_connection *connection,
                                                  const unsigned char *message )
{
    const struct set_window_info_request *request = (const void *)message;
    struct set_window_info_reply reply;
    struct horizon_user_window *window;

    memset( &reply, 0, sizeof(reply) );
    pthread_mutex_lock( &horizon_server_objects_mutex );
    if (!(window = horizon_server_find_window_locked( request->handle )))
        reply.__header.error = HORIZON_STATUS_INVALID_HANDLE;
    else
    {
        reply.old_ansi = !window->is_unicode;
        horizon_server_set_window_info_locked( window, request->offset, request->new_info,
                                               request->size, request->new_ansi, request->internal, &reply.old_info,
                                               &reply.__header.error );
    }
    pthread_mutex_unlock( &horizon_server_objects_mutex );
    return horizon_server_write_reply( connection->reply_fd, &reply, sizeof(reply), NULL, 0 );
}

/* All windows live in one list. A window's siblings are the entries with the
 * same parent, in list order; children of a parent are interleaved with their
 * own children, so neighbors in the list are not necessarily siblings. The
 * tree and the window lists below both follow this order. */
static void horizon_server_window_tree_locked( const struct horizon_user_window *window,
                                               struct get_window_tree_reply *reply )
{
    const struct horizon_user_window *iter;
    int seen = 0;

    reply->parent = window->parent;
    reply->owner = window->owner;
    for (iter = horizon_windows; iter; iter = iter->next)
    {
        if (iter->parent == window->handle)
        {
            if (!reply->first_child) reply->first_child = iter->handle;
            reply->last_child = iter->handle;
        }
        /* As in the Wine server, a window without a parent has no siblings. */
        if (!window->parent || iter->parent != window->parent) continue;
        if (!reply->first_sibling) reply->first_sibling = iter->handle;
        reply->last_sibling = iter->handle;
        if (iter == window) seen = 1;
        else if (!seen) reply->prev_sibling = iter->handle;
        else if (!reply->next_sibling) reply->next_sibling = iter->handle;
    }
}

static void horizon_server_append_window_locked( const struct horizon_user_window *window, unsigned int tid,
                                                 unsigned int *handles, unsigned int *count,
                                                 unsigned int max_count )
{
    if (tid && window->tid != tid) return;
    if (*count < max_count) handles[*count] = window->handle;
    (*count)++;
}

/* Children of "parent" from "start" on (all when NULL), each followed by its
 * descendants when "recurse" is set, as server/window.c get_window_list(). */
static void horizon_server_window_list_locked( unsigned int parent, const struct horizon_user_window *start,
                                               unsigned int tid, int recurse, unsigned int *handles,
                                               unsigned int *count, unsigned int max_count )
{
    const struct horizon_user_window *iter;

    for (iter = horizon_windows; iter; iter = iter->next)
    {
        if (iter->parent != parent) continue;
        if (start && iter != start) continue;
        start = NULL;
        horizon_server_append_window_locked( iter, tid, handles, count, max_count );
        if (recurse) horizon_server_window_list_locked( iter->handle, NULL, tid, 1, handles, count, max_count );
    }
}

static int horizon_server_handle_get_window_tree( struct horizon_server_connection *connection,
                                                  const unsigned char *message )
{
    const struct get_window_tree_request *request = (const void *)message;
    struct get_window_tree_reply reply;
    struct horizon_user_window *window;

    memset( &reply, 0, sizeof(reply) );
    pthread_mutex_lock( &horizon_server_objects_mutex );
    if (!(window = horizon_server_find_window_locked( request->handle )))
        reply.__header.error = HORIZON_STATUS_INVALID_HANDLE;
    else
        horizon_server_window_tree_locked( window, &reply );
    pthread_mutex_unlock( &horizon_server_objects_mutex );
    return horizon_server_write_reply( connection->reply_fd, &reply, sizeof(reply), NULL, 0 );
}

/* NtUserBuildHwndList: EnumWindows, EnumChildWindows and GetDlgItem. */
static int horizon_server_handle_get_window_list( struct horizon_server_connection *connection,
                                                  const unsigned char *message )
{
    const struct get_window_list_request *request = (const void *)message;
    struct get_window_list_reply reply;
    struct horizon_user_window *window = NULL, *msg_window;
    struct horizon_server_object *desktop, *thread;
    unsigned int *handles = NULL, count = 0, returned, max_count = request->__header.reply_size / sizeof(*handles);
    int ret;

    memset( &reply, 0, sizeof(reply) );
    if (max_count && !(handles = malloc( max_count * sizeof(*handles) )))
        reply.__header.error = HORIZON_STATUS_NO_MEMORY;

    pthread_mutex_lock( &horizon_server_objects_mutex );
    for (thread = horizon_server_threads; request->tid && thread; thread = thread->thread_next)
        if (thread->thread.tid == request->tid) break;
    if (reply.__header.error) ;
    else if (request->handle && !(window = horizon_server_find_window_locked( request->handle )))
        reply.__header.error = HORIZON_STATUS_INVALID_HANDLE;
    else if (request->tid && !thread)
        reply.__header.error = HORIZON_STATUS_INVALID_HANDLE;
    else if (request->desktop || !window)  /* top-level windows */
    {
        desktop = horizon_server_find_handle_object_locked( request->desktop ? request->desktop :
                                                            horizon_thread_desktop,
                                                            HORIZON_SERVER_OBJECT_DESKTOP );
        if (request->desktop && !desktop) reply.__header.error = HORIZON_STATUS_INVALID_HANDLE;
        else if (desktop && desktop->desktop_top_window && !(request->desktop && request->children))
            horizon_server_window_list_locked( desktop->desktop_top_window, NULL, request->tid, 0,
                                               handles, &count, max_count );
    }
    else if (request->children)
        horizon_server_window_list_locked( window->handle, NULL, request->tid, 1, handles, &count, max_count );
    else if (window->parent)  /* siblings from this window on */
        horizon_server_window_list_locked( window->parent, window, request->tid, 0, handles, &count, max_count );
    else
    {
        horizon_server_append_window_locked( window, request->tid, handles, &count, max_count );
        desktop = horizon_server_find_handle_object_locked( horizon_thread_desktop,
                                                            HORIZON_SERVER_OBJECT_DESKTOP );
        if (desktop && desktop->desktop_top_window == window->handle &&
            (msg_window = horizon_server_find_window_locked( desktop->desktop_msg_window )))
            horizon_server_append_window_locked( msg_window, request->tid, handles, &count, max_count );
    }
    pthread_mutex_unlock( &horizon_server_objects_mutex );

    reply.count = count;
    returned = count <= max_count ? count : 0;
    if (!reply.__header.error && count > max_count) reply.__header.error = HORIZON_STATUS_BUFFER_TOO_SMALL;
    if (reply.__header.error) returned = 0;
    reply.__header.reply_size = returned * sizeof(*handles);
    horizon_trace( "[HZUSER] get_window_list desktop=%x hwnd=%08x tid=%04x children=%d count=%u max=%u err=%08x\n",
                   request->desktop, request->handle, request->tid, request->children, count, max_count,
                   reply.__header.error );
    ret = horizon_server_write_reply( connection->reply_fd, &reply, sizeof(reply), handles,
                                      returned * sizeof(*handles) );
    free( handles );
    return ret;
}

/* server/window.c's link_window on the flat window list, where siblings keep
 * their z-order, top first: previous is a sibling's handle, or one of these.
 * SetWindowPos used to leave every window where it was created, so a window
 * raised over a later one stayed under it for the mouse (WarCraft III's menus
 * got no hover or clicks). */
#define HORIZON_LINK_TOP       0u
#define HORIZON_LINK_BOTTOM    1u
#define HORIZON_LINK_TOPMOST   0xffffffffu
#define HORIZON_LINK_NOTOPMOST 0xfffffffeu

static void horizon_server_link_window_locked( struct horizon_user_window *window, unsigned int previous )
{
    struct horizon_user_window **ptr, **before = NULL, *after = NULL, *sibling;

    if (previous == HORIZON_LINK_NOTOPMOST)
    {
        if (!(window->ex_style & HORIZON_WS_EX_TOPMOST)) return;  /* nothing to do */
        window->ex_style &= ~HORIZON_WS_EX_TOPMOST;
        previous = HORIZON_LINK_TOP;
    }
    for (ptr = &horizon_windows; *ptr; ptr = &(*ptr)->next)
    {
        if (*ptr != window) continue;
        *ptr = window->next;
        break;
    }
    window->next = NULL;

    if (previous != HORIZON_LINK_TOP && previous != HORIZON_LINK_BOTTOM && previous != HORIZON_LINK_TOPMOST)
    {
        after = horizon_server_find_window_locked( previous );
        window->next = after->next;
        after->next = window;
        if (!(after->ex_style & HORIZON_WS_EX_TOPMOST)) window->ex_style &= ~HORIZON_WS_EX_TOPMOST;
        else
        {
            for (sibling = window->next; sibling && sibling->parent != window->parent; sibling = sibling->next) ;
            if (sibling && (sibling->ex_style & HORIZON_WS_EX_TOPMOST)) window->ex_style |= HORIZON_WS_EX_TOPMOST;
        }
        return;
    }

    if (previous == HORIZON_LINK_BOTTOM) window->ex_style &= ~HORIZON_WS_EX_TOPMOST;
    if (previous == HORIZON_LINK_TOPMOST) window->ex_style |= HORIZON_WS_EX_TOPMOST;
    for (ptr = &horizon_windows; *ptr; ptr = &(*ptr)->next)
    {
        sibling = *ptr;
        if (sibling->parent != window->parent) continue;
        after = sibling;  /* the last sibling so far */
        if (before || previous == HORIZON_LINK_BOTTOM) continue;
        /* HWND_TOP puts a window that is not topmost above the first sibling
         * that is not either, or above its own topmost owner, and so topmost. */
        if ((window->ex_style & HORIZON_WS_EX_TOPMOST) || !(sibling->ex_style & HORIZON_WS_EX_TOPMOST))
            before = ptr;
        else if (sibling->handle == window->owner)
        {
            window->ex_style |= HORIZON_WS_EX_TOPMOST;
            before = ptr;
        }
    }
    if (before)
    {
        window->next = *before;
        *before = window;
    }
    else if (after)
    {
        window->next = after->next;
        after->next = window;
    }
    else
    {
        window->next = horizon_windows;
        horizon_windows = window;
    }
}

/* SetParent and GetAncestor's list of parents. Without them SetParent failed,
 * so a window given an owner that way (a DirectShow video window put in
 * WarCraft III's movie window) stayed top-level, over its would-be parent. */

/* server/window.c's set_parent_window: the window goes to the top of its new
 * siblings. Moving the desktop, or a window under itself or one of its own
 * children, is refused. */
static unsigned int horizon_server_set_parent_locked( struct horizon_user_window *window,
                                                      struct horizon_user_window *parent )
{
    struct horizon_user_window *ptr;

    if (!window->parent) return HORIZON_STATUS_INVALID_PARAMETER;
    for (ptr = parent; ptr; ptr = ptr->parent ? horizon_server_find_window_locked( ptr->parent ) : NULL)
        if (ptr == window) return HORIZON_STATUS_INVALID_PARAMETER;
    window->parent = parent->handle;
    horizon_server_link_window_locked( window, HORIZON_LINK_TOP );
    return HORIZON_STATUS_SUCCESS;
}

/* The window's parents, its own first, up to the desktop: all of them are
 * counted, and the first max_count stored. */
static unsigned int horizon_server_window_parents_locked( struct horizon_user_window *window,
                                                          unsigned int *handles, unsigned int max_count )
{
    unsigned int count = 0;

    while (window->parent)
    {
        if (count < max_count) handles[count] = window->parent;
        count++;
        if (!(window = horizon_server_find_window_locked( window->parent ))) break;
    }
    return count;
}

static int horizon_server_handle_set_parent( struct horizon_server_connection *connection,
                                             const unsigned char *message )
{
    const struct set_parent_request *request = (const void *)message;
    struct set_parent_reply reply;
    struct horizon_user_window *window, *parent = NULL;

    memset( &reply, 0, sizeof(reply) );
    pthread_mutex_lock( &horizon_server_objects_mutex );
    if (!(window = horizon_server_find_window_locked( request->handle )) ||
        !(parent = horizon_server_find_window_locked( request->parent )))
        reply.__header.error = HORIZON_STATUS_INVALID_HANDLE;
    else
    {
        unsigned int old_parent = window->parent;

        if (!(reply.__header.error = horizon_server_set_parent_locked( window, parent )))
        {
            reply.old_parent = old_parent;
            reply.full_parent = parent->handle;
        }
    }
    horizon_trace( "[HZUSER] set_parent hwnd=%08x parent=%08x old=%08x err=%08x\n",
                   request->handle, request->parent, reply.old_parent, reply.__header.error );
    pthread_mutex_unlock( &horizon_server_objects_mutex );
    return horizon_server_write_reply( connection->reply_fd, &reply, sizeof(reply), NULL, 0 );
}

static int horizon_server_handle_get_window_parents( struct horizon_server_connection *connection,
                                                     const unsigned char *message )
{
    const struct get_window_parents_request *request = (const void *)message;
    struct get_window_parents_reply reply;
    struct horizon_user_window *window;
    unsigned int handles[64], count = 0, returned;

    memset( &reply, 0, sizeof(reply) );
    pthread_mutex_lock( &horizon_server_objects_mutex );
    if ((window = horizon_server_find_window_locked( request->handle )))
        count = horizon_server_window_parents_locked( window, handles, sizeof(handles) / sizeof(*handles) );
    pthread_mutex_unlock( &horizon_server_objects_mutex );

    /* As server/window.c: an unknown window has none; the reply holds as many
     * as fit, and the count of all of them. */
    reply.count = count;
    returned = count < sizeof(handles) / sizeof(*handles) ? count : sizeof(handles) / sizeof(*handles);
    if (returned > request->__header.reply_size / sizeof(*handles))
        returned = request->__header.reply_size / sizeof(*handles);
    reply.__header.reply_size = returned * sizeof(*handles);
    return horizon_server_write_reply( connection->reply_fd, &reply, sizeof(reply), handles,
                                       reply.__header.reply_size );
}

static int horizon_server_handle_set_window_pos( struct horizon_server_connection *connection,
                                                 const unsigned char *message,
                                                 const unsigned char *data, unsigned int data_size )
{
    const struct set_window_pos_request *request = (const void *)message;
    const struct rectangle *extra = (const void *)data;
    struct set_window_pos_reply reply;
    struct horizon_user_window *window, *previous;
    struct rectangle old_window, old_client;
    int geometry_changed;

    memset( &reply, 0, sizeof(reply) );
    pthread_mutex_lock( &horizon_server_objects_mutex );
    if (!(window = horizon_server_find_window_locked( request->handle )))
        reply.__header.error = HORIZON_STATUS_INVALID_HANDLE;
    /* A window placed after another must be its sibling. */
    else if (!(request->swp_flags & HORIZON_SWP_NOZORDER) && window->parent && (int)request->previous > 1 &&
             request->previous != window->handle &&
             (!(previous = horizon_server_find_window_locked( request->previous )) ||
              previous->parent != window->parent))
        reply.__header.error = previous ? HORIZON_STATUS_INVALID_PARAMETER : HORIZON_STATUS_INVALID_HANDLE;
    else if (request->window.right < request->window.left ||
             request->window.bottom < request->window.top)
        reply.__header.error = HORIZON_STATUS_INVALID_PARAMETER;
    else
    {
        if (!(request->swp_flags & HORIZON_SWP_NOZORDER) && window->parent && request->previous != window->handle)
            horizon_server_link_window_locked( window, request->previous );
        old_window = window->window_rect;
        old_client = window->client_rect;
        window->window_rect = request->window;
        window->client_rect = request->client;
        horizon_trace( "[HZGEOM] hwnd=%08x parent=%08x swp=%x window=%d,%d-%d,%d client=%d,%d-%d,%d\n",
                       window->handle, window->parent, request->swp_flags,
                       request->window.left, request->window.top,
                       request->window.right, request->window.bottom,
                       request->client.left, request->client.top,
                       request->client.right, request->client.bottom );
        window->visible_rect = data_size >= sizeof(*extra) ? extra[0] : request->window;
        window->surface_rect = data_size >= 2 * sizeof(*extra) ? extra[1] : window->visible_rect;
        window->paint_flags = request->paint_flags;
        if (request->swp_flags & HORIZON_SWP_SHOWWINDOW) window->style |= HORIZON_WS_VISIBLE;
        if (request->swp_flags & HORIZON_SWP_HIDEWINDOW) window->style &= ~HORIZON_WS_VISIBLE;
        reply.new_style = window->style;
        reply.new_ex_style = window->ex_style;
        geometry_changed = memcmp( &old_window, &window->window_rect, sizeof(old_window) ) ||
                           memcmp( &old_client, &window->client_rect, sizeof(old_client) );
        if (geometry_changed && (window->style & HORIZON_WS_VISIBLE) &&
            !(request->swp_flags & HORIZON_SWP_NOREDRAW))
        {
            struct rectangle win_screen, client_screen;

            horizon_server_window_screen_rects_locked( window, &win_screen, &client_screen );
            window->has_update_rect = 0;
            window->needs_erase = 0;
            window->needs_nonclient = 0;
            horizon_server_mark_window_update_locked( window, client_screen, 1 );
            horizon_trace( "[HZPAINT] setpos resize hwnd=%08x rect=%d,%d-%d,%d swp=%x\n",
                           window->handle, client_screen.left, client_screen.top,
                           client_screen.right, client_screen.bottom, request->swp_flags );
        }
        if (window->paint_flags & HORIZON_SET_WINPOS_PAINT_SURFACE)
        {
            struct rectangle win_screen, client_screen;

            horizon_server_window_screen_rects_locked( window, &win_screen, &client_screen );
            if (!horizon_server_rect_empty( &client_screen ))
            {
                horizon_server_mark_window_update_locked( window, client_screen, 1 );
                horizon_trace( "[HZPAINT] setpos dirty hwnd=%08x rect=%d,%d-%d,%d flags=%x style=%x\n",
                               window->handle, client_screen.left, client_screen.top,
                               client_screen.right, client_screen.bottom,
                               window->paint_flags, window->style );
            }
            reply.surface_win = window->handle;
        }
    }
    pthread_mutex_unlock( &horizon_server_objects_mutex );
    return horizon_server_write_reply( connection->reply_fd, &reply, sizeof(reply), NULL, 0 );
}

static void horizon_server_window_screen_rects_locked( const struct horizon_user_window *window,
                                                       struct rectangle *window_rect,
                                                       struct rectangle *client_rect )
{
    struct horizon_user_window *parent;

    *window_rect = window->window_rect;
    *client_rect = window->client_rect;
    while (window->parent && (parent = horizon_server_find_window_locked( window->parent )))
    {
        horizon_server_offset_rect( window_rect, parent->client_rect.left, parent->client_rect.top );
        horizon_server_offset_rect( client_rect, parent->client_rect.left, parent->client_rect.top );
        window = parent;
    }
}

static int horizon_server_point_in_rect( const struct rectangle *rect, int x, int y );

static void horizon_server_collect_windows_from_point_locked( struct horizon_user_window *window,
                                                              int x, int y, unsigned int *handles,
                                                              unsigned int max_handles,
                                                              unsigned int *count )
{
    struct rectangle window_rect, client_rect;
    struct horizon_user_window *child;

    horizon_server_window_screen_rects_locked( window, &window_rect, &client_rect );
    if (!horizon_server_point_in_rect( &window_rect, x, y )) return;

    if (!(window->style & (HORIZON_WS_MINIMIZE | HORIZON_WS_DISABLED)) &&
        horizon_server_point_in_rect( &client_rect, x, y ))
    {
        for (child = horizon_windows; child; child = child->next)
        {
            if (child->parent != window->handle || !(child->style & HORIZON_WS_VISIBLE)) continue;
            horizon_server_collect_windows_from_point_locked( child, x, y, handles,
                                                              max_handles, count );
        }
    }

    if (*count < max_handles) handles[*count] = window->handle;
    (*count)++;
}

static int horizon_server_handle_get_window_children_from_point(
    struct horizon_server_connection *connection, const unsigned char *message )
{
    const struct get_window_children_from_point_request *request = (const void *)message;
    struct get_window_children_from_point_reply reply;
    struct horizon_user_window *parent;
    unsigned int *handles = NULL;
    unsigned int max_handles, returned, count = 0;
    unsigned int data_size = 0;

    memset( &reply, 0, sizeof(reply) );
    max_handles = request->__header.reply_size / sizeof(*handles);
    if (max_handles && !(handles = malloc( max_handles * sizeof(*handles) )))
        reply.__header.error = HORIZON_STATUS_NO_MEMORY;

    pthread_mutex_lock( &horizon_server_objects_mutex );
    if (!reply.__header.error && !(parent = horizon_server_find_window_locked( request->parent )))
        reply.__header.error = HORIZON_STATUS_INVALID_HANDLE;
    else if (!reply.__header.error)
        horizon_server_collect_windows_from_point_locked( parent, request->x, request->y,
                                                          handles, max_handles, &count );
    pthread_mutex_unlock( &horizon_server_objects_mutex );

    reply.count = count;
    returned = reply.count < max_handles ? reply.count : max_handles;
    data_size = returned * sizeof(*handles);
    reply.__header.reply_size = data_size;
    horizon_trace( "[HZINPUT] children_from_point parent=%08x pt=%d,%d count=%d returned=%u err=%08x\n",
                   request->parent, request->x, request->y, reply.count, returned,
                   reply.__header.error );
    returned = horizon_server_write_reply( connection->reply_fd, &reply, sizeof(reply),
                                           handles, data_size );
    free( handles );
    return returned;
}

static unsigned int horizon_server_input_time(void)
{
    return (unsigned int)(armTicksToNs( armGetSystemTick() ) / 1000000ull);
}

static desktop_shm_t *horizon_server_desktop_shared_locked(
    struct obj_locator *locator )
{
    struct horizon_server_object *desktop;
    shared_object_t *shared;

    if (!(desktop = horizon_input_desktop)) return NULL;
    *locator = desktop->desktop_locator;
    if (!(shared = horizon_server_shared_object_locked( *locator ))) return NULL;
    return &shared->shm.desktop;
}

static int horizon_server_point_in_rect( const struct rectangle *rect, int x, int y )
{
    return x >= rect->left && x < rect->right && y >= rect->top && y < rect->bottom;
}

static unsigned int horizon_server_window_depth_locked( const struct horizon_user_window *window )
{
    unsigned int depth = 0;

    while (window && window->parent)
    {
        depth++;
        window = horizon_server_find_window_locked( window->parent );
    }
    return depth;
}

static int horizon_server_window_is_descendant_locked( const struct horizon_user_window *window,
                                                       unsigned int ancestor )
{
    while (window)
    {
        if (window->handle == ancestor) return 1;
        window = window->parent ? horizon_server_find_window_locked( window->parent ) : NULL;
    }
    return 0;
}

static struct horizon_user_window *horizon_server_shallow_window_from_point_locked( int x, int y )
{
    struct horizon_user_window *window;

    for (window = horizon_windows; window; window = window->next)
    {
        struct rectangle rect, client;

        if (!(window->style & HORIZON_WS_VISIBLE)) continue;
        if ((window->ex_style & (HORIZON_WS_EX_LAYERED | HORIZON_WS_EX_TRANSPARENT)) ==
            (HORIZON_WS_EX_LAYERED | HORIZON_WS_EX_TRANSPARENT)) continue;  /* transparent */
        /* Wine's hardware queue stores the shallow top-level window.  The
         * client-side window_from_point() then performs authoritative child
         * and non-client hit testing before dispatch. */
        if (horizon_server_window_depth_locked( window ) != 1) continue;
        horizon_server_window_screen_rects_locked( window, &rect, &client );
        if (horizon_server_point_in_rect( &rect, x, y )) return window;
    }
    return NULL;
}

/* The runtime log names the window under the mouse whenever that changes: a
 * program that gets no hover or clicks usually has another window there. */
static void horizon_server_log_mouse_target_locked( const struct horizon_user_window *target, int x, int y,
                                                    unsigned int capture )
{
    static unsigned int last = ~0u;
    struct rectangle rect = {0}, client;
    char name[48], line[256];
    unsigned int handle = target ? target->handle : 0, i, len = 0;

    if (handle == last) return;
    last = handle;
    if (!target)
    {
        snprintf( line, sizeof(line), "[INPUT] mouse at %d,%d over no window (capture=%08x)", x, y, capture );
        wine_nx_runtime_trace( line );
        return;
    }
    if (target->class && target->class->name)
        for (i = 0; i + 1 < target->class->name_len && len < sizeof(name) - 1; i += 2)
            name[len++] = target->class->name[i + 1] || target->class->name[i] < 0x20 ||
                          target->class->name[i] > 0x7e ? '?' : (char)target->class->name[i];
    name[len] = 0;
    horizon_server_window_screen_rects_locked( target, &rect, &client );
    snprintf( line, sizeof(line), "[INPUT] mouse at %d,%d over hwnd=%08x class=%s atom=%04x tid=%u style=%08x "
              "ex=%08x rect=%d,%d-%d,%d capture=%08x", x, y, handle, len ? name : "-", target->atom, target->tid,
              target->style, target->ex_style, rect.left, rect.top, rect.right, rect.bottom, capture );
    wine_nx_runtime_trace( line );
}

static unsigned int horizon_server_queue_mouse_locked( struct horizon_user_window *window,
                                                       unsigned int msg, unsigned long long wparam,
                                                       int x, int y, unsigned int time,
                                                       unsigned long long info )
{
    struct horizon_input_message *queued;

    if (!window) return HORIZON_STATUS_SUCCESS;
    if (!(queued = calloc( 1, sizeof(*queued) ))) return HORIZON_STATUS_NO_MEMORY;
    queued->id = horizon_next_input_message_id++;
    if (!queued->id) queued->id = horizon_next_input_message_id++;
    queued->tid = window->tid;
    queued->win = window->handle;
    queued->msg = msg;
    queued->wparam = wparam;
    queued->x = x;
    queued->y = y;
    queued->time = time;
    queued->info = info;
    *horizon_input_messages_tail = queued;
    horizon_input_messages_tail = &queued->next;
    return HORIZON_STATUS_SUCCESS;
}

static unsigned int horizon_server_queue_key_locked( struct horizon_user_window *window, unsigned int msg,
                                                     unsigned long long wparam, unsigned long long lparam,
                                                     int x, int y, unsigned int time, unsigned long long info,
                                                     unsigned int data_flags, const struct horizon_raw_keyboard *raw )
{
    struct horizon_input_message *queued;

    if (!window) return HORIZON_STATUS_SUCCESS;
    if (!(queued = calloc( 1, sizeof(*queued) ))) return HORIZON_STATUS_NO_MEMORY;
    queued->id = horizon_next_input_message_id++;
    if (!queued->id) queued->id = horizon_next_input_message_id++;
    queued->tid = window->tid;
    queued->win = window->handle;
    queued->msg = msg;
    queued->wparam = wparam;
    queued->lparam = lparam;
    queued->x = x;
    queued->y = y;
    queued->time = time;
    queued->info = info;
    queued->device = HORIZON_IMDT_KEYBOARD;
    queued->data_flags = data_flags;
    if (raw)
    {
        queued->raw_keyboard = 1;
        queued->raw = *raw;
    }
    *horizon_input_messages_tail = queued;
    horizon_input_messages_tail = &queued->next;
    return HORIZON_STATUS_SUCCESS;
}

/* WM_INPUT for a raw mouse registration, which is how DirectInput 8 reads the
 * mouse. The cursor position rides along, as server/queue.c sends it. */
static unsigned int horizon_server_queue_raw_mouse_locked( struct horizon_user_window *window, int x, int y,
                                                           unsigned int time, unsigned long long info,
                                                           const struct horizon_raw_mouse *raw )
{
    struct horizon_input_message *queued;

    if (!window) return HORIZON_STATUS_SUCCESS;
    if (!(queued = calloc( 1, sizeof(*queued) ))) return HORIZON_STATUS_NO_MEMORY;
    queued->id = horizon_next_input_message_id++;
    if (!queued->id) queued->id = horizon_next_input_message_id++;
    queued->tid = window->tid;
    queued->win = window->handle;
    queued->msg = HORIZON_WM_INPUT;
    queued->wparam = HORIZON_RIM_INPUT;
    queued->x = x;
    queued->y = y;
    queued->time = time;
    queued->info = info;
    queued->device = HORIZON_IMDT_MOUSE;
    queued->raw_mouse = 1;
    queued->raw_m = *raw;
    *horizon_input_messages_tail = queued;
    horizon_input_messages_tail = &queued->next;
    return HORIZON_STATUS_SUCCESS;
}

/* Whether a key message is still waiting for the program to take it. The
 * thread's key state then follows those messages, and is not brought up to
 * the desktop's: server/queue.c locks it while hardware messages are being
 * processed. */
static int horizon_server_key_messages_pending_locked( unsigned int tid )
{
    struct horizon_input_message *queued;

    for (queued = horizon_input_messages; queued; queued = queued->next)
        if (queued->tid == tid && queued->device == HORIZON_IMDT_KEYBOARD && !queued->raw_keyboard &&
            queued->msg >= HORIZON_KBD_WM_KEYDOWN && queued->msg <= HORIZON_KBD_WM_SYSKEYUP)
            return 1;
    return 0;
}

/* server/queue.c: sync_input_keystate. The thread's state takes the keys
 * that changed on the desktop since it last did, keeping what the thread set
 * for itself (SetKeyboardState) for the others. */
static void horizon_server_sync_keystate_locked( input_shm_t *input,
                                                 const desktop_shm_t *desktop )
{
    struct horizon_thread_input *owner = horizon_server_input_state_locked( input );
    unsigned int i;

    if (horizon_server_key_messages_pending_locked( owner->tid )) return;
    for (i = 0; i < 256; i++)
    {
        if (owner->desktop_keystate[i] == desktop->keystate[i]) continue;
        input->keystate[i] = owner->desktop_keystate[i] = desktop->keystate[i];
    }
    input->keystate_serial = desktop->keystate_serial;
}

static void horizon_server_remove_input_message_locked( struct horizon_input_message *message )
{
    struct horizon_input_message **ptr;

    for (ptr = &horizon_input_messages; *ptr; ptr = &(*ptr)->next)
    {
        if (*ptr != message) continue;
        *ptr = message->next;
        if (horizon_input_messages_tail == &message->next) horizon_input_messages_tail = ptr;
        free( message );
        return;
    }
}

static int horizon_server_msg_in_filter( const struct get_message_request *request, unsigned int msg )
{
    return msg >= request->get_first && msg <= request->get_last;
}

/* The client decides the final message after hit testing and double-click
 * detection, so match every form a queued message can take, as the Wine
 * server does.  Menu tracking peeks a click, sees a double-click, and then
 * removes it with only that message in the filter. */
static int horizon_server_mouse_message_matches( const struct get_message_request *request,
                                                 const struct horizon_input_message *queued )
{
    unsigned int msg = queued->msg;

    if (!request->get_first && !request->get_last) return 1;
    if (horizon_server_msg_in_filter( request, msg )) return 1;
    if (horizon_server_msg_in_filter( request, msg + HORIZON_WM_NCMOUSEFIRST - HORIZON_WM_MOUSEFIRST ))
        return 1;
    if (msg != HORIZON_WM_LBUTTONDOWN && msg != HORIZON_WM_RBUTTONDOWN) return 0;
    return horizon_server_msg_in_filter( request, msg + HORIZON_WM_LBUTTONDBLCLK - HORIZON_WM_LBUTTONDOWN ) ||
           horizon_server_msg_in_filter( request, msg + HORIZON_WM_NCLBUTTONDBLCLK - HORIZON_WM_LBUTTONDOWN );
}

/* Button transitions in the order the Wine server queues them. */
static const struct horizon_mouse_button_event
{
    unsigned int flag;
    unsigned int msg;
    unsigned int mk;
    unsigned int vk;
    int down;
} horizon_mouse_button_events[] =
{
    { HORIZON_MOUSEEVENTF_LEFTDOWN,  HORIZON_WM_LBUTTONDOWN, HORIZON_MK_LBUTTON, HORIZON_VK_LBUTTON, 1 },
    { HORIZON_MOUSEEVENTF_LEFTUP,    HORIZON_WM_LBUTTONUP,   HORIZON_MK_LBUTTON, HORIZON_VK_LBUTTON, 0 },
    { HORIZON_MOUSEEVENTF_RIGHTDOWN, HORIZON_WM_RBUTTONDOWN, HORIZON_MK_RBUTTON, HORIZON_VK_RBUTTON, 1 },
    { HORIZON_MOUSEEVENTF_RIGHTUP,   HORIZON_WM_RBUTTONUP,   HORIZON_MK_RBUTTON, HORIZON_VK_RBUTTON, 0 },
};

/* A controller key (wine_nx_send_keys, dlls/win32u/winnx_drv.c), as
 * server/queue.c queues it: WM_INPUT for a raw keyboard registration, which is
 * how DirectInput 8 reads keys, and the key message for the focus window unless
 * that registration asked for RIDEV_NOLEGACY. */
static int horizon_server_handle_send_keyboard( struct horizon_server_connection *connection,
                                                const struct send_hardware_message_request *request )
{
    const __typeof__(request->input.kbd) *kbd = &request->input.kbd;
    struct send_hardware_message_reply reply;
    const struct horizon_rawinput_device *raw_device = NULL;
    struct horizon_user_window *focus = NULL, *raw_target = NULL;
    struct obj_locator desktop_locator;
    input_shm_t *input;
    desktop_shm_t *desktop;
    struct horizon_key_event event;
    unsigned int status = HORIZON_STATUS_SUCCESS, time, focus_handle = 0, raw_handle = 0;
    int legacy = 0;

    memset( &reply, 0, sizeof(reply) );
    memset( &event, 0, sizeof(event) );
    pthread_mutex_lock( &horizon_server_objects_mutex );
    input = horizon_server_input_shared_locked( 0 );
    if (!(desktop = horizon_server_desktop_shared_locked( &desktop_locator )))
        status = HORIZON_STATUS_INVALID_HANDLE;
    else
    {
        time = kbd->time ? kbd->time : horizon_server_input_time();
        horizon_keyboard_event( desktop->keystate, &horizon_alt_pressed, kbd->vkey, kbd->scan, kbd->flags,
                                (unsigned int)kbd->info, &event );
        if (request->win) focus = horizon_server_find_window_locked( request->win );
        if (!focus && input && input->focus) focus = horizon_server_find_window_locked( input->focus );
        if (!focus && input && input->active) focus = horizon_server_find_window_locked( input->active );
        if (focus) input = horizon_server_input_shared_locked( focus->tid );

        if ((raw_device = horizon_rawinput_find( horizon_rawinput_devices, horizon_rawinput_device_count,
                                                 HORIZON_RAWINPUT_USAGE_KEYBOARD )))
        {
            raw_target = raw_device->target ? horizon_server_find_window_locked( raw_device->target ) : focus;
            status = horizon_server_queue_key_locked( raw_target, HORIZON_WM_INPUT, HORIZON_RIM_INPUT, 0,
                                                      desktop->cursor.x, desktop->cursor.y, time, kbd->info,
                                                      kbd->flags, &event.raw );
        }
        legacy = !raw_device || !(raw_device->flags & HORIZON_RIDEV_NOLEGACY);
        if (!status && legacy)
            status = horizon_server_queue_key_locked( focus, event.message, event.vkey, event.lparam,
                                                      desktop->cursor.x, desktop->cursor.y, time, kbd->info,
                                                      event.data_flags, NULL );
        /* The desktop's state is the asynchronous one and changes now; the
         * thread's changes as the program takes each key message
         * (accept_hardware_message), as server/queue.c keeps it: Shift sent
         * down, A down and up and Shift up together must still find Shift
         * down when TranslateMessage makes a character of the A. */
        horizon_keyboard_update_state( desktop->keystate, event.message, event.vkey, 0xc0 );
        desktop->keystate_serial++;
        if (input) horizon_server_sync_keystate_locked( input, desktop );

        if (raw_target)
        {
            struct horizon_msgq *queue = horizon_server_queue_locked( raw_target->tid );

            raw_handle = raw_target->handle;
            if (queue) horizon_msgq_touch( queue, HORIZON_MSGQ_QS_RAWINPUT );
        }
        if (focus)
        {
            struct horizon_msgq *queue = horizon_server_queue_locked( focus->tid );

            focus_handle = focus->handle;
            if (queue && legacy) horizon_msgq_touch( queue, HORIZON_MSGQ_QS_KEY );
        }
        horizon_server_refresh_queues_locked();
        reply.prev_x = reply.new_x = desktop->cursor.x;
        reply.prev_y = reply.new_y = desktop->cursor.y;
        if (input) horizon_server_flush_input_locked( input );
        horizon_server_flush_session_range_locked(
            desktop_locator.offset,
            offsetof( shared_object_t, shm ) + sizeof(desktop_shm_t) );
    }
    reply.__header.error = status;
    pthread_mutex_unlock( &horizon_server_objects_mutex );

    horizon_trace( "[HZINPUT] key vk=%02x scan=%02x flags=%x msg=%x focus=%08x raw=%08x legacy=%d err=%08x\n",
                   kbd->vkey, kbd->scan, kbd->flags, event.message, focus_handle, raw_handle, legacy, status );
    return horizon_server_write_reply( connection->reply_fd, &reply, sizeof(reply), NULL, 0 );
}

static int horizon_server_handle_send_hardware_message( struct horizon_server_connection *connection,
                                                        const unsigned char *message )
{
    const struct send_hardware_message_request *request = (const void *)message;
    const __typeof__(request->input.mouse) *mouse = &request->input.mouse;
    struct send_hardware_message_reply reply;
    input_shm_t *input;
    desktop_shm_t *desktop;
    struct horizon_user_window *target = NULL, *raw_target = NULL;
    const struct horizon_rawinput_device *raw_device = NULL;
    struct obj_locator desktop_locator;
    struct horizon_raw_mouse raw;
    unsigned int status = HORIZON_STATUS_SUCCESS, time, flags, target_handle = 0, i;
    int x, y, dx = 0, dy = 0, legacy = 1;

    if (request->input.type == HORIZON_INPUT_KEYBOARD)
        return horizon_server_handle_send_keyboard( connection, request );

    memset( &reply, 0, sizeof(reply) );
    pthread_mutex_lock( &horizon_server_objects_mutex );
    input = horizon_server_input_shared_locked( 0 );
    if (request->input.type != HORIZON_INPUT_MOUSE)
        status = HORIZON_STATUS_NOT_IMPLEMENTED;
    else if (!(desktop = horizon_server_desktop_shared_locked( &desktop_locator )))
        status = HORIZON_STATUS_INVALID_HANDLE;
    else
    {
        reply.prev_x = desktop->cursor.x;
        reply.prev_y = desktop->cursor.y;
        flags = mouse->flags;
        raw_device = horizon_rawinput_find( horizon_rawinput_devices, horizon_rawinput_device_count,
                                            HORIZON_RAWINPUT_USAGE_MOUSE );
        /* A program that asked for the mouse alone gets no mouse messages and
         * leaves the cursor where it is, as RIDEV_NOLEGACY says. */
        legacy = !raw_device || !(raw_device->flags & HORIZON_RIDEV_NOLEGACY);
        if (flags & HORIZON_MOUSEEVENTF_MOVE)
        {
            x = (flags & HORIZON_MOUSEEVENTF_ABSOLUTE) ? mouse->x : desktop->cursor.x + mouse->x;
            y = (flags & HORIZON_MOUSEEVENTF_ABSOLUTE) ? mouse->y : desktop->cursor.y + mouse->y;
            /* What the mouse did, before the screen's edges are applied: a view
             * being turned must not stop because the cursor reached a corner.
             * A touch points at a place rather than moving by an amount, and
             * the amount is from the last place it pointed at, as a finger
             * drawn across a trackpad -- not from the cursor, which a program
             * holding the mouse leaves in a corner. */
            if (!(flags & HORIZON_MOUSEEVENTF_ABSOLUTE))
            {
                dx = mouse->x;
                dy = mouse->y;
            }
            else
            {
                dx = horizon_pointed_at_x == HORIZON_NOWHERE ? 0 : mouse->x - horizon_pointed_at_x;
                dy = horizon_pointed_at_y == HORIZON_NOWHERE ? 0 : mouse->y - horizon_pointed_at_y;
            }
        }
        /* A touch that has just begun is where the next one is measured from. */
        if (flags & HORIZON_MOUSEEVENTF_ABSOLUTE)
        {
            if (flags & HORIZON_MOUSEEVENTF_LEFTDOWN) dx = dy = 0;
            horizon_pointed_at_x = mouse->x;
            horizon_pointed_at_y = mouse->y;
        }
        if (flags & HORIZON_MOUSEEVENTF_MOVE)
        {
            if (x < desktop->cursor.clip.left) x = desktop->cursor.clip.left;
            if (y < desktop->cursor.clip.top) y = desktop->cursor.clip.top;
            if (x >= desktop->cursor.clip.right) x = desktop->cursor.clip.right - 1;
            if (y >= desktop->cursor.clip.bottom) y = desktop->cursor.clip.bottom - 1;
            if (legacy)
            {
                desktop->cursor.x = x;
                desktop->cursor.y = y;
            }
            else
            {
                x = desktop->cursor.x;
                y = desktop->cursor.y;
            }
        }
        else
        {
            x = desktop->cursor.x;
            y = desktop->cursor.y;
        }
        time = mouse->time ? mouse->time : horizon_server_input_time();
        desktop->cursor.last_change = time;

        if (input && input->capture) target = horizon_server_find_window_locked( input->capture );
        if (!target && request->win) target = horizon_server_find_window_locked( request->win );
        if (!target) target = horizon_server_shallow_window_from_point_locked( x, y );
        if (target) target_handle = target->handle;
        horizon_server_log_mouse_target_locked( target, x, y, input ? input->capture : 0 );
        if (target) input = horizon_server_input_shared_locked( target->tid );

        if (raw_device)
        {
            raw_target = raw_device->target ? horizon_server_find_window_locked( raw_device->target ) : target;
            horizon_raw_mouse_event( flags, dx, dy, mouse->info, &raw );
            if ((status = horizon_server_queue_raw_mouse_locked( raw_target, x, y, time, mouse->info, &raw )))
                goto done;
        }
        if (legacy && (flags & HORIZON_MOUSEEVENTF_MOVE) &&
            (status = horizon_server_queue_mouse_locked( target, HORIZON_WM_MOUSEMOVE,
                                                         horizon_mouse_buttons, x, y, time,
                                                         mouse->info )))
            goto done;
        for (i = 0; i < sizeof(horizon_mouse_button_events) / sizeof(horizon_mouse_button_events[0]); i++)
        {
            const struct horizon_mouse_button_event *event = &horizon_mouse_button_events[i];

            if (!(flags & event->flag)) continue;
            if (event->down) horizon_mouse_buttons |= event->mk;
            else horizon_mouse_buttons &= ~event->mk;
            if (input) input->keystate[event->vk] = event->down ? 0x80 : 0;
            desktop->keystate[event->vk] = event->down ? 0x80 : 0;
            if (!legacy) continue;
            if ((status = horizon_server_queue_mouse_locked( target, event->msg,
                                                             horizon_mouse_buttons, x, y, time,
                                                             mouse->info )))
                goto done;
        }
        if (input) input->keystate_serial++;
        desktop->keystate_serial++;
done:
        if (raw_target)
        {
            struct horizon_msgq *queue = horizon_server_queue_locked( raw_target->tid );

            if (queue) horizon_msgq_touch( queue, HORIZON_MSGQ_QS_RAWINPUT );
        }
        if (target && legacy)
        {
            struct horizon_msgq *queue = horizon_server_queue_locked( target->tid );

            if (queue)
            {
                horizon_msgq_touch( queue, (flags & HORIZON_MOUSEEVENTF_MOVE) ? HORIZON_MSGQ_QS_MOUSEMOVE : 0 );
                horizon_msgq_touch( queue, (flags & ~(HORIZON_MOUSEEVENTF_MOVE | HORIZON_MOUSEEVENTF_ABSOLUTE))
                                           ? HORIZON_MSGQ_QS_MOUSEBUTTON : 0 );
            }
        }
        if (target || raw_target) horizon_server_refresh_queues_locked();
        reply.new_x = desktop->cursor.x;
        reply.new_y = desktop->cursor.y;
        if (input) horizon_server_flush_input_locked( input );
        horizon_server_flush_session_range_locked(
            desktop_locator.offset,
            offsetof( shared_object_t, shm ) + sizeof(desktop_shm_t) );
    }
    reply.__header.error = status;
    pthread_mutex_unlock( &horizon_server_objects_mutex );

    horizon_trace( "[HZINPUT] mouse flags=%x x=%d y=%d target=%08x buttons=%x err=%08x\n",
                   mouse->flags, reply.new_x, reply.new_y, target_handle,
                   horizon_mouse_buttons, status );
    return horizon_server_write_reply( connection->reply_fd, &reply, sizeof(reply), NULL, 0 );
}

/* RegisterRawInputDevices sends the process's whole list each time. */
static int horizon_server_handle_update_rawinput_devices( struct horizon_server_connection *connection,
                                                          const unsigned char *data, unsigned int data_size )
{
    unsigned int count = data_size / sizeof(struct horizon_rawinput_device), status = HORIZON_STATUS_SUCCESS, i;
    struct horizon_rawinput_device *devices = NULL;

    if (count && !(devices = malloc( count * sizeof(*devices) ))) status = HORIZON_STATUS_NO_MEMORY;
    else
    {
        if (count) memcpy( devices, data, count * sizeof(*devices) );
        pthread_mutex_lock( &horizon_server_objects_mutex );
        free( horizon_rawinput_devices );
        horizon_rawinput_devices = devices;
        horizon_rawinput_device_count = count;
        pthread_mutex_unlock( &horizon_server_objects_mutex );
    }
    horizon_trace( "[HZINPUT] update_rawinput_devices count=%u err=%08x\n", count, status );
    for (i = 0; devices && i < count; i++)
        horizon_trace( "[HZINPUT]   usage=%08x flags=%x target=%08x\n",
                       ((const struct horizon_rawinput_device *)data)[i].usage,
                       ((const struct horizon_rawinput_device *)data)[i].flags,
                       ((const struct horizon_rawinput_device *)data)[i].target );
    return horizon_server_write_status( connection->reply_fd, status );
}

static int horizon_server_handle_accept_hardware_message( struct horizon_server_connection *connection,
                                                          const unsigned char *message )
{
    const struct accept_hardware_message_request *request = (const void *)message;
    struct horizon_input_message **ptr;

    pthread_mutex_lock( &horizon_server_objects_mutex );
    for (ptr = &horizon_input_messages; *ptr; ptr = &(*ptr)->next)
    {
        struct horizon_input_message *queued = *ptr;

        if (queued->id != request->hw_id) continue;
        /* The thread's key state follows the key messages it has taken
         * (server/queue.c: release_hardware_message). */
        if (queued->device == HORIZON_IMDT_KEYBOARD && !queued->raw_keyboard &&
            queued->msg >= HORIZON_KBD_WM_KEYDOWN && queued->msg <= HORIZON_KBD_WM_SYSKEYUP)
        {
            input_shm_t *input = horizon_server_input_shared_locked( queued->tid );
            struct obj_locator desktop_locator;
            desktop_shm_t *desktop = horizon_server_desktop_shared_locked( &desktop_locator );

            *ptr = queued->next;
            if (horizon_input_messages_tail == &queued->next) horizon_input_messages_tail = ptr;
            if (input)
            {
                horizon_keyboard_update_state( input->keystate, queued->msg, (unsigned int)queued->wparam, 0x80 );
                input->keystate_serial++;
                if (desktop) horizon_server_sync_keystate_locked( input, desktop );
                horizon_server_flush_input_locked( input );
            }
            free( queued );
            break;
        }
        *ptr = queued->next;
        if (horizon_input_messages_tail == &queued->next) horizon_input_messages_tail = ptr;
        free( queued );
        break;
    }
    horizon_server_refresh_queues_locked();
    pthread_mutex_unlock( &horizon_server_objects_mutex );
    return horizon_server_write_status( connection->reply_fd, HORIZON_STATUS_SUCCESS );
}

/* server/queue.c: get_key_state. GetAsyncKeyState reads the desktop's state
 * and clears its pressed-since bit; GetKeyState the thread's, brought up to
 * the desktop's unless key messages are still to be taken. */
static int horizon_server_handle_get_key_state( struct horizon_server_connection *connection,
                                                const unsigned char *message )
{
    const struct get_key_state_request *request = (const void *)message;
    struct get_key_state_reply reply;
    struct obj_locator desktop_locator;
    desktop_shm_t *desktop;
    input_shm_t *input;

    memset( &reply, 0, sizeof(reply) );
    pthread_mutex_lock( &horizon_server_objects_mutex );
    if (!(input = horizon_server_input_shared_locked( connection->tid )) ||
        !(desktop = horizon_server_desktop_shared_locked( &desktop_locator )))
        reply.__header.error = HORIZON_STATUS_INVALID_HANDLE;
    else if (request->async)
    {
        reply.state = desktop->keystate[request->key & 0xff];
        desktop->keystate[request->key & 0xff] &= ~0x40;
        desktop->keystate_serial++;
        horizon_server_flush_session_range_locked(
            desktop_locator.offset,
            offsetof( shared_object_t, shm ) + sizeof(desktop_shm_t) );
    }
    else
    {
        horizon_server_sync_keystate_locked( input, desktop );
        reply.state = input->keystate[request->key & 0xff];
        horizon_server_flush_input_locked( input );
    }
    pthread_mutex_unlock( &horizon_server_objects_mutex );
    return horizon_server_write_reply( connection->reply_fd, &reply, sizeof(reply), NULL, 0 );
}

static int horizon_server_handle_get_thread_input( struct horizon_server_connection *connection,
                                                  const unsigned char *message )
{
    const struct get_thread_input_request *request = (const void *)message;
    struct get_thread_input_reply reply;
    struct horizon_thread_input *input;

    memset( &reply, 0, sizeof(reply) );
    pthread_mutex_lock( &horizon_server_objects_mutex );
    input = horizon_server_thread_input_locked( request->tid, request->tid == connection->tid );
    if (input) reply.locator = input->locator;
    pthread_mutex_unlock( &horizon_server_objects_mutex );
    return horizon_server_write_reply( connection->reply_fd, &reply, sizeof(reply), NULL, 0 );
}

static int horizon_server_handle_set_foreground_window( struct horizon_server_connection *connection,
                                                        const unsigned char *message )
{
    const struct set_foreground_window_request *request = (const void *)message;
    struct set_foreground_window_reply reply;
    struct horizon_thread_input *input, *previous;
    struct horizon_user_window *window;

    memset( &reply, 0, sizeof(reply) );
    pthread_mutex_lock( &horizon_server_objects_mutex );
    if (!(window = horizon_server_find_window_locked( request->handle )) || !window->tid)
        reply.__header.error = HORIZON_STATUS_INVALID_HANDLE;
    else if (!(input = horizon_server_thread_input_locked( window->tid, 1 )))
        reply.__header.error = HORIZON_STATUS_NO_MEMORY;
    else
    {
        previous = horizon_foreground_input;
        reply.previous = previous ? previous->shared->active : 0;
        reply.send_msg_old = reply.previous && previous->tid != connection->tid;
        reply.send_msg_new = input->tid != connection->tid;
        if (previous && previous != input)
        {
            previous->shared->foreground = 0;
            horizon_server_flush_input_locked( previous->shared );
        }
        horizon_foreground_input = input;
        input->shared->foreground = 1;
        horizon_server_flush_input_locked( input->shared );
    }
    pthread_mutex_unlock( &horizon_server_objects_mutex );
    return horizon_server_write_reply( connection->reply_fd, &reply, sizeof(reply), NULL, 0 );
}

static int horizon_server_handle_set_input_window( struct horizon_server_connection *connection,
                                                   const unsigned char *message, int which )
{
    const struct set_focus_window_request *request = (const void *)message;
    struct set_focus_window_reply reply;
    input_shm_t *input;
    struct horizon_user_window *window;
    volatile unsigned int *slot;

    memset( &reply, 0, sizeof(reply) );
    pthread_mutex_lock( &horizon_server_objects_mutex );
    if (request->handle && !(window = horizon_server_find_window_locked( request->handle )))
        reply.__header.error = HORIZON_STATUS_INVALID_HANDLE;
    else if (request->handle && window->tid != connection->tid)
        reply.__header.error = HORIZON_STATUS_ACCESS_DENIED;
    else if (!(input = horizon_server_input_shared_locked( connection->tid )))
        reply.__header.error = HORIZON_STATUS_NO_MEMORY;
    else
    {
        slot = which == REQ_set_focus_window ? &input->focus : &input->active;
        reply.previous = *slot;
        *slot = request->handle;
        horizon_server_flush_input_locked( input );
    }
    pthread_mutex_unlock( &horizon_server_objects_mutex );
    return horizon_server_write_reply( connection->reply_fd, &reply, sizeof(reply), NULL, 0 );
}

static int horizon_server_handle_set_capture_window( struct horizon_server_connection *connection,
                                                     const unsigned char *message )
{
    const struct set_capture_window_request *request = (const void *)message;
    struct set_capture_window_reply reply;
    input_shm_t *input;
    struct horizon_user_window *window;

    memset( &reply, 0, sizeof(reply) );
    pthread_mutex_lock( &horizon_server_objects_mutex );
    if (request->handle && !(window = horizon_server_find_window_locked( request->handle )))
        reply.__header.error = HORIZON_STATUS_INVALID_HANDLE;
    else if (request->handle && window->tid != connection->tid)
        reply.__header.error = HORIZON_STATUS_ACCESS_DENIED;
    else if (!(input = horizon_server_input_shared_locked( connection->tid )))
        reply.__header.error = HORIZON_STATUS_NO_MEMORY;
    else
    {
        reply.previous = input->capture;
        input->capture = request->handle;
        input->menu_owner = (request->flags & HORIZON_CAPTURE_MENU) ? request->handle : 0;
        input->move_size = (request->flags & HORIZON_CAPTURE_MOVESIZE) ? request->handle : 0;
        reply.full_handle = input->capture;
        horizon_server_flush_input_locked( input );
    }
    pthread_mutex_unlock( &horizon_server_objects_mutex );
    return horizon_server_write_reply( connection->reply_fd, &reply, sizeof(reply), NULL, 0 );
}

static int horizon_server_handle_set_caret_window( struct horizon_server_connection *connection,
                                                   const unsigned char *message )
{
    const struct set_caret_window_request *request = (const void *)message;
    struct set_caret_window_reply reply;
    input_shm_t *input;
    struct horizon_thread_input *owner;
    struct horizon_user_window *window;

    memset( &reply, 0, sizeof(reply) );
    pthread_mutex_lock( &horizon_server_objects_mutex );
    if (request->handle && !(window = horizon_server_find_window_locked( request->handle )))
        reply.__header.error = HORIZON_STATUS_INVALID_HANDLE;
    else if (request->handle && window->tid != connection->tid)
        reply.__header.error = HORIZON_STATUS_ACCESS_DENIED;
    else if (!(owner = horizon_server_thread_input_locked( connection->tid, 1 )))
        reply.__header.error = HORIZON_STATUS_NO_MEMORY;
    else
    {
        input = owner->shared;
        reply.previous = input->caret;
        reply.old_rect = input->caret_rect;
        reply.old_hide = owner->caret_hide;
        reply.old_state = owner->caret_state;
        horizon_server_set_caret_window_locked( input, request->handle, request->width, request->height );
        horizon_server_flush_input_locked( input );
    }
    pthread_mutex_unlock( &horizon_server_objects_mutex );

    horizon_trace( "[HZCARET] window hwnd=%08x size=%dx%d previous=%08x err=%08x\n",
                   request->handle, request->width, request->height, reply.previous, reply.__header.error );
    return horizon_server_write_reply( connection->reply_fd, &reply, sizeof(reply), NULL, 0 );
}

static int horizon_server_handle_set_caret_info( struct horizon_server_connection *connection,
                                                 const unsigned char *message )
{
    const struct set_caret_info_request *request = (const void *)message;
    struct set_caret_info_reply reply;
    input_shm_t *input;
    struct horizon_thread_input *owner;

    memset( &reply, 0, sizeof(reply) );
    pthread_mutex_lock( &horizon_server_objects_mutex );
    if (!(owner = horizon_server_thread_input_locked( connection->tid, 1 )))
        reply.__header.error = HORIZON_STATUS_NO_MEMORY;
    else
    {
        input = owner->shared;
        reply.full_handle = input->caret;
        reply.old_rect = input->caret_rect;
        reply.old_hide = owner->caret_hide;
        reply.old_state = owner->caret_state;
        reply.__header.error = horizon_server_set_caret_info_locked( input, request->flags, request->handle,
                                                                   request->x, request->y, request->hide,
                                                                   request->state );
        if (!reply.__header.error && (request->flags & HORIZON_SET_CARET_POS)) horizon_server_flush_input_locked( input );
    }
    pthread_mutex_unlock( &horizon_server_objects_mutex );

    horizon_trace( "[HZCARET] info flags=%x hwnd=%08x pos=%d,%d hide=%d state=%d -> caret=%08x "
                   "hide=%d state=%d err=%08x\n", request->flags, request->handle, request->x, request->y,
                   request->hide, request->state, reply.full_handle, reply.old_hide, reply.old_state,
                   reply.__header.error );
    return horizon_server_write_reply( connection->reply_fd, &reply, sizeof(reply), NULL, 0 );
}

static int horizon_server_handle_set_cursor( struct horizon_server_connection *connection,
                                             const unsigned char *message )
{
    const struct set_cursor_request *request = (const void *)message;
    struct set_cursor_reply reply;
    input_shm_t *input;
    desktop_shm_t *desktop;
    struct obj_locator desktop_locator;

    memset( &reply, 0, sizeof(reply) );
    pthread_mutex_lock( &horizon_server_objects_mutex );
    if (!(input = horizon_server_input_shared_locked( connection->tid )) ||
        !(desktop = horizon_server_desktop_shared_locked( &desktop_locator )))
        reply.__header.error = HORIZON_STATUS_INVALID_HANDLE;
    else
    {
        reply.prev_handle = input->cursor;
        reply.prev_count = input->cursor_count;
        reply.prev_x = desktop->cursor.x;
        reply.prev_y = desktop->cursor.y;
        if (request->flags & HORIZON_SET_CURSOR_HANDLE) input->cursor = request->handle;
        if (request->flags & HORIZON_SET_CURSOR_COUNT) input->cursor_count += request->show_count;
        if (request->flags & HORIZON_SET_CURSOR_POS)
        {
            desktop->cursor.x = request->x;
            desktop->cursor.y = request->y;
            desktop->cursor.last_change = horizon_server_input_time();
        }
        if (request->flags & HORIZON_SET_CURSOR_CLIP) desktop->cursor.clip = request->clip;
        if (request->flags & HORIZON_SET_CURSOR_NOCLIP)
        {
            desktop->cursor.clip.left = desktop->cursor.clip.top = 0;
            desktop->cursor.clip.right = 1280;
            desktop->cursor.clip.bottom = 720;
        }
        reply.new_x = desktop->cursor.x;
        reply.new_y = desktop->cursor.y;
        reply.new_clip = desktop->cursor.clip;
        reply.last_change = desktop->cursor.last_change;
        horizon_server_flush_input_locked( input );
        horizon_server_flush_session_range_locked(
            desktop_locator.offset,
            offsetof( shared_object_t, shm ) + sizeof(desktop_shm_t) );
    }
    pthread_mutex_unlock( &horizon_server_objects_mutex );
    return horizon_server_write_reply( connection->reply_fd, &reply, sizeof(reply), NULL, 0 );
}

static int horizon_server_handle_get_window_rectangles( struct horizon_server_connection *connection,
                                                        const unsigned char *message )
{
    const struct get_window_rectangles_request *request = (const void *)message;
    struct get_window_rectangles_reply reply;
    struct horizon_user_window *window;

    memset( &reply, 0, sizeof(reply) );
    pthread_mutex_lock( &horizon_server_objects_mutex );
    if (!(window = horizon_server_find_window_locked( request->handle )))
        reply.__header.error = HORIZON_STATUS_INVALID_HANDLE;
    else
    {
        reply.window = window->window_rect;
        reply.client = window->client_rect;
        reply.visible = window->visible_rect;
        switch (request->relative)
        {
        case HORIZON_COORDS_CLIENT:
            horizon_server_offset_rect( &reply.window, -window->client_rect.left, -window->client_rect.top );
            horizon_server_offset_rect( &reply.client, -window->client_rect.left, -window->client_rect.top );
            horizon_server_offset_rect( &reply.visible, -window->client_rect.left, -window->client_rect.top );
            break;
        case HORIZON_COORDS_WINDOW:
            horizon_server_offset_rect( &reply.window, -window->window_rect.left, -window->window_rect.top );
            horizon_server_offset_rect( &reply.client, -window->window_rect.left, -window->window_rect.top );
            horizon_server_offset_rect( &reply.visible, -window->window_rect.left, -window->window_rect.top );
            break;
        case HORIZON_COORDS_PARENT:
            break;
        case HORIZON_COORDS_SCREEN:
            horizon_server_window_screen_rects_locked( window, &reply.window, &reply.client );
            horizon_server_offset_rect( &reply.visible, reply.window.left - window->window_rect.left,
                                       reply.window.top - window->window_rect.top );
            break;
        default:
            reply.__header.error = HORIZON_STATUS_INVALID_PARAMETER;
            break;
        }
    }
    pthread_mutex_unlock( &horizon_server_objects_mutex );
    return horizon_server_write_reply( connection->reply_fd, &reply, sizeof(reply), NULL, 0 );
}

static int horizon_server_handle_get_window_text( struct horizon_server_connection *connection,
                                                  const unsigned char *message )
{
    const struct get_window_text_request *request = (const void *)message;
    struct get_window_text_reply reply;
    struct horizon_user_window *window;
    unsigned char *text = NULL;
    unsigned int size = 0;

    memset( &reply, 0, sizeof(reply) );
    pthread_mutex_lock( &horizon_server_objects_mutex );
    if (!(window = horizon_server_find_window_locked( request->handle )))
        reply.__header.error = HORIZON_ERROR_INVALID_WINDOW_HANDLE;
    else
    {
        reply.length = window->text_len / sizeof(*window->text);
        size = window->text_len;
        if (size > request->__header.reply_size) size = request->__header.reply_size & ~1u;
        if (size && !(text = malloc( size ))) reply.__header.error = HORIZON_STATUS_NO_MEMORY;
        else if (size) memcpy( text, window->text, size );
    }
    pthread_mutex_unlock( &horizon_server_objects_mutex );
    if (reply.__header.error) size = 0;
    reply.__header.reply_size = size;
    size = horizon_server_write_reply( connection->reply_fd, &reply, sizeof(reply), text, size );
    free( text );
    return size;
}

static int horizon_server_handle_set_window_text( struct horizon_server_connection *connection,
                                                  const unsigned char *message,
                                                  const unsigned char *data, unsigned int data_size )
{
    const struct set_window_text_request *request = (const void *)message;
    struct horizon_user_window *window;
    unsigned short *text = NULL;
    unsigned int status = HORIZON_STATUS_SUCCESS;

    if (data_size & 1) status = HORIZON_STATUS_INVALID_PARAMETER;
    else if (data_size && !(text = malloc( data_size ))) status = HORIZON_STATUS_NO_MEMORY;
    else if (data_size) memcpy( text, data, data_size );

    pthread_mutex_lock( &horizon_server_objects_mutex );
    if (!status && !(window = horizon_server_find_window_locked( request->handle )))
        status = HORIZON_ERROR_INVALID_WINDOW_HANDLE;
    else if (!status)
    {
        free( window->text );
        window->text = text;
        window->text_len = data_size;
        text = NULL;
    }
    pthread_mutex_unlock( &horizon_server_objects_mutex );
    free( text );
    return horizon_server_write_status( connection->reply_fd, status );
}

static int horizon_server_scale_dpi_coordinate( int value, unsigned int from, unsigned int to )
{
    long long scaled;

    if (!from) from = 96;
    if (!to) to = from;
    if (from == to) return value;
    scaled = (long long)value * to;
    scaled += scaled < 0 ? -(long long)from / 2 : (long long)from / 2;
    return scaled / from;
}

static void horizon_server_window_client_origin_locked( const struct horizon_user_window *window,
                                                        int *x, int *y )
{
    while (window && window->parent)
    {
        *x += window->client_rect.left;
        *y += window->client_rect.top;
        window = horizon_server_find_window_locked( window->parent );
    }
}

static int horizon_server_handle_get_windows_offset( struct horizon_server_connection *connection,
                                                     const unsigned char *message )
{
    const struct get_windows_offset_request *request = (const void *)message;
    struct get_windows_offset_reply reply;
    struct horizon_user_window *window;
    unsigned int dpi;
    int mirror_from = 0, x, y;

    memset( &reply, 0, sizeof(reply) );
    pthread_mutex_lock( &horizon_server_objects_mutex );
    if (request->from)
    {
        if (!(window = horizon_server_find_window_locked( request->from )))
            reply.__header.error = HORIZON_ERROR_INVALID_WINDOW_HANDLE;
        else
        {
            x = y = 0;
            if (window->ex_style & HORIZON_WS_EX_LAYOUTRTL)
            {
                mirror_from = 1;
                reply.mirror = 1;
                x = window->client_rect.right - window->client_rect.left;
            }
            horizon_server_window_client_origin_locked( window, &x, &y );
            dpi = request->dpi.den ? request->dpi.num / request->dpi.den : window->monitor_dpi;
            reply.x += horizon_server_scale_dpi_coordinate( x, window->monitor_dpi, dpi );
            reply.y += horizon_server_scale_dpi_coordinate( y, window->monitor_dpi, dpi );
        }
    }
    if (!reply.__header.error && request->to)
    {
        if (!(window = horizon_server_find_window_locked( request->to )))
            reply.__header.error = HORIZON_ERROR_INVALID_WINDOW_HANDLE;
        else
        {
            x = y = 0;
            if (window->ex_style & HORIZON_WS_EX_LAYOUTRTL)
            {
                reply.mirror ^= 1;
                x = window->client_rect.right - window->client_rect.left;
            }
            horizon_server_window_client_origin_locked( window, &x, &y );
            dpi = request->dpi.den ? request->dpi.num / request->dpi.den : window->monitor_dpi;
            reply.x -= horizon_server_scale_dpi_coordinate( x, window->monitor_dpi, dpi );
            reply.y -= horizon_server_scale_dpi_coordinate( y, window->monitor_dpi, dpi );
        }
    }
    if (mirror_from) reply.x = -reply.x;
    pthread_mutex_unlock( &horizon_server_objects_mutex );
    return horizon_server_write_reply( connection->reply_fd, &reply, sizeof(reply), NULL, 0 );
}

static int horizon_server_handle_get_window_region( struct horizon_server_connection *connection,
                                                    const unsigned char *message )
{
    const struct get_window_region_request *request = (const void *)message;
    struct get_window_region_reply reply;
    struct horizon_user_window *window;
    struct rectangle *region = NULL;
    unsigned int size = 0;

    memset( &reply, 0, sizeof(reply) );
    pthread_mutex_lock( &horizon_server_objects_mutex );
    if (!(window = horizon_server_find_window_locked( request->window )))
        reply.__header.error = HORIZON_ERROR_INVALID_WINDOW_HANDLE;
    else
    {
        reply.visible_rect = window->visible_rect;
        if (request->surface)
        {
            if ((window->style & HORIZON_WS_VISIBLE) &&
                !horizon_server_rect_empty( &window->visible_rect ))
            {
                size = sizeof(*region);
                if ((region = malloc( size ))) *region = window->visible_rect;
                else reply.__header.error = HORIZON_STATUS_NO_MEMORY;
            }
        }
        else if (window->win_region_count)
        {
            size = window->win_region_count * sizeof(*region);
            if ((region = malloc( size ))) memcpy( region, window->win_region, size );
            else reply.__header.error = HORIZON_STATUS_NO_MEMORY;
        }
        reply.total_size = size;
        if (!reply.__header.error && size > request->__header.reply_size)
        {
            reply.__header.error = HORIZON_STATUS_BUFFER_OVERFLOW;
            free( region );
            region = NULL;
            size = 0;
        }
    }
    pthread_mutex_unlock( &horizon_server_objects_mutex );
    if (reply.__header.error != HORIZON_STATUS_BUFFER_OVERFLOW && reply.__header.error) size = 0;
    reply.__header.reply_size = size;
    size = horizon_server_write_reply( connection->reply_fd, &reply, sizeof(reply), region, size );
    free( region );
    return size;
}

static int horizon_server_handle_set_window_region( struct horizon_server_connection *connection,
                                                    const unsigned char *message,
                                                    const unsigned char *data, unsigned int data_size )
{
    const struct set_window_region_request *request = (const void *)message;
    struct rectangle *region = NULL;
    struct horizon_user_window *window;
    unsigned int status = HORIZON_STATUS_SUCCESS;

    if (data_size % sizeof(*region)) status = HORIZON_STATUS_INVALID_PARAMETER;
    else if (data_size && !(region = malloc( data_size ))) status = HORIZON_STATUS_NO_MEMORY;
    else if (data_size) memcpy( region, data, data_size );

    pthread_mutex_lock( &horizon_server_objects_mutex );
    if (!status && !(window = horizon_server_find_window_locked( request->window )))
        status = HORIZON_ERROR_INVALID_WINDOW_HANDLE;
    else if (!status)
    {
        struct rectangle window_rect, client_rect;

        free( window->win_region );
        window->win_region = region;
        window->win_region_count = data_size / sizeof(*region);
        region = NULL;
        if (request->redraw && !horizon_server_rect_empty( &window->visible_rect ))
        {
            horizon_server_window_screen_rects_locked( window, &window_rect, &client_rect );
            horizon_server_mark_window_update_locked( window, window_rect, 1 );
        }
    }
    pthread_mutex_unlock( &horizon_server_objects_mutex );
    free( region );
    return horizon_server_write_status( connection->reply_fd, status );
}

static int horizon_server_handle_get_window_layered_info( struct horizon_server_connection *connection,
                                                          const unsigned char *message )
{
    const struct get_window_layered_info_request *request = (const void *)message;
    struct get_window_layered_info_reply reply;
    struct horizon_user_window *window;

    memset( &reply, 0, sizeof(reply) );
    pthread_mutex_lock( &horizon_server_objects_mutex );
    if (!(window = horizon_server_find_window_locked( request->handle )) || !window->is_layered)
        reply.__header.error = HORIZON_ERROR_INVALID_WINDOW_HANDLE;
    else
    {
        reply.color_key = window->color_key;
        reply.alpha = window->alpha;
        reply.flags = window->layered_flags;
    }
    pthread_mutex_unlock( &horizon_server_objects_mutex );
    return horizon_server_write_reply( connection->reply_fd, &reply, sizeof(reply), NULL, 0 );
}

static int horizon_server_handle_set_window_layered_info( struct horizon_server_connection *connection,
                                                          const unsigned char *message )
{
    const struct set_window_layered_info_request *request = (const void *)message;
    struct horizon_user_window *window;
    unsigned int status = HORIZON_STATUS_SUCCESS;

    pthread_mutex_lock( &horizon_server_objects_mutex );
    if (!(window = horizon_server_find_window_locked( request->handle )) ||
        !(window->ex_style & HORIZON_WS_EX_LAYERED))
        status = HORIZON_ERROR_INVALID_WINDOW_HANDLE;
    else
    {
        int was_layered = window->is_layered;

        if (request->flags & HORIZON_LWA_ALPHA) window->alpha = request->alpha;
        else if (!window->is_layered) window->alpha = 0;
        window->color_key = request->color_key;
        window->layered_flags = request->flags;
        window->is_layered = 1;
        if (!was_layered && !horizon_server_rect_empty( &window->visible_rect ))
        {
            struct rectangle window_rect, client_rect;

            horizon_server_window_screen_rects_locked( window, &window_rect, &client_rect );
            horizon_server_mark_window_update_locked( window, window_rect, 1 );
        }
    }
    pthread_mutex_unlock( &horizon_server_objects_mutex );
    return horizon_server_write_status( connection->reply_fd, status );
}

static struct horizon_user_window *horizon_server_get_surface_window_locked( struct horizon_user_window *window )
{
    struct horizon_user_window *parent;

    while (!(window->paint_flags & HORIZON_SET_WINPOS_PAINT_SURFACE) && window->parent &&
           (parent = horizon_server_find_window_locked( window->parent )))
        window = parent;

    return window;
}

static int horizon_server_handle_get_visible_region( struct horizon_server_connection *connection,
                                                     const unsigned char *message )
{
    const struct get_visible_region_request *request = (const void *)message;
    struct get_visible_region_reply reply;
    struct rectangle rect, top_client, top_surface;
    struct rectangle window_rect, client_rect;
    const void *data = NULL;
    unsigned int data_size = 0;
    struct horizon_user_window *window, *top, *top_parent;

    memset( &reply, 0, sizeof(reply) );
    memset( &rect, 0, sizeof(rect) );
    pthread_mutex_lock( &horizon_server_objects_mutex );
    if (!(window = horizon_server_find_window_locked( request->window )))
        reply.__header.error = HORIZON_STATUS_INVALID_HANDLE;
    else
    {
        top = horizon_server_get_surface_window_locked( window );
        horizon_server_window_screen_rects_locked( window, &window_rect, &client_rect );

        top_surface = top->surface_rect;
        if (top->parent && (top_parent = horizon_server_find_window_locked( top->parent )))
        {
            horizon_server_window_screen_rects_locked( top_parent, &rect, &top_client );
            horizon_server_offset_rect( &top_surface, top_client.left, top_client.top );
        }

        reply.top_win = top->handle;
        reply.top_rect = top_surface;
        reply.win_rect = (request->flags & HORIZON_DCX_WINDOW) ? window_rect : client_rect;
        reply.paint_flags = window->paint_flags;

        rect = horizon_server_intersect_rect( reply.win_rect, top_surface );
        if (!horizon_server_rect_empty( &rect ))
        {
            data = &rect;
            data_size = sizeof(rect);
            if (request->__header.reply_size && data_size > request->__header.reply_size)
            {
                reply.__header.error = HORIZON_STATUS_BUFFER_OVERFLOW;
                data = NULL;
                data_size = 0;
            }
        }
        reply.total_size = horizon_server_rect_empty( &rect ) ? 0 : sizeof(rect);
        reply.__header.reply_size = data_size;

        horizon_trace( "[HZPAINT] visible hwnd=%08x top=%08x flags=%x rect=%d,%d-%d,%d "
                       "toprect=%d,%d-%d,%d data=%u err=%08x\n",
                       request->window, reply.top_win, request->flags,
                       reply.win_rect.left, reply.win_rect.top,
                       reply.win_rect.right, reply.win_rect.bottom,
                       reply.top_rect.left, reply.top_rect.top,
                       reply.top_rect.right, reply.top_rect.bottom,
                       data_size, reply.__header.error );
    }
    pthread_mutex_unlock( &horizon_server_objects_mutex );

    return horizon_server_write_reply( connection->reply_fd, &reply, sizeof(reply), data, data_size );
}

static int horizon_server_handle_redraw_window( struct horizon_server_connection *connection,
                                                const unsigned char *message,
                                                const unsigned char *data, unsigned int data_size )
{
    const struct redraw_window_request *request = (const void *)message;
    const struct rectangle *rects = (const void *)data;
    struct horizon_user_window *window;
    unsigned int count = data_size / sizeof(*rects);
    unsigned int status = HORIZON_STATUS_SUCCESS;

    pthread_mutex_lock( &horizon_server_objects_mutex );
    if (!(window = horizon_server_find_window_locked( request->window )))
        status = HORIZON_STATUS_INVALID_HANDLE;
    else
    {
        if (request->flags & HORIZON_RDW_VALIDATE)
        {
            window->has_update_rect = 0;
            window->has_internal_paint = 0;
            window->needs_erase = 0;
            window->needs_nonclient = 0;
        }
        if (request->flags & HORIZON_RDW_NOINTERNALPAINT)
            window->has_internal_paint = 0;
        if (request->flags & HORIZON_RDW_INTERNALPAINT)
            window->has_internal_paint = 1;
        if (request->flags & HORIZON_RDW_ERASE)
            window->needs_erase = 1;

        if (request->flags & HORIZON_RDW_INVALIDATE)
        {
            struct rectangle win_screen, client_screen, dirty = {0};
            struct rectangle clip;
            unsigned int i;

            horizon_server_window_screen_rects_locked( window, &win_screen, &client_screen );
            clip = (request->flags & HORIZON_RDW_FRAME) ? win_screen : client_screen;
            if (!count)
                dirty = clip;
            else for (i = 0; i < count; i++)
            {
                struct rectangle rect = rects[i];

                if (horizon_server_rect_empty( &rect ))
                    rect = clip;
                else
                    horizon_server_offset_rect( &rect, win_screen.left, win_screen.top );
                rect = horizon_server_intersect_rect( rect, clip );
                dirty = horizon_server_union_rect( dirty, rect );
            }
            if (!horizon_server_rect_empty( &dirty ))
            {
                horizon_server_mark_window_update_locked( window, dirty,
                                                          !!(request->flags & HORIZON_RDW_ERASE) );
                if (request->flags & HORIZON_RDW_FRAME) window->needs_nonclient = 1;
                horizon_server_redraw_children_locked( window, dirty, request->flags );
            }
        }
        horizon_trace( "[HZPAINT] redraw hwnd=%08x flags=%x count=%u has=%u internal=%u erase=%u nc=%u rect=%d,%d-%d,%d err=%08x\n",
                       request->window, request->flags, count, window->has_update_rect,
                       window->has_internal_paint, window->needs_erase, window->needs_nonclient,
                       window->update_rect.left, window->update_rect.top,
                       window->update_rect.right, window->update_rect.bottom, status );
    }
    pthread_mutex_unlock( &horizon_server_objects_mutex );
    return horizon_server_write_status( connection->reply_fd, status );
}

static struct horizon_window_property *horizon_server_find_window_property_locked(
    struct horizon_user_window *window, unsigned int atom )
{
    struct horizon_window_property *property;

    for (property = window->properties; property; property = property->next)
        if (property->atom == atom) return property;
    return NULL;
}

static unsigned int horizon_server_resolve_property_atom_locked( unsigned int request_atom,
                                                                 const unsigned char *name,
                                                                 unsigned int name_len, int add,
                                                                 unsigned int *atom )
{
    if (name_len)
    {
        unsigned int status = horizon_user_atom( name, name_len, add, atom );
        if (!add && status == (unsigned int)STATUS_OBJECT_NAME_NOT_FOUND) return STATUS_SUCCESS;
        return status;
    }
    if (add) return horizon_grab_user_atom( request_atom, atom );
    *atom = request_atom;
    return HORIZON_STATUS_SUCCESS;
}

static int horizon_server_handle_set_window_property( struct horizon_server_connection *connection,
                                                       const unsigned char *message,
                                                       const unsigned char *data,
                                                       unsigned int data_size )
{
    const struct set_window_property_request *request = (const void *)message;
    struct horizon_window_property *property;
    struct horizon_user_window *window;
    unsigned int atom = 0, status = HORIZON_STATUS_SUCCESS;

    pthread_mutex_lock( &horizon_server_objects_mutex );
    if (!(window = horizon_server_find_window_locked( request->window )))
        status = HORIZON_STATUS_INVALID_HANDLE;
    else if ((status = horizon_server_resolve_property_atom_locked( request->atom, data, data_size,
                                                                    1, &atom )))
        ;
    else if (!atom)
        status = HORIZON_STATUS_INVALID_PARAMETER;
    else if ((property = horizon_server_find_window_property_locked( window, atom )))
    {
        horizon_release_user_atom( atom );
        property->data = request->data;
        property->string = !!data_size;
    }
    else if (!(property = calloc( 1, sizeof(*property) )))
    {
        horizon_release_user_atom( atom );
        status = HORIZON_STATUS_NO_MEMORY;
    }
    else
    {
        property->atom = atom;
        property->string = !!data_size;
        property->data = request->data;
        property->next = window->properties;
        window->properties = property;
    }
    pthread_mutex_unlock( &horizon_server_objects_mutex );

    horizon_trace( "[HZPROP] set hwnd=%08x atom=%04x data=%016llx string=%u err=%08x\n",
                   request->window, atom, request->data, !!data_size, status );
    return horizon_server_write_status( connection->reply_fd, status );
}

static int horizon_server_handle_get_window_property( struct horizon_server_connection *connection,
                                                       const unsigned char *message,
                                                       const unsigned char *data,
                                                       unsigned int data_size, int remove )
{
    const struct get_window_property_request *request = (const void *)message;
    struct horizon_window_property **ptr, *property = NULL;
    struct get_window_property_reply reply;
    struct horizon_user_window *window;
    unsigned int atom = 0;

    memset( &reply, 0, sizeof(reply) );
    pthread_mutex_lock( &horizon_server_objects_mutex );
    if (!(window = horizon_server_find_window_locked( request->window )))
        reply.__header.error = HORIZON_STATUS_INVALID_HANDLE;
    else if ((reply.__header.error = horizon_server_resolve_property_atom_locked(
                  request->atom, data, data_size, 0, &atom )))
        ;
    else if (atom)
    {
        for (ptr = &window->properties; *ptr; ptr = &(*ptr)->next)
        {
            if ((*ptr)->atom != atom) continue;
            property = *ptr;
            reply.data = property->data;
            if (remove)
            {
                *ptr = property->next;
                horizon_release_user_atom( property->atom );
                free( property );
            }
            break;
        }
    }
    pthread_mutex_unlock( &horizon_server_objects_mutex );

    horizon_trace( "[HZPROP] %s hwnd=%08x atom=%04x data=%016llx err=%08x\n",
                   remove ? "remove" : "get", request->window, atom, (unsigned long long)reply.data,
                   reply.__header.error );
    return horizon_server_write_reply( connection->reply_fd, &reply, sizeof(reply), NULL, 0 );
}

static int horizon_server_handle_get_window_properties( struct horizon_server_connection *connection,
                                                         const unsigned char *message )
{
    const struct get_window_properties_request *request = (const void *)message;
    struct get_window_properties_reply reply;
    struct horizon_window_property *property;
    struct property_data *data = NULL;
    struct horizon_user_window *window;
    unsigned int count = 0, max_count, index = 0, data_size = 0;
    int status;

    memset( &reply, 0, sizeof(reply) );
    max_count = request->__header.reply_size / sizeof(*data);

    pthread_mutex_lock( &horizon_server_objects_mutex );
    if (!(window = horizon_server_find_window_locked( request->window )))
        reply.__header.error = HORIZON_STATUS_INVALID_HANDLE;
    else
    {
        for (property = window->properties; property; property = property->next) count++;
        reply.total = count;
        if (count > max_count) count = max_count;
        if (count && !(data = calloc( count, sizeof(*data) )))
            reply.__header.error = HORIZON_STATUS_NO_MEMORY;
        else
        {
            for (property = window->properties; property && index < count; property = property->next)
            {
                data[index].atom = property->atom;
                data[index].string = property->string;
                data[index].data = property->data;
                index++;
            }
            data_size = index * sizeof(*data);
            reply.__header.reply_size = data_size;
        }
    }
    pthread_mutex_unlock( &horizon_server_objects_mutex );

    horizon_trace( "[HZPROP] list hwnd=%08x total=%d returned=%u err=%08x\n",
                   request->window, reply.total, index, reply.__header.error );
    status = horizon_server_write_reply( connection->reply_fd, &reply, sizeof(reply), data, data_size );
    free( data );
    return status;
}

static int horizon_server_handle_get_update_region( struct horizon_server_connection *connection,
                                                    const unsigned char *message )
{
    const struct get_update_region_request *request = (const void *)message;
    struct get_update_region_reply reply;
    struct rectangle rect;
    const void *data = NULL;
    unsigned int data_size = 0;
    struct horizon_user_window *window, *from_child = NULL, *target = NULL;
    unsigned int update_flags = 0;
    int past_from;

    memset( &reply, 0, sizeof(reply) );
    memset( &rect, 0, sizeof(rect) );

    pthread_mutex_lock( &horizon_server_objects_mutex );
    if (!(window = horizon_server_find_window_locked( request->window )))
        reply.__header.error = HORIZON_STATUS_INVALID_HANDLE;
    else if (request->from_child &&
             !(from_child = horizon_server_find_window_locked( request->from_child )))
        reply.__header.error = HORIZON_STATUS_INVALID_HANDLE;
    else
    {
        past_from = !from_child;
        update_flags = horizon_server_find_window_update_locked( window, from_child, request->flags,
                                                                 &past_from, &target );
        if (from_child && !past_from)
            reply.__header.error = HORIZON_STATUS_INVALID_PARAMETER;
        else if (!target && !(request->flags & HORIZON_UPDATE_NOREGION) &&
                 !from_child && window->has_update_rect)
        {
            target = window;
            reply.child = window->handle;
            rect = window->update_rect;
            reply.total_size = sizeof(rect);
            if (!request->__header.reply_size || request->__header.reply_size >= sizeof(rect))
            {
                data = &rect;
                data_size = sizeof(rect);
                reply.__header.reply_size = data_size;
            }
            else reply.__header.error = HORIZON_STATUS_BUFFER_OVERFLOW;
        }
        else if (target)
        {
            reply.child = target->handle;
            reply.flags = update_flags;
            if (target->has_update_rect)
            {
                rect = target->update_rect;
                reply.total_size = sizeof(rect);
                if (!(request->flags & HORIZON_UPDATE_NOREGION))
                {
                    data = &rect;
                    data_size = sizeof(rect);
                }
            }
            reply.__header.reply_size = data_size;
            if (!(request->flags & HORIZON_UPDATE_NOREGION))
            {
                if (update_flags & (HORIZON_UPDATE_PAINT | HORIZON_UPDATE_INTERNALPAINT))
                {
                    target->has_update_rect = 0;
                    target->has_internal_paint = 0;
                    target->needs_erase = 0;
                    target->needs_nonclient = 0;
                }
                else
                {
                    if (update_flags & HORIZON_UPDATE_ERASE) target->needs_erase = 0;
                    if (update_flags & HORIZON_UPDATE_NONCLIENT) target->needs_nonclient = 0;
                }
            }
        }
        horizon_trace( "[HZPAINT] get_update hwnd=%08x from=%08x req=%x child=%08x flags=%x size=%u has=%u internal=%u erase=%u nc=%u rect=%d,%d-%d,%d err=%08x\n",
                       request->window, request->from_child, request->flags, reply.child, reply.flags,
                       reply.total_size, target ? target->has_update_rect : window->has_update_rect,
                       target ? target->has_internal_paint : window->has_internal_paint,
                       target ? target->needs_erase : window->needs_erase,
                       target ? target->needs_nonclient : window->needs_nonclient,
                       rect.left, rect.top, rect.right, rect.bottom,
                       reply.__header.error );
    }
    pthread_mutex_unlock( &horizon_server_objects_mutex );

    return horizon_server_write_reply( connection->reply_fd, &reply, sizeof(reply), data, data_size );
}

static void horizon_server_message_defaults_locked( int *x, int *y, unsigned int *time )
{
    struct obj_locator desktop_locator;
    desktop_shm_t *desktop;

    *time = horizon_server_input_time();
    if (!(desktop = horizon_server_desktop_shared_locked( &desktop_locator ))) return;
    *x = desktop->cursor.x;
    *y = desktop->cursor.y;
}

/* WM_CLIPBOARDUPDATE to every listener after the clipboard changed. */
static void horizon_server_clipboard_notify_locked(void)
{
    unsigned int i;

    for (i = 0; i < horizon_clipboard.listen_count; i++)
    {
        struct horizon_user_window *window = horizon_server_find_window_locked( horizon_clipboard.listeners[i] );
        struct horizon_posted_message posted;
        struct horizon_msgq *queue;

        if (!window || !window->tid || !(queue = horizon_server_queue_locked( window->tid ))) continue;
        memset( &posted, 0, sizeof(posted) );
        posted.tid = window->tid;
        posted.win = window->handle;
        posted.msg = 0x031d;  /* WM_CLIPBOARDUPDATE */
        horizon_server_message_defaults_locked( &posted.x, &posted.y, &posted.time );
        if (!horizon_message_queue_post( &horizon_posted_messages, &posted ))
            horizon_msgq_touch( queue, HORIZON_MSGQ_QS_POSTMESSAGE | HORIZON_MSGQ_QS_ALLPOSTMESSAGE );
    }
    horizon_server_refresh_queues_locked();
}

/* RegisterWindowMessage and RegisterClipboardFormat. The process has one atom
 * table; user atoms share it with classes and global atoms. */
static int horizon_server_handle_clipboard( struct horizon_server_connection *connection, int req,
                                            const unsigned char *message, const unsigned char *data,
                                            unsigned int data_size )
{
    const union generic_request *input = (const void *)message;
    union generic_reply reply;
    struct horizon_clip_data_reply clip_data;
    struct horizon_clipboard *clip = &horizon_clipboard;
    unsigned int status = HORIZON_STATUS_SUCCESS, *formats = NULL, count = 0, max, notify = 0;
    const void *reply_data = NULL;
    unsigned int reply_data_size = 0;
    unsigned char *copy = NULL;
    int ret;

    memset( &reply, 0, sizeof(reply) );
    pthread_mutex_lock( &horizon_server_objects_mutex );
    switch (req)
    {
    case REQ_open_clipboard:
        if (input->open_clipboard_request.window && !horizon_server_find_window_locked( input->open_clipboard_request.window ))
            status = 0xc0010578u;  /* ERROR_INVALID_WINDOW_HANDLE */
        else status = horizon_clip_open( clip, connection->tid, input->open_clipboard_request.window, &reply.open_clipboard_reply.owner );
        break;
    case REQ_close_clipboard:
        if (clip->open_tid != connection->tid) status = HORIZON_CLIP_STATUS_NOT_OPEN;
        else notify = horizon_clip_close_locked( clip, &reply.close_clipboard_reply.viewer );
        reply.close_clipboard_reply.owner = clip->owner;
        break;
    case REQ_empty_clipboard:
        status = horizon_clip_empty( clip, connection->tid );
        break;
    case REQ_set_clipboard_data:
    {
        const struct set_clipboard_data_request *request = (const void *)message;
        status = horizon_clip_set_data( clip, connection->tid, request->format, request->lcid, data, data_size,
                                        &reply.set_clipboard_data_reply.seqno );
        break;
    }
    case REQ_get_clipboard_data:
    {
        const struct get_clipboard_data_request *request = (const void *)message;
        struct get_clipboard_data_reply data_reply;

        status = horizon_clip_get_data( clip, connection->tid, request->format, request->render, request->cached,
                                        request->seqno, request->__header.reply_size, &clip_data );
        if (clip_data.data && (copy = malloc( clip_data.total )))
        {
            memcpy( copy, clip_data.data, clip_data.total );
            reply_data = copy;
            reply_data_size = clip_data.total;
        }
        else if (clip_data.data) status = HORIZON_STATUS_NO_MEMORY;
        pthread_mutex_unlock( &horizon_server_objects_mutex );
        memset( &data_reply, 0, sizeof(data_reply) );
        data_reply.__header.error = status;
        data_reply.from = clip_data.from;
        data_reply.owner = clip_data.owner;
        data_reply.seqno = clip_data.seqno;
        data_reply.total = clip_data.total;
        data_reply.__header.reply_size = reply_data_size;
        horizon_trace( "[HZCLIP] get_data tid=%04x format=%x render=%d total=%u from=%x err=%08x\n",
                       connection->tid, request->format, request->render, clip_data.total, clip_data.from, status );
        ret = horizon_server_write_reply( connection->reply_fd, &data_reply, sizeof(data_reply),
                                          reply_data, reply_data_size );
        free( copy );
        return ret;
    }
    case REQ_get_clipboard_formats:
    {
        const struct get_clipboard_formats_request *request = (const void *)message;

        max = request->__header.reply_size / sizeof(*formats);
        if (!request->format && max && !(formats = malloc( max * sizeof(*formats) ))) status = HORIZON_STATUS_NO_MEMORY;
        else status = horizon_clip_formats( clip, request->format, formats, max, &count );
        reply.get_clipboard_formats_reply.count = count;
        if (!status && !request->format)
        {
            reply_data = formats;
            reply_data_size = count * sizeof(*formats);
        }
        break;
    }
    case REQ_enum_clipboard_formats:
    {
        const struct enum_clipboard_formats_request *request = (const void *)message;
        status = horizon_clip_enum( clip, connection->tid, request->previous, &reply.enum_clipboard_formats_reply.format );
        break;
    }
    case REQ_release_clipboard:
        if (!horizon_server_find_window_locked( input->release_clipboard_request.owner )) status = 0xc0010578u;
        else if (clip->owner != input->release_clipboard_request.owner) status = HORIZON_CLIP_STATUS_INVALID_OWNER;
        else
        {
            notify = horizon_clip_release_locked( clip, &reply.release_clipboard_reply.viewer );
            reply.release_clipboard_reply.owner = clip->owner;
        }
        break;
    case REQ_get_clipboard_info:
    {
        struct get_clipboard_info_reply info;

        memset( &info, 0, sizeof(info) );
        info.window = clip->open_win;
        info.owner = clip->owner;
        info.viewer = clip->viewer;
        info.seqno = clip->seqno;
        pthread_mutex_unlock( &horizon_server_objects_mutex );
        return horizon_server_write_reply( connection->reply_fd, &info, sizeof(info), NULL, 0 );
    }
    case REQ_set_clipboard_viewer:
    {
        const struct set_clipboard_viewer_request *request = (const void *)message;

        if ((request->viewer && !horizon_server_find_window_locked( request->viewer )) ||
            (request->previous && !horizon_server_find_window_locked( request->previous )))
            status = 0xc0010578u;
        else status = horizon_clip_set_viewer( clip, request->viewer, request->previous, &reply.set_clipboard_viewer_reply.old_viewer, &reply.set_clipboard_viewer_reply.owner );
        break;
    }
    case REQ_add_clipboard_listener:
    case REQ_remove_clipboard_listener:
        if (!horizon_server_find_window_locked( input->add_clipboard_listener_request.window )) status = 0xc0010578u;
        else if (req == REQ_add_clipboard_listener)
            status = horizon_clip_add_listener( clip, input->add_clipboard_listener_request.window );
        else if (!horizon_clip_remove_listener( clip, input->remove_clipboard_listener_request.window ))
            status = HORIZON_CLIP_STATUS_INVALID_PARAMETER;
        break;
    }
    if (notify) horizon_server_clipboard_notify_locked();
    pthread_mutex_unlock( &horizon_server_objects_mutex );

    horizon_trace( "[HZCLIP] req=%d tid=%04x size=%u err=%08x\n",
                   req, connection->tid, data_size, status );
    reply.reply_header.error = status;
    reply.reply_header.reply_size = reply_data_size;
    ret = horizon_server_write_reply( connection->reply_fd, &reply, sizeof(reply), reply_data, reply_data_size );
    free( formats );
    return ret;
}

/* PostMessage and PostThreadMessage, and messages sent to another thread's
 * window (SendMessage, SendMessageTimeout, SendNotifyMessage,
 * SendMessageCallback). A thread sending to its own windows never gets here. */
static int horizon_server_handle_send_message( struct horizon_server_connection *connection,
                                               const unsigned char *message,
                                               const unsigned char *data, unsigned int data_size )
{
    const struct send_message_request *request = (const void *)message;
    struct horizon_posted_message posted;
    struct horizon_server_object *thread;
    struct horizon_msgq *sender, *receiver = NULL;
    unsigned int status = HORIZON_STATUS_SUCCESS;

    memset( &posted, 0, sizeof(posted) );
    pthread_mutex_lock( &horizon_server_objects_mutex );
    for (thread = horizon_server_threads; thread; thread = thread->thread_next)
        if (thread->thread.tid == request->id && !thread->thread.terminated) break;
    if (!thread) status = HORIZON_STATUS_INVALID_CID;
    else if (!(receiver = horizon_server_queue_locked( request->id )) ||
             !(sender = horizon_server_queue_locked( connection->tid )))
        status = HORIZON_STATUS_NO_MEMORY;
    else if (request->type == HORIZON_MSG_POSTED)
    {
        posted.tid = request->id;
        posted.win = request->win;
        posted.msg = request->msg;
        posted.wparam = request->wparam;
        posted.lparam = request->lparam;
        horizon_server_message_defaults_locked( &posted.x, &posted.y, &posted.time );
        if (horizon_message_queue_post( &horizon_posted_messages, &posted )) status = HORIZON_STATUS_NO_MEMORY;
        else horizon_msgq_touch( receiver, HORIZON_MSGQ_QS_POSTMESSAGE | HORIZON_MSGQ_QS_ALLPOSTMESSAGE );
    }
    else
    {
        struct horizon_msgq_sent fields;
        unsigned long long now = horizon_server_timer_clock();
        int has_deadline = request->timeout != 0x7fffffffffffffffLL;

        memset( &fields, 0, sizeof(fields) );
        fields.type = request->type;
        fields.win = request->win;
        fields.msg = request->msg;
        fields.wparam = request->wparam;
        fields.lparam = request->lparam;
        horizon_server_message_defaults_locked( &fields.x, &fields.y, &fields.time );
        /* Timeouts are relative (negative, 100 ns) from win32u. */
        status = horizon_msgq_send( sender, receiver, &fields, data, data_size, has_deadline,
                                    now + (request->timeout < 0 ? (unsigned long long)-request->timeout / 10000 : 0) );
    }
    if (receiver) horizon_server_refresh_queues_locked();
    pthread_mutex_unlock( &horizon_server_objects_mutex );

    horizon_trace( "[HZMSG] %s type=%d from=%04x to=%04x hwnd=%08x msg=%x wp=%llx lp=%llx size=%u err=%08x\n",
                   request->type == HORIZON_MSG_POSTED ? "post" : "send", request->type, connection->tid,
                   request->id, request->win, request->msg, request->wparam, request->lparam, data_size, status );
    return horizon_server_write_status( connection->reply_fd, status );
}

static int horizon_server_handle_post_quit_message( struct horizon_server_connection *connection,
                                                    const unsigned char *message )
{
    const struct post_quit_message_request *request = (const void *)message;
    unsigned int status = HORIZON_STATUS_SUCCESS;
    struct horizon_msgq *queue;

    pthread_mutex_lock( &horizon_server_objects_mutex );
    if (!(queue = horizon_server_queue_locked( connection->tid ))) status = HORIZON_STATUS_NO_MEMORY;
    else
    {
        horizon_msgq_post_quit( queue, request->exit_code );
        horizon_server_refresh_queue_locked( queue, horizon_server_timer_clock() );
    }
    pthread_mutex_unlock( &horizon_server_objects_mutex );
    horizon_trace( "[HZMSG] post_quit tid=%04x exit_code=%d err=%08x\n", connection->tid, request->exit_code, status );
    return horizon_server_write_status( connection->reply_fd, status );
}

static int horizon_server_handle_get_msg_queue( struct horizon_server_connection *connection )
{
    struct get_msg_queue_reply reply;
    struct horizon_msgq *queue;

    memset( &reply, 0, sizeof(reply) );
    pthread_mutex_lock( &horizon_server_objects_mutex );
    if (!(queue = horizon_server_queue_locked( connection->tid ))) reply.__header.error = HORIZON_STATUS_NO_MEMORY;
    else
    {
        reply.locator.id = queue->shm_id;
        reply.locator.offset = queue->shm_offset;
        horizon_server_refresh_queue_locked( queue, horizon_server_timer_clock() );
    }
    pthread_mutex_unlock( &horizon_server_objects_mutex );
    return horizon_server_write_reply( connection->reply_fd, &reply, sizeof(reply), NULL, 0 );
}

/* The handle win32u waits on (MsgWaitForMultipleObjects, WaitMessage and
 * waiting for a SendMessage reply); it is signaled while the queue's wake
 * bits match the masks from get_message or set_queue_mask. */
static int horizon_server_handle_get_msg_queue_handle( struct horizon_server_connection *connection )
{
    struct get_msg_queue_handle_reply reply;
    struct horizon_server_handle_entry *entry;
    struct horizon_msgq *queue;

    memset( &reply, 0, sizeof(reply) );
    pthread_mutex_lock( &horizon_server_objects_mutex );
    if (!(queue = horizon_server_queue_locked( connection->tid )) ||
        !(entry = horizon_server_create_handle_for_object_locked( queue->sync )))
        reply.__header.error = HORIZON_STATUS_NO_MEMORY;
    else reply.handle = entry->handle;
    pthread_mutex_unlock( &horizon_server_objects_mutex );
    return horizon_server_write_reply( connection->reply_fd, &reply, sizeof(reply), NULL, 0 );
}

static int horizon_server_handle_set_queue_mask( struct horizon_server_connection *connection,
                                                 const unsigned char *message )
{
    const struct set_queue_mask_request *request = (const void *)message;
    struct set_queue_mask_reply reply;
    struct horizon_msgq *queue;

    memset( &reply, 0, sizeof(reply) );
    pthread_mutex_lock( &horizon_server_objects_mutex );
    if (!(queue = horizon_server_queue_locked( connection->tid ))) reply.__header.error = HORIZON_STATUS_NO_MEMORY;
    else
    {
        queue->wake_mask = request->wake_mask;
        queue->changed_mask = request->changed_mask;
        horizon_server_refresh_wait_queue_locked( queue );
        reply.wake_bits = queue->wake_bits;
        reply.changed_bits = queue->changed_bits;
    }
    pthread_mutex_unlock( &horizon_server_objects_mutex );
    return horizon_server_write_reply( connection->reply_fd, &reply, sizeof(reply), NULL, 0 );
}

static int horizon_server_handle_get_queue_status( struct horizon_server_connection *connection,
                                                   const unsigned char *message )
{
    const struct get_queue_status_request *request = (const void *)message;
    struct get_queue_status_reply reply;
    struct horizon_msgq *queue;

    memset( &reply, 0, sizeof(reply) );
    pthread_mutex_lock( &horizon_server_objects_mutex );
    if ((queue = horizon_server_queue_locked( connection->tid )))
    {
        horizon_server_refresh_wait_queue_locked( queue );
        reply.wake_bits = queue->wake_bits;
        reply.changed_bits = queue->changed_bits;
        queue->changed_bits &= ~request->clear_bits;
        horizon_server_refresh_queue_locked( queue, horizon_server_timer_clock() );
    }
    pthread_mutex_unlock( &horizon_server_objects_mutex );
    return horizon_server_write_reply( connection->reply_fd, &reply, sizeof(reply), NULL, 0 );
}

/* The receiving thread's window procedure returned (remove) or ReplyMessage. */
static int horizon_server_handle_reply_message( struct horizon_server_connection *connection,
                                                const unsigned char *message,
                                                const unsigned char *data, unsigned int data_size )
{
    const struct reply_message_request *request = (const void *)message;
    unsigned int status = HORIZON_STATUS_SUCCESS;
    struct horizon_msgq *queue;

    pthread_mutex_lock( &horizon_server_objects_mutex );
    if (!(queue = horizon_msgq_find( &horizon_msg_queues, connection->tid ))) status = HORIZON_STATUS_ACCESS_DENIED;
    else
    {
        horizon_msgq_reply( queue, request->result, 0, request->remove, data, data_size );
        horizon_server_refresh_queues_locked();
    }
    pthread_mutex_unlock( &horizon_server_objects_mutex );
    horizon_trace( "[HZMSG] reply tid=%04x result=%llx remove=%d size=%u err=%08x\n",
                   connection->tid, request->result, request->remove, data_size, status );
    return horizon_server_write_status( connection->reply_fd, status );
}

/* The sending thread collects its result, or gives up on it (cancel). */
static int horizon_server_handle_get_message_reply( struct horizon_server_connection *connection,
                                                    const unsigned char *message )
{
    const struct get_message_reply_request *request = (const void *)message;
    struct get_message_reply_reply reply;
    struct horizon_msgq *queue;
    unsigned char *data = NULL;
    unsigned int data_size = 0;
    int ret;

    memset( &reply, 0, sizeof(reply) );
    pthread_mutex_lock( &horizon_server_objects_mutex );
    if (!(queue = horizon_msgq_find( &horizon_msg_queues, connection->tid )))
        reply.__header.error = HORIZON_STATUS_ACCESS_DENIED;
    else
    {
        unsigned long long result = 0;
        reply.__header.error = horizon_msgq_get_reply( queue, request->cancel, &result, &data, &data_size );
        reply.result = result;
        horizon_server_refresh_queues_locked();
    }
    pthread_mutex_unlock( &horizon_server_objects_mutex );

    if (data_size > request->__header.reply_size) data_size = request->__header.reply_size;
    reply.__header.reply_size = data_size;
    horizon_trace( "[HZMSG] get_reply tid=%04x result=%llx size=%u err=%08x\n",
                   connection->tid, (unsigned long long)reply.result, data_size, reply.__header.error );
    ret = horizon_server_write_reply( connection->reply_fd, &reply, sizeof(reply), data, data_size );
    free( data );
    return ret;
}

/* SetTimer and SetSystemTimer. A window timer belongs to that window's thread. */
static int horizon_server_handle_set_win_timer( struct horizon_server_connection *connection,
                                                const unsigned char *message )
{
    const struct set_win_timer_request *request = (const void *)message;
    struct set_win_timer_reply reply;
    struct horizon_user_window *window = NULL;
    unsigned int tid = connection->tid;

    memset( &reply, 0, sizeof(reply) );
    pthread_mutex_lock( &horizon_server_objects_mutex );
    if (request->win && (!(window = horizon_server_find_window_locked( request->win )) || !window->tid))
        reply.__header.error = HORIZON_STATUS_INVALID_HANDLE;
    else
    {
        if (window) tid = window->tid;
        unsigned long long id = 0;
        switch (horizon_win_timers_set( &horizon_timers, tid, request->win, request->msg, request->id,
                                        request->rate, request->lparam, horizon_server_timer_clock(),
                                        &id ))
        {
        case 0: reply.id = id; break;
        case HORIZON_WIN_TIMERS_NO_IDS: reply.__header.error = 0xc0010486u; break; /* ERROR_NO_MORE_USER_HANDLES */
        default: reply.__header.error = HORIZON_STATUS_NO_MEMORY; break;
        }
        {
            struct horizon_msgq *queue = horizon_msgq_find( &horizon_msg_queues, tid );
            if (queue && queue->sync) horizon_sync_notify_object_locked( queue->sync, 0 );
        }
        horizon_server_refresh_queues_locked();
    }
    pthread_mutex_unlock( &horizon_server_objects_mutex );

    horizon_trace( "[HZMSG] set_timer tid=%04x hwnd=%08x msg=%x id=%llx rate=%u -> id=%llx err=%08x\n",
                   tid, request->win, request->msg, request->id, request->rate, reply.id, reply.__header.error );
    return horizon_server_write_reply( connection->reply_fd, &reply, sizeof(reply), NULL, 0 );
}

static int horizon_server_handle_kill_win_timer( struct horizon_server_connection *connection,
                                                 const unsigned char *message )
{
    const struct kill_win_timer_request *request = (const void *)message;
    struct horizon_user_window *window = NULL;
    unsigned int status = HORIZON_STATUS_SUCCESS, tid = connection->tid;

    pthread_mutex_lock( &horizon_server_objects_mutex );
    if (request->win && (!(window = horizon_server_find_window_locked( request->win )) || !window->tid))
        status = HORIZON_STATUS_INVALID_HANDLE;
    else
    {
        if (window) tid = window->tid;
        if (horizon_win_timers_kill( &horizon_timers, tid, request->win, request->msg, request->id ))
            status = HORIZON_STATUS_INVALID_PARAMETER;
        horizon_server_refresh_queues_locked();
    }
    pthread_mutex_unlock( &horizon_server_objects_mutex );

    horizon_trace( "[HZMSG] kill_timer tid=%04x hwnd=%08x msg=%x id=%llx err=%08x\n",
                   tid, request->win, request->msg, request->id, status );
    return horizon_server_write_status( connection->reply_fd, status );
}

static int horizon_server_posted_window_is_descendant( void *ctx, unsigned int child, unsigned int ancestor )
{
    (void)ctx;
    return horizon_server_window_is_descendant_locked( horizon_server_find_window_locked( child ), ancestor );
}

static int horizon_server_handle_get_message( struct horizon_server_connection *connection,
                                              const unsigned char *message )
{
    const struct get_message_request *request = (const void *)message;
    struct get_message_reply reply;
    struct hardware_msg_data hardware;
    unsigned char hardware_raw[sizeof(struct hardware_msg_data) +
                               (sizeof(struct horizon_raw_mouse) > sizeof(struct horizon_raw_keyboard)
                                ? sizeof(struct horizon_raw_mouse) : sizeof(struct horizon_raw_keyboard))];
    struct horizon_input_message *queued;
    struct horizon_posted_message **posted = NULL;
    struct horizon_win_timer *timer = NULL;
    struct horizon_msgq_sent *sent = NULL;
    struct horizon_msgq *queue = NULL;
    struct horizon_user_window *window, *parent;
    const void *reply_data = NULL;
    unsigned int reply_data_size = 0, filter = request->flags >> 16;
    int paint_requested, found = 0, ret;

    memset( &reply, 0, sizeof(reply) );
    memset( &hardware, 0, sizeof(hardware) );
    paint_requested = (!request->get_first && !request->get_last) ||
                      (request->get_first <= HORIZON_WM_PAINT &&
                       request->get_last >= HORIZON_WM_PAINT);
    if (!filter) filter = HORIZON_QS_ALLINPUT;

    pthread_mutex_lock( &horizon_server_objects_mutex );
    if (!request->internal) queue = horizon_server_queue_locked( connection->tid );
    /* As in server/queue.c: messages sent by other threads first, whatever the
     * filter; then posted messages, WM_QUIT once none match, hardware input,
     * paints and timers. */
    if (queue && queue->sent)
    {
        reply.type = queue->sent->type;
        reply.win = queue->sent->win;
        reply.msg = queue->sent->msg;
        reply.wparam = queue->sent->wparam;
        reply.lparam = queue->sent->lparam;
        reply.x = queue->sent->x;
        reply.y = queue->sent->y;
        reply.time = queue->sent->time;
        reply.total = queue->sent->data_size;
        if (queue->sent->data_size > request->__header.reply_size)
            reply.__header.error = HORIZON_STATUS_BUFFER_OVERFLOW;
        else
        {
            sent = horizon_msgq_receive( queue );
            reply.__header.reply_size = sent->data_size;
            horizon_server_refresh_queues_locked();
        }
        pthread_mutex_unlock( &horizon_server_objects_mutex );
        horizon_trace( "[HZMSG] receive tid=%04x type=%d hwnd=%08x msg=%x size=%u err=%08x\n",
                       connection->tid, reply.type, reply.win, reply.msg, reply.total, reply.__header.error );
        ret = horizon_server_write_reply( connection->reply_fd, &reply, sizeof(reply),
                                          sent ? sent->data : NULL, sent ? sent->data_size : 0 );
        if (sent)
        {
            free( sent->data );
            free( sent );
        }
        return ret;
    }
    if (queue) horizon_msgq_begin_get( queue, filter, request->get_first, request->get_last );
    if (!request->internal && (filter & HORIZON_QS_POSTMESSAGE))
    {
        if ((posted = horizon_message_queue_find( &horizon_posted_messages, connection->tid, request->get_win,
                                                  request->get_first, request->get_last,
                                                  horizon_server_posted_window_is_descendant, NULL )))
        {
            reply.win = (*posted)->win;
            reply.msg = (*posted)->msg;
            reply.wparam = (*posted)->wparam;
            reply.lparam = (*posted)->lparam;
            reply.x = (*posted)->x;
            reply.y = (*posted)->y;
            reply.time = (*posted)->time;
            reply.type = HORIZON_MSG_POSTED;
            if (request->flags & HORIZON_PM_REMOVE)
                horizon_message_queue_remove( &horizon_posted_messages, posted );
            found = 1;
        }
        else if (queue && queue->quit_message)
        {
            reply.msg = HORIZON_MESSAGE_QUEUE_WM_QUIT;
            reply.wparam = (long long)queue->exit_code;
            reply.type = HORIZON_MSG_POSTED;
            horizon_server_message_defaults_locked( &reply.x, &reply.y, &reply.time );
            if (request->flags & HORIZON_PM_REMOVE) queue->quit_message = 0;
            found = 1;
        }
    }
    if (!found && !request->internal)
    {
        for (queued = horizon_input_messages; queued; queued = queued->next)
        {
            if (queued->tid != connection->tid) continue;
            if (request->hw_id && queued->id == request->hw_id) continue;
            if (!horizon_server_mouse_message_matches( request, queued )) continue;
            if (request->get_win)
            {
                window = horizon_server_find_window_locked( queued->win );
                if (!window || !horizon_server_window_is_descendant_locked( window, request->get_win ))
                    continue;
            }

            reply.win = queued->win;
            reply.msg = queued->msg;
            reply.wparam = queued->wparam;
            reply.lparam = queued->lparam;
            reply.type = HORIZON_MSG_HARDWARE;
            reply.x = queued->x;
            reply.y = queued->y;
            reply.time = queued->time;
            hardware.info = queued->info;
            hardware.hw_id = queued->id;
            hardware.flags = queued->data_flags;
            hardware.source.device = queued->device ? queued->device : HORIZON_IMDT_MOUSE;
            hardware.source.origin = HORIZON_IMO_HARDWARE;
            hardware.size = sizeof(hardware);
            if (queued->raw_keyboard)
            {
                /* WM_INPUT: RAWKEYBOARD follows, where NtUserGetRawInputData reads it */
                hardware.size += sizeof(queued->raw);
                hardware.rawinput.type = HORIZON_RIM_TYPEKEYBOARD;
                hardware.rawinput.device = HORIZON_WINE_KEYBOARD_HANDLE;
                hardware.rawinput.usage = HORIZON_RAWINPUT_USAGE_KEYBOARD;
                memcpy( hardware_raw + sizeof(hardware), &queued->raw, sizeof(queued->raw) );
            }
            else if (queued->raw_mouse)
            {
                /* And RAWMOUSE for one, the same way. */
                hardware.size += sizeof(queued->raw_m);
                hardware.rawinput.type = HORIZON_RIM_TYPEMOUSE;
                hardware.rawinput.device = HORIZON_WINE_MOUSE_HANDLE;
                hardware.rawinput.usage = HORIZON_RAWINPUT_USAGE_MOUSE;
                memcpy( hardware_raw + sizeof(hardware), &queued->raw_m, sizeof(queued->raw_m) );
            }
            memcpy( hardware_raw, &hardware, sizeof(hardware) );
            reply.total = hardware.size;
            reply.__header.reply_size = hardware.size;
            reply_data = hardware_raw;
            reply_data_size = hardware.size;
            /* No accept_hardware_message follows raw input: PM_REMOVE takes it, as in server/queue.c. */
            if ((queued->raw_keyboard || queued->raw_mouse) && (request->flags & HORIZON_PM_REMOVE))
                horizon_server_remove_input_message_locked( queued );
            found = 1;
            break;
        }
    }
    if (!found && paint_requested && !request->internal)
    {
        for (window = horizon_windows; window; window = window->next)
        {
            if (window->tid != connection->tid || !(window->style & HORIZON_WS_VISIBLE)) continue;
            if (!window->has_update_rect && !window->has_internal_paint) continue;
            if (request->get_win)
            {
                for (parent = window; parent && parent->handle != request->get_win; )
                    parent = parent->parent ? horizon_server_find_window_locked( parent->parent ) : NULL;
                if (!parent) continue;
            }
            reply.win = window->handle;
            reply.msg = HORIZON_WM_PAINT;
            reply.type = HORIZON_MSG_POSTED;
            found = 1;
            break;
        }
    }
    if (!found && !request->internal && (filter & HORIZON_QS_TIMER) &&
        (timer = horizon_win_timers_expired( &horizon_timers, connection->tid, request->get_win,
                                             request->get_first, request->get_last,
                                             horizon_server_timer_clock(),
                                             request->flags & HORIZON_PM_REMOVE )))
    {
        reply.win = timer->win;
        reply.msg = timer->msg;
        reply.wparam = timer->id;
        reply.lparam = timer->lparam;
        reply.type = HORIZON_MSG_POSTED;
        horizon_server_message_defaults_locked( &reply.x, &reply.y, &reply.time );
        found = 1;
    }
    if (queue)
    {
        /* Nothing matched: a wait on the queue handle uses these masks. */
        if (!found)
        {
            queue->wake_mask = request->wake_mask;
            queue->changed_mask = request->changed_mask;
        }
        horizon_server_refresh_queues_locked();
    }
    pthread_mutex_unlock( &horizon_server_objects_mutex );

    if (!found) return horizon_server_write_status( connection->reply_fd, HORIZON_STATUS_PENDING );
    if (reply.type == HORIZON_MSG_HARDWARE)
    {
        horizon_trace( "[HZINPUT] get_message id=%u hwnd=%08x msg=%x x=%d y=%d\n",
                       hardware.hw_id, reply.win, reply.msg, reply.x, reply.y );
        return horizon_server_write_reply( connection->reply_fd, &reply, sizeof(reply),
                                           reply_data, reply_data_size );
    }
    if (posted || timer || reply.msg == HORIZON_MESSAGE_QUEUE_WM_QUIT)
        horizon_trace( "[HZMSG] get tid=%04x hwnd=%08x msg=%x wp=%llx flags=%x range=%x-%x\n",
                       connection->tid, reply.win, reply.msg, reply.wparam, request->flags,
                       request->get_first, request->get_last );
    else
        horizon_trace( "[HZPAINT] get_message WM_PAINT hwnd=%08x flags=%x range=%x-%x\n",
                       reply.win, request->flags, request->get_first, request->get_last );
    return horizon_server_write_reply( connection->reply_fd, &reply, sizeof(reply), NULL, 0 );
}

static int horizon_server_handle_update_window_zorder( struct horizon_server_connection *connection,
                                                       const unsigned char *message )
{
    const struct update_window_zorder_request *request = (const void *)message;
    unsigned int status = HORIZON_STATUS_SUCCESS;

    pthread_mutex_lock( &horizon_server_objects_mutex );
    if (!horizon_server_find_window_locked( request->window ))
        status = HORIZON_STATUS_INVALID_HANDLE;
    pthread_mutex_unlock( &horizon_server_objects_mutex );
    return horizon_server_write_status( connection->reply_fd, status );
}

static int horizon_server_handle_get_desktop_window( struct horizon_server_connection *connection,
                                                     const unsigned char *message )
{
    struct get_desktop_window_reply reply;
    struct horizon_server_object *desktop;

    (void)message;
    memset( &reply, 0, sizeof(reply) );
    pthread_mutex_lock( &horizon_server_objects_mutex );
    if (!horizon_thread_desktop ||
        !(desktop = horizon_server_find_handle_object_locked( horizon_thread_desktop,
                                                              HORIZON_SERVER_OBJECT_DESKTOP )))
        reply.__header.error = HORIZON_STATUS_INVALID_HANDLE;
    else
    {
        if (!desktop->desktop_top_window)
        {
            struct horizon_user_window *window;
            /* These windows are created by the server without a client WND.
             * Do not label them as local to the requesting process: win32u
             * must resolve them as WND_DESKTOP, not a NULL client_objects slot. */
            horizon_server_create_window_locked( 0, 0, HORIZON_DESKTOP_ATOM, 0, 0,
                                                 HORIZON_NTUSER_DPI_PER_MONITOR_AWARE,
                                                 0, 0, 0, 0, &window );
        }
        if (!desktop->desktop_msg_window)
        {
            unsigned int message_atom;
            struct horizon_user_window *window;

            if (!horizon_user_atom( (const unsigned char *)"M\0e\0s\0s\0a\0g\0e\0",
                                    7 * sizeof(unsigned short), 0, &message_atom ))
                horizon_server_create_window_locked( 0, 0, message_atom, 0, 0,
                                                     HORIZON_NTUSER_DPI_PER_MONITOR_AWARE,
                                                     0, 0, 0, 0, &window );
        }
        reply.top_window = desktop->desktop_top_window;
        reply.msg_window = desktop->desktop_msg_window;
    }
    pthread_mutex_unlock( &horizon_server_objects_mutex );
    horizon_trace( "[HZUSER] get_desktop_window pid=%u tid=%u -> top=%08x msg=%08x err=%08x\n",
                   connection->pid, connection->tid, reply.top_window, reply.msg_window,
                   reply.__header.error );
    return horizon_server_write_reply( connection->reply_fd, &reply, sizeof(reply), NULL, 0 );
}

/* A program that cannot open one of its own files usually says so in its own
 * words -- Halo reports that one of its files is missing or corrupted -- and
 * never says which, so the log names the ones it asked for and did not get,
 * with how it asked and what Horizon's open() said: The Sims 2 opens each of
 * its packages to read, then to write only to see whether it may, and
 * Horizon refused one of those as an invalid argument.
 * The loader probes for a DLL in every directory of its search path, so the
 * ones below the Wine tree are its search and not a program's own file. */
static void horizon_report_missing_file( const char *path, unsigned int status,
                                         const struct create_file_request *request, int error )
{
    static LONG reported;
    char message[448];

    if (strstr( path, "/windows/" ) || strstr( path, "/Windows/" )) return;
    if (__atomic_add_fetch( &reported, 1, __ATOMIC_RELAXED ) > 64) return;
    snprintf( message, sizeof(message), "[FS] %s could not be opened: status %08x "
              "(access %08x, sharing %x, disposition %d, options %08x, errno %d)",
              path, status, request->access, request->sharing, request->create, request->options, error );
    wine_nx_runtime_trace( message );
}

static int horizon_server_handle_create_file( struct horizon_server_connection *connection,
                                              const unsigned char *message,
                                              const unsigned char *data, unsigned int data_size )
{
    const struct create_file_request *request = (const void *)message;
    struct create_file_reply reply;
    struct horizon_server_handle_entry *entry = NULL;
    char *filename = NULL;
    char *stored_name = NULL;
    unsigned int attr_size;
    unsigned int filename_size;
    int flags;
    int is_dir = 0;
    int fd = -1;
    int open_error = 0;

    memset( &reply, 0, sizeof(reply) );
    /* DELETE_ON_CLOSE requires DELETE access, not merely a writable fd. */
    if ((request->options & 0x00001000u) &&
        !(horizon_file_map_access( request->access ) & 0x00010000u))
        reply.__header.error = HORIZON_STATUS_ACCESS_DENIED;
    else reply.__header.error = horizon_server_object_attributes_size( data, data_size, &attr_size );
    if (!reply.__header.error)
    {
        filename_size = data_size - attr_size;
        if (!filename_size) reply.__header.error = HORIZON_STATUS_INVALID_PARAMETER;
        else if (!(filename = malloc( filename_size + 1 ))) reply.__header.error = HORIZON_STATUS_NO_MEMORY;
        else
        {
            memcpy( filename, data + attr_size, filename_size );
            filename[filename_size] = 0;
            {
                extern int wine_nx_directx10_enabled __attribute__((weak));
                if (&wine_nx_directx10_enabled && !wine_nx_directx10_enabled)
                {
                    const char *base = strrchr( filename, '/' );
                    base = base ? base + 1 : filename;
                    if (!strcasecmp( base, "d3d10.dll" ) ||
                        !strcasecmp( base, "d3d10_1.dll" ) ||
                        !strcasecmp( base, "d3d10core.dll" ))
                        reply.__header.error = HORIZON_STATUS_OBJECT_NAME_NOT_FOUND;
                }
            }
            if (!reply.__header.error)
            {
                reply.__header.error = horizon_server_file_open_flags( request, &flags );
                is_dir = !!(request->options & HORIZON_FILE_DIRECTORY_FILE);
                if (is_dir && (request->options & HORIZON_FILE_NON_DIRECTORY_FILE))
                    reply.__header.error = HORIZON_STATUS_INVALID_PARAMETER;
            }
        }
    }

    if (!reply.__header.error && is_dir)
    {
        DIR *dir;

        /* CreateDirectoryW: create first, as wineserver's open_fd does. An
         * existing directory is fine unless the disposition was FILE_CREATE. */
        if ((flags & O_CREAT) && mkdir( filename, 0777 ) == -1 && (errno != EEXIST || (flags & O_EXCL)))
            reply.__header.error = horizon_server_errno_status( errno );
        else if (!(dir = opendir( filename ))) reply.__header.error = horizon_server_errno_status( errno );
        else
        {
            closedir( dir );
            if (!(stored_name = strdup( filename ))) reply.__header.error = HORIZON_STATUS_NO_MEMORY;
        }
    }
    else if (!reply.__header.error)
    {
        /* Windows refuses what the handles already open on the file do not
         * share, before the file system is asked. */
        unsigned int existing_access = 0, existing_sharing = 7;
        const struct horizon_server_handle_entry *other;

        pthread_mutex_lock( &horizon_server_objects_mutex );
        for (other = horizon_server_handles; other; other = other->next)
        {
            const struct horizon_server_object *object = other->object;

            if (object->type != HORIZON_SERVER_OBJECT_FILE || !object->file_shared || object->file_fd == -1 ||
                !object->file_name || !horizon_unix_path_equal( object->file_name, filename ))
                continue;
            existing_access |= object->file_access;
            existing_sharing &= object->file_sharing;
        }
        pthread_mutex_unlock( &horizon_server_objects_mutex );
        if (horizon_file_sharing_violation( existing_access, existing_sharing,
                                            horizon_file_map_access( request->access ), request->sharing ))
            reply.__header.error = HORIZON_STATUS_SHARING_VIOLATION;
    }
    if (!reply.__header.error && !is_dir)
    {
        fd = open( filename, flags, 0666 );
        if (fd == -1)
        {
            int open_errno = errno;
            DIR *dir;

            open_error = open_errno;
            /* libnx cannot open() a directory, but NT opens an existing one
             * without FILE_DIRECTORY_FILE (CreateFileW with backup semantics). */
            if (open_errno != EEXIST && (dir = opendir( filename )))
            {
                closedir( dir );
                if (!(reply.__header.error = horizon_directory_open_status( request->options, flags )))
                {
                    is_dir = 1;
                    if (!(stored_name = strdup( filename ))) reply.__header.error = HORIZON_STATUS_NO_MEMORY;
                }
            }
            /* The SD card refuses to open a file for writing while it is
             * open (FS result 0xe02, EIO in libnx), where Windows might share. */
            else if (open_errno == EIO && fsdevGetLastResult() == 0xe02)
                reply.__header.error = HORIZON_STATUS_SHARING_VIOLATION;
            else reply.__header.error = horizon_server_errno_status( open_errno );
        }
        else if (!(stored_name = strdup( filename ))) reply.__header.error = HORIZON_STATUS_NO_MEMORY;
    }

    if (!reply.__header.error)
    {
        pthread_mutex_lock( &horizon_server_objects_mutex );
        if ((entry = horizon_server_create_handle_locked( HORIZON_SERVER_OBJECT_FILE )))
        {
            entry->object->file_fd = fd;
            entry->object->file_name = stored_name;
            entry->object->file_access = horizon_file_map_access( request->access );
            entry->object->file_options = request->options;
            entry->object->file_is_dir = is_dir;
            entry->object->file_sharing = request->sharing;
            entry->object->file_shared = !is_dir;
            reply.handle = entry->handle;
            stored_name = NULL;
            fd = -1;
        }
        else reply.__header.error = HORIZON_STATUS_NO_MEMORY;
        pthread_mutex_unlock( &horizon_server_objects_mutex );
    }

    if (fd != -1) close( fd );
    if (reply.__header.error && filename)
        horizon_report_missing_file( filename, reply.__header.error, request, open_error );
    if (is_dir)
        horizon_trace( "[HZDIR] create path=%s handle=%08x err=%08x\n",
                       filename ? filename : "<null>", reply.handle, reply.__header.error );
    free( stored_name );
    free( filename );
    return horizon_server_write_reply( connection->reply_fd, &reply, sizeof(reply), NULL, 0 );
}

/* SetEndOfFile: extractors pre-size their output files this way. libnx maps
 * ftruncate to fsFileSetSize, which grows as well as shrinks, so wineserver's
 * write-a-byte-then-truncate growth path is not needed. */
static int horizon_server_handle_set_fd_eof_info( struct horizon_server_connection *connection,
                                                  const unsigned char *message )
{
    const struct set_fd_eof_info_request *request = (const void *)message;
    struct horizon_server_handle_entry *entry;
    unsigned int status = HORIZON_STATUS_SUCCESS;

    pthread_mutex_lock( &horizon_server_objects_mutex );
    entry = horizon_server_find_handle_locked( request->handle );
    if (!entry) status = HORIZON_STATUS_INVALID_HANDLE;
    else if (entry->object->type != HORIZON_SERVER_OBJECT_FILE) status = HORIZON_STATUS_OBJECT_TYPE_MISMATCH;
    else if (entry->object->file_is_dir) status = HORIZON_STATUS_FILE_IS_A_DIRECTORY;
    else if (entry->object->file_fd == -1) status = HORIZON_STATUS_INVALID_HANDLE;
    else if (request->eof > 0x7fffffffffffffffull) status = HORIZON_STATUS_INVALID_PARAMETER;
    else if (ftruncate( entry->object->file_fd, (off_t)request->eof ) == -1)
        status = horizon_server_errno_status( errno );
    pthread_mutex_unlock( &horizon_server_objects_mutex );
    return horizon_server_write_status( connection->reply_fd, status );
}

/* Only an empty directory can be marked for deletion. */
static int horizon_server_dir_is_empty( const char *path )
{
    struct dirent *de;
    DIR *dir;
    int empty = 1;

    if (!(dir = opendir( path ))) return -1;
    while ((de = readdir( dir )))
    {
        if (strcmp( de->d_name, "." ) && strcmp( de->d_name, ".." ))
        {
            empty = 0;
            break;
        }
    }
    closedir( dir );
    return empty;
}

/* FileDispositionInformation(Ex), e.g. SetFileInformationByHandle(FileDispositionInfo):
 * the file is removed when the object's last handle closes, like DELETE_ON_CLOSE. */
static int horizon_server_handle_set_fd_disp_info( struct horizon_server_connection *connection,
                                                   const unsigned char *message )
{
    const struct set_fd_disp_info_request *request = (const void *)message;
    struct horizon_server_handle_entry *entry;
    struct horizon_server_object *object = NULL;
    unsigned int status = HORIZON_STATUS_SUCCESS;

    pthread_mutex_lock( &horizon_server_objects_mutex );
    if (!(entry = horizon_server_find_handle_locked( request->handle ))) status = HORIZON_STATUS_INVALID_HANDLE;
    else if (entry->object->type != HORIZON_SERVER_OBJECT_FILE || !entry->object->file_name)
        status = HORIZON_STATUS_OBJECT_TYPE_MISMATCH;
    else if (!((object = entry->object)->file_access & 0x00010000u)) status = HORIZON_STATUS_ACCESS_DENIED;
    else if ((request->flags & 0x00000001u) && object->file_is_dir)
    {
        switch (horizon_server_dir_is_empty( object->file_name ))
        {
        case -1: status = horizon_server_errno_status( errno ); break;
        case 0: status = HORIZON_STATUS_DIRECTORY_NOT_EMPTY; break;
        }
    }
    if (!status) object->file_delete = horizon_disposition_update( &object->file_options, request->flags );
    pthread_mutex_unlock( &horizon_server_objects_mutex );
    return horizon_server_write_status( connection->reply_fd, status );
}

/* The SD card refuses to rename a file that is open (FS result 0xe02, EIO in libnx). */
static unsigned int horizon_server_rename_errno_status( int error )
{
    if (error == EIO && fsdevGetLastResult() == 0xe02) return HORIZON_STATUS_SHARING_VIOLATION;
    return horizon_server_errno_status( error );
}

/* FileRenameInformation: MoveFileExW, and 7-Zip replacing an archive with its
 * temporary copy. The client resolved the target's unix name. Horizon cannot
 * rename an open file, so this handle's descriptor is released for the rename
 * and reopened under the new name; another open handle makes it fail. */
static int horizon_server_handle_set_fd_name_info( struct horizon_server_connection *connection,
                                                   const unsigned char *message,
                                                   const unsigned char *data, unsigned int data_size )
{
    const struct set_fd_name_info_request *request = (const void *)message;
    enum horizon_rename_action action = HORIZON_RENAME_MOVE;
    struct horizon_server_handle_entry *entry;
    struct horizon_server_object *object = NULL;
    unsigned int status = HORIZON_STATUS_SUCCESS, name_size = 0;
    char *target = NULL, *joined, *new_name;
    struct stat st;

    if (request->namelen > data_size) status = HORIZON_STATUS_INVALID_PARAMETER;
    else if (!(name_size = data_size - request->namelen)) status = HORIZON_STATUS_OBJECT_PATH_SYNTAX_BAD;
    else if (request->link) status = HORIZON_STATUS_NOT_SUPPORTED; /* FAT has no hard links */
    else if (!(target = malloc( name_size + 1 ))) status = HORIZON_STATUS_NO_MEMORY;
    else
    {
        memcpy( target, data + request->namelen, name_size );
        target[name_size] = 0;
    }

    pthread_mutex_lock( &horizon_server_objects_mutex );
    if (!status)
    {
        if (!(entry = horizon_server_find_handle_locked( request->handle ))) status = HORIZON_STATUS_INVALID_HANDLE;
        else if (entry->object->type != HORIZON_SERVER_OBJECT_FILE || !entry->object->file_name)
            status = HORIZON_STATUS_OBJECT_TYPE_MISMATCH;
        else object = entry->object;
    }
    /* A name relative to a root directory handle. */
    if (!status && request->rootdir && !strchr( target, ':' ))
    {
        if (!(entry = horizon_server_find_handle_locked( request->rootdir )) ||
            entry->object->type != HORIZON_SERVER_OBJECT_FILE || !entry->object->file_is_dir ||
            !entry->object->file_name)
            status = HORIZON_STATUS_INVALID_HANDLE;
        else if (!(joined = horizon_dir_entry_path( entry->object->file_name, target )))
            status = HORIZON_STATUS_NO_MEMORY;
        else
        {
            free( target );
            target = joined;
        }
    }
    if (!status)
    {
        int exists = 0, target_is_dir = 0, target_open = 0;

        for (entry = horizon_server_handles; entry && !status; entry = entry->next)
        {
            const struct horizon_server_object *other = entry->object;

            if (other == object || other->type != HORIZON_SERVER_OBJECT_FILE ||
                !other->file_name || other->file_fd == -1)
                continue;
            if (horizon_unix_path_equal( other->file_name, object->file_name ))
                status = HORIZON_STATUS_SHARING_VIOLATION;
            else if (horizon_unix_path_equal( other->file_name, target ))
                target_open = 1;
        }
        if (!status)
        {
            if (!stat( target, &st ))
            {
                exists = 1;
                target_is_dir = S_ISDIR( st.st_mode );
            }
            else if (errno == EIO) exists = target_open = 1; /* open for writing somewhere */
            status = horizon_rename_check( exists, horizon_unix_path_equal( object->file_name, target ),
                                           target_is_dir, target_open, request->flags, &action );
        }
    }
    if (!status && action != HORIZON_RENAME_NOTHING)
    {
        off_t position = 0;
        int reopen = object->file_fd != -1;

        if (reopen)
        {
            position = lseek( object->file_fd, 0, SEEK_CUR );
            close( object->file_fd );
            object->file_fd = -1;
        }
        if (action == HORIZON_RENAME_REPLACE && unlink( target ) == -1 && errno != ENOENT)
            status = horizon_server_errno_status( errno );
        else if (rename( object->file_name, target ) == -1)
            status = horizon_server_rename_errno_status( errno );
        else if (!(new_name = strdup( target ))) status = HORIZON_STATUS_NO_MEMORY;
        else
        {
            free( object->file_name );
            object->file_name = new_name;
        }
        if (reopen)
        {
            /* The same access without creation flags, at the same position. */
            object->file_fd = open( object->file_name, horizon_file_access_mode( object->file_access ) );
            if (object->file_fd != -1 && position > 0) lseek( object->file_fd, position, SEEK_SET );
        }
    }
    pthread_mutex_unlock( &horizon_server_objects_mutex );
    horizon_trace( "[HZFILE] rename handle=%08x target=%s flags=%x action=%d status=%08x\n",
                   request->handle, target ? target : "<none>", request->flags, (int)action, status );
    free( target );
    return horizon_server_write_status( connection->reply_fd, status );
}

/* Directory listings stat each entry below the directory's unix name. */
static int horizon_server_handle_get_handle_unix_name( struct horizon_server_connection *connection,
                                                       const unsigned char *message )
{
    const struct get_handle_unix_name_request *request = (const void *)message;
    struct get_handle_unix_name_reply reply;
    struct horizon_server_handle_entry *entry;
    char *name = NULL;
    int ret;

    memset( &reply, 0, sizeof(reply) );
    pthread_mutex_lock( &horizon_server_objects_mutex );
    entry = horizon_server_find_handle_locked( request->handle );
    if (!entry) reply.__header.error = HORIZON_STATUS_INVALID_HANDLE;
    else if (entry->object->type != HORIZON_SERVER_OBJECT_FILE || !entry->object->file_name)
        reply.__header.error = HORIZON_STATUS_OBJECT_TYPE_MISMATCH;
    else
    {
        reply.name_len = strlen( entry->object->file_name );
        if (reply.name_len > request->__header.reply_size) reply.__header.error = HORIZON_STATUS_BUFFER_OVERFLOW;
        else if (!(name = strdup( entry->object->file_name ))) reply.__header.error = HORIZON_STATUS_NO_MEMORY;
        else reply.__header.reply_size = reply.name_len;
    }
    pthread_mutex_unlock( &horizon_server_objects_mutex );
    ret = horizon_server_write_reply( connection->reply_fd, &reply, sizeof(reply), name,
                                      name ? reply.name_len : 0 );
    free( name );
    return ret;
}

static int horizon_server_handle_get_handle_fd( struct horizon_server_connection *connection,
                                                const unsigned char *message )
{
    const struct get_handle_fd_request *request = (const void *)message;
    struct get_handle_fd_reply reply;
    struct horizon_server_handle_entry *entry;
    int transfer_error = 0, source_fd = -1;

    memset( &reply, 0, sizeof(reply) );
    pthread_mutex_lock( &horizon_server_objects_mutex );
    entry = horizon_server_find_handle_locked( request->handle );
    if (!entry) reply.__header.error = HORIZON_STATUS_INVALID_HANDLE;
    else if ((entry->object->type != HORIZON_SERVER_OBJECT_FILE &&
              entry->object->type != HORIZON_SERVER_OBJECT_MAPPING &&
              entry->object->type != HORIZON_SERVER_OBJECT_SOCK &&
              entry->object->type != HORIZON_SERVER_OBJECT_NAMED_PIPE) ||
             entry->object->file_fd == -1)
    {
        if (entry->object->type == HORIZON_SERVER_OBJECT_FILE && entry->object->file_is_dir)
            reply.__header.error = HORIZON_STATUS_BAD_DEVICE_TYPE;
        else
            reply.__header.error = HORIZON_STATUS_OBJECT_TYPE_MISMATCH;
    }
    else if (entry->object->type == HORIZON_SERVER_OBJECT_SOCK)
    {
        reply.type = HORIZON_FD_TYPE_SOCKET;
        reply.cacheable = 1;
        reply.access = FILE_READ_DATA | FILE_WRITE_DATA | FILE_APPEND_DATA;
        reply.options = entry->object->file_options;
    }
    else if (entry->object->type == HORIZON_SERVER_OBJECT_NAMED_PIPE)
    {
        reply.type = HORIZON_FD_TYPE_CHAR;
        reply.cacheable = 1;
        reply.access = entry->object->file_access;
        reply.options = entry->object->file_options;
    }
    else
    {
        reply.type = HORIZON_FD_TYPE_FILE;
        reply.cacheable = 0;
        reply.access = entry->object->file_access;
        reply.options = entry->object->file_options;
    }
    if (!reply.__header.error)
    {
        source_fd = entry->object->file_fd;
        transfer_error = horizon_fd_queue_try_dup( &horizon_server_to_client_fds, source_fd, request->handle, NULL );
        if (transfer_error)
        {
            /* Never cache transient descriptor exhaustion as a bad handle. */
            reply.cacheable = 0;
            reply.__header.error = transfer_error == EBADF ? HORIZON_STATUS_INVALID_HANDLE :
                                 horizon_server_errno_status( transfer_error );
        }
    }
    pthread_mutex_unlock( &horizon_server_objects_mutex );
    if (transfer_error)
        horizon_trace( "[FD] transfer failed handle=%x fd=%d errno=%d status=%x",
                       request->handle, source_fd, transfer_error, reply.__header.error );
    return horizon_server_write_reply( connection->reply_fd, &reply, sizeof(reply), NULL, 0 );
}

static char horizon_server_ascii_lower( char ch )
{
    return (ch >= 'A' && ch <= 'Z') ? ch + 'a' - 'A' : ch;
}

static int horizon_server_wildcard_match_tail( const char *mask, const char *name )
{
    while (*mask)
    {
        if (*mask == '*' || *mask == '<')
        {
            while (*mask == '*' || *mask == '<') mask++;
            if (!*mask) return 1;
            while (*name)
            {
                if (horizon_server_wildcard_match_tail( mask, name )) return 1;
                name++;
            }
            return horizon_server_wildcard_match_tail( mask, name );
        }
        if (*mask == '?' || *mask == '>' || *mask == '"')
        {
            if (!*name) return 0;
            mask++;
            name++;
            continue;
        }
        if (horizon_server_ascii_lower( *mask ) != horizon_server_ascii_lower( *name )) return 0;
        mask++;
        name++;
    }
    return !*name;
}

static int horizon_server_wildcard_match( const char *mask, const char *name )
{
    if (!mask || !mask[0]) return 1;
    if (!strcmp( mask, "*" ) || !strcmp( mask, "*.*" )) return 1;
    return horizon_server_wildcard_match_tail( mask, name );
}

static char *horizon_server_dir_mask_from_utf16( const unsigned char *data, unsigned int data_size )
{
    unsigned int i, len = data_size / sizeof(unsigned short);
    char *mask;

    if (!data_size) return NULL;
    if (data_size & 1) return NULL;
    if (!(mask = malloc( len + 1 ))) return NULL;
    for (i = 0; i < len; i++)
    {
        unsigned int ch = data[i * 2] | (data[i * 2 + 1] << 8);
        mask[i] = ch < 0x80 ? ch : '?';
    }
    mask[len] = 0;
    return mask;
}

/* A card is formatted FAT, which has nowhere to keep a file's resource fork, so
 * macOS writes the fork of FILE to a second file named ._FILE beside it. That is
 * AppleDouble, and it is the same thing NTFS keeps in an alternate data stream,
 * which no directory listing shows. Nothing on the Windows side of the card can
 * read one, and a program that loads everything in a directory finds four
 * kilobytes of Apple metadata where a DLL should be: Halo asks for every DLL in
 * its Controls directory, loads ._CONTROLS.DLL, is told the image is invalid,
 * and reports that one of its own files is missing or corrupted. A fork is
 * listed only once the file it belongs to is gone, when it is a file of its own
 * that the owner may want to delete. */
static int horizon_dir_entry_is_resource_fork( const char *dir, const char *name )
{
    struct stat st;
    char *path;
    int fork;

    if (name[0] != '.' || name[1] != '_' || !name[2]) return 0;
    if (!(path = horizon_dir_entry_path( dir, name + 2 ))) return 0;
    fork = !stat( path, &st );
    free( path );
    return fork;
}

static void horizon_report_resource_fork( const char *dir, const char *name )
{
    static int reported;
    char message[384];

    if (reported) return;
    reported = 1;
    snprintf( message, sizeof(message), "[FS] %s/%s is a macOS resource fork, kept out of the listing", dir, name );
    wine_nx_runtime_trace( message );
}

static int horizon_server_handle_query_directory_file( struct horizon_server_connection *connection,
                                                       const unsigned char *message,
                                                       const unsigned char *data, unsigned int data_size )
{
    const struct query_directory_file_request *request = (const void *)message;
    struct query_directory_file_reply reply;
    struct horizon_server_handle_entry *entry;
    struct horizon_server_object *object = NULL;
    struct directory_file_entry dir_entry;
    unsigned int entry_size = 0, name_len = 0;
    unsigned char *out = NULL;
    unsigned int out_size = 0;
    char trace_name[256] = "<none>";
    char trace_mask[128] = "<all>";
    unsigned int trace_index = 0;
    char *new_mask = NULL;
    DIR *dir = NULL;
    unsigned int raw_index = 0;
    int mask_changed = 0;
    int ret;

    memset( &reply, 0, sizeof(reply) );

    if (data_size)
    {
        if (data_size & 1) reply.__header.error = HORIZON_STATUS_INVALID_PARAMETER;
        else if (!(new_mask = horizon_server_dir_mask_from_utf16( data, data_size )))
            reply.__header.error = HORIZON_STATUS_NO_MEMORY;
        else mask_changed = 1;
    }
    else if (request->restart_scan) mask_changed = 1;

    pthread_mutex_lock( &horizon_server_objects_mutex );
    if (!reply.__header.error)
    {
        entry = horizon_server_find_handle_locked( request->handle );
        if (!entry) reply.__header.error = HORIZON_STATUS_INVALID_HANDLE;
        else if (entry->object->type != HORIZON_SERVER_OBJECT_FILE || !entry->object->file_is_dir)
            reply.__header.error = HORIZON_STATUS_OBJECT_TYPE_MISMATCH;
        else if (!entry->object->file_name) reply.__header.error = HORIZON_STATUS_INVALID_HANDLE;
        else object = entry->object;
    }

    if (!reply.__header.error)
    {
        if (request->restart_scan) object->dir_enum_index = 0;
        if (mask_changed)
        {
            free( object->dir_mask );
            object->dir_mask = new_mask;
            new_mask = NULL;
        }

#ifdef __SWITCH2__
        if (request->restart_scan) horizon_close_cursor( object );
        if ((dir = object->dir_cursor)) raw_index = object->dir_enum_index;
        else
#endif
        if (!(dir = opendir( object->file_name ))) reply.__header.error = horizon_server_errno_status( errno );
    }

    while (!reply.__header.error)
    {
        const char *name = NULL;
        struct dirent *de = NULL;

        if (raw_index == 0) name = ".";
        else if (raw_index == 1) name = "..";
        else
        {
            while ((de = readdir( dir )))
            {
                if (!strcmp( de->d_name, "." ) || !strcmp( de->d_name, ".." )) continue;
                if (horizon_dir_entry_is_resource_fork( object->file_name, de->d_name ))
                {
                    horizon_report_resource_fork( object->file_name, de->d_name );
                    continue;
                }
                name = de->d_name;
                break;
            }
            if (!name)
            {
                reply.__header.error = horizon_dir_scan_end_status( !object->dir_queried );
                break;
            }
        }

        if (raw_index++ < object->dir_enum_index) continue;
        if (!horizon_server_wildcard_match( object->dir_mask, name )) continue;

        name_len = horizon_server_utf16_name_len( name );
        entry_size = (sizeof(dir_entry) + name_len + 3) & ~3;
        reply.total_len = name_len;
        if (entry_size > request->__header.reply_size)
        {
            reply.__header.error = HORIZON_STATUS_INFO_LENGTH_MISMATCH;
            break;
        }
        if (!(out = calloc( 1, entry_size )))
        {
            reply.__header.error = HORIZON_STATUS_NO_MEMORY;
            break;
        }

        dir_entry.name_len = name_len;
        memcpy( out, &dir_entry, sizeof(dir_entry) );
        horizon_server_write_utf16_name( out + sizeof(dir_entry), name );
        reply.__header.reply_size = entry_size;
        out_size = entry_size;
        snprintf( trace_name, sizeof(trace_name), "%s", name );
        object->dir_enum_index = raw_index;
        break;
    }

    if (object)
    {
        object->dir_queried = 1;
        trace_index = object->dir_enum_index;
        if (object->dir_mask) snprintf( trace_mask, sizeof(trace_mask), "%s", object->dir_mask );
    }
#ifdef __SWITCH2__
    if (dir && object)
    {
        /* Only successful replies advance dir_enum_index. On an error,
         * discard the stream so retry starts at the last committed name. */
        if (reply.__header.error && object->dir_cursor)
        {
            horizon_close_cursor( object );
            dir = NULL;
        }
        else if (!reply.__header.error && (object->dir_cursor || horizon_open_cursors < 12))
        {
            if (!object->dir_cursor) ++horizon_open_cursors;
            object->dir_cursor = dir;
            dir = NULL;
        }
    }
#endif
    if (dir) closedir( dir );
    pthread_mutex_unlock( &horizon_server_objects_mutex );
    horizon_trace( "[HZDIR] query handle=%08x restart=%u mask=%s name=%s idx=%u err=%08x\n",
                   request->handle, request->restart_scan, trace_mask, trace_name,
                   trace_index, reply.__header.error );
    free( new_mask );

    ret = horizon_server_write_reply( connection->reply_fd, &reply, sizeof(reply), out, out_size );
    free( out );
    return ret;
}

/***********************************************************************
 * Thread bridge: thread objects and their lifecycle
 *
 * NtCreateThreadEx queues the new thread's request pipe fd, then sends
 * new_thread.  We adopt the fd as a new server connection served by its own
 * pthread and return a handle to a thread object that the connection also
 * references.  The object becomes signaled when that connection sees the
 * request pipe close, which exit_thread does after the thread has finished
 * all Windows code (LdrShutdownThread, TLS callbacks, stack frames).
 * CREATE_SUSPENDED holds init_thread at a start gate until resume_thread.
 * Running ARM64EC threads stop at a Box64 or server-wait safe point.
 * Terminating another thread remains unsupported.
 */

static void *horizon_server_thread( void *param );

#ifndef HORIZON_STANDALONE_SYNTAX
static void horizon_server_set_suspend_doorbell_locked( struct horizon_server_object *object, int value )
{
    TEB *teb = (TEB *)(ULONG_PTR)object->thread.teb;
    CHPE_V2_CPU_AREA_INFO *area;

    if (!teb || !(area = teb->ChpeV2CpuAreaInfo) || !area->SuspendDoorbell) return;
    __atomic_store_n( area->SuspendDoorbell, value, __ATOMIC_RELEASE );
}

#ifdef __SWITCH2__
/* The server can ring a worker's doorbell until its pipe closes, even
 * after the CPU module has begun tearing down its translation state. */
NTSTATUS horizon_retire_fex_area( ULONG_PTR expected, BOOL wow64 )
{
    struct thread_data *data = get_thread_data();
    TEB *teb = data ? data->teb : NULL;
    CHPE_V2_CPU_AREA_INFO *area;
    NTSTATUS status = STATUS_INVALID_PARAMETER;

    pthread_mutex_lock( &horizon_server_objects_mutex );
    if (teb && (area = teb->ChpeV2CpuAreaInfo) && (ULONG_PTR)area == expected &&
        (!!area->ContextAmd64 != !!wow64))
    {
        area->SuspendDoorbell = NULL;
        /* The WoW64 frontend owns its CPU area. The native EC one
         * belongs to Wine and is still used by the syscall return. */
        if (wow64) teb->ChpeV2CpuAreaInfo = NULL;
        status = STATUS_SUCCESS;
    }
    pthread_mutex_unlock( &horizon_server_objects_mutex );
    return status;
}
#endif
#endif

/* A client thread and its connection thread take turns, so they share a core:
 * requests and replies hand over without waking another core, and connection
 * threads stop crowding the process's default core. */
static void horizon_server_follow_client( struct horizon_server_connection *connection )
{
    unsigned int mask;

    if (!connection->request_pipe) return;
    mask = __atomic_load_n( &connection->request_pipe->client_cores, __ATOMIC_RELAXED );
    if (!mask || mask == connection->core_mask) return;
    connection->core_mask = mask;
    /* Above the cores is the one the client prefers, when it may use several:
     * following the lowest of a wide mask put every connection on core 0. */
    {
        unsigned int cores = mask & 0xff, preferred = mask >> 8;

        if (!cores) return;
        svcSetThreadCoreMask( CUR_THREAD_HANDLE, preferred && (cores & (1u << (preferred - 1)))
                              ? (s32)(preferred - 1) : lowest_set_core( cores ), cores );
    }
}

static LONG horizon_server_next_tid = 4;

static int horizon_server_handle_new_thread( struct horizon_server_connection *connection,
                                             const unsigned char *message )
{
    const struct new_thread_request *request = (const void *)message;
    struct new_thread_reply reply;
    struct horizon_server_connection *thread_connection = NULL;
    struct horizon_server_handle_entry *entry = NULL;
    struct horizon_server_object *object = NULL;
    unsigned int fd_handle;
    pthread_t thread;
    int request_fd = horizon_server_take_client_fd( &fd_handle );

    /* Connection threads are joined here and when another connection ends. */
    horizon_zombie_reap( &horizon_server_zombies );
    memset( &reply, 0, sizeof(reply) );

    if (!(thread_connection = calloc( 1, sizeof(*thread_connection) )))
    {
        close( request_fd );
        reply.__header.error = HORIZON_STATUS_NO_MEMORY;
        return horizon_server_write_reply( connection->reply_fd, &reply, sizeof(reply), NULL, 0 );
    }
    thread_connection->request_fd = request_fd;
    thread_connection->reply_fd = -1;
    thread_connection->wait_fd = -1;
    thread_connection->pid = connection->pid;
    thread_connection->owner = connection->owner;
    thread_connection->tid = __sync_add_and_fetch( &horizon_server_next_tid, 4 );

    pthread_mutex_lock( &horizon_server_objects_mutex );
    if ((object = horizon_server_alloc_thread_locked( thread_connection->tid, connection->pid )) &&
        (entry = horizon_server_create_handle_for_object_locked( object )))
    {
        object->thread.suspend = (request->flags & HORIZON_THREAD_CREATE_SUSPENDED) ? 1 : 0;
        object->thread.is_system = request->is_system;
        entry->access = horizon_thread_map_access( request->access );
        thread_connection->thread = object;
        reply.handle = entry->handle;
        __atomic_add_fetch( &horizon_lifecycle.connections, 1, __ATOMIC_RELAXED );
    }
    else if (object)
    {
        horizon_server_running_threads--;
        release_object( object );
        object = NULL;
    }
    pthread_mutex_unlock( &horizon_server_objects_mutex );

    if (!object)
    {
        close( request_fd );
        free( thread_connection );
        reply.__header.error = HORIZON_STATUS_NO_MEMORY;
        return horizon_server_write_reply( connection->reply_fd, &reply, sizeof(reply), NULL, 0 );
    }

    if ((errno = pthread_create( &thread, NULL, horizon_server_thread, thread_connection )))
    {
        pthread_mutex_lock( &horizon_server_objects_mutex );
        horizon_server_end_thread_locked( thread_connection );
        __atomic_sub_fetch( &horizon_lifecycle.connections, 1, __ATOMIC_RELAXED );
        pthread_mutex_unlock( &horizon_server_objects_mutex );
        horizon_server_close_object_handle( reply.handle );
        close( request_fd );
        free( thread_connection );
        reply.handle = 0;
        reply.__header.error = HORIZON_STATUS_NO_MEMORY;
        return horizon_server_write_reply( connection->reply_fd, &reply, sizeof(reply), NULL, 0 );
    }
    /* No pthread_detach: libnx returns ENOSYS. The connection thread queues
     * itself on horizon_server_zombies when it ends. */

    reply.tid = thread_connection->tid;
    return horizon_server_write_reply( connection->reply_fd, &reply, sizeof(reply), NULL, 0 );
}

static int horizon_server_handle_resume_thread( struct horizon_server_connection *connection,
                                                const unsigned char *message )
{
    const struct resume_thread_request *request = (const void *)message;
    struct resume_thread_reply reply;
    struct horizon_server_object *object;
    unsigned int status;

    memset( &reply, 0, sizeof(reply) );
    pthread_mutex_lock( &horizon_server_objects_mutex );
    if ((object = horizon_server_get_thread_locked( request->handle, &status )))
    {
        status = horizon_thread_resume( &object->thread, &reply.count );
#ifndef HORIZON_STANDALONE_SYNTAX
        if (!status && reply.count == 1 && object->thread.started && !object->thread.terminated)
        {
            horizon_server_set_suspend_doorbell_locked( object, 0 );
#ifdef __SWITCH2__
            if (!object->context_readers) horizon_suspend_alert_wait( object->thread.tid, 0 );
#endif
        }
#endif
    }
    horizon_server_signal_changed_locked();  /* the start gate */
    pthread_mutex_unlock( &horizon_server_objects_mutex );
    reply.__header.error = status;
    return horizon_server_write_reply( connection->reply_fd, &reply, sizeof(reply), NULL, 0 );
}

#ifdef __SWITCH2__
unsigned int wine_nx_suspend_safe, wine_nx_suspend_fallback, wine_nx_suspend_late;
unsigned int wine_nx_suspend_probes;
#endif

static int horizon_server_handle_suspend_thread( struct horizon_server_connection *connection,
                                                 const unsigned char *message )
{
    const struct suspend_thread_request *request = (const void *)message;
    struct suspend_thread_reply reply;
    struct horizon_server_object *object;
    unsigned int status;

    memset( &reply, 0, sizeof(reply) );
    pthread_mutex_lock( &horizon_server_objects_mutex );
    if ((object = horizon_server_get_thread_locked( request->handle, &status )))
    {
        status = horizon_thread_suspend( &object->thread, &reply.count );
#ifndef HORIZON_STANDALONE_SYNTAX
        if (!status && object->thread.started && !reply.count)
        {
#ifdef __SWITCH2__
            horizon_suspend_alert_wait( object->thread.tid, 1 );
            if (object != connection->thread && !object->thread.is_system && is_arm64ec() && horizon_uses_fex())
            {
                /* Give waits and syscall returns one server slice to publish
                 * a context before interrupting a translated block. */
                extern void nx_native_worker( unsigned int, const char *, uintptr_t ) __attribute__((weak));
                static unsigned long long last_request;
                const unsigned long long budget = HORIZON_SERVER_WAIT_SLICE;
                unsigned long long start = horizon_interrupt_time();

                if (nx_native_worker && (!last_request || start - last_request >= 50000000ULL))
                    nx_native_worker( object->thread.tid, "FEX suspend group", 0 );
                last_request = start;
                grab_object( object ); /* sleeping drops the object lock */
                /* Other suspend requests can overlap while we sleep. */
                __atomic_add_fetch( &wine_nx_suspend_probes, 1, __ATOMIC_RELEASE );
                horizon_server_signal_changed_locked();
                while (object->thread.suspend && !object->thread.terminated && !object->thread_context_valid)
                {
                    unsigned long long elapsed = horizon_interrupt_time() - start;
                    if (elapsed >= budget) break;
                    horizon_server_sleep_locked( budget - elapsed );
                }
                __atomic_sub_fetch( &wine_nx_suspend_probes, 1, __ATOMIC_RELEASE );
                if (object->thread.suspend && !object->thread.terminated)
                {
                    if (object->thread_context_valid)
                    {
                        __atomic_add_fetch( &wine_nx_suspend_safe, 1, __ATOMIC_RELAXED );
                        if (horizon_interrupt_time() - start >= 10000) /* previous 1 ms deadline */
                            __atomic_add_fetch( &wine_nx_suspend_late, 1, __ATOMIC_RELAXED );
                    }
                    else
                    {
                        __atomic_add_fetch( &wine_nx_suspend_fallback, 1, __ATOMIC_RELAXED );
                        if (nx_native_worker) nx_native_worker( object->thread.tid, "FEX suspend interrupt", 0 );
                        horizon_server_set_suspend_doorbell_locked( object, 1 );
                    }
                }
                release_object( object );
            }
            else
#endif
                horizon_server_set_suspend_doorbell_locked( object, 1 );
        }
#endif
    }
    if (!status) horizon_server_signal_changed_locked();
    pthread_mutex_unlock( &horizon_server_objects_mutex );
    reply.__header.error = status;
    return horizon_server_write_reply( connection->reply_fd, &reply, sizeof(reply), NULL, 0 );
}

#ifndef HORIZON_STANDALONE_SYNTAX
#include "wine_server_context.inc"

static unsigned int horizon_server_wait_thread_context_locked( struct horizon_server_object *object )
{
    unsigned long long start = horizon_interrupt_time();
    /* Suspension is cooperative here. A target that never reaches a safe
     * point must fail explicitly instead of parking the requesting thread
     * forever. No unpaused or invented register state is returned. */
    while (!object->thread_context_valid && object->thread.suspend && !object->thread.terminated)
    {
        if (horizon_interrupt_time() - start >= 20000000ULL) return HORIZON_STATUS_NOT_SUPPORTED;
        horizon_server_sleep_locked( HORIZON_SERVER_WAIT_SLICE );
        horizon_server_quit_check_locked();
    }
    if (object->thread.terminated) return HORIZON_STATUS_ACCESS_DENIED;
    if (!object->thread.suspend) return HORIZON_STATUS_UNSUCCESSFUL;
    return HORIZON_STATUS_SUCCESS;
}

#ifdef __SWITCH2__
/* Wine's get_thread_context stops a running peer without changing its
 * SuspendThread count. Here, ask the next server_select to hold its real
 * register snapshot while readers copy it. Wake address waits too, without
 * sending a guest alert or interrupting translated code mid-instruction. */
static unsigned int horizon_request_live_context_locked( struct horizon_server_object *object )
{
    unsigned long long start = horizon_interrupt_time();

    if (!object->context_readers++)
    {
        horizon_suspend_alert_wait( object->thread.tid, 1 );
        horizon_server_signal_changed_locked();
    }
    while (!object->thread_context_valid && !object->thread.terminated)
    {
        unsigned long long elapsed = horizon_interrupt_time() - start;
        /* Bound a non-cooperating peer to one wait slice. Don't park for
         * manual quit here, as the reader still owns a temporary stop. */
        if (elapsed >= HORIZON_SERVER_WAIT_SLICE) break;
        horizon_server_sleep_locked( HORIZON_SERVER_WAIT_SLICE - elapsed );
    }
    if (object->thread.terminated) return HORIZON_STATUS_ACCESS_DENIED;
    return object->thread_context_valid ? HORIZON_STATUS_SUCCESS : HORIZON_STATUS_NOT_SUPPORTED;
}
#endif

static int horizon_server_handle_get_thread_context( struct horizon_server_connection *connection,
                                                     const unsigned char *message )
{
    const struct get_thread_context_request *request = (const void *)message;
    struct get_thread_context_reply reply;
    struct horizon_server_object *object;
    struct context_data contexts[2];
    unsigned int status, size = 0, started = 0, snapshots = 0, machine0 = 0, machine1 = 0;
    unsigned int valid = 0, suspended = 0, tid = 0, system = 0;
    int live = 0;

    if (request->__header.reply_size < sizeof(contexts) ||
        (request->machine != HORIZON_IMAGE_FILE_MACHINE_ARM64 && request->machine != horizon_process_machine))
        return horizon_server_write_status( connection->reply_fd, HORIZON_STATUS_INVALID_PARAMETER );
    memset( &reply, 0, sizeof(reply) );
    pthread_mutex_lock( &horizon_server_objects_mutex );
    if ((object = horizon_server_get_thread_locked( request->handle, &status )))
    {
        grab_object( object ); /* sleep releases the lock; retain the target meanwhile */
        if (object == connection->thread) reply.self = 1;
#ifdef __SWITCH2__
        else if (!object->thread.suspend && (!object->thread.started || object->thread.terminated || object->thread.is_system))
            status = HORIZON_STATUS_ACCESS_DENIED;
#else
        else if (!object->thread.suspend) status = HORIZON_STATUS_INVALID_PARAMETER;
#endif
        else if (!object->thread.started && !horizon_thread_start_context( &object->thread ))
            status = HORIZON_STATUS_NOT_SUPPORTED;
        else
        {
#ifdef __SWITCH2__
            if ((live = !object->thread.suspend)) status = horizon_request_live_context_locked( object );
            else
#endif
                status = horizon_server_wait_thread_context_locked( object );
            if (!status)
            {
                struct context_data *regs = object->thread_contexts;
                if (!object->thread_context_count || regs[0].machine != HORIZON_IMAGE_FILE_MACHINE_ARM64 ||
                    (request->machine != HORIZON_IMAGE_FILE_MACHINE_ARM64 &&
                     (object->thread_context_count < 2 || regs[1].machine != request->machine)))
                    status = HORIZON_STATUS_NOT_SUPPORTED;
                else size = horizon_read_context( request, regs, contexts );
            }
        }
        started = object->thread.started;
        valid = object->thread_context_valid;
        suspended = object->thread.suspend;
        tid = object->thread.tid;
        system = object->thread.is_system;
        snapshots = object->thread_context_count;
        if (!object->thread.terminated && object->thread_contexts && snapshots)
            machine0 = object->thread_contexts[0].machine;
        if (!object->thread.terminated && object->thread_contexts && snapshots > 1)
            machine1 = object->thread_contexts[1].machine;
#ifdef __SWITCH2__
        if (live && !--object->context_readers)
        {
            if (!object->thread.suspend) horizon_suspend_alert_wait( tid, 0 );
            horizon_server_signal_changed_locked();
        }
#endif
        release_object( object );
    }
    pthread_mutex_unlock( &horizon_server_objects_mutex );
    if (live) horizon_trace( "[THREAD CONTEXT] live tid=%u snapshots=%u status=%08x", tid, snapshots, status );
    if (status) horizon_trace( "[WOW64 CONTEXT] server get target=%08x machine=%04x tid=%u system=%u started=%u suspended=%u valid=%u snapshots=%u m0=%04x m1=%04x status=%08x",
                               request->handle, request->machine, tid, system, started, suspended, valid,
                               snapshots, machine0, machine1, status );
    reply.__header.error = status;
    reply.__header.reply_size = size;
    return horizon_server_write_reply( connection->reply_fd, &reply, sizeof(reply), size ? contexts : NULL, size );
}

static int horizon_server_handle_set_thread_context( struct horizon_server_connection *connection,
                                                     const unsigned char *message,
                                                     const unsigned char *data, unsigned int data_size )
{
    const struct set_thread_context_request *request = (const void *)message;
    const struct context_data *contexts = (const void *)data;
    struct set_thread_context_reply reply;
    struct horizon_server_object *object;
    unsigned int status, count;

    memset( &reply, 0, sizeof(reply) );
    count = data_size / sizeof(*contexts);
    if (!count || count > 2 || data_size != count * sizeof(*contexts) ||
        contexts[0].machine != HORIZON_IMAGE_FILE_MACHINE_ARM64 ||
        (count == 2 && contexts[1].machine != horizon_process_machine))
        status = HORIZON_STATUS_INVALID_PARAMETER;
    else
    {
        pthread_mutex_lock( &horizon_server_objects_mutex );
        if ((object = horizon_server_get_thread_locked( request->handle, &status )))
        {
            grab_object( object );
            if (object == connection->thread) reply.self = 1;
            else if (!object->thread.suspend) status = HORIZON_STATUS_INVALID_PARAMETER;
            else if (!object->thread.started && !horizon_thread_start_context( &object->thread ))
                status = HORIZON_STATUS_NOT_SUPPORTED;
            else
            {
                status = horizon_server_wait_thread_context_locked( object );
                if (!status)
                {
                    struct context_data *regs = object->thread_contexts;
                    /* Validate the whole pair before updating either record. */
                    if (object->thread_context_count < count || regs[0].machine != contexts[0].machine ||
                        (count == 2 && regs[1].machine != contexts[1].machine))
                        status = HORIZON_STATUS_NOT_SUPPORTED;
                    else horizon_write_context( request, regs, contexts, count );
                }
            }
            release_object( object );
        }
        pthread_mutex_unlock( &horizon_server_objects_mutex );
    }
    reply.__header.error = status;
    return horizon_server_write_reply( connection->reply_fd, &reply, sizeof(reply), NULL, 0 );
}
#else
static int horizon_server_handle_get_thread_context( struct horizon_server_connection *connection,
                                                     const unsigned char *message )
{
    (void)message;
    return horizon_server_write_status( connection->reply_fd, HORIZON_STATUS_NOT_SUPPORTED );
}

static int horizon_server_handle_set_thread_context( struct horizon_server_connection *connection,
                                                     const unsigned char *message,
                                                     const unsigned char *data, unsigned int data_size )
{
    (void)message;
    (void)data;
    (void)data_size;
    return horizon_server_write_status( connection->reply_fd, HORIZON_STATUS_NOT_SUPPORTED );
}
#endif

static int horizon_server_handle_terminate_thread( struct horizon_server_connection *connection,
                                                   const unsigned char *message )
{
    const struct terminate_thread_request *request = (const void *)message;
    struct terminate_thread_reply reply;
    struct horizon_server_object *object;
    unsigned int status, tid = 0;

    memset( &reply, 0, sizeof(reply) );
    pthread_mutex_lock( &horizon_server_objects_mutex );
    if ((object = horizon_server_get_thread_locked( request->handle, &status )))
    {
        if (object == connection->thread)
        {
            /* The client exits itself; the object signals when its pipe closes. */
            horizon_thread_set_exit_code( &object->thread, request->exit_code );
            reply.self = 1;
        }
        else if (!object->thread.terminated)
        {
            status = HORIZON_STATUS_NOT_SUPPORTED;
            tid = object->thread.tid;
        }
    }
    pthread_mutex_unlock( &horizon_server_objects_mutex );
    if (status == HORIZON_STATUS_NOT_SUPPORTED)
        horizon_trace( "[server] terminate_thread tid=%u from tid=%u refused: remote termination unsupported",
                       tid, connection->tid );
    reply.__header.error = status;
    return horizon_server_write_reply( connection->reply_fd, &reply, sizeof(reply), NULL, 0 );
}

static int horizon_server_handle_get_thread_info( struct horizon_server_connection *connection,
                                                  const unsigned char *message )
{
    const struct get_thread_info_request *request = (const void *)message;
    struct get_thread_info_reply reply;
    struct horizon_server_object *object;
    unsigned int status;

    memset( &reply, 0, sizeof(reply) );
    pthread_mutex_lock( &horizon_server_objects_mutex );
    if ((object = horizon_server_get_thread_locked( request->handle, &status )))
    {
        const struct horizon_thread_state *thread = &object->thread;

        reply.pid = thread->pid;
        reply.tid = thread->tid;
        reply.teb = thread->terminated ? 0 : thread->teb;
        reply.entry_point = thread->entry;
        reply.affinity = thread->affinity;
        reply.exit_code = horizon_thread_exit_status( thread );
        reply.priority = thread->priority;
        reply.base_priority = thread->base_priority;
        reply.suspend_count = thread->suspend;
        reply.flags = horizon_thread_info_flags( thread, horizon_server_running_threads );
    }
    pthread_mutex_unlock( &horizon_server_objects_mutex );
    reply.__header.error = status;
    return horizon_server_write_reply( connection->reply_fd, &reply, sizeof(reply), NULL, 0 );
}

static int horizon_server_handle_get_thread_times( struct horizon_server_connection *connection,
                                                   const unsigned char *message )
{
    const struct get_thread_times_request *request = (const void *)message;
    struct get_thread_times_reply reply;
    struct horizon_server_object *object;
    unsigned int status;

    memset( &reply, 0, sizeof(reply) );
    reply.unix_pid = reply.unix_tid = -1; /* no per-thread CPU times on Horizon */
    pthread_mutex_lock( &horizon_server_objects_mutex );
    if ((object = horizon_server_get_thread_locked( request->handle, &status )))
    {
        reply.creation_time = object->thread.creation_time;
        reply.exit_time = object->thread.terminated ? object->thread.exit_time : 0;
    }
    pthread_mutex_unlock( &horizon_server_objects_mutex );
    reply.__header.error = status;
    return horizon_server_write_reply( connection->reply_fd, &reply, sizeof(reply), NULL, 0 );
}

static int horizon_server_handle_set_thread_info( struct horizon_server_connection *connection,
                                                  const unsigned char *message )
{
    const struct set_thread_info_request *request = (const void *)message;
    struct horizon_server_object *object;
    unsigned int status;
    unsigned int affinity_tid = 0, affinity_mask = 0;

    pthread_mutex_lock( &horizon_server_objects_mutex );
    if ((object = horizon_server_get_thread_locked( request->handle, &status )))
    {
        struct horizon_thread_state *thread = &object->thread;

        if (request->mask & HORIZON_SET_THREAD_INFO_AFFINITY)
        {
            unsigned long long affinity = request->affinity & horizon_get_system_affinity_mask();

            if (affinity)
            {
                thread->affinity = affinity;
                affinity_tid = thread->tid;
                affinity_mask = affinity;
            }
            else status = HORIZON_STATUS_INVALID_PARAMETER;
        }
        if (!status)
        {
            if (request->mask & HORIZON_SET_THREAD_INFO_PRIORITY) thread->priority = request->priority;
            if (request->mask & HORIZON_SET_THREAD_INFO_BASE_PRIORITY)
                thread->base_priority = request->base_priority;
            if (request->mask & HORIZON_SET_THREAD_INFO_ENTRYPOINT) thread->entry = request->entry_point;
            /* Descriptions, tokens, debugger hiding and boost have no Horizon effect. */
        }
    }
    pthread_mutex_unlock( &horizon_server_objects_mutex );
    if (affinity_tid && wine_nx_thread_set_affinity) wine_nx_thread_set_affinity( affinity_tid, affinity_mask );
    return horizon_server_write_status( connection->reply_fd, status );
}

static int horizon_server_handle_open_thread( struct horizon_server_connection *connection,
                                              const unsigned char *message )
{
    const struct open_thread_request *request = (const void *)message;
    struct open_thread_reply reply;
    struct horizon_server_handle_entry *entry;
    struct horizon_server_object *object;

    memset( &reply, 0, sizeof(reply) );
    pthread_mutex_lock( &horizon_server_objects_mutex );
    for (object = horizon_server_threads; object; object = object->thread_next)
        if (object->thread.tid == request->tid) break;
    if (!object) reply.__header.error = HORIZON_STATUS_INVALID_CID;
    else if (!(entry = horizon_server_create_handle_for_object_locked( object )))
        reply.__header.error = HORIZON_STATUS_NO_MEMORY;
    else
    {
        entry->access = horizon_thread_map_access( request->access );
        reply.handle = entry->handle;
    }
    pthread_mutex_unlock( &horizon_server_objects_mutex );
    return horizon_server_write_reply( connection->reply_fd, &reply, sizeof(reply), NULL, 0 );
}

static int horizon_server_handle_get_next_thread( struct horizon_server_connection *connection,
                                                  const unsigned char *message )
{
    const struct get_next_thread_request *request = (const void *)message;
    struct get_next_thread_reply reply = {0};
    struct horizon_server_object *object, *next = NULL;
    struct horizon_server_handle_entry *entry;
    unsigned int last = request->flags ? ~0u : 0;

    pthread_mutex_lock( &horizon_server_objects_mutex );
    if (request->flags > 1)
        reply.__header.error = HORIZON_STATUS_INVALID_PARAMETER;
    else if (request->process != HORIZON_CURRENT_PROCESS_HANDLE)
        reply.__header.error = horizon_server_find_typed_object_locked(
            request->process, HORIZON_SERVER_OBJECT_PROCESS, &object );
    if (reply.__header.error) goto done;
    if (request->last)
    {
        if (!(object = horizon_server_get_thread_locked( request->last, &reply.__header.error ))) goto done;
        last = object->thread.tid;
    }
    for (object = horizon_server_threads; object; object = object->thread_next)
    {
        /* Closed threads can remain referenced by handles, but must not be
         * enumerated as live threads (notably during loader TLS allocation).
         * Keep their objects available for queries through existing handles. */
        if (object->thread.pid != connection->pid || object->thread.is_system ||
            object->thread.terminated) continue;
        if (request->flags ? object->thread.tid >= last : object->thread.tid <= last) continue;
        if (!next || (request->flags ? object->thread.tid > next->thread.tid :
                                      object->thread.tid < next->thread.tid)) next = object;
    }
    if (!next) reply.__header.error = HORIZON_STATUS_NO_MORE_ENTRIES;
    else if (!(entry = horizon_server_create_handle_for_object_locked( next )))
        reply.__header.error = HORIZON_STATUS_NO_MEMORY;
    else
    {
        entry->access = horizon_thread_map_access( request->access );
        reply.handle = entry->handle;
    }
done:
    pthread_mutex_unlock( &horizon_server_objects_mutex );
    return horizon_server_write_reply( connection->reply_fd, &reply, sizeof(reply), NULL, 0 );
}

/***********************************************************************
 * Socket bridge: \Device\Afd handles backed by libnx BSD sockets.
 *
 * ws2_32 opens \Device\Afd (open_file_object), then drives the socket
 * with AFD ioctls.  Control ioctls (create/connect/poll/...) land here
 * via REQ_ioctl and run directly against the unix fd.  Data ioctls
 * (recvmsg/sendmsg/sockopts) run client-side in ntdll's socket.c using
 * the fd from get_handle_fd; recv_socket/send_socket only ask us for
 * permission, answered with ALERTED + nonblocking so the client does
 * the actual I/O itself and maps EAGAIN to WSAEWOULDBLOCK.
 */

/* AFD ioctl codes, mirrored from include/wine/afd.h (CTL_CODE expanded;
 * winsock headers must not be included here next to the BSD ones). */
#define HORIZON_IOCTL_AFD_BIND              0x00012003 /* BEEP/0x800/NEITHER */
#define HORIZON_IOCTL_AFD_LISTEN            0x0001200b /* BEEP/0x802/NEITHER */
#define HORIZON_IOCTL_AFD_POLL              0x00012024 /* BEEP/0x809/BUFFERED */
#define HORIZON_IOCTL_AFD_GETSOCKNAME       0x0001202f /* BEEP/0x80b/NEITHER */
#define HORIZON_IOCTL_AFD_EVENT_SELECT      0x00012087 /* BEEP/0x821/NEITHER */
#define HORIZON_IOCTL_AFD_WINE_CREATE       0x00120320 /* NETWORK/200/BUFFERED */
#define HORIZON_IOCTL_AFD_WINE_ACCEPT       0x00120324 /* NETWORK/201/BUFFERED */
#define HORIZON_IOCTL_AFD_WINE_ACCEPT_INTO  0x00120328 /* NETWORK/202/BUFFERED */
#define HORIZON_IOCTL_AFD_WINE_CONNECT      0x0012032c /* NETWORK/203/BUFFERED */
#define HORIZON_IOCTL_AFD_WINE_SHUTDOWN     0x00120330 /* NETWORK/204/BUFFERED */
#define HORIZON_IOCTL_AFD_WINE_FIONBIO      0x00120344 /* NETWORK/209/BUFFERED */
#define HORIZON_IOCTL_AFD_WINE_GETPEERNAME  0x00120360 /* NETWORK/216/BUFFERED */
#define HORIZON_IOCTL_AFD_WINE_GET_SO_ERROR 0x00120378 /* NETWORK/222/BUFFERED */
#define HORIZON_IOCTL_AFD_WINE_SET_SO_RCVTIMEO 0x0012039c /* NETWORK/231/BUFFERED */
#define HORIZON_IOCTL_AFD_WINE_GET_SO_RCVTIMEO 0x001203a0 /* NETWORK/232/BUFFERED */
#define HORIZON_IOCTL_AFD_WINE_GET_SO_SNDTIMEO 0x001203b4 /* NETWORK/237/BUFFERED */
#define HORIZON_IOCTL_AFD_WINE_SET_SO_SNDTIMEO 0x001203b8 /* NETWORK/238/BUFFERED */
/* The options a socket is given before it is bound; RakNet, which GOG Galaxy
 * runs, sets all five. */
#define HORIZON_IOCTL_AFD_WINE_SET_SO_BROADCAST 0x00120374 /* NETWORK/221/BUFFERED */
#define HORIZON_IOCTL_AFD_WINE_SET_SO_LINGER    0x00120388 /* NETWORK/226/BUFFERED */
#define HORIZON_IOCTL_AFD_WINE_SET_SO_RCVBUF    0x00120394 /* NETWORK/229/BUFFERED */
#define HORIZON_IOCTL_AFD_WINE_SET_SO_SNDBUF    0x001203ac /* NETWORK/235/BUFFERED */
#define HORIZON_IOCTL_AFD_WINE_SET_IP_HDRINCL   0x001203dc /* NETWORK/247/BUFFERED */
#define HORIZON_IOCTL_AFD_WINE_SET_SO_KEEPALIVE  0x00120380 /* NETWORK/224/BUFFERED */
#define HORIZON_IOCTL_AFD_WINE_SET_SO_OOBINLINE  0x00120390 /* NETWORK/228/BUFFERED */
#define HORIZON_IOCTL_AFD_WINE_SET_SO_REUSEADDR  0x001203a8 /* NETWORK/234/BUFFERED */
#define HORIZON_IOCTL_AFD_WINE_SET_TCP_NODELAY   0x00120474 /* NETWORK/285/BUFFERED */
#define HORIZON_IOCTL_AFD_WINE_GET_SO_BROADCAST  0x00120370 /* NETWORK/220/BUFFERED */
#define HORIZON_IOCTL_AFD_WINE_GET_SO_KEEPALIVE  0x0012037c /* NETWORK/223/BUFFERED */
#define HORIZON_IOCTL_AFD_WINE_GET_SO_OOBINLINE  0x0012038c /* NETWORK/227/BUFFERED */
#define HORIZON_IOCTL_AFD_WINE_GET_SO_RCVBUF     0x00120398 /* NETWORK/230/BUFFERED */
#define HORIZON_IOCTL_AFD_WINE_GET_SO_REUSEADDR  0x001203a4 /* NETWORK/233/BUFFERED */
#define HORIZON_IOCTL_AFD_WINE_GET_SO_SNDBUF     0x001203b0 /* NETWORK/236/BUFFERED */
#define HORIZON_IOCTL_AFD_WINE_GET_TCP_NODELAY   0x00120470 /* NETWORK/284/BUFFERED */
#define HORIZON_IOCTL_AFD_WINE_GET_INFO          0x00120368 /* NETWORK/218/BUFFERED */
#define HORIZON_IOCTL_AFD_WINE_GET_IPV6_V6ONLY   0x0012045c /* NETWORK/279/BUFFERED */
#define HORIZON_IOCTL_AFD_WINE_SET_IPV6_V6ONLY   0x00120460 /* NETWORK/280/BUFFERED */

#define HORIZON_AFD_POLL_READ        0x0001
#define HORIZON_AFD_POLL_OOB         0x0002
#define HORIZON_AFD_POLL_WRITE       0x0004
#define HORIZON_AFD_POLL_HUP         0x0008
#define HORIZON_AFD_POLL_RESET       0x0010
#define HORIZON_AFD_POLL_CLOSE       0x0020
#define HORIZON_AFD_POLL_CONNECT     0x0040
#define HORIZON_AFD_POLL_ACCEPT      0x0080
#define HORIZON_AFD_POLL_CONNECT_ERR 0x0100

#define HORIZON_WS_AF_UNSPEC 0
#define HORIZON_WS_AF_INET   2
#define HORIZON_WS_AF_INET6  23

static unsigned int horizon_sock_errno_status( int err )
{
    switch (err)
    {
        case 0:                 return HORIZON_STATUS_SUCCESS;
        case EBADF:             return HORIZON_STATUS_INVALID_HANDLE;
        case EBUSY:             return HORIZON_STATUS_DEVICE_BUSY;
        case EPERM:
        case EACCES:            return HORIZON_STATUS_ACCESS_DENIED;
        case EFAULT:            return HORIZON_STATUS_INVALID_PARAMETER;
        case EINVAL:            return HORIZON_STATUS_INVALID_PARAMETER;
        case ENFILE:
        case EMFILE:            return HORIZON_STATUS_TOO_MANY_OPENED_FILES;
        case EINPROGRESS:
        case EWOULDBLOCK:       return HORIZON_STATUS_DEVICE_NOT_READY;
        case EALREADY:          return HORIZON_STATUS_ADDRESS_ALREADY_ASSOCIATED;
        case ENOTSOCK:          return HORIZON_STATUS_OBJECT_TYPE_MISMATCH;
        case EMSGSIZE:          return HORIZON_STATUS_BUFFER_OVERFLOW;
        case EPROTONOSUPPORT:
#ifdef ESOCKTNOSUPPORT
        case ESOCKTNOSUPPORT:
#endif
#ifdef EPFNOSUPPORT
        case EPFNOSUPPORT:
#endif
        case EAFNOSUPPORT:
        case EPROTOTYPE:
        case EOPNOTSUPP:        return HORIZON_STATUS_NOT_SUPPORTED;
        case ENOPROTOOPT:       return HORIZON_STATUS_INVALID_PARAMETER;
        case EADDRINUSE:        return HORIZON_STATUS_SHARING_VIOLATION;
        case ENODEV:
        case EADDRNOTAVAIL:     return HORIZON_STATUS_INVALID_ADDRESS_COMPONENT;
        case ECONNREFUSED:      return HORIZON_STATUS_CONNECTION_REFUSED;
#ifdef ESHUTDOWN
        case ESHUTDOWN:         return HORIZON_STATUS_PIPE_DISCONNECTED;
#endif
        case ENOTCONN:          return HORIZON_STATUS_INVALID_CONNECTION;
        case ETIMEDOUT:         return HORIZON_STATUS_IO_TIMEOUT;
        case ENETUNREACH:       return HORIZON_STATUS_NETWORK_UNREACHABLE;
        case EHOSTUNREACH:      return HORIZON_STATUS_HOST_UNREACHABLE;
        case ENETDOWN:          return HORIZON_STATUS_NETWORK_BUSY;
        case EPIPE:
        case ECONNRESET:        return HORIZON_STATUS_CONNECTION_RESET;
        case ECONNABORTED:      return HORIZON_STATUS_CONNECTION_ABORTED;
        case EISCONN:           return HORIZON_STATUS_CONNECTION_ACTIVE;
        case ENOBUFS:
        case ENOMEM:            return HORIZON_STATUS_NO_MEMORY;
        default:
            horizon_trace( "[server] unmapped socket errno %d\n", err );
            return HORIZON_STATUS_UNSUCCESSFUL;
    }
}

/* GET_SO_ERROR hands the value straight to applications, so it must be
 * a WSA error (10xxx), not an NTSTATUS. */
static unsigned int horizon_sock_errno_wsa( int err )
{
    switch (err)
    {
        case 0:             return 0;
        case EINTR:         return 10004;
        case EACCES:
        case EPERM:         return 10013;
        case EINVAL:        return 10022;
        case EMFILE:
        case ENFILE:        return 10024;
        case EINPROGRESS:
        case EWOULDBLOCK:   return 10035;
        case EALREADY:      return 10037;
        case ENOTSOCK:      return 10038;
        case EMSGSIZE:      return 10040;
        case EOPNOTSUPP:    return 10045;
        case EAFNOSUPPORT:  return 10047;
        case EADDRINUSE:    return 10048;
        case EADDRNOTAVAIL: return 10049;
        case ENETDOWN:      return 10050;
        case ENETUNREACH:   return 10051;
        case ECONNABORTED:  return 10053;
        case EPIPE:
        case ECONNRESET:    return 10054;
        case ENOBUFS:       return 10055;
        case EISCONN:       return 10056;
        case ENOTCONN:      return 10057;
        case ETIMEDOUT:     return 10060;
        case ECONNREFUSED:  return 10061;
        case EHOSTUNREACH:  return 10065;
        default:
            horizon_trace( "[server] unmapped WSA errno %d\n", err );
            return 10022; /* WSAEINVAL */
    }
}

/* Windows sockaddr_in (16-bit sin_family, no sin_len) <-> BSD sockaddr_in.
 * libnx is IPv4 only; reject everything else cleanly. */
/* A Windows address as the IPv4 socket underneath takes it. An IPv6 address
 * with no IPv4 behind it (horizon_sockaddr.h) is one Horizon cannot reach:
 * unreachable for a connect, not a local address for a bind. So is IPv4
 * written the IPv6 way on a socket that asked to be IPv6 only, as a host
 * socket with IPV6_V6ONLY refuses it for wineserver. */
static unsigned int horizon_ws_sockaddr_to_unix_for( const unsigned char *ws, unsigned int len,
                                                     struct sockaddr_in *sa, int v6only, int connecting )
{
    unsigned short family;

    if (len < 16) return HORIZON_STATUS_INVALID_PARAMETER;
    memcpy( &family, ws, sizeof(family) );
    memset( sa, 0, sizeof(*sa) );
#ifndef __linux__
    sa->sin_len = sizeof(*sa);
#endif
    sa->sin_family = AF_INET;
    if (family == HORIZON_WS_AF_INET6)
    {
        unsigned char port[2], v4[4];
        int found = horizon_ws_in6_to_v4( ws, len, port, v4 );

        if (found < 0) return HORIZON_STATUS_INVALID_PARAMETER;
        if (!found || (connecting && v6only && horizon_in6_is_mapped( ws + 8 )))
            return connecting ? HORIZON_STATUS_NETWORK_UNREACHABLE : HORIZON_STATUS_INVALID_ADDRESS_COMPONENT;
        memcpy( &sa->sin_port, port, 2 );
        memcpy( &sa->sin_addr, v4, 4 );
        return HORIZON_STATUS_SUCCESS;
    }
    if (family != HORIZON_WS_AF_INET) return HORIZON_STATUS_NOT_SUPPORTED;
    memcpy( &sa->sin_port, ws + 2, 2 );
    memcpy( &sa->sin_addr, ws + 4, 4 );
    return HORIZON_STATUS_SUCCESS;
}

static unsigned int horizon_ws_sockaddr_to_unix( const unsigned char *ws, unsigned int len,
                                                 struct sockaddr_in *sa )
{
    return horizon_ws_sockaddr_to_unix_for( ws, len, sa, 0, 0 );
}

/* An IPv4 address as a socket of the given family reports it: a
 * sockaddr_in, or a sockaddr_in6 for one the program opened as IPv6. */
static unsigned int horizon_ws_sockaddr_from_unix_as( const struct sockaddr_in *sa, int family,
                                                      unsigned char *ws, unsigned int len )
{
    unsigned short ws_family = HORIZON_WS_AF_INET;

    if (family == HORIZON_WS_AF_INET6)
        return horizon_ws_in6_from_v4( (const unsigned char *)&sa->sin_port,
                                       (const unsigned char *)&sa->sin_addr, ws, len );
    if (len < 16) return 0;
    memset( ws, 0, 16 );
    memcpy( ws, &ws_family, sizeof(ws_family) );
    memcpy( ws + 2, &sa->sin_port, 2 );
    memcpy( ws + 4, &sa->sin_addr, 4 );
    return 16;
}

/* Look up an Afd handle and return its fd (or -1 before WINE_CREATE). */
static unsigned int horizon_server_find_sock_locked( unsigned int handle,
                                                     struct horizon_server_object **object )
{
    struct horizon_server_handle_entry *entry = horizon_server_find_handle_locked( handle );

    *object = NULL;
    if (!entry) return HORIZON_STATUS_INVALID_HANDLE;
    if (entry->object->type != HORIZON_SERVER_OBJECT_SOCK) return HORIZON_STATUS_OBJECT_TYPE_MISMATCH;
    *object = entry->object;
    return HORIZON_STATUS_SUCCESS;
}

/* The family a socket was opened with, for the client's recvfrom, which
 * reports where a datagram came from the way the program's socket speaks. */
unsigned int horizon_server_sock_family( unsigned int handle )
{
    struct horizon_server_object *object;
    unsigned int family = HORIZON_WS_AF_INET;

    pthread_mutex_lock( &horizon_server_objects_mutex );
    if (!horizon_server_find_sock_locked( handle, &object ) && object->sock_family) family = object->sock_family;
    pthread_mutex_unlock( &horizon_server_objects_mutex );
    return family;
}

/* Whether a socket operation is ready to be run by a thread: a thread that
 * sleeps then waits in the server, where it is handed over (sync.c). */
int horizon_async_any_ready(void)
{
    return __atomic_load_n( &horizon_asyncs.ready, __ATOMIC_RELAXED ) > 0;
}

static unsigned long long horizon_async_now(void)
{
    LARGE_INTEGER now;

    NtQueryPerformanceCounter( &now, NULL );
    return now.QuadPart;
}

/* Whether overlapped sockets are used and how they end: a couple dozen lines,
 * enough to see a program's first connection go through. */
static void horizon_report_async( const char *what, const struct horizon_async *async, unsigned int status )
{
    static LONG reported, ordered, pipes;
    int pipe = async->kind == HORIZON_ASYNC_PIPE_LISTEN || async->kind == HORIZON_ASYNC_PIPE_READ;
    LONG *counter = pipe ? &pipes : !strcmp( what, "ordered" ) ? &ordered : &reported;
    char message[192];

    if (__atomic_add_fetch( counter, 1, __ATOMIC_RELAXED ) > (pipe ? 48 : 24)) return;
    snprintf( message, sizeof(message), "[ASYNC] %s: %s %04x %s by %04x, status %08x%s%s",
              what, pipe ? "pipe" : "socket", async->sock,
              async->kind == HORIZON_ASYNC_PIPE_LISTEN ? "listen" :
              async->kind == HORIZON_ASYNC_PIPE_READ ? "read" :
              async->kind == HORIZON_ASYNC_ACCEPT_INTO ? "AcceptEx" :
              async->kind == HORIZON_ASYNC_CONNECT ? "ConnectEx" :
              async->kind == HORIZON_ASYNC_ACCEPT ? "accept" :
              async->direction == HORIZON_ASYNC_READ ? "recv" : "send",
              async->owner_tid, status, async->port ? ", port" : "", async->data.event ? ", event" : "" );
    if (async->kind == HORIZON_ASYNC_PIPE_READ)
    {
        size_t used = strlen( message );
        snprintf( message + used, sizeof(message) - used, " bytes=%u/%u", async->out_info, async->recv_len );
    }
    wine_nx_runtime_trace( message );
}

/* server/async.c's create_async: the event the program gave is reset, and the
 * socket's completion port is taken as it is now -- the result goes there
 * even if the socket is closed first. */
static struct horizon_async *horizon_server_async_create_locked( struct horizon_server_connection *connection,
                                                                 const struct async_data *data,
                                                                 int direction, int kind )
{
    struct horizon_server_handle_entry *entry;
    struct horizon_async *async;

    if (!(async = calloc( 1, sizeof(*async) ))) return NULL;
    async->id = horizon_async_new_id( &horizon_asyncs );
    async->owner_pid = connection->pid;
    async->owner_tid = connection->tid;
    entry = horizon_server_find_handle_locked( data->handle );
    async->sock = entry ? entry->handle : data->handle;
    async->direction = direction;
    async->kind = kind;
    async->state = HORIZON_ASYNC_DIRECT;
    async->status = HORIZON_STATUS_ALERTED;
    async->data = *data;
    if (entry && (entry->object->type == HORIZON_SERVER_OBJECT_SOCK ||
                  entry->object->type == HORIZON_SERVER_OBJECT_NAMED_PIPE) && entry->object->file_completion)
    {
        struct horizon_server_object *sock = entry->object;
        async->port = sock->file_completion;
        grab_object( sock->file_completion );
        async->port_key = sock->file_completion_key;
        async->port_flags = sock->file_completion_flags;
    }
    if (data->event && (entry = horizon_server_find_handle_locked( data->event )) &&
        entry->object->type == HORIZON_SERVER_OBJECT_EVENT)
    {
        async->event = entry->object;
        grab_object( async->event );
        async->event->event.signaled = 0;
    }
    horizon_async_add( &horizon_asyncs, async );
    return async;
}

static void horizon_server_async_free_locked( struct horizon_async *async )
{
    struct horizon_server_object *port = async->port;

    if (port) release_object( port );
    if (async->event) release_object( async->event );
    horizon_async_free( async );
}

/* A socket accept() made, with what the listening one has: its blocking mode
 * and its WSAEventSelect, as server/sock.c's accept_socket gives it. */
static struct horizon_server_handle_entry *horizon_server_accepted_sock_locked( struct horizon_server_object *listener,
                                                                                int fd )
{
    struct horizon_server_handle_entry *entry;
    struct horizon_server_object *sock;

    if (!(entry = horizon_server_create_handle_locked( HORIZON_SERVER_OBJECT_SOCK ))) return NULL;
    sock = entry->object;
    sock->file_access = listener->file_access;
    sock->file_options = listener->file_options;
    sock->file_fd = fd;
    sock->sock_bound = 1;
    sock->sock_nonblocking = listener->sock_nonblocking;
    if ((sock->sock_event = listener->sock_event)) grab_object( sock->sock_event );
    sock->sock_event_mask = listener->sock_event_mask;
    sock->sock_family = listener->sock_family;
    sock->sock_type = listener->sock_type;
    sock->sock_protocol = listener->sock_protocol;
    sock->sock_v6only = listener->sock_v6only;
    return entry;
}

/* server/sock.c's fill_accept_output: what AcceptEx writes, which the
 * client's callback fetches with get_async_result. Returns 0 while the first
 * data it asked for has not come. */
static int horizon_sock_accept_output_locked( struct horizon_async *async, struct horizon_server_object *target )
{
    int family = target->sock_family ? target->sock_family : HORIZON_WS_AF_INET;
    unsigned int local_at, remote_at, remote_len;
    struct sockaddr_in addr;
    socklen_t addr_len;
    unsigned char *out;
    int received = 0, len;

    if (!horizon_async_accept_layout( async->out_size, async->recv_len, async->local_len,
                                      &local_at, &remote_at, &remote_len ))
    {
        horizon_async_ready( &horizon_asyncs, async, HORIZON_STATUS_BUFFER_TOO_SMALL, horizon_async_now() );
        return 1;
    }
    if (!(out = calloc( 1, async->out_size )))
    {
        horizon_async_ready( &horizon_asyncs, async, HORIZON_STATUS_NO_MEMORY, horizon_async_now() );
        return 1;
    }
    if (async->recv_len && (received = recv( target->file_fd, out, async->recv_len, 0 )) == -1)
    {
        unsigned int status = horizon_sock_errno_status( errno );

        free( out );
        if (errno == EAGAIN || errno == EWOULDBLOCK) return 0;
        horizon_async_ready( &horizon_asyncs, async, status, horizon_async_now() );
        return 1;
    }
    if (async->local_len)
    {
        addr_len = sizeof(addr);
        if (getsockname( target->file_fd, (struct sockaddr *)&addr, &addr_len ) == -1 ||
            !(len = horizon_ws_sockaddr_from_unix_as( &addr, family, out + local_at + sizeof(int),
                                                      async->local_len - sizeof(int) )))
            goto too_small;
        memcpy( out + local_at, &len, sizeof(len) );
    }
    addr_len = sizeof(addr);
    if (getpeername( target->file_fd, (struct sockaddr *)&addr, &addr_len ) == -1 ||
        !(len = horizon_ws_sockaddr_from_unix_as( &addr, family, out + remote_at + sizeof(int),
                                                  remote_len - sizeof(int) )))
        goto too_small;
    memcpy( out + remote_at, &len, sizeof(len) );
    async->out = out;
    async->out_status = HORIZON_STATUS_SUCCESS;
    async->out_info = received;
    horizon_async_ready( &horizon_asyncs, async, HORIZON_STATUS_ALERTED, horizon_async_now() );
    return 1;

too_small:
    free( out );
    horizon_async_ready( &horizon_asyncs, async, HORIZON_STATUS_BUFFER_TOO_SMALL, horizon_async_now() );
    return 1;
}

/* An accept waiting on a listening socket whose connection may have come:
 * accept() makes a new socket, AcceptEx puts the connection into the socket it
 * was given, whose old descriptor the client may still have cached. Returns 1
 * once the async is ready for its thread. */
static int horizon_sock_accept_async_locked( struct horizon_server_object *listener, struct horizon_async *async )
{
    struct horizon_server_handle_entry *entry;
    struct horizon_server_object *target = NULL;
    unsigned int handle;
    int fd;

    if (async->kind == HORIZON_ASYNC_ACCEPT_INTO &&
        (horizon_server_find_sock_locked( async->accept_into, &target ) || target->file_fd == -1))
    {
        horizon_async_ready( &horizon_asyncs, async, HORIZON_STATUS_INVALID_HANDLE, horizon_async_now() );
        return 1;
    }
    if (!async->accepted)
    {
        if ((fd = accept( listener->file_fd, NULL, NULL )) == -1)
        {
            if (errno == EAGAIN || errno == EWOULDBLOCK || errno == EINTR) return 0;
            horizon_async_ready( &horizon_asyncs, async, horizon_sock_errno_status( errno ), horizon_async_now() );
            return 1;
        }
        fcntl( fd, F_SETFL, O_NONBLOCK );
        if (async->kind == HORIZON_ASYNC_ACCEPT)
        {
            if (!(async->out = malloc( sizeof(handle) )) ||
                !(entry = horizon_server_accepted_sock_locked( listener, fd )))
            {
                close( fd );
                free( async->out );
                async->out = NULL;
                horizon_async_ready( &horizon_asyncs, async, HORIZON_STATUS_NO_MEMORY, horizon_async_now() );
                return 1;
            }
            handle = entry->handle;
            memcpy( async->out, &handle, sizeof(handle) );
            async->out_size = sizeof(handle);
            async->out_status = HORIZON_STATUS_SUCCESS;
            async->out_info = sizeof(handle);
            horizon_async_ready( &horizon_asyncs, async, HORIZON_STATUS_ALERTED, horizon_async_now() );
            return 1;
        }
        close( target->file_fd );
        target->file_fd = fd;
        target->sock_bound = 1;
        target->sock_pending_events = 0;
        horizon_client_forget_fd( async->accept_into );
        async->accepted = 1;
    }
    return horizon_sock_accept_output_locked( async, target );
}

/* ConnectEx waiting for its connection. Horizon's poll() does not report
 * POLLOUT when a nonblocking connect completes, so it is asked as the
 * WSAEventSelect poller asks: getpeername works once the socket is connected.
 * The bsd service can show a stale SO_ERROR while the connect is still in
 * flight, so an error has to stay a while (about 100 ms of polls) before the
 * connect is declared failed. The data ConnectEx was given goes out once it is
 * connected. Returns 1 once the async is ready for its thread. */
static int horizon_sock_connect_async_locked( struct horizon_server_object *sock, struct horizon_async *async )
{
    struct sockaddr_in peer;
    socklen_t peer_len = sizeof(peer), err_len;
    int err = 0;

    if (!getpeername( sock->file_fd, (struct sockaddr *)&peer, &peer_len ))
    {
        if (async->out && async->recv_len) send( sock->file_fd, async->out, async->recv_len, 0 );
        free( async->out );
        async->out = NULL;
        horizon_trace( "[server] ConnectEx fd=%d connected\n", sock->file_fd );
        horizon_async_ready( &horizon_asyncs, async, HORIZON_STATUS_SUCCESS, horizon_async_now() );
        return 1;
    }
    err_len = sizeof(err);
    if (getsockopt( sock->file_fd, SOL_SOCKET, SO_ERROR, &err, &err_len ) == -1) err = errno;
    if (!err || err == EINPROGRESS || err == EALREADY)
    {
        async->connect_ticks = 0;
        return 0;
    }
    if (++async->connect_ticks < 20) return 0;
    free( async->out );
    async->out = NULL;
    horizon_trace( "[server] ConnectEx fd=%d failed errno=%d\n", sock->file_fd, err );
    horizon_async_ready( &horizon_asyncs, async, horizon_sock_errno_status( err ), horizon_async_now() );
    return 1;
}

/* The operations waiting on one socket, oldest first in each direction: a
 * recv or send whose socket is ready goes to its thread to be done, an accept
 * is done here. Returns whether any became ready. */
static int horizon_sock_poll_asyncs_locked( unsigned int handle, struct horizon_server_object *sock )
{
    int direction, changed = 0;

    for (direction = HORIZON_ASYNC_READ; direction <= HORIZON_ASYNC_WRITE; direction++)
    {
        struct horizon_async *async = horizon_async_next_queued( &horizon_asyncs, horizon_process.id, handle, direction );
        struct horizon_server_object *target;
        struct pollfd pfd;

        if (!async) continue;
        if (async->kind == HORIZON_ASYNC_CONNECT)
        {
            if (horizon_sock_connect_async_locked( sock, async )) changed = 1;
            continue;
        }
        pfd.fd = sock->file_fd;
        /* AcceptEx that asked for the first data waits for it on the socket
         * the connection went into. */
        if (async->kind == HORIZON_ASYNC_ACCEPT_INTO && async->accepted &&
            !horizon_server_find_sock_locked( async->accept_into, &target ))
            pfd.fd = target->file_fd;
        if (pfd.fd == -1) continue;
        pfd.events = direction == HORIZON_ASYNC_READ ? POLLIN : POLLOUT;
        pfd.revents = 0;
        if (poll( &pfd, 1, 0 ) <= 0 || !(pfd.revents & (pfd.events | POLLHUP | POLLERR))) continue;
        if (async->kind == HORIZON_ASYNC_IO)
            horizon_async_ready( &horizon_asyncs, async, HORIZON_STATUS_ALERTED, horizon_async_now() );
        else if (!horizon_sock_accept_async_locked( sock, async ))
            continue;
        changed = 1;
    }
    return changed;
}

/* Read available bytes, including wraparound, without blocking a Wine
 * server thread on the rest of the caller's buffer. Caller holds the lock. */
static size_t horizon_pipe_stream_take( struct horizon_pipe *pipe, unsigned char *out, size_t length )
{
    size_t count = min( length, pipe->used );
    size_t part = min( count, HORIZON_PIPE_BUFFER_SIZE - pipe->head );
    memcpy( out, pipe->buffer + pipe->head, part );
    memcpy( out + part, pipe->buffer, count - part );
    pipe->head = (pipe->head + count) % HORIZON_PIPE_BUFFER_SIZE;
    pipe->used -= count;
    if (pipe->write_waiters) pthread_cond_broadcast( &pipe->can_write );
    return count;
}

/* Use Wine's async IRP callback to return message data. The poller may take
 * the channel lock but must never wait for the other end to write. */
static int horizon_pipe_poll_read_locked( struct horizon_async *async )
{
    struct horizon_server_handle_entry *entry;
    struct horizon_pipe *pipe;
    unsigned int status = HORIZON_STATUS_PIPE_BROKEN;
    if (horizon_async_next_queued( &horizon_asyncs, horizon_process.id, async->sock, HORIZON_ASYNC_READ ) != async) return 0;
    entry = horizon_server_find_handle_locked( async->sock );
    if (entry && entry->object->type == HORIZON_SERVER_OBJECT_NAMED_PIPE &&
        (pipe = horizon_pipe_from_fd( entry->object->file_fd )) && pipe->duplex)
    {
        pthread_mutex_lock( &pipe->mutex );
        if (pipe->used)
        {
            /* A zero-length read waits for a message without consuming it. */
            if (!async->recv_len) status = HORIZON_STATUS_SUCCESS;
            else if (!(async->out = malloc( min( async->recv_len, pipe->used ) )))
                status = HORIZON_STATUS_NO_MEMORY;
            else
            {
                async->out_size = pipe->messages ?
                    horizon_pipe_message_take( pipe, (char *)async->out, async->recv_len ) :
                    horizon_pipe_stream_take( pipe, async->out, async->recv_len );
                async->out_info = async->out_size;
                async->out_status = pipe->message_left ? HORIZON_STATUS_BUFFER_OVERFLOW : HORIZON_STATUS_SUCCESS;
                status = HORIZON_STATUS_ALERTED;
            }
        }
        else if (pipe->write_open) status = HORIZON_STATUS_PENDING;
        pthread_mutex_unlock( &pipe->mutex );
    }
    if (status == HORIZON_STATUS_PENDING) return 0;
    horizon_async_ready( &horizon_asyncs, async, status, horizon_async_now() );
    return 1;
}

/* Every socket an operation waits on, each looked at once. */
static int horizon_sock_poll_process_asyncs_locked(void)
{
    struct horizon_server_object *sock;
    struct horizon_async *async;
    unsigned int handles[64], count = 0, i;
    int changed = 0;

    for (async = horizon_asyncs.head; async; async = async->next)
    {
        if (async->owner_pid != horizon_process.id || async->state != HORIZON_ASYNC_QUEUED) continue;
        if (async->kind == HORIZON_ASYNC_PIPE_READ)
        {
            changed |= horizon_pipe_poll_read_locked( async );
            continue;
        }
        if (async->kind == HORIZON_ASYNC_PIPE_LISTEN || count == ARRAY_SIZE(handles)) continue;
        for (i = 0; i < count; i++) if (handles[i] == async->sock) break;
        if (i == count) handles[count++] = async->sock;
    }
    for (i = 0; i < count; i++)
        if (!horizon_server_find_sock_locked( handles[i], &sock ) && sock->file_fd != -1 &&
            horizon_sock_poll_asyncs_locked( handles[i], sock ))
            changed = 1;
    return changed;
}

/* Poll using the initiating process's Wine table, including AcceptEx targets.
 * The object lock keeps the process list and the tables stable throughout. */
static int horizon_sock_poll_all_asyncs_locked(void)
{
    struct horizon_server_connection *previous = horizon_server_current, local = {0};
    struct process *owner;
    int changed = 0;

    horizon_server_current = &local;
    for (owner = &horizon_root_process; owner; owner = owner->next)
    {
        local.owner = owner;
        local.pid = owner->id;
        changed |= horizon_sock_poll_process_asyncs_locked();
    }
    horizon_server_current = previous;
    return changed;
}

/* Poller for WSAEventSelect: scans sockets with a registered event mask and
 * sets the associated event object when new activity shows up.  Waiters are
 * poll-based (select_wait re-checks on TIMEOUT), so flipping signaled under
 * the objects mutex is all it takes to wake them. */
static pthread_t horizon_sock_poller_thread_id;
static int horizon_sock_poller_running;

static void horizon_sync_notify_async_locked(void)
{
    struct horizon_sync_waiter *waiter;
    unsigned long long now = horizon_async_now();

    horizon_sync_notify_legacy_locked();
    for (waiter = horizon_sync_waiters; waiter; waiter = waiter->next)
        if (!waiter->completed && horizon_async_ready_for( &horizon_asyncs, waiter->connection->pid, waiter->connection->tid, now, HORIZON_ASYNC_STALE ))
            horizon_sync_notify_locked( waiter );
}

static void *horizon_sock_poller_thread( void *param )
{
    int busy = 1, since_scan = 0;

    (void)param;
#ifdef __SWITCH2__
    /* The shutdown barrier must wait for the poller to stop touching sockets. */
    if (wine_nx_thread_register) wine_nx_thread_register( 's', 0, NULL );
#endif
    for (;;)
    {
        {
            extern volatile int wine_nx_quit_requested __attribute__((weak));
            extern void wine_nx_quit_point( void ) __attribute__((weak));

            if (&wine_nx_quit_requested && wine_nx_quit_requested && &wine_nx_quit_point) wine_nx_quit_point();
        }
        struct horizon_server_handle_entry *entry;
        int changed = 0, tick = busy ? 5000 : 50000;

        /* Overlapped operations waiting on a socket are looked at every 5 ms,
         * which is what a round trip to the program's own server costs;
         * WSAEventSelect sockets every 50 ms, as before. */
        usleep( tick );
        since_scan += tick;
        pthread_mutex_lock( &horizon_server_objects_mutex );
        if (horizon_asyncs.head) changed = horizon_sock_poll_all_asyncs_locked();
        for (entry = since_scan >= 50000 ? horizon_server_handles : NULL; entry; entry = entry->next)
        {
            struct horizon_server_object *o = entry->object;
            struct pollfd pfd;
            int bits = 0, new_bits;

            if (o->type != HORIZON_SERVER_OBJECT_SOCK || o->file_fd == -1 || !o->sock_event_mask)
                continue;

            /* Horizon's poll() does not report POLLOUT when a nonblocking
             * connect completes, so probe completion directly: getpeername
             * succeeds once the socket is connected, ENOTCONN before. */
            if ((o->sock_event_mask & HORIZON_AFD_POLL_CONNECT) &&
                !(o->sock_pending_events & (HORIZON_AFD_POLL_CONNECT | HORIZON_AFD_POLL_CONNECT_ERR)))
            {
                struct sockaddr_in peer;
                socklen_t peer_len = sizeof(peer);

                if (!getpeername( o->file_fd, (struct sockaddr *)&peer, &peer_len ))
                {
                    bits |= o->sock_event_mask & (HORIZON_AFD_POLL_CONNECT | HORIZON_AFD_POLL_WRITE);
                    o->sock_err_ticks = 0;
                    horizon_trace( "[server] poller fd=%d connect completed (getpeername)\n", o->file_fd );
                }
            }

            pfd.fd = o->file_fd;
            pfd.events = 0;
            pfd.revents = 0;
            if (o->sock_event_mask & (HORIZON_AFD_POLL_READ | HORIZON_AFD_POLL_ACCEPT)) pfd.events |= POLLIN;
            if (o->sock_event_mask & (HORIZON_AFD_POLL_WRITE | HORIZON_AFD_POLL_CONNECT)) pfd.events |= POLLOUT;
            if (o->sock_event_mask & HORIZON_AFD_POLL_OOB) pfd.events |= POLLPRI;
            if (poll( &pfd, 1, 0 ) <= 0)
            {
                int new_connect = bits & ~o->sock_pending_events;
                if (new_connect)
                {
                    o->sock_pending_events |= new_connect;
                    if (o->sock_event) horizon_signal_event_locked( o->sock_event );
                }
                continue;
            }

            if (pfd.revents & POLLIN)
                bits |= o->sock_event_mask & (HORIZON_AFD_POLL_READ | HORIZON_AFD_POLL_ACCEPT);
            if (pfd.revents & POLLOUT)
                bits |= o->sock_event_mask & (HORIZON_AFD_POLL_WRITE | HORIZON_AFD_POLL_CONNECT);
            if (pfd.revents & POLLPRI)
                bits |= o->sock_event_mask & HORIZON_AFD_POLL_OOB;
            if (pfd.revents & POLLOUT) o->sock_err_ticks = 0;
            if (pfd.revents & (POLLHUP | POLLERR))
            {
                int err = 0;
                socklen_t err_len = sizeof(err);

                getsockopt( o->file_fd, SOL_SOCKET, SO_ERROR, &err, &err_len );
                if (err)
                {
                    /* Horizon's bsd service can report POLLHUP plus a stale
                     * SO_ERROR while a nonblocking connect is still in
                     * flight; require the error to persist a few ticks before
                     * declaring the connect dead so real completions win. */
                    o->sock_err_ticks++;
                    horizon_trace( "[server] poller fd=%d revents=%#x so_error=%d ticks=%d\n",
                                   o->file_fd, pfd.revents, err, o->sock_err_ticks );
                    if (o->sock_err_ticks >= 3)
                    {
                        o->sock_connect_status = (int)horizon_sock_errno_status( err );
                        bits |= o->sock_event_mask & (HORIZON_AFD_POLL_CONNECT_ERR | HORIZON_AFD_POLL_RESET);
                    }
                }
                else if ((pfd.revents & POLLHUP) && !(pfd.revents & (POLLIN | POLLOUT)) &&
                         (o->sock_event_mask & HORIZON_AFD_POLL_CONNECT))
                {
                    /* Horizon's bsd service reports POLLHUP for sockets that
                     * are merely not connected yet; with no error and no data
                     * this is just an in-flight connect, not a hangup. */
                    o->sock_err_ticks = 0;
                }
                else if (pfd.revents & POLLHUP)
                    bits |= o->sock_event_mask & (HORIZON_AFD_POLL_HUP | HORIZON_AFD_POLL_CLOSE);
            }

            new_bits = bits & ~o->sock_pending_events;
            if (new_bits)
            {
                o->sock_pending_events |= new_bits;
                horizon_trace( "[server] poller fd=%d revents=%#x -> events=%#x (pending=%#x)\n",
                               o->file_fd, pfd.revents, new_bits, o->sock_pending_events );
                if (o->sock_event) horizon_signal_event_locked( o->sock_event );
            }
        }
        if (since_scan >= 50000) since_scan = 0;
        busy = horizon_async_any_queued( &horizon_asyncs );
        /* Waiting threads look for what is ready for them, or has waited too
         * long for its own thread. */
        if (changed || horizon_async_any_stale( &horizon_asyncs, horizon_async_now(), HORIZON_ASYNC_STALE ))
            horizon_sync_notify_async_locked();
        pthread_mutex_unlock( &horizon_server_objects_mutex );
    }
    return NULL;
}

static void horizon_sock_poller_start(void)
{
    /* Different server connections can enqueue their first operations
     * concurrently. Allow retry if the first thread creation fails. */
    static pthread_mutex_t start_mutex = PTHREAD_MUTEX_INITIALIZER;
    if (__atomic_load_n( &horizon_sock_poller_running, __ATOMIC_ACQUIRE )) return;
    pthread_mutex_lock( &start_mutex );
    if (!__atomic_load_n( &horizon_sock_poller_running, __ATOMIC_RELAXED ) &&
        !pthread_create( &horizon_sock_poller_thread_id, NULL, horizon_sock_poller_thread, NULL ))
    {
#ifndef __SWITCH2__
        pthread_detach( horizon_sock_poller_thread_id );
#endif
        __atomic_store_n( &horizon_sock_poller_running, 1, __ATOMIC_RELEASE );
    }
    pthread_mutex_unlock( &start_mutex );
}

static unsigned int horizon_server_get_sock_fd( unsigned int handle, int *fd, int *nonblocking )
{
    struct horizon_server_object *object;
    unsigned int status;

    pthread_mutex_lock( &horizon_server_objects_mutex );
    status = horizon_server_find_sock_locked( handle, &object );
    if (!status && object->file_fd == -1) status = HORIZON_STATUS_INVALID_HANDLE;
    if (!status)
    {
        *fd = object->file_fd;
        if (nonblocking) *nonblocking = object->sock_nonblocking;
    }
    pthread_mutex_unlock( &horizon_server_objects_mutex );
    return status;
}

static int horizon_named_pipe_has_prefix( const unsigned char *name, unsigned int size,
                                          const char *prefix )
{
    unsigned int i, count = strlen( prefix );

    if (size < count * sizeof(unsigned short)) return 0;
    for (i = 0; i < count; i++)
    {
        unsigned int a = name[i * 2] | (name[i * 2 + 1] << 8);
        unsigned int b = (unsigned char)prefix[i];

        if (a >= 'A' && a <= 'Z') a += 'a' - 'A';
        if (b >= 'A' && b <= 'Z') b += 'a' - 'A';
        if (a != b) return 0;
    }
    return 1;
}

static void horizon_named_pipe_name_tail( const unsigned char **name, unsigned int *size )
{
    static const char dos_prefix[] = "\\??\\pipe\\";
    static const char device_prefix[] = "\\Device\\NamedPipe\\";
    unsigned int count = 0;

    if (horizon_named_pipe_has_prefix( *name, *size, dos_prefix ))
        count = sizeof(dos_prefix) - 1;
    else if (horizon_named_pipe_has_prefix( *name, *size, device_prefix ))
        count = sizeof(device_prefix) - 1;
    if (count)
    {
        *name += count * sizeof(unsigned short);
        *size -= count * sizeof(unsigned short);
    }
}

static int horizon_named_pipe_name_equal( const struct horizon_server_object *object,
                                          const unsigned char *name, unsigned int size )
{
    const unsigned char *stored = object->name;
    unsigned int stored_size = object->name_len, i;

    horizon_named_pipe_name_tail( &stored, &stored_size );
    horizon_named_pipe_name_tail( &name, &size );
    if (!size || size != stored_size) return 0;
    for (i = 0; i < size; i += 2)
    {
        unsigned int a = stored[i] | (stored[i + 1] << 8);
        unsigned int b = name[i] | (name[i + 1] << 8);

        if (a >= 'A' && a <= 'Z') a += 'a' - 'A';
        if (b >= 'A' && b <= 'Z') b += 'a' - 'A';
        if (a != b) return 0;
    }
    return 1;
}

static struct horizon_server_object *horizon_server_find_named_pipe_locked(
    const unsigned char *name, unsigned int size )
{
    struct horizon_server_handle_entry *entry;
    struct horizon_server_object *connected = NULL;

    if (!size || (size & 1)) return NULL;
    for (entry = horizon_server_handles; entry; entry = entry->next)
    {
        struct horizon_server_object *object = entry->object;

        if (object->type != HORIZON_SERVER_OBJECT_NAMED_PIPE ||
            !(object->pipe_flags & HORIZON_NAMED_PIPE_SERVER_END) ||
            !horizon_named_pipe_name_equal( object, name, size ))
            continue;
        if (object->file_peer_fd != -1) return object;
        connected = object;
    }
    return connected;
}

/* Wine's server/named_pipe.c counts instances, not duplicated handles. */
static int horizon_pipe_instance_available( struct horizon_server_object *first,
                                         const unsigned char *name, unsigned int size )
{
    unsigned int count = 1;
    if (first->pipe_maxinstances == 0xffffffffu) return 1;
    if (first->pipe_maxinstances <= 1) return 0;
    for (struct horizon_server_handle_entry *h = horizon_server_handles; h; h = h->next)
    {
        struct horizon_server_handle_entry *prev;
        if (h->object == first || h->object->type != HORIZON_SERVER_OBJECT_NAMED_PIPE ||
            !(h->object->pipe_flags & HORIZON_NAMED_PIPE_SERVER_END) ||
            !horizon_named_pipe_name_equal( h->object, name, size )) continue;
        for (prev = horizon_server_handles; prev != h && prev->object != h->object; prev = prev->next) {}
        if (prev == h && ++count >= first->pipe_maxinstances) return 0;
    }
    return 1;
}

static int horizon_server_handle_create_named_pipe( struct horizon_server_connection *connection,
                                                    const unsigned char *message,
                                                    const unsigned char *data, unsigned int data_size )
{
    const struct create_named_pipe_request *request = (const void *)message;
    struct create_named_pipe_reply reply;
    struct horizon_server_handle_entry *entry = NULL;
    struct horizon_object_name name;
    unsigned int access;
    int duplex = request->sharing == (FILE_SHARE_READ | FILE_SHARE_WRITE);
    int messages = request->flags == (HORIZON_NAMED_PIPE_MESSAGE_STREAM_WRITE |
                                      HORIZON_NAMED_PIPE_MESSAGE_STREAM_READ);
    int fd[2] = {-1, -1};

    memset( &reply, 0, sizeof(reply) );
    reply.__header.error = horizon_server_parse_object_attributes( data, data_size, &name );
    access = horizon_file_map_access( request->access );
    if (!reply.__header.error && (!name.name_len || (name.name_len & 1) || !request->access ||
        !request->maxinstances || !request->sharing || (request->sharing & ~3u) ||
        (request->disposition != FILE_OPEN && request->disposition != FILE_CREATE &&
         request->disposition != FILE_OPEN_IF)))
        reply.__header.error = HORIZON_STATUS_INVALID_PARAMETER;
    /* Wine services uses an overlapped byte stream for its control channel,
     * while RPC uses overlapped message mode. Keep simplex pipes synchronous. */
    if (!reply.__header.error && (duplex ? (request->flags && !messages) :
        (request->maxinstances > 1 || request->flags || !(request->options & (0x10u | 0x20u)))))
        reply.__header.error = HORIZON_STATUS_NOT_SUPPORTED;
    if (!reply.__header.error && (request->sharing & FILE_SHARE_WRITE) && !(access & FILE_READ_DATA))
        reply.__header.error = HORIZON_STATUS_ACCESS_DENIED;
    if (!reply.__header.error && (request->sharing & FILE_SHARE_READ) && !(access & FILE_WRITE_DATA))
        reply.__header.error = HORIZON_STATUS_ACCESS_DENIED;
    if (!reply.__header.error && horizon_pipe_pair( fd, duplex, messages ) == -1)
        reply.__header.error = horizon_server_errno_status( errno );

    if (!reply.__header.error)
    {
        pthread_mutex_lock( &horizon_server_objects_mutex );
        struct horizon_server_object *existing = horizon_server_find_named_pipe_locked( name.name, name.name_len );
        if (existing && (request->disposition == FILE_CREATE || existing->file_sharing != request->sharing ||
            (existing->pipe_flags & ~HORIZON_NAMED_PIPE_SERVER_END) != request->flags))
            reply.__header.error = HORIZON_STATUS_ACCESS_DENIED;
        else if (existing && !horizon_pipe_instance_available( existing, name.name, name.name_len ))
            reply.__header.error = HORIZON_STATUS_INSTANCE_NOT_AVAILABLE;
        else if (!existing && request->disposition == FILE_OPEN)
            reply.__header.error = HORIZON_STATUS_OBJECT_NAME_NOT_FOUND;
        else if (!(entry = horizon_server_create_handle_locked( HORIZON_SERVER_OBJECT_NAMED_PIPE )))
            reply.__header.error = HORIZON_STATUS_NO_MEMORY;
        else if ((reply.__header.error = horizon_server_set_object_name( entry->object, &name )))
        {
            horizon_server_unlink_handle_locked( entry );
            free( entry );
            entry = NULL;
        }
        else
        {
            if (request->sharing == FILE_SHARE_WRITE)
            {
                entry->object->file_fd = fd[0];
                entry->object->file_peer_fd = fd[1];
            }
            else
            {
                entry->object->file_fd = fd[1];
                entry->object->file_peer_fd = fd[0];
            }
            fd[0] = fd[1] = -1;
            entry->object->file_access = access;
            entry->object->file_options = request->options;
            entry->object->file_sharing = request->sharing;
            entry->access = access;
            entry->object->pipe_server_pid = connection->pid;
            entry->object->pipe_flags = request->flags | HORIZON_NAMED_PIPE_SERVER_END;
            reply.handle = entry->handle;
            entry->object->pipe_maxinstances = existing ? existing->pipe_maxinstances : request->maxinstances;
            reply.created = !existing;
        }
        pthread_mutex_unlock( &horizon_server_objects_mutex );
    }
    if (fd[0] != -1) close( fd[0] );
    if (fd[1] != -1) close( fd[1] );
#ifdef __SWITCH2__
    if (request->sharing == (FILE_SHARE_READ | FILE_SHARE_WRITE))
    {
        static unsigned int count;
        if (__atomic_add_fetch(&count,1,__ATOMIC_RELAXED)<=16)
        {
            char line[200];
            snprintf(line,sizeof(line),"[PIPE] duplex flags=%x options=%x instances=%u in=%u out=%u status=%08x handle=%x",
                     request->flags,request->options,request->maxinstances,request->insize,request->outsize,
                     reply.__header.error,reply.handle);
            wine_nx_runtime_trace(line);
        }
    }
#endif
    return horizon_server_write_reply( connection->reply_fd, &reply, sizeof(reply), NULL, 0 );
}

static int horizon_server_handle_set_named_pipe_info( struct horizon_server_connection *connection,
                                                      const unsigned char *message )
{
    const struct set_named_pipe_info_request *request = (const void *)message;
    struct reply_header reply = {0};
    struct horizon_server_handle_entry *entry;

    pthread_mutex_lock( &horizon_server_objects_mutex );
    entry = horizon_server_find_handle_locked( request->handle );
    if (!entry) reply.error = HORIZON_STATUS_INVALID_HANDLE;
    else if (entry->object->type != HORIZON_SERVER_OBJECT_NAMED_PIPE)
        reply.error = HORIZON_STATUS_OBJECT_TYPE_MISMATCH;
    else if (request->flags & ~(HORIZON_NAMED_PIPE_MESSAGE_STREAM_READ |
                                HORIZON_NAMED_PIPE_NONBLOCKING_MODE))
        reply.error = HORIZON_STATUS_INVALID_PARAMETER;
    else if (request->flags != (entry->object->pipe_flags & HORIZON_NAMED_PIPE_MESSAGE_STREAM_READ))
        reply.error = HORIZON_STATUS_NOT_SUPPORTED;
    pthread_mutex_unlock( &horizon_server_objects_mutex );
    return horizon_server_write_reply( connection->reply_fd, &reply, sizeof(reply), NULL, 0 );
}

/* rpcrt4 uses an overlapped listener and hands off its connected handle to
 * a worker. Complete through Wine's existing APC/IOSB and event path. */
static unsigned int horizon_pipe_queue( struct horizon_server_connection *connection,
                                        const struct async_data *data, int kind, unsigned int size )
{
    struct horizon_server_handle_entry *entry;
    struct horizon_server_object *pipe;
    struct horizon_async *async;
    unsigned int status = HORIZON_STATUS_INVALID_HANDLE;
    pthread_mutex_lock( &horizon_server_objects_mutex );
    if (!(entry = horizon_server_find_handle_locked( data->handle ))) goto done;
    pipe = entry->object;
    status = HORIZON_STATUS_NOT_SUPPORTED;
    if (pipe->type != HORIZON_SERVER_OBJECT_NAMED_PIPE ||
        pipe->file_sharing != (FILE_SHARE_READ | FILE_SHARE_WRITE) ||
        (pipe->file_options & (0x10u | 0x20u))) goto done;
    if (kind == HORIZON_ASYNC_PIPE_LISTEN)
    {
        if (!(pipe->pipe_flags & HORIZON_NAMED_PIPE_SERVER_END))
        {
            status = HORIZON_STATUS_INVALID_DEVICE_REQUEST;
            goto done;
        }
        if (pipe->file_peer_fd == -1) { status = HORIZON_STATUS_PIPE_CONNECTED; goto done; }
    }
    else if (!(pipe->file_access & FILE_READ_DATA)) { status = HORIZON_STATUS_ACCESS_DENIED; goto done; }
    else if (pipe->file_peer_fd != -1) { status = HORIZON_STATUS_PIPE_DISCONNECTED; goto done; }
    if (data->event && (!(entry = horizon_server_find_handle_locked( data->event )) ||
                        entry->object->type != HORIZON_SERVER_OBJECT_EVENT))
    {
        status = HORIZON_STATUS_INVALID_HANDLE;
        goto done;
    }
    async = horizon_server_async_create_locked( connection, data, HORIZON_ASYNC_READ, kind );
    if (!async) { status = HORIZON_STATUS_NO_MEMORY; goto done; }
    if (kind == HORIZON_ASYNC_PIPE_LISTEN) async->listener = pipe;
    async->recv_len = size;
    async->state = HORIZON_ASYNC_QUEUED;
    async->pending = 1;
    status = HORIZON_STATUS_PENDING;
    horizon_report_async( "pending", async, status );
    if (kind == HORIZON_ASYNC_PIPE_READ && horizon_pipe_poll_read_locked( async ))
        horizon_sync_notify_async_locked();
done:
    pthread_mutex_unlock( &horizon_server_objects_mutex );
    if (status == HORIZON_STATUS_PENDING) horizon_sock_poller_start();
    return status;
}

static void horizon_pipe_connected_locked( struct horizon_server_object *pipe )
{
    struct horizon_async *async;
    int changed = 0;
    for (async = horizon_asyncs.head; async; async = async->next)
    {
        if (async->kind != HORIZON_ASYNC_PIPE_LISTEN || async->state != HORIZON_ASYNC_QUEUED) continue;
        if (async->listener != pipe) continue;
        async->listener = NULL;
        horizon_async_ready( &horizon_asyncs, async, HORIZON_STATUS_SUCCESS, horizon_async_now() );
        changed = 1;
    }
    if (changed) horizon_sync_notify_async_locked();
}

static int horizon_server_handle_open_file_object( struct horizon_server_connection *connection,
                                                   const unsigned char *message,
                                                   const unsigned char *data, unsigned int data_size )
{
    static const unsigned short afd_name[] = {'\\','D','e','v','i','c','e','\\','A','f','d'};
    const struct open_file_object_request *request = (const void *)message;
    struct open_file_object_reply reply;
    unsigned int chars = data_size / 2;
    int is_afd = 0;
    int is_nsi = horizon_nsi_device_name( data, data_size );

    memset( &reply, 0, sizeof(reply) );

    /* accept "\Device\Afd" and "\Device\Afd\..." in any case */
    if (chars >= 11)
    {
        unsigned int i;
        is_afd = 1;
        for (i = 0; i < 11 && is_afd; i++)
        {
            unsigned short c;
            memcpy( &c, data + 2 * i, sizeof(c) );
            if (c >= 'A' && c <= 'Z') c += 'a' - 'A';
            if (c != (afd_name[i] >= 'A' && afd_name[i] <= 'Z' ? afd_name[i] + 'a' - 'A' : afd_name[i]))
                is_afd = 0;
        }
        if (is_afd && chars > 11)
        {
            unsigned short c;
            memcpy( &c, data + 22, sizeof(c) );
            if (c != '\\') is_afd = 0;
        }
    }

    if (!is_afd && !is_nsi && !(data_size & 1))
    {
        struct horizon_server_object *pipe;

        pthread_mutex_lock( &horizon_server_objects_mutex );
        pipe = horizon_server_find_named_pipe_locked( data, data_size );
        if (pipe)
        {
            unsigned int access = horizon_file_map_access( request->access );
            struct horizon_server_handle_entry *entry = NULL;

            if (pipe->file_peer_fd == -1) reply.__header.error = HORIZON_STATUS_PIPE_NOT_AVAILABLE;
            else if (((access & FILE_READ_DATA) && !(pipe->file_sharing & FILE_SHARE_READ)) ||
                     ((access & (FILE_WRITE_DATA | FILE_APPEND_DATA)) &&
                      !(pipe->file_sharing & FILE_SHARE_WRITE)))
                reply.__header.error = HORIZON_STATUS_ACCESS_DENIED;
            else if (!(entry = horizon_server_create_handle_locked( HORIZON_SERVER_OBJECT_NAMED_PIPE )))
                reply.__header.error = HORIZON_STATUS_NO_MEMORY;
            else
            {
                entry->object->file_fd = pipe->file_peer_fd;
                pipe->file_peer_fd = -1;
                entry->object->file_access = access;
                entry->object->file_options = request->options;
                entry->object->file_sharing = pipe->file_sharing;
                entry->object->pipe_flags = pipe->pipe_flags & ~HORIZON_NAMED_PIPE_SERVER_END;
                reply.handle = entry->handle;
                entry->access = access;
                entry->object->pipe_server_pid = pipe->pipe_server_pid;
                entry->object->pipe_client_pid = pipe->pipe_client_pid = connection->pid;
                horizon_pipe_connected_locked( pipe );
            }
        }
        pthread_mutex_unlock( &horizon_server_objects_mutex );
        if (pipe)
            return horizon_server_write_reply( connection->reply_fd, &reply, sizeof(reply), NULL, 0 );
    }

    if (is_afd || is_nsi)
    {
        struct horizon_server_handle_entry *entry;

        pthread_mutex_lock( &horizon_server_objects_mutex );
        if ((entry = horizon_server_create_handle_locked( is_nsi ? HORIZON_SERVER_OBJECT_NSI : HORIZON_SERVER_OBJECT_SOCK )))
        {
            entry->object->file_access = request->access;
            entry->object->file_options = request->options;
            reply.handle = entry->handle;
        }
        else reply.__header.error = HORIZON_STATUS_NO_MEMORY;
        pthread_mutex_unlock( &horizon_server_objects_mutex );
        horizon_trace( "[server] open \\Device\\%s access=%#x options=%#x -> handle=%08x status=%08x\n",
                       is_nsi ? "Nsi" : "Afd", request->access, request->options, reply.handle, reply.__header.error );
    }
    else
    {
        reply.__header.error = HORIZON_STATUS_OBJECT_NAME_NOT_FOUND;
        if (chars && chars < 120)
        {
            char ascii[128];
            unsigned int i;
            for (i = 0; i < chars; i++)
            {
                unsigned short c;
                memcpy( &c, data + 2 * i, sizeof(c) );
                ascii[i] = (c >= 0x20 && c < 0x7f) ? (char)c : '?';
            }
            ascii[chars] = 0;
            horizon_trace( "[server] open_file_object '%s' -> not found\n", ascii );
        }
    }

    return horizon_server_write_reply( connection->reply_fd, &reply, sizeof(reply), NULL, 0 );
}

static unsigned int horizon_sock_ioctl_create( unsigned int handle, const unsigned char *data,
                                               unsigned int data_size )
{
    struct horizon_server_object *object;
    int params[4]; /* family, type, protocol, flags (WS values) */
    unsigned int status;
    int fd, type, protocol;

    if (data_size < sizeof(params)) return HORIZON_STATUS_INVALID_PARAMETER;
    memcpy( params, data, sizeof(params) );

    /* AF_INET6 is an IPv4 socket underneath: Horizon has no IPv6, and what a
     * Windows program reaches through one is IPv4 (horizon_sockaddr.h). */
    if (params[0] != HORIZON_WS_AF_INET && params[0] != HORIZON_WS_AF_INET6)
    {
        horizon_trace( "[server] WINE_CREATE family=%d unsupported\n", params[0] );
        return HORIZON_STATUS_NOT_SUPPORTED;
    }
    switch (params[1])
    {
        case 1: type = SOCK_STREAM; break;
        case 2: type = SOCK_DGRAM; break;
        default: return HORIZON_STATUS_NOT_SUPPORTED;
    }
    protocol = params[2]; /* 0 / IPPROTO_TCP / IPPROTO_UDP share values */

    if ((fd = socket( AF_INET, type, protocol )) == -1)
        return horizon_sock_errno_status( errno );
    fcntl( fd, F_SETFL, O_NONBLOCK );

    pthread_mutex_lock( &horizon_server_objects_mutex );
    status = horizon_server_find_sock_locked( handle, &object );
    if (!status)
    {
        if (object->file_fd != -1) close( object->file_fd );
        object->file_fd = fd;
        object->sock_nonblocking = 0;
        object->sock_bound = 0;
        object->sock_family = params[0];
        object->sock_type = params[1];
        object->sock_protocol = params[2];
        /* Windows makes an IPv6 socket IPv6 only until told otherwise. */
        object->sock_v6only = params[0] == HORIZON_WS_AF_INET6;
    }
    pthread_mutex_unlock( &horizon_server_objects_mutex );

    if (status) close( fd );
    horizon_trace( "[server] WINE_CREATE handle=%08x family=%d type=%d proto=%d -> fd=%d status=%08x\n",
                   handle, params[0], params[1], params[2], fd, status );
    return status;
}

/* connect() and ConnectEx: struct afd_connect_params, then the address, then
 * the data ConnectEx sends once connected. connect() is synchronous: on a
 * nonblocking socket it says WSAEWOULDBLOCK and the program waits for
 * FD_CONNECT. ConnectEx is not: as server/sock.c does, a connection still
 * being made goes pending and is finished by the poller. */
static unsigned int horizon_sock_ioctl_connect( struct horizon_server_connection *connection,
                                                const struct async_data *async_data,
                                                const unsigned char *data, unsigned int data_size )
{
    unsigned int handle = async_data->handle;
    struct sockaddr_in sa;
    unsigned int status, send_len;
    int addr_len, synchronous, fd, nonblocking, ret, err;

    if (data_size < 8 + 16) return HORIZON_STATUS_INVALID_PARAMETER;
    memcpy( &addr_len, data, sizeof(addr_len) );
    memcpy( &synchronous, data + 4, sizeof(synchronous) );
    if (addr_len < 0 || 8u + (unsigned int)addr_len > data_size) return HORIZON_STATUS_INVALID_PARAMETER;
    send_len = data_size - 8 - addr_len;

    if ((status = horizon_server_get_sock_fd( handle, &fd, &nonblocking ))) return status;
    {
        struct horizon_server_object *object;
        int v6only = 0, datagram = 0;

        pthread_mutex_lock( &horizon_server_objects_mutex );
        if (!horizon_server_find_sock_locked( handle, &object ))
        {
            v6only = object->sock_v6only;
            datagram = object->sock_type == 2; /* SOCK_DGRAM */
        }
        pthread_mutex_unlock( &horizon_server_objects_mutex );
        if ((status = horizon_ws_sockaddr_to_unix_for( data + 8, addr_len, &sa, v6only, 1 ))) return status;
        /* Windows and Linux connect a UDP socket to port 0; Horizon's bsd
         * service refuses it (EADDRNOTAVAIL). Wine's GetBestRoute2 does exactly
         * that to learn the source address for a destination, and without it
         * Steam's client finds no local address and never goes online. Nothing
         * is sent by connecting a UDP socket, so port 9 (discard) stands in. */
        if (datagram && !sa.sin_port) sa.sin_port = __builtin_bswap16( 9 );
    }

    if (!synchronous) nonblocking = 1;
    if (!nonblocking) fcntl( fd, F_SETFL, 0 );
    ret = connect( fd, (struct sockaddr *)&sa, sizeof(sa) );
    err = ret ? errno : 0;
    status = ret ? horizon_sock_errno_status( err ) : HORIZON_STATUS_SUCCESS;
    if (!nonblocking) fcntl( fd, F_SETFL, O_NONBLOCK );

    if (!synchronous && !ret && send_len) send( fd, data + 8 + addr_len, send_len, 0 );
    if (!synchronous && ret && (err == EINPROGRESS || err == EALREADY || err == EWOULDBLOCK))
    {
        struct horizon_async *async;

        pthread_mutex_lock( &horizon_server_objects_mutex );
        if (!(async = horizon_server_async_create_locked( connection, async_data, HORIZON_ASYNC_WRITE,
                                                          HORIZON_ASYNC_CONNECT )))
            status = HORIZON_STATUS_NO_MEMORY;
        else
        {
            if (send_len && (async->out = malloc( send_len )))
            {
                memcpy( async->out, data + 8 + addr_len, send_len );
                async->recv_len = send_len;
            }
            async->state = HORIZON_ASYNC_QUEUED;
            async->pending = 1;
            status = HORIZON_STATUS_PENDING;
            horizon_report_async( "pending", async, status );
        }
        pthread_mutex_unlock( &horizon_server_objects_mutex );
        if (status == HORIZON_STATUS_PENDING) horizon_sock_poller_start();
    }

    horizon_trace( "[server] WINE_CONNECT handle=%08x fd=%d port=%u nonblocking=%d synchronous=%d ret=%d errno=%d -> status=%08x\n",
                   handle, fd, (unsigned)((data[10] << 8) | data[11]), nonblocking, synchronous, ret, err, status );
    return status;
}

static unsigned int horizon_sock_ioctl_poll( unsigned int handle, const unsigned char *data,
                                             unsigned int data_size, unsigned char *out,
                                             unsigned int out_max, unsigned int *out_size )
{
    long long timeout;
    unsigned int count, i, signaled = 0;
    struct pollfd pfds[64];
    struct { unsigned long long socket; int flags; int status; } entry;
    int timeout_ms, ret;

    (void)handle;
    *out_size = 0;
    if (data_size < 16) return HORIZON_STATUS_INVALID_PARAMETER;
    memcpy( &timeout, data, sizeof(timeout) );
    memcpy( &count, data + 8, sizeof(count) );
    if (!count || count > 64 || data_size < 16 + count * 16) return HORIZON_STATUS_INVALID_PARAMETER;
    if (out_max < 16 + count * 16) return HORIZON_STATUS_BUFFER_TOO_SMALL;

    for (i = 0; i < count; i++)
    {
        unsigned int status;
        int fd = -1;

        memcpy( &entry, data + 16 + i * 16, sizeof(entry) );
        status = horizon_server_get_sock_fd( (unsigned int)entry.socket, &fd, NULL );
        pfds[i].fd = status ? -1 : fd;
        pfds[i].events = 0;
        pfds[i].revents = 0;
        if (entry.flags & (HORIZON_AFD_POLL_READ | HORIZON_AFD_POLL_ACCEPT)) pfds[i].events |= POLLIN;
        if (entry.flags & (HORIZON_AFD_POLL_WRITE | HORIZON_AFD_POLL_CONNECT)) pfds[i].events |= POLLOUT;
        if (entry.flags & HORIZON_AFD_POLL_OOB) pfds[i].events |= POLLPRI;
    }

    if (timeout == 0x7fffffffffffffffLL) timeout_ms = -1;
    else if (timeout < 0)
    {
        unsigned long long ticks = (unsigned long long)(-(timeout + 1)) + 1;
        unsigned long long ms = (ticks + 9999) / 10000;
        timeout_ms = ms > 0x7fffffff ? 0x7fffffff : (int)ms;
    }
    else if (timeout == 0)
    {
        timeout_ms = 0;
    }
    else
    {
        LARGE_INTEGER now;
        NtQuerySystemTime( &now );
        if (now.QuadPart >= timeout) timeout_ms = 0;
        else
        {
            unsigned long long ms = ((unsigned long long)(timeout - now.QuadPart) + 9999) / 10000;
            timeout_ms = ms > 0x7fffffff ? 0x7fffffff : (int)ms;
        }
    }

    while ((ret = poll( pfds, count, timeout_ms )) == -1 && errno == EINTR) {}
    if (ret == -1) return horizon_sock_errno_status( errno );

    memcpy( out, data, 16 ); /* timeout/exclusive preserved */
    for (i = 0; i < count; i++)
    {
        int flags = 0;

        memcpy( &entry, data + 16 + i * 16, sizeof(entry) );
        if (pfds[i].fd == -1) flags = HORIZON_AFD_POLL_CLOSE;
        else
        {
            if (pfds[i].revents & POLLIN) flags |= entry.flags & (HORIZON_AFD_POLL_READ | HORIZON_AFD_POLL_ACCEPT);
            if (pfds[i].revents & POLLOUT) flags |= entry.flags & (HORIZON_AFD_POLL_WRITE | HORIZON_AFD_POLL_CONNECT);
            if (pfds[i].revents & POLLPRI) flags |= entry.flags & HORIZON_AFD_POLL_OOB;
            if (pfds[i].revents & POLLHUP) flags |= entry.flags & HORIZON_AFD_POLL_HUP;
            if (pfds[i].revents & POLLNVAL) flags |= HORIZON_AFD_POLL_CLOSE;
            if (pfds[i].revents & POLLERR)
            {
                int err = 0;
                socklen_t err_len = sizeof(err);
                getsockopt( pfds[i].fd, SOL_SOCKET, SO_ERROR, &err, &err_len );
                flags |= entry.flags & (HORIZON_AFD_POLL_CONNECT_ERR | HORIZON_AFD_POLL_HUP);
                if (!flags && (entry.flags & HORIZON_AFD_POLL_READ)) flags = HORIZON_AFD_POLL_READ;
                entry.status = (int)horizon_sock_errno_status( err );
            }
        }
        if (!flags) continue;
        entry.flags = flags;
        if (!(pfds[i].revents & POLLERR)) entry.status = 0;
        memcpy( out + 16 + signaled * 16, &entry, sizeof(entry) );
        signaled++;
    }
    if (ret > 0 && !signaled && timeout_ms != 0)
    {
        int sleep_ms = (timeout_ms < 0 || timeout_ms > 10) ? 10 : timeout_ms;
        struct timespec ts = { 0, (long)sleep_ms * 1000000L };
        nanosleep( &ts, NULL );
    }
    memcpy( out + 8, &signaled, sizeof(signaled) );
    *out_size = 16 + signaled * 16;
    return HORIZON_STATUS_SUCCESS;
}

/* IOCTL_AFD_BIND carries struct afd_bind_params: a field Windows itself does
 * not read, then the sockaddr. As wineserver does, the reply is the address the
 * socket ended up on — the requested address with the port the kernel chose,
 * which is what ws2_32 keeps for getsockname. */
static unsigned int horizon_sock_ioctl_bind( unsigned int handle, const unsigned char *data,
                                             unsigned int data_size, unsigned char *out,
                                             unsigned int out_max, unsigned int *out_size )
{
    struct horizon_server_object *object;
    struct sockaddr_in sa, bound;
    socklen_t bound_len = sizeof(bound);
    unsigned int status;
    int fd = -1;

    int family = HORIZON_WS_AF_INET;

    if (data_size < 4 + 16) return HORIZON_STATUS_INVALID_PARAMETER;
    if ((status = horizon_ws_sockaddr_to_unix( data + 4, data_size - 4, &sa ))) return status;

    pthread_mutex_lock( &horizon_server_objects_mutex );
    status = horizon_server_find_sock_locked( handle, &object );
    if (!status && object->file_fd == -1) status = HORIZON_STATUS_INVALID_HANDLE;
    if (!status && object->sock_bound) status = HORIZON_STATUS_ADDRESS_ALREADY_ASSOCIATED;
    if (!status)
    {
        fd = object->file_fd;
        if (object->sock_family) family = object->sock_family;
    }
    pthread_mutex_unlock( &horizon_server_objects_mutex );
    if (status) return status;

    if (bind( fd, (struct sockaddr *)&sa, sizeof(sa) ) == -1)
    {
        status = horizon_sock_errno_status( errno );
        horizon_trace( "[server] AFD_BIND handle=%08x fd=%d port=%u errno=%d -> status=%08x\n",
                       handle, fd, (unsigned)((data[6] << 8) | data[7]), errno, status );
        return status;
    }

    pthread_mutex_lock( &horizon_server_objects_mutex );
    if (!horizon_server_find_sock_locked( handle, &object )) object->sock_bound = 1;
    pthread_mutex_unlock( &horizon_server_objects_mutex );

    if (getsockname( fd, (struct sockaddr *)&bound, &bound_len ) == -1) bound = sa;
    else bound.sin_addr = sa.sin_addr;
    /* A buffer too small for the address is not an error; Windows binds anyway. */
    *out_size = horizon_ws_sockaddr_from_unix_as( &bound, family, out, out_max );
    horizon_trace( "[server] AFD_BIND handle=%08x fd=%d port=%u -> bound port=%u\n", handle, fd,
                   (unsigned)((data[6] << 8) | data[7]),
                   (unsigned)((((const unsigned char *)&bound.sin_port)[0] << 8) |
                              ((const unsigned char *)&bound.sin_port)[1]) );
    return HORIZON_STATUS_SUCCESS;
}

/* The socket options set before a bind. Each carries its value alone, except
 * SO_LINGER, whose Windows LINGER is two 16-bit fields where BSD has two ints. */
static unsigned int horizon_sock_ioctl_setsockopt( unsigned int code, unsigned int handle,
                                                   const unsigned char *data, unsigned int data_size )
{
    int fd, level = SOL_SOCKET, option, value = 0;
    socklen_t optlen = sizeof(value);
    struct linger linger_value;
    const void *optval = &value;
    unsigned int status;

    switch (code)
    {
    case HORIZON_IOCTL_AFD_WINE_SET_SO_BROADCAST: option = SO_BROADCAST; break;
    case HORIZON_IOCTL_AFD_WINE_SET_SO_RCVBUF:    option = SO_RCVBUF; break;
    case HORIZON_IOCTL_AFD_WINE_SET_SO_SNDBUF:    option = SO_SNDBUF; break;
    case HORIZON_IOCTL_AFD_WINE_SET_IP_HDRINCL:   level = IPPROTO_IP; option = IP_HDRINCL; break;
    case HORIZON_IOCTL_AFD_WINE_SET_SO_KEEPALIVE: option = SO_KEEPALIVE; break;
    case HORIZON_IOCTL_AFD_WINE_SET_SO_OOBINLINE: option = SO_OOBINLINE; break;
    /* Asio's acceptor sets this before it binds, and gives up if it fails. */
    case HORIZON_IOCTL_AFD_WINE_SET_SO_REUSEADDR: option = SO_REUSEADDR; break;
    case HORIZON_IOCTL_AFD_WINE_SET_TCP_NODELAY:  level = IPPROTO_TCP; option = TCP_NODELAY; break;
    default:                                      option = SO_LINGER; break;
    }

    if (option == SO_LINGER)
    {
        unsigned short onoff, seconds;

        if (data_size < 4) return HORIZON_STATUS_INVALID_PARAMETER;
        memcpy( &onoff, data, sizeof(onoff) );
        memcpy( &seconds, data + 2, sizeof(seconds) );
        memset( &linger_value, 0, sizeof(linger_value) );
        linger_value.l_onoff = onoff;
        linger_value.l_linger = seconds;
        optval = &linger_value;
        optlen = sizeof(linger_value);
    }
    else
    {
        if (data_size < sizeof(value)) return HORIZON_STATUS_INVALID_PARAMETER;
        memcpy( &value, data, sizeof(value) );
        /* Windows takes a buffer size of 0 (send or receive straight from the
         * program's buffers); the console's sockets refuse it, as macOS does,
         * where Wine's server also accepts it without passing it on. Steam's
         * client sets SO_SNDBUF 0 on every socket and drops the socket when
         * that fails. */
        if (!value && (option == SO_SNDBUF || option == SO_RCVBUF))
        {
            horizon_trace( "[server] setsockopt handle=%08x option=%d value=0 accepted without the socket\n",
                           handle, option );
            return HORIZON_STATUS_SUCCESS;
        }
    }

    if ((status = horizon_server_get_sock_fd( handle, &fd, NULL ))) return status;
    if (setsockopt( fd, level, option, optval, optlen ) == -1)
        status = horizon_sock_errno_status( errno );
    else
        status = HORIZON_STATUS_SUCCESS;
    horizon_trace( "[server] setsockopt handle=%08x fd=%d level=%d option=%d value=%d -> status=%08x\n",
                   handle, fd, level, option, value, status );
    return status;
}

/* The options getsockopt reads as an int. */
static unsigned int horizon_sock_ioctl_getsockopt( unsigned int code, unsigned int handle,
                                                   unsigned char *out, unsigned int out_max, unsigned int *out_size )
{
    int fd, level = SOL_SOCKET, option, value = 0;
    socklen_t optlen = sizeof(value);
    unsigned int status;

    switch (code)
    {
    case HORIZON_IOCTL_AFD_WINE_GET_SO_BROADCAST: option = SO_BROADCAST; break;
    case HORIZON_IOCTL_AFD_WINE_GET_SO_KEEPALIVE: option = SO_KEEPALIVE; break;
    case HORIZON_IOCTL_AFD_WINE_GET_SO_OOBINLINE: option = SO_OOBINLINE; break;
    case HORIZON_IOCTL_AFD_WINE_GET_SO_RCVBUF:    option = SO_RCVBUF; break;
    case HORIZON_IOCTL_AFD_WINE_GET_SO_REUSEADDR: option = SO_REUSEADDR; break;
    case HORIZON_IOCTL_AFD_WINE_GET_SO_SNDBUF:    option = SO_SNDBUF; break;
    default:                                      level = IPPROTO_TCP; option = TCP_NODELAY; break;
    }
    if (out_max < sizeof(value)) return HORIZON_STATUS_BUFFER_TOO_SMALL;
    if ((status = horizon_server_get_sock_fd( handle, &fd, NULL ))) return status;
    if (getsockopt( fd, level, option, &value, &optlen ) == -1) return horizon_sock_errno_status( errno );
    if (level == SOL_SOCKET && option != SO_RCVBUF && option != SO_SNDBUF) value = !!value;
    memcpy( out, &value, sizeof(value) );
    *out_size = sizeof(value);
    return HORIZON_STATUS_SUCCESS;
}

/* SO_RCVTIMEO and SO_SNDTIMEO, which server/sock.c keeps for the socket and
 * nothing here waits on yet: a program that sets them (Steam's client sets 60
 * seconds on its sockets) only needs them taken and read back. */
static unsigned int horizon_sock_ioctl_timeout( unsigned int code, unsigned int handle,
                                                const unsigned char *in, unsigned int in_size,
                                                unsigned char *out, unsigned int out_max, unsigned int *out_size )
{
    struct horizon_server_object *object;
    unsigned int status, value = 0;
    int set = code == HORIZON_IOCTL_AFD_WINE_SET_SO_RCVTIMEO || code == HORIZON_IOCTL_AFD_WINE_SET_SO_SNDTIMEO;
    int receive = code == HORIZON_IOCTL_AFD_WINE_SET_SO_RCVTIMEO || code == HORIZON_IOCTL_AFD_WINE_GET_SO_RCVTIMEO;

    if (set && in_size < sizeof(value)) return HORIZON_STATUS_INVALID_PARAMETER;
    if (!set && out_max < sizeof(value)) return HORIZON_STATUS_BUFFER_TOO_SMALL;
    if (set) memcpy( &value, in, sizeof(value) );
    pthread_mutex_lock( &horizon_server_objects_mutex );
    if (!(status = horizon_server_find_sock_locked( handle, &object )))
    {
        unsigned int *field = receive ? &object->sock_rcvtimeo : &object->sock_sndtimeo;

        if (set) *field = value;
        else value = *field;
    }
    pthread_mutex_unlock( &horizon_server_objects_mutex );
    if (!status && !set)
    {
        memcpy( out, &value, sizeof(value) );
        *out_size = sizeof(value);
    }
    return status;
}

/* What the program opened the socket as, kept by the server since the socket
 * underneath is IPv4 whatever it asked for: GET_INFO (getsockopt's
 * SO_PROTOCOL_INFO, WSADuplicateSocket) and IPV6_V6ONLY, which the client
 * cannot ask an IPv4 socket about. As on Windows, V6ONLY belongs to IPv6
 * sockets and is set before the bind; wineserver's client lets it be set on
 * an unbound IPv4 socket and does nothing. */
static unsigned int horizon_sock_ioctl_family( unsigned int code, unsigned int handle,
                                               const unsigned char *in, unsigned int in_size,
                                               unsigned char *out, unsigned int out_max, unsigned int *out_size )
{
    struct horizon_server_object *object;
    unsigned int status;
    int value, info[3];

    pthread_mutex_lock( &horizon_server_objects_mutex );
    status = horizon_server_find_sock_locked( handle, &object );
    if (status) goto done;
    switch (code)
    {
    case HORIZON_IOCTL_AFD_WINE_GET_INFO:
        if (out_max < sizeof(info)) { status = HORIZON_STATUS_BUFFER_TOO_SMALL; break; }
        info[0] = object->sock_family ? object->sock_family : HORIZON_WS_AF_INET;
        info[1] = object->sock_type;
        info[2] = object->sock_protocol;
        memcpy( out, info, sizeof(info) );
        *out_size = sizeof(info);
        break;
    case HORIZON_IOCTL_AFD_WINE_GET_IPV6_V6ONLY:
        if (object->sock_family != HORIZON_WS_AF_INET6) { status = HORIZON_STATUS_INVALID_PARAMETER; break; }
        if (out_max < sizeof(value)) { status = HORIZON_STATUS_BUFFER_TOO_SMALL; break; }
        value = object->sock_v6only;
        memcpy( out, &value, sizeof(value) );
        *out_size = sizeof(value);
        break;
    default:
        if (in_size < sizeof(value)) { status = HORIZON_STATUS_INVALID_PARAMETER; break; }
        memcpy( &value, in, sizeof(value) );
        if (object->sock_family != HORIZON_WS_AF_INET6)
        {
            if (object->sock_bound) status = HORIZON_STATUS_INVALID_PARAMETER;
            break;
        }
        if (object->sock_bound) { status = HORIZON_STATUS_INVALID_PARAMETER; break; }
        object->sock_v6only = !!value;
        break;
    }
done:
    pthread_mutex_unlock( &horizon_server_objects_mutex );
    return status;
}

/* listen(): server/sock.c refuses a socket that was never bound. */
static unsigned int horizon_sock_ioctl_listen( unsigned int handle, const unsigned char *data, unsigned int data_size )
{
    struct horizon_server_object *object;
    int params[3]; /* unknown, backlog, unknown */
    unsigned int status;
    int fd = -1;

    if (data_size < sizeof(params)) return HORIZON_STATUS_INVALID_PARAMETER;
    memcpy( params, data, sizeof(params) );
    pthread_mutex_lock( &horizon_server_objects_mutex );
    status = horizon_server_find_sock_locked( handle, &object );
    if (!status && (object->file_fd == -1 || !object->sock_bound)) status = HORIZON_STATUS_INVALID_PARAMETER;
    if (!status) fd = object->file_fd;
    pthread_mutex_unlock( &horizon_server_objects_mutex );
    if (!status && listen( fd, params[1] ) == -1) status = horizon_sock_errno_status( errno );
    horizon_trace( "[server] LISTEN handle=%08x backlog=%d -> %08x\n", handle, params[1], status );
    return status;
}

/* accept(): a connection that is there is taken at once; with none, a
 * nonblocking socket says so and a blocking one waits, as an async that the
 * poller finishes and ws2_32 waits for on its event. */
static unsigned int horizon_sock_ioctl_accept( struct horizon_server_connection *connection,
                                               const struct async_data *data,
                                               unsigned char *out, unsigned int out_max, unsigned int *out_size )
{
    struct horizon_server_handle_entry *entry;
    struct horizon_server_object *listener;
    struct horizon_async *async;
    unsigned int status;
    int fd;

    if (out_max < sizeof(entry->handle)) return HORIZON_STATUS_BUFFER_TOO_SMALL;
    pthread_mutex_lock( &horizon_server_objects_mutex );
    if (!(status = horizon_server_find_sock_locked( data->handle, &listener )))
    {
        if (listener->file_fd == -1) status = HORIZON_STATUS_INVALID_PARAMETER;
        else if ((fd = accept( listener->file_fd, NULL, NULL )) != -1)
        {
            fcntl( fd, F_SETFL, O_NONBLOCK );
            if ((entry = horizon_server_accepted_sock_locked( listener, fd )))
            {
                memcpy( out, &entry->handle, sizeof(entry->handle) );
                *out_size = sizeof(entry->handle);
            }
            else
            {
                close( fd );
                status = HORIZON_STATUS_NO_MEMORY;
            }
        }
        else if (errno != EAGAIN && errno != EWOULDBLOCK) status = horizon_sock_errno_status( errno );
        else if (listener->sock_nonblocking) status = HORIZON_STATUS_DEVICE_NOT_READY;
        else if (!(async = horizon_server_async_create_locked( connection, data, HORIZON_ASYNC_READ,
                                                               HORIZON_ASYNC_ACCEPT )))
            status = HORIZON_STATUS_NO_MEMORY;
        else
        {
            async->state = HORIZON_ASYNC_QUEUED;
            async->pending = 1;
            status = HORIZON_STATUS_PENDING;
            horizon_report_async( "pending", async, status );
        }
    }
    pthread_mutex_unlock( &horizon_server_objects_mutex );
    if (status == HORIZON_STATUS_PENDING) horizon_sock_poller_start();
    return status;
}

/* AcceptEx: always pending, as server/sock.c queues it, into a socket that
 * was made for it and never bound. out_size is the whole buffer the program
 * gave: the first data, then room for the two addresses. */
static unsigned int horizon_sock_ioctl_accept_into( struct horizon_server_connection *connection,
                                                    const struct async_data *data,
                                                    const unsigned char *in, unsigned int in_size,
                                                    unsigned int out_size )
{
    struct horizon_server_object *listener, *target;
    unsigned int params[3]; /* accept_handle, recv_len, local_len */
    unsigned int local_at, remote_at, remote_len;
    struct horizon_async *async;
    unsigned int status;

    if (in_size < sizeof(params)) return HORIZON_STATUS_INVALID_PARAMETER;
    memcpy( params, in, sizeof(params) );
    if (!horizon_async_accept_layout( out_size, params[1], params[2], &local_at, &remote_at, &remote_len ))
        return HORIZON_STATUS_BUFFER_TOO_SMALL;
    pthread_mutex_lock( &horizon_server_objects_mutex );
    if (!(status = horizon_server_find_sock_locked( data->handle, &listener )) &&
        !(status = horizon_server_find_sock_locked( params[0], &target )))
    {
        if (listener->file_fd == -1 || target->file_fd == -1 || target->sock_bound)
            status = HORIZON_STATUS_INVALID_PARAMETER;
        else if (!(async = horizon_server_async_create_locked( connection, data, HORIZON_ASYNC_READ,
                                                               HORIZON_ASYNC_ACCEPT_INTO )))
            status = HORIZON_STATUS_NO_MEMORY;
        else
        {
            async->accept_into = horizon_server_find_handle_locked( params[0] )->handle;
            async->recv_len = params[1];
            async->local_len = params[2];
            async->out_size = out_size;
            async->state = HORIZON_ASYNC_QUEUED;
            async->pending = 1;
            status = HORIZON_STATUS_PENDING;
            horizon_report_async( "pending", async, status );
        }
    }
    pthread_mutex_unlock( &horizon_server_objects_mutex );
    if (status == HORIZON_STATUS_PENDING) horizon_sock_poller_start();
    return status;
}

/* An ioctl done at once is told as server/async.c tells any operation that
 * ends directly: the event it gave is reset when it starts and set when it
 * is done, and on a socket tied to a port a packet goes there unless the
 * socket skips that. ConnectEx that connects at once returns TRUE, and Asio
 * then waits for that packet like any other. */
static void horizon_server_ioctl_start( const struct async_data *data )
{
    struct horizon_server_handle_entry *event;

    if (!data->event) return;
    pthread_mutex_lock( &horizon_server_objects_mutex );
    if ((event = horizon_server_find_handle_locked( data->event )) &&
        event->object->type == HORIZON_SERVER_OBJECT_EVENT)
        event->object->event.signaled = 0;
    pthread_mutex_unlock( &horizon_server_objects_mutex );
}

static unsigned int horizon_server_find_io_object_locked( unsigned int handle, struct horizon_server_object **object );

static void horizon_server_ioctl_done( unsigned int tid, const struct async_data *data,
                                       unsigned int status, unsigned int information )
{
    struct horizon_server_object *sock = NULL;
    struct horizon_async async;
    struct horizon_server_handle_entry *event;

    if (HORIZON_NT_ERROR( status ) || (!data->event && !data->apc && !data->apc_context)) return;
    memset( &async, 0, sizeof(async) );
    async.owner_tid = tid;
    async.sock = data->handle;
    async.data = *data;
    pthread_mutex_lock( &horizon_server_objects_mutex );
    if (!horizon_server_find_io_object_locked( data->handle, &sock ) && sock->file_completion)
    {
        async.port = sock->file_completion;
        async.port_key = sock->file_completion_key;
        async.port_flags = sock->file_completion_flags;
    }
    /* Synchronous ioctl results borrow both targets under the object lock. */
    if (data->event && (event = horizon_server_find_handle_locked( data->event )) &&
        event->object->type == HORIZON_SERVER_OBJECT_EVENT)
        async.event = event->object;
    horizon_async_finish_locked( &async, status, information );
    pthread_mutex_unlock( &horizon_server_objects_mutex );
}

static int horizon_server_handle_nsi_ioctl( struct horizon_server_connection *connection,
                                           const struct ioctl_request *request,
                                           const unsigned char *data, unsigned int data_size )
{
    struct ioctl_reply reply = {0};
    struct horizon_server_object *object;
    void *output = NULL;
    unsigned int size = 0;
    int result;

    pthread_mutex_lock( &horizon_server_objects_mutex );
    reply.__header.error = horizon_server_find_typed_object_locked( request->async.handle,
                                                                  HORIZON_SERVER_OBJECT_NSI, &object );
    pthread_mutex_unlock( &horizon_server_objects_mutex );
    if (reply.__header.error)
        return horizon_server_write_reply( connection->reply_fd, &reply, sizeof(reply), NULL, 0 );
    horizon_server_ioctl_start( &request->async );
    if (request->code == 0x00121010) /* IOCTL_NSIPROXY_WINE_CHANGE_NOTIFICATION */
    {
        /* NotifyAddrChange: the console's addresses do not change under a
         * running program, so the request stays pending, as it does on a
         * desktop whose network is steady. Refusing it made callers that
         * watch for network changes give up on the network. */
        reply.__header.error = HORIZON_STATUS_PENDING;
        return horizon_server_write_reply( connection->reply_fd, &reply, sizeof(reply), NULL, 0 );
    }
    reply.__header.error = horizon_nsi_ioctl( request->code, data, data_size, &output,
                                           request->__header.reply_size, &size );
    reply.__header.reply_size = size;
    horizon_server_ioctl_done( connection->tid, &request->async, reply.__header.error, size );
    result = horizon_server_write_reply( connection->reply_fd, &reply, sizeof(reply), output, size );
    free( output );
    return result;
}

#include "horizon_pipe_query.h"

static int horizon_server_handle_ioctl( struct horizon_server_connection *connection,
                                        const unsigned char *message,
                                        const unsigned char *data, unsigned int data_size )
{
    const struct ioctl_request *request = (const void *)message;
    struct ioctl_reply reply;
    unsigned int handle = request->async.handle;
    unsigned char out[1056]; /* >= 16 + 64*16 for poll */
    unsigned int out_size = 0;
    unsigned int out_max = request->__header.reply_size;
    unsigned int status;

    if ((request->code & 0xfffff000) == 0x00121000) /* Wine's private NSI ioctls */
        return horizon_server_handle_nsi_ioctl( connection, request, data, data_size );

    if (out_max > sizeof(out)) out_max = sizeof(out);
    memset( &reply, 0, sizeof(reply) );
    horizon_server_ioctl_start( &request->async );

    switch (request->code)
    {
    case HORIZON_FSCTL_PIPE_GET_CONNECTION_ATTRIBUTE:
    case HORIZON_FSCTL_PIPE_PEEK:
    {
        struct horizon_server_handle_entry *entry;
        unsigned char *buffer = out;
        int result;
        if (request->code == HORIZON_FSCTL_PIPE_PEEK)
            out_max = min( request->__header.reply_size, HORIZON_PIPE_BUFFER_SIZE + 16u );
        if (out_max > sizeof(out) && !(buffer = malloc( out_max )))
        {
            status = HORIZON_STATUS_NO_MEMORY;
            break;
        }
        pthread_mutex_lock( &horizon_server_objects_mutex );
        if (!(entry = horizon_server_find_handle_locked( handle ))) status = HORIZON_STATUS_INVALID_HANDLE;
        else if (request->code == HORIZON_FSCTL_PIPE_PEEK && !(entry->access & FILE_READ_DATA))
            status = HORIZON_STATUS_ACCESS_DENIED;
        else status = horizon_pipe_query_locked( entry->object, request->code, data, data_size,
                                                  buffer, out_max, &out_size );
        pthread_mutex_unlock( &horizon_server_objects_mutex );
        horizon_server_ioctl_done( connection->tid, &request->async, status, out_size );
        reply.__header.error = status;
        reply.__header.reply_size = out_size;
        result = horizon_server_write_reply( connection->reply_fd, &reply, sizeof(reply), buffer, out_size );
        if (buffer != out) free( buffer );
        return result;
    }

    case HORIZON_FSCTL_PIPE_LISTEN:
        status = horizon_pipe_queue( connection, &request->async, HORIZON_ASYNC_PIPE_LISTEN, 0 );
        break;

    case HORIZON_IOCTL_AFD_WINE_CREATE:
        status = horizon_sock_ioctl_create( handle, data, data_size );
        break;

    case HORIZON_IOCTL_AFD_WINE_CONNECT:
        status = horizon_sock_ioctl_connect( connection, &request->async, data, data_size );
        break;

    case HORIZON_IOCTL_AFD_LISTEN:
        status = horizon_sock_ioctl_listen( handle, data, data_size );
        break;

    case HORIZON_IOCTL_AFD_WINE_GET_INFO:
    case HORIZON_IOCTL_AFD_WINE_GET_IPV6_V6ONLY:
    case HORIZON_IOCTL_AFD_WINE_SET_IPV6_V6ONLY:
        status = horizon_sock_ioctl_family( request->code, handle, data, data_size, out, out_max, &out_size );
        break;

    case HORIZON_IOCTL_AFD_WINE_ACCEPT:
        status = horizon_sock_ioctl_accept( connection, &request->async, out, out_max, &out_size );
        break;

    case HORIZON_IOCTL_AFD_WINE_ACCEPT_INTO:
        status = horizon_sock_ioctl_accept_into( connection, &request->async, data, data_size,
                                                 request->__header.reply_size );
        break;

    case HORIZON_IOCTL_AFD_BIND:
        status = horizon_sock_ioctl_bind( handle, data, data_size, out, out_max, &out_size );
        break;

    case HORIZON_IOCTL_AFD_WINE_SET_SO_BROADCAST:
    case HORIZON_IOCTL_AFD_WINE_SET_SO_LINGER:
    case HORIZON_IOCTL_AFD_WINE_SET_SO_RCVBUF:
    case HORIZON_IOCTL_AFD_WINE_SET_SO_SNDBUF:
    case HORIZON_IOCTL_AFD_WINE_SET_IP_HDRINCL:
    case HORIZON_IOCTL_AFD_WINE_SET_SO_KEEPALIVE:
    case HORIZON_IOCTL_AFD_WINE_SET_SO_OOBINLINE:
    case HORIZON_IOCTL_AFD_WINE_SET_SO_REUSEADDR:
    case HORIZON_IOCTL_AFD_WINE_SET_TCP_NODELAY:
        status = horizon_sock_ioctl_setsockopt( request->code, handle, data, data_size );
        break;

    case HORIZON_IOCTL_AFD_WINE_GET_SO_BROADCAST:
    case HORIZON_IOCTL_AFD_WINE_GET_SO_KEEPALIVE:
    case HORIZON_IOCTL_AFD_WINE_GET_SO_OOBINLINE:
    case HORIZON_IOCTL_AFD_WINE_GET_SO_RCVBUF:
    case HORIZON_IOCTL_AFD_WINE_GET_SO_REUSEADDR:
    case HORIZON_IOCTL_AFD_WINE_GET_SO_SNDBUF:
    case HORIZON_IOCTL_AFD_WINE_GET_TCP_NODELAY:
        status = horizon_sock_ioctl_getsockopt( request->code, handle, out, out_max, &out_size );
        break;

    case HORIZON_IOCTL_AFD_WINE_SET_SO_RCVTIMEO:
    case HORIZON_IOCTL_AFD_WINE_GET_SO_RCVTIMEO:
    case HORIZON_IOCTL_AFD_WINE_SET_SO_SNDTIMEO:
    case HORIZON_IOCTL_AFD_WINE_GET_SO_SNDTIMEO:
        status = horizon_sock_ioctl_timeout( request->code, handle, data, data_size, out, out_max, &out_size );
        break;

    case HORIZON_IOCTL_AFD_POLL:
        status = horizon_sock_ioctl_poll( handle, data, data_size, out, out_max, &out_size );
        break;

    case HORIZON_IOCTL_AFD_GETSOCKNAME:
    case HORIZON_IOCTL_AFD_WINE_GETPEERNAME:
    {
        struct sockaddr_in sa;
        socklen_t sa_len = sizeof(sa);
        int fd, ret;

        if ((status = horizon_server_get_sock_fd( handle, &fd, NULL ))) break;
        if (request->code == HORIZON_IOCTL_AFD_GETSOCKNAME)
            ret = getsockname( fd, (struct sockaddr *)&sa, &sa_len );
        else
            ret = getpeername( fd, (struct sockaddr *)&sa, &sa_len );
        if (ret == -1) { status = horizon_sock_errno_status( errno ); break; }
        if (!(out_size = horizon_ws_sockaddr_from_unix_as( &sa, horizon_server_sock_family( handle ),
                                                           out, out_max )))
            status = HORIZON_STATUS_BUFFER_TOO_SMALL;
        else
            status = HORIZON_STATUS_SUCCESS;
        break;
    }

    case HORIZON_IOCTL_AFD_WINE_GET_SO_ERROR:
    {
        int fd, err = 0;
        socklen_t err_len = sizeof(err);
        unsigned int wsa_err;

        if ((status = horizon_server_get_sock_fd( handle, &fd, NULL ))) break;
        if (getsockopt( fd, SOL_SOCKET, SO_ERROR, &err, &err_len ) == -1)
        {
            status = horizon_sock_errno_status( errno );
            break;
        }
        wsa_err = horizon_sock_errno_wsa( err );
        if (out_max < sizeof(wsa_err)) { status = HORIZON_STATUS_BUFFER_TOO_SMALL; break; }
        memcpy( out, &wsa_err, sizeof(wsa_err) );
        out_size = sizeof(wsa_err);
        status = HORIZON_STATUS_SUCCESS;
        break;
    }

    case HORIZON_IOCTL_AFD_WINE_SHUTDOWN:
    {
        int fd, how;

        if (data_size < sizeof(how)) { status = HORIZON_STATUS_INVALID_PARAMETER; break; }
        memcpy( &how, data, sizeof(how) );
        if ((status = horizon_server_get_sock_fd( handle, &fd, NULL ))) break;
        if (shutdown( fd, how ) == -1) status = horizon_sock_errno_status( errno );
        else status = HORIZON_STATUS_SUCCESS;
        break;
    }

    case HORIZON_IOCTL_AFD_WINE_FIONBIO:
    {
        struct horizon_server_object *object;
        int on;

        if (data_size < sizeof(on)) { status = HORIZON_STATUS_INVALID_PARAMETER; break; }
        memcpy( &on, data, sizeof(on) );
        pthread_mutex_lock( &horizon_server_objects_mutex );
        status = horizon_server_find_sock_locked( handle, &object );
        if (!status) object->sock_nonblocking = !!on;
        pthread_mutex_unlock( &horizon_server_objects_mutex );
        horizon_trace( "[server] WINE_FIONBIO handle=%08x on=%d status=%08x\n", handle, on, status );
        break;
    }

    case HORIZON_IOCTL_AFD_EVENT_SELECT:
    {
        struct horizon_server_object *object, *target = NULL;
        unsigned long long event;
        int mask;

        if (data_size < 12) { status = HORIZON_STATUS_INVALID_PARAMETER; break; }
        memcpy( &event, data, sizeof(event) );
        memcpy( &mask, data + 8, sizeof(mask) );
        pthread_mutex_lock( &horizon_server_objects_mutex );
        status = horizon_server_find_sock_locked( handle, &object );
        if (!status && mask && event)
            status = horizon_server_find_typed_object_locked( (unsigned int)event, HORIZON_SERVER_OBJECT_EVENT, &target );
        if (!status)
        {
            if (target) grab_object( target );
            if (object->sock_event) release_object( object->sock_event );
            object->sock_event = target;
            object->sock_event_mask = mask;
            object->sock_pending_events = 0;
            object->sock_connect_status = 0;
            object->sock_nonblocking = 1; /* WSAEventSelect implies nonblocking */
        }
        pthread_mutex_unlock( &horizon_server_objects_mutex );
        if (!status && mask) horizon_sock_poller_start();
        horizon_trace( "[server] EVENT_SELECT handle=%08x event=%08x mask=%#x status=%08x\n",
                       handle, (unsigned int)event, mask, status );
        break;
    }

    default:
        horizon_trace( "[server] unimplemented ioctl code=%#x handle=%08x in=%u out=%u\n",
                       request->code, handle, data_size, request->__header.reply_size );
        status = HORIZON_STATUS_NOT_IMPLEMENTED;
        break;
    }

    if (status != HORIZON_STATUS_PENDING)
        horizon_server_ioctl_done( connection->tid, &request->async, status, out_size );
    reply.__header.error = status;
    reply.__header.reply_size = out_size;
    reply.wait = 0;
    reply.options = 0;
    return horizon_server_write_reply( connection->reply_fd, &reply, sizeof(reply),
                                       out_size ? out : NULL, out_size );
}

static int horizon_server_handle_socket_get_events( struct horizon_server_connection *connection,
                                                    const unsigned char *message )
{
    const struct socket_get_events_request *request = (const void *)message;
    struct socket_get_events_reply reply;
    struct horizon_server_object *object;
    int status_array[13];
    unsigned int out_size = 0, out_max = request->__header.reply_size;

    memset( &reply, 0, sizeof(reply) );
    memset( status_array, 0, sizeof(status_array) );

    pthread_mutex_lock( &horizon_server_objects_mutex );
    reply.__header.error = horizon_server_find_sock_locked( request->handle, &object );
    if (!reply.__header.error)
    {
        reply.flags = object->sock_pending_events;
        status_array[8] = object->sock_connect_status; /* AFD_POLL_BIT_CONNECT_ERR */
        object->sock_pending_events = 0;
        if (request->event)
        {
            struct horizon_server_handle_entry *event_entry =
                horizon_server_find_handle_locked( request->event );
            if (event_entry && event_entry->object->type == HORIZON_SERVER_OBJECT_EVENT)
                event_entry->object->event.signaled = 0;
        }
    }
    pthread_mutex_unlock( &horizon_server_objects_mutex );

    if (!reply.__header.error)
    {
        out_size = sizeof(status_array);
        if (out_size > out_max) out_size = out_max;
        reply.__header.reply_size = out_size;
    }
    horizon_trace( "[server] GET_EVENTS handle=%08x -> flags=%#x status=%08x\n",
                   request->handle, reply.flags, reply.__header.error );
    return horizon_server_write_reply( connection->reply_fd, &reply, sizeof(reply),
                                       out_size ? status_array : NULL, out_size );
}

static int horizon_server_handle_socket_io( struct horizon_server_connection *connection,
                                            const unsigned char *message )
{
    const struct request_header *header = (const void *)message;
    const struct async_data *data;
    struct recv_socket_reply reply;
    struct horizon_server_object *sock;
    struct horizon_async *async;
    int direction, force_async, queued = 0;

    if (header->req == REQ_recv_socket)
    {
        data = &((const struct recv_socket_request *)message)->async;
        force_async = ((const struct recv_socket_request *)message)->force_async;
        direction = HORIZON_ASYNC_READ;
    }
    else
    {
        data = &((const struct send_socket_request *)message)->async;
        force_async = ((const struct send_socket_request *)message)->flags & SERVER_SOCKET_IO_FORCE_ASYNC;
        direction = HORIZON_ASYNC_WRITE;
    }
    memset( &reply, 0, sizeof(reply) );
    /* As in server/sock.c recv_socket and send_socket, only the head can
     * try the fd directly. Another worker may still be in recvmsg/sendmsg
     * or executing a readiness APC. Preserve Horizon's nonblocking path
     * for calls without an overlapped request. */
    reply.nonblocking = 1;
    pthread_mutex_lock( &horizon_server_objects_mutex );
    reply.__header.error = horizon_server_find_sock_locked( data->handle, &sock );
    if (!reply.__header.error)
    {
        struct horizon_async *prior;
        unsigned int handle = horizon_server_find_handle_locked( data->handle )->handle;
        if (direction == HORIZON_ASYNC_READ)
            sock->sock_pending_events &= ~(((const struct recv_socket_request *)message)->oob ?
                                           HORIZON_AFD_POLL_OOB : HORIZON_AFD_POLL_READ);
        for (prior = horizon_asyncs.head; prior; prior = prior->next)
            if (prior->owner_pid == connection->pid && prior->sock == handle && prior->direction == direction &&
                prior->status == HORIZON_STATUS_ALERTED) break;
        if (prior && !force_async)
            reply.__header.error = HORIZON_STATUS_DEVICE_NOT_READY;
        else if (!(async = horizon_server_async_create_locked( connection, data, direction, HORIZON_ASYNC_IO )))
            reply.__header.error = HORIZON_STATUS_NO_MEMORY;
        else if (prior)
        {
            async->state = HORIZON_ASYNC_QUEUED;
            async->pending = queued = 1;
            reply.__header.error = HORIZON_STATUS_PENDING;
            horizon_report_async( "ordered", async, HORIZON_STATUS_PENDING );
        }
        else
        {
            reply.__header.error = HORIZON_STATUS_ALERTED;
            reply.wait = async->id;
        }
    }
    pthread_mutex_unlock( &horizon_server_objects_mutex );
    if (queued) horizon_sock_poller_start();
    return horizon_server_write_reply( connection->reply_fd, &reply, sizeof(reply), NULL, 0 );
}

static int horizon_server_handle_set_async_direct_result( struct horizon_server_connection *connection,
                                                          const unsigned char *message )
{
    const struct set_async_direct_result_request *request = (const void *)message;
    struct set_async_direct_result_reply reply;
    struct horizon_async *async;
    int queued = 0;

    memset( &reply, 0, sizeof(reply) );
    reply.handle = 0; /* nothing for the client to wait on: it returns what it has */
    pthread_mutex_lock( &horizon_server_objects_mutex );
    if ((async = horizon_async_find_id( &horizon_asyncs, horizon_process.id, request->handle )) &&
        async->state == HORIZON_ASYNC_DIRECT)
    {
        if (request->status == HORIZON_STATUS_PENDING)
        {
            /* The program was told ERROR_IO_PENDING: it hears when the
             * socket is ready and the operation has been done. */
            async->state = HORIZON_ASYNC_QUEUED;
            async->pending = 1;
            queued = 1;
            horizon_report_async( "pending", async, request->status );
        }
        else
        {
            async->pending = request->mark_pending;
            horizon_async_remove( &horizon_asyncs, async );
            horizon_async_finish_locked( async, request->status, request->information );
            horizon_server_async_free_locked( async );
        }
    }
    pthread_mutex_unlock( &horizon_server_objects_mutex );
    if (queued) horizon_sock_poller_start();
    return horizon_server_write_reply( connection->reply_fd, &reply, sizeof(reply), NULL, 0 );
}

/* get_async_result: what an accept the server did left for the client's
 * callback, which it copies into the program's buffer. */
static int horizon_server_handle_get_async_result( struct horizon_server_connection *connection,
                                                   const unsigned char *message )
{
    const struct get_async_result_request *request = (const void *)message;
    struct reply_header reply;
    struct horizon_async *async;
    unsigned char *out = NULL;
    unsigned int size = 0;
    int ret;

    memset( &reply, 0, sizeof(reply) );
    pthread_mutex_lock( &horizon_server_objects_mutex );
    if (!(async = horizon_async_find_user( &horizon_asyncs, horizon_process.id, request->user_arg )) || !async->out)
        reply.error = HORIZON_STATUS_INVALID_PARAMETER;
    else
    {
        reply.error = async->out_status;
        size = min( async->out_size, request->__header.reply_size );
        /* Match server/async.c. Transfer the buffer to the reply instead of
         * risking a second allocation after reporting the APC byte count. */
        if (size)
        {
            out = async->out;
            async->out = NULL;
        }
    }
    pthread_mutex_unlock( &horizon_server_objects_mutex );
    reply.reply_size = size;
    ret = horizon_server_write_reply( connection->reply_fd, &reply, sizeof(reply), out, size );
    free( out );
    return ret;
}

/* cancel_async: CancelIo and CancelIoEx, which Asio calls on a socket it is
 * done with. What is cancelled is finished as cancelled, which a program that
 * was told ERROR_IO_PENDING hears about on its port like any other result. */
static int horizon_server_handle_cancel_async( struct horizon_server_connection *connection,
                                               const unsigned char *message )
{
    const struct cancel_async_request *request = (const void *)message;
    unsigned int status = HORIZON_STATUS_NOT_FOUND;
    struct horizon_server_handle_entry *entry;

    pthread_mutex_lock( &horizon_server_objects_mutex );
    if ((entry = horizon_server_find_handle_locked( request->handle )) &&
        horizon_async_cancel( &horizon_asyncs, horizon_process.id, entry->handle, request->iosb,
                              request->only_thread ? connection->tid : 0, horizon_async_now(), 0 ))
    {
        status = HORIZON_STATUS_SUCCESS;
        horizon_sync_notify_async_locked();
    }
    pthread_mutex_unlock( &horizon_server_objects_mutex );
    return horizon_server_write_status( connection->reply_fd, status );
}

#ifdef __SWITCH__
void horizon_trace( const char *fmt, ... )
{
    extern int wine_nx_runtime_verbose __attribute__((weak));
    static pthread_mutex_t lock = PTHREAD_MUTEX_INITIALIZER;
    __builtin_va_list args;
    FILE *f;

    /* Mapping and thread-context failures must survive quiet runs. Sample
     * repeated failures so a retry loop cannot flood the card or hide them.
     * Successful context calls still require verbose tracing. */
    if (!strncmp( fmt, "[FD]", 4 ) ||
        (!strncmp( fmt, "[HMAP]", 6 ) && strstr( fmt, "failed" )) ||
        (!strncmp( fmt, "[WOW64 CONTEXT]", 15 ) &&
         (strstr( fmt, "status=" ) || strstr( fmt, "denied" ))) ||
        (!strncmp( fmt, "[THREAD CONTEXT]", 16 ) && strstr( fmt, "status=" )))
    {
        /* Per call site, so one loud failure cannot sample out the first of
         * another kind: every literal format string has its own address. */
        static struct { const char *fmt; unsigned int count; } sites[24];
        static unsigned int used;
        unsigned int i, count = 0;

        pthread_mutex_lock( &lock );
        for (i = 0; i < used && i < ARRAY_SIZE(sites); i++)
            if (sites[i].fmt == fmt) break;
        if (i == used && used < ARRAY_SIZE(sites))
        {
            sites[i].fmt = fmt;
            __atomic_store_n( &used, used + 1, __ATOMIC_RELAXED );
        }
        count = i < ARRAY_SIZE(sites) ? __atomic_add_fetch( &sites[i].count, 1, __ATOMIC_RELAXED ) : 1;
        pthread_mutex_unlock( &lock );
        if (count <= 16 || !(count & (count - 1)))
        {
            char message[384];
            __builtin_va_start( args, fmt );
            vsnprintf( message, sizeof(message), fmt, args );
            __builtin_va_end( args );
            wine_nx_runtime_trace( message );
        }
    }
    /* Each verbose line reopens the separate trace file on the SD card. */
    if (!&wine_nx_runtime_verbose || !wine_nx_runtime_verbose) return;
    pthread_mutex_lock( &lock );
    if ((f = fopen( "sdmc:/switch/wine/logs/horizon-trace.log", "a" )))
    {
        __builtin_va_start( args, fmt );
        vfprintf( f, fmt, args );
        __builtin_va_end( args );
        fputc( '\n', f );
        fclose( f );
    }
    pthread_mutex_unlock( &lock );
}

/* Address arbitration (4.0.0+) is Horizon's futex: WaitIfEqual compares and
 * sleeps atomically with respect to SignalToAddress. */
int horizon_futex_wait( const int *addr, int value, long long timeout_ns )
{
    extern void wine_nx_wait_begin(const void *, int, int) __attribute__((weak));
    extern void wine_nx_wait_end(void) __attribute__((weak));
    extern volatile int wine_nx_quit_requested __attribute__((weak));
    extern void wine_nx_quit_point( void ) __attribute__((weak));
    /* A Wine critical section can wait 60 seconds. Check for shutdown
     * between slices without restarting the caller's timeout. */
    const long long slice = 250000000LL;
    long long remaining = timeout_ns;
#ifdef __SWITCH2__
    const unsigned long long start = timeout_ns > slice ? armGetSystemTick() : 0;
#endif
    Result rc;
    if (wine_nx_wait_begin) wine_nx_wait_begin(addr, value, 1);

    for (;;)
    {
        if (&wine_nx_quit_requested && wine_nx_quit_requested && &wine_nx_quit_point) wine_nx_quit_point();
        long long duration = remaining < 0 ? slice : remaining;
#ifdef __SWITCH2__
        if (duration > slice) duration = slice;
#endif
        rc = svcWaitForAddress( (void *)addr, ArbitrationType_WaitIfEqual, value, duration );
        if (R_MODULE(rc) != Module_Kernel || R_DESCRIPTION(rc) != KernelError_TimedOut) break;
        if (remaining < 0) continue;
        if (remaining <= duration) break;
#ifdef __SWITCH2__
        unsigned long long elapsed = armTicksToNs( armGetSystemTick() - start );
        if (elapsed >= (unsigned long long)timeout_ns) break;
        remaining = timeout_ns - elapsed;
#endif
    }
    if (wine_nx_wait_end) wine_nx_wait_end();
    if (R_SUCCEEDED(rc)) return 0;
    if (R_MODULE(rc) == Module_Kernel && R_DESCRIPTION(rc) == KernelError_TimedOut) errno = ETIMEDOUT;
    else if (R_MODULE(rc) == Module_Kernel && R_DESCRIPTION(rc) == KernelError_InvalidState) errno = EAGAIN;
    else errno = EINVAL;
    return -1;
}

void horizon_futex_wake( const int *addr, int count )
{
    Result rc = svcSignalToAddress( (void *)addr, SignalType_Signal, 0, count );
#ifdef NX_WAIT_TRACE
    if (R_FAILED(rc)) nx_alert_failure(rc);
#else
    (void)rc;
#endif
}

/* Monotonic time since boot in 100 ns units (KUSER_SHARED_DATA InterruptTime). */
unsigned long long horizon_interrupt_time(void)
{
    return armTicksToNs( armGetSystemTick() ) / 100;
}

/* Horizon has no console: the runtime points the standard handles at files
 * and tags their objects here, so duplicated handles are echoed too. */
void horizon_mark_std_stream( HANDLE handle, int stream )
{
    struct horizon_server_handle_entry *entry;

    pthread_mutex_lock( &horizon_server_objects_mutex );
    if ((entry = horizon_server_find_handle_locked( HandleToULong( handle ) )) &&
        entry->object->type == HORIZON_SERVER_OBJECT_FILE)
        entry->object->std_stream = stream;
    pthread_mutex_unlock( &horizon_server_objects_mutex );
}

/* Called by NtWriteFile after a successful write. Re-reading the files from
 * the SD card while they were open for writing captured nothing on hardware. */
void horizon_echo_std_write( HANDLE handle, const void *data, size_t size )
{
    extern void wine_nx_runtime_std_write( int stream, const char *data, size_t size ) __attribute__((weak));
    struct horizon_server_handle_entry *entry;
    int stream = 0;

    if (!&wine_nx_runtime_std_write || !size) return;
    pthread_mutex_lock( &horizon_server_objects_mutex );
    if ((entry = horizon_server_find_handle_locked( HandleToULong( handle ) )))
        stream = entry->object->std_stream;
    pthread_mutex_unlock( &horizon_server_objects_mutex );
    if (stream) wine_nx_runtime_std_write( stream, data, size );
}

/* The SD card will not open a file a second time while it is open for
 * writing, so stat() of such a file fails with EIO (seen on hardware for the
 * runtime's stdout.txt). Answer from a descriptor this process already holds.
 * On failure errno is left as the caller's stat() set it. */
int horizon_stat_open_file( const char *path, struct stat *st )
{
    struct horizon_server_handle_entry *entry;
    int saved_errno = errno, ret = -1;

    pthread_mutex_lock( &horizon_server_objects_mutex );
    for (entry = horizon_server_handles; entry && ret; entry = entry->next)
    {
        const struct horizon_server_object *object = entry->object;

        if (object->type != HORIZON_SERVER_OBJECT_FILE || object->file_is_dir ||
            object->file_fd == -1 || !object->file_name)
            continue;
        if (horizon_unix_path_equal( object->file_name, path )) ret = fstat( object->file_fd, st );
    }
    pthread_mutex_unlock( &horizon_server_objects_mutex );
    if (ret) errno = saved_errno;
    return ret;
}

/* Present only in runtimes linked with the Box64 interpreter. */
extern LONG wine_nx_box64_live_engines __attribute__((weak));

static struct horizon_lifecycle_counters horizon_lifecycle_base;
static int horizon_lifecycle_have_base;

/* Taken before the first thread is created, after process initialization. */
void horizon_lifecycle_baseline(void)
{
    if (horizon_lifecycle_have_base) return;
    horizon_lifecycle_base.connections = __atomic_load_n( &horizon_lifecycle.connections, __ATOMIC_ACQUIRE );
    horizon_lifecycle_base.thread_objects = __atomic_load_n( &horizon_lifecycle.thread_objects, __ATOMIC_ACQUIRE );
    horizon_lifecycle_base.pipes = __atomic_load_n( &horizon_lifecycle.pipes, __ATOMIC_ACQUIRE );
    horizon_lifecycle_base.tebs = __atomic_load_n( &horizon_lifecycle.tebs, __ATOMIC_ACQUIRE );
    horizon_lifecycle_base.worker_pthreads = __atomic_load_n( &horizon_lifecycle.worker_pthreads, __ATOMIC_ACQUIRE );
    horizon_lifecycle_have_base = 1;
    horizon_lifecycle_report( "baseline", 0, 0 );
}

/* One line per event; "final" also judges reclamation against the baseline.
 * One exited thread may legitimately linger: exit_thread frees the previous
 * thread's TEB and joins its pthread, and a connection thread is joined by
 * the next one to end or by the next new_thread. */
void horizon_lifecycle_report( const char *tag, unsigned int tid, int code )
{
    extern void wine_nx_runtime_trace( const char *msg ) __attribute__((weak));
    const struct horizon_lifecycle_counters *base = &horizon_lifecycle_base;
    struct horizon_lifecycle_counters now;
    unsigned int running, zombies;
    unsigned long long reaped;
    LONG engines = &wine_nx_box64_live_engines ?
                   __atomic_load_n( &wine_nx_box64_live_engines, __ATOMIC_ACQUIRE ) : -1;
    char buf[384];

    if (!&wine_nx_runtime_trace) return;
    pthread_mutex_lock( &horizon_server_objects_mutex );
    running = horizon_server_running_threads;
    pthread_mutex_unlock( &horizon_server_objects_mutex );
    pthread_mutex_lock( &horizon_server_zombies.lock );
    zombies = horizon_server_zombies.pending;
    reaped = horizon_server_zombies.reaped;
    pthread_mutex_unlock( &horizon_server_zombies.lock );
    now.connections = __atomic_load_n( &horizon_lifecycle.connections, __ATOMIC_ACQUIRE );
    now.thread_objects = __atomic_load_n( &horizon_lifecycle.thread_objects, __ATOMIC_ACQUIRE );
    now.pipes = __atomic_load_n( &horizon_lifecycle.pipes, __ATOMIC_ACQUIRE );
    now.tebs = __atomic_load_n( &horizon_lifecycle.tebs, __ATOMIC_ACQUIRE );
    now.worker_pthreads = __atomic_load_n( &horizon_lifecycle.worker_pthreads, __ATOMIC_ACQUIRE );
    now.thread_exits = __atomic_load_n( &horizon_lifecycle.thread_exits, __ATOMIC_ACQUIRE );

    snprintf( buf, sizeof(buf), "[LIFECYCLE] %s tid=%u code=%08x running=%u objects=%d connections=%d "
              "zombies=%u reaped=%llu pipes=%d tebs=%d pthreads=%d exits=%d engines=%d",
              tag, tid, (unsigned int)code, running, (int)now.thread_objects, (int)now.connections,
              zombies, reaped, (int)now.pipes, (int)now.tebs, (int)now.worker_pthreads,
              (int)now.thread_exits, (int)engines );
    wine_nx_runtime_trace( buf );

    if (strcmp( tag, "final" ) || !horizon_lifecycle_have_base) return;
    snprintf( buf, sizeof(buf), "[LIFECYCLE] verdict=%s exits=%d reaped=%llu (need running=1 "
              "objects=%d connections=%d pipes=%d tebs<=%d pthreads<=%d zombies<=1 engines<=0)",
              running == 1 && now.thread_objects == base->thread_objects &&
              now.connections == base->connections && now.pipes == base->pipes &&
              now.tebs <= base->tebs + 1 && now.worker_pthreads <= base->worker_pthreads + 1 &&
              zombies <= 1 && engines <= 0 ? "PASS" : "FAIL",
              (int)now.thread_exits, reaped, (int)base->thread_objects, (int)base->connections,
              (int)base->pipes, (int)base->tebs + 1, (int)base->worker_pthreads + 1 );
    wine_nx_runtime_trace( buf );
}

BOOL horizon_get_stack_region( void **start, void **limit )
{
    u64 base, size;

    if (R_FAILED( svcGetInfo( &base, InfoType_StackRegionAddress, CUR_PROCESS_HANDLE, 0 ) ) ||
        R_FAILED( svcGetInfo( &size, InfoType_StackRegionSize, CUR_PROCESS_HANDLE, 0 ) ) ||
        !size || base + size <= base) return FALSE;
    *start = (void *)base;
    *limit = (void *)(base + size);
    return TRUE;
}

/* The next page at or after addr, below limit, that the kernel holds threads'
 * local storage in, or 0. The kernel places those pages itself, at random in
 * the code region, whenever a new thread finds no free slot in the ones it
 * has; libnx's reservations mean nothing to it. */
unsigned long long horizon_next_thread_local_page( unsigned long long addr, unsigned long long limit )
{
    MemoryInfo info;
    u32 page_info;

    while (addr < limit)
    {
        if (R_FAILED( svcQueryMemory( &info, &page_info, addr ) )) return 0;
        if (info.type == MemType_ThreadLocal) return info.addr > addr ? info.addr : addr;
        if (info.addr + info.size <= addr) return 0;  /* the last block wraps */
        addr = info.addr + info.size;
    }
    return 0;
}

void horizon_get_address_space_limits( void **start, void **limit )
{
    u64 base = 0, size = 0;
    Result rc_base, rc_size;

    rc_base = svcGetInfo( &base, InfoType_AslrRegionAddress, CUR_PROCESS_HANDLE, 0 );
    rc_size = svcGetInfo( &size, InfoType_AslrRegionSize, CUR_PROCESS_HANDLE, 0 );
    if (R_SUCCEEDED(rc_base) && R_SUCCEEDED(rc_size) && size && base + size > base)
    {
        *start = (void *)base;
        *limit = (void *)(base + size);
        horizon_trace( "[VA] Horizon ASLR region base=0x%llx size=0x%llx limit=0x%llx",
                       (unsigned long long)base, (unsigned long long)size,
                       (unsigned long long)(base + size) );
        return;
    }

    *start = (void *)0x08000000ULL;
    *limit = (void *)0x8000000000ULL;
    horizon_trace( "[VA] Horizon ASLR query failed base_rc=0x%x size_rc=0x%x; fallback base=%p limit=%p",
                   rc_base, rc_size, *start, *limit );
}
#endif

static int horizon_server_handle_create_mapping( struct horizon_server_connection *connection,
                                                 const unsigned char *message,
                                                 const unsigned char *data, unsigned int data_size )
{
    const struct create_mapping_request *request = (const void *)message;
    struct create_mapping_reply reply;
    struct horizon_server_handle_entry *file_entry;
    struct horizon_server_handle_entry *mapping_entry = NULL;
    struct mapping pe = {0};
    struct horizon_object_name name;
    unsigned long long mapping_size = request->size;
    unsigned int mapping_flags = request->flags;
    unsigned int file_access = request->file_access;
    char *mapping_name = NULL;
    int fd = -1;
#ifdef __SWITCH__
    int dbg_has_image = -1;
#endif

    memset( &reply, 0, sizeof(reply) );

    if ((reply.__header.error = horizon_server_parse_object_attributes( data, data_size, &name )))
    {
    }
    else if (!request->file_handle)
    {
        /* wineserver backs a section with no file with a temporary file. Views
         * here are copies read and written back through the descriptor, so
         * memory stands in for that file (horizon_memfile.h). */
        unsigned long long rounded = (mapping_size + 0xfff) & ~0xfffull;

        if (!(mapping_flags = horizon_anonymous_section_flags( request->flags, &reply.__header.error )))
        {
        }
        else if (!mapping_size || rounded < mapping_size)
            reply.__header.error = HORIZON_STATUS_INVALID_PARAMETER;
        else if ((fd = horizon_memfile_create( rounded, !!(mapping_flags & HORIZON_SEC_RESERVE) )) == -1)
            reply.__header.error = horizon_server_errno_status( errno );
        else
        {
            mapping_size = rounded;
            file_access = FILE_READ_DATA | FILE_WRITE_DATA;
        }
    }
    else
    {
        pthread_mutex_lock( &horizon_server_objects_mutex );
        file_entry = horizon_server_find_handle_locked( request->file_handle );
        if (!file_entry) reply.__header.error = HORIZON_STATUS_INVALID_HANDLE;
        else if (file_entry->object->type != HORIZON_SERVER_OBJECT_FILE || file_entry->object->file_fd == -1)
            reply.__header.error = HORIZON_STATUS_OBJECT_TYPE_MISMATCH;
        else if ((fd = dup( file_entry->object->file_fd )) == -1)
            reply.__header.error = horizon_server_errno_status( errno );
        else if (file_entry->object->file_name && !(mapping_name = strdup( file_entry->object->file_name )))
            reply.__header.error = HORIZON_STATUS_NO_MEMORY;
        pthread_mutex_unlock( &horizon_server_objects_mutex );
    }

    if (!reply.__header.error && (request->flags & HORIZON_SEC_IMAGE))
    {
        reply.__header.error = horizon_server_read_pe_image_info( fd, &pe );
        mapping_size = pe.image.map_size;
#ifdef __SWITCH__
        horizon_trace( "[HZ] create_mapping flags=0x%x SEC_IMAGE=1 read_pe=0x%x machine=0x%x map_size=0x%x name=%s",
                       request->flags, reply.__header.error, pe.image.machine,
                       pe.image.map_size, mapping_name ? mapping_name : "(null)" );
#endif
    }
    else if (!reply.__header.error && !mapping_size)
    {
        struct stat st;

        if (fstat( fd, &st ) == -1) reply.__header.error = horizon_server_errno_status( errno );
        else mapping_size = st.st_size;
    }

    if (!reply.__header.error)
    {
        unsigned int status = HORIZON_STATUS_SUCCESS;

        pthread_mutex_lock( &horizon_server_objects_mutex );
        if (name.name_len)
            status = horizon_server_create_named_object_handle_locked( HORIZON_SERVER_OBJECT_MAPPING, &name,
                                                                      &mapping_entry );
        else if (!(mapping_entry = horizon_server_create_handle_locked( HORIZON_SERVER_OBJECT_MAPPING )))
            status = HORIZON_STATUS_NO_MEMORY;

        if (status == HORIZON_STATUS_SUCCESS)
        {
            mapping_entry->object->file_fd = fd;
            mapping_entry->object->file_name = mapping_name;
            mapping_entry->object->file_access = file_access;
            mapping_entry->object->file_options = 0;
            mapping_entry->object->mapping_flags = mapping_flags;
            mapping_entry->object->mapping_access = request->access;
            mapping_entry->object->mapping_file_access = file_access;
            mapping_entry->object->mapping_size = mapping_size;
            mapping_entry->object->mapping_has_image = !!(request->flags & HORIZON_SEC_IMAGE);
            mapping_entry->object->pe = pe;
            mapping_entry->object->mapping_memfile = horizon_memfile_from_fd( fd );
            reply.handle = mapping_entry->handle;
#ifdef __SWITCH__
            dbg_has_image = mapping_entry->object->mapping_has_image;
#endif
            mapping_name = NULL;
            memset( &pe, 0, sizeof(pe) );
            fd = -1;
        }
        /* As in wineserver, a section that already has the name is returned as it is. */
        else if (mapping_entry) reply.handle = mapping_entry->handle;
        reply.__header.error = status;
        pthread_mutex_unlock( &horizon_server_objects_mutex );
    }

#ifdef __SWITCH__
    horizon_trace( "[HZ] create_mapping done err=0x%x flags=0x%x file=0x%x has_image=%d handle=0x%x",
                   reply.__header.error, request->flags, request->file_handle, dbg_has_image, reply.handle );
#endif

    if (fd != -1) close( fd );
    horizon_image_cleanup( &pe );
    if (pe.shared)
    {
        pthread_mutex_lock( &horizon_server_objects_mutex );
        release_object( pe.shared );
        pthread_mutex_unlock( &horizon_server_objects_mutex );
    }
    free( mapping_name );
    return horizon_server_write_reply( connection->reply_fd, &reply, sizeof(reply), NULL, 0 );
}

/* Wine get_mapping_info returns complete fields, dropping export, name,
 * then version when the caller must retry with reply.total bytes. */
static unsigned char *horizon_image_reply( const struct mapping *pe, const char *name,
                                           unsigned int limit, struct get_mapping_info_reply *reply )
{
    unsigned int len = horizon_server_utf16_name_len( name );
    size_t size = sizeof(pe->image) + pe->ver_len + len + pe->exp_len;
    unsigned char *data;

    reply->total = size;
    if (size > limit) size -= pe->exp_len;
    if (size > limit) size -= len;
    if (size > limit) size -= pe->ver_len;
    size = min( size, limit );
    if (!size) return NULL;
    if (!(data = malloc( size )))
    {
        reply->__header.error = STATUS_NO_MEMORY;
        return NULL;
    }
    reply->__header.reply_size = size;
    memcpy( data, &pe->image, min( size, sizeof(pe->image) ) );
    if (size >= sizeof(pe->image) + pe->ver_len)
    {
        if (pe->ver_len) memcpy( data + sizeof(pe->image), pe->ver_res, pe->ver_len );
        reply->ver_len = pe->ver_len;
    }
    if (size >= sizeof(pe->image) + pe->ver_len + len)
    {
        horizon_server_write_utf16_name( data + sizeof(pe->image) + pe->ver_len, name );
        reply->name_len = len;
    }
    if (size == reply->total && pe->exp_len) memcpy( data + size - pe->exp_len, pe->exp_name, pe->exp_len );
    return data;
}

static int horizon_server_handle_get_mapping_info( struct horizon_server_connection *connection,
                                                   const unsigned char *message )
{
    const struct get_mapping_info_request *request = (const void *)message;
    struct get_mapping_info_reply reply;
    struct horizon_server_handle_entry *entry;
    unsigned char *data = NULL;
    unsigned int data_size = 0;
    int ret;
#ifdef __SWITCH__
    int dbg_found = 0, dbg_type = -1, dbg_has_image = -1;
    unsigned int dbg_flags = 0, dbg_machine = 0;
#endif

    memset( &reply, 0, sizeof(reply) );

    pthread_mutex_lock( &horizon_server_objects_mutex );
    entry = horizon_server_find_handle_locked( request->handle );
    if (!entry) reply.__header.error = HORIZON_STATUS_INVALID_HANDLE;
    else if (entry->object->type != HORIZON_SERVER_OBJECT_MAPPING)
        reply.__header.error = HORIZON_STATUS_OBJECT_TYPE_MISMATCH;
    else
    {
        struct horizon_server_handle_entry *shared_entry;

        reply.size = entry->object->mapping_size;
        reply.flags = entry->object->mapping_flags;
        reply.shared_file = 0;
#ifdef __SWITCH__
        dbg_found = 1;
        dbg_type = entry->object->type;
        dbg_has_image = entry->object->mapping_has_image;
        dbg_flags = entry->object->mapping_flags;
        dbg_machine = entry->object->pe.image.machine;
#endif
        if (entry->object->mapping_has_image)
        {
            data = horizon_image_reply( &entry->object->pe, entry->object->file_name,
                                        request->__header.reply_size, &reply );
            data_size = reply.__header.reply_size;
        }
        if (!reply.__header.error &&
            (request->access & (HORIZON_SECTION_MAP_READ | HORIZON_SECTION_MAP_WRITE)) &&
            entry->object->pe.shared)
        {
            if ((shared_entry = horizon_server_create_handle_for_object_locked(
                     entry->object->pe.shared )))
                reply.shared_file = shared_entry->handle;
            else
                reply.__header.error = HORIZON_STATUS_NO_MEMORY;
        }
    }
    pthread_mutex_unlock( &horizon_server_objects_mutex );

#ifdef __SWITCH__
    horizon_trace( "[HZ] get_mapping_info found=%d type=%d has_image=%d flags=0x%x machine=0x%x "
                   "req_reply_max=%u sent=%u total=%u reply_size=%u name_len=%u err=0x%x "
                   "sizeof(reply)=%u sizeof(img)=%u",
                   dbg_found, dbg_type, dbg_has_image, dbg_flags, dbg_machine,
                   request->__header.reply_size, data_size, reply.total,
                   reply.__header.reply_size, reply.name_len,
                   reply.__header.error, (unsigned)sizeof(reply), (unsigned)sizeof(struct pe_image_info) );
#endif

    ret = horizon_server_write_reply( connection->reply_fd, &reply, sizeof(reply), data, data_size );
    free( data );
    return ret;
}

static int horizon_server_handle_get_image_map_address( struct horizon_server_connection *connection,
                                                        const unsigned char *message )
{
    const struct get_image_map_address_request *request = (const void *)message;
    struct get_image_map_address_reply reply;
    struct horizon_server_handle_entry *entry;

    memset( &reply, 0, sizeof(reply) );
    pthread_mutex_lock( &horizon_server_objects_mutex );
    entry = horizon_server_find_handle_locked( request->handle );
    if (!entry) reply.__header.error = HORIZON_STATUS_INVALID_HANDLE;
    else if (entry->object->type != HORIZON_SERVER_OBJECT_MAPPING || !entry->object->mapping_has_image)
        reply.__header.error = HORIZON_STATUS_OBJECT_TYPE_MISMATCH;
    else reply.addr = entry->object->pe.image.map_addr;
    pthread_mutex_unlock( &horizon_server_objects_mutex );

    return horizon_server_write_reply( connection->reply_fd, &reply, sizeof(reply), NULL, 0 );
}

struct horizon_image_view
{
    struct horizon_image_view *next;
    unsigned int pid;
    unsigned long long base;
    unsigned long long size;
    int data_file;
    struct horizon_server_object *mapping;
    char *path;
    dev_t device;
    ino_t inode;
};

static struct horizon_image_view *horizon_image_views;

static struct horizon_image_view *horizon_server_find_image_view_locked( unsigned int pid,
                                                                         unsigned long long base )
{
    struct horizon_image_view *view;

    for (view = horizon_image_views; view; view = view->next)
        if (view->pid == pid && view->base == base) return view;
    return NULL;
}

static void horizon_server_remove_image_view_locked( unsigned int pid, unsigned long long base )
{
    struct horizon_image_view **ptr, *view;

    for (ptr = &horizon_image_views; (view = *ptr); ptr = &view->next)
    {
        if (view->pid != pid || view->base != base) continue;
        *ptr = view->next;
        free( view->path );
        if (view->mapping) release_object( view->mapping );
        free( view );
        return;
    }
}

/* Keep the identity of the open file even if its path is later reused.
 * Filesystems without usable inode numbers still need the path fallback. */
static int horizon_copy_view_identity( struct horizon_image_view *view, const struct horizon_server_object *object )
{
    struct stat st;

    if (!(view->path = strdup( object->file_name ))) return 0;
    if (object->file_fd != -1 && !fstat( object->file_fd, &st ))
    {
        view->device = st.st_dev;
        view->inode = st.st_ino;
    }
    return 1;
}

/* kaiHEN copies private PE images into independent memory. Keeping a
 * mapping reference for identity alone pins an SD file and its read cache
 * for each DLL. Preserve live objects for shared or named sections and
 * fall back to the original ownership model on allocation failure. */
static void horizon_image_retain_identity( struct horizon_image_view *view, struct horizon_server_object *object )
{
#ifdef WINE_NX_KAIHEN_VM
    if (horizon_uses_kaihen_guest_vm() && !object->pe.shared && !object->name_len &&
        object->file_fd != -1 && object->file_name && *object->file_name &&
        horizon_copy_view_identity( view, object )) return;
#endif
    view->mapping = object;
    grab_object( object );
}

static int horizon_server_same_image_file_locked( const struct horizon_image_view *first,
                                                  const struct horizon_image_view *second )
{
    const struct horizon_server_object *a = first->mapping, *b = second->mapping;
    const char *path_a = a ? a->file_name : first->path;
    const char *path_b = b ? b->file_name : second->path;
    struct stat sa, sb;

    /* Wine's is_same_mapping requires SEC_IMAGE on the first view only.
     * The client handles two pointers into the very same view itself. */
    if (first->data_file) return 0;
    if (first == second || (a && a == b)) return 1;
    if ((a && a->file_fd == -1) || (b && b->file_fd == -1)) return 0;
    sa.st_dev = first->device;
    sa.st_ino = first->inode;
    sb.st_dev = second->device;
    sb.st_ino = second->inode;
    if ((!a || !fstat( a->file_fd, &sa )) && (!b || !fstat( b->file_fd, &sb )) &&
        sa.st_ino && sb.st_ino)
        return sa.st_dev == sb.st_dev && sa.st_ino == sb.st_ino;
    return path_a && path_b && horizon_unix_path_equal( path_a, path_b );
}

static int horizon_server_handle_map_image_view( struct horizon_server_connection *connection,
                                                 const unsigned char *message )
{
    const struct map_image_view_request *request = (const void *)message;
    struct horizon_server_handle_entry *entry;
    struct horizon_image_view *view = NULL;
    unsigned int status = HORIZON_STATUS_SUCCESS;

    pthread_mutex_lock( &horizon_server_objects_mutex );
    entry = horizon_server_find_handle_locked( request->mapping );
    if (!entry) status = HORIZON_STATUS_INVALID_HANDLE;
    else if (entry->object->type != HORIZON_SERVER_OBJECT_MAPPING || !entry->object->mapping_has_image)
        status = HORIZON_STATUS_OBJECT_TYPE_MISMATCH;
    else if (!(view = calloc( 1, sizeof(*view) ))) status = HORIZON_STATUS_NO_MEMORY;
    else
    {
        horizon_server_remove_image_view_locked( connection->pid, request->base );
        view->pid = connection->pid;
        view->base = request->base;
        view->size = request->size;
        horizon_image_retain_identity( view, entry->object );
        view->next = horizon_image_views;
        horizon_image_views = view;
        entry->object->pe.image.map_addr = request->base;
        entry->object->pe.image.base = request->base;
        entry->object->pe.image.map_size = request->size;
        entry->object->pe.image.entry_point = request->entry;
        entry->object->pe.image.machine = request->machine;
    }
    pthread_mutex_unlock( &horizon_server_objects_mutex );

    return horizon_server_write_status( connection->reply_fd, status );
}

/* Fileless sections track committed ranges separately from file identities. */
struct horizon_section_view
{
    struct horizon_section_view *next;
    unsigned long long base;
    unsigned long long size;
    unsigned long long start;
    struct horizon_memfile *memfile;  /* referenced */
};

static struct horizon_section_view *horizon_section_views;  /* horizon_server_objects_mutex */

static struct horizon_section_view *horizon_server_find_section_view_locked( unsigned long long base )
{
    struct horizon_section_view *view;

    for (view = horizon_section_views; view; view = view->next)
        if (view->base == base) return view;
    return NULL;
}

#if defined(__SWITCH2__) && !defined(HORIZON_STANDALONE_SYNTAX)
/* server/mapping.c distinguishes a missing view from a mapped section
 * without a file. Horizon keeps the latter in separate lists. */
static const char *horizon_mapping_kind_locked( const struct horizon_image_view *file,
                                                unsigned long long base )
{
    const struct horizon_session_view *session;

    if (file) return file->data_file ? "data" : "image";
    if (horizon_server_find_section_view_locked( base )) return "section";
    for (session = horizon_session_views; session; session = session->next)
        if (session->base == base) return "session";
    return NULL;
}
#endif

static int horizon_server_handle_is_same_mapping( struct horizon_server_connection *connection,
                                                  const unsigned char *message )
{
    const struct is_same_mapping_request *request = (const void *)message;
    struct horizon_image_view *first, *second;
    unsigned int status = HORIZON_STATUS_NOT_SAME_DEVICE;
#if defined(__SWITCH2__) && !defined(HORIZON_STANDALONE_SYNTAX)
    static unsigned int reports;
    const char *left, *right;
#endif

    pthread_mutex_lock( &horizon_server_objects_mutex );
    first = horizon_server_find_image_view_locked( connection->pid, request->base1 );
    second = horizon_server_find_image_view_locked( connection->pid, request->base2 );
#if defined(__SWITCH2__) && !defined(HORIZON_STANDALONE_SYNTAX)
    left = horizon_mapping_kind_locked( first, request->base1 );
    right = horizon_mapping_kind_locked( second, request->base2 );
    if (!left || !right) status = HORIZON_STATUS_NOT_MAPPED_VIEW;
#endif
    if (first && second && horizon_server_same_image_file_locked( first, second ))
        status = HORIZON_STATUS_SUCCESS;
    pthread_mutex_unlock( &horizon_server_objects_mutex );
#if defined(__SWITCH2__) && !defined(HORIZON_STANDALONE_SYNTAX)
    if (status && __atomic_fetch_add( &reports, 1, __ATOMIC_RELAXED ) < 16)
    {
        char line[128];
        snprintf( line, sizeof(line), "[VA] mapping comparison first=%s second=%s status=%08x",
                  left ? left : "missing", right ? right : "missing", status );
        wine_nx_runtime_trace( line );
    }
#endif
    return horizon_server_write_status( connection->reply_fd, status );
}

static int horizon_server_handle_map_view( struct horizon_server_connection *connection,
                                           const unsigned char *message )
{
    const struct map_view_request *request = (const void *)message;
    struct horizon_server_handle_entry *entry;
    struct horizon_section_view *view;
    unsigned int status = HORIZON_STATUS_SUCCESS;

    pthread_mutex_lock( &horizon_server_objects_mutex );
    entry = horizon_server_find_handle_locked( request->mapping );
    if (!entry) status = HORIZON_STATUS_INVALID_HANDLE;
    else if (entry->object->type != HORIZON_SERVER_OBJECT_MAPPING)
        status = HORIZON_STATUS_OBJECT_TYPE_MISMATCH;
    else if (entry->object->mapping_is_session)
        status = horizon_server_note_session_view_locked( request->base, request->start, request->size );
    else if (entry->object->mapping_memfile)
    {
        const unsigned long long start = request->start, mapping_size = entry->object->mapping_size;

        /* wineserver's map_view checks; the section's size is whole pages. */
        if (request->start < 0 || start >= mapping_size || start + request->size < start ||
            start + request->size > mapping_size)
            status = HORIZON_STATUS_INVALID_PARAMETER;
        else if (!(view = calloc( 1, sizeof(*view) )))
            status = HORIZON_STATUS_NO_MEMORY;
        else
        {
            view->base = request->base;
            view->size = request->size;
            view->start = start;
            view->memfile = entry->object->mapping_memfile;
            horizon_memfile_ref( view->memfile );
            view->next = horizon_section_views;
            horizon_section_views = view;
        }
    }
#if defined(__SWITCH2__) && !defined(HORIZON_STANDALONE_SYNTAX)
    else if (entry->object->file_name)
    {
        /* Retain the name past NtClose without pinning a file descriptor. */
        struct horizon_image_view *file = calloc( 1, sizeof(*file) );
        if (!file || !horizon_copy_view_identity( file, entry->object ))
        {
            free( file );
            status = HORIZON_STATUS_NO_MEMORY;
        }
        else
        {
            horizon_server_remove_image_view_locked( connection->pid, request->base );
            file->data_file = 1;
            file->pid = connection->pid;
            file->base = request->base;
            file->size = request->size;
            file->next = horizon_image_views;
            horizon_image_views = file;
        }
    }
#endif
    pthread_mutex_unlock( &horizon_server_objects_mutex );

    return horizon_server_write_status( connection->reply_fd, status );
}

#if defined(__SWITCH2__) && !defined(HORIZON_STANDALONE_SYNTAX)
/* Reverse the drive roots used by file.c. The wire payload is counted UTF-16,
 * without the terminator that get_memory_section_name adds in the client. */
static unsigned int horizon_mapping_nt_name( const char *path, WCHAR **name, data_size_t *len )
{
    const size_t root = sizeof(WINE_NX_RUNTIME_DRIVE_C) - 1;
    WCHAR prefix[] = {'\\','?','?','\\','Z',':'};
    size_t bytes;
    unsigned int i, chars;

    if (!path || !*path) return STATUS_FILE_INVALID;
    if (!strncasecmp( path, WINE_NX_RUNTIME_DRIVE_C, root ) && path[root] == '/')
    {
        prefix[4] = 'C';
        path += root;
    }
    else if (!strncasecmp( path, "sdmc:/", 6 )) path += 5;
    else if (!strncasecmp( path, "ums", 3 ) && path[3] >= '0' && path[3] <= '4' &&
             path[4] == ':' && path[5] == '/')
    {
        prefix[4] = 'D' + path[3] - '0';
        path += 5;
    }
    else return STATUS_FILE_INVALID;

    bytes = strlen( path );
    if (bytes > 0xffff) return STATUS_NAME_TOO_LONG;
    if (!(*name = malloc( sizeof(prefix) + bytes * sizeof(WCHAR) ))) return STATUS_NO_MEMORY;
    memcpy( *name, prefix, sizeof(prefix) );
    chars = ARRAY_SIZE(prefix) + ntdll_umbstowcs( path, bytes, *name + ARRAY_SIZE(prefix), bytes );
    if ((chars + 1) * sizeof(WCHAR) > 0xffff) return STATUS_NAME_TOO_LONG;
    for (i = ARRAY_SIZE(prefix); i < chars; i++) if ((*name)[i] == '/') (*name)[i] = '\\';
    *len = chars * sizeof(WCHAR);
    return STATUS_SUCCESS;
}

static int horizon_server_handle_get_mapping_filename( struct horizon_server_connection *connection,
                                                       const unsigned char *message )
{
    const struct get_mapping_filename_request *request = (const void *)message;
    struct get_mapping_filename_reply reply = {0};
    struct horizon_server_handle_entry *entry;
    struct horizon_image_view *view;
    WCHAR *name = NULL;
    int ret;

    pthread_mutex_lock( &horizon_server_objects_mutex );
    /* A foreign handle cannot resolve to this process's image mappings. */
    if (request->process != HORIZON_CURRENT_PROCESS_HANDLE)
    {
        entry = horizon_server_find_handle_locked( request->process );
        if (!entry) reply.__header.error = STATUS_INVALID_HANDLE;
        else if (entry->object->type != HORIZON_SERVER_OBJECT_PROCESS)
            reply.__header.error = STATUS_OBJECT_TYPE_MISMATCH;
        else if (!(entry->access & PROCESS_QUERY_INFORMATION)) reply.__header.error = STATUS_ACCESS_DENIED;
        else if (entry->object->process != &horizon_process) reply.__header.error = STATUS_NOT_SUPPORTED;
    }
    if (!reply.__header.error)
    {
        reply.__header.error = STATUS_INVALID_ADDRESS;
        for (view = horizon_image_views; view; view = view->next)
        {
            const char *path;
            if (view->pid != connection->pid || request->addr < view->base ||
                request->addr - view->base >= view->size) continue;
            path = view->mapping ? view->mapping->file_name : view->path;
            reply.__header.error = horizon_mapping_nt_name( path, &name, &reply.len );
            if (!reply.__header.error)
            {
                if (reply.len > request->__header.reply_size) reply.__header.error = STATUS_BUFFER_OVERFLOW;
                else reply.__header.reply_size = reply.len;
            }
            break;
        }
    }
    pthread_mutex_unlock( &horizon_server_objects_mutex );
    ret = horizon_server_write_reply( connection->reply_fd, &reply, sizeof(reply), name, reply.__header.reply_size );
    free( name );
    return ret;
}
#endif

static int horizon_server_handle_unmap_view( struct horizon_server_connection *connection,
                                             const unsigned char *message )
{
    const struct unmap_view_request *request = (const void *)message;
    struct horizon_section_view **ptr, *view;

    pthread_mutex_lock( &horizon_server_objects_mutex );
    horizon_server_remove_session_view_locked( request->base );
    horizon_server_remove_image_view_locked( connection->pid, request->base );
    for (ptr = &horizon_section_views; (view = *ptr); ptr = &view->next)
    {
        if (view->base != request->base) continue;
        *ptr = view->next;
        horizon_memfile_unref( view->memfile );
        free( view );
        break;
    }
    pthread_mutex_unlock( &horizon_server_objects_mutex );
    return horizon_server_write_status( connection->reply_fd, HORIZON_STATUS_SUCCESS );
}

/* Which pages of a SEC_RESERVE section's view are committed: Wine sizes
 * VirtualQuery regions and checks VirtualProtect ranges with this. */
static int horizon_server_handle_get_mapping_committed_range( struct horizon_server_connection *connection,
                                                              const unsigned char *message )
{
    const struct get_mapping_committed_range_request *request = (const void *)message;
    struct get_mapping_committed_range_reply reply;
    struct horizon_section_view *view;
    unsigned long long size = 0;
    int committed = 0;

    memset( &reply, 0, sizeof(reply) );
    pthread_mutex_lock( &horizon_server_objects_mutex );
    if (!(view = horizon_server_find_section_view_locked( request->base )))
        reply.__header.error = HORIZON_STATUS_NOT_MAPPED_VIEW;
    else if (!(reply.__header.error = horizon_memfile_committed_range( view->memfile, view->start, view->size,
                                                                     request->offset, &size, &committed )))
    {
        reply.size = size;
        reply.committed = committed;
    }
    pthread_mutex_unlock( &horizon_server_objects_mutex );
    return horizon_server_write_reply( connection->reply_fd, &reply, sizeof(reply), NULL, 0 );
}

static int horizon_server_handle_add_mapping_committed_range( struct horizon_server_connection *connection,
                                                              const unsigned char *message )
{
    const struct add_mapping_committed_range_request *request = (const void *)message;
    struct horizon_section_view *view;
    unsigned int status;

    pthread_mutex_lock( &horizon_server_objects_mutex );
    if (!(view = horizon_server_find_section_view_locked( request->base )))
        status = HORIZON_STATUS_NOT_MAPPED_VIEW;
    else
        status = horizon_memfile_add_committed( view->memfile, view->start, view->size,
                                                request->offset, request->size );
    pthread_mutex_unlock( &horizon_server_objects_mutex );
    return horizon_server_write_status( connection->reply_fd, status );
}

#include "horizon_registry_server.h"
#include "horizon_security_server.h"

static int horizon_server_handle_create_event( struct horizon_server_connection *connection,
                                               const unsigned char *message,
                                               const unsigned char *data, unsigned int data_size )
{
    const struct create_event_request *request = (const void *)message;
    struct create_event_reply reply;
    struct horizon_server_handle_entry *entry;
    struct horizon_object_name name;

    memset( &reply, 0, sizeof(reply) );
    reply.__header.error = horizon_server_parse_object_attributes( data, data_size, &name );
    if (reply.__header.error == HORIZON_STATUS_SUCCESS)
    {
        pthread_mutex_lock( &horizon_server_objects_mutex );
        reply.__header.error = horizon_server_create_named_object_handle_locked(
            HORIZON_SERVER_OBJECT_EVENT, &name, &entry );
        if (entry)
        {
            entry->access = horizon_mapped_access( entry->object->type, request->access );
            if (reply.__header.error == HORIZON_STATUS_SUCCESS)
            {
#ifdef __SWITCH2__
                entry->object->event_creator = connection->tid;
#endif
                entry->object->event.manual = !!request->manual_reset;
                entry->object->event.signaled = !!request->initial_state;
            }
            reply.handle = entry->handle;
        }
        pthread_mutex_unlock( &horizon_server_objects_mutex );
    }
    return horizon_server_write_reply( connection->reply_fd, &reply, sizeof(reply), NULL, 0 );
}

static int horizon_server_handle_event_op( struct horizon_server_connection *connection,
                                           const unsigned char *message )
{
    const struct event_op_request *request = (const void *)message;
    struct event_op_reply reply;
    struct horizon_server_object *object = NULL;
    unsigned int status;

    memset( &reply, 0, sizeof(reply) );
    horizon_server_sync_lock( connection );
    status = horizon_server_find_typed_object_locked( request->handle, HORIZON_SERVER_OBJECT_EVENT, &object );
    if (status == HORIZON_STATUS_SUCCESS)
    {
        reply.state = object->event.signaled;
        switch (request->op)
        {
        case PULSE_EVENT:
            horizon_signal_event_locked( object );
            event_sync_signal( &object->wine, 0, 0 );
            break;
        case SET_EVENT:
            horizon_signal_event_locked( object );
            break;
        case RESET_EVENT:
#ifdef __SWITCH2__
            object->event_resetter = connection->tid;
            object->event_resets++;
#endif
            event_sync_signal( &object->wine, 0, 0 );
            break;
        default:
            status = HORIZON_STATUS_INVALID_PARAMETER;
            break;
        }
    }
    pthread_mutex_unlock( &horizon_server_objects_mutex );

    reply.__header.error = status;
    return horizon_server_sync_reply( connection, &reply, sizeof(reply), NULL, 0 );
}

static int horizon_server_handle_query_event( struct horizon_server_connection *connection,
                                              const unsigned char *message )
{
    const struct query_event_request *request = (const void *)message;
    struct query_event_reply reply;
    struct horizon_server_object *object = NULL;
    unsigned int status;

    memset( &reply, 0, sizeof(reply) );
    horizon_server_sync_lock( connection );
    status = horizon_server_find_typed_object_locked( request->handle, HORIZON_SERVER_OBJECT_EVENT, &object );
    if (status == HORIZON_STATUS_SUCCESS)
    {
        reply.manual_reset = object->event.manual;
        reply.state = object->event.signaled;
    }
    pthread_mutex_unlock( &horizon_server_objects_mutex );

    reply.__header.error = status;
    return horizon_server_sync_reply( connection, &reply, sizeof(reply), NULL, 0 );
}

/* I/O completion ports (horizon_completion.h, after server/completion.c). A
 * client thread waits on its own completion wait object: remove_completion
 * hands out that object's handle when the port's queue is empty, the client's
 * select takes the next message into it, and get_thread_completion returns
 * the message. */
static void horizon_server_post_completion_locked( struct horizon_server_object *port, unsigned long long ckey,
                                                   unsigned long long cvalue, unsigned int status,
                                                   unsigned long long information )
{
    if (horizon_completion_add( &port->completion, ckey, cvalue, status, information ))
        horizon_sync_notify_object_locked( port, 1 );
}

/* The client's completion wait object, created with a handle at its first wait. */
static struct horizon_server_object *horizon_server_completion_wait_locked( struct horizon_server_connection *connection )
{
    struct horizon_server_handle_entry *entry;

    if (connection->completion_wait) return connection->completion_wait;
    if (!(entry = horizon_server_create_handle_locked( HORIZON_SERVER_OBJECT_COMPLETION_WAIT ))) return NULL;
    grab_object( entry->object );  /* the connection's */
    connection->completion_wait = entry->object;
    connection->completion_wait_handle = entry->handle;
    return entry->object;
}

static void horizon_server_bind_completion_wait_locked( struct horizon_server_object *wait,
                                                        struct horizon_server_object *port )
{
    if (wait->wait_port == port) return;
    grab_object( port );
    if (wait->wait_port) release_object( wait->wait_port );
    wait->wait_port = port;
}

static int horizon_server_handle_create_completion( struct horizon_server_connection *connection,
                                                    const unsigned char *data, unsigned int data_size )
{
    struct create_completion_reply reply;
    struct horizon_server_handle_entry *entry = NULL;
    struct horizon_object_name name;

    memset( &reply, 0, sizeof(reply) );
    reply.__header.error = horizon_server_parse_object_attributes( data, data_size, &name );
    if (reply.__header.error == HORIZON_STATUS_SUCCESS)
    {
        pthread_mutex_lock( &horizon_server_objects_mutex );
        reply.__header.error = horizon_server_create_named_object_handle_locked(
            HORIZON_SERVER_OBJECT_COMPLETION, &name, &entry );
        if (entry) reply.handle = entry->handle;
        pthread_mutex_unlock( &horizon_server_objects_mutex );
    }
    horizon_trace( "[HZIOCP] create_completion -> handle=0x%x err=0x%x", reply.handle, reply.__header.error );
    return horizon_server_write_reply( connection->reply_fd, &reply, sizeof(reply), NULL, 0 );
}

static int horizon_server_handle_add_completion( struct horizon_server_connection *connection,
                                                 const unsigned char *message )
{
    const struct add_completion_request *request = (const void *)message;
    struct horizon_server_object *port = NULL;
    unsigned int status;

    pthread_mutex_lock( &horizon_server_objects_mutex );
    status = horizon_server_find_typed_object_locked( request->handle, HORIZON_SERVER_OBJECT_COMPLETION, &port );
    if (status == HORIZON_STATUS_SUCCESS)
        horizon_server_post_completion_locked( port, request->ckey, request->cvalue, request->status,
                                               request->information );
    pthread_mutex_unlock( &horizon_server_objects_mutex );
    return horizon_server_write_status( connection->reply_fd, status );
}

static int horizon_server_handle_remove_completion( struct horizon_server_connection *connection,
                                                    const unsigned char *message )
{
    const struct remove_completion_request *request = (const void *)message;
    struct remove_completion_reply reply;
    struct horizon_server_object *port = NULL, *wait;
    struct horizon_completion_msg msg;

    memset( &reply, 0, sizeof(reply) );
    pthread_mutex_lock( &horizon_server_objects_mutex );
    reply.__header.error = horizon_server_find_typed_object_locked( request->handle,
                                                                  HORIZON_SERVER_OBJECT_COMPLETION, &port );
    if (reply.__header.error == HORIZON_STATUS_SUCCESS)
    {
        if (horizon_completion_take( &port->completion, &msg ))
        {
            reply.ckey = msg.ckey;
            reply.cvalue = msg.cvalue;
            reply.information = msg.information;
            reply.status = msg.status;
            if (connection->completion_wait)
                horizon_server_bind_completion_wait_locked( connection->completion_wait, port );
        }
        else if (!(wait = horizon_server_completion_wait_locked( connection )))
            reply.__header.error = HORIZON_STATUS_NO_MEMORY;
        else
        {
            horizon_server_bind_completion_wait_locked( wait, port );
            reply.wait_handle = connection->completion_wait_handle;
            reply.__header.error = HORIZON_STATUS_PENDING;
        }
    }
    pthread_mutex_unlock( &horizon_server_objects_mutex );
    return horizon_server_write_reply( connection->reply_fd, &reply, sizeof(reply), NULL, 0 );
}

static int horizon_server_handle_get_thread_completion( struct horizon_server_connection *connection )
{
    struct get_thread_completion_reply reply;
    struct horizon_server_object *wait;

    memset( &reply, 0, sizeof(reply) );
    pthread_mutex_lock( &horizon_server_objects_mutex );
    if (!(wait = connection->completion_wait) || !wait->wait_has_msg)
        reply.__header.error = HORIZON_STATUS_INVALID_HANDLE;
    else
    {
        reply.ckey = wait->wait_msg.ckey;
        reply.cvalue = wait->wait_msg.cvalue;
        reply.information = wait->wait_msg.information;
        reply.status = wait->wait_msg.status;
        wait->wait_has_msg = 0;
    }
    pthread_mutex_unlock( &horizon_server_objects_mutex );
    return horizon_server_write_reply( connection->reply_fd, &reply, sizeof(reply), NULL, 0 );
}

static int horizon_server_handle_query_completion( struct horizon_server_connection *connection,
                                                   const unsigned char *message )
{
    const struct query_completion_request *request = (const void *)message;
    struct query_completion_reply reply;
    struct horizon_server_object *port = NULL;

    memset( &reply, 0, sizeof(reply) );
    pthread_mutex_lock( &horizon_server_objects_mutex );
    reply.__header.error = horizon_server_find_typed_object_locked( request->handle,
                                                                  HORIZON_SERVER_OBJECT_COMPLETION, &port );
    if (reply.__header.error == HORIZON_STATUS_SUCCESS) reply.depth = port->completion.depth;
    pthread_mutex_unlock( &horizon_server_objects_mutex );
    return horizon_server_write_reply( connection->reply_fd, &reply, sizeof(reply), NULL, 0 );
}

static unsigned int horizon_server_find_io_object_locked( unsigned int handle, struct horizon_server_object **object )
{
    unsigned int status = horizon_server_find_typed_object_locked( handle, HORIZON_SERVER_OBJECT_FILE, object );

    if (status == HORIZON_STATUS_OBJECT_TYPE_MISMATCH)
        status = horizon_server_find_typed_object_locked( handle, HORIZON_SERVER_OBJECT_SOCK, object );
    if (status == HORIZON_STATUS_OBJECT_TYPE_MISMATCH)
        status = horizon_server_find_typed_object_locked( handle, HORIZON_SERVER_OBJECT_NSI, object );
    if (status == HORIZON_STATUS_OBJECT_TYPE_MISMATCH)
        status = horizon_server_find_typed_object_locked( handle, HORIZON_SERVER_OBJECT_NAMED_PIPE, object );
    return status;
}

/* server/fd.c's set_completion_info, add_fd_completion and
 * set_fd_completion_mode, for files and sockets. */
static int horizon_server_handle_set_completion_info( struct horizon_server_connection *connection,
                                                      const unsigned char *message )
{
    const struct set_completion_info_request *request = (const void *)message;
    struct horizon_server_object *file = NULL, *port = NULL;
    unsigned int status;

    pthread_mutex_lock( &horizon_server_objects_mutex );
    status = horizon_server_find_io_object_locked( request->handle, &file );
    if (status == HORIZON_STATUS_SUCCESS &&
        (!horizon_completion_file_overlapped( file->file_options ) || file->file_completion))
        status = HORIZON_STATUS_INVALID_PARAMETER;
    if (status == HORIZON_STATUS_SUCCESS)
        status = horizon_server_find_typed_object_locked( request->chandle, HORIZON_SERVER_OBJECT_COMPLETION, &port );
    if (status == HORIZON_STATUS_SUCCESS)
    {
        grab_object( port );
        file->file_completion = port;
        file->file_completion_key = request->ckey;
    }
    pthread_mutex_unlock( &horizon_server_objects_mutex );
    horizon_trace( "[HZIOCP] set_completion_info handle=0x%x port=0x%x key=0x%llx -> 0x%x",
                   request->handle, request->chandle, (unsigned long long)request->ckey, status );
    return horizon_server_write_status( connection->reply_fd, status );
}

static int horizon_server_handle_add_fd_completion( struct horizon_server_connection *connection,
                                                    const unsigned char *message )
{
    const struct add_fd_completion_request *request = (const void *)message;
    struct horizon_server_object *file = NULL;
    unsigned int status;

    pthread_mutex_lock( &horizon_server_objects_mutex );
    status = horizon_server_find_io_object_locked( request->handle, &file );
    if (status == HORIZON_STATUS_SUCCESS && file->file_completion &&
        horizon_completion_file_posts( request->async, file->file_completion_flags ))
        horizon_server_post_completion_locked( file->file_completion, file->file_completion_key,
                                               request->cvalue, request->status, request->information );
    pthread_mutex_unlock( &horizon_server_objects_mutex );
    return horizon_server_write_status( connection->reply_fd, status );
}

static int horizon_server_handle_set_fd_completion_mode( struct horizon_server_connection *connection,
                                                         const unsigned char *message )
{
    const struct set_fd_completion_mode_request *request = (const void *)message;
    struct horizon_server_object *file = NULL;
    unsigned int status;

    pthread_mutex_lock( &horizon_server_objects_mutex );
    status = horizon_server_find_io_object_locked( request->handle, &file );
    if (status == HORIZON_STATUS_SUCCESS)
    {
        if (horizon_completion_file_overlapped( file->file_options ))
            file->file_completion_flags = horizon_completion_file_mode( file->file_completion_flags,
                                                                        request->flags );
        else status = HORIZON_STATUS_INVALID_PARAMETER;
    }
    pthread_mutex_unlock( &horizon_server_objects_mutex );
    return horizon_server_write_status( connection->reply_fd, status );
}

static int horizon_server_handle_create_keyed_event( struct horizon_server_connection *connection,
                                                     const unsigned char *data, unsigned int data_size )
{
    struct create_keyed_event_reply reply;
    struct horizon_server_handle_entry *entry;
    struct horizon_object_name name;

    memset( &reply, 0, sizeof(reply) );
    reply.__header.error = horizon_server_parse_object_attributes( data, data_size, &name );
    if (reply.__header.error == HORIZON_STATUS_SUCCESS)
    {
        pthread_mutex_lock( &horizon_server_objects_mutex );
        reply.__header.error = horizon_server_create_named_object_handle_locked(
            HORIZON_SERVER_OBJECT_KEYED_EVENT, &name, &entry );
        if (entry) reply.handle = entry->handle;
        pthread_mutex_unlock( &horizon_server_objects_mutex );
    }
    return horizon_server_write_reply( connection->reply_fd, &reply, sizeof(reply), NULL, 0 );
}

static int horizon_server_handle_create_mutex( struct horizon_server_connection *connection,
                                               const unsigned char *message,
                                               const unsigned char *data, unsigned int data_size )
{
    const struct create_mutex_request *request = (const void *)message;
    struct create_mutex_reply reply;
    struct horizon_server_handle_entry *entry;
    struct horizon_object_name name;

    memset( &reply, 0, sizeof(reply) );
    reply.__header.error = horizon_server_parse_object_attributes( data, data_size, &name );
    if (request->owned && !connection->thread) reply.__header.error = HORIZON_STATUS_INVALID_HANDLE;
    if (reply.__header.error == HORIZON_STATUS_SUCCESS)
    {
        pthread_mutex_lock( &horizon_server_objects_mutex );
        reply.__header.error = horizon_server_create_named_object_handle_locked(
            HORIZON_SERVER_OBJECT_MUTEX, &name, &entry );
        if (entry)
        {
            entry->access = horizon_mapped_access( entry->object->type, request->access );
            if (reply.__header.error == HORIZON_STATUS_SUCCESS && request->owned)
                do_grab( &entry->object->mutex, &connection->thread->sync_thread );
            reply.handle = entry->handle;
        }
        pthread_mutex_unlock( &horizon_server_objects_mutex );
    }
    return horizon_server_write_reply( connection->reply_fd, &reply, sizeof(reply), NULL, 0 );
}

static int horizon_server_handle_release_mutex( struct horizon_server_connection *connection,
                                                const unsigned char *message )
{
    const struct release_mutex_request *request = (const void *)message;
    struct release_mutex_reply reply;
    struct horizon_server_object *object = NULL;
    unsigned int status;

    memset( &reply, 0, sizeof(reply) );
    horizon_server_sync_lock( connection );
    status = horizon_server_find_typed_object_locked( request->handle, HORIZON_SERVER_OBJECT_MUTEX, &object );
    if (status == HORIZON_STATUS_SUCCESS)
        status = horizon_release_mutex_locked( object, connection, &reply.prev_count );
    pthread_mutex_unlock( &horizon_server_objects_mutex );

    reply.__header.error = status;
    return horizon_server_sync_reply( connection, &reply, sizeof(reply), NULL, 0 );
}

static int horizon_server_handle_query_mutex( struct horizon_server_connection *connection,
                                              const unsigned char *message )
{
    const struct query_mutex_request *request = (const void *)message;
    struct query_mutex_reply reply;
    struct horizon_server_object *object = NULL;
    unsigned int status;

    memset( &reply, 0, sizeof(reply) );
    horizon_server_sync_lock( connection );
    status = horizon_server_find_typed_object_locked( request->handle, HORIZON_SERVER_OBJECT_MUTEX, &object );
    if (status == HORIZON_STATUS_SUCCESS)
    {
        reply.count = object->mutex.count;
        reply.owned = connection->thread && object->mutex.owner == &connection->thread->sync_thread;
        reply.abandoned = object->mutex.abandoned;
    }
    pthread_mutex_unlock( &horizon_server_objects_mutex );

    reply.__header.error = status;
    return horizon_server_sync_reply( connection, &reply, sizeof(reply), NULL, 0 );
}

static int horizon_server_handle_create_semaphore( struct horizon_server_connection *connection,
                                                   const unsigned char *message,
                                                   const unsigned char *data, unsigned int data_size )
{
    const struct create_semaphore_request *request = (const void *)message;
    struct create_semaphore_reply reply;
    struct horizon_server_handle_entry *entry;
    struct horizon_object_name name;

    memset( &reply, 0, sizeof(reply) );
    if (!request->max || request->initial > request->max)
        reply.__header.error = HORIZON_STATUS_INVALID_PARAMETER;
    else if ((reply.__header.error = horizon_server_parse_object_attributes( data, data_size, &name )))
    {
    }
    else
    {
        pthread_mutex_lock( &horizon_server_objects_mutex );
        reply.__header.error = horizon_server_create_named_object_handle_locked(
            HORIZON_SERVER_OBJECT_SEMAPHORE, &name, &entry );
        if (entry)
        {
            entry->access = horizon_mapped_access( entry->object->type, request->access );
            if (reply.__header.error == HORIZON_STATUS_SUCCESS)
            {
                entry->object->semaphore.count = request->initial;
                entry->object->semaphore.max = request->max;
            }
            reply.handle = entry->handle;
        }
        pthread_mutex_unlock( &horizon_server_objects_mutex );
    }
    return horizon_server_write_reply( connection->reply_fd, &reply, sizeof(reply), NULL, 0 );
}

static int horizon_server_handle_release_semaphore( struct horizon_server_connection *connection,
                                                    const unsigned char *message )
{
    const struct release_semaphore_request *request = (const void *)message;
    struct release_semaphore_reply reply;
    struct horizon_server_object *object = NULL;
    unsigned int status;

    memset( &reply, 0, sizeof(reply) );
    horizon_server_sync_lock( connection );
    status = horizon_server_find_typed_object_locked( request->handle, HORIZON_SERVER_OBJECT_SEMAPHORE, &object );
    if (!status) status = horizon_release_semaphore_locked( object, request->count, &reply.prev_count );
    pthread_mutex_unlock( &horizon_server_objects_mutex );

    reply.__header.error = status;
    return horizon_server_sync_reply( connection, &reply, sizeof(reply), NULL, 0 );
}

static int horizon_server_handle_query_semaphore( struct horizon_server_connection *connection,
                                                  const unsigned char *message )
{
    const struct query_semaphore_request *request = (const void *)message;
    struct query_semaphore_reply reply;
    struct horizon_server_object *object = NULL;
    unsigned int status;

    memset( &reply, 0, sizeof(reply) );
    horizon_server_sync_lock( connection );
    status = horizon_server_find_typed_object_locked( request->handle, HORIZON_SERVER_OBJECT_SEMAPHORE, &object );
    if (status == HORIZON_STATUS_SUCCESS)
    {
        reply.current = object->semaphore.count;
        reply.max = object->semaphore.max;
    }
    pthread_mutex_unlock( &horizon_server_objects_mutex );

    reply.__header.error = status;
    return horizon_server_sync_reply( connection, &reply, sizeof(reply), NULL, 0 );
}

static int horizon_server_handle_create_timer( struct horizon_server_connection *connection,
                                               const unsigned char *message,
                                               const unsigned char *data, unsigned int data_size )
{
    const struct create_timer_request *request = (const void *)message;
    struct create_timer_reply reply;
    struct horizon_server_handle_entry *entry;
    struct horizon_object_name name;

    memset( &reply, 0, sizeof(reply) );
    reply.__header.error = horizon_server_parse_object_attributes( data, data_size, &name );
    if (reply.__header.error == HORIZON_STATUS_SUCCESS)
    {
        pthread_mutex_lock( &horizon_server_objects_mutex );
        reply.__header.error = horizon_server_create_named_object_handle_locked(
            HORIZON_SERVER_OBJECT_TIMER, &name, &entry );
        if (entry)
        {
            entry->access = horizon_mapped_access( entry->object->type, request->access );
            if (reply.__header.error == HORIZON_STATUS_SUCCESS)
            {
                entry->object->manual_reset = !!request->manual;
                entry->object->signaled = 0;
                entry->object->timer_when = 0;
                entry->object->timer_period = 0;
            }
            reply.handle = entry->handle;
        }
        pthread_mutex_unlock( &horizon_server_objects_mutex );
    }
    return horizon_server_write_reply( connection->reply_fd, &reply, sizeof(reply), NULL, 0 );
}

/* Identifiers that are unique for as long as this process runs, which is what
 * the name promises. wined3d asks for one before it will create an adapter, so
 * Direct3D does not start without this; the wineserver counts up the same way. */
static int horizon_server_handle_allocate_locally_unique_id( struct horizon_server_connection *connection )
{
    static LONG last_luid;
    struct allocate_locally_unique_id_reply reply;

    memset( &reply, 0, sizeof(reply) );
    reply.__header.error = HORIZON_STATUS_SUCCESS;
    reply.luid.low_part = (unsigned int)InterlockedIncrement( &last_luid );
    reply.luid.high_part = 0;
    return horizon_server_write_reply( connection->reply_fd, &reply, sizeof(reply), NULL, 0 );
}

static int horizon_server_handle_set_timer( struct horizon_server_connection *connection,
                                            const unsigned char *message )
{
    const struct set_timer_request *request = (const void *)message;
    struct set_timer_reply reply;
    struct horizon_server_object *object = NULL;
    unsigned int status;

    memset( &reply, 0, sizeof(reply) );
    pthread_mutex_lock( &horizon_server_objects_mutex );
    status = horizon_server_find_typed_object_locked( request->handle, HORIZON_SERVER_OBJECT_TIMER, &object );
    if (status == HORIZON_STATUS_SUCCESS)
    {
        LARGE_INTEGER now;

        /* A waitable timer is signalled when it expires, not when it is set.
         * expire is an absolute time, or a delay when it is not positive, as
         * the wineserver's set_timer takes it. */
        NtQuerySystemTime( &now );
        reply.signaled = object->signaled;
        if (!object->timer_when)
        {
            object->timer_next = horizon_server_timers;
            horizon_server_timers = object;
        }
        object->timer_when = request->expire <= 0 ? now.QuadPart - request->expire
                                                  : max( request->expire, now.QuadPart );
        object->timer_period = request->period > 0 ? request->period : 0;
        object->signaled = 0;
        horizon_sync_notify_object_locked( object, 0 );
    }
    pthread_mutex_unlock( &horizon_server_objects_mutex );

    reply.__header.error = status;
    return horizon_server_write_reply( connection->reply_fd, &reply, sizeof(reply), NULL, 0 );
}

static int horizon_server_handle_cancel_timer( struct horizon_server_connection *connection,
                                               const unsigned char *message )
{
    const struct cancel_timer_request *request = (const void *)message;
    struct cancel_timer_reply reply;
    struct horizon_server_object *object = NULL;
    unsigned int status;

    memset( &reply, 0, sizeof(reply) );
    pthread_mutex_lock( &horizon_server_objects_mutex );
    status = horizon_server_find_typed_object_locked( request->handle, HORIZON_SERVER_OBJECT_TIMER, &object );
    if (status == HORIZON_STATUS_SUCCESS)
    {
        reply.signaled = object->signaled;
        horizon_server_unlink_timer_locked( object );
        object->signaled = 0;
        object->timer_when = 0;
        object->timer_period = 0;
        horizon_sync_notify_object_locked( object, 0 );
    }
    pthread_mutex_unlock( &horizon_server_objects_mutex );

    reply.__header.error = status;
    return horizon_server_write_reply( connection->reply_fd, &reply, sizeof(reply), NULL, 0 );
}

static int horizon_server_handle_get_timer_info( struct horizon_server_connection *connection,
                                                 const unsigned char *message )
{
    const struct get_timer_info_request *request = (const void *)message;
    struct get_timer_info_reply reply;
    struct horizon_server_object *object = NULL;
    unsigned int status;

    memset( &reply, 0, sizeof(reply) );
    pthread_mutex_lock( &horizon_server_objects_mutex );
    horizon_server_update_timers_locked();
    status = horizon_server_find_typed_object_locked( request->handle, HORIZON_SERVER_OBJECT_TIMER, &object );
    if (status == HORIZON_STATUS_SUCCESS)
    {
        reply.when = object->timer_when;
        reply.signaled = object->signaled;
    }
    pthread_mutex_unlock( &horizon_server_objects_mutex );

    reply.__header.error = status;
    return horizon_server_write_reply( connection->reply_fd, &reply, sizeof(reply), NULL, 0 );
}

static unsigned int horizon_server_select_wait( const horizon_select_wait_op *op,
                                                unsigned int size, int wait_all )
{
    unsigned int count;
    unsigned int i;
    unsigned int status = HORIZON_STATUS_TIMEOUT;

    if (size < offsetof( horizon_select_wait_op, handles[1] ))
        return HORIZON_STATUS_INVALID_PARAMETER;

    count = (size - offsetof( horizon_select_wait_op, handles )) / sizeof(op->handles[0]);
    if (!count || count > MAXIMUM_WAIT_OBJECTS ||
        (size - offsetof( horizon_select_wait_op, handles )) % sizeof(op->handles[0]))
        return HORIZON_STATUS_INVALID_PARAMETER;

    if (wait_all)
    {
        status = HORIZON_STATUS_SUCCESS;
        for (i = 0; i < count; i++)
        {
            unsigned int result = horizon_server_wait_object_locked( op->handles[i], FALSE );
            /* Match Wine check_wait. A later message queue may need refreshing. */
            if (result == HORIZON_STATUS_TIMEOUT) status = result;
            else if (result != HORIZON_STATUS_SUCCESS) return result;
        }
        if (status == HORIZON_STATUS_SUCCESS)
            for (i = 0; i < count; i++)
                if (horizon_server_wait_object_locked( op->handles[i], TRUE ) == HORIZON_STATUS_ABANDONED_WAIT_0)
                    status = HORIZON_STATUS_ABANDONED_WAIT_0;
    }
    else
    {
        for (i = 0; i < count; i++)
        {
            status = horizon_server_wait_object_locked( op->handles[i], TRUE );
            if (status == HORIZON_STATUS_SUCCESS || status == HORIZON_STATUS_ABANDONED_WAIT_0)
            {
                status += i;
                break;
            }
            if (status != HORIZON_STATUS_TIMEOUT) break;
        }
    }
    return status;
}

static unsigned int horizon_server_select_status( const struct select_request *request,
                                                  const unsigned char *data, unsigned int data_size )
{
    const unsigned char *select_data = NULL;
    int op;

    if (!request->size) return HORIZON_STATUS_TIMEOUT;
    if (data_size >= HORIZON_APC_RESULT_SIZE + request->size)
        select_data = data + HORIZON_APC_RESULT_SIZE;
    else if (data_size >= request->size)
        select_data = data;
    else return HORIZON_STATUS_INVALID_PARAMETER;

    if (request->size < sizeof(op)) return HORIZON_STATUS_INVALID_PARAMETER;
    memcpy( &op, select_data, sizeof(op) );

    switch (op)
    {
    case HORIZON_SELECT_WAIT:
        return horizon_server_select_wait( (const horizon_select_wait_op *)select_data,
                                           request->size, FALSE );
    case HORIZON_SELECT_WAIT_ALL:
        return horizon_server_select_wait( (const horizon_select_wait_op *)select_data,
                                           request->size, TRUE );
    case HORIZON_SELECT_SIGNAL_AND_WAIT:
        if (request->size < offsetof( horizon_select_signal_and_wait_op, signal ))
            return HORIZON_STATUS_INVALID_PARAMETER;
        return horizon_server_wait_object_locked( ((const horizon_select_signal_and_wait_op *)select_data)->wait, TRUE );
    case HORIZON_SELECT_KEYED_EVENT_WAIT:
    case HORIZON_SELECT_KEYED_EVENT_RELEASE:
        return HORIZON_STATUS_SUCCESS;
    case HORIZON_SELECT_NONE:
        return HORIZON_STATUS_TIMEOUT;
    default:
        return HORIZON_STATUS_INVALID_PARAMETER;
    }
}

#if defined(__SWITCH2__) && defined(NX_WAIT_TRACE)
/* Completed waits cannot explain a stall. Snapshot the pending game wait and
 * its potential producers without holding server locks during log output. */
void horizon_report_active_waits(void)
{
    struct pending_row {
        unsigned int tid, count, id, type, ready, target, creator, setter, sets, resets;
        unsigned long long age_ms, rip;
    } rows[8] = {0};
    unsigned int tids[8] = { __atomic_load_n(&nx_game.tid, __ATOMIC_RELAXED) };
    unsigned int n = 0, ntids = 1, i, j;
    unsigned long long now = armTicksToNs(armGetSystemTick());
    char line[256];

    if (!tids[0] || pthread_mutex_trylock(&horizon_server_objects_mutex)) return;
    for (i = 0; i < ntids && n < 8; ++i)
    {
        struct horizon_sync_waiter *w;
        for (w = horizon_sync_waiters; w; w = w->next)
            if (!w->completed && w->connection && w->connection->tid == tids[i]) break;
        if (!w) continue;
        for (j = 0; j < w->count && n < 8; ++j)
        {
            struct horizon_server_object *o = w->links[j].object;
            struct pending_row *r = &rows[n++];
            unsigned int k, l;
            r->tid = tids[i]; r->count = w->count; r->id = o->id; r->type = o->type;
            r->ready = o->signaled; r->rip = w->edge.rip;
            if (w->edge.start && now >= w->edge.start) r->age_ms = (now - w->edge.start) / 1000000;
            if (o->type == HORIZON_SERVER_OBJECT_MUTEX)
                r->target = horizon_mutex_owner_tid( &o->mutex ), r->ready = !o->mutex.count;
            else if (o->type == HORIZON_SERVER_OBJECT_THREAD)
                r->target = o->thread.tid, r->ready = o->thread.terminated;
            else if (o->type == HORIZON_SERVER_OBJECT_SEMAPHORE) r->ready = !!o->semaphore.count;
            else if (o->type == HORIZON_SERVER_OBJECT_EVENT)
            {
                r->ready = o->event.signaled;
                r->creator = o->event_creator; r->setter = o->event_setter;
                r->sets = o->event_sets; r->resets = o->event_resets;
            }
            /* A previous setter is a lead, not proof of ownership. */
            for (k = 0; k < 3 && ntids < 8; ++k)
            {
                unsigned int tid = !k ? r->target : k == 1 ? r->setter : r->creator;
                if (!tid) continue;
                for (l = 0; l < ntids && tids[l] != tid; ++l) {}
                if (l == ntids) tids[ntids++] = tid;
            }
        }
    }
    pthread_mutex_unlock(&horizon_server_objects_mutex);
    if (!n)
    {
        snprintf(line, sizeof(line), "[WAIT-ACTIVE] tid=%u no queued object", tids[0]);
        wine_nx_runtime_trace(line);
    }
    for (i = 0; i < n; ++i)
    {
        struct pending_row *r = &rows[i];
        snprintf(line, sizeof(line), "[WAIT-ACTIVE] tid=%u count=%u id=%u type=%u ready=%u target=%u creator=%u setter=%u sets=%u resets=%u age_ms=%llu rip=%llx",
                 r->tid,r->count,r->id,r->type,r->ready,r->target,r->creator,r->setter,r->sets,r->resets,r->age_ms,r->rip);
        wine_nx_runtime_trace(line);
    }
}
#endif

#include "horizon_wine_wait.h"

static void horizon_sync_unqueue_locked( struct horizon_sync_waiter *waiter )
{
    if (waiter->queued)
    {
        *waiter->prev = waiter->next;
        if (waiter->next) waiter->next->prev = waiter->prev;
        waiter->queued = 0;
    }
    if (waiter->wine_thread)
    {
        if (waiter->wine_thread->wait) end_wait( waiter->wine_thread, HORIZON_STATUS_TIMEOUT );
        waiter->wine_thread->owner = NULL;
        waiter->wine_thread = NULL;
    }
    waiter->count = 0;
}

static int horizon_sync_queue_locked( struct horizon_sync_waiter **active )
{
    struct horizon_sync_waiter *pending = *active, *waiter;
    const unsigned char *data = pending->data;
    const unsigned int *handles;
    unsigned int count, size = pending->request->size;
    struct object *objects[MAXIMUM_WAIT_OBJECTS];
    union select_op select_op;
    int op, registered;

    if (size < sizeof(op)) return 0;
    if (pending->data_size >= HORIZON_APC_RESULT_SIZE + size) data += HORIZON_APC_RESULT_SIZE;
    else if (pending->data_size < size) return 0;
    memcpy( &op, data, sizeof(op) );
    if (op == HORIZON_SELECT_WAIT || op == HORIZON_SELECT_WAIT_ALL)
    {
        const horizon_select_wait_op *wait = (const void *)data;

        if (size < offsetof( horizon_select_wait_op, handles[1] )) return 0;
        count = (size - offsetof( horizon_select_wait_op, handles )) / sizeof(*handles);
        handles = wait->handles;
    }
    else if (op == HORIZON_SELECT_SIGNAL_AND_WAIT)
    {
        if (size < offsetof( horizon_select_signal_and_wait_op, signal )) return 0;
        handles = &((const horizon_select_signal_and_wait_op *)data)->wait;
        count = 1;
    }
    else return 0;
    if (count > MAXIMUM_WAIT_OBJECTS || !pending->connection->thread ||
        pending->connection->thread->sync_thread.owner) return 0;

    if (!(waiter = horizon_bind_wait_locked( &pending->connection->thread->sync_thread, pending )))
    {
        pending->status = HORIZON_STATUS_NO_MEMORY;
        return -1;
    }

    for (unsigned int i = 0; i < count; i++)
    {
        struct horizon_server_object *object = horizon_server_find_handle_object_locked( handles[i], 0 );
        struct horizon_server_object *source = object;
        struct horizon_sync_link *link = &waiter->links[i];

        if (!object) goto unsupported;
        switch (object->type)
        {
        case HORIZON_SERVER_OBJECT_EVENT:
        case HORIZON_SERVER_OBJECT_MUTEX:
        case HORIZON_SERVER_OBJECT_SEMAPHORE:
        case HORIZON_SERVER_OBJECT_TIMER:
        case HORIZON_SERVER_OBJECT_PROCESS:
        case HORIZON_SERVER_OBJECT_THREAD:
        case HORIZON_SERVER_OBJECT_MSG_QUEUE:
        case HORIZON_SERVER_OBJECT_COMPLETION:
            break;
        case HORIZON_SERVER_OBJECT_COMPLETION_WAIT:
            if (!(source = object->wait_port)) goto unsupported;
            break;
        default:
            goto unsupported;
        }
        link->object = object;
        link->source = source;
        objects[i] = &object->wine;
    }
    select_op.op = op;
    *active = waiter;
    waiter->wine_thread = &waiter->connection->thread->sync_thread;
    waiter->wine_thread->owner = waiter;
    assert( !wine_select_current );
    wine_select_current = waiter->wine_thread;
    registered = wait_on( &select_op, count, objects, 0, INT64_MAX );
    wine_select_current = NULL;
    if (!registered)
    {
        /* All selected types have an infallible add_queue. Only the Wine
         * wait allocation can fail. Polling here would lose short pulses. */
        waiter->status = HORIZON_STATUS_NO_MEMORY;
        return -1;
    }
    waiter->count = count;
#ifdef NX_WAIT_TRACE
    /* FEX does not enter the Box64 hook that normally records the game TID. */
    if (nx_game_owner && !__atomic_load_n(&nx_game.tid,__ATOMIC_RELAXED))
        __atomic_store_n(&nx_game.tid,waiter->connection->tid,__ATOMIC_RELAXED);
    if (count == 1 && (nx_game_owner || (nx_last_tid && nx_last_tid==waiter->connection->tid)))
    {
        struct horizon_server_object *o = waiter->links[0].object;
        waiter->edge = (struct nx_wait_edge){ .start = armTicksToNs(armGetSystemTick()),
            .handle = handles[0], .id = o->id, .kind = "other",
            .rip = nx_game_owner ? __atomic_load_n(&nx_game.rip, __ATOMIC_RELAXED) : nx_last_guest };
        switch (o->type)
        {
        case HORIZON_SERVER_OBJECT_PROCESS: waiter->edge.kind="process"; break;
        case HORIZON_SERVER_OBJECT_THREAD: waiter->edge.kind="thread"; waiter->edge.owner=o->thread.tid; break;
        case HORIZON_SERVER_OBJECT_MUTEX: waiter->edge.kind="mutex"; waiter->edge.owner=horizon_mutex_owner_tid( &o->mutex ); break;
        case HORIZON_SERVER_OBJECT_EVENT:
            waiter->edge.kind=o->event.manual ? "manual-event" : "auto-event";
            waiter->edge.creator=o->event_creator;
            break;
        case HORIZON_SERVER_OBJECT_SEMAPHORE: waiter->edge.kind="semaphore"; break;
        case HORIZON_SERVER_OBJECT_TIMER: waiter->edge.kind="timer"; break;
        default: break;
        }
    }
#endif
    waiter->next = horizon_sync_waiters;
    waiter->prev = &horizon_sync_waiters;
    if (waiter->next) waiter->next->prev = &waiter->next;
    horizon_sync_waiters = waiter;
    waiter->queued = 1;
#ifdef __SWITCH2__
    if (pending->connection->direct_reply && count == 1)
    {
        extern void nx_crash_ec_wait( unsigned, const char *, uintptr_t ) __attribute__((weak));
        if (nx_crash_ec_wait)
        {
            struct horizon_server_object *object = waiter->links[0].object;
            const char *step = "EC queued object";
            switch (object->type)
            {
            case HORIZON_SERVER_OBJECT_EVENT:
                step = object->event.manual ? "EC queued manual event" : "EC queued auto event";
                break;
            case HORIZON_SERVER_OBJECT_MUTEX: step = "EC queued mutex"; break;
            case HORIZON_SERVER_OBJECT_THREAD: step = "EC queued thread"; break;
            case HORIZON_SERVER_OBJECT_PROCESS: step = "EC queued process"; break;
            case HORIZON_SERVER_OBJECT_SEMAPHORE: step = "EC queued semaphore"; break;
            case HORIZON_SERVER_OBJECT_TIMER: step = "EC queued timer"; break;
            }
            nx_crash_ec_wait( waiter->connection->tid, step, object->id );
        }
    }
#endif
    return 1;

unsupported:
    horizon_sync_unqueue_locked( waiter );
    return 0;
}

static void horizon_sync_notify_object_locked( struct horizon_server_object *object, int satisfy )
{
    struct wait_queue_entry *entry;

    if (object->type == HORIZON_SERVER_OBJECT_COMPLETION_WAIT && object->wait_port) object = object->wait_port;
    horizon_sync_notify_legacy_locked();
    if (satisfy)
    {
        /* end_wait may release the last waiter reference during traversal. */
        grab_object( object );
        wake_up( &object->wine, 0 );
        release_object( object );
    }
    else LIST_FOR_EACH_ENTRY( entry, &object->wine.wait_queue, struct wait_queue_entry, entry )
        horizon_sync_notify_locked( get_wait_queue_thread( entry )->owner );
}

static long long horizon_sync_queue_timeout_locked( unsigned int tid, long long timeout )
{
    struct horizon_msgq *queue = horizon_msgq_find( &horizon_msg_queues, tid );
    struct horizon_msgq_result *result;
    struct horizon_win_timer *timer;
    unsigned long long now = horizon_server_timer_clock(), deadline = ~0ULL;

    if (!queue) return timeout;
    if ((queue->wake_mask | queue->changed_mask) & HORIZON_MSGQ_QS_TIMER)
        for (timer = horizon_timers.head; timer; timer = timer->next)
            if (timer->tid == tid && timer->when > now && timer->when < deadline) deadline = timer->when;
    for (int list = 0; list < 2; list++)
        for (result = list ? queue->callback_results : queue->send_results; result; result = result->sender_next)
            if (!result->replied && result->has_deadline && result->deadline < deadline) deadline = result->deadline;
    if (deadline <= now) return 0;
    if (deadline - now < (unsigned long long)((timeout + 9999) / 10000)) timeout = (deadline - now) * 10000;
    return timeout;
}

static void horizon_sync_sleep_locked( struct horizon_sync_waiter *waiter, long long timeout )
{
    LARGE_INTEGER now;
    int have_time = 0;

    /* Keep quit responsive without rechecking ordinary waits every 20 ms. */
    if (timeout > 2500000) timeout = 2500000;
    for (unsigned int i = 0; i < waiter->count; i++)
    {
        struct horizon_server_object *object = waiter->links[i].object;

        if (object->type == HORIZON_SERVER_OBJECT_MSG_QUEUE)
            timeout = horizon_sync_queue_timeout_locked( object->queue_tid, timeout );
        if (object->type != HORIZON_SERVER_OBJECT_TIMER || !object->timer_when) continue;
        if (!have_time) { NtQuerySystemTime( &now ); have_time = 1; }
        if (object->timer_when <= now.QuadPart) return;
        if (timeout > object->timer_when - now.QuadPart) timeout = object->timer_when - now.QuadPart;
    }
    if (!timeout) return;
    waiter->notified = 0;
    condvarWaitTimeout( &waiter->cond.cond, &horizon_server_objects_mutex.normal, (u64)timeout * 100 );
#if defined(__SWITCH2__) && defined(NX_WAIT_TRACE)
    nx_wait_sleeps++;
#endif
}

/* Return -1 for an invalid wait target, 1 for a legacy polling source. */
static int horizon_server_handle_polls_locked( unsigned int handle )
{
    struct horizon_server_handle_entry *entry;

    if (handle == HORIZON_CURRENT_THREAD_HANDLE || handle == HORIZON_CURRENT_PROCESS_HANDLE) return 0;
    if (!handle || !(entry = horizon_server_find_handle_locked( handle ))) return -1;
    return entry->object->type == HORIZON_SERVER_OBJECT_MSG_QUEUE ||
           (entry->object->type == HORIZON_SERVER_OBJECT_TIMER && entry->object->timer_when);
}

/* Like Wine server/thread.c wait_on_handles(), resolve the complete set
 * before delivering an APC, consuming a signal or accepting a timeout.
 * Fold this into the existing initial polling scan under the object lock. */
static unsigned int horizon_server_prepare_wait_locked( const struct select_request *request,
                                                        const unsigned char *data, unsigned int data_size,
                                                        int *polls )
{
    const horizon_select_wait_op *wait;
    unsigned int count, i, size = request->size;
    int op;

    *polls = 0;
    if (!size) return HORIZON_STATUS_SUCCESS;
    if (size < sizeof(op) || size > data_size) return HORIZON_STATUS_INVALID_PARAMETER;
    if (data_size - size >= HORIZON_APC_RESULT_SIZE) data += HORIZON_APC_RESULT_SIZE;
    memcpy( &op, data, sizeof(op) );
    wait = (const void *)data;
    switch (op)
    {
    case HORIZON_SELECT_WAIT:
    case HORIZON_SELECT_WAIT_ALL:
        size -= offsetof( horizon_select_wait_op, handles );
        count = size / sizeof(wait->handles[0]);
        if (!count || count > MAXIMUM_WAIT_OBJECTS || size % sizeof(wait->handles[0]))
            return HORIZON_STATUS_INVALID_PARAMETER;
        for (i = 0; i < count; i++)
        {
            int poll = horizon_server_handle_polls_locked( wait->handles[i] );
            if (poll < 0 || (count > 1 && (wait->handles[i] == HORIZON_CURRENT_THREAD_HANDLE ||
                                           wait->handles[i] == HORIZON_CURRENT_PROCESS_HANDLE)))
                return HORIZON_STATUS_INVALID_HANDLE;
            *polls |= poll;
        }
        /* A wait-all cannot consume the same semaphore permit twice.
         * Compare object identity so duplicate handles are covered too. */
        if (op == HORIZON_SELECT_WAIT_ALL && count > 1)
        {
            struct horizon_server_object *seen[MAXIMUM_WAIT_OBJECTS];
            unsigned int n = 0, j;
            for (i = 0; i < count; i++)
            {
                struct horizon_server_object *object = horizon_server_find_handle_locked( wait->handles[i] )->object;
                if (object->type != HORIZON_SERVER_OBJECT_SEMAPHORE) continue;
                for (j = 0; j < n; j++)
                    if (seen[j] == object) return HORIZON_STATUS_INVALID_PARAMETER;
                seen[n++] = object;
            }
        }
        break;
    case HORIZON_SELECT_SIGNAL_AND_WAIT:
        /* An APC retry carries only the wait handle. */
        if (size < offsetof( horizon_select_signal_and_wait_op, signal ))
            return HORIZON_STATUS_INVALID_PARAMETER;
        *polls = horizon_server_handle_polls_locked(
            ((const horizon_select_signal_and_wait_op *)data)->wait );
        if (*polls < 0) return HORIZON_STATUS_INVALID_HANDLE;
        break;
    case HORIZON_SELECT_NONE:
    case HORIZON_SELECT_KEYED_EVENT_WAIT:
    case HORIZON_SELECT_KEYED_EVENT_RELEASE:
        break;
    default:
        return HORIZON_STATUS_INVALID_PARAMETER;
    }
    return HORIZON_STATUS_SUCCESS;
}

/* Whether a program's completion routines are being called at all: a handful of
 * lines, since a program that uses them uses them for everything it reads. */
static void horizon_report_user_apc( const char *what, unsigned int tid, unsigned int size, unsigned int status )
{
    static LONG reported;
    char message[192];

    if (__atomic_add_fetch( &reported, 1, __ATOMIC_RELAXED ) > 8) return;
    snprintf( message, sizeof(message), "[APC] %s %04x, %u bytes, status %08x", what, tid, size, status );
    wine_nx_runtime_trace( message );
}

/* Windows runs a thread's user APCs when it waits alertably, oldest first, and
 * the wait ends with STATUS_USER_APC rather than performing the wait: that is
 * how ReadFileEx's completion routine is called and how SleepEx returns
 * WAIT_IO_COMPLETION. The caller holds horizon_server_objects_mutex. */
static unsigned int horizon_server_queue_user_apc_locked( struct horizon_server_object *thread,
                                                          const unsigned char *call, unsigned int size )
{
    struct horizon_user_apc *apc;
    struct horizon_sync_waiter *waiter;

    if (!size || size > HORIZON_USER_APC_MAX) return HORIZON_STATUS_INVALID_PARAMETER;
    if (!(apc = calloc( 1, offsetof( struct horizon_user_apc, call[size] ) ))) return HORIZON_STATUS_NO_MEMORY;
    memcpy( apc->call, call, size );
    apc->size = size;
    if (thread->apc_last) thread->apc_last->next = apc;
    else thread->apc_first = apc;
    thread->apc_last = apc;
    horizon_sync_notify_legacy_locked();
    for (waiter = horizon_sync_waiters; waiter; waiter = waiter->next)
        if (waiter->connection->thread == thread && (waiter->request->flags & HORIZON_SELECT_ALERTABLE))
            horizon_sync_notify_locked( waiter );
    return HORIZON_STATUS_SUCCESS;
}

static struct horizon_user_apc *horizon_server_take_user_apc_locked( struct horizon_server_object *thread )
{
    struct horizon_user_apc *apc;

    if (!thread || !(apc = thread->apc_first)) return NULL;
    if (!(thread->apc_first = apc->next)) thread->apc_last = NULL;
    apc->next = NULL;
    return apc;
}

static int horizon_server_handle_queue_apc( struct horizon_server_connection *connection,
                                            const unsigned char *message,
                                            const unsigned char *data, unsigned int data_size )
{
    const struct queue_apc_request *request = (const void *)message;
    struct queue_apc_reply reply;
    struct horizon_server_object *thread;
    unsigned int status;

    memset( &reply, 0, sizeof(reply) );
#if defined(__SWITCH2__) && !defined(HORIZON_STANDALONE_SYNTAX)
    /* Wine routes VM calls on real process handles through queue_apc.
     * This server owns only the local process. After the same rights checks
     * as server/thread.c, let the client run invoke_system_apc locally. */
    if (data_size == sizeof(union apc_call))
    {
        union apc_call call;
        unsigned int required = 0;
        memcpy( &call, data, sizeof(call) );
        switch (call.type)
        {
        case APC_VIRTUAL_QUERY:
            required = PROCESS_QUERY_LIMITED_INFORMATION;
            break;
        case APC_VIRTUAL_ALLOC:
        case APC_VIRTUAL_ALLOC_EX:
        case APC_VIRTUAL_FREE:
        case APC_VIRTUAL_PROTECT:
            required = PROCESS_VM_OPERATION;
            break;
        default: break;
        }
        if (required)
        {
            struct horizon_server_handle_entry *entry;
            pthread_mutex_lock( &horizon_server_objects_mutex );
            if (request->handle == HORIZON_CURRENT_PROCESS_HANDLE) reply.self = 1;
            else if (!(entry = horizon_server_find_handle_locked( request->handle )))
                reply.__header.error = STATUS_INVALID_HANDLE;
            else if (entry->object->type != HORIZON_SERVER_OBJECT_PROCESS)
                reply.__header.error = STATUS_OBJECT_TYPE_MISMATCH;
            else if (!(entry->access & required)) reply.__header.error = STATUS_ACCESS_DENIED;
            else if (entry->object->process != &horizon_process) reply.__header.error = STATUS_NOT_SUPPORTED;
            else reply.self = 1;
            pthread_mutex_unlock( &horizon_server_objects_mutex );
            return horizon_server_write_reply( connection->reply_fd, &reply, sizeof(reply), NULL, 0 );
        }
    }
#endif
    pthread_mutex_lock( &horizon_server_objects_mutex );
    if ((thread = horizon_server_get_thread_locked( request->handle, &status )))
    {
        /* A queue_apc with no call asks only whether the thread is this one. */
        if (data_size) status = horizon_server_queue_user_apc_locked( thread, data, data_size );
        reply.self = connection->thread == thread;
    }
    horizon_report_user_apc( "queued for thread", thread ? thread->thread.tid : 0, data_size, status );
    pthread_mutex_unlock( &horizon_server_objects_mutex );
    reply.__header.error = status;
    /* Only a system APC is answered with a handle to collect a result from. */
    reply.handle = 0;
    return horizon_server_write_reply( connection->reply_fd, &reply, sizeof(reply), NULL, 0 );
}

static int horizon_server_select_signals( const struct select_request *request,
                                          const unsigned char *data, unsigned int data_size )
{
    int op;

    if (request->size < sizeof(op)) return 0;
    if (data_size >= HORIZON_APC_RESULT_SIZE + request->size) data += HORIZON_APC_RESULT_SIZE;
    else if (data_size < request->size) return 0;
    memcpy( &op, data, sizeof(op) );
    return op == HORIZON_SELECT_SIGNAL_AND_WAIT && request->size >= sizeof(horizon_select_signal_and_wait_op);
}

/* server/async.c's async_set_result: how an operation on a socket that has
 * ended is told -- its completion routine as a user APC on the thread that
 * started it, or a packet on the socket's port, and its event. */
static void horizon_async_finish_locked( struct horizon_async *async, unsigned int status,
                                         unsigned long long total )
{
    struct horizon_server_object *port = async->port, *thread;
    unsigned int actions;

    actions = horizon_async_completion( async, HORIZON_NT_ERROR( status ), port != NULL,
                                        async->port_flags & HORIZON_FILE_SKIP_COMPLETION_PORT_ON_SUCCESS );
    if (actions & HORIZON_ASYNC_APC)
    {
        unsigned char call[HORIZON_APC_CALL_SIZE];
        unsigned int type = HORIZON_APC_USER;

        /* union apc_call's user: func, then apc_context, the status block, 0. */
        memset( call, 0, sizeof(call) );
        memcpy( call, &type, sizeof(type) );
        memcpy( call + 8, &async->data.apc, 8 );
        memcpy( call + 16, &async->data.apc_context, 8 );
        memcpy( call + 24, &async->data.iosb, 8 );
        for (thread = horizon_server_threads; thread; thread = thread->thread_next)
            if (thread->thread.tid == async->owner_tid) break;
        if (thread) horizon_server_queue_user_apc_locked( thread, call, sizeof(call) );
    }
    if (actions & HORIZON_ASYNC_POST)
        horizon_server_post_completion_locked( port, async->port_key, async->data.apc_context, status, total );
    if ((actions & HORIZON_ASYNC_EVENT) && async->event) horizon_signal_event_locked( async->event );
    if (async->pending) horizon_report_async( "done", async, status );
}

/* What the client's callback made of an operation it ran as a system APC,
 * which comes back with its next select: not ready after all, and it waits
 * for the socket again, or ended. */
static void horizon_server_async_result_locked( const struct select_request *request,
                                                const unsigned char *data, unsigned int data_size )
{
    struct horizon_async *async;
    unsigned int status, total;

    if (!request->prev_apc || !(async = horizon_async_find_apc( &horizon_asyncs, horizon_process.id, request->prev_apc ))) return;
    async->apc_id = 0;
    status = HORIZON_STATUS_PENDING;
    total = 0;
    if (data_size >= HORIZON_APC_RESULT_SIZE + request->size)
    {
        memcpy( &status, data + 4, sizeof(status) );  /* union apc_result's async_io */
        memcpy( &total, data + 8, sizeof(total) );
    }
    if (status == HORIZON_STATUS_PENDING)
    {
        async->state = HORIZON_ASYNC_QUEUED;
        async->status = HORIZON_STATUS_ALERTED;
        return;
    }
    horizon_async_remove( &horizon_asyncs, async );
    horizon_async_finish_locked( async, status, total );
    horizon_server_async_free_locked( async );
}

/* An operation ready for this thread to run, as server/async.c's
 * async_terminate hands it over: APC_ASYNC_IO with ALERTED to do it now (or
 * fetch what an accept left), or how it ended. */
static unsigned int horizon_server_async_apc_locked( struct horizon_server_connection *connection,
                                                     unsigned char *call )
{
    struct horizon_async *async;
    unsigned int type = HORIZON_APC_ASYNC_IO, result;

    if (!horizon_asyncs.head ||
        !(async = horizon_async_ready_for( &horizon_asyncs, connection->pid, connection->tid, horizon_async_now(),
                                           HORIZON_ASYNC_STALE )))
        return 0;
    if (!++horizon_async_apc_ids) ++horizon_async_apc_ids;
    horizon_async_run( &horizon_asyncs, async, horizon_async_apc_ids );
    result = async->status == HORIZON_STATUS_ALERTED ? async->out_info : 0;
    memset( call, 0, HORIZON_APC_CALL_SIZE );
    memcpy( call, &type, sizeof(type) );
    memcpy( call + 4, &async->status, sizeof(async->status) );
    memcpy( call + 8, &async->data.user, 8 );
    memcpy( call + 16, &async->data.iosb, 8 );
    memcpy( call + 24, &result, sizeof(result) );
    return async->apc_id;
}

static int horizon_server_handle_select( struct horizon_server_connection *connection,
                                         const unsigned char *message,
                                         const unsigned char *data, unsigned int data_size )
{
    const struct select_request *request = (const void *)message;
    unsigned char system_call[HORIZON_APC_CALL_SIZE];
    struct horizon_user_apc *apc = NULL;
    struct select_reply reply;
    struct horizon_sync_waiter pending = { .connection = connection, .request = request,
        .data = data, .data_size = data_size }, *waiter = &pending;
    int polls, signals, ret, queued = -1;
#ifndef HORIZON_STANDALONE_SYNTAX
    struct
    {
        unsigned char call[HORIZON_APC_CALL_SIZE];
        struct context_data contexts[2];
    } suspend_reply;
    const unsigned char *suspend_contexts = NULL;
    unsigned int suspend_context_count = 0, suspend_reply_size = 0;
#endif

    memset( &reply, 0, sizeof(reply) );
    /* Deadlines use 100ns units: negative performance time, positive wall time. */
    horizon_server_sync_lock( connection );
    horizon_server_async_result_locked( request, data, data_size );
    reply.__header.error = horizon_server_prepare_wait_locked( request, data, data_size, &polls );
    if (reply.__header.error) goto done;
    signals = horizon_server_select_signals( request, data, data_size );
#ifndef HORIZON_STANDALONE_SYNTAX
    if (connection->direct_reply && connection->direct_contexts)
    {
        suspend_contexts = connection->direct_contexts;
        unsigned int size = request->__header.request_size - data_size;
        if (request->__header.request_size < data_size || size % sizeof(struct context_data) ||
            size > sizeof(suspend_reply.contexts))
        {
            reply.__header.error = HORIZON_STATUS_INVALID_PARAMETER;
            goto done;
        }
        suspend_context_count = size / sizeof(struct context_data);
    }
    else if (data_size >= HORIZON_APC_RESULT_SIZE + request->size + sizeof(struct context_data))
    {
        unsigned int offset = HORIZON_APC_RESULT_SIZE + request->size;
        unsigned int size = data_size - offset;

        if (!(size % sizeof(struct context_data)) && size / sizeof(struct context_data) <= 2)
        {
            suspend_contexts = data + offset;
            suspend_context_count = size / sizeof(struct context_data);
        }
    }
#endif
    for (int initial = 1;; initial = 0)
    {
        LARGE_INTEGER now;
        long long timeout = 0x7fffffffffffffffLL;

#ifdef __SWITCH2__
        if (connection->direct_reply && __atomic_load_n( &horizon_process_ending, __ATOMIC_ACQUIRE ))
        {
            reply.__header.error = HORIZON_STATUS_PROCESS_IS_TERMINATING;
            break;
        }
#endif
#ifndef HORIZON_STANDALONE_SYNTAX
        if (connection->thread && connection->thread->thread.started &&
            (connection->thread->thread.suspend || connection->thread->context_readers))
        {
            struct horizon_server_object *thread = connection->thread;
            int suspended = !!thread->thread.suspend;

            /* Keep Wine's pins across suspension. check_wait prevents
             * acquisition until resume, even if a handle number is reused. */
            if (!thread->thread_context_valid)
            {
                /* Almost all waits finish without suspension. Avoid clearing
                 * and copying both contexts under the global object lock. */
                if (!suspend_reply_size)
                {
                    memset( &suspend_reply, 0, sizeof(suspend_reply) );
                    if (suspend_context_count)
                        memcpy( suspend_reply.contexts, suspend_contexts,
                                suspend_context_count * sizeof(struct context_data) );
                }
                thread->thread_contexts = suspend_reply.contexts;
                thread->thread_context_count = suspend_context_count;
                thread->thread_context_valid = 1;
                horizon_server_signal_changed_locked();
            }
            while ((thread->thread.suspend || thread->context_readers) && !thread->thread.terminated)
            {
#ifdef __SWITCH2__
                if (connection->direct_reply && __atomic_load_n( &horizon_process_ending, __ATOMIC_ACQUIRE )) break;
#endif
                horizon_server_sleep_locked( HORIZON_SERVER_WAIT_SLICE );
                /* Only a quit safe point may unwind a suspended pipe request. */
                if (!connection->direct_reply)
                {
                    extern volatile int wine_nx_quit_requested __attribute__((weak));
                    if (&wine_nx_quit_requested && wine_nx_quit_requested)
                    {
                        horizon_sync_unqueue_locked( waiter );
                        waiter = &pending;
                        queued = -1;
                        horizon_server_quit_check_locked();
                    }
                }
            }
            thread->thread_contexts = NULL;
            thread->thread_context_valid = 0;
            thread->thread_context_count = 0;
#ifdef __SWITCH2__
            if (connection->direct_reply && __atomic_load_n( &horizon_process_ending, __ATOMIC_ACQUIRE ))
            {
                reply.__header.error = HORIZON_STATUS_PROCESS_IS_TERMINATING;
                break;
            }
#endif
            /* Suspend/GetContext/Resume is also read-only. Only send
             * registers back to ntdll if SetContext actually changed them. */
            if (suspend_context_count)
            {
                unsigned int bytes = suspend_context_count * sizeof(struct context_data);
                suspend_reply_size = memcmp( suspend_reply.contexts, suspend_contexts, bytes ) ?
                                     HORIZON_APC_CALL_SIZE + bytes : 0;
                if (thread->thread.terminated || ((suspended || suspend_reply_size) && !request->size && !request->timeout))
                {
                    reply.__header.error = thread->thread.terminated ? HORIZON_STATUS_ACCESS_DENIED :
                                                                     HORIZON_STATUS_SUCCESS;
                    break;
                }
                /* Suspension is not satisfaction of the original wait.
                 * Keep its timeout/event/APC semantics after Resume. Retain
                 * modified snapshots if this wait is suspended again. */
            }
            if (thread->thread.terminated)
            {
                reply.__header.error = HORIZON_STATUS_ACCESS_DENIED;
                break;
            }
        }
#endif

        if (waiter->completed)
        {
            reply.__header.error = waiter->status;
            break;
        }

        if (initial && signals)
        {
            const unsigned char *select_data = data;
            const horizon_select_signal_and_wait_op *op;

            if (data_size >= HORIZON_APC_RESULT_SIZE + request->size) select_data += HORIZON_APC_RESULT_SIZE;
            op = (const void *)select_data;
            reply.__header.error = horizon_server_wait_object_locked( op->wait, FALSE );
            if (reply.__header.error != HORIZON_STATUS_SUCCESS && reply.__header.error != HORIZON_STATUS_TIMEOUT) break;
            reply.__header.error = horizon_server_signal_object_locked( op->signal );
            if (reply.__header.error) break;
        }
        if ((reply.apc_handle = horizon_server_async_apc_locked( connection, system_call )))
        {
            reply.__header.error = HORIZON_STATUS_KERNEL_APC;
            break;
        }

        /* Before the wait itself, as Windows does: an APC that arrived while
         * the thread ran is due the moment it waits alertably. */
        if ((request->flags & HORIZON_SELECT_ALERTABLE) &&
            (apc = horizon_server_take_user_apc_locked( connection->thread )))
        {
            reply.__header.error = HORIZON_STATUS_USER_APC;
            horizon_report_user_apc( "run by thread", connection->thread->thread.tid, apc->size, 0 );
            break;
        }
        horizon_server_update_timers_locked();
        if (waiter->completed)
        {
            reply.__header.error = waiter->status;
            break;
        }
        reply.__header.error = waiter->queued ? horizon_sync_check_locked( waiter ) :
                             horizon_server_select_status( request, data, data_size );
        if (reply.__header.error != HORIZON_STATUS_TIMEOUT || !request->timeout) break;
        if (request->timeout != 0x7fffffffffffffffLL)
        {
            if (request->timeout < 0)
            {
                NtQueryPerformanceCounter( &now, NULL );
                if (now.QuadPart > -(request->timeout + 1)) break;
                timeout = -(request->timeout + 1) - now.QuadPart + 1;
            }
            else
            {
                NtQuerySystemTime( &now );
                if (now.QuadPart >= request->timeout) break;
                timeout = request->timeout - now.QuadPart;
            }
        }
        if (queued < 0 && (queued = horizon_sync_queue_locked( &waiter )) < 0)
        {
            reply.__header.error = waiter->status;
            break;
        }
        if (queued > 0) horizon_sync_sleep_locked( waiter, timeout );
        else
        {
            if (polls && timeout > HORIZON_SERVER_POLL_INTERVAL) timeout = HORIZON_SERVER_POLL_INTERVAL;
            horizon_server_sleep_locked( timeout );
        }
        {
            extern volatile int wine_nx_quit_requested __attribute__((weak));

#ifdef __SWITCH2__
            /* Finish the direct call normally, unlinking the waiter
             * and restoring the previous connection before parking. */
            if (connection->direct_reply && __atomic_load_n( &horizon_process_ending, __ATOMIC_ACQUIRE )) continue;
#endif
            /* A quit arriving after this test must wait for the next slice.
             * Never park or unwind while a waiter is still linked. */
            if (&wine_nx_quit_requested && wine_nx_quit_requested)
            {
                if (waiter->queued)
                {
                    horizon_sync_unqueue_locked( waiter );
                    waiter = &pending;
                    queued = -1;
                }
                horizon_server_quit_check_locked();
            }
        }
    }
done:
#ifdef NX_WAIT_TRACE
    if (waiter->queued && waiter->edge.start)
    {
        waiter->edge.end = armTicksToNs(armGetSystemTick());
        waiter->edge.status = reply.__header.error;
        if (waiter->count)
        {
            waiter->edge.setter = waiter->links[0].object->event_setter;
            waiter->edge.sets = waiter->links[0].object->event_sets;
        }
        if (nx_game_owner) nx_wait_submit(&waiter->edge);
        else nx_worker_wait(connection->tid,&waiter->edge);
    }
#endif
    horizon_sync_unqueue_locked( waiter );
    pthread_mutex_unlock( &horizon_server_objects_mutex );
    reply.signaled = 1;

    TRACE( "Horizon server select size %u timeout %lld status %08x.\n",
           request->size, request->timeout, reply.__header.error );
#ifndef HORIZON_STANDALONE_SYNTAX
    if (suspend_reply_size)
    {
        unsigned int size = min( suspend_reply_size, request->__header.reply_size );

        if (reply.apc_handle) memcpy( suspend_reply.call, system_call, sizeof(system_call) );
        else if (apc)
        {
            memcpy( suspend_reply.call, apc->call, min( apc->size, (unsigned int)sizeof(suspend_reply.call) ) );
            free( apc );
        }
        reply.__header.reply_size = size;
        return horizon_server_sync_reply( connection, &reply, sizeof(reply), &suspend_reply, size );
    }
#endif
    if (reply.apc_handle)
    {
        unsigned int size = min( (unsigned int)sizeof(system_call), request->__header.reply_size );

        reply.__header.reply_size = size;
        return horizon_server_sync_reply( connection, &reply, sizeof(reply), system_call, size );
    }
    if (apc)
    {
        unsigned int size = min( apc->size, request->__header.reply_size );

        reply.__header.reply_size = size;
        ret = horizon_server_sync_reply( connection, &reply, sizeof(reply), apc->call, size );
        free( apc );
        return ret;
    }
    return horizon_server_sync_reply( connection, &reply, sizeof(reply), NULL, 0 );
}

int horizon_server_sync_call( unsigned int tid, const void *message, const void *data,
                              unsigned int data_size, void *reply, void *reply_data, const void *contexts )
{
    const struct request_header *request = message;
    struct horizon_server_connection connection = {0}, *previous;
    struct horizon_server_object *thread;
    int (*handler)( struct horizon_server_connection *, const unsigned char * ) = NULL;
    int status;

    if (!horizon_fast_sync_enabled || !tid) return 0;
    if (request->reply_size && !reply_data) return 0;
#ifndef HORIZON_STANDALONE_SYNTAX
    if (contexts)
    {
        const struct select_request *select = message;
        if (request->req != REQ_select || data_size < HORIZON_APC_RESULT_SIZE ||
            data_size - HORIZON_APC_RESULT_SIZE != select->size || request->request_size < data_size) return 0;
        unsigned int tail = request->request_size - data_size;
        if ((tail != sizeof(struct context_data) && tail != 2 * sizeof(struct context_data)) ||
            request->reply_size < HORIZON_APC_CALL_SIZE + tail) return 0;
    }
    else
#endif
    if (request->request_size != data_size) return 0;
    switch (request->req)
    {
    case REQ_select: break;
    case REQ_event_op: handler = horizon_server_handle_event_op; break;
    case REQ_query_event: handler = horizon_server_handle_query_event; break;
    case REQ_release_mutex: handler = horizon_server_handle_release_mutex; break;
    case REQ_query_mutex: handler = horizon_server_handle_query_mutex; break;
    case REQ_release_semaphore: handler = horizon_server_handle_release_semaphore; break;
    case REQ_query_semaphore: handler = horizon_server_handle_query_semaphore; break;
    default: return 0;
    }
    if (!horizon_sync_thread)
    {
        pthread_once( &horizon_sync_thread_once, horizon_sync_init_thread_key );
        if (!horizon_sync_thread_key_valid) return 0;
    }
    pthread_mutex_lock( &horizon_server_objects_mutex );
    if (!(thread = horizon_sync_get_thread_locked( tid )))
    {
        pthread_mutex_unlock( &horizon_server_objects_mutex );
        return 0;
    }

    connection.tid = tid;
    connection.pid = thread->thread.pid;
    connection.owner = horizon_find_process_locked( connection.pid );
    if (!connection.owner && horizon_root_process.id)
    {
        pthread_mutex_unlock( &horizon_server_objects_mutex );
        return 0;
    }
    connection.thread = thread;
    connection.direct_reply = reply;
    connection.direct_data = reply_data;
    connection.direct_contexts = contexts;
    connection.direct_size = request->reply_size;
    previous = horizon_server_current;
    horizon_server_current = &connection;
    if (handler) status = handler( &connection, message );
    else status = horizon_server_handle_select( &connection, message, data, data_size );
    horizon_server_current = previous;

    if (status)
    {
        struct reply_header *header = reply;
        memset( reply, 0, HORIZON_SERVER_FIXED_MESSAGE_SIZE );
        header->error = HORIZON_STATUS_UNSUCCESSFUL;
    }
    return 1;
}

/* Every Windows thread had a server thread of its own for as long as it lived,
 * so a program could have only half the threads the system allows (96 for an
 * application): a game beside Valve's client engine, which keeps about twenty
 * of its own, could not start its physics threads. Most threads ask the server
 * for nothing for long stretches (waits and events are answered in the
 * client), so a server thread leaves after a quiet second and the next request
 * starts one again. */
#define HORIZON_SERVER_IDLE_MS 1000
static volatile LONG horizon_server_parks, horizon_server_resumes;

static void *horizon_server_thread( void *param );

#ifdef __SWITCH2__
/* Small FEX sessions have room for a persistent reader per client. Avoid
 * repeated teardown and pthread creation inside request writes. Recheck
 * pressure on each timed wake without taking the object lock under the pipe lock. */
static u64 horizon_server_first_idle;
static unsigned int horizon_server_deferred;

static int horizon_defer_park( struct horizon_server_connection *connection, u64 now )
{
    u64 first = __atomic_load_n( &horizon_server_first_idle, __ATOMIC_RELAXED );
    if (!horizon_uses_fex()) return 0;
    if (!first)
    {
        if (__atomic_compare_exchange_n( &horizon_server_first_idle, &first, now, 0,
                                         __ATOMIC_RELAXED, __ATOMIC_RELAXED )) first = now;
    }
    unsigned int clients = __atomic_load_n( &horizon_lifecycle.connections, __ATOMIC_RELAXED );
    /* A periodic request just over the idle threshold can otherwise pay
     * for a new native thread on every round trip. Only keep a recently
     * restarted reader warm. New connections and high pressure retain
     * the original one-second parking policy. */
    if (clients < 32 && connection->resumed_at && now >= connection->resumed_at &&
        armTicksToNs( now - connection->resumed_at ) < 3000000000ULL)
    {
        __atomic_add_fetch( &horizon_server_deferred, 1, __ATOMIC_RELAXED );
        return 1;
    }
    if (clients >= 24 || (clients > 8 && now >= first && armTicksToNs( now - first ) >= 6000000000ULL))
        return 0;
    __atomic_add_fetch( &horizon_server_deferred, 1, __ATOMIC_RELAXED );
    return 1;
}

void wine_nx_server_stats( unsigned int *live, unsigned int *deferred,
                           unsigned int *parks, unsigned int *resumes )
{
    *live = __atomic_load_n( &horizon_lifecycle.connections, __ATOMIC_RELAXED );
    *deferred = __atomic_load_n( &horizon_server_deferred, __ATOMIC_RELAXED );
    *parks = __atomic_load_n( &horizon_server_parks, __ATOMIC_RELAXED );
    *resumes = __atomic_load_n( &horizon_server_resumes, __ATOMIC_RELAXED );
}
#endif

static int horizon_server_idle( struct horizon_server_connection *connection )
{
    struct horizon_pipe *pipe = connection->request_pipe;
    u64 start;

    if (!connection->thread || !pipe) return 0;
    pthread_mutex_lock( &pipe->mutex );
    start = armGetSystemTick();
    while (pipe->write_open && !pipe->used)
    {
        u64 now = armGetSystemTick();
        if (armTicksToNs( now - start ) >= HORIZON_SERVER_IDLE_MS * 1000000ull
#ifdef __SWITCH2__
            && !horizon_defer_park( connection, now )
#endif
           )
        {
#ifdef __SWITCH2__
            connection->parked_at = now;
#endif
            pipe->parked = connection;
            pthread_mutex_unlock( &pipe->mutex );
            return 1;
        }
        pipe->read_waiters++;
        horizon_cond_wait_quit( &pipe->can_read, &pipe->mutex );
        pipe->read_waiters--;
    }
    pthread_mutex_unlock( &pipe->mutex );
    return 0;
}

static void horizon_server_resume( struct horizon_server_connection *connection )
{
    pthread_t thread;
    unsigned int tries = 0;

    /* A new thread starts on the default core; it follows the client again. */
    connection->core_mask = 0;
#ifdef __SWITCH2__
    u64 now = armGetSystemTick();
    connection->resumed_at = connection->parked_at && now >= connection->parked_at &&
        armTicksToNs( now - connection->parked_at ) < 1000000000ULL ? now : 0;
#endif
    __atomic_add_fetch( &horizon_server_resumes, 1, __ATOMIC_RELAXED );
    /* The client waits for this thread's reply, so there is no giving up: a
     * thread slot frees when another server thread goes quiet. */
    while (pthread_create( &thread, NULL, horizon_server_thread, connection ))
    {
        if (!tries++) wine_nx_runtime_trace( "[SERVER] no thread for a returning client yet; retrying" );
        svcSleepThread( 10000000 );
    }
}

static void horizon_finish_connection( struct horizon_server_connection *connection )
{
    /* The client closed its request pipe last in exit_thread: every Windows
     * frame is gone. Close our ends before signaling so a joiner observes
     * released pipes, then queue this pthread to be joined by another one. */
    if (connection->request_fd != -1) close( connection->request_fd );
    if (connection->reply_fd != -1) close( connection->reply_fd );
    if (connection->wait_fd != -1) close( connection->wait_fd );
    pthread_mutex_lock( &horizon_server_objects_mutex );
    if (connection->thread)
    {
        horizon_server_end_thread_locked( connection );
        __atomic_sub_fetch( &horizon_lifecycle.connections, 1, __ATOMIC_RELAXED );
    }
    pthread_mutex_unlock( &horizon_server_objects_mutex );
    free( connection );
}

#ifdef __SWITCH2__
/* A parked connection has no server reader. Take ownership under the same
 * lock as horizon_server_idle, then close outside both the pipe and libc fd
 * locks. The ordinary close path still wakes active readers and handles
 * pending requests. Only the exiting client owns the request writer. */
unsigned int wine_nx_inline_closes;
int horizon_close_worker_request( int fd )
{
    struct horizon_pipe *pipe = horizon_pipe_from_fd( fd );
    struct horizon_server_connection *connection = NULL, *previous;

    if (pipe)
    {
        pthread_mutex_lock( &pipe->mutex );
        if (pipe->parked && pipe->write_open && !pipe->used)
        {
            connection = pipe->parked;
            pipe->parked = NULL;
        }
        pthread_mutex_unlock( &pipe->mutex );
    }
    close( fd );
    if (!connection) return 0;
    previous = horizon_server_current;
    horizon_server_current = connection;
    horizon_finish_connection( connection );
    horizon_server_current = previous;
    __atomic_add_fetch( &wine_nx_inline_closes, 1, __ATOMIC_RELAXED );
    return 1;
}
#endif

static void *horizon_server_thread( void *param )
{
    extern uint64_t wine_nx_request_begin(char, unsigned int, unsigned int, const char *, unsigned int,
                                        int64_t, const void *, unsigned int, uint64_t) __attribute__((weak));
    extern void wine_nx_request_end(uint64_t) __attribute__((weak));
    struct horizon_server_connection *connection = param;
    unsigned char message[HORIZON_SERVER_FIXED_MESSAGE_SIZE];
    struct horizon_zombie *zombie;

    horizon_server_current = connection;
    connection->request_pipe = horizon_pipe_from_fd( connection->request_fd );
    if (wine_nx_thread_register) wine_nx_thread_register( 's', connection->tid, NULL );
    /* A client blocks until this thread replies. At the program threads'
     * priority (59) it waited for a round-robin slice behind whatever else ran
     * on the core: 0.1-0.9 ms per request in NFSU2. Above them, below the audio
     * feeder (56), it answers as soon as the client blocks. */
    svcSetThreadPriority( CUR_THREAD_HANDLE, 0x39 );
    for (;;)
    {
        {
            extern volatile int wine_nx_quit_requested __attribute__((weak));
            extern void wine_nx_quit_point( void ) __attribute__((weak));

            if (&wine_nx_quit_requested && wine_nx_quit_requested && &wine_nx_quit_point) wine_nx_quit_point();
        }
        struct request_header *header = (void *)message;
        unsigned char *request_data = NULL;
        int status = 0;
        int ret;

        if (horizon_server_idle( connection ))
        {
            /* Nothing of the connection is this thread's: it only leaves. */
            if (__atomic_add_fetch( &horizon_server_parks, 1, __ATOMIC_RELAXED ) == 1)
                wine_nx_runtime_trace( "[SERVER] a quiet client's server thread left; the next request starts one" );
            goto leaving;
        }
        ret = horizon_read_exact( connection->request_fd, message, sizeof(message) );

        if (ret <= 0) break;
        horizon_server_follow_client( connection );
        if (header->request_size)
        {
            if (!(request_data = malloc( header->request_size )))
            {
                if (connection->reply_fd != -1)
                    status = horizon_server_write_status( connection->reply_fd, HORIZON_STATUS_NO_MEMORY );
                if (status) goto done;
                continue;
            }
            if (horizon_read_exact( connection->request_fd, request_data, header->request_size ) <= 0)
            {
                free( request_data );
                break;
            }
        }

        uint64_t trace_token = 0;
        if (wine_nx_request_begin && wine_nx_request_end)
            trace_token = wine_nx_request_begin('s', connection->tid, header->req, "handler", 0, 0,
                                               message + sizeof(*header), sizeof(message) - sizeof(*header), 0);
        switch (header->req)
        {
#if defined(__SWITCH2__) && !defined(HORIZON_STANDALONE_SYNTAX)
        case REQ_adjust_token_privileges:
            status = horizon_server_handle_adjust_token_privileges( connection, message );
            break;
        case REQ_get_token_groups:
            status = horizon_server_handle_token_groups( connection, message );
            break;
        case REQ_get_token_privileges:
            status = horizon_server_handle_token_privileges( connection, message );
            break;
        case REQ_get_system_handles:
            status = horizon_server_handle_system_handles( connection, message );
            break;
        case REQ_get_object_type:
        case REQ_get_object_types:
            status = horizon_server_handle_object_types( connection, message, header->req == REQ_get_object_types );
            break;
#endif
        case REQ_open_token:
            status = horizon_server_handle_open_token( connection, message );
            break;
        case REQ_get_token_sid:
            status = horizon_server_handle_registry_user( connection, message );
            break;
        case REQ_allocate_locally_unique_id:
            status = horizon_server_handle_allocate_locally_unique_id( connection );
            break;
        case REQ_create_key:
        case REQ_open_key:
        case REQ_delete_key:
        case REQ_enum_key:
        case REQ_set_key_value:
        case REQ_get_key_value:
        case REQ_enum_key_value:
        case REQ_delete_key_value:
        case REQ_set_registry_notification:
        case REQ_rename_key:
            status = horizon_server_handle_registry( connection, message, request_data, header->request_size );
            break;
        case REQ_init_first_thread:
            status = horizon_server_handle_init_first_thread( connection, message );
            break;
        case REQ_init_process_done:
            status = horizon_server_handle_init_process_done( connection, message );
            break;
        case REQ_init_thread:
            status = horizon_server_handle_init_thread( connection, message );
            break;
        case REQ_new_thread:
            status = horizon_server_handle_new_thread( connection, message );
            break;
        case REQ_suspend_thread:
            status = horizon_server_handle_suspend_thread( connection, message );
            break;
        case REQ_resume_thread:
            status = horizon_server_handle_resume_thread( connection, message );
            break;
        case REQ_get_thread_context:
            status = horizon_server_handle_get_thread_context( connection, message );
            break;
        case REQ_set_thread_context:
            status = horizon_server_handle_set_thread_context( connection, message, request_data,
                                                               header->request_size );
            break;
        case REQ_terminate_thread:
            status = horizon_server_handle_terminate_thread( connection, message );
            break;
        case REQ_get_thread_info:
            status = horizon_server_handle_get_thread_info( connection, message );
            break;
        case REQ_get_next_thread:
            status = horizon_server_handle_get_next_thread( connection, message );
            break;
        case REQ_get_thread_times:
            status = horizon_server_handle_get_thread_times( connection, message );
            break;
        case REQ_set_thread_info:
            status = horizon_server_handle_set_thread_info( connection, message );
            break;
        case REQ_open_file_object:
            status = horizon_server_handle_open_file_object( connection, message, request_data,
                                                             header->request_size );
            break;
        case REQ_ioctl:
            status = horizon_server_handle_ioctl( connection, message, request_data,
                                                  header->request_size );
            break;
        case REQ_create_named_pipe:
            status = horizon_server_handle_create_named_pipe( connection, message, request_data,
                                                              header->request_size );
            break;
        case REQ_set_named_pipe_info:
            status = horizon_server_handle_set_named_pipe_info( connection, message );
            break;
        case REQ_read:
        {
            const struct read_request *read_req = (const void *)message;
            struct read_reply reply = {0};
            reply.__header.error = horizon_pipe_queue( connection, &read_req->async, HORIZON_ASYNC_PIPE_READ,
                                                       read_req->__header.reply_size );
            status = horizon_server_write_reply( connection->reply_fd, &reply, sizeof(reply), NULL, 0 );
            break;
        }
        case REQ_recv_socket:
        case REQ_send_socket:
            status = horizon_server_handle_socket_io( connection, message );
            break;
        case REQ_socket_get_events:
            status = horizon_server_handle_socket_get_events( connection, message );
            break;
        case REQ_set_async_direct_result:
            status = horizon_server_handle_set_async_direct_result( connection, message );
            break;
        case REQ_get_async_result:
            status = horizon_server_handle_get_async_result( connection, message );
            break;
        case REQ_cancel_async:
            status = horizon_server_handle_cancel_async( connection, message );
            break;
        case REQ_queue_apc:
            status = horizon_server_handle_queue_apc( connection, message, request_data,
                                                      header->request_size );
            break;
        case REQ_close_handle:
            status = horizon_server_handle_close_handle( connection, message );
            break;
        case REQ_set_handle_info:
            status = horizon_server_handle_set_handle_info( connection, message );
            break;
        case REQ_dup_handle:
            status = horizon_server_handle_dup_handle( connection, message );
            break;
        case REQ_allocate_reserve_object:
            status = horizon_server_handle_allocate_reserve_object( connection, message );
            break;
        case REQ_compare_objects:
            status = horizon_server_handle_compare_objects( connection, message );
            break;
        case REQ_get_object_info:
            status = horizon_server_handle_get_object_info( connection, message );
            break;
        case REQ_set_object_permanence:
            status = horizon_server_write_status( connection->reply_fd, HORIZON_STATUS_SUCCESS );
            break;
#if defined(__SWITCH2__) && !defined(HORIZON_STANDALONE_SYNTAX)
        case REQ_get_process_info:
            status = horizon_server_handle_get_process_info( connection, message );
            break;
        case REQ_get_process_image_name:
            status = horizon_server_handle_get_process_image_name( connection, message );
            break;
        case REQ_read_process_memory:
            status = horizon_server_handle_read_process_memory( connection, message );
            break;
#endif
        case REQ_open_process:
            status = horizon_server_handle_open_process( connection, message );
            break;
        case REQ_open_thread:
            status = horizon_server_handle_open_thread( connection, message );
            break;
        case REQ_delete_atom:
        case REQ_get_atom_information:
        case REQ_add_atom:
        case REQ_find_atom:
        case REQ_add_user_atom:
        case REQ_get_user_atom_name:
            status = horizon_server_handle_atoms( connection, message, request_data, header->request_size );
            break;
        case REQ_send_message:
            status = horizon_server_handle_send_message( connection, message, request_data, header->request_size );
            break;
        case REQ_open_clipboard:
        case REQ_close_clipboard:
        case REQ_empty_clipboard:
        case REQ_set_clipboard_data:
        case REQ_get_clipboard_data:
        case REQ_get_clipboard_formats:
        case REQ_enum_clipboard_formats:
        case REQ_release_clipboard:
        case REQ_get_clipboard_info:
        case REQ_set_clipboard_viewer:
        case REQ_add_clipboard_listener:
        case REQ_remove_clipboard_listener:
            status = horizon_server_handle_clipboard( connection, header->req, message, request_data,
                                                      header->request_size );
            break;
        case REQ_reply_message:
            status = horizon_server_handle_reply_message( connection, message, request_data, header->request_size );
            break;
        case REQ_get_message_reply:
            status = horizon_server_handle_get_message_reply( connection, message );
            break;
        case REQ_get_msg_queue:
            status = horizon_server_handle_get_msg_queue( connection );
            break;
        case REQ_get_msg_queue_handle:
            status = horizon_server_handle_get_msg_queue_handle( connection );
            break;
        case REQ_set_queue_mask:
            status = horizon_server_handle_set_queue_mask( connection, message );
            break;
        case REQ_get_queue_status:
            status = horizon_server_handle_get_queue_status( connection, message );
            break;
        case REQ_post_quit_message:
            status = horizon_server_handle_post_quit_message( connection, message );
            break;
        case REQ_set_win_timer:
            status = horizon_server_handle_set_win_timer( connection, message );
            break;
        case REQ_kill_win_timer:
            status = horizon_server_handle_kill_win_timer( connection, message );
            break;
        case REQ_send_hardware_message:
            status = horizon_server_handle_send_hardware_message( connection, message );
            break;
        case REQ_get_message:
            status = horizon_server_handle_get_message( connection, message );
            break;
        case REQ_accept_hardware_message:
            status = horizon_server_handle_accept_hardware_message( connection, message );
            break;
        case REQ_set_hook:
        case REQ_remove_hook:
        case REQ_start_hook_chain:
        case REQ_finish_hook_chain:
        case REQ_get_hook_info:
            status = horizon_server_handle_hooks( connection, message, request_data, header->request_size );
            break;
        case REQ_alloc_user_handle:
            status = horizon_server_handle_alloc_user_handle( connection, message );
            break;
        case REQ_free_user_handle:
            status = horizon_server_handle_free_user_handle( connection, message );
            break;
        case REQ_select:
            status = horizon_server_handle_select( connection, message, request_data, header->request_size );
            break;
        case REQ_create_event:
            status = horizon_server_handle_create_event( connection, message, request_data, header->request_size );
            break;
        case REQ_event_op:
            status = horizon_server_handle_event_op( connection, message );
            break;
        case REQ_query_event:
            status = horizon_server_handle_query_event( connection, message );
            break;
        case REQ_create_completion:
            status = horizon_server_handle_create_completion( connection, request_data, header->request_size );
            break;
        case REQ_open_completion:
            status = horizon_server_handle_open_named_object( connection, message, request_data,
                                                              header->request_size, HORIZON_SERVER_OBJECT_COMPLETION );
            break;
        case REQ_add_completion:
            status = horizon_server_handle_add_completion( connection, message );
            break;
        case REQ_remove_completion:
            status = horizon_server_handle_remove_completion( connection, message );
            break;
        case REQ_get_thread_completion:
            status = horizon_server_handle_get_thread_completion( connection );
            break;
        case REQ_query_completion:
            status = horizon_server_handle_query_completion( connection, message );
            break;
        case REQ_set_completion_info:
            status = horizon_server_handle_set_completion_info( connection, message );
            break;
        case REQ_add_fd_completion:
            status = horizon_server_handle_add_fd_completion( connection, message );
            break;
        case REQ_set_fd_completion_mode:
            status = horizon_server_handle_set_fd_completion_mode( connection, message );
            break;
        case REQ_open_event:
            status = horizon_server_handle_open_named_object( connection, message, request_data,
                                                              header->request_size, HORIZON_SERVER_OBJECT_EVENT );
            break;
#if defined(__SWITCH2__) && !defined(HORIZON_STANDALONE_SYNTAX)
        case REQ_open_symlink:
            status = horizon_server_handle_open_symlink( connection, message, request_data, header->request_size );
            break;
        case REQ_query_symlink:
            status = horizon_server_handle_query_symlink( connection, message );
            break;
#endif
        case REQ_open_directory:
            status = horizon_server_handle_open_directory( connection, message, request_data,
                                                           header->request_size );
            break;
        case REQ_get_directory_entries:
            status = horizon_server_handle_get_directory_entries( connection, message );
            break;
        case REQ_update_rawinput_devices:
            status = horizon_server_handle_update_rawinput_devices( connection, request_data,
                                                                    header->request_size );
            break;
        case REQ_create_keyed_event:
            status = horizon_server_handle_create_keyed_event( connection, request_data, header->request_size );
            break;
        case REQ_open_keyed_event:
            status = horizon_server_handle_open_named_object(
                connection, message, request_data, header->request_size, HORIZON_SERVER_OBJECT_KEYED_EVENT );
            break;
        case REQ_create_mutex:
            status = horizon_server_handle_create_mutex( connection, message, request_data, header->request_size );
            break;
        case REQ_release_mutex:
            status = horizon_server_handle_release_mutex( connection, message );
            break;
        case REQ_open_mutex:
            status = horizon_server_handle_open_named_object( connection, message, request_data,
                                                              header->request_size, HORIZON_SERVER_OBJECT_MUTEX );
            break;
        case REQ_query_mutex:
            status = horizon_server_handle_query_mutex( connection, message );
            break;
        case REQ_create_semaphore:
            status = horizon_server_handle_create_semaphore( connection, message, request_data,
                                                             header->request_size );
            break;
        case REQ_release_semaphore:
            status = horizon_server_handle_release_semaphore( connection, message );
            break;
        case REQ_query_semaphore:
            status = horizon_server_handle_query_semaphore( connection, message );
            break;
        case REQ_open_semaphore:
            status = horizon_server_handle_open_named_object(
                connection, message, request_data, header->request_size, HORIZON_SERVER_OBJECT_SEMAPHORE );
            break;
        case REQ_create_file:
            status = horizon_server_handle_create_file( connection, message, request_data, header->request_size );
            break;
        case REQ_get_handle_unix_name:
            status = horizon_server_handle_get_handle_unix_name( connection, message );
            break;
        case REQ_set_fd_eof_info:
            status = horizon_server_handle_set_fd_eof_info( connection, message );
            break;
        case REQ_lock_file:
            status = horizon_server_handle_lock_file( connection, message );
            break;
        case REQ_unlock_file:
            status = horizon_server_handle_unlock_file( connection, message );
            break;
        case REQ_set_fd_disp_info:
            status = horizon_server_handle_set_fd_disp_info( connection, message );
            break;
        case REQ_set_fd_name_info:
            status = horizon_server_handle_set_fd_name_info( connection, message, request_data,
                                                             header->request_size );
            break;
        case REQ_get_handle_fd:
            status = horizon_server_handle_get_handle_fd( connection, message );
            break;
        case REQ_query_directory_file:
            status = horizon_server_handle_query_directory_file( connection, message, request_data,
                                                                 header->request_size );
            break;
        case REQ_create_mapping:
            status = horizon_server_handle_create_mapping( connection, message, request_data,
                                                           header->request_size );
            break;
        case REQ_open_mapping:
            status = horizon_server_handle_open_mapping( connection, message, request_data,
                                                         header->request_size );
            break;
        case REQ_get_mapping_info:
            status = horizon_server_handle_get_mapping_info( connection, message );
            break;
        case REQ_get_image_map_address:
            status = horizon_server_handle_get_image_map_address( connection, message );
            break;
        case REQ_map_view:
            status = horizon_server_handle_map_view( connection, message );
            break;
        case REQ_map_image_view:
            status = horizon_server_handle_map_image_view( connection, message );
            break;
        case REQ_unmap_view:
            status = horizon_server_handle_unmap_view( connection, message );
            break;
        case REQ_get_mapping_committed_range:
            status = horizon_server_handle_get_mapping_committed_range( connection, message );
            break;
        case REQ_add_mapping_committed_range:
            status = horizon_server_handle_add_mapping_committed_range( connection, message );
            break;
        case REQ_is_same_mapping:
            status = horizon_server_handle_is_same_mapping( connection, message );
            break;
#if defined(__SWITCH2__) && !defined(HORIZON_STANDALONE_SYNTAX)
        case REQ_get_mapping_filename:
            status = horizon_server_handle_get_mapping_filename( connection, message );
            break;
#endif
        case REQ_create_timer:
            status = horizon_server_handle_create_timer( connection, message, request_data, header->request_size );
            break;
        case REQ_open_timer:
            status = horizon_server_handle_open_named_object( connection, message, request_data,
                                                              header->request_size, HORIZON_SERVER_OBJECT_TIMER );
            break;
        case REQ_set_timer:
            status = horizon_server_handle_set_timer( connection, message );
            break;
        case REQ_cancel_timer:
            status = horizon_server_handle_cancel_timer( connection, message );
            break;
        case REQ_get_timer_info:
            status = horizon_server_handle_get_timer_info( connection, message );
            break;
        case REQ_create_window:
            status = horizon_server_handle_create_window( connection, message, request_data,
                                                          header->request_size );
            break;
        case REQ_destroy_window:
            status = horizon_server_handle_destroy_window( connection, message );
            break;
        case REQ_get_desktop_window:
            status = horizon_server_handle_get_desktop_window( connection, message );
            break;
        case REQ_set_window_owner:
            status = horizon_server_handle_set_window_owner( connection, message );
            break;
        case REQ_set_parent:
            status = horizon_server_handle_set_parent( connection, message );
            break;
        case REQ_get_window_parents:
            status = horizon_server_handle_get_window_parents( connection, message );
            break;
        case REQ_get_window_info:
            status = horizon_server_handle_get_window_info( connection, message );
            break;
        case REQ_init_window_info:
            status = horizon_server_handle_init_window_info( connection, message );
            break;
        case REQ_set_window_info:
            status = horizon_server_handle_set_window_info( connection, message );
            break;
        case REQ_get_window_children_from_point:
            status = horizon_server_handle_get_window_children_from_point( connection, message );
            break;
        case REQ_get_window_list:
            status = horizon_server_handle_get_window_list( connection, message );
            break;
        case REQ_get_window_tree:
            status = horizon_server_handle_get_window_tree( connection, message );
            break;
        case REQ_set_window_pos:
            status = horizon_server_handle_set_window_pos( connection, message, request_data,
                                                           header->request_size );
            break;
        case REQ_get_window_rectangles:
            status = horizon_server_handle_get_window_rectangles( connection, message );
            break;
        case REQ_get_window_text:
            status = horizon_server_handle_get_window_text( connection, message );
            break;
        case REQ_set_window_text:
            status = horizon_server_handle_set_window_text( connection, message, request_data,
                                                            header->request_size );
            break;
        case REQ_get_windows_offset:
            status = horizon_server_handle_get_windows_offset( connection, message );
            break;
        case REQ_get_visible_region:
            status = horizon_server_handle_get_visible_region( connection, message );
            break;
        case REQ_get_window_region:
            status = horizon_server_handle_get_window_region( connection, message );
            break;
        case REQ_set_window_region:
            status = horizon_server_handle_set_window_region( connection, message, request_data,
                                                              header->request_size );
            break;
        case REQ_get_update_region:
            status = horizon_server_handle_get_update_region( connection, message );
            break;
        case REQ_update_window_zorder:
            status = horizon_server_handle_update_window_zorder( connection, message );
            break;
        case REQ_redraw_window:
            status = horizon_server_handle_redraw_window( connection, message, request_data,
                                                          header->request_size );
            break;
        case REQ_set_window_property:
            status = horizon_server_handle_set_window_property( connection, message, request_data,
                                                                header->request_size );
            break;
        case REQ_remove_window_property:
            status = horizon_server_handle_get_window_property( connection, message, request_data,
                                                                header->request_size, 1 );
            break;
        case REQ_get_window_property:
            status = horizon_server_handle_get_window_property( connection, message, request_data,
                                                                header->request_size, 0 );
            break;
        case REQ_get_window_properties:
            status = horizon_server_handle_get_window_properties( connection, message );
            break;
        case REQ_create_winstation:
            status = horizon_server_handle_create_winstation( connection, message, request_data,
                                                              header->request_size );
            break;
        case REQ_open_winstation:
            status = horizon_server_handle_open_winstation( connection, message, request_data,
                                                            header->request_size );
            break;
        case REQ_close_winstation:
            status = horizon_server_write_status( connection->reply_fd, horizon_close_user_handle(
                ((const struct close_winstation_request *)message)->handle, HORIZON_SERVER_OBJECT_WINSTATION ) );
            break;
        case REQ_set_winstation_monitors:
            status = horizon_server_handle_set_winstation_monitors( connection, message );
            break;
        case REQ_get_process_winstation:
            status = horizon_server_handle_get_process_winstation( connection );
            break;
        case REQ_set_process_winstation:
            status = horizon_server_handle_set_process_winstation( connection, message );
            break;
        case REQ_enum_winstation:
            status = horizon_server_handle_enum_winstation( connection );
            break;
        case REQ_create_desktop:
            status = horizon_server_handle_create_desktop( connection, message, request_data,
                                                           header->request_size );
            break;
        case REQ_open_desktop:
            status = horizon_server_handle_open_desktop( connection, message, request_data,
                                                         header->request_size );
            break;
        case REQ_open_input_desktop:
            status = horizon_server_handle_open_input_desktop( connection );
            break;
        case REQ_set_input_desktop:
            status = horizon_server_handle_set_input_desktop( connection, message );
            break;
        case REQ_close_desktop:
            status = horizon_server_write_status( connection->reply_fd, horizon_close_user_handle(
                ((const struct close_desktop_request *)message)->handle, HORIZON_SERVER_OBJECT_DESKTOP ) );
            break;
        case REQ_get_thread_desktop:
            status = horizon_server_handle_get_thread_desktop( connection, message );
            break;
        case REQ_set_thread_desktop:
            status = horizon_server_handle_set_thread_desktop( connection, message );
            break;
        case REQ_set_user_object_info:
            status = horizon_server_handle_set_user_object_info( connection, message );
            break;
        case REQ_get_thread_input:
            status = horizon_server_handle_get_thread_input( connection, message );
            break;
        case REQ_set_foreground_window:
            status = horizon_server_handle_set_foreground_window( connection, message );
            break;
        case REQ_set_focus_window:
        case REQ_set_active_window:
            status = horizon_server_handle_set_input_window( connection, message, header->req );
            break;
        case REQ_set_capture_window:
            status = horizon_server_handle_set_capture_window( connection, message );
            break;
        case REQ_set_caret_window:
            status = horizon_server_handle_set_caret_window( connection, message );
            break;
        case REQ_set_caret_info:
            status = horizon_server_handle_set_caret_info( connection, message );
            break;
        case REQ_set_class_info:
            status = horizon_server_handle_set_class_info( connection, message );
            break;
        case REQ_set_window_fnid:
            status = horizon_server_handle_set_window_fnid( connection, message );
            break;
        case REQ_create_class:
            status = horizon_server_handle_create_class( connection, message, request_data,
                                                         header->request_size );
            break;
        case REQ_destroy_class:
            status = horizon_server_handle_destroy_class( connection, message, request_data,
                                                          header->request_size );
            break;
        case REQ_set_cursor:
            status = horizon_server_handle_set_cursor( connection, message );
            break;
        case REQ_get_window_layered_info:
            status = horizon_server_handle_get_window_layered_info( connection, message );
            break;
        case REQ_set_window_layered_info:
            status = horizon_server_handle_set_window_layered_info( connection, message );
            break;
        case REQ_get_key_state:
            status = horizon_server_handle_get_key_state( connection, message );
            break;
        default:
        {
            WARN( "unimplemented Horizon server request %d size %u reply_size %u.\n",
                  header->req, header->request_size, header->reply_size );
            if (connection->reply_fd != -1)
                status = horizon_server_write_status( connection->reply_fd, HORIZON_STATUS_NOT_IMPLEMENTED );
            break;
        }
        }

        if (wine_nx_request_end) wine_nx_request_end(trace_token);
        free( request_data );
        if (status) goto done;
    }

done:
    horizon_finish_connection( connection );
leaving:
    horizon_server_current = NULL;
    horizon_zombie_reap( &horizon_server_zombies );
    if ((zombie = malloc( sizeof(*zombie) )))
        horizon_zombie_push( &horizon_server_zombies, zombie, pthread_self() );
    else
    {
        pthread_mutex_lock( &horizon_server_zombies.lock );
        horizon_server_zombies.join_error = ENOMEM;
        pthread_mutex_unlock( &horizon_server_zombies.lock );
    }
    /* Publish the join target before the shutdown barrier sees us leave. */
    if (wine_nx_thread_unregister) wine_nx_thread_unregister();
    return NULL;
}

unsigned int horizon_server_protocol_version(void)
{
    return SERVER_PROTOCOL_VERSION;
}

int horizon_server_connect(void)
{
    int control_pipe[2] = {-1, -1};
    int request_pipe[2] = {-1, -1};
    struct horizon_server_connection *connection = NULL;
    pthread_t thread;

    if (horizon_pipe( control_pipe ) == -1 || horizon_pipe( request_pipe ) == -1)
    {
        int err = errno;

        if (control_pipe[0] != -1) close( control_pipe[0] );
        if (control_pipe[1] != -1) close( control_pipe[1] );
        if (request_pipe[0] != -1) close( request_pipe[0] );
        if (request_pipe[1] != -1) close( request_pipe[1] );

        errno = err;
        fprintf( stderr, "wine: failed to create Horizon server bootstrap pipes: %s\n", strerror(err) );
        exit(1);
    }

    if (!(connection = calloc( 1, sizeof(*connection) )))
    {
        close( control_pipe[0] );
        close( control_pipe[1] );
        close( request_pipe[0] );
        close( request_pipe[1] );
        errno = ENOMEM;
        fprintf( stderr, "wine: failed to allocate Horizon server connection.\n" );
        exit(1);
    }

    connection->request_fd = request_pipe[0];
    connection->reply_fd = -1;
    connection->wait_fd = -1;

    if ((errno = pthread_create( &thread, NULL, horizon_server_thread, connection )))
    {
        int err = errno;

        close( control_pipe[0] );
        close( control_pipe[1] );
        close( request_pipe[0] );
        close( request_pipe[1] );
        free( connection );
        errno = err;
        fprintf( stderr, "wine: failed to start Horizon server thread: %s\n", strerror(err) );
        exit(1);
    }
    /* Like other server workers, the bootstrap worker queues itself for join. */
    close( control_pipe[1] );

    TRACE( "Horizon server bootstrap control fd %d request read fd %d write fd %d version %u.\n",
           control_pipe[0], request_pipe[0], request_pipe[1], horizon_server_protocol_version() );
    horizon_server_queue_fd( request_pipe[1], horizon_server_protocol_version() );
    close( request_pipe[1] );

    return control_pipe[0];
}

void horizon_server_send_fd( int fd )
{
    horizon_fd_queue_push_dup( &horizon_client_to_server_fds, fd, 0,
                               horizon_pipe_from_fd( get_thread_data()->request_fd ) );
}

int horizon_server_receive_fd( unsigned int *handle )
{
    return horizon_fd_queue_pop( &horizon_server_to_client_fds, handle, NULL );
}

#ifndef HORIZON_NO_LIBNX_EXCEPTION_HANDLER
/* Weak fallback definitions so smoke binaries (which don't link runtime.c
 * or virtual.c) still resolve.  The runtime/full builds provide strong
 * definitions that override these. */
__attribute__((weak)) void wine_nx_runtime_trace( const char *msg )
{
    (void)msg;
}

__attribute__((weak)) NTSTATUS virtual_handle_fault( struct thread_data *data, EXCEPTION_RECORD *rec, void *stack )
{
    (void)rec;
    (void)stack;
    return STATUS_ACCESS_VIOLATION;
}

/* Optional interpreter boundary, present only in Box64-enabled runtime builds.
 * libnx invokes this handler after svcReturnFromException, on its exception
 * stack, so unwinding to an active user-mode setjmp does not strand a kernel
 * exception. Native Wine faults retain the existing handling path. */
extern BOOL wine_nx_box64_handle_fault( ULONG_PTR address, ULONG access,
                                        const ARM64_NT_CONTEXT *context ) __attribute__((weak));
/* Dynarec builds: the x86 instruction and registers behind a pc in translated code. */
extern int wine_nx_box64_describe_native_pc( ULONG_PTR pc, const unsigned long long *x,
                                             char *buf, size_t size ) __attribute__((weak));
extern int wine_nx_box64_callret_trap( ULONG_PTR *pc ) __attribute__((weak));
static BOOL
horizon_commit_lazy_fault( unsigned long long address, unsigned int esr );

#if defined(__aarch64__)
/* KUSER_SHARED_DATA is not always at 0x7ffe0000 on Horizon (virtual_alloc_first_teb).
 * Wine reads it through user_shared_data, but a program can read the Windows
 * address directly: serve the read from the real page and carry on. Windows maps
 * the page read-only, so a write stays an access violation. Each read costs an
 * exception, so the log shows how often it happens. */
static BOOL horizon_redirect_user_shared_data( ThreadExceptionDump *ctx )
{
    static const ULONG_PTR address = 0x7ffe0000;
    static unsigned int count;
    const unsigned char *page = (const unsigned char *)user_shared_data;
    unsigned int exception_class = ctx->esr >> 26, i;
    struct horizon_read_regs regs;
    char buf[160];

    if (!page || (ULONG_PTR)page == address) return FALSE;
    /* data aborts with a valid FAR (FnV clear) reading the page (WnR clear) */
    if ((exception_class != 0x24 && exception_class != 0x25) || (ctx->esr & ((1u << 10) | 0x40)) ||
        ctx->far.x - address >= 0x1000)
        return FALSE;
    for (i = 0; i < 29; i++) regs.x[i] = ctx->cpu_gprs[i].x;
    regs.x[29] = ctx->fp.x;
    regs.x[30] = ctx->lr.x;
    regs.sp = ctx->sp.x;
    regs.pc = ctx->pc.x;
    for (i = 0; i < 32; i++) regs.v[i] = ctx->fpu_gprs[i].v;
    if (!horizon_redirect_read( &regs, *(const u32 *)(ULONG_PTR)ctx->pc.x, address, page, 0x1000 ))
        return FALSE;
    count++;
    if (!(count & (count - 1)))
    {
        snprintf( buf, sizeof(buf), "[USD] %u reads of 0x7ffe0000 served from %p; last 0x%llx at pc=0x%llx",
                  count, page, (unsigned long long)ctx->far.x, (unsigned long long)ctx->pc.x );
        wine_nx_runtime_trace( buf );
    }
    for (i = 0; i < 29; i++) ctx->cpu_gprs[i].x = regs.x[i];
    ctx->fp.x = regs.x[29];
    ctx->lr.x = regs.x[30];
    ctx->sp.x = regs.sp;
    ctx->pc.x = regs.pc;
    for (i = 0; i < 32; i++) ctx->fpu_gprs[i].v = regs.v[i];
    return TRUE;
}

/*
 * Horizon takes user access away from whole pages while it is using them.
 *
 * KPageTableBase::SetupForIpcClient reprotects the pages a read-write IPC
 * buffer fully covers to KernelReadWrite|NotMapped for the length of the call,
 * and svcSetMemoryAttribute -- which libnx uses for every non-cacheable GPU
 * buffer, in nvMapCreate and nvMapClose -- goes through ChangePermissions with
 * a refresh, which first applies an unmapped template, in Mesosphere's words
 * "to cause all entries to page fault if accessed", forces a reschedule, then
 * maps the pages back. A thread that touches such a page in that window takes
 * a translation fault although the memory is ordinary heap, and by the time a
 * handler asks, svcQueryMemory says it is plain accessible heap again.
 *
 * Resume the instruction once the kernel agrees the page is back. An address
 * that keeps faulting is not a window closing, and still parks the thread.
 */
static BOOL horizon_transient_page_fault( ThreadExceptionDump *ctx )
{
    static u64 last_address;
    static unsigned int repeats;
    unsigned int exception_class = ctx->esr >> 26, fault_status = ctx->esr & 0x3f, i;
    u32 needed = (ctx->esr & 0x40) ? (Perm_R | Perm_W) : Perm_R;
    MemoryInfo info;
    u32 page_info;

    if (exception_class != 0x24 && exception_class != 0x25) return FALSE;
    if ((fault_status & ~3u) != 0x04) return FALSE;  /* translation fault, any level */
    if (ctx->esr & (1u << 10)) return FALSE;         /* FnV: FAR means nothing */

    if (__atomic_exchange_n( &last_address, ctx->far.x, __ATOMIC_RELAXED ) == ctx->far.x)
    {
        if (__atomic_add_fetch( &repeats, 1, __ATOMIC_RELAXED ) > 256) return FALSE;
    }
    else __atomic_store_n( &repeats, 0, __ATOMIC_RELAXED );

    for (i = 0; i < 16; i++)
    {
        if (R_FAILED( svcQueryMemory( &info, &page_info, ctx->far.x ) )) return FALSE;
        /* Only the heap: guest memory faults are Wine's to handle. */
        if (info.type != MemType_Heap) return FALSE;
        if ((info.perm & needed) == needed &&
            !(info.attr & (MemAttr_IsIpcMapped | MemAttr_IsDeviceMapped)))
            return TRUE;
        svcSleepThread( 100000ULL );  /* 0.1 ms; the calls that do this are short */
    }
    return FALSE;
}
#endif

__thread int horizon_suspend_pending;

#if defined(__aarch64__)
#endif

#ifdef WINE_NX_SWAP_POC
extern int wine_nx_swap_fault( uint64_t address, uint32_t esr ) __attribute__((weak));
static BOOL horizon_swap_fault( unsigned long long address, unsigned int esr );
#endif

#ifdef __SWITCH2__
unsigned int wine_nx_fault_count, wine_nx_fault_esr;
unsigned long long wine_nx_fault_pc;
#endif
void __libnx_exception_handler( ThreadExceptionDump *ctx )
{
    EXCEPTION_RECORD rec = { 0 };
    DWORD64 esr = ctx->esr;
    NTSTATUS status;
    char buf[512];

#ifdef __SWITCH2__
    /* Publish the raw register dump before touching Wine or the normal logger. */
    extern void nx_native_fault( const void * ) __attribute__((weak));
    if (nx_native_fault) nx_native_fault( ctx );
    __atomic_store_n( &wine_nx_fault_pc, ctx->pc.x, __ATOMIC_RELAXED );
    __atomic_store_n( &wine_nx_fault_esr, ctx->esr, __ATOMIC_RELAXED );
    __atomic_add_fetch( &wine_nx_fault_count, 1, __ATOMIC_RELEASE );
    extern void nx_crash_exception( uint64_t, uint64_t, uint64_t, uint64_t, uint64_t, unsigned int ) __attribute__((weak));
    if (nx_crash_exception) nx_crash_exception( ctx->pc.x, ctx->lr.x, ctx->fp.x, ctx->sp.x, ctx->far.x, ctx->esr );
#endif
#if defined(__aarch64__)
#ifdef WINE_NX_SWAP_POC
    if (((const unsigned int *)ctx)[3] == 0xfec0 && horizon_swap_fault( ctx->far.x, ctx->esr ))
        horizon_resume_exception( ctx );
    if (wine_nx_swap_fault && wine_nx_fex_continue_context && wine_nx_swap_fault( ctx->far.x, ctx->esr ))
    {
        CONTEXT context;
        horizon_exception_context( ctx, &context );
        wine_nx_fex_continue_context( &context );
    }
#endif
    if (horizon_redirect_user_shared_data( ctx )) horizon_resume_exception( ctx );
    /* A translated RET returned natively into a block Box64 marked as possibly
     * changed, onto an undefined instruction: resume after the mark or at the
     * dynarec's epilog. Both through x9, as x17 holds the guest's EDI there.
     * The trap checks the pc is such a mark, whatever the exception class. */
    if (wine_nx_box64_callret_trap)
    {
        ULONG_PTR pc = ctx->pc.x;

        if (wine_nx_box64_callret_trap( &pc ))
        {
            ctx->pc.x = pc;
            horizon_restore_exception_context_x9( ctx );
        }
    }
    if (horizon_commit_lazy_fault( ctx->far.x, ctx->esr )) horizon_resume_exception( ctx );
    if (horizon_transient_page_fault( ctx ))
    {
        static unsigned int resumed;
        unsigned int count = __atomic_add_fetch( &resumed, 1, __ATOMIC_RELAXED );

        /* Sampled: a busy IPC or GPU path can open the window often. */
        if (count <= 8 || !(count & (count - 1)))
        {
            snprintf( buf, sizeof(buf),
                      "[EXC] transient fault at 0x%llx pc=0x%llx kind=%s; the page is back, resumed (%u)",
                      (unsigned long long)ctx->far.x, (unsigned long long)ctx->pc.x,
                      (ctx->esr & 0x40) ? "write" : "read", count );
            wine_nx_runtime_trace( buf );
        }
        horizon_resume_exception( ctx );
    }
#endif

    rec.ExceptionCode = STATUS_ACCESS_VIOLATION;
    rec.ExceptionAddress = (void *)ctx->pc.x;
    rec.NumberParameters = 2;
    if ((esr & 0xf0000000) == 0x80000000) rec.ExceptionInformation[0] = EXCEPTION_EXECUTE_FAULT;
    else if (esr & 0x40) rec.ExceptionInformation[0] = EXCEPTION_WRITE_FAULT;
    else rec.ExceptionInformation[0] = EXCEPTION_READ_FAULT;
    rec.ExceptionInformation[1] = (ULONG_PTR)ctx->far.x;

#if defined(__aarch64__)
    struct thread_data *data = get_thread_data();

    /* Native workers also use these exception stacks, but have no Wine TEB. */
    if (horizon_fex_exception( ctx ) && data && data->teb)
    {
        CONTEXT context;
        unsigned int exception_class = esr >> 26;

        switch (exception_class)
        {
#ifdef __SWITCH2__
        case 0: /* FEX uses UDF for cooperative suspension on kaiHEN. */
        {
            MemoryInfo info;
            u32 page;
            rec.ExceptionCode = STATUS_ILLEGAL_INSTRUCTION;
            if (is_arm64ec() && !(ctx->pc.x & 3) &&
                R_SUCCEEDED( svcQueryMemory( &info, &page, ctx->pc.x ) ) &&
                (info.perm & (Perm_R | Perm_X)) == (Perm_R | Perm_X) &&
                *(const volatile uint32_t *)(uintptr_t)ctx->pc.x == 0xcafe)
                horizon_suspend_pending = 1;
            break;
        }
#endif
        case 0x24:
        case 0x25:
            if ((esr & 0x3f) == 0x21) rec.ExceptionCode = STATUS_DATATYPE_MISALIGNMENT;
            break;
        case 0x20:
        case 0x21:
            break;
        case 0x22:
        case 0x26:
            rec.ExceptionCode = STATUS_DATATYPE_MISALIGNMENT;
            break;
        case 0x3c:
            rec.ExceptionCode = (esr & 0xffff) == 0xcafe ? STATUS_ILLEGAL_INSTRUCTION : STATUS_BREAKPOINT;
            if ((esr & 0xffff) == 0xcafe && is_arm64ec()) horizon_suspend_pending = 1;
            break;
        default:
            rec.ExceptionCode = STATUS_ILLEGAL_INSTRUCTION;
            break;
        }
        if (rec.ExceptionCode != STATUS_ACCESS_VIOLATION) rec.NumberParameters = 0;
        status = rec.ExceptionCode == STATUS_ACCESS_VIOLATION ?
                 virtual_handle_fault( data, &rec, (void *)ctx->sp.x ) : rec.ExceptionCode;
        if (!status) horizon_resume_exception( ctx );
        if (data->jmp_buf &&
            !(rec.NumberParameters == 3 && rec.ExceptionInformation[2] == STATUS_EXECUTABLE_MEMORY_WRITE))
        {
            ctx->cpu_gprs[0].x = (ULONG_PTR)data->jmp_buf;
            ctx->cpu_gprs[1].x = 1;
            ctx->pc.x = (ULONG_PTR)longjmp;
            data->jmp_buf = NULL;
            horizon_resume_exception( ctx );
        }
        rec.ExceptionCode = status;
        horizon_exception_context( ctx, &context );
        status = call_user_exception_dispatcher( data, &rec, &context );
        snprintf( buf, sizeof(buf),
                  "[EXC] FEX delivery failed status=0x%08x code=0x%08x pc=0x%llx far=0x%llx sp=0x%llx",
                  (unsigned)status, (unsigned)rec.ExceptionCode, (unsigned long long)ctx->pc.x,
                  (unsigned long long)ctx->far.x, (unsigned long long)ctx->sp.x );
        wine_nx_runtime_trace( buf );
        goto unhandled_exception;
    }
#endif

    snprintf( buf, sizeof(buf),
              "[EXC] desc=0x%08x esr=0x%08x pc=0x%llx far=0x%llx sp=0x%llx lr=0x%llx kind=%s",
              ctx->error_desc, ctx->esr,
              (unsigned long long)ctx->pc.x, (unsigned long long)ctx->far.x,
              (unsigned long long)ctx->sp.x, (unsigned long long)ctx->lr.x,
              rec.ExceptionInformation[0] == EXCEPTION_EXECUTE_FAULT ? "exec" :
              rec.ExceptionInformation[0] == EXCEPTION_WRITE_FAULT   ? "write" : "read" );
    /* The fault status tells an unmapped page (translation, 0b0001xx) from one
     * the process may not touch that way (permission, 0b0011xx). */
    {
        size_t len = strlen( buf );
        snprintf( buf + len, sizeof(buf) - len, " dfsc=%#x", (unsigned)(esr & 0x3f) );
    }
    /* Put the kernel state in the first fault line: a second allocation or
     * logging operation can itself fault when native heap pages are locked. */
    {
        MemoryInfo info;
        u32 page_info;
        if (R_SUCCEEDED( svcQueryMemory( &info, &page_info, ctx->far.x ) ))
        {
            size_t len = strlen( buf );
            snprintf( buf + len, sizeof(buf) - len,
                      " region=%#llx/%#llx type=%#x attr=%#x perm=%#x ipc=%u device=%u",
                      (unsigned long long)info.addr, (unsigned long long)info.size,
                      info.type, info.attr, info.perm, info.ipc_refcount, info.device_refcount );
        }
    }
    /* Ordinary heap in that report means little on its own: the kernel unmaps
     * the source of an alias without recording anything a later query shows. */
    alias_source_report( (const void *)(ULONG_PTR)ctx->far.x, buf, sizeof(buf) );
    wine_nx_runtime_trace( buf );
    snprintf( buf, sizeof(buf),
              "[EXC] x0=0x%llx x1=0x%llx x2=0x%llx x3=0x%llx x18=0x%llx",
              (unsigned long long)ctx->cpu_gprs[0].x, (unsigned long long)ctx->cpu_gprs[1].x,
              (unsigned long long)ctx->cpu_gprs[2].x, (unsigned long long)ctx->cpu_gprs[3].x,
              (unsigned long long)ctx->cpu_gprs[18].x );
    wine_nx_runtime_trace( buf );

    status = virtual_handle_fault( get_thread_data(), &rec, (void *)ctx->sp.x );
#if defined(__aarch64__)
    /* A fault inside a Wine __TRY block returns to its handler, as
     * handle_syscall_fault does on Unix. virtual_check_buffer_for_write and
     * its kind probe memory on purpose and must get FALSE, not a dead thread.
     * Early init and the runtime's own threads have no TEB to ask. */
    {
        /* The program is being taken apart: memory a thread still reads is on
         * its way out. Whatever faults now is a thread that should have stopped;
         * it says so once and stops, instead of faulting here for ever. */
        extern volatile int wine_nx_quit_requested __attribute__((weak));
        static int reported;

        if (&wine_nx_quit_requested && wine_nx_quit_requested)
        {
            if (!reported++)
                wine_nx_runtime_trace( "[EXC] a thread faulted while the program was closing; stopping it" );
            svcExitThread();
        }
    }
    if (status && get_thread_data() && get_thread_data()->jmp_buf)
    {
        ctx->cpu_gprs[0].x = (ULONG_PTR)get_thread_data()->jmp_buf;
        ctx->cpu_gprs[1].x = 1;
        ctx->pc.x = (ULONG_PTR)longjmp;
        get_thread_data()->jmp_buf = NULL;
        wine_nx_runtime_trace( "[EXC] returning to the __TRY handler that probed it" );
        horizon_resume_exception( ctx );
    }
#endif
unhandled_exception:
    if (status)
    {
        unsigned int exception_class = esr >> 26;
        unsigned long long x[31];
        unsigned int i, j;

        /* The fault is fatal from here: log every register, and the x86 side of translated code. */
        for (i = 0; i < 29; i++) x[i] = ctx->cpu_gprs[i].x;
        x[29] = ctx->fp.x;
        x[30] = ctx->lr.x;
        for (i = 4; i <= 30; i += 9)
        {
            int len = snprintf( buf, sizeof(buf), "[EXC]" );

            for (j = i; j < i + 9 && j <= 30; j++)
                len += snprintf( buf + len, sizeof(buf) - len, " x%u=0x%llx", j, x[j] );
            wine_nx_runtime_trace( buf );
        }
        if (wine_nx_box64_describe_native_pc &&
            wine_nx_box64_describe_native_pc( ctx->pc.x, x, buf, sizeof(buf) ))
            wine_nx_runtime_trace( buf );
        /* ESR.FnV invalidates FAR. Only data aborts enter the guest fault boundary. */
        if ((exception_class == 0x24 || exception_class == 0x25) && !(esr & (1u << 10)) &&
            wine_nx_box64_handle_fault)
        {
            ARM64_NT_CONTEXT context;

            horizon_exception_context( ctx, &context );
            wine_nx_box64_handle_fault( (ULONG_PTR)ctx->far.x, (esr >> 6) & 1, &context );
        }
        snprintf( buf, sizeof(buf), "[EXC] unhandled status=0x%08x; parking thread", (unsigned)status );
        wine_nx_runtime_trace( buf );
        /* Park rather than returning: libnx's exception_returnentry would
         * svcBreak and kill the process before stdio buffers flush. */
        for (;;) svcSleepThread( 1000ULL * 1000ULL * 1000ULL );
    }

#if defined(__aarch64__)
    horizon_resume_exception( ctx );
#else
    wine_nx_runtime_trace( "[EXC] handled fault but cannot restore non-AArch64 context" );
    for (;;) svcSleepThread( 1000ULL * 1000ULL * 1000ULL );
#endif
}
#endif

static size_t page_align_size( size_t size )
{
    return (size + 0xfff) & ~(size_t)0xfff;
}

static u32 get_horizon_perm( int prot )
{
    if (!(prot & (PROT_READ | PROT_WRITE | PROT_EXEC))) return Perm_None;
    if (prot & PROT_EXEC) return Perm_Rx;
    if (prot & PROT_WRITE) return Perm_Rw;
    return Perm_R;
}

static int get_effective_horizon_prot( int prot )
{
    if ((prot & PROT_EXEC) && (prot & PROT_WRITE)) prot &= ~PROT_EXEC;
    return prot;
}

static void list_add_mapping( struct horizon_mapping *mapping )
{
    rb_put( &mappings, mapping->addr, &mapping->entry );
}

static void list_remove_mapping( struct horizon_mapping *mapping )
{
    rb_remove( &mappings, &mapping->entry );
}

/* The kernel's heap and alias regions. MapProcessCodeMemory refuses them, but
 * virtmemAddReservation records a reservation over them without asking, so a
 * reservation there is bookkeeping over pages that belong to someone else - in
 * the heap, libnx's malloc arena. Launched with a 32-bit address space they sit
 * below 4 GiB, among Wine's own allocations. */
struct horizon_kernel_region
{
    u64 addr;
    u64 size;
};

static struct horizon_kernel_region horizon_kernel_regions[2];
static int horizon_kernel_region_count = -1;

/* No locks and no tracing: this can run under virtmemLock. */
static void horizon_load_kernel_regions(void)
{
    static const u32 info[][2] =
    {
        { InfoType_HeapRegionAddress,  InfoType_HeapRegionSize },
        { InfoType_AliasRegionAddress, InfoType_AliasRegionSize },
    };
    int i, count = 0;

    if (horizon_kernel_region_count >= 0) return;
    for (i = 0; i < 2; i++)
    {
        u64 addr, size;

        if (R_FAILED( svcGetInfo( &addr, info[i][0], CUR_PROCESS_HANDLE, 0 ) ) ||
            R_FAILED( svcGetInfo( &size, info[i][1], CUR_PROCESS_HANDLE, 0 ) ) || !size)
            continue;
        horizon_kernel_regions[count].addr = addr;
        horizon_kernel_regions[count].size = size;
        count++;
    }
    horizon_kernel_region_count = count;
}

static BOOL horizon_overlaps_kernel_region( void *addr, size_t size )
{
    u64 start = (u64)(uintptr_t)addr, end = start + size;
    int i;

    horizon_load_kernel_regions();
    for (i = 0; i < horizon_kernel_region_count; i++)
        if (start < horizon_kernel_regions[i].addr + horizon_kernel_regions[i].size &&
            horizon_kernel_regions[i].addr < end)
            return TRUE;
    return FALSE;
}

void horizon_log_low_address_space( void )
{
    unsigned long long type_mb[32] = {0}, gaps[6] = {0}, gap_addr[6] = {0}, addr = 0;
    char line[512];
    int len, i, j;

    while (addr < 0x100000000ull)
    {
        MemoryInfo info;
        u32 page_info;
        unsigned long long end;

        if (R_FAILED( svcQueryMemory( &info, &page_info, addr ) ) || !info.size) break;
        end = info.addr + info.size;
        if (end > 0x100000000ull) end = 0x100000000ull;
        if (end <= addr) break;
        type_mb[(info.type & 0xff) < 32 ? (info.type & 0xff) : 31] += end - addr;
        if ((info.type & 0xff) == MemType_Unmapped)
        {
            for (i = 0; i < 6 && gaps[i] >= end - addr; i++) ;
            for (j = 5; j > i; j--) { gaps[j] = gaps[j - 1]; gap_addr[j] = gap_addr[j - 1]; }
            if (i < 6) { gaps[i] = end - addr; gap_addr[i] = addr; }
        }
        addr = end;
    }
    len = snprintf( line, sizeof(line), "[VA] kernel map of the low 4 GB (MB by memory type):" );
    for (i = 0; i < 32; i++)
        if (type_mb[i] >> 20)
            len += snprintf( line + len, sizeof(line) - len, " %#x:%llu", i, type_mb[i] >> 20 );
    wine_nx_runtime_trace( line );
    len = snprintf( line, sizeof(line), "[VA] largest free ranges:" );
    for (i = 0; i < 6 && gaps[i]; i++)
        len += snprintf( line + len, sizeof(line) - len, " %llu MB at 0x%llx", gaps[i] >> 20, gap_addr[i] );
    wine_nx_runtime_trace( line );
}

/* The regions for virtual_init to keep Wine's free-area search out of. */
int horizon_get_kernel_regions( void **starts, size_t *sizes, int max )
{
    MemoryInfo meminfo;
    u32 page_info;
    u64 addr, size;
    int i;

    horizon_load_kernel_regions();
    for (i = 0; i < horizon_kernel_region_count && i < max; i++)
    {
        starts[i] = (void *)(uintptr_t)horizon_kernel_regions[i].addr;
        sizes[i] = horizon_kernel_regions[i].size;
        horizon_trace( "[VA] kernel region %d base=0x%llx size=0x%llx", i,
                       (unsigned long long)horizon_kernel_regions[i].addr,
                       (unsigned long long)horizon_kernel_regions[i].size );
    }
#if defined(WINE_NX_KAIHEN_VM) && !defined(HORIZON_STANDALONE_SYNTAX)
    /* The loader can put the runtime itself in the 32-bit guest range.
     * The text mapping gives its relocated base, __end__ includes BSS. */
    if (i < max && horizon_uses_kaihen_guest_vm() &&
        R_SUCCEEDED( svcQueryMemory( &meminfo, &page_info, (uintptr_t)&horizon_get_kernel_regions ) ))
    {
        extern char __end__[];
        uintptr_t end = (uintptr_t)__end__;
        if (meminfo.addr < end && meminfo.addr < 0x100000000ULL)
        {
            if (end > 0x100000000ULL) end = 0x100000000ULL;
            starts[i] = (void *)(uintptr_t)meminfo.addr;
            sizes[i++] = end - meminfo.addr;
            horizon_trace( "[VA] native runtime %p-%p", (void *)(uintptr_t)meminfo.addr, (void *)end );
        }
    }
#endif
    /* Not excluded: outside the 39-bit layout the stack region can span the
     * small map, where fixed low image bases have to go. Reported only. */
    if (R_SUCCEEDED( svcGetInfo( &addr, InfoType_StackRegionAddress, CUR_PROCESS_HANDLE, 0 ) ) &&
        R_SUCCEEDED( svcGetInfo( &size, InfoType_StackRegionSize, CUR_PROCESS_HANDLE, 0 ) ))
        horizon_trace( "[VA] kernel stack region base=0x%llx size=0x%llx",
                       (unsigned long long)addr, (unsigned long long)size );
    /* Where Wine's first TEB block has landed on the 32-bit layout: heap (type
     * 0x5) means those pages are libnx's malloc arena. */
    if (R_SUCCEEDED( svcQueryMemory( &meminfo, &page_info, 0x7ffe0000 ) ))
        horizon_trace( "[VA] query 0x7ffe0000 base=0x%llx size=0x%llx type=0x%x perm=0x%x",
                       (unsigned long long)meminfo.addr, (unsigned long long)meminfo.size,
                       meminfo.type, meminfo.perm );
    return i;
}

/* The lowest mapping overlapping [addr, addr + size). Unmapping and protecting
 * walk a range from its start, and Wine's free-area search probes addresses
 * through here: a list of every mapping made each of those a full scan. */
static struct horizon_mapping *find_overlap_mapping( void *addr, size_t size )
{
    struct rb_entry *ptr = mappings.root;
    struct horizon_mapping *found = NULL;
    char *start = addr;
    char *end = start + size;

    while (ptr)
    {
        struct horizon_mapping *mapping = RB_ENTRY_VALUE( ptr, struct horizon_mapping, entry );

        if ((char *)mapping->addr + mapping->size <= start) ptr = ptr->right;
        else
        {
            found = mapping;
            ptr = ptr->left;
        }
    }
    return found && (char *)found->addr < end ? found : NULL;
}

static int read_fd_at( int fd, void *buffer, size_t size, off_t offset )
{
    struct horizon_memfile *section = horizon_memfile_from_fd( fd );
    char *ptr = buffer;
    int work_fd;

    /* A section with no file: one copy under its lock, at the offset, leaving
     * the position that duplicated descriptors share alone. */
    if (section)
    {
        ssize_t ret = horizon_memfile_pread( section, buffer, size, offset );

        if (ret >= 0) return 0;
        errno = -ret;
        return -1;
    }
    if ((work_fd = dup( fd )) == -1) return -1;
    if (lseek( work_fd, offset, SEEK_SET ) == (off_t)-1)
    {
        int saved_errno = errno;

        close( work_fd );
        errno = saved_errno;
        return -1;
    }

    while (size)
    {
        ssize_t ret = read( work_fd, ptr, size );

        if (ret > 0)
        {
            ptr += ret;
            size -= ret;
            continue;
        }
        if (!ret)
        {
            close( work_fd );
            return 0;
        }
        if (errno == EINTR) continue;
        {
            int saved_errno = errno;

            close( work_fd );
            errno = saved_errno;
        }
        return -1;
    }

    close( work_fd );
    return 0;
}

static void write_fd_at( int fd, const void *buffer, size_t size, off_t offset )
{
    struct horizon_memfile *section = horizon_memfile_from_fd( fd );
    const char *ptr = buffer;
    int work_fd;

    if (section)
    {
        if (horizon_memfile_pwrite( section, buffer, size, offset ) < 0)
            WARN( "failed to write back a view of a section at offset %#lx.\n", (unsigned long)offset );
        return;
    }
    work_fd = dup( fd );
    if (work_fd == -1)
    {
        WARN( "failed to duplicate Horizon file mapping fd: %s.\n", strerror(errno) );
        return;
    }
    if (lseek( work_fd, offset, SEEK_SET ) == (off_t)-1)
    {
        WARN( "failed to seek Horizon file mapping to offset %#lx: %s.\n",
              (unsigned long)offset, strerror(errno) );
        close( work_fd );
        return;
    }

    while (size)
    {
        ssize_t ret = write( work_fd, ptr, size );

        if (ret > 0)
        {
            ptr += ret;
            size -= ret;
            continue;
        }
        if (ret < 0 && errno == EINTR) continue;
        WARN( "failed to write back Horizon file mapping at offset %#lx: %s.\n",
              (unsigned long)offset, strerror(errno) );
        close( work_fd );
        return;
    }

    close( work_fd );
}

static void remove_reservation( VirtmemReservation *reservation );

static void free_backing( struct horizon_backing *backing, BOOL write_back )
{
    BOOL aliased;

    if (!backing) return;

    /* Pages the kernel still holds as the source of an alias have no mapping
     * of their own: reading them back would fault, and handing them to another
     * allocation would leave that allocation faulting on a write until the
     * alias goes. Leak them instead; the trace says an unmap was missed. */
    aliased = backing->heap_addr && alias_source_range_live( backing->heap_addr, backing->size );
    if (aliased)
    {
        horizon_trace( "[HMAP] backing %p size=0x%lx freed while still an alias source",
                       backing->heap_addr, (unsigned long)backing->size );
        WARN( "freeing Horizon backing %p while the kernel still aliases it.\n", backing->heap_addr );
    }

    if (!aliased && write_back && backing->write_back && backing->fd != -1)
        write_fd_at( backing->fd, backing->heap_addr, backing->size, backing->file_offset );
    if (backing->code_reservation) remove_reservation( backing->code_reservation );
    if (backing->fd != -1) close( backing->fd );
#ifdef WINE_NX_SWAP_POC
    if (backing->swap.token)
    {
        swap_storage.discard( swap_storage.context, backing->swap.token, backing->size );
        __atomic_sub_fetch( &swap_stored_bytes, backing->size, __ATOMIC_RELAXED );
    }
#endif
    if (!aliased && !horizon_pages_free( &backing_pages, backing->heap_addr, backing->size ))
        free( backing->heap_addr );
    horizon_object_free( &backing_pool, backing );
}

static void release_backing( struct horizon_backing *backing )
{
    if (!backing) return;

    if (!backing->refs)
    {
        WARN( "releasing unreferenced Horizon backing %p.\n", backing );
        free_backing( backing, FALSE );
        return;
    }
    if (--backing->refs) return;
    free_backing( backing, TRUE );
}

static void destroy_backing( struct horizon_backing *backing )
{
    free_backing( backing, FALSE );
}

static struct horizon_mapping *alloc_mapping( void *addr, size_t size, struct horizon_backing *backing,
                                              size_t source_offset, VirtmemReservation *reservation,
                                              int prot )
{
    struct horizon_mapping *mapping = horizon_object_alloc( &mapping_pool );

    if (!mapping) return NULL;

    mapping->addr = addr;
    mapping->size = size;
    mapping->source_offset = source_offset;
    mapping->prot = get_effective_horizon_prot( prot );
    mapping->backing = backing;
    mapping->reservation = reservation;
#ifdef WINE_NX_SWAP_POC
    if (backing)
    {
        mapping->swap_managed = backing->swap_managed;
        mapping->swap_excluded = backing->swap_excluded;
    }
#endif
    if (backing) backing->refs++;
    return mapping;
}

static struct horizon_file_source *file_source_ref( struct horizon_file_source *source )
{
    if (source) source->refs++;
    return source;
}

static void file_source_release( struct horizon_file_source *source )
{
    if (!source || --source->refs) return;
    close( source->fd );
    free( source );
}

/* A piece of a view read on demand takes the file and its own offset in it. */
static void inherit_file_source( struct horizon_mapping *piece, const struct horizon_mapping *from )
{
    if (!piece || !from->file) return;
    piece->file = file_source_ref( from->file );
    piece->file_offset = from->file_offset + ((char *)piece->addr - (char *)from->addr);
}

static void free_mapping( struct horizon_mapping *mapping )
{
    if (!mapping) return;
    file_source_release( mapping->file );
    horizon_object_free( &mapping_pool, mapping );
}

static VirtmemReservation *reserve_fixed_range_locked( void *addr, size_t size )
{
    VirtmemReservation *reservation = virtmemAddReservation( addr, size );

    if (!reservation) errno = ENOMEM;
    return reservation;
}

static VirtmemReservation *reserve_fixed_range( void *addr, size_t size )
{
    VirtmemReservation *reservation;

    virtmemLock();
    reservation = reserve_fixed_range_locked( addr, size );
    virtmemUnlock();
    return reservation;
}

static void remove_reservation_locked( VirtmemReservation *reservation )
{
    virtmemRemoveReservation( reservation );
}

static void remove_reservation( VirtmemReservation *reservation )
{
    virtmemLock();
    remove_reservation_locked( reservation );
    virtmemUnlock();
}

/* Wine-visible memory uses AliasCode mappings so RW pages can later become RX. */
static BOOL direct_guest_mappings_available(void)
{
    return envIsSyscallHinted(0x73) && envIsSyscallHinted(0x77) && envIsSyscallHinted(0x78) &&
           envGetOwnProcessHandle() != INVALID_HANDLE;
}

#ifdef __SWITCH2__
unsigned int wine_nx_health_maps, wine_nx_health_unmaps;
unsigned int wine_nx_image_bins[5], wine_nx_image_refusals;
#ifdef WINE_NX_KAIHEN_VM
static void account_guest_image( size_t size, int change )
{
    unsigned bin = size < 0x10000 ? 0 : size == 0x10000 ? 1 :
                   size <= 0x40000 ? 2 : size <= 0x100000 ? 3 : 4;
    __atomic_add_fetch( &wine_nx_image_bins[bin], change, __ATOMIC_RELAXED );
}
#endif
unsigned long long wine_nx_guest_map_ns;
#endif
#ifdef WINE_NX_KAIHEN_VM
static BOOL kaihen_guest_vm;

static char guest_probe_error[256];
static BOOL guest_probe_cleanup_failed;

static BOOL guest_probe_failed( const char *stage, Result rc )
{
    snprintf( guest_probe_error, sizeof(guest_probe_error),
              "Windows memory check failed at %s (0x%x). Close the host software from HOME, then reopen HBMenu and CorkDeck.",
              stage, rc );
    return FALSE;
}

/* virtual_alloc_first_teb requires this exact page. An occupied destination
 * cannot be diagnosed by attempting a map at an unrelated free address. */
static BOOL probe_kaihen_guest_vm(void)
{
    void *addr = (void *)0x7ffe0000;
    const KaihenJitImageRange range = { 0, 0x1000, Perm_Rw, 0 };
    VirtmemReservation *reservation;
    Result rc, unmap_rc = 0;
    MemoryInfo info;
    u32 page;
    void *source;
    const char *stage = "mapping";

    if (guest_probe_cleanup_failed) return FALSE;
    guest_probe_error[0] = 0;
    rc = svcQueryMemory( &info, &page, (uintptr_t)addr );
    if (R_FAILED(rc)) return guest_probe_failed( "address query", rc );
    if ((info.type & 0xff) != MemType_Unmapped)
    {
        snprintf( guest_probe_error, sizeof(guest_probe_error),
                  "The %s occupies Windows address 0x7FFE0000. Close the host software from HOME with X, "
                  "then reopen HBMenu and CorkDeck for a new memory layout.",
                  (info.type & 0xff) == MemType_Heap ? "console heap" : "current memory layout" );
        return FALSE;
    }
    if (!envIsSyscallHinted(0x02))
    {
        strcpy( guest_probe_error, "This session cannot change memory permissions. Launch CorkDeck through kaiHEN HBMenu." );
        return FALSE;
    }
    if (!(source = memalign( 0x1000, 0x1000 )))
    {
        strcpy( guest_probe_error, "Not enough memory for the Windows startup check." );
        return FALSE;
    }
    if (!(reservation = reserve_fixed_range( addr, range.size )))
    {
        free( source );
        strcpy( guest_probe_error, "Could not reserve Windows address 0x7FFE0000. Close the host software from HOME and reopen HBMenu." );
        return FALSE;
    }
    memset( source, 0, range.size );
    armDCacheFlush( source, range.size );
    rc = kaihenMapJitImage( addr, source, range.size, &range, 1 );
    if (R_SUCCEEDED(rc))
    {
        stage = "permission change";
        rc = svcSetMemoryPermission( addr, range.size, Perm_None );
        unmap_rc = kaihenUnmapJitImage( addr, source, range.size );
    }
    if (R_FAILED(unmap_rc))
    {
        /* The image still owns its source and destination until exit. */
        guest_probe_cleanup_failed = TRUE;
        return guest_probe_failed( "unmapping", unmap_rc );
    }
    remove_reservation( reservation );
    free( source );
    if (R_FAILED(rc)) return guest_probe_failed( stage, rc );
    return TRUE;
}
#endif

const char *horizon_guest_mapping_error(void)
{
#ifdef WINE_NX_KAIHEN_VM
    if (guest_probe_error[0]) return guest_probe_error;
#endif
    return "This session lacks the memory mapping support Windows requires.";
}

BOOL horizon_guest_mappings_available(void)
{
    if (direct_guest_mappings_available()) return TRUE;
#ifdef WINE_NX_KAIHEN_VM
    kaihen_guest_vm = probe_kaihen_guest_vm();
    return kaihen_guest_vm;
#else
    return FALSE;
#endif
}

BOOL horizon_uses_kaihen_guest_vm(void)
{
#ifdef WINE_NX_KAIHEN_VM
    return kaihen_guest_vm;
#else
    return FALSE;
#endif
}

static int check_code_memory_syscalls(void)
{
    if (!direct_guest_mappings_available())
    {
        errno = ENOSYS;
        return -1;
    }

    return 0;
}

/* What the kernel has at an address, for a failure that needs explaining:
 * svcMapProcessCodeMemory wants a free destination and plain read-write heap
 * as the source, and svcSetProcessMemoryPermission wants code that was never
 * written to, so the state of both says which rule was broken. */
static void describe_memory( void *addr, char *buffer, size_t size )
{
    MemoryInfo info;
    u32 page_info;

    if (R_SUCCEEDED( svcQueryMemory( &info, &page_info, (u64)(ULONG_PTR)addr ) ))
        snprintf( buffer, size, "%#llx/%#llx type=%#x perm=%#x attr=%#x",
                  (unsigned long long)info.addr, (unsigned long long)info.size,
                  info.type, info.perm, info.attr );
    else
        snprintf( buffer, size, "unknown" );
}

static int set_code_memory_perm( void *addr, void *source, size_t size, int prot, BOOL source_accessible )
{
    int effective_prot = get_effective_horizon_prot( prot );
    Result rc;

    if (check_code_memory_syscalls()) return -1;

    if ((effective_prot & PROT_EXEC) && source_accessible) armDCacheFlush( source, size );

    rc = svcSetProcessMemoryPermission( envGetOwnProcessHandle(), (u64)addr, size,
                                        get_horizon_perm( effective_prot ) );
    if (R_FAILED(rc))
    {
        char at[96], from[96];

        describe_memory( addr, at, sizeof(at) );
        describe_memory( source, from, sizeof(from) );
        horizon_trace( "[HMAP] set_perm failed addr=%p source=%p size=0x%lx prot=0x%x rc=0x%x at %s from %s",
                       addr, source, (unsigned long)size, prot, rc, at, from );
        WARN( "svcSetProcessMemoryPermission(%p, %zu, %#x) failed %#x.\n",
              addr, size, prot, rc );
        errno = EINVAL;
        return -1;
    }

    if (effective_prot & PROT_EXEC) armICacheInvalidate( addr, size );
    return 0;
}

static int map_code_memory_range( void *addr, void *source, size_t size, int prot, int map_errno )
{
    int effective_prot = get_effective_horizon_prot( prot );
    Result rc;

#ifdef WINE_NX_KAIHEN_VM
    if (kaihen_guest_vm)
    {
        const u32 perm = get_horizon_perm( effective_prot );
        /* Starting data pages as RW creates a mutable alias. The process can
         * then change data permissions on a subrange without moving the image. */
        const KaihenJitImageRange range = { 0, size, perm == Perm_Rx ? Perm_Rx : Perm_Rw, 0 };

        unsigned long long begin = armGetSystemTick();
        armDCacheFlush( source, size );
        rc = kaihenMapJitImage( addr, source, size, &range, 1 );
        __atomic_add_fetch(&wine_nx_guest_map_ns, armTicksToNs(armGetSystemTick()-begin), __ATOMIC_RELAXED);
        if (R_FAILED(rc))
        {
            horizon_trace( "[HMAP] kaiHEN map %p size=%#zx prot=%#x failed rc=%#x active=%u", addr, size, prot, rc,
                           __atomic_load_n( &wine_nx_health_maps, __ATOMIC_RELAXED ) -
                           __atomic_load_n( &wine_nx_health_unmaps, __ATOMIC_RELAXED ) );
#ifdef __SWITCH2__
            if (rc == KERNELRESULT(InvalidMemoryState))
            {
                static unsigned rejected;
                if (__atomic_fetch_add( &rejected, 1, __ATOMIC_RELAXED ) < 4)
                {
                    char at[96], from[96];
                    describe_memory( addr, at, sizeof(at) );
                    describe_memory( source, from, sizeof(from) );
                    horizon_trace( "[HMAP] invalid memory state: destination %s source %s", at, from );
                }
            }
#endif
            /* ro::mapJitImage returns 0x416 when findFreeJitMapping fails.
             * Neither moving the destination (EEXIST) nor cutting the
             * allocation into more images (ENOMEM) can free a slot. */
            if (rc == 0x416) __atomic_add_fetch( &wine_nx_image_refusals, 1, __ATOMIC_RELAXED );
            errno = rc == 0x416 ? ENOSPC : map_errno;
            return -1;
        }
        __atomic_add_fetch( &wine_nx_health_maps, 1, __ATOMIC_RELAXED );
        account_guest_image( size, 1 );
        note_alias_source( source, addr, size, TRUE );
        if (perm == Perm_Rx) armICacheInvalidate( addr, size );
        else if (perm != Perm_Rw && R_FAILED( rc = svcSetMemoryPermission( addr, size, perm ) ))
        {
            horizon_trace( "[HMAP] kaiHEN initial protection %p size=%#zx prot=%#x failed rc=%#x", addr, size, prot, rc );
            if (R_SUCCEEDED(kaihenUnmapJitImage( addr, source, size )))
            {
                __atomic_add_fetch( &wine_nx_health_unmaps, 1, __ATOMIC_RELAXED );
                account_guest_image( size, -1 );
                note_alias_source( source, addr, size, FALSE );
            }
            errno = EACCES;
            return -1;
        }
        return 0;
    }
#endif

    if (check_code_memory_syscalls()) return -1;

    if (effective_prot & PROT_EXEC) armDCacheFlush( source, size );

    rc = svcMapProcessCodeMemory( envGetOwnProcessHandle(), (u64)addr, (u64)source, size );
    if (R_FAILED(rc))
    {
        char at[96], from[96];

        describe_memory( addr, at, sizeof(at) );
        describe_memory( source, from, sizeof(from) );
        horizon_trace( "[HMAP] map_code failed addr=%p source=%p size=0x%lx prot=0x%x rc=0x%x at %s from %s",
                       addr, source, (unsigned long)size, prot, rc, at, from );
        WARN( "svcMapProcessCodeMemory(%p, %p, %zu) failed %#x.\n", addr, source, size, rc );
        /* Say what the kernel refused rather than that the arguments were
         * wrong: a caller told EINVAL retries the same mapping for ever,
         * while EEXIST and ENOMEM both send it somewhere else. */
        if (R_MODULE(rc) == Module_Kernel && R_DESCRIPTION(rc) == KernelError_InvalidMemoryState)
            errno = EEXIST;
        else if (R_MODULE(rc) == Module_Kernel &&
                 (R_DESCRIPTION(rc) == KernelError_ResourceExhausted ||
                  R_DESCRIPTION(rc) == KernelError_OutOfMemory))
            errno = ENOMEM;
        else errno = map_errno;
        return -1;
    }
    note_alias_source( source, addr, size, TRUE );

    if (set_code_memory_perm( addr, source, size, prot, FALSE ))
    {
        svcUnmapProcessCodeMemory( envGetOwnProcessHandle(), (u64)addr, (u64)source, size );
        note_alias_source( source, addr, size, FALSE );
        return -1;
    }

    return 0;
}

/* Set while the process is being taken apart: the guest's memory is going away,
 * and both traces read the thread's TEB, which lives in it. */
static int releasing_everything;

static int unmap_code_memory_range( void *addr, void *source, size_t size )
{
    Result rc;

#ifdef WINE_NX_KAIHEN_VM
    if (kaihen_guest_vm)
    {
        rc = kaihenUnmapJitImage( addr, source, size );
        if (R_FAILED(rc))
        {
            if (!releasing_everything)
                horizon_trace( "[HMAP] kaiHEN unmap %p size=%#zx failed rc=%#x", addr, size, rc );
            errno = EINVAL;
            return -1;
        }
        __atomic_add_fetch( &wine_nx_health_unmaps, 1, __ATOMIC_RELAXED );
        account_guest_image( size, -1 );
        note_alias_source( source, addr, size, FALSE );
        return 0;
    }
#endif

    if (check_code_memory_syscalls()) return -1;

    rc = svcUnmapProcessCodeMemory( envGetOwnProcessHandle(), (u64)addr, (u64)source, size );
    if (R_FAILED(rc))
    {
        char at[96], from[96];

        if (releasing_everything) return -1;
        describe_memory( addr, at, sizeof(at) );
        describe_memory( source, from, sizeof(from) );
        horizon_trace( "[HMAP] unmap_code failed addr=%p source=%p size=0x%lx rc=0x%x at %s from %s",
                       addr, source, (unsigned long)size, rc, at, from );
        WARN( "svcUnmapProcessCodeMemory(%p, %p, %zu) failed %#x.\n", addr, source, size, rc );
        errno = EINVAL;
        return -1;
    }
    note_alias_source( source, addr, size, FALSE );

    return 0;
}

#ifdef WINE_NX_SWAP_POC
static void swap_profile_max( unsigned long long *target, unsigned long long value )
{
    unsigned long long previous = __atomic_load_n( target, __ATOMIC_RELAXED );
    while (previous < value && !__atomic_compare_exchange_n( target, &previous, value, 0,
                                                               __ATOMIC_RELAXED, __ATOMIC_RELAXED )) {}
}

static void swap_free_memory( void *context, void *memory )
{
    struct horizon_backing *backing = context;
    unsigned int arenas = backing_pages.active_arenas;
    size_t released;
    if (horizon_pages_free( &backing_pages, memory, backing->size ))
        released = (arenas - backing_pages.active_arenas) * HORIZON_POOL_ARENA;
    else
    {
        released = malloc_usable_size( memory );
        free( memory );
    }
    __atomic_add_fetch( &swap_profile.heap_release_bytes, released, __ATOMIC_RELAXED );
}

static void *swap_alloc_memory( void *context, size_t size )
{
    void *memory = horizon_pages_alloc_dedicated( &backing_pages, size );
    (void)context;
    if (!memory)
    {
        __atomic_add_fetch( &swap_profile.backing_retries, 1, __ATOMIC_RELAXED );
        while (swap_reclaim_locked( size ))
            if ((memory = horizon_pages_alloc_dedicated( &backing_pages, size ))) break;
        if (!memory) __atomic_add_fetch( &swap_profile.backing_failures, 1, __ATOMIC_RELAXED );
    }
    return memory;
}

static int swap_map_memory( void *context, void *memory );

static int swap_mark_faults_locked( struct horizon_backing *backing, int set )
{
    struct horizon_mapping *first = find_overlap_mapping( backing->code_addr, backing->size );
    struct rb_entry *entry;
    for (entry = first ? &first->entry : NULL; entry; entry = rb_next( entry ))
    {
        struct horizon_mapping *mapping = RB_ENTRY_VALUE( entry, struct horizon_mapping, entry );
        if ((char *)mapping->addr >= (char *)backing->code_addr + backing->size) break;
        if (mapping->backing != backing) continue;
        if (swap_index_update( &swap_fault_index, (uintptr_t)mapping->addr, mapping->size, set ))
        { errno = ENOMEM; return -1; }
    }
    return 0;
}

static int swap_unmap_memory( void *context, void *memory )
{
    struct horizon_backing *backing = context;
    struct horizon_mapping *first = find_overlap_mapping( backing->code_addr, backing->size );
    struct rb_entry *entry;
    int changed = 0;
    if (swap_mark_faults_locked( backing, 1 ))
    {
        swap_mark_faults_locked( backing, 0 );
        return -1;
    }
    for (entry = first ? &first->entry : NULL; entry; entry = rb_next( entry ))
    {
        struct horizon_mapping *mapping = RB_ENTRY_VALUE( entry, struct horizon_mapping, entry );
        void *source = (char *)memory + mapping->source_offset;
        Result rc;
        if ((char *)mapping->addr >= (char *)backing->code_addr + backing->size) break;
        if (mapping->backing != backing) continue;
        rc = svcUnmapProcessCodeMemory( envGetOwnProcessHandle(), (u64)mapping->addr,
                                       (u64)source, mapping->size );
        if (R_FAILED(rc))
        {
            if (changed && swap_map_memory( backing, memory ))
            {
                backing->swap.detached = 1;
                return -1;
            }
            swap_mark_faults_locked( backing, 0 );
            errno = EBUSY;
            return -1;
        }
        note_alias_source( source, mapping->addr, mapping->size, FALSE );
        mapping->swap_unmapped = 1;
        changed = 1;
    }
    return 0;
}

static int swap_map_memory( void *context, void *memory )
{
    struct horizon_backing *backing = context;
    struct horizon_mapping *first = find_overlap_mapping( backing->code_addr, backing->size );
    struct rb_entry *entry;
    for (entry = first ? &first->entry : NULL; entry; entry = rb_next( entry ))
    {
        struct horizon_mapping *mapping = RB_ENTRY_VALUE( entry, struct horizon_mapping, entry );
        void *source = (char *)memory + mapping->source_offset;
        Result rc;
        if ((char *)mapping->addr >= (char *)backing->code_addr + backing->size) break;
        if (mapping->backing != backing || !mapping->swap_unmapped) continue;
        if (mapping->swap_unmapped == 1)
        {
            rc = svcMapProcessCodeMemory( envGetOwnProcessHandle(), (u64)mapping->addr,
                                         (u64)source, mapping->size );
            if (R_FAILED(rc)) { errno = ENOMEM; return -1; }
            note_alias_source( source, mapping->addr, mapping->size, TRUE );
            mapping->swap_unmapped = 2;
        }
        rc = svcSetProcessMemoryPermission( envGetOwnProcessHandle(), (u64)mapping->addr,
                                            mapping->size, get_horizon_perm( mapping->prot ) );
        if (R_FAILED(rc)) { errno = EIO; return -1; }
        mapping->swap_unmapped = 0;
    }
    swap_mark_faults_locked( backing, 0 );
    return 0;
}

static const struct horizon_swap_ops swap_ops =
{
    swap_unmap_memory, swap_map_memory, swap_alloc_memory, swap_free_memory
};

void horizon_swap_configure( const struct horizon_swap_storage *storage )
{
    if (storage)
    {
        swap_storage = *storage;
        __atomic_store_n( &swap_active, 1, __ATOMIC_RELEASE );
    }
    else __atomic_store_n( &swap_active, 0, __ATOMIC_RELEASE );
}

int horizon_swap_may_contain( const void *addr, size_t size )
{
    return __atomic_load_n( &swap_active, __ATOMIC_ACQUIRE ) &&
           swap_index_contains( &swap_index, (uintptr_t)addr, size );
}

int horizon_swap_enabled(void)
{
    return __atomic_load_n( &swap_active, __ATOMIC_ACQUIRE );
}

static int swap_overlaps( const struct horizon_swap_pin *pin, uintptr_t start, size_t size )
{
    return (uintptr_t)pin->addr < start + size && start < (uintptr_t)pin->addr + pin->size;
}

static int swap_pinned_locked( void *addr, size_t size )
{
    struct horizon_swap_pin *pin;
    for (pin = swap_pins; pin; pin = pin->next)
        if (swap_overlaps( pin, (uintptr_t)addr, size )) return 1;
    for (pin = swap_locks; pin; pin = pin->next)
        if (swap_overlaps( pin, (uintptr_t)addr, size )) return 1;
    return 0;
}

static size_t swap_reclaim_locked( size_t size )
{
    struct horizon_mapping *first;
    struct rb_entry *entry;
    size_t freed = 0;
    unsigned int pass;
    unsigned long long scanned = 0, candidates = 0, pinned = 0, full = 0, start;
    uintptr_t begin = swap_cursor;
    if (!__atomic_load_n( &swap_active, __ATOMIC_ACQUIRE )) return 0;
    start = armGetSystemTick();
    for (pass = 0; pass < 2 && freed < size; pass++)
    {
        first = pass || !begin ? NULL : find_overlap_mapping( (void *)begin, (UINT64_C(1) << 39) - begin );
        entry = pass || !begin ? rb_head( mappings.root ) : first ? &first->entry : NULL;
        for (; entry && freed < size; entry = rb_next( entry ))
        {
            struct horizon_mapping *mapping = RB_ENTRY_VALUE( entry, struct horizon_mapping, entry );
            struct horizon_backing *backing = mapping->backing;
            unsigned long long tick;
            if (pass && (uintptr_t)mapping->addr >= begin) break;
            swap_cursor = (uintptr_t)mapping->addr + mapping->size;
            scanned++;
            if (!mapping->swap_managed || !backing || mapping->swap_excluded ||
                (mapping->prot & PROT_EXEC) || backing->swap_excluded || !backing->heap_addr ||
                !backing->swap_private || backing->swap.detached || backing->swap.token) continue;
            candidates++;
            if (swap_pinned_locked( backing->code_addr, backing->size )) { pinned++; continue; }
            if (backing->size > swap_storage.capacity - __atomic_load_n( &swap_stored_bytes, __ATOMIC_RELAXED ))
            { full++; continue; }
            tick = armGetSystemTick();
            if (horizon_swap_out( &backing->swap, &backing->heap_addr, backing->size,
                                  &swap_ops, backing, &swap_storage ))
            {
                if (errno == EBUSY) continue; /* Kernel IPC/device locks are authoritative. */
                __atomic_add_fetch( &swap_errors, 1, __ATOMIC_RELAXED );
                __atomic_store_n( &swap_last_error, errno, __ATOMIC_RELAXED );
                goto done;
            }
            __atomic_add_fetch( &swap_out_ticks, armGetSystemTick() - tick, __ATOMIC_RELAXED );
            freed += backing->size;
            __atomic_add_fetch( &swap_profile.out_count, 1, __ATOMIC_RELAXED );
            __atomic_add_fetch( &swap_stored_bytes, backing->size, __ATOMIC_RELAXED );
            __atomic_add_fetch( &swap_out_bytes, backing->size, __ATOMIC_RELAXED );
            backing->swap_out_tick = armGetSystemTick();
            if (armTicksToNs( backing->swap_out_tick - start ) >= 8000000) goto done;
        }
    }
done:
    __atomic_add_fetch( &swap_profile.reclaim_calls, 1, __ATOMIC_RELAXED );
    __atomic_add_fetch( &swap_profile.reclaim_ticks, armGetSystemTick() - start, __ATOMIC_RELAXED );
    __atomic_add_fetch( &swap_profile.scanned, scanned, __ATOMIC_RELAXED );
    __atomic_add_fetch( &swap_profile.candidates, candidates, __ATOMIC_RELAXED );
    __atomic_add_fetch( &swap_profile.pinned, pinned, __ATOMIC_RELAXED );
    __atomic_add_fetch( &swap_profile.full, full, __ATOMIC_RELAXED );
    if (!freed) __atomic_add_fetch( &swap_profile.empty, 1, __ATOMIC_RELAXED );
    if (freed)
        __atomic_add_fetch( &swap_profile.heap_release_bytes, horizon_pages_trim( &backing_pages ), __ATOMIC_RELAXED );
    return freed;
}

static void swap_pressure_locked( size_t size )
{
    extern size_t wine_nx_native_heap_free_estimate( size_t * );
    extern size_t wine_nx_native_heap_free_exact(void);
    unsigned long long target = size + 128 * UINT64_C(1048576);
    size_t lower_bound, available, trimmed;
    u64 tick;
    if (!__atomic_load_n( &swap_active, __ATOMIC_ACQUIRE )) return;
    available = wine_nx_native_heap_free_estimate( &lower_bound );
    if (available >= target)
    {
        __atomic_add_fetch( lower_bound >= target ? &swap_profile.pressure_fast :
                            &swap_profile.pressure_cached, 1, __ATOMIC_RELAXED );
        return;
    }
    tick = armGetSystemTick();
    available = wine_nx_native_heap_free_exact();
    tick = armGetSystemTick() - tick;
    __atomic_add_fetch( &swap_profile.pressure_scans, 1, __ATOMIC_RELAXED );
    __atomic_add_fetch( &swap_profile.pressure_scan_ticks, tick, __ATOMIC_RELAXED );
    swap_profile_max( &swap_profile.pressure_scan_max_ticks, tick );
    if (available < target)
    {
        __atomic_add_fetch( &swap_profile.pressure, 1, __ATOMIC_RELAXED );
        trimmed = horizon_pages_trim( &backing_pages );
        __atomic_add_fetch( &swap_profile.native_trim_bytes, trimmed, __ATOMIC_RELAXED );
        if (trimmed < target - available)
            swap_reclaim_locked( min( target - available - trimmed, 16 * UINT64_C(1048576) ) );
    }
}

size_t horizon_swap_reclaim( size_t size )
{
    size_t freed;
    if (!horizon_swap_enabled()) return 0;
    __atomic_add_fetch( &swap_profile.native_calls, 1, __ATOMIC_RELAXED );
    if (pthread_mutex_trylock( &mapping_mutex ))
    {
        __atomic_add_fetch( &swap_profile.native_busy, 1, __ATOMIC_RELAXED );
        return 0;
    }
    size = min( size, 2 * UINT64_C(1048576) );
    freed = horizon_pages_trim( &backing_pages );
    __atomic_add_fetch( &swap_profile.native_trim_bytes, freed, __ATOMIC_RELAXED );
    if (freed < size) freed += swap_reclaim_locked( size - freed );
    pthread_mutex_unlock( &mapping_mutex );
    return freed;
}

static int swap_restore_locked( struct horizon_backing *backing )
{
    unsigned int token = backing->swap.token;
    unsigned long long tick, elapsed, longest;
    if (!backing->swap.detached) return 0;
    tick = armGetSystemTick();
    if (horizon_swap_in( &backing->swap, &backing->heap_addr, backing->size,
                         &swap_ops, backing, &swap_storage ))
    {
        __atomic_add_fetch( &swap_profile.restore_failures, 1, __ATOMIC_RELAXED );
        __atomic_add_fetch( &swap_errors, 1, __ATOMIC_RELAXED );
        __atomic_store_n( &swap_last_error, errno, __ATOMIC_RELAXED );
        return -1;
    }
    elapsed = armGetSystemTick() - tick;
    if (token && backing->swap_out_tick && armTicksToNs( tick - backing->swap_out_tick ) < 1000000000)
    {
        __atomic_add_fetch( &swap_profile.quick_refaults, 1, __ATOMIC_RELAXED );
        __atomic_add_fetch( &swap_profile.quick_refault_bytes, backing->size, __ATOMIC_RELAXED );
    }
    backing->swap_out_tick = 0;
    __atomic_add_fetch( &swap_profile.restore_count, 1, __ATOMIC_RELAXED );
    __atomic_add_fetch( &swap_in_ticks, elapsed, __ATOMIC_RELAXED );
    longest = __atomic_load_n( &swap_max_restore_ticks, __ATOMIC_RELAXED );
    if (elapsed > longest) __atomic_store_n( &swap_max_restore_ticks, elapsed, __ATOMIC_RELAXED );
    if (token)
    {
        __atomic_sub_fetch( &swap_stored_bytes, backing->size, __ATOMIC_RELAXED );
        __atomic_add_fetch( &swap_in_bytes, backing->size, __ATOMIC_RELAXED );
    }
    return 0;
}

void horizon_swap_track( void *addr, size_t size )
{
    char *cursor = addr, *end = cursor + size;
    struct horizon_mapping *mapping;
    if (!__atomic_load_n( &swap_active, __ATOMIC_ACQUIRE )) return;
    pthread_mutex_lock( &mapping_mutex );
    while (cursor < end && (mapping = find_overlap_mapping( cursor, end - cursor )))
    {
        if (mapping->addr >= addr && (char *)mapping->addr + mapping->size <= end &&
            !mapping->section && !mapping->swap_excluded && !(mapping->prot & PROT_EXEC) &&
            (mapping->reservation || (mapping->backing && mapping->backing->swap_private &&
                                     !mapping->backing->swap_excluded)))
        {
            if (swap_index_update( &swap_index, (uintptr_t)mapping->addr, mapping->size, 1 )) break;
            if (!mapping->swap_managed)
            {
                __atomic_add_fetch( &swap_profile.tracked_mappings, 1, __ATOMIC_RELAXED );
                __atomic_add_fetch( &swap_profile.tracked_bytes, mapping->size, __ATOMIC_RELAXED );
            }
            mapping->swap_managed = 1;
            if (mapping->backing) mapping->backing->swap_managed = 1;
        }
        cursor = (char *)mapping->addr + mapping->size;
    }
    pthread_mutex_unlock( &mapping_mutex );
}

int horizon_swap_exclude( const void *addr, size_t size )
{
    const char *cursor = addr, *end;
    struct horizon_mapping *mapping;
    int ret = 0;
    if (size > UINTPTR_MAX - (uintptr_t)addr) { errno = EINVAL; return -1; }
    end = cursor + size;
    pthread_mutex_lock( &mapping_mutex );
    while (cursor < end && (mapping = find_overlap_mapping( (void *)cursor, end - cursor )))
    {
        mapping->swap_excluded = 1;
        if (mapping->backing)
        {
            mapping->backing->swap_excluded = 1;
            if (swap_restore_locked( mapping->backing )) { ret = -1; break; }
        }
        cursor = (char *)mapping->addr + mapping->size;
    }
    if (!ret && horizon_swap_enabled()) ret = swap_resident_locked( addr, size );
    if (!ret) swap_index_update( &swap_index, (uintptr_t)addr, size, 0 );
    pthread_mutex_unlock( &mapping_mutex );
    return ret;
}

int horizon_swap_pin_begin( struct horizon_swap_pin *pin, const void *addr, size_t size )
{
    int ret;
    memset( pin, 0, sizeof(*pin) );
    if (!horizon_swap_may_contain( addr, size )) return 0;
    if (size > UINTPTR_MAX - (uintptr_t)addr) { errno = EINVAL; return -1; }
    pthread_mutex_lock( &mapping_mutex );
    pin->addr = addr;
    pin->size = size;
    pin->next = swap_pins;
    swap_pins = pin;
    ret = swap_resident_locked( addr, size );
    if (ret) { swap_pins = pin->next; pin->size = 0; }
    pthread_mutex_unlock( &mapping_mutex );
    return ret;
}

void horizon_swap_pin_end( struct horizon_swap_pin *pin )
{
    struct horizon_swap_pin **link;
    if (!pin->size) return;
    pthread_mutex_lock( &mapping_mutex );
    for (link = &swap_pins; *link != pin; link = &(*link)->next) {}
    *link = pin->next;
    pin->size = 0;
    pthread_mutex_unlock( &mapping_mutex );
}

int horizon_swap_lock( const void *addr, size_t size )
{
    struct horizon_swap_pin *pin, **link;
    uintptr_t start = (uintptr_t)addr, end;
    if (!horizon_swap_may_contain( addr, size )) return 0;
    if (size > UINTPTR_MAX - start) { errno = EINVAL; return -1; }
    end = start + size;
    if (!(pin = malloc( sizeof(*pin) ))) { errno = ENOMEM; return -1; }
    if (horizon_swap_pin_begin( pin, addr, size )) { free( pin ); return -1; }
    pthread_mutex_lock( &mapping_mutex );
    for (link = &swap_pins; *link != pin; link = &(*link)->next) {}
    *link = pin->next;
    for (link = &swap_locks; *link; )
    {
        struct horizon_swap_pin *old = *link;
        if ((uintptr_t)old->addr <= end && start <= (uintptr_t)old->addr + old->size)
        {
            start = min( start, (uintptr_t)old->addr );
            end = max( end, (uintptr_t)old->addr + old->size );
            *link = old->next;
            free( old );
            link = &swap_locks;
        }
        else link = &old->next;
    }
    pin->addr = (void *)start;
    pin->size = end - start;
    pin->next = swap_locks;
    swap_locks = pin;
    pthread_mutex_unlock( &mapping_mutex );
    return 0;
}

static int swap_unlock_locked( const void *addr, size_t size )
{
    struct horizon_swap_pin **link, *right = NULL;
    uintptr_t start = (uintptr_t)addr, end = start + size;
    for (link = &swap_locks; *link; link = &(*link)->next)
        if ((uintptr_t)(*link)->addr < start && end < (uintptr_t)(*link)->addr + (*link)->size)
        {
            if (!(right = malloc( sizeof(*right) )))
            { errno = ENOMEM; return -1; }
            break;
        }
    for (link = &swap_locks; *link; )
    {
        struct horizon_swap_pin *pin = *link;
        uintptr_t a = (uintptr_t)pin->addr, b = a + pin->size;
        if (a >= end || b <= start) { link = &pin->next; continue; }
        if (a < start)
        {
            pin->size = start - a;
            if (b > end)
            {
                *right = (struct horizon_swap_pin){ (void *)end, b - end, pin->next };
                pin->next = right;
                right = NULL;
            }
            link = &pin->next;
        }
        else if (b > end) { pin->addr = (void *)end; pin->size = b - end; link = &pin->next; }
        else { *link = pin->next; free( pin ); }
    }
    free( right );
    return 0;
}

int horizon_swap_unlock( const void *addr, size_t size )
{
    int ret;
    if (!horizon_swap_may_contain( addr, size )) return 0;
    if (size > UINTPTR_MAX - (uintptr_t)addr) { errno = EINVAL; return -1; }
    pthread_mutex_lock( &mapping_mutex );
    ret = swap_unlock_locked( addr, size );
    pthread_mutex_unlock( &mapping_mutex );
    return ret;
}

static void swap_report_resident(void)
{
    static unsigned long long epoch;
    unsigned long long resident = 0, eligible = 0, pinned = 0, excluded = 0, untracked = 0, lazy = 0;
    unsigned long long pool_free = 0, start;
    struct rb_entry *entry;
    unsigned int i;
    char line[320];
    if (pthread_mutex_trylock( &mapping_mutex )) return;
    start = armGetSystemTick();
    epoch++;
    for (entry = rb_head( mappings.root ); entry; entry = rb_next( entry ))
    {
        struct horizon_mapping *mapping = RB_ENTRY_VALUE( entry, struct horizon_mapping, entry );
        struct horizon_backing *backing = mapping->backing;
        if (mapping->reservation && mapping->swap_managed && mapping->prot != PROT_NONE)
            lazy += mapping->size;
        if (!backing || backing->swap_report_epoch == epoch) continue;
        backing->swap_report_epoch = epoch;
        if (!backing->heap_addr || backing->swap.detached) continue;
        resident += backing->size;
        if (!backing->swap_managed) untracked += backing->size;
        else if (!backing->swap_private || backing->swap_excluded) excluded += backing->size;
        else if (swap_pinned_locked( backing->code_addr, backing->size )) pinned += backing->size;
        else eligible += backing->size;
    }
    for (i = 0; i < backing_pages.capacity; i++)
        if (backing_pages.arenas[i].memory)
            pool_free += backing_pages.arenas[i].free_pages * HORIZON_POOL_PAGE;
    pthread_mutex_unlock( &mapping_mutex );
    snprintf( line, sizeof(line), "[SWAP-RESIDENT] mapped_mb=%llu eligible_mb=%llu pinned_mb=%llu "
              "excluded_mb=%llu untracked_mb=%llu lazy_va_mb=%llu arena_free_mb=%llu scan_us=%llu",
              resident >> 20, eligible >> 20, pinned >> 20, excluded >> 20, untracked >> 20,
              lazy >> 20, pool_free >> 20, (unsigned long long)(armTicksToNs( armGetSystemTick() - start ) / 1000) );
    wine_nx_runtime_trace( line );
}

void horizon_swap_report(void)
{
    char line[512];
    unsigned long long total, used;
    if (!__atomic_load_n( &swap_active, __ATOMIC_ACQUIRE )) return;
    horizon_get_memory_info( &total, &used );
    snprintf( line, sizeof(line), "[SWAP-GAME] free_mb=%llu stored_kb=%llu out_kb=%llu in_kb=%llu out_ms=%llu restore_ms=%llu max_restore_ms=%llu failures=%llu errno=%d",
              (total - used) >> 20,
              __atomic_load_n( &swap_stored_bytes, __ATOMIC_RELAXED ) >> 10,
              __atomic_load_n( &swap_out_bytes, __ATOMIC_RELAXED ) >> 10,
              __atomic_load_n( &swap_in_bytes, __ATOMIC_RELAXED ) >> 10,
              (unsigned long long)(armTicksToNs( __atomic_load_n( &swap_out_ticks, __ATOMIC_RELAXED ) ) / 1000000),
              (unsigned long long)(armTicksToNs( __atomic_load_n( &swap_in_ticks, __ATOMIC_RELAXED ) ) / 1000000),
              (unsigned long long)(armTicksToNs( __atomic_load_n( &swap_max_restore_ticks, __ATOMIC_RELAXED ) ) / 1000000),
              __atomic_load_n( &swap_errors, __ATOMIC_RELAXED ),
              __atomic_load_n( &swap_last_error, __ATOMIC_RELAXED ) );
    wine_nx_runtime_trace( line );
    snprintf( line, sizeof(line), "[SWAP-RECLAIM] enrolled=%llu enrolled_va_mb=%llu calls=%llu scanned=%llu candidates=%llu pinned=%llu full=%llu empty=%llu ms=%llu pressure=%llu native=%llu busy=%llu trim_mb=%llu heap_release_mb=%llu out=%llu alloc_retry=%llu alloc_fail=%llu",
              __atomic_load_n( &swap_profile.tracked_mappings, __ATOMIC_RELAXED ),
              __atomic_load_n( &swap_profile.tracked_bytes, __ATOMIC_RELAXED ) >> 20,
              __atomic_load_n( &swap_profile.reclaim_calls, __ATOMIC_RELAXED ),
              __atomic_load_n( &swap_profile.scanned, __ATOMIC_RELAXED ),
              __atomic_load_n( &swap_profile.candidates, __ATOMIC_RELAXED ),
              __atomic_load_n( &swap_profile.pinned, __ATOMIC_RELAXED ),
              __atomic_load_n( &swap_profile.full, __ATOMIC_RELAXED ),
              __atomic_load_n( &swap_profile.empty, __ATOMIC_RELAXED ),
              (unsigned long long)(armTicksToNs( __atomic_load_n( &swap_profile.reclaim_ticks, __ATOMIC_RELAXED ) ) / 1000000),
              __atomic_load_n( &swap_profile.pressure, __ATOMIC_RELAXED ),
              __atomic_load_n( &swap_profile.native_calls, __ATOMIC_RELAXED ),
              __atomic_load_n( &swap_profile.native_busy, __ATOMIC_RELAXED ),
              __atomic_load_n( &swap_profile.native_trim_bytes, __ATOMIC_RELAXED ) >> 20,
              __atomic_load_n( &swap_profile.heap_release_bytes, __ATOMIC_RELAXED ) >> 20,
              __atomic_load_n( &swap_profile.out_count, __ATOMIC_RELAXED ),
              __atomic_load_n( &swap_profile.backing_retries, __ATOMIC_RELAXED ),
              __atomic_load_n( &swap_profile.backing_failures, __ATOMIC_RELAXED ) );
    wine_nx_runtime_trace( line );
    snprintf( line, sizeof(line), "[SWAP-PRESSURE] fast=%llu cached=%llu scans=%llu scan_ms=%llu max_scan_us=%llu",
              __atomic_load_n( &swap_profile.pressure_fast, __ATOMIC_RELAXED ),
              __atomic_load_n( &swap_profile.pressure_cached, __ATOMIC_RELAXED ),
              __atomic_load_n( &swap_profile.pressure_scans, __ATOMIC_RELAXED ),
              (unsigned long long)(armTicksToNs( __atomic_load_n( &swap_profile.pressure_scan_ticks, __ATOMIC_RELAXED ) ) / 1000000),
              (unsigned long long)(armTicksToNs( __atomic_load_n( &swap_profile.pressure_scan_max_ticks, __ATOMIC_RELAXED ) ) / 1000) );
    wine_nx_runtime_trace( line );
    snprintf( line, sizeof(line), "[SWAP-FAULT] faults=%llu refaults=%llu unhandled=%llu wait_ms=%llu max_wait_ms=%llu restored=%llu restore_failures=%llu quick_refaults=%llu quick_refault_mb=%llu",
              __atomic_load_n( &swap_profile.faults, __ATOMIC_RELAXED ),
              __atomic_load_n( &swap_profile.refaults, __ATOMIC_RELAXED ),
              __atomic_load_n( &swap_profile.fault_unhandled, __ATOMIC_RELAXED ),
              (unsigned long long)(armTicksToNs( __atomic_load_n( &swap_profile.fault_wait_ticks, __ATOMIC_RELAXED ) ) / 1000000),
              (unsigned long long)(armTicksToNs( __atomic_load_n( &swap_profile.fault_max_wait_ticks, __ATOMIC_RELAXED ) ) / 1000000),
              __atomic_load_n( &swap_profile.restore_count, __ATOMIC_RELAXED ),
              __atomic_load_n( &swap_profile.restore_failures, __ATOMIC_RELAXED ),
              __atomic_load_n( &swap_profile.quick_refaults, __ATOMIC_RELAXED ),
              __atomic_load_n( &swap_profile.quick_refault_bytes, __ATOMIC_RELAXED ) >> 20 );
    wine_nx_runtime_trace( line );
    swap_report_resident();
}

void horizon_swap_get_memory_info( unsigned long long *total, unsigned long long *available )
{
    *total = 0;
    *available = 0;
}
#endif

static struct horizon_backing *create_backing_locked( size_t size, int prot, int fd, off_t offset, int flags )
{
    static unsigned int object_failures, page_failures;
    struct horizon_backing *backing;

#ifdef WINE_NX_KAIHEN_VM
    if (!kaihen_guest_vm)
#endif
        if (check_code_memory_syscalls()) return NULL;

    if (!(backing = horizon_object_alloc( &backing_pool )))
    {
        if (object_failures < 8)
        {
            ++object_failures;
            horizon_trace( "[HMAP] backing metadata allocation failed size=0x%lx", (unsigned long)size );
        }
        errno = ENOMEM;
        return NULL;
    }

    backing->fd = -1;
    backing->size = size;
#ifdef WINE_NX_SWAP_POC
    swap_pressure_locked( size );
    if (horizon_swap_enabled()) backing->heap_addr = swap_alloc_memory( backing, size );
    else
#endif
        backing->heap_addr = horizon_pages_alloc_any( &backing_pages, size );
#ifdef WINE_NX_SWAP_POC
    backing->swap_private = fd == -1 && (flags & MAP_PRIVATE) && !(prot & PROT_EXEC);
#endif
    if (!backing->heap_addr)
    {
        /* Cache contents are independent copies, not live guest allocations.
         * Try-lock callbacks avoid inversions with readers that are mapping
         * files. Retry once, and keep the genuine failure if still exhausted. */
        extern size_t wine_nx_sd_cache_reclaim(size_t) __attribute__((weak));
        extern size_t wine_nx_shader_ram_reclaim(size_t) __attribute__((weak));
        size_t released = horizon_pages_trim( &backing_pages );
        if (!pthread_mutex_trylock( &section_pages_mutex ))
        {
            released += horizon_pages_trim( &section_pages );
            pthread_mutex_unlock( &section_pages_mutex );
        }
        if (wine_nx_sd_cache_reclaim) released += wine_nx_sd_cache_reclaim(size);
        if (wine_nx_shader_ram_reclaim) released += wine_nx_shader_ram_reclaim(size);
        if (released)
        {
#ifdef WINE_NX_SWAP_POC
            if (horizon_swap_enabled()) backing->heap_addr = swap_alloc_memory(backing, size);
            else
#endif
                backing->heap_addr = horizon_pages_alloc_any(&backing_pages, size);
        }
    }
    if (!backing->heap_addr)
    {
        if (page_failures < 8)
        {
            ++page_failures;
            horizon_trace( "[HMAP] backing page allocation failed size=0x%lx", (unsigned long)size );
        }
        horizon_object_free( &backing_pool, backing );
        errno = ENOMEM;
        return NULL;
    }
    memset( backing->heap_addr, 0, size );

    if (fd != -1)
    {
        int saved_errno;

        if (read_fd_at( fd, backing->heap_addr, size, offset ))
        {
            saved_errno = errno;
            destroy_backing( backing );
            errno = saved_errno;
            return NULL;
        }

        if ((flags & MAP_SHARED) && (prot & PROT_WRITE))
        {
            backing->fd = dup( fd );
            if (backing->fd == -1)
            {
                saved_errno = errno;
                destroy_backing( backing );
                errno = saved_errno;
                return NULL;
            }
            backing->file_offset = offset;
            backing->write_back = TRUE;
        }
    }

    return backing;
}

static int map_backing_at_locked( void *addr, size_t size, int prot, int fd, off_t offset,
                                  int flags, int map_errno )
{
    struct horizon_backing *backing;
    struct horizon_mapping *mapping;
    VirtmemReservation *reservation;

    if (!(backing = create_backing_locked( size, prot, fd, offset, flags )))
    {
        horizon_trace( "[HMAP] create_backing failed addr=%p size=0x%lx prot=0x%x errno=%d",
                       addr, (unsigned long)size, prot, errno );
        return -1;
    }

    if (!(reservation = reserve_fixed_range_locked( addr, size )))
    {
        horizon_trace( "[HMAP] reserve_target failed addr=%p size=0x%lx prot=0x%x errno=%d",
                       addr, (unsigned long)size, prot, errno );
        destroy_backing( backing );
        return -1;
    }

    backing->code_addr = addr;
    backing->code_reservation = reservation;

    if (map_code_memory_range( addr, backing->heap_addr, size, prot, map_errno ))
    {
        int saved_errno = errno;
        horizon_trace( "[HMAP] map_backing failed addr=%p source=%p size=0x%lx prot=0x%x errno=%d",
                       addr, backing->heap_addr, (unsigned long)size, prot, errno );
        backing->code_reservation = NULL;
        remove_reservation_locked( reservation );
        destroy_backing( backing );
        errno = saved_errno;
        return -1;
    }

    if (!(mapping = alloc_mapping( addr, size, backing, 0, NULL, prot )))
    {
        /* Never recycle pages if the kernel could not remove their alias. */
        if (unmap_code_memory_range( addr, backing->heap_addr, size )) return -1;
        backing->code_reservation = NULL;
        remove_reservation_locked( reservation );
        destroy_backing( backing );
        errno = ENOMEM;
        return -1;
    }

    list_add_mapping( mapping );
    return 0;
}

static int map_backing_at( void *addr, size_t size, int prot, int fd, off_t offset, int flags,
                           int map_errno )
{
    int ret;

    virtmemLock();
    ret = map_backing_at_locked( addr, size, prot, fd, offset, flags, map_errno );
    virtmemUnlock();
    return ret;
}

/* Replaces the reservation over [start, start + size) with a mapping. A range
 * asked for with PROT_NONE is left unmapped, a hole, unless map_range says to
 * map it inaccessible: memory that is mapped can be committed later with a
 * permission change, which costs no further kernel mapping. */
static int replace_reservation_mapping( struct horizon_mapping *mapping, char *start, size_t size,
                                       int prot, BOOL map_range )
{
    char *mapping_start = mapping->addr;
    char *mapping_end = mapping_start + mapping->size;
    char *end = start + size;
    struct horizon_mapping *left = NULL, *right = NULL;
    int saved_errno;

    /* Prepare both replacements while the old reservation still excludes
     * native allocations. Dropping it first briefly exposed the entire
     * early guest arena to libnx, and allocation failures lost its metadata. */
    if (mapping_start < start)
    {
        VirtmemReservation *reservation = reserve_fixed_range( mapping_start, start - mapping_start );
        if (!reservation) goto failed;
        if (!(left = alloc_mapping( mapping_start, start - mapping_start, NULL, 0,
                                    reservation, mapping->prot )))
        {
            remove_reservation( reservation );
            errno = ENOMEM;
            goto failed;
        }
        inherit_file_source( left, mapping );
    }

    if (end < mapping_end)
    {
        VirtmemReservation *reservation = reserve_fixed_range( end, mapping_end - end );
        if (!reservation) goto failed;
        if (!(right = alloc_mapping( end, mapping_end - end, NULL, 0,
                                     reservation, mapping->prot )))
        {
            remove_reservation( reservation );
            errno = ENOMEM;
            goto failed;
        }
        inherit_file_source( right, mapping );
    }

    list_remove_mapping( mapping );
    /* A view read on demand is filled from its file, into a private copy: the
     * file is never written through it (horizon_lazy_file_view_wanted). */
    if (map_range && mapping->file &&
        map_backing_at( start, size, prot, mapping->file->fd,
                        mapping->file_offset + (start - mapping_start), MAP_PRIVATE, EINVAL ))
    {
        list_add_mapping( mapping );
        goto failed;
    }
    if (map_range && !mapping->file && map_backing_at( start, size, prot, -1, 0, MAP_PRIVATE | MAP_ANON, EINVAL ))
    {
        /* Keep the original reservation and tree entry on a failed commit.
         * Releasing them here turns a retry into an unrecoverable hole. */
        list_add_mapping( mapping );
        goto failed;
    }
#ifdef WINE_NX_SWAP_POC
    if (left) { left->swap_managed = mapping->swap_managed; left->swap_excluded = mapping->swap_excluded; }
    if (right) { right->swap_managed = mapping->swap_managed; right->swap_excluded = mapping->swap_excluded; }
    if (map_range)
    {
        struct horizon_mapping *mapped = find_overlap_mapping( start, size );
        mapped->swap_managed = mapped->backing->swap_managed = mapping->swap_managed;
        mapped->swap_excluded = mapped->backing->swap_excluded = mapping->swap_excluded;
    }
#endif
    if (left) list_add_mapping( left );
    if (right) list_add_mapping( right );
    remove_reservation( mapping->reservation );
    free_mapping( mapping );
    return 0;

failed:
    saved_errno = errno;
    if (right)
    {
        remove_reservation( right->reservation );
        free_mapping( right );
    }
    if (left)
    {
        remove_reservation( left->reservation );
        free_mapping( left );
    }
    errno = saved_errno;
    return -1;
}

static int change_reservation_mapping( struct horizon_mapping *mapping, char *start, size_t size, int prot )
{
    return replace_reservation_mapping( mapping, start, size, prot, prot != PROT_NONE );
}

static int split_reservation_mapping( struct horizon_mapping *mapping, char *start, size_t size )
{
    return change_reservation_mapping( mapping, start, size, PROT_NONE );
}

static struct horizon_mapping *reservation_mapping_piece( char *addr, size_t size, int prot )
{
    VirtmemReservation *reservation = reserve_fixed_range( addr, size );
    struct horizon_mapping *mapping;

    if (!reservation) return NULL;
    if (!(mapping = alloc_mapping( addr, size, NULL, 0, reservation, prot )))
    {
        remove_reservation( reservation );
        errno = ENOMEM;
    }
    return mapping;
}

static int protect_reservation_mapping( struct horizon_mapping *mapping, char *start, size_t size, int prot )
{
    char *mapping_start = mapping->addr;
    char *mapping_end = mapping_start + mapping->size;
    char *end = start + size;
    struct horizon_mapping *left = NULL, *middle = NULL, *right = NULL;
    int saved_errno;

    if (mapping_start == start && mapping_end == end)
    {
        mapping->prot = prot;
        return 0;
    }
    if (mapping_start < start &&
        !(left = reservation_mapping_piece( mapping_start, start - mapping_start, mapping->prot )))
        goto failed;
    if (!(middle = reservation_mapping_piece( start, size, prot ))) goto failed;
    if (end < mapping_end &&
        !(right = reservation_mapping_piece( end, mapping_end - end, mapping->prot )))
        goto failed;
    inherit_file_source( left, mapping );
    inherit_file_source( middle, mapping );
    inherit_file_source( right, mapping );

#ifdef WINE_NX_SWAP_POC
    if (left) { left->swap_managed = mapping->swap_managed; left->swap_excluded = mapping->swap_excluded; }
    if (right) { right->swap_managed = mapping->swap_managed; right->swap_excluded = mapping->swap_excluded; }
    middle->swap_managed = mapping->swap_managed;
    middle->swap_excluded = mapping->swap_excluded;
#endif
    list_remove_mapping( mapping );
    if (left) list_add_mapping( left );
    list_add_mapping( middle );
    if (right) list_add_mapping( right );
    remove_reservation( mapping->reservation );
    free_mapping( mapping );
    return 0;

failed:
    saved_errno = errno;
    if (right)
    {
        remove_reservation( right->reservation );
        free_mapping( right );
    }
    if (middle)
    {
        remove_reservation( middle->reservation );
        free_mapping( middle );
    }
    if (left)
    {
        remove_reservation( left->reservation );
        free_mapping( left );
    }
    errno = saved_errno;
    return -1;
}

static int split_backing_mapping( struct horizon_mapping *mapping, char *start, size_t size )
{
    char *mapping_start = mapping->addr;
    char *mapping_end = mapping_start + mapping->size;
    char *end = start + size;
    size_t offset = start - mapping_start;
    void *source = mapping->backing->heap_addr ?
                   (char *)mapping->backing->heap_addr + mapping->source_offset + offset : NULL;
    struct horizon_mapping *left = NULL;
    struct horizon_mapping *right = NULL;

    if (mapping_start < start &&
        !(left = alloc_mapping( mapping_start, start - mapping_start,
                                mapping->backing, mapping->source_offset, NULL, mapping->prot )))
        return -1;

    if (end < mapping_end &&
        !(right = alloc_mapping( end, mapping_end - end, mapping->backing,
                                 mapping->source_offset + (end - mapping_start), NULL, mapping->prot )))
    {
        if (left)
        {
            release_backing( left->backing );
            free_mapping( left );
        }
        return -1;
    }

#ifdef WINE_NX_SWAP_POC
    if (left) left->swap_unmapped = mapping->swap_unmapped;
    if (right) right->swap_unmapped = mapping->swap_unmapped;
    if (mapping->swap_unmapped != 1 && unmap_code_memory_range( start, source, size ))
#else
    if (unmap_code_memory_range( start, source, size ))
#endif
    {
        if (left)
        {
            release_backing( left->backing );
            free_mapping( left );
        }
        if (right)
        {
            release_backing( right->backing );
            free_mapping( right );
        }
        return -1;
    }

    list_remove_mapping( mapping );

    if (left) list_add_mapping( left );
    if (right) list_add_mapping( right );

    release_backing( mapping->backing );
    free_mapping( mapping );
    return 0;
}

static struct horizon_mapping *split_backing_mapping_metadata( struct horizon_mapping *mapping,
                                                               char *start, size_t size )
{
    char *mapping_start = mapping->addr;
    char *mapping_end = mapping_start + mapping->size;
    char *end = start + size;
    struct horizon_mapping *left = NULL;
    struct horizon_mapping *middle = NULL;
    struct horizon_mapping *right = NULL;

    if (mapping_start == start && mapping_end == end) return mapping;

    if (mapping_start < start &&
        !(left = alloc_mapping( mapping_start, start - mapping_start, mapping->backing,
                                mapping->source_offset, NULL, mapping->prot )))
        goto failed;

    if (!(middle = alloc_mapping( start, size, mapping->backing,
                                  mapping->source_offset + (start - mapping_start),
                                  NULL, mapping->prot )))
        goto failed;

    if (end < mapping_end &&
        !(right = alloc_mapping( end, mapping_end - end, mapping->backing,
                                 mapping->source_offset + (end - mapping_start),
                                 NULL, mapping->prot )))
        goto failed;

#ifdef WINE_NX_SWAP_POC
    if (left) left->swap_unmapped = mapping->swap_unmapped;
    if (right) right->swap_unmapped = mapping->swap_unmapped;
    middle->swap_unmapped = mapping->swap_unmapped;
#endif
    list_remove_mapping( mapping );
    if (left) list_add_mapping( left );
    if (right) list_add_mapping( right );
    list_add_mapping( middle );
    release_backing( mapping->backing );
    free_mapping( mapping );
    return middle;

failed:
    if (left)
    {
        release_backing( left->backing );
        free_mapping( left );
    }
    if (middle)
    {
        release_backing( middle->backing );
        free_mapping( middle );
    }
    if (right)
    {
        release_backing( right->backing );
        free_mapping( right );
    }
    errno = ENOMEM;
    return NULL;
}

/* Gives back the stacks of the threads that ended last, for the same reason and
 * at the same point in the closing as the code mappings below. libnx maps a
 * thread's stack out of the heap and gives those pages back only when the thread
 * is joined, and a thread here is joined by the next one to end: the last
 * connection thread and the last thread of Wine's own are still holding theirs.
 * Returns how many were joined. */
unsigned int horizon_release_thread_stacks(void)
{
    extern unsigned int horizon_join_last_exited_thread(void);  /* thread.c */

    unsigned int joined = horizon_zombie_reap( &horizon_server_zombies );
#ifdef __SWITCH2__
    extern unsigned int wine_nx_worker_join_error;
    pthread_mutex_lock( &horizon_server_zombies.lock );
    if (horizon_server_zombies.join_error)
        __atomic_store_n( &wine_nx_worker_join_error, horizon_server_zombies.join_error, __ATOMIC_RELEASE );
    pthread_mutex_unlock( &horizon_server_zombies.lock );
#endif
    return joined + horizon_join_last_exited_thread();
}

/* Gives every code mapping back before the loader takes the process over. One
 * left behind keeps its source pages lent and its own pages marked as code, and
 * the loader reuses that memory for the next program: it then runs into pages
 * that are not what it mapped there. Called once the program's threads are gone,
 * so nothing is walking these mappings any more. */
void horizon_release_code_mappings( unsigned int *released, unsigned int *failed )
{
    struct rb_entry *entry;

    releasing_everything = 1;
    pthread_mutex_lock( &mapping_mutex );
    /* A view first: its pages come from a section's anchors, and an anchor a
     * view still uses cannot go. */
    for (entry = rb_head( mappings.root ); entry; entry = rb_next( entry ))
    {
        struct horizon_mapping *mapping = RB_ENTRY_VALUE( entry, struct horizon_mapping, entry );

        if (mapping->section_state != SECTION_ALIASED || !mapping->section) continue;
        if (horizon_memfile_alias( mapping->section, mapping->addr, mapping->section_offset, mapping->size, 0 ))
            (*failed)++;
        else (*released)++;
    }
    for (entry = rb_head( mappings.root ); entry; entry = rb_next( entry ))
    {
        struct horizon_mapping *mapping = RB_ENTRY_VALUE( entry, struct horizon_mapping, entry );
        void *source;

#ifdef WINE_NX_KAIHEN_VM
        if (mapping->backing && kaihen_guest_vm)
        {
            struct horizon_backing *backing = mapping->backing;
            if (mapping->source_offset) continue;
            if (unmap_code_memory_range( backing->code_addr, backing->heap_addr, backing->size )) (*failed)++;
            else (*released)++;
            continue;
        }
#endif
#ifdef WINE_NX_SWAP_POC
        if (mapping->swap_unmapped == 1) continue;
#endif
        if (mapping->backing && mapping->backing->heap_addr)
            source = (char *)mapping->backing->heap_addr + mapping->source_offset;
        else if (mapping->anchor_source) source = mapping->anchor_source;  /* a section's anchor */
        else continue;
        if (unmap_code_memory_range( mapping->addr, source, mapping->size )) (*failed)++;
        else (*released)++;
    }
    pthread_mutex_unlock( &mapping_mutex );
}

int horizon_protect_fex_page( void *base, BOOL enable )
{
    struct horizon_mapping *mapping;
    Result rc;
    int ret = -1;
    int prot = enable ? PROT_READ : PROT_READ | PROT_WRITE;

    pthread_mutex_lock( &mapping_mutex );
    mapping = find_overlap_mapping( base, 0x1000 );
    if (!mapping || mapping->addr > base ||
        (char *)base + 0x1000 > (char *)mapping->addr + mapping->size ||
        !mapping->backing || mapping->reservation || mapping->section_state != SECTION_NONE ||
        mapping->backing->write_back || !(mapping->prot & PROT_READ)) goto done;
#ifdef WINE_NX_SWAP_POC
    if (mapping->backing->swap.detached || swap_pinned_locked( base, 0x1000 )) goto done;
#endif
    if (enable && !(mapping->prot & PROT_WRITE)) ret = 0;
    else if ((mapping = split_backing_mapping_metadata( mapping, base, 0x1000 )))
    {
        rc = svcSetMemoryPermission( base, 0x1000, get_horizon_perm( prot ) );
        if (R_FAILED(rc) && !enable && (mapping->prot & PROT_EXEC)
#ifdef WINE_NX_KAIHEN_VM
            && !kaihen_guest_vm
#endif
           )
            rc = svcSetProcessMemoryPermission( envGetOwnProcessHandle(), (u64)base, 0x1000, Perm_Rw );
        if (R_SUCCEEDED(rc))
        {
            mapping->prot = prot;
            ret = 0;
        }
    }
#ifdef WINE_NX_SWAP_POC
    if (!ret) mapping->backing->swap_excluded = 1;
#endif
done:
    pthread_mutex_unlock( &mapping_mutex );
    return ret;
}

static int protect_code_mapping( struct horizon_mapping *mapping, int prot )
{
    int old_prot = mapping->prot;
    int new_prot = get_effective_horizon_prot( prot );
    void *source = (char *)mapping->backing->heap_addr + mapping->source_offset;
    BOOL remap = (old_prot & PROT_WRITE) && !(new_prot & PROT_WRITE);

#ifdef WINE_NX_KAIHEN_VM
    if (kaihen_guest_vm)
    {
        if (get_horizon_perm( old_prot ) == get_horizon_perm( new_prot ) ||
            (!((old_prot | new_prot) & PROT_EXEC) &&
             R_SUCCEEDED(svcSetMemoryPermission( mapping->addr, mapping->size, get_horizon_perm( new_prot ) ))))
        {
            mapping->prot = new_prot;
            return 0;
        }
        /* libkaihen releases an image as a unit. Remap only if this change
         * covers the whole image so neighboring pages stay accessible. */
        if (mapping->source_offset || mapping->size != mapping->backing->size)
        {
            horizon_trace( "[HMAP] kaiHEN cannot remap subrange %p size=%#zx prot=%#x of %p size=%#zx",
                           mapping->addr, mapping->size, prot, mapping->backing->code_addr, mapping->backing->size );
            errno = ENOTSUP;
            return -1;
        }
        /* The existing remap path preserves the old permissions on failure. */
        remap = TRUE;
    }
#endif

    if ((old_prot & PROT_WRITE) && (new_prot & PROT_WRITE))
    {
        mapping->prot = new_prot;
        return 0;
    }

    if (!(old_prot & (PROT_WRITE | PROT_EXEC)) && !(new_prot & PROT_EXEC) &&
        R_SUCCEEDED( svcSetMemoryPermission( mapping->addr, mapping->size, get_horizon_perm( new_prot ) ) ))
    {
        mapping->prot = new_prot;
        return 0;
    }
    if (!(old_prot & (PROT_WRITE | PROT_EXEC)) && (new_prot & PROT_EXEC))
    {
        MemoryInfo info;
        u32 page_info;
        if (R_SUCCEEDED( svcQueryMemory( &info, &page_info, (u64)mapping->addr ) ) &&
            info.type == MemType_ModuleCodeMutable) remap = TRUE;
    }
    if (remap)
    {
        int saved_errno;

        /* Not a permission change: writing to a range turns it into
         * AliasCodeData, which svcSetProcessMemoryPermission refuses
         * (InvalidMemoryState), so the range has to be mapped again. */
        if (unmap_code_memory_range( mapping->addr, source, mapping->size )) return -1;
        if (!map_code_memory_range( mapping->addr, source, mapping->size, prot, EINVAL ))
        {
            mapping->prot = new_prot;
            return 0;
        }

        saved_errno = errno;
        WARN( "failed to remap writable code memory %p-%p with prot %#x; restoring old permissions.\n",
              mapping->addr, (char *)mapping->addr + mapping->size, prot );
        if (map_code_memory_range( mapping->addr, source, mapping->size, old_prot, EINVAL ))
            WARN( "failed to restore writable code memory %p-%p.\n",
                  mapping->addr, (char *)mapping->addr + mapping->size );
        errno = saved_errno;
        return -1;
    }

    if (set_code_memory_perm( mapping->addr, source, mapping->size, prot, FALSE )) return -1;
    mapping->prot = new_prot;
    return 0;
}

/* Views of sections with no file (horizon_memfile.h) show the section's own
 * pages: an anchor code-maps them once, and svcMapProcessMemory maps anchored
 * pages at each view's address as well. */
static int check_section_syscalls(void)
{
    if (check_code_memory_syscalls()) return -1;
    if (!envIsSyscallHinted(0x74) || !envIsSyscallHinted(0x75))
    {
        errno = ENOSYS;
        return -1;
    }
    return 0;
}

/* The first failures of the kernel side of section views, in the runtime log. */
static void section_failure( const char *what, void *addr, void *source, size_t size, int error )
{
    char line[448], at[96], from[96];

    if (++section_failures > 16) return;
    describe_memory( addr, at, sizeof(at) );
    describe_memory( source, from, sizeof(from) );
    snprintf( line, sizeof(line), "[HMAP] section %s failed: %p from %p, 0x%zx bytes, errno %d; target %s source %s",
              what, addr, source, size, error, at, from );
    wine_nx_runtime_trace( line );
}

/* Shared section anchors are packed into reserved regions. */
extern void *horizon_native_window_start, *horizon_native_window_end;
static int horizon_query_region( void *context, unsigned long long addr, struct horizon_region *region );

#include "horizon_code_memory.h"

/* Everything a 32-bit program can address. */
#define WINE_NX_GUEST_LIMIT 0x100000000ull

#define HORIZON_ANCHOR_REGION ((size_t)32 * 1024 * 1024)
/* Regions shrink to fit the gaps a fragmented window has left (see
 * find_anchor_address_locked), so there can be many more than the 32 full ones
 * the window would hold. */
#define HORIZON_ANCHOR_REGIONS 256

static struct { char *start, *end, *cursor; } anchor_regions[HORIZON_ANCHOR_REGIONS];
static unsigned int anchor_region_count;
static char *anchor_region, *anchor_region_end;   /* the first, for the tests */

/* A free run of that size in one of the regions, starting where the last
 * anchor ended so a region full of them is not walked from the beginning
 * every time. */
static void *find_anchor_run_locked( size_t size )
{
    unsigned int i;

    for (i = 0; i < anchor_region_count; i++)
    {
        char *candidate = anchor_regions[i].cursor;
        int wrapped = 0;

        for (;;)
        {
            struct horizon_mapping *overlap;
            struct horizon_region region;

            if (candidate >= anchor_regions[i].end || size > (size_t)(anchor_regions[i].end - candidate))
            {
                if (wrapped++) break;
                candidate = anchor_regions[i].start;
                continue;
            }
            if (!(overlap = find_overlap_mapping( candidate, size )))
            {
                if (!horizon_query_region( NULL, (uintptr_t)candidate, &region ) ||
                    region.addr > (uintptr_t)candidate || !region.size || region.size > UINT64_MAX - region.addr ||
                    region.addr + region.size <= (uintptr_t)candidate) return NULL;
                if (!region.type && size <= region.addr + region.size - (uintptr_t)candidate)
                {
                    anchor_regions[i].cursor = candidate + size;
                    return candidate;
                }
                candidate = (char *)(uintptr_t)(region.addr + region.size);
                continue;
            }
            candidate = (char *)overlap->addr + overlap->size;
        }
    }
    return NULL;
}

/* A free run for a new region, found by walking this runtime's own mappings
 * and the kernel's map of the window it keeps for its own placements. libnx's
 * search picks at random and asks 512 times, and each ask walks every
 * reservation the process holds: with regions full, that search was 59% of
 * Most Wanted's main thread and its frame rate halved. */
/* An anchor region is this runtime's before anything is in it: anchors are
 * packed into it by find_anchor_run_locked, which looks only at the mapping
 * tree. Its free space reads as free to the kernel and to the tree alike, and
 * build 227 put a code arena there -- after which every section anchor in the
 * region failed with EEXIST, and The Sims 2 wrote through the NULL view it was
 * handed. */
static char *anchor_region_end_overlapping( const char *start, size_t size )
{
    unsigned int i;

    for (i = 0; i < anchor_region_count; i++)
        if (start < anchor_regions[i].end && anchor_regions[i].start < start + size) return anchor_regions[i].end;
    return NULL;
}

static void *find_free_run_locked( char *candidate, char *end, size_t size )
{
    struct horizon_region region;

    if (!candidate || !end) return NULL;
    while (candidate < end && size <= (size_t)(end - candidate))
    {
        struct horizon_mapping *overlap = find_overlap_mapping( candidate, size );
        char *region_end;

        if ((region_end = anchor_region_end_overlapping( candidate, size )))
        {
            candidate = region_end;
            continue;
        }
        if (overlap)
        {
            candidate = (char *)overlap->addr + overlap->size;
            continue;
        }
        if (horizon_range_unmapped( (unsigned long long)(uintptr_t)candidate, size,
                                    horizon_query_region, NULL ))
            return candidate;
        /* Past the block that is in the way, which is libnx's, not ours. */
        if (!horizon_query_region( NULL, (unsigned long long)(uintptr_t)candidate, &region ) ||
            region.addr + region.size <= (unsigned long long)(uintptr_t)candidate)
            return NULL;
        candidate = (char *)(uintptr_t)(region.addr + region.size);
    }
    return NULL;
}

static void *find_anchor_region_locked( size_t size )
{
    return find_free_run_locked( horizon_native_window_start, horizon_native_window_end, size );
}

static void *find_anchor_address_locked( size_t size )
{
    void *addr, *region;
    size_t region_size = max( HORIZON_ANCHOR_REGION, size );

    if ((addr = find_anchor_run_locked( size ))) return addr;
    /* Another region rather than one anchor at a time. */
    if (anchor_region_count == HORIZON_ANCHOR_REGIONS) return NULL;
    /* On a 4 GB address space the window is also where libnx puts every
     * native thread's stack, at random, and where the dynarec's code goes.
     * Guitar Hero III had 638 MB of window and 120 MB of anchors in 4 regions
     * when no 32 MB run was left anywhere, so a 2 MB texture view got no
     * anchor, DXVK no mapping, and the game a NULL it read through. A smaller
     * region in a gap that is left does as well: halve down to the anchor. */
    if (!(region = find_anchor_region_locked( region_size )) &&
        !(region = virtmemFindCodeMemory( region_size, 0x1000 )))
    {
        while (!region && region_size > size)
        {
            region_size = max( (region_size / 2) & ~(size_t)0xfff, size );
            region = find_anchor_region_locked( region_size );
        }
        if (!region) return NULL;
    }
    if (!virtmemAddReservation( region, region_size )) return NULL;
    horizon_trace( "[HMAP] anchor region %u: 0x%lx bytes at %p",
                   anchor_region_count + 1, (unsigned long)region_size, region );
    anchor_regions[anchor_region_count].start = region;
    anchor_regions[anchor_region_count].cursor = region;
    anchor_regions[anchor_region_count].end = (char *)region + region_size;
    if (!anchor_region_count++)
    {
        anchor_region = region;
        anchor_region_end = (char *)region + region_size;
    }
    return find_anchor_run_locked( size );
}

/* Code memory for the dynarec's arenas, placed in the same window and walked
 * the same way: what libnx's random probe could not find. Both aliases are
 * mapped while the window is locked, so the second walk sees the first one and
 * nothing else can take the range in between. */
/* Where a code arena may go. A program Wine runs here is 32-bit, so every
 * address it can name is below 4 GB: on a 36- or 39-bit address space the
 * range above that is the runtime's to use and no arena need cost the program
 * anything. Only when the whole address space is 4 GB do the two share, and
 * then the window is all a code mapping may use, since everything else below
 * 4 GB is reserved for the program. */
static void *find_code_run_locked( size_t size )
{
    void *space_start, *space_limit;

    horizon_get_address_space_limits( &space_start, &space_limit );
    if ((unsigned long long)(uintptr_t)space_limit > WINE_NX_GUEST_LIMIT)
        return find_free_run_locked( (char *)(uintptr_t)WINE_NX_GUEST_LIMIT, space_limit, size );
    return find_anchor_region_locked( size );
}

int wine_nx_code_memory_map( void *source, size_t size, struct wine_nx_code_memory *out, unsigned int *rc )
{
    Handle handle = INVALID_HANDLE;
    Result res;

    memset( out, 0, sizeof(*out) );
    *rc = 0;
    if (R_FAILED( (res = svcCreateCodeMemory( &handle, source, size )) ))
    {
        *rc = res;
        return 0;
    }
    pthread_mutex_lock( &mapping_mutex );
    virtmemLock();
    if ((out->rw = find_code_run_locked( size )))
    {
        if (R_FAILED( (res = svcControlCodeMemory( handle, CodeMapOperation_MapOwner,
                                                  out->rw, size, Perm_Rw )) ))
            out->rw = NULL;
        else
            out->rw_token = virtmemAddReservation( out->rw, size );
    }
    if (out->rw && (out->rx = find_code_run_locked( size )))
    {
        if (R_FAILED( (res = svcControlCodeMemory( handle, CodeMapOperation_MapSlave,
                                                  out->rx, size, Perm_Rx )) ))
            out->rx = NULL;
        else
            out->rx_token = virtmemAddReservation( out->rx, size );
    }
    virtmemUnlock();
    pthread_mutex_unlock( &mapping_mutex );

    if (out->rw && out->rx)
    {
        out->handle = handle;
        out->size = size;
        return 1;
    }
    *rc = res;  /* 0 when the window simply had no run that large */
    if (out->rw)
        svcControlCodeMemory( handle, CodeMapOperation_UnmapOwner, out->rw, size, 0 );
    virtmemLock();
    if (out->rw_token) virtmemRemoveReservation( out->rw_token );
    if (out->rx_token) virtmemRemoveReservation( out->rx_token );
    virtmemUnlock();
    svcCloseHandle( handle );
    memset( out, 0, sizeof(*out) );
    return 0;
}

void wine_nx_code_memory_unmap( struct wine_nx_code_memory *memory )
{
    if (!memory->handle) return;
    svcControlCodeMemory( memory->handle, CodeMapOperation_UnmapSlave,
                          memory->rx, memory->size, 0 );
    svcControlCodeMemory( memory->handle, CodeMapOperation_UnmapOwner,
                          memory->rw, memory->size, 0 );
    svcCloseHandle( memory->handle );
    virtmemLock();
    if (memory->rw_token) virtmemRemoveReservation( memory->rw_token );
    if (memory->rx_token) virtmemRemoveReservation( memory->rx_token );
    virtmemUnlock();
    memset( memory, 0, sizeof(*memory) );
}

/* The largest run the window still holds: what the next arena may ask for, and
 * in the log the difference between a window that is full and a kernel that
 * has no code memory object left. The kernel keeps one block per free run, so
 * each unmapped block is a whole run; only this runtime's own mappings, which
 * it may hold before the kernel does, still have to be taken off it. */
size_t wine_nx_native_window_free(void)
{
    char *candidate = horizon_native_window_start, *end = horizon_native_window_end;
    void *space_start, *space_limit;
    size_t largest = 0;

    horizon_get_address_space_limits( &space_start, &space_limit );
    if ((unsigned long long)(uintptr_t)space_limit > WINE_NX_GUEST_LIMIT)
    {
        /* Above the program's 4 GB, where an arena takes nothing from it. */
        candidate = (char *)(uintptr_t)WINE_NX_GUEST_LIMIT;
        end = space_limit;
    }
    if (!candidate || !end) return 0;
    pthread_mutex_lock( &mapping_mutex );
    virtmemLock();
    while (candidate < end)
    {
        struct horizon_mapping *overlap;
        struct horizon_region region;
        char *run_end, *region_end;
        unsigned int i;

        /* Taken: an anchor region, one of this runtime's mappings, or a block
         * the kernel has. Otherwise free until the first of those. */
        if ((region_end = anchor_region_end_overlapping( candidate, 1 )))
        {
            candidate = region_end;
            continue;
        }
        if (!horizon_query_region( NULL, (unsigned long long)(uintptr_t)candidate, &region )) break;
        run_end = (char *)(uintptr_t)(region.addr + region.size);
        if (run_end <= candidate) break;
        if (run_end > end) run_end = end;
        if (region.type != HORIZON_MEMTYPE_UNMAPPED)
        {
            candidate = run_end;
            continue;
        }
        if ((overlap = find_overlap_mapping( candidate, (size_t)(run_end - candidate) )))
        {
            if ((char *)overlap->addr <= candidate)
            {
                candidate = (char *)overlap->addr + overlap->size;
                continue;
            }
            run_end = overlap->addr;
        }
        for (i = 0; i < anchor_region_count; i++)
            if (anchor_regions[i].start > candidate && anchor_regions[i].start < run_end)
                run_end = anchor_regions[i].start;
        if ((size_t)(run_end - candidate) > largest) largest = (size_t)(run_end - candidate);
        candidate = run_end;
    }
    virtmemUnlock();
    pthread_mutex_unlock( &mapping_mutex );
    return largest;
}

struct horizon_native_code
{
    struct horizon_mapping *mapping;
    void *view;
};

void *horizon_reserve_native_code( size_t size, void **token )
{
    struct horizon_native_code *code;
    struct horizon_mapping *mapping;
    VirtmemReservation *reservation;
    void *start, *limit, *addr = NULL;

    *token = NULL;
    if (!(code = calloc( 1, sizeof(*code) ))) return NULL;
    pthread_mutex_lock( &mapping_mutex );
    virtmemLock();
    horizon_get_address_space_limits( &start, &limit );
    if ((uintptr_t)limit > 0x100000000ULL) addr = virtmemFindCodeMemory( size, 0x1000 );
    if (!addr) addr = find_anchor_region_locked( size );
    if (addr)
    {
        reservation = reserve_fixed_range_locked( addr, size );
        if (reservation)
        {
            if ((mapping = alloc_mapping( addr, size, NULL, 0, reservation, PROT_NONE )))
            {
                mapping->section_state = SECTION_NATIVE;
                list_add_mapping( mapping );
                code->mapping = mapping;
            }
            else remove_reservation_locked( reservation );
        }
        if (!code->mapping) addr = NULL;
    }
    virtmemUnlock();
    pthread_mutex_unlock( &mapping_mutex );

    /* Claim space through Wine before taking mapping_mutex (virtual -> mapping). */
    if (!addr && (uintptr_t)limit <= 0x100000000ULL &&
        (addr = virtual_alloc_horizon_native( size, &code->view )))
    {
        pthread_mutex_lock( &mapping_mutex );
        mapping = find_overlap_mapping( addr, size );
        if (mapping && mapping->addr == addr && mapping->size == size &&
            mapping->reservation && !mapping->backing && mapping->section_state == SECTION_NONE)
        {
            mapping->section_state = SECTION_NATIVE;
            code->mapping = mapping;
        }
        pthread_mutex_unlock( &mapping_mutex );
        if (!code->mapping)
        {
            virtual_free_horizon_native( code->view );
            addr = NULL;
        }
    }
    if (addr) *token = code;
    else free( code );
    return addr;
}

void horizon_release_native_code( void *token )
{
    struct horizon_native_code *code = token;
    struct horizon_mapping *mapping = code->mapping;

    pthread_mutex_lock( &mapping_mutex );
    if (code->view) mapping->section_state = SECTION_NONE;
    else
    {
        list_remove_mapping( mapping );
        remove_reservation( mapping->reservation );
        free_mapping( mapping );
    }
    pthread_mutex_unlock( &mapping_mutex );
    if (code->view) virtual_free_horizon_native( code->view );
    free( code );
}

static void *horizon_section_anchor( void *source, size_t size, void **token )
{
    VirtmemReservation *reservation = NULL;
    struct horizon_mapping *mapping;
    void *addr;

    virtmemLock();
    if (!(addr = find_anchor_address_locked( size )) &&
        (addr = virtmemFindCodeMemory( size, 0x1000 )))
        reservation = reserve_fixed_range_locked( addr, size );
    virtmemUnlock();
    if (!addr)
    {
        section_failure( "anchor address", addr, source, size, ENOMEM );
        errno = ENOMEM;
        return NULL;
    }
    if (!(mapping = alloc_mapping( addr, size, NULL, 0, reservation, PROT_READ | PROT_WRITE )))
    {
        if (reservation) remove_reservation( reservation );
        section_failure( "anchor slot", addr, source, size, ENOMEM );
        errno = ENOMEM;
        return NULL;
    }
    if (map_code_memory_range( addr, source, size, PROT_READ | PROT_WRITE, ENOMEM ))
    {
        const int saved_errno = errno;

        if (reservation) remove_reservation( reservation );
        free_mapping( mapping );
        section_failure( "anchor", addr, source, size, saved_errno );
        errno = saved_errno;
        return NULL;
    }
    mapping->section_state = SECTION_ANCHOR;
    mapping->anchor_source = source;
    list_add_mapping( mapping );
    section_anchors++;
    section_anchor_bytes += size;
    *token = mapping;
    return addr;
}

static int horizon_section_unanchor( void *addr, void *source, size_t size, void *token )
{
    struct horizon_mapping *mapping = token;

    if (unmap_code_memory_range( addr, source, size ))
    {
        section_failure( "unanchor", addr, source, size, errno );
        return -1;
    }
    list_remove_mapping( mapping );
    if (mapping->reservation) remove_reservation( mapping->reservation );
    free_mapping( mapping );
    section_anchors--;
    section_anchor_bytes -= size;
    return 0;
}

static int horizon_section_alias( void *dst, void *src, size_t size )
{
    Result rc = svcMapProcessMemory( dst, envGetOwnProcessHandle(), (u64)(ULONG_PTR)src, size );

    if (R_FAILED(rc))
    {
        horizon_trace( "[HMAP] section alias failed dst=%p src=%p size=0x%lx rc=0x%x",
                       dst, src, (unsigned long)size, rc );
        WARN( "svcMapProcessMemory(%p, %p, %zu) failed %#x.\n", dst, src, size, rc );
        section_failure( "alias", dst, src, size, (int)rc );
        errno = ENOMEM;
        return -1;
    }
    return 0;
}

static int horizon_section_unalias( void *dst, void *src, size_t size )
{
    Result rc = svcUnmapProcessMemory( dst, envGetOwnProcessHandle(), (u64)(ULONG_PTR)src, size );

    if (R_FAILED(rc))
    {
        horizon_trace( "[HMAP] section unalias failed dst=%p src=%p size=0x%lx rc=0x%x",
                       dst, src, (unsigned long)size, rc );
        WARN( "svcUnmapProcessMemory(%p, %p, %zu) failed %#x.\n", dst, src, size, rc );
        section_failure( "unalias", dst, src, size, (int)rc );
        errno = EINVAL;
        return -1;
    }
    return 0;
}

/* A range of a view of a section: its pages aliased from the section's
 * anchors, or a hole while it is PROT_NONE. Each range holds a reference to
 * the section, so views keep the memory after the section's handle and
 * descriptors are closed. The caller reserved the address, and counts an
 * aliased range as a user of its anchors. */
static struct horizon_mapping *alloc_section_range( void *addr, size_t size, struct horizon_memfile *section,
                                                    size_t offset, int prot, unsigned char state,
                                                    VirtmemReservation *reservation )
{
    struct horizon_mapping *mapping = alloc_mapping( addr, size, NULL, 0, reservation, prot );

    if (!mapping)
    {
        errno = ENOMEM;
        return NULL;
    }
    mapping->section = section;
    mapping->section_offset = offset;
    mapping->section_state = state;
    horizon_memfile_ref( section );
    return mapping;
}

/* Metadata only, once the range's pages are gone from its address and its
 * reservation is removed: an aliased range stops using its anchors. */
static void free_section_range( struct horizon_mapping *mapping )
{
    if (mapping->section_state == SECTION_ALIASED)
        horizon_memfile_use( mapping->section, mapping->section_offset, mapping->size, -1 );
    horizon_memfile_unref( mapping->section );
    free_mapping( mapping );
}

/* A piece of a range being split, reserved on its own. An aliased piece of an
 * aliased range uses the anchors its parent uses. */
static struct horizon_mapping *section_range_piece( struct horizon_mapping *parent, char *addr, size_t size,
                                                    unsigned char state, int prot, BOOL count_use )
{
    size_t offset = parent->section_offset + (addr - (char *)parent->addr);
    VirtmemReservation *reservation = reserve_fixed_range( addr, size );
    struct horizon_mapping *piece;

    if (!reservation) return NULL;
    if (!(piece = alloc_section_range( addr, size, parent->section, offset, prot, state, reservation )))
    {
        remove_reservation( reservation );
        return NULL;
    }
    if (count_use) horizon_memfile_use( piece->section, offset, size, 1 );
    return piece;
}

/* Gives [start, start + size) of a view range a new state: SECTION_ALIASED,
 * SECTION_HOLE, or SECTION_NONE to leave the address space. The kernel goes
 * first, so a refusal changes nothing; pieces count their use before the old
 * range stops counting, so no anchor a piece needs is removed in between. */
static int change_section_range( struct horizon_mapping *mapping, char *start, size_t size,
                                 unsigned char state, int prot )
{
    char *mapping_start = mapping->addr;
    char *mapping_end = mapping_start + mapping->size;
    char *end = start + size;
    struct horizon_memfile *section = mapping->section;
    const size_t offset = mapping->section_offset + (start - mapping_start);
    const BOOL aliased = mapping->section_state == SECTION_ALIASED;
    struct horizon_mapping *left = NULL, *middle = NULL, *right = NULL;
    int saved_errno;

    if (mapping->section_state == state) return 0;

    if (aliased)
    {
        if (horizon_memfile_alias( section, start, offset, size, 0 )) return -1;
    }
    else if (state == SECTION_ALIASED)
    {
        if (horizon_memfile_map( section, start, offset, size )) return -1;
    }

    list_remove_mapping( mapping );
    remove_reservation( mapping->reservation );
    if (mapping_start < start &&
        !(left = section_range_piece( mapping, mapping_start, start - mapping_start,
                                      mapping->section_state, mapping->prot, aliased )))
        goto failed;
    if (state != SECTION_NONE && !(middle = section_range_piece( mapping, start, size, state, prot, FALSE )))
        goto failed;
    if (end < mapping_end &&
        !(right = section_range_piece( mapping, end, mapping_end - end,
                                       mapping->section_state, mapping->prot, aliased )))
        goto failed;

    if (left) list_add_mapping( left );
    if (middle) list_add_mapping( middle );
    if (right) list_add_mapping( right );
    free_section_range( mapping );
    return 0;

failed:
    /* Out of mapping slots or reservations: put the range back as it was. */
    saved_errno = errno;
    if (left)
    {
        remove_reservation( left->reservation );
        free_section_range( left );
    }
    if (middle)
    {
        middle->section_state = SECTION_HOLE;  /* its use, if any, is undone below */
        remove_reservation( middle->reservation );
        free_section_range( middle );
    }
    if (aliased) horizon_memfile_alias( section, start, offset, size, 1 );
    else if (state == SECTION_ALIASED)
    {
        horizon_memfile_alias( section, start, offset, size, 0 );
        horizon_memfile_use( section, offset, size, -1 );
    }
    if (!(mapping->reservation = reserve_fixed_range( mapping_start, mapping_end - mapping_start )))
        WARN( "lost the reservation of a view of a section at %p-%p.\n", mapping_start, mapping_end );
    list_add_mapping( mapping );
    errno = saved_errno;
    return -1;
}

/* Horizon cannot change the protection of process memory mapped from other
 * pages, so an aliased range stays read-write; only PROT_NONE takes its pages
 * away, and anything else maps them back. */
static int protect_section_range( struct horizon_mapping *mapping, char *start, size_t size, int prot )
{
    static int reported;

    if (prot != PROT_NONE && prot != (PROT_READ | PROT_WRITE) && !reported)
    {
        reported = 1;
        wine_nx_runtime_trace( "[HMAP] views of sections with no file stay read-write: Horizon cannot "
                               "change the protection of memory mapped from other pages" );
    }
    return change_section_range( mapping, start, size, prot == PROT_NONE ? SECTION_HOLE : SECTION_ALIASED, prot );
}

static int unmap_range_locked( void *addr, size_t size )
{
    char *start = addr;
    char *end = start + size;
    struct horizon_mapping *mapping;

#ifdef WINE_NX_SWAP_POC
    struct horizon_swap_pin *pin;
    for (pin = swap_pins; pin; pin = pin->next)
        if (swap_overlaps( pin, (uintptr_t)addr, size )) { errno = EBUSY; return -1; }
    if (swap_unlock_locked( addr, size )) return -1;
#endif

#ifdef WINE_NX_KAIHEN_VM
    if (kaihen_guest_vm)
    {
        char *cursor = start;

        /* Test both edges before releasing anything. Each image may span
         * several logical mappings after non-executable protection changes. */
        while ((mapping = find_overlap_mapping( cursor, end - cursor )))
        {
            struct horizon_backing *backing = mapping->backing;
            char *image = backing ? backing->code_addr : NULL;

            if (backing && (image < start || image + backing->size > end))
            {
                horizon_trace( "[HMAP] kaiHEN cannot partially unmap image %p size=%#zx (requested %p size=%#zx)",
                               image, backing->size, addr, size );
                errno = ENOTSUP;
                return -1;
            }
            cursor = (char *)mapping->addr + mapping->size;
            if (cursor >= end) break;
        }
    }
#endif

    while ((mapping = find_overlap_mapping( start, end - start )))
    {
        char *mapping_start = mapping->addr;
        char *mapping_end = mapping_start + mapping->size;
        char *unmap_start = max( start, mapping_start );
        char *unmap_end = min( end, mapping_end );
        size_t unmap_size = unmap_end - unmap_start;

        if (mapping->section_state == SECTION_ANCHOR || mapping->section_state == SECTION_NATIVE)
        {
            errno = EBUSY;  /* pages views of a section are mapped from */
            return -1;
        }
        if (mapping->section)
        {
            if (change_section_range( mapping, unmap_start, unmap_size, SECTION_NONE, 0 )) return -1;
        }
        else if (mapping->reservation)
        {
            if (split_reservation_mapping( mapping, unmap_start, unmap_size )) return -1;
        }
#ifdef WINE_NX_KAIHEN_VM
        else if (kaihen_guest_vm)
        {
            struct horizon_backing *backing = mapping->backing;
            void *image = backing->code_addr;
            size_t image_size = backing->size;

            if (unmap_code_memory_range( image, backing->heap_addr, image_size )) return -1;
            while ((mapping = find_overlap_mapping( image, image_size )))
            {
                list_remove_mapping( mapping );
                release_backing( backing );
                free_mapping( mapping );
            }
        }
#endif
        else if (split_backing_mapping( mapping, unmap_start, unmap_size )) return -1;
#ifdef WINE_NX_SWAP_POC
        swap_index_update( &swap_index, (uintptr_t)unmap_start, unmap_size, 0 );
        swap_index_update( &swap_fault_index, (uintptr_t)unmap_start, unmap_size, 0 );
#endif
    }

    return 0;
}

#ifdef WINE_NX_KAIHEN_VM
/* Small Wine heaps may trim both ends of a run. Keep independent release
 * units while slots are plentiful. Above the watermark, leave 2048 of
 * kaiHEN's 3584 slots for further heap growth, modules and code arenas.
 * Sample once per request so crossing the watermark cannot split a run
 * using two different policies. Never merge existing live mappings. */
static BOOL kaihen_heap_pressure(void)
{
    unsigned released = __atomic_load_n( &wine_nx_health_unmaps, __ATOMIC_RELAXED );
    unsigned mapped = __atomic_load_n( &wine_nx_health_maps, __ATOMIC_RELAXED );
    if (mapped < released) return FALSE;
#ifndef WINE_NX_SWAP_POC
    /* A large population of pooled views hides heap growth from the
     * image count. Leave another 512 slots for late asset allocations
     * only during such bursts. Small trimmable heaps retain the old rule. */
    if (mapped - released >= 1024 && horizon_many_small_views()) return TRUE;
#endif
    return mapped - released >= 1536;
}

BOOL horizon_small_view_pressure(void)
{
    /* Unconstrained private views have independent Wine release metadata.
     * Pool them before the loader burst consumes the image budget, without
     * moving the threshold for heaps which trim mappings at both ends. */
    unsigned released = __atomic_load_n( &wine_nx_health_unmaps, __ATOMIC_RELAXED );
    unsigned mapped = __atomic_load_n( &wine_nx_health_maps, __ATOMIC_RELAXED );
    return kaihen_guest_vm && mapped >= released && mapped - released >= 192;
}

/* Only consume untouched bytes of the loader's anonymous reservation.
 * A failed replacement leaves the original reservation available. */
BOOL horizon_back_image_data( void *addr, size_t size )
{
    BOOL ok = FALSE;
    struct horizon_mapping *m;
    pthread_mutex_lock( &mapping_mutex );
    m = find_overlap_mapping( addr, size );
    if (m && m->reservation && !m->file && !m->section && m->prot == PROT_NONE &&
        (uintptr_t)addr >= (uintptr_t)m->addr && size <= m->size &&
        (uintptr_t)addr - (uintptr_t)m->addr <= m->size - size &&
        !replace_reservation_mapping( m, addr, size, PROT_READ | PROT_WRITE, TRUE )) ok = TRUE;
    pthread_mutex_unlock( &mapping_mutex );
    return ok;
}

static BOOL back_reserved_tail( void *addr, size_t size, size_t span )
{
    BOOL ok = FALSE;
    struct horizon_mapping *m;
    if (!span || span > size) return FALSE;
    pthread_mutex_lock( &mapping_mutex );
    m = find_overlap_mapping( addr, size );
    if (m && m->addr == addr && m->size == size && m->reservation &&
        !m->file && m->prot == PROT_NONE && !m->section &&
        !replace_reservation_mapping( m, (char *)addr + (size - span), span, PROT_NONE, TRUE )) ok = TRUE;
    pthread_mutex_unlock( &mapping_mutex );
    return ok;
}

BOOL horizon_back_small_views( void *addr, size_t size )
{
    return back_reserved_tail( addr, size, size );
}

/* A WoW64 heap often advances a large reservation by one 64 KiB unit
 * per NtAllocateVirtualMemory. Below 2 GiB the generic mapper keeps those
 * units independent for trimmable heaps. Here Wine knows the view bounds
 * and has observed a preceding commit. Back only untouched interior units,
 * without changing their protections or crossing a hole in the reservation. */
void horizon_prepare_guest_commit( void *addr, size_t remaining )
{
    const size_t unit = HORIZON_COMMIT_CHUNK;
    struct horizon_mapping *m;
    size_t available, span;
    if (!kaihen_guest_vm || !horizon_small_view_pressure() || ((uintptr_t)addr & (unit - 1)) ||
        remaining < 3 * unit || (uintptr_t)addr >= 0x80000000ULL ||
        remaining > 0x80000000ULL - (uintptr_t)addr) return;

    pthread_mutex_lock( &mapping_mutex );
    m = find_overlap_mapping( addr, unit );
    if (m && m->reservation && !m->file && !m->section && m->prot == PROT_NONE &&
        m->addr == addr)
    {
        /* Preserve the final granule for a tail trim. A speculative
         * allocation failure leaves the normal one-unit commit intact. */
        available = min( m->size, remaining - unit );
        span = min( available / unit, (size_t)8 ) * unit;
        if (span >= 2 * unit && !replace_reservation_mapping( m, addr, span, PROT_NONE, TRUE ))
            ++wow64_commit_groups;
    }
    pthread_mutex_unlock( &mapping_mutex );
}

/* Wine releases a thread stack as a unit. Back just the granules touched
 * by the initial commit, leaving all pages inaccessible until set_vprot.
 * The stack's growth region and guard remain under Wine's control. */
BOOL horizon_back_guarded_stack( void *addr, size_t size, size_t commit )
{
    const size_t mask = HORIZON_COMMIT_CHUNK - 1;
    if (!kaihen_guest_vm || !commit || commit > 0x100000 || commit > size ||
        (((uintptr_t)addr | size) & mask)) return FALSE;
    return back_reserved_tail( addr, size, (commit + mask) & ~mask );
}

static BOOL kaihen_split_data( size_t size, int prot, BOOL first, BOOL private_data, uintptr_t base, BOOL group )
{
    if (!kaihen_guest_vm || (prot & PROT_EXEC) || size <= HORIZON_COMMIT_CHUNK) return FALSE;
    /* Some heaps trim both ends of a multi-unit allocation. Keep these
     * units individually releasable. Never replace a live neighbour. */
    if (!group && private_data && size <= 0x200000 &&
        base >= 0x80000000ULL && base <= 0x100000000ULL - size) return TRUE;
    if (group && private_data && prot == (PROT_READ | PROT_WRITE))
    {
        if (base >= 0x80000000ULL &&
            base < 0x100000000ULL && size <= 0x100000000ULL - base &&
            !((base | size) & (HORIZON_COMMIT_CHUNK - 1))) return FALSE;
        return first;
    }
    return first || size <= 4 * HORIZON_COMMIT_CHUNK;
}
#endif

static BOOL chunk_anonymous_mapping( size_t size, int prot )
{
#ifdef WINE_NX_KAIHEN_VM
    if (kaihen_split_data( size, prot, TRUE, TRUE, 0, FALSE )) return TRUE;
#else
    (void)prot;
#endif
    return size > HORIZON_POOL_ARENA;
}

static int map_anonymous_chunks( void *addr, size_t size, int prot, int flags, int map_errno,
                                 BOOL exact_view )
{
    const size_t min_chunk = (prot & PROT_EXEC) ? HORIZON_POOL_ARENA : HORIZON_ANON_RETRY_MIN;
    size_t max_chunk = HORIZON_POOL_ARENA * 8;
    char *cursor = addr;
    char *end = cursor + size;

#ifdef WINE_NX_SWAP_POC
    if (horizon_swap_enabled() && (flags & MAP_PRIVATE) && !(prot & PROT_EXEC))
        max_chunk = HORIZON_POOL_ARENA;
#endif
#ifdef WINE_NX_KAIHEN_VM
    BOOL group = kaihen_guest_vm && kaihen_heap_pressure();
    unsigned int successes = 0;
    size_t previous = 0;
    /* Wine's free-area search already chose the aligned final address.
     * A 16 MiB top-down buffer used to consume an extra image for its first
     * 64 KiB, then split the odd-sized remainder again under pressure.
     * Keep the release boundaries for small heaps and padded allocations. */
    BOOL high_exact = group && (flags & MAP_FIXED_NOREPLACE) && (flags & MAP_PRIVATE) &&
        prot == (PROT_READ | PROT_WRITE) && (uintptr_t)addr >= 0x100000000ULL &&
        size >= HORIZON_POOL_ARENA && !(((uintptr_t)addr | size) & (HORIZON_COMMIT_CHUNK - 1));
    if (high_exact) exact_view = TRUE;
#else
    (void)exact_view;
#endif
    while (cursor < end)
    {
        size_t chunk = min( (size_t)(end - cursor), max_chunk );
#ifdef WINE_NX_KAIHEN_VM
        if (!exact_view && kaihen_split_data( size, prot, cursor == addr, flags & MAP_PRIVATE, (uintptr_t)addr, group ))
        {
            size_t boundary = HORIZON_COMMIT_CHUNK - ((uintptr_t)cursor & (HORIZON_COMMIT_CHUNK - 1));
            chunk = min( chunk, boundary );
        }
#endif

        while (map_backing_at( cursor, chunk, prot, -1, 0, flags, map_errno ))
        {
            int saved_errno = errno;

            if (saved_errno == ENOMEM && chunk > min_chunk)
            {
                /* Data mappings can use fragments smaller than a pool arena.
                 * Avoid repeating failed large allocations in this range. */
                max_chunk = chunk = max( min_chunk, (chunk / 2) & ~(HORIZON_POOL_PAGE - 1) );
#ifdef WINE_NX_KAIHEN_VM
                successes = 0;
#endif
                continue;
            }
            if (cursor != addr && unmap_range_locked( addr, cursor - (char *)addr ))
                horizon_trace( "[HMAP] could not roll back chunked mapping addr=%p size=0x%lx errno=%d",
                               addr, (unsigned long)(cursor - (char *)addr), errno );
            errno = saved_errno;
            return -1;
        }
        cursor += chunk;
#ifdef WINE_NX_KAIHEN_VM
        if (previous && chunk > previous) ++anon_regrows;
        previous = 0;
        /* A transient hole must not pin the whole view to 32 KiB images.
         * As for reservation commits, probe only after four full chunks.
         * Doubling a failed probe's half restores the previous size on
         * the next ENOMEM. Never retry a refused image slot. */
        if (group && exact_view && chunk == max_chunk && max_chunk < HORIZON_POOL_ARENA &&
            (size_t)(end - cursor) >= 2 * max_chunk && ++successes == 4)
        {
            previous = max_chunk;
            max_chunk *= 2;
            successes = 0;
        }
#endif
    }
#ifdef WINE_NX_KAIHEN_VM
    if (high_exact) ++high_exact_views;
#endif
    return 0;
}

static int map_anonymous_backings( void *addr, size_t size, int prot, int flags, int map_errno )
{
    return map_anonymous_chunks( addr, size, prot, flags, map_errno, FALSE );
}

#if defined(WINE_NX_KAIHEN_VM) && !defined(WINE_NX_SWAP_POC)
/* Wine normally maps an extra alignment unit and trims both ends. kaiHEN
 * cannot unmap part of an image. Align within an unused VA gap instead,
 * while holding the native allocator lock, and back only the final view.
 * No leading image is needed. ENOMEM can still split the exact range. */
void *horizon_alloc_aligned_data( size_t size, uintptr_t limit )
{
    const uintptr_t mask = HORIZON_COMMIT_CHUNK - 1;
    VirtmemReservation *transition = NULL;
    void *gap, *addr = MAP_FAILED;
    int error = ENOMEM;
    if (!size || size > limit || size > SIZE_MAX - HORIZON_COMMIT_CHUNK || (size & (HORIZON_POOL_PAGE - 1)))
    {
        errno = ENOMEM;
        return MAP_FAILED;
    }
    pthread_mutex_lock( &mapping_mutex );
    virtmemLock();
    gap = virtmemFindCodeMemory( size + HORIZON_COMMIT_CHUNK, HORIZON_POOL_PAGE );
    if (gap && (uintptr_t)gap <= UINTPTR_MAX - mask)
    {
        uintptr_t aligned = ((uintptr_t)gap + mask) & ~mask;
        if (aligned <= limit - size)
        {
            addr = (void *)aligned;
            transition = reserve_fixed_range_locked( addr, size );
        }
    }
    virtmemUnlock();
    if (transition)
    {
        int failed = map_anonymous_chunks( addr, size, PROT_READ | PROT_WRITE,
                                           MAP_PRIVATE | MAP_ANON, ENOMEM, TRUE );
        error = errno;
        remove_reservation( transition );
        if (failed) addr = MAP_FAILED;
    }
    else addr = MAP_FAILED;
    pthread_mutex_unlock( &mapping_mutex );
    if (addr == MAP_FAILED) errno = error;
    return addr;
}
#endif

static int protect_range_locked( void *addr, size_t size, int prot )
{
#ifdef WINE_NX_KAIHEN_VM
    BOOL group = kaihen_guest_vm && kaihen_heap_pressure();
    char *split_end = addr, *partial_end = addr;
    size_t split_limit = 0;
    unsigned split_successes = 0;
#endif
    char *start = addr;
    char *end = start + size;
    struct horizon_mapping *mapping;

    while (start < end)
    {
        char *mapping_start;
        char *mapping_end;
        char *protect_end;
        size_t protect_size;

        mapping = find_overlap_mapping( start, end - start );
        if (!mapping || mapping->addr > (void *)start)
        {
            errno = ENOMEM;
            return -1;
        }

        mapping_start = mapping->addr;
        mapping_end = mapping_start + mapping->size;
        protect_end = min( end, mapping_end );
        protect_size = protect_end - start;

        if (mapping->section_state == SECTION_ANCHOR || mapping->section_state == SECTION_NATIVE)
        {
            errno = ENOMEM;
            return -1;
        }
        if (mapping->section)
        {
            if (protect_section_range( mapping, start, protect_size, prot )) return -1;
        }
        else if (mapping->reservation)
        {
#ifdef WINE_NX_SWAP_POC
            if (mapping->swap_managed && !mapping->swap_excluded && !(prot & PROT_EXEC) &&
                protect_size >= HORIZON_POOL_ARENA)
            {
                if (protect_reservation_mapping( mapping, start, protect_size, prot )) return -1;
                start = protect_end;
                continue;
            }
#endif
            if (mapping->prot != PROT_NONE)
            {
                if (mapping->prot != prot &&
                    protect_reservation_mapping( mapping, start, protect_size, prot ))
                    return -1;
            }
            else if (prot != PROT_NONE)
            {
                /* Commit a whole chunk of the reservation at once. Each
                 * mapped range costs kernel memory blocks, and Horizon has
                 * 20000 for every application together
                 * (ApplicationMemoryBlockSlabHeapSize); Fallout New Vegas
                 * commits its heap a page at a time, so a mapping a page ran
                 * svcMapProcessCodeMemory out of them (ResultOutOfResource),
                 * after which every commit failed and the program retried for
                 * ever on one core. The chunk is mapped inaccessible, so pages
                 * the program has not committed still fault, and committing
                 * any of them -- now or later -- is a permission change on
                 * memory that is already mapped. */
                char *chunk_start = (char *)((uintptr_t)start & ~(uintptr_t)(HORIZON_COMMIT_CHUNK - 1));
                char *chunk_end = (char *)(((uintptr_t)protect_end + HORIZON_COMMIT_CHUNK - 1) &
                                           ~(uintptr_t)(HORIZON_COMMIT_CHUNK - 1));

                if (chunk_start < mapping_start) chunk_start = mapping_start;
                if (chunk_end > mapping_end || chunk_end < protect_end) chunk_end = mapping_end;
#ifdef WINE_NX_KAIHEN_VM
                /* Preserve the original granule, including a short remainder
                 * after a fragmented commit. A speculative extension must
                 * never make the caller require a larger allocation. */
                char *first_end = min( chunk_end, (char *)(((uintptr_t)start &
                    ~(uintptr_t)(HORIZON_COMMIT_CHUNK - 1)) + HORIZON_COMMIT_CHUNK) );
                /* Large private commits can begin a few pages into a granule.
                 * Keep that inaccessible prefix in the same image when the
                 * request ends on a granule boundary. Only the requested
                 * pages receive access below. Limit speculative grouping to 16 MiB. */
                BOOL grouped_prefix = group && !mapping->file && prot == (PROT_READ | PROT_WRITE) &&
                    (uintptr_t)chunk_start >= 0x100000000ULL && start > chunk_start &&
                    !((uintptr_t)chunk_start & (HORIZON_COMMIT_CHUNK - 1)) &&
                    protect_end == chunk_end && !((uintptr_t)chunk_end & (HORIZON_COMMIT_CHUNK - 1)) &&
                    chunk_end - chunk_start > 0x200000 && chunk_end - chunk_start <= 0x1000000;
                /* Large binned heaps commit small runs in large reservations.
                 * Each backing uses one of 3584 kaiHEN images. Extend only
                 * forward within this reservation. The unused tail stays
                 * inaccessible until the guest commits it. Leave ordinary
                 * heaps, file views and executable mappings at their original
                 * boundaries so they can be released independently. */
                if (start < partial_end)
                {
                    /* Finish a split granule before trying the aligned tail.
                     * Otherwise every second half could retry the entire
                     * remaining multi-MiB span on a fragmented heap. */
                    chunk_end = min( chunk_end, partial_end );
                    protect_end = min( protect_end, chunk_end );
                    protect_size = protect_end - start;
                }
                else if (group && !mapping->file &&
                    (uintptr_t)mapping_start >= 0x100000000ULL && mapping->size >= 0x1000000 &&
                    prot == (PROT_READ | PROT_WRITE) && chunk_end - chunk_start <= 0x200000)
                {
                    size_t span = min( (size_t)(mapping_end - chunk_start), (size_t)0x200000 );
                    chunk_end = chunk_start + span;
                }
                /* A large reservation shrinks as it is committed. Below
                 * 16 MiB, keep grouping aligned full-unit commits in the
                 * same reservation, including its final short run. Do not
                 * extend partial pages, guard transitions or file views. */
                else if (group && !mapping->file && prot == (PROT_READ | PROT_WRITE) &&
                         (uintptr_t)mapping_start >= 0x100000000ULL &&
                         start == chunk_start && protect_size == HORIZON_COMMIT_CHUNK &&
                         !((uintptr_t)start & (HORIZON_COMMIT_CHUNK - 1)) &&
                         (size_t)(mapping_end - start) >= 2 * HORIZON_COMMIT_CHUNK)
                {
                    static unsigned int high_groups;
                    size_t units = min( (size_t)(mapping_end - start) / HORIZON_COMMIT_CHUNK, (size_t)8 );
                    chunk_end = start + units * HORIZON_COMMIT_CHUNK;
                    if (!(high_groups++ % 32))
                        horizon_trace( "[HMAP] high heap groups=%u start=%p units=%lu", high_groups, start,
                                       (unsigned long)units );
                }
                /* Round transitions also grow heaps below 4 GiB a page at
                 * a time. Back four adjacent units together only when all
                 * four are still part of this one anonymous reservation.
                 * Keep larger explicit commits and ordinary Wine heaps on
                 * their existing release boundaries. */
                else if (group && !mapping->file &&
                         prot == (PROT_READ | PROT_WRITE) &&
                         (uintptr_t)chunk_start >= 0x80000000ULL &&
                         (uintptr_t)chunk_start <= 0x100000000ULL - 4 * HORIZON_COMMIT_CHUNK &&
                         !((uintptr_t)chunk_start & (HORIZON_COMMIT_CHUNK - 1)) &&
                         chunk_end - chunk_start == HORIZON_COMMIT_CHUNK &&
                         (size_t)(mapping_end - chunk_start) >= 4 * HORIZON_COMMIT_CHUNK)
                {
                    static unsigned int low_groups;
                    chunk_end = chunk_start + 4 * HORIZON_COMMIT_CHUNK;
                    if (!(low_groups++ % 128))
                        horizon_trace( "[HMAP] low heap groups=%u start=%p", low_groups, chunk_start );
                }
                else if (!grouped_prefix && !mapping->file && kaihen_split_data( chunk_end - chunk_start, prot, start == addr, TRUE, (uintptr_t)chunk_start, group ))
                {
                    chunk_end = (char *)(((uintptr_t)start & ~(uintptr_t)(HORIZON_COMMIT_CHUNK - 1)) +
                                        HORIZON_COMMIT_CHUNK);
                    protect_end = min( protect_end, chunk_end );
                    protect_size = protect_end - start;
                }
#endif
#ifdef WINE_NX_SWAP_POC
                if (mapping->swap_managed && !mapping->swap_excluded && !(prot & PROT_EXEC) &&
                    (size_t)(chunk_end - chunk_start) > HORIZON_POOL_ARENA)
                {
                    chunk_end = chunk_start + HORIZON_POOL_ARENA;
                    protect_end = min( protect_end, chunk_end );
                    protect_size = protect_end - start;
                }
#endif

                horizon_trace( "[HMAP] commit reservation=%p/0x%lx range=%p/0x%lx chunk=%p/0x%lx prot=0x%x",
                               mapping->addr, (unsigned long)mapping->size, start,
                               (unsigned long)protect_size, chunk_start,
                               (unsigned long)(chunk_end - chunk_start), prot );
#ifdef WINE_NX_KAIHEN_VM
                /* A fragmented heap can back the guest's contiguous range in
                 * smaller images. Keep the successful limit local to this run
                 * of aligned private data, avoiding repeated cache eviction. */
                BOOL split_data = kaihen_guest_vm && !mapping->file && prot == (PROT_READ | PROT_WRITE) &&
                    start == chunk_start && protect_end == chunk_end &&
                    !((uintptr_t)start & (HORIZON_COMMIT_CHUNK - 1)) &&
                    !((uintptr_t)chunk_end & (HORIZON_COMMIT_CHUNK - 1));
                if (split_data && start < split_end && (size_t)(chunk_end - start) > split_limit)
                {
                    chunk_end = protect_end = start + split_limit;
                    protect_size = split_limit;
                }
#endif
                int failed = replace_reservation_mapping( mapping, chunk_start, chunk_end - chunk_start,
                                                          PROT_NONE, TRUE );
#ifdef WINE_NX_KAIHEN_VM
                /* A failed replacement retains the original reservation.
                 * Retry only for physical allocation pressure. Shrinking
                 * cannot recover a full image table (ENOSPC). */
                while (failed && errno == ENOMEM && split_data && protect_size > HORIZON_COMMIT_CHUNK)
                {
                    size_t units = protect_size / HORIZON_COMMIT_CHUNK;
                    split_successes = 0;
                    if (protect_end > split_end) split_end = protect_end;
                    split_limit = min( units / 2 * HORIZON_COMMIT_CHUNK, HORIZON_POOL_ARENA );
                    protect_size = split_limit;
                    protect_end = start + protect_size;
                    failed = replace_reservation_mapping( mapping, start, protect_size, PROT_NONE, TRUE );
                    if (!failed)
                        horizon_trace( "[HMAP] fragmented commit start=%p chunk=%#lx end=%p",
                                       start, (unsigned long)protect_size, split_end );
                }
                /* A single tight hole must not force a multi-MiB commit
                 * into hundreds of 64 KiB images. Probe larger chunks again
                 * after a short run of successes, within this same span. */
                if (!failed && split_data && protect_end < split_end &&
                    split_limit < HORIZON_POOL_ARENA && ++split_successes == 4)
                {
                    split_limit = min( split_limit * 2, HORIZON_POOL_ARENA );
                    split_successes = 0;
                }
                if (failed && errno == ENOMEM && group && !mapping->file &&
                    prot == (PROT_READ | PROT_WRITE))
                {
                    /* The prefix of a large commit and both kinds of
                     * speculative heap groups can all fail independently.
                     * Fall back to the current granule, then just the half
                     * containing start. As in map_anonymous_chunks, avoid
                     * exhausting the image table with page-sized retries. */
                    if (!split_data && chunk_end > first_end)
                    {
                        protect_end = min( protect_end, first_end );
                        protect_size = protect_end - start;
                        failed = replace_reservation_mapping( mapping, chunk_start,
                                                             first_end - chunk_start, PROT_NONE, TRUE );
                    }
                    if (failed && errno == ENOMEM && (size_t)(first_end - chunk_start) > HORIZON_ANON_RETRY_MIN)
                    {
                        char *half = (char *)((uintptr_t)start & ~(uintptr_t)(HORIZON_ANON_RETRY_MIN - 1));
                        char *stop = min( first_end, half + HORIZON_ANON_RETRY_MIN );
                        half = max( half, chunk_start );
                        protect_end = min( protect_end, stop );
                        protect_size = protect_end - start;
                        failed = replace_reservation_mapping( mapping, half, stop - half, PROT_NONE, TRUE );
                        if (!failed)
                        {
                            partial_end = first_end;
                            ++half_commits;
                        }
                    }
                }
#endif
                if (failed)
                {
                    horizon_trace( "[HMAP] commit reservation failed range=%p/0x%lx prot=%#x errno=%d",
                                   start, (unsigned long)protect_size, prot, errno );
                    return -1;
                }
                /* The chunk is mapped now, so this takes the branch below. */
                if (protect_range_locked( start, protect_size, prot )) return -1;
            }
        }
        else
        {
#ifdef WINE_NX_SWAP_POC
            if (mapping->backing->swap.detached)
            {
                if (prot == PROT_NONE)
                {
                    if (!(mapping = split_backing_mapping_metadata( mapping, start, protect_size ))) return -1;
                    mapping->prot = PROT_NONE;
                    start = protect_end;
                    continue;
                }
                if (swap_restore_locked( mapping->backing )) return -1;
            }
            if (prot & PROT_EXEC) mapping->backing->swap_excluded = 1;
#endif
#ifdef WINE_NX_KAIHEN_VM
            /* A repeated protection request must not split an intact image.
             * A later executable transition can only remap the whole image.
             * Keep walking in case the next mapping actually needs a change. */
            if (kaihen_guest_vm && mapping->prot == get_effective_horizon_prot( prot ))
            {
                start = protect_end;
                continue;
            }
#endif
            if (!(mapping = split_backing_mapping_metadata( mapping, start, protect_size ))) return -1;
            if (protect_code_mapping( mapping, prot )) return -1;
        }

        start = protect_end;
    }

    return 0;
}

/* horizon_region_query over svcQueryMemory. No locks and no tracing: it runs under virtmemLock. */
static int horizon_query_region( void *context, unsigned long long addr, struct horizon_region *region )
{
    MemoryInfo info;
    u32 page_info;

    (void)context;
    if (R_FAILED( svcQueryMemory( &info, &page_info, addr ) )) return 0;
    region->addr = info.addr;
    region->size = info.size;
    region->type = info.type;
    return 1;
}

static int add_reservation_mapping_locked( void *start, size_t size )
{
    VirtmemReservation *reservation;
    struct horizon_mapping *mapping;

    /* A free kernel block can still lie below the permitted mapping region.
     * Reject it at reserve time, before the game builds a heap there. */
    void *region_start, *region_limit;
    horizon_get_address_space_limits( &region_start, &region_limit );
    if ((uintptr_t)start < (uintptr_t)region_start ||
        (uintptr_t)start >= (uintptr_t)region_limit ||
        size > (uintptr_t)region_limit - (uintptr_t)start)
    {
        errno = EINVAL;
        return -1;
    }

    /* see horizon_kernel_regions: this would claim pages the kernel gave away */
    if (horizon_overlaps_kernel_region( start, size ))
    {
        errno = EEXIST;
        return -1;
    }
    /* And what libnx mapped outside Wine's views - thread stacks, JIT code - which
     * a 32-bit address space puts in the same low gigabyte (horizon_free_range.h).
     * virtmemLock is held, so no libnx thread can map a stack in the meantime. */
    if (!horizon_range_unmapped( (unsigned long long)(uintptr_t)start, size, horizon_query_region, NULL ))
    {
        errno = EEXIST;
        return -1;
    }
    reservation = reserve_fixed_range_locked( start, size );
    if (!reservation) return -1;
    if (!(mapping = alloc_mapping( start, size, NULL, 0, reservation, PROT_NONE )))
    {
        remove_reservation_locked( reservation );
        errno = ENOMEM;
        return -1;
    }
    list_add_mapping( mapping );
    return 0;
}

#define HORIZON_LAZY_MAPPING_MIN   ((size_t)256 * 1024 * 1024)
#define HORIZON_LAZY_MAPPING_CHUNK HORIZON_POOL_ARENA

static __thread BOOL eager_anonymous_mappings;

BOOL horizon_set_eager_anonymous_mappings( BOOL enabled )
{
    BOOL previous = eager_anonymous_mappings;

    eager_anonymous_mappings = enabled;
    return previous;
}

static int add_lazy_mapping_locked( void *start, size_t size, int prot )
{
    struct horizon_mapping *mapping;

    if (add_reservation_mapping_locked( start, size )) return -1;
    mapping = find_overlap_mapping( start, size );
    mapping->prot = prot;
    return 0;
}

/* Views of files read on demand. Horizon has no page cache, so a view of a file
 * is a copy, and the copy was read from the card whole when the view was made.
 * Ragnarok Online clients map their GRF archives -- gigabytes, mostly textures
 * a session never draws -- through views of several megabytes each and read a
 * few kilobytes out of each one: the card gave eleven gigabytes for the 29 MB
 * the client read through ReadFile, and that was two and a half minutes of a
 * four-and-a-half-minute start. A view read on demand is a reservation, as
 * large anonymous mappings are (add_lazy_mapping_locked), that remembers its
 * file; the first touch of a chunk reads that chunk alone into a private copy.
 *
 * Only views nothing can write through, of a real file, and large enough to be
 * worth it: a write would have to reach the file, and a small view is read
 * about as fast whole. The runtime turns it on per program
 * (wine_nx_lazy_file_views), since a program that hands a view's address to a
 * system call, which reads it without faulting, would see pages not read yet. */
int wine_nx_lazy_file_views;
#define HORIZON_LAZY_FILE_VIEW_MIN   ((size_t)1024 * 1024)
#define HORIZON_LAZY_FILE_VIEW_CHUNK ((size_t)512 * 1024)
unsigned int horizon_lazy_file_views, horizon_lazy_file_chunks;

static BOOL horizon_lazy_file_view_wanted( int fd, size_t size, int prot )
{
    return wine_nx_lazy_file_views && fd != -1 && size >= HORIZON_LAZY_FILE_VIEW_MIN &&
           !(prot & (PROT_WRITE | PROT_EXEC)) && (prot & PROT_READ) && !horizon_memfile_from_fd( fd );
}

static int add_lazy_file_mapping_locked( void *start, size_t size, int prot, int fd, off_t offset )
{
    struct horizon_file_source *source;
    struct horizon_mapping *mapping;

    if (!(source = malloc( sizeof(*source) )))
    {
        errno = ENOMEM;
        return -1;
    }
    if ((source->fd = dup( fd )) == -1)
    {
        int saved_errno = errno;

        free( source );
        errno = saved_errno;
        return -1;
    }
    source->refs = 1;
    if (add_reservation_mapping_locked( start, size ))
    {
        int saved_errno = errno;

        file_source_release( source );
        errno = saved_errno;
        return -1;
    }
    mapping = find_overlap_mapping( start, size );
    mapping->prot = prot;
    mapping->file = source;
    mapping->file_offset = offset;
    horizon_lazy_file_views++;
    return 0;
}

static int add_lazy_file_mapping( void *start, size_t size, int prot, int fd, off_t offset )
{
    int ret;

    virtmemLock();
    ret = add_lazy_file_mapping_locked( start, size, prot, fd, offset );
    virtmemUnlock();
    return ret;
}

/* The parts of a buffer the program hands to a write that lie in views read on
 * demand, touched before the write takes a lock or passes the buffer to a
 * Horizon service. Such a view comes in on its first touch, and that reads the
 * card through the SD cache: touched under the cache's own lock, as a buffered
 * write copies it, the read waits for that lock forever; passed to the FS or
 * socket service, which does not fault, the write fails. Only those parts: the
 * rest of a bad buffer is the write's to refuse. Found under mapping_mutex and
 * touched after it, since the fault takes it. */
void horizon_touch_buffer( const void *buffer, size_t size )
{
    struct { const volatile char *start, *end; } ranges[8];
    char *cursor = (char *)buffer, *end = cursor + size;
    struct horizon_mapping *mapping;
    unsigned int count = 0, i;

    if (!wine_nx_lazy_file_views || !buffer || !size || end < cursor) return;
    pthread_mutex_lock( &mapping_mutex );
    while (cursor < end && count < ARRAY_SIZE(ranges) && (mapping = find_overlap_mapping( cursor, end - cursor )))
    {
        char *mapping_end = (char *)mapping->addr + mapping->size;

        if (mapping->file && mapping->reservation)
        {
            ranges[count].start = max( cursor, (char *)mapping->addr );
            ranges[count].end = min( end, mapping_end );
            count++;
        }
        cursor = mapping_end;
    }
    pthread_mutex_unlock( &mapping_mutex );
    for (i = 0; i < count; i++)
    {
        const volatile char *byte;

        for (byte = ranges[i].start; byte < ranges[i].end; byte += 0x1000) (void)*byte;
        (void)ranges[i].end[-1];
    }
}

#ifdef WINE_NX_SWAP_POC
static int swap_resident_locked( const void *addr, size_t size )
{
    char *cursor = (char *)addr, *end = cursor + size;
    struct horizon_mapping *mapping;
    while (cursor < end && (mapping = find_overlap_mapping( cursor, end - cursor )))
    {
        char *next = (char *)mapping->addr + mapping->size;
        if (mapping->backing && swap_restore_locked( mapping->backing )) return -1;
        if (mapping->reservation && mapping->swap_managed && mapping->prot != PROT_NONE)
        {
            char *start = max( cursor, (char *)mapping->addr );
            char *chunk = (char *)((uintptr_t)start & ~(HORIZON_LAZY_MAPPING_CHUNK - 1));
            char *stop = min( next, chunk + HORIZON_LAZY_MAPPING_CHUNK );
            chunk = max( chunk, (char *)mapping->addr );
            if (replace_reservation_mapping( mapping, chunk, stop - chunk, mapping->prot, TRUE )) return -1;
            next = stop;
        }
        cursor = next;
    }
    return 0;
}

static BOOL horizon_swap_fault( unsigned long long address, unsigned int esr )
{
    unsigned int ec = esr >> 26;
    struct horizon_mapping *mapping;
    unsigned long long tick, waited;
    int saved_errno = errno, needed;
    BOOL handled = FALSE;
    if ((ec != 0x24 && ec != 0x25) || (esr & (1u << 10)) ||
        (((esr & 0x3f) & ~3u) != 0x04 && ((esr & 0x3f) & ~3u) != 0x0c) ||
        !horizon_swap_enabled() ||
        !swap_index_contains( &swap_fault_index, address, 1 )) return FALSE;
    needed = (esr & 0x40) ? PROT_WRITE : PROT_READ;
    tick = armGetSystemTick();
    pthread_mutex_lock( &mapping_mutex );
    waited = armGetSystemTick() - tick;
    mapping = find_overlap_mapping( (void *)(uintptr_t)address, 1 );
    if (mapping && mapping->swap_managed && (mapping->prot & needed) && mapping->backing)
    {
        handled = !swap_restore_locked( mapping->backing );
        if (handled) __atomic_add_fetch( &swap_profile.refaults, 1, __ATOMIC_RELAXED );
    }
    pthread_mutex_unlock( &mapping_mutex );
    __atomic_add_fetch( &swap_profile.faults, 1, __ATOMIC_RELAXED );
    __atomic_add_fetch( &swap_profile.fault_wait_ticks, waited, __ATOMIC_RELAXED );
    swap_profile_max( &swap_profile.fault_max_wait_ticks, waited );
    if (!handled) __atomic_add_fetch( &swap_profile.fault_unhandled, 1, __ATOMIC_RELAXED );
    errno = saved_errno;
    return handled;
}
#endif

static BOOL horizon_commit_lazy_fault( unsigned long long address, unsigned int esr )
{
    static unsigned int failures;
    unsigned int exception_class = esr >> 26;
    int needed, saved_errno = errno;
    struct horizon_mapping *mapping;
    char *chunk_start, *chunk_end, *mapping_start, *mapping_end;
    size_t chunk;
    BOOL handled = FALSE, from_file;

    if ((exception_class != 0x20 && exception_class != 0x21 &&
         exception_class != 0x24 && exception_class != 0x25) ||
        ((esr & 0x3f) & ~3u) != 0x04 || (esr & (1u << 10)))
        return FALSE;
    needed = (exception_class == 0x20 || exception_class == 0x21) ? PROT_EXEC :
             (esr & 0x40) ? PROT_WRITE : PROT_READ;

    pthread_mutex_lock( &mapping_mutex );
    mapping = find_overlap_mapping( (void *)(uintptr_t)address, 1 );
    if (!mapping || !(mapping->prot & needed)) goto done;
    if (!mapping->reservation)
    {
        handled = mapping->backing != NULL;
#ifdef WINE_NX_SWAP_POC
        if (handled && mapping->backing->swap.detached)
            handled = !swap_restore_locked( mapping->backing );
#endif
        goto done;
    }
    if (mapping->prot == PROT_NONE) goto done;

    mapping_start = mapping->addr;
    mapping_end = mapping_start + mapping->size;
    from_file = mapping->file != NULL;  /* the mapping is gone once replaced */
    /* A file view reads less at a time because each chunk comes from the card. */
    chunk = mapping->file ? HORIZON_LAZY_FILE_VIEW_CHUNK : HORIZON_LAZY_MAPPING_CHUNK;
    for (;;)
    {
        chunk_start = (char *)((uintptr_t)address & ~(uintptr_t)(chunk - 1));
        chunk_end = chunk_start + chunk;
        if (chunk_start < mapping_start) chunk_start = mapping_start;
        if (chunk_end > mapping_end || chunk_end < chunk_start) chunk_end = mapping_end;
        if (!replace_reservation_mapping( mapping, chunk_start, chunk_end - chunk_start,
                                           mapping->prot, TRUE ))
        {
            handled = TRUE;
            if (from_file) horizon_lazy_file_chunks++;
            goto done;
        }
        if (errno != ENOMEM || from_file || (mapping->prot & PROT_EXEC) ||
            (size_t)(chunk_end - chunk_start) <= HORIZON_COMMIT_CHUNK)
            break;
        /* The original reservation is still intact. Retry around the faulting
         * address with a smaller data block so the remaining pages stay lazy. */
        chunk = HORIZON_COMMIT_CHUNK;
    }
    {
        unsigned int count = __atomic_add_fetch( &failures, 1, __ATOMIC_RELAXED );

        if (count <= 8 || !(count & (count - 1)))
        {
            char message[176];

            snprintf( message, sizeof(message),
                      "[HMAP] demand commit failed addr=%p size=0x%lx errno=%d count=%u",
                      chunk_start, (unsigned long)(chunk_end - chunk_start), errno, count );
            wine_nx_runtime_trace( message );
        }
    }

done:
    pthread_mutex_unlock( &mapping_mutex );
    if (handled) errno = saved_errno;
    return handled;
}

static Result check_thread_local_range( u64 cursor, u64 end, u64 *conflict )
{
    while (cursor < end)
    {
        MemoryInfo info;
        u32 page_info;
        Result rc = svcQueryMemory( &info, &page_info, cursor );

        if (R_FAILED(rc)) return rc;
        if (info.addr > cursor || !info.size || info.size > UINT64_MAX - info.addr ||
            info.addr + info.size <= cursor)
            return MAKERESULT( Module_Kernel, KernelError_InvalidMemoryState );
        if ((info.type & 0xff) == MemType_ThreadLocal)
        {
            *conflict = cursor;
            return 0;
        }
        cursor = info.addr + info.size;
    }
    return 0;
}

static Result check_thread_local_reservations( u64 *conflict )
{
    struct rb_entry *entry;
    unsigned int i;
    Result rc;

    *conflict = 0;
    for (i = 0; i < anchor_region_count; i++)
    {
        rc = check_thread_local_range( (uintptr_t)anchor_regions[i].start,
                                      (uintptr_t)anchor_regions[i].end, conflict );
        if (R_FAILED(rc) || *conflict) return rc;
    }
    for (entry = rb_head( mappings.root ); entry; entry = rb_next( entry ))
    {
        struct horizon_mapping *mapping = RB_ENTRY_VALUE( entry, struct horizon_mapping, entry );
        u64 cursor = (uintptr_t)mapping->addr, end = cursor + mapping->size;

        if (!mapping->reservation && mapping->section_state != SECTION_HOLE) continue;
        rc = check_thread_local_range( cursor, end, conflict );
        if (R_FAILED(rc) || *conflict) return rc;
    }
    return 0;
}

extern Result __real_svcCreateThread( Handle *handle, ThreadFunc entry, void *arg, void *stack, s32 priority, s32 core );

Result __wrap_svcCreateThread( Handle *handle, ThreadFunc entry, void *arg, void *stack, s32 priority, s32 core )
{
    Result rc = 0;
    unsigned int retries = 0;
    u64 conflict = 0;

    /* Kernel TLS placement does not consult libnx's virtual reservations. */
    pthread_mutex_lock( &mapping_mutex );
    for (;;)
    {
        Handle created;
        Result close_rc;

        rc = __real_svcCreateThread( &created, entry, arg, stack, priority, core );
        if (R_FAILED(rc)) break;
        rc = check_thread_local_reservations( &conflict );
        if (R_SUCCEEDED(rc) && !conflict)
        {
            *handle = created;
            break;
        }
        close_rc = svcCloseHandle( created );
        if (R_FAILED(close_rc)) { rc = close_rc; break; }
        if (R_FAILED(rc)) break;
        if (++retries == 256)
        {
            rc = MAKERESULT( Module_Kernel, KernelError_OutOfMemory );
            break;
        }
    }
    pthread_mutex_unlock( &mapping_mutex );
    /* A server thread for a returning client is retried until a slot frees:
     * the first failures and then one in 256 are enough for the log. */
    static unsigned int failures;
    if (R_FAILED(rc) && (++failures <= 8 || !(failures % 256)))
    {
        u64 resource = 0;
        s64 used = -1, limit = -1;
        char message[160];

        if (R_SUCCEEDED(svcGetInfo( &resource, InfoType_ResourceLimit, INVALID_HANDLE, 0 )))
        {
            svcGetResourceLimitCurrentValue( &used, resource, LimitableResource_Threads );
            svcGetResourceLimitLimitValue( &limit, resource, LimitableResource_Threads );
            svcCloseHandle( resource );
        }
        snprintf( message, sizeof(message), "[THREAD] create failed rc=%#x threads=%lld/%lld tls_retries=%u",
                  rc, (long long)used, (long long)limit, retries );
        wine_nx_runtime_trace( message );
    }
    return rc;
}

static void *horizon_mmap_fixed( void *start, size_t size, int prot, int flags, int fd, off_t offset )
{
    BOOL anonymous = fd == -1;
    VirtmemReservation *transition;
    void *requested = start;
    const char *stage = "transition reservation";
    int saved_errno;

    size = page_align_size( size );
    if (!start || (ULONG_PTR)start & 0xfff || !size)
    {
        errno = EINVAL;
        return MAP_FAILED;
    }

    pthread_mutex_lock( &mapping_mutex );
    /* Keep the target unavailable to native allocators while old mappings
     * are removed and the replacement is installed. libnx permits temporary
     * overlapping reservations; the final mapping owns its own reservation. */
    if (!(transition = reserve_fixed_range( start, size ))) goto failed;
    stage = "unmap";
    if (unmap_range_locked( start, size ))
    {
        goto failed;
    }

    if (anonymous && prot == PROT_NONE)
    {
        int ret;

        stage = "reserve unmapped range";
        virtmemLock();
        ret = add_reservation_mapping_locked( start, size );
        virtmemUnlock();
        if (ret) start = MAP_FAILED;
    }
    else if (anonymous && size >= HORIZON_LAZY_MAPPING_MIN && !eager_anonymous_mappings)
    {
        int ret;

        stage = "reserve demand-backed range";
        virtmemLock();
        ret = add_lazy_mapping_locked( start, size, prot );
        virtmemUnlock();
        if (ret) start = MAP_FAILED;
    }
    /* A view that cannot be read on demand -- the file could not be kept open,
     * say -- is read whole, as every view is without the option. */
    else if (horizon_lazy_file_view_wanted( fd, size, prot ) && !add_lazy_file_mapping( start, size, prot, fd, offset ))
        stage = "reserve file view read on demand";
    else
    {
        stage = "map backing";
        if (anonymous && chunk_anonymous_mapping( size, prot ))
        {
            stage = "map backing chunks";
            if (map_anonymous_backings( start, size, prot, flags, EINVAL )) start = MAP_FAILED;
        }
        else if (map_backing_at( start, size, prot, fd, offset, flags, EINVAL )) start = MAP_FAILED;
    }

    if (start == MAP_FAILED) goto failed;
    remove_reservation( transition );
    pthread_mutex_unlock( &mapping_mutex );
    return start;

failed:
    saved_errno = errno;
    if (transition) remove_reservation( transition );
    pthread_mutex_unlock( &mapping_mutex );
    {
        static LONG failures;
        char msg[352];

        if (__atomic_add_fetch( &failures, 1, __ATOMIC_RELAXED ) <= 16)
        {
            /* What is in the way, since the address was asked for and no other
             * will do: the kernel's own word on the block that starts there, and
             * this program's mapping of it when it is one of ours. A run that
             * places a stack or an arena where a program later wants its own
             * memory fails here and nowhere else. */
            MemoryInfo info = {0};
            u32 page_info = 0;
            struct horizon_mapping *held;
            char blocker[128] = "";
            u64 at = (u64)(uintptr_t)requested, end = at + size;

            /* The first block in the range that is not free, which is the one
             * refusing it: the range often begins with free pages and runs into
             * something further along. */
            while (at < end && R_SUCCEEDED( svcQueryMemory( &info, &page_info, at ) ))
            {
                if (info.type != MemType_Unmapped)
                {
                    snprintf( blocker, sizeof(blocker), " in the way: %010llx+%llx type=%u perm=%u attr=%u",
                              (unsigned long long)info.addr, (unsigned long long)info.size,
                              (unsigned)info.type, (unsigned)info.perm, (unsigned)info.attr );
                    break;
                }
                if (!info.size || info.addr + info.size <= at) break;
                at = info.addr + info.size;
            }
            pthread_mutex_lock( &mapping_mutex );
            if ((held = find_overlap_mapping( requested, size )))
                snprintf( blocker + strlen( blocker ), sizeof(blocker) - strlen( blocker ),
                          ", ours %p+%lx", held->addr, (unsigned long)held->size );
            pthread_mutex_unlock( &mapping_mutex );
            snprintf( msg, sizeof(msg), "[HMAP] fixed replacement failed: %s addr=%p size=0x%lx prot=%#x errno=%d%s",
                      stage, requested, (unsigned long)size, prot, saved_errno, blocker );
            wine_nx_runtime_trace( msg );
        }
    }
    errno = saved_errno;
    return MAP_FAILED;
}

void *horizon_anon_mmap_fixed( void *start, size_t size, int prot, int flags )
{
    return horizon_mmap_fixed( start, size, prot, flags, -1, 0 );
}

static void *horizon_mmap_tryfixed( void *start, size_t size, int prot, int flags, int fd, off_t offset )
{
    BOOL anonymous = fd == -1;
    VirtmemReservation *transition = NULL;
    void *ret = start;

    size = page_align_size( size );
    if (!start || (ULONG_PTR)start & 0xfff || !size)
    {
        errno = EINVAL;
        return MAP_FAILED;
    }

    pthread_mutex_lock( &mapping_mutex );
    if (find_overlap_mapping( start, size )
#ifdef __SWITCH2__
        || horizon_overlaps_kernel_region( start, size )
#endif
       )
    {
        errno = EEXIST;
        ret = MAP_FAILED;
    }
    else if (anonymous && prot == PROT_NONE)
    {
        virtmemLock();
        if (add_reservation_mapping_locked( start, size )) ret = MAP_FAILED;
        virtmemUnlock();
    }
    else if (anonymous && size >= HORIZON_LAZY_MAPPING_MIN && !eager_anonymous_mappings)
    {
        virtmemLock();
        if (add_lazy_mapping_locked( start, size, prot )) ret = MAP_FAILED;
        virtmemUnlock();
    }
#ifdef __SWITCH2__
    /* A large eager mapping can straddle a native stack between Wine
     * views. Reject the entire candidate before allocating, zeroing and
     * mapping its backing on every 64 KiB step of the search. This is
     * only a preflight: the actual map must still handle a racing stack. */
    else if (anonymous && size >= 0x100000 &&
             !horizon_range_unmapped( (uintptr_t)start, size, horizon_query_region, NULL ))
    {
        errno = EEXIST;
        ret = MAP_FAILED;
    }
#endif
    else if (anonymous && chunk_anonymous_mapping( size, prot ))
    {
        if (!(transition = reserve_fixed_range( start, size )) ||
            map_anonymous_backings( start, size, prot, flags, EEXIST ))
            ret = MAP_FAILED;
        if (transition) remove_reservation( transition );
    }
    else if (map_backing_at( start, size, prot, fd, offset, flags, EEXIST ))
    {
        ret = MAP_FAILED;
    }
    pthread_mutex_unlock( &mapping_mutex );
    return ret;
}

static void *horizon_mmap_alloc( size_t size, int prot, int flags, int fd, off_t offset )
{
    BOOL anonymous = fd == -1;
    VirtmemReservation *transition = NULL;
    void *addr;
    int ret;

    size = page_align_size( size );
    if (!size)
    {
        errno = EINVAL;
        return MAP_FAILED;
    }

    pthread_mutex_lock( &mapping_mutex );
    virtmemLock();
    addr = virtmemFindCodeMemory( size, 0x1000 );
    if (!addr)
    {
        errno = ENOMEM;
        ret = -1;
    }
    else if (anonymous && prot == PROT_NONE)
    {
        ret = add_reservation_mapping_locked( addr, size );
    }
    else if (anonymous && size >= HORIZON_LAZY_MAPPING_MIN && !eager_anonymous_mappings)
    {
        ret = add_lazy_mapping_locked( addr, size, prot );
    }
    else if (anonymous && chunk_anonymous_mapping( size, prot ))
    {
        transition = reserve_fixed_range_locked( addr, size );
        ret = transition ? 0 : -1;
    }
    else
    {
        ret = map_backing_at_locked( addr, size, prot, fd, offset, flags, ENOMEM );
    }
    virtmemUnlock();
    if (transition)
    {
        ret = map_anonymous_backings( addr, size, prot, flags, ENOMEM );
        remove_reservation( transition );
    }
    pthread_mutex_unlock( &mapping_mutex );

    return ret ? MAP_FAILED : addr;
}

void *horizon_anon_mmap_alloc( size_t size, int prot )
{
    void *result = horizon_mmap_alloc( size, prot, MAP_PRIVATE | MAP_ANON, -1, 0 );
    if (result == MAP_FAILED && errno == ENOSPC) errno = ENOMEM;
    return result;
}

/* A view of a section with no file: its pages are the section's. */
static void *horizon_mmap_section( void *start, size_t size, int prot, int flags,
                                   struct horizon_memfile *section, off_t offset )
{
    const unsigned char state = prot == PROT_NONE ? SECTION_HOLE : SECTION_ALIASED;
    VirtmemReservation *reservation = NULL;
    struct horizon_mapping *mapping;
    void *addr = NULL;

    size = page_align_size( size );
    if (!size || ((ULONG_PTR)start & 0xfff) || offset < 0 || (offset & 0xfff))
    {
        errno = EINVAL;
        return MAP_FAILED;
    }

    pthread_mutex_lock( &mapping_mutex );
    if ((flags & MAP_FIXED) && (!start || unmap_range_locked( start, size )))
    {
        if (!start) errno = EINVAL;
        goto failed;
    }
    if (start && !find_overlap_mapping( start, size ) && (reservation = reserve_fixed_range( start, size )))
        addr = start;
    else if (start && (flags & (MAP_FIXED | MAP_FIXED_NOREPLACE)))
    {
        errno = (flags & MAP_FIXED) ? ENOMEM : EEXIST;
        goto failed;
    }
    else
    {
        virtmemLock();
        if ((addr = virtmemFindCodeMemory( size, 0x1000 ))) reservation = reserve_fixed_range_locked( addr, size );
        virtmemUnlock();
        if (!reservation)
        {
            errno = ENOMEM;
            goto failed;
        }
    }

    if (state == SECTION_ALIASED && horizon_memfile_map( section, addr, offset, size ))
    {
        const int saved_errno = errno;

        remove_reservation( reservation );
        errno = saved_errno;
        goto failed;
    }
    if (!(mapping = alloc_section_range( addr, size, section, offset, prot, state, reservation )))
    {
        if (state == SECTION_ALIASED)
        {
            horizon_memfile_alias( section, addr, offset, size, 0 );
            horizon_memfile_use( section, offset, size, -1 );
        }
        remove_reservation( reservation );
        errno = ENOMEM;
        goto failed;
    }
    list_add_mapping( mapping );
    section_view_maps++;
    pthread_mutex_unlock( &mapping_mutex );
    return addr;

failed:
    pthread_mutex_unlock( &mapping_mutex );
    return MAP_FAILED;
}

void *horizon_mmap( void *start, size_t size, int prot, int flags, int fd, off_t offset )
{
    struct horizon_memfile *section;

    if (flags & MAP_ANON) fd = -1;
    else if (fd == -1)
    {
        errno = EINVAL;
        return MAP_FAILED;
    }
    else if ((flags & MAP_SHARED) && (section = horizon_memfile_from_fd( fd )))
    {
        static int reported;

        if (!check_section_syscalls()) return horizon_mmap_section( start, size, prot, flags, section, offset );
        if (!reported)
        {
            reported = 1;
            wine_nx_runtime_trace( "[HMAP] views of sections with no file are copies: the loader does not "
                                   "grant svcMapProcessMemory" );
        }
    }

    if (flags & MAP_FIXED) return horizon_mmap_fixed( start, size, prot, flags, fd, offset );
    if (start)
    {
        void *ret = horizon_mmap_tryfixed( start, size, prot, flags, fd, offset );

        /* MAP_FIXED_NOREPLACE wants that address or nothing. Wine's free-area
         * search probes with it, and a mapping made elsewhere instead only cost
         * an allocation and an unmap before its next probe. */
        if (ret != MAP_FAILED || errno != EEXIST || (flags & MAP_FIXED_NOREPLACE)) return ret;
    }
    return horizon_mmap_alloc( size, prot, flags, fd, offset );
}

int horizon_munmap( void *start, size_t size )
{
    int ret;

    size = page_align_size( size );
    if (!start || (ULONG_PTR)start & 0xfff || !size)
    {
        errno = EINVAL;
        return -1;
    }

    pthread_mutex_lock( &mapping_mutex );
    ret = unmap_range_locked( start, size );
    pthread_mutex_unlock( &mapping_mutex );
    return ret;
}

#ifdef WINE_NX_KAIHEN_VM
/* Keep partial images mapped. Validate the entire private range before
 * zeroing it, then apply one permission change across the metadata splits. */
BOOL horizon_decommit_subpage( void *base, size_t size )
{
    /* Keep the range index off the Wine thread stack. Both arrays are
     * serialized by mapping_mutex. Large rollbacks are allocated on demand. */
    static unsigned char scratch[0x40000];
    /* Each entry describes a mapping, often several MiB, not a single page.
     * The count check in the validation pass bounds fragmented requests. */
    static struct horizon_mapping *parts[4096];
    unsigned char *backup = scratch;
    unsigned count = 0, i;
    char *cursor = base, *end;
    BOOL partial = FALSE, ok = FALSE;

    if (!kaihen_guest_vm || !base || !size || size > HORIZON_DECOMMIT_LIMIT ||
        (((uintptr_t)base | size) & 0xfff) || (uintptr_t)base > UINTPTR_MAX - size) return FALSE;
    end = cursor + size;
    pthread_mutex_lock( &mapping_mutex );
    while (cursor < end)
    {
        struct horizon_mapping *m = find_overlap_mapping( cursor, end - cursor );
        char *stop;
        if (!m || (char *)m->addr > cursor || !m->backing || m->backing->fd != -1 ||
            m->backing->write_back || m->reservation || m->section_state != SECTION_NONE ||
            m->file || m->prot != (PROT_READ | PROT_WRITE)) goto done;
#ifdef WINE_NX_SWAP_POC
        if (m->backing->swap.detached || swap_pinned_locked( base, size )) goto done;
#endif
        if ((uintptr_t)m->backing->code_addr < (uintptr_t)base ||
            (uintptr_t)m->backing->code_addr + m->backing->size > (uintptr_t)end) partial = TRUE;
        stop = (char *)m->addr + m->size;
        if (stop > end) stop = end;
        if (stop <= cursor || count >= sizeof(parts) / sizeof(parts[0])) goto done;
        parts[count++] = m;
        cursor = stop;
    }
    if (!partial) goto done; /* allow full images to be reclaimed */
    if (size > sizeof(scratch) && !(backup = malloc( size ))) goto done;
    cursor = base;
    for (i = 0; i < count; ++i)
    {
        char *stop = (char *)parts[i]->addr + parts[i]->size;
        if (stop > end) stop = end;
        if (!(parts[i] = split_backing_mapping_metadata( parts[i], cursor, stop - cursor ))) goto done;
        cursor = stop;
    }
    memcpy( backup, base, size );
    memset( base, 0, size );
    if (R_FAILED(svcSetMemoryPermission( base, size, Perm_None ))) memcpy( base, backup, size );
    else
    {
        for (i = 0; i < count; ++i) parts[i]->prot = PROT_NONE;
        ok = TRUE;
    }
    memset( backup, 0, size );
done:
    if (backup != scratch) free( backup );
    pthread_mutex_unlock( &mapping_mutex );
    return ok;
}
#endif

int horizon_mprotect( void *start, size_t size, int prot )
{
    int ret;

    size = page_align_size( size );
    if (!start || (ULONG_PTR)start & 0xfff || !size)
    {
        errno = EINVAL;
        return -1;
    }
    pthread_mutex_lock( &mapping_mutex );
    ret = protect_range_locked( start, size, prot );
    pthread_mutex_unlock( &mapping_mutex );
    return ret;
}

int horizon_madvise( void *start, size_t size, int advice )
{
    TRACE( "madvise(%p, %zu, %#x) ignored.\n", start, size, advice );
    return 0;
}

#endif /* __SWITCH__ */
