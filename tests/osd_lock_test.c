/* #2457: OSD of T10 / T20 / T21 / T30 / T31 (openimp_t31_services.c), and with
 * -DOSD_T23 #2466: T23 / T32 / T33 / T40 / T41 (openimp_t23_osd.c; T33 has no
 * IPU, its job stands in a cache flush).
 *   api      512 handles and the vendor's return codes
 *   groups   a region in several groups, each with its own attribute (#2467)
 *   order    regions of one layer are drawn in the order of registration (#2489)
 *   scale    (T10 - T31) scalex / scaley of lines and rectangles
 *   ts       SetRgnAttrWithTimestamp: the attribute of the picture's time (#2723)
 *   parked   an IPU job of group 0 stands in the ioctl: OSD calls and the
 *            picture of group 1 do not wait for a lock (event based)
 *   pinned   the second bitmap update during one job waits for that job
 *   foreign  (T23 family) a call that takes a picture in the caller's memory
 *            away returns after the last job that reads it
 *   noheap   (T23 family) a mask moves without heap memory too
 *   stress   covers move, bitmaps change, jobs fail and groups come and go
 *            while three threads draw: a mask is in every picture, complete, at
 *            one of its two places, and no bitmap is torn; the regions are in
 *            two groups, one thread draws group 0, the other group 1
 * "--bench": hold time of the OSD lock with a 2 ms IPU job. */
#include <errno.h>
#include <pthread.h>
#include <sched.h>
#include <stdarg.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>
#include <fcntl.h>
#include <sys/ioctl.h>

static int hook_lock(pthread_mutex_t *m), hook_unlock(pthread_mutex_t *m);
static int hook_wait(pthread_cond_t *c, pthread_mutex_t *m);
static int hook_ioctl(int fd, unsigned long req, void *arg);
static int hook_open(const char *path, int flags), hook_close(int fd);
#define pthread_mutex_lock hook_lock
#define pthread_mutex_unlock hook_unlock
#define pthread_cond_wait hook_wait
#define ioctl hook_ioctl
#define open(p, f) hook_open(p, f)
#define close hook_close
#define malloc hook_malloc
static void *hook_malloc(size_t n);
#ifndef OSD_SRC
#if defined(OSD_T23)
#define OSD_SRC "../src/t23/openimp_t23_osd.c"
#else
#define OSD_SRC "../src/t31/openimp_t31_services.c"
#endif
#endif
#include OSD_SRC
#undef pthread_mutex_lock
#undef pthread_mutex_unlock
#undef pthread_cond_wait
#undef ioctl
#undef open
#undef close
#undef malloc
#include "fake_rmem.h"

#if defined(OSD_T23)
#define ipu_param t23_ipu_param
#define IPU_START T23_IPU_START
#define PIX_BGRA T23_OSD_PIX_BGRA
#define GROUPS T23_OSD_GROUPS
#define REGIONS T23_OSD_REGIONS
#define osd_exit openimp_t23_osd_exit
#define FOREIGN 0x80000000u         /* bus address of the caller's memory */
#if defined(PLATFORM_T33)
#define NO_IPU 1
#endif
static int destroy_rgn(int h)       /* void here */
{
    IMP_OSD_DestroyRgn(h);
    return 0;
}
#define IMP_OSD_DestroyRgn destroy_rgn
#else
#define ipu_param t31_ipu_param
#define IPU_START T31_IPU_START
#define PIX_BGRA T31_OSD_PIX_BGRA
#define GROUPS T31_OSD_GROUPS
#define REGIONS T31_OSD_REGIONS
#define osd_exit openimp_t31_osd_exit
#endif
#ifndef NO_IPU
#define NO_IPU 0
#endif

#define W 64
#define H 64
#define SIZE (W * H * 3 / 2)
#define PICS 3
#define PHYS 0x02000000u            /* + picture * 1 MiB */
#define STALL_S 600                 /* no picture for so long = a hang; no limit for the run */
#define BMP 16                      /* bitmap edge */

static uint8_t *pic[PICS];
static pthread_mutex_t gate = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t gate_cond = PTHREAD_COND_INITIALIZER;
static int parked, let_go, waiting, updated;    /* under gate */
static int no_wait, bench, fail_every, jobs, fd_open;
static __thread int park_me, in_osd, cpu_pic;   /* cpu_pic: T33, picture + 1 */
static int in_pic[PICS];
static uint64_t hold_max, hold_sum, holds;
static __thread uint64_t got;

int openimp_log_level;
void imp_log_emit(int prio, const char *tag, const char *fmt, ...) { (void)prio; (void)tag; (void)fmt; }

static void die(const char *what)
{
    fprintf(stderr, "FAIL: %s\n", what);
    _exit(1);
}
#define CHECK(c) do { if (!(c)) die(#c); } while (0)

static int no_heap;
static void *hook_malloc(size_t n)
{
    return no_heap ? NULL : malloc(n);
}

static uint64_t now_ns(void)
{
    struct timespec ts;

    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (uint64_t)ts.tv_sec * 1000000000ULL + (uint64_t)ts.tv_nsec;
}

static int hook_lock(pthread_mutex_t *m)
{
    if (m == &osd_lock && cpu_pic) {        /* T33: drawn */
        __atomic_sub_fetch(&in_pic[cpu_pic - 1], 1, __ATOMIC_ACQ_REL);
        cpu_pic = 0;
    }
    if (__atomic_load_n(&no_wait, __ATOMIC_ACQUIRE)) {
        if (pthread_mutex_trylock(m))
            die("a call waits for a lock while another picture is in the IPU ioctl");
    } else {
        pthread_mutex_lock(m);
    }
    if (m == &osd_lock) {
        in_osd = 1;
        got = now_ns();
    }
    return 0;
}

static void dropped(pthread_mutex_t *m)
{
    uint64_t d;

    if (m != &osd_lock)
        return;
    in_osd = 0;
    d = now_ns() - got;
    hold_sum += d;
    holds++;
    if (d > hold_max)
        hold_max = d;
}

static int hook_unlock(pthread_mutex_t *m)
{
    dropped(m);
    return pthread_mutex_unlock(m);
}

static int hook_wait(pthread_cond_t *c, pthread_mutex_t *m)
{
    if (__atomic_load_n(&no_wait, __ATOMIC_ACQUIRE))
        die("a call waits for a picture");
    dropped(m);
    pthread_mutex_lock(&gate);
    waiting = 1;
    pthread_cond_broadcast(&gate_cond);
    pthread_mutex_unlock(&gate);
    pthread_cond_wait(c, m);
    if (m == &osd_lock) {
        in_osd = 1;
        got = now_ns();
    }
    return 0;
}

static int hook_open(const char *path, int flags)
{
    int fd;

    CHECK(!strcmp(path, "/dev/ipu"));
    (void)flags;
    fd = open("/dev/null", O_RDWR);
    __atomic_add_fetch(&fd_open, 1, __ATOMIC_RELAXED);
    return fd;
}

static int hook_close(int fd)
{
    __atomic_sub_fetch(&fd_open, 1, __ATOMIC_RELAXED);
    return close(fd);
}

/* the job of this thread stands here until let_go */
static void park(void)
{
    if (!park_me)
        return;
    pthread_mutex_lock(&gate);
    parked = 1;
    pthread_cond_broadcast(&gate_cond);
    while (!let_go)
        pthread_cond_wait(&gate_cond, &gate);
    pthread_mutex_unlock(&gate);
}

/* paints covers, copies bitmaps (luma = first byte of a pixel) */
static int hook_ioctl(int fd, unsigned long req, void *arg)
{
    const struct ipu_param *p = arg;
    uint8_t *f = pic[(p->bg_buf_p - PHYS) >> 20];
    int n = __atomic_add_fetch(&jobs, 1, __ATOMIC_RELAXED);
    int bad = fail_every && n % fail_every < 3;
    uint32_t i, x, y;
    int *in = &in_pic[(p->bg_buf_p - PHYS) >> 20];

    CHECK(req == IPU_START && fcntl(fd, F_GETFD) >= 0);
    if (in_osd && !bench)
        die("the IPU ioctl runs under the OSD lock");
    park();
    CHECK(fcntl(fd, F_GETFD) >= 0);         /* not closed under the job */
    if (bench)
        usleep(2000);
    if (__atomic_add_fetch(in, 1, __ATOMIC_ACQ_REL) != 1)
        die("two threads draw into one picture");
    for (i = 0; i < 4 && !bad; i++) {
        if (!(p->cmd & (1u << i)))
            continue;
        for (y = 0; y < p->ch[i].src_h; y++) {
            for (x = 0; x < p->ch[i].src_w; x++) {
                const uint8_t *b = (const uint8_t *)(uintptr_t)(p->ch[i].buf_p & 0x7fffffffu);

                f[(p->ch[i].pos_y + y) * W + p->ch[i].pos_x + x] =
                    b ? b[(y * p->ch[i].src_w + x) * 4] : (uint8_t)(p->ch[i].bak_argb >> 16);
            }
            if (p->ch[i].buf_p && y == 7)
                sched_yield();              /* an update may come now */
        }
    }
    __atomic_sub_fetch(in, 1, __ATOMIC_ACQ_REL);
    errno = EIO;
    return bad ? -1 : 0;
}

int DMA_RmemFlushCache(void *a, uint32_t n, int dir)
{
    int i;

    (void)n; (void)dir;
    if (in_osd && !bench)
        die("a cache flush runs under the OSD lock");
    for (i = 0; i < PICS && NO_IPU; i++)
        if ((uint8_t *)a >= pic[i] && (uint8_t *)a < pic[i] + SIZE) {
            if (!cpu_pic && __atomic_add_fetch(&in_pic[i], 1, __ATOMIC_ACQ_REL) != 1)
                die("two threads draw into one picture");
            if (!cpu_pic) {
                __atomic_add_fetch(&jobs, 1, __ATOMIC_RELAXED);
                cpu_pic = i + 1;
                park();
                if (bench)
                    usleep(2000);
            }
        }
    return 0;
}
static pthread_mutex_t rmem_mutex = PTHREAD_MUTEX_INITIALIZER;
int DMA_AllocDescriptor(IMPDMABufferInfo *info, int size, const char *tag)
{
    (void)tag;
    pthread_mutex_lock(&rmem_mutex);
    info->virt_addr = info->phys_addr = (uint32_t)(uintptr_t)fake_rmem_map((size_t)size);
    pthread_mutex_unlock(&rmem_mutex);
    return 0;
}
int DMA_AllocDescriptorTop(IMPDMABufferInfo *info, int size, const char *tag)
{
    return DMA_AllocDescriptor(info, size, tag);
}
int DMA_FreePhys(uint32_t phys)             /* a later access faults */
{
    pthread_mutex_lock(&rmem_mutex);
    fake_rmem_unmap((void *)(uintptr_t)phys, BMP * BMP * 4);
    pthread_mutex_unlock(&rmem_mutex);
    return 0;
}
#if defined(OSD_T23)
uint32_t DMA_VirtToPhys(const void *p) { return (uint32_t)(uintptr_t)p | FOREIGN; }
void *DMA_PhysToVirt(uint32_t phys) { return (void *)(uintptr_t)(phys & ~FOREIGN); }
#if defined(PLATFORM_T32)
int OpenIMP_FrameSource_RegisterSink(int dev, int group, int (*fn)(void *, int, IMPFrameInfo *), void *ctx)
{
    (void)dev; (void)group; (void)fn; (void)ctx;
    return 0;
}
#elif defined(PLATFORM_T23)
int IMP_OSD_SetRgnAttr_ISP(IMPOSDRgnAttr *attr, int show) { (void)attr; (void)show; return 0; }
#endif
#if defined(PLATFORM_T32) || defined(PLATFORM_T40) || defined(PLATFORM_T41)
uint32_t OpenIMP_FS_FramePitch(uint32_t physical) { (void)physical; return 0; }
#endif
#else
uint32_t DMA_VirtToPhys(const void *p) { (void)p; return 0; }
#endif
int IMP_System_Bind(IMPCell *a, IMPCell *b) { (void)a; (void)b; return 0; }
int IMP_System_UnBind(IMPCell *a, IMPCell *b) { (void)a; (void)b; return 0; }
int IMP_System_GetBindbyDest(IMPCell *a, IMPCell *b) { (void)a; (void)b; return 0; }

static int64_t frame_ts;        /* IMPFrameInfo.timeStamp of the picture */

static void draw(int group, int n)
{
    uint32_t fi[300];

    alarm(STALL_S);
    memset(fi, 0, sizeof(fi));
    fi[2] = W;
    fi[3] = H;
    fi[5] = SIZE;
    fi[6] = PHYS + ((uint32_t)n << 20);
    fi[7] = (uint32_t)(uintptr_t)pic[n];
    memcpy((uint8_t *)fi + offsetof(IMPFrameInfo, timeStamp), &frame_ts, sizeof(frame_ts));
#if defined(OSD_T23)
    openimp_t23_osd_apply(group, fi);
#else
    (void)openimp_t31_osd_apply_ex(group, fi, OPENIMP_T31_OSD_DMA_ONLY | OPENIMP_T31_OSD_NO_RETRY);
#endif
}

static IMPOSDRgnAttr cover(int x, int y)
{
    IMPOSDRgnAttr a;

    memset(&a, 0, sizeof(a));
    a.type = OSD_REG_COVER;
    a.rect.p0.x = x;
    a.rect.p0.y = y;
    a.rect.p1.x = x + 7;
    a.rect.p1.y = y + 7;
    a.fmt = PIX_BGRA;
    a.data.coverData.color = 0xffffffffu;
    return a;
}

static int region(int group, IMPOSDRgnAttr a)
{
    IMPOSDGrpRgnAttr g;
    int h = IMP_OSD_CreateRgn(&a);

    memset(&g, 0, sizeof(g));
    g.show = 1;
    CHECK(h >= 0 && IMP_OSD_RegisterRgn(h, group, &g) == 0);
    return h;
}

static void test_api(void)
{
    IMPOSDRgnAttr a = cover(0, 0);
    int i, h;

    CHECK(IMP_OSD_Start(1) == 0 && IMP_OSD_Stop(1) == 0);   /* no group yet */
    CHECK(IMP_OSD_Start(GROUPS) < 0 && IMP_OSD_Stop(GROUPS) < 0 && IMP_OSD_Start(-1) < 0);
    CHECK(IMP_OSD_DestroyGroup(1) < 0);
    for (i = 0; i < REGIONS; i++)
        CHECK(IMP_OSD_CreateRgn(&a) == i);
    CHECK(IMP_OSD_CreateRgn(&a) < 0);
    for (i = 0; i < REGIONS; i++)
        CHECK(IMP_OSD_DestroyRgn(i) == 0);
    CHECK(IMP_OSD_DestroyRgn(3) == 0 && IMP_OSD_GetRgnAttr(3, &a) < 0);
    a = cover(0, 0);
    CHECK(IMP_OSD_Start(1) == 0 && IMP_OSD_CreateGroup(1) == 0);
    h = region(1, a);
#if defined(OSD_T23)
    memset(pic[0], 0, SIZE);
    draw(1, 0);
    CHECK(pic[0][0] && pic[0][7 * W + 7]);
    CHECK(IMP_OSD_DestroyRgn(h) == 0 && IMP_OSD_GetRgnAttr(h, &a) < 0);     /* out of its groups (O-13) */
    memset(pic[0], 0, SIZE);
    draw(1, 0);
    CHECK(!pic[0][0]);
#else
    /* registered: 0 and it stays, in the picture too */
    CHECK(IMP_OSD_DestroyRgn(REGIONS) == -1);
    CHECK(IMP_OSD_DestroyRgn(h) == 0 && IMP_OSD_GetRgnAttr(h, &a) == 0);
    memset(pic[0], 0, SIZE);
    draw(1, 0);
    CHECK(pic[0][0] && pic[0][7 * W + 7]);
    /* the group goes with its region registered: the new group has it (#2467) */
    CHECK(IMP_OSD_DestroyGroup(1) == 0 && IMP_OSD_CreateGroup(1) == 0);
    memset(pic[0], 0, SIZE);
    draw(1, 0);
    CHECK(pic[0][0] && pic[0][7 * W + 7]);
    CHECK(IMP_OSD_UnRegisterRgn(h, 1) == 0 && IMP_OSD_UnRegisterRgn(h, 1) == -1);
    CHECK(IMP_OSD_DestroyRgn(h) == 0 && IMP_OSD_GetRgnAttr(h, &a) == -1);
#endif
    CHECK(IMP_OSD_DestroyGroup(1) == 0 && !fd_open);
    /* more shown regions than the picture keeps on its stack */
    CHECK(IMP_OSD_CreateGroup(1) == 0 && IMP_OSD_Start(1) == 0);
    for (i = 0; i < 64; i++)
        (void)region(1, cover(i % 8 * 8, i / 8 * 8));
    memset(pic[0], 0, SIZE);
    draw(1, 0);
    for (i = 0; i < W * H; i++)
        CHECK(pic[0][i]);
    no_heap = 1;                            /* no mask depends on the heap */
    memset(pic[0], 0, SIZE);
    draw(1, 0);
    draw(1, 0);
    no_heap = 0;
    for (i = 0; i < W * H; i++)
        CHECK(pic[0][i]);
    osd_exit();
    CHECK(!fd_open && IMP_OSD_CreateRgn(NULL) == 0 && IMP_OSD_DestroyRgn(0) == 0);
    osd_exit();
}

static int pixel(int group, int x, int y)
{
    memset(pic[0], 0, SIZE);
    draw(group, 0);
    return pic[0][y * W + x];
}

/* #2467: what the vendor keeps per region AND group */
static void test_groups(void)
{
    IMPOSDRgnAttr a = cover(0, 0), b = cover(4, 0);
    IMPOSDGrpRgnAttr g, o;
    int i, h, k;

    memset(&g, 0, sizeof(g));
    b.data.coverData.color = 0xff404040u;
    h = IMP_OSD_CreateRgn(&a);
    k = IMP_OSD_CreateRgn(&b);
    CHECK(h == 0 && k == 1);
    /* registered in four, T31: the groups may come later */
    for (i = 0; i < 4; i++) {
#if !defined(OSD_T23)
        if (i < 2)
#endif
            CHECK(IMP_OSD_CreateGroup(i) == 0);
        CHECK(IMP_OSD_Start(i) == 0);
        g.show = i != 2;
        g.layer = i & 1 ? 5 : 1;            /* above b in the odd groups */
        g.bgAlhpa = 100 + i;
        CHECK(IMP_OSD_RegisterRgn(h, i, &g) == 0);
        g.show = 1;
        g.layer = 3;
        CHECK(IMP_OSD_RegisterRgn(k, i, &g) == 0);
    }
    CHECK(IMP_OSD_CreateGroup(2) == 0 && IMP_OSD_CreateGroup(3) == 0);
    for (i = 0; i < 4; i++)
        CHECK(IMP_OSD_GetGrpRgnAttr(h, i, &o) == 0 && o.bgAlhpa == 100 + i && o.layer == (i & 1 ? 5 : 1) &&
              o.show == (i != 2));
    CHECK(IMP_OSD_GetGrpRgnAttr(h, GROUPS, &o) < 0);
    /* in every picture, layer and show state of its group */
    CHECK(pixel(0, 0, 0) == pixel(1, 0, 0) && pixel(3, 0, 0) == pixel(0, 0, 0) && pixel(0, 0, 0));
    CHECK(!pixel(2, 0, 0) && pixel(2, 5, 0));
    CHECK(pixel(0, 5, 0) == pixel(2, 5, 0) && pixel(1, 5, 0) != pixel(0, 5, 0));
    CHECK(pixel(1, 5, 0) == pixel(1, 0, 0) && pixel(3, 5, 0) == pixel(1, 0, 0));
    /* a second registration fails and changes nothing */
#if defined(OSD_T23) && !defined(PLATFORM_T40)
    CHECK(IMP_OSD_RegisterRgn(h, 1, &g) == (int)0x80020020 && IMP_OSD_RegisterRgn(h, 1, NULL) == (int)0x80020020);
#else
    CHECK(IMP_OSD_RegisterRgn(h, 1, &g) == -1 && IMP_OSD_RegisterRgn(h, 1, NULL) == -1);
#endif
    CHECK(IMP_OSD_GetGrpRgnAttr(h, 1, &o) == 0 && o.layer == 5 && o.show);
    /* show and attribute of one group */
    CHECK(IMP_OSD_ShowRgn(h, 1, 0) == 0 && !pixel(1, 0, 0) && pixel(0, 0, 0) && pixel(3, 0, 0));
    CHECK(IMP_OSD_ShowRgn(h, 1, 1) == 0 && pixel(1, 0, 0));
    o.layer = 0;
    CHECK(IMP_OSD_SetGrpRgnAttr(h, 1, &o) == 0 && pixel(1, 5, 0) == pixel(0, 5, 0) && pixel(3, 5, 0) != pixel(0, 5, 0));
    /* a new place counts in all */
    a = cover(16, 16);
    CHECK(IMP_OSD_SetRgnAttr(h, &a) == 0);
    CHECK(!pixel(0, 0, 0) && !pixel(1, 0, 0) && pixel(0, 16, 16) && pixel(1, 16, 16) && pixel(3, 16, 16));
    /* unregister: this group only; the region stays until the last one */
    for (i = 0; i < 4; i++) {
#if !defined(OSD_T23)
        CHECK(IMP_OSD_DestroyRgn(h) == 0);
#endif
        CHECK(IMP_OSD_GetRgnAttr(h, &a) == 0 && pixel(3, 16, 16));
        CHECK(IMP_OSD_UnRegisterRgn(h, i) == 0 && !pixel(i, 16, 16));
        CHECK(IMP_OSD_UnRegisterRgn(h, i) < 0 && IMP_OSD_ShowRgn(h, i, 1) < 0);
        CHECK(IMP_OSD_GetGrpRgnAttr(h, i, &o) < 0 && IMP_OSD_SetGrpRgnAttr(h, i, &o) < 0);
        CHECK(pixel(i, 5, 0));
    }
    CHECK(IMP_OSD_DestroyRgn(h) == 0 && IMP_OSD_GetRgnAttr(h, &a) < 0);
    /* a new region with the handle is in no group */
    CHECK(IMP_OSD_CreateRgn(&a) == h && IMP_OSD_UnRegisterRgn(h, 1) < 0 && IMP_OSD_DestroyRgn(h) == 0);
    /* groups go before the region: it stays while one of them is left */
    CHECK(IMP_OSD_DestroyGroup(0) == 0 && IMP_OSD_DestroyGroup(1) == 0 && IMP_OSD_DestroyGroup(2) == 0);
#if !defined(OSD_T23)
    CHECK(IMP_OSD_DestroyRgn(k) == 0);
#endif
    /* the registration comes back with the group */
    CHECK(!pixel(0, 5, 0) && IMP_OSD_CreateGroup(0) == 0 && pixel(0, 5, 0) && IMP_OSD_DestroyGroup(0) == 0);
    CHECK(pixel(3, 5, 0) && !pixel(0, 5, 0));
    CHECK(IMP_OSD_DestroyGroup(3) == 0);
    CHECK(IMP_OSD_DestroyRgn(k) == 0 && IMP_OSD_GetRgnAttr(k, &a) < 0 && !fd_open);
    osd_exit();
}

/* #2489: one layer: the region registered last is on top, whatever its handle */
static void test_order(void)
{
    IMPOSDRgnAttr a = cover(0, 0), b = cover(4, 0);
    IMPOSDGrpRgnAttr g;
    int h, k, only_h, only_k, i;

    memset(&g, 0, sizeof(g));
    g.show = 1;
    b.data.coverData.color = 0xff404040u;
    h = IMP_OSD_CreateRgn(&a);
    k = IMP_OSD_CreateRgn(&b);
    for (i = 0; i < 2; i++)
        CHECK(IMP_OSD_CreateGroup(i) == 0 && IMP_OSD_Start(i) == 0);
    CHECK(IMP_OSD_RegisterRgn(h, 0, &g) == 0);
    only_h = pixel(0, 5, 0);
    CHECK(IMP_OSD_RegisterRgn(k, 0, &g) == 0);
    only_k = pixel(0, 5, 0);
    CHECK(only_h && only_k && only_h != only_k);
    CHECK(IMP_OSD_RegisterRgn(k, 1, &g) == 0 && IMP_OSD_RegisterRgn(h, 1, &g) == 0);
    CHECK(pixel(1, 5, 0) == only_h);
    CHECK(IMP_OSD_UnRegisterRgn(h, 0) == 0 && IMP_OSD_RegisterRgn(h, 0, &g) == 0);
    CHECK(pixel(0, 5, 0) == only_h);
    g.layer = 1;
    CHECK(IMP_OSD_SetGrpRgnAttr(k, 0, &g) == 0 && pixel(0, 5, 0) == only_k);
    for (i = 0; i < 2; i++)
        CHECK(IMP_OSD_UnRegisterRgn(h, i) == 0 && IMP_OSD_UnRegisterRgn(k, i) == 0 && IMP_OSD_DestroyGroup(i) == 0);
    CHECK(IMP_OSD_DestroyRgn(h) == 0 && IMP_OSD_DestroyRgn(k) == 0);
    osd_exit();
}

/* #2723: stock osd_process / osd_update compare the time stamp of the picture with the queue of the region: before the
 * first entry no region, then the entry it falls into, behind the last one the attribute of the last Set call */
static void test_ts(void)
{
#if defined(PLATFORM_T33)           /* its covers are black or white */
    static const uint32_t color[3] = {0xffffffffu, 0xff404040u, 0xffffffffu};
#else
    static const uint32_t color[3] = {0xffffffffu, 0xff808080u, 0xff404040u};
#endif
    IMPOSDRgnAttr a = cover(0, 0);
    struct { uint64_t ts, minus, plus; } t;     /* IMPOSDRgnTimestamp, not in every header */
    int i, k, h, lum[3];

    CHECK(IMP_OSD_CreateGroup(0) == 0 && IMP_OSD_Start(0) == 0);
    h = region(0, a);
    for (i = 0; i < 3; i++) {
        a.data.coverData.color = color[i];
        CHECK(IMP_OSD_SetRgnAttr(h, &a) == 0);
        lum[i] = pixel(0, 5, 0);
    }
    CHECK(lum[0] && lum[1] && lum[2] && lum[0] != lum[1] && lum[1] != lum[2]);
    memset(&t, 0, sizeof(t));
    for (i = 0; i < 3; i++) {
        a.data.coverData.color = color[i];
        t.ts = 1000u + 100u * (unsigned int)i;
        CHECK(IMP_OSD_SetRgnAttrWithTimestamp(h, &a, (void *)&t) == 0);
    }
    frame_ts = 999;
    CHECK(pixel(0, 5, 0) == 0);                 /* not yet */
    frame_ts = 1000;
    CHECK(pixel(0, 5, 0) == lum[0]);
    frame_ts = 1099;
    CHECK(pixel(0, 5, 0) == lum[0]);
    frame_ts = 1100;
    CHECK(pixel(0, 5, 0) == lum[1]);
    frame_ts = 1050;                            /* an older picture behind it: its entry is gone */
    CHECK(pixel(0, 5, 0) == 0);
    frame_ts = 5000;
    CHECK(pixel(0, 5, 0) == lum[2]);
    a.data.coverData.color = color[0];
    CHECK(IMP_OSD_SetRgnAttr(h, &a) == 0 && pixel(0, 5, 0) == lum[0]);
    /* more entries than the queue holds: the newest stay */
    for (i = 0; i < 40; i++) {
        a.data.coverData.color = color[i % 3];
        t.ts = 10000u + 100u * (unsigned int)i;
        CHECK(IMP_OSD_SetRgnAttrWithTimestamp(h, &a, (void *)&t) == 0);
    }
    frame_ts = 10000 + 100 * 14 + 50;
    CHECK(pixel(0, 5, 0) == 0);
    for (k = 15; k < 40; k++) {
        frame_ts = 10000 + 100 * k + 50;
        CHECK(pixel(0, 5, 0) == lum[k % 3]);
    }
    frame_ts = 0;                               /* a picture without a time */
    CHECK(pixel(0, 5, 0) == lum[39 % 3]);
    a.type = OSD_REG_PIC;
    CHECK(IMP_OSD_SetRgnAttrWithTimestamp(h, &a, (void *)&t) != 0);
    a.type = OSD_REG_COVER;
    CHECK(IMP_OSD_SetRgnAttrWithTimestamp(h, &a, (void *)&t) == 0);
    CHECK(IMP_OSD_UnRegisterRgn(h, 0) == 0);
    IMP_OSD_DestroyRgn(h);
    CHECK(IMP_OSD_DestroyGroup(0) == 0);
    osd_exit();
}

#if !defined(OSD_T23)
/* #2722: scalex / scaley of the group attribute move the end points of a line and the
 * corners of a rectangle, offPos comes after it (stock osd_draw_line) */
static void test_scale(void)
{
    static const int type[2] = {OSD_REG_LINE, OSD_REG_RECT};
    IMPOSDGrpRgnAttr g;
    int i, h;

    CHECK(IMP_OSD_CreateGroup(0) == 0 && IMP_OSD_Start(0) == 0);
    for (i = 0; i < 2; i++) {
        IMPOSDRgnAttr a = cover(0, 0);

        a.type = type[i];
        a.rect.p0.x = 4;
        a.rect.p0.y = 8;
        a.rect.p1.x = 12;
        a.rect.p1.y = i ? 16 : 8;
        a.fmt = PIX_FMT_MONOWHITE;
        a.data.lineRectData.color = 0xffffffffu;
        a.data.lineRectData.linewidth = 2;
        h = region(0, a);
        memset(&g, 0, sizeof(g));
        g.show = 1;                         /* scale 0 = 1.0 */
        CHECK(IMP_OSD_SetGrpRgnAttr(h, 0, &g) == 0);
        CHECK(pixel(0, 8, 8) && !pixel(0, 24, 8) && !pixel(0, 16, 16));
        g.scalex = g.scaley = 2.0f;
        CHECK(IMP_OSD_SetGrpRgnAttr(h, 0, &g) == 0);
        CHECK(pixel(0, 16, 16) && pixel(0, 22, 16) && !pixel(0, 5, 8));
        g.offPos.x = 10;
        g.offPos.y = 20;
        CHECK(IMP_OSD_SetGrpRgnAttr(h, 0, &g) == 0);
        CHECK(pixel(0, 26, 36) && pixel(0, 32, 36) && !pixel(0, 16, 16));
        CHECK(IMP_OSD_UnRegisterRgn(h, 0) == 0 && IMP_OSD_DestroyRgn(h) == 0);
    }
    CHECK(IMP_OSD_DestroyGroup(0) == 0);
    osd_exit();
}
#endif

static void *parked_draw(void *arg)
{
    (void)arg;
    park_me = 1;
    draw(0, 0);
    return NULL;
}

static void test_parked(void)
{
    IMPOSDGrpRgnAttr g;
    IMPOSDRgnAttr a;
    pthread_t t;
    int h0, h1, n;

    CHECK(IMP_OSD_CreateGroup(0) == 0 && IMP_OSD_CreateGroup(1) == 0);
    CHECK(IMP_OSD_Start(0) == 0 && IMP_OSD_Start(1) == 0);
    h0 = region(0, cover(0, 0));
    h1 = region(1, cover(8, 8));
    memset(pic[0], 0, SIZE);
    memset(pic[1], 0, SIZE);
    pthread_create(&t, NULL, parked_draw, NULL);
    pthread_mutex_lock(&gate);
    while (!parked)
        pthread_cond_wait(&gate_cond, &gate);
    pthread_mutex_unlock(&gate);
    __atomic_store_n(&no_wait, 1, __ATOMIC_RELEASE);
    draw(1, 1);
    CHECK(pic[1][8 * W + 8]);
    for (n = 0; n < 5; n++) {               /* more changes than the region has room for */
        a = cover(16, 8 * n);
        CHECK(IMP_OSD_SetRgnAttr(h0, &a) == 0);
    }
    a = cover(16, 16);
    CHECK(IMP_OSD_SetRgnAttr(h0, &a) == 0 && IMP_OSD_GetRgnAttr(h0, &a) == 0 && a.rect.p0.x == 16);
    CHECK(IMP_OSD_GetGrpRgnAttr(h0, 0, &g) == 0 && IMP_OSD_SetGrpRgnAttr(h0, 0, &g) == 0);
    CHECK(IMP_OSD_ShowRgn(h0, 0, 1) == 0);
    /* the region of the job in a second group (#2467) */
    CHECK(IMP_OSD_RegisterRgn(h0, 1, &g) == 0);
    draw(1, 1);
    CHECK(pic[1][16 * W + 16]);
    CHECK(IMP_OSD_UnRegisterRgn(h0, 1) == 0);
    n = region(0, cover(32, 32));
    CHECK(IMP_OSD_UnRegisterRgn(n, 0) == 0 && IMP_OSD_DestroyRgn(n) == 0);
    CHECK(IMP_OSD_UnRegisterRgn(h1, 1) == 0 && IMP_OSD_DestroyRgn(h1) == 0);
    CHECK(IMP_OSD_DestroyGroup(1) == 0 && IMP_OSD_DestroyGroup(0) == 0);     /* closes /dev/ipu */
    CHECK(fd_open == !NO_IPU);              /* closed after the job */
    __atomic_store_n(&no_wait, 0, __ATOMIC_RELEASE);
    pthread_mutex_lock(&gate);
    let_go = 1;
    pthread_cond_broadcast(&gate_cond);
    pthread_mutex_unlock(&gate);
    pthread_join(t, NULL);
    CHECK(!fd_open && pic[0][0] && !pic[0][16 * W + 16]);       /* as it was when it came */
    osd_exit();
}

static void start_parked(pthread_t *t)
{
    parked = let_go = waiting = updated = 0;
    pthread_create(t, NULL, parked_draw, NULL);
    pthread_mutex_lock(&gate);
    while (!parked)
        pthread_cond_wait(&gate_cond, &gate);
    pthread_mutex_unlock(&gate);
}

/* the other thread has to wait for the parked job; then that goes on */
static void must_wait(const char *what)
{
    pthread_mutex_lock(&gate);
    while (!waiting && !updated)
        pthread_cond_wait(&gate_cond, &gate);
    if (updated)
        die(what);
    let_go = 1;
    pthread_cond_broadcast(&gate_cond);
    pthread_mutex_unlock(&gate);
}

static void has_returned(void)
{
    pthread_mutex_lock(&gate);
    updated = 1;
    pthread_cond_broadcast(&gate_cond);
    pthread_mutex_unlock(&gate);
}

static int pinned_rgn;

static void *update_twice(void *arg)
{
    static uint8_t px[BMP * BMP * 4];
    IMPOSDRgnAttrData d;

    (void)arg;
    memset(&d, 0, sizeof(d));
    memset(px, 0x77, sizeof(px));
    d.picData.pData = px;
    CHECK(IMP_OSD_UpdateRgnAttrData(pinned_rgn, &d) == 0);      /* the other buffer */
    CHECK(IMP_OSD_UpdateRgnAttrData(pinned_rgn, &d) == 0);      /* the one in the job */
    has_returned();
    return NULL;
}

static void test_pinned(void)
{
    static uint8_t px[BMP * BMP * 4];
    IMPOSDRgnAttr a;
    pthread_t t, u;
    int i;

    CHECK(IMP_OSD_CreateGroup(0) == 0 && IMP_OSD_Start(0) == 0);
    memset(&a, 0, sizeof(a));
    memset(px, 0x33, sizeof(px));
    a.type = OSD_REG_PIC;
    a.rect.p1.x = a.rect.p1.y = BMP - 1;
    a.fmt = PIX_BGRA;
    a.data.picData.pData = px;
    pinned_rgn = region(0, a);
    start_parked(&t);
    pthread_create(&u, NULL, update_twice, NULL);
    must_wait("a bitmap was written while the IPU reads it");
    pthread_join(t, NULL);
    pthread_join(u, NULL);
    for (i = 0; i < BMP * BMP; i++)
        CHECK(pic[0][i / BMP * W + i % BMP] == 0x33);
    draw(0, 0);
    CHECK(pic[0][0] == 0x77);
    osd_exit();
}

/* in group 1 as well */
static int both(int h)
{
    IMPOSDGrpRgnAttr g;

    CHECK(IMP_OSD_GetGrpRgnAttr(h, 0, &g) == 0 && IMP_OSD_RegisterRgn(h, 1, &g) == 0);
    return h;
}

#if defined(OSD_T23)
static int taker;
static uint8_t *caller_px;

/* the calls after which the application may free the picture */
static void *take_away(void *arg)
{
    IMPOSDRgnAttr a = cover(0, 0);
    IMPOSDGrpRgnAttr g;

    (void)arg;
    memset(&g, 0, sizeof(g));
    switch (taker) {
    case 0: CHECK(IMP_OSD_SetRgnAttr(pinned_rgn, &a) == 0); break;
    case 1: CHECK(IMP_OSD_UpdateRgnAttrData(pinned_rgn, &a.data) == 0); break;
    case 2: CHECK(IMP_OSD_ShowRgn(pinned_rgn, 0, 0) == 0); break;
    case 3: CHECK(IMP_OSD_SetGrpRgnAttr(pinned_rgn, 0, &g) == 0); break;
    case 4: CHECK(IMP_OSD_UnRegisterRgn(pinned_rgn, 0) == 0); break;
    case 5: CHECK(IMP_OSD_Stop(0) == 0); break;
    case 6: CHECK(IMP_OSD_DestroyGroup(0) == 0); break;
    case 7: CHECK(IMP_OSD_DestroyRgn(pinned_rgn) == 0); break;
    default: osd_exit(); break;
    }
    memset(caller_px, 0, BMP * BMP * 4);
    has_returned();
    return NULL;
}

static void test_foreign(void)
{
    IMPOSDRgnAttr a;
    pthread_t t, u;
    int i;

    caller_px = fake_rmem_map(BMP * BMP * 4);
    for (taker = 0; taker < 9; taker++) {
        CHECK(IMP_OSD_CreateGroup(0) == 0 && IMP_OSD_Start(0) == 0);
        memset(&a, 0, sizeof(a));
        memset(caller_px, 0xff, BMP * BMP * 4);
        memset(pic[0], 0, SIZE);
        a.type = OSD_REG_PIC_RMEM;
        a.rect.p1.x = a.rect.p1.y = BMP - 1;
        a.fmt = PIX_BGRA;
        a.data.picData.pData = caller_px;
        pinned_rgn = region(0, a);
        start_parked(&t);
        pthread_create(&u, NULL, take_away, NULL);
        must_wait("a call took a picture away that is still being read");
        pthread_join(t, NULL);
        pthread_join(u, NULL);
        for (i = 0; i < BMP * BMP; i++)
            CHECK(pic[0][i / BMP * W + i % BMP] > 0x80);
        osd_exit();
    }
}

static void *move_twice(void *arg)
{
    IMPOSDRgnAttr a = cover(16, 0), b = cover(32, 0);

    (void)arg;
    CHECK(IMP_OSD_SetRgnAttr(pinned_rgn, &a) == 0 && IMP_OSD_SetRgnAttr(pinned_rgn, &b) == 0);
    has_returned();
    return NULL;
}

static void test_noheap(void)
{
    pthread_t t, u;

    CHECK(IMP_OSD_CreateGroup(0) == 0 && IMP_OSD_Start(0) == 0);
    pinned_rgn = region(0, cover(0, 0));
    no_heap = 1;
    start_parked(&t);
    pthread_create(&u, NULL, move_twice, NULL);
    must_wait("contents were changed while a picture uses them");
    pthread_join(t, NULL);
    pthread_join(u, NULL);
    CHECK(pixel(0, 32, 0) && !pixel(0, 16, 0) && !pixel(0, 0, 0));
    no_heap = 0;
    osd_exit();
}
#endif

static int stop, ready, mover, painter, shared_pic = 2;

static int covered(const uint8_t *f, int x, int y)
{
    int i, n = 0;

    for (i = 0; i < 64; i++)
        n += f[(y + i / 8) * W + x + i % 8] != 0;
    return n;
}

static void *drawer(void *arg)
{
    int me = (int)(intptr_t)arg, i, k;

    __atomic_add_fetch(&ready, 1, __ATOMIC_ACQ_REL);
    for (i = 0; i < 1500; i++) {
        int a, b;

        memset(pic[me], 0, SIZE);
        draw(me, me);
        /* fixed mask, moving mask (whole at one place), untorn bitmap */
        CHECK(covered(pic[me], 0, 0) == 64);
        a = covered(pic[me], 8, 0);
        b = covered(pic[me], 40, 40);
        if (!((a == 64 && !b) || (!a && b == 64)))
            die("the moving mask is missing, doubled or cut");
        for (k = 1; k < BMP * BMP && !fail_every; k++)
            if (pic[me][(16 + k / BMP) * W + 16 + k % BMP] != pic[me][16 * W + 16])
                die("torn bitmap");
    }
    return NULL;
}

/* two threads draw the same picture: the mask never leaves it */
static void *same_pic(void *arg)
{
    int i;

    (void)arg;
    __atomic_add_fetch(&ready, 1, __ATOMIC_ACQ_REL);
    for (i = 0; i < 800; i++) {
        draw(0, shared_pic);
        CHECK(covered(pic[shared_pic], 0, 0) == 64);
    }
    return NULL;
}

static void *moving(void *arg)
{
    unsigned int n = 0;

    (void)arg;
    while (!__atomic_load_n(&stop, __ATOMIC_ACQUIRE)) {
        IMPOSDRgnAttr a = n & 1 ? cover(8, 0) : cover(40, 40);

        CHECK(IMP_OSD_SetRgnAttr(mover, &a) == 0);
        n++;
        sched_yield();          /* the pictures count, not the updates */
    }
    return NULL;
}

static void *bitmaps(void *arg)
{
    static uint8_t px[2][BMP * BMP * 4];
    unsigned int n = 0;

    (void)arg;
    memset(px[0], 0x55, sizeof(px[0]));
    memset(px[1], 0xaa, sizeof(px[1]));
    while (!__atomic_load_n(&stop, __ATOMIC_ACQUIRE)) {
        IMPOSDRgnAttrData d;
        IMPOSDRgnAttr a;
        int h;

        memset(&d, 0, sizeof(d));
        d.picData.pData = px[n++ & 1];
        CHECK(IMP_OSD_UpdateRgnAttrData(painter, &d) == 0);
        /* regions, one of them a counted mask, come and go */
        memset(&a, 0, sizeof(a));
        a.type = OSD_REG_BITMAP;
        a.rect.p0.x = a.rect.p0.y = 48;
        a.rect.p1.x = a.rect.p1.y = 55;
        a.data.bitmapData = px[0];
        h = both(region(0, a));
        CHECK(IMP_OSD_SetRgnAttr(h, &a) == 0 && IMP_OSD_ShowRgn(h, 1, 0) == 0);
        CHECK(IMP_OSD_UnRegisterRgn(h, 0) == 0 && IMP_OSD_UnRegisterRgn(h, 1) == 0 && IMP_OSD_DestroyRgn(h) == 0);
        CHECK(IMP_OSD_CreateGroup(3) == 0 && IMP_OSD_DestroyGroup(3) == 0);
        sched_yield();
    }
    return NULL;
}

/* a second thread updates the same bitmap */
static void *repaint(void *arg)
{
    static uint8_t px[2][BMP * BMP * 4];
    IMPOSDRgnAttrData d;
    unsigned int n = 0;

    (void)arg;
    memset(px[0], 0x66, sizeof(px[0]));
    memset(px[1], 0x99, sizeof(px[1]));
    memset(&d, 0, sizeof(d));
    while (!__atomic_load_n(&stop, __ATOMIC_ACQUIRE)) {
        d.picData.pData = px[n++ & 1];
        CHECK(IMP_OSD_UpdateRgnAttrData(painter, &d) == 0);
        sched_yield();
    }
    return NULL;
}

static void test_stress(int failing)
{
    static uint8_t px[BMP * BMP * 4];
    pthread_t d[4], u[3];
    IMPOSDRgnAttr a;
    int i;

    fail_every = failing ? 7 : 0;
    __atomic_store_n(&stop, 0, __ATOMIC_RELEASE);
    CHECK(IMP_OSD_CreateGroup(0) == 0 && IMP_OSD_Start(0) == 0);
    CHECK(IMP_OSD_CreateGroup(1) == 0 && IMP_OSD_Start(1) == 0);
    (void)both(region(0, cover(0, 0)));
    mover = both(region(0, cover(8, 0)));
    memset(&a, 0, sizeof(a));
    a.type = OSD_REG_PIC;
    a.rect.p0.x = a.rect.p0.y = 16;
    a.rect.p1.x = a.rect.p1.y = 16 + BMP - 1;
    a.fmt = PIX_BGRA;
    a.data.picData.pData = px;
    painter = both(region(0, a));
    memset(pic[shared_pic], 0, SIZE);
    pthread_create(&u[0], NULL, moving, NULL);
    pthread_create(&u[1], NULL, bitmaps, NULL);
    pthread_create(&u[2], NULL, repaint, NULL);
    for (i = 0; i < 4; i++)
        pthread_create(&d[i], NULL, i < 2 ? drawer : same_pic, (void *)(intptr_t)i);
    for (i = 0; i < 4; i++)
        pthread_join(d[i], NULL);
    __atomic_store_n(&stop, 1, __ATOMIC_RELEASE);
    pthread_join(u[0], NULL);
    pthread_join(u[1], NULL);
    pthread_join(u[2], NULL);
    osd_exit();
    CHECK(!fd_open);
}

static void *bench_draw(void *arg)
{
    int i;

    for (i = 0; i < 200; i++)
        draw((int)(intptr_t)arg, (int)(intptr_t)arg);
    __atomic_store_n(&stop, 1, __ATOMIC_RELEASE);
    return NULL;
}

static void run_bench(void)
{
    uint64_t t0, d, sum = 0, max = 0, n = 0;
    IMPOSDRgnAttr a = cover(0, 0);
    pthread_t t;
    int h;

    bench = 1;
    IMP_OSD_CreateGroup(0);
    IMP_OSD_Start(0);
    h = region(0, a);
    hold_max = hold_sum = holds = 0;
    pthread_create(&t, NULL, bench_draw, (void *)0);
    while (!__atomic_load_n(&stop, __ATOMIC_ACQUIRE)) {
        t0 = now_ns();
        IMP_OSD_SetRgnAttr(h, &a);
        d = now_ns() - t0;
        sum += d;
        n++;
        if (d > max)
            max = d;
        usleep(300);
    }
    pthread_join(t, NULL);
    printf("OSD lock held: mean %.1f us, max %.1f us; SetRgnAttr next to a 2 ms IPU job: mean %.1f us, max %.1f us\n",
           (double)hold_sum / 1e3 / (double)holds, (double)hold_max / 1e3, (double)sum / 1e3 / (double)n, (double)max / 1e3);
}

int main(int argc, char **argv)
{
    const char *only = argc > 1 ? argv[1] : "";
    int i;

    alarm(STALL_S);
    for (i = 0; i < PICS; i++)
        pic[i] = fake_rmem_map(SIZE);
    if (!strcmp(only, "--bench")) {
        run_bench();
        return 0;
    }
    if (!*only || !strcmp(only, "api"))
        test_api();
    if (!*only || !strcmp(only, "groups"))
        test_groups();
    if (!*only || !strcmp(only, "order"))
        test_order();
    if (!*only || !strcmp(only, "ts"))
        test_ts();
#if !defined(OSD_T23)
    if (!*only || !strcmp(only, "scale"))
        test_scale();
#endif
    if (!*only || !strcmp(only, "parked"))
        test_parked();
    if ((!*only || !strcmp(only, "pinned")) && !NO_IPU)     /* T33 copies no picture */
        test_pinned();
#if defined(OSD_T23)
    if (!*only || !strcmp(only, "foreign"))
        test_foreign();
    if (!*only || !strcmp(only, "noheap"))
        test_noheap();
#endif
    if (!*only || !strcmp(only, "stress")) {
        test_stress(0);
        test_stress(1);
    }
    printf("osd lock: OK, %d jobs\n", jobs);
    return 0;
}
