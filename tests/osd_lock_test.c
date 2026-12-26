/* #2457: OSD of T10 / T20 / T21 / T30 / T31 (openimp_t31_services.c).
 *   api      512 handles and the vendor's return codes
 *   groups   a region in several groups, each with its own attribute (#2467)
 *   parked   an IPU job of group 0 stands in the ioctl: OSD calls and the
 *            picture of group 1 do not wait for a lock (event based)
 *   pinned   the second bitmap update during one job waits for that job
 *   stress   covers move, bitmaps change, jobs fail and groups come and go
 *            while three threads draw: a mask is in every picture, complete, at
 *            one of its two places, and no bitmap is torn; the regions are in
 *            two groups, one thread draws group 0, the other group 1
 * "--bench": hold time of the OSD lock with a 2 ms IPU job. */
#include <errno.h>
#include <pthread.h>
#include <sched.h>
#include <stdarg.h>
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
#define OSD_SRC "../src/t31/openimp_t31_services.c"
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
static __thread int park_me, in_osd;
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

/* paints covers, copies bitmaps (luma = first byte of a pixel) */
static int hook_ioctl(int fd, unsigned long req, void *arg)
{
    const struct t31_ipu_param *p = arg;
    uint8_t *f = pic[(p->bg_buf_p - PHYS) >> 20];
    int n = __atomic_add_fetch(&jobs, 1, __ATOMIC_RELAXED);
    int bad = fail_every && n % fail_every < 3;
    uint32_t i, x, y;
    static int in_pic[PICS];
    int *in = &in_pic[(p->bg_buf_p - PHYS) >> 20];

    CHECK(req == T31_IPU_START && fcntl(fd, F_GETFD) >= 0);
    if (in_osd && !bench)
        die("the IPU ioctl runs under the OSD lock");
    if (park_me) {
        pthread_mutex_lock(&gate);
        parked = 1;
        pthread_cond_broadcast(&gate_cond);
        while (!let_go)
            pthread_cond_wait(&gate_cond, &gate);
        pthread_mutex_unlock(&gate);
        CHECK(fcntl(fd, F_GETFD) >= 0);     /* not closed under the job */
    }
    if (bench)
        usleep(2000);
    if (__atomic_add_fetch(in, 1, __ATOMIC_ACQ_REL) != 1)
        die("two threads draw into one picture");
    for (i = 0; i < 4 && !bad; i++) {
        if (!(p->cmd & (1u << i)))
            continue;
        for (y = 0; y < p->ch[i].src_h; y++) {
            for (x = 0; x < p->ch[i].src_w; x++) {
                const uint8_t *b = (const uint8_t *)(uintptr_t)p->ch[i].buf_p;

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
    (void)a; (void)n; (void)dir;
    if (in_osd && !bench)
        die("a cache flush runs under the OSD lock");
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
uint32_t DMA_VirtToPhys(const void *p) { (void)p; return 0; }
int IMP_System_Bind(IMPCell *a, IMPCell *b) { (void)a; (void)b; return 0; }
int IMP_System_UnBind(IMPCell *a, IMPCell *b) { (void)a; (void)b; return 0; }
int IMP_System_GetBindbyDest(IMPCell *a, IMPCell *b) { (void)a; (void)b; return 0; }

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
    (void)openimp_t31_osd_apply_ex(group, fi, OPENIMP_T31_OSD_DMA_ONLY | OPENIMP_T31_OSD_NO_RETRY);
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
    a.fmt = T31_OSD_PIX_BGRA;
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
    CHECK(IMP_OSD_Start(4) == -1 && IMP_OSD_Stop(4) == -1 && IMP_OSD_Start(-1) == -1);
    CHECK(IMP_OSD_DestroyGroup(1) == -1);
    for (i = 0; i < 512; i++)
        CHECK(IMP_OSD_CreateRgn(&a) == i);
    CHECK(IMP_OSD_CreateRgn(&a) == -1);
    for (i = 0; i < 512; i++)
        CHECK(IMP_OSD_DestroyRgn(i) == 0);
    CHECK(IMP_OSD_DestroyRgn(3) == 0 && IMP_OSD_DestroyRgn(512) == -1);
    /* registered: 0 and it stays, in the picture too */
    CHECK(IMP_OSD_Start(1) == 0 && IMP_OSD_CreateGroup(1) == 0);
    h = region(1, a);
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
    CHECK(IMP_OSD_DestroyGroup(1) == 0 && !fd_open);
    /* more shown regions than the picture keeps on its stack */
    CHECK(IMP_OSD_CreateGroup(1) == 0);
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
    openimp_t31_osd_exit();
    CHECK(!fd_open && IMP_OSD_CreateRgn(NULL) == 0 && IMP_OSD_DestroyRgn(0) == 0);
    openimp_t31_osd_exit();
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
    /* registered in all four, the groups may come later */
    for (i = 0; i < 4; i++) {
        if (i < 2)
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
    CHECK(IMP_OSD_GetGrpRgnAttr(h, 4, &o) == -1);
    /* in every picture, layer and show state of its group */
    CHECK(pixel(0, 0, 0) == pixel(1, 0, 0) && pixel(3, 0, 0) == pixel(0, 0, 0) && pixel(0, 0, 0));
    CHECK(!pixel(2, 0, 0) && pixel(2, 5, 0));
    CHECK(pixel(0, 5, 0) == pixel(2, 5, 0) && pixel(1, 5, 0) != pixel(0, 5, 0));
    CHECK(pixel(1, 5, 0) == pixel(1, 0, 0) && pixel(3, 5, 0) == pixel(1, 0, 0));
    /* a second registration fails and changes nothing */
    CHECK(IMP_OSD_RegisterRgn(h, 1, &g) == -1 && IMP_OSD_RegisterRgn(h, 1, NULL) == -1);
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
        CHECK(IMP_OSD_DestroyRgn(h) == 0 && IMP_OSD_GetRgnAttr(h, &a) == 0 && pixel(3, 16, 16));
        CHECK(IMP_OSD_UnRegisterRgn(h, i) == 0 && !pixel(i, 16, 16));
        CHECK(IMP_OSD_UnRegisterRgn(h, i) == -1 && IMP_OSD_ShowRgn(h, i, 1) == -1);
        CHECK(IMP_OSD_GetGrpRgnAttr(h, i, &o) == -1 && IMP_OSD_SetGrpRgnAttr(h, i, &o) == -1);
        CHECK(pixel(i, 5, 0));
    }
    CHECK(IMP_OSD_DestroyRgn(h) == 0 && IMP_OSD_GetRgnAttr(h, &a) == -1);
    /* a new region with the handle is in no group */
    CHECK(IMP_OSD_CreateRgn(&a) == h && IMP_OSD_UnRegisterRgn(h, 1) == -1 && IMP_OSD_DestroyRgn(h) == 0);
    /* groups go before the region: it stays while one of them is left */
    CHECK(IMP_OSD_DestroyGroup(0) == 0 && IMP_OSD_DestroyGroup(1) == 0 && IMP_OSD_DestroyGroup(2) == 0);
    CHECK(IMP_OSD_DestroyRgn(k) == 0 && pixel(3, 5, 0) && !pixel(0, 5, 0));
    CHECK(IMP_OSD_CreateGroup(0) == 0 && pixel(0, 5, 0));
    CHECK(IMP_OSD_DestroyGroup(0) == 0 && IMP_OSD_DestroyGroup(3) == 0);
    CHECK(IMP_OSD_DestroyRgn(k) == 0 && IMP_OSD_GetRgnAttr(k, &a) == -1 && !fd_open);
    openimp_t31_osd_exit();
}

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
    CHECK(fd_open == 1);                    /* after the job */
    __atomic_store_n(&no_wait, 0, __ATOMIC_RELEASE);
    pthread_mutex_lock(&gate);
    let_go = 1;
    pthread_cond_broadcast(&gate_cond);
    pthread_mutex_unlock(&gate);
    pthread_join(t, NULL);
    CHECK(!fd_open && pic[0][0] && !pic[0][16 * W + 16]);       /* as it was when it came */
    openimp_t31_osd_exit();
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
    pthread_mutex_lock(&gate);
    updated = 1;
    pthread_cond_broadcast(&gate_cond);
    pthread_mutex_unlock(&gate);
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
    a.fmt = T31_OSD_PIX_BGRA;
    a.data.picData.pData = px;
    pinned_rgn = region(0, a);
    parked = let_go = waiting = updated = 0;
    pthread_create(&t, NULL, parked_draw, NULL);
    pthread_mutex_lock(&gate);
    while (!parked)
        pthread_cond_wait(&gate_cond, &gate);
    pthread_mutex_unlock(&gate);
    pthread_create(&u, NULL, update_twice, NULL);
    pthread_mutex_lock(&gate);
    while (!waiting && !updated)
        pthread_cond_wait(&gate_cond, &gate);
    if (updated)
        die("a bitmap was written while the IPU reads it");
    let_go = 1;
    pthread_cond_broadcast(&gate_cond);
    pthread_mutex_unlock(&gate);
    pthread_join(t, NULL);
    pthread_join(u, NULL);
    for (i = 0; i < BMP * BMP; i++)
        CHECK(pic[0][i / BMP * W + i % BMP] == 0x33);
    draw(0, 0);
    CHECK(pic[0][0] == 0x77);
    openimp_t31_osd_exit();
}

/* in group 1 as well */
static int both(int h)
{
    IMPOSDGrpRgnAttr g;

    CHECK(IMP_OSD_GetGrpRgnAttr(h, 0, &g) == 0 && IMP_OSD_RegisterRgn(h, 1, &g) == 0);
    return h;
}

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

static void test_stress(int failing)
{
    static uint8_t px[BMP * BMP * 4];
    pthread_t d[4], u[2];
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
    a.fmt = T31_OSD_PIX_BGRA;
    a.data.picData.pData = px;
    painter = both(region(0, a));
    memset(pic[shared_pic], 0, SIZE);
    pthread_create(&u[0], NULL, moving, NULL);
    pthread_create(&u[1], NULL, bitmaps, NULL);
    for (i = 0; i < 4; i++)
        pthread_create(&d[i], NULL, i < 2 ? drawer : same_pic, (void *)(intptr_t)i);
    for (i = 0; i < 4; i++)
        pthread_join(d[i], NULL);
    __atomic_store_n(&stop, 1, __ATOMIC_RELEASE);
    pthread_join(u[0], NULL);
    pthread_join(u[1], NULL);
    openimp_t31_osd_exit();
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
    if (!*only || !strcmp(only, "parked"))
        test_parked();
    if (!*only || !strcmp(only, "pinned"))
        test_pinned();
    if (!*only || !strcmp(only, "stress")) {
        test_stress(0);
        test_stress(1);
    }
    printf("osd lock: OK, %d jobs\n", jobs);
    return 0;
}
