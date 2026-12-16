#pragma once
#include <stdint.h>

int nx_native_report_start(const char *directory, const char *build);
int nx_native_report_stop(void);
void nx_native_fault(const void *dump);
void nx_native_terminal(const char *name, unsigned int code, uintptr_t caller);
void nx_native_worker(unsigned int tid, const char *step, uintptr_t value);
