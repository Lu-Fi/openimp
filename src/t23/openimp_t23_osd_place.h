/*
 * OpenIMP OSD: where a region is drawn with the group attributes offPos,
 * scalex and scaley (#2441); header-only, shared by T23, T32, T33 (lines),
 * T40 and T41.  Vendor (osd.c.o; vectors: tools/osd_place_oracle.py):
 *
 *   T23 1.3.0   line, rectangle, slash: trunc(p * scale), clamp to the frame,
 *               + offPos, clamp (osd_draw_line 0x180-0x29c)
 *               bitmap: clamp, + offPos, clamp; no scale (osd_update)
 *               cover, picture: at the plain rectangle; offPos only drops a
 *               region of which it leaves one column or row (0xc6c-0xc8c)
 *   T32 2.2.0, T33 2.0.2.1
 *               lines and bitmap as T23
 *               cover, picture: trunc(p * scale) + offPos, clamp
 *               (0xd68-0xe68); one column or row left: not drawn
 *   T40 1.3.1, T41 1.2.5
 *               cover, picture as T32 (T41 0xcac-0xe14), bitmap and slash as
 *               T23; rectangle, four corners: clamp to the right / bottom
 *               edge, then as a cover (T41 0x10e0-0x1200); horizontal /
 *               vertical line: trunc(line.p0 * scale + offPos), the length is
 *               not scaled (T41 0x15f0-0x19d4)
 *
 * Scale 0 is 1.0 (T32 0xd68; "0 is treated as 1" in the SDK header).  offPos
 * 0 with scale 0 or 1 never comes here: that is drawn at the plain rectangle.
 *
 * Better than the vendor: negative coordinates end at the left / top edge
 * (vendor lines: unsigned compare, right / bottom edge), scale 0 is 1.0 for
 * the T23-type lines too (vendor: all points at 0,0).
 */
#ifndef OPENIMP_T23_OSD_PLACE_H
#define OPENIMP_T23_OSD_PLACE_H

#include <stdint.h>
#include <string.h>

struct t23_osd_box {
    int x0, y0, x1, y1;             /* inclusive */
};

/* offPos 0, scale 0 or 1: nothing to do (the case of every known streamer).
 * On the bits, no FPU for every region of every frame; -0.0 takes the long
 * way to the same place. */
static inline int t23_osd_place_plain(const IMPOSDGrpRgnAttr *g)
{
    uint32_t sx, sy;

    memcpy(&sx, &g->scalex, 4);
    memcpy(&sy, &g->scaley, 4);
    return !(g->offPos.x | g->offPos.y) && (!sx || sx == 0x3f800000u) && (!sy || sy == 0x3f800000u);
}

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

/* one coordinate: trunc(v * s) + off, clamped to 0 .. max; `clamp`: also
 * before the offset, as the CPU line drawer */
static inline int t23_osd_coord(int v, float s, int off, int max, int clamp)
{
    int64_t p = t23_osd_mul(v, s, 0);

    if (clamp)
        p = t23_osd_lim(p, 0, max);
    return t23_osd_lim(p + off, 0, max);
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

/* T23: a cover or picture stays at its rectangle */
#if defined(PLATFORM_T23)
#define T23_OSD_PLACE_FIXED(type) ((type) != OSD_REG_BITMAP)
#else
#define T23_OSD_PLACE_FIXED(type) 0
#endif

/*
 * Cover, picture or bitmap of a group attribute that is not plain, frame
 * w x h.  Returns 0 and the box, -1: not drawn.
 */
static inline int t23_osd_place_area(const IMPOSDRgnAttr *a, const IMPOSDGrpRgnAttr *g, int w, int h,
                                     struct t23_osd_box *b)
{
    const int bitmap = a->type == OSD_REG_BITMAP;
    float sx = bitmap ? 1.0f : g->scalex, sy = bitmap ? 1.0f : g->scaley;
    struct t23_osd_box r = { a->rect.p0.x, a->rect.p0.y, a->rect.p1.x, a->rect.p1.y };

    t23_osd_sort(&r);
    /* the smallest coordinates have to be in the frame */
    if (!bitmap && (r.x0 < 0 || r.x0 >= w || r.y0 < 0 || r.y0 >= h))
        return -1;
#if defined(PLATFORM_T23)
    sx = sy = 1.0f;
#endif
    b->x0 = t23_osd_coord(r.x0, sx, g->offPos.x, w - 1, bitmap);
    b->x1 = t23_osd_coord(r.x1, sx, g->offPos.x, w - 1, bitmap);
    b->y0 = t23_osd_coord(r.y0, sy, g->offPos.y, h - 1, bitmap);
    b->y1 = t23_osd_coord(r.y1, sy, g->offPos.y, h - 1, bitmap);
    t23_osd_sort(b);                /* a negative scale mirrors */
    /* a bitmap too: the vendor draws the last column / row with the CPU, the
     * T41 IPU driver would get a width or height of 0 there */
    if (b->x0 == b->x1 || b->y0 == b->y1)
        return -1;
#if defined(PLATFORM_T23)
    if (!bitmap)
        *b = r;
#endif
    return 0;
}

/*
 * Line-type region of a group attribute that is not plain: *b holds the
 * corners / end points of the plain region, on return the drawn ones.
 * Returns -1: not drawn.
 */
static inline int t23_osd_place_line(const IMPOSDRgnAttr *a, const IMPOSDGrpRgnAttr *g, int w, int h,
                                     struct t23_osd_box *b)
{
    int clamp = 1;

#if defined(PLATFORM_T40) || defined(PLATFORM_T41)
    if (a->type == OSD_REG_HORIZONTAL_LINE || a->type == OSD_REG_VERTICAL_LINE) {
        int dx = b->x1 - b->x0, dy = b->y1 - b->y0;
        /* the drawbox unit needs 2 * (width + 1) rows / columns: a line
         * nearer to the bottom / right edge is moved in */
        int64_t need = 2 * ((int64_t)a->data.lineRectData.linewidth + 1);
        int64_t x = t23_osd_mul(b->x0, g->scalex, g->offPos.x);
        int64_t y = t23_osd_mul(b->y0, g->scaley, g->offPos.y);

        if (a->type == OSD_REG_HORIZONTAL_LINE && y + need > h - 1)
            y = h - need;
        if (a->type == OSD_REG_VERTICAL_LINE && x + need > w - 1)
            x = w - need;
        b->x0 = t23_osd_lim(x, -T23_OSD_FAR, T23_OSD_FAR);
        b->y0 = t23_osd_lim(y, -T23_OSD_FAR, T23_OSD_FAR);
        b->x1 = b->x0 + dx;
        b->y1 = b->y0 + dy;
        return 0;
    }
    if (a->type != OSD_REG_SLASH) {
        clamp = 0;
        b->x0 = b->x0 < w ? b->x0 : w - 1;
        b->x1 = b->x1 < w ? b->x1 : w - 1;
        b->y0 = b->y0 < h ? b->y0 : h - 1;
        b->y1 = b->y1 < h ? b->y1 : h - 1;
    }
#endif
    if (b->x0 == b->x1 && b->y0 == b->y1)
        return -1;
    b->x0 = t23_osd_coord(b->x0, g->scalex, g->offPos.x, w - 1, clamp);
    b->x1 = t23_osd_coord(b->x1, g->scalex, g->offPos.x, w - 1, clamp);
    b->y0 = t23_osd_coord(b->y0, g->scaley, g->offPos.y, h - 1, clamp);
    b->y1 = t23_osd_coord(b->y1, g->scaley, g->offPos.y, h - 1, clamp);
    if (a->type != OSD_REG_SLASH)
        t23_osd_sort(b);
    if (!clamp && (b->x0 == b->x1 || b->y0 == b->y1))
        return -1;
    return 0;
}

#endif
