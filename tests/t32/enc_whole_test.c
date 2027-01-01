/* #2409 (review E3-39): section mode off (SetMultiSectionMode(0) / SetJpegMultiSectionMode(0)): the T33 encoder codes
 * the picture with one CHANNEL_RUN, as vendor 2.0.2.1 (JPEG 0x47598, H.264 0x4682c, H.265 0x637f8), so the driver
 * releases the engine on every result; START / WAIT_BSFULL_COMPLETE / SET_BSFULL_REG only with the mode on.
 * #2486: no rmem for the whole-picture buffer: sections instead of a failed CreateChn.
 * #2487: a small SetJpegBsSize: the next picture starts at the quality that fitted, one engine run a picture.
 * The real encoder core over the stub layer of enc_lock_layer.c / enc_lock_stubs.c, the engine scripted here. */
#define _GNU_SOURCE
#include <malloc.h>
#include <pthread.h>
#include <sched.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <time.h>

#include "imp/imp_encoder.h"
#include "t32/openimp_t32_fs.h"
#include "t32/openimp_t32_hera.h"
#include "t32/openimp_t32_ioctl.h"
#include "t32/openimp_t32_ivdc.h"
#include "t32/openimp_t32_vpu.h"

extern OpenIMP_T32_FrameSink enc_layer_sink;
extern void *enc_layer_ctx;
extern size_t enc_layer_rmem;
extern uint32_t enc_layer_src_fps;

/* ---- the scripted engine: as the kernel, a job that is not released blocks the next START / RUN ------------ */
static struct { long rc; uint32_t status, len; } step[8];
static volatile unsigned nstep, at, n_run, n_start, n_wait, n_set;
static uint32_t sec_kb, whole_bytes = 512000;
static volatile unsigned engine_ms;            /* the engine needs that long for a picture */
static uint32_t job_limit[8];                   /* its limit_bs_len */
static uint32_t job_index[8];                   /* the quality index of each JPEG job */

static void sleep_ms(unsigned ms)
{
    struct timespec ts = { ms / 1000, (long)(ms % 1000) * 1000000 };

    nanosleep(&ts, NULL);
}

/* #1823: the engine's two section halves (T32).  A stop fills the half with the picture's next bytes; the release hands
 * the half back and the engine writes over it at once. */
static uint8_t *half_va[2];
static const uint8_t *pic_raw;                  /* the picture as the engine writes it, NULL: no data */
static unsigned escaped, escaped_at_set;        /* bytes through the escape copy: all / before the last release */

static void half_data(uint32_t len)
{
    uint32_t sec = sec_kb * 1024u, k = at, n;

    if (!pic_raw || !sec || k * sec >= len)
        return;
    n = len - k * sec < sec ? len - k * sec : sec;
    memcpy(half_va[k & 1u], pic_raw + k * sec, n);
}

static void result(T32VpuResult *r)
{
    if (engine_ms)
        sleep_ms(engine_ms);
    memset(r, 0, sizeof(*r));
    if (at < nstep) {
        r->rc = step[at].rc;
        r->status = step[at].status;
        r->output_len = step[at].len;
        half_data(r->output_len);
    } else {
        r->rc = 0x10000001;
    }
    at++;
}
int OpenIMP_T32_VpuRun(T32VpuChannel *c, uint32_t id, uint32_t pa, T32VpuResult *r)
{
    if (id == (OI_T32_VPU_HELIX_ID | 1u) && n_run < 8)
        job_limit[n_run] = ((const T32IocJpegRegInfo *)(uintptr_t)pa)->limit_bs_len;
    if (id == (OI_T32_VPU_HELIX_ID | 1u) && n_run < 8)
        job_index[n_run] = ((const T32IocJpegRegInfo *)(uintptr_t)pa)->jpeg_ctrl >> 18 & 0x7fu;
    n_run++;
    if (c->started)
        return -1;
    result(r);
    return 0;
}
int OpenIMP_T32_VpuStart(T32VpuChannel *c, uint32_t id, uint32_t pa)
{
    (void)id; (void)pa;
    n_start++;
    if (c->started)
        return -1;
    c->started = 1;
    return 0;
}
int OpenIMP_T32_VpuWaitBsFull(T32VpuChannel *c, T32VpuResult *r)
{
    n_wait++;
    if (!c->started)
        return -1;
    result(r);
    if (r->rc == 0 && (r->status & 0x12u) && !(r->status & 1u))
        r->rc = OI_T32_VPU_RET_HERA_BSFULL;     /* as the kernel's wait_bs_complete; RUN returns 0 there */
    if (r->rc != OI_T32_VPU_RET_HERA_BSFULL)
        c->started = 0;
    return 0;
}
int OpenIMP_T32_VpuSetBsFull(T32VpuChannel *c)
{
    n_set++;
    escaped_at_set = escaped;
    if (pic_raw)
        memset(half_va[(at - 1u) & 1u], 0xa5, sec_kb * 1024u);
    return c->started ? 0 : -1;
}
static uint32_t kb_bytes(void) { return sec_kb ? 2u * sec_kb * 1024u : whole_bytes; }
void OpenIMP_T32_EncSections(int jpeg, uint32_t jpeg_bs, uint32_t *section_kb, uint32_t *bytes)
{
    (void)jpeg; (void)jpeg_bs;
    *section_kb = sec_kb;
    *bytes = kb_bytes();
}
size_t t33_hera_h264_list(const void *t, uint32_t *list) { (void)t; list[0] = list[1] = 0; return 1; }

#ifndef PLATFORM_T33
size_t t32_hera_h264_list(const T32HeraH264Pic *p, uint32_t *list)
{
    half_va[0] = (uint8_t *)(uintptr_t)p->bs0;
    half_va[1] = (uint8_t *)(uintptr_t)p->bs1;
    list[0] = list[1] = 0;
    return 1;
}
size_t t32_h264_escape(uint8_t *dst, const uint8_t *src, size_t len, int *esc)
{
    size_t i, n = 0;

    for (i = 0; i < len; i++) {
        uint8_t b = src[i];

        if (*esc >= 2 && b <= 3) {
            dst[n++] = 3;
            *esc = 0;
        }
        dst[n++] = b;
        *esc = b ? 0 : *esc + 1;
    }
    escaped += (unsigned)len;
    return n;
}
#endif

int t32_rc_init(void);
int t32_rc_init(void) { return 0; }
int t32_rc_reconfig(void);
int t32_rc_reconfig(void) { return 0; }
void t32_rc_free(void);
void t32_rc_free(void) { }
int t32_rc_readback(void);
int t32_rc_readback(void) { return 0; }

/* #1823: the encoder threads ask for SCHED_RR at the highest priority, as vendor 2.2.0 (0x26b08) and 2.0.2.1 (0x2ace8);
 * here they only say so */
static volatile unsigned n_rt, n_other;
int pthread_setschedparam(pthread_t t, int policy, const struct sched_param *p)
{
    if (pthread_equal(t, pthread_self()) && policy == SCHED_RR && p->sched_priority == sched_get_priority_max(SCHED_RR))
        n_rt++;
    else
        n_other++;
    return 0;
}

static int fails;
static int last_nal;                    /* type of the last pack of picture(): 5 IDR, 1 P */
static IMPFrameInfo frame;

/* one picture through the frame sink; the stream length, 0 = none */
static uint32_t picture(int chn)
{
    IMPEncoderStream st;
    uint32_t len = 0;

    at = n_run = n_start = n_wait = n_set = 0;
    /* the encoder thread may still finish the last picture: feed until the engine is asked */
    for (int i = 0; i < 400 && !n_run && !n_start; i++) {
        struct timespec ts = { 0, 5000000 };

        if (i % 10 == 0)
            enc_layer_sink(enc_layer_ctx, 0, &frame);
        nanosleep(&ts, NULL);
    }
    if (IMP_Encoder_PollingStream(chn, 300) != 0)
        return 0;
    memset(&st, 0, sizeof(st));
    if (IMP_Encoder_GetStream(chn, &st, 0) != 0)
        return 0;
    for (uint32_t i = 0; i < st.packCount; i++)
        len += st.pack[i].length;
    last_nal = st.packCount ? (int)st.pack[st.packCount - 1].dataType.h264Type : -1;
    (void)IMP_Encoder_ReleaseStream(chn, &st);
    return len;
}

static void expect(const char *what, uint32_t len, int data, unsigned run, unsigned start, unsigned wait, unsigned set)
{
    if ((len != 0) == data && n_run == run && n_start == start && n_wait == wait && n_set == set) {
        printf("ok   %s\n", what);
        return;
    }
    fails++;
    printf("FAIL %s: %u bytes, RUN %u START %u WAIT_BSFULL %u SET_BSFULL %u; want %s %u %u %u %u\n", what, len, n_run,
           n_start, n_wait, n_set, data ? "data" : "nothing", run, start, wait, set);
}

static void index_is(const char *what, unsigned run, uint32_t want)
{
    if (job_index[run] == want) {
        printf("ok   %s\n", what);
        return;
    }
    fails++;
    printf("FAIL %s: run %u index %u, want %u\n", what, run, job_index[run], want);
}

static void nal_is(const char *what, int nal)
{
    uint32_t len = picture(0);

    if (len && last_nal == nal) {
        printf("ok   H.264 %s: NAL %d\n", what, nal);
        return;
    }
    fails++;
    printf("FAIL H.264 %s: %u bytes, NAL %d, want %d (#2499)\n", what, len, last_nal, nal);
}

#ifndef PLATFORM_T33
/*
 * #1823: an H.264 picture in sections.  The engine stands still from a full half until SET_BSFULL_REG, so nothing but
 * the plain copy runs before it (vendor 2.2.0: 0x6e1f8 memcpy, 0x6eac4 SET_BSFULL_REG, i264e_nal_encode 0x6a140 after
 * the picture); the stream is the engine's bytes with the emulation prevention, although every released half is
 * written over.  @dense: three zero words of four, the longest stream; @early: bytes that may be escaped before
 */
static void sections(const char *what, uint32_t len, int dense, unsigned early)
{
    uint8_t *raw = malloc(len), *want = malloc(len + len / 2u + 1u);
    uint32_t i, x = 1, nw, at_sl = 0, got = 0;
    IMPEncoderStream st;
    int zeros = 0, same = 0;

    if (!raw || !want)
        exit(2);
    for (i = 0; i < len; i++) {
        x = x * 1103515245u + 12345u;
        raw[i] = dense ? 0u : (x >> 16 & 7u) ? (uint8_t)(x >> 20) : 0u;
    }
    raw[0] = 0x9b;
    raw[len - 1] = 0x80;
    at = n_run = n_start = n_wait = n_set = 0;
    nstep = 0;
    for (i = sec_kb * 1024u; i < len; i += sec_kb * 1024u) {
        step[nstep].rc = OI_T32_VPU_RET_HERA_BSFULL;
        step[nstep].status = 0x2;
        step[nstep++].len = i + 33u < len ? i + 33u : len;
    }
    step[nstep].rc = 0;
    step[nstep].status = 1;
    step[nstep++].len = len;
    pic_raw = raw;
    escaped = escaped_at_set = 0;
    for (i = 0; i < 400 && !n_start; i++) {
        if (i % 10 == 0)
            enc_layer_sink(enc_layer_ctx, 0, &frame);
        sleep_ms(5);
    }
    memset(&st, 0, sizeof(st));
    if (IMP_Encoder_PollingStream(0, 2000) == 0 && IMP_Encoder_GetStream(0, &st, 0) == 0) {
        const IMPEncoderPack *k = &st.pack[st.packCount - 1];
        const uint8_t *out = (const uint8_t *)(uintptr_t)k->virAddr;

        escaped -= len;                         /* counts the encoder's calls only */
        nw = (uint32_t)t32_h264_escape(want, raw, len, &zeros);
        got = k->length;
        at_sl = got > nw ? got - nw : 0u;       /* a slice header in front */
        same = got >= nw && at_sl < 64 && memcmp(out + at_sl, want, nw) == 0;
        (void)IMP_Encoder_ReleaseStream(0, &st);
    }
    pic_raw = NULL;
    if (!same)
        fails++;
    printf("%s %s: the stream is the picture (%u bytes of %u, %u releases)\n", same ? "ok  " : "FAIL", what, got, len, n_set);
    if (!n_set || escaped_at_set > early)
        fails++;
    printf("%s ... %u bytes escaped while the engine waits, at most %u\n", n_set && escaped_at_set <= early ? "ok  " : "FAIL",
           escaped_at_set, early);
    free(raw);
    free(want);
}
#endif

#define SCRIPT(...) do { static const struct { long rc; uint32_t status, len; } s_[] = { __VA_ARGS__ }; \
                         memcpy(step, s_, sizeof(s_)); nstep = sizeof(s_) / sizeof(s_[0]); } while (0)

static uint32_t buf_size = 400000;

/* #1823: a picture over the limit is one engine run at @index and no data: the group gets its frame back, the next
 * source frame is coded at a coarser quality (two runs on one frame cost the H.264 channel of the group a picture) */
static void over_limit(const char *what, uint32_t index)
{
    SCRIPT({ OI_T32_VPU_RET_JPEG_BSLESS, 0x3, 0 });
    expect(what, picture(0), 0, 1, 0, 0, 0);
    index_is("... at the expected index", 0, index);
}

static int channel(int chn, int prof, uint32_t kb)
{
    IMPEncoderChnAttr a;

    sec_kb = kb;
    memset(&a, 0, sizeof(a));
    if (IMP_Encoder_SetDefaultParam(&a, prof, IMP_ENC_RC_MODE_FIXQP, frame.width, frame.height, 25, 1, 50, 2, 30, 1000) != 0) {
        printf("enc_whole: SetDefaultParam failed (profile %d)\n", prof);
        return -1;
    }
    a.encAttr.bufSize = buf_size;
    if (IMP_Encoder_CreateChn(chn, &a) != 0 || (prof == IMP_ENC_PROFILE_JPEG && IMP_Encoder_SetJpegQp(chn, 40) != 0) ||
        IMP_Encoder_RegisterChn(0, chn) != 0 || IMP_Encoder_StartRecvPic(chn) != 0 || !enc_layer_sink) {
        printf("enc_whole: channel setup failed (chn %d profile %d)\n", chn, prof);
        return -1;
    }
    return 0;
}

static void rt_is(const char *what, unsigned want)
{
    int ok = n_rt == want && !n_other;

    fails += !ok;
    printf("%s %s: %u encoder threads at SCHED_RR, want %u (#1823)\n", ok ? "ok  " : "FAIL", what, n_rt, want);
}

static void drop(int chn)
{
    (void)IMP_Encoder_StopRecvPic(chn);
    (void)IMP_Encoder_UnRegisterChn(chn);
    (void)IMP_Encoder_DestroyChn(chn);
}

/* #1823: a frame that comes while the group codes the last one.  Returns what the sink said (1 = kept) and leaves the
 * engine idle; *ms = the time in the sink */
static int late_frame(unsigned busy_ms, uint32_t pa, unsigned *ms)
{
    static IMPFrameInfo late;
    struct timespec a, b;
    int kept, i;

    late = frame;
    if (pa)
        late.phyAddr = pa;
    SCRIPT({ 0, 0x1, 4000 }, { 0, 0x1, 4000 });
    at = n_run = n_start = n_wait = n_set = 0;
    engine_ms = busy_ms;
    for (i = 0; i < 400 && !n_run && !n_start; i++) {
        if (i % 10 == 0)
            enc_layer_sink(enc_layer_ctx, 0, &frame);
        sleep_ms(1);
    }
    clock_gettime(CLOCK_MONOTONIC, &a);
    kept = enc_layer_sink(enc_layer_ctx, 0, &late);
    clock_gettime(CLOCK_MONOTONIC, &b);
    *ms = (unsigned)((b.tv_sec - a.tv_sec) * 1000 + (b.tv_nsec - a.tv_nsec) / 1000000);
    sleep_ms(busy_ms * 2 + 20);
    engine_ms = 0;
    (void)IMP_Encoder_FlushStream(0);
    return kept;
}

static void late_frames(void)
{
    unsigned ms = 0;
    int i, kept = 0;

    enc_layer_src_fps = 5;              /* the wait may last 100 ms: room for a busy test host */
    for (i = 0; i < 3 && !kept; i++)
        kept = late_frame(30, 0, &ms);
    if (!kept)
        fails++;
    printf("%s H.264: a frame during the last picture is coded, too (%u ms)\n", kept ? "ok  " : "FAIL", ms);
    kept = kept && ms < 90;
    fails += !kept;
    printf("%s ... as soon as the group is free\n", kept ? "ok  " : "FAIL");
    kept = late_frame(400, 0, &ms);
    if (kept || ms < 90)
        fails++;
    printf("%s H.264: a picture of 400 ms: the frame is dropped after 100 ms (%u ms)\n", !kept && ms >= 90 ? "ok  " : "FAIL", ms);
    kept = late_frame(400, OI_T32_IVDC_SRC_Y, &ms);
    if (kept || ms > 80)
        fails++;
    printf("%s H.264: an IVDC frame does not wait (%u ms)\n", !kept && ms <= 80 ? "ok  " : "FAIL", ms);
    enc_layer_src_fps = 25;
}

#ifndef PLATFORM_T33
/* #1823: a T32 JPEG channel without bufSize at 2560x1440: the slot takes 512000 bytes, the engine's buffer 913408.  The
 * job's limit is the slot (vendor 2.2.0 job word 0x7d000), and the picture after an over-limit one is one run. */
static int t32_jpeg(void)
{
    uint32_t sz = 2560u * 1440u * 3u / 2u;
    void *p = mmap(NULL, sz, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS | MAP_32BIT, -1, 0);

    (void)mallopt(M_MMAP_THRESHOLD, 16 << 20);
    (void)mallopt(M_ARENA_MAX, 1);
    if (p == MAP_FAILED || IMP_Encoder_CreateGroup(0) != 0)
        return 2;
    frame.width = 2560;
    frame.height = 1440;
    frame.size = sz;
    frame.virAddr = frame.phyAddr = (uint32_t)(uintptr_t)p;
    buf_size = 0;
    if (channel(0, IMP_ENC_PROFILE_JPEG, 0))
        return 2;
    SCRIPT({ OI_T32_VPU_RET_JPEG_BSLESS, 0x3, 0 });
    expect("T32 JPEG 2560x1440, over the slot: one run, the frame goes back", picture(0), 0, 1, 0, 0, 0);
    if (job_limit[0] != 512000u) {
        printf("FAIL T32 JPEG limit_bs_len %u, want 512000\n", job_limit[0]);
        fails++;
    }
    SCRIPT({ 0, 0x1, 490000 });
    expect("T32 JPEG 2560x1440, the next picture in one run", picture(0), 1, 1, 0, 0, 0);
    index_is("T32 JPEG starts at the index that fitted", 0, 66);
    drop(0);
    buf_size = 400000;
    if (IMP_Encoder_SetMaxStreamCnt(0, 2) != 0 || channel(0, IMP_ENC_PROFILE_AVC_MAIN, 0))
        return 2;
    late_frames();
    rt_is("JPEG and H.264", 2);
    drop(0);
    buf_size = 2000000;
    if (channel(0, IMP_ENC_PROFILE_AVC_MAIN, 250))
        return 2;
    sections("H.264 in 3 sections", 600000, 0, 0);
    sections("H.264 in 5 sections, the longest stream", 1200000, 1, 0);
    sections("H.264 that ends with a half", 512000, 0, 0);
    sections("H.264 over two thirds of the slot", 1500000, 0, 1280000);
    drop(0);
    return 0;
}
#endif

int main(void)
{
#ifndef PLATFORM_T33
    int rc = t32_jpeg();

    printf("%s: %d failed\n", "enc_whole (T32)", fails);
    return rc ? rc : fails != 0;
#endif

    uint32_t sz = 640u * 368u * 3u / 2u;
    void *p = mmap(NULL, sz, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS | MAP_32BIT, -1, 0);

    /* the stream buffers' addresses are 32-bit words (MIPS): keep them on the low heap of the host */
    (void)mallopt(M_MMAP_THRESHOLD, 16 << 20);
    (void)mallopt(M_ARENA_MAX, 1);
    if (p == MAP_FAILED || IMP_Encoder_CreateGroup(0) != 0)
        return 2;
    memset(&frame, 0, sizeof(frame));
    frame.width = 640;
    frame.height = 368;
    frame.size = sz;
    frame.virAddr = frame.phyAddr = (uint32_t)(uintptr_t)p;

    if (channel(0, IMP_ENC_PROFILE_JPEG, 0))
        return 2;
    SCRIPT({ 0, 0x1, 4000 });
    expect("JPEG, mode off", picture(0), 1, 1, 0, 0, 0);
    rt_is("T33 JPEG", 1);
    SCRIPT({ OI_T32_VPU_RET_JPEG_BSLESS, 0x3, 0 });
    expect("JPEG, mode off, over the limit: one run, the frame goes back", picture(0), 0, 1, 0, 0, 0);
    SCRIPT({ 0, 0x1, 4000 });
    expect("JPEG, mode off, over the limit: the next frame", picture(0), 1, 1, 0, 0, 0);
    SCRIPT({ 0, 0x10, 4000 });
    expect("JPEG, mode off, section stop: not delivered", picture(0), 0, 1, 0, 0, 0);
    SCRIPT({ 0, 0x1, 4000 });
    expect("JPEG, mode off, section stop: the next frame", picture(0), 1, 1, 0, 0, 0);
    SCRIPT({ 0x10000001, 0x8, 0 });
    expect("JPEG, mode off, engine error", picture(0), 0, 1, 0, 0, 0);
    SCRIPT({ 0, 0x1, 4000 });
    expect("JPEG, mode off, the next picture", picture(0), 1, 1, 0, 0, 0);
    drop(0);

    if (channel(0, IMP_ENC_PROFILE_JPEG, 250))
        return 2;
    SCRIPT({ OI_T32_VPU_RET_HERA_BSFULL, 0x10, 256033 }, { 0, 0x1, 260000 });
    expect("JPEG, mode on, two sections", picture(0), 1, 0, 1, 2, 1);
    drop(0);

    if (channel(0, IMP_ENC_PROFILE_AVC_MAIN, 0))
        return 2;
    SCRIPT({ 0, 0x1, 4000 });
    expect("H.264, mode off", picture(0), 1, 1, 0, 0, 0);
    SCRIPT({ 0, 0x2, 4000 });
    expect("H.264, mode off, section stop: not delivered", picture(0), 0, 1, 0, 0, 0);
    SCRIPT({ 0, 0x1, 4000 });
    expect("H.264, mode off, the next picture", picture(0), 1, 1, 0, 0, 0);
    drop(0);

    if (channel(0, IMP_ENC_PROFILE_AVC_MAIN, 250))
        return 2;
    SCRIPT({ 0, 0x1, 4000 });
    expect("H.264, mode on", picture(0), 1, 0, 1, 1, 0);
    drop(0);

    /* #2499: a stop drops the stream nobody took, FlushStream too: the next picture refers to nothing before */
    if (channel(0, IMP_ENC_PROFILE_AVC_MAIN, 0))
        return 2;
    SCRIPT({ 0, 0x1, 4000 });
    nal_is("first picture", 5);
    nal_is("second picture", 1);
    if (IMP_Encoder_StopRecvPic(0) != 0 || IMP_Encoder_StartRecvPic(0) != 0)
        return 2;
    nal_is("first picture after StopRecvPic / StartRecvPic", 5);
    nal_is("second picture after the start", 1);
    if (IMP_Encoder_FlushStream(0) != 0)
        return 2;
    nal_is("first picture after FlushStream", 5);
    nal_is("second picture after FlushStream", 1);
    late_frames();
    drop(0);

    /* #2487: SetJpegQp 40 = index 58, steps of 8 when over the limit */
    whole_bytes = 65536;
    if (channel(0, IMP_ENC_PROFILE_JPEG, 0))
        return 2;
    over_limit("JPEG, small buffer: over the limit", 58);
    over_limit("JPEG, small buffer: over the limit again", 66);
    SCRIPT({ 0, 0x1, 60000 });
    expect("JPEG, small buffer: the third frame fits", picture(0), 1, 1, 0, 0, 0);
    index_is("first picture ends at index 74", 0, 74);
    SCRIPT({ 0, 0x1, 60000 });
    expect("JPEG, small buffer: the next picture in one run", picture(0), 1, 1, 0, 0, 0);
    index_is("it starts at index 74", 0, 74);
    SCRIPT({ 0, 0x1, 50000 });
    expect("JPEG, small buffer: some room", picture(0), 1, 1, 0, 0, 0);
    SCRIPT({ 0, 0x1, 20000 });
    expect("JPEG, small buffer: much room", picture(0), 1, 1, 0, 0, 0);
    index_is("one step finer", 0, 73);
    SCRIPT({ 0, 0x1, 20000 });
    expect("JPEG, small buffer: much room again", picture(0), 1, 1, 0, 0, 0);
    index_is("eight steps finer", 0, 65);
    SCRIPT({ 0, 0x1, 20000 });
    expect("JPEG, small buffer: back", picture(0), 1, 1, 0, 0, 0);
    index_is("the requested quality again", 0, 58);
    {
        static const uint32_t idx[6] = { 58, 66, 74, 82, 90, 98 };
        unsigned i;

        for (i = 0; i < 6; i++)
            over_limit("JPEG, buffer too small for any quality", idx[i]);
    }
    SCRIPT({ OI_T32_VPU_RET_JPEG_BSLESS, 0x3, 0 });
    expect("JPEG, buffer too small: one try for the next picture", picture(0), 0, 1, 0, 0, 0);
    drop(0);

    /* #2486: 8100 KiB do not fit (T33L: 7380 KiB free): 2 x 250 KiB sections */
    whole_bytes = 8294400;
    enc_layer_rmem = 7380u << 10;
    if (channel(0, IMP_ENC_PROFILE_AVC_MAIN, 0)) {
        fails++;
    } else {
        SCRIPT({ OI_T32_VPU_RET_HERA_BSFULL, 0x2, 256000 }, { 0, 0x1, 260000 });
        expect("H.264, mode off, no rmem: sections", picture(0), 1, 0, 1, 2, 1);
    }
    drop(0);
    if (channel(0, IMP_ENC_PROFILE_HEVC_MAIN, 0)) {
        fails++;
    } else {
        printf("ok   H.265, mode off, no rmem: CreateChn\n");
    }
    drop(0);
    enc_layer_rmem = 8300000;                   /* it fits, but nothing is left for the FrameSource */
    if (channel(0, IMP_ENC_PROFILE_AVC_MAIN, 0))
        return 2;
    SCRIPT({ 0, 0x1, 4000 });
    expect("H.264, mode off, nothing left: sections", picture(0), 1, 0, 1, 1, 0);
    drop(0);
    enc_layer_rmem = 12u << 20;
    if (channel(0, IMP_ENC_PROFILE_AVC_MAIN, 0))
        return 2;
    SCRIPT({ 0, 0x1, 4000 });
    expect("H.264, mode off, room: whole", picture(0), 1, 1, 0, 0, 0);
    drop(0);
    whole_bytes = 1048576;                      /* SetIvpuBsSize(1 MiB): the application's size as long as it fits */
    enc_layer_rmem = 1100000;
    if (channel(0, IMP_ENC_PROFILE_AVC_MAIN, 0))
        return 2;
    SCRIPT({ 0, 0x1, 4000 });
    expect("H.264, mode off, SetIvpuBsSize: whole", picture(0), 1, 1, 0, 0, 0);
    drop(0);
    printf("enc_whole: %s\n", fails ? "FAIL" : "ok");
    return fails != 0;
}
