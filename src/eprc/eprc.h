#ifndef OPENIMP_EPRC_H
#define OPENIMP_EPRC_H

/*
 * Picture rate control of the Ingenic Helix H.264 encoders (T21, T23).
 *
 * The OEM libimp runs i264e on top of a rate controller whose entry points
 * are JZ_VPU_RC_VIDEO_CFG_T21, JZ_VPU_RC_FRAME_START_T21 and
 * JZ_VPU_RC_FRAME_END_T21 ("eprc", see docs/T23_EPRC.md).  This module is a
 * reimplementation from the T23 1.3.0 disassembly.  It is platform neutral:
 * no hardware access, no OS calls besides malloc/free and libm.  The caller
 * feeds it one picture at a time:
 *
 *   EPRC_FrameStart()  ->  picture type, QP and the per-picture hardware
 *                          rate-control fields (EprcPicture)
 *   (encode)
 *   EPRC_FrameEnd()    <-  coded size and the Helix statistics registers
 *
 * State is kept in the OEM memory layout (byte offsets as in the
 * disassembly) so that it can be compared with the OEM controller run under
 * an emulator; docs/T23_EPRC.md names the fields that are understood.
 */

#include <stddef.h>
#include <stdint.h>

#define EPRC_MODE_CQP   0
#define EPRC_MODE_CBR   1
#define EPRC_MODE_VBR   2
#define EPRC_MODE_SMART 3

#define EPRC_GOP_NORMALP 0
#define EPRC_GOP_SMARTP  1

/* Size of the OEM "rc" block that starts at i264e rc + 496. */
#define EPRC_E_SIZE 1840u
/* Size of the OEM slice-parameter block (the H264E_T21_SliceInit input). */
#define EPRC_SLICE_SIZE 0x1200u
/* The slice fields of the macroblock rate control (h264_get_mb_qp). */
#define EPRC_SLICE_MBRC_START 752u
#define EPRC_SLICE_MBRC_END   926u

/* The i264e parameters the OEM i264e_ratecontrol_init reads (offsets in
 * the OEM i264e parameter block in brackets). */
#define EPRC_GOP_MAX 0xffffu    /* longest GOP of the controllers (OEM VIDEO_CFG) */

typedef struct {
    uint32_t width, height;     /* [56] [60] */
    uint32_t rc_mode;           /* [200] EPRC_MODE_* */
    uint32_t gop;               /* [44] */
    uint32_t fps_num, fps_den;  /* [408] [412] */
    uint32_t min_qp, max_qp;    /* [208] [212] */
    uint32_t bitrate;           /* [228] kbit/s, CBR */
    uint32_t max_bitrate;       /* [260] kbit/s, VBR/SMART */
    int32_t i_bias;             /* [240] iBiasLvl */
    uint32_t frm_qp_step;       /* [244] */
    uint32_t gop_qp_step;       /* [248] */
    uint32_t static_time;       /* [256] */
    uint32_t change_pos;        /* [264] */
    uint32_t quality;           /* [268] */
    uint32_t cqp;               /* [204] FIXQP QP */
    uint32_t bg_interval_gops;  /* [2756] SMART background interval in GOPs */
    int32_t init_qp;            /* i264e_ratecontrol_init a1; < 0: none */
    uint32_t field52;           /* [52] */
    /* OpenIMP extra, not OEM (0 = OEM): a P picture following a P picture
     * gets a QP at most this much below the previous picture's coded QP
     * (stops the static-scene QP sawtooth; rises are not limited). */
    uint32_t qp_down_max;
    /* OpenIMP extra, not OEM (0 = OEM): with GOP length 1 the picture QP
     * follows the bit rate (eprc_gop1.h, #2445; the OEM keeps it constant).
     * No effect with any other GOP or with FIXQP. */
    uint32_t gop1_rc;
    /* OpenIMP extra, not OEM (0 = OEM), T30 H.265 CBR (#2446): while the
     * channel uses less than half of its bit rate the QP does not rise. */
    uint32_t idle_guard;
    /* T30 (eprc_t30.c) H.265: codec 1 selects the H.265 branches, set up as
     * the OEM I265eRatectrl::rcInit does; fluct_lvl = i265e +0xac (CBR
     * fluctuation level), ip_ratio = i265e +0x60 (FIXQP I-QP offset,
     * vendor default 1.4).  0 for H.264. */
    uint32_t codec;
    uint32_t fluct_lvl;
    double ip_ratio;
    /* IMP_Encoder_SetSuperFrameCfg: the I / P size limits in bits above which FRAME_REPEATE_JUDGE codes a picture
     * again ([292] [296], T30 [280] [284]), limited as i264e_validate_parameters does; super_set 0: the OEM
     * defaults.  H.264 only (the i265e rcInit does not read them). */
    uint32_t super_set;
    int32_t super_i_bits, super_p_bits;
} EprcParams;

/* OpenIMP extra state of EprcParams.gop1_rc (eprc_gop1.h) */
typedef struct {
    int on, cbr, planned;
    double hi, lo;              /* picture budgets, bits */
    double window;              /* pictures to pay the level back over */
    double level;               /* bits over (under) the budget */
    int32_t up, down, next;
} EprcGop1;

/* Per-picture inputs (i264e_ratecontrol_start, 0x420e8). */
typedef struct {
    uint32_t frames_since_idr;  /* 0: IDR picture */
    uint32_t gop_ctrl;          /* i264e rc+2768 (0 by default) */
    uint32_t r2820;             /* i264e rc+2820 (0 by default) */
    uint32_t r11832;            /* i264e rc+11832 (0 by default) */
    uint32_t pic[7];            /* i264e picture +392..+404 (0 by default) */
    /* T23: the ISP AE zone statistics of the picture (IMPISPZone, 15 x 15
     * words, IMP_ISP_Tuning_GetAeZone), which the OEM VBMGetFrame attaches
     * to the frames of frame source channel 0 (i264e picture +0x1e0/+0x1e4,
     * eprc E+641/E+672).  NULL: none (other channels, the T21 revision). */
    const uint32_t *ae_zone;
    /* T23: the forced QP of a requested IDR (OEM picture +0x1a4 ->
     * i264e_update_fenc -> rc E+1828, IMP_Encoder_Setframelossthd); 0: none
     * (the OEM's 0xff) */
    int32_t frame_qp;
    /* T23: QP of the first IDR of the channel (IMP_Encoder_SetChnInitQP,
     * OEM picture +428 -> rc E+1829); 0: none (the OEM starts at 36) */
    int32_t init_qp;
} EprcFrameIn;

#define EPRC_AE_ZONES 225u

/* Macroblock rate control (eprc_mbrc.c, docs/T23_EPRC.md): bits ORed into
 * 0x40074 next to the QP window, and registers 0x40078, 0x4007c, 0x40080,
 * 0x40084, 0x40088, 0x4008c and 0x40090 (activity filter, class limits,
 * SAS QP offsets).  All zero: off (the OEM's first picture). */
typedef struct {
    uint32_t qp_flags;
    uint32_t reg[7];
} EprcMbRc;

/* T23 intra refresh (IMP_Encoder_SetGDRCfg / RequestGDR) of the picture:
 * h264_api_enc 1.3.0 0xc48ec..0xc5600 behind SL+976. */
typedef struct {
    uint8_t on;                 /* the macroblock map is read by the core */
    uint8_t refresh;            /* this picture refreshes a band: no
                                 * vertical motion (SL+36 = 0) and the map
                                 * below; else the map is all zero */
    uint32_t first, end;        /* macroblocks coded intra: [first, end) */
    uint32_t mbs;
} EprcGdr;

#define EPRC_GDR_MB_INTER 0x8000u
#define EPRC_GDR_MB_INTRA 0x9000u

/* What the picture is coded with. */
typedef struct {
    int32_t type;               /* 2: IDR, 6: SMART GOP-start P, 0: P */
    uint8_t qp;
    uint8_t qp_max, qp_min;     /* macroblock QP window (0x40040, 0x40074) */
    uint16_t lambda[3];         /* 0xb001c, 0xb0020 */
    EprcMbRc mbrc;              /* from the slice block (zero without) */
    uint32_t ctrl[2];           /* 0x400c0, 0x400c4 (zero without a slice
                                 * block) */
    EprcGdr gdr;                /* set by EPRC_FrameStart (T23) */
} EprcPicture;

/* The macroblock map (one half-word each) at 0x30050 for g. */
void EPRC_GdrMap(const EprcGdr *g, uint16_t *map);

typedef struct Eprc {
    uint8_t *e;                 /* OEM rc + 496 (e_store) */
    uint8_t *p;                 /* OEM state block (rc + 496 + 1620) */
    uint32_t p_size;
    /* the arrays the OEM keeps behind the state block */
    uint8_t *a1628, *a1632, *a1636, *a1640, *a304, *a7140, *a7144, *a7148;
    uint8_t *slice;             /* OEM slice-parameter block */
    uint8_t e_store[EPRC_E_SIZE];
    /* OpenIMP extra state (EprcParams.qp_down_max) */
    uint32_t qp_down_max;
    int32_t cur_type, prev_type, prev_qp;
    EprcGop1 gop1;
} Eprc;

/* i264e_ratecontrol_init + eprc_default_set_T21 + JZ_VPU_RC_VIDEO_CFG_T21.
 * Returns 0 on success.  The slice block (EPRC_SLICE_SIZE bytes, zeroed by
 * the caller once) receives the hardware fields at each FrameStart. */
int EPRC_Init(Eprc *rc, const EprcParams *params, uint8_t *slice);
void EPRC_Free(Eprc *rc);

int EPRC_FrameStart(Eprc *rc, const EprcFrameIn *in, EprcPicture *pic);

/* Helix status registers read after each picture, in this order (OEM table
 * at 0xd7a40, T21 0xa7aa0, read through soc_vpu ioctl 0xc0586307 at
 * 0x13100000 + off, T21 0xc0386307 at 0x13200000 + off):
 * 0x80120..0x8014c (12), 0x500e8, 0x500ec, 0x500f0, 0x80080, 0x40094,
 * 0x40098, 0x4009c, 0x400a0, 0x800e8, 0x800ec, 0x800e4, 0x800e0, 0x80168. */
#define EPRC_STAT_REGS 25
extern const uint32_t EPRC_StatRegs[EPRC_STAT_REGS];

/* Returns 1 when the picture is to be coded again with pic (OEM
 * FRAME_REPEATE_JUDGE), else 0. */
int EPRC_FrameEnd(Eprc *rc, uint32_t bytes, const uint32_t regs[EPRC_STAT_REGS],
                  EprcPicture *pic);
/* EPRC_FrameEnd; may_repeat 0 skips FRAME_REPEATE_JUDGE (as the OEM
 * i264e_ratecontrol_is_reenc does when re-encoding is not enabled) and
 * always finishes the picture: for a caller that cannot code it again. */
int EPRC_FrameEndEx(Eprc *rc, uint32_t bytes,
                    const uint32_t regs[EPRC_STAT_REGS], EprcPicture *pic,
                    int may_repeat);
void EPRC_GopInit(Eprc *rc);

/* The picture class (0..6, 5: scene change) the last EPRC_FrameStart
 * reported to i264e (T23 E+1596, T21 E+1592), which
 * i264e_decide_slice_type_and_rd reads for the next picture's scene-cut
 * IDR. */
int32_t EPRC_PictureClass(const Eprc *rc);
int32_t EPRC21_PictureClass(const Eprc *rc);

/* Internal steps, exposed for the emulator comparison (tests). */
void EPRC_DefaultSet(uint8_t *e);
void EPRC_SetupE(uint8_t *e, const EprcParams *params);
int EPRC_VideoCfg(Eprc *rc);
void EPRC_Layout(Eprc *rc, uint8_t *block);

/* h264_get_mb_qp (T23 0xc1cbc, T21 0x93908) on the OEM blocks A, S and the
 * slice block (may be NULL): EPRC_FrameStart runs it; exposed for the
 * per-call comparison with the OEM code (tests). */
void EPRC_MbQp(uint8_t *A, uint8_t *S, uint8_t *slice, int t21);
/* H264E_T21_SliceInit: the slice block's macroblock rate-control fields as
 * register values (T21 and T23). */
void EPRC_MbRcRegs(const uint8_t *slice, EprcMbRc *out);
/* h264_api_enc: the slice fields of the picture control registers
 * 0x400c0/0x400c4 (A, S, E: the OEM blocks), and their encoding. */
void EPRC_PictureCtrl(const uint8_t *A, const uint8_t *S, const uint8_t *E,
                      uint8_t *slice, int t21);
void EPRC_PictureCtrlRegs(const uint8_t *slice, uint32_t out[2]);

/* The T21 1.0.33 revision of the controller (eprc_t21.c, docs/T23_EPRC.md
 * "Other SoCs"): same interface, the T21 OEM state layout and decisions.
 * The slice block is the T21 H264E_T21_SliceInit input. */
int EPRC21_Init(Eprc *rc, const EprcParams *params, uint8_t *slice);
void EPRC21_Free(Eprc *rc);
int EPRC21_FrameStart(Eprc *rc, const EprcFrameIn *in, EprcPicture *pic);
int EPRC21_FrameEnd(Eprc *rc, uint32_t bytes, const uint32_t regs[EPRC_STAT_REGS],
                    EprcPicture *pic);
int EPRC21_FrameEndEx(Eprc *rc, uint32_t bytes,
                      const uint32_t regs[EPRC_STAT_REGS], EprcPicture *pic,
                      int may_repeat);

/* The T30 1.0.5 revision of the controller (eprc_t30.c, docs/T23_EPRC.md
 * "T30"): its own state layout (E = i264e parameters + 0x9044c, A, S = A +
 * 0x120 and the arrays from A + 0xd00); the picture type comes from the
 * caller (IDR every GOP, as the OEM i264e decides it on the T30). */
#define EPRC30_E_SIZE 0x280u
#define EPRC30_SLICE_SIZE 0x200u
typedef struct Eprc30 {
    uint8_t e[EPRC30_E_SIZE];   /* OEM E */
    uint8_t *blk;               /* OEM A (S = blk + 0x120, arrays from + 0xd00) */
    uint32_t blk_size;
    uint8_t *x, *y;             /* the arrays at E+572 (16 bytes per 64x64
                                 * block) and E+576 (4 bytes per macroblock row) */
    uint8_t *slice;             /* slice-parameter block (E+564), zeroed by
                                 * the caller, EPRC30_SLICE_SIZE bytes */
    uint8_t *qpmap;             /* H.265 CU QP map (E+140), EPRC30_QpMapSize
                                 * bytes, NULL: none */
    int32_t bu_tgt[128];        /* H.264 basic-unit bit targets of the last
                                 * picture (h264_get_mb_qp's local array) */
    EprcGop1 gop1;              /* OpenIMP extra (EprcParams.gop1_rc) */
    /* OpenIMP extra (EprcParams.idle_guard): bits per picture of the rate
     * (0: off), the running mean over idle_n pictures, the last size and
     * the last QP of the IDR (0) and P (1) pictures (-1: none) */
    float idle_goal, idle_mean, idle_n;
    uint32_t idle_last;
    int8_t idle_qp[2];
} Eprc30;

/* The 25 Helix registers the OEM T30 encoder reads after each picture
 * (soc_vpu ioctl 0xc0386307 at 0x13200000 + register), in this order. */
#define EPRC30_STAT_REGS 25
extern const uint32_t EPRC30_StatRegs[EPRC30_STAT_REGS];

int EPRC30_Init(Eprc30 *rc, const EprcParams *params, uint8_t *slice);
/* A run-time parameter change on the live controller (same size; the
 * vendor's I265e::reset / i264e_ratecontrol_init path), see eprc_t30.c. */
int EPRC30_Reinit(Eprc30 *rc, const EprcParams *params);
void EPRC30_Free(Eprc30 *rc);
/* OpenIMP extra (#216, T30 H.264 start): the controller's own QP floor,
 * P (block byte 64, the clamp at the end of every frame start) and IDR
 * (byte 65), i.e. the application min QP as Init set it.  Get reads them,
 * Set writes them; values are clamped to the max QP (byte 63). */
void EPRC30_GetMinQp(const Eprc30 *rc, uint8_t *p_min, uint8_t *i_min);
void EPRC30_SetMinQp(Eprc30 *rc, uint8_t p_min, uint8_t i_min);
/* idr: the picture is an IDR (the T30 i264e codes one every GOP). */
int EPRC30_FrameStart(Eprc30 *rc, int idr, EprcPicture *pic);
/* H.265: the CU QP map the encoder reads (written by FrameStart, its
 * address phys in the parameter block). */
uint32_t EPRC30_QpMapSize(const Eprc30 *rc);
void EPRC30_SetQpMap(Eprc30 *rc, uint8_t *map, uint32_t phys);
/* The coded size in bytes, the 25 statistics registers and the channel's
 * cmpx word.  Returns 1 when the picture is to be coded again with pic
 * (FRAME_REPEATE_JUDGE_T30; may_repeat 0 skips it), else 0. */
int EPRC30_FrameEnd(Eprc30 *rc, uint32_t bytes,
                    const uint32_t regs[EPRC30_STAT_REGS], uint32_t cmpx,
                    EprcPicture *pic, int may_repeat);

/* H264E_T30_SliceInit (T30 1.0.5, 0x45590): the macroblock rate-control
 * fields of the H.264 slice-parameter block (h264_get_mb_qp output) as
 * Helix register words (Lu-Fi/openimp#217 step 2).  qp_flags is 0x40074
 * without its QP fields (slice +0x184/+0x185/+0x186 at bits 8/24/16; the
 * OEM ORs the signed bytes +0x1e0, +0x1c8, +0x1e1 in unmasked, as here);
 * reg[] are 0x4007c, 0x40080, 0x40084, 0x40088, 0x4008c, 0x40090,
 * 0x40078, 0x400a4, 0x400a8, 0x400ac, 0x400b0, 0x400b4, 0x400c8 (the
 * OEM order); qpmap is 0x4006c (the QP-map table itself, slice +0x18c, is
 * not set on the T30 H.264 and not emitted).  bu_on: a P slice with the
 * basic unit (+0x1e8 > 1, +0x1c7): bu_n target words (+0x1d8, at most
 * 128) go to 0x80800 + 4 k, bu[] to 0x80158, 0x8010c, 0x80108, 0x80104,
 * 0x80100.  The OEM reads its targets through +0x1e4, the address of
 * h264_get_mb_qp's (stack) target array; OpenIMP keeps them in
 * Eprc30.bu_tgt.  h264_get_mb_qp leaves the basic-unit fields of an
 * earlier picture in place when it returns early (S+0 == 0, most P
 * pictures), and the OEM then reads +0x1e4 of that earlier call, a stack
 * frame long gone: bu_fresh 0, and OpenIMP sends zero targets there. */
#define EPRC30_MBRC_REGS 13
extern const uint32_t EPRC30_MbRcRegAddr[EPRC30_MBRC_REGS];
typedef struct {
    uint32_t qp_flags;
    uint32_t reg[EPRC30_MBRC_REGS];
    uint32_t qpmap;
    int bu_on, bu_fresh;
    uint32_t bu_n;
    uint32_t bu[5];
} Eprc30MbRc;
void EPRC30_MbRcRegs(const uint8_t *slice, int p_slice, Eprc30MbRc *out);

#endif
