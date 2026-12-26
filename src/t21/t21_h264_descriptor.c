/*
 * Ingenic T21 Helix H.264 command-list builder.
 *
 * T21 shares the broad Helix block organization with T30, but its VDMA list
 * is not register-compatible.  The order below is recovered from the T21
 * encoder and checked against command lists produced on real T21N hardware.
 * Only the fixed-function SoC programming belongs here; sensor selection and
 * ISP tuning remain in the sensor tuning binary.
 *
 * T23 carries the same Helix generation at a different bus address
 * (0x13100000 instead of 0x13200000; T23 maps its ISP-VPU direct-connect
 * block at 0x13200000).  Its command list is the T21 list with every Helix
 * address moved to that base plus a few T23-only writes (see
 * T21_HELIX_T23_DELTAS below).  Both facts were established by running the
 * OEM T21 1.0.33 and T23 1.3.0 slice builders side by side on identical
 * inputs (tools/helix_oem_descriptor_compare.py); the resulting register
 * order and constants are checked by tests/t23_helix_descriptor_test.c.
 */

#include "t21_h264_descriptor.h"
#include "../t30/helix_roi.h"

#include <errno.h>

#define T21_VDMA_VALID 0x80000000u
#define T21_VDMA_TERM  0x40000000u

#define T21_TCSM_FLUSH 0xc0000u

#if defined(PLATFORM_T23)
#define T21_HELIX_BASE 0x13100000u
#define T21_HELIX_T23_DELTAS 1
#else
#define T21_HELIX_BASE 0x13200000u
#endif

/* Helix-internal SRAM (TCSM/VRAM) windows and scheduler done-flags, all
 * addressed on the SoC bus relative to the Helix base. */
#define T21_VRAM_TCSM  (T21_HELIX_BASE + 0xc0000u)
#define T21_VRAM_TOPPA (T21_HELIX_BASE + 0xc4000u)
#define T21_VRAM_TOPMV (T21_HELIX_BASE + 0xc4800u)
#define T21_VRAM_MAU   (T21_HELIX_BASE + 0xc4c00u)
#define T21_VRAM_DBLK  (T21_HELIX_BASE + 0xc5000u)
#define T21_VRAM_ME    (T21_HELIX_BASE + 0xc5400u)
#define T21_VRAM_SDE   (T21_HELIX_BASE + 0xc5600u)
#define T21_VRAM_RAW   (T21_HELIX_BASE + 0xf0000u)
#define T21_VRAM_DUMMY (T21_HELIX_BASE + 0xffffcu)
#define T21_SCH_DONE_ME   (T21_HELIX_BASE + 0x70u)
#define T21_SCH_DONE_MAU  (T21_HELIX_BASE + 0x74u)
#define T21_SCH_DONE_SDE  (T21_HELIX_BASE + 0x7cu)

#if defined(T21_HELIX_T23_DELTAS)
#define T21_MIN_DESCRIPTOR_WORDS(p) ((p) ? 2068u : 2030u)
#else
#define T21_MIN_DESCRIPTOR_WORDS(p) ((p) ? 2060u : 2022u)
#endif

typedef struct {
    uint32_t *cursor;
    uint32_t *end;
} T21DescriptorWriter;

static const uint32_t t21_lps_range[64] = {
    0xeeceaefc, 0xe1c3a5fc, 0xd6b99cfc, 0xcbb094f2,
    0xc1a78ce4, 0xb79e85da, 0xad967ece, 0xa48e78c4,
    0x9c8772ba, 0x94806cb0, 0x8c7966a6, 0x8573619e,
    0x7e6d5c96, 0x7867578e, 0x72625386, 0x6c5d4e80,
    0x66584a78, 0x61544672, 0x5c4f436c, 0x574b3f66,
    0x53473c62, 0x4e43395c, 0x4a403658, 0x463d3352,
    0x4339304e, 0x3f362e4a, 0x3c342b46, 0x39312942,
    0x362e273e, 0x332c253c, 0x30292338, 0x2e272136,
    0x2b251f32, 0x29231d30, 0x27211c2c, 0x251f1a2a,
    0x231e1928, 0x211c1826, 0x1f1b1624, 0x1d191522,
    0x1c181420, 0x1a17131e, 0x1915121c, 0x1714111a,
    0x16131018, 0x15120f18, 0x14110e16, 0x13100d14,
    0x120f0c14, 0x110e0c12, 0x100d0b12, 0x0f0d0a10,
    0x0e0c0a10, 0x0d0b090e, 0x0c0a090e, 0x0c0a080c,
    0x0b09070c, 0x0a09070a, 0x0a08070a, 0x0908060a,
    0x09070608, 0x08070508, 0x07060508, 0x00000000
};

#if !defined(T21_HELIX_T23_DELTAS)
static const uint32_t t21_vmau_interpolation[40] = {
    0x8888801f, 0x40011008, 0x00044444, 0x88888007,
    0x40011001, 0x0000c444, 0x8888803b, 0x40011008,
    0x00044444, 0x88888037, 0x40011008, 0x00044444,
    0x8888802f, 0x40011008, 0x00044444, 0x88888800,
    0x40011002, 0x00014444, 0x88888800, 0x4001100f,
    0x0007c444, 0x88888000, 0x40011008, 0x00044444,
    0x41111100, 0x00000004, 0x41111100, 0x00000004,
    0x41111100, 0x00000004, 0x41111100, 0x00000004,
    0x41111100, 0x00000004, 0x41111100, 0x00000004,
    0x41111100, 0x00000004, 0x41111100, 0x00000004,
};
#endif

#if defined(T21_HELIX_T23_DELTAS)
/* T23 1.3.0: H264E_T21_SliceInit copies these 40 words from slice +0x1d0
 * (decompile L12455-12462); identical in all eight QEMU A12 lists of the
 * vendor library (720p and 360p, I and P, #799 step 4).  The T21 table
 * above differs in 9 words. */
static const uint32_t t23_vmau_interpolation[40] = {
    0x88888000, 0x40011008, 0x00044444, 0x88888038,
    0x40011008, 0x00044444, 0x8888801f, 0x40011008,
    0x00044444, 0x88888020, 0x40031038, 0x00044444,
    0x88888038, 0x40011008, 0x00044444, 0x88888800,
    0x40011002, 0x00044444, 0x88888838, 0x4001100f,
    0x00044444, 0x88888000, 0x40011008, 0x00044444,
    0x41111100, 0x00000004, 0x41111100, 0x00000004,
    0x41111100, 0x00000004, 0x41111100, 0x00000004,
    0x41111100, 0x00000004, 0x41111100, 0x00000004,
    0x41111100, 0x00000004, 0x41111100, 0x00000004,
};
#endif

static const uint32_t t21_quant_matrix[96] = {
    0x000cc100, 0x0009d0b2, 0x000c30cc, 0x0009209d,
    0x0009d0b2, 0x0007c092, 0x0009209d, 0x0007507c,
    0x0007c092, 0x0006e075, 0x0007507c, 0x0006906e,
    0x0006e075, 0x00063069, 0x0006906e, 0x0005f063,
    0x0007c092, 0x0006e075, 0x0007507c, 0x0006906e,
    0x0006e075, 0x00063069, 0x0006906e, 0x0005f063,
    0x00063069, 0x0005905f, 0x0005f063, 0x00055059,
    0x0005905f, 0x00051055, 0x00055059, 0x0004e051,
    0x000b20d7, 0x000970a3, 0x000b20b2, 0x0008d097,
    0x000970a3, 0x0008408d, 0x0008d097, 0x00080084,
    0x0008408d, 0x00078080, 0x00080084, 0x00075078,
    0x00078080, 0x0006e075, 0x00075078, 0x0006b06e,
    0x0008408d, 0x00078080, 0x00080084, 0x00075078,
    0x00078080, 0x0006e075, 0x00075078, 0x0006b06e,
    0x0006e075, 0x0006606b, 0x0006b06e, 0x00061066,
    0x0006606b, 0x0005f061, 0x00061066, 0x0005b05f,
    0x00697510, 0x0071a554, 0x0085c697, 0x008e171a,
    0x0096385c, 0x009e58e1, 0x00a67963, 0x00ae99e5,
    0x0096385c, 0x009e58e1, 0x00a67963, 0x00ae99e5,
    0x00baba67, 0x00c2eae9, 0x00cb0bab, 0x00d32c2e,
    0x006d95d3, 0x0075b5d7, 0x007dd6d9, 0x0081f75b,
    0x008a07dd, 0x008e281f, 0x009638a0, 0x009a58e2,
    0x008a07dd, 0x008e281f, 0x009638a0, 0x009a58e2,
    0x00a26963, 0x00aa89a5, 0x00aeaa26, 0x00b6baa8,
};

static int t21_emit(T21DescriptorWriter *writer, uint32_t reg,
                    uint32_t value)
{
    if ((size_t)(writer->end - writer->cursor) < 2u) {
        errno = ENOSPC;
        return -1;
    }
    *writer->cursor++ = value;
    *writer->cursor++ = T21_VDMA_VALID | (reg & 0xffffcu);
    return 0;
}

static int t21_emit_final(T21DescriptorWriter *writer, uint32_t reg,
                          uint32_t value)
{
    if ((size_t)(writer->end - writer->cursor) < 2u) {
        errno = ENOSPC;
        return -1;
    }
    *writer->cursor++ = value;
    *writer->cursor++ = T21_VDMA_VALID | T21_VDMA_TERM |
                        (reg & 0xffffcu);
    return 0;
}

/* T21 uses the same Helix ME register bank as later SoCs, but not their
 * per-frame interpolation-table upload.  The OEM T21 encoder emits this
 * compact 19-write block for every P slice. */
static int t21_emit_motion_estimation(T21DescriptorWriter *writer,
                                      const T21H264SliceConfig *config)
{
    /* T23 1.3.0 writes the same motion words with and without the ring
     * (tools/t23_noring_list.py, #2429); on T21 they are an experiment */
#if defined(T21_HELIX_T23_DELTAS)
    const int vendor_me = 1;
#else
    int vendor_me = config->ref_share &&
                    (config->ring_flags & T21_RING_VENDOR_ME);
#endif

#define MOTION_EMIT(reg, value)                                              \
    do {                                                                      \
        if (t21_emit(writer, (reg), (value)) != 0)                           \
            return -1;                                                        \
    } while (0)

    MOTION_EMIT(0x5010c, T21_VRAM_ME);
    MOTION_EMIT(0x50104, T21_VRAM_TOPMV);
    MOTION_EMIT(0x50108, T21_SCH_DONE_ME);
    /* motion search window.  T21 1.0.33 H264E_T21_SliceInit 0x1e474..0x1e504
     * rounds slice +8 / +12 up to whole macroblocks (640x360: 0x016f027f,
     * device list #825; T20 and T30 do the same).  With the visible size
     * the VPU stalled on the first P picture at heights 180 and 350 (no
     * multiple of 8), on the T21 (#2426) as on the T30 (#400).  The T23 1.3.0 builder writes
     * the visible size (640x360: 0x0167027f, #799).  The T23 stalls the same
     * way (320x180, 480x270, 640x350, with and without the ring), so sizes
     * that are no multiple of 8 are rounded up to one: the vendor word at
     * every other size (#2429, beyond vendor). */
#if defined(T21_HELIX_T23_DELTAS)
    MOTION_EMIT(0x50060,
                ((((uint32_t)config->height + 7u) & ~7u) - 1u) << 16 |
                ((((uint32_t)config->width + 7u) & ~7u) - 1u));
#else
    MOTION_EMIT(0x50060, ((uint32_t)config->mb_height * 16u - 1u) << 16 |
                         ((uint32_t)config->mb_width * 16u - 1u));
#endif
    MOTION_EMIT(0x50064, (config->stride[1] << 16) |
                         config->stride[0]);
    MOTION_EMIT(0x50010, 0x800a8021u);
    MOTION_EMIT(0x50040, vendor_me ? 0x871f5008u : 0x873f5008u);
    MOTION_EMIT(0x50044, 0);
    MOTION_EMIT(0x50048, (vendor_me ? 0x02000200u : 0x03fc03fcu) &
                         (config->gdr_refresh ? 0x0003ffffu : 0xffffffffu));
    MOTION_EMIT(0x5006c, config->reference_y);
    MOTION_EMIT(0x50070, config->reference_c);
    MOTION_EMIT(0x50110, config->ref_share ? config->ring_start_y
                                           : config->raw[0]);
    MOTION_EMIT(0x50114, config->ref_share ? config->ring_start_c
                                           : config->raw[1]);
    MOTION_EMIT(0x50074, 0);
    MOTION_EMIT(0x50078, 0);
    MOTION_EMIT(0x50068, 0);
#if defined(T21_HELIX_T23_DELTAS)
    /* REG_MCE_FSC (FSE 31, RECY/RECX 31..16, PERY/PERX 15..0).  T23 1.3.0
     * H264E_T21_SliceInit L12324-12326 packs slice +0x29..+0x33, which
     * h264_api_enc L94937-94943 copies from the RC picture block.  Vendor
     * QEMU A12 lists (#799): 1280x720 0x08080303 on both channels (also a
     * 1280x720 sub), 640x360 0; same picture-size rule as the OEM T20/T30
     * (pictures of at least 51 x 39 macroblocks, see t30_h264_descriptor.c),
     * without FSE. */
    MOTION_EMIT(0x5004c, (config->mb_width >= 51u && config->mb_height >= 39u) ?
                         0x08080303u : 0u);
#else
    /* T21 1.0.33: eprc_default_set_T21 0x95b0c..0x95b64 / 0x95c7c..0x95c94
     * sets FSE = 1, PERX/PERY = 3, RECX/RECY = 8 from 51 x 39 macroblocks
     * on (cfg +4 / +6) and all zero below, in every rate-control mode and
     * with or without the ring; SliceInit 0x1e658..0x1e6a8 packs them. */
    MOTION_EMIT(0x5004c,
                (config->mb_width < 51u || config->mb_height < 39u) ? 0u :
                vendor_me ? 0x08080303u : 0x88080303u);
#endif
    MOTION_EMIT(0x5007c, config->mean_motion);
    /* bits 14..21: the ring wrap row of the reference (vendor T23 lists:
     * the 0xb0000 byte again; 0xff = none); bits 9/10: ctx[54]/ctx[52],
     * clear in the vendor T23 */
    /* vendor T23 0x544019b1: bits 14/15 belong to the wrap byte
     * (H264E_T21_SliceInit L12327-12340, local_6e << 14); setting them
     * turned a wrap byte with clear low bits into a wrong row (#799) */
    MOTION_EMIT(0x50000, (vendor_me ? 0x544019b1u : 0x5440dfb1u) |
                         ((config->ref_share &&
                           !(config->ring_flags & T21_RING_NO_WRAP)
                               ? (uint32_t)config->ring_wrap_rows : 0xffu)
                          << 14));

#undef MOTION_EMIT
    return 0;
}

static unsigned int t21_vmau_context_index(uint8_t slice_type,
                                            unsigned int index)
{
    if (index < 10u)
        return index + (slice_type ? 14u : 3u);
    if (index < 22u)
        return index + 63u;
    if (index < 28u)
        return index + 42u;
    return index + 12u;
}

static unsigned int t21_mau_context_index(unsigned int index)
{
    if (index < 4u)
        return index + 0x55u;
    if (index < 0x13u)
        return index + 0x65u;
    if (index < 0x22u)
        return index + 0x93u;
    if (index < 0x2cu)
        return index + 0xc1u;
    if (index < 0x30u)
        return index + 0x2du;
    if (index < 0x3eu)
        return index + 0x48u;
    if (index <= 0x4bu)
        return index + 0x77u;
    if (index <= 0x55u)
        return index + 0xa1u;
    if (index < 0x5au)
        return index + 7u;
    if (index <= 0x68u)
        return index + 0x2cu;
    if (index <= 0x77u)
        return index + 0x5au;
    if (index <= 0x81u)
        return index + 0x7fu;
    if (index <= 0x85u)
        return index - 0x21u;
    if (index < 0x89u)
        return index + 0x0fu;
    if (index <= 0x8bu)
        return index + 0x49u;
    if (index <= 0x94u)
        return index + 0x75u;
    if (index <= 0x98u)
        return index - 0x30u;
    if (index <= 0xa6u)
        return index - 1u;
    if (index < 0xb5u)
        return index + 0x2eu;
    if (index < 0xbfu)
        return index + 0x55u;
    return index + 0xd3u;
}

/* The EMC block keeps per-macroblock side information in five buffers.
 * The T21 1080p layout (8160 macroblocks: offsets 0x30000, 0xb0000,
 * 0xd0000, 0x150000 in a 2 MiB scratch, as captured from the OEM encoder)
 * is exactly 24, 64, 16 and 64 bytes per macroblock rounded up to 4 KiB,
 * with 0xb0000 bytes (88.3 per macroblock) left for the last buffer.  Scale
 * that per macroblock, plus one spare page per buffer, so a 640x360
 * channel needs 0.26 MiB instead of 2 MiB.  For 1920x1080 this
 * reproduces the captured layout byte for byte. */
uint32_t T23_HelixScratchLayout(uint32_t mb_width, uint32_t mb_height,
                                uint32_t offsets[4])
{
    static const uint32_t bytes_per_mb[4] = { 24u, 64u, 16u, 64u };
    uint32_t mbs = mb_width * mb_height;
    uint32_t offset = 0;
    uint32_t last;
    unsigned int i;

    if (mbs >= 8160u) {
        /* the captured layout; larger pictures scale from it */
        for (i = 0; i < 4u; i++) {
            offset += (bytes_per_mb[i] * mbs + 4095u) & ~4095u;
            offsets[i] = offset;
        }
        last = (uint32_t)(((uint64_t)0xb0000u * mbs + 8159u) / 8160u);
        return offsets[3] + ((last + 4095u) & ~4095u);
    }
    for (i = 0; i < 4u; i++) {
        offset += ((bytes_per_mb[i] * mbs + 4095u) & ~4095u) + 4096u;
        offsets[i] = offset;
    }
    last = (uint32_t)(((uint64_t)0xb0000u * mbs + 8159u) / 8160u);
    return offsets[3] + ((last + 4095u) & ~4095u) + 4096u;
}

/* T23 as the stock 1.3.0 library lays it out (h264_api_enc @0xd3930):
 * 0x30018 and 0x3004c at the base, 0x30050 at align256(base + mbs),
 * 0x30054 and 0x30058 at align256(0x30050 + 2 * mbs); the stock reference
 * ring follows 0xa00 bytes later (soc_vpu command lists of the vendor
 * encoder in QEMU, 1280x720 and 640x360: +0x3600 / +0x1600).  13.5 KiB at
 * 720p where the T21-derived layout above needs 936 KiB.  One spare page
 * on top. */
uint32_t T23_HelixScratchLayoutStock(uint32_t mb_width, uint32_t mb_height,
                                     uint32_t offsets[4])
{
    uint32_t mbs = mb_width * mb_height;

    offsets[0] = 0;
    offsets[1] = (mbs + 0xffu) & ~0xffu;
    offsets[2] = (offsets[1] + 2u * mbs + 0xffu) & ~0xffu;
    offsets[3] = offsets[2];
    return ((offsets[2] + 0xa00u + 4095u) & ~4095u) + 4096u;
}

/* T21 as the stock library lays it out: hwicodec_pf_h264e_t21 gives each
 * channel one fixed 1 MiB pool buffer (descriptor 3 of its pool table) and
 * h264_api_enc places the EMC buffers at fixed offsets in it, sized for
 * 1920x1088: 0x30018 at +0x8000, 0x3004c at +0x38000, 0x30050 at +0xb8000,
 * 0x30054 at +0xd8000 and 0x30058 at +0x158000.  Only 0x28000 bytes of the
 * 0x30054 buffer and nothing of the 0x30058 buffer lie inside it.  On a
 * cam-D (canary-filled scratch, 1080p and 360p, I and P pictures) the VPU
 * writes only the 0x3004c buffer, 8 bytes per macroblock; the others hold
 * input tables of features neither encoder enables.  So keep the stock
 * buffer sizes inside its 1 MiB, per macroblock (24, 64, 16 and 20 bytes,
 * page-rounded, a spare page each below 1080p) and one page for 0x30058:
 * 996 KiB at 1080p (the stock offsets byte for byte), 140 KiB at 360p. */
uint32_t T21_HelixScratchLayout(uint32_t mb_width, uint32_t mb_height,
                                uint32_t offsets[4])
{
    static const uint32_t bytes_per_mb[4] = { 24u, 64u, 16u, 20u };
    uint32_t mbs = mb_width * mb_height;
    uint32_t spare = mbs >= 8160u ? 0u : 4096u;
    uint32_t offset = 0;
    unsigned int i;

    for (i = 0; i < 4u; i++) {
        offset += ((bytes_per_mb[i] * mbs + 4095u) & ~4095u) + spare;
        offsets[i] = offset;
    }
    return offsets[3] + 4096u;
}

/* h264_api_enc T23 1.3.0 0xc3b1c..0xc3b3c + 0xc5034..0xc5058, T21 1.0.33
 * 0x94888..0x948a8 + 0x957d0..0x957f4: each sum by its half of the count
 * word, both 0 when one half is 0; H264E_T21_SliceInit (T23 0x284b4, T21
 * 0x1e6ac) packs 12 bits of each.  Beyond the vendor: the sums are signed
 * (T21 camera, still scene: small negative ones), the vendor divides them
 * with divu, so -3 / 3 becomes 0x554 instead of 0xfff.  Same pictures panned
 * at fixed QP: vendor words +13 % P bytes against 0, signed ones -4 %. */
uint32_t T21_H264_MeanMotion(uint32_t counts, uint32_t sum0, uint32_t sum1)
{
    uint32_t n0 = counts & 0xffffu;
    uint32_t n1 = counts >> 16;

    if (!n0 || !n1)
        return 0;
    return ((uint32_t)((int32_t)sum1 / (int32_t)n1) & 0xfffu) << 16 |
           ((uint32_t)((int32_t)sum0 / (int32_t)n0) & 0xfffu);
}

int T21_H264_BuildDescriptor(const T21H264SliceConfig *config,
                             size_t *pair_count)
{
    T21DescriptorWriter writer;
    uint32_t aligned_width;
    uint32_t aligned_height;
    uint32_t min_qp;
    uint32_t max_qp;
    uint32_t roi_words[10];
    uint8_t roi[8][7];
    uint32_t lambda_step;
    uint32_t ctrl0, ctrl1;
    uint32_t crop_flag;
    unsigned int i;

    if (!config || !config->descriptor || !config->cabac_state ||
        !config->mb_width || !config->mb_height || !config->width ||
        !config->height || config->slice_type > 1u ||
        config->descriptor_words < T21_MIN_DESCRIPTOR_WORDS(config->slice_type) ||
        (config->slice_type &&
         (!config->reference_y || !config->reference_c)) ||
        !config->raw[0] ||
        !config->raw[1] || !config->output_y || !config->output_c ||
        !config->bitstream || !config->scratch_base) {
        errno = EINVAL;
        return -1;
    }
    writer.cursor = config->descriptor;
    writer.end = config->descriptor + config->descriptor_words;
    aligned_width = (uint32_t)config->mb_width * 16u;
    aligned_height = (uint32_t)config->mb_height * 16u;
    /* OEM h264_api_enc (T23 0xc3930, inlined in the T21 1.0.33
     * JZ_VPU_RC_FRAME_START_T21), every rate-control mode including FIXQP:
     * slice fields +809 = min(QP + 13, 51), +810 = QP - 12 (T23 at least 1;
     * T21 0 at QP 12, and 51 below it - an unsigned wrap that is not
     * reproduced, OpenIMP keeps 0) and the lambda +1058..+1063, all checked
     * under emulation (tools/eprc_oracle.py) */
#if defined(T21_HELIX_T23_DELTAS)
    min_qp = config->qp > 12u ? config->qp - 12u : 1u;
#else
    min_qp = config->qp > 12u ? config->qp - 12u : 0u;
#endif
    lambda_step = config->qp > 33u ? config->qp - 33u : 0u;
    max_qp = config->qp < 39u ? config->qp + 13u : 51u;
    /* 0x40000 bit 7: the VPU repeats line 7 of the last macroblock row over
     * its lines 8..15.  The vendor sets it at every height that is no
     * multiple of 16 (T21 1.0.33, T23 1.3.0); that fits 1080 lines, but at
     * height % 16 = 9..15 it covers visible lines (350 and 270: the last 6).
     * There a padded source goes in without the flag (#2439, beyond vendor). */
    crop_flag = (config->height & 15u) != 0u &&
                !(config->source_padded && (config->height & 15u) > 8u) ?
                0x80u : 0u;

#define EMIT(reg, value)                                                     \
    do {                                                                     \
        if (t21_emit(&writer, (reg), (value)) != 0)                         \
            return -1;                                                       \
    } while (0)

#if !defined(T21_HELIX_T23_DELTAS)
    /* The T23 encoder starts directly with the EFE programming. */
    EMIT(T21_TCSM_FLUSH, 0);
#endif
    EMIT(0x40004, ((uint32_t)config->first_mby << 24) |
                  ((uint32_t)config->last_mby << 8) |
                  ((uint32_t)config->mb_width - 1u));
    EMIT(0x4000c, T21_VRAM_TCSM);
    EMIT(0x40010, config->raw[0]);
    EMIT(0x40014, config->raw[1]);
    EMIT(0x40034, config->raw[2]);
    EMIT(0x40038, config->raw_stride
                     ? (config->raw_stride << 16) | config->raw_stride
                     : (config->stride[0] << 16) | config->stride[1]);
    EMIT(0x40018, T21_VRAM_TOPMV);
    EMIT(0x4001c, T21_VRAM_TOPPA);
    EMIT(0x40020, T21_VRAM_ME);
    EMIT(0x40024, T21_VRAM_MAU);
    EMIT(0x40028, T21_VRAM_DBLK);
    EMIT(0x4002c, T21_VRAM_SDE);
    EMIT(0x40030, T21_VRAM_RAW);
    EMIT(0x40040, max_qp);
    /* H264E_T21_SliceInit 0x1cfec..0x1d248: ROI flags 0x40044/0x40048
     * and the eight rectangles 0x4004c..0x40068 (slice +752..+807) */
    (void)Helix_H264_RoiSanitize(config->roi, roi, (int)config->qp,
                                 (int)min_qp, (int)max_qp);
    Helix_H264_RoiRegisters((const uint8_t (*)[7])roi, roi_words);
    for (i = 0; i < 10u; i++)
        EMIT(0x40044u + i * 4u, roi_words[i]);
    EMIT(0x4006c, 0x000c5800u);
    /* 0x1d278: the chroma QP offset (slice +457) */
    EMIT(0x40120, (uint32_t)config->chroma_qp_offset & 0x1fu);
    EMIT(0x40108, 0);
    /* H264E_T21_SliceInit: 0x00400000 | (slice +0x3a2 & 1) << 16 |
     * (slice +0x3a3 & 0xf) << 24.  hwicodec_pf_h264e_t21_enc copies +0x3a2
     * from hwicodec byte +0x38 (0 in every vendor list) and +0x3a3 from
     * ctx +0x3144 = node +0x0c of the soc_vpu channel request 0xc0386300
     * (T21 1.0.33 enc 0x20584 lw v1,12612(s1); sb v1,931(s0) 0x2058c; init
     * copy to ctx +0x3138), i.e. the channel_id the driver assigned.  T21
     * 1.0.33 capture (#825): channel 0 -> 0x00400000, channel 5 ->
     * 0x05400000.  T23 1.3.0 L12060-12062 / L13679-13688 is the same rule
     * (QEMU A12: main 0x03400000, sub 0x04400000; #799, #958). */
    EMIT(0x4010c, 0x00400000u | (((uint32_t)config->vpu_channel & 0xfu) << 24));
    /* + the macroblock rate control of the OEM h264_get_mb_qp, encoded as
     * H264E_T21_SliceInit does (enable bits, SAS activity filter, class
     * limits and per-class QP offsets) */
    EMIT(0x40074, (max_qp << 24) | (min_qp << 16) |
                  ((uint32_t)config->qp << 8) |
                  (config->mbrc ? config->mbrc_qp_flags : 0u));
    for (i = 0; i < 7u; i++)
        EMIT(0x40078u + i * 4u, config->mbrc ? config->mbrc_regs[i] : 0u);
    /* OEM h264_api_enc + H264E_T21_SliceInit (EPRC_PictureCtrl): by
     * picture type from the controller defaults; T23 0x400c0 bits 8/9
     * clear, and below 256 pixels width a fixed set */
    if (config->ctrl_set) {
        ctrl0 = config->ctrl[0];
        ctrl1 = config->ctrl[1];
    } else {
        ctrl0 = config->slice_type ? 0x030487c1u : 0x060407c1u;
        ctrl1 = config->slice_type ? 0x61615c21u : 0x61615921u;
#if defined(T21_HELIX_T23_DELTAS)
        ctrl0 &= ~0x300u;
        if (config->width < 256u) {
            ctrl0 &= ~0x80u;
            ctrl1 &= ~0x40404000u;
        }
#endif
    }
    EMIT(0x400c0, ctrl0);
    EMIT(0x400c4, ctrl1);
    EMIT(0x400c8, 0x12449240u);
    EMIT(0x400cc, 0x12492492u);
    EMIT(0x400d0, 0x0a0006dbu);
    EMIT(0x400d4, 0x0f0a0505u);
    EMIT(0x400d8, 0);
    EMIT(0x400dc, 0x00300180u);
    EMIT(0x400e0, 0x000c0060u);
    EMIT(0x400e4, 0x000c0060u);
    EMIT(0x400ac, 0x00001400u);
    EMIT(0x400b0, 0xaf8c7864u);
    EMIT(0x400b4, 0x8c7d6432u);
    EMIT(0x400b8, 0xe1af9678u);
    EMIT(0x400bc, 0x003e3c3au);
    EMIT(0x400e8, 0x0c25bd33u);
    EMIT(0x400ec, 0x10f65409u);
    EMIT(0x400f0, 0x37465405u);
#if defined(T21_HELIX_T23_DELTAS)
    /* T23-only EFE registers; constant in the OEM T23 builder. */
    EMIT(0x40170, 0x00000330u);
    EMIT(0x40174, 0x80000330u);
#endif

    EMIT(0x10004, 0x20000000u | ((uint32_t)config->height << 14) |
                  config->width);
    EMIT(0x10008, 0);
    EMIT(0x1000c, 0);
    /* T23 1.3.0 h264_api_enc L95246-95247 and T21 1.0.33 h264_api_enc.isra.10
     * (0x9469c, slice +0x3a8 = ((w + 31) >> 5) * mbh, +0x3ac = ((w + 63) >> 6) * mbh;
     * H264E_T21_SliceInit 0x1d30c: value = u16 +0x3a8 | +0x3ac << 16, #825):
     * the old mb_width * 17 / * 34 form was equal only at 1920x1088 */
    EMIT(0x10010, ((((uint32_t)config->width + 63u) >> 6) *
                   config->mb_height << 16) |
                  (((uint32_t)config->width + 31u) >> 5) * config->mb_height);
    /* ring: 0 for the IDR, the ring start for P (vendor T23 lists) */
    EMIT(0x10014, config->ref_share
                      ? (config->slice_type ? config->ring_start_y : 0u)
                      : config->reference_y);
    EMIT(0x10018, config->ref_share
                      ? (config->slice_type ? config->ring_start_c : 0u)
                      : config->reference_c);
    EMIT(0x1001c, ((uint32_t)config->width << 16) |
                  ((uint32_t)config->width >> 1));
    EMIT(0x10020, 0);
    EMIT(0x10024, 0);
    EMIT(0x10028, 0);
    EMIT(0x1002c, 0);
    EMIT(0x10000, 0x20u);

    if (config->slice_type &&
        t21_emit_motion_estimation(&writer, config) != 0)
        return -1;

    EMIT(0x80040, 4);
    EMIT(0x80050, config->slice_type ? 0x80000b00u : 0x80001b00u);
    EMIT(0x8000c, T21_VRAM_MAU);
    EMIT(0x8005c, T21_VRAM_DUMMY);
    EMIT(0x80058, T21_SCH_DONE_MAU);
    EMIT(0x80054, (aligned_height << 16) | aligned_width);
    EMIT(0x80044, 0x01000001u);
    EMIT(0x80078, 0x0b150b15u);
    EMIT(0x8019c, 0x0b5552d5u);
    EMIT(0x80028, T21_VRAM_TOPPA);
    EMIT(0x80030, ((uint32_t)config->last_mby << 24) |
                  (((uint32_t)config->mb_width - 1u) << 16) |
                  (config->slice_type ? 0x8002u : 0x8001u));
    EMIT(0x80034, 0x0000c200u);
    EMIT(0x80038, 0xcc000000u);
    EMIT(0x8003c, 0);
    EMIT(0x800d8, 0);
    EMIT(0x800dc, 0);
    /* the vendor T21 1.0.33 writes 0x55004304 at 720p and 360p (device
     * capture, #825) and at 1080p: slice +0x174 is copied from the RC
     * context, not computed from the picture height */
    EMIT(0x800fc, 0x55004304u);
    EMIT(0x80114, ((uint32_t)config->qp * 2u << 16) | 0x11u);
    EMIT(0x80118, 0);
    EMIT(0x8011c, 0);
    /* bit 29 (OEM: slice +985/+986 or +1052) is only clear in an IDR of a
     * channel with intra refresh */
    EMIT(0x80194, !config->gdr ? 0x23000000u
                  : 0x83000000u | (ctrl0 & 0x8003u ? 0x20000000u : 0u));
#if defined(T21_HELIX_T23_DELTAS)
    EMIT(0x801e0, 0x00400000u);
    EMIT(0x801e4, 0x00400000u);
#endif
    EMIT(0x8007c, 0xffff8002u);
    for (i = 0; i < 40u; i++)
#if defined(T21_HELIX_T23_DELTAS)
        EMIT(0x80198, t23_vmau_interpolation[i]);
#else
        EMIT(0x80198, t21_vmau_interpolation[i]);
#endif
    for (i = 0; i < 42u; i++)
        EMIT(0x8002c,
             config->cabac_state[t21_vmau_context_index(config->slice_type,
                                                        i)]);
    for (i = 0; i < 225u; i++)
        EMIT(0x80174, config->cabac_state[t21_mau_context_index(i)]);
#if defined(T21_HELIX_T23_DELTAS)
    /* T23 1.3.0: 0x30000006 in every list (SliceInit L12556) */
    EMIT(0x801c0, 0x30000006u);
#else
    EMIT(0x801c0, (config->ref_share &&
                   (config->ring_flags & T21_RING_VENDOR_MISC))
                      ? 0x30000006u : 0x70000006u);
#endif
    EMIT(0x801c4, 0x44444444u);
    EMIT(0x801c8, 0);
    /* T23 1.3.0: 0x00430000 at 720p and 360p.  T21 1.0.33: SliceInit 0x1d30c builds the
     * 0x801cc value from the nibbles slice +0x19d..+0x1a2, which h264_api_enc.isra.10 sets to
     * 0, 0, 0, 0, 4, 3 for every size: 0x00430000 (#825; last_mby << 16 was equal only at 1080p) */
    EMIT(0x801cc, 0x00430000u);
    EMIT(0x801d0, 0);
    EMIT(0x801d4, 0);
    for (i = 0; i < 96u; i++)
        EMIT(0x80800u + i * 4u, t21_quant_matrix[i]);

    EMIT(0x80040, 1);
    EMIT(0x7005c, 0x00000c0cu);
    EMIT(0x70060, 8);
    EMIT(0x90000, 0);
    EMIT(0x9000c, 0x11);
    EMIT(0x90008, ((uint32_t)config->mb_height << 24) |
                  ((uint32_t)config->mb_width << 16) |
                  ((uint32_t)config->first_mby << 8));
    EMIT(0x90010, 2);
    EMIT(0x90014, 3);
    EMIT(0x90018, ((uint32_t)config->qp << 8) |
                  (config->slice_type ? 0x32u : 0x31u));
    EMIT(0x9001c, T21_VRAM_SDE);
    EMIT(0x90020, T21_SCH_DONE_SDE);
    EMIT(0x90024, config->bitstream);
#if defined(T21_HELIX_T23_DELTAS)
    EMIT(0x90028, 0x00400000u);
#endif
    for (i = 0; i < 460u; i++) {
        uint32_t state = config->cabac_state[i];
        uint32_t index = state <= 63u ? 63u - state : state - 64u;

        EMIT(0x92000u + i * 4u,
             t21_lps_range[index] | ((state >> 6) & 1u));
    }
    EMIT(0x90004, 2);

    /* bit 18: picture width <= 528 (SliceInit T23 1.3.0 0x27a8c, T21 1.0.33
     * 0x1f638..0x1f670; #2429, #2437); bit 19 is a T23 mode */
    EMIT(0x30000, (config->bsf_stop ? (1u << 19) : 0u) |
                  (config->width <= 528u ? (1u << 18) : 0u) |
                  ((uint32_t)config->last_mby << 8) |
                  ((uint32_t)config->mb_width - 1u));
    EMIT(0x30004, config->bitstream & ~0x7fu);
    /* offset[1] is set by every computed layout (offset[0] may be 0: the
     * T23 1.3.0 layout puts 0x3004c at the scratch base) */
    if (config->scratch_offset[1]) {
        EMIT(0x30018, config->scratch_base);
        EMIT(0x3004c, config->scratch_base + config->scratch_offset[0]);
        EMIT(0x30050, config->scratch_base + config->scratch_offset[1]);
        EMIT(0x30058, config->scratch_base + config->scratch_offset[3]);
        EMIT(0x30054, config->scratch_base + config->scratch_offset[2]);
        EMIT(0x30040, config->bitstream_kib ? config->bitstream_kib : 0x400u);
    } else {
        /* the captured T21 1080p layout in a 2 MiB scratch */
        EMIT(0x30018, config->scratch_base);
        EMIT(0x3004c, config->scratch_base + 0x30000u);
        EMIT(0x30050, config->scratch_base + 0xb0000u);
        EMIT(0x30058, config->scratch_base + 0x150000u);
        EMIT(0x30054, config->scratch_base + 0xd0000u);
        EMIT(0x30040, 0x400u);
    }
    EMIT(0x30024, 1);
    for (i = 0; i < 8u; i++)
        EMIT(0x00060u + i * 4u, 0);
    EMIT(0x00060, 0x08080400u |
                  ((uint32_t)config->slice_type << 2));
    EMIT(0x00064, 0x97850f02u | config->slice_type);
#if defined(T21_HELIX_T23_DELTAS)
    /* The OEM T23 builder always sets bit 31 here (bit 30 would select its
     * shared reference/reconstruction buffer mode, which is not used). */
    EMIT(0x60004, 0x80000000u | ((uint32_t)config->height << 14) |
                  config->width | (config->ref_share ? 0x40000000u : 0u));
#else
    EMIT(0x60004, ((uint32_t)config->height << 14) | config->width |
                  (config->ref_share ? 0x40000000u : 0u));
#endif
    EMIT(0x60008, config->output_y);
    EMIT(0x6000c, config->output_c);
    EMIT(0x60010, ((uint32_t)config->width << 16) |
                  ((uint32_t)config->width >> 1));
    /* shared ring: ring start here and ring end below (OEM, T21 and T23);
     * without it both write 0 (T21 1.0.33 SliceInit 0x1fab4, T23 1.3.0
     * 0x27eb0: slice +944 / +948, which the encoder code never sets) */
    EMIT(0x60014, config->ref_share ? config->ring_start_y : 0u);
    EMIT(0x60018, config->ref_share ? config->ring_start_c : 0u);
    EMIT(0x6001c, config->ref_share ? config->ring_end_y : 0);
    EMIT(0x60020, config->ref_share ? config->ring_end_c : 0);
    EMIT(0x60000, 0x20u);
    EMIT(0xb0004, ((uint32_t)config->height - 1u) << 16 |
                  ((uint32_t)config->width - 1u));
    EMIT(0xb0008, config->raw[0]);
    EMIT(0xb000c, config->raw[1]);
    EMIT(0xb0014, config->reference_y);
    EMIT(0xb0018, config->reference_c);
    EMIT(0xb0030, config->ref_share ? config->ring_start_y : config->raw[0]);
    EMIT(0xb0034, config->ref_share ? config->ring_start_c : config->raw[1]);
    EMIT(0xb0010, config->raw_stride
                     ? (config->raw_stride << 16) | config->raw_stride
                     : (config->stride[0] << 16) | config->stride[1]);
    /* OEM h264_api_enc: lambda 384 + 48 / 96 + 12 per QP above 33 (the
     * fixed table; slice fields +1058..+1063; T21 and T23) */
    EMIT(0xb001c, 0x180u + 48u * lambda_step);
    EMIT(0xb0020, (0x60u + 12u * lambda_step) * 0x00010001u);
    /* bits 8..15: ring wrap row of the reference reader (0xff: none).
     * Low byte: bit 0 start, bits 1 and 6 the two SliceInit flags
     * (ctx[1054], ctx[1052]) the vendor T23 sets in its ring mode (live
     * 0x62 at rest); the vendor T23 has bits 2, 3, 4 and 7 (ctx[1056],
     * ctx[1057], ctx[1053]) clear, the T21 template has them set.  T21
     * 1.0.33 h264_api_enc 0x95504..0x95540 sets bits 1 and 6 for every
     * picture that is not I, with or without the ring; T23 1.3.0 too
     * (I 0x21, P 0x63, #2429). */
    EMIT(0xb0000, 0x00020000u |
                  (config->ref_share && config->ring_b0 ?
                       config->ring_b0 | 1u :
#if defined(T21_HELIX_T23_DELTAS)
                   config->slice_type ? 0x63u : 0x21u
#else
                   config->slice_type ? 0xffu : 0xbdu
#endif
                  ) |
                  ((config->ref_share &&
                    !(config->ring_flags & T21_RING_NO_WRAP)
                        ? (uint32_t)config->ring_wrap_rows : 0xffu) << 8));
    if (t21_emit_final(&writer, 0x40000,
                       0xc0000000u | ((uint32_t)config->qp << 8) |
                       ((uint32_t)config->slice_type << 4) |
                       crop_flag | config->raw_format | 0x23u) != 0)
        return -1;

#undef EMIT

    if (pair_count)
        *pair_count = (size_t)(writer.cursor - config->descriptor) / 2u;
    return 0;
}
