/*
 * AO frames sent while the channel is paused (IMP_AO_PauseChn).
 *
 * Vendor libimp keeps queueing in IMP_AO_SendFrame while paused: only the
 * play thread tests the pause flag (T41 1.2.6 ao.c.o _ao_play_thread; T31
 * 1.1.6 IMP_AO_SendFrame has no pause test).  The queue is the channel ring
 * of frmNum nodes (_ao_chn_enable audio_buf_alloc(frmNum, ...), T41 0xd74 /
 * T31 0xd70); when it is full _ao_get_emptybuf (T41 0x2680) waits up to 5 s
 * for a node with BLOCK (pthread_cond_timedwait 0x2774) and fails at once
 * with NOBLOCK.  OpenIMP has no play thread on these SoCs, so the frames are
 * held here and written when the channel is resumed (#2359, A-32).
 */
#ifndef OPENIMP_AO_HOLD_H
#define OPENIMP_AO_HOLD_H

#include <errno.h>
#include <pthread.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#include "../openimp_mono_cond.h"

#define OPENIMP_AO_HOLD_WAIT_S 5

typedef struct {
    uint8_t *data;
    size_t len;
    size_t cap;
    int frames;
} openimp_ao_hold;

static inline int openimp_ao_hold_full(const openimp_ao_hold *h, int depth)
{
    return h->frames >= (depth > 0 ? depth : 1);
}

static inline int openimp_ao_hold_add(openimp_ao_hold *h, const void *data,
                                      size_t len)
{
    if (h->len + len > h->cap) {
        uint8_t *grown = (uint8_t *)realloc(h->data, h->len + len);

        if (!grown)
            return -1;
        h->data = grown;
        h->cap = h->len + len;
    }
    memcpy(h->data + h->len, data, len);
    h->len += len;
    h->frames++;
    return 0;
}

static inline void openimp_ao_hold_drop(openimp_ao_hold *h)
{
    h->len = 0;
    h->frames = 0;
}

/* caller holds lock, cond is made by openimp_cond_init_mono; waits while *paused, *enabled and the hold is full.
 * Returns 0 when the caller may go on (re-check *paused / *enabled). */
static inline int openimp_ao_hold_wait(openimp_ao_hold *h, int depth,
                                       const volatile int *paused,
                                       const volatile int *enabled,
                                       pthread_cond_t *cond,
                                       pthread_mutex_t *lock)
{
    struct timespec deadline;

    openimp_deadline_mono(&deadline, OPENIMP_AO_HOLD_WAIT_S * 1000000ull);
    while (*paused && *enabled && openimp_ao_hold_full(h, depth))
        if (pthread_cond_timedwait(cond, lock, &deadline) == ETIMEDOUT)
            break;
    return *paused && *enabled && openimp_ao_hold_full(h, depth) ? -1 : 0;
}

#endif
