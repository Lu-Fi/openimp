/*
 * OpenIMP OSD: a cover drawn by the CPU while the IPU cannot do it (#2452);
 * header-only, shared by openimp_t31_services.c (T10 / T20 / T21 / T30 / T31)
 * and openimp_t23_osd.c (T23 / T32 / T40 / T41).
 *
 * A cover is a privacy mask: a failed open of /dev/ipu or a failed IPU job
 * must not show what is behind it.  Same rectangle, colour word (A,Y,U,V) and
 * chroma pairs as the IPU job.
 */
#ifndef OPENIMP_OSD_COVER_CPU_H
#define OPENIMP_OSD_COVER_CPU_H

#include <stdint.h>
#include <string.h>

#include "openimp_osd_clip.h"

/* alpha of the fallback: the one of the IPU colour word (scaled by
 * fgAlhpa + 1 with gAlphaEn).  Where the IPU multiplies by fgAlhpa once more
 * the fallback covers a little more, never less. */
static inline uint32_t osd_cover_alpha(uint32_t word, int global, uint32_t fg)
{
    uint32_t a = word >> 24;

    if (global) {
        a = ((fg & 0xffu) + 1u) * a >> 8;
        a = a > 255u ? 255u : a;
    }
    return a;
}

static inline uint8_t osd_cover_mix(uint32_t old, uint32_t c, uint32_t a)
{
    return (uint8_t)((old * (255u - a) + c * a + 127u) / 255u);
}

/* b: inside the picture (osd_clip_box); lines of y and uv are pitch bytes
 * apart, pitch is even */
static inline void osd_cover_fill(uint8_t *y, uint8_t *uv, uint32_t pitch, const struct t23_osd_box *b,
                                  uint32_t word, uint32_t a)
{
    const uint8_t cy = (uint8_t)(word >> 16), cu = (uint8_t)(word >> 8), cv = (uint8_t)word;
    int i, x;

    if (!a)
        return;
    for (i = b->y0; i <= b->y1; i++) {
        uint8_t *p = y + (uint32_t)i * pitch;

        if (a == 255u)
            memset(p + b->x0, cy, (size_t)(b->x1 - b->x0) + 1u);
        else
            for (x = b->x0; x <= b->x1; x++)
                p[x] = osd_cover_mix(p[x], cy, a);
    }
    for (i = b->y0 / 2; i <= b->y1 / 2; i++) {
        uint8_t *p = uv + (uint32_t)i * pitch;

        for (x = b->x0 & ~1; x <= b->x1; x += 2) {
            p[x] = a == 255u ? cu : osd_cover_mix(p[x], cu, a);
            p[x + 1] = a == 255u ? cv : osd_cover_mix(p[x + 1], cv, a);
        }
    }
}

#endif
