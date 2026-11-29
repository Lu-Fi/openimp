/* T32 offline LDC parameter file guard (openimp #978, beyond vendor): every refusal and the accepted vendor layout. */
#include <stdio.h>
#include <string.h>
#include "t32/openimp_t32_ldc_par.h"

static int fails;
static void expect(const char *what, int got, int want)
{
    if (got != want) {
        printf("ldc_par_test: FAIL %s: %d, expected %d\n", what, got, want);
        fails++;
    }
}

static void put(uint8_t *b, unsigned off, uint32_t v)
{
    b[off] = (uint8_t)v; b[off + 1] = (uint8_t)(v >> 8); b[off + 2] = (uint8_t)(v >> 16); b[off + 3] = (uint8_t)(v >> 24);
}

/* the layout of the vendor ldc_lut_1920_1080_t32.bin: [0x444][crc]["PRJ007"] then the block (+12 width, +16 height) */
static void good(uint8_t *b, unsigned w, unsigned h)
{
    memset(b, 0, LDC_PAR_BUF);
    put(b, 0, 0x444);
    put(b, 4, 0x8b22d641);
    memcpy(b + 8, "PRJ007", 6);
    put(b, 16 + 12, w);
    put(b, 16 + 16, h);
    put(b, 16 + 20, w);
    put(b, 16 + 24, w);
}

int main(void)
{
    uint8_t b[LDC_PAR_BUF];

    good(b, 1920, 1080); expect("vendor layout 1920x1080", ldc_par_check(b, 1092, sizeof(b), 1920, 1080), LDC_PAR_OK);
    good(b, 1920, 1080); expect("size 1091", ldc_par_check(b, 1091, sizeof(b), 1920, 1080), LDC_PAR_SIZE);
    good(b, 1920, 1080); expect("size 1093", ldc_par_check(b, 1093, sizeof(b), 1920, 1080), LDC_PAR_SIZE);
    good(b, 1920, 1080); expect("size 0", ldc_par_check(b, 0, sizeof(b), 1920, 1080), LDC_PAR_SIZE);
    good(b, 1920, 1080); expect("buffer 1092 (vendor malloc)", ldc_par_check(b, 1092, 1092, 1920, 1080), LDC_PAR_BUFSZ);
    good(b, 1920, 1080); expect("buffer 1111", ldc_par_check(b, 1092, LDC_PAR_BUF - 1, 1920, 1080), LDC_PAR_BUFSZ);
    good(b, 1920, 1080); expect("buffer 1112", ldc_par_check(b, 1092, LDC_PAR_BUF, 1920, 1080), LDC_PAR_OK);
    good(b, 1920, 1080); put(b, 0, 0x443); expect("word0 0x443", ldc_par_check(b, 1092, sizeof(b), 1920, 1080), LDC_PAR_WORD0);
    good(b, 1920, 1080); put(b, 0, 0); expect("word0 0", ldc_par_check(b, 1092, sizeof(b), 1920, 1080), LDC_PAR_WORD0);
    good(b, 1920, 1080); b[8] = 'X'; expect("ident PRJ00X..", ldc_par_check(b, 1092, sizeof(b), 1920, 1080), LDC_PAR_IDENT);
    good(b, 1920, 1080); b[13] = '8'; expect("ident PRJ008", ldc_par_check(b, 1092, sizeof(b), 1920, 1080), LDC_PAR_IDENT);
    good(b, 1920, 1080); expect("channel width differs", ldc_par_check(b, 1092, sizeof(b), 1280, 1080), LDC_PAR_DIM);
    good(b, 1920, 1080); expect("channel height differs", ldc_par_check(b, 1092, sizeof(b), 1920, 720), LDC_PAR_DIM);
    good(b, 1920, 1080); expect("channel 0x0", ldc_par_check(b, 1092, sizeof(b), 0, 0), LDC_PAR_DIM);
    good(b, 0, 0);       expect("block 0x0 (all-zero default) vs 0x0 job", ldc_par_check(b, 1092, sizeof(b), 0, 0), LDC_PAR_DIM);
    good(b, 0, 1080);    expect("block width 0", ldc_par_check(b, 1092, sizeof(b), 0, 1080), LDC_PAR_DIM);
    good(b, 1920, 0);    expect("block height 0", ldc_par_check(b, 1092, sizeof(b), 1920, 0), LDC_PAR_DIM);
    good(b, 1920, 1080); put(b, 16 + 12, 0x10000 | 1920); expect("width high bits", ldc_par_check(b, 1092, sizeof(b), 1920, 1080), LDC_PAR_DIM);
    good(b, 640, 360);   expect("other size 640x360", ldc_par_check(b, 1092, sizeof(b), 640, 360), LDC_PAR_OK);
    if (fails)
        return 1;
    puts("ldc_par_test: ok");
    return 0;
}
