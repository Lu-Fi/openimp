/* T10/T20/T21/T30 encoder rate below the sensor rate (#1001, cross-SoC of
 * the T23 fix #986).
 *
 * Before every picture the vendor channel thread compares the sensor rate
 * the FrameSource wrote on the frame with the configured output rate and
 * codes at the lower of the two (c_reduce_fraction / i264e_reduce_fraction),
 * handing it to the encoder as i264e parameter 5:
 *   - T20 3.12.0 (T10 3.12.0 is the same file, md5 da38e940)
 *     do_channel_process_h264e 0x512fc: sensor param[0x36]/[0x37], output
 *     [0x38]/[0x39], encoder rate [0xe]/[0xf]; i264e_set_param 5 / 7.
 *   - T21 1.0.33 do_channel_process_h264e 0x4fb30: sensor [0x33]/[0x34],
 *     output [0x35]/[0x36], encoder [0xe]/[0xf], only for enType 1 (H.264).
 *   - T30 1.0.5 encoder_get_fps_mask 0xb6524 (called from
 *     do_channel_process_h264e 0xb6d9c): sensor +200/+0xcc, output
 *     +0xd0/+0xd4, encoder +0x38/+0x3c; i264e_set_param 5 (H.264, type 1)
 *     or i265e_set_param 5 (H.265, type 2).
 * Rule (all three): output <= sensor -> output rate, else the sensor rate.
 *
 * The GOP half of the same code (whole seconds kept on a rate change, a
 * SetGOPSize request rounded up, an IDR after every change) already runs in
 * the codec on these SoCs (src/t30/t30_gop_glue.h, #367) from the rate the
 * codec is given; so here only the rate is picked, the glue derives the GOP
 * from it exactly as the vendor does.  T23 has no glue and keeps its own
 * rate + GOP helper (src/t23/t23_enc_rate.h).
 */
#ifndef OPENIMP_T2X_ENC_RATE_H
#define OPENIMP_T2X_ENC_RATE_H

#include <stdint.h>

typedef struct {
    uint32_t num, den;          /* the rate last handed to the codec */
    int valid;
} T2xEncRate;

static inline void t2x_enc_rate_reduce(uint32_t *num, uint32_t *den)
{
    uint32_t a = *num, b = *den, t;

    while (b) {
        t = a % b;
        a = b;
        b = t;
    }
    if (a) {
        *num /= a;
        *den /= a;
    }
}

/* The encoder rate for a frame of sensor rate src on a channel of output
 * rate out (vendor: output <= sensor -> output, else sensor), reduced.
 * 0 when a rate is unknown (the configured rate stays). */
static inline int t2x_enc_rate_pick(uint32_t src_num, uint32_t src_den,
                                    uint32_t out_num, uint32_t out_den,
                                    uint32_t *num, uint32_t *den)
{
    if (!src_num || !src_den || !out_num || !out_den)
        return 0;
    if ((uint64_t)out_num * src_den <= (uint64_t)src_num * out_den) {
        *num = out_num;
        *den = out_den;
    } else {
        *num = src_num;
        *den = src_den;
    }
    t2x_enc_rate_reduce(num, den);
    return 1;
}

/* Before a picture: 1 when the codec must get r->num / r->den. */
static inline int t2x_enc_rate_step(T2xEncRate *r, uint32_t src_num,
                                    uint32_t src_den, uint32_t out_num,
                                    uint32_t out_den)
{
    uint32_t num, den;

    if (!t2x_enc_rate_pick(src_num, src_den, out_num, out_den, &num, &den))
        return 0;
    if (r->valid && num == r->num && den == r->den)
        return 0;
    r->num = num;
    r->den = den;
    r->valid = 1;
    return 1;
}

#endif
