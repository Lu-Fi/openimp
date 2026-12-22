/* T40 frame time stamp from the DQBUF buffer (#1667) */
#ifndef OPENIMP_P1_TS_H
#define OPENIMP_P1_TS_H

#include <stdint.h>

/*
 * Vendor T40 1.3.1 libimp.a framesource_tseries.c.o get_frame +0xfe0..0x1024:
 * DQBUF timestamp w5 (sec, signed madd by 1000000) + w6 (usec, sign-extended)
 * minus timestamp_base, stored at frame +40/+44. The ko stamps the buffer at
 * frame done with the raw monotonic clock, the clock of IMP_System_GetTimeStamp.
 */
static inline int64_t p1_dqbuf_ts(uint32_t sec, uint32_t usec, int64_t base)
{
    return (int64_t)(int32_t)sec * 1000000 + (int64_t)(int32_t)usec - base;
}

int64_t OpenIMP_P0_TimeStampBase(void);

#endif
