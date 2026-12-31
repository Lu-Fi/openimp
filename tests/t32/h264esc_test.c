/* #1823: t32_h264_escape takes eight bytes without a zero at once; the output must be that of the plain byte loop, also
 * when the slice data comes in pieces (sections) and the zero run crosses a piece. */
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "t32/openimp_t32_h264.h"

static size_t plain(uint8_t *dst, const uint8_t *src, size_t len, int *esc)
{
    size_t i, n = 0;
    int zeros = *esc;

    for (i = 0; i < len; i++) {
        if (zeros >= 2 && src[i] <= 3) {
            dst[n++] = 3;
            zeros = 0;
        }
        dst[n++] = src[i];
        zeros = src[i] ? 0 : zeros + 1;
    }
    *esc = zeros;
    return n;
}

int main(void)
{
    static uint8_t src[600], a[1000], b[1000];
    unsigned c, esc3 = 0;

    srand(1823);
    for (c = 0; c < 200000; c++) {
        size_t len = (size_t)rand() % sizeof(src), i, at = 0, na = 0, nb = 0;
        unsigned dens = 1u + (unsigned)rand() % 40u;
        int ea = rand() % 3, eb = ea;

        for (i = 0; i < len; i++)
            src[i] = (unsigned)rand() % dens ? (uint8_t)rand() : (uint8_t)(rand() % 5 ? 0 : rand() % 5);
        memset(a, 0xee, sizeof(a));
        memset(b, 0xee, sizeof(b));
        while (at < len) {
            size_t n = (size_t)rand() % (len - at) + 1u;

            na += plain(a + na, src + at, n, &ea);
            nb += t32_h264_escape(b + nb, src + at, n, &eb);
            at += n;
            if (na != nb || ea != eb)
                break;
        }
        esc3 += na > len;
        if (na != nb || ea != eb || memcmp(a, b, sizeof(a))) {
            printf("h264esc: FAIL case %u len %zu: %zu / %zu bytes, zeros %d / %d\n", c, len, na, nb, ea, eb);
            return 1;
        }
    }
    printf("h264esc: ok (200000 cases, %u with inserted bytes)\n", esc3);
    return esc3 < 1000;
}
