/* T21 / T23 H.264 command lists compared value by value with lists the
 * vendor libraries built (#2379, review E2-32).
 *
 * fixtures/t21_stock_*.txt: libimp 1.0.33 on a T21 (two channels, 1280x720
 * and 640x360, recorded at the soc_vpu run request, #825).
 * fixtures/t23_stock_*.txt: libimp 1.3.0 with the SDK sample on the emulated
 * T23 (same two sizes, IVDC source on the main channel, #799).
 * The T21 main-channel P lists of that recording mix words of two pictures
 * (0x5006c and 0xb0014 name different references), so only the sub P list
 * is kept.
 * One "vdma_word=value" per pair, in list order.
 *
 * Inputs that are free choices of a picture (buffer addresses, QP, vpu
 * channel, ring wrap row, macroblock rate-control words) are read from one
 * register of the vendor list; every other pair, also the other registers
 * that carry the same input, must then come out equal.  Differences that
 * are known and wanted are listed in known_difference(). */
#include <assert.h>
#include <stdio.h>
#include <string.h>

#include "t21/t21_h264_descriptor.h"
#include "common.h"
#include "cabac.h"

#define WORDS 8192u

static uint32_t stock[WORDS];
static uint32_t ours[WORDS];
static size_t stock_pairs;

static void load_stock(const char *path)
{
    FILE *file = fopen(path, "r");
    unsigned int word;
    unsigned int value;

    assert(file);
    stock_pairs = 0;
    while (fscanf(file, "%x=%x", &word, &value) == 2) {
        assert(stock_pairs * 2u + 2u <= WORDS);
        stock[stock_pairs * 2u] = value;
        stock[stock_pairs * 2u + 1u] = word;
        stock_pairs++;
    }
    fclose(file);
}

static uint32_t in(uint32_t reg)
{
    size_t i;

    for (i = 0; i < stock_pairs; i++)
        if ((stock[i * 2u + 1u] & 0xffffcu) == reg)
            return stock[i * 2u];
    fprintf(stderr, "register 0x%05x not in the vendor list\n", reg);
    assert(0);
    return 0;
}

/* The exact words where OpenIMP is known to differ from the vendor (T21 P
 * lists, #2426); a new value on either side is an error.  T23: none. */
static int known_difference(const T21H264SliceConfig *c, uint32_t reg,
                            uint32_t vendor, uint32_t open)
{
#if !defined(PLATFORM_T23)
    if (!c->slice_type || c->ref_share)
        return 0;
    switch (reg) {
    case 0x50060:   /* motion search window: vendor macroblock-aligned */
        return vendor == ((c->mb_height * 16u - 1u) << 16 |
                          (c->mb_width * 16u - 1u)) &&
               open == ((c->height - 1u) << 16 | (c->width - 1u));
    case 0x5004c:   /* vendor 0 below 51 x 39 macroblocks */
        return (c->mb_width < 51u || c->mb_height < 39u) && vendor == 0 &&
               open == 0x88080303u;
    case 0x60014:   /* ring start, unused without ring (0x60004 bit 30) */
        return vendor == 0 && open == c->reference_y;
    case 0x60018:
        return vendor == 0 && open == c->reference_c;
    case 0xb0000:   /* vendor sets bits 1 and 6 for P (0xff) */
        return vendor == 0x0002ffffu && open == 0x0002ffbdu;
    default:
        return 0;
    }
#else
    (void)c;
    (void)reg;
    (void)vendor;
    (void)open;
    return 0;
#endif
}

static void compare(const char *path, int p, uint32_t w, uint32_t h,
                    int expected_known)
{
    static h264_cabac_t cabac;
    T21H264SliceConfig c;
    size_t pairs = 0;
    size_t i;
    int bad = 0;
    int known = 0;

    load_stock(path);
    memset(&c, 0, sizeof(c));
    c.slice_type = (uint8_t)p;
    c.mb_width = (uint8_t)((w + 15u) / 16u);
    c.mb_height = (uint8_t)((h + 15u) / 16u);
    c.last_mby = (uint8_t)(c.mb_height - 1u);
    c.width = (uint16_t)w;
    c.height = (uint16_t)h;
    c.raw_format = 8;
    c.qp = (uint8_t)(in(0x40074) >> 8) & 0x3fu;
    memset(&cabac, 0, sizeof(cabac));
    h264_cabac_context_init(&cabac, p ? SLICE_TYPE_P : SLICE_TYPE_I, c.qp, 0);
    c.cabac_state = cabac.state;
    c.raw[0] = in(0x40010);
    c.raw[1] = in(0x40014);
    c.stride[0] = c.stride[1] = w;
    if ((in(0x40038) & 0xffffu) != w)
        c.raw_stride = in(0x40038) & 0xffffu;
    c.reference_y = in(0xb0014);
    c.reference_c = in(0xb0018);
    c.output_y = in(0x60008);
    c.output_c = in(0x6000c);
    c.bitstream = in(0x90024);
    c.scratch_base = in(0x30018);
    c.scratch_offset[0] = in(0x3004c) - c.scratch_base;
    c.scratch_offset[1] = in(0x30050) - c.scratch_base;
    c.scratch_offset[2] = in(0x30054) - c.scratch_base;
    c.scratch_offset[3] = in(0x30058) - c.scratch_base;
    c.vpu_channel = (in(0x4010c) >> 24) & 0xfu;
    if (in(0x60004) & 0x40000000u) {
        c.ref_share = 1;
        c.ring_wrap_rows = (uint8_t)(in(0xb0000) >> 8);
        c.ring_start_y = in(0x60014);
        c.ring_start_c = in(0x60018);
        c.ring_end_y = in(0x6001c);
        c.ring_end_c = in(0x60020);
#if defined(PLATFORM_T23)
        c.ring_flags = T21_RING_VENDOR_ME;
#endif
    }
    c.mbrc = 1;
    c.mbrc_qp_flags = in(0x40074) & 0xc0ffu;
    for (i = 0; i < 7u; i++)
        c.mbrc_regs[i] = in(0x40078u + 4u * (uint32_t)i);
    c.descriptor = ours;
    c.descriptor_words = WORDS;
    assert(T21_H264_BuildDescriptor(&c, &pairs) == 0);
    if (pairs != stock_pairs)
        printf("%s: %zu pairs, vendor %zu\n", path, pairs, stock_pairs);
    for (i = 0; i < pairs && i < stock_pairs; i++) {
        uint32_t reg = stock[i * 2u + 1u] & 0xffffcu;

        if (ours[i * 2u + 1u] == stock[i * 2u + 1u] &&
            ours[i * 2u] == stock[i * 2u])
            continue;
        if (ours[i * 2u + 1u] == stock[i * 2u + 1u] &&
            known_difference(&c, reg, stock[i * 2u], ours[i * 2u])) {
            known++;
            continue;
        }
        if (bad++ < 20)
            printf("%s: pair %zu vendor %08x=%08x ours %08x=%08x\n", path, i,
                   stock[i * 2u + 1u], stock[i * 2u], ours[i * 2u + 1u],
                   ours[i * 2u]);
    }
    printf("%s: %zu pairs, %d known differences, %d unexpected\n", path,
           pairs, known, bad);
    assert(pairs == stock_pairs && bad == 0);
    /* a fixed difference must leave known_difference() too */
    assert(known == expected_known);
}

int main(void)
{
    h264_cabac_init();
#if defined(PLATFORM_T23)
    compare("fixtures/t23_stock_I.txt", 0, 1280, 720, 0);
    compare("fixtures/t23_stock_P.txt", 1, 1280, 720, 0);
    compare("fixtures/t23_stock_sub_P.txt", 1, 640, 360, 0);
#else
    compare("fixtures/t21_stock_I.txt", 0, 1280, 720, 0);
    compare("fixtures/t21_stock_sub_P.txt", 1, 640, 360, 5);
#endif
    return 0;
}
