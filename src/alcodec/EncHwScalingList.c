/*
 * Quantizer tables of the AVPU encoder for scaling lists.  A list entry m
 * becomes one forward coefficient per QP % 6 (quantizer scale / m) and stays
 * as it is for the inverse direction; Write puts both into the order the
 * hardware reads.  See EncHwScalingList.h for the blocks.
 */
#include "alcodec/EncHwScalingList.h"

#include <string.h>

static const int16_t avc_quant_4x4[6 * 16] = {
    13107, 8066, 13107, 8066, 8066, 5243, 8066, 5243, 13107, 8066, 13107, 8066, 8066, 5243, 8066, 5243,
    11916, 7490, 11916, 7490, 7490, 4660, 7490, 4660, 11916, 7490, 11916, 7490, 7490, 4660, 7490, 4660,
    10082, 6554, 10082, 6554, 6554, 4194, 6554, 4194, 10082, 6554, 10082, 6554, 6554, 4194, 6554, 4194,
    9362, 5825, 9362, 5825, 5825, 3647, 5825, 3647, 9362, 5825, 9362, 5825, 5825, 3647, 5825, 3647,
    8192, 5243, 8192, 5243, 5243, 3355, 5243, 3355, 8192, 5243, 8192, 5243, 5243, 3355, 5243, 3355,
    7282, 4559, 7282, 4559, 4559, 2893, 4559, 2893, 7282, 4559, 7282, 4559, 4559, 2893, 4559, 2893,
};

static const int16_t avc_quant_8x8[6 * 64] = {
    13107, 12222, 16777, 12222, 13107, 12222, 16777, 12222, 12222, 11428, 15481, 11428, 12222, 11428, 15481, 11428,
    16777, 15481, 20972, 15481, 16777, 15481, 20972, 15481, 12222, 11428, 15481, 11428, 12222, 11428, 15481, 11428,
    13107, 12222, 16777, 12222, 13107, 12222, 16777, 12222, 12222, 11428, 15481, 11428, 12222, 11428, 15481, 11428,
    16777, 15481, 20972, 15481, 16777, 15481, 20972, 15481, 12222, 11428, 15481, 11428, 12222, 11428, 15481, 11428,
    11916, 11058, 14980, 11058, 11916, 11058, 14980, 11058, 11058, 10826, 14290, 10826, 11058, 10826, 14290, 10826,
    14980, 14290, 19174, 14290, 14980, 14290, 19174, 14290, 11058, 10826, 14290, 10826, 11058, 10826, 14290, 10826,
    11916, 11058, 14980, 11058, 11916, 11058, 14980, 11058, 11058, 10826, 14290, 10826, 11058, 10826, 14290, 10826,
    14980, 14290, 19174, 14290, 14980, 14290, 19174, 14290, 11058, 10826, 14290, 10826, 11058, 10826, 14290, 10826,
    10082, 9675, 12710, 9675, 10082, 9675, 12710, 9675, 9675, 8943, 11985, 8943, 9675, 8943, 11985, 8943,
    12710, 11985, 15978, 11985, 12710, 11985, 15978, 11985, 9675, 8943, 11985, 8943, 9675, 8943, 11985, 8943,
    10082, 9675, 12710, 9675, 10082, 9675, 12710, 9675, 9675, 8943, 11985, 8943, 9675, 8943, 11985, 8943,
    12710, 11985, 15978, 11985, 12710, 11985, 15978, 11985, 9675, 8943, 11985, 8943, 9675, 8943, 11985, 8943,
    9362, 8931, 11984, 8931, 9362, 8931, 11984, 8931, 8931, 8228, 11259, 8228, 8931, 8228, 11259, 8228,
    11984, 11259, 14913, 11259, 11984, 11259, 14913, 11259, 8931, 8228, 11259, 8228, 8931, 8228, 11259, 8228,
    9362, 8931, 11984, 8931, 9362, 8931, 11984, 8931, 8931, 8228, 11259, 8228, 8931, 8228, 11259, 8228,
    11984, 11259, 14913, 11259, 11984, 11259, 14913, 11259, 8931, 8228, 11259, 8228, 8931, 8228, 11259, 8228,
    8192, 7740, 10486, 7740, 8192, 7740, 10486, 7740, 7740, 7346, 9777, 7346, 7740, 7346, 9777, 7346,
    10486, 9777, 13159, 9777, 10486, 9777, 13159, 9777, 7740, 7346, 9777, 7346, 7740, 7346, 9777, 7346,
    8192, 7740, 10486, 7740, 8192, 7740, 10486, 7740, 7740, 7346, 9777, 7346, 7740, 7346, 9777, 7346,
    10486, 9777, 13159, 9777, 10486, 9777, 13159, 9777, 7740, 7346, 9777, 7346, 7740, 7346, 9777, 7346,
    7282, 6830, 9118, 6830, 7282, 6830, 9118, 6830, 6830, 6428, 8640, 6428, 6830, 6428, 8640, 6428,
    9118, 8640, 11570, 8640, 9118, 8640, 11570, 8640, 6830, 6428, 8640, 6428, 6830, 6428, 8640, 6428,
    7282, 6830, 9118, 6830, 7282, 6830, 9118, 6830, 6830, 6428, 8640, 6428, 6830, 6428, 8640, 6428,
    9118, 8640, 11570, 8640, 9118, 8640, 11570, 8640, 6830, 6428, 8640, 6428, 6830, 6428, 8640, 6428,
};

static const uint32_t hevc_quant[6] = {
    419430, 372827, 328965, 294337, 262144, 233016,
};

/* order of the coefficients in the hardware table; NULL = raster */
static const uint8_t order_columns_4x4[16] = {
    0, 4, 8, 12, 1, 5, 9, 13, 2, 6, 10, 14, 3, 7, 11, 15,
};

static const uint8_t order_columns_8x8[64] = {
    0, 8, 16, 24, 32, 40, 48, 56, 1, 9, 17, 25, 33, 41, 49, 57,
    2, 10, 18, 26, 34, 42, 50, 58, 3, 11, 19, 27, 35, 43, 51, 59,
    4, 12, 20, 28, 36, 44, 52, 60, 5, 13, 21, 29, 37, 45, 53, 61,
    6, 14, 22, 30, 38, 46, 54, 62, 7, 15, 23, 31, 39, 47, 55, 63,
};

/* T31 / T40: the upper and lower 4x4 half of each half block in turn */
static const uint8_t order_half_columns_8x8[64] = {
    0, 8, 16, 24, 1, 9, 17, 25, 32, 40, 48, 56, 33, 41, 49, 57,
    2, 10, 18, 26, 3, 11, 19, 27, 34, 42, 50, 58, 35, 43, 51, 59,
    4, 12, 20, 28, 5, 13, 21, 29, 36, 44, 52, 60, 37, 45, 53, 61,
    6, 14, 22, 30, 7, 15, 23, 31, 38, 46, 54, 62, 39, 47, 55, 63,
};

static const uint8_t order_half_rows_8x8[64] = {
    0, 1, 2, 3, 8, 9, 10, 11, 4, 5, 6, 7, 12, 13, 14, 15,
    16, 17, 18, 19, 24, 25, 26, 27, 20, 21, 22, 23, 28, 29, 30, 31,
    32, 33, 34, 35, 40, 41, 42, 43, 36, 37, 38, 39, 44, 45, 46, 47,
    48, 49, 50, 51, 56, 57, 58, 59, 52, 53, 54, 55, 60, 61, 62, 63,
};

enum { SIZE_4X4, SIZE_8X8, SIZE_16X16, SIZE_32X32 };

#define LIST_DC_16X16 0x30u     /* matrices 0..5 */
#define LIST_DC_32X32 0x36u     /* matrices 0 and 3 */

static const uint8_t *list_of(const void *lists, unsigned int size,
                              unsigned int matrix)
{
    return (const uint8_t *)lists + 0x3cu + (size * 6u + matrix) * 0x40u;
}

/* The scratch as the vendor lays it out: per direction (matrices 0..2 and
 * 3..5) and QP % 6 a block of 0x7d0 bytes with the 32x32 matrix, then three
 * 16x16, 8x8 and 4x4 ones and the DC values. */
static uint32_t scratch_at(unsigned int size, unsigned int matrix,
                           unsigned int qp)
{
    static const uint32_t base[4] = { 0x700u, 0x400u, 0x100u, 0u };

    return ((matrix / 3u * 6u + qp) * 0x7d0u + base[size] +
            matrix % 3u * (size == SIZE_4X4 ? 0x40u : 0x100u)) / 4u;
}

static uint32_t scratch_dc_at(unsigned int size, unsigned int matrix,
                              unsigned int qp)
{
    return ((matrix / 3u * 6u + qp) * 0x7d0u +
            (size == SIZE_32X32 ? 0x7ccu : 0x7c0u)) / 4u + matrix % 3u;
}

void AL_AVC_GenerateHwScalingList(const void *lists, void *scratch)
{
    uint32_t *out = scratch;
    unsigned int qp, matrix, i;

    for (qp = 0u; qp < 6u; ++qp) {
        for (matrix = 0u; matrix < 6u; ++matrix) {
            const uint8_t *list = list_of(lists, SIZE_4X4, matrix);
            uint32_t *to = out + scratch_at(SIZE_4X4, matrix, qp);

            for (i = 0u; i < 16u; ++i)
                to[i] = (((uint32_t)avc_quant_4x4[qp * 16u + i] << 4) +
                         list[i] / 2u) / list[i];
        }
        for (matrix = 0u; matrix < 6u; matrix += 3u) {
            const uint8_t *list = list_of(lists, SIZE_8X8, matrix);
            uint32_t *to = out + scratch_at(SIZE_8X8, matrix, qp);

            for (i = 0u; i < 64u; ++i)
                to[i] = (((uint32_t)avc_quant_8x8[qp * 64u + i] << 4) +
                         list[i] / 2u) / list[i];
        }
    }
}

void AL_HEVC_GenerateHwScalingList(const void *lists, void *scratch)
{
    const uint8_t *dc = lists;
    uint32_t *out = scratch;
    unsigned int qp, size, matrix, i;

    for (qp = 0u; qp < 6u; ++qp) {
        for (size = SIZE_4X4; size <= SIZE_32X32; ++size) {
            unsigned int step = size == SIZE_32X32 ? 3u : 1u;

            for (matrix = 0u; matrix < 6u; matrix += step) {
                const uint8_t *list = list_of(lists, size, matrix);
                uint32_t *to = out + scratch_at(size, matrix, qp);

                for (i = 0u; i < (size == SIZE_4X4 ? 16u : 64u); ++i)
                    to[i] = hevc_quant[qp] / list[i];
            }
        }
        for (matrix = 0u; matrix < 6u; ++matrix)
            out[scratch_dc_at(SIZE_16X16, matrix, qp)] =
                hevc_quant[qp] / dc[LIST_DC_16X16 + matrix];
        for (matrix = 0u; matrix < 6u; matrix += 3u)
            out[scratch_dc_at(SIZE_32X32, matrix, qp)] =
                hevc_quant[qp] / dc[LIST_DC_32X32 + matrix];
    }
}

/* inverse direction: the list bytes, four to a word */
static uint32_t *write_inverse(uint32_t *out, const uint8_t *list,
                               unsigned int count, const uint8_t *order)
{
    unsigned int i;

    for (i = 0u; i < count; i += 4u) {
        uint32_t word = 0u;
        unsigned int k;

        for (k = 0u; k < 4u; ++k)
            word |= (uint32_t)list[order ? order[i + k] : i + k] << (8u * k);
        *out++ = word;
    }
    return out;
}

/* forward direction: one word per coefficient */
static uint32_t *write_forward(uint32_t *out, const uint32_t *coeffs,
                               unsigned int count, const uint8_t *order)
{
    unsigned int i;

    for (i = 0u; i < count; ++i)
        *out++ = coeffs[order ? order[i] : i];
    return out;
}

static uint32_t *write_zeros(uint32_t *out, unsigned int count)
{
    memset(out, 0, count * sizeof(*out));
    return out + count;
}

static void avc_write(const void *lists, const uint32_t *scratch,
                      uint32_t *out, const uint8_t *order_8x8)
{
    unsigned int qp, matrix;

    for (matrix = 0u; matrix < 6u; matrix += 3u)
        out = write_inverse(out, list_of(lists, SIZE_8X8, matrix), 64u,
                            order_8x8);
    for (matrix = 0u; matrix < 6u; ++matrix)
        out = write_inverse(out, list_of(lists, SIZE_4X4, matrix), 16u, NULL);
    for (qp = 0u; qp < 6u; ++qp)
        for (matrix = 0u; matrix < 6u; matrix += 3u)
            out = write_forward(out, scratch +
                                scratch_at(SIZE_8X8, matrix, qp), 64u,
                                order_8x8);
    for (qp = 0u; qp < 6u; ++qp)
        for (matrix = 0u; matrix < 6u; ++matrix)
            out = write_forward(out, scratch +
                                scratch_at(SIZE_4X4, matrix, qp), 16u, NULL);
}

static void hevc_write(const void *lists, const uint32_t *scratch,
                       uint32_t *out, const uint8_t *order_8x8)
{
    const uint8_t *dc = (const uint8_t *)lists + LIST_DC_16X16;
    const uint8_t *dc_32 = (const uint8_t *)lists + LIST_DC_32X32;
    unsigned int qp, matrix;

    for (matrix = 0u; matrix < 6u; matrix += 3u)
        out = write_inverse(out, list_of(lists, SIZE_32X32, matrix), 64u,
                            order_columns_8x8);
    for (matrix = 0u; matrix < 6u; ++matrix)
        out = write_inverse(out, list_of(lists, SIZE_16X16, matrix), 64u,
                            order_columns_8x8);
    for (matrix = 0u; matrix < 6u; ++matrix)
        out = write_inverse(out, list_of(lists, SIZE_8X8, matrix), 64u,
                            order_8x8);
    for (matrix = 0u; matrix < 6u; ++matrix)
        out = write_inverse(out, list_of(lists, SIZE_4X4, matrix), 16u,
                            order_columns_4x4);
    for (matrix = 0u; matrix < 6u; matrix += 3u)
        *out++ = dc[matrix] | (uint32_t)dc[matrix + 1u] << 8 |
                 (uint32_t)dc[matrix + 2u] << 16;
    out = write_zeros(out, 6u);
    *out++ = dc_32[0] | (uint32_t)dc_32[3] << 8;
    out = write_zeros(out, 7u);

    for (qp = 0u; qp < 6u; ++qp)
        for (matrix = 0u; matrix < 6u; matrix += 3u)
            out = write_forward(out, scratch +
                                scratch_at(SIZE_32X32, matrix, qp), 64u,
                                order_columns_8x8);
    for (qp = 0u; qp < 6u; ++qp)
        for (matrix = 0u; matrix < 6u; matrix += 3u)
            *out++ = scratch[scratch_dc_at(SIZE_32X32, matrix, qp)];
    out = write_zeros(out, 4u);
    for (qp = 0u; qp < 6u; ++qp)
        for (matrix = 0u; matrix < 6u; ++matrix)
            out = write_forward(out, scratch +
                                scratch_at(SIZE_16X16, matrix, qp), 64u,
                                order_columns_8x8);
    for (qp = 0u; qp < 6u; ++qp)
        for (matrix = 0u; matrix < 6u; ++matrix)
            *out++ = scratch[scratch_dc_at(SIZE_16X16, matrix, qp)];
    out = write_zeros(out, 4u);
    for (qp = 0u; qp < 6u; ++qp)
        for (matrix = 0u; matrix < 6u; ++matrix)
            out = write_forward(out, scratch +
                                scratch_at(SIZE_8X8, matrix, qp), 64u,
                                order_8x8);
    for (qp = 0u; qp < 6u; ++qp)
        for (matrix = 0u; matrix < 6u; ++matrix)
            out = write_forward(out, scratch +
                                scratch_at(SIZE_4X4, matrix, qp), 16u,
                                order_columns_4x4);
}

void AL_AVC_WriteEncHwScalingList(const void *lists, const void *scratch,
                                  uint32_t *output)
{
    avc_write(lists, scratch, output, order_half_rows_8x8);
}

void AL_AVC_WriteEncHwScalingListT41(const void *lists, const void *scratch,
                                     uint32_t *output)
{
    avc_write(lists, scratch, output, NULL);
}

void AL_HEVC_WriteEncHwScalingList(const void *lists, const void *scratch,
                                   uint32_t *output)
{
    hevc_write(lists, scratch, output, order_half_columns_8x8);
}

/* The T41 vendor 1.2.6 writes the 8x8 coefficients column by column like the
 * 16x16 / 32x32 ones (#2413), not in the order of T31 / T40 (#604).  The
 * H.265 default lists are symmetric and cannot tell columns from rows. */
void AL_HEVC_WriteEncHwScalingListT41(const void *lists, const void *scratch,
                                      uint32_t *output)
{
    hevc_write(lists, scratch, output, order_columns_8x8);
}
