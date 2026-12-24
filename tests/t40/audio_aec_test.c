/* #1930: IMP_AI_EnableAec on T40/T41 cancels a known echo, end to end.
 *
 * Before the fix the T40/T41 EnableAec only sent AMIC_ENABLE_AEC: the capture
 * thread never passed the reference pointer to AMIC_AI_GET_STREAM and no
 * canceller ran, so the light box measured ERLE 0 dB (vendor 80 / 42 dB).
 *
 * Fake OSS3 driver, modelled on the SDK T40 1.3.1 audio_dsp.c GET_STREAM:
 * the playback reference is copied only while AMIC_ENABLE_AEC is on AND the
 * caller passes stream.aec, and aec_size must give the same fragment count
 * as size (else -EPERM).  The microphone carries the far end through a short
 * echo path plus noise; the driver hands out one frame per frame the test
 * consumed (no drops, so the frame index is exact).
 *
 * Canceller: the libaudioProcess entry points audio_process_aec_create /
 * _process / _free from AEC_TEST_LIB: by default aec_standin_lib.c over
 * OpenIMP's WebRTC AECM (src/audio/openimp_aec.c); a host build of the real
 * libaudioProcess-neo runs the same checks (AEC_TEST_MIN_DB = ERLE limit).
 *
 * Checks: AEC off -> no reference pointer, ERLE ~0; AEC on -> every read
 * carries the reference (aec_size = size for mono), the reference handed out
 * with each frame is the far end of that very frame (sample alignment), and
 * ERLE on modulated noise and on a speech-like signal is above the limit;
 * EnableAecRefFrame with the AEC on -> -1; DisableAec -> reference off again. */
#include <assert.h>
#include <dlfcn.h>
#include <errno.h>
#include <fcntl.h>
#include <math.h>
#include <semaphore.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <time.h>
#include <unistd.h>

int64_t IMP_System_GetTimeStamp(void) { return 0; }

static int fake_ioctl(int fd, unsigned long request, long arg);
#define ioctl(fd, req, arg) fake_ioctl((fd), (req), (long)(arg))
#define _Static_assert(...) extern int audio_aec_test_unused
#include "../../src/t40/openimp_p3_audio.c"
#undef _Static_assert
#undef ioctl

#define RATE 16000
#define NPF 640                         /* 40 ms frames, as timps */
#define SECONDS 12                      /* 0-8 s far end, 8-12 s near end */
#define TOTAL (RATE * SECONDS)
#define FRAMES (TOTAL / NPF)

static int16_t far_sig[TOTAL];          /* speaker = AEC reference */
static int16_t mic_sig[TOTAL];          /* microphone: echo + near + noise */
static int16_t near_sig[TOTAL];         /* near-end talker alone */
#define FAR_END (RATE * 8)              /* 0-8 s far end only, 8-12 s near only */
static int drv_on, drv_aec;             /* AI stream on, AMIC_ENABLE_AEC on */
static long drv_frame;                  /* next frame the driver hands out */
static int drv_reads, drv_reads_ref, drv_bad_aec;
static sem_t drv_credit;                /* frames the test may receive */

static int fake_ioctl(int fd, unsigned long request, long arg)
{
    (void)fd;
    if (request == AMIC_AI_ENABLE_STREAM) {
        drv_on = 1;
    } else if (request == AMIC_AI_DISABLE_STREAM) {
        drv_on = 0;
        sem_post(&drv_credit);
    } else if (request == AMIC_ENABLE_AEC) {
        *(int *)arg = 0;                /* AEC sample offset */
        drv_aec = 1;
    } else if (request == AMIC_DISABLE_AEC) {
        drv_aec = 0;
    } else if (request == AMIC_AI_GET_STREAM) {
        P3AudioInputStream *s = (P3AudioInputStream *)arg;
        struct timespec t;
        long k;

        clock_gettime(CLOCK_REALTIME, &t);
        t.tv_sec += 1;
        if (!drv_on || sem_timedwait(&drv_credit, &t) != 0 || !drv_on)
            return -1;
        if (s->size != NPF * 2)
            return -1;
        if (drv_aec && s->aec && s->aec_size != s->size) {
            drv_bad_aec++;              /* audio_dsp.c: cnt != aec_cnt */
            errno = EPERM;
            return -1;
        }
        k = drv_frame++ % FRAMES;
        memcpy(s->data, mic_sig + k * NPF, NPF * 2);
        drv_reads++;
        if (drv_aec && s->aec) {
            memcpy(s->aec, far_sig + k * NPF, NPF * 2);
            drv_reads_ref++;
        }
    }
    return 0;
}

/* ---- signals ----------------------------------------------------------- */
static uint32_t rng = 12345;

static double frand(void)
{
    rng = rng * 1664525u + 1013904223u;
    return (double)(rng >> 8) / (double)(1u << 24) * 2.0 - 1.0;
}

static int16_t sat(double v)
{
    return (int16_t)(v > 32767 ? 32767 : v < -32768 ? -32768 : v);
}

/* speech: 0 = noise, 3 Hz AM (the box "modulated noise" case);
 *         1 = speech-like: 200-300 ms bursts of a pitched, AM-shaped
 *             signal with pauses (the box "speech-like" case) */
static void make_signals(int speech)
{
    int i;

    for (i = 0; i < TOTAL; i++) {
        double f;

        if (!speech) {
            f = 8192.0 * frand() *
                (0.5 - 0.5 * cos(2 * M_PI * 3.0 * i / RATE));
        } else {
            double t = (double)i / RATE;
            double syll = fmod(t, 0.45);
            double env = syll < 0.28 ? sin(M_PI * syll / 0.28) : 0.0;
            double pitch = 140.0 + 30.0 * sin(2 * M_PI * 0.7 * t);

            f = env * (6000.0 * sin(2 * M_PI * pitch * t) +
                       2500.0 * sin(2 * M_PI * 3.1 * pitch * t) +
                       1500.0 * frand());
        }
        far_sig[i] = i < FAR_END ? sat(f) : 0;
    }
    for (i = 0; i < TOTAL; i++) {
        double e = 0.0, t = (double)i / RATE;

        near_sig[i] = i < FAR_END ? 0 :
            sat(3000.0 * sin(2 * M_PI * 210.0 * t) *
                (0.6 + 0.4 * sin(2 * M_PI * 2.0 * t)));
        if (i >= 16)
            e += 0.25 * far_sig[i - 16];        /* 1 ms direct path */
        if (i >= 56)
            e += -0.08 * far_sig[i - 56];       /* 3.5 ms reflection */
        mic_sig[i] = sat(e + near_sig[i] + 10.0 * frand());
    }
}

static double energy(const int16_t *x, int n)
{
    double e = 1e-9;
    int i;

    for (i = 0; i < n; i++)
        e += (double)x[i] * x[i];
    return e;
}

/* one pass over the whole signal; returns ERLE (4-8 s, far end only) in dB
 * and the near-end level change (9-12 s, near end only) */
static double run_pass(int aec, int *misaligned, double *near_db)
{
    static int16_t out[TOTAL];
    IMPAudioFrame frame, ref;
    int k;

    *misaligned = 0;
    for (k = 0; k < FRAMES; k++) {
        sem_post(&drv_credit);          /* exactly one frame in flight */
        assert(IMP_AI_GetFrameAndRef(0, 0, &frame, &ref, BLOCK) == 0);
        assert(frame.len == NPF * 2);
        memcpy(out + k * NPF, frame.virAddr, NPF * 2);
        if (aec) {
            /* the reference of this frame is the far end of this frame */
            assert(ref.virAddr && ref.len == NPF * 2);
            if (memcmp(ref.virAddr, far_sig + k * NPF, NPF * 2) != 0)
                (*misaligned)++;
        }
        assert(IMP_AI_ReleaseFrame(0, 0, &frame) == 0);
    }
    *near_db = 10 * log10(energy(out + RATE * 9, RATE * 3) /
                          energy(mic_sig + RATE * 9, RATE * 3));
    return 10 * log10(energy(mic_sig + RATE * 4, RATE * 4) /
                      energy(out + RATE * 4, RATE * 4));
}

static void start(int depth)
{
    drv_frame = 0;
    p3_audio.ai_attr.samplerate = RATE;
    p3_audio.ai_attr.bitwidth = AUDIO_BIT_WIDTH_16;
    p3_audio.ai_attr.soundmode = AUDIO_SOUND_MODE_MONO;
    p3_audio.ai_attr.frmNum = 20;
    p3_audio.ai_attr.numPerFrm = NPF;
    p3_audio.ai_attr.chnCnt = 1;
    p3_audio.ai_channel.usrFrmDepth = depth;
    if (p3_audio.fd < 0)
        p3_audio.fd = open("/dev/null", O_RDONLY);
    assert(p3_audio.fd >= 0);
    assert(IMP_AI_Enable(0) == 0);
    assert(IMP_AI_EnableChn(0, 0) == 0);
}

/* one frame out; the capture thread then waits in the next GET_STREAM,
 * which it set up after the caller's AEC change, at frame index 0 */
static void warm_up(void)
{
    IMPAudioFrame f;

    sem_post(&drv_credit);
    assert(IMP_AI_GetFrame(0, 0, &f, BLOCK) == 0);
    assert(IMP_AI_ReleaseFrame(0, 0, &f) == 0);
    usleep(20000);
    drv_frame = 0;
    drv_reads = drv_reads_ref = 0;
}

static void stop(void)
{
    assert(IMP_AI_Disable(0) == 0);
    while (sem_trywait(&drv_credit) == 0)
        ;
}

int main(void)
{
    const char *lib = getenv("AEC_TEST_LIB");
    int (*standin_creates)(void) = NULL, (*standin_frames)(void) = NULL;
    double min_db = getenv("AEC_TEST_MIN_DB") ? atof(getenv("AEC_TEST_MIN_DB"))
                                              : 20.0;
    const char *names[2] = { "modulated noise", "speech-like" };
    double off_db[2], on_db[2], near_db[2], unused;
    int speech, mis, failed = 0;

    sem_init(&drv_credit, 0, 0);
    for (speech = 0; speech < 2; speech++) {
        make_signals(speech);

        /* AEC off: no reference requested, the echo stays */
        start(4);
        warm_up();
        off_db[speech] = run_pass(0, &mis, &unused);
        assert(drv_reads_ref == 0);
        stop();

        /* AEC on */
        start(4);
        assert(lib);
        p3_audio.effects_library = dlopen(lib, RTLD_NOW | RTLD_LOCAL);
        if (!p3_audio.effects_library) {
            fprintf(stderr, "dlopen %s: %s\n", lib, dlerror());
            return 1;
        }
        *(void **)&standin_creates =
            dlsym(p3_audio.effects_library, "aec_standin_creates");
        *(void **)&standin_frames =
            dlsym(p3_audio.effects_library, "aec_standin_frames");
        assert(IMP_AI_EnableAec(0, 0, 0, 0) == 0);
        assert(p3_audio.aec_on && p3_audio.aec && drv_aec);
        if (standin_creates)
            assert(standin_creates() == 1);
        assert(IMP_AI_EnableAecRefFrame(0, 0, 0, 0) == -1);
        warm_up();
        on_db[speech] = run_pass(1, &mis, &near_db[speech]);
        assert(drv_bad_aec == 0);
        assert(drv_reads_ref == drv_reads && drv_reads >= FRAMES);
        if (standin_frames)
            assert(standin_frames() >= FRAMES);
        if (mis) {
            fprintf(stderr, "aec %s: %d of %d references not aligned with "
                            "their frame\n", names[speech], mis, FRAMES);
            failed = 1;
        }
        assert(IMP_AI_DisableAec(0, 0) == 0);
        assert(!p3_audio.aec_on && !drv_aec);
        stop();
        /* p3_effects_load keeps the handle; a fresh library per pass */
        dlclose(p3_audio.effects_library);
        p3_audio.effects_library = NULL;

        printf("T40/T41 AEC %s (%s): ERLE off %.1f dB, on %.1f dB, "
               "near end alone %+.1f dB\n",
               names[speech], standin_frames ? "AECM stand-in" : lib,
               off_db[speech], on_db[speech], near_db[speech]);
        if (fabs(off_db[speech]) > 1.0 || on_db[speech] < min_db ||
            fabs(near_db[speech]) > 3.0) {
            fprintf(stderr, "aec %s: ERLE off %.1f (want ~0), on %.1f "
                            "(want >= %.1f), near end %+.1f dB (want +-3)\n",
                    names[speech], off_db[speech], on_db[speech], min_db,
                    near_db[speech]);
            failed = 1;
        }
    }
    if (!failed)
        printf("T40/T41 AEC (#1930): all checks passed\n");
    return failed;
}
