/* GOP length 1 (#2445): the vendor controllers keep one QP whatever the
 * pictures cost (eprc_*gop1_vectors.txt); with EprcParams.gop1_rc the QP has
 * to follow the bit rate.  The caller gives the controller as three
 * functions, so the same check runs on T21, T23, T30 H.264 and H.265. */
#include <math.h>
#include <stdio.h>
#include <string.h>

#include "eprc/eprc.h"

typedef struct {
    const char *name;
    uint32_t codec;
    int (*open)(const EprcParams *p);
    int (*start)(uint32_t since_idr);                   /* the QP */
    int (*end)(uint32_t bytes, uint32_t frame, int *qp); /* 1: code again at *qp */
    void (*close)(void);
} Gop1Ctl;

#define GOP1_SEG 250            /* pictures per scene part */

/* bits/pixel at QP 26: quiet, busy, quiet, busy; 4 % size noise */
static uint32_t gop1_bits(const EprcParams *p, int i, int qp, int intra)
{
    static const double cost[2] = { 0.1, 1.6 };
    double px = (double)p->width * p->height;
    double b = cost[(i / GOP1_SEG) & 1] * px * pow(2.0, (26 - qp) / 6.0) *
               (0.96 + 0.01 * (i * 7 % 9)) * (intra ? 1.0 : 0.1) + 1500.0;

    return (uint32_t)(b > px * 12.0 ? px * 12.0 : b);
}

static int gop1_scene(const Gop1Ctl *c, uint32_t mode, uint32_t kbps, uint32_t fps)
{
    EprcParams p;
    double goal, sum = 0;
    int i, qp, lo = 99, hi = 0, bad = 0, again = 0;

    memset(&p, 0, sizeof(p));
    p.codec = c->codec;
    p.width = 1920;
    p.height = 1080;
    p.rc_mode = mode;
    p.gop = 1;
    p.gop1_rc = 1;
    p.fps_num = fps;
    p.fps_den = 1;
    p.min_qp = 15;
    p.max_qp = 45;
    p.bitrate = p.max_bitrate = kbps;
    p.frm_qp_step = 3;
    p.gop_qp_step = 15;
    p.static_time = 2;
    p.change_pos = 80;
    p.quality = 4;
    p.init_qp = c->codec ? 35 : -1;
    p.fluct_lvl = 2;
    p.ip_ratio = 1.4;
    if (c->open(&p) != 0)
        return 1;
    goal = kbps * 1000.0 / fps * (mode == EPRC_MODE_CBR ? 1.0 : 0.8);
    for (i = 0; i < 4 * GOP1_SEG; i++) {
        uint32_t bits;
        int k = 0;

        qp = c->start(0);
        bits = gop1_bits(&p, i, qp, 1);
        while (c->end(bits / 8u, (uint32_t)i, &qp) == 1 && k++ < 8)
            bits = gop1_bits(&p, i, qp, 1);
        if (qp < 15 || qp > 46)         /* 46: the vendor's re-encode step */
            bad++;
        if (i % GOP1_SEG < GOP1_SEG / 2)
            continue;                   /* settling after the scene cut */
        sum += bits;
        again += k;
        lo = qp < lo ? qp : lo;
        hi = qp > hi ? qp : hi;
        if (i % GOP1_SEG == GOP1_SEG - 1) {
            double rate = sum / (GOP1_SEG - GOP1_SEG / 2) / goal;
            /* the rate may be missed only at a QP bound; VBR may use less
             * (down to the quality level's share) */
            int over = rate > 1.05 && lo < 45;
            int under = rate < (mode == EPRC_MODE_CBR ? 0.95 : 0.45) && hi > 15 &&
                        kbps < 60000;   /* there the picture size limit holds */

            if (over || under || again || hi - lo > 2) {
                fprintf(stderr, "%s GOP 1 mode %u %u kbit/s %u fps part %d: QP %d..%d, "
                        "%.2f x the rate, %d coded again\n", c->name, mode, kbps, fps, i / GOP1_SEG,
                        lo, hi, rate, again);
                bad++;
            }
            sum = 0;
            again = 0;
            lo = 99;
            hi = 0;
        }
    }
    c->close();
    return bad;
}

/* any other GOP: gop1_rc changes nothing */
static int gop1_other(const Gop1Ctl *c)
{
    static unsigned char qps[400];
    EprcParams p;
    int pass, i, bad = 0;

    memset(&p, 0, sizeof(p));
    p.codec = c->codec;
    p.width = 1280;
    p.height = 720;
    p.rc_mode = EPRC_MODE_CBR;
    p.gop = 2;
    p.fps_num = 25;
    p.fps_den = 1;
    p.min_qp = 15;
    p.max_qp = 45;
    p.bitrate = p.max_bitrate = 1000;
    p.frm_qp_step = 3;
    p.gop_qp_step = 15;
    p.static_time = 2;
    p.change_pos = 80;
    p.quality = 4;
    p.init_qp = c->codec ? 35 : -1;
    p.fluct_lvl = 2;
    p.ip_ratio = 1.4;
    for (pass = 0; pass < 2; pass++) {
        p.gop1_rc = (uint32_t)pass;
        if (c->open(&p) != 0)
            return 1;
        for (i = 0; i < 400; i++) {
            int k = 0, qp = c->start((uint32_t)i % 2u);

            while (c->end(gop1_bits(&p, i, qp, i % 2 == 0) / 8u, (uint32_t)i, &qp) == 1 && k++ < 8)
                ;
            if (!pass)
                qps[i] = (unsigned char)qp;
            else if (qps[i] != qp)
                bad++;
        }
        c->close();
    }
    if (bad)
        fprintf(stderr, "%s GOP 2: %d pictures changed\n", c->name, bad);
    return bad;
}

static int gop1_check(const Gop1Ctl *c)
{
    static const uint32_t kbps[] = { 1000, 4000, 20000, 60000 };
    int bad = gop1_other(c);
    unsigned m, k;

    for (m = EPRC_MODE_CBR; m <= EPRC_MODE_SMART; m++) {
        for (k = 0; k < 4; k++)
            bad += gop1_scene(c, m, kbps[k], 25);
        bad += gop1_scene(c, m, 1000, 1);
    }
    printf("%s: GOP 1 rate check %s\n", c->name, bad ? "FAILED" : "ok");
    return bad;
}
