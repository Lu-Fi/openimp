/* #2721, T31 and T23: IMP_System_MemPoolRequest reserves the block, and the buffers of a channel bound with
 * IMP_FrameSource_SetPool / IMP_Encoder_SetPool lie in it (stock T31 1.1.6 VBMCreatePool 0x1f2a8, AL_Codec_Encode_Create
 * 0x798c4; T23 1.3.0 0x1d724, video_vbm_malloc 0x44b64).  A full pool fails the channel; a pool that does not exist and
 * a second call are refused.  The real frame pool, encoder create path and allocator; addresses are checked, not the
 * stored numbers. */
#include "t40/codec-t40.c"
#undef CHECK
#include "kernel_interface.h"

void test_arena_init(void);
size_t test_arena_used(void);
size_t test_pool_used(int id);
int test_in_pool(int id, uint32_t phys);
int IMP_System_MemPoolRequest(int poolId, size_t size, const char *name);
int IMP_System_MemPoolFree(int poolId);
int IMP_FrameSource_SetPool(int chn, int pool);
int IMP_FrameSource_GetPool(int chn);
int IMP_Encoder_SetPool(int chn, int pool);
int IMP_Encoder_GetPool(int chn);

static int fails;
#define CHECK(c) do { if (!(c)) { fprintf(stderr, "FAIL line %d: %s\n", __LINE__, #c); fails++; } } while (0)

/* IMPFSChnAttr words VBMCreatePool reads: size, format, rate, the buffer count */
static int frames(int chn)
{
    static uint8_t fmt[0x200];
    int w[4] = { 640, 368, 10 /* NV12 */, 0 }, rate[2] = { 25, 1 }, n = 2;

    memset(fmt, 0, sizeof(fmt));
    memcpy(fmt, w, sizeof(w));
    memcpy(fmt + 0x2c, rate, sizeof(rate));
    memcpy(fmt + 0x34, &n, sizeof(n));
    return VBMCreatePool(chn, fmt, NULL, NULL);
}

static int denoise;

static int encoder(int chn)
{
    IMPEncoderCHNAttr attr;

    memset(&attr, 0, sizeof(attr));
#if defined(PLATFORM_T23)
    attr.encAttr.enType = PT_H264;
    attr.rcAttr.attrDenoise.enable = denoise;
    attr.rcAttr.attrDenoise.dnType = denoise;
    attr.encAttr.bufSize = 0;
    attr.encAttr.profile = 1;
    attr.encAttr.picWidth = 640;
    attr.encAttr.picHeight = 368;
    attr.rcAttr.outFrmRate.frmRateNum = 25;
    attr.rcAttr.outFrmRate.frmRateDen = 1;
    attr.rcAttr.maxGop = 50;
    attr.rcAttr.attrRcMode.rcMode = ENC_RC_MODE_FIXQP;
    attr.rcAttr.attrRcMode.attrH264FixQp.qp = 30;
#else
    IMP_Encoder_SetDefaultParam(&attr, IMP_ENC_PROFILE_AVC_HIGH, IMP_ENC_RC_MODE_CBR, 640, 368, 25, 1, 50, 2, -1, 1000);
#endif
    return IMP_Encoder_CreateChn(chn, &attr);
}

int main(void)
{
    const size_t full = 16u << 20;
    size_t base, need;

    test_arena_init();
    setenv("OPENIMP_T23_ENCODER", "native", 1);
    CHECK(IMP_FrameSource_SetPool(0, 2) == -1 && IMP_Encoder_SetPool(0, 2) == -1);      /* no such pool */
    CHECK(IMP_FrameSource_GetPool(0) == -1 && IMP_Encoder_GetPool(0) == -1);
    base = test_arena_used();
    CHECK(IMP_System_MemPoolRequest(2, full, "a") == 0);
    CHECK(test_arena_used() == base + full);                                            /* reserved */
    CHECK(IMP_System_MemPoolRequest(2, full, "a") == -1);                               /* once */
    CHECK(IMP_System_MemPoolRequest(3, 64 << 10, "small") == 0);
    CHECK(IMP_System_MemPoolRequest(32, full, "x") == -1);

    /* frames: both outside without a pool, then in the pool and back */
    CHECK(frames(1) == 0);
    CHECK(test_pool_used(2) == 0 && test_arena_used() > base + full + (64 << 10));
    CHECK(VBMDestroyPool(1) == 0);
    base = test_arena_used();
    CHECK(IMP_FrameSource_SetPool(0, 2) == 0 && IMP_FrameSource_SetPool(0, 3) == -1);
    CHECK(frames(0) == 0);
    CHECK(test_pool_used(2) >= 2u * 640 * 368 * 3 / 2 && test_arena_used() == base);
    {
        IMPFrameInfo *f = NULL;

        CHECK(VBMGetFrame(0, (void **)&f) != 0 || (f && test_in_pool(2, f->phyAddr)));
    }
    CHECK(VBMDestroyPool(0) == 0 && test_pool_used(2) == 0);
    CHECK(IMP_FrameSource_SetPool(2, 3) == 0 && frames(2) != 0);                        /* too small */
    CHECK(test_pool_used(3) == 0 && test_arena_used() == base);

    /* encoder */
    CHECK(encoder(1) == 0);                     /* not bound: what it takes outside (T23: also the shared area) */
    CHECK(test_pool_used(2) == 0);
    base = test_arena_used();
    CHECK(IMP_Encoder_SetPool(0, 2) == 0 && IMP_Encoder_SetPool(0, 3) == -1);
    CHECK(encoder(0) == 0);
    need = test_pool_used(2);
    printf("640x368 H.264: %zu KB of the pool, %zu outside\n", need >> 10, test_arena_used() - base);
    CHECK(need > 640u * 368 * 3 / 2 && test_arena_used() == base);      /* the reference at least */
#if !defined(PLATFORM_T23)
    CHECK(IMP_System_MemPoolFree(2) == -1);                             /* in use */
#endif
    CHECK(IMP_Encoder_DestroyChn(0) == 0 && test_pool_used(2) == 0);
    CHECK(IMP_Encoder_SetPool(2, 3) == 0 && encoder(2) != 0);           /* no room: no channel */
    CHECK(test_pool_used(3) == 0 && test_arena_used() == base);
    CHECK(IMP_Encoder_DestroyChn(1) == 0);

#if defined(PLATFORM_T23)
    /* #2719: a denoise type needs a second coding pass, which the encoder does not have: refused, type 0 read back */
    {
        IMPEncoderAttrDenoise dn = { 0 };

        denoise = 1;
        CHECK(encoder(3) == 0);
        CHECK(IMP_Encoder_GetChnDenoise(3, &dn) == 0 && dn.dnType == 0);
        dn.dnType = 2;
        CHECK(IMP_Encoder_SetChnDenoise(3, &dn) == -1);
        dn.dnType = 0;
        CHECK(IMP_Encoder_SetChnDenoise(3, &dn) == 0);
        CHECK(IMP_Encoder_DestroyChn(3) == 0);
    }
#endif

    /* stock frees every binding with a pool (T31 0x1e270); T23 1.3.0 has no such call */
#if !defined(PLATFORM_T23)
    CHECK(IMP_System_MemPoolFree(2) == 0 && IMP_System_MemPoolFree(2) == -1);
    CHECK(IMP_Encoder_GetPool(0) == -1 && IMP_Encoder_GetPool(2) == -1 && IMP_FrameSource_GetPool(0) == -1);
#endif
    printf("pool_2721: %s\n", fails ? "FAIL" : "PASS");
    return fails != 0;
}
