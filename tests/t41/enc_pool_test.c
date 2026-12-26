/* IMP_Encoder_SetPool (#2454, host, T40 and T41): return codes of vendor T40
 * 1.3.1 (0x74050 / 0x74248) and T41 1.2.5 (0x3ea50 / 0x3ec48); the buffers of
 * a bound channel come from the pool at CreateChn and go back at DestroyChn;
 * a pool without room for all of them fails CreateChn and leaves nothing
 * behind; without a pool CreateChn allocates nothing, as before.
 * Real openimp_p2_encoder.c, codec-t40.c and openimp_p2_dma.c. */
#include "t40/codec-t40.c"
#undef CHECK

int openimp_log_level = 0;
void imp_log_emit(int prio, const char *tag, const char *fmt, ...)
{
    (void)prio; (void)tag; (void)fmt;
}
int AL_DevicePool_Close(int fd) { (void)fd; return 0; }
void OpenIMP_P1_PoolReleased(int id) { (void)id; }
void OpenIMP_P2_EncPoolReleased(int id) __attribute__((weak));

void test_arena_init(void);
int OpenIMP_P2_DMAUsage(uint32_t *used, uint32_t *total, uint32_t *largest,
                        const char *prefix, uint32_t *bytes, uint32_t *count);
int OpenIMP_P2_PoolRange(int pool_id, uint32_t *phys, uint32_t *size);
int IMP_MemPool_InitPool(int pool_id, uint32_t size, const char *name);
int OpenIMP_P2_PoolRelease(int pool_id);
extern int IMP_Encoder_SetPool(int, int);
extern int IMP_Encoder_GetPool(int);

#if defined(PLATFORM_T41)
#define E_CREATE ((int)0x80048008)
#else
#define E_CREATE (-1)
#endif
static int fails;
#define CHECK(c) do { if (!(c)) { fprintf(stderr, "FAIL line %d: %s\n", __LINE__, #c); fails++; } } while (0)

static uint32_t used(void)
{
    uint32_t u = 0;

    (void)OpenIMP_P2_DMAUsage(&u, NULL, NULL, NULL, NULL, NULL);
    return u;
}

/* free bytes at the end of the pool: what a page-wise fill still gets */
static uint32_t pool_free(int id)
{
    IMPDMABufferInfo b;
    uint32_t lo = 0, hi = 0, step;

    (void)OpenIMP_P2_PoolRange(id, NULL, &hi);
    for (step = hi; step >= 4096; step = (step / 2) & ~4095u)
        while (lo + step <= hi &&
               DMA_PoolAllocDescriptor(id, &b, (int)(lo + step), "probe") == 0) {
            DMA_FreePhys(b.phys_addr);
            lo += step;
        }
    return lo;
}

static int create(int chn, IMPEncoderProfile profile)
{
    IMPEncoderCHNAttr attr;

    memset(&attr, 0, sizeof(attr));
    IMP_Encoder_SetDefaultParam(&attr, profile, IMP_ENC_RC_MODE_CBR, 1280, 720,
                                25, 1, 50, 2, -1, 2000);
    return IMP_Encoder_CreateChn(chn, &attr);
}

int main(void)
{
    const int full = 24 << 20;
    uint32_t base, need, phys, size;
    int i;

    test_arena_init();
    base = used();

    /* codes */
    CHECK(IMP_Encoder_SetPool(0, 7) == -1);             /* no such pool */
    CHECK(IMP_Encoder_SetPool(0, -1) == -1);
    CHECK(IMP_Encoder_GetPool(0) == -1);
    CHECK(IMP_MemPool_InitPool(5, full, "enc") == 0);
    CHECK(IMP_Encoder_SetPool(33, 5) == -1 && IMP_Encoder_SetPool(-1, 5) == -1);
    CHECK(IMP_Encoder_GetPool(33) == -1 && IMP_Encoder_GetPool(-1) == -1);
    CHECK(IMP_Encoder_SetPool(32, 5) == 0 && IMP_Encoder_GetPool(32) == 5);
    CHECK(IMP_Encoder_SetPool(0, 5) == 0 && IMP_Encoder_GetPool(0) == 5);
    CHECK(IMP_Encoder_SetPool(0, 5) == -1);             /* bound already */

    /* bound channel: from the pool, back at DestroyChn, binding kept */
    CHECK(pool_free(5) == (uint32_t)full);
    for (i = 0; i < 3; i++) {
        CHECK(create(0, i == 2 ? IMP_ENC_PROFILE_HEVC_MAIN : IMP_ENC_PROFILE_AVC_HIGH) == 0);
        CHECK(pool_free(5) < (uint32_t)full);
        CHECK(OpenIMP_P2_PoolRelease(5) == -1);
        CHECK(used() == base + (uint32_t)full);         /* nothing outside */
        CHECK(IMP_Encoder_DestroyChn(0) == 0);
        CHECK(pool_free(5) == (uint32_t)full);
        CHECK(IMP_Encoder_GetPool(0) == 5);
    }
    CHECK(create(0, IMP_ENC_PROFILE_AVC_HIGH) == 0);
    need = (uint32_t)full - pool_free(5);
    CHECK(IMP_Encoder_DestroyChn(0) == 0);
    printf("1280x720 H.264: %u KB of the pool\n", need / 1024);

    /* unbound channel: nothing at CreateChn, as before */
    CHECK(create(1, IMP_ENC_PROFILE_AVC_HIGH) == 0);
    CHECK(used() == base + (uint32_t)full && pool_free(5) == (uint32_t)full);
    CHECK(IMP_Encoder_DestroyChn(1) == 0);

    /* one page short: CreateChn fails and gives everything back, the next
     * channel starts; exactly enough: works */
    CHECK(IMP_MemPool_InitPool(6, need - 4096, "short") == 0);
    CHECK(IMP_MemPool_InitPool(8, need, "exact") == 0);
    CHECK(IMP_Encoder_SetPool(2, 6) == 0 && IMP_Encoder_SetPool(3, 8) == 0);
    for (i = 0; i < 2 * CODEC_MAX_INSTANCES; i++)
        CHECK(create(2, IMP_ENC_PROFILE_AVC_HIGH) == E_CREATE);
    CHECK(pool_free(6) == need - 4096);
    CHECK(create(3, IMP_ENC_PROFILE_AVC_HIGH) == 0 && pool_free(8) == 0);
    CHECK(IMP_Encoder_DestroyChn(3) == 0 && pool_free(8) == need);

    /* the session takes the reserved buffers by tag, never common memory */
    {
        static uint8_t params[0x800];
        AL_CodecEncode *enc = NULL;
        AvpuDMABuf buf = {0}, more = {0};
        uint32_t before = used();

        CHECK(AL_Codec_Encode_Create((void **)&enc, params) == 0);
        enc->stream_buf_size = 65536;
        CHECK(OpenIMP_P2_PoolRange(8, &phys, &size) == 0);
        CHECK(AL_Codec_Encode_SetPool(enc, 8) == 0);
        CHECK(avpu_alloc_channel(enc, -1, 65536, "AVPU_STRM", &buf) == 0);
        CHECK(buf.phy_addr == phys && buf.from_rmem);
        CHECK(avpu_alloc_channel(enc, -1, 65536, "AVPU_STRM", &more) == 0);
        CHECK(more.phy_addr == phys + 65536);
        avpu_release_dma_buf(&more);
        CHECK(avpu_alloc_channel(enc, -1, need, "AVPU_REC", &more) == -1);
        avpu_release_dma_buf(&buf);
        CHECK(AL_Codec_Encode_Destroy(enc) == 0);
        CHECK(pool_free(8) == need && used() == before);
    }

    /* MemPoolFree unbinds */
    CHECK(OpenIMP_P2_PoolRelease(6) == 0);
    OpenIMP_P2_EncPoolReleased(6);
    CHECK(IMP_Encoder_GetPool(2) == -1 && IMP_Encoder_GetPool(3) == 8);
    CHECK(OpenIMP_P2_PoolRelease(5) == 0 && OpenIMP_P2_PoolRelease(8) == 0);
    CHECK(used() == base);
    printf("enc_pool_test: %s\n", fails ? "FAIL" : "PASS");
    return fails != 0;
}
