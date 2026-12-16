/*
 * Horizon i386 context transfers.
 *
 * Copyright 2026 Wine-NX contributors
 * Based on the ARM64 context transfer code in signal_arm64.c.
 * This library is free software under LGPL-2.1-or-later.
 */
#ifndef __WINE_HORIZON_WOW64_H
#define __WINE_HORIZON_WOW64_H

/* The Switch PE32 bridge has no ARM32 or extended-state buffer. Keep
 * handle and register transfer semantics in Wine's ARM64 implementation. */
static inline NTSTATUS horizon_validate_wow64_context( USHORT machine, const void *ctx )
{
    const I386_CONTEXT *context = ctx;

    if (machine != IMAGE_FILE_MACHINE_I386) return STATUS_INFO_LENGTH_MISMATCH;
    if (!context) return STATUS_INVALID_PARAMETER;
    if (context->ContextFlags & (CONTEXT_I386_XSTATE & ~CONTEXT_i386)) return STATUS_NOT_SUPPORTED;
    return STATUS_SUCCESS;
}

/* x86 RtlCaptureContext writes 16-bit selectors to an uninitialized
 * CONTEXT. Do not propagate the stale upper halves to the translator. */
static inline void horizon_normalize_selectors( I386_CONTEXT *context, DWORD flags )
{
    if (flags & CONTEXT_I386_CONTROL)
    {
        context->SegCs &= 0xffff;
        context->SegSs &= 0xffff;
    }
    if (flags & CONTEXT_I386_SEGMENTS)
    {
        context->SegDs &= 0xffff;
        context->SegEs &= 0xffff;
        context->SegFs &= 0xffff;
        context->SegGs &= 0xffff;
    }
}

#endif
