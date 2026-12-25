/*
 * ao_sendframe_test - IMP_AO_SendFrame against a fake OSS2 /dev/dsp.
 *
 * Builds src/t31/openimp_t31_audio.c (T31 / T20 / T21 / T30 path) with open,
 * ioctl and close wrapped. The fake SNDCTL_EXT_SET_AO_STREAM behaves like
 * xb_snd_dsp.c dsp_ioctl_ao_stream: it returns 0 and writes the byte count
 * back into stream.size. ao_copy_from_user copies whole 10 ms fragments
 * only, so a write that is not a multiple of one never completes on the
 * device (the caller blocks for good); the fake counts such a write as
 * stuck and fails it.
 *
 * Checks:
 *   - frames of any length reach the driver in whole fragments only, and
 *     FlushChnBuf plays the remainder padded with silence;
 *   - the data is unchanged at the default volume (60);
 *   - SetVol 120 makes the output louder, 20 quieter, SetVolMute silent;
 *   - a driver error makes SendFrame fail.
 */
#define _GNU_SOURCE
#include <pthread.h>
#include <stdarg.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <math.h>
#include <unistd.h>

#include <imp/imp_audio.h>

#define FAKE_FD    77
#define FRAGMENT   320u         /* 10 ms of 16 kHz mono S16 */

#define T31_AO_SET_STREAM 0x40085069UL
#define T31_AO_CLEAR_STREAM 0x4004506aUL
#define T31_AI_DISABLE_AEC 0x40045064UL
#define T31_AI_ENABLE_AEC 0x40045065UL
#define T31_AI_GET_STREAM 0x400c5068UL

typedef struct {
    void *data;
    void *aec;
    uint32_t size;
} FakeInputStream;

/* AI side: 10 ms chunks of a far-end signal (the driver reference) and
 * of the microphone, which hears that signal through a short echo path */
static int aec_enabled_in_driver;
static int fail_aec_enable;
static int16_t far_history[64];
static uint32_t far_seed = 1;
static unsigned long far_samples;
static double mic_in_energy, far_in_energy;

typedef struct {
    void *data;
    uint32_t size;
} FakeOutputStream;

static uint8_t sink[65536];
static size_t sink_len;
static int fail_writes;
static int set_calls;
static int stuck_writes;
static volatile int slow_writes, in_write, clear_during_write;

int __real_open(const char *path, int flags, ...);
int __real_ioctl(int fd, unsigned long request, void *arg);
int __real_close(int fd);

int __wrap_open(const char *path, int flags, ...)
{
    if (!strcmp(path, "/dev/dsp"))
        return FAKE_FD;
    return __real_open(path, flags, 0);
}

int __wrap_close(int fd)
{
    return fd == FAKE_FD ? 0 : __real_close(fd);
}

int __wrap_ioctl(int fd, unsigned long request, void *arg)
{
    if (fd != FAKE_FD)
        return __real_ioctl(fd, request, arg);
    if (request == T31_AO_SET_STREAM) {
        FakeOutputStream *stream = arg;
        uint32_t take = stream->size;

        set_calls++;
        if (fail_writes)
            return -1;
        if (slow_writes) {
            /* a driver write that blocks while the DMA ring is full */
            in_write = 1;
            usleep(300);
            in_write = 0;
            return 0;
        }
        if (!take || take % FRAGMENT) {
            stuck_writes++;     /* the real driver never returns */
            return -1;
        }
        if (sink_len + take > sizeof(sink))
            take = (uint32_t)(sizeof(sink) - sink_len);
        memcpy(sink + sink_len, stream->data, take);
        sink_len += take;
        stream->size = take;
        return 0;               /* OSS2: success is 0, not a byte count */
    }
    if (request == T31_AI_ENABLE_AEC) {
        if (fail_aec_enable)
            return -1;
        aec_enabled_in_driver = 1;
        return 0;
    }
    if (request == T31_AI_DISABLE_AEC) {
        aec_enabled_in_driver = 0;
        return 0;
    }
    if (request == T31_AI_GET_STREAM) {
        FakeInputStream *stream = arg;
        int16_t *mic = stream->data, *ref = stream->aec;
        uint32_t i, n = 160;

        if (stream->size < n * 2)
            return -1;
        for (i = 0; i < n; i++) {
            int32_t far, echo;

            far_seed = far_seed * 1664525u + 1013904223u;
            /* syllable-like envelope: AECM tracks far-end activity
             * against the far-end energy floor, so a stationary signal
             * would look like no far end at all */
            far = (int32_t)(((int32_t)(far_seed >> 16) % 8000 - 4000) *
                            fabs(sin(far_samples++ * M_PI * 3 / 16000)));
            memmove(far_history + 1, far_history,
                    sizeof(far_history) - sizeof(far_history[0]));
            far_history[0] = (int16_t)far;
            echo = (far_history[3] * 6 + far_history[9] * 3 -
                    far_history[30] * 2) / 10;
            mic[i] = (int16_t)echo;
            if (ref)
                ref[i] = aec_enabled_in_driver ? (int16_t)far : 0;
            mic_in_energy += (double)echo * echo;
            far_in_energy += (double)far * far;
        }
        stream->size = n * 2;
        usleep(1000);
        return 0;
    }
    if (request == T31_AO_CLEAR_STREAM && in_write)
        clear_during_write++;
    return 0;                   /* SPEED/CHANNELS/SETFMT/ENABLE/GAIN... */
}

int64_t IMP_System_GetTimeStamp(void)
{
    return 0;
}

static int failures;

#define CHECK(cond, ...) do {                                         \
        if (!(cond)) {                                                \
            failures++;                                               \
            fprintf(stderr, "FAIL %s:%d: ", __FILE__, __LINE__);      \
            fprintf(stderr, __VA_ARGS__);                             \
            fputc('\n', stderr);                                      \
        }                                                             \
    } while (0)

/* 2400 samples: not a multiple of the 640-sample period nor of a fragment */
static int16_t pcm[2400];

/* one clip as timps plays it: odd-sized blocks, then FlushChnBuf */
static int send(void)
{
    IMPAudioFrame frame;
    size_t off = 0, block = 1000;   /* bytes, not fragment aligned */

    sink_len = 0;
    set_calls = 0;
    while (off < sizeof(pcm)) {
        size_t n = sizeof(pcm) - off < block ? sizeof(pcm) - off : block;

        memset(&frame, 0, sizeof(frame));
        frame.virAddr = (uint32_t *)(void *)((uint8_t *)pcm + off);
        frame.len = (int)n;
        if (IMP_AO_SendFrame(0, 0, &frame, BLOCK) != 0)
            return -1;
        off += n;
    }
    return IMP_AO_FlushChnBuf(0, 0);
}

static int tail_silent(void)
{
    size_t i;

    for (i = sizeof(pcm); i < sink_len; i++)
        if (sink[i])
            return 0;
    return 1;
}

static long peak(void)
{
    long max = 0;
    size_t i;

    for (i = 0; i + 1 < sink_len; i += 2) {
        int16_t v;
        long a;

        memcpy(&v, sink + i, sizeof(v));
        a = v < 0 ? -(long)v : v;
        if (a > max)
            max = a;
    }
    return max;
}

static int ai_open(int rate, IMPAudioSoundMode mode, int per_frame)
{
    IMPAudioIOAttr attr;

    memset(&attr, 0, sizeof(attr));
    attr.samplerate = rate;
    attr.bitwidth = AUDIO_BIT_WIDTH_16;
    attr.soundmode = mode;
    attr.frmNum = 20;
    attr.numPerFrm = per_frame;
    attr.chnCnt = 1;
    return IMP_AI_SetPubAttr(0, &attr) == 0 && IMP_AI_Enable(0) == 0 ? 0
                                                                     : -1;
}

/* IMP_AI_EnableAec must fail unless the canceller really runs, and when
 * it runs the echo in GetFrame must drop. */
static void aec_checks(void)
{
    double out_energy = 0, mic_energy = 0;
    int i;

    CHECK(IMP_AI_EnableAec(0, 0, 0, 0) != 0, "EnableAec before AI Enable");
    CHECK(ai_open(16000, AUDIO_SOUND_MODE_STEREO, 640) == 0, "AI stereo");
    CHECK(IMP_AI_EnableAec(0, 0, 0, 0) != 0, "EnableAec on a stereo AI");
    IMP_AI_Disable(0);
    CHECK(ai_open(44100, AUDIO_SOUND_MODE_MONO, 441) == 0, "AI 44.1k");
    CHECK(IMP_AI_EnableAec(0, 0, 0, 0) != 0, "EnableAec at 44.1 kHz");
    IMP_AI_Disable(0);
    /* vendor IMP_AI_SetPubAttr refuses frames that are not n x 10 ms
     * (T31 1.1.6 0x22cc-0x2314, #2364) */
    CHECK(ai_open(16000, AUDIO_SOUND_MODE_MONO, 400) != 0, "AI 25 ms refused");
    CHECK(IMP_AI_EnableAec(0, 0, 0, 0) != 0, "EnableAec on 25 ms frames");
    IMP_AI_Disable(0);
    CHECK(ai_open(16000, AUDIO_SOUND_MODE_MONO, 640) == 0, "AI 16k mono");
    fail_aec_enable = 1;
    CHECK(IMP_AI_EnableAec(0, 0, 0, 0) != 0,
          "EnableAec without the driver reference");
    fail_aec_enable = 0;
    CHECK(IMP_AI_SetChnParam(0, 0, &(IMPAudioIChnParam){.usrFrmDepth = 20}) ==
              0 && IMP_AI_EnableChn(0, 0) == 0, "AI EnableChn");
    CHECK(IMP_AI_EnableAec(0, 0, 0, 0) == 0 && aec_enabled_in_driver,
          "EnableAec on 16 kHz mono 40 ms frames");
    CHECK(IMP_AI_EnableAec(0, 0, 0, 0) == 0, "EnableAec twice");
    for (i = 0; i < 100; i++) {         /* 4 s of audio */
        IMPAudioFrame frame;
        const int16_t *pcm;
        int k;

        if (IMP_AI_GetFrame(0, 0, &frame, BLOCK) != 0) {
            CHECK(0, "GetFrame %d", i);
            break;
        }
        pcm = (const int16_t *)(const void *)frame.virAddr;
        if (i >= 50)                    /* after convergence */
            for (k = 0; k < frame.len / 2; k++)
                out_energy += (double)pcm[k] * pcm[k];
        if (i == 49)
            mic_energy = mic_in_energy;
        IMP_AI_ReleaseFrame(0, 0, &frame);
    }
    mic_energy = mic_in_energy - mic_energy;
    printf("T31 AI AEC through GetFrame: echo reduced %.1f dB\n",
           10 * log10((mic_energy + 1) / (out_energy + 1)));
    CHECK(out_energy * 100 < mic_energy, "echo reduced by less than 20 dB");
    CHECK(IMP_AI_DisableAec(0, 0) == 0 && !aec_enabled_in_driver,
          "DisableAec");
    IMP_AI_DisableChn(0, 0);
    IMP_AI_Disable(0);
}

/* #2359 A-31: ClearChnBuf from a second thread while SendFrame writes
 * (vendor T31 1.1.6 IMP_AO_ClearChnBuf holds the channel mutex) */
static volatile int race_stop;

static void *clear_loop(void *arg)
{
    (void)arg;
    while (!race_stop) {
        (void)IMP_AO_ClearChnBuf(0, 0);
        usleep(50);
    }
    return NULL;
}

static void clear_race(void)
{
    IMPAudioFrame frame;
    pthread_t thread;
    int i;

    slow_writes = 1;
    race_stop = 0;
    if (pthread_create(&thread, NULL, clear_loop, NULL)) {
        CHECK(0, "clear thread");
        return;
    }
    for (i = 0; i < 200 && !clear_during_write; i++) {
        memset(&frame, 0, sizeof(frame));
        frame.virAddr = (uint32_t *)(void *)pcm;
        frame.len = 1280; /* one period: one driver write per call */
        (void)IMP_AO_SendFrame(0, 0, &frame, BLOCK);
    }
    race_stop = 1;
    pthread_join(thread, NULL);
    slow_writes = 0;
    CHECK(clear_during_write == 0,
          "ClearChnBuf ran %d times inside a SendFrame driver write",
          clear_during_write);
}

/* #2359 (A-32): vendor T31 1.1.6 SendFrame has no pause test, frames queue
 * in the frmNum ring (BLOCK waits for a node, NOBLOCK fails); the play
 * thread plays them after ResumeChn */
static IMPAudioFrame pause_frame;
static volatile int pause_ret = 99;
static void *pause_sender(void *arg)
{
    (void)arg;
    pause_ret = IMP_AO_SendFrame(0, 0, &pause_frame, BLOCK);
    return NULL;
}

static void pause_queue(int depth)
{
    pthread_t sender;
    int i, ok = 1;

    memset(&pause_frame, 0, sizeof(pause_frame));
    pause_frame.virAddr = (uint32_t *)(void *)pcm;
    pause_frame.len = 1000;
    sink_len = 0;
    CHECK(IMP_AO_PauseChn(0, 0) == 0, "PauseChn");
    for (i = 0; i < depth; i++)
        ok &= IMP_AO_SendFrame(0, 0, &pause_frame, NOBLOCK) == 0;
    CHECK(ok, "SendFrame while paused must queue (vendor)");
    CHECK(sink_len == 0, "paused: %zu bytes reached the driver", sink_len);
    CHECK(IMP_AO_SendFrame(0, 0, &pause_frame, NOBLOCK) == -1,
          "paused + full: NOBLOCK must fail");
    CHECK(pthread_create(&sender, NULL, pause_sender, NULL) == 0, "thread");
    usleep(100000);
    CHECK(pause_ret == 99, "paused + full: BLOCK must wait");
    CHECK(IMP_AO_ResumeChn(0, 0) == 0, "ResumeChn");
    pthread_join(sender, NULL);
    CHECK(pause_ret == 0, "waiting sender after Resume: %d", pause_ret);
    CHECK(IMP_AO_FlushChnBuf(0, 0) == 0 &&
          sink_len >= (size_t)(depth + 1) * 1000u,
          "resume played %zu bytes", sink_len);
    /* ClearChnBuf drops the held frames */
    CHECK(IMP_AO_PauseChn(0, 0) == 0 &&
          IMP_AO_SendFrame(0, 0, &pause_frame, NOBLOCK) == 0 &&
          IMP_AO_ClearChnBuf(0, 0) == 0 && IMP_AO_ResumeChn(0, 0) == 0,
          "pause / clear / resume");
}

int main(void)
{
    IMPAudioIOAttr attr;
    size_t i;

    for (i = 0; i < sizeof(pcm) / sizeof(pcm[0]); i++)
        pcm[i] = (int16_t)((i % 32) < 16 ? 4000 : -4000);

    /* #2211: Enable before SetPubAttr (fragment 0) must fail, not SIGFPE;
     * same for a rate SetPubAttr accepts but below one 10 ms sample. */
    CHECK(IMP_AO_Enable(0) == -1, "Enable without SetPubAttr must fail");
    memset(&attr, 0, sizeof(attr));
    attr.samplerate = 50;
    attr.bitwidth = AUDIO_BIT_WIDTH_16;
    attr.soundmode = AUDIO_SOUND_MODE_MONO;
    attr.frmNum = 20;
    attr.numPerFrm = 640;
    attr.chnCnt = 1;
    CHECK(IMP_AO_SetPubAttr(0, &attr) == 0, "SetPubAttr 50 Hz");
    CHECK(IMP_AO_Enable(0) == -1, "Enable with a 0-byte fragment must fail");

    memset(&attr, 0, sizeof(attr));
    attr.samplerate = AUDIO_SAMPLE_RATE_16000;
    attr.bitwidth = AUDIO_BIT_WIDTH_16;
    attr.soundmode = AUDIO_SOUND_MODE_MONO;
    attr.frmNum = 20;
    attr.numPerFrm = 640;
    attr.chnCnt = 1;
    CHECK(IMP_AO_SetPubAttr(0, &attr) == 0, "SetPubAttr");
    CHECK(IMP_AO_Enable(0) == 0, "Enable");
    CHECK(IMP_AO_EnableChn(0, 0) == 0, "EnableChn");

    CHECK(send() == 0, "SendFrame + FlushChnBuf at the default volume");
    CHECK(stuck_writes == 0, "%d writes not made of whole fragments",
          stuck_writes);
    CHECK(sink_len >= sizeof(pcm) && sink_len % FRAGMENT == 0 &&
          sink_len < sizeof(pcm) + 1280u,
          "driver got %zu bytes for a %zu-byte clip", sink_len, sizeof(pcm));
    CHECK(!memcmp(sink, pcm, sizeof(pcm)) && tail_silent(),
          "clip unchanged at volume 60, padding silent");
    CHECK(set_calls == 4, "%d SET_AO_STREAM calls, 3 periods + flush",
          set_calls);

    CHECK(IMP_AO_SetVol(0, 0, 120) == 0, "SetVol 120");
    CHECK(send() == 0 && sink_len >= sizeof(pcm), "SendFrame at volume 120");
    CHECK(peak() > 4000, "volume 120 peak %ld, input 4000", peak());
    /* #592: vendor scaling trunc(sample * factor), clip +-32767 (not -32768) */
    {
        const int16_t *o = (const int16_t *)(const void *)sink;

        CHECK(o[0] == 32767 && o[16] == -32767,
              "volume 120 clip %d / %d, vendor +-32767", o[0], o[16]);
    }
    CHECK(IMP_AO_SetVol(0, 0, 72) == 0 && send() == 0, "SetVol 72");
    {
        const int16_t *o = (const int16_t *)(const void *)sink;
        int e = (int)(4000 * pow(10.0, (0.5 * 72 - 30.0) / 20.0));

        CHECK(o[0] == e && o[16] == -e && e == 7981,
              "volume 72: %d / %d, vendor trunc %d", o[0], o[16], e);
    }
    CHECK(IMP_AO_SetVol(0, 0, 500) == 0, "SetVol 500 is clamped, returns 0");

    CHECK(IMP_AO_SetVol(0, 0, 20) == 0, "SetVol 20");
    CHECK(send() == 0 && peak() < 4000, "volume 20 peak %ld", peak());

    CHECK(IMP_AO_SetVolMute(0, 0, 1) == 0, "SetVolMute");
    CHECK(send() == 0 && peak() == 0, "muted peak %ld", peak());
    CHECK(IMP_AO_SetVolMute(0, 0, 0) == 0 && IMP_AO_SetVol(0, 0, 60) == 0,
          "unmute");

    fail_writes = 1;
    CHECK(send() != 0, "SendFrame must fail when the driver fails");
    fail_writes = 0;
    CHECK(stuck_writes == 0, "%d writes would have blocked the driver",
          stuck_writes);

    pause_queue((int)attr.frmNum);
    clear_race();

    CHECK(IMP_AO_DisableChn(0, 0) == 0, "DisableChn");
    CHECK(IMP_AO_Disable(0) == 0, "Disable");
    aec_checks();
    if (failures) {
        fprintf(stderr, "%d check(s) failed\n", failures);
        return 1;
    }
    printf("T31 AO SendFrame (OSS2): all checks passed\n");
    return 0;
}
