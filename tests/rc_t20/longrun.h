/*
 * Long-run checks of the T10 / T20 controllers with a synthetic encoder
 * (bits = complexity x 2^((26 - QP) / 6)), shared by rc_t10_test.c and
 * rc_t20_test.c.  The includer defines LR(name) -> RCT10_name / RCT20_name,
 * the types LR_RC, LR_PARAMS, LR_PIC, LR_STATS and the state offsets LR_LEFT
 * (bits left, the history of gopRelation) LR_SETUP(p)
 * and LR_MOTION(st, x) (T20 statistics registers).
 *
 *  - history: gopRelation 1 carries the bits left from GOP to GOP.  Always
 *    over the rate at the maximum QP the debt passed -2^31 and became a
 *    credit; always under it at the minimum QP the credit became a debt.
 *  - budget: bit rate x GOP is above 2^31 at 20 Mbit/s and GOP 250.
 *  - guard: GOP 3 (and T10 SMART with an I picture above the GOP budget)
 *    walked down to the minimum QP although the channel was over its rate.
 */
#ifndef RC_LONGRUN_H
#define RC_LONGRUN_H

#include <math.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

typedef struct {
    uint32_t method, gop, kbps, rel, guard;
    double i_bits, p_bits;      /* at QP 26 */
    long pictures;
} LrRun;

typedef struct {
    double qp, kbps;            /* mean of the last minute */
    int32_t left_min, left_max; /* LR_LEFT after the first 100 GOPs */
} LrOut;

static int lr_run(const LrRun *r, LrOut *o)
{
    LR_RC rc;
    LR_PARAMS p;
    LR_PIC pic;
    double tail_bits = 0, tail_qp = 0;
    uint32_t seed = 1;
    long i;

    memset(&rc, 0, sizeof(rc));
    LR(DefaultParams)(&p);
    p.method = r->method;
    p.width = 1920;
    p.height = 1080;
    p.gop = r->gop;
    p.bitrate = p.max_bitrate = r->kbps;
    p.gop_relation = r->rel;
    p.min_qp = 15;
    p.max_qp = 45;
    p.static_time = 2;
    p.rate_guard = r->guard;
    LR_SETUP(p);
    if (LR(Init)(&rc, &p) != 0)
        return -1;
    o->left_min = INT32_MAX;
    o->left_max = INT32_MIN;
    for (i = 0; i < r->pictures; i++) {
        int idr = i % (long)r->gop == 0;
        LR_STATS st;
        int32_t left;

        LR_START(&rc, idr, &pic);
        memset(&st, 0, sizeof(st));
        /* complexity and motion counts follow the P size, +-3 % */
        seed = seed * 1664525u + 1013904223u;
        st.cmpx = (uint32_t)((r->p_bits * 4 + 104000) * (0.97 + (seed >> 8) / 279620266.0));
        LR_MOTION(st, r->p_bits / 2073600.0);
        do {
            seed = seed * 1664525u + 1013904223u;       /* +-5 % */
            st.bits = (uint32_t)((idr ? r->i_bits : r->p_bits) * (0.95 + (seed >> 8) / 167772160.0) *
                                 pow(2.0, (26 - (int)pic.qp) / 6.0)) + 800;
        } while (LR(End)(&rc, &st, &pic) == 1);
        memcpy(&left, rc.s + LR_LEFT, sizeof(left));
        if (i >= 100 * (long)r->gop) {
            o->left_min = left < o->left_min ? left : o->left_min;
            o->left_max = left > o->left_max ? left : o->left_max;
        }
        if (i >= r->pictures - 1500) {
            tail_bits += st.bits;
            tail_qp += pic.qp;
        }
    }
    LR_FREE(&rc);
    o->qp = tail_qp / 1500;
    o->kbps = tail_bits / 60000;
    return 0;
}

static int longrun_check(const char *name)
{
    int bad = 0;
    uint32_t m;
    LrOut o;

    for (m = 1; m <= 3; m++) {
        /* VBR / SMART set the bits left anew inside a GOP, at most a few GOP
         * budgets (1024000 bits); a wrapped debt is near 2^31.
         * 40 min at ~3 x the rate, 2 h of a still scene */
        const LrRun over = { m, 25, 1000, 1, 1, 3300000, 1900000, 60000 };
        const LrRun still = { m, 25, 8000, 1, 1, 20000, 0, 180000 };
        const LrRun wide = { m, 250, 20000, 0, 1, 20000, 0, 30000 };
        const LrRun gop3 = { m, 3, 2000, 0, 1, 740000, 120000, 90000 };
        const LrRun busy = { m, 10, 500, 0, 1, 3300000, 1900000, 30000 };

        /* SMART with a debt from the GOPs before */
        const LrRun debt = { m, 25, 64, 1, 1, 720000, 124000, 180000 };

        if (lr_run(&debt, &o) || o.qp < 40) {
            printf("%s longrun method %u: gopRelation debt QP %.1f, %.0f of 64 kbit/s\n", name, m, o.qp, o.kbps);
            bad = 1;
        }
        if (lr_run(&over, &o) || o.left_max > 16 * 1024000) {
            printf("%s longrun method %u: debt became a credit of %d bits\n", name, m, o.left_max);
            bad = 1;
        }
        if (lr_run(&still, &o) || o.left_min < 0 || o.qp > 17) {
            printf("%s longrun method %u: credit became %d bits, QP %.1f\n", name, m, o.left_min, o.qp);
            bad = 1;
        }
        if (lr_run(&wide, &o) || o.qp > 17) {
            printf("%s longrun method %u: 20 Mbit/s GOP 250 still scene QP %.1f\n", name, m, o.qp);
            bad = 1;
        }
        if (lr_run(&gop3, &o) || o.kbps > 3000) {
            printf("%s longrun method %u: GOP 3 QP %.1f, %.0f of 2000 kbit/s\n", name, m, o.qp, o.kbps);
            bad = 1;
        }
        if (lr_run(&busy, &o) || o.qp < 40) {
            printf("%s longrun method %u: busy scene QP %.1f, %.0f of 500 kbit/s\n", name, m, o.qp, o.kbps);
            bad = 1;
        }
    }
    printf("%s longrun: %s\n", name, bad ? "FAILED" : "ok");
    return bad;
}

#endif
