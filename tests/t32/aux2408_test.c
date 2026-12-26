/*
 * #2408 (E3-36): the H.265 per-unit tables reach the engine.  The controller
 * (eprc_t33_h265) fills its tables in its own arena; h265_encode copies them
 * with t32_hera_h265_work_fill into the one analysis work buffer at the
 * vendor's offsets (vendor 2.2.0 / 2.0.2.1 H265E_T32V_SliceInit reads the
 * addresses from the slice block, s+0x2e0 base).  Vendor evidence: QEMU
 * 640x368 with the buffer dump (audit issue2408 cmpbuf.py; qazv / roizv /
 * gdrzv): offsets from 0x9000c 0x90024 0x5a00, 0x90028 0x6900, 0x90050
 * 0x6d00, 0x90018 0x6d00 (still map: 0x7c00), 0x9002c 0x7c00 (still map:
 * 0x8b00); SetChnMapRoi byte 0x2a -> 0x90028 entry 0x2a2a2a2a; GDR row
 * entries 0, 0x33333300, 0x333, 0.  Built for T32 (revision 6) and T33
 * (tests/t33, revision 7).
 *
 * #2506 (E3-40): only the tables the controller wrote for the picture are
 * copied.  The engine leaves a picture's analysis output at 0x90018 and the
 * next P picture reads it at 0x90034; export() plays that engine and checks
 * that the output survives, and that nothing the controller wrote is missed.
 * 0x90034 is the vendor's s+0x2b0 (VPI_set_sliceinfo 0x1a8bd0..0x1a8bfc of
 * libimp 2.2.0: s+0x2f4, or 0).
 */
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "t32/openimp_t32_rc.h"
#include "t32/openimp_t32_rc33.h"
#include "t32/openimp_t32_hera_h265.h"
#ifdef PLATFORM_T33
#include "t32/openimp_t33_hera_h265.h"
#endif

static int fails;
#define CHECK(c, ...) do { if (!(c)) { fails++; printf("FAIL %s:%d ", __FILE__, __LINE__); printf(__VA_ARGS__); printf("\n"); } } while (0)

#define W 640u
#define H 368u
#define PA 0x07f00000u

static uint8_t work[0x10000];

static uint32_t rd32(const uint8_t *b)
{
    return (uint32_t)b[0] | (uint32_t)b[1] << 8 | (uint32_t)b[2] << 16 | (uint32_t)b[3] << 24;
}

static unsigned nonzero(const uint8_t *b, uint32_t n)
{
    unsigned k = 0;

    while (n--)
        k += *b++ != 0;
    return k;
}

/* EMC 0x90034 of the picture's list, ~0 when the list has none */
static uint32_t list_prev(const T32HeraH265Pic *p)
{
    static uint32_t list[2u * T32_HERA5_LIST_MAX_PAIRS];
    size_t n, i;
#ifdef PLATFORM_T33
    T33HeraH265Pic t;

    memset(&t, 0, sizeof(t));
    t.pic = *p;
    n = t33_hera_h265_list(&t, list);
#else
    n = t32_hera_h265_list(p, list);
#endif
    CHECK(n != 0, "no list");
    for (i = 0; i < n; i++)
        if (list[2 * i + 1] == t32_hera_cmd(0x90034u, list[2 * i], 0))
            return list[2 * i];
    return ~0u;
}

#define UNITS 240u
static uint8_t arena[0x10000];
static uint32_t arena_n, since_idr;

static void channel_start(void)
{
    memset(work, 0, sizeof(work));
    arena_n = 0;
}

/* the picture's export; checks the copy against the arena and plays the engine, returns the span */
static uint32_t export(T32Rc *rc, T32HeraH265Pic *p, int idr, const char *what)
{
    static const uint8_t per[4] = { 0x10, 4, 0x10, 0x10 };
    static uint8_t was[sizeof(work)], mine[sizeof(work)];
    const uint8_t *tab = NULL, *sl;
    uint32_t off[T65_TABLES], wrote = 0, span = t32_rc_h265_tables(rc, &tab, off, &wrote), n = 0, from, i, k, prev;

    since_idr = idr ? 0 : since_idr + 1;
    memcpy(was, work, sizeof(work));
    memset(mine, 0, sizeof(mine));
    memset(p, 0, sizeof(*p));
    p->width = W;
    p->height = H;
    p->qp = 30;
    p->p_frame = !idr;
    p->after_p = since_idr >= 2;
    from = t32_hera_h265_work_fill(p, PA, work, t32_hera_h265_work_size(W, H), tab, off, span, wrote, &n);
    CHECK(span && tab && span <= sizeof(work), "%s: no controller tables (span %u)", what, span);
    if (!span || !tab)
        return 0;
    CHECK(!(wrote >> T65_TAB_AIM), "%s: the engine's area marked as written (%#x)", what, wrote);
    CHECK(wrote ? n != 0 && from + n <= span : n == 0, "%s: wrote %#x, copied %u from %#x", what, wrote, n, from);
    for (i = 0; i < 4; i++)
        if (wrote >> i & 1u) {
            memset(mine + off[i], 1, per[i] * UNITS);
            CHECK(memcmp(work + off[i], tab + off[i], per[i] * UNITS) == 0, "%s: table %u != the controller's", what, i);
            CHECK(off[i] >= from && off[i] + per[i] * UNITS <= from + n, "%s: table %u outside the write-back", what, i);
        }
    for (i = k = 0; i < sizeof(work); i++)
        k += !mine[i] && work[i] != was[i];
    CHECK(k == 0, "%s: %u bytes of the engine's area overwritten", what, k);
    if (arena_n == span) {              /* a table the controller changed and the mask does not name */
        for (i = k = 0; i < span; i++)
            k += !mine[i] && tab[i] != arena[i];
        CHECK(k == 0, "%s: wrote %#x, %u other bytes changed by the controller", what, wrote, k);
    }
    memcpy(arena, tab, span);
    arena_n = span;
    CHECK(p->aux[T32_HERA5_CPS] == PA, "%s: CPS %#x", what, p->aux[T32_HERA5_CPS]);
    CHECK(p->aux[T32_HERA5_A24] == PA + 0x5a00u && p->aux[T32_HERA5_QPT] == PA + 0x6900u &&
          p->aux[T32_HERA5_AI] == PA + 0x6d00u, "%s: 0x90024 %#x 0x90028 %#x 0x90050 %#x (vendor +0x5a00 / 0x6900 / 0x6d00)",
          what, p->aux[T32_HERA5_A24] - PA, p->aux[T32_HERA5_QPT] - PA, p->aux[T32_HERA5_AI] - PA);
    sl = t32_rc65_slice(rc->t65);
    prev = rd32(sl + 0x2b0) ? rd32(sl + 0x2b0) - rd32(sl + 0x2e0) + PA : 0u;
    CHECK((idr && list_prev(p) == ~0u) || list_prev(p) == prev, "%s: picture %u after the IDR: 0x90034 %#x (vendor s+0x2b0: %#x)",
          what, since_idr, list_prev(p), prev);
    memset(work + (p->ai_m - PA), (int)(0x80u + since_idr), 16u * UNITS);        /* the engine's output */
    return span;
}

int main(void)
{
    static uint8_t map[40 * 23], qmap[40 * 23 * 4];
    IMPEncoderAttrRcMode m;
    T32HeraH265Pic p;
    T32Rc rc;
    uint32_t st[64] = { 0 };

    /* the layout without a controller: the vendor's offsets, 0x90018 = 0x90050 */
    memset(&p, 0, sizeof(p));
    p.width = W;
    p.height = H;
    {
        uint32_t n = 1, from = t32_hera_h265_work_fill(&p, PA, work, sizeof(work), NULL, NULL, 0, 0, &n);

        CHECK(from == 0 && n == 0, "no controller: copied %u", n);
        CHECK(p.aux[T32_HERA5_A24] == PA + 0x5a00u && p.aux[T32_HERA5_QPT] == PA + 0x6900u &&
              p.aux[T32_HERA5_AI] == PA + 0x6d00u && p.ai_m == PA + 0x6d00u && p.aux[T32_HERA5_A2C] == PA + 0x7c00u,
              "no controller: layout %#x %#x %#x %#x %#x", p.aux[1] - PA, p.aux[2] - PA, p.aux[3] - PA, p.ai_m - PA,
              p.aux[4] - PA);
        CHECK(t32_hera_h265_work_size(W, H) >= 0x8b00u + 0xf00u, "work size %#x < 0x9a00",
              t32_hera_h265_work_size(W, H));
    }

    memset(&m, 0, sizeof(m));
    memset(&rc, 0, sizeof(rc));
    channel_start();
    m.rcMode = IMP_ENC_RC_MODE_CBR;
    t32_rc_default_attr(&m, PT_H265, 15, 1000);
    CHECK(t32_rc_init(&rc, &m, W, H, 0, 30, 15, 1, 1) == 0 && rc.on, "H.265 rc init");
    if (!rc.on)
        goto out;
    {
        const uint8_t *tab;
        uint32_t off[T65_TABLES], wrote;

        CHECK(t32_rc_h265_tables(&rc, &tab, off, &wrote) == 0 && !tab, "tables before the first picture");
    }
    /* SetChnMapRoi: left half 0x2a (the QEMU case maproi), as the encoder before the picture */
    for (unsigned r = 0; r < 23; r++)
        memset(map + r * 40, 0x2a, 20);
    for (unsigned i = 0; i < 6; i++) {
        uint32_t span;

        if (i == 1)
            t32_rc_map_roi(&rc, map, sizeof(map));
        (void)t32_rc_start(&rc, i == 0, i);
        span = export(&rc, &p, i == 0, "maproi");
        if (i >= 3 && span) {   /* the vendor's from its third picture on (ref >= 2) */
            CHECK(rd32(work + 0x6900u) == 0x2a2a2a2au, "picture %u: ROI QP entry 0 %#x (vendor 0x2a2a2a2a)", i,
                  rd32(work + 0x6900u));
            CHECK(nonzero(work + 0x6900u, 240u * 4u) == 480u, "picture %u: ROI QP non-zero bytes %u (vendor 480)", i,
                  nonzero(work + 0x6900u, 240u * 4u));
        }
        t32_rc_end(&rc, i == 0 ? 20000u : 3000u, st, 48);
    }
    t32_rc_free(&rc);

    /* SetChnQpgAI with the still map: the AI table, and 0x90018 / 0x9002c a table further */
    memset(&rc, 0, sizeof(rc));
    channel_start();
    CHECK(t32_rc_init(&rc, &m, W, H, 0, 30, 15, 1, 1) == 0 && rc.on, "H.265 rc init (QpgAI)");
    if (!rc.on)
        goto out;
    for (unsigned i = 0; i < sizeof(qmap); i++)
        qmap[i] = (uint8_t)((i % 40u) < 20u ? 1u : 2u);
    t32_rc_qpgai(&rc, 1, qmap, sizeof(qmap), W, H, 1, 3);
    for (unsigned i = 0; i < 3; i++) {
        uint32_t span;

        (void)t32_rc_start(&rc, i == 0, i);
        span = export(&rc, &p, i == 0, "qpgai");
        if (span && rc.t65 && t32_rc65_slice(rc.t65)[0x2ad]) {
            CHECK(p.ai_m == PA + 0x7c00u && p.aux[T32_HERA5_A2C] == PA + 0x8b00u,
                  "picture %u still map: 0x90018 %#x 0x9002c %#x (vendor +0x7c00 / 0x8b00)", i, p.ai_m - PA,
                  p.aux[T32_HERA5_A2C] - PA);
            CHECK(nonzero(work + 0x6d00u, 240u * 16u) != 0, "picture %u: AI table empty", i);
        }
        t32_rc_end(&rc, i == 0 ? 20000u : 3000u, st, 48);
    }
    t32_rc_free(&rc);

    /* the map again for pictures 0..3 and 6, none for the others, an IDR at 5: 0x90018 / 0x90034
     * follow the picture's own layout, and the engine's output stays where it is */
    memset(&rc, 0, sizeof(rc));
    channel_start();
    CHECK(t32_rc_init(&rc, &m, W, H, 0, 30, 15, 1, 1) == 0 && rc.on, "H.265 rc init (QpgAI P)");
    if (!rc.on)
        goto out;
    {
        unsigned still_p = 0;

        for (unsigned i = 0; i < 9; i++) {
            if (i < 4 || i == 6)
                t32_rc_qpgai(&rc, 1, qmap, sizeof(qmap), W, H, 1, 3);
            t32_rc_motion(&rc, i >= 7, 2);
            (void)t32_rc_start(&rc, i == 0 || i == 5, i);
            if (export(&rc, &p, i == 0 || i == 5, "qpgai P") && t32_rc65_slice(rc.t65)[0x2ad]) {
                still_p += p.p_frame && list_prev(&p) == PA + 0x7c00u;
                CHECK(p.ai_m == PA + 0x7c00u, "picture %u still map: 0x90018 %#x", i, p.ai_m - PA);
            }
            t32_rc_end(&rc, i == 0 || i == 5 ? 20000u : 3000u, st, 48);
        }
        CHECK(still_p != 0, "no P picture with the still map and 0x90034");
    }
    t32_rc_free(&rc);

    /* SetMotionQuality {1, 2} (latched at the IDR): the motion search table of every P picture,
     * vendor QEMU mqzv: revision 6 entries 0x8040042 (units 0..2) / 0x8040040, 0x2010, 0x7c000000, 0;
     * revision 7 two bytes a unit, 0x49 0x00 */
    memset(&rc, 0, sizeof(rc));
    channel_start();
    CHECK(t32_rc_init(&rc, &m, W, H, 0, 30, 15, 1, 1) == 0 && rc.on, "H.265 rc init (MotionQuality)");
    if (!rc.on)
        goto out;
    for (unsigned i = 0; i < 3; i++) {
        uint32_t span;

        t32_rc_motion(&rc, 1, 2);
        (void)t32_rc_start(&rc, i == 0, i);
        span = export(&rc, &p, i == 0, "motion");
        CHECK(p.aux[T32_HERA5_A2C] == PA + 0x7c00u, "picture %u: 0x9002c %#x (vendor +0x7c00)", i,
              p.aux[T32_HERA5_A2C] - PA);
        if (span && i) {
#ifdef PLATFORM_T33
            CHECK(work[0x7c00] == 0x49 && work[0x7c01] == 0 && work[0x7c00 + 2 * 239] == 0x49,
                  "picture %u: motion entry %02x %02x (vendor 49 00)", i, work[0x7c00], work[0x7c01]);
#else
            CHECK(rd32(work + 0x7c00u) == 0x8040042u && rd32(work + 0x7c04u) == 0x2010u &&
                  rd32(work + 0x7c08u) == 0x7c000000u && rd32(work + 0x7c0cu) == 0 &&
                  rd32(work + 0x7c00u + 3u * 16u) == 0x8040040u,
                  "picture %u: motion entries %#x %#x %#x / %#x (vendor 0x8040042 0x2010 0x7c000000 / 0x8040040)", i,
                  rd32(work + 0x7c00u), rd32(work + 0x7c04u), rd32(work + 0x7c08u), rd32(work + 0x7c30u));
#endif
        }
        t32_rc_end(&rc, i == 0 ? 20000u : 3000u, st, 48);
    }
    t32_rc_free(&rc);

    /* GDR (SetGDRCfg 1, 30, 5 + RequestGDR): the refresh rows' intra entries */
    memset(&rc, 0, sizeof(rc));
    channel_start();
    CHECK(t32_rc_init(&rc, &m, W, H, 0, 30, 15, 1, 1) == 0 && rc.on, "H.265 rc init (GDR)");
    if (!rc.on)
        goto out;
    {
        unsigned rows = 0;

        for (unsigned i = 0; i < 8; i++) {
            uint32_t span;

            t32_rc_gdr(&rc, 1, i == 2, 1, 5, 5, 30);
            (void)t32_rc_start(&rc, i == 0, i);
            span = export(&rc, &p, i == 0, "gdr");
            for (uint32_t u = 0; span && u < 240u; u++)
                if (rd32(work + 0x5a00u + u * 16u + 4u) == 0x33333300u) {
                    CHECK(rd32(work + 0x5a00u + u * 16u) == 0 && rd32(work + 0x5a00u + u * 16u + 8u) == 0x333u &&
                          rd32(work + 0x5a00u + u * 16u + 12u) == 0, "picture %u: GDR entry %u", i, u);
                    rows++;
                }
            t32_rc_end(&rc, i == 0 ? 20000u : 3000u, st, 48);
        }
        CHECK(rows != 0, "GDR: no intra row entry reached the work buffer");
    }
    t32_rc_free(&rc);
out:
    printf("aux2408 (%s): %s\n",
#ifdef PLATFORM_T33
           "T33",
#else
           "T32",
#endif
           fails ? "FAIL" : "ok");
    return fails != 0;
}
