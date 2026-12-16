#pragma once
#include <stdint.h>

void nx_crash_image(const char *persistent_name, uint64_t address, uint64_t size);
void nx_crash_start(void);
void nx_crash_focus(void);
void nx_crash_stop(void);
void nx_crash_drain(void (*send_line)(const char *));
int nx_crash_pending(void);
void nx_crash_sample(uint64_t rip);
void nx_crash_fex_compile(uint64_t rip, uint64_t block);
unsigned int nx_crash_vk_enter(unsigned int index, uintptr_t fn);
void nx_crash_vk_leave(unsigned int serial, unsigned int status, uintptr_t fn);
void nx_crash_wine_raise(unsigned int code, uintptr_t address, int first_chance);
void nx_crash_wine_continue(uintptr_t pc, uintptr_t sp, unsigned int flags);
void nx_crash_worker(unsigned int tid, int status);
void nx_crash_exception(uint64_t pc, uint64_t lr, uint64_t fp, uint64_t sp, uint64_t far, unsigned int esr);
void nx_crash_progress(unsigned int tid, uint64_t entry, uint64_t rip, uint64_t rsp, uint64_t executed, int timeout);
