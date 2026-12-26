/* Internal: includes openimp_abi_<soc>.h, the rest of the vendor interface of the SoC (#2311, #2316).
 * imp_<module>.h defines OPENIMP_ABI_PART_IMP_<MODULE> and includes this file; no include guard on purpose.
 * Not for the library sources and tests, see OPENIMP_NO_ABI_EXT in imp_common.h. */
#if defined(OPENIMP_NO_ABI_EXT)
#elif defined(PLATFORM_T10)
#include "openimp_abi_t10.h"
#elif defined(PLATFORM_T20)
#include "openimp_abi_t20.h"
#elif defined(PLATFORM_T21)
#include "openimp_abi_t21.h"
#elif defined(PLATFORM_T23)
#include "openimp_abi_t23.h"
#elif defined(PLATFORM_T30)
#include "openimp_abi_t30.h"
#elif defined(PLATFORM_T31)
#include "openimp_abi_t31.h"
#elif defined(PLATFORM_T33)
#include "openimp_abi_t33.h"
#elif defined(PLATFORM_T32)
#include "openimp_abi_t32.h"
#elif defined(PLATFORM_T40)
#include "openimp_abi_t40.h"
#elif defined(PLATFORM_T41)
#ifndef OPENIMP_T41_OSD_RGN_ATTR
#define OPENIMP_T41_OSD_RGN_ATTR 256
#endif
#if OPENIMP_T41_OSD_RGN_ATTR == 432
#include "openimp_abi_t41l.h"
#else
#include "openimp_abi_t41.h"
#endif
#endif
