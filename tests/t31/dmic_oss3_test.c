/*
 * dmic_oss3_test - the OSS3 DMIC (src/t31/openimp_t31_dmic.c built for
 * T40, T41, T32 and T33) against a fake /dev/dsp.
 *
 * #2243: IMP_DMIC_Disable must send DMIC_AI_DISABLE_STREAM (nr 107) before
 * the close on every OSS3 SoC, like the vendor __dmic_dev_deinit (T40 1.3.1
 * +0xcc0, T41 1.2.6 +0xd8c, T32 2.2.0 +0xa18, T33 2.0.2.1 +0x864).  The
 * old code sent it on T40 only.
 *
 * #2244 (T32/T33): IMP_DMIC_EnableHpf must set the filter up like vendor
 * _dmic_InitializeFilter: coefficients from the cut-off
 * (Hpf_gen_filter_coefficients, 0 = kFilterCoefficients{,8kHz}), create
 * (state + 4, state, 0, 0, 2, 4) and the coefficient pointer at byte 12,
 * which the proprietary audio_process_hpf_process reads.  The old code
 * zeroed the pointer and ignored the cut-off.
 */
#include "../../src/t31/openimp_t31_dmic.c"

#include <stdarg.h>
#include <stdio.h>

#define FAKE_FD 93

static int failures;
#define CHECK(c) do { if (!(c)) { failures++; \
    fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #c); } } while (0)

static int seen_disable, seen_enable, disable_before_close, fd_open;

int64_t IMP_System_GetTimeStamp(void) { return 123456; }

int __real_open(const char *path, int flags, ...);
int __wrap_open(const char *path, int flags, ...)
{
    if (!strcmp(path, "/dev/dsp")) {
        fd_open = 1;
        return FAKE_FD;
    }
    return __real_open(path, flags);
}

int __real_close(int fd);
int __wrap_close(int fd)
{
    if (fd != FAKE_FD)
        return __real_close(fd);
    if (seen_disable)
        disable_before_close++;
    fd_open = 0;
    return 0;
}

int __real_ioctl(int fd, unsigned long request, ...);
int __wrap_ioctl(int fd, unsigned long request, ...)
{
    va_list ap;
    void *arg;

    va_start(ap, request);
    arg = va_arg(ap, void *);
    va_end(ap);
    if (fd != FAKE_FD)
        return __real_ioctl(fd, request, arg);
    if (request == DMIC_ENABLE_STREAM)
        seen_enable++;
    else if (request == DMIC_DISABLE_STREAM && fd_open)
        seen_disable++;
    return 0;
}

#if defined(PLATFORM_T32)
/* proprietary libaudioProcess HPF: create = two WebRtcSpl_MemSetW16 fills
 * (T32 2.2.0 +0xd500), process reads the coefficient pointer at +12
 * (+0xd57c) */
static int16_t *create_a, *create_b;
static int create_na = -1, create_nb = -1;
static const int16_t *process_coef;
static int process_null;

static void fake_hpf_create(int16_t *a, int16_t *b, int16_t va, int16_t vb,
                            int na, int nb)
{
    int i;

    create_a = a;
    create_b = b;
    create_na = na;
    create_nb = nb;
    for (i = 0; i < na; i++)
        a[i] = va;
    for (i = 0; i < nb; i++)
        b[i] = vb;
}

static int fake_hpf_process(int16_t *state, int16_t *samples, int n)
{
    const int16_t *coef;

    (void)samples;
    (void)n;
    memcpy(&coef, (unsigned char *)state + 12, sizeof(coef));
    if (!coef) {
        process_null++;
        return -1;
    }
    process_coef = coef;
    return 0;
}

static int fake_stub(void) { return 0; }

static void fake_effects(int neo)
{
    static int handle;

    dmic_t32.library = &handle;
    dmic_t32.hpf_create = fake_hpf_create;
    dmic_t32.hpf_process = fake_hpf_process;
    *(void **)&dmic_t32.ns_create = (void *)fake_stub;
    *(void **)&dmic_t32.agc_create = (void *)fake_stub;
    dmic_t32.effects_neo = neo;
}

static void test_hpf(IMPDmicAttr *attr)
{
    int16_t want[5], c300[5];
    int16_t samples[160] = { 0 };
    float b0;

    fake_effects(0);
    /* vendor: SetHpfCoFrequency needs the device enabled */
    CHECK(IMP_DMIC_SetHpfCoFrequency(300) == -1);
    CHECK(IMP_DMIC_Enable(0) == 0);
    CHECK(IMP_DMIC_SetHpfCoFrequency(300) == 0);
    CHECK(IMP_DMIC_EnableHpf(attr) == 0);
    CHECK(create_na == 2 && create_nb == 4);
    CHECK(create_a == dmic_t32.hpf_state + 4 && create_b == dmic_t32.hpf_state);
    openimp_hpf_design(want, 16000, 300);
    CHECK(!memcmp(dmic_t32.hpf_coefficients, want, sizeof(want)));
    memcpy(c300, want, sizeof(c300));
    process_null = 0;
    process_coef = NULL;
    CHECK(dmic_t32.hpf_process(dmic_t32.hpf_state, samples, 160) == 0);
    CHECK(process_null == 0 && process_coef == dmic_t32.hpf_coefficients);

    /* a second cut-off moves the filter */
    CHECK(IMP_DMIC_SetHpfCoFrequency(1000) == 0);
    CHECK(IMP_DMIC_EnableHpf(attr) == 0);
    openimp_hpf_design(want, 16000, 1000);
    CHECK(!memcmp(dmic_t32.hpf_coefficients, want, sizeof(want)));
    CHECK(memcmp(c300, want, sizeof(want)) != 0);

    /* cut-off 0: vendor kFilterCoefficients{,8kHz} (T32 2.2.0 / T33 2.0.2.1
     * audio_common.c.o .rodata +0x6c / +0x78) */
    CHECK(IMP_DMIC_SetHpfCoFrequency(0) == 0);
    CHECK(IMP_DMIC_EnableHpf(attr) == 0);
    {
        static const int16_t k16[5] = { 3665, -7330, 3665, 7285, -3280 };
        static const int16_t k8[5] = { 3798, -7596, 3798, 7807, -3733 };
        IMPDmicAttr a8 = *attr;

        CHECK(!memcmp(dmic_t32.hpf_coefficients, k16, sizeof(k16)));
        a8.samplerate = DMIC_SAMPLE_RATE_8000;
        a8.numPerFrm = 80;
        CHECK(IMP_DMIC_EnableHpf(&a8) == 0);
        CHECK(!memcmp(dmic_t32.hpf_coefficients, k8, sizeof(k8)));
    }
    CHECK(dmic_t32.hpf_process(dmic_t32.hpf_state, samples, 160) == 0);
    CHECK(process_null == 0);

    /* libaudioProcess-neo: the cut-off becomes its float biquad (b0 set) */
    fake_effects(1);
    CHECK(IMP_DMIC_SetHpfCoFrequency(300) == 0);
    CHECK(IMP_DMIC_EnableHpf(attr) == 0);
    memcpy(&b0, dmic_t32.hpf_state, sizeof(b0));
    CHECK(b0 > 0.9f && b0 < 1.0f);

    CHECK(IMP_DMIC_DisableHpf() == 0);
    CHECK(IMP_DMIC_Disable(0) == 0);
    /* vendor: the filter is set up first, then -1 while not enabled */
    CHECK(IMP_DMIC_EnableHpf(attr) == -1);
    CHECK(dmic_t32.hpf_enabled == 0);
}
#endif

int main(void)
{
    IMPDmicAttr attr = { .samplerate = DMIC_SAMPLE_RATE_16000,
                         .bitwidth = DMIC_BIT_WIDTH_16,
                         .soundmode = DMIC_SOUND_MODE_MONO,
                         .frmNum = 4, .numPerFrm = 160, .chnCnt = 1 };
    int i;

    CHECK(DMIC_DISABLE_STREAM ==
          (unsigned long)_IOC(_IOC_READ, 'P', 107, sizeof(int)));
    CHECK(IMP_DMIC_SetPubAttr(0, &attr) == 0);
    for (i = 0; i < 3; i++) {
        seen_disable = 0;
        disable_before_close = 0;
        CHECK(IMP_DMIC_Enable(0) == 0);
        CHECK(seen_enable == i + 1);
        CHECK(IMP_DMIC_Disable(0) == 0);
        CHECK(seen_disable == 1);
        CHECK(disable_before_close == 1);
    }
#if defined(PLATFORM_T32)
    test_hpf(&attr);
#endif
    if (failures) {
        fprintf(stderr, "dmic_oss3_test: %d failures\n", failures);
        return 1;
    }
    printf("dmic_oss3_test: ok\n");
    return 0;
}
