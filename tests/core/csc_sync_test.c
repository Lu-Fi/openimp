/*
 * #2607: the colour tags follow what the driver reports after a sensor start and after EnableTuning.
 * #2609: the CSC block of T32 / T33 (each read maps /dev/mem) is read once per sensor start.
 * Built per SoC; header only.  The calls into it from the ISP files are checked in vui_range.mk.
 */
#include <assert.h>
#include <stdint.h>
#include <stdio.h>

#define OPENIMP_CSC_WORD_OWN 1
#include "openimp_csc_range.h"

#if defined(PLATFORM_T32)
static uint32_t word = 0x106, clip = 0xf0eb1010u;       /* bin: BT.601 limited */
static int reads;
uint32_t openimp_t32_csc_word(void) { reads++; return word; }
uint32_t openimp_t32_csc_clip(void) { reads++; return clip; }
#define USER 6
#define START_RANGE 0
#define START_MATRIX 5
#else
#define USER 4
#define START_RANGE 1
#define START_MATRIX OPENIMP_CSC_START_MATRIX
#endif

#define TAGS(r, m) assert(openimp_vui_range() == (r) && openimp_vui_matrix() == (m))

int main(void)
{
    int i;

    openimp_csc_reset();
    TAGS(START_RANGE, START_MATRIX);
    openimp_csc_sync(0, 0, 0, USER, 0, 0.0f);           /* driver without a call yet: the start preset */
    TAGS(START_RANGE, START_MATRIX);

    openimp_csc_set(3, USER, 0, 0.0f);                  /* application: BT.709 limited */
    openimp_csc_sync(1, 0, 3, USER, 0, 0.0f);           /* the driver kept it over the sensor start */
    TAGS(0, 1);
    openimp_csc_sync(1, 0, OPENIMP_CSC_START_MATRIX == 1 ? 2 : 0, USER, 0, 0.0f);       /* the core init dropped it */
    TAGS(START_RANGE, START_MATRIX);

    openimp_csc_reset();                                /* new session, the driver kept the last one's */
    openimp_csc_sync(0, 0, 3, USER, 0, 0.0f);
    TAGS(0, 1);
    openimp_csc_reset();
    openimp_csc_sync(0, 0, USER, USER, 16, 0.2126f);    /* a user matrix with its own offset */
    TAGS(0, 1);
    openimp_csc_sync(0, 0, USER + 1, USER, 0, 0.0f);    /* not a mode: nothing changes */
    TAGS(0, 1);

    openimp_csc_sync(0, -1, 0, USER, 0, 0.0f);          /* no answer after EnableTuning: nothing changes */
    TAGS(0, 1);
    openimp_csc_sync(1, -1, 0, USER, 0, 0.0f);          /* no tuning node at a sensor start: EnableTuning asks again */
    TAGS(0, 1);

#if defined(PLATFORM_T32)
    openimp_csc_reset();
    reads = 0;
    for (i = 0; i < 1000; i++)
        assert(openimp_csc_gamut_start() == 1 && openimp_vui_range() == 0 && openimp_vui_matrix() == 5);
    printf("csc block reads in 1000 frames: %d\n", reads);
    assert(reads == 2);
    word = 0xda; clip = 0xff00ff00u;                    /* another bin at the next sensor start */
    openimp_csc_sync(1, 0, 0, USER, 0, 0.0f);
    assert(openimp_csc_gamut_start() == 2 && openimp_vui_range() == 1 && openimp_vui_matrix() == 1);
    openimp_csc_reset();
    word = 0;                                           /* not readable yet: asked again */
    assert(openimp_csc_gamut_start() == -1);
    word = 0xda;
    assert(openimp_csc_gamut_start() == 2);
#else
    (void)i;
#endif
    puts("csc_sync_test: ok");
    return 0;
}
