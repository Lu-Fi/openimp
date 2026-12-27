/*
 * Luma range of the ISP frames for the range flag in the stream headers (#2553).
 *
 * The ISP of T21, T23, T31, T32, T33, T40 and T41 starts with a full range matrix (Y 0..255). Only a CSC call of the
 * application changes that, so the library follows its own CSC setters. T10 / T20 / T30: the matrix comes from the
 * tuning file of the sensor, the range is not known here.
 * OPENIMP_VUI_RANGE=0 in the environment keeps the vendor's flags.
 */
#ifndef OPENIMP_CSC_RANGE_H
#define OPENIMP_CSC_RANGE_H

#include <stdlib.h>

/* 1 while the application's CSC setting gives limited range; one object per library (weak: every user carries it) */
__attribute__((weak, visibility("hidden"))) int openimp_csc_limited;

/* a CSC setting the driver took: modes 1, 3, 5 are the limited presets, user_mode carries its own Y offset */
static inline void openimp_csc_range_set(unsigned int mode, unsigned int user_mode, int y_offset)
{
    __atomic_store_n(&openimp_csc_limited, mode == user_mode ? y_offset >= 8 : (int)(mode & 1u), __ATOMIC_RELAXED);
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
