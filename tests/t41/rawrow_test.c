/* T41 IMP_ISP_RAW_RowControl (src/t40/openimp_t41_rawrow.c, #1385) against a
 * fake ISP driver: vendor 1.2.5 return codes and check order, the 36-byte
 * payload of tuning control 0x80000a9, "iraw"/"oraw" rmem blocks (size
 * w*h*(dtype+1), reuse, free), the RAW file read and out_vaddr (host test,
 * needs the vendor T41 headers via T41_HEADERS). */
#include <assert.h>
#include <errno.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include <imp/imp_isp.h>

#include "dma_alloc.h"
#include "openimp_t41_rawrow.h"

typedef struct { int32_t vinum, is_get; uint32_t id; uintptr_t payload; } Req;

static int isp_open = 1, tuning_on = 1, alloc_fail, ctl_fail, allocs, frees;
static uint32_t ctl_seen[16][9];
static int ctl_n, ctl_vinum;
static char rmem[2][64 * 32 * 2];
static int rmem_next;
static char tag_seen[16][8];
#define PHYS 0x03000000U

int OpenIMP_P1_TuningEnabled(void) { return tuning_on; }
int OpenIMP_P1_IspIsOpen(void) { return isp_open; }

int OpenIMP_P1_TuningWaitIOCtl(uint32_t command, void *argument)
{
    const Req *req = argument;

    assert(command == 0xc0105435U);
    assert(req->is_get == 0 && req->id == 0x080000a9U);
    ctl_vinum = req->vinum;
    memcpy(ctl_seen[ctl_n++], (void *)req->payload, 36);
    if (ctl_fail) {
        errno = EPERM;
        return -1;
    }
    return 0;
}

int DMA_AllocDescriptor(IMPDMABufferInfo *info, int size, const char *tag)
{
    if (alloc_fail || size <= 0 || (size_t)size > sizeof(rmem[0]))
        return -1;
    snprintf(tag_seen[allocs], sizeof(tag_seen[0]), "%s", tag);
    info->virt_addr = (uint32_t)(uintptr_t)rmem[rmem_next];
    info->phys_addr = PHYS + (uint32_t)rmem_next * 0x10000U;
    info->size = (uint32_t)size;
    rmem_next ^= 1;
    allocs++;
    return 0;
}

int IMP_Free(uintptr_t address) { (void)address; frees++; return 0; }

int32_t IMP_ISP_Tuning_GetSensorAttr(IMPVI_NUM num, IMPISPSENSORAttr *attr)
{
    (void)num;
    attr->width = 64;
    attr->height = 32;
    return 0;
}

static OpenIMPISPRawRowAttr a;

static void attr_reset(void)
{
    memset(&a, 0, sizeof(a));
    a.mode = IMPISP_OPS_MODE_ENABLE;
}

int main(void)
{
    char path[] = "/tmp/openimp-rawrow-XXXXXX";
    int fd = mkstemp(path);
    static char frame[64 * 32 * 2];
    unsigned i;

    assert(fd >= 0);
    for (i = 0; i < sizeof(frame); i++)
        frame[i] = (char)(i * 7 + 3);
    assert(write(fd, frame, sizeof(frame)) == (ssize_t)sizeof(frame));
    close(fd);

    /* check order and codes of the vendor function */
    attr_reset();
    isp_open = 0;
    assert(IMP_ISP_RAW_RowControl(IMPVI_MAIN, &a) == -4088);
    isp_open = 1;
    assert(IMP_ISP_RAW_RowControl(IMPVI_MAIN, NULL) == -4087);
    assert(IMP_ISP_RAW_RowControl((IMPVI_NUM)2, &a) == -4084);
    a.in_mtype = (IMPISPRawModuleType)1;
    assert(IMP_ISP_RAW_RowControl(IMPVI_MAIN, &a) == -4091);
    a.in_mtype = TISP_RAW_MODULE_START;
    a.out_mtype = (IMPISPRawModuleType)1;
    assert(IMP_ISP_RAW_RowControl(IMPVI_MAIN, &a) == -4091);
    a.out_mtype = TISP_RAW_MODULE_START;
    tuning_on = 0;
    assert(IMP_ISP_RAW_RowControl(IMPVI_MAIN, &a) == -4091);
    tuning_on = 1;
    a.in_en = a.out_en = 1;             /* read and write at once */
    assert(IMP_ISP_RAW_RowControl(IMPVI_MAIN, &a) == -4091);
    a.in_en = a.out_en = 0;             /* neither */
    assert(IMP_ISP_RAW_RowControl(IMPVI_MAIN, &a) == -4091);
    assert(ctl_n == 0 && allocs == 0);

    /* DDR -> ISP from a file: iraw block of w*h*(dtype+1), file read */
    a.in_en = 1;
    a.in_dtype = TISP_RAW_DTYPE_RAW16;
    snprintf(a.path, sizeof(a.path), "%s", "/nonexistent/raw");
    assert(IMP_ISP_RAW_RowControl(IMPVI_MAIN, &a) == -4094);
    snprintf(a.path, sizeof(a.path), "%s", path);
    assert(IMP_ISP_RAW_RowControl(IMPVI_SEC, &a) == 0);
    assert(ctl_n == 1 && ctl_vinum == 1);
    {
        const uint32_t *w = ctl_seen[0];
        char *in = (char *)(uintptr_t)(w[1] == PHYS ? (uintptr_t)rmem[0] : (uintptr_t)rmem[1]);

        assert(w[0] == 1 && w[2] == 1 && w[3] == 1 && w[4] == 0);
        assert(w[1] == PHYS || w[1] == PHYS + 0x10000U);
        assert(w[6] == 0 && w[7] == 0 && w[8] == 0);
        assert(!memcmp(in, frame, sizeof(frame)));
    }
    assert(!strcmp(tag_seen[allocs - 1], "iraw"));
    /* same file, same size: block reused, no new allocation */
    i = (unsigned)allocs;
    assert(IMP_ISP_RAW_RowControl(IMPVI_MAIN, &a) == 0);
    assert((unsigned)allocs == i && ctl_seen[1][1] == ctl_seen[0][1]);
    /* RAW8: another size, the held block is freed first */
    a.in_dtype = TISP_RAW_DTYPE_RAW8;
    i = (unsigned)frees;
    assert(IMP_ISP_RAW_RowControl(IMPVI_MAIN, &a) == 0);
    assert((unsigned)frees == i + 1 && ctl_seen[2][3] == 0);

    /* ISP -> DDR: in block freed, oraw block, out_vaddr returned */
    a.in_en = 0;
    a.out_en = 1;
    a.out_dtype = TISP_RAW_DTYPE_RAW16;
    i = (unsigned)frees;
    assert(IMP_ISP_RAW_RowControl(IMPVI_MAIN, &a) == 0);
    assert((unsigned)frees == i + 1);
    assert(!strcmp(tag_seen[allocs - 1], "oraw"));
    {
        const uint32_t *w = ctl_seen[ctl_n - 1];

        assert(w[0] == 1 && w[1] == 0 && w[2] == 0 && w[6] == 1 && w[7] == 1);
        assert(w[5] == PHYS || w[5] == PHYS + 0x10000U);
        assert(a.out_vaddr == (uint32_t)(uintptr_t)rmem[w[5] == PHYS ? 0 : 1]);
    }

    /* stop: control only, the blocks stay for the caller */
    a.mode = IMPISP_OPS_MODE_DISABLE;
    i = (unsigned)frees;
    assert(IMP_ISP_RAW_RowControl(IMPVI_MAIN, &a) == 0);
    assert((unsigned)frees == i);
    assert(ctl_seen[ctl_n - 1][0] == 0 && ctl_seen[ctl_n - 1][5] == a.out_vaddr);

    /* rmem full and a refused control */
    a.mode = IMPISP_OPS_MODE_ENABLE;
    a.out_dtype = TISP_RAW_DTYPE_RAW8;  /* other size: new block */
    alloc_fail = 1;
    assert(IMP_ISP_RAW_RowControl(IMPVI_MAIN, &a) == -4094);
    alloc_fail = 0;
    ctl_fail = 1;
    assert(IMP_ISP_RAW_RowControl(IMPVI_MAIN, &a) == -4090);
    ctl_fail = 0;

    unlink(path);
    printf("t41 rawrow test: PASS (%d controls, %d allocs, %d frees)\n", ctl_n, allocs, frees);
    return 0;
}
