/*
 * p2_rc_mode_test - T31 rate-control modes through the P2 encoder API.
 *
 * CappedVBR (4) and CappedQuality (8) run the codec's VBR with the OEM PSNR
 * cap: CreateChn and SetChnAttrRcMode hand the mode and uMaxPSNR to
 * AL_Codec_Encode_SetRcQualityCap, iIPDelta reaches the codec as for VBR,
 * GetChnAttrRcMode returns the attribute as given (the OEM returns its
 * stored copy).  Other modes clear the cap.
 *
 * Builds src/t40/openimp_p2_encoder.c (T31) against a stub codec.
 */
#define _GNU_SOURCE
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <imp/imp_encoder.h>
#include <imp/imp_system.h>
#include "dma_alloc.h"

static int failures;

#define CHECK(cond, ...) do {                                           \
        if (!(cond)) {                                                  \
            failures++;                                                 \
            fprintf(stderr, "FAIL %s:%d: ", __FILE__, __LINE__);        \
            fprintf(stderr, __VA_ARGS__);                               \
            fputc('\n', stderr);                                        \
        }                                                               \
    } while (0)

/* ---- fake FrameSource: one frame record per channel, always ready ---- */

typedef struct {
    int32_t index;
    int32_t pool_index;
    uint32_t width;
    uint32_t height;
    uint32_t pixel_format;
    uint32_t size;
    uint32_t physical_address;
    uint32_t virtual_address;
    int64_t timestamp;
} FakeFrame;

static FakeFrame fs_frames[4];
static uint8_t fs_pixels[4][640 * 368 * 3 / 2];
static int fs_gets[4];
static int fs_outstanding[4];

int IMP_FrameSource_GetFrame(int chn, void **frame);
int VBMGetFrame(int chn, void **frame) { return IMP_FrameSource_GetFrame(chn, frame); }

int IMP_FrameSource_GetFrame(int chn, void **frame)
{
    if (chn < 0 || chn >= 4 || fs_outstanding[chn])
        return -1;
    fs_frames[chn].width = 640;
    fs_frames[chn].height = 360;
    fs_frames[chn].pixel_format = 0x3231564e;
    fs_frames[chn].size = sizeof(fs_pixels[chn]);
    fs_frames[chn].virtual_address = (uint32_t)(uintptr_t)fs_pixels[chn];
    fs_frames[chn].timestamp++;
    fs_gets[chn]++;
    fs_outstanding[chn] = 1;
    *frame = &fs_frames[chn];
    return 0;
}

int IMP_FrameSource_ReleaseFrame(int chn, void *frame)
{
    if (chn < 0 || chn >= 4 || frame != &fs_frames[chn])
        return -1;
    fs_outstanding[chn] = 0;
    return 0;
}

unsigned int VBMReadySequence(int chn) { (void)chn; return 0; }
int VBMWaitReady(int chn, unsigned int seq, uint32_t us)
{
    (void)chn; (void)seq; (void)us;
    return 0;
}
void VBMWakeReaders(int chn) { (void)chn; }
unsigned int VBMReadyTag(int chn) { (void)chn; return 0; }
int VBMExpireReadyUpTo(int chn, unsigned int tag) { (void)chn; (void)tag; return 0; }
int OpenIMP_T31_HwJpegActive(void) { return 0; }
int openimp_t31_osd_apply(int group, void *frame) { (void)group; (void)frame; return 0; }
int openimp_t31_osd_apply_ex(int group, void *frame, unsigned int flags)
{ (void)group; (void)frame; (void)flags; return 0; }

int DMA_AllocDescriptor(IMPDMABufferInfo *info, int size, const char *tag)
{
    (void)info; (void)size; (void)tag;
    return -1;                  /* JPEG copies stay in normal memory */
}
int DMA_FreePhys(uint32_t phys) { (void)phys; return 0; }
int DMA_RmemFlushCache(void *virt, uint32_t size, int dir)
{
    (void)virt; (void)size; (void)dir;
    return 0;
}

/* ---- stub codec: Process records the frame, GetStream returns one ---- */

/* the codec's stream record (P2HWStream) */
typedef struct {
    uint32_t phys_addr;
    uint32_t virt_addr;
    uint32_t length;
    uint64_t timestamp;
    uint32_t frame_type;
    uint32_t slice_type;
    uint32_t reserved[8];
} StubStream;

typedef struct {
    int pending;
    int encoded;
    int skip_allowed;
    int skipped;
    StubStream hw;
    char jpeg[32];
} StubCodec;

/* stub_streams: GetStream hands out jpeg[] (non-PIE build: the 32-bit
 * stream addresses hold the pointers); stub_busy: a JPEG that may be
 * skipped is (AL_Codec_Encode_SetJpegSkip) */
static int stub_streams;
static int stub_busy;
static int stub_released;       /* streams given back to the codec */

#define POOL_STUB_CODEC
#include "../pool_stub.h"

int AL_Codec_Encode_Create(void **codec, void *params)
{
    (void)params;
    *codec = calloc(1, sizeof(StubCodec));
    return *codec ? 0 : -1;
}
int AL_Codec_Encode_Destroy(void *codec) { free(codec); return 0; }
int AL_Codec_Encode_Process(void *codec, void *frame, void *user)
{
    StubCodec *c = codec;

    (void)user;
    if (!frame)
        return -1;
    if (stub_busy && c->skip_allowed) {
        c->skipped = 1;
        return -1;
    }
    c->pending = 1;
    c->encoded++;
    return 0;
}
int AL_Codec_Encode_GetStream(void *codec, void **stream, void **user)
{
    StubCodec *c = codec;

    if (!c->pending)
        return 1;
    c->pending = 0;
    *user = NULL;
    if (!stub_streams) {
        *stream = NULL;         /* nothing to hand out: PollingStream's
                                   frame reached the codec, that is all
                                   the source checks need */
        return 0;
    }
    snprintf(c->jpeg, sizeof(c->jpeg), "JPEG#%d", c->encoded);
    memset(&c->hw, 0, sizeof(c->hw));
    c->hw.virt_addr = (uint32_t)(uintptr_t)c->jpeg;
    c->hw.length = (uint32_t)strlen(c->jpeg) + 1u;
    *stream = &c->hw;
    return 0;
}
int AL_Codec_Encode_ReleaseStream(void *codec, void *stream, void *user)
{
    StubCodec *c = codec;

    (void)user;
    if (stream != &c->hw)
        return -1;
    stub_released++;
    return 0;
}
int AL_Codec_Encode_SetJpegSrcPitch(void *codec, uint32_t pitch)
{
    (void)codec;
    (void)pitch;
    return 0;
}

int AL_Codec_Encode_SetJpegSkip(void *codec, int allow)
{
    StubCodec *c = codec;

    c->skip_allowed = allow;
    c->skipped = 0;
    return 0;
}
int AL_Codec_Encode_JpegSkipped(void *codec)
{
    return ((StubCodec *)codec)->skipped;
}
#define STUB0(name) int name(void *codec) { (void)codec; return 0; }
#define STUB1(name, t) int name(void *codec, t a) { (void)codec; (void)a; return 0; }
STUB0(AL_Codec_Encode_RequestIDR)
STUB0(AL_Codec_Encode_RestartGop)
STUB1(AL_Codec_Encode_SetBitRate, int)
int AL_Codec_Encode_SetFisheye(void *c, int e) { (void)c; (void)e; return 0; }
int openimp_t31_enc_fisheye(int c) { (void)c; return 0; }
STUB1(AL_Codec_Encode_SetEntropyMode, int)
STUB1(AL_Codec_Encode_SetGopLength, int)
STUB1(AL_Codec_Encode_SetJpegQuality, int)
static int setqp_calls, setqp_value;
int AL_Codec_Encode_SetQp(void *c, void *qp)
{
    (void)c;
    setqp_calls++;
    setqp_value = (int)((const IMPEncoderQp *)qp)->qp_p;
    return 0;
}
STUB1(AL_Codec_Encode_SetStreamBufferCount, int)
STUB1(AL_Codec_Encode_SetStreamBufferSize, int)
int AL_Codec_Encode_GetSrcStreamCntAndSize(void *codec, int *cnt, int *size)
{ (void)codec; (void)cnt; (void)size; return -1; }
int AL_Codec_Encode_SetDefaultParam(void *params) { (void)params; return 0; }
int AL_Codec_Encode_SetFrameRate(void *c, int a, int b) { (void)c; (void)a; (void)b; return 0; }
int AL_Codec_Encode_SetGopParam(void *c, void *p) { (void)c; (void)p; return 0; }
int AL_Codec_Encode_SetQpBounds(void *c, int a, int b) { (void)c; (void)a; (void)b; return 0; }


/* ---- recorded rate-control calls ---- */
static int cap_calls;
static int cap_mode = -1;
static unsigned int cap_psnr;
static int ip_delta_calls;
static int ip_delta;
static int rc_param_calls;
static unsigned int rc_param_mode;
static unsigned int rc_param_target;
static unsigned int rc_param_max;
static int rc_param_init_qp;

int AL_Codec_Encode_SetRcQualityCap(void *c, int mode, unsigned int psnr)
{
    (void)c;
    cap_calls++;
    cap_mode = mode;
    cap_psnr = psnr;
    return 0;
}
int AL_Codec_Encode_SetQpIPDelta(void *c, int a)
{
    (void)c;
    ip_delta_calls++;
    ip_delta = a;
    return 0;
}
#if defined(PLATFORM_T31)
static uint32_t maxpic_bits;
int AL_Codec_Encode_SetMaxPictureSizeT31(void *c, uint32_t b) { (void)c; maxpic_bits = b; return 0; }
#endif
int AL_Codec_Encode_SetRcParam(void *c, void *p)
{
    IMPEncoderRcAttr *rc = p;

    (void)c;
    rc_param_calls++;
    rc_param_mode = rc->attrRcMode.rcMode;
    rc_param_target = rc->attrRcMode.attrCappedVbr.uTargetBitRate;
    rc_param_max = rc->attrRcMode.attrCappedVbr.uMaxBitRate;
    rc_param_init_qp = rc->attrRcMode.rcMode == IMP_ENC_RC_MODE_CBR
        ? rc->attrRcMode.attrCbr.iInitialQP : 0;
    return 0;
}

/* ---- test ---- */

static void make_attr(IMPEncoderCHNAttr *attr, IMPEncoderRcMode mode)
{
    memset(attr, 0, sizeof(*attr));
    attr->encAttr.profile = IMP_ENC_PROFILE_AVC_HIGH;
    attr->encAttr.uWidth = 640;
    attr->encAttr.uHeight = 360;
    attr->rcAttr.outFrmRate.frmRateNum = 25;
    attr->rcAttr.outFrmRate.frmRateDen = 1;
    attr->gopAttr.uGopLength = 50;
    attr->rcAttr.attrRcMode.rcMode = mode;
    attr->rcAttr.attrRcMode.attrCappedVbr.uTargetBitRate = 1500;
    attr->rcAttr.attrRcMode.attrCappedVbr.uMaxBitRate = 2500;
    attr->rcAttr.attrRcMode.attrCappedVbr.iInitialQP = -1;
    attr->rcAttr.attrRcMode.attrCappedVbr.iMinQP = 22;
    attr->rcAttr.attrRcMode.attrCappedVbr.iMaxQP = 48;
    attr->rcAttr.attrRcMode.attrCappedVbr.iIPDelta = -2;
    attr->rcAttr.attrRcMode.attrCappedVbr.uMaxPictureSize = 2500;
    if (mode == IMP_ENC_RC_MODE_CAPPED_VBR ||
        mode == IMP_ENC_RC_MODE_CAPPED_QUALITY)
        attr->rcAttr.attrRcMode.attrCappedVbr.uMaxPSNR = 42;
}

/* #2358: the GOP length channel 6 has in effect */
static int gop6(void)
{
    IMPEncoderGopAttr g;

    memset(&g, 0, sizeof(g));
    return IMP_Encoder_GetChnGopAttr(6, &g) == 0 ? (int)g.uGopLength : -1;
}

int main(void)
{
    IMPEncoderCHNAttr attr;
    IMPEncoderAttrRcMode mode;
    static const IMPEncoderRcMode capped[] = {
        IMP_ENC_RC_MODE_CAPPED_VBR, IMP_ENC_RC_MODE_CAPPED_QUALITY
    };
    unsigned int i;

    CHECK(IMP_Encoder_CreateGroup(0) == 0, "group");
    for (i = 0; i < 2; i++) {
        int chn = (int)i;

        cap_calls = ip_delta_calls = 0;
        make_attr(&attr, capped[i]);
        CHECK(IMP_Encoder_CreateChn(chn, &attr) == 0, "CreateChn mode %d",
              capped[i]);
        CHECK(cap_calls == 1 && cap_mode == (int)capped[i] &&
              cap_psnr == 42u, "mode %d: cap calls %d mode %d psnr %u",
              capped[i], cap_calls, cap_mode, cap_psnr);
        CHECK(ip_delta_calls == 1 && ip_delta == -2,
              "mode %d: iIPDelta not passed (%d calls, %d)", capped[i],
              ip_delta_calls, ip_delta);
        memset(&mode, 0, sizeof(mode));
        CHECK(IMP_Encoder_GetChnAttrRcMode(chn, &mode) == 0 &&
              mode.rcMode == capped[i] &&
              mode.attrCappedVbr.uMaxPSNR == 42 &&
              mode.attrCappedVbr.uTargetBitRate == 1500 &&
              mode.attrCappedVbr.uMaxBitRate == 2500 &&
              mode.attrCappedVbr.iMinQP == 22 &&
              mode.attrCappedVbr.iMaxQP == 48,
              "mode %d read back as %d psnr %u", capped[i], mode.rcMode,
              mode.attrCappedVbr.uMaxPSNR);
    }

    /* #604: CBR iInitialQP -1 reaches the codec as the vendor 1.1.6
     * bits-per-pixel QP (ComputeRCParam 0x449dc; .26 capture 360p 384 kbit
     * 15 fps: first IDR QP 28), not as the normalised 26 */
    make_attr(&attr, IMP_ENC_RC_MODE_CBR);
    attr.rcAttr.outFrmRate.frmRateNum = 15;
    attr.rcAttr.attrRcMode.attrCbr.uTargetBitRate = 384;
    attr.rcAttr.attrRcMode.attrCbr.iInitialQP = -1;
    attr.rcAttr.attrRcMode.attrCbr.iMinQP = 20;
    attr.rcAttr.attrRcMode.attrCbr.iMaxQP = 45;
    rc_param_calls = 0;
    rc_param_init_qp = 0;
    CHECK(IMP_Encoder_CreateChn(3, &attr) == 0, "CreateChn CBR");
    CHECK(rc_param_calls == 1 && rc_param_init_qp == 28,
          "CBR start QP %d (%d rc calls), vendor 28", rc_param_init_qp,
          rc_param_calls);

    /* run time: a new cap, then CBR clears it */
    mode.rcMode = IMP_ENC_RC_MODE_CAPPED_QUALITY;
    mode.attrCappedQuality.uMaxPSNR = 38;
    cap_calls = rc_param_calls = 0;
    CHECK(IMP_Encoder_SetChnAttrRcMode(1, &mode) == 0, "SetChnAttrRcMode");
    CHECK(rc_param_calls == 1 && rc_param_mode == IMP_ENC_RC_MODE_CAPPED_QUALITY
          && rc_param_target == 1500000u && rc_param_max == 2500000u,
          "codec rc %u target %u max %u", rc_param_mode, rc_param_target,
          rc_param_max);
    CHECK(cap_calls == 1 && cap_mode == IMP_ENC_RC_MODE_CAPPED_QUALITY &&
          cap_psnr == 38u, "run-time cap %d/%u", cap_mode, cap_psnr);
    memset(&mode, 0, sizeof(mode));
    CHECK(IMP_Encoder_GetChnAttrRcMode(1, &mode) == 0 &&
          mode.attrCappedQuality.uMaxPSNR == 38, "run-time read-back");

    memset(&mode, 0, sizeof(mode));
    mode.rcMode = IMP_ENC_RC_MODE_CBR;
    mode.attrCbr.uTargetBitRate = 1000;
    mode.attrCbr.iMinQP = 20;
    mode.attrCbr.iMaxQP = 45;
    cap_calls = 0;
    CHECK(IMP_Encoder_SetChnAttrRcMode(1, &mode) == 0 && cap_calls == 1 &&
          cap_mode == IMP_ENC_RC_MODE_CBR, "CBR does not clear the cap");

    /* #2358 (review E1b-46): a refused call keeps the stored mode (vendor
     * T40 1.3.1 0x6b40 copies it only after SetRcParam succeeded) */
    {
        IMPEncoderAttrRcMode bad, back;

        memset(&bad, 0, sizeof(bad));
        bad.rcMode = (IMPEncoderRcMode)99;
        bad.attrCbr.uTargetBitRate = 777;
        CHECK(IMP_Encoder_SetChnAttrRcMode(1, &bad) == -1, "rcMode 99 refused");
        memset(&back, 0, sizeof(back));
        CHECK(IMP_Encoder_GetChnAttrRcMode(1, &back) == 0 &&
              back.rcMode == IMP_ENC_RC_MODE_CBR &&
              back.attrCbr.uTargetBitRate == 1000,
              "#2358 refused rcMode stored: read-back mode %d target %u (want CBR 1000)",
              (int)back.rcMode, back.attrCbr.uTargetBitRate);
    }

    /* a VBR channel hands its mode over too (the codec clears the cap) */
    cap_calls = 0;
    make_attr(&attr, IMP_ENC_RC_MODE_VBR);
    CHECK(IMP_Encoder_CreateChn(2, &attr) == 0 && cap_calls == 1 &&
          cap_mode == IMP_ENC_RC_MODE_VBR, "VBR CreateChn cap call");

    /* ABI: the T31 1.1.6 vendor IMPEncoderChnAttr is 112 bytes (encAttr 0,
     * rcAttr 0x2c, gopAttr 0x58).  GetChnAttr and SetDefaultParam must not
     * write past it into the caller's stack. */
    {
        /* a caller's vendor-sized (112 byte) struct followed by a guard */
        struct {
            uint8_t attr[112] __attribute__((aligned(8)));
            uint8_t guard[16];
        } v;
        unsigned int g;
        int clean = 1;

        CHECK(sizeof(IMPEncoderChnAttr) == 112, "T31 ChnAttr size %zu",
              sizeof(IMPEncoderChnAttr));
        CHECK(offsetof(IMPEncoderChnAttr, rcAttr) == 0x2c &&
              offsetof(IMPEncoderChnAttr, gopAttr) == 0x58,
              "T31 ChnAttr offsets");
        memset(v.guard, 0xa5, sizeof(v.guard));
        CHECK(IMP_Encoder_GetChnAttr(0, (IMPEncoderChnAttr *)v.attr) == 0, "GetChnAttr");
        for (g = 0; g < sizeof(v.guard); g++)
            clean &= v.guard[g] == 0xa5;
        CHECK(clean, "GetChnAttr wrote past the 112-byte struct");
        memset(v.guard, 0xa5, sizeof(v.guard));
        CHECK(IMP_Encoder_SetDefaultParam((IMPEncoderChnAttr *)v.attr,
                                          IMP_ENC_PROFILE_AVC_HIGH,
                                          IMP_ENC_RC_MODE_CBR, 1920, 1080,
                                          25, 1, 50, 1, -1, 3000) == 0,
              "SetDefaultParam");
        clean = 1;
        for (g = 0; g < sizeof(v.guard); g++)
            clean &= v.guard[g] == 0xa5;
        CHECK(clean, "SetDefaultParam wrote past the 112-byte struct");
    }

    /* SetDefaultParam: the OEM default cap is 42 dB */
    CHECK(IMP_Encoder_SetDefaultParam(&attr, IMP_ENC_PROFILE_AVC_HIGH,
                                      IMP_ENC_RC_MODE_CAPPED_QUALITY, 1920,
                                      1080, 25, 1, 50, 1, -1, 3000) == 0 &&
          attr.rcAttr.attrRcMode.rcMode == IMP_ENC_RC_MODE_CAPPED_QUALITY &&
          attr.rcAttr.attrRcMode.attrCappedQuality.uMaxPSNR == 42 &&
          attr.rcAttr.attrRcMode.attrCappedQuality.uTargetBitRate == 3000,
          "SetDefaultParam CappedQuality psnr %u",
          attr.rcAttr.attrRcMode.attrCappedQuality.uMaxPSNR);
    CHECK(IMP_Encoder_SetDefaultParam(&attr, IMP_ENC_PROFILE_AVC_HIGH,
                                      IMP_ENC_RC_MODE_VBR, 1920, 1080, 25, 1,
                                      50, 1, -1, 3000) == 0 &&
          attr.rcAttr.attrRcMode.attrCappedVbr.uMaxPSNR == 0,
          "SetDefaultParam VBR sets a cap");

    /* SetDefaultParam rc fields as the OEM T31 1.1.6 (0x831a0) */
    {
        const IMPEncoderAttrVbr *v = &attr.rcAttr.attrRcMode.attrVbr;
        const IMPEncoderAttrCbr *c = &attr.rcAttr.attrRcMode.attrCbr;

        CHECK(IMP_Encoder_SetDefaultParam(&attr, IMP_ENC_PROFILE_AVC_HIGH,
                                          IMP_ENC_RC_MODE_VBR, 1920, 1080,
                                          25, 1, 50, 1, 30, 3000) == 0 &&
              v->uTargetBitRate == 3000 && v->uMaxBitRate == 4000 &&
              v->iInitialQP == 30 && v->iMinQP == 15 && v->iMaxQP == 48 &&
              v->iIPDelta == -1 && v->iPBDelta == -1 &&
              v->eRcOptions == 1 && v->uMaxPictureSize == 6000 &&
              attr.rcAttr.attrRcMode.attrCappedVbr.uMaxPSNR == 0,
              "SetDefaultParam VBR max %u qp %d/%d/%d pb %d opt %u pic %u",
              v->uMaxBitRate, v->iInitialQP, v->iMinQP, v->iMaxQP,
              v->iPBDelta, v->eRcOptions, v->uMaxPictureSize);
        CHECK(IMP_Encoder_SetDefaultParam(&attr, IMP_ENC_PROFILE_AVC_HIGH,
                                          IMP_ENC_RC_MODE_CAPPED_VBR, 1920,
                                          1080, 25, 1, 50, 1, -1, 1000) == 0 &&
              v->uMaxBitRate == 1333 && v->iInitialQP == -1 &&
              attr.rcAttr.attrRcMode.attrCappedVbr.uMaxPSNR == 42 && v->uMaxPictureSize == 2000,
              "SetDefaultParam CappedVBR max %u qp %d", v->uMaxBitRate,
              v->iInitialQP);
        CHECK(IMP_Encoder_SetDefaultParam(&attr, IMP_ENC_PROFILE_HEVC_MAIN,
                                          IMP_ENC_RC_MODE_CBR, 1920, 1080,
                                          25, 1, 50, 1, -1, 2000) == 0 &&
              c->uTargetBitRate == 2000 && c->iInitialQP == -1 &&
              c->iMinQP == 15 && c->iMaxQP == 48 && c->iIPDelta == -1 &&
              c->iPBDelta == -1 && c->eRcOptions == 1 &&
              c->uMaxPictureSize == 4000,
              "SetDefaultParam CBR qp %d/%d/%d pb %d opt %u pic %u",
              c->iInitialQP, c->iMinQP, c->iMaxQP, c->iPBDelta,
              c->eRcOptions, c->uMaxPictureSize);
    }

    /* #604: CreateChn raises uMaxPictureSize to the vendor 1.1.6 resolution
     * floor (0x83890/0x83de4): 1080p 1352, 1440p 1602, 720p 1000, 360p 624;
     * GetChnAttr reads it back, the EP3 base gets it * 1000, the caller's
     * struct stays as given.  Device 2026-12-01 (vendor GetChnAttr): CBR 500
     * and 250 at 1080p -> 1352, VBR 1000 -> 2000 (above the floor). */
    {
        static const struct {
            IMPEncoderRcMode mode;
            uint16_t w, h;
            uint32_t rate, want;
        } fl[] = {
            { IMP_ENC_RC_MODE_CBR, 1920, 1080, 500, 1352 },
            { IMP_ENC_RC_MODE_CBR, 1920, 1080, 250, 1352 },
            { IMP_ENC_RC_MODE_CBR, 1920, 1080, 1000, 2000 },
            { IMP_ENC_RC_MODE_CBR, 2560, 1440, 500, 1602 },
            { IMP_ENC_RC_MODE_CBR, 1280, 720, 300, 1000 },
            { IMP_ENC_RC_MODE_CBR, 640, 360, 200, 624 },
            { IMP_ENC_RC_MODE_VBR, 1920, 1080, 500, 1352 },
            { IMP_ENC_RC_MODE_VBR, 1920, 1080, 1000, 2000 },
            { IMP_ENC_RC_MODE_CAPPED_VBR, 1920, 1080, 400, 1352 },
            { IMP_ENC_RC_MODE_CAPPED_QUALITY, 640, 480, 200, 676 },
        };
        size_t i;

        for (i = 0; i < sizeof(fl) / sizeof(fl[0]); i++) {
            IMPEncoderCHNAttr got;
            uint32_t given;

            CHECK(IMP_Encoder_SetDefaultParam(&attr, IMP_ENC_PROFILE_AVC_HIGH,
                                              fl[i].mode, fl[i].w, fl[i].h,
                                              15, 1, 15, 1, -1,
                                              fl[i].rate) == 0,
                  "floor %zu SetDefaultParam", i);
            given = fl[i].mode == IMP_ENC_RC_MODE_CBR ?
                        attr.rcAttr.attrRcMode.attrCbr.uMaxPictureSize :
                        attr.rcAttr.attrRcMode.attrVbr.uMaxPictureSize;
            maxpic_bits = 0;
            CHECK(IMP_Encoder_CreateChn(5, &attr) == 0, "floor %zu CreateChn", i);
            memset(&got, 0, sizeof(got));
            CHECK(IMP_Encoder_GetChnAttr(5, (IMPEncoderChnAttr *)&got) == 0, "floor %zu GetChnAttr", i);
            {
                uint32_t rb = fl[i].mode == IMP_ENC_RC_MODE_CBR ?
                                  got.rcAttr.attrRcMode.attrCbr.uMaxPictureSize :
                                  got.rcAttr.attrRcMode.attrVbr.uMaxPictureSize;
                uint32_t now = fl[i].mode == IMP_ENC_RC_MODE_CBR ?
                                   attr.rcAttr.attrRcMode.attrCbr.uMaxPictureSize :
                                   attr.rcAttr.attrRcMode.attrVbr.uMaxPictureSize;

                CHECK(rb == fl[i].want && maxpic_bits == fl[i].want * 1000u &&
                      now == given,
                      "floor %zu: %ux%u mode %d rate %u: read-back %u EP3 base %u "
                      "(want %u), caller %u -> %u", i, fl[i].w, fl[i].h,
                      (int)fl[i].mode, fl[i].rate, rb, maxpic_bits,
                      fl[i].want, given, now);
            }
            CHECK(IMP_Encoder_DestroyChn(5) == 0, "floor %zu DestroyChn", i);
        }
    }

    /* API boundary: a bad handle or NULL pointer is -1 (one limited log
     * line), never a crash, and does not disturb the channel table. */
    {
        IMPEncoderCHNAttr bad_attr;
        IMPEncoderStream bad_stream;
        int bad_value = 0;

        memset(&bad_attr, 0, sizeof(bad_attr));
        memset(&bad_stream, 0, sizeof(bad_stream));
        CHECK(IMP_Encoder_CreateChn(-1, &bad_attr) == -1, "CreateChn(-1)");
        CHECK(IMP_Encoder_CreateChn(4096, &bad_attr) == -1, "CreateChn(4096)");
        CHECK(IMP_Encoder_CreateChn(0, NULL) == -1, "CreateChn(NULL)");
        CHECK(IMP_Encoder_GetStream(-5, &bad_stream, 0) == -1, "GetStream(-5)");
        CHECK(IMP_Encoder_GetStream(0, NULL, 0) == -1, "GetStream(NULL)");
        CHECK(IMP_Encoder_ReleaseStream(0, NULL) == -1, "ReleaseStream(NULL)");
        CHECK(IMP_Encoder_ReleaseStream(99999, &bad_stream) == -1,
              "ReleaseStream(99999)");
        CHECK(IMP_Encoder_StartRecvPic(-1) == -1, "StartRecvPic(-1)");
        CHECK(IMP_Encoder_StopRecvPic(1 << 20) == -1, "StopRecvPic(huge)");
        CHECK(IMP_Encoder_PollingStream(-1, 10) == -1, "PollingStream(-1)");
        CHECK(IMP_Encoder_DestroyChn(-1) == -1, "DestroyChn(-1)");
        CHECK(IMP_Encoder_CreateGroup(-1) == -1, "CreateGroup(-1)");
        CHECK(IMP_Encoder_RegisterChn(-1, 0) == -1, "RegisterChn(-1,0)");
        CHECK(IMP_Encoder_GetMaxStreamCnt(0, NULL) == -1, "GetMaxStreamCnt(NULL)");
        CHECK(IMP_Encoder_GetMaxStreamCnt(-1, &bad_value) == -1,
              "GetMaxStreamCnt(-1)");
    }

    /* #2358 (review E1b-47): after SetChnFrmRate the GOP math runs with the
     * reduced rate (vendor 1.1.6 c_reduce_fraction 0x12dc, stored at +232 /
     * +236); GOP 16 at 15/3: 21 (5/1), not 20 (15/3 in float) */
    {
        IMPEncoderFrmRate r = { 15, 3 };

        make_attr(&attr, IMP_ENC_RC_MODE_CBR);
        CHECK(IMP_Encoder_CreateChn(6, &attr) == 0, "#2358 CreateChn");
        CHECK(IMP_Encoder_SetChnFrmRate(6, &r) == 0 && gop6() == 10,
              "#2358 rate 25 -> 15/3: gop %d, want 10", gop6());
        CHECK(IMP_Encoder_SetChnGopLength(6, 16) == 0 && gop6() == 21,
              "#2358 GOP 16 at 15/3 after SetChnFrmRate: %d, vendor 21 (reduced 5/1)", gop6());
        CHECK(IMP_Encoder_DestroyChn(6) == 0, "#2358 DestroyChn");
        /* before any SetChnFrmRate the CreateChn pair stays as stored */
        attr.rcAttr.outFrmRate.frmRateNum = 15;
        attr.rcAttr.outFrmRate.frmRateDen = 3;
        CHECK(IMP_Encoder_CreateChn(6, &attr) == 0, "#2358 CreateChn 15/3");
        CHECK(IMP_Encoder_SetChnGopLength(6, 16) == 0 && gop6() == 20,
              "#2358 GOP 16 at created 15/3: %d, want 20 (as stored)", gop6());
        CHECK(IMP_Encoder_DestroyChn(6) == 0, "#2358 DestroyChn 2");
    }

    /* #2372 (E1b-58), beyond vendor 6.x (#2372): SetChnQp / SetChnQpIPDelta
     * act on a FIXQP channel (vendor 1.1.6 0x8774 / 0x8b6c: return 0, no
     * codec call) and take 0..51 (vendor AL_Common_Encoder_SetQP 0x28a4:
     * iMinQP..iMaxQP, capped modes -1) */
    make_attr(&attr, IMP_ENC_RC_MODE_FIXQP);
    CHECK(IMP_Encoder_CreateChn(7, &attr) == 0, "#2372 CreateChn FIXQP");
    setqp_calls = ip_delta_calls = 0;
    CHECK(IMP_Encoder_SetChnQp(7, 40) == 0 && setqp_calls == 1 &&
          setqp_value == 40, "#2372 FIXQP SetChnQp(40): %d calls, qp %d",
          setqp_calls, setqp_value);
    CHECK(IMP_Encoder_SetChnQp(7, 52) == -1 && setqp_calls == 1,
          "#2372 SetChnQp(52) refused");
    CHECK(IMP_Encoder_SetChnQpIPDelta(7, 3) == 0 && ip_delta_calls == 1 &&
          ip_delta == 3, "#2372 FIXQP SetChnQpIPDelta(3): %d calls, %d",
          ip_delta_calls, ip_delta);
    CHECK(IMP_Encoder_DestroyChn(7) == 0, "#2372 DestroyChn");

    if (failures) {
        fprintf(stderr, "p2 rc mode: %d check(s) failed\n", failures);
        return 1;
    }
    printf("p2 rc mode tests passed\n");
    return 0;
}

int AL_Codec_Encode_SetRoiAttr(void *c, const void *r) { (void)c; (void)r; return 0; }
