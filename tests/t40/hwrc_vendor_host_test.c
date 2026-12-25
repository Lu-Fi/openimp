/*
 * Vendor HW rate-control details (built for PLATFORM_T40 and PLATFORM_T41
 * from the real src/t40/codec-t40.c).
 *
 * #2382 (E1b-59, T40): EP3 tables without pMaxPictureSize. Vendor
 * T40 1.3.1 PreprocessHwRateCtrl (RateCtrl_7.c.o 0x210-0x69c) writes Q20
 * factors into words 2 (rows 0-6) and 4 (rows 0-5) of every row record when
 * the picture class has no pMaxPictureSize, and zero when it has one.
 *
 * #2380 (T41): SetChnMaxPictureSize on a channel created without a maximum
 * is applied (beyond vendor, docs/OPENIMP_BEYOND_VENDOR.md): the vendor
 * either ignores it or fails every later picture.
 *
 * #2405 (T40, T41): run-time SetBitRate updates uMaxBitRate as the vendor.
 */
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "t40/codec-t40.c"

int openimp_log_level = 0;
void imp_log_emit(int prio, const char *tag, const char *fmt, ...)
{
    (void)prio; (void)tag; (void)fmt;
}

static int fails;
#define CHECK(c) do { if (!(c)) { fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #c); fails++; } } while (0)

#if defined(AVPU_T40_NATIVE)
static const uint32_t word2[7] = {
    0x300000u, 0x2cccccu, 0x299999u, 0x266666u, 0x233333u, 0x200000u,
    0x1cccccu,
};
static const uint32_t word4[7] = {
    0x1e0000u, 0x1cccccu, 0x1b9999u, 0x1a6666u, 0x193333u, 0x180000u, 0u,
};

static void test_t40_ep3_q20(void)
{
    ALAvpuContext *ctx = calloc(1, sizeof(*ctx));
    size_t size = AVPU_T40_EP3_SLOT_SIZE * AVPU_T40_EP3_SLOT_COUNT;
    uint8_t *ring = calloc(1, size);
    unsigned int slot, row;

    if (!ctx || !ring) {
        fails++;
        return;
    }
    ctx->rec_trace_buf.map = ring;
    ctx->rec_trace_buf.size = size;
    ctx->bitrate = 1000000u;
    ctx->rc_mode = HW_RC_MODE_CBR;

    /* uMaxPictureSize 0: the factors in every slot */
    CHECK(avpu_t40_init_ep3_ring(ctx) == AVPU_T40_EP3_DATA_SIZE *
                                         AVPU_T40_EP3_SLOT_COUNT);
    for (slot = 0u; slot < AVPU_T40_EP3_SLOT_COUNT; ++slot) {
        const uint32_t *w =
            (const uint32_t *)(ring + slot * AVPU_T40_EP3_SLOT_SIZE);

        for (row = 0u; row < 7u; ++row) {
            CHECK(w[row * 8u + 2u] == word2[row]);
            CHECK(w[row * 8u + 4u] == word4[row]);
        }
        for (row = 7u; row < 11u; ++row)
            CHECK(w[row * 8u + 2u] == 0u && w[row * 8u + 4u] == 0u);
        CHECK(w[1] == 0x0c090706u && w[5] == 0x130e0a08u);
    }

    /* uMaxPictureSize set: words 2 / 4 zero, row 0 from the maximum */
    ctx->t40_max_picture_bits = 2000000u;
    CHECK(avpu_t40_init_ep3_ring(ctx) != 0u);
    for (slot = 0u; slot < AVPU_T40_EP3_SLOT_COUNT; ++slot) {
        const uint32_t *w =
            (const uint32_t *)(ring + slot * AVPU_T40_EP3_SLOT_SIZE);

        for (row = 0u; row < 11u; ++row)
            CHECK(w[row * 8u + 2u] == 0u && w[row * 8u + 4u] == 0u);
    }
    CHECK(((const uint32_t *)(ring + 2u * AVPU_T40_EP3_SLOT_SIZE))[0] ==
          0x2b7cd0u);

    free(ring);
    free(ctx);
}
#endif

#if defined(PLATFORM_T41)
static void test_t41_runtime_max_without_create_max(void)
{
    AL_CodecEncode *enc = calloc(1, sizeof(*enc));

    if (!enc) {
        fails++;
        return;
    }
    /* CreateChn with uMaxPictureSize 0: every class unset */
    CHECK(AL_Codec_Encode_SetMaxPictureSizeT41(enc, 0u, 0u, 0) == 0);
    CHECK(enc->t41_max_picture_bits[0] == 0u &&
          enc->t41_max_picture_bits[1] == 0u &&
          enc->t41_max_picture_bits[2] == 0u);
    /* SetChnMaxPictureSize 200 / 40 kbit: applied (vendor: no effect or
     * EIO on every later picture) */
    CHECK(AL_Codec_Encode_SetMaxPictureSizeT41(enc, 200000u, 40000u, 1) == 0);
    CHECK(enc->t41_max_picture_bits[2] == 200000u);
    CHECK(enc->t41_max_picture_bits[1] == 40000u);
    CHECK(enc->avpu.t41_max_picture_bits[2] == 200000u);
    free(enc);
}
#endif

/* #2405: run-time SetBitRate updates the maximum as vendor
 * AL_Codec_Encode_SetBitRate (T41 1.2.5 lib_codec.c.o 0x2930-0x29a4, T40
 * 1.3.1 0x250c-0x2580): CBR max = target, VBR / capped VBR / capped
 * quality max = maxBitRate, other modes unchanged. The maximum feeds word
 * 178 (T41), the T40 EP3 targets and the Allegro RC parameters. */
static void test_runtime_max_bitrate(void)
{
    static const uint32_t modes[] = { 2u, 4u, 8u };
    AL_CodecEncode *enc = calloc(1, sizeof(*enc));
    T31AlRcParam p;
    T31AlGopParam g;

    if (!enc) {
        fails++;
        return;
    }
    for (unsigned int i = 0; i < sizeof(modes) / sizeof(modes[0]); ++i) {
        enc->rc_al_mode = modes[i];
        enc->rc_max_bitrate = enc->avpu.t31_max_bitrate = 1500000u;
        enc->avpu.rc_mode = HW_RC_MODE_VBR;
        CHECK(AL_Codec_Encode_SetBitRate(enc, 1000000, 3000000) == 0);
        CHECK(enc->avpu.bitrate == 1000000u);
        CHECK(enc->rc_max_bitrate == 3000000u);
        CHECK(enc->avpu.t31_max_bitrate == 3000000u);
        avpu_t31_al_param(&enc->avpu, &p, &g);
        CHECK(p.target_bitrate == 1000000u && p.max_bitrate == 3000000u);
    }
    /* CBR: the target is the maximum, whatever maxBitRate says */
    enc->rc_al_mode = 1u;
    enc->avpu.rc_mode = HW_RC_MODE_CBR;
    CHECK(AL_Codec_Encode_SetBitRate(enc, 2000000, 5000000) == 0);
    CHECK(enc->rc_max_bitrate == 2000000u &&
          enc->avpu.t31_max_bitrate == 2000000u);
    /* other AL modes (FIXQP): the maximum stays */
    enc->rc_al_mode = 0u;
    enc->rc_max_bitrate = enc->avpu.t31_max_bitrate = 1234000u;
    CHECK(AL_Codec_Encode_SetBitRate(enc, 800000, 900000) == 0);
    CHECK(enc->rc_max_bitrate == 1234000u &&
          enc->avpu.t31_max_bitrate == 1234000u);
    free(enc);
}

int main(void)
{
#if defined(AVPU_T40_NATIVE)
    test_t40_ep3_q20();
#endif
#if defined(PLATFORM_T41)
    test_t41_runtime_max_without_create_max();
#endif
    test_runtime_max_bitrate();
    if (fails) {
        fprintf(stderr, "hwrc-vendor: %d failure(s)\n", fails);
        return 1;
    }
    printf("hwrc-vendor: OK\n");
    return 0;
}
