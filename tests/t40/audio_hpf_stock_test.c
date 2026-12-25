/* T40 / T41 HPF state for the stock Ingenic libaudioProcess (#2361, A-26).
 *
 * Vendor _ai_InitializeFilter (T41 1.2.6 ai.c.o 0x111c; T40 1.3.1 0xf78)
 * and _ao_InitializeFilter store the int16 coefficient pointer at state+12
 * (kFilterCoefficients, kFilterCoefficients8kHz at 8 kHz, or the designed
 * AiCoefficients for a cut-off) and call create(state + 8 bytes, state, 0,
 * 0, 2, 4).  The stock library's process dereferences that pointer.  The old
 * P3 code called create(state, state + 8, 0, 0, 8, 8) and stored nothing at
 * +12 (fits only libaudioProcess-neo): NULL dereference in GetFrame and
 * SetHpfCoFrequency without effect.
 *
 * libaudioProcess and the driver ioctl are stubbed; no audio device. */
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <sys/ioctl.h>

int64_t IMP_System_GetTimeStamp(void) { return 0; }

static int fake_ioctl(int fd, unsigned long request, long arg)
{
    (void)fd; (void)request; (void)arg;
    return 0;
}
#define ioctl(fd, req, arg) fake_ioctl((fd), (req), (long)(arg))
#define _Static_assert(...) extern int audio_hpf_stock_test_unused
#include "../../src/t40/openimp_p3_audio.c"
#undef _Static_assert
#undef ioctl

static int failures;
static int16_t *create_y, *create_x;
static int create_ylen, create_xlen;
static const int16_t *ba_seen;

#define CHECK(cond)                                                            \
    do {                                                                       \
        if (!(cond)) {                                                         \
            fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond);    \
            failures++;                                                        \
        }                                                                      \
    } while (0)

/* WebRTC HighPassFilter init as in the stock library: y[4], x[2] zeroed */
static void stock_create(int16_t *y, int16_t *x, int16_t a, int16_t b,
                         int ylen, int xlen)
{
    (void)a; (void)b;
    create_y = y;
    create_x = x;
    create_ylen = ylen;
    create_xlen = xlen;
}

/* stock process: reads ba at +12 and uses it (a NULL ba crashes it) */
static int stock_process(int16_t *state, int16_t *samples, int count)
{
    const int16_t *ba;

    memcpy(&ba, (unsigned char *)state + 12, sizeof(ba));
    ba_seen = ba;
    if (!ba)
        return -1; /* the stock library would dereference NULL here */
    (void)samples; (void)count;
    return 0;
}

static void stock_free(void) {}

static const int16_t *ba_of(int16_t *state)
{
    const int16_t *ba;

    memcpy(&ba, (unsigned char *)state + 12, sizeof(ba));
    return ba;
}

int main(void)
{
    static const int16_t k16[5] = { 3665, -7330, 3665, 7285, -3280 };
    static const int16_t k8[5] = { 3798, -7596, 3798, 7807, -3733 };
    IMPAudioIOAttr attr;
    int16_t pcm[320];
    const int16_t *ba;

    p3_audio.fd = 3;
    p3_audio.effects_library = (void *)&p3_audio; /* skip dlopen */
    p3_audio.effects_neo = 0;                     /* stock library */
    p3_audio.hpf_create = stock_create;
    p3_audio.hpf_process = stock_process;
    p3_audio.hpf_free = stock_free;
    memset(pcm, 0, sizeof(pcm));
    memset(&attr, 0, sizeof(attr));
    attr.samplerate = 16000;
    attr.bitwidth = AUDIO_BIT_WIDTH_16;
    attr.soundmode = AUDIO_SOUND_MODE_MONO;
    attr.numPerFrm = 320;
    attr.chnCnt = 1;
    p3_audio.ai_attr = attr;

    /* AI, default cut-off, 16 kHz: kFilterCoefficients */
    CHECK(IMP_AI_EnableHpf(&attr) == 0);
    CHECK(create_y == p3_audio.hpf_state + 4 && create_x == p3_audio.hpf_state);
    CHECK(create_ylen == 2 && create_xlen == 4);
    ba = ba_of(p3_audio.hpf_state);
    CHECK(ba && !memcmp(ba, k16, sizeof(k16)));
    p3_process_effects(pcm, 320);
    CHECK(ba_seen != NULL);
    CHECK(IMP_AI_DisableHpf() == 0);

    /* 8 kHz: kFilterCoefficients8kHz */
    attr.samplerate = 8000;
    CHECK(IMP_AI_EnableHpf(&attr) == 0);
    ba = ba_of(p3_audio.hpf_state);
    CHECK(ba && !memcmp(ba, k8, sizeof(k8)));
    CHECK(IMP_AI_DisableHpf() == 0);

    /* #2359 (A-34), vendor T41 1.2.6 0x2bb4: SetHpfCoFrequency is dropped
     * while AI is disabled, has no range check and returns 0; EnableHpf
     * 0x2984 / 0x2990 refuses a negative cut-off or one above the rate */
    attr.samplerate = 16000;
    CHECK(IMP_AI_SetHpfCoFrequency(300) == 0 && p3_audio.hpf_cutoff == 0);
    p3_audio.ai_enabled = 1;
    CHECK(IMP_AI_SetHpfCoFrequency(-5) == 0 && p3_audio.hpf_cutoff == -5);
    CHECK(IMP_AI_EnableHpf(&attr) == -1);
    CHECK(IMP_AI_SetHpfCoFrequency(16001) == 0 && IMP_AI_EnableHpf(&attr) == -1);
    CHECK(IMP_AI_SetHpfCoFrequency(16000) == 0 && IMP_AI_EnableHpf(&attr) == 0);
    CHECK(IMP_AI_DisableHpf() == 0);

    /* a cut-off designs the coefficients (Hpf_gen_filter_coefficients) */
    CHECK(IMP_AI_SetHpfCoFrequency(300) == 0);
    CHECK(IMP_AI_EnableHpf(&attr) == 0);
    ba = ba_of(p3_audio.hpf_state);
    CHECK(ba && ba[0] > 3500 && ba[0] < 4096 && ba[1] == -2 * ba[0] &&
          ba[2] == ba[0] && memcmp(ba, k16, sizeof(k16)));
    CHECK(IMP_AI_DisableHpf() == 0);

    /* AO: own state, same layout */
    p3_audio.ao_enabled = 1;
    p3_audio.ao_attr = attr;
    CHECK(IMP_AO_EnableHpf(&attr) == 0);
    CHECK(create_y == p3_audio.ao_hpf_state + 4 && create_x == p3_audio.ao_hpf_state);
    CHECK(create_ylen == 2 && create_xlen == 4);
    ba = ba_of(p3_audio.ao_hpf_state);
    CHECK(ba && !memcmp(ba, k16, sizeof(k16)));
    CHECK(IMP_AO_DisableHpf() == 0);

    /* neo + cut-off: its float biquad over the 32 bytes (b0 != 0) */
    p3_audio.effects_neo = 1;
    CHECK(IMP_AI_EnableHpf(&attr) == 0);
    {
        float b0;

        memcpy(&b0, p3_audio.hpf_state, sizeof(b0));
        CHECK(b0 > 0.5f && b0 < 1.0f);
    }
    CHECK(IMP_AI_DisableHpf() == 0);

    if (failures) {
        fprintf(stderr, "audio-hpf-stock: %d failure(s)\n", failures);
        return 1;
    }
    printf("audio-hpf-stock: OK (coefficient pointer at +12, create(state+8, state, 0, 0, 2, 4))\n");
    return 0;
}
