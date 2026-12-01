/* SPDX-License-Identifier: LGPL-2.1-or-later */
#ifndef OPENIMP_P2_FAIR_LOCK_H
#define OPENIMP_P2_FAIR_LOCK_H

#include <pthread.h>

/*
 * A FIFO (ticket) mutex: the lock goes to the threads in the order they
 * asked for it.  A plain pthread mutex lets the thread that just unlocked
 * take it again before a woken waiter runs.
 *
 * #1064 (T23): p2_core_lock serialises the encoder channels' jobs.  An IVDC
 * job (FrameSource channel 0 in direct mode) lasts until the frame has left
 * the ISP, ~39 ms of a 40 ms period.  Once a JPEG job (snapshot) has taken one
 * IVDC frame, channel 0 always has its next record waiting, so its thread
 * unlocked and locked again within 1 ms after every job and the sub channel
 * thread waited up to 1.04 s; its 2 capture buffers stayed in user space and
 * the driver dropped the sub frames.  The vendor libimp 1.3.0 has no
 * cross-channel lock in this path (direct mode 1): do_channel_process
 * @0x5a040 locks only the channel's own mutex (libimp_all.c:33466-33467) and
 * on_encoder_group_data_update @0x5b750 takes its global mutex (+0x6650) only
 * for direct modes 2/3 (libimp_all.c:34220-34222); the jobs queue in the
 * kernel's soc_vpu RUN.  A FIFO hand-over gives the waiting channel the next
 * slot as that queue does, and keeps the userspace serialisation.
 */
typedef struct {
    pthread_mutex_t lock;
    pthread_cond_t turn;
    unsigned int next;      /* next ticket to hand out */
    unsigned int serving;   /* ticket that owns the lock */
} P2FairLock;

#define P2_FAIR_LOCK_INITIALIZER \
    { PTHREAD_MUTEX_INITIALIZER, PTHREAD_COND_INITIALIZER, 0u, 0u }

/*
 * #1084: pthread_cond_wait is a cancellation point, the old pthread_mutex_lock
 * was not.  A thread cancelled while it waits for its ticket would leave
 * l->lock held and its ticket unserved, so every encoder channel would hang.
 * Cancellation is off for the whole lock call (same semantics as the mutex).
 */
static inline void p2_fair_lock(P2FairLock *l)
{
    unsigned int ticket;
    int oldstate;

    pthread_setcancelstate(PTHREAD_CANCEL_DISABLE, &oldstate);
    pthread_mutex_lock(&l->lock);
    ticket = l->next++;
    while (ticket != l->serving)
        pthread_cond_wait(&l->turn, &l->lock);
    pthread_mutex_unlock(&l->lock);
    pthread_setcancelstate(oldstate, NULL);
}

static inline void p2_fair_unlock(P2FairLock *l)
{
    /* no cancellation point here: lock/broadcast/unlock only */
    pthread_mutex_lock(&l->lock);
    l->serving++;
    pthread_cond_broadcast(&l->turn);
    pthread_mutex_unlock(&l->lock);
}

#endif
