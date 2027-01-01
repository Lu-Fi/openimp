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
 * fixtures/t23_noring_*.txt: libimp 1.3.0 rate control + SliceInit under
 * emulation, shared reference ring off (tools/t23_noring_list.py, #2429).
 * One "vdma_word=value" per pair, in list order.
 *
 * Inputs that are free choices of a picture (buffer addresses, QP, vpu
 * channel, ring wrap row, macroblock rate-control words) are read from one
 * register of the vendor list; every other pair, also the other registers
 * that carry the same input, must then come out equal. */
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

static void compare(const char *path, int p, uint32_t w, uint32_t h)
{
    static h264_cabac_t cabac;
    T21H264SliceConfig c;
    size_t pairs = 0;
    size_t i;
    int bad = 0;
#if defined(PLATFORM_T23)
    /* see size_rules() */
    uint32_t vendor = (h - 1u) << 16 | (w - 1u);
    uint32_t window = (((h + 15u) & ~15u) - 1u) << 16 | (((w + 15u) & ~15u) - 1u);
#endif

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
#if defined(PLATFORM_T23)
        if ((stock[i * 2u + 1u] & 0xffffcu) == 0x50060u) {
            assert(stock[i * 2u] == vendor);
            stock[i * 2u] = window;
        }
#endif
        if (ours[i * 2u + 1u] == stock[i * 2u + 1u] &&
            ours[i * 2u] == stock[i * 2u])
            continue;
        if (bad++ < 20)
            printf("%s: pair %zu vendor %08x=%08x ours %08x=%08x\n", path, i,
                   stock[i * 2u + 1u], stock[i * 2u], ours[i * 2u + 1u],
                   ours[i * 2u]);
    }
    printf("%s: %zu pairs, %d differences\n", path, pairs, bad);
    assert(pairs == stock_pairs && bad == 0);
}

static uint32_t word(size_t pairs, uint32_t reg)
{
    size_t i;

    for (i = 0; i < pairs; i++)
        if ((ours[i * 2u + 1u] & 0xffffcu) == reg)
            return ours[i * 2u];
    assert(0);
    return 0;
}

#if defined(PLATFORM_T23)
/* The size rules of the T23 list, the same with and without the ring
 * (#2429): 1.3.0 rate control and SliceInit under unicorn with these sizes.
 * The window differs from the vendor on purpose (vendor: side - 1): whole
 * macroblocks, as the decoder predicts from them (#2710); at sides that are
 * no multiple of 8 the VPU stalls with the vendor word. */
static void size_rules(void)
{
    static const struct { uint16_t w, h; uint32_t window, fsc, emc; } v[] = {
        { 64, 64, 0x003f003fu, 0, 0x00040303u },
        { 320, 180, 0x00bf013fu, 0, 0x00040b13u },
        { 320, 240, 0x00ef013fu, 0, 0x00040e13u },
        { 480, 270, 0x010f01dfu, 0, 0x0004101du },
        { 528, 288, 0x011f020fu, 0, 0x00041120u },
        { 544, 288, 0x011f021fu, 0, 0x00001121u },
        { 636, 356, 0x016f027fu, 0, 0x00001627u },
        { 640, 350, 0x015f027fu, 0, 0x00001527u },
        { 640, 360, 0x016f027fu, 0, 0x00001627u },
        { 800, 624, 0x026f031fu, 0, 0x00002631u },
        { 816, 608, 0x025f032fu, 0, 0x00002532u },
        { 816, 609, 0x026f032fu, 0x08080303u, 0x00002632u },
        { 640, 1920, 0x077f027fu, 0, 0x00007727u },
        { 1920, 608, 0x025f077fu, 0, 0x00002577u },
        { 1920, 1080, 0x043f077fu, 0x08080303u, 0x00004377u },
        { 2304, 1296, 0x050f08ffu, 0x08080303u, 0x0000508fu },
    };
#else
/* The size rules of the T21 list (#2426, #2437).  Expected words: the 1.0.33
 * rate control and H264E_T21_SliceInit run under unicorn with these sizes
 * (tools/eprc_oracle.py Sim). */
static void size_rules(void)
{
    static const struct { uint16_t w, h; uint32_t window, fsc, emc; } v[] = {
        { 64, 64, 0x003f003fu, 0, 0x00040303u },
        { 320, 180, 0x00bf013fu, 0, 0x00040b13u },
        { 640, 180, 0x00bf027fu, 0, 0x00000b27u },
        { 480, 270, 0x010f01dfu, 0, 0x0004101du },
        { 528, 288, 0x011f020fu, 0, 0x00041120u },
        { 544, 288, 0x011f021fu, 0, 0x00001121u },
        { 636, 356, 0x016f027fu, 0, 0x00001627u },
        { 640, 360, 0x016f027fu, 0, 0x00001627u },
        { 800, 600, 0x025f031fu, 0, 0x00002531u },
        { 800, 624, 0x026f031fu, 0, 0x00002631u },
        { 816, 608, 0x025f032fu, 0, 0x00002532u },
        { 816, 609, 0x026f032fu, 0x88080303u, 0x00002632u },
        { 816, 624, 0x026f032fu, 0x88080303u, 0x00002632u },
        { 640, 1920, 0x077f027fu, 0, 0x00007727u },
        { 1920, 608, 0x025f077fu, 0, 0x00002577u },
        { 1280, 720, 0x02cf04ffu, 0x88080303u, 0x00002c4fu },
        { 1920, 1080, 0x043f077fu, 0x88080303u, 0x00004377u },
        { 1920, 1088, 0x043f077fu, 0x88080303u, 0x00004377u },
    };
#endif
    static h264_cabac_t cabac;
    unsigned int k, p, ring;

    for (k = 0; k < sizeof(v) / sizeof(v[0]); k++)
        for (p = 0; p < 2u; p++)
            for (ring = 0; ring < 2u; ring++) {
                T21H264SliceConfig c;
                size_t pairs = 0;

                memset(&c, 0, sizeof(c));
                c.slice_type = (uint8_t)p;
                c.width = v[k].w;
                c.height = v[k].h;
                c.mb_width = (uint8_t)((v[k].w + 15u) / 16u);
                c.mb_height = (uint8_t)((v[k].h + 15u) / 16u);
                c.last_mby = (uint8_t)(c.mb_height - 1u);
                c.qp = 30;
                c.cabac_state = cabac.state;
                c.raw[0] = 0x1000000u;
                c.raw[1] = 0x1400000u;
                c.stride[0] = c.stride[1] = c.mb_width * 16u;
                c.reference_y = 0x2000000u;
                c.reference_c = 0x2400000u;
                c.output_y = 0x3000000u;
                c.output_c = 0x3400000u;
                c.bitstream = 0x4000000u;
                c.scratch_base = 0x5000000u;
                c.ref_share = (uint8_t)ring;
                c.ring_wrap_rows = 0xffu;
                c.ring_start_y = 0x6000000u;
                c.ring_start_c = 0x6400000u;
                c.descriptor = ours;
                c.descriptor_words = WORDS;
                assert(T21_H264_BuildDescriptor(&c, &pairs) == 0);
                assert(word(pairs, 0x40120) == 0u && word(pairs, 0x800dc) == 0u);
                c.chroma_qp_offset = -3;
                assert(T21_H264_BuildDescriptor(&c, &pairs) == 0);
                assert(word(pairs, 0x40120) == 0x1du && word(pairs, 0x800dc) == 0x1d000000u);
                if (p) {
                    assert(word(pairs, 0x50060) == v[k].window);
                    assert(word(pairs, 0x5004c) == v[k].fsc);
                }
#if defined(PLATFORM_T23)
                if (p) {
                    assert(word(pairs, 0x50040) == 0x871f5008u);
                    assert(word(pairs, 0x50048) == 0x02000200u);
                    assert(word(pairs, 0x50000) == 0x547fd9b1u);
                }
                assert(word(pairs, 0xb0000) ==
                       (p ? 0x0002ff63u : 0x0002ff21u));
#else
                assert(word(pairs, 0xb0000) ==
                       (p ? 0x0002ffffu : 0x0002ffbdu));
#endif
                assert(word(pairs, 0x30000) == v[k].emc);
                assert(word(pairs, 0x60014) == (ring ? 0x6000000u : 0u));
                assert(word(pairs, 0x60018) == (ring ? 0x6400000u : 0u));
                /* bit 7: the VPU repeats line 7 of the last macroblock row;
                 * vendor: at every height that is no multiple of 16 */
                assert((word(pairs, 0x40000) & 0x80u) ==
                       (v[k].h % 16u ? 0x80u : 0u));
                /* the visible size stays in the loop-filter registers */
                assert(word(pairs, 0xb0004) ==
                       ((v[k].h - 1u) << 16 | (v[k].w - 1u)));
            }
}

/* 0x5007c from the statistics of the last picture (#2438).  "vendor":
 * FRAME_END, h264_api_enc and SliceInit of T21 1.0.33 and T23 1.3.0 (same
 * results) under unicorn with these registers.  Ours is the same word for
 * sums >= 0; the vendor divides a negative sum as an unsigned one. */
static void mean_motion(void)
{
    static const struct { uint32_t counts, sum0, sum1, vendor, word; } v[] = {
        { 0, 0, 0, 0, 0 },
        { 0x00100020u, 1000, 2000, 0x007d001fu, 0x007d001fu },
        { 0x00100000u, 1000, 2000, 0, 0 },
        { 0x00000020u, 1000, 2000, 0, 0 },
        { 0x0e100e10u, 0x12345u, 0x54321u, 0x005f0014u, 0x005f0014u },
        { 0x00010001u, 0x80000000u, 5, 0x00050000u, 0x00050000u },
        { 0x00030007u, 0xffffffffu, 0xffffffffu, 0x05550924u, 0 },
        { 0x00030002u, 0xfffffffbu, 0xfffffff7u, 0x05520ffdu, 0x0ffd0ffeu },
        { 0x00030003u, 0xfffffffdu, 3, 0x00010554u, 0x00010fffu },
    };
    unsigned int k;

    for (k = 0; k < sizeof(v) / sizeof(v[0]); k++) {
        if ((int32_t)v[k].sum0 >= 0 && (int32_t)v[k].sum1 >= 0)
            assert(v[k].word == v[k].vendor);
        assert(T21_H264_MeanMotion(v[k].counts, v[k].sum0, v[k].sum1) ==
               v[k].word);
    }
}

int main(void)
{
    h264_cabac_init();
    mean_motion();
#if defined(PLATFORM_T23)
    compare("fixtures/t23_stock_I.txt", 0, 1280, 720);
    compare("fixtures/t23_stock_P.txt", 1, 1280, 720);
    compare("fixtures/t23_stock_sub_P.txt", 1, 640, 360);
    compare("fixtures/t23_noring_320x180_I.txt", 0, 320, 180);
    compare("fixtures/t23_noring_320x180_P.txt", 1, 320, 180);
    compare("fixtures/t23_noring_2304x1296_I.txt", 0, 2304, 1296);
    compare("fixtures/t23_noring_2304x1296_P.txt", 1, 2304, 1296);
#else
    compare("fixtures/t21_stock_I.txt", 0, 1280, 720);
    compare("fixtures/t21_stock_sub_P.txt", 1, 640, 360);
#endif
    size_rules();
    return 0;
}
