/* Immutable ARM64 fragments for the Switch 2 Box64 interpreter. */
#pragma once
#include <stddef.h>
#include <stdint.h>

void nx_jit_start(const void *text, size_t size);
int nx_jit_stop(void);
void nx_jit_report(void);
unsigned int nx_jit_run(uintptr_t pc, void *xmm, const void *regs, uintptr_t limit, uint64_t budget, unsigned int *bytes);
unsigned int nx_jit_blocks(void);
unsigned long long nx_jit_translated(void);
unsigned nx_jit_chain(uintptr_t pc, void *xmm, void *regs, uintptr_t limit,
                      uint64_t budget, uintptr_t *next, uint32_t *flags);
