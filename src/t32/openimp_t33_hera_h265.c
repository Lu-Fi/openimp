/*
 * OpenIMP T33 HERA v1.6 H.265 command lists (#391, planned).  See
 * openimp_t33_hera_h265.h; register names as in openimp_t32_hera_h265.c.
 */
#include <string.h>

#include "t32/openimp_t33_hera.h"
#include "t32/openimp_t33_hera_h265.h"
#include "t30/radix/t30_radix_cabac.h"

#if !defined(PLATFORM_T33)
#error "openimp_t33_hera_h265.c is the PLATFORM_T33 build only"
#endif

typedef struct {
    uint32_t reg, vi, vp;               /* offset, I default, P default */
    uint16_t n;                         /* >1: a run of n (context states) */
    uint8_t when;                       /* 1 I, 2 P, 3 both */
    uint16_t band_i, band_p;            /* 1-based t33_hera_h265_band index, 0 none */
} T32Hera5Ent;

typedef struct {
    uint8_t qp;                         /* first QP of the run */
    uint32_t v;
} T32HeraBand;

#include "t32/openimp_t33_hera_h265_tab.h"

#define BUF_SHARE       (1u << 31)
#define DMA_BIT30       (1u << 30)
#define JRFD_BIT27      (1u << 27)

#define BC_CTRL         0x60000u
#define BC_QP           0x60004u
#define BC_CTX          0x61000u
#define SDE_CTRL        0x68000u
#define SDE_CTRL_EPB    (1u << 28)      /* the core adds emulation prevention */
#define SDE_SIZE        0x68004u
#define SDE_BS          0x68008u
#define SDE_CTX         0x69000u
#define IPRED_CTX       0x70004u
#define IPRED_SIZE      0x7000cu
#define MCE_CTRL        0x30000u
#define MCE_FRM_SIZE    0x30060u
#define MCE_FRM_STRD    0x30064u
#define MCE_BFSH_ADRY   0x30070u
#define MCE_BFSH_ADRC   0x30074u
#define MCE_END_Y       0x30078u        /* T32: BOTM_ID; v1.6: the areas' ends */
#define MCE_END_C       0x3007cu
#define MCE_RLUT_Y      0x30800u
#define MCE_RLUT_C      0x30804u
#define MCE_CFG4        0x30004u
#define MCE_CFG48       0x30048u
#define MCE_BFSH_CFG    0x301c0u
#define MCE_SIZE2       0x3807cu
#define MD_CTRL         0x40004u
#define MD_CTB          0x40008u
#define MD_QP           0x40010u
#define MD_LAMBDA       0x40280u
#define DBLK_SIZE       0x50000u
#define SAO_SIZE        0x58028u
#define STC_SIZE        0x78000u
#define STC_CTB         0x78004u
#define STC_CTX         0x79004u
#define EFE_CTRL        0x20000u
#define EFE_FRM_SIZE    0x20008u
#define EFE_RAWY        0x2000cu
#define EFE_RAWC        0x20010u
#define EFE_RAW_STRD    0x20014u
#define EFE_FRM_QP      0x2001cu
#define EFE_CPLX_QP0    0x2003cu
#define EFE_CPLX_QP1    0x20040u
#define JRFD_CTRL       0x28004u
#define JRFD_HDR_Y      0x28008u
#define JRFD_HDR_C      0x2800cu
#define JRFD_REF_Y      0x28014u
#define JRFD_REF_C      0x28018u
#define JRFD_RING_Y     0x28020u
#define JRFD_RING_END   0x2802cu
#define ODMA_CTRL       0x10004u
#define ODMA_BDYA       0x10008u
#define ODMA_BDCA       0x1000cu
#define ODMA_HDR_Y      0x10020u
#define ODMA_HDR_C      0x10024u
#define ODMA_SIZE_Y     0x10028u        /* I: area sizes; P: the areas' ends */
#define ODMA_SIZE_C     0x1002cu
#define ODMA_RING_Y     0x10030u
#define ODMA_RING_END   0x1003cu
#define ODMA_HDR_RY     0x10174u        /* the header set read (as JRFD 0x28008) */
#define ODMA_BASE_Y     0x10178u
#define ODMA_BASE_C     0x1017cu
#define ODMA_REF_Y      0x10180u        /* as JRFD 0x28014 */
#define ODMA_CMP        0x10184u        /* 75/128 of the luma picture (vendor, 640x368..1920x1088) */
#define ODMA_FRM        0x10188u        /* I: the NV12 picture's bytes; P: the luma base */
#define EMC_CTRL        0x90000u
#define EMC_BS0         0x90008u
#define EMC_CPS         0x9000cu
#define EMC_AI          0x90018u
#define EMC_BS1         0x9001cu
#define EMC_A24         0x90024u
#define EMC_QPT         0x90028u
#define EMC_A2C         0x9002cu
#define EMC_IPC         0x90030u        /* 0 on v1.6 H.265 */
#define EMC_AI_PREV     0x90034u
#define EMC_RRS0        0x90038u
#define EMC_AI2         0x90050u
#define EMC_BSFULL_EN   0x9005cu
#define EMC_BSFULL_SIZE 0x90064u
/* MD row rate control (revision 7, #714; as H.264 VMAU, #706) */
#define RC_ROW_CFG      0x40100u        /* unit CTUs - 1, enable, unit count */
#define RC_ROW_SHIFT    0x40104u
#define RC_ROW_TGT      0x40108u        /* s+0x92e; 0x40114..0x40124: s+0x932.. */
#define RC_ROW_TGT_END  0x40124u
#define RC_ROW_UNIT     0x402a0u
#define RC_ROW_UNIT2    0x402a4u
#define RC_ROW_BITS     0x40800u        /* one target a unit, s+0x948 */
#define MD_GDR          0x40400u        /* 32 words from s+0x430 (refresh masks) */
#define MD_GDR_END      0x4047cu
#define MD_QPT          0x40500u        /* 11 words from s+0x548 (the controller's QP table) */
#define RC_ROW_RUN_END  0x40528u        /* the units follow the 0x40500 run */
#define EFE_MBQP_CFG    0x2029cu        /* MB QP clamp and row enable (rate control fields) */
#define EFE_MBQP_RC     (1u << 22 | 0x3fu << 16 | 0x3fu << 10 | 1u << 9)
#define RC_ROWS_MAX     128u            /* s+0x948..0xb47 */

/* BC context run (33): per position the T30 Radix HEVC state index, found
 * by matching the vendor's I and P lists at QP 0..51 */
static const uint8_t bc33_ctx[33] = {
      0,   1,   2,   3,   4,   5,   6,   7,   8,   9,  12,  13,
     14,  19,  20,  21,  22,  23,  26,  27, 150,  24,  20,  34,
     35,  36,  10,  28,  29,  30,  31,  32,  33
};

void t33_hera_h265_hdr(uint32_t width, uint32_t height, uint32_t hdr, unsigned set,
                       uint32_t *y, uint32_t *c)
{
    T33HeraRing r;

    t33_hera_ring_layout(width, height, &r);
    *y = hdr + (set & 1u) * r.hy;
    *c = hdr + 2u * r.hy + (set & 1u) * r.hc;
}

static uint32_t band(unsigned b, int qp, uint32_t def)
{
    const T32HeraBand *t;

    if (!b)
        return def;
    t = &t33_hera_h265_band[b - 1];
    while (t[1].qp != 0 && (int)t[1].qp <= qp)
        t++;
    return t->v;
}

static uint32_t rd32(const uint8_t *b)
{
    return (uint32_t)b[0] | (uint32_t)b[1] << 8 | (uint32_t)b[2] << 16 | (uint32_t)b[3] << 24;
}

static uint32_t rd16(const uint8_t *b)
{
    return (uint32_t)b[0] | (uint32_t)b[1] << 8;
}

#define T33_ROI_INFO    0x20054u        /* ..0x20060: 16 region QP / mode bytes */
#define T33_ROI_RECT    0x20064u        /* ..0x200a0: 16 region rectangles (MBs) */
#define T33_ROI_EN      0x200c0u        /* one enable bit a region */

/* the controller's slice block when it is a revision 7 one (vendor 2.0.2.1) */
static const uint8_t *t33_rc_slice5(const T33HeraH265Pic *t)
{
    return t->rc_slice && t->rc_slice[0xdbc] == 7u ? t->rc_slice : NULL;
}

/* rate control: vendor 2.0.2.1 H265E_T32V_SliceInit 0x59298 (revision 7
 * branch, s+0xdbc == 7) takes these from the controller's slice block (the
 * H.264 block of #706 at +0x3e0); 1 when @reg is one of them */
static int t33_h265_rc_field(const uint8_t *sl, uint32_t reg, uint32_t *v)
{
    if (reg >= MD_GDR && reg <= MD_GDR_END) {
        *v = rd32(sl + 0x430 + (reg - MD_GDR));
        return 1;
    }
    if (reg >= MD_QPT && reg <= RC_ROW_RUN_END) {
        *v = rd32(sl + 0x548 + (reg - MD_QPT));
        return 1;
    }
    /* ROI regions (#726): s+0x55 + 7 i = enable, mode, QP, x0, x1, y0, y1 */
    if (reg >= T33_ROI_RECT && reg < T33_ROI_RECT + 0x40u && !(reg & 3u)) {
        *v = rd32(sl + 0x58 + 7u * ((reg - T33_ROI_RECT) / 4u));
        return 1;
    }
    if (reg >= T33_ROI_INFO && reg < T33_ROI_INFO + 0x10u && !(reg & 3u)) {
        unsigned i0 = (reg - T33_ROI_INFO) / 4u * 4u;

        *v = 0;
        for (unsigned i = 0; i < 4u; i++)
            *v += ((uint32_t)(sl[0x57 + 7u * (i0 + i)] & 0x3fu) << 2 | (sl[0x56 + 7u * (i0 + i)] & 3u)) << (8u * i);
        return 1;
    }
    switch (reg) {
    case T33_ROI_EN:
        *v = 0;
        for (unsigned i = 0; i < 16u; i++)
            *v += (uint32_t)(sl[0x55 + 7u * i] & 1u) << i;
        return 1;
    case EFE_MBQP_CFG:                  /* the rate-control fields and the ROI enable (s+0x1c9) */
        /* #2374: + the SMART / QpgAI still map s+0x172 (bit 8) and its level s+0x173 (bits 7:4) */
        *v = (*v & ~(EFE_MBQP_RC | 1u << 8 | 0xf0u | 1u << 3)) | (sl[0x90a] & 1u) << 22 | (sl[0xb4f] & 0x3fu) << 16 |
             (sl[0xb4e] & 0x3fu) << 10 | (sl[0xb4d] & 1u) << 9 | (sl[0x172] & 1u) << 8 | (sl[0x173] & 0xfu) << 4 |
             (sl[0x1c9] & 1u) << 3;
        return 1;
    case RC_ROW_CFG:
        *v = (uint32_t)sl[0x910] << 23 | (sl[0x90a] & 1u) | 0x400000u | ((rd32(sl + 0x90c) - 1u) & 0xffffu) << 4;
        *v += (uint32_t)sl[0xb4d] << 31;
        return 1;
    case RC_ROW_SHIFT:
        *v = (sl[0xb49] & 0x7fu) << 7 | (sl[0xb48] & 0x7fu) | (sl[0xb4c] & 7u) << 14 | (sl[0xb4b] & 7u) << 17 |
             (sl[0x914] & 7u) << 20 | (uint32_t)(sl[0xb50] & 0x7fu) << 23;
        return 1;
    case RC_ROW_TGT:
        *v = rd32(sl + 0x92e);
        return 1;
    case RC_ROW_TGT + 0xc: case RC_ROW_TGT + 0x10: case RC_ROW_TGT + 0x14: case RC_ROW_TGT + 0x18:
    case RC_ROW_TGT_END:
        *v = rd32(sl + 0x932 + (reg - (RC_ROW_TGT + 0xc)));
        return 1;
    case RC_ROW_UNIT:
        *v = rd16(sl + 0xb54) + (rd32(sl + 0xb58) << 16);
        return 1;
    case RC_ROW_UNIT2:
        *v = ((uint32_t)(sl[0xb5c] - 1u) & 0xffu) << 16 | ((rd16(sl + 0xb5e) - 1u) & 0xffffu);
        return 1;
    }
    return 0;
}

/*
 * The fields the controller's skipped picture (RequestPskip, #793) sets in
 * the slice block (eprc_t33_h265.c slice info, pic+0x3c: s+0x422 / 0x4b0..
 * 0x4b3 / 0xe0 / 0xe4 set, s+0x4b5 / 0x4c8.. / 0x513 / 0x535 / 0x536 off).
 * Vendor 2.0.2.1 H265E_T32V_SliceInit 0x59298 (revision 7) packs them into
 * these registers on every picture; QEMU v5pss (640x368, SetPskipCfg at 4,
 * RequestPskip at 8): picture 8 0x20020 0x100c49 -> 0x7ff1049, 0x20304
 * 0x5f58 -> 0x5ff8, 0x30000 +bit 16, 0x40020 0x7100 -> 0x7103, 0x40164
 * 0x80000 -> 0, 0x40234 0xf7d965ef -> 0x17d965ef, 0x40240 0xc5145145 ->
 * 0x45145145, 0x40284 0x6348b -> 0x2348a.  s+0x423 is 1 on every picture
 * and 0 only on a skipped one without a reference count.  Only these bits
 * are taken, the rest of each register stays the list's.
 */
static uint32_t t33_h265_skip_bits(const uint8_t *sl, uint32_t reg, uint32_t v)
{
    switch (reg) {
    case 0x20020u:                      /* s+0xe0 (16 bits) << 16, s+0xe4 << 8 */
        return (v & 0xffu) | rd16(sl + 0xe0) << 16 | (uint32_t)sl[0xe4] << 8;
    case 0x20304u:                      /* s+0x4b0 << 7, s+0x4b3 (3 bits) << 4 */
        return (v & ~0xf0u) | (sl[0x4b0] & 1u) << 7 | (sl[0x4b3] & 7u) << 4;
    case 0x30000u:                      /* s+0x422 << 16, s+0x423 (2 bits) << 19 (#2409) */
        return (v & ~(1u << 16 | 3u << 19)) | (sl[0x422] & 1u) << 16 | (sl[0x423] & 3u) << 19;
    case 0x40020u:                      /* s+0x4b1 << 1, s+0x4b2 */
        return (v & ~3u) | (sl[0x4b1] & 1u) << 1 | (sl[0x4b2] & 1u);
    case 0x40164u:                      /* s+0x4b5 << 19 */
        return (v & ~(1u << 19)) | (sl[0x4b5] & 1u) << 19;
    case 0x40234u:                      /* s+0x4c8 << 29, 0x4ca << 30, 0x4cc << 31 */
        return (v & 0x1fffffffu) | (sl[0x4c8] & 1u) << 29 | (sl[0x4ca] & 1u) << 30 | (uint32_t)(sl[0x4cc] & 1u) << 31;
    case 0x40240u:                      /* s+0x513 << 31 */
        return (v & 0x7fffffffu) | (uint32_t)(sl[0x513] & 1u) << 31;
    case 0x40284u:                      /* s+0x536 << 18, s+0x535 */
        return (v & ~(1u << 18 | 1u)) | (sl[0x536] & 1u) << 18 | (sl[0x535] & 1u);
    }
    return v;
}

/* SetH265TransCfg (#784): vendor 2.0.2.1 lists with chroma QP offset c (QEMU t33-cache v265t / v265n:
 * c 3 -> 0x38004 0x0306...., 0x4001c ..03, 0x50004 0x03......; c -2 -> 0x7efc...., ..1e, 0x0e......) */
static uint32_t t33_h265_cqp(int c, uint32_t reg, uint32_t v)
{
    if (!c)
        return v;
    switch (reg) {
    case 0x38004u:
        return v | ((uint32_t)c & 0x7fu) << 24 | ((uint32_t)(2 * c) & 0xffu) << 16;
    case 0x4001cu:
        return v | ((uint32_t)c & 0x1fu);
    case 0x50004u:
        return v | ((uint32_t)c & 0xfu) << 24;
    }
    return v;
}

static uint32_t t33_h265_field(const T33HeraH265Pic *t, uint32_t reg, uint32_t v, const uint8_t *st,
                               unsigned idx)
{
    const T32HeraH265Pic *p = &t->pic;
    uint32_t w = p->width, h = p->height, h16 = (h + 15u) & ~15u, qp = (uint32_t)p->qp;
    uint32_t ctb_w = (w + 63u) / 64u, ctb_h = (h + 63u) / 64u;
    uint32_t ft = p->p_frame ? 1u : 2u;     /* HEVC slice type */
    const uint8_t *sl = t33_rc_slice5(t);
    uint32_t rc = v;

    if (sl && t33_h265_rc_field(sl, reg, &rc))
        return rc;

    switch (reg) {
    case BC_CTRL:                       /* cu_qp_delta, slice type, size in 8x8 units */
        return 1u << 30 | 1u << 21 | 1u << 20 | ft << 18 | ((h / 8u - 1u) & 0x1ffu) << 9 |
               ((w / 8u - 1u) & 0x1ffu);
    case BC_QP:                         /* two merge candidates, QP */
        return 2u << 7 | qp << 1;
    case BC_CTX:
        return st[bc33_ctx[idx]];
    case SDE_CTRL:                      /* core EPB, dqp depth 2, bit 23, dqp, slice type, start */
        return SDE_CTRL_EPB | 2u << 18 | 1u << 23 | 1u << 4 | ft << 2 | 1u;
    case SDE_SIZE: case DBLK_SIZE: case SAO_SIZE:
        return w << 16 | h;
    case SDE_CTX:                       /* states 24 and 25 moved to the end (one of them) */
        return st[idx < 24u ? idx : idx < 151u ? idx + 2u : 24u];
    case IPRED_CTX:
        return st[13];
    case IPRED_SIZE: case MCE_FRM_SIZE:
        return (h - 1u) << 16 | (w - 1u);
    case MCE_SIZE2: case EFE_FRM_SIZE:
        return h << 16 | w;
    case MD_CTRL:                       /* the T30 rule: partial CTB rows / columns */
        return (p->p_frame ? 0x08077771u : 0x08077702u) | (h % 16u ? 1u << 23 : 0u) |
               (w % 16u ? 1u << 22 : 0u);
    case MD_CTB:
        return (ctb_h - 1u) << 24 | ((ctb_w - 1u) << 8 & 0xffffu);
    case MD_QP:                         /* dqp depth 2, bit 6, QP */
        return 1u << 8 | 1u << 6 | qp;
    case MD_LAMBDA:
        return 0xb0000000u | qp << 20;
    case STC_SIZE:
        return (h & 0x1fffu) << 13 | (w & 0x1fffu);
    case STC_CTB:
        return 0x55u << 16 | (ctb_h & 0xffu) << 8 | (ctb_w & 0xffu);
    case STC_CTX:
        return 1u << 31 | st[152];
    case EFE_CTRL:                      /* P: reference and analysis reads */
        return p->p_frame ? 0x2c1eu : 0x2816u;
    case EFE_RAWY:
        return p->src_y;
    case EFE_RAWC:
        return p->src_c;
    case EFE_RAW_STRD:
        return p->src_stride << 16 | p->src_stride;
    case EFE_FRM_QP:                    /* max 51, min 1, QP */
        return 51u << 24 | 1u << 16 | qp << 8;
    case EFE_CPLX_QP0:
        return t32_hera_cplx_qp(qp, 0);
    case EFE_CPLX_QP1:
        return t32_hera_cplx_qp(qp, 1);
    case MCE_CTRL:
        return 0xf8080001u | (p->after_p ? 1u << 11 : 0u);
    case MCE_FRM_STRD:
        return w << 16 | w;
    case MCE_RLUT_Y:                    /* no share: this picture's reconstruction */
        return t->noshare ? t->recon_y : p->ring_y;
    case MCE_RLUT_C:
        return t->noshare ? t->recon_c : p->ring_c;
    case ODMA_BASE_Y:
        return p->ring_y;
    case ODMA_BASE_C:
        return p->ring_c;
    case MCE_CFG4:                      /* no share: bit 26 off (vendor 06c22110 -> 02c22110) */
        return t->noshare ? v & ~(1u << 26) : v;
    case MCE_BFSH_CFG:                  /* no share: bits 18, 19 off (vendor 002c3114 -> 00203114) */
        return t->noshare ? v & ~0xc0000u : v;
    /* #2397: vendor s+0x3d8 << 18 | s+0x3d6 << 2 (s+0x3d8 = share && n * 0x40 < 200 ? n * 0x40 - 8 : 0xc0,
     * n = cur+0x316); only n 1 seen. Our controller never stores cur+0x315 / 0x316: do not read s+0x3d8 */
    case MCE_CFG48:                     /* no share: vendor 00e00300 -> 03000300 */
        return t->noshare ? (v & ~0x00e00000u) | 0x03000000u : v;
    case MCE_BFSH_ADRY:                 /* P: the reference (as H.264, #393) */
        return p->p_frame ? t->ref_y : 0u;
    case MCE_BFSH_ADRC:
        return p->p_frame ? t->ref_c : 0u;
    case MCE_END_Y:
        return p->ring_y_end;
    case MCE_END_C:
        return p->ring_c_end;
    case JRFD_CTRL:
        return (t->noshare ? 0u : BUF_SHARE) | JRFD_BIT27 | h16 << 14 | w;
    case ODMA_CTRL:
        return (t->noshare ? 0u : BUF_SHARE) | DMA_BIT30 | h << 14 | w;
    case JRFD_REF_Y: case ODMA_REF_Y:
        return p->p_frame ? t->ref_y : p->ring_y;
    case JRFD_REF_C:
        return p->p_frame ? t->ref_c : p->ring_c;
    case JRFD_HDR_Y: case ODMA_HDR_RY:
        return t->hdr_ry;
    case JRFD_HDR_C:
        return t->hdr_rc;
    case ODMA_HDR_Y:
        return t->hdr_wy;
    case ODMA_HDR_C:
        return t->hdr_wc;
    case JRFD_RING_Y: case ODMA_RING_Y:
        return p->ring_y;
    case JRFD_RING_Y + 4: case ODMA_RING_Y + 4:
        return p->ring_c;
    case JRFD_RING_Y + 8: case ODMA_RING_Y + 8:
        return p->ring_y_end;
    case JRFD_RING_END: case ODMA_RING_END:
        return p->ring_c_end;
    case ODMA_BDYA:                     /* I: the area's base; P: the engine's read-back */
        return p->p_frame || t->noshare ? t->recon_y : p->ring_y;
    case ODMA_BDCA:
        return p->p_frame || t->noshare ? t->recon_c : p->ring_c;
    case ODMA_SIZE_Y:                   /* what is left to the area's end (no share: 0 - recon) */
        return p->ring_y_end - (p->p_frame || t->noshare ? t->recon_y : p->ring_y);
    case ODMA_SIZE_C:
        return p->ring_c_end - (p->p_frame || t->noshare ? t->recon_c : p->ring_c);
    case ODMA_CMP:
        return w * h16 / 128u * 75u + (w * h16 % 128u) * 75u / 128u;
    case ODMA_FRM:
        /* #1443, vendor 2.0.2.1 H265E_T32V_SliceInit 0x59298 (local_54c): P = ring base - recon below
         * the base (QEMU: recon 0), luma end - recon above it (= ODMA_SIZE_Y, device; no share: base
         * and end 0), the picture's bytes at the base; I = the picture's bytes */
        if (p->p_frame && t->recon_y < p->ring_y)
            return p->ring_y - t->recon_y;
        if (p->p_frame && t->recon_y > p->ring_y)
            return p->ring_y_end - t->recon_y;
        return w * h16 * 3u / 2u;
    case EMC_CTRL:
        return p->p_frame ? 0x637u : 0x37u;
    case EMC_BS0: case SDE_BS:
        return p->bs0;
    case EMC_BS1:
        return p->bs1;
    case EMC_BSFULL_EN:
        return p->section_kb ? 1u : 0u;
    case EMC_BSFULL_SIZE:
        return p->section_kb;
    case EMC_CPS: case EMC_RRS0:
        return p->aux[T32_HERA5_CPS];
    case EMC_A24:
        return p->aux[T32_HERA5_A24];
    case EMC_QPT:
        return p->aux[T32_HERA5_QPT];
    case EMC_AI:        /* #2408: the still map moves it past the AI table (vendor s+0x2f4) */
        return p->ai_m ? p->ai_m : p->aux[T32_HERA5_AI];
    case EMC_AI2:
        return p->aux[T32_HERA5_AI];
    case EMC_AI_PREV:   /* #2506: vendor s+0x2b0, this picture's 0x90018 (s+0x2f4), or 0 */
        return !p->p_frame ? 0u : p->ai_m ? p->ai_m : p->aux[T32_HERA5_AI];
    case EMC_A2C:
        return p->aux[T32_HERA5_A2C];
    case EMC_IPC:
        return 0u;
    }
    return v;
}

/*
 * IMP_Encoder_SetMotionQuality (enable 1, after SetMotionQualityEnable before CreateChn), vendor
 * 2.0.2.1 H.265 P lists from the next IDR on (QEMU 0731 v5mq1 vs v5mq0, levels 0..3 and 1080p / 720p
 * alike): 0x20000 bit 14 set, 0x30000 bit 27 clear, 0x30040 0x073a5049, 0x301c4..0x301e8 written
 * (the table's 0 there otherwise), 0x90000 bit 7 set; the level changes nothing in the lists.
 */
static uint32_t t33_h265_mq(const T32HeraH265Pic *p, uint32_t reg, uint32_t v)
{
    static const uint32_t mce[10] = { 0x00920000u, 0x01b60124u, 0x00201008u, 0x00000208u, 0x00202010u,
                                      0x00000208u, 0x00404020u, 0x00000410u, 0x00808040u, 0x00000820u };

    if (!p->motion_quality || !p->p_frame)
        return v;
    switch (reg) {
    case 0x20000u:
        return v | 1u << 14;
    case 0x30000u:
        return v & ~(1u << 27);
    case 0x30040u:
        return 0x073a5049u;
    case 0x301c4u: case 0x301c8u: case 0x301ccu: case 0x301d0u: case 0x301d4u:
    case 0x301d8u: case 0x301dcu: case 0x301e0u: case 0x301e4u: case 0x301e8u:
        return mce[(reg - 0x301c4u) / 4u];
    case 0x90000u:
        return v | 1u << 7;
    default:
        return v;
    }
}

size_t t33_hera_h265_list(const T33HeraH265Pic *t, uint32_t *list)
{
    static const size_t ents = sizeof(t33_hera_h265_tab) / sizeof(t33_hera_h265_tab[0]);
    const T32HeraH265Pic *p = t ? &t->pic : NULL;
    uint8_t st[T30_RADIX_CABAC_CONTEXTS];
    unsigned want, i, k;
    size_t n = 0;

    if (!p || !list || p->width < 256u || p->height < 64u || p->width % 16u || p->height % 8u ||
        p->width > 4096u || p->height > 2304u || p->qp < 0 || p->qp > 51)
        return 0;
    t30_radix_cabac_init(st, p->p_frame ? 1 : 2, p->qp);
    want = p->p_frame ? 2u : 1u;
    for (i = 0; i < ents; i++) {
        const T32Hera5Ent *e = &t33_hera_h265_tab[i];
        uint32_t def = p->p_frame ? band(e->band_p, p->qp, e->vp) : band(e->band_i, p->qp, e->vi);

        if (!(e->when & want))
            continue;
        /* SetMultiSectionMode(0) (#784 group 3, QEMU vms0 / v5ms0 vs vendor
         * 2.0.2.1): no stop at a full section, so no second half address and
         * no BSFULL enable / size */
        if (!p->section_kb && (e->reg == EMC_BS1 || e->reg == EMC_BSFULL_EN || e->reg == EMC_BSFULL_SIZE))
            continue;
        for (k = 0; k < e->n; k++) {
            uint32_t reg = e->n > 1 ? e->reg + 4u * k : e->reg;
            uint32_t v = t33_h265_cqp(t->pic.chroma_qp_offset, e->reg, t33_h265_field(t, e->reg, def, st, k));

            if (t33_rc_slice5(t)) {
                const uint8_t *sl = t33_rc_slice5(t);

                v = t33_h265_skip_bits(sl, e->reg, v);
                /* SetChnMapRoi (#99): the byte map's enables, s+0x1c8 into 0x20038 bit 1 and
                 * s+0x2ae into 0x90000 bit 6 (H265E_T32V_SliceInit 0x59298, revision 7 sums) */
                /* #2373: + the MB QP window s+0x1c4 (max, bits 13:8) / s+0x1c5 (min, bits 19:14);
                 * #2374: + the still map s+0x2ad into 0x90000 bit 12 */
                if (reg == 0x20038u)
                    v = (v & ~(2u | 0xfff00u)) | (sl[0x1c8] & 1u) << 1 | (sl[0x1c4] & 0x3fu) << 8 |
                        (sl[0x1c5] & 0x3fu) << 14;
                else if (reg == EMC_CTRL)
                    v = (v & ~(0x40u | 0x1000u)) | (sl[0x2ae] & 1u) << 6 | (sl[0x2ad] & 1u) << 12;
            }
            v = t33_h265_mq(p, reg, v);

            if (n >= T32_HERA5_LIST_MAX_PAIRS)
                return 0;
            list[2 * n] = v;
            list[2 * n + 1] = t32_hera_cmd(reg, v, i + 1 == ents);
            n++;
        }
        /* rate control: the unit targets follow the 0x40500 run (vendor
         * order; 0x40800 + 4 i, s+0x910 of them from s+0x948) */
        if (e->reg == RC_ROW_RUN_END && t33_rc_slice5(t)) {
            uint32_t units = rd32(t->rc_slice + 0x910);

            for (k = 0; k < units && k < RC_ROWS_MAX; k++) {
                uint32_t v = rd32(t->rc_slice + 0x948 + 4u * k);

                if (n >= T32_HERA5_LIST_MAX_PAIRS)
                    return 0;
                list[2 * n] = v;
                list[2 * n + 1] = t32_hera_cmd(RC_ROW_BITS + 4u * k, v, 0);
                n++;
            }
        }
    }
    return n;
}
