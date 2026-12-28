/*
 * ivs_framework_test - the T23 IVS path end to end on the host.
 *
 * Builds src/t31/openimp_t31_ivs.c and openimp_t31_ivs_move.c with
 * PLATFORM_T23 and drives them the way timps does: CreateGroup,
 * CreateMoveInterface, CreateChn, RegisterChn, FS -> IVS bind,
 * StartRecvPic, then PollingResult / GetResult / ReleaseResult per frame.
 * Frames enter through openimp_t31_ivs_capture() as T23 capture records
 * (kernel_interface.c VBMFrame), filled here by byte offset from the T23
 * 1.3.0 IMPFrameInfo layout rather than through the ABI header, so a wrong
 * header layout fails the test instead of agreeing with itself.
 *
 * Checks:
 *   - every move result equals a direct run of the algorithm on the same
 *     frames (the framework hands the right luma to the right instance);
 *   - a static scene gives no motion, a moving box only in its own ROI;
 *   - Get/SetParam use the T23 IMP_IVS_MoveParam layout;
 *   - base move results carry the frame timestamp in the public T23
 *     IMP_IVS_BaseMoveOutput.timeStamp (offset 0x10 on the target).
 *
 * Built with PLATFORM_T21 (and PLATFORM_T20) instead, the same checks run
 * against the legacy T20 3.12.0 / T21 1.0.33 / T30 1.0.5 layout: 0x28-byte
 * IMPFrameInfo (timestamp at 0x20 of the capture record), IMP_IVS_MoveParam
 * of 0x448 bytes with roiRect at 0x100 and roiRectCnt at 0x440, and a base
 * move timestamp only on T21/T30.
 *
 * The frame buffers are mapped below 4 GiB because the vendor frame record
 * carries 32-bit virtual addresses.
 */
#define _GNU_SOURCE
#include <errno.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <pthread.h>
#include <unistd.h>
#include <sys/mman.h>

#include "imp/imp_common.h"
#include "openimp_t31_ivs.h"
#include "openimp_t31_ivs_abi.h"
#include "openimp_t31_ivs_move.h"
#include "../fake_rmem.h"

IMPIVSInterface *IMP_IVS_CreateMoveInterface(IMP_IVS_MoveParam *param);
void IMP_IVS_DestroyMoveInterface(IMPIVSInterface *moveInterface);
IMPIVSInterface *IMP_IVS_CreateBaseMoveInterface(IMP_IVS_BaseMoveParam *param);
void IMP_IVS_DestroyBaseMoveInterface(IMPIVSInterface *moveInterface);
int IMP_IVS_CreateGroup(int group);
int IMP_IVS_DestroyGroup(int group);
int IMP_IVS_CreateChn(int channel, IMPIVSInterface *handler);
int IMP_IVS_DestroyChn(int channel);
int IMP_IVS_RegisterChn(int group, int channel);
int IMP_IVS_UnRegisterChn(int channel);
int IMP_IVS_StartRecvPic(int channel);
int IMP_IVS_StopRecvPic(int channel);
int IMP_IVS_PollingResult(int channel, int timeout_ms);
int IMP_IVS_GetResult(int channel, void **result);
int IMP_IVS_ReleaseResult(int channel, void *result);
int IMP_IVS_GetParam(int channel, void *param);
int IMP_IVS_SetParam(int channel, void *param);

#define FS_CHN 1
#define W 320
#define H 240
#define BW 64
#define BH 48

#if defined(PLATFORM_T41) || defined(PLATFORM_T40)
#if defined(PLATFORM_T40)
#define ABI_NAME            "T40"
#else
#define ABI_NAME            "T41"
#endif
#define REC_TIMESTAMP       0x28
#define MOVE_PARAM_SIZE     0x450
#define MOVE_ROI_RECT       0x108
#define MOVE_ROI_RECT_CNT   0x448
#define BASE_PARAM_SIZE     0x40
#elif defined(PLATFORM_T21) || defined(PLATFORM_T30)
#define ABI_NAME            "T20/T21/T30"
#define REC_TIMESTAMP       0x20
#define MOVE_PARAM_SIZE     0x448
#define MOVE_ROI_RECT       0x100
#define MOVE_ROI_RECT_CNT   0x440
#define BASE_PARAM_SIZE     0x38
#else
#define ABI_NAME            "T23"
#define REC_TIMESTAMP       0x28
#define MOVE_PARAM_SIZE     0x458
#define MOVE_ROI_RECT       0x110
#define MOVE_ROI_RECT_CNT   0x450
#define BASE_PARAM_SIZE     0x48
#endif

/* ---- stubs for what libimp provides around the IVS files ---- */

static int bound;

int IMP_System_GetBindbyDest(IMPCell *destination, IMPCell *source)
{
    if (!bound || destination->deviceID != DEV_ID_IVS ||
        destination->groupID != 0)
        return -1;
    source->deviceID = DEV_ID_FS;
    source->groupID = FS_CHN;
    source->outputID = 0;
    return 0;
}

int DMA_RmemFlushCache(void *virt_addr, uint32_t size, int dir)
{
    (void)virt_addr;
    (void)size;
    (void)dir;
    return 0;
}

/* ---- helpers ---- */

static int failures;
static int redo;    /* frames re-fed after a busy-drop (informational) */

#define CHECK(cond, ...) do {                                         \
        if (!(cond)) {                                                \
            failures++;                                               \
            fprintf(stderr, "FAIL %s:%d: ", __FILE__, __LINE__);      \
            fprintf(stderr, __VA_ARGS__);                             \
            fputc('\n', stderr);                                      \
        }                                                             \
    } while (0)

/* Hand one frame to the framework and wait for its result. The channel
 * thread posts the result before it marks itself idle again, so a frame
 * captured right after the previous result was taken can meet a still busy
 * channel and is dropped by design (as with the vendor). The algorithm has
 * not seen a dropped frame, so capturing it again is exact; the generous
 * bound only separates "dropped" from "slow" under heavy host load. */
static int feed_frame(int channel, const void *rec, int *dropped)
{
    int attempt;

    for (attempt = 0; attempt < 20; attempt++) {
        openimp_t31_ivs_capture(FS_CHN, rec);
        if (IMP_IVS_PollingResult(channel, 1000) == 0)
            return 0;
        (*dropped)++;
    }
    return -1;
}

static void *map_low(size_t size)
{
    return fake_rmem_map(size);
}

static void put32(uint8_t *rec, size_t off, uint32_t v)
{
    memcpy(rec + off, &v, sizeof(v));
}

static void put64(uint8_t *rec, size_t off, int64_t v)
{
    memcpy(rec + off, &v, sizeof(v));
}

/* Vendor IMPFrameInfo at the start of the 0x428-byte capture record: T23
 * 1.3.0 (direct_phyAddr at 0x20, timestamps at 0x28/0x30) or the legacy
 * layout (timestamp at 0x20). */
static void make_record(uint8_t *rec, const uint8_t *frame, int w, int h,
                        int index, int64_t ts)
{
    uint32_t size = (uint32_t)w * (((uint32_t)h + 15u) & ~15u) * 3u / 2u;

    memset(rec, 0xa5, 0x428);
    put32(rec, 0x00, (uint32_t)index);
    put32(rec, 0x04, FS_CHN);
    put32(rec, 0x08, (uint32_t)w);
    put32(rec, 0x0c, (uint32_t)h);
    put32(rec, 0x10, 0x3231564eu);          /* V4L2 NV12, as captured */
    put32(rec, 0x14, size);
    put32(rec, 0x18, 0x02000000u + (uint32_t)index * size);
    put32(rec, 0x1c, (uint32_t)(uintptr_t)frame);
#if REC_TIMESTAMP == 0x28
    put32(rec, 0x20, 0x02000000u + (uint32_t)index * size);
    put32(rec, 0x24, 0);
    put64(rec, 0x30, ts + 7);
#endif
    put64(rec, REC_TIMESTAMP, ts);
}

/* Flat background, a bright 60x60 box in the bottom-right quadrant while
 * 10 <= t < 20, moving 6 px per frame. */
static void scene(uint8_t *f, int w, int h, int t)
{
    int x, y;

    for (y = 0; y < h; y++)
        for (x = 0; x < w; x++)
            f[y * w + x] = (uint8_t)(60 + ((x + y) & 7));
    if (t >= 10 && t < 20) {
        int bx = w / 2 + 10 + (t - 10) * 6, by = h / 2 + 20;

        for (y = by; y < by + 60 && y < h; y++)
            for (x = bx; x < bx + 60 && x < w; x++)
                f[y * w + x] = 200;
    }
}

static void test_move(void)
{
    const size_t fsize = (size_t)W * ((H + 15) & ~15) * 3 / 2;
    uint8_t *frame = map_low(fsize);
    uint8_t rec[0x428];
    IMP_IVS_MoveParam p, q;
    IMPIVSInterface *inf;
    T31IvsMove *ref;
    int i, t, ones[4] = { 0, 0, 0, 0 };

    memset(frame, 128, fsize);
    memset(&p, 0, sizeof(p));
    p.skipFrameCnt = 0;
    p.frameInfo.width = W;
    p.frameInfo.height = H;
    for (i = 0; i < 4; i++) {
        p.sense[i] = 4;
        p.roiRect[i].p0.x = (i % 2) * W / 2;
        p.roiRect[i].p0.y = (i / 2) * H / 2;
        p.roiRect[i].p1.x = (i % 2 + 1) * W / 2 - 1;
        p.roiRect[i].p1.y = (i / 2 + 1) * H / 2 - 1;
    }
    p.roiRectCnt = 4;
    /* the layout the vendor library reads, by offset */
    CHECK(*(int *)((uint8_t *)&p + MOVE_ROI_RECT_CNT) == 4,
          "roiRectCnt not at 0x%x", MOVE_ROI_RECT_CNT);
    CHECK(*(int *)((uint8_t *)&p + MOVE_ROI_RECT + 3 * 16 + 8) == W - 1,
          "roiRect[3].p1.x not at 0x%x", MOVE_ROI_RECT + 3 * 16 + 8);

    ref = t31_ivs_move_create(&p);
    CHECK(ref != NULL, "reference instance");
    CHECK(IMP_IVS_CreateGroup(0) == 0, "CreateGroup");
    inf = IMP_IVS_CreateMoveInterface(&p);
    CHECK(inf && inf->paramSize == (int)sizeof(IMP_IVS_MoveParam) &&
          inf->paramSize == MOVE_PARAM_SIZE, "move interface paramSize %d",
          inf ? inf->paramSize : -1);
    CHECK(inf && inf->pixfmt == 10, "move interface pixfmt NV12 (10)");
    CHECK(IMP_IVS_CreateChn(0, inf) == 0, "CreateChn");
    CHECK(IMP_IVS_RegisterChn(0, 0) == 0, "RegisterChn");
    bound = 1;
    CHECK(IMP_IVS_StartRecvPic(0) == 0, "StartRecvPic");

    for (t = 0; t < 30; t++) {
        IMP_IVS_MoveOutput *out = NULL;
        int expect[IMP_IVS_MOVE_MAX_ROI_CNT];
        int r;

        scene(frame, W, H, t);
        make_record(rec, frame, W, H, t % 4, 1000000 + t * 40000);
        CHECK(feed_frame(0, rec, &redo) == 0, "PollingResult t=%d", t);
        /* not bound to this FS channel: must be ignored */
        openimp_t31_ivs_capture(FS_CHN + 1, rec);
        CHECK(IMP_IVS_GetResult(0, (void **)&out) == 0 && out,
              "GetResult t=%d", t);
        t31_ivs_move_feed(ref, t31_ivs_move_needs_luma(ref) ? frame : NULL, W);
        r = t31_ivs_move_run(ref, expect);
        CHECK(r == 0, "reference result t=%d", t);
        if (!out)
            continue;
        for (i = 0; i < 4; i++) {
            CHECK(out->retRoi[i] == expect[i],
                  "t=%d roi %d: framework %d, algorithm %d", t, i,
                  out->retRoi[i], expect[i]);
            ones[i] += out->retRoi[i] != 0;
            if (t < 10 || t >= 23)  /* static, reference 3 frames back too */
                CHECK(out->retRoi[i] == 0, "t=%d roi %d: motion in a static "
                      "scene", t, i);
        }
        CHECK(IMP_IVS_ReleaseResult(0, out) == 0, "ReleaseResult");
        if (t == 15) {
            memset(&q, 0, sizeof(q));
            CHECK(IMP_IVS_GetParam(0, &q) == 0, "GetParam");
            CHECK(q.roiRectCnt == 4 && q.roiRect[3].p1.y == H - 1 &&
                  q.frameInfo.width == W, "GetParam layout");
            q.sense[0] = 0;          /* applied with the next frame */
            CHECK(IMP_IVS_SetParam(0, &q) == 0, "SetParam");
        }
    }
    CHECK(ones[3] > 0, "moving box not detected in its ROI");
    CHECK(ones[0] == 0 && ones[1] == 0 && ones[2] == 0,
          "motion reported outside the box's ROI (%d %d %d)",
          ones[0], ones[1], ones[2]);
    CHECK(IMP_IVS_GetParam(0, &q) == 0 && q.sense[0] == 0 && q.sense[1] == 4,
          "SetParam not applied");

    /* no new frame: polling times out */
    CHECK(IMP_IVS_PollingResult(0, 50) < 0 && errno == ETIMEDOUT,
          "PollingResult without a frame");
    CHECK(IMP_IVS_StopRecvPic(0) == 0, "StopRecvPic");
    bound = 0;
    CHECK(IMP_IVS_UnRegisterChn(0) == 0, "UnRegisterChn");
    CHECK(IMP_IVS_DestroyChn(0) == 0, "DestroyChn");
    IMP_IVS_DestroyMoveInterface(inf);
    CHECK(IMP_IVS_DestroyGroup(0) == 0, "DestroyGroup");
    t31_ivs_move_destroy(ref);
    fake_rmem_unmap(frame, fsize);
    printf("move: roi hits %d %d %d %d\n", ones[0], ones[1], ones[2], ones[3]);
}

static void test_base_move(void)
{
    const size_t fsize = (size_t)BW * ((BH + 15) & ~15) * 3 / 2;
    uint8_t *frame = map_low(fsize);
    uint8_t rec[0x428];
    IMP_IVS_BaseMoveParam p;
    IMPIVSInterface *inf;
    int t, detections = 0;

    memset(frame, 128, fsize);
    memset(&p, 0, sizeof(p));
    p.skipFrameCnt = 0;
    p.referenceNum = 1;
    p.sense = 3;
    p.frameInfo.width = BW;
    p.frameInfo.height = BH;
    CHECK(IMP_IVS_CreateGroup(0) == 0, "CreateGroup");
    inf = IMP_IVS_CreateBaseMoveInterface(&p);
    CHECK(inf && inf->paramSize == BASE_PARAM_SIZE, "base move paramSize");
    CHECK(IMP_IVS_CreateChn(1, inf) == 0, "CreateChn");
    CHECK(IMP_IVS_RegisterChn(0, 1) == 0, "RegisterChn");
    bound = 1;
    CHECK(IMP_IVS_StartRecvPic(1) == 0, "StartRecvPic");
    for (t = 0; t < 12; t++) {
        IMP_IVS_BaseMoveOutput *out = NULL;
        int64_t ts = 5000000 + t * 33333;
#if OPENIMP_IVS_BASE_MOVE_TIMESTAMP
        int64_t got;
#endif

        memset(frame, (t & 1) ? 67 : 100, (size_t)BW * BH);
        make_record(rec, frame, BW, BH, t % 4, ts);
        CHECK(feed_frame(1, rec, &redo) == 0, "base PollingResult t=%d", t);
        CHECK(IMP_IVS_GetResult(1, (void **)&out) == 0 && out,
              "base GetResult t=%d", t);
        if (!out)
            continue;
#if OPENIMP_IVS_BASE_MOVE_TIMESTAMP
        /* 0x10 on the 32-bit target (the ABI header asserts it there);
         * the host has a 64-bit data pointer in front of it */
        memcpy(&got, (uint8_t *)out + (sizeof(void *) == 4 ? 0x10 : 0x18),
               sizeof(got));
        CHECK(got == ts && out->timeStamp == ts,
              "base move timeStamp %lld, frame %lld", (long long)got,
              (long long)ts);
#endif
        CHECK(out->datalen == (BW / 8) * (BH / 8), "base move datalen");
        if (out->ret) {
            detections++;
            /* full-frame step of 33: 64 * 33 per block, truncated to 8 bit */
            CHECK(out->data && out->data[0] == (uint8_t)(64 * 33),
                  "base move block sum %d", out->data ? out->data[0] : -1);
        }
        IMP_IVS_ReleaseResult(1, out);
    }
    CHECK(detections >= 10, "base move detections %d", detections);
    CHECK(IMP_IVS_StopRecvPic(1) == 0, "StopRecvPic");
    bound = 0;
    CHECK(IMP_IVS_UnRegisterChn(1) == 0, "UnRegisterChn");
    CHECK(IMP_IVS_DestroyChn(1) == 0, "DestroyChn");
    IMP_IVS_DestroyBaseMoveInterface(inf);
    CHECK(IMP_IVS_DestroyGroup(0) == 0, "DestroyGroup");
    fake_rmem_unmap(frame, fsize);
    printf("base move: %d detections\n", detections);
}

/* #2247 (O-26): vendor T31 1.1.6 imp_set_base_move_param refuses a sense outside
 * 0..3 with -1 and keeps the old threshold (sltiu 4 -> li -1).  A threshold
 * of 0 would count sensor noise as motion: a step of 5 must stay below the
 * sense 3 threshold (10) after the refused call (ret only says a result is
 * ready; the block map must stay zero). */
static void test_base_set_param(void)
{
    enum { SW = 64, SH = 32 };
    static uint8_t a[SW * SH], c[SW * SH], data[(SW / 8) * (SH / 8)];
    IMP_IVS_BaseMoveParam p, g;
    T31IvsBaseMove *b;
    int t, ret, results = 0, nonzero = 0, bad[] = { 4, 9, -1 };
    size_t i;

    memset(a, 128, sizeof(a));
    memset(c, 133, sizeof(c));
    memset(&p, 0, sizeof(p));
    p.referenceNum = 1;
    p.sense = 3;
    p.frameInfo.width = SW;
    p.frameInfo.height = SH;
    b = t31_ivs_base_move_create(&p);
    CHECK(b != NULL, "base create");
    if (!b)
        return;
    for (i = 0; i < sizeof(bad) / sizeof(bad[0]); i++) {
        IMP_IVS_BaseMoveParam q = p;

        q.sense = bad[i];
        CHECK(t31_ivs_base_move_set_param(b, &q) == -1,
              "base set_param sense %d must fail", bad[i]);
    }
    t31_ivs_base_move_get_param(b, &g);
    CHECK(g.sense == 3, "base sense after refused set_param %d", g.sense);
    for (t = 0; t < 6; t++) {
        ret = -1;
        t31_ivs_base_move_feed(b, t31_ivs_base_move_needs_luma(b) ?
                               ((t & 1) ? c : a) : NULL, SW);
        memset(data, 0xee, sizeof(data));
        t31_ivs_base_move_run(b, data, &ret);
        if (ret) {
            results++;
            for (i = 0; i < sizeof(data); i++)
                nonzero += data[i] != 0;
        }
    }
    CHECK(results >= 4 && nonzero == 0,
          "base step 5 after refused set_param: %d results, %d moving blocks",
          results, nonzero);
    {
        IMP_IVS_BaseMoveParam q = p;

        q.sadMode = 1;
        CHECK(t31_ivs_base_move_set_param(b, &q) == -1, "base sadMode 1");
        q.sadMode = 0;
        q.sense = 0;
        CHECK(t31_ivs_base_move_set_param(b, &q) == 0, "base sense 0");
    }
    t31_ivs_base_move_destroy(b);
}

/* Frames fed back-to-back, right after ReleaseResult: the channel is marked
 * free before the result is announced, so none may be dropped (the vendor
 * order drops them). 500 frames while all CPUs are busy with load threads. */
static volatile int load_stop;

static void *load_thread(void *arg)
{
    static volatile unsigned int x;

    (void)arg;
    while (!load_stop)
        x = x + 1;
    (void)x;
    return NULL;
}

static void test_back_to_back(void)
{
    const size_t fsize = (size_t)BW * ((BH + 15) & ~15) * 3 / 2;
    uint8_t *frame = map_low(fsize);
    uint8_t rec[0x428];
    IMP_IVS_BaseMoveParam p;
    IMPIVSInterface *inf;
    pthread_t load[8];
    int nload = (int)sysconf(_SC_NPROCESSORS_ONLN), t, i, dropped = 0;

    if (nload < 2)
        nload = 2;
    if (nload > 8)
        nload = 8;
    memset(frame, 128, fsize);
    memset(&p, 0, sizeof(p));
    p.referenceNum = 1;
    p.sense = 3;
    p.frameInfo.width = BW;
    p.frameInfo.height = BH;
    CHECK(IMP_IVS_CreateGroup(0) == 0, "CreateGroup");
    inf = IMP_IVS_CreateBaseMoveInterface(&p);
    CHECK(inf && IMP_IVS_CreateChn(1, inf) == 0, "CreateChn");
    CHECK(IMP_IVS_RegisterChn(0, 1) == 0, "RegisterChn");
    bound = 1;
    CHECK(IMP_IVS_StartRecvPic(1) == 0, "StartRecvPic");
    load_stop = 0;
    for (i = 0; i < nload; i++)
        pthread_create(&load[i], NULL, load_thread, NULL);
    for (t = 0; t < 500; t++) {
        IMP_IVS_BaseMoveOutput *out = NULL;

        memset(frame, (t & 1) ? 67 : 100, (size_t)BW * BH);
        make_record(rec, frame, BW, BH, t % 4, 9000000 + t * 33333);
        openimp_t31_ivs_capture(FS_CHN, rec);       /* no retry: a drop fails */
        if (IMP_IVS_PollingResult(1, 2000) != 0) {
            dropped++;
            continue;
        }
        CHECK(IMP_IVS_GetResult(1, (void **)&out) == 0 && out &&
              out->datalen == (BW / 8) * (BH / 8), "b2b GetResult t=%d", t);
        IMP_IVS_ReleaseResult(1, out);
    }
    load_stop = 1;
    for (i = 0; i < nload; i++)
        pthread_join(load[i], NULL);
    CHECK(dropped == 0, "back-to-back: %d of 500 frames dropped busy", dropped);
    CHECK(IMP_IVS_StopRecvPic(1) == 0, "StopRecvPic");
    bound = 0;
    CHECK(IMP_IVS_UnRegisterChn(1) == 0, "UnRegisterChn");
    CHECK(IMP_IVS_DestroyChn(1) == 0, "DestroyChn");
    IMP_IVS_DestroyBaseMoveInterface(inf);
    CHECK(IMP_IVS_DestroyGroup(0) == 0, "DestroyGroup");
    fake_rmem_unmap(frame, fsize);
    printf("back-to-back: 500 frames, %d dropped\n", dropped);
}

/* One interface serves one channel: its instance (priv) is created by
 * the first CreateChn and freed by DestroyChn, so a second channel on the
 * same interface would keep using it after that. */
static void test_shared_interface(void)
{
    IMP_IVS_MoveParam p;
    IMPIVSInterface *inf;

    memset(&p, 0, sizeof(p));
    p.frameInfo.width = W;
    p.frameInfo.height = H;
    p.sense[0] = 4;
    p.roiRect[0].p1.x = W - 1;
    p.roiRect[0].p1.y = H - 1;
    p.roiRectCnt = 1;
    inf = IMP_IVS_CreateMoveInterface(&p);
    CHECK(inf != NULL, "move interface");
    if (!inf)
        return;
    CHECK(IMP_IVS_CreateChn(0, inf) == 0, "CreateChn 0");
    CHECK(IMP_IVS_CreateChn(1, inf) < 0 && errno == EBUSY,
          "CreateChn 1 with the interface of channel 0 accepted");
    CHECK(IMP_IVS_DestroyChn(0) == 0, "DestroyChn 0");
    IMP_IVS_DestroyChn(1);
    /* free again once no channel uses it */
    CHECK(IMP_IVS_CreateChn(1, inf) == 0, "CreateChn 1 after DestroyChn 0");
    CHECK(IMP_IVS_DestroyChn(1) == 0, "DestroyChn 1");
    IMP_IVS_DestroyMoveInterface(inf);
}

/* #2318 (O-02): UnRegisterChn like the vendor: 0 for a created channel in
 * no group and for a receiving one, which then leaves the group, so the
 * vendor-legal teardown without StopRecvPic first works; -1 only for a
 * channel that was not created. */
static void test_unregister_order(void)
{
    IMP_IVS_MoveParam p;
    IMPIVSInterface *inf;

    memset(&p, 0, sizeof(p));
    p.frameInfo.width = W;
    p.frameInfo.height = H;
    p.sense[0] = 4;
    p.roiRect[0].p1.x = W - 1;
    p.roiRect[0].p1.y = H - 1;
    p.roiRectCnt = 1;
    inf = IMP_IVS_CreateMoveInterface(&p);
    CHECK(inf != NULL, "move interface");
    if (!inf)
        return;
    CHECK(IMP_IVS_UnRegisterChn(5) < 0, "UnRegisterChn of a channel never created");
    CHECK(IMP_IVS_CreateGroup(0) == 0, "CreateGroup");
    CHECK(IMP_IVS_CreateChn(0, inf) == 0, "CreateChn");
    CHECK(IMP_IVS_UnRegisterChn(0) == 0, "UnRegisterChn of an unregistered channel (vendor 0)");
    CHECK(IMP_IVS_RegisterChn(0, 0) == 0, "RegisterChn");
    CHECK(IMP_IVS_StartRecvPic(0) == 0, "StartRecvPic");
    CHECK(IMP_IVS_UnRegisterChn(0) == 0, "UnRegisterChn while receiving (vendor 0)");
    CHECK(IMP_IVS_DestroyGroup(0) == 0, "DestroyGroup after UnRegisterChn");
    CHECK(IMP_IVS_StopRecvPic(0) == 0, "StopRecvPic after UnRegisterChn");
    CHECK(IMP_IVS_DestroyChn(0) == 0, "DestroyChn");
    IMP_IVS_DestroyMoveInterface(inf);
}

/* #2317 (O-01): StartRecvPic like the vendor: 0 for a created channel that
 * is not registered yet; no result until RegisterChn, then frames flow. */
static void test_start_before_register(void)
{
    const size_t fsize = (size_t)W * ((H + 15) & ~15) * 3 / 2;
    uint8_t *frame = map_low(fsize);
    uint8_t rec[0x428];
    IMP_IVS_MoveParam p;
    IMPIVSInterface *inf;
    IMP_IVS_MoveOutput *out = NULL;

    memset(frame, 128, fsize);
    memset(&p, 0, sizeof(p));
    p.frameInfo.width = W;
    p.frameInfo.height = H;
    p.sense[0] = 4;
    p.roiRect[0].p1.x = W - 1;
    p.roiRect[0].p1.y = H - 1;
    p.roiRectCnt = 1;
    inf = IMP_IVS_CreateMoveInterface(&p);
    CHECK(inf != NULL, "move interface");
    if (!inf) {
        fake_rmem_unmap(frame, fsize);
        return;
    }
    CHECK(IMP_IVS_StartRecvPic(6) < 0, "StartRecvPic of a channel never created");
    CHECK(IMP_IVS_CreateGroup(0) == 0, "CreateGroup");
    CHECK(IMP_IVS_CreateChn(0, inf) == 0, "CreateChn");
    bound = 1;
    CHECK(IMP_IVS_StartRecvPic(0) == 0, "StartRecvPic before RegisterChn (vendor 0)");
    CHECK(IMP_IVS_StartRecvPic(0) == 0, "StartRecvPic twice (vendor logs, 0)");
    make_record(rec, frame, W, H, 0, 2000000);
    openimp_t31_ivs_capture(FS_CHN, rec);
    CHECK(IMP_IVS_PollingResult(0, 50) < 0, "result without RegisterChn");
    CHECK(IMP_IVS_RegisterChn(0, 0) == 0, "RegisterChn after StartRecvPic");
    make_record(rec, frame, W, H, 1, 2040000);
    CHECK(feed_frame(0, rec, &redo) == 0, "PollingResult after RegisterChn");
    CHECK(IMP_IVS_GetResult(0, (void **)&out) == 0 && out, "GetResult");
    if (out)
        CHECK(IMP_IVS_ReleaseResult(0, out) == 0, "ReleaseResult");
    CHECK(IMP_IVS_StopRecvPic(0) == 0, "StopRecvPic");
    bound = 0;
    CHECK(IMP_IVS_UnRegisterChn(0) == 0, "UnRegisterChn");
    CHECK(IMP_IVS_DestroyChn(0) == 0, "DestroyChn");
    CHECK(IMP_IVS_DestroyGroup(0) == 0, "DestroyGroup");
    IMP_IVS_DestroyMoveInterface(inf);
    fake_rmem_unmap(frame, fsize);
}

/* #1194: a foreign interface that asks for a format other than NV12 is
 * refused at CreateChn (no silent NV12); NV12 and unset (0) stay accepted. */
static int fx_pre(IMPIVSInterface *inf, T31IVSFrameInfo *frame)
{
    (void)inf;
    (void)frame;
    return 0;
}

static void test_foreign_pixfmt(void)
{
    static const uint32_t refused[] = { 1, 2, 12, 15, 34, 0x7fffffff };
    IMPIVSInterface f;
    size_t i;

    for (i = 0; i < sizeof(refused) / sizeof(refused[0]); i++) {
        memset(&f, 0, sizeof(f));
        f.preProcessSync = fx_pre;
        f.pixfmt = refused[i];
        errno = 0;
        CHECK(IMP_IVS_CreateChn(3, &f) < 0 && errno == ENOTSUP,
              "foreign interface with a pixfmt other than NV12 refused");
        CHECK(IMP_IVS_DestroyChn(3) != 0, "refused channel was not created");
    }
    for (i = 0; i < 2; i++) {
        memset(&f, 0, sizeof(f));
        f.preProcessSync = fx_pre;
        f.pixfmt = i ? 10 : 0;
        CHECK(IMP_IVS_CreateChn(3, &f) == 0,
              "foreign interface with NV12 / unset pixfmt accepted");
        CHECK(IMP_IVS_DestroyChn(3) == 0, "DestroyChn foreign");
    }
}

int main(void)
{
    /* compares against the vendor algorithm: motion v2 is on by default */
    setenv("OPENIMP_MOTION_V2", "0", 1);
    test_move();
    test_base_move();
    test_base_set_param();
    test_shared_interface();
    test_foreign_pixfmt();
    test_unregister_order();
    test_start_before_register();
    test_back_to_back();
    if (failures) {
        fprintf(stderr, "%d check(s) failed\n", failures);
        return 1;
    }
    printf("%s IVS framework: all checks passed\n", ABI_NAME);
    return 0;
}
