/*
 * T33: IMPISPModuleCtl word <-> TOP bypass word of the ISP (#2617).
 * The public union has the T32 bit order; the T33 TOP word has one more bit after GIB, so all later modules sit one bit
 * higher.  Vendor libimp 2.0.2.1 converts in the library (device word 0 == 1, get_cpu_id 13..21): Set 0x11270c..0x1127d4,
 * Get 0x112d58..0x112e0c.  The driver takes and returns the TOP word.
 */
#ifndef OPENIMP_T33_MODCTL_H
#define OPENIMP_T33_MODCTL_H

#include <stdint.h>

#define T33_MC_TOP_SET   0x001fffffu    /* TOP bits a Set writes: API 0, GIB twice, API 2..19 one bit up */

/* API bits 20 (DECMP) and up do not reach the TOP word.  cur = the running TOP word: its bits from 21 up stay (the vendor
 * leaves them as uninitialised stack, and the driver takes bit 21, DECMP). */
static inline uint32_t t33_modctl_to_top(uint32_t api, uint32_t cur)
{
    return (cur & ~T33_MC_TOP_SET) | (api & 3u) | ((api & 0x000ffffeu) << 1);
}

/* API bits 20 and 23..31 keep what the caller had; 21 and 22 always read 1, as the vendor */
static inline uint32_t t33_modctl_from_top(uint32_t top, uint32_t user)
{
    return (user & 0xff900000u) | 0x00600000u | (top & 1u) | ((top & 6u) == 6u ? 2u : 0) | ((top >> 1) & 0x000ffffcu);
}

#endif
