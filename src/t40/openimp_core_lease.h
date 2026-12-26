/* SPDX-License-Identifier: LGPL-2.1-or-later */
#ifndef OPENIMP_CORE_LEASE_H
#define OPENIMP_CORE_LEASE_H

#include <errno.h>
#include <pthread.h>
#include <time.h>

#include "../openimp_mono_cond.h"

/* A command and its IRQ completion can run on different threads. The mutex
 * protects the owner token, not the lifetime of the command; no thread ever
 * unlocks a mutex locked by another thread. A timeout never revokes a lease.
 * The owner identifies a codec, not a thread. Even that same codec must wait
 * for a previous completion's epilogue: its packet can already be dequeued
 * before the IRQ handler finishes releasing this lease. Callers serialize
 * submissions for each codec; this is not a recursive mutex. */
typedef struct {
    pthread_mutex_t lock;
    pthread_cond_t changed; /* CLOCK_MONOTONIC once mono is set */
    int mono;
    const void *owner;
} OpenIMPCoreLease;

#define OPENIMP_CORE_LEASE_INITIALIZER \
    { PTHREAD_MUTEX_INITIALIZER, PTHREAD_COND_INITIALIZER, 0, NULL }

static inline int openimp_core_acquire(OpenIMPCoreLease *core,
        const void *owner, unsigned int timeout_ms)
{
    struct timespec deadline;
    int ret = 0;

    if (!owner)
        return -EINVAL;
    openimp_deadline_mono(&deadline, timeout_ms * 1000ull);
    pthread_mutex_lock(&core->lock);
    if (!core->mono) {
        /* a static initializer cannot name the clock; the first acquire
         * comes before any wait */
        openimp_cond_init_mono(&core->changed);
        core->mono = 1;
    }
    while (core->owner) {
        if (!timeout_ms) {
            ret = -EAGAIN;
            goto out;
        }
        ret = pthread_cond_timedwait(&core->changed, &core->lock, &deadline);
        if (ret) {
            ret = -ret;
            goto out;
        }
    }
    core->owner = owner;
out:
    pthread_mutex_unlock(&core->lock);
    return ret;
}

static inline void openimp_core_release(OpenIMPCoreLease *core, const void *owner)
{
    pthread_mutex_lock(&core->lock);
    if (owner && core->owner == owner) {
        core->owner = NULL;
        pthread_cond_broadcast(&core->changed);
    }
    pthread_mutex_unlock(&core->lock);
}

#endif
