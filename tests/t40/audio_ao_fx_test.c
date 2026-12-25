/* T40 / T41 AO effects and AI polling (#2272, #2273).
 *
 * #2272: IMP_AO_EnableAgc/DisableAgc/EnableHpf/DisableHpf/SetHpfCoFrequency
 * keep their own state (vendor T41 1.2.5 / T40 1.3.1 ao.c.o handle_ao_hpf,
 * handle_ao_agc, ao_agc_mode) and IMP_AO_SendFrame runs HPF, then AGC, then
 * the software volume on a copy of the frame.  The AI chain must stay
 * untouched by every AO call.  The old code aliased the AO calls to the AI
 * ones: AO_EnableAgc switched the mic AGC on, AO_DisableAgc off, and the
 * played data was never processed.
 *
 * #2273: IMP_AI_PollingFrame waits up to timeout_ms for a queued frame and
 * returns -1 on timeout (old code: 0 at once, empty ring or not).
 *
 * libaudioProcess and the driver ioctl are stubbed; no audio device. */
#include <assert.h>
#include <pthread.h>
#include <unistd.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <sys/ioctl.h>
#include <time.h>

int64_t IMP_System_GetTimeStamp(void) { return 0; }

static int fake_ioctl(int fd, unsigned long request, long arg);
#define ioctl(fd, req, arg) fake_ioctl((fd), (req), (long)(arg))
#define _Static_assert(...) extern int audio_ao_fx_test_unused
#include "../../src/t40/openimp_p3_audio.c"
#undef _Static_assert
#undef ioctl

#define N 320 /* 20 ms at 16 kHz */
static int16_t written[N];
static size_t written_len;
static size_t written_total;
static char order[32];
static int agc_creates, agc_frees, agc_mode_seen, agc_rate_seen;
static int hpf_count_seen;
static void *ai_handle_seen;

static void log_step(char c)
{
    size_t n = strlen(order);

    assert(n + 1 < sizeof(order));
    order[n] = c;
    order[n + 1] = 0;
}

static int fake_ioctl(int fd, unsigned long request, long arg)
{
    (void)fd;
    if ((uint32_t)request == (uint32_t)AMIC_AO_SET_STREAM) {
        P3AudioOutputStream *st = (P3AudioOutputStream *)arg;

        written_total += st->size;
        written_len = st->size;
        if (st->size > sizeof(written))
            return 0;           /* resume writes the held frames at once */
        memcpy(written, st->data, st->size);
    }
    return 0;
}

static void hpf_create_stub(int16_t *a, int16_t *b, int16_t c, int16_t d,
                            int e, int f)
{
    (void)a; (void)b; (void)c; (void)d; (void)e; (void)f;
}

static int hpf_stub(int16_t *state, int16_t *samples, int count)
{
    int i;

    /* the AO filter has its own state */
    assert(state == p3_audio.ao_hpf_state);
    hpf_count_seen = count;
    for (i = 0; i < count; i++)
        samples[i] = (int16_t)(samples[i] + 1);
    log_step('H');
    return 0;
}

static void hpf_free_stub(void) { assert(!"AO DisableHpf must not free"); }

static int agc_handles[4];

static void *agc_create_stub(void)
{
    return &agc_handles[agc_creates++];
}

static int agc_set_config_stub(void *h, int a, int b, int mode, int rate,
                               P3WebRtcAgcConfig cfg)
{
    (void)h; (void)a; (void)b; (void)cfg;
    agc_mode_seen = mode;
    agc_rate_seen = rate;
    return 0;
}

static int agc_stub(void *h, const int16_t *const *in, size_t bands,
                    size_t samples, int16_t *const *out, int32_t level,
                    int32_t *out_level, int16_t echo, uint8_t *sat)
{
    size_t i;

    (void)bands; (void)level; (void)out_level; (void)echo; (void)sat;
    assert(h == p3_audio.ao_agc && h != ai_handle_seen);
    assert(samples == 160);
    assert(in[0] == out[0]);
    /* AGC after the HPF */
    assert(order[0] == 'H');
    for (i = 0; i < samples; i++)
        out[0][i] = (int16_t)(in[0][i] * 2);
    if (order[strlen(order) - 1] != 'A')
        log_step('A');
    return 0;
}

static int agc_free_stub(void *h)
{
    (void)h;
    agc_frees++;
    return 0;
}

static double now_ms(void)
{
    struct timespec ts;

    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (double)ts.tv_sec * 1e3 + (double)ts.tv_nsec / 1e6;
}

static void *queue_frame_later(void *arg)
{
    struct timespec d = { 0, 30 * 1000000L };

    (void)arg;
    nanosleep(&d, NULL);
    pthread_mutex_lock(&p3_cap_lock);
    p3_audio.cap_count = 1;
    pthread_cond_broadcast(&p3_cap_cond);
    pthread_mutex_unlock(&p3_cap_lock);
    return NULL;
}

static void test_polling(void)
{
    double t0, dt;
    pthread_t thread;

    p3_audio.ai_channel_enabled = 1;
    p3_audio.frame_outstanding = 0;
    p3_audio.cap_running = 1;       /* ring present, no thread needed */
    p3_audio.cap_count = 0;

    /* empty ring: waits ~timeout, then -1 (old code: 0 at once) */
    t0 = now_ms();
    assert(IMP_AI_PollingFrame(0, 0, 50) == -1);
    dt = now_ms() - t0;
    assert(dt >= 45.0 && dt < 1000.0);

    /* frame queued during the wait: 0 before the timeout */
    assert(pthread_create(&thread, NULL, queue_frame_later, NULL) == 0);
    t0 = now_ms();
    assert(IMP_AI_PollingFrame(0, 0, 2000) == 0);
    dt = now_ms() - t0;
    assert(pthread_join(thread, NULL) == 0);
    assert(dt >= 20.0 && dt < 1500.0);

    /* frame already queued: 0 at once */
    assert(IMP_AI_PollingFrame(0, 0, 0) == 0);
    assert(IMP_AI_PollingFrame(2, 0, 10) == -1);
    p3_audio.frame_outstanding = 1;
    assert(IMP_AI_PollingFrame(0, 0, 10) == -1);
    p3_audio.frame_outstanding = 0;
    p3_audio.cap_count = 0;
    p3_audio.cap_running = 0;
    p3_audio.ai_channel_enabled = 0;
}

/* #2359 (A-32): vendor SendFrame keeps queueing while paused (frmNum
 * nodes; BLOCK waits for a node, NOBLOCK fails), ResumeChn plays them */
static IMPAudioFrame pause_frame;
static volatile int pause_sender_ret = 99;
static void *pause_sender(void *arg)
{
    (void)arg;
    pause_sender_ret = IMP_AO_SendFrame(0, 0, &pause_frame, BLOCK);
    return NULL;
}

static void test_pause(int16_t *pcm, size_t bytes)
{
    pthread_t sender;
    size_t base;

    memset(&pause_frame, 0, sizeof(pause_frame));
    pause_frame.virAddr = (uint32_t *)(void *)pcm;
    pause_frame.len = (int)bytes;
    p3_audio.ao_attr.frmNum = 3;
    base = written_total;
    assert(IMP_AO_PauseChn(0, 0) == 0);
    assert(IMP_AO_SendFrame(0, 0, &pause_frame, NOBLOCK) == 0);
    assert(IMP_AO_SendFrame(0, 0, &pause_frame, NOBLOCK) == 0);
    assert(IMP_AO_SendFrame(0, 0, &pause_frame, BLOCK) == 0);
    assert(written_total == base);                  /* held, not played */
    assert(IMP_AO_SendFrame(0, 0, &pause_frame, NOBLOCK) == -1);   /* full */
    assert(pthread_create(&sender, NULL, pause_sender, NULL) == 0);
    usleep(100000);
    assert(pause_sender_ret == 99);                 /* BLOCK waits for room */
    assert(IMP_AO_ResumeChn(0, 0) == 0);
    pthread_join(sender, NULL);
    assert(pause_sender_ret == 0);
    assert(written_total == base + 4 * bytes);      /* 3 held + the waiter */
    /* Clear drops what is held */
    assert(IMP_AO_PauseChn(0, 0) == 0);
    assert(IMP_AO_SendFrame(0, 0, &pause_frame, NOBLOCK) == 0);
    assert(IMP_AO_ClearChnBuf(0, 0) == 0);
    assert(IMP_AO_ResumeChn(0, 0) == 0);
    assert(written_total == base + 4 * bytes);
}

int main(void)
{
    IMPAudioIOAttr attr;
    IMPAudioAgcConfig agc = { .TargetLevelDbfs = 3, .CompressionGaindB = 9 };
    IMPAudioFrame frame;
    int16_t pcm[N];
    int i;

    p3_audio.fd = 3;
    p3_audio.effects_library = (void *)&p3_audio; /* skip dlopen */
    p3_audio.hpf_create = hpf_create_stub;
    p3_audio.hpf_process = hpf_stub;
    p3_audio.hpf_free = hpf_free_stub;
    p3_audio.agc_create = agc_create_stub;
    p3_audio.agc_set_config = agc_set_config_stub;
    p3_audio.agc_process = agc_stub;
    p3_audio.agc_free = agc_free_stub;

    memset(&attr, 0, sizeof(attr));
    attr.samplerate = 16000;
    attr.bitwidth = AUDIO_BIT_WIDTH_16;
    attr.soundmode = AUDIO_SOUND_MODE_MONO;
    attr.numPerFrm = N;
    p3_audio.ao_attr = attr;

    /* AO device not enabled: vendor 0 without switching on, cut-off not kept */
    assert(IMP_AO_SetHpfCoFrequency(300) == 0);
    assert(p3_audio.ao_hpf_cutoff == 0);
    assert(IMP_AO_EnableHpf(&attr) == 0 && !p3_audio.ao_hpf_enabled);
    assert(IMP_AO_EnableAgc(&attr, agc) == 0 && !p3_audio.ao_agc_enabled);
    assert(IMP_AO_DisableAgc() == 0 && agc_frees == 1);

    p3_audio.ao_enabled = 1;
    p3_audio.ao_channel_enabled = 1;
    p3_audio.ao_vgain = 1.0;

    /* the mic AGC/HPF are on; AO calls must not touch them */
    p3_audio.agc = ai_handle_seen = &agc_handles[3];
    p3_audio.agc_enabled = 1;
    p3_audio.hpf_enabled = 1;
    p3_audio.hpf_cutoff = 400;
    p3_audio.agc_mode = 3;

    /* cut-off check: rate < cut-off is -1 */
    assert(IMP_AO_SetHpfCoFrequency(20000) == 0);
    assert(IMP_AO_EnableHpf(&attr) == -1);
    assert(IMP_AO_SetHpfCoFrequency(-1) == 0);
    assert(IMP_AO_EnableHpf(&attr) == -1);
    assert(IMP_AO_SetHpfCoFrequency(200) == 0);
    assert(p3_audio.hpf_cutoff == 400);
    assert(IMP_AO_EnableHpf(&attr) == 0 && p3_audio.ao_hpf_enabled);

    attr.samplerate = 11025;
    assert(IMP_AO_EnableAgc(&attr, agc) == -1);
    attr.samplerate = 16000;
    openimp_audio_set_ao_agc_mode(1);
    assert(IMP_AO_EnableAgc(&attr, agc) == 0 && p3_audio.ao_agc_enabled);
    assert(agc_mode_seen == 1 && agc_rate_seen == 16000);
    assert(p3_audio.ao_agc_block == 160);
    assert(p3_audio.agc_mode == 3);

    /* AI chain untouched */
    assert(p3_audio.agc == ai_handle_seen && p3_audio.agc_enabled);
    assert(p3_audio.hpf_enabled && p3_audio.hpf_cutoff == 400);

    /* SendFrame: HPF then AGC on a copy, caller data unchanged */
    for (i = 0; i < N; i++)
        pcm[i] = 100;
    memset(&frame, 0, sizeof(frame));
    frame.virAddr = (uint32_t *)(void *)pcm;
    frame.len = (int)sizeof(pcm);
    assert(IMP_AO_SendFrame(0, 0, &frame, BLOCK) == 0);
    assert(written_len == sizeof(pcm));
    assert(strcmp(order, "HA") == 0);
    assert(hpf_count_seen == N);
    for (i = 0; i < N; i++) {
        assert(written[i] == 202);
        assert(pcm[i] == 100);
    }

    /* with volume: after the effects */
    order[0] = 0;
    p3_audio.ao_vgain = 0.5;
    assert(IMP_AO_SendFrame(0, 0, &frame, BLOCK) == 0);
    for (i = 0; i < N; i++)
        assert(written[i] == 101);
    p3_audio.ao_vgain = 1.0;

    /* AO disable: AI chain stays on */
    assert(IMP_AO_DisableAgc() == 0 && !p3_audio.ao_agc_enabled);
    assert(p3_audio.ao_agc == NULL && agc_frees == 2);
    assert(IMP_AO_DisableHpf() == 0 && !p3_audio.ao_hpf_enabled);
    assert(p3_audio.agc == ai_handle_seen && p3_audio.agc_enabled);
    assert(p3_audio.hpf_enabled);

    /* effects off: data passes unchanged */
    order[0] = 0;
    assert(IMP_AO_SendFrame(0, 0, &frame, BLOCK) == 0);
    assert(order[0] == 0);
    for (i = 0; i < N; i++)
        assert(written[i] == 100);

    test_pause(pcm, sizeof(pcm));
    test_polling();
    printf("audio-ao-fx: ok\n");
    return 0;
}
