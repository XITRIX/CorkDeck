/* SPDX-License-Identifier: LGPL-2.1-or-later
 * One reader covers an entire native call chain, including checked RETs.
 * A writer only runs between chains. Never wait indefinitely for a worker
 * suspended in Wine, or for a nested engine whose caller is still pinned. */
#pragma once
#include <stdint.h>

#define NX_DRAIN (1u << 31)
struct __attribute__((aligned(128))) nx_code_gate {
    unsigned state, generation, deferred, legacy;
    uintptr_t swept_base, swept_size;
};

/* A private line per execution thread. Profilers and overflow readers still
 * use the counted gate. No slot pointers into another thread's TLS survive
 * teardown. The single process gate is initialized once before dispatch. */
#define NX_READERS 256
struct __attribute__((aligned(128))) nx_reader { unsigned claimed, active; };
extern struct nx_reader nx_readers[NX_READERS];
extern __thread struct nx_reader *nx_local_reader;

static inline void nx_claim_reader(void)
{
    for (unsigned i = 0; i < NX_READERS; i++) {
        unsigned empty = 0;
        if (__atomic_compare_exchange_n(&nx_readers[i].claimed, &empty, 1, 0,
                                         __ATOMIC_ACQUIRE, __ATOMIC_RELAXED)) {
            nx_local_reader = nx_readers + i;
            return;
        }
    }
}

static inline int nx_swept(const struct nx_code_gate *gate, unsigned previous, uintptr_t pc)
{
    return !gate->swept_size || previous + 1 != gate->generation ||
           pc - gate->swept_base < gate->swept_size;
}

static inline int nx_code_try_pin(struct nx_code_gate *gate)
{
    unsigned v = __atomic_load_n(&gate->state, __ATOMIC_RELAXED);
    while (!(v & NX_DRAIN))
        if (__atomic_compare_exchange_n(&gate->state, &v, v+1, 0,
                                         __ATOMIC_ACQUIRE, __ATOMIC_RELAXED)) return 1;
    return 0;
}

static inline void nx_code_unpin(struct nx_code_gate *gate)
{
    __atomic_fetch_sub(&gate->state, 1, __ATOMIC_RELEASE);
}

static inline int nx_worker_pin(struct nx_code_gate *gate)
{
    if (!nx_local_reader) return nx_code_try_pin(gate);
    /* SC pairs with writer close + scan. Either the writer sees this
     * reader, or the reader sees the drain (or the completed sweep). */
    __atomic_store_n(&nx_local_reader->active, 1, __ATOMIC_SEQ_CST);
    if (!(__atomic_load_n(&gate->state, __ATOMIC_SEQ_CST) & NX_DRAIN)) return 1;
    __atomic_store_n(&nx_local_reader->active, 0, __ATOMIC_RELEASE);
    return 0;
}

static inline void nx_worker_unpin(struct nx_code_gate *gate)
{
    if (nx_local_reader) __atomic_store_n(&nx_local_reader->active, 0, __ATOMIC_RELEASE);
    else nx_code_unpin(gate);
}

static inline int nx_readers_idle(struct nx_code_gate *gate)
{
    if (__atomic_load_n(&gate->state, __ATOMIC_ACQUIRE) != NX_DRAIN) return 0;
    if (!gate->legacy)
        for (unsigned i = 0; i < NX_READERS; i++)
            if (__atomic_load_n(&nx_readers[i].active, __ATOMIC_SEQ_CST)) return 0;
    return 1;
}

/* Caller holds no pin. Only the thread setting NX_DRAIN may clear it. */
static inline int nx_code_exclusive(struct nx_code_gate *gate, void (*pause_reader)(void))
{
    if (__atomic_fetch_or(&gate->state, NX_DRAIN, __ATOMIC_SEQ_CST) & NX_DRAIN) return 0;
    for (unsigned i = 0; i < (gate->legacy ? 10 : 3); ++i)
    {
        if (nx_readers_idle(gate)) return 1;
        pause_reader();
    }
    __atomic_add_fetch(&gate->deferred, 1, __ATOMIC_RELAXED);
    __atomic_fetch_and(&gate->state, ~NX_DRAIN, __ATOMIC_RELEASE);
    return 0;
}

static inline void nx_code_resume(struct nx_code_gate *gate, int changed)
{
    if (changed) ++gate->generation;
    __atomic_store_n(&gate->state, 0, __ATOMIC_RELEASE);
}
