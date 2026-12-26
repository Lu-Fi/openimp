/*
 * OpenIMP T32 rate control on HERA (#295, planned): the T32 rate-control
 * attributes on src/eprc (see openimp_t32_rc.h, docs/T32_RC.md).
 */
#include <stdlib.h>
#include <stddef.h>
#include <string.h>

#include "t32/openimp_t32_rc.h"

/* i264e_param_default values the T23 front end uses for the fields a mode
 * has none of (docs/T23_EPRC.md) */
#define T32_RC_FRM_STEP     3u
#define T32_RC_GOP_STEP     15u
#define T32_RC_STATIC_TIME  2u
#define T32_RC_CHANGE_POS   80u
#define T32_RC_QUALITY      4u
#define T32_RC_MIN_KBPS     128u        /* T23 front end: VBR maxBitRate floor */

static int32_t clip(int32_t v, int32_t lo, int32_t hi)
{
    return v < lo ? lo : v > hi ? hi : v;
}

/* the common head of every T32 rate-controlled attribute: maxQp, minQp,
 * (blkQpEn,) initialQp, maxIQp, minIQp */
static void qp_range(uint32_t max_qp, uint32_t min_qp, EprcParams *p)
{
    if (max_qp > 51u)
        max_qp = 51u;
    if (min_qp > max_qp)
        min_qp = max_qp;
    p->min_qp = min_qp;
    p->max_qp = max_qp;
}

static void vbr_extras(uint32_t static_time, uint32_t change_pos, uint32_t quality, EprcParams *p)
{
    p->static_time = (int32_t)static_time <= 0 ? 1u : static_time;
    p->change_pos = (uint32_t)clip((int32_t)change_pos, 50, 100);
    p->quality = (uint32_t)clip((int32_t)quality, 0, 6);
}

int t32_rc_params(const IMPEncoderAttrRcMode *m, uint32_t width, uint32_t height, uint32_t gop,
                  uint32_t fps_num, uint32_t fps_den, EprcParams *p)
{
    uint32_t kbps;

    memset(p, 0, sizeof(*p));
    p->width = width;
    p->height = height;
    p->gop = gop;
    p->fps_num = fps_num;
    p->fps_den = fps_den;
    p->frm_qp_step = T32_RC_FRM_STEP;
    p->gop_qp_step = T32_RC_GOP_STEP;
    p->static_time = T32_RC_STATIC_TIME;
    p->change_pos = T32_RC_CHANGE_POS;
    p->quality = T32_RC_QUALITY;
    p->init_qp = -1;
    if (!width || !height || !gop || !fps_num || !fps_den)
        return -1;
    switch (m->rcMode) {
    case IMP_ENC_RC_MODE_CBR: {
        const IMPEncoderAttrH264CBR *a = &m->attrH264Cbr;

        p->rc_mode = EPRC_MODE_CBR;
        qp_range(a->maxQp, a->minQp, p);
        p->bitrate = p->max_bitrate = a->outBitRate;
        p->i_bias = clip(a->iBiasLvl, -10, 10);
        if ((int32_t)a->staticTime > 0)
            p->static_time = a->staticTime;
        p->quality = (uint32_t)clip((int32_t)a->qualityLvl, 0, 6);
        break;
    }
    case IMP_ENC_RC_MODE_VBR: {
        const IMPEncoderAttrH264VBR *a = &m->attrH264Vbr;

        p->rc_mode = EPRC_MODE_VBR;
        qp_range(a->maxQp, a->minQp, p);
        p->max_bitrate = a->maxBitRate;
        p->i_bias = clip(a->iBiasLvl, -10, 10);
        vbr_extras(a->staticTime, a->changePos, a->qualityLvl, p);
        break;
    }
    case IMP_ENC_RC_MODE_SMART: {
        const IMPEncoderAttrH264Smart *a = &m->attrH264Smart;

        p->rc_mode = EPRC_MODE_SMART;
        qp_range(a->maxQp, a->minQp, p);
        p->max_bitrate = a->maxBitRate;
        p->i_bias = clip(a->iBiasLvl, -10, 10);
        vbr_extras(a->staticTime, a->changePos, a->qualityLvl, p);
        break;
    }
    case IMP_ENC_RC_MODE_CVBR: {
        /* constrained VBR: the short-term maximum is the VBR ceiling; the
         * long-term bounds (longMax/MinBitRate, longStatTime) are not
         * modelled by the T23 revision */
        const IMPEncoderAttrH264CVBR *a = &m->attrH264CVbr;

        p->rc_mode = EPRC_MODE_VBR;
        qp_range(a->maxQp, a->minQp, p);
        p->max_bitrate = a->maxBitRate;
        p->i_bias = clip(a->iBiasLvl, -10, 10);
        vbr_extras(a->shortStatTime, a->changePos, a->qualityLvl, p);
        break;
    }
    case IMP_ENC_RC_MODE_AVBR: {
        /* adaptive VBR (lower rate in still scenes): the T23 SMART mode,
         * which lowers the budget of static GOPs */
        const IMPEncoderAttrH264AVBR *a = &m->attrH264AVbr;

        p->rc_mode = EPRC_MODE_SMART;
        qp_range(a->maxQp, a->minQp, p);
        p->max_bitrate = a->maxBitRate;
        p->i_bias = clip(a->iBiasLvl, -10, 10);
        vbr_extras(a->staticTime, a->changePos, a->qualityLvl, p);
        break;
    }
    case IMP_ENC_RC_MODE_QVBR: {
        /* PRJ009/PRJ010 only in the vendor header; on PRJ007 OpenIMP runs
         * it as VBR at the target rate */
        const IMPEncoderAttrH264QVBR *a = &m->attrH264QVbr;

        p->rc_mode = EPRC_MODE_VBR;
        qp_range(a->maxQp, a->minQp, p);
        p->max_bitrate = a->targetBitrate;
        p->i_bias = clip(a->iBiasLvl, -10, 10);
        vbr_extras(a->staticTime, T32_RC_CHANGE_POS, T32_RC_QUALITY, p);
        break;
    }
    default:
        return -1;
    }
    kbps = p->rc_mode == EPRC_MODE_CBR ? p->bitrate : p->max_bitrate;
    if (!kbps)
        return -1;
    if (p->rc_mode != EPRC_MODE_CBR && p->max_bitrate < T32_RC_MIN_KBPS)
        p->max_bitrate = T32_RC_MIN_KBPS;
    return 0;
}

/* IMP attributes -> i264e parameter block, as vendor 2.2.0 makes it:
 * IMP_Encoder_CreateChn sizes the stream buffer (encAttr.bufSize, 0xdc574),
 * channel_i264e_encoder_init (0xd527c) copies the attribute fields into
 * i264e_param_default's block and i264e_validate_parameters (0x6c138,
 * called by i264e_init) clamps them.  The vendor keeps no "0 = default"
 * rule: a 0 goes in as 0 and only the clamps below lift it (static time,
 * statistics times 1, change position 50, still rate 1, ...); the one
 * exception is maxIPictureSize 0 = 1.5 x the rate.  The QP steps of a CBR
 * channel (IPfrmQPDelta / PPfrmQPDelta) 0 stay 0.  Checked field by field
 * against the vendor library (tools/eprc_t33_imp_oracle.py,
 * tests/t32/rc_imp_test.c). */
static int32_t clip3(int32_t v, int32_t lo, int32_t hi)
{
    return v < lo ? lo : v > hi ? hi : v;
}

/* c_reduce_fraction */
static void reduce_fraction(uint32_t *n, uint32_t *d)
{
    uint32_t a = *n, b = *d, r;

    if (!a || !b)
        return;
    r = a % b;
    while (r) {
        a = b;
        b = r;
        r = a % b;
    }
    *n /= b;
    *d /= b;
}

void t32_rc_vendor_rate(uint32_t *fps_num, uint32_t *fps_den, uint32_t *gop)
{
    reduce_fraction(fps_num, fps_den);
    if (!*fps_num || !*fps_den) {
        *fps_num = 25;
        *fps_den = 1;
    }
    /* the GOP becomes a multiple of the frame rate numerator */
    if ((*gop * *fps_den) % *fps_num)
        *gop = (*gop / *fps_num + 1u) * *fps_num;
    if ((int32_t)*gop < 1)
        *gop = (uint32_t)clip3((int32_t)*fps_num, 1, 1500);   /* i264e min / max keyint 1 / 1500 */
}

uint32_t t32_rc_vendor_bufsize(uint32_t width, uint32_t height, uint32_t bufsize)
{
    double px = (double)width * (double)height;

    if (!bufsize) {
        double v = px * 3.0 * 0.5 + 8192.0 + 128.0;

        bufsize = v < 2147483648.0 ? (uint32_t)(int32_t)v : (uint32_t)(int32_t)(v - 2147483648.0) | 0x80000000u;
    } else {
        /* at least what a picture needs (H.264, no IVDC) */
        float f = width < 801u && height < 601u ? 2.0f : 3.0f;
        int32_t min = (int32_t)(px * 3.0 * 0.5 / (double)f * 0.5 + 8192.0 + 128.0);

        if (min < 0x4100)
            min = 0x4100;
        if (bufsize < (uint32_t)min)
            bufsize = (uint32_t)min;
    }
    return (bufsize + 3u) & ~3u;
}

static void t33_head(T32Rc33 *c, const IMPEncoderAttrH264CBR *a)
{
    /* the six QP bytes sit at the same place in every rate-controlled mode */
    t32_rc33_set(c, T33P_MIN_QP, a->minQp);
    t32_rc33_set(c, T33P_MAX_QP, a->maxQp);
    t32_rc33_set8(c, 0xf4, a->blkQpEn);
    t32_rc33_set(c, T33P_INIT_QP, a->initialQp);
    t32_rc33_set(c, T33P_MAX_IQP, a->maxIQp);
    t32_rc33_set(c, T33P_MIN_IQP, a->minIQp);
}

static void t33_sizes(T32Rc33 *c, uint32_t kbps, uint32_t max_i, uint32_t max_p)
{
    t32_rc33_set(c, 0x158, max_i ? max_i : (kbps * 3u) >> 1);
    t32_rc33_set(c, 0x15c, max_p);
}

int t32_rc33_params(T32Rc33 *c, const IMPEncoderAttrRcMode *m, uint32_t width, uint32_t height, uint32_t bufsize,
                    uint32_t gop, uint32_t fps_num, uint32_t fps_den)
{
    switch (m->rcMode) {
    case IMP_ENC_RC_MODE_FIXQP: {
        const IMPEncoderAttrH264FixQP *a = &m->attrH264FixQp;

        t32_rc33_set(c, T33P_MODE, 0);
        t32_rc33_set(c, T33P_FIX_IQP, a->IQp);
        t32_rc33_set(c, T33P_FIX_PQP, a->PQp);
        t32_rc33_set(c, 0xe8, a->BQp);
        t32_rc33_set8(c, 0xf4, a->blkQpEn);
        break;
    }
    case IMP_ENC_RC_MODE_CBR: {
        const IMPEncoderAttrH264CBR *a = &m->attrH264Cbr;

        t32_rc33_set(c, T33P_MODE, 1);
        t33_head(c, a);
        t32_rc33_set(c, T33P_KBPS, a->outBitRate);
        t32_rc33_set(c, 0x11c, (uint32_t)(int32_t)a->iBiasLvl);
        t32_rc33_set(c, 0x120, a->IPfrmQPDelta);
        t32_rc33_set(c, 0x124, a->PPfrmQPDelta);
        t32_rc33_set(c, 0x130, a->staticTime);
        t32_rc33_set(c, 0x13c, a->flucLvl);
        t32_rc33_set(c, 0x150, a->maxIprop);
        t32_rc33_set(c, 0x154, a->minIprop);
        t33_sizes(c, a->outBitRate, a->maxIPictureSize, a->maxPPictureSize);
        /* qualityLvl is not handed on (the i264e default stays) */
        break;
    }
    case IMP_ENC_RC_MODE_VBR: {
        const IMPEncoderAttrH264VBR *a = &m->attrH264Vbr;

        t32_rc33_set(c, T33P_MODE, 2);
        t33_head(c, &m->attrH264Cbr);
        t32_rc33_set(c, T33P_KBPS, a->maxBitRate);
        t32_rc33_set(c, 0x11c, (uint32_t)(int32_t)a->iBiasLvl);
        t32_rc33_set(c, 0x134, a->changePos);
        t32_rc33_set(c, 0x130, a->staticTime);
        t32_rc33_set(c, 0x138, a->qualityLvl);
        t32_rc33_set(c, 0x150, a->maxIprop);
        t32_rc33_set(c, 0x154, a->minIprop);
        t33_sizes(c, a->maxBitRate, a->maxIPictureSize, a->maxPPictureSize);
        break;
    }
    case IMP_ENC_RC_MODE_SMART: {
        const IMPEncoderAttrH264Smart *a = &m->attrH264Smart;

        t32_rc33_set(c, T33P_MODE, 3);
        t33_head(c, &m->attrH264Cbr);
        t32_rc33_set(c, T33P_KBPS, a->maxBitRate);
        t32_rc33_set(c, 0x11c, (uint32_t)(int32_t)a->iBiasLvl);
        t32_rc33_set(c, 0x134, a->changePos);
        t32_rc33_set(c, 0x130, a->staticTime);
        t32_rc33_set(c, 0x138, a->qualityLvl);
        t32_rc33_set(c, 0x150, a->maxIprop);
        t32_rc33_set(c, 0x154, a->minIprop);
        t32_rc33_set(c, 0x160, a->minStillRate);
        t32_rc33_set(c, 0x164, a->maxStillQp);
        t32_rc33_set8(c, 0x168, a->superSmartEn);
        t32_rc33_set(c, 0x16c, a->supSmtStillLvl);
        t32_rc33_set(c, 0x170, a->supSmtStillRateLvl);
        t32_rc33_set(c, 0x174, a->maxSupSmtStillRate);
        t33_sizes(c, a->maxBitRate, a->maxIPictureSize, a->maxPPictureSize);
        break;
    }
    case IMP_ENC_RC_MODE_CVBR: {
        const IMPEncoderAttrH264CVBR *a = &m->attrH264CVbr;

        t32_rc33_set(c, T33P_MODE, 4);
        t33_head(c, &m->attrH264Cbr);
        t32_rc33_set(c, T33P_KBPS, a->maxBitRate);
        t32_rc33_set(c, T33P_LONG_MAX_KBPS, a->longMaxBitRate);
        t32_rc33_set(c, T33P_LONG_MIN_KBPS, a->longMinBitRate);
        t32_rc33_set(c, 0x11c, (uint32_t)(int32_t)a->iBiasLvl);
        t32_rc33_set(c, 0x134, a->changePos);
        t32_rc33_set(c, 0x180, a->shortStatTime);
        t32_rc33_set(c, 0x184, a->longStatTime);
        t32_rc33_set(c, 0x138, a->qualityLvl);
        t32_rc33_set(c, 0x150, a->maxIprop);
        t32_rc33_set(c, 0x154, a->minIprop);
        t32_rc33_set(c, 0x188, a->extraBitRate);
        t33_sizes(c, a->maxBitRate, a->maxIPictureSize, a->maxPPictureSize);
        break;
    }
    case IMP_ENC_RC_MODE_AVBR: {
        const IMPEncoderAttrH264AVBR *a = &m->attrH264AVbr;

        t32_rc33_set(c, T33P_MODE, 5);
        t33_head(c, &m->attrH264Cbr);
        t32_rc33_set(c, T33P_KBPS, a->maxBitRate);
        t32_rc33_set(c, 0x11c, (uint32_t)(int32_t)a->iBiasLvl);
        t32_rc33_set(c, 0x134, a->changePos);
        t32_rc33_set(c, 0x130, a->staticTime);
        t32_rc33_set(c, 0x138, a->qualityLvl);
        t32_rc33_set(c, 0x150, a->maxIprop);
        t32_rc33_set(c, 0x154, a->minIprop);
        t32_rc33_set(c, 0x160, a->minStillRate);
        t32_rc33_set(c, 0x164, a->maxStillQp);
        t33_sizes(c, a->maxBitRate, a->maxIPictureSize, a->maxPPictureSize);
        break;
    }
    default:
        return -1;              /* QVBR: the vendor refuses it on PRJ007 */
    }
    t32_rc_vendor_rate(&fps_num, &fps_den, &gop);
    t32_rc33_set(c, T33P_GOP, gop);
    t32_rc33_set(c, T33P_FPS_NUM, fps_num);
    t32_rc33_set(c, T33P_FPS_DEN, fps_den);
    /* the VBV size in bits: the stream buffer less 8320 bytes */
    t32_rc33_set(c, 0x1a0, (t32_rc_vendor_bufsize(width, height, bufsize) - 8320u) * 8u);
    /* the bitstream-full handling (g_encoder_bsfull_*: mode 1, count 2, on, 250) */
    t32_rc33_set(c, 0x2e4, 1);
    t32_rc33_set(c, 0x2e8, 2);
    t32_rc33_set8(c, 0x344, 1);
    t32_rc33_set(c, 0x348, 250);
    t32_rc33_validate(c);
    return 0;
}

/* vendor 2.2.0 channel_i265e_encoder_init (0xd5ccc): the IMP attribute
 * into the i265e parameter block, then I265e_configure.  The fields of the
 * T32 attribute (the H.264 layout for both codecs) go in as given; the six
 * QP bytes zero-extended (an initial QP of -1 becomes 255, which
 * I265e_configure clamps to 51), maxIPictureSize 0 = 1.5 x the rate.  The
 * CBR changePos, the VBR / SMART / AVBR IPfrmQPDelta / PPfrmQPDelta / flucLvl
 * keep the i265e defaults.  The rate: reduced (0 -> 25/1), the keyint a
 * multiple of its numerator.  Checked word by word against the vendor
 * library (tools/eprc_t33_h265_oracle.py --params, tests/t32/rc65_test.c). */
static void t65_head(T32Rc65 *c, const IMPEncoderAttrH264CBR *a)
{
    t32_rc65_set(c, T65P_MAX_QP, a->maxQp);
    t32_rc65_set(c, T65P_MIN_QP, a->minQp);
    t32_rc65_set(c, 0x58, a->blkQpEn);
    t32_rc65_set(c, T65P_INIT_QP, a->initialQp);
    t32_rc65_set(c, T65P_MAX_IQP, a->maxIQp);
    t32_rc65_set(c, T65P_MIN_IQP, a->minIQp);
}

static void t65_sizes(T32Rc65 *c, uint32_t kbps, uint32_t max_i, uint32_t max_p)
{
    t32_rc65_set(c, 0xdc, max_i ? max_i : (kbps * 3u) >> 1);
    t32_rc65_set(c, 0xe0, max_p);
}

/* the VBR-family fields (VBR, SMART, AVBR share the layout up to minIprop) */
static void t65_vbr(T32Rc65 *c, const IMPEncoderAttrH264VBR *a)
{
    t32_rc65_set(c, T65P_KBPS, a->maxBitRate);
    t32_rc65_set(c, 0xbc, (uint32_t)(int32_t)a->iBiasLvl);
    t32_rc65_set(c, 0xcc, a->changePos);
    t32_rc65_set(c, 0xc0, a->staticTime);
    t32_rc65_set(c, 0xd0, a->qualityLvl);
    t32_rc65_set(c, 0xd4, a->maxIprop);
    t32_rc65_set(c, 0xd8, a->minIprop);
}

int t32_rc65_params(T32Rc65 *c, const IMPEncoderAttrRcMode *m, uint32_t width, uint32_t height, uint32_t bufsize,
                    uint32_t gop, uint32_t fps_num, uint32_t fps_den, const IMPEncoderAttrInitHSkip *hs)
{
    switch (m->rcMode) {
    case IMP_ENC_RC_MODE_FIXQP: {
        const IMPEncoderAttrH264FixQP *a = &m->attrH264FixQp;

        t32_rc65_set(c, T65P_MODE, 0);
        t32_rc65_set(c, T65P_FIX_IQP, a->IQp);
        t32_rc65_set(c, T65P_FIX_PQP, a->PQp);
        t32_rc65_set(c, 0x54, a->BQp);
        t32_rc65_set(c, 0x58, a->blkQpEn);
        break;
    }
    case IMP_ENC_RC_MODE_CBR: {
        const IMPEncoderAttrH264CBR *a = &m->attrH264Cbr;

        t32_rc65_set(c, T65P_MODE, 1);
        t65_head(c, a);
        t32_rc65_set(c, T65P_KBPS, a->outBitRate);
        t32_rc65_set(c, 0xbc, (uint32_t)(int32_t)a->iBiasLvl);
        t32_rc65_set(c, 0x80, a->IPfrmQPDelta);
        t32_rc65_set(c, 0x84, a->PPfrmQPDelta);
        t32_rc65_set(c, 0xc0, a->staticTime);
        t32_rc65_set(c, 0xc4, a->flucLvl);
        t32_rc65_set(c, 0xd0, a->qualityLvl);
        t32_rc65_set(c, 0xd4, a->maxIprop);
        t32_rc65_set(c, 0xd8, a->minIprop);
        t65_sizes(c, a->outBitRate, a->maxIPictureSize, a->maxPPictureSize);
        break;
    }
    case IMP_ENC_RC_MODE_VBR: {
        const IMPEncoderAttrH264VBR *a = &m->attrH264Vbr;

        t32_rc65_set(c, T65P_MODE, 2);
        t65_head(c, &m->attrH264Cbr);
        t65_vbr(c, a);
        t65_sizes(c, a->maxBitRate, a->maxIPictureSize, a->maxPPictureSize);
        break;
    }
    case IMP_ENC_RC_MODE_SMART: {
        const IMPEncoderAttrH264Smart *a = &m->attrH264Smart;

        t32_rc65_set(c, T65P_MODE, 3);
        t65_head(c, &m->attrH264Cbr);
        t65_vbr(c, &m->attrH264Vbr);
        t32_rc65_set(c, 0xe4, a->minStillRate);
        t32_rc65_set(c, 0xe8, a->maxStillQp);
        t32_rc65_set(c, 0xec, a->superSmartEn);
        t32_rc65_set(c, 0xf0, a->supSmtStillLvl);
        t32_rc65_set(c, 0xf4, a->supSmtStillRateLvl);
        t32_rc65_set(c, 0xf8, a->maxSupSmtStillRate);
        t65_sizes(c, a->maxBitRate, a->maxIPictureSize, a->maxPPictureSize);
        break;
    }
    case IMP_ENC_RC_MODE_CVBR: {
        const IMPEncoderAttrH264CVBR *a = &m->attrH264CVbr;

        t32_rc65_set(c, T65P_MODE, 4);
        t65_head(c, &m->attrH264Cbr);
        t32_rc65_set(c, T65P_KBPS, a->maxBitRate);
        t32_rc65_set(c, T65P_LONG_MAX_KBPS, a->longMaxBitRate);
        t32_rc65_set(c, T65P_LONG_MIN_KBPS, a->longMinBitRate);
        t32_rc65_set(c, 0xbc, (uint32_t)(int32_t)a->iBiasLvl);
        t32_rc65_set(c, 0xcc, a->changePos);
        t32_rc65_set(c, 0x104, a->shortStatTime);
        t32_rc65_set(c, 0x108, a->longStatTime);
        t32_rc65_set(c, 0xd0, a->qualityLvl);
        t32_rc65_set(c, 0xd4, a->maxIprop);
        t32_rc65_set(c, 0xd8, a->minIprop);
        t32_rc65_set(c, 0x10c, a->extraBitRate);
        t65_sizes(c, a->maxBitRate, a->maxIPictureSize, a->maxPPictureSize);
        break;
    }
    case IMP_ENC_RC_MODE_AVBR: {
        const IMPEncoderAttrH264AVBR *a = &m->attrH264AVbr;

        t32_rc65_set(c, T65P_MODE, 5);
        t65_head(c, &m->attrH264Cbr);
        t65_vbr(c, &m->attrH264Vbr);
        t32_rc65_set(c, 0xe4, a->minStillRate);
        t32_rc65_set(c, 0xe8, a->maxStillQp);
        t65_sizes(c, a->maxBitRate, a->maxIPictureSize, a->maxPPictureSize);
        break;
    }
    default:
        return -1;              /* QVBR: the vendor refuses it (0x80040002) */
    }
    reduce_fraction(&fps_num, &fps_den);
    if (!fps_num || !fps_den) {
        fps_num = 25;
        fps_den = 1;
    }
    if ((gop * fps_den) % fps_num)
        gop = (gop / fps_num + 1u) * fps_num;
    t32_rc65_set(c, T65P_FPS_NUM, fps_num);
    t32_rc65_set(c, T65P_FPS_DEN, fps_den);
    t32_rc65_set(c, T65P_GOP, gop);
    /* the VBV size in bits: the stream buffer less 8320 bytes (I265e_configure
     * caps it at 12/6 or 12/10 bits per pixel, below any stream buffer) */
    t32_rc65_set(c, T65P_VBV, (t32_rc_vendor_bufsize(width, height, bufsize) - 8320u) * 8u);
    if (hs) {
        /* the skip attribute (+0x1ac..+0x1c0; +0x1c4: 1 below skip type 2, else 6) */
        t32_rc65_set(c, T65P_SKIP_TYPE, (uint32_t)hs->hSkipAttr.skipType);
        t32_rc65_set(c, 0x1b0, (uint32_t)hs->hSkipAttr.m);
        t32_rc65_set(c, 0x1b4, (uint32_t)hs->hSkipAttr.n);
        t32_rc65_set(c, 0x1b8, (uint32_t)hs->hSkipAttr.maxSameSceneCnt);
        t32_rc65_set(c, 0x1bc, (uint32_t)hs->hSkipAttr.bEnableScenecut);
        t32_rc65_set(c, 0x1c0, (uint32_t)hs->hSkipAttr.bBlackEnhance);
        t32_rc65_set(c, 0x1c4, (uint32_t)hs->hSkipAttr.skipType < 2u && (uint32_t)hs->maxHSkipType < 2u ? 1u : 6u);
    }
    t32_rc65_configure(c);
    return 0;
}

/* IMP_Encoder_SetChnAttrRcMode on an H.264 channel (vendor 2.2.0): the
 * attribute goes through i264e_reconfig_rc_set (0x707f0) into the encoder's
 * reconfiguration copy of the parameters (seeded by i264e_reconfig_init
 * from the validated block), which i264e_idr_reconfig copies back at the
 * next IDR before i264e_validate_parameters and i264e_ratecontrol_init.
 * Fields the new mode does not carry keep their last value; the clamps are
 * i264e_reconfig_rc_set's.  Unlike the channel set-up a 0 maxIPictureSize
 * stays 0, the CBR qualityLvl is taken, blkQpEn becomes 0/1, and (vendor
 * code) the SMART supSmtStillRateLvl is taken from maxIprop clamped to 0..3. */
static void t33_runtime(uint32_t *s, const IMPEncoderAttrRcMode *m)
{
#define W(o, v) (s[(o) / 4] = (uint32_t)(v))
#define AT_LEAST1(v) ((int32_t)(v) > 0 ? (int32_t)(v) : 1)
    const IMPEncoderAttrH264CBR *h = &m->attrH264Cbr;  /* the common head */
    int32_t maxprop = 0;

    W(T33P_MODE, m->rcMode);
    if (m->rcMode == IMP_ENC_RC_MODE_FIXQP) {
        W(T33P_FIX_IQP, clip3((int32_t)m->attrH264FixQp.IQp, 0, 51));
        W(T33P_FIX_PQP, clip3((int32_t)m->attrH264FixQp.PQp, 0, 51));
        W(0xe8, clip3((int32_t)m->attrH264FixQp.BQp, 0, 51));
        W(0xf4, m->attrH264FixQp.blkQpEn);
        return;
    }
    W(T33P_MAX_QP, clip3(h->maxQp, 0, 51));
    W(T33P_MIN_QP, clip3(h->minQp, 0, 51));
    W(0xf4, h->blkQpEn);
    W(T33P_INIT_QP, clip3(h->initialQp, 0, 51));
    W(T33P_MAX_IQP, clip3(h->maxIQp, 0, 51));
    W(T33P_MIN_IQP, clip3(h->minIQp, 0, 51));
#define IPROP(a) do { maxprop = clip3((int32_t)(a)->maxIprop, 0, 100); W(0x150, maxprop); \
        W(0x154, clip3((int32_t)(a)->minIprop, 0, maxprop)); W(0x158, (a)->maxIPictureSize); \
        W(0x15c, (a)->maxPPictureSize); } while (0)
#define VBRS(a) do { W(T33P_KBPS, (a)->maxBitRate); W(0x11c, clip3((a)->iBiasLvl, -10, 10)); \
        W(0x130, AT_LEAST1((a)->staticTime)); W(0x134, clip3((int32_t)(a)->changePos, 50, 100)); \
        W(0x138, clip3((int32_t)(a)->qualityLvl, 0, 7)); IPROP(a); } while (0)
    switch (m->rcMode) {
    case IMP_ENC_RC_MODE_CBR:
        W(T33P_KBPS, h->outBitRate);
        W(0x11c, clip3(h->iBiasLvl, -10, 10));
        W(0x120, clip3(h->IPfrmQPDelta, 0, 15));
        W(0x124, clip3(h->PPfrmQPDelta, 0, 15));
        W(0x130, AT_LEAST1(h->staticTime));
        W(0x138, clip3((int32_t)h->qualityLvl, 0, 7));
        W(0x13c, clip3(h->flucLvl, 0, 8));
        IPROP(h);
        break;
    case IMP_ENC_RC_MODE_VBR:
        VBRS(&m->attrH264Vbr);
        break;
    case IMP_ENC_RC_MODE_SMART: {
        const IMPEncoderAttrH264Smart *a = &m->attrH264Smart;

        VBRS(a);
        W(0x160, clip3(a->minStillRate, 1, 100));
        W(0x164, clip3(a->maxStillQp, 0, 51));
        s[0x168 / 4] = (s[0x168 / 4] & ~0xffu) | a->superSmartEn;
        W(0x16c, clip3(a->supSmtStillLvl, 0, 10));
        W(0x170, clip3((int32_t)a->maxIprop, 0, 3));
        W(0x174, clip3(a->maxSupSmtStillRate, 1, 100));
        break;
    }
    case IMP_ENC_RC_MODE_CVBR: {
        const IMPEncoderAttrH264CVBR *a = &m->attrH264CVbr;

        W(T33P_KBPS, a->maxBitRate);
        W(T33P_LONG_MAX_KBPS, a->longMaxBitRate);
        W(T33P_LONG_MIN_KBPS, a->longMinBitRate);
        W(0x11c, clip3(a->iBiasLvl, -10, 10));
        W(0x134, clip3((int32_t)a->changePos, 50, 100));
        W(0x180, AT_LEAST1(a->shortStatTime));
        W(0x184, AT_LEAST1(a->longStatTime));
        W(0x138, clip3((int32_t)a->qualityLvl, 0, 7));
        W(0x188, clip3(a->extraBitRate, 0, 1000));
        IPROP(a);
        break;
    }
    case IMP_ENC_RC_MODE_AVBR: {
        const IMPEncoderAttrH264AVBR *a = &m->attrH264AVbr;

        VBRS(a);
        W(0x160, clip3(a->minStillRate, 1, 100));
        W(0x164, clip3(a->maxStillQp, 0, 51));
        break;
    }
    default:
        break;
    }
#undef VBRS
#undef IPROP
#undef AT_LEAST1
#undef W
}

/* IMP_Encoder_SetDefaultParam, rate-control part (vendor 2.2.0, the same
 * for H.264 and H.265): the full set of mode defaults; QPs are bytes (the
 * initial QP as given, -1 = 0xff), picture size caps 6/5 and 18/25 of the
 * rate in the vendor's 32-bit arithmetic. */
void t32_rc_default_attr(IMPEncoderAttrRcMode *rc, IMPPayloadType type, int initqp, uint32_t kbps)
{
    IMPEncoderRcMode mode = rc->rcMode;
    uint32_t ipic = kbps * 6u / 5u, ppic = ipic * 3u / 5u;
    uint8_t iqp = (uint8_t)initqp;

    memset(rc, 0, sizeof(*rc));
    rc->rcMode = mode;
    if (type == PT_JPEG) {
        rc->attrJPEGFixQp.qp = (uint32_t)initqp;
        return;
    }
    switch (mode) {
    case IMP_ENC_RC_MODE_FIXQP:
        rc->attrH264FixQp.IQp = rc->attrH264FixQp.PQp = (uint32_t)initqp;
        return;
    case IMP_ENC_RC_MODE_CBR: {
        IMPEncoderAttrH264CBR *a = &rc->attrH264Cbr;

        a->maxQp = a->maxIQp = 45;
        a->minQp = a->minIQp = 15;
        a->initialQp = iqp;
        a->outBitRate = kbps;
        a->IPfrmQPDelta = a->PPfrmQPDelta = 8;
        a->staticTime = 2;
        a->flucLvl = 2;
        a->qualityLvl = 3;
        a->maxIprop = 100;
        a->minIprop = 1;
        a->maxIPictureSize = ipic;
        a->maxPPictureSize = ppic;
        return;
    }
    case IMP_ENC_RC_MODE_CVBR: {
        IMPEncoderAttrH264CVBR *a = &rc->attrH264CVbr;

        a->maxQp = a->maxIQp = 45;
        a->minQp = a->minIQp = 15;
        a->initialQp = iqp;
        a->maxBitRate = kbps;
        a->longMaxBitRate = kbps * 4u / 5u;
        a->longMinBitRate = kbps * 3u / 5u;
        a->changePos = 80;
        a->shortStatTime = 2;
        a->longStatTime = 60;
        a->qualityLvl = 6;
        a->maxIprop = 100;
        a->minIprop = 1;
        a->extraBitRate = 5;
        a->maxIPictureSize = ipic;
        a->maxPPictureSize = ppic;
        return;
    }
    case IMP_ENC_RC_MODE_VBR:
    case IMP_ENC_RC_MODE_SMART:
    case IMP_ENC_RC_MODE_AVBR: {
        /* VBR, SMART and AVBR share the head up to minIprop */
        IMPEncoderAttrH264VBR *a = &rc->attrH264Vbr;

        a->maxQp = a->maxIQp = 45;
        a->minQp = a->minIQp = 15;
        a->initialQp = iqp;
        a->maxBitRate = kbps;
        a->changePos = 80;
        a->staticTime = 2;
        a->qualityLvl = 6;
        a->maxIprop = 100;
        a->minIprop = 1;
        if (mode == IMP_ENC_RC_MODE_VBR) {
            a->maxIPictureSize = ipic;
            a->maxPPictureSize = ppic;
        } else if (mode == IMP_ENC_RC_MODE_SMART) {
            IMPEncoderAttrH264Smart *s = &rc->attrH264Smart;

            s->minStillRate = 25;
            s->maxStillQp = 35;
            s->supSmtStillLvl = 5;
            s->supSmtStillRateLvl = 2;
            s->maxSupSmtStillRate = 20;
            s->maxIPictureSize = ipic;
            s->maxPPictureSize = ppic;
        } else {
            IMPEncoderAttrH264AVBR *v = &rc->attrH264AVbr;

            v->minStillRate = 25;
            v->maxStillQp = 35;
            v->maxIPictureSize = ipic;
            v->maxPPictureSize = ppic;
        }
        return;
    }
    default:
        return;
    }
}

void t32_rc_free(T32Rc *rc)
{
    if (rc->t65) {
        t32_rc65_close(rc->t65);
        free(rc->t65);
        rc->t65 = NULL;
    } else if (rc->t33) {
        t32_rc33_close(rc->t33);
        free(rc->t33);
        rc->t33 = NULL;
    } else if (rc->on) {
        EPRC_Free(&rc->eprc);
    }
    free(rc->slice);
    rc->slice = NULL;
    rc->on = 0;
}

int t32_rc_init(T32Rc *rc, const IMPEncoderAttrRcMode *m, uint32_t pic_w, uint32_t pic_h, uint32_t bufsize,
                uint32_t gop, uint32_t fps_num, uint32_t fps_den, int hevc)
{
    uint32_t width = (pic_w + 15u) & ~15u, height = (pic_h + 15u) & ~15u;
    EprcParams p;

    t32_rc_free(rc);
    memset(rc, 0, sizeof(*rc));
    rc->hevc = hevc;
    rc->mode = (int)m->rcMode;
    rc->i_min = rc->i_max = -1;
    if (hevc && m->rcMode != IMP_ENC_RC_MODE_QVBR) {
        /* H.265: the vendor's i265e set-up */
        T32Rc65 *c = calloc(1, sizeof(*c));

        if (!c || t32_rc65_open(c, pic_w, pic_h) != 0) {
            free(c);
            return -1;
        }
        /* T33 (#99): vendor 2.0.2.1 i265e_encode starts the controller in every mode, FIXQP
         * too (as 2.2.0, #977): the SetChnMapRoi enables, the CPLX QP words and the
         * per-picture QP come from it */
        if (t32_rc65_params(c, m, pic_w, pic_h, bufsize, gop, fps_num, fps_den, NULL) != 0) {
            t32_rc65_close(c);
            free(c);
            return 0;
        }
        if (t32_rc65_init(c) != 0) {
            t32_rc65_close(c);
            free(c);
            return -1;
        }
        if (t32_rc_params(m, width, height, gop, fps_num, fps_den, &p) == 0)
            rc->params = p;     /* for the log line only */
        rc->t65 = c;
        rc->width = width;
        rc->height = height;
        rc->min_qp = (int)t32_rc65_get(c, T65P_MIN_QP);
        rc->max_qp = (int)t32_rc65_get(c, T65P_MAX_QP);
        rc->on = 1;
        return 0;
    }
    if (!hevc && m->rcMode != IMP_ENC_RC_MODE_QVBR) {
        /* H.264: the vendor's i264e set-up, whatever the attribute holds */
        T32Rc33 *c = calloc(1, sizeof(*c));

        if (!c || t32_rc33_open(c, width, height) != 0) {
            free(c);
            return -1;
        }
        if (t32_rc33_params(c, m, pic_w, pic_h, bufsize, gop, fps_num, fps_den) != 0) {
            t32_rc33_close(c);
            free(c);
            return 0;
        }
        /* i264e_reconfig_init: the copy SetChnAttrRcMode works on */
        for (unsigned o = 0; o < T32_RC_PWORDS; o++)
            rc->stash[o] = t32_rc33_get(c, 4u * o);
        rc->stash[0xf4 / 4] &= 0xffu;
        rc->have_stash = 1;
        rc->width = width;
        rc->height = height;
        /* T33 (#790): vendor 2.0.2.1 i264e_encode calls i264e_ratecontrol_start
         * in every mode, FIXQP too (0x7a924, no mode test): the controller picks
         * the fixed QPs and draws the intra-refresh bands.  T32 (#977): vendor
         * 2.2.0 the same (i264e_encode 0x87be0 -> i264e_ratecontrol_start 0x88f0c,
         * whose only test is the HW revision P+4 in 4..7, not the mode): at FIXQP
         * the row RC of SetQpgMode(ROWRC) + RcTrigLevel, the skipped picture of
         * RequestPskip and the SetChnMapRoi / QpgAI maps come from it */
        t32_rc33_init(c);
        if (t32_rc_params(m, width, height, gop, fps_num, fps_den, &p) == 0)
            rc->params = p;     /* for the log line only */
        rc->t33 = c;
        rc->min_qp = (int)t32_rc33_get(c, T33P_MIN_QP);
        rc->max_qp = (int)t32_rc33_get(c, T33P_MAX_QP);
        rc->on = 1;
        return 0;
    }
    if (t32_rc_params(m, width, height, gop, fps_num, fps_den, &p) != 0)
        return 0;
    /* maxIQp / minIQp sit at the same place in every rate-controlled
     * attribute but QVBR (which has them one byte earlier) */
    {
        uint32_t imax = m->rcMode == IMP_ENC_RC_MODE_QVBR ? m->attrH264QVbr.maxIQp : m->attrH264Cbr.maxIQp;
        uint32_t imin = m->rcMode == IMP_ENC_RC_MODE_QVBR ? m->attrH264QVbr.minIQp : m->attrH264Cbr.minIQp;

        if (imax > 0u && imax <= 51u && imin <= imax) {
            rc->i_min = (int)imin;
            rc->i_max = (int)imax;
        }
    }
    rc->slice = calloc(1, EPRC_SLICE_SIZE);
    if (!rc->slice)
        return -1;
    if (EPRC_Init(&rc->eprc, &p, rc->slice) != 0) {
        free(rc->slice);
        rc->slice = NULL;
        return -1;
    }
    rc->params = p;
    rc->min_qp = (int)p.min_qp;
    rc->max_qp = (int)p.max_qp;
    rc->on = 1;
    return 0;
}

int t32_rc_reconfig(T32Rc *rc, const IMPEncoderAttrRcMode *m, uint32_t pic_w, uint32_t pic_h, uint32_t bufsize,
                    uint32_t gop, uint32_t fps_num, uint32_t fps_den, int hevc)
{
    uint32_t stash[T32_RC_PWORDS], width = rc->width, height = rc->height;
    T33Pending pend = rc->t33 ? rc->t33->pend : rc->pend;
    T32Rc33 *c;

    if (hevc || !rc->have_stash || rc->hevc || m->rcMode > IMP_ENC_RC_MODE_AVBR)
        return t32_rc_init(rc, m, pic_w, pic_h, bufsize, gop, fps_num, fps_den, hevc);
    memcpy(stash, rc->stash, sizeof(stash));
    t33_runtime(stash, m);
    /* i264e_idr_reconfig: a rate / GOP the IMP glue sent (fps +0x2a4/+0x2a8, keyint +0x2c) */
    stash[T33P_GOP / 4] = gop;
    stash[T33P_FPS_NUM / 4] = fps_num;
    stash[T33P_FPS_DEN / 4] = fps_den;
    t32_rc_free(rc);
    memset(rc, 0, sizeof(*rc));
    memcpy(rc->stash, stash, sizeof(stash));
    rc->have_stash = 1;
    rc->width = width;
    rc->height = height;
    rc->mode = (int)m->rcMode;
    rc->i_min = rc->i_max = -1;
    c = calloc(1, sizeof(*c));
    if (!c || t32_rc33_open(c, width, height) != 0) {
        free(c);
        return -1;
    }
    /* i264e_idr_reconfig: the copy back (blkQpEn as 0/1), the other pending
     * changes after it, then the clamps */
    for (unsigned o = 0; o < T32_RC_PWORDS; o++)
        t32_rc33_set(c, 4u * o, stash[o]);
    t32_rc33_set(c, 0xf4, stash[0xf4 / 4] != 0);
    (void)t32_rc33_take_pending(c, &pend);
    t32_rc33_validate(c);
    t32_rc33_init(c);
    rc->t33 = c;
    rc->min_qp = (int)t32_rc33_get(c, T33P_MIN_QP);
    rc->max_qp = (int)t32_rc33_get(c, T33P_MAX_QP);
    rc->on = 1;
    return 0;
}

int t32_rc_start(T32Rc *rc, int idr, uint32_t gop_pos)
{
    EprcFrameIn in;
    EprcPicture pic;
    int qp;

    if (!rc->on)
        return -1;
    if (rc->t65) {
        qp = t32_rc65_start(rc->t65, idr);
        rc->qp = clip(qp < 0 ? rc->t65->qp : qp, 0, 51);
        rc->idr = idr;
        return rc->qp;
    }
    if (rc->t33) {
        /* the controller clamps the IDR QP to maxIQp / minIQp itself */
        qp = t32_rc33_start(rc->t33, idr ? 0u : gop_pos);
        rc->qp = clip(qp < 0 ? rc->t33->qp : qp, 0, 51);
        rc->idr = idr;
        return rc->qp;
    }
    memset(&in, 0, sizeof(in));
    in.frames_since_idr = idr ? 0u : gop_pos;
    if (EPRC_FrameStart(&rc->eprc, &in, &pic) != 0)
        return -1;
    qp = pic.qp;
    if (idr && rc->i_max >= 0)
        qp = clip(qp, rc->i_min, rc->i_max);
    rc->qp = clip(qp, 0, 51);
    rc->idr = idr;
    return rc->qp;
}

void t32_rc_row_regs(T32Rc *rc, unsigned j, uint32_t *sel, uint32_t *sel_val, uint32_t *reg)
{
    if (rc->on && rc->t33) {
        t32_rc33_row_regs(rc->t33, j, sel, sel_val, reg);
        return;
    }
#ifdef PLATFORM_T33
    if (rc->on && rc->t65) {
        t32_rc65_row_regs(rc->t65, j, sel, sel_val, reg);
        return;
    }
#endif
    *sel = T33_HERA_ROW_SEL;
    *sel_val = *reg = T33_HERA_ROW(j);
}

unsigned t32_rc_idr_rows(T32Rc *rc)
{
    if (rc->on && rc->t65)
        return t32_rc65_idr_rows(rc->t65);
    return rc->on && rc->t33 ? t32_rc33_idr_rows(rc->t33) : 0u;
}

void t32_rc_end(T32Rc *rc, uint32_t bytes, const uint32_t *stats, unsigned nstats)
{
    t32_rc_end_rows(rc, bytes, stats, nstats, NULL, 0);
}

void t32_rc_end_rows(T32Rc *rc, uint32_t bytes, const uint32_t *stats, unsigned nstats, const uint32_t *rows,
                     unsigned nrows)
{
    uint32_t regs[EPRC_STAT_REGS];
    EprcPicture pic;

    if (!rc->on)
        return;
    if (rc->t65) {
        uint32_t st[T65_RC_STATS];

        memset(st, 0, sizeof(st));
        if (stats)
            memcpy(st, stats, (nstats < T65_RC_STATS ? nstats : T65_RC_STATS) * sizeof(st[0]));
        t32_rc65_end_rows(rc->t65, bytes, st, rows, nrows);
        rc->pictures++;
        rc->bits += (uint64_t)bytes * 8u;
        return;
    }
    if (rc->t33) {
        uint32_t st[T33_RC_STATS];

        memset(st, 0, sizeof(st));
        if (stats)
            memcpy(st, stats, (nstats < T33_RC_STATS ? nstats : T33_RC_STATS) * sizeof(st[0]));
        t32_rc33_end_rows(rc->t33, bytes, st, rows, nrows);
        rc->pictures++;
        rc->bits += (uint64_t)bytes * 8u;
        return;
    }
    memset(regs, 0, sizeof(regs));
    if (stats)
        memcpy(regs, stats, (nstats < EPRC_STAT_REGS ? nstats : EPRC_STAT_REGS) * sizeof(regs[0]));
    (void)EPRC_FrameEndEx(&rc->eprc, bytes, regs, &pic, 0);
    rc->pictures++;
    rc->bits += (uint64_t)bytes * 8u;
}

const uint8_t *t32_rc_slice(T32Rc *rc)
{
    if (rc->on && rc->t65)
        return t32_rc65_slice(rc->t65);       /* H.265: T33 revision 7 (#714), T32 revision 6 (#720) */
    return rc->on && rc->t33 ? t32_rc33_slice(rc->t33) : NULL;
}

const uint8_t *t32_rc_map(T32Rc *rc, int which, uint32_t *len)
{
    *len = 0;
    return rc->on && rc->t33 ? t32_rc33_map(rc->t33, which, len) : NULL;
}

uint32_t t32_rc_h265_tables(T32Rc *rc, const uint8_t **tab, uint32_t off[T65_TABLES], uint32_t *wrote)
{
    *tab = NULL;
    *wrote = 0;
    return rc->on && rc->t65 ? t32_rc65_tables(rc->t65, tab, off, wrote) : 0u;
}

int t32_rc_set_param(T32Rc *rc, unsigned id, const uint32_t *a)
{
    uint32_t *st = rc->stash;
    T33Pending *p = rc->t33 ? &rc->t33->pend : &rc->pend;

#ifdef PLATFORM_T33
    if (rc->hevc && rc->on && rc->t65)
        return id >= 0x11 && id <= 0x14 ? t32_rc65_set_param(rc->t65, id, a) : -1;
#endif
    if (rc->hevc || !rc->have_stash || id < 0x11 || id > 0x14)
        return -1;
    /* the vendor setters write the fields of the reconfiguration copy that
     * i264e_reconfig_rc_set fills too (bit rate, QP and I QP bounds; the
     * picture sizes have fields of their own) */
    if (id == 0x11)
        st[T33P_KBPS / 4] = (rc->t33 ? t32_rc33_get(rc->t33, T33P_MODE) == 1u : rc->mode == IMP_ENC_RC_MODE_CBR) ?
                            a[0] : a[1];
    else if (id == 0x12) {
        st[T33P_MAX_QP / 4] = a[0];
        st[T33P_MIN_QP / 4] = a[1];
    } else if (id == 0x13) {
        st[T33P_MAX_IQP / 4] = a[0];
        st[T33P_MIN_IQP / 4] = a[1];
    }
    if (rc->t33)
        return t32_rc33_set_param(rc->t33, id, a);
    /* no controller (FIXQP): the same fields, the bit rate by the running mode */
    switch (id) {
    case 0x11:
        p->kbps = rc->mode == IMP_ENC_RC_MODE_CBR ? a[0] : a[1];
        p->flags |= T33_SET_BITRATE;
        break;
    case 0x12:
        p->max_qp = a[0];
        p->min_qp = a[1];
        p->flags |= T33_SET_QPBOUND;
        break;
    case 0x13:
        p->max_iqp = a[0];
        p->min_iqp = a[1];
        p->max_pqp = a[2];
        p->min_pqp = a[3];
        p->flags |= T33_SET_IQPBOUND;
        break;
    default:
        p->pic_i = a[0];
        p->pic_p = a[1];
        p->flags |= T33_SET_PICSIZE;
        break;
    }
    return 0;
}

int t32_rc_idr_params(T32Rc *rc, unsigned flags, const uint32_t trig[2], const uint32_t sf[6], uint32_t qpg)
{
    uint32_t *st = rc->stash;
    int restart = (flags & 4u) != 0;    /* T32_E1RC_RESTART (#784) */

    if (rc->hevc)
        return ((flags & 2u) || restart) && rc->on;  /* the H.265 parameter fields: not ported (#784) */
    if (!rc->have_stash)
        return restart;
    st[0x194 / 4] = qpg;
    if (rc->t33)
        t32_rc33_set(rc->t33, 0x194, qpg);
    if (flags & 1u) {
        st[0x140 / 4] = trig[0];        /* a float word: validate makes (int) level 2..10 of it */
        st[0x144 / 4] = trig[1];
    }
    if (flags & 2u)
        for (unsigned i = 0; i < 6; i++)
            st[0x19c / 4 + i] = sf[i];
    return (flags & 7u) != 0;
}

uint32_t t32_rc_get_param(T32Rc *rc, uint32_t off)
{
    if (rc->t33)
        return t32_rc33_get(rc->t33, off);
    return off < sizeof(rc->stash) ? rc->stash[off / 4] : 0;
}

/* vendor 2.0.2.1 i264e_reconfig (0x818e4, flag 4): h+0x2a64.. -> P+0x1c0
 * (16 x 9 bytes), which i264e_ratecontrol_start copies for the controller;
 * H.265 I265eReconfig::ReconfigPFrame (0x983ec): -> i265e+0x110, rcStart
 * copies it to rc+0x2a8 */
void t32_rc_pskip(T32Rc *rc, uint32_t thr, uint8_t en, uint8_t req, uint32_t max_frames)
{
    if (rc->on && rc->t33)
        t32_rc33_set_pskip(rc->t33, thr, en, req, max_frames);
    if (rc->on && rc->t65)      /* T32 too (#977: vendor 2.2.0 H.265 RequestPskip, QEMU A/B) */
        t32_rc65_set_pskip(rc->t65, thr, en, req, max_frames);
}

void t32_rc_motion(T32Rc *rc, int on, int level)
{
    if (rc->on && rc->t65)
        t32_rc65_set_motion(rc->t65, on != 0, (uint8_t)(level < 0 ? 0 : level > 3 ? 3 : level));
}

void t32_rc_gdr(T32Rc *rc, uint8_t gate, uint8_t req, uint8_t en, uint32_t req_frames, uint32_t frames,
                uint32_t cycle)
{
    if (rc->on && rc->t33)
        t32_rc33_set_gdr(rc->t33, gate, req, en, req_frames, frames, cycle);
    /* H.265: T33 since #784; T32 too (#2408: vendor 2.2.0 QEMU, the same mask words and rows) */
    if (rc->on && rc->t65)
        t32_rc65_set_gdr(rc->t65, gate, req, en, req_frames, frames, cycle);
}

void t32_rc_roi(T32Rc *rc, const uint8_t rec[16][9])
{
    if (!rc->on)
        return;
    for (unsigned i = 0; i < 16; i++)
        for (unsigned j = 0; j < 9; j++) {
            if (rc->t33)
                t32_rc33_set8(rc->t33, 0x1c0 + 9 * i + j, rec[i][j]);
            else if (rc->t65)
                t32_rc65_set8(rc->t65, 0x110 + 9 * i + j, rec[i][j]);
        }
}

void t32_rc_map_roi(T32Rc *rc, const uint8_t *map, uint32_t size)
{
    if (rc->on && rc->t33 && map && size)
        t32_rc33_set_map(rc->t33, map, size);
    else if (rc->on && rc->t65 && map && size)
        t32_rc65_set_map(rc->t65, map, size);
}

void t32_rc_qpgai(T32Rc *rc, int on, const uint8_t *map, uint32_t size, uint32_t w, uint32_t h, uint8_t fore,
                  uint8_t mark)
{
    if (rc->on && rc->t33)
        t32_rc33_set_qpgai(rc->t33, on, map, size, w, h, fore, mark);
    else if (rc->on && rc->t65)
        t32_rc65_set_qpgai(rc->t65, on, map, size, w, h, fore, mark);
}

int t32_rc_fixqp_take(T32Rc *rc, int *qp_i, int *qp_p)
{
    T33Pending *p = &rc->pend;
    int r = 0;

    if (rc->on || !p->flags)
        return 0;
    if (p->flags & T33_SET_IQPBOUND) {
        *qp_i = clip((int32_t)p->max_iqp, 0, 51);
        *qp_p = clip((int32_t)p->max_pqp, 0, 51);
        r = 1;
    }
    memset(p, 0, sizeof(*p));
    return r;
}

/* #899: the vendor YuvInit (2.0.2.1 IMP_Encoder_YuvInit 0x1040c4 -> 0xe780c, H.264 case table
 * at 0xd78a0..) takes a QP byte of the rate-control head only when it is below 52 and the bit
 * rate only when it is not 0; otherwise the i264e_param_default value stays (initial QP 35,
 * max QP 45, min QP 15, max / min I QP 45 / 15, 2000 kbit/s).  The bound channel instead clamps
 * (a SetDefaultParam initial QP of -1 = 0xff becomes 51), so the stand-alone encoder maps these
 * fields itself before the shared channel set-up.  FIXQP has no head. */
void t32_rc_yuv_h264_defaults(IMPEncoderAttrRcMode *m)
{
    IMPEncoderAttrH264CBR *h = &m->attrH264Cbr;      /* the common head of every rate-controlled mode */

    if (m->rcMode == IMP_ENC_RC_MODE_FIXQP || m->rcMode > IMP_ENC_RC_MODE_AVBR)
        return;
    if (h->maxQp >= 52)
        h->maxQp = 45;
    if (h->minQp >= 52)
        h->minQp = 15;
    if (h->initialQp >= 52)
        h->initialQp = 35;
    if (h->maxIQp >= 52)
        h->maxIQp = 45;
    if (h->minIQp >= 52)
        h->minIQp = 15;
    if (!h->outBitRate)                             /* CBR outBitRate / VBR .. maxBitRate: same place */
        h->outBitRate = 2000;
}

/*
 * #1324: vendor T32 1.0.5 IMP_Encoder_GetChnAttrRcMode (0xdd2e8; 2.2.0 0xe2620 reads the block the same way, its
 * layout was not compared, addresses below are 1.0.5) on an H.264 channel reads the encoder's live
 * parameter block (i264e_get_param 3 = i264e_reconfig_rc_get 0x693b8: P+0xdc..+0x188) and maps it per
 * rate-control mode of the channel attribute (+68): rcMode = P+0xdc, then only the fields below (padding
 * bytes of the caller's buffer stay as they are).  Fields the channel set-up clamps or ignores (CBR
 * qualityLvl: i264e default 6) read back as the encoder runs them, not as requested.
 */
struct rc_rb { uint8_t dst, w; uint16_t p; };   /* attribute union offset, width (1 / 2 / 4 bytes), P offset */
static const struct rc_rb rb_common[] = {
    { 0x0, 1, 0xf0 }, { 0x1, 1, 0xec }, { 0x2, 1, 0xf4 }, { 0x3, 1, 0xf8 }, { 0x4, 1, 0xfc }, { 0x5, 1, 0x100 },
    { 0x8, 4, 0x110 },
};
static const struct rc_rb rb_cbr[] = {
    { 0xc, 1, 0x11c }, { 0xe, 2, 0x120 }, { 0x10, 2, 0x124 }, { 0x14, 4, 0x130 }, { 0x18, 1, 0x13c },
    { 0x1c, 4, 0x138 }, { 0x20, 4, 0x150 }, { 0x24, 4, 0x154 }, { 0x28, 4, 0x158 }, { 0x2c, 4, 0x15c },
};
static const struct rc_rb rb_vbr[] = {
    { 0xc, 1, 0x11c }, { 0x10, 4, 0x134 }, { 0x14, 4, 0x130 }, { 0x18, 4, 0x138 }, { 0x1c, 4, 0x150 },
    { 0x20, 4, 0x154 }, { 0x24, 4, 0x158 }, { 0x28, 4, 0x15c },
};
static const struct rc_rb rb_smart[] = {
    { 0xc, 1, 0x11c }, { 0x10, 4, 0x134 }, { 0x14, 4, 0x130 }, { 0x18, 4, 0x138 }, { 0x1c, 4, 0x150 },
    { 0x20, 4, 0x154 }, { 0x24, 1, 0x160 }, { 0x25, 1, 0x164 }, { 0x26, 1, 0x168 }, { 0x27, 1, 0x16c },
    { 0x28, 1, 0x170 }, { 0x29, 1, 0x174 }, { 0x2c, 4, 0x158 }, { 0x30, 4, 0x15c },
};
static const struct rc_rb rb_cvbr[] = {
    { 0xc, 4, 0x178 }, { 0x10, 4, 0x17c }, { 0x14, 1, 0x11c }, { 0x18, 4, 0x134 }, { 0x1c, 4, 0x180 },
    { 0x20, 4, 0x184 }, { 0x24, 4, 0x138 }, { 0x28, 4, 0x150 }, { 0x2c, 4, 0x154 }, { 0x30, 2, 0x188 },
    { 0x34, 4, 0x158 }, { 0x38, 4, 0x15c },
};
static const struct rc_rb rb_avbr[] = {
    { 0xc, 1, 0x11c }, { 0x10, 4, 0x134 }, { 0x14, 4, 0x130 }, { 0x18, 4, 0x138 }, { 0x1c, 4, 0x150 },
    { 0x20, 4, 0x154 }, { 0x24, 1, 0x160 }, { 0x25, 1, 0x164 }, { 0x28, 4, 0x158 }, { 0x2c, 4, 0x15c },
};
static const struct rc_rb rb_fixqp[] = { { 0x0, 4, 0xe0 }, { 0x4, 4, 0xe4 }, { 0x8, 4, 0xe8 }, { 0xc, 1, 0xf4 } };

static void rb_put(T32Rc *rc, uint8_t *u, const struct rc_rb *t, unsigned n)
{
    unsigned i;

    for (i = 0; i < n; i++) {
        uint32_t v = t32_rc_get_param(rc, t[i].p);
        uint16_t h = (uint16_t)v;

        if (t[i].w == 1)
            u[t[i].dst] = (uint8_t)v;
        else if (t[i].w == 2)
            memcpy(u + t[i].dst, &h, 2);
        else
            memcpy(u + t[i].dst, &v, 4);
    }
}

void t32_rc_readback(T32Rc *rc, IMPEncoderRcMode mode, IMPEncoderAttrRcMode *out)
{
    uint8_t *u = (uint8_t *)out + offsetof(IMPEncoderAttrRcMode, attrH264FixQp);

    out->rcMode = (IMPEncoderRcMode)t32_rc_get_param(rc, 0xdc);
    switch (mode) {
    case IMP_ENC_RC_MODE_FIXQP:
        rb_put(rc, u, rb_fixqp, sizeof(rb_fixqp) / sizeof(rb_fixqp[0]));
        return;
    case IMP_ENC_RC_MODE_CBR:
        rb_put(rc, u, rb_common, 7);
        rb_put(rc, u, rb_cbr, sizeof(rb_cbr) / sizeof(rb_cbr[0]));
        return;
    case IMP_ENC_RC_MODE_VBR:
        rb_put(rc, u, rb_common, 7);
        rb_put(rc, u, rb_vbr, sizeof(rb_vbr) / sizeof(rb_vbr[0]));
        return;
    case IMP_ENC_RC_MODE_SMART:
        rb_put(rc, u, rb_common, 7);
        rb_put(rc, u, rb_smart, sizeof(rb_smart) / sizeof(rb_smart[0]));
        return;
    case IMP_ENC_RC_MODE_CVBR:
        rb_put(rc, u, rb_common, 7);
        rb_put(rc, u, rb_cvbr, sizeof(rb_cvbr) / sizeof(rb_cvbr[0]));
        return;
    case IMP_ENC_RC_MODE_AVBR:
        rb_put(rc, u, rb_common, 7);
        rb_put(rc, u, rb_avbr, sizeof(rb_avbr) / sizeof(rb_avbr[0]));
        return;
    default:                            /* vendor: error log, the mode word only */
        return;
    }
}
