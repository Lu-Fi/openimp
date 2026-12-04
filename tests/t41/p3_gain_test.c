/* T41/T40 IMP_AO/AI_SetGain + GetGain as the vendor (#1175): device 0 /
 * channel 0, clamp 0..31, AMIC_*_SET_GAIN {1, g, g} reaches the driver, Get
 * answers the kept value without an ioctl.  The driver ioctl is faked. */
#include <assert.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <sys/ioctl.h>

int64_t IMP_System_GetTimeStamp(void) { return 0; }
static unsigned long last_req;
static uint32_t last_vol[3];
static int n_ioctl, fail_ioctl;

static int fake_ioctl(int fd, unsigned long request, long arg);
#define ioctl(fd, req, arg) fake_ioctl((fd), (req), (long)(arg))
#define _Static_assert(...) extern int p3_gain_test_unused
#include "../../src/t40/openimp_p3_audio.c"
#undef _Static_assert
#undef ioctl

static int fake_ioctl(int fd, unsigned long request, long arg)
{
    const P3AudioVolume *v = (const P3AudioVolume *)arg;

    (void)fd;
    n_ioctl++;
    last_req = (uint32_t)request;      /* int command, sign-extended on the 64-bit host */
    last_vol[0] = v->channel;
    last_vol[1] = v->gain[0];
    last_vol[2] = v->gain[1];
    return fail_ioctl ? -1 : 0;
}

int main(void)
{
    int value = 1234, n;

    p3_audio.fd = 3;
    /* AO disabled: -1, nothing sent */
    assert(IMP_AO_SetGain(0, 0, 5) == -1 && n_ioctl == 0);
    assert(IMP_AO_GetGain(0, 0, &value) == -1);
    p3_audio.ao_enabled = 1;
    assert(IMP_AO_GetGain(0, 0, &value) == 0 && value == 0);   /* 0 before Set */
    assert(IMP_AO_SetGain(0, 0, 0) == 0);
    assert(last_req == (uint32_t)AMIC_SPK_SET_GAIN && last_vol[0] == 1 &&
           last_vol[1] == 0 && last_vol[2] == 0);
    n = n_ioctl;
    value = 1234;
    assert(IMP_AO_GetGain(0, 0, &value) == 0 && value == 0 && n_ioctl == n);
    assert(IMP_AO_SetGain(0, 0, 99) == 0 && last_vol[1] == 31 && last_vol[2] == 31);
    assert(IMP_AO_GetGain(0, 0, &value) == 0 && value == 31);
    assert(IMP_AO_SetGain(0, 0, -7) == 0 && last_vol[1] == 0);
    fail_ioctl = 1;                       /* vendor: logged, still 0 + kept */
    assert(IMP_AO_SetGain(0, 0, 12) == 0);
    fail_ioctl = 0;
    assert(IMP_AO_GetGain(0, 0, &value) == 0 && value == 12);
    assert(IMP_AO_SetGain(1, 0, 3) == -1 && IMP_AO_SetGain(0, 1, 3) == -1);
    assert(IMP_AO_GetGain(1, 0, &value) == -1 && IMP_AO_GetGain(0, 0, NULL) == -1);
    /* AI */
    assert(IMP_AI_SetGain(0, 0, 40) == 0 && last_req == (uint32_t)AMIC_AI_SET_GAIN &&
           last_vol[0] == 1 && last_vol[1] == 31);
    n = n_ioctl;
    assert(IMP_AI_GetGain(0, 0, &value) == 0 && value == 31 && n_ioctl == n);
    assert(IMP_AI_SetGain(2, 0, 1) == -1 && IMP_AI_GetGain(0, 1, &value) == -1);
    printf("p3_gain_test: ok\n");
    return 0;
}
