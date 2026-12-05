/*
 * is_support_simd128 decision of the vendor libimp (#1193), per SoC.
 * has_mxu_v2: the "ASEs implemented ... mxu_v2" line of /proc/cpuinfo;
 * cpu_id:     the vendor get_cpu_id() value;
 * closesimd:  /tmp/closesimd exists.
 * Vendor: T10/T20 3.12.0 0x120ac, T21 1.0.33 0x134cc, T23 1.3.0 0x1bc78,
 * T30 1.0.5 0x22338, T31 1.1.6 0x1d968. Without mxu_v2 only the cpu ids in
 * the per-SoC mask qualify; then /tmp/closesimd turns it off.
 */
#ifndef OPENIMP_SIMD128_H
#define OPENIMP_SIMD128_H

#include <stdint.h>

static inline int32_t openimp_simd128_decide(int has_mxu_v2, int32_t cpu_id, int closesimd)
{
    uint64_t mask;
    uint32_t id = (uint32_t)cpu_id;

#if defined(PLATFORM_T20)
    mask = 0x9ull;                     /* ids 0, 3 */
#elif defined(PLATFORM_T21) || defined(PLATFORM_T23)
    mask = 0x789ull;                   /* ids 0, 3, 7..10 */
#elif defined(PLATFORM_T30)
    mask = 0xf89ull;                   /* ids 0, 3, 7..11 */
#else
    mask = 0xff0789ull;                /* T31: ids 0, 3, 7..10, 16..23 */
#endif
    if (!has_mxu_v2 && (id >= 32u || !((mask >> id) & 1u)))
        return 0;
    return !closesimd;
}

#endif
