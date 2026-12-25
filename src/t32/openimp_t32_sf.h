/*
 * T32 / T33 super-frame thresholds (#2299, review E3-17): the limits the vendor applies to IMPEncoderSuperFrmCfg.
 *
 * Vendor T33 2.0.2.1 and T32 2.2.0 (libimp.so, same code in both):
 *  - IMP layer, IMP_Encoder_SetSuperFrameCfg (T33 0xf1b54..0xf1b88, T32 0xea328..0xea358): the I threshold is
 *    an unsigned min with (stream buffer size - 8320) x 8 (channel word +12); nothing else is touched.
 *  - CreateChn default: channel_i264e_encoder_init / channel_i265e_encoder_init (T33 0xd9500 / 0xd9ea0, T32
 *    0xd56a4 / 0xd6044) set the I threshold to (stream buffer size - 8320) x 8; P / B come from
 *    i264e_param_default (19660800, 14043429, 10802638) or i265e_param_default (0, 0, 0); re-encode 1.
 *  - Codec Set (i264e_super_rc_set / I265eReconfig::setSuperRc): c_clip3 of the mode (H.264 0..3, H.265 0..2),
 *    H.265 rcPriority 0..2, maxReEncodeTimes 1..3.
 *  - Codec check at create and at the IDR that takes the new values: H.264 i264e_validate_parameters (T33
 *    0x6f1b4..0x6f298, T32 0x6c674..), H.265 I265e::configure (T33 0x81b74..0x81cd8, T32 0x7ef98..).
 * The getter reads the codec's values, so it returns the result of all of these.
 */
#ifndef OPENIMP_T32_SF_H
#define OPENIMP_T32_SF_H

#include <stdint.h>

enum { T32_SF_MODE, T32_SF_I, T32_SF_P, T32_SF_B, T32_SF_PRIO, T32_SF_REENC, T32_SF_N };

static inline int32_t t32_sf_clip3(int32_t v, int32_t lo, int32_t hi)
{
    return v < lo ? lo : v > hi ? hi : v;       /* vendor c_clip3 (signed) */
}

/* IMP-layer upper bound of the I threshold: (bs_size - 8320) x 8, 32-bit wrap as the vendor's addu / sll */
static inline uint32_t t32_sf_imp_max(uint32_t bs_size)
{
    return (bs_size - 8320u) * 8u;
}

/* codec Set clips (H.264 codec 1, H.265 codec 2) */
static inline void t32_sf_set_clip(int codec, uint32_t v[T32_SF_N])
{
    v[T32_SF_MODE] = (uint32_t)t32_sf_clip3((int32_t)v[T32_SF_MODE], 0, codec == 2 ? 2 : 3);
    if (codec == 2)
        v[T32_SF_PRIO] = (uint32_t)t32_sf_clip3((int32_t)v[T32_SF_PRIO], 0, 2);
    v[T32_SF_REENC] = (uint32_t)t32_sf_clip3((int32_t)v[T32_SF_REENC], 1, 3);
}

/* codec check of the thresholds for a width x height channel */
static inline void t32_sf_codec_check(int codec, uint32_t width, uint32_t height, uint32_t v[T32_SF_N])
{
    if (codec == 1) {
        int32_t a = (int32_t)((width + 15u) & ~15u) * (int32_t)((height + 15u) & ~15u) * 3;
        int32_t lo = a / 50, hi = 4 * a / ((int32_t)width < 801 ? 3 : 6), i, p;

        v[T32_SF_MODE] = (uint32_t)t32_sf_clip3((int32_t)v[T32_SF_MODE], 0, 3);
        i = t32_sf_clip3((int32_t)v[T32_SF_I], lo, hi);
        p = t32_sf_clip3((int32_t)v[T32_SF_P], lo, (int32_t)((float)i / 1.4f));
        v[T32_SF_B] = (uint32_t)t32_sf_clip3((int32_t)v[T32_SF_B], lo, (int32_t)((float)p / 1.3f));
        v[T32_SF_I] = (uint32_t)i;
        v[T32_SF_P] = (uint32_t)p;
    } else if (codec == 2) {
        uint32_t a = ((width + 15u) & ~15u) * ((height + 15u) & ~15u);
        uint32_t max = ((12u * a / (width < 801u ? 6u : 10u)) >> 10) << 10;
        int32_t i, p;

        v[T32_SF_MODE] = (uint32_t)t32_sf_clip3((int32_t)v[T32_SF_MODE], 0, 2);
        if (!v[T32_SF_I])
            v[T32_SF_I] = max;
        if (!v[T32_SF_P])
            v[T32_SF_P] = max;
        if (!v[T32_SF_B])
            v[T32_SF_B] = max;
        i = t32_sf_clip3((int32_t)v[T32_SF_I], 1024, (int32_t)max);
        p = t32_sf_clip3((int32_t)v[T32_SF_P], 1024, (int32_t)((double)i / (double)1.4f));
        v[T32_SF_B] = (uint32_t)t32_sf_clip3((int32_t)v[T32_SF_B], 1024, (int32_t)((double)p / (double)1.3f));
        v[T32_SF_I] = (uint32_t)i;
        v[T32_SF_P] = (uint32_t)p;
        v[T32_SF_PRIO] = (uint32_t)t32_sf_clip3((int32_t)v[T32_SF_PRIO], 0, 2);
    }
}

/* the values the getter shows after CreateChn */
static inline void t32_sf_defaults(int codec, uint32_t width, uint32_t height, uint32_t bs_size,
                                   uint32_t v[T32_SF_N])
{
    v[T32_SF_MODE] = 0;
    v[T32_SF_I] = t32_sf_imp_max(bs_size);
    v[T32_SF_P] = codec == 1 ? 14043429u : 0u;
    v[T32_SF_B] = codec == 1 ? 10802638u : 0u;
    v[T32_SF_PRIO] = 0;
    v[T32_SF_REENC] = 1;
    t32_sf_codec_check(codec, width, height, v);
}

#endif
