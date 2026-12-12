/*
 * T41 IMP_ISP_RAW_RowControl (openimp #1385): exported by the vendor libimp
 * T41 1.2.5 but not declared in its header.  Attribute layout as the vendor
 * code reads it (96 bytes on the target); needs the vendor T41 imp_isp.h.
 */
#ifndef OPENIMP_T41_RAWROW_H
#define OPENIMP_T41_RAWROW_H

#include <stdint.h>
#include <imp/imp_isp.h>

typedef struct {
    IMPISPOpsMode mode;                 /*  0: ENABLE starts, DISABLE stops */
    char path[64];                      /*  4: RAW file fed to the ISP (in) */
    uint32_t in_en;                     /* 68: 1 = DDR -> ISP from path */
    IMPISPRawDataType in_dtype;         /* 72 */
    IMPISPRawModuleType in_mtype;       /* 76: TISP_RAW_MODULE_START only */
    uint32_t out_vaddr;                 /* 80: out: frame the ISP wrote */
    uint32_t out_en;                    /* 84: 1 = ISP -> DDR */
    IMPISPRawDataType out_dtype;        /* 88 */
    IMPISPRawModuleType out_mtype;      /* 92: TISP_RAW_MODULE_START only */
} OpenIMPISPRawRowAttr;

int32_t IMP_ISP_RAW_RowControl(IMPVI_NUM num, OpenIMPISPRawRowAttr *attr);

#endif
