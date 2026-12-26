/*
 * #2245 (A-08): the oss2 DMIC read (T30 / T31) has no time limit and does not
 * end on a signal.  A stalled DMA must not block the disable calls for good.
 * The fake /dev/dsp follows xb_snd_dsp.c: DISABLE_DMIC_STREAM finishes the
 * pending read, unless another user keeps the pipe running (other_user).
 */
#include <signal.h>
#include <stdarg.h>
#include <stdio.h>

/* short only while a read is stalled: a loaded host must not look like one */
static int stall_ms = 20000;
#define DMIC_STALL_MS stall_ms
#include "../../src/t31/openimp_t31_dmic.c"

#define FAKE_FD 91
#define BOUND_NS (15LL * 1000 * 1000 * 1000)

static int failures;
#define CHECK(c) do { if (!(c)) { failures++; \
    fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #c); } } while (0)

static pthread_mutex_t fk = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t fk_cond = PTHREAD_COND_INITIALIZER;
static int fk_stall, fk_run, fk_other_user, fk_blocked, fk_served, fk_enables;
static int fk_aec, fk_aec_refused;
static int aec_storage, aec_live, aec_after_free;

int64_t IMP_System_GetTimeStamp(void) { return 1; }

static void *fake_aec_create(int rate, const char *path)
{
    (void)rate; (void)path;
    aec_live++;
    return &aec_storage;
}
static int fake_aec_process(void *handle, void *frame)
{
    (void)frame;
    if (handle != &aec_storage || !aec_live)
        aec_after_free = 1;
    return 0;
}
static int fake_aec_free(void *handle) { (void)handle; aec_live--; return 0; }

int __real_open(const char *path, int flags, ...);
int __wrap_open(const char *path, int flags, ...)
{
    return !strcmp(path, "/dev/dsp") ? FAKE_FD : __real_open(path, flags);
}
int __real_close(int fd);
int __wrap_close(int fd) { return fd == FAKE_FD ? 0 : __real_close(fd); }

int __real_ioctl(int fd, unsigned long request, ...);
int __wrap_ioctl(int fd, unsigned long request, ...)
{
    va_list ap;
    void *arg;
    int ret = 0;

    va_start(ap, request);
    arg = va_arg(ap, void *);
    va_end(ap);
    if (fd != FAKE_FD)
        return __real_ioctl(fd, request, arg);
    if (request == DMIC_GET_STREAM)
        usleep(2000);
    pthread_mutex_lock(&fk);
    if (request == DMIC_EXT_ENABLE_STREAM) {
        fk_run = 1;
        fk_enables++;
    } else if (request == 0x40045071UL) {       /* DISABLE_DMIC_STREAM */
        fk_run = 0;
        pthread_cond_broadcast(&fk_cond);
    } else if (request == DMIC_EXT_ENABLE_AEC || request == DMIC_EXT_DISABLE_AEC) {
        if (!fk_run) {
            fk_aec_refused++;
            ret = -1;
        } else {
            fk_aec += request == DMIC_EXT_ENABLE_AEC ? 1 : -1;
        }
    } else if (request == DMIC_GET_STREAM) {
        if (!fk_run) {
            ret = -1;
        } else {
            DmicStream *st = arg;

            while (fk_stall && (fk_run || fk_other_user)) {
                fk_blocked = 1;
                pthread_cond_wait(&fk_cond, &fk);
            }
            fk_blocked = 0;
            /* the driver writes both user buffers when the read ends */
            memset(st->data, 0x11, st->size);
            if (st->aec)
                memset(st->aec, 0x22, st->size / (uint32_t)dmic.attr.chnCnt);
            fk_served++;
        }
    }
    pthread_mutex_unlock(&fk);
    return ret;
}

static long long now_ns(void)
{
    struct timespec ts;

    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (long long)ts.tv_sec * 1000000000LL + ts.tv_nsec;
}

static void on_alarm(int sig)
{
    static const char msg[] = "FAIL dmic_stall_test: a call never returned (#2245)\n";

    (void)sig;
    (void)!write(2, msg, sizeof(msg) - 1);
    _exit(2);
}

static void stall(int on)
{
    stall_ms = on ? 100 : 20000;
    pthread_mutex_lock(&fk);
    fk_stall = on;
    pthread_cond_broadcast(&fk_cond);
    pthread_mutex_unlock(&fk);
    while (on) {
        int blocked;

        pthread_mutex_lock(&fk);
        blocked = fk_blocked;
        pthread_mutex_unlock(&fk);
        if (blocked)
            break;
        usleep(1000);
    }
}

#define TIMED(call) do { long long t0_ = now_ns(); int r_ = (call); \
    CHECK(r_ == 0); CHECK(now_ns() - t0_ < BOUND_NS); } while (0)

static void start_channel(void)
{
    IMPDmicChnParam prm = { .usrFrmDepth = 3 };
    IMPDmicChnFrame f;

    CHECK(IMP_DMIC_SetChnParam(0, 0, &prm) == 0);
    CHECK(IMP_DMIC_EnableChn(0, 0) == 0);
    CHECK(IMP_DMIC_GetFrame(0, 0, &f, BLOCK) == 0);
    CHECK(IMP_DMIC_ReleaseFrame(0, 0, &f) == 0);
}

int main(void)
{
    IMPDmicAttr attr = { .samplerate = DMIC_SAMPLE_RATE_16000,
                         .bitwidth = DMIC_BIT_WIDTH_16,
                         .soundmode = DMIC_SOUND_MODE_MONO,
                         .frmNum = 4, .numPerFrm = 160, .chnCnt = 1 };
    int enables, i;

    signal(SIGALRM, on_alarm);
    alarm(100);
    dmic.library = &aec_storage;
    dmic.aec_create = fake_aec_create;
    dmic.aec_process = fake_aec_process;
    dmic.aec_free = fake_aec_free;

    CHECK(IMP_DMIC_SetPubAttr(0, &attr) == 0);
    CHECK(IMP_DMIC_Enable(0) == 0);

    /* 1. no stall: the stream stays on over a channel restart */
    start_channel();
    TIMED(IMP_DMIC_DisableChn(0, 0));
    enables = fk_enables;
    start_channel();
    CHECK(fk_enables == enables && fk_run);

    /* 2. stalled read: the stream is switched off, the thread ends, the next
     * EnableChn switches it on again */
    stall(1);
    TIMED(IMP_DMIC_DisableChn(0, 0));
    CHECK(!fk_blocked && !dmic.nodes && !dmic.thread_running);
    stall(0);
    start_channel();
    CHECK(fk_enables == enables + 1);

    /* 3. AEC / ref switched off during a stall: buffer and handle stay with
     * the read, and a new EnableAec takes over once frames flow */
    CHECK(IMP_DMIC_EnableAec(0, 0, 0, 0) == 0);
    usleep(20000);
    stall(1);
    TIMED(IMP_DMIC_DisableAec(0, 0));
    CHECK(dmic.ref && dmic.aec && aec_live == 1);
    CHECK(IMP_DMIC_EnableAec(0, 0, 0, 0) == -1);
    stall(0);
    CHECK(IMP_DMIC_EnableAec(0, 0, 0, 0) == 0);
    CHECK(aec_live == 1);
    CHECK(IMP_DMIC_DisableAec(0, 0) == 0);
    CHECK(!dmic.ref && !dmic.aec && !aec_live);
    CHECK(IMP_DMIC_EnableAecRefFrame(0, 0, 0, 0) == 0);
    usleep(20000);
    stall(1);
    TIMED(IMP_DMIC_DisableAecRefFrame(0, 0, 0, 0));
    CHECK(dmic.ref != NULL);
    stall(0);

    /* 4. AEC on, stall, channel off: the driver's AEC count goes back before
     * the stream is off (it refuses the ioctl afterwards) */
    CHECK(IMP_DMIC_EnableAec(0, 0, 0, 0) == 0);
    stall(1);
    TIMED(IMP_DMIC_DisableChn(0, 0));
    CHECK(fk_aec == 0 && !fk_aec_refused && !aec_live && !dmic.ref);
    stall(0);

    /* 5. another /dev/dsp user keeps the pipe: the read stays pending, its
     * buffers stay allocated, nothing starts a second thread */
    for (i = 0; i < 2; i++) {
        start_channel();
        pthread_mutex_lock(&fk);
        fk_other_user = 1;
        pthread_mutex_unlock(&fk);
        stall(1);
        if (i == 0)
            TIMED(IMP_DMIC_DisableChn(0, 0));
        TIMED(IMP_DMIC_Disable(0));
        CHECK(fk_blocked && dmic.nodes && dmic.storage);
        CHECK(IMP_DMIC_SetPubAttr(0, &attr) == -1);
        CHECK(IMP_DMIC_Enable(0) == 0);
        CHECK(IMP_DMIC_EnableChn(0, 0) == -1);
        pthread_mutex_lock(&fk);
        fk_other_user = 0;
        pthread_mutex_unlock(&fk);
        stall(0);
        while (IMP_DMIC_EnableChn(0, 0) != 0)
            usleep(1000);
        TIMED(IMP_DMIC_DisableChn(0, 0));
    }
    TIMED(IMP_DMIC_Disable(0));
    CHECK(IMP_DMIC_SetPubAttr(0, &attr) == 0);
    CHECK(!aec_after_free && !dmic.nodes);

    if (failures)
        return 1;
    printf("dmic-stall: OK (%d reads)\n", fk_served);
    return 0;
}
