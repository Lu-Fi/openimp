/* T32 2.x audio semantics (#329), host test: the vendor software volume
 * curve and clipping, gain/volume ioctl use, AI record thread start, the AO
 * block queue (busy/free with the cache, flush, clear, NOBLOCK), algorithm
 * order, and the extra exports.  /dev/dsp is faked; nothing is played. */
#include <assert.h>
#include <fcntl.h>
#include <math.h>
#include <pthread.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <sys/ioctl.h>
#include <unistd.h>

int64_t IMP_System_GetTimeStamp(void) { return 0; }

static int fake_ioctl(int fd, unsigned long request, long arg);
#define ioctl(fd, req, arg) fake_ioctl((fd), (req), (long)(arg))
#define open(path, flags) fake_open(path)
static int fake_open(const char *path) { (void)path; return 77; }
/* the target ABI asserts (32-bit) do not hold on the 64-bit host */
#define _Static_assert(...) extern int t32_audio2x_test_unused
#include "../../src/t40/openimp_p3_audio.c"
#undef _Static_assert
#undef ioctl
#undef open

static pthread_mutex_t fake_lock = PTHREAD_MUTEX_INITIALIZER;
static uint32_t requests[256];
static unsigned request_count;
static uint32_t last_volume[3];
static long ao_bytes;
static int ao_writes;
static int16_t ao_first[4];
static int16_t ai_level = 3277;

static int fake_ioctl(int fd, unsigned long wide, long arg)
{
    /* p3_audio_parameter passes the request as an int (sign-extended here) */
    uint32_t request = (uint32_t)wide;

    (void)fd;
    pthread_mutex_lock(&fake_lock);
    if (request != AMIC_AI_GET_STREAM && request_count < 256)
        requests[request_count++] = request;
    if (request == AMIC_AI_SET_GAIN || request == AMIC_SPK_SET_GAIN)
        memcpy(last_volume, (const void *)arg, sizeof(last_volume));
    if (request == AMIC_AO_SET_STREAM) {
        const P3AudioOutputStream *s = (const P3AudioOutputStream *)arg;

        if (!ao_writes)
            memcpy(ao_first, s->data, sizeof(ao_first));
        ao_bytes += s->size;
        ao_writes++;
    }
    pthread_mutex_unlock(&fake_lock);
    if (request == AMIC_AI_GET_STREAM) {
        const P3AudioInputStream *s = (const P3AudioInputStream *)arg;
        int16_t *d = s->data;
        uint32_t i;

        for (i = 0; i < s->size / 2; i++)
            d[i] = (int16_t)((i & 1) ? -ai_level : ai_level);
        usleep(2000);
    }
    return 0;
}

static unsigned count_request(uint32_t request)
{
    unsigned i, n = 0;

    pthread_mutex_lock(&fake_lock);
    for (i = 0; i < request_count; i++)
        n += requests[i] == request;
    pthread_mutex_unlock(&fake_lock);
    return n;
}

static int16_t vendor_scale(int16_t x, int vol)
{
    double f = vol <= -30 ? 0.0 : pow(10.0, (vol * 0.5 - 30.0) / 20.0);
    int v = (int)((double)x * f);

    return (int16_t)(v >= 0x8000 ? 0x7fff : v < -0x7fff ? -0x7fff : v);
}

static void test_volume_curve(void)
{
    int16_t in[4] = { 3277, -3277, 32767, -32768 }, out[4];
    int v = 70;

    assert(fabs(t32_vol_factor(&v) - pow(10.0, 0.25)) < 1e-12 && v == 70);
    v = -31;
    assert(t32_vol_factor(&v) == 0.0 && v == -30);
    v = 121;
    assert(fabs(t32_vol_factor(&v) - pow(10.0, 1.5)) < 1e-9 && v == 120);
    /* vendor QEMU run: tone peak 3277 at volume 70 -> 5827 */
    t32_apply_volume(in, out, 4, pow(10.0, 0.25));
    assert(out[0] == 5827 && out[1] == -5827 && out[2] == 32767 && out[3] == -32767);
    t32_apply_volume(in, out, 4, 1.0);
    assert(out[0] == 3277 && out[3] == -32767);   /* clipped also at unity */
}

static void test_ai(void)
{
    IMPAudioIOAttr attr;
    IMPAudioIChnParam cp;
    IMPAudioFrame f;
    int value = -1, i;
    const int16_t *s;
    AudioAI_Type order[3];
    AudioAI_Type mine[3] = { AI_MODULE_HPF, AI_MODULE_NS, AI_MODULE_AGC };

    memset(&attr, 0, sizeof attr);
    attr.samplerate = AUDIO_SAMPLE_RATE_16000;
    attr.bitwidth = AUDIO_BIT_WIDTH_16;
    attr.soundmode = AUDIO_SOUND_MODE_MONO;
    attr.frmNum = 20;
    attr.numPerFrm = 320;
    attr.chnCnt = 1;
    attr.chnCnt = 2;
    assert(IMP_AI_SetPubAttr(0, &attr) == -1);      /* mono needs chnCnt 1 */
    attr.chnCnt = 1;
    assert(IMP_AI_SetPubAttr(2, &attr) == -1);
    assert(IMP_AI_SetPubAttr(0, &attr) == 0);
    assert(request_count == 0);                     /* no ioctl in SetPubAttr */
    assert(IMP_AI_Enable(0) == 0);
    assert(count_request(AMIC_AI_SET_PARAM) == 1 &&
           count_request(AMIC_AI_ENABLE_STREAM) == 1);
    memset(&cp, 0, sizeof cp);
    /* vendor SetChnParam (#931 A11): 2 <= usrFrmDepth <= frmNum, aecChn < 2 */
    assert(IMP_AI_SetChnParam(0, 0, &cp) == -1);    /* usrFrmDepth 0 */
    cp.usrFrmDepth = 1;
    assert(IMP_AI_SetChnParam(0, 0, &cp) == -1);
    cp.usrFrmDepth = 21;
    assert(IMP_AI_SetChnParam(0, 0, &cp) == -1);    /* > frmNum 20 */
    cp.usrFrmDepth = 20; cp.aecChn = 2;
    assert(IMP_AI_SetChnParam(0, 0, &cp) == -1);
    assert(IMP_AI_SetChnParam(2, 0, &cp) == -1);
    cp.aecChn = 0;
    assert(IMP_AI_SetChnParam(0, 1, &cp) == -1);
    assert(IMP_AI_EnableChn(0, 0) == -1);           /* no depth accepted yet */
    cp.usrFrmDepth = 20;
    assert(IMP_AI_SetChnParam(0, 0, &cp) == 0);
    assert(IMP_AI_EnableChn(0, 0) == 0);
    assert(p3_audio.cap_running && p3_audio.cap_depth == 20);
    assert(IMP_AI_GetVol(0, 0, &value) == 0 && value == 60);

    request_count = 0;
    assert(IMP_AI_SetVol(0, 0, 70) == 0 && IMP_AI_GetVol(0, 0, &value) == 0 &&
           value == 70);
    assert(request_count == 0);                     /* software volume */
    assert(IMP_AI_SetGain(0, 0, 40) == 0 && IMP_AI_GetGain(0, 0, &value) == 0 &&
           value == 31);
    assert(request_count == 1 && requests[0] == AMIC_AI_SET_GAIN &&
           last_volume[0] == 1 && last_volume[1] == 31 && last_volume[2] == 31);
    assert(IMP_AI_SetVol(1, 1, 60) == -1 && IMP_AI_GetGain(2, 0, &value) == -1);

    assert(IMP_AI_PollingFrame(0, 0, 1000) == 0);
    assert(IMP_AI_GetFrame(0, 0, &f, BLOCK) == 0 && f.len == 640);
    s = (const int16_t *)(const void *)f.virAddr;
    assert(s[0] == vendor_scale(3277, 70) && s[1] == vendor_scale(-3277, 70));
    assert(IMP_AI_ReleaseFrame(0, 0, &f) == 0);
    assert(IMP_AI_SetVolMute(0, 0, 1) == 0);
    for (i = 0; i < 3; i++) {                       /* frames already queued */
        assert(IMP_AI_GetFrame(0, 0, &f, BLOCK) == 0);
        assert(((const int16_t *)(const void *)f.virAddr)[0] == 0);
        IMP_AI_ReleaseFrame(0, 0, &f);
    }
    assert(IMP_AI_SetVolMute(0, 0, 0) == 0 && IMP_AI_GetVol(0, 0, &value) == 0 &&
           value == 70);
    assert(IMP_AI_GetFrame(0, 0, &f, BLOCK) == 0 &&
           ((const int16_t *)(const void *)f.virAddr)[0] == 5827);
    IMP_AI_ReleaseFrame(0, 0, &f);
    assert(IMP_AI_SetVolMute(0, 0, 2) == -1);

    assert(IMP_AI_GetAlgoOrder(0, 0, order) == 0 && order[0] == AI_MODULE_NS &&
           order[1] == AI_MODULE_AGC && order[2] == AI_MODULE_HPF);
    assert(IMP_AI_SetAlgoOrder(0, 0, mine) == 0 && IMP_AI_GetAlgoOrder(0, 0, order) == 0 &&
           order[0] == AI_MODULE_HPF && order[2] == AI_MODULE_AGC);
    assert(IMP_AI_SetAlgoOrder(2, 0, mine) == -1);
    assert(IMP_AI_SetLpfCoFrequency(3000) == 0 && t32_ai.lpf_cutoff == 3000);

    assert(IMP_AI_DisableChn(0, 0) == 0 && IMP_AI_Disable(0) == 0);
    assert(IMP_AI_SetLpfCoFrequency(1000) == 0 && t32_ai.lpf_cutoff == 3000);
}

static void send(int n, int16_t level, IMPBlock block, int expect)
{
    static int16_t pcm[320];
    IMPAudioFrame f;
    int i;

    for (i = 0; i < 320; i++)
        pcm[i] = level;
    memset(&f, 0, sizeof f);
    f.bitwidth = AUDIO_BIT_WIDTH_16;
    f.soundmode = AUDIO_SOUND_MODE_MONO;
    f.virAddr = (uint32_t *)(void *)pcm;
    f.len = sizeof pcm;
    for (i = 0; i < n; i++)
        assert(IMP_AO_SendFrame(0, 0, &f, block) == expect);
}

static void stat(int total, int free_n, int busy)
{
    IMPAudioOChnState st;

    assert(IMP_AO_QueryChnStat(0, 0, &st) == 0);
    if (st.chnTotalNum != total || st.chnFreeNum != free_n || st.chnBusyNum != busy) {
        fprintf(stderr, "stat %d %d %d, expected %d %d %d\n", st.chnTotalNum,
                st.chnFreeNum, st.chnBusyNum, total, free_n, busy);
        assert(0);
    }
}

static void test_ao(void)
{
    IMPAudioIOAttr attr;
    IMPAudioFrame big;
    int value = -1, i;
    int16_t pcm[400];
    AudioAO_Type order[3];

    memset(&attr, 0, sizeof attr);
    attr.samplerate = AUDIO_SAMPLE_RATE_16000;
    attr.bitwidth = AUDIO_BIT_WIDTH_16;
    attr.soundmode = AUDIO_SOUND_MODE_MONO;
    attr.frmNum = 20;
    attr.numPerFrm = 320;
    attr.chnCnt = 1;
    request_count = 0;
    assert(IMP_AO_SetVol(0, 0, 50) == -1);          /* device not enabled */
    assert(IMP_AO_SetPubAttr(0, &attr) == 0 && request_count == 0);
    assert(attr.numPerFrm == 320 && t32_ao.node_samples == 640);   /* 40 ms */
    assert(IMP_AO_GetPubAttr(0, &attr) == 0 && attr.numPerFrm == 320);
    assert(IMP_AO_Enable(0) == 0);
    assert(count_request(AMIC_AO_SET_PARAM) == 1 &&
           count_request(AMIC_AO_ENABLE_STREAM) == 1);
    assert(IMP_AO_EnableChn(0, 0) == 0);
    stat(20, 20, 0);
    assert(IMP_AO_GetVol(0, 0, &value) == 0 && value == 60);
    request_count = 0;
    assert(IMP_AO_SetVol(0, 0, 50) == 0 && IMP_AO_GetVol(0, 0, &value) == 0 &&
           value == 50 && request_count == 0);
    assert(IMP_AO_SetGain(0, 0, -4) == 0 && IMP_AO_GetGain(0, 0, &value) == 0 &&
           value == 0 && request_count == 1 && requests[0] == AMIC_SPK_SET_GAIN &&
           last_volume[0] == 1);

    /* vendor QEMU run: 10 x 20 ms frames -> 5 blocks of 40 ms held (cache on) */
    send(10, 1000, BLOCK, 0);
    usleep(20000);
    stat(20, 15, 5);
    assert(ao_writes == 0);
    memset(&big, 0, sizeof big);
    big.virAddr = (uint32_t *)(void *)pcm;
    big.len = sizeof pcm;                           /* > numPerFrm samples */
    assert(IMP_AO_SendFrame(0, 0, &big, BLOCK) == -1);
    send(1, 1000, BLOCK, 0);                        /* half a block open */
    assert(IMP_AO_FlushChnBuf(0, 0) == 0);
    stat(20, 20, 0);
    assert(ao_writes == 6 && ao_bytes == 6 * 1280);
    assert(ao_first[0] == vendor_scale(1000, 50));
    assert(count_request(AMIC_AO_SYNC_STREAM) == 1);

    /* filling again: 10 blocks (busy 10 >= free 10) start the playback */
    ao_writes = 0;
    send(20, 0, BLOCK, 0);
    for (i = 0; i < 100 && ao_writes < 10; i++)
        usleep(1000);
    assert(ao_writes == 10);
    stat(20, 20, 0);

    /* paused: the queue fills, NOBLOCK fails when full, Clear empties it */
    assert(IMP_AO_PauseChn(0, 0) == 0);
    send(40, 0, NOBLOCK, 0);
    stat(20, 0, 20);
    send(1, 0, NOBLOCK, 0);                         /* half a block */
    send(1, 0, NOBLOCK, -1);                        /* no free block */
    assert(IMP_AO_ClearChnBuf(0, 0) == 0 && count_request(AMIC_AO_CLEAR_STREAM) == 1);
    stat(20, 20, 0);
    assert(IMP_AO_ResumeChn(0, 0) == 0);

    /* cache off: blocks go out at once */
    assert(IMP_AO_CacheSwitch(0, 0, 0) == 0);
    ao_writes = 0;
    send(2, 0, BLOCK, 0);
    for (i = 0; i < 100 && ao_writes < 1; i++)
        usleep(1000);
    assert(ao_writes == 1);
    assert(IMP_AO_SetVolMute(0, 0, 1) == 0 && t32_ao.vol_live == 0.0);
    assert(IMP_AO_SetVolMute(0, 0, 0) == 0 && t32_ao.vol_live == t32_ao.vol_saved);

    assert(IMP_AO_GetAlgoOrder(0, 0, order) == 0 && order[0] == AO_MODULE_HPF &&
           order[1] == AO_MODULE_AGC && order[2] == AO_MODULE_NS);
    assert(IMP_AO_SetAlgoOrder(1, 0, order) == -1);

    assert(IMP_AO_DisableChn(0, 0) == 0 && t32_ao.nodes == NULL);
    assert(IMP_AO_Disable(0) == 0 && count_request(AMIC_AO_DISABLE_STREAM) == 1);
    assert(IMP_AO_QueryChnStat(0, 0, NULL) == -1);
}

/* #667 (beyond vendor, T32/T33 like T10-T31): NS/AGC/HPF also run on a
 * frame the AEC processed (the vendor record thread skips them) */
static int hpf_calls;
static int count_hpf(int16_t *state, int16_t *samples, int n)
{
    (void)state; (void)samples; (void)n;
    hpf_calls++;
    return 0;
}

static void test_aec_post_effects(void)
{
    int16_t buf[160] = { 0 };
    P3HpfProcess saved = p3_audio.hpf_process;
    int saved_en = p3_audio.hpf_enabled;

    p3_audio.ai_attr.bitwidth = AUDIO_BIT_WIDTH_16;
    p3_audio.ai_attr.samplerate = AUDIO_SAMPLE_RATE_16000;
    p3_audio.ai_attr.numPerFrm = 160;
    p3_audio.hpf_process = count_hpf;
    p3_audio.hpf_enabled = 1;
    hpf_calls = 0;
    t32_ai_effects(buf, 160, 1);       /* AEC frame */
    assert(hpf_calls == 1);
    t32_ai_effects(buf, 160, 0);       /* plain frame */
    assert(hpf_calls == 2);
    p3_audio.hpf_process = saved;
    p3_audio.hpf_enabled = saved_en;
}

/* #2263: effect handles freed / reconfigured by Enable/Disable while a
 * SendFrame thread runs them.  The stubs poison instead of freeing, the
 * run stubs count a poisoned or half-configured handle. */
#define FX_ALIVE 0x600dU
#define FX_DEAD 0xdeadU
typedef struct { volatile unsigned magic; } FxStub;
static FxStub fx_pool[8192];
static unsigned fx_next;
static volatile int fx_bad, fx_runs;

static void *fx_create(void)
{
    FxStub *h = &fx_pool[__atomic_fetch_add(&fx_next, 1, __ATOMIC_SEQ_CST) % 8192];

    h->magic = FX_ALIVE;
    return h;
}
static int fx_free(void *handle)
{
    ((FxStub *)handle)->magic = FX_DEAD;
    return 0;
}
static void fx_check(void *handle)
{
    FxStub *h = handle;

    if (h->magic != FX_ALIVE)
        fx_bad++;
    usleep(50);
    if (h->magic != FX_ALIVE)
        fx_bad++;
    fx_runs++;
}
static int fx_ns_config(void *handle, int rate, int mode)
{
    (void)rate; (void)mode;
    ((FxStub *)handle)->magic = 0;      /* reconfiguring: not usable */
    usleep(50);
    ((FxStub *)handle)->magic = FX_ALIVE;
    return 0;
}
static void fx_ns_process(void *handle, const float *const *in, int n, float *const *out)
{
    (void)in; (void)n; (void)out;
    fx_check(handle);
}
static int fx_agc_config(void *handle, int a, int b, int c, int d, P3WebRtcAgcConfig cfg)
{
    (void)a; (void)b; (void)c; (void)d; (void)cfg;
    return fx_ns_config(handle, 0, 0);
}
static int fx_agc_process(void *handle, const int16_t *const *in, size_t bands,
                          size_t samples, int16_t *const *out, int32_t level_in,
                          int32_t *level_out, int16_t echo, uint8_t *saturated)
{
    (void)in; (void)bands; (void)samples; (void)out; (void)level_in;
    (void)level_out; (void)echo; (void)saturated;
    fx_check(handle);
    return 0;
}
static void fx_hpf_create(int16_t *a, int16_t *b, int16_t c, int16_t d, int e, int f)
{
    (void)a; (void)b; (void)c; (void)d; (void)e; (void)f;
}
static int fx_hpf_process(int16_t *state, int16_t *samples, int n)
{
    (void)state; (void)samples; (void)n;
    return 0;
}

static volatile int fx_stop;
static void *fx_sender(void *arg)
{
    (void)arg;
    while (!fx_stop) {
        send(2, 100, BLOCK, 0);
        usleep(20);     /* without a gap the switching thread can starve on the lock for minutes (seen on GitHub) */
    }
    return NULL;
}

static void ao_open(void)
{
    IMPAudioIOAttr attr;

    memset(&attr, 0, sizeof attr);
    attr.samplerate = AUDIO_SAMPLE_RATE_16000;
    attr.bitwidth = AUDIO_BIT_WIDTH_16;
    attr.soundmode = AUDIO_SOUND_MODE_MONO;
    attr.frmNum = 20;
    attr.numPerFrm = 320;
    attr.chnCnt = 1;
    assert(IMP_AO_SetPubAttr(0, &attr) == 0 && IMP_AO_Enable(0) == 0 &&
           IMP_AO_EnableChn(0, 0) == 0);
}

static void ao_close(void)
{
    assert(IMP_AO_DisableChn(0, 0) == 0 && IMP_AO_Disable(0) == 0);
}

static void test_ao_effects_race(void)
{
    IMPAudioIOAttr attr;
    IMPAudioAgcConfig agc = { 3, 9 };
    pthread_t sender;
    int i;

    p3_audio.effects_library = (void *)&fx_pool;    /* p3_effects_load: loaded */
    p3_audio.ns_create = fx_create;
    p3_audio.ns_free = fx_free;
    p3_audio.ns_set_config = fx_ns_config;
    p3_audio.ns_process = (P3NsProcess)fx_ns_process;
    p3_audio.agc_create = fx_create;
    p3_audio.agc_free = fx_free;
    p3_audio.agc_set_config = (P3AgcSetConfig)fx_agc_config;
    p3_audio.agc_process = (P3AgcProcess)fx_agc_process;
    p3_audio.hpf_create = fx_hpf_create;
    p3_audio.hpf_process = fx_hpf_process;
    ao_open();
    assert(IMP_AO_CacheSwitch(0, 0, 0) == 0);
    attr = p3_audio.ao_attr;
    fx_bad = fx_runs = 0;
    fx_stop = 0;
    assert(pthread_create(&sender, NULL, fx_sender, NULL) == 0);
    for (i = 0; i < 3000; i++) {
        assert(IMP_AO_EnableNs(&attr, 1) == 0);
        assert(IMP_AO_EnableAgc(&attr, agc) == 0);
        assert(IMP_AO_EnableAgc(&attr, agc) == 0);  /* reconfigure a live handle */
        usleep(100);
        assert(IMP_AO_DisableNs() == 0 && IMP_AO_DisableAgc() == 0);
    }
    fx_stop = 1;
    pthread_join(sender, NULL);
    fprintf(stderr, "ao effects race: %d runs, %d bad\n", fx_runs, fx_bad);
    assert(fx_runs > 0);
    assert(fx_bad == 0);
    ao_close();
}

/* #2264: an explicit mute wins over a running soft-unmute ramp */
static void test_ao_mute_vs_ramp(void)
{
    ao_open();
    assert(IMP_AO_SetVol(0, 0, -15) == 0);          /* 5 ramp steps, 750 ms */
    assert(IMP_AO_Soft_UNMute(0, 0) == 0);
    usleep(200000);
    assert(IMP_AO_SetVolMute(0, 0, 1) == 0);
    usleep(1000000);
    if (t32_ao.vol_live != 0.0)
        fprintf(stderr, "mute vs ramp: vol_live %f\n", t32_ao.vol_live);
    assert(t32_ao.vol_live == 0.0 && t32_ao.mute == 1);
    assert(IMP_AO_SetVolMute(0, 0, 0) == 0);
    ao_close();
}

/* #2265: ClearChnBuf (and DisableChn) return while a BLOCK sender waits for
 * a free slot of a paused, full queue */
static volatile int clear_done;
static void *clear_thread(void *arg)
{
    (void)arg;
    assert(IMP_AO_ClearChnBuf(0, 0) == 0);
    clear_done = 1;
    return NULL;
}
static void *disable_thread(void *arg)
{
    (void)arg;
    assert(IMP_AO_DisableChn(0, 0) == 0);
    clear_done = 1;
    return NULL;
}
static int16_t block_pcm[320];
static volatile int block_ret;
static void *block_sender(void *arg)
{
    IMPAudioFrame f;
    int i;

    (void)arg;
    memset(&f, 0, sizeof f);
    f.bitwidth = AUDIO_BIT_WIDTH_16;
    f.soundmode = AUDIO_SOUND_MODE_MONO;
    f.virAddr = (uint32_t *)(void *)block_pcm;
    f.len = sizeof block_pcm;
    block_ret = 0;
    for (i = 0; i < 2 && block_ret == 0; i++)       /* the 2nd completes a block */
        block_ret = IMP_AO_SendFrame(0, 0, &f, BLOCK);
    return NULL;
}

static void fill_noblock(void)
{
    IMPAudioFrame f;
    int i;

    memset(&f, 0, sizeof f);
    f.bitwidth = AUDIO_BIT_WIDTH_16;
    f.soundmode = AUDIO_SOUND_MODE_MONO;
    f.virAddr = (uint32_t *)(void *)block_pcm;
    f.len = sizeof block_pcm;
    for (i = 0; i < 100 && IMP_AO_SendFrame(0, 0, &f, NOBLOCK) == 0; i++)
        ;
    /* the open block holds a half block now; the next frame needs a slot */
    if (t32_ao.fill)
        return;
    assert(IMP_AO_SendFrame(0, 0, &f, NOBLOCK) == 0);   /* half again */
}

static void test_ao_clear_vs_blocked_send(void)
{
    pthread_t sender, clearer;
    int i;

    ao_open();
    assert(IMP_AO_PauseChn(0, 0) == 0);
    fill_noblock();
    stat(20, 0, 20);
    assert(pthread_create(&sender, NULL, block_sender, NULL) == 0);
    usleep(100000);                                 /* sender waits now */
    clear_done = 0;
    assert(pthread_create(&clearer, NULL, clear_thread, NULL) == 0);
    for (i = 0; i < 100 && !clear_done; i++)
        usleep(10000);
    if (!clear_done) {
        fprintf(stderr, "ClearChnBuf blocked behind a waiting BLOCK sender\n");
        IMP_AO_ResumeChn(0, 0);                     /* unstick, then fail */
        pthread_join(clearer, NULL);
        pthread_join(sender, NULL);
        assert(0);
    }
    pthread_join(clearer, NULL);
    pthread_join(sender, NULL);
    assert(block_ret == 0);
    /* paused and full again: DisableChn must not wait for the sender */
    fill_noblock();
    stat(20, 0, 20);
    assert(pthread_create(&sender, NULL, block_sender, NULL) == 0);
    usleep(100000);
    clear_done = 0;
    assert(pthread_create(&clearer, NULL, disable_thread, NULL) == 0);
    for (i = 0; i < 300 && !clear_done; i++)        /* DisableChn: 2 s bound */
        usleep(10000);
    if (!clear_done) {
        fprintf(stderr, "DisableChn blocked behind a waiting BLOCK sender\n");
        IMP_AO_ResumeChn(0, 0);
        pthread_join(clearer, NULL);
        pthread_join(sender, NULL);
        assert(0);
    }
    pthread_join(clearer, NULL);
    pthread_join(sender, NULL);
    assert(block_ret == -1);
    assert(IMP_AO_Disable(0) == 0);
}

/* #2404 (A-37): the AI DRC/EQ handle and its buffers are switched by the
 * application while the GetFrame caller runs them (t32_ai_effects) */
static volatile int drc_stop;
static int drc_process(void *handle, float **in, float **out)
{
    (void)in; (void)out;
    fx_check(handle);
    return 0;
}
static void *drc_runner(void *arg)
{
    static int16_t pcm[160];

    (void)arg;
    while (!drc_stop) {
        t32_ai_effects(pcm, 160, 0);
        usleep(20);     /* as in fx_sender */
    }
    return NULL;
}

static void test_ai_drc_race(void)
{
    IMPAudioIOAttr saved = p3_audio.ai_attr;
    pthread_t runner;
    int i;

    p3_audio.ai_attr.samplerate = AUDIO_SAMPLE_RATE_16000;
    p3_audio.ai_attr.bitwidth = AUDIO_BIT_WIDTH_16;
    p3_audio.ai_attr.numPerFrm = 160;
    fx_bad = fx_runs = 0;
    drc_stop = 0;
    assert(pthread_create(&runner, NULL, drc_runner, NULL) == 0);
    for (i = 0; i < 500; i++) {
        pthread_mutex_lock(&p3_fx_lock);    /* as a locked EnableDrcAndEq */
        t32_ai.drc.handle = fx_create();
        t32_ai.drc.in = calloc(160, sizeof(float));
        t32_ai.drc.out = calloc(160, sizeof(float));
        t32_ai.drc.frame = 160;
        t32_ai.drc.process = drc_process;
        t32_ai.drc.release = fx_free;
        t32_ai.drc.enabled = 1;
        pthread_mutex_unlock(&p3_fx_lock);
        usleep(200);
        assert(IMP_AI_DisableDrcAndEq() == 0);
    }
    drc_stop = 1;
    pthread_join(runner, NULL);
    fprintf(stderr, "ai drc race: %d runs, %d bad\n", fx_runs, fx_bad);
    assert(fx_runs > 0);
    assert(fx_bad == 0);
    p3_audio.ai_attr = saved;
}

/* #2404 (A-38): IMP_AO_Disable with a BLOCK sender waiting for a slot: the
 * queue is freed only after the sender let go of send_lock */
static volatile int disable_sender_done;
static void *disable_sender(void *arg)
{
    block_sender(arg);
    disable_sender_done = 1;
    return NULL;
}

/* #2407: waits are event based with a 60 s stall deadline, no fixed sleep
 * (the old "usleep, then sender done?" raced with the sender thread's
 * return under host load) */
#define T32_STALL_NS (60LL * 1000 * 1000 * 1000)
static long long t32_now_ns(void)
{
    struct timespec ts;

    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (long long)ts.tv_sec * 1000000000LL + ts.tv_nsec;
}
#define WAIT_UNTIL(cond) do { long long t0_ = t32_now_ns(); \
    while (!(cond)) { if (t32_now_ns() - t0_ > T32_STALL_NS) { \
        fprintf(stderr, "FAIL %s:%d: no progress in 60 s: %s\n", __FILE__, \
                __LINE__, #cond); _exit(3); } usleep(1000); } } while (0)

/* the sender holds send_lock while it waits for a slot (t32_ao_queue_block) */
static int send_lock_held(void)
{
    if (pthread_mutex_trylock(&t32_ao.send_lock) != 0)
        return 1;
    pthread_mutex_unlock(&t32_ao.send_lock);
    return 0;
}

static void test_ao_disable_vs_blocked_send(void)
{
    pthread_t sender;

    ao_open();
    assert(IMP_AO_PauseChn(0, 0) == 0);
    fill_noblock();
    disable_sender_done = 0;
    assert(pthread_create(&sender, NULL, disable_sender, NULL) == 0);
    /* paused + full: the first send needs a slot and waits with send_lock */
    WAIT_UNTIL(send_lock_held());
    assert(!disable_sender_done);
    assert(IMP_AO_Disable(0) == 0);
    /* old: Disable freed the queue with the sender still inside SendFrame
     * (still holding send_lock, waiting up to 5 s for a slot) */
    assert(!send_lock_held());
    WAIT_UNTIL(disable_sender_done);
    pthread_join(sender, NULL);
    assert(block_ret == -1);
}

/* #2403 (A-36): SetPubAttr with a larger numPerFrm on an enabled channel
 * keeps the EnableChn block (node_bytes); a frame of the new size used to be
 * copied past open_block (fill 2560 > node_bytes 1280, heap corruption) */
static void test_ao_setpub_grow(void)
{
    static int16_t pcm[1920];
    IMPAudioIOAttr attr;
    IMPAudioFrame f;

    memset(&attr, 0, sizeof attr);
    attr.samplerate = AUDIO_SAMPLE_RATE_16000;
    attr.bitwidth = AUDIO_BIT_WIDTH_16;
    attr.soundmode = AUDIO_SOUND_MODE_MONO;
    attr.frmNum = 20;
    attr.numPerFrm = 640;
    attr.chnCnt = 1;
    assert(IMP_AO_SetPubAttr(0, &attr) == 0);
    assert(IMP_AO_Enable(0) == 0 && IMP_AO_EnableChn(0, 0) == 0);
    assert(t32_ao.node_bytes == 1280);
    attr.numPerFrm = 1920;
    assert(IMP_AO_SetPubAttr(0, &attr) == 0);   /* vendor: no enabled check */
    memset(&f, 0, sizeof f);
    f.virAddr = (uint32_t *)(void *)pcm;
    f.len = 3840;
    assert(IMP_AO_SendFrame(0, 0, &f, BLOCK) == 0);
    assert(t32_ao.fill <= t32_ao.node_bytes);
    assert(t32_ao.fill == 0);                   /* three whole blocks queued */
    f.len = 3000;                               /* 2 blocks + 440 bytes open */
    assert(IMP_AO_SendFrame(0, 0, &f, BLOCK) == 0 && t32_ao.fill == 440);
    assert(IMP_AO_DisableChn(0, 0) == 0 && IMP_AO_Disable(0) == 0);
}

/* #2246: with the proprietary libaudioProcess the filter reads its
 * coefficients through the pointer at byte 12 of the state */
static int16_t *hpf_y, *hpf_x;
static void fake_hpf_create(int16_t *y, int16_t *x, int16_t a, int16_t b, int ylen, int xlen)
{
    assert(a == 0 && b == 0 && ylen == 2 && xlen == 4);
    hpf_y = y;
    hpf_x = x;
    memset(y, 0, 4);
    memset(x, 0, 8);
}

static const int16_t *hpf_ba(const int16_t *state)
{
    const int16_t *ba;

    memcpy(&ba, (const unsigned char *)state + 12, sizeof(ba));
    return ba;
}

static void test_hpf_stock_library(void)
{
    static const int16_t k16[5] = { 3665, -7330, 3665, 7285, -3280 };
    IMPAudioIOAttr attr;
    void *library = p3_audio.effects_library;
    P3HpfCreate create = p3_audio.hpf_create;
    int neo = p3_audio.effects_neo;
    int ao = p3_audio.ao_enabled, ao_on = t32_ao.hpf_enabled, ai_on = p3_audio.hpf_enabled;
    int co = t32_ao.hpf_cutoff;

    memset(&attr, 0, sizeof(attr));
    attr.samplerate = 16000;
    attr.bitwidth = AUDIO_BIT_WIDTH_16;
    attr.numPerFrm = 320;
    attr.chnCnt = 1;
    p3_audio.effects_library = &p3_audio;
    p3_audio.effects_neo = 0;
    p3_audio.hpf_create = fake_hpf_create;
    p3_audio.hpf_cutoff = 0;
    assert(IMP_AI_EnableHpf(&attr) == 0);
    assert(hpf_y == p3_audio.hpf_state + 4 && hpf_x == p3_audio.hpf_state);
    assert(hpf_ba(p3_audio.hpf_state) && !memcmp(hpf_ba(p3_audio.hpf_state), k16, sizeof(k16)));
    p3_audio.ao_enabled = 1;
    assert(IMP_AO_SetHpfCoFrequency(0) == 0 && IMP_AO_EnableHpf(&attr) == 0);
    assert(hpf_y == t32_ao.hpf_state + 4 && hpf_x == t32_ao.hpf_state);
    assert(hpf_ba(t32_ao.hpf_state) && !memcmp(hpf_ba(t32_ao.hpf_state), k16, sizeof(k16)));
    /* the cut-off designs its own coefficients */
    assert(IMP_AO_SetHpfCoFrequency(300) == 0 && IMP_AO_EnableHpf(&attr) == 0);
    assert(hpf_ba(t32_ao.hpf_state)[1] == -2 * hpf_ba(t32_ao.hpf_state)[0] &&
           hpf_ba(t32_ao.hpf_state)[0] != k16[0]);
    t32_ao.hpf_cutoff = co;
    t32_ao.hpf_enabled = ao_on;
    p3_audio.hpf_enabled = ai_on;
    p3_audio.ao_enabled = ao;
    p3_audio.hpf_create = create;
    p3_audio.effects_neo = neo;
    p3_audio.effects_library = library;
}

int main(void)
{
    /* the 20 vendor 2.0.0 extras exist (DMIC ones in openimp_t31_dmic.c) */
    void *extras[] = {
        (void *)IMP_AI_SetAlgoOrder, (void *)IMP_AI_GetAlgoOrder,
        (void *)IMP_AO_SetAlgoOrder, (void *)IMP_AO_GetAlgoOrder,
        (void *)IMP_AI_EnableLpf, (void *)IMP_AI_DisableLpf,
        (void *)IMP_AI_SetLpfCoFrequency, (void *)IMP_AI_EnableDrcAndEq,
        (void *)IMP_AI_DisableDrcAndEq, (void *)IMP_AO_EnableDrcAndEq,
        (void *)IMP_AO_DisableDrcAndEq, (void *)IMP_AO_EnableNs,
        (void *)IMP_AO_DisableNs,
    };
    unsigned i;

    for (i = 0; i < sizeof extras / sizeof extras[0]; i++)
        assert(extras[i]);
    test_volume_curve();
    test_hpf_stock_library();
    test_ai();
    test_ao();
    test_aec_post_effects();
    test_ao_clear_vs_blocked_send();
    test_ao_mute_vs_ramp();
    test_ao_effects_race();
    test_ao_setpub_grow();
    test_ai_drc_race();
    test_ao_disable_vs_blocked_send();
    printf("t32 audio2x: ok (HPF after AEC #667, volume curve, AI vol/gain/mute/order, AO queue 20/15/5, "
           "flush 6 blocks, cache, pause/clear, clear vs blocked send #2265, mute vs ramp #2264, "
           "effects vs SendFrame #2263)\n");
    return 0;
}
