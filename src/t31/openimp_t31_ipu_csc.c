/*
 * ipu_csc_nv12_to_rgba: the stock libimp helper the vendor IVS plugin
 * libpersonDet_inf.so imports (T21 1.0.33 0x78340 = T31 1.1.6 0xbea2c, the
 * only two vendor libimp that define it; #1193).
 *
 * The vendor function is a thin wrapper around the IPU hardware (/dev/ipu):
 *   ipu_init()                       open("/dev/ipu", O_RDWR), once
 *   struct ipu_param p = {           (the 0x98-byte jz_ipu_v13 struct also
 *     .cmd = 16,                      used by the OSD path)
 *     .bg_w = w, .bg_h = h,
 *     .bg_fmt = 0x18 (NV12), .bg_buf_p = src_phys,
 *     .out_fmt = 1,
 *     .ch[0].buf_p = dst_phys };
 *   ioctl(fd, IOCTL_IPU_BUF_FLUSH_CACHE 0x20004976, {ipu_vbuf, 1 MiB});
 *   ioctl(fd, IOCTL_IPU_START           0x2000496a, &p);
 *   ioctl(fd, IOCTL_IPU_BUF_FLUSH_CACHE 0x20004976, {ipu_vbuf, 1 MiB});
 * under the process-wide ipu_mutex; -1 when open or any ioctl fails.
 * The conversion itself is done by the hardware, so there is no software
 * colour matrix to reproduce: this is the same hardware call.
 *
 * Differences to the vendor (not visible in the result):
 *  - the vendor leaves the unused ipu_param words uninitialised (stack);
 *    they are zeroed here.
 *  - the vendor flushes 1 MiB at its OSD pool (ipu_vbuf), which does not
 *    cover the caller's buffers. OpenIMP has no such pool; it writes back
 *    and invalidates the two real buffers (src before, dst before and after)
 *    when they are rmem, which is what the flush is there for.
 */

#include <fcntl.h>
#include <pthread.h>
#include <stdint.h>
#include <string.h>
#include <sys/ioctl.h>
#include <unistd.h>

#include "dma_alloc.h"
#include "imp_log_int.h"

#define IPU_START           0x2000496aUL   /* _IO('I', 106) */
#define IPU_CMD_CSC         16u
#define IPU_FMT_NV12        0x18u
#define IPU_FMT_RGBA        1u

struct ipu_csc_ch {
    uint32_t fmt, para, bak_argb, pos_x, pos_y, src_w, src_h, buf_p;
};

struct ipu_csc_param {
    uint32_t cmd, bg_w, bg_h, bg_fmt, bg_buf_p, out_fmt;
    struct ipu_csc_ch ch[4];
};
_Static_assert(sizeof(struct ipu_csc_param) == 0x98, "jz_ipu_v13 struct ipu_param");

static pthread_mutex_t ipu_csc_mutex = PTHREAD_MUTEX_INITIALIZER;
static int ipu_csc_fd = -1;

/* testable core: the ioctl/open/flush seams are plain libc / dma_alloc calls */
int ipu_csc_nv12_to_rgba(uint32_t src_phys, uint32_t dst_phys, int width, int height)
{
    struct ipu_csc_param p;
    uint32_t w = (uint32_t)width, h = (uint32_t)height;
    void *src_v, *dst_v;
    int ret = -1;

    pthread_mutex_lock(&ipu_csc_mutex);
    if (ipu_csc_fd < 0) {
        ipu_csc_fd = open("/dev/ipu", O_RDWR | O_CLOEXEC);
        if (ipu_csc_fd < 0) {
            IMP_LOG_ERR("IPU", "ipu: Cann't open /dev/ipu");
            IMP_LOG_ERR("IPU", "ipu: error ipu_init ret = %d", ipu_csc_fd);
            goto out;
        }
    }

    memset(&p, 0, sizeof(p));
    p.cmd = IPU_CMD_CSC;
    p.bg_w = w;
    p.bg_h = h;
    p.bg_fmt = IPU_FMT_NV12;
    p.bg_buf_p = src_phys;
    p.out_fmt = IPU_FMT_RGBA;
    p.ch[0].buf_p = dst_phys;

    src_v = DMA_PhysToVirt(src_phys);
    dst_v = DMA_PhysToVirt(dst_phys);
    if (src_v)
        DMA_RmemFlushCache(src_v, w * h + w * h / 2u, 0);
    if (dst_v)
        DMA_RmemFlushCache(dst_v, w * h * 4u, 0);

    if (ioctl(ipu_csc_fd, IPU_START, &p) < 0) {
        IMP_LOG_ERR("IPU", "ipu: csc IOCTL_IPU_START error");
        goto out;
    }
    if (dst_v)
        DMA_RmemFlushCache(dst_v, w * h * 4u, 0);
    ret = 0;
out:
    pthread_mutex_unlock(&ipu_csc_mutex);
    return ret;
}
