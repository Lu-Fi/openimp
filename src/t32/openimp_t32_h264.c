/*
 * OpenIMP T32 H.264 parameter sets and slice headers (#293, planned).
 * See openimp_t32_h264.h.
 */
#include <string.h>

#include "t32/openimp_t32_h264.h"

typedef struct {
    uint8_t buf[64];
    unsigned bits;
} T32Bits;

static void put(T32Bits *b, unsigned n, uint32_t v)
{
    while (n--) {
        if (b->bits / 8u >= sizeof(b->buf))
            return;
        if (v >> n & 1u)
            b->buf[b->bits / 8u] |= (uint8_t)(0x80u >> (b->bits % 8u));
        b->bits++;
    }
}

static void put_ue(T32Bits *b, uint32_t v)
{
    unsigned n = 0;
    uint32_t x = v + 1u;

    while (x >> (n + 1u))
        n++;
    put(b, n, 0);
    put(b, n + 1u, x);
}

static void put_se(T32Bits *b, int v)
{
    put_ue(b, v <= 0 ? (uint32_t)(-2 * v) : (uint32_t)(2 * v - 1));
}

static void trailing(T32Bits *b)
{
    put(b, 1, 1);
    while (b->bits % 8u)
        put(b, 1, 0);
}

size_t t32_h264_escape(uint8_t *dst, const uint8_t *src, size_t len, int *esc)
{
    size_t i = 0, n = 0;
    int zeros = *esc;

    while (i < len) {
        /* #1823: a picture of 500 KB is scanned while the group holds its frame: eight bytes without a zero at once */
        while (zeros < 2 && len - i >= 8) {
            uint32_t v[2];

            memcpy(v, src + i, 8);
            if ((((v[0] - 0x01010101u) & ~v[0]) | ((v[1] - 0x01010101u) & ~v[1])) & 0x80808080u)
                break;
            memcpy(dst + n, v, 8);
            zeros = 0;
            i += 8;
            n += 8;
        }
        if (i == len)
            break;
        if (zeros >= 2 && src[i] <= 3) {
            dst[n++] = 3;
            zeros = 0;
        }
        dst[n++] = src[i];
        zeros = src[i++] ? 0 : zeros + 1;
    }
    *esc = zeros;
    return n;
}

static size_t nal(uint8_t *out, unsigned ref_idc, unsigned type, const T32Bits *b, int *esc)
{
    int zeros = 0;

    out[0] = out[1] = out[2] = 0;
    out[3] = 1;
    out[4] = (uint8_t)(ref_idc << 5 | type);
    return 5u + t32_h264_escape(out + 5, b->buf, b->bits / 8u, esc ? esc : &zeros);
}

/* the SAR reduced in place and its aspect_ratio_idc: the H.264 Table E-1 index, else 255 (Extended_SAR); 0 = no SAR */
uint32_t t32_h264_sar_idc(uint32_t *w, uint32_t *h)
{
    static const uint8_t tab[16][2] = { { 1, 1 }, { 12, 11 }, { 10, 11 }, { 16, 11 }, { 40, 33 }, { 24, 11 }, { 20, 11 },
                                        { 32, 11 }, { 80, 33 }, { 18, 11 }, { 15, 11 }, { 64, 33 }, { 160, 99 }, { 4, 3 },
                                        { 3, 2 }, { 2, 1 } };
    uint32_t x = *w, y = *h, t, i;

    if (!*w || !*h)
        return 0;
    while (y) {
        t = x % y;
        x = y;
        y = t;
    }
    *w /= x;
    *h /= x;
    for (i = 0; i < 16; i++)
        if (tab[i][0] == *w && tab[i][1] == *h)
            return i + 1u;
    return 255;
}

/* aspect_ratio_info: none without a SAR, else the idc of the reduced SAR and with 255 the SAR itself */
static void put_aspect(T32Bits *b, uint32_t w, uint32_t h)
{
    uint32_t idc = t32_h264_sar_idc(&w, &h);

    put(b, 1, idc ? 1u : 0u);
    if (!idc)
        return;
    put(b, 8, idc);
    if (idc == 255) {
        put(b, 16, w);
        put(b, 16, h);
    }
}

/*
 * Vendor libimp 2.0.2.1 (T33) / 2.2.0 (T32) level choice (#502): i264e_param_default
 * leaves i_level_idc and i_mv_range at -1, and i264e_validate_parameters takes the first
 * entry of i264e_levels (the x264 table, 10, 9 (1b), 11 ... 52) that i264e_validate_levels
 * accepts: frame size, the square rule on the MB width / height, DPB = frame MBs x
 * max_dec_frame_buffering (1) and the macroblock rate fps_num * MBs / fps_den.  No bitrate
 * or CPB check (640x360 15 fps CBR 512 kbit/s = level 22).
 */
uint32_t t32_h264_level(uint32_t width, uint32_t height, uint32_t fps_num, uint32_t fps_den)
{
    static const struct {
        uint8_t level_idc;
        uint32_t mbps, frame_size, dpb;
    } lv[] = {
        { 10, 1485, 99, 396 }, { 9, 1485, 99, 396 }, { 11, 3000, 396, 900 },
        { 12, 6000, 396, 2376 }, { 13, 11880, 396, 2376 }, { 20, 11880, 396, 2376 },
        { 21, 19800, 792, 4752 }, { 22, 20250, 1620, 8100 }, { 30, 40500, 1620, 8100 },
        { 31, 108000, 3600, 18000 }, { 32, 216000, 5120, 20480 }, { 40, 245760, 8192, 32768 },
        { 41, 245760, 8192, 32768 }, { 42, 522240, 8704, 34816 }, { 50, 589824, 22080, 110400 },
        { 51, 983040, 36864, 184320 }, { 52, 2073600, 36864, 184320 },
    };
    uint64_t wm = (width + 15u) >> 4, hm = (height + 15u) >> 4, mbs = wm * hm;
    unsigned i;

    for (i = 0; i < sizeof(lv) / sizeof(lv[0]); i++) {
        if (mbs > lv[i].frame_size || wm * wm > 8u * lv[i].frame_size ||
            hm * hm > 8u * lv[i].frame_size || mbs > lv[i].dpb)
            continue;
        if (fps_den && (uint64_t)fps_num * mbs / fps_den > lv[i].mbps)
            continue;
        return lv[i].level_idc;
    }
    return 52;              /* the vendor keeps the last entry when none fits */
}

size_t t32_h264_sps(const T32H264Seq *s, uint8_t *out)
{
    T32Bits b;
    uint32_t w16 = (s->width + 15u) & ~15u, h16 = (s->height + 15u) & ~15u;
    int crop = w16 != s->width || h16 != s->height;
    uint32_t tb_num, tb_den, x, y, t;

    memset(&b, 0, sizeof(b));
    /* High; Main for the stand-alone encoder (vendor 2.0.2.1 YuvInit 0x1040c4: i264e profile 0x4d, its
     * SPS profile_idc 77 with constraint_set1_flag, #752) */
    put(&b, 8, s->main_profile ? 77u : 100u);
    put(&b, 8, s->main_profile ? 0x40u : 0u);   /* constraint flags, reserved */
    put(&b, 8, t32_h264_level(s->width, s->height, s->fps_num, s->fps_den));
    put_ue(&b, 0);                      /* sps id */
    if (!s->main_profile) {
        put_ue(&b, 1);                  /* 4:2:0 */
        put_ue(&b, 0);
        put_ue(&b, 0);                  /* 8 bit */
        put(&b, 1, 0);                  /* no transform bypass */
        put(&b, 1, 0);                  /* no SPS scaling matrix */
    }
    put_ue(&b, T32_H264_LOG2_MAX_FRAME_NUM - 4u);
    put_ue(&b, 2);                      /* pic_order_cnt_type 2 */
    put_ue(&b, 1);                      /* one reference */
    put(&b, 1, 1);                      /* gaps in frame_num allowed */
    put_ue(&b, w16 / 16u - 1u);
    put_ue(&b, h16 / 16u - 1u);
    put(&b, 1, 1);                      /* frame_mbs_only */
    put(&b, 1, 1);                      /* direct_8x8_inference */
    if (s->crop) {
        /* SetChnCrop (#784): vendor 2.0.2.1 writes the window as frame cropping of the coded
         * picture, in chroma units (QEMU t33-cache: 16,8 320x180 of 640x368 -> 8, 152, 4, 90) */
        put(&b, 1, 1);
        put_ue(&b, s->crop_x / 2u);
        put_ue(&b, (w16 - s->crop_x - s->crop_w) / 2u);
        put_ue(&b, s->crop_y / 2u);
        put_ue(&b, (h16 - s->crop_y - s->crop_h) / 2u);
    } else
        put(&b, 1, (uint32_t)crop);
    if (crop && !s->crop) {
        put_ue(&b, 0);
        put_ue(&b, (w16 - s->width) / 2u);
        put_ue(&b, 0);
        put_ue(&b, (h16 - s->height) / 2u);
    }
    put(&b, 1, 1);                      /* VUI */
    put_aspect(&b, s->vui.sar_w, s->vui.sar_h);
    put(&b, 1, s->vui.overscan ? 1u : 0u);
    if (s->vui.overscan)
        put(&b, 1, s->vui.overscan_ok ? 1u : 0u);
    put(&b, 1, s->vui.signal);
    if (s->vui.signal) {
        put(&b, 3, s->vui.format);
        put(&b, 1, s->vui.full ? 1u : 0u);
        put(&b, 1, s->vui.desc ? 1u : 0u);      /* T33 2.0.2.1: never set (openimp_t32_enc_e1.c) */
        if (s->vui.desc) {
            put(&b, 8, s->vui.prim);
            put(&b, 8, s->vui.trans);
            put(&b, 8, s->vui.matrix);
        }
    }
    put(&b, 1, 0);                      /* chroma loc */
    /* timing: the vendor's timebase (i264e_validate_parameters: the VUI's num_units_in_tick and time_scale / 2, the
     * frame rate when one is 0, reduced) as num_units_in_tick = num, time_scale = 2 den (i264e_sps_init) */
    tb_num = s->vui.units;
    tb_den = s->vui.scale >> 1;
    if (!tb_num || !tb_den) {
        tb_num = s->fps_den ? s->fps_den : 1u;
        tb_den = s->fps_num ? s->fps_num : 25u;
    }
    for (x = tb_num, y = tb_den; y; t = x % y, x = y, y = t)
        ;
    put(&b, 1, 1);
    put(&b, 32, tb_num / x);
    put(&b, 32, 2u * (tb_den / x));
    put(&b, 1, s->vui.vfr ? 0u : 1u);  /* fixed_frame_rate_flag */
    put(&b, 3, 0);                      /* no HRD, no pic_struct */
    put(&b, 1, s->vui.restriction ? 1u : 0u);
    if (s->vui.restriction) {           /* vendor 2.0.2.1 values */
        put(&b, 1, 1);                  /* motion_vectors_over_pic_boundaries */
        put_ue(&b, 0);                  /* max_bytes_per_pic_denom */
        put_ue(&b, 0);                  /* max_bits_per_mb_denom */
        put_ue(&b, 11);                 /* log2_max_mv_length_horizontal */
        put_ue(&b, 11);                 /* log2_max_mv_length_vertical */
        put_ue(&b, 0);                  /* max_num_reorder_frames */
        put_ue(&b, 1);                  /* max_dec_frame_buffering */
    }
    trailing(&b);
    return nal(out, 3, 7, &b, NULL);
}

size_t t32_h264_pps(const T32H264Seq *s, uint8_t *out)
{
    T32Bits b;
    int i;

    memset(&b, 0, sizeof(b));
    put_ue(&b, 0);                      /* pps id */
    put_ue(&b, 0);                      /* sps id */
    put(&b, 1, 1);                      /* CABAC */
    put(&b, 1, 0);
    put_ue(&b, 0);                      /* one slice group */
    put_ue(&b, 0);
    put_ue(&b, 0);                      /* one reference each list */
    put(&b, 3, 0);                      /* no weighted prediction */
    put_se(&b, s->init_qp - 26);
    put_se(&b, 0);
    put_se(&b, s->chroma_qp_offset);    /* chroma QP offset (SetH264TransCfg, #784) */
    put(&b, 1, 1);                      /* deblocking control present */
    put(&b, 2, 0);
    if (!s->main_profile) {             /* Main: the PPS ends here */
        put(&b, 1, 1);                  /* transform_8x8_mode */
        put(&b, 1, 1);                  /* pic scaling matrix */
        for (i = 0; i < 8; i++) {       /* 4x4 Y intra and inter: flat 16; 8x8: default */
            int flat = i == 0 || i == 3;
            put(&b, 1, (uint32_t)flat);
            if (flat) {
                put_se(&b, 8);          /* 8 + 8 = 16 */
                put_se(&b, -16);        /* next scale 0: the rest repeats 16 */
            }
        }
        put_se(&b, s->chroma_qp_offset);    /* second chroma QP offset: the same value (#784) */
    }
    trailing(&b);
    return nal(out, 3, 8, &b, NULL);
}

size_t t32_h264_slice_head(const T32H264Seq *s, const T32H264Slice *sl, uint8_t *out, int *esc)
{
    T32Bits b;

    memset(&b, 0, sizeof(b));
    put_ue(&b, 0);                      /* first_mb_in_slice */
    put_ue(&b, sl->idr ? 2u : 0u);      /* I, P */
    put_ue(&b, 0);                      /* pps id */
    put(&b, T32_H264_LOG2_MAX_FRAME_NUM, sl->frame_num);
    if (sl->idr) {
        put_ue(&b, sl->idr_pic_id);
        put(&b, 2, 0);                  /* no_output_of_prior_pics, long_term_reference */
    } else {
        put(&b, 1, 0);                  /* num_ref_idx_active_override */
        put(&b, 1, 0);                  /* ref_pic_list_modification */
        put(&b, 1, 0);                  /* adaptive_ref_pic_marking */
        put_ue(&b, 0);                  /* cabac_init_idc */
    }
    put_se(&b, sl->qp - s->init_qp);
    /* #899: vendor i264e_slice_init (2.0.2.1 0x78ab4, x264 rule) turns the deblocking filter off when
     * qp + 2 * min(alpha, beta offset) < 16, where it would filter nothing anyway (offsets 0 here) */
    if (sl->qp < 16) {
        put_ue(&b, 1);                  /* disable_deblocking_filter_idc 1: off */
    } else {
        put_ue(&b, 0);                  /* deblocking on */
        put_se(&b, 0);
        put_se(&b, 0);
    }
    while (b.bits % 8u)                 /* cabac_alignment_one_bit */
        put(&b, 1, 1);
    *esc = 0;
    return nal(out, sl->idr ? 3u : 2u, sl->idr ? 5u : 1u, &b, esc);
}
