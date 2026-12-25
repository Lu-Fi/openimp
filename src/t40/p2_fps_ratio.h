/*
 * Encoder frame rate num/den <-> AL settings FrameRate (+0x78, u16) and
 * ClkRatio (+0x7a, u16), shared by every SoC of the p2 encoder (#2220).
 * The AL frame rate is FrameRate * 1000 / ClkRatio.
 *
 * Vendor libimp: c_reduce_fraction(num, den) (gcd), then
 * FrameRate = (u16)num, ClkRatio = (u16)(den * 1000):
 *  - T31 1.1.6 encoder create 0x80ac8-0x80b0c, SetChnFrmRate path
 *    FUN_0008ece0 0x7f8fc-0x7f938 (den * 1000 & 0xfff8);
 *  - T40 1.3.1 channel_encoder_init 0x66ae0-0x66b18,
 *    on_encoder_group_data_update 0x65624-0x65654.
 * So the vendor keeps only rates whose reduced den <= 65; 30000/1001
 * becomes ClkRatio 17960 (about 1670 fps).
 * Ours: the same bytes whenever the reduced pair fits (every n/1 rate);
 * otherwise (beyond vendor) FrameRate = ceil(num / den) and
 * ClkRatio = round(FrameRate * 1000 * den / num): 30000/1001 -> 30/1001.
 */
#ifndef OPENIMP_P2_FPS_RATIO_H
#define OPENIMP_P2_FPS_RATIO_H

#include <stdint.h>

static inline uint64_t p2_fps_ratio_gcd(uint64_t a, uint64_t b)
{
    while (b) {
        uint64_t t = a % b;
        a = b;
        b = t;
    }
    return a;
}

static inline void p2_fps_to_al(uint32_t num, uint32_t den,
                                uint16_t *frame_rate, uint16_t *clk_ratio)
{
    uint64_t g, rate, clk;

    if (!num)
        num = 25u;
    if (!den)
        den = 1u;
    g = p2_fps_ratio_gcd(num, den);
    num = (uint32_t)(num / g);
    den = (uint32_t)(den / g);

    if (num <= 0xffffu && (uint64_t)den * 1000u <= 0xffffu) {
        *frame_rate = (uint16_t)num;
        *clk_ratio = (uint16_t)(den * 1000u);
        return;
    }

    rate = ((uint64_t)num + den - 1u) / den;
    if (rate > 0xffffu)
        rate = 0xffffu;
    clk = (rate * 1000u * den + num / 2u) / num;
    if (clk < 1u)
        clk = 1u;
    if (clk > 0xffffu)
        clk = 0xffffu;
    *frame_rate = (uint16_t)rate;
    *clk_ratio = (uint16_t)clk;
}

/* Back to num/den: (FrameRate * 1000) / ClkRatio, reduced. */
static inline void p2_fps_from_al(uint16_t frame_rate, uint16_t clk_ratio,
                                  uint32_t *num, uint32_t *den)
{
    uint64_t n = (uint64_t)frame_rate * 1000u;
    uint64_t d = clk_ratio;
    uint64_t g;

    if (!frame_rate || !clk_ratio) {
        *num = frame_rate ? frame_rate : 25u;
        *den = 1u;
        return;
    }
    g = p2_fps_ratio_gcd(n, d);
    *num = (uint32_t)(n / g);
    *den = (uint32_t)(d / g);
}

#endif
