/* #2409 (review E3-39): section mode off (SetMultiSectionMode(0) / SetJpegMultiSectionMode(0)): the T33 encoder codes
 * the picture with one CHANNEL_RUN, as vendor 2.0.2.1 (JPEG 0x47598, H.264 0x4682c, H.265 0x637f8), so the driver
 * releases the engine on every result; START / WAIT_BSFULL_COMPLETE / SET_BSFULL_REG only with the mode on.
 * The real encoder core over the stub layer of enc_lock_layer.c / enc_lock_stubs.c, the engine scripted here. */
#define _GNU_SOURCE
#include <malloc.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <sys/mman.h>
#include <time.h>

#include "imp/imp_encoder.h"
#include "t32/openimp_t32_fs.h"
#include "t32/openimp_t32_ioctl.h"
#include "t32/openimp_t32_vpu.h"

extern OpenIMP_T32_FrameSink enc_layer_sink;
extern void *enc_layer_ctx;

/* ---- the scripted engine: as the kernel, a job that is not released blocks the next START / RUN ------------ */
static struct { long rc; uint32_t status, len; } step[8];
static volatile unsigned nstep, at, n_run, n_start, n_wait, n_set;
static uint32_t sec_kb;

static void result(T32VpuResult *r)
{
    memset(r, 0, sizeof(*r));
    if (at < nstep) {
        r->rc = step[at].rc;
        r->status = step[at].status;
        r->output_len = step[at].len;
    } else {
        r->rc = 0x10000001;
    }
    at++;
}
int OpenIMP_T32_VpuRun(T32VpuChannel *c, uint32_t id, uint32_t pa, T32VpuResult *r)
{
    (void)id; (void)pa;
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
int OpenIMP_T32_VpuSetBsFull(T32VpuChannel *c) { n_set++; return c->started ? 0 : -1; }
void OpenIMP_T32_EncSections(int jpeg, uint32_t jpeg_bs, uint32_t *section_kb, uint32_t *bytes)
{
    (void)jpeg; (void)jpeg_bs;
    *section_kb = sec_kb;
    *bytes = 512000;
}
size_t t33_hera_h264_list(const void *t, uint32_t *list) { (void)t; list[0] = list[1] = 0; return 1; }

int t32_rc_init(void);
int t32_rc_init(void) { return 0; }
int t32_rc_reconfig(void);
int t32_rc_reconfig(void) { return 0; }
void t32_rc_free(void);
void t32_rc_free(void) { }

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

#define SCRIPT(...) do { static const struct { long rc; uint32_t status, len; } s_[] = { __VA_ARGS__ }; \
                         memcpy(step, s_, sizeof(s_)); nstep = sizeof(s_) / sizeof(s_[0]); } while (0)

static int channel(int chn, int prof, uint32_t kb)
{
    IMPEncoderChnAttr a;

    sec_kb = kb;
    memset(&a, 0, sizeof(a));
    if (IMP_Encoder_SetDefaultParam(&a, prof, IMP_ENC_RC_MODE_FIXQP, 640, 368, 25, 1, 50, 2, 30, 1000) != 0) {
        printf("enc_whole: SetDefaultParam failed (profile %d)\n", prof);
        return -1;
    }
    a.encAttr.bufSize = 400000;
    if (IMP_Encoder_CreateChn(chn, &a) != 0 || (prof == IMP_ENC_PROFILE_JPEG && IMP_Encoder_SetJpegQp(chn, 40) != 0) ||
        IMP_Encoder_RegisterChn(0, chn) != 0 || IMP_Encoder_StartRecvPic(chn) != 0 || !enc_layer_sink) {
        printf("enc_whole: channel setup failed (chn %d profile %d)\n", chn, prof);
        return -1;
    }
    return 0;
}

static void drop(int chn)
{
    (void)IMP_Encoder_StopRecvPic(chn);
    (void)IMP_Encoder_UnRegisterChn(chn);
    (void)IMP_Encoder_DestroyChn(chn);
}

int main(void)
{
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
    SCRIPT({ OI_T32_VPU_RET_JPEG_BSLESS, 0x3, 0 }, { 0, 0x1, 4000 });
    expect("JPEG, mode off, over the limit: coded again", picture(0), 1, 2, 0, 0, 0);
    SCRIPT({ 0, 0x10, 4000 }, { 0, 0x1, 4000 });
    expect("JPEG, mode off, section stop: not delivered", picture(0), 1, 2, 0, 0, 0);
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
    drop(0);
    printf("enc_whole: %s\n", fails ? "FAIL" : "ok");
    return fails != 0;
}
