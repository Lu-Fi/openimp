/* SPDX-License-Identifier: LGPL-2.1-or-later */
/* #1064: the encoder core lock hands over in FIFO order.  A "main channel"
 * thread holds the lock for a whole job and takes it again right after each
 * unlock (an IVDC job with a record waiting); a "sub channel" thread that
 * asked during a job must get the very next slot. */
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <time.h>
#include "t40/p2_fair_lock.h"

static P2FairLock core = P2_FAIR_LOCK_INITIALIZER;
static volatile int main_jobs, stop;
static int sub_asked_at[64], sub_got_at[64];

static void hold_ms(int ms)
{
    struct timespec t = { 0, ms * 1000000L };
    nanosleep(&t, NULL);
}

static void *main_channel(void *arg)
{
    (void)arg;
    while (!stop) {
        p2_fair_lock(&core);
        hold_ms(4);                     /* the job */
        main_jobs++;
        p2_fair_unlock(&core);          /* and straight back for the next */
    }
    return NULL;
}

int main(void)
{
    pthread_t t;
    int i, worst = 0;

    if (pthread_create(&t, NULL, main_channel, NULL))
        return 2;
    hold_ms(10);
    for (i = 0; i < 64; i++) {
        hold_ms(3);
        sub_asked_at[i] = main_jobs;
        p2_fair_lock(&core);
        sub_got_at[i] = main_jobs;
        p2_fair_unlock(&core);
        if (sub_got_at[i] - sub_asked_at[i] > worst)
            worst = sub_got_at[i] - sub_asked_at[i];
    }
    stop = 1;
    pthread_join(t, NULL);
    /* the job running when the sub channel asked may end, no second one */
    if (worst > 1) {
        fprintf(stderr, "p2_fair_lock: sub channel waited %d main jobs\n", worst);
        return 1;
    }
    printf("p2_fair_lock: OK (64 hand-overs, worst wait %d job)\n", worst);
    return 0;
}
