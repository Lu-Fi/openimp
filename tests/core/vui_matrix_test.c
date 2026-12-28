/*
 * #2554: matrix_coefficients in the H.264 / H.265 headers (T31, T40, T41) follows the matrix of the ISP's CSC.
 * T31 starts with BT.601 (5), T40 / T41 with BT.709 (1); the application's CSC calls change it, from the next IDR.
 * Bit-exact: the VUI video signal block "1 101 f 1 <prim 8> <trans 8> <matrix 8>" is searched in the SPS.
 */
#include <assert.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#if defined(PLATFORM_T21) || defined(PLATFORM_T23)
#define HELIX 1
#include "t30/t30_helix_encoder.c"
#include "t30/h264enc/set.c"
#else
#define HELIX 0
#include "t40/codec-t40.c"
#include "t40/t31_hevc_headers.c"
#endif

int openimp_log_level = 0;
void imp_log_emit(int prio, const char *tag, const char *fmt, ...)
{
    (void)prio; (void)tag; (void)fmt;
}

#if HELIX
static T30HelixEncoder enc;
#else
static ALAvpuContext ctx;
#endif

/* the matrix byte of the one video signal block (primaries 1, transfer 1), -1 if there is none or several */
static int matrix(int hevc)
{
    uint8_t b[512];
    int n, i, found = 0, value = -1;

#if HELIX
    (void)hevc;
    memset(&enc, 0, sizeof(enc));
    enc.params.width = 1920;
    enc.params.height = 1080;
    enc.params.fps_num = 25;
    enc.params.fps_den = 1;
    t30_init_parameter_sets(&enc);
    assert(t30_generate_headers(&enc) == 0);
    memset(b, 0, sizeof(b));
    n = (int)enc.headers_size < (int)sizeof(b) ? (int)enc.headers_size : (int)sizeof(b);
    memcpy(b, enc.headers, (size_t)n);
    if (n > 40)
        n = 40;                         /* the SPS only, the PPS has no VUI */
#else
    memset(&ctx, 0, sizeof(ctx));
    memset(b, 0, sizeof(b));
    ctx.enc_w = 1920;
    ctx.enc_h = 1080;
    ctx.fps_num = 25;
    ctx.fps_den = 1;
    ctx.profile = 2;
    if (hevc) {
        OpenIMPT31HevcConfig config;

        avpu_t31_hevc_config(&ctx, &config);
        n = openimp_t31_hevc_write_sps(b, sizeof(b), &config);
    } else {
        n = avpu_generate_sps_rbsp(b, &ctx);
    }
#endif
    assert(n > 0);
    for (i = 0; i + 30 <= n * 8; i++) {
        uint32_t v = 0;
        int k;

        for (k = 0; k < 30; k++)
            v = v << 1 | (uint32_t)(b[(i + k) >> 3] >> (7 - ((i + k) & 7)) & 1);
        /* 1 101 f 1 00000001 00000001 <matrix> */
        if ((v & ~(1u << 25) & ~0xffu) == (0x35u << 24 | 0x010100u)) {
            value = (int)(v & 0xffu);
            found++;
        }
    }
    assert(found == 1 || (HELIX && found == 0 && getenv("OPENIMP_VUI_MATRIX")));     /* none: OPENIMP_VUI_MATRIX=0 */
    return value;
}

static void expect(const char *what, int want)
{
    int a = matrix(0), h = matrix(1);

    printf("%-34s H.264 %d H.265 %d\n", what, a, h);
    assert(a == want && h == want);
}

int main(void)
{
#if defined(PLATFORM_T31) || HELIX
    const int start = 5;
#else
    const int start = 1;
#endif
    unsetenv("OPENIMP_VUI_MATRIX");
    expect("start: the ISP's own matrix", start);
    openimp_csc_set(0, 4, 0, 0.0f);
    expect("preset BT.601 full", 5);
    openimp_csc_set(1, 4, 16, 0.0f);
    expect("preset BT.601 limited", 5);
    openimp_csc_set(2, 4, 0, 0.0f);
    expect("preset BT.709 full", 1);
    openimp_csc_set(3, 4, 16, 0.0f);
    expect("preset BT.709 limited", 1);
    openimp_csc_set(4, 4, 0, 0.299f);
    expect("user matrix, Y row of BT.601", 5);
    openimp_csc_set(4, 4, 0, 0.2126f);
    expect("user matrix, Y row of BT.709", 1);
    openimp_csc_set(4, 4, 0, 0.2627f);
    expect("user matrix, Y row of BT.2020", 9);
    openimp_csc_set(4, 4, 16, 0.2568f);
    expect("user matrix, Y row of BT.601 limited", 5);      /* #2583: was BT.2020 */
    openimp_csc_set(4, 4, 16, 0.1826f);
    expect("user matrix, Y row of BT.709 limited", 1);
    openimp_csc_set(4, 4, 16, 0.2256f);
    expect("user matrix, Y row of BT.2020 limited", 9);
    openimp_csc_set(4, 4, 0, 0.5f);
    expect("user matrix, unknown Y row", 2);
    openimp_csc_set(3, 4, 16, 0.0f);
    openimp_csc_reset();                                    /* #2581: ISP restart, tags back to the start matrix */
    expect("after an ISP restart", start);
    openimp_csc_set(0, 4, 0, 0.0f);
    setenv("OPENIMP_VUI_MATRIX", "0", 1);
    expect("OPENIMP_VUI_MATRIX=0 (vendor)", HELIX ? -1 : 1);
    puts("vui_matrix_test: ok");
    return 0;
}
