/*
 * OpenIMP T33 HERA v1.6 H.264 command lists (#391, planned).  See
 * openimp_t33_hera.h; register names as in openimp_t32_hera.c.
 */
#include <string.h>

#include "t32/openimp_t33_hera.h"

#if !defined(PLATFORM_T33)
#error "openimp_t33_hera.c is the PLATFORM_T33 build only"
#endif

typedef struct {
    uint32_t reg, vi, vp;               /* offset, I default, P default */
    uint16_t n;                         /* >1: a run of n (context tables) */
    uint8_t when;                       /* 1 I, 2 P, 3 both */
} T32HeraEnt;

#include "t32/openimp_t33_hera_tab.h"

#define BUF_SHARE       (1u << 31)
#define DMA_BIT30       (1u << 30)      /* set by the vendor on ODMA and JRFD */
#define JRFD_BIT27      (1u << 27)

/* ODMA: reconstruction write */
#define ODMA_CTRL       0x10004u
#define ODMA_BDYA       0x10008u
#define ODMA_BDCA       0x1000cu
#define ODMA_HDR_Y      0x10020u        /* compression headers written: Y, C */
#define ODMA_HDR_C      0x10024u
#define ODMA_SIZE_Y     0x10028u        /* I: area sizes; P: the areas' ends */
#define ODMA_SIZE_C     0x1002cu
#define ODMA_RING_Y     0x10030u        /* Y base, C base, Y beyond, C beyond */
#define ODMA_RING_END   0x1003cu
/* EFE: source, sizes, QP */
#define EFE_FRM_SIZE    0x20008u
#define EFE_RAWY        0x2000cu
#define EFE_RAWC        0x20010u
#define EFE_RAW_STRD    0x20014u
#define EFE_FRM_QP      0x2001cu
#define EFE_CPLX_QP0    0x2003cu
#define EFE_CPLX_QP1    0x20040u
#define EFE_QPG_DLT     0x20300u
#define EFE_MBQP_CFG    0x2029cu        /* MB QP clamp and map enables (rate control) */
#define EFE_ROI_INFO    0x20054u        /* ..0x20060: 16 region QP / mode bytes */
#define EFE_ROI_RECT    0x20064u        /* ..0x200a0: 16 region rectangles (MBs) */
#define EFE_QPG_ROW     0x20318u        /* ..0x2033c: QpgAI foreBackMode delta row (48 x 6 bits) */
#define EFE_ROI_EN      0x200c0u        /* one enable bit a region */
/* VMAU row rate control (revision 7, #706) */
#define RC_ROW_CFG      0x40100u        /* unit MBs - 1, enable, unit count */
#define RC_ROW_SHIFT    0x40104u
#define RC_ROW_TGT      0x40108u        /* s+0x54e; 0x40114..0x40124: s+0x552.. */
#define RC_ROW_TGT_END  0x40124u
#define RC_ROW_UNIT     0x402a0u
#define RC_ROW_UNIT2    0x402a4u
#define RC_ROW_BITS     0x40800u        /* one target a unit, s+0x568 */
#define RC_ROWS_MAX     64u
/* JRFD: reference read */
#define JRFD_CTRL       0x28004u
#define JRFD_HDR_Y      0x28008u        /* compression headers read: Y, C */
#define JRFD_HDR_C      0x2800cu
#define JRFD_REF_Y      0x28014u
#define JRFD_REF_C      0x28018u
#define JRFD_STRD       0x2801cu
#define JRFD_RING_Y     0x28020u
#define JRFD_RING_END   0x2802cu
/* MCE */
#define MCE_FRM_SIZE    0x30060u
#define MCE_FRM_STRD    0x30064u
#define MCE_BFSH_ADRY   0x30070u
#define MCE_BFSH_ADRC   0x30074u
#define MCE_END_Y       0x30078u        /* T32: BOTM_ID; v1.6: the areas' ends */
#define MCE_END_C       0x3007cu
#define MCE_RLUT_Y      0x30800u
#define MCE_RLUT_C      0x30804u
#define MCE_CTRL        0x30004u
#define MCE_BFSH_CFG    0x301c0u
/* VMAU (v1.6 at 0x40400) and its tail */
#define VMAU_FRM_SIZE   0x4040cu
#define VMAU_MD_CFG0    0x40410u
#define VMAU_MD_CFG5    0x40424u        /* bits 31:24 chroma QP offset (#784) */
#define VMAU_MD_CFG7    0x4042cu
#define VMAU_CTX        0x40448u
#define VMAU_MD_CFG10   0x40438u        /* bit 0 off on a skipped picture (#784) */
#define VMAU_MD_TAB     0x4044cu        /* mode decision table, 40 words into one register (#2300) */
#define TFM_CTRL2       0x38080u
#define MCE_CFG48       0x30048u        /* P: bit 23 off on refresh pictures (#784) */
#define DBLK_FRM_SIZE   0x50000u        /* width << 16 | height */
#define TAIL_FRM_SIZE   0x7000cu
/* SDE */
#define SDE_SL_GEOM     0x68008u
#define SDE_CFG1        0x68018u
#define SDE_CFG1_EPB    (1u << 7)       /* the core adds emulation prevention */
#define SDE_CTX_TBL     0x6a000u
/* EMC: stream and analysis outputs */
#define EMC_BS0         0x90008u
#define EMC_CPS         0x9000cu
#define EMC_BS1         0x9001cu
#define EMC_QPT         0x90028u
#define EMC_AI2         0x9002cu        /* v1.6: the AI address twice */
#define EMC_IPC         0x90030u
#define EMC_RRS0        0x90038u
#define EMC_AI          0x90050u
#define EMC_BSFULL_EN   0x9005cu
#define EMC_BSFULL_SIZE 0x90064u

static uint32_t rd32(const uint8_t *b)
{
    return (uint32_t)b[0] | (uint32_t)b[1] << 8 | (uint32_t)b[2] << 16 | (uint32_t)b[3] << 24;
}

/* the controller's slice block when it is a revision 7 one (vendor 2.0.2.1) */
static const uint8_t *t33_rc_slice(const T32HeraH264Pic *p)
{
    return p->rc_slice && p->rc_slice[0x874] == 7u ? p->rc_slice : NULL;
}

static uint32_t t33_field(const T33HeraH264Pic *t, uint32_t reg, uint32_t v, const uint8_t *st, unsigned idx)
{
    const T32HeraH264Pic *p = &t->pic;
    uint32_t w = p->width, h = p->height, mbw = w / 16u, mbh = h / 16u;
    uint32_t qp = (uint32_t)p->qp;
    const uint8_t *sl = t33_rc_slice(p);

    /* rate control: vendor 2.0.2.1 H264E_T32V_SliceInit 0x4b6c8 (revision 7
     * branch, s+0x874 == 7) takes these from the controller's slice block */
    if (sl) {
        switch (reg) {
        case EFE_FRM_QP:                /* QP (s+0x153), MB QP min s+0x155, max s+0x154 */
            return ((sl[0x18] | (uint32_t)p->chroma_qp_offset) & 0x1fu) | qp << 8 | (uint32_t)sl[0x155] << 16 | (uint32_t)sl[0x154] << 24;
        case EFE_MBQP_CFG:
            return (sl[0x52a] & 1u) << 22 | (sl[0x76f] & 0x3fu) << 16 | (sl[0x76e] & 0x3fu) << 10 |
                   (sl[0x76d] & 1u) << 9 | (sl[0x112] & 1u) << 8 | (sl[0x113] & 0xfu) << 4 |
                   (sl[0x15a] & 1u) << 3 | (sl[0x158] & 1u) << 2 | (sl[0x18c] & 1u);
        /* ROI regions (#726): s+0x54 + 7 i = enable, mode, QP, x0, x1, y0, y1 */
        case EFE_ROI_EN: {
            uint32_t m = 0;

            for (unsigned i = 0; i < 16u; i++)
                m += (uint32_t)sl[0x54 + 7u * i] << i;
            return m;
        }
        case EFE_ROI_INFO: case EFE_ROI_INFO + 4: case EFE_ROI_INFO + 8: case EFE_ROI_INFO + 0xc: {
            unsigned i0 = (reg - EFE_ROI_INFO) / 4u * 4u;
            uint32_t m = 0;

            for (unsigned i = 0; i < 4u; i++)
                m |= (((uint32_t)(sl[0x56 + 7u * (i0 + i)] & 0x3fu) << 2) + sl[0x55 + 7u * (i0 + i)]) << (8u * i);
            return m;
        }
        case RC_ROW_CFG:
            return (((rd32(sl + 0x52c) - 1u) & 0xffffu) << 4) + (sl[0x52a] & 1u) + 0x400000u +
                   ((uint32_t)sl[0x530] << 23) + ((uint32_t)sl[0x76d] << 31);
        case RC_ROW_SHIFT:
            return (sl[0x769] & 0x7fu) << 7 | (sl[0x768] & 0x7fu) | (sl[0x76b] & 7u) << 14 |
                   (sl[0x76c] & 7u) << 17 | (sl[0x534] & 7u) << 20 | (uint32_t)(sl[0x770] & 0x7fu) << 23;
        /* P-skip / intra refresh (#784, QEMU A/B vps2 and vgc vs vendor
         * 2.0.2.1): the controller's skipped picture clears s+0x42c, a
         * refresh or skipped picture s+0x2c4 */
        /* SetChnMapRoi (#99): H264E_T32V_SliceInit 0x4b6c8 revision 7 sums 0x20038 from
         * s+0x152 + s+0x159 * 2 + ..., 0x90000 from 3 + s+0x260 * 4 + .. + s+0x159 * 0x40 + ..:
         * the byte map's enable s+0x159 the controller sets while a map is in */
        /* #2373: + the picture's MB QP window s+0x156 (max, bits 13:8) / s+0x157 (min, bits 19:14);
         * #2374: + the QpgAI / still map enable s+0x112 into 0x90000 bit 12 */
        case 0x20038u:
            return (v & ~(2u | 0xfff00u)) | (sl[0x159] & 1u) << 1 | (sl[0x156] & 0x3fu) << 8 |
                   (sl[0x157] & 0x3fu) << 14;
        case 0x90000u:
            return (v & ~(0x40u | 0x1000u)) | (sl[0x159] & 1u) << 6 | (sl[0x112] & 1u) << 12;
        /* #2300: s+0x459 is the controller's motion switch, off / on with the motion level */
        case TFM_CTRL2:
            return (sl[0x458] ? 0u : 2u) | (sl[0x459] & 1u) << 5 | (sl[0x45a] & 1u) << 6 | (sl[0x45b] & 7u) << 10;
        case VMAU_MD_CFG10:
            return (v & ~1u) | (sl[0x42c] & 1u);
        case MCE_CFG48:                 /* #2375: s+0x2c4 << 18 | (s+0x2c0 & 0x3fff) << 2 */
            return rd32(sl + 0x2c4) << 18 | (rd32(sl + 0x2c0) & 0x3fffu) << 2;
        case RC_ROW_TGT:
            return rd32(sl + 0x54e);
        case RC_ROW_TGT + 0xc: case RC_ROW_TGT + 0x10: case RC_ROW_TGT + 0x14: case RC_ROW_TGT + 0x18:
        case RC_ROW_TGT_END:
            return rd32(sl + 0x552 + (reg - (RC_ROW_TGT + 0xc)));
        case RC_ROW_UNIT:
            return (rd32(sl + 0x774) & 0xffffu) + (rd32(sl + 0x778) << 16);
        case RC_ROW_UNIT2:
            return ((uint32_t)(sl[0x77c] - 1u) & 0xffu) << 16 |
                   ((((uint32_t)sl[0x77e] | (uint32_t)sl[0x77f] << 8) - 1u) & 0xffffu);
        default:
            if (reg >= EFE_ROI_RECT && reg < EFE_ROI_RECT + 0x40u && !(reg & 3u))
                return rd32(sl + 0x57 + 7u * ((reg - EFE_ROI_RECT) / 4u));
            /* #2374: the QpgAI foreBackMode delta row, s+0x205..0x234 six bits each, five
             * per word from bit 24 down (the last word three, from bit 12) */
            if (reg >= EFE_QPG_ROW && reg <= EFE_QPG_ROW + 0x24u && !(reg & 3u))
                return t32_hera_qpg_row(sl, (reg - EFE_QPG_ROW) / 4u);
            break;
        }
    }
    switch (reg) {
    case EFE_FRM_SIZE:
    case VMAU_FRM_SIZE:
    case TAIL_FRM_SIZE:
        return h << 16 | w;
    case DBLK_FRM_SIZE:
        return w << 16 | h;
    case EFE_RAWY:
        return p->src_y;
    case EFE_RAWC:
        return p->src_c;
    case EFE_RAW_STRD:
        return p->src_stride << 16 | p->src_stride;
    case EFE_FRM_QP:                    /* base QP, min 1, max 51 on I and P; chroma QP offset 4:0 */
        return ((uint32_t)p->chroma_qp_offset & 0x1fu) | qp << 8 | 1u << 16 | 51u << 24;
    case VMAU_MD_CFG5:
        /* vendor 2.0.2.1 with SetH264TransCfg 3 (QEMU t33-cache vfx job 6): 0x03000000 and
         * EFE_FRM_QP 4:0 = 3 from the IDR on */
        return (uint32_t)(uint8_t)p->chroma_qp_offset << 24;
    case EFE_CPLX_QP0:
        return t32_hera_cplx_qp(qp, 0);
    case EFE_CPLX_QP1:
        return t32_hera_cplx_qp(qp, 1);
    case EFE_QPG_DLT:
        return t32_hera_qpg_dlt(qp);
    case ODMA_CTRL:
        return (t->noshare ? 0u : BUF_SHARE) | DMA_BIT30 | h << 14 | w;
    case JRFD_CTRL:
        return (t->noshare ? 0u : BUF_SHARE) | DMA_BIT30 | JRFD_BIT27 | h << 14 | w;
    case ODMA_BDYA:                     /* I: the area's base; P: the engine's read-back */
        return p->p_frame || t->noshare ? t->recon_y : p->ring_y;
    case ODMA_BDCA:
        return p->p_frame || t->noshare ? t->recon_c : p->ring_c;
    case ODMA_HDR_Y:
        return t->hdr_wy;
    case ODMA_HDR_C:
        return t->hdr_wc;
    case ODMA_SIZE_Y:                   /* what is left to the area's end (no share: 0 - recon) */
        return p->ring_y_end - (p->p_frame || t->noshare ? t->recon_y : p->ring_y);
    case ODMA_SIZE_C:
        return p->ring_c_end - (p->p_frame || t->noshare ? t->recon_c : p->ring_c);
    case MCE_CTRL:                      /* no share: bit 26 off (vendor 06c22110 -> 02c22110) */
        return t->noshare ? v & ~(1u << 26) : v;
    case MCE_BFSH_CFG:                  /* no share: bits 18, 19 off (vendor 002c0000 -> 00200000) */
        return t->noshare ? v & ~0xc0000u : v;
    case JRFD_HDR_Y:
        return t->hdr_ry;
    case JRFD_HDR_C:
        return t->hdr_rc;
    case JRFD_REF_Y:                    /* I: the base; P: the reference's reconstruction */
        return p->p_frame ? t->ref_y : p->ring_y;
    case JRFD_REF_C:
        return p->p_frame ? t->ref_c : p->ring_c;
    case MCE_BFSH_ADRY:
        return p->p_frame ? t->ref_y : 0u;
    case MCE_BFSH_ADRC:
        return p->p_frame ? t->ref_c : 0u;
    case JRFD_STRD:
        return w << 16 | w / 2u;
    case JRFD_RING_Y: case ODMA_RING_Y: case MCE_RLUT_Y:
        return p->ring_y;
    case JRFD_RING_Y + 4: case ODMA_RING_Y + 4: case MCE_RLUT_C:
        return p->ring_c;
    case JRFD_RING_Y + 8: case ODMA_RING_Y + 8: case MCE_END_Y:
        return p->ring_y_end;
    case JRFD_RING_END: case ODMA_RING_END: case MCE_END_C:
        return p->ring_c_end;
    case MCE_FRM_SIZE:
        return (h - 1u) << 16 | (w - 1u);
    case MCE_FRM_STRD:
        return w << 16 | w;
    case VMAU_MD_CFG0:                  /* last macroblock row / column, bit 15, slice type + 1 */
        return (mbh - 1u) << 24 | (mbw - 1u) << 16 | 1u << 15 | (p->p_frame ? 2u : 1u);
    case VMAU_MD_CFG7:                  /* base QP; size_x 4, size_y 4 */
        return (qp & 0x3fu) << 17 | 0x44u;
    case VMAU_CTX:                      /* 42 states: mb_type, then mvd / cbp / ... */
        return st[idx < 10 ? (p->p_frame ? idx + 14 : idx + 3) :
                  idx < 22 ? idx - 10 + 73 : idx < 28 ? idx - 22 + 64 : idx - 28 + 40];
    case SDE_SL_GEOM:
        return mbh << 24 | mbw << 16;
    case SDE_CFG1:                      /* QP, core EPB, 8x8 transform, slice type + 1 */
        /* #2375: + two references in use (s+0x2b4) bit 6, s+0x824 bit 4 (rev 7: always 0) */
        return qp << 8 | SDE_CFG1_EPB | 1u << 5 | (p->p_frame ? 2u : 1u) |
               (sl ? (sl[0x2b4] & 1u) << 6 | (sl[0x824] & 1u) << 4 : 0u);
    case SDE_CTX_TBL:
        return t32_hera_sde_ctx(st[idx]);
    case EMC_BSFULL_EN:
        return p->section_kb ? 1u : 0u;
    case EMC_BSFULL_SIZE:
        return p->section_kb;
    case EMC_BS0:
        return p->bs0;
    case EMC_BS1:
        return p->bs1;
    case EMC_CPS: case EMC_RRS0:
        return p->cps;
    case EMC_AI: case EMC_AI2:
        return p->ai;
    case EMC_QPT:
        return p->qpt;
    case EMC_IPC:
        return p->ipc;
    }
    return v;
}

/* the stand-alone encoder's deltas (T33HeraH264Pic no8x8 / src_height, #752) */
static uint32_t t33_main_field(const T33HeraH264Pic *t, uint32_t reg, uint32_t v)
{
    if (reg == EFE_FRM_SIZE && t->src_height)
        return t->src_height << 16 | (v & 0xffffu);
    if (!t->no8x8)
        return v;
    switch (reg) {
    case 0x38004u:
        return v & ~0x28u;
    case 0x40234u:
        return v & ~(1u << 29);
    case VMAU_MD_CFG0:
        return v & ~(1u << 15);
    case SDE_CFG1:
        return v & ~(1u << 5);
    case 0x70000u:
        return v & ~(1u << 20);
    case 0x30000u:                      /* #904: vendor YuvEncode P lists 0x04042081 (bit 14 clear) */
        return v & ~(1u << 14);
    default:
        return v;
    }
}

size_t t33_hera_h264_list(const T33HeraH264Pic *t, uint32_t *list)
{
    const T32HeraH264Pic *p = t ? &t->pic : NULL;
    const size_t ents = sizeof(t33_hera_h264_tab) / sizeof(t33_hera_h264_tab[0]);
    uint8_t st[460];
    unsigned want, k, md = 0;
    size_t n = 0, i;

    if (!p || !list || !p->width || !p->height || p->width % 16u || p->height % 16u ||
        p->width > 4096u || p->height > 4096u || p->qp < 0 || p->qp > 51)
        return 0;
    t32_hera_cabac_states(p->p_frame, p->qp, st);
    want = p->p_frame ? 2u : 1u;
    for (i = 0; i < ents; i++) {
        const T32HeraEnt *e = &t33_hera_h264_tab[i];
        uint32_t def = p->p_frame ? e->vp : e->vi;

        if (!(e->when & want))
            continue;
        /* SetMultiSectionMode(0) (#784 group 3, QEMU vms0 / v5ms0 vs vendor
         * 2.0.2.1): no stop at a full section, so no second half address and
         * no BSFULL enable / size */
        if (!p->section_kb && (e->reg == EMC_BS1 || e->reg == EMC_BSFULL_EN || e->reg == EMC_BSFULL_SIZE))
            continue;
        /* SetRdBufShare(0): the vendor writes no reference look-up (#736) */
        if (t->noshare && (e->reg == MCE_RLUT_Y || e->reg == MCE_RLUT_C))
            continue;
        /* a skipped picture (RequestPskip, #784): no MCE 0x30048 (the
         * controller zeroes s+0x2c0 / 0x2c4 for it) */
        if (e->reg == MCE_CFG48 && t33_rc_slice(p) && !rd32(p->rc_slice + 0x2c0))
            continue;
        for (k = 0; k < e->n; k++) {
            uint32_t reg = e->reg == SDE_CTX_TBL ? e->reg + 4u * k : e->reg;
            uint32_t v = t33_main_field(t, e->reg, t33_field(t, e->reg, def, st, k));

            if (e->reg == VMAU_MD_TAB && t33_rc_slice(p) && md < T32_HERA_MD_WORDS)
                v = t32_hera_md_word(p->rc_slice, md++);
            if (n >= T32_HERA_LIST_MAX_PAIRS)
                return 0;
            list[2 * n] = v;
            list[2 * n + 1] = t32_hera_cmd(reg, v, i + 1 == ents);
            n++;
        }
        /* rate control: the unit targets follow the context states (vendor
         * order; 0x40800 + 4 i, s+0x530 of them from s+0x568) */
        if (e->reg == VMAU_CTX && t33_rc_slice(p)) {
            uint32_t units = rd32(p->rc_slice + 0x530);

            for (k = 0; k < units && k < RC_ROWS_MAX; k++) {
                uint32_t v = rd32(p->rc_slice + 0x568 + 4u * k);

                if (n >= T32_HERA_LIST_MAX_PAIRS)
                    return 0;
                list[2 * n] = v;
                list[2 * n + 1] = t32_hera_cmd(RC_ROW_BITS + 4u * k, v, 0);
                n++;
            }
        }
    }
    return n;
}

/*
 * The vendor's area sizes (2.0.2.1 lists at 640x368 .. 1920x1088): per
 * plane the picture's rows plus 64, plus 16 KiB (luma) / 8 KiB (chroma);
 * a header set 16 bytes per 64 x 16 block, both counts rounded up to 4
 * (chroma half of it, each part on 256 bytes).
 */
void t33_hera_ring_layout(uint32_t width, uint32_t height, T33HeraRing *r)
{
    uint32_t w = (width + 15u) & ~15u, h = (height + 15u) & ~15u;

    r->y = w * (h + 64u) + 16384u;
    r->c = r->y / 2u;
    r->hy = 16u * (((w + 63u) / 64u + 3u) & ~3u) * ((h / 16u + 3u) & ~3u);
    r->hc = (r->hy / 2u + 255u) & ~255u;  /* engine addresses: 256-byte steps */
}

uint32_t t33_hera_ring_bytes(uint32_t width, uint32_t height)
{
    T33HeraRing r;

    t33_hera_ring_layout(width, height, &r);
    return r.y + r.c + 2u * (r.hy + r.hc);
}
