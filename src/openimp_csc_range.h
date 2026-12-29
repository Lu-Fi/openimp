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

/* the six CSC presets of the ISP (tisp_csc_init table, Y row / 65536): 0 BT.601 full, 1 BT.601 limited, 2 BT.709 full,
 * 3 BT.709 limited, 4 BT.2020 full, 5 BT.2020 limited; the limited rows are 219/255 of the full ones (#2572) */
static const float openimp_csc_preset_kr[6] = { 0.29900f, 0.25678f, 0.21260f, 0.18260f, 0.26270f, 0.22560f };

/* index of the preset closest to a Y row (kr as a fraction), -1 if none is within 0.003 */
static inline int openimp_csc_preset_of_coef(float kr)
{
    int i, best = -1;
    float d, bd = 0.003f;

    for (i = 0; i < 6; i++) {
        d = kr - openimp_csc_preset_kr[i];
        d = d < 0 ? -d : d;
        if (d < bd) {
            bd = d;
            best = i;
        }
    }
    return best;
}

/* user matrix: the Y row decides, the closest of the six presets (limited rows too), anything else is "unspecified" */
static inline int openimp_csc_matrix_of_coef(float kr)
{
    int i = openimp_csc_preset_of_coef(kr);

    return i < 0 ? 2 : openimp_csc_matrix_of_mode((unsigned int)i);
}

#if defined(PLATFORM_T32)
/* CSC block words [0] Y row, [1] clip: read once per sensor start, each read maps /dev/mem (AutoVui asks per frame) */
__attribute__((weak, visibility("hidden"))) uint32_t openimp_csc_start_words[2];

static inline void openimp_csc_forget_words(void)
{
    __atomic_store_n(&openimp_csc_start_words[0], 0, __ATOMIC_RELAXED);
    __atomic_store_n(&openimp_csc_start_words[1], 0, __ATOMIC_RELAXED);
}
#endif

/* the ISP starts with its preset: the application's tags are gone (#2581) */
static inline void openimp_csc_reset(void)
{
#if defined(PLATFORM_T32)
    openimp_csc_forget_words();
#endif
    __atomic_store_n(&openimp_csc_limited, 0, __ATOMIC_RELAXED);
    __atomic_store_n(&openimp_csc_matrix, 0, __ATOMIC_RELAXED);
}

/* a CSC setting the driver took: range as above, matrix from the preset or from the user's Y row (kr as a fraction) */
static inline void openimp_csc_set(unsigned int mode, unsigned int user_mode, int y_offset, float kr)
{
    openimp_csc_range_set(mode, user_mode, y_offset);
    __atomic_store_n(&openimp_csc_matrix,
                     mode == user_mode ? openimp_csc_matrix_of_coef(kr) : openimp_csc_matrix_of_mode(mode),
                     __ATOMIC_RELAXED);
}

/*
 * After a sensor start (restart = 1) and after EnableTuning (0): the tags follow the CSC the driver reports, not what
 * the library remembers.  Whether a sensor start goes back to the preset depends on the driver (T41: only after
 * DelSensor / AddSensor, T31: not at all).  rc = result of the Get call: without an answer (no tuning node open) the tags
 * stay until the next EnableTuning; the rest as for openimp_csc_set.
 */
static inline void openimp_csc_sync(int restart, int rc, unsigned int mode, unsigned int user_mode, int y_offset, float kr)
{
#if defined(PLATFORM_T32)
    if (restart)
        openimp_csc_forget_words();
    if (!rc && mode == 0) {             /* also "no call yet": the CSC block decides */
        openimp_csc_reset();
        return;
    }
#else
    (void)restart;
    if (mode == 0 && !__atomic_load_n(&openimp_csc_matrix, __ATOMIC_RELAXED))
        return;                         /* some drivers report 0 until the first call */
#endif
    if (!rc && mode <= user_mode)
        openimp_csc_set(mode, user_mode, y_offset, kr);
}

#if defined(PLATFORM_T32)
/* 0xb048 of the CSC block (Y row: first coefficient in bits 0..8, 1/1024); 0 when it cannot be read.  The library's
 * openimp_t32_sys.c has the real one, a test may bring its own */
#ifdef OPENIMP_CSC_WORD_OWN     /* a test defines its own in the including file */
__attribute__((visibility("hidden"))) uint32_t openimp_t32_csc_word(void);
__attribute__((visibility("hidden"))) uint32_t openimp_t32_csc_clip(void);
#else
__attribute__((weak, visibility("hidden"))) uint32_t openimp_t32_csc_word(void)
{
    return 0;
}

/* 0xb058 of the CSC block: clip table, byte 0 = minimum of Y (0x10 limited, 0 full); 0 when it cannot be read */
__attribute__((weak, visibility("hidden"))) uint32_t openimp_t32_csc_clip(void)
{
    return 0;
}
#endif

static inline uint32_t openimp_csc_start_word(int clip)
{
    uint32_t v = __atomic_load_n(&openimp_csc_start_words[clip], __ATOMIC_RELAXED);

    if (!v) {
        v = clip ? openimp_t32_csc_clip() : openimp_t32_csc_word();
        __atomic_store_n(&openimp_csc_start_words[clip], v, __ATOMIC_RELAXED);
    }
    return v;
}

/* matrix_coefficients of a CSC block word: the Y row decides, anything else (also unread) is "unspecified" (2) */
static inline int openimp_csc_matrix_of_t32_word(uint32_t w)
{
    return w ? openimp_csc_matrix_of_coef((float)(w & 0x1ffu) / 1024.0f) : 2;
}

/* limited range of the start matrix: the Y minimum of the clip table, else the Y row of a limited preset */
static inline int openimp_csc_start_limited(void)
{
    uint32_t clip = openimp_csc_start_word(1), w = openimp_csc_start_word(0);
    int i;

    if (clip)
        return (clip & 0xffu) >= 8;
    i = w ? openimp_csc_preset_of_coef((float)(w & 0x1ffu) / 1024.0f) : -1;
    return i >= 0 && (i & 1);
}

/* #2585: the CSC gamut (0..5, the preset of the API numbering) the block converts with before an application call:
 * the preset of the Y row; -1 when it cannot be read or is none of the six */
static inline int openimp_csc_gamut_start(void)
{
    uint32_t w = openimp_csc_start_word(0);

    return w ? openimp_csc_preset_of_coef((float)(w & 0x1ffu) / 1024.0f) : -1;
}
#endif

/* the matrix in use when the application has set none: T32 / T33 read the CSC block, the others start fixed */
static inline int openimp_csc_start_matrix(void)
{
#if defined(PLATFORM_T32)
    return openimp_csc_matrix_of_t32_word(openimp_csc_start_word(0));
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
#if defined(PLATFORM_T32)
    /* no application call yet: the range of the bin's mode (limited bins exist, #2572) */
    if (!__atomic_load_n(&openimp_csc_matrix, __ATOMIC_RELAXED) && openimp_csc_start_limited())
        return 0;
#endif
    return !__atomic_load_n(&openimp_csc_limited, __ATOMIC_RELAXED);
}

/* video_full_range_flag where the vendor always writes the flag */
static inline int openimp_vui_full_range(int vendor)
{
    int range = openimp_vui_range();

    return range < 0 ? vendor : range;
}

#endif
