/*
 * Overflows of the T31 / T40 / T41 frame controller.
 *
 * VBR for 24 hours of stream time (#2432).  The controller compares the
 * idle time of the channel with a share of the elapsed time; the OEM forms
 * that share as spare rate * 90000 * pictures * clk_ratio in 64 bits, which
 * wraps after 71 minutes at 2 Mbit/s target, 4 Mbit/s maximum, and its idle
 * time wraps at 2^32 ticks (13.3 h).  From then on the QP is not raised above
 * the target any more, in episodes until the next wrap.
 * A steady scene that needs the target rate has to stay there: every hour
 * within 10 % of the target.  A still scene must stay at the minimum QP.
 */
#include "t40/t31_al_rc.h"

#include <math.h>
#include <stdio.h>
#include <string.h>

#define FPS 25
#define HOUR (3600 * FPS)

static int run(uint32_t rc_mode, uint32_t al_mode, uint32_t target, uint32_t max, double i_bits, double p_bits,
               int hours, int still)
{
    T31AlRc rc;
    T31AlRcParam p;
    T31AlGopParam g;
    uint32_t seed = 1;
    double bits = 0, qps = 0;
    int bad = 0;
    long i;

    memset(&rc, 0, sizeof(rc));
    memset(&p, 0, sizeof(p));
    memset(&g, 0, sizeof(g));
    p.mode = al_mode;
    p.initial_rem_delay = 216000u;
    p.cpb_size = 270000u;
    t31_al_rc_frame_rate(FPS, 1u, &p.frame_rate, &p.clk_ratio);
    p.target_bitrate = target;
    p.max_bitrate = max;
    p.initial_qp = 30;
    p.min_qp = 15;
    p.max_qp = 45;
    p.ip_delta = p.pb_delta = -1;
    p.options = 1u;
    p.num_pixels = 1920u * 1080u;
    p.max_psnr_x100 = 4200u;
    p.max_pel = 255u;
    g.mode = 2u;
    g.length = 50u;
    if (t31_al_rc_init(&rc, rc_mode, &p, &g) != 0)
        return 1;
    for (i = 0; i < (long)hours * HOUR; ++i) {
        int idr = i % 50 == 0;
        T31AlRcPicture pic;
        T31AlRcStatus st;
        int32_t filler;
        uint32_t size;
        int qp;

        memset(&pic, 0, sizeof(pic));
        memset(&st, 0, sizeof(st));
        pic.type = idr ? 2u : 1u;
        pic.flags = idr ? 3u : 2u;
        qp = t31_al_rc_picture_qp(&rc, &pic);
        seed = seed * 1664525u + 1013904223u;           /* +-5 % */
        size = 3000u + (uint32_t)((idr ? i_bits : p_bits) * (0.95 + (seed >> 8) / 167772160.0) *
                                  pow(2.0, (26 - qp) / 6.0));
        st.bits = size;
        st.qp = (int16_t)qp;
        st.stat28 = 8160u * 4u * (idr ? 100u : 2u) / 100u;      /* intra */
        st.stat32 = idr ? 0u : 8160u * 2u;                      /* skipped */
        st.stat44 = 8160u / 4u;
        st.sse_lo = (uint32_t)(1920.0 * 1080 * 4 * pow(2.0, (qp - 26) / 3.0));
        filler = t31_al_rc_picture_start(&rc, &pic, &st, size);
        t31_al_rc_update(&rc, &pic, &st, size, 0u,
                         filler > 0 ? (uint32_t)(filler < 8 ? 8 : filler) * 8u : 0u);
        bits += size;
        qps += qp;
        if ((i + 1) % HOUR == 0) {
            double rate = bits / 3600.0;

            qps /= HOUR;
            if (still ? qps > 16.0 : (rate > 1.10 * target || rate < 0.90 * target)) {
                if (!bad)
                    printf("  AL mode %u target %u max %u: hour %ld %.0f bit/s, mean QP %.1f\n",
                           al_mode, target, max, (i + 1) / HOUR, rate, qps);
                bad = 1;
            }
            bits = qps = 0;
        }
    }
    return bad;
}

/* CBR 8 Mbit/s, 4K25, GOP 250, 10 s still, then busy (#2436): the QP has to go
 * up at once.  The predicted size of the rest of the GOP passed 32 bits and
 * the QP stayed at the minimum for the whole GOP. */
static int busy_start(uint32_t rc_mode, uint32_t al_mode)
{
    T31AlRc rc;
    T31AlRcParam p;
    T31AlGopParam g;
    double bits = 0;
    int i;

    memset(&rc, 0, sizeof(rc));
    memset(&p, 0, sizeof(p));
    memset(&g, 0, sizeof(g));
    p.mode = al_mode;
    p.initial_rem_delay = 216000u;
    p.cpb_size = 270000u;
    t31_al_rc_frame_rate(FPS, 1u, &p.frame_rate, &p.clk_ratio);
    p.target_bitrate = p.max_bitrate = 8000000u;
    p.initial_qp = 30;
    p.min_qp = 15;
    p.max_qp = 45;
    p.ip_delta = p.pb_delta = -1;
    p.options = 1u;
    p.num_pixels = 3840u * 2160u;
    p.max_psnr_x100 = 4200u;
    p.max_pel = 255u;
    g.mode = 2u;
    g.length = 250u;
    if (t31_al_rc_init(&rc, rc_mode, &p, &g) != 0)
        return 1;
    for (i = 0; i < 1000; ++i) {
        int idr = i % 250 == 0, busy = i >= 500, qp;
        T31AlRcPicture pic;
        T31AlRcStatus st;
        int32_t filler;
        uint32_t size;

        memset(&pic, 0, sizeof(pic));
        memset(&st, 0, sizeof(st));
        pic.type = idr ? 2u : 1u;
        pic.flags = idr ? 3u : 2u;
        qp = t31_al_rc_picture_qp(&rc, &pic);
        size = 3000u + (uint32_t)((busy ? idr ? 13.3e6 : 7.5e6 : 100.0) * pow(2.0, (26 - qp) / 6.0));
        st.bits = size;
        st.qp = (int16_t)qp;
        st.stat28 = 32400u * 4u * (idr ? 100u : 2u) / 100u;
        st.stat44 = 32400u / 4u;
        filler = t31_al_rc_picture_start(&rc, &pic, &st, size);
        t31_al_rc_update(&rc, &pic, &st, size, 0u,
                         filler > 0 ? (uint32_t)(filler < 8 ? 8 : filler) * 8u : 0u);
        if (i >= 550 && i < 750)        /* 2 s after the change */
            bits += size / 200.0;
    }
    printf("  AL mode %u busy after still: %.2f Mbit per picture\n", al_mode, bits / 1e6);
    return bits > 2.5e6;
}

int main(void)
{
    int bad = 0;

    bad |= run(1u, 2u, 2000000u, 4000000u, 720000.0, 124000.0, 24, 0);
    bad |= run(1u, 2u, 2000000u, 8000000u, 720000.0, 124000.0, 24, 0);
    bad |= run(8u, 4u, 2000000u, 4000000u, 720000.0, 124000.0, 24, 0);
    bad |= run(1u, 2u, 2000000u, 4000000u, 20000.0, 100.0, 24, 1);
    bad |= busy_start(0u, 1u);
    printf("al_rc_longrun: %s\n", bad ? "FAILED" : "ok");
    return bad;
}
