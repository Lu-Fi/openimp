/*
 * Native T30 Helix H.264 encoder.
 *
 * The descriptor generator and AVC syntax helpers are derived from Ingenic's
 * GPL-2.0 Helix sources.  This wrapper deliberately uses the legacy T30
 * /dev/soc_vpu ABI directly; no V4L2 codec node or proprietary libimp is
 * involved.
 *
 * T21 and T23 share one Helix generation ("T21 family": the T21 command
 * list, fixed quantisation matrices and High-profile PPS).  T23 differs in
 * its Helix bus address (handled by the command-list builder), a longer
 * soc_vpu channel_node, the bitstream-full interrupt its kernel enables,
 * and a few safety checks that keep a bad frame from reaching the VPU.
 */

#include "../openimp_csc_range.h"
#include "t30_helix_encoder.h"
#include "t30_ts_delta.h"
#if defined(HELIX_VENDOR_GOP)
#include "t30_gop_glue.h"
#endif

#include <errno.h>
#include <fcntl.h>
#include <pthread.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/mman.h>
#include <time.h>
#include <unistd.h>

#include "dma_alloc.h"
#include "imp_log_int.h"
#include "t30/h264enc/common.h"
#include "t30/t30_annexb.h"
#include "t30/t30_h264_level.h"
#include "t30/t30_start_qp.h"
#if defined(PLATFORM_T30)
#include "t30/t30_black_start.h"
#endif
#if defined(PLATFORM_T23)
#include "t30/t23_helix_bs.h"
#include "imp/imp_framesource.h"
#endif
#if (defined(PLATFORM_T21) && !defined(PLATFORM_T20)) || \
    defined(PLATFORM_T23)
/* T21-family command list, PPS and SPS (T21, T23). */
#define HELIX_T21_SYNTAX 1
#endif
#if defined(PLATFORM_T21) || defined(PLATFORM_T23)
/* 16 KiB command list, fixed bitstream window, reconstruction invalidate
 * (T20, T21, T23). */
#define HELIX_SMALL_WINDOWS 1
#endif
#if defined(PLATFORM_T20) || defined(HELIX_T21_SYNTAX) || defined(PLATFORM_T30)
/* IMP_Encoder_SetChnHSkip reference structures (src/hskip, docs/T20_HSKIP.md): T10/T20, T21, T23 and T30
 * (the T30 1.0.5 i264e is the T10/T20 3.12.0 code, docs/T30_HSKIP.md) */
#define HELIX_HSKIP 1
#if defined(HELIX_T21_SYNTAX)
/* the T21 1.0.33 variant; T23 1.3.0 runs the same i264e skip code with other offsets
 * (tools/hskip_oracle.py LAY23 prints the T21 vectors, #2296) */
#define HELIX_T21_HSKIP 1
#endif
#endif

#if (defined(HELIX_T21_SYNTAX) && !defined(PLATFORM_T23)) || \
    defined(PLATFORM_T20) || defined(PLATFORM_T30)
/* T21, T20/T10, T30: one bitstream buffer for all H.264 channels (and, on
 * T21, JPEG), like the stock "vpuBs" (src/t30/helix_bitstream.h). */
#define HELIX_SHARED_BITSTREAM 1
#include "t30/helix_bitstream.h"
#endif

#if defined(HELIX_T21_SYNTAX)
#include "t21/t21_h264_descriptor.h"
#include "t21/t21_ref_ring.h"
typedef T21H264SliceConfig PlatformH264SliceConfig;
#else
#include "t30/t30_h264_descriptor.h"
typedef T30H264SliceConfig PlatformH264SliceConfig;
#endif
#include "t40/t31_rate_control.h"
#if defined(HELIX_T21_SYNTAX) || defined(PLATFORM_T30)
#include "eprc/eprc.h"
#endif
#if defined(PLATFORM_T20)
#include "rc_t20/rc_t20.h"
#include "rc_t10/rc_t10.h"

#endif
#if defined(HELIX_HSKIP)
#include "hskip/hskip.h"
#endif
#if defined(PLATFORM_T20) || defined(HELIX_T21_HSKIP) || defined(PLATFORM_T23)
#include "fisheye/fisheye.h"
#endif
#include "watermark/watermark.h"
#if defined(PLATFORM_T23)
#include "t23/openimp_t23_ivdc.h"
#endif

#if defined(PLATFORM_T23)
/* Runtime capability marker for streamers: present (and 1) only in a libimp
 * whose native Helix path programs the ROI table on T23.  Older libimps drop
 * the regions silently, so a streamer can probe this symbol (weak extern or
 * dlsym) instead of pinning a minimum OpenIMP commit. */
__attribute__((visibility("default"))) const int OpenIMP_Cap_T23HelixRoi = 1;
#endif

#if defined(PLATFORM_T23)
/* _IOWR('c', n, struct channel_node) with the 88-byte T23 node */
#define T30_CHANNEL_REQUEST 0xc0586300u
#define T30_CHANNEL_RELEASE 0xc0586301u
#define T30_CHANNEL_RUN     0xc0586302u
#else
#define T30_CHANNEL_REQUEST 0xc0386300u
#define T30_CHANNEL_RELEASE 0xc0386301u
#define T30_CHANNEL_RUN     0xc0386302u
#endif

#if defined(PLATFORM_T20)
/* Stock T20 libimp passes RANDOM_ID (-1) and lets soc_vpu select/open the
 * pre-Helix JZ NVPU.  Preserve that ABI exactly; the later Helix selector is
 * not registered on T20. */
#define T30_HELIX_H264_CORE 0xffffffffu
#else
#define T30_HELIX_H264_CORE 0x02000001u
#endif
#define T30_H264_ENCODE      0u
#define T30_CHANNEL_OPEN     0u
#define T30_CHANNEL_CLOSE    2u
#if defined(PLATFORM_T23)
/* soc_vpu uses mdelay for the channel wait, the VPU wait and the encode
 * completion wait; on a timeout it resets the Helix core.  A 1080p picture
 * takes tens of milliseconds, so fail (and reset) after 2 s rather than
 * the OEM's 20 s.  OPENIMP_T23_HELIX_TIMEOUT_MS overrides it. */
#define T30_CHANNEL_DELAY_MS 2000u
#else
#define T30_CHANNEL_DELAY_MS 20000u
#endif
/* The longest command list (T21 P slice) is 2060 words, about 8 KiB.  The
 * T20 adds the macroblock QP table of its rate control (src/rc_t20): up to
 * one command per 4 macroblocks, 3072 at 2048x1536. */
#if defined(PLATFORM_T20)
#define T30_DESCRIPTOR_WINDOW (1u << 16)
#else
#define T30_DESCRIPTOR_WINDOW (1u << 14)
#endif
#if defined(HELIX_SMALL_WINDOWS)
/* T20's window; T21 and T23 size theirs per picture
 * (OpenIMP_T30_HelixCreate) */
#define T30_BITSTREAM_WINDOW  (1u << 20)
#endif
#define T30_DBLK_SIZE         (1u << 20)
#define T30_RECON_SIZE        (1u << 18)
#define T30_MV_SIZE           (1u << 11)
#define T30_SE_SIZE           (1u << 11)
#define T30_QPT_SIZE          (1u << 14)
#define T30_RC_SIZE           (1u << 15)
#define T30_CPX_SIZE          (1u << 17)
#define T30_MOD_SIZE          (1u << 15)
#define T30_SAD_SIZE          (1u << 17)
#define T30_SLICE_OFFSET      256u
#define T30_HEADER_CAPACITY   4096u
#define T30_NV12_MODE         8u

#if defined(HELIX_T21_SYNTAX)
/* T21 Helix programs fixed 4x4/8x8 quantization matrices in its VDMA list.
 * Advertise those same matrices in the PPS so a decoder interprets the
 * transform flags and inverse quantization exactly as the hardware does. */
static const uint8_t t21_high_profile_pps[] = {
    0x00, 0x00, 0x00, 0x01, 0x68, 0xee, 0x3c, 0xe1,
    0x00, 0x42, 0x42, 0x00, 0x84, 0x84, 0x04, 0x4c,
    0x52, 0x1b, 0x93, 0xc5, 0x7c, 0x9f, 0x93, 0xf9,
    0x3f, 0x27, 0xc9, 0xe6, 0xe4, 0xc9, 0x24, 0x2c,
    0x22, 0x42, 0x90, 0x9c, 0x9e, 0x4f, 0xaf, 0xc9,
    0xfd, 0x7e, 0x4f, 0xaf, 0x27, 0x26, 0xa4, 0xc0,
};
#endif

typedef struct {
    uint32_t clist;
    uint32_t vlist;
    uint32_t mdelay;
    uint32_t channel_id;
    int32_t vpu_id;
    uint32_t codecdir;
    uint32_t workphase;
    uint32_t status;
    uint32_t output_len;
    uint32_t dma_addr;
    int32_t thread_id;
    uint32_t cmpx;
    uint32_t n_flag;
    uint32_t ncu_addr;
#if defined(PLATFORM_T23)
    /* CONFIG_SOC_T23 extension.  frame_type 3 selects the ISP-VPU direct
     * connection; OpenIMP always encodes complete frames from memory and
     * leaves these zero. */
    uint32_t frame_type;
    uint32_t overflow_cnt;
    uint32_t ivdc_mem_line;
    uint32_t data_threshold;
    uint32_t max_bs_act;
    uint32_t reserved;
    uint64_t time;
#endif
} T30ChannelNode;

#if defined(PLATFORM_T23)
_Static_assert(sizeof(T30ChannelNode) == 88,
               "T23 soc_vpu channel ABI mismatch");
_Static_assert(__builtin_offsetof(T30ChannelNode, time) == 80,
               "T23 soc_vpu channel time offset");

/* Helix SCH_STAT bits (soc_vpu helix.h) */
#define T23_SCH_STAT_ENDFLAG (1u << 0)
#define T23_SCH_STAT_ACFGERR (1u << 2)
#define T23_SCH_STAT_BSERR   (1u << 7)
#define T23_SCH_STAT_ORESERR (1u << 10)
#define T23_SCH_STAT_BSFULL  (1u << 20)
#define T23_SCH_STAT_ERRORS  (T23_SCH_STAT_ACFGERR | T23_SCH_STAT_BSERR | \
                              T23_SCH_STAT_ORESERR | T23_SCH_STAT_BSFULL)
/* A completed job reads 0x301 (ENDFLAG plus the per-unit done bits 8 and
 * 9).  The kernel's interrupt handler clears the SDE and deblocker done
 * flags, which drops ENDFLAG and bit 9 from SCH_STAT; when the interrupt
 * handler runs a second time for the same job before the encoding thread
 * wakes (the soc_vpu handler re-reads SCH_STAT and takes its "error" branch
 * for a status without ENDFLAG), it overwrites the saved status with that
 * residue, 0x100, and zeroes the length, which vpu_wait_complete then
 * re-reads from REG_SDE_CFG9.  The ioctl only returns success after the
 * job's ENDFLAG interrupt has completed it, so such a result is a finished
 * picture.  The OEM encoder ignores the status word altogether and uses
 * output_len. */
#define T23_SCH_STAT_LATE    (1u << 8)
#define T23_NV12_FOURCC      0x3231564eu
#else
_Static_assert(sizeof(T30ChannelNode) == 56,
               "T30 soc_vpu channel ABI mismatch");
#endif

typedef struct {
    IMPDMABufferInfo dma;
    uint32_t y;
    uint32_t c;
} T30ReferenceFrame;

#if defined(PLATFORM_T23)
/* The Helix rate-control extras of the application's IMPEncoderAttrRcMode
 * (HWEncoderParams with HW_RC_FLAG_APP), mapped onto the native GOP-level
 * controller.  Without HW_RC_FLAG_APP and for FIXQP the historic native
 * behaviour is unchanged.
 *
 * The values are the ones the OEM channel runs with and
 * IMP_Encoder_GetChnAttrRcMode reads back (src/t40/p2_rc_readback.h, T23
 * 1.3.0): IMP_Encoder_CreateChn (0x4e164) copies the application's fields
 * as given and i264e_validate_parameters (0x33780) clamps them - staticTime
 * <= 0 -> 1, changePos 50..100, qualityLvl 0..6, frm/gopQPStep 2..51,
 * iBiasLvl -10..10, maxBitRate >= 128 kbit/s.  A run-time SetChnAttrRcMode
 * (HW_RC_FLAG_RUNTIME) goes through i264e_reconfig_rc_set (0x37cf8)
 * instead: changePos 0..100, frm/gopQPStep only negative -> 0, the rest as
 * above.  (The keep-the-i264e_param_default rule for 0 belongs to
 * IMP_Encoder_YuvInit, not to CreateChn.)
 *
 * frmQPStep -> u8MaxPPQpDelta (P to P), gopQPStep -> u8MaxIPQpDelta (I to
 * P), iBiasLvl -> s8IQpBias, SMART configured like VBR (same JZ_VPU_RC
 * fields), adaptiveMode/gopRelation not part of the rate control
 * configuration.  How the OEM controller uses them inside is not reverse
 * engineered; the mapping below follows the SDK header text:
 *   iBiasLvl    I-picture QP = P QP + bias (negative: more bits for I)
 *   frmQPStep   max QP change from one P picture to the next (0: none)
 *   gopQPStep   max QP change of an IDR against the last P picture
 *   changePos   VBR/SMART: the controller targets changePos% of
 *               maxBitRate and raises QP above it
 *   qualityLvl  VBR: lower QP again below maxBitRate * (80 - 10 * lvl)%
 *               (the header's minBitRate); SMART, higher = better:
 *               below maxBitRate * (20 + 10 * lvl)%
 *   staticTime  VBR/SMART: the bitrate must stay over (under) the band for
 *               staticTime seconds of GOPs (twice that) before QP moves */
typedef struct {
    uint32_t target_bitrate;    /* controller target, bit/s */
    uint32_t lower_percent;     /* controller band, 0: built-in */
    uint32_t raise_percent;
    uint32_t over_gops;
    uint32_t under_gops;
    uint32_t frm_step;          /* 0: unlimited */
    uint32_t gop_step;
    int32_t bias;
    uint32_t static_time;       /* effective (OEM-clamped) values */
    uint32_t change_pos;
    uint32_t quality_level;
    int smart;
    int app;
} T23RcConfig;

typedef struct {
    uint32_t seconds;           /* report interval, 0: off */
    uint32_t frames;
    uint32_t idr_frames;
    uint32_t qp_min[2];         /* [0] P, [1] IDR */
    uint32_t qp_max[2];
    uint64_t qp_sum[2];
    uint64_t bytes;
} T23RcStats;
#endif

static int t30_dbg_run(T30HelixEncoder *encoder, int ret);
static uint64_t t30_dbg_now(void);
static int t30_dbg_on(void);
struct T30HelixEncoder {
    /* #1147b OPENIMP_P2_LOCKSTAT=1: soc_vpu RUN time of the current picture */
    uint64_t dbg_run_us;
    uint32_t dbg_n, dbg_over20;
    uint64_t dbg_wait_max, dbg_cpu_max, dbg_cpu_sum, dbg_next_log;
    uint64_t dbg_first_run, dbg_last_end, dbg_run_t0, dbg_pre_max, dbg_post_max;
    uint32_t dbg_pre20, dbg_post20;
    int fd;
    /* IMP_Encoder_InsertUserData: SEI payloads for the next access unit */
    uint32_t ud_count;
    uint32_t ud_len[T30_USER_DATA_MAX_CNT];
    uint8_t ud_data[T30_USER_DATA_MAX_CNT][T30_USER_DATA_MAX_SIZE];
    T30ChannelNode channel;
    HWEncoderParams params;
    IMPDMABufferInfo descriptor;
    int pool_ref;                  /* IMP_Encoder_SetPool: pool id + 1, 0 = none */
    IMPDMABufferInfo emc;
    IMPDMABufferInfo temporary;
#if defined(HELIX_HSKIP)
    T30ReferenceFrame reference[3];     /* [2]: only for the HSkip structures with three buffers */
#else
    T30ReferenceFrame reference[2];
#endif
    PlatformH264SliceConfig slice;
    h264_sps_t sps;
    h264_pps_t pps;
    h264_slice_header_t slice_header;
    h264_cabac_t cabac;
    uint8_t headers[T30_HEADER_CAPACITY];
    uint32_t headers_size;
    /* visible rectangle in the SPS (frame_cropping); crop_on = 0: the whole
     * picture, only the macroblock padding is cropped */
    uint32_t crop_on, crop_x, crop_y, crop_w, crop_h;
    uint32_t frame_number;
    uint32_t max_output_len;
    uint32_t gop_position;
#if defined(HELIX_VENDOR_GOP)
    /* the GOP of the OEM IMP glue (encoder_get_fps_mask, #367,
     * t30_gop_glue.h); gop_next / gop_pending and sps_pending: latched like
     * i264e_reconfig_gop_set / _fps_set, applied at the (forced) next IDR */
    T30GopGlue gop;
    uint32_t gop_next;
    int gop_pending, sps_pending;
    int gop_legacy;     /* T20/T21: OPENIMP_HELIX_VENDOR_GOP=0, GOP and rate at once */
#endif
    uint32_t idr_pic_id;
    unsigned int reference_index;
#if defined(HELIX_HSKIP)
    /* IMP_Encoder_SetChnHSkip (src/hskip): the OEM reference structure.  hs_on:
     * the structure drives the pictures (skip type != N1X or an IDR period of
     * maxSameSceneCnt GOPs); the applied values are those of the last IDR */
    HSkip hs;
    HSkipPic hs_pic;
    int hs_on;
    uint32_t hs_type, hs_m, hs_n, hs_same, hs_gop, hs_scenecut;
    /* #1215: the third reconstruction picture of the requested structure did not fit in rmem: the plain GOP
     * runs and the same structure is not tried again (no allocation attempt and error line at every IDR); a
     * new SetChnHSkip value (t20_hs_differs) clears it */
    int hs_nomem;
    unsigned int ref_sel;               /* reference buffer of the P picture in hand */
    uint32_t hs_black_pics;
    uint32_t hs_idr_pics;
    uint32_t hs_scenecuts;
    uint32_t hs_idr_qp, hs_idr_bits;    /* QP and size (bits) of the last IDR picture (T20: OEM E+0x90450, E+0x9044c; T21: E+0x8e4) */
#endif
#if defined(PLATFORM_T20)
    /* SetChangeRef second try (hskip_prev_frame): the kept try of the picture in hand, header and payload */
    uint8_t *cr_buf;
    size_t cr_cap;
    uint32_t cr_tries, cr_second_kept, cr_first_kept;
    int cr_inited;                      /* the T10 controller was set up once (SetChangeRef counts from the next set-up) */
    int pic_qp;                         /* OEM i264e_encode word 0 of the picture record: the first try's QP, 0 for a
                                         * BlackEnhance picture (IMP_Encoder_SetChnDemask reads it); 0 before the first picture */
#endif
    int have_reference;
    int force_idr;
#if defined(PLATFORM_T23)
    /* IMP_Encoder_Setframelossthd: QP of the requested IDR (0 = none) and
     * the slice QP of the last coded picture */
    int forced_idr_qp;
    int last_qp;
    /* IMP_Encoder_SetChnInitQP / SetGDRCfg / RequestGDR: the picture words
     * +392..+404 and +428 of the OEM; the request is for one picture */
    int32_t init_qp;
    uint32_t gdr_ctl[4];        /* enable, request, cycle, frames */
    EprcGdr gdr;                /* refresh plan of the picture in hand */
#endif
#if defined(PLATFORM_T20)
    /* IMP_Encoder_SetChnRcTrigLevel: i264e_reconfig_rc_trig_set only stores the pair; i264e_idr_reconfig copies it into
     * the controller parameters with the next natural IDR and sets the controller up again there (no IDR of its own) */
    uint32_t rc_trig_pend_bits, rc_new_max_pend;
    int rc_trig_pending;
#endif
    OpenIMPT31RateController rate_control;
    int rate_control_enabled;
#if defined(PLATFORM_T30)
    /* OEM T30 picture rate control (src/eprc/eprc_t30.c, docs/T23_EPRC.md
     * "T30"), default for CBR/VBR/SMART; OPENIMP_T30_EPRC=0 keeps the GOP
     * controller */
    Eprc30 eprc30;
    uint8_t eprc30_slice[EPRC30_SLICE_SIZE];
    int eprc30_on;
    /* a run-time change (UpdateParams) while pictures run: the OEM
     * i264e_reconfig_*_set only latch it and i264e_encode applies it in
     * i264e_idr_reconfig at the next IDR picture (#366) */
    int eprc30_defer, eprc30_restart_pending;
    uint32_t eprc30_min_qp, eprc30_max_qp;  /* the application's QP range */
    uint32_t eprc30_reencodes, eprc30_stat_errors, eprc30_dropped;
    /* the statistics table of the OEM encoder: a failed read keeps the
     * previous picture's values of the registers not read (as the OEM
     * hwicodec_pf_h264e_t30_enc loop, which stops at the failure) */
    uint32_t eprc30_regs[EPRC30_STAT_REGS];
    /* the macroblock rate control of the controller's slice block in the
     * command list (#217, OEM H264E_T30_SliceInit, EPRC30_MbRcRegs): on
     * by default as the OEM, which always sends it; OPENIMP_EPRC_MBRC=0 or
     * IMP_Encoder_SetMbRC switch it off (the vendor SetMbRC has no effect),
     * OPENIMP_EPRC_MBRC_LOG=<n> logs every n-th picture's words */
    int eprc30_mbrc_on;
    uint32_t eprc30_mbrc_log, eprc30_mbrc_pictures;
    uint32_t eprc30_stats_seconds;          /* OPENIMP_T30_EPRC_STATS */
    uint32_t eprc30_frames, eprc30_idrs;
    uint64_t eprc30_bytes, eprc30_qp_sum[2];
    /* OPENIMP_T30_BLACK_START (t30_black_start.h): black pictures until the
     * ISP picture settled, without a buffer of their own (#702): the black
     * IDR is coded from the reconstruction buffer the IDR leaves idle,
     * filled black (bs_filled: done for this picture), the black P
     * pictures are all-skip slices written in software.  bs_now: this
     * picture is black; bs_ran: black pictures were coded (the next live
     * picture is an IDR with a fresh controller) */
    T30BlackStart bs;
    int bs_now, bs_ran, bs_filled;
    uint32_t bs_skips;
    /* OPENIMP_T30_START_FLOOR: pictures left with the start QP floor in the
     * controller, and the controller's own P/IDR min QP to restore */
    uint32_t eprc30_floor_left;
    uint8_t eprc30_min_p, eprc30_min_i;
#endif
#if defined(PLATFORM_T20)
    int t10;                    /* T10 NVPU: T10 command list, padded refs */
    /* OEM T20 rate control (src/rc_t20, docs/T20_RC.md) */
    RcT20 t20rc;
    int t20rc_on;
    int t20rc_mb;               /* OPENIMP_T20_MBRC: macroblock QP table */
    uint32_t t20rc_min_qp;      /* the application's QP range (before */
    uint32_t t20rc_max_qp;      /* t30_normalize_params) */
    uint32_t t20rc_reencodes;
    uint32_t t20rc_stat_errors;
    uint32_t t20rc_qptab_drops;  /* MB-RC tables over T20_QP_TABLE_MAX_WORDS */
    uint32_t t20rc_stats_seconds;   /* OPENIMP_T20_RC_STATS */
    uint32_t t20rc_frames, t20rc_idrs;
    uint64_t t20rc_bytes, t20rc_qp_sum[2];
    uint32_t t20rc_qp_min[2], t20rc_qp_max[2];
    /* OEM T10 rate control (src/rc_t10, default; OPENIMP_T10_RC=0 off); shares the
     * QP range, re-encode and statistics fields above */
    RcT10 t10rc;
    int t10rc_on;
#endif
#if defined(HELIX_T21_SYNTAX)
    int ref_share;              /* one reference ring (OPENIMP_REF_SHARE=0 off) */
    int ref_share_debug;        /* OPENIMP_REF_SHARE_DEBUG=1: ring log */
    uint8_t ring_flags;         /* OPENIMP_REF_SHARE_FLAGS (T21_RING_*) */
    uint8_t ring_b0;            /* OPENIMP_REF_SHARE_B0: 0xb0000 low byte */
    unsigned int ring_dumped;   /* command lists logged so far */
    T21RefRing ring;            /* in reference[0].dma */
    uint64_t ring_n;            /* picture index (0 = IDR) of the last picture */
    uint32_t scratch_offset[4]; /* EMC per-macroblock buffer layout */
    uint32_t scratch_size;
    uint32_t bitstream_kib;     /* EMC bitstream window (0x30040) */
#endif
#if defined(PLATFORM_T20)
    int bs_short_logged;        /* #2297: no rmem for w x h x 2 (logged) */
#endif
#if defined(HELIX_T21_SYNTAX)
    uint8_t source_padded;      /* the picture in hand has its lines below
                                 * the visible height filled (#2439) */
#endif
#if !defined(PLATFORM_T23)
    uint32_t failures;          /* consecutive failed pictures */
    uint32_t input_rejects;     /* frames refused for their size */
#endif
#if defined(PLATFORM_T23)
    uint32_t failures;          /* consecutive failed pictures */
    uint32_t input_size;        /* NV12 bytes the VPU reads per frame */
    uint32_t retries;           /* jobs repeated after an odd result */
    uint32_t late_status;       /* completed jobs with status 0x100 */
    uint32_t error_irqs;        /* RUNs the kernel failed early (error IRQ) */
    uint32_t timeouts;          /* RUNs that ran into the job timeout */
    int strict_status;          /* OPENIMP_T23_HELIX_STRICT_STATUS=1 */
    int bsf_stop;               /* core pauses at the window (t23_bsf_stop) */
    T23RcConfig rc;             /* the application's RC extras, mapped */
    uint32_t last_p_qp;         /* QP of the last P picture */
    int have_p_qp;
    T23RcStats stats;           /* OPENIMP_T23_RC_STATS window */
    /* Bitstream-window overflow recovery (t23_overflow_*): the QP added
     * to P [0] and IDR [1] pictures after an overflow, and the run of
     * small pictures since the last step back down. */
    uint32_t ovf_boost[2];
    uint32_t ovf_quiet[2];
    uint32_t overflows;         /* pictures dropped on overflow */
    /* IVDC direct mode (T23, openimp_t23_ivdc.c): this picture's source is
     * IVDC, and the channel node values for it */
    int ivdc_on;
    uint32_t ivdc_overflow;
    uint32_t ivdc_mem_line;
    uint32_t ivdc_threshold;
    uint64_t ivdc_time_ms;
    uint32_t ivdc_drops;
    uint32_t ivdc_skips;     /* #807 kick gate: lost frames not kicked */
    /* OPENIMP_T23_EMC_CANARY=1 (#774 device check): pattern in the EMC
     * bytes past the stock layout's tail, checked every 25 pictures */
    uint32_t emc_canary_off;
    uint32_t emc_canary_hits;
    /* OPENIMP_T23_EMC_EXTENT=1|2 (#799 step 1a device check): how far the
     * core writes into each of the five EMC buffers; 0 = off, else the
     * fill byte + 1 */
    uint32_t emc_extent_fill;
    uint32_t emc_extent_max[5]; /* highest written byte + 1, per buffer */
    uint32_t canary_hits;       /* overflows that wrote past the window */
    int shared_bs;              /* bitstream in the shared area */
#endif
#if defined(HELIX_T21_SYNTAX)
    /* OEM picture rate control (src/eprc, docs/T23_EPRC.md) */
    Eprc eprc;
    uint8_t *eprc_slice;        /* OEM slice-parameter block */
    int eprc_on;
    int eprc_t21;               /* T21: the T21 1.0.33 revision (eprc_t21.c) */
    uint32_t eprc_idr_gops;     /* IDR period in GOPs (0, 1: every GOP) */
    uint32_t eprc_scene_idrs;   /* IDRs early on a scene cut (class 5) */
    int eprc_qp;                /* the QP of the last picture (i264e
                                 * picture +0x2e4), -1: none coded yet */
    int eprc_restart_pending;   /* run-time change, applied at the next IDR */
    int eprc_restarting;
    uint32_t eprc_reencodes;
    uint32_t eprc_dropped;      /* pictures finished as dropped (helix_eprc_drop) */
    uint32_t eprc_stat_errors;
    uint32_t eprc_stat_fail_run; /* consecutive pictures without statistics */
    /* eprc macroblock rate control (src/eprc/eprc_mbrc.c): the switch
     * (OPENIMP_EPRC_MBRC, IMP_Encoder_SetMbRC) and the registers of the
     * picture being coded */
    int mbrc_on;
    EprcMbRc eprc_mbrc;
    uint32_t eprc_ctrl[2];      /* 0x400c0/0x400c4 of the picture */
    uint32_t mbrc_log;          /* OPENIMP_EPRC_MBRC_LOG: every n pictures */
    uint32_t mbrc_pictures;
#endif
    /* IMP_Encoder_SetChnROI: the i264e ROI table (helix_roi.h), adopted
     * per picture as the OEM i264e_reconfig does (OpenIMP_T30_HelixSetRoi) */
    uint8_t roi[8][7];
    int roi_hw;                 /* the command list carries the regions */
    /* IMP_Encoder_SetChnColor2Grey: the grey chroma plane that replaces
     * the picture's (t30_color2grey_idr) */
    IMPDMABufferInfo grey;
    /* IMP_Encoder_SetH264TransCfg: the chroma QP offset in the PPS and
     * the command list since the last IDR (t30_chroma_qp_idr) */
    int chroma_qp_offset;
    int chroma_qp_warned;
};

static void t30_dma_release(IMPDMABufferInfo *dma)
{
    if (dma && dma->phys_addr) {
        DMA_FreePhys(dma->phys_addr);
        memset(dma, 0, sizeof(*dma));
    }
}

/* pool_ref: pool id + 1 of IMP_Encoder_SetPool (T23, openimp #2721), 0 = the
 * common memory */
static int t30_dma_take(IMPDMABufferInfo *dma, uint32_t size, const char *tag,
                        int pool_ref)
{
#if defined(PLATFORM_T23)
    if (pool_ref)
        return DMA_PoolAllocDescriptor(pool_ref - 1, dma, (int)size, tag);
#endif
    (void)pool_ref;
    return DMA_AllocDescriptorTop(dma, (int)size, tag);
}

static int t30_dma_allocate(IMPDMABufferInfo *dma, uint32_t size,
                            const char *tag, int pool_ref)
{
    /* Long-lived encoder buffers (kept from the first picture or channel
     * creation to DestroyChn) go to the top of the reserved arena, away
     * from the FrameSource pools that are freed and re-created from the
     * bottom whenever a channel idles; mixed in between them, a pool's
     * hole would be cut up and its re-creation could fail. */
    if (size > INT32_MAX ||
        t30_dma_take(dma, size, tag, pool_ref) != 0 ||
        !dma->phys_addr || !dma->virt_addr) {
        LOG_CODEC("T30 Helix: DMA allocation failed tag=%s size=%u", tag,
                  size);
        return -1;
    }
    memset((void *)(uintptr_t)dma->virt_addr, 0, size);
    /* /dev/rmem is a cached mapping.  Write the zeroed lines back now: a
     * dirty line evicted later would overwrite whatever the VPU has written
     * there meanwhile.  Afterwards the CPU never writes the VPU-owned
     * buffers, so no per-picture cleaning of them is needed. */
    if (DMA_RmemFlushCache((void *)(uintptr_t)dma->virt_addr, size, 1) != 0) {
        LOG_CODEC("T30 Helix: DMA writeback failed tag=%s size=%u", tag,
                  size);
        t30_dma_release(dma);
        return -1;
    }
    return 0;
}

/* #1265: a buffer only the VPU writes before anything reads it (the two
 * reference pictures: the first picture is an IDR, which writes its
 * reconstruction and predicts from nothing).  Not zeroed, as in the stock
 * libraries, whose encoder pool comes from IMP_Alloc untouched (T30 1.0.5
 * hwicodec_pf_h264e_init_bpool 0x3c250 -> video_vbm_malloc 0xb5310 ->
 * IMP_Alloc 0x2e338, no memset on the way; same in T20 3.12.0 0x4f490 and
 * T21 1.0.33 0x4b1d0): zeroing the 2 x 3.1 MB of a 1080p channel plus its
 * sub channel took about 57 ms of IMP_Encoder_CreateChn on the T30.  The
 * cache lines of the range are still dropped, so no dirty line of an
 * earlier owner can be written over the VPU's data later.
 * #1275: the same for the T21/T23 reference ring (the vendor BUF_SHARE_CFG
 * layout: the IDR writes the ring start, picture n predicts only from the
 * complete picture n-1), the two T23 references, the EMC scratch (VPU
 * side data; streams were identical in picture with a 0x00 and a 0xa5
 * fill, #799), the T23 bitstream area (the CPU reads only what the core
 * reports; the canaries set their own word) and the T10 padded planes
 * (stock T20 3.12.0 / T21 1.0.33 / T23 1.3.0 video_vbm_malloc has no
 * memset either).  OPENIMP_HELIX_ZERO_REFS=1 zeroes all of them as
 * before. */
static int t30_zero_refs(void)
{
    const char *env = getenv("OPENIMP_HELIX_ZERO_REFS");

    return env && env[0] == '1';
}

static int t30_dma_allocate_vpu(IMPDMABufferInfo *dma, uint32_t size,
                                const char *tag, int pool_ref)
{
    if (t30_zero_refs())
        return t30_dma_allocate(dma, size, tag, pool_ref);
    if (size > INT32_MAX ||
        t30_dma_take(dma, size, tag, pool_ref) != 0 ||
        !dma->phys_addr || !dma->virt_addr) {
        LOG_CODEC("T30 Helix: DMA allocation failed tag=%s size=%u", tag,
                  size);
        return -1;
    }
    if (DMA_RmemFlushCache((void *)(uintptr_t)dma->virt_addr, size, 2) != 0) {
        LOG_CODEC("T30 Helix: DMA invalidate failed tag=%s size=%u", tag,
                  size);
        t30_dma_release(dma);
        return -1;
    }
    return 0;
}

#if defined(HELIX_T21_SYNTAX) || defined(PLATFORM_T30)
/* IMP_Encoder_SetSuperFrameCfg (i264e parameter 13): the limits go to i264e_ratecontrol_init.  The OEM controller
 * does not read the mode: DISCARD codes again as REENCODE does, nothing is dropped.  NONE: helix_super_judge(). */
static void helix_eprc_super(const HWEncoderParams *hp, EprcParams *p)
{
    if (hp->super_mode != HW_SUPERFRM_REENCODE)
        return;
    p->super_set = 1u;
    p->super_i_bits = (int32_t)(hp->super_i_bits > (uint32_t)INT32_MAX ? (uint32_t)INT32_MAX : hp->super_i_bits);
    p->super_p_bits = (int32_t)(hp->super_p_bits > (uint32_t)INT32_MAX ? (uint32_t)INT32_MAX : hp->super_p_bits);
}

/* OpenIMP extra: mode NONE codes no picture again, as on the T10 / T20 (the OEM still judges with the limits) */
static int helix_super_judge(const HWEncoderParams *hp)
{
    return hp->super_mode != HW_SUPERFRM_NONE;
}
#endif

/* OEM i264e_idr_reconfig (T20 3.12.0 0x33a70, T23 1.3.0 0x36668): Color2Grey changes with the
 * next IDR.  On, a buffer of align16(width) x align16(height) / 2 bytes of
 * 127 is allocated and i264e_reconfig hands it to the VPU as the picture's
 * chroma plane; off frees it.  If the allocation fails the colour stays
 * (the OEM clears its flag the same way).  The frame itself is not
 * touched, so other channels of the same source keep their colour. */
static void t30_color2grey_idr(T30HelixEncoder *encoder)
{
    uint32_t size;
    int on = encoder->params.color2grey != 0u;

    if (on == (encoder->grey.phys_addr != 0u))
        return;
    if (!on) {
        t30_dma_release(&encoder->grey);
        IMP_LOG_INFO("Encoder", "Helix: colour on again");
        return;
    }
    size = (uint32_t)encoder->sps.i_mb_width * 16u *
           (uint32_t)encoder->sps.i_mb_height * 16u / 2u;
    if (t30_dma_allocate(&encoder->grey, size, "t30-helix-grey", encoder->pool_ref) != 0) {
        IMP_LOG_WARN("Encoder", "Helix: no memory for the grey chroma "
                     "plane (%u bytes), Color2Grey stays off", size);
        return;
    }
    memset((void *)(uintptr_t)encoder->grey.virt_addr, 127, size);
    if (DMA_RmemFlushCache((void *)(uintptr_t)encoder->grey.virt_addr, size,
                           1) != 0) {
        t30_dma_release(&encoder->grey);
        return;
    }
    IMP_LOG_INFO("Encoder", "Helix: Color2Grey from this IDR on");
}


static int t30_generate_headers(T30HelixEncoder *encoder);

/* OEM i264e_reconfig_trans_set / i264e_idr_reconfig (T20 3.12.0 0x348fc,
 * 0x339a8; T21 1.0.33 0x2d9a8): IMP_Encoder_SetH264TransCfg changes the
 * chroma QP offset with the next IDR, in the PPS (i264e_pps_init) and in
 * the command list (0x40120, H264E_T20/T21_SliceInit) together.  The T10
 * list has no such register, so a T10 keeps 0 in both.  The OEM T10 library
 * changes the PPS alone: camera A/B (vendor library on a T10, FixQP 30,
 * offset 12): chroma mean 154 -> 191 and spread 5 -> 14 from the next IDR,
 * i.e. a colour shift because the encoder quantises with offset 0 and the
 * decoder dequantises with 12; writing 0x40120 on the T10 changed nothing
 * (same shift), so there is no way to code the offset correctly. */
static void t30_chroma_qp_idr(T30HelixEncoder *encoder)
{
    int offset = (int)encoder->params.chroma_qp_offset;

#if defined(HELIX_T21_HSKIP) || defined(PLATFORM_T23)
    /* T21 1.0.33: the offset is clamped to -12..12 (a Set of 13 or 100 codes 12; camera, docs/T21_H264TRANS.md) */
    if (offset < -12)
        offset = -12;
    else if (offset > 12)
        offset = 12;
#else
    if (offset < -12 || offset > 12)
        offset = 0;
#endif
#if !defined(PLATFORM_T21) && !defined(PLATFORM_T23)
    /* T30 1.0.5 H264E_T30_SliceInit (0x366d0): 0x40120 comes from a slice
     * byte (+218) that the library only ever sets to 0; keep 0 */
    offset = 0;
#endif
#if defined(PLATFORM_T20)
    if (encoder->t10 && offset) {
        if (!encoder->chroma_qp_warned) {
            encoder->chroma_qp_warned = 1;
            IMP_LOG_WARN("Encoder", "Helix: the T10 has no chroma QP "
                         "offset, chroma_qp_index_offset %d not applied",
                         offset);
        }
        offset = 0;
    }
#endif
    if (offset == encoder->chroma_qp_offset)
        return;
    encoder->chroma_qp_offset = offset;
    encoder->pps.i_chroma_qp_index_offset = offset;
    if (t30_generate_headers(encoder) != 0) {
        IMP_LOG_WARN("Encoder", "Helix: PPS with chroma QP offset %d "
                     "failed, keeping 0", offset);
        encoder->chroma_qp_offset = 0;
        encoder->pps.i_chroma_qp_index_offset = 0;
        (void)t30_generate_headers(encoder);
        return;
    }
    IMP_LOG_INFO("Encoder", "Helix: chroma QP offset %d from this IDR on",
                 offset);
}

#if defined(PLATFORM_T23)
/* #799 step 1a: the T21 EMC layout (the default before #774, now
 * OPENIMP_T23_EMC=t21; 24/64/16/20 bytes per
 * macroblock and one page, 996 KiB at 1080p instead of 2 MiB, 468 KiB
 * at 720p instead of 936 KiB).  Tapo C500 (T23N), 1080p + 360p, 500+
 * pictures each, scratch filled with 0x00 and with 0xa5
 * (OPENIMP_T23_EMC_EXTENT=1/2): the core changed no byte in any of the
 * five buffers with OpenIMP's command list; streams in the T21 layout
 * decode clean.  OPENIMP_T23_EMC=t23 restores the earlier layout. */
#define T23_EMC_DEFAULT T21_HelixScratchLayout
#define T23_EMC_OTHER T23_HelixScratchLayout
#define T23_EMC_OTHER_NAME "t23"
#endif

#if defined(PLATFORM_T23)
/* Vendor-sized EMC scratch and reference ring by default in every mode
 * (#799 step 4 for the IVDC direct mode, #774 for normal capture): with
 * the command list made equal to the vendor 1.3.0 one (QEMU A12 diff,
 * audit issue799 FINDINGS step 4.1: 0x50000 wrap bits, 0x10010, 0x800fc,
 * 0x801cc, 0x801c0, 0x80198) the stock layout and the unrounded ring are
 * used as the vendor h264_api_enc @0xd3930 does in every mode, so main +
 * sub + JPEG fit the vendor rmem budget.  A/B switches:
 * OPENIMP_T23_EMC=vendor|t21|t23 and OPENIMP_T23_RING=vendor|64. */
static int t23_vendor_sizing_default(void)
{
    return 1;
}

static int t23_emc_vendor_layout(void)
{
    const char *env = getenv("OPENIMP_T23_EMC");

    if (env && env[0])
        return !strcmp(env, "vendor");
    return t23_vendor_sizing_default();
}

/* reference ring of picture + 256 lines without the 64-line rounding */
static int t23_ring_exact(void)
{
    const char *env = getenv("OPENIMP_T23_RING");

    if (env && env[0])
        return !strcmp(env, "vendor");
    return t23_vendor_sizing_default();
}

/* EMC scratch layout of a T23 channel: the stock 1.3.0 one by default
 * (also OPENIMP_T23_EMC=vendor); OPENIMP_T23_EMC=t21 the T21 layout
 * (T23_EMC_DEFAULT), OPENIMP_T23_EMC=t23 the earlier 24/64/16/64 (+88)
 * bytes per macroblock layout. */
static uint32_t t23_emc_layout(uint32_t mbw, uint32_t mbh,
                               uint32_t offsets[4])
{
    const char *env = getenv("OPENIMP_T23_EMC");

    if (t23_emc_vendor_layout())
        return T23_HelixScratchLayoutStock(mbw, mbh, offsets);
    if (env && !strcmp(env, T23_EMC_OTHER_NAME))
        return T23_EMC_OTHER(mbw, mbh, offsets);
    return T23_EMC_DEFAULT(mbw, mbh, offsets);
}
#endif

#if defined(PLATFORM_T23)
/* The shared bitstream area, see t30/t23_helix_bs.h.  Size: the largest
 * channel window and its page of slack (t23_bs_area_size). */
/* FrameSource channels the area size looks at (T23: 3 physical) */
#define T23_BS_FS_CHANNELS 3u

/* helix_jpeg.c (libimp only): frees the JPEG encoder's own buffer once the
 * area can take its pictures. */
extern void OpenIMP_HelixJpeg_AreaReady(void) __attribute__((weak));

static struct {
    pthread_mutex_t lock;
    IMPDMABufferInfo dma;      /* the area (0: none) */
    IMPDMABufferInfo guard;    /* EMC scratch kept after its channel left */
    const IMPDMABufferInfo *guard_emc; /* live channel scratch above it */
    uint32_t users;            /* H.264 channels on the area */
    int guard_planned;         /* guard made by Prepare for the largest
                                * channel, not yet adopted */
    uint32_t holders;          /* encoder channels of any type since
                                * CreateChn (OpenIMP_T23_HelixBs_Prepare) */
} t23_bs = { .lock = PTHREAD_MUTEX_INITIALIZER };

/* The area holds the window of the largest FrameSource channel (#768: the
 * stock vpuBs is 0x1fa400 bytes on every T23 cpu id, libimp 1.3.0
 * EncoderInit 0x4c6b4/0x4c990; sized to the pictures that can exist it is
 * smaller on sub-1080p sensors).  IMP_FrameSource_GetChnAttr is weak so
 * the encoder links without the FrameSource module (host tests). */
extern int IMP_FrameSource_GetChnAttr(int chnNum, IMPFSChnAttr *chn_attr)
    __attribute__((weak));

static uint32_t t23_bs_area_size(uint32_t need)
{
    uint32_t w[T23_BS_FS_CHANNELS] = { 0 }, h[T23_BS_FS_CHANNELS] = { 0 };
    unsigned int i;

    for (i = 0; IMP_FrameSource_GetChnAttr && i < T23_BS_FS_CHANNELS; i++) {
        IMPFSChnAttr attr;

        memset(&attr, 0, sizeof(attr));
        if (IMP_FrameSource_GetChnAttr((int)i, &attr) == 0 &&
            attr.picWidth > 0 && attr.picHeight > 0) {
            w[i] = (uint32_t)attr.picWidth;
            h[i] = (uint32_t)attr.picHeight;
        }
    }
    return t23_bs_area_bytes(w, h, T23_BS_FS_CHANNELS, need);
}

/* Lock held: the area and a kept guard go when no H.264 channel uses the
 * area and no encoder channel holds it any more. */
static void t23_bs_free_unused(void)
{
    if (t23_bs.users || t23_bs.holders)
        return;
    t30_dma_release(&t23_bs.dma);
    t30_dma_release(&t23_bs.guard);
    t23_bs.guard_emc = NULL;
    t23_bs.guard_planned = 0;
}

/* An H.264 channel that just allocated its EMC scratch takes the area for
 * its bitstream: a new area right below the scratch, or the existing one
 * when the window fits.  0 = on the area, -1 = the caller allocates a
 * window of its own (as before). */
static int t23_bs_attach(uint32_t size, const IMPDMABufferInfo *emc)
{
    const char *env = getenv("OPENIMP_T23_SHARED_BS");
    size_t used = 0, total = 0, largest = 0;
    int ret = -1;

    if (env && env[0] == '0')
        return -1;
    pthread_mutex_lock(&t23_bs.lock);
    if (t23_bs.dma.phys_addr) {
        /* made at the first CreateChn (OpenIMP_T23_HelixBs_Prepare) or by
         * an earlier H.264 channel */
        if (t23_bs.dma.size >= size) {
            t23_bs.users++;
            ret = 0;
        }
    } else {
        /* Like the stock pool, the area holds the largest window (1080p)
         * whichever channel comes first, so a main channel created after
         * the sub channel still fits; short of rmem, the size asked for.
         * Top-down: the area must end where the scratch begins, or a
         * spill could reach whatever lies in between. */
        uint32_t sizes[2] = { t23_bs_area_size(size), size };
        unsigned int k;

        for (k = size < sizes[0] ? 0u : 1u; k < 2u && ret; k++) {
            if (t30_dma_allocate_vpu(&t23_bs.dma, sizes[k], "t23-helix-bs", 0) != 0)
                continue;
            if ((uint64_t)t23_bs.dma.phys_addr + t23_bs.dma.size ==
                emc->phys_addr) {
                t23_bs.guard_emc = emc;
                t23_bs.users = 1;
                ret = 0;
                break;
            }
            IMP_LOG_WARN("Encoder", "T23 Helix: shared bitstream area "
                         "0x%08x/%u not below the EMC scratch 0x%08x",
                         t23_bs.dma.phys_addr, t23_bs.dma.size,
                         emc->phys_addr);
            t30_dma_release(&t23_bs.dma);
        }
        if (ret)
            IMP_LOG_WARN("Encoder", "T23 Helix: no shared bitstream area, "
                         "using a window of its own");
    }
    if (ret == 0) {
        (void)DMA_RmemStats(&used, &total, &largest);
        IMP_LOG_INFO("Encoder", "T23 Helix: bitstream in the shared %u-byte "
                     "area at 0x%08x (%u H.264 channel%s, JPEG borrows it; "
                     "rmem used %zu of %zu, largest free %zu)",
                     t23_bs.dma.size, t23_bs.dma.phys_addr, t23_bs.users,
                     t23_bs.users == 1u ? "" : "s", used, total, largest);
    }
    pthread_mutex_unlock(&t23_bs.lock);
    if (ret == 0 && OpenIMP_HelixJpeg_AreaReady)
        OpenIMP_HelixJpeg_AreaReady();
    return ret;
}

/* A channel being created takes over a kept guard as its own EMC scratch
 * when it is large enough and the channel's window fits the area (it then
 * attaches), so a re-created channel does not leave a second scratch
 * allocated next to the kept one. */
static int t23_bs_adopt_guard(IMPDMABufferInfo *emc, uint32_t scratch,
                              uint32_t window)
{
    int ret = -1;

    pthread_mutex_lock(&t23_bs.lock);
    /* a guard planned for the largest channel only goes to a channel of
     * that scratch size: a smaller channel created first would leave the
     * large one to allocate a second large scratch (#799) */
    if (t23_bs.dma.phys_addr && t23_bs.guard.phys_addr &&
        t23_bs.guard.size >= scratch && t23_bs.dma.size >= window &&
        (!t23_bs.guard_planned ||
         t23_bs.guard.size - scratch < 4096u)) {
        *emc = t23_bs.guard;
        memset(&t23_bs.guard, 0, sizeof(t23_bs.guard));
        t23_bs.guard_planned = 0;
        t23_bs.guard_emc = emc;
        ret = 0;
    }
    pthread_mutex_unlock(&t23_bs.lock);
    return ret;
}

/* A channel on the area is destroyed.  When its scratch is the guard, the
 * allocation moves to this module (and *emc is cleared); the last channel
 * frees the area and a kept guard. */
static void t23_bs_detach(IMPDMABufferInfo *emc)
{
    pthread_mutex_lock(&t23_bs.lock);
    if (t23_bs.guard_emc == emc) {
        t23_bs.guard = *emc;
        t23_bs.guard_planned = 0;
        memset(emc, 0, sizeof(*emc));
        t23_bs.guard_emc = NULL;
    }
    if (t23_bs.users)
        t23_bs.users--;
    t23_bs_free_unused();
    pthread_mutex_unlock(&t23_bs.lock);
}

/* EMC scratch bytes of one H.264 channel of w x h, in the layout
 * OpenIMP_T30_HelixCreate uses */
static uint32_t t23_bs_scratch_bytes(uint32_t w, uint32_t h)
{
    uint32_t offsets[4];
    uint32_t mbw = (w + 15u) / 16u, mbh = (h + 15u) / 16u;

    return t23_emc_layout(mbw, mbh, offsets);
}

/* Spill guard of an area made before any H.264 channel: the EMC scratch
 * of the largest FrameSource channel (1080p with none known), so that
 * channel adopts it as its own scratch (t23_bs_adopt_guard) and nothing
 * is spent on the guard itself. */
static uint32_t t23_bs_guard_bytes(void)
{
    uint32_t guard = 0;
    unsigned int i;

    for (i = 0; IMP_FrameSource_GetChnAttr && i < T23_BS_FS_CHANNELS; i++) {
        IMPFSChnAttr attr;
        uint32_t bytes;

        memset(&attr, 0, sizeof(attr));
        if (IMP_FrameSource_GetChnAttr((int)i, &attr) != 0 ||
            attr.picWidth <= 0 || attr.picHeight <= 0)
            continue;
        bytes = t23_bs_scratch_bytes((uint32_t)attr.picWidth,
                                     (uint32_t)attr.picHeight);
        if (bytes > guard)
            guard = bytes;
    }
    if (!guard)
        guard = t23_bs_scratch_bytes(1920u, 1080u);
    return guard;
}

/* #799: like the stock vpuBs (allocated once in EncoderInit, before any
 * channel buffer), the area exists from the first IMP_Encoder_CreateChn
 * of any type on, so the JPEG encoder never needs a buffer of its own and
 * the result does not depend on which channel streams first.  The area
 * goes right below its spill guard (top-down arena).  Every call is
 * paired with OpenIMP_T23_HelixBs_Unprepare.  0 = the area exists. */
int OpenIMP_T23_HelixBs_Prepare(void)
{
    const char *env = getenv("OPENIMP_T23_SHARED_BS");
    size_t used = 0, total = 0, largest = 0;
    int ret = 0;

    pthread_mutex_lock(&t23_bs.lock);
    t23_bs.holders++;
    if (!t23_bs.dma.phys_addr && !(env && env[0] == '0')) {
        uint32_t guard = t23_bs_guard_bytes();
        uint32_t area = t23_bs_area_size(0);

        ret = -1;
        if (!t23_bs.guard.phys_addr &&
            t30_dma_allocate_vpu(&t23_bs.guard, guard, "t23-helix-emc", 0) == 0 &&
            t30_dma_allocate_vpu(&t23_bs.dma, area, "t23-helix-bs", 0) == 0) {
            if ((uint64_t)t23_bs.dma.phys_addr + t23_bs.dma.size ==
                t23_bs.guard.phys_addr) {
                t23_bs.guard_planned = 1;
                ret = 0;
            }
            else
                IMP_LOG_WARN("Encoder", "T23 Helix: shared bitstream area "
                             "0x%08x/%u not below its guard 0x%08x",
                             t23_bs.dma.phys_addr, t23_bs.dma.size,
                             t23_bs.guard.phys_addr);
        }
        if (ret) {
            t30_dma_release(&t23_bs.dma);
            t30_dma_release(&t23_bs.guard);
            IMP_LOG_WARN("Encoder", "T23 Helix: no shared bitstream area "
                         "at channel creation (%u + %u-byte guard), the "
                         "first H.264 channel makes it", area, guard);
        } else {
            (void)DMA_RmemStats(&used, &total, &largest);
            IMP_LOG_INFO("Encoder", "T23 Helix: shared %u-byte bitstream "
                         "area at 0x%08x, %u-byte spill guard above it "
                         "(rmem used %zu of %zu, largest free %zu)",
                         t23_bs.dma.size, t23_bs.dma.phys_addr,
                         t23_bs.guard.size, used, total, largest);
        }
    } else if (!t23_bs.dma.phys_addr) {
        ret = -1;
    }
    pthread_mutex_unlock(&t23_bs.lock);
    if (ret == 0 && OpenIMP_HelixJpeg_AreaReady)
        OpenIMP_HelixJpeg_AreaReady();
    return ret;
}

void OpenIMP_T23_HelixBs_Unprepare(void)
{
    pthread_mutex_lock(&t23_bs.lock);
    if (t23_bs.holders)
        t23_bs.holders--;
    t23_bs_free_unused();
    pthread_mutex_unlock(&t23_bs.lock);
}

/* Picture jobs take the area in arrival order.  A plain mutex let the
 * H.264 channels, which unlock and lock again right away for their next
 * picture, win it over a waiting JPEG job for seconds: on the QC3 (main
 * H.264 over IVDC + sub) a JPEG job waited 1.2 s (median) to 6 s, and
 * snapshots with a 4.5 s deadline failed (HTTP 503, Lu-Fi/openimp#907).
 * The stock library holds a semaphore (bsbufsem) per picture; the ticket
 * keeps that one-job-at-a-time rule and adds FIFO order. */
static struct {
    pthread_mutex_t lock;
    pthread_cond_t turn;
    uint32_t next;             /* next ticket to hand out */
    uint32_t serving;          /* ticket that may take the area */
} t23_bs_queue = { PTHREAD_MUTEX_INITIALIZER, PTHREAD_COND_INITIALIZER, 0, 0 };

static void t23_bs_queue_enter(void)
{
    uint32_t mine;

    pthread_mutex_lock(&t23_bs_queue.lock);
    mine = t23_bs_queue.next++;
    while (mine != t23_bs_queue.serving)
        pthread_cond_wait(&t23_bs_queue.turn, &t23_bs_queue.lock);
    pthread_mutex_unlock(&t23_bs_queue.lock);
}

static void t23_bs_queue_leave(void)
{
    pthread_mutex_lock(&t23_bs_queue.lock);
    t23_bs_queue.serving++;
    pthread_cond_broadcast(&t23_bs_queue.turn);
    pthread_mutex_unlock(&t23_bs_queue.lock);
}

int OpenIMP_T23_HelixBs_Lock(uint32_t size, IMPDMABufferInfo *dma)
{
    if (!dma || !size)
        return -1;
    t23_bs_queue_enter();
    pthread_mutex_lock(&t23_bs.lock);
    if (!t23_bs.dma.phys_addr || t23_bs.dma.size < size) {
        pthread_mutex_unlock(&t23_bs.lock);
        t23_bs_queue_leave();
        return -1;
    }
    *dma = t23_bs.dma;
    return 0;
}

void OpenIMP_T23_HelixBs_Unlock(void)
{
    pthread_mutex_unlock(&t23_bs.lock);
    t23_bs_queue_leave();
}

uint32_t OpenIMP_T23_HelixBs_Size(void)
{
    uint32_t size;

    pthread_mutex_lock(&t23_bs.lock);
    size = t23_bs.dma.phys_addr ? t23_bs.dma.size : 0u;
    pthread_mutex_unlock(&t23_bs.lock);
    return size;
}
#endif

#if defined(HELIX_SHARED_BITSTREAM)
/* Shared-buffer bytes one picture needs: the CPU-written slice header area
 * and the window behind it, with a page of slack so even a full window
 * stays inside the buffer. */
static uint32_t t30_bitstream_bytes(const T30HelixEncoder *encoder)
{
#if defined(PLATFORM_T20)
    /* T20/T10: the command list has no window size; the 1 MiB window of
     * the earlier per-channel buffer, slice header area included (the
     * floor; t20_bitstream_lock takes more when rmem has it, #2297) */
    (void)encoder;
    return T30_BITSTREAM_WINDOW;
#elif defined(PLATFORM_T30)
    /* T30: the command list has no bitstream end (stock 1.0.5
     * H264E_T30_SliceInit 0x35eb0 writes only the start, 0x90024), so the
     * VPU writes a large picture past any buffer end.  The stock vpuBs
     * (0xfd200 on T30N/T30L, 0x258000 otherwise) relies on its rate control
     * alone; at 1080p a noisy picture overran it and hung the encoder
     * (#697).  The shared buffer therefore has at least the earlier
     * per-channel size, width x height x 2, of the largest channel, and the
     * pool size when that is larger.  Every picture gets the whole buffer. */
    {
        uint32_t pool = OpenIMP_HelixBitstream_PoolSize();
        uint64_t need = (uint64_t)encoder->params.width *
                        encoder->params.height * 2u;

        if (need > UINT32_MAX - 4096u)
            need = UINT32_MAX - 4096u;
        return (uint32_t)need > pool ? (uint32_t)need : pool;
    }
#else
    return (encoder->bitstream_kib << 10) + 4096u;
#endif
}
#endif

#if !defined(HELIX_T21_SYNTAX)
static void hs_attr(const HWEncoderParams *hp, HSkipAttr *a);

/* SPS max_num_ref_frames of T10/T20/T30, from the channel and not only from the running structure.
 * OEM T30 1.0.5 i264e_validate_parameters (.so 0x49380-0x493c8; T20 3.12.0 0x31450-0x31474):
 * refs = maxHSkipType >= N4X ? 2 : 1 (a negative maxHSkipType takes the current type, .so 0x49994);
 * i264e_sps_init (.so 0x437fc-0x43824) copies it, i264e_idr_reconfig re-runs both, so every SPS
 * rebuild (frame rate, level, crop) keeps it.  Beyond the vendor: 2 also while a structure runs
 * (N2X keeps the long-term base picture and a short-term ENHANCE reference, which one reference
 * does not hold; docs/OPENIMP_BEYOND_VENDOR.md). */
static int t30_sps_num_ref(const HWEncoderParams *hp, int running)
{
    uint32_t max = (hp->hskip_flags & HW_HSKIP_MAX_MASK) >> HW_HSKIP_MAX_SHIFT;
    HSkipAttr a;

    if (running)
        return 2;
    if (max)
        return max - 1u >= 2u ? 2 : 1;
    hs_attr(hp, &a);
    return a.type >= 2u ? 2 : 1;
}
#endif

static void t30_init_parameter_sets(T30HelixEncoder *encoder)
{
    h264_sps_t *sps = &encoder->sps;
    h264_pps_t *pps = &encoder->pps;
    uint32_t aligned_width = (encoder->params.width + 15u) & ~15u;
    uint32_t aligned_height = (encoder->params.height + 15u) & ~15u;

    memset(sps, 0, sizeof(*sps));
    sps->i_id = 0;
    sps->i_profile_idc = PROFILE_HIGH;
    sps->i_log2_max_frame_num = 10;
    sps->i_poc_type = 2;
#if defined(HELIX_T21_SYNTAX)
    sps->i_num_ref_frames = 2;
    sps->b_gaps_in_frame_num_value_allowed = 1;
    sps->b_vui = 1;
    sps->vui.b_timing_info_present = 1;
    sps->vui.i_num_units_in_tick = encoder->params.fps_den
        ? encoder->params.fps_den : 1u;
    sps->vui.i_time_scale = (encoder->params.fps_num
        ? encoder->params.fps_num : 25u) * 2u;
    sps->vui.b_fixed_frame_rate = 1;
    /* range of the frames (#2553; the vendor writes no signal type, which players take for limited).  Limited is
     * written too: a decoder keeps the last range when the signal type goes away */
    sps->vui.i_vidformat = 5;
    sps->vui.b_signal_type_present = openimp_vui_range() >= 0 || openimp_vui_matrix_or_none() != 0;
    sps->vui.b_fullrange = openimp_vui_range() > 0;
    /* matrix of the ISP's CSC (#2568; BT.601 from the start), none with OPENIMP_VUI_MATRIX=0 */
    if (openimp_vui_matrix_or_none()) {
        sps->vui.b_color_description_present = 1;
        sps->vui.i_colorprim = 1;
        sps->vui.i_transfer = 1;
        sps->vui.i_colmatrix = (int)openimp_vui_matrix_or_none();
    }
#else
    sps->i_num_ref_frames = t30_sps_num_ref(&encoder->params, encoder->hs_on);
    /* OEM i264e_sps_init T30 .so 0x43854/0x4386c, T20 0x2b944/0x2b95c: gaps_in_frame_num_value_allowed_flag
     * is 1 in every SPS (written after max_num_ref_frames by i264e_sps_write) */
    sps->b_gaps_in_frame_num_value_allowed = 1;
#endif
    sps->i_level_idc = (int)t30_h264_level(
        encoder->params.width, encoder->params.height,
        encoder->params.fps_num, encoder->params.fps_den,
        encoder->params.bitrate, (uint32_t)sps->i_num_ref_frames);
    sps->i_mb_width = (int)(aligned_width / 16u);
    sps->i_mb_height = (int)(aligned_height / 16u);
    sps->b_frame_mbs_only = 1;
    sps->b_direct8x8_inference = 1;
    sps->i_chroma_format_idc = CHROMA_420;
    if (aligned_width != encoder->params.width ||
        aligned_height != encoder->params.height) {
        sps->b_crop = 1;
        sps->crop.i_right = (int)(aligned_width - encoder->params.width);
        sps->crop.i_bottom = (int)(aligned_height - encoder->params.height);
    }
    if (encoder->crop_on) {
        sps->b_crop = 1;
        sps->crop.i_left = (int)encoder->crop_x;
        sps->crop.i_top = (int)encoder->crop_y;
        sps->crop.i_right = (int)(aligned_width - encoder->crop_x -
                                  encoder->crop_w);
        sps->crop.i_bottom = (int)(aligned_height - encoder->crop_y -
                                   encoder->crop_h);
    }

    memset(pps, 0, sizeof(*pps));
    pps->i_id = 0;
    pps->i_sps_id = 0;
    pps->b_cabac = 1;
    pps->i_num_slice_groups = 1;
    pps->i_num_ref_idx_l0_default_active = 1;
    pps->i_num_ref_idx_l1_default_active = 1;
    pps->i_pic_init_qp = 26;
    pps->i_pic_init_qs = 26;
    pps->b_deblocking_filter_control = 1;
#if defined(HELIX_T21_SYNTAX)
    pps->b_transform_8x8_mode = 1;
#endif
    pps->i_chroma_qp_index_offset = encoder->chroma_qp_offset;
}

static int t30_annexb_nal(bs_t *bits, uint8_t *destination,
                          uint32_t capacity, int type, int priority)
{
    T30AnnexBWriter writer;

    if (t30_annexb_begin(&writer, destination, capacity, type,
                         priority) != 0 ||
        t30_annexb_append(&writer, bits->p_start,
                          (uint32_t)bs_pos(bits) / 8u) != 0)
        return -1;
    return (int)(writer.output - destination);
}

#if defined(HELIX_T21_SYNTAX)
int OpenIMP_T21_PpsWithChromaOffset(bs_t *bits, int offset);

/* The T21 PPS (t21_high_profile_pps, with its scaling matrices) with
 * another chroma_qp_index_offset: the RBSP bits are copied, the two se(v)
 * fields chroma_qp_index_offset (payload bit 12, 0 there: '1') and
 * second_chroma_qp_index_offset (the bit before the stop bit, '1') are
 * rewritten.  Returns -1 if the blob does not have that shape. */
int OpenIMP_T21_PpsWithChromaOffset(bs_t *bits, int offset)
{
    const uint8_t *rbsp = t21_high_profile_pps + 5;
    uint32_t n = (uint32_t)sizeof(t21_high_profile_pps) - 5u;
    uint32_t stop, i;

#define T21_PPS_BIT(k) ((rbsp[(k) >> 3] >> (7u - ((k) & 7u))) & 1u)
    for (stop = n * 8u; stop > 0u && !T21_PPS_BIT(stop - 1u); stop--)
        ;
    if (stop < 16u || !T21_PPS_BIT(12u) || !T21_PPS_BIT(stop - 2u))
        return -1;
    stop--;                     /* the stop bit */
    for (i = 0; i < 12u; i++)
        bs_write1(bits, T21_PPS_BIT(i));
    bs_write_se(bits, offset);
    for (i = 13u; i < stop - 1u; i++)
        bs_write1(bits, T21_PPS_BIT(i));
    bs_write_se(bits, offset);
#undef T21_PPS_BIT
    bs_rbsp_trailing(bits);
    bs_flush(bits);
    return 0;
}
#endif

#if defined(HELIX_HOST_TEST)
/* host tests: the next n header builds fail like an SPS NAL that does not fit */
int openimp_helix_test_fail_headers;
#endif

static int t30_generate_headers(T30HelixEncoder *encoder)
{
    uint8_t temporary[512];
    bs_t bits;
    int length;

    memset(temporary, 0, sizeof(temporary));
    encoder->headers_size = 0;
#if defined(HELIX_HOST_TEST)
    if (openimp_helix_test_fail_headers > 0) {
        openimp_helix_test_fail_headers--;
        return -1;
    }
#endif
    bs_init(&bits, temporary, sizeof(temporary));
    h264e_sps_write(&bits, &encoder->sps);
    length = t30_annexb_nal(&bits, encoder->headers,
                            sizeof(encoder->headers), NAL_SPS,
                            NAL_PRIORITY_HIGHEST);
    if (length < 0)
        return -1;
    encoder->headers_size = (uint32_t)length;

#if defined(HELIX_T21_SYNTAX)
    if (encoder->chroma_qp_offset) {
        memset(temporary, 0, sizeof(temporary));
        bs_init(&bits, temporary, sizeof(temporary));
        if (OpenIMP_T21_PpsWithChromaOffset(&bits,
                                            encoder->chroma_qp_offset) != 0)
            return -1;
        length = t30_annexb_nal(&bits,
                                encoder->headers + encoder->headers_size,
                                sizeof(encoder->headers) -
                                encoder->headers_size,
                                NAL_PPS, NAL_PRIORITY_HIGHEST);
        if (length < 0)
            return -1;
        encoder->headers_size += (uint32_t)length;
        return 0;
    }
    if (sizeof(t21_high_profile_pps) >
        sizeof(encoder->headers) - encoder->headers_size)
        return -1;
    memcpy(encoder->headers + encoder->headers_size,
           t21_high_profile_pps, sizeof(t21_high_profile_pps));
    encoder->headers_size += sizeof(t21_high_profile_pps);
#else
    memset(temporary, 0, sizeof(temporary));
    bs_init(&bits, temporary, sizeof(temporary));
    h264e_pps_write(&bits, &encoder->sps, &encoder->pps);
    length = t30_annexb_nal(&bits,
                            encoder->headers + encoder->headers_size,
                            sizeof(encoder->headers) - encoder->headers_size,
                            NAL_PPS, NAL_PRIORITY_HIGHEST);
    if (length < 0)
        return -1;
    encoder->headers_size += (uint32_t)length;
#endif
    return 0;
}

#if defined(PLATFORM_T20)
/* The stock T10/T20 libimp is one binary that picks its T10 or T20 slice
 * programming from the SoC id (get_cpu_id: 0x1300002c, family 1, id 5 is
 * T10, id 0x2000 is T20).  OPENIMP_HELIX_SOC=t10|t20 overrides the probe. */
static int t30_soc_is_t10(void)
{
    const char *forced = getenv("OPENIMP_HELIX_SOC");
    volatile uint32_t *regs;
    uint32_t soc_id;
    long page;
    int fd;

    if (forced && (forced[0] == 't' || forced[0] == 'T')) {
        if (!strcmp(forced + 1, "10"))
            return 1;
        if (!strcmp(forced + 1, "20"))
            return 0;
    }
    page = sysconf(_SC_PAGESIZE);
    if (page <= 0)
        page = 4096;
    fd = open("/dev/mem", O_RDONLY | O_SYNC | O_CLOEXEC);
    if (fd < 0)
        return 0;
    regs = mmap(NULL, (size_t)page, PROT_READ, MAP_SHARED, fd,
                (off_t)(0x1300002cu & ~((uint32_t)page - 1u)));
    close(fd);
    if (regs == MAP_FAILED)
        return 0;
    soc_id = regs[(0x1300002cu & ((uint32_t)page - 1u)) / 4u];
    munmap((void *)regs, (size_t)page);
    return (soc_id >> 28) == 1u && ((soc_id >> 12) & 0xffffu) == 5u;
}
#endif

#if defined(PLATFORM_T30)
/* HWEncoderParams.mb_rc (IMP_Encoder_SetMbRC) on the T30 (#217):
 * HW_MBRC_DEFAULT keeps the current setting; the controller computes the
 * macroblock rate control for every picture either way (as the OEM), the
 * switch only decides whether the command list carries it. */
static void t30_mbrc_set(T30HelixEncoder *encoder, uint32_t mb_rc)
{
    int on;

    if (mb_rc != HW_MBRC_ON && mb_rc != HW_MBRC_OFF)
        return;
    on = mb_rc == HW_MBRC_ON;
    if (on == encoder->eprc30_mbrc_on)
        return;
    encoder->eprc30_mbrc_on = on;
    IMP_LOG_INFO("Encoder", "T30 eprc: macroblock rate control %s",
                 on ? "on" : "off");
}
#endif

/* IMP_Encoder_SetFisheyeEnableStatus, picture part (#357, #397): the vendor
 * hwicodec H.264 encoders (T10/T20 3.12.0 hwicodec_pf_h264e_t10/t20_enc, T21
 * 1.0.33 and T23 1.3.0 hwicodec_pf_h264e_t21_enc, T30 1.0.5
 * hwicodec_pf_h264e_t30_enc) call embed_watermark(ctx, luma, mb_width * 16,
 * mb_height * 16) on the source picture of every hardware run of an I slice
 * while the flag is set (watermark_init at channel creation), so a re-encoded
 * I picture is marked again.  The luma is rewritten in place (src/watermark):
 * sync those rows for the CPU first (dir 2, as the T20 rate control does
 * before it reads the luma), write them back after. */
static void helix_watermark(const T30HelixEncoder *encoder,
                            const IMPFrameInfo *frame, int idr)
{
    uint8_t *luma;
    uint32_t stride, bytes;

    if (!encoder->params.fisheye || !idr || !frame->virAddr)
        return;
    luma = (uint8_t *)(uintptr_t)frame->virAddr;
    stride = (uint32_t)encoder->sps.i_mb_width * 16u;
    bytes = stride * (WATERMARK_HEIGHT - 1u) + WATERMARK_WIDTH;
    (void)DMA_RmemFlushCache(luma, bytes, 2);
    if (watermark_embed(luma, (int)stride, encoder->sps.i_mb_height * 16) == 0)
        (void)DMA_RmemFlushCache(luma, bytes, 1);
}

#if defined(PLATFORM_T23)
#define T23_EMC_CANARY_BYTE 0xa5u
/* The macroblock map of a picture with intra refresh, in the 0x30050
 * buffer (2 bytes per macroblock, both scratch layouts). */
static void t23_gdr_map(T30HelixEncoder *encoder, const EprcGdr *g)
{
    uint8_t *map;

    if (!g->on || !encoder->emc.virt_addr || !encoder->scratch_offset[1])
        return;
    map = (uint8_t *)(uintptr_t)encoder->emc.virt_addr +
          encoder->scratch_offset[1];
    EPRC_GdrMap(g, (uint16_t *)(void *)map);
    if (DMA_RmemFlushCache(map, g->mbs * 2u, 1) != 0)
        return;
    encoder->gdr = *g;
}

/* #774 device check (vendor layout only, the default, and
 * OPENIMP_T23_EMC_CANARY=1): the stock 1.3.0 layout ends 0xa00 bytes
 * after 0x30054; fill what lies beyond it in our allocation with a pattern
 * and report any byte the core writes there.  In the T21 layout these
 * bytes are live scratch, so nothing is armed then. */
static void t23_emc_canary_arm(T30HelixEncoder *encoder)
{
    const char *env = getenv("OPENIMP_T23_EMC_CANARY");
    uint32_t off;

    encoder->emc_canary_off = 0;
    if (!env || env[0] != '1' || !encoder->emc.virt_addr ||
        !encoder->scratch_offset[1] || !t23_emc_vendor_layout())
        return;
    off = (encoder->scratch_offset[2] + 0xa00u + 0xffu) & ~0xffu;
    if (off >= encoder->scratch_size || encoder->scratch_size > encoder->emc.size)
        return;
    memset((uint8_t *)(uintptr_t)encoder->emc.virt_addr + off,
           T23_EMC_CANARY_BYTE, encoder->scratch_size - off);
    (void)DMA_RmemFlushCache((uint8_t *)(uintptr_t)encoder->emc.virt_addr + off,
                             encoder->scratch_size - off, 1);
    encoder->emc_canary_off = off;
    IMP_LOG_NOTICE("Encoder", "T23 Helix: EMC canary %ux%u: %u bytes at "
                   "+0x%x of the %u-byte scratch", encoder->params.width,
                   encoder->params.height, encoder->scratch_size - off, off,
                   encoder->scratch_size);
}

static void t23_emc_canary_check(T30HelixEncoder *encoder)
{
    const uint8_t *p;
    uint32_t i, n, bad = 0, first = 0;

    if (!encoder->emc_canary_off || encoder->frame_number % 25u)
        return;
    p = (const uint8_t *)(uintptr_t)encoder->emc.virt_addr +
        encoder->emc_canary_off;
    n = encoder->scratch_size - encoder->emc_canary_off;
    (void)DMA_RmemFlushCache((void *)p, n, 2);
    for (i = 0; i < n; i++)
        if (p[i] != T23_EMC_CANARY_BYTE && !bad++)
            first = i;
    if (bad)
        encoder->emc_canary_hits++;
    if (bad || encoder->frame_number == 25u ||
        encoder->frame_number % 2500u == 0u)
        IMP_LOG_NOTICE("Encoder", "T23 Helix: EMC canary %ux%u frame=%u: %s "
                       "(%u bytes changed, first at +0x%x; %u hits so far)",
                       encoder->params.width, encoder->params.height,
                       encoder->frame_number, bad ? "OVERWRITTEN" : "intact",
                       bad, bad ? encoder->emc_canary_off + first : 0u,
                       encoder->emc_canary_hits);
    if (bad)
        t23_emc_canary_arm(encoder);
}
#endif

#if defined(PLATFORM_T23)
/* #799 step 1a device check: OPENIMP_T23_EMC_EXTENT=1 reads back the
 * zero-filled scratch (=2: filled with 0xa5 at creation, so writes of
 * zero show too) and reports per EMC buffer (0x30018, 0x3004c, 0x30050,
 * 0x30054, 0x30058) the highest byte the core changed, in bytes per
 * macroblock, after pictures 1, 2, 3, 25, 100, 250 and every 500th.
 * Research only; the T21 layout (24/64/16/20 bytes per macroblock and one
 * page) is safe on a T23 when no buffer goes past it. */
static void t23_emc_extent_arm(T30HelixEncoder *encoder)
{
    const char *env = getenv("OPENIMP_T23_EMC_EXTENT");

    encoder->emc_extent_fill = 0;
    if (!env || (env[0] != '1' && env[0] != '2') || !encoder->emc.virt_addr ||
        !encoder->scratch_offset[3] || encoder->scratch_size > encoder->emc.size ||
        t23_emc_vendor_layout())
        return;
    memset(encoder->emc_extent_max, 0, sizeof(encoder->emc_extent_max));
    /* an adopted guard holds an earlier channel's data: always refill */
    encoder->emc_extent_fill = env[0] == '2' ? 0xa5u + 1u : 1u;
    memset((void *)(uintptr_t)encoder->emc.virt_addr,
           (int)(encoder->emc_extent_fill - 1u), encoder->scratch_size);
    (void)DMA_RmemFlushCache((void *)(uintptr_t)encoder->emc.virt_addr,
                             encoder->scratch_size, 1);
    IMP_LOG_NOTICE("Encoder", "T23 Helix: EMC extent probe %ux%u fill 0x%02x: "
                   "buffers at +0/+0x%x/+0x%x/+0x%x/+0x%x of %u bytes",
                   encoder->params.width, encoder->params.height,
                   encoder->emc_extent_fill - 1u, encoder->scratch_offset[0],
                   encoder->scratch_offset[1], encoder->scratch_offset[2],
                   encoder->scratch_offset[3], encoder->scratch_size);
}

static void t23_emc_extent_check(T30HelixEncoder *encoder)
{
    static const uint16_t reg[5] = { 0x0018u, 0x004cu, 0x0050u, 0x0054u,
                                     0x0058u };
    const uint8_t *p = (const uint8_t *)(uintptr_t)encoder->emc.virt_addr;
    uint32_t start[6], mbs, n = encoder->frame_number;
    uint8_t fill;
    char line[320];
    int len = 0, grew = 0;
    unsigned int b;

    if (!encoder->emc_extent_fill ||
        !(n == 1u || n == 2u || n == 3u || n == 25u || n == 100u ||
          n == 250u || n % 500u == 0u))
        return;
    fill = (uint8_t)(encoder->emc_extent_fill - 1u);
    mbs = ((encoder->params.width + 15u) / 16u) *
          ((encoder->params.height + 15u) / 16u);
    start[0] = 0;
    for (b = 0; b < 4u; b++)
        start[b + 1u] = encoder->scratch_offset[b];
    start[5] = encoder->scratch_size;
    (void)DMA_RmemFlushCache((void *)p, encoder->scratch_size, 2);
    for (b = 0; b < 5u; b++) {
        uint32_t i = start[b + 1u], hi = 0, changed = 0, k;

        for (k = start[b]; k < start[b + 1u]; k++)
            if (p[k] != fill)
                changed++;
        while (i > start[b])
            if (p[--i] != fill) {
                hi = i - start[b] + 1u;
                break;
            }
        if (hi > encoder->emc_extent_max[b]) {
            encoder->emc_extent_max[b] = hi;
            grew = 1;
        }
        len += snprintf(line + len, sizeof(line) - (size_t)len,
                        " 0x30%03x:%u/%u(%u.%02u B/MB,%u chg)", reg[b], hi,
                        start[b + 1u] - start[b],
                        mbs ? hi / mbs : 0u,
                        mbs ? (hi % mbs) * 100u / mbs : 0u, changed);
        if (len >= (int)sizeof(line))
            break;
    }
    if (grew || n <= 3u || n % 500u == 0u)
        IMP_LOG_NOTICE("Encoder", "T23 Helix: EMC extent %ux%u frame=%u:%s",
                       encoder->params.width, encoder->params.height, n,
                       line);
}
#endif

/* A frame the VPU can read: in memory (phyAddr), or on the T23 over IVDC
 * (direct mode, openimp_t23_ivdc.c). */
static int t30_frame_readable(const IMPFrameInfo *frame)
{
#if defined(PLATFORM_T23)
    if (OpenIMP_T23_IvdcFrame(frame))
        return 1;
#endif
    return frame->phyAddr != 0;
}

#if defined(HELIX_T21_SYNTAX)
/* T21: the T23 controller revision (OPENIMP_T21_EPRC=23, an A/B aid) is
 * only built in with -DOPENIMP_T21_EPRC_AB=1 (build-t21.sh
 * OPENIMP_T21_EPRC_AB=1); otherwise the T21 revision is the only one and
 * the link drops eprc.c's controller (about 30 KiB). */
#if defined(PLATFORM_T23)
#define HELIX_EPRC_IS_T21(enc) 0
#elif defined(OPENIMP_T21_EPRC_AB) && OPENIMP_T21_EPRC_AB
#define HELIX_EPRC_IS_T21(enc) ((enc)->eprc_t21)
#else
#define HELIX_EPRC_IS_T21(enc) ((void)(enc), 1)
#endif

/* 0x5007c: FRAME_END keeps 0x500f0 / 0x500e8 / 0x500ec of a picture in the
 * controller state +172 / +176 / +180 (T23 1.3.0 0xca1ac, T21 1.0.33
 * 0x9a0e0), h264_api_enc reads them for the next one (#2438). */
static uint32_t helix_mean_motion(const T30HelixEncoder *encoder)
{
    const uint8_t *state = encoder->eprc.p +
                           (HELIX_EPRC_IS_T21(encoder) ? 336 : 352);
    uint32_t v[3];

    memcpy(v, state + 172, sizeof(v));
    return T21_H264_MeanMotion(v[0], v[1], v[2]);
}
#endif

static void t30_fill_slice(T30HelixEncoder *encoder,
                           const IMPFrameInfo *frame, uint32_t qp,
                           int idr, unsigned int output_index)
{
    PlatformH264SliceConfig *slice = &encoder->slice;

    memset(slice, 0, sizeof(*slice));
    slice->slice_type = idr ? 0u : 1u;
    slice->mb_width = (uint8_t)encoder->sps.i_mb_width;
    slice->mb_height = (uint8_t)encoder->sps.i_mb_height;
    slice->first_mby = 0;
    slice->last_mby = (uint8_t)(slice->mb_height - 1u);
    slice->qp = (uint8_t)qp;
    slice->width = (uint16_t)encoder->params.width;
    slice->height = (uint16_t)encoder->params.height;
    slice->cabac_state = encoder->cabac.state;
    slice->raw_format = T30_NV12_MODE;
    /* H264E_T21/T30/T20_SliceInit pack (slice byte & 0xf) << 24 into 0x4010c; the
     * enc function copies it from node +0x0c of the soc_vpu channel request
     * (T21 ctx +0x3144, T30/T20 ctx +0x3134): the channel_id (#958) */
    slice->vpu_channel = (uint8_t)encoder->channel.channel_id;
    slice->stride[0] = (int)encoder->params.width;
    slice->stride[1] = (int)encoder->params.width;
#if defined(PLATFORM_T30)
    {
        /* #236 debug: OPENIMP_T30_FSC=<hex> replaces the OEM REG_MCE_FSC
         * word (e.g. 0x88080303 = with FSE, 0 = the old open value). */
        static int fsc_read;
        static int fsc_set;
        static uint32_t fsc_word;

        if (!fsc_read) {
            const char *env = getenv("OPENIMP_T30_FSC");

            fsc_read = 1;
            if (env && *env) {
                fsc_word = (uint32_t)strtoul(env, NULL, 16);
                fsc_set = 1;
            }
        }
        slice->fsc_override = (uint8_t)fsc_set;
        slice->fsc_word = fsc_word;
    }
    if (encoder->eprc30_on && encoder->eprc30_mbrc_on) {
        Eprc30MbRc m;

        /* the slice block this try is coded with (EPRC30_FrameStart, or
         * FrameEnd before a re-encode) */
        EPRC30_MbRcRegs(encoder->eprc30_slice, !idr, &m);
        slice->mbrc = 1;
        slice->mbrc_qp_flags = m.qp_flags;
        memcpy(slice->mbrc_regs, m.reg, sizeof(slice->mbrc_regs));
        slice->mbrc_bu_on = (uint8_t)m.bu_on;
        slice->mbrc_bu_n = (uint16_t)m.bu_n;
        memcpy(slice->mbrc_bu, m.bu, sizeof(slice->mbrc_bu));
        slice->mbrc_bu_tgt = m.bu_fresh ? encoder->eprc30.bu_tgt : NULL;
        if (encoder->eprc30_mbrc_log &&
            encoder->eprc30_mbrc_pictures++ % encoder->eprc30_mbrc_log == 0u)
            IMP_LOG_INFO("Encoder", "Helix eprc: frame=%u qp=%u macroblock "
                         "rate control 0x40074|=%x 0x4007c..90=%08x %08x "
                         "%08x %08x %08x %08x 0x40078=%08x 0x400a4..c8=%08x "
                         "%08x %08x %08x %08x %08x basic unit %d/%u",
                         encoder->frame_number, qp, m.qp_flags, m.reg[0],
                         m.reg[1], m.reg[2], m.reg[3], m.reg[4], m.reg[5],
                         m.reg[6], m.reg[7], m.reg[8], m.reg[9], m.reg[10],
                         m.reg[11], m.reg[12], m.bu_on, m.bu_n);
    }
#endif
    slice->raw[0] = frame->phyAddr;
    /* T30 FrameSource lays NV12 chroma after the macroblock-aligned luma
     * plane, not immediately after the visible-height plane. */
    slice->raw[1] = frame->phyAddr +
                    (uint32_t)encoder->sps.i_mb_width * 16u *
                    (uint32_t)encoder->sps.i_mb_height * 16u;
    slice->raw[2] = 0;
#if defined(PLATFORM_T23)
    /* IVDC frame: the source is the IVDC block, luma +0x20 (0x80000000)
     * and chroma +0x20 | 0x1000000 (vendor do_channel_process @0x5a040,
     * channel +0x4a0/+0x4a4) */
    slice->raw_stride = 0;
    if (OpenIMP_T23_IvdcFrame(frame)) {
        slice->raw[0] = frame->direct_phyAddr;
        slice->raw[1] = frame->direct_phyAddr | T23_IVDC_SRC_UV_BIT;
        /* the IVDC lines sit 0x1000 apart (vendor: 0x40038 and 0xb0010
         * = 0x10001000 for IVDC pictures, 0x50064 keeps the width) */
        slice->raw_stride = 0x1000u;
    }
#endif
    if (encoder->grey.phys_addr
#if defined(PLATFORM_T23)
        && !encoder->ivdc_on    /* direct input has no chroma plane to swap */
#endif
       )
        slice->raw[1] = encoder->grey.phys_addr;
#if defined(PLATFORM_T30)
    if (encoder->bs_now && idr && encoder->bs_filled) {
        /* OPENIMP_T30_BLACK_START: the black IDR reads the reconstruction
         * buffer it does not write (t30_black_start_input), laid out as
         * the frame (luma, chroma at the macroblock-aligned luma size) */
        unsigned int idle = output_index ? 0u : 1u;

        slice->raw[0] = encoder->reference[idle].y;
        slice->raw[1] = encoder->reference[idle].c;
    }
#endif
    if (!idr) {
#if defined(HELIX_HSKIP)
        slice->reference_y = encoder->reference[encoder->ref_sel].y;
        slice->reference_c = encoder->reference[encoder->ref_sel].c;
#else
        slice->reference_y = encoder->reference[encoder->reference_index].y;
        slice->reference_c = encoder->reference[encoder->reference_index].c;
#endif
    }
    /* An IDR without the ring has reference address 0, like the vendor
     * (T21 1.0.33 0x20420, T23 1.3.0 hwicodec 0x29218). */
    slice->output_y = encoder->reference[output_index].y;
    slice->output_c = encoder->reference[output_index].c;
#if defined(HELIX_T21_SYNTAX)
    if (encoder->ref_share) {
        T21RefRingPos pos;

        t21_ref_ring_pos(&encoder->ring,
                         (idr || !encoder->have_reference)
                             ? 0u : encoder->ring_n + 1u, &pos);
        slice->ref_share = 1;
        slice->reference_y = pos.ref_y;
        slice->reference_c = pos.ref_c;
        slice->output_y = pos.recon_y;
        slice->output_c = pos.recon_c;
        slice->ring_start_y = pos.start_y;
        slice->ring_start_c = pos.start_c;
        slice->ring_end_y = pos.end_y;
        slice->ring_end_c = pos.end_c;
#if defined(PLATFORM_T23)
        slice->ring_wrap_rows = pos.wrap_rows;
#else
        slice->ring_wrap_rows = pos.wrap_rows_t21;
#endif
        slice->ring_flags = encoder->ring_flags;
        slice->ring_b0 = encoder->ring_b0;
        if (encoder->ref_share_debug)
            IMP_LOG_INFO("Encoder", "Helix ring: n=%llu %s recon=%08x/%08x "
                         "ref=%08x/%08x wrap=%u flags=%x",
                         (unsigned long long)((idr || !encoder->have_reference)
                             ? 0u : encoder->ring_n + 1u),
                         idr ? "IDR" : "P", pos.recon_y, pos.recon_c,
                         pos.ref_y, pos.ref_c, slice->ring_wrap_rows,
                         encoder->ring_flags);
    }
#endif
    slice->bitstream = encoder->temporary.phys_addr + T30_SLICE_OFFSET;
    slice->descriptor = (uint32_t *)(uintptr_t)encoder->descriptor.virt_addr;
    slice->descriptor_words = encoder->descriptor.size / sizeof(uint32_t);
#if defined(HELIX_T21_SYNTAX)
    slice->scratch_base = encoder->emc.phys_addr;
    memcpy(slice->scratch_offset, encoder->scratch_offset,
           sizeof(slice->scratch_offset));
    slice->bitstream_kib = encoder->bitstream_kib;
    slice->source_padded = encoder->source_padded;
#if defined(PLATFORM_T23)
    slice->bsf_stop = (uint8_t)(encoder->bsf_stop != 0);
#endif
    if (encoder->eprc_on) {
        slice->ctrl_set = 1;
        slice->ctrl[0] = encoder->eprc_ctrl[0];
        slice->ctrl[1] = encoder->eprc_ctrl[1];
        slice->mean_motion = helix_mean_motion(encoder);
#if defined(PLATFORM_T23)
        slice->gdr = encoder->gdr.on;
        slice->gdr_refresh = encoder->gdr.refresh;
#endif
    }
    if (encoder->eprc_on && encoder->mbrc_on) {
        slice->mbrc = 1;
        slice->mbrc_qp_flags = encoder->eprc_mbrc.qp_flags;
        memcpy(slice->mbrc_regs, encoder->eprc_mbrc.reg,
               sizeof(slice->mbrc_regs));
        if (encoder->mbrc_log &&
            encoder->mbrc_pictures++ % encoder->mbrc_log == 0u)
            IMP_LOG_INFO("Encoder", "Helix eprc: frame=%u qp=%u macroblock "
                         "rate control 0x40074|=%x 0x40078=%08x "
                         "0x4007c..88=%08x %08x %08x %08x SAS offsets "
                         "%08x %08x", encoder->frame_number, qp,
                         slice->mbrc_qp_flags, slice->mbrc_regs[0],
                         slice->mbrc_regs[1], slice->mbrc_regs[2],
                         slice->mbrc_regs[3], slice->mbrc_regs[4],
                         slice->mbrc_regs[5], slice->mbrc_regs[6]);
    }
#endif
    if (encoder->roi_hw)
        memcpy(slice->roi, encoder->roi, sizeof(slice->roi));
#if defined(PLATFORM_T20) || defined(PLATFORM_T23)
    /* IMP_Encoder_SetFisheyeEnableStatus: i264e_icodec_enc clears the ROI table of every try and codes
     * the top-left 64x32 pixels at QP <= 15 on I slices and whole-second pictures (src/fisheye).
     * T23 1.3.0: the same function (0x42a2c, flag at i264e parameter +0x1d4), and unlike T21 the T23
     * hardware programs the table (hwicodec_pf_h264e_t21_enc copies it to slice +752, docs/ROI.md) */
    if (encoder->params.fisheye)
        fisheye_roi(1, encoder->frame_number, idr, encoder->params.fps_num, encoder->params.fps_den, (int)qp,
                    slice->roi);
#elif defined(HELIX_T21_HSKIP)
    /* T21: the vendor's i264e_icodec_enc builds the same table, but its hardware path never reads it
     * (docs/T21_FISHEYE.md): with the flag the application's table is gone and no region 0 is coded */
    if (encoder->params.fisheye)
        fisheye_roi_hw(1, 1, encoder->frame_number, idr, encoder->params.fps_num, encoder->params.fps_den, (int)qp,
                       slice->roi);
#endif
    slice->chroma_qp_offset = (int8_t)encoder->chroma_qp_offset;
}

/* the encoder's IDR distance is never longer than the GOP the rate control
 * keeps its arrays for (EPRC_GOP_MAX, #2344) */
static uint32_t helix_gop_cap(uint32_t gop)
{
    return gop > 0xffffu ? 0xffffu : gop;
}

/* Fill unset or out-of-range rate-control fields from `fallback`, then from
 * the encoder defaults. */
static void t30_normalize_params(HWEncoderParams *params,
                                 const HWEncoderParams *fallback)
{
    uint32_t swap;

    if (!params->fps_num || !params->fps_den) {
        params->fps_num = fallback ? fallback->fps_num : 0u;
        params->fps_den = fallback ? fallback->fps_den : 0u;
    }
    if (!params->gop_length)
        params->gop_length = fallback ? fallback->gop_length : 25u;
    params->gop_length = helix_gop_cap(params->gop_length);
    if (!params->bitrate && fallback)
        params->bitrate = fallback->bitrate;
    if (!params->qp || params->qp > 51u)
        params->qp = fallback ? fallback->qp : 28u;
    if (!params->min_qp || params->min_qp > 51u)
        params->min_qp = fallback ? fallback->min_qp : 18u;
    if (!params->max_qp || params->max_qp > 51u)
        params->max_qp = fallback ? fallback->max_qp : 45u;
    if (params->min_qp > params->max_qp) {
        swap = params->min_qp;
        params->min_qp = params->max_qp;
        params->max_qp = swap;
    }
}

#if defined(PLATFORM_T23)
static int32_t t23_rc_clip(int32_t value, int32_t lo, int32_t hi)
{
    return value < lo ? lo : value > hi ? hi : value;
}

/* QP step: CreateChn 2..51; run time only a negative value becomes 0 */
static uint32_t t23_rc_step(uint32_t value, int runtime)
{
    if (runtime)
        return (int32_t)value < 0 ? 0u : value;
    return (uint32_t)t23_rc_clip((int32_t)value, 2, 51);
}

static void t23_rc_config(const HWEncoderParams *params, T23RcConfig *rc)
{
    uint32_t change_pos;
    uint32_t quality_level;
    uint32_t static_time;
    uint32_t maximum;
    uint32_t share;
    uint32_t floor_percent = 0;
    int runtime;

    memset(rc, 0, sizeof(*rc));
    rc->target_bitrate = params->bitrate;
    if (!(params->rc_flags & HW_RC_FLAG_APP) ||
        (params->rc_mode != HW_RC_MODE_CBR &&
         params->rc_mode != HW_RC_MODE_VBR))
        return;
    runtime = (params->rc_flags & HW_RC_FLAG_RUNTIME) != 0;
    rc->app = 1;
    rc->smart = params->rc_mode == HW_RC_MODE_VBR &&
                (params->rc_flags & HW_RC_FLAG_SMART);
    rc->frm_step = t23_rc_step(params->frm_qp_step, runtime);
    rc->gop_step = t23_rc_step(params->gop_qp_step, runtime);
    rc->bias = t23_rc_clip(params->bias_level, -10, 10);
    if (params->rc_mode != HW_RC_MODE_VBR)
        return;

    change_pos = (uint32_t)t23_rc_clip((int32_t)params->change_pos,
                                       runtime ? 0 : 50, 100);
    quality_level = (uint32_t)t23_rc_clip((int32_t)params->quality_level,
                                          0, 6);
    static_time = (int32_t)params->static_time <= 0 ? 1u
                                                    : params->static_time;
    rc->static_time = static_time;
    rc->change_pos = change_pos;
    rc->quality_level = quality_level;
    /* maxBitRate >= 128 kbit/s */
    maximum = params->bitrate < 128000u ? 128000u : params->bitrate;
    /* a run-time changePos 0 still leaves the controller a target */
    share = change_pos ? change_pos : 1u;
    rc->target_bitrate = (uint32_t)(((uint64_t)maximum * share) / 100u);
    rc->raise_percent = 100u;
    floor_percent = rc->smart ? 20u + 10u * quality_level
                              : 80u - 10u * quality_level;
    if (floor_percent) {
        uint32_t raise = rc->raise_percent;
        uint32_t lower = floor_percent * 100u / share;

        /* keep a dead band between lowering and raising QP */
        if (lower + 10u > raise)
            lower = raise - 10u;
        if (lower < 5u)
            lower = 5u;
        rc->lower_percent = lower;
    }
    if (params->fps_num && params->fps_den && params->gop_length) {
        uint64_t frames = ((uint64_t)static_time *
                               params->fps_num + params->fps_den / 2u) /
                          params->fps_den;
        uint64_t gops = (frames + params->gop_length / 2u) /
                        params->gop_length;

        if (gops < 1u)
            gops = 1u;
        if (gops > 10u)
            gops = 10u;
        rc->over_gops = (uint32_t)gops;
        rc->under_gops = 2u * (uint32_t)gops;
    }
}

static void t23_rc_apply_band(T30HelixEncoder *encoder)
{
    if (encoder->rate_control_enabled)
        (void)openimp_t31_rate_controller_set_band(
            &encoder->rate_control, encoder->rc.lower_percent,
            encoder->rc.raise_percent, encoder->rc.over_gops,
            encoder->rc.under_gops);
}

static const char *t23_rc_mode_name(const T30HelixEncoder *encoder)
{
    switch (encoder->params.rc_mode) {
    case HW_RC_MODE_FIXQP:
        return "FIXQP";
    case HW_RC_MODE_CBR:
        return "CBR";
    default:
        return encoder->rc.smart ? "SMART" : "VBR";
    }
}

/* One line with the rate control in effect, at creation and whenever the
 * rate-control parameters change. */
static void t23_rc_log(const T30HelixEncoder *encoder, const char *what)
{
    const HWEncoderParams *p = &encoder->params;
    const T23RcConfig *rc = &encoder->rc;

    IMP_LOG_INFO("Encoder", "T23 Helix rc %s: %s max=%u target=%u bit/s "
                 "qp=[%u,%u] band=%u-%u%% persist=%u/%u GOPs "
                 "frmQPStep=%u gopQPStep=%u iBias=%d loop=%d app=%d "
                 "staticTime=%u changePos=%u qualityLvl=%u (app %u/%u/%u; adaptive=%u "
                 "gopRelation=%u: no effect)", what, t23_rc_mode_name(encoder),
                 p->bitrate, rc->target_bitrate, p->min_qp, p->max_qp,
                 rc->lower_percent ? rc->lower_percent : 80u,
                 rc->raise_percent ? rc->raise_percent : 110u,
                 rc->over_gops ? rc->over_gops : 3u,
                 rc->under_gops ? rc->under_gops : 6u,
                 rc->frm_step, rc->gop_step, rc->bias,
                 encoder->rate_control_enabled, rc->app,
                 rc->static_time, rc->change_pos, rc->quality_level,
                 p->static_time, p->change_pos, p->quality_level,
                 (p->rc_flags & HW_RC_FLAG_ADAPTIVE) != 0,
                 (p->rc_flags & HW_RC_FLAG_GOP_RELATION) != 0);
}

/* The last word of the bitstream allocation (behind the window and most of
 * its slack page).  The window size (0x30040) does not stop the core: with
 * the BSFULL interrupt off (soc_vpu enables it only for the ISP-direct
 * mode) it finishes the picture (status 0x301) and writes the bitstream
 * linearly past the window, into the allocation above it - on cam-A
 * (sc2336 1080p) up to 1.79 MB for a 1 MiB window, i.e. 0.75 MB into the
 * second reference buffer.  The canary tells such a spill apart when the
 * length cannot be trusted. */
#define T23_BS_CANARY 0x5a17c0deu

/* Kernel marker of thingino patch 0098: the Helix driver then reports a
 * BSFULL-only stop with this job's length and resets the core before the
 * VPU is handed back.  Older kernels report the previous job's length and
 * leave the core paused mid-picture. */
#define T23_BSF_KERNEL_MARKER "/sys/module/helix/parameters/bsf_stop"

/* Whether to let the core stop at the window end (BSFULL interrupt,
 * 0x30000 bit 19) instead of spilling past it.  OPENIMP_T23_HELIX_BSF:
 * unset or 0 = off (default), 1 = on if the kernel has the marker,
 * "force" = on without the marker (device tests only). */
static int t23_bsf_stop(void)
{
    const char *value = getenv("OPENIMP_T23_HELIX_BSF");
    char marker[4] = {0};
    int fd;
    ssize_t got;

    if (!value || strcmp(value, "1") != 0)
        return value && strcmp(value, "force") == 0;
    fd = open(T23_BSF_KERNEL_MARKER, O_RDONLY | O_CLOEXEC);
    if (fd < 0) {
        IMP_LOG_WARN("Encoder", "T23 Helix: OPENIMP_T23_HELIX_BSF=1 ignored, "
                     "kernel without %s", T23_BSF_KERNEL_MARKER);
        return 0;
    }
    got = read(fd, marker, sizeof(marker) - 1u);
    close(fd);
    if (got <= 0 || marker[0] != '1') {
        IMP_LOG_WARN("Encoder", "T23 Helix: OPENIMP_T23_HELIX_BSF=1 ignored, "
                     "%s is not 1", T23_BSF_KERNEL_MARKER);
        return 0;
    }
    return 1;
}

static volatile uint32_t *t23_canary(const T30HelixEncoder *encoder)
{
    return (volatile uint32_t *)(uintptr_t)(encoder->temporary.virt_addr +
                                            encoder->temporary.size - 4u);
}

static void t23_canary_arm(T30HelixEncoder *encoder)
{
    *t23_canary(encoder) = T23_BS_CANARY;
    (void)DMA_RmemFlushCache((void *)t23_canary(encoder), 4u, 1);
}

/* Overflow recovery steps, in QP: +4 per overflowed picture (about 0.6x
 * the bits), back down by one after a run of pictures that used less than
 * half the window - every such IDR, every 8th such P picture - so a scene
 * that keeps the encoder near the limit does not oscillate. */
#define T23_OVF_STEP        4u
#define T23_OVF_QUIET_P     8u

/* The window is full when the core says so (BSFULL: the length is then
 * whatever the kernel had left over - the current soc_vpu reports the
 * previous job's - and is never used) or when a finished picture reports
 * a length that reaches the window end. */
static int t23_overflowed(const T30HelixEncoder *encoder, uint32_t status,
                          uint32_t length)
{
    if (status & T23_SCH_STAT_BSFULL)
        return 1;
    return (status & (T23_SCH_STAT_ENDFLAG | T23_SCH_STAT_LATE)) &&
           length >= (encoder->bitstream_kib << 10);
}

/* The picture's QP with the overflow boost added, at most 51. */
static uint32_t t23_overflow_qp(const T30HelixEncoder *encoder, uint32_t qp,
                                int idr)
{
    qp += encoder->ovf_boost[idr ? 1 : 0];
    return qp > 51u ? 51u : qp;
}

/* A finished picture: step the boost back down after a quiet run. */
static void t23_overflow_settle(T30HelixEncoder *encoder, int idr,
                                uint32_t length)
{
    unsigned int k = idr ? 1u : 0u;

    if (!encoder->ovf_boost[k])
        return;
    if (length >= (encoder->bitstream_kib << 9)) {
        encoder->ovf_quiet[k] = 0;
        return;
    }
    if (++encoder->ovf_quiet[k] < (idr ? 1u : T23_OVF_QUIET_P))
        return;
    encoder->ovf_quiet[k] = 0;
    encoder->ovf_boost[k]--;
    if (!encoder->ovf_boost[k])
        IMP_LOG_INFO("Encoder", "T23 Helix: %ux%u %s pictures back at "
                     "the configured QP after bitstream overflows",
                     encoder->params.width, encoder->params.height,
                     idr ? "IDR" : "P");
}

/* Whether the bitstream of an overflowed picture reached the reference the
 * next P picture predicts from: the spill is [allocation end, window start
 * + length), the whole rest of reserved memory when the length is unknown
 * (BSFULL) and the canary was hit. */
static int t23_overflow_hit_reference(const T30HelixEncoder *encoder,
                                      uint32_t status, uint32_t length,
                                      int past)
{
    const IMPDMABufferInfo *ref;
    uint64_t spill_start = (uint64_t)encoder->temporary.phys_addr +
                           encoder->temporary.size;
    uint64_t spill_end;

    if (!encoder->have_reference || !past)
        return 0;
    ref = &encoder->reference[encoder->reference_index].dma;
    if (status & T23_SCH_STAT_BSFULL)
        spill_end = UINT64_MAX;
    else
        spill_end = (uint64_t)encoder->temporary.phys_addr +
                    T30_SLICE_OFFSET + length;
    return spill_end > ref->phys_addr &&
           spill_start < (uint64_t)ref->phys_addr + ref->size;
}

/* An overflowed picture is dropped, like a picture that never reached the
 * encoder: nothing is committed, so a P picture leaves the reference chain
 * and frame_num intact (the next P predicts from the same reference, no
 * IDR, which would be the largest picture of all), and an IDR stays due.
 * Only when the spill (see T23_BS_CANARY) overwrote that reference does
 * the GOP restart with an IDR.
 * The next picture of that type is encoded with a higher QP.  Returns 1
 * when the boost could still rise (the drop is recoverable), 0 at QP 51. */
static int t23_overflow_drop(T30HelixEncoder *encoder, int idr, uint32_t qp,
                             uint32_t status, uint32_t length)
{
    unsigned int k = idr ? 1u : 0u;
    int recoverable = qp < 51u;
    int past;
    int hit;

    (void)DMA_RmemFlushCache((void *)t23_canary(encoder), 4u, 2);
    past = *t23_canary(encoder) != T23_BS_CANARY;
    if (past) {
        encoder->canary_hits++;
        t23_canary_arm(encoder);
    }
    encoder->overflows++;
    encoder->ovf_quiet[k] = 0;
    if (recoverable) {
        encoder->ovf_boost[k] += T23_OVF_STEP;
        if (encoder->ovf_boost[k] > 51u)
            encoder->ovf_boost[k] = 51u;
    }
    hit = t23_overflow_hit_reference(encoder, status, length, past);
    if (hit) {
        /* the IDR that replaces the reference starts at least as high
         * as the P pictures that overflowed */
        encoder->force_idr = 1;
        encoder->have_reference = 0;
        if (encoder->ovf_boost[1] < encoder->ovf_boost[0])
            encoder->ovf_boost[1] = encoder->ovf_boost[0];
    }
    if (encoder->overflows <= 20u || encoder->overflows % 100u == 0u)
        IMP_LOG_WARN("Encoder", "T23 Helix: %ux%u frame=%u %s qp=%u "
                     "overflowed the %uK bitstream window (status=0x%08x "
                     "len=%u%s%s%s), dropped; next %s qp +%u (%u "
                     "overflows)",
                     encoder->params.width, encoder->params.height,
                     encoder->frame_number, idr ? "IDR" : "P", qp,
                     encoder->bitstream_kib, status, length,
                     (status & T23_SCH_STAT_BSFULL) ? " BSFULL, length not "
                         "trusted" : "",
                     past ? ", written past the window" : "",
                     hit ? " into the reference: IDR next" : "",
                     hit ? "IDR" : idr ? "IDR" : "P",
                     encoder->ovf_boost[hit ? 1 : k],
                     encoder->overflows);
    return recoverable;
}

/* The picture's QP from the controller's GOP QP: the I bias, then the
 * application's QP step limits against the last P picture.  Without
 * extras this returns `qp` unchanged. */
static uint32_t t23_rc_picture_qp(const T30HelixEncoder *encoder,
                                  uint32_t qp, int idr)
{
    const T23RcConfig *rc = &encoder->rc;
    int32_t value = (int32_t)qp;
    uint32_t step;

    if (idr)
        value += rc->bias;
    step = idr ? rc->gop_step : rc->frm_step;
    if (step && encoder->have_p_qp) {
        int32_t last = (int32_t)encoder->last_p_qp;

        if (value > last + (int32_t)step)
            value = last + (int32_t)step;
        if (value < last - (int32_t)step)
            value = last - (int32_t)step;
    }
    if (value == (int32_t)qp)
        return qp;
    if (value < (int32_t)encoder->params.min_qp)
        value = (int32_t)encoder->params.min_qp;
    if (value > (int32_t)encoder->params.max_qp)
        value = (int32_t)encoder->params.max_qp;
    return (uint32_t)value;
}

/* OPENIMP_T23_RC_STATS=<seconds>: per window, the delivered bitrate and the
 * QPs used for IDR and P pictures. */
static void t23_rc_stats(T30HelixEncoder *encoder, uint32_t qp, int idr,
                         uint32_t bytes)
{
    T23RcStats *st = &encoder->stats;
    unsigned int k = idr ? 1u : 0u;
    uint64_t kbps;

    if (!st->seconds || !encoder->params.fps_den)
        return;
    if (!st->frames) {
        st->qp_min[0] = st->qp_min[1] = 51u;
        st->qp_max[0] = st->qp_max[1] = 0u;
        st->qp_sum[0] = st->qp_sum[1] = 0u;
        st->idr_frames = 0u;
        st->bytes = 0u;
    }
    st->frames++;
    st->idr_frames += k;
    st->bytes += bytes;
    st->qp_sum[k] += qp;
    if (qp < st->qp_min[k])
        st->qp_min[k] = qp;
    if (qp > st->qp_max[k])
        st->qp_max[k] = qp;
    if ((uint64_t)st->frames * encoder->params.fps_den <
        (uint64_t)st->seconds * encoder->params.fps_num)
        return;
    kbps = st->bytes * 8u * encoder->params.fps_num /
           ((uint64_t)st->frames * encoder->params.fps_den * 1000u);
    IMP_LOG_INFO("Encoder", "T23 Helix rc stats: %ux%u %s %u frames "
                 "%llu kbit/s (max %u, target %u) gop_qp=%u "
                 "P qp avg %u [%u,%u] IDR %u qp avg %u [%u,%u]",
                 encoder->params.width, encoder->params.height,
                 t23_rc_mode_name(encoder), st->frames,
                 (unsigned long long)kbps, encoder->params.bitrate / 1000u,
                 encoder->rc.target_bitrate / 1000u,
                 encoder->rate_control_enabled
                     ? openimp_t31_rate_controller_qp(&encoder->rate_control)
                     : encoder->params.qp,
                 st->frames > st->idr_frames
                     ? (uint32_t)(st->qp_sum[0] /
                                  (st->frames - st->idr_frames)) : 0u,
                 st->frames > st->idr_frames ? st->qp_min[0] : 0u,
                 st->qp_max[0], st->idr_frames,
                 st->idr_frames
                     ? (uint32_t)(st->qp_sum[1] / st->idr_frames) : 0u,
                 st->idr_frames ? st->qp_min[1] : 0u, st->qp_max[1]);
    st->frames = 0u;
}
#endif

/* The controller's bitrate target: on T23 the application's VBR changePos
 * share of maxBitRate (t23_rc_config), else the bitrate itself. */
#if defined(PLATFORM_T23)
#define T30_RC_TARGET(encoder) ((encoder)->rc.target_bitrate)
#else
#define T30_RC_TARGET(encoder) ((encoder)->params.bitrate)
#endif

#if defined(HELIX_T21_SYNTAX)
#if defined(PLATFORM_T23)
#define HELIX_EPRC_TAG     "T23"
#define HELIX_EPRC_ENV     "OPENIMP_T23_EPRC"
/* soc_vpu IOCTL_CHANNEL_WOR_VPU_REG, _IOWR('c', 7, 88-byte node) */
#define HELIX_REG_BASE     0x13100000u
#define HELIX_CHANNEL_REG  0xc0586307u
#define HELIX_NODE_WORDS   22
#else
#define HELIX_EPRC_TAG     "T21"
#define HELIX_EPRC_ENV     "OPENIMP_T21_EPRC"
/* the same ioctl with the 56-byte T21 node (OEM hwicodec_pf_h264e_t21_enc
 * 0x1ffe4: 0xc0386307, 0x13200000 + offset) */
#define HELIX_REG_BASE     0x13200000u
#define HELIX_CHANNEL_REG  0xc0386307u
#define HELIX_NODE_WORDS   14
#endif
/* i264e_param_default values IMP_Encoder_CreateChn leaves in place (CBR
 * has no staticTime/changePos/qualityLvl; without HW_RC_FLAG_APP nothing
 * came from the application) */
#define HELIX_I264E_STATIC_TIME 2u
#define HELIX_I264E_CHANGE_POS  80u
#define HELIX_I264E_QUALITY_LVL 4u
#define HELIX_I264E_FRM_STEP    3u
#define HELIX_I264E_GOP_STEP    15u

/* Which rate-control modes run the OEM picture rate controller (src/eprc),
 * and which revision.
 * T23 (OPENIMP_T23_EPRC): unset or "1" = FIXQP, CBR, VBR and SMART (the
 * default, as the OEM: T23 1.3.0 i264e_ratecontrol_init 0x40c7c calls
 * JZ_VPU_RC_VIDEO_CFG_T21 and i264e_ratecontrol_start 0x420e8
 * JZ_VPU_RC_FRAME_START_T21 for every mode, #986), "0" = none (the GOP
 * controller with the band mapping, t23_rc_config; A/B only).
 * T21 (OPENIMP_T21_EPRC): unset or "1" = FIXQP, CBR, VBR and SMART with the T21
 * 1.0.33 revision (eprc_t21.c, equal to the OEM T21 controller in
 * tools/eprc_oracle.py; the default, as the OEM), "0" = none (the old GOP
 * controller), "23" = the same with the T23 1.3.0 controller (eprc.c, an
 * approximation on T21; A/B only).
 * Returns 0 (off), 1 (T21 revision) or 2 (T23 controller). */
static int helix_eprc_wanted(const T30HelixEncoder *encoder)
{
    const char *env = getenv(HELIX_EPRC_ENV);
    int smart = encoder->params.rc_mode == HW_RC_MODE_VBR &&
                (encoder->params.rc_flags & HW_RC_FLAG_SMART);

#if defined(PLATFORM_T23)
    (void)smart;
    if (env && env[0] == '0')
        return 0;
    return 2;
#else
    (void)smart;
    if (env && strcmp(env, "0") == 0)
        return 0;
    if (env && strcmp(env, "23") == 0) {
#if defined(OPENIMP_T21_EPRC_AB) && OPENIMP_T21_EPRC_AB
        return 2;
#else
        IMP_LOG_WARN("Encoder", HELIX_EPRC_TAG " Helix eprc: " HELIX_EPRC_ENV
                     "=23 needs a build with OPENIMP_T21_EPRC_AB=1, using "
                     "the T21 revision");
#endif
    }
    return 1;
#endif
}

static void helix_eprc_stop(T30HelixEncoder *encoder)
{
    if (encoder->eprc_on) {
#if !defined(PLATFORM_T23)
        if (HELIX_EPRC_IS_T21(encoder))
            EPRC21_Free(&encoder->eprc);
        else
#endif
            EPRC_Free(&encoder->eprc);
    }
    encoder->eprc_on = 0;
}

/* HWEncoderParams.mb_rc (IMP_Encoder_SetMbRC); HW_MBRC_DEFAULT keeps the
 * current setting.  Takes effect with the next picture: the controller
 * computes the macroblock rate control for every picture either way (as
 * the OEM), the switch only decides whether the Helix gets it. */
static void helix_mbrc_set(T30HelixEncoder *encoder, uint32_t mb_rc)
{
    int on;

    if (mb_rc != HW_MBRC_ON && mb_rc != HW_MBRC_OFF)
        return;
    on = mb_rc == HW_MBRC_ON;
    if (on == encoder->mbrc_on)
        return;
    encoder->mbrc_on = on;
    IMP_LOG_INFO("Encoder", HELIX_EPRC_TAG " Helix eprc: macroblock rate "
                 "control %s", on ? "on" : "off");
}

static int32_t helix_rc_clip(int32_t value, int32_t lo, int32_t hi)
{
    return value < lo ? lo : value > hi ? hi : value;
}

/* frm/gopQPStep: CreateChn (i264e_validate_parameters) 2..51; a run-time
 * SetChnAttrRcMode (i264e_reconfig_rc_set) only turns negative into 0 */
static uint32_t helix_rc_step(uint32_t value, int runtime)
{
    if (runtime)
        return (int32_t)value < 0 ? 0u : value;
    return (uint32_t)helix_rc_clip((int32_t)value, 2, 51);
}

/* The i264e parameters i264e_ratecontrol_init hands the controller: the
 * application's extras as IMP_Encoder_CreateChn copies them and
 * i264e_validate_parameters (run time: i264e_reconfig_rc_set) clamps them -
 * the same values IMP_Encoder_GetChnAttrRcMode reads back
 * (src/t40/p2_rc_readback.h) - and the i264e defaults for the fields the
 * mode has none of. */
static void helix_eprc_params(const HWEncoderParams *hp, EprcParams *p)
{
    int app = (hp->rc_flags & HW_RC_FLAG_APP) != 0;
    int runtime = (hp->rc_flags & HW_RC_FLAG_RUNTIME) != 0;
    int vbr = hp->rc_mode == HW_RC_MODE_VBR;
    int smart = vbr && (hp->rc_flags & HW_RC_FLAG_SMART);

    memset(p, 0, sizeof(*p));
    p->width = hp->width;
    p->height = hp->height;
    p->rc_mode = hp->rc_mode == HW_RC_MODE_FIXQP ? EPRC_MODE_CQP :
                 hp->rc_mode == HW_RC_MODE_CBR ? EPRC_MODE_CBR :
                 smart ? EPRC_MODE_SMART : EPRC_MODE_VBR;
    p->cqp = hp->qp;
#if defined(PLATFORM_T23)
    {
        /* param[52] = IMP_Encoder_SetRdBufShare (OEM CreateChn 0x4ed78,
         * default 1): the shared reference ring (hwicodec cfg +0x2c ->
         * BUF_SHARE_CFG), and FRAME_REPEATE_JUDGE codes only IDR pictures
         * again.  OPENIMP_REF_SHARE=0 is the SetRdBufShare(0) case. */
        const char *env = getenv("OPENIMP_REF_SHARE");

        p->field52 = !(env && env[0] == '0');
    }
#endif
    p->gop = hp->gop_length;
    p->fps_num = hp->fps_num;
    p->fps_den = hp->fps_den;
    p->min_qp = hp->min_qp;
    p->max_qp = hp->max_qp;
    p->bitrate = hp->bitrate / 1000u;
    p->max_bitrate = hp->bitrate / 1000u;
    if (p->max_bitrate < 128u)
        p->max_bitrate = 128u;
    p->i_bias = app ? helix_rc_clip(hp->bias_level, -10, 10) : 0;
    helix_eprc_super(hp, p);
    p->frm_qp_step = app ? helix_rc_step(hp->frm_qp_step, runtime)
                         : HELIX_I264E_FRM_STEP;
    p->gop_qp_step = app ? helix_rc_step(hp->gop_qp_step, runtime)
                         : HELIX_I264E_GOP_STEP;
    if (app && vbr) {
        p->static_time = (int32_t)hp->static_time <= 0 ? 1u
                                                       : hp->static_time;
        p->change_pos = (uint32_t)helix_rc_clip((int32_t)hp->change_pos,
                                                runtime ? 0 : 50, 100);
        p->quality = (uint32_t)helix_rc_clip((int32_t)hp->quality_level,
                                             0, 6);
    } else {
        p->static_time = HELIX_I264E_STATIC_TIME;
        p->change_pos = HELIX_I264E_CHANGE_POS;
        p->quality = HELIX_I264E_QUALITY_LVL;
    }
    p->init_qp = -1;
    /* OpenIMP extra, default off (OEM decisions): OPENIMP_EPRC_QP_DOWN1=1
     * lets a P picture's QP fall by at most 1 per picture in CBR, =2 in
     * every eprc mode (docs/T23_EPRC.md, "QP down-step limit"). */
    {
        const char *env = getenv("OPENIMP_EPRC_QP_DOWN1");

        if (env && (env[0] == '2' ||
                    (env[0] == '1' && p->rc_mode == EPRC_MODE_CBR)))
            p->qp_down_max = 1u;
    }
}

/* IDR period in GOPs: the application's maxSameSceneCnt (OEM skip header
 * word 1 = i264e rc +2756: IDR every n GOPs, SMART background interval);
 * OPENIMP_T23_SMART_IDR_GOPS overrides it for SMART on T23. */
static uint32_t helix_eprc_idr_gops(const HWEncoderParams *hp, int smart)
{
    uint32_t gops = hp->same_scene_gops;
#if defined(PLATFORM_T23)
    const char *env = getenv("OPENIMP_T23_SMART_IDR_GOPS");

    if (smart && env)
        gops = (uint32_t)strtoul(env, NULL, 0);
#endif
    /* T21 1.0.33 / T23 1.3.0 i264e_validate_parameters: maxSameSceneCnt counts in SMART rate control only, every
     * other mode sets it to 1 (hskip_t21_validate) */
    if (!smart)
        gops = 0;
    return gops > 100u ? 100u : gops;
}

/* an IDR is about to be coded: new SPS when the application changed the CSC since the last one (#2553) */
static void t30_csc_sps_refresh(T30HelixEncoder *encoder, int idr)
{
    if (idr && (encoder->sps.vui.b_fullrange != (openimp_vui_range() > 0) ||
                encoder->sps.vui.i_colmatrix != (int)openimp_vui_matrix_or_none())) {
        t30_init_parameter_sets(encoder);
        if (t30_generate_headers(encoder) != 0)
            IMP_LOG_WARN("Encoder", "Helix: new SPS failed");
    }
}

/* The scene-cut IDR of i264e_decide_slice_type_and_rd (T23 0x34f94, T21
 * 0x2c018), for the skip types with an IDR period (maxSameSceneCnt > 0):
 * at a GOP boundary from the second one after the IDR on, when the class
 * the controller gave the previous picture is 5 (scene change); not in
 * FIXQP.  The class comes from scene_judge_enc_frame (FRAME_END) on the
 * Helix statistics, no region input (scene_judge_ncu) is involved. */
static int helix_eprc_scene_cut(const T30HelixEncoder *encoder)
{
    uint32_t gop = encoder->params.gop_length;
    int32_t cls;

    if (!encoder->eprc_on || !encoder->eprc_idr_gops || !gop ||
        encoder->params.rc_mode == HW_RC_MODE_FIXQP ||
        encoder->gop_position % gop != 0u || encoder->gop_position <= gop)
        return 0;
#if !defined(PLATFORM_T23)
    if (HELIX_EPRC_IS_T21(encoder))
        cls = EPRC21_PictureClass(&encoder->eprc);
    else
#endif
        cls = EPRC_PictureClass(&encoder->eprc);
    return cls == 5;
}

/* i264e_ratecontrol_init (create, and every rate-control change: the OEM
 * re-runs it from i264e_reconfig). */
static void helix_eprc_start(T30HelixEncoder *encoder)
{
    const HWEncoderParams *hp = &encoder->params;
    EprcParams p;

    int rev;

    if (encoder->eprc_qp >= 0 && !encoder->eprc_restarting) {
        /* OEM: i264e_reconfig_rc_set/_fps_set/_gop_set/_hskip_set only
         * mark the change; i264e_encode runs i264e_idr_reconfig when the
         * next picture is an IDR anyway (0x3d804) */
        encoder->eprc_restart_pending = 1;
        return;
    }
    helix_eprc_stop(encoder);
    rev = helix_eprc_wanted(encoder);
    if (!rev || !hp->fps_num || !hp->fps_den || !hp->gop_length)
        return;
    if (!encoder->eprc_slice) {
        encoder->eprc_slice = calloc(1, EPRC_SLICE_SIZE);
        if (!encoder->eprc_slice)
            return;
    }
    helix_eprc_params(hp, &p);
    if (encoder->eprc_qp >= 0)
        /* i264e_idr_reconfig: i264e_ratecontrol_init from the QP of the
         * last picture (i264e picture +0x2e4) */
        p.init_qp = encoder->eprc_qp;
    encoder->eprc_idr_gops =
        helix_eprc_idr_gops(hp, p.rc_mode == EPRC_MODE_SMART);
    p.bg_interval_gops = encoder->eprc_idr_gops;
    p.gop1_rc = encoder->eprc_idr_gops <= 1u;   /* all IDR (#2445) */
    {
        /* the OEM slice block lives in the hwicodec layer and outlives an
         * i264e_idr_reconfig: the first picture after a restart (no
         * macroblock rate control computed yet) keeps the previous
         * thresholds and enable bits, with the SAS offsets cleared */
        uint8_t keep[EPRC_SLICE_MBRC_END - EPRC_SLICE_MBRC_START];

        memcpy(keep, encoder->eprc_slice + EPRC_SLICE_MBRC_START,
               sizeof(keep));
        memset(encoder->eprc_slice, 0, EPRC_SLICE_SIZE);
        if (encoder->eprc_restarting)
            memcpy(encoder->eprc_slice + EPRC_SLICE_MBRC_START, keep,
                   sizeof(keep));
    }
    encoder->eprc_t21 = rev == 1;
    if ((
#if !defined(PLATFORM_T23)
         HELIX_EPRC_IS_T21(encoder) ? EPRC21_Init(&encoder->eprc, &p, encoder->eprc_slice) :
#endif
         EPRC_Init(&encoder->eprc, &p, encoder->eprc_slice)) != 0) {
        IMP_LOG_WARN("Encoder", HELIX_EPRC_TAG " Helix: OEM rate control "
                     "init failed, using the GOP controller");
        return;
    }
    encoder->eprc_on = 1;
    IMP_LOG_INFO("Encoder", HELIX_EPRC_TAG " Helix eprc%s: %s %ux%u gop=%u "
                 "fps=%u/%u bitrate=%u kbit/s qp=[%u,%u] bias=%d "
                 "steps=%u/%u static=%u changePos=%u quality=%u "
                 "idr=%u gop(s)%s",
#if defined(PLATFORM_T23)
                 "",
#else
                 HELIX_EPRC_IS_T21(encoder) ? " (T21 rev)" : " (T23 rev)",
#endif
                 p.rc_mode == EPRC_MODE_CQP ? "FIXQP" :
                 p.rc_mode == EPRC_MODE_CBR ? "CBR" :
                 p.rc_mode == EPRC_MODE_SMART ? "SMART" : "VBR",
                 p.width, p.height, p.gop, p.fps_num, p.fps_den,
                 p.rc_mode == EPRC_MODE_CBR ? p.bitrate : p.max_bitrate,
                 p.min_qp, p.max_qp, (int)p.i_bias, p.frm_qp_step,
                 p.gop_qp_step, p.static_time, p.change_pos, p.quality,
                 encoder->eprc_idr_gops ? encoder->eprc_idr_gops : 1u,
                 p.qp_down_max ? " qp-down<=1" : "");
}

/* The Helix statistics the OEM reads after each picture (T23
 * _jz_hwicodec_pf_h264e_t21_set_priv, T21 hwicodec_pf_h264e_t21_enc): one
 * register word per IOCTL_CHANNEL_WOR_VPU_REG. */
#define HELIX_EPRC_STAT_FAIL_MAX 8u

static int helix_eprc_statistics(T30HelixEncoder *encoder,
                                 uint32_t regs[EPRC_STAT_REGS])
{
    unsigned int i;

    for (i = 0; i < EPRC_STAT_REGS; i++) {
        /* struct reg_info { paddr, value, dir (0 read) } at the start of
         * a node-sized buffer (the ioctl size) */
        uint32_t node[HELIX_NODE_WORDS];

        memset(node, 0, sizeof(node));
        node[0] = HELIX_REG_BASE + EPRC_StatRegs[i];
        if (ioctl(encoder->fd, HELIX_CHANNEL_REG, node) != 0) {
            if (encoder->eprc_stat_errors++ == 0)
                IMP_LOG_WARN("Encoder", HELIX_EPRC_TAG " Helix eprc: "
                             "reading 0x%08x failed (%s); statistics are 0",
                             node[0], strerror(errno));
            memset(regs, 0, EPRC_STAT_REGS * sizeof(regs[0]));
            return -1;
        }
        regs[i] = node[1];
    }
    return 0;
}

/* After a picture: statistics, FRAME_REPEATE_JUDGE and FRAME_END.  Returns
 * 1 with *qp set when the picture is to be coded again.  With the shared
 * reference ring a P picture is never coded again: its reconstruction has
 * already overwritten the reference rows it was predicted from (the ring
 * keeps only 256 spare lines), so a second run would predict from a
 * damaged reference.  The OEM T23 gets there in the controller: the ring
 * comes with param[52] (SetRdBufShare, default on), with which
 * FRAME_REPEATE_JUDGE codes only IDR pictures again (helix_eprc_params).
 * The OEM BUF_SHARE_CFG would not keep the reference either: it advances
 * the ring position with every SliceInit, a second run of picture n
 * predicts from the rejected first reconstruction of n.  The OEM T21 has
 * no param[52] and leaves the ring off (param[48] 0), so it re-encodes P
 * pictures; OpenIMP T21 runs the ring by default and then finishes such a
 * P picture as one that was not judged (OPENIMP_REF_SHARE=0: as the OEM). */
static int helix_eprc_end(T30HelixEncoder *encoder, int idr, uint32_t *qp)
{
    uint32_t regs[EPRC_STAT_REGS];
    EprcPicture pic;
    int may_repeat = !(encoder->ref_share && !idr) && helix_super_judge(&encoder->params);

    if (helix_eprc_statistics(encoder, regs) == 0) {
        encoder->eprc_stat_fail_run = 0;
    } else if (++encoder->eprc_stat_fail_run >= HELIX_EPRC_STAT_FAIL_MAX) {
        /* Without the statistics the controller would run on zeros
         * (scene judge, R-lambda update): fall back to the GOP
         * controller instead of 25 failing ioctls per picture. */
        IMP_LOG_WARN("Encoder", HELIX_EPRC_TAG " Helix eprc: statistics "
                     "unreadable for %u pictures, using the GOP controller",
                     encoder->eprc_stat_fail_run);
        encoder->eprc_stat_fail_run = 0;
        helix_eprc_stop(encoder);
        return 0;
    }
    if ((
#if !defined(PLATFORM_T23)
         HELIX_EPRC_IS_T21(encoder) ?
             EPRC21_FrameEndEx(&encoder->eprc, encoder->channel.output_len,
                               regs, &pic, may_repeat) :
#endif
             EPRC_FrameEndEx(&encoder->eprc, encoder->channel.output_len,
                             regs, &pic, may_repeat)) != 1)
        return 0;
    encoder->eprc_reencodes++;
    if (encoder->eprc_reencodes <= 3u || encoder->eprc_reencodes % 100u == 0u)
        IMP_LOG_INFO("Encoder", HELIX_EPRC_TAG " Helix eprc: frame=%u %s %u "
                     "bytes too large at qp=%u, coding again at qp=%u "
                     "(%u so far)", encoder->frame_number,
                     idr ? "IDR" : "P", encoder->channel.output_len, *qp,
                     pic.qp, encoder->eprc_reencodes);
    *qp = pic.qp;
    encoder->eprc_qp = pic.qp;
    encoder->eprc_mbrc = pic.mbrc;
    memcpy(encoder->eprc_ctrl, pic.ctrl, sizeof(pic.ctrl));
    return 1;
}

/* A picture that was started (FRAME_START) but is dropped (T23 bitstream
 * window overflow, timeout, errored RUN): finish it in the controller so
 * the next FRAME_START does not run on the statistics of a picture that
 * never ended.  Accounted as the full bitstream window with zero
 * statistics and without FRAME_REPEATE_JUDGE, as the T31 Allegro path
 * accounts its dropped pictures (codec-t40.c avpu_t31_allegro_complete). */
static void helix_eprc_drop(T30HelixEncoder *encoder)
{
    uint32_t regs[EPRC_STAT_REGS];
    EprcPicture pic;
    uint32_t bytes = encoder->temporary.size > T30_SLICE_OFFSET
        ? encoder->temporary.size - T30_SLICE_OFFSET : 0u;

    if (!encoder->eprc_on)
        return;
    memset(regs, 0, sizeof(regs));
#if !defined(PLATFORM_T23)
    if (HELIX_EPRC_IS_T21(encoder))
        (void)EPRC21_FrameEndEx(&encoder->eprc, bytes, regs, &pic, 0);
    else
#endif
        (void)EPRC_FrameEndEx(&encoder->eprc, bytes, regs, &pic, 0);
    encoder->eprc_dropped++;
}
#endif

/* FIXQP: the stock encoder codes I pictures 3 below the fixed QP
 * (i264e_ratecontrol_init), without the channel range.  OpenIMP pins the
 * range of a FIXQP channel to [qp, qp] (openimp_p2_encoder.c), so a clamp
 * to it would undo the 3 steps; no OEM library clamps: T10 / T20 3.12.0
 * (i264e_ratecontrol_init 0x4ab38: I = qp - 3, P = qp, no range; #191),
 * T30 1.0.5 (T30X b55: FixQP 25 -> I 22, FixQP 35 -> I 32; #271) and
 * T21 1.0.33 / T23 1.3.0 (#986): IMP_Encoder_CreateChn FIXQP sets only
 * rc.i_rc_method 0 and rc.i_qp_constant (T23 0x500a4), and
 * i264e_validate_parameters (T23 0x341e8) derives the I QP as
 * trunc(qp - 6 * log2(rc.f_ip_factor) + 0.5), clipped to 0..51, with
 * f_ip_factor 1.4 from i264e_param_default (T23 0x329fc, T21 0x29c14):
 * qp - 3.  T23 .23 box 2026-11-27: vendor FixQP 25 -> I 22, 35 -> I 32. */
static uint32_t t30_fixqp_idr_qp(const HWEncoderParams *params)
{
    return params->qp > 3u ? params->qp - 3u : 0u;
}

#if defined(PLATFORM_T20)
/* The OEM T20 controller (src/rc_t20) runs CBR, VBR and SMART on the T20
 * by default (device-tested with kernel patch 0101 for the motion
 * statistics register reads); OPENIMP_T20_RC=0 restores OpenIMP's GOP
 * controller (t31_rate_control).  On a T10 the OEM library runs another
 * controller (src/rc_t10, t10_rc_wanted below). */
static int t20_rc_wanted(const T30HelixEncoder *encoder)
{
    const char *env = getenv("OPENIMP_T20_RC");

    if (encoder->t10 || encoder->params.rc_mode == HW_RC_MODE_FIXQP)
        return 0;
    if (encoder->params.rc_mode != HW_RC_MODE_CBR &&
        encoder->params.rc_mode != HW_RC_MODE_VBR)
        return 0;
    return !(env && env[0] == '0');
}

/* The OEM T10 controller (the T10 branch of the same OEM library,
 * src/rc_t10) runs CBR, VBR and SMART on a T10 by default;
 * OPENIMP_T10_RC=0 restores the GOP controller. */
static int t10_rc_wanted(const T30HelixEncoder *encoder)
{
    const char *env = getenv("OPENIMP_T10_RC");

    if (!encoder->t10)
        return 0;
    if (encoder->params.rc_mode != HW_RC_MODE_CBR &&
        encoder->params.rc_mode != HW_RC_MODE_VBR)
        return 0;
    return !(env && env[0] == '0');
}

static void t20_rc_stop(T30HelixEncoder *encoder)
{
    if (encoder->t20rc_on)
        RCT20_Free(&encoder->t20rc);
    encoder->t20rc_on = 0;
    encoder->t10rc_on = 0;
}

static uint32_t t20_rc_clip(uint32_t value, int32_t lo, int32_t hi)
{
    int32_t v = (int32_t)value;

    return (uint32_t)(v < lo ? lo : v > hi ? hi : v);
}

/* i264e_ratecontrol_init from the channel parameters, with the clamps of
 * IMP_Encoder_CreateChn (i264e_validate_parameters) or, after a run-time
 * SetChnAttrRcMode, i264e_reconfig_rc_set (src/t40/p2_rc_readback.h). */
static void t20_rc_start(T30HelixEncoder *encoder)
{
    const HWEncoderParams *hp = &encoder->params;
    int app = (hp->rc_flags & HW_RC_FLAG_APP) != 0;
    int runtime = (hp->rc_flags & HW_RC_FLAG_RUNTIME) != 0;
    int smart = (hp->rc_flags & HW_RC_FLAG_SMART) != 0;
    const char *env;
    RcT20Params p;

    t20_rc_stop(encoder);
    if ((!t20_rc_wanted(encoder) && !t10_rc_wanted(encoder)) ||
        !hp->fps_num || !hp->fps_den || !hp->gop_length)
        return;
    RCT20_DefaultParams(&p);
    /* IMP_Encoder_SetSuperFrameCfg: the OEM i264e parameter 13 puts the
     * I/P thresholds into [280]/[284], which i264e_ratecontrol_init reads;
     * NONE: thresholds no picture reaches, so nothing is coded again */
    if (hp->super_mode == HW_SUPERFRM_REENCODE) {
        p.super_i_bits = (int32_t)(hp->super_i_bits > (uint32_t)INT32_MAX
                                   ? (uint32_t)INT32_MAX : hp->super_i_bits);
        p.super_p_bits = (int32_t)(hp->super_p_bits > (uint32_t)INT32_MAX
                                   ? (uint32_t)INT32_MAX : hp->super_p_bits);
    } else if (hp->super_mode == HW_SUPERFRM_NONE) {
        p.super_i_bits = INT32_MAX;
        p.super_p_bits = INT32_MAX;
    }
    p.method = hp->rc_mode == HW_RC_MODE_CBR ? 1u : smart ? 3u : 2u;
    /* IMP_Encoder_SetChangeRef (i264e parameter 12 -> controller E+216, default on, read when the controller is
     * set up): with it the OEM judge asks for a second try of a SMART picture of an H1M structure; the second
     * try is coded with another reference and the smaller try is kept (docs/T20_HSKIP.md, src/hskip). */
    p.mb_rc2 = hp->change_ref_off ? 0u : 1u;   /* IMP_Encoder_SetChangeRef: default on */
    p.width = hp->width;
    p.height = hp->height;
    p.gop = hp->gop_length;
    p.fps_num = hp->fps_num;
    p.fps_den = hp->fps_den;
    p.max_qp = t20_rc_clip(encoder->t20rc_max_qp, runtime ? 1 : 0, 51);
    p.min_qp = t20_rc_clip(encoder->t20rc_min_qp, runtime ? 1 : 0,
                           runtime ? 51 : (int32_t)p.max_qp);
    p.bitrate = hp->bitrate / 1000u;
    p.max_bitrate = hp->bitrate / 1000u;
    if ((int32_t)p.max_bitrate < 128)
        p.max_bitrate = 128u;
    p.qp = hp->qp;
    if (hp->rc_new_max_qp) {
        float trig;

        memcpy(&trig, &hp->rc_trig_bits, sizeof(trig));
        p.new_max_qp_trig = trig;
        p.new_max_qp = hp->rc_new_max_qp;
        /* i264e_idr_reconfig runs i264e_validate_parameters on the pair it takes over: level 2..10 as an integer,
         * new max QP from the max QP to 51 (docs/T20_RCTRIG.md) */
        RCT20_ClampTrig(&p);
    }
    if (app) {
        p.i_bias = (int32_t)t20_rc_clip((uint32_t)hp->bias_level, -3, 3);
        if (runtime) {
            p.frm_qp_step = (int32_t)hp->frm_qp_step < 0 ? 0u : hp->frm_qp_step;
            p.gop_qp_step = (int32_t)hp->gop_qp_step < 0 ? 0u : hp->gop_qp_step;
        } else {
            p.frm_qp_step = t20_rc_clip(hp->frm_qp_step, 2, 51);
            p.gop_qp_step = t20_rc_clip(hp->gop_qp_step, 2, 51);
        }
        p.static_time = (int32_t)hp->static_time <= 0 ? 1u : hp->static_time;
        p.change_pos = t20_rc_clip(hp->change_pos, runtime ? 0 : 50, 100);
        p.quality = t20_rc_clip(hp->quality_level, 0, 6);
        p.gop_relation = (hp->rc_flags & HW_RC_FLAG_GOP_RELATION) != 0;
    } else {
        /* no IMP attribute: the i264e_param_default values */
        p.static_time = 2u;
    }
    if (encoder->t10) {
        RcT10Params q;

        /* the same i264e parameters; the T10 controller has no
         * macroblock rate control */
        RCT10_DefaultParams(&q);
        q.method = p.method;
        /* see t20_rc_start above; the OEM T10 sets its controller up when the channel is created (i264e_open), before
         * the application can call SetChangeRef, so the first set-up has the default (on) and a new value counts from
         * the next restart; the native encoder is created with the first picture, after SetChangeRef */
        q.mb_rc2 = encoder->cr_inited ? p.mb_rc2 : 1u;
        encoder->cr_inited = 1;
        q.width = p.width;
        q.height = p.height;
        q.gop = p.gop;
        q.fps_num = p.fps_num;
        q.fps_den = p.fps_den;
        q.qp = p.qp;
        q.min_qp = p.min_qp;
        q.max_qp = p.max_qp;
        q.bitrate = p.bitrate;
        q.i_bias = p.i_bias;
        q.frm_qp_step = p.frm_qp_step;
        q.gop_qp_step = p.gop_qp_step;
        q.gop_relation = p.gop_relation;
        q.static_time = p.static_time;
        q.max_bitrate = p.max_bitrate;
        q.change_pos = p.change_pos;
        q.quality = p.quality;
        q.new_max_qp_trig = p.new_max_qp_trig;
        q.new_max_qp = p.new_max_qp;
        q.super_i_bits = p.super_i_bits;
        q.super_p_bits = p.super_p_bits;
        /* Super-frame thresholds in bits (no OEM re-encode of nearly
         * every VBR picture), default since the device test;
         * OPENIMP_T10_RC_SUPERFRM=0 restores the OEM bits / 1024, see
         * docs/T20_RC.md */
        env = getenv("OPENIMP_T10_RC_SUPERFRM");
        q.superfrm_bits = !(env && env[0] == '0');
        q.rate_guard = 1u;      /* no walk to the minimum QP (#2434) */
        if (RCT10_Init(&encoder->t10rc, &q) != 0) {
            IMP_LOG_WARN("Encoder", "T10: OEM rate control init failed, "
                         "using the GOP controller");
            return;
        }
        encoder->t10rc_on = 1;
        encoder->t20rc_mb = 0;
        env = getenv("OPENIMP_T20_RC_STATS");
        encoder->t20rc_stats_seconds =
            env ? (uint32_t)strtoul(env, NULL, 0) : 0u;
        encoder->t20rc_frames = 0u;
        IMP_LOG_INFO("Encoder", "T10 rc: OEM %s %ux%u gop=%u fps=%u/%u "
                     "bitrate=%u kbit/s qp=[%u,%u] bias=%d steps=%u/%u "
                     "changePos=%u quality=%u gopRelation=%u%s%s",
                     q.method == 1u ? "CBR" : q.method == 3u ? "SMART" : "VBR",
                     q.width, q.height, q.gop, q.fps_num, q.fps_den,
                     q.method == 1u ? q.bitrate : q.max_bitrate, q.min_qp,
                     q.max_qp, (int)q.i_bias, q.frm_qp_step, q.gop_qp_step,
                     q.change_pos, q.quality, q.gop_relation,
                     q.superfrm_bits ? " superfrm=bits" : "",
                     runtime ? " (run-time set)" : "");
        return;
    }
    /* macroblock rate control, the OEM default (i264e_param_default: on):
     * IMP_Encoder_SetMbRC (HWEncoderParams.mb_rc, the OEM i264e parameter
     * 11) switches it, OPENIMP_T20_MBRC=1/0 overrides both.  Off it codes
     * a first IDR picture at the controller's QP everywhere (SMART, 200
     * kbit/s: 1.6 kB at QP 45 against the OEM 3.5 kB at QP 35..43, #191). */
    env = getenv("OPENIMP_T20_MBRC");
    encoder->t20rc_mb = env ? env[0] == '1' : hp->mb_rc != HW_MBRC_OFF;
    p.mb_rc = encoder->t20rc_mb ? 1u : 0u;
    /* I-aware P budget (OpenIMP extra, docs/T20_RC.md): default on for
     * CBR (device test), off for VBR/SMART; OPENIMP_T20_RC_IAWARE=1 forces
     * it on in every mode, =0 off (OEM decisions). */
    env = getenv("OPENIMP_T20_RC_IAWARE");
    p.iaware = env ? env[0] == '1' : p.method == 1u;
    p.rate_guard = 1u;          /* GOP 3 may raise the QP (#2434) */
    encoder->t20rc.e = NULL;
    if (RCT20_Init(&encoder->t20rc, &p) != 0) {
        IMP_LOG_WARN("Encoder", "T20: OEM rate control init failed, using "
                     "the GOP controller");
        return;
    }
    encoder->t20rc_on = 1;
    env = getenv("OPENIMP_T20_RC_STATS");
    encoder->t20rc_stats_seconds = env ? (uint32_t)strtoul(env, NULL, 0) : 0u;
    encoder->t20rc_frames = 0u;
    IMP_LOG_INFO("Encoder", "T20 rc: OEM %s %ux%u gop=%u fps=%u/%u "
                 "bitrate=%u kbit/s qp=[%u,%u] bias=%d steps=%u/%u "
                 "changePos=%u quality=%u gopRelation=%u mbrc=%u%s%s",
                 p.method == 1u ? "CBR" : p.method == 3u ? "SMART" : "VBR",
                 p.width, p.height, p.gop, p.fps_num, p.fps_den,
                 p.method == 1u ? p.bitrate : p.max_bitrate, p.min_qp,
                 p.max_qp, (int)p.i_bias, p.frm_qp_step, p.gop_qp_step,
                 p.change_pos, p.quality, p.gop_relation, p.mb_rc,
                 p.iaware ? " iaware" : "",
                 runtime ? " (run-time set)" : "");
}

/* The VPU statistics the OEM reads after each picture: the channel node's
 * complexity and three registers (i264e_ratecontrol_priv_init, read with
 * soc_vpu ioctl 0xc0386307, node word 0 the address, word 1 the value). */
#define T20_RC_REG_BASE 0x13200000u
/* 10-bit length field of the 0x4006c QP-table word (OEM H264E_T20_SliceInit) */
#define T20_QP_TABLE_MAX_WORDS 1023u
#define T20_CHANNEL_REG 0xc0386307u

static void t20_rc_statistics(T30HelixEncoder *encoder, RcT20Stats *st,
                              uint32_t bytes)
{
    unsigned int i;

    st->cmpx = encoder->channel.cmpx;
    st->bits = bytes * 8u;
    for (i = 0; i < RCT20_STAT_REG_COUNT; i++) {
        uint32_t node[14];

        memset(node, 0, sizeof(node));
        node[0] = T20_RC_REG_BASE + RCT20_StatRegs[i];
        if (ioctl(encoder->fd, T20_CHANNEL_REG, node) != 0) {
            if (encoder->t20rc_stat_errors++ == 0)
                IMP_LOG_WARN("Encoder", "T20 rc: reading 0x%08x failed "
                             "(%s); motion statistics are 0", node[0],
                             strerror(errno));
            memset(st->reg, 0, sizeof(st->reg));
            return;
        }
        st->reg[i] = node[1];
    }
}

/* OPENIMP_T20_RC_STATS=<seconds>: one line per interval with the bit rate
 * and the QPs the controller chose. */
static void t20_rc_report(T30HelixEncoder *encoder, uint32_t qp, int idr,
                          uint32_t bytes)
{
    int k = idr ? 1 : 0;
    uint64_t kbps;

    if (!encoder->t20rc_stats_seconds || !encoder->params.fps_den)
        return;
    if (!encoder->t20rc_frames) {
        encoder->t20rc_qp_min[0] = encoder->t20rc_qp_min[1] = 51u;
        encoder->t20rc_qp_max[0] = encoder->t20rc_qp_max[1] = 0u;
        encoder->t20rc_qp_sum[0] = encoder->t20rc_qp_sum[1] = 0u;
        encoder->t20rc_idrs = 0u;
        encoder->t20rc_bytes = 0u;
    }
    encoder->t20rc_frames++;
    encoder->t20rc_idrs += (uint32_t)k;
    encoder->t20rc_bytes += bytes;
    encoder->t20rc_qp_sum[k] += qp;
    if (qp < encoder->t20rc_qp_min[k])
        encoder->t20rc_qp_min[k] = qp;
    if (qp > encoder->t20rc_qp_max[k])
        encoder->t20rc_qp_max[k] = qp;
    if ((uint64_t)encoder->t20rc_frames * encoder->params.fps_den <
        (uint64_t)encoder->t20rc_stats_seconds * encoder->params.fps_num)
        return;
    kbps = encoder->t20rc_bytes * 8u * encoder->params.fps_num /
           ((uint64_t)encoder->t20rc_frames * encoder->params.fps_den * 1000u);
    IMP_LOG_INFO("Encoder", "T20 rc stats: %ux%u %u frames %llu kbit/s "
                 "(set %u) P qp avg %u [%u,%u] IDR %u qp avg %u [%u,%u] "
                 "scene %u re-encodes %u",
                 encoder->params.width, encoder->params.height,
                 encoder->t20rc_frames, (unsigned long long)kbps,
                 encoder->params.bitrate / 1000u,
                 encoder->t20rc_frames > encoder->t20rc_idrs
                     ? (uint32_t)(encoder->t20rc_qp_sum[0] /
                                  (encoder->t20rc_frames - encoder->t20rc_idrs))
                     : 0u,
                 encoder->t20rc_frames > encoder->t20rc_idrs
                     ? encoder->t20rc_qp_min[0] : 0u,
                 encoder->t20rc_qp_max[0], encoder->t20rc_idrs,
                 encoder->t20rc_idrs
                     ? (uint32_t)(encoder->t20rc_qp_sum[1] / encoder->t20rc_idrs)
                     : 0u,
                 encoder->t20rc_idrs ? encoder->t20rc_qp_min[1] : 0u,
                 encoder->t20rc_qp_max[1],
                 encoder->t10rc_on
                     ? *(const uint32_t *)(encoder->t10rc.s + 780)
                     : *(const uint32_t *)(encoder->t20rc.s + 176),
                 encoder->t20rc_reencodes);
    encoder->t20rc_frames = 0u;
}
#endif

#if defined(PLATFORM_T20)
/* i264e_idr_reconfig: a pair stored by SetChnRcTrigLevel counts from the first natural IDR after the call; the controller is set
 * up again with it.  Camera A/B with the vendor library: on a T20 the IDR picture itself is coded with the new controller (QP =
 * the start QP); on a T10 the IDR picture keeps the QP of the old controller and the first P picture starts at the start QP
 * (the T10 branch of the encode path below). */
static void t20_trig_apply(T30HelixEncoder *encoder)
{
    encoder->rc_trig_pending = 0;
    encoder->params.rc_trig_bits = encoder->rc_trig_pend_bits;
    encoder->params.rc_new_max_qp = encoder->rc_new_max_pend;
    t20_rc_start(encoder);
}

static void t20_trig_idr(T30HelixEncoder *encoder, int idr)
{
    if (encoder->rc_trig_pending && idr && !encoder->t10)
        t20_trig_apply(encoder);
}
#endif

#if defined(PLATFORM_T30)
static void t30_eprc_stop(T30HelixEncoder *encoder)
{
    if (encoder->eprc30_on)
        EPRC30_Free(&encoder->eprc30);
    encoder->eprc30_on = 0;
}

static uint32_t t30_eprc_clip(uint32_t value, int32_t lo, int32_t hi)
{
    int32_t v = (int32_t)value;

    return (uint32_t)(v < lo ? lo : v > hi ? hi : v);
}

/* i264e_ratecontrol_init (T30 1.0.5, i264e parameter [0] = 3) from the
 * channel parameters, with the clamps of IMP_Encoder_CreateChn as on the
 * T20 (the same i264e).  restart_qp >= 0: i264e_idr_reconfig (0x4b4e8) at
 * an IDR picture, on the running controller (EPRC30_Reinit) from the QP
 * that controller chose for this picture, clipped to the new QP range. */
static void t30_eprc_begin(T30HelixEncoder *encoder, int restart_qp)
{
    const HWEncoderParams *hp = &encoder->params;
    int app = (hp->rc_flags & HW_RC_FLAG_APP) != 0;
    int smart = (hp->rc_flags & HW_RC_FLAG_SMART) != 0;
    const char *env = getenv("OPENIMP_T30_EPRC");
    int reinit, vendor_qp;
    EprcParams p;

    if ((env && env[0] == '0') ||
        (hp->rc_mode != HW_RC_MODE_CBR && hp->rc_mode != HW_RC_MODE_VBR) ||
        !hp->fps_num || !hp->fps_den || !hp->gop_length) {
        t30_eprc_stop(encoder);
        return;
    }
    memset(&p, 0, sizeof(p));
    p.width = hp->width;
    p.height = hp->height;
    p.rc_mode = hp->rc_mode == HW_RC_MODE_CBR ? EPRC_MODE_CBR
              : smart ? EPRC_MODE_SMART : EPRC_MODE_VBR;
    p.gop = hp->gop_length;
    p.gop1_rc = hp->same_scene_gops <= 1u;      /* all IDR (#2445) */
    p.fps_num = hp->fps_num;
    p.fps_den = hp->fps_den;
    p.max_qp = t30_eprc_clip(encoder->eprc30_max_qp, 0, 51);
    p.min_qp = t30_eprc_clip(encoder->eprc30_min_qp, 0, (int32_t)p.max_qp);
    p.bitrate = hp->bitrate / 1000u;
    p.max_bitrate = hp->bitrate / 1000u < 128u ? 128u : hp->bitrate / 1000u;
    /* OpenIMP extra, default auto in every mode (OPENIMP_T30_START_QP=vendor:
     * the vendor start QP 26) */
    p.init_qp = t30_start_qp(getenv("OPENIMP_T30_START_QP"), hp->width,
                             hp->height, hp->fps_num, hp->fps_den,
                             hp->bitrate / 1000u);
    /* the OpenIMP start QP (above) also starts a restarted controller;
     * with OPENIMP_T30_START_QP=vendor the OEM value applies */
    vendor_qp = restart_qp >= 0 && p.init_qp <= 0;
    if (vendor_qp)
        p.init_qp = restart_qp < (int)p.min_qp ? (int)p.min_qp :
                    restart_qp > (int)p.max_qp ? (int)p.max_qp : restart_qp;
    helix_eprc_super(hp, &p);
    if (app) {
        p.i_bias = (int32_t)t30_eprc_clip((uint32_t)hp->bias_level, -3, 3);
        p.frm_qp_step = t30_eprc_clip(hp->frm_qp_step, 2, 51);
        p.gop_qp_step = t30_eprc_clip(hp->gop_qp_step, 2, 51);
        p.static_time = (int32_t)hp->static_time <= 0 ? 1u : hp->static_time;
        p.change_pos = t30_eprc_clip(hp->change_pos, 50, 100);
        p.quality = t30_eprc_clip(hp->quality_level, 0, 6);
    } else {
        /* no IMP attribute: the i264e_param_default values */
        p.frm_qp_step = 3u;
        p.gop_qp_step = 15u;
        p.static_time = 2u;
        p.change_pos = 80u;
        p.quality = 4u;
    }
    /* the restart keeps the controller block and the slice block (the OEM
     * i264e_ratecontrol_init runs on the same i264e parameters and handle) */
    reinit = restart_qp >= 0 && encoder->eprc30_on &&
             EPRC30_Reinit(&encoder->eprc30, &p) == 0;
    if (!reinit) {
        t30_eprc_stop(encoder);
        memset(encoder->eprc30_slice, 0, sizeof(encoder->eprc30_slice));
        if (EPRC30_Init(&encoder->eprc30, &p, encoder->eprc30_slice) != 0) {
            IMP_LOG_WARN("Encoder", "T30 eprc: init failed, using the GOP "
                         "controller");
            return;
        }
    }
    if (restart_qp >= 0)
        IMP_LOG_INFO("Encoder", "T30 eprc: run-time change applied at this "
                     "IDR (OEM i264e_idr_reconfig), start QP %d", p.init_qp);
    if (!vendor_qp && p.init_qp > 0)
        IMP_LOG_INFO("Encoder", "T30 eprc: start QP %d (OPENIMP_T30_START_QP, "
                     "OpenIMP extra)", p.init_qp);
    /* OPENIMP_T30_START_FLOOR (default on, "0" off; OpenIMP extra, #216
     * b45): for the first GOP after a controller start with a start QP the
     * controller's own min QP is raised to the start QP.  The vendor
     * controller starts the first P at IDR + 3 and then lowers the QP by
     * up to 3 per picture while the pictures stay under its budget (b45
     * 2048x1536 15 fps: I38 P41 P38 P35 = 82/14/32/98 KB, the live picture
     * still changing); the knots are converged QPs (converged P QP >=
     * the map value at every b45 point), so the floor stops that descent
     * below the level the stream settles at anyway.  Restored before the
     * next IDR. */
    encoder->eprc30_floor_left = 0u;
    env = getenv("OPENIMP_T30_START_FLOOR");
    if (!vendor_qp && p.init_qp > 0 && !(env && env[0] == '0')) {
        uint8_t pm, im, f = (uint8_t)p.init_qp;

        EPRC30_GetMinQp(&encoder->eprc30, &pm, &im);
        encoder->eprc30_min_p = pm;
        encoder->eprc30_min_i = im;
        if (f > pm || f > im) {
            EPRC30_SetMinQp(&encoder->eprc30, f > pm ? f : pm, f > im ? f : im);
            encoder->eprc30_floor_left = p.gop + 1u;
        }
    }
    encoder->eprc30_on = 1;
    encoder->eprc30_restart_pending = 0;
    memset(encoder->eprc30_regs, 0, sizeof(encoder->eprc30_regs));
    env = getenv("OPENIMP_T30_EPRC_STATS");
    encoder->eprc30_stats_seconds = env ? (uint32_t)strtoul(env, NULL, 0) : 0u;
    encoder->eprc30_frames = 0u;
    IMP_LOG_INFO("Encoder", "T30 eprc: OEM %s %ux%u gop=%u fps=%u/%u "
                 "bitrate=%u kbit/s qp=[%u,%u] bias=%d steps=%u/%u "
                 "staticTime=%u changePos=%u quality=%u",
                 p.rc_mode == EPRC_MODE_CBR ? "CBR" :
                 p.rc_mode == EPRC_MODE_SMART ? "SMART" : "VBR",
                 p.width, p.height, p.gop, p.fps_num, p.fps_den,
                 p.rc_mode == EPRC_MODE_CBR ? p.bitrate : p.max_bitrate,
                 p.min_qp, p.max_qp, (int)p.i_bias, p.frm_qp_step,
                 p.gop_qp_step, p.static_time, p.change_pos, p.quality);
}

/* The 25 registers the OEM T30 encoder reads after each picture
 * (hwicodec_pf_h264e_t30_enc: soc_vpu ioctl 0xc0386307, node word 0 the
 * address 0x13200000 + register, word 1 the value). */
static void t30_eprc_statistics(T30HelixEncoder *encoder)
{
    unsigned int i;

    for (i = 0; i < EPRC30_STAT_REGS; i++) {
        uint32_t node[14];

        memset(node, 0, sizeof(node));
        node[0] = 0x13200000u + EPRC30_StatRegs[i];
        if (ioctl(encoder->fd, 0xc0386307u, node) != 0) {
            if (encoder->eprc30_stat_errors++ == 0)
                IMP_LOG_WARN("Encoder", "T30 eprc: reading 0x%08x failed "
                             "(%s); the rest keeps the previous values",
                             node[0], strerror(errno));
            return;
        }
        encoder->eprc30_regs[i] = node[1];
    }
}

/* One Helix block serves every channel: the statistics registers belong to
 * the last run, so RUN and their reads must not interleave with another
 * channel's RUN (the OEM holds its global bsbufsem from before the RUN
 * until the slice is written). */
static pthread_mutex_t t30_run_lock = PTHREAD_MUTEX_INITIALIZER;

/* A picture the controller started but that was not coded (failed RUN):
 * finish it without a re-encode judge, as the T21/T23 path does. */
static void t30_eprc_drop(T30HelixEncoder *encoder)
{
    EprcPicture pic;
    uint32_t bytes = encoder->temporary.size > T30_SLICE_OFFSET
        ? encoder->temporary.size - T30_SLICE_OFFSET : 0u;

    if (!encoder->eprc30_on)
        return;
    (void)EPRC30_FrameEnd(&encoder->eprc30, bytes, encoder->eprc30_regs,
                          encoder->channel.cmpx, &pic, 0);
    encoder->eprc30_dropped++;
}

/* OPENIMP_T30_EPRC_STATS=<seconds>: one line per interval with the bit
 * rate and the average QPs. */
static void t30_eprc_report(T30HelixEncoder *encoder, uint32_t qp, int idr,
                            uint32_t bytes)
{
    int k = idr ? 1 : 0;
    uint64_t kbps;

    if (!encoder->eprc30_stats_seconds || !encoder->params.fps_den)
        return;
    if (!encoder->eprc30_frames) {
        encoder->eprc30_qp_sum[0] = encoder->eprc30_qp_sum[1] = 0u;
        encoder->eprc30_idrs = 0u;
        encoder->eprc30_bytes = 0u;
    }
    encoder->eprc30_frames++;
    encoder->eprc30_idrs += (uint32_t)k;
    encoder->eprc30_bytes += bytes;
    encoder->eprc30_qp_sum[k] += qp;
    if ((uint64_t)encoder->eprc30_frames * encoder->params.fps_den <
        (uint64_t)encoder->eprc30_stats_seconds * encoder->params.fps_num)
        return;
    kbps = encoder->eprc30_bytes * 8u * encoder->params.fps_num /
           ((uint64_t)encoder->eprc30_frames * encoder->params.fps_den * 1000u);
    IMP_LOG_INFO("Encoder", "T30 eprc stats: %ux%u %u frames %llu kbit/s "
                 "(set %u) P qp avg %u IDR %u qp avg %u re-encodes %u",
                 encoder->params.width, encoder->params.height,
                 encoder->eprc30_frames, (unsigned long long)kbps,
                 encoder->params.bitrate / 1000u,
                 encoder->eprc30_frames > encoder->eprc30_idrs
                     ? (uint32_t)(encoder->eprc30_qp_sum[0] /
                                  (encoder->eprc30_frames - encoder->eprc30_idrs))
                     : 0u,
                 encoder->eprc30_idrs,
                 encoder->eprc30_idrs
                     ? (uint32_t)(encoder->eprc30_qp_sum[1] / encoder->eprc30_idrs)
                     : 0u,
                 encoder->eprc30_reencodes);
    encoder->eprc30_frames = 0u;
}
#endif

#if defined(PLATFORM_T30)
static void t30_start_rate_control(T30HelixEncoder *encoder,
                                   uint32_t initial_qp);

/* OPENIMP_T30_BLACK_START: decide whether this picture is coded black
 * (encoder->bs_now).  The first live picture after black ones is an IDR
 * with a fresh rate controller (start QP as at channel start), so the
 * controller does not carry the QP it reached on the black pictures.
 * Nothing is allocated and the frame is only read (#702: it is shared
 * with the JPEG channel, the observers and the frame FIFO). */
static void t30_black_start_picture(T30HelixEncoder *encoder,
                                    const IMPFrameInfo *frame)
{
    uint8_t samples[T30_BLACK_START_SAMPLES];
    uint32_t width = encoder->params.width;
    uint32_t height = encoder->params.height;
    uint32_t luma_size = width * (uint32_t)encoder->sps.i_mb_height * 16u;
    uint8_t *luma, *chroma;
    uint32_t r;

    encoder->bs_now = 0;
    encoder->bs_filled = 0;
    if (!encoder->bs.active)
        return;
    if (!frame->virAddr || width < 64u || height < 64u ||
        (frame->size && frame->size < luma_size + width * (height / 2u))) {
        encoder->bs.active = 0;
        goto live;
    }
    luma = (uint8_t *)(uintptr_t)frame->virAddr;
    chroma = luma + luma_size;
    /* the ISP wrote the planes by DMA: drop stale lines of the sampled
     * rows first (write back + invalidate keeps CPU-drawn OSD) */
    for (r = 0; r < T30_BLACK_START_GRID; r++)
        (void)DMA_RmemFlushCache(luma + (height * (2u * r + 1u) /
                                         (2u * T30_BLACK_START_GRID) - 2u) *
                                            width,
                                 4u * width, 2);
    for (r = 0; r < T30_BLACK_START_GRID / 2u; r++)
        (void)DMA_RmemFlushCache(chroma + ((height / 2u) * (2u * r + 1u) /
                                           T30_BLACK_START_GRID - 1u) *
                                              width,
                                 2u * width, 2);
    t30_black_start_sample(luma, chroma, width, width, height, samples);
    if (t30_black_start_step(&encoder->bs, samples, encoder->params.fps_num,
                             encoder->params.fps_den)) {
        encoder->bs_now = 1;
        encoder->bs_ran = 1;
        return;
    }
live:
    if (encoder->bs_ran) {
        encoder->bs_ran = 0;
        IMP_LOG_INFO("Encoder", "Helix: live picture after %u black start "
                     "pictures (%u all-skip, OPENIMP_T30_BLACK_START)",
                     encoder->bs.pictures, encoder->bs_skips);
        t30_start_rate_control(encoder, encoder->params.qp);
        encoder->force_idr = 1;
    }
}

/* The input of a black IDR: the reconstruction buffer the IDR does not
 * write (an IDR predicts from nothing; the T23 list points its reference
 * address at the same idle buffer), filled with Y 16 / UV 128 and written
 * back.  Its size is that of the macroblock-aligned frame.  Returns -1
 * when it cannot be prepared: the picture is coded live. */
static int t30_black_start_input(T30HelixEncoder *encoder,
                                 unsigned int output_index)
{
    unsigned int idle = output_index ? 0u : 1u;
    const IMPDMABufferInfo *ref = &encoder->reference[idle].dma;
    uint32_t luma_size = (uint32_t)encoder->sps.i_mb_width * 16u *
                         (uint32_t)encoder->sps.i_mb_height * 16u;

    if (encoder->bs_filled)
        return 0;
    if (!ref->virt_addr || ref->size < luma_size + luma_size / 2u ||
        encoder->reference[idle].c != encoder->reference[idle].y + luma_size)
        return -1;
    memset((void *)(uintptr_t)ref->virt_addr, 16, luma_size);
    memset((uint8_t *)(uintptr_t)ref->virt_addr + luma_size, 128,
           ref->size - luma_size);
    /* write back only: the CPU never reads the buffer, and the clean
     * lines cannot overwrite what the VPU writes there later */
    if (DMA_RmemFlushCache((void *)(uintptr_t)ref->virt_addr, ref->size,
                           1) != 0)
        return -1;
    encoder->bs_filled = 1;
    return 0;
}
#endif

static void t30_start_rate_control(T30HelixEncoder *encoder,
                                   uint32_t initial_qp)
{
    encoder->rate_control_enabled =
        encoder->params.rc_mode != HW_RC_MODE_FIXQP &&
        T30_RC_TARGET(encoder) && encoder->params.fps_num &&
        encoder->params.fps_den &&
        openimp_t31_rate_controller_init(
            &encoder->rate_control, T30_RC_TARGET(encoder),
            encoder->params.fps_num, encoder->params.fps_den,
            encoder->params.gop_length, encoder->params.min_qp,
            encoder->params.max_qp, initial_qp) == 0;
#if defined(PLATFORM_T23)
    t23_rc_apply_band(encoder);
#endif
#if defined(HELIX_T21_SYNTAX)
    helix_eprc_start(encoder);
#endif
#if defined(PLATFORM_T20)
    t20_rc_start(encoder);
#endif
#if defined(PLATFORM_T30)
    if (encoder->eprc30_defer && encoder->have_reference)
        /* a run-time change: the next IDR picture restarts the controller
         * (OEM i264e_idr_reconfig); restarting it here, in the middle of a
         * GOP, leaves its P budget count at 0 at the second P picture
         * (SIGFPE in EPRC30_FrameStart, #366) */
        encoder->eprc30_restart_pending = 1;
    else
        t30_eprc_begin(encoder, -1);
#endif
}

#if defined(PLATFORM_T20)
#define T2X_GOP_UNIT_NUM_DEN 1   /* T20 3.12.0 rounds to num * den */
#else
#define T2X_GOP_UNIT_NUM_DEN 0   /* T21 1.0.33 rounds to num */
#endif

#if defined(HELIX_VENDOR_GOP)
/* GOP of the T30 1.0.5 / T20 3.12.0 / T21 1.0.33 IMP glue (#367).  encoder_get_fps_mask runs before
 * every picture: a new channel frame rate keeps the GOP's whole seconds
 * (gop * den / num, truncated) and rounds them up to pictures of the new
 * rate (CreateChn: the first picture does the same with the channel's own
 * rate, GOP 30 at 25 fps -> 25); a GOP asked for by SetGOPSize is rounded
 * up to a multiple of num * den of the reduced rate (30 at 25/1 -> 50).
 * Both go to i264e as parameters 5 / 7, which i264e_reconfig_fps_set /
 * _gop_set only latch, and the glue's channel +0xe0 makes the next picture
 * an IDR, where i264e_idr_reconfig applies them (src/t30/t30_gop_glue.h,
 * vendor library in tools/eprc_t30_oracle.py --h264-reconf --gop). */
static void t30_gop_create(T30HelixEncoder *encoder)
{
#if !defined(PLATFORM_T30)
    /* OPENIMP_HELIX_VENDOR_GOP=0 (tests, debugging): the GOP and the frame
     * rate apply at once as before #367 */
    {
        const char *e = getenv("OPENIMP_HELIX_VENDOR_GOP");

        encoder->gop_legacy = e && e[0] == '0';
        if (encoder->gop_legacy) {
            memset(&encoder->gop, 0, sizeof(encoder->gop));
            encoder->gop.vgop = encoder->params.gop_length;
            encoder->gop_pending = 0;
            encoder->sps_pending = 0;
            return;
        }
    }
#endif
#if defined(PLATFORM_T30)
    encoder->params.gop_length = t30_gop_glue_create(
        &encoder->gop, encoder->params.gop_length,
        encoder->params.gop_requests, encoder->params.fps_num,
        encoder->params.fps_den);
#else
    encoder->params.gop_length = t2x_gop_glue_create(
        &encoder->gop, encoder->params.gop_length,
        encoder->params.gop_requests, encoder->params.fps_num,
        encoder->params.fps_den, T2X_GOP_UNIT_NUM_DEN);
#endif
    encoder->params.gop_length = helix_gop_cap(encoder->params.gop_length);
    encoder->gop_pending = 0;
    encoder->sps_pending = 0;
}

/* per picture (codec-t40.c hands every picture's parameters over) */
static void t30_gop_update(T30HelixEncoder *encoder, HWEncoderParams *next,
                           uint32_t requested_gop, uint32_t requests)
{
    uint32_t g;

    if (encoder->gop_legacy)
        return;
    g = t30_gop_glue_step(&encoder->gop, encoder->params.fps_num,
                                   encoder->params.fps_den, next->fps_num,
                                   next->fps_den, requested_gop, requests);

    if (g) {
        encoder->gop_next = helix_gop_cap(g);
        encoder->gop_pending = 1;
        /* channel +0xe0 -> picture +8 -> fenc +0x44:
         * i264e_decide_slice_type_and_rd codes the next picture as an IDR,
         * where i264e_idr_reconfig applies the latched values */
        encoder->force_idr = 1;
    }
    /* the IDR spacing changes at that IDR (t30_idr_reconfig) */
    next->gop_length = encoder->params.gop_length;
}

/* i264e_encode -> i264e_idr_reconfig, at an IDR picture before its rate
 * control: the latched GOP and a new SPS (level of a new frame rate or bit
 * rate, i264e_validate_levels) take effect with this IDR; a GOP change
 * re-runs i264e_ratecontrol_init (t30_eprc_begin via the pending restart) */
static void t30_idr_reconfig(T30HelixEncoder *encoder)
{
    if (encoder->sps_pending) {
        encoder->sps_pending = 0;
        t30_init_parameter_sets(encoder);
        if (t30_generate_headers(encoder) != 0)
            IMP_LOG_WARN("Encoder", "T30 Helix: new SPS/PPS failed");
    }
    if (encoder->gop_pending) {
        uint32_t qp = encoder->rate_control_enabled
            ? openimp_t31_rate_controller_qp(&encoder->rate_control)
            : encoder->params.qp;

        encoder->gop_pending = 0;
        if (encoder->params.gop_length != encoder->gop_next)
            LOG_CODEC("T30 Helix: GOP %u -> %u at this IDR (OEM "
                      "i264e_idr_reconfig)", encoder->params.gop_length,
                      encoder->gop_next);
        encoder->params.gop_length = encoder->gop_next;
#if defined(PLATFORM_T30)
        encoder->eprc30_defer = 1;
#endif
        t30_start_rate_control(encoder, qp);
#if defined(PLATFORM_T30)
        encoder->eprc30_defer = 0;
#endif
    }
}
#endif

/* One /dev/soc_vpu descriptor for all native encoders, opened on first use
 * and kept until the process exits.  close() runs the kernel's
 * release-on-close (soc_vpu.c soc_channel_vpu_release), which picks the VPUs
 * to release by the closing thread's id without a lock: it can hand back and
 * power down the VPU while Helix JPEG or another encoder of this process has
 * a job on it, and that job's own release then puts the VPU on the free list
 * a second time (a self-linked list and a hard hang in soc_vpu_request).
 * The descriptor carries no state; channels are requested and released per
 * encoder. */
static pthread_mutex_t t30_vpu_fd_lock = PTHREAD_MUTEX_INITIALIZER;
static int t30_vpu_fd_shared = -1;

static int t30_vpu_fd(void)
{
    int fd;

    pthread_mutex_lock(&t30_vpu_fd_lock);
    if (t30_vpu_fd_shared < 0)
        t30_vpu_fd_shared = open("/dev/soc_vpu", O_RDWR | O_CLOEXEC);
    fd = t30_vpu_fd_shared;
    pthread_mutex_unlock(&t30_vpu_fd_lock);
    return fd;
}

#if defined(HELIX_T21_SYNTAX)
/* One shared reference/reconstruction ring instead of two reference
 * pictures (t21_ref_ring.h), as the vendor T23 does for pictures up to
 * 1920x1088; default on, OPENIMP_REF_SHARE=0 restores the two pictures.
 * 0 on success or when off. */
static int t30_ref_share_alloc(T30HelixEncoder *encoder, const char *tag)
{
    const char *env = getenv("OPENIMP_REF_SHARE");
    uint32_t mbw = encoder->sps.i_mb_width ? (uint32_t)encoder->sps.i_mb_width
                                           : (encoder->params.width + 15u) / 16u;
    uint32_t mbh = (encoder->params.height + 15u) / 16u;
#if defined(PLATFORM_T23)
    int exact = t23_ring_exact();
#else
    int exact = 0;
#endif

    if (env && env[0] == '0')
        return 0;
    if (mbw > 120u || mbh > 68u) {
        IMP_LOG_INFO("Encoder", "Helix: reference sharing skipped above "
                     "1920x1088 (as the vendor)");
        return 0;
    }
    if (!t21_ref_ring_saves_ex(mbw, mbh, exact)) {
        /* the 256 extra lines cost more than the second picture saves */
        IMP_LOG_INFO("Encoder", "Helix: reference sharing skipped, picture "
                     "too small");
        return 0;
    }
    if (t30_dma_allocate_vpu(&encoder->reference[0].dma,
                             t21_ref_ring_bytes_ex(mbw, mbh, exact), tag, encoder->pool_ref) != 0)
        return -1;
    t21_ref_ring_init_ex(&encoder->ring, encoder->reference[0].dma.phys_addr,
                         mbw, mbh, exact);
    encoder->reference[0].y = encoder->ring.base_y;
    encoder->reference[0].c = encoder->ring.base_c;
    encoder->ref_share = 1;
    env = getenv("OPENIMP_REF_SHARE_DEBUG");
    encoder->ref_share_debug = env && env[0] == '1';
    env = getenv("OPENIMP_REF_SHARE_FLAGS");
    encoder->ring_flags = env ? (uint8_t)strtoul(env, NULL, 16) : 0u;
    env = getenv("OPENIMP_REF_SHARE_B0");
    encoder->ring_b0 = env ? (uint8_t)strtoul(env, NULL, 16) : 0u;
    IMP_LOG_INFO("Encoder", "Helix: reference sharing on (ring %uK instead "
                 "of 2 x %uK)", encoder->reference[0].dma.size >> 10,
                 t21_ref_pair_bytes(mbw, mbh) >> 11);
    return 0;
}
#else
static void t30_ref_share_ignored(void)
{
    const char *env = getenv("OPENIMP_REF_SHARE");

    if (env && env[0] == '1')
        IMP_LOG_INFO("Encoder", "OPENIMP_REF_SHARE: reference sharing "
                     "exists only on T21/T23");
}
#endif

int OpenIMP_T30_HelixCreatePool(T30HelixEncoder **encoder_out,
                                const HWEncoderParams *params, int pool_ref)
{
    T30HelixEncoder *encoder;
    uint64_t frame_size;
    uint64_t aligned_luma_size;
    uint64_t reference_size;
    unsigned int i;
#if defined(PLATFORM_T23)
    int window_forced = 0;   /* OPENIMP_T23_HELIX_BS_KIB set */
#endif

    /* The descriptors carry macroblock dimensions in eight bits.  The
     * slice programs the luma stride as the picture width but places the
     * chroma plane at mb_width * 16 * mb_height * 16, and the bottom
     * padding lays it out at width * aligned_height: both only agree when
     * the width is a whole number of macroblocks. */
    if (!encoder_out || !params || !params->width || !params->height ||
        (params->width & 15u) ||
        params->width > 255u * 16u || params->height > 255u * 16u)
        return -1;
    frame_size = (uint64_t)params->width * params->height;
    if (frame_size > UINT32_MAX / 2u)
        return -1;
    aligned_luma_size = (((uint64_t)params->width + 15u) & ~15ull) *
                        (((uint64_t)params->height + 15u) & ~15ull);
    reference_size = aligned_luma_size + aligned_luma_size / 2u;
    if (aligned_luma_size > UINT32_MAX || reference_size > UINT32_MAX)
        return -1;
    encoder = calloc(1, sizeof(*encoder));
    if (!encoder)
        return -1;
    encoder->fd = -1;
    encoder->pool_ref = pool_ref;
#if defined(HELIX_T21_SYNTAX)
    encoder->eprc_qp = -1;
    {
        /* on as the OEM (#986): the T23 1.3.0 / T21 1.0.33 channels run
         * the macroblock QP of h264_get_mb_qp (T23 0xc1cbc, SAS offsets
         * h264_sas_ofst 0x104ec0) without an IMP_Encoder_SetMbRC call: box
         * FixQP 25 streams carry MB QP 14 (I) / 17 (P) in flat macroblocks
         * on both vendor libraries.  It reaches the Helix with the picture
         * rate controller (eprc_on).  OPENIMP_EPRC_MBRC=0 switches it off. */
        const char *mbrc = getenv("OPENIMP_EPRC_MBRC");

        encoder->mbrc_on = !(mbrc && mbrc[0] == '0');
        mbrc = getenv("OPENIMP_EPRC_MBRC_LOG");
        encoder->mbrc_log = mbrc ? (uint32_t)strtoul(mbrc, NULL, 0) : 0u;
    }
    helix_mbrc_set(encoder, params->mb_rc);
#endif
#if defined(PLATFORM_T30)
    {
        /* on as the OEM (#217); OPENIMP_EPRC_MBRC=0 switches it off */
        const char *mbrc = getenv("OPENIMP_EPRC_MBRC");

        encoder->eprc30_mbrc_on = !(mbrc && mbrc[0] == '0');
        mbrc = getenv("OPENIMP_EPRC_MBRC_LOG");
        encoder->eprc30_mbrc_log = mbrc ? (uint32_t)strtoul(mbrc, NULL, 0) : 0u;
    }
    t30_mbrc_set(encoder, params->mb_rc);
#endif
    encoder->params = *params;
#if defined(PLATFORM_T20)
    /* the application's QP range as given (t30_normalize_params turns a
     * min QP of 0 into 18) */
    encoder->t20rc_min_qp = params->max_qp ? params->min_qp : 0u;
    encoder->t20rc_max_qp = params->max_qp ? params->max_qp : 51u;
#endif
#if defined(PLATFORM_T30)
    encoder->eprc30_min_qp = params->max_qp ? params->min_qp : 0u;
    encoder->eprc30_max_qp = params->max_qp ? params->max_qp : 51u;
#endif
    t30_normalize_params(&encoder->params, NULL);
#if defined(HELIX_VENDOR_GOP)
    t30_gop_create(encoder);
#endif
#if defined(PLATFORM_T23)
    t23_rc_config(&encoder->params, &encoder->rc);
    {
        const char *stats = getenv("OPENIMP_T23_RC_STATS");
        unsigned long seconds = stats ? strtoul(stats, NULL, 0) : 0ul;

        if (seconds <= 3600ul)
            encoder->stats.seconds = (uint32_t)seconds;
    }
#endif

#if defined(PLATFORM_T23)
    encoder->input_size = (uint32_t)(aligned_luma_size +
                                     aligned_luma_size / 2u);
#endif
    encoder->fd = t30_vpu_fd();
    if (encoder->fd < 0)
        goto fail;
    memset(&encoder->channel, 0, sizeof(encoder->channel));
    encoder->channel.mdelay = T30_CHANNEL_DELAY_MS;
#if !defined(PLATFORM_T23)
    {
        /* OPENIMP_T30_HELIX_TIMEOUT_MS=<ms>: a shorter soc_vpu wait than
         * the OEM's 20 s (100 .. 20000), for testing the failure limit */
        const char *timeout = getenv("OPENIMP_T30_HELIX_TIMEOUT_MS");
        unsigned long value = timeout ? strtoul(timeout, NULL, 0) : 0ul;

        if (value >= 100ul && value <= 20000ul)
            encoder->channel.mdelay = (uint32_t)value;
    }
#endif
#if defined(PLATFORM_T23)
    {
        const char *timeout = getenv("OPENIMP_T23_HELIX_TIMEOUT_MS");
        unsigned long value = timeout ? strtoul(timeout, NULL, 0) : 0ul;

        if (value >= 100ul && value <= 20000ul)
            encoder->channel.mdelay = (uint32_t)value;
    }
    {
        /* =1: also require ENDFLAG (retry once, then drop and restart the
         * GOP), for comparing against the default on a device */
        const char *strict = getenv("OPENIMP_T23_HELIX_STRICT_STATUS");

        encoder->strict_status = strict && strict[0] == '1';
    }
    encoder->bsf_stop = t23_bsf_stop();
#endif
    encoder->channel.thread_id = -1;
    if (ioctl(encoder->fd, T30_CHANNEL_REQUEST, &encoder->channel) != 0)
        goto fail;
#if defined(HELIX_T21_SYNTAX)
    /* Size the per-channel buffers for the picture, as the stock encoder
     * sizes its per-channel buffer pool from the channel's resolution:
     * EMC per-macroblock scratch (T21: the stock 1 MiB layout, 996 KiB at
     * 1080p, 140 KiB at 360p; T23: the captured 2 MiB layout at 1080p,
     * 0.26 MiB at 360p), and a bitstream window of one raw picture (an
     * all-I_PCM picture fits; at least 256 KiB, at most the 1 MiB of the
     * T21 layout). */
#if defined(PLATFORM_T23)
    /* T23: t23_emc_layout: the vendor 1.3.0 one (#774, after the #799
     * command list fix), OPENIMP_T23_EMC=t21|t23 for the older ones */
    encoder->scratch_size = t23_emc_layout(
        (params->width + 15u) / 16u, (params->height + 15u) / 16u,
        encoder->scratch_offset);
#elif defined(PLATFORM_T20)
    /* T20 (and T10 through the T20 build) keeps the earlier layout: the
     * 1 MiB layout is only measured on a T21 (cam-D) */
    encoder->scratch_size = T23_HelixScratchLayout(
        (params->width + 15u) / 16u, (params->height + 15u) / 16u,
        encoder->scratch_offset);
#else
    encoder->scratch_size = T21_HelixScratchLayout(
        (params->width + 15u) / 16u, (params->height + 15u) / 16u,
        encoder->scratch_offset);
#endif
    {
        uint64_t window = (reference_size + 0xffffu) &
                          ~(uint64_t)0xffffu;

        if (window < (256u << 10))
            window = 256u << 10;
#if defined(PLATFORM_T23)
        /* T23: up to 2 MiB (1080p); the allocation below falls back to
         * the 1 MiB T21 window when reserved memory is short */
        if (window > (2u << 20))
            window = 2u << 20;
#else
        if (window > (1u << 20))
            window = 1u << 20;
#endif
#if defined(PLATFORM_T23)
        {
            /* OPENIMP_T23_HELIX_BS_KIB=<KiB>: a larger (or smaller)
             * window, 256 KiB .. 4 MiB in 64 KiB steps, for testing the
             * core's window limit against reserved memory on a device */
            const char *kib = getenv("OPENIMP_T23_HELIX_BS_KIB");
            unsigned long value = kib ? strtoul(kib, NULL, 0) : 0ul;

            if (value >= 256ul && value <= 4096ul) {
                window = ((uint64_t)value << 10) & ~(uint64_t)0xffffu;
                window_forced = 1;
            }
        }
#endif
#if defined(HELIX_SHARED_BITSTREAM)
        /* the window lies in the shared buffer: keep it inside the pool
         * size (IMP_Encoder_SetPoolSize), down to the 256 KiB minimum */
        {
            uint32_t pool = OpenIMP_HelixBitstream_PoolSize();

            if (pool > 4096u && window + 4096u > pool) {
                window = (pool - 4096u) & ~0xffffu;
                if (window < (256u << 10))
                    window = 256u << 10;
            }
        }
#endif
        encoder->bitstream_kib = (uint32_t)(window >> 10);
    }
#endif
#if defined(PLATFORM_T23)
    if (t30_ref_share_alloc(encoder, "t23-helix-ref") != 0)
        goto fail;
    for (i = 0; !encoder->ref_share && i < 2u; i++) {
        if (t30_dma_allocate_vpu(&encoder->reference[i].dma,
                                 (uint32_t)reference_size,
                                 "t23-helix-ref", encoder->pool_ref) != 0)
            goto fail;
        encoder->reference[i].y = encoder->reference[i].dma.phys_addr;
        encoder->reference[i].c = encoder->reference[i].y +
                                  (uint32_t)aligned_luma_size;
    }
    /* The core does not stop at the window end (1080p: up to 1.79 MB
     * written for a 1 MiB window).  The arena is allocated top-down, so
     * the EMC scratch goes between the references and the bitstream
     * buffer: a spill upwards runs into the scratch of the picture that
     * is being dropped anyway, not into the reference the next P picture
     * predicts from (the scratch is 996 KiB at 1080p in the T21 layout,
     * #799; the largest spill seen, 0.79 MB, was with the earlier 1 MiB
     * window; with the 2 MiB window it is not measured).  The window
     * starts at the 128-byte aligned slice
     * data; a page of slack keeps even a full window inside the
     * allocation.  Short of reserved memory: the 1 MiB T21 window. */
    if ((encoder->pool_ref ||     /* a bound channel: its own, in the pool */
         t23_bs_adopt_guard(&encoder->emc, encoder->scratch_size,
                            (encoder->bitstream_kib << 10) + 4096u) != 0) &&
        t30_dma_allocate_vpu(&encoder->emc, encoder->scratch_size,
                             "t23-helix-emc", encoder->pool_ref) != 0)
        goto fail;
    t23_emc_canary_arm(encoder);
    t23_emc_extent_arm(encoder);
    if (t23_bs_attach((encoder->bitstream_kib << 10) + 4096u,
                      &encoder->emc) == 0) {
        encoder->shared_bs = 1;
    } else if (t30_dma_allocate_vpu(&encoder->temporary,
                                    (encoder->bitstream_kib << 10) + 4096u,
                                    "t23-helix-bs", encoder->pool_ref) != 0) {
        if (window_forced || encoder->bitstream_kib <= 1024u ||
            t30_dma_allocate_vpu(&encoder->temporary, (1u << 20) + 4096u,
                                 "t23-helix-bs", encoder->pool_ref) != 0)
            goto fail;
        encoder->bitstream_kib = 1024u;
    }
    if (t30_dma_allocate(&encoder->descriptor, T30_DESCRIPTOR_WINDOW,
                         "t23-helix-desc", encoder->pool_ref) != 0)
        goto fail;
    if (!encoder->shared_bs)
        t23_canary_arm(encoder);
#else
    if (t30_dma_allocate(&encoder->descriptor, T30_DESCRIPTOR_WINDOW,
                         "t30-helix-desc", encoder->pool_ref) != 0)
        goto fail;
#if defined(HELIX_SHARED_BITSTREAM)
    /* Only the T21 command list points the VPU at an EMC scratch area.
     * The bitstream goes to the shared buffer, taken per picture. */
    if (
#if defined(HELIX_T21_SYNTAX)
        t30_dma_allocate_vpu(&encoder->emc, encoder->scratch_size,
                             "t30-helix-emc", encoder->pool_ref) != 0 ||
#endif
        OpenIMP_HelixBitstream_Reserve(t30_bitstream_bytes(encoder)) != 0)
#elif defined(PLATFORM_T21)
    if (t30_dma_allocate(&encoder->temporary, T30_BITSTREAM_WINDOW,
                         "t30-helix-bs", encoder->pool_ref) != 0)
#else
    if (t30_dma_allocate(&encoder->temporary, (uint32_t)frame_size * 2u,
                         "t30-helix-bs", encoder->pool_ref) != 0)
#endif
        goto fail;
#if defined(PLATFORM_T20)
    encoder->t10 = t30_soc_is_t10();
    if (encoder->t10) {
        /* T10 reconstructions keep a one-macroblock border around both
         * planes; y/c are the padded plane bases (the deblocker writes
         * there, T10_H264_BuildDescriptor adds the border offset for the
         * MCE reference read). */
        uint8_t mbw = (uint8_t)(((uint32_t)params->width + 15u) / 16u);
        uint8_t mbh = (uint8_t)(((uint32_t)params->height + 15u) / 16u);
        uint32_t luma_plane = (uint32_t)T10_H264_ReferencePlaneSize(mbw, mbh, 0);
        uint32_t chroma_plane = (uint32_t)T10_H264_ReferencePlaneSize(mbw, mbh, 1);

        for (i = 0; i < 2u; i++) {
            if (t30_dma_allocate_vpu(&encoder->reference[i].dma,
                                     luma_plane + chroma_plane,
                                     "t10-nvpu-ref", encoder->pool_ref) != 0)
                goto fail;
            encoder->reference[i].y = encoder->reference[i].dma.phys_addr;
            encoder->reference[i].c = encoder->reference[i].dma.phys_addr +
                luma_plane;
        }
    } else
#endif
#if defined(HELIX_T21_SYNTAX)
    if (t30_ref_share_alloc(encoder, "t21-helix-ref") != 0)
        goto fail;
#endif
    for (i = 0; i < 2u
#if defined(HELIX_T21_SYNTAX)
         && !encoder->ref_share
#endif
         ; i++) {
        if (t30_dma_allocate_vpu(&encoder->reference[i].dma,
                                 (uint32_t)reference_size,
                                 "t30-helix-ref", encoder->pool_ref) != 0)
            goto fail;
        encoder->reference[i].y = encoder->reference[i].dma.phys_addr;
        encoder->reference[i].c = encoder->reference[i].y +
                                  (uint32_t)aligned_luma_size;
    }
#endif
#if !defined(HELIX_T21_SYNTAX)
    t30_ref_share_ignored();
#endif
    /* T10/T20: the OEM programs the ROI regions in every command list.
     * T21: the 1.0.33 libimp never does (beyond vendor): OpenIMP programs
     * them like T20.  With no ROI set the table is all zero and the command
     * list is unchanged.  OPENIMP_T21_ROI=0 switches it off
     * (docs/T1X_ROI_CHROMA.md).
     * T23: the OEM 1.3.0 i264e copies the table into slice +752 of every
     * picture (hwicodec_pf_h264e_t21_enc 0x29468, H264E_T21_SliceInit
     * 0x40044..0x40068); the native encoder does the same.
     * OPENIMP_T23_ROI=0 switches it off (docs/ROI.md).
     * T30: the OEM H264E_T30_SliceInit programs them (vendor behaviour). */
#if defined(PLATFORM_T23)
    {
        const char *roi_env = getenv("OPENIMP_T23_ROI");

        encoder->roi_hw = !(roi_env && roi_env[0] == '0');
    }
#elif defined(HELIX_T21_SYNTAX)
    {
        const char *roi_env = getenv("OPENIMP_T21_ROI");

        encoder->roi_hw = !(roi_env && roi_env[0] == '0');
    }
#elif defined(PLATFORM_T20)
    encoder->roi_hw = 1;
#else
    /* T30: the OEM H264E_T30_SliceInit programs the eight IMP regions
     * (0x40044.., see T30_H264_BuildDescriptor); with no region set the
     * registers are zero as before */
    encoder->roi_hw = 1;
#endif
    encoder->chroma_qp_offset = 0;
    t30_init_parameter_sets(encoder);
    h264_cabac_init();
    if (t30_generate_headers(encoder) != 0)
        goto fail;
    t30_start_rate_control(encoder, encoder->params.qp);
    encoder->force_idr = 1;
#if defined(PLATFORM_T30)
    t30_black_start_reset(&encoder->bs,
                          t30_black_start_wanted(getenv("OPENIMP_T30_BLACK_START")));
#endif
    *encoder_out = encoder;
    LOG_CODEC("T30 Helix: native encoder ready channel=%u %ux%u desc=0x%08x",
              encoder->channel.channel_id, params->width, params->height,
              encoder->descriptor.phys_addr);
#if defined(HELIX_T21_SYNTAX) && !defined(PLATFORM_T23)
    IMP_LOG(LOG_NOTICE, "Encoder", "T21 Helix: encoder ready channel=%u %ux%u "
                 "rmem desc=0x%08x emc=0x%08x/%uK ref=0x%08x/0x%08x %uK "
                 "each, bitstream window %uK in the shared %uK buffer",
                 encoder->channel.channel_id, params->width, params->height,
                 encoder->descriptor.phys_addr, encoder->emc.phys_addr,
                 encoder->scratch_size >> 10, encoder->reference[0].y,
                 encoder->reference[1].y, (uint32_t)(reference_size >> 10),
                 encoder->bitstream_kib,
                 OpenIMP_HelixBitstream_Size() >> 10);
#endif
#if defined(PLATFORM_T20)
    if (encoder->t10)
        IMP_LOG_INFO("Encoder", "T10 NVPU: %ux%u uses the T10 command list "
                     "(padded references)", params->width, params->height);
#endif
#if defined(PLATFORM_T23)
    IMP_LOG(LOG_NOTICE, "Encoder", "T23 Helix: native encoder ready channel=%u "
                 "%ux%u rc=%u bitrate=%u fps=%u/%u gop=%u qp=%u [%u,%u] "
                 "desc=0x%08x emc=0x%08x/%uK bs=0x%08x/%uK "
                 "ref=0x%08x/0x%08x timeout=%ums bsf-stop=%s",
                 encoder->channel.channel_id,
                 params->width, params->height, encoder->params.rc_mode,
                 encoder->params.bitrate, encoder->params.fps_num,
                 encoder->params.fps_den, encoder->params.gop_length,
                 encoder->params.qp, encoder->params.min_qp,
                 encoder->params.max_qp, encoder->descriptor.phys_addr,
                 encoder->emc.phys_addr, encoder->scratch_size >> 10,
                 encoder->temporary.phys_addr, encoder->bitstream_kib,
                 encoder->reference[0].y, encoder->reference[1].y,
                 encoder->channel.mdelay, encoder->bsf_stop ? "on" : "off");
    t23_rc_log(encoder, "ready");
#endif
    return 0;

fail:
    LOG_CODEC("T30 Helix: create failed: %s", strerror(errno));
#if defined(PLATFORM_T23)
    IMP_LOG_ERR("Encoder", "T23 Helix: native encoder create failed for "
                "%ux%u: %s", params->width, params->height, strerror(errno));
#endif
    OpenIMP_T30_HelixDestroy(encoder);
    return -1;
}

int OpenIMP_T30_HelixCreate(T30HelixEncoder **encoder_out,
                            const HWEncoderParams *params)
{
    return OpenIMP_T30_HelixCreatePool(encoder_out, params, 0);
}

/* The VPU encodes whole macroblocks, so a 1080-line picture is coded as
 * 1088 lines and the decoder crops the last eight.  The T20/T21/T30 ISP
 * frame channel lays NV12 out with the chroma plane at the
 * macroblock-aligned height but only writes the visible lines: luma rows
 * 1080..1087 and chroma rows 540..543 keep whatever the VBM buffer held
 * (zeros or another frame).  Zero chroma is saturated green, and the
 * encoder carries the padding into the visible rows of the last macroblock
 * row (chroma DC transform across the 8x8 block, deblocking, P_Skip and
 * motion compensation from the padded reference), which shows as a
 * flickering green stripe at the bottom.  Replicate the last visible luma
 * and chroma rows into the padding, as the H.264 cropping model expects.
 * Returns 1 when the padding was written.  T21 / T23: with the crop flag of
 * the vendor list the VPU itself repeats line 7 of the last macroblock row
 * over lines 8..15, which is right for 1080 lines only (#2439). */
static int t30_pad_input_rows(const T30HelixEncoder *encoder,
                               const IMPFrameInfo *frame)
{
    uint32_t width = encoder->params.width;
    uint32_t height = encoder->params.height;
    uint32_t aligned_height = (uint32_t)encoder->sps.i_mb_height * 16u;
    uint32_t chroma_height = (height + 1u) / 2u;
    uint8_t *luma;
    uint8_t *chroma;
    uint32_t row;

    if (height >= aligned_height || !frame->virAddr ||
        (uint64_t)frame->size <
            (uint64_t)width * aligned_height * 3u / 2u)
        return 0;
    luma = (uint8_t *)(uintptr_t)frame->virAddr;
    chroma = luma + width * aligned_height;
    /* the source rows were written by DMA; drop stale cache lines
     * (bidirectional, as the IVS path does: write back + invalidate is
     * safe whatever the line state is) */
    (void)DMA_RmemFlushCache(luma + width * (height - 1u), width, 2);
    (void)DMA_RmemFlushCache(chroma + width * (chroma_height - 1u), width, 2);
    for (row = height; row < aligned_height; row++)
        memcpy(luma + width * row, luma + width * (height - 1u), width);
    for (row = chroma_height; row < aligned_height / 2u; row++)
        memcpy(chroma + width * row, chroma + width * (chroma_height - 1u),
               width);
    (void)DMA_RmemFlushCache(luma + width * height,
                             width * (aligned_height - height), 1);
    (void)DMA_RmemFlushCache(chroma + width * chroma_height,
                             width * (aligned_height / 2u - chroma_height),
                             1);
    return 1;
}

#if defined(HELIX_T21_SYNTAX)
/* OPENIMP_REF_SHARE_DEBUG=1: the ring registers of the first command
 * lists, to compare with the stock sequence. */
static void t30_ring_dump(T30HelixEncoder *encoder, size_t pairs)
{
    static const uint32_t regs[] = {
        0x10014, 0x10018, 0x50000, 0x5006c, 0x50070, 0x50074, 0x50078,
        0x50110, 0x50114, 0x60004, 0x60008, 0x6000c, 0x60014, 0x60018,
        0x6001c, 0x60020, 0x80030, 0xb0000, 0xb0008, 0xb0014, 0xb0018,
        0xb0030, 0xb0034
    };
    const uint32_t *d = (const uint32_t *)(uintptr_t)encoder->descriptor.virt_addr;
    char line[400] = "";
    size_t n = 0, i, j;

    if (!encoder->ref_share_debug || encoder->ring_dumped >= 8u)
        return;
    encoder->ring_dumped++;
    for (i = 0; i < sizeof(regs) / sizeof(regs[0]); i++)
        for (j = 0; j < pairs; j++)
            if ((d[2 * j + 1] & 0xffffcu) == regs[i] && n < sizeof(line)) {
                n += (size_t)snprintf(line + n, sizeof(line) - n,
                                      " %x=%08x", regs[i], d[2 * j]);
                break;
            }
    IMP_LOG_INFO("Encoder", "Helix ring regs:%s", line);
}
#endif

static int t30_helix_encode_job(T30HelixEncoder *encoder,
                                const IMPFrameInfo *frame,
                                HWStreamBuffer **stream_out);

#if !defined(PLATFORM_T23)
/* T20/T21/T30: count consecutive failed pictures for the caller's failure
 * limit (OpenIMP_T30_HelixFailures).  A frame refused for its size is the
 * source's fault, not the encoder's, and does not count. */
static int t30_helix_encode_job_counted(T30HelixEncoder *encoder,
                                        const IMPFrameInfo *frame,
                                        HWStreamBuffer **stream_out)
{
    uint32_t rejects = encoder->input_rejects;
    int ret = t30_helix_encode_job(encoder, frame, stream_out);

    if (ret == 0)
        encoder->failures = 0;
    else if (encoder->input_rejects == rejects)
        encoder->failures++;
    return ret;
}

#if defined(PLATFORM_T21) && !defined(PLATFORM_T20)
int OpenIMP_T30_HelixChromaQpOffset(const T30HelixEncoder *encoder)
{
    return encoder ? encoder->chroma_qp_offset : 0;
}
#endif
#if defined(PLATFORM_T20)
int OpenIMP_T30_HelixPictureQp(const T30HelixEncoder *encoder)
{
    return encoder ? encoder->pic_qp : 0;
}
#endif

uint32_t OpenIMP_T30_HelixFailures(const T30HelixEncoder *encoder)
{
    return encoder ? encoder->failures : 0u;
}
#endif

#if defined(HELIX_HSKIP)
/* ---- IMP_Encoder_SetChnHSkip: the OEM reference structure (src/hskip) ----
 * i264e_reconfig_hskip_set only marks the new skip header pending;
 * i264e_idr_reconfig applies it with the next IDR picture (no extra IDR).
 * The structure runs when the skip type is not N1X or when maxSameSceneCnt
 * asks for an IDR period (skip types N1X, H1M; T21: N1X keeps the plain GOP
 * logic of this file, the structure of N1X is the same chain of P pictures);
 * otherwise the plain GOP logic of this file is unchanged.  Black enhancement
 * is applied from the next picture.
 *
 * T10/T20 take the skip attributes as given.  The T21 1.0.33 library runs
 * them through i264e_validate_parameters (hskip_t21_validate): in SMART rate
 * control only, with m and n of its own.  The T30 1.0.5 library does the same
 * (i264e_validate_parameters 0x48d04 of the 4.7.2 build: rate-control method
 * param[0x2f] != 3 (SMART) -> memset of the six words param[0x28..0x2d], at
 * CreateChn and in i264e_idr_reconfig; SMART: type 0..6, m/n by the same
 * per-type table as T21, maxSameSceneCnt 0..100).  T30X b63: CBR streams of the
 * vendor are plain IPPP for every skip type, also after a run-time
 * SetChnHSkip; so the T30 structure runs in SMART only (#24). */

#if defined(PLATFORM_T30) && !defined(PLATFORM_T20) && !defined(PLATFORM_T21) && !defined(PLATFORM_T23)
#define HELIX_T30_HS_VALIDATE 1
#endif

#if defined(HELIX_T21_SYNTAX) || defined(HELIX_T30_HS_VALIDATE)
static int hs_is_smart(const HWEncoderParams *hp)
{
    return hp->rc_mode == HW_RC_MODE_VBR && (hp->rc_flags & HW_RC_FLAG_SMART) != 0u;
}
#endif

/* the attributes the OEM encoder runs, from the application's values */
static void hs_attr(const HWEncoderParams *hp, HSkipAttr *a)
{
#if defined(HELIX_T21_SYNTAX)
    a->type = hp->hskip_type;
    a->m = hp->hskip_m;
    a->n = hp->hskip_n;
    a->same = hp->same_scene_gops;
    a->scenecut = (hp->hskip_flags & HW_HSKIP_SCENECUT) != 0u;
    a->black = (hp->hskip_flags & HW_HSKIP_BLACK) != 0u;
    hskip_t21_validate(a, hs_is_smart(hp), hp->gop_length);
#else
    uint32_t t = hp->hskip_type;

    a->type = t;
    a->m = hp->hskip_m;
    a->n = hp->hskip_n;
    /* the effective IDR period of the OEM: maxSameSceneCnt counts for N1X and H1M only */
    a->same = (t == 0u || t == 5u || t == 6u) ? hp->same_scene_gops : 0u;
    a->scenecut = (hp->hskip_flags & HW_HSKIP_SCENECUT) != 0u;
    a->black = (hp->hskip_flags & HW_HSKIP_BLACK) != 0u;
#if defined(HELIX_T30_HS_VALIDATE)
    {
        /* T30 1.0.5 i264e_validate_parameters: outside SMART the six words are zero (plain GOP, no black
         * enhancement); in SMART m and n follow the type (as T21), maxSameSceneCnt 0..100 (T21 1..100: the
         * same IDR period, both count only above 1) */
        uint32_t same = hp->same_scene_gops;

        hskip_t21_validate(a, hs_is_smart(hp), hp->gop_length);
        if (!hs_is_smart(hp))
            a->same = 0u;
        else
            a->same = same > 100u ? 100u : same;
        a->same = (a->type == 0u || a->type == 5u || a->type == 6u) ? a->same : 0u;
    }
#endif
#endif
}

static int t20_hs_wanted(const HWEncoderParams *hp)
{
#if defined(HELIX_T21_SYNTAX)
    HSkipAttr a;

    hs_attr(hp, &a);
    return a.type != 0u;
#elif defined(HELIX_T30_HS_VALIDATE)
    HSkipAttr a;

    hs_attr(hp, &a);
    return a.type != 0u || (a.same > 1u && (hp->hskip_flags & HW_HSKIP_SET));
#else
    return hp->hskip_type != 0u ||
           (hp->same_scene_gops > 1u && (hp->hskip_flags & HW_HSKIP_SET));
#endif
}

static int t20_hs_differs(const T30HelixEncoder *e)
{
    const HWEncoderParams *hp = &e->params;
    HSkipAttr a;

    hs_attr(hp, &a);
    return e->hs_type != a.type || e->hs_m != a.m ||
           e->hs_n != a.n || e->hs_same != a.same ||
           e->hs_gop != hp->gop_length ||
           e->hs_scenecut != a.scenecut;
}

/* the third reconstruction buffer (skip types with three buffers) */
static int t20_hs_alloc3(T30HelixEncoder *e)
{
    uint32_t mbw = (uint32_t)e->sps.i_mb_width, mbh = (uint32_t)e->sps.i_mb_height;
    T30ReferenceFrame *r = &e->reference[2];

    if (r->dma.phys_addr)
        return 0;
#if defined(PLATFORM_T20)
    if (e->t10) {
        uint32_t luma = (uint32_t)T10_H264_ReferencePlaneSize((uint8_t)mbw, (uint8_t)mbh, 0);
        uint32_t chroma = (uint32_t)T10_H264_ReferencePlaneSize((uint8_t)mbw, (uint8_t)mbh, 1);

        if (t30_dma_allocate(&r->dma, luma + chroma, "t10-nvpu-ref", 0) != 0)
            return -1;
        r->y = r->dma.phys_addr;
        r->c = r->dma.phys_addr + luma;
    } else
#endif
    {
        uint32_t luma = ((e->params.width + 15u) & ~15u) * ((e->params.height + 15u) & ~15u);

        (void)mbw;
        (void)mbh;
        if (t30_dma_allocate(&r->dma, luma + luma / 2u, "t30-helix-ref", 0) != 0)
            return -1;
        r->y = r->dma.phys_addr;
        r->c = r->y + luma;
    }
    return 0;
}

#if defined(HELIX_T21_SYNTAX)
/* The skip structures predict from up to three separate reconstruction pictures; the one reference ring
 * (t21_ref_ring.h) keeps only the previous picture.  The ring allocation in reference[0] serves as the plain
 * buffer 0 (the planes keep their addresses: the luma ring is larger than a picture, the chroma ring follows
 * it), buffer 1 is added when the encoder was created with the ring.  Done at an IDR picture. */
static int t21_hs_plain(T30HelixEncoder *e)
{
    T30ReferenceFrame *r = &e->reference[1];

    if (r->dma.phys_addr)
        return 0;
    {
        uint32_t luma = ((e->params.width + 15u) & ~15u) * ((e->params.height + 15u) & ~15u);

        if (t30_dma_allocate(&r->dma, luma + luma / 2u, "t30-helix-ref", 0) != 0)
            return -1;
        r->y = r->dma.phys_addr;
        r->c = r->y + luma;
    }
    return 0;
}
#endif

/* A failed parameter-set rebuild for a structure change: put the SPS / PPS of the
 * running structure and their header bytes back, so that the switch is all or
 * nothing and the next IDR tries it again (#2379, E2-31). */
static void t20_hs_headers_restore(T30HelixEncoder *e, const h264_sps_t *sps, const h264_pps_t *pps)
{
    e->sps = *sps;
    e->pps = *pps;
    if (t30_generate_headers(e) != 0)
        IMP_LOG_ERR("Encoder", "Helix: the parameter sets of the running structure could not be rebuilt");
}

/* Take the requested structure over at an IDR.  Returns 0 and sets hs_on, or -1 (the
 * structure is not started: the picture is then coded by the plain GOP logic). */
static int t20_hs_apply(T30HelixEncoder *e)
{
    const HWEncoderParams *hp = &e->params;
    int want = t20_hs_wanted(hp);
    HSkipAttr a;

    hs_attr(hp, &a);
    if (want) {
        int refs3 = 0;
#if defined(HELIX_T21_SYNTAX)
        int need_sps = e->sps.i_num_ref_frames < 2;
#else
        int need_sps = e->sps.i_num_ref_frames != t30_sps_num_ref(hp, 1);
#endif

#if defined(HELIX_T21_SYNTAX)
        refs3 = hskip_buffers_t21(a.type) == 3u;
        if (e->ref_share) {
            if (t21_hs_plain(e) != 0) {
                IMP_LOG_ERR("Encoder", "Helix: no memory for the reconstruction pictures of HSkip type %u; "
                            "the plain GOP is kept", a.type);
                e->hs_on = 0;
                return -1;
            }
            e->ref_share = 0;
            IMP_LOG_INFO("Encoder", "Helix: reference sharing off, HSkip type %u predicts from separate pictures", a.type);
        }
#else
        refs3 = hskip_buffers(a.type) != 2u;
#endif
        if (refs3 && t20_hs_alloc3(e) != 0) {
            size_t used = 0, total = 0, largest = 0;

            (void)DMA_RmemStats(&used, &total, &largest);
            IMP_LOG_ERR("Encoder", "Helix: no memory for the third reference picture of HSkip type %u "
                        "(rmem used %zu of %zu, largest free block %zu); the plain GOP is kept, the structure "
                        "is not tried again until SetChnHSkip changes it", a.type, used, total, largest);
            /* remember the refused structure: t20_hs_differs is then false and the plain GOP does not try it
             * again at every IDR (the vendor refuses such a type once, i264e_reconfig_hskip_set) */
            e->hs_type = a.type;
            e->hs_m = a.m;
            e->hs_n = a.n;
            e->hs_same = a.same;
            e->hs_gop = hp->gop_length;
            e->hs_scenecut = a.scenecut;
            e->hs_nomem = 1;
            e->hs_on = 0;
            return -1;
        }
        if (need_sps) {
            const h264_sps_t sps0 = e->sps;
            const h264_pps_t pps0 = e->pps;

#if defined(HELIX_T21_SYNTAX)
            e->sps.i_num_ref_frames = 2;
            e->sps.b_gaps_in_frame_num_value_allowed = 1;
#else
            /* the running structure counts (t30_sps_num_ref) */
            e->hs_on = 1;
            t30_init_parameter_sets(e);
#endif
            if (t30_generate_headers(e) != 0) {
                e->hs_on = 0;
                t20_hs_headers_restore(e, &sps0, &pps0);
                return -1;
            }
        }
#if defined(HELIX_T21_SYNTAX)
        hskip_init_t21(&e->hs, hp->gop_length, a.type, a.m, a.n, a.same);
#else
        hskip_init(&e->hs, hp->gop_length, a.type, a.m, a.n, a.same);
#endif
        e->hs_type = a.type;
        e->hs_m = a.m;
        e->hs_n = a.n;
        e->hs_same = a.same;
        e->hs_gop = hp->gop_length;
        e->hs_scenecut = a.scenecut;
        e->hs_nomem = 0;
        e->hs_on = 1;
        IMP_LOG_INFO("Encoder", "Helix: HSkip structure type %u m %u n %u same %u gop %u (%u buffers)",
                     a.type, a.m, a.n, a.same, hp->gop_length, e->hs.buffers);
    } else {
        e->hs_on = 0;
        e->hs_type = a.type;
        e->hs_m = a.m;
        e->hs_n = a.n;
        e->hs_same = a.same;
        e->hs_gop = hp->gop_length;
        e->hs_scenecut = 0;
#if !defined(HELIX_T21_SYNTAX)
        e->hs_type = 0;
        e->hs_m = e->hs_n = e->hs_same = 0;
        if (e->sps.i_num_ref_frames != t30_sps_num_ref(hp, 0)) {
            const h264_sps_t sps0 = e->sps;
            const h264_pps_t pps0 = e->pps;

            t30_init_parameter_sets(e);
            if (t30_generate_headers(e) != 0) {
                t20_hs_headers_restore(e, &sps0, &pps0);
                return -1;
            }
        }
#endif
    }
    return 0;
}

#if defined(PLATFORM_T20)
/* i264e_ratecontrol_start tells the OEM controller whether the picture opens a GOP
 * (counter % gop == 0): with an IDR period of several GOPs also a picture that is not
 * an IDR does */
static int t20_rc_gopstart(const T30HelixEncoder *e, int idr)
{
    if (e->hs_on && e->hs.gop)
        return e->hs_pic.counter % e->hs.gop == 0;
    return idr;
}

/* IMP_Encoder_SetChangeRef: T20 i264e_ratecontrol_start copies the flag into the controller state of every picture
 * (E+216); the T10 branch reads it only when the controller is set up (i264e_ratecontrol_init, E+225), so on T10 a
 * new value counts from the next controller restart (t20_rc_start) */
static void t20_change_ref_apply(T30HelixEncoder *e)
{
    if (e->t20rc_on)
        e->t20rc.params.mb_rc2 = e->params.change_ref_off ? 0u : 1u;
}

/* T20 only (the OEM tests its CPU id): the controller reports a scene cut */
static int t20_scene_idr(const T30HelixEncoder *e)
{
    return e->t20rc_on && RCT20_Scene(&e->t20rc) == 4u;
}

static int t20_hs_cond(const T30HelixEncoder *e)
{
    return e->hs_on && hskip_rc_cond(&e->hs, &e->hs_pic, e->t10);
}
#elif defined(PLATFORM_T30)
/* T30 1.0.5 i264e_ratecontrol_start (i264e parameter [0] = 3 on every T30 cpu id): the controller's GOP-start flag
 * (E+0x904f4, EPRC30_FrameStart) is counter % gop == 0, also for a picture of an IDR period of several GOPs that is
 * not an IDR; there is no HSkip class byte (that is the [0] = 1 branch) */
static int t20_rc_gopstart(const T30HelixEncoder *e, int idr)
{
    if (e->hs_on && e->hs.gop)
        return e->hs_pic.counter % e->hs.gop == 0;
    return idr;
}

/* i264e_decide_slice_type_and_rd tests [0] in 2..3 and the scene class E+0x90428 == 4 (T30: [0] = 3); on T30 nothing
 * writes E+0x90428 (only the T20 controller of [0] = 2 does), so the scene-cut IDR of the skip types never fires */
static int t20_scene_idr(const T30HelixEncoder *e)
{
    (void)e;
    return 0;
}
#else
/* T21 1.0.33 i264e_decide_slice_type_and_rd: the class the controller gave the previous picture is 5 (scene change);
 * T23 1.3.0 the same (E+0x82c = eprc E+1596, tests/hskip/sceneidr_t23.txt) */
static int t20_scene_idr(const T30HelixEncoder *e)
{
    return e->eprc_on && e->hs_on &&
           hskip_t21_scene_idr(e->hs.counter, e->hs.gop, e->params.rc_mode != HW_RC_MODE_FIXQP,
#if defined(PLATFORM_T23)
                               (int)EPRC_PictureClass(&e->eprc));
#else
                               (int)EPRC21_PictureClass(&e->eprc));
#endif
}
#endif

/* The plain GOP logic ping-pongs between the buffers 0 and 1: when a structure ends at an IDR picture the last
 * reconstruction may sit in the third buffer */
static void hs_plain_ref(T30HelixEncoder *e)
{
    if (!e->hs_on && e->reference_index > 1u)
        e->reference_index = 0;
}

/* The IDR decision of one picture.  Returns 1 for an IDR picture. */
static int t20_hs_idr(T30HelixEncoder *e, int extra_force)
{
    int force = e->force_idr || !e->have_reference || extra_force;
    uint32_t period = e->params.gop_length;
    int legacy;
    int pending;

    if (e->hs_nomem && t20_hs_differs(e))
        e->hs_nomem = 0;
    pending = t20_hs_differs(e) || (!e->hs_nomem && e->hs_on != t20_hs_wanted(&e->params));

#if defined(HELIX_T21_SYNTAX)
    if (e->eprc_on && e->eprc_idr_gops)
        period *= e->eprc_idr_gops;
#endif
    legacy = force || e->gop_position >= period;
    if (!e->hs_on) {
        /* the plain GOP logic runs; a new structure starts with an IDR */
        if (legacy && pending && t20_hs_wanted(&e->params) && t20_hs_apply(e) == 0) {
            hskip_decide(&e->hs, 1, 0, &e->hs_pic);
            return 1;
        }
        return legacy;
    }
    hskip_decide(&e->hs, force, t20_scene_idr(e), &e->hs_pic);
    if (e->hs_pic.idr && pending) {
        /* i264e_idr_reconfig: new skip header with the IDR */
        if (t20_hs_apply(e) != 0) {
            e->hs_on = 0;
            hs_plain_ref(e);
            return 1;
        }
        if (e->hs_on)
            hskip_decide(&e->hs, 1, 0, &e->hs_pic);
        else
            hs_plain_ref(e);
        return 1;
    }
    return e->hs_pic.idr;
}
#endif


#if defined(PLATFORM_T20)
/*
 * #940: T10/T20 stream buffers are recycled, not malloc'ed per picture.
 * Vendor libimp 3.12.0 writes each picture into a preallocated stream ring
 * (do_channel_process_h264e 0x512fc -> get_empty_framestream_noblock,
 * update_one_frmstrm 0x539dc: no malloc/free on the encode or release
 * path).  OpenIMP allocated the descriptor and the payload per picture and
 * the application thread freed them in ReleaseStream: two trips through
 * the uClibc-ng global malloc lock on each side.  Under a nice -20 burst
 * an application thread preempted inside malloc/free held Encoder-0 off
 * that lock for up to 120 ms after its VPU job, with both capture buffers
 * out, and the 2-bank ring lost 3-4 frames.
 *
 * One block = descriptor + payload.  A lock-free table tracks the blocks
 * handed out (OUT) and the ones given back (FREE, at most
 * HELIX_SC_KEEP_FREE kept); only pointers found in the table are recycled
 * (pointer compare, never a read in front of a foreign pointer), all else
 * goes to free() as before.  A full table falls back to plain malloc.
 */
#define HELIX_SC_SLOTS 16
#define HELIX_SC_KEEP_FREE 4
#define HELIX_SC_HDR ((sizeof(HWStreamBuffer) + 15u) & ~(size_t)15u)
enum { HELIX_SC_EMPTY = 0, HELIX_SC_OUT, HELIX_SC_FREE, HELIX_SC_BUSY };
static struct {
    int state;
    void *block;
    size_t cap;            /* payload bytes */
} helix_sc[HELIX_SC_SLOTS];

static int helix_sc_claim(int i, int from)
{
    int expected = from;

    return __atomic_compare_exchange_n(&helix_sc[i].state, &expected,
                                       HELIX_SC_BUSY, 0, __ATOMIC_ACQUIRE,
                                       __ATOMIC_RELAXED);
}

static void helix_sc_set(int i, int state)
{
    __atomic_store_n(&helix_sc[i].state, state, __ATOMIC_RELEASE);
}

/* descriptor (zeroed) + payload of at least `capacity` bytes */
static HWStreamBuffer *helix_sc_get(size_t capacity, uint8_t **payload)
{
    void *block;
    size_t cap;
    int i;

    for (i = 0; i < HELIX_SC_SLOTS; i++) {
        if (__atomic_load_n(&helix_sc[i].state, __ATOMIC_ACQUIRE) !=
                HELIX_SC_FREE || !helix_sc_claim(i, HELIX_SC_FREE))
            continue;
        if (helix_sc[i].cap >= capacity) {
            block = helix_sc[i].block;
            helix_sc_set(i, HELIX_SC_OUT);
            memset(block, 0, sizeof(HWStreamBuffer));
            *payload = (uint8_t *)block + HELIX_SC_HDR;
            return (HWStreamBuffer *)block;
        }
        helix_sc_set(i, HELIX_SC_FREE);        /* too small, keep it */
    }
    cap = (capacity + 4095u) & ~(size_t)4095u;
    block = malloc(HELIX_SC_HDR + cap);
    if (!block)
        return NULL;
    memset(block, 0, sizeof(HWStreamBuffer));
    *payload = (uint8_t *)block + HELIX_SC_HDR;
    for (i = 0; i < HELIX_SC_SLOTS; i++) {
        if (helix_sc_claim(i, HELIX_SC_EMPTY)) {
            helix_sc[i].block = block;
            helix_sc[i].cap = cap;
            helix_sc_set(i, HELIX_SC_OUT);
            break;
        }
        /* a too small FREE block makes room for the new one */
        if (__atomic_load_n(&helix_sc[i].state, __ATOMIC_ACQUIRE) ==
                HELIX_SC_FREE && helix_sc[i].cap < cap &&
            helix_sc_claim(i, HELIX_SC_FREE)) {
            void *old = helix_sc[i].block;

            helix_sc[i].block = block;
            helix_sc[i].cap = cap;
            helix_sc_set(i, HELIX_SC_OUT);
            free(old);
            break;
        }
    }
    return (HWStreamBuffer *)block;   /* untracked if the table is full */
}

/* 1: `stream` was a recycled block and is back in the table (or freed) */
int OpenIMP_T30_HelixStreamRelease(void *stream)
{
    int i, kept = 0, slot = -1;

    if (!stream)
        return 0;
    for (i = 0; i < HELIX_SC_SLOTS; i++) {
        int st = __atomic_load_n(&helix_sc[i].state, __ATOMIC_ACQUIRE);

        if (st == HELIX_SC_FREE)
            kept++;
        else if (st == HELIX_SC_OUT && slot < 0 && helix_sc[i].block == stream)
            slot = i;
    }
    if (slot < 0 || !helix_sc_claim(slot, HELIX_SC_OUT))
        return 0;
    if (kept >= HELIX_SC_KEEP_FREE) {
        helix_sc[slot].block = NULL;
        helix_sc[slot].cap = 0;
        helix_sc_set(slot, HELIX_SC_EMPTY);
        free(stream);
        return 1;
    }
    helix_sc_set(slot, HELIX_SC_FREE);
    return 1;
}

static void helix_stream_drop(HWStreamBuffer *stream, uint8_t *output)
{
    (void)output;
    if (!OpenIMP_T30_HelixStreamRelease(stream))
        free(stream);
}
#else
static void helix_stream_drop(HWStreamBuffer *stream, uint8_t *output)
{
    free(output);
    free(stream);
}
#endif

/* #1147b: OPENIMP_P2_LOCKSTAT=1 logs per channel every 10 s the wait for
 * the shared bitstream buffer and the CPU time of a picture outside its
 * soc_vpu RUN (job wall time less RUN time). */
__attribute__((unused)) static int t30_dbg_on(void)
{
    static int on = -1;

    if (on < 0) {
        const char *env = getenv("OPENIMP_P2_LOCKSTAT");

        on = env && env[0] == '1';
    }
    return on;
}
__attribute__((unused)) static uint64_t t30_dbg_now(void)
{
    struct timespec ts;

    (void)clock_gettime(CLOCK_MONOTONIC, &ts);
    return (uint64_t)ts.tv_sec * 1000000u + (uint64_t)ts.tv_nsec / 1000u;
}
__attribute__((unused)) static int t30_dbg_run(T30HelixEncoder *encoder, int ret)
{
    if (encoder->dbg_run_t0) {
        uint64_t now = t30_dbg_now();

        encoder->dbg_run_us += now - encoder->dbg_run_t0;
        if (!encoder->dbg_first_run)
            encoder->dbg_first_run = encoder->dbg_run_t0;
        encoder->dbg_last_end = now;
        encoder->dbg_run_t0 = 0;
    }
    return ret;
}
__attribute__((unused)) static void t30_dbg_job(T30HelixEncoder *encoder, uint64_t t0, uint64_t t1)
{
    uint64_t now = t30_dbg_now(), job = now - t1, cpu;

    cpu = job > encoder->dbg_run_us ? job - encoder->dbg_run_us : 0u;
    encoder->dbg_n++;
    encoder->dbg_cpu_sum += cpu;
    if (cpu > encoder->dbg_cpu_max)
        encoder->dbg_cpu_max = cpu;
    if (cpu > 20000u)
        encoder->dbg_over20++;
    if (t1 - t0 > encoder->dbg_wait_max)
        encoder->dbg_wait_max = t1 - t0;
    if (encoder->dbg_first_run) {
        uint64_t pre = encoder->dbg_first_run - t1, post = now - encoder->dbg_last_end;

        if (pre > encoder->dbg_pre_max)
            encoder->dbg_pre_max = pre;
        if (post > encoder->dbg_post_max)
            encoder->dbg_post_max = post;
        encoder->dbg_pre20 += pre > 20000u;
        encoder->dbg_post20 += post > 20000u;
    }
    encoder->dbg_first_run = encoder->dbg_last_end = 0;
    if (!encoder->dbg_next_log)
        encoder->dbg_next_log = now + 10000000u;
    if (now < encoder->dbg_next_log)
        return;
    encoder->dbg_next_log = now + 10000000u;
    IMP_LOG(LOG_NOTICE, "Encoder", "hx %u: n %u bsw %llu pre %llu/%u post %llu/%u "
            "cpu %llu/%llu/%u", (unsigned)encoder->params.width,
            encoder->dbg_n, (unsigned long long)encoder->dbg_wait_max,
            (unsigned long long)encoder->dbg_pre_max, encoder->dbg_pre20,
            (unsigned long long)encoder->dbg_post_max, encoder->dbg_post20,
            (unsigned long long)(encoder->dbg_cpu_sum / encoder->dbg_n),
            (unsigned long long)encoder->dbg_cpu_max, encoder->dbg_over20);
}

#if defined(PLATFORM_T20)
/* T20/T10 (#2297): the command list has no bitstream end either (same
 * i264e family as the T30), so a noisy picture above the stock 0x12c000
 * vpuBs was written past the buffer.  Like the T30 (#697) the shared buffer
 * grows to width x height x 2 of the channel (or the pool size when
 * larger).  It grows at the first picture, after CreateChn allocated the
 * references, and without rmem for it the picture uses the buffer it has
 * (at least the 1 MiB window).  Every picture gets the whole buffer. */
static int t20_bitstream_lock(T30HelixEncoder *encoder)
{
    uint32_t pool = OpenIMP_HelixBitstream_PoolSize();
    uint64_t need = (uint64_t)encoder->params.width *
                    encoder->params.height * 2u;

    if (need > UINT32_MAX - 4096u)
        need = UINT32_MAX - 4096u;
    if (need < pool)
        need = pool;
    if (need < t30_bitstream_bytes(encoder))
        need = t30_bitstream_bytes(encoder);
    if (OpenIMP_HelixBitstream_Lock((uint32_t)need, &encoder->temporary) == 0)
        return 0;
    if (!encoder->bs_short_logged) {
        encoder->bs_short_logged = 1;
        IMP_LOG_WARN("Encoder", "Helix: no rmem for a %u-byte bitstream "
                     "buffer (%ux%u x 2), using the smaller one",
                     (uint32_t)need, encoder->params.width,
                     encoder->params.height);
    }
    return OpenIMP_HelixBitstream_Lock(t30_bitstream_bytes(encoder),
                                       &encoder->temporary);
}
#endif

int OpenIMP_T30_HelixEncode(T30HelixEncoder *encoder,
                            const IMPFrameInfo *frame,
                            HWStreamBuffer **stream_out)
{
#if defined(HELIX_SHARED_BITSTREAM)
    int ret;
    uint64_t dbg_t0, dbg_t1 = 0;

    if (!encoder || !frame || !stream_out || !frame->phyAddr)
        return -1;
    dbg_t0 = t30_dbg_on() ? t30_dbg_now() : 0u;
    /* The picture's bitstream goes to the shared buffer: hold it from the
     * slice header to the copy into the access unit. */
#if defined(PLATFORM_T20)
    if (t20_bitstream_lock(encoder) != 0) {
#else
    if (OpenIMP_HelixBitstream_Lock(t30_bitstream_bytes(encoder),
                                    &encoder->temporary) != 0) {
#endif
        LOG_CODEC("T30 Helix: no shared bitstream buffer");
        return -1;
    }
    dbg_t1 = dbg_t0 ? t30_dbg_now() : 0u;
    encoder->dbg_run_us = 0;
    /* this picture's part of the shared buffer: the slice header area and
     * the window, so cache maintenance and the length check cover the
     * window and not the whole (2 MB) buffer; T20: the whole buffer
     * (Lock() filled the size, #2297) */
#if !defined(PLATFORM_T30) && !defined(PLATFORM_T20)
    encoder->temporary.size = t30_bitstream_bytes(encoder);
#endif
    /* T30: the whole shared buffer (Lock() filled the size; the pool size
     * is not read again here, Lock() holds the buffer lock) */
#if defined(HELIX_HSKIP)
    {
        /* a picture that fails leaves the reference structure where it was (the contract of
         * this function: nothing is committed); the decision for it is taken back */
        HSkip hs = encoder->hs;
        HSkipPic hp = encoder->hs_pic;
        int on = encoder->hs_on;
        uint32_t t = encoder->hs_type, m = encoder->hs_m, n = encoder->hs_n, same = encoder->hs_same,
                 gop = encoder->hs_gop, sc = encoder->hs_scenecut;

        ret = t30_helix_encode_job_counted(encoder, frame, stream_out);
        if (ret != 0) {
            encoder->hs = hs;
            encoder->hs_pic = hp;
            encoder->hs_on = on;
            encoder->hs_type = t; encoder->hs_m = m; encoder->hs_n = n; encoder->hs_same = same;
            encoder->hs_gop = gop; encoder->hs_scenecut = sc;
        }
    }
#else
    ret = t30_helix_encode_job_counted(encoder, frame, stream_out);
#endif
    memset(&encoder->temporary, 0, sizeof(encoder->temporary));
    OpenIMP_HelixBitstream_Unlock();
    if (dbg_t0)
        t30_dbg_job(encoder, dbg_t0, dbg_t1);
    return ret;
#elif defined(PLATFORM_T23)
    if (encoder && encoder->shared_bs) {
        int ret;

        if (!frame || !stream_out || !t30_frame_readable(frame))
            return -1;
        /* this picture's window in the shared area, from the slice header
         * to the copy into the access unit (stock bsbufsem); the canary
         * at its end is armed per picture, other jobs write there */
        if (OpenIMP_T23_HelixBs_Lock((encoder->bitstream_kib << 10) + 4096u,
                                     &encoder->temporary) != 0) {
            LOG_CODEC("T23 Helix: shared bitstream area missing");
            return -1;
        }
        encoder->temporary.size = (encoder->bitstream_kib << 10) + 4096u;
        t23_canary_arm(encoder);
        ret = t30_helix_encode_job(encoder, frame, stream_out);
        memset(&encoder->temporary, 0, sizeof(encoder->temporary));
        OpenIMP_T23_HelixBs_Unlock();
        return ret;
    }
    return t30_helix_encode_job(encoder, frame, stream_out);
#else
    return t30_helix_encode_job_counted(encoder, frame, stream_out);
#endif
}

static int t30_helix_encode_job(T30HelixEncoder *encoder,
                                const IMPFrameInfo *frame,
                                HWStreamBuffer **stream_out)
{
    uint8_t *temporary;
    uint8_t *output;
    HWStreamBuffer *stream;
    T30AnnexBWriter writer;
    bs_t bits;
    uint32_t capacity;
    uint32_t header_length;
    uint32_t offset = 0;
    uint32_t qp;
    unsigned int output_index;
    int idr;
    size_t descriptor_pairs;
#if defined(HELIX_HSKIP)
    int hs_black = 0;           /* BlackEnhance: an all-skip slice instead of the encoder */
    int bs_skip = 0;            /* OPENIMP_T30_BLACK_START P picture: the same all-skip slice */
    uint8_t black_buf[256];
    const uint8_t *payload = NULL;
    int sc_force = 0;           /* bEnableScenecut: the picture is coded again as an IDR picture */
#if defined(PLATFORM_T20)
    uint32_t sc_qp = 0;
#endif
#endif
#if defined(HELIX_T21_HSKIP)
    uint32_t hs_tries = 0;      /* T21: re-encodes of the picture in hand (the scene cut is judged on the first try) */
#endif
#if defined(PLATFORM_T30)
    uint32_t t30_reencodes = 0u;
#endif
#if defined(PLATFORM_T20)
    uint32_t t20_reencodes;
    /* SetChangeRef second try (i264e_slice_write): cr_second: this run is the second try; the kept try of the
     * picture is in cr_buf once the second try ran and was not smaller */
    int cr_second = 0;
    HSkipPic cr_pic;
    int32_t cr_ref = -1;
    uint32_t cr_hdr = 0, cr_len = 0;
    const uint8_t *hdr_ptr = NULL;
#endif

    if (!encoder || !frame || !stream_out || !t30_frame_readable(frame))
        return -1;
#if defined(HELIX_T21_SYNTAX)
    encoder->source_padded = 0;
#endif
    /* Nothing below commits encoder state until the access unit exists: a
     * failed picture leaves a requested IDR, the GOP position and the
     * reference chain exactly as they were. */
#if defined(PLATFORM_T23)
    /* The VPU reads input by physical address.  Only hand it a frame whose
     * address is the reserved-memory translation of its mapping and that
     * holds a complete macroblock-aligned NV12 picture; anything else is
     * dropped here instead of becoming a DMA from arbitrary memory.
     * An IVDC frame has no memory: its picture comes over IVDC, unless the
     * ISP ran too far ahead (openimp_t23_ivdc.c, then it is dropped). */
    if (OpenIMP_T23_IvdcFrame(frame)) {
        /* the vendor's 3-frame start skip happens before the encoder, in
         * the p2 poll (#1241: here it failed PollingStream) */
        if (OpenIMP_T23_IvdcCheck(frame, &encoder->ivdc_overflow,
                                  &encoder->ivdc_mem_line,
                                  &encoder->ivdc_threshold,
                                  &encoder->ivdc_time_ms) != 0) {
            encoder->ivdc_drops++;
            return -1;
        }
        encoder->ivdc_on = 1;
    } else {
    encoder->ivdc_on = 0;
    if (!frame->virAddr || frame->size < encoder->input_size ||
        DMA_VirtToPhys((const void *)(uintptr_t)frame->virAddr) !=
            frame->phyAddr) {
        IMP_LOG_ERR("Encoder", "T23 Helix: rejecting frame phys=0x%08x virt=0x%08x "
                  "size=%u (need %u in reserved memory)", frame->phyAddr,
                  frame->virAddr, frame->size, encoder->input_size);
        return -1;
    }
    if (frame->pixfmt && frame->pixfmt != T23_NV12_FOURCC &&
        encoder->frame_number == 0u)
        IMP_LOG_WARN("Encoder", "T23 Helix: frame format 0x%08x is not NV12; encoding "
                  "it as NV12", frame->pixfmt);
    /* Write back what the CPU drew into the frame (OSD) before DMA. */
    if (DMA_RmemFlushCache((void *)(uintptr_t)frame->virAddr,
                           encoder->input_size, 1) != 0) {
        IMP_LOG_ERR("Encoder", "T23 Helix: input flush failed");
        return -1;
    }
    /* 1080 lines: the VPU pads (vendor crop flag) */
    if ((encoder->params.height & 15u) != 8u)
        encoder->source_padded = (uint8_t)t30_pad_input_rows(encoder, frame);
    }
#else
    /* The VPU reads the picture by physical address: refuse a frame that
     * does not hold a whole visible NV12 picture (a size of 0 means the
     * source did not say).  The macroblock-aligned size cannot be asked
     * for: the T20/T21 1080p frame channel's sizeimage stops short of
     * 1088 lines. */
    if (frame->size &&
        (uint64_t)frame->size < (uint64_t)encoder->params.width *
                                    encoder->params.height * 3u / 2u) {
        if (encoder->input_rejects++ < 5u)
            IMP_LOG_ERR("Encoder", "Helix: rejecting a %u-byte frame for "
                        "%ux%u NV12", frame->size, encoder->params.width,
                        encoder->params.height);
        return -1;
    }
#if defined(HELIX_T21_SYNTAX)
    encoder->source_padded = (uint8_t)t30_pad_input_rows(encoder, frame);
#else
    (void)t30_pad_input_rows(encoder, frame);
#endif
#if defined(PLATFORM_T30)
    t30_black_start_picture(encoder, frame);
#endif
#endif
#if defined(HELIX_HSKIP)
t20_picture:
    idr = t20_hs_idr(encoder, sc_force);        /* the plain GOP logic unless an HSkip structure runs */
#else
    idr = encoder->force_idr || !encoder->have_reference ||
          encoder->gop_position >= encoder->params.gop_length
#if defined(HELIX_T21_SYNTAX)
              * (encoder->eprc_on && encoder->eprc_idr_gops ?
                 encoder->eprc_idr_gops : 1u)
#endif
          ;
#endif
#if defined(HELIX_T21_SYNTAX)
    t30_csc_sps_refresh(encoder, idr);
#endif
#if defined(HELIX_VENDOR_GOP)
    if (idr)
        t30_idr_reconfig(encoder);
#endif
#if defined(PLATFORM_T30)
    /* OPENIMP_T30_BLACK_START: a black P picture predicts the black IDR
     * unchanged, so it is written in software as all-skip (no input, no
     * VPU run, no rate controller: the live IDR starts a fresh one) */
    bs_skip = encoder->bs_now && !idr;
#endif
#if defined(HELIX_T21_SYNTAX)
    if (!idr
#if defined(HELIX_HSKIP)
        && !encoder->hs_on
#endif
        && helix_eprc_scene_cut(encoder)) {
        idr = 1;
        t30_csc_sps_refresh(encoder, idr);      /* #2586: the scene-cut IDR carries the new SPS too */
        encoder->eprc_scene_idrs++;
        if (encoder->eprc_scene_idrs <= 3u ||
            encoder->eprc_scene_idrs % 100u == 0u)
            IMP_LOG_INFO("Encoder", HELIX_EPRC_TAG " Helix eprc: frame=%u "
                         "scene cut, IDR after %u pictures (%u so far)",
                         encoder->frame_number, encoder->gop_position,
                         encoder->eprc_scene_idrs);
    }
    if (idr && encoder->eprc_restart_pending) {
        encoder->eprc_restart_pending = 0;
        encoder->eprc_restarting = 1;
        helix_eprc_start(encoder);
        encoder->eprc_restarting = 0;
    }
#endif
#if defined(PLATFORM_T20)
    t20_trig_idr(encoder, idr);
#endif
    qp = encoder->rate_control_enabled
        ? openimp_t31_rate_controller_qp(&encoder->rate_control)
        : encoder->params.qp;
    if (idr && encoder->params.rc_mode == HW_RC_MODE_FIXQP)
        qp = t30_fixqp_idr_qp(&encoder->params);
#if defined(HELIX_T21_SYNTAX)
    if (encoder->eprc_on) {
        EprcFrameIn in;
        EprcPicture pic;

        memset(&in, 0, sizeof(in));
        in.frames_since_idr = idr ? 0u : encoder->gop_position;
#if defined(PLATFORM_T23)
        /* i264e_ratecontrol_start: the forced QP of a requested IDR (E+1828) */
        if (idr && encoder->force_idr)
            in.frame_qp = encoder->forced_idr_qp;
        in.init_qp = encoder->init_qp;
        memcpy(in.pic, encoder->gdr_ctl, sizeof(encoder->gdr_ctl));
        encoder->gdr_ctl[1] = 0u;
        memset(&encoder->gdr, 0, sizeof(encoder->gdr));
#endif
        if ((
#if !defined(PLATFORM_T23)
             HELIX_EPRC_IS_T21(encoder) ? EPRC21_FrameStart(&encoder->eprc, &in, &pic) :
#endif
             EPRC_FrameStart(&encoder->eprc, &in, &pic)) == 0) {
            qp = pic.qp;
            encoder->eprc_qp = pic.qp;
            encoder->eprc_mbrc = pic.mbrc;
            memcpy(encoder->eprc_ctrl, pic.ctrl, sizeof(pic.ctrl));
#if defined(PLATFORM_T23)
            t23_gdr_map(encoder, &pic.gdr);
#endif
        } else {
            IMP_LOG_WARN("Encoder", HELIX_EPRC_TAG " Helix eprc: picture "
                         "start failed, using the GOP controller");
            helix_eprc_stop(encoder);
        }
    }
#endif
#if defined(PLATFORM_T20)
    if (encoder->t20rc_on) {
        RcT20Picture pic;
        const uint8_t *luma = NULL;

        if (encoder->t20rc_mb && frame->virAddr) {
            /* the macroblock classes read the luma plane the ISP wrote
             * (write back + invalidate keeps CPU-drawn OSD) */
            luma = (const uint8_t *)(uintptr_t)frame->virAddr;
            (void)DMA_RmemFlushCache((void *)(uintptr_t)frame->virAddr,
                                     encoder->params.width *
                                     (uint32_t)encoder->sps.i_mb_height * 16u,
                                     2);
        }
        RCT20_HSkipClass(&encoder->t20rc, t20_hs_cond(encoder));
        RCT20_Start(&encoder->t20rc, t20_rc_gopstart(encoder, idr), luma,
                    encoder->params.width, &pic);
        qp = pic.qp;
    } else if (encoder->t10rc_on) {
        RcT10Picture pic;

        RCT10_HSkipClass(&encoder->t10rc, t20_hs_cond(encoder));
        RCT10_Start(&encoder->t10rc, t20_rc_gopstart(encoder, idr), &pic);
        qp = pic.qp;
    }
    /* i264e_decide_slice_qp: base pictures of the skip structures take the QP of the last IDR picture */
    if (encoder->hs_on && hskip_qp_from_idr(&encoder->hs, &encoder->hs_pic))
        qp = encoder->hs_idr_qp;
    if (sc_force && qp < sc_qp)
        qp = sc_qp;             /* i264e_decide_reset_slice_to_idr: not below the QP of the first try */
    t20_reencodes = 0u;
t20_again:
    payload = NULL;             /* this try's bitstream is in the window */
    hdr_ptr = NULL;
#endif
#if defined(PLATFORM_T30)
    if (encoder->eprc30_on && !bs_skip) {
        EprcPicture pic;

        if (encoder->eprc30_floor_left && --encoder->eprc30_floor_left == 0u)
            EPRC30_SetMinQp(&encoder->eprc30, encoder->eprc30_min_p,
                            encoder->eprc30_min_i);
        EPRC30_FrameStart(&encoder->eprc30, t20_rc_gopstart(encoder, idr), &pic);
        qp = pic.qp;
    }
    if (idr && encoder->eprc30_restart_pending) {
        /* i264e_encode -> i264e_idr_reconfig: the running controller has
         * started this IDR; ratecontrol_init from its QP, start again */
        encoder->eprc30_restart_pending = 0;
        t30_eprc_begin(encoder, encoder->eprc30_on ? (int)qp : -1);
        if (encoder->eprc30_on) {
            EprcPicture pic;

            EPRC30_FrameStart(&encoder->eprc30, t20_rc_gopstart(encoder, idr), &pic);
            qp = pic.qp;
        }
    }
t30_again:
#endif
#if defined(PLATFORM_T23)
    if (!encoder->eprc_on)
        qp = t23_rc_picture_qp(encoder, qp, idr);
    if (idr && encoder->force_idr && encoder->forced_idr_qp > 0) {
        /* IMP_Encoder_Setframelossthd: the IDR after a dropped picture (with
         * eprc the controller took it as E+1828 above) */
        if (!encoder->eprc_on)
            qp = (uint32_t)encoder->forced_idr_qp;
        encoder->forced_idr_qp = 0;
    }
    qp = t23_overflow_qp(encoder, qp, idr);
#endif
    output_index = encoder->have_reference
        ? (encoder->reference_index ^ 1u) : 0u;
#if defined(HELIX_HSKIP)
    encoder->ref_sel = encoder->reference_index;
    hs_black = 0;
    if (encoder->hs_on) {
        /* the structure names the reference and the reconstruction buffer */
        output_index = (unsigned int)encoder->hs_pic.recon;
        encoder->ref_sel = encoder->hs_pic.ref < 0 ? output_index
                                                    : (unsigned int)encoder->hs_pic.ref;
#if defined(PLATFORM_T20)
        if (cr_second)          /* the second try predicts from the third buffer (i264e_get_prev_fram_dec) */
            encoder->ref_sel = (unsigned int)cr_ref;
#endif
        hs_black = !idr && encoder->hs_pic.ftype == HSKIP_FT_ENHANCE &&
                   (encoder->params.hskip_flags & HW_HSKIP_BLACK);
#if defined(PLATFORM_T23)
        /* IVDC direct input: the frame streams into the VPU job, so the picture is coded (no software slice, #2296) */
        if (encoder->ivdc_on)
            hs_black = 0;
#endif
        if (hs_black)
            qp = 0;             /* the OEM codes the all-skip picture at QP 0 */
    }
    if (bs_skip) {
        /* QP 0 as the OEM all-skip picture.  Nothing is reconstructed: the
         * plain GOP logic keeps the buffer of the black IDR as the
         * reference (the decoder's copy equals it); a running HSkip
         * structure keeps its own buffer bookkeeping, as for BlackEnhance */
        hs_black = 0;
        qp = 0;
        if (!encoder->hs_on)
            output_index = encoder->reference_index;
    }
#if defined(PLATFORM_T20)
    if (!t20_reencodes && !cr_second && !sc_force)
        encoder->pic_qp = (int)qp;      /* i264e_encode: *pic = QP, before the slice is coded */
#endif
#endif
#if defined(HELIX_T21_SYNTAX)
    if (encoder->ref_share)
        output_index = 0u;      /* one ring in reference[0] */
#endif
#if defined(HELIX_T21_SYNTAX)
again:
#endif

    h264e_slice_header_init(&encoder->slice_header, &encoder->sps,
                            &encoder->pps,
                            idr ? (int)(encoder->idr_pic_id & 1u) : -1,
#if defined(HELIX_HSKIP)
                            idr ? 0 : (int)((encoder->hs_on ? encoder->hs_pic.counter
                                                            : encoder->gop_position) & 1023u),
#else
                            idr ? 0 : (int)(encoder->gop_position & 1023u),
#endif
                            (int)qp);
    encoder->slice_header.i_type = idr ? SLICE_TYPE_I : SLICE_TYPE_P;
#if defined(HELIX_HSKIP)
    if (encoder->hs_on) {
        /* the long-term base layer of the skip structures (OEM slice header; the second try of
         * SetChangeRef (T10/T20) has the commands of i264e_dec_ref_pic_remark) */
#if defined(PLATFORM_T20)
        const HSkipPic *hsp = cr_second ? &cr_pic : &encoder->hs_pic;
#else
        const HSkipPic *hsp = &encoder->hs_pic;
#endif

        if (idr) {
            encoder->slice_header.b_long_term_reference_flag = hsp->ltr_flag;
        } else {
            if (hsp->reorder) {
                encoder->slice_header.b_ref_pic_list_reordering[0] = 1;
                encoder->slice_header.ref_pic_list_order[0][0].idc = 2;     /* long_term_pic_num */
                encoder->slice_header.ref_pic_list_order[0][0].arg = 0;
            }
            if (hsp->mmco) {
                encoder->slice_header.i_mmco_command_count = 1;
                encoder->slice_header.mmco[0].i_difference_of_pic_nums = 1;  /* the previous picture */
                encoder->slice_header.b_mmco_assign_long_term = 1;
                encoder->slice_header.i_mmco_long_term_idx = 0;
            }
        }
    }
#endif
    encoder->slice_header.i_disable_deblocking_filter_idc = 0;
    temporary = (uint8_t *)(uintptr_t)encoder->temporary.virt_addr;
    memset(temporary, 0, T30_SLICE_OFFSET);
    bs_init(&bits, temporary, T30_SLICE_OFFSET);
    h264e_slice_header_write(&bits, &encoder->slice_header,
                             idr ? NAL_PRIORITY_HIGHEST : NAL_PRIORITY_HIGH);
    bs_align_1(&bits);
    if (bits.i_left != 32) {
#if defined(PLATFORM_T30)
        t30_eprc_drop(encoder);
#endif
        return -1;
    }
    header_length = (uint32_t)(bits.p - bits.p_start);
    h264_cabac_context_init(&encoder->cabac,
                            encoder->slice_header.i_type,
                            (int)qp,
                            encoder->slice_header.i_cabac_init_idc);

    if (idr) {
        t30_color2grey_idr(encoder);
        t30_chroma_qp_idr(encoder);
    }
    helix_watermark(encoder, frame, idr);
#if defined(PLATFORM_T30)
    if (encoder->bs_now && idr &&
        t30_black_start_input(encoder, output_index) != 0) {
        IMP_LOG_WARN("Encoder", "Helix: black start input not ready, "
                     "live from now");
        encoder->bs.active = 0;
        encoder->bs_now = 0;
        encoder->bs_ran = 0;
    }
#endif
    t30_fill_slice(encoder, frame, qp, idr, output_index);
#if defined(PLATFORM_T20)
    if (encoder->t20rc_on) {
        /* the per-picture fields of the OEM T20 command list */
        const uint32_t *table = NULL;
        uint32_t words = RCT20_QpTable(&encoder->t20rc, &table);

        encoder->slice.max_qp_cap = (uint8_t)encoder->t20rc.params.max_qp;
        if (words > T20_QP_TABLE_MAX_WORDS) {
            /* 0x4006c carries the length in bits 21..30: a longer table
             * would be truncated with the mode enabled (bit 31).  Code
             * the picture at the slice QP instead. */
            if (encoder->t20rc_qptab_drops++ % 1000u == 0u)
                IMP_LOG_WARN("Encoder", "T20 rc: macroblock QP table of "
                             "%u words exceeds %u, not used (%u so far)",
                             words, T20_QP_TABLE_MAX_WORDS,
                             encoder->t20rc_qptab_drops);
        } else if (words && 2u * words <= encoder->slice.descriptor_words / 2u) {
            encoder->slice.qp_table_words = (uint16_t)words;
            encoder->slice.qp_table = table;
        }
        encoder->slice.mb_tune = encoder->sps.i_mb_width >= 51 &&
                                 encoder->sps.i_mb_height >= 39 &&
                                 RCT20_Scene(&encoder->t20rc) != 0u;
    } else if (!encoder->t10 && encoder->params.rc_mode == HW_RC_MODE_FIXQP) {
        /* T20 3.12.0, fixed QP: the macroblock QP cap 0x40040 is the channel
         * QP + 3 (51 at most) for I and P pictures alike (soc_vpu capture at
         * QP 10..51), not the slice QP + 13 */
        uint32_t cap = encoder->params.qp + 3u;

        encoder->slice.max_qp_cap = (uint8_t)(cap > 51u ? 51u : cap);
    }
#endif
#if defined(HELIX_T21_SYNTAX)
    if (T21_H264_BuildDescriptor(&encoder->slice,
                                 &descriptor_pairs) != 0) {
#else
    if (
#if defined(PLATFORM_T20)
        encoder->t10 ? T10_H264_BuildDescriptor(&encoder->slice,
                                                &descriptor_pairs) != 0 :
#endif
        T30_H264_BuildDescriptor(&encoder->slice,
                                 &descriptor_pairs) != 0) {
#endif
        LOG_CODEC("T30 Helix: descriptor build failed: %s",
                  strerror(errno));
#if defined(PLATFORM_T30)
        t30_eprc_drop(encoder);
#endif
        return -1;
    }
#if defined(HELIX_T21_SYNTAX)
    if (encoder->ref_share)
        t30_ring_dump(encoder, descriptor_pairs);
#endif
    /* Publish the CPU-built command list before the VPU fetches it.  The
     * VPU-written buffers hold no dirty lines: their cache lines were
     * written back or dropped at create (t30_dma_allocate,
     * t30_dma_allocate_vpu), and the CPU only ever reads the bitstream
     * window (invalidated after RUN below), so the whole-window and
     * whole-reference invalidations per picture are unnecessary. */
    if (DMA_RmemFlushCache(
            (void *)(uintptr_t)encoder->descriptor.virt_addr,
            (uint32_t)(descriptor_pairs * 2u * sizeof(uint32_t)), 1) != 0
#if defined(PLATFORM_T23)
        /* T23 keeps the per-picture invalidation of the bitstream window
         * and the output reference it was device-tested with
         * (claude/t23-native-helix) */
        || DMA_RmemFlushCache(temporary + T30_SLICE_OFFSET,
                              encoder->temporary.size - T30_SLICE_OFFSET,
                              2) != 0
        || DMA_RmemFlushCache(
               (void *)(uintptr_t)encoder->reference[output_index].dma.virt_addr,
               encoder->reference[output_index].dma.size, 2) != 0
#endif
       ) {
        LOG_CODEC("T30 Helix: DMA prepare failed: %s", strerror(errno));
#if defined(PLATFORM_T30)
        t30_eprc_drop(encoder);
#endif
        return -1;
    }
    encoder->channel.vpu_id = (int32_t)T30_HELIX_H264_CORE;
    encoder->channel.codecdir = T30_H264_ENCODE;
    encoder->channel.dma_addr = encoder->descriptor.phys_addr;
    encoder->channel.thread_id = -1;
#if defined(PLATFORM_T23)
#if defined(HELIX_HSKIP)
    if (hs_black) {
        /* BlackEnhance (T23 1.3.0 i264e_icodec_black = T21 1.0.33, tests/hskip/black_vectors.txt): the all-skip
         * slice data in software, the VPU does not run */
        size_t n = hskip_black_slice_data(black_buf, sizeof(black_buf),
                                          (uint32_t)(encoder->sps.i_mb_width * encoder->sps.i_mb_height),
                                          encoder->cabac.state[11]);

        if (!n)
            return -1;
        payload = black_buf;
        encoder->channel.output_len = (uint32_t)n;
        encoder->hs_black_pics++;
    } else
#endif
    {
        int attempt;
        int run_ret = -1;
        int late = 0;
        int overflow = 0;

        int run_errno = 0;
        uint32_t run_ms = 0;
        uint32_t ivdc_st = 0;      /* #807: 0x7c read once per job */

        for (attempt = 0; attempt < 2; attempt++) {
            uint32_t status;
            struct timespec t0, t1;

            encoder->channel.status = 0;
            encoder->channel.output_len = 0;
            /* IVDC frame: the soc_vpu node values helix vpu_start checks
             * (vendor hwicodec_pf_h264e_t21_enc @0x3907c: source address
             * bit 31 -> frame type 3, overflow count, ivdc_mem_line,
             * threshold, frame time in ms) */
            encoder->channel.frame_type = encoder->ivdc_on ? 3u : 0u;
            encoder->channel.overflow_cnt =
                encoder->ivdc_on ? encoder->ivdc_overflow : 0u;
            encoder->channel.ivdc_mem_line =
                encoder->ivdc_on ? encoder->ivdc_mem_line : 0u;
            encoder->channel.data_threshold =
                encoder->ivdc_on ? encoder->ivdc_threshold : 0u;
            encoder->channel.time =
                encoder->ivdc_on ? encoder->ivdc_time_ms : 0u;
            /* #807 kick gate (beyond vendor mode 1): never START the
             * IVDC job in the lost-start window after the previous job */
            if (encoder->ivdc_on) {
                uint32_t gate_us = 0;
                int gate = OpenIMP_T23_IvdcKickGate(&gate_us);

                if (gate != IVDC_GATE_OFF)
                    OpenIMP_T23_IvdcTrace("HG", encoder->frame_number, gate,
                                          0, gate_us);
                /* the frame is lost already: drop it like a soc_vpu
                 * cancel (nothing coded, no IDR), keep the VPU free */
                if (gate == IVDC_GATE_SKIP) {
                    run_ret = 2;
                    run_errno = -1;
                    encoder->ivdc_skips++;
                    break;
                }
            }
            (void)clock_gettime(CLOCK_MONOTONIC, &t0);
            if (encoder->ivdc_on)
                OpenIMP_T23_IvdcTrace("H0", encoder->frame_number, 0, 0, 0);
            errno = 0;
            run_ret = ioctl(encoder->fd, T30_CHANNEL_RUN, &encoder->channel);
            run_errno = errno;
            (void)clock_gettime(CLOCK_MONOTONIC, &t1);
            encoder->dbg_run_us += t30_ts_delta_us(&t0, &t1);
            if (!encoder->dbg_first_run)
                encoder->dbg_first_run = (uint64_t)t0.tv_sec * 1000000u + (uint64_t)t0.tv_nsec / 1000u;
            encoder->dbg_last_end = (uint64_t)t1.tv_sec * 1000000u + (uint64_t)t1.tv_nsec / 1000u;
            run_ms = (uint32_t)((t1.tv_sec - t0.tv_sec) * 1000 +
                                (t1.tv_nsec - t0.tv_nsec) / 1000000);
            status = encoder->channel.status;
            /* #807: one 0x7c read per job, used by the trace and the drop */
            if (encoder->ivdc_on) {
                (void)OpenIMP_T23_IvdcStatusRead(&ivdc_st);
                OpenIMP_T23_IvdcTraceSt("H1", encoder->frame_number, run_ret,
                                        status, run_ms, ivdc_st);
            }
            /* soc_vpu cancelled the IVDC job (2: ring overflow, frame too
             * old or the ISP too far ahead, helix vpu_start): the vendor
             * drops the picture, nothing was coded */
            if (run_ret == 2 && encoder->ivdc_on)
                break;
            late = run_ret == 0 && !(status & T23_SCH_STAT_ENDFLAG) &&
                   (status & T23_SCH_STAT_LATE) && !encoder->strict_status;
            if (run_ret == 0 && !(status & T23_SCH_STAT_ERRORS) &&
                ((status & T23_SCH_STAT_ENDFLAG) || late) &&
                encoder->channel.output_len &&
                encoder->channel.output_len <=
                    (encoder->bitstream_kib << 10))
                break;
            /* A full window is decided by the status (and a length at the
             * window end), never retried: the same job overflows again. */
            if (run_ret == 0 &&
                t23_overflowed(encoder, status, encoder->channel.output_len)) {
                overflow = 1;
                break;
            }
            /* Retry an unexplained result once with the identical job;
             * a timeout (the kernel already waited and reset the core)
             * or an error the core reported would only repeat. */
            if (run_ret != 0 || (status & T23_SCH_STAT_ERRORS) ||
                attempt == 1) {
                attempt = 2;
                break;
            }
            IMP_LOG_WARN("Encoder", "T23 Helix: %ux%u frame=%u %s "
                         "status=0x%08x len=%u, retrying the job",
                         encoder->params.width, encoder->params.height,
                         encoder->frame_number, idr ? "IDR" : "P",
                         status, encoder->channel.output_len);
            encoder->retries++;
            (void)DMA_RmemFlushCache(temporary + T30_SLICE_OFFSET,
                                     encoder->temporary.size -
                                         T30_SLICE_OFFSET, 2);
        }
        /* vendor: IVDC status bit 31 after the job -> no picture, the
         * stream restarts with an IDR */
        if (encoder->ivdc_on && run_ret == 0 && attempt < 2 && !overflow &&
            OpenIMP_T23_IvdcPictureBrokenSt(ivdc_st)) {
            encoder->ivdc_drops++;
            encoder->force_idr = 1;
            helix_eprc_drop(encoder);
            return -1;
        }
        if (run_ret == 2 && encoder->ivdc_on) {
            encoder->ivdc_drops++;
            if (encoder->ivdc_drops <= 5u || encoder->ivdc_drops % 100u == 0u)
                IMP_LOG_WARN("Encoder", "T23 Helix: IVDC frame %u %s "
                             "(%u drops, %u skipped by the kick gate)",
                             encoder->frame_number,
                             run_errno == -1 ? "lost, not kicked"
                                             : "cancelled by soc_vpu",
                             encoder->ivdc_drops, encoder->ivdc_skips);
            helix_eprc_drop(encoder);
            return -1;
        }
        if (overflow) {
            if (!t23_overflow_drop(encoder, idr, qp, encoder->channel.status,
                                   encoder->channel.output_len))
                encoder->failures++;
            helix_eprc_drop(encoder);
            return -1;
        }
        if (attempt >= 2) {
            /* A timed-out, errored or bitstream-full picture leaves no
             * usable reconstruction: restart the GOP.  soc_vpu has already
             * reset the core on a timeout and resets it again before the
             * next job. */
            const char *why;

            /* soc_vpu copies no status back when RUN fails, so the cause
             * is told apart by the time the ioctl took: a failure well
             * inside the job timeout is helix vpu_wait_complete() ending
             * the job on an interrupt without ENDFLAG ("vpu error
             * interrupt" in dmesg, core reset).  Status 0x100 there is
             * the residue of a second interrupt for a job that had
             * already finished (see T23_SCH_STAT_LATE): with the kernel
             * patch 0098 that now fails the picture instead of reaching
             * userspace as a late status. */
            if (run_ret != 0 && run_ms + 100u < encoder->channel.mdelay) {
                encoder->error_irqs++;
                why = "kernel VPU error irq (dmesg status 100 = late irq "
                      "of a finished job)";
            } else if (run_ret != 0) {
                encoder->timeouts++;
                why = "job timeout, core reset";
            } else if (encoder->channel.status & T23_SCH_STAT_ERRORS) {
                why = "error bits in status";
            } else {
                why = "no length after a retry";
            }
            IMP_LOG_ERR("Encoder", "T23 Helix: %ux%u run failed frame=%u "
                        "%s qp=%u ret=%d errno=%d status=0x%x len=%u "
                        "%ums: %s; dropped, next IDR (irq %u, tmo %u)",
                        encoder->params.width, encoder->params.height,
                        encoder->frame_number, idr ? "IDR" : "P", qp,
                        run_ret, run_errno, encoder->channel.status,
                        encoder->channel.output_len, run_ms, why,
                        encoder->error_irqs, encoder->timeouts);
            encoder->force_idr = 1;
            encoder->have_reference = 0;
            encoder->failures++;
            helix_eprc_drop(encoder);
            return -1;
        }
        if (late) {
            /* See T23_SCH_STAT_LATE: the job completed; the length was
             * read back from the bitstream engine. */
            encoder->late_status++;
            if (encoder->late_status <= 3u ||
                encoder->late_status % 100u == 0u)
                IMP_LOG_INFO("Encoder", "T23 Helix: %ux%u frame=%u %s "
                             "completed with late interrupt status "
                             "0x%08x len=%u (%u so far)",
                             encoder->params.width, encoder->params.height,
                             encoder->frame_number, idr ? "IDR" : "P",
                             encoder->channel.status,
                             encoder->channel.output_len,
                             encoder->late_status);
        }
    }
    if (encoder->failures)
        IMP_LOG_INFO("Encoder", "T23 Helix: %ux%u recovered at frame=%u "
                     "(%s, %u bytes) after %u failed picture(s)",
                     encoder->params.width, encoder->params.height,
                     encoder->frame_number, idr ? "IDR" : "P",
                     encoder->channel.output_len, encoder->failures);
    encoder->failures = 0;
#if defined(HELIX_T21_HSKIP)
    /* T23 1.3.0 i264e_slice_write as T21 1.0.33: the scene cut is judged on the first try of a base picture,
     * before the re-encode judge; a black picture reaches neither */
    if (encoder->hs_on && !hs_black && !sc_force && hs_tries == 0u && !idr &&
        hskip_scenecut(&encoder->hs, &encoder->hs_pic, (int)encoder->hs_scenecut, encoder->params.fps_num,
                       encoder->params.fps_den, encoder->channel.output_len * 8u, encoder->hs_idr_bits)) {
        sc_force = 1;
        encoder->hs_scenecuts++;
        if (encoder->hs_scenecuts <= 3u || encoder->hs_scenecuts % 100u == 0u)
            IMP_LOG_INFO("Encoder", "Helix: frame=%u scene cut, %u bytes at qp=%u, coded again as an IDR picture (%u so far)",
                         encoder->frame_number, encoder->channel.output_len, qp, encoder->hs_scenecuts);
        encoder->eprc_qp = (int)qp;     /* i264e_ratecontrol_init(E, ctx+0x2e4) */
        encoder->eprc_restarting = 1;
        helix_eprc_start(encoder);
        encoder->eprc_restarting = 0;
        goto t20_picture;
    }
    /* OEM FRAME_REPEATE_JUDGE: code the picture again with the raised QP */
    if (encoder->eprc_on && !hs_black && helix_eprc_end(encoder, idr, &qp)) {
        hs_tries++;
        goto again;
    }
#else
    /* OEM FRAME_REPEATE_JUDGE: code the picture again with the raised QP */
    if (encoder->eprc_on && helix_eprc_end(encoder, idr, &qp))
        goto again;
#endif
#else
    /* Never let a RUN that returns without reporting a length republish the
     * previous picture's size over stale bitstream bytes. */
    encoder->channel.output_len = 0;
#if defined(HELIX_HSKIP)
    if (hs_black || bs_skip) {
        /* BlackEnhance: the OEM i264e_icodec_black writes the slice data of an
         * all-skip P picture in software and the encoder does not run; the
         * decoder copies the reference picture */
        size_t n = hskip_black_slice_data(black_buf, sizeof(black_buf),
                                          (uint32_t)(encoder->sps.i_mb_width * encoder->sps.i_mb_height),
                                          encoder->cabac.state[11]);

        if (!n)
            return -1;
        payload = black_buf;
        encoder->channel.output_len = (uint32_t)n;
        if (hs_black)
            encoder->hs_black_pics++;
#if defined(PLATFORM_T30)
        else
            encoder->bs_skips++;
#endif
    } else
#endif
    {
#if defined(PLATFORM_T30)
    if (encoder->eprc30_on)
        pthread_mutex_lock(&t30_run_lock);
#endif
    if (t30_dbg_run(encoder, (encoder->dbg_run_t0 = t30_dbg_on() ? t30_dbg_now() : 0u, ioctl(encoder->fd, T30_CHANNEL_RUN, &encoder->channel))) != 0 ||
        !encoder->channel.output_len ||
        encoder->channel.output_len > encoder->temporary.size - T30_SLICE_OFFSET) {
        LOG_CODEC("T30 Helix: run failed frame=%u errno=%d status=0x%08x len=%u",
                  encoder->frame_number, errno, encoder->channel.status,
                  encoder->channel.output_len);
#if defined(HELIX_T21_SYNTAX)
        helix_eprc_drop(encoder);
#endif
#if defined(PLATFORM_T30)
        if (encoder->eprc30_on) {
            pthread_mutex_unlock(&t30_run_lock);
            t30_eprc_drop(encoder);
        }
#endif
        return -1;
    }
#if defined(PLATFORM_T30)
    if (encoder->eprc30_on) {
        t30_eprc_statistics(encoder);
        pthread_mutex_unlock(&t30_run_lock);
    }
    /* T30 1.0.5 i264e_slice_write: i264e_decide_reset_slice_to_idr judges the first try of a picture before the
     * re-encode judge (i264e_ratecontrol_is_reenc); a black picture reaches neither */
    if (encoder->hs_on && !sc_force && t30_reencodes == 0u && !idr &&
        hskip_scenecut(&encoder->hs, &encoder->hs_pic, (int)encoder->hs_scenecut, encoder->params.fps_num,
                       encoder->params.fps_den, encoder->channel.output_len * 8u, encoder->hs_idr_bits)) {
        /* this base picture is larger than the last IDR picture at a whole second: i264e_ratecontrol_init from the
         * QP of this try, the structure restarts, the picture is coded as an IDR picture.  T30 ([0] = 3) keeps the
         * controller's IDR QP: the "not below the first try" rule of T10/T20 (i264e_decide_slice_qp, [0] < 3) and
         * the QP of the last IDR for base pictures do not apply */
        sc_force = 1;
        encoder->hs_scenecuts++;
        if (encoder->hs_scenecuts <= 3u || encoder->hs_scenecuts % 100u == 0u)
            IMP_LOG_INFO("Encoder", "Helix: frame=%u scene cut, %u bytes at qp=%u, coded again as an IDR picture (%u so far)",
                         encoder->frame_number, encoder->channel.output_len, qp, encoder->hs_scenecuts);
        if (encoder->eprc30_on)
            t30_eprc_begin(encoder, (int)qp);
        goto t20_picture;
    }
    if (encoder->eprc30_on) {
        EprcPicture pic;

        /* the OEM counts the slice bytes (header and payload) */
        pic.qp = (uint8_t)qp;
        if (EPRC30_FrameEnd(&encoder->eprc30,
                            header_length + encoder->channel.output_len,
                            encoder->eprc30_regs,
                            encoder->channel.cmpx, &pic,
                            t30_reencodes < 4u && helix_super_judge(&encoder->params)) == 1) {
            /* OEM FRAME_REPEATE_JUDGE_T30: code the picture again at the
             * new QP (the reference input is untouched) */
            encoder->eprc30_reencodes++;
            if (encoder->eprc30_reencodes <= 3u ||
                encoder->eprc30_reencodes % 100u == 0u)
                IMP_LOG_INFO("Encoder", "T30 eprc: frame=%u %s %u bytes at "
                             "qp=%u, coding again at qp=%u (%u so far)",
                             encoder->frame_number, idr ? "IDR" : "P",
                             header_length + encoder->channel.output_len,
                             qp, (uint32_t)pic.qp, encoder->eprc30_reencodes);
            qp = pic.qp;
            t30_reencodes++;
            goto t30_again;
        }
    }
#endif
    }
#if defined(HELIX_T21_HSKIP)
    /* T21 1.0.33 i264e_slice_write: i264e_decide_reset_slice_to_idr judges the first try of a picture before the
     * re-encode judge; a black picture reaches neither the judge nor FRAME_END (i264e_icodec_black) */
    if (encoder->hs_on && !hs_black && !sc_force && hs_tries == 0u && !idr &&
        hskip_scenecut(&encoder->hs, &encoder->hs_pic, (int)encoder->hs_scenecut, encoder->params.fps_num,
                       encoder->params.fps_den, encoder->channel.output_len * 8u, encoder->hs_idr_bits)) {
        /* this base picture is larger than the last IDR picture at a whole second: the rate controller starts again
         * from the QP of this try, the picture is coded as an IDR picture */
        sc_force = 1;
        encoder->hs_scenecuts++;
        if (encoder->hs_scenecuts <= 3u || encoder->hs_scenecuts % 100u == 0u)
            IMP_LOG_INFO("Encoder", "Helix: frame=%u scene cut, %u bytes at qp=%u, coded again as an IDR picture (%u so far)",
                         encoder->frame_number, encoder->channel.output_len, qp, encoder->hs_scenecuts);
        encoder->eprc_qp = (int)qp;     /* i264e_ratecontrol_init(E, ctx+0x2e4) */
        encoder->eprc_restarting = 1;
        helix_eprc_start(encoder);
        encoder->eprc_restarting = 0;
        goto t20_picture;
    }
    if (encoder->eprc_on && !hs_black && helix_eprc_end(encoder, idr, &qp)) {
        hs_tries++;
        goto again;
    }
#endif
#endif
    if (
#if defined(HELIX_HSKIP)
        !hs_black && !bs_skip &&
#endif
        DMA_RmemFlushCache(temporary + T30_SLICE_OFFSET,
                           encoder->channel.output_len, 2) != 0) {
        LOG_CODEC("T30 Helix: bitstream invalidate failed: %s",
                  strerror(errno));
        return -1;
    }
#if defined(HELIX_T21_HSKIP) || defined(PLATFORM_T30)
    if (idr) {
        /* i264e_ratecontrol_end of an IDR picture: its size (T21 E+0x8e4, T30 E+0x906b8) */
        encoder->hs_idr_qp = qp;
        encoder->hs_idr_bits = encoder->channel.output_len * 8u;
    }
#endif
#if defined(PLATFORM_T20)
    if (encoder->hs_on && !sc_force && !cr_second && t20_reencodes == 0u && !idr &&
        hskip_scenecut(&encoder->hs, &encoder->hs_pic, (int)encoder->hs_scenecut, encoder->params.fps_num,
                       encoder->params.fps_den, encoder->channel.output_len * 8u, encoder->hs_idr_bits)) {
        /* i264e_decide_reset_slice_to_idr: this base picture is larger than the last IDR picture at a whole
         * second: rate control starts again, the picture is coded as an IDR picture (QP not below this try's) */
        sc_force = 1;
        sc_qp = qp;
        encoder->hs_scenecuts++;
        if (encoder->hs_scenecuts <= 3u || encoder->hs_scenecuts % 100u == 0u)
            IMP_LOG_INFO("Encoder", "Helix: frame=%u scene cut, %u bytes at qp=%u, coded again as an IDR picture (%u so far)",
                         encoder->frame_number, encoder->channel.output_len, qp, encoder->hs_scenecuts);
        t20_rc_start(encoder);
        goto t20_picture;
    }
    if (idr) {
        /* i264e_ratecontrol_end of an IDR picture: its QP and size */
        encoder->hs_idr_qp = qp;
        encoder->hs_idr_bits = encoder->channel.output_len * 8u;
    }
    if (cr_second) {
        /* i264e_ratecontrol_is_reenc_end: the second try is kept when it is smaller, else the first one
         * (its header and payload, saved when the second try started) is the picture */
        cr_second = 0;
        if (encoder->cr_tries <= 3u || encoder->cr_tries % 100u == 0u)
            IMP_LOG_INFO("Encoder", "Helix: frame=%u second try (reference buffer %u) %u bytes at qp=%u against %u: %s kept (%u so far)",
                         encoder->frame_number, encoder->ref_sel, encoder->channel.output_len, qp, cr_len,
                         hskip_keep_second(encoder->channel.output_len, cr_len) ? "second" : "first", encoder->cr_tries);
        if (hskip_keep_second(encoder->channel.output_len, cr_len)) {
            encoder->cr_second_kept++;
        } else {
            encoder->cr_first_kept++;
            hdr_ptr = encoder->cr_buf;
            payload = encoder->cr_buf + cr_hdr;
            header_length = cr_hdr;
            encoder->channel.output_len = cr_len;
        }
    }
    if (encoder->t20rc_on || encoder->t10rc_on) {
        uint32_t new_qp = qp;
        int again;

        /* the OEM counts the slice bytes (header and payload) */
        if (encoder->t10rc_on) {
            RcT10Stats st;
            RcT10Picture pic;

            st.cmpx = encoder->channel.cmpx;
            st.bits = (header_length + encoder->channel.output_len) * 8u;
            pic.qp = (uint8_t)qp;
            again = RCT10_End(&encoder->t10rc, &st, &pic) == 1;
            new_qp = pic.qp;
        } else {
            RcT20Stats st;
            RcT20Picture pic;

            t20_rc_statistics(encoder, &st,
                              header_length + encoder->channel.output_len);
            pic.qp = (uint8_t)qp;
            again = RCT20_End(&encoder->t20rc, &st, &pic) == 1;
            new_qp = pic.qp;
        }
        if (again && t20_reencodes < 4u) {
            /* OEM FRAME_REPEATE_JUDGE: code the picture again at the
             * new QP (the reference input is untouched) */
            encoder->t20rc_reencodes++;
            if (encoder->t20rc_reencodes <= 3u ||
                encoder->t20rc_reencodes % 100u == 0u)
                IMP_LOG_INFO("Encoder", "%s rc: frame=%u %s %u bytes at "
                             "qp=%u, coding again at qp=%u (%u so far)",
                             encoder->t10rc_on ? "T10" : "T20",
                             encoder->frame_number, idr ? "IDR" : "P",
                             header_length + encoder->channel.output_len,
                             qp, new_qp, encoder->t20rc_reencodes);
            qp = new_qp;
            t20_reencodes++;
            /* i264e_slice_write: a picture of the classes of hskip_prev_frame (H1M_FALSE SBASE, H1M_TRUE LBASE) is
             * coded again with the third buffer as reference (any re-encode, also the super-frame one); the
             * kept try is saved first */
            if (encoder->hs_on && !idr) {
                cr_pic = encoder->hs_pic;
                cr_ref = hskip_prev_frame(&encoder->hs, &cr_pic);
                if (cr_ref >= 0) {
                    size_t need = (size_t)header_length + encoder->channel.output_len;
                    const uint8_t *src_h = hdr_ptr ? hdr_ptr : temporary;
                    const uint8_t *src_p = payload ? payload : temporary + T30_SLICE_OFFSET;

                    if (need > encoder->cr_cap) {
                        uint8_t *nb = malloc(need + 4096u);

                        if (!nb)
                            return -1;
                        memcpy(nb, src_h, header_length);
                        memcpy(nb + header_length, src_p, encoder->channel.output_len);
                        free(encoder->cr_buf);
                        encoder->cr_buf = nb;
                        encoder->cr_cap = need + 4096u;
                    } else {
                        memmove(encoder->cr_buf, src_h, header_length);
                        memmove(encoder->cr_buf + header_length, src_p, encoder->channel.output_len);
                    }
                    cr_hdr = header_length;
                    cr_len = encoder->channel.output_len;
                    hskip_remark(&encoder->hs, &cr_pic);
                    cr_second = 1;
                    encoder->cr_tries++;
                }
            }
            goto t20_again;
        }
        if (idr && encoder->t10 && encoder->rc_trig_pending) {
            /* T10 (vendor camera A/B): the IDR picture is coded and judged by the old controller; the new pair then restarts
             * it, set up as for an IDR (the first P picture starts at the start QP) */
            RcT10Picture sp;

            t20_trig_apply(encoder);
            if (encoder->t10rc_on) {
                RCT10_HSkipClass(&encoder->t10rc, t20_hs_cond(encoder));
                RCT10_Start(&encoder->t10rc, 1, &sp);
            }
        }
    }
#endif

    /* Emit the CPU-written slice header and the VPU's CABAC payload as one
     * escaped NAL straight from the DMA window: no staging copy, and the
     * allocation follows the picture rather than the window size (which
     * also keeps T23's access units small). */
    capacity = (idr ? encoder->headers_size : 0u) +
               t30_annexb_bound(header_length + encoder->channel.output_len) +
               encoder->ud_count * t30_annexb_bound(T30_USER_DATA_MAX_SIZE + 24u);
#if defined(PLATFORM_T20)
    stream = helix_sc_get(capacity, &output);
    if (!stream)
        return -1;
#else
    output = malloc(capacity);
    stream = calloc(1, sizeof(*stream));
    if (!output || !stream) {
        free(output);
        free(stream);
        return -1;
    }
#endif
    if (idr) {
        memcpy(output, encoder->headers, encoder->headers_size);
        offset = encoder->headers_size;
    }
    /* user data (SEI, user_data_unregistered) in front of the slice, as the
     * OEM libimp: 16-byte UUID, then the caller's bytes.  The queue is
     * consumed with this picture. */
    {
        uint32_t ui;

        for (ui = 0; ui < encoder->ud_count; ui++) {
            uint8_t sei_head[8];
            uint32_t payload = 16u + encoder->ud_len[ui];
            uint32_t hl = 0;
            T30AnnexBWriter sw;
            uint32_t rest = payload;

            sei_head[hl++] = 5; /* user_data_unregistered */
            while (rest >= 255u) {
                sei_head[hl++] = 255;
                rest -= 255u;
            }
            sei_head[hl++] = (uint8_t)rest;
            if (t30_annexb_begin(&sw, output + offset, capacity - offset,
                                 NAL_SEI, NAL_PRIORITY_DISPOSABLE) != 0 ||
                t30_annexb_append(&sw, sei_head, hl) != 0 ||
                t30_annexb_append(&sw, t30_user_data_uuid, 16u) != 0 ||
                t30_annexb_append(&sw, encoder->ud_data[ui],
                                  encoder->ud_len[ui]) != 0 ||
                t30_annexb_append(&sw, (const uint8_t *)"\x80", 1u) != 0) {
                helix_stream_drop(stream, output);
                return -1;
            }
            offset = (uint32_t)(sw.output - output);
        }
        encoder->ud_count = 0;
    }
    if (t30_annexb_begin(&writer, output + offset, capacity - offset,
                         idr ? NAL_SLICE_IDR : NAL_SLICE,
                         idr ? NAL_PRIORITY_HIGHEST :
                               NAL_PRIORITY_HIGH) != 0 ||
        t30_annexb_append(&writer,
#if defined(PLATFORM_T20)
                          hdr_ptr ? hdr_ptr :
#endif
                          temporary, header_length) != 0 ||
        t30_annexb_append(&writer,
#if defined(HELIX_HSKIP)
                          payload ? payload :
#endif
                          temporary + T30_SLICE_OFFSET,
                          encoder->channel.output_len) != 0) {
        helix_stream_drop(stream, output);
        return -1;
    }
    stream->virt_addr = (uint32_t)(uintptr_t)output;
    stream->length = (uint32_t)(writer.output - output);
    stream->timestamp = frame->timeStamp;
    stream->frame_type = idr ? HW_FRAME_TYPE_I : HW_FRAME_TYPE_P;
    stream->slice_type = stream->frame_type;
    *stream_out = stream;
    if (idr) {
        encoder->force_idr = 0;
        encoder->gop_position = 0;
        encoder->idr_pic_id++;
    }
    if (encoder->channel.output_len > encoder->max_output_len)
        encoder->max_output_len = encoder->channel.output_len;
#if defined(HELIX_T21_SYNTAX)
    if (encoder->ref_share)
        encoder->ring_n = (idr || !encoder->have_reference)
            ? 0u : encoder->ring_n + 1u;
#endif
#if defined(HELIX_T21_SYNTAX)
    if (!encoder->eprc_on)
        encoder->eprc_qp = (int)qp;
#endif
#if defined(HELIX_HSKIP)
    if (encoder->hs_on && (hs_black || bs_skip))
        hskip_skipped(&encoder->hs);    /* nothing was reconstructed (#2711) */
#endif
    encoder->reference_index = output_index;
    encoder->have_reference = 1;
    encoder->gop_position++;
    encoder->frame_number++;
#if defined(PLATFORM_T23)
    t23_emc_canary_check(encoder);
    t23_emc_extent_check(encoder);
#endif
    if (encoder->rate_control_enabled
#if defined(HELIX_HSKIP)
        && !bs_skip
#endif
       )
        (void)openimp_t31_rate_controller_complete(
            &encoder->rate_control, stream->length * 8u, qp, idr);
#if defined(PLATFORM_T20)
    if (encoder->t20rc_on || encoder->t10rc_on)
        t20_rc_report(encoder, qp, idr, stream->length);
#endif
#if defined(PLATFORM_T30)
    if (encoder->eprc30_on)
        t30_eprc_report(encoder, qp, idr, stream->length);
#endif
#if defined(PLATFORM_T23)
    if (!idr) {
        encoder->last_p_qp = qp;
        encoder->have_p_qp = 1;
    }
    encoder->last_qp = (int)qp;
    t23_rc_stats(encoder, qp, idr, stream->length);
    t23_overflow_settle(encoder, idr, encoder->channel.output_len);
    if (encoder->frame_number <= 3u)
        IMP_LOG_INFO("Encoder", "T23 Helix: %ux%u frame=%u %s bytes=%u "
                     "qp=%u status=0x%08x pairs=%u", encoder->params.width,
                     encoder->params.height, encoder->frame_number,
                     idr ? "IDR" : "P", stream->length, qp,
                     encoder->channel.status,
                     (unsigned int)descriptor_pairs);
#endif
    if (encoder->frame_number <= 4u ||
        (encoder->frame_number % 100u) == 0u)
        /* hw_max against the window sizes the bitstream allocation. */
        LOG_CODEC("T30 Helix: frame=%u %s bytes=%u hw=%u hw_max=%u/%u status=0x%08x desc=%u",
                  encoder->frame_number, idr ? "IDR" : "P",
                  stream->length, encoder->channel.output_len,
                  encoder->max_output_len,
                  encoder->temporary.size - T30_SLICE_OFFSET,
                  encoder->channel.status, (unsigned int)descriptor_pairs);
    return 0;
}

#if defined(PLATFORM_T23)
static int t23_rate_control_restart(T30HelixEncoder *encoder)
{
    uint32_t qp = encoder->rate_control_enabled
        ? openimp_t31_rate_controller_qp(&encoder->rate_control)
        : encoder->params.qp;

    encoder->rate_control_enabled = 0;
    if (qp < encoder->params.min_qp)
        qp = encoder->params.min_qp;
    if (qp > encoder->params.max_qp)
        qp = encoder->params.max_qp;
    if (encoder->params.rc_mode != HW_RC_MODE_FIXQP &&
        encoder->rc.target_bitrate && encoder->params.fps_num &&
        encoder->params.fps_den &&
        openimp_t31_rate_controller_init(
            &encoder->rate_control, encoder->rc.target_bitrate,
            encoder->params.fps_num, encoder->params.fps_den,
            encoder->params.gop_length, encoder->params.min_qp,
            encoder->params.max_qp, qp) == 0)
        encoder->rate_control_enabled = 1;
    t23_rc_apply_band(encoder);
    helix_eprc_start(encoder);
    return 0;
}

int OpenIMP_T30_HelixReconfigure(T30HelixEncoder *encoder,
                                 const HWEncoderParams *params)
{
    HWEncoderParams next;
    T23RcConfig rc;
    uint32_t level;
    int frame_rate_changed;
    int extras_changed, header_changed;
    int restart = 0;

    if (!encoder || !params)
        return -1;
    next = encoder->params;
    if (params->gop_length)
        next.gop_length = helix_gop_cap(params->gop_length);
    if (params->fps_num && params->fps_den) {
        next.fps_num = params->fps_num;
        next.fps_den = params->fps_den;
    }
    if (params->rc_mode <= HW_RC_MODE_VBR)
        next.rc_mode = params->rc_mode;
    if (params->bitrate)
        next.bitrate = params->bitrate;
    if (params->qp && params->qp <= 51u)
        next.qp = params->qp;
    if (params->min_qp && params->min_qp <= 51u)
        next.min_qp = params->min_qp;
    if (params->max_qp && params->max_qp <= 51u)
        next.max_qp = params->max_qp;
    if (next.min_qp > next.max_qp)
        next.min_qp = next.max_qp;
    /* the rate-control extras are always set as a whole (CreateChn,
     * SetChnAttrRcMode) */
    next.static_time = params->static_time;
    next.change_pos = params->change_pos;
    next.quality_level = params->quality_level;
    next.frm_qp_step = params->frm_qp_step;
    next.gop_qp_step = params->gop_qp_step;
    next.bias_level = params->bias_level;
    next.rc_flags = params->rc_flags;
    /* IMP_Encoder_SetChnHSkip at run time (OEM i264e_reconfig_hskip_set ->
     * i264e_idr_reconfig: new skip header, IDR, rate control again) */
    next.same_scene_gops = params->same_scene_gops;
    extras_changed =
        next.same_scene_gops != encoder->params.same_scene_gops ||
        next.static_time != encoder->params.static_time ||
        next.change_pos != encoder->params.change_pos ||
        next.quality_level != encoder->params.quality_level ||
        next.frm_qp_step != encoder->params.frm_qp_step ||
        next.gop_qp_step != encoder->params.gop_qp_step ||
        next.bias_level != encoder->params.bias_level ||
        next.rc_flags != encoder->params.rc_flags;
    /* IMP_Encoder_SetFisheyeEnableStatus (only before CreateChn, so this
     * is the CreateChn value): a per-picture table, nothing to restart */
    encoder->params.fisheye = params->fisheye ? 1u : 0u;
    next.fisheye = encoder->params.fisheye;
    /* IMP_Encoder_SetMbRC; SetChnColor2Grey and SetH264TransCfg (i264e_reconfig_color2gray_set 0x366e8,
     * i264e_reconfig_trans_set 0x372f8): the next IDR picks them up, no controller restart */
    helix_mbrc_set(encoder, params->mb_rc);
    encoder->params.color2grey = params->color2grey ? 1u : 0u;
    encoder->params.chroma_qp_offset = params->chroma_qp_offset;
    /* IMP_Encoder_SetChnHSkipBlackEnhance: i264e_reconfig applies the flag with the next picture */
    encoder->params.hskip_flags = (encoder->params.hskip_flags & ~HW_HSKIP_BLACK) |
                                  (params->hskip_flags & HW_HSKIP_BLACK);
    /* IMP_Encoder_SetChnHSkip, SetSuperFrameCfg: with the next IDR (i264e_idr_reconfig) */
    header_changed =
        params->hskip_type != encoder->params.hskip_type ||
        params->hskip_m != encoder->params.hskip_m ||
        params->hskip_n != encoder->params.hskip_n ||
        params->hskip_flags != encoder->params.hskip_flags ||
        params->super_mode != encoder->params.super_mode ||
        params->super_i_bits != encoder->params.super_i_bits ||
        params->super_p_bits != encoder->params.super_p_bits;
    encoder->params.hskip_type = params->hskip_type;
    encoder->params.hskip_m = params->hskip_m;
    encoder->params.hskip_n = params->hskip_n;
    encoder->params.hskip_flags = params->hskip_flags;
    encoder->params.super_mode = params->super_mode;
    encoder->params.super_i_bits = params->super_i_bits;
    encoder->params.super_p_bits = params->super_p_bits;
    if (header_changed)
        helix_eprc_start(encoder);

    if (!extras_changed &&
        next.gop_length == encoder->params.gop_length &&
        next.fps_num == encoder->params.fps_num &&
        next.fps_den == encoder->params.fps_den &&
        next.rc_mode == encoder->params.rc_mode &&
        next.bitrate == encoder->params.bitrate &&
        next.qp == encoder->params.qp &&
        next.min_qp == encoder->params.min_qp &&
        next.max_qp == encoder->params.max_qp)
        return 0;

    t23_rc_config(&next, &rc);
    if (next.bitrate != encoder->params.bitrate && !extras_changed &&
        next.gop_length == encoder->params.gop_length &&
        next.fps_num == encoder->params.fps_num &&
        next.fps_den == encoder->params.fps_den &&
        next.rc_mode == encoder->params.rc_mode &&
        next.min_qp == encoder->params.min_qp &&
        next.max_qp == encoder->params.max_qp &&
        encoder->rate_control_enabled) {
        /* bitrate only: keep the scene model */
        if (openimp_t31_rate_controller_set_bitrate(&encoder->rate_control,
                                                    rc.target_bitrate) != 0)
            return -1;
    } else {
        restart = 1;
    }
    IMP_LOG_INFO("Encoder", "T23 Helix: %ux%u reconfigured rc=%u bitrate=%u fps=%u/%u "
              "gop=%u qp=%u [%u,%u]", encoder->params.width,
              encoder->params.height, next.rc_mode, next.bitrate,
              next.fps_num, next.fps_den, next.gop_length, next.qp,
              next.min_qp, next.max_qp);
    frame_rate_changed = next.fps_num != encoder->params.fps_num ||
                         next.fps_den != encoder->params.fps_den;
    encoder->params.fps_num = next.fps_num;
    encoder->params.fps_den = next.fps_den;
    encoder->params.gop_length = next.gop_length;
    encoder->params.rc_mode = next.rc_mode;
    encoder->params.bitrate = next.bitrate;
    encoder->params.qp = next.qp;
    encoder->params.min_qp = next.min_qp;
    encoder->params.max_qp = next.max_qp;
    encoder->params.static_time = next.static_time;
    encoder->params.change_pos = next.change_pos;
    encoder->params.quality_level = next.quality_level;
    encoder->params.frm_qp_step = next.frm_qp_step;
    encoder->params.gop_qp_step = next.gop_qp_step;
    encoder->params.bias_level = next.bias_level;
    encoder->params.rc_flags = next.rc_flags;
    encoder->params.same_scene_gops = next.same_scene_gops;
    encoder->rc = rc;
    /* The SPS carries the frame rate (VUI timing) and the level, which
     * depends on frame rate and bitrate (MaxBR), as in UpdateParams: send
     * new parameter sets with the next picture, which must then be an
     * IDR. */
    level = t30_h264_level(next.width, next.height, next.fps_num,
                           next.fps_den, next.bitrate,
                           (uint32_t)encoder->sps.i_num_ref_frames);
    if (frame_rate_changed || level != (uint32_t)encoder->sps.i_level_idc) {
        t30_init_parameter_sets(encoder);
        if (t30_generate_headers(encoder) != 0)
            return -1;
        encoder->force_idr = 1;
    }
    if (restart)
        (void)t23_rate_control_restart(encoder);
    else
        helix_eprc_start(encoder); /* the OEM re-runs i264e_ratecontrol_init */
    t23_rc_log(encoder, "reconfigured");
    return 0;
}

uint32_t OpenIMP_T30_HelixFailures(const T30HelixEncoder *encoder)
{
    return encoder ? encoder->failures : 0u;
}
#endif

#if defined(PLATFORM_T23)
void OpenIMP_T30_HelixSetFrameCtl(T30HelixEncoder *encoder, int32_t init_qp,
                                  const uint32_t gdr[4])
{
    if (!encoder)
        return;
    encoder->init_qp = init_qp;
    memcpy(encoder->gdr_ctl, gdr, sizeof(encoder->gdr_ctl));
}
#endif

/* Visible rectangle of the stream: the SPS frame cropping, as the OEM i264e
 * crop does (the VPU still codes the whole macroblock-aligned picture).
 * Even values inside the picture; call with the encoder idle (between
 * pictures).  The next picture is an IDR carrying the new SPS. */
int OpenIMP_T30_HelixSetCrop(T30HelixEncoder *encoder, int enable,
                             uint32_t x, uint32_t y, uint32_t w, uint32_t h)
{
    uint32_t sx = 0, sy = 0, sw, sh;
    uint32_t old_on, old_x, old_y, old_w, old_h;

    if (!encoder)
        return -1;
    sw = encoder->params.width;
    sh = encoder->params.height;
    if (enable) {
        /* x > sw || w > sw - x: no uint32 wrap (#2276) */
        if (((x | y | w | h) & 1u) || !w || !h || x > sw || w > sw - x ||
            y > sh || h > sh - y)
            return -1;
        sx = x; sy = y; sw = w; sh = h;
    }
    old_on = encoder->crop_on;
    old_x = encoder->crop_x;
    old_y = encoder->crop_y;
    old_w = encoder->crop_w;
    old_h = encoder->crop_h;
    encoder->crop_on = enable ? 1u : 0u;
    encoder->crop_x = sx;
    encoder->crop_y = sy;
    encoder->crop_w = sw;
    encoder->crop_h = sh;
    t30_init_parameter_sets(encoder);
    if (t30_generate_headers(encoder) != 0) {
        /* all or nothing: rebuild the previous SPS/PPS and headers (#2277) */
        encoder->crop_on = old_on;
        encoder->crop_x = old_x;
        encoder->crop_y = old_y;
        encoder->crop_w = old_w;
        encoder->crop_h = old_h;
        t30_init_parameter_sets(encoder);
        (void)t30_generate_headers(encoder);
        return -1;
    }
    encoder->force_idr = 1;
    return 0;
}

int OpenIMP_T30_HelixGetCrop(const T30HelixEncoder *encoder, int *enable,
                             uint32_t *x, uint32_t *y, uint32_t *w,
                             uint32_t *h)
{
    if (!encoder)
        return -1;
    *enable = encoder->crop_on != 0;
    *x = encoder->crop_x;
    *y = encoder->crop_y;
    *w = encoder->crop_w;
    *h = encoder->crop_h;
    return 0;
}

/* The OEM libimp's userDataUuid (IMP_Encoder_InsertUserData). */
const uint8_t t30_user_data_uuid[16] = {
    0xd7, 0x3e, 0xba, 0x3d, 0xe6, 0xa6, 0x4c, 0x80,
    0x93, 0x79, 0x64, 0x0b, 0x42, 0xf2, 0xb8, 0x66
};

int OpenIMP_T30_HelixSetUserData(T30HelixEncoder *encoder, uint32_t count,
                                 const uint32_t *lengths,
                                 const uint8_t (*data)[T30_USER_DATA_MAX_SIZE])
{
    uint32_t i;

    if (!encoder || count > T30_USER_DATA_MAX_CNT)
        return -1;
    for (i = 0; i < count; i++) {
        if (lengths[i] > T30_USER_DATA_MAX_SIZE)
            return -1;
        encoder->ud_len[i] = lengths[i];
        memcpy(encoder->ud_data[i], data[i], lengths[i]);
    }
    encoder->ud_count = count;
    return 0;
}

#if defined(HELIX_VENDOR_GOP)
/* IMP_Encoder_GetGOPSize: i264e parameter 7 (i264e_reconfig_gop_get), the
 * GOP the glue last handed over (rounded up at CreateChn, the rounded or
 * rescaled value after the first picture past a SetGOPSize/SetChnFrmRate),
 * also while it still waits for its IDR */
uint32_t OpenIMP_T30_HelixGop(const T30HelixEncoder *encoder)
{
    if (encoder && encoder->gop_legacy)
        return encoder->params.gop_length;
    return encoder ? encoder->gop.vgop : 0u;
}

uint32_t OpenIMP_T30_GopCreate(uint32_t gop, uint32_t num, uint32_t den)
{
    T30GopGlue g;

#if defined(PLATFORM_T30)
    return t30_gop_glue_create(&g, gop, 0u, num, den);
#else
    return t2x_gop_glue_create(&g, gop, 0u, num, den, T2X_GOP_UNIT_NUM_DEN);
#endif
}

/* IMP_Encoder_GetChnFrmRate: i264e parameter 5 (i264e_reconfig_fps_get), the
 * running rate reduced like i264e_reduce_fraction */
void OpenIMP_T30_HelixRate(const T30HelixEncoder *encoder, uint32_t *num,
                           uint32_t *den)
{
    uint32_t n = encoder ? encoder->params.fps_num : 0u;
    uint32_t d = encoder ? encoder->params.fps_den : 0u;

    t30_gop_reduce(&n, &d);
    *num = n;
    *den = d;
}
#endif

int OpenIMP_T30_HelixRequestIDR(T30HelixEncoder *encoder)
{
    if (!encoder)
        return -1;
    encoder->force_idr = 1;
    return 0;
}

#if defined(PLATFORM_T23)
int OpenIMP_T30_HelixRequestIDRQp(T30HelixEncoder *encoder, int qp)
{
    if (!encoder)
        return -1;
    encoder->force_idr = 1;
    encoder->forced_idr_qp = qp > 0 ? (qp > 51 ? 51 : qp) : 0;
    return 0;
}

int OpenIMP_T30_HelixLastQp(const T30HelixEncoder *encoder)
{
    return encoder ? encoder->last_qp : 0;
}
#endif

int OpenIMP_T30_HelixSetRoi(T30HelixEncoder *encoder,
                            const uint8_t roi[8][7])
{
    if (!encoder || !roi)
        return -1;
    memcpy(encoder->roi, roi, sizeof(encoder->roi));
    return 0;
}

#if !defined(PLATFORM_T23)      /* the T23 codec calls OpenIMP_T30_HelixReconfigure for every picture instead (#2711) */
int OpenIMP_T30_HelixUpdateParams(T30HelixEncoder *encoder,
                                  const HWEncoderParams *requested)
{
    HWEncoderParams next;
    uint32_t level;
    uint32_t qp;
    int frame_rate_changed;
    int model_changed;
#if defined(PLATFORM_T20)
    int t20_range_changed;
#endif

    if (!encoder || !requested)
        return -1;
#if defined(HELIX_T21_SYNTAX)
    helix_mbrc_set(encoder, requested->mb_rc);
#endif
#if defined(PLATFORM_T30)
    t30_mbrc_set(encoder, requested->mb_rc);
#endif
    /* Color2Grey, chroma QP offset: picked up by the next IDR, no
     * rate-control change */
    encoder->params.color2grey = requested->color2grey ? 1u : 0u;
    encoder->params.chroma_qp_offset = requested->chroma_qp_offset;
#if defined(PLATFORM_T20) || defined(HELIX_T21_HSKIP)
    /* IMP_Encoder_SetFisheyeEnableStatus: CreateChn sets the flag after the encoder was made (T21 makes it at
     * CreateChn; T10/T20 with OPENIMP_HELIX_EARLY_CREATE=1) */
    encoder->params.fisheye = requested->fisheye ? 1u : 0u;
#endif
    next = encoder->params;
    next.fps_num = requested->fps_num;
    next.fps_den = requested->fps_den;
    next.gop_length = requested->gop_length;
    next.rc_mode = requested->rc_mode;
    next.bitrate = requested->bitrate;
    next.qp = requested->qp;
    next.min_qp = requested->min_qp;
    next.max_qp = requested->max_qp;
#if defined(HELIX_T21_SYNTAX) || defined(PLATFORM_T20)
    /* the rate-control extras and the IDR period go to the eprc
     * controller (CreateChn, SetChnAttrRcMode); T20: the extras and the
     * application's QP range feed the OEM T20 controller */
    next.static_time = requested->static_time;
    next.change_pos = requested->change_pos;
    next.quality_level = requested->quality_level;
    next.frm_qp_step = requested->frm_qp_step;
    next.gop_qp_step = requested->gop_qp_step;
    next.bias_level = requested->bias_level;
    next.rc_flags = requested->rc_flags;
#if defined(HELIX_T21_SYNTAX)
    next.same_scene_gops = requested->same_scene_gops;
#endif
#if defined(HELIX_T21_HSKIP)
    next.hskip_type = requested->hskip_type;
    next.hskip_m = requested->hskip_m;
    next.hskip_n = requested->hskip_n;
    next.hskip_flags = requested->hskip_flags;
#endif
#if defined(PLATFORM_T20)
    /* IMP_Encoder_SetChnHSkip / SetChangeRef (src/hskip): the structure starts with
     * the next IDR (t20_hs_idr), black enhancement and ChangeRef with the next picture */
    next.same_scene_gops = requested->same_scene_gops;
    next.hskip_type = requested->hskip_type;
    next.hskip_m = requested->hskip_m;
    next.hskip_n = requested->hskip_n;
    next.hskip_flags = requested->hskip_flags;
    next.change_ref_off = requested->change_ref_off;
    /* IMP_Encoder_SetMbRC: a change restarts the OEM controller with or
     * without the macroblock QP table (the OEM re-runs
     * i264e_ratecontrol_init on a parameter change) */
    if (requested->mb_rc == HW_MBRC_ON || requested->mb_rc == HW_MBRC_OFF)
        next.mb_rc = requested->mb_rc;
    /* IMP_Encoder_SetChnRcTrigLevel: the OEM keeps the pair and takes it over with the next natural IDR
     * (i264e_idr_reconfig, t20_trig_idr): no restart and no IDR here */
    if (requested->rc_new_max_qp &&
        (requested->rc_trig_bits != encoder->params.rc_trig_bits ||
         requested->rc_new_max_qp != encoder->params.rc_new_max_qp)) {
        encoder->rc_trig_pend_bits = requested->rc_trig_bits;
        encoder->rc_new_max_pend = requested->rc_new_max_qp;
        encoder->rc_trig_pending = 1;
    } else if (requested->rc_new_max_qp) {
        encoder->rc_trig_pending = 0;
    }
    /* the application's range as given (a min QP of 0 is valid); a max QP
     * of 0 means "unchanged", as for the other fields */
    t20_range_changed = requested->max_qp &&
                        (requested->min_qp != encoder->t20rc_min_qp ||
                         requested->max_qp != encoder->t20rc_max_qp);
    if (t20_range_changed) {
        encoder->t20rc_min_qp = requested->min_qp;
        encoder->t20rc_max_qp = requested->max_qp;
    }
#endif
#endif
#if defined(PLATFORM_T30)
    if (requested->max_qp) {
        encoder->eprc30_min_qp = requested->min_qp;
        encoder->eprc30_max_qp = requested->max_qp;
    }
    /* IMP_Encoder_SetChnHSkip (src/hskip): the structure starts with the next IDR (t20_hs_idr) */
    next.same_scene_gops = requested->same_scene_gops;
    next.hskip_type = requested->hskip_type;
    next.hskip_m = requested->hskip_m;
    next.hskip_n = requested->hskip_n;
    next.hskip_flags = requested->hskip_flags;
#endif
    /* IMP_Encoder_SetSuperFrameCfg: new thresholds restart the controller (T21 / T23 / T30:
     * with the next IDR picture, i264e_super_rc_set only marks them) */
    if (requested->super_mode != HW_SUPERFRM_DEFAULT) {
        next.super_mode = requested->super_mode;
        next.super_i_bits = requested->super_i_bits;
        next.super_p_bits = requested->super_p_bits;
    }
    t30_normalize_params(&next, &encoder->params);
#if defined(HELIX_VENDOR_GOP)
    t30_gop_update(encoder, &next, helix_gop_cap(requested->gop_length),
                   requested->gop_requests);
#endif
#if defined(PLATFORM_T20)
    {
        /* the OEM applies the black enhancement flag and ChangeRef with the next picture
         * (i264e_reconfig), neither restarts the controller; a new skip header is taken at the next IDR */
        HWEncoderParams cmp = next;

        cmp.hskip_type = encoder->params.hskip_type;
        cmp.hskip_m = encoder->params.hskip_m;
        cmp.hskip_n = encoder->params.hskip_n;
        cmp.same_scene_gops = encoder->params.same_scene_gops;
        cmp.hskip_flags = encoder->params.hskip_flags;
        cmp.change_ref_off = encoder->params.change_ref_off;
        if (!memcmp(&cmp, &encoder->params, sizeof(cmp)) && !t20_range_changed) {
            encoder->params.hskip_type = next.hskip_type;
            encoder->params.hskip_m = next.hskip_m;
            encoder->params.hskip_n = next.hskip_n;
            encoder->params.same_scene_gops = next.same_scene_gops;
            encoder->params.hskip_flags = next.hskip_flags;
            encoder->params.change_ref_off = next.change_ref_off;
            t20_change_ref_apply(encoder);
            return 0;
        }
    }
#endif
#if defined(PLATFORM_T30)
    {
        /* T30 1.0.5: i264e_reconfig_hskip_set marks the six words (E+0x913b4 bit 0x200); i264e_idr_reconfig takes
         * them over with the next IDR picture (new skip header) and runs i264e_ratecontrol_init again there.
         * i264e_reconfig_black_enhance_set (bit 0x400 of E+0x913b8) is applied by i264e_reconfig with the next
         * picture, without a controller restart. */
        HWEncoderParams cmp = next;

        cmp.hskip_type = encoder->params.hskip_type;
        cmp.hskip_m = encoder->params.hskip_m;
        cmp.hskip_n = encoder->params.hskip_n;
        cmp.same_scene_gops = encoder->params.same_scene_gops;
        cmp.hskip_flags = encoder->params.hskip_flags;
        if (!memcmp(&cmp, &encoder->params, sizeof(cmp))) {
            int header = next.hskip_type != encoder->params.hskip_type ||
                         next.hskip_m != encoder->params.hskip_m ||
                         next.hskip_n != encoder->params.hskip_n ||
                         next.same_scene_gops != encoder->params.same_scene_gops ||
                         ((next.hskip_flags ^ encoder->params.hskip_flags) & ~HW_HSKIP_BLACK) != 0u;

            encoder->params.hskip_type = next.hskip_type;
            encoder->params.hskip_m = next.hskip_m;
            encoder->params.hskip_n = next.hskip_n;
            encoder->params.same_scene_gops = next.same_scene_gops;
            encoder->params.hskip_flags = next.hskip_flags;
            if (header && encoder->eprc30_on)
                encoder->eprc30_restart_pending = 1;
            return 0;
        }
    }
#endif
#if defined(HELIX_T21_HSKIP)
    {
        /* IMP_Encoder_SetChnHSkipBlackEnhance: i264e_reconfig applies the flag with the next picture, no restart */
        HWEncoderParams cmp = next;

        cmp.hskip_flags = (cmp.hskip_flags & ~HW_HSKIP_BLACK) | (encoder->params.hskip_flags & HW_HSKIP_BLACK);
        if (!memcmp(&cmp, &encoder->params, sizeof(cmp)) && cmp.hskip_flags != next.hskip_flags) {
            encoder->params.hskip_flags = next.hskip_flags;
            return 0;
        }
    }
#endif
    if (!memcmp(&next, &encoder->params, sizeof(next))
#if defined(PLATFORM_T20)
        && !t20_range_changed
#endif
       )
        return 0;

    frame_rate_changed = next.fps_num != encoder->params.fps_num ||
                         next.fps_den != encoder->params.fps_den;
    model_changed = frame_rate_changed ||
                    next.gop_length != encoder->params.gop_length ||
                    next.rc_mode != encoder->params.rc_mode ||
                    next.min_qp != encoder->params.min_qp ||
                    next.max_qp != encoder->params.max_qp;
    qp = encoder->rate_control_enabled
        ? openimp_t31_rate_controller_qp(&encoder->rate_control)
        : encoder->params.qp;
    if (qp < next.min_qp)
        qp = next.min_qp;
    if (qp > next.max_qp)
        qp = next.max_qp;

#if defined(PLATFORM_T30)
    /* the OEM re-runs i264e_ratecontrol_init on every rate-control change,
     * at the next IDR picture */
    if (encoder->eprc30_on)
        model_changed = 1;
#endif
#if defined(PLATFORM_T20)
    /* the OEM re-runs i264e_ratecontrol_init on every rate-control change */
    if (encoder->t20rc_on || encoder->t10rc_on || t20_rc_wanted(encoder) ||
        t10_rc_wanted(encoder) || t20_range_changed)
        model_changed = 1;
#endif
    if (next.bitrate != encoder->params.bitrate && !model_changed &&
        encoder->rate_control_enabled) {
        /* Retarget without discarding the scene model. */
        if (openimp_t31_rate_controller_set_bitrate(&encoder->rate_control,
                                                    next.bitrate) != 0)
            return -1;
        encoder->params = next;
#if defined(HELIX_T21_SYNTAX)
        helix_eprc_start(encoder);  /* OEM: i264e_ratecontrol_init again */
#endif
    } else {
        encoder->params = next;
        if (model_changed || !encoder->rate_control_enabled) {
#if defined(PLATFORM_T30)
            encoder->eprc30_defer = 1;
#endif
            t30_start_rate_control(encoder, qp);
#if defined(PLATFORM_T30)
            encoder->eprc30_defer = 0;
#endif
        }
#if defined(HELIX_T21_SYNTAX)
        else
            helix_eprc_start(encoder);
#endif
    }

    /* The SPS carries the level (frame rate and bitrate dependent) and, on
     * T21 and T23, VUI timing.  A changed SPS must start a new IDR. */
    level = t30_h264_level(next.width, next.height, next.fps_num,
                           next.fps_den, next.bitrate,
                           (uint32_t)encoder->sps.i_num_ref_frames);
    if (level != (uint32_t)encoder->sps.i_level_idc
#if defined(HELIX_T21_SYNTAX)
        || frame_rate_changed
#endif
       ) {
#if defined(HELIX_VENDOR_GOP)
        /* i264e_reconfig_fps_set latches the rate: the new SPS comes with
         * the next IDR (t30_idr_reconfig; after a rate change the glue
         * forces that IDR on the next picture, #367).  T20/T21: a level
         * change without a rate change keeps the immediate new SPS */
#if !defined(PLATFORM_T30)
        if (!frame_rate_changed || encoder->gop_legacy) {
            t30_init_parameter_sets(encoder);
            if (t30_generate_headers(encoder) != 0)
                return -1;
            encoder->force_idr = 1;
        } else
#endif
        encoder->sps_pending = 1;
#else
        t30_init_parameter_sets(encoder);
        if (t30_generate_headers(encoder) != 0)
            return -1;
        encoder->force_idr = 1;
#endif
    }
    LOG_CODEC("T30 Helix: params fps=%u/%u gop=%u rc=%u bitrate=%u qp=%u [%u,%u] rc_loop=%d",
              next.fps_num, next.fps_den, next.gop_length, next.rc_mode,
              next.bitrate, next.qp, next.min_qp, next.max_qp,
              encoder->rate_control_enabled);
    return 0;
}
#endif

void OpenIMP_T30_HelixDestroy(T30HelixEncoder *encoder)
{
    unsigned int i;
    if (!encoder)
        return;
    if (encoder->fd >= 0 && encoder->channel.clist) {
        /* never a VPU in vlist with CLOSE: that powers the VPU down */
        encoder->channel.vlist = 0;
        encoder->channel.workphase = T30_CHANNEL_CLOSE;
        (void)ioctl(encoder->fd, T30_CHANNEL_RELEASE, &encoder->channel);
    }
    /* the shared descriptor stays open, see t30_vpu_fd */
    for (i = 0; i < 2u; i++)
        t30_dma_release(&encoder->reference[i].dma);
#if defined(HELIX_HSKIP)
    t30_dma_release(&encoder->reference[2].dma);
#endif
    t30_dma_release(&encoder->temporary);
#if defined(PLATFORM_T23)
    if (encoder->shared_bs)
        t23_bs_detach(&encoder->emc);
#endif
#if defined(HELIX_T21_SYNTAX)
    helix_eprc_stop(encoder);
    free(encoder->eprc_slice);
#endif
    t30_dma_release(&encoder->emc);
    t30_dma_release(&encoder->descriptor);
    t30_dma_release(&encoder->grey);
#if defined(PLATFORM_T20)
    t20_rc_stop(encoder);
    free(encoder->cr_buf);
#endif
#if defined(PLATFORM_T30)
    t30_eprc_stop(encoder);
#endif
    free(encoder);
}
