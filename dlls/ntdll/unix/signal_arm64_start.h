/*
 * ARM64 signal handling routines
 *
 * Copyright 2010-2013 André Hentschel
 *
 * This library is free software; you can redistribute it and/or
 * modify it under the terms of the GNU Lesser General Public
 * License as published by the Free Software Foundation; either
 * version 2.1 of the License, or (at your option) any later version.
 *
 * This library is distributed in the hope that it will be useful,
 * but WITHOUT ANY WARRANTY; without even the implied warranty of
 * MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the GNU
 * Lesser General Public License for more details.
 *
 * You should have received a copy of the GNU Lesser General Public
 * License along with this library; if not, write to the Free Software
 * Foundation, Inc., 51 Franklin St, Fifth Floor, Boston, MA 02110-1301, USA
 */

/* Shared by the Unix signal frame and the Horizon PE entry trampoline.
 * Fill the native and guest registers before publishing a suspended thread. */
static inline void init_arm64_thread_context( struct thread_data *data, TEB *teb, void *entry, void *arg,
                                              BOOL suspend, CONTEXT *context )
{
    I386_CONTEXT *i386_context;
    ARM_CONTEXT *arm_context;

    context->X0  = (DWORD64)entry;
    context->X1  = (DWORD64)arg;
    context->X18 = (DWORD64)teb;
    context->Sp  = (DWORD64)teb->Tib.StackBase & ~(DWORD64)15;
    context->Pc  = (DWORD64)pRtlUserThreadStart;

    if ((i386_context = get_cpu_area( data, IMAGE_FILE_MACHINE_I386 )))
    {
        /* The i386 byte array can start at a four-byte boundary. Never
         * access it through a pointer requiring 16-byte alignment. */
        XMM_SAVE_AREA32 fpu;
        memcpy( &fpu, i386_context->ExtendedRegisters, sizeof(fpu) );
        i386_context->ContextFlags = CONTEXT_I386_ALL;
        i386_context->Eax = (ULONG_PTR)entry;
        i386_context->Ebx = (arg == peb ? (ULONG_PTR)wow_peb : (ULONG_PTR)arg);
        i386_context->Esp = get_wow_teb( teb )->Tib.StackBase - 16;
        i386_context->Eip = pLdrSystemDllInitBlock->pRtlUserThreadStart;
        i386_context->SegCs = 0x23;
        i386_context->SegDs = 0x2b;
        i386_context->SegEs = 0x2b;
        i386_context->SegFs = 0x53;
        i386_context->SegGs = 0x2b;
        i386_context->SegSs = 0x2b;
        i386_context->EFlags = 0x202;
        fpu.ControlWord = 0x27f;
        fpu.MxCsr = 0x1f80;
        memcpy( i386_context->ExtendedRegisters, &fpu, sizeof(fpu) );
        fpux_to_fpu( &i386_context->FloatSave, &fpu );
    }
    else if ((arm_context = get_cpu_area( data, IMAGE_FILE_MACHINE_ARMNT )))
    {
        arm_context->ContextFlags = CONTEXT_ARM_ALL;
        arm_context->R0 = (ULONG_PTR)entry;
        arm_context->R1 = (arg == peb ? (ULONG_PTR)wow_peb : (ULONG_PTR)arg);
        arm_context->Sp = get_wow_teb( teb )->Tib.StackBase;
        arm_context->Pc = pLdrSystemDllInitBlock->pRtlUserThreadStart;
        if (arm_context->Pc & 1) arm_context->Cpsr |= 0x20; /* thumb mode */
    }

    if (suspend)
    {
        context->ContextFlags |= CONTEXT_EXCEPTION_REPORTING | CONTEXT_EXCEPTION_ACTIVE;
        wait_suspend( context );
    }
}

/* After a suspension the debugger may have changed the initial registers
 * and stack. Store that context for LdrInitializeThunk on the final stack.
 * The loader itself still runs with the thread's own TEB in x18. */
static inline CONTEXT *save_arm64_start_context( const CONTEXT *context )
{
    CONTEXT *saved = (CONTEXT *)(context->Sp & ~(ULONG_PTR)15) - 1;
    *saved = *context;
    saved->ContextFlags = CONTEXT_ARM64_FULL | CONTEXT_ARM64_X18;
    return saved;
}
