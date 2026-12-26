/* #604: T41 HEVC default scaling-list tables in EP1 equal the vendor 1.2.6
 * AL_HEVC_WriteEncHwScalingList output (run on the T41 .34 with the default
 * lists: CRC-32 of the 0x6200 bytes 0x66244e9a; the T31/T40 coefficient
 * order gives a different table). */
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include "t40/t40_ep1.h"

#include <stdlib.h>
#include <sys/mman.h>

int32_t AL_AVC_GenerateHwScalingList(void *scaling, void *scratch);
int32_t AL_HEVC_GenerateHwScalingList(void *scaling, void *scratch);
int32_t AL_HEVC_WriteEncHwScalingListT41(void *scaling, void *scratch,
                                         uint32_t *output);

/* EncHwScalingList.c asserts through the vendor's __assert(..., &_gp);
 * the host test supplies both (no <assert.h>: glibc declares __assert) */
char _gp;
int32_t __assert(const char *expr, const char *file, int32_t line,
                 const char *fn, void *gp)
{
    (void)gp;
    fprintf(stderr, "%s:%d %s: %s\n", file, (int)line, fn, expr);
    abort();
}

#define CHECK(x) do { if (!(x)) { \
    fprintf(stderr, "%s:%d: CHECK(%s) failed\n", __FILE__, __LINE__, #x); \
    return 1; } } while (0)

static uint32_t crc32_of(const uint8_t *p, size_t n)
{
    uint32_t c = 0xffffffffu;
    size_t i;
    int k;

    for (i = 0; i < n; ++i) {
        c ^= p[i];
        for (k = 0; k < 8; ++k)
            c = (c >> 1) ^ (0xedb88320u & (0u - (c & 1u)));
    }
    return ~c;
}

int main(void)
{
    static uint8_t plain[0x6400u];
    static uint8_t scl[0x6400u];

    CHECK(openimp_t41_init_hevc_ep1(plain, sizeof(plain), 0) == 0);
    CHECK(openimp_t41_init_hevc_ep1(scl, sizeof(scl), 1) == 0);
    /* lambda unchanged, tables only from EP1+0x100 */
    CHECK(memcmp(plain, scl, 0x100u) == 0);
    CHECK(crc32_of(scl + 0x100u, 0x6200u) == 0x66244e9au);
    /* E1b-54 (#2367): the AVC scaling list scratch travels as a pointer;
     * as int32_t a 64-bit host build cut the calloc address (crash) */
    {
        static uint8_t avc[0x6400u];
        static uint8_t low_scaling[0x400u], low_scratch[0x6000u];
        uint8_t *high = mmap((void *)0x7e0000000000ull, 0x8000u,
                             PROT_READ | PROT_WRITE,
                             MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);

        CHECK(openimp_t41_init_ep1(avc, sizeof(avc)) == 0);
        CHECK(high != MAP_FAILED && (uintptr_t)high > 0xffffffffu);
        memset(high, 0, 0x8000u);
        memset(high, 16, 0x400u);           /* flat lists */
        memset(low_scaling, 16, 0x400u);
        AL_AVC_GenerateHwScalingList(low_scaling, low_scratch);
        AL_AVC_GenerateHwScalingList(high, high + 0x1000u);
        CHECK(memcmp(high + 0x1000u, low_scratch, sizeof(low_scratch)) == 0);
        munmap(high, 0x8000u);
    }
    /* #2413: lists that are not symmetric (bytes 1..255 of this generator);
     * CRC-32 of the table vendor libimp T41 1.2.6 makes of them (unicorn
     * run).  The 8x8 coefficients go out column by column. */
    {
        static uint8_t lists[0x600u], scratch[0x6000u];
        static uint32_t table[0x6200u / 4u];
        uint32_t x = 2413u;
        size_t i;

        for (i = 0; i < sizeof(lists); ++i) {
            x = x * 1103515245u + 12345u;
            lists[i] = (uint8_t)((x >> 16) % 255u + 1u);
        }
        AL_HEVC_GenerateHwScalingList(lists, scratch);
        AL_HEVC_WriteEncHwScalingListT41(lists, scratch, table);
        CHECK(crc32_of((const uint8_t *)table, sizeof(table)) ==
              0x735845c3u);
    }
    puts("T41 HEVC scaling-list EP1: OK");
    return 0;
}
