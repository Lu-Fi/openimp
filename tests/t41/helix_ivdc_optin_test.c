/* SPDX-License-Identifier: MIT */
/*
 * #1276: on the T41 the Helix JPEG path (VPU1, JPEG over IVDC) is opt-in.
 * Without OPENIMP_T41_IVDC_JPEG=1 OpenIMP_HelixJpeg_Available() reports 0
 * and never opens /dev/soc_vpu (the first VPU1 job hangs the device); with
 * it the channel is requested as before.  /dev/soc_vpu is a fake.
 */
#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "dma_alloc.h"
#include "t30/helix_jpeg.h"
#include "t40/openimp_t41_ivdc.h"

#define FAKE_FD 0x5a5a

static int vpu_opens;
static int vpu_requests;

int __real_open(const char *path, int flags, ...);
int __wrap_open(const char *path, int flags, ...)
{
    if (!strcmp(path, "/dev/soc_vpu")) {
        vpu_opens++;
        return FAKE_FD;
    }
    return __real_open(path, flags, 0);
}

int __real_close(int fd);
int __wrap_close(int fd)
{
    return fd == FAKE_FD ? 0 : __real_close(fd);
}

int __real_ioctl(int fd, unsigned long request, ...);
int __wrap_ioctl(int fd, unsigned long request, void *arg)
{
    if (fd != FAKE_FD)
        return __real_ioctl(fd, request, arg);
    vpu_requests++;
    return 0; /* HELIX_CHANNEL_REQUEST: channel 0 */
}

/* never reached: no job runs in this test */
int DMA_AllocDescriptor(IMPDMABufferInfo *info_out, int size, const char *tag)
{
    (void)info_out; (void)size; (void)tag;
    return -1;
}

int DMA_FreePhys(uint32_t phys_addr)
{
    (void)phys_addr;
    return 0;
}

int DMA_RmemFlushCache(void *virt_addr, uint32_t size, int dir)
{
    (void)virt_addr; (void)size; (void)dir;
    return 0;
}

int OpenIMP_T41_IvdcJpegBroken(void)
{
    return 0;
}

int main(void)
{
    /* default: refused, the device is never touched */
    unsetenv("OPENIMP_T41_IVDC_JPEG");
    assert(!OpenIMP_HelixJpeg_Available());
    assert(!OpenIMP_HelixJpeg_Available());
    assert(vpu_opens == 0 && vpu_requests == 0);

    /* only the exact value 1 enables it */
    setenv("OPENIMP_T41_IVDC_JPEG", "yes", 1);
    assert(!OpenIMP_HelixJpeg_Available());
    setenv("OPENIMP_T41_IVDC_JPEG", "0", 1);
    assert(!OpenIMP_HelixJpeg_Available());
    assert(vpu_opens == 0 && vpu_requests == 0);

    /* opt-in: the channel is requested once, as before #1276 */
    setenv("OPENIMP_T41_IVDC_JPEG", "1", 1);
    assert(OpenIMP_HelixJpeg_Available());
    assert(OpenIMP_HelixJpeg_Available());
    assert(vpu_opens == 1 && vpu_requests == 1);

    /* switched off again at run time: refused at once */
    unsetenv("OPENIMP_T41_IVDC_JPEG");
    assert(!OpenIMP_HelixJpeg_Available());

    puts("t41 helix ivdc opt-in test: ok");
    return 0;
}
