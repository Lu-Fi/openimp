/*
 * p2_lock_order_t21_test - #1072: on the T21/T30 pull path a 1080p JPEG
 * (snapshot, lent from channel 0) must not overtake channel 1, which waits
 * for p2_core_lock with one of its two capture buffers taken.
 *
 * src/t40/openimp_p2_encoder.c (PLATFORM_T21) against a fake capture
 * driver and a fake Helix VPU:
 *  - two sources, 2 capture buffers each, one frame every PERIOD_US; a
 *    source with no buffer queued to the driver at a frame start loses
 *    that frame (the ISP address FIFO ran empty), so a buffer must come
 *    back within one period;
 *  - one VPU: every Process (AVC or JPEG) is a job that waits for the
 *    previous job and then takes its job time, served in arrival order
 *    like the kernel soc_vpu RUN (tests/t23/fake_helixd.c);
 *  - the application: one PollingStream thread per video channel and a
 *    JPEG thread at 5 fps on channel 2 (group 0, lent from channel 0).
 * Pass (vendor libimp 1.0.33 order): channel 1 loses no frame, channel 0
 * at most one frame in a row.  Old code (JPEG outside p2_core_lock, plain
 * mutex): channel 1 loses frames and channel 0 loses two in a row.
 *
 * #1147: runs on both encode models.  Push (default, vendor 1.0.33
 * module_thread: the capture worker kicks Encoder-N, PollingStream only
 * waits): isp_frame() calls OpenIMP_FS_PushEncode() like the capture
 * worker.  Pull: OPENIMP_T20_PUSH=0.  P2_APP_HOLD_US=n makes the channel-0
 * application hold every 10th stream for n us (sending an IDR picture
 * over the network): push must still lose at most one frame in a row,
 * pull loses two or more (the #1147 gaps; checked, so the test notices
 * when the reproduction stops working).
 */
#define _GNU_SOURCE
#include <pthread.h>
#include <time.h>
#include <errno.h>
#include <stdint.h>
#include <unistd.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <imp/imp_encoder.h>
#include <imp/imp_system.h>
#include "dma_alloc.h"

int EncoderExit(void);
static int failures;
#define CHECK(cond) do { if (!(cond)) { failures++; \
    fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond); } } while (0)

/* ---- the rest of libimp ---- */
int DMA_AllocDescriptor(IMPDMABufferInfo *info, int size, const char *tag)
{ (void)info; (void)size; (void)tag; return -1; }
int DMA_FreePhys(uint32_t phys) { (void)phys; return 0; }
int DMA_RmemFlushCache(void *virt, uint32_t size, int dir)
{ (void)virt; (void)size; (void)dir; return 0; }
static int hw_jpeg = 1;
int OpenIMP_HelixJpeg_Available(void) { return hw_jpeg; }
int OpenIMP_HelixJpeg_AvailableNoWait(void) { return hw_jpeg; }
/* the sensor rate (stretched x2): output == sensor, every frame as it
 * comes (#962), no wall-clock pacing, as on the device */
int OpenIMP_EncoderSourceFps(uint32_t *num, uint32_t *den)
{ *num = 25; *den = 2; return 0; }
int openimp_t23_persist_enabled(void) { return 0; }
int openimp_t23_persist_write(const char *a, const void *b, unsigned int c)
{ (void)a; (void)b; (void)c; return 0; }
int openimp_t31_osd_apply_ex(int group, void *frame, unsigned int flags)
{ (void)group; (void)frame; (void)flags; return 0; }

int AL_Codec_Encode_JpegSkipped(void *c) { (void)c; return 0; }
int AL_Codec_Encode_InsertUserData(void *c, const void *d, unsigned int s, unsigned int n, unsigned int m)
{ (void)c; (void)d; (void)s; (void)n; (void)m; return 0; }
int AL_Codec_Encode_SetJpegSkip(void *c, int a) { (void)c; (void)a; return 0; }
int AL_Codec_Encode_SetJpegSrcPitch(void *c, uint32_t p) { (void)c; (void)p; return 0; }
int AL_Codec_Encode_SetJpegQl(void *c, int a, const uint8_t *b) { (void)c; (void)a; (void)b; return 0; }
#define STUB0(name) int name(void *codec) { (void)codec; return 0; }
#define STUB1(name, t) int name(void *codec, t a) { (void)codec; (void)a; return 0; }
STUB0(AL_Codec_Encode_RequestIDR)
STUB1(AL_Codec_Encode_SetEntropyMode, int)
STUB1(AL_Codec_Encode_SetGopLength, int)
int AL_Codec_Encode_GetGopLength(void *codec, uint32_t *gop) { (void)codec; (void)gop; return -1; }
int AL_Codec_Encode_GetRunningRate(void *codec, uint32_t *n, uint32_t *d) { (void)codec; (void)n; (void)d; return -1; }
STUB1(AL_Codec_Encode_SetQp, void *)
STUB1(AL_Codec_Encode_SetStreamBufferCount, int)
STUB1(AL_Codec_Encode_SetStreamBufferSize, int)
STUB1(AL_Codec_Encode_SetQpIPDelta, int)
STUB1(AL_Codec_Encode_SetRcParam, void *)
STUB1(AL_Codec_Encode_SetRcExtras, const void *)
STUB1(AL_Codec_Encode_SetFrameRate, void *)
STUB1(AL_Codec_Encode_GetFrameRate, void *)
STUB1(AL_Codec_Encode_SetGopParam, void *)
int AL_Codec_Encode_SetBitRate(void *c, int a, int b) { (void)c; (void)a; (void)b; return 0; }
int AL_Codec_Encode_SetQpBounds(void *c, int a, int b) { (void)c; (void)a; (void)b; return 0; }
int AL_Codec_Encode_SetDefaultParam(void *p) { (void)p; return 0; }
int AL_Codec_Encode_SetSameSceneGops(void *c, uint32_t g) { (void)c; (void)g; return 0; }
int AL_Codec_Encode_SetHSkip(void *c, uint32_t t, uint32_t m, uint32_t n, int sc, int bl)
{ (void)c; (void)t; (void)m; (void)n; (void)sc; (void)bl; return 0; }
int AL_Codec_Encode_SetHSkipMax(void *c, int max_type) { (void)c; (void)max_type; return 0; }
int AL_Codec_Encode_SetFisheye(void *c, int en) { (void)c; (void)en; return 0; }
int AL_Codec_Encode_SetChangeRef(void *c, int en) { (void)c; (void)en; return 0; }
int AL_Codec_Encode_SetMbRC(void *c, int e) { (void)c; (void)e; return 0; }
int AL_Codec_Encode_SetColor2Grey(void *c, int e) { (void)c; (void)e; return 0; }
int AL_Codec_Encode_SetRoi(void *c, uint32_t i, const uint8_t e[7]) { (void)c; (void)i; (void)e; return 0; }
int AL_Codec_Encode_SetChromaQpOffset(void *c, int o) { (void)c; (void)o; return 0; }
int AL_Codec_Encode_GetChromaQpOffset(void *c, int *o) { (void)c; *o = 0; return 0; }
int AL_Codec_Encode_SetCrop(void *c, int e, uint32_t x, uint32_t y, uint32_t w, uint32_t h)
{ (void)c; (void)e; (void)x; (void)y; (void)w; (void)h; return 0; }
int AL_Codec_Encode_GetCrop(void *c, int *e, uint32_t *x, uint32_t *y, uint32_t *w, uint32_t *h)
{ (void)c; *e = 0; *x = *y = *w = *h = 0; return 0; }
int AL_Codec_Encode_SetRcTrig(void *c, float l, int m) { (void)c; (void)l; (void)m; return 0; }
int AL_Codec_Encode_SetSuperFrame(void *c, uint32_t m, uint32_t i, uint32_t p)
{ (void)c; (void)m; (void)i; (void)p; return 0; }

/* ---- timing: a 25 fps frame stretched x2 for host scheduling margin;
 * AVC0 + AVC1 + JPEG > one period, as a 1080p snapshot on T21 ---- */
/* Time dilation (#1339): P2_TIME_SCALE=n multiplies every duration of the model (frame period, job times, app hold)
 * by n; the relations the checks rely on stay the same, so a loaded host can be given more margin. The make check
 * target runs the test through timed_retry.sh (scale 1, 2, 4). */
static uint64_t tscale = 1;
#define PERIOD_US   (80000u * tscale)
#define AVC0_US     (40000u * tscale)       /* 1080p H.264 picture */
#define AVC1_US     (10000u * tscale)       /* 360p H.264 picture */
#define JPEG_US     (44000u * tscale)       /* 1080p JPEG */
#define RUN_FRAMES    100       /* 8 s */
#define JPEG_EVERY  (5 * PERIOD_US)  /* the 5 fps snapshot thread */

static uint64_t mono_us(void)
{
    struct timespec ts;

    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (uint64_t)ts.tv_sec * 1000000u + (uint64_t)ts.tv_nsec / 1000u;
}

/* Host noise (#2221): every sleep of the model measures how late it woke up. A run that fails while one of the
 * model's own sleeps was late by more than a tenth of a frame period says nothing about the library (a descheduled
 * model thread loses a frame in any code), so it is reported as noisy (exit 77) and timed_retry.sh runs it again;
 * a failure on a quiet host stays a failure. The lateness is counted from the moment the thread was ready
 * (`since`), so time spent blocked inside the library is not taken for host noise. */
static uint64_t jitter_max_us;
static uint64_t stall_us;       /* P2_TEST_STALL_US: the classifier below is tested with one forced late wake-up */
static int stalled;
static uint64_t t_start;
#define JITTER_LIMIT_US (PERIOD_US / 10u)

static void note_late(uint64_t want, uint64_t since)
{
    uint64_t n = mono_us(), from = want > since ? want : since;

    uint64_t cur = __atomic_load_n(&jitter_max_us, __ATOMIC_RELAXED);

    while (n > from && n - from > cur &&
           !__atomic_compare_exchange_n(&jitter_max_us, &cur, n - from, 0, __ATOMIC_RELAXED, __ATOMIC_RELAXED))
        ;
}

static void model_sleep(uint64_t us)
{
    uint64_t t0 = mono_us();

    usleep((useconds_t)us);
    note_late(t0 + us, t0);
}

static void sleep_until(uint64_t t, uint64_t since)
{
    uint64_t n = mono_us();

    if (t > n)
        usleep((useconds_t)(t - n));
    if (stall_us && !stalled && n > t_start + 20u * PERIOD_US) {   /* test hook: one descheduled model thread */
        stalled = 1;
        usleep((useconds_t)stall_us);
    }
    note_late(t, since);
}

/* ---- fake capture driver + VBM ready queue (2 sources, 2 buffers) ---- */
#define SRCS 2
#define BUFS 2
typedef struct {            /* = P2SyntheticFrame on T21 */
    int32_t index;
    int32_t pool_index;
    uint32_t width;
    uint32_t height;
    uint32_t pixel_format;
    uint32_t size;
    uint32_t physical_address;
    uint32_t virtual_address;
    int64_t timestamp;
    uint8_t pad[64];
} FakeFrame;
static pthread_mutex_t vq = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t vcond = PTHREAD_COND_INITIALIZER;
static FakeFrame frames[SRCS][BUFS];
static uint8_t pixels[SRCS][BUFS][4096];
static int in_driver[SRCS][BUFS];       /* queued to the ISP */
static int filling[SRCS];               /* buffer being written, -1: none */
static int ready[SRCS][BUFS + 1];
static int nready[SRCS];
static unsigned int ready_seq[SRCS];
static int lost[SRCS], lost_run[SRCS], lost_run_max[SRCS], captured[SRCS];
static int released[SRCS];
static uint64_t ready_at[SRCS][BUFS], hold_max_us[SRCS];
static int trace = 0;
#define TR(...) do { if (trace) fprintf(stderr, __VA_ARGS__); } while (0)

/* frame end of source s: the filled buffer goes to the ready queue, the
 * next frame needs a buffer queued to the driver */
extern int OpenIMP_FS_PushEncode(int source_channel);
static int push_mode = 1;           /* OPENIMP_T20_PUSH != 0, as the library */
static uint64_t app_hold_us;        /* P2_APP_HOLD_US */

static void isp_frame(int s, int64_t ts)
{
    int b;

    pthread_mutex_lock(&vq);
    if (filling[s] >= 0) {
        b = filling[s];
        frames[s][b].timestamp = ts;
        ready_at[s][b] = (uint64_t)ts;
        ready[s][nready[s]++] = b;
        ready_seq[s]++;
        captured[s]++;
        lost_run[s] = 0;
    } else {
        TR("%6llu LOST s%d\n", (unsigned long long)(mono_us() - t_start) / 1000u, s);
        lost[s]++;
        if (++lost_run[s] > lost_run_max[s])
            lost_run_max[s] = lost_run[s];
    }
    filling[s] = -1;
    for (b = 0; b < BUFS; b++)
        if (in_driver[s][b]) {
            in_driver[s][b] = 0;
            filling[s] = b;
            break;
        }
    pthread_cond_broadcast(&vcond);
    pthread_mutex_unlock(&vq);
    if (push_mode)          /* framesource_tseries.c: after the publish */
        (void)OpenIMP_FS_PushEncode(s);
}

int VBMGetFrame(int chn, void **frame)
{
    int ret = -1;

    if (chn < 0 || chn >= SRCS)
        return -1;
    pthread_mutex_lock(&vq);
    if (nready[chn]) {
        *frame = &frames[chn][ready[chn][0]];
        memmove(&ready[chn][0], &ready[chn][1], sizeof(int) * BUFS);
        nready[chn]--;
        ret = 0;
        TR("%6llu get s%d\n", (unsigned long long)(mono_us() - t_start) / 1000u, chn);
    }
    pthread_mutex_unlock(&vq);
    return ret;
}

int IMP_FrameSource_GetFrame(int chn, void **frame) { (void)chn; (void)frame; return -1; }

int IMP_FrameSource_ReleaseFrame(int chn, void *frame)
{
    int b;

    if (chn < 0 || chn >= SRCS)
        return -1;
    b = (int)((FakeFrame *)frame - frames[chn]);
    if (b < 0 || b >= BUFS)
        return -1;
    pthread_mutex_lock(&vq);
    {
        uint64_t h = mono_us() - ready_at[chn][b];

        if (h > hold_max_us[chn])
            hold_max_us[chn] = h;
        TR("%6llu rel s%d b%d hold %llu\n", (unsigned long long)(mono_us() - t_start) / 1000u,
           chn, b, (unsigned long long)h / 1000u);
    }
    /* back in the ISP address FIFO: used from the next frame start on */
    in_driver[chn][b] = 1;
    released[chn]++;
    pthread_mutex_unlock(&vq);
    return 0;
}

unsigned int VBMReadySequence(int chn)
{
    unsigned int v;

    pthread_mutex_lock(&vq);
    v = chn >= 0 && chn < SRCS ? ready_seq[chn] : 0u;
    pthread_mutex_unlock(&vq);
    return v;
}

int VBMWaitReady(int chn, unsigned int seq, uint32_t us)
{
    struct timespec until;
    int moved;

    if (chn < 0 || chn >= SRCS)
        return -1;
    clock_gettime(CLOCK_REALTIME, &until);
    until.tv_nsec += (long)us * 1000L;
    until.tv_sec += until.tv_nsec / 1000000000L;
    until.tv_nsec %= 1000000000L;
    pthread_mutex_lock(&vq);
    while (ready_seq[chn] == seq &&
           pthread_cond_timedwait(&vcond, &vq, &until) != ETIMEDOUT)
        ;
    moved = ready_seq[chn] != seq;
    pthread_mutex_unlock(&vq);
    return moved ? 0 : -1;
}

void VBMWakeReaders(int chn)
{
    if (chn < 0 || chn >= SRCS)
        return;
    pthread_mutex_lock(&vq);
    ready_seq[chn]++;
    pthread_cond_broadcast(&vcond);
    pthread_mutex_unlock(&vq);
}
void VBMNotePull(int chn) { (void)chn; }
int VBMExpireReady(int chn, uint32_t max_age_ms, int query)
{ (void)chn; (void)max_age_ms; (void)query; return 0; }
unsigned int VBMReadyTag(int chn) { return VBMReadySequence(chn); }
int VBMExpireReadyUpTo(int chn, unsigned int tag) { (void)chn; (void)tag; return 0; }
void VBMNoteFrameReader(int chn) { (void)chn; }
int VBMFrameReaderActive(int chn) { (void)chn; return 0; }

/* ---- fake Helix VPU: one job at a time, FIFO like soc_vpu RUN ---- */
typedef struct { int id; int streams; } FakeCodec;
static pthread_mutex_t vpu = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t vpu_turn = PTHREAD_COND_INITIALIZER;
static unsigned int vpu_next, vpu_serving;
static int codecs, encoded[4];
static int job_us[4];

int AL_Codec_Encode_Create(void **codec, void *params)
{
    FakeCodec *c = calloc(1, 64);

    (void)params;
    if (!c)
        return -1;
    pthread_mutex_lock(&vpu);
    c->id = codecs++ % 4;
    pthread_mutex_unlock(&vpu);
    *codec = c;
    return 0;
}
int AL_Codec_Encode_Destroy(void *codec) { free(codec); return 0; }

int AL_Codec_Encode_Process(void *codec, void *f, void *u)
{
    FakeCodec *c = codec;
    unsigned int ticket;

    (void)f; (void)u;
    pthread_mutex_lock(&vpu);
    ticket = vpu_next++;
    while (ticket != vpu_serving)
        pthread_cond_wait(&vpu_turn, &vpu);
    pthread_mutex_unlock(&vpu);
    TR("%6llu job c%d\n", (unsigned long long)(mono_us() - t_start) / 1000u, c->id);
    model_sleep((uint64_t)job_us[c->id]);
    pthread_mutex_lock(&vpu);
    vpu_serving++;
    encoded[c->id]++;
    c->streams++;
    pthread_cond_broadcast(&vpu_turn);
    pthread_mutex_unlock(&vpu);
    return 0;
}

int AL_Codec_Encode_GetStream(void *codec, void **s, void **u)
{
    static uint32_t hw_stream[4][32];
    FakeCodec *c = codec;
    int ret = 1;

    pthread_mutex_lock(&vpu);
    if (c->streams) {
        c->streams--;
        *s = hw_stream[c->id];
        *u = NULL;
        ret = 0;
    }
    pthread_mutex_unlock(&vpu);
    return ret;
}
int AL_Codec_Encode_ReleaseStream(void *c, void *s, void *u) { (void)c; (void)s; (void)u; return 0; }

/* ---- the application ---- */
static volatile int running = 1;

static void *video_thread(void *arg)
{
    int ch = (int)(intptr_t)arg;
    IMPEncoderStream st;
    unsigned int n = 0;

    while (running) {
        if (IMP_Encoder_PollingStream(ch, 100) != 0)
            continue;
        if (ch == 0 && app_hold_us && (n++ % 10u) == 0u)
            model_sleep(app_hold_us);    /* a big picture on the wire */
        memset(&st, 0, sizeof(st));
        (void)IMP_Encoder_ReleaseStream(ch, &st);
    }
    return NULL;
}

static int snapshots;

static void *jpeg_thread(void *arg)
{
    IMPEncoderStream st;
    uint64_t next = mono_us() + PERIOD_US * 5u;

    (void)arg;
    uint64_t ready = mono_us();

    while (running) {
        sleep_until(next, ready);
        next += JPEG_EVERY;
        if (IMP_Encoder_PollingStream(2, 1000) != 0)
            continue;
        memset(&st, 0, sizeof(st));
        if (IMP_Encoder_ReleaseStream(2, &st) == 0)
            snapshots++;
        ready = mono_us();
    }
    return NULL;
}

static void make_attr(IMPEncoderCHNAttr *attr, int jpeg, int w, int h)
{
    memset(attr, 0, sizeof(*attr));
    attr->encAttr.enType = jpeg ? PT_JPEG : PT_H264;
    attr->encAttr.profile = 1;
    attr->encAttr.picWidth = w;
    attr->encAttr.picHeight = h;
    /* the output rate is the (stretched) sensor rate: 12.5 fps */
    attr->rcAttr.outFrmRate.frmRateNum = 25;
    attr->rcAttr.outFrmRate.frmRateDen = 2;
    attr->rcAttr.maxGop = 50;
    if (!jpeg) {
        attr->rcAttr.attrRcMode.rcMode = IMP_ENC_RC_MODE_CBR;
        attr->rcAttr.attrRcMode.attrH264Cbr.maxQp = 45;
        attr->rcAttr.attrRcMode.attrH264Cbr.minQp = 20;
        attr->rcAttr.attrRcMode.attrH264Cbr.outBitRate = 1000;
    }
}

int main(void)
{
    IMPEncoderCHNAttr attr;
    IMPCell fs0 = { DEV_ID_FS, 0, 0 }, fs1 = { DEV_ID_FS, 1, 0 };
    IMPCell enc0 = { DEV_ID_ENC, 0, 0 }, enc1 = { DEV_ID_ENC, 1, 0 };
    pthread_t th[3];
    uint64_t t;
    int s, b, i;

    {
        const char *sc = getenv("P2_TIME_SCALE");

        tscale = sc && strtoull(sc, NULL, 10) ? strtoull(sc, NULL, 10) : 1;
    }
    job_us[0] = (int)AVC0_US; job_us[1] = (int)AVC1_US; job_us[2] = (int)JPEG_US; job_us[3] = 0;
    trace = getenv("P2_LOCK_ORDER_TRACE") != NULL;
    if (getenv("P2_TEST_STALL_US"))
        stall_us = strtoull(getenv("P2_TEST_STALL_US"), NULL, 10);
    {
        const char *e = getenv("OPENIMP_T20_PUSH");
        const char *h = getenv("P2_APP_HOLD_US");

        push_mode = !(e && e[0] == '0');
        app_hold_us = (h ? strtoull(h, NULL, 10) : 0u) * tscale;
    }
    t_start = mono_us();
    for (s = 0; s < SRCS; s++) {
        filling[s] = 0;
        for (b = 0; b < BUFS; b++) {
            FakeFrame *f = &frames[s][b];

            f->index = b;
            f->width = 64;
            f->height = 32;
            f->pixel_format = 0x3231564eu;
            f->size = 64 * 32 * 3 / 2;
            f->physical_address = 0x10000000u + (uint32_t)(s * BUFS + b) * 0x1000u;
            f->virtual_address = (uint32_t)(uintptr_t)pixels[s][b];
            in_driver[s][b] = b != 0;
        }
    }
    CHECK(IMP_Encoder_CreateGroup(0) == 0);
    CHECK(IMP_Encoder_CreateGroup(1) == 0);
    make_attr(&attr, 0, 64, 32);
    CHECK(IMP_Encoder_CreateChn(0, &attr) == 0);
    CHECK(IMP_Encoder_CreateChn(1, &attr) == 0);
    make_attr(&attr, 1, 64, 32);
    CHECK(IMP_Encoder_CreateChn(2, &attr) == 0);
    CHECK(IMP_Encoder_RegisterChn(0, 0) == 0);
    CHECK(IMP_Encoder_RegisterChn(1, 1) == 0);
    CHECK(IMP_Encoder_RegisterChn(0, 2) == 0);
    CHECK(IMP_System_Bind(&fs0, &enc0) == 0);
    CHECK(IMP_System_Bind(&fs1, &enc1) == 0);
    for (i = 0; i < 3; i++)
        CHECK(IMP_Encoder_StartRecvPic(i) == 0);
    pthread_create(&th[0], NULL, video_thread, (void *)(intptr_t)0);
    pthread_create(&th[1], NULL, video_thread, (void *)(intptr_t)1);
    pthread_create(&th[2], NULL, jpeg_thread, NULL);

    /* the sensor: both channels' frames end at the same time */
    t = mono_us() + PERIOD_US;
    {
        uint64_t ready = mono_us();

        for (i = 0; i < RUN_FRAMES; i++) {
            sleep_until(t, ready);
            isp_frame(1, (int64_t)t);
            isp_frame(0, (int64_t)t);
            ready = mono_us();
            t += PERIOD_US;
        }
    }
    running = 0;
    for (i = 0; i < 3; i++)
        pthread_join(th[i], NULL);

    fprintf(stderr, "p2_lock_order_t21_test (%s, app hold %llu us): ch0 captured %d lost %d (max run %d), "
            "ch1 captured %d lost %d (max run %d), encoded %d/%d/%d, snapshots %d, "
            "hold max %llu/%llu ms\n",
            push_mode ? "push" : "pull", (unsigned long long)app_hold_us, captured[0], lost[0], lost_run_max[0], captured[1], lost[1],
            lost_run_max[1], encoded[0], encoded[1], encoded[2], snapshots,
            (unsigned long long)hold_max_us[0] / 1000u,
            (unsigned long long)hold_max_us[1] / 1000u);
    fprintf(stderr, "p2_lock_order_t21_test: worst late wake-up of a model sleep %llu us\n", (unsigned long long)jitter_max_us);
    CHECK(snapshots >= RUN_FRAMES / 5 / 2);     /* the JPEG thread ran */
    CHECK(encoded[2] >= RUN_FRAMES / 5 / 2);
    CHECK(lost[1] == 0);                         /* sub stream: no loss */
    CHECK(hold_max_us[1] < PERIOD_US);           /* its buffer came back in time */
    if (app_hold_us && !push_mode)
        CHECK(lost_run_max[0] >= 2);             /* #1147 reproduced on pull */
    else
        CHECK(lost_run_max[0] <= 1);             /* main: one per JPEG */
    /* everything captured was encoded (no post-capture loss) */
    CHECK(encoded[0] >= captured[0] - 2);
    CHECK(encoded[1] >= captured[1] - 2);

    for (i = 0; i < 3; i++) {
        IMP_Encoder_StopRecvPic(i);
        IMP_Encoder_UnRegisterChn(i);
        IMP_Encoder_DestroyChn(i);
    }
    (void)EncoderExit();
    if (failures) {
        fprintf(stderr, "p2_lock_order_t21_test: %d failure(s)\n", failures);
        if (jitter_max_us > JITTER_LIMIT_US) {
            fprintf(stderr, "p2_lock_order_t21_test: noisy host (a model sleep woke %llu us late, limit %llu): "
                    "result not usable, exit 77\n", (unsigned long long)jitter_max_us,
                    (unsigned long long)JITTER_LIMIT_US);
            return 77;
        }
        return 1;
    }
    if (jitter_max_us > JITTER_LIMIT_US) {
        /* #2557: a pass on a noisy host proves nothing either: a starved model cannot overlap its jobs, so a lock-order
         * fault can be hidden in exactly such a run. Only a quiet pass counts. */
        fprintf(stderr, "p2_lock_order_t21_test: passed, but a model sleep woke %llu us late (limit %llu): "
                "not a proof, exit 78\n", (unsigned long long)jitter_max_us, (unsigned long long)JITTER_LIMIT_US);
        return 78;
    }
    fprintf(stderr, "p2_lock_order_t21_test: ok\n");
    return 0;
}
