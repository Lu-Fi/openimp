/*
 * E2-29 (#2379): t30_radix_build_cmdlist() must refuse a list that does not
 * fit the caller's buffer BEFORE writing past it.  The encoder buffer is
 * 20480 bytes (5120 words).  A 1080p picture with real (non-zero, varying)
 * per-CU QP offsets run-length codes to one byte per CU16: 8160 bytes =
 * 2040 QP-table words = 8160 list words, far past the buffer.  The test puts
 * a canary behind a 5120-word buffer and checks that it survives and that
 * the builder returns 0; a list that fits must still be built unchanged.
 */
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include "t30/radix/t30_radix_cmdlist.h"
#include "radix_case.h"

#define CAP_WORDS   (20480u / 4u)
#define CANARY      0xdeadbeefu
#define GUARD_WORDS 16384u

#ifdef RADIX_OLD_API
#define BUILD(si, l, cap, st, q) t30_radix_build_cmdlist(si, l, st, q)
#else
#define BUILD(si, l, cap, st, q) t30_radix_build_cmdlist(si, l, cap, st, q)
#endif

int main(void)
{
    static uint8_t si[T30_RADIX_SI_SIZE], state[256];
    static uint32_t qpt[2048], small_qpt[256], list[CAP_WORDS + GUARD_WORDS];
    static uint32_t ref[8192];
    const uint32_t ctb16 = (1920u / 16u) * (1088u / 16u);   /* 8160 CU16 */
    const uint32_t words = (ctb16 + 3u) / 4u;               /* 2040 */
    size_t n, nref;
    int bad = 0;

    (void)radix_hash;

    /* real CU QP offsets: alternating -2/+3 per CU16, one byte per CU */
    for (uint32_t i = 0; i < words; i++) {
        uint32_t w = 0;
        for (unsigned b = 0; b < 4; b++)
            w |= (uint32_t)(uint8_t)((((i * 4u + b) & 1u) ? 3 : -2) & 0x3f) << (8 * b);
        qpt[i] = w;
    }
    radix_rng = 0x2083u;
    radix_make_case(5, si, state, small_qpt);
    rsi_set_u16(si, RSI_FRAME_WIDTH, 1920);
    rsi_set_u16(si, RSI_FRAME_HEIGHT, 1080);
    rsi_set_u16(si, RSI_QP_TABLE_LEN, (uint16_t)words);
    for (uint32_t i = 0; i < CAP_WORDS + GUARD_WORDS; i++)
        list[i] = CANARY;
    n = BUILD(si, list, CAP_WORDS, state, qpt);
    for (uint32_t i = CAP_WORDS; i < CAP_WORDS + GUARD_WORDS; i++) {
        if (list[i] != CANARY) {
            printf("1080p QP table: canary at word %u overwritten (list %zu words, cap %u)\n",
                   i, n, CAP_WORDS);
            bad++;
            break;
        }
    }
    if (n != 0) {
        printf("1080p QP table: builder returned %zu words, want 0 (cap %u)\n", n, CAP_WORDS);
        bad++;
    }

    /* a list that fits is unchanged by the capacity argument */
    radix_rng = 0x2083u;
    radix_make_case(5, si, state, small_qpt);
    nref = BUILD(si, ref, 8192u, state, small_qpt);
    radix_rng = 0x2083u;
    radix_make_case(5, si, state, small_qpt);
    n = BUILD(si, list, nref, state, small_qpt);
    if (n != nref || memcmp(list, ref, nref * 4u) != 0) {
        printf("exact-fit list differs: %zu vs %zu words\n", n, nref);
        bad++;
    }
#ifndef RADIX_OLD_API
    radix_rng = 0x2083u;
    radix_make_case(5, si, state, small_qpt);
    list[nref - 2] = CANARY;
    n = BUILD(si, list, nref - 2, state, small_qpt);
    if (n != 0 || list[nref - 2] != CANARY) {
        printf("cap one pair short: returned %zu, wrote past the cap\n", n);
        bad++;
    }
#endif
    printf("radix_cmdlist_cap_test: %s\n", bad ? "FAIL" : "PASS");
    return bad != 0;
}
