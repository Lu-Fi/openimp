#ifndef OPENIMP_ENC_HW_SCALING_LIST_H
#define OPENIMP_ENC_HW_SCALING_LIST_H

#include <stdint.h>

/*
 * Hardware scaling-list tables of the AVPU encoder (EP1 + 0x100), byte-equal
 * to vendor libimp T31 1.1.6, T40 1.3.1 and T41 1.2.6 (tests/t41
 * scaling_vendor_test).
 *
 * lists: the scaling-list block of the vendor SPS structure.  0x30..0x35 DC
 * of the 16x16 matrices, 0x36 / 0x39 DC of the 32x32 matrices, then
 * 0x3c + (size * 6 + matrix) * 0x40 the coefficients in raster order (size 0
 * = 4x4 .. 3 = 32x32).  H.264 uses the 4x4 matrices 0..5 and the 8x8
 * matrices 0 and 3.  No entry in use may be 0.
 *
 * scratch: 0x5dd0 bytes, filled by Generate and read by Write.
 * output: 0x15e0 bytes (AVC) or 0x6200 bytes (HEVC).
 */
void AL_AVC_GenerateHwScalingList(const void *lists, void *scratch);
void AL_HEVC_GenerateHwScalingList(const void *lists, void *scratch);
void AL_AVC_WriteEncHwScalingList(const void *lists, const void *scratch,
                                  uint32_t *output);
void AL_AVC_WriteEncHwScalingListT41(const void *lists, const void *scratch,
                                     uint32_t *output);
void AL_HEVC_WriteEncHwScalingList(const void *lists, const void *scratch,
                                   uint32_t *output);
void AL_HEVC_WriteEncHwScalingListT41(const void *lists, const void *scratch,
                                      uint32_t *output);

#endif
