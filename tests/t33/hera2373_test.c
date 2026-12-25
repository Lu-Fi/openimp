/*
 * T33 HERA words from the controller's slice block vs vendor libimp 2.0.2.1 (#2373, #2374, #2375)
 * and T32 2.2.0 (#2375).  Vendor evidence: QEMU -M ingenic-t33 640x368, audit issue2373 runs
 * bq264v / bq265v (CBR blkQpEn 1, maxQp 40, minQp 20: 0x20038 I 0x000a28a1, P 0x000528a1),
 * qa264v / qa265v (SetChnQpgAIEnable before CreateChn, SetChnQpgAI at picture 4 + RequestIDR:
 * H.264 picture 6 0x2029c 0x0041cf44 / 0x90000 0x1507, H.265 IDR picture 4 0x0041cf46 / 0x1037).
 * Static: H264E_T32V_SliceInit 0x4b6c8 revision 7 (0x20038 bits 13:8 s+0x156, 19:14 s+0x157;
 * 0x90000 bit 12 s+0x112; 0x20318..0x2033c s+0x205..0x234 six bits each; 0x30048 s+0x2c4 << 18 |
 * (s+0x2c0 & 0x3fff) << 2; 0x68018 bit 6 s+0x2b4, bit 4 s+0x824), H265E_T32V_SliceInit 0x59298
 * (0x20038 s+0x1c4 / s+0x1c5, 0x2029c bit 8 s+0x172 + bits 7:4 s+0x173, 0x90000 bit 12 s+0x2ad),
 * T32 2.2.0 SliceInit revision 6 0x3e6e0 (0x30048 as on the T33).
 */
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "t32/openimp_t32_rc.h"
#include "t32/openimp_t32_rc33.h"
#include "t32/openimp_t32_hera.h"
#include "t32/openimp_t33_hera.h"
#include "t32/openimp_t33_hera_h265.h"

static int fails;
#define CHECK(c, ...) do { if (!(c)) { fails++; printf("FAIL %s:%d ", __FILE__, __LINE__); printf(__VA_ARGS__); printf("\n"); } } while (0)

static int find(const uint32_t *w, size_t pairs, uint32_t reg, uint32_t *v)
{
    for (size_t i = 0; i < pairs; i++)
        if ((w[2 * i + 1] & 0xffffcu) == (reg & 0xffffcu)) {
            *v = w[2 * i];
            return 1;
        }
    return 0;
}

static uint8_t qmap[40 * 23];

static void rc_attr(IMPEncoderAttrRcMode *m, int h265, int bq)
{
    memset(m, 0, sizeof(*m));
    m->rcMode = IMP_ENC_RC_MODE_CBR;
    t32_rc_default_attr(m, h265 ? PT_H265 : PT_H264, -1, 1000);  /* the sample: iInitialQP -1 */
    if (bq) {
        m->attrH264Cbr.blkQpEn = 1;
        m->attrH264Cbr.maxQp = 40;
        m->attrH264Cbr.minQp = 20;
    }
}

/* @qa: SetChnQpgAI as the encoder hands it over (H.264 after the start of picture 5) */
static void h264(int bq, int qa)
{
    static uint32_t out[T32_HERA_LIST_MAX_PAIRS * 2];
    IMPEncoderAttrRcMode m;
    T32Rc rc;
    uint32_t st[64] = { 0 };
    int on_seen = 0;

    rc_attr(&m, 0, bq);
    memset(&rc, 0, sizeof(rc));
    CHECK(t32_rc_init(&rc, &m, 640, 368, 0, 15, 15, 1, 0) == 0 && rc.on, "H.264 rc init");
    if (!rc.on)
        return;
    if (qa)
        t32_rc_qpgai(&rc, 1, NULL, 0, 0, 0, 0, 0);
    for (int i = 0; i < 8; i++) {
        T33HeraH264Pic t;
        uint32_t w38 = 0, w9c = 0, w90 = 0;
        int idr = i == 0 || (qa && i == 5), pos = qa && i >= 5 ? i - 5 : i;
        int qp = t32_rc_start(&rc, idr, (uint32_t)pos);
        size_t n;

        if (qa && i == 5)
            t32_rc_qpgai(&rc, 1, qmap, sizeof(qmap), 40, 23, 1, 3);
        memset(&t, 0, sizeof(t));
        t.pic.width = 640;
        t.pic.height = 368;
        t.pic.p_frame = !idr;
        t.pic.qp = qp < 0 ? 30 : qp;
        t.pic.rc_slice = t32_rc_slice(&rc);
        n = t33_hera_h264_list(&t, out);
        CHECK(n && find(out, n, 0x20038u, &w38) && find(out, n, 0x2029cu, &w9c) && find(out, n, 0x90000u, &w90),
              "H.264 picture %d: no list", i);
        if (!qa) {
            uint32_t want = !bq ? 0x73a1u : idr ? 0x000a28a1u : 0x000528a1u;

            CHECK(w38 == want, "H.264 blkQpEn %d picture %d (QP %d): 0x20038 %#x, vendor %#x", bq, i, qp, w38, want);
        } else {
            int on = i == 6;

            on_seen += ((w9c >> 8) & 1u) != 0;
            CHECK(((w9c >> 8) & 1u) == ((w90 >> 12) & 1u), "H.264 QpgAI picture %d: 0x2029c %#x vs 0x90000 %#x", i,
                  w9c, w90);
            CHECK(((w90 >> 12) & 1u) == (uint32_t)on, "H.264 QpgAI picture %d: 0x90000 %#x (vendor on only at 6)", i,
                  w90);
            if (on)
                CHECK(w9c == 0x0041cf44u && w90 == 0x1507u, "H.264 QpgAI picture 6: %#x %#x, vendor 0x41cf44 0x1507",
                      w9c, w90);
            /* the foreBackMode 1 row the vendor keeps (qa264v: 0x20324 0x00041082 .. 0x2033c 0x000030c3) */
            uint32_t r0 = 0, r9 = 0;
            CHECK(find(out, n, 0x20324u, &r0) && find(out, n, 0x2033cu, &r9) && r0 == 0x00041082u && r9 == 0x30c3u,
                  "H.264 QpgAI picture %d: row %#x .. %#x", i, r0, r9);
        }
        t32_rc_end(&rc, idr ? 20000u : 3000u, st, 48);
    }
    if (qa)
        CHECK(on_seen == 1, "H.264 QpgAI: still map in %d pictures, vendor 1", on_seen);
    t32_rc_free(&rc);
}

/* @qa: H.265 ReconfigPFrame before rcStart, IDR at picture 4 */
static void h265(int bq, int qa)
{
    static uint32_t out[T32_HERA5_LIST_MAX_PAIRS * 2];
    IMPEncoderAttrRcMode m;
    T32Rc rc;
    uint32_t st[64] = { 0 };
    int on_seen = 0;

    rc_attr(&m, 1, bq);
    memset(&rc, 0, sizeof(rc));
    CHECK(t32_rc_init(&rc, &m, 640, 368, 0, 15, 15, 1, 1) == 0 && rc.on, "H.265 rc init");
    if (!rc.on)
        return;
    if (qa)
        t32_rc_qpgai(&rc, 1, NULL, 0, 0, 0, 0, 0);
    for (int i = 0; i < 8; i++) {
        T33HeraH265Pic t;
        uint32_t w38 = 0, w9c = 0, w90 = 0;
        int idr = i == 0 || (qa && i == 4), pos = qa ? i % 4 : i, qp;
        size_t n;

        if (qa && i == 4)
            t32_rc_qpgai(&rc, 1, qmap, sizeof(qmap), 40, 23, 1, 3);
        qp = t32_rc_start(&rc, idr, (uint32_t)pos);
        memset(&t, 0, sizeof(t));
        t.pic.width = 640;
        t.pic.height = 368;
        t.pic.p_frame = !idr;
        t.pic.after_p = !idr && pos > 1;
        t.pic.qp = qp < 0 ? 30 : qp;
        t.rc_slice = t32_rc_slice(&rc);
        n = t33_hera_h265_list(&t, out);
        CHECK(n && find(out, n, 0x20038u, &w38) && find(out, n, 0x2029cu, &w9c) && find(out, n, 0x90000u, &w90),
              "H.265 picture %d: no list", i);
        if (!qa) {
            uint32_t want = !bq ? 0x73a1u : idr ? 0x000a28a1u : 0x000528a1u;

            CHECK(w38 == want, "H.265 blkQpEn %d picture %d: 0x20038 %#x, vendor %#x", bq, i, w38, want);
        } else {
            int on = i == 4;

            on_seen += ((w9c >> 8) & 1u) != 0;
            CHECK(((w90 >> 12) & 1u) == (uint32_t)on && ((w9c >> 8) & 1u) == (uint32_t)on,
                  "H.265 QpgAI picture %d: 0x2029c %#x 0x90000 %#x (vendor on only at 4)", i, w9c, w90);
            if (on)
                CHECK(w9c == 0x0041cf46u && w90 == 0x1037u, "H.265 QpgAI picture 4: %#x %#x, vendor 0x41cf46 0x1037",
                      w9c, w90);
        }
        t32_rc_end(&rc, idr ? 20000u : 3000u, st, 48);
    }
    if (qa)
        CHECK(on_seen == 1, "H.265 QpgAI: still map in %d pictures, vendor 1", on_seen);
    t32_rc_free(&rc);
}

/* a hand-made slice block: the words that depend on one byte only */
static void crafted(void)
{
    static uint8_t sl[0x1000];
    static uint32_t out[T32_HERA_LIST_MAX_PAIRS * 2];
    T33HeraH264Pic t;
    T32HeraH264Pic p;
    uint32_t v = 0;
    size_t n;

    memset(sl, 0, sizeof(sl));
    sl[0x874] = 7;
    sl[0x2c0] = 0x40;
    sl[0x2c4] = 8;                      /* intra refresh at position 0, s+0x781 == 0 */
    sl[0x2b4] = 1;                      /* two references in use */
    memset(&t, 0, sizeof(t));
    t.pic.width = 640;
    t.pic.height = 368;
    t.pic.p_frame = 1;
    t.pic.qp = 30;
    t.pic.rc_slice = sl;
    n = t33_hera_h264_list(&t, out);
    CHECK(n && find(out, n, 0x30048u, &v) && v == 0x00200100u, "T33 0x30048 %#x, vendor 0x00200100", v);
    CHECK(n && find(out, n, 0x68018u, &v) && (v & 0x50u) == 0x40u, "T33 SDE_CFG1 %#x: bit 6 from s+0x2b4", v);
    sl[0x2c4] = 0;                      /* a refresh picture */
    n = t33_hera_h264_list(&t, out);
    CHECK(n && find(out, n, 0x30048u, &v) && v == 0x100u, "T33 0x30048 %#x with s+0x2c4 0, vendor 0x100", v);
    sl[0x2c0] = 0;                      /* a skipped picture: no 0x30048 (#784, QEMU vps2) */
    n = t33_hera_h264_list(&t, out);
    CHECK(n && !find(out, n, 0x30048u, &v), "T33 skipped picture: 0x30048 %#x in the list", v);

    memset(sl, 0, sizeof(sl));
    sl[0x874] = 6;
    sl[0x2c0] = 0x40;
    sl[0x2c4] = 8;
    memset(&p, 0, sizeof(p));
    p.width = 640;
    p.height = 368;
    p.p_frame = 1;
    p.qp = 30;
    p.rc_slice = sl;
    n = t32_hera_h264_list(&p, out);
    CHECK(n && find(out, n, 0x30048u, &v) && v == 0x00200100u, "T32 0x30048 %#x, vendor 0x00200100", v);
}

int main(void)
{
    for (size_t i = 0; i < sizeof(qmap); i++)
        qmap[i] = (i % 40) < 20 ? 1 : 2;
    h264(0, 0);
    h264(1, 0);
    h265(0, 0);
    h265(1, 0);
    h264(0, 1);
    h265(0, 1);
    crafted();
    if (fails)
        return 1;
    printf("t33 hera2373: ok\n");
    return 0;
}
