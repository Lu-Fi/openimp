/*
 * IMP_System_Exit / IMP_System_Init cycles with an ISP-drawn OSD region
 * that the application never destroys (O-34).  The vendor OSDExit calls
 * IMP_OSD_Exit_ISP (T40 1.3.1 osd.c.o 0x89c, T41 1.2.5 0x74c), which frees
 * the picture pool and the region table.  So in every cycle CreateOsdRgn
 * must return handle 0 again (the handle has to equal the picture number),
 * the picture of the previous cycle must be freed, and the ninth cycle must
 * still get a region.  Built for PLATFORM_T40 and PLATFORM_T41 from
 * src/t40/openimp_p0.c + src/t40/openimp_t40_isp_osd.c.
 */
#include <assert.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <sys/mman.h>

#include <imp/imp_framesource.h>
#include <imp/imp_isp.h>
#include <imp/imp_osd.h>

#include "dma_alloc.h"

int IMP_System_Init(void);
int IMP_System_Exit(void);

#define SLOTS 16
static unsigned char (*rmem)[4096];   /* below 4 GiB: virt_addr is 32-bit */
static int used[SLOTS];
static int live, nalloc;

int DMA_AllocDescriptor(IMPDMABufferInfo *out, int size, const char *tag)
{
    int i;

    (void)tag;
    assert(size > 0 && size <= 4096);
    for (i = 0; i < SLOTS && used[i]; i++)
        ;
    if (i == SLOTS)
        return -1;
    used[i] = 1;
    live++;
    nalloc++;
    memset(out, 0, sizeof(*out));
    out->virt_addr = (uint32_t)(uintptr_t)rmem[i];
    out->phys_addr = 0x04000000U + 0x1000U * (uint32_t)i;
    out->size = (uint32_t)size;
    return 0;
}

int DMA_FreePhys(uint32_t phys)
{
    uint32_t i = (phys - 0x04000000U) / 0x1000U;

    assert(phys >= 0x04000000U && i < SLOTS && used[i]);
    used[i] = 0;
    live--;
    return 0;
}

int DMA_RmemFlushCache(void *address, uint32_t length, int direction)
{
    (void)address; (void)length; (void)direction;
    return 0;
}

int OpenIMP_P1_TuningIOCtl(uint32_t command, void *argument)
{
    (void)command; (void)argument;
    return 0;
}

int OpenIMP_P1_TuningEnabled(void);
int OpenIMP_P1_TuningEnabled(void)
{
    return 1;
}

int OpenIMP_P1_IspIOCtlOpened(uint32_t command, void *argument);
int OpenIMP_P1_IspIOCtlOpened(uint32_t command, void *argument)
{
    (void)command; (void)argument;
    return 0;
}

int IMP_FrameSource_GetChnAttr(int chn, IMPFSChnAttr *attr)
{
    (void)chn;
    memset(attr, 0, sizeof(*attr));
    attr->picWidth = 1920;
    attr->picHeight = 1080;
    return 0;
}

#if defined(PLATFORM_T41)
int OpenIMP_T41_IvdcSystemInit(void);
void OpenIMP_T41_IvdcSystemExit(void);
int OpenIMP_T41_IvdcSystemInit(void) { return 0; }
void OpenIMP_T41_IvdcSystemExit(void) {}
int32_t IMP_ISP_Tuning_SetMaskBlock(IMPVI_NUM num, IMPISPMaskBlockAttr *mask)
{
    (void)num; (void)mask;
    return 0;
}

int32_t IMP_ISP_Tuning_GetMaskBlock(IMPVI_NUM num, IMPISPMaskBlockAttr *mask)
{
    (void)num; (void)mask;
    return 0;
}
#endif

static uint8_t pic[64 * 16 * 4];

static void fill(IMPIspOsdAttrAsm *a, int handle)
{
    memset(a, 0, sizeof(*a));
    a->type = ISP_OSD_REG_PIC;
#if defined(PLATFORM_T41)
    a->stsinglepicAttr.chnOSDAttr.osd_type = IMP_ISP_PIC_ARGB_8888;
    a->stsinglepicAttr.pic.pinum = (uint8_t)handle;
#else
    a->stsinglepicAttr.osd_type = IMP_ISP_PIC_ARGB_8888;
    a->stsinglepicAttr.pic_num = handle;
#endif
    a->stsinglepicAttr.pic.osd_enable = 1;
    a->stsinglepicAttr.pic.osd_left = 16;
    a->stsinglepicAttr.pic.osd_top = 16;
    a->stsinglepicAttr.pic.osd_width = 64;
    a->stsinglepicAttr.pic.osd_height = 16;
    a->stsinglepicAttr.pic.osd_image = (char *)pic;
    a->stsinglepicAttr.pic.osd_stride = 64 * 4;
}

int main(void)
{
    IMPIspOsdAttrAsm a;
    int cycle, h;

    rmem = mmap(NULL, SLOTS * 4096, PROT_READ | PROT_WRITE,
                MAP_PRIVATE | MAP_ANONYMOUS | MAP_32BIT, -1, 0);
    assert(rmem != MAP_FAILED);
    /* room for 4 pictures: without the pool reset cycle 5 fails */
    assert(IMP_ISP_Tuning_SetOsdPoolSize(4 * 4096) == 0);
    for (cycle = 0; cycle < 9; cycle++) {
        assert(IMP_System_Init() == 0);
        h = IMP_ISP_Tuning_CreateOsdRgn(0, NULL);
        if (h != 0) {
            fprintf(stderr, "cycle %d: CreateOsdRgn returned %d, want 0\n",
                    cycle, h);
            return 1;
        }
        fill(&a, h);
        if (IMP_ISP_Tuning_SetOsdRgnAttr(0, h, &a) != 0) {
            fprintf(stderr, "cycle %d: SetOsdRgnAttr failed (%d blocks "
                    "live)\n", cycle, live);
            return 1;
        }
        assert(IMP_ISP_Tuning_ShowOsdRgn(0, h, 1) == 0);
        assert(live == 1);
        /* no DestroyOsdRgn: IMP_System_Exit has to clean up */
        assert(IMP_System_Exit() == 0);
        if (live != 0) {
            fprintf(stderr, "cycle %d: %d picture block(s) leaked by "
                    "IMP_System_Exit\n", cycle, live);
            return 1;
        }
    }
    assert(nalloc == 9);
    /* the pool size survives the exit (vendor .data variable) */
    assert(IMP_System_Init() == 0);
    h = IMP_ISP_Tuning_CreateOsdRgn(0, NULL);
    assert(h == 0);
    fill(&a, h);
    assert(IMP_ISP_Tuning_SetOsdRgnAttr(0, h, &a) == 0);
    assert(IMP_System_Exit() == 0 && live == 0);
    printf("osd exit cycle: ok\n");
    return 0;
}
