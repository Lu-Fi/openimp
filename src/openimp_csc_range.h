/*
 * Luma range of the ISP frames for the range flag in the stream headers (#2553).
 *
 * The ISP of T21, T23, T31, T32, T33, T40 and T41 starts with a full range matrix (Y 0..255). Only a CSC call of the
 * application changes that, so the library follows its own CSC setters. T10 / T20 / T30: the matrix comes from the
 * tuning file of the sensor, the range is not known here.
 * OPENIMP_VUI_RANGE=0 in the environment keeps the vendor's flags.
 *
 * Matrix of the ISP frames for matrix_coefficients (#2554), T31 / T40 / T41 headers: T31 starts with preset 0 (BT.601,
 * tisp_set_csc_version(0), open-tx-isp driver/t31/tx_isp_tuning.c), T40 with standard 2 and T41 with version 2
 * (BT.709, tisp_init). The vendor writes 1 (BT.709) everywhere. OPENIMP_VUI_MATRIX=0 keeps that.
 * T21, T23 start with BT.601 (tisp_init preset 0, open-tx-isp driver/t21/tx_isp_t21_tuning_ctl.h,
 * driver/t23/tx_isp_t23_core.c; measured on .27 / .30, no bin word selects it); the vendor writes no colour
 * description there, OPENIMP_VUI_MATRIX=0 gives that back (#2568).
 * T32, T33: the ISP block converts with the mode of the tuning bin (section 9 byte 91, tisp_csc_init; the API image
 * csc_ap / GetISPCSCAttr stays at mode 0 until an application call), so the start matrix is read from the CSC block,
 * the Y row at 0xb048 (openimp_t32_csc_word), and is "unspecified" (2) when it is none of the three (#2572).
 */
#ifndef OPENIMP_CSC_RANGE_H
#define OPENIMP_CSC_RANGE_H

#include <stdint.h>
#include <stdlib.h>

/* 1 while the application's CSC setting gives limited range; one object per library (weak: every user carries it) */
__attribute__((weak, visibility("hidden"))) int openimp_csc_limited;

/* a CSC setting the driver took: modes 1, 3, 5 are the limited presets, user_mode carries its own Y offset */
static inline void openimp_csc_range_set(unsigned int mode, unsigned int user_mode, int y_offset)
{
    __atomic_store_n(&openimp_csc_limited, mode == user_mode ? y_offset >= 8 : (int)(mode & 1u), __ATOMIC_RELAXED);
}

/* matrix_coefficients of the application's CSC setting, 0 = the SoC's start matrix */
__attribute__((weak, visibility("hidden"))) int openimp_csc_matrix;

#if defined(PLATFORM_T40) || defined(PLATFORM_T41)
#define OPENIMP_CSC_START_MATRIX 1      /* BT.709 */
#else
#define OPENIMP_CSC_START_MATRIX 5      /* BT.601: T21, T23, T31 (fixed in tisp_init, not a bin word) */
#endif

/* ColorGamut / CSC mode -> matrix_coefficients: 0, 1 BT.601 (5), 2, 3 BT.709 (1), 4, 5 BT.2020 (9) */
static inline int openimp_csc_matrix_of_mode(unsigned int mode)
{
    return mode < 2u ? 5 : mode < 4u ? 1 : mode < 6u ? 9 : 2;
}

/* user matrix: the Y row decides (0.299 BT.601, 0.2126 BT.709, 0.2627 BT.2020), anything else is "unspecified" */
static inline int openimp_csc_matrix_of_coef(float kr)
{
    static const float ref[3] = { 0.299f, 0.2126f, 0.2627f };
    static const int code[3] = { 5, 1, 9 };
    int i;

    for (i = 0; i < 3; i++)
        if (kr > ref[i] - 0.01f && kr < ref[i] + 0.01f)
            return code[i];
    return 2;
}

/* a CSC setting the driver took: range as above, matrix from the preset or from the user's Y row (kr as a fraction) */
static inline void openimp_csc_set(unsigned int mode, unsigned int user_mode, int y_offset, float kr)
{
    openimp_csc_range_set(mode, user_mode, y_offset);
    __atomic_store_n(&openimp_csc_matrix,
                     mode == user_mode ? openimp_csc_matrix_of_coef(kr) : openimp_csc_matrix_of_mode(mode),
                     __ATOMIC_RELAXED);
}

#if defined(PLATFORM_T32)
/* 0xb048 of the CSC block (Y row: first coefficient in bits 0..8, 1/1024); 0 when it cannot be read.  The library's
 * openimp_t32_sys.c has the real one, a test may bring its own */
#ifdef OPENIMP_CSC_WORD_OWN     /* a test defines its own in the including file */
__attribute__((visibility("hidden"))) uint32_t openimp_t32_csc_word(void);
#else
__attribute__((weak, visibility("hidden"))) uint32_t openimp_t32_csc_word(void)
{
    return 0;
}
#endif

/* matrix_coefficients of a CSC block word: the Y row decides, anything else (also unread) is "unspecified" (2) */
static inline int openimp_csc_matrix_of_t32_word(uint32_t w)
{
    return w ? openimp_csc_matrix_of_coef((float)(w & 0x1ffu) / 1024.0f) : 2;
}
#endif

/* the matrix in use when the application has set none: T32 / T33 read the CSC block, the others start fixed */
static inline int openimp_csc_start_matrix(void)
{
#if defined(PLATFORM_T32)
    return openimp_csc_matrix_of_t32_word(openimp_t32_csc_word());
#else
    return OPENIMP_CSC_START_MATRIX;
#endif
}

/* matrix_coefficients of the stream headers (primaries and transfer stay 1 like the vendor's AutoVui on T32) */
static inline unsigned int openimp_vui_matrix(void)
{
    const char *e = getenv("OPENIMP_VUI_MATRIX");
    int m = __atomic_load_n(&openimp_csc_matrix, __ATOMIC_RELAXED);

    if (e && e[0] == '0')
        return 1;
    return (unsigned int)(m ? m : openimp_csc_start_matrix());
}

/* T21 / T23 / T32 / T33 (#2568): the vendor writes no colour description at all, so OPENIMP_VUI_MATRIX=0 means
 * "none" there, 0 = off.  Otherwise the matrix of the CSC in use */
static inline unsigned int openimp_vui_matrix_or_none(void)
{
    const char *e = getenv("OPENIMP_VUI_MATRIX");
    int m = __atomic_load_n(&openimp_csc_matrix, __ATOMIC_RELAXED);

    if (e && e[0] == '0')
        return 0;
    return (unsigned int)(m ? m : openimp_csc_start_matrix());
}

/* range of the frames: 1 full, 0 limited, -1 leave the vendor's stream headers alone */
static inline int openimp_vui_range(void)
{
    const char *e = getenv("OPENIMP_VUI_RANGE");

    if (e && e[0] == '0')
        return -1;
    return !__atomic_load_n(&openimp_csc_limited, __ATOMIC_RELAXED);
}

/* video_full_range_flag where the vendor always writes the flag */
static inline int openimp_vui_full_range(int vendor)
{
    int range = openimp_vui_range();

    return range < 0 ? vendor : range;
}

#endif
