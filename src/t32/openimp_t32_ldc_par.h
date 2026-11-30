/* SPDX-License-Identifier: LGPL-2.1-or-later */
/*
 * T32 offline LDC parameter file check (openimp #978, beyond vendor, approved by the user 2026-11-29).
 *
 * The vendor libimp 2.2.0 reads the 0x444 byte PRJ007 file into a malloc(0x444) buffer and hands buf + 0x10
 * to the kernel without looking at it; the kernel copies 0x448 bytes from there (20 bytes past the chunk) and
 * programs width / height / strides from the block.  Here the file is checked first:
 *   size 1092 (0x444), word0 == 0x444, ident "PRJ007" at +8, block width / height (file +28 / +32) equal to the
 *   job size and non-zero, and the buffer large enough for the kernel copy (16 + 1096 bytes).
 * Pure function, host-tested by tests/t32/ldc_par_test.c.
 */
#ifndef OPENIMP_T32_LDC_PAR_H
#define OPENIMP_T32_LDC_PAR_H

#include <stddef.h>
#include <stdint.h>
#include <string.h>

#define LDC_PAR_FILE 0x444u          /* file size and word 0 */
#define LDC_PAR_HDR 16u              /* file header before the block */
#define LDC_PAR_KCOPY 1096u          /* bytes the kernel copies from the block */
#define LDC_PAR_BUF (LDC_PAR_HDR + LDC_PAR_KCOPY)

enum ldc_par_err {
    LDC_PAR_OK = 0,
    LDC_PAR_SIZE,                    /* file size != 1092 */
    LDC_PAR_BUFSZ,                   /* buffer smaller than 16 + 1096 */
    LDC_PAR_WORD0,                   /* word 0 != 0x444 */
    LDC_PAR_IDENT,                   /* no "PRJ007" */
    LDC_PAR_DIM,                     /* block width / height zero or not the job size */
};

static inline uint32_t ldc_par_u32(const uint8_t *p)
{
    return (uint32_t)p[0] | (uint32_t)p[1] << 8 | (uint32_t)p[2] << 16 | (uint32_t)p[3] << 24;
}

static inline enum ldc_par_err ldc_par_check(const uint8_t *buf, size_t fsize, size_t bufsize, unsigned w,
                                             unsigned h)
{
    if (fsize != LDC_PAR_FILE)
        return LDC_PAR_SIZE;
    if (bufsize < LDC_PAR_BUF)
        return LDC_PAR_BUFSZ;
    if (ldc_par_u32(buf) != LDC_PAR_FILE)
        return LDC_PAR_WORD0;
    if (memcmp(buf + 8, "PRJ007", 6) != 0)
        return LDC_PAR_IDENT;
    /* block +12 / +16 (width / height) = file +28 / +32 */
    if (!w || !h || ldc_par_u32(buf + LDC_PAR_HDR + 12) != w || ldc_par_u32(buf + LDC_PAR_HDR + 16) != h)
        return LDC_PAR_DIM;
    return LDC_PAR_OK;
}

static inline const char *ldc_par_err_str(enum ldc_par_err e)
{
    static const char *const s[] = { "ok", "file size is not 1092", "buffer smaller than 16 + 1096 bytes",
                                     "word 0 is not 0x444", "no PRJ007 ident",
                                     "block width / height zero or not the channel size" };
    return (unsigned)e < sizeof(s) / sizeof(s[0]) ? s[e] : "?";
}

/* ---- row rule (#978, beyond vendor, approved by the user 2026-11-30) ------------------------------------------------------------
 * The T32LQ engine never finishes a job whose source rows leave the input picture; the driver then logs "The LDC module failed in
 * this operation." after 1000 jiffies and the frame is lost.  Exactly the rule of tools/t32/ldc_block_check.py (and of the QEMU
 * model hw/misc/ingenic-ldc.c ldc_pos / ldc_rows_ok): a pixel e rows and d columns from the centre reads source row
 * cy + e * f * zoom >> 41 (Q10), f = 2^40 - k1 * r + k2 * (r * r >> 30), r = (d^2 + e^2) * R2 mod 2^30 (UV plane: half size, 4 * R2).
 * A plane whose lowest source row is < 0 or whose highest is >= h - 1, or LEN_COEF read bursts (bits 4:0, 12:8) of 0 or over 15,
 * never end.  k1 = k2 = 0 with zoom 2048 (1.0) maps the last row onto row h - 1: it hangs (device 2026-11-29, #1046).
 * Block words (file +16): +12 w, +16 h, +28 k1, +32 k2 (9 bits), +36 zoom (12 bits, the y zoom is the one used), +44 R2, +48 LEN_COEF. */
enum ldc_rows_err {
    LDC_ROWS_OK = 0,
    LDC_ROWS_SIZE,                   /* block width / height below 2 or above LDC_ROWS_MAXDIM */
    LDC_ROWS_BURST,                  /* LEN_COEF burst 0 or over 15 */
    LDC_ROWS_Y,                      /* a Y source row outside [0, h - 1) */
    LDC_ROWS_UV,                     /* a UV source row outside [0, h / 2 - 1) */
};
#define LDC_ROWS_MAXDIM 8192u

struct ldc_rows_res {
    int64_t lo, hi;                  /* lowest / highest source row (Q10) of the failing (else the UV) plane */
    unsigned ph;                     /* that plane's height */
};

static inline int64_t ldc_rows_pos(uint64_t e, uint64_t d, uint64_t k1, uint64_t k2, uint64_t zoom, uint64_t norm, int outer,
                                   int64_t c)
{
    const uint64_t m30 = (1ull << 30) - 1, m41 = (1ull << 41) - 1;
    uint64_t r = ((d * d + e * e) * norm) & m30;
    uint64_t f = (1ull << 40) - k1 * r + k2 * ((r * r) >> 30);  /* k1, k2 < 2^9, r < 2^30: 2^39 .. 2^41 */
    uint64_t fz = f * zoom;                                      /* < 2^53 */
    int64_t off = (int64_t)(e * (fz >> 41) + ((e * (fz & m41)) >> 41));   /* e * fz >> 41 without a 128-bit product */

    return outer ? c * 1024 + off : (c - 1) * 1024 - off;
}

/* lowest and highest source row (Q10) of a w x h plane; the extremes lie in the outer rows and columns */
static inline void ldc_rows_plane(int w, int h, uint32_t k1, uint32_t k2, uint32_t zoom, uint64_t norm, int64_t *lo, int64_t *hi)
{
    int cx = w / 2, cy = h / 2, x, y, i, n;
    int xs[4];

    *lo = INT64_MAX;
    *hi = INT64_MIN;
    for (y = 0; y < h; y++) {
        int e = y >= cy ? y - cy : cy - 1 - y, full = y < 4 || y >= h - 4;

        xs[0] = 0; xs[1] = cx - 1; xs[2] = cx; xs[3] = w - 1;
        n = full ? w : 4;
        for (i = 0; i < n; i++) {
            int64_t p;
            int d;

            x = full ? i : xs[i];
            d = x >= cx ? x - cx : cx - 1 - x;
            p = ldc_rows_pos((uint64_t)e, (uint64_t)d, k1, k2, zoom, norm, y >= cy, cy);
            if (p < *lo)
                *lo = p;
            if (p > *hi)
                *hi = p;
        }
    }
}

/* blk = the block (file + 16), at least 52 bytes */
static inline enum ldc_rows_err ldc_rows_check(const uint8_t *blk, struct ldc_rows_res *res)
{
    uint32_t w = ldc_par_u32(blk + 12), h = ldc_par_u32(blk + 16);
    uint32_t k1 = ldc_par_u32(blk + 28) & 0x1ff, k2 = ldc_par_u32(blk + 32) & 0x1ff, zoom = ldc_par_u32(blk + 36) & 0xfff;
    uint32_t r2 = ldc_par_u32(blk + 44), len = ldc_par_u32(blk + 48);
    int plane;

    res->lo = res->hi = 0;
    res->ph = 0;
    if (w < 2 || h < 2 || w > LDC_ROWS_MAXDIM || h > LDC_ROWS_MAXDIM)
        return LDC_ROWS_SIZE;
    if ((len & 0x1f) < 1 || (len & 0x1f) > 15 || ((len >> 8) & 0x1f) < 1 || ((len >> 8) & 0x1f) > 15)
        return LDC_ROWS_BURST;
    for (plane = 0; plane < 2; plane++) {
        int pw = plane ? (int)w / 2 : (int)w, ph = plane ? (int)h / 2 : (int)h;

        ldc_rows_plane(pw, ph, k1, k2, zoom, plane ? (uint64_t)r2 << 2 : r2, &res->lo, &res->hi);
        res->ph = (unsigned)ph;
        if (res->lo < 0 || res->hi >= (int64_t)(ph - 1) * 1024)
            return plane ? LDC_ROWS_UV : LDC_ROWS_Y;
    }
    return LDC_ROWS_OK;
}

static inline const char *ldc_rows_err_str(enum ldc_rows_err e)
{
    static const char *const s[] = { "ok", "block size below 2 or above 8192", "LEN_COEF read burst 0 or over 15",
                                     "Y source rows leave the picture", "UV source rows leave the picture" };
    return (unsigned)e < sizeof(s) / sizeof(s[0]) ? s[e] : "?";
}

#endif
