/* O-10: the IPU path of the shared OSD (src/t23/openimp_t23_osd.c, built for
 * T40 here; T23 / T32 / T41 share the code) must come back after a failed
 * open("/dev/ipu") and after T23_OSD_IPU_MAX_ERRORS failed IPU jobs, and
 * must close /dev/ipu when the last group is destroyed (vendor ipu_deinit in
 * IMP_OSD_DestroyGroup, T23 1.3.0 0x2628).  /dev/ipu is faked through
 * --wrap=open,close,ioctl; one COVER region (privacy mask) is drawn.
 * The old code kept the IPU off for the whole process and never closed it. */
#include <assert.h>
#include <errno.h>
#include <fcntl.h>
#include <stdarg.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <sys/mman.h>
#include <unistd.h>

#include "t23/openimp_t23_osd.h"
#include "t23/openimp_t23_osd_abi.h"

/* the library's OSD API in the vendor (T23 SDK) layout */
int IMP_OSD_CreateGroup(int group);
int IMP_OSD_DestroyGroup(int group);
IMPRgnHandle IMP_OSD_CreateRgn(IMPOSDRgnAttr *attr);
int IMP_OSD_RegisterRgn(IMPRgnHandle handle, int group, IMPOSDGrpRgnAttr *attr);
int IMP_OSD_UnRegisterRgn(IMPRgnHandle handle, int group);
int IMP_OSD_Start(int group);

#if __has_include("t23/openimp_t23_osd_ipu.h")
#include "t23/openimp_t23_osd_ipu.h"
#define RETRY T23_OSD_IPU_RETRY_FRAMES
#define MAXERR T23_OSD_IPU_MAX_ERRORS
#else
#define RETRY 50
#define MAXERR 10
#endif

#define FAKE_FD 977

static int open_fail, opens, closes, ioctl_fail, jobs, fd_open;

int __real_open(const char *path, int flags, ...);
int __real_close(int fd);
int __real_ioctl(int fd, unsigned long req, void *arg);

int __wrap_open(const char *path, int flags, ...)
{
    va_list ap;
    int mode;

    if (path && !strcmp(path, "/dev/ipu")) {
        opens++;
        if (open_fail) {
            open_fail--;
            errno = ENODEV;
            return -1;
        }
        assert(!fd_open);
        fd_open = 1;
        return FAKE_FD;
    }
    va_start(ap, flags);
    mode = va_arg(ap, int);
    va_end(ap);
    return __real_open(path, flags, mode);
}

int __wrap_close(int fd)
{
    if (fd == FAKE_FD) {
        assert(fd_open);
        fd_open = 0;
        closes++;
        return 0;
    }
    return __real_close(fd);
}

int __wrap_ioctl(int fd, unsigned long req, void *arg)
{
    if (fd == FAKE_FD) {
        assert(fd_open);
        if (ioctl_fail) {
            ioctl_fail--;
            errno = EIO;
            return -1;
        }
        jobs++;
        return 0;
    }
    return __real_ioctl(fd, req, arg);
}

/* the rmem helpers of the library, not linked here */
int DMA_RmemFlushCache(void *addr, uint32_t size, int dir)
{
    (void)addr; (void)size; (void)dir;
    return 0;
}

static uint8_t fi[0x40];

static void frame(void)
{
    openimp_t23_osd_apply(0, fi);
}

/* frames until the covers are drawn again, at most `max` */
static int frames_until_job(int max)
{
    int n, j = jobs;

    for (n = 1; n <= max; n++) {
        frame();
        if (jobs > j)
            return n;
    }
    return -1;
}

#if __has_include("t23/openimp_t23_osd_ipu.h")
static int u_fail = 1, u_fd = 5, u_closed;
static int u_open(void) { return u_fail ? -1 : u_fd; }
static void u_close(int fd) { assert(fd == u_fd); u_closed++; }

/* the state helper alone: one warning per outage, one note on recovery */
static void unit(void)
{
    struct t23_osd_ipu s = T23_OSD_IPU_INIT;
    int ev, i, down = 0, back = 0;

    for (i = 0; i < 5 * (RETRY + 1); i++) {
        (void)t23_osd_ipu_get(&s, u_open, &ev);
        down += ev == T23_OSD_IPU_WENT_DOWN;
    }
    assert(down == 1);
    u_fail = 0;
    for (i = 0; i <= RETRY && t23_osd_ipu_get(&s, u_open, &ev) < 0; i++)
        ;
    assert(s.fd == u_fd);
    assert(!t23_osd_ipu_done(&s, 0, u_close, &ev) && ev == T23_OSD_IPU_CAME_BACK);
    assert(!t23_osd_ipu_done(&s, 0, u_close, &ev) && ev == T23_OSD_IPU_OK);
    for (i = 1; i < MAXERR; i++)
        assert(!t23_osd_ipu_done(&s, -1, u_close, &ev) && ev == T23_OSD_IPU_OK);
    assert(t23_osd_ipu_done(&s, -1, u_close, &ev) == 1 && ev == T23_OSD_IPU_WENT_DOWN);
    assert(u_closed == 1 && s.fd == -1 && s.backoff == RETRY);
    t23_osd_ipu_rearm(&s);
    assert(t23_osd_ipu_get(&s, u_open, &ev) == u_fd);
    (void)t23_osd_ipu_done(&s, 0, u_close, &ev);
    back += ev == T23_OSD_IPU_CAME_BACK;
    assert(back == 1);
    t23_osd_ipu_release(&s, u_close);
    assert(u_closed == 2 && s.fd == -1);
}
#endif

int main(void)
{
    IMPOSDRgnAttr ra;
    IMPOSDGrpRgnAttr ga;
    IMPRgnHandle h;
    uint32_t w = 64, hgt = 32, phys = 0x2000000u, virt;
    uint8_t *buf;
    int n, i;

    setvbuf(stdout, NULL, _IONBF, 0);
#if __has_include("t23/openimp_t23_osd_ipu.h")
    unit();
#endif
    buf = mmap(NULL, 0x10000, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS | MAP_32BIT, -1, 0);
    assert(buf != MAP_FAILED);
    virt = (uint32_t)(uintptr_t)buf;
    memcpy(fi + 0x08, &w, 4);
    memcpy(fi + 0x0c, &hgt, 4);
    memcpy(fi + 0x18, &phys, 4);
    memcpy(fi + 0x1c, &virt, 4);

    assert(IMP_OSD_CreateGroup(0) == 0);
    memset(&ra, 0, sizeof(ra));
    ra.type = OSD_REG_COVER;
    ra.rect.p0.x = 0;
    ra.rect.p0.y = 0;
    ra.rect.p1.x = 15;
    ra.rect.p1.y = 15;
    ra.data.coverData.color = 0xff000000u;
    h = IMP_OSD_CreateRgn(&ra);
    assert(h >= 0);
    memset(&ga, 0, sizeof(ga));
    ga.show = 1;
    ga.scalex = ga.scaley = 1.0f;
    ga.layer = 1;
    assert(IMP_OSD_RegisterRgn(h, 0, &ga) == 0);
    assert(IMP_OSD_Start(0) == 0);

    /* 1. /dev/ipu fails once (late driver, transient fault): covers come
     * back within RETRY + 1 frames, one open try per retry period */
    open_fail = 1;
    n = frames_until_job(RETRY + 5);
    printf("open failure: covers back after %d frames, %d opens\n", n, opens);
    assert(n > 0 && n <= RETRY + 2 && opens == 2);

    /* 2. MAXERR failed IPU jobs in a row: fd closed, retried, back again */
    ioctl_fail = MAXERR;
    for (i = 0; i < MAXERR; i++)
        frame();
    printf("ipu errors: %d closes, fd %s\n", closes, fd_open ? "open" : "closed");
    assert(closes == 1 && !fd_open);
    n = frames_until_job(RETRY + 5);
    printf("ipu errors: covers back after %d frames\n", n);
    assert(n > 0 && n <= RETRY + 2 && fd_open);

    /* 3. fewer than MAXERR errors in a row never stop the covers */
    for (i = 0; i < 4 * MAXERR; i++) {
        ioctl_fail = MAXERR - 1;
        while (ioctl_fail)
            frame();
        frame();
    }
    assert(closes == 1 && fd_open);

    /* 4. last group destroyed: /dev/ipu closed (vendor ipu_deinit) */
    IMP_OSD_UnRegisterRgn(h, 0);
    assert(IMP_OSD_DestroyGroup(0) == 0);
    printf("destroy: %d closes, fd %s\n", closes, fd_open ? "open" : "closed");
    assert(closes == 2 && !fd_open);

    /* 5. a new group right after an outage tries the IPU at once */
    assert(IMP_OSD_CreateGroup(0) == 0);
    assert(IMP_OSD_RegisterRgn(h, 0, &ga) == 0);
    assert(IMP_OSD_Start(0) == 0);
    ioctl_fail = MAXERR;
    for (i = 0; i < MAXERR; i++)
        frame();
    assert(!fd_open);
    assert(IMP_OSD_UnRegisterRgn(h, 0) == 0);
    assert(IMP_OSD_DestroyGroup(0) == 0);
    assert(IMP_OSD_CreateGroup(0) == 0);
    assert(IMP_OSD_RegisterRgn(h, 0, &ga) == 0);
    assert(IMP_OSD_Start(0) == 0);
    n = frames_until_job(3);
    printf("re-create: covers after %d frames\n", n);
    assert(n == 1);
    puts("OSD IPU retry (O-10): all checks passed");
    return 0;
}
