/* SPDX-License-Identifier: LGPL-2.1-or-later */
#pragma once
#include <stdint.h>
struct nx_wait_edge {
    uint64_t start, signal, end, rip, signal_rip;
    unsigned handle, id, owner, creator, setter, sets, notifier, status;
    const char *kind;
};
extern __thread uint64_t nx_last_guest;
extern __thread unsigned nx_last_tid;
void nx_wait_submit(const struct nx_wait_edge *edge);
enum { NX_ALERT_OK, NX_ALERT_TIMEOUT, NX_ALERT_RACE, NX_ALERT_ERROR };
void nx_alert_signal(unsigned sender, uint64_t pc, uint64_t now);
void nx_alert_failure(unsigned rc);
void nx_alert_done(uintptr_t slot, uint64_t start, uint64_t end, uint64_t budget,
                   unsigned outcome, unsigned retries);
void nx_single_done(unsigned handle,uint64_t elapsed,uint64_t request,int timeout,int skipped);
void nx_worker_progress(unsigned tid,uint64_t time_ns,uint64_t guest,uint64_t target);
void nx_worker_signal(unsigned id,unsigned tid,uint64_t time_ns);
void nx_worker_wait(unsigned tid,const struct nx_wait_edge *edge);
