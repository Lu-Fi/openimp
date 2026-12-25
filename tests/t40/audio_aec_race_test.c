/* #2223 / #2224: AEC process vs free on every P3 SoC (T32/T33/T40/T41).
 *
 * Before #2223 p3_ai_aec_run read p3_audio.aec without a lock and called
 * aec_process on it while IMP_AI_DisableAec / IMP_AI_Disable cleared the
 * handle and called aec_free (use-after-free).  The vendor (T40 1.3.1 ai.c.o)
 * holds the channel AEC mutex (chn+392) around fun_ai_aec_process in
 * _ai_record_thread (0x6828..0x68b8) and around the aec_on clear in
 * IMP_AI_DisableAec (0x51d0..0x51dc).
 *
 * Fake OSS3 driver (reference copied while AMIC_ENABLE_AEC is on and the
 * caller passes stream.aec) and fake audio_process_aec_* entry points in this
 * executable (found through dlopen(NULL)).  The fake free never releases the
 * memory, it marks the handle dead; process checks the mark before and after
 * a short sleep, so a process on a freed handle is counted, not a crash.
 *
 * Checks:
 * 1. race: thread A GetFrame/ReleaseFrame loop, thread B EnableAec/DisableAec
 *    loop (+ one IMP_AI_Disable at the end): no process on a dead handle,
 *    no process while a free of the same handle runs.
 * 2. stereo: aecChn 1 -> only the right lane goes through the AEC, the left
 *    lane is untouched; aecChn 0 the other way round.
 * 3. SetChnParam like vendor T40 0x472c / T41 0x5838: aecChn >= 2, depth < 2,
 *    depth > frmNum, device 2, AI disabled -> -1.
 * 4. reference ring not available after AMIC_ENABLE_AEC -> -1 and the driver
 *    reference is off again (AMIC_DISABLE_AEC). */
#include <assert.h>
#include <dlfcn.h>
#include <errno.h>
#include <fcntl.h>
#include <pthread.h>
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
#define _Static_assert(...) extern int audio_aec_race_test_unused
#include "../../src/t40/openimp_p3_audio.c"
#undef _Static_assert
#undef ioctl

#define RATE 16000
#define NPF 160
#define MIC_L 1000
#define MIC_R 2000
#define AEC_OUT 0x1234

static volatile int drv_on, drv_aec, drv_channels = 1;
static volatile int drv_disable_aec;

static int fake_ioctl(int fd, unsigned long request, long arg)
{
    (void)fd;
    if (request == AMIC_AI_ENABLE_STREAM) {
        drv_on = 1;
    } else if (request == AMIC_AI_DISABLE_STREAM) {
        drv_on = 0;
    } else if (request == AMIC_ENABLE_AEC) {
        *(int *)arg = 0;
        drv_aec = 1;
    } else if (request == AMIC_DISABLE_AEC) {
        drv_aec = 0;
        drv_disable_aec++;
    } else if (request == AMIC_AI_GET_STREAM) {
        P3AudioInputStream *s = (P3AudioInputStream *)arg;
        int16_t *d = (int16_t *)(void *)s->data;
        unsigned int i;

        usleep(100);
        if (!drv_on)
            return -1;
        for (i = 0; i < s->size / 2; i++)
            d[i] = drv_channels == 2 && (i & 1) ? MIC_R : MIC_L;
        if (drv_aec && s->aec)
            memset(s->aec, 0x11, s->aec_size);
    }
    return 0;
}

/* ---- fake libaudioProcess AEC ------------------------------------------ */
#define ALIVE 0x0a11feedU
#define DEAD 0xdeadbeefU
typedef struct {
    volatile unsigned int magic;
    volatile int in_process;
} FakeAec;

static volatile int aec_bad, aec_overlap, aec_processed, aec_created;

void *audio_process_aec_create(int rate, const char *profile)
{
    FakeAec *a = calloc(1, sizeof(*a));

    (void)rate;
    (void)profile;
    assert(a);
    a->magic = ALIVE;
    __sync_fetch_and_add(&aec_created, 1);
    return a;
}

int audio_process_aec_process(void *h, void *f)
{
    FakeAec *a = h;
    P3AecFrame *frame = f;
    int16_t *out = frame->out;
    int i;

    if (a->magic != ALIVE)
        __sync_fetch_and_add(&aec_bad, 1);
    a->in_process = 1;
    usleep(50);                         /* widen the window for a free */
    if (a->magic != ALIVE)
        __sync_fetch_and_add(&aec_bad, 1);
    for (i = 0; i < frame->len / 2; i++)
        out[i] = AEC_OUT;
    a->in_process = 0;
    __sync_fetch_and_add(&aec_processed, 1);
    return 0;
}

int audio_process_aec_free(void *h)
{
    FakeAec *a = h;

    if (a->in_process)
        __sync_fetch_and_add(&aec_overlap, 1);
    a->magic = DEAD;                    /* leaked on purpose: no real UAF */
    return 0;
}

static void start(int channels, int aec_chn)
{
    IMPAudioIChnParam cp;

    drv_channels = channels;
    memset(&p3_audio.ai_attr, 0, sizeof(p3_audio.ai_attr));
    p3_audio.ai_attr.samplerate = RATE;
    p3_audio.ai_attr.bitwidth = AUDIO_BIT_WIDTH_16;
    p3_audio.ai_attr.soundmode =
        channels == 2 ? AUDIO_SOUND_MODE_STEREO : AUDIO_SOUND_MODE_MONO;
    p3_audio.ai_attr.frmNum = 20;
    p3_audio.ai_attr.numPerFrm = NPF;
    p3_audio.ai_attr.chnCnt = 1;
    if (p3_audio.fd < 0)
        p3_audio.fd = open("/dev/null", O_RDONLY);
    assert(p3_audio.fd >= 0);
    assert(IMP_AI_Enable(0) == 0);
    memset(&cp, 0, sizeof(cp));
    cp.usrFrmDepth = 4;
    cp.aecChn = aec_chn;
    assert(IMP_AI_SetChnParam(0, 0, &cp) == 0);
    assert(IMP_AI_EnableChn(0, 0) == 0);
}

static volatile int stop_reader;
static volatile int reader_frames;

static void *reader(void *arg)
{
    IMPAudioFrame f;

    (void)arg;
    while (!stop_reader) {
        if (IMP_AI_GetFrame(0, 0, &f, BLOCK) == 0) {
            reader_frames++;
            (void)IMP_AI_ReleaseFrame(0, 0, &f);
        }
    }
    return NULL;
}

static void test_race(void)
{
    pthread_t t;
    int i;

    start(1, 0);
    stop_reader = 0;
    assert(pthread_create(&t, NULL, reader, NULL) == 0);
    for (i = 0; i < 3000; i++) {
        assert(IMP_AI_EnableAec(0, 0, 0, 0) == 0);
        usleep(i % 7 * 20);
        assert(IMP_AI_DisableAec(0, 0) == 0);
    }
    assert(IMP_AI_EnableAec(0, 0, 0, 0) == 0);
    usleep(2000);
    stop_reader = 1;
    assert(IMP_AI_Disable(0) == 0);     /* releases the AEC under the lock */
    pthread_join(t, NULL);
    printf("race: %d frames, %d processed, %d created, bad %d, overlap %d\n",
           reader_frames, aec_processed, aec_created, aec_bad, aec_overlap);
    if (aec_bad || aec_overlap) {
        fprintf(stderr, "FAIL: aec_process ran on a freed AEC handle (#2223)\n");
        exit(1);
    }
    assert(aec_processed > 0 && reader_frames > 0);
}

static void test_stereo(int aec_chn)
{
    IMPAudioFrame f;
    const int16_t *s;
    int i, got = 0, tries;

    start(2, aec_chn);
    assert(IMP_AI_EnableAec(0, 0, 0, 0) == 0);
    for (tries = 0; tries < 200 && !got; tries++) {
        int before = aec_processed;

        assert(IMP_AI_GetFrame(0, 0, &f, BLOCK) == 0);
        if (aec_processed != before) {
            s = (const int16_t *)(void *)f.virAddr;
            for (i = 0; i < NPF; i++) {
                int16_t l = s[2 * i], r = s[2 * i + 1];

                if (aec_chn ? (l != MIC_L || r != AEC_OUT)
                            : (l != AEC_OUT || r != MIC_R)) {
                    fprintf(stderr, "FAIL: stereo aecChn %d sample %d: %d/%d\n",
                            aec_chn, i, l, r);
                    exit(1);
                }
            }
            got = 1;
        }
        assert(IMP_AI_ReleaseFrame(0, 0, &f) == 0);
    }
    assert(got);
    assert(IMP_AI_Disable(0) == 0);
    printf("stereo aecChn %d: AEC lane only\n", aec_chn);
}

static void test_set_chn_param(void)
{
    IMPAudioIChnParam cp;

    memset(&cp, 0, sizeof(cp));
    cp.usrFrmDepth = 4;
    assert(IMP_AI_SetChnParam(0, 0, &cp) == -1);    /* AI not enabled */
    start(1, 0);
    assert(IMP_AI_DisableChn(0, 0) == 0);
    cp.aecChn = 2;
    assert(IMP_AI_SetChnParam(0, 0, &cp) == -1);
    cp.aecChn = -1;
    assert(IMP_AI_SetChnParam(0, 0, &cp) == -1);
    cp.aecChn = 1;
    cp.usrFrmDepth = 1;
    assert(IMP_AI_SetChnParam(0, 0, &cp) == -1);
    cp.usrFrmDepth = 21;
    assert(IMP_AI_SetChnParam(0, 0, &cp) == -1);
    cp.usrFrmDepth = 20;
    assert(IMP_AI_SetChnParam(2, 0, &cp) == -1);
    assert(IMP_AI_SetChnParam(0, 1, &cp) == -1);
    assert(IMP_AI_SetChnParam(0, 0, NULL) == -1);
    assert(IMP_AI_SetChnParam(0, 0, &cp) == 0);
    assert(IMP_AI_Disable(0) == 0);
    printf("SetChnParam: vendor range checks\n");
}

static void test_ring_failure(void)
{
    int disables;

    start(1, 0);
    /* channel on but no capture ring (as after a failed ring start): the
     * reference ring cannot be set up */
    p3_capture_stop();
    p3_audio.cap_frame_bytes = 0;
    assert(p3_audio.ai_channel_enabled && !p3_audio.cap_ref);
    disables = drv_disable_aec;
    assert(IMP_AI_EnableAecRefFrame(0, 0, 0, 0) == -1);
    if (drv_aec || drv_disable_aec != disables + 1) {
        fprintf(stderr, "FAIL: driver reference left on after a ring failure (#2224)\n");
        exit(1);
    }
    assert(IMP_AI_EnableAec(0, 0, 0, 0) == -1);
    assert(!drv_aec && !p3_audio.aec_on);
    assert(IMP_AI_Disable(0) == 0);
    printf("ring failure: AMIC_DISABLE_AEC sent\n");
}

/* argument "race": only the two-thread case (to show the old code fails) */
int main(int argc, char **argv)
{
    p3_audio.fd = -1;
    p3_audio.effects_library = dlopen(NULL, RTLD_NOW);
    assert(p3_audio.effects_library);
    if (argc > 1 && !strcmp(argv[1], "race")) {
        test_race();
        return 0;
    }
    test_set_chn_param();
    test_ring_failure();
    test_stereo(1);
    test_stereo(0);
    test_race();
    printf("audio_aec_race_test: PASS\n");
    return 0;
}
