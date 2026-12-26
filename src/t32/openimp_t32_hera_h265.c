/*
 * OpenIMP T32 HERA H.265 command lists (#294, planned).  See
 * openimp_t32_hera_h265.h.
 *
 * Module bases (offset >> 15) as in openimp_t32_hera.c; the HEVC blocks:
 * MD 8 (0x40000), TFM 9 (0x48000), DBLK 10, SAO 11, BC 12 (0x60000), SDE 13
 * (0x68000), IPRED 14 (0x70000), STC 15 (0x78000).  Several field layouts
 * equal the T30 Radix ones (src/t30/radix/t30_radix_cmdlist.c); the values
 * written for one picture are checked against the vendor's lists by
 * tests/t32/hera_list_test.c.
 */
#include <string.h>

#include "t32/openimp_t32_hera_h265.h"
#include "t30/radix/t30_radix_cabac.h"

typedef struct {
    uint32_t reg, vi, vp;               /* offset, I default, P default */
    uint16_t n;                         /* >1: a run of n (context states) */
    uint8_t when;                       /* 1 I, 2 P, 3 both */
    uint16_t band_i, band_p;            /* 1-based t32_hera_h265_band index, 0 none */
} T32Hera5Ent;

typedef struct {
    uint8_t qp;                         /* first QP of the run */
    uint32_t v;
} T32HeraBand;

#include "t32/openimp_t32_hera_h265_tab.h"

#define BUF_SHARE       (1u << 31)

/* BC / SDE: picture, CABAC */
#define BC_CTRL         0x60000u
#define BC_QP           0x60004u
#define BC_CTX          0x61000u
#define SDE_CTRL        0x68000u
#define SDE_SIZE        0x68004u
#define SDE_BS          0x68008u        /* the stream buffer (as EMC 0x90008) */
#define SDE_CTX         0x69000u
/* IPRED, MCE front, MD, DBLK, SAO, STC */
#define IPRED_CTX       0x70004u
#define IPRED_SIZE      0x7000cu
#define MCE_CTRL        0x30000u
#define MCE_FRM_SIZE    0x30060u
#define MCE_FRM_STRD    0x30064u
#define MCE_BFSH_ADRY   0x30070u
#define MCE_BFSH_ADRC   0x30074u
#define MCE_BOTM_ID     0x30078u
#define MCE_RLUT_Y      0x30800u
#define MCE_RLUT_C      0x30804u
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
/* EFE */
#define EFE_CTRL        0x20000u
#define EFE_FRM_SIZE    0x20008u
#define EFE_RAWY        0x2000cu
#define EFE_RAWC        0x20010u
#define EFE_RAW_STRD    0x20014u
#define EFE_FRM_QP      0x2001cu
#define EFE_CPLX_QP0    0x2003cu
#define EFE_CPLX_QP1    0x20040u
#define EFE_ROI_INFOA   0x20054u
#define EFE_ROI_INFOD   0x20060u
/* JRFD, ODMA */
#define JRFD_CTRL       0x28004u
#define JRFD_REF_Y      0x28014u
#define JRFD_REF_C      0x28018u
#define JRFD_RING_Y     0x28020u
#define JRFD_RING_END   0x2802cu
#define ODMA_CTRL       0x10004u
#define ODMA_BDYA       0x10008u
#define ODMA_BDCA       0x1000cu
#define ODMA_RING_Y     0x10030u
#define ODMA_RING_END   0x1003cu
/* EMC */
#define EMC_CTRL        0x90000u
#define EMC_BS0         0x90008u
#define EMC_CPS         0x9000cu
#define EMC_AI          0x90018u
#define EMC_BS1         0x9001cu
#define EMC_A24         0x90024u
#define EMC_QPT         0x90028u
#define EMC_A2C         0x9002cu
#define EMC_AI_PREV     0x90034u
#define EMC_RRS0        0x90038u
#define EMC_AI2         0x90050u
#define EMC_BSFULL_EN   0x9005cu
#define EMC_BSFULL_SIZE 0x90064u
/* MD row rate control, revision 6 (#720; the T33 revision 7 one: #714) */
#define RC_ROW_CFG      0x40100u        /* unit CTUs - 1, enable, unit count */
#define RC_ROW_SHIFT    0x40104u
#define RC_ROW_TGT      0x40108u        /* s+0x916; 0x40114..0x40124: s+0x91a.. */
#define RC_ROW_TGT_END  0x40124u        /* the unit targets follow */
#define RC_ROW_BITS     0x40900u        /* one target a unit, s+0x948 */
#define RC_ROWS_MAX     128u            /* s+0x948..0xb47 */
#define EFE_ROI_RECT    0x20064u        /* ..0x200a0: 16 region rectangles (MBs) */
#define EFE_ROI_EN      0x200c0u        /* one enable bit a region */
#define EFE_MBQP_CFG    0x2029cu        /* MB QP clamp and row enable (rate control fields) */
#define EFE_MBQP_RC     (1u << 22 | 0x3fu << 16 | 0x3fu << 10 | 1u << 9)

/*
 * The vendor's context order: per list position the index into the T30
 * Radix HEVC context set (t30_radix_cabac_init, 156 states); found by
 * matching the vendor's I and P lists at QP 0..51 (contexts equal at every
 * slice type and QP may stand for each other).  SDE (152): the set in order,
 * states 24 / 25 (equal) moved to the end.
 */
static const uint8_t bc_ctx[145] = {
      0,   1,   2,   3,   4,   5,   6,   7,   8,   9,  12,  13,
     14,  19,  20,  21,  22,  23,  26,  27, 150,  24,  37,  34,
     35,  36,  28,  29,  30,  31,  32,  33,  16,  38,  39,  84,
     85,  86,  87,  88,  89,  90,  91,  92,  93,  94,  95,  96,
     97,  98, 102, 103, 104, 105, 106, 107, 108, 109, 110, 111,
    112, 113, 114, 115, 116,  42,  43,  44,  45,  46,  47,  48,
     49,  50,  51,  52,  53,  54,  55,  56,  57,  58,  59,  60,
     61,  62,  63,  64,  65,  66,  67,  68, 120, 121, 122, 123,
    124, 125, 126, 127, 128, 129, 130, 131, 132, 133, 134, 135,
    144, 145, 146, 147,  40,  41,  99, 100, 101, 117, 118, 119,
     69,  70,  71,  72,  73,  74,  75,  76,  77,  78,  79,  80,
     81,  82,  83, 136, 137, 138, 139, 140, 141, 142, 143, 148,
    149
};

static uint32_t al256(uint32_t v)
{
    return (v + 255u) & ~255u;
}

static uint32_t work_units(uint32_t width, uint32_t height)
{
    return ((width + 31u) / 32u) * ((height + 31u) / 32u);
}

uint32_t t32_hera_h265_work_size(uint32_t width, uint32_t height)
{
    uint32_t n32 = work_units(width, height);

    return al256(n32 * 0x60u) + 4u * al256(n32 * 0x10u) + al256(n32 * 4u);
}

uint32_t t32_hera_h265_work_fill(T32HeraH265Pic *p, uint32_t pa, uint8_t *va, uint32_t size,
                                 const uint8_t *tab, const uint32_t *off, uint32_t span, uint32_t wrote,
                                 uint32_t *n)
{
    static const uint8_t per[4] = { 0x10, 4, 0x10, 0x10 };      /* bytes a unit, T65_TAB_GDR .. _MCE */
    uint32_t n32 = work_units(p->width, p->height), a16 = al256(n32 * 0x10u), a60 = al256(n32 * 0x60u);
    uint32_t o[5], first = 0, end = 0, i;

    /* the controller's order (T65_TAB_*): GDR, ROI QP, AI, motion search, 0x90018 */
    o[0] = a60;
    o[1] = a60 + a16;
    o[2] = o[1] + al256(n32 * 4u);
    o[4] = o[2];
    o[3] = o[4] + a16;
    if (tab && off && span && span <= size) {
        for (i = 0; i < 5; i++)
            o[i] = off[i];
        for (i = 0; va && i < 4; i++) {
            uint32_t len = per[i] * n32;

            if (!(wrote >> i & 1u) || o[i] > span || len > span - o[i])
                continue;
            memcpy(va + o[i], tab + o[i], len);
            first = !end || o[i] < first ? o[i] : first;
            end = o[i] + len > end ? o[i] + len : end;
        }
    }
    *n = end - first;
    p->aux[T32_HERA5_CPS] = pa;
    p->aux[T32_HERA5_A24] = pa + o[0];
    p->aux[T32_HERA5_QPT] = pa + o[1];
    p->aux[T32_HERA5_AI] = pa + o[2];
    p->aux[T32_HERA5_A2C] = pa + o[3];
    p->ai_m = pa + o[4];
    return first;
}

static uint32_t band(unsigned b, int qp, uint32_t def)
{
    const T32HeraBand *t;

    if (!b)
        return def;
    t = &t32_hera_h265_band[b - 1];
    while (t[1].qp != 0 && (int)t[1].qp <= qp)
        t++;
    return t->v;
}

static uint32_t rd32(const uint8_t *b)
{
    return (uint32_t)b[0] | (uint32_t)b[1] << 8 | (uint32_t)b[2] << 16 | (uint32_t)b[3] << 24;
}

/* the controller's slice block when it is a revision 6 one (vendor 2.2.0) */
static const uint8_t *rc_slice6(const T32HeraH265Pic *p)
{
    return p->rc_slice && p->rc_slice[0xdbc] == 6u ? p->rc_slice : NULL;
}

/* rate control: vendor 2.2.0 H265E_T32V_SliceInit (revision 6 branch,
 * s+0xdbc == 6) takes these from the controller's slice block; 1 when @reg
 * is one of them */
static int h265_rc_field(const uint8_t *sl, uint32_t reg, uint32_t *v)
{
    /* ROI regions (#734, vendor 2.2.0 H265E_T32V_SliceInit): s+0x55 + 7 i = enable, mode, QP, x0, x1, y0, y1 */
    if (reg >= EFE_ROI_RECT && reg < EFE_ROI_RECT + 0x40u && !(reg & 3u)) {
        *v = rd32(sl + 0x58 + 7u * ((reg - EFE_ROI_RECT) / 4u));
        return 1;
    }
    if (reg >= EFE_ROI_INFOA && reg <= EFE_ROI_INFOD && !(reg & 3u)) {
        unsigned i0 = (reg - EFE_ROI_INFOA) / 4u * 4u;

        *v = 0;
        for (unsigned i = 0; i < 4u; i++)
            *v += ((uint32_t)(sl[0x57 + 7u * (i0 + i)] & 0x3fu) << 2 | (sl[0x56 + 7u * (i0 + i)] & 3u)) << (8u * i);
        return 1;
    }
    if (reg >= 0x40400u && reg <= 0x4047cu) {  /* #977: 32 refresh mask words from s+0x430 (H265E_T32V_SliceInit) */
        *v = rd32(sl + 0x430 + (reg - 0x40400u));
        return 1;
    }
    switch (reg) {
    case 0x20038u:      /* #977: bit 1 the ROI QP table on (s+0x1c8, H265E_T32V_SliceInit revision 6) */
        *v = (*v & ~2u) | (sl[0x1c8] & 1u) << 1;
        return 1;
    case EFE_FRM_QP:    /* #977: max s+0x1c2, min +0x1c3, QP +0x1c1, +0xbf9 (H265E_T32V_SliceInit 0x5xxxx: 0x8002001c) */
        *v = (uint32_t)sl[0x1c2] << 24 | (uint32_t)sl[0x1c3] << 16 | (uint32_t)sl[0x1c1] << 8 | sl[0xbf9];
        return 1;
    case EFE_ROI_EN:
        *v = 0;
        for (unsigned i = 0; i < 16u; i++)
            *v += (uint32_t)(sl[0x55 + 7u * i] & 1u) << i;
        return 1;
    case EFE_MBQP_CFG:                  /* the rate-control fields and the ROI enable (s+0x1c9) */
        /* #977: + bit 8 the SMART / QpgAI still map (s+0x172) and its level s+0x173 (bits 4..7),
         * H265E_T32V_SliceInit revision 6 (0x8002029c) */
        *v = (*v & ~(EFE_MBQP_RC | 1u << 8 | 0xf0u | 1u << 3)) | (sl[0x90a] & 1u) << 22 | (sl[0xb4f] & 0x3fu) << 16 |
             (sl[0xb4e] & 0x3fu) << 10 | (sl[0xb4d] & 1u) << 9 | (sl[0x172] & 1u) << 8 | (sl[0x173] & 0xfu) << 4 |
             (sl[0x1c9] & 1u) << 3;
        return 1;
    case RC_ROW_CFG:
        *v = (uint32_t)sl[0x910] << 23 | (sl[0x90a] & 1u) | 0x500000u | ((rd32(sl + 0x90c) - 1u) & 0xffffu) << 4;
        *v += (uint32_t)sl[0xb4d] << 31;
        return 1;
    case RC_ROW_SHIFT:
        *v = (sl[0xb49] & 0x1fu) << 5 | (sl[0xb48] & 0x7fu) | (sl[0xb4a] & 0x1fu) << 10 | (sl[0xb4c] & 7u) << 15 |
             (sl[0xb4b] & 7u) << 18 | (sl[0x914] & 7u) << 21;
        return 1;
    case RC_ROW_TGT:
        *v = rd32(sl + 0x916);
        return 1;
    case RC_ROW_TGT + 0xc: case RC_ROW_TGT + 0x10: case RC_ROW_TGT + 0x14: case RC_ROW_TGT + 0x18:
    case RC_ROW_TGT_END:
        *v = rd32(sl + 0x91a + (reg - (RC_ROW_TGT + 0xc)));
        return 1;
    }
    return 0;
}

/* SetH265TransCfg chroma QP offset c (-12..12, cb = cr): the vendor lists carry it in the loop filter / SAO / DMA words (T33 2.0.2.1
 * QEMU v265t / v265n, #784; T32 2.2.0 QEMU apitest t33e1 + trace sample 2026-11-28 #99: 0x38004 0x0306xxxx and 0x48004 0x03xxxxxx
 * against none at c 3, equal rule): c 3 -> 0x38004 +0x03060000, 0x4001c +3, 0x50004 +0x03000000 */
static uint32_t h265_cqp(int c, uint32_t reg, uint32_t v)
{
    if (!c)
        return v;
    switch (reg) {
    case 0x38004u:
        return v | ((uint32_t)c & 0x7fu) << 24 | ((uint32_t)(2 * c) & 0xffu) << 16;
    case 0x4001cu:
        return v | ((uint32_t)c & 0x1fu);
    case 0x48004u:
        return v | ((uint32_t)c & 0xffu) << 20;
    case 0x50004u:
        return v | ((uint32_t)c & 0xfu) << 24;
    }
    return v;
}

/* #977 RequestPskip (revision 6): the bits of the controller's skipped picture; vendor 2.2.0
 * H265E_T32V_SliceInit reads the same slice bytes as the T33 one (openimp_t33_hera_h265.c
 * t33_h265_skip_bits: 0x20020 s+0xe0 / +0xe4, 0x20304 s+0x4b0 / +0x4b3, 0x30000 s+0x422, 0x40020
 * s+0x4b1 / +0x4b2, 0x40164 s+0x4b5, 0x40234 s+0x4c8 / +0x4ca / +0x4cc, 0x40240 s+0x513, 0x40284
 * s+0x536 / +0x535); only these bits, the rest stays the list's */
static uint32_t h265_skip_bits(const uint8_t *sl, uint32_t reg, uint32_t v)
{
    switch (reg) {
    case 0x20020u:
        return (v & 0xffu) | ((uint32_t)sl[0xe0] | (uint32_t)sl[0xe1] << 8) << 16 | (uint32_t)sl[0xe4] << 8;
    case 0x20304u:
        return (v & ~0xf0u) | (sl[0x4b0] & 1u) << 7 | (sl[0x4b3] & 7u) << 4;
    case 0x30000u:
        return (v & ~(1u << 16)) | (sl[0x422] & 1u) << 16;
    case 0x40020u:
        return (v & ~3u) | (sl[0x4b1] & 1u) << 1 | (sl[0x4b2] & 1u);
    case 0x40164u:
        return (v & ~(1u << 19)) | (sl[0x4b5] & 1u) << 19;
    case 0x40234u:
        return (v & 0x1fffffffu) | (sl[0x4c8] & 1u) << 29 | (sl[0x4ca] & 1u) << 30 | (uint32_t)(sl[0x4cc] & 1u) << 31;
    case 0x40240u:
        return (v & 0x7fffffffu) | (uint32_t)(sl[0x513] & 1u) << 31;
    case 0x40284u:
        return (v & ~(1u << 18 | 1u)) | (sl[0x536] & 1u) << 18 | (sl[0x535] & 1u);
    }
    return v;
}

static uint32_t h265_field(const T32HeraH265Pic *p, uint32_t reg, uint32_t v, const uint8_t *st,
                           unsigned idx)
{
    uint32_t w = p->width, h = p->height, h16 = (h + 15u) & ~15u, qp = (uint32_t)p->qp;
    uint32_t ctb_w = (w + 63u) / 64u, ctb_h = (h + 63u) / 64u, rs = t32_hera_ring_stride(w);
    uint32_t ft = p->p_frame ? 1u : 2u;     /* HEVC slice type */
    const uint8_t *sl = rc_slice6(p);
    uint32_t rc = v;

    if (sl && h265_rc_field(sl, reg, &rc))
        return rc;

    switch (reg) {
    case BC_CTRL:                       /* cu_qp_delta, slice type, size in 8x8 units */
        return 1u << 30 | 1u << 21 | 1u << 20 | ft << 18 | ((h / 8u - 1u) & 0x1ffu) << 9 |
               ((w / 8u - 1u) & 0x1ffu);
    case BC_QP:                         /* two merge candidates, QP */
        return 2u << 7 | qp << 1;
    case BC_CTX:
        return st[bc_ctx[idx]];
    case SDE_CTRL:                      /* dqp depth 2, bit 23, QP, dqp, slice type, start */
        return 2u << 18 | 1u << 23 | qp << 7 | 1u << 4 | ft << 2 | 1u;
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
        return 0xb001c815u | qp << 20;
    case STC_SIZE:
        return (h & 0x1fffu) << 13 | (w & 0x1fffu);
    case STC_CTB:
        return 0x55u << 24 | (ctb_h & 0xffu) << 8 | (ctb_w & 0xffu);
    case STC_CTX:
        return 1u << 31 | st[152];
    case EFE_CTRL:                      /* P adds the reference read; after a P the AI read */
        return !p->p_frame ? 0x2816u : p->after_p ? 0x2c1eu : 0x281eu;
    case EFE_RAWY:
        return p->src_y;
    case EFE_RAWC:
        return p->src_c;
    case EFE_RAW_STRD:
        return p->src_stride << 16 | p->src_stride;
    case EFE_FRM_QP:                    /* max, min, QP, QP x 4: the first picture QP..QP, then 1..51 */
        return (p->first ? (qp ? qp : 1u) * 0x101u : 51u << 8 | 1u) << 16 | qp << 8 | qp << 2;
    case EFE_CPLX_QP0:
        return t32_hera_cplx_qp(qp, 0);
    case EFE_CPLX_QP1:
        return t32_hera_cplx_qp(qp, 1);
    case EFE_ROI_INFOA: case EFE_ROI_INFOA + 4: case EFE_ROI_INFOA + 8: case EFE_ROI_INFOD:
        return t32_hera_roi_info(p->qp);
    case MCE_CTRL:
        return 0xfc000001u | (p->after_p ? 1u << 11 : 0u);
    case MCE_FRM_STRD:
        return rs << 16 | rs;
    case MCE_RLUT_Y:                    /* no share: the reconstruction (vendor 2.2.0, QEMU, #99 row 37) */
        return p->noshare ? p->recon_y : p->ring_y;
    case MCE_RLUT_C:
        return p->noshare ? p->recon_c : p->ring_c;
    case MCE_BFSH_ADRY:
        return p->ref_y;
    case MCE_BFSH_ADRC:
        return p->ref_c;
    case MCE_BOTM_ID:                   /* 64-row units from the reference to the ring's end, - 1 */
        if (p->noshare)
            return 0x3fu;
        return (p->ring_y_end - p->ref_y) / rs / 64u - 1u;
    case JRFD_CTRL:
        return (p->noshare ? 0u : BUF_SHARE) | h16 << 14 | w;
    case ODMA_CTRL:
        return (p->noshare ? 0u : BUF_SHARE) | h << 14 | w;
    case JRFD_REF_Y:                    /* an I list names the ring's base */
        return p->p_frame ? p->ref_y : p->ring_y;
    case JRFD_REF_C:
        return p->p_frame ? p->ref_c : p->ring_c;
    case JRFD_RING_Y: case ODMA_RING_Y:
        return p->ring_y;
    case JRFD_RING_Y + 4: case ODMA_RING_Y + 4:
        return p->ring_c;
    case JRFD_RING_Y + 8: case ODMA_RING_Y + 8:
        return p->ring_y_end;
    case JRFD_RING_END: case ODMA_RING_END:
        return p->ring_c_end;
    case ODMA_BDYA:
        return p->recon_y;
    case ODMA_BDCA:
        return p->recon_c;
    case EMC_CTRL:      /* #977: bit 9 the slice's ROI QP map (s+0x2ae, H265E_T32V_SliceInit revision 6) */
        return (!p->p_frame ? 0x107u : p->after_p ? 0x3147u : 0x2147u) |
               (sl ? (sl[0x2ae] & 1u) << 9 | (sl[0x2ad] & 1u) << 15 : 0u);     /* + the still map (s+0x2ad) */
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
        return !p->after_p ? 0u : p->ai_m ? p->ai_m : p->aux[T32_HERA5_AI];
    case EMC_A2C:
        return p->aux[T32_HERA5_A2C];
    }
    return v;
}

/*
 * #2396: IMP_Encoder_SetMotionQuality (enable 1, SetMotionQualityEnable before CreateChn), vendor
 * 2.2.0 H.265 P lists from the next IDR on (QEMU -M ingenic-t32 640x368, audit issue2396 mqb265v vs
 * mqc265v, the same sequence with SetMotionQuality enable 0): 0x20000 bit 14 set, 0x30000 bit 27
 * clear, 0x30040 0x073a5049, 0x30048 0x00e00300 (H265E_T32V_SliceInit revision 6: s+0x3d8 << 18 |
 * (s+0x3d6 & 0x3fff) << 2, mce ? 0x38 / 0xc0 : 0x20 / 0x40), 0x90000 bit 10; nothing else.
 * (The T33 2.0.2.1 set differs: 0x301c4.. and 0x90000 bit 7, t33_h265_mq.)
 */
static uint32_t h265_mq(const T32HeraH265Pic *p, uint32_t reg, uint32_t v)
{
    if (!p->motion_quality || !p->p_frame)
        return v;
    switch (reg) {
    case 0x20000u:
        return v | 1u << 14;
    case 0x30000u:
        return v & ~(1u << 27);
    case 0x30040u:
        return 0x073a5049u;
    case 0x30048u:
        return 0x00e00300u;
    case 0x90000u:
        return v | 1u << 10;
    default:
        return v;
    }
}

size_t t32_hera_h265_list(const T32HeraH265Pic *p, uint32_t *list)
{
    static const size_t ents = sizeof(t32_hera_h265_tab) / sizeof(t32_hera_h265_tab[0]);
    uint8_t st[T30_RADIX_CABAC_CONTEXTS];
    unsigned want, i, k;
    size_t n = 0;

    if (!p || !list || p->width < 256u || p->height < 64u || p->width % 16u || p->height % 8u ||
        p->width > 4096u || p->height > 2304u || p->qp < 0 || p->qp > 51)
        return 0;
    t30_radix_cabac_init(st, p->p_frame ? 1 : 2, p->qp);
    want = p->p_frame ? 2u : 1u;
    for (i = 0; i < ents; i++) {
        const T32Hera5Ent *e = &t32_hera_h265_tab[i];
        uint32_t def = p->p_frame ? band(e->band_p, p->qp, e->vp) : band(e->band_i, p->qp, e->vi);

        if (!(e->when & want))
            continue;
        for (k = 0; k < e->n; k++) {
            uint32_t reg = e->n > 1 ? e->reg + 4u * k : e->reg;
            uint32_t v = h265_cqp(p->chroma_qp_offset, e->reg, h265_field(p, e->reg, def, st, k));

            if (rc_slice6(p))
                v = h265_skip_bits(rc_slice6(p), e->reg, v);
            v = h265_mq(p, reg, v);
            if (n >= T32_HERA5_LIST_MAX_PAIRS)
                return 0;
            list[2 * n] = v;
            list[2 * n + 1] = t32_hera_cmd(reg, v, i + 1 == ents);
            n++;
        }
        /* rate control: the unit targets follow 0x40124 (vendor order;
         * 0x40900 + 4 i, s+0x910 of them from s+0x948) */
        if (e->reg == RC_ROW_TGT_END && rc_slice6(p)) {
            uint32_t units = rd32(p->rc_slice + 0x910);

            for (k = 0; k < units && k < RC_ROWS_MAX; k++) {
                uint32_t v = rd32(p->rc_slice + 0x948 + 4u * k);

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
