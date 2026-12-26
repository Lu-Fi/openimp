/**
 * IMP IVS base motion detection module
 */

#ifndef __IMP_IVS_BASE_MOVE_H__
#define __IMP_IVS_BASE_MOVE_H__

#ifdef __cplusplus
extern "C" {
#endif

#include "imp_ivs.h"

#define IMP_IVS_MOVE_MAX_ROI_CNT 52

typedef struct {
    int          skipFrameCnt;
    int          referenceNum;
    int          sadMode;
    int          sense;
    IMPFrameInfo frameInfo;
} IMP_IVS_BaseMoveParam;

typedef struct {
    int      ret;
    uint8_t *data;
    int      datalen;
/* T10/T20/T31 SDK: no member.  T40: not in the 1.3.1 header, but its libimp
 * and this one fill the 24-byte record (src/t31/openimp_t31_ivs_abi.h). */
#if (defined(PLATFORM_T21) && !defined(PLATFORM_T20)) || defined(PLATFORM_T23) || defined(PLATFORM_T30) || \
    defined(PLATFORM_T32) || defined(PLATFORM_T40) || defined(PLATFORM_T41)
    int64_t  timeStamp;     /**< Frame time stamp */
#endif
} IMP_IVS_BaseMoveOutput;

IMPIVSInterface *IMP_IVS_CreateBaseMoveInterface(IMP_IVS_BaseMoveParam *param);
void IMP_IVS_DestroyBaseMoveInterface(IMPIVSInterface *moveInterface);

#ifdef __cplusplus
}
#endif

#endif /* __IMP_IVS_BASE_MOVE_H__ */