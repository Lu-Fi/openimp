/*
 * p2_t30_enc_test - T30 IMP_Encoder_Get/SetChnROI and Get/SetSuperFrameCfg
 * through the P2 API (src/t40/openimp_p2_encoder.c against a stub codec),
 * the values of the vendor T30 1.0.5 libimp (camera A/B audit/t30/b1-all,
 * disassembly: IMP_Encoder_SetChnROI 0xc1ec0, GetChnROI 0xc22e8,
 * SetSuperFrameCfg 0xc4c60, GetSuperFrameCfg 0xc4eb8); Get/SetChnCrop and
 * SetPadFrameAttr/PadFrame (2026-11-11, #308: 0xc0b18/0xc0de0, 0xc2bcc/0xc2d2c
 * in the Ghidra numbering of project t30lib).
 */
#define _GNU_SOURCE
#include <stdint.h>
#include <unistd.h>
#include <time.h>
#include <sys/resource.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <imp/imp_encoder.h>
#include <imp/imp_system.h>
#include "dma_alloc.h"

int IMP_Encoder_SetChnColor2Grey(int, const IMPEncoderColor2GreyCfg *);
int IMP_Encoder_GetChnColor2Grey(int, IMPEncoderColor2GreyCfg *);
int IMP_Encoder_SetChnROI(int, const IMPEncoderROICfg *);
int IMP_Encoder_GetChnAttr(int, IMPEncoderCHNAttr *);
int IMP_Encoder_SetFisheyeEnableStatus(int, int);
int IMP_Encoder_GetFisheyeEnableStatus(int, int *);
int IMP_Encoder_SetChnDenoise(int, const IMPEncoderAttrDenoise *);
int IMP_Encoder_GetChnDenoise(int, IMPEncoderAttrDenoise *);
int IMP_Encoder_SetMbRC(int, int);
int IMP_Encoder_SetSuperFrameCfg(int, const IMPEncoderSuperFrmCfg *);
#if defined(PLATFORM_T20)
int IMP_Encoder_SetChnRcTrigLevel(int, float, int);
#endif
int IMP_Encoder_GetSuperFrameCfg(int, IMPEncoderSuperFrmCfg *);
int IMP_Encoder_SetH264TransCfg(int, const IMPEncoderH264TransCfg *);
int IMP_Encoder_SetQpgMode(int, const IMPEncoderQpgMode *);
int IMP_Encoder_GetQpgMode(int, IMPEncoderQpgMode *);
int IMP_Encoder_SetH265TransCfg(int, const IMPEncoderH265TransCfg *);
int IMP_Encoder_GetH265TransCfg(int, IMPEncoderH265TransCfg *);
int IMP_Encoder_SetJpegeQl(int, IMPEncoderJpegeQl *);
int IMP_Encoder_GetJpegeQl(int, IMPEncoderJpegeQl *);

static int failures;

#define CHECK(cond) do { if (!(cond)) { failures++; \
    fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond); } } while (0)

/* ---- the rest of libimp ---- */
int IMP_FrameSource_GetFrame(int chn, void **frame) { (void)chn; (void)frame; return -1; }
int IMP_FrameSource_ReleaseFrame(int chn, void *frame) { (void)chn; (void)frame; return 0; }
int DMA_AllocDescriptor(IMPDMABufferInfo *info, int size, const char *tag)
{ (void)info; (void)size; (void)tag; return -1; }
int DMA_FreePhys(uint32_t phys) { (void)phys; return 0; }
int DMA_RmemFlushCache(void *virt, uint32_t size, int dir)
{ (void)virt; (void)size; (void)dir; return 0; }
int OpenIMP_HelixJpeg_Available(void) { return 0; }
int OpenIMP_HelixJpeg_AvailableNoWait(void) { return 0; }
int openimp_t23_persist_enabled(void) { return 0; }
int openimp_t23_persist_write(const char *a, const void *b, unsigned int c)
{ (void)a; (void)b; (void)c; return 0; }
int openimp_t31_osd_apply_ex(int group, void *frame, unsigned int flags)
{ (void)group; (void)frame; (void)flags; return 0; }

/* ---- stub codec ---- */
static int c2g_calls, c2g_value = -1;
static int mbrc_calls, mbrc_value = -1;
static int sf_calls;
static uint32_t sf_mode, sf_i, sf_p;

int AL_Codec_Encode_Create(void **codec, void *params)
{ (void)params; *codec = calloc(1, 64); return *codec ? 0 : -1; }
int AL_Codec_Encode_Destroy(void *codec) { free(codec); return 0; }
/* #2291: count the pictures one poll hands to the codec */
static int proc_calls;
static void *proc_frame;
int AL_Codec_Encode_Process(void *c, void *f, void *u)
{ (void)c; (void)u; proc_calls++; proc_frame = f; return -1; }
int AL_Codec_Encode_GetStream(void *c, void **s, void **u) { (void)c; (void)s; (void)u; return 1; }
int AL_Codec_Encode_ReleaseStream(void *c, void *s, void *u) { (void)c; (void)s; (void)u; return 0; }
int AL_Codec_Encode_JpegSkipped(void *c) { (void)c; return 0; }
static void *vbm_next;          /* #2291: one capture frame for the next poll */
int VBMGetFrame(int chn, void **frame)
{
    (void)chn;
    if (!vbm_next)
        return -1;
    *frame = vbm_next;
    vbm_next = NULL;
    return 0;
}
#if defined(PLATFORM_T20) || defined(PLATFORM_T21)
/* T10/T20/T21 encoder waits on the VBM ready event (#151); no frame ever comes */
unsigned int VBMReadySequence(int chn) { (void)chn; return 0; }
int VBMWaitReady(int chn, unsigned int seq, uint32_t us)
{
    (void)chn; (void)seq; (void)us;
    usleep(1000);
    return -1;
}
void VBMWakeReaders(int chn) { (void)chn; }
#endif
/* #1069: StartRecvPic gives the pre-start ready frames back (P2_START_FRESH on the native T30) */
unsigned int VBMReadyTag(int chn) { (void)chn; return 0; }
int VBMExpireReadyUpTo(int chn, unsigned int tag) { (void)chn; (void)tag; return 0; }
static int ud_calls;
int AL_Codec_Encode_InsertUserData(void *c, const void *d, unsigned int s, unsigned int n, unsigned int m)
{ (void)c; (void)d; (void)s; (void)n; (void)m; ud_calls++; return 0; }
static int h265_calls, h265_cr = -3, h265_cb = -3;
int AL_Codec_Encode_SetH265ChromaQp(void *c, int cr, int cb)
{ (void)c; h265_calls++; h265_cr = cr; h265_cb = cb; return 0; }
int AL_Codec_Encode_GetH265ChromaQp(void *c, int *cr, int *cb)
{ (void)c; *cr = h265_cr; *cb = h265_cb; return 0; }
int AL_Codec_Encode_SetJpegSkip(void *c, int a) { (void)c; (void)a; return 0; }
int AL_Codec_Encode_SetJpegSrcPitch(void *c, uint32_t p) { (void)c; (void)p; return 0; }
static int jql_calls, jql_en = -1;
static uint8_t jql_tab[128];
int AL_Codec_Encode_SetJpegQl(void *c, int a, const uint8_t *b)
{ (void)c; jql_calls++; jql_en = a; if (b) memcpy(jql_tab, b, sizeof(jql_tab)); return 0; }
#define STUB0(name) int name(void *codec) { (void)codec; return 0; }
#define STUB1(name, t) int name(void *codec, t a) { (void)codec; (void)a; return 0; }
static int idr_requests;       /* #2499 */
int AL_Codec_Encode_RequestIDR(void *c) { (void)c; idr_requests++; return 0; }
STUB1(AL_Codec_Encode_SetEntropyMode, int)
STUB1(AL_Codec_Encode_SetGopLength, int)
int AL_Codec_Encode_GetGopLength(void *c, uint32_t *g) { (void)c; (void)g; return -1; }
int AL_Codec_Encode_GetRunningRate(void *c, uint32_t *n, uint32_t *d) { (void)c; (void)n; (void)d; return -1; }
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
static int hs_calls, hs_type = -1, hs_m, hs_n, hs_scene, hs_black;
int AL_Codec_Encode_SetHSkip(void *c, uint32_t t, uint32_t m, uint32_t n, int sc, int bl)
{ (void)c; hs_calls++; hs_type = (int)t; hs_m = (int)m; hs_n = (int)n; hs_scene = sc; hs_black = bl; return 0; }
static int hs_max = -100;
int AL_Codec_Encode_SetHSkipMax(void *c, int max_type)
{ (void)c; hs_max = max_type; return 0; }
static int fe_flag = -1;
int AL_Codec_Encode_SetFisheye(void *c, int en)
{ (void)c; fe_flag = en; return 0; }
static int cr_calls = -1;
int AL_Codec_Encode_SetChangeRef(void *c, int en)
{ (void)c; cr_calls = en; return 0; }
#if defined(PLATFORM_T20)
static int sharp_calls, sharp_value, sharp_mode;
int AL_Codec_Encode_GetPictureQp(void *c, int *qp) { (void)c; *qp = 0; return 0; }
int IMP_ISP_Tuning_SetSharpness_internal(uint32_t v, int32_t m) { sharp_calls++; sharp_value = (int)v; sharp_mode = m; return 0; }
#endif
int AL_Codec_Encode_SetMbRC(void *c, int e) { (void)c; mbrc_calls++; mbrc_value = e; return 0; }
int AL_Codec_Encode_SetColor2Grey(void *c, int e) { (void)c; c2g_calls++; c2g_value = e; return 0; }
static uint8_t roi_entry[16][7], roi_live[16][7];   /* pending (Set) / live (adopted at a picture) */
static int roi_calls, chroma_calls, chroma_value;
int AL_Codec_Encode_SetRoi(void *c, uint32_t i, const uint8_t e[7])
{ (void)c; if (i >= 16u) return -1; roi_calls++; memcpy(roi_entry[i], e, 7); return 0; }
/* H.265: Get reads the live table, a picture adopts the pending one (#404) */
int AL_Codec_Encode_GetRoi(void *c, uint32_t i, uint8_t e[7])
{ (void)c; if (i >= 16u) return -1; memcpy(e, roi_live[i], 7); return 0; }
static void stub_picture(void) { memcpy(roi_live, roi_entry, sizeof(roi_live)); }
int AL_Codec_Encode_SetChromaQpOffset(void *c, int o)
{ (void)c; chroma_calls++; chroma_value = o; return 0; }
#if defined(PLATFORM_T21) && !defined(PLATFORM_T20)
static int chroma_applied;      /* what the encoder codes with now (the IDR picture takes chroma_value over) */
int AL_Codec_Encode_GetChromaQpOffset(void *c, int *o)
{ (void)c; *o = chroma_applied; return 0; }
#endif
int IMP_Encoder_SetChnCrop(int encChn, const IMPEncoderCropCfg *cfg);
int IMP_Encoder_GetChnCrop(int encChn, IMPEncoderCropCfg *cfg);
static int crop_calls, crop_en;
static uint32_t crop_v[4];
int AL_Codec_Encode_SetCrop(void *c, int e, uint32_t x, uint32_t y, uint32_t w, uint32_t h)
{ (void)c; crop_calls++; crop_en = e; crop_v[0] = x; crop_v[1] = y; crop_v[2] = w; crop_v[3] = h; return 0; }
int AL_Codec_Encode_GetCrop(void *c, int *e, uint32_t *x, uint32_t *y, uint32_t *w, uint32_t *h)
{ (void)c; *e = crop_en; *x = crop_v[0]; *y = crop_v[1]; *w = crop_v[2]; *h = crop_v[3]; return 0; }
int IMP_Encoder_SetPadFrameAttr(int channel, int enable, const void *attr);
int IMP_Encoder_PadFrame(int channel, void *frame, void *priv,
                         void (*release)(void *frame, void *priv));
static int pad_released;
static void pad_release(void *frame, void *priv) { (void)frame; (void)priv; pad_released++; }
static int trig_calls, trig_mode;
static float trig_level;
int AL_Codec_Encode_SetRcTrig(void *c, float l, int m)
{ (void)c; trig_calls++; trig_level = l; trig_mode = m; return 0; }
int AL_Codec_Encode_SetSuperFrame(void *c, uint32_t m, uint32_t i, uint32_t p)
{ (void)c; sf_calls++; sf_mode = m; sf_i = i; sf_p = p; return 0; }

static void make_attr(IMPEncoderCHNAttr *attr, int denoise)
{
    memset(attr, 0, sizeof(*attr));
    attr->encAttr.enType = PT_H264;
    attr->encAttr.profile = 1;
    attr->encAttr.picWidth = 640;
    attr->encAttr.picHeight = 360;
    attr->encAttr.bufSize = 0;
    attr->rcAttr.outFrmRate.frmRateNum = 25;
    attr->rcAttr.outFrmRate.frmRateDen = 1;
    attr->rcAttr.maxGop = 50;
    attr->rcAttr.attrRcMode.rcMode = IMP_ENC_RC_MODE_CBR;
    attr->rcAttr.attrRcMode.attrH264Cbr.maxQp = 45;
    attr->rcAttr.attrRcMode.attrH264Cbr.minQp = 20;
    attr->rcAttr.attrRcMode.attrH264Cbr.outBitRate = 1000;
    attr->rcAttr.attrDenoise.enable = denoise;
}

/* T30: IMP_Encoder_SetPoolSize sizes the shared Helix bitstream buffer (#697) */
static uint32_t pool_size_seen;
void OpenIMP_HelixBitstream_SetPoolSize(uint32_t size)
{
    pool_size_seen = size;
}

int main(void)
{
    IMPEncoderCHNAttr attr;
    IMPEncoderROICfg roi, got;
    IMPEncoderSuperFrmCfg sf;
    IMPEncoderCHNAttr jattr;

    /* #2293: PollingModuleStream without any receiving channel waits out
     * its timeout without spinning (it burnt a whole CPU before) */
    {
        uint32_t bm = 0;
        struct rusage r0, r1;
        struct timespec t0, t1;
        long cpu_us, wall_ms;

        getrusage(RUSAGE_SELF, &r0);
        clock_gettime(CLOCK_MONOTONIC, &t0);
        CHECK(IMP_Encoder_PollingModuleStream(&bm, 300) == -1 && bm == 0);
        clock_gettime(CLOCK_MONOTONIC, &t1);
        getrusage(RUSAGE_SELF, &r1);
        cpu_us = (r1.ru_utime.tv_sec - r0.ru_utime.tv_sec) * 1000000L +
                 (r1.ru_utime.tv_usec - r0.ru_utime.tv_usec) +
                 (r1.ru_stime.tv_sec - r0.ru_stime.tv_sec) * 1000000L +
                 (r1.ru_stime.tv_usec - r0.ru_stime.tv_usec);
        wall_ms = (t1.tv_sec - t0.tv_sec) * 1000L + (t1.tv_nsec - t0.tv_nsec) / 1000000L;
        CHECK(wall_ms >= 290);
        if (cpu_us >= 60000)
            fprintf(stderr, "PollingModuleStream idle cpu %ld us in %ld ms\n", cpu_us, wall_ms);
        CHECK(cpu_us < 60000);
    }
    CHECK(IMP_Encoder_SetPoolSize(0) == -1 && pool_size_seen == 0);
    CHECK(IMP_Encoder_SetPoolSize(0x100000) == 0 && pool_size_seen == 0x100000);
    CHECK(IMP_Encoder_CreateGroup(0) == 0);
    make_attr(&attr, 0);
    attr.rcAttr.attrHSkip.hSkipAttr.skipType = IMP_Encoder_STYPE_N1X;
    attr.rcAttr.attrHSkip.hSkipAttr.maxSameSceneCnt = 3;
    attr.rcAttr.attrHSkip.maxHSkipType = IMP_Encoder_STYPE_N4X;
    CHECK(IMP_Encoder_CreateChn(0, &attr) == 0);
    {
        /* #2520: the default stream buffer of the vendor CreateChn (T30 1.0.5 0xab2f0 / 0xac010), and Query before a picture */
        uint32_t w = attr.encAttr.picWidth, h = attr.encAttr.picHeight, size = 0;
        IMPEncoderCHNStat st;

        memset(&st, 0xff, sizeof(st));
        CHECK(IMP_Encoder_GetStreamBufSize(0, &size) == 0 && size == w * h * 3u / 2u / (w <= 800u && h <= 600u ? 2u : 3u) + 0x1080u);
        CHECK(IMP_Encoder_Query(0, &st) == 0 && st.leftStreamBytes == 0 && st.curPacks == 0);
    }
    /* E2-02: the SPS reference count follows maxHSkipType (i264e_validate_parameters param[184]) */
    CHECK(hs_max == (int)IMP_Encoder_STYPE_N4X);
    /* ---- HSkip (#24): T30 1.0.5 CreateChn hands hSkipAttr to i264e (channel_i264e_encoder_init), SetChnHSkip and
     * SetChnHSkipBlackEnhance reach it through i264e_set_param(9) / (10) ---- */
    CHECK(hs_calls == 1 && hs_type == 0);
    {
        IMPEncoderAttrHSkip hsk;
        extern int IMP_Encoder_SetChnHSkipBlackEnhance(int, const int);

        /* vendor GetChnHSkip reads the i264e staging words: all zero after a CBR CreateChn (T30X b63: type 2/0/6 -> 0) */
        memset(&hsk, 0x5a, sizeof(hsk));
        CHECK(IMP_Encoder_GetChnHSkip(0, &hsk) == 0 && hsk.skipType == 0 && hsk.m == 0 && hsk.n == 0 &&
              hsk.maxSameSceneCnt == 0 && !hsk.bEnableScenecut && !hsk.bBlackEnhance);
        memset(&hsk, 0, sizeof(hsk));
        hsk.maxSameSceneCnt = 3;
        hsk.bEnableScenecut = 1;
        CHECK(IMP_Encoder_SetChnHSkip(0, &hsk) == 0 && hs_calls == 2 && hs_scene == 1);
        memset(&hsk, 0, sizeof(hsk));         /* after SetChnHSkip: the six words (b63 hs5rt: type 5 m 9 n 1 same 2) */
        CHECK(IMP_Encoder_GetChnHSkip(0, &hsk) == 0 && hsk.maxSameSceneCnt == 3 && hsk.bEnableScenecut);
        CHECK(IMP_Encoder_SetChnHSkipBlackEnhance(0, 1) == 0 && hs_black == 1 && hs_calls == 3);
        CHECK(IMP_Encoder_GetChnHSkip(0, &hsk) == 0 && hsk.bBlackEnhance && hsk.maxSameSceneCnt == 3);
        CHECK(IMP_Encoder_SetChnHSkipBlackEnhance(0, 0) == 0 && hs_black == 0);
        hsk.skipType = IMP_Encoder_STYPE_H1M_TRUE;     /* above maxHSkipType (0 here): refused, nothing sent */
        CHECK(IMP_Encoder_SetChnHSkip(0, &hsk) == -1 && hs_calls == 4);
    }

    /* ---- ROI: an enabled region is stored and read back, corners / 16 x 16 ---- */
    memset(&roi, 0, sizeof(roi));
    roi.u32Index = 0; roi.bEnable = true; roi.bRelatedQp = true; roi.s32Qp = -4;
    roi.rect.p0.x = 64; roi.rect.p0.y = 64; roi.rect.p1.x = 319; roi.rect.p1.y = 255;   /* the vendor p0/p1 corners */
    CHECK(IMP_Encoder_SetChnROI(0, &roi) == 0 && roi_calls == 1);
    CHECK(roi_entry[0][0] == 1 && roi_entry[0][1] == 1 && (int8_t)roi_entry[0][2] == -4 &&
          roi_entry[0][3] == 4 && roi_entry[0][4] == 19 && roi_entry[0][5] == 4 && roi_entry[0][6] == 15);
    memset(&got, 0, sizeof(got));
    got.u32Index = 0;
    CHECK(IMP_Encoder_GetChnROI(0, &got) == 0);
    /* the camera read-back: en 1 (64,64)-(304,240) qp -4 */
    CHECK(got.bEnable && got.bRelatedQp && got.s32Qp == -4 && got.rect.p0.x == 64 &&
          got.rect.p0.y == 64 && got.rect.p1.x == 304 && got.rect.p1.y == 240);
    roi.bEnable = false;
    CHECK(IMP_Encoder_SetChnROI(0, &roi) == 0);
    got.u32Index = 0;
    CHECK(IMP_Encoder_GetChnROI(0, &got) == 0 && !got.bEnable);
    roi.u32Index = 8; got.u32Index = 8;                 /* only 0..7 */
    CHECK(IMP_Encoder_SetChnROI(0, &roi) == -1 && IMP_Encoder_GetChnROI(0, &got) == -1);
    CHECK(IMP_Encoder_SetChnROI(0, NULL) == -1);
    CHECK(IMP_Encoder_SetChnROI(99, &roi) == -1);

    /* ---- SuperFrameCfg: the camera values before any Set (640x360 H.264) ---- */
    memset(&sf, 0x5a, sizeof(sf));
    CHECK(IMP_Encoder_GetSuperFrameCfg(0, &sf) == 0);
    CHECK(sf.superFrmMode == IMP_RC_SUPERFRM_REENCODE && sf.superIFrmBitsThr == 942080u &&
          sf.superPFrmBitsThr == 672914u && sf.rcPriority == IMP_RC_PRIORITY_BITRATE_FIRST);
    CHECK(sf.superBFrmBitsThr == 517626u || sf.superBFrmBitsThr == 517627u);
    /* Set takes every mode (clipped to 0..2), limits the I threshold to the stream buffer */
    memset(&sf, 0, sizeof(sf));
    sf.superFrmMode = IMP_RC_SUPERFRM_DISCARD; sf.superIFrmBitsThr = 400000; sf.superPFrmBitsThr = 200000;
    sf.superBFrmBitsThr = 100000; sf.rcPriority = IMP_RC_PRIORITY_FRAMEBITS_FIRST;
    CHECK(IMP_Encoder_SetSuperFrameCfg(0, &sf) == 0);
    memset(&sf, 0x5a, sizeof(sf));
    CHECK(IMP_Encoder_GetSuperFrameCfg(0, &sf) == 0 && sf.superFrmMode == IMP_RC_SUPERFRM_DISCARD &&
          sf.superIFrmBitsThr == 400000u && sf.superPFrmBitsThr == 200000u &&
          sf.superBFrmBitsThr == 100000u && sf.rcPriority == IMP_RC_PRIORITY_FRAMEBITS_FIRST);
    CHECK(sf_calls == 1 && sf_mode == 2u && sf_i == 400000u && sf_p == 200000u);    /* DISCARD codes again (#2719) */
    sf.superFrmMode = (IMPEncoderSuperFrmMode)9; sf.superIFrmBitsThr = 0xffffffffu; sf.rcPriority = (IMPEncoderRcPriority)7;
    CHECK(IMP_Encoder_SetSuperFrameCfg(0, &sf) == 0);
    memset(&sf, 0, sizeof(sf));
    CHECK(IMP_Encoder_GetSuperFrameCfg(0, &sf) == 0 && sf.superFrmMode == IMP_RC_SUPERFRM_REENCODE &&
          sf.rcPriority == IMP_RC_PRIORITY_FRAMEBITS_FIRST &&
          sf.superIFrmBitsThr == (640u * 360u * 3u / 2u / 2u) * 8u);   /* (buffer - 0x1080) * 8 */
    CHECK(IMP_Encoder_SetSuperFrameCfg(0, NULL) == -1 && IMP_Encoder_GetSuperFrameCfg(0, NULL) == -1);
    CHECK(IMP_Encoder_SetSuperFrameCfg(6, &sf) == -1 && IMP_Encoder_GetSuperFrameCfg(6, &sf) == -1);
    /* a channel that does not exist: 0, the structure is left alone */
    memset(&sf, 0x5a, sizeof(sf));
    CHECK(IMP_Encoder_GetSuperFrameCfg(4, &sf) == 0 && sf.superIFrmBitsThr == 0x5a5a5a5au);
    CHECK(IMP_Encoder_SetSuperFrameCfg(4, &sf) == 0);
    /* 1920x1080: I = area * 12 / 6, P = I / 1.4, B = P / 1.3 */
    make_attr(&attr, 0);
    attr.encAttr.picWidth = 1920; attr.encAttr.picHeight = 1080;
    attr.rcAttr.attrRcMode.rcMode = IMP_ENC_RC_MODE_SMART;   /* HSkip read-back of a SMART channel (below) */
    attr.rcAttr.attrHSkip.hSkipAttr.skipType = IMP_Encoder_STYPE_N4X;
    attr.rcAttr.attrHSkip.hSkipAttr.m = 4;
    attr.rcAttr.attrHSkip.hSkipAttr.n = 9;
    attr.rcAttr.attrHSkip.hSkipAttr.maxSameSceneCnt = 0;
    attr.rcAttr.attrHSkip.hSkipAttr.bBlackEnhance = 1;
    CHECK(IMP_Encoder_CreateChn(1, &attr) == 0);
    {
        /* SMART: GetChnHSkip after CreateChn = the words after i264e_validate_parameters (T30X b64: type 2 m 29 n 1
         * -> m 1 n 2; type 0 same 3 -> m gop-1 n 1 same 3; type 6 black 1 -> m gop-1 n 1 black 1) */
        IMPEncoderAttrHSkip hsk;

        memset(&hsk, 0x5a, sizeof(hsk));
        CHECK(IMP_Encoder_GetChnHSkip(1, &hsk) == 0 && hsk.skipType == IMP_Encoder_STYPE_N4X && hsk.m == 1 &&
              hsk.n == 2 && hsk.maxSameSceneCnt == 0 && !hsk.bEnableScenecut && hsk.bBlackEnhance == 1);
    }
    CHECK(IMP_Encoder_GetSuperFrameCfg(1, &sf) == 0 &&
          sf.superIFrmBitsThr == 1920u * 1088u * 2u && sf.superPFrmBitsThr == (uint32_t)((float)(1920 * 1088 * 2) / 1.4f));
    /* a JPEG channel: Set 0 and nothing, Get 0 and nothing */
    memset(&jattr, 0, sizeof(jattr));
    jattr.encAttr.enType = PT_JPEG;
    jattr.encAttr.picWidth = 640; jattr.encAttr.picHeight = 360;
    jattr.rcAttr.attrRcMode.rcMode = IMP_ENC_RC_MODE_FIXQP;
    if (IMP_Encoder_CreateChn(2, &jattr) == 0) {
        memset(&sf, 0x5a, sizeof(sf));
        CHECK(IMP_Encoder_GetSuperFrameCfg(2, &sf) == 0 && sf.superIFrmBitsThr == 0x5a5a5a5au);
        CHECK(IMP_Encoder_SetSuperFrameCfg(2, &sf) == 0);
    }

    /* ---- #399 H.265 channel (T30 1.0.5 0xc5688/0xc585c, InsertUserData 0xc3ed4) ---- */
    {
        IMPEncoderCHNAttr hattr;
        IMPEncoderH265TransCfg tc;
        char ud[] = "user data";

        make_attr(&hattr, 0);
        hattr.encAttr.enType = PT_H265;
        if (IMP_Encoder_CreateChn(3, &hattr) == 0) {
            int calls0 = h265_calls, ud0 = ud_calls;

            memset(&tc, 0x5a, sizeof(tc));
            CHECK(IMP_Encoder_GetH265TransCfg(3, &tc) == 0 &&
                  tc.chroma_cr_qp_offset == -3 && tc.chroma_cb_qp_offset == -3);
            tc.chroma_cr_qp_offset = 5; tc.chroma_cb_qp_offset = -20;     /* no range check */
            CHECK(IMP_Encoder_SetH265TransCfg(3, &tc) == 0 && h265_calls == calls0 + 1 &&
                  h265_cr == 5 && h265_cb == -20);
            memset(&tc, 0, sizeof(tc));
            CHECK(IMP_Encoder_GetH265TransCfg(3, &tc) == 0 &&
                  tc.chroma_cr_qp_offset == 5 && tc.chroma_cb_qp_offset == -20);
            CHECK(IMP_Encoder_SetH265TransCfg(3, NULL) == -1 && IMP_Encoder_GetH265TransCfg(3, NULL) == -1);
            /* an H.264 channel: Set does nothing, Get zeros */
            h265_calls = calls0;
            CHECK(IMP_Encoder_SetH265TransCfg(0, &tc) == 0 && h265_calls == calls0);
            memset(&tc, 0x5a, sizeof(tc));
            CHECK(IMP_Encoder_GetH265TransCfg(0, &tc) == 0 &&
                  tc.chroma_cr_qp_offset == 0 && tc.chroma_cb_qp_offset == 0);
            CHECK(IMP_Encoder_InsertUserData(3, ud, (uint32_t)strlen(ud)) == 0 && ud_calls == ud0 + 1);
            /* #404 ROI on H.265 (0xc1ec0 / 0xc22e8, I265eReconfig::setRoi 0x6ff0c / getRoi 0x6fff0):
             * Set goes to a pending table, Get reads the live one, so it is zero until a picture
             * adopted the Set; the region reads back like H.264 afterwards (corners /16 x16) */
            {
                IMPEncoderROICfg r, g;

                memset(&r, 0, sizeof(r));
                r.u32Index = 0; r.bEnable = true; r.bRelatedQp = true; r.s32Qp = -4;
                r.rect.p0.x = 64; r.rect.p0.y = 64; r.rect.p1.x = 319; r.rect.p1.y = 255;
                memset(&g, 0x5a, sizeof(g)); g.u32Index = 0;
                CHECK(IMP_Encoder_SetChnROI(3, &r) == 0);
                CHECK(IMP_Encoder_GetChnROI(3, &g) == 0 && !g.bEnable && !g.bRelatedQp && g.s32Qp == 0 &&
                      g.rect.p0.x == 0 && g.rect.p0.y == 0 && g.rect.p1.x == 0 && g.rect.p1.y == 0);
                stub_picture();
                memset(&g, 0x5a, sizeof(g)); g.u32Index = 0;
                CHECK(IMP_Encoder_GetChnROI(3, &g) == 0 && g.bEnable && g.bRelatedQp && g.s32Qp == -4 &&
                      g.rect.p0.x == 64 && g.rect.p0.y == 64 && g.rect.p1.x == 304 && g.rect.p1.y == 240);
                /* the API has no index check on H.265 Set (the encoder takes 0..15), Get takes 0..7 */
                r.u32Index = 9;
                CHECK(IMP_Encoder_SetChnROI(3, &r) == 0);
                r.u32Index = 16;
                CHECK(IMP_Encoder_SetChnROI(3, &r) == -1);
                g.u32Index = 9;
                CHECK(IMP_Encoder_GetChnROI(3, &g) == -1);
                CHECK(IMP_Encoder_SetChnROI(3, NULL) == -1);
            }
            CHECK(IMP_Encoder_DestroyChn(3) == 0);
        } else {
            printf("p2_t30_enc_test: H.265 channel not created (skipped)\n");
        }
    }

    /* ---- Get/SetChnCrop (T30 1.0.5 0xc0b18 / 0xc0de0): the T21 code, six channels ---- */
    {
        IMPEncoderCropCfg cc, rc;

        memset(&cc, 0, sizeof(cc));
        cc.enable = 1; cc.x = 16; cc.y = 16; cc.w = 576; cc.h = 320;
        CHECK(IMP_Encoder_SetChnCrop(0, NULL) == -1 && IMP_Encoder_SetChnCrop(6, &cc) == -1);
        CHECK(IMP_Encoder_GetChnCrop(6, &rc) == -1);
        cc.y = 8;                                   /* not a multiple of 16 */
        CHECK(IMP_Encoder_SetChnCrop(0, &cc) == -1 && crop_calls == 0);
        cc.enable = 0;                              /* the check also with enable 0 */
        CHECK(IMP_Encoder_SetChnCrop(0, &cc) == -1 && crop_calls == 0);
        cc.enable = 1; cc.y = 16; cc.w = 1600;      /* outside the 640x360 picture */
        CHECK(IMP_Encoder_SetChnCrop(0, &cc) == -1 && crop_calls == 0);
        cc.w = 576;
        CHECK(IMP_Encoder_SetChnCrop(5, &cc) == 0 && crop_calls == 0);   /* never created: 0 */
        memset(&rc, 0xff, sizeof(rc));
        CHECK(IMP_Encoder_GetChnCrop(5, &rc) == 0 && !rc.enable && !rc.x && !rc.y && !rc.w && !rc.h);
        CHECK(IMP_Encoder_SetChnCrop(0, &cc) == 0);
        CHECK(crop_calls == 1 && crop_en == 1 && crop_v[0] == 16 && crop_v[1] == 16 &&
              crop_v[2] == 576 && crop_v[3] == 320);
        memset(&rc, 0, sizeof(rc));
        CHECK(IMP_Encoder_GetChnCrop(0, &rc) == 0 && rc.enable && rc.x == 16 && rc.y == 16 &&
              rc.w == 576 && rc.h == 320);
        cc.enable = 0;
        CHECK(IMP_Encoder_SetChnCrop(0, &cc) == 0 && crop_calls == 2 && crop_en == 0);
        CHECK(IMP_Encoder_GetChnCrop(0, NULL) == -1);
    }

    /* ---- SetPadFrameAttr / PadFrame (T30 1.0.5 0xc2bcc / 0xc2d2c): T21 design ---- */
    {
        uint32_t pattr[8] = { 0, 1, 1000, 0, 0, 0, 0, 0 };
        IMPFrameInfo pf;

        memset(&pf, 0, sizeof(pf));
        CHECK(IMP_Encoder_SetPadFrameAttr(6, 1, pattr) == -1);
        CHECK(IMP_Encoder_SetPadFrameAttr(5, 1, pattr) == 0);           /* idle: 0, nothing stored */
        CHECK(IMP_Encoder_SetPadFrameAttr(0, 1, pattr) == 0);
        /* not registered to a group / not receiving: refused, frame handed back */
        pad_released = 0;
        CHECK(IMP_Encoder_PadFrame(0, &pf, NULL, pad_release) == -1 && pad_released == 1);
        CHECK(IMP_Encoder_PadFrame(6, &pf, NULL, pad_release) == -1 && pad_released == 2);
        CHECK(IMP_Encoder_PadFrame(0, NULL, NULL, pad_release) == -1 && pad_released == 3);
        if (IMP_Encoder_RegisterChn(0, 0) == 0 && IMP_Encoder_StartRecvPic(0) == 0) {
            CHECK(IMP_Encoder_PadFrame(0, &pf, NULL, pad_release) == 0 && pad_released == 3);
            /* #2291: a poll with a matching pad frame codes the pad frame
             * INSTEAD of the capture (stock do_channel_process): exactly one
             * picture, and it is the pad frame */
            {
                IMPFrameInfo cap;

                memset(&cap, 0, sizeof(cap));
                vbm_next = &cap;
                proc_calls = 0;
                proc_frame = NULL;
                (void)IMP_Encoder_PollingStream(0, 200);
                CHECK(vbm_next == NULL);                 /* the capture was taken */
                CHECK(proc_calls == 1);
                CHECK(proc_frame == (void *)&pf);
                CHECK(pad_released == 4);                /* pad frame handed back */
                vbm_next = NULL;
            }
            CHECK(IMP_Encoder_SetPadFrameAttr(0, 0, NULL) == 0);
            /* disabled: refused and released */
            CHECK(IMP_Encoder_PadFrame(0, &pf, NULL, pad_release) == -1 && pad_released == 5);
            CHECK(IMP_Encoder_StopRecvPic(0) == 0);
            /* #2499: the first picture after a start is an IDR (vendor T30 1.0.5 0xaf424) */
            idr_requests = 0;
            CHECK(IMP_Encoder_StartRecvPic(0) == 0 && idr_requests == 1);
            CHECK(IMP_Encoder_StopRecvPic(0) == 0);
        } else {
            CHECK(!"RegisterChn/StartRecvPic");
        }
    }

    if (failures) {
        fprintf(stderr, "p2_t30_enc_test: %d failure(s)\n", failures);
        return 1;
    }
    printf("p2_t30_enc_test: PASS\n");
    return 0;
}
