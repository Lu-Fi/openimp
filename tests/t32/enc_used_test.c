/* #2720: IMP_Encoder_SetChnFrmUsedMode of a T32 / T33 H.264 channel through the real frame sink and encoder thread.
 * The patterns are the answers of the stock instructions for 16 frames (Unicorn, T33 2.0.2.1 0xde1e8 and 0xded60; the
 * same as T20 .. T30, tests/t30/frm_used_test.c): C coded, A the first frame of the group coded again, - no picture;
 * the second picture of a SKIP group shows its own frame here. */
#define _GNU_SOURCE
#include <malloc.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

#include "imp/imp_encoder.h"
#include "t32/openimp_t32_fs.h"
#include "t32/openimp_t32_hera.h"
#include "t32/openimp_t33_hera.h"
#include "t32/openimp_t32_ioctl.h"
#include "t32/openimp_t32_vpu.h"

extern OpenIMP_T32_FrameSink enc_layer_sink;
extern void *enc_layer_ctx;
extern int OpenIMP_T32_VpuBufAlloc(T32VpuBuf *b, uint32_t size, const char *tag);

static int fails;
#define CHECK(c) do { if (!(c)) { fails++; printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #c); } } while (0)

/* ---- the engine ------------------------------------------------------------------------------------------- */
enum { ENGINE_OK, ENGINE_ERROR, ENGINE_STUCK } mode;
static volatile unsigned n_job, n_wait_bs, n_wait;
static uint32_t sec_kb;

static void result(T32VpuResult *r)
{
    memset(r, 0, sizeof(*r));
    r->rc = mode == ENGINE_OK ? 0 : mode == ENGINE_ERROR ? 0x10000001 : OI_T32_VPU_RET_HERA_BSFULL;
    r->status = mode == ENGINE_OK;
    r->output_len = mode == ENGINE_OK ? 4000 : 0;
}
int OpenIMP_T32_VpuRequest(T32VpuChannel *c, uint32_t dir) { (void)c; (void)dir; return 0; }
int OpenIMP_T32_VpuRelease(T32VpuChannel *c) { (void)c; return 0; }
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
static uint32_t coded_y;        /* the picture the engine reads */
size_t t33_hera_h264_list(const T33HeraH264Pic *p, uint32_t *list) { coded_y = p->pic.src_y; list[0] = list[1] = 0; return 1; }
size_t t32_hera_h264_list(const T32HeraH264Pic *p, uint32_t *list) { coded_y = p->src_y; list[0] = list[1] = 0; return 1; }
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


/* ---- the FrameSource: who holds which frame ---------------------------------------------------------------- */
#define FRAMES 16
static IMPFrameInfo frame[FRAMES];
static int held[FRAMES];
static IMPEncoderAttrFrmUsed used;

void OpenIMP_T32_EncFrmUsed(int chn, IMPEncoderAttrFrmUsed *attr, int set);
void OpenIMP_T32_EncFrmUsed(int chn, IMPEncoderAttrFrmUsed *attr, int set)
{
    (void)chn;
    if (set)
        used = *attr;
    else
        *attr = used;
}
int OpenIMP_FrameSource_ReleaseSinkFrame(int fs, IMPFrameInfo *f)
{
    (void)fs;
    CHECK(f >= frame && f < frame + FRAMES && held[f - frame] > 0);
    held[f - frame]--;
    return 0;
}
static int no_hold;             /* a pool without a buffer to spare (#2746) */
int OpenIMP_FrameSource_HoldSinkFrame(int fs, IMPFrameInfo *f)
{
    (void)fs;
    if (no_hold)
        return -1;
    CHECK(held[f - frame] > 0);
    held[f - frame]++;
    return 0;
}
void OpenIMP_FrameSource_UnholdSinkFrame(int fs, IMPFrameInfo *f, int64_t ts)
{
    CHECK(f->timeStamp == ts);
    (void)OpenIMP_FrameSource_ReleaseSinkFrame(fs, f);
}

static int outstanding(void)
{
    int i, n = 0;

    for (i = 0; i < FRAMES; i++)
        n += held[i];
    return n;
}

static void settle(int want)
{
    struct timespec ts = { 0, 1000000 };
    int i;

    for (i = 0; i < 1000 && outstanding() > want; i++)
        nanosleep(&ts, NULL);
}

static void run(int enable, int mode, uint32_t times, const char *stock)
{
    char out[FRAMES + 1], want[FRAMES + 1];
    int i;

    for (i = 0; i <= FRAMES; i++)
        want[i] = mode == 2 && stock[i] == 'A' ? 'C' : stock[i];
    memset(&used, 0, sizeof(used));
    used.enable = enable != 0;
    used.frmUsedMode = (EncFrmUsedMode)mode;
    used.frmUsedTimes = times;
    memset(out, 0, sizeof(out));
    CHECK(IMP_Encoder_StartRecvPic(0) == 0);
    for (i = 0; i < FRAMES; i++) {
        IMPEncoderStream st;

        coded_y = 0;
        held[i] = 1;
        if (!enc_layer_sink(enc_layer_ctx, 0, &frame[i]))
            held[i]--;
        out[i] = '-';
        memset(&st, 0, sizeof(st));
        if (IMP_Encoder_PollingStream(0, want[i] == '-' ? 15 : 2000) == 0 && IMP_Encoder_GetStream(0, &st, 0) == 0) {
            out[i] = coded_y == frame[i].phyAddr ? 'C' : 'A';
            CHECK(st.pack[0].timestamp == frame[i].timeStamp);
            CHECK(held[(coded_y - frame[0].phyAddr) / 0x1000u] > 0 || out[i] == 'C' || i == FRAMES - 1 || want[i + 1] != 'A');
            (void)IMP_Encoder_ReleaseStream(0, &st);
        }
        settle(want[i] != 'C' || (i + 1 < FRAMES && want[i + 1] == 'A') ? 1 : 0);
        {
            struct timespec ts = { 0, 2000000 };        /* the thread is behind its bookkeeping */

            nanosleep(&ts, NULL);
        }
    }
    if (strcmp(out, want) != 0) {
        fails++;
        printf("FAIL enable %d mode %d times %u: %s, wanted %s\n", enable, mode, times, out, want);
    }
    CHECK(IMP_Encoder_StopRecvPic(0) == 0);
    CHECK(outstanding() == 0);
}

int main(void)
{
    IMPEncoderChnAttr a;
    T32VpuBuf b;
    int i;

    (void)mallopt(M_MMAP_THRESHOLD, 16 << 20);
    (void)mallopt(M_ARENA_MAX, 1);
    sec_kb = 250;
    if (OpenIMP_T32_VpuBufAlloc(&b, 640u * 368u * 2u, "frames") != 0 || IMP_Encoder_CreateGroup(0) != 0)
        return 2;
    for (i = 0; i < FRAMES; i++) {
        frame[i].width = 640;
        frame[i].height = 368;
        frame[i].size = 640u * 368u * 3u / 2u;
        frame[i].virAddr = frame[i].phyAddr = b.dma.phys_addr + 0x1000u * (uint32_t)i;
        frame[i].timeStamp = 1000 + 40000 * i;
    }
    memset(&a, 0, sizeof(a));
    if (IMP_Encoder_SetDefaultParam(&a, IMP_ENC_PROFILE_AVC_MAIN, IMP_ENC_RC_MODE_FIXQP, 640, 368, 25, 1, 50, 2, 30, 1000) != 0)
        return 2;
    a.encAttr.bufSize = 400000;
    a.rcAttr.attrFrmUsed.enable = 1;
    a.rcAttr.attrFrmUsed.frmUsedMode = ENC_FRM_SKIP;
    a.rcAttr.attrFrmUsed.frmUsedTimes = 5;
    if (IMP_Encoder_CreateChn(0, &a) != 0 || IMP_Encoder_RegisterChn(0, 0) != 0)
        return 2;
    CHECK(used.enable && used.frmUsedMode == ENC_FRM_SKIP && used.frmUsedTimes == 5);

    run(0, 1, 3, "CCCCCCCCCCCCCCCC");
    run(1, 1, 2, "CACACACACACACACA");
    run(1, 1, 5, "CAAAACAAAACAAAAC");
    no_hold = 1;
    run(1, 1, 5, "CCCCCCCCCCCCCCCC");
    no_hold = 0;
    run(1, 2, 2, "CACACACACACACACA");
    run(1, 2, 3, "CA-CA-CA-CA-CA-C");
    run(1, 2, 7, "CA-----CA-----CA");
    run(1, 3, 4, "CCCCCCCCCCCCCCCC");
    (void)IMP_Encoder_UnRegisterChn(0);
    (void)IMP_Encoder_DestroyChn(0);
    printf("enc_used: %s\n", fails ? "FAIL" : "ok");
    return fails != 0;
}
