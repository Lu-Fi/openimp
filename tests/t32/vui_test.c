/*
 * T32 / T33 SetH264Vui / SetH265Vui -> next IDR's SPS (#1105).
 *
 * The expected SPS NALs are vendor streams: T32 libimp 2.2.0 on the PRJ007 module (gc4653, 1920x1080, 15 fps CBR,
 * tools/t32/t32_trace_sample X commands vui0 / vui1 / vui2 and their H.265 twins) and T33 libimp 2.0.2.1 (T33L
 * module, same commands).  Built with the vendor 2.x headers (T32_HEADERS) and -DPLATFORM_T33 for the T33 rules.
 * The H.265 all-zero block is the one place OpenIMP differs on purpose: the vendor writes an extra
 * vui_hrd_parameters_present bit without timing (non-conforming SPS), OpenIMP the H.265 syntax.
 */
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <imp/imp_common.h>
#include <imp/imp_encoder.h>
#define OPENIMP_CSC_WORD_OWN 1

#include "openimp_csc_range.h"
#include "t32/openimp_t32_enc_e1.h"
#include "t32/openimp_t32_h264.h"
#include "t32/openimp_t32_h265.h"

/* ---- stubs for what openimp_t32_enc_e1.c takes from the encoder / ISP units ---- */
static T32EncChnInfo chn;
int OpenIMP_T32_EncChnQuery(int encChn, T32EncChnInfo *ci)
{
    if (encChn != 0 || !chn.codec)
        return -1;
    *ci = chn;
    return 0;
}
int OpenIMP_T32_CscGamut(void) { return -1; }
int OpenIMP_T32_EncMotionQualityOn(int encChn) { (void)encChn; return 0; }
int OpenIMP_T32_EncQpgAIOn(int encChn) { (void)encChn; return 0; }

static int fails;

static void hex(char *o, const uint8_t *b, size_t n)
{
    size_t i;

    for (i = 0; i < n; i++)
        sprintf(o + 2 * i, "%02x", b[i]);
    o[2 * n] = 0;
}

static void expect(const char *what, const uint8_t *nal, size_t n, const char *want)
{
    char got[512];

    hex(got, nal + 4, n - 4);              /* without the start code */
    if (strcmp(got, want)) {
        printf("FAIL %s\n  got  %s\n  want %s\n", what, got, want);
        fails++;
    } else {
        printf("ok   %s\n", what);
    }
}

static void chan(int codec)
{
    memset(&chn, 0, sizeof(chn));
    chn.codec = codec;
    chn.width = 1920;
    chn.height = 1080;
    chn.fps_num = 15;
    chn.fps_den = 1;
    OpenIMP_T32_E1Reset(0, &chn);
}

static void h264_case(const char *name, const IMPEncoderH264Vui *v, const char *want)
{
    T32H264Seq s;
    T32Vui vui;
    uint8_t out[128];

    memset(&s, 0, sizeof(s));
    s.width = 1920;
    s.height = 1080;
    s.fps_num = 15;
    s.fps_den = 1;
    s.init_qp = 26;
    chan(1);
    if (v) {
        if (IMP_Encoder_SetH264Vui(0, v) != 0) {
            printf("FAIL %s: SetH264Vui\n", name);
            fails++;
        }
        if (!OpenIMP_T32_E1AtIdr(0, &vui)) {
            printf("FAIL %s: no VUI at the IDR\n", name);
            fails++;
        }
        s.vui = vui;
    }
    expect(name, out, t32_h264_sps(&s, out), want);
}

static void h265_case(const char *name, const IMPEncoderH265Vui *v, const char *want)
{
    T32H265Seq s;
    T32Vui vui;
    uint8_t out[T32_H265_PARAM_MAX + 8];

    memset(&s, 0, sizeof(s));
    s.width = 1920;
    s.height = 1080;
    s.fps_num = 15;
    s.fps_den = 1;
    s.rc_mode = 1;
    s.bitrate = 2000;
    chan(2);
    if (v) {
        if (IMP_Encoder_SetH265Vui(0, v) != 0) {
            printf("FAIL %s: SetH265Vui\n", name);
            fails++;
        }
        if (!OpenIMP_T32_E1AtIdr(0, &vui)) {
            printf("FAIL %s: no VUI at the IDR\n", name);
            fails++;
        }
        s.vui = vui;
    }
    expect(name, out, t32_h265_sps(&s, out), want);
}

/* the getter block after the IDR (vendor i264e_reconfig_vui_get / I265eReconfig::getVui), hex of the zeroed struct */
static void getter(const char *name, int hevc, const char *want)
{
    uint8_t g[32];
    char got[80];

    memset(g, 0, sizeof(g));
    if (hevc)
        IMP_Encoder_GetH265Vui(0, (IMPEncoderH265Vui *)g);
    else
        IMP_Encoder_GetH264Vui(0, (IMPEncoderH264Vui *)g);
    hex(got, g, hevc ? sizeof(IMPEncoderH265Vui) : sizeof(IMPEncoderH264Vui));
    if (strcmp(got, want)) {
        printf("FAIL %s getter\n  got  %s\n  want %s\n", name, got, want);
        fails++;
    } else {
        printf("ok   %s getter\n", name);
    }
}

/* the video signal of the next IDR: "none", or the range flag; and what the getter shows then */
static void range(const char *name, int codec, int set, int present, int full, int want)
{
    static T32Vui vui;
    int got, shown;

    if (set) {
        if (codec == 1) {
            IMPEncoderH264Vui v;

            IMP_Encoder_GetH264Vui(0, &v);
            v.vuiVideoSignal.video_signal_type_present_flag = present;
            v.vuiVideoSignal.video_full_range_flag = full;
            IMP_Encoder_SetH264Vui(0, &v);
        } else {
            IMPEncoderH265Vui v;

            IMP_Encoder_GetH265Vui(0, &v);
            v.vuiVideoSignal.video_signal_type_present_flag = present;
            v.vuiVideoSignal.video_full_range_flag = full;
            IMP_Encoder_SetH265Vui(0, &v);
        }
    }
    OpenIMP_T32_E1AtIdr(0, &vui);
    got = vui.full;
    if (codec == 1) {
        IMPEncoderH264Vui v;

        IMP_Encoder_GetH264Vui(0, &v);
        shown = v.vuiVideoSignal.video_signal_type_present_flag && v.vuiVideoSignal.video_full_range_flag;
    } else {
        IMPEncoderH265Vui v;

        IMP_Encoder_GetH265Vui(0, &v);
        shown = v.vuiVideoSignal.video_signal_type_present_flag && v.vuiVideoSignal.video_full_range_flag;
    }
    if (got != want || shown != want || !vui.signal || vui.format != 5) {
        printf("FAIL %s codec %d: full range %d, getter %d, want %d\n", name, codec, got, shown, want);
        fails++;
    } else {
        printf("ok   %s codec %d: full range %d\n", name, codec, got);
    }
}

/* #2553: the frames are full range until a limited CSC preset; a video signal of the application stays */
static void range_cases(void)
{
    int codec;

    for (codec = 1; codec <= 2; codec++) {
        openimp_csc_range_set(0, 6, 0);
        chan(codec);
        range("first IDR", codec, 0, 0, 0, 1);
        openimp_csc_range_set(3, 6, 0);
        range("CSC limited", codec, 0, 0, 0, 0);
        openimp_csc_range_set(2, 6, 0);
        range("CSC full", codec, 0, 0, 0, 1);
        range("application: limited", codec, 1, 1, 0, 0);
        range("application: limited, next IDR", codec, 0, 0, 0, 0);
        openimp_csc_range_set(1, 6, 0);
        chan(codec);
        range("application: full, CSC limited", codec, 1, 1, 1, 1);
        range("application: full, next IDR", codec, 0, 0, 0, 1);
    }
    openimp_csc_range_set(0, 6, 0);
}

/* #2568: matrix of the next IDR: -1 none, else prim 1, trans 1 and the matrix; and what the getter shows */
static void matrix(const char *name, int codec, int app, int want)
{
    static T32Vui vui;
    int got, shown;

    if (app) {          /* the application sets a video signal without a colour description */
        if (codec == 1) {
            IMPEncoderH264Vui v;

            IMP_Encoder_GetH264Vui(0, &v);
            v.vuiVideoSignal.video_signal_type_present_flag = 1;
            v.vuiVideoSignal.colour_description_present_flag = 0;
            v.vuiVideoSignal.colour_primaries = v.vuiVideoSignal.transfer_characteristics =
                v.vuiVideoSignal.matrix_coefficients = 2;      /* 2.2.0 H.264: the description is "any of them != 2" */
            IMP_Encoder_SetH264Vui(0, &v);
        } else {
            IMPEncoderH265Vui v;

            IMP_Encoder_GetH265Vui(0, &v);
            v.vuiVideoSignal.video_signal_type_present_flag = 1;
            v.vuiVideoSignal.colour_description_present_flag = 0;
            v.vuiVideoSignal.colour_primaries = v.vuiVideoSignal.transfer_characteristics =
                v.vuiVideoSignal.matrix_coefficients = 2;      /* 2.2.0 H.264: the description is "any of them != 2" */
            IMP_Encoder_SetH265Vui(0, &v);
        }
    }
    OpenIMP_T32_E1AtIdr(0, &vui);
    got = vui.desc && vui.prim == 1 && vui.trans == 1 ? vui.matrix : -1;
    if (codec == 1) {
        IMPEncoderH264Vui v;

        IMP_Encoder_GetH264Vui(0, &v);
        shown = v.vuiVideoSignal.colour_description_present_flag ? v.vuiVideoSignal.matrix_coefficients : -1;
    } else {
        IMPEncoderH265Vui v;

        IMP_Encoder_GetH265Vui(0, &v);
        shown = v.vuiVideoSignal.colour_description_present_flag ? v.vuiVideoSignal.matrix_coefficients : -1;
    }
    if (got != want || shown != want) {
        printf("FAIL %s codec %d: matrix %d, getter %d, want %d\n", name, codec, got, shown, want);
        fails++;
    } else {
        printf("ok   %s codec %d: matrix %d\n", name, codec, got);
    }
}

/* #2584: Get, change the aspect ratio only, Set: the library's own colour tags are not the application's */
static void roundtrip(int codec)
{
    if (codec == 1) {
        IMPEncoderH264Vui v;

        IMP_Encoder_GetH264Vui(0, &v);
        v.vuiAspectRatio.overscan_info_present_flag = 1;
        IMP_Encoder_SetH264Vui(0, &v);
    } else {
        IMPEncoderH265Vui v;

        IMP_Encoder_GetH265Vui(0, &v);
        v.vuiAspectRatio.overscan_info_present_flag = 1;
        IMP_Encoder_SetH265Vui(0, &v);
    }
}

/* #2572: the CSC block word of the ISP, 0xb048 = p6 << 10 | p7 << 20 | p5, Y row of the mode the bin selected */
static uint32_t csc_block_word;
uint32_t openimp_t32_csc_word(void)
{
    return csc_block_word;
}
static uint32_t csc_clip_word;
uint32_t openimp_t32_csc_clip(void)
{
    return csc_clip_word;
}

#define YROW(a, b, c) (((uint32_t)(b) << 10) | ((uint32_t)(c) << 20) | (uint32_t)(a))
#define W_BT601 YROW(0x132, 0x259, 0x75)
#define W_BT709 YROW(0xda, 0x2dc, 0x4a)       /* 0x04AB70DA, measured on .136 and .122 */
#define W_BT2020 YROW(0x10d, 0x2b6, 0x3d)
/* limited presets (tisp_csc_init table modes 1, 3, 5): Y row 0.2568, 0.1826, 0.2256 */
#define W_BT601L YROW(0x107, 0x204, 0x64)
#define W_BT709L YROW(0xbb, 0x274, 0x3f)
#define W_BT2020L YROW(0xe7, 0x264, 0x34)

static void bin_cases(void)
{
    static const struct { const char *name; uint32_t word; int want; } c[] = {
        { "bin mode BT.601", W_BT601, 5 },
        { "bin mode BT.709 (0x04AB70DA)", W_BT709, 1 },
        { "bin mode BT.2020", W_BT2020, 9 },
        { "bin mode BT.601 limited (was BT.2020)", W_BT601L, 5 },
        { "bin mode BT.709 limited", W_BT709L, 1 },
        { "bin mode BT.2020 limited", W_BT2020L, 9 },
        { "bin mode unknown Y row", YROW(0x80, 0x300, 0x40), 2 },
        { "block not readable", 0, 2 },
    };
    unsigned i;
    int codec;

    if (W_BT709 != 0x04AB70DAu) {
        printf("FAIL measured word %08x\n", (unsigned)W_BT709);
        fails++;
    }
    for (codec = 1; codec <= 2; codec++)
        for (i = 0; i < sizeof(c) / sizeof(c[0]); i++) {
            openimp_csc_set(0, 6, 0, 0.0f);
            openimp_csc_reset();        /* sensor start with this bin, no application call yet (#2609: one read per start) */
            csc_block_word = c[i].word;
            chan(codec);
            matrix(c[i].name, codec, 0, c[i].want);
        }
    /* a limited bin: the range flag follows the clip table (Y minimum 0x10) until an application call (#2583) */
    for (codec = 1; codec <= 2; codec++) {
        openimp_csc_reset();
        csc_block_word = W_BT601L;
        csc_clip_word = 0xf0eb1010u;
        chan(codec);
        range("bin mode BT.601 limited", codec, 0, 0, 0, 0);
        csc_clip_word = 0;
    }
    csc_block_word = W_BT601;
}

static void matrix_cases(void)
{
    int codec;

    csc_block_word = W_BT601;

    for (codec = 1; codec <= 2; codec++) {
        openimp_csc_set(0, 6, 0, 0.0f);
        chan(codec);
        matrix("first IDR (BT.601 block)", codec, 0, 5);
        roundtrip(codec);
        openimp_csc_set(2, 6, 0, 0.0f);
        matrix("CSC BT.709 after Get + Set", codec, 0, 1);       /* #2584: was stuck at 5 */
        openimp_csc_set(2, 6, 0, 0.0f);
        matrix("CSC BT.709", codec, 0, 1);
        openimp_csc_set(5, 6, 0, 0.0f);
        matrix("CSC BT.2020 limited", codec, 0, 9);
        openimp_csc_set(6, 6, 0, 0.2126f);
        matrix("user matrix, Y row BT.709", codec, 0, 1);
        openimp_csc_set(6, 6, 0, 0.5f);
        matrix("user matrix, unknown Y row", codec, 0, 2);
        openimp_csc_set(0, 6, 0, 0.0f);
#if defined(PLATFORM_T33)
        /* 2.0.2.1: H.264 clears the description, H.265 keeps the one in effect */
        matrix("application: no description", codec, 1, codec == 1 ? -1 : 2);
        openimp_csc_set(2, 6, 0, 0.0f);
        matrix("application's signal stays", codec, 0, codec == 1 ? -1 : 2);
#else
        matrix("application: no description", codec, 1, -1);
        openimp_csc_set(2, 6, 0, 0.0f);
        matrix("application's signal stays", codec, 0, -1);
#endif
        openimp_csc_set(0, 6, 0, 0.0f);
        chan(codec);
        setenv("OPENIMP_VUI_MATRIX", "0", 1);
        matrix("OPENIMP_VUI_MATRIX=0", codec, 0, -1);
        unsetenv("OPENIMP_VUI_MATRIX");
    }
    openimp_csc_set(0, 6, 0, 0.0f);
}

int main(void)
{
    IMPEncoderH264Vui z4, a4, b4;
    IMPEncoderH265Vui z5, a5, b5;

    setenv("OPENIMP_VUI_RANGE", "0", 1);    /* the vendor's bytes; the range of the frames (#2553) below */
    setenv("OPENIMP_VUI_MATRIX", "0", 1);   /* and no matrix (#2568) */
    memset(&z4, 0, sizeof(z4));
    memset(&z5, 0, sizeof(z5));
    /* vui1: every flag set, values that show where they go */
    memset(&a4, 0, sizeof(a4));
    a4.vuiAspectRatio.aspect_ratio_info_present_flag = 1;
    a4.vuiAspectRatio.aspect_ratio_idc = 255;
    a4.vuiAspectRatio.overscan_info_present_flag = 1;
    a4.vuiAspectRatio.overscan_appropriate_flag = 1;
    a4.vuiAspectRatio.sar_width = 4;
    a4.vuiAspectRatio.sar_height = 3;
    a4.vuiTimeInfo.timing_info_present_flag = 1;
    a4.vuiTimeInfo.fixed_frame_rate_flag = 1;
    a4.vuiTimeInfo.num_units_in_tick = 1001;
    a4.vuiTimeInfo.time_scale = 60000;
    a4.vuiVideoSignal.video_signal_type_present_flag = 1;
    a4.vuiVideoSignal.video_format = 2;
    a4.vuiVideoSignal.video_full_range_flag = 1;
    a4.vuiVideoSignal.colour_description_present_flag = 1;
    a4.vuiVideoSignal.colour_primaries = 1;
    a4.vuiVideoSignal.transfer_characteristics = 1;
    a4.vuiVideoSignal.matrix_coefficients = 1;
    a4.vuiBitstreamRestric.bitstream_restriction_flag = 1;
    /* vui2: every present flag 0, values set */
    memset(&b4, 0, sizeof(b4));
    b4.vuiAspectRatio.aspect_ratio_idc = 255;
    b4.vuiAspectRatio.overscan_appropriate_flag = 1;
    b4.vuiAspectRatio.sar_width = 16;
    b4.vuiAspectRatio.sar_height = 11;
    b4.vuiTimeInfo.num_units_in_tick = 1;
    b4.vuiTimeInfo.time_scale = 50;
    b4.vuiVideoSignal.video_format = 1;
    b4.vuiVideoSignal.colour_primaries = 6;
    b4.vuiVideoSignal.transfer_characteristics = 6;
    b4.vuiVideoSignal.matrix_coefficients = 6;
    memset(&a5, 0, sizeof(a5));
    a5.vuiAspectRatio = a4.vuiAspectRatio;
    a5.vuiTimeInfo.timing_info_present_flag = 1;
    a5.vuiTimeInfo.num_units_in_tick = 2;
    a5.vuiTimeInfo.time_scale = 30;
    a5.vuiVideoSignal = a4.vuiVideoSignal;
    a5.vuiBitstreamRestric.bitstream_restriction_flag = 1;
    memset(&b5, 0, sizeof(b5));
    b5.vuiAspectRatio.aspect_ratio_idc = 14;
    b5.vuiAspectRatio.overscan_appropriate_flag = 1;
    b5.vuiTimeInfo.num_units_in_tick = 2;
    b5.vuiTimeInfo.time_scale = 30;
    b5.vuiVideoSignal.video_format = 1;
    b5.vuiVideoSignal.video_full_range_flag = 1;
    b5.vuiVideoSignal.colour_description_present_flag = 1;
    b5.vuiVideoSignal.colour_primaries = 6;

#include "vui_test_expect.h"

    unsetenv("OPENIMP_VUI_RANGE");
    range_cases();
    unsetenv("OPENIMP_VUI_MATRIX");
    matrix_cases();
    bin_cases();

    printf("%s: %d failure(s)\n", fails ? "FAIL" : "PASS", fails);
    return fails != 0;
}
