/*
 * T40 / T41: every reader of a channel gets every frame (#2306).
 * openimp_p1.c against a model of the frame channel in real time: a sensor
 * that fills the oldest queued buffer every frame, a DQBUF that blocks (T41)
 * or answers ENODATA (T40).  Before the fix a GetFrame at 5 fps beside the
 * encoder took the encoder from 25 to 4 fps on the camera (T41, sc5336), two
 * encoders on one channel got 10 and 13 fps instead of 25 each, and with
 * motion detection started first the encoder got no frame at all.
 */
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <time.h>
#define ioctl test_ioctl
static int test_ioctl(int fd, unsigned long command, ...);
extern int OpenIMP_P1_EncoderFrame(int channel, void **frame, int enc, unsigned int wait_ms) __attribute__((weak));
extern int OpenIMP_P1_FrameOverlay(int channel, void *frame, void (*draw)(int channel, void *frame)) __attribute__((weak));
#include "../../src/t40/openimp_p1.c"
#undef ioctl

#define IV 20000                        /* us per frame */
#define W 128
#define H 72                            /* 80 rows in the capture buffer */
#define SIZE (W * 80 * 3 / 2)

static pthread_mutex_t mx = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t cv = PTHREAD_COND_INITIALIZER;
static int bufs, queued[4], nq, done[4], nd, failures, ivs_on;
static volatile int run, sensor_run, sent, skipped;
static uint32_t stamp[4];
static unsigned char *mem[4];

volatile uint32_t openimp_video_drop_frames;
int openimp_video_drop_set(void (*cb)(void)) { (void)cb; return 0; }
int openimp_t31_ivs_source_active(int c) { (void)c; return ivs_on; }
static int ivs_frames;
void openimp_t31_ivs_capture(int c, const void *f) { (void)c; (void)f; if (ivs_on) ivs_frames++; }
int DMA_RmemFlushCache(void *v, uint32_t s, int d) { (void)v; (void)s; (void)d; return 0; }
int64_t IMP_System_GetTimeStamp(void) { return 1; }
int64_t OpenIMP_P0_TimeStampBase(void) { return 0; }
int64_t OpenIMP_P0_NormalizeMonotonicTimeStamp(uint64_t t) { return (int64_t)t; }
int OpenIMP_FSInject_Active(int c) { (void)c; return 0; }

static void *sensor(void *a)
{
    (void)a;
    while (sensor_run) {
        struct timespec raw;

        usleep(IV);
        clock_gettime(CLOCK_MONOTONIC_RAW, &raw);
        pthread_mutex_lock(&mx);
        sent++;
        if (nq) {
            int b = queued[0];

            memmove(queued, queued + 1, sizeof(queued) - sizeof(queued[0]));
            nq--;
            memset(mem[b], sent & 0x7f, W * 80);
            memset(mem[b] + W * 80, 0x80 | (sent & 0x7f), W * 40);
            stamp[b] = (uint32_t)(raw.tv_sec * 1000000ull + raw.tv_nsec / 1000);
            done[nd++] = b;
            pthread_cond_broadcast(&cv);
        } else {
            skipped++;
        }
        pthread_mutex_unlock(&mx);
    }
    pthread_cond_broadcast(&cv);
    return NULL;
}

static int test_ioctl(int fd, unsigned long command, ...)
{
    struct timespec raw;
    uint32_t *w;
    va_list a;
    int b;

    (void)fd;
    va_start(a, command); w = va_arg(a, uint32_t *); va_end(a);
    pthread_mutex_lock(&mx);
    if (command == TISP_VIDIOC_QBUF) {
        queued[nq++] = (int)w[0];
        if (nq + nd > bufs) { printf("FAIL: buffer %u queued twice\n", w[0]); exit(1); }
    } else if (command == TISP_VIDIOC_DQBUF) {
#if defined(PLATFORM_T41)
        while (!nd && sensor_run)
            pthread_cond_wait(&cv, &mx);
#endif
        if (!nd) {
            pthread_mutex_unlock(&mx);
            errno = ENODATA;
            return -1;
        }
        b = done[0];
        memmove(done, done + 1, sizeof(done) - sizeof(done[0]));
        nd--;
        clock_gettime(CLOCK_MONOTONIC_RAW, &raw);
        w[0] = (uint32_t)b;
        w[5] = (uint32_t)raw.tv_sec;
        w[6] = (uint32_t)(raw.tv_nsec / 1000);
    }
    pthread_mutex_unlock(&mx);
    return 0;
}

static int enc_frame(int enc, void **f)
{
    if (OpenIMP_P1_EncoderFrame)
        return OpenIMP_P1_EncoderFrame(0, f, enc, 1000);
#if defined(PLATFORM_T41)
    return OpenIMP_FrameSource_ConsumerGetFrame(0, (IMPFrameInfo **)f);
#else
    return OpenIMP_T40_FrameSource_WaitFrame(0, f, 20);
#endif
}

/* The OSD in place, as the encoder has it drawn (#2543).  The sensor fills the
 * luma with one value; each drawing adds 1 to a corner, slowly. */
static int osd_on, osd_wrong[2], osd_early;
static volatile int osd_reading;
static unsigned char *luma(void *f) { return mem[((IMPFrameInfo *)f)->index]; }
static void osd_draw(int channel, void *f)
{
    (void)channel;
    if (osd_reading & (1 << ((IMPFrameInfo *)f)->index))
        osd_early++;            /* another channel encodes this buffer now */
    usleep(500);
    __atomic_add_fetch(&luma(f)[0], 1, __ATOMIC_SEQ_CST);
}
static void osd(int e, IMPFrameInfo *f)
{
    if (!OpenIMP_P1_FrameOverlay)
        osd_draw(0, f);         /* before #2543: every channel for itself */
    else if (!OpenIMP_P1_FrameOverlay(0, f, osd_draw))
        osd_wrong[e]++;
}

static int enc_n[2], enc_back[2], enc_stall;
static void *encoder(void *a)
{
    int e = (int)(intptr_t)a;
    int64_t last = 0;

    while (run) {
        IMPFrameInfo *f = NULL;

        if (enc_frame(e, (void **)&f) != 0 || !f)
            continue;
        if (f->index >= 0) {
            enc_n[e]++;
            if (f->timeStamp <= last)
                enc_back[e]++;
            last = f->timeStamp;
        }
        if (osd_on && f->index >= 0) {
            unsigned char a0, b0;

            osd(e, f);
            __atomic_or_fetch(&osd_reading, 1 << f->index, __ATOMIC_SEQ_CST);
            a0 = luma(f)[0];
            usleep(3000);
            b0 = luma(f)[0];
            if (a0 != b0 || a0 != (unsigned char)(luma(f)[W + 1] + 1))
                osd_wrong[e]++;
        }
        if (e == 1 && enc_stall) {      /* one picture that takes very long */
            int i;

            for (i = 0; i < enc_stall && run; i++)
                usleep(1000);
        }
        usleep(3000);
        __atomic_and_fetch(&osd_reading, ~(1 << f->index), __ATOMIC_SEQ_CST);
        IMP_FrameSource_ReleaseFrame(0, f);
    }
    return NULL;
}

static int app_n, app_hold, app_pause;
static void *app(void *a)
{
    (void)a;
    while (run) {
        IMPFrameInfo *f = NULL;

        if (IMP_FrameSource_GetFrame(0, &f) != 0 || !f) {
            usleep(1000);
            continue;
        }
        app_n++;
        usleep(app_hold);
        IMP_FrameSource_ReleaseFrame(0, f);
        usleep(app_pause);
    }
    return NULL;
}

static void up(int n, int depth)
{
    struct openimp_fs_channel *chn;
    int i;

    lock_p1(); prepare_p1(); unlock_p1();
    chn = &p1.channels[0];
    memset(chn, 0, sizeof(*chn));
    chn->fd = 42; chn->created = 1; chn->depth = (uint32_t)depth;
    chn->attr.picWidth = W; chn->attr.picHeight = H;
    chn->attr.outFrmRateNum = 1000000 / IV; chn->attr.outFrmRateDen = 1;
    chn->attr.pixFmt = TISP_PIX_FMT_NV12_ENUM;
    nq = nd = sent = skipped = 0;
    bufs = n;
    for (i = 0; i < n; i++) {
        chn->buffers[i].physical = 0x6000000u + (uint32_t)i * 0x10000u;
        chn->buffers[i].virtual_address = mem[i];
        chn->buffers[i].size = SIZE;
        p1_mark_queued(&chn->buffers[i]);
        queued[nq++] = i;
    }
    chn->buffer_count = (uint32_t)n;
    chn->enabled = 1;
    sensor_run = 1;
}

static int last_try;                    /* a loaded host may starve a thread: best of three */
static int slow;                        /* a rate of this try was too low */

static void check(const char *what, int ok)
{
    printf("%s: %s\n", ok ? "ok  " : "FAIL", what);
    failures += !ok;
}

/* frame rates only: everything else must hold in every run (#2545) */
static void check_rate(const char *what, int ok)
{
    if (!ok && !last_try) {
        printf("again: %s\n", what);
        slow = 1;
        return;
    }
    check(what, ok);
}

/* encs encoders, hold/pause of a GetFrame loop (hold < 0: none), motion */
static void scene_once(const char *name, int n, int encs, int hold, int pause, int ivs)
{
    pthread_t s, e[2], g, v;
    char t[160];
    int i, frames;

    enc_n[0] = enc_n[1] = enc_back[0] = enc_back[1] = app_n = ivs_frames = 0;
    osd_wrong[0] = osd_wrong[1] = osd_early = osd_reading = 0;
    app_hold = hold; app_pause = pause; ivs_on = ivs;
    up(n, 2);
    run = 1;
    pthread_create(&s, NULL, sensor, NULL);
    if (ivs) {
        pthread_once(&p1_ivs_feeder_once, p1_ivs_feeder_start);
        usleep(400000);                 /* motion runs before the encoder starts */
    }
    (void)v;
    for (i = 0; i < encs; i++)
        pthread_create(&e[i], NULL, encoder, (void *)(intptr_t)i);
    if (hold >= 0)
        pthread_create(&g, NULL, app, NULL);
    usleep(enc_stall ? 900000 : 100000);        /* a stalled encoder: after its 500 ms */
    enc_n[0] = enc_n[1] = 0;
    frames = sent;
    usleep(1500000);
    frames = sent - frames;
    for (i = 0; i < encs; i++) {
        if (enc_stall && i == 1)
            continue;
        snprintf(t, sizeof(t), "%s: encoder %d got %d of %d frames", name, i, enc_n[i], frames);
        check_rate(t, enc_n[i] * 100 >= frames * (enc_stall ? 40 : 90));
        snprintf(t, sizeof(t), "%s: encoder %d: %d frames back in time", name, i, enc_back[i]);
        check(t, !enc_back[i]);
        if (osd_on) {
            snprintf(t, sizeof(t), "%s: encoder %d: %d pictures with a wrong OSD", name, i, osd_wrong[i]);
            check(t, !osd_wrong[i]);
        }
    }
    if (osd_on) {
        snprintf(t, sizeof(t), "%s: %d frames drawn while another channel encodes them", name, osd_early);
        check(t, !osd_early);
    }
    if (hold >= 0) {
        snprintf(t, sizeof(t), "%s: GetFrame got %d frames", name, app_n);
        check_rate(t, app_n >= 3);
    }
    if (ivs)
        check_rate("motion saw frames", ivs_frames > frames / 2);
    run = 0;
    for (i = 0; i < encs; i++)
        pthread_join(e[i], NULL);
    if (hold >= 0)
        pthread_join(g, NULL);
    ivs_on = 0;
    usleep(150000);
    /* nothing stays behind: every buffer is queued or done in the driver */
    if (OpenIMP_P1_EncoderFrame) {
        extern void OpenIMP_P1_EncoderReset(int) __attribute__((weak));

        OpenIMP_P1_EncoderReset(0);
        OpenIMP_P1_EncoderReset(1);
        /* a buffer between the driver and the DQBUF worker counts a moment later */
        for (i = 0; i < 200; i++) {
            pthread_mutex_lock(&mx);
            frames = nq + nd + p1_dqw[0].done;
            pthread_mutex_unlock(&mx);
            if (frames == n)
                break;
            usleep(10000);
        }
        snprintf(t, sizeof(t), "%s: %d of %d buffers back", name, frames, n);
        check(t, frames == n);
    }
    p1.channels[0].enabled = 0;
    sensor_run = 0;
    pthread_join(s, NULL);
    p1_dqw_stop(0);
    usleep(50000);
}

static void scene(const char *name, int n, int encs, int hold, int pause, int ivs)
{
    int i;

    for (i = 0; i < 3; i++) {
        slow = 0;
        last_try = i == 2;
        scene_once(name, n, encs, hold, pause, ivs);
        if (!slow)
            break;
    }
}

static void copy(void)
{
    IMPFrameInfo *f = NULL, *g = NULL;
    const unsigned char *p;
    pthread_t s;

    IMP_FrameSource_SetFrameDepth(0, 0);    /* the copies of the reader threads: virAddr has 32 bits */
    up(2, 2);
    pthread_create(&s, NULL, sensor, NULL);
    check("GetFrame with a depth", IMP_FrameSource_GetFrame(0, &f) == 0 && f);
    check("vendor layout: no padding rows, no physical address", f && f->size == W * H * 3 / 2 && !f->phyAddr);
    p = f ? (const unsigned char *)(uintptr_t)f->virAddr : NULL;
    check("chroma behind the picture height", p && f->size == W * H * 3 / 2 && !(p[W * H - 1] & 0x80) && (p[W * H] & 0x80));
    check("second frame", IMP_FrameSource_GetFrame(0, &g) == 0 && g && g != f);
    usleep(100000);
    check("both buffers stay in the ring", p1.channels[0].buffers[0].queued && p1.channels[0].buffers[1].queued);
    check("release", IMP_FrameSource_ReleaseFrame(0, f) == 0);
    check("second release refused", IMP_FrameSource_ReleaseFrame(0, f) == -1);
    IMP_FrameSource_SetFrameDepth(0, 0);
    check("a held copy survives depth 0", g && ((const unsigned char *)(uintptr_t)g->virAddr)[W * H] & 0x80);
    check("release after depth 0", IMP_FrameSource_ReleaseFrame(0, g) == 0);
    p1.channels[0].enabled = 0;
    sensor_run = 0;
    pthread_join(s, NULL);
    p1_dqw_stop(0);
}

int main(void)
{
    int i;

    setbuf(stdout, NULL);
    setenv("OPENIMP_FALLBACK_TIMEOUT_MS", "60000", 1);
    for (i = 0; i < 4; i++)
        mem[i] = malloc(SIZE);
    scene("encoder alone", 2, 1, -1, 0, 0);
    scene("GetFrame 5 fps", 2, 1, 1000, 200000, 0);
    scene("GetFrame held 300 ms", 2, 1, 300000, 0, 0);
    scene("two encoders", 3, 2, -1, 0, 0);
    scene("two encoders + GetFrame", 3, 2, 0, 0, 0);
    scene("motion first", 3, 1, -1, 0, 1);
    osd_on = 1;
    scene("two encoders with OSD", 3, 2, -1, 0, 0);
    osd_on = 0;
    enc_stall = 6000;
    scene("one of two encoders stalled, 2 buffers", 2, 2, -1, 0, 0);
    enc_stall = 0;
    copy();
    printf("frame_share: %d failures\n", failures);
    return failures != 0;
}
