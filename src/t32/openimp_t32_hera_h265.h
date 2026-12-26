/*
 * OpenIMP T32 HERA H.265 command lists (#294, planned; not a release gate).
 *
 * Same list format as H.264 (openimp_t32_hera.h: value / VLD | TERM |
 * checksum | offset pairs, EFE STAT = 1 then CFGC TERM).  The picture is
 * coded in CTBs of 64 by the engine's HEVC path (BC / SDE / IPRED / MD /
 * TFM / DBLK / SAO / STC blocks); libimp loads the CABAC context states
 * into BC 0x61000 (145) and SDE 0x69000 (152).
 *
 * t32_hera_h265_list() writes the list of one picture.  The register order
 * and the defaults are vendor libimp 2.2.0's at FIXQP (generated table,
 * tools/t32/hera_h265_table.py; QP bands for the analysis defaults that
 * follow the QP); sizes, addresses, QP fields and the CABAC states are
 * computed here (states: the T30 Radix HEVC init, src/t30/radix).  Fixed
 * QP: the hardware QP generator stays off.
 *
 * Reconstruction / reference: the H.264 ring (t32_hera_ring_*): an I
 * picture at the ring's base, each P picture T32_HERA_RING_EXTRA rows
 * before its reference.  A P picture after a P picture also reads the
 * analysis output of the last one (EMC 0x90034, the AI buffer).
 */
#ifndef OPENIMP_T32_HERA_H265_H
#define OPENIMP_T32_HERA_H265_H

#include <stddef.h>
#include <stdint.h>

#include "t32/openimp_t32_hera.h"

#define T32_HERA5_LIST_MAX_PAIRS 1024u  /* I 692, P 840 */
#define T32_HERA5_LIST_BYTES     (T32_HERA5_LIST_MAX_PAIRS * 8u)

/* analysis buffers (one work buffer since #2408, t32_hera_h265_work_fill): EMC 0x9000c
 * (+ 0x90038), 0x90024, 0x90028, 0x90050 (+ 0x90018 / 0x90034 without the still map,
 * else ai_m), 0x9002c */
enum { T32_HERA5_CPS, T32_HERA5_A24, T32_HERA5_QPT, T32_HERA5_AI, T32_HERA5_A2C, T32_HERA5_AUX };

typedef struct {
    uint32_t width, height;             /* picture size: width multiple of 16, height of 8 */
    int p_frame;                        /* 0 I (IDR), 1 P (one reference) */
    int after_p;                        /* P: the picture before was a P */
    int first;                          /* the channel's first picture (an I) */
    int qp;                             /* 0..51 */
    uint32_t src_y, src_c, src_stride;  /* NV12 source */
    uint32_t ring_y, ring_y_end;        /* reconstruction ring, luma: base, beyond */
    uint32_t ring_c, ring_c_end;        /* chroma */
    uint32_t recon_y, recon_c;          /* this picture's reconstruction in the ring */
    uint32_t ref_y, ref_c;              /* P: the reference in the ring */
    uint32_t bs0, bs1;                  /* stream: one buffer (bs1 0) or two halves */
    uint32_t section_kb;                /* 0: no sections; else BSFULL after this many KiB */
    uint32_t aux[T32_HERA5_AUX];        /* analysis buffers (t32_hera_h265_work_fill) */
    uint32_t ai_m;                      /* EMC 0x90018 (#2408): 0 = aux[T32_HERA5_AI]; with the
                                         * still map the vendor's area after the AI table */
    const uint8_t *rc_slice;            /* NULL (FIXQP), or the H.265 controller's slice block
                                         * (T65_SLICE_BYTES, vendor layout; revision 6, #720) */
    int noshare;                        /* T32 list: SetRdBufShare(0) (#99 row 37), vendor 2.2.0 */
    int chroma_qp_offset;               /* T33: SetH265TransCfg (#784), -12..12, cb = cr */
    int motion_quality;                 /* SetMotionQuality enable latched at the last IDR (#784 T33, #2396 T32) */
} T32HeraH265Pic;

/*
 * #2408: the vendor's one analysis work buffer (H265E_T32V_SliceInit reads its
 * addresses from the controller's slice block, VPI_set_sliceinfo s+0x2e0..):
 * n32 = 32x32 units, a16 / a60 = 16 / 96 bytes a unit rounded to 256: CPS at 0,
 * GDR rows (0x90024) at a60, ROI QP (0x90028, 4 bytes a unit) at a60 + a16, AI
 * (0x90050) after it, 0x90018 = AI (+ a16 with the still map), motion search
 * (0x9002c) a16 after 0x90018.  @size: the buffer for both cases.
 */
uint32_t t32_hera_h265_work_size(uint32_t width, uint32_t height);
/*
 * The picture's analysis addresses in the work buffer at @pa (@va, @size bytes)
 * into @p (aux[], ai_m): from the controller's tables when @span (t32_rc_h265_tables:
 * @tab, @off) fits, else the vendor layout without the still map.  Copied are only
 * the tables of @wrote (#2506): the engine leaves a picture's analysis output at
 * 0x90018 and the next P picture reads it at 0x90034, the vendor controller never
 * writes there.  Returns the first byte copied and sets *@n to the bytes up to the
 * last one copied (0: none), for the cache write-back.
 */
uint32_t t32_hera_h265_work_fill(T32HeraH265Pic *p, uint32_t pa, uint8_t *va, uint32_t size,
                                 const uint8_t *tab, const uint32_t *off, uint32_t span, uint32_t wrote,
                                 uint32_t *n);

/* the list into @list (T32_HERA5_LIST_MAX_PAIRS * 2 words): pairs written, 0 on bad input */
size_t t32_hera_h265_list(const T32HeraH265Pic *p, uint32_t *list);

#endif
