/* T40 IMP_AI/AO_Set/GetDigitalGain (vendor 1.3.1): raw codec value 0..255
 * through AMIC_AI_SET_VOLUME / AMIC_SPK_SET_VOLUME, clamped, kept even when
 * the ioctl fails, Get from the kept value.  The driver ioctl is faked. */
#include <assert.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <sys/ioctl.h>

int64_t IMP_System_GetTimeStamp(void) { return 0; }
static unsigned long fake_req;
static uint32_t fake_words[3];
static int fake_calls, fake_fail;
static unsigned long fake_en_req;     /* last AMIC_ENABLE_AEC request */
static uint32_t fake_en_word;

static int fake_ioctl(int fd, unsigned long request, long arg);
#define ioctl(fd, req, arg) fake_ioctl((fd), (req), (long)(arg))
#define _Static_assert(...) extern int audio_dgain_test_unused
#include "../../src/t40/openimp_p3_audio.c"
#undef _Static_assert
#undef ioctl

static int fake_ioctl(int fd, unsigned long request, long arg)
{
    (void)fd;
    fake_req = request;
    if ((request & 0xffffu) == 0x505du || (request & 0xffffu) == 0x505cu) {
        /* AMIC_ENABLE_AEC / AMIC_DISABLE_AEC: pointer to one int (#681);
         * enable returns the AEC sample offset through it */
        memcpy(fake_words, (const void *)arg, sizeof(int));
        if ((request & 0xffffu) == 0x505du) {
            fake_en_req = request;
            fake_en_word = fake_words[0];
        }
        if ((request & 0xffffu) == 0x505du && !fake_fail)
            *(int *)arg = 160;
        fake_calls++;
        return fake_fail ? -1 : 0;
    }
    memcpy(fake_words, (const void *)arg, sizeof(fake_words));
    fake_calls++;
    return fake_fail ? -1 : 0;
}

int main(void)
{
    int g = -5;

    p3_audio.fd = 3;
    /* #681: the reference enable / disable of IMP_AI_EnableAec /
     * DisableAec (vendor _ai_ref_enable / _ai_ref_disable, #1930) pass a
     * pointer to an int (__ai_dev_enable_aec / __ai_dev_disable_aec,
     * 0x4004505d / 0x4004505c, T33 2.0.2.1, T40 1.3.1, T41 1.2.5); a literal
     * 1 crashes the fake.  No capture ring here, so the enable itself fails
     * after the ioctl and turns the driver reference off again (#2224). */
    fake_words[0] = 0xdead;
    (void)p3_ai_ref_enable();
    assert((uint32_t)fake_en_req == (uint32_t)AMIC_ENABLE_AEC && (fake_en_req & 0xffffu) == 0x505du && fake_en_word == 0);
    assert((uint32_t)fake_req == (uint32_t)AMIC_DISABLE_AEC && fake_words[0] == 0);
    assert(p3_audio.aec_sample_offset == 160);
    fake_words[0] = 0xdead;
    assert(p3_ai_ref_disable() == 0);
    assert((uint32_t)fake_req == (uint32_t)AMIC_DISABLE_AEC && (fake_req & 0xffffu) == 0x505cu && fake_words[0] == 0);
    fake_fail = 1;
    p3_audio.aec_sample_offset = 7;
    assert(p3_ai_ref_enable() == -1 && p3_audio.aec_sample_offset == 7);
    fake_fail = 0;
    /* AI: register value, clamped */
    assert(IMP_AI_SetDigitalGain(0, 0, 300) == 0);
    assert((uint32_t)fake_req == (uint32_t)AMIC_AI_SET_VOLUME && (fake_req & 0xffffu) == 0x505bu);
    assert(fake_words[0] == 1 && fake_words[1] == 255 && fake_words[2] == 255);
    assert(IMP_AI_GetDigitalGain(0, 0, &g) == 0 && g == 255);
    assert(IMP_AI_SetDigitalGain(0, 0, -4) == 0 && fake_words[1] == 0);
    assert(IMP_AI_SetDigitalGain(0, 0, 150) == 0 && fake_words[1] == 150);
    /* vendor checks */
    fake_calls = 0;
    assert(IMP_AI_SetDigitalGain(2, 0, 1) == -1);
    assert(IMP_AI_SetDigitalGain(0, 1, 1) == -1);
    assert(IMP_AI_GetDigitalGain(0, 0, NULL) == -1);
    assert(fake_calls == 0);
    /* a failing ioctl is only logged */
    fake_fail = 1;
    assert(IMP_AI_SetDigitalGain(0, 0, 77) == 0);
    fake_fail = 0;
    assert(IMP_AI_GetDigitalGain(0, 0, &g) == 0 && g == 77);
    /* AO: needs the device enabled */
    assert(IMP_AO_SetDigitalGain(0, 0, 100) == -1);
    p3_audio.ao_enabled = 1;
    assert(IMP_AO_SetDigitalGain(0, 0, 100) == 0);
    assert((uint32_t)fake_req == (uint32_t)AMIC_SPK_SET_VOLUME && (fake_req & 0xffffu) == 0x5059u);
    assert(fake_words[1] == 100);
    assert(IMP_AO_GetDigitalGain(0, 0, &g) == 0 && g == 100);
    assert(IMP_AO_SetDigitalGain(1, 0, 1) == -1 && IMP_AO_SetDigitalGain(0, 1, 1) == -1);
    puts("T40 audio digital gain: all checks passed");
    return 0;
}
