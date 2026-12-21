/* T32/T33 frame time stamp from the DQBUF buffer (#1655) */
#ifndef OPENIMP_T32_FS_TS_H
#define OPENIMP_T32_FS_TS_H

#include <stdint.h>

/*
 * Vendor 2.2.0 libimp frame thread (0x11a9b8..0x11aa38): DQBUF timestamp
 * w5 (sec) * 1000000 + w6 (usec), signed 64 bit, minus the system time base
 * (the system_gettime / system_rebasetime global), stored as timeStamp.
 * The driver stamps the buffer at frame done with the raw monotonic clock,
 * the clock of IMP_System_GetTimeStamp.
 */
static inline int64_t t32_fs_dqbuf_ts(uint32_t sec, uint32_t usec, int64_t base)
{
    return (int64_t)(int32_t)sec * 1000000 + (int64_t)(int32_t)usec - base;
}

int64_t OpenIMP_T32_TimeStampBase(void);

#endif
