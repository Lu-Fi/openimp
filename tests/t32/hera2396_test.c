/*
 * T32 HERA words vs vendor libimp 2.2.0 (#2396, #2397): the fields the T33 builder took over in
 * #784 / #2374 / #2375 and the T32 builder missed.  Vendor evidence: QEMU -M ingenic-t32 640x368,
 * audit issue2396 runs (vendor 2.2.0 md5 98071ecd):
 * - t264v: SetH264TransCfg(chroma_qp_index_offset 3) at picture 2 + RequestIDR: from the IDR on
 *   0x2001c bits 4:0 = 3 (P 0x33012a03) and 0x800dc = 0x03000000 (H264E_T32V_SliceInit revision 6:
 *   s+0x18 & 0x1f into both);
 * - mqb265v vs mqc265v: SetMotionQualityEnable before CreateChn, SetMotionQuality(1) vs (0): H.265
 *   P lists after the IDR 0x20000 bit 14 set, 0x30000 bit 27 clear, 0x30040 0x073a5049, 0x30048
 *   0x00e00300, 0x90000 bit 10 set, nothing else.
 * Static (2.2.0 H264E_T32V_SliceInit revision 6): 0x20318..0x2033c from s+0x205..0x234 on every
 * picture (six bits a byte, five a word), SDE_CFG1 0x68018 bit 6 = s+0x2b4 (two references).
 */
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include "t32/openimp_t32_hera.h"
#include "t32/openimp_t32_hera_h265.h"

static int fails;
#define CHECK(c, ...) do { if (!(c)) { fails++; printf("FAIL %s:%d ", __FILE__, __LINE__); printf(__VA_ARGS__); printf("\n"); } } while (0)

static uint32_t out[2u * 1024u];        /* T32_HERA_LIST_MAX_PAIRS, T32_HERA5_LIST_MAX_PAIRS */

static int find(const uint32_t *w, size_t pairs, uint32_t reg, uint32_t *v)
{
    for (size_t i = 0; i < pairs; i++)
        if ((w[2 * i + 1] & 0xffffcu) == (reg & 0xffffcu)) {
            *v = w[2 * i];
            return 1;
        }
    return 0;
}

static void h264_pic(T32HeraH264Pic *p, uint8_t *sl, int pf)
{
    memset(p, 0, sizeof(*p));
    p->width = 640;
    p->height = 368;
    p->p_frame = pf;
    p->qp = 42;
    p->rc_slice = sl;
}

static void h264(void)
{
    static uint8_t sl[0x1000];
    T32HeraH264Pic p;
    uint32_t v = 0;
    size_t n;

    /* E3-34: chroma QP offset, controller path (revision 6 slice block) */
    memset(sl, 0, sizeof(sl));
    sl[0x874] = 6;
    sl[0x826] = 1;
    sl[0x825] = 51;
    sl[0x2c0] = 0x40;
    h264_pic(&p, sl, 1);
    p.chroma_qp_offset = 3;
    n = t32_hera_h264_list(&p, out);
    CHECK(n && find(out, n, 0x2001cu, &v) && v == 0x33012a03u, "rev 6 0x2001c %#x, vendor 0x33012a03", v);
    CHECK(n && find(out, n, 0x800dcu, &v) && v == 0x03000000u, "rev 6 0x800dc %#x, vendor 0x03000000", v);
    p.chroma_qp_offset = -2;
    n = t32_hera_h264_list(&p, out);
    CHECK(n && find(out, n, 0x2001cu, &v) && (v & 0x1fu) == 0x1eu, "rev 6 0x2001c %#x with offset -2", v);
    CHECK(n && find(out, n, 0x800dcu, &v) && v == 0x1e000000u, "rev 6 0x800dc %#x with offset -2", v);
    p.chroma_qp_offset = 0;
    n = t32_hera_h264_list(&p, out);
    CHECK(n && find(out, n, 0x2001cu, &v) && v == 0x33012a00u, "rev 6 0x2001c %#x, offset 0", v);
    CHECK(n && find(out, n, 0x800dcu, &v) && v == 0u, "rev 6 0x800dc %#x, offset 0", v);

    /* the same without the controller (fixed QP) */
    h264_pic(&p, NULL, 1);
    p.chroma_qp_offset = 3;
    n = t32_hera_h264_list(&p, out);
    CHECK(n && find(out, n, 0x2001cu, &v) && v == 0x33012a03u, "fixed QP 0x2001c %#x, want 0x33012a03", v);
    CHECK(n && find(out, n, 0x800dcu, &v) && v == 0x03000000u, "fixed QP 0x800dc %#x", v);

    /* E3-32: the QpgAI delta row from s+0x205..0x234 */
    memset(sl, 0, sizeof(sl));
    sl[0x874] = 6;
    sl[0x2c0] = 0x40;
    for (unsigned i = 0; i < 48u; i++)
        sl[0x205 + i] = (uint8_t)(i + 1u);
    h264_pic(&p, sl, 1);
    n = t32_hera_h264_list(&p, out);
    for (unsigned k = 0; k < 10u; k++) {
        unsigned nb = k < 9u ? 5u : 3u;
        uint32_t want = 0;

        for (unsigned i = 0; i < nb; i++)
            want = want << 6 | (5u * k + i + 1u);
        CHECK(n && find(out, n, 0x20318u + 4u * k, &v) && v == want, "row word %u %#x, want %#x", k, v, want);
    }

    /* E3-33: SDE_CFG1 bit 6 = s+0x2b4 */
    sl[0x2b4] = 1;
    n = t32_hera_h264_list(&p, out);
    CHECK(n && find(out, n, 0x68018u, &v) && (v & 0x40u), "SDE_CFG1 %#x: bit 6 from s+0x2b4", v);
    sl[0x2b4] = 0;
    n = t32_hera_h264_list(&p, out);
    CHECK(n && find(out, n, 0x68018u, &v) && v == 0x2a32u, "SDE_CFG1 %#x, vendor 0x2a32", v);
}

static size_t h265_list(int pf, int mq, uint32_t reg, uint32_t *v)
{
    T32HeraH265Pic p;
    size_t n;

    memset(&p, 0, sizeof(p));
    p.width = 640;
    p.height = 368;
    p.p_frame = pf;
    p.qp = 36;
    p.motion_quality = mq;
    n = t32_hera_h265_list(&p, out);
    *v = 0xdeadbeefu;
    return n && find(out, n, reg, v) ? n : 0;
}

/* E3-31: SetMotionQuality on the T32 H.265 P lists */
static void h265(void)
{
    static const struct { uint32_t reg, set, clr, val; } w[] = {
        { 0x20000u, 1u << 14, 0, 0 },
        { 0x30000u, 0, 1u << 27, 0 },
        { 0x30040u, 0, 0, 0x073a5049u },
        { 0x30048u, 0, 0, 0x00e00300u },
        { 0x90000u, 1u << 10, 0, 0 },
    };

    for (unsigned i = 0; i < sizeof(w) / sizeof(w[0]); i++) {
        uint32_t off, on;

        CHECK(h265_list(1, 0, w[i].reg, &off) && h265_list(1, 1, w[i].reg, &on), "reg %#x not in the P list", w[i].reg);
        if (w[i].val)
            CHECK(on == w[i].val, "mq P %#x = %#x, vendor %#x", w[i].reg, on, w[i].val);
        else
            CHECK(on == ((off | w[i].set) & ~w[i].clr) && on != off, "mq P %#x = %#x (off %#x)", w[i].reg, on, off);
    }
    {
        uint32_t off, on;

        CHECK(h265_list(1, 0, 0x30048u, &off) && off == 0x00800100u, "mq off 0x30048 %#x, vendor 0x00800100", off);
        CHECK(h265_list(0, 0, 0x20000u, &off) && h265_list(0, 1, 0x20000u, &on) && on == off, "mq I 0x20000 %#x / %#x", off, on);
    }
}

int main(void)
{
    h264();
    h265();
    if (fails)
        return 1;
    printf("t32 hera2396: ok\n");
    return 0;
}
