/* T40 / T41 IMP_AI_SetPubAttr refuses what the vendor refuses (#2364, A-28).
 *
 * Vendor T41 1.2.6 IMP_AI_SetPubAttr 0x304c (T40 1.3.1 likewise): device
 * < 2, chnCnt < 3, stereo needs chnCnt 2 and mono chnCnt 1 (0x30b8-0x315c),
 * numPerFrm * 1000 / rate a multiple of 10 ms (0x3160-0x318c).  The old
 * P3 code accepted any chnCnt, any numPerFrm and any device. */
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
#define _Static_assert(...) extern int audio_pubattr_test_unused
#include "../../src/t40/openimp_p3_audio.c"
#undef _Static_assert
#undef ioctl

static int failures;

static int try_attr(int device, int rate, int mode, int chn, int npf)
{
    IMPAudioIOAttr attr;

    memset(&attr, 0, sizeof(attr));
    attr.samplerate = rate;
    attr.bitwidth = AUDIO_BIT_WIDTH_16;
    attr.soundmode = mode;
    attr.frmNum = 20;
    attr.numPerFrm = npf;
    attr.chnCnt = chn;
    return IMP_AI_SetPubAttr(device, &attr);
}

#define EXPECT(call, want)                                                     \
    do {                                                                       \
        int got_ = (call);                                                     \
        if (got_ != (want)) {                                                  \
            fprintf(stderr, "FAIL %s:%d: %s = %d, want %d\n", __FILE__,      \
                    __LINE__, #call, got_, (want));                            \
            failures++;                                                        \
        }                                                                      \
    } while (0)

int main(void)
{
    const int M = AUDIO_SOUND_MODE_MONO, ST = AUDIO_SOUND_MODE_STEREO;

    EXPECT(try_attr(0, 16000, M, 1, 640), 0);   /* 40 ms */
    EXPECT(try_attr(1, 16000, M, 1, 160), 0);   /* 10 ms, device 1 */
    EXPECT(try_attr(0, 48000, ST, 2, 960), 0);  /* 20 ms stereo */
    EXPECT(try_attr(0, 16000, M, 1, 330), 0);   /* 20.6 ms: vendor truncates to 20 */
    EXPECT(try_attr(0, 8000, M, 1, 330), -1);   /* 41.25 ms: 41 */
    EXPECT(try_attr(2, 16000, M, 1, 640), -1);  /* device */
    EXPECT(try_attr(-1, 16000, M, 1, 640), -1); /* device (OpenIMP) */
    EXPECT(try_attr(0, 16000, M, 2, 640), -1);  /* mono, 2 channels */
    EXPECT(try_attr(0, 16000, M, 0, 640), -1);  /* mono, 0 channels */
    EXPECT(try_attr(0, 16000, ST, 1, 640), -1); /* stereo, 1 channel */
    EXPECT(try_attr(0, 16000, M, 3, 640), -1);  /* chnCnt >= 3 */
    EXPECT(try_attr(0, 16000, M, 1, 500), -1);  /* 31.25 ms */
    EXPECT(try_attr(0, 16000, M, 1, 400), -1);  /* 25 ms */
    EXPECT(try_attr(0, 16000, M, 1, 0), -1);    /* no samples (OpenIMP) */

    if (failures) {
        fprintf(stderr, "audio-pubattr: %d failure(s)\n", failures);
        return 1;
    }
    printf("audio-pubattr: OK (vendor SetPubAttr checks)\n");
    return 0;
}
