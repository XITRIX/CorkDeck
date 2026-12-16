/* SPDX-License-Identifier: LGPL-2.1-or-later
 * The launch thread alone writes these breadcrumbs. A sample is a boundary
 * observation, never a suspended CPU context. No guest pointers are followed. */
#pragma once
#include <stdint.h>
enum game_phase { GT_NONE, GT_GUEST, GT_HOST, GT_SINGLE, GT_MULTI, GT_DELAY,
                  GT_LOCK, GT_TRANSLATE, GT_KEY, GT_RELEASE, GT_PHASES };
struct game_trace {
    uint64_t phase, rip, low_wait;
    unsigned handle, tid;
};
extern struct game_trace nx_game;
extern __thread int nx_game_owner;
#define GT_VALUE_MASK UINT64_C(0x00ffffffffffffff)
static inline void game_set(unsigned phase, uint64_t detail)
{
    __atomic_store_n(&nx_game.phase, ((uint64_t)phase << 56) | (detail & GT_VALUE_MASK), __ATOMIC_RELAXED);
}
static inline uint64_t game_push(unsigned phase, uint64_t detail)
{
    if (!nx_game_owner) return 0;
    uint64_t old = __atomic_load_n(&nx_game.phase, __ATOMIC_RELAXED);
    game_set(phase, detail);
    return old;
}
static inline void game_pop(uint64_t old)
{
    if (nx_game_owner) __atomic_store_n(&nx_game.phase, old, __ATOMIC_RELAXED);
}
static inline void game_pc(uint64_t pc)
{
    if (nx_game_owner) __atomic_store_n(&nx_game.rip, pc, __ATOMIC_RELAXED);
}
void nx_game_poll(void);
