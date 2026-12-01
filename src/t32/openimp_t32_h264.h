/*
 * OpenIMP T32 H.264 syntax around the HERA slice data (#293, planned).
 *
 * HERA writes a slice's CABAC data as an RBSP (from the first macroblock to
 * the stop bit, no emulation prevention).  libimp writes everything else:
 * SPS, PPS, the slice header up to its cabac_alignment_one_bits, the NAL
 * headers and start codes, and escapes header and data together.  The
 * parameter sets are vendor libimp 2.2.0's (High profile, CABAC, one
 * reference, pic_order_cnt_type 2, 8x8 transform with flat 4x4 and default
 * 8x8 scaling lists, VUI timing), checked byte for byte against vendor
 * streams by tests/t32/hera_list_test.c.
 */
#ifndef OPENIMP_T32_H264_H
#define OPENIMP_T32_H264_H

#include <stddef.h>
#include <stdint.h>

/* VUI fields an application can set (IMP_Encoder_SetH264Vui / SetH265Vui, #480, #1105) as the vendor's IDR
 * reconfiguration leaves them (the per-SoC / per-codec rules with the vendor addresses: openimp_t32_enc_e1.c);
 * the SPS writers put them in as they are.  All zero = the default parameter sets. */
typedef struct {
    uint8_t signal, format, full;       /* video_signal_type_present, video_format, video_full_range */
    uint8_t desc, prim, trans, matrix;  /* colour_description_present + primaries / transfer / matrix */
    uint8_t restriction;                /* bitstream_restriction_flag */
    uint8_t aspect, aspect_idc;         /* H.265: aspect_ratio_info_present, aspect_ratio_idc */
    uint16_t sar_w, sar_h;              /* H.264: written when both are set; H.265: with idc 255 */
    uint8_t overscan, overscan_ok;      /* overscan_info_present, overscan_appropriate */
    uint8_t vfr;                        /* H.264: fixed_frame_rate_flag 0 */
    uint8_t no_timing;                  /* H.265: vui_timing_info_present_flag 0 */
    uint32_t units, scale;              /* num_units_in_tick / time_scale of the VUI, 0 = from the frame rate */
} T32Vui;

typedef struct {
    uint32_t width, height;             /* picture (cropped) size */
    uint32_t fps_num, fps_den;
    uint32_t bitrate;                   /* bits/s (H.265 level only; the H.264 level has no bitrate check) */
    int init_qp;                        /* pic_init_qp: 26, FIXQP = the I QP (vendor i264e_pps_init) */
    int main_profile;                   /* Main (77, constraint_set1): no 8x8 transform, no scaling lists (#752) */
    T32Vui vui;
    int chroma_qp_offset;               /* PPS chroma_qp_index_offset (both), IMP_Encoder_SetH264TransCfg (#784) */
    uint8_t crop;                       /* IMP_Encoder_SetChnCrop (#784): SPS frame cropping to this window */
    uint32_t crop_x, crop_y, crop_w, crop_h;
} T32H264Seq;

typedef struct {
    int idr;                            /* IDR slice (I), else P */
    uint32_t frame_num;                 /* 0 on IDR */
    uint32_t idr_pic_id;
    int qp;                             /* slice QP */
} T32H264Slice;

#define T32_H264_LOG2_MAX_FRAME_NUM 10u

/* SPS / PPS NAL with a 4-byte start code into @out (>= 64 bytes): length */
/* vendor i264e auto level_idc for the size and frame rate (#502) */
uint32_t t32_h264_level(uint32_t width, uint32_t height, uint32_t fps_num, uint32_t fps_den);
size_t t32_h264_sps(const T32H264Seq *s, uint8_t *out);

/* reduce the SAR *w:*h in place: its aspect_ratio_idc (Table E-1 index, 255 = Extended_SAR, 0 = no SAR) */
uint32_t t32_h264_sar_idc(uint32_t *w, uint32_t *h);
size_t t32_h264_pps(const T32H264Seq *s, uint8_t *out);

/* start code, NAL header and the slice header up to its CABAC alignment,
 * escaped, into @out (>= 32 bytes): length.  @esc carries the escaper's
 * zero count on to the slice data. */
size_t t32_h264_slice_head(const T32H264Seq *s, const T32H264Slice *sl, uint8_t *out, int *esc);

/* copy RBSP bytes with emulation prevention: bytes written (<= 3/2 len + 1) */
size_t t32_h264_escape(uint8_t *dst, const uint8_t *src, size_t len, int *esc);

#endif
