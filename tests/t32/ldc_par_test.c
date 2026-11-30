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

/* a block as tools/t32/ldc_block_check.py / check_ldc_block.sh build it: 1920x1080, R2 887 */
static void blk(uint8_t *b, unsigned w, unsigned h, unsigned k1, unsigned k2, unsigned zoom, unsigned len)
{
    good(b, w, h);
    put(b, 16 + 28, k1);
    put(b, 16 + 32, k2);
    put(b, 16 + 36, zoom);
    put(b, 16 + 40, zoom);
    put(b, 16 + 44, 887);
    put(b, 16 + 48, len);
}

/* ldc_par_test FILE...: one verdict line per file (ENDS / HANGS), exit 1 if one hangs: the cross-check against the Python tool */
static int files(int n, char **v)
{
    int i, bad = 0;

    for (i = 0; i < n; i++) {
        uint8_t b[LDC_PAR_BUF];
        struct ldc_rows_res r;
        enum ldc_rows_err e;
        size_t len;
        FILE *f = fopen(v[i], "rb");

        if (!f)
            return 2;
        memset(b, 0, sizeof(b));
        len = fread(b, 1, sizeof(b), f);
        fclose(f);
        e = len < LDC_PAR_HDR + 52 ? LDC_ROWS_SIZE : ldc_rows_check(b + LDC_PAR_HDR, &r);
        printf("%s %s\n", v[i], e == LDC_ROWS_OK ? "ENDS" : "HANGS");
        bad |= e != LDC_ROWS_OK;
    }
    return bad;
}

int main(int argc, char **argv)
{
    uint8_t b[LDC_PAR_BUF];
    struct ldc_rows_res r;

    if (argc > 1)
        return files(argc - 1, argv + 1);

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
    /* the row rule (#978): which blocks the engine finishes */
    blk(b, 1920, 1080, 0, 0, 2048, 0x020c0f0f); expect("k=0 zoom 2048 hangs (Y last row = h - 1)", ldc_rows_check(b + 16, &r), LDC_ROWS_Y);
    expect("k=0 zoom 2048: highest row h - 1", (int)(r.hi >> 10), 1079);
    blk(b, 1920, 1080, 0, 0, 2043, 0x020c0f0f); expect("k=0 zoom 2043 ends", ldc_rows_check(b + 16, &r), LDC_ROWS_OK);
    blk(b, 1920, 1080, 0, 0, 2043, 0x020c0f00); expect("burst 0 hangs", ldc_rows_check(b + 16, &r), LDC_ROWS_BURST);
    blk(b, 1920, 1080, 0, 0, 2043, 0x020c0f10); expect("burst 16 hangs", ldc_rows_check(b + 16, &r), LDC_ROWS_BURST);
    blk(b, 1920, 1080, 0, 0, 2043, 0x020c000f); expect("burst 2 = 0 hangs", ldc_rows_check(b + 16, &r), LDC_ROWS_BURST);
    blk(b, 1920, 1080, 0, 0, 2043, 0x020c100f); expect("burst 2 = 16 hangs", ldc_rows_check(b + 16, &r), LDC_ROWS_BURST);
    blk(b, 1920, 1080, 0, 0, 2043, 0x0201010f); expect("burst 2 = 1 ends", ldc_rows_check(b + 16, &r), LDC_ROWS_OK);
    blk(b, 1920, 1080, 300, 100, 2048, 0x020c0f0f); expect("k1 300 k2 100 zoom 2048 ends", ldc_rows_check(b + 16, &r), LDC_ROWS_OK);
    blk(b, 1920, 1080, 300 | 0x200, 100, 2048 | 0x1000, 0x020c0f0f);
    expect("k1 / zoom high bits ignored", ldc_rows_check(b + 16, &r), LDC_ROWS_OK);
    blk(b, 1920, 1080, 0x200, 0x200, 2043, 0x020c0f0f); expect("k1 / k2 bit 9 ignored", ldc_rows_check(b + 16, &r), LDC_ROWS_OK);
    blk(b, 1920, 1080, 0x200, 0, 2100, 0x020c0f0f); expect("k1 bit 9 ignored: k = 0 zoom 2100 hangs", ldc_rows_check(b + 16, &r), LDC_ROWS_Y);
    blk(b, 1920, 1080, 511, 0, 2100, 0x020c0f0f); expect("k1 511 zoom 2100 ends", ldc_rows_check(b + 16, &r), LDC_ROWS_OK);
    blk(b, 1920, 1080, 0, 0, 4095, 0x020c0f0f); expect("zoom 4095 hangs", ldc_rows_check(b + 16, &r), LDC_ROWS_Y);
    blk(b, 1920, 1080, 0, 0, 0, 0x020c0f0f); expect("zoom 0 ends", ldc_rows_check(b + 16, &r), LDC_ROWS_OK);
    blk(b, 1, 1080, 0, 0, 2043, 0x020c0f0f); expect("width 1", ldc_rows_check(b + 16, &r), LDC_ROWS_SIZE);
    blk(b, 1920, 1, 0, 0, 2043, 0x020c0f0f); expect("height 1", ldc_rows_check(b + 16, &r), LDC_ROWS_SIZE);
    blk(b, 8193, 1080, 0, 0, 2043, 0x020c0f0f); expect("width 8193", ldc_rows_check(b + 16, &r), LDC_ROWS_SIZE);
    blk(b, 1920, 1080, 0, 0, 2043, 0x020c0f0f); put(b, 16 + 44, 0xffffffffu);
    expect("R2 0xffffffff (UV 4 * R2 above 32 bits) ends as in Python", ldc_rows_check(b + 16, &r), LDC_ROWS_OK);
    if (fails)
        return 1;
    puts("ldc_par_test: ok");
    return 0;
}
