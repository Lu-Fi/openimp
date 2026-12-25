/* T40 / T41 AI effects: library load failure path and the effects lock
 * (#2362, review A-29 / A-30).
 *
 * A-29: p3_effects_load kept the dlopen handle when one of the 11 symbols
 * was missing; the next IMP_AI_EnableNs saw the handle, returned 0 from the
 * load and went on with a partly NULL table.  Now the library is closed and
 * every Enable* fails again (the T31 file's t31_effects_load does the same).
 *
 * A-30: IMP_AI_DisableNs/Agc/Hpf freed the handle while the GetFrame caller
 * was inside p3_process_effects (ns_process).  Now Enable/Disable and the
 * processing run under p3_fx_lock (T31 file: t31_ai_fx_lock).
 *
 * dlopen/dlsym/dlclose and libaudioProcess are faked; no audio device. */
#include <dlfcn.h>
#include <pthread.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

int64_t IMP_System_GetTimeStamp(void) { return 0; }

static void *fake_dlopen(const char *name, int flags);
static void *fake_dlsym(void *handle, const char *name);
static int fake_dlclose(void *handle);
#define dlopen fake_dlopen
#define dlsym fake_dlsym
#define dlclose fake_dlclose
#define _Static_assert(...) extern int audio_fx_lock_test_unused
#include "../../src/t40/openimp_p3_audio.c"
#undef _Static_assert
#undef dlopen
#undef dlsym
#undef dlclose

static int lib_token, opens, closes, missing_agc_free;
static volatile int use_after_free;
static int failures;

#define CHECK(cond)                                                            \
    do {                                                                       \
        if (!(cond)) {                                                         \
            fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond);    \
            failures++;                                                        \
        }                                                                      \
    } while (0)

struct fx_handle {
    volatile int alive;
};

static void hpf_create_stub(int16_t *a, int16_t *b, int16_t c, int16_t d,
                            int e, int f)
{
    (void)a; (void)b; (void)c; (void)d; (void)e; (void)f;
}
static int hpf_process_stub(int16_t *s, int16_t *x, int n)
{
    (void)s; (void)x; (void)n;
    return 0;
}
static void hpf_free_stub(void) {}
static void *create_stub(void)
{
    struct fx_handle *h = calloc(1, sizeof(*h)); /* never freed: no real UAF */

    if (h)
        h->alive = 1;
    return h;
}
static int ns_set_config_stub(void *h, int rate, int mode)
{
    (void)h; (void)rate; (void)mode;
    return 0;
}
static void ns_process_stub(void *handle, const float *const *in, int n,
                            float *const *out)
{
    struct fx_handle *h = handle;

    (void)in; (void)n; (void)out;
    if (!h || !h->alive)
        use_after_free = 1;
    usleep(50); /* widen the window a Disable can hit */
    if (!h || !h->alive)
        use_after_free = 1;
}
static int free_stub(void *handle)
{
    struct fx_handle *h = handle;

    if (h)
        h->alive = 0;
    return 0;
}
static int agc_set_config_stub(void *h, int a, int b, int c, int d,
                               P3WebRtcAgcConfig cfg)
{
    (void)h; (void)a; (void)b; (void)c; (void)d; (void)cfg;
    return 0;
}
static int agc_process_stub(void *h, const int16_t *const *in, size_t a,
                            size_t b, int16_t *const *out, int32_t c,
                            int32_t *d, int16_t e, uint8_t *f)
{
    (void)h; (void)in; (void)a; (void)b; (void)out; (void)c; (void)d;
    (void)e; (void)f;
    return 0;
}

static void *fake_dlopen(const char *name, int flags)
{
    (void)flags;
    if (strcmp(name, "libaudioProcess.so"))
        return NULL;
    opens++;
    return &lib_token;
}

static void *fake_dlsym(void *handle, const char *name)
{
    static const struct {
        const char *name;
        void *fn;
    } table[] = {
        { "audio_process_hpf_create", (void *)hpf_create_stub },
        { "audio_process_hpf_process", (void *)hpf_process_stub },
        { "audio_process_hpf_free", (void *)hpf_free_stub },
        { "audio_process_ns_create", (void *)create_stub },
        { "audio_process_ns_set_config", (void *)ns_set_config_stub },
        { "audio_process_ns_process", (void *)ns_process_stub },
        { "audio_process_ns_free", (void *)free_stub },
        { "audio_process_agc_create", (void *)create_stub },
        { "audio_process_agc_set_config", (void *)agc_set_config_stub },
        { "audio_process_agc_process", (void *)agc_process_stub },
        { "audio_process_agc_free", (void *)free_stub },
    };
    size_t i;

    if (handle != &lib_token)
        return NULL;
    if (missing_agc_free && !strcmp(name, "audio_process_agc_free"))
        return NULL;
    for (i = 0; i < sizeof(table) / sizeof(table[0]); i++)
        if (!strcmp(table[i].name, name))
            return table[i].fn;
    return NULL;
}

static int fake_dlclose(void *handle)
{
    if (handle == &lib_token)
        closes++;
    return 0;
}

static volatile int stop;

static void *frame_loop(void *arg)
{
    int16_t samples[320];

    (void)arg;
    memset(samples, 0, sizeof(samples));
    while (!stop)
        p3_process_effects(samples, 320); /* the GetFrame caller's chain */
    return NULL;
}

int main(void)
{
    IMPAudioIOAttr attr;
    pthread_t thread;
    int i;

    memset(&attr, 0, sizeof(attr));
    attr.samplerate = AUDIO_SAMPLE_RATE_16000;
    attr.bitwidth = AUDIO_BIT_WIDTH_16;
    attr.soundmode = AUDIO_SOUND_MODE_MONO;
    attr.numPerFrm = 320;
    attr.chnCnt = 1;

    /* A-29: library without audio_process_agc_free */
    missing_agc_free = 1;
    CHECK(IMP_AI_EnableNs(&attr, 1) == -1);
    CHECK(IMP_AI_EnableNs(&attr, 1) == -1);
    CHECK(IMP_AI_EnableAgc(&attr, (IMPAudioAgcConfig){ 3, 9 }) == -1);
    CHECK(!p3_audio.ns_enabled && !p3_audio.agc_enabled);
    CHECK(p3_audio.effects_library == NULL);
    CHECK(opens == 3 && closes == 3);

    /* complete library: loads once */
    missing_agc_free = 0;
    CHECK(IMP_AI_EnableNs(&attr, 1) == 0);
    CHECK(opens == 4 && closes == 3);

    /* A-30: Enable/Disable Ns while frames run through the chain */
    p3_audio.ai_attr = attr;
    stop = 0;
    if (pthread_create(&thread, NULL, frame_loop, NULL))
        return 1;
    for (i = 0; i < 3000 && !use_after_free; i++) {
        CHECK(IMP_AI_DisableNs() == 0);
        CHECK(IMP_AI_EnableNs(&attr, 1) == 0);
    }
    stop = 1;
    pthread_join(thread, NULL);
    CHECK(!use_after_free);
    CHECK(IMP_AI_DisableNs() == 0);

    if (failures) {
        fprintf(stderr, "audio-fx-lock: %d failure(s)%s\n", failures,
                use_after_free ? " (ns handle freed under ns_process)" : "");
        return 1;
    }
    printf("audio-fx-lock: OK (failed load closes the library, Disable waits for the chain)\n");
    return 0;
}
