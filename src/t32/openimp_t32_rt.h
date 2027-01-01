/*
 * T32 / T33: the capture and encoder threads run SCHED_RR at the highest priority (#1823), as in the vendor libraries:
 * AllocModule's thread ("Framesource-N", "Encoder-N") calls pthread_setschedparam(self, SCHED_RR,
 * sched_get_priority_max(SCHED_RR)) first (T32 2.2.0 0x26b08..0x26b84, T33 2.0.2.1 the same at 0x2ace8).  With the
 * normal policy the network stack sending the last big picture takes the CPU from the thread the engine waits for.
 * Without the right to do so (no root) the thread keeps the normal policy.
 */
#ifndef OPENIMP_T32_RT_H
#define OPENIMP_T32_RT_H

#include <pthread.h>
#include <sched.h>

static inline void t32_thread_rt(void)
{
    struct sched_param sp = { .sched_priority = sched_get_priority_max(SCHED_RR) };

    (void)pthread_setschedparam(pthread_self(), SCHED_RR, &sp);
}

#endif
