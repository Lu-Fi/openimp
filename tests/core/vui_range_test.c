/*
 * #2553: the range flag in the stream headers follows the range of the ISP frames.
 *
 * T31 / T40 / T41 (codec-t40.c): SPS of H.264 and H.265.  T21 / T23 (t30_helix_encoder.c): SPS of H.264.
 * The vendor writes limited (T31, T41, T40 H.264), full (T40 H.265) or no signal type (T21, T23); the ISP frames are
 * full range until the application sets a limited CSC preset.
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

enum { NONE = -1 };

#if HELIX
static T30HelixEncoder enc;

static int flag(int hevc)
{
    (void)hevc;
    memset(&enc, 0, sizeof(enc));
    enc.params.width = 1920;
    enc.params.height = 1080;
    enc.params.fps_num = 25;
    enc.params.fps_den = 1;
    t30_init_parameter_sets(&enc);
    assert(enc.sps.b_vui && enc.sps.vui.b_timing_info_present);
    if (!enc.sps.vui.b_signal_type_present)
        return NONE;
    assert(enc.sps.vui.i_vidformat == 5 && enc.sps.vui.b_color_description_present);     /* matrix: vui_matrix_test.c (#2568) */
    return enc.sps.vui.b_fullrange;
}
#else
static ALAvpuContext ctx;

/* the one place with signal type 1, format 5, <flag>, description 1, BT.709 x 3 */
static int flag(int hevc)
{
    uint8_t b[512];
    int n, i, found = 0, value = NONE;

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
    assert(n > 0);
    for (i = 0; i + 30 <= n * 8; i++) {
        uint32_t v = 0;
        int k;

        for (k = 0; k < 30; k++)
            v = v << 1 | (uint32_t)(b[(i + k) >> 3] >> (7 - ((i + k) & 7)) & 1);
        /* 1 101 f 1 00000001 00000001 <matrix> */
        if ((v & ~(1u << 25) & ~0xffu) == (0x35u << 24 | 0x010100u)) {     /* the matrix byte is tested in vui_matrix_test.c (#2554) */
            value = (int)(v >> 25 & 1u);
            found++;
        }
    }
    assert(found == 1);
    return value;
}
#endif

static void expect(const char *what, int avc, int hevc)
{
    int a = flag(0), h = HELIX ? hevc : flag(1);

    printf("%-28s H.264 %2d H.265 %2d\n", what, a, h);
    assert(a == avc && h == hevc);
}

#if HELIX && defined(HELIX_T21_SYNTAX)
/* #2586: an IDR (also a scene-cut one) carries the SPS of the CSC in use; a P picture leaves it alone */
static void sps_refresh_case(void)
{
    memset(&enc, 0, sizeof(enc));
    enc.params.width = 1920;
    enc.params.height = 1080;
    enc.params.fps_num = 25;
    enc.params.fps_den = 1;
    t30_init_parameter_sets(&enc);
    assert(enc.sps.vui.b_fullrange == 1);
    openimp_csc_range_set(3, 4, 0);
    t30_csc_sps_refresh(&enc, 0);
    assert(enc.sps.vui.b_fullrange == 1);
    t30_csc_sps_refresh(&enc, 1);
    assert(enc.sps.vui.b_fullrange == 0);
    openimp_csc_range_set(0, 4, 0);
    puts("sps refresh on IDR: ok");
}
#endif

int main(void)
{
#if HELIX && defined(HELIX_T21_SYNTAX)
    sps_refresh_case();
#endif
    unsetenv("OPENIMP_VUI_RANGE");
    expect("start: ISP full range", 1, 1);
    openimp_csc_range_set(1, 4, 0);
    expect("BT.601 limited", 0, 0);
    openimp_csc_range_set(2, 4, 16);
    expect("BT.709 full", 1, 1);
    openimp_csc_range_set(3, 4, 0);
    expect("BT.709 limited", 0, 0);
    openimp_csc_range_set(4, 4, 0);
    expect("user matrix, Y offset 0", 1, 1);
    openimp_csc_range_set(4, 4, 16);
    expect("user matrix, Y offset 16", 0, 0);
    openimp_csc_range_set(5, 6, 0);
    expect("BT.2020 limited (T32)", 0, 0);
    openimp_csc_range_set(0, 4, 0);
    setenv("OPENIMP_VUI_RANGE", "0", 1);
    setenv("OPENIMP_VUI_MATRIX", "0", 1);       /* T21 / T23: the matrix needs the signal type too (#2568) */
#if defined(PLATFORM_T40) && !defined(PLATFORM_T41)
    expect("OPENIMP_VUI_RANGE=0", 0, 1);
#else
    expect("OPENIMP_VUI_RANGE=0", HELIX ? NONE : 0, 0);
#endif
    puts("vui_range_test: ok");
    return 0;
}
