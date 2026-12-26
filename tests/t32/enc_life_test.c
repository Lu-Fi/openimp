/* #2337: the life of a T32 / T33 encoder channel and of a picture that fails.
 *   E3-04  a channel CreateChn still builds, or DestroyChn takes down, is not there for any other call (0x80040008)
 *   E3-08  section stops without data end: the picture is lost, the engine released, the next picture is coded
 *   E3-05  the user data of a lost picture go out with the next one, in order
 *   E3-06  the SetChnMapRoi buffer belongs to the channel, a larger channel gets a larger one
 * The real encoder core and E1 file over the stub layer of enc_lock_layer.c / enc_lock_stubs.c, the engine
 * scripted here. */
#define _GNU_SOURCE
#include <malloc.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <sys/mman.h>
#include <time.h>
#include <unistd.h>

#include "imp/imp_encoder.h"
#include "t32/openimp_t32_fs.h"
#include "t32/openimp_t32_ioctl.h"
#include "t32/openimp_t32_vpu.h"

#define NOCHN ((int)0x80040008)

extern OpenIMP_T32_FrameSink enc_layer_sink;
extern void *enc_layer_ctx;
int enc_life_map(int chn, uint32_t bytes, uint32_t *taken);     /* enc_lock_e1.c */
int IMP_Encoder_InsertUserData(int encChn, void *data, uint32_t len);

static int fails;
static void expect(const char *what, long got, long want)
{
    fails += got != want;
    printf("%s %s: %ld (0x%x)%s\n", got == want ? "ok  " : "FAIL", what, got, (unsigned)got, got == want ? "" : " <--");
}

/* ---- the engine ------------------------------------------------------------------------------------------- */
enum { ENGINE_OK, ENGINE_ERROR, ENGINE_STUCK } mode;
static volatile unsigned n_job, n_wait_bs, n_wait;
static uint32_t sec_kb;
static void (*in_request)(void), (*in_release)(void);

static void result(T32VpuResult *r)
{
    memset(r, 0, sizeof(*r));
    r->rc = mode == ENGINE_OK ? 0 : mode == ENGINE_ERROR ? 0x10000001 : OI_T32_VPU_RET_HERA_BSFULL;
    r->status = mode == ENGINE_OK;
    r->output_len = mode == ENGINE_OK ? 4000 : 0;
}
int OpenIMP_T32_VpuRequest(T32VpuChannel *c, uint32_t dir) { (void)c; (void)dir; if (in_request) in_request(); return 0; }
int OpenIMP_T32_VpuRelease(T32VpuChannel *c) { (void)c; if (in_release) in_release(); return 0; }
int OpenIMP_T32_VpuRun(T32VpuChannel *c, uint32_t id, uint32_t pa, T32VpuResult *r)
{
    (void)id; (void)pa;
    n_job++;
    if (c->started)
        return -1;
    result(r);
    return 0;
}
int OpenIMP_T32_VpuStart(T32VpuChannel *c, uint32_t id, uint32_t pa)
{
    (void)id; (void)pa;
    n_job++;
    if (c->started)
        return -1;
    c->started = 1;
    return 0;
}
int OpenIMP_T32_VpuWaitBsFull(T32VpuChannel *c, T32VpuResult *r)
{
    n_wait_bs++;
    if (!c->started)
        return -1;
    if (n_wait_bs > 5000) {
        printf("FAIL the encoder thread loops on section stops without data for ever\n");
        fflush(stdout);
        _exit(1);
    }
    result(r);
    if (r->rc != OI_T32_VPU_RET_HERA_BSFULL)
        c->started = 0;
    return 0;
}
int OpenIMP_T32_VpuSetBsFull(T32VpuChannel *c) { return c->started ? 0 : -1; }
int OpenIMP_T32_VpuWait(T32VpuChannel *c, T32VpuResult *r)
{
    n_wait++;
    c->started = 0;
    memset(r, 0, sizeof(*r));
    r->rc = 0x10000001;
    return 0;
}
void OpenIMP_T32_EncSections(int jpeg, uint32_t jpeg_bs, uint32_t *section_kb, uint32_t *bytes)
{
    (void)jpeg; (void)jpeg_bs;
    *section_kb = sec_kb;
    *bytes = 512000;
}
size_t t33_hera_h264_list(const void *t, uint32_t *list) { (void)t; list[0] = list[1] = 0; return 1; }
size_t t32_hera_h264_list(const void *t, uint32_t *list) { (void)t; list[0] = list[1] = 0; return 1; }
/* the payload stays in the NAL: its first byte tells the entries apart (type 5, size, 16 bytes UUID, data) */
size_t t32_h264_escape(uint8_t *out, const uint8_t *in, size_t n, int *esc) { (void)esc; memcpy(out, in, n); return n; }

int t32_rc_init(void);
int t32_rc_init(void) { return 0; }
int t32_rc_reconfig(void);
int t32_rc_reconfig(void) { return 0; }
int t32_rc_readback(void);
int t32_rc_readback(void) { return 0; }
void t32_rc_free(void);
void t32_rc_free(void) { }

static IMPFrameInfo frame;

static void nap(void)
{
    struct timespec ts = { 0, 5000000 };

    nanosleep(&ts, NULL);
}

/* one picture; @ud gets the first byte of each user-data entry in it.  1 = a stream came */
static int picture(int chn, char *ud)
{
    IMPEncoderStream st;
    unsigned was = n_job;

    *ud = 0;
    n_wait_bs = 0;
    for (int i = 0; i < 400 && n_job == was; i++) {     /* the thread may still end the last picture */
        if (i % 10 == 0)
            enc_layer_sink(enc_layer_ctx, 0, &frame);
        nap();
    }
    if (IMP_Encoder_PollingStream(chn, 300) != 0 || (memset(&st, 0, sizeof(st)), IMP_Encoder_GetStream(chn, &st, 0)) != 0)
        return 0;
    for (uint32_t i = 0; i < st.packCount; i++)
        if (st.pack[i].dataType.h264Type == IMP_H264_NAL_SEI) {
            *ud++ = ((const char *)(uintptr_t)st.pack[i].virAddr)[5 + 2 + 16];
            *ud = 0;
        }
    (void)IMP_Encoder_ReleaseStream(chn, &st);
    return 1;
}

static int create(int chn, int prof, uint32_t w, uint32_t h)
{
    IMPEncoderChnAttr a;

    memset(&a, 0, sizeof(a));
    if (IMP_Encoder_SetDefaultParam(&a, prof, IMP_ENC_RC_MODE_FIXQP, w, h, 25, 1, 50, 2, 30, 1000) != 0)
        return -1;
    a.encAttr.bufSize = 400000;
    a.encAttr.userData.maxUserDataCnt = 2;
    a.encAttr.userData.maxUserDataSize = 64;
    return IMP_Encoder_CreateChn(chn, &a);
}

static void put(int chn, char c)
{
    char d[4] = { c, 0, 0, 0 };

    if (IMP_Encoder_InsertUserData(chn, d, sizeof(d)) != 0)
        expect("InsertUserData", -1, 0);
}

/* ---- E3-04: what another thread sees while CreateChn / DestroyChn work outside the lock --------------------- */
static void look_half_built(void)
{
    IMPEncoderCHNStat q;

    in_request = NULL;
    expect("Query while CreateChn builds", IMP_Encoder_Query(1, &q), NOCHN);
    expect("RegisterChn while CreateChn builds", IMP_Encoder_RegisterChn(0, 1), NOCHN);
    expect("DestroyChn while CreateChn builds", IMP_Encoder_DestroyChn(1), NOCHN);
}
static void look_going(void)
{
    in_release = NULL;
    expect("GetFd while DestroyChn frees", IMP_Encoder_GetFd(1), NOCHN);
    expect("second DestroyChn", IMP_Encoder_DestroyChn(1), NOCHN);
    expect("CreateChn while DestroyChn frees", create(1, IMP_ENC_PROFILE_AVC_MAIN, 640, 368), -1);
}

int main(void)
{
    uint32_t sz = 640u * 368u * 3u / 2u, taken;
    void *p = mmap(NULL, sz, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS | MAP_32BIT, -1, 0);
    char ud[16];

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

    in_request = look_half_built;
    expect("CreateChn", create(1, IMP_ENC_PROFILE_AVC_MAIN, 640, 368), 0);
    in_release = look_going;
    expect("DestroyChn", IMP_Encoder_DestroyChn(1), 0);

    sec_kb = 250;
    if (create(0, IMP_ENC_PROFILE_AVC_MAIN, 640, 368) != 0 || IMP_Encoder_RegisterChn(0, 0) != 0 ||
        IMP_Encoder_StartRecvPic(0) != 0 || !enc_layer_sink)
        return 2;
    put(0, 'a');
    expect("picture", picture(0, ud), 1);
    expect("its user data are 'a'", strcmp(ud, "a"), 0);
    put(0, 'b');
    put(0, 'c');
    mode = ENGINE_ERROR;
    expect("engine error: no stream", picture(0, ud), 0);
    mode = ENGINE_OK;
    expect("the next picture", picture(0, ud), 1);
    printf("     user data \"%s\"\n", ud);
    expect("it has the user data of the lost one", strcmp(ud, "bc"), 0);
    expect("one more", picture(0, ud), 1);
    expect("it has none", strcmp(ud, ""), 0);

    mode = ENGINE_STUCK;
    expect("section stops without data: no stream", picture(0, ud), 0);
    expect("the engine was given back", n_wait, 1);
    mode = ENGINE_OK;
    expect("the next picture is coded", picture(0, ud), 1);

    expect("SetChnMapRoi 100 bytes", enc_life_map(0, 100, &taken), 0);
    expect("map the controller gets", taken, 100);
    (void)IMP_Encoder_StopRecvPic(0);
    (void)IMP_Encoder_UnRegisterChn(0);
    (void)IMP_Encoder_DestroyChn(0);
    if (create(0, IMP_ENC_PROFILE_AVC_MAIN, 1280, 720) != 0)
        return 2;
    expect("a larger channel, SetChnMapRoi 3600 bytes", enc_life_map(0, 3600, &taken), 0);
    expect("map the controller gets", taken, 3600);
    (void)IMP_Encoder_DestroyChn(0);

    /* T33: JPEG in sections (#391) */
#ifdef PLATFORM_T33
    if (create(2, IMP_ENC_PROFILE_JPEG, 640, 368) != 0 || IMP_Encoder_SetJpegQp(2, 40) != 0 ||
        IMP_Encoder_RegisterChn(0, 2) != 0 || IMP_Encoder_StartRecvPic(2) != 0)
        return 2;
    n_wait = 0;
    mode = ENGINE_STUCK;
    expect("JPEG, section stops without data: no stream", picture(2, ud), 0);
    expect("the engine was given back", n_wait, 1);
    mode = ENGINE_OK;
    expect("JPEG, the next picture is coded", picture(2, ud), 1);
    (void)IMP_Encoder_StopRecvPic(2);
    (void)IMP_Encoder_UnRegisterChn(2);
    (void)IMP_Encoder_DestroyChn(2);
#endif
    printf("enc_life: %s\n", fails ? "FAIL" : "ok");
    return fails != 0;
}
