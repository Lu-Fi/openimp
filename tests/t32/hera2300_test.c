/*
 * H.264 HERA list words of rate-controlled pictures vs the vendor's own list builder (#2300).
 * Every record of the input (stdin) is one picture: the slice block the vendor controller filled
 * (T32 2.2.0; the T33 2.0.2.1 objects are byte-identical) and the words vendor H264E_T32V_SliceInit made
 * from it (tools/t32/hera_slice_oracle.py, unicorn):
 *   P <width> <height> <p picture> <first> <qp>
 *   S <hex of s+0 .. s+0x877>
 *   V <register>:<n-th word of it>:<value> ...
 * Left out: addresses, picture size, ring sharing and the CABAC states (hera_list_test.c has them).
 * Built for the T32 (revision 6) and, with PLATFORM_T33, for the T33 (revision 7).
 */
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#ifdef PLATFORM_T33
#include "t32/openimp_t33_hera.h"
#define REV 7u
#else
#include "t32/openimp_t32_hera.h"
#define REV 6u
#endif

static uint32_t list[2u * T32_HERA_LIST_MAX_PAIRS];
static char line[65536];

static size_t build(const T32HeraH264Pic *p)
{
#ifdef PLATFORM_T33
    T33HeraH264Pic t;

    memset(&t, 0, sizeof(t));
    t.pic = *p;
    return t33_hera_h264_list(&t, list);
#else
    return t32_hera_h264_list(p, list);
#endif
}

static int word(size_t n, unsigned reg, unsigned nth, uint32_t *v)
{
    for (size_t i = 0; i < n; i++)
        if ((list[2 * i + 1] & 0xffffcu) == reg && nth-- == 0) {
            *v = list[2 * i];
            return 1;
        }
    return 0;
}

int main(void)
{
    static uint8_t sl[0x880];
    T32HeraH264Pic p;
    unsigned pics = 0, bad = 0;
    unsigned long words = 0;

    memset(&p, 0, sizeof(p));
    while (fgets(line, sizeof(line), stdin)) {
        char *s = line + 2;

        if (line[0] == 'P') {
            unsigned w, h;

            memset(&p, 0, sizeof(p));
            if (sscanf(s, "%u %u %d %d %d", &w, &h, &p.p_frame, &p.first, &p.qp) != 5)
                return 2;
            p.width = w;
            p.height = h;
            p.section_kb = 64;
            p.rc_slice = sl;
        } else if (line[0] == 'S') {
            for (unsigned i = 0; i < 0x878u; i++) {
                unsigned b;

                if (sscanf(s + 2 * i, "%2x", &b) != 1)
                    return 2;
                sl[i] = (uint8_t)b;
            }
            if (sl[0x874] != REV)
                return 2;
        } else if (line[0] == 'V') {
            size_t n = build(&p);

            pics++;
            for (char *t = strtok(s, " \n"); t; t = strtok(NULL, " \n")) {
                unsigned reg, nth, want;
                uint32_t v = 0;

                if (sscanf(t, "%x:%u:%x", &reg, &nth, &want) != 3)
                    return 2;
                words++;
                if (word(n, reg, nth, &v) && v == want)
                    continue;
                if (bad++ < 12)
                    printf("FAIL picture %u (%s, qp %d) 0x%05x word %u: %#x, vendor %#x\n", pics,
                           p.p_frame ? "P" : "I", p.qp, reg, nth, v, want);
            }
        }
    }
    printf("hera2300: %u pictures, %lu words, %u differ from the vendor\n", pics, words, bad);
    return bad || pics < 20u || words < 10000u;
}
