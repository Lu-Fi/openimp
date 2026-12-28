/*
 * #2602: a live SetChnBitRate far below the running rate is reached, and the old rate comes back (T31, T40;
 * CBR and VBR; T41 CBR: tests/t41 rate_control_test).  The vendor stores the target as uMaxBitRate too in CBR (T31 1.1.6 AL_Codec_Encode_SetBitRate
 * +0x27e0..0x2830).  With the maximum of CreateChn kept, the bucket still filled at 384 kbit/s and the picture QP
 * stayed at min_qp for ever: 384 -> 24 kbit/s gave 70..220 kbit/s on a T31.
 * Picture model: static scene, sizes halve every 6 QP (190 kbit I, 1.9 kbit P at QP 20, 200 bit floor).
 */
#include <assert.h>
#include <math.h>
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

#define GOP 50
#define FPS 15

static AL_CodecEncode *enc;
static uint32_t frame;

static uint32_t next_qp(int idr)
{
    assert(avpu_t31_prepare_picture(&enc->avpu) == 0);
    return avpu_t40_picture_qp(&enc->avpu, idr);
}

static void done(uint32_t qp, uint32_t bits, int idr)
{
    enc->avpu.stream_is_idr[0] = idr;
    enc->avpu.t31_rate_control_qp_by_buf[0] = qp;
    {
        T31AlRcStatus status;

        memset(&status, 0, sizeof(status));
        avpu_t31_allegro_complete_status(&enc->avpu, 0, bits, &status, 0);
    }
}

/* kbit/s of the last of n GOPs, *qp the last P picture's */
static uint32_t run(int gops, uint32_t *qp)
{
    uint32_t sum = 0;

    for (int g = 0; g < gops; g++) {
        sum = 0;
        for (int i = 0; i < GOP; i++, frame++) {
            uint32_t q = next_qp(i == 0);
            double k = pow(2.0, -((double)q - 20.0) / 6.0);
            uint32_t bits = i ? 200u + (uint32_t)(1900.0 * k) : (uint32_t)(190000.0 * k);

            done(q, bits, i == 0);
            sum += bits;
            *qp = q;
        }
    }
    return (uint32_t)((uint64_t)sum * FPS / GOP / 1000u);
}

static void mode_test(const char *name, uint32_t al_mode, int hw_mode)
{
    ALAvpuContext *ctx;
    uint32_t q0, q1, q2, r0, r1, r2;

    enc = calloc(1, sizeof(*enc));
    assert(enc);
    ctx = &enc->avpu;
    ctx->fd = -1;
    ctx->enc_w = 640;
    ctx->enc_h = 360;
    ctx->fps_num = FPS;
    ctx->fps_den = 1;
    ctx->gop_length = GOP;
    ctx->rc_mode = hw_mode;
    ctx->qp = 35;
    ctx->min_qp = 20;
    ctx->max_qp = 45;
    ctx->qp_ip_delta = -1;
    ctx->bitrate = 384000;
    enc->rc_al_mode = ctx->t31_al_mode = al_mode;
    enc->rc_max_bitrate = ctx->t31_max_bitrate = 384000;

    r0 = run(20, &q0);
    assert(AL_Codec_Encode_SetBitRate(enc, 24000, 24000) == 0);
    r1 = run(8, &q1);
    assert(AL_Codec_Encode_SetBitRate(enc, 384000, 384000) == 0);
    r2 = run(8, &q2);
    printf("%s: 384 -> %u kbit/s QP %u, 24 -> %u kbit/s QP %u, 384 -> %u kbit/s QP %u\n",
           name, r0, q0, r1, q1, r2, q2);
    if (r1 > 27u || r2 + 2u < r0) {
        printf("FAIL: the new rate is not reached\n");
        exit(1);
    }
    free(enc);
}

int main(void)
{
    mode_test("CBR", 1u, HW_RC_MODE_CBR);
    mode_test("VBR", 2u, HW_RC_MODE_VBR);
    puts("rate_step_test: ok");
    return 0;
}
