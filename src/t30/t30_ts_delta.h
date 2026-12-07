/* Signed timespec delta in microseconds (diagnostics). */
#ifndef T30_TS_DELTA_H
#define T30_TS_DELTA_H

#include <stdint.h>
#include <time.h>

static inline uint64_t t30_ts_delta_us(const struct timespec *t0, const struct timespec *t1)
{
    int64_t d = ((int64_t)t1->tv_sec - (int64_t)t0->tv_sec) * 1000000 +
                ((int64_t)t1->tv_nsec - (int64_t)t0->tv_nsec) / 1000;

    return d > 0 ? (uint64_t)d : 0u;
}

#endif
