#pragma once
#include <stdint.h>

void nx_crash_image(const char *persistent_name, uint64_t address, uint64_t size);
void nx_crash_start(void);
void nx_crash_fex_start(void);
int nx_crash_ec_worker_start(unsigned tid, uintptr_t entry);
void nx_crash_ec_wait(unsigned tid, const char *step, uintptr_t object);
void nx_crash_ec_file(unsigned id, unsigned kind, unsigned bytes);
void nx_crash_guest_image(uint64_t guest, uint64_t size);
void nx_crash_startup_delay(unsigned ms);
void nx_crash_execution(unsigned handle, unsigned tid, uint64_t pc, uint64_t lr, uint64_t sp, uint64_t rip, unsigned precise, uint32_t esp_sample, uint64_t return_sp);
void nx_crash_worker_execution(unsigned handle, unsigned tid, uint64_t pc, uint64_t lr, uint64_t sp, uint64_t rip, unsigned precise, uint32_t esp_sample, uint64_t return_sp);
void nx_crash_vm_failure(unsigned id, unsigned status, unsigned tid);
int nx_crash_sys_enter(unsigned int id, uintptr_t handler);
void nx_crash_unix_call(const char *module, unsigned int id, uintptr_t handler);
void nx_crash_sys_leave(unsigned int id, uintptr_t handler, unsigned int result);
void nx_crash_focus(void);
void nx_crash_movie_read(void);
void nx_crash_managed_start(void);
void nx_crash_managed_worker_start(unsigned tid, unsigned entry, uintptr_t low, uintptr_t high,
                                   unsigned guestlow, unsigned guesthigh);
void nx_crash_managed_alloc(uintptr_t requested, uintptr_t mapped, uintptr_t size,
                            unsigned type, unsigned prot, unsigned status);
void nx_crash_managed_gc(const char *line);
void nx_crash_managed_read(uintptr_t file, uintptr_t buffer, unsigned requested, unsigned returned, unsigned status);
int nx_crash_managed_invalidate(unsigned int page);
void nx_crash_managed_page(const char *persistent_event, unsigned int page);
void nx_crash_wow64_suspend(int resumed);
int nx_crash_movie_active(void);
void nx_crash_stop(void);
void nx_crash_drain(void (*send_line)(const char *));
int nx_crash_pending(void);
void nx_crash_sample(uint64_t rip);
void nx_crash_guest_worker_start(void);
void nx_crash_fex_compile(uint64_t rip, uint64_t block, uint32_t esp);
unsigned int nx_crash_vk_enter(unsigned int index, uintptr_t fn);
void nx_crash_vk_leave(unsigned int serial, unsigned int status, uintptr_t fn);
void nx_crash_wine_raise(unsigned int code, uintptr_t address, int first_chance);
void nx_crash_wine_continue(uintptr_t pc, uintptr_t sp, unsigned int flags, int route);
void nx_crash_worker(unsigned int tid, int status);
void nx_crash_exception(uint64_t pc, uint64_t lr, uint64_t fp, uint64_t sp, uint64_t far, unsigned int esr);
void nx_crash_progress(unsigned int tid, uint64_t entry, uint64_t rip, uint64_t rsp, uint64_t executed, int timeout);
