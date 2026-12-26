/*
 * OpenIMP OSD: the visible part of a cover (#2447); header-only, no hardware
 * and no OSD types, shared by every OSD path (T10 / T20 / T21 / T30 / T31:
 * openimp_t31_services.c, T23 / T32 / T40 / T41: openimp_t23_osd.c, T33:
 * openimp_t33_osd_sw.c).
 *
 * A cover is a privacy mask: whatever part of it lies in the frame is drawn.
 * Corners may be swapped or outside.  The vendor (vectors:
 * tools/osd_place_oracle.py ... edge) draws covers over the right / bottom
 * edge as well, but drops those with a corner left of or above the frame
 * (T23, T31, T32, T40, T41), and those of which one column or row is left
 * (T23, T32, T33, T40, T41).
 */
#ifndef OPENIMP_OSD_CLIP_H
#define OPENIMP_OSD_CLIP_H

#include <stdint.h>

struct t23_osd_box {
    int x0, y0, x1, y1;             /* inclusive */
};

#define T23_OSD_FAR 0x100000        /* beyond every frame, no overflow */

static inline int t23_osd_lim(int64_t v, int lo, int hi)
{
    return v < lo ? lo : v > hi ? hi : (int)v;
}

/* trunc(v * s + add), limited to +-T23_OSD_FAR (NaN like the FPU: the maximum) */
static inline int t23_osd_mul(int v, float s, int add)
{
    float f = (float)v * (s == 0.0f ? 1.0f : s) + (float)add;

    if (!(f < (float)T23_OSD_FAR))
        return T23_OSD_FAR;
    return f <= -(float)T23_OSD_FAR ? -T23_OSD_FAR : (int)f;
}

static inline void t23_osd_sort(struct t23_osd_box *b)
{
    int t;

    if (b->x0 > b->x1) {
        t = b->x0;
        b->x0 = b->x1;
        b->x1 = t;
    }
    if (b->y0 > b->y1) {
        t = b->y0;
        b->y0 = b->y1;
        b->y1 = t;
    }
}

/* *b: any two opposite corners; returns 0 and the part inside a frame of
 * w x h, or -1: nothing of it is visible */
static inline int osd_clip_box(struct t23_osd_box *b, int w, int h)
{
    t23_osd_sort(b);
    if (b->x1 < 0 || b->y1 < 0 || b->x0 >= w || b->y0 >= h)
        return -1;
    b->x0 = b->x0 < 0 ? 0 : b->x0;
    b->y0 = b->y0 < 0 ? 0 : b->y0;
    b->x1 = b->x1 >= w ? w - 1 : b->x1;
    b->y1 = b->y1 >= h ? h - 1 : b->y1;
    return 0;
}

/* the same for a cover scaled and moved by the group attributes:
 * trunc(p * scale) + off */
static inline int osd_clip_cover(struct t23_osd_box *b, float sx, float sy, int offx, int offy, int w, int h)
{
    b->x0 = t23_osd_lim((int64_t)t23_osd_mul(b->x0, sx, 0) + offx, -T23_OSD_FAR, T23_OSD_FAR);
    b->x1 = t23_osd_lim((int64_t)t23_osd_mul(b->x1, sx, 0) + offx, -T23_OSD_FAR, T23_OSD_FAR);
    b->y0 = t23_osd_lim((int64_t)t23_osd_mul(b->y0, sy, 0) + offy, -T23_OSD_FAR, T23_OSD_FAR);
    b->y1 = t23_osd_lim((int64_t)t23_osd_mul(b->y1, sy, 0) + offy, -T23_OSD_FAR, T23_OSD_FAR);
    return osd_clip_box(b, w, h);
}

#endif
