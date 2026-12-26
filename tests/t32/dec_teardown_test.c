/* #2345 (review S2-06 / S2-11): the T32 IMP_Decoder channel under threads. The real
 * src/t32/openimp_t32_decoder.c with a fake VPU:
 *  - DestroyChn ends a PollingFrame / SendStreamTimeout of another thread and waits for it
 *    before the locks and nodes go,
 *  - the timeouts do not follow a step of the wall clock,
 *  - Send / Polling / GetFrame / ReleaseFrame against DestroyChn / CreateChn cycles. */
#include "../../src/t32/openimp_t32_decoder.c"

#include <stdio.h>

static int fails;
#define CHECK(c, ...) do { if (!(c)) { fails++; printf("FAIL line %d: ", __LINE__); printf(__VA_ARGS__); printf("\n"); } } while (0)

static int wall_back;
int __real_clock_gettime(clockid_t id, struct timespec *t);
int __wrap_clock_gettime(clockid_t id, struct timespec *t)
{
    int rc = __real_clock_gettime(id, t);

    if (id == CLOCK_REALTIME)
        t->tv_sec -= __atomic_load_n(&wall_back, __ATOMIC_RELAXED);
    return rc;
}

int openimp_log_level = 0;
void imp_log_emit(int prio, const char *tag, const char *fmt, ...) { (void)prio; (void)tag; (void)fmt; }
int OpenIMP_T32_VpuOpen(void) { return 0; }
void OpenIMP_T32_VpuClose(void) { }
int OpenIMP_T32_VpuRequest(T32VpuChannel *c, uint32_t dir) { (void)dir; c->requested = 1; return 0; }
int OpenIMP_T32_VpuRelease(T32VpuChannel *c) { c->requested = 0; return 0; }
int OpenIMP_T32_VpuFlush(const void *va, uint32_t len, uint32_t dir) { (void)va; (void)len; (void)dir; return 0; }
int OpenIMP_T32_VpuRun(T32VpuChannel *c, uint32_t id, uint32_t pa, T32VpuResult *r)
{
    (void)c; (void)id; (void)pa;
    memset(r, 0, sizeof(*r));
    return 0;
}
int OpenIMP_T32_VpuBufAlloc(T32VpuBuf *b, uint32_t size, const char *tag)
{
    (void)tag;
    b->size = size;                 /* no address: DecParse / BuildJob are stubs */
    return 0;
}
void OpenIMP_T32_VpuBufFree(T32VpuBuf *b) { memset(b, 0, sizeof(*b)); }
int OpenIMP_T32_DecParse(const uint8_t *p, uint32_t len, T32DecHeader *h, uint8_t *scan, uint32_t max)
{
    (void)p; (void)len; (void)scan; (void)max;
    memset(h, 0, sizeof(*h));
    h->sof = h->sos = 1;
    h->width = 256;
    h->height = 16;
    return 0;
}
void OpenIMP_T32_DecBuildJob(T32IocJpegDecRegInfo *j, const T32DecHeader *h, uint32_t w, uint32_t hgt,
                             uint32_t mode, uint32_t out_pa, uint32_t scan_pa)
{
    (void)j; (void)h; (void)w; (void)hgt; (void)mode; (void)out_pa; (void)scan_pa;
}

static long now_ms(void)
{
    struct timespec t;

    __real_clock_gettime(CLOCK_MONOTONIC, &t);
    return t.tv_sec * 1000L + t.tv_nsec / 1000000L;
}

static uint8_t jpg[64];
static T32DecoderStream st = { sizeof(jpg), jpg, 5 };
static int go, stop;

static void *poller(void *arg)
{
    (void)arg;
    __atomic_store_n(&go, 1, __ATOMIC_SEQ_CST);
    return (void *)(intptr_t)IMP_Decoder_PollingFrame(0, 3000);
}

static void *user(void *arg)
{
    IMPFrameInfo *f;

    (void)arg;
    while (!__atomic_load_n(&stop, __ATOMIC_RELAXED)) {
        (void)IMP_Decoder_SendStreamTimeout(0, &st, 2);
        if (IMP_Decoder_PollingFrame(0, 2) == 0 && IMP_Decoder_GetFrame(0, &f) == 0)
            (void)IMP_Decoder_ReleaseFrame(0, f);
    }
    return NULL;
}

int main(void)
{
    T32DecoderChnAttr a = { PT_JPEG, 256, 16, PIX_FMT_BAYER_RGGB8, 2, 1000, 1 };
    pthread_t th[3];
    IMPFrameInfo *f = NULL;
    void *rc;
    long t0;
    int i;

    CHECK(IMP_Decoder_PollingFrame(0, 0) == -1, "polling before create");
    CHECK(IMP_Decoder_CreateChn(0, &a) == 0, "create");
    CHECK(IMP_Decoder_StartRecvPic(0) == 0, "start");
    CHECK(IMP_Decoder_SendStreamTimeout(0, &st, 100) == 0, "send");
    CHECK(IMP_Decoder_PollingFrame(0, 3000) == 0, "polling");
    CHECK(IMP_Decoder_GetFrame(0, &f) == 0 && f && f->timeStamp == 5, "get");
    CHECK(IMP_Decoder_ReleaseFrame(0, f) == 0, "release");
    CHECK(IMP_Decoder_ReleaseFrame(0, f) == -1, "second release");

    __atomic_store_n(&wall_back, 3600, __ATOMIC_RELAXED);
    t0 = now_ms();
    CHECK(IMP_Decoder_PollingFrame(0, 100) == -1, "polling without a frame");
    CHECK(now_ms() - t0 >= 90, "clock step: polling waited %ld ms", now_ms() - t0);
    __atomic_store_n(&wall_back, 0, __ATOMIC_RELAXED);

    pthread_create(&th[0], NULL, poller, NULL);
    while (!__atomic_load_n(&go, __ATOMIC_SEQ_CST))
        usleep(200);
    usleep(20000);
    t0 = now_ms();
    CHECK(IMP_Decoder_DestroyChn(0) == 0, "destroy under a poller");
    pthread_join(th[0], &rc);
    CHECK((intptr_t)rc == -1 && now_ms() - t0 < 2000, "poller: rc %d after %ld ms", (int)(intptr_t)rc,
          now_ms() - t0);
    CHECK(IMP_Decoder_DestroyChn(0) == -1, "second destroy");
    if (fails)
        return 1;                   /* the channel is gone under a sleeper: no stress run */

    for (i = 0; i < 3; i++)
        pthread_create(&th[i], NULL, user, NULL);
    for (i = 0; i < 60; i++) {
        CHECK(IMP_Decoder_CreateChn(0, &a) == 0, "cycle create");
        IMP_Decoder_StartRecvPic(0);
        usleep(2000);
        CHECK(IMP_Decoder_DestroyChn(0) == 0, "cycle destroy");
    }
    __atomic_store_n(&stop, 1, __ATOMIC_RELAXED);
    for (i = 0; i < 3; i++)
        pthread_join(th[i], NULL);
    if (fails)
        return 1;
    puts("T32 decoder teardown / clock: ok");
    return 0;
}
