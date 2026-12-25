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
 */
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "t32/openimp_t32_rc.h"
#include "t32/openimp_t32_rc33.h"
#include "t32/openimp_t32_hera_h265.h"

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

/* the picture's export; checks the copy against the arena, returns the span */
static uint32_t export(T32Rc *rc, T32HeraH265Pic *p, const char *what)
{
    const uint8_t *tab = NULL;
    uint32_t off[T65_TABLES], span = t32_rc_h265_tables(rc, &tab, off), n = 0, from;

    memset(work, 0, sizeof(work));
    memset(p, 0, sizeof(*p));
    p->width = W;
    p->height = H;
    from = t32_hera_h265_work_fill(p, PA, work, t32_hera_h265_work_size(W, H), tab, off, span, &n);
    CHECK(span && tab && n && from + n == span, "%s: no controller tables (span %u copied %u)", what, span, n);
    if (span && tab)
        CHECK(memcmp(work + from, tab + from, span - from) == 0, "%s: work buffer != the controller's tables", what);
    CHECK(p->aux[T32_HERA5_CPS] == PA, "%s: CPS %#x", what, p->aux[T32_HERA5_CPS]);
    CHECK(p->aux[T32_HERA5_A24] == PA + 0x5a00u && p->aux[T32_HERA5_QPT] == PA + 0x6900u &&
          p->aux[T32_HERA5_AI] == PA + 0x6d00u, "%s: 0x90024 %#x 0x90028 %#x 0x90050 %#x (vendor +0x5a00 / 0x6900 / 0x6d00)",
          what, p->aux[T32_HERA5_A24] - PA, p->aux[T32_HERA5_QPT] - PA, p->aux[T32_HERA5_AI] - PA);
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
        uint32_t n = 1, from = t32_hera_h265_work_fill(&p, PA, work, sizeof(work), NULL, NULL, 0, &n);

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
    m.rcMode = IMP_ENC_RC_MODE_CBR;
    t32_rc_default_attr(&m, PT_H265, 15, 1000);
    CHECK(t32_rc_init(&rc, &m, W, H, 0, 30, 15, 1, 1) == 0 && rc.on, "H.265 rc init");
    if (!rc.on)
        goto out;
    {
        const uint8_t *tab;
        uint32_t off[T65_TABLES];

        CHECK(t32_rc_h265_tables(&rc, &tab, off) == 0 && !tab, "tables before the first picture");
    }
    /* SetChnMapRoi: left half 0x2a (the QEMU case maproi), as the encoder before the picture */
    for (unsigned r = 0; r < 23; r++)
        memset(map + r * 40, 0x2a, 20);
    for (unsigned i = 0; i < 6; i++) {
        uint32_t span;

        if (i == 1)
            t32_rc_map_roi(&rc, map, sizeof(map));
        (void)t32_rc_start(&rc, i == 0, i);
        span = export(&rc, &p, "maproi");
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
    CHECK(t32_rc_init(&rc, &m, W, H, 0, 30, 15, 1, 1) == 0 && rc.on, "H.265 rc init (QpgAI)");
    if (!rc.on)
        goto out;
    for (unsigned i = 0; i < sizeof(qmap); i++)
        qmap[i] = (uint8_t)((i % 40u) < 20u ? 1u : 2u);
    t32_rc_qpgai(&rc, 1, qmap, sizeof(qmap), W, H, 1, 3);
    for (unsigned i = 0; i < 3; i++) {
        uint32_t span;

        (void)t32_rc_start(&rc, i == 0, i);
        span = export(&rc, &p, "qpgai");
        if (span && rc.t65 && t32_rc65_slice(rc.t65)[0x2ad]) {
            CHECK(p.ai_m == PA + 0x7c00u && p.aux[T32_HERA5_A2C] == PA + 0x8b00u,
                  "picture %u still map: 0x90018 %#x 0x9002c %#x (vendor +0x7c00 / 0x8b00)", i, p.ai_m - PA,
                  p.aux[T32_HERA5_A2C] - PA);
            CHECK(nonzero(work + 0x6d00u, 240u * 16u) != 0, "picture %u: AI table empty", i);
        }
        t32_rc_end(&rc, i == 0 ? 20000u : 3000u, st, 48);
    }
    t32_rc_free(&rc);

    /* SetMotionQuality {1, 2} (latched at the IDR): the motion search table of every P picture,
     * vendor QEMU mqzv: revision 6 entries 0x8040042 (units 0..2) / 0x8040040, 0x2010, 0x7c000000, 0;
     * revision 7 two bytes a unit, 0x49 0x00 */
    memset(&rc, 0, sizeof(rc));
    CHECK(t32_rc_init(&rc, &m, W, H, 0, 30, 15, 1, 1) == 0 && rc.on, "H.265 rc init (MotionQuality)");
    if (!rc.on)
        goto out;
    for (unsigned i = 0; i < 3; i++) {
        uint32_t span;

        t32_rc_motion(&rc, 1, 2);
        (void)t32_rc_start(&rc, i == 0, i);
        span = export(&rc, &p, "motion");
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
    CHECK(t32_rc_init(&rc, &m, W, H, 0, 30, 15, 1, 1) == 0 && rc.on, "H.265 rc init (GDR)");
    if (!rc.on)
        goto out;
    {
        unsigned rows = 0;

        for (unsigned i = 0; i < 8; i++) {
            uint32_t span;

            t32_rc_gdr(&rc, 1, i == 2, 1, 5, 5, 30);
            (void)t32_rc_start(&rc, i == 0, i);
            span = export(&rc, &p, "gdr");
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
