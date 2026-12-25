/* T40 / T41 AI/AO Enable sends SET_PARAM before ENABLE_STREAM (#2360).
 *
 * The vendor oss3 driver (ingenic-sdk 4.4.94/audio/t41/oss3/audio_dsp.c
 * :801/:1077, t40 :697/:978) sets the route rate to 0 on disable and divides
 * by the rate-derived fragment size on the next enable (t41 :585, t40 :493).
 * The vendor library re-sends the attribute in every enable: T41 1.2.6
 * IMP_AI_Enable 0x32e4 -> __ai_dev_init 0x5f0: ioctl 0x40085071 (0x6bc), then
 * 0x40045060 (0x728); IMP_AO_Enable 0x1e0c -> __ao_dev_init: 0x4008506f
 * (0xad8), then 0x4004505e (0xb44).  The old OpenIMP code sent SET_PARAM in
 * SetPubAttr only, so Disable + Enable reached ENABLE with rate 0.
 *
 * The fake driver below models the rate: SET_PARAM sets it, DISABLE zeroes
 * it, ENABLE with rate 0 counts as the kernel divide by zero. */
#include <fcntl.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <unistd.h>

int64_t IMP_System_GetTimeStamp(void) { return 0; }

static int fake_ioctl(int fd, unsigned long request, long arg);
#define ioctl(fd, req, arg) fake_ioctl((fd), (req), (long)(arg))
#define _Static_assert(...) extern int audio_enable_param_test_unused
#include "../../src/t40/openimp_p3_audio.c"
#undef _Static_assert
#undef ioctl

static uint32_t ai_rate, ao_rate;
static int div_by_zero, ai_params, ao_params;
static int failures;

static int fake_ioctl(int fd, unsigned long request, long arg)
{
    uint32_t r = (uint32_t)request;

    (void)fd;
    if (r == (uint32_t)AMIC_AI_SET_PARAM) {
        ai_rate = ((const P3AudioParameter *)arg)->rate;
        ai_params++;
    } else if (r == (uint32_t)AMIC_AO_SET_PARAM) {
        ao_rate = ((const P3AudioParameter *)arg)->rate;
        ao_params++;
    } else if (r == (uint32_t)AMIC_AI_DISABLE_STREAM) {
        ai_rate = 0;
    } else if (r == (uint32_t)AMIC_AO_DISABLE_STREAM) {
        ao_rate = 0;
    } else if (r == (uint32_t)AMIC_AI_ENABLE_STREAM) {
        if (!ai_rate) {
            div_by_zero++;
            return -1;
        }
    } else if (r == (uint32_t)AMIC_AO_ENABLE_STREAM) {
        if (!ao_rate) {
            div_by_zero++;
            return -1;
        }
    }
    return 0;
}

#define CHECK(cond)                                                            \
    do {                                                                       \
        if (!(cond)) {                                                         \
            fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond);    \
            failures++;                                                        \
        }                                                                      \
    } while (0)

int main(void)
{
    IMPAudioIOAttr attr;
    int round;

    /* stand-in /dev/dsp: p3_audio_open() takes an open fd as is */
    p3_audio.fd = open("/dev/null", O_RDONLY);
    if (p3_audio.fd < 0)
        return 1;
    memset(&attr, 0, sizeof(attr));
    attr.samplerate = AUDIO_SAMPLE_RATE_16000;
    attr.bitwidth = AUDIO_BIT_WIDTH_16;
    attr.soundmode = AUDIO_SOUND_MODE_MONO;
    attr.frmNum = 20;
    attr.numPerFrm = 640;
    attr.chnCnt = 1;

    CHECK(IMP_AI_SetPubAttr(0, &attr) == 0);
    CHECK(IMP_AO_SetPubAttr(0, &attr) == 0);
    for (round = 0; round < 3; round++) {
        /* round 0 = first enable; rounds 1, 2 = re-enable after Disable
         * with no new SetPubAttr (legal with the vendor library) */
        CHECK(IMP_AI_Enable(0) == 0);
        CHECK(ai_rate == 16000);
        CHECK(IMP_AO_Enable(0) == 0);
        CHECK(ao_rate == 16000);
        CHECK(ai_params == round + 1);
        CHECK(ao_params == round + 1);
        if (p3_audio.fd < 0)
            p3_audio.fd = open("/dev/null", O_RDONLY);
        CHECK(IMP_AO_Disable(0) == 0);
        CHECK(IMP_AI_Disable(0) == 0);
        if (p3_audio.fd < 0)
            p3_audio.fd = open("/dev/null", O_RDONLY);
    }
    CHECK(div_by_zero == 0);

    /* SetPubAttr only stores (vendor memcpy, no ioctl): an invalid
     * attribute is refused, the stored one stays */
    attr.bitwidth = 8;
    CHECK(IMP_AI_SetPubAttr(0, &attr) == -1);
    CHECK(p3_audio.ai_attr.bitwidth == AUDIO_BIT_WIDTH_16);

    if (failures) {
        fprintf(stderr, "audio-enable-param: %d failure(s), %d enable(s) with rate 0\n",
                failures, div_by_zero);
        return 1;
    }
    printf("audio-enable-param: OK (3 enable rounds, SET_PARAM before each ENABLE)\n");
    return 0;
}
