#ifndef OPENIMP_T41_COMMAND_BUILDER_H
#define OPENIMP_T41_COMMAND_BUILDER_H

#include <stddef.h>
#include <stdint.h>

#include "t41_command_layout.h"

/*
 * T41 command words are common across resolutions, while buffer ownership
 * remains an encoder-adapter concern. The adapter supplies physical
 * addresses and the two rotating per-picture offsets; this unit owns the
 * proven command packing and rate-control arithmetic.
 */
typedef struct OpenIMPT41CommandParams {
    uint32_t width;
    uint32_t height;
    uint32_t bitrate;
    /* AL uMaxBitRate (word 178, #2381); 0 = bitrate. */
    uint32_t max_bitrate;
    uint32_t fps_num;
    uint32_t fps_den;
    uint32_t min_qp;
    uint32_t picture_qp;
    uint32_t max_qp;
    uint32_t rate_control_qp;
    /* HWRC word 179 bits 23:16 (#604: the first IDR's QP); 0 = picture_qp. */
    uint32_t hwrc_hold_qp;
    /* HWRC word 179 window bytes (#604: channel attribute window); 0/0 =
     * min_qp/max_qp. */
    uint32_t hwrc_min_qp;
    uint32_t hwrc_max_qp;
    uint32_t picture_number;
    int is_idr;
    /* Vendor pMaxPictureSize per picture class in bits (0 B, 1 P, 2 I;
     * 0 = budget from bit rate, frame rate and GOP: GetTargetSize) and the
     * AL GOP length (I share; below 2 P uses the I budget). */
    uint32_t max_picture_bits[3];
    uint32_t gop_length;

    uint32_t source_y;
    uint32_t source_uv;
    uint32_t source_pitch;          /* 0: ALIGN16(width) */

    uint32_t reference_y;
    uint32_t reference_uv;
    uint32_t reference_map_luma;
    uint32_t reference_map_chroma;
    uint32_t reference_luma_offset;
    uint32_t reference_chroma_offset;

    uint32_t reconstruction_y;
    uint32_t reconstruction_uv;
    uint32_t reconstruction_map_luma;
    uint32_t reconstruction_map_chroma;
    uint32_t reconstruction_luma_offset;
    uint32_t reconstruction_chroma_offset;

    uint32_t stream_buffer;
    uint32_t stream_part_offset;

    uint32_t ep2;
    uint32_t ep1;
    uint32_t mv_previous;
    uint32_t mv_current;
    uint32_t ep3;

    /* HEVC (notes in t41_command_builder.c): codec 1 on the 32x32 CTB
     * grid.  Zero keeps every AVC word unchanged.  The hevc_* switches
     * only apply to HEVC; hevc_no_hwrc turns the hardware rate control words off (the PPS then
     * carries cu_qp_delta_enabled_flag 0). */
    uint32_t codec_hevc;
    uint32_t hevc_no_hwrc;
    /* HEVC as the vendor 1.2.6 (#604): POC step 2 in cmd[8..12], scaling
     * list tool (cmd[152] bit 6), cmd[3] bit 23 on P; 0 = the old words */
    uint32_t hevc_vendor;
    uint32_t hevc_no_tmvp;
    uint32_t hevc_cabac_init_idc0;

    /* FixQP (both codecs): the vendor libimp 1.2.6 runs FixQP without the
     * hardware rate controller - cmd[176..181] and the EP3 pointer
     * cmd[182] stay zero (ep3 may then be 0). */
    uint32_t no_hwrc;

    /* AVC profile (avpu_avc_profile.h, vendor 1.2.6 ChanParamToCmdRegs):
     * avc_no_high_tools = Baseline/Main, clears max TU 8 (cmd[0] bits
     * 11:10) and the scaling-list option (cmd[152] bit 6); avc_cavlc
     * clears CABAC (cmd[3] bit 10, entropy word 1 bit 10).  Zero keeps
     * the High/CABAC words. */
    uint32_t avc_no_high_tools;
    uint32_t avc_cavlc;
    /* CAVLC: word 6 and entropy word 5 (0x814), slice-header tail for Enc2: bit count
     * 28:24, bits 23:0 (avpu_avc_splice.h); ignored for CABAC. */
    uint32_t avc_splice;
} OpenIMPT41CommandParams;

#define OPENIMP_T41_STREAM_PAYLOAD_OFFSET 0x0220u

uint32_t openimp_t41_reconstruction_pitch(uint32_t width);
uint32_t openimp_t41_reconstruction_luma_size(uint32_t width,
                                              uint32_t height);
uint32_t openimp_t41_reconstruction_chroma_size(uint32_t width,
                                                uint32_t height);
uint32_t openimp_t41_reconstruction_map_luma_size(uint32_t width,
                                                  uint32_t height);
uint32_t openimp_t41_reconstruction_map_chroma_size(uint32_t width,
                                                    uint32_t height);
uint32_t openimp_t41_reconstruction_map_slot_size(uint32_t width,
                                                  uint32_t height);
uint32_t openimp_t41_motion_vector_slot_size(uint32_t width,
                                             uint32_t height);
uint32_t openimp_t41_reconstruction_manager_size(uint32_t width,
                                                 uint32_t height);
uint32_t openimp_t41_hwrc_grid(uint32_t width, uint32_t height);

/* Codec-aware variants: log2_ctb is 4 for AVC (the functions above) and 5
 * for HEVC.  The circular reconstruction buffer keeps one CTB row plus the
 * 16-line vertical search window (32 lines) beyond the picture
 * (AL_GetAllocSize_EncReference), so it grows with the CTB size. */
#define OPENIMP_T41_LOG2_CTB_AVC 4u
#define OPENIMP_T41_LOG2_CTB_HEVC 5u
uint32_t openimp_t41_reconstruction_margin_rows(uint32_t log2_ctb);
uint32_t openimp_t41_reconstruction_luma_size_ctb(uint32_t width,
                                                  uint32_t height,
                                                  uint32_t log2_ctb);
uint32_t openimp_t41_reconstruction_chroma_size_ctb(uint32_t width,
                                                    uint32_t height,
                                                    uint32_t log2_ctb);
uint32_t openimp_t41_reconstruction_manager_size_ctb(uint32_t width,
                                                     uint32_t height,
                                                     uint32_t log2_ctb);
uint32_t openimp_t41_hwrc_grid_ctb(uint32_t width, uint32_t height,
                                   uint32_t log2_ctb);

int openimp_t41_build_command(void *slot, size_t slot_size,
                              const OpenIMPT41CommandParams *params);

#endif
