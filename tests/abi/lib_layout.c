/*
 * The public OSD / IVS types against the private ABI headers the library is
 * compiled with (#2311): built once with include/imp (PUBLIC) and once with
 * src/t23 / src/t31 *_osd_abi.h + openimp_t31_ivs_abi.h; the two tables must
 * be equal.  T40 / T41: the size and mosaicAttr offset the library serves to
 * the caller (#2315), not its internal type.
 */
#include <stddef.h>
#include <stdint.h>

#if defined(PLATFORM_T23) || defined(PLATFORM_T32) || defined(PLATFORM_T40) || defined(PLATFORM_T41)
#define NEW_OSD 1
#else
#define NEW_OSD 0
#endif

#if defined(PUBLIC)
#include <imp/imp_osd.h>
#include <imp/imp_ivs_move.h>
#include <imp/imp_ivs_base_move.h>
#ifndef TABLE
#define TABLE pub_layout
#endif
#define RGN_SIZE sizeof(IMPOSDRgnAttr)
#define RGN_MOSAIC offsetof(IMPOSDRgnAttr, mosaicAttr)
#else
#include "t31/openimp_t31_ivs_abi.h"
#ifndef TABLE
#define TABLE lib_layout
#endif
#if NEW_OSD
#include "t23/openimp_t23_osd_abi.h"
#else
#include "t31/openimp_t31_osd_abi.h"
#endif
#if defined(T23_OSD_RGN_ATTR_SHORT) && T23_OSD_RGN_ATTR_SHORT
#define RGN_SIZE T23_OSD_RGN_ATTR_SHORT_SIZE
#define RGN_MOSAIC T23_OSD_RGN_ATTR_SHORT_MOSAIC
#else
#define RGN_SIZE sizeof(IMPOSDRgnAttr)
#define RGN_MOSAIC offsetof(IMPOSDRgnAttr, mosaicAttr)
#endif
#endif

/* The library's T40 draw block is an opaque o32 block and its T40 / T41 served sizes are o32 sums: those rows need the
 * o32 compiler. */
const struct { const char *name; size_t value; } TABLE[] = {
#if !defined(HOST64) || !(defined(PLATFORM_T40) || defined(PLATFORM_T41))
    { "IMPOSDRgnAttr", RGN_SIZE },
#endif
    { "IMPOSDRgnAttr.rect", offsetof(IMPOSDRgnAttr, rect) },
    { "IMPOSDRgnAttr.fmt", offsetof(IMPOSDRgnAttr, fmt) },
    { "IMPOSDRgnAttr.data", offsetof(IMPOSDRgnAttr, data) },
    { "IMPOSDRgnAttrData", sizeof(IMPOSDRgnAttrData) },
#if NEW_OSD
    { "IMPOSDRgnAttr.line", offsetof(IMPOSDRgnAttr, line) },
    { "IMPOSDRgnAttr.osdispdraw", offsetof(IMPOSDRgnAttr, osdispdraw) },
#if !defined(PLATFORM_T40) || !defined(HOST64)
    { "IMPOSDRgnAttr.fontData", offsetof(IMPOSDRgnAttr, fontData) },
    { "IMPOSDRgnAttr.mosaicAttr", RGN_MOSAIC },
#endif
#endif
    { "IMPOSDGrpRgnAttr", sizeof(IMPOSDGrpRgnAttr) },
    { "IMPOSDGrpRgnAttr.layer", offsetof(IMPOSDGrpRgnAttr, layer) },
#if !defined(HOST64) || !NEW_OSD                     /* IMPFrameInfo.pool: a pointer here, a word there */
    { "IMP_IVS_MoveParam", sizeof(IMP_IVS_MoveParam) },
    { "IMP_IVS_MoveParam.frameInfo", offsetof(IMP_IVS_MoveParam, frameInfo) },
    { "IMP_IVS_MoveParam.roiRect", offsetof(IMP_IVS_MoveParam, roiRect) },
    { "IMP_IVS_MoveParam.roiRectCnt", offsetof(IMP_IVS_MoveParam, roiRectCnt) },
    { "IMP_IVS_BaseMoveParam", sizeof(IMP_IVS_BaseMoveParam) },
#endif
    { "IMP_IVS_MoveOutput", sizeof(IMP_IVS_MoveOutput) },
    { "IMP_IVS_BaseMoveOutput", sizeof(IMP_IVS_BaseMoveOutput) },
    { 0, 0 },
};
