/*
 * mask_gap_test - no frame without the ISP privacy masks reaches a reader on
 * T40 (#2465).  openimp_p1.c and openimp_p3_controls.c against a model of the
 * open T40 driver: 40 ms frames; every MSCA reprogramming (SET_FMT, STREAMON,
 * STREAMOFF, flip, AutoZoom) spoils the frame in flight on every channel, the
 * first two frames after the first start are spoiled, and one in four calls
 * also loses the shadow write (masks gone until they are sent again).
 */
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <time.h>
#define ioctl test_ioctl
#define clock_gettime test_clock
static int test_ioctl(int fd, unsigned long command, ...);
static int test_clock(clockid_t id, struct timespec *t);
#include "../../src/t40/openimp_p1.c"
#undef ioctl
#undef clock_gettime

/* openimp_p3_controls.c; the public headers do not go together with p1.c */
int32_t IMP_ISP_Tuning_SetMask(IMPVI_NUM num, void *mask);
int32_t IMP_ISP_Tuning_SetHVFLIP(IMPVI_NUM num, int *flip);
int32_t IMP_ISP_Tuning_SetAutoZoom(IMPVI_NUM num, int *attr);

#define T 40000
#define TUNE_FD 9
static int64_t vt = 1000000;            /* the raw clock, us */
static struct { int queued[16], n, on; int64_t last; unsigned char *pic[16]; } ch[3];
static int64_t spoil[64];               /* done times of spoiled frames */
static int nspoil, lost, calls, cold = 1, masked, failures, masks_sent;

static int test_clock(clockid_t id, struct timespec *t)
{
    if (id != CLOCK_MONOTONIC_RAW)
        return clock_gettime(id, t);
    t->tv_sec = vt / 1000000;
    t->tv_nsec = vt % 1000000 * 1000;
    return 0;
}

static void disturb(void)
{
    spoil[nspoil++ % 64] = (vt / T + 1) * T;
    if ((++calls & 3) == 0)
        lost = 1;
}

static int bad(int64_t done)
{
    int i;

    for (i = 0; i < 64; i++)
        if (spoil[i] == done)
            return 1;
    return lost;
}

static int test_ioctl(int fd, unsigned long command, ...)
{
    int c = fd - 40, i;
    uint32_t *w;
    va_list a;

    va_start(a, command); w = va_arg(a, uint32_t *); va_end(a);
    if (fd == TUNE_FD) {
        struct { uint32_t num, dir, id; uintptr_t p; } *r = (void *)w;

        if (r->id == 0x08000073 || r->id == 0x08000077) {
            disturb();
        } else {                        /* mask: with the shadow registers of the next frame */
            masks_sent++;
            masked = *(uint8_t *)r->p;
            lost = 0;
        }
        return 0;
    }
    if (command == TISP_VIDIOC_SET_FRAME_FORMAT) {
        ((struct tisp_frame_format *)w)->pix.sizeimage = 16 * 16 * 3 / 2;
        disturb();
    } else if (command == TISP_VIDIOC_STREAMON) {
        disturb();
        ch[c].on = 1;
        ch[c].last = vt / T * T;
        if (cold)
            spoil[nspoil++ % 64] = (vt / T + 2) * T;
        cold = 0;
        vt += 100;
    } else if (command == TISP_VIDIOC_STREAMOFF) {
        ch[c].on = ch[c].n = 0;
        disturb();
    } else if (command == TISP_VIDIOC_QBUF) {
        ch[c].queued[ch[c].n++] = (int)w[0];
    } else if (command == TISP_VIDIOC_DQBUF) {
        int64_t done = ch[c].last + T;

        if (!ch[c].on || !ch[c].n) {
            errno = EAGAIN;
            return -1;
        }
        if (done > vt)
            vt = done + 200;            /* the interrupt and the wake-up */
        ch[c].last = done;
        w[0] = (uint32_t)ch[c].queued[0];
        for (i = 1; i < ch[c].n; i++)
            ch[c].queued[i - 1] = ch[c].queued[i];
        ch[c].n--;
        w[5] = (uint32_t)((done + 100) / 1000000);
        w[6] = (uint32_t)((done + 100) % 1000000);
        ch[c].pic[w[0]][0] = masked && bad(done);
        ch[c].pic[w[0]][1] = 1;
    }
    return 0;
}

int openimp_log_level, openimp_tp_cache_live, openimp_tp_mode_v, openimp_tp_ispmid_v;
volatile uint32_t openimp_video_drop_frames;
int openimp_video_drop_set(void (*cb)(void)) { (void)cb; return 0; }
void imp_log_emit(int prio, const char *tag, const char *fmt, ...) { (void)prio; (void)tag; (void)fmt; }
int OpenIMP_P2_DMAState(uint32_t *b, uint32_t *u) { (void)b; (void)u; return 0; }
void *IMP_MemPool_GetById(int id) { (void)id; return NULL; }
int openimp_t31_ivs_source_active(int fs_chn) { (void)fs_chn; return 0; }
void openimp_t31_ivs_capture(int fs_chn, const void *frame) { (void)fs_chn; (void)frame; }
int64_t OpenIMP_P0_TimeStampBase(void) { return 0; }
static uint32_t phys = 0x6000000;
int DMA_AllocDescriptor(IMPDMABufferInfo *i, int sz, const char *t)
{
    int c = t[7] - '0', n;

    for (n = 0; ch[c].pic[n]; n++)
        ;
    (void)posix_memalign((void **)&ch[c].pic[n], 4096, (size_t)sz);
    i->virt_addr = (uint32_t)(uintptr_t)ch[c].pic[n];
    i->phys_addr = phys += 0x1000;
    return 0;
}
int DMA_AllocDescriptorTop(IMPDMABufferInfo *i, int sz, const char *t) { return DMA_AllocDescriptor(i, sz, t); }
int DMA_FreePhys(uint32_t p) { (void)p; return 0; }
int DMA_RmemFlushCache(void *v, uint32_t s, int d) { (void)v; (void)s; (void)d; return 0; }
int OpenIMP_P2_DMARegion(uint32_t *b, uint32_t *s, void **m) { *b = 0x6000000; *s = 0x1000000; *m = &phys; return 0; }
int64_t IMP_System_GetTimeStamp(void) { return 1; }

#define CHECK(c, ...) do { if (!(c) && failures++ < 12) { fprintf(stderr, "FAIL %d: ", __LINE__); \
                           fprintf(stderr, __VA_ARGS__); fputc('\n', stderr); } } while (0)

/* n frames of a channel; returns the time to the first one in frames */
static int take(int c, int n, const char *what)
{
    int64_t t0 = vt;
    int i, first = 0;

    for (i = 0; i < n; i++) {
        IMPFrameInfo *f = NULL;
        int rc = IMP_FrameSource_GetFrame(c, &f);

        CHECK(rc == 0 && f, "%s: channel %d no frame %d", what, c, i);
        if (rc || !f)
            return -1;
        CHECK(!((unsigned char *)(uintptr_t)f->virAddr)[0], "%s: channel %d frame %d has no mask", what, c, i);
        if (!i)
            first = (int)((vt - t0) / T);
        IMP_FrameSource_ReleaseFrame(c, f);
        vt += 1000;
    }
    return first;
}

static void enable(int c)
{
    memset(ch[c].pic, 0, sizeof(ch[c].pic));
    ch[c].n = 0;
    CHECK(IMP_FrameSource_EnableChn(c) == 0, "EnableChn %d", c);
}

int main(void)
{
    static uint8_t m[288] __attribute__((aligned(4)));
    static int z[15];
    int flip;
    uint16_t win[4] = { 0, 0, 8, 8 };
    int c, i, w, worst = 0;

    setenv("OPENIMP_3A_FEED", "0", 1);
    prepare_p1();
    p1.tuning_enabled = 1;
    p1.tuning_fd = TUNE_FD;
    for (c = 0; c < 2; c++) {
        struct openimp_fs_channel *f = &p1.channels[c];

        f->fd = 40 + c;
        f->created = 1;
        f->attr.picWidth = f->attr.picHeight = 16;
        f->attr.pixFmt = (int32_t)TISP_PIX_FMT_NV12_ENUM;
        f->attr.nrVBs = 3;
        f->attr.outFrmRateNum = 25;
        f->attr.outFrmRateDen = 1;
    }

    /* no masks: nothing is held back */
    enable(0);
    CHECK(take(0, 5, "no mask start") <= 1, "no mask: the start was held back");
    flip = 1;
    IMP_ISP_Tuning_SetHVFLIP(IMPVI_MAIN, &flip);
    CHECK(take(0, 5, "no mask flip") <= 1, "no mask: a flip was held back");
    IMP_FrameSource_DisableChn(0);
#if defined(OPENIMP_T40_MASK_HOLD_H)
    p1_hold_sensor_start();
#endif
    cold = 1;

    /* a mask on both channels */
    for (i = 0; i < 2; i++) {
        m[i * 96] = 1;
        memcpy(m + i * 96 + 2, win, 8);
        m[i * 96 + 12] = 1;
    }
    CHECK(IMP_ISP_Tuning_SetMask(IMPVI_MAIN, m) == 0, "SetMask");
    enable(0);
    w = take(0, 10, "first start");
    CHECK(w <= 3, "first start: %d frames late", w);
    for (i = 0; i < 40; i++) {
        vt += i * 7919 % T;             /* any place in the frame */
        flip = (i + 1) & 3;
        IMP_ISP_Tuning_SetHVFLIP(IMPVI_MAIN, &flip);
        w = take(0, 5, "flip");
        worst = w > worst ? w : worst;
    }
    CHECK(worst <= 2, "flip: %d frames late", worst);
    for (i = 0; i < 20; i++) {
        vt += i * 7919 % T;
        enable(1);
        take(0, 3, "second channel starts");
        take(1, 3, "second channel's own start");
        vt += i * 7919 % T;
        IMP_ISP_Tuning_SetAutoZoom(IMPVI_MAIN, z);
        take(1, 3, "AutoZoom");
        take(0, 3, "AutoZoom");
        vt += i * 7919 % T;
        IMP_FrameSource_DisableChn(1);
        take(0, 3, "second channel stops");
    }
    /* a frame that was done before the call goes to the reader */
    take(0, 2, "before");
    vt = (vt / T + 1) * T + 5000;
    flip = 0;
    IMP_ISP_Tuning_SetHVFLIP(IMPVI_MAIN, &flip);
    CHECK(take(0, 4, "done before the flip") == 0, "a clean frame was held back");
    /* masks taken away: nothing is held back; the empty masks go out again, the driver may show the old ones (#2471) */
    memset(m, 0, sizeof(m));
    CHECK(IMP_ISP_Tuning_SetMask(IMPVI_MAIN, m) == 0, "SetMask off");
    i = masks_sent;
    IMP_ISP_Tuning_SetHVFLIP(IMPVI_MAIN, &flip);
    CHECK(take(0, 4, "mask off") <= 1, "mask off: held back");
    CHECK(masks_sent == i + 1, "mask off: not sent again");
    if (failures)
        return 1;
    puts("t40 mask gap: ok");
    return 0;
}
