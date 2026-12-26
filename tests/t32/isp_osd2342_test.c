/*
 * isp_osd2342_test - ISP-drawn OSD regions of T32 / T33
 * (src/t32/openimp_t32_isp_osd.c, vendor headers), #2342:
 *   O-28  a region of sensor 1 is sent to sensor 1 before its first Show
 *   O-29  DestroyRgn_ISP hides a shown region whose attribute was set again
 *   O-30  UpdateRgnAttrData_ISP with a NULL picture returns -1
 */
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include <imp/imp_framesource.h>
#include <imp/imp_isp.h>
#include <imp/imp_osd.h>

#include "dma_alloc.h"
#include "../fake_rmem.h"

int IMP_OSD_Init_ISP(void);
void IMP_OSD_Exit_ISP(void);
int IMP_OSD_SetPoolSize_ISP(int size);
int IMP_OSD_CreateRgn_ISP(int chn, IMPIspOsdAttrAsm *attr);
int IMP_OSD_SetRgnAttr_PicISP(int chn, int handle, IMPIspOsdAttrAsm *attr);
int IMP_OSD_ShowRgn_ISP(int chn, int handle, int showFlag);
int IMP_OSD_DestroyRgn_ISP(int chn, int handle);
int IMP_OSD_UpdateRgnAttrData_ISP(int chn, int handle, IMPIspOsdAttrAsm *attr);

static int failures;
#define CHECK(cond) do { \
        if (!(cond)) { \
            failures++; \
            fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond); \
        } \
    } while (0)

#define POOL 65536
static void *pool;
static int block_calls[2], attr_calls[2], enabled[2][8];

int DMA_AllocDescriptor(IMPDMABufferInfo *out, int size, const char *tag)
{
    (void)tag;
    CHECK(size <= POOL);
    if (!pool)
        pool = fake_rmem_map(POOL);
    memset(out, 0, sizeof(*out));
    out->virt_addr = (uint32_t)(uintptr_t)pool;
    out->phys_addr = 0x04000000u;
    out->size = (uint32_t)size;
    return 0;
}

int DMA_FreePhys(uint32_t phys) { (void)phys; return 0; }

int IMP_FrameSource_GetChnAttr(int chn, IMPFSChnAttr *attr)
{
    (void)chn;
    memset(attr, 0, sizeof(*attr));
    attr->picWidth = 640;
    attr->picHeight = 360;
    return 0;
}

int32_t IMP_ISP_Tuning_SetOSDAttr(IMPVI_NUM num, IMPISPOSDAttr *attr)
{
    (void)attr;
    attr_calls[num]++;
    return 0;
}

int32_t IMP_ISP_Tuning_SetOSDBlock(IMPVI_NUM num, IMPISPOSDBlockAttr *attr)
{
    block_calls[num]++;
    enabled[num][attr->pinum & 7] = attr->osd_enable;
    return 0;
}

static void picture(IMPIspOsdAttrAsm *a, int handle, char *data)
{
    memset(a, 0, sizeof(*a));
    a->type = ISP_OSD_REG_PIC;
    a->stsinglepicAttr.pic.pinum = (uint8_t)handle;
    a->stsinglepicAttr.pic.osd_left = (uint16_t)(handle * 64);
    a->stsinglepicAttr.pic.osd_width = 16;
    a->stsinglepicAttr.pic.osd_height = 16;
    a->stsinglepicAttr.pic.osd_stride = 64;
    a->stsinglepicAttr.pic.osd_image = data;
}

int main(void)
{
    static char data[64 * 16];
    IMPIspOsdAttrAsm a;

    CHECK(IMP_OSD_SetPoolSize_ISP(POOL) == 0);
    CHECK(IMP_OSD_Init_ISP() == 0);

    /* sensor 1: region 0 has its picture, region 1 is shown first */
    CHECK(IMP_OSD_CreateRgn_ISP(1, NULL) == 0);
    CHECK(IMP_OSD_CreateRgn_ISP(1, NULL) == 1);
    picture(&a, 0, data);
    CHECK(IMP_OSD_SetRgnAttr_PicISP(1, 0, &a) == 0);
    CHECK(IMP_OSD_UpdateRgnAttrData_ISP(1, 0, &a) == 0);
    picture(&a, 1, data);
    CHECK(IMP_OSD_SetRgnAttr_PicISP(1, 1, &a) == 0);
    CHECK(IMP_OSD_ShowRgn_ISP(1, 1, 1) == 0);
    CHECK(block_calls[0] == 0 && attr_calls[0] == 0);
    CHECK(block_calls[1] == 2 && attr_calls[1] == 3);

    /* set again while shown, then destroyed: hidden first */
    CHECK(enabled[1][1] == 1);
    CHECK(IMP_OSD_SetRgnAttr_PicISP(1, 1, &a) == 0);
    CHECK(IMP_OSD_DestroyRgn_ISP(1, 1) == 0);
    CHECK(enabled[1][1] == 0);

    a.stsinglepicAttr.pic.osd_image = NULL;
    CHECK(IMP_OSD_UpdateRgnAttrData_ISP(1, 0, &a) == -1);
    CHECK(IMP_OSD_DestroyRgn_ISP(1, 0) == 0);
    IMP_OSD_Exit_ISP();
    if (failures)
        return 1;
    printf("isp osd (T32 / T33): sensor of an unshown region, hide on destroy, NULL picture OK\n");
    return 0;
}
