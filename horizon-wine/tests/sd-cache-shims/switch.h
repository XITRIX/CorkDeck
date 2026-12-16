#ifndef SD_CACHE_TEST_SWITCH_H
#define SD_CACHE_TEST_SWITCH_H

#include <stdint.h>

typedef uint64_t u64;
typedef unsigned int Result;
#define R_SUCCEEDED(rc) ((rc) == 0)
#define R_FAILED(rc) ((rc) != 0)
static inline Result fsdevGetLastResult(void) { return 0; }
static inline void fsdevUnmountDevice(const char *name) { (void)name; }
static inline void *fsGetServiceSession(void) { return (void *)0; }
static inline int serviceIsActive(void *session) { return session != (void *)0; }
static inline void fsExit(void) {}
static inline Result fsInitialize(void) { return 0; }
static inline Result fsdevMountSdmc(void) { return 0; }
static inline u64 heapGetFreeSize(void) { return 1024ULL << 20; }
static inline u64 armGetSystemTick(void) { return 1; }
static inline u64 armTicksToNs( u64 ticks ) { return ticks; }

#endif
