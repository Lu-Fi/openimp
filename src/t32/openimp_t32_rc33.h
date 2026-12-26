/*
 * OpenIMP T32 H.264 rate control, eprc T33 revision (#295, planned).
 *
 * The vendor 2.2.0 encoder (i264e) drives the controller through its
 * parameter block: i264e_param_default fills it, i264e_ratecontrol_init
 * copies it into the controller block (+0x360) and runs
 * eprc_default_set_H264_T33 / JZ_VPU_RC_VIDEO_CFG_H264_T33,
 * i264e_ratecontrol_start / _end / _is_reenc wrap FRAME_START / FRAME_END.
 * This layer reimplements those four i264e functions on the arena of
 * eprc_t33_mem.h, so the controller (src/eprc/eprc_t33_h264.c) sees the
 * same memory as under the vendor encoder.  Platform neutral: no hardware
 * access (the per-row HERA statistics the vendor reads after an IDR are
 * passed in, zero by default).
 */
#ifndef OPENIMP_T32_RC33_H
#define OPENIMP_T32_RC33_H

#include <stdint.h>
#include "eprc/eprc_t33.h"

/* i264e parameter block offsets (vendor 2.2.0) */
enum {
    T33P_REV = 0x4,             /* engine revision: 6 HERA (T32), 7 */
    T33P_GOP = 0x2c,
    T33P_WIDTH = 0x3c,
    T33P_HEIGHT = 0x40,
    T33P_MODE = 0xdc,           /* 0 FIXQP 1 CBR 2 VBR 3 SMART 4 CVBR 5 AVBR */
    T33P_FIX_IQP = 0xe0,
    T33P_FIX_PQP = 0xe4,
    T33P_MIN_QP = 0xec,
    T33P_MAX_QP = 0xf0,
    T33P_INIT_QP = 0xf8,        /* -1: none */
    T33P_MAX_IQP = 0xfc,
    T33P_MIN_IQP = 0x100,
    T33P_KBPS = 0x110,
    T33P_LONG_MAX_KBPS = 0x178, /* CVBR */
    T33P_LONG_MIN_KBPS = 0x17c,
    T33P_FPS_NUM = 0x2a4,
    T33P_FPS_DEN = 0x2a8,
};

#define T33_RC_STATS 48         /* engine statistics after each picture (vendor read list) */

/* Run-time changes (vendor IMP_Encoder_SetChnBitRate / _SetChnQpBounds /
 * _SetChnQpBoundsPerFrame / _SetChnMaxPictureSize -> i264e_set_param 0x11..
 * 0x14 -> i264e_reconfig_*_set): flags of the handle word +0x26cc, taken at
 * the next IDR by i264e_idr_reconfig, which copies them into the parameter
 * block, runs i264e_validate_parameters and, these four needing no
 * i264e_ratecontrol_init, a second i264e_ratecontrol_start for the IDR. */
#define T33_SET_BITRATE  0x20000u       /* P+0x110 <- kbps (+0x2b54) */
#define T33_SET_QPBOUND  0x40000u       /* P+0xf0 / +0xec <- max / min QP (+0x2b34 / +0x2b38) */
#define T33_SET_IQPBOUND 0x80000u       /* P+0xfc / +0x100 <- max / min I QP; FIXQP: P+0xe0 / +0xe4 <- max I / max P */
#define T33_SET_PICSIZE  0x100000u      /* P+0x158 / +0x15c <- max I / P picture size, kbit (+0x2bc4 / +0x2bc8) */
typedef struct {
    uint32_t flags;
    uint32_t kbps;
    uint32_t max_qp, min_qp;
    uint32_t max_iqp, min_iqp, max_pqp, min_pqp;
    uint32_t pic_i, pic_p;
} T33Pending;

typedef struct {
    E33 X;
    uint8_t *mem;               /* region 0: parameter block, encoder blocks, slice block, maps */
    uint8_t *state;             /* region 1: the controller's state block (its calloc) */
    uint8_t tpl[0x228];         /* region 2: the vendor's md_ctrl_set global the controller patches */
    uint32_t n;                 /* pictures since init */
    int qp;                     /* QP of the last FRAME_START */
    int type;                   /* picture type of the last FRAME_START (2 IDR) */
    int mb_flags;               /* the MB map carried flags at the last FRAME_START */
    T33Pending pend;            /* run-time changes for the next IDR */
    uint32_t umap, umap_n;      /* region 0: the SetChnMapRoi copy (T32, #977) */
    uint32_t qmap, qmap_n;      /* region 0: the SetChnQpgAI copy (T32, #977) */
} T32Rc33;

/* Arena and i264e_param_default for a @width x @height channel; the caller
 * then sets the parameters (t32_rc33_set) and calls t32_rc33_init.
 * 0, -1 on allocation failure. */
int t32_rc33_open(T32Rc33 *c, uint32_t width, uint32_t height);
/* the parameter words the controller reads (host test: IMP mapping vs vendor) */
unsigned t32_rc33_param_words(const uint16_t **words);
void t32_rc33_close(T32Rc33 *c);
/* a 32-bit / 8-bit word of the i264e parameter block */
void t32_rc33_set(T32Rc33 *c, uint32_t off, uint32_t v);
/* #977: the SetChnMapRoi map of @size bytes into the parameter block (P+0x250..0x258) */
void t32_rc33_set_map(T32Rc33 *c, const uint8_t *map, uint32_t size);
/* #977: SetChnQpgAIEnable (@on) and the SetChnQpgAI map (P+0x25c, 0x260..0x26d) */
void t32_rc33_set_qpgai(T32Rc33 *c, int on, const uint8_t *map, uint32_t size, uint32_t w, uint32_t h,
                        uint8_t fore, uint8_t mark);
void t32_rc33_set8(T32Rc33 *c, uint32_t off, uint8_t v);
uint32_t t32_rc33_get(T32Rc33 *c, uint32_t off);
/* i264e_validate_parameters: the clamps of the words the controller reads */
void t32_rc33_validate(T32Rc33 *c);
/* i264e_set_param @id (0x11 bit rate {target, max}: the target in CBR, else
 * the max; 0x12 QP bounds {max, min}; 0x13 per-picture QP bounds {max I, min I,
 * max P, min P}; 0x14 max picture sizes {I, P}) for the next IDR; 0, -1 for
 * another id */
int t32_rc33_set_param(T32Rc33 *c, unsigned id, const uint32_t *a);
/* i264e_idr_reconfig's copy of the pending changes into the parameter block
 * (no clamps); the flags it took */
uint32_t t32_rc33_take_pending(T32Rc33 *c, const T33Pending *p);
/* i264e_ratecontrol_init (controller defaults, parameter copy, VIDEO_CFG) */
void t32_rc33_init(T32Rc33 *c);
/* the per-picture motion mode (F+0x164): i264e_update_fenc sets 2, the
 * unicorn reference runs leave 0 */
void t32_rc33_set_motion(T32Rc33 *c, uint8_t mode);
/* the picture's intra-refresh fields (i264e_update_fenc 0x6ff80 from the
 * picture parameters: F+0x151 gate, 0x152 request, 0x153 enable, 0x154
 * request frames, 0x158 frames, 0x15c cycle), taken by the next start */
void t32_rc33_set_gdr(T32Rc33 *c, uint8_t gate, uint8_t req, uint8_t en, uint32_t req_frames, uint32_t frames,
                      uint32_t cycle);
/* the picture's P-skip fields (i264e_update_fenc 0x6ff80: F+0x160 threshold,
 * 0x165 enable, 0x166 request, 0x168 max frames), taken by the next start */
void t32_rc33_set_pskip(T32Rc33 *c, uint32_t thr, uint8_t en, uint8_t req, uint32_t max_frames);
/* i264e_ratecontrol_start for the picture @since_idr pictures after the
 * last IDR (0: IDR): the picture QP, -1 when the controller's picture type
 * does not match (the vendor logs and keeps the last QP).  At an IDR with
 * pending changes it goes on as i264e_idr_reconfig does: the changes into the
 * parameter block, the clamps, the second start (its QP). */
int t32_rc33_start(T32Rc33 *c, uint32_t since_idr);
/* i264e_ratecontrol_is_reenc after the picture (no re-encoding): coded size
 * in bytes, @stats the T33_RC_STATS engine statistics or NULL */
void t32_rc33_end(T32Rc33 *c, uint32_t bytes, const uint32_t *stats);

/* The HERA revision of the parameter block (P+0x4): vendor libimp 2.0.2.1
 * EncoderInit sets 7 when system_get_cpu_type() is 1 (system_init: T33 cpu
 * ids 0xd..0x14), else 6 (T32); i264e_ratecontrol_init maps the HERA
 * window at 0x13220000 (7) or 0x13240000 (6) (openimp #706). */
#ifdef PLATFORM_T33
#define T33_RC_HERA_REV 7u
#else
#define T33_RC_HERA_REV 6u
#endif

/* Per-row coded sizes vendor i264e_ratecontrol_is_reenc reads:
 * - revision 6, after an IDR: row i by writing 0x13240804 + 8 i to
 *   0x13240044 and reading 0x13240804 + 8 i;
 * - revision 7, after every picture: words j = 0 .. 2 n - 1 (n 64-line rows,
 *   halved above 2048 lines; row = (word 2k+1 & 0x3fff) << 14 | (word 2k &
 *   0x3fff)), word j by writing 4 j to 0x132203b0 and reading 0x13220400 + 4 j.
 * t32_rc33_idr_rows gives the words the picture in work needs (0: none),
 * t32_rc33_row_regs their select / read addresses, t32_rc33_end_rows takes
 * them. */
#define T33_RC_ROWS 64
#define T33_HERA_ROW_SEL 0x13240044u
#define T33_HERA_ROW(i) (0x13240804u + 8u * (uint32_t)(i))
#define T33_HERA7_ROW_SEL 0x132203b0u
#define T33_HERA7_ROW(j) (0x13220400u + 4u * (uint32_t)(j))
unsigned t32_rc33_idr_rows(T32Rc33 *c);
void t32_rc33_row_regs(T32Rc33 *c, unsigned j, uint32_t *sel, uint32_t *sel_val, uint32_t *reg);
void t32_rc33_end_rows(T32Rc33 *c, uint32_t bytes, const uint32_t *stats, const uint32_t *rows, unsigned nrows);

/* The slice block the controller fills at every FRAME_START (vendor
 * VPI_set_sliceinfo into the encoder's rc memory H+0xf9c, which
 * hwicodec_pf_h264e_t32v_enc copies and H264E_T32V_SliceInit turns into the
 * HERA command list): T33_SLICE_BYTES bytes in the vendor layout. */
#define T33_SLICE_BYTES 0x878u
const uint8_t *t32_rc33_slice(T32Rc33 *c);

/* The per-MB maps the slice block points at, as the controller left them
 * after FRAME_START (NULL with *len 0 when the picture does not use it):
 * T33_MAP_SMART (s+0x24c, a byte a MB, on with s+0x159), T33_MAP_ROI (s+0x254,
 * 16 bytes per 4 MBs, on with s+0x112), T33_MAP_MB (s+0x250, 16 bits a MB:
 * intra-refresh / forced-intra flags; given while the controller writes
 * flags and once more after it cleared them). */
enum { T33_MAP_SMART, T33_MAP_ROI, T33_MAP_MB };
const uint8_t *t32_rc33_map(T32Rc33 *c, int which, uint32_t *len);

/* ------------------------------------------------------------------ H.265
 *
 * The vendor 2.2.0 H.265 encoder (i265e) drives the H.265 build of the
 * controller (src/eprc/eprc_t33_h265.c) from its rate-control block in the
 * encoder handle (H+0x2030, the controller block at +0x58):
 * I265eRatectrl_rcInit after I265e_configure, _rcStart / _rcEnd around every
 * picture.  t32_rc65_* reimplement those three on the same arena layout
 * (handle, current picture, statistics list, slice block, maps and VPU
 * buffers) and the parts of i265e_param_default / I265e_configure the rate
 * control reads.  The controller patches two words of a vendor .data table
 * (cnst_pmd_qp_thrd+8 / +0xa at 0x2014b4 / 0x2014b6) and reads them back:
 * region 2 of the arena (one copy per channel; the vendor's is one per
 * process). */

/* i265e parameter block offsets (vendor 2.2.0, 0x378 bytes) */
enum {
    T65P_REV = 0x4,             /* 6 HERA (T32), 7 */
    T65P_FPS_NUM = 0x18,
    T65P_FPS_DEN = 0x1c,
    T65P_GOP = 0x20,
    T65P_WIDTH = 0x2c,
    T65P_HEIGHT = 0x30,
    T65P_MODE = 0x48,           /* 0 FIXQP 1 CBR 2 VBR 3 SMART 4 CVBR 5 AVBR */
    T65P_FIX_IQP = 0x4c,
    T65P_FIX_PQP = 0x50,
    T65P_INIT_QP = 0x5c,
    T65P_KBPS = 0x60,
    T65P_MAX_QP = 0xac,
    T65P_MAX_IQP = 0xb0,
    T65P_MIN_QP = 0xb4,
    T65P_MIN_IQP = 0xb8,
    T65P_LONG_MAX_KBPS = 0xfc,  /* CVBR */
    T65P_LONG_MIN_KBPS = 0x100,
    T65P_SKIP_TYPE = 0x1ac,     /* attrHSkip.skipType */
    T65P_VBV = 0x1cc,           /* VBV size, bits */
};
#define T65_PSIZE 0x378u
#define T65_RC_STATS 38         /* engine statistics after each picture (vendor read list) */

#ifdef PLATFORM_T33
#define T65_SET_BITRATE  0x40000u       /* P+0x60 <- target (CBR) / max (VBR, SMART) kbit/s (+0x1b8 / +0x1bc) */
#define T65_SET_QPBOUND  0x80000u       /* P+0xac / +0xb4 <- max / min QP (+0x1c0 / +0x1c4) */
#define T65_SET_IQPBOUND 0x100000u      /* P+0xb0 / +0xb8 <- max / min I QP; FIXQP: P+0x4c / +0x50 <- max I / max P */
#define T65_SET_PICSIZE  0x200000u      /* P+0xdc / +0xe0 <- max I / P picture size (+0x1d8 / +0x1dc) */
typedef struct {
    uint32_t flags;
    uint32_t kbps, kbps_max;
    uint32_t max_qp, min_qp;
    uint32_t max_iqp, min_iqp, max_pqp, min_pqp;
    uint32_t pic_i, pic_p;
} T65Pending;
#endif

typedef struct {
    E33 X;
    uint8_t *mem;               /* region 0: handle (parameters, rate control), picture, lists, maps, buffers */
    uint8_t *state;             /* region 1: the controller's state block (its calloc) */
    uint8_t tpl[4];             /* region 2: cnst_pmd_qp_thrd+8 .. +0xb (vendor .data 0x2014b4) */
    uint32_t n;                 /* pictures since init */
    int qp;                     /* QP of the last rcStart */
    int type;                   /* picture type the controller chose at the last rcStart (2 I) */
    uint32_t umap, umap_n;      /* region 0: the SetChnMapRoi copy (T32, #977) */
    uint32_t qmap, qmap_n;      /* region 0: the SetChnQpgAI copy (T32, #977) */
    int gdr_flags;              /* the GDR table had entries before the last rcStart (vb+0xa4, #2506) */
#ifdef PLATFORM_T33
    T65Pending pend;            /* run-time changes for the next IDR (#718) */
#endif
} T32Rc65;

#ifdef PLATFORM_T33
/* Run-time rate-control setters of the T33 H.265 channel (vendor 2.0.2.1
 * IMP_Encoder_SetChnBitRate / _SetChnQpBounds / _SetChnQpBoundsPerFrame /
 * _SetChnMaxPictureSize -> i265e_set_param 0x12..0x15 ->
 * I265eReconfig::setBitrate 0x8a9f0 / setQpbound / setPerQpbound /
 * setMaxPicSize (flags of the reconfig word +0x1c), taken at the next IDR by
 * ReconfigIdrFrame 0x88628, which copies them into the parameter block and,
 * these four needing no rcInit, runs reset_without_rcinit (I265e_configure);
 * the IDR's rcStart then loads the new limits (F+0x22ed, set at every IDR by
 * decTypeAndRef).  @id: the T32 IMP setter id 0x11..0x14, @a its words;
 * 0, -1 for an unknown id. */
int t32_rc65_set_param(T32Rc65 *c, unsigned id, const uint32_t *a);
#endif

/* Arena, i265e_param_default and the words channel_i265e_encoder_init sets
 * for every channel (@width x @height the attribute's picture size); the
 * caller sets the rate control (t32_rc65_set), runs t32_rc65_configure and
 * t32_rc65_init.  0, -1 on allocation failure. */
int t32_rc65_open(T32Rc65 *c, uint32_t width, uint32_t height);
void t32_rc65_close(T32Rc65 *c);
void t32_rc65_set(T32Rc65 *c, uint32_t off, uint32_t v);
/* #977 (T32 H.265): the SetChnMapRoi map (+0x1a0..0x1a8), SetChnQpgAIEnable / SetChnQpgAI (+0x2d4..0x2e5) */
void t32_rc65_set_map(T32Rc65 *c, const uint8_t *map, uint32_t size);
void t32_rc65_set_qpgai(T32Rc65 *c, int on, const uint8_t *map, uint32_t size, uint32_t w, uint32_t h,
                        uint8_t fore, uint8_t mark);
void t32_rc65_set8(T32Rc65 *c, uint32_t off, uint8_t v);
uint32_t t32_rc65_get(T32Rc65 *c, uint32_t off);
/* the parameter words the rate control reads (host test: IMP mapping vs vendor) */
unsigned t32_rc65_param_words(const uint16_t **words);
/* I265e_configure: the clamps of the words the rate control reads */
void t32_rc65_configure(T32Rc65 *c);
/* I265eRatectrl_rcInit (controller defaults, parameter copy, VIDEO_CFG);
 * 0, -1 on allocation failure (the state block) */
int t32_rc65_init(T32Rc65 *c);
/* I265eRatectrl_rcStart for a picture the encoder codes as @idr (an I
 * picture) or P: the picture QP, -1 when the controller's picture type
 * differs (the vendor aborts; the QP of the last picture stays in c->qp) */
/* the picture's intra-refresh fields (F+0x22d8 gate, 0x22d9 request, 0x22da
 * enable, 0x22dc request frames, 0x22e0 frames, 0x22e4 cycle; the vendor
 * 2.0.2.1 encode loop 0xdf48c fills them from the channel), taken by the
 * next rcStart */
void t32_rc65_set_gdr(T32Rc65 *c, uint8_t gate, uint8_t req, uint8_t en, uint32_t req_frames, uint32_t frames,
                      uint32_t cycle);
/* the picture's P-skip fields (I265eFrame::recvPic 0x8b4c0..0x8b50c: frame
 * +0xf8 threshold, +0xfe enable, +0xff request, +0x100 max frames = F+0x22e8 /
 * 0x22ee / 0x22ef / 0x22f0), taken by the next rcStart (cur+0x3c8 / 0x3cd /
 * 0x3ce / 0x3d0) */
void t32_rc65_set_pskip(T32Rc65 *c, uint32_t thr, uint8_t en, uint8_t req, uint32_t max_frames);
/* #2408: the picture's MotionQuality (P+0x35c the SetMotionQualityEnable word, frame
 * F+0x22f4 on / F+0x22f5 level 0..3): rcStart hands them to the controller (cur+0x348 /
 * 0x349), whose vpi_emc_mce_cfg writes the motion search table (EMC 0x9002c) */
void t32_rc65_set_motion(T32Rc65 *c, uint8_t on, uint8_t level);
int t32_rc65_start(T32Rc65 *c, int idr);
/* the row words rcEnd reads: revision 6 after an I picture the coded size
 * of every 64-line row as for H.264 (T33_HERA_ROW_SEL / T33_HERA_ROW);
 * revision 7 two words a row after every picture; 0: none */
unsigned t32_rc65_idr_rows(T32Rc65 *c);
/* the register pair that gives row word @j (as t32_rc33_row_regs; T33 build) */
void t32_rc65_row_regs(T32Rc65 *c, unsigned j, uint32_t *sel, uint32_t *sel_val, uint32_t *reg);
/* I265eRatectrl_rcEnd after the picture: coded size in bytes, @stats the
 * T65_RC_STATS engine statistics (vendor order) or NULL, the rows */
void t32_rc65_end_rows(T32Rc65 *c, uint32_t bytes, const uint32_t *stats, const uint32_t *rows, unsigned nrows);
/* a word of the rate-control block (vendor H+0x2030; host tests: +0x224 the
 * IDR row-size sum) */
uint32_t t32_rc65_rc_word(T32Rc65 *c, uint32_t off);
/* the slice block the controller fills for vendor H265E_T32V_SliceInit
 * (revision s+0xdbc, rate control s+0x90a..s+0xb5f; T33 revision 7 #714,
 * T32 revision 6 #720) */
#define T65_SLICE_BYTES 0xdc0u
const uint8_t *t32_rc65_slice(T32Rc65 *c);
/* #2408: the per-unit tables the controller wrote for the picture, in the
 * vendor's one work buffer (slice block s+0x2e0 the base, its CPS area
 * first): @tab the arena bytes from the base, @off the byte offsets of the
 * GDR intra rows (s+0x2c0, EMC 0x90024), ROI QP table (s+0x2c4, 0x90028),
 * AI table (s+0x2b4, 0x90050), motion search table (s+0x2bc, 0x9002c) and
 * the 0x90018 area (s+0x2f4: the AI table's place, after it with the still
 * map); the bytes from the base to the last table's end, 0 before a picture.
 * @wrote (#2506): bit T65_TAB_* set for each table the controller wrote for
 * this picture; never T65_TAB_AIM, that area is the engine's (its output of
 * the last picture, read back through 0x90034) */
enum { T65_TAB_GDR, T65_TAB_QPT, T65_TAB_AI, T65_TAB_MCE, T65_TAB_AIM, T65_TABLES };
uint32_t t32_rc65_tables(T32Rc65 *c, const uint8_t **tab, uint32_t off[T65_TABLES], uint32_t *wrote);

#endif
