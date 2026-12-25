/* AEC and AEC reference frames for every P3 SoC (T32/T33 #712, T40/T41
 * #1930).  Included at the end of src/t40/openimp_p3_audio.c (shares its
 * static state).
 *
 * Vendor T40 1.3.1 (SDK libimp.a ai.c.o) does the same as T33 2.0.2.1:
 * IMP_AI_EnableAec 0x4b14 checks device < 2 (0x4ba8), device and channel
 * enabled, returns without enabling while reference frames are on (log
 * line 2370), loads libaudioProcess (init_audioProcess_library 0x4d78,
 * get_fun_address audio_process_aec_create/_process/_free), creates the AEC
 * with the AI rate and pathbuff ("/etc/webrtc_profile.ini"), then
 * _ai_ref_enable.  _ai_record_thread 0x6484 runs fun_ai_aec_process
 * (.bss+0x4c, call 0x6860) as (handle chn+0x148, {ref, mic, mic, size /
 * channels}) when chn+0x150 (AEC on) and the reference are set.  The SDK
 * OSS3 driver (audio_dsp.c GET_STREAM) copies the playback reference only
 * when the caller passes stream.aec; before #1930 OpenIMP T40/T41 only
 * sent AMIC_ENABLE_AEC and never passed it nor ran a canceller, so the AEC
 * had no effect (light box: ERLE 0 dB vs vendor 80 / 42 dB).  T41 1.2.5
 * uses the same flow. */

static int p3_ai_ref_args(int device, int channel)
{
    return device >= 0 && device < 2 && channel == 0;
}

static void *p3_effect_symbol(const char *name)
{
    if (p3_effects_load() != 0)
        return NULL;
    return dlsym(p3_audio.effects_library, name);
}

/* ---- AEC and reference frames (#712) ------------------------------------
 *
 * Vendor T33 2.0.2.1 (Ghidra t33lib): IMP_AI_EnableAec 0x164130,
 * IMP_AI_DisableAec 0x16470c, IMP_AI_EnableAecRefFrame 0x162d9c,
 * IMP_AI_DisableAecRefFrame 0x1631e4, IMP_AI_GetFrameAndRef 0x161efc,
 * _ai_ref_enable 0x15c25c, __ai_dev_read 0x15a4d0, record thread 0x15b300.
 * - _ai_ref_enable: AMIC_ENABLE_AEC (pointer to an int 0) and a reference
 *   ring of depth frames; while reference frames (+0x160) or the AEC (+0x170)
 *   are on, every AMIC_AI_GET_STREAM carries the ring slot as aec pointer
 *   (size bytes / channels) and the driver fills it with the playback
 *   reference.  _ai_ref_disable: AMIC_DISABLE_AEC (pointer to 0).
 * - EnableAec: device and channel enabled, 16-bit only, returns 0 without
 *   doing anything while reference frames are on (log 0xda2); libaudioProcess
 *   audio_process_aec_create(rate, "/etc/webrtc_profile.ini" or the path of
 *   IMP_AI_Set_WebrtcProfileIni_Path), then _ai_ref_enable.  The record
 *   thread runs audio_process_aec_process(h, {ref, mic, out, bytes per
 *   channel}) on frames with a reference and skips NS/AGC/HPF for them.
 * - EnableAecRefFrame: -1 while the AEC is on (0xc8f "AEC and Ref can not
 *   enable both"), else _ai_ref_enable and +0x160 = 1.
 * - GetFrameAndRef: the frame plus the reference of the same slot, same
 *   attributes and length.
 * Differences: OpenIMP runs the AEC when the frame is handed out, not in
 * the record thread (same data and order); without a reference (neither on)
 * the reference comes back zeroed (the vendor returns a pointer into a NULL
 * ring); IMP_AI_Disable releases the AEC state. */

/* vendor T40 1.3.1 ai.c.o: per-channel AEC mutex (chn+392, _ai_aec_lock
 * 0x0 / _ai_aec_unlock 0x10) around fun_ai_aec_process in _ai_record_thread
 * (0x6828..0x68b8), the aec_on clear in IMP_AI_DisableAec (0x51d0..0x51dc)
 * and the create in IMP_AI_EnableAec (0x4e2c..0x4e90).  Here it covers the
 * process call and the whole Enable/Disable (#2223); order: p3_aec_lock,
 * then p3_cap_lock. */
static pthread_mutex_t p3_aec_lock = PTHREAD_MUTEX_INITIALIZER;

typedef struct {
    void *ref;
    void *mic;
    void *out;
    int len;
} P3AecFrame;

static int p3_ai_enabled_chn(int device, int channel)
{
    return p3_ai_ref_args(device, channel) && p3_audio.ai_enabled &&
           p3_audio.ai_channel_enabled;
}

/* _ai_ref_enable: driver reference on, ring of depth reference frames;
 * caller holds p3_aec_lock */
static int p3_ai_ref_enable(void)
{
    int offset = 0;
    int zero = 0;
    int first = !p3_audio.ref_on && !p3_audio.aec_on;
    unsigned char *ring;

    if (ioctl(p3_audio.fd, AMIC_ENABLE_AEC, &offset) != 0) {
        IMP_LOG_LIMITED(LOG_ERR, "AI", "ai err: AMIC_AI_ENABLE_AEC");
        return -1;
    }
    p3_audio.aec_sample_offset = offset;
    pthread_mutex_lock(&p3_cap_lock);
    if (!p3_audio.cap_ref && p3_audio.cap_frame_bytes && p3_audio.cap_depth) {
        ring = calloc(p3_audio.cap_depth, p3_audio.cap_frame_bytes);
        if (ring) {
            memset(p3_audio.cap_ref_valid, 0, sizeof(p3_audio.cap_ref_valid));
            p3_audio.cap_ref = ring;
        }
    }
    ring = p3_audio.cap_ref;
    pthread_mutex_unlock(&p3_cap_lock);
    if (ring)
        return 0;
    /* no ring: do not leave the driver copying the reference (#2224) */
    if (first && ioctl(p3_audio.fd, AMIC_DISABLE_AEC, &zero) != 0)
        IMP_LOG_LIMITED(LOG_ERR, "AI", "err: __ai_dev_disable_aec");
    return -1;
}

/* _ai_ref_disable + the ring release of the Disable* callers; the record
 * thread drops the reference pointer under p3_cap_lock */
static int p3_ai_ref_disable(void)
{
    int zero = 0;
    int result = 0;

    if (p3_audio.fd >= 0 && ioctl(p3_audio.fd, AMIC_DISABLE_AEC, &zero) != 0) {
        IMP_LOG_LIMITED(LOG_ERR, "AI", "err: __ai_dev_disable_aec");
        result = -1;
    }
    pthread_mutex_lock(&p3_cap_lock);
    p3_audio.ref_on = 0;
    if (!p3_audio.aec_on) {
        free(p3_audio.cap_ref);
        p3_audio.cap_ref = NULL;
        memset(p3_audio.cap_ref_valid, 0, sizeof(p3_audio.cap_ref_valid));
    }
    pthread_mutex_unlock(&p3_cap_lock);
    return result;
}

static void p3_ai_aec_release(void)
{
    void *handle;

    pthread_mutex_lock(&p3_aec_lock);
    pthread_mutex_lock(&p3_cap_lock);
    handle = p3_audio.aec;
    p3_audio.aec = NULL;
    p3_audio.aec_on = 0;
    p3_audio.ref_on = 0;
    free(p3_audio.cap_ref);
    p3_audio.cap_ref = NULL;
    memset(p3_audio.cap_ref_valid, 0, sizeof(p3_audio.cap_ref_valid));
    pthread_mutex_unlock(&p3_cap_lock);
    if (handle && p3_audio.aec_free)
        (void)p3_audio.aec_free(handle);
    pthread_mutex_unlock(&p3_aec_lock);
}

/* the AEC on the handed-out frame; 1 when it ran (vendor: then no NS/AGC/HPF) */
static int p3_ai_aec_run(size_t bytes)
{
    P3AecFrame frame;
    int16_t *mic = (int16_t *)(void *)p3_audio.frame_buffer;
    int16_t *ref = (int16_t *)(void *)p3_audio.ref_buffer;
    int stereo = p3_audio.ai_attr.soundmode == AUDIO_SOUND_MODE_STEREO;
    size_t samples = bytes / sizeof(int16_t) / (stereo ? 2U : 1U);
    size_t i;
    int result;
    int16_t *lane = NULL;
    unsigned int pick = (unsigned int)p3_audio.ai_channel.aecChn & 1U;

    if (!p3_audio.ref_valid)
        return 0;
    pthread_mutex_lock(&p3_aec_lock);
    if (!p3_audio.aec_on || !p3_audio.aec || !p3_audio.aec_process) {
        pthread_mutex_unlock(&p3_aec_lock);
        return 0;
    }
    if (stereo) {
        /* vendor: the aecChn lane goes through the AEC and back */
        lane = malloc(samples * sizeof(int16_t));
        if (!lane) {
            pthread_mutex_unlock(&p3_aec_lock);
            return 0;
        }
        for (i = 0; i < samples; i++)
            lane[i] = mic[2 * i + pick];
    }
    frame.ref = ref;
    frame.mic = stereo ? lane : mic;
    frame.out = frame.mic;
    frame.len = (int)(bytes / (stereo ? 2U : 1U));
    result = p3_audio.aec_process(p3_audio.aec, &frame);
    if (result != 0)
        IMP_LOG_LIMITED(LOG_ERR, "AI", "ai aec process error.");
    if (stereo) {
        for (i = 0; i < samples; i++)
            mic[2 * i + pick] = lane[i];
        free(lane);
    }
    pthread_mutex_unlock(&p3_aec_lock);
    return 1;
}

static int p3_ai_aec_enable_locked(void);

int IMP_AI_EnableAec(int ai_device, int ai_channel, int ao_device, int ao_channel)
{
    int result;

    (void)ao_device;
    (void)ao_channel;
    if (!p3_ai_enabled_chn(ai_device, ai_channel))
        return -1;
    if (p3_audio.ai_attr.bitwidth != AUDIO_BIT_WIDTH_16) {
        IMP_LOG_LIMITED(LOG_ERR, "AI", "Aec not support bitwidth(%d) > 16.",
                        (int)p3_audio.ai_attr.bitwidth);
        return -1;
    }
    pthread_mutex_lock(&p3_aec_lock);
    result = p3_ai_aec_enable_locked();
    pthread_mutex_unlock(&p3_aec_lock);
    return result;
}

static int p3_ai_aec_enable_locked(void)
{
    void *handle;

    if (p3_audio.ref_on || p3_audio.aec_on)
        return 0;               /* vendor 0xda2: logged, nothing enabled */
    p3_audio.aec_create = (void *(*)(int, const char *))p3_effect_symbol(
        "audio_process_aec_create");
    p3_audio.aec_process =
        (int (*)(void *, void *))p3_effect_symbol("audio_process_aec_process");
    p3_audio.aec_free =
        (int (*)(void *))p3_effect_symbol("audio_process_aec_free");
    if (!p3_audio.aec_create || !p3_audio.aec_process || !p3_audio.aec_free) {
        IMP_LOG_LIMITED(LOG_ERR, "AI", "init audioProcess library failed");
        return -1;
    }
    handle = p3_audio.aec_create(p3_audio.ai_attr.samplerate,
                                 p3_audio.aec_profile[0]
                                     ? p3_audio.aec_profile
                                     : "/etc/webrtc_profile.ini");
    if (!handle) {
        IMP_LOG_LIMITED(LOG_ERR, "AI", "audio_process_aec_create failed");
        return -1;
    }
    if (p3_ai_ref_enable() != 0) {
        (void)p3_audio.aec_free(handle);
        return -1;
    }
    pthread_mutex_lock(&p3_cap_lock);
    p3_audio.aec = handle;
    p3_audio.aec_on = 1;
    pthread_mutex_unlock(&p3_cap_lock);
    return 0;
}

int IMP_AI_DisableAec(int ai_device, int ai_channel)
{
    void *handle;
    int result;

    if (!p3_ai_enabled_chn(ai_device, ai_channel))
        return -1;
    pthread_mutex_lock(&p3_aec_lock);
    if (!p3_audio.aec_on) {
        pthread_mutex_unlock(&p3_aec_lock);
        return 0;
    }
    pthread_mutex_lock(&p3_cap_lock);
    handle = p3_audio.aec;
    p3_audio.aec = NULL;
    p3_audio.aec_on = 0;
    pthread_mutex_unlock(&p3_cap_lock);
    /* no GetFrame can hold the handle now: p3_ai_aec_run reads it under
     * p3_aec_lock (#2223) */
    if (handle && p3_audio.aec_free(handle) != 0)
        result = -1;
    else
        result = p3_ai_ref_disable();
    pthread_mutex_unlock(&p3_aec_lock);
    return result;
}

int IMP_AI_EnableAecRefFrame(int ai_device, int ai_channel, int ao_device,
                             int ao_channel)
{
    (void)ao_device;
    (void)ao_channel;
    if (!p3_ai_enabled_chn(ai_device, ai_channel))
        return -1;
    pthread_mutex_lock(&p3_aec_lock);
    if (p3_audio.aec_on) {
        pthread_mutex_unlock(&p3_aec_lock);
        IMP_LOG_LIMITED(LOG_ERR, "AI",
                        "Internal AEC has enabled. AEC and Ref can not enable both.");
        return -1;
    }
    if (p3_ai_ref_enable() != 0) {
        pthread_mutex_unlock(&p3_aec_lock);
        return -1;
    }
    pthread_mutex_lock(&p3_cap_lock);
    p3_audio.ref_on = 1;
    pthread_mutex_unlock(&p3_cap_lock);
    pthread_mutex_unlock(&p3_aec_lock);
    return 0;
}

int IMP_AI_DisableAecRefFrame(int ai_device, int ai_channel, int ao_device,
                              int ao_channel)
{
    int result = 0;

    (void)ao_device;
    (void)ao_channel;
    if (!p3_ai_enabled_chn(ai_device, ai_channel))
        return -1;
    pthread_mutex_lock(&p3_aec_lock);
    if (p3_audio.ref_on)
        result = p3_ai_ref_disable();
    pthread_mutex_unlock(&p3_aec_lock);
    return result;
}

int IMP_AI_GetFrameAndRef(int device, int channel, IMPAudioFrame *frame,
                          IMPAudioFrame *reference, IMPBlock block)
{
    int result;

    if (!p3_ai_ref_args(device, channel) || !frame || !reference)
        return -1;
    result = p3_ai_get_frame(channel, frame, NULL, block);
    if (result != 0)
        return result;
    if (p3_audio.ref_valid) {
        *reference = *frame;
        reference->virAddr = (uint32_t *)(void *)p3_audio.ref_buffer;
    } else if (p3_audio.cap_ref && p3_audio.ref_buffer &&
               p3_audio.ref_capacity >= (size_t)frame->len) {
        /* reference ring on, but this frame was recorded before
         * EnableAecRefFrame: the vendor still hands out the ring slot with
         * the frame's length (T33 2.0.2.1 GetFrameAndRef 0x161efc: ref
         * virAddr = ring + index * size, len = chn +0x268), so give a zeroed
         * reference of the same length (#931 A11) */
        memset(p3_audio.ref_buffer, 0, (size_t)frame->len);
        *reference = *frame;
        reference->virAddr = (uint32_t *)(void *)p3_audio.ref_buffer;
    } else {
        memset(reference, 0, sizeof(*reference));
    }
    return 0;
}
