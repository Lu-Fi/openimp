/*
 * #2601: the QP range in the EP2 header follows the channel's window before every picture (T31, T40, T41).
 * The AVPU clamps every coded macroblock to that range, so a window written only at the first picture made a live
 * SetChnQpBounds and a ROI window outside the old range ineffective.  Vendor: encode1 -> AL_UpdateAutoQpCtrl.
 */
#include <assert.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "t40/codec-t40.c"
#include "t40/t31_hevc_headers.c"

int openimp_log_level = 0;
void imp_log_emit(int prio, const char *tag, const char *fmt, ...)
{
    (void)prio; (void)tag; (void)fmt;
}

static AL_CodecEncode *enc;
static uint32_t cmd[0x800];

static uint32_t range(void)
{
    uint32_t v;

    memcpy(&v, (uint8_t *)enc->avpu.interm_buf.map + enc->avpu.interm_ep1_size + enc->avpu.interm_wpp_size +
#if defined(PLATFORM_T41)
               0x100u +
#endif
               0x10u, sizeof(v));
    return v;
}

/* the per-picture step of the encoding thread before the command is built */
static uint32_t picture(int is_idr)
{
#if defined(PLATFORM_T41)
    enc->avpu.frame_number = is_idr ? 0u : 1u;
    assert(avpu_t41_fill_command(&enc->avpu, cmd, 0, 0x2000000u, is_idr) == 0);
#else
    avpu_picture_tables(&enc->avpu, 0u, is_idr);
#endif
    return range();
}

static void check(const char *what, uint32_t got, uint32_t want)
{
    printf("%-52s %08x\n", what, got);
    if (got != want) {
        printf("FAIL: want %08x\n", want);
        exit(1);
    }
}

int main(void)
{
    ALAvpuContext *ctx;
    IMPEncoderRoiAttr roi;

    enc = calloc(1, sizeof(*enc));
    assert(enc);
    ctx = &enc->avpu;
    ctx->fd = -1;
    ctx->enc_w = 640;
    ctx->enc_h = 360;
    ctx->fps_num = 15;
    ctx->fps_den = 1;
    ctx->bitrate = 384000;
    ctx->gop_length = 50;
    ctx->rc_mode = HW_RC_MODE_CBR;
    ctx->qp = 35;
    ctx->min_qp = 20;
    ctx->max_qp = 45;
    ctx->interm_ep1_size = 0x6400;
    ctx->interm_wpp_size = 0x100;
    ctx->interm_ep2_size = 0x40 + 4 * 920;
    ctx->interm_buf.size = 0x10000;
    ctx->interm_buf.map = calloc(1, ctx->interm_buf.size);
    ctx->interm_buf.phy_addr = 0x1000000;
    ctx->rec_buf.phy_addr = 0x3000000;
    ctx->rec_trace_buf.phy_addr = 0x4000000;
    ctx->stream_bufs_used = 1;
    ctx->stream_bufs[0].phy_addr = 0x5000000;
    ctx->stream_buf_size = 0x40000;
#if defined(PLATFORM_T41)
    ctx->cl_entry_size = OPENIMP_T41_CL_SLOT_SIZE;
#endif
    assert(avpu_t40_init_ep2(ctx) == 0);
    check("CreateChn 20..45", range(), 0x2d140302u);
    check("first picture", picture(1), 0x2d140302u);

    assert(AL_Codec_Encode_SetQpBounds(enc, 30, 40) == 0);
    check("live 30..40, P picture", picture(0), 0x281e0302u);
    assert(AL_Codec_Encode_SetQpBounds(enc, 5, 51) == 0);
    check("live 5..51 (vendor floor 10)", picture(0), 0x330a0302u);

    memset(&roi, 0, sizeof(roi));
    roi.st_roi[0].enable = 1;
    roi.st_roi[0].rect.w = 640;
    roi.st_roi[0].rect.h = 32;
    roi.st_roi[0].qp = -10;
    roi.st_roi[0].mode = IMP_ROI_QPMODE_DELTA;
    assert(AL_Codec_Encode_SetRoiAttr(enc, &roi) == 0);
    check("ROI -10: range opened below min_qp", picture(0), 0x33000302u);
    assert(AL_Codec_Encode_SetQpBounds(enc, 30, 40) == 0);
    check("ROI -10, live 30..40", picture(0), 0x28140302u);
    roi.st_roi[0].qp = 8;
    assert(AL_Codec_Encode_SetRoiAttr(enc, &roi) == 0);
    check("ROI +8: range opened above max_qp", picture(0), 0x301e0302u);
#if !defined(PLATFORM_T41)
    {
        /* the table: slice QP 30 = min_qp, delta -10 and absolute 15 are written as they are */
        const uint8_t *t = (uint8_t *)ctx->interm_buf.map + ctx->interm_ep1_size + ctx->interm_wpp_size + 0x40;
        uint32_t qp = avpu_t40_picture_qp(ctx, 0);

        roi.st_roi[0].qp = -10;
        roi.st_roi[1] = roi.st_roi[0];
        roi.st_roi[1].rect.y = 64;
        roi.st_roi[1].mode = IMP_ROI_QPMODE_FIXED_QP;
        roi.st_roi[1].qp = 15;
        assert(AL_Codec_Encode_SetRoiAttr(enc, &roi) == 0);
        (void)picture(0);
        check("table entry of delta -10", t[0], (uint32_t)-10 & 0x3fu);
        check("table entry of absolute 15", t[4 * 40], (15u - qp) & 0x3fu);
        check("uncovered macroblock", t[2 * 40], 0u);
        assert(AL_Codec_Encode_SetQpBounds(enc, 35, 40) == 0);
        qp = avpu_t40_picture_qp(ctx, 0);
        (void)picture(0);
        check("absolute 15 follows the slice QP at once", t[4 * 40], (15u - qp) & 0x3fu);
        roi.st_roi[1].enable = 0;
        /* H.265 (#2601 T31, #2603 T40): 8 bytes per 32x32 CTB, bytes 0..4 the QP; 40..71 x 8..39 touches CTBs 1, 2 of rows 0, 1 */
        ctx->codec_hevc = 1;
        memset(&roi, 0, sizeof(roi));
        roi.st_roi[0].enable = 1;
        roi.st_roi[0].rect.x = 40;
        roi.st_roi[0].rect.y = 8;
        roi.st_roi[0].rect.w = 32;
        roi.st_roi[0].rect.h = 32;
        roi.st_roi[0].qp = -6;
        roi.st_roi[0].mode = IMP_ROI_QPMODE_DELTA;
        assert(AL_Codec_Encode_SetRoiAttr(enc, &roi) == 0);
        (void)picture(0);
        for (uint32_t c = 0; c < 20u * 12u; c++) {
            uint32_t in = c % 20 >= 1 && c % 20 <= 2 && c / 20 <= 1;

            for (uint32_t k = 0; k < 5u; k++)
                if (t[8 * c + k] != (in ? 0x3au : 0u))
                    check("H.265 table entry", t[8 * c + k], in ? 0x3au : 0u);
        }
#if !defined(PLATFORM_T31)
        {
            /* SetChnMapRoi: one byte per CTB on H.265 */
            static uint8_t map[20 * 12];
            CodecMapRoiAttr m;

            memset(&roi, 0, sizeof(roi));
            assert(AL_Codec_Encode_SetRoiAttr(enc, &roi) == 0);
            memset(&m, 0, sizeof(m));
            map[21] = (uint8_t)((-7 & 0x3f) << 2 | 2);
            m.map = map;
            m.mapSize = 920;
            assert(AL_Codec_Encode_SetMapRoi(enc, &m) == -1);
            m.mapSize = sizeof(map);
            assert(AL_Codec_Encode_SetMapRoi(enc, &m) == 0);
            (void)picture(0);
            check("H.265 map entry, CTB 21", t[8 * 21 + 4], 0x39u);
            check("H.265 map entry, CTB 22", t[8 * 22], 0u);
            memset(&m, 0, sizeof(m));
            assert(AL_Codec_Encode_SetMapRoi(enc, &m) == 0);
        }
#endif
        ctx->codec_hevc = 0;
    }
#else
    {
        /* T41 H.265 (#2603), vendor 1.2.6 on_encoder_group_data_update 0x35a10..0x35de0: 8 bytes per 32x32 CTB,
         * byte 0 the QP, byte 3 0x20, the size rounded to the nearest CTB */
        const uint8_t *t = (uint8_t *)ctx->interm_buf.map + ctx->interm_ep1_size + ctx->interm_wpp_size + 0x140;

        ctx->codec_hevc = 1;
        memset(&roi, 0, sizeof(roi));
        roi.st_roi[0].enable = 1;
        roi.st_roi[0].rect.x = 40;
        roi.st_roi[0].rect.y = 8;
        roi.st_roi[0].rect.w = 60;
        roi.st_roi[0].rect.h = 40;
        roi.st_roi[0].qp = -6;
        roi.st_roi[0].mode = IMP_ROI_QPMODE_DELTA;
        assert(AL_Codec_Encode_SetRoiAttr(enc, &roi) == 0);
        (void)picture(0);
        for (uint32_t c = 0; c < 20u * 12u; c++) {
            uint32_t in = c % 20 >= 1 && c % 20 <= 2 && c / 20 == 0;

            for (uint32_t k = 0; k < 8u; k++)
                if (t[8 * c + k] != (k == 0u ? (in ? 0xfau : 0u) : k == 3u ? 0x20u : 0u))
                    check("T41 H.265 table entry", t[8 * c + k], k == 0u && in ? 0xfau : 0xffu);
        }
        check("T41 H.265: the command reads the table", cmd[152] & 9u, 9u);
        memset(&roi, 0, sizeof(roi));
        assert(AL_Codec_Encode_SetRoiAttr(enc, &roi) == 0);
        (void)picture(0);
        check("T41 H.265: off again", cmd[152] & 9u, 0u);
        {
            ALAvpuContext size = *ctx;

            (void)avpu_interm_layout(&size, 640, 360);
            check("T41 H.265: EP2 size 0x40 + 8 bytes per CTB", size.interm_ep2_size, 0x40u + 1920u);
        }
        ctx->codec_hevc = 0;
        roi.st_roi[0].enable = 1;
        roi.st_roi[0].rect.w = 640;
        roi.st_roi[0].rect.h = 32;
        roi.st_roi[0].qp = 8;
        assert(AL_Codec_Encode_SetRoiAttr(enc, &roi) == 0);
    }
#endif
#if defined(PLATFORM_T41)
    assert(AL_Codec_Encode_SetQpBoundsPerFrame(enc, 25, 38, 30, 44) == 0);
    check("per-type window, I picture", picture(1), 0x2e190302u);
    check("per-type window, P picture", picture(0), 0x331e0302u);
#endif

    /* FixQP: T31 / T40 leave 0..51, T41 pins the QP and opens it for a ROI window */
    ctx->rc_mode = HW_RC_MODE_FIXQP;
    ctx->qp = 30;
    ctx->min_qp = ctx->max_qp = 30;
#if defined(PLATFORM_T41)
    ctx->t41_qp_i_set = 0;
#endif
    ctx->roi_pending = 1;
    check("FixQP 30 with a ROI window", picture(0), 0x33000302u);
    memset(&roi, 0, sizeof(roi));
    assert(AL_Codec_Encode_SetRoiAttr(enc, &roi) == 0);
#if defined(PLATFORM_T41)
    check("FixQP 30, ROI off", picture(0), 0x1e1e0302u);
#else
    check("FixQP 30, ROI off", picture(0), 0x33000302u);
#endif
    puts("ep2_range_test: ok");
    return 0;
}
