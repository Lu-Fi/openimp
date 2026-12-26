#ifndef OPENIMP_EPRC_GOP1_H
#define OPENIMP_EPRC_GOP1_H

/*
 * OpenIMP extra, not OEM (#2445): picture QP with GOP length 1.
 *
 * The OEM controllers of T21, T23 and T30 plan the bits of the P pictures
 * and derive the I QP from the last I picture; when every picture is an IDR
 * nothing moves the QP, whatever the pictures cost.  EprcParams.gop1_rc
 * turns this on, and it only acts in the bit-rate modes on an IDR that
 * follows an IDR in a GOP 1 stream.  After each picture the next QP comes
 * from its size (six QP steps halve it) and the picture budget:
 *
 * CBR         bit rate / frame rate
 * VBR, SMART  between the two rates of the OEM GOP budget (change_pos % of
 *             the maximum, and of that the quality level's share), by the
 *             OEM complexity table: a scene that is cheap at a low QP gets
 *             the lower rate
 *
 * Bits spent over the rate are paid back over static_time (CBR also spends
 * what was saved).  One picture moves the QP by at most gop_qp_step up and
 * frm_qp_step down.
 */

#include <math.h>
#include <string.h>

#include "eprc.h"

static inline void eprc_gop1_init(EprcGop1 *g, const EprcParams *p)
{
    static const uint8_t qual[9] = { 90, 80, 70, 60, 50, 40, 30, 20, 10 };
    double pics;

    memset(g, 0, sizeof(*g));
    if (!p->gop1_rc || p->gop != 1u || p->rc_mode < EPRC_MODE_CBR ||
        p->rc_mode > EPRC_MODE_SMART)
        return;
    pics = (double)p->fps_num / (double)p->fps_den;
    g->cbr = p->rc_mode == EPRC_MODE_CBR;
    if (g->cbr) {
        g->hi = g->lo = p->bitrate * 1000.0 / pics;
    } else {
        g->hi = p->max_bitrate * 1000.0 / pics * p->change_pos / 100.0;
        g->lo = g->hi * qual[p->quality > 8u ? 8u : p->quality] / 100.0;
    }
    if (!(g->hi > 0.0))
        return;
    g->window = pics * (p->static_time ? p->static_time : 1u);
    if (g->window < 4.0)
        g->window = 4.0;
    g->up = p->gop_qp_step ? (int32_t)p->gop_qp_step : 1;
    g->down = p->frm_qp_step ? (int32_t)p->frm_qp_step : 1;
    g->on = 1;
}

/* the QP for this picture: the controller's own (qp) or the one planned
 * from the last picture */
static inline int32_t eprc_gop1_start(const EprcGop1 *g, int idr, int32_t qp,
                                      int32_t min_qp, int32_t max_qp)
{
    if (!g->on || !idr || !g->planned)
        return qp;
    qp = g->next;
    if (qp < min_qp)
        qp = min_qp;
    return qp > max_qp ? max_qp : qp;
}

/* a finished picture: its type, the QP it was coded with, its size in bits
 * (0: nothing was coded) and the size from which the controller has an IDR
 * coded again */
static inline void eprc_gop1_end(EprcGop1 *g, int idr, int32_t qp, uint32_t bits,
                                 uint32_t size_max)
{
    /* the middle row of the OEM complexity table (T23 0xee1d4) */
    static const uint8_t cplx[10] = { 26, 29, 32, 35, 38, 42, 45, 47, 49, 49 };
    double budget, limit, d;
    int32_t step;
    int i = 0;

    if (!g->on)
        return;
    if (!idr) {
        g->planned = 0;
        return;
    }
    limit = 0.5 * g->hi * g->window;
    g->level += (double)bits - g->hi;
    if (g->level > limit)
        g->level = limit;
    else if (g->level < (g->cbr ? -limit : 0.0))
        g->level = g->cbr ? -limit : 0.0;
    if (!bits)
        return;
    while (i < 10 && qp >= cplx[i])
        i++;
    budget = g->lo + (g->hi - g->lo) * i / 10.0 - g->level / g->window;
    if (budget < 0.5 * g->lo)
        budget = 0.5 * g->lo;
    else if (budget > 1.25 * g->hi)
        budget = 1.25 * g->hi;
    /* stay clear of the size limit, or every picture is coded twice */
    if (size_max && budget > 0.85 * size_max)
        budget = 0.85 * size_max;
    d = 6.0 * log((double)bits / budget) / log(2.0);
    /* a QP step is 12 % of the size: stay within half a step and a bit */
    if (d > -0.6 && d < 0.6)
        d = 0.0;
    step = (int32_t)floor(d + 0.5);
    if (step > g->up)
        step = g->up;
    else if (step < -g->down)
        step = -g->down;
    g->next = qp + step;
    g->planned = 1;
}

#endif
