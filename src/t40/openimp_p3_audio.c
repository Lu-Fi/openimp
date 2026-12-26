/* P3 T40 audio lifecycle over the open OSS3 /dev/dsp ABI.
 *
 * Ingenic's libaudioProcess is intentionally not copied into this tree.  The
 * effects entry points are resolved from the installed libaudioProcess-neo at
 * runtime, matching the OEM libimp contract while keeping this library's
 * hardware and DSP responsibilities separate.
 */

#include <dlfcn.h>
#include "../core/thread_name.h"
#include <errno.h>
#include <fcntl.h>
#include <pthread.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <time.h>
#include <unistd.h>

#include <time.h>
#include <imp/imp_audio.h>
#include "../imp_log_int.h"
#include "../audio/openimp_ao_cache.h"
#include "../audio/openimp_ao_hold.h"
#include "../openimp_mono_cond.h"

#define P3_SIOR(number, type) _IOC(_IOC_READ, 'P', (number), sizeof(type))

typedef struct {
    uint32_t rate;
    uint16_t format;
    uint16_t channel;
} P3AudioParameter;

typedef struct {
    void *data;
    uint32_t size;
    void *aec;
    uint32_t aec_size;
#if defined(PLATFORM_T41) || defined(PLATFORM_T32)
    /* T41 OSS3 appends a pointer to its 32-bit kernel timeval. */
    struct {
        int32_t seconds;
        int32_t microseconds;
    } *timestamp;
#endif
} P3AudioInputStream;

typedef struct {
    void *data;
    uint32_t size;
} P3AudioOutputStream;

typedef struct {
    uint32_t channel;
    uint32_t gain[2];
} P3AudioVolume;

typedef struct {
    uint32_t channel;
    uint32_t mute;
} P3AudioMute;

typedef struct {
    int16_t target_level_dbfs;
    int16_t compression_gain_db;
    uint8_t limiter_enable;
} P3WebRtcAgcConfig;

#define AMIC_AI_SET_PARAM P3_SIOR(113, P3AudioParameter)
#define AMIC_AI_GET_PARAM P3_SIOR(112, P3AudioParameter)
#define AMIC_AO_SET_PARAM P3_SIOR(111, P3AudioParameter)
#define AMIC_AO_GET_PARAM P3_SIOR(110, P3AudioParameter)
#define AMIC_AO_SYNC_STREAM P3_SIOR(101, int)
#define AMIC_AO_CLEAR_STREAM P3_SIOR(100, int)
#define AMIC_AO_SET_STREAM P3_SIOR(99, P3AudioOutputStream)
#define AMIC_AI_GET_STREAM P3_SIOR(98, P3AudioInputStream)
#define AMIC_AI_DISABLE_STREAM P3_SIOR(97, int)
#define AMIC_AI_ENABLE_STREAM P3_SIOR(96, int)
#define AMIC_AO_DISABLE_STREAM P3_SIOR(95, int)
#define AMIC_AO_ENABLE_STREAM P3_SIOR(94, int)
#define AMIC_ENABLE_AEC P3_SIOR(93, int)
#define AMIC_DISABLE_AEC P3_SIOR(92, int)
#define AMIC_AI_SET_VOLUME P3_SIOR(91, P3AudioVolume)
#define AMIC_AI_SET_GAIN P3_SIOR(90, P3AudioVolume)
#define AMIC_SPK_SET_VOLUME P3_SIOR(89, P3AudioVolume)
#define AMIC_SPK_SET_GAIN P3_SIOR(88, P3AudioVolume)
#define AMIC_AI_GET_VOLUME P3_SIOR(86, P3AudioVolume)
#define AMIC_AI_GET_GAIN P3_SIOR(85, P3AudioVolume)
#define AMIC_SPK_GET_VOLUME P3_SIOR(84, P3AudioVolume)
#define AMIC_SPK_GET_GAIN P3_SIOR(83, P3AudioVolume)
#if defined(PLATFORM_T32)
/* T32 2.x OSS3 (vendor 2.0.0 audio_dsp.h): the mute requests carry an int;
 * unused here (software mute, as the vendor library) */
#define AMIC_AI_SET_MUTE P3_SIOR(78, int)
#define AMIC_SPK_SET_MUTE P3_SIOR(77, int)
#else
#define AMIC_AI_SET_MUTE P3_SIOR(78, P3AudioMute)
#define AMIC_SPK_SET_MUTE P3_SIOR(77, P3AudioMute)
#endif

#if defined(PLATFORM_T41) || defined(PLATFORM_T32)
_Static_assert(sizeof(P3AudioInputStream) == 20,
               "T41 audio input stream ABI mismatch");
_Static_assert(AMIC_AI_GET_STREAM == 0x40145062UL,
               "T41 AMIC_AI_GET_STREAM ioctl mismatch");
#if defined(PLATFORM_T32)
/* T32 2.x OSS3 = the T41 numbers (vendor 2.0.0 audio_dsp.h, PRJ007, kernel 4.4) */
_Static_assert(AMIC_AI_SET_PARAM == 0x40085071UL && AMIC_AO_SET_STREAM == 0x40085063UL &&
               AMIC_AI_SET_GAIN == 0x400c505aUL && AMIC_AI_SET_MUTE == 0x4004504eUL,
               "T32 /dev/dsp ioctl mismatch");
#endif
#else
_Static_assert(sizeof(P3AudioInputStream) == 16,
               "T40 audio input stream ABI mismatch");
_Static_assert(AMIC_AI_GET_STREAM == 0x40105062UL,
               "T40 AMIC_AI_GET_STREAM ioctl mismatch");
#endif

/* vendor T40 1.3.1 / T41 1.2.5 / T32 2.x imp_audio.h: {usrFrmDepth, aecChn, Rev} */
_Static_assert(sizeof(IMPAudioIChnParam) == 12, "IMPAudioIChnParam ABI mismatch");

typedef void (*P3HpfCreate)(int16_t *, int16_t *, int16_t, int16_t, int, int);
typedef int (*P3HpfProcess)(int16_t *, int16_t *, int);
typedef void (*P3HpfFree)(void);
typedef void *(*P3NsCreate)(void);
typedef int (*P3NsSetConfig)(void *, int, int);
typedef void (*P3NsProcess)(void *, const float *const *, int,
                            float *const *);
typedef int (*P3NsFree)(void *);
typedef void *(*P3AgcCreate)(void);
typedef int (*P3AgcSetConfig)(void *, int, int, int, int,
                              P3WebRtcAgcConfig);
typedef int (*P3AgcProcess)(void *, const int16_t *const *, size_t, size_t,
                            int16_t *const *, int32_t, int32_t *, int16_t,
                            uint8_t *);
typedef int (*P3AgcFree)(void *);

/* The OSS3 driver only offers a blocking GET_STREAM (one frame per ioctl,
 * ~numPerFrm/rate seconds).  Like the vendor _ai_record_thread (libimp T40
 * 1.3.1 / T41 1.2.5 / T32 2.x: thread created by IMP_AI_Enable, reading from
 * IMP_AI_EnableChn on into an audio_buf ring usrFrmDepth deep) a capture
 * thread started by IMP_AI_EnableChn reads the driver all the time into a
 * bounded FIFO of whole frames; the oldest frame is dropped when the consumer
 * falls behind, GetFrame(NOBLOCK) returns -1 on an empty FIFO, BLOCK waits.
 * Starting it only at the first GetFrame left the driver backlog collected
 * since IMP_AI_Enable to be delivered as live audio (#409).  The start in
 * p3_ai_get_frame() remains as a fallback (capture not running). */
#define P3_CAPTURE_FRAMES 16    /* fallback depth when usrFrmDepth is unset */
#define P3_CAPTURE_RETRY_US 10000
#define P3_CAPTURE_SLOTS 64
#define P3_CAPTURE_DEPTH p3_audio.cap_depth

static struct {
    int fd;
    int ai_enabled;
    int ai_channel_enabled;
    int ao_enabled;
    int ao_channel_enabled;
    int ao_paused;
    IMPAudioIOAttr ai_attr;
    IMPAudioIOAttr ao_attr;
    IMPAudioIChnParam ai_channel;
    int ai_volume;
    int ai_gain;
    int ai_dgain;       /* IMP_AI_SetDigitalGain (raw 0..255) */
    int ao_dgain;       /* IMP_AO_SetDigitalGain (raw 0..255) */
    int ao_volume;
    int ao_gain;
    double ai_vgain;    /* T40: software volume factor of IMP_AI_SetVol */
    double ao_vgain;    /* T40: software volume factor of IMP_AO_SetVol */
    unsigned char *ao_scaled;       /* T40: AO frame after the software volume */
    size_t ao_scaled_size;
    int ai_mute;        /* software mute, like the vendor T41 libimp (no driver ioctl) */
    int ao_mute;
    pthread_mutex_t ao_mute_lock;   /* guards ao_silence and the cache in the mute path */
    unsigned char *ao_silence;
    size_t ao_silence_size;
    openimp_ao_cache ao_cache;
    unsigned char *frame_buffer;
    size_t frame_capacity;
    int frame_outstanding;
    int sequence;
    char aec_profile[128];
    int aec_sample_offset;      /* written back by AMIC_ENABLE_AEC (#681) */
    void *effects_library;
    P3HpfCreate hpf_create;
    P3HpfProcess hpf_process;
    P3HpfFree hpf_free;
    int16_t hpf_state[16];
    int hpf_enabled;
    int hpf_cutoff;                 /* IMP_AI_SetHpfCoFrequency, 0 = default */
    int16_t hpf_coefficients[5];    /* vendor AiCoefficients (state +12) */
    int effects_neo;                /* libaudioProcess-neo (has drc_create) */
    P3NsCreate ns_create;
    P3NsSetConfig ns_set_config;
    P3NsProcess ns_process;
    P3NsFree ns_free;
    void *ns;
    int ns_enabled;
    P3AgcCreate agc_create;
    P3AgcSetConfig agc_set_config;
    P3AgcProcess agc_process;
    P3AgcFree agc_free;
    void *agc;
    int agc_enabled;
    int agc_mode;                   /* webrtc_profile.ini set_mode (2 default) */
    /* AO effects: own state as the vendor ao.c.o (handle_ao_hpf,
     * handle_ao_agc, ao_agc_mode, aoDev +0x118 cut-off, +0x11c AGC on,
     * +0x120 HPF on), applied in IMP_AO_SendFrame; guarded by ao_mute_lock */
    int16_t ao_hpf_state[16];
    int ao_hpf_enabled;
    int ao_hpf_cutoff;              /* IMP_AO_SetHpfCoFrequency, 0 = default */
    int16_t ao_hpf_coefficients[5]; /* vendor AoCoefficients (state +12) */
    void *ao_agc;
    int ao_agc_enabled;
    int ao_agc_mode;                /* AGC_AO set_mode (0 = unset -> 2) */
    int ao_agc_rate;
    int ao_agc_block;               /* vendor agc_sample_o: 80 or 160 */
    unsigned char *raw_buffer;      /* IMP_AI_GetFrameAndRaw: before effects */
    size_t raw_capacity;
    int raw_enabled;                /* IMP_AI_EnableGetRaw */
    /* NOBLOCK capture queue, see p3_capture_start() */
    int cap_running;
    int cap_stop;
    int cap_exited;
    int cap_alive;                  /* capture thread not yet exited */
    int cap_error;
    size_t cap_frame_bytes;
    unsigned int cap_count;
    unsigned int cap_head;
    unsigned char *cap_data;
    int64_t cap_time[P3_CAPTURE_SLOTS];
    unsigned int cap_depth;         /* FIFO depth, usrFrmDepth (EnableChn) */
#if defined(PLATFORM_T32)
    /* vendor 2.x: AI and AO each open their own /dev/dsp (__ai_dev_init
     * O_RDONLY, __ao_dev_init O_WRONLY); p3_audio.fd is the AI one (#712) */
    int ao_fd;
#endif
    /* AEC reference (vendor _ai_ref_enable; T32/T33 #712, T40/T41 #1930):
     * one reference frame per capture slot, filled by the driver through
     * AMIC_AI_GET_STREAM's aec pointer while ref_on or aec_on */
    unsigned char *cap_ref;
    unsigned char cap_ref_valid[P3_CAPTURE_SLOTS];
    unsigned char *ref_buffer;      /* reference of the outstanding frame */
    size_t ref_capacity;
    int ref_valid;
    int ref_on;                     /* IMP_AI_EnableAecRefFrame (+0x160) */
    int aec_on;                     /* IMP_AI_EnableAec (+0x170) */
    void *aec;                      /* audio_process_aec_create handle */
    void *(*aec_create)(int, const char *);
    int (*aec_process)(void *, void *);
    int (*aec_free)(void *);
} p3_audio = { .fd = -1, .ao_mute_lock = PTHREAD_MUTEX_INITIALIZER,
#if defined(PLATFORM_T32)
               .ao_fd = -1,
#endif
#if !defined(PLATFORM_T32)
#if !defined(PLATFORM_T41)
               .ai_volume = 60,   /* vendor 1.3.1 reads 60 before any SetVol */
#endif                            /* T41 1.2.5: aiDev is zero until EnableChn */
               .ai_vgain = 1.0
#endif
};

static pthread_mutex_t p3_cap_lock = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t p3_cap_cond = PTHREAD_COND_INITIALIZER;

/* timed waits on the monotonic clock: the first NTP sync must not end the
 * wait for the capture thread (#2333) */
static void __attribute__((constructor)) p3_cap_cond_init(void)
{
    openimp_cond_init_mono(&p3_cap_cond);
}

extern int64_t IMP_System_GetTimeStamp(void);

static int p3_audio_open(void)
{
    if (p3_audio.fd >= 0)
        return 0;
#if defined(PLATFORM_T32)
    p3_audio.fd = open("/dev/dsp", O_RDONLY | O_CLOEXEC);  /* __ai_dev_init */
#else
    p3_audio.fd = open("/dev/dsp", O_WRONLY | O_CLOEXEC);
#endif
    return p3_audio.fd >= 0 ? 0 : -1;
}

#if defined(PLATFORM_T32)
#define P3_AO_FD p3_audio.ao_fd
static int p3_ao_open(void)
{
    if (p3_audio.ao_fd >= 0)
        return 0;
    p3_audio.ao_fd = open("/dev/dsp", O_WRONLY | O_CLOEXEC); /* __ao_dev_init */
    return p3_audio.ao_fd >= 0 ? 0 : -1;
}

/* the fd an ioctl goes to: AO / speaker commands use the AO device's */
static int p3_command_fd(int command)
{
    switch ((unsigned int)command) {
    case AMIC_AO_SET_PARAM:
    case AMIC_SPK_SET_VOLUME:
    case AMIC_SPK_SET_GAIN:
    case AMIC_SPK_GET_VOLUME:
    case AMIC_SPK_GET_GAIN:
        return p3_ao_open() == 0 ? p3_audio.ao_fd : -1;
    default:
        return p3_audio_open() == 0 ? p3_audio.fd : -1;
    }
}
#else
#define P3_AO_FD p3_audio.fd
static int p3_command_fd(int command)
{
    (void)command;
    return p3_audio_open() == 0 ? p3_audio.fd : -1;
}
#endif

#if !defined(PLATFORM_T32)
/* T40 1.3.1 / T41 1.2.5 IMP_AI_SetVol / IMP_AO_SetVol (ai.c.o 0x54c8, ao.c.o 0x3338):
 * the volume is NOT a codec register.  The value is clamped to -30..120 and
 * kept; the factor pow(10, (0.5 * vol - 30) / 20) (60 = 1.0, 0.5 dB per
 * step, -30 = 0 = silence) scales every captured / played 16-bit sample in
 * the library (_audio_set_volume: trunc(sample * factor), clipped to
 * +-32767).  Get answers the kept value.  10^(1/40) per step instead of pow()
 * (libimp does not link libm); the factors agree to < 1e-12. */
static double p3_volume_factor(int volume)
{
    const double step = 1.0592537251772889;    /* 10^(0.5/20) */
    double factor = 1.0;
    int steps;

    if (volume <= -30)
        return 0.0;
    if (volume > 120)
        volume = 120;
    for (steps = volume - 60; steps > 0; steps--)
        factor *= step;
    for (; steps < 0; steps++)
        factor /= step;
    return factor;
}

static void p3_soft_volume(int16_t *out, const int16_t *in, int count,
                           double factor)
{
    int i;

    if (factor == 1.0) {
        if (out != in)
            memcpy(out, in, (size_t)count * sizeof(*out));
        return;
    }
    for (i = 0; i < count; i++) {
        int value = (int)(in[i] * factor);      /* trunc, as the vendor */

        if (value > 32767)
            value = 32767;
        else if (value < -32767)
            value = -32767;
        out[i] = (int16_t)value;
    }
}
#endif

static void *p3_capture_main(void *argument)
{
    const size_t bytes = p3_audio.cap_frame_bytes;
    unsigned char *chunk = argument;
    const int fd = p3_audio.fd;

    openimp_thread_setname("ai-_ai_record_t");

    pthread_mutex_lock(&p3_cap_lock);
    while (!p3_audio.cap_stop) {
        P3AudioInputStream stream;
        int result;
#if defined(PLATFORM_T41) || defined(PLATFORM_T32)
        typeof(*stream.timestamp) capture_timestamp = { 0, 0 };
#endif
        /* vendor __ai_dev_read: the reference pointer only while reference
         * frames or the AEC are on, size = bytes / channels */
        const int with_ref = (p3_audio.ref_on || p3_audio.aec_on) &&
                             p3_audio.cap_ref != NULL;

        pthread_mutex_unlock(&p3_cap_lock);
        memset(&stream, 0, sizeof(stream));
        stream.data = chunk;
        stream.size = (uint32_t)bytes;
        if (with_ref) {
            stream.aec = chunk + bytes;
            stream.aec_size =
                (uint32_t)(bytes / (p3_audio.ai_attr.soundmode ==
                                            AUDIO_SOUND_MODE_STEREO ? 2U : 1U));
        }
#if defined(PLATFORM_T41) || defined(PLATFORM_T32)
        stream.timestamp = &capture_timestamp;
#endif
        result = ioctl(fd, AMIC_AI_GET_STREAM, &stream);
        pthread_mutex_lock(&p3_cap_lock);
        if (p3_audio.cap_stop)
            break;
        if (result != 0) {
            p3_audio.cap_error = 1;
            pthread_cond_broadcast(&p3_cap_cond);
            pthread_mutex_unlock(&p3_cap_lock);
            usleep(P3_CAPTURE_RETRY_US);
            pthread_mutex_lock(&p3_cap_lock);
            continue;
        }
        if (p3_audio.cap_count == P3_CAPTURE_DEPTH) {
            p3_audio.cap_head = (p3_audio.cap_head + 1U) % P3_CAPTURE_DEPTH;
            p3_audio.cap_count--;
        }
        {
            unsigned int slot = (p3_audio.cap_head + p3_audio.cap_count) %
                                P3_CAPTURE_DEPTH;

            memcpy(p3_audio.cap_data + (size_t)slot * bytes, chunk, bytes);
            p3_audio.cap_ref_valid[slot] = 0;
            if (with_ref && p3_audio.cap_ref) {
                memcpy(p3_audio.cap_ref + (size_t)slot * bytes, chunk + bytes,
                       stream.aec_size);
                p3_audio.cap_ref_valid[slot] = 1;
            }
#if defined(PLATFORM_T32)
            /* vendor 2.x: the driver's (raw monotonic) capture time of the
             * fragment, less 20 ms */
            p3_audio.cap_time[slot] =
                capture_timestamp.seconds || capture_timestamp.microseconds
                    ? (int64_t)capture_timestamp.seconds * 1000000 +
                          capture_timestamp.microseconds - 20000
                    : (int64_t)IMP_System_GetTimeStamp();
#else
            p3_audio.cap_time[slot] = IMP_System_GetTimeStamp();
#endif
            p3_audio.cap_count++;
        }
        p3_audio.cap_error = 0;
        pthread_cond_broadcast(&p3_cap_cond);
    }
    p3_audio.cap_exited = 1;
    p3_audio.cap_alive = 0;
    pthread_cond_broadcast(&p3_cap_cond);
    pthread_mutex_unlock(&p3_cap_lock);
    free(chunk);
    return NULL;
}

/* depth: FIFO frames (vendor usrFrmDepth), 0 = P3_CAPTURE_FRAMES */
static int p3_capture_start(size_t bytes, unsigned int depth)
{
    pthread_t thread;
    unsigned char *chunk;
    unsigned char *data;

    if (!depth)
        depth = P3_CAPTURE_FRAMES;
    if (depth > P3_CAPTURE_SLOTS)
        depth = P3_CAPTURE_SLOTS;
    chunk = malloc(bytes * 2U);     /* frame + AEC reference */
    data = malloc(bytes * depth);

    if (!chunk || !data) {
        free(chunk);
        free(data);
        return -1;
    }
    pthread_mutex_lock(&p3_cap_lock);
    if (p3_audio.cap_alive) {
        /* the previous thread outlived p3_capture_stop()'s 1 s wait (stuck
         * GET_STREAM): it still owns cap_data, so refuse the restart */
        pthread_mutex_unlock(&p3_cap_lock);
        free(chunk);
        free(data);
        return -1;
    }
    p3_audio.cap_stop = 0;
    p3_audio.cap_exited = 0;
    p3_audio.cap_alive = 1;
    p3_audio.cap_error = 0;
    p3_audio.cap_count = 0;
    p3_audio.cap_head = 0;
    p3_audio.cap_frame_bytes = bytes;
    p3_audio.cap_depth = depth;
    free(p3_audio.cap_data);
    p3_audio.cap_data = data;
    memset(p3_audio.cap_ref_valid, 0, sizeof(p3_audio.cap_ref_valid));
    if (p3_audio.cap_ref) {
        /* reference ring of the new frame size and depth */
        free(p3_audio.cap_ref);
        p3_audio.cap_ref = calloc(depth, bytes);
    }
    p3_audio.cap_running = 1;
    pthread_mutex_unlock(&p3_cap_lock);
    if (pthread_create(&thread, NULL, p3_capture_main, chunk) != 0) {
        pthread_mutex_lock(&p3_cap_lock);
        p3_audio.cap_running = 0;
        p3_audio.cap_alive = 0;
        pthread_mutex_unlock(&p3_cap_lock);
        free(chunk);
        return -1;
    }
    pthread_detach(thread);
    return 0;
}

/* Called with the stream already disabled where possible so a GET_STREAM in
 * flight returns; waits at most one second for the thread. */
static void p3_capture_stop(void)
{
    struct timespec deadline;

    pthread_mutex_lock(&p3_cap_lock);
    if (!p3_audio.cap_running) {
        pthread_mutex_unlock(&p3_cap_lock);
        return;
    }
    p3_audio.cap_stop = 1;
    openimp_deadline_mono(&deadline, 1000000u);
    while (!p3_audio.cap_exited &&
           pthread_cond_timedwait(&p3_cap_cond, &p3_cap_lock, &deadline) == 0)
        ;
    p3_audio.cap_running = 0;
    p3_audio.cap_count = 0;
    pthread_mutex_unlock(&p3_cap_lock);
}

static void p3_audio_maybe_close(void)
{
#if defined(PLATFORM_T32)
    /* __ai_dev_deinit / __ao_dev_deinit close their own fd */
    if (p3_audio.fd >= 0 && !p3_audio.ai_enabled) {
        close(p3_audio.fd);
        p3_audio.fd = -1;
    }
    if (p3_audio.ao_fd >= 0 && !p3_audio.ao_enabled) {
        close(p3_audio.ao_fd);
        p3_audio.ao_fd = -1;
    }
#else
    if (p3_audio.fd >= 0 && !p3_audio.ai_enabled && !p3_audio.ao_enabled) {
        close(p3_audio.fd);
        p3_audio.fd = -1;
    }
#endif
}

static int p3_attr_valid(const IMPAudioIOAttr *attribute)
{
    return attribute && attribute->samplerate > 0 &&
           attribute->bitwidth == AUDIO_BIT_WIDTH_16 &&
           (attribute->soundmode == AUDIO_SOUND_MODE_MONO ||
            attribute->soundmode == AUDIO_SOUND_MODE_STEREO);
}

static int p3_audio_parameter(int command, const IMPAudioIOAttr *attribute)
{
    P3AudioParameter parameter;
    int fd;

    if (!p3_attr_valid(attribute))
        return -1;
    fd = p3_command_fd(command);
    if (fd < 0)
        return -1;
    parameter.rate = (uint32_t)attribute->samplerate;
    parameter.format = (uint16_t)attribute->bitwidth;
    parameter.channel = (uint16_t)attribute->soundmode;
    return ioctl(fd, command, &parameter);
}

/* NS/AGC/HPF handles: the GetFrame caller runs them while the application
 * may switch them (#2362; the T31 file has t31_ai_fx_lock) */
static pthread_mutex_t p3_fx_lock = PTHREAD_MUTEX_INITIALIZER;

static int p3_effects_load_locked(void);

/* AI, AO and AEC may load the library from different threads */
static int p3_effects_load(void)
{
    static pthread_mutex_t lock = PTHREAD_MUTEX_INITIALIZER;
    int result;

    pthread_mutex_lock(&lock);
    result = p3_effects_load_locked();
    pthread_mutex_unlock(&lock);
    return result;
}

static int p3_effects_load_locked(void)
{
    if (p3_audio.effects_library)
        return 0;
    p3_audio.effects_library = dlopen("libaudioProcess.so", RTLD_NOW | RTLD_LOCAL);
    if (!p3_audio.effects_library)
        return -1;
#define P3_EFFECT(name, symbol)                                                \
    do {                                                                      \
        *(void **)(&p3_audio.name) = dlsym(p3_audio.effects_library, symbol); \
        if (!p3_audio.name)                                                   \
            goto failure;                                                     \
    } while (0)
    P3_EFFECT(hpf_create, "audio_process_hpf_create");
    P3_EFFECT(hpf_process, "audio_process_hpf_process");
    P3_EFFECT(hpf_free, "audio_process_hpf_free");
    P3_EFFECT(ns_create, "audio_process_ns_create");
    P3_EFFECT(ns_set_config, "audio_process_ns_set_config");
    P3_EFFECT(ns_process, "audio_process_ns_process");
    P3_EFFECT(ns_free, "audio_process_ns_free");
    P3_EFFECT(agc_create, "audio_process_agc_create");
    P3_EFFECT(agc_set_config, "audio_process_agc_set_config");
    P3_EFFECT(agc_process, "audio_process_agc_process");
    P3_EFFECT(agc_free, "audio_process_agc_free");
#undef P3_EFFECT
    p3_audio.effects_neo =
        dlsym(p3_audio.effects_library, "audio_process_drc_create") != NULL;
    return 0;

failure:
    /* a library without one of the 11 symbols is not used at all: the next
     * Enable* loads again and fails again (old code: kept the handle and
     * called a NULL pointer, #2362) */
    p3_audio.hpf_create = NULL;
    p3_audio.hpf_process = NULL;
    p3_audio.hpf_free = NULL;
    p3_audio.ns_create = NULL;
    p3_audio.ns_set_config = NULL;
    p3_audio.ns_process = NULL;
    p3_audio.ns_free = NULL;
    p3_audio.agc_create = NULL;
    p3_audio.agc_set_config = NULL;
    p3_audio.agc_process = NULL;
    p3_audio.agc_free = NULL;
    dlclose(p3_audio.effects_library);
    p3_audio.effects_library = NULL;
    return -1;
}

/* vendor T40 1.3.1 / T41 1.2.5 _ai_record_thread order (#591): NS over all
 * 10 ms blocks of the frame, then AGC over all blocks, then the HPF
 * (_ai_HPF_Filter); the howling suppression and the software volume follow
 * in the caller.  With AEC enabled the vendor skips NS/AGC/HPF in the
 * library; OpenIMP runs them after the AEC (#667, beyond vendor). */
static void p3_process_effects(int16_t *samples, int count)
{
    int sample_rate = p3_audio.ai_attr.samplerate;
    int frame_samples = sample_rate / 100;
    int offset;

    pthread_mutex_lock(&p3_fx_lock);
    if (frame_samples > 0 && frame_samples <= 160 &&
        p3_audio.ns_enabled && sample_rate <= 16000) {
        for (offset = 0; offset + frame_samples <= count;
             offset += frame_samples) {
            float input[160];
            float output[160];
            const float *inputs[1] = { input };
            float *outputs[1] = { output };
            int i;

            for (i = 0; i < frame_samples; i++)
                input[i] = (float)samples[offset + i];
            memset(output, 0, sizeof(output));
            p3_audio.ns_process(p3_audio.ns, inputs, 1, outputs);
            for (i = 0; i < frame_samples; i++) {
                if (output[i] > 32767.0f)
                    samples[offset + i] = 32767;
                else if (output[i] < -32768.0f)
                    samples[offset + i] = -32768;
                else
                    samples[offset + i] = (int16_t)output[i];
            }
        }
    }
    if (frame_samples > 0 && p3_audio.agc_enabled && sample_rate <= 16000) {
        for (offset = 0; offset + frame_samples <= count;
             offset += frame_samples) {
            const int16_t *inputs[1] = { samples + offset };
            int16_t *outputs[1] = { samples + offset };
            int32_t output_level = 127;
            uint8_t saturated = 0;

            (void)p3_audio.agc_process(p3_audio.agc, inputs, 1,
                                       (size_t)frame_samples, outputs, 127,
                                       &output_level, 0, &saturated);
        }
    }
    if (p3_audio.hpf_enabled)
        p3_audio.hpf_process(p3_audio.hpf_state, samples, count);
    pthread_mutex_unlock(&p3_fx_lock);
}

#if !defined(PLATFORM_T32)
/* vendor IMP_AI_SetPubAttr (T41 1.2.6 0x304c, T40 1.3.1 likewise):
 * device < 2, chnCnt < 3, stereo needs chnCnt 2 and mono chnCnt 1
 * (0x30b8-0x315c), numPerFrm * 1000 / rate a multiple of 10 ms (0x3160-
 * 0x318c), then memcpy, no ioctl (#2364).  OpenIMP also refuses a negative
 * device and numPerFrm <= 0 (the vendor indexes / runs no capture). */
static int p3_ai_attr_ok(int device, const IMPAudioIOAttr *attribute)
{
    if (device < 0 || device > 1 || !p3_attr_valid(attribute) ||
        attribute->numPerFrm <= 0)
        return 0;
    if (attribute->chnCnt !=
        (attribute->soundmode == AUDIO_SOUND_MODE_STEREO ? 2 : 1))
        return 0;
    return ((uint32_t)attribute->numPerFrm * 1000U /
            (uint32_t)attribute->samplerate) % 10U == 0;
}

int IMP_AI_SetPubAttr(int device, IMPAudioIOAttr *attribute)
{
    /* vendor stores the attribute only; __ai_dev_init sends it (#2360) */
    if (p3_audio.ai_enabled || !p3_ai_attr_ok(device, attribute))
        return -1;
    p3_audio.ai_attr = *attribute;
    return 0;
}

int IMP_AI_GetPubAttr(int device, IMPAudioIOAttr *attribute)
{
    (void)device;
    if (!attribute)
        return -1;
    *attribute = p3_audio.ai_attr;
    return 0;
}

int IMP_AI_Enable(int device)
{
    (void)device;
    if (p3_audio.ai_enabled)
        return 0;
    /* SET_PARAM before every ENABLE: the oss3 driver zeroes the rate on
     * disable (vendor __ai_dev_init 0x40085071 then 0x40045060, #2360) */
    if (p3_audio_parameter(AMIC_AI_SET_PARAM, &p3_audio.ai_attr) != 0 ||
        ioctl(p3_audio.fd, AMIC_AI_ENABLE_STREAM, 1)) {
        p3_audio_maybe_close();
        return -1;
    }
    p3_audio.ai_enabled = 1;
    return 0;
}
#endif

static void p3_ai_aec_release(void);

int IMP_AI_Disable(int device)
{
    int result = 0;

    (void)device;
    if (p3_audio.ai_enabled) {
        pthread_mutex_lock(&p3_cap_lock);
        p3_audio.cap_stop = p3_audio.cap_running;
        pthread_mutex_unlock(&p3_cap_lock);
        result = ioctl(p3_audio.fd, AMIC_AI_DISABLE_STREAM, 1);
        p3_capture_stop();
    }
    p3_ai_aec_release();
    p3_audio.ai_enabled = 0;
    p3_audio.ai_channel_enabled = 0;
    p3_audio.frame_outstanding = 0;
    p3_audio_maybe_close();
    return result;
}

#if !defined(PLATFORM_T32)
int IMP_AI_EnableChn(int device, int channel)
{
    int depth = p3_audio.ai_channel.usrFrmDepth;
    size_t bytes;

    (void)device;
    if (!p3_audio.ai_enabled || channel != 0)
        return -1;
    if (p3_audio.ai_channel_enabled)
        return 0;                       /* vendor: "already enabled", 0 */
    bytes = (size_t)p3_audio.ai_attr.numPerFrm *
            (p3_audio.ai_attr.soundmode == AUDIO_SOUND_MODE_STEREO ? 2U : 1U) *
            sizeof(int16_t);
    /* vendor reads the driver from here on (#409); record ring usrFrmDepth
     * deep (vendor: 2..frmNum, else -1; kept lenient here: unset ->
     * P3_CAPTURE_FRAMES, clamped to P3_CAPTURE_SLOTS) */
    if (bytes &&
        p3_capture_start(bytes, depth > 0 ? (unsigned int)depth : 0U) != 0)
        return -1;
#if !defined(PLATFORM_T32)
    /* vendor T40 1.3.1 / T41 1.2.5 IMP_AI_EnableChn: volume back to 60 (factor 1.0) */
    p3_audio.ai_volume = 60;
    p3_audio.ai_vgain = 1.0;
#endif
    p3_audio.ai_channel_enabled = 1;
    return 0;
}
#endif

int IMP_AI_DisableChn(int device, int channel)
{
    (void)device;
    if (channel != 0)
        return -1;
    p3_capture_stop();
    p3_audio.ai_channel_enabled = 0;
    p3_audio.frame_outstanding = 0;
    return 0;
}

int IMP_AI_SetChnParam(int device, int channel, IMPAudioIChnParam *parameter)
{
    /* vendor T32 2.0.0/2.2.0 and T33 2.0.2.1 IMP_AI_SetChnParam (#931 A11),
     * T40 1.3.1 ai.c.o 0x472c and T41 1.2.5 0x5838 (#2224): device < 2,
     * channel < 1, aecChn < 2 (unsigned), the AI device enabled,
     * 2 <= usrFrmDepth <= frmNum, else -1 (T33 log lines 0xd39..0xd4e,
     * T40 2272..2293) */
    if (device < 0 || device >= 2 || channel != 0 || !parameter ||
        (unsigned int)parameter->aecChn >= 2U || !p3_audio.ai_enabled ||
        parameter->usrFrmDepth < 2 ||
        parameter->usrFrmDepth > p3_audio.ai_attr.frmNum)
        return -1;
    p3_audio.ai_channel = *parameter;
    return 0;
}

int IMP_AI_GetChnParam(int device, int channel, IMPAudioIChnParam *parameter)
{
    (void)device;
    if (channel != 0 || !parameter)
        return -1;
    *parameter = p3_audio.ai_channel;
    return 0;
}

#if !defined(PLATFORM_T32)
/* vendor T40 1.3.1 ai.c.o 0x42fc / T41 1.2.5 ai.c.o 0x5408: device >= 2,
 * channel not enabled: -1; else _ai_polling_frame_wait (T41 0xe94) waits on
 * the channel cond for a ring node with a fixed 5 s deadline that ignores
 * timeout_ms, then loops on ETIMEDOUT (logging) until a frame comes, and the
 * call always returns 0.  OpenIMP waits up to timeout_ms like the T31 file
 * and returns -1 when no frame arrived (#2273, BEYOND_VENDOR). */
int IMP_AI_PollingFrame(int device, int channel, unsigned int timeout_ms)
{
    struct timespec deadline;
    int ready;

    if (device >= 2 || channel != 0 || !p3_audio.ai_channel_enabled ||
        p3_audio.frame_outstanding)
        return -1;
    pthread_mutex_lock(&p3_cap_lock);
    if (!p3_audio.cap_running) {
        unsigned int channels =
            p3_audio.ai_attr.soundmode == AUDIO_SOUND_MODE_STEREO ? 2U : 1U;
        size_t bytes = (size_t)p3_audio.ai_attr.numPerFrm * channels *
                       sizeof(int16_t);

        pthread_mutex_unlock(&p3_cap_lock);
        if (!bytes || p3_capture_start(bytes, 0) != 0)
            return -1;
        pthread_mutex_lock(&p3_cap_lock);
    }
    openimp_deadline_mono(&deadline, (uint64_t)timeout_ms * 1000u);
    while (p3_audio.cap_running && !p3_audio.cap_count &&
           !p3_audio.cap_error && !p3_audio.cap_exited &&
           pthread_cond_timedwait(&p3_cap_cond, &p3_cap_lock, &deadline) == 0)
        ;
    ready = p3_audio.cap_count > 0;
    p3_audio.cap_error = 0;             /* told once, the next call waits (#2333) */
    pthread_mutex_unlock(&p3_cap_lock);
    return ready ? 0 : -1;
}
#endif

/* src/t23/openimp_t23_audio_ext.c (weak: host tests link without it) */
extern void openimp_t23_ai_pre_effects(int16_t *samples, int count,
                                       int sample_rate) __attribute__((weak));

static int p3_ai_get_frame(int channel, IMPAudioFrame *frame,
                           IMPAudioFrame *raw, IMPBlock block);
#if defined(PLATFORM_T32)
static void t32_ai_effects(int16_t *samples, int count, int aec_done);
#endif
static int p3_ai_aec_run(size_t bytes);

int IMP_AI_GetFrame(int device, int channel, IMPAudioFrame *frame,
                    IMPBlock block)
{
    (void)device;
    return p3_ai_get_frame(channel, frame, NULL, block);
}

/* raw: also hand out the frame as captured, before howling suppression,
 * HPF, NS, AGC and the software mute (IMP_AI_GetFrameAndRaw) */
static int p3_ai_get_frame(int channel, IMPAudioFrame *frame,
                           IMPAudioFrame *raw, IMPBlock block)
{
    P3AudioInputStream stream;
#if defined(PLATFORM_T41) || defined(PLATFORM_T32)
    typeof(*stream.timestamp) capture_timestamp = { 0, 0 };
#endif
    size_t bytes;
    unsigned int channels;
    int64_t capture_stamp;

    if (channel != 0 || !frame || !p3_audio.ai_channel_enabled ||
        p3_audio.frame_outstanding)
        return -1;
    channels = p3_audio.ai_attr.soundmode == AUDIO_SOUND_MODE_STEREO ? 2U : 1U;
    bytes = (size_t)p3_audio.ai_attr.numPerFrm * channels * sizeof(int16_t);
    if (!bytes)
        return -1;
    if (bytes > p3_audio.frame_capacity) {
        void *buffer = realloc(p3_audio.frame_buffer, bytes);
        if (!buffer)
            return -1;
        p3_audio.frame_buffer = buffer;
        p3_audio.frame_capacity = bytes;
    }
    if (bytes > p3_audio.ref_capacity) {
        void *buffer = realloc(p3_audio.ref_buffer, bytes);
        if (!buffer)
            return -1;
        p3_audio.ref_buffer = buffer;
        p3_audio.ref_capacity = bytes;
    }
    p3_audio.ref_valid = 0;
    pthread_mutex_lock(&p3_cap_lock);
    if (!p3_audio.cap_running && block == NOBLOCK) {
        pthread_mutex_unlock(&p3_cap_lock);
        if (p3_capture_start(bytes, 0) != 0)
            return -1;
        pthread_mutex_lock(&p3_cap_lock);
    }
    if (p3_audio.cap_running) {
        int64_t stamp;

        if (p3_audio.cap_frame_bytes != bytes) {
            pthread_mutex_unlock(&p3_cap_lock);
            return -1;
        }
        while (block == BLOCK && !p3_audio.cap_count &&
               !p3_audio.cap_error && !p3_audio.cap_exited)
            pthread_cond_wait(&p3_cap_cond, &p3_cap_lock);
        if (!p3_audio.cap_count) {
            /* a read error is told once: a caller that loops on BLOCK runs at
             * the thread's 10 ms retry, not as fast as it can (#2333) */
            p3_audio.cap_error = 0;
            pthread_mutex_unlock(&p3_cap_lock);
            return -1;
        }
        memcpy(p3_audio.frame_buffer,
               p3_audio.cap_data + (size_t)p3_audio.cap_head * bytes, bytes);
        stamp = p3_audio.cap_time[p3_audio.cap_head];
        /* the reference the driver recorded with this frame (vendor
         * GetFrameAndRef: chn +0x164 at the node index) */
        if (p3_audio.cap_ref && p3_audio.cap_ref_valid[p3_audio.cap_head]) {
            memcpy(p3_audio.ref_buffer,
                   p3_audio.cap_ref + (size_t)p3_audio.cap_head * bytes, bytes);
            p3_audio.ref_valid = 1;
        }
        p3_audio.cap_head = (p3_audio.cap_head + 1U) % P3_CAPTURE_DEPTH;
        p3_audio.cap_count--;
        pthread_mutex_unlock(&p3_cap_lock);
        capture_stamp = stamp;
    } else {
        pthread_mutex_unlock(&p3_cap_lock);
        memset(&stream, 0, sizeof(stream));
        stream.data = p3_audio.frame_buffer;
        stream.size = (uint32_t)bytes;
#if defined(PLATFORM_T41) || defined(PLATFORM_T32)
        stream.timestamp = &capture_timestamp;
#endif
        if (ioctl(p3_audio.fd, AMIC_AI_GET_STREAM, &stream) != 0)
            return -1;
        capture_stamp = IMP_System_GetTimeStamp();
    }
    if (raw) {
        if (bytes > p3_audio.raw_capacity) {
            void *buffer = realloc(p3_audio.raw_buffer, bytes);

            if (!buffer)
                return -1;
            p3_audio.raw_buffer = buffer;
            p3_audio.raw_capacity = bytes;
        }
        memcpy(p3_audio.raw_buffer, p3_audio.frame_buffer, bytes);
    }
#if defined(PLATFORM_T32)
    /* vendor 2.x record chain: NS/AGC/HPF in IMP_AI_SetAlgoOrder order,
     * DRC/EQ, LPF, howling suppression, then the software volume */
    t32_ai_effects((int16_t *)p3_audio.frame_buffer,
                   (int)(bytes / sizeof(int16_t)), p3_ai_aec_run(bytes));
#else
    /* vendor T40 1.3.1 / T41 1.2.5 _ai_record_thread: the AEC on frames
     * with a reference (#1930), NS, AGC, HPF (p3_process_effects; the vendor
     * skips them after the AEC, OpenIMP keeps them like T10-T33, #667 beyond
     * vendor), then the howling suppression (IMP_AI_EnableHs), then the
     * software volume last (#519, #591) */
    (void)p3_ai_aec_run(bytes);
    p3_process_effects((int16_t *)p3_audio.frame_buffer,
                       (int)(bytes / sizeof(int16_t)));
    if (openimp_t23_ai_pre_effects)
        openimp_t23_ai_pre_effects((int16_t *)p3_audio.frame_buffer,
                                   (int)(bytes / sizeof(int16_t)),
                                   p3_audio.ai_attr.samplerate);
    p3_soft_volume((int16_t *)p3_audio.frame_buffer,
                   (const int16_t *)p3_audio.frame_buffer,
                   (int)(bytes / sizeof(int16_t)), p3_audio.ai_vgain);
    if (p3_audio.ai_mute)
        memset(p3_audio.frame_buffer, 0, bytes);
#endif
    memset(frame, 0, sizeof(*frame));
    frame->bitwidth = p3_audio.ai_attr.bitwidth;
    frame->soundmode = p3_audio.ai_attr.soundmode;
    frame->virAddr = (uint32_t *)(void *)p3_audio.frame_buffer;
    frame->timeStamp = capture_stamp;
    frame->seq = p3_audio.sequence++;
    frame->len = (int)bytes;
    if (raw) {
        *raw = *frame;
        raw->virAddr = (uint32_t *)(void *)p3_audio.raw_buffer;
    }
    p3_audio.frame_outstanding = 1;
    return 0;
}

int IMP_AI_ReleaseFrame(int device, int channel, IMPAudioFrame *frame)
{
    (void)device;
    if (channel != 0 || !frame || !p3_audio.frame_outstanding ||
        frame->virAddr != (uint32_t *)(void *)p3_audio.frame_buffer)
        return -1;
    p3_audio.frame_outstanding = 0;
    return 0;
}

static int p3_set_volume(int command, int channel, int value)
{
    P3AudioVolume volume;
    int fd = p3_command_fd(command);

    if (fd < 0)
        return -1;
    memset(&volume, 0, sizeof(volume));
    volume.channel = (uint32_t)channel + 1U;
    volume.gain[0] = (uint32_t)value;
    volume.gain[1] = (uint32_t)value;
    return ioctl(fd, command, &volume);
}

#if !defined(PLATFORM_T32)
/* no codec read-back: the AMIC_*_GET_* ioctls do not fill the request on
 * T40/T41; the vendor Get* calls answer the kept value (#1175) */
#if defined(PLATFORM_T41)
/* T41 1.2.5 (ai.c.o IMP_AI_SetVol 0x6e98, IMP_AI_GetVol 0x70cc): the same
 * software volume as T40 (pow(10, (0.5 * vol - 30) / 20), clamp -30..120,
 * kept value, EnableChn resets to 60), no codec write (#585).  Device < 2
 * and channel 0 as on T40; Gain stays on the codec ioctl. */
static int p3_ai_args(int device, int channel)
{
    return device >= 0 && device < 2 && channel == 0;
}

int IMP_AI_SetVol(int device, int channel, int value)
{
    if (!p3_ai_args(device, channel))
        return -1;
    if (value < -30)
        value = -30;
    else if (value > 120)
        value = 120;
    p3_audio.ai_vgain = p3_volume_factor(value);
    p3_audio.ai_volume = value;
    return 0;
}

int IMP_AI_GetVol(int device, int channel, int *value)
{
    if (!value || !p3_ai_args(device, channel))
        return -1;
    *value = p3_audio.ai_volume;
    return 0;
}

/* T41 1.2.x IMP_AI_SetGain (libimp.so 0x9c074): device < 2, channel 0,
 * clamp 0..31, codec ioctl, value kept; IMP_AI_GetGain (0x9c254) reads the
 * kept value (+388) back without an ioctl, as on T40 (#1175). */
int IMP_AI_SetGain(int device, int channel, int value)
{
    if (!p3_ai_args(device, channel))
        return -1;
    if (value < 0)
        value = 0;
    else if (value > 31)
        value = 31;
    if (p3_set_volume(AMIC_AI_SET_GAIN, channel, value) != 0)
        IMP_LOG_LIMITED(LOG_ERR, "AI", "IMP_AI_SetGain: set gain %d failed", value);
    p3_audio.ai_gain = value;
    return 0;
}

int IMP_AI_GetGain(int device, int channel, int *value)
{
    if (!value || !p3_ai_args(device, channel))
        return -1;
    *value = p3_audio.ai_gain;
    return 0;
}

#else
/* T40 1.3.1 vendor semantics (read back with the vendor libimp on the Eufy
 * .184, 2026-10-24): device < 2 and channel 0 else -1; the value is clamped
 * (volume -30..120, gain 0..31) and stored; Get answers the stored value
 * (0 before the first Set) without asking the codec.  The kernel
 * AMIC_AI_GET_* ioctls do not read the request and returned stale register
 * values (always 60 / 0).  As the vendor, a failing codec ioctl is not
 * reported back by SetGain. */
static int p3_ai_args(int device, int channel)
{
    return device >= 0 && device < 2 && channel == 0;
}

/* Software volume as the vendor (see p3_volume_factor): the codec ADC
 * volume register stays at the driver's value.  Programming it from the IMP
 * volume made the mic 10 dB quieter than the vendor at SetVol(60) (#519). */
int IMP_AI_SetVol(int device, int channel, int value)
{
    if (!p3_ai_args(device, channel))
        return -1;
    if (value < -30)
        value = -30;
    else if (value > 120)
        value = 120;
    p3_audio.ai_vgain = p3_volume_factor(value);
    p3_audio.ai_volume = value;
    return 0;
}

int IMP_AI_GetVol(int device, int channel, int *value)
{
    if (!value || !p3_ai_args(device, channel))
        return -1;
    *value = p3_audio.ai_volume;
    return 0;
}

int IMP_AI_SetGain(int device, int channel, int value)
{
    if (!p3_ai_args(device, channel))
        return -1;
    if (value < 0)
        value = 0;
    else if (value > 31)
        value = 31;
    if (p3_set_volume(AMIC_AI_SET_GAIN, channel, value) != 0)
        IMP_LOG_LIMITED(LOG_ERR, "AI", "IMP_AI_SetGain: set gain %d failed", value);
    p3_audio.ai_gain = value;
    return 0;
}

int IMP_AI_GetGain(int device, int channel, int *value)
{
    if (!value || !p3_ai_args(device, channel))
        return -1;
    *value = p3_audio.ai_gain;
    return 0;
}

#endif
#endif /* !PLATFORM_T32 */

/* The vendor T41 libimp keeps the mute as software state (the volume of its
 * processing chain goes to zero, the codec is not touched; the audio driver
 * has no mute ioctl that works on this board): captured frames are silent
 * while muted. */
#if !defined(PLATFORM_T32)
int IMP_AI_SetVolMute(int device, int channel, int mute)
{
    if (device < 0 || device > 1 || channel != 0 || (mute != 0 && mute != 1))
        return -1;
    p3_audio.ai_mute = mute;
    return 0;
}
#endif

/* libaudioProcess-neo's HPF state is a float biquad (7 floats over the
 * 32 bytes); it designs 300 Hz at 16 kHz itself while b0 is zero.  A
 * cut-off set with IMP_AI_SetHpfCoFrequency is written there (RBJ high
 * pass, Q 0.7071, at the stream's rate), sine/cosine by series so libimp
 * stays free of libm. */
static void p3_hpf_neo_overlay(int16_t state[16], int sample_rate, int cutoff)
{
    double x = 2.0 * 3.14159265358979323846 * (double)cutoff /
               (double)sample_rate;
    double sine = x, cosine = 1.0, term_s = x, term_c = 1.0;
    float cw, alpha, a0_inv, bq[7];
    int n;

    for (n = 1; n < 24; n++) {
        term_s *= -x * x / (double)((2 * n) * (2 * n + 1));
        term_c *= -x * x / (double)((2 * n - 1) * (2 * n));
        sine += term_s;
        cosine += term_c;
    }
    cw = (float)cosine;
    alpha = (float)sine / (2.0f * 0.7071f);
    a0_inv = 1.0f / (1.0f + alpha);
    bq[0] = ((1.0f + cw) / 2.0f) * a0_inv;
    bq[1] = -(1.0f + cw) * a0_inv;
    bq[2] = bq[0];
    bq[3] = (-2.0f * cw) * a0_inv;
    bq[4] = (1.0f - alpha) * a0_inv;
    bq[5] = 0.0f;
    bq[6] = 0.0f;
    memcpy(state, bq, sizeof(bq));
}

/* Ingenic's libaudioProcess (WebRTC HighPassFilter) runs on {int16 y[4];
 * int16 x[2]; const int16 *ba;} and dereferences ba at +12: vendor
 * _ai_InitializeFilter / _ao_InitializeFilter (T41 1.2.6 ai.c.o 0x111c,
 * T40 1.3.1 0xf78, T32/T33 0x1778; ao.c.o likewise) point it at
 * kFilterCoefficients, kFilterCoefficients8kHz (8 kHz) or the coefficients
 * Hpf_gen_filter_coefficients designs for a cut-off, then call
 * create(state + 8 bytes, state, 0, 0, 2, 4).  The values and the design
 * are the T31 file's (t31_hpf_coefficients, t31_hpf_design); the neo
 * overlays its float biquad on the same 32 bytes (#2361). */
static const int16_t p3_hpf_coefficients[5] = { 3665, -7330, 3665, 7285, -3280 };
static const int16_t p3_hpf_coefficients_8k[5] = { 3798, -7596, 3798, 7807, -3733 };

static double p3_tan(double x)
{
    double sine = x, cosine = 1.0, term_s = x, term_c = 1.0;
    int n;

    for (n = 1; n < 24; n++) {
        term_s *= -x * x / (double)((2 * n) * (2 * n + 1));
        term_c *= -x * x / (double)((2 * n - 1) * (2 * n));
        sine += term_s;
        cosine += term_c;
    }
    return sine / cosine;
}

/* libimp Hpf_gen_filter_coefficients (= t31_hpf_design): 2nd-order
 * Butterworth high pass, bilinear transform, 4096 = 1.0 */
static void p3_hpf_design(int16_t coefficients[5], int sample_rate, int cutoff)
{
    float k = (float)p3_tan((double)((float)cutoff / (float)sample_rate) *
                            3.14159265358979311600);
    double ks = (double)k * 1.41421356237309514547;
    float k2 = k * k;
    float denominator = (float)((double)k2 + ks + 1.0);
    float pole = (float)((double)k2 - ks + 1.0);
    float a1 = -((k + k) * k - 2.0f);
    int16_t b0 = (int16_t)(int)(1.0f / denominator * 4096.0f);

    coefficients[0] = b0;
    coefficients[1] = (int16_t)(-2 * b0);
    coefficients[2] = b0;
    coefficients[3] = (int16_t)(int)(a1 / denominator * 4096.0f);
    coefficients[4] = (int16_t)(int)(-pole / denominator * 4096.0f);
}

static void p3_hpf_setup(int16_t state[16], int16_t coefficients[5],
                         int sample_rate, int cutoff)
{
    const int16_t *ba = coefficients;

    if (cutoff > 0 && sample_rate > 0)
        p3_hpf_design(coefficients, sample_rate, cutoff);
    else
        memcpy(coefficients,
               sample_rate == 8000 ? p3_hpf_coefficients_8k : p3_hpf_coefficients,
               5 * sizeof(int16_t));
    memset(state, 0, 16 * sizeof(int16_t));
    p3_audio.hpf_create(state + 4, state, 0, 0, 2, 4);
    if (p3_audio.effects_neo && cutoff > 0 && sample_rate > 0 &&
        (int64_t)cutoff * 2 < (int64_t)sample_rate)
        p3_hpf_neo_overlay(state, sample_rate, cutoff);
    else
        memcpy((unsigned char *)state + 12, &ba, sizeof(ba));
}

static int p3_ai_enable_hpf_locked(IMPAudioIOAttr *attribute)
{
    if (!attribute || p3_effects_load() != 0)
        return -1;
    /* vendor T41 1.2.6 IMP_AI_EnableHpf 0x2984 / 0x2990 (as AO): a negative
     * cut-off or one above the sample rate is illegal (#2359, A-34) */
    if (p3_audio.hpf_cutoff < 0 ||
        (unsigned int)attribute->samplerate < (unsigned int)p3_audio.hpf_cutoff) {
        IMP_LOG_LIMITED(LOG_ERR, "AI", "HPF cut-off frequency is illegal");
        return -1;
    }
    p3_hpf_setup(p3_audio.hpf_state, p3_audio.hpf_coefficients,
                 attribute->samplerate, p3_audio.hpf_cutoff);
    p3_audio.hpf_enabled = 1;
    return 0;
}

int IMP_AI_EnableHpf(IMPAudioIOAttr *attribute)
{
    int result;

    pthread_mutex_lock(&p3_fx_lock);
    result = p3_ai_enable_hpf_locked(attribute);
    pthread_mutex_unlock(&p3_fx_lock);
    return result;
}

static int p3_ai_disable_hpf_locked(void)
{
    if (p3_audio.hpf_enabled)
        p3_audio.hpf_free();
    p3_audio.hpf_enabled = 0;
    return 0;
}

int IMP_AI_DisableHpf(void)
{
    int result;

    pthread_mutex_lock(&p3_fx_lock);
    result = p3_ai_disable_hpf_locked();
    pthread_mutex_unlock(&p3_fx_lock);
    return result;
}

/* vendor T41 1.2.6 0x2bb4 / T40 1.3.1 / T32 2.2.0 0x3c20: stored only while
 * the AI device is enabled (else logged), no range check (EnableHpf does
 * it), always 0 (#2359, A-34); 0 = default cut-off (prudynt passes 0) */
int IMP_AI_SetHpfCoFrequency(int frequency)
{
    if (!p3_audio.ai_enabled) {
        IMP_LOG_LIMITED(LOG_ERR, "AI", "SetHpfCoFrequency: ai device is no enabled");
        return 0;
    }
    pthread_mutex_lock(&p3_fx_lock);
    p3_audio.hpf_cutoff = frequency;
    pthread_mutex_unlock(&p3_fx_lock);
    return 0;
}

static int p3_ai_enable_ns_locked(IMPAudioIOAttr *attribute, int mode)
{
    /* Mode 4 is libaudioProcess-neo's non-pumping music/video profile. */
    if (!attribute || mode < 0 || mode > 4 || p3_effects_load() != 0)
        return -1;
    if (!p3_audio.ns)
        p3_audio.ns = p3_audio.ns_create();
    if (!p3_audio.ns ||
        p3_audio.ns_set_config(p3_audio.ns, attribute->samplerate, mode) != 0)
        return -1;
    p3_audio.ns_enabled = 1;
    return 0;
}

int IMP_AI_EnableNs(IMPAudioIOAttr *attribute, int mode)
{
    int result;

    pthread_mutex_lock(&p3_fx_lock);
    result = p3_ai_enable_ns_locked(attribute, mode);
    pthread_mutex_unlock(&p3_fx_lock);
    return result;
}

static int p3_ai_disable_ns_locked(void)
{
    if (p3_audio.ns)
        p3_audio.ns_free(p3_audio.ns);
    p3_audio.ns = NULL;
    p3_audio.ns_enabled = 0;
    return 0;
}

int IMP_AI_DisableNs(void)
{
    int result;

    pthread_mutex_lock(&p3_fx_lock);
    result = p3_ai_disable_ns_locked();
    pthread_mutex_unlock(&p3_fx_lock);
    return result;
}

static int p3_ai_enable_agc_locked(IMPAudioIOAttr *attribute,
                                   IMPAudioAgcConfig configuration)
{
    P3WebRtcAgcConfig config;

    if (!attribute || p3_effects_load() != 0)
        return -1;
    if (!p3_audio.agc)
        p3_audio.agc = p3_audio.agc_create();
    if (!p3_audio.agc)
        return -1;
    config.target_level_dbfs = (int16_t)configuration.TargetLevelDbfs;
    config.compression_gain_db = (int16_t)configuration.CompressionGaindB;
    config.limiter_enable = 1;
    if (p3_audio.agc_set_config(p3_audio.agc, 0, 255,
                                p3_audio.agc_mode ? p3_audio.agc_mode : 2,
                                attribute->samplerate, config) != 0)
        return -1;
    p3_audio.agc_enabled = 1;
    return 0;
}

int IMP_AI_EnableAgc(IMPAudioIOAttr *attribute, IMPAudioAgcConfig configuration)
{
    int result;

    pthread_mutex_lock(&p3_fx_lock);
    result = p3_ai_enable_agc_locked(attribute, configuration);
    pthread_mutex_unlock(&p3_fx_lock);
    return result;
}

static int p3_ai_disable_agc_locked(void)
{
    if (p3_audio.agc)
        p3_audio.agc_free(p3_audio.agc);
    p3_audio.agc = NULL;
    p3_audio.agc_enabled = 0;
    return 0;
}

int IMP_AI_DisableAgc(void)
{
    int result;

    pthread_mutex_lock(&p3_fx_lock);
    result = p3_ai_disable_agc_locked();
    pthread_mutex_unlock(&p3_fx_lock);
    return result;
}

int IMP_AI_Set_WebrtcProfileIni_Path(char *path)
{
    if (!path || strlen(path) >= sizeof(p3_audio.aec_profile))
        return -1;
    strcpy(p3_audio.aec_profile, path);
    return 0;
}

/* IMP_AI_EnableAec, IMP_AI_DisableAec, IMP_AI_EnableAecRefFrame,
 * IMP_AI_DisableAecRefFrame, IMP_AI_GetFrameAndRef: openimp_p3_aec.inc */

#if !defined(PLATFORM_T32)
int IMP_AO_SetPubAttr(int device, IMPAudioIOAttr *attribute)
{
    (void)device;
    if (p3_audio.ao_enabled || !p3_attr_valid(attribute))
        return -1;
    p3_audio.ao_attr = *attribute;
    return 0;
}
#endif

int IMP_AO_GetPubAttr(int device, IMPAudioIOAttr *attribute)
{
    (void)device;
    if (!attribute)
        return -1;
    *attribute = p3_audio.ao_attr;
    return 0;
}

#if !defined(PLATFORM_T32)
int IMP_AO_Enable(int device)
{
    (void)device;
    if (p3_audio.ao_enabled)
        return 0;
    /* vendor __ao_dev_init: 0x4008506f then 0x4004505e (#2360) */
    if (p3_audio_parameter(AMIC_AO_SET_PARAM, &p3_audio.ao_attr) != 0 ||
        ioctl(p3_audio.fd, AMIC_AO_ENABLE_STREAM, 1)) {
        p3_audio_maybe_close();
        return -1;
    }
    p3_audio.ao_enabled = 1;
    return 0;
}

static void p3_ao_cache_release(void);

static void p3_ao_hold_reset(void);

int IMP_AO_Disable(int device)
{
    int result = 0;
    (void)device;
    if (p3_audio.ao_enabled)
        p3_ao_cache_release();
    if (p3_audio.ao_enabled)
        result = ioctl(p3_audio.fd, AMIC_AO_DISABLE_STREAM, 1);
    p3_audio.ao_enabled = 0;
    p3_audio.ao_channel_enabled = 0;
    p3_ao_hold_reset();
    p3_audio_maybe_close();
    return result;
}

static int64_t p3_ao_now_ns(void)
{
    struct timespec ts;

    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (int64_t)ts.tv_sec * 1000000000LL + ts.tv_nsec;
}

static unsigned p3_ao_bytes_per_sec(void)
{
    return (unsigned)p3_audio.ao_attr.samplerate *
           (p3_audio.ao_attr.soundmode == AUDIO_SOUND_MODE_STEREO ? 2U : 1U) *
           (unsigned)sizeof(int16_t);
}

static int p3_ao_driver_write(void *ctx, const void *data, size_t len)
{
    P3AudioOutputStream stream;

    (void)ctx;
    memset(&stream, 0, sizeof(stream));
    stream.data = (void *)(uintptr_t)data;
    stream.size = (uint32_t)len;
    return ioctl(p3_audio.fd, AMIC_AO_SET_STREAM, &stream);
}

static void p3_ao_cache_release(void)
{
    if (p3_audio.fd >= 0)
        (void)openimp_ao_cache_release(&p3_audio.ao_cache, p3_ao_now_ns(),
                                       p3_ao_bytes_per_sec(),
                                       p3_ao_driver_write, NULL);
}

int IMP_AO_EnableChn(int device, int channel)
{
    (void)device;
    if (!p3_audio.ao_enabled || channel != 0)
        return -1;
#if !defined(PLATFORM_T32)
    /* vendor T40 / T41 _ao_chn_enable: volume back to 60 (factor 1.0) */
    pthread_mutex_lock(&p3_audio.ao_mute_lock);
    p3_audio.ao_volume = 60;
    p3_audio.ao_vgain = 1.0;
    pthread_mutex_unlock(&p3_audio.ao_mute_lock);
#endif
    p3_audio.ao_channel_enabled = 1;
    /* vendor _ao_chn_enable: cache switch back to its default, filling;
     * threshold = OPENIMP_AO_CACHE_PERIODS periods of 20 ms (no fixed
     * period here, the driver takes any size) */
    openimp_ao_cache_reset(&p3_audio.ao_cache,
                           p3_ao_bytes_per_sec() / 50 *
                               OPENIMP_AO_CACHE_PERIODS);
    return 0;
}

int IMP_AO_DisableChn(int device, int channel)
{
    (void)device;
    if (channel != 0)
        return -1;
    if (p3_audio.ao_channel_enabled)
        p3_ao_cache_release();
    p3_audio.ao_channel_enabled = 0;
    p3_ao_hold_reset();
    return 0;
}

static void p3_ao_process_effects(int16_t *samples, int count);

/* frames of a paused channel (#2359, A-32): pause lock -> ao_mute_lock */
static pthread_mutex_t p3_ao_pause_lock = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t p3_ao_pause_cond = PTHREAD_COND_INITIALIZER;
static openimp_ao_hold p3_ao_hold;

static void __attribute__((constructor)) p3_ao_pause_cond_init(void)
{
    openimp_cond_init_mono(&p3_ao_pause_cond);
}

static int p3_ao_send_data(const void *data, int len);

/* the channel stopped or was cleared: held frames are gone (vendor: the
 * ring is emptied / freed), waiting senders see it */
static void p3_ao_hold_reset(void)
{
    pthread_mutex_lock(&p3_ao_pause_lock);
    openimp_ao_hold_drop(&p3_ao_hold);
    pthread_cond_broadcast(&p3_ao_pause_cond);
    pthread_mutex_unlock(&p3_ao_pause_lock);
}

int IMP_AO_SendFrame(int device, int channel, IMPAudioFrame *frame,
                     IMPBlock block)
{
    (void)device;
    if (channel != 0 || !frame || !frame->virAddr || frame->len <= 0 ||
        !p3_audio.ao_channel_enabled)
        return -1;
    pthread_mutex_lock(&p3_ao_pause_lock);
    if (p3_audio.ao_paused) {
        /* vendor: queued while paused (openimp_ao_hold.h) */
        int depth = p3_audio.ao_attr.frmNum, result = -1;

        if (openimp_ao_hold_full(&p3_ao_hold, depth) &&
            (block != BLOCK ||
             openimp_ao_hold_wait(&p3_ao_hold, depth, &p3_audio.ao_paused,
                                  &p3_audio.ao_channel_enabled,
                                  &p3_ao_pause_cond, &p3_ao_pause_lock) != 0)) {
            pthread_mutex_unlock(&p3_ao_pause_lock);
            return -1;
        }
        if (!p3_audio.ao_channel_enabled)
            result = -1;
        else if (!p3_audio.ao_paused)
            result = p3_ao_send_data(frame->virAddr, frame->len);
        else
            result = openimp_ao_hold_add(&p3_ao_hold, frame->virAddr,
                                         (size_t)frame->len);
        pthread_mutex_unlock(&p3_ao_pause_lock);
        return result;
    }
    pthread_mutex_unlock(&p3_ao_pause_lock);
    return p3_ao_send_data(frame->virAddr, frame->len);
}

static int p3_ao_send_data(const void *data, int len)
{
    if (p3_audio.ao_mute) {
        int result;

        /* the silence buffer lives in p3_audio under its mutex: two threads
         * in SendFrame must not realloc/free it under each other */
        pthread_mutex_lock(&p3_audio.ao_mute_lock);
        if ((size_t)len > p3_audio.ao_silence_size) {
            unsigned char *grown =
                realloc(p3_audio.ao_silence, (size_t)len);
            if (!grown) {
                pthread_mutex_unlock(&p3_audio.ao_mute_lock);
                return -1;
            }
            p3_audio.ao_silence = grown;
            p3_audio.ao_silence_size = (size_t)len;
        }
        memset(p3_audio.ao_silence, 0, (size_t)len);
        result = openimp_ao_cache_submit(&p3_audio.ao_cache,
                                         p3_audio.ao_silence,
                                         (size_t)len, p3_ao_now_ns(),
                                         p3_ao_bytes_per_sec(),
                                         p3_ao_driver_write, NULL);
        pthread_mutex_unlock(&p3_audio.ao_mute_lock);
        return result;
    }
#if !defined(PLATFORM_T32)
    /* vendor T40 / T41 IMP_AO_SendFrame: HPF, AGC, software volume on a
     * copy (#518, #2272) */
    pthread_mutex_lock(&p3_audio.ao_mute_lock);
    if (p3_audio.ao_vgain != 1.0 || p3_audio.ao_hpf_enabled ||
        p3_audio.ao_agc_enabled) {
        int result;

        if ((size_t)len > p3_audio.ao_scaled_size) {
            unsigned char *grown =
                realloc(p3_audio.ao_scaled, (size_t)len);
            if (!grown) {
                pthread_mutex_unlock(&p3_audio.ao_mute_lock);
                return -1;
            }
            p3_audio.ao_scaled = grown;
            p3_audio.ao_scaled_size = (size_t)len;
        }
        memcpy(p3_audio.ao_scaled, data, (size_t)len);
        p3_ao_process_effects((int16_t *)(void *)p3_audio.ao_scaled,
                              len / (int)sizeof(int16_t));
        p3_soft_volume((int16_t *)(void *)p3_audio.ao_scaled,
                       (const int16_t *)(const void *)p3_audio.ao_scaled,
                       len / (int)sizeof(int16_t), p3_audio.ao_vgain);
        result = openimp_ao_cache_submit(&p3_audio.ao_cache,
                                         p3_audio.ao_scaled,
                                         (size_t)len, p3_ao_now_ns(),
                                         p3_ao_bytes_per_sec(),
                                         p3_ao_driver_write, NULL);
        pthread_mutex_unlock(&p3_audio.ao_mute_lock);
        return result;
    }
    pthread_mutex_unlock(&p3_audio.ao_mute_lock);
#endif
    /* cache off (default): straight to the driver as before */
    return openimp_ao_cache_submit(&p3_audio.ao_cache, data,
                                   (size_t)len, p3_ao_now_ns(),
                                   p3_ao_bytes_per_sec(), p3_ao_driver_write,
                                   NULL);
}
#endif /* !PLATFORM_T32 */

/* T40 and T41 IMP_AI/AO_Set/GetDigitalGain (T41 1.2.5 ai.c.o 0x74d0 /
 * ao.c.o 0x444c: the same checks, clamp and ioctls as T40; the volume record
 * carries channel+1, i.e. 1, like OpenIMP's p3_set_volume)
 * (T40 vendor 1.3.1 0xa4508/0xa46e4 and
 * 0xaa168/0xaa3a4): the digital gain is the raw codec register value
 * 0..255 (0.5 dB steps; the header: -97..30 dB), clamped like the vendor.
 * AI: device < 2 and channel 0 (-1), ioctl AMIC_AI_SET_VOLUME (0x400c505b,
 * __ai_dev_set_dgain); AO: device 0, AO enabled, channel 0 (-1), ioctl
 * AMIC_SPK_SET_VOLUME (0x400c5059, __ao_dev_set_dgain).  As in the vendor a
 * failing ioctl is only logged: the value is kept and 0 returned.  Get
 * answers the kept value (no ioctl).  Note: OpenIMP's IMP_AI_SetVol /
 * IMP_AO_SetVol program the same registers (mapped from the IMP volume
 * scale), so the call made last wins. */
int IMP_AI_SetDigitalGain(int device, int channel, int dgain)
{
    if (device >= 2 || channel > 0)
        return -1;
    if (dgain < 0)
        dgain = 0;
    else if (dgain > 255)
        dgain = 255;
    if (p3_set_volume(AMIC_AI_SET_VOLUME, 0, dgain) != 0)
        IMP_LOG_LIMITED(LOG_ERR, "AI", "IMP_AI_SetDigitalGain: set dgain %d failed", dgain);
    p3_audio.ai_dgain = dgain;
    return 0;
}

int IMP_AI_GetDigitalGain(int device, int channel, int *dgain)
{
    if (device >= 2 || channel > 0 || !dgain)
        return -1;
    *dgain = p3_audio.ai_dgain;
    return 0;
}

int IMP_AO_SetDigitalGain(int device, int channel, int dgain)
{
    if (device > 0 || !p3_audio.ao_enabled || channel != 0)
        return -1;
    if (dgain < 0)
        dgain = 0;
    else if (dgain > 255)
        dgain = 255;
    if (p3_set_volume(AMIC_SPK_SET_VOLUME, 0, dgain) != 0)
        IMP_LOG_LIMITED(LOG_ERR, "AO", "IMP_AO_SetDigitalGain: set dgain %d failed", dgain);
    p3_audio.ao_dgain = dgain;
    return 0;
}

int IMP_AO_GetDigitalGain(int device, int channel, int *dgain)
{
    if (device != 0 || !p3_audio.ao_enabled || channel != 0 || !dgain)
        return -1;
    *dgain = p3_audio.ao_dgain;
    return 0;
}

#if !defined(PLATFORM_T32)
/* vendor T40 1.3.1 / T41 1.2.5 (ao.c.o 0x3cb0): device 0, AO enabled, channel 0, else -1; software
 * volume (p3_volume_factor) applied in IMP_AO_SendFrame, the codec DAC
 * register is not touched.  The old CDGSR mapping (raw = vol + 181, capped at
 * 255) read SetVol(90) back as 74 (#518). */
int IMP_AO_SetVol(int device, int channel, int value)
{
    if (device != 0 || !p3_audio.ao_enabled || channel != 0)
        return -1;
    if (value < -30)
        value = -30;
    else if (value > 120)
        value = 120;
    pthread_mutex_lock(&p3_audio.ao_mute_lock);
    p3_audio.ao_vgain = p3_volume_factor(value);
    p3_audio.ao_volume = value;
    pthread_mutex_unlock(&p3_audio.ao_mute_lock);
    return 0;
}

int IMP_AO_GetVol(int device, int channel, int *value)
{
    if (device != 0 || !p3_audio.ao_enabled || channel != 0 || !value)
        return -1;
    *value = p3_audio.ao_volume;
    return 0;
}

/* vendor T41 1.2.x IMP_AO_SetGain (libimp.so 0xa15bc) / T40 1.3.1 (ao.c.o):
 * device 0, AO enabled, channel 0, else -1; gain clamped to 0..31, sent with
 * __ao_dev_set_gain (0x9d3e4: ioctl 0x400c5058 = AMIC_SPK_SET_GAIN,
 * {1, gain, gain}); a failing ioctl is only logged; the value is kept in the
 * device (+192) and returned 0.  IMP_AO_GetGain (0xa17f8) reads that kept
 * value back and issues no ioctl: the AMIC_SPK_GET_GAIN ioctl does not fill
 * the request, the old read-back returned stack garbage on T41 (#1175). */
int IMP_AO_SetGain(int device, int channel, int value)
{
    if (device != 0 || !p3_audio.ao_enabled || channel != 0)
        return -1;
    if (value < 0)
        value = 0;
    else if (value > 31)
        value = 31;
    if (p3_set_volume(AMIC_SPK_SET_GAIN, 0, value) != 0)
        IMP_LOG_LIMITED(LOG_ERR, "AO", "IMP_AO_SetGain: set gain %d failed", value);
    p3_audio.ao_gain = value;
    return 0;
}

int IMP_AO_GetGain(int device, int channel, int *value)
{
    if (device != 0 || !p3_audio.ao_enabled || channel != 0 || !value)
        return -1;
    *value = p3_audio.ao_gain;
    return 0;
}

/* Software mute as in the vendor T41 libimp: while set, IMP_AO_SendFrame sends
 * silence of the same length. */
int IMP_AO_SetVolMute(int device, int channel, int mute)
{
    if (device != 0 || channel != 0 || (mute != 0 && mute != 1))
        return -1;
    p3_audio.ao_mute = mute;
    return 0;
}

int IMP_AO_ClearChnBuf(int device, int channel)
{
    (void)device;
    if (channel != 0 || p3_audio.fd < 0)
        return -1;
    openimp_ao_cache_drop(&p3_audio.ao_cache);
    p3_ao_hold_reset();
    return ioctl(p3_audio.fd, AMIC_AO_CLEAR_STREAM, 0);   /* vendor: 0 (#681) */
}

int IMP_AO_FlushChnBuf(int device, int channel)
{
    (void)device;
    if (channel != 0 || p3_audio.fd < 0)
        return -1;
    /* the vendor flush plays everything, also what the cache still holds */
    if (openimp_ao_cache_release(&p3_audio.ao_cache, p3_ao_now_ns(),
                                 p3_ao_bytes_per_sec(), p3_ao_driver_write,
                                 NULL) != 0)
        return -1;
    return ioctl(p3_audio.fd, AMIC_AO_SYNC_STREAM, 0);    /* vendor: 0 (#681) */
}

int IMP_AO_PauseChn(int device, int channel)
{
    (void)device;
    if (channel != 0)
        return -1;
    pthread_mutex_lock(&p3_ao_pause_lock);
    p3_audio.ao_paused = 1;
    pthread_mutex_unlock(&p3_ao_pause_lock);
    return 0;
}

int IMP_AO_ResumeChn(int device, int channel)
{
    (void)device;
    if (channel != 0)
        return -1;
    pthread_mutex_lock(&p3_ao_pause_lock);
    p3_audio.ao_paused = 0;
    /* the vendor play thread goes on with the queued frames */
    if (p3_ao_hold.len && p3_audio.ao_channel_enabled)
        (void)p3_ao_send_data(p3_ao_hold.data, (int)p3_ao_hold.len);
    openimp_ao_hold_drop(&p3_ao_hold);
    pthread_cond_broadcast(&p3_ao_pause_cond);
    pthread_mutex_unlock(&p3_ao_pause_lock);
    return 0;
}

int IMP_AO_QueryChnStat(int device, int channel, IMPAudioOChnState *status)
{
    (void)device;
    if (channel != 0 || !status)
        return -1;
    memset(status, 0, sizeof(*status));
    status->chnTotalNum = p3_audio.ao_attr.frmNum;
    status->chnFreeNum = p3_audio.ao_attr.frmNum;
    return 0;
}

int IMP_AO_CacheSwitch(int device, int channel, int enable)
{
    if (device != 0 || channel != 0)
        return -1;
    /* vendor: any value is stored (non-zero = on); before the AO device is
     * enabled there is no channel state yet and the call only logs */
    if (!p3_audio.ao_enabled || p3_audio.fd < 0)
        return 0;
    return openimp_ao_cache_set(&p3_audio.ao_cache, enable, p3_ao_now_ns(),
                                p3_ao_bytes_per_sec(), p3_ao_driver_write,
                                NULL) == 0 ? 0 : -1;
}

int IMP_AO_Soft_Mute(int device, int channel)
{
    return IMP_AO_SetVolMute(device, channel, 1);
}

int IMP_AO_Soft_UNMute(int device, int channel)
{
    return IMP_AO_SetVolMute(device, channel, 0);
}

/* AO effects (#2272): own state, not the AI one.  Vendor T41 1.2.5 ao.c.o
 * (T40 1.3.1 the same at other addresses):
 * - IMP_AO_SetHpfCoFrequency 0x1a88: AO device not enabled -> log, 0, value
 *   not kept; else kept (any value), 0.
 * - IMP_AO_EnableHpf 0x17d8: cut-off < 0 or samplerate < cut-off -> -1;
 *   library/symbol failure -> -1; filter set up; AO device not enabled ->
 *   log and 0 without switching it on; else on, 0.
 * - IMP_AO_DisableHpf 0x1b14: off (vendor: only while the device is
 *   enabled), no hpf_free, 0.
 * - IMP_AO_EnableAgc 0x1344: create, samplerate 8000 -> 80-sample blocks,
 *   16000/32000/48000 -> 160, others -> -1; set_config(h, 0, 255,
 *   ao_agc_mode, rate, {target, gain, limiter 1}) != 0 -> -1; AO device not
 *   enabled -> log and 0 without switching it on; else on, 0.
 * - IMP_AO_DisableAgc 0x1674: no handle -> 0; else free, off, 0.
 * - IMP_AO_SendFrame 0x2808: on its copy of the frame _ao_HPF_Filter
 *   (0x10a4), then _ao_Agc_Process (0x1174, in place), then the volume. */
#define P3_AO_LOG(...) IMP_LOG_LIMITED(LOG_WARNING, "AO", __VA_ARGS__)

static void p3_ao_process_effects(int16_t *samples, int count)
{
    int offset, block = p3_audio.ao_agc_block;

    /* the whole frame in one call, as on the AI side: the vendor
     * _ao_HPF_Filter steps 160 BYTES per 160-sample block (overlapping
     * halves, the frame tail unfiltered) */
    if (p3_audio.ao_hpf_enabled)
        p3_audio.hpf_process(p3_audio.ao_hpf_state, samples, count);
    /* 32/48 kHz: the vendor feeds 160-sample blocks the WebRTC AGC rejects
     * and SendFrame fails; OpenIMP plays such frames without the AGC */
    if (p3_audio.ao_agc_enabled && p3_audio.ao_agc && block > 0 &&
        p3_audio.ao_agc_rate <= 16000) {
        for (offset = 0; offset + block <= count; offset += block) {
            const int16_t *inputs[1] = { samples + offset };
            int16_t *outputs[1] = { samples + offset };
            int32_t output_level = 0;
            uint8_t saturated = 0;

            (void)p3_audio.agc_process(p3_audio.ao_agc, inputs, 1,
                                       (size_t)block, outputs, 127,
                                       &output_level, 0, &saturated);
        }
    }
}

int IMP_AO_EnableHpf(IMPAudioIOAttr *attribute)
{
    int cutoff = p3_audio.ao_hpf_cutoff;

    if (!attribute || cutoff < 0 ||
        (unsigned int)attribute->samplerate < (unsigned int)cutoff ||
        p3_effects_load() != 0)
        return -1;
    pthread_mutex_lock(&p3_audio.ao_mute_lock);
    p3_hpf_setup(p3_audio.ao_hpf_state, p3_audio.ao_hpf_coefficients,
                 attribute->samplerate, cutoff);
    if (p3_audio.ao_enabled)
        p3_audio.ao_hpf_enabled = 1;
    pthread_mutex_unlock(&p3_audio.ao_mute_lock);
    if (!p3_audio.ao_enabled)
        P3_AO_LOG("IMP_AO_EnableHpf: Ao device is no enabled.");
    return 0;
}

int IMP_AO_DisableHpf(void)
{
    pthread_mutex_lock(&p3_audio.ao_mute_lock);
    p3_audio.ao_hpf_enabled = 0;
    pthread_mutex_unlock(&p3_audio.ao_mute_lock);
    return 0;
}

int IMP_AO_SetHpfCoFrequency(int frequency)
{
    if (!p3_audio.ao_enabled) {
        P3_AO_LOG("IMP_AO_SetHpfCoFrequency: Ao device is no enabled.");
        return 0;
    }
    p3_audio.ao_hpf_cutoff = frequency;
    return 0;
}

int IMP_AO_EnableAgc(IMPAudioIOAttr *attribute, IMPAudioAgcConfig configuration)
{
    P3WebRtcAgcConfig config;
    int block, rate;

    if (!attribute || p3_effects_load() != 0)
        return -1;
    rate = attribute->samplerate;
    pthread_mutex_lock(&p3_audio.ao_mute_lock);
    if (!p3_audio.ao_agc)
        p3_audio.ao_agc = p3_audio.agc_create();
    if (!p3_audio.ao_agc)
        goto fail;
    if (rate == 8000)
        block = 80;
    else if (rate == 16000 || rate == 32000 || rate == 48000)
        block = 160;
    else
        goto fail;
    config.target_level_dbfs = (int16_t)configuration.TargetLevelDbfs;
    config.compression_gain_db = (int16_t)configuration.CompressionGaindB;
    config.limiter_enable = 1;
    if (p3_audio.agc_set_config(p3_audio.ao_agc, 0, 255,
                                p3_audio.ao_agc_mode ? p3_audio.ao_agc_mode : 2,
                                rate, config) != 0)
        goto fail;
    p3_audio.ao_agc_rate = rate;
    p3_audio.ao_agc_block = block;
    if (p3_audio.ao_enabled)
        p3_audio.ao_agc_enabled = 1;
    pthread_mutex_unlock(&p3_audio.ao_mute_lock);
    if (!p3_audio.ao_enabled)
        P3_AO_LOG("IMP_AO_EnableAgc: Ao device is no enabled.");
    return 0;
fail:
    pthread_mutex_unlock(&p3_audio.ao_mute_lock);
    return -1;
}

int IMP_AO_DisableAgc(void)
{
    pthread_mutex_lock(&p3_audio.ao_mute_lock);
    if (p3_audio.ao_agc)
        p3_audio.agc_free(p3_audio.ao_agc);
    p3_audio.ao_agc = NULL;
    p3_audio.ao_agc_enabled = 0;
    pthread_mutex_unlock(&p3_audio.ao_mute_lock);
    return 0;
}
#endif /* !PLATFORM_T32 */

/* ---- T41 1.2.6 audio extras -------------------------------------------- */

/* hooks for src/t23/openimp_t23_audio_ext.c (IMP_A[IO]_EnableAlgo and
 * IMP_AI_EnableHs, shared with T23): the webrtc_profile.ini directory and the
 * AGC mode it names.  AO and AI keep their own mode (vendor ao_agc_mode). */
const char *openimp_t23_audio_profile(void);
const char *openimp_t23_audio_profile(void)
{
    return p3_audio.aec_profile[0] ? p3_audio.aec_profile : NULL;
}

void openimp_audio_set_ao_agc_mode(int mode);
void openimp_audio_set_ao_agc_mode(int mode)
{
    p3_audio.ao_agc_mode = mode;
}

void openimp_p3_set_ai_agc_mode(int mode);
void openimp_p3_set_ai_agc_mode(int mode)
{
    p3_audio.agc_mode = mode;
}

#if defined(PLATFORM_T41) || defined(PLATFORM_T32)
/* T41 1.2.6 IMP_AI_EnableGetRaw / DisableGetRaw (0x97e74 / 0x97fd0):
 * device >= 2 or channel > 0 is -1, else a per-channel flag; no other
 * state is checked.  IMP_AI_GetFrameAndRaw (0x9868c): device >= 2,
 * channel > 0, device or channel not enabled, raw not enabled: -1; else the
 * frame as GetFrame and the same capture before the effects.  One
 * IMP_AI_ReleaseFrame of frm releases both. */
int IMP_AI_EnableGetRaw(int device, int channel)
{
    if (device >= 2 || channel > 0)
        return -1;
    p3_audio.raw_enabled = 1;
    return 0;
}

int IMP_AI_DisableGetRaw(int device, int channel)
{
    if (device >= 2 || channel > 0)
        return -1;
    p3_audio.raw_enabled = 0;
    return 0;
}

int IMP_AI_GetFrameAndRaw(int device, int channel, IMPAudioFrame *frame,
                          IMPAudioFrame *raw, IMPBlock block)
{
    if (device >= 2 || channel > 0 || !p3_audio.ai_enabled ||
        !p3_audio.ai_channel_enabled || !frame || !raw)
        return -1;
    if (!p3_audio.raw_enabled) {
        IMP_LOG_LIMITED(LOG_ERR, "AI", "%s: call IMP_AI_EnableGetRaw first",
                        __func__);
        return -1;
    }
    return p3_ai_get_frame(channel, frame, raw, block);
}

/* T41 1.2.6 IMP_Audio_Select_Codec (0x9c6bc): device >= 2, channel > 0,
 * device or channel not enabled: -1; else ioctl 0x4004504a (_IOW('P', 74,
 * int)) with SELECT_INTERNAL (0) / SELECT_EXTERNAL (1); a failing ioctl is
 * -1. */
#define AMIC_SELECT_CODEC P3_SIOR(74, int)
_Static_assert(AMIC_SELECT_CODEC == 0x4004504aUL,
               "T41 select-codec ioctl mismatch");

int IMP_Audio_Select_Codec(int device, int channel, int codec)
{
    if (device >= 2 || channel > 0 || !p3_audio.ai_enabled ||
        !p3_audio.ai_channel_enabled || p3_audio.fd < 0)
        return -1;
    if (ioctl(p3_audio.fd, AMIC_SELECT_CODEC, &codec) != 0) {
        IMP_LOG_LIMITED(LOG_ERR, "AI", "%s: select codec %d failed",
                        __func__, codec);
        return -1;
    }
    return 0;
}
#endif

#if defined(PLATFORM_T32)
/* T32 2.x vendor semantics (#329): software volume, AO queue and play
 * thread, algorithm order, LPF, DRC/EQ, AO effects */
#include "../t32/openimp_t32_audio2x.inc"
#endif

/* AEC and reference frames, all P3 SoCs (T32/T33 #712, T40/T41 #1930) */
#include "openimp_p3_aec.inc"
