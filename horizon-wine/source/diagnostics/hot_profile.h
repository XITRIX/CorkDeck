#pragma once
#include <stdint.h>
#include <stddef.h>

#define NX_HOT_SYMBOLS "sdmc:/switch/wine/hot50.bin"
#define NX_HOT_LOG "sdmc:/switch/wine/logs/hot50.tsv"

void nx_hot_image(const char *name, uintptr_t base, size_t size);
void nx_hot_publish(uintptr_t rx, size_t size);
void nx_hot_release(uintptr_t rx, size_t size);
void nx_hot_buttons(int both);
void nx_hot_watch_current_worker(void);
