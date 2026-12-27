/*
 * #1283: T41/T40 push model.  Vendor T41 1.2.5 (imp_encoder.c.o): the
 * encoder group's module_thread runs on_encoder_group_data_update 0x3488
 * for every FrameSource frame and encodes it; IMP_Encoder_PollingStream
 * 0x8710 only waits for a finished stream.  The test drives the real
 * openimp_p2_encoder.c with a stub frame source and codec:
 *  - StartRecvPic's Encoder-N thread encodes the video channel without any
 *    application poll, and only that thread calls the codec for it;
 *  - a single-threaded application that polls the JPEG channel first gets
 *    its picture from the video channel's fan-out: the JPEG poll never
 *    reads the frame source itself (the #1283 lone VPU1 job);
 *  - while the application holds a stream and the ring is full the thread
 *    takes no more frames;
 *  - StopRecvPic-style teardown parks the thread (p2_push_quiesce).
 */
#define _GNU_SOURCE
#include <assert.h>
#include <sys/prctl.h>
#if defined(PLATFORM_T41)
/* #1319: let the test decide whether the source is an IVDC direct one
 * (renames the call and the extern declaration in the encoder only) */
#define OpenIMP_T41_IvdcFsDirect test_ivdc_fsdirect
static int test_ivdc_on;
static int test_ivdc_fsdirect(int channel) { (void)channel; return test_ivdc_on; }
#endif
#include <errno.h>
#include <pthread.h>
static int no_thread;                   /* #2347: pthread_create fails this often */
static int t_create(pthread_t *t, const pthread_attr_t *a, void *(*f)(void *), void *p)
{
    if (no_thread) {
        no_thread--;
        return EAGAIN;
    }
    return pthread_create(t, a, f, p);
}
#define pthread_create t_create
/* #2509: how the wait that ends in an encode ended (0 = woken by a broadcast, ETIMEDOUT = the round ran out).
 * "A release wakes Encoder-0 at once" is checked as an event, not as a latency, which a loaded host stretches:
 * the codec stub reads the result of the last wait of the push condition of the thread that encodes. */
static const pthread_cond_t *tw_watch;
static __thread int tl_push_rc = -1;
static int enc_rc[256];                  /* indexed by the number of the encode */
static unsigned tw_returns;              /* returns of the watched wait, any thread */
static int t_timedwait(pthread_cond_t *c, pthread_mutex_t *m, const struct timespec *until)
{
    int rc = pthread_cond_timedwait(c, m, until);

    if (c == tw_watch) {
        tl_push_rc = rc;
        __atomic_add_fetch(&tw_returns, 1, __ATOMIC_RELAXED);
    }
    return rc;
}
#define pthread_cond_timedwait t_timedwait
#include "../../src/t40/openimp_p2_encoder.c"
#undef pthread_cond_timedwait
#undef pthread_create

#define CHECK(cond, ...) do {                                           \
        if (!(cond)) {                                                  \
            fprintf(stderr, "FAIL %s:%d: ", __FILE__, __LINE__);        \
            fprintf(stderr, __VA_ARGS__);                               \
            fputc('\n', stderr);                                        \
            exit(1);                                                    \
        }                                                               \
    } while (0)

static pthread_mutex_t fx = PTHREAD_MUTEX_INITIALIZER;
static unsigned char pixels[384];
static P2SyntheticFrame frames[4];
static unsigned int frame_seq;
static uint64_t next_frame_us;
static int fs_reads_app, fs_reads_enc, fs_reads_enc1;     /* frame source reads per thread kind */
static int avc_process_enc, avc_process_other, jpeg_process;
static P2HWStream streams[4];

static int in_encoder_thread(void)
{
    char name[16] = "";

    prctl(PR_GET_NAME, name, 0, 0, 0);
    return !strncmp(name, "Encoder-", 8);
}

/* one frame every 10 ms */
static int stub_get_frame(int channel, void **frame)
{
    uint64_t now = p2_monotonic_us();
    int ret = -1;

    assert(channel == 0);
    pthread_mutex_lock(&fx);
    if (now >= next_frame_us) {
        P2SyntheticFrame *f = &frames[frame_seq++ % 4u];

        next_frame_us = now + 10000u;
        f->width = 16;
        f->height = 16;
        f->size = sizeof(pixels);
        f->physical_address = 0x6000000;
        f->virtual_address = (uintptr_t)pixels;
        f->timestamp = (int64_t)now;
        *frame = f;
        if (in_encoder_thread()) {
            char nm[16] = "";

            fs_reads_enc++;
            prctl(PR_GET_NAME, nm, 0, 0, 0);
            if (!strcmp(nm, "Encoder-1"))
                fs_reads_enc1++;
        } else
            fs_reads_app++;
        ret = 0;
    }
    pthread_mutex_unlock(&fx);
    return ret;
}

int IMP_FrameSource_GetFrame(int channel, void **frame)
{
    return stub_get_frame(channel, frame);
}
#if defined(PLATFORM_T40)
int OpenIMP_T40_FrameSource_WaitFrame(int channel, void **frame, uint32_t wait_ms)
{
    uint64_t end = p2_monotonic_us() + (uint64_t)wait_ms * 1000u;

    for (;;) {
        if (!stub_get_frame(channel, frame))
            return 0;
        if (p2_monotonic_us() >= end)
            return -1;
        usleep(1000);
    }
}
int OpenIMP_T40_FrameSource_TryGetFrame(int channel, void **frame)
{
    return stub_get_frame(channel, frame);
}
#endif
int IMP_FrameSource_ReleaseFrame(int channel, void *frame)
{
    (void)channel;
    (void)frame;
    return 0;
}
/* the YUV/unbound paths link these; this test never allocates rmem */
int DMA_AllocDescriptor(IMPDMABufferInfo *info, int size, const char *tag)
{ (void)info; (void)size; (void)tag; return -1; }
int DMA_FreePhys(uint32_t phys) { (void)phys; return 0; }
uint32_t DMA_VirtToPhys(const void *v) { (void)v; return 0; }
void *DMA_PhysToVirt(uint32_t p) { (void)p; return NULL; }
int DMA_RmemFlushCache(void *address, uint32_t length, int direction)
{
    (void)address; (void)length; (void)direction;
    return 0;
}

int AL_Codec_Encode_Process(void *codec, void *frame, void *user)
{
    P2EncoderChannel *ch = codec;

    (void)frame; (void)user;
    pthread_mutex_lock(&fx);
    if (ch->codec_type == IMP_ENC_TYPE_JPEG)
        jpeg_process++;
    else if (in_encoder_thread()) {
        enc_rc[avc_process_enc % 256] = tl_push_rc;
        tl_push_rc = -1;
        avc_process_enc++;
    }
    else
        avc_process_other++;
    pthread_mutex_unlock(&fx);
    return 0;
}
int AL_Codec_Encode_GetStream(void *codec, void **stream, void **user)
{
    *stream = &streams[(P2EncoderChannel *)codec - p2_channels];
    *user = NULL;
    return 0;
}
static int idr_wanted;              /* #2499: the codec's RequestIDR latch (T40) */
static int release_eats_idr;        /* #2499: Encoder-0 took the request before the drop */
int AL_Codec_Encode_ReleaseStream(void *codec, void *stream, void *user)
{
    (void)stream; (void)user;
    if (release_eats_idr) {
        ((P2EncoderChannel *)codec)->gop_restart = 0;
        __sync_lock_test_and_set(&idr_wanted, 0);
    }
    return 0;
}
int AL_Codec_Encode_Create(void **codec, void *params)
{ (void)params; *codec = NULL; return -1; }
int AL_Codec_Encode_Destroy(void *codec) { (void)codec; return 0; }
int AL_Codec_Encode_SetJpegSrcPitch(void *codec, uint32_t pitch)
{ (void)codec; (void)pitch; return 0; }
int OpenIMP_HelixJpeg_Available(void) { return 0; }
int OpenIMP_HelixJpeg_AvailableNoWait(void) { return 0; }
int AL_Codec_Encode_SetJpegSkip(void *codec, int allow) { (void)codec; (void)allow; return 0; }
int AL_Codec_Encode_JpegSkipped(void *codec) { (void)codec; return 0; }

#define STUB0(name) int name(void *codec) { (void)codec; return 0; }
#define STUB1(name, t) int name(void *codec, t a) { (void)codec; (void)a; return 0; }
int AL_Codec_Encode_RequestIDR(void *codec) { (void)codec; idr_wanted = 1; return 0; }
int AL_Codec_Encode_RestartGop(void *codec) { (void)codec; idr_wanted = 1; return 0; }   /* T41: Encoder-0 took the latch */
int AL_Codec_Encode_SetBitRate(void *c, int a, int b) { (void)c; (void)a; (void)b; return 0; }
int AL_Codec_Encode_SetFisheye(void *c, int e) { (void)c; (void)e; return 0; }
int openimp_t31_enc_fisheye(int c) { (void)c; return 0; }
STUB1(AL_Codec_Encode_SetEntropyMode, int)
STUB1(AL_Codec_Encode_SetGopLength, int)
int AL_Codec_Encode_SetJpegQuality(void *c, int q) { (void)c; (void)q; return 0; }
int AL_Codec_Encode_SetQp(void *c, void *a) { (void)c; (void)a; return 0; }
#if defined(PLATFORM_T40) || defined(PLATFORM_T41)
/* #2454: no channel has a pool here (enc_pool_test.c covers it) */
void *IMP_MemPool_GetById(int id) { (void)id; return NULL; }
int AL_Codec_Encode_SetPool(void *codec, int id) { (void)codec; (void)id; return -1; }
#endif
STUB1(AL_Codec_Encode_SetStreamBufferCount, int)
#if defined(PLATFORM_T41)
int AL_Codec_Encode_SetAvpuBsShare(int enable, uint32_t size) { (void)enable; (void)size; return 0; }
uint32_t AL_Codec_Encode_BsShareSize(void) { return 0; }
int AL_Codec_Encode_CheckBsShare(void *codec) { (void)codec; return 0; }
#endif
STUB1(AL_Codec_Encode_SetStreamBufferSize, int)
int AL_Codec_Encode_GetSrcStreamCntAndSize(void *codec, int *cnt, int *size)
{ (void)codec; (void)cnt; (void)size; return -1; }
int AL_Codec_Encode_SetDefaultParam(void *params) { (void)params; return 0; }
int AL_Codec_Encode_SetFrameRate(void *c, void *a) { (void)c; (void)a; return 0; }
int AL_Codec_Encode_SetGopParam(void *c, void *p) { (void)c; (void)p; return 0; }
int AL_Codec_Encode_SetQpBounds(void *c, int a, int b) { (void)c; (void)a; (void)b; return 0; }
int AL_Codec_Encode_SetQpIPDelta(void *c, int a) { (void)c; (void)a; return 0; }
#if defined(PLATFORM_T41)
int AL_Codec_Encode_SetQpBoundsPerFrame(void *c, int a, int b, int d, int e) { (void)c; (void)a; (void)b; (void)d; (void)e; return 0; }
int AL_Codec_Encode_SetMaxPictureSizeT41(void *c, uint32_t a, uint32_t b, int d) { (void)c; (void)a; (void)b; (void)d; return 0; }
int AL_Codec_Encode_SetRcOptionsT41(void *c, uint32_t a) { (void)c; (void)a; return 0; }
#endif
#if defined(PLATFORM_T40) && !defined(PLATFORM_T41)
int AL_Codec_Encode_SetMaxPictureSizeT40(void *c, uint32_t b) { (void)c; (void)b; return 0; }
int AL_Codec_Encode_SetRcOptionsT40(void *c, uint32_t o) { (void)c; (void)o; return 0; }
#endif
int AL_Codec_Encode_SetRcParam(void *c, void *p) { (void)c; (void)p; return 0; }
int AL_Codec_Encode_SetRcQualityCap(void *c, int m, unsigned int p) { (void)c; (void)m; (void)p; return 0; }
int AL_Codec_Encode_SetRoiAttr(void *c, const void *a) { (void)c; (void)a; return 0; }
#if defined(PLATFORM_T40)
int AL_Codec_Encode_SetSei(void *c, int m, const uint8_t *u, const uint8_t *d, uint32_t n);
int AL_Codec_Encode_SetSei(void *c, int m, const uint8_t *u, const uint8_t *d, uint32_t n) { (void)c; (void)m; (void)u; (void)d; (void)n; return 0; }
#endif
int AL_Codec_Encode_SetMapRoi(void *c, const void *a) { (void)c; (void)a; return 0; }
int AL_Codec_Encode_SetJpegQl(void *c, int e, const uint8_t t[128])
{ (void)c; (void)e; (void)t; return 0; }
void openimp_t23_osd_apply(int group, void *frame) { (void)group; (void)frame; }

static void idr_clear(P2EncoderChannel *ch) { ch->gop_restart = 0; idr_wanted = 0; }
static int idr_latched(P2EncoderChannel *ch) { return ch->gop_restart || idr_wanted; }

static int counter(const int *v)
{
    int n;

    pthread_mutex_lock(&fx);
    n = *v;
    pthread_mutex_unlock(&fx);
    return n;
}

/* the application's GetStream/ReleaseStream, without the public packs */
static void app_take_and_release(P2EncoderChannel *ch)
{
    pthread_mutex_lock(&ch->lock);
    ch->raw_stream = NULL;
    ch->source_frame = NULL;
    pthread_mutex_unlock(&ch->lock);
}

/* the application's ReleaseStream through the public call (push_returning,
 * broadcast) after a successful PollingStream */
static void app_release(int channel)
{
    P2EncoderChannel *ch = &p2_channels[channel];
    IMPEncoderStream st;

    memset(&st, 0, sizeof(st));
    pthread_mutex_lock(&ch->lock);
    ch->raw_stream_out = 1;
    pthread_mutex_unlock(&ch->lock);
    CHECK(!IMP_Encoder_ReleaseStream(channel, &st), "ReleaseStream ch%d", channel);
}

/* return everything the ring still holds */
static void drain_ring(P2EncoderChannel *ch)
{
    int channel = (int)(ch - p2_channels);

    for (;;) {
        /* non-blocking drain: IMP_Encoder_PollingStream(chn, 0) waits (#2356) */
        if (p2_polling_entry(channel, 0))
            break;
        app_release(channel);
    }
    pthread_mutex_lock(&ch->lock);
    ch->push_count = 0;
    ch->push_head = 0;
    pthread_mutex_unlock(&ch->lock);
}

/* what IMP_Encoder_StopRecvPic does, without the sleeps */
static void app_stop(int channel)
{
    P2EncoderChannel *ch = &p2_channels[channel];

    pthread_mutex_lock(&ch->lock);
    ch->receiving = 0;
    pthread_cond_broadcast(&ch->push_cond);
    p2_wait_poll_idle(ch);
    __atomic_store_n(&ch->push_on, 0, __ATOMIC_RELEASE);
    pthread_mutex_unlock(&ch->lock);
}

static void app_start(int channel)
{
    P2EncoderChannel *ch = &p2_channels[channel];

    pthread_mutex_lock(&ch->lock);
    ch->receiving = 1;
    __atomic_store_n(&ch->push_on, 1, __ATOMIC_RELEASE);
    pthread_mutex_unlock(&ch->lock);
    p2_push_self_start(channel);
}

int main(void)
{
    P2EncoderChannel *video = &p2_channels[0], *jpeg = &p2_channels[1];
    uint64_t t0;
    int i, n, held;

    CHECK(!EncoderInit(), "EncoderInit");
    for (i = 0; i < 2; ++i) {
        P2EncoderChannel *ch = &p2_channels[i];

        ch->created = ch->registered = ch->receiving = 1;
        ch->codec_type = i ? IMP_ENC_TYPE_JPEG : IMP_ENC_TYPE_AVC;
        ch->codec = ch;
        ch->source_channel = 0;
        ch->group = 0;
        ch->osd_group = -1;
        ch->max_stream_count = 2;
        ch->attr.rcAttr.outFrmRate.frmRateNum = 25;
        ch->attr.rcAttr.outFrmRate.frmRateDen = 1;
    }
    CHECK(p2_push_env_on() == 1, "push model is the default on T4x");
    /* a JPEG channel off an IVDC source stays on demand (fresh picture) */
    CHECK(!p2_push_codec_ok(jpeg) && p2_push_codec_ok(video), "push channel choice");
    /* what StartRecvPic does for a video channel */
    pthread_mutex_lock(&video->lock);
    video->push_on = 1;
    pthread_mutex_unlock(&video->lock);
    /* #2347: a thread that could not start is tried again at the next StartRecvPic */
    no_thread = 1;
    p2_push_self_start(0);
    CHECK(no_thread == 0 && !counter(&avc_process_enc), "first create fails");
    p2_push_self_start(0);

    /* 1. encoded without any application poll, in Encoder-0 */
    for (n = 0; n < 200 && !counter(&avc_process_enc); n++)
        usleep(5000);
    CHECK(counter(&avc_process_enc) >= 1, "no encode without a poll (got %d)",
          counter(&avc_process_enc));

    /* 2. single thread as the #1276 lab app: video drained, then the JPEG
     * is polled before the next video poll; the picture comes from the
     * video channel's fan-out, not from a frame source read of its own
     * (the vendor group thread feeds it whatever the poll order is) */
    while (!p2_polling_entry(0, 0))
        app_take_and_release(video);
    /* the poll waits for the next stream (monotonic deadline on a
     * monotonic push_cond: with a CLOCK_REALTIME cond it returned -1 at
     * once, device run s2-082134) */
    t0 = p2_monotonic_us();
    CHECK(!IMP_Encoder_PollingStream(0, 1000), "video poll did not wait for a stream "
          "(returned after %llu us)", (unsigned long long)(p2_monotonic_us() - t0));
    app_take_and_release(video);
    t0 = p2_monotonic_us();
    { int r_ = IMP_Encoder_PollingStream(1, 1000); CHECK(!r_, "JPEG poll before the video poll: r=%d gen=%llu jp=%d fanout=%d app=%d enc=%d", r_, (unsigned long long)jpeg->jpeg_frame_generation, counter(&jpeg_process), jpeg->jpeg_fanout, counter(&fs_reads_app), counter(&fs_reads_enc)); }
    CHECK(p2_monotonic_us() - t0 < 250000u,
          "JPEG poll waited %llu us (fan-out from the push thread expected)",
          (unsigned long long)(p2_monotonic_us() - t0));
    CHECK(jpeg->jpeg_fanout == 1, "JPEG took the framesource path");
    CHECK(counter(&fs_reads_app) == 0, "application thread read the frame source %d times",
          counter(&fs_reads_app));
    CHECK(counter(&jpeg_process) == 1, "JPEG encodes %d", counter(&jpeg_process));
    app_take_and_release(jpeg);

    /* 3. the video poll only waits: the stream is there already */
    CHECK(!IMP_Encoder_PollingStream(0, 1000), "video poll");
    CHECK(video->raw_stream == &streams[0], "video stream");
    CHECK(counter(&avc_process_other) == 0,
          "the application thread encoded video %d times", counter(&avc_process_other));

    /* 4. the application holds its stream: the thread fills the free
     * stream buffer (max_stream_count 2 less the held one) and then takes
     * no frames */
    usleep(150000);
    held = counter(&avc_process_enc);
    usleep(300000);
    CHECK(counter(&avc_process_enc) == held,
          "ring full but the thread kept encoding (%d -> %d)", held,
          counter(&avc_process_enc));
    pthread_mutex_lock(&video->lock);
    CHECK(video->push_count == 1, "ring count %u", video->push_count);
    CHECK(video->push_full > 0, "ring-full wait not taken");
    pthread_mutex_unlock(&video->lock);
    /* #1319 R1: a full ring that nobody polls is no fan-out source: the
     * on-demand JPEG goes back to the frame source */
    CHECK(!p2_jpeg_frames_from_fanout(jpeg), "full unread ring counted as fan-out");
    {
        /* A release wakes Encoder-0 at once, not after its 20 ms round: the wait that ends in the encode must be a
         * broadcast wake-up. No wall-clock limit (#2509): 9 releases are counted, and a round running out in the
         * instant of a release (a loaded host) may hit a minority of them; with the broadcast gone every one
         * of them waits for its round. */
        enum { RELEASES = 9 };
        int late = 0, i, enc;

        tw_watch = &video->push_cond;
        for (i = 0; i < RELEASES; i++) {
            unsigned r0;

            if (i) {
                CHECK(!p2_polling_entry(0, 0), "take the next stream (cycle %d)", i);
                /* the thread is in its ring-full wait again: two rounds of it have run out */
                r0 = __atomic_load_n(&tw_returns, __ATOMIC_RELAXED);
                for (n = 0; n < 50000 && __atomic_load_n(&tw_returns, __ATOMIC_RELAXED) < r0 + 2u; n++)
                    usleep(1000);
                CHECK(__atomic_load_n(&tw_returns, __ATOMIC_RELAXED) >= r0 + 2u, "no ring-full wait (cycle %d)", i);
            }
            enc = counter(&avc_process_enc);
            app_release(0);
            for (n = 0; n < 50000 && counter(&avc_process_enc) == enc; n++)
                usleep(1000);
            CHECK(counter(&avc_process_enc) > enc, "no encode after the release (cycle %d)", i);
            if (enc_rc[enc % 256] == ETIMEDOUT)
                late++;
        }
        CHECK(late * 2 < RELEASES, "%d of %d encodes after a release came from the round running out, not from "
              "the release", late, RELEASES);
    }
    CHECK(!IMP_Encoder_PollingStream(0, 0), "queued stream after the release");
    app_take_and_release(video);

    /* 5. StopRecvPic: the encode in flight ends, the thread parks */
    app_stop(0);
    CHECK(!p2_push_quiesce(), "quiesce with all parked");
    pthread_mutex_lock(&p2_push_thr[0].mx);
    CHECK(p2_push_thr[0].busy == 0, "Encoder-0 not parked");
    pthread_mutex_unlock(&p2_push_thr[0].mx);
    n = counter(&avc_process_enc);
    usleep(100000);
    CHECK(counter(&avc_process_enc) == n, "encoded after StopRecvPic");
    CHECK(counter(&avc_process_other) == 0, "video encoded outside Encoder-0");
    /* the quiesce joined the threads: a start brings Encoder-0 back */
    CHECK(p2_push_thr[0].started == 0, "thread not joined");
    drain_ring(video);

#if defined(PLATFORM_T41)
    /* 6. #1319 B1: the pushed IVDC JPEG channel (VPU1) never reads the
     * frame source.  a) JPEG started before the video channel: Encoder-1
     * waits for the fan-out only */
    test_ivdc_on = 1;
    CHECK(p2_push_codec_ok(jpeg), "IVDC JPEG is a push channel");
    pthread_mutex_lock(&jpeg->lock);
    jpeg->push_count = jpeg->push_head = 0;
    jpeg->raw_stream = NULL;
    pthread_mutex_unlock(&jpeg->lock);
    n = counter(&jpeg_process);
    app_start(1);
    usleep(900000);
    CHECK(counter(&fs_reads_enc1) == 0,
          "JPEG before video: Encoder-1 read the frame source %d times",
          counter(&fs_reads_enc1));
    CHECK(counter(&jpeg_process) == n, "JPEG encoded without a video picture");
    /*    the video starts: the JPEG gets its pictures from the fan-out */
    app_start(0);
    for (i = 0; i < 400 && counter(&jpeg_process) == n; i++)
        usleep(5000);
    CHECK(counter(&jpeg_process) > n, "no JPEG from the fan-out");
    CHECK(counter(&fs_reads_enc1) == 0, "Encoder-1 read the frame source %d times",
          counter(&fs_reads_enc1));
    drain_ring(jpeg);
    drain_ring(video);
    /*    b) the video channel stops while the JPEG runs on */
    app_stop(0);
    drain_ring(jpeg);
    n = counter(&jpeg_process);
    usleep(900000);
    CHECK(counter(&fs_reads_enc1) == 0,
          "video stopped: Encoder-1 read the frame source %d times",
          counter(&fs_reads_enc1));
    CHECK(counter(&jpeg_process) == n, "JPEG encoded without video");
    /* 7. stop, quiesce, exit: threads are joined, locks may go */
    app_stop(1);
    drain_ring(jpeg);
    drain_ring(video);
    test_ivdc_on = 0;
#endif
    /* 8. #2499: a start asks for an IDR (vendor T40 1.3.1 0x6a2a8, T41 1.2.5
     * 0x37ef8), and FlushStream asks again when it dropped an IDR */
    drain_ring(video);
    video->codec_type = IMP_ENC_TYPE_HEVC;      /* IDR = frame_type 0 */
    streams[0].frame_type = 0;
    idr_clear(video);
    CHECK(!IMP_Encoder_StopRecvPic(0) && !IMP_Encoder_StartRecvPic(0), "stop / start");
    /* Encoder-0 runs: it may be between taking the latch and RestartGop */
    for (i = 0; i < 400 && !idr_latched(video); i++)
        usleep(5000);
    CHECK(idr_latched(video), "StartRecvPic asks for no IDR (#2499)");
    CHECK(!IMP_Encoder_StopRecvPic(0), "stop");
    for (i = 1; i >= 0; i--) {
        pthread_mutex_lock(&video->lock);
        video->push_head = 0;
        video->push_count = 1;
        video->push_ring[0].stream = &streams[0];
        video->push_ring[0].user = NULL;
        video->push_ring[0].frame = &frames[0];
        streams[0].frame_type = i ? 0 : 1;
        pthread_mutex_unlock(&video->lock);
        release_eats_idr = 1;
        CHECK(!IMP_Encoder_FlushStream(0), "FlushStream");
        release_eats_idr = 0;
        CHECK(idr_latched(video) == i, "FlushStream after dropping %s: IDR request %d (#2499)",
              i ? "an IDR" : "a P picture", idr_latched(video));
    }
    video->codec_type = IMP_ENC_TYPE_AVC;
    for (i = 0; i < 2; ++i)
        p2_channels[i].created = 0;
    CHECK(!EncoderExit(), "EncoderExit with joined threads");
    printf("%s push model (#1283): encode in Encoder-0 (%d pictures), JPEG-first "
           "single-thread poll served by fan-out, ring-full hold, park, pushed IVDC "
           "JPEG (B1), join/exit: passed\n",
#if defined(PLATFORM_T41)
           "T41",
#else
           "T40",
#endif
           counter(&avc_process_enc));
    return 0;
}
