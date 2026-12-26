/*
 * T40: a channel start asks the driver for frames without the help of a second
 * thread, and a waiter of the FrameSource lock leaves the CPU to the holder
 * (#2473).  On a camera with a busy CPU 3 of 480 channel starts ended without
 * one DQBUF ioctl although a frame was ready (kernel counters of the done
 * ring): the request waited for the DQBUF worker, the stream showed NO SENSOR
 * SIGNAL until the next restart.  Here the worker never gets the CPU.
 */
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <time.h>
#include <pthread.h>
#define P1_T40_OPEN_DQBUF "/"           /* the open driver is there */
#define ioctl test_ioctl
#define pthread_create test_create
static int test_ioctl(int fd, unsigned long command, ...);
static int test_create(pthread_t *t, const pthread_attr_t *a, void *(*fn)(void *), void *arg);
#include "../../src/t40/openimp_p1.c"
#undef ioctl
#undef pthread_create

#define T 10000
#define FD 40
static int64_t start_us;
static int queued[8], nq, dqbufs, frames, mute, failures, workers;

static int test_create(pthread_t *t, const pthread_attr_t *a, void *(*fn)(void *), void *arg)
{
    (void)a; (void)arg;
    memset(t, 0, sizeof(*t));
    if (fn == p1_dqw_main)
        workers++;
    return 0;                           /* created, never scheduled */
}

static int64_t now_us(clockid_t id)
{
    struct timespec t;

    clock_gettime(id, &t);
    return (int64_t)t.tv_sec * 1000000 + t.tv_nsec / 1000;
}

static int test_ioctl(int fd, unsigned long command, ...)
{
    uint32_t *w;
    va_list a;
    int i;

    va_start(a, command); w = va_arg(a, uint32_t *); va_end(a);
    if (fd != FD)
        return 0;
    if (command == TISP_VIDIOC_SET_FRAME_FORMAT) {
        ((struct tisp_frame_format *)w)->pix.sizeimage = 16 * 16 * 3 / 2;
    } else if (command == TISP_VIDIOC_STREAMON) {
        start_us = now_us(CLOCK_MONOTONIC_RAW);
        frames = 0;
    } else if (command == TISP_VIDIOC_STREAMOFF) {
        nq = 0;
    } else if (command == TISP_VIDIOC_QBUF) {
        queued[nq++] = (int)w[0];
    } else if (command == TISP_VIDIOC_DQBUF) {
        int64_t done = start_us + (int64_t)(frames + 1) * T;

        dqbufs++;
        if (mute || !nq || now_us(CLOCK_MONOTONIC_RAW) < done) {
            errno = ENODATA;
            return -1;
        }
        frames++;
        w[0] = (uint32_t)queued[0];
        w[5] = (uint32_t)(done / 1000000);
        w[6] = (uint32_t)(done % 1000000);
        for (i = 1; i < nq; i++)
            queued[i - 1] = queued[i];
        nq--;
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
int DMA_AllocDescriptor(IMPDMABufferInfo *i, int sz, const char *t)
{
    static unsigned char mem[8][4096] __attribute__((aligned(4096)));
    static int n;

    (void)t;
    if (sz > 4096)
        return -1;
    i->virt_addr = (uint32_t)(uintptr_t)mem[n++ % 8];
    i->phys_addr = 0x6000000;
    return 0;
}
int DMA_AllocDescriptorTop(IMPDMABufferInfo *i, int sz, const char *t) { return DMA_AllocDescriptor(i, sz, t); }
int DMA_FreePhys(uint32_t p) { (void)p; return 0; }
int DMA_RmemFlushCache(void *v, uint32_t s, int d) { (void)v; (void)s; (void)d; return 0; }
int OpenIMP_P2_DMARegion(uint32_t *b, uint32_t *s, void **m) { static int z; *b = 0x6000000; *s = 0x1000000; *m = &z; return 0; }
int64_t IMP_System_GetTimeStamp(void) { return 1; }

#define CHECK(c, ...) do { if (!(c) && failures++ < 12) { fprintf(stderr, "FAIL %d: ", __LINE__); \
                           fprintf(stderr, __VA_ARGS__); fputc('\n', stderr); } } while (0)

/* the encoder's wait: slices of 20 ms, limit ms */
static int wait_frame(int limit_ms, int64_t *took_us, int *slices)
{
    int64_t t0 = now_us(CLOCK_MONOTONIC);
    void *f;

    *slices = 0;
    do {
        ++*slices;
        if (OpenIMP_T40_FrameSource_WaitFrame(0, &f, 20) == 0) {
            *took_us = now_us(CLOCK_MONOTONIC) - t0;
            CHECK(((IMPFrameInfo *)f)->index != 0x7fff, "a fallback picture instead of the camera frame");
            IMP_FrameSource_ReleaseFrame(0, f);
            return 0;
        }
        *took_us = now_us(CLOCK_MONOTONIC) - t0;
    } while (*took_us < (int64_t)limit_ms * 1000);
    return -1;
}

static int64_t waiter_cpu_us;
static void *lock_waiter(void *arg)
{
    int64_t t0 = now_us(CLOCK_THREAD_CPUTIME_ID);

    (void)arg;
    lock_p1();
    unlock_p1();
    waiter_cpu_us = now_us(CLOCK_THREAD_CPUTIME_ID) - t0;
    return NULL;
}

int main(void)
{
    struct openimp_fs_channel *f = &p1.channels[0];
    pthread_t t;
    int64_t took = 0;
    int i, slices;

    setenv("OPENIMP_3A_FEED", "0", 1);
    prepare_p1();
    f->fd = FD;
    f->created = 1;
    f->attr.picWidth = f->attr.picHeight = 16;
    f->attr.pixFmt = (int32_t)TISP_PIX_FMT_NV12_ENUM;
    f->attr.nrVBs = 2;
    f->attr.outFrmRateNum = 100;
    f->attr.outFrmRateDen = 1;

    for (i = 0; i < 5; i++) {
        CHECK(IMP_FrameSource_EnableChn(0) == 0, "EnableChn");
        CHECK(p1_fb[0].enabled, "the fallback is not armed, no test");
        dqbufs = 0;
        CHECK(wait_frame(500, &took, &slices) == 0, "start %d: no frame in 500 ms, %d DQBUF ioctls", i, dqbufs);
        CHECK(IMP_FrameSource_DisableChn(0) == 0, "DisableChn");
    }
    CHECK(!workers, "%d DQBUF worker threads for a driver that answers at once", workers);

    /* no frames: a slice ends after its 20 ms, it does not spin and does not hang */
    CHECK(IMP_FrameSource_EnableChn(0) == 0, "EnableChn");
    mute = 1;
    dqbufs = 0;
    CHECK(wait_frame(200, &took, &slices) != 0, "a frame out of nothing");
    CHECK(slices <= 11 && took < 400000, "200 ms without frames: %d slices, %d ms", slices, (int)(took / 1000));
    CHECK(dqbufs >= 5 && dqbufs <= 250, "200 ms without frames: %d DQBUF ioctls", dqbufs);
    IMP_FrameSource_DisableChn(0);

    /* 60 ms with the lock held by another thread: the waiter sleeps */
    lock_p1();
    CHECK(pthread_create(&t, NULL, lock_waiter, NULL) == 0, "pthread_create");
    usleep(60000);
    unlock_p1();
    pthread_join(t, NULL);
    CHECK(waiter_cpu_us < 25000, "a waiter of the lock used %d ms CPU in 60 ms", (int)(waiter_cpu_us / 1000));

    if (failures)
        return 1;
    puts("t40 restart dqbuf: ok");
    return 0;
}
