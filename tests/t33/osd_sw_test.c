/*
 * T33 software OSD (#675): src/t32/openimp_t33_osd_sw.c against vendor
 * libimp 2.0.2.1 (tools/t33_osd_oracle.py vectors): every case is drawn with
 * the same frame, region and group attribute, the return code and the
 * FNV-1a hash of frame + attributes must equal the vendor's.
 *
 * Beyond vendor (O-21, O-22): a picture case whose vendor read leaves the
 * picture (scale > 1; the test computes that on its own) or whose NV12
 * half pair is past the line is not compared with the vendor hash (the
 * vendor result depends on bytes past the picture).  Those cases must keep
 * the vendor return code, must not depend on any byte past the picture and
 * must not change a frame byte outside the drawn rectangle.  Guard-page
 * cases then put the picture and the frame right in front of an
 * inaccessible page (the old code faults there).
 *
 * Beyond vendor (#2447): a cover of which one column or row is left is not
 * drawn by the vendor (checked: the vendor hash is the one of the untouched
 * frame) and is drawn by ours when it is in the frame.
 *
 *   osd_sw_test VECTORS
 */
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <unistd.h>

#include "t32/openimp_t33_osd_sw.h"

static uint32_t xs(uint32_t s)
{
    s ^= s << 13;
    s ^= s >> 17;
    s ^= s << 5;
    return s;
}

static void fill(uint8_t *p, uint32_t seed, size_t n, unsigned zero_share)
{
    uint32_t s = seed ? seed : 1u;

    for (size_t i = 0; i < n; i++) {
        s = xs(s);
        p[i] = (zero_share && ((s >> 8) & 0xffu) < zero_share) ? 0 : (uint8_t)s;
    }
}

static uint32_t fnv(uint32_t h, const void *d, size_t n)
{
    const uint8_t *b = d;

    for (size_t i = 0; i < n; i++)
        h = (h ^ b[i]) * 0x01000193u;
    return h;
}

/* the vendor attribute bytes the oracle hashes (0x20 of the region: no data pointer, 0x24 of the group) */
static uint32_t hash_attrs(uint32_t h, const T33OsdRgn *r, const T33OsdGrp *g)
{
    int32_t rw[8] = { r->type, r->x0, r->y0, r->x1, r->y1, r->line[0], r->line[1], r->fmt };

    h = fnv(h, rw, sizeof(rw));
    return fnv(h, g, sizeof(*g));
}

static int32_t mn(int32_t a, int32_t b) { return a < b ? a : b; }
static int32_t mx(int32_t a, int32_t b) { return a > b ? a : b; }

/* the vendor picture rectangle, worked out here without the library code */
static void vrect(int w, int h, const T33OsdRgn *r, const T33OsdGrp *g, int32_t *X0,
                  int32_t *Y0, int32_t *X1, int32_t *Y1)
{
    float sx = g->scalex == 0.0f ? 1.0f : g->scalex, sy = g->scaley == 0.0f ? 1.0f : g->scaley;
    int32_t a = (int32_t)((float)r->x1 * sx), b = (int32_t)((float)r->x0 * sx);
    int32_t c = (int32_t)((float)r->y0 * sy), d = (int32_t)((float)r->y1 * sy);

    *X0 = mn(mx(mn(a, b) + g->offx, 0), w - 1);
    *X1 = mn(mx(mx(a, b) + g->offx, 0), w - 1);
    *Y0 = mn(mx(mn(c, d) + g->offy, 0), h - 1);
    *Y1 = mn(mx(mx(c, d) + g->offy, 0), h - 1);
}

static int rgb_bpp(int fmt) { return fmt >= 14 && fmt <= 17 ? 4 : 2; }

/* bytes of the picture the application gave (unscaled rectangle) */
static size_t pic_bytes(const T33OsdRgn *r)
{
    size_t pw = (size_t)(mx(r->x0, r->x1) - mn(r->x0, r->x1) + 1);
    size_t ph = (size_t)(mx(r->y0, r->y1) - mn(r->y0, r->y1) + 1);

    return r->fmt == 10 ? pw * ph + pw * (ph / 2) : pw * ph * (size_t)rgb_bpp(r->fmt);
}

/* 1: the vendor draw of this picture case reads past the picture or writes
 * a chroma byte past the line (O-21 / O-22), so it is a beyond-vendor case */
static int beyond_vendor(int w, int h, const T33OsdRgn *r, const T33OsdGrp *g)
{
    int64_t pw = mx(r->x0, r->x1) - mn(r->x0, r->x1) + 1, ph = mx(r->y0, r->y1) - mn(r->y0, r->y1) + 1;
    int64_t cols, rows;
    int32_t X0, Y0, X1, Y1;
    int alpha = g->alpha_en > 0;

    if (r->fmt == 10 && (r->x1 <= r->x0 || r->y1 <= r->y0))
        return 0;
    vrect(w, h, r, g, &X0, &Y0, &X1, &Y1);
    if (X0 == X1 || Y0 == Y1 || (alpha && (uint8_t)g->fg_alpha == 0))
        return 0;
    cols = X1 - X0 + 1;
    rows = Y1 - Y0 + 1;
    if (r->fmt != 10)
        return rows * cols > pw * ph;
    if ((rows - 1) * pw + cols > pw * ph)
        return 1;
    if (rows / 2 < 1)
        return 0;
    if ((rows / 2 - 1) * pw + cols + (alpha && (cols & 1)) > pw * (ph / 2))
        return 1;
    return alpha && (cols & 1) && X1 + 1 >= ((w + 15) & ~15);
}

/* no frame byte outside the luma rectangle and its chroma rows changed */
static int outside_same(const uint8_t *a, const uint8_t *b, int w, int h, int32_t X0, int32_t Y0,
                        int32_t X1, int32_t Y1)
{
    int32_t stride = (w + 15) & ~15, ah = (h + 15) & ~15, y, x;

    for (y = 0; y < ah * 3 / 2; y++) {
        int luma = y < ah;
        int32_t ly = luma ? y : (y - ah);
        int in_rows = luma ? (ly >= Y0 && ly <= Y1) : (ly >= Y0 / 2 && ly <= Y1 / 2);
        int32_t hi = luma ? X1 : mn(X1 + 1, stride - 1);

        for (x = 0; x < stride; x++)
            if (a[y * stride + x] != b[y * stride + x] && !(in_rows && x >= X0 && x <= hi))
                return 0;
    }
    return 1;
}

/* memory of n bytes that ends right in front of an inaccessible page */
static uint8_t *guarded(size_t n)
{
    size_t pg = (size_t)sysconf(_SC_PAGESIZE), len = (n + pg - 1) / pg * pg;
    uint8_t *m = mmap(NULL, len + pg, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);

    if (m == MAP_FAILED || mprotect(m + len, pg, PROT_NONE) != 0) {
        perror("guard page");
        exit(2);
    }
    return m + len - n;
}

/* O-21 / O-22 cases at a guard page; a fault ends the test */
static int guard_cases(void)
{
    static const struct { int w, h, x0, y0, x1, y1, fmt, aen, fa; float sx, sy; } c[] = {
        { 64, 64, 0, 0, 31, 31, 14, 0, 0, 1.5f, 1.5f },        /* review ov.c case 2 */
        { 64, 64, 0, 0, 31, 31, 19, 0, 0, 2.0f, 1.0f },
        { 64, 64, 0, 0, 15, 15, 17, 1, 128, 1.0f, 3.0f },
        { 1280, 720, 1201, 640, 1279, 719, 10, 1, 128, 1.0f, 1.0f },   /* review ov.c case 1 */
        { 1280, 720, 1201, 641, 1279, 719, 10, 1, 128, 1.0f, 1.0f },
        { 320, 240, 2, 2, 41, 41, 10, 0, 0, 2.5f, 2.0f },
        { 320, 240, 2, 2, 42, 41, 10, 1, 77, 2.0f, 2.0f },
    };
    unsigned i, changed = 0;

    for (i = 0; i < sizeof(c) / sizeof(c[0]); i++) {
        T33OsdFrame fr;
        T33OsdRgn r;
        T33OsdGrp g;
        size_t fsize = (size_t)((c[i].w + 15) & ~15) * (size_t)((c[i].h + 15) & ~15) * 3u / 2u;
        uint8_t *frame = guarded(fsize), *pic;
        uint32_t h0;

        memset(&r, 0, sizeof(r));
        r.x0 = c[i].x0; r.y0 = c[i].y0; r.x1 = c[i].x1; r.y1 = c[i].y1; r.fmt = c[i].fmt;
        /* the picture as an application holds it: the unscaled rectangle */
        pic = guarded(pic_bytes(&r));
        fill(pic, 0x1234u + i, pic_bytes(&r), 0);
        fill(frame, 0x4321u + i, fsize, 0);
        r.data = pic;
        memset(&g, 0, sizeof(g));
        g.show = 1; g.scalex = c[i].sx; g.scaley = c[i].sy; g.alpha_en = c[i].aen; g.fg_alpha = c[i].fa;
        fr.width = c[i].w; fr.height = c[i].h; fr.virt = frame;
        h0 = fnv(0x811c9dc5u, frame, fsize);
        if (t33_osd_draw_pic(&fr, &r, &g) != 0) {
            fprintf(stderr, "guard case %u: rc != 0\n", i);
            return 1;
        }
        changed += fnv(0x811c9dc5u, frame, fsize) != h0;
    }
    if (changed != i) {
        fprintf(stderr, "guard cases: only %u of %u drew\n", changed, i);
        return 1;
    }
    printf("t33 osd sw: %u guard-page cases clean\n", i);
    return 0;
}

int main(int argc, char **argv)
{
    static uint8_t frame[1 << 20], pic[0x40000], before[1 << 20], first[1 << 20];
    char line[512], kind;
    unsigned n = 0, bad = 0, drawn = 0, bv = 0;
    FILE *f;

    if (argc != 2 || !(f = fopen(argv[1], "r"))) {
        fprintf(stderr, "usage: %s VECTORS\n", argv[0]);
        return 2;
    }
    _Static_assert(sizeof(T33OsdGrp) == 0x24, "group attribute view");
    while (fgets(line, sizeof(line), f)) {
        int w, h, x0, y0, x1, y1, fmt, offx, offy, aen, fa, rc;
        unsigned sx, sy, colour, fseed, dseed, vrc, vh;
        T33OsdFrame fr;
        T33OsdRgn r;
        T33OsdGrp g;
        size_t size;
        uint32_t hh;

        if (line[0] == '#')
            continue;
        if (sscanf(line, "%c %d %d %d %d %d %d %d %d %d %x %x %d %d %x %x %x %x %x", &kind, &w, &h, &x0, &y0, &x1,
                   &y1, &fmt, &offx, &offy, &sx, &sy, &aen, &fa, &colour, &fseed, &dseed, &vrc, &vh) != 19) {
            fprintf(stderr, "bad line: %s", line);
            return 2;
        }
        size = (size_t)((w + 15) & ~15) * (size_t)((h + 15) & ~15) * 3u / 2u;
        fill(frame, fseed, size, 0);
        fill(pic, dseed, sizeof(pic), kind == 'B' ? 64u : 0u);
        fr.width = w;
        fr.height = h;
        fr.virt = frame;
        memset(&r, 0, sizeof(r));
        r.x0 = x0; r.y0 = y0; r.x1 = x1; r.y1 = y1; r.fmt = fmt;
        r.data = pic;
        memset(&g, 0, sizeof(g));
        g.show = 1; g.offx = offx; g.offy = offy;
        memcpy(&g.scalex, &sx, 4);
        memcpy(&g.scaley, &sy, 4);
        g.alpha_en = aen; g.fg_alpha = fa;
        hh = fnv(0x811c9dc5u, frame, size);
        if (kind == 'P' && beyond_vendor(w, h, &r, &g)) {
            int32_t X0, Y0, X1, Y1;
            int rc2, ok;

            vrect(w, h, &r, &g, &X0, &Y0, &X1, &Y1);
            memcpy(before, frame, size);
            rc = t33_osd_draw_pic(&fr, &r, &g);
            memcpy(first, frame, size);
            /* again with other bytes past the picture: same frame */
            memcpy(frame, before, size);
            fill(pic + pic_bytes(&r), ~dseed, sizeof(pic) - pic_bytes(&r), 0);
            memcpy(&g.scalex, &sx, 4);
            memcpy(&g.scaley, &sy, 4);
            rc2 = t33_osd_draw_pic(&fr, &r, &g);
            ok = (unsigned)rc == vrc && rc2 == rc && !memcmp(first, frame, size) &&
                 outside_same(before, frame, w, h, X0, Y0, X1, Y1);
            n++;
            bv++;
            drawn += memcmp(before, frame, size) != 0;
            if (!ok && bad++ < 10)
                fprintf(stderr, "BEYOND-VENDOR FAIL %s  -> rc %08x\n", strtok(line, "\n"), (unsigned)rc);
            continue;
        }
        if (kind == 'C') {
            int32_t X0, Y0, X1, Y1, a = (int32_t)((float)x0 * (g.scalex == 0.0f ? 1.0f : g.scalex)) + offx;
            int32_t b = (int32_t)((float)x1 * (g.scalex == 0.0f ? 1.0f : g.scalex)) + offx;
            int32_t c = (int32_t)((float)y0 * (g.scaley == 0.0f ? 1.0f : g.scaley)) + offy;
            int32_t d = (int32_t)((float)y1 * (g.scaley == 0.0f ? 1.0f : g.scaley)) + offy;

            vrect(w, h, &r, &g, &X0, &Y0, &X1, &Y1);
            if (X0 == X1 || Y0 == Y1) {
                int visible = mx(a, b) >= 0 && mn(a, b) < w && mx(c, d) >= 0 && mn(c, d) < h &&
                              !(aen > 0 && !(uint8_t)fa);
                int ok;

                memcpy(before, frame, size);
                t33_osd_draw_cover(&fr, &r, &g, colour);
                ok = hash_attrs(hh, &r, &g) == vh && (memcmp(before, frame, size) != 0) == visible &&
                     outside_same(before, frame, w, h, X0 & ~1, Y0, X1, Y1);
                n++;
                bv += (unsigned)visible;
                drawn += (unsigned)visible;
                if (!ok && bad++ < 10)
                    fprintf(stderr, "COVER FAIL %s\n", strtok(line, "\n"));
                continue;
            }
        }
        if (kind == 'P')
            rc = t33_osd_draw_pic(&fr, &r, &g);
        else if (kind == 'C')
            rc = (t33_osd_draw_cover(&fr, &r, &g, colour), 0);
        else
            rc = (t33_osd_draw_bitmap(&fr, &r, &g), 0);
        drawn += fnv(0x811c9dc5u, frame, size) != hh;
        hh = fnv(0x811c9dc5u, frame, size);
        /* the oracle's region word 8 is the data pointer or the cover colour: hash it as the vendor saw it */
        hh = hash_attrs(hh, &r, &g);
        n++;
        if ((unsigned)rc != vrc || hh != vh) {
            if (bad++ < 10)
                fprintf(stderr, "MISMATCH %s  -> rc %08x hash %08x\n", strtok(line, "\n"), (unsigned)rc, hh);
        }
    }
    fclose(f);
    printf("t33 osd sw: %u cases (%u changed the frame, %u beyond vendor O-21/O-22/#2447), %u mismatches\n", n,
           drawn, bv, bad);
    /* the vector file has 2000 cases, 97 of them beyond vendor */
    if (n < 2000 || n - bv < 1900) {
        fprintf(stderr, "too few vendor-compared cases (%u of %u)\n", n - bv, n);
        return 1;
    }
    return guard_cases() || bad ? 1 : 0;
}
