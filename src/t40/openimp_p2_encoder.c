/* Standalone T40 public encoder lifecycle built on the recovered AL backend. */

#include <stddef.h>
#include <errno.h>
#include "../core/thread_name.h"
#include <fcntl.h>
#include <pthread.h>
#include <sys/prctl.h>
#include <stdarg.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <math.h>
#include <time.h>
#include <unistd.h>

/* The real T30 build (not T20/T21/T23, which define PLATFORM_T30 below). */
#if defined(PLATFORM_T30) && !defined(PLATFORM_T21) && !defined(PLATFORM_T20) && \
    !defined(PLATFORM_T23)
#define P2_T30_NATIVE 1
#endif
/* T21 and T30 expose the same legacy public encoder ABI and both use the
 * source-only Helix /dev/soc_vpu backend.  Keep that compatibility local to
 * the encoder translation unit: their ISP and FrameSource ioctls differ. */
#if defined(PLATFORM_T21)
#define PLATFORM_T30 1
#endif
/* Note for all "PLATFORM_T30" blocks below (and the T30 gap code at the end
 * of this file): because of the define above, PLATFORM_T30 is also set in the
 * T21 build, so these functions are compiled for T21 as well and are not
 * lost there.  Code that must differ uses PLATFORM_T21 explicitly. */

#include "openimp_profile.h"
#include <openimp/openimp_encoder_telemetry.h>
#include "imp_log_int.h"
#if defined(PLATFORM_T23)
#include "t23/openimp_t23_ivdc.h"
/* #1241: pictures coded per channel from IVDC frames (vendor enc_chn +0x78,
 * which gates the 3-frame start skip; T41 twin p2_t41_ivdc_pics) */
static uint64_t p2_t23_ivdc_pics[32];
#endif
#if defined(PLATFORM_T41)
#include "t40/openimp_t41_ivdc.h"
/* #1221: pictures coded per channel from IVDC frames (vendor enc_chn +0x78,
 * which gates the 3-frame skip before the first picture) */
static uint64_t p2_t41_ivdc_pics[32];
/* #1238: JPEG over IVDC on VPU1 (src/t30/helix_jpeg.c) */
extern int OpenIMP_HelixJpeg_Available(void);
extern int OpenIMP_HelixJpeg_AvailableNoWait(void);
#endif
#include "trace_control.h"
#include "openimp_mono_cond.h"
#include "p2_rc_readback.h"
#include "p2_denoise.h"
#if defined(PLATFORM_T21) && !defined(PLATFORM_T20)
/* vendor T21 libimp clears the denoise type in i264e_validate_parameters;
 * the T20/T10 3.12.0 libimp keeps it (the T20 build defines PLATFORM_T21 too) */
#define P2_DENOISE_HW_ACTIVE false
#else
#define P2_DENOISE_HW_ACTIVE true
#endif
#include "p2_hevc_policy.h"
#if defined(PLATFORM_T41) || defined(PLATFORM_T31) || defined(PLATFORM_T30)
#include "dma_alloc.h"
#include "t30/helix_roi.h"
#endif
#if defined(PLATFORM_T30) && !defined(PLATFORM_T23)
#include "hskip/hskip.h"
#endif
#if defined(PLATFORM_T23)
#include "t30/helix_roi.h"
#endif
#if defined(PLATFORM_T40)
#include "dma_alloc.h"
#endif
#if defined(PLATFORM_T20)
#include "demask/demask.h"
#endif
#if defined(PLATFORM_T23) || defined(PLATFORM_T30)
#include "t23/openimp_t23_persist.h"
#endif
#if defined(PLATFORM_T31)
/* The JPEG frame copy lives in rmem, so the AVPU JPEG core reads it by
 * physical address. */
#define P2_JPEG_RMEM_COPY 1
#endif
#if defined(PLATFORM_T31) || defined(PLATFORM_T23) || defined(PLATFORM_T30)
/* A hardware JPEG core (T31 AVPU JPEG, Helix JPGC) reads the capture frame
 * lent by the AVC channel instead of a copy. */
#define P2_JPEG_LEND 1
#include "t40/p2_frame_pin.h"
#include "t40/p2_fair_lock.h"
#endif
#if defined(PLATFORM_T23) || defined(PLATFORM_T30)
#define P2_FRM_USED 1           /* IMP_Encoder_SetChnFrmUsedMode, T10 - T30 */
#include "frm_used.h"
int VBMSpareBuffers(int chn) __attribute__((weak));     /* kernel_interface.c; host tests link without it */
#define P2_USED_AGAIN(used) ((used) == FRM_USED_AGAIN)  /* "frame" is the held one, not a new capture */
#else
#define P2_USED_AGAIN(used) 0
#endif

#include <imp/imp_common.h>
#include <imp/imp_encoder.h>
#include <imp/imp_system.h>

#if defined(PLATFORM_T20) || defined(PLATFORM_T23) || defined(PLATFORM_T21)
/* T10/T20/T21/T23: the capture worker wakes on the driver's frame event (select on
 * the frame channel); the encoder sleeps on the VBM ready event (#151). */
#include "kernel_interface.h"
#define P2_FRAME_WAIT_SLICE_US 20000u
#endif
#if defined(PLATFORM_T31)
#include "t40/t31_stream_layout.h"
#include "t40/t31_eval_info.h"
#include "t31/openimp_t31_osd.h"
#include "kernel_interface.h"

/* Longest single sleep while waiting for a capture frame: bounds how late
 * StopRecvPic is noticed when no frame comes (the frame itself wakes the
 * wait at once). */
#define P2_FRAME_WAIT_SLICE_US 20000u
#endif
#include "t40/p2_fps_mask.h"   /* #962: vendor keep mask, every SoC */
#include "core/openimp_cell.h" /* #2329 */
#include "t40/p2_fps_ratio.h"  /* frame rate -> FrameRate/ClkRatio */
#if defined(PLATFORM_T23)
#include "t23/t23_enc_rate.h"   /* #986: encoder rate = min(sensor, output) */
#endif
#if !defined(PLATFORM_T23) && (defined(PLATFORM_T30) || defined(PLATFORM_T21))
/* #1001: T10/T20/T21/T30 encoder rate = min(sensor, output); the GOP in
 * whole seconds follows in the codec glue (t30/t30_gop_glue.h) */
#define P2_T2X_ENC_RATE 1
#include "t30/t2x_enc_rate.h"
#endif
#if defined(PLATFORM_T40)
/* the next frame wait starts this long before the capture is due (#149) */
#define P2_T40_ARRIVAL_MARGIN_US 2000u
/* longest single frame wait: bounds how late StopRecvPic is noticed */
#define P2_T40_FRAME_WAIT_SLICE_MS 20u
#include "t40/p2_t40_pace.h"
extern int OpenIMP_T40_FrameSource_WaitFrame(int channel, void **frame,
                                             uint32_t wait_ms);
#endif
#if defined(PLATFORM_T23)
#include "t23/openimp_t23_osd.h"
#include "t23/openimp_t23_encoder.h"
#include "t23/t23_multisection.h"
#elif defined(PLATFORM_T41) || defined(PLATFORM_T40)
#include "t23/openimp_t23_osd.h"
#endif
#if defined(PLATFORM_T40) || defined(PLATFORM_T41)
#include "t40/t40_vendor_cmd.h"
#endif
#if defined(PLATFORM_T30)
/* T20/T21/T30 keep the T31 OSD state and blend PIC/COVER regions with the
 * same jz_ipu_v13 /dev/ipu request as the OEM T20 osd_update/ipu_osd. */
#include "t31/openimp_t31_osd.h"
#endif

/* Encoder groups, IMP_Encoder_CreateGroup bound per vendor libimp:
 *   slti a0,6   T20 3.12.0, T21 1.0.33, T23 1.1.0/1.1.2, T30 1.0.5,
 *               T31 1.1.6 (0x82668), T41 1.2.0/1.2.5/1.2.6 (1.2.6 0x3801c)
 *   slti a0,9   T23 1.3.0 (the headers raptor-hal builds T23 against)
 *   slti a0,13  T40 1.3.1 (0x68500)
 * T23 keeps OpenIMP's previous 8 (no narrowing below the vendor versions
 * the streamers use, no untested widening either); T40 has the 1.3.1
 * thirteen (#2294, review E1b-40). */
#if defined(PLATFORM_T40)
#define P2_MAX_GROUPS 13
#elif defined(PLATFORM_T23)
#define P2_MAX_GROUPS 8
#else
#define P2_MAX_GROUPS 6
#endif
/*
 * Encoder channels. The vendor count is per SoC and is visible twice in every
 * libimp.so: as the size of the local `g_EncChannel` array (divided by its
 * per-channel stride) and as the `slti` guard at the top of
 * IMP_Encoder_CreateChn.
 *
 *   T31 1.1.6   0x1b48 / 0x308 = 9   slti a0,9
 *   T31 1.1.1   0x15c0 / 0x2b8 = 8   slti a0,8
 *   T40 1.3.1   0x3538 / 0x418 = 13  slti a0,13 (0x69480)
 *   T40 1.0.2   0x1500 / 0x2a0 = 8   slti a0,8
 *   T41 1.2.6   0x2b40              slti a0,8 (0x39650)
 *   T41 1.0.1   0x20c0 / 0x418 = 8   slti a0,8
 *   T21 1.0.33  0x35d0 / 0x8f8 = 6   slti a0,6
 *   T23 1.1.0   0x38a0 / 0x970 = 6   slti a0,6
 *   T30 1.0.5   0x5070 / 0xd68 = 6   slti a0,6
 *
 * T31 1.1.6 - the build this tree audits - has nine, so the shared value of 8
 * rejected channel 8, which the vendor accepts (IMP_Encoder_CreateChn,
 * SetFisheyeEnableStatus, SetFrameRelease and SetbufshareChn all allow
 * encChn < 9). T21/T23/T30 having only six is not enforced here on purpose:
 * that would be a narrowing, and it is not verified on a device.
 */
#if defined(PLATFORM_T31)
#define P2_MAX_CHANNELS 9
#elif defined(PLATFORM_T40)
#define P2_MAX_CHANNELS 13              /* T40 1.3.1 (#2294) */
#else
#define P2_MAX_CHANNELS 8
#endif

#if defined(PLATFORM_T21)
/* The vendor T21 library has six encoder channels; Set/GetFisheyeEnableStatus and Set/GetH264TransCfg answer -1 above that
 * (OpenIMP keeps eight channels for the other calls). */
#define P2_T21_VENDOR_CHANNELS 6
#endif
/* T40/T41: hidden slots behind the public channels for the unbound
 * encoder (IMP_Encoder_YuvInit); the vendor creates a standalone codec there
 * as well, no public channel number is used up. */
#if defined(PLATFORM_T40) || defined(PLATFORM_T41)
#define P2_YUV_SLOTS 4
#else
#define P2_YUV_SLOTS 0
#endif
#define P2_ALL_CHANNELS (P2_MAX_CHANNELS + P2_YUV_SLOTS)
#define P2_MAX_BINDS 16
#define P2_MAX_PUBLIC_PACKS 16
/*
 * Stream buffers per channel unless the application calls
 * IMP_Encoder_SetMaxStreamCnt. T31: the stock IMP_Encoder_CreateChn uses 2
 * for H.264/H.265 and 1 for JPEG when MaxStreamCnt was not set (sub_83908
 * in libimp 1.1.6). P2 never uses more than two at once: PollingStream
 * starts no encode while the application holds a stream (raw_stream), and
 * Process returns only after the completion, so one buffer is held or
 * queued and one is free for the next picture; the second also keeps a
 * channel encoding when a GetStream timed out and left a completed stream
 * queued. JPEG keeps 2 as well: its stream FIFO has this depth and a
 * blocking queue of depth 1 could wait forever behind such a stale stream
 * (JPEG allocates no AVPU stream buffer, so this costs nothing). A larger
 * count only rotated through more 0.93 MB (1080p) rmem buffers and heap
 * snapshots without ever using them together.
 */
#if defined(PLATFORM_T31) || defined(PLATFORM_T40) || defined(PLATFORM_T41)
#define P2_DEFAULT_STREAM_COUNT 2
#else
#define P2_DEFAULT_STREAM_COUNT 4
#endif
/* #896 push model: T10/T20 (vendor 3.12.0) and, #1147, T21 (vendor 1.0.33
 * module_thread per group: Encoder-N encodes, PollingStream only waits).
 * The T10/T20 builds define PLATFORM_T21 too. */
#if defined(PLATFORM_T21)
#define P2_PUSH 1
#elif defined(PLATFORM_T41) || defined(PLATFORM_T40)
/* #1283: T41/T40 the same model (vendor T41 1.2.5 imp_encoder.c.o:
 * IMP_Encoder_PollingStream 0x8710 only waits, the encode runs in
 * on_encoder_group_data_update 0x3488 from the group's module_thread).
 * Their FrameSource has no capture worker that could kick the encode, so
 * each video channel's Encoder-N thread waits for the frame itself. */
#define P2_PUSH 1
#define P2_PUSH_SELF 1
#endif
#if defined(P2_PUSH)
#define P2_PUSH_RING_MAX 15  /* stream count limit 16, one held by the application */
static int p2_push_env_on(void);
#endif
#if defined(PLATFORM_T31)
#define P2_HOLD_MAX 15      /* MaxStreamCnt limit 16, one is raw_stream */
#endif
#define P2_PARAM_SIZE 0x794
/* T40 1.3.1 ends IMPEncoderStream after isVI and pads it to 28 bytes. T31
 * 1.1.6 includes the streamInfo/jpegInfo union, matching the compatibility
 * header. Write exactly the ABI selected for the target caller. */
#if defined(PLATFORM_T31) || defined(PLATFORM_T23) || defined(PLATFORM_T30)
#define P2_ENCODER_STREAM_ABI_SIZE sizeof(IMPEncoderStream)
#else
#define P2_ENCODER_STREAM_ABI_SIZE 28u
#endif

typedef enum {
    P2_CAPTURE_RELEASE_AFTER_SUBMIT,
    P2_CAPTURE_RELEASE_AFTER_COMPLETION,
} P2CaptureReleasePolicy;

static P2CaptureReleasePolicy p2_capture_release_policy(void)
{
#if defined(PLATFORM_T31) || defined(PLATFORM_T23) || defined(PLATFORM_T30)
    return P2_CAPTURE_RELEASE_AFTER_COMPLETION;
#elif defined(PLATFORM_T40) || defined(PLATFORM_T41)
    return P2_CAPTURE_RELEASE_AFTER_SUBMIT;
#else
#error "capture-buffer ownership must be established for this platform"
#endif
}

/* I2D output pitch by physical address (openimp_p1.c); weak: 0 without P1 */
extern uint32_t OpenIMP_FS_FramePitch(uint32_t physical) __attribute__((weak));

typedef struct {
    uint32_t phys_addr;
    uint32_t virt_addr;
    uint32_t length;
    uint64_t timestamp;
    uint32_t frame_type;
    uint32_t slice_type;
    uint32_t reserved[8];
} P2HWStream;

_Static_assert(offsetof(P2HWStream, timestamp) == 0x10,
               "hardware stream timestamp ABI mismatch");
_Static_assert(offsetof(P2HWStream, frame_type) == 0x18,
               "hardware stream frame type ABI mismatch");
_Static_assert(offsetof(P2HWStream, reserved) == 0x20,
               "hardware stream private metadata ABI mismatch");

/* JPEG channels share an encoder group with AVC in rvd.  The OEM graph fans
 * one FrameSource frame out to both consumers, whereas the recovered public
 * GetFrame API is a dequeue.  Give software JPEG its own copied frame so it
 * neither steals an AVC capture buffer nor reads one after AVC releases it. */
typedef struct {
    int32_t index;
    int32_t pool_index;
    uint32_t width;
    uint32_t height;
    uint32_t pixel_format;
    uint32_t size;
    uint32_t physical_address;
    uint32_t virtual_address;
#if defined(PLATFORM_T41)
    uint32_t direct_physical_address;
#endif
#if defined(PLATFORM_T41) || defined(PLATFORM_T40)
    void *pool;
#endif
    int64_t timestamp;
} P2SyntheticFrame;

#if defined(PLATFORM_T41)
_Static_assert(offsetof(P2SyntheticFrame, direct_physical_address) == 0x20,
               "T41 synthetic frame direct address ABI mismatch");
_Static_assert(offsetof(P2SyntheticFrame, pool) == 0x24,
               "T41 synthetic frame pool ABI mismatch");
_Static_assert(offsetof(P2SyntheticFrame, timestamp) == 0x28,
               "T41 synthetic frame timestamp ABI mismatch");
#elif defined(PLATFORM_T40)
/* vendor T40 1.3.1 IMPFrameInfo: pool at 0x20, timestamp at 0x28 (the frame
 * pointer the encoder gets from FrameSource is cast to this type, so the
 * timestamp read below must sit where the real frame has it) */
_Static_assert(offsetof(P2SyntheticFrame, pool) == 0x20,
               "T40 synthetic frame pool ABI mismatch");
_Static_assert(offsetof(P2SyntheticFrame, timestamp) == 0x28,
               "T40 synthetic frame timestamp ABI mismatch");
#else
_Static_assert(offsetof(P2SyntheticFrame, timestamp) == 0x20,
               "synthetic frame timestamp ABI mismatch");
#endif

typedef struct {
    int active;
    IMPCell source;
    IMPCell destination;
} P2Bind;

typedef struct {
    int created;
    int registered;
    int receiving;
    int group;
    int source_channel;
    int osd_group;                  /* OSD group bound between FS and ENC, -1 none */
    int codec_type;
    void *codec;
    void *raw_stream;
    void *codec_user;
    void *source_frame;
    /* GetStream handed raw_stream to the application (FlushStream leaves
     * it alone until ReleaseStream) */
    int raw_stream_out;
    P2SyntheticFrame synthetic_frame;
    uint8_t *jpeg_frame_buffer;
    size_t jpeg_frame_capacity;
    uint32_t jpeg_frame_phys;       /* rmem copy for the T31 hardware JPEG core */
    uint32_t jpeg_src_pitch;        /* line pitch of the frame copy (I2D output), 0 = width */
#if defined(P2_JPEG_LEND)
    void *jpeg_lent_frame;          /* capture frame lent by the AVC channel */
    int jpeg_lent_source;
#endif
    uint64_t jpeg_frame_generation;
    int jpeg_frame_requested;
    uint64_t ivdc_jpeg_frames;      /* T23: IVDC frames lent to this JPEG channel */
    int jpeg_fanout;                /* JPEG frames from a video channel's
                                     * fan-out (last decision) */
    int frame_readers;              /* video polls between the receiving
                                     * check and the fan-out (atomic) */
    uint64_t last_poll_us;          /* video: end of the last PollingStream
                                     * (atomic, p2_monotonic_us) */
    /* IMP_Encoder_GetFd: readable while a stream is ready (pipe), filled
     * by a pump thread that polls the channel as libimp's encoder thread
     * would; created on the first GetFd, gone with DestroyChn. */
    int evt_open;
    int evt_rd;
    int evt_wr;
    int evt_signaled;
    int evt_stopping;               /* p2_fd_stop joins the pump; GetFd waits */
    int evt_block;                  /* DestroyChn runs; GetFd waits */
    int pump_run;                   /* atomic */
    pthread_t pump;
    pthread_cond_t jpeg_frame_ready;
    /* Last finished JPEG (heap copy, under lock), delivered again when the
     * codec skips a picture: p2_jpeg_reuse_last() */
    uint8_t *jpeg_last;
    size_t jpeg_last_capacity;
    uint32_t jpeg_last_length;
    uint64_t jpeg_last_us;
    P2HWStream jpeg_reuse;          /* raw_stream of a reused picture */
    uint32_t jpeg_reused;           /* pictures stood in for */
    uint64_t jpeg_reuse_log_us;
    IMPEncoderCHNAttr attr;
#if defined(PLATFORM_T31) || defined(PLATFORM_T41) || defined(PLATFORM_T40)
    IMPEncoderRoiAttr roi_attr;     /* IMP_Encoder_SetChnRoiAttr */
#endif
    IMPEncoderPack packs[P2_MAX_PUBLIC_PACKS];
#if defined(PLATFORM_T41) || defined(PLATFORM_T40)
    uint32_t pack_n;            /* packs of the last stream GetStream handed out */
#endif
#if defined(PLATFORM_T23) || defined(PLATFORM_T30)  /* T10 - T30 (#2520) */
    uint32_t pack_n;
#endif
    uint32_t last_len;          /* its bytes (Query leftStreamBytes, #2503) */
#if defined(PLATFORM_T23)
    /* IMP_Encoder_SetMultiSectionMode 2 (t23/t23_multisection.h): window
     * bytes latched at CreateChn (0 = off), the section of ms_raw that
     * GetStream hands out next, and the seq of its picture. */
    uint32_t ms_section;
    uint32_t ms_index;
    uint32_t ms_count;
    uint32_t ms_seq;
    int64_t ms_ts;
    const void *ms_raw;
#endif
#if defined(PLATFORM_T31)
    uint8_t eval_info[36];          /* IMP_Encoder_GetChnEvalInfo record (under lock) */
#endif
    IMPEncoderJpegeQl jpeg_quality;
    uint32_t sequence;
    uint32_t stream_buf_size;
    int max_stream_count;
    int stream_count_set;           /* SetMaxStreamCnt was called (T41: else the vendor default) */
    /* IMP_Encoder_SetbufshareChn: channel whose stream buffers a JPEG
     * channel would share, -1 none (the vendor's default and its value
     * after DestroyChn).  Bookkeeping only, see the function. */
    int bufshare_chn;
#if !defined(PLATFORM_T40) && !defined(PLATFORM_T41)
    int pool_id;
#endif
    int entropy_mode;
    int entropy_mode_set;
    int resize_mode;
#if defined(PLATFORM_T23) || defined(PLATFORM_T30)
    IMPEncoderColor2GreyCfg color2grey;
    IMPEncoderROICfg roi[8];
    IMPEncoderAttrDenoise denoise;
    IMPEncoderSuperFrmCfg superframe;
#if defined(P2_FRM_USED)
    FrmUsedState used;          /* encode thread only; StopRecvPic after it */
    void *used_frame;           /* the held capture frame (REUSED) */
    int used_source;
    IMPFrameInfo used_info;     /* its description with the time of the picture */
    uint64_t used_seen_us;      /* when the last captured frame came */
    int used_nohold;            /* the capture stopped over a held frame: every frame is coded until the mode is off */
#endif
    IMPEncoderH264TransCfg h264_transform;
    IMPEncoderH265TransCfg h265_transform;
    IMPEncoderQpgMode qpg_mode;
    int macroblock_rate_control;
#if defined(PLATFORM_T30) && !defined(PLATFORM_T23)
    /* stored like the OEM T20/T21 channel record (see the block after
     * IMP_Encoder_GetChnHSkip) */
    IMPEncoderAttrFrmUsed frm_used;         /* T23: in openimp_t23_encoder.c */
    int fisheye;
    int change_ref;
#if defined(P2_T30_NATIVE)
    /* IMP_Encoder_SetChnCrop on an H.265 channel: the vendor T30 1.0.5 hands
     * x, y, w, h (pixels, no enable word) to i265e parameter 1 and reads them
     * back; kept here for the getter (the Radix encoder codes no crop) */
    uint32_t h265_crop[4];
    int h265_crop_set;
    /* IMP_Encoder_GetChnHSkip of the vendor T30 1.0.5 (0xb39c0, 4.7.2 build) reads
     * i264e/i265e get_param(9) = the run-time staging words (i264e E+0x91608..0x9161c,
     * i264e_reconfig_hskip_get), not the CreateChn attribute: zero after CreateChn,
     * the six words after SetChnHSkip, black word after SetChnHSkipBlackEnhance.
     * After CreateChn the words hold the attribute as i264e_validate_parameters
     * left it (p2_t30_hs_created): all zero outside SMART (T30X b63, CBR), in
     * SMART m/n by type, maxSameSceneCnt 0..100 (T30X b64: SMART type 0/2/6 ->
     * m 29 n 1 same 3 / m 1 n 2 / m 29 n 1 black 1, gop 30) */
    IMPEncoderAttrHSkip hs_staged;
#endif
#if defined(PLATFORM_T20)
    /* IMP_Encoder_SetChnDemask: the vendor's per-picture strategy and its
     * ISP sharpness word (src/demask), zero at CreateChn like the record */
    DemaskState demask;
    uint32_t demask_logs;
#endif
#endif
    /* rc attribute last set by SetChnAttrRcMode: the OEM read-back then
     * shows the run-time clamps (p2_rc_readback.h) */
    int rc_runtime;
#endif
#if defined(PLATFORM_T40)
    int fisheye;                    /* IMP_Encoder_Set/GetFisheyeEnableStatus */
#endif
#if defined(PLATFORM_T40) || defined(PLATFORM_T41)
    int release_num;                /* IMP_Encoder_SetFrameRelease */
    int release_den;
#endif
#if defined(PLATFORM_T40)
    IMPEncoderSeiAttr sei_attr;     /* IMP_Encoder_GetChnSeiAttr answer */
#endif
    uint64_t next_frame_due_us;
    uint64_t output_timestamp_us;
    /* IMP_Encoder_GetChnAveBitrate window, as the vendor keeps per channel */
    uint64_t ave_bytes;
    uint64_t ave_start_us;
    uint32_t ave_frames;
    int ave_valid;
    double ave_kbps;
#if defined(PLATFORM_T31)
    int t31_rate_reduced;           /* #2358: SetChnFrmRate stored the reduced rate */
#endif
    int in_poll;                    /* PollingStream calls in progress */
    int returning;                  /* E1b-05: streams going back to the codec without the lock */
    /* Live telemetry (IMP_Encoder_Query, OpenIMP_Encoder_GetTelemetry):
     * `encoding` is 1 from the moment a source frame is handed to the codec
     * until its stream is back (atomic, read without ch->lock). */
    int encoding;
    uint64_t enc_start_us;
    uint64_t tel_frames, tel_bytes, tel_idr, tel_enc_us_sum;
    uint32_t tel_enc_us_last, tel_enc_us_max, tel_last_len, tel_first_len;
    uint64_t tel_first_us, tel_last_us;
    int closing;                    /* teardown waits: refuse new polls */
    unsigned int stop_gen;          /* #2356: StopRecvPic count, ends PollingStream(chn, 0) */
    pthread_cond_t poll_idle;       /* signalled when in_poll drops to 0 */
#if defined(P2_PUSH)
    int push_rel_pending;           /* #934: frames queued for the release thread */
#endif
    pthread_mutex_t poll_serial;    /* one PollingStream encodes at a time */
    int yuv_claimed;                /* hidden slot held by IMP_Encoder_YuvInit */
    pthread_mutex_t lock;
#if defined(PLATFORM_T41) || defined(PLATFORM_T40)
    /* vendor: RC setters only store a pending value that the encoder
     * applies before the next picture; the read-back changes then.  While
     * rb_hold is set the getters return the values of before the call.
     * T40 (#455/#456): SetChnQpBounds and the GOP setters, and the GOP of
     * CreateChn, which the vendor glue changes at the first picture. */
    int rb_hold;
    IMPEncoderRcAttr rb_rc;
    IMPEncoderGopAttr rb_gop;
    /* vendor glue (#484/#485): restart the GOP before the next picture
     * (set by a GOP or rate change, as the vendor encoder_get_fps_mask
     * sets it after SetGopParam) and the channel's day/night picture
     * state of do_day_night_change (inStat.is_day, 0 at creation) */
    int gop_restart;
    int dn_is_day;
#endif
#if defined(PLATFORM_T31)
    /* vendor 1.1.6 channel +0x174 (IMP_Encoder_RequestIDR 0x960e0) and
     * inStat.is_day: the channel thread 0x8ece0 restarts the GOP before
     * the next picture (#1020) */
    int gop_restart;
    int dn_is_day;
#endif
#if defined(P2_PUSH)
    /* #896 push model (T10/T20, vendor libimp 3.12.0): the FrameSource
     * capture worker encodes a bound channel's picture right after its
     * DQBUF and gives the capture buffer back at once; finished streams wait
     * here for PollingStream/GetStream. */
    int push_on;
    pthread_cond_t push_cond;
    unsigned int push_head;
    unsigned int push_count;
    struct {
        void *stream;
        void *user;
        void *frame;
    } push_ring[P2_PUSH_RING_MAX];
    uint32_t push_full;
#if defined(P2_PUSH_SELF)
    unsigned int push_returning;    /* #1283: ReleaseStream gives it back */
#endif
#endif
#if defined(PLATFORM_T31)
    /* #942: streams the application took with GetStream and still holds
     * while raw_stream already is the next one (vendor 1.1.6: the encode
     * thread 0x8ece0 sem_trywait()s the CreateChn 0x936e0 semaphore of
     * MaxStreamCnt before each picture, ReleaseStream 0x8ebc0 posts it, so
     * PollingStream succeeds for MaxStreamCnt held streams; the vendor
     * GetStream then hands the oldest one out again and aborts on its second
     * release, OpenIMP hands out the next picture: OPENIMP_BEYOND_VENDOR.md
     * section 8).  packs is
     * where the application's stream->pack points (ch->packs or one of
     * hold_packs); cur_packs is that of raw_stream once handed out. */
    struct {
        void *raw;
        void *user;
        void *frame;
        IMPEncoderPack *packs;
    } held[P2_HOLD_MAX];
    unsigned int held_n;
    IMPEncoderPack *cur_packs;
    IMPEncoderPack *hold_packs;     /* (P2_HOLD_MAX) x P2_MAX_PUBLIC_PACKS, on demand */
#endif
} P2EncoderChannel;

#if defined(PLATFORM_T31)
static void p2_t31_check_au(const P2EncoderChannel *channel,
                            const P2HWStream *raw);

static uint32_t p2_fill_t31_packs(P2EncoderChannel *channel,
                                  const P2HWStream *raw, int64_t timestamp,
                                  int is_idr)
{
    const uint8_t *data = (const uint8_t *)(uintptr_t)raw->virt_addr;
    OpenIMPT31AnnexBNAL nals[P2_MAX_PUBLIC_PACKS];
    int count;
    int index;

    memset(channel->packs, 0, sizeof(channel->packs));
    /*
     * An AVPU AU (reserved[3] = its host header size, never 0) was already
     * checked by avpu_stream_buffer_effective_size() on these exact bytes:
     * the heap copy stream_public_copy[slot], length frame_size, and the
     * same IDR expectation (frame_type 0 <=> stream_is_idr).  The slot and
     * its copy stay owned until ReleaseStream, so nothing rewrites them in
     * between.  With OPENIMP_T31_AU_GATE on a failing AU never gets here;
     * with it off the codec has already logged it.  Repeating the scan
     * here can therefore never report anything new; keep it as a debug
     * cross-check (OPENIMP_DEBUG_TRACE) and for AUs the codec did not
     * check (software fallback, reserved[] zeroed).
     */
    if (channel->codec_type == IMP_ENC_TYPE_AVC &&
        (raw->reserved[3] == 0u || openimp_debug_trace_enabled()))
        p2_t31_check_au(channel, raw);
    count = channel->codec_type == IMP_ENC_TYPE_JPEG
        ? 0
        : channel->codec_type == IMP_ENC_TYPE_HEVC
            ? openimp_t31_hevc_annexb_nals(data, raw->length, nals,
                                           P2_MAX_PUBLIC_PACKS)
            : openimp_t31_annexb_nals(data, raw->length, nals,
                                      P2_MAX_PUBLIC_PACKS);
    if (count <= 0) {
        channel->packs[0].offset = 0;
        channel->packs[0].length = raw->length;
        channel->packs[0].timestamp = timestamp;
        channel->packs[0].frameEnd = true;
        /* JPEG: both types -1 in the vendor library (1.1.6 on a camera, #2495) */
        channel->packs[0].sliceType =
            channel->codec_type == IMP_ENC_TYPE_JPEG ? (IMPEncoderSliceType)-1
            : is_idr ? IMP_ENC_SLICE_I : IMP_ENC_SLICE_P;
        if (channel->codec_type == IMP_ENC_TYPE_HEVC)
            channel->packs[0].nalType.h265NalType = is_idr
                ? IMP_H265_NAL_SLICE_IDR_W_RADL : IMP_H265_NAL_SLICE_TRAIL_R;
        else
            channel->packs[0].nalType.h264NalType =
                channel->codec_type == IMP_ENC_TYPE_JPEG
                    ? (IMPEncoderH264NaluType)-1
                    : (is_idr ? IMP_H264_NAL_SLICE_IDR : IMP_H264_NAL_SLICE);
        return 1;
    }

    for (index = 0; index < count; index++) {
        channel->packs[index].offset = nals[index].offset;
        channel->packs[index].length = nals[index].length;
        channel->packs[index].timestamp = timestamp;
        /* -1 for the parameter sets as vendor 1.1.6 (#2495) */
        channel->packs[index].sliceType =
            (channel->codec_type == IMP_ENC_TYPE_HEVC
                ? nals[index].nal_type >= 32 : nals[index].nal_type > 5)
            ? (IMPEncoderSliceType)-1
            : is_idr ? IMP_ENC_SLICE_I : IMP_ENC_SLICE_P;
        if (channel->codec_type == IMP_ENC_TYPE_HEVC)
            channel->packs[index].nalType.h265NalType =
                (IMPEncoderH265NaluType)nals[index].nal_type;
        else
            channel->packs[index].nalType.h264NalType =
                (IMPEncoderH264NaluType)nals[index].nal_type;
    }
    channel->packs[count - 1].frameEnd = true;
    return (uint32_t)count;
}
#endif

static int p2_initialized;
static int p2_groups[P2_MAX_GROUPS];
#if defined(PLATFORM_T23) || defined(PLATFORM_T30) /* T30: T21, T20 and the real T30 */
/* IMP_Encoder_PadFrame (pad frames, see p2_pad_select) */
typedef struct {
    void *frame;
    void *priv;
    void (*release)(void *frame, void *priv);
} P2PadNode;
static void p2_pad_flush(int channel);
#endif
#if defined(PLATFORM_T31)
/* IMP_Encoder_DiscardInitialFrame: frames still to drop per group */
static int p2_discard_left[P2_MAX_GROUPS];
/* IMP_Encoder_GroupWhichChnRegisted: stock groups hold three channel
 * slots, a channel takes the first free one at RegisterChn */
#define P2_GROUP_SLOTS 3
static int p2_group_slot[P2_MAX_GROUPS][P2_GROUP_SLOTS] = {
    [0 ... P2_MAX_GROUPS - 1] = { -1, -1, -1 } };
static pthread_mutex_t p2_slot_lock = PTHREAD_MUTEX_INITIALIZER;

static void p2_group_slot_drop(int channel)
{
    int g, slot;

    pthread_mutex_lock(&p2_slot_lock);
    for (g = 0; g < P2_MAX_GROUPS; g++)
        for (slot = 0; slot < P2_GROUP_SLOTS; slot++)
            if (p2_group_slot[g][slot] == channel)
                p2_group_slot[g][slot] = -1;
    pthread_mutex_unlock(&p2_slot_lock);
}

/* one frame of the group's DiscardInitialFrame budget, if any is left.
 * Stock T31 1.1.5-zrt (on_encoder_group_data_update 0x774c0): the counter is
 * per group and is taken once per frame that reaches the group, before any
 * channel of the group sees it.  Here every group frame is pulled from the
 * one source queue by exactly one reader (a fan-out JPEG channel is fed from
 * the video channel's pulled frame), so taking the budget at the pull drops
 * the same n group frames; which channel pulls first does not matter. */
static int p2_discard_take(int group)
{
    int left;

    if (group < 0 || group >= P2_MAX_GROUPS)
        return 0;
    left = __atomic_load_n(&p2_discard_left[group], __ATOMIC_ACQUIRE);
    while (left > 0)
        if (__atomic_compare_exchange_n(&p2_discard_left[group], &left, left - 1,
                                        0, __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE))
            return 1;
    return 0;
}
#endif
static P2EncoderChannel p2_channels[P2_ALL_CHANNELS];
/* #962: vendor keep mask per channel (p2_fps_mask_poll) */
static P2FpsMask p2_fps_masks[P2_ALL_CHANNELS];
static unsigned int p2_fps_mask_kept[P2_ALL_CHANNELS];
#if defined(PLATFORM_T23)
/* #986: effective encoder rate / GOP per channel (vendor do_channel_process) */
static T23EncRate p2_t23_enc_rates[P2_ALL_CHANNELS];
#endif
static unsigned int p2_fps_mask_skips[P2_ALL_CHANNELS];
static P2Bind p2_binds[P2_MAX_BINDS];
static pthread_mutex_t p2_state_lock = PTHREAD_MUTEX_INITIALIZER;
#if defined(PLATFORM_T23) || defined(PLATFORM_T30)
/* #1064: FIFO hand-over between the channels (p2_fair_lock.h).
 * #1072: also T21/T20/T30 (Helix, PLATFORM_T30 covers them): the vendor
 * libimp T21 1.0.33 has no lock across encoder groups, its jobs queue in
 * the kernel soc_vpu RUN in arrival order; a plain mutex let a channel's
 * next frame barge in front of a channel that waited with its capture
 * buffer already taken. */
static P2FairLock p2_core_lock = P2_FAIR_LOCK_INITIALIZER;
#define p2_core_lock_take() p2_fair_lock(&p2_core_lock)
#define p2_core_lock_give() p2_fair_unlock(&p2_core_lock)
#else
static pthread_mutex_t p2_core_lock = PTHREAD_MUTEX_INITIALIZER;
#define p2_core_lock_take() pthread_mutex_lock(&p2_core_lock)
#define p2_core_lock_give() pthread_mutex_unlock(&p2_core_lock)
#endif
static uint64_t p2_monotonic_us(void);

/*
 * #1072 step 0: OPENIMP_P2_LOCKSTAT=1 logs per channel every 10 s: frames
 * taken from the FrameSource, pictures encoded, frames given back without
 * an encode, the wait for p2_core_lock and how long the poll held the
 * capture frame (taken -> given back or lent on).  Off by default; each
 * channel's counters are written by its own polling thread only.
 */
typedef struct {
    uint32_t got;
    uint32_t encoded;
    uint32_t unencoded;
    uint32_t lock_n;
    uint32_t lock_over40;
    uint32_t hold_over40;
    uint32_t hold_over80;
    uint64_t lock_sum_us;
    uint64_t lock_max_us;
    uint64_t hold_sum_us;
    uint64_t hold_max_us;
    uint64_t next_log_us;
    /* #1147: Process..GetStream time of IDR (frame_type 0) and P pictures */
    uint32_t enc_n[2];
    uint64_t enc_sum_us[2];
    uint64_t enc_max_us[2];
    /* #1147b: p2_core_lock held time, split into before Process, Process
     * and after Process (GetStream, stream queue, frame release) */
    uint64_t t_locked, t_proc0, t_proc1;
    uint32_t held_n, held_over40;
    uint64_t held_max_us, pre_max_us, proc_max_us, post_max_us;
    /* kick_us / kick_idle_us hold the LOW 32 bits of p2_monotonic_us():
     * written by the kicking thread, read by another one; a 64-bit access
     * can tear on MIPS32, a 32-bit one cannot.  Deltas are taken modulo
     * 2^32 (valid up to ~35 min, LOCKSTAT waits are ms; 0 = unset). */
    uint32_t kick_us;
    uint64_t wake_max_us;              /* push: kick -> frame taken */
    uint32_t wake_over20;
    uint64_t chl_max_us, gs_max_us;    /* ch->lock wait at the ring insert; Process end -> there */
    uint32_t chl_over10;
    uint64_t get_max_us, get_retry_max; /* Process end -> GetStream got it */
    /* #1147 step 2: the push wake split into its parts.  kick_idle: the
     * kick found the thread asleep in its cond wait (else it was still busy
     * with the previous picture: busy_n); woke_us: the cond wait returned. */
    uint32_t kick_idle_us;
    uint64_t woke_us;
    uint64_t wk_sched_max_us, wk_busy_max_us, wk_lock_max_us, wk_pace_max_us;
    uint64_t wk_sched_sum_us;
    uint32_t wk_sched_n, wk_sched_over20, wk_busy_n, wk_busy_over20;
    uint32_t wk_lock_over10, wk_pace_n, wk_pace_over10;
} P2LockStat;
static P2LockStat p2_lockstat[P2_ALL_CHANNELS];

static int p2_lockstat_on(void)
{
    static int on = -1;

    if (on < 0) {
        const char *env = getenv("OPENIMP_P2_LOCKSTAT");

        on = env && env[0] == '1';
    }
    return on;
}

/* #1147: a push poll waited this long for ch->lock before its frame */
static void p2_lockstat_wk_lock(int channel, uint64_t wait_us)
{
    P2LockStat *s = &p2_lockstat[channel];

    if (wait_us > s->wk_lock_max_us)
        s->wk_lock_max_us = wait_us;
    s->wk_lock_over10 += wait_us > 10000u;
}

/* p2_core_lock_take() with the wait counted */
static void p2_core_lock_take_stat(int channel)
{
    P2LockStat *s;
    uint64_t t0;
    uint64_t wait_us;

    if (!p2_lockstat_on()) {
        p2_core_lock_take();
        return;
    }
    t0 = p2_monotonic_us();
    p2_core_lock_take();
    wait_us = p2_monotonic_us() - t0;
    s = &p2_lockstat[channel];
    s->lock_n++;
    s->lock_sum_us += wait_us;
    if (wait_us > s->lock_max_us)
        s->lock_max_us = wait_us;
    if (wait_us > 40000u)
        s->lock_over40++;
    s->t_locked = p2_monotonic_us();
    s->t_proc0 = s->t_proc1 = 0;
}

/* #1147b: the lock is given back: count how long it was held and where */
static void p2_lockstat_given(int channel)
{
    P2LockStat *s = &p2_lockstat[channel];
    uint64_t now = p2_monotonic_us(), held;

    if (!s->t_locked)
        return;
    held = now - s->t_locked;
    s->held_n++;
    if (held > s->held_max_us)
        s->held_max_us = held;
    if (held > 40000u)
        s->held_over40++;
    if (s->t_proc0 && s->t_proc1) {
        if (s->t_proc0 - s->t_locked > s->pre_max_us)
            s->pre_max_us = s->t_proc0 - s->t_locked;
        if (s->t_proc1 - s->t_proc0 > s->proc_max_us)
            s->proc_max_us = s->t_proc1 - s->t_proc0;
        if (now - s->t_proc1 > s->post_max_us)
            s->post_max_us = now - s->t_proc1;
    }
    s->t_locked = 0;
}

static void p2_lockstat_done(int channel, uint64_t got_us, int encoded)
{
    P2LockStat *s = &p2_lockstat[channel];
    uint64_t now = p2_monotonic_us();

    if (got_us) {
        uint64_t hold = now > got_us ? now - got_us : 0u;

        s->got++;
        if (encoded)
            s->encoded++;
        else
            s->unencoded++;
        s->hold_sum_us += hold;
        if (hold > s->hold_max_us)
            s->hold_max_us = hold;
        if (hold > 40000u)
            s->hold_over40++;
        if (hold > 80000u)
            s->hold_over80++;
    }
    if (!s->next_log_us)
        s->next_log_us = now + 10000000u;
    if (now < s->next_log_us)
        return;
    s->next_log_us = now + 10000000u;
    IMP_LOG(LOG_NOTICE, "Encoder",
            "lockstat ch %d: got %u enc %u unenc %u lock n %u avg %llu "
            "max %llu >40ms %u hold avg %llu max %llu >40ms %u >80ms %u "
            "enc I n %u avg %llu max %llu P n %u avg %llu max %llu",
            channel, s->got, s->encoded, s->unencoded, s->lock_n,
            (unsigned long long)(s->lock_n ? s->lock_sum_us / s->lock_n : 0u),
            (unsigned long long)s->lock_max_us, s->lock_over40,
            (unsigned long long)(s->got ? s->hold_sum_us / s->got : 0u),
            (unsigned long long)s->hold_max_us, s->hold_over40,
            s->hold_over80,
            s->enc_n[0], (unsigned long long)(s->enc_n[0] ? s->enc_sum_us[0] / s->enc_n[0] : 0u),
            (unsigned long long)s->enc_max_us[0],
            s->enc_n[1], (unsigned long long)(s->enc_n[1] ? s->enc_sum_us[1] / s->enc_n[1] : 0u),
            (unsigned long long)s->enc_max_us[1]);
    IMP_LOG(LOG_NOTICE, "Encoder", "lockheld ch %d: n %u max %llu >40ms %u pre %llu proc %llu post %llu wake %llu/%u chl %llu/%u gs %llu get %llu/%llu",
            channel, s->held_n, (unsigned long long)s->held_max_us, s->held_over40,
            (unsigned long long)s->pre_max_us,
            (unsigned long long)s->proc_max_us,
            (unsigned long long)s->post_max_us,
            (unsigned long long)s->wake_max_us, s->wake_over20,
            (unsigned long long)s->chl_max_us, s->chl_over10,
            (unsigned long long)s->gs_max_us,
            (unsigned long long)s->get_max_us,
            (unsigned long long)s->get_retry_max);
    if (s->wk_sched_n || s->wk_busy_n)
        IMP_LOG(LOG_NOTICE, "Encoder", "pushwake ch %d: sched n %u avg %llu max %llu >20ms %u busy n %u max %llu >20ms %u lock max %llu >10ms %u pace n %u max %llu >10ms %u",
                channel, s->wk_sched_n,
                (unsigned long long)(s->wk_sched_n ? s->wk_sched_sum_us / s->wk_sched_n : 0u),
                (unsigned long long)s->wk_sched_max_us, s->wk_sched_over20,
                s->wk_busy_n, (unsigned long long)s->wk_busy_max_us,
                s->wk_busy_over20,
                (unsigned long long)s->wk_lock_max_us, s->wk_lock_over10,
                s->wk_pace_n, (unsigned long long)s->wk_pace_max_us,
                s->wk_pace_over10);
}

#if defined(PLATFORM_T30) && !defined(PLATFORM_T23)
extern int OpenIMP_HelixJpeg_AvailableNoWait(void); /* t30/helix_jpeg.h */
/* #1072: a hardware (Helix) JPEG job takes p2_core_lock like the video
 * jobs; the software encoder (OPENIMP_SW_JPEG builds) does not.
 * OPENIMP_P2_JPEG_IN_ORDER=0 restores the old order (A/B). */
static int p2_helix_jpeg_in_order(void)
{
    static int forced_off = -1;
    static int available;
    static uint64_t checked_us;
    uint64_t now;

    if (forced_off < 0) {
        const char *env = getenv("OPENIMP_P2_JPEG_IN_ORDER");

        forced_off = env && env[0] == '0';
    }
    if (forced_off)
        return 0;
    /* asked once per video picture under p2_core_lock: re-read the Helix
     * state once a second only, without waiting for a JPEG job (#1276) */
    now = p2_monotonic_us();
    if (!checked_us || now - checked_us > 1000000u) {
        available = OpenIMP_HelixJpeg_AvailableNoWait();
        checked_us = now;
    }
    return available;
}
#endif

#if defined(PLATFORM_T31)
/*
 * A published H.264 access unit is checked the way a decoder splits it
 * (any 00 00 01 starts a NAL).  An emulated start code or a second slice in
 * one AU makes ffmpeg start a second picture inside one packet ("number of
 * reference frames (0+2) exceeds max"), so report the exact layout: which
 * NALs, where the first unexpected one starts relative to the host header,
 * and the codec's slot/header/payload bookkeeping for this AU.  At most
 * P2_AU_CHECK_LOGS reports per minute; the rest are only counted.
 * Only runs for AUs the codec did not already check (see p2_fill_t31_packs)
 * or with OPENIMP_DEBUG_TRACE as a codec-to-GetStream cross-check.
 */
#define P2_AU_CHECK_LOGS 4u
#define P2_AU_CHECK_WINDOW_US 60000000ull

static pthread_mutex_t p2_au_check_lock = PTHREAD_MUTEX_INITIALIZER;
static uint64_t p2_au_check_window_us;
static uint32_t p2_au_check_logged;
static uint32_t p2_au_check_suppressed;
static uint32_t p2_au_check_total;

static void p2_t31_check_au(const P2EncoderChannel *channel,
                            const P2HWStream *raw)
{
    const uint8_t *data = (const uint8_t *)(uintptr_t)raw->virt_addr;
    OpenIMPT31AvcAuCheck au;
    char summary[320];
    uint32_t suppressed;
    uint32_t total;
    uint32_t header = raw->reserved[3];
    uint64_t now;
    int log_it;

    if (!data || !raw->length)
        return;
#if defined(PLATFORM_T40)
    /* T40: SetChnSeiAttr may put an SEI in front of the slice */
    if (!openimp_t31_au_check_sei(data, raw->length,
                                  raw->frame_type == 0u, &au, 0))
        return;
#else
    if (!openimp_t31_avc_au_check(data, raw->length,
                                  raw->frame_type == 0u, &au))
        return;
#endif

    now = p2_monotonic_us();
    pthread_mutex_lock(&p2_au_check_lock);
    total = ++p2_au_check_total;
    if (!p2_au_check_window_us ||
        now - p2_au_check_window_us >= P2_AU_CHECK_WINDOW_US) {
        p2_au_check_window_us = now;
        p2_au_check_logged = 0u;
    }
    log_it = p2_au_check_logged < P2_AU_CHECK_LOGS;
    if (log_it) {
        p2_au_check_logged++;
        suppressed = p2_au_check_suppressed;
        p2_au_check_suppressed = 0u;
    } else {
        p2_au_check_suppressed++;
        suppressed = 0u;
    }
    pthread_mutex_unlock(&p2_au_check_lock);
    if (!log_it)
        return;

    openimp_t31_avc_au_describe(data, raw->length, &au, summary,
                                sizeof(summary));
    IMP_LOG_WARN("Encoder",
                 "AVC AU check ch=%d expect=%s %s bad-hdr=%d slot=%u hdr=%u payload_off=0x%x payload=%u ebsp+%u frame=%u total=%u suppressed=%u",
                 (int)(channel - p2_channels),
                 raw->frame_type == 0u ? "IDR" : "P", summary,
                 au.first_bad_offset == UINT32_MAX
                     ? 0 : (int)au.first_bad_offset - (int)header,
                 raw->reserved[2], header, raw->reserved[4],
                 raw->reserved[5], raw->reserved[6], raw->reserved[7],
                 total, suppressed);
}
#endif

#if defined(PLATFORM_T31)
/* With hardware JPEG (the default, OPENIMP_T31_HW_JPEG=0 turns it off) the
 * JPEG copy goes straight into rmem, so the hardware JPEG core reads it by
 * physical address instead of the codec copying the frame a second time.
 * OPENIMP_T31_HW_JPEG_SRC_COHERENT=1 keeps the codec's own coherent source
 * buffer (cache-flush debugging). */
static int p2_jpeg_copy_in_rmem(void)
{
    static int enabled = -1;

    if (enabled < 0) {
        const char *hw = getenv("OPENIMP_T31_HW_JPEG");
        const char *coherent = getenv("OPENIMP_T31_HW_JPEG_SRC_COHERENT");

        /* Same rule as t31_hwjpeg_requested(): on unless exactly "0". */
        enabled = !(hw && hw[0] == '0' && hw[1] == '\0') &&
                  !(coherent && coherent[0] == '1');
    }
    return enabled;
}
#endif

extern int IMP_FrameSource_ReleaseFrame(int channel, void *frame);

#if defined(P2_JPEG_LEND)
/*
 * Hardware JPEG reads the capture frame itself. The AVC channel that
 * dequeued it lends it to each JPEG channel that asked for a frame instead
 * of copying 3.1 MB into rmem (and writing that back) under p2_core_lock;
 * the frame goes back to the FrameSource when the AVC picture and every
 * JPEG job reading it are done (p2_frame_pin.h). The frame is not queued to
 * the ISP meanwhile, so nothing can rewrite it; the AVPU and JPEG jobs
 * only read it and are serialised on the single core by the codec.
 * Only while the hardware JPEG path is usable: a software JPEG encode would
 * hold a capture buffer for a long time. OPENIMP_T31_HW_JPEG_SRC_COPY=1
 * keeps the copy (A/B).
 */
#if defined(PLATFORM_T31)
extern int OpenIMP_T31_HwJpegActive(void);
#define P2_JPEG_SRC_COPY_ENV "OPENIMP_T31_HW_JPEG_SRC_COPY"
#else
/* Helix (src/t30/helix_jpeg.c): lent frames are read in place by the VPU,
 * so a JPEG channel costs no rmem for a frame copy.  The software encoder
 * (OPENIMP_SW_JPEG=1 builds) gets a heap copy instead.
 * OPENIMP_HELIX_JPEG_SRC_COPY=1 keeps the copy (A/B). */
extern int OpenIMP_HelixJpeg_Available(void); /* t30/helix_jpeg.h */
extern int OpenIMP_HelixJpeg_AvailableNoWait(void);
#if defined(PLATFORM_T20)
extern int OpenIMP_HelixJpeg_OneJobNext(uint32_t width, uint32_t height);
extern int OpenIMP_HelixJpeg_CopyFits(uint32_t width, uint32_t height);
#endif
#define P2_JPEG_SRC_COPY_ENV "OPENIMP_HELIX_JPEG_SRC_COPY"
#endif

static P2FramePinTable p2_frame_pins = P2_FRAME_PIN_TABLE_INITIALIZER;

static int p2_jpeg_src_copy_forced(void)
{
    static int forced = -1;

    if (forced < 0) {
        const char *value = getenv(P2_JPEG_SRC_COPY_ENV);

        forced = value && value[0] == '1';
        if (forced)
            IMP_LOG_INFO("Encoder", "JPEG: source frames are copied (%s=1)",
                         P2_JPEG_SRC_COPY_ENV);
    }
    return forced;
}

#if defined(PLATFORM_T20)
/* #954 (replaces the #939 copy default): T10/T20 lend the capture frame
 * when the Helix JPEG picture runs as one VPU job like the stock library
 * (about 5 ms, frame back after about 25 ms as the vendor's); when it will
 * run in the worst-case stripes (first picture of a size, a large last
 * picture) the frame is copied, as a lent frame would stay held for the
 * whole striped encode (about 90 ms; with the two capture buffers of the
 * T10 the ISP then drops frames, #939).  Without rmem for the copy it is
 * lent all the same (#2566: no picture otherwise).  OPENIMP_HELIX_JPEG_SRC_COPY=0
 * always lends, =1 always copies. */
static int p2_jpeg_lend_size_ok(uint32_t width, uint32_t height)
{
    static int always = -1;

    if (always < 0) {
        const char *value = getenv(P2_JPEG_SRC_COPY_ENV);

        always = value && value[0] == '0';
    }
    return always || OpenIMP_HelixJpeg_OneJobNext(width, height) ||
           !OpenIMP_HelixJpeg_CopyFits(width, height);
}
#endif

/* Lend capture frames only while they go to a hardware JPEG core: a
 * software encode would hold a capture buffer for a long time. */
static int p2_jpeg_lend_wanted(uint32_t width, uint32_t height)
{
#if defined(PLATFORM_T31)
    (void)width;
    (void)height;
    return p2_jpeg_copy_in_rmem() && !p2_jpeg_src_copy_forced() &&
           OpenIMP_T31_HwJpegActive();
#elif defined(PLATFORM_T20)
    /* per video frame: never wait for a running JPEG job (#1276) */
    return !p2_jpeg_src_copy_forced() && OpenIMP_HelixJpeg_AvailableNoWait() &&
           p2_jpeg_lend_size_ok(width, height);
#else
    (void)width;
    (void)height;
    return !p2_jpeg_src_copy_forced() && OpenIMP_HelixJpeg_AvailableNoWait();
#endif
}

static int p2_fs_release(int channel, void *frame)
{
    return IMP_FrameSource_ReleaseFrame(channel, frame);
}

/* Every capture-frame release of the encoder goes through here. */
static int p2_release_source_frame(int channel, void *frame)
{
    return p2_frame_pin_put(&p2_frame_pins, channel, frame, p2_fs_release);
}

/* The JPEG channel is done with a lent frame (or will not use it). */
static void p2_jpeg_return_lent_frame(P2EncoderChannel *jpeg)
{
    void *frame;
    int source;

    pthread_mutex_lock(&jpeg->lock);
    frame = jpeg->jpeg_lent_frame;
    source = jpeg->jpeg_lent_source;
    jpeg->jpeg_lent_frame = NULL;
    pthread_mutex_unlock(&jpeg->lock);
    if (frame)
        (void)p2_release_source_frame(source, frame);
}

#if defined(P2_FRM_USED)
static void p2_used_attr(P2EncoderChannel *ch, int channel, IMPEncoderAttrFrmUsed *attr)
{
#if defined(PLATFORM_T23)
    (void)ch;
    memset(attr, 0, sizeof(*attr));
    if (openimp_t23_enc_frm_used)
        openimp_t23_enc_frm_used(channel, attr, 0);
#else
    (void)channel;
    pthread_mutex_lock(&ch->lock);
    *attr = ch->frm_used;
    pthread_mutex_unlock(&ch->lock);
#endif
}

/* the held frame goes back to the FrameSource */
static void p2_used_drop(P2EncoderChannel *ch)
{
    void *frame = __atomic_exchange_n(&ch->used_frame, NULL, __ATOMIC_ACQ_REL);

    if (frame)
        (void)p2_release_source_frame(ch->used_source, frame);
}

static void p2_used_reset(P2EncoderChannel *ch)
{
    ch->used.left = 0;
    p2_used_drop(ch);
}

/* No frame for this long while one is held: the DMA bank ring of the T10 / T20 / T30 ISP stands at the bank of the held
 * buffer (the driver refills the other banks only), and it would stand there for good.  The buffer goes back. */
#define P2_USED_STALL_US 500000u
static void p2_used_watch(P2EncoderChannel *ch, int channel)
{
    if (!__atomic_load_n(&ch->used_frame, __ATOMIC_ACQUIRE) ||
        p2_monotonic_us() - ch->used_seen_us < P2_USED_STALL_US)
        return;
    ch->used_nohold = 1;
    p2_used_reset(ch);
    IMP_LOG_WARN("Encoder", "ch %d: no frame for %u ms while SetChnFrmUsedMode holds one: REUSED off, every frame is "
                 "coded", channel, P2_USED_STALL_US / 1000u);
}

/* a JPEG channel waits for a frame of this source */
static int p2_used_jpeg_waits(int source)
{
    int i, waits = 0;

    for (i = 0; i < P2_MAX_CHANNELS && !waits; i++) {
        P2EncoderChannel *jpeg = &p2_channels[i];

        pthread_mutex_lock(&jpeg->lock);
        waits = jpeg->created && jpeg->registered && jpeg->receiving && jpeg->codec_type == IMP_ENC_TYPE_JPEG &&
                jpeg->source_channel == source && jpeg->jpeg_frame_requested;
        pthread_mutex_unlock(&jpeg->lock);
    }
    return waits;
}

/* Hold the frame for the group.  The ISP needs two buffers besides the held ones or capture stops (#2746; stock holds
 * one whatever the pool has), so a small pool gets a picture of each frame instead. */
static int p2_used_hold(P2EncoderChannel *ch, void *frame)
{
    static pthread_mutex_t hold_lock = PTHREAD_MUTEX_INITIALIZER;
    int i, others = 0, ret = -1;

    pthread_mutex_lock(&hold_lock);
    for (i = 0; i < P2_MAX_CHANNELS; i++) {
        P2EncoderChannel *o = &p2_channels[i];
        void *held = __atomic_load_n(&o->used_frame, __ATOMIC_ACQUIRE);

        if (o != ch && held && held != frame && o->used_source == ch->source_channel)
            others++;
    }
    if (others < (VBMSpareBuffers ? VBMSpareBuffers(ch->source_channel) : 1) &&
        p2_frame_pin_lend(&p2_frame_pins, ch->source_channel, frame) == 0) {
        ch->used_source = ch->source_channel;
        memcpy(&ch->used_info, frame, sizeof(ch->used_info));
        __atomic_store_n(&ch->used_frame, frame, __ATOMIC_RELEASE);
        ret = 0;
    }
    pthread_mutex_unlock(&hold_lock);
    return ret;
}

/* Frame "*frame" of the video channel: a FRM_USED_* answer; with KEEP it is held.  With AGAIN it is back at the
 * FrameSource already, as in stock (T20 3.12.0 0x420b0: only the held buffer stays locked), "*frame" is the held one
 * and used_info the picture to code: a second buffer kept during the picture stopped the capture of the T20 (#2746).
 * The stock pictures of a group all carry the time of the held frame; here each has the time of the frame it stands
 * for, so the time stamps of the stream keep rising. */
static int p2_used_pick(P2EncoderChannel *ch, int channel, void **frame)
{
    IMPEncoderAttrFrmUsed attr;
    void *captured = *frame;
    int pick;

    p2_used_attr(ch, channel, &attr);
    if (!attr.enable)
        ch->used_nohold = 0;
    pick = frm_used_pick(&ch->used, attr.enable, (uint32_t)attr.frmUsedMode, attr.frmUsedTimes);
    if (pick == FRM_USED_AGAIN && (!ch->used_frame || p2_used_jpeg_waits(ch->source_channel))) {
        /* nothing held, or a snapshot needs this frame: it starts a new group */
        ch->used.left = 0;
        pick = frm_used_pick(&ch->used, attr.enable, (uint32_t)attr.frmUsedMode, attr.frmUsedTimes);
    }
    if (pick == FRM_USED_CODE || pick == FRM_USED_KEEP)
        p2_used_drop(ch);
#if defined(PLATFORM_T23)
    if (OpenIMP_T23_IvdcFrame(captured))    /* no picture in memory to code again */
        return pick == FRM_USED_SKIP ? pick : FRM_USED_CODE;
#endif
    if (pick == FRM_USED_KEEP && (ch->used_nohold || p2_used_hold(ch, captured) != 0))
        return FRM_USED_CODE;
    if (pick == FRM_USED_AGAIN) {
        /* the slot of the held frame is live: this only counts one more user */
        if (p2_frame_pin_lend(&p2_frame_pins, ch->used_source, ch->used_frame) != 0)
            return FRM_USED_CODE;
        memcpy(&ch->used_info.timeStamp, (const uint8_t *)captured + offsetof(IMPFrameInfo, timeStamp),
               sizeof(ch->used_info.timeStamp));
        *frame = ch->used_frame;
        (void)p2_release_source_frame(ch->source_channel, captured);
    }
    return pick;
}
#endif
#else
static int p2_release_source_frame(int channel, void *frame)
{
    return IMP_FrameSource_ReleaseFrame(channel, frame);
}
#endif

static void p2_free_jpeg_frame_buffer(P2EncoderChannel *ch)
{
#if defined(P2_JPEG_RMEM_COPY)
    if (ch->jpeg_frame_phys)
        DMA_FreePhys(ch->jpeg_frame_phys);
    else
#endif
        free(ch->jpeg_frame_buffer);
    ch->jpeg_frame_buffer = NULL;
    ch->jpeg_frame_capacity = 0;
    ch->jpeg_frame_phys = 0;
}

/*
 * A JPEG channel that holds a recent picture lets the codec skip one that
 * would wait for the busy core (AVPU on T31, the shared Helix bitstream
 * buffer on T21) or for rmem (Helix), and delivers that picture again: a
 * snapshot or MJPEG client gets a valid JPEG at once instead of queueing
 * behind the video channels or the slow software encoder.  Older pictures
 * do not qualify; those channels encode as before.
 */
#define P2_JPEG_REUSE_MAX_AGE_US 5000000ull
#define P2_JPEG_REUSE_LOG_US     10000000ull
static char p2_jpeg_reuse_tag;
#define P2_JPEG_REUSE_USER ((void *)&p2_jpeg_reuse_tag)

/* Under ch->lock. */
static int p2_jpeg_reuse_fresh(const P2EncoderChannel *ch, uint64_t now_us)
{
    return ch->jpeg_last_length &&
           now_us - ch->jpeg_last_us <= P2_JPEG_REUSE_MAX_AGE_US;
}

/* Under ch->lock, with a finished JPEG about to be handed out. */
static void p2_jpeg_keep_last(P2EncoderChannel *ch, const P2HWStream *raw)
{
    if (!raw || !raw->virt_addr || !raw->length)
        return;
    if (ch->jpeg_last_capacity < raw->length) {
        size_t capacity = (size_t)raw->length + raw->length / 4u;
        uint8_t *grown = (uint8_t *)realloc(ch->jpeg_last, capacity);

        if (!grown) {
            ch->jpeg_last_length = 0;
            return;
        }
        ch->jpeg_last = grown;
        ch->jpeg_last_capacity = capacity;
    }
    memcpy(ch->jpeg_last, (const void *)(uintptr_t)raw->virt_addr,
           raw->length);
    ch->jpeg_last_length = raw->length;
    ch->jpeg_last_us = p2_monotonic_us();
}

/* Under ch->lock, the codec having skipped a picture: hands the last one
 * out as this poll's stream (ReleaseStream knows it by its codec_user). */
static int p2_jpeg_reuse_last(P2EncoderChannel *ch, uint64_t timestamp)
{
    uint64_t now_us = p2_monotonic_us();

    if (ch->raw_stream || !p2_jpeg_reuse_fresh(ch, now_us))
        return -1;
    memset(&ch->jpeg_reuse, 0, sizeof(ch->jpeg_reuse));
    ch->jpeg_reuse.virt_addr = (uint32_t)(uintptr_t)ch->jpeg_last;
    ch->jpeg_reuse.length = ch->jpeg_last_length;
    ch->jpeg_reuse.timestamp = timestamp;
    ch->jpeg_reused++;
    if (ch->jpeg_reused == 1u ||
        now_us - ch->jpeg_reuse_log_us >= P2_JPEG_REUSE_LOG_US) {
        ch->jpeg_reuse_log_us = now_us;
        IMP_LOG_WARN("Encoder", "JPEG channel %d: encoder busy or rmem "
                     "short, delivering the last picture again (%u bytes, "
                     "%u ms old) [%u skipped]", (int)(ch - p2_channels),
                     ch->jpeg_last_length,
                     (unsigned int)((now_us - ch->jpeg_last_us) / 1000u),
                     ch->jpeg_reused);
    }
    ch->raw_stream = &ch->jpeg_reuse;
    ch->raw_stream_out = 0;
    ch->codec_user = P2_JPEG_REUSE_USER;
    ch->source_frame = &ch->synthetic_frame;
    return 0;
}

static void p2_jpeg_free_last(P2EncoderChannel *ch)
{
    free(ch->jpeg_last);
    ch->jpeg_last = NULL;
    ch->jpeg_last_capacity = 0;
    ch->jpeg_last_length = 0;
    ch->jpeg_reused = 0;
    ch->jpeg_reuse_log_us = 0;
}

#if defined(PLATFORM_T41)
static uint32_t p2_attr_width(const IMPEncoderCHNAttr *attr);
static uint32_t p2_attr_height(const IMPEncoderCHNAttr *attr);
#endif
static int p2_copy_requested_jpeg_frames(int source_channel,
                                         const P2SyntheticFrame *source)
{
    static unsigned int copy_logs;

    int channel;
#if defined(PLATFORM_T41)
    int source_sync = 1;
#elif defined(PLATFORM_T31) || defined(PLATFORM_T30) || defined(PLATFORM_T40)
    int source_invalidated = 0;
#endif
#if defined(P2_JPEG_LEND)
    int lend = -1;          /* decided once per frame, if anyone asks */
#endif
    int ivdc = 0;

#if defined(PLATFORM_T23)
    /* an IVDC frame (FrameSource channel 0 in direct mode) has no memory:
     * it can only be lent, with the IVDC source as its address
     * (openimp_t23_ivdc.c, helix_jpeg.c) */
    ivdc = source && OpenIMP_T23_IvdcFrame(source);
#elif defined(PLATFORM_T41)
    /* #1238: an IVDC frame (FrameSource channel 0 in direct mode) has no
     * memory: a JPEG channel gets a token with the IVDC source as its
     * address and codes the frame on VPU1 (helix_jpeg.c), as the vendor's
     * do_channel_process_jpege hands frame +0x20 to jpeg_frame_thread.
     * Nothing is held: the lines pass through the IVDC whatever happens to
     * the FrameSource record. */
    ivdc = source && OpenIMP_T41_IvdcFrame(source);
    /* #1276: under p2_core_lock, once per video frame: a JPEG job holds
     * helix_jpeg.lock across its RUN, and waiting for it here stopped the
     * VPU0 jobs and FrameSource re-queues the IVDC lines need */
    if (ivdc && !OpenIMP_HelixJpeg_AvailableNoWait())
        return -1;
#endif
    if (!source || (!source->virtual_address && !ivdc) ||
        (!source->size && !ivdc))
        return -1;

    for (channel = 0; channel < P2_MAX_CHANNELS; channel++) {
        P2EncoderChannel *jpeg = &p2_channels[channel];
        uint8_t *resized;

        pthread_mutex_lock(&jpeg->lock);
        if (!jpeg->created || !jpeg->registered || !jpeg->receiving ||
            jpeg->codec_type != IMP_ENC_TYPE_JPEG ||
            jpeg->source_channel != source_channel ||
            !jpeg->jpeg_frame_requested) {
            pthread_mutex_unlock(&jpeg->lock);
            continue;
        }
        if (copy_logs++ < 16u)
            IMP_TRACE_LOG("Encoder", "JPEG fan-out copy from src %d phys 0x%08x "
                         "(OSD verified or not probed)", source_channel,
                         (unsigned int)source->physical_address);
#if defined(PLATFORM_T41)
        /* ISP DMA owns the captured pixels, whereas JPEG reads them on the
         * CPU. Synchronize once, before any fanout copy, while the caller
         * owns the AVPU lock (its command cache operations share this arena).
         * Synthetic CPU frames have no physical address and need no sync. */
        if (source_sync == 1 && source->physical_address) {
            uint32_t length = source->size < 0x100000u
                ? 0x100000u : source->size;
            OpenIMPProfileStamp profile = openimp_profile_begin();

            source_sync = DMA_RmemFlushCache(
                (void *)(uintptr_t)source->virtual_address, length, 2);
            openimp_profile_count(OPENIMP_PROFILE_CACHE_BYTES, length);
            openimp_profile_end_pair(OPENIMP_PROFILE_CACHE_MAINTENANCE,
                OPENIMP_PROFILE_CACHE_SOURCE_INVALIDATE, profile);
        }
        if (source_sync < 0) {
            jpeg->jpeg_frame_requested = 0;
            pthread_cond_broadcast(&jpeg->jpeg_frame_ready);
            pthread_mutex_unlock(&jpeg->lock);
            continue;
        }
#endif
#if defined(PLATFORM_T41)
        if (ivdc) {
            static unsigned int ivdc_jpeg_logs;

            /* vendor on_encoder_group_data_update 0x3488: no encoder
             * scaler over IVDC, and 3 frames skipped before a channel's
             * first picture; the request stays */
            if (source->width != (uint32_t)p2_attr_width(&jpeg->attr) ||
                source->height != (uint32_t)p2_attr_height(&jpeg->attr)) {
                if (ivdc_jpeg_logs++ < 8u)
                    IMP_LOG_ERR("Encoder", "ch %d: IVDC Unsupport Encoder "
                                "Scaler (JPEG %ux%u, frame %ux%u)\n", channel,
                                p2_attr_width(&jpeg->attr),
                                p2_attr_height(&jpeg->attr), source->width,
                                source->height);
                pthread_mutex_unlock(&jpeg->lock);
                continue;
            }
            if (OpenIMP_T41_IvdcSkipStart(
                    (unsigned int)channel < 32u ? p2_t41_ivdc_pics[channel]
                                                : 1u)) {
                pthread_mutex_unlock(&jpeg->lock);
                continue;
            }
            if ((unsigned int)channel < 32u)
                p2_t41_ivdc_pics[channel]++;
            memset(&jpeg->synthetic_frame, 0, sizeof(jpeg->synthetic_frame));
            jpeg->synthetic_frame.index = -1;
            jpeg->synthetic_frame.pool_index = -1;
            jpeg->synthetic_frame.width = source->width;
            jpeg->synthetic_frame.height = source->height;
            jpeg->synthetic_frame.pixel_format = source->pixel_format;
            jpeg->synthetic_frame.size = source->size ? source->size
                : source->width * ((source->height + 15u) & ~15u) * 3u / 2u;
            jpeg->synthetic_frame.virtual_address = 0;
            jpeg->synthetic_frame.physical_address = T41_IVDC_SRC_Y;
            jpeg->synthetic_frame.timestamp = source->timestamp;
            jpeg->jpeg_src_pitch = 0;
            jpeg->ivdc_jpeg_frames++;
            jpeg->jpeg_frame_requested = 0;
            jpeg->jpeg_frame_generation++;
            pthread_cond_broadcast(&jpeg->jpeg_frame_ready);
            pthread_mutex_unlock(&jpeg->lock);
            continue;
        }
#endif
#if defined(P2_JPEG_LEND)
#if defined(PLATFORM_T23)
        /* vendor on_encoder_group_data_update: a channel that has not had
         * an IVDC frame yet skips the first 3; the request stays */
        if (ivdc && OpenIMP_T23_IvdcSkipStart(jpeg->ivdc_jpeg_frames)) {
            pthread_mutex_unlock(&jpeg->lock);
            continue;
        }
#endif
        if (lend < 0)
            lend = (source->physical_address || ivdc) &&
                   p2_jpeg_lend_wanted(source->width, source->height);
        if (lend && !jpeg->jpeg_lent_frame &&
            p2_frame_pin_lend(&p2_frame_pins, source_channel,
                              (void *)source) == 0) {
            memset(&jpeg->synthetic_frame, 0, sizeof(jpeg->synthetic_frame));
            jpeg->synthetic_frame.index = -1;
            jpeg->synthetic_frame.pool_index = -1;
            jpeg->synthetic_frame.width = source->width;
            jpeg->synthetic_frame.height = source->height;
            jpeg->synthetic_frame.pixel_format = source->pixel_format;
            jpeg->synthetic_frame.size = source->size;
            jpeg->synthetic_frame.virtual_address = source->virtual_address;
            jpeg->synthetic_frame.physical_address = source->physical_address;
#if defined(PLATFORM_T23)
            if (ivdc)
                memcpy(&jpeg->synthetic_frame.physical_address,
                       (const uint8_t *)source + 0x20, sizeof(uint32_t));
#endif
            jpeg->synthetic_frame.timestamp = source->timestamp;
            jpeg->jpeg_lent_frame = (void *)source;
#if defined(PLATFORM_T23)
            if (ivdc)
                jpeg->ivdc_jpeg_frames++;
#endif
            jpeg->jpeg_src_pitch = 0;   /* the lent frame keeps its own address */
            jpeg->jpeg_lent_source = source_channel;
            jpeg->jpeg_frame_requested = 0;
            jpeg->jpeg_frame_generation++;
            pthread_cond_broadcast(&jpeg->jpeg_frame_ready);
            pthread_mutex_unlock(&jpeg->lock);
            continue;
        }
#endif
        if (ivdc) {
            /* not lent (lending off or this channel still holds one):
             * nothing to copy, the request stays for the next frame */
            pthread_mutex_unlock(&jpeg->lock);
            continue;
        }
        if (jpeg->jpeg_frame_capacity < source->size) {
            resized = NULL;
#if defined(P2_JPEG_RMEM_COPY)
            if (p2_jpeg_copy_in_rmem()) {
                IMPDMABufferInfo info;

                p2_free_jpeg_frame_buffer(jpeg);
                memset(&info, 0, sizeof(info));
                if (DMA_AllocDescriptor(&info, (int)source->size,
                                        "p2-jpeg-src") == 0 &&
                    info.virt_addr && info.phys_addr) {
                    jpeg->jpeg_frame_buffer = (uint8_t *)(uintptr_t)info.virt_addr;
                    jpeg->jpeg_frame_capacity = source->size;
                    jpeg->jpeg_frame_phys = info.phys_addr;
                }
            }
            if (!jpeg->jpeg_frame_phys)
#endif
            resized = realloc(jpeg->jpeg_frame_buffer, source->size);
            if (!resized && !jpeg->jpeg_frame_phys) {
                jpeg->jpeg_frame_requested = 0;
                pthread_cond_broadcast(&jpeg->jpeg_frame_ready);
                pthread_mutex_unlock(&jpeg->lock);
                continue;
            }
            if (resized) {
                jpeg->jpeg_frame_buffer = resized;
                jpeg->jpeg_frame_capacity = source->size;
            }
        }
#if defined(PLATFORM_T31) || defined(PLATFORM_T30) || defined(PLATFORM_T40)
        /* The CPU reads what ISP DMA and the IPU OSD blend wrote: drop
         * stale cached lines once per frame before the first copy (the
         * encoder's OSD pass leaves this to the CPU readers, see
         * OPENIMP_T31_OSD_DMA_ONLY). */
        if (!source_invalidated && source->physical_address) {
            (void)DMA_RmemFlushCache(
                (void *)(uintptr_t)source->virtual_address, source->size,
                2 /* invalidate */);
            source_invalidated = 1;
        }
#endif
        memcpy(jpeg->jpeg_frame_buffer,
               (const void *)(uintptr_t)source->virtual_address,
               source->size);
        /* The codec invalidates any source with a physical address before
         * encoding; write the CPU copy back first so nothing is lost. */
#if defined(PLATFORM_T31)
        if (jpeg->jpeg_frame_phys)
            DMA_RmemFlushCache(jpeg->jpeg_frame_buffer, source->size, 1);
#endif
        /* the copy has another address: remember the source's pitch */
        jpeg->jpeg_src_pitch = OpenIMP_FS_FramePitch && source->physical_address ?
            OpenIMP_FS_FramePitch(source->physical_address) : 0u;
        memset(&jpeg->synthetic_frame, 0, sizeof(jpeg->synthetic_frame));
        jpeg->synthetic_frame.index = -1;
        jpeg->synthetic_frame.pool_index = -1;
        jpeg->synthetic_frame.width = source->width;
        jpeg->synthetic_frame.height = source->height;
        jpeg->synthetic_frame.pixel_format = source->pixel_format;
        jpeg->synthetic_frame.size = source->size;
        jpeg->synthetic_frame.virtual_address =
            (uint32_t)(uintptr_t)jpeg->jpeg_frame_buffer;
        jpeg->synthetic_frame.physical_address = jpeg->jpeg_frame_phys;
        jpeg->synthetic_frame.timestamp = source->timestamp;
        jpeg->jpeg_frame_requested = 0;
        jpeg->jpeg_frame_generation++;
        pthread_cond_broadcast(&jpeg->jpeg_frame_ready);
        pthread_mutex_unlock(&jpeg->lock);
    }
    return 0;
}

static int p2_find_source_channel(int encoder_group);

/* A receiving video channel nobody has polled for this long does not fan
 * frames out any more (an application that streams JPEG only, or pulls the
 * video stream rarely): the JPEG channel then reads the framesource itself,
 * as the stock encoder's own thread would feed it. */
#define P2_FANOUT_IDLE_US 300000ull

/* Whether a JPEG channel gets its frames from a video channel on the same
 * framesource (fan-out above), decided at every poll.  Only a video channel
 * that is receiving, or whose last poll is still between its receiving
 * check and the fan-out (frame_readers), fans frames out: a registered but
 * idle video channel never polls - timps' JPEG-on-video channel shares the
 * idle main stream's group and got no frame at all.  Otherwise the JPEG
 * channel takes frames from the framesource itself, as the stock encoder
 * does for any bound channel (timps' dedicated jpeg.* channel has its own
 * framesource and group).  Counting the in-flight video poll keeps a video
 * StopRecvPic from making the JPEG channel read the framesource while that
 * poll still does. */
#if defined(P2_PUSH_SELF)
static int p2_push_room(const P2EncoderChannel *ch);
#endif
static int p2_jpeg_frames_from_fanout(const P2EncoderChannel *jpeg)
{
    int channel;

    for (channel = 0; channel < P2_MAX_CHANNELS; channel++) {
        P2EncoderChannel *other = &p2_channels[channel];

        uint64_t last;

        if (other == jpeg || !other->created || !other->registered ||
            other->codec_type == IMP_ENC_TYPE_JPEG ||
            p2_find_source_channel(other->group) != jpeg->source_channel)
            continue;
        if (__atomic_load_n(&other->frame_readers, __ATOMIC_ACQUIRE))
            return 1;
        if (!__atomic_load_n(&other->receiving, __ATOMIC_ACQUIRE))
            continue;
#if defined(P2_PUSH_SELF)
        /* #1283: its Encoder-N thread takes every frame, whether the
         * application polls the video channel or not */
        /* #1319 R1: only while its ring has room; a full ring (the
         * application stopped reading) leaves the old poll-age rule */
        if (__atomic_load_n(&other->push_on, __ATOMIC_ACQUIRE) &&
            p2_push_room(other))
            return 1;
#endif
        /* receiving: only while it is being polled (a poll in progress, or
         * one that ended within P2_FANOUT_IDLE_US) */
        last = __atomic_load_n(&other->last_poll_us, __ATOMIC_ACQUIRE);
        if (__atomic_load_n(&other->in_poll, __ATOMIC_ACQUIRE) > 0 ||
            (last && p2_monotonic_us() - last < P2_FANOUT_IDLE_US))
            return 1;
    }
    return 0;
}

/*
 * A JPEG channel that takes its frames from the fan-out copy of a video
 * channel needs the wait below to be long enough for that copy to happen.
 * The budget can arrive as 0: IMP_Encoder_PollingStream() subtracts the time
 * it spent waiting for poll_serial, and the GetFd pump polls the same channel.
 * A 0 ms wait sets jpeg_frame_requested and clears it again within the same
 * microsecond window, so the video poll never sees the request, no copy is
 * made and PollingStream returns -1 forever (snapshot: HTTP 503, measured on
 * T31/7.2 with timps' JPEG-on-video1 channel).
 *
 * So the wait always gets at least one fan-out period. A copy is broadcast as
 * soon as it lands, so the added latency in the normal case is one video frame
 * interval, not the whole floor. OPENIMP_JPEG_MIN_WAIT_MS overrides the floor
 * (0 restores the old behaviour, for A/B tests).
 */
static uint32_t p2_jpeg_wait_floor_ms(void)
{
    static int value = -1;

    if (value < 0) {
        const char *env = getenv("OPENIMP_JPEG_MIN_WAIT_MS");

        value = env && env[0] ? atoi(env) : (int)(P2_FANOUT_IDLE_US / 1000u);
        if (value < 0 || value > 5000)
            value = (int)(P2_FANOUT_IDLE_US / 1000u);
    }
    return (uint32_t)value;
}

static int p2_wait_for_jpeg_frame(P2EncoderChannel *channel,
                                  uint32_t timeout_ms, void **frame)
{
    struct timespec deadline;
    uint64_t generation;
    int wait_result = 0;
    int slice_used = 0;
    uint32_t floor_ms;

    if (!channel || !frame)
        return -1;
    floor_ms = p2_jpeg_wait_floor_ms();
    if (timeout_ms < floor_ms) {
        static int raised_logged;

        timeout_ms = floor_ms;
        if (!raised_logged) {
            raised_logged = 1;
            IMP_LOG(LOG_NOTICE, "Encoder",
                    "JPEG: wait budget raised to %ums (fan-out copy needs one "
                    "period; OPENIMP_JPEG_MIN_WAIT_MS overrides)", floor_ms);
        }
    }
    openimp_deadline_mono(&deadline, (uint64_t)timeout_ms * 1000u);

    pthread_mutex_lock(&channel->lock);
    generation = channel->jpeg_frame_generation;
    channel->jpeg_frame_requested = 1;
    while (channel->receiving && channel->jpeg_frame_requested &&
           channel->jpeg_frame_generation == generation &&
           wait_result == 0) {
        struct timespec slice;

        /* Wake every P2_FANOUT_IDLE_US: when the video channel stopped
         * being polled, the frame has to come from the framesource. */
        openimp_deadline_mono(&slice, P2_FANOUT_IDLE_US);
        if (slice.tv_sec > deadline.tv_sec ||
            (slice.tv_sec == deadline.tv_sec &&
             slice.tv_nsec > deadline.tv_nsec))
            slice = deadline;
        else
            slice_used = 1;
        wait_result = pthread_cond_timedwait(&channel->jpeg_frame_ready,
                                             &channel->lock, &slice);
        if (wait_result == ETIMEDOUT && slice_used &&
            channel->jpeg_frame_generation == generation) {
            slice_used = 0;
            if (!p2_jpeg_frames_from_fanout(channel)) {
                channel->jpeg_frame_requested = 0;
                pthread_mutex_unlock(&channel->lock);
                return -2;
            }
            wait_result = 0;
        }
    }
    if (!channel->receiving ||
        channel->jpeg_frame_generation == generation) {
        channel->jpeg_frame_requested = 0;
        pthread_mutex_unlock(&channel->lock);
#if defined(P2_JPEG_LEND)
        /* Stopped right after a frame was lent: hand it back. */
        p2_jpeg_return_lent_frame(channel);
#endif
        return -1;
    }
    *frame = &channel->synthetic_frame;
    pthread_mutex_unlock(&channel->lock);
    return 0;
}

static void p2_startup_marker(const char *marker, size_t size)
{
    if (openimp_startup_trace_enabled())
        (void)write(STDERR_FILENO, marker, size);
#if defined(PLATFORM_T23) || defined(PLATFORM_T30)
    openimp_t23_persist_write(marker, size);
#endif
}

#define P2_STARTUP_MARKER(value) \
    p2_startup_marker((value), sizeof(value) - 1u)

static void p2_startup_trace(const char *format, ...)
{
    char message[256];
    va_list arguments;
    int length;

    if (!openimp_startup_trace_enabled()
#if defined(PLATFORM_T23) || defined(PLATFORM_T30)
        && !openimp_t23_persist_enabled()
#endif
    )
        return;
    va_start(arguments, format);
    length = vsnprintf(message, sizeof(message), format, arguments);
    va_end(arguments);
    if (length > 0) {
        size_t size = (size_t)length;

        if (size >= sizeof(message))
            size = sizeof(message) - 1u;
        if (openimp_startup_trace_enabled()) {
            (void)write(STDERR_FILENO, message, size);
            (void)fsync(STDERR_FILENO);
        }
#if defined(PLATFORM_T23) || defined(PLATFORM_T30)
        openimp_t23_persist_write(message, size);
#endif
    }
}

static void p2_trace(const char *format, ...)
{
    char message[256];
    va_list arguments;
    int length;
    int trace_kmsg = openimp_debug_trace_enabled();
#if defined(PLATFORM_T23) || defined(PLATFORM_T30)
    int trace_persist = openimp_t23_persist_enabled();
#else
    int trace_persist = 0;
#endif

    if (!trace_kmsg && !trace_persist)
        return;

    va_start(arguments, format);
    length = vsnprintf(message, sizeof(message), format, arguments);
    va_end(arguments);
    if (length > 0) {
        size_t size = (size_t)length;

        if (size > sizeof(message))
            size = sizeof(message);
        if (trace_kmsg) {
            int fd = open("/dev/kmsg", O_WRONLY | O_CLOEXEC);

            if (fd >= 0) {
                write(fd, message, size);
                close(fd);
            }
        }
#if defined(PLATFORM_T23) || defined(PLATFORM_T30)
        openimp_t23_persist_write(message, size);
#endif
    }
}

static uint64_t p2_monotonic_us(void)
{
    struct timespec now;

    if (clock_gettime(CLOCK_MONOTONIC, &now) != 0)
        return 0;
    return (uint64_t)now.tv_sec * 1000000u +
           (uint64_t)now.tv_nsec / 1000u;
}

static void p2_sleep_us(uint64_t delay_us)
{
    struct timespec delay;

    delay.tv_sec = (time_t)(delay_us / 1000000u);
    delay.tv_nsec = (long)((delay_us % 1000000u) * 1000u);
    while (nanosleep(&delay, &delay) != 0 && errno == EINTR)
        ;
}

/* New-SDK callers consume one public pack per completed frame.  Classify the
 * actual Annex-B slice here, outside the AVPU completion thread, so Raptor can
 * gate a new RTSP client on a real IDR instead of treating every P picture as
 * a keyframe. */
#if !defined(PLATFORM_T41)
static int p2_h264_stream_is_idr(const uint8_t *stream, uint32_t length)
{
    uint32_t offset;

    if (!stream || length < 5u)
        return 0;
    for (offset = 0; offset + 4u < length; offset++) {
        uint32_t nal_offset;
        uint8_t nal_type;

        if (stream[offset] != 0u || stream[offset + 1u] != 0u)
            continue;
        if (stream[offset + 2u] == 1u)
            nal_offset = offset + 3u;
        else if (stream[offset + 2u] == 0u && stream[offset + 3u] == 1u)
            nal_offset = offset + 4u;
        else
            continue;
        if (nal_offset >= length)
            break;
        nal_type = stream[nal_offset] & 0x1fu;
        if (nal_type == 5u)
            return 1;
        if (nal_type == 1u)
            return 0;
    }
    return 0;
}
#endif

#if defined(PLATFORM_T23) || defined(PLATFORM_T30)
static uint32_t p2_find_annexb_start4(const uint8_t *data, uint32_t offset,
                                      uint32_t length)
{
    /* Each access unit is scanned whole; let memchr skip the zero-free
     * stretches that make up nearly all of an escaped slice. */
    while (offset + 4u <= length) {
        const uint8_t *zero = memchr(data + offset, 0,
                                     length - 3u - offset);

        if (!zero)
            break;
        offset = (uint32_t)(zero - data);
        if (data[offset + 1u] == 0u && data[offset + 2u] == 0u &&
            data[offset + 3u] == 1u)
            return offset;
        offset++;
    }
    return length;
}

/* The legacy IMP ABI exposes one Annex-B NAL per pack.  Native Helix emits
 * SPS, PPS and the IDR slice into one owned allocation, so describe each NAL
 * as a separate view while retaining a single release owner. */
static uint32_t p2_fill_legacy_packs(P2EncoderChannel *channel,
                                     const P2HWStream *raw)
{
    const uint8_t *data = (const uint8_t *)(uintptr_t)raw->virt_addr;
    int64_t timestamp = raw->timestamp
        ? (int64_t)raw->timestamp : (int64_t)p2_monotonic_us();
    uint32_t count = 0;
    uint32_t begin;

    memset(channel->packs, 0, sizeof(channel->packs));
    if (!data || !raw->length)
        return 0;
    begin = p2_find_annexb_start4(data, 0, raw->length);
    if (channel->codec_type == IMP_ENC_TYPE_JPEG || begin != 0u) {
        channel->packs[0].phyAddr = raw->phys_addr;
        channel->packs[0].virAddr = raw->virt_addr;
        channel->packs[0].length = raw->length;
        channel->packs[0].timestamp = timestamp;
        channel->packs[0].frameEnd = true;
        channel->packs[0].dataType.h264Type = IMP_H264_NAL_UNKNOWN;
        return 1;
    }
    while (begin < raw->length && count < P2_MAX_PUBLIC_PACKS) {
        IMPEncoderPack *pack = &channel->packs[count];
        uint32_t next;
        uint32_t nal_header = begin + 4u;

        if (count + 1u == P2_MAX_PUBLIC_PACKS)
            next = raw->length;
        else
            next = p2_find_annexb_start4(data, nal_header, raw->length);
        if (next <= begin)
            break;
        pack->phyAddr = raw->phys_addr ? raw->phys_addr + begin : 0u;
        pack->virAddr = raw->virt_addr + begin;
        pack->length = next - begin;
        pack->timestamp = timestamp;
#if defined(PLATFORM_T30)
        if (channel->codec_type == IMP_ENC_TYPE_HEVC)
            pack->dataType.h265Type = nal_header < raw->length
                ? (IMPEncoderH265NaluType)((data[nal_header] >> 1) & 0x3fu)
                : IMP_H265_NAL_INVALID;
        else
#endif
        pack->dataType.h264Type = nal_header < raw->length
            ? (IMPEncoderH264NaluType)(data[nal_header] & 0x1fu)
            : IMP_H264_NAL_UNKNOWN;
        count++;
        begin = next;
    }
    if (count)
        channel->packs[count - 1u].frameEnd = true;
    return count;
}

#if defined(PLATFORM_T23)
/* IMP_Encoder_SetMultiSectionMode 2: the packs of section ch->ms_index of
 * the picture (t23/t23_multisection.h): the first section = the NAL units
 * up to the window end, every further one = one pack of the slice NAL
 * unit; pack[0].frameEnd is 1 only on the section that completes the
 * picture, the last pack's frameEnd is 1 as the OEM stream thread sets
 * it.  Called only for pictures with more than one section. */
static uint32_t t23_fill_section_packs(P2EncoderChannel *channel,
                                       const P2HWStream *raw)
{
    const uint8_t *data = (const uint8_t *)(uintptr_t)raw->virt_addr;
    uint32_t slice = t23_ms_slice_offset(data, raw->length);
    uint32_t begin, end, count;
    int last = channel->ms_index + 1u >= channel->ms_count;

    t23_ms_range(data, raw->length, channel->ms_section, channel->ms_index,
                 &begin, &end);
    if (channel->ms_index == 0u) {
        P2HWStream head = *raw;

        head.length = end;
        count = p2_fill_legacy_packs(channel, &head);
        if (!count)
            return 0;
    } else {
        IMPEncoderPack *pack = &channel->packs[0];

        memset(channel->packs, 0, sizeof(channel->packs));
        pack->phyAddr = raw->phys_addr ? raw->phys_addr + begin : 0u;
        pack->virAddr = raw->virt_addr + begin;
        pack->length = end - begin;
        pack->timestamp = raw->timestamp
            ? (int64_t)raw->timestamp : (int64_t)p2_monotonic_us();
        pack->dataType.h264Type =
            (IMPEncoderH264NaluType)(data[slice + 4u] & 0x1fu);
        count = 1;
    }
    /* the OEM keeps the first section's timestamp for the whole picture */
    if (channel->ms_index == 0u)
        channel->ms_ts = channel->packs[0].timestamp;
    else
        channel->packs[0].timestamp = channel->ms_ts;
    channel->packs[count - 1u].frameEnd = count > 1u;
    channel->packs[0].frameEnd = last;
    return count;
}
#endif
#endif

extern int AL_Codec_Encode_SetDefaultParam(void *param);
extern int AL_Codec_Encode_Create(void **codec, void *params);
#if defined(PLATFORM_T40) || defined(PLATFORM_T41) || defined(PLATFORM_T31) || \
    defined(PLATFORM_T23)
extern int AL_Codec_Encode_SetPool(void *codec, int pool_id);
#if defined(PLATFORM_T31) || defined(PLATFORM_T23)   /* src/dma_alloc.c */
extern int IMP_MemPool_GetById(int pool_id, void *info_out);
#else
extern void *IMP_MemPool_GetById(int pool_id);
#endif
#if defined(PLATFORM_T23)
extern int AL_Codec_Encode_CreatePool(void **codec, void *params, int pool_id);
#endif
#endif
extern int AL_Codec_Encode_SetStreamBufferCount(void *codec, int count);
#if defined(PLATFORM_T41)
extern int AL_Codec_Encode_SetAvpuBsShare(int enable, uint32_t size);
extern uint32_t AL_Codec_Encode_BsShareSize(void);
extern int AL_Codec_Encode_CheckBsShare(void *codec);
#endif
extern int AL_Codec_Encode_SetStreamBufferSize(void *codec, int size);
extern int AL_Codec_Encode_GetSrcStreamCntAndSize(void *codec, int *cnt, int *size);
extern int AL_Codec_Encode_SetFrameRate(void *codec, void *fps);
extern int AL_Codec_Encode_GetFrameRate(void *codec, void *fps);
extern int AL_Codec_Encode_SetBitRate(void *codec, int target_bitrate,
                                     int max_bitrate);
extern int AL_Codec_Encode_SetRcParam(void *codec, void *rc_attr);
/* IMP_Encoder_SetFisheyeEnableStatus: the codec's QP region / watermark flag */
extern int AL_Codec_Encode_SetFisheye(void *codec, int enable);
#if defined(PLATFORM_T31)
extern int openimp_t31_enc_fisheye(int channel);
extern void openimp_t31_enc_chn_reset(int channel) __attribute__((weak));
#endif
#if defined(PLATFORM_T23) || defined(PLATFORM_T21) || defined(PLATFORM_T20) || \
    defined(PLATFORM_T30)
extern int AL_Codec_Encode_SetRcExtras(void *codec, const void *rc_mode);
extern int AL_Codec_Encode_SetSameSceneGops(void *codec, uint32_t gops);
extern int AL_Codec_Encode_SetHSkip(void *codec, uint32_t type, uint32_t m, uint32_t n,
                                    int scenecut, int black);
extern int AL_Codec_Encode_SetHSkipMax(void *codec, int max_type);
extern int AL_Codec_Encode_SetChangeRef(void *codec, int enable);
#if defined(PLATFORM_T20)
extern int AL_Codec_Encode_GetPictureQp(void *codec, int *qp);
/* src/isp/isp_tseries.c: mode 2 = IMP_ISP_Tuning_SetSharpness, 1 = demask override, 0 = the application's value again */
extern int IMP_ISP_Tuning_SetSharpness_internal(uint32_t value, int32_t mode);
#endif
extern int AL_Codec_Encode_SetMbRC(void *codec, int enable);
extern int AL_Codec_Encode_SetColor2Grey(void *codec, int enable);
extern int AL_Codec_Encode_SetRoi(void *codec, uint32_t index,
                                  const uint8_t entry[7]);
extern int AL_Codec_Encode_SetChromaQpOffset(void *codec, int offset);
#if defined(P2_T30_NATIVE)
/* IMP_Encoder_Get/SetChnROI on an H.265 channel (#404) */
extern int AL_Codec_Encode_GetRoi(void *codec, uint32_t index, uint8_t entry[7]);
/* IMP_Encoder_Set/GetH265TransCfg on the Radix encoder (#399) */
extern int AL_Codec_Encode_SetH265ChromaQp(void *codec, int cr, int cb);
extern int AL_Codec_Encode_GetH265ChromaQp(void *codec, int *cr, int *cb);
#endif
#if defined(PLATFORM_T21) && !defined(PLATFORM_T20)
extern int AL_Codec_Encode_GetChromaQpOffset(void *codec, int *offset);
#endif
#endif
#if defined(PLATFORM_T20) || defined(PLATFORM_T21) || defined(PLATFORM_T23) || defined(PLATFORM_T30)
/* HW_SUPERFRM_NONE / HW_SUPERFRM_REENCODE in hw_encoder.h */
#define P2_HW_SUPERFRM_NONE     1u
#define P2_HW_SUPERFRM_REENCODE 2u
extern int AL_Codec_Encode_SetSuperFrame(void *codec, uint32_t mode,
                                         uint32_t i_bits, uint32_t p_bits);
#if !defined(PLATFORM_T20)
#define P2_SUPERFRM_EPRC 1      /* the eprc controller judges (src/eprc) */
#endif
#endif
#if defined(PLATFORM_T20)
extern int AL_Codec_Encode_SetRcTrig(void *codec, float level, int new_max_qp);
#endif
#if defined(PLATFORM_T31) || defined(PLATFORM_T40) || defined(PLATFORM_T41)
extern int AL_Codec_Encode_SetRcQualityCap(void *codec, int rc_mode,
                                           unsigned int max_psnr);
#endif
extern int AL_Codec_Encode_SetQpBounds(void *codec, int min_qp, int max_qp);
extern int AL_Codec_Encode_SetQpIPDelta(void *codec, int delta);
#if defined(PLATFORM_T41)
extern int AL_Codec_Encode_SetQpBoundsPerFrame(void *codec, int minI,
                                               int maxI, int minP, int maxP);
extern int AL_Codec_Encode_SetRcOptionsT41(void *codec, uint32_t options);
extern int AL_Codec_Encode_SetMaxPictureSizeT41(void *codec, uint32_t i_bits,
                                                uint32_t p_bits, int set_p);
#endif
#if defined(PLATFORM_T31)
#include "t40/t40_vendor_cmd.h"
#include "t40/t31_vendor_hwrc.h"
extern int AL_Codec_Encode_SetMaxPictureSizeT31(void *codec, uint32_t i_bits);
#endif
#if defined(PLATFORM_T40) && !defined(PLATFORM_T41)
extern int AL_Codec_Encode_SetMaxPictureSizeT40(void *codec, uint32_t i_bits);
extern int AL_Codec_Encode_SetRcOptionsT40(void *codec, uint32_t options);
/* #610: OPENIMP_T40_CBR_RCOPT=0 restores eRcOptions 0 at CreateChn */
static int p2_t40_cbr_rcopt_enabled(void)
{
    const char *v = getenv("OPENIMP_T40_CBR_RCOPT");

    return !v || strcmp(v, "0") != 0;
}

/* #613: OPENIMP_T40_VBR_RCOPT=0 restores eRcOptions 0 for a plain VBR channel */
static int p2_t40_vbr_rcopt_enabled(void)
{
    const char *v = getenv("OPENIMP_T40_VBR_RCOPT");

    return !v || strcmp(v, "0") != 0;
}

/* #677: OPENIMP_T40_VBR_MAXPIC=0 restores the bit-rate EP3 targets for
 * VBR / capped channels */
static int p2_t40_vbr_maxpic_enabled(void)
{
    const char *v = getenv("OPENIMP_T40_VBR_MAXPIC");

    return !v || strcmp(v, "0") != 0;
}
#endif
extern int AL_Codec_Encode_SetQp(void *codec, void *qp);
extern int AL_Codec_Encode_SetEntropyMode(void *codec, int mode);
extern int AL_Codec_Encode_SetGopParam(void *codec, void *gop);
extern int AL_Codec_Encode_SetGopLength(void *codec, int length);
#if defined(PLATFORM_T30)
extern int AL_Codec_Encode_GetGopLength(void *codec, uint32_t *gop);
extern int AL_Codec_Encode_GetRunningRate(void *codec, uint32_t *num,
                                          uint32_t *den);
#endif
extern int AL_Codec_Encode_Destroy(void *codec);
extern int AL_Codec_Encode_Process(void *codec, void *frame, void *user_data);
extern int AL_Codec_Encode_GetStream(void *codec, void **stream, void **user_data);
#if defined(PLATFORM_T31)
extern int AL_Codec_Encode_GetEvalInfo(void *codec, void *stream, void *out36)
    __attribute__((weak));
#endif
extern int AL_Codec_Encode_ReleaseStream(void *codec, void *stream, void *user_data);
extern int AL_Codec_Encode_RequestIDR(void *codec);
extern int AL_Codec_Encode_RestartGop(void *codec);
extern int AL_Codec_Encode_SetJpegSkip(void *codec, int allow);
extern int AL_Codec_Encode_SetJpegSrcPitch(void *codec, uint32_t pitch);
extern int AL_Codec_Encode_JpegSkipped(void *codec);
#if defined(PLATFORM_T23)
extern int AL_Codec_Encode_FrameLossDropped(void *codec);
#endif
#if defined(PLATFORM_T23) || defined(PLATFORM_T30)
extern int AL_Codec_Encode_SetJpegQl(void *codec, int enable,
                                     const uint8_t tables[128]);
#else
extern int AL_Codec_Encode_SetJpegQuality(void *codec, int quality);
#if defined(PLATFORM_T41)
extern int AL_Codec_Encode_SetJpegQl(void *codec, int enable,
                                     const uint8_t tables[128]);
#endif
#endif
#if defined(P2_T30_NATIVE)
/* Capability marker for streamers (timps binds it weak): 1 = this libimp encodes H.265 on T30 (Radix). A plain int so
 * the constructor can clear it when OPENIMP_T30_H265=0 disables the path at run time. */
__attribute__((visibility("default"))) int OpenIMP_Cap_H265 = 1;
static void __attribute__((constructor)) p2_t30_h265_cap_init(void)
{
    const char *e = getenv("OPENIMP_T30_H265");

    if (e && e[0] == '0')
        OpenIMP_Cap_H265 = 0;
}
#endif
extern int IMP_FrameSource_GetFrame(int channel, void **frame);
extern int IMP_FrameSource_ReleaseFrame(int channel, void *frame);
#if defined(PLATFORM_T20) || defined(PLATFORM_T21) || defined(PLATFORM_T23) || \
    defined(PLATFORM_T30)
/* The encoder reads the capture frame by physical address.  T30: not
 * IMP_FrameSource_GetFrame, whose frames are the compact NV12 copy in plain
 * memory (phyAddr 0) for a height that is not a multiple of 16 (#202); the
 * Helix refused every such picture (640x360 sub, 1920x1080 main, #209). */
extern int VBMGetFrame(int chn, void **frame);
#define P2_FS_TRY_FRAME(chn, frame) VBMGetFrame((chn), (frame))
#elif defined(PLATFORM_T40)
extern int OpenIMP_T40_FrameSource_TryGetFrame(int channel, void **frame);
/* #2306: the frame of encoder channel enc, also one another reader dequeued
 * (weak: host tests link the encoder alone) */
extern int OpenIMP_P1_EncoderFrame(int channel, void **frame, int enc, uint32_t wait_ms) __attribute__((weak));
extern void OpenIMP_P1_EncoderReset(int enc) __attribute__((weak));
extern int OpenIMP_P1_FrameOverlay(int channel, void *frame, void (*draw)(int channel, void *frame)) __attribute__((weak));
#define P2_FS_TRY_FRAME(chn, frame) OpenIMP_T40_FrameSource_TryGetFrame((chn), (frame))
#elif defined(PLATFORM_T41)
/* The encoder is a consumer of the capture queue: it does not go through the
 * application frame depth of IMP_FrameSource_GetFrame (weak: host tests stub
 * only IMP_FrameSource_GetFrame). */
extern int OpenIMP_FrameSource_ConsumerGetFrame(int channel, void **frame)
    __attribute__((weak));
/* #2306: as on T40 */
extern int OpenIMP_P1_EncoderFrame(int channel, void **frame, int enc, uint32_t wait_ms) __attribute__((weak));
extern void OpenIMP_P1_EncoderReset(int enc) __attribute__((weak));
extern int OpenIMP_P1_FrameOverlay(int channel, void *frame, void (*draw)(int channel, void *frame)) __attribute__((weak));
static inline int p2_fs_try_frame(int chn, void **frame, int enc)
{
    if (OpenIMP_P1_EncoderFrame)
        return OpenIMP_P1_EncoderFrame(chn, frame, enc, 1000u);
    return OpenIMP_FrameSource_ConsumerGetFrame
        ? OpenIMP_FrameSource_ConsumerGetFrame(chn, frame)
        : IMP_FrameSource_GetFrame(chn, frame);
}
#define P2_FS_TRY_FRAME(chn, frame) p2_fs_try_frame((chn), (frame), p2_fs_reader(ch, channel))
/* a JPEG channel off the video fan-out reads single frames: no slot */
#define p2_fs_reader(ch, i) ((ch)->codec_type == IMP_ENC_TYPE_JPEG ? -1 : (i))
#else
#define P2_FS_TRY_FRAME(chn, frame) IMP_FrameSource_GetFrame((chn), (frame))
#endif

/* API argument checks: the answer is the same as ever (-1 from the caller),
 * but a bad handle now leaves a rate-limited line naming the entry point. */
static int p2_valid_group_at(int group, const char *function)
{
    if (group >= 0 && group < P2_MAX_GROUPS)
        return 1;
    IMP_LOG_LIMITED(LOG_ERR, "Encoder", "%s: invalid group %d (0..%d)",
                    function, group, P2_MAX_GROUPS - 1);
    return 0;
}

static int p2_valid_channel_at(int channel, const char *function)
{
    if (channel >= 0 && channel < P2_MAX_CHANNELS)
        return 1;
    IMP_LOG_LIMITED(LOG_ERR, "Encoder", "%s: invalid channel %d (0..%d)",
                    function, channel, P2_MAX_CHANNELS - 1);
    return 0;
}

#define p2_valid_group(group) p2_valid_group_at((group), __func__)
#define p2_valid_channel(channel) p2_valid_channel_at((channel), __func__)

/* Entry-point error codes.  T41 1.2.6 imp_encoder.c.o returns 0x8004xxxx
 * codes (addresses at the users below); the other SoCs keep -1.  A refusal
 * the vendor does not have (NULL output pointer, closing channel, ...)
 * stays -1 on every SoC (docs/OPENIMP_BEYOND_VENDOR.md). */
#if defined(PLATFORM_T41)
#define P2_EC_CHN    ((int)0x80040001u) /* channel >= 8 (RegisterChn: or group >= 6) */
#define P2_EC_GRP    ((int)0x80040002u) /* group >= 6, bad argument value */
#define P2_EC_EXIST  ((int)0x80040004u) /* channel already created */
#define P2_EC_NOCHN  ((int)0x80040008u) /* channel / group not created */
#define P2_EC_NULL   ((int)0x80040010u) /* NULL argument the vendor tests */
#define P2_EC_NOREG  ((int)0x80040020u) /* channel not registered */
#define P2_EC_PARAM  ((int)0x80040040u) /* bad parameter / codec refused */
#define P2_EC_REG    ((int)0x80040080u) /* channel already registered */
#define P2_EC_NOSTRM ((int)0x80044000u) /* no stream in the queue */
#define P2_EC_IVDC   ((int)0x80042000u) /* CreateChn: misc-ivdc open / ioctl failed */
#define P2_EC_CODEC  ((int)0x80048008u) /* CreateChn: channel_encoder_init_avpu failed */
#else
#define P2_EC_CHN    (-1)
#define P2_EC_GRP    (-1)
#define P2_EC_EXIST  (-1)
#define P2_EC_NOCHN  (-1)
#define P2_EC_NULL   (-1)
#define P2_EC_NOREG  (-1)
#define P2_EC_PARAM  (-1)
#define P2_EC_REG    (-1)
#define P2_EC_NOSTRM (-1)
#define P2_EC_IVDC   (-1)
#define P2_EC_CODEC  (-1)
#endif

#if defined(PLATFORM_T40) || defined(PLATFORM_T41)
/* #2383: GOP control modes the vendor codec takes. CreateChn and the
 * encoder-thread glue map SMARTP (0xfe) to DEFAULT (T41 1.2.6
 * channel_encoder_init_avpu 0x30c8-0x30e4, imp_encoder.c.o 0x1e08-0x1e20;
 * T40 1.3.1 channel_encoder_init 0x2310-0x232c, 0x11a4-0x11c8), and
 * AL_Codec_Encode_ValidateGopParam (lib_codec.c.o 0x7c-0xac, T40 and T41)
 * refuses every mode but 2 (DEFAULT), 4 (PYRAMIDAL) and 16 with -1.
 * OpenIMP codes DEFAULT (I/P) for all accepted modes (docs/FEATURE_MATRIX.md). */
static int p2_t4x_gop_mode_ok(uint32_t mode)
{
    if (mode == (uint32_t)IMP_ENC_GOP_CTRL_MODE_SMARTP)
        mode = (uint32_t)IMP_ENC_GOP_CTRL_MODE_DEFAULT;
    return mode == 2u || mode == 4u || mode == 16u;
}
#endif

/* channel number, then "created" (unlocked read, as the vendor): 0 or the
 * code above */
static int p2_chn_code_at(int channel, const char *function)
{
    if (!p2_valid_channel_at(channel, function))
        return P2_EC_CHN;
    return p2_channels[channel].created ? 0 : P2_EC_NOCHN;
}
#define p2_chn_code(channel) p2_chn_code_at((channel), __func__)

#if defined(PLATFORM_T41)
/* T41 1.2.6 libimp: the rate-control calls return 0x80040001 for a channel
 * number >= 8 and 0x80040008 for a channel that was not created (checked on
 * .32 with the vendor libimp, tools/rctest); a frame rate with a zero part
 * is refused with 0x80040010 before the channel is looked at. */
#define P2_T41_ERR_CHN   ((int)0x80040001u)
#define P2_T41_ERR_NOCHN ((int)0x80040008u)
#define P2_T41_ERR_PARAM ((int)0x80040010u)
#define P2_T41_ERR_PARAM_2 ((int)0x80040002u)

static int p2_t41_chn_check(int channel)
{
    if (channel < 0 || channel >= P2_MAX_CHANNELS) {
        IMP_LOG_LIMITED(LOG_ERR, "Encoder", "%s: invalid channel %d (0..%d)",
                        __func__, channel, P2_MAX_CHANNELS - 1);
        return P2_T41_ERR_CHN;
    }
    if (!p2_channels[channel].created)
        return P2_T41_ERR_NOCHN;
    return 0;
}

/* the AL layer clamps a QP window: max to 0..51, min >= 0, min <= max */
static void p2_t41_clamp_bounds(int *minimum, int *maximum)
{
    if (*maximum < 0) *maximum = 0;
    if (*maximum > 51) *maximum = 51;
    if (*minimum < 0) *minimum = 0;
    if (*minimum > *maximum) *minimum = *maximum;
}

#endif

#if defined(PLATFORM_T41) || defined(PLATFORM_T40)
/* Keep the read-back of before the first RC setter call until the next
 * picture went through the encoder (vendor: pending value). */
static void p2_t41_rb_hold(int channel)
{
    P2EncoderChannel *ch = &p2_channels[channel];

    if (!ch->rb_hold) {
        ch->rb_rc = ch->attr.rcAttr;
        ch->rb_gop = ch->attr.gopAttr;
        ch->rb_hold = 1;
    }
}
#endif


#if defined(PLATFORM_T41) || defined(PLATFORM_T40) || defined(PLATFORM_T31)
/* vendor imp_isp is_isp_day (1, cleared by SetISPRunningMode,
 * src/t40/openimp_p3_controls.c; weak there, so either object links alone;
 * T31: set by src/isp/isp_tseries.c as vendor 1.1.6 0x9ebdc) */
int openimp_t4x_is_isp_day __attribute__((weak)) = 1;
#endif
#if defined(PLATFORM_T41) || defined(PLATFORM_T40)

/* Vendor encoder_get_fps_mask (T40 1.3.1 / T41 1.2.6): the glue runs
 * before a picture when the pending GOP length or same-scene count differs
 * from the active one (or the rate changed), calls SetGopParam and then
 * AL_Codec_Encode_RestartGop: an IDR on that picture, the GOP counted from
 * it (#485).  Active = the value before the pending change. */
static void p2_t4x_gop_restart_if(P2EncoderChannel *ch, uint32_t length,
                                  uint32_t same_scene)
{
    const IMPEncoderGopAttr *active = ch->rb_hold ? &ch->rb_gop
                                                  : &ch->attr.gopAttr;

    if (length != active->uGopLength ||
        same_scene != active->uMaxSameSenceCnt)
        __atomic_store_n(&ch->gop_restart, 1, __ATOMIC_RELEASE);
}
#endif

#if defined(PLATFORM_T41) || defined(PLATFORM_T40) || defined(PLATFORM_T31)
/* Vendor do_day_night_change (T40 1.3.1 imp_encoder line 0x2d8, T41 1.2.6
 * line 899, in the picture path before the encode): a picture whose eight
 * chroma samples are all 0x80 is "night" (0), any other "day" (1).  When
 * that differs from the channel state and equals is_isp_day, the state
 * follows and the GOP restarts (#484).  NV12, pitch ALIGN16(width), chroma
 * after ALIGN16(height) luma rows, as the vendor reads it. */
static int p2_t4x_picture_is_day(const P2SyntheticFrame *frame)
{
    uint32_t pitch, luma;
    int32_t quarter;
    const uint8_t *uv;

    if (!frame || !frame->virtual_address || !frame->width ||
        !frame->height)
        return 1;
    pitch = (frame->width + 15u) & ~15u;
    luma = ((frame->height + 15u) & ~15u) * pitch;
    if (frame->size && frame->size < luma + luma / 2u)
        return 1;               /* not an ALIGN16 NV12 buffer: no read */
    uv = (const uint8_t *)(uintptr_t)(frame->virtual_address + luma);
    quarter = (int32_t)luma / 4;
    if (uv[0] == 0x80u && uv[0xe1] == 0x80u && uv[pitch / 2u] == 0x80u &&
        uv[pitch / 2u + 0x147u] == 0x80u && uv[quarter] == 0x80u &&
        uv[quarter + 0x1a4] == 0x80u && uv[luma / 2u - 0xe0u] == 0x80u)
        return uv[luma / 2u - 1u] != 0x80u;
    return 1;
}

static void p2_t4x_restart_gop(int channel, P2EncoderChannel *ch,
                               const void *frame)
{
    int day = p2_t4x_picture_is_day((const P2SyntheticFrame *)frame);
    int restart = 0;

    if (ch->dn_is_day != day &&
        __atomic_load_n(&openimp_t4x_is_isp_day, __ATOMIC_RELAXED) == day) {
        ch->dn_is_day = day;
        IMP_LOG_INFO("Encoder", "do_day_night_change: chn %d is_day=%d",
                     channel, day);
        restart = 1;
    }
    if (__atomic_exchange_n(&ch->gop_restart, 0, __ATOMIC_ACQ_REL))
        restart = 1;
    if (restart)
        (void)AL_Codec_Encode_RestartGop(ch->codec);
}
#endif

/* A NULL out/attr pointer of an API call: one limited line, then -1. */
static int p2_null_arg(const char *function, const void *pointer)
{
    if (pointer)
        return 0;
    IMP_LOG_LIMITED(LOG_ERR, "Encoder", "%s: NULL argument", function);
    return 1;
}

static int p2_cell_equal(const IMPCell *a, const IMPCell *b)
{
    return a->deviceID == b->deviceID && a->groupID == b->groupID &&
           a->outputID == b->outputID;
}

/* A bound destination is device + group: the vendor system_unbind /
 * system_get_bind_src look both modules up with get_module(device, group)
 * and never read the outputID (T31 1.1.6 sys_core.c.o +0xa58, +0xbf0, #2345). */
static int p2_cell_same_group(const IMPCell *a, const IMPCell *b)
{
    return a->deviceID == b->deviceID && a->groupID == b->groupID;
}

static int p2_find_source_channel(int encoder_group)
{
    IMPCell cursor = { DEV_ID_ENC, encoder_group, 0 };
    int depth;

    for (depth = 0; depth < P2_MAX_BINDS; depth++) {
        int i;
        int found = 0;

        if (cursor.deviceID == DEV_ID_FS)
            return cursor.groupID;
        for (i = 0; i < P2_MAX_BINDS; i++) {
            if (p2_binds[i].active &&
                p2_cell_same_group(&p2_binds[i].destination, &cursor)) {
                cursor = p2_binds[i].source;
                found = 1;
                break;
            }
        }
        if (!found)
            break;
    }
    return encoder_group;
}

/* First OSD group on the bind path from this encoder group back to its
 * FrameSource; p2_find_source_channel() walks through it transparently. */
static int p2_find_osd_group(int encoder_group)
{
    IMPCell cursor = { DEV_ID_ENC, encoder_group, 0 };
    int depth;

    for (depth = 0; depth < P2_MAX_BINDS; depth++) {
        int i;
        int found = 0;

        if (cursor.deviceID == DEV_ID_OSD)
            return cursor.groupID;
        if (cursor.deviceID == DEV_ID_FS)
            break;
        for (i = 0; i < P2_MAX_BINDS; i++) {
            if (p2_binds[i].active &&
                p2_cell_same_group(&p2_binds[i].destination, &cursor)) {
                cursor = p2_binds[i].source;
                found = 1;
                break;
            }
        }
        if (!found)
            break;
    }
    return -1;
}

static uint32_t p2_attr_codec_type(const IMPEncoderCHNAttr *attr)
{
#if defined(PLATFORM_T23) || defined(PLATFORM_T30)
    switch (attr->encAttr.enType) {
    case PT_JPEG:
        return IMP_ENC_TYPE_JPEG;
    case PT_H265:
        return IMP_ENC_TYPE_HEVC;
    case PT_H264:
    default:
        return IMP_ENC_TYPE_AVC;
    }
#else
    return (((uint32_t)attr->encAttr.profile) >> 24) & 0xffu;
#endif
}

static uint32_t p2_attr_profile(const IMPEncoderCHNAttr *attr)
{
#if defined(PLATFORM_T23) || defined(PLATFORM_T30)
    uint32_t codec_type = p2_attr_codec_type(attr);

    if (codec_type == IMP_ENC_TYPE_JPEG)
        return IMP_ENC_PROFILE_JPEG;
    if (codec_type == IMP_ENC_TYPE_HEVC)
        return IMP_ENC_PROFILE_HEVC_MAIN;
    switch (attr->encAttr.profile) {
    case 2:
    case IMP_ENC_AVC_PROFILE_IDC_HIGH:
        return IMP_ENC_PROFILE_AVC_HIGH;
    case 1:
    case IMP_ENC_AVC_PROFILE_IDC_MAIN:
        return IMP_ENC_PROFILE_AVC_MAIN;
    default:
        return IMP_ENC_PROFILE_AVC_BASELINE;
    }
#else
    return (uint32_t)attr->encAttr.profile;
#endif
}

static uint32_t p2_attr_width(const IMPEncoderCHNAttr *attr)
{
#if defined(PLATFORM_T23) || defined(PLATFORM_T30)
    return attr->encAttr.picWidth;
#else
    return attr->encAttr.maxPicWidth;
#endif
}

static uint32_t p2_attr_height(const IMPEncoderCHNAttr *attr)
{
#if defined(PLATFORM_T23) || defined(PLATFORM_T30)
    return attr->encAttr.picHeight;
#else
    return attr->encAttr.maxPicHeight;
#endif
}

#if defined(PLATFORM_T41)
/* IDR distance of the first picture of a channel (T41 glue, #475) */
static uint32_t p2_t41_create_distance(const IMPEncoderCHNAttr *attr)
{
    uint32_t num = attr->rcAttr.outFrmRate.frmRateNum;
    uint32_t den = attr->rcAttr.outFrmRate.frmRateDen;

    /* #2421: a length the vendor validates to 1 codes all intra */
    return t41_vendor_codec_distance(
        t41_vendor_start_gop(attr->gopAttr.uGopLength, num, den, num, den),
        attr->gopAttr.uMaxSameSenceCnt, num, den);
}

/* GOP a run-time setter leaves in effect (SetChnGopAttr / SetChnGopLength,
 * #475): a changed length takes the one-second-added glue, an unchanged one
 * the first-picture glue; then the ValidateGopParam rounding.  readback: the
 * length GetChnGopAttr gives from the next picture on (#2422) */
static uint32_t p2_t41_set_distance(const P2EncoderChannel *ch, uint32_t length,
                                    uint32_t same_scene, uint32_t *readback)
{
    uint32_t num = ch->attr.rcAttr.outFrmRate.frmRateNum;
    uint32_t den = ch->attr.rcAttr.outFrmRate.frmRateDen;
    /* active length: the one before the pending change (read-back hold) */
    uint32_t active = ch->rb_hold ? ch->rb_gop.uGopLength
                                  : ch->attr.gopAttr.uGopLength;
    uint32_t g = length != active
        ? t41_vendor_set_gop(length, num, den)
        : t41_vendor_start_gop(length, num, den, num, den);

    *readback = t41_vendor_codec_length(g, same_scene, num, den);
    return t41_vendor_codec_distance(g, same_scene, num, den);
}
#endif

static uint32_t p2_attr_gop_length(const IMPEncoderCHNAttr *attr)
{
#if defined(PLATFORM_T23) || defined(PLATFORM_T30)
    return attr->rcAttr.maxGop;
#elif defined(PLATFORM_T40)
    /* the IDR distance the vendor encoder runs with from the first picture
     * on: CreateChn GOP in whole seconds (rounded down), then the
     * AL_Codec_Encode_ValidateGopParam rounding (#455) */
    {
        uint32_t num = attr->rcAttr.outFrmRate.frmRateNum;
        uint32_t den = attr->rcAttr.outFrmRate.frmRateDen;

        return t40_vendor_idr_distance(
            t40_vendor_start_gop(attr->gopAttr.uGopLength, num, den),
            attr->gopAttr.uMaxSameSenceCnt, num, den);
    }
#elif defined(PLATFORM_T41)
    /* T41 1.2.6 glue (#475): the first picture keeps the GOP in float
     * seconds (not floored), ValidateGopParam rounds the IDR distance up
     * to a multiple of the rate: GOP 25 at 20 fps -> IDR every 40 */
    return p2_t41_create_distance(attr);
#elif defined(PLATFORM_T31)
    /* #604: vendor 1.1.6 codes an IDR every uGopLength * uMaxSameSenceCnt
     * pictures rounded up to whole seconds of the rate (ValidateGopParam,
     * t31_vendor_hwrc.h): GOP 25 at 15 fps -> 30 */
    return t31_vendor_idr_distance(attr->gopAttr.uGopLength,
                                   attr->gopAttr.uMaxSameSenceCnt,
                                   attr->rcAttr.outFrmRate.frmRateNum,
                                   attr->rcAttr.outFrmRate.frmRateDen);
#else
    return attr->gopAttr.uGopLength;
#endif
}

static uint32_t p2_attr_bitrate_kbps(const IMPEncoderCHNAttr *attr)
{
#if defined(PLATFORM_T23) || defined(PLATFORM_T30)
    switch (attr->rcAttr.attrRcMode.rcMode) {
    case IMP_ENC_RC_MODE_CBR:
        return p2_attr_codec_type(attr) == IMP_ENC_TYPE_HEVC
            ? attr->rcAttr.attrRcMode.attrH265Cbr.outBitRate
            : attr->rcAttr.attrRcMode.attrH264Cbr.outBitRate;
    case IMP_ENC_RC_MODE_VBR:
    case IMP_ENC_RC_MODE_SMART:
        return p2_attr_codec_type(attr) == IMP_ENC_TYPE_HEVC
            ? attr->rcAttr.attrRcMode.attrH265Vbr.maxBitRate
            : attr->rcAttr.attrRcMode.attrH264Vbr.maxBitRate;
    default:
        return 0;
    }
#else
    switch (attr->rcAttr.attrRcMode.rcMode) {
    case IMP_ENC_RC_MODE_CBR:
        return attr->rcAttr.attrRcMode.attrCbr.uTargetBitRate;
    case IMP_ENC_RC_MODE_VBR:
        return attr->rcAttr.attrRcMode.attrVbr.uTargetBitRate;
    case IMP_ENC_RC_MODE_CAPPED_VBR:
        return attr->rcAttr.attrRcMode.attrCappedVbr.uTargetBitRate;
    case IMP_ENC_RC_MODE_CAPPED_QUALITY:
        return attr->rcAttr.attrRcMode.attrCappedQuality.uTargetBitRate;
    default:
        return 0;
    }
#endif
}

/* The codec's rate control knows FixQP, CBR and VBR (HW_RC_MODE_*).  It
 * read any other rcMode as CBR, so CappedVBR/CappedQuality (T31/T40/T41)
 * and SMART (T21/T23/T30) channels were created as CBR.  Map them to VBR,
 * which carries the same target/max bitrate and QP fields (the attr structs
 * share the VBR layout) and is what SetChnAttrRcMode already does at run
 * time.  Returns the HW mode, or -1 for a mode with no counterpart.
 *
 * T31/T40/T41: the OEM library runs CappedVBR and CappedQuality on its VBR
 * rate controller plus a PSNR cap (libimp 1.1.6 / 1.3.1 / 1.2.6, see
 * AL_Codec_Encode_SetRcQualityCap); OpenIMP runs the ported Allegro core in
 * the same modes.
 * The mode itself is kept (GetChnAttrRcMode returns it, as the OEM
 * library returns the stored attribute). */
#if defined(PLATFORM_T40) || defined(PLATFORM_T41)
/* Runtime marker: CappedVBR / CappedQuality run their own OEM rate control
 * (the Allegro core in CappedVBR/CappedQuality mode with the uMaxPSNR cap,
 * as T40 libimp 1.3.1 / T41 1.2.6), not the plain VBR controller.  Replaces
 * OpenIMP_Cap_CappedRcAsVbr (emulation) of earlier builds. */
__attribute__((visibility("default"))) const int OpenIMP_Cap_CappedRc = 1;
#endif

/* Runtime markers for streamers (gate features on the symbol, not on the SoC):
 * OpenIMP_Cap_EncRoi   bit 0 = SetChnRoiAttr really changes the encoded QP,
 *                      bit 1 = only under CBR/VBR (was T41 before the FixQP fix; no SoC sets it now).
 * OpenIMP_Cap_AutoZoom 1 = IMP_ISP_Tuning_SetAutoZoom works (T41: at start and
 *                      live on ch1 up to 768x432, larger via channel restart;
 *                      T40 (open-tx-isp claude/t40-autozoom and later): at
 *                      start and live on every output, window >= output). */
#if defined(PLATFORM_T40)
__attribute__((visibility("default"))) const int OpenIMP_Cap_EncRoi = 1;
__attribute__((visibility("default"))) const int OpenIMP_Cap_AutoZoom = 1;
#elif defined(PLATFORM_T41)
__attribute__((visibility("default"))) const int OpenIMP_Cap_EncRoi = 1;
__attribute__((visibility("default"))) const int OpenIMP_Cap_AutoZoom = 1;
#endif

enum { /* HW_RC_MODE_* in hw_encoder.h, as codec_param_read_rc_mode reads */
    HW_RC_MODE_FIXQP = 0,
    HW_RC_MODE_CBR = 1,
    HW_RC_MODE_VBR = 2,
};

static int p2_codec_rc_mode(const IMPEncoderCHNAttr *attr, int channel)
{
    int mode = (int)attr->rcAttr.attrRcMode.rcMode;
    const char *name;

    switch (mode) {
    case IMP_ENC_RC_MODE_FIXQP:
        return HW_RC_MODE_FIXQP;
    case IMP_ENC_RC_MODE_CBR:
        return HW_RC_MODE_CBR;
    case IMP_ENC_RC_MODE_VBR:
        return HW_RC_MODE_VBR;
#if defined(PLATFORM_T23) || defined(PLATFORM_T30)
    case IMP_ENC_RC_MODE_SMART:
        name = "SMART";
        break;
#else
    case IMP_ENC_RC_MODE_CAPPED_VBR:
        name = "CappedVBR";
        break;
    case IMP_ENC_RC_MODE_CAPPED_QUALITY:
        name = "CappedQuality";
        break;
#endif
    default:
        IMP_LOG_ERR("Encoder",
                    "CreateChn(%d): rate-control mode %d is not supported\n",
                    channel, mode);
        return -1;
    }
#if defined(PLATFORM_T31) || defined(PLATFORM_T40) || defined(PLATFORM_T41)
    if (mode == IMP_ENC_RC_MODE_CAPPED_VBR ||
        mode == IMP_ENC_RC_MODE_CAPPED_QUALITY) {
        IMP_LOG_INFO("Encoder",
                     "CreateChn(%d): rate-control mode %s runs as VBR with "
                     "a PSNR cap of %u dB\n", channel, name,
                     (unsigned int)attr->rcAttr.attrRcMode.attrCappedVbr.uMaxPSNR);
        return HW_RC_MODE_VBR;
    }
#endif
    IMP_LOG_WARN("Encoder",
                 "CreateChn(%d): rate-control mode %s is emulated by VBR "
                 "(no native %s rate control, no PSNR/quality cap)\n",
                 channel, name, name);
    return HW_RC_MODE_VBR;
}

/* Clamps *value into [lo, hi]; a value outside is reported (the channel is
 * still created, as with the stock library, which takes the attributes as
 * given). */
static int p2_rc_clamp(int channel, const char *name, int *value, int lo,
                       int hi)
{
    if (*value >= lo && *value <= hi)
        return 0;
    IMP_LOG_WARN("Encoder",
                 "CreateChn(%d): rate-control %s %d is outside %d..%d, "
                 "using %d\n", channel, name, *value, lo, hi,
                 *value < lo ? lo : hi);
    *value = *value < lo ? lo : hi;
    return 1;
}

static const char *p2_rc_mode_name(unsigned int mode)
{
    switch (mode) {
    case IMP_ENC_RC_MODE_FIXQP: return "FixQP";
    case IMP_ENC_RC_MODE_CBR: return "CBR";
    case IMP_ENC_RC_MODE_VBR: return "VBR";
#if defined(PLATFORM_T23) || defined(PLATFORM_T30)
    case IMP_ENC_RC_MODE_SMART: return "SMART";
#else
    case IMP_ENC_RC_MODE_CAPPED_VBR: return "CappedVBR";
    case IMP_ENC_RC_MODE_CAPPED_QUALITY: return "CappedQuality";
#endif
    default: return "?";
    }
}

#if defined(PLATFORM_T40) || defined(PLATFORM_T41) || defined(PLATFORM_T31)
static int p2_t40_auto_initial_qp(const IMPEncoderCHNAttr *attr,
                                  uint32_t codec_type, uint32_t bitrate,
                                  uint32_t fps_num, uint32_t fps_den,
                                  int min_qp, int max_qp)
{
    return t40_vendor_initial_qp(
        bitrate, fps_num && fps_den ? fps_num / fps_den : 25u,
        (uint64_t)p2_attr_width(attr) * p2_attr_height(attr),
        codec_type == IMP_ENC_TYPE_HEVC, min_qp, max_qp);
}
#endif

static void p2_codec_params(unsigned char *params, const IMPEncoderCHNAttr *attr,
                            int hw_rc_mode, int channel)
{
    uint32_t profile = p2_attr_profile(attr);
    uint32_t codec_type = p2_attr_codec_type(attr);
    uint32_t fps_num = attr->rcAttr.outFrmRate.frmRateNum;
    uint32_t fps_den = attr->rcAttr.outFrmRate.frmRateDen;
    uint32_t bitrate_kbps = p2_attr_bitrate_kbps(attr);
    uint32_t bitrate = (bitrate_kbps > 0xffffffffu / 1000u
                        ? 0xffffffffu / 1000u : bitrate_kbps) * 1000u;
    int qp = 26;
    int min_qp = 15;
    int max_qp = 45;

    p2_startup_trace("openimp/P2 startup: codec params defaults begin\n");
    AL_Codec_Encode_SetDefaultParam(params);
    p2_startup_trace("openimp/P2 startup: codec params defaults done\n");
    *(uint16_t *)(params + 0x08) = (uint16_t)p2_attr_width(attr);
    *(uint16_t *)(params + 0x0a) = (uint16_t)p2_attr_height(attr);
    *(uint16_t *)(params + 0x0c) = (uint16_t)p2_attr_width(attr);
    *(uint16_t *)(params + 0x0e) = (uint16_t)p2_attr_height(attr);
    *(uint32_t *)(params + 0x20) = profile;
    *(uint32_t *)(params + 0x6c) = (uint32_t)hw_rc_mode;
    {
        uint16_t frame_rate, clk_ratio;

        p2_fps_to_al(fps_num, fps_den, &frame_rate, &clk_ratio);
        *(uint16_t *)(params + 0x78) = frame_rate;
        *(uint16_t *)(params + 0x7a) = clk_ratio;
    }
    *(uint32_t *)(params + 0x7c) = bitrate;
    *(uint32_t *)(params + 0xb0) = p2_attr_gop_length(attr);

#if defined(PLATFORM_T23) || defined(PLATFORM_T30)
    if (attr->rcAttr.attrRcMode.rcMode == IMP_ENC_RC_MODE_FIXQP) {
        qp = codec_type == IMP_ENC_TYPE_HEVC
            ? (int)attr->rcAttr.attrRcMode.attrH265FixQp.qp
            : (int)attr->rcAttr.attrRcMode.attrH264FixQp.qp;
    } else if (attr->rcAttr.attrRcMode.rcMode == IMP_ENC_RC_MODE_CBR) {
        if (codec_type == IMP_ENC_TYPE_HEVC) {
            min_qp = (int)attr->rcAttr.attrRcMode.attrH265Cbr.minQp;
            max_qp = (int)attr->rcAttr.attrRcMode.attrH265Cbr.maxQp;
        } else {
            min_qp = (int)attr->rcAttr.attrRcMode.attrH264Cbr.minQp;
            max_qp = (int)attr->rcAttr.attrRcMode.attrH264Cbr.maxQp;
        }
        qp = (min_qp + max_qp) / 2;
    } else {
        if (codec_type == IMP_ENC_TYPE_HEVC) {
            min_qp = (int)attr->rcAttr.attrRcMode.attrH265Vbr.minQp;
            max_qp = (int)attr->rcAttr.attrRcMode.attrH265Vbr.maxQp;
        } else {
            min_qp = (int)attr->rcAttr.attrRcMode.attrH264Vbr.minQp;
            max_qp = (int)attr->rcAttr.attrRcMode.attrH264Vbr.maxQp;
        }
        qp = (min_qp + max_qp) / 2;
    }
#else
    if (attr->rcAttr.attrRcMode.rcMode == IMP_ENC_RC_MODE_FIXQP) {
        qp = attr->rcAttr.attrRcMode.attrFixQp.iInitialQP;
    } else if (attr->rcAttr.attrRcMode.rcMode == IMP_ENC_RC_MODE_CBR) {
        qp = attr->rcAttr.attrRcMode.attrCbr.iInitialQP;
        min_qp = attr->rcAttr.attrRcMode.attrCbr.iMinQP;
        max_qp = attr->rcAttr.attrRcMode.attrCbr.iMaxQP;
    } else {
        qp = attr->rcAttr.attrRcMode.attrVbr.iInitialQP;
        min_qp = attr->rcAttr.attrRcMode.attrVbr.iMinQP;
        max_qp = attr->rcAttr.attrRcMode.attrVbr.iMaxQP;
    }
#endif
    if (codec_type == IMP_ENC_TYPE_JPEG) {
        /* the JPEG quality (1..100) reaches the encoder through its own
         * setter; the H.264 style QP fields are only filled in here */
        if (qp < 1)
            qp = 25;
        if (qp < 1 || qp > 51)
            qp = 26;
        min_qp = qp;
        max_qp = qp;
    } else {


        if (attr->rcAttr.attrRcMode.rcMode == IMP_ENC_RC_MODE_FIXQP) {
            (void)p2_rc_clamp(channel, "qp", &qp, 1, 51);
            min_qp = qp;
            max_qp = qp;
        } else {
            (void)p2_rc_clamp(channel, "minQp", &min_qp, 1, 51);
            (void)p2_rc_clamp(channel, "maxQp", &max_qp, 1, 51);
            /* the initial QP is derived (or given) inside the range */
#if defined(PLATFORM_T40)
            if (qp < 0)
                qp = p2_t40_auto_initial_qp(attr, codec_type, bitrate,
                                            fps_num, fps_den,
                                            min_qp, max_qp);
#elif defined(PLATFORM_T41)
            /* T41 1.2.6 AL_Common_Encoder_ComputeRCParam (0xdb880) /
             * GetInitialQP (0xdb798): the same bits-per-pixel table as the
             * T40.  CBR only: its controller starts from this I QP. */
            if (qp < 0 &&
                attr->rcAttr.attrRcMode.rcMode == IMP_ENC_RC_MODE_CBR)
                qp = p2_t40_auto_initial_qp(attr, codec_type, bitrate,
                                            fps_num, fps_den,
                                            min_qp, max_qp);
#elif defined(PLATFORM_T31)
            /* #604: T31 1.1.6 AL_Common_Encoder_ComputeRCParam (0x449dc):
             * iInitialQP -1 takes the T40 bits-per-pixel table (rodata
             * 0xe27e0, AVC / +0x120 HEVC, rows equal), vendor capture CBR
             * 1080p 1000 kbit 15 fps: first IDR QP 40 (H.264) / 33 (H.265),
             * 360p 384 kbit: 28.  CBR only so far (device-proven). */
            if (qp < 0 &&
                attr->rcAttr.attrRcMode.rcMode == IMP_ENC_RC_MODE_CBR)
                qp = p2_t40_auto_initial_qp(attr, codec_type, bitrate,
                                            fps_num, fps_den,
                                            min_qp, max_qp);
#endif
            if (qp < 1 || qp > 51)
                qp = 26;
            if (min_qp > max_qp)
                IMP_LOG_WARN("Encoder",
                             "CreateChn(%d): rate-control minQp %d is above "
                             "maxQp %d (swapped by the encoder)\n", channel,
                             min_qp, max_qp);
        }
    }
    if (bitrate / 1000u != p2_attr_bitrate_kbps(attr)) {
        IMP_LOG_WARN("Encoder",
                     "CreateChn(%d): rate-control bitrate %u kbps overflows, "
                     "using %u kbps\n", channel, p2_attr_bitrate_kbps(attr),
                     bitrate / 1000u);
    }
    if ((hw_rc_mode == HW_RC_MODE_CBR || hw_rc_mode == HW_RC_MODE_VBR) &&
        codec_type != IMP_ENC_TYPE_JPEG && !bitrate)
        IMP_LOG_WARN("Encoder",
                     "CreateChn(%d): rate-control mode %s with a bitrate of "
                     "0 kbps (the encoder falls back to its default)\n",
                     channel, p2_rc_mode_name(attr->rcAttr.attrRcMode.rcMode));
    if (codec_type != IMP_ENC_TYPE_JPEG &&
        (!fps_num || !fps_den || fps_num > 0xffffu || fps_den > 65u ||
         fps_num > 120u * fps_den))
        IMP_LOG_WARN("Encoder",
                     "CreateChn(%d): rate-control frame rate %u/%u is out of "
                     "range (num 1..65535, den 1..65, at most 120 fps)%s\n",
                     channel, fps_num, fps_den,
                     !fps_num || !fps_den || fps_num > 0xffffu ||
                     fps_den > 65u ? ", clamped" : "");
    *(uint16_t *)(params + 0x84) = (uint16_t)qp;
    *(uint8_t *)(params + 0x86) = (uint8_t)min_qp;
    *(uint16_t *)(params + 0x88) = (uint16_t)max_qp;
    IMP_LOG_INFO("Encoder",
                 "CreateChn(%d): rate control codec=%s mode=%s bitrate=%ukbps "
                 "fps=%u/%u gop=%u qp=%d min=%d max=%d size=%ux%u\n", channel,
                 codec_type == IMP_ENC_TYPE_JPEG ? "JPEG"
                 : codec_type == IMP_ENC_TYPE_HEVC ? "HEVC" : "AVC",
                 p2_rc_mode_name(attr->rcAttr.attrRcMode.rcMode),
                 bitrate / 1000u, *(uint16_t *)(params + 0x78),
                 *(uint16_t *)(params + 0x7a) / 1000u,
                 p2_attr_gop_length(attr), qp, min_qp, max_qp,
                 p2_attr_width(attr), p2_attr_height(attr));
    p2_startup_trace("openimp/P2 startup: codec params done rc=%u bitrate=%u qp=%d/%d/%d\n",
                     (unsigned int)attr->rcAttr.attrRcMode.rcMode,
                     (unsigned int)bitrate, qp, min_qp, max_qp);
}

int EncoderInit(void)
{
    int i;

    p2_startup_trace("openimp/P2 startup: EncoderInit entry initialized=%d\n",
                     p2_initialized);
    pthread_mutex_lock(&p2_state_lock);
    p2_startup_trace("openimp/P2 startup: EncoderInit state lock acquired\n");
    if (!p2_initialized) {
        memset(p2_groups, 0, sizeof(p2_groups));
        memset(p2_channels, 0, sizeof(p2_channels));
        memset(p2_binds, 0, sizeof(p2_binds));
        for (i = 0; i < P2_ALL_CHANNELS; i++) {
            p2_channels[i].group = -1;
            p2_channels[i].source_channel = -1;
            p2_channels[i].max_stream_count = P2_DEFAULT_STREAM_COUNT;
            p2_channels[i].bufshare_chn = -1;
#if !defined(PLATFORM_T40) && !defined(PLATFORM_T41)
            p2_channels[i].pool_id = -1;
#endif
            pthread_mutex_init(&p2_channels[i].lock, NULL);
            openimp_cond_init_mono(&p2_channels[i].jpeg_frame_ready);
            pthread_cond_init(&p2_channels[i].poll_idle, NULL);
            pthread_mutex_init(&p2_channels[i].poll_serial, NULL);
#if defined(PLATFORM_T20) || defined(P2_PUSH)
            /* p2_push_wait (every push build, T21 family included, #1306) and
             * the #1283 ring wait use monotonic deadlines */
            openimp_cond_init_mono(&p2_channels[i].push_cond);
#endif
        }
        p2_initialized = 1;
        p2_startup_trace("openimp/P2 startup: EncoderInit channel locks initialized\n");
    }
    pthread_mutex_unlock(&p2_state_lock);
    p2_startup_trace("openimp/P2 startup: EncoderInit done\n");
    return 0;
}

#if defined(P2_PUSH)
static int p2_push_quiesce(void);
#endif
#if defined(P2_PUSH_SELF)
static void p2_push_self_start(int i);
#endif
#if defined(P2_PUSH)
static int p2_push_codec_ok(const P2EncoderChannel *ch);
#endif

int EncoderExit(void)
{
    int i;

    if (!p2_initialized)
        return 0;
    for (i = P2_ALL_CHANNELS - 1; i >= 0; i--)
        if (p2_channels[i].created)
            return -1;
#if defined(P2_PUSH)
    /* #920 L1: the detached Encoder-N threads touch ch->lock after a kick;
     * let the kicks in flight finish before the locks go */
    if (p2_push_quiesce() != 0) {
        /* #1319 N4: an encode is still running: keep the locks alive */
        p2_trace("openimp/P2: EncoderExit: Encoder-N still busy, "
                 "not tearing down\n");
        return -1;
    }
#endif
    pthread_mutex_lock(&p2_state_lock);
    for (i = 0; i < P2_ALL_CHANNELS; i++) {
        pthread_cond_destroy(&p2_channels[i].jpeg_frame_ready);
        pthread_mutex_destroy(&p2_channels[i].lock);
    }
    p2_initialized = 0;
    pthread_mutex_unlock(&p2_state_lock);
    return 0;
}

/* outputs of a cell, 0 = no such module; not with p2_state_lock held (#2329) */
static int p2_cell_outputs(const IMPCell *cell)
{
    int created;

    if (cell->deviceID != DEV_ID_ENC)
        return openimp_cell_outputs(cell);
    if (cell->groupID < 0 || cell->groupID >= P2_MAX_GROUPS)
        return 0;
    pthread_mutex_lock(&p2_state_lock);
    created = p2_groups[cell->groupID];
    pthread_mutex_unlock(&p2_state_lock);
    return created ? OPENIMP_CELL_OUT_ENC : 0;
}

/* vendor system_bind: -1 for a missing source, a missing destination and an
 * output the source does not have (T31 1.1.6 0x1c228, 0x1c1b0, 0x1c144) */
static int p2_bind_refused(const IMPCell *source, const IMPCell *destination)
{
    int outputs = p2_cell_outputs(source);
    const char *what = !outputs ? "src channel" :
                       !p2_cell_outputs(destination) ? "dst channel" :
                       source->outputID < 0 || source->outputID >= outputs ?
                       "src output" : NULL;

    if (!what)
        return 0;
    IMP_LOG_LIMITED(LOG_ERR, "System", "IMP_System_Bind: invalid %s (%d.%d.%d -> %d.%d.%d)",
                    what, source->deviceID, source->groupID, source->outputID,
                    destination->deviceID, destination->groupID,
                    destination->outputID);
    return -1;
}

int IMP_System_Bind(IMPCell *source, IMPCell *destination)
{
    int i;

    if (!source || !destination)
        return -1;
    EncoderInit();
    if (p2_bind_refused(source, destination) != 0)
        return -1;
    pthread_mutex_lock(&p2_state_lock);
    for (i = 0; i < P2_MAX_BINDS; i++) {
        if (p2_binds[i].active &&
            p2_cell_equal(&p2_binds[i].source, source) &&
            p2_cell_same_group(&p2_binds[i].destination, destination)) {
            pthread_mutex_unlock(&p2_state_lock);
            return 0;
        }
    }
    for (i = 0; i < P2_MAX_BINDS; i++) {
        if (!p2_binds[i].active) {
            p2_binds[i].active = 1;
            p2_binds[i].source = *source;
            p2_binds[i].destination = *destination;
            pthread_mutex_unlock(&p2_state_lock);
            p2_trace("openimp/P2: Bind %d.%d.%d -> %d.%d.%d\n",
                     source->deviceID, source->groupID, source->outputID,
                     destination->deviceID, destination->groupID,
                     destination->outputID);
            return 0;
        }
    }
    pthread_mutex_unlock(&p2_state_lock);
    return -1;
}

int IMP_System_UnBind(IMPCell *source, IMPCell *destination)
{
    int i;

    if (!source || !destination)
        return -1;
    pthread_mutex_lock(&p2_state_lock);
    for (i = 0; i < P2_MAX_BINDS; i++) {
        if (p2_binds[i].active &&
            p2_cell_same_group(&p2_binds[i].source, source) &&
            p2_cell_same_group(&p2_binds[i].destination, destination)) {
            memset(&p2_binds[i], 0, sizeof(p2_binds[i]));
            pthread_mutex_unlock(&p2_state_lock);
            return 0;
        }
    }
    pthread_mutex_unlock(&p2_state_lock);
    /* Not bound: the vendor answers 0 as long as both modules exist
     * (system_unbind ignores the UnBindObserverFromSubject result). */
    return p2_cell_outputs(source) && p2_cell_outputs(destination) ? 0 : -1;
}

int IMP_System_GetBindbyDest(IMPCell *destination, IMPCell *source)
{
    int i;

    if (!source || !destination)
        return -1;
    pthread_mutex_lock(&p2_state_lock);
    for (i = 0; i < P2_MAX_BINDS; i++) {
        if (p2_binds[i].active &&
            p2_cell_same_group(&p2_binds[i].destination, destination)) {
            *source = p2_binds[i].source;
            pthread_mutex_unlock(&p2_state_lock);
            return 0;
        }
    }
    pthread_mutex_unlock(&p2_state_lock);
    return -1;
}

/* T41 1.2.6 0x535c: group >= 6 is 0x80040002 (0x53d4); 0x80040008
 * (0x5488) is "encoder module not initialised", which cannot happen here
 * (EncoderInit below). */
int IMP_Encoder_CreateGroup(int group)
{
    if (!p2_valid_group(group))
        return P2_EC_GRP;
    EncoderInit();
    pthread_mutex_lock(&p2_state_lock);
    p2_groups[group] = 1;
    pthread_mutex_unlock(&p2_state_lock);
    p2_trace("openimp/P2: CreateGroup group=%d\n", group);
    return 0;
}

int IMP_Encoder_DestroyGroup(int group)
{
    int i;

    /* T41 1.2.6 0x54f4: group >= 6 0x80040002 (0x55b0), group not created
     * 0x80040008 (0x567c); a group with registered channels is refused by
     * OpenIMP only (-1) */
    if (!p2_valid_group(group))
        return P2_EC_GRP;
    if (!p2_groups[group])
        return P2_EC_NOCHN;
    for (i = 0; i < P2_MAX_CHANNELS; i++)
        if (p2_channels[i].registered && p2_channels[i].group == group)
            return -1;
    p2_groups[group] = 0;
    return 0;
}

#if defined(PLATFORM_T20) || defined(PLATFORM_T21) || defined(PLATFORM_T30) || \
    defined(PLATFORM_T23)
/* Test hook for the ROI / chroma QP offset path without a streamer that
 * calls the API: OPENIMP_DEBUG_ROI="ch:en,rel,qp,x0,y0,x1,y1;..." (pixel
 * corners as IMPRect p0/p1, region index = position in the list) and
 * OPENIMP_DEBUG_CHROMA_QP="ch:offset", applied after CreateChn. */
static void p2_debug_roi_chroma(int channel)
{
    const char *env = getenv("OPENIMP_DEBUG_ROI");
    int ch, n, v[7];
    uint32_t index = 0;

    while (env && *env && index < 8u) {
        if (sscanf(env, "%d:%d,%d,%d,%d,%d,%d,%d%n", &ch, &v[0], &v[1],
                   &v[2], &v[3], &v[4], &v[5], &v[6], &n) != 8)
            break;
        if (ch == channel) {
            IMPEncoderROICfg roi;

            memset(&roi, 0, sizeof(roi));
            roi.u32Index = index++;
            roi.bEnable = v[0] != 0;
            roi.bRelatedQp = v[1] != 0;
            roi.s32Qp = v[2];
            roi.rect.p0.x = v[3];
            roi.rect.p0.y = v[4];
            roi.rect.p1.x = v[5];
            roi.rect.p1.y = v[6];
            IMP_LOG_INFO("Encoder", "debug ROI ch%d[%u]: %s", channel,
                         roi.u32Index,
                         IMP_Encoder_SetChnROI(channel, &roi) == 0
                             ? "set" : "refused");
        }
        env += n;
        if (*env != ';')
            break;
        env++;
    }
    env = getenv("OPENIMP_DEBUG_CHROMA_QP");
    if (env && sscanf(env, "%d:%d", &ch, &v[0]) == 2 && ch == channel) {
        IMPEncoderH264TransCfg tr;

        memset(&tr, 0, sizeof(tr));
        tr.chroma_qp_index_offset = v[0];
        IMP_LOG_INFO("Encoder", "debug chroma QP offset ch%d %d: %s",
                     channel, v[0],
                     IMP_Encoder_SetH264TransCfg(channel, &tr) == 0
                         ? "set" : "refused");
    }
}
#endif

#if defined(PLATFORM_T31) || defined(PLATFORM_T40) || defined(PLATFORM_T41)
/* CreateChn of a JPEG channel with IMP_Encoder_SetbufshareChn set: where
 * the vendor would fail because the share channel holds no video encoder
 * yet (created later, or itself a JPEG channel), say so.  Nothing is shared
 * either way (see IMP_Encoder_SetbufshareChn), so the creation goes on.
 * The two channel locks are taken one after the other, never nested. */
static void p2_bufshare_check(int channel, const IMPEncoderCHNAttr *attr)
{
    P2EncoderChannel *ch = &p2_channels[channel];
    P2EncoderChannel *other;
    int share, ready;

    if (p2_attr_codec_type(attr) != IMP_ENC_TYPE_JPEG)
        return;
    pthread_mutex_lock(&ch->lock);
    share = ch->bufshare_chn;
    pthread_mutex_unlock(&ch->lock);
    if (share < 0 || share >= P2_MAX_CHANNELS)
        return;
    other = &p2_channels[share];
    pthread_mutex_lock(&other->lock);
    ready = other->created && other->codec_type != (int)IMP_ENC_TYPE_JPEG &&
            share != channel;
    pthread_mutex_unlock(&other->lock);
    if (!ready)
        IMP_LOG_WARN("Encoder", "CreateChn(%d): JPEG channel shares the "
                     "buffers of channel %d, which holds no video encoder "
                     "(the stock libimp fails here: create the video channel "
                     "first); OpenIMP gives the JPEG channel its own and "
                     "goes on", channel, share);
}
#else
#define p2_bufshare_check(channel, attr) ((void)0)
#endif

#if defined(PLATFORM_T31) || defined(PLATFORM_T40) || defined(PLATFORM_T41)
/* AL_Codec_Encode_SetRcParam caps the QPs only at the top (clamp_qp_u32,
 * codec-t40.c), so the usual iInitialQP -1 ("derive") arrives as 0xffffffff
 * and becomes 51 - the frame RC then starts at maxQP.  The OEM copies the
 * attribute verbatim (channel_encoder_set_rc_param 0x7e430, arg1[6].w =
 * arg2[N].w at 0x7e548 / 0x7e584 / 0x7e624) and leaves the clamping to
 * AL_RateCtrl_Init, so -1 never turns into maxQP there.  Same QPs as
 * p2_codec_params gives a new channel: min/max QP into 1..51, an initial QP
 * outside it becomes 26.  Applies to the copy handed to the codec, not to the cached
 * attribute, so GetChnAttrRcMode still returns what the caller set. */
static void p2_normalise_rc_qps(IMPEncoderRcAttr *rc)
{
    int16_t *init_qp, *min_qp, *max_qp;

    switch (rc->attrRcMode.rcMode) {
    case IMP_ENC_RC_MODE_CBR:
        init_qp = &rc->attrRcMode.attrCbr.iInitialQP;
        min_qp = &rc->attrRcMode.attrCbr.iMinQP;
        max_qp = &rc->attrRcMode.attrCbr.iMaxQP;
        break;
    case IMP_ENC_RC_MODE_VBR:
    case IMP_ENC_RC_MODE_CAPPED_VBR:
    case IMP_ENC_RC_MODE_CAPPED_QUALITY:
        /* the capped attributes share the VBR layout up to uMaxPSNR */
        init_qp = &rc->attrRcMode.attrVbr.iInitialQP;
        min_qp = &rc->attrRcMode.attrVbr.iMinQP;
        max_qp = &rc->attrRcMode.attrVbr.iMaxQP;
        break;
    default:
        return;         /* FIXQP and the rest keep their QPs untouched */
    }
    *min_qp = *min_qp < 1 ? 1 : *min_qp > 51 ? 51 : *min_qp;
    *max_qp = *max_qp < 1 ? 1 : *max_qp > 51 ? 51 : *max_qp;
    if (*init_qp < 1 || *init_qp > 51)
        *init_qp = 26;
}
#endif

static int p2_create_chn(int channel, IMPEncoderCHNAttr *attr);

int IMP_Encoder_CreateChn(int channel, IMPEncoderCHNAttr *attr)
{
    P2_STARTUP_MARKER("openimp/P2 marker C0 CreateChn entry\n");
    /* T41 1.2.6 0x666c: channel >= 8 0x80040001 (0x66c4), NULL attr
     * 0x80040010 (0x6758), already created 0x80040004 (0x67d0), in this
     * order and before the attribute tests */
    if (!p2_valid_channel(channel))
        return P2_EC_CHN;
    if (p2_null_arg(__func__, attr))
        return P2_EC_NULL;
#if defined(PLATFORM_T41)
    if (p2_channels[channel].created)
        return P2_EC_EXIST;
#endif
    return p2_create_chn(channel, attr);
}

#if defined(PLATFORM_T23) || defined(PLATFORM_T30)
/* The stream buffer size a channel of the T10 - T30 libraries has: encAttr.bufSize, or with 0 the
 * default CreateChn writes there (#2520): T10 / T20 3.12.0 0x44004-0x4402c w * h * 3 / 2 + 0x1080;
 * T21 1.0.33 0x42b28-0x42b70 and T30 1.0.5 0xab2f0 / 0xac010-0xac050 (w * h * 3 / 2) / n + 0x1080,
 * n = 2 up to 800x600 and for JPEG, else 3; T23 1.3.0 0x4e7c4-0x4e8b0 the same n for every type,
 * + 0x2080, rounded up to 4; in multi-section mode n = 2 up to 1920x1088, else 2.5, also over a given
 * size.  SetStreamBufSize (not in these vendor libraries) goes first. */
static uint32_t p2_legacy_stream_buffer(const P2EncoderChannel *ch,
                                        const IMPEncoderCHNAttr *attr)
{
    uint32_t w = attr->encAttr.picWidth, h = attr->encAttr.picHeight;
    uint32_t bytes = w * h * 3u / 2u;

    if (ch->stream_buf_size != 0u)
        return ch->stream_buf_size;
#if defined(PLATFORM_T23)
    if (ch->ms_section)
        return ((w <= 1920u && h <= 1088u ? bytes / 2u : w * h * 3u / 5u) + 0x2080u + 3u) & ~3u;
#endif
    if (attr->encAttr.bufSize != 0u)
        return attr->encAttr.bufSize;
#if defined(PLATFORM_T20)
    return bytes + 0x1080u;
#else
    {
        uint32_t n = w <= 800u && h <= 600u ? 2u : 3u;

#if defined(PLATFORM_T23)
        return (bytes / n + 0x2080u + 3u) & ~3u;
#else
        if (ch->codec_type == IMP_ENC_TYPE_JPEG)
            n = 2u;
        return bytes / n + 0x1080u;
#endif
    }
#endif
}
#endif

#if defined(P2_SUPERFRM_EPRC)
/* T21 / T23 / T30 super-frame configuration (vendor T30 1.0.5 libimp, T21
 * 1.0.33 0x48fd4 and T23 1.3.0 0x56758 alike; IMP_Encoder_Set/
 * GetSuperFrameCfg -> i264e parameter 13, i264e_super_rc_set/get,
 * i264e_validate_parameters 0x588ec, channel_i264e_encoder_init 0xb7f40,
 * IMP_Encoder_CreateChn 0xbb2b4; camera A/B in audit/t30/b1-all).
 *
 * Start values: mode REENCODE (2), priority BITRATE_FIRST (1); the I
 * threshold is the channel's stream buffer ((size - 0x1080) * 8 bits, the
 * default buffer (w * h * 3 / 2) / div + 0x1080 with div 2 for pictures up
 * to 800x600, else 3), limited to [area * 3 / 50, area * 12 / (w > 800 ? 6
 * : 3)] with area = 16-aligned w * h; P = clip(0xd64925, lo, I / 1.4f), B =
 * clip(0xa4d5ce, lo, P / 1.3f) (floats as the OEM).  640x360: I 942080,
 * P 672914 (the camera read-back).
 *
 * Set: any mode is clipped to 0..2 (NONE, DISCARD, REENCODE), the priority
 * likewise, the I threshold is limited to the stream buffer, the others are
 * stored as given; 0 on success.  JPEG and not created channels: 0 and
 * nothing (the OEM table slot is empty).  The OEM stages the values and the
 * controller takes them with the next picture, so a Get right after a Set
 * shows the old values until then; OpenIMP shows them at once.  The H.264
 * controller takes the limits with the next IDR picture and codes a larger
 * picture again with a higher QP (docs/T30_SUPERFRAME.md; T23: IDR pictures
 * only while the reference ring is shared).  The OEM does not read the mode:
 * DISCARD codes again too; NONE codes nothing again here (as T10 / T20).
 * The vendor i265e keeps the values without using them. */
#if defined(PLATFORM_T23)
#define P2_SUPERFRM_HEAD 0x2080u
#else
#define P2_SUPERFRM_HEAD 0x1080u
#endif
static int32_t p2_t30_clip3(int32_t value, int32_t low, int32_t high)
{
    return value < low ? low : value > high ? high : value;
}

static void p2_superframe_defaults(P2EncoderChannel *ch)
{
    const IMPEncoderCHNAttr *attr = &ch->attr;
    uint32_t w = attr->encAttr.picWidth, h = attr->encAttr.picHeight;
    int32_t area, low, high, i_thr, p_thr, b_thr;

    memset(&ch->superframe, 0, sizeof(ch->superframe));
    if (ch->codec_type == IMP_ENC_TYPE_JPEG || !w || !h)
        return;
    area = (int32_t)(((w + 15u) & ~15u) * ((h + 15u) & ~15u));
    low = area * 3 / 50;
    high = area * 12 / (w < 0x321u ? 3 : 6);
    i_thr = p2_t30_clip3((int32_t)((p2_legacy_stream_buffer(ch, attr) -
                                    P2_SUPERFRM_HEAD) * 8u), low, high);
    p_thr = p2_t30_clip3(14043429, low, (int32_t)((float)i_thr / 1.4f));
    b_thr = p2_t30_clip3(10802638, low, (int32_t)((float)p_thr / 1.3f));
    ch->superframe.superFrmMode = IMP_RC_SUPERFRM_REENCODE;
    ch->superframe.superIFrmBitsThr = (uint32_t)i_thr;
    ch->superframe.superPFrmBitsThr = (uint32_t)p_thr;
    ch->superframe.superBFrmBitsThr = (uint32_t)b_thr;
    ch->superframe.rcPriority = IMP_RC_PRIORITY_BITRATE_FIRST;
}

/* T30: 0 for a channel that is not created, as the OEM; T21 / T23: -1 */
static int p2_superframe_channel(int channel)
{
#if defined(P2_T30_NATIVE)
    return p2_valid_channel(channel) && channel <= 5;
#else
    return p2_valid_channel(channel) && p2_channels[channel].created;
#endif
}

static int p2_superframe_set(int channel,
                                 const IMPEncoderSuperFrmCfg *config)
{
    P2EncoderChannel *ch;
    uint32_t limit;

    if (!p2_superframe_channel(channel) || !config)
        return -1;
    ch = &p2_channels[channel];
    pthread_mutex_lock(&ch->lock);
    if (!ch->created || ch->codec_type == IMP_ENC_TYPE_JPEG) {
        pthread_mutex_unlock(&ch->lock);
        return 0;
    }
    limit = (p2_legacy_stream_buffer(ch, &ch->attr) - P2_SUPERFRM_HEAD) * 8u;
    ch->superframe.superFrmMode = (IMPEncoderSuperFrmMode)p2_t30_clip3(
        (int32_t)config->superFrmMode, 0, 2);
    ch->superframe.superIFrmBitsThr =
        config->superIFrmBitsThr < limit ? config->superIFrmBitsThr : limit;
    ch->superframe.superPFrmBitsThr = config->superPFrmBitsThr;
    ch->superframe.superBFrmBitsThr = config->superBFrmBitsThr;
    ch->superframe.rcPriority = (IMPEncoderRcPriority)p2_t30_clip3(
        (int32_t)config->rcPriority, 0, 2);
    if (ch->codec && ch->codec_type == IMP_ENC_TYPE_AVC)
        (void)AL_Codec_Encode_SetSuperFrame(
            ch->codec,
            ch->superframe.superFrmMode == IMP_RC_SUPERFRM_NONE
                ? P2_HW_SUPERFRM_NONE : P2_HW_SUPERFRM_REENCODE,
            ch->superframe.superIFrmBitsThr, ch->superframe.superPFrmBitsThr);
#if defined(PLATFORM_T23)
    if (openimp_t23_enc_push_superframe(ch->codec, ch->codec_type,
                                        &ch->superframe) != 0) {
        pthread_mutex_unlock(&ch->lock);
        return -1;
    }
#endif
    pthread_mutex_unlock(&ch->lock);
    return 0;
}

static int p2_superframe_get(int channel, IMPEncoderSuperFrmCfg *config)
{
    P2EncoderChannel *ch;

    if (!p2_superframe_channel(channel) || !config)
        return -1;
    ch = &p2_channels[channel];
    pthread_mutex_lock(&ch->lock);
    if (ch->created && ch->codec_type != IMP_ENC_TYPE_JPEG)
        *config = ch->superframe;
    pthread_mutex_unlock(&ch->lock);
    return 0;
}
#endif

/* channel: a public channel or a hidden unbound-encoder slot (P2_YUV_SLOTS) */
#if defined(P2_T30_NATIVE)
/* T30 1.0.5 CreateChn: the GetChnHSkip staging words of a new i264e are the six
 * skip words after i264e_validate_parameters (hskip_t21_validate; T30 keeps
 * maxSameSceneCnt 0..100, docs/T30_HSKIP.md).  i265e: not measured, zero. */
static void p2_t30_hs_created(P2EncoderChannel *ch, const IMPEncoderCHNAttr *attr)
{
    const IMPEncoderAttrHSkip *in = &attr->rcAttr.attrHSkip.hSkipAttr;
    int smart = attr->rcAttr.attrRcMode.rcMode == IMP_ENC_RC_MODE_SMART;
    HSkipAttr a;

    memset(&ch->hs_staged, 0, sizeof(ch->hs_staged));
    if (ch->codec_type != IMP_ENC_TYPE_AVC || !smart)
        return;
    a.type = (uint32_t)in->skipType;
    a.m = (uint32_t)in->m;
    a.n = (uint32_t)in->n;
    a.same = (uint32_t)in->maxSameSceneCnt;
    a.scenecut = (uint32_t)in->bEnableScenecut;
    a.black = (uint32_t)in->bBlackEnhance;
    hskip_t21_validate(&a, 1, p2_attr_gop_length(attr));
    ch->hs_staged.skipType = (IMPSkipType)a.type;
    ch->hs_staged.m = (int)a.m;
    ch->hs_staged.n = (int)a.n;
    ch->hs_staged.maxSameSceneCnt = in->maxSameSceneCnt < 0 ? 0 :
                                    in->maxSameSceneCnt > 100 ? 100 : in->maxSameSceneCnt;
    ch->hs_staged.bEnableScenecut = (int)a.scenecut;
    ch->hs_staged.bBlackEnhance = (int)a.black;
}
#endif

#if defined(PLATFORM_T31)
/* #604: vendor 1.1.6 IMP_Encoder_CreateChn (0x836e0, block 0x83890..0x83924
 * and 0x83de4) raises uMaxPictureSize (kbit) of its channel copy to a
 * resolution floor before channel_encoder_init: area = uWidth * uHeight,
 *   area >  921600: f = (log10f(area / 921600.0) + 1.0f) * 1000.0f
 *   area <= 921600: f = 1.0 / (log10f(921600.0 / area) + 1.0f) * 1000.0
 * (log10f argument as float, the second form in double), and stores
 * trunc(f) when (float)uMaxPictureSize < f.  CBR (attrCbr, chn +220) and
 * VBR / capped VBR / capped quality (attrVbr layout, chn +224).  1080p:
 * 1352, 2560x1440: 1602, 720p: 1000, 640x360: 624.  GetChnAttr reads the
 * raised value back (device 2026-12-01: CBR 500 and 250 at 1080p -> 1352)
 * and it is the EP3 base (pMaxPictureSize[I] = uMaxPictureSize * 1000). */
static float p2_t31_max_picture_floor(uint32_t area)
{
    if (area == 0u)
        return 0.0f;
    if (area > 921600u)
        return (log10f((float)((double)area / 921600.0)) + 1.0f) * 1000.0f;
    return (float)(1.0 / (double)(log10f((float)(921600.0 / (double)area)) +
                                  1.0f) * 1000.0);
}

static void p2_t31_raise_max_picture(IMPEncoderCHNAttr *attr)
{
    IMPEncoderAttrRcMode *rc = &attr->rcAttr.attrRcMode;
    float f = p2_t31_max_picture_floor((uint32_t)attr->encAttr.uWidth *
                                       (uint32_t)attr->encAttr.uHeight);
    uint32_t *size;

    if (rc->rcMode == IMP_ENC_RC_MODE_CBR)
        size = &rc->attrCbr.uMaxPictureSize;
    else if (rc->rcMode == IMP_ENC_RC_MODE_VBR ||
             rc->rcMode == IMP_ENC_RC_MODE_CAPPED_VBR ||
             rc->rcMode == IMP_ENC_RC_MODE_CAPPED_QUALITY)
        size = &rc->attrVbr.uMaxPictureSize;
    else
        return;
    if ((float)*size < f && f < 2147483648.0f)
        *size = (uint32_t)f;
}
#endif

/* CreateChn failed behind the IVDC claim: give it back (T41, #2384) and
 * unlock the channel */
static int p2_create_fail(P2EncoderChannel *ch, int channel, int code)
{
#if defined(PLATFORM_T41)
    OpenIMP_T41_IvdcEncDestroy(channel);
#else
    (void)channel;
#endif
    pthread_mutex_unlock(&ch->lock);
    return code;
}

static int p2_create_chn(int channel, IMPEncoderCHNAttr *attr)
{
    P2EncoderChannel *ch;
    unsigned char params[P2_PARAM_SIZE];
    int hw_rc_mode;
#if defined(PLATFORM_T31)
    IMPEncoderCHNAttr t31_attr = *attr;

    /* the vendor raises its own copy; the caller's struct stays as given */
    p2_t31_raise_max_picture(&t31_attr);
    attr = &t31_attr;
#endif


#if !defined(PLATFORM_T31) && !defined(PLATFORM_T40) && \
    !defined(PLATFORM_T41)
    if (p2_attr_codec_type(attr) == IMP_ENC_TYPE_HEVC
#if defined(P2_T30_NATIVE)
        /* T30: the Radix encoder (src/t30/radix), device-proven in b41
         * (2026-11-06): on by default, OPENIMP_T30_H265=0 turns it off */
        && (getenv("OPENIMP_T30_H265") && getenv("OPENIMP_T30_H265")[0] == '0')
#endif
        ) {
        /* Only the T31, T40 and T41 AVPU backends encode HEVC
         * (docs/T31_HEVC.md, t41_command_builder.c); the
         * other backends (native and OEM Helix, software) are H.264/JPEG
         * only and used to create an HEVC channel that produced no stream
         * at all.  Fail here so the caller can fall back to H.264. */
#if P2_HEVC_NO_HARDWARE
        /* nothing is allocated or locked yet: a clean -1 */
        IMP_LOG_ERR("Encoder", P2_HEVC_NO_HW_MSG "\n");
#else
        IMP_LOG_ERR("Encoder",
                    "CreateChn(%d): H.265/HEVC encoding is not supported "
                    "by OpenIMP on this SoC; use H.264\n", channel);
#endif
        return -1;
    }
#endif
#if defined(PLATFORM_T21) && !defined(PLATFORM_T20)
    /* Vendor T21 1.0.33: channel_i264e_encoder_init hands the created dnType
     * to i264e_validate_parameters (0x2a988), which fails for a type >= 3
     * (0x2aa5c) while the denoise is enabled; a disabled denoise forces the
     * type to 0 first (0x3e5c0).  Disassembly only, no device run. */
    if (attr->rcAttr.attrDenoise.enable &&
        (attr->rcAttr.attrDenoise.dnType < 0 ||
         attr->rcAttr.attrDenoise.dnType >= 3)) {
        IMP_LOG_ERR("Encoder", "CreateChn(%d): invalid denoise type %d\n",
                    channel, attr->rcAttr.attrDenoise.dnType);
        return -1;
    }
#endif
    hw_rc_mode = p2_codec_rc_mode(attr, channel);
    if (hw_rc_mode < 0)
        return -1;
    P2_STARTUP_MARKER("openimp/P2 marker C1 args valid\n");
    EncoderInit();
    p2_bufshare_check(channel, attr);
    P2_STARTUP_MARKER("openimp/P2 marker C2 EncoderInit returned\n");
    p2_startup_trace("openimp/P2 startup: CreateChn after EncoderInit\n");
    p2_trace("openimp/P2: CreateChn begin ch=%d profile=0x%x size=%ux%u\n",
             channel, (unsigned int)p2_attr_profile(attr),
             (unsigned int)p2_attr_width(attr),
             (unsigned int)p2_attr_height(attr));
    ch = &p2_channels[channel];
    P2_STARTUP_MARKER("openimp/P2 marker C3 before channel lock\n");
    p2_startup_trace("openimp/P2 startup: CreateChn locking channel\n");
    pthread_mutex_lock(&ch->lock);
    P2_STARTUP_MARKER("openimp/P2 marker C4 channel locked\n");
    p2_startup_trace("openimp/P2 startup: CreateChn channel lock acquired\n");
    if (ch->created) {
        pthread_mutex_unlock(&ch->lock);
        return P2_EC_EXIST;
    }
#if defined(PLATFORM_T41)
    /* vendor IMP_Encoder_CreateChn: bEnableIvdc asks misc-ivdc GET_DIRECT;
     * no device or a failed ioctl fails the channel (#1221) with 0x80042000
     * (1.2.6 0x696c, ioctl 0x6998 -> 0x6970; #2358).  Only after the
     * "channel exists" check (0x67c0-0x681c, open 0x6910; #2384): a live
     * channel keeps its fd, threshold and picture count */
    if (attr->bEnableIvdc &&
        OpenIMP_T41_IvdcEncCreate(channel, (uint32_t)p2_attr_profile(attr),
                                  (uint32_t)p2_attr_height(attr)) < 0) {
        pthread_mutex_unlock(&ch->lock);
        return P2_EC_IVDC;
    }
    if ((unsigned int)channel < 32u)
        p2_t41_ivdc_pics[channel] = 0;
#endif
#if defined(PLATFORM_T23)
    if ((unsigned int)channel < 32u)
        p2_t23_ivdc_pics[channel] = 0;      /* #1241 */
#endif
    P2_STARTUP_MARKER("openimp/P2 marker C5 before codec params\n");
    p2_codec_params(params, attr, hw_rc_mode, channel);
    P2_STARTUP_MARKER("openimp/P2 marker C6 codec params returned\n");
    p2_startup_trace("openimp/P2 startup: CreateChn calling codec create\n");
    P2_STARTUP_MARKER("openimp/P2 marker C7 before codec create\n");
    /* T41 1.2.6 channel_encoder_init_avpu 0x2d6c returns 0x80048008 for
     * every failure (codec create 0x31e4), CreateChn passes it on (0x6d34,
     * #2358) */
#if defined(PLATFORM_T40) || defined(PLATFORM_T41)
    /* #2383: vendor AL_Codec_Encode_Create validates the GOP first (T41
     * lib_codec.c.o 0x1b34-0x1b3c, T40 0x14e4-0x14ec) and fails the
     * create for an unknown control mode */
    if (p2_attr_codec_type(attr) != IMP_ENC_TYPE_JPEG &&
        !p2_t4x_gop_mode_ok(attr->gopAttr.uGopCtrlMode)) {
        IMP_LOG_ERR("Encoder", "CreateChn(%d): GOP control mode 0x%x not "
                    "supported (2, 4, 16 or SMARTP)", channel,
                    (unsigned int)attr->gopAttr.uGopCtrlMode);
        return p2_create_fail(ch, channel, P2_EC_CODEC);
    }
#endif
#if defined(PLATFORM_T23)
    /* #2721: the buffers of a bound channel come from its pool */
    if (AL_Codec_Encode_CreatePool(&ch->codec, params,
                                   IMP_Encoder_GetPool(channel)) != 0) {
#else
    if (AL_Codec_Encode_Create(&ch->codec, params) != 0) {
#endif
        return p2_create_fail(ch, channel, P2_EC_CODEC);
    }
    P2_STARTUP_MARKER("openimp/P2 marker C8 codec create returned\n");
#if defined(PLATFORM_T41)
    /* the codec parameters carry only the IDR distance; hand over the GOP
     * attribute as SetChnGopAttr does, so the FixQP lambda knows
     * uGopLength (t41_lda_period) */
    if (attr->gopAttr.uGopLength) {
        IMPEncoderGopAttr eff = attr->gopAttr;

        eff.gopLength = (uint16_t)p2_t41_create_distance(attr);
        (void)AL_Codec_Encode_SetGopParam(ch->codec, &eff);
    }
#endif
#if defined(PLATFORM_T23) || defined(PLATFORM_T21) || defined(PLATFORM_T20) || \
    defined(PLATFORM_T30)
    /* The codec parameter block has no room for the Helix rate-control
     * extras (staticTime, changePos, qualityLvl, QP steps, iBiasLvl, SMART):
     * hand them over as the OEM CreateChn hands its encoder the whole
     * rate-control attribute.  T20: the OEM CreateChn runs SMART as i264e
     * method 3 (its own SMART controller), not as VBR.  T30: without this
     * the T30 eprc ran with the i264e defaults (frmQPStep 3, iBiasLvl 0,
     * qualityLvl 4) whatever the application set (#271). */
    (void)AL_Codec_Encode_SetRcExtras(ch->codec, &attr->rcAttr.attrRcMode);
#endif
#if defined(PLATFORM_T20) || defined(PLATFORM_T21)
    /* OEM CreateChn: the fisheye flag is an i264e parameter (src/fisheye; T10/T20 word 0x72, T21 1.0.33 the same
     * flag two words further) */
    (void)AL_Codec_Encode_SetFisheye(ch->codec, ch->fisheye);
#elif defined(PLATFORM_T23)
    /* OEM T23 1.3.0 CreateChn: the channel flag (+0x1dc of the record) becomes i264e parameter +0x1d4,
     * read by i264e_icodec_enc for every picture (src/fisheye) */
    (void)AL_Codec_Encode_SetFisheye(ch->codec, openimp_t23_enc_fisheye(channel));
    /* OEM T23 1.3.0 CreateChn: multi-section mode -> i264e bitstream-full
     * window (H.264 only) */
    ch->ms_section = p2_attr_codec_type(attr) == IMP_ENC_TYPE_AVC
        ? openimp_t23_enc_section_bytes() : 0u;
    ch->ms_index = ch->ms_count = 0u;
    ch->ms_raw = NULL;
#elif defined(PLATFORM_T30)
    /* OEM T30 1.0.5: i264e parameter 0x72 -> hwicodec +0x50; hwicodec_pf_h264e_t30_init and
     * hwicodec_pf_h265e_t30_init run watermark_init, their _enc functions mark every I picture
     * (src/watermark) */
    (void)AL_Codec_Encode_SetFisheye(ch->codec, ch->fisheye);
#elif defined(PLATFORM_T31)
    /* OEM T31 1.1.6: AL_Common_Encoder_CreateChannel runs watermark_init for a channel created with the flag,
     * encode1 marks every I picture (src/watermark, avpu_watermark) */
    (void)AL_Codec_Encode_SetFisheye(ch->codec, openimp_t31_enc_fisheye(channel));
#elif defined(PLATFORM_T40)
    /* OEM T40 1.3.1: the same Allegro path as T31 (watermark_init, encode1 -> embed_watermark) */
    (void)AL_Codec_Encode_SetFisheye(ch->codec, p2_channels[channel].fisheye);
#endif
#if defined(PLATFORM_T20) || defined(PLATFORM_T21) || defined(P2_T30_NATIVE)
    {
        /* OEM T10/T20 3.12.0, T21 1.0.33 and T30 1.0.5 (channel_i264e_encoder_init) CreateChn:
         * hSkipAttr -> i264e param +160..+180 (T30) / +172..+192 ->
         * i264e_init_skip_header: the reference structure (src/hskip) and,
         * for the skip types N1X and H1M, an IDR every maxSameSceneCnt GOPs
         * (T21: in SMART rate control only, the encoder applies
         * i264e_validate_parameters) */
        const IMPEncoderAttrHSkip *hs = &attr->rcAttr.attrHSkip.hSkipAttr;
        int ok = hs->skipType == IMP_Encoder_STYPE_N1X ||
                 hs->skipType == IMP_Encoder_STYPE_H1M_FALSE ||
                 hs->skipType == IMP_Encoder_STYPE_H1M_TRUE;

        (void)AL_Codec_Encode_SetHSkip(ch->codec, (uint32_t)hs->skipType,
                                       (uint32_t)hs->m, (uint32_t)hs->n,
                                       hs->bEnableScenecut, hs->bBlackEnhance);
        /* the SPS reference count follows maxHSkipType (i264e_validate_parameters param[184]) */
        (void)AL_Codec_Encode_SetHSkipMax(ch->codec, (int)attr->rcAttr.attrHSkip.maxHSkipType);
        (void)AL_Codec_Encode_SetSameSceneGops(
            ch->codec, ok && hs->maxSameSceneCnt > 0 ?
                           (uint32_t)hs->maxSameSceneCnt : 0u);
    }
#endif
#if defined(PLATFORM_T23) || \
    (defined(PLATFORM_T21) && !defined(PLATFORM_T20))
#if defined(PLATFORM_T23)
    {
        /* OEM CreateChn: hSkipAttr -> i264e param +172..+192 ->
         * i264e_init_skip_header (the T21 1.0.33 code, #2296: the reference
         * structure of src/hskip in SMART rate control, as T21);
         * i264e_decide_slice_type_and_rd codes an IDR every maxSameSceneCnt
         * GOPs for the skip types N1X and H1M */
        const IMPEncoderAttrHSkip *hs = &attr->rcAttr.attrHSkip.hSkipAttr;
        int ok = hs->skipType == IMP_Encoder_STYPE_N1X ||
                 hs->skipType == IMP_Encoder_STYPE_H1M_FALSE ||
                 hs->skipType == IMP_Encoder_STYPE_H1M_TRUE;

        (void)AL_Codec_Encode_SetHSkip(ch->codec, (uint32_t)hs->skipType,
                                       (uint32_t)hs->m, (uint32_t)hs->n,
                                       hs->bEnableScenecut, hs->bBlackEnhance);
        (void)AL_Codec_Encode_SetHSkipMax(ch->codec, (int)attr->rcAttr.attrHSkip.maxHSkipType);
        (void)AL_Codec_Encode_SetSameSceneGops(
            ch->codec, ok && hs->maxSameSceneCnt > 0 ?
                           (uint32_t)hs->maxSameSceneCnt : 0u);
    }
#endif
    {
        /* eprc macroblock rate control: on as the OEM (T23 1.3.0 / T21
         * 1.0.33 run h264_get_mb_qp for every picture, #986, #1000);
         * OPENIMP_EPRC_MBRC=0 switches it off, then IMP_Encoder_SetMbRC.
         * Until #1000 this said "on only with OPENIMP_EPRC_MBRC=1" and
         * overrode the Helix default, so the T21 channels ran without it. */
        const char *mbrc = getenv("OPENIMP_EPRC_MBRC");

        ch->macroblock_rate_control = !(mbrc && mbrc[0] == '0');
        (void)AL_Codec_Encode_SetMbRC(ch->codec,
                                      ch->macroblock_rate_control);
    }
#endif
#if defined(PLATFORM_T20)
    /* GetSuperFrameCfg before any Set: the OEM controller's thresholds
     * (i264e_param_default; RCT20_DefaultParams) */
    ch->superframe.superFrmMode = IMP_RC_SUPERFRM_REENCODE;
    ch->superframe.superIFrmBitsThr = 0x12c0000u;
    ch->superframe.superPFrmBitsThr = 0xd64925u;
#endif
    p2_startup_trace("openimp/P2 startup: CreateChn codec created %p\n",
                     ch->codec);
#if !defined(PLATFORM_T23) && !defined(PLATFORM_T30)
#if defined(PLATFORM_T41)
    /* vendor channel_encoder_init_avpu: pMaxPictureSize[I] =
     * uMaxPictureSize * 1000 (the P/B entries stay unset).  CBR only so
     * far (device-tested); the other modes keep the bit-rate target. */
    if (attr->rcAttr.attrRcMode.rcMode == IMP_ENC_RC_MODE_CBR)
        AL_Codec_Encode_SetRcOptionsT41(
            ch->codec, (uint32_t)attr->rcAttr.attrRcMode.attrCbr.eRcOptions);
    if (attr->rcAttr.attrRcMode.rcMode == IMP_ENC_RC_MODE_CBR &&
        attr->rcAttr.attrRcMode.attrCbr.uMaxPictureSize <= 0xffffffffu / 1000u)
        AL_Codec_Encode_SetMaxPictureSizeT41(
            ch->codec, attr->rcAttr.attrRcMode.attrCbr.uMaxPictureSize * 1000u,
            0u, 0);
    /* VBR / capped modes: the same pMaxPictureSize[I] (attributes share
     * the VBR layout up to uMaxPictureSize) */
    else if ((attr->rcAttr.attrRcMode.rcMode == IMP_ENC_RC_MODE_VBR ||
              attr->rcAttr.attrRcMode.rcMode == IMP_ENC_RC_MODE_CAPPED_VBR ||
              attr->rcAttr.attrRcMode.rcMode ==
                  IMP_ENC_RC_MODE_CAPPED_QUALITY) &&
             attr->rcAttr.attrRcMode.attrVbr.uMaxPictureSize <=
                 0xffffffffu / 1000u)
        AL_Codec_Encode_SetMaxPictureSizeT41(
            ch->codec, attr->rcAttr.attrRcMode.attrVbr.uMaxPictureSize * 1000u,
            0u, 0);
#elif defined(PLATFORM_T31)
    /* #604: vendor 1.1.6 EP3 targets from uMaxPictureSize (already raised to
     * the resolution floor above).  channel_encoder_set_rc_param (0x7e430)
     * stores uMaxPictureSize * 1000 at pMaxPictureSize[I] for CBR (attr
     * +24) and VBR / capped VBR / capped quality (attr +28), and
     * PreprocessHwRateCtrl (0x59d64) takes it as the table base for every
     * mode but 3.  Device 2026-12-01 VBR 1000 at 1080p: vendor IDR row 0
     * 2850000 (2000 kbit * 95 % * 150 %), OpenIMP 1425000 from the bit rate. */
    if (attr->rcAttr.attrRcMode.rcMode == IMP_ENC_RC_MODE_CBR &&
        attr->rcAttr.attrRcMode.attrCbr.uMaxPictureSize <= 0xffffffffu / 1000u)
        AL_Codec_Encode_SetMaxPictureSizeT31(
            ch->codec, attr->rcAttr.attrRcMode.attrCbr.uMaxPictureSize * 1000u);
    else if ((attr->rcAttr.attrRcMode.rcMode == IMP_ENC_RC_MODE_VBR ||
              attr->rcAttr.attrRcMode.rcMode == IMP_ENC_RC_MODE_CAPPED_VBR ||
              attr->rcAttr.attrRcMode.rcMode ==
                  IMP_ENC_RC_MODE_CAPPED_QUALITY) &&
             attr->rcAttr.attrRcMode.attrVbr.uMaxPictureSize <=
                 0xffffffffu / 1000u)
        AL_Codec_Encode_SetMaxPictureSizeT31(
            ch->codec, attr->rcAttr.attrRcMode.attrVbr.uMaxPictureSize * 1000u);
#elif defined(PLATFORM_T40)
    /* #556: vendor 1.3.1 HEVC CBR EP3 targets from uMaxPictureSize */
    if (attr->rcAttr.attrRcMode.rcMode == IMP_ENC_RC_MODE_CBR &&
        attr->rcAttr.attrRcMode.attrCbr.uMaxPictureSize <= 0xffffffffu / 1000u)
        AL_Codec_Encode_SetMaxPictureSizeT40(
            ch->codec, attr->rcAttr.attrRcMode.attrCbr.uMaxPictureSize * 1000u);
    /* #677: VBR and the capped modes the same (vendor 1.3.1
     * channel_encoder_set_rc_param stores uMaxPictureSize * 1000 at
     * pMaxPictureSize for modes 1/2/4/8; the attributes share the VBR layout
     * up to uMaxPictureSize).  Without it the EP3 targets came from the bit
     * rate: half the vendor table at the default 2 x target, I 0.64x. */
    else if ((attr->rcAttr.attrRcMode.rcMode == IMP_ENC_RC_MODE_VBR ||
              attr->rcAttr.attrRcMode.rcMode == IMP_ENC_RC_MODE_CAPPED_VBR ||
              attr->rcAttr.attrRcMode.rcMode ==
                  IMP_ENC_RC_MODE_CAPPED_QUALITY) &&
             attr->rcAttr.attrRcMode.attrVbr.uMaxPictureSize <=
                 0xffffffffu / 1000u &&
             p2_t40_vbr_maxpic_enabled())
        AL_Codec_Encode_SetMaxPictureSizeT40(
            ch->codec, attr->rcAttr.attrRcMode.attrVbr.uMaxPictureSize * 1000u);
    /* #610: CBR eRcOptions into the Allegro core from the start (vendor
     * channel_encoder_init); 0 set opt_flag and dropped the IDR QP to iMinQP */
    if (attr->rcAttr.attrRcMode.rcMode == IMP_ENC_RC_MODE_CBR &&
        p2_t40_cbr_rcopt_enabled())
        AL_Codec_Encode_SetRcOptionsT40(
            ch->codec, (uint32_t)attr->rcAttr.attrRcMode.attrCbr.eRcOptions);
    /* #613: plain VBR the same (vendor channel_encoder_init hands eRcOptions
     * for every mode; the capped modes get it through has_rc below) */
    else if (attr->rcAttr.attrRcMode.rcMode == IMP_ENC_RC_MODE_VBR &&
             p2_t40_vbr_rcopt_enabled())
        AL_Codec_Encode_SetRcOptionsT40(
            ch->codec, (uint32_t)attr->rcAttr.attrRcMode.attrVbr.eRcOptions);
#endif
    if (attr->rcAttr.attrRcMode.rcMode == IMP_ENC_RC_MODE_CBR)
        AL_Codec_Encode_SetQpIPDelta(
            ch->codec, attr->rcAttr.attrRcMode.attrCbr.iIPDelta);
    else if (attr->rcAttr.attrRcMode.rcMode == IMP_ENC_RC_MODE_VBR ||
             attr->rcAttr.attrRcMode.rcMode == IMP_ENC_RC_MODE_CAPPED_VBR ||
             attr->rcAttr.attrRcMode.rcMode ==
                 IMP_ENC_RC_MODE_CAPPED_QUALITY)
        /* the capped attributes share the VBR layout up to uMaxPSNR */
        AL_Codec_Encode_SetQpIPDelta(
            ch->codec, attr->rcAttr.attrRcMode.attrVbr.iIPDelta);
#endif
#if defined(PLATFORM_T40) || defined(PLATFORM_T41)
    /* T40/T41: the capped modes run the OEM core with their PSNR cap. */
    (void)AL_Codec_Encode_SetRcQualityCap(
        ch->codec, (int)attr->rcAttr.attrRcMode.rcMode,
        attr->rcAttr.attrRcMode.attrCappedVbr.uMaxPSNR);
#endif
#if defined(PLATFORM_T31)
    (void)AL_Codec_Encode_SetRcQualityCap(
        ch->codec, (int)attr->rcAttr.attrRcMode.rcMode,
        attr->rcAttr.attrRcMode.attrCappedVbr.uMaxPSNR);
    /* channel_encoder_init (0x8098c) hands the rate-control attribute to
     * channel_encoder_set_rc_param (0x7e430) while the channel is created;
     * OpenIMP only did that from IMP_Encoder_SetChnAttrRcMode, so a channel
     * that is created and never re-set kept avpu.t31_rc_options at 0 (the codec
     * struct is memset in AL_Codec_Encode_Create) where the OEM uses 1.  Not
     * IMP_Encoder_SetChnAttrRcMode here: it takes ch->lock, which CreateChn
     * already holds, and it requires ch->created.  The attribute carries the
     * rates in kbit/s and the codec wants bit/s, the same conversion the
     * runtime path applies. */
#endif
#if defined(PLATFORM_T31) || defined(PLATFORM_T40) || defined(PLATFORM_T41)
    /* T40: only for the capped modes, T41: VBR and the capped modes, whose
     * OEM core needs uMaxBitRate, eRcOptions and iPBDelta from the start
     * (vendor channel_encoder_init does this for every mode; the other modes
     * keep their former T40/T41 path). */
    {
        IMPEncoderRcAttr codec_rc = attr->rcAttr;
        uint32_t target_kbps;
        uint32_t maximum_kbps;
        int has_rc = 0;

        switch (codec_rc.attrRcMode.rcMode) {
        case IMP_ENC_RC_MODE_CBR:
            target_kbps = codec_rc.attrRcMode.attrCbr.uTargetBitRate;
            codec_rc.attrRcMode.attrCbr.uTargetBitRate =
                target_kbps > UINT32_MAX / 1000u ? UINT32_MAX :
                target_kbps * 1000u;
            has_rc = 1;
            break;
        case IMP_ENC_RC_MODE_VBR:
        case IMP_ENC_RC_MODE_CAPPED_VBR:
        case IMP_ENC_RC_MODE_CAPPED_QUALITY:
            /* the capped attributes share the VBR layout up to uMaxPSNR */
            target_kbps = codec_rc.attrRcMode.attrVbr.uTargetBitRate;
            maximum_kbps = codec_rc.attrRcMode.attrVbr.uMaxBitRate;
            codec_rc.attrRcMode.attrVbr.uTargetBitRate =
                target_kbps > UINT32_MAX / 1000u ? UINT32_MAX :
                target_kbps * 1000u;
            codec_rc.attrRcMode.attrVbr.uMaxBitRate =
                maximum_kbps > UINT32_MAX / 1000u ? UINT32_MAX :
                maximum_kbps * 1000u;
            has_rc = 1;
            break;
        default:
            break;      /* FIXQP and JPEG channels have no Allegro rate control */
        }
#if defined(PLATFORM_T40)
        /* #677: plain VBR needs uMaxBitRate from the start too: without it
         * t31_max_bitrate stayed 0, the hardware RC maximum (cmd[0x16])
         * fell back to the target (CBR value) while the vendor codes
         * uMaxBitRate = 4/3 target (Eufy T40XP, 1080p VBR 1000/2000 kbps:
         * 0x41/0x82 vs 0x31/0x62, I frames 0.58-0.68x of the vendor's).
         * CBR keeps its own path. */
        if (codec_rc.attrRcMode.rcMode == IMP_ENC_RC_MODE_CBR)
            has_rc = 0;
#elif defined(PLATFORM_T41)
        /* T41 plain VBR runs the Allegro core as well and needs uMaxBitRate
         * and eRcOptions; CBR keeps its own controller. */
        if (codec_rc.attrRcMode.rcMode == IMP_ENC_RC_MODE_CBR)
            has_rc = 0;
#endif
#if defined(PLATFORM_T40) || defined(PLATFORM_T41)
        /* vendor ComputeRCParam: iInitialQP -1 takes the bits-per-pixel
         * table in every rate-control mode (VBR/capped run the AL core) */
        if (has_rc && codec_rc.attrRcMode.rcMode != IMP_ENC_RC_MODE_CBR &&
            codec_rc.attrRcMode.attrVbr.iInitialQP < 0)
            codec_rc.attrRcMode.attrVbr.iInitialQP = (int16_t)
                p2_t40_auto_initial_qp(
                    attr, p2_attr_codec_type(attr),
                    attr->rcAttr.attrRcMode.attrVbr.uTargetBitRate * 1000u,
                    attr->rcAttr.outFrmRate.frmRateNum,
                    attr->rcAttr.outFrmRate.frmRateDen,
                    codec_rc.attrRcMode.attrVbr.iMinQP < 1 ? 1 :
                        codec_rc.attrRcMode.attrVbr.iMinQP,
                    codec_rc.attrRcMode.attrVbr.iMaxQP > 51 ? 51 :
                        codec_rc.attrRcMode.attrVbr.iMaxQP);
#elif defined(PLATFORM_T31)
        /* #604: T31 CBR hands its rc attribute to the codec here, and
         * p2_normalise_rc_qps turned iInitialQP -1 into 26, which
         * overwrote the bits-per-pixel QP of p2_codec_params (device .26:
         * first IDR QP 26, vendor 40).  Derive it first (ComputeRCParam
         * 0x449dc), as p2_codec_params does. */
        if (has_rc && codec_rc.attrRcMode.rcMode == IMP_ENC_RC_MODE_CBR &&
            codec_rc.attrRcMode.attrCbr.iInitialQP < 0)
            codec_rc.attrRcMode.attrCbr.iInitialQP = (int16_t)
                p2_t40_auto_initial_qp(
                    attr, p2_attr_codec_type(attr),
                    attr->rcAttr.attrRcMode.attrCbr.uTargetBitRate * 1000u,
                    attr->rcAttr.outFrmRate.frmRateNum,
                    attr->rcAttr.outFrmRate.frmRateDen,
                    codec_rc.attrRcMode.attrCbr.iMinQP < 1 ? 1 :
                        codec_rc.attrRcMode.attrCbr.iMinQP,
                    codec_rc.attrRcMode.attrCbr.iMaxQP > 51 ? 51 :
                        codec_rc.attrRcMode.attrCbr.iMaxQP);
#endif
        if (has_rc)
            p2_normalise_rc_qps(&codec_rc);
        if (has_rc && AL_Codec_Encode_SetRcParam(ch->codec, &codec_rc) != 0) {
            AL_Codec_Encode_Destroy(ch->codec);
            ch->codec = NULL;
            return p2_create_fail(ch, channel, -1);
        }
    }
#endif
#if defined(PLATFORM_T41)
    /* Vendor T41 1.2.6 CreateChn (0x38bc0): a count that was not set is 2,
     * or 1 for a channel using the shared bitstream buffer
     * (IMP_Encoder_SetAvpuBsShare).  OpenIMP keeps 2 there as well (beyond
     * vendor, user decision 10-24): the slots alias the shared region, so
     * the second one costs only heap and avoids a stall while the app still
     * holds a stream. */
    if (!ch->stream_count_set && p2_attr_codec_type(attr) != IMP_ENC_TYPE_JPEG)
        ch->max_stream_count = P2_DEFAULT_STREAM_COUNT;
#endif
    if (AL_Codec_Encode_SetStreamBufferCount(ch->codec,
                                             ch->max_stream_count) != 0) {
        AL_Codec_Encode_Destroy(ch->codec);
        ch->codec = NULL;
        return p2_create_fail(ch, channel, -1);
    }
    p2_startup_trace("openimp/P2 startup: CreateChn stream count set=%d\n",
                     ch->max_stream_count);
    if (ch->stream_buf_size != 0u &&
        AL_Codec_Encode_SetStreamBufferSize(ch->codec,
                                            (int)ch->stream_buf_size) != 0) {
        AL_Codec_Encode_Destroy(ch->codec);
        ch->codec = NULL;
        return p2_create_fail(ch, channel, -1);
    }
#if defined(PLATFORM_T41)
    if (p2_attr_codec_type(attr) != IMP_ENC_TYPE_JPEG &&
        AL_Codec_Encode_CheckBsShare(ch->codec) != 0) {
        AL_Codec_Encode_Destroy(ch->codec);
        ch->codec = NULL;
        return p2_create_fail(ch, channel, (int)0x80048008u);
    }
#endif
#if defined(PLATFORM_T40) || defined(PLATFORM_T41) || defined(PLATFORM_T31)
    {
        /* #2454: the buffers of a bound channel come from its pool, a pool
         * without room for all of them fails the create (vendor
         * AL_Codec_Encode_Create) */
        int pool_id = IMP_Encoder_GetPool(channel);

        if (pool_id >= 0 && AL_Codec_Encode_SetPool(ch->codec, pool_id) != 0) {
            IMP_LOG_ERR("Encoder", "CreateChn(%d): pool %d has no room for "
                        "the encoder buffers\n", channel, pool_id);
            (void)AL_Codec_Encode_Destroy(ch->codec);
            ch->codec = NULL;
            return p2_create_fail(ch, channel, P2_EC_CODEC);
        }
    }
#endif
    ch->attr = *attr;
#if defined(PLATFORM_T41)
    /* vendor T41 1.2.6: the attribute reads back as given until the first
     * picture; then it reads the validated length (#475, #2422) */
    ch->rb_hold = 0;
    if (p2_attr_codec_type(attr) != IMP_ENC_TYPE_JPEG) {
        uint32_t num = attr->rcAttr.outFrmRate.frmRateNum;
        uint32_t den = attr->rcAttr.outFrmRate.frmRateDen;
        uint32_t d = t41_vendor_codec_length(
            t41_vendor_start_gop(attr->gopAttr.uGopLength, num, den, num, den),
            attr->gopAttr.uMaxSameSenceCnt, num, den);

        if (d != attr->gopAttr.uGopLength) {
            p2_t41_rb_hold(channel);
            ch->attr.gopAttr.uGopLength = (uint16_t)d;
        }
    }
#endif
#if defined(PLATFORM_T40)
    /* vendor T40 1.3.1: the attribute reads back as given until the first
     * picture; then the glue has put the GOP in whole seconds (#455) */
    ch->rb_hold = 0;
    if (p2_attr_codec_type(attr) != IMP_ENC_TYPE_JPEG) {
        uint32_t g = t40_vendor_start_gop(attr->gopAttr.uGopLength,
                                          attr->rcAttr.outFrmRate.frmRateNum,
                                          attr->rcAttr.outFrmRate.frmRateDen);

        if (g != attr->gopAttr.uGopLength) {
            p2_t41_rb_hold(channel);
            ch->attr.gopAttr.uGopLength = (uint16_t)g;
        }
    }
#endif
#if defined(PLATFORM_T20)
    /* OEM CreateChn: memset of the channel record, then the attribute is
     * copied in: the demask state (hold counter, measure, sharpness word)
     * starts at zero, a demask enabled at create ramps the sharpness up from
     * 0 to 0x80 over the first pictures (as the vendor) */
    memset(&ch->demask, 0, sizeof(ch->demask));
    ch->demask.enable = attr->rcAttr.attrDemask.enable ? 1 : 0;
    ch->demask.auto_mode = attr->rcAttr.attrDemask.isAutoMode ? 1 : 0;
    ch->demask.cnt = attr->rcAttr.attrDemask.demaskCnt;
    ch->demask.thr = attr->rcAttr.attrDemask.demaskThresd;
    /* channel_i264e_encoder_init (0x4058c): the measure starts as the
     * encoder's QP parameter, the FixQP value or the i264e default 30
     * (i264e_param_default), so the first picture can already be "active" */
    ch->demask.measure = attr->rcAttr.attrRcMode.rcMode == IMP_ENC_RC_MODE_FIXQP
        ? (int32_t)attr->rcAttr.attrRcMode.attrH264FixQp.qp : DEMASK_QP_DEFAULT;
    ch->demask_logs = 0;
#endif
#if defined(PLATFORM_T20) || defined(PLATFORM_T21)
    ch->denoise = attr->rcAttr.attrDenoise;
#if defined(PLATFORM_T21) && !defined(PLATFORM_T20)
    /* GetChnAttr returns the created attribute as is (vendor 0x43a7c copies
     * the channel's copy), except that a disabled denoise has its type
     * cleared at create (0x3e5c0).  With the denoise enabled GetChnAttr keeps
     * the caller's dnType while GetChnDenoise reads the encoder's 0
     * (P2_DENOISE_HW_ACTIVE false): vendor behaviour, not a mismatch. */
    if (!attr->rcAttr.attrDenoise.enable)
        ch->attr.rcAttr.attrDenoise.dnType = 0;
#endif
    {
        P2DenoiseCache c = {0, 0, 0};

        if (p2_denoise_apply(&c, attr->rcAttr.attrDenoise.enable,
                             P2_DENOISE_HW_ACTIVE,
                             attr->rcAttr.attrDenoise.dnType, 0, 0) == 0)
            ch->denoise.dnType = c.type;
        else
            ch->denoise.dnType = 0;
        if (!P2_DENOISE_HW_ACTIVE) {
            /* vendor T21: the validation clears type and QPs */
            ch->denoise.dnIQp = 0;
            ch->denoise.dnPQp = 0;
        }
    }
#endif
    ch->codec_type = (int)p2_attr_codec_type(attr);
#if defined(PLATFORM_T31) || defined(PLATFORM_T41)
    memset(&ch->roi_attr, 0, sizeof(ch->roi_attr));
#endif
    /* a new encoder starts with an empty ROI table (the slot keeps no region
     * of an earlier channel: #404, the H.265 read-back showed H.264's) */
#if defined(PLATFORM_T23) || defined(PLATFORM_T30)
    memset(ch->roi, 0, sizeof(ch->roi));
#endif
#if defined(PLATFORM_T23) || defined(PLATFORM_T30)
    ch->rc_runtime = 0;
    if (ch->jpeg_quality.user_ql_en)
        (void)AL_Codec_Encode_SetJpegQl(ch->codec, 1,
                                        ch->jpeg_quality.qmem_table);
#else
    /* Vendor: JPEG quality (1..100) is attrFixQp.iInitialQP, which
     * IMP_Encoder_SetDefaultParam fills for every JPEG channel. */
    if (ch->codec_type == IMP_ENC_TYPE_JPEG)
        (void)AL_Codec_Encode_SetJpegQuality(
            ch->codec, attr->rcAttr.attrRcMode.attrFixQp.iInitialQP);
#if defined(PLATFORM_T41) || defined(PLATFORM_T21)
    if (ch->jpeg_quality.user_ql_en)
        (void)AL_Codec_Encode_SetJpegQl(ch->codec, 1,
                                        ch->jpeg_quality.qmem_table);
#endif
#endif
#if defined(PLATFORM_T20) || defined(PLATFORM_T23)
    /* the channel starts (as before), GetChnDenoise says what runs: no
     * second pass (openimp #2719) */
    if (attr->rcAttr.attrDenoise.enable && ch->denoise.dnType != 0) {
        IMP_LOG_WARN("Encoder", "CreateChn(%d): denoise type %d needs a second "
                     "coding pass, coded without it\n", channel,
                     (int)attr->rcAttr.attrDenoise.dnType);
        ch->denoise.dnType = 0;
    }
#endif
#if defined(P2_SUPERFRM_EPRC)
    p2_superframe_defaults(ch);
#endif
#if defined(P2_FRM_USED)
    /* the attribute of CreateChn replaces what was set before it, as in stock */
    ch->used.left = 0;
    ch->used_nohold = 0;
#if defined(PLATFORM_T23)
    if (openimp_t23_enc_frm_used)
        openimp_t23_enc_frm_used(channel, &ch->attr.rcAttr.attrFrmUsed, 1);
#else
    ch->frm_used = ch->attr.rcAttr.attrFrmUsed;
#endif
#endif
#if defined(P2_T30_NATIVE)
    ch->h265_crop_set = 0;          /* a new i265e has no crop */
    p2_t30_hs_created(ch, attr);
#endif
    ch->created = 1;
#if defined(PLATFORM_T31)
    ch->t31_rate_reduced = 0;
#endif
#if defined(PLATFORM_T41) || defined(PLATFORM_T40) || defined(PLATFORM_T31)
    ch->gop_restart = 0;
    ch->dn_is_day = 0;
#endif
#if defined(PLATFORM_T41) || defined(PLATFORM_T40)
    ch->pack_n = 0;
#endif
    ch->last_len = 0;
#if defined(PLATFORM_T23) || defined(PLATFORM_T30)
    ch->pack_n = 0;
    ch->stream_buf_size = p2_legacy_stream_buffer(ch, &ch->attr);
#endif
#if defined(PLATFORM_T31) || defined(PLATFORM_T41) || defined(PLATFORM_T40)
    {
        int count, size;

        /* the vendor CreateChn writes the size the codec gave the stream
         * buffers back into the record: GetStreamBufSize and Query read it
         * (T31 1.1.6 +0x234, T40 1.3.1 +0x364, T41 1.2.5 +0x264, #2503) */
        if (AL_Codec_Encode_GetSrcStreamCntAndSize(ch->codec, &count, &size) == 0 &&
            size > 0)
            ch->stream_buf_size = (uint32_t)size;
    }
#endif
#if defined(PLATFORM_T31)
    memset(ch->eval_info, 0, sizeof(ch->eval_info));
#endif
    ch->tel_frames = ch->tel_bytes = ch->tel_idr = ch->tel_enc_us_sum = 0;
    ch->tel_enc_us_last = ch->tel_enc_us_max = ch->tel_last_len = 0;
    ch->tel_first_len = 0;
    ch->tel_first_us = ch->tel_last_us = 0;
    ch->ave_bytes = 0;
    ch->ave_start_us = 0;
    ch->ave_frames = 0;
    ch->ave_valid = 0;
    ch->ave_kbps = 0.0;
    ch->group = -1;
    ch->source_channel = -1;
    if (ch->entropy_mode_set &&
        AL_Codec_Encode_SetEntropyMode(ch->codec, ch->entropy_mode) != 0) {
        AL_Codec_Encode_Destroy(ch->codec);
        ch->codec = NULL;
        ch->created = 0;
        return p2_create_fail(ch, channel, -1);
    }
    pthread_mutex_unlock(&ch->lock);
#if defined(PLATFORM_T20) || defined(PLATFORM_T21) || defined(PLATFORM_T30) || \
    defined(PLATFORM_T23)
    p2_debug_roi_chroma(channel);
#endif
    p2_trace("openimp/P2: CreateChn done ch=%d codec=%p\n",
             channel, ch->codec);
    return 0;
}

static int p2_drop_unread_stream(P2EncoderChannel *ch, int *idr);
static int p2_request_idr_locked(int channel, void *codec);

/* GetFd's pipe: called with ch->lock held when the ready stream is gone */
static void p2_evt_clear(P2EncoderChannel *ch)
{
    char drain[16];

    if (!ch->evt_open || !ch->evt_signaled)
        return;
    while (read(ch->evt_rd, drain, sizeof(drain)) > 0)
        ;
    ch->evt_signaled = 0;
}

#if defined(PLATFORM_T31)
/* #942: a video stream handed out by GetStream may stay with the
 * application while the channel encodes the next one (JPEG keeps one
 * stream: its reuse picture lives in the channel). */
static int p2_hold_queue(const P2EncoderChannel *ch)
{
    return ch->codec_type != IMP_ENC_TYPE_JPEG;
}

/* Room for a stream besides the ones the application holds: the vendor
 * semaphore of MaxStreamCnt. */
static int p2_hold_room(const P2EncoderChannel *ch)
{
    return p2_hold_queue(ch) && ch->held_n < P2_HOLD_MAX &&
           (int)ch->held_n + 1 < ch->max_stream_count;
}

/* raw_stream, handed out, joins the held streams.  Lock held. */
static void p2_hold_park(P2EncoderChannel *ch)
{
    unsigned int k = ch->held_n++;

    ch->held[k].raw = ch->raw_stream;
    ch->held[k].user = ch->codec_user;
    ch->held[k].frame = ch->source_frame;
    ch->held[k].packs = ch->cur_packs ? ch->cur_packs : ch->packs;
    ch->raw_stream = NULL;
    ch->codec_user = NULL;
    ch->source_frame = NULL;
    ch->raw_stream_out = 0;
    ch->cur_packs = NULL;
    p2_evt_clear(ch);
}

/* Pack storage that no held stream points to (ch->packs or a slot of
 * hold_packs); NULL when out of memory.  Lock held. */
static IMPEncoderPack *p2_hold_pack_slot(P2EncoderChannel *ch)
{
    unsigned int n = ch->max_stream_count > 1
        ? (unsigned int)ch->max_stream_count - 1u : 0u;
    unsigned int i, k;

    if (n > P2_HOLD_MAX)
        n = P2_HOLD_MAX;
    for (i = 0; i <= n; i++) {
        IMPEncoderPack *c = ch->packs;

        if (i) {
            if (!ch->hold_packs)
                ch->hold_packs = calloc((size_t)n * P2_MAX_PUBLIC_PACKS,
                                        sizeof(IMPEncoderPack));
            if (!ch->hold_packs)
                return NULL;
            c = ch->hold_packs + (size_t)(i - 1u) * P2_MAX_PUBLIC_PACKS;
        }
        for (k = 0; k < ch->held_n && ch->held[k].packs != c; k++)
            ;
        if (k == ch->held_n)
            return c;
    }
    return NULL;
}

/* ReleaseStream of a held stream, found by its pack pointer; a stream
 * that is neither held nor raw_stream releases the oldest held one.
 * 0: taken out of the list.  Lock held. */
static int p2_hold_take(P2EncoderChannel *ch, const IMPEncoderStream *stream,
                        void **raw, void **user, void **frame)
{
    unsigned int k;

    if (!ch->held_n)
        return -1;
    for (k = 0; k < ch->held_n && ch->held[k].packs != stream->pack; k++)
        ;
    if (k == ch->held_n) {
        if (ch->raw_stream && ch->raw_stream_out)
            return -1;
        k = 0;
    }
    *raw = ch->held[k].raw;
    *user = ch->held[k].user;
    *frame = ch->held[k].frame;
    ch->held_n--;
    memmove(&ch->held[k], &ch->held[k + 1u],
            (ch->held_n - k) * sizeof(ch->held[0]));
    return 0;
}
#endif

static void *p2_fd_pump(void *arg)
{
    P2EncoderChannel *ch = (P2EncoderChannel *)arg;
    int channel = (int)(ch - p2_channels);
    openimp_thread_setnamef("oimp-fdpump-%d", channel);

    while (__atomic_load_n(&ch->pump_run, __ATOMIC_ACQUIRE)) {
        uint64_t start;
        int active;

        pthread_mutex_lock(&ch->lock);
#if defined(PLATFORM_T31)
        /* #942: the application holds raw_stream: the poll below encodes
         * the next one while there is room, else wait for a release */
        if (ch->raw_stream && ch->raw_stream_out && p2_hold_queue(ch) &&
            !p2_hold_room(ch)) {
            pthread_mutex_unlock(&ch->lock);
            usleep(2000);
            continue;
        }
        if (ch->raw_stream && !(ch->raw_stream_out && p2_hold_queue(ch))) {
#else
        if (ch->raw_stream) {
#endif
            /* ready: the application takes it (GetStream/ReleaseStream
             * clear the pipe) */
            if (!ch->evt_signaled &&
                write(ch->evt_wr, "s", 1) == 1)
                ch->evt_signaled = 1;
            pthread_mutex_unlock(&ch->lock);
            usleep(2000);
            continue;
        }
        active = ch->created && ch->registered && ch->receiving &&
                 !ch->closing;
        pthread_mutex_unlock(&ch->lock);
        if (!active) {
            usleep(10000);
            continue;
        }
        start = p2_monotonic_us();
        if (IMP_Encoder_PollingStream(channel, 100) != 0 &&
            p2_monotonic_us() - start < 5000u)
            usleep(5000);
    }
    return NULL;
}

/* Ends the pump of IMP_Encoder_GetFd and closes its pipe (without
 * ch->lock: the pump polls the channel).  #2527: GetFd waits until the old
 * pump is gone (evt_stopping); a new one set pump_run again and the join
 * below never returned. */
static void p2_fd_stop(P2EncoderChannel *ch)
{
    pthread_t pump;
    int rd, wr;

    pthread_mutex_lock(&ch->lock);
    while (ch->evt_stopping)
        pthread_cond_wait(&ch->poll_idle, &ch->lock);
    if (!ch->evt_open) {
        pthread_mutex_unlock(&ch->lock);
        return;
    }
    ch->evt_open = 0;
    ch->evt_stopping = 1;
    pump = ch->pump;
    rd = ch->evt_rd;
    wr = ch->evt_wr;
    __atomic_store_n(&ch->pump_run, 0, __ATOMIC_RELEASE);
    pthread_mutex_unlock(&ch->lock);
    pthread_join(pump, NULL);
    close(rd);
    close(wr);
    pthread_mutex_lock(&ch->lock);
    ch->evt_signaled = 0;
    ch->evt_stopping = 0;
    pthread_cond_broadcast(&ch->poll_idle);
    pthread_mutex_unlock(&ch->lock);
}

/* Called with ch->lock held. A PollingStream in progress still uses the
 * codec and the source channel; tearing them down underneath it freed the
 * codec during an encode and leaked capture buffers. */
static int p2_poll_busy(P2EncoderChannel *ch)
{
#if defined(P2_PUSH)
    /* #934: and the capture frames its release thread still has to give
     * back (they belong to the source channel that is about to stop) */
    return ch->in_poll > 0 || ch->returning > 0 ||
#if defined(P2_PUSH_SELF)
           ch->push_returning > 0 ||    /* #1319 N1 */
#endif
           __atomic_load_n(&ch->push_rel_pending, __ATOMIC_ACQUIRE) > 0;
#else
    return ch->in_poll > 0 || ch->returning > 0;
#endif
}

static void p2_wait_poll_idle(P2EncoderChannel *ch)
{
    ch->closing++;
#if defined(P2_PUSH)
    pthread_cond_broadcast(&ch->push_cond);
#endif
    while (p2_poll_busy(ch))
        pthread_cond_wait(&ch->poll_idle, &ch->lock);
    ch->closing--;
}

/* A wait inside a PollingStream (ch->lock not held) that ends when the
 * channel stops: StopRecvPic / UnRegisterChn / DestroyChn wait for the poll,
 * and the output interval of a time-lapse channel is up to 60 s (E1b-11). */
static void p2_poll_sleep(const P2EncoderChannel *ch, uint64_t delay_us)
{
    uint64_t end = p2_monotonic_us() + delay_us, now;

    while (__atomic_load_n(&ch->receiving, __ATOMIC_RELAXED) &&
           !__atomic_load_n(&ch->closing, __ATOMIC_RELAXED) &&
           (now = p2_monotonic_us()) < end)
        p2_sleep_us(end - now > 100000u ? 100000u : end - now);
}

static int p2_destroy_chn(int channel);

#if defined(PLATFORM_T31) || defined(PLATFORM_T40) || defined(PLATFORM_T41)
/* #2357 (review E1b-44): the vendor DestroyChn tears a running, registered
 * channel down itself: receiving -> IMP_Encoder_StopRecvPic, registered ->
 * IMP_Encoder_UnRegisterChn, return values not tested (T40 1.3.1
 * imp_encoder.c.o 0x6040-0x6070, T41 1.2.6 0x9200 / 0x9220, T31 1.1.6
 * 0x6a2c / 0x6a0c).  OpenIMP returned -1 and kept the channel.  A stream
 * the application still holds keeps the refusal below (BEYOND_VENDOR). */
static void p2_destroy_teardown(int channel)
{
    P2EncoderChannel *ch = &p2_channels[channel];
    int receiving, registered;

    pthread_mutex_lock(&ch->lock);
    receiving = ch->created && ch->receiving;
    pthread_mutex_unlock(&ch->lock);
    if (receiving)
        (void)IMP_Encoder_StopRecvPic(channel);
    pthread_mutex_lock(&ch->lock);
    registered = ch->created && ch->registered;
    pthread_mutex_unlock(&ch->lock);
    if (registered)
        (void)IMP_Encoder_UnRegisterChn(channel);
}
#endif

int IMP_Encoder_DestroyChn(int channel)
{
#if defined(PLATFORM_T41)
    int ret;
#endif

    /* T41 1.2.6 0x9094: channel >= 8 0x80040001 (0x9158), not created
     * 0x80040008 (0x91e4) */
    if (!p2_valid_channel(channel))
        return P2_EC_CHN;
#if defined(PLATFORM_T31) || defined(PLATFORM_T40) || defined(PLATFORM_T41)
    p2_destroy_teardown(channel);
#endif
#if defined(PLATFORM_T41)
    if (!p2_channels[channel].created)
        return P2_EC_NOCHN;
    ret = p2_destroy_chn(channel);

    if (ret == 0)
        OpenIMP_T41_IvdcEncDestroy(channel);
    return ret;
#else
    return p2_destroy_chn(channel);
#endif
}

static int p2_destroy_busy(const P2EncoderChannel *ch)
{
    return !ch->created || ch->registered || ch->raw_stream || ch->source_frame
#if defined(PLATFORM_T31)
        || ch->held_n
#endif
        ;
}

/* The settings an application makes before CreateChn live for one channel:
 * every vendor DestroyChn clears the whole record (memset T20 3.12.0
 * 0x47084, T21 1.0.33 0x44d08, T23 1.3.0 0x5225c, T30 1.0.5 0xb0134, T31
 * 1.1.6 0x86954, T40 1.3.1 0x6b4ec, T41 1.2.6 0x3ba04).  Under ch->lock. */
static void p2_record_clear(P2EncoderChannel *ch, int channel)
{
    ch->max_stream_count = P2_DEFAULT_STREAM_COUNT;
    ch->stream_count_set = 0;
    ch->stream_buf_size = 0u;
#if defined(PLATFORM_T30) && !defined(PLATFORM_T23)
    memset(&ch->frm_used, 0, sizeof(ch->frm_used));
    ch->change_ref = 0;
#endif
#if (defined(PLATFORM_T30) && !defined(PLATFORM_T23)) || defined(PLATFORM_T40)
    ch->fisheye = 0;
#endif
#if defined(PLATFORM_T23)
    if (openimp_t23_enc_chn_reset)
        openimp_t23_enc_chn_reset(channel);
#elif defined(PLATFORM_T31)
    if (openimp_t31_enc_chn_reset)
        openimp_t31_enc_chn_reset(channel);
#else
    (void)channel;
#endif
}

static int p2_destroy_run(int channel)
{
    P2EncoderChannel *ch;
#if defined(PLATFORM_T40)
    int core_locked = 0;
#endif

    ch = &p2_channels[channel];
#if defined(PLATFORM_T40)
again:
#endif
    pthread_mutex_lock(&ch->lock);
    if (ch->evt_open && !ch->registered) {
        pthread_mutex_unlock(&ch->lock);
        p2_fd_stop(ch);
        pthread_mutex_lock(&ch->lock);
    }
    p2_wait_poll_idle(ch);
    if (p2_destroy_busy(ch)) {
        pthread_mutex_unlock(&ch->lock);
        return -1;
    }
#if defined(PLATFORM_T40)
    /* #2292: the T40 codec Destroy masks the IRQs and resets / gates the
     * one core. Not while another channel is between Process and its
     * completion: take p2_core_lock, which that channel holds for the
     * whole picture. Lock order is p2_core_lock -> ch->lock (as in
     * p2_copy_requested_jpeg_frames), so drop ch->lock first and check
     * again under both. */
    if (ch->codec && ch->codec_type != IMP_ENC_TYPE_JPEG && !core_locked) {
        pthread_mutex_unlock(&ch->lock);
        p2_core_lock_take();
        core_locked = 1;
        pthread_mutex_lock(&ch->lock);
        if (p2_destroy_busy(ch)) {
            pthread_mutex_unlock(&ch->lock);
            p2_core_lock_give();
            return -1;
        }
        if (p2_poll_busy(ch)) {
            pthread_mutex_unlock(&ch->lock);
            p2_core_lock_give();
            core_locked = 0;
            goto again;
        }
    }
#endif
#if defined(PLATFORM_T41)
    /* #2284: a failed T41 Destroy freed nothing (core still busy after the
     * stuck-core recovery): keep the channel so the codec, its DMA
     * buffers and its instance slot are not leaked; the caller can retry. */
    if (ch->codec && AL_Codec_Encode_Destroy(ch->codec) != 0) {
        pthread_mutex_unlock(&ch->lock);
        return -1;
    }
#else
    if (ch->codec)
        AL_Codec_Encode_Destroy(ch->codec);
#endif
#if defined(PLATFORM_T40)
    if (core_locked) {
        p2_core_lock_give();
        core_locked = 0;
    }
#endif
#if defined(PLATFORM_T31)
    free(ch->hold_packs);
    ch->hold_packs = NULL;
    ch->cur_packs = NULL;
#endif
#if defined(P2_FRM_USED)
    p2_used_reset(ch);
#endif
    p2_free_jpeg_frame_buffer(ch);
    p2_jpeg_free_last(ch);
    ch->jpeg_frame_generation = 0;
    ch->codec = NULL;
    ch->created = 0;
    ch->bufshare_chn = -1;          /* the vendor clears the record and
                                     * sets the share channel to -1 again */
    /* #2212 E1b-36: the entropy mode lives for one create (vendor T31
     * 1.1.6 DestroyChn memset(record, 0, 776) at 0x69d4) */
    ch->entropy_mode = 0;
    ch->entropy_mode_set = 0;
    p2_record_clear(ch, channel);
    ch->receiving = 0;
    ch->jpeg_frame_requested = 0;
    pthread_cond_broadcast(&ch->jpeg_frame_ready);
    ch->group = -1;
    ch->source_channel = -1;
#if defined(PLATFORM_T31)
    p2_group_slot_drop(channel);
#endif
#if defined(PLATFORM_T23) || defined(PLATFORM_T30) /* T30: T21, T20 and the real T30 */
    p2_pad_flush(channel);
#endif
#if defined(P2_JPEG_LEND)
    {
        /* no PollingStream runs any more (p2_wait_poll_idle): a frame
         * still lent to this channel goes back now */
        void *lent = ch->jpeg_lent_frame;
        int lent_source = ch->jpeg_lent_source;

        ch->jpeg_lent_frame = NULL;
        pthread_mutex_unlock(&ch->lock);
        if (lent)
            (void)p2_release_source_frame(lent_source, lent);
    }
#else
    pthread_mutex_unlock(&ch->lock);
#endif
    return 0;
}

/* #2527: no GetFd starts a new pump between the end of the old one and
 * created = 0; it waits and then finds no channel. */
static int p2_destroy_chn(int channel)
{
    P2EncoderChannel *ch = &p2_channels[channel];
    int ret;

    pthread_mutex_lock(&ch->lock);
    ch->evt_block++;
    pthread_mutex_unlock(&ch->lock);
    ret = p2_destroy_run(channel);
    pthread_mutex_lock(&ch->lock);
    ch->evt_block--;
    pthread_cond_broadcast(&ch->poll_idle);
    pthread_mutex_unlock(&ch->lock);
    return ret;
}

int IMP_Encoder_RegisterChn(int group, int channel)
{
    P2EncoderChannel *ch;

    /* T41 1.2.6 0x7bb0: group >= 6 or channel >= 8 0x80040001 (0x7c28),
     * not created 0x80040008 (0x7ce0), already registered 0x80040080
     * (0x7d4c) */
    if (!p2_valid_group(group) || !p2_valid_channel(channel))
        return P2_EC_CHN;
    ch = &p2_channels[channel];
    pthread_mutex_lock(&ch->lock);
    if (!ch->created || ch->registered) {
        int code = ch->created ? P2_EC_REG : P2_EC_NOCHN;

        pthread_mutex_unlock(&ch->lock);
        return code;
    }
    ch->registered = 1;
    ch->group = group;
    ch->source_channel = p2_find_source_channel(group);
    ch->osd_group = p2_find_osd_group(group);
    pthread_mutex_unlock(&ch->lock);
#if defined(PLATFORM_T31)
    pthread_mutex_lock(&p2_slot_lock);
    {
        int slot;

        for (slot = 0; slot < P2_GROUP_SLOTS; slot++)
            if (p2_group_slot[group][slot] < 0) {
                p2_group_slot[group][slot] = channel;
                break;
            }
    }
    pthread_mutex_unlock(&p2_slot_lock);
#endif
    p2_trace("openimp/P2: RegisterChn group=%d ch=%d source=%d\n",
             group, channel, ch->source_channel);
    return 0;
}

int IMP_Encoder_UnRegisterChn(int channel)
{
    P2EncoderChannel *ch;

    /* T41 1.2.6 0x7e20: channel >= 8 0x80040001 (0x7e94), not created
     * 0x80040008 (0x7f18); the other refusals below are OpenIMP's (-1) */
    if (!p2_valid_channel(channel))
        return P2_EC_CHN;
    ch = &p2_channels[channel];
    pthread_mutex_lock(&ch->lock);
    if (ch->evt_open && !ch->receiving) {
        /* a stream GetFd's pump encoded ahead that nobody took is dropped
         * (libimp releases its stream queue too).  The fd stays: vendor
         * CreateChn opens it, DestroyChn closes it, UnRegisterChn does
         * neither (T31 1.1.6 eventfd 0x848e8, close 0x868b8; T21 1.0.33
         * 0x43214 / 0x44c7c; T40 1.3.1 0x69b70 / 0x6b438). */
        pthread_mutex_unlock(&ch->lock);
        (void)p2_drop_unread_stream(ch, NULL);
        pthread_mutex_lock(&ch->lock);
    }
    p2_wait_poll_idle(ch);
    if (!ch->created || !ch->registered || ch->receiving || ch->raw_stream
#if defined(PLATFORM_T31)
        || ch->held_n
#endif
        ) {
        int code = ch->created ? -1 : P2_EC_NOCHN;

        pthread_mutex_unlock(&ch->lock);
        return code;
    }
    ch->registered = 0;
    ch->group = -1;
    ch->source_channel = -1;
    pthread_mutex_unlock(&ch->lock);
#if defined(PLATFORM_T31)
    p2_group_slot_drop(channel);
#endif
    return 0;
}

/* #974: T31 and the T21/T23 builds (their FrameSource thread parks ready frames
 * the same way; the T20 build defines PLATFORM_T21 too but pushes).
 * #1069: the native T30 build too: vendor T30 1.0.5 on_encoder_group_data_update
 * 0xa8de8 skips a channel whose +220 word is 0, IMP_Encoder_StartRecvPic 0xaf424/
 * 0xaf428 sets +224/+220 = 1 (objdump of the 1.0.5 uclibc 4.7.2 libimp.so). */
#if defined(PLATFORM_T31) || defined(P2_T30_NATIVE) || \
    ((defined(PLATFORM_T21) || defined(PLATFORM_T23)) && !defined(PLATFORM_T20))
#define P2_START_FRESH 1
#endif
#if defined(P2_T30_NATIVE)
extern unsigned int VBMReadyTag(int chn);                    /* kernel_interface.c */
extern int VBMExpireReadyUpTo(int chn, unsigned int tag);
#endif

#if defined(P2_START_FRESH)
/*
 * #974: the vendor encoder codes only the frames the FrameSource thread hands
 * it while the channel receives (T31 1.1.6, Ghidra addresses as elsewhere in
 * this file = ELF symbol + 0x10000: on_encoder_group_data_update 0x8ece0
 * skips a channel whose +0x170 word is 0, IMP_Encoder_StartRecvPic 0x949c8
 * sets it to 1, StopRecvPic 0x9591c clears it): a frame captured before StartRecvPic never reaches the stream, and
 * the capture buffers stay with the driver.  OpenIMP encodes on demand from
 * the FrameSource ready queue, which without a reader keeps the frames it
 * dequeued (a 2-buffer main channel: both, capture stalls until the idle
 * recycle).  The first PollingStream then coded those old frames and, while
 * it did, the driver had no buffer: one gap of two frames at every main
 * stream start (200 ms at 15 fps).  So StartRecvPic gives the ready frames
 * published before it back to the driver, unless another receiving channel
 * reads the same source (it may be about to take them).
 * OPENIMP_ENC_START_FRESH=0: the old behaviour.
 */
static int p2_start_drop_stale_on(void)
{
    static int on = -1;

    if (on < 0) {
        const char *e = getenv("OPENIMP_ENC_START_FRESH");

        on = !(e && e[0] == '0');
    }
    return on;
}

static void p2_start_drop_stale(int channel, int source)
{
    unsigned int tag;
    int i;

    if (source < 0)
        return;
    for (i = 0; i < P2_ALL_CHANNELS; i++)
        if (i != channel &&
            __atomic_load_n(&p2_channels[i].receiving, __ATOMIC_RELAXED) &&
            p2_channels[i].source_channel == source)
            return;
    tag = VBMReadyTag(source);
    if (tag) {
        int n = VBMExpireReadyUpTo(source, tag);

        p2_trace("openimp/P2: StartRecv ch=%d gave back %d old frame(s) of source %d\n",
                 channel, n, source);
    }
}
#endif

#if defined(PLATFORM_T41)
void OpenIMP_P1_StartMark(int channel) __attribute__((weak));   /* openimp_p1.c, #984 (weak: host tests link the encoder alone) */
#endif

int IMP_Encoder_StartRecvPic(int channel)
{
    P2EncoderChannel *ch;
#if defined(PLATFORM_T41)
    int mark_src = -1;
#endif
#if defined(PLATFORM_T40) || defined(PLATFORM_T41)
    int was_receiving;
#endif

    /* T41 1.2.6 0x7fc0: channel >= 8 0x80040001 (0x803c), not created
     * 0x80040008 (0x80c8); created but not registered is OpenIMP's -1 */
    if (!p2_valid_channel(channel))
        return P2_EC_CHN;
    ch = &p2_channels[channel];
    pthread_mutex_lock(&ch->lock);
    if (!ch->registered) {
        int code = ch->created ? -1 : P2_EC_NOCHN;

        pthread_mutex_unlock(&ch->lock);
        return code;
    }
    ch->source_channel = p2_find_source_channel(ch->group);
    ch->osd_group = p2_find_osd_group(ch->group);
    ch->next_frame_due_us = 0;
    ch->output_timestamp_us = 0;
    memset(&p2_fps_masks[channel], 0, sizeof(p2_fps_masks[channel]));
#if defined(PLATFORM_T23)
    p2_t23_enc_rates[channel].valid = 0;
#endif
    if (ch->codec_type == IMP_ENC_TYPE_JPEG)
        ch->jpeg_fanout = p2_jpeg_frames_from_fanout(ch);
#if defined(P2_START_FRESH)
    if (!ch->receiving && p2_start_drop_stale_on())
        p2_start_drop_stale(channel, ch->source_channel);
#endif
#if defined(PLATFORM_T41)
    /* #984: pictures captured before StartRecvPic are not coded (vendor T41 1.2.5 0x32be8 / 0x37d70); not while another
     * receiving channel reads the same source */
    if (!ch->receiving && ch->source_channel >= 0) {
        int i, other = 0;

        for (i = 0; i < P2_ALL_CHANNELS; i++)
            if (i != channel && __atomic_load_n(&p2_channels[i].receiving, __ATOMIC_RELAXED) &&
                p2_channels[i].source_channel == ch->source_channel)
                other = 1;
        if (!other)
            mark_src = ch->source_channel;
    }
#endif
    /* #2499: the first picture after a start is an IDR.  StopRecvPic drops
     * the streams nobody took, so the next P picture may refer to one the
     * application never got.  Every vendor StartRecvPic sets the word of
     * RequestIDR next to the receive word, also on a running channel: T20
     * 3.12.0 0x46500 (+240), T21 1.0.33 0x43f34 (+260), T23 1.3.0 0x50e7c
     * (+300), T30 1.0.5 0xaf424 (+224), T31 1.1.6 0x856a0 (+372), T40 1.3.1
     * 0x6a2a8 (+676), T41 1.2.5 0x37ef8 (+416). */
    if (ch->codec && ch->codec_type != IMP_ENC_TYPE_JPEG)
        (void)p2_request_idr_locked(channel, ch->codec);
#if defined(PLATFORM_T40) || defined(PLATFORM_T41)
    was_receiving = ch->receiving;
#endif
    ch->receiving = 1;
#if defined(P2_PUSH)
    __atomic_store_n(&ch->push_on,
                     p2_push_codec_ok(ch) && p2_push_env_on(),
                     __ATOMIC_RELEASE);
#endif
    pthread_mutex_unlock(&ch->lock);
#if defined(PLATFORM_T40) || defined(PLATFORM_T41)
    if (!was_receiving && OpenIMP_P1_EncoderReset)
        OpenIMP_P1_EncoderReset(channel);   /* #2306: no frame from before the start */
#endif
#if defined(PLATFORM_T41)
    if (mark_src >= 0 && OpenIMP_P1_StartMark)
        OpenIMP_P1_StartMark(mark_src);     /* outside ch->lock: takes the P1 lock */
    /* vendor StartRecvPic 0x7ac8: channel 0 in direct mode primes the run
     * FIFO (#1221) */
    OpenIMP_T41_IvdcEncStart(channel);
#endif
#if defined(P2_PUSH_SELF)
    /* #1283: after the IVDC run FIFO is primed: the encode starts now,
     * not at the application's first PollingStream */
    if (__atomic_load_n(&ch->push_on, __ATOMIC_ACQUIRE))
        p2_push_self_start(channel);
#endif
    p2_trace("openimp/P2: StartRecv ch=%d source=%d%s\n",
             channel, ch->source_channel,
             ch->codec_type != IMP_ENC_TYPE_JPEG ? ""
             : ch->jpeg_fanout ? " jpeg=fan-out" : " jpeg=framesource");
    return 0;
}

int IMP_Encoder_StopRecvPic(int channel)
{
    P2EncoderChannel *ch;
    int dropped, idr = 0;

    /* T41 1.2.6 0x8dc8: channel >= 8 0x80040001 (0x8e44), not created
     * 0x80040008 (0x8f14) */
    if (!p2_valid_channel(channel))
        return P2_EC_CHN;
    ch = &p2_channels[channel];
    pthread_mutex_lock(&ch->lock);
    if (!ch->created) {
        pthread_mutex_unlock(&ch->lock);
        return P2_EC_NOCHN;
    }
    ch->receiving = 0;
    ch->stop_gen++;                 /* #2356: a PollingStream(chn, 0) ends */
    ch->next_frame_due_us = 0;
    ch->output_timestamp_us = 0;
    ch->jpeg_frame_requested = 0;
    pthread_cond_broadcast(&ch->jpeg_frame_ready);
#if defined(PLATFORM_T31) || defined(PLATFORM_T20) || defined(PLATFORM_T23) || defined(PLATFORM_T21)
    /* A PollingStream waiting for a capture frame leaves now, as it did
     * within 1 ms when it polled. */
    if (ch->source_channel >= 0)
        VBMWakeReaders(ch->source_channel);
#endif
    /* #693: libimp drains the streams already encoded before it returns
     * (T31 1.1.6 0x9591c, T30 1.0.5, T32 2.2.0, T33 2.0.2.1: up to 10 rounds
     * of PollingStream/GetStream/ReleaseStream).  OpenIMP encodes on demand,
     * so the only one is the stream a PollingStream left for GetStream; a
     * poll still running may yet leave one, so wait for it first.  Without
     * this the first GetStream after StartRecvPic returned that old picture.
     * With receiving cleared the GetFd pump starts no new encode. */
    p2_wait_poll_idle(ch);
#if defined(P2_PUSH)
    __atomic_store_n(&ch->push_on, 0, __ATOMIC_RELEASE);
#endif
#if defined(P2_FRM_USED)
    p2_used_reset(ch);              /* the group ends with the stream, the held frame goes back */
#endif
    pthread_mutex_unlock(&ch->lock);
#if defined(PLATFORM_T40) || defined(PLATFORM_T41)
    if (OpenIMP_P1_EncoderReset)
        OpenIMP_P1_EncoderReset(channel);
#endif
    dropped = p2_drop_unread_stream(ch, &idr);
    if (dropped && ch->codec_type != IMP_ENC_TYPE_JPEG)
        IMP_LOG_INFO("Encoder", "StopRecvPic: chn %d dropped %d unread "
                     "picture(s)%s; the next start begins with an IDR",
                     channel, dropped, idr ? ", one of them an IDR" : "");
#if defined(PLATFORM_T41)
    /* vendor StopRecvPic 0x88d0: channel 0 in direct mode stops VPU0's
     * IVDC reader after the drain (#1221) */
    OpenIMP_T41_IvdcEncStop(channel);
#endif
    return 0;
}

static int p2_polling_stream(int channel, uint32_t timeout_ms, int push);
#if defined(P2_PUSH)
static int p2_push_release_async(P2EncoderChannel *ch, int channel, void *frame);
#endif
#if defined(P2_PUSH)
/* Finished streams the push model may keep: the codec's stream buffers
 * less the one the application holds. */
#if !defined(P2_PUSH_SELF)
static unsigned int p2_push_cap(const P2EncoderChannel *ch)
{
    int cap = ch->max_stream_count - 1;

    if (cap < 1)
        cap = 1;
    if (cap > P2_PUSH_RING_MAX)
        cap = P2_PUSH_RING_MAX;
    return (unsigned int)cap;
}
#endif

/* Which channels the push model encodes.  Video always.  #1283 T41: also a
 * JPEG channel on an IVDC source (VPU1): vendor T41 1.2.5
 * on_encoder_group_data_update posts every group frame to the channel's
 * jpeg_frame_thread (sem_post 0x42f0, thread 0x28ac), which takes a free
 * stream (get_empty_framestream_noblock call 0x28fc) or drops the frame;
 * its VPU1 job so starts with the VPU0 job of the same frame.  Other JPEG
 * channels stay on demand (fresh picture at the poll, beyond vendor). */
static int p2_push_codec_ok(const P2EncoderChannel *ch)
{
    if (ch->codec_type != IMP_ENC_TYPE_JPEG)
        return 1;
#if defined(PLATFORM_T41) && defined(P2_PUSH_SELF)
    return ch->source_channel >= 0 &&
           OpenIMP_T41_IvdcFsDirect(ch->source_channel) > 0;
#else
    return 0;
#endif
}

/* Called with ch->lock held: may the push encode one more picture? */
static int p2_push_room(const P2EncoderChannel *ch)
{
#if defined(P2_PUSH_SELF)
    /* #1283: the codec's stream buffers are the limit: finished and unread
     * plus the one the application holds (raw_stream), whether it holds
     * one or not (T41/T40: a JPEG poll of a single-threaded application
     * needs the next video picture's fan-out while the last one is still
     * unread; the vendor encodes into any free stream buffer) */
    unsigned int cap = ch->max_stream_count > 0 ?
        (unsigned int)ch->max_stream_count : 1u;

    if (cap > P2_PUSH_RING_MAX)
        cap = P2_PUSH_RING_MAX;
    return ch->push_count + (ch->raw_stream ? 1u : 0u) +
           ch->push_returning < cap;
#else
    return ch->push_count < p2_push_cap(ch);
#endif
}

#if defined(PLATFORM_T21) && !defined(PLATFORM_T20)
/* #1147b: OPENIMP_T21_EARLY_UNLOCK=1 gives p2_core_lock back right after
 * GetStream.  Off by default: the 4 x 30 min ABBA on PC420 .27 (2026-12-06)
 * gave fewer lost frames on both channels and fewer ch1 3x+ gaps (22 vs 29)
 * but not fewer ch0 3x+ gaps (78 vs 71, within the run spread). */
static int p2_t21_early_unlock_on(void)
{
    static int on = -1;

    if (on < 0) {
        const char *e = getenv("OPENIMP_T21_EARLY_UNLOCK");

        on = e && e[0] == '1';
    }
    return on;
}
#endif
static int p2_push_env_on(void)
{
    static int on = -1;

    if (on < 0) {
#if defined(P2_PUSH_SELF)
        /* A/B only: OPENIMP_T4X_PUSH=0 is the old pull model (encode in
         * the application's PollingStream, #1283) */
        const char *e = getenv("OPENIMP_T4X_PUSH");
#else
        const char *e = getenv("OPENIMP_T20_PUSH");
#endif
        on = !(e && e[0] == '0');
    }
    return on;
}

/* PollingStream in the push model: wait for a stream the capture worker
 * finished (vendor 3.12.0: the poll only waits for a finished stream).
 * Called with ch->lock held. */
static int p2_push_wait(P2EncoderChannel *ch, uint32_t timeout_ms)
{
    struct timespec until;

    openimp_deadline_mono(&until, (uint64_t)timeout_ms * 1000u);
    /* The application reads this channel: without a pull the VBM treats
     * the source as idle after VBM_PULL_IDLE_MS and hands every captured
     * frame straight back (kernel_interface.c vbm_pull_idle). */
#if !defined(P2_PUSH_SELF)
    if (ch->source_channel >= 0)
        VBMNotePull(ch->source_channel);
#endif
    for (;;) {
        if (ch->raw_stream)
            return 0;
        if (ch->push_count) {
            unsigned int slot = ch->push_head;

            ch->raw_stream = ch->push_ring[slot].stream;
            ch->codec_user = ch->push_ring[slot].user;
            ch->source_frame = ch->push_ring[slot].frame;
            ch->raw_stream_out = 0;
            ch->push_head = (slot + 1u) % P2_PUSH_RING_MAX;
            ch->push_count--;
#if defined(P2_PUSH_SELF)
            /* a slot is free: the Encoder-N thread may wait for it */
            pthread_cond_broadcast(&ch->push_cond);
#endif
            return 0;
        }
        if (!ch->receiving || ch->closing > 0 || !timeout_ms)
            return -1;
        if (pthread_cond_timedwait(&ch->push_cond, &ch->lock, &until) ==
            ETIMEDOUT && !ch->push_count && !ch->raw_stream)
            return -1;
    }
}

/* Encode one published frame of channel i in the calling thread (the
 * vendor's do_channel_process_h264e path; StopRecvPic waits for in_poll). */
static int p2_push_encode_one(int i, int source_channel, uint32_t timeout_ms)
{
    P2EncoderChannel *ch = &p2_channels[i];
    int ok, ret = -1;

    pthread_mutex_lock(&ch->lock);
    ok = ch->push_on && ch->created && ch->registered && ch->receiving &&
         !ch->closing && ch->codec &&
         ch->source_channel == source_channel && p2_push_codec_ok(ch);
    if (ok)
        ch->in_poll++;
    pthread_mutex_unlock(&ch->lock);
    if (!ok)
        return -1;
    if (pthread_mutex_trylock(&ch->poll_serial) == 0) {
        ret = p2_polling_stream(i, timeout_ms, 1);
        pthread_mutex_unlock(&ch->poll_serial);
    }
    pthread_mutex_lock(&ch->lock);
    if (--ch->in_poll == 0)
        pthread_cond_broadcast(&ch->poll_idle);
    pthread_mutex_unlock(&ch->lock);
    return ret;
}

#if defined(P2_FRM_USED) && !defined(P2_PUSH_SELF)
/* p2_used_watch between two kicks, as a poll so that StopRecvPic waits for it */
static void p2_push_used_watch(int i)
{
    P2EncoderChannel *ch = &p2_channels[i];
    int ok;

    pthread_mutex_lock(&ch->lock);
    ok = ch->created && ch->receiving && !ch->closing;
    if (ok)
        ch->in_poll++;
    pthread_mutex_unlock(&ch->lock);
    if (!ok)
        return;
    if (pthread_mutex_trylock(&ch->poll_serial) == 0) {
        p2_used_watch(ch, i);
        pthread_mutex_unlock(&ch->poll_serial);
    }
    pthread_mutex_lock(&ch->lock);
    if (--ch->in_poll == 0)
        pthread_cond_broadcast(&ch->poll_idle);
    pthread_mutex_unlock(&ch->lock);
}
#endif

/* #896: one encode thread per encoder channel, woken by the capture
 * worker, as in vendor libimp 3.12.0: its "FS(%d)-tick" thread (0x73168)
 * only waits in LISTEN_BUF and kicks the group threads ("%s-%d":
 * Framesource-N dequeues, OSD-N, Encoder-N encodes and releases the
 * frame). Measured on the T10 at 25 fps: vendor FS(0)-tick 0.07 ms CPU and
 * one wake-up per frame, Framesource-0 0.14 ms, Encoder-0 0.8 ms; OpenIMP
 * doing all of it in the capture worker: 1.2 ms per frame in one thread.
 * Under CFS every nice-0 thread gets its own share against a burst of
 * nice -20 tasks, so the single thread missed the next DMA bank about
 * twice as often as the vendor's split work (51 / 24 vs 17 / 10 lost
 * frames per 120 s). OPENIMP_T20_PUSH_THREAD=0 encodes in the worker. */
typedef struct {
    pthread_mutex_t mx;
    pthread_cond_t kick;
    unsigned int pending;
    int source;
    int started;            /* 1 running, -1 could not start */
    int asleep;             /* #1147: in the cond wait (lockstat only) */
#if defined(P2_PUSH_SELF)
    int busy;               /* #1283: out of the park wait (p2_push_quiesce) */
    int quit;               /* #1319 N4: EncoderExit joins the thread */
    pthread_t tid;
#endif
} P2PushThread;

static P2PushThread p2_push_thr[P2_ALL_CHANNELS];
static pthread_once_t p2_push_thr_once = PTHREAD_ONCE_INIT;

/* #916: per source channel, the encode kicks not finished yet (all encoder
 * channels of that source) and the ready tag of the newest kicked frame.
 * The give-back runs under `mx` once nothing is in flight and returns only
 * frames up to that tag; the capture worker sets both under `mx` when it
 * kicks, so a frame it published but has not kicked yet stays queued. */
typedef struct {
    pthread_mutex_t mx;
    unsigned int inflight;
    unsigned int tag;
} P2PushSource;

#define P2_MAX_SOURCE_CHANNELS 6      /* kernel_interface.c MAX_VBM_POOLS */
static P2PushSource p2_push_src[P2_MAX_SOURCE_CHANNELS];

static void p2_push_thr_init(void)
{
    int i;

    for (i = 0; i < P2_ALL_CHANNELS; i++) {
        pthread_mutex_init(&p2_push_thr[i].mx, NULL);
        pthread_cond_init(&p2_push_thr[i].kick, NULL);
    }
    for (i = 0; i < P2_MAX_SOURCE_CHANNELS; i++)
        pthread_mutex_init(&p2_push_src[i].mx, NULL);
}

#if !defined(P2_PUSH_SELF)
static void *p2_push_thread(void *arg)
{
    int i = (int)(intptr_t)arg;
    P2PushThread *t = &p2_push_thr[i];
    char name[16];

    snprintf(name, sizeof(name), "Encoder-%d", i);
    prctl(PR_SET_NAME, name);
    for (;;) {
        int source;

        pthread_mutex_lock(&t->mx);
        while (!t->pending) {
            t->asleep = 1;
#if defined(P2_FRM_USED)
            if (__atomic_load_n(&p2_channels[i].used_frame, __ATOMIC_ACQUIRE)) {
                struct timespec until;

                clock_gettime(CLOCK_REALTIME, &until);
                until.tv_sec++;
                if (pthread_cond_timedwait(&t->kick, &t->mx, &until) == ETIMEDOUT) {
                    pthread_mutex_unlock(&t->mx);
                    p2_push_used_watch(i);
                    pthread_mutex_lock(&t->mx);
                }
            } else
#endif
            pthread_cond_wait(&t->kick, &t->mx);
            t->asleep = 0;
        }
        t->pending--;
        source = t->source;
        if (p2_lockstat_on()) {
            P2LockStat *ls = &p2_lockstat[i];
            uint64_t now = p2_monotonic_us();

            ls->woke_us = now;
            if (ls->kick_idle_us && (int32_t)((uint32_t)now - ls->kick_idle_us) > 0) {
                uint64_t w = (uint32_t)((uint32_t)now - ls->kick_idle_us);

                ls->wk_sched_n++;
                ls->wk_sched_sum_us += w;
                if (w > ls->wk_sched_max_us)
                    ls->wk_sched_max_us = w;
                ls->wk_sched_over20 += w > 20000u;
            } else if (ls->kick_us && (int32_t)((uint32_t)now - ls->kick_us) > 0) {
                uint64_t w = (uint32_t)((uint32_t)now - ls->kick_us);

                ls->wk_busy_n++;
                if (w > ls->wk_busy_max_us)
                    ls->wk_busy_max_us = w;
                ls->wk_busy_over20 += w > 20000u;
            }
            ls->kick_idle_us = 0;
        }
        pthread_mutex_unlock(&t->mx);
        (void)p2_push_encode_one(i, source, 0u);
        /* The capture worker does not poll for this frame (it waits in
         * LISTEN_BUF): a picture no channel took (output rate below the
         * sensor rate, stream ring full, channel stopped) goes back to the
         * driver now, or the 2-bank ring would stay one buffer short
         * (#405/#420).  Only frames up to the newest kicked one (#916),
         * and not while another reader pulls this source: the worker then
         * keeps the #420 ready-age wait for it (#918). */
        if (source >= 0 && source < P2_MAX_SOURCE_CHANNELS) {
            P2PushSource *ps = &p2_push_src[source];

            pthread_mutex_lock(&ps->mx);
            if (ps->inflight)
                ps->inflight--;
            if (!ps->inflight && !VBMFrameReaderActive(source))
                (void)VBMExpireReadyUpTo(source, ps->tag);
            pthread_mutex_unlock(&ps->mx);
        }
    }
    return NULL;
}
#endif

/* #934: the capture frame of an encoded picture goes back to the driver in
 * a thread of its own, as in vendor libimp 3.12.0: there the group thread
 * Encoder-N only encodes (do_channel_process_h264e 0x412fc) and the channel
 * thread "ENC(%d)-update_frmstrm" (update_frmstrm 0x43dbc ->
 * update_one_frmstrm 0x439dc) takes the bitstream and unlocks the source
 * frame (VBMUnlockFrameByVaddr -> QBUF).  The QBUF of tx-isp-t10/t20
 * invalidates the cache of the whole buffer (buf_prepare,
 * dma_sync_single_for_device): 0.25 ms CPU for 1280x720 on the T10, measured
 * in both stacks (vendor ENC(0)-update_f 0.25 ms per frame, Encoder-0
 * 0.82 ms; OpenIMP Encoder-0 with the release 1.10 ms, of it 0.25 ms the
 * release).  Under CFS a nice-0 thread keeps running against a burst of
 * nice -20 work only while its sleeper credit lasts, so the thread with the
 * most CPU per frame decides how many frames get through a burst.  T10,
 * 120 s with about 90 bursts, interleaved runs (#934): release in Encoder-N
 * 12.4 gaps per run (9 runs), release thread 8.8 (9), vendor lib 8.8 (9).
 * OPENIMP_T20_PUSH_RELEASE_THREAD=0 gives the frame back in the encode
 * thread. */
#define P2_PUSH_REL_MAX 8
typedef struct {
    pthread_mutex_t mx;
    pthread_cond_t kick;
    struct {
        int source;
        void *frame;
    } q[P2_PUSH_REL_MAX];
    unsigned int head;
    unsigned int count;
    int started;            /* 1 running, -1 could not start */
} P2PushRelease;

static P2PushRelease p2_push_rel[P2_ALL_CHANNELS];
static pthread_once_t p2_push_rel_once = PTHREAD_ONCE_INIT;

static void p2_push_rel_init(void)
{
    int i;

    for (i = 0; i < P2_ALL_CHANNELS; i++) {
        pthread_mutex_init(&p2_push_rel[i].mx, NULL);
        pthread_cond_init(&p2_push_rel[i].kick, NULL);
    }
}

static int p2_push_release_on(void)
{
    static int on = -1;

    if (on < 0) {
        const char *e = getenv("OPENIMP_T20_PUSH_RELEASE_THREAD");
        on = !(e && e[0] == '0');
    }
    return on;
}

static void *p2_push_release_thread(void *arg)
{
    int i = (int)(intptr_t)arg;
    P2PushRelease *r = &p2_push_rel[i];
    P2EncoderChannel *ch = &p2_channels[i];
    char name[32];

    /* the vendor's name; the kernel keeps 15 characters */
    snprintf(name, sizeof(name), "ENC(%d)-update_frmstrm", i);
    name[15] = '\0';
    prctl(PR_SET_NAME, name);
    for (;;) {
        int source;
        void *frame;

        pthread_mutex_lock(&r->mx);
        while (!r->count)
            pthread_cond_wait(&r->kick, &r->mx);
        source = r->q[r->head].source;
        frame = r->q[r->head].frame;
        r->head = (r->head + 1u) % P2_PUSH_REL_MAX;
        r->count--;
        pthread_mutex_unlock(&r->mx);
        (void)p2_release_source_frame(source, frame);
        pthread_mutex_lock(&ch->lock);
        if (__atomic_sub_fetch(&ch->push_rel_pending, 1, __ATOMIC_ACQ_REL) == 0 &&
            ch->in_poll == 0)
            pthread_cond_broadcast(&ch->poll_idle);
        pthread_mutex_unlock(&ch->lock);
    }
    return NULL;
}

/* Hand the capture frame of channel `channel` to its release thread.
 * Returns 1 when the thread took it, 0 when the caller has to release it
 * (switched off, thread not available, queue full).  Frames go back in the
 * order they were encoded.  StopRecvPic and the teardown paths wait for the
 * queued frames (p2_wait_poll_idle). */
static int p2_push_release_async(P2EncoderChannel *ch, int channel, void *frame)
{
    P2PushRelease *r;
    int queued = 0;

    if (!p2_push_release_on() || channel < 0 || channel >= P2_ALL_CHANNELS)
        return 0;
    pthread_once(&p2_push_rel_once, p2_push_rel_init);
    r = &p2_push_rel[channel];
    /* counted before the thread can see the frame; ch->lock is never taken
     * with r->mx held.  #1147b: counted without ch->lock: this runs under
     * p2_core_lock, and the application holds ch->lock in GetStream /
     * ReleaseStream / PollingStream; waiting for it here kept the VPU idle
     * for every channel (up to 38-66 ms on T21).  The count only rises
     * while this poll is in flight (in_poll > 0), so p2_wait_poll_idle
     * cannot miss it; it falls under ch->lock with the broadcast. */
    __atomic_add_fetch(&ch->push_rel_pending, 1, __ATOMIC_ACQ_REL);
    pthread_mutex_lock(&r->mx);
    if (!r->started) {
        pthread_t th;
        pthread_attr_t a;
        struct sched_param sp = { .sched_priority = 0 };

        pthread_attr_init(&a);
        pthread_attr_setdetachstate(&a, PTHREAD_CREATE_DETACHED);
        /* normal policy like the vendor thread (#920 L2) */
        pthread_attr_setinheritsched(&a, PTHREAD_EXPLICIT_SCHED);
        pthread_attr_setschedpolicy(&a, SCHED_OTHER);
        pthread_attr_setschedparam(&a, &sp);
        r->started = pthread_create(&th, &a, p2_push_release_thread,
                                    (void *)(intptr_t)channel) == 0 ? 1 : -1;
        pthread_attr_destroy(&a);
    }
    if (r->started > 0 && r->count < P2_PUSH_REL_MAX) {
        unsigned int slot = (r->head + r->count) % P2_PUSH_REL_MAX;

        r->q[slot].source = ch->source_channel;
        r->q[slot].frame = frame;
        r->count++;
        queued = 1;
        pthread_cond_signal(&r->kick);
    }
    pthread_mutex_unlock(&r->mx);
    if (!queued) {
        pthread_mutex_lock(&ch->lock);
        if (__atomic_sub_fetch(&ch->push_rel_pending, 1, __ATOMIC_ACQ_REL) == 0 &&
            ch->in_poll == 0)
            pthread_cond_broadcast(&ch->poll_idle);
        pthread_mutex_unlock(&ch->lock);
    }
    return queued;
}

#if !defined(P2_PUSH_SELF)
static int p2_push_thread_on(void)
{
    static int on = -1;

    if (on < 0) {
        const char *e = getenv("OPENIMP_T20_PUSH_THREAD");
        on = !(e && e[0] == '0');
    }
    return on;
}

#endif

/* #920 L1: wait (at most 500 ms) until no push encode kick is in flight on
 * any source (EncoderExit destroys the channel locks right after). */
static int p2_push_quiesce(void)
{
    int n, i, busy;

    pthread_once(&p2_push_thr_once, p2_push_thr_init);
    for (n = 0; n < 500; n++) {
        busy = 0;
        for (i = 0; i < P2_MAX_SOURCE_CHANNELS; i++) {
            P2PushSource *ps = &p2_push_src[i];

            pthread_mutex_lock(&ps->mx);
            busy |= ps->inflight != 0;
            pthread_mutex_unlock(&ps->mx);
        }
#if defined(P2_PUSH_SELF)
        /* #1283: an Encoder-N thread that is not parked may still take
         * ch->lock */
        for (i = 0; i < P2_ALL_CHANNELS; i++) {
            P2PushThread *t = &p2_push_thr[i];

            pthread_mutex_lock(&t->mx);
            busy |= t->busy != 0;
            pthread_mutex_unlock(&t->mx);
        }
#endif
        if (!busy)
            break;
        usleep(1000);
    }
    if (busy)
        return -1;
#if defined(P2_PUSH_SELF)
    /* #1319 N4: stop and join the Encoder-N threads (nothing is receiving
     * any more, they are parked), so no live thread outlives the locks */
    for (i = 0; i < P2_ALL_CHANNELS; i++) {
        P2PushThread *t = &p2_push_thr[i];
        int join;

        pthread_mutex_lock(&t->mx);
        join = t->started == 1;
        if (join) {
            t->quit = 1;
            pthread_cond_signal(&t->kick);
        }
        pthread_mutex_unlock(&t->mx);
        if (join) {
            (void)pthread_join(t->tid, NULL);
            pthread_mutex_lock(&t->mx);
            t->started = 0;
            t->quit = 0;
            pthread_mutex_unlock(&t->mx);
        }
    }
#endif
    return 0;
}

#if defined(P2_PUSH_SELF)
/* #1283: the longest one Encoder-N round waits for a capture frame before it
 * checks push_on again (StopRecvPic clears receiving, which ends the wait
 * earlier). */
#define P2_PUSH_SELF_WAIT_MS 200u
/* ring-full wait round of Encoder-N (a release broadcasts push_cond) */
#define P2_PUSH_SELF_FULL_WAIT_US 20000u

/*
 * #1283, T41/T40: the Encoder-N thread of a video channel.  Vendor T41
 * 1.2.5 (imp_encoder.c.o): the group's module_thread (module.c.o 0x2c0)
 * runs on_encoder_group_data_update 0x3488 for every frame the FrameSource
 * group delivers, which encodes it (AL_Codec_Encode_Process call at 0x4008)
 * and queues the stream; IMP_Encoder_PollingStream 0x8710 only waits for a
 * finished stream (video_sem_timedwait call at 0x88b0).  OpenIMP's T41/T40
 * FrameSource has no capture worker, so the thread waits for the frame of
 * its source channel itself (the same wait PollingStream used to do), then
 * encodes it into the push ring.  The application's poll order no longer
 * decides when VPU0 gets work: a single-threaded application that waits
 * for a JPEG (VPU1 over IVDC) first used to leave VPU0 without a job, and
 * the IVDC JPEG job timed out (#1283).  A JPEG channel of a non-IVDC path
 * stays on demand (its poll takes the copy this thread fans out); a pushed
 * IVDC JPEG also runs here and only waits for that copy (#1319).
 */
static void *p2_push_self_thread(void *arg)
{
    int i = (int)(intptr_t)arg;
    P2PushThread *t = &p2_push_thr[i];
    P2EncoderChannel *ch = &p2_channels[i];
    char name[16];
    int was_full = 0;

    snprintf(name, sizeof(name), "Encoder-%d", i);
    prctl(PR_SET_NAME, name);
    for (;;) {
        uint64_t start;
        int full, src;

        pthread_mutex_lock(&t->mx);
        while (!__atomic_load_n(&ch->push_on, __ATOMIC_ACQUIRE) &&
               !t->quit) {
            t->busy = 0;
            t->asleep = 1;
            pthread_cond_wait(&t->kick, &t->mx);
            t->asleep = 0;
        }
        if (t->quit) {
            t->busy = 0;
            pthread_mutex_unlock(&t->mx);
            return NULL;
        }
        t->busy = 1;
        pthread_mutex_unlock(&t->mx);
        /* every stream slot is taken (one held by the application, the
         * rest finished and unread): wait for a release instead of
         * taking frames (the vendor keeps them in its frame queue too) */
        pthread_mutex_lock(&ch->lock);
        full = !p2_push_room(ch) && ch->receiving && !ch->closing;
        if (full) {
            struct timespec until;

            if (!was_full)
                ch->push_full++;    /* once per full episode */
            openimp_deadline_mono(&until, P2_PUSH_SELF_FULL_WAIT_US);
            (void)pthread_cond_timedwait(&ch->push_cond, &ch->lock, &until);
        }
        src = ch->source_channel;
        pthread_mutex_unlock(&ch->lock);
        was_full = full;
        if (full)
            continue;
        start = p2_monotonic_us();
        if (p2_push_encode_one(i, src,
                               P2_PUSH_SELF_WAIT_MS) != 0 &&
            p2_monotonic_us() - start < 2000u)
            usleep(5000);       /* not receiving / no codec yet: no spin */
    }
    return NULL;
}

/* StartRecvPic of a push channel: start (once) and wake its Encoder-N
 * thread.  Called without ch->lock. */
static void p2_push_self_start(int i)
{
    P2PushThread *t;

    if (i < 0 || i >= P2_ALL_CHANNELS)
        return;
    pthread_once(&p2_push_thr_once, p2_push_thr_init);
    t = &p2_push_thr[i];
    pthread_mutex_lock(&t->mx);
    if (!t->started) {
        pthread_t th;
        pthread_attr_t a;
        struct sched_param sp = { .sched_priority = 0 };

        pthread_attr_init(&a);
        /* normal policy, not the application thread's (#920 L2); joined
         * by p2_push_quiesce (#1319 N4) */
        pthread_attr_setinheritsched(&a, PTHREAD_EXPLICIT_SCHED);
        pthread_attr_setschedpolicy(&a, SCHED_OTHER);
        pthread_attr_setschedparam(&a, &sp);
        t->started = pthread_create(&th, &a, p2_push_self_thread,
                                    (void *)(intptr_t)i) == 0;
        t->tid = th;
        pthread_attr_destroy(&a);
        if (!t->started)        /* the next StartRecvPic tries again (#2347) */
            IMP_LOG_ERR("Encoder", "chn %d: no encoder thread, no stream until StartRecvPic runs again\n", i);
    }
    pthread_cond_signal(&t->kick);
    pthread_mutex_unlock(&t->mx);
}
#else
/* Called by the FrameSource capture worker after it published a frame of
 * source_channel (framesource_tseries.c): encode it for every bound video
 * channel (on_encoder_group_data_update -> do_channel_process_h264e). */
int OpenIMP_FS_PushEncode(int source_channel)
{
    int i, kicked = 0;
    P2PushSource *ps = NULL;

    if (source_channel >= 0 && source_channel < P2_MAX_SOURCE_CHANNELS &&
        p2_push_thread_on()) {
        pthread_once(&p2_push_thr_once, p2_push_thr_init);
        ps = &p2_push_src[source_channel];
        pthread_mutex_lock(&ps->mx);
        ps->tag = VBMReadyTag(source_channel);
    }
    for (i = 0; i < P2_ALL_CHANNELS; i++) {
        P2EncoderChannel *ch = &p2_channels[i];
        P2PushThread *t = &p2_push_thr[i];

        if (!__atomic_load_n(&ch->push_on, __ATOMIC_ACQUIRE) ||
            ch->source_channel != source_channel)
            continue;
        if (!p2_push_thread_on()) {
            (void)p2_push_encode_one(i, source_channel, 0u);
            continue;
        }
        pthread_once(&p2_push_thr_once, p2_push_thr_init);
        pthread_mutex_lock(&t->mx);
        if (!t->started) {
            pthread_t th;
            pthread_attr_t a;

            struct sched_param sp = { .sched_priority = 0 };

            pthread_attr_init(&a);
            pthread_attr_setdetachstate(&a, PTHREAD_CREATE_DETACHED);
            /* #920 L2: normal policy like the vendor Encoder-N thread,
             * not the policy of the capture worker that creates it
             * (OPENIMP_FS_RT=1 makes that one SCHED_FIFO) */
            pthread_attr_setinheritsched(&a, PTHREAD_EXPLICIT_SCHED);
            pthread_attr_setschedpolicy(&a, SCHED_OTHER);
            pthread_attr_setschedparam(&a, &sp);
            t->started = pthread_create(&th, &a, p2_push_thread,
                                        (void *)(intptr_t)i) == 0 ? 1 : -1;
            pthread_attr_destroy(&a);
        }
        if (t->started > 0) {
            t->source = source_channel;
            /* at most one picture waits: a later frame supersedes it in
             * the ready queue, which gives the older one back */
            if (t->pending < 2u) {
                t->pending++;
                if (ps)
                    ps->inflight++;
            }
            if (p2_lockstat_on()) {
                p2_lockstat[i].kick_us = (uint32_t)p2_monotonic_us();
                /* the first kick of a sleep counts (a second one before
                 * the wake would hide the first one's wait) */
                if (t->asleep && !p2_lockstat[i].kick_idle_us)
                    p2_lockstat[i].kick_idle_us = p2_lockstat[i].kick_us;
            }
            pthread_cond_signal(&t->kick);
            kicked++;
        }
        pthread_mutex_unlock(&t->mx);
        if (t->started < 0)
            (void)p2_push_encode_one(i, source_channel, 0u);
    }
    if (ps)
        pthread_mutex_unlock(&ps->mx);
    return kicked;
}
#endif /* P2_PUSH_SELF */
#endif

#if defined(PLATFORM_T23)
/*
 * OPENIMP_T23_PACE_STATS=<seconds>: per encoder channel, where the time of
 * a PollingStream cycle goes - the output-rate pacing sleep, the wait for a
 * capture frame, the encode (Helix worker round trip) and the stream
 * collection - plus how old the encoded frames are.  Off by default.
 */
typedef struct {
    uint64_t window_start_us;
    uint64_t frames;
    uint64_t early;             /* returned before the frame was due */
    uint64_t pace_us;
    uint64_t wait_us;
    uint64_t prep_us;           /* OSD, the shared encoder lock, JPEG copy */
    uint64_t encode_us;
    uint64_t collect_us;
    uint64_t age_us;
    uint64_t max_wait_us;
    uint64_t max_encode_us;
    uint64_t max_age_us;
} T23PaceStats;

static T23PaceStats t23_pace_stats[P2_MAX_CHANNELS];

static uint64_t t23_pace_interval_us(void)
{
    static long seconds = -1;

    if (seconds < 0) {
        const char *text = getenv("OPENIMP_T23_PACE_STATS");

        seconds = text ? strtol(text, NULL, 10) : 0;
        if (seconds < 0)
            seconds = 0;
    }
    return (uint64_t)seconds * 1000000u;
}

static void t23_pace_account(int channel, uint64_t start_us,
                             uint64_t paced_us, uint64_t got_us,
                             uint64_t frame_us,
                             uint64_t encoded_us, uint64_t done_us,
                             int have_frame, uint64_t captured)
{
    T23PaceStats *st = &t23_pace_stats[channel];
    uint64_t interval = t23_pace_interval_us();
    uint64_t now_ts;
    uint64_t value;

    if (!interval)
        return;
    if (!st->window_start_us)
        st->window_start_us = start_us;
    if (!have_frame) {
        st->early++;
    } else {
        st->frames++;
        st->pace_us += paced_us - start_us;
        value = got_us - paced_us;
        st->wait_us += value;
        if (value > st->max_wait_us)
            st->max_wait_us = value;
        st->prep_us += frame_us - got_us;
        value = encoded_us - frame_us;
        st->encode_us += value;
        if (value > st->max_encode_us)
            st->max_encode_us = value;
        st->collect_us += done_us - encoded_us;
        now_ts = IMP_System_GetTimeStamp();
        if (captured && now_ts > captured) {
            value = now_ts - captured;
            st->age_us += value;
            if (value > st->max_age_us)
                st->max_age_us = value;
        }
    }
    if (done_us - st->window_start_us < interval)
        return;
    if (st->frames) {
        uint64_t n = st->frames;
        uint64_t span = done_us - st->window_start_us;

        IMP_LOG(LOG_NOTICE, "Encoder",
                "T23 pace ch=%d: %llu.%01llu fps (%llu frames, %llu early) "
                "cycle %llu pace %llu wait %llu/%llu prep %llu "
                "encode %llu/%llu "
                "collect %llu age %llu/%llu us (avg/max)",
                channel,
                (unsigned long long)(n * 1000000u / span),
                (unsigned long long)(n * 10000000u / span % 10u),
                (unsigned long long)n, (unsigned long long)st->early,
                (unsigned long long)(span / n),
                (unsigned long long)(st->pace_us / n),
                (unsigned long long)(st->wait_us / n),
                (unsigned long long)st->max_wait_us,
                (unsigned long long)(st->prep_us / n),
                (unsigned long long)(st->encode_us / n),
                (unsigned long long)st->max_encode_us,
                (unsigned long long)(st->collect_us / n),
                (unsigned long long)(st->age_us / n),
                (unsigned long long)st->max_age_us);
    }
    memset(st, 0, sizeof(*st));
    st->window_start_us = done_us;
}
#endif

#if defined(PLATFORM_T23) || defined(PLATFORM_T30) /* T30: T21, T20 and the real T30 */
/* ---- pad frames -----------------------------------------------------------
 * Stock T23 1.3.0 IMP_Encoder_SetPadFrameAttr (0x548dc) / IMP_Encoder_PadFrame
 * (0x54a3c) / do_channel_process, the same in T21 1.0.33 and T20/T10 3.12.0
 * (channel < 6 there, < 9 on T23): the application hands in processed copies
 * of captured frames (IMPFrameInfo, time stamp at +0x28 on T23, +0x20 on the
 * T21 family, as in each stock do_channel_process) with a release
 * callback; while pad frames are enabled every captured frame is encoded
 * from the pad frame that matches it instead, and a captured frame without
 * one is not encoded.  Attribute (32 bytes): word 1 = match the time stamps
 * (0: take the next pad frame), words 2/3 = tolerance lo/hi.  Matching (the
 * stock arithmetic): d = |(int32)(captured.lo - pad.lo)|; within tolerance
 * when tol.hi > d >> 31 (unsigned) or tol.hi == d >> 31 and d <= tol.lo;
 * else a newer pad frame waits for its capture (this capture is skipped)
 * and an older one is released and the next one is tried.  The queue waits
 * up to one frame interval for a pad frame / for room.  Pad frames use the
 * encoder's input layout (luma width x align16(height), chroma after it).
 * T30 1.0.5 (SetPadFrameAttr 0xc2bcc, PadFrame 0xc2d2c, do_channel_process_h264e
 * in the Ghidra numbering of project t30lib): the T21 design, six channels, the
 * 32-byte attribute in the channel record, time stamp at +0x20 (the T21 frame
 * layout), the same tolerance test and refusal order. */
#define P2_PAD_DEPTH 8
#if defined(PLATFORM_T23)
#define P2_PAD_CHANNELS 9
#else
#define P2_PAD_CHANNELS 6
#endif

static struct {
    int enable;
    uint8_t attr[32];
    P2PadNode n[P2_PAD_DEPTH];
    unsigned int head, count;
} p2_pad[P2_MAX_CHANNELS];
static pthread_mutex_t p2_pad_lock = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t p2_pad_cond = PTHREAD_COND_INITIALIZER;
/* monotonic clock for the timed waits (a clock step must not stretch them) */
static void __attribute__((constructor)) p2_pad_cond_init(void)
{
    openimp_cond_init_mono(&p2_pad_cond);
}

static int p2_pad_channel(int channel)
{
    return channel >= 0 && channel < P2_PAD_CHANNELS && p2_valid_channel(channel);
}

static uint32_t p2_pad_interval_us(int channel)
{
    P2EncoderChannel *ch = &p2_channels[channel];
    uint32_t num, den;

    pthread_mutex_lock(&ch->lock);
    num = ch->attr.rcAttr.outFrmRate.frmRateNum;
    den = ch->attr.rcAttr.outFrmRate.frmRateDen;
    pthread_mutex_unlock(&ch->lock);
    return num && den ? (uint32_t)((1000000ull * den) / num) : 40000u;
}

static void p2_pad_deadline(struct timespec *ts, uint32_t wait_us)
{
    openimp_deadline_mono(ts, wait_us);
}

int IMP_Encoder_SetPadFrameAttr(int channel, int enable, const void *attr)
{
    int created;

    if (!p2_pad_channel(channel))
        return -1;
    EncoderInit();
    pthread_mutex_lock(&p2_channels[channel].lock);
    created = p2_channels[channel].created;
    pthread_mutex_unlock(&p2_channels[channel].lock);
    if (!created)                   /* stock: 0, nothing stored */
        return 0;
    pthread_mutex_lock(&p2_pad_lock);
    p2_pad[channel].enable = enable != 0;
    if (enable && attr)
        memcpy(p2_pad[channel].attr, attr, sizeof(p2_pad[channel].attr));
    pthread_mutex_unlock(&p2_pad_lock);
    return 0;
}

int IMP_Encoder_PadFrame(int channel, void *frame, void *priv,
                         void (*release)(void *frame, void *priv))
{
    struct timespec ts;
    int state;

    if (!p2_pad_channel(channel) || !frame)
        goto refuse;
    EncoderInit();
    /* stock order: registered group, started stream, channel state 1 */
    pthread_mutex_lock(&p2_channels[channel].lock);
    state = !p2_channels[channel].registered || !p2_channels[channel].receiving ? -1 :
            !p2_channels[channel].created ? 1 : 0;
    pthread_mutex_unlock(&p2_channels[channel].lock);
    if (state < 0)
        goto refuse;
    if (state == 1)
        return 0;                   /* stock: not handed back, 0 */
    pthread_mutex_lock(&p2_pad_lock);
    if (!p2_pad[channel].enable) {
        pthread_mutex_unlock(&p2_pad_lock);
        goto refuse;
    }
    p2_pad_deadline(&ts, p2_pad_interval_us(channel));
    while (p2_pad[channel].count == P2_PAD_DEPTH)
        if (pthread_cond_timedwait(&p2_pad_cond, &p2_pad_lock, &ts) != 0 &&
            p2_pad[channel].count == P2_PAD_DEPTH) {
            pthread_mutex_unlock(&p2_pad_lock);
            goto refuse;
        }
    {
        unsigned int at = (p2_pad[channel].head + p2_pad[channel].count) % P2_PAD_DEPTH;

        p2_pad[channel].n[at].frame = frame;
        p2_pad[channel].n[at].priv = priv;
        p2_pad[channel].n[at].release = release;
        p2_pad[channel].count++;
    }
    pthread_cond_broadcast(&p2_pad_cond);
    pthread_mutex_unlock(&p2_pad_lock);
    return 0;
refuse:
    IMP_LOG_LIMITED(LOG_ERR, "Encoder", "IMP_Encoder_PadFrame: chn %d frame %p refused", channel, frame);
    if (release)
        release(frame, priv);
    return -1;
}

static int64_t p2_pad_ts(const void *frame)
{
    int64_t t;

    memcpy(&t, (const uint8_t *)frame + offsetof(IMPFrameInfo, timeStamp), sizeof(t));
    return t;
}

/* PollingStream, captured frame src: 0 = no pad frames (encode src),
 * 1 = encode node->frame instead (then p2_pad_release), -1 = do not encode src. */
static int p2_pad_select(int channel, const void *src, uint32_t wait_us, P2PadNode *node)
{
    struct timespec ts;
    int ret = 0;

    if (!p2_pad_channel(channel) || !src)
        return 0;
    pthread_mutex_lock(&p2_pad_lock);
    if (!p2_pad[channel].enable)
        goto out;
    p2_pad_deadline(&ts, wait_us);
    for (;;) {
        P2PadNode *h;
        uint32_t w1, tol_lo, tol_hi, d, dhi;
        int64_t st, pt;

        while (!p2_pad[channel].count)
            if (pthread_cond_timedwait(&p2_pad_cond, &p2_pad_lock, &ts) != 0 &&
                !p2_pad[channel].count) {
                ret = -1;
                goto out;
            }
        h = &p2_pad[channel].n[p2_pad[channel].head];
        memcpy(&w1, p2_pad[channel].attr + 4, 4);
        memcpy(&tol_lo, p2_pad[channel].attr + 8, 4);
        memcpy(&tol_hi, p2_pad[channel].attr + 12, 4);
        st = p2_pad_ts(src);
        pt = p2_pad_ts(h->frame);
        d = (uint32_t)st - (uint32_t)pt;
        d = (int32_t)d < 0 ? 0u - d : d;
        dhi = (uint32_t)((int32_t)d >> 31);
        if (!w1 || tol_hi > dhi || (tol_hi == dhi && d <= tol_lo)) {
            *node = *h;
            p2_pad[channel].head = (p2_pad[channel].head + 1) % P2_PAD_DEPTH;
            p2_pad[channel].count--;
            pthread_cond_broadcast(&p2_pad_cond);
            ret = 1;
            goto out;
        }
        if (pt > st) {              /* newer: waits for its capture */
            ret = -1;
            goto out;
        }
        {                           /* older: back to the application, try the next */
            P2PadNode old = *h;

            p2_pad[channel].head = (p2_pad[channel].head + 1) % P2_PAD_DEPTH;
            p2_pad[channel].count--;
            pthread_cond_broadcast(&p2_pad_cond);
            pthread_mutex_unlock(&p2_pad_lock);
            if (old.release)
                old.release(old.frame, old.priv);
            pthread_mutex_lock(&p2_pad_lock);
        }
    }
out:
    pthread_mutex_unlock(&p2_pad_lock);
    return ret;
}

static void p2_pad_release(const P2PadNode *node)
{
    if (node && node->release)
        node->release(node->frame, node->priv);
}

/* DestroyChn: queued pad frames go back to the application, pad mode off */
static void p2_pad_flush(int channel)
{
    P2PadNode q[P2_PAD_DEPTH];
    unsigned int n = 0, i;

    if (!p2_pad_channel(channel))
        return;
    pthread_mutex_lock(&p2_pad_lock);
    while (p2_pad[channel].count) {
        q[n++] = p2_pad[channel].n[p2_pad[channel].head];
        p2_pad[channel].head = (p2_pad[channel].head + 1) % P2_PAD_DEPTH;
        p2_pad[channel].count--;
    }
    p2_pad[channel].enable = 0;
    pthread_cond_broadcast(&p2_pad_cond);
    pthread_mutex_unlock(&p2_pad_lock);
    for (i = 0; i < n; i++)
        p2_pad_release(&q[i]);
}
#endif

static int p2_polling_entry(int channel, uint32_t timeout_ms)
{
    P2EncoderChannel *ch;
    int ret;

    /* Vendor 0x85734/0x85740 (log line 2468): `slti v0,a0,9` rejects the
     * channel range before anything else. */
    if (!p2_valid_channel(channel)) {
        IMP_LOG_LIMITED(LOG_ERR, "Encoder", "Invalid Channel Num: %d",
                        channel);
        return P2_EC_CHN;
    }
    ch = &p2_channels[channel];
    pthread_mutex_lock(&ch->lock);
    /* Vendor 0x85768/0x858e0 (log line 2474): `lw a3,0(a1); bltz a3` --
     * the descriptor doubles as the created flag, so a channel that was
     * never created has nothing to poll. Vendor 0x85774/0x85810 (log line
     * 2479): `lbu a1,264(a1); beqz a1` then refuses an unregistered
     * channel. Both paths return -1; OpenIMP used to fall through into the
     * poll and report a timeout instead.  T41 1.2.6 0x8c08 returns codes:
     * 0x80040001 (0x8c70), not created 0x80040008 (0x8cfc), record +284
     * (registered, cleared by UnRegisterChn 0x7f70) zero 0x80040020
     * (0x8d68); "closing" below is OpenIMP's -1. */
    if (!ch->created) {
        pthread_mutex_unlock(&ch->lock);
        IMP_LOG_LIMITED(LOG_ERR, "Encoder",
                        "%s: Encoder Channel%d hasn't been created",
                        "IMP_Encoder_PollingStream", channel);
        return P2_EC_NOCHN;
    }
    if (!ch->registered) {
        pthread_mutex_unlock(&ch->lock);
        IMP_LOG_LIMITED(LOG_ERR, "Encoder",
                        "%s: Encoder Channel%d hasn't been registed",
                        "IMP_Encoder_PollingStream", channel);
        return P2_EC_NOREG;
    }
    if (ch->closing) {
        pthread_mutex_unlock(&ch->lock);
        return -1;
    }
    __atomic_add_fetch(&ch->in_poll, 1, __ATOMIC_RELEASE);
#if defined(P2_PUSH)
    if (ch->push_on) {
        ret = p2_push_wait(ch, timeout_ms);
        __atomic_store_n(&ch->last_poll_us, p2_monotonic_us(), __ATOMIC_RELEASE);
        if (--ch->in_poll == 0)
            pthread_cond_broadcast(&ch->poll_idle);
        pthread_mutex_unlock(&ch->lock);
        return ret;
    }
#endif
    pthread_mutex_unlock(&ch->lock);
    /* Two threads polling one channel (an application thread next to the
     * GetFd pump, or a drain thread) must not both feed the encoder: the
     * second Process failed against the stream the first still held and
     * its PollingStream returned -1 although frames were flowing.  The
     * second poller waits for the first, then takes the stream it left
     * (raw_stream) or encodes the next frame within what remains of its
     * own timeout. */
    {
        uint64_t start_us = p2_monotonic_us();
        uint64_t spent_ms;

        pthread_mutex_lock(&ch->poll_serial);
        for (;;) {
            spent_ms = (p2_monotonic_us() - start_us) / 1000u;
            ret = p2_polling_stream(channel,
                                    spent_ms >= timeout_ms ? 0u
                                        : timeout_ms - (uint32_t)spent_ms, 0);
#if defined(PLATFORM_T23)
            /* IMP_Encoder_Setframelossthd: a dropped picture is no stream,
             * not an error; wait for the next one within the timeout as the
             * OEM PollingStream does (its stream thread drops silently). */
            if (ret != 0 && ch->codec &&
                AL_Codec_Encode_FrameLossDropped(ch->codec) &&
                (p2_monotonic_us() - start_us) / 1000u < timeout_ms)
                continue;
#endif
            break;
        }
        pthread_mutex_unlock(&ch->poll_serial);
    }
    pthread_mutex_lock(&ch->lock);
    __atomic_store_n(&ch->last_poll_us, p2_monotonic_us(), __ATOMIC_RELEASE);
    if (--ch->in_poll == 0)
        pthread_cond_broadcast(&ch->poll_idle);
    pthread_mutex_unlock(&ch->lock);
    return ret;
}

/* #2356 (review E1b-43): timeout 0 waits without a limit like the vendor
 * (T41 1.2.6 IMP_Encoder_PollingStream 0x8d78 beqz a1 -> 0x8db8 sem_wait,
 * T40 1.3.1 0x5c7c -> 0x5cbc, T31 1.1.6 0x6430 -> 0x6438; #2482: T10/T20
 * 3.12.0 0x46b38 -> 0x46b40, T21 1.0.33 0x447c4 -> 0x44834, T23 1.3.0 0x51be4
 * -> 0x51bf0, T30 1.0.5 0xaf7ac -> 0xaf7b8); OpenIMP returned at once.  As on T32/T33 (#2267) StopRecvPic, UnRegisterChn and DestroyChn
 * end the wait (-1, BEYOND_VENDOR): it runs in slices so that teardown,
 * which waits for every poll in progress, is never held up for long. */
#define P2_POLL0_SLICE_MS 50u

/* The poll holds the channel lock or its poll count while it waits: a thread that is cancelled there would keep them and
 * StopRecvPic / DestroyChn would never return (the vendor waits in sem_wait without a lock).  The cancel takes effect after the wait. */
static int p2_polling_wait(int channel, uint32_t timeout_ms)
{
    int old, ret;

    pthread_setcancelstate(PTHREAD_CANCEL_DISABLE, &old);
    ret = p2_polling_entry(channel, timeout_ms);
    pthread_setcancelstate(old, NULL);
    pthread_testcancel();
    return ret;
}

int IMP_Encoder_PollingStream(int channel, uint32_t timeout_ms)
{
    P2EncoderChannel *ch;
    unsigned int gen;
    int ret;

    if (timeout_ms || !p2_valid_channel(channel))
        return p2_polling_wait(channel, timeout_ms);
    ch = &p2_channels[channel];
    pthread_mutex_lock(&ch->lock);
    gen = ch->stop_gen;
    pthread_mutex_unlock(&ch->lock);
    ret = p2_polling_wait(channel, P2_POLL0_SLICE_MS);
    for (;;) {
        uint64_t t0;
        int end;

        if (ret != -1)
            return ret;     /* a stream, or a refusal code at entry */
        pthread_mutex_lock(&ch->lock);
        end = ch->closing > 0 || !ch->created || !ch->registered ||
              ch->stop_gen != gen;
        pthread_mutex_unlock(&ch->lock);
        if (end)
            return -1;
        t0 = p2_monotonic_us();
        ret = p2_polling_wait(channel, P2_POLL0_SLICE_MS);
        /* not receiving yet: the slice returns at once, do not spin */
        if (ret == -1 && p2_monotonic_us() - t0 < 1000u)
            p2_sleep_us(P2_POLL0_SLICE_MS * 1000u);
        if (ret != 0 && ret != -1)
            return -1;      /* UnRegisterChn / DestroyChn came in between */
    }
}

#if defined(PLATFORM_T20)
/* The ISP sharpness is one global value: deciding the next step (under the
 * channel lock) and handing it to the ISP must not interleave with a run-time
 * SetChnDemask that restores the application's sharpness, else a picture that
 * was decided while the demask was on could set the override after the restore
 * and leave it stuck (review 1103 L1).  Lock order: p2_demask_isp_lock, then the
 * channel lock. */
static pthread_mutex_t p2_demask_isp_lock = PTHREAD_MUTEX_INITIALIZER;

/* OEM do_channel_process_h264e after i264e_encode: with the demask enabled
 * the strategy runs again, the channel's sharpness word steps by 0x14
 * towards 0 (active) or 0x80 (idle) and goes to the ISP with
 * IMP_ISP_Tuning_SetSharpness_internal(value, value != 0x80) (mode 1 = demask
 * override, mode 0 = the application's own sharpness again); then the QP the
 * encoder reported for this picture becomes the measure of the next one. */
static void p2_demask_after_picture(P2EncoderChannel *ch, int channel)
{
    int qp = 0;
    int call = 0, mode = 0, active = 0;
    uint32_t value = 0;

    pthread_mutex_lock(&p2_demask_isp_lock);
    pthread_mutex_lock(&ch->lock);
    if (ch->demask.enable) {
        active = demask_after_picture(&ch->demask, &value, &mode);
        call = 1;
    }
    (void)AL_Codec_Encode_GetPictureQp(ch->codec, &qp);
    demask_picture_qp(&ch->demask, qp);
    pthread_mutex_unlock(&ch->lock);
    if (call) {
        if (ch->demask_logs++ < 16u || ch->demask_logs % 300u == 0u)
            IMP_TRACE_LOG("Encoder", "ch %d demask: qp %d %s, sharpness 0x%02x (mode %d)",
                          channel, qp, active ? "active" : "idle", (unsigned int)value, mode);
        (void)IMP_ISP_Tuning_SetSharpness_internal(value, mode);
    }
    pthread_mutex_unlock(&p2_demask_isp_lock);
}
#endif

#if defined(PLATFORM_T23)
#include "t23/openimp_t23_ivdc_pace.h"
/*
 * #807: an encoder channel fed by IVDC direct mode is kicked on the
 * frame-start event, like the vendor (no output-rate timer), and its rate
 * is the vendor frame-count mask (openimp_t23_ivdc_pace.h).
 * Default ON (the vendor model); OPENIMP_T23_IVDC_PUSH=0 turns it off.  Beyond the vendor,
 * default off: OPENIMP_T23_IVDC_STALE_US=N skips an event older than N us
 * at the kick (no IDR; the vendor kicks it late).
 */
static T23IvdcPace p2_ivdc_pace[P2_ALL_CHANNELS];
static unsigned int p2_ivdc_kicks[P2_ALL_CHANNELS];
static unsigned int p2_ivdc_mask_skips[P2_ALL_CHANNELS];
static unsigned int p2_ivdc_drained[P2_ALL_CHANNELS];
static unsigned int p2_ivdc_stale[P2_ALL_CHANNELS];

static int p2_ivdc_push_on(void)
{
    static int on = -1;
    const char *e;

    if (on < 0) {
        /* default on (vendor push model); with the FIFO fix (open-tx-isp
         * 6a244b1b6) the kick no longer aborts more jobs, see CHANGELOG #807 */
        e = getenv("OPENIMP_T23_IVDC_PUSH");
        on = !(e && e[0] == '0');
    }
    return on;
}

static uint64_t p2_ivdc_stale_us(void)
{
    static int64_t v = -1;
    const char *e;

    if (v < 0) {
        e = getenv("OPENIMP_T23_IVDC_STALE_US");
        v = e ? strtoll(e, NULL, 0) : 0;
        if (v < 0)
            v = 0;
    }
    return (uint64_t)v;
}

static int64_t p2_ivdc_frame_ts(const void *frame)
{
    int64_t ts;

    memcpy(&ts, (const uint8_t *)frame + 0x28, sizeof(ts));
    return ts;
}

/* *frame was just taken.  Moves to the newest ready event (older ones are
 * released: their picture is gone from the live ring), steps the vendor
 * mask once per input event.  Returns 0 to code *frame, 1 when it was
 * released (wait for the next event). */
static int p2_ivdc_pick(int channel, int source, void **frame,
                        unsigned int out_fps)
{
    T23IvdcPace *pace = &p2_ivdc_pace[channel];
    void *next = NULL;
    int keep;
    uint64_t stale = p2_ivdc_stale_us();

    (void)t23_ivdc_pace_input(pace, (uint64_t)p2_ivdc_frame_ts(*frame),
                              out_fps);
    keep = t23_ivdc_pace_take(pace);
    while (VBMGetFrame(source, &next) == 0) {
        (void)p2_release_source_frame(source, *frame);
        p2_ivdc_drained[channel]++;
        *frame = next;
        (void)t23_ivdc_pace_input(pace, (uint64_t)p2_ivdc_frame_ts(next),
                                  out_fps);
        /* a kept slot of a replaced event passes to the newest */
        keep |= t23_ivdc_pace_take(pace);
    }
    if (!keep) {
        p2_ivdc_mask_skips[channel]++;
        (void)p2_release_source_frame(source, *frame);
        *frame = NULL;
        return 1;
    }
    if (stale) {
        int64_t age = IMP_System_GetTimeStamp() - p2_ivdc_frame_ts(*frame);

        if (age > (int64_t)stale) {
            p2_ivdc_stale[channel]++;
            (void)p2_release_source_frame(source, *frame);
            *frame = NULL;
            return 1;
        }
    }
    if (++p2_ivdc_kicks[channel] % 750u == 1u)
        IMP_LOG_INFO("Encoder", "ch %d IVDC push: kicks %u, mask skips %u, "
                     "drained %u, stale %u (input %u fps -> %u)",
                     channel, p2_ivdc_kicks[channel],
                     p2_ivdc_mask_skips[channel], p2_ivdc_drained[channel],
                     p2_ivdc_stale[channel], pace->in_fps, out_fps);
    return 0;
}
#endif

/*
 * #962-#968: an output rate below the sensor rate is the vendor frame-count
 * keep mask (p2_fps_mask.h): the source rate is the sensor rate the ISP
 * hands to the FrameSource (set_framesource_fps, carried on every vendor
 * frame), one mask step per frame the encoder takes, a skipped frame goes
 * back at once; out >= src codes every frame as it comes (the vendor mask
 * is all ones then).  Without a known sensor rate or with a window over 64
 * frames (both a vendor error) the wall-clock pacing below stays.  Video channels only
 * (the vendor JPEG path has no mask).  OPENIMP_ENC_FPS_MASK=0: old pacing.
 */
extern int OpenIMP_EncoderSourceFps(uint32_t *num, uint32_t *den)
    __attribute__((weak));

static int p2_fps_mask_env_on(void)
{
    static int on = -1;

    if (on < 0) {
        const char *e = getenv("OPENIMP_ENC_FPS_MASK");

        on = !(e && e[0] == '0');
    }
    return on;
}

/* Called with ch->lock held: 1 when the mask decides this poll's frames. */
static int p2_fps_mask_poll(int channel, const P2EncoderChannel *ch,
                            uint32_t out_num, uint32_t out_den)
{
    uint32_t src_num, src_den;

    if (ch->codec_type == IMP_ENC_TYPE_JPEG || !p2_fps_mask_env_on() ||
        !OpenIMP_EncoderSourceFps ||
        OpenIMP_EncoderSourceFps(&src_num, &src_den) != 0)
        return 0;
    /* 1: mask, 0: out >= src, every frame as it comes (vendor len ==
     * keep); -1: the vendor rule does not apply, wall-clock pacing */
    return p2_fps_mask_update(&p2_fps_masks[channel], src_num, src_den,
                              out_num, out_den) >= 0;
}

#if defined(PLATFORM_T23)
/* #986, called with ch->lock held before the picture: the vendor T23
 * do_channel_process codes at min(sensor rate, output rate) and keeps the
 * GOP duration in whole seconds (src/t23/t23_enc_rate.h); the channel
 * attributes keep the configured values.  OPENIMP_T23_ENC_RATE=0: the
 * codec keeps the configured rate and GOP. */
static void p2_t23_enc_rate_poll(int channel, P2EncoderChannel *ch,
                                 uint32_t out_num, uint32_t out_den)
{
    static int on = -1;
    T23EncRate *r = &p2_t23_enc_rates[channel];
    uint32_t src_num, src_den;
    IMPEncoderFrmRate rate;

    if (on < 0) {
        const char *e = getenv("OPENIMP_T23_ENC_RATE");

        on = !(e && e[0] == '0');
    }
    if (!on || ch->codec_type != IMP_ENC_TYPE_AVC || !ch->codec ||
        !OpenIMP_EncoderSourceFps ||
        OpenIMP_EncoderSourceFps(&src_num, &src_den) != 0)
        return;
    if (!r->valid)
        t23_enc_rate_init(r, out_num, out_den, ch->attr.rcAttr.maxGop);
    if (!t23_enc_rate_step(r, src_num, src_den, out_num, out_den))
        return;
    rate.frmRateNum = r->num;
    rate.frmRateDen = r->den;
    (void)AL_Codec_Encode_SetFrameRate(ch->codec, &rate);
    if (r->gop)
        (void)AL_Codec_Encode_SetGopLength(ch->codec, (int)r->gop);
    IMP_LOG_INFO("Encoder", "ch %d encoder rate %u/%u gop %u (sensor %u/%u, "
                 "output %u/%u, gop %u)", channel, r->num, r->den, r->gop,
                 src_num, src_den, out_num, out_den, ch->attr.rcAttr.maxGop);
}
#endif

#if defined(P2_T2X_ENC_RATE)
static int p2_t2x_enc_rate_on(void)
{
    static int on = -1;

    if (on < 0) {
        const char *e = getenv("OPENIMP_ENC_RATE");

        on = !(e && e[0] == '0');
    }
    return on;
}

/* #1001, called with ch->lock held before the picture: the vendor T20/T21
 * do_channel_process_h264e and T30 encoder_get_fps_mask code at
 * min(sensor rate, output rate) (src/t30/t2x_enc_rate.h); the codec glue
 * keeps the GOP in whole seconds and starts the change with an IDR.  The
 * channel attributes keep the configured values.  OPENIMP_ENC_RATE=0: the
 * codec keeps the configured rate. */
static int p2_t2x_enc_rate_eff(const P2EncoderChannel *ch, uint32_t out_num,
                               uint32_t out_den, IMPEncoderFrmRate *eff)
{
    uint32_t src_num, src_den, num, den;

    if (!p2_t2x_enc_rate_on() || ch->codec_type == IMP_ENC_TYPE_JPEG ||
        !OpenIMP_EncoderSourceFps ||
        OpenIMP_EncoderSourceFps(&src_num, &src_den) != 0 ||
        !t2x_enc_rate_pick(src_num, src_den, out_num, out_den, &num, &den))
        return 0;
    eff->frmRateNum = num;
    eff->frmRateDen = den;
    return 1;
}

static void p2_t2x_enc_rate_poll(int channel, P2EncoderChannel *ch,
                                 uint32_t out_num, uint32_t out_den)
{
    IMPEncoderFrmRate eff, cur;

    if (!ch->codec || !p2_t2x_enc_rate_eff(ch, out_num, out_den, &eff))
        return;
    /* against the codec's own rate: SetChnAttrRcMode and friends hand it
     * the configured rate again */
    if (AL_Codec_Encode_GetFrameRate(ch->codec, &cur) == 0 &&
        (uint64_t)cur.frmRateNum * eff.frmRateDen ==
        (uint64_t)eff.frmRateNum * cur.frmRateDen)
        return;
    (void)AL_Codec_Encode_SetFrameRate(ch->codec, &eff);
    IMP_LOG_INFO("Encoder", "ch %d encoder rate %u/%u (output %u/%u)",
                 channel, eff.frmRateNum, eff.frmRateDen, out_num, out_den);
}
#endif

/* One frame the poll took: 1 = code it, 0 = skipped by the mask. */
static int p2_fps_mask_frame(int channel)
{
    P2FpsMask *m = &p2_fps_masks[channel];

    if (p2_fps_mask_take(m)) {
        if (++p2_fps_mask_kept[channel] % 750u == 1u)
            IMP_LOG_INFO("Encoder", "ch %d fps mask: %u/%u -> %u/%u, kept %u "
                         "skipped %u", channel, m->src_num, m->src_den,
                         m->out_num, m->out_den, p2_fps_mask_kept[channel],
                         p2_fps_mask_skips[channel]);
        return 1;
    }
    p2_fps_mask_skips[channel]++;
    return 0;
}

#if defined(PLATFORM_T41) || defined(PLATFORM_T40)
/*
 * Every OSD group between this FrameSource channel and its encoder channels,
 * each once (#2543).  The vendor runs one thread per group (T41 1.2.5
 * module.c module_thread 0x2c0, osd.c osd_update 0x2d08; T40 1.3.1 osd_update
 * 0x2f84): each draws every frame once, in place in the one VBM frame, so
 * groups of the same FrameSource mix there too, without an order between the
 * drawing of one group and the encoder of another.  Here all are drawn first.
 * A JPEG channel fed by the video channel (jpeg_fanout) gets its picture.
 */
static void p2_draw_source_osd(int source, void *frame)
{
    uint32_t done = 0;
    int i;

    for (i = 0; i < P2_MAX_CHANNELS; i++) {
        const P2EncoderChannel *ch = &p2_channels[i];
        const int group = ch->osd_group;

        if (!ch->created || !ch->registered || ch->source_channel != source ||
            group < 0 || group >= 32 || (done & (1u << group)))
            continue;
        if (ch->codec_type == IMP_ENC_TYPE_JPEG &&
            (ch->jpeg_fanout || !__atomic_load_n(&ch->receiving, __ATOMIC_ACQUIRE)))
            continue;
        done |= 1u << group;
        openimp_t23_osd_apply(group, frame);
    }
}
#endif

static int p2_polling_stream(int channel, uint32_t timeout_ms, int push)
{
    static unsigned int trace_count;
#if defined(PLATFORM_T23) || defined(PLATFORM_T30)
    static unsigned int t23_avc_trace_count;
#endif
    P2EncoderChannel *ch;
    void *frame = NULL;
    void *stream = NULL;
    void *user = NULL;
    unsigned int retry;
    unsigned int retries;
    uint32_t fps_num;
    uint32_t fps_den;
    uint64_t interval_us;
#if defined(PLATFORM_T23) || defined(PLATFORM_T30) /* T30: T21, T20 and the real T30 */
    P2PadNode pad = {0};
    int pad_sel = 0;
    int pad_pending = 0;
    int used = FRM_USED_CODE;
#endif
    uint64_t now_us;
    uint64_t frame_deadline_us;
#if defined(PLATFORM_T40)
    uint64_t poll_deadline_us;
#endif
    uint64_t stream_deadline_us;
    uint64_t wait_us;
    uint64_t timeout_us;
    int core_locked = 0;
    int reader_counted = 0;
    int jpeg_may_skip = 0;
    uint64_t stat_got_us = 0;       /* #1072 OPENIMP_P2_LOCKSTAT */
    int stat_encoded = 0;
    int fanout_after_picture = 0;   /* #1072 */
    int result = -1;
    int osd_withhold_jpeg = 0;
#if defined(PLATFORM_T23)
    int t23_ivdc_pic = 0;   /* #1241: this picture comes over IVDC */
#endif
#if defined(PLATFORM_T41)
    int ivdc_frame = 0;     /* #1221: this picture comes over IVDC */
#else
    const int ivdc_frame __attribute__((unused)) = 0;  /* T20/T21 builds use it in no branch */
#endif
    int fps_mask = 0;
    int process_result;
    OpenIMPProfileStamp poll_profile;
#if defined(PLATFORM_T23)
    int ivdc_push = 0;
    unsigned int ivdc_out_fps = 25u;
    uint64_t pace_start_us;
    uint64_t pace_paced_us = 0;
    uint64_t pace_frame_us = 0;
    uint64_t pace_got_us = 0;
    uint64_t pace_encoded_us = 0;
    uint64_t pace_captured = 0;
    int pace_have_frame = 0;
#endif

    if (!p2_valid_channel(channel))
        return -1;
    poll_profile = openimp_profile_begin();
#if defined(PLATFORM_T40)
    poll_deadline_us = p2_monotonic_us() + (uint64_t)timeout_ms * 1000u;
#endif
#if defined(PLATFORM_T23)
    pace_start_us = p2_monotonic_us();
#endif
    if (__sync_add_and_fetch(&trace_count, 1u) <= 8u)
        p2_trace("openimp/P2: PollingStream enter ch=%d timeout=%u\n",
                 channel, timeout_ms);
    ch = &p2_channels[channel];
    if (push && p2_lockstat_on()) {
        uint64_t l0 = p2_monotonic_us();

        pthread_mutex_lock(&ch->lock);
        p2_lockstat_wk_lock(channel, p2_monotonic_us() - l0);
    } else {
        pthread_mutex_lock(&ch->lock);
    }
#if defined(PLATFORM_T31)
    /* #942: vendor 1.1.6 holds MaxStreamCnt streams (semaphore, see
     * P2EncoderChannel.held): a stream the application holds stays with it
     * and the poll encodes the next one while fewer than MaxStreamCnt are
     * held; with all of them held it waits for a ReleaseStream and times
     * out instead of returning a held stream again.  JPEG: only
     * SetMaxStreamCnt(1) waits (its one stream). */
    if (ch->raw_stream && ch->raw_stream_out && !push &&
        (p2_hold_queue(ch) ||
         (ch->max_stream_count == 1 && ch->stream_count_set))) {
        uint64_t until = p2_monotonic_us() + (uint64_t)timeout_ms * 1000u;

        while (ch->raw_stream && ch->raw_stream_out && !p2_hold_room(ch) &&
               ch->receiving && !ch->closing &&
               p2_monotonic_us() < until) {
            pthread_mutex_unlock(&ch->lock);
            p2_sleep_us(1000);
            pthread_mutex_lock(&ch->lock);
        }
        if (ch->raw_stream && ch->raw_stream_out) {
            if (!p2_hold_room(ch)) {
                pthread_mutex_unlock(&ch->lock);
                openimp_profile_end(OPENIMP_PROFILE_ENCODER_POLL, poll_profile);
                return -1;
            }
            p2_hold_park(ch);
        }
    }
#endif
    if (ch->raw_stream && !push) {
        pthread_mutex_unlock(&ch->lock);
        openimp_profile_end(OPENIMP_PROFILE_ENCODER_POLL, poll_profile);
        return 0;
    }
#if defined(P2_PUSH)
    /* Push: every stream slot is taken (one by the application, the rest
     * finished and unread). The picture stays in the ready queue, which
     * hands it back to the driver (VBM_READY_MAX_AGE_MS). */
    if (push && !p2_push_room(ch)) {
        ch->push_full++;
        pthread_mutex_unlock(&ch->lock);
        openimp_profile_end(OPENIMP_PROFILE_ENCODER_POLL, poll_profile);
        return -1;
    }
#endif
    if (!ch->created || !ch->registered || !ch->receiving || !ch->codec) {
        pthread_mutex_unlock(&ch->lock);
        openimp_profile_end(OPENIMP_PROFILE_ENCODER_POLL, poll_profile);
        return -1;
    }
    /*
     * Pace every encoder channel at its requested output rate.  FrameSource
     * channels can still publish at sensor rate on T31, so relying on capture
     * cadence alone lets a low-rate substream compete equally with the main
     * stream for the single AVPU.  The userspace VBM ready queue preserves a
     * completed frame while we wait, unlike the old blocking WAIT_FRAME path
     * that could race past a sensor edge.
     */
    fps_num = ch->attr.rcAttr.outFrmRate.frmRateNum;
    fps_den = ch->attr.rcAttr.outFrmRate.frmRateDen;
    if (!fps_num || !fps_den) {
        fps_num = 25u;
        fps_den = 1u;
    }
    interval_us = (1000000ull * fps_den) / fps_num;
    if (!interval_us)
        interval_us = 1u;
    if (interval_us > 60000000u)
        interval_us = 60000000u;
    now_us = p2_monotonic_us();
    wait_us = ch->next_frame_due_us > now_us
        ? ch->next_frame_due_us - now_us : 0u;
    /* Push: the capture worker comes once per sensor frame and cannot wait
     * for the due time; a picture up to half an output interval early is
     * due, an earlier one is skipped (output rate below the sensor rate). */
#if !defined(P2_PUSH_SELF)
    if (push && wait_us <= interval_us / 2u)
        wait_us = 0;
#endif
    /* #962: below the sensor rate the vendor keep mask picks the frames */
    fps_mask = p2_fps_mask_poll(channel, ch, fps_num, fps_den);
    if (fps_mask)
        wait_us = 0;
#if defined(P2_T2X_ENC_RATE)
    p2_t2x_enc_rate_poll(channel, ch, fps_num, fps_den);
#endif
#if defined(PLATFORM_T23)
    p2_t23_enc_rate_poll(channel, ch, fps_num, fps_den);
    /* #807: IVDC direct: kicked by the frame-start event, no timer */
    if (p2_ivdc_push_on() && ch->codec_type != IMP_ENC_TYPE_JPEG &&
        OpenIMP_T23_IvdcChnDirect(ch->source_channel)) {
        ivdc_push = 1;
        fps_mask = 0;       /* the IVDC pick steps its own mask */
        wait_us = 0;
        ivdc_out_fps = (fps_num + fps_den / 2u) / fps_den;
    }
#endif
    pthread_mutex_unlock(&ch->lock);

    timeout_us = (uint64_t)timeout_ms * 1000u;
    if (wait_us && (!timeout_ms || wait_us > timeout_us)) {
        if (timeout_us)
            p2_poll_sleep(ch, timeout_us);
#if defined(PLATFORM_T23)
        t23_pace_account(channel, pace_start_us, 0, 0, 0, 0,
                         p2_monotonic_us(), 0, 0);
#endif
        openimp_profile_end(OPENIMP_PROFILE_ENCODER_POLL, poll_profile);
        return -1;
    }
    if (wait_us) {
        if (push && p2_lockstat_on()) {
            P2LockStat *ls = &p2_lockstat[channel];

            ls->wk_pace_n++;
            if (wait_us > ls->wk_pace_max_us)
                ls->wk_pace_max_us = wait_us;
            ls->wk_pace_over10 += wait_us > 10000u;
        }
        p2_poll_sleep(ch, wait_us);
    }
#if defined(PLATFORM_T23)
    pace_paced_us = p2_monotonic_us();
#endif

    if (push && p2_lockstat_on()) {
        uint64_t l0 = p2_monotonic_us();

        pthread_mutex_lock(&ch->lock);
        p2_lockstat_wk_lock(channel, p2_monotonic_us() - l0);
    } else {
        pthread_mutex_lock(&ch->lock);
    }
    /* #917: push encodes into its stream ring while the application holds
     * a stream (only the ring limit above applies), like the vendor
     * stream queue; a pull poll returns the stream it already has. */
    if (!ch->created || !ch->registered || !ch->receiving || !ch->codec ||
        (ch->raw_stream && !push)) {
        int have = ch->raw_stream && !push;

        pthread_mutex_unlock(&ch->lock);
        openimp_profile_end(OPENIMP_PROFILE_ENCODER_POLL, poll_profile);
        return have ? 0 : -1;
    }
    if (ch->codec_type != IMP_ENC_TYPE_JPEG) {
        /* counted under the lock that StopRecvPic clears receiving with:
         * a JPEG channel keeps waiting for this poll's fan-out */
        __atomic_add_fetch(&ch->frame_readers, 1, __ATOMIC_RELEASE);
        reader_counted = 1;
    }
    if (interval_us) {
        now_us = p2_monotonic_us();
        if (!ch->next_frame_due_us ||
            now_us > ch->next_frame_due_us + interval_us)
            ch->next_frame_due_us = now_us + interval_us;
        else
            ch->next_frame_due_us += interval_us;
    }
    pthread_mutex_unlock(&ch->lock);

    if (ch->codec_type == IMP_ENC_TYPE_JPEG)
#if defined(P2_PUSH_SELF)
        /* #1319 B1: a push JPEG channel never reads the FrameSource: it
         * waits for the fan-out copy (-2/-1 -> done), as the vendor
         * jpeg_frame_thread */
        ch->jpeg_fanout = push ? 1 : p2_jpeg_frames_from_fanout(ch);
#else
        ch->jpeg_fanout = p2_jpeg_frames_from_fanout(ch);
#endif
    if (ch->codec_type == IMP_ENC_TYPE_JPEG && ch->jpeg_fanout) {
        int waited = p2_wait_for_jpeg_frame(ch, timeout_ms, &frame);

#if defined(P2_PUSH_SELF)
        /* #1283: a push JPEG channel (IVDC, VPU1) codes only the frames
         * its group's video channel hands it, as the vendor
         * jpeg_frame_thread: a VPU1 job without the VPU0 job of the same
         * frame never completes */
        if (waited == -2 && push)
            goto done;
#endif
        if (waited == -2)
            ch->jpeg_fanout = 0;        /* video went idle: framesource */
        else if (waited != 0)
            goto done;
        else if (p2_lockstat_on())
            stat_got_us = p2_monotonic_us();
    }
    if (!(ch->codec_type == IMP_ENC_TYPE_JPEG && ch->jpeg_fanout)) {
        /* FrameSource exposes a non-blocking userspace-ready queue, while
         * PollingStream is a blocking ABI.  Wait outside the shared AVPU lock
         * so an empty queue neither spins the caller nor starves capture. */
#if defined(PLATFORM_T40)
        frame_deadline_us = poll_deadline_us;
#else
        frame_deadline_us = p2_monotonic_us() + timeout_us;
#endif
p2_fps_mask_next:
#if defined(PLATFORM_T31) || defined(PLATFORM_T20) || defined(PLATFORM_T23) || defined(PLATFORM_T21)
        /* Sleep until the capture worker publishes a frame instead of
         * polling every millisecond. The sequence is read before each
         * attempt, so a frame published in between ends the wait at once.
         * Waits are sliced (P2_FRAME_WAIT_SLICE_US) so StopRecvPic and the
         * deadline are still noticed without a frame. */
        for (;;) {
            unsigned int ready_seq = VBMReadySequence(ch->source_channel);
            uint64_t now_us;
            uint64_t slice_us;

            /* the pull stays non-blocking here: the public GetFrame of
             * T31 waits up to 2 s like libimp, this loop has its own
             * deadline and StopRecvPic check */
#if defined(P2_PUSH)
            if (!push)      /* #918: a pull reader next to a push encoder */
                VBMNoteFrameReader(ch->source_channel);
#endif
            if (VBMGetFrame(ch->source_channel, &frame) == 0) {
#if defined(PLATFORM_T23)
                if (ivdc_push &&
                    p2_ivdc_pick(channel, ch->source_channel, &frame,
                                 ivdc_out_fps))
                    continue;
#endif
#if defined(PLATFORM_T31)
                /* DiscardInitialFrame: the frame is dropped before encoding */
                if (!p2_discard_take(ch->group))
                    break;
                p2_release_source_frame(ch->source_channel, frame);
                frame = NULL;
                continue;
#else
                break;
#endif
            }
            /* StopRecvPic ends the wait: UnRegisterChn waits for us. */
            now_us = p2_monotonic_us();
            if (!timeout_ms || now_us >= frame_deadline_us ||
                !__atomic_load_n(&ch->receiving, __ATOMIC_RELAXED))
                goto done;
            slice_us = frame_deadline_us - now_us;
            if (slice_us > P2_FRAME_WAIT_SLICE_US)
                slice_us = P2_FRAME_WAIT_SLICE_US;
            (void)VBMWaitReady(ch->source_channel, ready_seq,
                               (uint32_t)slice_us);
#if defined(P2_FRM_USED)
            p2_used_watch(ch, channel);
#endif
        }
#else
        /* T20/T21/T23: the public GetFrame waits up to 2 s like libimp; this loop
         * keeps its own deadline and StopRecvPic check, so it polls the
         * ready queue directly. */
#if defined(PLATFORM_T40)
        /* T40 (#149): one sliced wait per attempt instead of a 1 ms probe
         * plus a 1 ms sleep.  The FrameSource worker probes the (non
         * blocking) frame channel 1 ms apart and wakes this thread once,
         * with the frame; StopRecvPic and the deadline are seen every
         * P2_T40_FRAME_WAIT_SLICE_MS. */
        while ((OpenIMP_P1_EncoderFrame
                    ? OpenIMP_P1_EncoderFrame(ch->source_channel, &frame,
                          ch->codec_type == IMP_ENC_TYPE_JPEG ? -1 : channel,
                          P2_T40_FRAME_WAIT_SLICE_MS)
                    : OpenIMP_T40_FrameSource_WaitFrame(ch->source_channel, &frame,
                          P2_T40_FRAME_WAIT_SLICE_MS)) != 0) {
            if (!timeout_ms || p2_monotonic_us() >= frame_deadline_us ||
                !__atomic_load_n(&ch->receiving, __ATOMIC_RELAXED))
                goto done;
        }
        /* The pacing clock keeps its cadence (due += interval, so the output
         * rate and the time stamps are those of the frame rate); it only
         * follows the capture phase when the frame came late (see
         * p2_t40_next_due), so the next wait starts a little before the
         * next capture and the probes per frame stay at a few. */
        if (interval_us > P2_T40_ARRIVAL_MARGIN_US) {
            uint64_t arrival_us = p2_monotonic_us();

            pthread_mutex_lock(&ch->lock);
            ch->next_frame_due_us = p2_t40_next_due(
                ch->next_frame_due_us, interval_us, arrival_us,
                P2_T40_ARRIVAL_MARGIN_US);
            pthread_mutex_unlock(&ch->lock);
        }
#else
        while (P2_FS_TRY_FRAME(ch->source_channel, &frame) != 0) {
            /* StopRecvPic ends the wait: UnRegisterChn waits for us. */
            if (!timeout_ms || p2_monotonic_us() >= frame_deadline_us ||
                !__atomic_load_n(&ch->receiving, __ATOMIC_RELAXED))
                goto done;
#if defined(P2_FRM_USED)
            p2_used_watch(ch, channel);
#endif
            p2_sleep_us(1000u);
        }
#endif
#endif
#if defined(P2_FRM_USED)
        if (frame)      /* the capture runs, also when the mask drops this frame (#2766) */
            ch->used_seen_us = p2_monotonic_us();
#endif
        if (fps_mask && frame && !p2_fps_mask_frame(channel)) {
            /* #962: not this frame: back to the driver, wait for the next */
            (void)p2_release_source_frame(ch->source_channel, frame);
            frame = NULL;
            if (!timeout_ms || p2_monotonic_us() >= frame_deadline_us ||
                !__atomic_load_n(&ch->receiving, __ATOMIC_RELAXED))
                goto done;
            goto p2_fps_mask_next;
        }
#if defined(P2_FRM_USED)
        if (frame && ch->codec_type != IMP_ENC_TYPE_JPEG) {
            used = p2_used_pick(ch, channel, &frame);
            if (used == FRM_USED_SKIP) {
                (void)p2_release_source_frame(ch->source_channel, frame);
                frame = NULL;
                if (!timeout_ms || p2_monotonic_us() >= frame_deadline_us ||
                    !__atomic_load_n(&ch->receiving, __ATOMIC_RELAXED))
                    goto done;
                goto p2_fps_mask_next;
            }
        }
#endif
#if defined(PLATFORM_T41)
        /* #1221, vendor on_encoder_group_data_update 0x3488: an IVDC frame
         * is coded only by VPU0 at its own size (no encoder scaler, JPEG
         * runs on VPU1, which OpenIMP's CPU JPEG cannot read), and 3 of
         * them are skipped before a channel's first picture */
        if (frame && OpenIMP_T41_IvdcFrame(frame)) {
            const P2SyntheticFrame *sf = (const P2SyntheticFrame *)frame;
            const char *why = NULL;
            static unsigned int seen_logs;

            if (ch->codec_type == IMP_ENC_TYPE_JPEG &&
                !OpenIMP_HelixJpeg_Available())
                why = "JPEG over IVDC (VPU1) is not available";
            else if (sf->width != (uint32_t)p2_attr_width(&ch->attr) ||
                     sf->height != (uint32_t)p2_attr_height(&ch->attr))
                why = "IVDC Unsupport Encoder Scaler";
            else if (OpenIMP_T41_IvdcSkipStart(
                         (unsigned int)channel < 32u ?
                         p2_t41_ivdc_pics[channel] : 1u))
                why = "";
            if (why) {
                static unsigned int ivdc_logs;

                if (*why && ivdc_logs++ < 8u)
                    IMP_LOG_ERR("Encoder", "ch %d: %s\n", channel, why);
                (void)p2_release_source_frame(ch->source_channel, frame);
                frame = NULL;
                /* #1238: a start skip is no error: like the vendor, whose
                 * channel thread just waits for the next frame, the poll
                 * goes on (it returned -1 for each of the 3 skips) */
                if (*why || !timeout_ms ||
                    p2_monotonic_us() >= frame_deadline_us ||
                    !__atomic_load_n(&ch->receiving, __ATOMIC_RELAXED))
                    goto done;
                goto p2_fps_mask_next;
            }
            ivdc_frame = 1;
            if (seen_logs < 3u) {
                seen_logs++;
                IMP_LOG_INFO("Encoder", "ch %d: IVDC frame %ux%u to VPU0\n",
                             channel, sf->width, sf->height);
            }
        }
#endif
#if defined(PLATFORM_T23)
        /* #1241, vendor on_encoder_group_data_update @0x5b750
         * (libimp_all.c:34516-34523): 3 IVDC frames are skipped before a
         * channel's first picture.  The skip was taken inside the Helix
         * encoder, so the poll returned -1 for each of them; the vendor
         * channel thread just waits for the next frame (as on T41, #1239).
         * JPEG channels skip in p2_copy_requested_jpeg_frames. */
        if (frame && ch->codec_type != IMP_ENC_TYPE_JPEG &&
            OpenIMP_T23_IvdcFrame(frame)) {
            if (OpenIMP_T23_IvdcSkipStart((unsigned int)channel < 32u ?
                                          p2_t23_ivdc_pics[channel] : 1u)) {
                (void)p2_release_source_frame(ch->source_channel, frame);
                frame = NULL;
                if (!timeout_ms || p2_monotonic_us() >= frame_deadline_us ||
                    !__atomic_load_n(&ch->receiving, __ATOMIC_RELAXED))
                    goto done;
                goto p2_fps_mask_next;
            }
            t23_ivdc_pic = 1;
        }
        pace_got_us = p2_monotonic_us();
#endif
        if (frame && p2_lockstat_on()) {
            P2LockStat *ls = &p2_lockstat[channel];

            stat_got_us = p2_monotonic_us();
            if (push && ls->kick_us && (int32_t)((uint32_t)stat_got_us - ls->kick_us) > 0) {
                uint64_t w = (uint32_t)((uint32_t)stat_got_us - ls->kick_us);

                if (w > ls->wake_max_us)
                    ls->wake_max_us = w;
                ls->wake_over20 += w > 20000u;
            }
        }
#if defined(PLATFORM_T31) || defined(PLATFORM_T30)
        /* Overlay before the JPEG fan-out copy and the AVC encode, as the
         * stock OSD group sits between FrameSource and Encoder. The IPU
         * writes the frame in memory, where the Helix VPU reads it. */
        /* A video channel's frame is read by DMA only from here on; the
         * JPEG fan-out copy invalidates before reading it. */
        if (ch->osd_group >= 0 && !P2_USED_AGAIN(used) &&     /* the held frame has its overlay */
            openimp_t31_osd_apply_ex(ch->osd_group, frame,
                                     ch->codec_type != IMP_ENC_TYPE_JPEG
                                         ? OPENIMP_T31_OSD_DMA_ONLY |
                                               OPENIMP_T31_OSD_NO_RETRY
                                         : 0u) < 0) {
            /* overlay not confirmed (T21 first op after idle): this frame
             * must not become a JPEG.  A snapshot is cut from the video
             * channel's frame by the fan-out copy below (the JPEG channel
             * only waits for it), so withhold the copy; the request stays
             * pending and the next frame serves it. */
            {
                static unsigned int wh_logs;

                if (wh_logs++ < 16u)
                    IMP_TRACE_LOG("Encoder", "ch %d (%s): OSD unconfirmed, frame "
                                 "phys 0x%08x withheld from JPEG", channel,
                                 ch->codec_type == IMP_ENC_TYPE_JPEG ? "jpeg" : "video",
                                 (unsigned int)((const P2SyntheticFrame *)frame)->physical_address);
            }
            if (ch->codec_type == IMP_ENC_TYPE_JPEG)
                goto done;
            osd_withhold_jpeg = 1;
        }
#elif defined(PLATFORM_T23) || defined(PLATFORM_T41) || defined(PLATFORM_T40)
        /* OEM T23 osd_update: IPU covers/pictures, CPU lines and mosaics
         * (T41/T40: the same IPU and OSD ABI family, see openimp_t23_osd.c;
         * the vendor T40 1.3.1 ipu_osd/_ipu_set_osdx_para/osd_update are the
         * T41 ones) */
        /* an IVDC frame has no memory to draw in (#1221) */
        /* (NULL: the OSD warns about covers that cannot be drawn, #2447) */
#if defined(PLATFORM_T23)
        if (ch->osd_group >= 0 && (frame || ivdc_frame) && !P2_USED_AGAIN(used))
            openimp_t23_osd_apply(ch->osd_group, ivdc_frame ? NULL : frame);
#else
        /* #2543: one buffer for all channels of the FrameSource */
        if (ivdc_frame || !frame || !OpenIMP_P1_FrameOverlay ||
            !OpenIMP_P1_FrameOverlay(ch->source_channel, frame, p2_draw_source_osd)) {
            if (ch->osd_group >= 0 && (frame || ivdc_frame))
                openimp_t23_osd_apply(ch->osd_group, ivdc_frame ? NULL : frame);
        }
#endif
#endif
    }
    if (trace_count <= 8u)
        p2_trace("openimp/P2: PollingStream frame ch=%d source=%d frame=%p\n",
                 channel, ch->source_channel, frame);

    /*
     * Wait for this channel's source frame without owning the shared AVPU
     * lock.  Holding the lock across the sensor-cadence wait lets whichever
     * channel won it first repeatedly reacquire it and starve the other
     * stream for seconds at a time.  Only command submission and completion
     * collection need to be serialized across encoder instances.
     */
    /* JPEG uses an owned CPU copy and a software encoder; it must never
     * serialize its DCT with the hardware video channels. Capture fanout is
     * short and remains inside the hardware/cache ownership boundary. */
    if (ch->codec_type != IMP_ENC_TYPE_JPEG) {
        p2_core_lock_take_stat(channel);
        core_locked = 1;
#if defined(PLATFORM_T30) && !defined(PLATFORM_T23)
        /* #1072: a Helix JPEG gets the frame after this channel's picture
         * (below), as the vendor group thread does */
        fanout_after_picture = p2_helix_jpeg_in_order();
#endif
        if (!fanout_after_picture) {
            /* #1238: an IVDC frame goes to a JPEG channel as a token
             * (VPU1), before this channel's VPU0 job takes it */
            if (!osd_withhold_jpeg && !P2_USED_AGAIN(used))
                (void)p2_copy_requested_jpeg_frames(
                    ch->source_channel, (const P2SyntheticFrame *)frame);
            __atomic_sub_fetch(&ch->frame_readers, 1, __ATOMIC_RELEASE);
            reader_counted = 0;
        }
    }
#if defined(PLATFORM_T30) && !defined(PLATFORM_T23)
    else if (frame && p2_helix_jpeg_in_order()) {
        /* #1072: the Helix JPEG job waits for its turn behind the video
         * jobs that asked before it.  Outside p2_core_lock it went straight
         * to the kernel soc_vpu queue while the channel that lent the frame
         * still encoded, so it overtook the other channel, which waited
         * here with one of its 2 capture buffers taken: that channel lost
         * frames, and the lender's next frame waited behind both.  The
         * vendor libimp T21 1.0.33 runs the JPEG of a group in the group
         * thread after its H.264 picture (on_encoder_group_data_update
         * 0x41004 -> ijpege_encode), with no lock across groups, so a
         * channel whose frame arrived meanwhile is served first. */
        p2_core_lock_take_stat(channel);
        core_locked = 1;
    }
#endif
#if defined(PLATFORM_T23)
    pace_frame_us = p2_monotonic_us();
    if (ch->codec_type != IMP_ENC_TYPE_JPEG && frame) {
        /* the capture time stamp, as the codec reads it (+0x28) */
        memcpy(&pace_captured, (const uint8_t *)(used == FRM_USED_AGAIN ? (void *)&ch->used_info : frame) + 0x28,
               sizeof(pace_captured));
        pace_have_frame = 1;
    }
#endif
    if (ch->codec_type == IMP_ENC_TYPE_JPEG) {
        static unsigned int enc_logs;

        if (enc_logs++ < 16u && frame)
            IMP_TRACE_LOG("Encoder", "JPEG ch %d encodes frame phys 0x%08x (fanout %d)",
                         channel, (unsigned int)((const P2SyntheticFrame *)frame)->physical_address,
                         ch->jpeg_fanout);
        pthread_mutex_lock(&ch->lock);
        jpeg_may_skip = p2_jpeg_reuse_fresh(ch, p2_monotonic_us());
        pthread_mutex_unlock(&ch->lock);
        (void)AL_Codec_Encode_SetJpegSrcPitch(ch->codec, ch->jpeg_src_pitch);
        (void)AL_Codec_Encode_SetJpegSkip(ch->codec, jpeg_may_skip);
    }
#if defined(PLATFORM_T23) || defined(PLATFORM_T30) /* T30: T21, T20 and the real T30 */
    /* IMP_Encoder_PadFrame: while pad frames are enabled the matching pad
     * frame is encoded instead of the captured one, and a capture without
     * one is not encoded (stock do_channel_process) */
    if (frame && frame != &ch->synthetic_frame) {
        pad_sel = p2_pad_select(channel, used == FRM_USED_AGAIN ? (void *)&ch->used_info : frame,
                                (uint32_t)interval_us, &pad);
        if (pad_sel < 0)
            goto done;
    }
#endif
    ch->enc_start_us = p2_monotonic_us();
    __atomic_store_n(&ch->encoding, 1, __ATOMIC_RELEASE);
#if defined(PLATFORM_T20)
    /* OEM do_channel_process_h264e: while SetChnFrmUsedMode is off the demask
     * strategy runs once before the picture (its result would select the
     * frame re-use path; it also advances the hold counter) */
    if (ch->codec_type == IMP_ENC_TYPE_AVC && !ch->frm_used.enable) {
        pthread_mutex_lock(&ch->lock);
        (void)demask_strategy(&ch->demask);
        pthread_mutex_unlock(&ch->lock);
    }
#endif
#if defined(PLATFORM_T41) || defined(PLATFORM_T40) || defined(PLATFORM_T31)
    /* T31 1.1.6: the same check in the channel thread 0x8ece0 (log line
     * 0x298), then AL_Codec_Encode_RestartGop for it or a RequestIDR (#1020) */
    if (ch->codec_type != IMP_ENC_TYPE_JPEG && frame)
        p2_t4x_restart_gop(channel, ch, frame);
#endif
    if (p2_lockstat_on() && core_locked)
        p2_lockstat[channel].t_proc0 = p2_monotonic_us();
#if defined(PLATFORM_T23) || defined(PLATFORM_T30) /* T30: T21, T20 and the real T30 */
    if (pad_sel > 0) {
        process_result = AL_Codec_Encode_Process(ch->codec, pad.frame, pad.frame);
        /* the hardware still reads the pad buffer: hand it back at the
         * completion point like the captured frame (review H2) */
        pad_pending = 1;
    } else if (used == FRM_USED_AGAIN) {
        process_result = AL_Codec_Encode_Process(ch->codec, &ch->used_info, &ch->used_info);
    } else
#endif
    {
        /* braces: the pad frame replaces the capture (#2291) */
        process_result = AL_Codec_Encode_Process(ch->codec, frame, frame);
    }
    if (p2_lockstat_on() && core_locked)
        p2_lockstat[channel].t_proc1 = p2_monotonic_us();
    stat_encoded = process_result == 0;
#if defined(P2_FRM_USED)
    if (ch->codec_type != IMP_ENC_TYPE_JPEG) {
        /* stock: a picture that fails ends the group */
        if (process_result == 0)
            frm_used_coded(&ch->used);
        else
            p2_used_reset(ch);
    }
#endif
    if (fanout_after_picture) {
        /* #1072: the JPEG job asks for p2_core_lock only now, behind the
         * channels whose frames arrived during this picture */
        if (!osd_withhold_jpeg && frame && !P2_USED_AGAIN(used))
            (void)p2_copy_requested_jpeg_frames(
                ch->source_channel, (const P2SyntheticFrame *)frame);
        __atomic_sub_fetch(&ch->frame_readers, 1, __ATOMIC_RELEASE);
        reader_counted = 0;
        fanout_after_picture = 0;
    }
#if defined(PLATFORM_T41) || defined(PLATFORM_T40)
    /* the pending RC values are in effect from this picture on */
    ch->rb_hold = 0;
#endif
#if defined(PLATFORM_T23)
    pace_encoded_us = p2_monotonic_us();
#endif
#if defined(P2_JPEG_LEND)
    /* JPEG encodes synchronously: a lent capture frame is free again. */
    if (ch->codec_type == IMP_ENC_TYPE_JPEG)
        p2_jpeg_return_lent_frame(ch);
#endif
    if (process_result != 0) {
        /* frame is the fan-out copy (synthetic_frame) or a FrameSource
         * frame, both with the capture time stamp there; the latter is
         * released below as for any failed poll */
#if defined(P2_PUSH_SELF)
        /* #1319 R2: a skipped push JPEG is dropped (vendor 0x28fc/0x2910),
         * not written to raw_stream past the ring */
        if (push && jpeg_may_skip && frame &&
            AL_Codec_Encode_JpegSkipped(ch->codec))
            goto done;
#endif
        if (jpeg_may_skip && frame && AL_Codec_Encode_JpegSkipped(ch->codec)) {
            pthread_mutex_lock(&ch->lock);
            if (p2_jpeg_reuse_last(
                    ch, ((const P2SyntheticFrame *)frame)->timestamp) == 0)
                result = 0;
            pthread_mutex_unlock(&ch->lock);
        }
        goto done;
    }
#if defined(PLATFORM_T20)
    if (ch->codec_type == IMP_ENC_TYPE_AVC)
        p2_demask_after_picture(ch, channel);
#endif
#if defined(PLATFORM_T23) || defined(PLATFORM_T30)
    if (ch->codec_type == IMP_ENC_TYPE_AVC &&
        __sync_add_and_fetch(&t23_avc_trace_count, 1u) <= 16u)
        p2_trace("openimp/P2: encode returned frame=%u ptr=%p\n",
                 t23_avc_trace_count - 1u, frame);
#endif
    /*
     * Capture ownership differs at the stock-driver seam.  T31 1080p can
     * outlast one sensor interval, so it must retain the source until AVPU
     * completion.  T40 completes inside the interval and must return the
     * frame immediately after submission; retaining it halves the capture
     * cadence and starves the ISP temporal filters.
     */
    if (p2_capture_release_policy() == P2_CAPTURE_RELEASE_AFTER_SUBMIT &&
        frame != &ch->synthetic_frame &&
        p2_release_source_frame(ch->source_channel, frame) == 0)
        frame = NULL;
    /* Bounded by time, not by attempts: one GetStream can wait up to 2 s
     * itself, and 2000 attempts held p2_core_lock (and so every other
     * channel) for over an hour when a completion was lost. */
    retries = timeout_ms > 2000u ? timeout_ms : 2000u;
    stream_deadline_us = p2_monotonic_us() + (uint64_t)retries * 1000u;
    for (retry = 0;; retry++) {
        int get_result =
            AL_Codec_Encode_GetStream(ch->codec, &stream, &user);
        if (get_result == 0)
            break;
        if (get_result > 0 || p2_monotonic_us() >= stream_deadline_us)
            goto done;
        usleep(1000);
    }
    if (p2_lockstat_on() && p2_lockstat[channel].t_proc1) {
        P2LockStat *ls = &p2_lockstat[channel];
        uint64_t g = p2_monotonic_us() - ls->t_proc1;

        if (g > ls->get_max_us)
            ls->get_max_us = g;
        if ((uint64_t)retry > ls->get_retry_max)
            ls->get_retry_max = (uint64_t)retry;
    }
    if (!stream)
        goto done;
#if defined(PLATFORM_T23)
    if (t23_ivdc_pic && (unsigned int)channel < 32u)
        p2_t23_ivdc_pics[channel]++;        /* #1241 */
#endif
#if defined(PLATFORM_T41)
    if (ivdc_frame) {
        /* #1257: vendor update_one_frmstrm (T41 1.2.5 imp_encoder.c.o
         * 0x52e8..0x5464, 1.2.6 libimp.so 0x3757c..0x37644) reads IVDC
         * 0x80 and 0x7c only for a debug log and keeps the picture; 0x7c
         * bit 30 is set on most good pictures (vendor run on .34:
         * 0x4f000000 with 128 VPU0 frame ends).  Dropping on it lost every
         * picture, so the stream is kept like the vendor. */
        if ((unsigned int)channel < 32u)
            p2_t41_ivdc_pics[channel]++;
    }
#endif
#if defined(PLATFORM_T21) && !defined(PLATFORM_T20)
    /* #1147b: the picture is coded and its stream taken: the shared VPU
     * work of this poll is over.  What follows (frame release, the stream
     * ring, telemetry) is this channel's own and takes ch->lock, which the
     * application holds in GetStream / ReleaseStream / PollingStream; doing
     * it under p2_core_lock kept the next picture of every channel (and a
     * waiting JPEG) away from an idle VPU.  Vendor 1.0.33 has no lock
     * across encoder groups at all (#1072 analysis). */
    if (core_locked && ch->codec_type == IMP_ENC_TYPE_AVC &&
        p2_t21_early_unlock_on()) {
        p2_core_lock_give();
        core_locked = 0;
        if (p2_lockstat_on())
            p2_lockstat_given(channel);
    }
#endif
#if defined(PLATFORM_T23) || defined(PLATFORM_T30)
    if (ch->codec_type == IMP_ENC_TYPE_AVC && t23_avc_trace_count <= 16u)
        p2_trace("openimp/P2: stream dequeued frame=%u stream=%p user=%p\n",
                 t23_avc_trace_count - 1u, stream, user);
#endif
    openimp_profile_count(OPENIMP_PROFILE_GETSTREAM_RETRIES,
                          (uint64_t)retry);
#if defined(P2_PUSH)
    /* #934: the push model gives the picture back in the channel's release
     * thread (vendor update_one_frmstrm), not in the encode thread */
    if (push && frame && frame != &ch->synthetic_frame &&
        p2_push_release_async(ch, channel, frame))
        frame = NULL;
#endif
    if (p2_capture_release_policy() == P2_CAPTURE_RELEASE_AFTER_COMPLETION &&
        frame && frame != &ch->synthetic_frame &&
        p2_release_source_frame(ch->source_channel, frame) == 0)
        frame = NULL;
#if defined(PLATFORM_T23) || defined(PLATFORM_T30) /* T30: T21, T20 and the real T30 */
    if (pad_pending) {
        p2_pad_release(&pad);
        pad_pending = 0;
    }
#endif
#if defined(PLATFORM_T23) || defined(PLATFORM_T30)
    if (ch->codec_type == IMP_ENC_TYPE_AVC && t23_avc_trace_count <= 16u)
        p2_trace("openimp/P2: capture released frame=%u remaining=%p\n",
                 t23_avc_trace_count - 1u, frame);
#endif
    if (p2_lockstat_on()) {
        P2LockStat *ls = &p2_lockstat[channel];
        uint64_t t0 = p2_monotonic_us(), w;

        pthread_mutex_lock(&ch->lock);
        w = p2_monotonic_us() - t0;
        if (w > ls->chl_max_us)
            ls->chl_max_us = w;
        ls->chl_over10 += w > 10000u;
        if (ls->t_proc1 && t0 - ls->t_proc1 > ls->gs_max_us)
            ls->gs_max_us = t0 - ls->t_proc1;
    } else
        pthread_mutex_lock(&ch->lock);
    if (ch->codec_type == IMP_ENC_TYPE_JPEG)
        p2_jpeg_keep_last(ch, (const P2HWStream *)stream);
#if defined(PLATFORM_T31)
    /* GetChnEvalInfo record (header layout, t31_eval_info.h): AVC = the
     * completion statistics of this picture; JPEG = iNumBytes (the JPEG
     * size) and the quality factor at +4. */
    if (ch->codec_type == IMP_ENC_TYPE_JPEG) {
        const P2HWStream *hw = (const P2HWStream *)stream;

        memset(ch->eval_info, 0, sizeof(ch->eval_info));
        t31_eval_pack_jpeg(hw ? hw->length : 0,
                           (int16_t)ch->attr.rcAttr.attrRcMode.attrFixQp.iInitialQP,
                           ch->eval_info);
    } else {
        uint8_t rec[36];

        if (AL_Codec_Encode_GetEvalInfo &&
            AL_Codec_Encode_GetEvalInfo(ch->codec, stream, rec) == 0)
            memcpy(ch->eval_info, rec, sizeof(rec));
    }
#endif
#if defined(P2_PUSH)
    if (push) {
        unsigned int slot = (ch->push_head + ch->push_count) % P2_PUSH_RING_MAX;
        ch->push_ring[slot].stream = stream;
        ch->push_ring[slot].user = user;
        ch->push_ring[slot].frame = frame ? frame : &ch->synthetic_frame;
        ch->push_count++;
        pthread_cond_broadcast(&ch->push_cond);
    } else
#endif
    {
        ch->source_frame = frame ? frame : &ch->synthetic_frame;
        ch->raw_stream = stream;
        ch->raw_stream_out = 0;
        ch->codec_user = user;
    }
    {
        uint64_t t = p2_monotonic_us();
        uint64_t d = t > ch->enc_start_us ? t - ch->enc_start_us : 0;

        if (d > 0xffffffffu)
            d = 0xffffffffu;
        ch->tel_enc_us_last = (uint32_t)d;
        if ((uint32_t)d > ch->tel_enc_us_max)
            ch->tel_enc_us_max = (uint32_t)d;
        ch->tel_enc_us_sum += d;
        if (p2_lockstat_on() && stream) {   /* #1147: IDR vs P */
            P2LockStat *ls = &p2_lockstat[channel];
            int k = ((const P2HWStream *)stream)->frame_type != 0u;

            ls->enc_n[k]++;
            ls->enc_sum_us[k] += d;
            if (d > ls->enc_max_us[k])
                ls->enc_max_us[k] = d;
        }
    }
    pthread_mutex_unlock(&ch->lock);
#if defined(PLATFORM_T23)
    if (pace_have_frame)
        t23_pace_account(channel, pace_start_us, pace_paced_us,
                         pace_got_us ? pace_got_us : pace_frame_us,
                         pace_frame_us, pace_encoded_us, p2_monotonic_us(),
                         1, pace_captured);
#endif
    frame = NULL;
    stream = NULL;
    result = 0;

done:
    __atomic_store_n(&ch->encoding, 0, __ATOMIC_RELEASE);
    if (reader_counted)
        __atomic_sub_fetch(&ch->frame_readers, 1, __ATOMIC_RELEASE);
    if (stream)
        AL_Codec_Encode_ReleaseStream(ch->codec, stream, user);
    if (frame && frame != &ch->synthetic_frame)
        p2_release_source_frame(ch->source_channel, frame);
#if defined(PLATFORM_T23) || defined(PLATFORM_T30) /* T30: T21, T20 and the real T30 */
    if (pad_pending)
        p2_pad_release(&pad);
    if (ch->codec_type != IMP_ENC_TYPE_JPEG && ch->used_frame && ch->used.left <= 0)
        p2_used_drop(ch);       /* the group is over, its last picture is coded */
#endif
    if (core_locked) {
        p2_core_lock_give();
        if (p2_lockstat_on())
            p2_lockstat_given(channel);
    }
    if (p2_lockstat_on())
        p2_lockstat_done(channel, stat_got_us, stat_encoded);
    openimp_profile_end(OPENIMP_PROFILE_ENCODER_POLL, poll_profile);
    return result;
}

int IMP_Encoder_PollingModuleStream(uint32_t *channel_bitmap,
                                    uint32_t timeout_ms)
{
    static unsigned int trace_count;
    uint32_t ready = 0;
    int channel;

    uint32_t wanted;
    uint64_t deadline;

    if (!channel_bitmap)
        return -1;
    /* in: the channels to wait for (0 = all, as before); out: those with a
     * stream ready.  The OEM only reports channels of the input bitmap. */
    wanted = *channel_bitmap ? *channel_bitmap : 0xffffffffu;
    EncoderInit();
    for (channel = 0; channel < P2_MAX_CHANNELS; channel++) {
        P2EncoderChannel *ch = &p2_channels[channel];

        if (!(wanted & (1u << channel)))
            continue;
        pthread_mutex_lock(&ch->lock);
        if (ch->raw_stream)
            ready |= 1u << channel;
        pthread_mutex_unlock(&ch->lock);
    }
    deadline = p2_monotonic_us() + (uint64_t)timeout_ms * 1000u;
    while (!ready) {
        uint64_t round_us = p2_monotonic_us();
        uint64_t now_us;

        /* slices over every selected channel: waiting the whole timeout on
         * the first active one would starve the others */
        for (channel = 0; channel < P2_MAX_CHANNELS && !ready; channel++) {
            P2EncoderChannel *ch = &p2_channels[channel];
            int active;

            if (!(wanted & (1u << channel)))
                continue;
            pthread_mutex_lock(&ch->lock);
            active = ch->created && ch->registered && ch->receiving;
            pthread_mutex_unlock(&ch->lock);
            if (active && IMP_Encoder_PollingStream(channel, 5) == 0)
                ready |= 1u << channel;
        }
        now_us = p2_monotonic_us();
        if (ready || now_us >= deadline)
            break;
        /* #2293: no selected channel is receiving, or every poll returned at
         * once (channel closing): wait a slice instead of spinning */
        if (now_us - round_us < 1000u)
            p2_sleep_us(deadline - now_us < 5000u ? deadline - now_us : 5000u);
    }
    *channel_bitmap = ready;
    if (__sync_add_and_fetch(&trace_count, 1) <= 4)
        p2_trace("openimp/P2: PollModule timeout=%u ready=0x%x\n",
                 timeout_ms, ready);
    return ready ? 0 : -1;
}

#if defined(PLATFORM_T41) || defined(PLATFORM_T40)
/* Length of the Annex-B start code at offset at (0: none, or no NAL behind) */
static uint32_t p2_t4x_start_code(const uint8_t *data, uint32_t length,
                                  uint32_t at)
{
    if (!data || length < 4u || at > length - 4u || data[at] || data[at + 1u])
        return 0;
    if (data[at + 2u] == 1u)
        return 3;
    return !data[at + 2u] && data[at + 3u] == 1u && at + 4u < length ? 4 : 0;
}

/* The packs of one picture: one per NAL up to the first slice, the slice with
 * the rest of the bytes in the last one (#2495).  Vendor update_one_frmstrm
 * (T40 1.3.1 0x6882c, loop 0x68b44; T41 1.2.5 0x34df4, loop 0x352f0) writes
 * one pack per section of the stream metadata: offset = running sum of the
 * lengths, capture time in every pack, the NAL type, slice type -1 for all
 * but the slice.  Read back from vendor T41 1.2.6 on a camera: H.264 7 / 8 / 5,
 * H.265 32 / 33 / 34 / 19, P pictures and JPEG one pack, JPEG types -1.
 * frameEnd is 0 in every vendor pack (the flag is on an empty section it
 * skips); here the last pack has it (BEYOND_VENDOR).
 * packs NULL: count only.  Reads the parameter sets, not the slice data. */
static uint32_t p2_t4x_sections(const P2EncoderChannel *ch,
                                const P2HWStream *raw, int is_idr,
                                IMPEncoderPack *packs)
{
    const uint8_t *data = (const uint8_t *)(uintptr_t)raw->virt_addr;
    int hevc = ch->codec_type == IMP_ENC_TYPE_HEVC;
    int jpeg = ch->codec_type == IMP_ENC_TYPE_JPEG;
    uint32_t begin = 0, count = 0;

    for (;;) {
        uint32_t end = raw->length;
        int slice = 1, type = jpeg ? -1
            : hevc ? (is_idr ? IMP_H265_NAL_SLICE_IDR_W_RADL
                             : IMP_H265_NAL_SLICE_TRAIL_R)
                   : (is_idr ? IMP_H264_NAL_SLICE_IDR : IMP_H264_NAL_SLICE);
        uint32_t sc = jpeg ? 0u : p2_t4x_start_code(data, raw->length, begin);

        if (sc && count + 1u < P2_MAX_PUBLIC_PACKS) {
            int nal = hevc ? (data[begin + sc] >> 1) & 0x3f
                           : data[begin + sc] & 0x1f;

            if (hevc ? nal >= 32 : nal > 5) {
                uint32_t at = begin + sc + 1u;

                while (at < raw->length &&
                       !p2_t4x_start_code(data, raw->length, at))
                    at++;
                end = at;
                slice = 0;
                type = nal;
            } else {
                type = nal;
            }
        }
        if (packs) {
            IMPEncoderPack *p = &packs[count];

            memset(p, 0, sizeof(*p));
            p->offset = begin;
            p->length = end - begin;
            p->timestamp = (int64_t)raw->timestamp;
            p->frameEnd = end == raw->length;
            p->nalType.h264NalType = (IMPEncoderH264NaluType)type;
            p->sliceType = !slice || jpeg ? (IMPEncoderSliceType)-1
                : is_idr ? IMP_ENC_SLICE_I : IMP_ENC_SLICE_P;
        }
        count++;
        begin = end;
        if (slice || begin >= raw->length)
            return count;
    }
}
#endif

/* An IDR access unit?  ch->lock held, raw still belongs to the channel. */
static int p2_stream_is_idr(const P2EncoderChannel *ch, const P2HWStream *raw)
{
    return ch->codec_type != IMP_ENC_TYPE_JPEG &&
#if defined(PLATFORM_T41)
        raw->frame_type == 0u;
#elif defined(PLATFORM_T31)
        /* HEVC NAL headers are not H.264 ones; the AVPU codec marks its
         * IDR access units itself. */
        (ch->codec_type == IMP_ENC_TYPE_HEVC
            ? raw->frame_type == 0u
            : p2_h264_stream_is_idr(
                  (const uint8_t *)(uintptr_t)raw->virt_addr, raw->length));
#elif defined(PLATFORM_T30) || defined(PLATFORM_T40)
        /* #2213: on T40 too the codec's picture type is the IDR mark
         * (vendor 1.3.1 copies nal/slice type from the encoder's stream
         * section); byte0 & 0x1f never matches an HEVC NAL header. */
        (ch->codec_type == IMP_ENC_TYPE_HEVC
            ? raw->frame_type == 0u
            : p2_h264_stream_is_idr(
                  (const uint8_t *)(uintptr_t)raw->virt_addr, raw->length));
#else
        p2_h264_stream_is_idr((const uint8_t *)(uintptr_t)raw->virt_addr,
                              raw->length);
#endif
}

/* block != 0 waits without a limit in every vendor library (sem_wait: T31
 * 1.1.6 0x85da4, T40 1.3.1 0x6a760, T41 1.2.6 0x3a9bc); StopRecvPic,
 * UnRegisterChn and DestroyChn end the wait (#2356, T10 to T30 #2482, #2335). */
#define P2_BLOCK_WAIT_MS 0u

int IMP_Encoder_GetStream(int channel, IMPEncoderStream *stream, int block)
{
#if defined(PLATFORM_T23) || defined(PLATFORM_T30)
    static unsigned int t23_get_trace_count;
    uint32_t pack_count;
#endif
    P2EncoderChannel *ch;
    P2HWStream *raw;
#if !defined(PLATFORM_T23) && !defined(PLATFORM_T30) && \
    !defined(PLATFORM_T31) && !defined(PLATFORM_T41) && \
    !defined(PLATFORM_T40)
    uint32_t fps_num;
    uint32_t fps_den;
    uint64_t frame_interval_us;
    uint64_t source_timestamp_us;
#endif
    int is_idr;
#if defined(PLATFORM_T31)
    uint32_t pack_count;
#endif

    /* T41 1.2.6 GetStream_Impl 0x82bc: channel >= 8 0x80040001 (0x8344),
     * not created 0x80040008 (0x83f0), no stream 0x80044000 (0x8684, after
     * Fifo_Dequeue); the NULL test is OpenIMP's (-1) */
    if (!p2_valid_channel(channel))
        return P2_EC_CHN;
#if defined(PLATFORM_T41)
    if (!p2_channels[channel].created)
        return P2_EC_NOCHN;
#endif
    if (p2_null_arg(__func__, stream))
        return -1;
    ch = &p2_channels[channel];
#if defined(PLATFORM_T31)
    {
        /* #942: a held stream is not handed out again: the next one comes
         * from a poll (which waits while MaxStreamCnt streams are held) */
        int out;

        pthread_mutex_lock(&ch->lock);
        out = ch->raw_stream && ch->raw_stream_out && p2_hold_queue(ch);
        pthread_mutex_unlock(&ch->lock);
        if (out && (!block || IMP_Encoder_PollingStream(channel, P2_BLOCK_WAIT_MS) != 0))
            return -1;
    }
#endif
    if (!ch->raw_stream && block) {
        int ret = IMP_Encoder_PollingStream(channel, P2_BLOCK_WAIT_MS);

        if (ret != 0)
            return ret < 0 ? ret : -1;
    }
    pthread_mutex_lock(&ch->lock);
    raw = (P2HWStream *)ch->raw_stream;
#if defined(PLATFORM_T31)
    if (raw && ch->raw_stream_out && p2_hold_queue(ch))
        raw = NULL;
#endif
    if (!raw) {
        pthread_mutex_unlock(&ch->lock);
        return P2_EC_NOSTRM;
    }
    is_idr = p2_stream_is_idr(ch, raw);
    memset(stream, 0, P2_ENCODER_STREAM_ABI_SIZE);
#if defined(PLATFORM_T23) || defined(PLATFORM_T30)
#if defined(PLATFORM_T23)
    if (ch->ms_section && ch->codec_type == IMP_ENC_TYPE_AVC) {
        if (ch->ms_raw != raw) {
            ch->ms_raw = raw;
            ch->ms_index = 0u;
            ch->ms_count = t23_ms_sections(
                (const uint8_t *)(uintptr_t)raw->virt_addr, raw->length,
                ch->ms_section);
        }
    } else {
        ch->ms_raw = NULL;
        ch->ms_count = 0u;
    }
    if (ch->ms_raw && ch->ms_count > 1u)
        pack_count = t23_fill_section_packs(ch, raw);
    else
#endif
    pack_count = p2_fill_legacy_packs(ch, raw);
    if (!pack_count) {
        pthread_mutex_unlock(&ch->lock);
        return -1;
    }
#if defined(PLATFORM_T23)
    /* OEM (update_h264_one_frmstrm): a complete picture, also without
     * multi-section mode, gets pack[0].frameEnd = 1 on top of the last
     * pack's (#363); the PPS between them stays 0 */
    if (!ch->ms_raw || ch->ms_count == 1u)
        ch->packs[0].frameEnd = true;
#endif
    stream->pack = ch->packs;
    stream->packCount = pack_count;
    ch->pack_n = pack_count;
    ch->last_len = raw->length;
#if defined(PLATFORM_T23)
    /* every section of a picture carries the picture's seq */
    if (ch->ms_raw && ch->ms_index > 0u)
        stream->seq = ch->ms_seq;
    else
        ch->ms_seq = stream->seq = ch->sequence++;
#else
    stream->seq = ch->sequence++;
#endif
    stream->refType = is_idr ? IMP_Encoder_FSTYPE_IDR
                             : IMP_Encoder_FSTYPE_SBASE;
    if (__sync_add_and_fetch(&t23_get_trace_count, 1u) <= 16u)
        p2_trace("openimp/P2: get public frame=%u ch=%d seq=%u "
                 "raw=%p addr=0x%08x len=%u packs=%u idr=%d nal=%d\n",
                 t23_get_trace_count - 1u, channel, stream->seq,
                 (void *)raw, ch->packs[0].virAddr, raw->length, pack_count,
                 is_idr, (int)ch->packs[0].dataType.h264Type);
#else
#if defined(PLATFORM_T31)
    {
        /* #942: ch->packs may belong to a held stream: fill, move the new
         * packs to free storage and give ch->packs its content back */
        IMPEncoderPack keep[P2_MAX_PUBLIC_PACKS];
        IMPEncoderPack *dst = ch->packs;

        if (ch->held_n) {
            dst = p2_hold_pack_slot(ch);
            if (!dst) {
                pthread_mutex_unlock(&ch->lock);
                return -1;
            }
            if (dst != ch->packs)
                memcpy(keep, ch->packs, sizeof(keep));
        }
        pack_count = p2_fill_t31_packs(
            ch, raw,
            raw->timestamp
                ? (int64_t)raw->timestamp : (int64_t)p2_monotonic_us(),
            is_idr);
        if (dst != ch->packs) {
            memcpy(dst, ch->packs, sizeof(keep));
            memcpy(ch->packs, keep, sizeof(keep));
        }
        ch->cur_packs = dst;
    }
    if (!pack_count) {
        pthread_mutex_unlock(&ch->lock);
        return -1;
    }
#else
#if defined(PLATFORM_T41) || defined(PLATFORM_T40)
    /* The codec carries the FrameSource completion timestamp through its
     * owned stream. Do not manufacture a frame-rate timeline: it hides
     * dropped frames, drifts against audio and compresses stop/start gaps.
     * Zero is a valid P0-relative timestamp, not an uninitialized marker.
     * T40: a nominal-rate timeline (start + n * 1/fps) fell ~1 s behind the
     * wall clock whenever the sensor ran below the configured rate (night,
     * long exposure); the streamer's PTS sanitizer then re-anchored it,
     * which showed as a 1.08 s PTS jump every 2.5 s on both channels. The
     * vendor pack timestamp is the frame's capture time, as here. */
    ch->pack_n = p2_t4x_sections(ch, raw, is_idr, ch->packs);
#else
    memset(&ch->packs[0], 0, sizeof(ch->packs[0]));
    ch->packs[0].offset = 0;
    ch->packs[0].length = raw->length;
    source_timestamp_us = raw->timestamp
        ? raw->timestamp : p2_monotonic_us();
    fps_num = ch->attr.rcAttr.outFrmRate.frmRateNum;
    fps_den = ch->attr.rcAttr.outFrmRate.frmRateDen;
    if (!fps_num || !fps_den) {
        fps_num = 25u;
        fps_den = 1u;
    }
    frame_interval_us = (1000000ull * fps_den) / fps_num;
    if (!frame_interval_us)
        frame_interval_us = 1u;
    if (!ch->output_timestamp_us)
        ch->output_timestamp_us = source_timestamp_us;
    else
        ch->output_timestamp_us += frame_interval_us;
    ch->packs[0].timestamp = (int64_t)ch->output_timestamp_us;
    ch->packs[0].frameEnd = true;
    ch->packs[0].sliceType = is_idr ? IMP_ENC_SLICE_I : IMP_ENC_SLICE_P;
    ch->packs[0].nalType.h264NalType = ch->codec_type == IMP_ENC_TYPE_JPEG
        ? IMP_H264_NAL_UNKNOWN
        : (is_idr ? IMP_H264_NAL_SLICE_IDR : IMP_H264_NAL_SLICE);
#endif
#endif
    stream->phyAddr = raw->phys_addr;
    stream->virAddr = raw->virt_addr;
    stream->streamSize = raw->length;
#if defined(PLATFORM_T31) || defined(PLATFORM_T41) || defined(PLATFORM_T40)
    ch->last_len = raw->length;
#endif
#if defined(PLATFORM_T31)
    stream->pack = ch->cur_packs;
    stream->packCount = pack_count;
#elif defined(PLATFORM_T41) || defined(PLATFORM_T40)
    stream->pack = ch->packs;
    stream->packCount = ch->pack_n;
#else
    stream->pack = &ch->packs[0];
    stream->packCount = 1;
#endif
    stream->seq = ch->sequence++;
    stream->isVI = false;
#endif
    ch->raw_stream_out = 1;
#if defined(PLATFORM_T23)
    if (!(ch->ms_raw && ch->ms_index > 0u))
#endif
    {
        uint64_t t = p2_monotonic_us();

        if (!ch->tel_first_us) {
            ch->tel_first_us = t;
            ch->tel_first_len = raw->length;
        }
        ch->tel_last_us = t;
        ch->tel_frames++;
        ch->tel_bytes += raw->length;
        ch->tel_last_len = raw->length;
        if (is_idr)
            ch->tel_idr++;
    }
    pthread_mutex_unlock(&ch->lock);
    return 0;
}

#if defined(PLATFORM_T31)
/* Stock T31 1.1.6 (0x84c5c): IMP_Encoder_GetStream is GetStream_Impl(chn,
 * stream, block, 0); force != 0 skips the "receiving started" check, so a
 * stream that is still queued after StopRecvPic can be taken.  Without
 * receiving no new stream can come here (encoding runs in the poll), so a
 * forced get does not block: the stock call would wait forever. */
int IMP_Encoder_GetStream_Impl(int encChn, IMPEncoderStream *stream, int block, int force)
{
    if (force && p2_valid_channel(encChn) &&
        !__atomic_load_n(&p2_channels[encChn].receiving, __ATOMIC_ACQUIRE))
        block = 0;
    return IMP_Encoder_GetStream(encChn, stream, block);
}

/* Stock T31 1.1.5-zrt (0x7b5d4): the next n frames that reach encoder group
 * encGrp are dropped before encoding (n < 0 leaves the count alone; the
 * stock call has no group check, an invalid group is -1 here). */
int IMP_Encoder_DiscardInitialFrame(int encGrp, int n)
{
    if (!p2_valid_group(encGrp))
        return -1;
    if (n >= 0)
        __atomic_store_n(&p2_discard_left[encGrp], n, __ATOMIC_RELEASE);
    return 0;
}

/* Stock T31 1.1.5.2 (0x76fc8): out[i] = 1 when slot i of the group holds a
 * registered channel, else 0; group out of range or out NULL: -1. */
int IMP_Encoder_GroupWhichChnRegisted(int encGrp, int *out)
{
    int slot;

    if (!p2_valid_group(encGrp) || out == NULL)
        return -1;
    pthread_mutex_lock(&p2_slot_lock);
    for (slot = 0; slot < P2_GROUP_SLOTS; slot++) {
        int c = p2_group_slot[encGrp][slot];

        out[slot] = c >= 0 && p2_channels[c].registered ? 1 : 0;
    }
    pthread_mutex_unlock(&p2_slot_lock);
    return 0;
}
#endif

/* Hands a stream taken off the channel back to the codec and its source
 * frame back to the FrameSource. */
static int p2_return_stream(P2EncoderChannel *ch, void *raw, void *user,
                            void *frame)
{
    int result;

    /* a reused JPEG (p2_jpeg_reuse_last) is no codec stream */
    result = user == P2_JPEG_REUSE_USER
        ? 0 : AL_Codec_Encode_ReleaseStream(ch->codec, raw, user);
    if (frame != &ch->synthetic_frame &&
        p2_release_source_frame(ch->source_channel, frame) != 0)
        result = -1;
    return result;
}

/* Called with ch->lock held, returns with it held; not held during the
 * return.  Counted, so that StopRecvPic / UnRegisterChn / DestroyChn wait
 * (p2_poll_busy): they would free the codec and forget the source channel
 * underneath (E1b-05). */
static int p2_give_back(P2EncoderChannel *ch, void *raw, void *user,
                        void *frame)
{
    int ret;

    ch->returning++;
    pthread_mutex_unlock(&ch->lock);
    ret = p2_return_stream(ch, raw, user, frame);
    pthread_mutex_lock(&ch->lock);
    ch->returning--;
    pthread_cond_broadcast(&ch->poll_idle);
    return ret;
}

int IMP_Encoder_ReleaseStream(int channel, IMPEncoderStream *stream)
{
#if defined(PLATFORM_T23) || defined(PLATFORM_T30)
    static unsigned int t23_release_trace_count;
#endif
    P2EncoderChannel *ch;
    void *raw;
    void *user;
    void *frame;

    /* T41 1.2.6 0x89f4: channel >= 8 0x80040001 (0x8a54), not created
     * 0x80040008 (0x8ba8); the NULL test is OpenIMP's (-1) */
    if (!p2_valid_channel(channel))
        return P2_EC_CHN;
#if defined(PLATFORM_T41)
    if (!p2_channels[channel].created)
        return P2_EC_NOCHN;
#endif
    if (p2_null_arg(__func__, stream))
        return -1;
    ch = &p2_channels[channel];
    pthread_mutex_lock(&ch->lock);
#if defined(PLATFORM_T23)
    /* OEM 1.3.0 ReleaseStream, multi-section mode 2: a stream whose
     * pack[0].frameEnd is 0 is a section of an unfinished picture; it only
     * lets the encoder go on (i264e_release_bitstream_bsfull) and the
     * picture stays.  Here the next GetStream hands out the next section. */
    if (ch->ms_raw && ch->ms_raw == ch->raw_stream && ch->raw_stream_out &&
        ch->ms_index + 1u < ch->ms_count && stream->pack &&
        stream->packCount && !stream->pack[0].frameEnd) {
        ch->ms_index++;
        ch->raw_stream_out = 0;
        pthread_mutex_unlock(&ch->lock);
        return 0;
    }
    ch->ms_raw = NULL;
    ch->ms_index = ch->ms_count = 0u;
#endif
#if defined(PLATFORM_T31)
    /* #942: one of the streams the application holds besides raw_stream;
     * a stream that is ready meanwhile stays signalled */
    if (p2_hold_take(ch, stream, &raw, &user, &frame) == 0) {
        int ret = raw && frame ? p2_give_back(ch, raw, user, frame) : -1;

        pthread_mutex_unlock(&ch->lock);
        return ret;
    }
    ch->cur_packs = NULL;
#endif
    raw = ch->raw_stream;
    user = ch->codec_user;
    frame = ch->source_frame;
    ch->raw_stream = NULL;
    ch->raw_stream_out = 0;
    ch->codec_user = NULL;
    ch->source_frame = NULL;
    p2_evt_clear(ch);
#if defined(P2_PUSH_SELF)
    /* #1283: the stream buffer counts as taken until the codec has it
     * back; the Encoder-N thread may encode into it then */
    if (raw && frame) {
        int ret;

        ch->push_returning++;
        ret = p2_give_back(ch, raw, user, frame);
        ch->push_returning--;
        pthread_cond_broadcast(&ch->push_cond);
        pthread_mutex_unlock(&ch->lock);
        return ret;
    }
#endif
    if (!raw || !frame) {
        pthread_mutex_unlock(&ch->lock);
        return -1;
    }
#if defined(PLATFORM_T23) || defined(PLATFORM_T30)
    if (__sync_add_and_fetch(&t23_release_trace_count, 1u) <= 16u)
        p2_trace("openimp/P2: release public frame=%u raw=%p user=%p "
                 "source=%p\n", t23_release_trace_count - 1u, raw, user,
                 frame);
#endif
    {
        int ret = p2_give_back(ch, raw, user, frame);

        pthread_mutex_unlock(&ch->lock);
        return ret;
    }
}

/* Called with the channel lock held; codec is the channel's live codec. */
static int p2_request_idr_locked(int channel, void *codec)
{
#if defined(PLATFORM_T23)
    static unsigned int t23_idr_request_count;
#endif
    (void)channel;
#if defined(PLATFORM_T23)
    /* Forwarded by default: the codec latches the request and the encoder
     * thread hands it to the Helix worker right before the next frame
     * (IMP_Encoder_YuvRequestIDR, i_type = IDR on that picture, as the OEM
     * channel path does). The freeze that once made this a no-op came from
     * the request racing the frame exchange on the worker socket, which
     * had no lock then; AL_Codec_Encode_RequestIDR no longer talks to the
     * worker from the caller's thread at all. OPENIMP_T23_HELIX_IDR=0
     * restores the old behaviour (next natural GOP IDR). */
    {
        static int forward = -1;

        if (forward < 0) {
            const char *value = getenv("OPENIMP_T23_HELIX_IDR");

            forward = !(value && value[0] == '0' && value[1] == '\0');
        }
        if (forward)
            return AL_Codec_Encode_RequestIDR(codec);
    }
#endif
#if defined(PLATFORM_T23)
    /* IMP_Encoder_YuvRequestIDR can leave the standalone Helix encoder in a
     * permanently asserted IRQ state when it is called after streaming has
     * begun.  Raptor requests an IDR whenever an RTSP client joins, and the
     * next YuvEncode then wedges in the stock IRQ handler.  The configured
     * maxGop already emits regular SPS/PPS/IDR access units, so acknowledge
     * the hint and let the natural GOP provide the next safe join point. */
    if (__sync_add_and_fetch(&t23_idr_request_count, 1u) <= 16u)
        p2_trace("openimp/P2: T23 IDR request deferred to natural GOP "
                 "ch=%d request=%u\n", channel, t23_idr_request_count);
    return 0;
#elif defined(PLATFORM_T31) || defined(PLATFORM_T41)
    /* T41 1.2.6: IMP_Encoder_RequestIDR 0x3bc0c only sets channel +0x2d0, the
     * channel thread (0x35710) ORs it with the day/night change and calls
     * AL_Codec_Encode_RestartGop (0x2dc24) (#1023)
     * vendor 1.1.6 IMP_Encoder_RequestIDR (0x960e0) only sets channel
     * +0x174; the channel thread (0x8ece0) then calls
     * AL_Codec_Encode_RestartGop before the next picture: an IDR there and
     * the GOP counted from it, so a joining client or a dropped-frame
     * recovery does not add an IDR to the GOP cadence (#1020) */
    (void)codec;
    __atomic_store_n(&p2_channels[channel].gop_restart, 1, __ATOMIC_RELEASE);
    return 0;
#else
    /* The native T21/T30 Helix encoder never touches the stock YUV seam: an
     * IDR request only latches a flag consumed before the next picture, so
     * forwarding it is safe and lets a joining RTSP client start at once. */
    return AL_Codec_Encode_RequestIDR(codec);
#endif
}


int IMP_Encoder_RequestIDR(int channel)
{
    P2EncoderChannel *ch;
    void *codec;
    int ret;

    /* T41 1.2.6 0x9534: channel >= 8 0x80040001 (0x959c), not created
     * 0x80040008 (0x9628) */
    if (!p2_valid_channel(channel))
        return P2_EC_CHN;
    ch = &p2_channels[channel];
    /* An RTSP thread asks for an IDR while the stream thread may be in
     * DestroyChn: take the codec under the channel lock so it cannot be
     * freed underneath (every codec RequestIDR only latches a flag). */
    pthread_mutex_lock(&ch->lock);
    codec = ch->created ? ch->codec : NULL;
    if (!codec) {
        pthread_mutex_unlock(&ch->lock);
        return P2_EC_NOCHN;
    }
    if (ch->codec_type == IMP_ENC_TYPE_JPEG) {
        pthread_mutex_unlock(&ch->lock);
        return 0;
    }
    ret = p2_request_idr_locked(channel, codec);
    pthread_mutex_unlock(&ch->lock);
    return ret;
}

/* T40: vendor Query semantics, see p2_query.h */
#if defined(PLATFORM_T40)
#include "p2_query.h"
#endif

#if defined(PLATFORM_T41) || defined(PLATFORM_T40)
/* Query curPacks: the packs of the last coded picture, kept until the next one
 * (vendor update_one_frmstrm: T40 1.3.1 channel +0x118, T41 1.2.5 +0x12c, #2495).
 * ch->lock held. */
static uint32_t p2_t4x_cur_packs(const P2EncoderChannel *ch)
{
    const P2HWStream *raw = NULL;

#if defined(P2_PUSH)
    if (ch->push_count)
        raw = (const P2HWStream *)ch->push_ring[
            (ch->push_head + ch->push_count - 1u) % P2_PUSH_RING_MAX].stream;
#endif
    if (!raw && !ch->raw_stream_out)
        raw = (const P2HWStream *)ch->raw_stream;
    return raw ? p2_t4x_sections(ch, raw, 0, NULL) : ch->pack_n;
}
#endif

#if defined(PLATFORM_T23) || defined(PLATFORM_T30)
/* the picture Query describes: the newest one that waits for GetStream, NULL
 * when the last one was handed out.  ch->lock held. */
static const P2HWStream *p2_last_waiting(const P2EncoderChannel *ch)
{
#if defined(P2_PUSH)
    if (ch->push_count)
        return (const P2HWStream *)ch->push_ring[
            (ch->push_head + ch->push_count - 1u) % P2_PUSH_RING_MAX].stream;
#endif
    return ch->raw_stream_out ? NULL : (const P2HWStream *)ch->raw_stream;
}

/* Query curPacks on T10 - T30: the packs of the last coded picture, also after GetStream (vendor
 * T20 3.12.0 0x43bc4, T21 1.0.33 0x424c8, T23 1.3.0 0x4e540, T30 1.0.5 0xaa7b0, #2520): what
 * p2_fill_legacy_packs will make of a waiting stream, without a write to ch->packs. */
static uint32_t p2_legacy_cur_packs(const P2EncoderChannel *ch)
{
    const P2HWStream *raw = p2_last_waiting(ch);
    const uint8_t *data;
    uint32_t count = 0, at;

    if (!raw)
        return ch->pack_n;
    data = (const uint8_t *)(uintptr_t)raw->virt_addr;
    if (!data || !raw->length)
        return 0;
    at = p2_find_annexb_start4(data, 0, raw->length);
    if (ch->codec_type == IMP_ENC_TYPE_JPEG || at != 0u)
        return 1;
    while (at < raw->length && ++count < P2_MAX_PUBLIC_PACKS)
        at = p2_find_annexb_start4(data, at + 4u, raw->length);
    return count;
}
#endif

/* Query leftStreamBytes: the size of one stream buffer less the bytes of the
 * last coded picture, 0 before the first one (vendor update_one_frmstrm: T31
 * 1.1.6 0x82e14-0x82e3c, T40 1.3.1 0x68df4-0x68e10, T41 1.2.5
 * 0x358f8-0x3590c, #2503; T20 3.12.0 0x43bb4-0x43bc8, T21 1.0.33
 * 0x424b4-0x424c4, T23 1.3.0 0x4e538, T30 1.0.5 0xaa79c-0xaa7ac, #2520).
 * ch->lock held. */
static uint32_t p2_left_stream_bytes(const P2EncoderChannel *ch)
{
    const P2HWStream *raw = NULL;
    uint32_t len;

#if defined(P2_PUSH)
    if (ch->push_count)
        raw = (const P2HWStream *)ch->push_ring[
            (ch->push_head + ch->push_count - 1u) % P2_PUSH_RING_MAX].stream;
#endif
    if (!raw && !ch->raw_stream_out)
        raw = (const P2HWStream *)ch->raw_stream;
    len = raw ? raw->length : ch->last_len;
    return len && len < ch->stream_buf_size ? ch->stream_buf_size - len : 0u;
}

int IMP_Encoder_Query(int channel, IMPEncoderCHNStat *stat)
{
    P2EncoderChannel *ch;

    int code;

    /* T41 1.2.6 0x8160: channel >= 8 0x80040001 (0x81d4), not created
     * 0x80040008 (0x825c); the vendor does not test the pointer (-1 here) */
    code = p2_chn_code(channel);
    if (code)
        return code;
    if (!stat)
        return -1;
    ch = &p2_channels[channel];
#if defined(PLATFORM_T40)
    pthread_mutex_lock(&ch->lock);
    openimp_t40_query_fill(stat, ch->registered, ch->raw_stream != NULL,
                           ch->raw_stream_out,
                           __atomic_load_n(&ch->encoding, __ATOMIC_ACQUIRE));
    stat->curPacks = p2_t4x_cur_packs(ch);
    stat->leftStreamBytes = p2_left_stream_bytes(ch);
    pthread_mutex_unlock(&ch->lock);
#else
#if defined(PLATFORM_T41)
    /* No input queue (encode on demand in PollingStream/GetStream, at most
     * one finished stream): leftPics = the picture the codec is encoding
     * right now (1 from the hand-over of the source frame to the codec until
     * its stream is back, 0 while PollingStream only waits for the next
     * frame), leftStreamFrames = the finished stream that waits for
     * GetStream, leftStreamBytes/curPacks of the last picture, work_done 0
     * while a picture is encoded (vendor: 0 = running, 1 = idle). */
    {
        int encoding = __atomic_load_n(&ch->encoding, __ATOMIC_ACQUIRE);

        pthread_mutex_lock(&ch->lock);
        memset(stat, 0, sizeof(*stat));
        stat->registered = ch->registered != 0;
        stat->leftPics = encoding ? 1u : 0u;
        if (ch->raw_stream && !ch->raw_stream_out)
            stat->leftStreamFrames = 1u;
        stat->leftStreamBytes = p2_left_stream_bytes(ch);
        stat->curPacks = p2_t4x_cur_packs(ch);
        stat->work_done = encoding ? 0u : 1u;
        pthread_mutex_unlock(&ch->lock);
    }
#else
    /* No input queue (encode on demand in PollingStream/GetStream, at most
     * one finished stream): leftPics = the picture being encoded right now,
     * leftStreamFrames = the finished stream that waits for GetStream,
     * leftStreamBytes/curPacks of the last picture, work_done 0 while a
     * PollingStream encodes (vendor: 1 = idle). */
    pthread_mutex_lock(&ch->lock);
    memset(stat, 0, sizeof(*stat));
    stat->registered = ch->registered != 0;
    stat->leftPics = ch->in_poll > 0 ? 1u : 0u;
    if (ch->raw_stream && !ch->raw_stream_out) {
        stat->leftStreamFrames = 1u;
        stat->curPacks = 1u;
    }
#if defined(P2_PUSH)
    stat->leftStreamFrames += ch->push_count;
#endif
#if defined(PLATFORM_T23) || defined(PLATFORM_T30)
    stat->curPacks = p2_legacy_cur_packs(ch);
#endif
    stat->leftStreamBytes = p2_left_stream_bytes(ch);
    stat->work_done = ch->in_poll > 0 ? 0u : 1u;
    pthread_mutex_unlock(&ch->lock);
#endif
#endif
    return 0;
}

/* OpenIMP extension (beyond vendor): cumulative per-channel encoder
 * telemetry since CreateChn, counted when a stream is handed out by
 * GetStream.  Not in any vendor SDK; weak-linkable by streamers. */
int OpenIMP_Encoder_StreamIsReused(int channel, const IMPEncoderStream *stream)
{
    P2EncoderChannel *ch;
    int reused;

    if (!p2_valid_channel(channel) || !stream)
        return -1;
    ch = &p2_channels[channel];
    pthread_mutex_lock(&ch->lock);
    if (!ch->raw_stream || !ch->raw_stream_out ||
#if defined(PLATFORM_T31)
        stream->pack != (ch->cur_packs ? ch->cur_packs : ch->packs))
#else
        stream->pack != ch->packs)
#endif
        reused = -1;
    else
        reused = ch->raw_stream == &ch->jpeg_reuse;
    pthread_mutex_unlock(&ch->lock);
    return reused;
}

int OpenIMP_Encoder_GetTelemetry(int channel, OpenIMPEncoderTelemetry *t)
{
    P2EncoderChannel *ch;
    OpenIMPEncoderTelemetry full, *out = t;
    uint64_t span_us;
    uint32_t n;

    if (!p2_valid_channel(channel) || !out || !p2_channels[channel].created ||
        out->size < 2 * sizeof(uint32_t))
        return -1;
    n = out->size < sizeof(full) ? out->size : (uint32_t)sizeof(full);
    t = &full;
    ch = &p2_channels[channel];
    pthread_mutex_lock(&ch->lock);
    memset(t, 0, sizeof(*t));
    t->frames = ch->tel_frames;
    t->bytes = ch->tel_bytes;
    t->idr_frames = ch->tel_idr;
    t->last_frame_bytes = ch->tel_last_len;
    t->encode_us_last = ch->tel_enc_us_last;
    t->encode_us_max = ch->tel_enc_us_max;
    t->encode_us_avg = ch->tel_frames
        ? (uint32_t)(ch->tel_enc_us_sum / ch->tel_frames) : 0u;
    span_us = ch->tel_last_us > ch->tel_first_us
        ? ch->tel_last_us - ch->tel_first_us : 0u;
    if (span_us && ch->tel_frames > 1) {
        /* the first frame opens the window: n-1 frames in span */
        t->fps_x100 = (uint32_t)((ch->tel_frames - 1) * 100000000ull / span_us);
        t->avg_kbps = (uint32_t)((ch->tel_bytes - ch->tel_first_len) * 8000ull / span_us);
    }
    t->encoding = (uint32_t)__atomic_load_n(&ch->encoding, __ATOMIC_ACQUIRE);
    pthread_mutex_unlock(&ch->lock);
    full.size = n;
    full.version = OPENIMP_ENCODER_TELEMETRY_VERSION;
    memcpy(out, &full, n);
    return 0;
}

#if defined(PLATFORM_T40)
extern int AL_Codec_Encode_SetSei(void *codec, int mode, const uint8_t *uuid,
                                  const uint8_t *data, uint32_t size);

/* Vendor T40 1.3.1 IMP_Encoder_SetChnSeiAttr (0x6d0a8): channel < 13 and
 * created (-1); with a mode other than NONE the uuid and userData pointers
 * must be set (-1) and a userDataSize above 128 is cut to 128 in the
 * caller's struct (warning); the codec gets the mode (INTRA: SEI in front of
 * intra pictures, ALL: every picture; other values count as INTRA as in the
 * vendor flag arithmetic), the uuid and the data (-1 if it refuses).
 * OpenIMP copies uuid and data (src/t40/t40_sei.h writes the
 * user_data_unregistered SEI in front of the slice, H.264 and H.265).
 * GetChnSeiAttr (0x6d3b0) answers what was set (the caller's pointers). */
int IMP_Encoder_SetChnSeiAttr(int channel, IMPEncoderSeiAttr *attr)
{
    P2EncoderChannel *ch;
    int mode, ret;

    if (!p2_valid_channel(channel) || !attr)
        return -1;
    ch = &p2_channels[channel];
    mode = attr->SeiMode == IMP_ENC_SEI_MODE_NONE ? 0
         : attr->SeiMode == IMP_ENC_SEI_MODE_ALL ? 2 : 1;
    if (mode && (!attr->uuid || !attr->userData)) {
        IMP_LOG_LIMITED(LOG_ERR, "Encoder",
                        "IMP_Encoder_SetChnSeiAttr: chn%d uuid or userData is NULL",
                        channel);
        return -1;
    }
    if (attr->userDataSize > 128u) {
        IMP_LOG_LIMITED(LOG_WARNING, "Encoder",
                        "IMP_Encoder_SetChnSeiAttr: chn%d userDataSize %u > 128, cut to 128",
                        channel, (unsigned int)attr->userDataSize);
        attr->userDataSize = 128u;
    }
    pthread_mutex_lock(&ch->lock);
    if (!ch->created || !ch->codec || ch->codec_type == IMP_ENC_TYPE_JPEG) {
        pthread_mutex_unlock(&ch->lock);
        return -1;
    }
    ret = AL_Codec_Encode_SetSei(ch->codec, mode, attr->uuid, attr->userData,
                                 attr->userDataSize);
    if (ret == 0) {
        ch->sei_attr = *attr;
        ch->sei_attr.SeiMode = (IMPEncoderSEIMode)mode;
    }
    pthread_mutex_unlock(&ch->lock);
    return ret < 0 ? -1 : 0;
}

int IMP_Encoder_GetChnSeiAttr(int channel, IMPEncoderSeiAttr *attr)
{
    P2EncoderChannel *ch;

    if (!p2_valid_channel(channel) || !attr)
        return -1;
    ch = &p2_channels[channel];
    pthread_mutex_lock(&ch->lock);
    if (!ch->created || !ch->codec || ch->codec_type == IMP_ENC_TYPE_JPEG) {
        pthread_mutex_unlock(&ch->lock);
        return -1;
    }
    *attr = ch->sei_attr;
    pthread_mutex_unlock(&ch->lock);
    return 0;
}
#endif

#if defined(PLATFORM_T40) || defined(PLATFORM_T41)
/* Vendor T40 1.3.1 IMP_Encoder_SetFrameRelease (0x6d728): channel < 13 and
 * created (-1 otherwise), num/den stored in the channel record under the
 * channel mutex, 0.  The vendor's release helper hands the source frame
 * back num/den of a frame interval after queueing; OpenIMP returns every
 * capture frame as soon as the AVPU has consumed it (see T40_STATUS.md), so
 * the ratio is kept but changes nothing (same as the T31 build).
 * T41 (vendor libimp 1.2.5 0x4b804 and 1.2.6 0x4dd88): the same, with the T41
 * channel check (below 8, else 0x80040001) and 0x80040008 for a channel
 * that was not created. */
int IMP_Encoder_SetFrameRelease(int channel, int num, int den)
{
    P2EncoderChannel *ch;

#if defined(PLATFORM_T41)
#define P2_FR_BAD_CHN ((int)0x80040001)
#define P2_FR_NO_CHN ((int)0x80040008)
#else
#define P2_FR_BAD_CHN (-1)
#define P2_FR_NO_CHN (-1)
#endif
    if (!p2_valid_channel(channel))
        return P2_FR_BAD_CHN;
    ch = &p2_channels[channel];
    pthread_mutex_lock(&ch->lock);
    if (!ch->created) {
        pthread_mutex_unlock(&ch->lock);
        return P2_FR_NO_CHN;
    }
    ch->release_num = num;
    ch->release_den = den;
    pthread_mutex_unlock(&ch->lock);
    return 0;
}
#endif

int IMP_Encoder_GetChnAttr(int channel, IMPEncoderChnAttr *attr)
{
    /* T41 1.2.6 0x7a38: channel >= 8 0x80040001 (0x7aa0), not created
     * 0x80040008 (0x7b30), NULL attr 0x80040010 (0x7b90) */
    int code = p2_chn_code(channel);

    if (code)
        return code;
    if (!attr)
        return P2_EC_NULL;
    *attr = p2_channels[channel].attr;
#if defined(PLATFORM_T41) || defined(PLATFORM_T40)
    if (p2_channels[channel].rb_hold) {
        attr->rcAttr = p2_channels[channel].rb_rc;
        attr->gopAttr = p2_channels[channel].rb_gop;
    }
#endif
#if defined(PLATFORM_T41)
    /* vendor: the GOP read-back is the IDR distance, kept as stored (#475) */
#endif
    return 0;
}

#if !defined(PLATFORM_T23) && !defined(PLATFORM_T30)
int IMP_Encoder_SetDefaultParam(IMPEncoderChnAttr *attr, IMPEncoderProfile profile,
                                IMPEncoderRcMode rc_mode, int width, int height,
                                int fps_num, int fps_den, int gop_length,
                                int max_same_scene, int quality, int bitrate)
{
    uint32_t codec_type;

    /* The vendor does not test attr (NULL faults there); OpenIMP: -1. */
    if (!attr)
        return -1;
    codec_type = ((uint32_t)profile >> 24) & 0xffu;
    /* Addresses 0x831bc.. below are of a linked libimp.so whose version was
     * not recorded (the -1 returns hold for T31/T40); T41 1.2.6
     * imp_encoder.c.o IMP_Encoder_SetDefaultParam 0x6184 makes the same three
     * tests in the same order with codes: type 0x80040002 (sltiu 0x61a0,
     * 0x6214), frmRateDen 0 0x80040040 (0x6224, 0x6270), rc mode
     * 0x80040002 (sltiu 0x62b4, exit 0x62dc -> 0x61f8).
     * Vendor 0x831bc/0x831ec (log line 1784). `srl s2,a1,0x18` takes the
     * encode type out of the top byte of the profile and `sltiu v0,s2,5`
     * refuses every type but 0..4 (AVC, HEVC, JPEG and the two pack
     * pseudo-types). The vendor returns without touching *attr, so the
     * caller's buffer stays as it was. */
    if (codec_type > 4u) {
        IMP_LOG_LIMITED(LOG_ERR, "Encoder",
                        "unsupported encode type:%d, we only support avc, "
                        "hevc and jpeg type", (int)codec_type);
        return P2_EC_GRP;
    }
    /* Vendor 0x831f4 (log line 1789). `lw s3,112(sp); beqz s3` refuses a
     * zero frame-rate denominator; the message prints frmRateNum and then
     * frmRateDen as the constant 0 (the vendor re-uses the value it just
     * tested). */
    if (fps_den == 0) {
        IMP_LOG_LIMITED(LOG_ERR, "Encoder",
                        "invalid parameters:frmRateNum = %d, frmRateDen = %d",
                        fps_num, fps_den);
        return P2_EC_PARAM;
    }
    /* Vendor 0x8320c/0x83210 (log line 1798). `sltiu s7,a2,9` only runs
     * after the `beq s2,v0(=4),0x8337c` at 0x83204, so JPEG accepts any rc
     * mode while the other codecs are limited to the nine known ones. */
    if (codec_type != IMP_ENC_TYPE_JPEG && (uint32_t)rc_mode > 8u) {
        IMP_LOG_LIMITED(LOG_ERR, "Encoder",
                        "unsupported rcmode:%d, we only support fixqp, cbr, "
                        "vbr, capped vbr, capped quality", (int)rc_mode);
        return P2_EC_GRP;
    }
    /* OpenIMP only (no vendor test): width, height, frmRateNum <= 0 and a
     * negative frmRateDen are refused with -1 */
    if (width <= 0 || height <= 0 || fps_num <= 0 || fps_den < 0)
        return -1;

    /* Deliberate OpenIMP deviation: the stock code reads the height with
     * `lhu s5,104(sp)` and the width with `andi s8,a3,0xffff` and never
     * tests either for zero (it would just compute a zero-size stream), so
     * the width/height test above is stricter than the vendor's. */
#if defined(PLATFORM_T31)
    if (codec_type == 4u)      /* vendor 0x931cc: the pack pseudo-type forces rc mode 0 (#868) */
        rc_mode = IMP_ENC_RC_MODE_FIXQP;
#endif
    memset(attr, 0, sizeof(*attr));
    attr->encAttr.profile = profile;
    attr->encAttr.level = 51;
    attr->encAttr.maxPicWidth = (uint16_t)width;
    attr->encAttr.maxPicHeight = (uint16_t)height;
    attr->encAttr.picFormat = 0x188u;
    attr->rcAttr.attrRcMode.rcMode = rc_mode;
    attr->rcAttr.outFrmRate.frmRateNum = (uint32_t)fps_num;
    attr->rcAttr.outFrmRate.frmRateDen = (uint32_t)fps_den;
    attr->gopAttr.uGopLength = (uint16_t)gop_length;
    attr->gopAttr.uMaxSameSenceCnt = (uint32_t)max_same_scene;
#if defined(PLATFORM_T31) || defined(PLATFORM_T40)
    /* T31 1.1.6 IMP_Encoder_SetDefaultParam (0x831a0, #866): GOP mode
     * DEFAULT (2) (attr word 22 = 2); a same-scene count below 1 becomes 1.
     * T40 1.3.1 (0x68f64) the same: count 0x691cc-0x691dc, level and tier
     * 0x69130-0x69150, 0x691ac (#2335 E1b-20 / E1b-21). */
    attr->gopAttr.uGopCtrlMode = IMP_ENC_GOP_CTRL_MODE_DEFAULT;
    if (max_same_scene < 1)
        attr->gopAttr.uMaxSameSenceCnt = 1;
    /* #868, read back from the vendor on the T31X .224 (all codecs, rc modes,
     * qualities): level 0x33 / tier 0 for AVC, 0x32 / tier 1 for HEVC (tier =
     * the top byte of the profile), 0 / 0 for JPEG and the pack types;
     * encOptions 0x40028, encTools 0x9c */
    attr->encAttr.level = codec_type == 0u ? 0x33u : codec_type == 1u ? 0x32u : 0u;
    attr->encAttr.tier = codec_type == 1u ? (uint8_t)codec_type : 0u;
#endif
#if defined(PLATFORM_T31)
    attr->encAttr.encOptions = 0x40028u;
    attr->encAttr.encTools = 0x9cu;
#endif
#if defined(PLATFORM_T41)
    /* T41 1.2.6 IMP_Encoder_SetDefaultParam (0x38014), read back on .32
     * with the vendor libimp: GOP mode DEFAULT (2), encOptions 0x1040028
     * (JPEG 0x40028), encTools 0x1c; iInitialQP the caller's value
     * unchecked; FIXQP and H.264/H.265 rate control iMinQP 18, iMaxQP 45,
     * CBR/VBR/capped iIPDelta/iPBDelta -1, eRcOptions 1, uMaxPictureSize
     * 2 * bitrate, VBR and capped uMaxBitRate (bitrate * 4) / 3, capped
     * uMaxPSNR 42.  JPEG forces FIXQP with iMinQP 1, iMaxQP 100. */
    attr->gopAttr.uGopCtrlMode = IMP_ENC_GOP_CTRL_MODE_DEFAULT;
    attr->encAttr.encOptions = codec_type == IMP_ENC_TYPE_JPEG ? 0x40028u
                                                               : 0x1040028u;
    attr->encAttr.encTools = 0x1cu;
    if (codec_type == IMP_ENC_TYPE_JPEG) {
        attr->rcAttr.attrRcMode.rcMode = IMP_ENC_RC_MODE_FIXQP;
        attr->rcAttr.attrRcMode.attrFixQp.iInitialQP = (int16_t)quality;
        attr->rcAttr.attrRcMode.attrFixQp.iMinQP = 1;
        attr->rcAttr.attrRcMode.attrFixQp.iMaxQP = 100;
    } else if (rc_mode == IMP_ENC_RC_MODE_FIXQP) {
        attr->rcAttr.attrRcMode.attrFixQp.iInitialQP = (int16_t)quality;
        attr->rcAttr.attrRcMode.attrFixQp.iMinQP = 18;
        attr->rcAttr.attrRcMode.attrFixQp.iMaxQP = 45;
    } else if (rc_mode == IMP_ENC_RC_MODE_CBR ||
               rc_mode == IMP_ENC_RC_MODE_VBR ||
               rc_mode == IMP_ENC_RC_MODE_CAPPED_VBR ||
               rc_mode == IMP_ENC_RC_MODE_CAPPED_QUALITY) {
        IMPEncoderAttrVbr *vbr = &attr->rcAttr.attrRcMode.attrVbr;

        /* CBR has the same prefix up to eRcOptions/uMaxPictureSize, which
         * sit 4 bytes earlier (no uMaxBitRate) */
        if (rc_mode == IMP_ENC_RC_MODE_CBR) {
            IMPEncoderAttrCbr *cbr = &attr->rcAttr.attrRcMode.attrCbr;

            cbr->uTargetBitRate = (uint32_t)bitrate;
            cbr->iInitialQP = (int16_t)quality;
            cbr->iMinQP = 18;
            cbr->iMaxQP = 45;
            cbr->iIPDelta = -1;
            cbr->iPBDelta = -1;
            cbr->eRcOptions = 1;
            cbr->uMaxPictureSize = (uint32_t)bitrate * 2u;
        } else {
            vbr->uTargetBitRate = (uint32_t)bitrate;
            vbr->uMaxBitRate = ((uint32_t)bitrate * 4u) / 3u;
            vbr->iInitialQP = (int16_t)quality;
            vbr->iMinQP = 18;
            vbr->iMaxQP = 45;
            vbr->iIPDelta = -1;
            vbr->iPBDelta = -1;
            vbr->eRcOptions = 1;
            vbr->uMaxPictureSize = (uint32_t)bitrate * 2u;
            if (rc_mode != IMP_ENC_RC_MODE_VBR)
                attr->rcAttr.attrRcMode.attrCappedVbr.uMaxPSNR = 42;
        }
    }
    return 0;
#elif defined(PLATFORM_T40)
    /* T40 1.3.1 libimp read back on the Eufy .184 (2026-10-24): GOP mode
     * DEFAULT (2), encOptions 0x40828, encTools 0x9c for every codec; the
     * initial QP is the caller's value unchecked (-1 stays -1); a JPEG
     * channel is forced to FIXQP whatever rc mode was asked. */
    attr->encAttr.encOptions = 0x40828u;
    attr->encAttr.encTools = 0x9cu;
    if (codec_type == IMP_ENC_TYPE_JPEG)
        attr->rcAttr.attrRcMode.rcMode = IMP_ENC_RC_MODE_FIXQP;
#endif
    if (codec_type == IMP_ENC_TYPE_JPEG || rc_mode == IMP_ENC_RC_MODE_FIXQP) {
#if defined(PLATFORM_T40) || defined(PLATFORM_T31)   /* T31: the vendor stores the caller's value unchecked (#868) */
        attr->rcAttr.attrRcMode.attrFixQp.iInitialQP = (int16_t)quality;
#else
        attr->rcAttr.attrRcMode.attrFixQp.iInitialQP =
            (int16_t)((quality >= 1 && quality <= 99) ? quality : 25);
#endif
#if defined(PLATFORM_T31) || defined(PLATFORM_T40)
    /* T40 1.3.1 returns the same CBR fields (read back on the Eufy T40XP:
     * iInitialQP -1, 15..48, iIPDelta -1, eRcOptions 1, 2 * bitrate).
     * OEM T31 1.1.6 IMP_Encoder_SetDefaultParam (0x831a0, jump table
     * 0xe9e34 on the rc mode): iInitialQP = the caller's value, iMinQP 15,
     * iMaxQP 48, iIPDelta/iPBDelta -1, eRcOptions 1, uMaxPictureSize =
     * 2 * bitrate; VBR and the capped modes uMaxBitRate = 4/3 * bitrate
     * (unsigned 32-bit (bitrate * 4) / 3), the capped modes uMaxPSNR 42.
     * Other modes leave the rc fields 0. */
    } else if (rc_mode == IMP_ENC_RC_MODE_CBR) {
        IMPEncoderAttrCbr *cbr = &attr->rcAttr.attrRcMode.attrCbr;

        cbr->uTargetBitRate = (uint32_t)bitrate;
        cbr->iInitialQP = (int16_t)quality;
        cbr->iMinQP = 15;
        cbr->iMaxQP = 48;
        cbr->iIPDelta = -1;
        cbr->iPBDelta = -1;
        cbr->eRcOptions = 1;
        cbr->uMaxPictureSize = (uint32_t)bitrate * 2u;
    } else if (rc_mode == IMP_ENC_RC_MODE_VBR ||
               rc_mode == IMP_ENC_RC_MODE_CAPPED_VBR ||
               rc_mode == IMP_ENC_RC_MODE_CAPPED_QUALITY) {
        IMPEncoderAttrVbr *vbr = &attr->rcAttr.attrRcMode.attrVbr;

        vbr->uTargetBitRate = (uint32_t)bitrate;
        vbr->uMaxBitRate = ((uint32_t)bitrate * 4u) / 3u;
        vbr->iInitialQP = (int16_t)quality;
        vbr->iMinQP = 15;
        vbr->iMaxQP = 48;
        vbr->iIPDelta = -1;
        vbr->iPBDelta = -1;
        vbr->eRcOptions = 1;
        vbr->uMaxPictureSize = (uint32_t)bitrate * 2u;
        if (rc_mode != IMP_ENC_RC_MODE_VBR)
            attr->rcAttr.attrRcMode.attrCappedVbr.uMaxPSNR = 42;
    }
#else
    } else if (rc_mode == IMP_ENC_RC_MODE_CBR) {
        attr->rcAttr.attrRcMode.attrCbr.uTargetBitRate = (uint32_t)bitrate;
        attr->rcAttr.attrRcMode.attrCbr.iInitialQP = 26;
        attr->rcAttr.attrRcMode.attrCbr.iMinQP = 15;
        attr->rcAttr.attrRcMode.attrCbr.iMaxQP = 45;
        attr->rcAttr.attrRcMode.attrCbr.iIPDelta = -1;
    } else {
        attr->rcAttr.attrRcMode.attrVbr.uTargetBitRate = (uint32_t)bitrate;
        attr->rcAttr.attrRcMode.attrVbr.uMaxBitRate = (uint32_t)bitrate;
        attr->rcAttr.attrRcMode.attrVbr.iInitialQP = 26;
        attr->rcAttr.attrRcMode.attrVbr.iMinQP = 15;
        attr->rcAttr.attrRcMode.attrVbr.iMaxQP = 45;
        attr->rcAttr.attrRcMode.attrVbr.iIPDelta = -1;
#if !defined(PLATFORM_T41)
        /* OEM T31 1.1.6 default for CappedVBR/CappedQuality: 42 dB */
        if (rc_mode == IMP_ENC_RC_MODE_CAPPED_VBR ||
            rc_mode == IMP_ENC_RC_MODE_CAPPED_QUALITY)
            attr->rcAttr.attrRcMode.attrCappedVbr.uMaxPSNR = 42;
#endif
    }
#endif
    return 0;
}
#endif

/* libimp: RequestIDR, then drain the streams already encoded (Query's
 * leftStreamFrames times PollingStream/GetStream/ReleaseStream).  OpenIMP
 * encodes on demand in PollingStream, so the only encoded stream that can
 * wait is the one a PollingStream left for GetStream: it is dropped here,
 * unless GetStream already handed it out (the application still reads it
 * and gives it back with ReleaseStream, as with the stock library). */
int IMP_Encoder_FlushStream(int channel)
{
    P2EncoderChannel *ch;
    int idr = 0;

    /* T41 1.2.6 0x9640: 0x80040001 (0x9664), 0x80040008 (0x96f4), then the
     * code of Query / RequestIDR (0x975c, 0x97c8) */
    int code = p2_chn_code(channel);

    if (code)
        return code;
    code = IMP_Encoder_RequestIDR(channel);
    if (code < 0)
        return code;
    ch = &p2_channels[channel];
    /* #2499: an IDR coded since the request can be among the dropped
     * streams (a second thread encodes): ask again, or the rest of the GOP
     * refers to a picture the application never got */
    p2_drop_unread_stream(ch, &idr);
    return idr ? IMP_Encoder_RequestIDR(channel) : 0;
}

/* Streams the application has not taken (GetStream) go back to the codec.
 * Returns how many; *idr (may be NULL) is set when one was an IDR. */
static int p2_drop_unread_stream(P2EncoderChannel *ch, int *idr)
{
    int dropped = 0;
    void *raw = NULL;
    void *user = NULL;
    void *frame = NULL;
    int channel = (int)(ch - p2_channels);

    pthread_mutex_lock(&ch->lock);
    if (ch->created && ch->raw_stream && !ch->raw_stream_out &&
        ch->source_frame) {
        raw = ch->raw_stream;
        user = ch->codec_user;
        frame = ch->source_frame;
        dropped++;
        if (idr && p2_stream_is_idr(ch, raw))
            *idr = 1;
        ch->raw_stream = NULL;
        ch->codec_user = NULL;
        ch->source_frame = NULL;
#if defined(PLATFORM_T23)
        ch->ms_raw = NULL;
        ch->ms_index = ch->ms_count = 0u;
#endif
        p2_evt_clear(ch);
        p2_trace("openimp/P2: ch=%d dropped an unread stream\n",
                 channel);
        (void)p2_give_back(ch, raw, user, frame);
    }
    pthread_mutex_unlock(&ch->lock);
#if defined(P2_PUSH)
    for (;;) {
        unsigned int slot;

        pthread_mutex_lock(&ch->lock);
        if (!ch->push_count) {
#if defined(P2_PUSH_SELF)
            /* #1319 N2: Encoder-N sees the free room at once */
            pthread_cond_broadcast(&ch->push_cond);
#endif
            pthread_mutex_unlock(&ch->lock);
            break;
        }
        slot = ch->push_head;
        raw = ch->push_ring[slot].stream;
        user = ch->push_ring[slot].user;
        frame = ch->push_ring[slot].frame;
        ch->push_head = (slot + 1u) % P2_PUSH_RING_MAX;
        ch->push_count--;
        dropped++;
        if (idr && p2_stream_is_idr(ch, raw))
            *idr = 1;
        (void)p2_give_back(ch, raw, user, frame);
        pthread_mutex_unlock(&ch->lock);
    }
#endif
    return dropped;
}

/* IMP_Encoder_SetbufshareChn(encChn, shareChn).
 *
 * Vendor (T31 1.1.6 0x83570, T40 1.3.1 0x692d4, T41 1.2.6 0x38414,
 * disassembled): encChn must be below the channel limit and so must shareChn
 * - a negative shareChn passes and means "no sharing", the default and the
 * value after DestroyChn.  The value is stored in the channel record (T31
 * +512, T40 +984, T41 +1304) and logged.  IMP_Encoder_CreateChn keeps it
 * over its memset and reads it for a JPEG channel only: with shareChn >= 0
 * the video channel's record must already hold its encoder (else "Jpeg
 * channel need create after channel 0" and CreateChn fails), and the JPEG
 * channel then borrows that channel's stream manager and stream contexts
 * (AL_Set_StreamMngrCtx / AL_Set_StreampCtx) and skips building its own pool
 * of stream buffers (the PutStreamBuffer loop of AL_Codec_Encode_Create);
 * T41 also rejects IMP_ENC_OPT_MMA then.  Nothing else reads it.  A bad
 * number fails with -1 on T31/T40 and 0x80040001 on T41.
 *
 * OpenIMP has no per-JPEG-channel stream buffer pool to skip: JPEG is
 * software on T40/T41 (heap output, no AVPU stream buffer) and the T31
 * hardware JPEG core uses one process-wide stream buffer for all JPEG
 * channels.  Sharing the video channel's buffers would save no rmem and only
 * tie the JPEG channel to the video encoder's lifetime, so the value is kept
 * as the vendor keeps it, the argument checks and return codes are the
 * vendor's, and CreateChn only warns (instead of failing) where the vendor
 * would fail. */
#if defined(PLATFORM_T41)
#define P2_BUFSHARE_ERROR ((int)0x80040001u)
#else
#define P2_BUFSHARE_ERROR (-1)
#endif

#if defined(PLATFORM_T41)
/* IMP_Encoder_SetAvpuBsShare(bool enAvpuBs, uint32_t avpuBsSize), vendor T41
 * 1.2.6 0x36c78 (disassembled, run against the open driver on a T41 board):
 * on, before CreateChn: one shared AVPU bitstream buffer of avpuBsSize bytes
 * (0: 0x23b700) replaces the private stream buffers of every H.264/H.265
 * channel created while it is on; their stream count defaults to 2 (the vendor: 1) and the
 * pictures are handed out from heap copies (phyAddr 0).  off, after
 * DestroyChn: frees it.  Returns 0 in every case except an allocation
 * failure (0x80040100); CreateChn of a channel whose stream buffer does not
 * fit fails with 0x80048008. */
int IMP_Encoder_SetAvpuBsShare(bool enAvpuBs, uint32_t avpuBsSize)
{
    EncoderInit();
    return AL_Codec_Encode_SetAvpuBsShare(enAvpuBs ? 1 : 0, avpuBsSize);
}
#endif

int IMP_Encoder_SetbufshareChn(int channel, int share_channel)
{
#if defined(PLATFORM_T31) || defined(PLATFORM_T40) || defined(PLATFORM_T41)
    P2EncoderChannel *ch;

    if (channel < 0 || channel >= P2_MAX_CHANNELS) {
        IMP_LOG_LIMITED(LOG_ERR, "Encoder", "encChn Channel Num: %d", channel);
        return P2_BUFSHARE_ERROR;
    }
    if (share_channel >= P2_MAX_CHANNELS) {
        IMP_LOG_LIMITED(LOG_ERR, "Encoder", "Invalid share Channel Num: %d",
                        share_channel);
        return P2_BUFSHARE_ERROR;
    }
    EncoderInit();
    ch = &p2_channels[channel];
    pthread_mutex_lock(&ch->lock);
    ch->bufshare_chn = share_channel;
    pthread_mutex_unlock(&ch->lock);
    p2_trace("openimp/P2: SetbufshareChn ch=%d share=%d\n", channel,
             share_channel);
    return 0;
#else
    /* no such function in the vendor libimp of these SoCs */
    return p2_valid_channel(channel) && p2_valid_channel(share_channel) ? 0 : -1;
#endif
}

/* T41 1.2.6 0xb7d4 / 0xb950: channel >= 8 0x80040001 (0xb83c, 0xb974),
 * NULL 0x80040010 (0xb8a8, 0xb9ec), ijpege_set/get_param failure
 * 0x80040040 (0xb944, 0xba80) */
int IMP_Encoder_SetJpegeQl(int channel, IMPEncoderJpegeQl *quality)
{
    if (!p2_valid_channel(channel))
        return P2_EC_CHN;
    if (!quality)
        return P2_EC_NULL;
#if defined(PLATFORM_T23) || defined(PLATFORM_T30) || defined(PLATFORM_T41) || \
    defined(PLATFORM_T21)
    {
        P2EncoderChannel *ch = &p2_channels[channel];
        int result = 0;

        pthread_mutex_lock(&ch->lock);
        ch->jpeg_quality = *quality;
        /* a channel created later picks it up in IMP_Encoder_CreateChn */
        if (ch->codec)
            result = AL_Codec_Encode_SetJpegQl(ch->codec,
                                               quality->user_ql_en,
                                               quality->qmem_table);
        pthread_mutex_unlock(&ch->lock);
#if defined(PLATFORM_T41)
        if (result != 0)
            return P2_EC_PARAM;
#endif
        return result;
    }
#else
    p2_channels[channel].jpeg_quality = *quality;
    return 0;
#endif
}

int IMP_Encoder_GetJpegeQl(int channel, IMPEncoderJpegeQl *quality)
{
    if (!p2_valid_channel(channel))
        return P2_EC_CHN;
    if (!quality)
        return P2_EC_NULL;
    *quality = p2_channels[channel].jpeg_quality;
    return 0;
}

int IMP_Encoder_SetMaxStreamCnt(int channel, int count)
{
    P2EncoderChannel *ch;

    /* T41 1.2.6 0x9858: channel >= 8 0x80040001 (0x98c0), created
     * 0x80040004 (0x9948); the count range is OpenIMP's (-1) */
    if (!p2_valid_channel(channel))
        return P2_EC_CHN;
    if (count <= 0 || count > 16)
        return -1;
    EncoderInit();
    ch = &p2_channels[channel];
    pthread_mutex_lock(&ch->lock);
#if defined(PLATFORM_T31) || defined(PLATFORM_T40) || defined(PLATFORM_T41)
    /* Stock: the count is taken when the channel is created; on a created
     * channel the call logs an error and fails (any codec, JPEG included;
     * T40 1.3.1 libimp: channel index >= 0 -> -1, count unchanged). */
    if (ch->created) {
        pthread_mutex_unlock(&ch->lock);
        return P2_EC_EXIST;
    }
#endif
    if (ch->codec &&
        AL_Codec_Encode_SetStreamBufferCount(ch->codec, count) != 0) {
        pthread_mutex_unlock(&ch->lock);
        return -1;
    }
    ch->max_stream_count = count;
    ch->stream_count_set = 1;
    pthread_mutex_unlock(&ch->lock);
    p2_trace("openimp/P2: SetMaxStreamCnt ch=%d count=%d\n",
             channel, count);
    return 0;
}

/* T41 1.2.6 0x9960 / 0x9b08: only channel >= 8 0x80040001 (0x99cc,
 * 0x9b74); the NULL test is OpenIMP's (-1) */
int IMP_Encoder_GetMaxStreamCnt(int channel, int *count)
{
    if (!p2_valid_channel(channel))
        return P2_EC_CHN;
    if (!count)
        return -1;
    EncoderInit();
    *count = p2_channels[channel].max_stream_count;
    return 0;
}

/* E1b-06: a setter uses the codec and the attributes of the channel; a
 * DestroyChn or a poll in another thread must not run in between.  An
 * invalid channel number is answered by the setter itself. */
static int p2_setter_lock(int channel)
{
    if (!p2_valid_channel(channel))
        return 0;
    EncoderInit();
    pthread_mutex_lock(&p2_channels[channel].lock);
    return 1;
}

static void p2_setter_unlock(int channel, int locked)
{
    if (locked)
        pthread_mutex_unlock(&p2_channels[channel].lock);
}

/* T41 1.2.6 0x9a00: channel >= 8 0x80040001 (0x9a68), created 0x80040004
 * (0x9af0); size <= 0 is OpenIMP's (-1) */
static int p2_locked_SetStreamBufSize(int channel, uint32_t size)
{
    if (!p2_valid_channel(channel))
        return P2_EC_CHN;
    if ((int)size <= 0)
        return -1;
    EncoderInit();
    if (p2_channels[channel].created)
        return P2_EC_EXIST;
    p2_channels[channel].stream_buf_size = size;
    return 0;
}

int IMP_Encoder_SetStreamBufSize(int channel, uint32_t size)
{
    int locked = p2_setter_lock(channel);
    int ret = p2_locked_SetStreamBufSize(channel, size);

    p2_setter_unlock(channel, locked);
    return ret;
}

int IMP_Encoder_GetStreamBufSize(int channel, uint32_t *size)
{
    if (!p2_valid_channel(channel))
        return P2_EC_CHN;
    if (!size)
        return -1;

    EncoderInit();
    *size = p2_channels[channel].stream_buf_size;
    return 0;
}

#if defined(PLATFORM_T31)
static void p2_t31_gop_rate(IMPEncoderFrmRate rate, int reduce,
                            uint32_t *num, uint32_t *den);
#endif
int IMP_Encoder_SetChnFrmRate(int channel, const IMPEncoderFrmRate *rate)
{
    P2EncoderChannel *ch;

#if defined(PLATFORM_T41)
    if (rate && (!rate->frmRateNum || !rate->frmRateDen))
        return P2_T41_ERR_PARAM;
    {
        int err = p2_t41_chn_check(channel);

        if (err)
            return err;
        p2_t41_rb_hold(channel);
    }
#endif
    if (!p2_valid_channel(channel) || !rate || !rate->frmRateNum ||
        !rate->frmRateDen)
        return -1;
    ch = &p2_channels[channel];
    pthread_mutex_lock(&ch->lock);
    if (!ch->created) {
        pthread_mutex_unlock(&ch->lock);
        return -1;
    }
#if defined(PLATFORM_T41) || defined(PLATFORM_T40)
    /* vendor glue: a new output rate goes through SetFrameRate and
     * SetGopParam before the next picture, then RestartGop (#485) */
    if ((uint64_t)rate->frmRateNum * ch->attr.rcAttr.outFrmRate.frmRateDen !=
        (uint64_t)ch->attr.rcAttr.outFrmRate.frmRateNum * rate->frmRateDen)
        __atomic_store_n(&ch->gop_restart, 1, __ATOMIC_RELEASE);
#endif
#if defined(PLATFORM_T31)
    const IMPEncoderFrmRate t31_old_rate = ch->attr.rcAttr.outFrmRate;
#endif
    ch->attr.rcAttr.outFrmRate = *rate;
#if defined(PLATFORM_T23)
    p2_t23_enc_rates[channel].valid = 0;    /* #986: derived again */
#endif
    ch->next_frame_due_us = 0;
    ch->output_timestamp_us = 0;
#if defined(P2_T2X_ENC_RATE)
    {
        /* #1001: the vendor SetChnFrmRate only stores the output rate; the
         * channel thread codes at min(sensor, output).  Hand the codec that
         * rate here too, so no picture runs at the configured rate (and the
         * glue does not rescale the GOP twice). */
        IMPEncoderFrmRate eff;

        if (!p2_t2x_enc_rate_eff(ch, rate->frmRateNum, rate->frmRateDen,
                                 &eff))
            eff = *rate;
        if (AL_Codec_Encode_SetFrameRate(ch->codec, (void *)&eff) != 0) {
            pthread_mutex_unlock(&ch->lock);
            return -1;
        }
    }
#else
    if (AL_Codec_Encode_SetFrameRate(ch->codec, (void *)rate) != 0) {
        pthread_mutex_unlock(&ch->lock);
        return -1;
    }
#endif
#if defined(PLATFORM_T31)
    {
        /* vendor T31 1.1.6 glue (#868): a new rate rescales the stored GOP
         * length in float seconds and re-runs SetGopParam */
        const IMPEncoderFrmRate old = t31_old_rate;
        uint32_t on, od, nn, nd;

        p2_t31_gop_rate(old, ch->t31_rate_reduced, &on, &od);
        p2_t31_gop_rate(*rate, 1, &nn, &nd);
        ch->t31_rate_reduced = 1;
        if ((uint64_t)rate->frmRateNum * old.frmRateDen !=
            (uint64_t)old.frmRateNum * rate->frmRateDen &&
            ch->attr.gopAttr.uGopLength) {
            IMPEncoderGopAttr eff = ch->attr.gopAttr;

            eff.uGopLength = (uint16_t)t31_vendor_rate_gop(
                eff.uGopLength, on, od, nn, nd);
            ch->attr.gopAttr = eff;
            eff.gopLength = (uint16_t)t31_vendor_idr_distance(
                eff.uGopLength, eff.uMaxSameSenceCnt, nn, nd);
            (void)AL_Codec_Encode_SetGopParam(ch->codec, &eff);
        }
    }
#endif
#if defined(PLATFORM_T23)
    /* reach the running Helix encoder (OEM: i264e frame-rate param) */
    if (openimp_t23_enc_push_fps(ch->codec, ch->codec_type, rate) != 0) {
        pthread_mutex_unlock(&ch->lock);
        return -1;
    }
#endif
    pthread_mutex_unlock(&ch->lock);
    return 0;
}

int IMP_Encoder_GetChnFrmRate(int channel, IMPEncoderFrmRate *rate)
{
#if defined(PLATFORM_T41)
    {
        int err = p2_t41_chn_check(channel);

        if (err)
            return err;
    }
#endif
#if defined(PLATFORM_T21)
    /* T20 3.12.0 / T21 1.0.33: i264e parameter 5, the rate the encoder runs
     * with, reduced (#367).  T21: an idle channel answers 0 and leaves *rate
     * alone, T20: -1 */
    if (!p2_valid_channel(channel) || !rate)
        return -1;
    if (!p2_channels[channel].created)
#if defined(PLATFORM_T20)
        return -1;
#else
        return 0;
#endif
    {
        uint32_t n = 0, d = 0;
        int ret = -1;

        pthread_mutex_lock(&p2_channels[channel].lock);
        if (AL_Codec_Encode_GetRunningRate(p2_channels[channel].codec, &n,
                                           &d) == 0) {
            rate->frmRateNum = n;
            rate->frmRateDen = d;
            ret = 0;
        } else {
            *rate = p2_channels[channel].attr.rcAttr.outFrmRate;
            ret = 0;
        }
        pthread_mutex_unlock(&p2_channels[channel].lock);
        return ret;
    }
#endif
    if (!p2_valid_channel(channel) || !rate || !p2_channels[channel].created)
        return -1;
    *rate = p2_channels[channel].attr.rcAttr.outFrmRate;
#if defined(PLATFORM_T30) && !defined(PLATFORM_T23)
    {
        /* T30 1.0.5 IMP_Encoder_GetChnFrmRate (0xb1cc8): i264e / i265e
         * parameter 5, the rate the encoder runs with, which is
         * min(sensor, output) (#1001) */
        uint32_t n = 0, d = 0;

        pthread_mutex_lock(&p2_channels[channel].lock);
        if (p2_channels[channel].codec_type != IMP_ENC_TYPE_JPEG &&
            AL_Codec_Encode_GetRunningRate(p2_channels[channel].codec, &n,
                                           &d) == 0 && n && d) {
            rate->frmRateNum = n;
            rate->frmRateDen = d;
        }
        pthread_mutex_unlock(&p2_channels[channel].lock);
    }
#endif
#if defined(PLATFORM_T41)
    if (p2_channels[channel].rb_hold)
        *rate = p2_channels[channel].rb_rc.outFrmRate;
#endif
    return 0;
}

int IMP_Encoder_GetChnAttrRcMode(int channel, IMPEncoderAttrRcMode *mode)
{
#if defined(PLATFORM_T41)
    {
        int err = p2_t41_chn_check(channel);

        if (err)
            return err;
        if (!mode)
            return -1;
        /* a JPEG channel: the vendor returns 0 and leaves *mode alone */
        if (p2_channels[channel].codec_type == IMP_ENC_TYPE_JPEG)
            return 0;
    }
#endif
    if (!p2_valid_channel(channel) || !mode || !p2_channels[channel].created)
        return -1;
    *mode = p2_channels[channel].attr.rcAttr.attrRcMode;
#if defined(PLATFORM_T41) || defined(PLATFORM_T40)
    if (p2_channels[channel].rb_hold)
        *mode = p2_channels[channel].rb_rc.attrRcMode;
#endif
#if defined(PLATFORM_T21) || defined(PLATFORM_T23)
    /* the OEM reads back the clamped live values (p2_rc_readback.h) */
    p2_t21_rc_effective(mode, p2_channels[channel].rc_runtime);
#endif
    return 0;
}

#if defined(PLATFORM_T31) || (defined(PLATFORM_T40) && !defined(PLATFORM_T41))
/* uMaxPictureSize of a running channel (ch->lock held).  #604: vendor T31
 * 1.1.6 IMP_Encoder_SetChnAttrRcMode calls channel_encoder_set_rc_param
 * (0x7e430, at 0x87704 of the 5.4.0 library): the new uMaxPictureSize * 1000
 * becomes the EP3 base (CBR / VBR / capped modes; no CreateChn resolution
 * floor at run time); the next picture rebuilds the tables (codec
 * ep3_dirty).  T40 1.3.1 the same (0x6c1a8 -> 0x6436c), as at CreateChn
 * (#556, #677). */
static void p2_push_max_picture(P2EncoderChannel *ch,
                                const IMPEncoderAttrRcMode *mode)
{
    uint32_t kbit;

    if (mode->rcMode == IMP_ENC_RC_MODE_CBR)
        kbit = mode->attrCbr.uMaxPictureSize;
    else if (mode->rcMode == IMP_ENC_RC_MODE_VBR ||
             mode->rcMode == IMP_ENC_RC_MODE_CAPPED_VBR ||
             mode->rcMode == IMP_ENC_RC_MODE_CAPPED_QUALITY)
        kbit = mode->attrVbr.uMaxPictureSize;
    else
        return;
    if (kbit > 0xffffffffu / 1000u)
        return;
#if defined(PLATFORM_T31)
    AL_Codec_Encode_SetMaxPictureSizeT31(ch->codec, kbit * 1000u);
#else
    if (mode->rcMode == IMP_ENC_RC_MODE_CBR || p2_t40_vbr_maxpic_enabled())
        AL_Codec_Encode_SetMaxPictureSizeT40(ch->codec, kbit * 1000u);
#endif
}
#endif

int IMP_Encoder_SetChnAttrRcMode(int channel, IMPEncoderAttrRcMode *mode)
{
    P2EncoderChannel *ch;
    IMPEncoderRcAttr codec_rc;
    IMPEncoderAttrRcMode old_mode;
#if !defined(PLATFORM_T23) && !defined(PLATFORM_T30)
    uint32_t target_kbps = 0;
    uint32_t maximum_kbps = 0;
#endif

#if defined(PLATFORM_T41)
    {
        int err = p2_t41_chn_check(channel);

        if (err)
            return err;
        p2_t41_rb_hold(channel);
        if (!mode)
            return -1;
        /* vendor T41 1.2.6: at run time the call is SetChnBitRate (if the
         * target/max changed) plus SetChnQpBounds (if the window changed);
         * initial QP, IPDelta, PBDelta, eRcOptions, MaxPictureSize, PSNR and
         * a mode change are ignored and not read back (tools/rctest) */
        {
            const IMPEncoderAttrRcMode *cur =
                &p2_channels[channel].attr.rcAttr.attrRcMode;
            uint32_t t = 0, m = 0;
            int mn = 0, mx = 0, c_mn = 0, c_mx = 0;
            uint32_t c_t = 0, c_m = 0;
            int have_rate = 1;

            if (mode->rcMode == IMP_ENC_RC_MODE_CBR) {
                t = m = mode->attrCbr.uTargetBitRate;
                mn = mode->attrCbr.iMinQP; mx = mode->attrCbr.iMaxQP;
            } else if (mode->rcMode == IMP_ENC_RC_MODE_FIXQP) {
                return 0;
            } else {
                t = mode->attrVbr.uTargetBitRate;
                m = mode->attrVbr.uMaxBitRate;
                mn = mode->attrVbr.iMinQP; mx = mode->attrVbr.iMaxQP;
            }
            if (cur->rcMode == IMP_ENC_RC_MODE_CBR) {
                c_t = c_m = cur->attrCbr.uTargetBitRate;
                c_mn = cur->attrCbr.iMinQP; c_mx = cur->attrCbr.iMaxQP;
            } else if (cur->rcMode != IMP_ENC_RC_MODE_FIXQP) {
                c_t = cur->attrVbr.uTargetBitRate;
                c_m = cur->attrVbr.uMaxBitRate;
                c_mn = cur->attrVbr.iMinQP; c_mx = cur->attrVbr.iMaxQP;
            } else {
                have_rate = 0;
            }
            if (have_rate) {
                if (t != c_t || m != c_m)
                    (void)IMP_Encoder_SetChnBitRate(channel,
                        (int)(t * 1000u), (int)(m * 1000u));
                if (mn != c_mn || mx != c_mx)
                    (void)IMP_Encoder_SetChnQpBounds(channel, mn, mx);
            }
            return 0;
        }
    }
#endif
    if (!p2_valid_channel(channel) || !mode)
        return -1;
    ch = &p2_channels[channel];
    pthread_mutex_lock(&ch->lock);
    if (!ch->created) {
        pthread_mutex_unlock(&ch->lock);
        return -1;
    }

    /* #2358 (review E1b-46): a refused mode or codec leaves the stored
     * attribute as it was; T40 1.3.1 0x6b40 copies it only after
     * SetRcParam succeeded (memcpy 0x6d58) */
    old_mode = ch->attr.rcAttr.attrRcMode;
    ch->attr.rcAttr.attrRcMode = *mode;
    codec_rc = ch->attr.rcAttr;
#if defined(PLATFORM_T23) || defined(PLATFORM_T30)
    if (codec_rc.attrRcMode.rcMode < IMP_ENC_RC_MODE_FIXQP ||
        codec_rc.attrRcMode.rcMode >= IMP_ENC_RC_MODE_INV) {
        ch->attr.rcAttr.attrRcMode = old_mode;
        pthread_mutex_unlock(&ch->lock);
        return -1;
    }
#else
    switch (codec_rc.attrRcMode.rcMode) {
    case IMP_ENC_RC_MODE_CBR:
        target_kbps = codec_rc.attrRcMode.attrCbr.uTargetBitRate;
        codec_rc.attrRcMode.attrCbr.uTargetBitRate =
            target_kbps > UINT32_MAX / 1000u ? UINT32_MAX :
            target_kbps * 1000u;
        break;
    case IMP_ENC_RC_MODE_VBR:
        target_kbps = codec_rc.attrRcMode.attrVbr.uTargetBitRate;
        maximum_kbps = codec_rc.attrRcMode.attrVbr.uMaxBitRate;
        codec_rc.attrRcMode.attrVbr.uTargetBitRate =
            target_kbps > UINT32_MAX / 1000u ? UINT32_MAX :
            target_kbps * 1000u;
        codec_rc.attrRcMode.attrVbr.uMaxBitRate =
            maximum_kbps > UINT32_MAX / 1000u ? UINT32_MAX :
            maximum_kbps * 1000u;
        break;
    case IMP_ENC_RC_MODE_CAPPED_VBR:
        target_kbps = codec_rc.attrRcMode.attrCappedVbr.uTargetBitRate;
        maximum_kbps = codec_rc.attrRcMode.attrCappedVbr.uMaxBitRate;
        codec_rc.attrRcMode.attrCappedVbr.uTargetBitRate =
            target_kbps > UINT32_MAX / 1000u ? UINT32_MAX :
            target_kbps * 1000u;
        codec_rc.attrRcMode.attrCappedVbr.uMaxBitRate =
            maximum_kbps > UINT32_MAX / 1000u ? UINT32_MAX :
            maximum_kbps * 1000u;
        break;
    case IMP_ENC_RC_MODE_CAPPED_QUALITY:
        target_kbps = codec_rc.attrRcMode.attrCappedQuality.uTargetBitRate;
        maximum_kbps = codec_rc.attrRcMode.attrCappedQuality.uMaxBitRate;
        codec_rc.attrRcMode.attrCappedQuality.uTargetBitRate =
            target_kbps > UINT32_MAX / 1000u ? UINT32_MAX :
            target_kbps * 1000u;
        codec_rc.attrRcMode.attrCappedQuality.uMaxBitRate =
            maximum_kbps > UINT32_MAX / 1000u ? UINT32_MAX :
            maximum_kbps * 1000u;
        break;
    case IMP_ENC_RC_MODE_FIXQP:
        break;
    default:
        ch->attr.rcAttr.attrRcMode = old_mode;
        pthread_mutex_unlock(&ch->lock);
        return -1;
    }
#endif

#if defined(PLATFORM_T31) || defined(PLATFORM_T40) || defined(PLATFORM_T41)
    p2_normalise_rc_qps(&codec_rc);
#endif
    if (AL_Codec_Encode_SetRcParam(ch->codec, &codec_rc) != 0) {
        ch->attr.rcAttr.attrRcMode = old_mode;
        pthread_mutex_unlock(&ch->lock);
        return -1;
    }
#if defined(PLATFORM_T31) || (defined(PLATFORM_T40) && !defined(PLATFORM_T41))
    p2_push_max_picture(ch, mode);
#endif
#if defined(PLATFORM_T31) || defined(PLATFORM_T40) || defined(PLATFORM_T41)
    (void)AL_Codec_Encode_SetRcQualityCap(ch->codec, (int)mode->rcMode,
                                          mode->attrCappedVbr.uMaxPSNR);
#endif
#if defined(PLATFORM_T23)
    if (openimp_t23_enc_push_rc(ch->codec, ch->codec_type,
                                &ch->attr.rcAttr.attrRcMode) != 0) {
        pthread_mutex_unlock(&ch->lock);
        return -1;
    }
#endif
#if defined(PLATFORM_T23) || defined(PLATFORM_T30)
    ch->rc_runtime = 1;
#endif
    pthread_mutex_unlock(&ch->lock);
    return 0;
}

static int p2_locked_SetChnBitRate(int channel, int bitrate, int max_bitrate)
{
    IMPEncoderAttrRcMode *mode;
    uint32_t target;
    uint32_t maximum;

#if defined(PLATFORM_T41)
    {
        int err = p2_t41_chn_check(channel);

        if (err)
            return err;
        p2_t41_rb_hold(channel);
        /* vendor: no argument check at the call; the pending value is
         * applied by the encoder only when both are non-zero and the mode
         * is not FIXQP (a CBR channel takes the target as its maximum
         * too).  Nothing to do then, and 0 is returned. */
        if (bitrate <= 0 || (max_bitrate <= 0 &&
            p2_channels[channel].attr.rcAttr.attrRcMode.rcMode !=
                IMP_ENC_RC_MODE_CBR) ||
            p2_channels[channel].attr.rcAttr.attrRcMode.rcMode ==
                IMP_ENC_RC_MODE_FIXQP) {
            IMP_LOG_LIMITED(LOG_ERR, "Encoder",
                            "SetChnBitRate(%d, %d, %d): ignored (as the "
                            "vendor library)", channel, bitrate, max_bitrate);
            return 0;
        }
        if (p2_channels[channel].attr.rcAttr.attrRcMode.rcMode ==
            IMP_ENC_RC_MODE_CBR)
            max_bitrate = bitrate;
    }
#endif
    if (!p2_valid_channel(channel) || bitrate <= 0 ||
        !p2_channels[channel].created)
        return -1;
    target = (uint32_t)bitrate / 1000U;
    maximum = max_bitrate > 0 ? (uint32_t)max_bitrate / 1000U : target;
    if (!target)
        target = 1;
    if (!maximum)
        maximum = target;
    mode = &p2_channels[channel].attr.rcAttr.attrRcMode;
#if defined(PLATFORM_T23) || defined(PLATFORM_T30)
    switch (mode->rcMode) {
    case IMP_ENC_RC_MODE_CBR:
        if (p2_channels[channel].codec_type == IMP_ENC_TYPE_HEVC)
            mode->attrH265Cbr.outBitRate = target;
        else
            mode->attrH264Cbr.outBitRate = target;
        break;
    case IMP_ENC_RC_MODE_VBR:
    case IMP_ENC_RC_MODE_SMART:
        if (p2_channels[channel].codec_type == IMP_ENC_TYPE_HEVC)
            mode->attrH265Vbr.maxBitRate = maximum;
        else
            mode->attrH264Vbr.maxBitRate = maximum;
        break;
    default:
        return -1;
    }
#else
    switch (mode->rcMode) {
    case IMP_ENC_RC_MODE_CBR:
        mode->attrCbr.uTargetBitRate = target;
        break;
    case IMP_ENC_RC_MODE_VBR:
        mode->attrVbr.uTargetBitRate = target;
        mode->attrVbr.uMaxBitRate = maximum;
        break;
    case IMP_ENC_RC_MODE_CAPPED_VBR:
        mode->attrCappedVbr.uTargetBitRate = target;
        mode->attrCappedVbr.uMaxBitRate = maximum;
        break;
    case IMP_ENC_RC_MODE_CAPPED_QUALITY:
        mode->attrCappedQuality.uTargetBitRate = target;
        mode->attrCappedQuality.uMaxBitRate = maximum;
        break;
    default:
        return -1;
    }
#endif
    if (AL_Codec_Encode_SetBitRate(p2_channels[channel].codec,
                                   (int)(target * 1000u),
                                   (int)(maximum * 1000u)) != 0)
        return -1;
#if defined(PLATFORM_T23)
    return openimp_t23_enc_push_rc(p2_channels[channel].codec,
                                   p2_channels[channel].codec_type, mode);
#else
    return 0;
#endif
}

int IMP_Encoder_SetChnBitRate(int channel, int bitrate, int max_bitrate)
{
    int locked = p2_setter_lock(channel);
    int ret = p2_locked_SetChnBitRate(channel, bitrate, max_bitrate);

    p2_setter_unlock(channel, locked);
    return ret;
}

int IMP_Encoder_GetChnGopAttr(int channel, IMPEncoderGopAttr *gop)
{
#if defined(PLATFORM_T41)
    {
        int err = p2_t41_chn_check(channel);

        if (err)
            return err;
        if (!gop)
            return -1;
        *gop = p2_channels[channel].attr.gopAttr;
        if (p2_channels[channel].rb_hold)
            *gop = p2_channels[channel].rb_gop;
        /* vendor read-back: the IDR distance, stored by the glue (#475) */
        return 0;
    }
#endif
    if (!p2_valid_channel(channel) || !gop || !p2_channels[channel].created)
        return -1;
#if defined(PLATFORM_T23) || defined(PLATFORM_T30)
    memset(gop, 0, sizeof(*gop));
    gop->gopLength = p2_channels[channel].attr.rcAttr.maxGop;
#else
    *gop = p2_channels[channel].attr.gopAttr;
#endif
#if defined(PLATFORM_T40)
    if (p2_channels[channel].rb_hold)
        *gop = p2_channels[channel].rb_gop;
#endif
    return 0;
}

#if defined(PLATFORM_T31)
/* #2358 (review E1b-47): vendor 1.1.6 on_encoder_group_data_update stores a
 * new output rate through c_reduce_fraction (0x12dc) at channel +232 / +236
 * (0x1320, 0x1328); the GOP float math (0xa4c-0xb24, 0x132c ff.) uses that
 * reduced pair.  Before the first SetChnFrmRate the CreateChn pair is used
 * as stored. */
static void p2_t31_gop_rate(IMPEncoderFrmRate rate, int reduce,
                            uint32_t *num, uint32_t *den)
{
    uint32_t a = rate.frmRateNum, b = rate.frmRateDen;

    if (reduce && a && b) {
        uint32_t x = a, y = b;

        while (y) {
            uint32_t t = x % y;

            x = y;
            y = t;
        }
        a /= x;
        b /= x;
    }
    *num = a;
    *den = b;
}
#endif

#if defined(PLATFORM_T31)
/* #804: apply a pending GOP as the vendor T31 1.1.6 encoder-thread glue
 * (0x7efc8..0x7f0ec, t31_vendor_hwrc.h): the length in effect, then the
 * IDR distance through SetGopParam / ValidateGopParam (0x7ad0c, 0x77e30) */
static int p2_t31_apply_gop(P2EncoderChannel *ch, IMPEncoderGopAttr *eff,
                            int changed)
{
    uint32_t num, den;

    p2_t31_gop_rate(ch->attr.rcAttr.outFrmRate, ch->t31_rate_reduced,
                    &num, &den);
    eff->uGopLength = (uint16_t)t31_vendor_set_gop(eff->uGopLength, changed,
                                                   num, den);
    ch->attr.gopAttr = *eff;
    eff->gopLength = (uint16_t)t31_vendor_idr_distance(
        eff->uGopLength, eff->uMaxSameSenceCnt, num, den);
    return AL_Codec_Encode_SetGopParam(ch->codec, eff);
}
#endif

static int p2_locked_SetChnGopAttr(int channel, IMPEncoderGopAttr *gop)
{
#if defined(PLATFORM_T41)
    {
        int err = p2_t41_chn_check(channel);
        IMPEncoderGopAttr eff;
        uint32_t length;

        if (err)
            return err;
        p2_t41_rb_hold(channel);
        if (!gop)
            return -1;
        /* #2383: vendor stores it and returns 0; the glue's SetGopParam
         * (imp_encoder.c.o 0x1e70, lib_codec.c.o 0x2a80-0x2aa8) refuses an
         * unknown mode, so nothing is applied and GetChnGopAttr keeps the
         * GOP in effect (channel +256, copied only on success 0x1f48) */
        if (!p2_t4x_gop_mode_ok(gop->uGopCtrlMode)) {
            IMP_LOG_LIMITED(LOG_ERR, "Encoder", "SetChnGopAttr(%d): GOP "
                            "control mode 0x%x refused, GOP unchanged (as "
                            "the vendor library)", channel,
                            (unsigned int)gop->uGopCtrlMode);
            return 0;
        }
        /* vendor: stored without a check, the encoder applies length and
         * same-scene count (IDR every length * count pictures) */
        if (!gop->uGopLength) {
            p2_channels[channel].attr.gopAttr = *gop;
            return 0;
        }
        p2_t4x_gop_restart_if(&p2_channels[channel], gop->uGopLength,
                              gop->uMaxSameSenceCnt);
        /* T41 glue (#475): the GOP in effect is the IDR distance */
        eff = *gop;
        eff.gopLength = (uint16_t)p2_t41_set_distance(
            &p2_channels[channel], gop->uGopLength, gop->uMaxSameSenceCnt,
            &length);
        p2_channels[channel].attr.gopAttr = *gop;
        p2_channels[channel].attr.gopAttr.uGopLength = (uint16_t)length;
        return AL_Codec_Encode_SetGopParam(p2_channels[channel].codec, &eff) ?
            -1 : 0;
    }
#endif
    if (!p2_valid_channel(channel) || !gop || !p2_channels[channel].created)
        return -1;
#if defined(PLATFORM_T31)
    {
        /* vendor T31 1.1.6 (#804): stored as pending; before the next
         * picture the glue takes a new length with one second added unless
         * it is whole seconds, an unchanged one through the float round
         * trip, applies nothing when length and same-scene count are both
         * unchanged, and SetGopParam's ValidateGopParam rounds the IDR
         * distance up to whole seconds (t31_vendor_set_gop) */
        P2EncoderChannel *ch = &p2_channels[channel];
        IMPEncoderGopAttr eff = *gop;
        int changed = eff.uGopLength != ch->attr.gopAttr.uGopLength;

        if (!eff.uGopLength)
            return 0;
        if (!changed &&
            eff.uMaxSameSenceCnt == ch->attr.gopAttr.uMaxSameSenceCnt)
            return 0;
        return p2_t31_apply_gop(ch, &eff, changed);
    }
#endif
#if defined(PLATFORM_T40)
    {
        /* vendor T40 1.3.1: stored as pending (channel +0x13c); before the
         * next picture the glue takes a new length in whole seconds rounded
         * up, an unchanged one as it runs, and the encoder codes an IDR
         * every length * same-scene pictures (t40_vendor_cmd.h, #455) */
        P2EncoderChannel *ch = &p2_channels[channel];
        IMPEncoderGopAttr eff = *gop;
        uint32_t num = ch->attr.rcAttr.outFrmRate.frmRateNum;
        uint32_t den = ch->attr.rcAttr.outFrmRate.frmRateDen;

        p2_t41_rb_hold(channel);
        /* #2383: the glue's SetGopParam (imp_encoder.c.o 0x1214, lib_codec
         * 0x2680-0x2688) refuses an unknown mode: return 0, keep the GOP */
        if (!p2_t4x_gop_mode_ok(eff.uGopCtrlMode)) {
            IMP_LOG_LIMITED(LOG_ERR, "Encoder", "SetChnGopAttr(%d): GOP "
                            "control mode 0x%x refused, GOP unchanged (as "
                            "the vendor library)", channel,
                            (unsigned int)eff.uGopCtrlMode);
            return 0;
        }
        p2_t4x_gop_restart_if(ch, eff.uGopLength, eff.uMaxSameSenceCnt);
        if (eff.uGopLength &&
            eff.uGopLength != ch->attr.gopAttr.uGopLength)
            eff.uGopLength = (uint16_t)t40_vendor_set_gop(eff.uGopLength,
                                                          num, den);
        ch->attr.gopAttr = eff;
        eff.gopLength = (uint16_t)t40_vendor_idr_distance(
            eff.uGopLength, eff.uMaxSameSenceCnt, num, den);
        return AL_Codec_Encode_SetGopParam(ch->codec, &eff);
    }
#endif
#if defined(PLATFORM_T23) || defined(PLATFORM_T30)
    p2_channels[channel].attr.rcAttr.maxGop = gop->gopLength;
#else
    p2_channels[channel].attr.gopAttr = *gop;
#endif
#if defined(PLATFORM_T23)
    if (AL_Codec_Encode_SetGopParam(p2_channels[channel].codec, gop) != 0)
        return -1;
    return openimp_t23_enc_push_gop(p2_channels[channel].codec,
                                    p2_channels[channel].codec_type,
                                    (int)gop->gopLength);
#else
    return AL_Codec_Encode_SetGopParam(p2_channels[channel].codec, gop);
#endif
}

int IMP_Encoder_SetChnGopAttr(int channel, IMPEncoderGopAttr *gop)
{
    int locked = p2_setter_lock(channel);
    int ret = p2_locked_SetChnGopAttr(channel, gop);

    p2_setter_unlock(channel, locked);
    return ret;
}

static int p2_locked_SetChnGopLength(int channel, int length)
{
#if defined(PLATFORM_T41)
    {
        int err = p2_t41_chn_check(channel);
        IMPEncoderGopAttr eff;
        uint32_t readback;

        if (err)
            return err;
        p2_t41_rb_hold(channel);
        if (length <= 0)
            return 0;   /* vendor: stored, never applied */
        eff = p2_channels[channel].attr.gopAttr;
        p2_t4x_gop_restart_if(&p2_channels[channel], (uint32_t)length,
                              eff.uMaxSameSenceCnt);
        eff.gopLength = (uint16_t)p2_t41_set_distance(
            &p2_channels[channel], (uint32_t)length, eff.uMaxSameSenceCnt,
            &readback);
        /* gopLength is the same field as uGopLength: the codec gets the IDR
         * distance, the attribute the length (T41 glue, #475, #2422) */
        p2_channels[channel].attr.gopAttr = eff;
        p2_channels[channel].attr.gopAttr.uGopLength = (uint16_t)readback;
        return AL_Codec_Encode_SetGopParam(p2_channels[channel].codec, &eff) ?
            -1 : 0;
    }
#endif
#if defined(PLATFORM_T31)
    /* vendor T31 1.1.6 (0x88810): any length is stored, no check; a length
     * of 0 or less is never applied here */
    if (p2_valid_channel(channel) && length <= 0 &&
        p2_channels[channel].created)
        return 0;
#endif
    if (!p2_valid_channel(channel) || length <= 0 ||
        !p2_channels[channel].created)
        return -1;
#if defined(PLATFORM_T31)
    {
        /* #804: the encoder-thread glue as in SetChnGopAttr */
        P2EncoderChannel *ch = &p2_channels[channel];
        IMPEncoderGopAttr eff = ch->attr.gopAttr;
        int changed = (uint32_t)length != ch->attr.gopAttr.uGopLength;

        if (!changed)
            return 0;
        eff.uGopLength = (uint16_t)length;
        return p2_t31_apply_gop(ch, &eff, changed);
    }
#endif
#if defined(PLATFORM_T40)
    {
        /* vendor T40 1.3.1: stored as pending (channel +0x140); before the
         * next picture the glue rounds it up to whole seconds of the rate
         * and the encoder codes an IDR every length * same-scene pictures
         * (t40_vendor_cmd.h, #455) */
        P2EncoderChannel *ch = &p2_channels[channel];
        IMPEncoderGopAttr eff;
        uint32_t num = ch->attr.rcAttr.outFrmRate.frmRateNum;
        uint32_t den = ch->attr.rcAttr.outFrmRate.frmRateDen;

        p2_t41_rb_hold(channel);
        p2_t4x_gop_restart_if(ch, (uint32_t)length,
                              ch->attr.gopAttr.uMaxSameSenceCnt);
        ch->attr.gopAttr.uGopLength =
            (uint16_t)t40_vendor_set_gop((uint32_t)length, num, den);
        eff = ch->attr.gopAttr;
        eff.gopLength = (uint16_t)t40_vendor_idr_distance(
            eff.uGopLength, eff.uMaxSameSenceCnt, num, den);
        return AL_Codec_Encode_SetGopParam(ch->codec, &eff);
    }
#endif
#if defined(PLATFORM_T23) || defined(PLATFORM_T30)
    p2_channels[channel].attr.rcAttr.maxGop = (uint32_t)length;
#if defined(PLATFORM_T23)
    p2_t23_enc_rates[channel].valid = 0;    /* #986: derived again */
#endif
#else
    p2_channels[channel].attr.gopAttr.uGopLength = (uint16_t)length;
#endif
#if defined(PLATFORM_T23)
    if (AL_Codec_Encode_SetGopLength(p2_channels[channel].codec, length) != 0)
        return -1;
    return openimp_t23_enc_push_gop(p2_channels[channel].codec,
                                    p2_channels[channel].codec_type, length);
#else
    return AL_Codec_Encode_SetGopLength(p2_channels[channel].codec, length);
#endif
}

int IMP_Encoder_SetChnGopLength(int channel, int length)
{
    int locked = p2_setter_lock(channel);
    int ret = p2_locked_SetChnGopLength(channel, length);

    p2_setter_unlock(channel, locked);
    return ret;
}

#if defined(PLATFORM_T23) || defined(PLATFORM_T30)
int IMP_Encoder_SetGOPSize(int channel, const IMPEncoderGOPSizeCfg *gop)
{
    if (!gop || gop->gopsize <= 0)
        return -1;
    return IMP_Encoder_SetChnGopLength(channel, gop->gopsize);
}
#endif

static void p2_set_qp_bounds(IMPEncoderAttrRcMode *mode, int minimum,
                             int maximum)
{
#if defined(PLATFORM_T23) || defined(PLATFORM_T30)
    if (mode->rcMode == IMP_ENC_RC_MODE_CBR) {
        mode->attrH264Cbr.minQp = (uint32_t)minimum;
        mode->attrH264Cbr.maxQp = (uint32_t)maximum;
    } else if (mode->rcMode == IMP_ENC_RC_MODE_VBR ||
               mode->rcMode == IMP_ENC_RC_MODE_SMART) {
        mode->attrH264Vbr.minQp = (uint32_t)minimum;
        mode->attrH264Vbr.maxQp = (uint32_t)maximum;
    }
#else
    if (mode->rcMode == IMP_ENC_RC_MODE_CBR) {
        mode->attrCbr.iMinQP = (int16_t)minimum;
        mode->attrCbr.iMaxQP = (int16_t)maximum;
    } else if (mode->rcMode == IMP_ENC_RC_MODE_VBR) {
        mode->attrVbr.iMinQP = (int16_t)minimum;
        mode->attrVbr.iMaxQP = (int16_t)maximum;
    } else if (mode->rcMode == IMP_ENC_RC_MODE_CAPPED_VBR) {
        mode->attrCappedVbr.iMinQP = (int16_t)minimum;
        mode->attrCappedVbr.iMaxQP = (int16_t)maximum;
    } else if (mode->rcMode == IMP_ENC_RC_MODE_CAPPED_QUALITY) {
        mode->attrCappedQuality.iMinQP = (int16_t)minimum;
        mode->attrCappedQuality.iMaxQP = (int16_t)maximum;
    }
#endif
}

static int p2_locked_SetChnQpBounds(int channel, int minimum, int maximum)
{
#if defined(PLATFORM_T41)
    {
        int err = p2_t41_chn_check(channel);

        if (err)
            return err;
        p2_t41_rb_hold(channel);
        /* vendor: no range check at the call; the encoder applies the
         * window only if both are > 0, after the AL clamp */
        if (minimum <= 0 || maximum <= 0) {
            IMP_LOG_LIMITED(LOG_ERR, "Encoder",
                            "SetChnQpBounds(%d, %d, %d): ignored (range "
                            "1..51, as the vendor library)", channel,
                            minimum, maximum);
            return 0;
        }
        p2_t41_clamp_bounds(&minimum, &maximum);
    }
#endif
    if (!p2_valid_channel(channel) || minimum < 0 || maximum > 51 ||
        minimum > maximum || !p2_channels[channel].created)
        return -1;
#if defined(PLATFORM_T40)
    /* vendor T40 1.3.1: stored as pending (channel +0x15c/+0x15e), applied
     * before the next picture; GetChnAttrRcMode reads the new window only
     * from then on (#456: read before any picture, vendor 15/48 of
     * SetDefaultParam, OpenIMP read 20/45) */
    p2_t41_rb_hold(channel);
#endif
    p2_set_qp_bounds(&p2_channels[channel].attr.rcAttr.attrRcMode,
                     minimum, maximum);
#if defined(PLATFORM_T23)
    if (AL_Codec_Encode_SetQpBounds(p2_channels[channel].codec,
                                    minimum, maximum) != 0)
        return -1;
    return openimp_t23_enc_push_rc(p2_channels[channel].codec,
                                   p2_channels[channel].codec_type,
                                   &p2_channels[channel].attr.rcAttr.attrRcMode);
#else
    return AL_Codec_Encode_SetQpBounds(p2_channels[channel].codec,
                                       minimum, maximum);
#endif
}

int IMP_Encoder_SetChnQpBounds(int channel, int minimum, int maximum)
{
    int locked = p2_setter_lock(channel);
    int ret = p2_locked_SetChnQpBounds(channel, minimum, maximum);

    p2_setter_unlock(channel, locked);
    return ret;
}

static int p2_locked_SetChnQpBoundsPerFrame(int channel, int minimum_i, int maximum_i, int minimum_p, int maximum_p)
{
    int minimum;
    int maximum;

#if defined(PLATFORM_T41)
    {
        int err = p2_t41_chn_check(channel);
        int ret;

        if (err)
            return err;
        p2_t41_rb_hold(channel);
        if (minimum_i <= 0 || maximum_i <= 0 || minimum_p <= 0 ||
            maximum_p <= 0)
            return 0;   /* vendor: applied only when all four are > 0 */
        p2_t41_clamp_bounds(&minimum_i, &maximum_i);
        p2_t41_clamp_bounds(&minimum_p, &maximum_p);
        (void)minimum;
        (void)maximum;
        if (!p2_channels[channel].created)
            return -1;
        /* vendor: a window per picture type (P controller in the P
         * window, the I picture clamped into the I window) */
        ret = AL_Codec_Encode_SetQpBoundsPerFrame(
            p2_channels[channel].codec, minimum_i, maximum_i, minimum_p,
            maximum_p);
        /* vendor read-back: the I window */
        if (ret == 0)
            p2_set_qp_bounds(&p2_channels[channel].attr.rcAttr.attrRcMode,
                             minimum_i, maximum_i);
        return ret;
    }
#endif
    if (minimum_i < 0 || maximum_i > 51 || minimum_i > maximum_i ||
        minimum_p < 0 || maximum_p > 51 || minimum_p > maximum_p)
        return -1;

    /* The shared backend currently exposes one hardware QP window.  Use the
     * union of the requested I/P windows so neither frame class is clipped.
     */
    minimum = minimum_i < minimum_p ? minimum_i : minimum_p;
    maximum = maximum_i > maximum_p ? maximum_i : maximum_p;
    return p2_locked_SetChnQpBounds(channel, minimum, maximum);
}

int IMP_Encoder_SetChnQpBoundsPerFrame(int channel, int minimum_i,
                                       int maximum_i, int minimum_p,
                                       int maximum_p)
{
    int locked = p2_setter_lock(channel);
    int ret = p2_locked_SetChnQpBoundsPerFrame(channel, minimum_i, maximum_i, minimum_p, maximum_p);

    p2_setter_unlock(channel, locked);
    return ret;
}

static int p2_locked_SetChnMaxPictureSize(int channel, uint32_t maximum_i, uint32_t maximum_p)
{
    IMPEncoderAttrRcMode *mode;
    uint32_t maximum;

#if defined(PLATFORM_T41)
    {
        int err = p2_t41_chn_check(channel);

        if (err)
            return err;
        p2_t41_rb_hold(channel);
        if (!maximum_i || !maximum_p)
            return 0;   /* vendor: applied only when both are non-zero */
        /* vendor: the HW rate control limits I and P pictures to ~95 %
         * of these (measured 200 kbit -> 24 kB I, 40 kbit -> 4.6 kB P) */
        if (!p2_channels[channel].created ||
            AL_Codec_Encode_SetMaxPictureSizeT41(
                p2_channels[channel].codec, maximum_i * 1000u,
                maximum_p * 1000u, 1) != 0)
            return -1;
        /* vendor read-back keeps the I value times 1000 (bits) */
        mode = &p2_channels[channel].attr.rcAttr.attrRcMode;
        if (mode->rcMode == IMP_ENC_RC_MODE_CBR)
            mode->attrCbr.uMaxPictureSize = maximum_i * 1000u;
        else if (mode->rcMode != IMP_ENC_RC_MODE_FIXQP)
            mode->attrVbr.uMaxPictureSize = maximum_i * 1000u;
        return 0;
    }
#endif
    if (!p2_valid_channel(channel) || !p2_channels[channel].created ||
        !maximum_i || !maximum_p)
        return -1;
    mode = &p2_channels[channel].attr.rcAttr.attrRcMode;
    maximum = maximum_i > maximum_p ? maximum_i : maximum_p;
#if defined(PLATFORM_T23)
    /* OEM: one channel frame-loss threshold, kbit -> bytes, shared with
     * IMP_Encoder_Setframelossthd */
    (void)mode;
    (void)maximum;
    return openimp_t23_enc_set_lossthd(channel, maximum_i * 128u);
#elif defined(PLATFORM_T30)
    (void)mode;
    (void)maximum;
#else
    if (mode->rcMode == IMP_ENC_RC_MODE_CBR)
        mode->attrCbr.uMaxPictureSize = maximum;
    else if (mode->rcMode == IMP_ENC_RC_MODE_VBR)
        mode->attrVbr.uMaxPictureSize = maximum;
    else if (mode->rcMode == IMP_ENC_RC_MODE_CAPPED_VBR)
        mode->attrCappedVbr.uMaxPictureSize = maximum;
    else if (mode->rcMode == IMP_ENC_RC_MODE_CAPPED_QUALITY)
        mode->attrCappedQuality.uMaxPictureSize = maximum;
#if defined(PLATFORM_T31) || (defined(PLATFORM_T40) && !defined(PLATFORM_T41))
    /* no vendor call on these SoCs: the running encoder gets the limit as
     * from SetChnAttrRcMode (E1b-17: it was only stored) */
    p2_push_max_picture(&p2_channels[channel], mode);
#endif
#endif
    return 0;
}

int IMP_Encoder_SetChnMaxPictureSize(int channel, uint32_t maximum_i,
                                     uint32_t maximum_p)
{
#if defined(PLATFORM_T23)
    /* only the frame loss threshold, which takes the lock itself */
    return p2_locked_SetChnMaxPictureSize(channel, maximum_i, maximum_p);
#else
    int locked = p2_setter_lock(channel);
    int ret = p2_locked_SetChnMaxPictureSize(channel, maximum_i, maximum_p);

    p2_setter_unlock(channel, locked);
    return ret;
#endif
}

static int p2_locked_SetChnQp(int channel, int qp_value)
{
    IMPEncoderQp qp;

    if (!p2_valid_channel(channel) || qp_value < 0 || qp_value > 51 ||
        !p2_channels[channel].created)
        return -1;
    qp.qp_i = (uint32_t)qp_value;
    qp.qp_p = (uint32_t)qp_value;
    qp.qp_b = (uint32_t)qp_value;
    return AL_Codec_Encode_SetQp(p2_channels[channel].codec, &qp);
}

int IMP_Encoder_SetChnQp(int channel, int qp_value)
{
    int locked = p2_setter_lock(channel);
    int ret = p2_locked_SetChnQp(channel, qp_value);

    p2_setter_unlock(channel, locked);
    return ret;
}

#if defined(PLATFORM_T31) || defined(PLATFORM_T41) || defined(PLATFORM_T40)
/* Vendor T41 1.2.6 IMP_Encoder_SetChnRoiAttr / GetChnRoiAttr (T40 1.3.1: the same
 * windows; on by default, OPENIMP_T40_ROI=0 off, see codec-t40.c): the windows
 * go into the QP table of the encoder (16x16 macroblocks, H.265 32x32 CTBs)
 * from the next picture on (src/t40/codec-t40.c avpu_t41_roi_apply,
 * avpu_t31_roi_apply).  Refused: windows outside the picture, absolute QP on
 * T41. */
extern int AL_Codec_Encode_SetRoiAttr(void *codec, const void *roi_attr);

int IMP_Encoder_SetChnRoiAttr(int channel, IMPEncoderRoiAttr *attr)
{
    P2EncoderChannel *ch;
    int ret;

    /* T41 1.2.6 0xca1c: channel >= 8 0x80040001 (0xca98), not created
     * 0x80040008 (0xcb3c), a bad window 0x80040002 (0xcc28); the NULL and
     * codec-type tests are OpenIMP's (-1) */
    ret = p2_chn_code(channel);
    if (ret)
        return ret;
    if (!attr)
        return -1;
    ch = &p2_channels[channel];
    pthread_mutex_lock(&ch->lock);
    if (ch->codec_type != IMP_ENC_TYPE_AVC &&
        ch->codec_type != IMP_ENC_TYPE_HEVC) {      /* #2601, #2603 */
        pthread_mutex_unlock(&ch->lock);
        return -1;
    }
    ret = AL_Codec_Encode_SetRoiAttr(ch->codec, attr);
    if (ret == 0)
        ch->roi_attr = *attr;
    pthread_mutex_unlock(&ch->lock);
    return ret == 0 ? 0 : P2_EC_GRP;
}

/* Vendor T41 1.2.6 / T40 1.3.1 IMP_Encoder_SetChnMapRoi (docs/ROI.md): one
 * byte per 16x16 macroblock, H.265 per 32x32 CTB; the map is copied.  The same switch as SetChnRoiAttr guards it
 * (T40: OPENIMP_T40_ROI=0 turns it off). */
extern int AL_Codec_Encode_SetMapRoi(void *codec, const void *roi_attr);

#if defined(PLATFORM_T41) || defined(PLATFORM_T40)
int IMP_Encoder_SetChnMapRoi(int channel, IMPEncoderMapRoiAttr *attr)
{
    P2EncoderChannel *ch;
    int ret;

    /* T41 1.2.6 0xcd64: NULL 0x80040010 (0xcdd8) before the channel tests,
     * channel >= 8 0x80040001 (0xcf4c), not created 0x80040008 (0xcfc8);
     * the map tests of the codec (vendor 0x80040002 / 0x80040100, not
     * traced one by one) stay -1 here */
    if (!attr)
        return P2_EC_NULL;
    ret = p2_chn_code(channel);
    if (ret)
        return ret;
    ch = &p2_channels[channel];
    pthread_mutex_lock(&ch->lock);
    if (ch->codec_type != IMP_ENC_TYPE_AVC &&
        ch->codec_type != IMP_ENC_TYPE_HEVC) {
        pthread_mutex_unlock(&ch->lock);
        return -1;
    }
    ret = AL_Codec_Encode_SetMapRoi(ch->codec, attr);
    pthread_mutex_unlock(&ch->lock);
    return ret == 0 ? 0 : -1;
}
#endif

int IMP_Encoder_GetChnRoiAttr(int channel, IMPEncoderRoiAttr *attr)
{
    P2EncoderChannel *ch;

    /* T41 1.2.6 0xcc9c: only channel >= 8 0x80040001 (0xcd0c); NULL and
     * "not created" are OpenIMP's -1 */
    if (!p2_valid_channel(channel))
        return P2_EC_CHN;
    if (!attr || !p2_channels[channel].created)
        return -1;
    ch = &p2_channels[channel];
    pthread_mutex_lock(&ch->lock);
    *attr = ch->roi_attr;
    pthread_mutex_unlock(&ch->lock);
    return 0;
}
#endif

int IMP_Encoder_SetChnQpIPDelta(int channel, int delta)
{
    P2EncoderChannel *ch;
    int ret;

    if (!p2_valid_channel(channel) || !p2_channels[channel].created)
        return -1;
    ch = &p2_channels[channel];
    pthread_mutex_lock(&ch->lock);
    ret = AL_Codec_Encode_SetQpIPDelta(ch->codec, delta);
#if defined(PLATFORM_T31) || defined(PLATFORM_T40) || defined(PLATFORM_T41)
    /* GetChnAttrRcMode reads ch->attr: keep iIPDelta in step with the
     * codec, like the OEM read-back */
    if (ret == 0) {
        IMPEncoderAttrRcMode *rc = &ch->attr.rcAttr.attrRcMode;

        switch (rc->rcMode) {
        case IMP_ENC_RC_MODE_CBR:
            rc->attrCbr.iIPDelta = (int16_t)delta;
            break;
        case IMP_ENC_RC_MODE_VBR:
            rc->attrVbr.iIPDelta = (int16_t)delta;
            break;
        case IMP_ENC_RC_MODE_CAPPED_VBR:
        case IMP_ENC_RC_MODE_CAPPED_QUALITY:
            rc->attrCappedVbr.iIPDelta = (int16_t)delta;
            break;
        default:
            break;
        }
    }
#endif
    pthread_mutex_unlock(&ch->lock);
    return ret;
}

int IMP_Encoder_SetChnEntropyMode(int channel, IMPEncoderEntropyMode mode)
{
    P2EncoderChannel *ch;
    int result = 0;

    if (!p2_valid_channel(channel) ||
        (mode != IMP_ENC_ENTROPY_MODE_CAVLC &&
         mode != IMP_ENC_ENTROPY_MODE_CABAC))
        return -1;
    EncoderInit();
    ch = &p2_channels[channel];
    pthread_mutex_lock(&ch->lock);
    /* Vendor T31 1.1.6 imp_encoder.c.o 0x92b8: a created channel answers
     * -1 and keeps its mode (switching on a running channel without new
     * PPS / IDR breaks the stream, #2212 E1b-27); before CreateChn the mode
     * is only stored (0x92f4) and applied by CreateChn.  T40 1.3.1 / T41
     * 1.2.6 have no such function; ours follows the T31 rule there. */
    if (ch->created) {
        IMP_LOG_ERR("Encoder", "%s: chn %d already created\n", __func__,
                    channel);
        result = -1;
    } else {
        ch->entropy_mode = (int)mode;
        ch->entropy_mode_set = 1;
    }
    pthread_mutex_unlock(&ch->lock);
    return result;
}

int IMP_Encoder_SetChnResizeMode(int channel, int enabled)
{
#if defined(PLATFORM_T30) && !defined(PLATFORM_T21)
    /* T30 1.0.5 (0xc44c8): any non-zero value switches the mode on (stored
     * as 1), nothing is refused for a valid channel */
    if (!p2_valid_channel(channel))
        return -1;
    enabled = enabled != 0;
#else
    /* T41 1.2.6 0xb3a4: channel >= 8 0x80040001 (0xb41c), not created
     * 0x80040008 (0xb4a4) */
    if (!p2_valid_channel(channel))
        return P2_EC_CHN;
#if defined(PLATFORM_T31) || defined(PLATFORM_T40) || defined(PLATFORM_T41)
    /* T31 1.1.6 0x8967c and T40 1.3.1 the same with -1; any value but 0 is
     * on (T31 0x89684-0x89714, #2335 E1b-41) */
    if (!p2_channels[channel].created)
        return P2_EC_NOCHN;
    enabled = enabled != 0;
#endif
    if (enabled != 0 && enabled != 1)
        return -1;
#endif
    EncoderInit();
    p2_channels[channel].resize_mode = enabled;
    return 0;
}

int IMP_Encoder_GetChnEvalInfo(int channel, void *info)
{
    if (!p2_valid_channel(channel) || !info ||
        !p2_channels[channel].created)
        return -1;
#if defined(PLATFORM_T31)
    /* T31: 0 and the channel's 36-byte record (8 bytes for a JPEG
     * channel), refreshed with every stream the encoder finishes, laid out
     * as the IMPEncoderStreamInfo of the vendor header: iNumBytes, six
     * counters (intra, skip, CU8x8..CU64x64), int16 slice QP, min QP, max
     * QP.  Beyond vendor: the vendor 1.1.6 record starts one word late
     * (every field 4 bytes early, no iNumBytes); see t31_eval_info.h. */
    {
        P2EncoderChannel *ch = &p2_channels[channel];
        size_t n = ch->codec_type == IMP_ENC_TYPE_JPEG ? 8 : 36;

        memset(info, 0, n);
        pthread_mutex_lock(&ch->lock);
        memcpy(info, ch->eval_info, n);
        pthread_mutex_unlock(&ch->lock);
        return 0;
    }
#else
    errno = ENOTSUP;
    return -1;
#endif
}

/* Not ch->lock: that is held across encoder work on other threads. */
static pthread_mutex_t p2_ave_lock = PTHREAD_MUTEX_INITIALIZER;

#if defined(PLATFORM_T31)
int IMP_Encoder_GetChnAveBitrate(int channel, IMPEncoderStream *stream,
                                 int frames, double *bitrate)
#else
int IMP_Encoder_GetChnAveBitrate(int channel, IMPEncoderStream *stream,
                                 int frames, int *bitrate)
#endif
{
    P2EncoderChannel *ch;
    struct timespec now_ts;
    uint64_t bytes = 0;
    uint64_t now_us;
    uint32_t i;
    double kbps;

    /* Vendor (T31 HLIL 0x8754c): sum the pack lengths of every stream
     * passed in; once `frames` streams are counted, the average is
     * bits / elapsed milliseconds (kbit/s) and the window restarts.
     * Between windows the last average is reported (or the running one
     * before the first window completes). */
    if (!p2_valid_channel(channel) || !stream || frames <= 0 || !bitrate ||
        !p2_channels[channel].created)
        return -1;
    ch = &p2_channels[channel];
    for (i = 0; stream->pack && i < stream->packCount; i++)
        bytes += stream->pack[i].length;
    clock_gettime(CLOCK_MONOTONIC, &now_ts);
    now_us = (uint64_t)now_ts.tv_sec * 1000000u +
             (uint64_t)now_ts.tv_nsec / 1000u;

    pthread_mutex_lock(&p2_ave_lock);
    if (!ch->ave_start_us)
        ch->ave_start_us = now_us;
    ch->ave_bytes += bytes;
    ch->ave_frames++;
    kbps = now_us > ch->ave_start_us
        ? (double)ch->ave_bytes * 8.0 * 1000.0 /
              (double)(now_us - ch->ave_start_us)
        : 0.0;
    if (ch->ave_frames >= (uint32_t)frames) {
        ch->ave_kbps = kbps;
        ch->ave_valid = 1;
        ch->ave_bytes = 0;
        ch->ave_frames = 0;
        ch->ave_start_us = now_us;
    } else if (ch->ave_valid) {
        kbps = ch->ave_kbps;
    }
    pthread_mutex_unlock(&p2_ave_lock);
#if defined(PLATFORM_T31)
    *bitrate = kbps;
#else
    *bitrate = kbps > (double)INT32_MAX ? INT32_MAX : (int)kbps;
#endif
    return 0;
}

#if defined(PLATFORM_T23) || defined(PLATFORM_T30)
int IMP_Encoder_GetChnEncType(int channel, IMPPayloadType *type)
#else
int IMP_Encoder_GetChnEncType(int channel, IMPEncoderEncType *type)
#endif
{
    /* T41 1.2.6 0x9ff0: channel >= 8 0x80040001 (0xa058), not created
     * 0x80040008 (0xa0e4); the NULL test is OpenIMP's (-1) */
    int code = p2_chn_code(channel);

    if (code)
        return code;
    if (!type)
        return -1;
#if defined(PLATFORM_T23) || defined(PLATFORM_T30)
    switch (p2_channels[channel].codec_type) {

    case IMP_ENC_TYPE_JPEG:
        *type = PT_JPEG;
        break;
    case IMP_ENC_TYPE_HEVC:
        *type = PT_H265;
        break;
    default:
        *type = PT_H264;
        break;
    }
#else
    *type = (IMPEncoderEncType)p2_channels[channel].codec_type;
#endif
    return 0;
}

#if defined(PLATFORM_T40) || defined(PLATFORM_T41) || defined(PLATFORM_T31) || \
    defined(PLATFORM_T23)
/* IMP_Encoder_SetPool / GetPool as vendor T40 1.3.1 (0x74050 / 0x74248),
 * T41 1.2.5 (0x3ea50 / 0x3ec48), T31 1.1.6 (0x7e13c) and T23 1.3.0 (0x5e690): a table for channels 0..32, independent of
 * CreateChn / DestroyChn.  -1 for a channel above 32, a pool that does not
 * exist (IMP_System_MemPoolRequest) and a channel that has one already;
 * GetPool -1 when none is bound.  The buffers follow at CreateChn. */
#define P2_POOL_CHANNELS 33
static int p2_pool_ref[P2_POOL_CHANNELS];       /* pool id + 1, 0 = none */
static pthread_mutex_t p2_pool_ref_lock = PTHREAD_MUTEX_INITIALIZER;

static int p2_pool_exists(int pool_id)
{
#if defined(PLATFORM_T31) || defined(PLATFORM_T23)
    uint8_t info[256];

    return IMP_MemPool_GetById(pool_id, info) == 0;
#else
    return IMP_MemPool_GetById(pool_id) != NULL;
#endif
}

int IMP_Encoder_SetPool(int channel, int pool_id)
{
    int ret = -1;

    if ((unsigned int)channel >= P2_POOL_CHANNELS) {
        IMP_LOG_ERR("Encoder", "SetPool(%d, %d): no such channel\n", channel,
                    pool_id);
        return -1;
    }
    pthread_mutex_lock(&p2_pool_ref_lock);
    if (!p2_pool_exists(pool_id)) {
        IMP_LOG_ERR("Encoder", "SetPool(%d, %d): no such pool\n", channel,
                    pool_id);
    } else if (p2_pool_ref[channel]) {
        IMP_LOG_ERR("Encoder", "SetPool(%d, %d): channel has pool %d\n",
                    channel, pool_id, p2_pool_ref[channel] - 1);
    } else {
        p2_pool_ref[channel] = pool_id + 1;
        ret = 0;
    }
    pthread_mutex_unlock(&p2_pool_ref_lock);
    return ret;
}

int IMP_Encoder_GetPool(int channel)
{
    int pool_id;

    if ((unsigned int)channel >= P2_POOL_CHANNELS)
        return -1;
    pthread_mutex_lock(&p2_pool_ref_lock);
    pool_id = p2_pool_ref[channel] - 1;
    pthread_mutex_unlock(&p2_pool_ref_lock);
    return pool_id;
}

#if defined(PLATFORM_T31)
/* stock 1.1.6: every binding goes, the argument is not used */
int IMP_Encoder_ClearPoolId(int channel)
{
    (void)channel;
    pthread_mutex_lock(&p2_pool_ref_lock);
    memset(p2_pool_ref, 0, sizeof(p2_pool_ref));
    pthread_mutex_unlock(&p2_pool_ref_lock);
    return 0;
}
#endif

/* IMP_System_MemPoolFree released the pool: unbind its channels */
void OpenIMP_P2_EncPoolReleased(int pool_id)
{
    unsigned int i;

    pthread_mutex_lock(&p2_pool_ref_lock);
    for (i = 0; i < P2_POOL_CHANNELS; i++)
        if (p2_pool_ref[i] == pool_id + 1)
            p2_pool_ref[i] = 0;
    pthread_mutex_unlock(&p2_pool_ref_lock);
}
#else
int IMP_Encoder_SetPool(int channel, int pool_id)
{
    if (!p2_valid_channel(channel) || pool_id < -1)
        return -1;
    EncoderInit();
    p2_channels[channel].pool_id = pool_id;
    return 0;
}

int IMP_Encoder_GetPool(int channel)
{
    if (!p2_valid_channel(channel))
        return -1;
    EncoderInit();
    return p2_channels[channel].pool_id;
}
#endif

#if defined(PLATFORM_T23) || defined(PLATFORM_T30)
static P2EncoderChannel *p2_legacy_config_channel(int channel)
{
    if (!p2_valid_channel(channel) || !p2_channels[channel].created)
        return NULL;
    return &p2_channels[channel];
}

int IMP_Encoder_SetChnColor2Grey(int channel,
                                const IMPEncoderColor2GreyCfg *config)
{
    P2EncoderChannel *ch = p2_legacy_config_channel(channel);

    if (!ch || !config)
        return -1;
    pthread_mutex_lock(&ch->lock);
    ch->color2grey = *config;
#if defined(PLATFORM_T23)
    if (openimp_t23_enc_push_color2grey(ch->codec, ch->codec_type,
                                        config) != 0) {
        pthread_mutex_unlock(&ch->lock);
        return -1;
    }
#endif
    /* T20/T21/T10/T23/T30: the Helix/NVPU encoder replaces the chroma plane with
     * grey from the next IDR on (OEM i264e_reconfig_color2gray_set) */
    if (ch->codec && ch->codec_type == IMP_ENC_TYPE_AVC)
        (void)AL_Codec_Encode_SetColor2Grey(ch->codec, config->enable);
    pthread_mutex_unlock(&ch->lock);
    return 0;
}

int IMP_Encoder_GetChnColor2Grey(int channel,
                                IMPEncoderColor2GreyCfg *config)
{
    P2EncoderChannel *ch = p2_legacy_config_channel(channel);

    if (!ch || !config)
        return -1;
    pthread_mutex_lock(&ch->lock);
    *config = ch->color2grey;
    pthread_mutex_unlock(&ch->lock);
    return 0;
}

/* One-time warning for an ROI QP outside the range the H.264 slice header
 * can carry (the value is clamped by Helix_H264_RoiEntry). */
static void p2_roi_warn_range(const IMPEncoderROICfg *config)
{
    static int warned;

    if (!config->bEnable || warned)
        return;
    if (config->bRelatedQp ? (config->s32Qp < AVPU_ROI_DELTA_MIN ||
                              config->s32Qp > AVPU_ROI_DELTA_MAX)
                           : (config->s32Qp < 0 || config->s32Qp > 51)) {
        warned = 1;
        IMP_LOG_WARN("Encoder", "ROI QP %d out of range: relative "
                     "-25..25, absolute 0..51 (clamped; H.264 "
                     "mb_qp_delta is -26..25)", config->s32Qp);
    }
}

/* What GetChnROI returns for an H.264 channel: the table entry, x16 (OEM
 * T21 1.0.33 and T23 1.3.0 read the entry back from the encoder). */
static void p2_roi_stored(const IMPEncoderROICfg *config, const uint8_t entry[7],
                          IMPEncoderROICfg *stored)
{
    memset(stored, 0, sizeof(*stored));
    stored->u32Index = config->u32Index;
    stored->bEnable = entry[0] != 0;
    stored->bRelatedQp = entry[1] != 0;
    stored->s32Qp = (int8_t)entry[2];
    stored->rect.p0.x = entry[3] * 16;
    stored->rect.p0.y = entry[5] * 16;
    stored->rect.p1.x = entry[4] * 16;
    stored->rect.p1.y = entry[6] * 16;
}

int IMP_Encoder_SetChnROI(int channel, const IMPEncoderROICfg *config)
{
    P2EncoderChannel *ch = p2_legacy_config_channel(channel);

#if defined(PLATFORM_T23)
    /* OEM T23 1.3.0 (0x53ea0): channel >= 9 or no config: -1; a channel
     * that is not created (its slot is zeroed) or not H.264: nothing, 0.
     * Only then the table entry goes to the encoder handle. */
    if (!p2_valid_channel(channel) || !config)
        return -1;
    if (!ch)
        return 0;
#endif
#if defined(P2_T30_NATIVE)
    /* T30 1.0.5 H.265 (0xc1ec0 -> i265e_set_param -> I265eReconfig::setRoi
     * 0x6ff0c): no index check in the API, the encoder takes 0..15 (else -1);
     * the same entry as H.264 (corners /16, bytes as given) goes to the
     * pending table, adopted with the next picture.  The read-back is the
     * live table (IMP_Encoder_GetChnROI). */
    if (ch && config && ch->codec_type == IMP_ENC_TYPE_HEVC) {
        uint8_t entry[7];

        if (config->u32Index >= 16u || !ch->codec)
            return -1;
        Helix_H264_RoiEntry(config->bEnable, config->bRelatedQp,
                            config->s32Qp, config->rect.p0.x, config->rect.p0.y,
                            config->rect.p1.x, config->rect.p1.y, entry);
        pthread_mutex_lock(&ch->lock);
        int r = AL_Codec_Encode_SetRoi(ch->codec, config->u32Index, entry);
        pthread_mutex_unlock(&ch->lock);
        return r == 0 ? 0 : -1;
    }
#endif
    if (!ch || !config || config->u32Index >= 8u)
        return -1;
#if !defined(PLATFORM_T23)
    /* T20/T21/T10 (OEM 3.12.0 0x4899c, 1.0.33 0x467d0): an i264e ROI
     * table entry {enable, relative, (s8) QP, the corners rect +12/+20
     * (x of p0/p1) and +16/+24 (y) sorted and divided by 16}, which
     * i264e_reconfig_roi_set adopts with the next picture.  The T10/T20
     * command list programs it into the EFE ROI registers (0x40044..);
     * the T21 libimp never does, OpenIMP does (OPENIMP_T21_ROI=0: off).
     * Non-H.264 channels: nothing, success (T21 OEM). */
    if (ch->codec_type != IMP_ENC_TYPE_AVC)
        return 0;
#if !defined(PLATFORM_T21) && !defined(P2_T30_NATIVE)
    /* T31/T40/T41: no Helix command list; an enabled region is refused
     * instead of being stored without effect.  T30 programs the regions
     * (OEM H264E_T30_SliceInit 0x45590: 0x40044.., src/t30). */
    if (config->bEnable)
        return -1;
#endif
    {
        uint8_t entry[7];
        IMPEncoderROICfg stored;

        p2_roi_warn_range(config);
        Helix_H264_RoiEntry(config->bEnable, config->bRelatedQp,
                            config->s32Qp, config->rect.p0.x, config->rect.p0.y,
                            config->rect.p1.x, config->rect.p1.y, entry);
        p2_roi_stored(config, entry, &stored);
        pthread_mutex_lock(&ch->lock);
        if (AL_Codec_Encode_SetRoi(ch->codec, config->u32Index,
                                   entry) != 0) {
            pthread_mutex_unlock(&ch->lock);
            return -1;
        }
        ch->roi[config->u32Index] = stored;
        pthread_mutex_unlock(&ch->lock);
        return 0;
    }
#endif
    pthread_mutex_lock(&ch->lock);
#if defined(PLATFORM_T23)
    /* OEM 1.3.0: the same i264e ROI table entry; i264e_reconfig copies the
     * table into every picture's slice (+752) and H264E_T21_SliceInit
     * programs 0x40044..0x40068.  The native Helix encoder takes the entry
     * here (Helix_H264_RoiSanitize clamps it per picture, as on T21); the
     * OEM worker gets it through the bridge (no-op when native).  Like T21
     * and the OEM GetChnROI the stored value is the entry, x16. */
    {
        IMPEncoderROICfg stored = *config;

        if (ch->codec_type == IMP_ENC_TYPE_AVC) {
            uint8_t entry[7];

            if (!ch->codec) {               /* as T21: nothing to take it */
                pthread_mutex_unlock(&ch->lock);
                return -1;
            }
            p2_roi_warn_range(config);
            Helix_H264_RoiEntry(config->bEnable, config->bRelatedQp,
                                config->s32Qp, config->rect.p0.x, config->rect.p0.y,
                                config->rect.p1.x, config->rect.p1.y,
                                entry);
            if (AL_Codec_Encode_SetRoi(ch->codec, config->u32Index,
                                       entry) != 0) {
                pthread_mutex_unlock(&ch->lock);
                return -1;
            }
            p2_roi_stored(config, entry, &stored);
        }
        if (openimp_t23_enc_push_roi(ch->codec, ch->codec_type, config) != 0) {
            pthread_mutex_unlock(&ch->lock);
            return -1;
        }
        ch->roi[config->u32Index] = stored;
        pthread_mutex_unlock(&ch->lock);
        return 0;
    }
#endif
    ch->roi[config->u32Index] = *config;
    pthread_mutex_unlock(&ch->lock);
    return 0;
}

int IMP_Encoder_GetChnROI(int channel, IMPEncoderROICfg *config)
{
    P2EncoderChannel *ch = p2_legacy_config_channel(channel);
    uint32_t index;

    if (!ch || !config || config->u32Index >= 8u)
        return -1;
    index = config->u32Index;
#if defined(P2_T30_NATIVE)
    if (ch->codec_type == IMP_ENC_TYPE_HEVC) {
        /* vendor 0xc22e8: the live i265e table; zero until a picture adopted
         * the Set (I265eReconfig::ReconfigPFrame) */
        uint8_t entry[7] = {0};
        IMPEncoderROICfg stored;

        pthread_mutex_lock(&ch->lock);
        if (ch->codec)
            (void)AL_Codec_Encode_GetRoi(ch->codec, index, entry);
        pthread_mutex_unlock(&ch->lock);
        p2_roi_stored(config, entry, &stored);
        *config = stored;
        return 0;
    }
#endif
    pthread_mutex_lock(&ch->lock);
    *config = ch->roi[index];
    config->u32Index = index;
    pthread_mutex_unlock(&ch->lock);
    return 0;
}

#if defined(PLATFORM_T20) || defined(PLATFORM_T23)
/* Stock codes a picture twice with type 1 / 2, the first time at dnIQp /
 * dnPQp (T23 1.3.0 i264e_slice_write 0x3c348).  Ours has one pass: say so
 * instead of answering 0 (openimp #2719, as the T30). */
static bool p2_denoise_refused(const P2EncoderChannel *ch, int channel,
                               const IMPEncoderAttrDenoise *config)
{
    if (!ch->attr.rcAttr.attrDenoise.enable ||
        (config->dnType != 1 && config->dnType != 2))
        return false;
    IMP_LOG_ERR("Encoder", "SetChnDenoise(%d): type %d needs a second coding "
                "pass, which this library does not have\n", channel,
                (int)config->dnType);
    return true;
}
#endif

int IMP_Encoder_SetChnDenoise(int channel,
                             const IMPEncoderAttrDenoise *config)
{
#if defined(PLATFORM_T23)
    P2EncoderChannel *ch = p2_legacy_config_channel(channel);

    if (!ch || !config)
        return -1;
    pthread_mutex_lock(&ch->lock);
    if (p2_denoise_refused(ch, channel, config)) {
        pthread_mutex_unlock(&ch->lock);
        return -1;
    }
    ch->denoise = *config;
    {
        /* OEM: the on/off switch stays as created, only type/QPs change */
        bool created_enable = ch->attr.rcAttr.attrDenoise.enable;

        ch->attr.rcAttr.attrDenoise = *config;
        ch->attr.rcAttr.attrDenoise.enable = created_enable;
        if (openimp_t23_enc_push_denoise(ch->codec, ch->codec_type, config,
                                         created_enable) != 0) {
            pthread_mutex_unlock(&ch->lock);
            return -1;
        }
    }
    pthread_mutex_unlock(&ch->lock);
    return 0;
#elif defined(PLATFORM_T20) || defined(PLATFORM_T21)
    P2EncoderChannel *ch;
    int ret;

    if (!config || !p2_valid_channel(channel))
        return -1;
    ch = p2_legacy_config_channel(channel);
    if (!ch)
        return 0;
    pthread_mutex_lock(&ch->lock);
#if defined(PLATFORM_T20)
    if (p2_denoise_refused(ch, channel, config)) {
        pthread_mutex_unlock(&ch->lock);
        return -1;
    }
#endif
    {
        P2DenoiseCache c = {ch->denoise.dnType, ch->denoise.dnIQp,
                            ch->denoise.dnPQp};

        ret = p2_denoise_apply(&c, ch->attr.rcAttr.attrDenoise.enable,
                               P2_DENOISE_HW_ACTIVE, config->dnType,
                               config->dnIQp, config->dnPQp);
        if (ret == 0) {
            ch->denoise.dnType = c.type;
            ch->denoise.dnIQp = c.iqp;
            ch->denoise.dnPQp = c.pqp;
            ch->attr.rcAttr.attrDenoise.dnType = c.type;
            ch->attr.rcAttr.attrDenoise.dnIQp = c.iqp;
            ch->attr.rcAttr.attrDenoise.dnPQp = c.pqp;
        }
    }
    pthread_mutex_unlock(&ch->lock);
    return ret;
#else
    /* other SoCs: unchanged from agg-34 (59a6046): the on/off switch stays
     * as created, and a denoise type that would act (dnType 1 or 2 on a
     * channel created with denoise enabled) is refused */
    P2EncoderChannel *ch = p2_legacy_config_channel(channel);

    if (!ch || !config)
        return -1;
    pthread_mutex_lock(&ch->lock);
    if (ch->attr.rcAttr.attrDenoise.enable && config->dnType != 0) {
        pthread_mutex_unlock(&ch->lock);
        return -1;
    }
    ch->denoise = *config;
    {
        bool created_enable = ch->attr.rcAttr.attrDenoise.enable;

        ch->attr.rcAttr.attrDenoise = *config;
        ch->attr.rcAttr.attrDenoise.enable = created_enable;
    }
    pthread_mutex_unlock(&ch->lock);
    return 0;
#endif
}

int IMP_Encoder_GetChnDenoise(int channel, IMPEncoderAttrDenoise *config)
{
    P2EncoderChannel *ch;

    if (!config || !p2_valid_channel(channel))
        return -1;
    ch = p2_legacy_config_channel(channel);
#if !defined(PLATFORM_T20) && !defined(PLATFORM_T21)
    if (!ch)
        return -1;
    pthread_mutex_lock(&ch->lock);
    *config = ch->denoise;
    pthread_mutex_unlock(&ch->lock);
#else
    if (!ch)
        return 0;
    pthread_mutex_lock(&ch->lock);
    config->dnType = ch->denoise.dnType;
    config->dnIQp = ch->denoise.dnIQp;
    config->dnPQp = ch->denoise.dnPQp;
    pthread_mutex_unlock(&ch->lock);
#endif
    return 0;
}

#if defined(PLATFORM_T20)
/* The 3.9.0 libimp exports the same code as IMP_Encoder_Set/GetChnH264Denoise
 * (0x5ddc8 / 0x5df74 there: i264e parameter 8, the enable of the created
 * attribute kept, same {enable, dnType, dnIQp, dnPQp} attribute). */
int IMP_Encoder_SetChnH264Denoise(int channel, const IMPEncoderAttrDenoise *config)
    __attribute__((alias("IMP_Encoder_SetChnDenoise")));
int IMP_Encoder_GetChnH264Denoise(int channel, IMPEncoderAttrDenoise *config)
    __attribute__((alias("IMP_Encoder_GetChnDenoise")));
#endif

/* The T30 gap code below: PLATFORM_T30 is also defined for the T21 build
 * (line 18 above), so the T21 functions are not lost; T21 is still listed
 * explicitly where it matters for readers. */
#if defined(PLATFORM_T20) || defined(PLATFORM_T21) || defined(PLATFORM_T23) || defined(PLATFORM_T30)
extern int AL_Codec_Encode_InsertUserData(void *codec, const void *data,
                                          uint32_t size, uint32_t max_cnt,
                                          uint32_t max_size);
#endif
int IMP_Encoder_InsertUserData(int channel, void *data, uint32_t size)
{
    P2EncoderChannel *ch = p2_legacy_config_channel(channel);

    if (!ch || !data || !size || size > 1024u)
        return -1;
#if defined(PLATFORM_T20) || defined(PLATFORM_T21) || defined(PLATFORM_T23) || defined(PLATFORM_T30)
    /* OEM: H.264 only; the channel attribute's userData cache (up to 2
     * payloads of maxUserDataSize bytes) takes the data, which goes out as a
     * user_data_unregistered SEI in front of the next picture. */
    {
        int ret = -1;

        pthread_mutex_lock(&ch->lock);
        /* libimp 1.0.5 (0xc3ed4): an H.265 channel queues the payload as
         * well (i265e writes it as a prefix SEI in front of the next
         * picture's slice, #399) */
        if (ch->codec && (ch->codec_type == IMP_ENC_TYPE_AVC
#if defined(P2_T30_NATIVE)
                          || ch->codec_type == IMP_ENC_TYPE_HEVC
#endif
                          ))
            ret = AL_Codec_Encode_InsertUserData(
                ch->codec, data, size, ch->attr.encAttr.userData.maxUserDataCnt,
                ch->attr.encAttr.userData.maxUserDataSize);
        pthread_mutex_unlock(&ch->lock);
        return ret;
    }
#else
    p2_trace("openimp/P2: accepted pending user data ch=%d size=%u\n",
             channel, (unsigned int)size);
    return 0;
#endif
}

#if defined(PLATFORM_T30) && !defined(PLATFORM_T23)
/* OEM T20 3.12.0 (0x49dc8) behaves alike: created channel, skipType up to
 * maxHSkipType, the six words stored; the T20 Helix path does not take the
 * IDR period (no same-scene call).
 *
 * OEM T21 1.0.33 IMP_Encoder_SetChnHSkip/GetChnHSkip (i264e_reconfig_hskip_set
 * -> i264e_idr_reconfig): the skip type up to the channel's maxHSkipType;
 * the native Helix encoder takes the IDR period in GOPs (maxSameSceneCnt
 * for N1X/H1M, as CreateChn) with the next picture and then codes an IDR
 * and restarts the rate control (OpenIMP_T30_HelixUpdateParams).  The skip
 * reference structures run on T10/T20, T21 and T30 H.264 (src/hskip,
 * docs/T21_HSKIP.md, docs/T30_HSKIP.md); T23 and T30 H.265 keep the six
 * words only. */
int IMP_Encoder_SetChnHSkip(int channel, const IMPEncoderAttrHSkip *attr)
{
    P2EncoderChannel *ch;

    if (!p2_valid_channel(channel) || !attr)
        return -1;
    EncoderInit();
    ch = &p2_channels[channel];
    pthread_mutex_lock(&ch->lock);
#if defined(PLATFORM_T21)
    if (!ch->created) {
#if defined(PLATFORM_T20)
        /* T20/T10 3.12.0 (0x49dc8): a channel that was never created is -1 */
        pthread_mutex_unlock(&ch->lock);
        return -1;
#else
        /* T21 1.0.33 (0x478f0): an idle channel stores the six words in its
         * record without the maxHSkipType check and without reaching the
         * encoder; CreateChn then takes rcAttr.attrHSkip.hSkipAttr over */
        ch->attr.rcAttr.attrHSkip.hSkipAttr = *attr;
        pthread_mutex_unlock(&ch->lock);
        return 0;
#endif
    }
#endif
    /* OEM T30 1.0.5 (0xb3330): an idle channel takes the value too, within
     * its maxHSkipType (the six words go into the channel attribute, 0 is
     * returned); a created channel goes the same way on every SoC. */
    if (attr->skipType > ch->attr.rcAttr.attrHSkip.maxHSkipType) {
        pthread_mutex_unlock(&ch->lock);
        return -1;
    }
    ch->attr.rcAttr.attrHSkip.hSkipAttr = *attr;
#if defined(P2_T30_NATIVE)
    if (ch->created && (ch->codec_type == IMP_ENC_TYPE_AVC || ch->codec_type == IMP_ENC_TYPE_HEVC))
        ch->hs_staged = *attr;      /* i264e_reconfig_hskip_set / i265e_set_param(9) */
#endif
#if defined(PLATFORM_T20) || defined(PLATFORM_T21) || defined(P2_T30_NATIVE)
    /* i264e_reconfig_hskip_set (T30 1.0.5: i264e_set_param(9) of an H.264
     * channel; an H.265 channel goes to i265e_set_param(9), which the Radix
     * path does not take: stored only): pending until the next IDR picture, then the
     * new skip header (src/hskip) and the IDR period of maxSameSceneCnt
     * (T21: i264e_validate_parameters runs over the six words, so the
     * structure follows only in SMART rate control) */
    if (ch->codec) {
        int ok = attr->skipType == IMP_Encoder_STYPE_N1X ||
                 attr->skipType == IMP_Encoder_STYPE_H1M_FALSE ||
                 attr->skipType == IMP_Encoder_STYPE_H1M_TRUE;

        (void)AL_Codec_Encode_SetHSkip(ch->codec, (uint32_t)attr->skipType,
                                       (uint32_t)attr->m, (uint32_t)attr->n,
                                       attr->bEnableScenecut, attr->bBlackEnhance);
        (void)AL_Codec_Encode_SetSameSceneGops(
            ch->codec, ok && attr->maxSameSceneCnt > 0 ?
                           (uint32_t)attr->maxSameSceneCnt : 0u);
    }
#endif
    pthread_mutex_unlock(&ch->lock);
    return 0;
}

int IMP_Encoder_GetChnHSkip(int channel, IMPEncoderAttrHSkip *attr)
{
    P2EncoderChannel *ch;

    if (!p2_valid_channel(channel) || !attr)
        return -1;
    EncoderInit();
    ch = &p2_channels[channel];
    pthread_mutex_lock(&ch->lock);
    if (ch->created) {
#if defined(P2_T30_NATIVE)
        /* the staging words of the encoder (see hs_staged); a JPEG channel answers zero */
        if (ch->codec_type == IMP_ENC_TYPE_AVC || ch->codec_type == IMP_ENC_TYPE_HEVC)
            *attr = ch->hs_staged;
        else
            memset(attr, 0, sizeof(*attr));
#else
        *attr = ch->attr.rcAttr.attrHSkip.hSkipAttr;
#endif
    } else {
#if defined(PLATFORM_T20)
        pthread_mutex_unlock(&ch->lock);
        return -1;
#else
        /* T21 1.0.33 (0x47ba0) and T30 1.0.5 (0xb36fc): an idle channel
         * answers all zero, 0 */
        memset(attr, 0, sizeof(*attr));
#endif
    }
    pthread_mutex_unlock(&ch->lock);
    return 0;
}
#endif

#if defined(PLATFORM_T30) && !defined(PLATFORM_T23) /* T21, T20 and the real T30 */
extern int AL_Codec_Encode_SetCrop(void *codec, int enable, uint32_t x, uint32_t y,
                                   uint32_t w, uint32_t h);
extern int AL_Codec_Encode_GetCrop(void *codec, int *enable, uint32_t *x, uint32_t *y,
                                   uint32_t *w, uint32_t *h);

/* OEM T21 1.0.33 (0x458c8) and T20/T10 3.12.0 (0x47bf0) IMP_Encoder_SetChnCrop,
 * exported without a header: channel >= 6 and any of x, y, w, h that is not a
 * multiple of 16 give -1 (also with enable 0); a channel that was never created
 * answers 0 and does nothing; on a created channel the rectangle (in macroblocks)
 * goes to the H.264 encoder's crop parameter, which here is the SPS frame
 * cropping of the Helix encoder: the visible rectangle of the stream, applied
 * between pictures, the next picture is an IDR.  Other codecs: 0, no effect.
 * T30 1.0.5 (0xc0b18 / GetChnCrop 0xc0de0, Ghidra project t30lib): the same
 * code for H.264 (channel < 6, the 16-pixel check also with enable 0, i264e
 * parameter 1 in macroblocks); an H.265 channel hands x, y, w, h in pixels to
 * i265e parameter 1 and GetChnCrop answers them with enable 0. */
int IMP_Encoder_SetChnCrop(int channel, const IMPEncoderCropCfg *cfg)
{
    P2EncoderChannel *ch;
    int ret = 0;

    if (!p2_valid_channel(channel) || !cfg)
        return -1;
#if defined(P2_T30_NATIVE)
    if (channel >= 6)               /* T30 1.0.5: six encoder channels */
        return -1;
#endif
    if ((cfg->x | cfg->y | cfg->w | cfg->h) & 15u)
        return -1;
    EncoderInit();
    ch = &p2_channels[channel];
    pthread_mutex_lock(&ch->lock);
#if defined(P2_T30_NATIVE)
    if (ch->created && ch->codec_type == IMP_ENC_TYPE_HEVC) {
        ch->h265_crop[0] = cfg->x;
        ch->h265_crop[1] = cfg->y;
        ch->h265_crop[2] = cfg->w;
        ch->h265_crop[3] = cfg->h;
        ch->h265_crop_set = 1;
    }
#endif
    if (ch->created && ch->codec_type == IMP_ENC_TYPE_AVC && ch->codec) {
        uint32_t pw = ch->attr.encAttr.picWidth;
        uint32_t ph = ch->attr.encAttr.picHeight;

        /* x > pw || w > pw - x: no uint32 wrap (#2276) */
        if (cfg->enable && (!cfg->w || !cfg->h || cfg->x > pw ||
                            cfg->w > pw - cfg->x || cfg->y > ph ||
                            cfg->h > ph - cfg->y))
            ret = -1;
        else
            ret = AL_Codec_Encode_SetCrop(ch->codec, cfg->enable != 0, cfg->x,
                                          cfg->y, cfg->w, cfg->h);
    }
    pthread_mutex_unlock(&ch->lock);
    return ret;
}

/* OEM: the 20 byte record is cleared first; an uncreated channel answers 0 with
 * that all-zero record. */
int IMP_Encoder_GetChnCrop(int channel, IMPEncoderCropCfg *cfg)
{
    P2EncoderChannel *ch;
    int ret = 0;

    if (!p2_valid_channel(channel) || !cfg)
        return -1;
#if defined(P2_T30_NATIVE)
    if (channel >= 6)
        return -1;
#endif
    memset(cfg, 0, sizeof(*cfg));
    EncoderInit();
    ch = &p2_channels[channel];
    pthread_mutex_lock(&ch->lock);
#if defined(P2_T30_NATIVE)
    if (ch->created && ch->codec_type == IMP_ENC_TYPE_HEVC && ch->h265_crop_set) {
        cfg->x = ch->h265_crop[0];
        cfg->y = ch->h265_crop[1];
        cfg->w = ch->h265_crop[2];
        cfg->h = ch->h265_crop[3];
    }
#endif
    if (ch->created && ch->codec_type == IMP_ENC_TYPE_AVC && ch->codec) {
        int en = 0;
        uint32_t x = 0, y = 0, w = 0, h = 0;

        ret = AL_Codec_Encode_GetCrop(ch->codec, &en, &x, &y, &w, &h);
        if (ret == 0) {
            cfg->enable = en != 0;
            cfg->x = x; cfg->y = y; cfg->w = w; cfg->h = h;
        }
    }
    pthread_mutex_unlock(&ch->lock);
    return ret;
}
#endif

#if defined(PLATFORM_T30) && !defined(PLATFORM_T23)
/* ---- vendor channel bookkeeping, T20/T21 (gap work 2026-10-10) -----------
 * Disassembly of libimp T21 1.0.33 and T20/T10 3.12.0 (identical build for
 * both): every function below reads or writes the 0x908 (T21) / 0x810 (T20)
 * byte channel record; channel >= 6 is -1 there (OpenIMP keeps its own
 * channel limit).  "created" is the vendor state word 1 (set by CreateChn). */

/* OEM: copies the three words {enable, frmUsedMode, frmUsedTimes} into the channel record; the channel thread reads
 * them for every frame (src/frm_used.h, p2_used_pick).  Valid before CreateChn too, which then puts the words of its
 * attribute there. */
int IMP_Encoder_SetChnFrmUsedMode(int channel, const IMPEncoderAttrFrmUsed *attr)
{
    if (!p2_valid_channel(channel) || !attr)
        return -1;
    EncoderInit();
    pthread_mutex_lock(&p2_channels[channel].lock);
    p2_channels[channel].frm_used = *attr;
    pthread_mutex_unlock(&p2_channels[channel].lock);
    return 0;
}

int IMP_Encoder_GetChnFrmUsedMode(int channel, IMPEncoderAttrFrmUsed *attr)
{
    if (!p2_valid_channel(channel) || !attr)
        return -1;
    EncoderInit();
    pthread_mutex_lock(&p2_channels[channel].lock);
    *attr = p2_channels[channel].frm_used;
    pthread_mutex_unlock(&p2_channels[channel].lock);
    return 0;
}

/* OEM: a flag in the channel record, settable only while the channel is not
 * created (-1 afterwards).  CreateChn hands it to the encoder (i264e parameter
 * 0x72): T10/T20 build, the per-picture ROI of src/fisheye (OEM
 * i264e_icodec_enc); T21 builds the same table, which the T21 hardware path never
 * reads (docs/T21_FISHEYE.md); the other builds keep it as a stored flag. */
int IMP_Encoder_SetFisheyeEnableStatus(int channel, int enable)
{
    int ret = -1;

    if (!p2_valid_channel(channel))
        return -1;
#if defined(PLATFORM_T21) && !defined(PLATFORM_T20)
    if (channel >= P2_T21_VENDOR_CHANNELS)
        return -1;
#endif
    EncoderInit();
    pthread_mutex_lock(&p2_channels[channel].lock);
    if (!p2_channels[channel].created) {
        p2_channels[channel].fisheye = enable != 0;
        ret = 0;
    }
    pthread_mutex_unlock(&p2_channels[channel].lock);
    return ret;
}

int IMP_Encoder_GetFisheyeEnableStatus(int channel, int *enable)
{
    if (!p2_valid_channel(channel) || !enable)
        return -1;
#if defined(PLATFORM_T21) && !defined(PLATFORM_T20)
    if (channel >= P2_T21_VENDOR_CHANNELS)
        return -1;
#endif
    EncoderInit();
    pthread_mutex_lock(&p2_channels[channel].lock);
    *enable = p2_channels[channel].fisheye != 0;
    pthread_mutex_unlock(&p2_channels[channel].lock);
    return 0;
}

/* OEM GetGOPSize: reads i264e parameter 7 of a created channel (the GOP
 * length the encoder runs with).  T21: an idle channel answers 0 and leaves
 * *cfg alone; T20: an idle channel is -1. */
int IMP_Encoder_GetGOPSize(int channel, IMPEncoderGOPSizeCfg *cfg)
{
    int ret = 0;

    if (!p2_valid_channel(channel) || !cfg)
        return -1;
    EncoderInit();
    pthread_mutex_lock(&p2_channels[channel].lock);
    if (p2_channels[channel].created) {
#if defined(PLATFORM_T30)
        /* T30 1.0.5, T20 3.12.0, T21 1.0.33: i264e_reconfig_gop_get / i265e
         * parameter 7, the GOP the glue handed over (rounded up to the rate,
         * T30: in whole seconds, #367) */
        uint32_t g = 0;

        if (AL_Codec_Encode_GetGopLength(p2_channels[channel].codec, &g) == 0 && g)
            cfg->gopsize = (int)g;
        else
#endif
        cfg->gopsize = (int)p2_channels[channel].attr.rcAttr.maxGop;
    }
#if defined(PLATFORM_T20)
    else
        ret = -1;
#endif
    pthread_mutex_unlock(&p2_channels[channel].lock);
    return ret;
}

/* OEM SetChangeRef / GetChangeRef (i264e parameter 12) and
 * SetChnHSkipBlackEnhance (parameter 10, flag kept in the channel record):
 * only the OEM i264e reference-structure code reads them (HSkip modes,
 * docs/T23_EPRC.md).  The Helix path codes no HSkip structure, so the value
 * is kept and read back with the OEM return codes: an idle channel is -1
 * for SetChangeRef (T20: also for a started one), 0 for the black-enhance
 * call, and GetChangeRef of an idle channel is 0 (T20: -1). */
int IMP_Encoder_SetChangeRef(int channel, int enable)
{
    int ret = -1;

    if (!p2_valid_channel(channel))
        return -1;
    EncoderInit();
    pthread_mutex_lock(&p2_channels[channel].lock);
    if (p2_channels[channel].created) {
        p2_channels[channel].change_ref = enable != 0;
#if defined(PLATFORM_T20)
        /* i264e_change_ref_set: the rate controller's "change reference" flag
         * (the SMART controller codes an oversized IDR again), next picture */
        if (p2_channels[channel].codec)
            (void)AL_Codec_Encode_SetChangeRef(p2_channels[channel].codec, enable != 0);
#endif
        ret = 0;
    }
    pthread_mutex_unlock(&p2_channels[channel].lock);
    return ret;
}

int IMP_Encoder_GetChangeRef(int channel, int *enable)
{
    int ret = 0;

    if (!p2_valid_channel(channel) || !enable)
        return -1;
    EncoderInit();
    pthread_mutex_lock(&p2_channels[channel].lock);
#if defined(PLATFORM_T20)
    /* T20/T10 3.12.0 (0x4b220): created channel reads the i264e value */
    if (p2_channels[channel].created)
        *enable = p2_channels[channel].change_ref;
    else
        ret = -1;
#else
    /* T21 1.0.33 (0x48d90): idle channel answers 0; any other state logs
     * "unsupport to change ref channel" and fails, the stored value is
     * never returned (T30 1.0.5 has the same code) */
    if (p2_channels[channel].created) {
        IMP_LOG_ERR("Encoder", "%s:unsupport to change ref channel:%d",
                    __func__, channel);
        ret = -1;
    } else {
        *enable = 0;
    }
#endif
    pthread_mutex_unlock(&p2_channels[channel].lock);
    return ret;
}

#if defined(PLATFORM_T20)
/* OEM T20/T10 3.12.0 Set/GetChnDemask (0x49160, 0x492d8; the 3.9.0 library:
 * Set/GetChnH264Demask, same code): no created check.  The three words
 * {enable+isAutoMode, demaskCnt, demaskThresd} are the channel record's
 * attribute (CreateChn copies rcAttr.attrDemask in); enable 0 -> 1 sets the
 * channel's sharpness word to 0x80, enable 1 -> 0 gives the ISP the
 * application's sharpness back (IMP_ISP_Tuning_SetSharpness_internal(0x80, 0)).
 * The per-picture strategy is src/demask (p2_demask_after_picture). */
int IMP_Encoder_SetChnDemask(int channel, const IMPEncoderAttrDemask *attr)
{
    int restore;

    if (!p2_valid_channel(channel) || !attr)
        return -1;
    EncoderInit();
    pthread_mutex_lock(&p2_demask_isp_lock);
    pthread_mutex_lock(&p2_channels[channel].lock);
    restore = demask_set(&p2_channels[channel].demask, attr->enable, attr->isAutoMode,
                         attr->demaskCnt, attr->demaskThresd);
    p2_channels[channel].attr.rcAttr.attrDemask = *attr;
    pthread_mutex_unlock(&p2_channels[channel].lock);
    if (restore)
        (void)IMP_ISP_Tuning_SetSharpness_internal(0x80u, 0);
    pthread_mutex_unlock(&p2_demask_isp_lock);
    return 0;
}

int IMP_Encoder_GetChnDemask(int channel, IMPEncoderAttrDemask *attr)
{
    if (!p2_valid_channel(channel) || !attr)
        return -1;
    EncoderInit();
    pthread_mutex_lock(&p2_channels[channel].lock);
    *attr = p2_channels[channel].attr.rcAttr.attrDemask;
    pthread_mutex_unlock(&p2_channels[channel].lock);
    return 0;
}

/* The 3.9.0 libimp exports the same functions as IMP_Encoder_Set/GetChnH264Demask
 * (0x5d458 / 0x5d5e0 there, byte for byte the ChnDemask code with a 7-channel
 * table), with the same {enable, isAutoMode, demaskCnt, demaskThresd} attribute. */
int IMP_Encoder_SetChnH264Demask(int channel, const IMPEncoderAttrDemask *attr)
    __attribute__((alias("IMP_Encoder_SetChnDemask")));
int IMP_Encoder_GetChnH264Demask(int channel, IMPEncoderAttrDemask *attr)
    __attribute__((alias("IMP_Encoder_GetChnDemask")));
#endif

int IMP_Encoder_SetChnHSkipBlackEnhance(int channel, const int enable)
{
    if (!p2_valid_channel(channel))
        return -1;
    EncoderInit();
    pthread_mutex_lock(&p2_channels[channel].lock);
    if (p2_channels[channel].created) {
        p2_channels[channel].attr.rcAttr.attrHSkip.hSkipAttr.bBlackEnhance =
            enable != 0;
#if defined(P2_T30_NATIVE)
        /* i264e_reconfig_black_enhance_set writes the staging black word (E+0x9161c) */
        p2_channels[channel].hs_staged.bBlackEnhance = enable != 0;
#endif
#if defined(PLATFORM_T20) || defined(PLATFORM_T21) || defined(P2_T30_NATIVE)
        /* i264e_reconfig_black_enhance_set (applied by i264e_reconfig at the next
         * picture, not only at an IDR): drop-able pictures coded as all-skip slices */
        if (p2_channels[channel].codec) {
            const IMPEncoderAttrHSkip *hs =
                &p2_channels[channel].attr.rcAttr.attrHSkip.hSkipAttr;

            (void)AL_Codec_Encode_SetHSkip(p2_channels[channel].codec,
                                           (uint32_t)hs->skipType, (uint32_t)hs->m,
                                           (uint32_t)hs->n, hs->bEnableScenecut,
                                           hs->bBlackEnhance);
        }
#endif
    }
    pthread_mutex_unlock(&p2_channels[channel].lock);
    return 0;
}

#if defined(PLATFORM_T20)
/* T20 3.12.0 (and its T10 branch) IMP_Encoder_SetChnRcTrigLevel (0x48528 ->
 * i264e_reconfig_rc_trig_set): channel >= 6 is -1; a created H.264 channel
 * hands {float level, int mode} to its i264e, which stores the raw pair in
 * the controller parameters [260] (trigger level) and [264] (new max QP) and
 * restarts the controller at the next IDR; an idle or H.265 channel
 * returns 0.  The OEM controller lifts the QP cap from the application's
 * max QP to the new max QP (default 51) while a GOP uses more than level
 * (default 3.0) times its budget, so IMP_Encoder_SetChnAttrRcMode's maxQp
 * alone does not cap a starved stream; mode = maxQp does.  OpenIMP
 * clamps mode to 1..51 and not below the max QP. */
int IMP_Encoder_SetChnRcTrigLevel(int channel, float level, int mode)
{
    P2EncoderChannel *ch;

    if (channel < 0 || channel >= 6 || channel >= P2_MAX_CHANNELS)
        return -1;
    EncoderInit();
    ch = &p2_channels[channel];
    pthread_mutex_lock(&ch->lock);
    if (ch->created && ch->codec && ch->codec_type == IMP_ENC_TYPE_AVC)
        (void)AL_Codec_Encode_SetRcTrig(ch->codec, level, mode);
    pthread_mutex_unlock(&ch->lock);
    return 0;
}
#endif

#if defined(PLATFORM_T21) && !defined(PLATFORM_T20)
/* T21 1.0.33 IMP_Encoder_SetChnRcTrigLevel (0x462cc -> i264e_reconfig_rc_trig_set
 * 0x2f420): channel >= 6 is -1, an idle channel 0; a created channel stores
 * {float level, int new max QP} at i264e +10336 / +10340 and flags a rate
 * control reconfiguration.  The T21 rate control here (eprc) has no
 * trigger yet, so the pair is kept with the stock checks (tracked with the
 * T20 NCU denoise work). */
static struct { float level; int mode; } p2_rc_trig[P2_MAX_CHANNELS];

int IMP_Encoder_SetChnRcTrigLevel(int channel, float level, int mode)
{
    if (channel < 0 || channel >= 6 || !p2_valid_channel(channel))
        return -1;
    EncoderInit();
    pthread_mutex_lock(&p2_channels[channel].lock);
    if (p2_channels[channel].created) {
        p2_rc_trig[channel].level = level;
        p2_rc_trig[channel].mode = mode;
    }
    pthread_mutex_unlock(&p2_channels[channel].lock);
    return 0;
}
#endif

#if defined(PLATFORM_T21) || (defined(PLATFORM_T30) && !defined(PLATFORM_T23))
/* T30 1.0.5 IMP_Encoder_EnableAllNCUDenoise (0xc8bc0) / DisableAllNCUDenoise (0xc8e08) have the
 * same code as the T20 / T10 3.12.0 and T21 ones below (no arguments; -1 unless
 * get_cpu_id() is 3..5 and get_ncu_params() holds a parameter set; Disable
 * additionally clears the per-channel flag, sleeps 2 x 100 ms and clears bit 0x400
 * of 0x13380040, only past those checks); the T30X b67 run: vendor -1 for both.
 * T21 1.0.33 IMP_Encoder_Enable/DisableAllNCUDenoise (0x4c6a0): the NCU
 * denoise exists for CPU ids 3..5 only; on a T21 both log and return -1.
 * T20 / T10 3.12.0 (0x4e000 / 0x4e1cc) do have it, and return -1 as well
 * unless get_ncu_params() (0x55638) holds the NCU parameter set (loaded by
 * init_ncu_params() from IMP_ISP_AddSensor out of /etc/sensor/<sensor>_nd.bin,
 * not from the tuning bin; interpolated per gain by refresh_ncu_params).  No
 * T10/T20 camera image ships such a file, so the vendor returns -1 there too
 * (vendor no-op, matched; issue #629).  With it
 * Enable sets bit 0x400 of the NCU register 0x13380040 (/dev/mem, regrw),
 * sleeps 200 ms and, per created H.264 channel, clears its two denoise
 * buffers and sets +2004; do_channel_process_h264e (0x412fc) then loads the
 * parameter set once and hands the i264e job a denoise reference buffer
 * (job fields 964..976).  Those are fields of the vendor's own i264e job;
 * the Helix command list built here has no counterpart that is known, and a
 * register write alone would not change the encoder.  So this is an API stub
 * by design: -1 (logged), not a fake 0 (openimp issue #144). */
static int p2_ncu_denoise_unsupported(const char *fn)
{
#if defined(PLATFORM_T20)
    IMP_LOG_ERR("Encoder", "%s: NCU denoise is not implemented in OpenIMP for T20/T10 (API stub by design, issue #144)", fn);
#else
    IMP_LOG_ERR("Encoder", "%s: this CPU has no NCU denoise", fn);
#endif
    return -1;
}

int IMP_Encoder_EnableAllNCUDenoise(void)
{
    return p2_ncu_denoise_unsupported(__func__);
}

int IMP_Encoder_DisableAllNCUDenoise(void)
{
    return p2_ncu_denoise_unsupported(__func__);
}
#endif

#if !defined(PLATFORM_T21)
/* ---- T30 1.0.5 only (gap work 2026-10-10) --------------------------------
 * OEM IMP_Encoder_SetPoolSize (0xb45b0): logs, stores a size > 0 in a global
 * for the next EncoderInit and returns 0, otherwise -1.  T30: the size of
 * the shared Helix bitstream buffer ("vpuBs", src/t30/helix_bitstream.c)
 * that the next IMP_System_Init allocates (#697). */
#if defined(PLATFORM_T30) && !defined(PLATFORM_T23)
#include "t30/helix_bitstream.h"
#else
static int p2_pool_size;
#endif

int IMP_Encoder_SetPoolSize(int size)
{
    if (size <= 0)
        return -1;
#if defined(PLATFORM_T30) && !defined(PLATFORM_T23)
    OpenIMP_HelixBitstream_SetPoolSize((uint32_t)size);
#else
    p2_pool_size = size;
#endif
    return 0;
}

/* OEM IMP_Encoder_SetChnRcTrigLevel (0xb1994): a created H.264 channel
 * hands {float level, int mode} to its i264e (parameter 4: the trigger of
 * the OEM re-encode rate control); an idle channel or an H.265 one returns
 * 0 without doing anything; channel >= 6 is -1.  The Helix rate control has
 * no such trigger, so the pair is only kept (the OEM has no getter). */
static struct { float level; int mode; } p2_rc_trig[P2_MAX_CHANNELS];

int IMP_Encoder_SetChnRcTrigLevel(int channel, float level, int mode)
{
    if (!p2_valid_channel(channel))
        return -1;
    EncoderInit();
    pthread_mutex_lock(&p2_channels[channel].lock);
    if (p2_channels[channel].created) {
        p2_rc_trig[channel].level = level;
        p2_rc_trig[channel].mode = mode;
    }
    pthread_mutex_unlock(&p2_channels[channel].lock);
    return 0;
}
#endif /* !PLATFORM_T21 */
#endif

int IMP_Encoder_SetMbRC(int channel, int enabled)
{
    P2EncoderChannel *ch = p2_legacy_config_channel(channel);

    if (!ch || (enabled != 0 && enabled != 1))
        return -1;
    pthread_mutex_lock(&ch->lock);
    ch->macroblock_rate_control = enabled;
#if defined(PLATFORM_T23)
    if (openimp_t23_enc_push_mbrc(ch->codec, ch->codec_type, enabled) != 0) {
        pthread_mutex_unlock(&ch->lock);
        return -1;
    }
#endif
#if defined(PLATFORM_T23) || defined(PLATFORM_T21)
    /* the native Helix encoder: eprc macroblock rate control
     * (docs/T23_EPRC.md); T20/T10: the macroblock QP table of the OEM T20
     * controller (src/rc_t20), which the OEM switches with i264e
     * parameter 11; the T10 controller has none */
    if (ch->codec)
        (void)AL_Codec_Encode_SetMbRC(ch->codec, enabled);
#endif
    pthread_mutex_unlock(&ch->lock);
    return 0;
}

int IMP_Encoder_GetMbRC(int channel, int *enabled)
{
    P2EncoderChannel *ch = p2_legacy_config_channel(channel);

    if (!ch || !enabled)
        return -1;
    pthread_mutex_lock(&ch->lock);
    *enabled = ch->macroblock_rate_control;
    pthread_mutex_unlock(&ch->lock);
    return 0;
}

int IMP_Encoder_SetSuperFrameCfg(int channel,
                                const IMPEncoderSuperFrmCfg *config)
{
#if defined(P2_SUPERFRM_EPRC)
    return p2_superframe_set(channel, config);
#else
    P2EncoderChannel *ch = p2_legacy_config_channel(channel);

    if (!ch || !config)
        return -1;
    /* T20/T10: the super-frame re-encode of the OEM controller (src/rc_t20,
     * src/rc_t10; OEM i264e parameter 13 -> its I/P thresholds).  It has
     * no frame discard. */
    if (config->superFrmMode != IMP_RC_SUPERFRM_NONE &&
        config->superFrmMode != IMP_RC_SUPERFRM_REENCODE)
        return -1;
    pthread_mutex_lock(&ch->lock);
    ch->superframe = *config;
    if (ch->codec && ch->codec_type == IMP_ENC_TYPE_AVC)
        (void)AL_Codec_Encode_SetSuperFrame(
            ch->codec,
            config->superFrmMode == IMP_RC_SUPERFRM_NONE
                ? P2_HW_SUPERFRM_NONE : P2_HW_SUPERFRM_REENCODE,
            config->superIFrmBitsThr, config->superPFrmBitsThr);
    pthread_mutex_unlock(&ch->lock);
    return 0;
#endif /* !P2_SUPERFRM_EPRC */
}

int IMP_Encoder_GetSuperFrameCfg(int channel,
                                IMPEncoderSuperFrmCfg *config)
{
#if defined(P2_SUPERFRM_EPRC)
    return p2_superframe_get(channel, config);
#else
    P2EncoderChannel *ch = p2_legacy_config_channel(channel);

    if (!ch || !config)
        return -1;
    pthread_mutex_lock(&ch->lock);
    *config = ch->superframe;
    pthread_mutex_unlock(&ch->lock);
    return 0;
#endif
}

#if defined(PLATFORM_T21)
/* T10/T20 (libimp 3.12.0, one binary; SetH264TransCfg 0x4b8d4, GetH264TransCfg 0x4ba7c; camera A/B on T10 and T20, docs/T21_H264TRANS.md): the same
 * i264e call, so Set is the T21 semantics below (raw value, coded clamped to -12..12 from the next IDR picture on), but the T10/T20 Get never
 * shows the offset: it zeroes the 144-byte structure, sets intraTransMode and interTransMode to 1 and returns 0 (also while the PPS carries
 * an offset).  A channel that is not created crashes the vendor library on T10/T20; OpenIMP answers as the T21.
 *
 * Vendor T21 libimp 1.0.33 (SetH264TransCfg 0x493dc, GetH264TransCfg 0x4957c, i264e_reconfig_trans_set, i264e_idr_reconfig;
 * camera A/B in docs/T21_H264TRANS.md): a channel number outside the table or a NULL pointer is -1.  Of an H.264 channel
 * that exists, Set hands the raw value to the encoder (no range check, 0); the next IDR picture codes it, clamped to
 * -12..12, in both chroma_qp_index_offset fields of the PPS and in the command list.  Get returns the offset the encoder
 * codes with NOW (a Set shows only after the next IDR picture), 0 on success.  Any other channel (not created, destroyed,
 * JPEG): Set does nothing and returns 0, Get returns 0 with the structure zeroed.  (The vendor indexes its channel table
 * with a negative number without a check and answers 0; OpenIMP says -1.) */
int IMP_Encoder_SetH264TransCfg(int channel,
                               const IMPEncoderH264TransCfg *config)
{
    P2EncoderChannel *ch;
    int ret = 0;

    if (!p2_valid_channel(channel) || channel >= P2_T21_VENDOR_CHANNELS || !config)
        return -1;
    EncoderInit();
    ch = &p2_channels[channel];
    pthread_mutex_lock(&ch->lock);
    if (ch->created && ch->codec && ch->codec_type == IMP_ENC_TYPE_AVC &&
        AL_Codec_Encode_SetChromaQpOffset(ch->codec,
                                          config->chroma_qp_index_offset) != 0)
        ret = -1;
    pthread_mutex_unlock(&ch->lock);
    return ret;
}

int IMP_Encoder_GetH264TransCfg(int channel,
                               IMPEncoderH264TransCfg *config)
{
#if defined(PLATFORM_T20)
    if (!p2_valid_channel(channel) || channel >= P2_T21_VENDOR_CHANNELS || !config)
        return -1;
    memset(config, 0, sizeof(*config));
    config->intraTransMode = 1;
    config->interTransMode = 1;
    return 0;
#else
    P2EncoderChannel *ch;
    int ret = 0, offset = 0;

    if (!p2_valid_channel(channel) || channel >= P2_T21_VENDOR_CHANNELS || !config)
        return -1;
    EncoderInit();
    ch = &p2_channels[channel];
    memset(config, 0, sizeof(*config));
    pthread_mutex_lock(&ch->lock);
    if (ch->created && ch->codec && ch->codec_type == IMP_ENC_TYPE_AVC) {
        if (AL_Codec_Encode_GetChromaQpOffset(ch->codec, &offset) == 0)
            config->chroma_qp_index_offset = offset;
        else
            ret = -1;
    }
    pthread_mutex_unlock(&ch->lock);
    return ret;
#endif
}

#else
int IMP_Encoder_SetH264TransCfg(int channel,
                               const IMPEncoderH264TransCfg *config)
{
    P2EncoderChannel *ch = p2_legacy_config_channel(channel);

    if (!ch || !config || config->chroma_qp_index_offset < -12 ||
        config->chroma_qp_index_offset > 12)
        return -1;
#if !defined(PLATFORM_T23) && !defined(PLATFORM_T21)
    /* T30: the chroma QP offset register is not known (the PPS alone
     * would shift the colours) */
    if (config->chroma_qp_index_offset != 0)
        return -1;
#endif
    pthread_mutex_lock(&ch->lock);
    /* T20/T21/T23 (OEM i264e_reconfig_trans_set): from the next IDR on in the
     * PPS and the command list's chroma QP offset (0x40120) together; the
     * T10 has no such register and keeps 0 */
    if (ch->codec && ch->codec_type == IMP_ENC_TYPE_AVC &&
        AL_Codec_Encode_SetChromaQpOffset(
            ch->codec, config->chroma_qp_index_offset) != 0) {
        pthread_mutex_unlock(&ch->lock);
        return -1;
    }
    ch->h264_transform = *config;
#if defined(PLATFORM_T23)
    if (openimp_t23_enc_push_h264trans(ch->codec, ch->codec_type,
                                       config) != 0) {
        pthread_mutex_unlock(&ch->lock);
        return -1;
    }
#endif
    pthread_mutex_unlock(&ch->lock);
    return 0;
}

int IMP_Encoder_GetH264TransCfg(int channel,
                               IMPEncoderH264TransCfg *config)
{
    P2EncoderChannel *ch = p2_legacy_config_channel(channel);

    if (!ch || !config)
        return -1;
    pthread_mutex_lock(&ch->lock);
    *config = ch->h264_transform;
    pthread_mutex_unlock(&ch->lock);
    return 0;
}

#endif /* T21 */

int IMP_Encoder_SetH265TransCfg(int channel,
                               const IMPEncoderH265TransCfg *config)
{
#if defined(P2_T30_NATIVE)
    /* Vendor T30 libimp 1.0.5 (0xc5688, #399): channel below 6, a pointer;
     * an H.265 channel hands {cb, cr} to i265e (set_param 0xe,
     * I265eReconfig::setTrans: no range check, coded from the next IDR on),
     * every other channel returns 0 and does nothing. */
    {
        P2EncoderChannel *ch;
        int ret = 0;

        if (!p2_valid_channel(channel) || channel >= 6 ||
            !config)
            return -1;
        EncoderInit();
        ch = &p2_channels[channel];
        pthread_mutex_lock(&ch->lock);
        if (ch->created && ch->codec && ch->codec_type == IMP_ENC_TYPE_HEVC &&
            AL_Codec_Encode_SetH265ChromaQp(ch->codec,
                                            config->chroma_cr_qp_offset,
                                            config->chroma_cb_qp_offset) != 0)
            ret = -1;
        pthread_mutex_unlock(&ch->lock);
        return ret;
    }
#elif defined(PLATFORM_T21) || defined(PLATFORM_T30)
    /* Vendor T21 libimp (1.0.33, disassembled): channel number and pointer
     * are checked, nothing else happens (no range check, nothing stored);
     * T21 has no HEVC encoder.  T30 1.0.5 (0xc5688): the same for every
     * channel that is not an H.265 channel, and OpenIMP's T30 has none */
    if (!p2_valid_channel(channel) || !config)
        return -1;
    return 0;
#elif defined(PLATFORM_T23)
    /* Vendor T23 libimp 1.3.0 (0x57ce0): channel below 9 and a non-NULL
     * pointer return 0 and nothing else - no range check, no state; the
     * chroma QP offsets are dropped and the getter reads zeros. */
    return (channel >= 0 && channel < 9 && config) ? 0 : -1;
#else
    P2EncoderChannel *ch = p2_legacy_config_channel(channel);

    if (!ch || !config || config->chroma_cr_qp_offset < -12 ||
        config->chroma_cr_qp_offset > 12 ||
        config->chroma_cb_qp_offset < -12 ||
        config->chroma_cb_qp_offset > 12)
        return -1;
    pthread_mutex_lock(&ch->lock);
    ch->h265_transform = *config;
    pthread_mutex_unlock(&ch->lock);
    return 0;
#endif
}

int IMP_Encoder_GetH265TransCfg(int channel,
                               IMPEncoderH265TransCfg *config)
{
#if defined(P2_T30_NATIVE)
    /* Vendor T30 libimp 1.0.5 (0xc585c, #399): zeroes the 8 bytes; an H.265
     * channel then reads what i265e codes with now (I265eReconfig::getTrans:
     * the PPS offsets, default -3 / -3; a Set shows after the next IDR). */
    {
        P2EncoderChannel *ch;
        int ret = 0, cr = 0, cb = 0;

        if (!p2_valid_channel(channel) || channel >= 6 ||
            !config)
            return -1;
        EncoderInit();
        ch = &p2_channels[channel];
        memset(config, 0, sizeof(*config));
        pthread_mutex_lock(&ch->lock);
        if (ch->created && ch->codec && ch->codec_type == IMP_ENC_TYPE_HEVC) {
            if (AL_Codec_Encode_GetH265ChromaQp(ch->codec, &cr, &cb) == 0) {
                config->chroma_cr_qp_offset = cr;
                config->chroma_cb_qp_offset = cb;
            } else {
                ret = -1;
            }
        }
        pthread_mutex_unlock(&ch->lock);
        return ret;
    }
#elif defined(PLATFORM_T21) || defined(PLATFORM_T30)
    /* Vendor T21: clears the 8 bytes and returns 0; T30 1.0.5 (0xc585c)
     * does that for every channel below 6 that is not an H.265 channel */
    if (!p2_valid_channel(channel) || !config)
        return -1;
    memset(config, 0, sizeof(*config));
    return 0;
#elif defined(PLATFORM_T23)
    /* Vendor T23 (0x57dd8): zero-fills the 8-byte struct, see Set */
    if (channel < 0 || channel >= 9 || !config)
        return -1;
    memset(config, 0, sizeof(*config));
    return 0;
#else
    P2EncoderChannel *ch = p2_legacy_config_channel(channel);

    if (!ch || !config)
        return -1;
    pthread_mutex_lock(&ch->lock);
    *config = ch->h265_transform;
    pthread_mutex_unlock(&ch->lock);
    return 0;
#endif
}

int IMP_Encoder_SetQpgMode(int channel, const IMPEncoderQpgMode *mode)
{
#if defined(PLATFORM_T21)
    /* Vendor T21 libimp (1.0.33, disassembled): channel number and pointer
     * are checked; a channel that does not exist answers 0; the 4-byte mode
     * goes to i264e parameter 15 without a range check, is kept for the
     * next IDR and read back by Get.  Nothing in the library reads the
     * stored mode (ratecontrol_init clears the active copy), so keeping it
     * is all there is to do. */
    P2EncoderChannel *ch;

    if (!p2_valid_channel(channel) || !mode)
        return -1;
    ch = &p2_channels[channel];
    if (!ch->created)
        return 0;
    pthread_mutex_lock(&ch->lock);
    ch->qpg_mode = *mode;
    pthread_mutex_unlock(&ch->lock);
    return 0;
#else
    P2EncoderChannel *ch = p2_legacy_config_channel(channel);

    if (!ch || !mode || *mode < ENC_QPG_CLOSE || *mode > ENC_QPG_SASM_TAB)
        return -1;
    pthread_mutex_lock(&ch->lock);
    ch->qpg_mode = *mode;
#if defined(PLATFORM_T23)
    if (openimp_t23_enc_push_qpgmode(ch->codec, ch->codec_type, mode) != 0) {
        pthread_mutex_unlock(&ch->lock);
        return -1;
    }
#endif
    pthread_mutex_unlock(&ch->lock);
    return 0;
#endif
}

int IMP_Encoder_GetQpgMode(int channel, IMPEncoderQpgMode *mode)
{
#if defined(PLATFORM_T21)
    P2EncoderChannel *ch;

    if (!p2_valid_channel(channel) || !mode)
        return -1;
    ch = &p2_channels[channel];
    if (!ch->created)
        return 0;               /* vendor: nothing written */
    pthread_mutex_lock(&ch->lock);
    *mode = ch->qpg_mode;
    pthread_mutex_unlock(&ch->lock);
    return 0;
#else
    P2EncoderChannel *ch = p2_legacy_config_channel(channel);

    if (!ch || !mode)
        return -1;
    pthread_mutex_lock(&ch->lock);
    *mode = ch->qpg_mode;
    pthread_mutex_unlock(&ch->lock);
    return 0;
#endif
}
#endif

#if defined(PLATFORM_T40)
/* Vendor T40 1.3.1 (0x6bd44 / 0x6be40): a flag in the channel record, settable
 * only while the channel is not created (-1 afterwards); valid channels are
 * 0..12.  CreateChn hands it to the encoder: the vendor luma watermark on I
 * pictures (src/watermark, codec-t40.c avpu_watermark). */
int IMP_Encoder_SetFisheyeEnableStatus(int channel, int enable)
{
    int ret = -1;

    if (!p2_valid_channel(channel))
        return -1;
    EncoderInit();
    pthread_mutex_lock(&p2_channels[channel].lock);
    if (!p2_channels[channel].created) {
        p2_channels[channel].fisheye = enable != 0;
        ret = 0;
    }
    pthread_mutex_unlock(&p2_channels[channel].lock);
    return ret;
}

int IMP_Encoder_GetFisheyeEnableStatus(int channel, int *enable)
{
    if (!p2_valid_channel(channel) || !enable)
        return -1;
    EncoderInit();
    pthread_mutex_lock(&p2_channels[channel].lock);
    *enable = p2_channels[channel].fisheye != 0;
    pthread_mutex_unlock(&p2_channels[channel].lock);
    return 0;
}
#endif

/* libimp returns the channel's encoder device fd, readable when a stream
 * is ready.  OpenIMP encodes in PollingStream, so the first GetFd starts a
 * pump thread that polls the channel and makes a pipe readable while a
 * stream waits for GetStream (the pipe is cleared by ReleaseStream and
 * FlushStream).  Channels without GetFd are unchanged. */
int IMP_Encoder_GetFd(int channel)
{
    P2EncoderChannel *ch;
    int fds[2];
    int i;

    /* T41 1.2.6 0x93e8: channel >= 8 0x80040001 (0x9458), not created
     * 0x80040008 (0x94ec) */
    if (!p2_valid_channel(channel))
        return P2_EC_CHN;
    EncoderInit();
    ch = &p2_channels[channel];
    pthread_mutex_lock(&ch->lock);
    while (ch->evt_stopping || ch->evt_block)
        pthread_cond_wait(&ch->poll_idle, &ch->lock);
    if (!ch->created) {
        pthread_mutex_unlock(&ch->lock);
        IMP_LOG_LIMITED(LOG_ERR, "Encoder",
                        "GetFd(%d): channel not created", channel);
        return P2_EC_NOCHN;
    }

    if (ch->evt_open) {
        int fd = ch->evt_rd;

        pthread_mutex_unlock(&ch->lock);
        return fd;
    }
    if (pipe(fds) != 0) {
        pthread_mutex_unlock(&ch->lock);
        return -1;
    }
    for (i = 0; i < 2; i++) {
        fcntl(fds[i], F_SETFL, fcntl(fds[i], F_GETFL) | O_NONBLOCK);
        fcntl(fds[i], F_SETFD, FD_CLOEXEC);
    }
    ch->evt_rd = fds[0];
    ch->evt_wr = fds[1];
    ch->evt_signaled = 0;
    __atomic_store_n(&ch->pump_run, 1, __ATOMIC_RELEASE);
    if (pthread_create(&ch->pump, NULL, p2_fd_pump, ch) != 0) {
        __atomic_store_n(&ch->pump_run, 0, __ATOMIC_RELEASE);
        close(fds[0]);
        close(fds[1]);
        pthread_mutex_unlock(&ch->lock);
        return -1;
    }
    ch->evt_open = 1;
    pthread_mutex_unlock(&ch->lock);
    return fds[0];
}

#if defined(PLATFORM_T23)
/* The stock module-level settings (IMP_Encoder_SetMultiSectionMode) are refused once EncoderInit has run. */
int openimp_t23_p2_initialized(void)
{
    return p2_initialized;
}

/* T23 encoder extras (src/t23/openimp_t23_encoder.c) run `fn` on a view of
 * the channel with the channel lock held, so the codec cannot go away. */
int openimp_t23_p2_call(int channel, OpenIMPT23P2Fn fn, void *arg)
{
    P2EncoderChannel *ch;
    OpenIMPT23P2View view;
    int ret;

    if (!p2_valid_channel(channel) || !fn)
        return -1;
    EncoderInit();
    ch = &p2_channels[channel];
    pthread_mutex_lock(&ch->lock);
    view.created = ch->created;
    view.receiving = ch->receiving;
    view.codec_type = ch->codec_type;
    view.codec = ch->codec;
    view.attr = &ch->attr;
    ret = fn(&view, arg);
    pthread_mutex_unlock(&ch->lock);
    return ret;
}
#endif

#if defined(PLATFORM_T40) || defined(PLATFORM_T41)
/*
 * Unbound ("input YUV") encoder, vendor T40 1.3.1 / T41 1.2.6
 * IMP_Encoder_YuvInit/YuvEncode/YuvExit (disassembly of the static
 * libimp.a, T41 1.2.5 imp_encoder.c.o 0xb7d0..0xbd54):
 *
 *  - YuvInit refuses a width that is not a multiple of 16 or a height that
 *    is not a multiple of 8 (-1), mallocs a codec parameter block, fills it
 *    from IMPEncoderYuvIn (rates in kbit/s * 1000, JPEG: initQp for every
 *    QP) and creates a standalone AL codec; no encoder channel is used.
 *  - YuvEncode builds an NV12 frame record from the caller's IMPFrameInfo
 *    (phyAddr/virAddr; width/height of the handle), runs Process, waits for
 *    the stream, copies every NAL section to encOut->outAddr (the caller's
 *    buffer; the vendor checks no capacity) and returns the AU length in
 *    encOut->outLen.
 *  - YuvExit destroys the codec and frees the handle; NULL is -1.
 *
 * OpenIMP runs the same codec (codec-t40.c) through a hidden encoder slot
 * behind the public channels, so rate control, GOP and the AVPU/JPEG
 * backends are exactly those of a bound channel.  Beyond the vendor: a
 * non-zero encOut->outLen on entry is taken as the capacity of outAddr and
 * an AU that does not fit fails instead of overrunning the buffer; a frame
 * whose chroma plane follows a luma plane of exactly width * height bytes
 * (height not a multiple of 16) is restaged into the 16-line layout the
 * AVPU reads; a frame outside rmem is copied into rmem.
 */
#define P2_YUV_MAGIC 0x59555645u        /* "EVUY" */

/* t4x_unbound.c (weak: the encoder host tests link without it) */
extern void *IMP_Encoder_VbmAlloc(uint32_t size, uint32_t align)
    __attribute__((weak));
extern void IMP_Encoder_VbmFree(void *vaddr) __attribute__((weak));
extern intptr_t IMP_Encoder_VbmV2P(intptr_t vaddr) __attribute__((weak));
extern intptr_t IMP_Encoder_VbmP2V(intptr_t paddr) __attribute__((weak));
#if defined(PLATFORM_T41)
extern int IMP_Encoder_InputJpege(uint8_t *src, uint8_t *dst, int src_w,
                                  int src_h, int q, int *stream_length)
    __attribute__((weak));
#endif

typedef struct {
    uint32_t magic;
    int slot;                           /* p2_channels index */
    uint32_t width;
    uint32_t height;
    int codec_type;
    void *staging;                      /* rmem copy, see p2_yuv_source */
    uint32_t staging_phys;
    uint32_t staging_size;
} P2YuvEncoder;

static pthread_mutex_t p2_yuv_lock = PTHREAD_MUTEX_INITIALIZER;

static int p2_yuv_claim_slot(void)
{
    int slot;

    pthread_mutex_lock(&p2_yuv_lock);
    for (slot = P2_MAX_CHANNELS; slot < P2_ALL_CHANNELS; slot++) {
        P2EncoderChannel *ch = &p2_channels[slot];

        pthread_mutex_lock(&ch->lock);
        if (!ch->created && !ch->yuv_claimed) {
            ch->yuv_claimed = 1;
            pthread_mutex_unlock(&ch->lock);
            pthread_mutex_unlock(&p2_yuv_lock);
            return slot;
        }
        pthread_mutex_unlock(&ch->lock);
    }
    pthread_mutex_unlock(&p2_yuv_lock);
    return -1;
}

static void p2_yuv_release_slot(int slot)
{
    P2EncoderChannel *ch = &p2_channels[slot];

    pthread_mutex_lock(&ch->lock);
    ch->yuv_claimed = 0;
    pthread_mutex_unlock(&ch->lock);
}

/* IMPEncoderYuvIn -> the channel attribute a bound channel would get */
static int p2_yuv_attr(IMPEncoderCHNAttr *attr, int width, int height,
                       const IMPEncoderYuvIn *in)
{
    IMPEncoderProfile profile;
    IMPEncoderRcMode mode = in->mode;
    int fps = in->frameRate ? in->frameRate : 25;
    int gop = in->gopLength ? in->gopLength : fps;
    int init_qp = in->initQp;

    switch (in->type) {
    case IMP_ENC_TYPE_AVC:
        profile = IMP_ENC_PROFILE_AVC_MAIN;     /* vendor: profile 77 */
        break;
    case IMP_ENC_TYPE_HEVC:
        profile = IMP_ENC_PROFILE_HEVC_MAIN;
        break;
    case IMP_ENC_TYPE_JPEG:
        profile = IMP_ENC_PROFILE_JPEG;
        mode = IMP_ENC_RC_MODE_FIXQP;
        break;
    default:
        IMP_LOG_ERR("Encoder", "YuvInit: unsupported encode type %d\n",
                    (int)in->type);
        return -1;
    }
    if (IMP_Encoder_SetDefaultParam(attr, profile, mode, width, height, fps, 1,
                                    gop, 2, init_qp,
                                    (int)in->targetBitrate) != 0)
        return -1;
    switch (attr->rcAttr.attrRcMode.rcMode) {
    case IMP_ENC_RC_MODE_FIXQP:
        if (in->type != IMP_ENC_TYPE_JPEG) {
            attr->rcAttr.attrRcMode.attrFixQp.iInitialQP =
                (int16_t)(init_qp > 0 ? init_qp : 30);
        }
        break;
    case IMP_ENC_RC_MODE_CBR: {
        IMPEncoderAttrCbr *cbr = &attr->rcAttr.attrRcMode.attrCbr;

        if (in->minQp)
            cbr->iMinQP = (int16_t)in->minQp;
        if (in->maxQp)
            cbr->iMaxQP = (int16_t)in->maxQp;
        if (in->maxPictureSize)
            cbr->uMaxPictureSize = in->maxPictureSize;
        break;
    }
    default: {
        IMPEncoderAttrVbr *vbr = &attr->rcAttr.attrRcMode.attrVbr;

        /* vendor: maxBitrate 0 -> the target (sw 16(s1)) */
        vbr->uMaxBitRate = in->maxBitrate ? in->maxBitrate : in->targetBitrate;
        if (in->minQp)
            vbr->iMinQP = (int16_t)in->minQp;
        if (in->maxQp)
            vbr->iMaxQP = (int16_t)in->maxQp;
        if (in->maxPictureSize)
            vbr->uMaxPictureSize = in->maxPictureSize;
        break;
    }
    }
    return 0;
}

int IMP_Encoder_YuvInit(void **h, int inWidth, int inHeight,
                        IMPEncoderYuvIn *encIn)
{
    IMPEncoderCHNAttr attr;
    P2YuvEncoder *encoder;
    int slot;

    if (!h || !encIn || inWidth <= 0 || inHeight <= 0 ||
        (inWidth & 0xf) || (inHeight & 0x7)) {
        IMP_LOG_ERR("Encoder", "YuvInit: width %d must be a multiple of 16, "
                    "height %d of 8\n", inWidth, inHeight);
        return -1;
    }
#if defined(PLATFORM_T41)
    /* vendor: IMP_Get_Info on userBuf_vaddr, failing for a buffer that is
     * not reserved memory (the stream itself is still copied to outAddr) */
    if (encIn->useUserBuf &&
        IMP_Encoder_VbmV2P((intptr_t)encIn->userBuf_vaddr) == 0) {
        IMP_LOG_ERR("Encoder", "YuvInit: userBuf 0x%08x is not VBM memory\n",
                    (unsigned int)encIn->userBuf_vaddr);
        return -1;
    }
#endif
    if (p2_yuv_attr(&attr, inWidth, inHeight, encIn) != 0)
        return -1;
    encoder = calloc(1, sizeof(*encoder));
    if (!encoder)
        return -1;
    EncoderInit();
    slot = p2_yuv_claim_slot();
    if (slot < 0) {
        IMP_LOG_ERR("Encoder", "YuvInit: all %d unbound encoders in use\n",
                    P2_YUV_SLOTS);
        free(encoder);
        return -1;
    }
    if (p2_create_chn(slot, &attr) != 0) {
        IMP_LOG_ERR("Encoder", "YuvInit: codec create %dx%d failed\n",
                    inWidth, inHeight);
        p2_yuv_release_slot(slot);
        free(encoder);
        return -1;
    }
    encoder->magic = P2_YUV_MAGIC;
    encoder->slot = slot;
    encoder->width = (uint32_t)inWidth;
    encoder->height = (uint32_t)inHeight;
    encoder->codec_type = (int)encIn->type;
    *h = encoder;
    return 0;
}

static P2YuvEncoder *p2_yuv_handle(void *h, const char *function)
{
    P2YuvEncoder *encoder = h;

    if (!encoder || encoder->magic != P2_YUV_MAGIC ||
        encoder->slot < P2_MAX_CHANNELS || encoder->slot >= P2_ALL_CHANNELS) {
        IMP_LOG_LIMITED(LOG_ERR, "Encoder", "%s: invalid handle %p",
                        function, h);
        return NULL;
    }
    return encoder;
}

/* The physical NV12 frame the codec reads: the caller's frame in place
 * when it is rmem in the AVPU layout (chroma after ALIGN16(height) luma
 * lines), else an rmem copy in that layout. */
static int p2_yuv_source(P2YuvEncoder *encoder, const IMPFrameInfo *frame,
                         uint32_t *physical, uint32_t *virt, uint32_t *size)
{
    uint32_t width = encoder->width;
    uint32_t height = encoder->height;
    uint32_t lines = (height + 15u) & ~15u;
    uint32_t aligned_size = width * lines * 3u / 2u;
    uint32_t packed_size = width * height * 3u / 2u;
    uint8_t *src = (uint8_t *)(uintptr_t)frame->virAddr;
    uint32_t phys = frame->phyAddr;
    int packed;

    if (!src && phys)
        src = (uint8_t *)IMP_Encoder_VbmP2V((intptr_t)phys);
    if (!phys && src)
        phys = (uint32_t)IMP_Encoder_VbmV2P((intptr_t)src);
    /* chroma right after width * height luma bytes (the vendor InputJpege
     * layout, what timps' rotate hands over) unless the frame is big
     * enough for the 16-line layout.  Size 0 (not set) is the 16-line
     * layout: the vendor never reads frame.size (T41 1.2.6 imp_encoder.c.o
     * 0xc084-0xc0c4, T40 1.3.1 0x8b28-0x8b78) and YuvInit fixes the source
     * height alignment to 16 (0xbe1c, T40 0x8978; #2384) */
    packed = lines != height && frame->size && frame->size < aligned_size;
    if (phys && src && !packed) {
        (void)DMA_RmemFlushCache(src, aligned_size, 1);
        *physical = phys;
        *virt = (uint32_t)(uintptr_t)src;
        *size = aligned_size;
        return 0;
    }
    if (!src)
        return -1;
    if (!encoder->staging) {
        encoder->staging = IMP_Encoder_VbmAlloc(aligned_size, 4096);
        if (!encoder->staging)
            return -1;
        encoder->staging_phys =
            (uint32_t)IMP_Encoder_VbmV2P((intptr_t)encoder->staging);
        encoder->staging_size = aligned_size;
    }
    memcpy(encoder->staging, src, (size_t)width * height);
    memset((uint8_t *)encoder->staging + (size_t)width * height,
           0x10, (size_t)width * (lines - height));
    memcpy((uint8_t *)encoder->staging + (size_t)width * lines,
           src + (packed ? (size_t)width * height : (size_t)width * lines),
           (size_t)width * height / 2u);
    memset((uint8_t *)encoder->staging + (size_t)width * lines +
               (size_t)width * height / 2u,
           0x80, (size_t)width * (lines - height) / 2u);
    (void)packed_size;
    (void)DMA_RmemFlushCache(encoder->staging, aligned_size, 1);
    *physical = encoder->staging_phys;
    *virt = (uint32_t)(uintptr_t)encoder->staging;
    *size = aligned_size;
    return 0;
}

int IMP_Encoder_YuvEncode(void *h, IMPFrameInfo frame,
                          IMPEncoderYuvOut *encOut)
{
    P2YuvEncoder *encoder = p2_yuv_handle(h, __func__);
    P2EncoderChannel *ch;
    P2HWStream *raw;
    void *stream = NULL;
    void *user = NULL;
    uint32_t physical, virt, size;
    uint32_t capacity;
    uint64_t deadline_us;
    int core_locked = 0;
    int result = -1;

    if (!encoder || !encOut || !encOut->outAddr)
        return -1;
    capacity = encOut->outLen;
    ch = &p2_channels[encoder->slot];
    pthread_mutex_lock(&ch->poll_serial);
    if (p2_yuv_source(encoder, &frame, &physical, &virt, &size) != 0) {
        IMP_LOG_LIMITED(LOG_ERR, "Encoder",
                        "YuvEncode: frame phys 0x%08x virt 0x%08x unusable",
                        (unsigned int)frame.phyAddr,
                        (unsigned int)frame.virAddr);
        goto out;
    }
    memset(&ch->synthetic_frame, 0, sizeof(ch->synthetic_frame));
    ch->synthetic_frame.index = -1;
    ch->synthetic_frame.pool_index = -1;
    ch->synthetic_frame.width = encoder->width;
    ch->synthetic_frame.height = encoder->height;
    ch->synthetic_frame.pixel_format = 0x3231564eu;     /* NV12 */
    ch->synthetic_frame.size = size;
    ch->synthetic_frame.physical_address = physical;
    ch->synthetic_frame.virtual_address = virt;
    ch->synthetic_frame.timestamp = frame.timeStamp;
    if (ch->codec_type != IMP_ENC_TYPE_JPEG) {
        p2_core_lock_take();
        core_locked = 1;
    }
#if defined(PLATFORM_T31) || defined(PLATFORM_T41)
    /* a RequestIDR latch (#1020, T41 #1023) also applies to a YuvEncode picture */
    if (ch->codec_type != IMP_ENC_TYPE_JPEG &&
        __atomic_exchange_n(&ch->gop_restart, 0, __ATOMIC_ACQ_REL))
        (void)AL_Codec_Encode_RestartGop(ch->codec);
#endif
    if (AL_Codec_Encode_Process(ch->codec, &ch->synthetic_frame,
                                &ch->synthetic_frame) != 0) {
        IMP_LOG_LIMITED(LOG_ERR, "Encoder", "YuvEncode: encode failed");
        goto out;
    }
    deadline_us = p2_monotonic_us() + 2000000u;
    for (;;) {
        int got = AL_Codec_Encode_GetStream(ch->codec, &stream, &user);

        if (got == 0)
            break;
        if (got > 0 || p2_monotonic_us() >= deadline_us) {
            IMP_LOG_LIMITED(LOG_ERR, "Encoder", "YuvEncode: no stream");
            stream = NULL;
            goto out;
        }
        usleep(1000);
    }
    raw = stream;
    if (!raw || !raw->virt_addr || !raw->length)
        goto out;
    if (capacity && raw->length > capacity) {
        IMP_LOG_LIMITED(LOG_ERR, "Encoder",
                        "YuvEncode: AU of %u bytes does not fit outLen %u",
                        (unsigned int)raw->length, (unsigned int)capacity);
        goto out;
    }
    memcpy(encOut->outAddr, (const void *)(uintptr_t)raw->virt_addr,
           raw->length);
    encOut->outLen = raw->length;
    result = 0;
out:
    if (stream)
        AL_Codec_Encode_ReleaseStream(ch->codec, stream, user);
    if (core_locked)
        p2_core_lock_give();
    pthread_mutex_unlock(&ch->poll_serial);
    if (result != 0)
        encOut->outLen = 0;
    return result;
}

int IMP_Encoder_YuvExit(void *h)
{
    P2YuvEncoder *encoder = p2_yuv_handle(h, __func__);
    P2EncoderChannel *ch;
    int slot;

    if (!encoder)
        return -1;
    slot = encoder->slot;
    ch = &p2_channels[slot];
    pthread_mutex_lock(&ch->poll_serial);
    (void)p2_destroy_chn(slot);
    pthread_mutex_unlock(&ch->poll_serial);
    p2_yuv_release_slot(slot);
    if (encoder->staging)
        IMP_Encoder_VbmFree(encoder->staging);
    encoder->magic = 0;
    free(encoder);
    return 0;
}

#endif

#if defined(PLATFORM_T41)
/*
 * T41 1.2.6 extras.
 *
 * IMP_Encoder_SetIvpuBsSize (vendor 0x4b10): 0 is 0x80040002, a call after
 * EncoderInit (IMP_System_Init) is 0x80040040, else the size is kept for the
 * IVPU bitstream buffer.  OpenIMP's InputJpege encodes on the CPU straight
 * into dst, so the size only bounds the JPEG it hands back (an image that
 * would not fit the vendor's IVPU buffer fails there as well).
 */
static uint32_t p2_ivpu_bs_size;

int IMP_Encoder_SetIvpuBsSize(uint32_t ivpuBsSize)
{
    if (!ivpuBsSize)
        return (int)0x80040002u;
    if (p2_initialized)
        return (int)0x80040040u;
    p2_ivpu_bs_size = ivpuBsSize;
    return 0;
}

/*
 * IMP_Encoder_SetAvpuJpegQp (vendor 0xb5dc): channel >= 8 is 0x80040001,
 * a QP above 100 is 0x80040002, a channel that was not created is
 * 0x80040008, a channel that is not JPEG 0x80040002; else the QP is the
 * JPEG quality from the next picture on.
 */
int IMP_Encoder_SetAvpuJpegQp(int encChn, int jpegQp)
{
    P2EncoderChannel *ch;
    int result;

    if (encChn < 0 || encChn >= P2_MAX_CHANNELS)
        return P2_T41_ERR_CHN;
    if ((unsigned int)jpegQp > 100u)
        return P2_T41_ERR_PARAM_2;
    ch = &p2_channels[encChn];
    pthread_mutex_lock(&ch->lock);
    if (!ch->created || !ch->codec) {
        pthread_mutex_unlock(&ch->lock);
        return P2_T41_ERR_NOCHN;
    }
    if (ch->codec_type != IMP_ENC_TYPE_JPEG) {
        pthread_mutex_unlock(&ch->lock);
        return P2_T41_ERR_PARAM_2;
    }
    result = AL_Codec_Encode_SetJpegQuality(ch->codec, jpegQp) == 0 ? 0 :
             P2_T41_ERR_PARAM_2;
    if (result == 0)
        ch->attr.rcAttr.attrRcMode.attrFixQp.iInitialQP = (int16_t)jpegQp;
    pthread_mutex_unlock(&ch->lock);
    return result;
}

/* InputJpege lives in t41_input_jpege.c (software JPEG, hw_encoder.h) */
uint32_t OpenIMP_P2_IvpuBsSize(void)
{
    return p2_ivpu_bs_size;
}

/*
 * The _Ex calls are the vendor's "secondary process" variants: a second
 * process reaches the encoder of the process that ran IMP_System_Init via
 * the vendor's message queue (msgget/msgsnd in imp_video_common.c).  OpenIMP
 * has no such server: the AVPU and the rmem allocator belong to one process.
 * In the process that owns the encoder (EncoderInit ran) they are the plain
 * calls; in any other process they fail (-1 / NULL, errno ENOTSUP) instead
 * of driving the hardware or the allocator behind the owner's back.
 */
static int p2_ex_owner(const char *function)
{
    if (p2_initialized)
        return 1;
    IMP_LOG_LIMITED(LOG_ERR, "Encoder", "%s: secondary-process access is not "
                    "supported by OpenIMP (no encoder in this process)",
                    function);
    errno = ENOTSUP;
    return 0;
}

#define P2_YUV_EX_HANDLES 8
static void *p2_yuv_ex[P2_YUV_EX_HANDLES];

int IMP_Encoder_YuvInit_Ex(int *h, int inWidth, int inHeight,
                           IMPEncoderYuvIn *encIn)
{
    void *handle = NULL;
    int i;

    if (!h || !p2_ex_owner(__func__))
        return -1;
    if (IMP_Encoder_YuvInit(&handle, inWidth, inHeight, encIn) != 0)
        return -1;
    pthread_mutex_lock(&p2_yuv_lock);
    for (i = 0; i < P2_YUV_EX_HANDLES; i++)
        if (!p2_yuv_ex[i]) {
            p2_yuv_ex[i] = handle;
            break;
        }
    pthread_mutex_unlock(&p2_yuv_lock);
    if (i == P2_YUV_EX_HANDLES) {
        IMP_Encoder_YuvExit(handle);
        return -1;
    }
    *h = i;
    return 0;
}

static void *p2_yuv_ex_handle(int h)
{
    return h >= 0 && h < P2_YUV_EX_HANDLES ? p2_yuv_ex[h] : NULL;
}

int IMP_Encoder_YuvEncode_Ex(int h, IMPFrameInfo frame,
                             IMPEncoderYuvOut *encOut)
{
    if (!p2_ex_owner(__func__))
        return -1;
    return IMP_Encoder_YuvEncode(p2_yuv_ex_handle(h), frame, encOut);
}

int IMP_Encoder_YuvExit_Ex(int h)
{
    void *handle;

    if (!p2_ex_owner(__func__))
        return -1;
    pthread_mutex_lock(&p2_yuv_lock);
    handle = p2_yuv_ex_handle(h);
    if (handle)
        p2_yuv_ex[h] = NULL;
    pthread_mutex_unlock(&p2_yuv_lock);
    return IMP_Encoder_YuvExit(handle);
}

void *IMP_Encoder_VbmAlloc_Ex(uint32_t size, uint32_t align)
{
    return p2_ex_owner(__func__) ? IMP_Encoder_VbmAlloc(size, align) : NULL;
}

void IMP_Encoder_VbmFree_Ex(void *vaddr)
{
    if (p2_ex_owner(__func__))
        IMP_Encoder_VbmFree(vaddr);
}

/* vendor _Ex doc: height a multiple of 16 */
int IMP_Encoder_InputJpege_Ex(uint8_t *src, uint8_t *dst, int src_w,
                              int src_h, int q, int *stream_length)
{
    if (stream_length)
        *stream_length = 0;
    if (!p2_ex_owner(__func__) || (src_h & 0xf))
        return -1;
    return IMP_Encoder_InputJpege(src, dst, src_w, src_h, q, stream_length);
}
#endif
