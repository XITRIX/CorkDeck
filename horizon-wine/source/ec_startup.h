/* SPDX-License-Identifier: LGPL-2.1-or-later */
#pragma once
#include <stdint.h>

/* The ARM64EC bitmap describes a whole 4K page, including any padding.
 * Horizon requires an aligned instruction on an executable mapping. */
static inline int nx_ec_bad_target(uint64_t pc,int known,int executable)
{
    return !pc || (pc&3) || (known && !executable);
}

struct nx_ec_window {
    unsigned seq,lines;
    uint64_t previous;
    int entered;
};

/* Save both sides of selected transitions. Suppress busy CS traffic after
 * the first few samples, while retaining changes of native destination. */
static inline int nx_ec_note(struct nx_ec_window *w,int entering,uint64_t target,unsigned status)
{
    if (!w->seq || w->seq>4096) return 0;
    if (w->lines>=192) {
        if (!entering) w->seq++;
        return 0;
    }
    if (entering) w->entered=w->seq<=8 || !(w->seq&63);
    else {
        unsigned n=w->seq++;
        int report=w->entered || status || (target!=w->previous && (n<64 || !(n&7)) &&
            (n<=32 || (target!=0x1800d077cULL && target!=0x1800d0984ULL)));
        w->previous=target;
        if (!report) return 0;
    }
    if (entering && !w->entered) return 0;
    w->lines++;
    return 1;
}
