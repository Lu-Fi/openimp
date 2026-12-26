/* #2413 (review E1a-44, E1a-46): the hardware scaling-list tables equal the
 * vendor's.  traces/scaling_vendor.txt holds the CRC-32 of the vendor output
 * (oracle/scaling_oracle.py runs the vendor libimp of each SoC), for the
 * default lists through the EP1 init and for random lists directly. */
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "t40/t40_ep1.h"

int32_t AL_AVC_GenerateHwScalingList(void *scaling, void *scratch);
int32_t AL_AVC_WriteEncHwScalingList(void *scaling, void *scratch,
                                     uint32_t *output);
int32_t AL_AVC_WriteEncHwScalingListT41(void *scaling, void *scratch,
                                        uint32_t *output);
int32_t AL_HEVC_GenerateHwScalingList(void *scaling, void *scratch);
int32_t AL_HEVC_WriteEncHwScalingList(void *scaling, void *scratch,
                                      uint32_t *output);
int32_t AL_HEVC_WriteEncHwScalingListT41(void *scaling, void *scratch,
                                         uint32_t *output);

/* EncHwScalingList.c asserts through the vendor's __assert(..., &_gp) */
char _gp;
int32_t __assert(const char *expr, const char *file, int32_t line,
                 const char *fn, void *gp)
{
    (void)gp;
    fprintf(stderr, "%s:%d %s: %s\n", file, (int)line, fn, expr);
    abort();
}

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

/* the generator of scaling_oracle.py */
static void random_block(uint8_t block[0x600])
{
    uint32_t x = 2413u;
    size_t i;

    for (i = 0; i < 0x600u; ++i) {
        x = x * 1103515245u + 12345u;
        block[i] = (uint8_t)((x >> 16) % 255u + 1u);
    }
}

static int default_table(uint8_t *ep1, size_t size, int t41, int hevc)
{
#if defined(PLATFORM_T41)
    if (!t41)
        return -1;
    return hevc ? openimp_t41_init_hevc_ep1(ep1, size, 1)
                : openimp_t41_init_ep1(ep1, size);
#else
    if (t41)
        return -1;
    return hevc ? openimp_t40_init_hevc_ep1(ep1, size, 1)
                : openimp_t40_init_ep1(ep1, size, 0);
#endif
}

int main(void)
{
    FILE *f = fopen("traces/scaling_vendor.txt", "r");
    unsigned int checked = 0u, failures = 0u;
    char line[128];

    if (!f) {
        perror("traces/scaling_vendor.txt");
        return 1;
    }
    while (fgets(line, sizeof(line), f)) {
        static uint8_t ep1[0x6400u], block[0x600u], scratch[0x6000u];
        char soc[8], codec[8], kind[16];
        unsigned int want;
        uint32_t *table = (uint32_t *)(void *)(ep1 + 0x100u);
        int t41, hevc;
        uint32_t got;

        if (line[0] == '#')
            continue;
        if (sscanf(line, "%7s %7s %15s %x", soc, codec, kind, &want) != 4) {
            fprintf(stderr, "bad line: %s", line);
            return 1;
        }
        t41 = strcmp(soc, "t41") == 0;
        hevc = strcmp(codec, "hevc") == 0;
        memset(ep1, 0x5a, sizeof(ep1));
        if (strcmp(kind, "default") == 0) {
            if (default_table(ep1, sizeof(ep1), t41, hevc) != 0)
                continue;       /* the other build of this test */
        } else {
            random_block(block);
            if (hevc) {
                AL_HEVC_GenerateHwScalingList(block, scratch);
                (t41 ? AL_HEVC_WriteEncHwScalingListT41
                     : AL_HEVC_WriteEncHwScalingList)(block, scratch, table);
            } else {
                AL_AVC_GenerateHwScalingList(block, scratch);
                (t41 ? AL_AVC_WriteEncHwScalingListT41
                     : AL_AVC_WriteEncHwScalingList)(block, scratch, table);
            }
        }
        got = crc32_of(ep1 + 0x100u, hevc ? 0x6200u : 0x15e0u);
        ++checked;
        if (got != want) {
            fprintf(stderr, "%s %s %s lists: table CRC %08x, vendor %08x\n",
                    soc, codec, kind, got, want);
            ++failures;
        }
    }
    fclose(f);
    if (failures || checked < 8u) {
        fprintf(stderr, "scaling lists: %u of %u tables FAIL\n", failures,
                checked);
        return 1;
    }
    puts("scaling-list tables against the vendor: OK");
    return 0;
}
