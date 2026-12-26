/*
 * T40 command words versus the vendor libimp 1.3.1 (host test, no camera).
 *
 * Every expected value below is a word from a vendor command list or EP1
 * table captured at the AVPU push on the Eufy T40XP (SC830AI, H.264 High):
 * cmd[0x12] bits 27:24, the HWRC targets cmd[0x15]/cmd[0x16], the first
 * slice QP for iInitialQP -1, the IDR period and the FixQP lambda words.
 */
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include "t40/t40_vendor_cmd.h"
#include "t40/t40_ep1.h"
#include "alcodec/EncHwScalingList.h"

/* t40_ep1.c's scaling-list helpers live in the alcodec objects */
void AL_AVC_GenerateHwScalingList(const void *s, void *t) { (void)s; (void)t; }
void AL_AVC_WriteEncHwScalingList(const void *s, const void *t,
    uint32_t *o)
{ (void)s; (void)t; (void)o; }
void AL_AVC_WriteEncHwScalingListT41(const void *s, const void *t,
    uint32_t *o)
{ (void)s; (void)t; (void)o; }

/* HEVC: keep the scaling-list block the EP1 init hands to the generator and
 * mark the output position of the table writer. */
static uint8_t hevc_scl[0x5c0];
static int hevc_gen_calls;
static uint8_t *hevc_write_out;
void AL_HEVC_GenerateHwScalingList(const void *s, void *t)
{ (void)t; memcpy(hevc_scl, s, sizeof(hevc_scl)); ++hevc_gen_calls; }
void AL_HEVC_WriteEncHwScalingList(const void *s, const void *t,
    uint32_t *o)
{ (void)s; (void)t; hevc_write_out = (uint8_t *)o; }


static int failures;

#define EXPECT(cond, ...) do { if (!(cond)) { printf("FAIL: " __VA_ARGS__); \
    printf("\n"); ++failures; } } while (0)

struct hwrc_case {
    uint32_t w, h, kbps, max_kbps, fps, groups;
    uint32_t i15, p15, w16;
};

/* Vendor libimp 1.3.1 HEVC_EncUtils.c.o .rodata: AL_HEVC_DefaultScalingLists8x8
 * (0x14, intra then inter, raster) and ...4x4 (0x94, flat). */
static const uint8_t vendor_hevc_def8[0x80] = {
    0x10, 0x10, 0x10, 0x10, 0x11, 0x12, 0x15, 0x18, 0x10, 0x10, 0x10, 0x10,
    0x11, 0x13, 0x16, 0x19, 0x10, 0x10, 0x11, 0x12, 0x14, 0x16, 0x19, 0x1d,
    0x10, 0x10, 0x12, 0x15, 0x18, 0x1b, 0x1f, 0x24, 0x11, 0x11, 0x14, 0x18,
    0x1e, 0x23, 0x29, 0x2f, 0x12, 0x13, 0x16, 0x1b, 0x23, 0x2c, 0x36, 0x41,
    0x15, 0x16, 0x19, 0x1f, 0x29, 0x36, 0x46, 0x58, 0x18, 0x19, 0x1d, 0x24,
    0x2f, 0x41, 0x58, 0x73, 0x10, 0x10, 0x10, 0x10, 0x11, 0x12, 0x14, 0x18,
    0x10, 0x10, 0x10, 0x11, 0x12, 0x14, 0x18, 0x19, 0x10, 0x10, 0x11, 0x12,
    0x14, 0x18, 0x19, 0x1c, 0x10, 0x11, 0x12, 0x14, 0x18, 0x19, 0x1c, 0x21,
    0x11, 0x12, 0x14, 0x18, 0x19, 0x1c, 0x21, 0x29, 0x12, 0x14, 0x18, 0x19,
    0x1c, 0x21, 0x29, 0x36, 0x14, 0x18, 0x19, 0x1c, 0x21, 0x29, 0x36, 0x47,
    0x18, 0x19, 0x1c, 0x21, 0x29, 0x36, 0x47, 0x5b,
};

/* Vendor AL_HEVC_GenerateSPS (AL_SCL_DEFAULT) writes, relative to the
 * scaling block (SPS + 546): DC 0x30..0x36 and 0x39, intra 8x8 lists at
 * 0x1bc/0x1fc/0x23c (8x8), 0x33c/0x37c/0x3bc (16x16), 0x4bc (32x32), inter
 * at +0xc0 of each group (32x32 inter 0x57c), flat 4x4 at 0x3c + m * 0x40. */
static void test_hevc_scaling_list(void)
{
    static uint8_t ep1[0x6400];
    static const uint32_t intra[7] = { 0x1bc, 0x1fc, 0x23c, 0x33c, 0x37c,
                                       0x3bc, 0x4bc };
    static const uint32_t inter[7] = { 0x27c, 0x2bc, 0x2fc, 0x3fc, 0x43c,
                                       0x47c, 0x57c };
    uint8_t expect[0x5c0];
    unsigned int i;

    memset(expect, 0, sizeof(expect));
    for (i = 0; i < 7u; ++i) {
        memcpy(expect + intra[i], vendor_hevc_def8, 0x40);
        memcpy(expect + inter[i], vendor_hevc_def8 + 0x40, 0x40);
    }
    for (i = 0; i < 6u; ++i)
        memset(expect + 0x3c + i * 0x40, 0x10, 0x10);
    for (i = 0x30; i <= 0x36; ++i)
        expect[i] = 0x10;
    expect[0x39] = 0x10;

    hevc_gen_calls = 0;
    hevc_write_out = NULL;
    EXPECT(openimp_t40_init_hevc_ep1(ep1, sizeof(ep1), 0) == 0,
           "HEVC EP1 init without scaling lists");
    EXPECT(hevc_gen_calls == 0, "no scaling table without scaling lists");

    EXPECT(openimp_t40_init_hevc_ep1(ep1, sizeof(ep1), 1) == 0,
           "HEVC EP1 init with scaling lists");
    EXPECT(hevc_gen_calls == 1, "scaling table generated once");
    EXPECT(hevc_write_out == ep1 + 0x100, "scaling table at EP1+0x100");
    for (i = 0; i < sizeof(expect); ++i)
        if (hevc_scl[i] != expect[i])
            break;
    EXPECT(i == sizeof(expect), "HEVC default scaling block differs at 0x%x",
           i);
    EXPECT(openimp_t40_init_hevc_ep1(ep1, 0x63ffu, 1) != 0,
           "EP1 below 0x6400 refused");
}

int main(void)
{
    /* vendor cmd[0x12] = 0x873ff3ff / 0x803ff3ff / 0x883ff3ff / 0x823ff3ff */
    static const uint32_t widths[4] = { 3840u, 1920u, 1280u, 640u };
    static const uint32_t nibble[4] = { 7u, 0u, 8u, 2u };
    /* vendor cmd[0x14..0x16] (groups from cmd[0x14] bits 15:6 + 1) */
    static const struct hwrc_case hw[] = {
        { 3840, 2160, 6000, 6000, 20, 240, 0x149dc, 0xeb9d, 0x8ae },
        { 3840, 2160, 6000, 6000, 15, 240, 0x149dc, 0xeb9d, 0xb92 },
        { 3840, 2160, 6000, 8000, 20, 240, 0x149dc, 0xeb9d, 0xb92 }, /* VBR */
        { 1920, 1080, 3000, 3000, 20, 8, 0x15d4, 0xf97, 0x93 },
        { 640, 360, 1000, 1000, 20, 5, 0x2856, 0x1ccf, 0x10f },
    };
    uint8_t ep1[0x200];
    uint32_t word;
    unsigned int i;

    for (i = 0; i < 4u; ++i)
        EXPECT(t40_vendor_cmd12_hi(widths[i]) == nibble[i],
               "cmd12 nibble %u: %u", widths[i], t40_vendor_cmd12_hi(widths[i]));

    for (i = 0; i < sizeof(hw) / sizeof(hw[0]); ++i) {
        uint32_t lcus = ((hw[i].w + 15u) >> 4) * ((hw[i].h + 15u) >> 4);
        uint32_t w15, w16;

        t40_vendor_hwrc_targets(hw[i].kbps * 1000ull, hw[i].max_kbps * 1000ull,
                                hw[i].fps, 1u, lcus, hw[i].groups, 1,
                                &w15, &w16);
        EXPECT(w15 == hw[i].i15 && w16 == hw[i].w16,
               "hwrc IDR case %u: %#x %#x", i, w15, w16);
        t40_vendor_hwrc_targets(hw[i].kbps * 1000ull, hw[i].max_kbps * 1000ull,
                                hw[i].fps, 1u, lcus, hw[i].groups, 0,
                                &w15, &w16);
        EXPECT(w15 == hw[i].p15, "hwrc P case %u: %#x", i, w15);
    }

    /* vendor IDR slice QP for iInitialQP -1 (cmd[0x03] bits 21:16) */
    EXPECT(t40_vendor_initial_qp(6000000u, 20u, 3840u * 2160u, 0, 15, 48) == 39,
           "initial QP 4K 6M 20fps");
    EXPECT(t40_vendor_initial_qp(6000000u, 15u, 3840u * 2160u, 0, 15, 48) == 36,
           "initial QP 4K 6M 15fps");
    EXPECT(t40_vendor_initial_qp(3000000u, 20u, 1920u * 1080u, 0, 15, 48) == 32,
           "initial QP 1080p 3M");
    EXPECT(t40_vendor_initial_qp(1000000u, 20u, 640u * 360u, 0, 15, 48) == 21,
           "initial QP 360p 1M");
    EXPECT(t40_vendor_initial_qp(100000000u, 20u, 640u * 360u, 0, 15, 48) == 15,
           "initial QP past the table");

    /* vendor cmd[0x17] bits 31:24 for iMinQP/iMaxQP 15/48 and 20/44 */
    EXPECT(t40_vendor_hwrc_min_qp(15u, 48u) == 16u, "hw min 15/48");
    EXPECT(t40_vendor_hwrc_min_qp(20u, 44u) == 20u, "hw min 20/44");

    /* vendor IDR positions: GOP 40 x 2 -> 80, 20 x 2 and 40 x 1 -> 40 */
    EXPECT(t40_vendor_gop_length(40u, 2u) == 80u, "gop 40x2");
    EXPECT(t40_vendor_gop_length(20u, 2u) == 40u, "gop 20x2");
    EXPECT(t40_vendor_gop_length(40u, 1u) == 40u, "gop 40x1");
    EXPECT(t40_vendor_gop_length(40u, 0u) == 40u, "gop 40x0");

    /* #455: vendor glue at the first picture, whole seconds rounded down
     * (Eufy light-box pass 2026-11-12: GOP 25 / 50 at 20 fps -> IDR every
     * 20 / 40 pictures) */
    EXPECT(t40_vendor_start_gop(25u, 20u, 1u) == 20u, "start 25@20");
    EXPECT(t40_vendor_start_gop(50u, 20u, 1u) == 40u, "start 50@20");
    EXPECT(t40_vendor_start_gop(40u, 20u, 1u) == 40u, "start 40@20");
    EXPECT(t40_vendor_start_gop(30u, 25u, 1u) == 25u, "start 30@25");
    EXPECT(t40_vendor_start_gop(10u, 20u, 1u) == 10u, "start under 1 s kept");
    EXPECT(t40_vendor_start_gop(25u, 40u, 2u) == 20u, "start 25@40/2");
    EXPECT(t40_vendor_start_gop(25u, 0u, 1u) == 25u, "start rate 0 kept");
    /* run-time GOP: whole seconds rounded up */
    EXPECT(t40_vendor_set_gop(25u, 20u, 1u) == 40u, "set 25@20");
    EXPECT(t40_vendor_set_gop(40u, 20u, 1u) == 40u, "set 40@20");
    EXPECT(t40_vendor_set_gop(5u, 20u, 1u) == 20u, "set 5@20");
    /* ValidateGopParam: IDR distance up to a multiple of the rate */
    EXPECT(t40_vendor_idr_distance(20u, 1u, 20u, 1u) == 20u, "idr 20x1@20");
    EXPECT(t40_vendor_idr_distance(20u, 2u, 20u, 1u) == 40u, "idr 20x2@20");
    EXPECT(t40_vendor_idr_distance(25u, 1u, 20u, 1u) == 40u, "idr 25x1@20");
    EXPECT(t40_vendor_idr_distance(10u, 1u, 20u, 1u) == 20u, "idr 10x1@20");
    EXPECT(t40_vendor_idr_distance(990u, 1u, 20u, 1u) == 980u, "idr cap");
    EXPECT(t40_vendor_idr_distance(0u, 1u, 20u, 1u) == 0u, "idr 0");

    /* T41 float glue (#475, vendor run on .32): not floored at the first
     * picture, one second added for a run-time GOP that is not whole seconds */
    EXPECT(t41_vendor_start_gop(25u, 20u, 1u, 20u, 1u) == 25u, "t41 start 25@20");
    EXPECT(t41_vendor_start_gop(30u, 25u, 1u, 25u, 1u) == 30u, "t41 start 30@25");
    EXPECT(t41_vendor_start_gop(50u, 20u, 1u, 20u, 1u) == 50u, "t41 start 50@20");
    EXPECT(t41_vendor_start_gop(25u, 20u, 1u, 40u, 1u) == 50u, "t41 rate change");
    EXPECT(t41_vendor_start_gop(25u, 0u, 1u, 20u, 1u) == 25u, "t41 start rate 0");
    EXPECT(t41_vendor_set_gop(25u, 20u, 1u) == 45u, "t41 set 25@20");
    EXPECT(t41_vendor_set_gop(30u, 20u, 1u) == 50u, "t41 set 30@20");
    EXPECT(t41_vendor_set_gop(40u, 20u, 1u) == 40u, "t41 set 40@20");
    EXPECT(t41_vendor_set_gop(20u, 20u, 1u) == 20u, "t41 set 20@20");
    EXPECT(t41_vendor_set_gop(5u, 20u, 1u) == 25u, "t41 set 5@20");
    EXPECT(t41_vendor_set_gop(25u, 0u, 1u) == 25u, "t41 set rate 0");
    /* vendor IDR distances through ValidateGopParam (device: 40, 60, 50) */
    EXPECT(t40_vendor_idr_distance(t41_vendor_start_gop(25u, 20u, 1u, 20u, 1u), 1u, 20u, 1u) == 40u, "t41 idr create 25@20");
    EXPECT(t40_vendor_idr_distance(t41_vendor_set_gop(25u, 20u, 1u), 1u, 20u, 1u) == 60u, "t41 idr set 25@20");
    EXPECT(t40_vendor_idr_distance(t41_vendor_start_gop(30u, 25u, 1u, 25u, 1u), 1u, 25u, 1u) == 50u, "t41 idr create 30@25");
    EXPECT(t40_vendor_idr_distance(t41_vendor_start_gop(50u, 20u, 1u, 20u, 1u), 1u, 20u, 1u) == 60u, "t41 idr create 50@20");

    /* vendor FixQP EP1 words (libimp 1.3.1, #443 capture at 1080p and
     * 360p): the intra-only form keeps the intra lane (byte 2) only */
    memset(ep1, 0xa5, sizeof(ep1));
    EXPECT(openimp_t40_update_fixqp_ep1(ep1, sizeof(ep1), 1) == 0, "ep1 idr");
    memcpy(&word, ep1 + 25 * 4, 4);
    EXPECT(word == 0x00020000u, "EP1 IDR QP25 %#x", word);
    memcpy(&word, ep1 + 30 * 4, 4);
    EXPECT(word == 0x00060000u, "EP1 IDR QP30 %#x", word);
    memcpy(&word, ep1 + 51 * 4, 4);
    EXPECT(word == 0x00500000u, "EP1 IDR QP51 %#x", word);
    EXPECT(ep1[0xd0] == 0xa5, "EP1 update stays inside the lambda words");
    EXPECT(openimp_t40_update_fixqp_ep1(ep1, sizeof(ep1), 0) == 0, "ep1 p");
    memcpy(&word, ep1 + 22 * 4, 4);
    EXPECT(word == 0x02020200u, "EP1 P QP22 %#x", word);
    memcpy(&word, ep1 + 30 * 4, 4);
    EXPECT(word == 0x08060800u, "EP1 P QP30 %#x", word);
    memcpy(&word, ep1 + 0 * 4, 4);
    EXPECT(word == 0x01010100u, "EP1 P QP0 %#x", word);
    memcpy(&word, ep1 + 51 * 4, 4);
    EXPECT(word == 0x6b506b00u, "EP1 P QP51 %#x", word);
    /* the T31 table (HEVC, OPENIMP_T40_LDA131=0) */
    EXPECT(openimp_t40_update_fixqp_ep1_table(ep1, sizeof(ep1), 0, 1) == 0, "ep1 p t31");
    memcpy(&word, ep1 + 30 * 4, 4);
    EXPECT(word == 0x08030800u, "EP1 P QP30 t31 %#x", word);
    memcpy(&word, ep1 + 51 * 4, 4);
    EXPECT(word == 0x6b286b00u, "EP1 P QP51 t31 %#x", word);

    test_hevc_scaling_list();

    if (failures) {
        printf("t40 vendor cmd test: %d failures\n", failures);
        return 1;
    }
    printf("t40 vendor cmd test: ok\n");
    return 0;
}
