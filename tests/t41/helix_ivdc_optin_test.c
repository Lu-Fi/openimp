/* SPDX-License-Identifier: MIT */
/*
 * #1276: on the T41 the Helix JPEG path (VPU1, JPEG over IVDC) is on by
 * default since the lock fix (device-proven); OPENIMP_T41_IVDC_JPEG=0 is a
 * kill switch: OpenIMP_HelixJpeg_Available() then reports 0 and never opens
 * /dev/soc_vpu.  /dev/soc_vpu is a fake.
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
    /* kill switch: only "0" turns it off, the device is never touched */
    setenv("OPENIMP_T41_IVDC_JPEG", "0", 1);
    assert(!OpenIMP_HelixJpeg_Available());
    assert(!OpenIMP_HelixJpeg_AvailableNoWait());
    assert(vpu_opens == 0 && vpu_requests == 0);

    /* default (unset) and any other value: on, the channel is requested once */
    unsetenv("OPENIMP_T41_IVDC_JPEG");
    assert(OpenIMP_HelixJpeg_Available());
    assert(OpenIMP_HelixJpeg_Available());
    assert(OpenIMP_HelixJpeg_AvailableNoWait());
    assert(vpu_opens == 1 && vpu_requests == 1);
    setenv("OPENIMP_T41_IVDC_JPEG", "1", 1);
    assert(OpenIMP_HelixJpeg_Available());
    assert(vpu_opens == 1 && vpu_requests == 1);

    /* switched off at run time: refused at once */
    setenv("OPENIMP_T41_IVDC_JPEG", "0", 1);
    assert(!OpenIMP_HelixJpeg_Available());

    puts("t41 helix ivdc default/kill-switch test: ok");
    return 0;
}
