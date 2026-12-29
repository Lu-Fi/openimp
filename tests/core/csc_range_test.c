/*
 * #2581 / #2583: colour tags of the stream headers after an ISP restart, and the T32 / T33 start matrix and range
 * read from the CSC block (all six presets, limited rows included).  Header only, no encoder needed.
 */
#include <assert.h>
#include <stdint.h>
#include <stdio.h>

#define OPENIMP_CSC_WORD_OWN 1
#include "openimp_csc_range.h"

static uint32_t word, clip;
uint32_t openimp_t32_csc_word(void) { return word; }
uint32_t openimp_t32_csc_clip(void) { return clip; }

#define YROW(kr) ((uint32_t)((kr) * 1024.0f + 0.5f))

int main(void)
{
    /* Y rows of the six presets (tisp_csc_init table / 65536) -> matrix_coefficients */
    static const struct { float kr; int want; } rows[] = {
        { 0.29900f, 5 }, { 0.25678f, 5 }, { 0.21260f, 1 }, { 0.18260f, 1 }, { 0.26270f, 9 }, { 0.22560f, 9 },
        { 0.5f, 2 },
    };
    unsigned i;

    for (i = 0; i < sizeof(rows) / sizeof(rows[0]); i++) {
        int got = openimp_csc_matrix_of_t32_word(YROW(rows[i].kr)), user = openimp_csc_matrix_of_coef(rows[i].kr);

        printf("kr %.4f: bin %d user %d want %d\n", rows[i].kr, got, user, rows[i].want);
        assert(got == rows[i].want && user == rows[i].want);
    }

    /* bin start range: the clip table, else the preset of the Y row */
    openimp_csc_reset();
    word = YROW(0.25678f); clip = 0xf0eb1010u;
    assert(openimp_vui_range() == 0);                       /* limited bin, no application call */
    openimp_csc_reset();                                    /* the block is read once per sensor start (#2609) */
    clip = 0; assert(openimp_vui_range() == 0);             /* clip not readable: limited Y row */
    openimp_csc_reset();
    word = YROW(0.299f); assert(openimp_vui_range() == 1);
    openimp_csc_reset();
    word = YROW(0.25678f); clip = 0xff00ff00u; assert(openimp_vui_range() == 1);

    /* #2585: AutoVui's gamut before an application call = the preset of the bin */
    openimp_csc_reset();
    for (i = 0; i < 6; i++) {
        openimp_csc_reset();
        word = YROW(openimp_csc_preset_kr[i]);
        assert(openimp_csc_gamut_start() == (int)i);
    }
    openimp_csc_reset();
    word = YROW(0.5f); assert(openimp_csc_gamut_start() == -1);
    openimp_csc_reset();
    word = 0; assert(openimp_csc_gamut_start() == -1);

    /* an application call, then an ISP restart in the same process */
    openimp_csc_reset();
    word = YROW(0.299f); clip = 0;
    openimp_csc_set(3, 6, 0, 0.0f);                         /* BT.709 limited */
    assert(openimp_vui_range() == 0 && openimp_vui_matrix() == 1);
    openimp_csc_reset();
    assert(openimp_vui_range() == 1);
    assert(openimp_vui_matrix() == 5);                      /* BT.601 block again */
    puts("csc_range_test: ok");
    return 0;
}
