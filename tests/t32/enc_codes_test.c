/* #2266 #2267 #2268 (review E3-19 / E3-20 / E3-21): return codes of the T32 / T33 encoder channel calls, table
 * (call, condition) -> code from vendor T33 2.0.2.1 / T32 2.2.0 imp_encoder.c (lui 0x8004 sites, see the issues),
 * and the PollingStream(chn, 0) wait without limit that StopRecvPic / DestroyChn still end.  The real encoder core
 * over the stub layer of enc_lock_layer.c / enc_lock_stubs.c. */
#define _GNU_SOURCE
#include <pthread.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <sys/syscall.h>
#include <unistd.h>

#include "imp/imp_encoder.h"

#define E_CHN     ((int)0x80040001)
#define E_PARAM   ((int)0x80040002)
#define E_NOCHN   ((int)0x80040008)
#define E_NULL    ((int)0x80040010)
#define E_NOBUF   ((int)0x80040400)
#define E_TIMEOUT ((int)0x80044000)

static int fails, rows;

static void expect(const char *call, const char *cond, int got, int want)
{
    rows++;
    if (got == want)
        return;
    fails++;
    printf("enc_codes: FAIL %-28s %-26s got 0x%08x want 0x%08x\n", call, cond, (unsigned)got, (unsigned)want);
}

static double now_ms(void)
{
    struct timespec t;

    clock_gettime(CLOCK_MONOTONIC, &t);
    return t.tv_sec * 1e3 + t.tv_nsec / 1e6;
}

static void sleep_ms(int ms)
{
    struct timespec t = { ms / 1000, (ms % 1000) * 1000000L };

    nanosleep(&t, NULL);
}

/* ---- a blocked waiter in its own thread ------------------------------------------------------------------ */
struct waiter {
    pthread_t t;
    int kind;                           /* 0 PollingStream(chn, 0), 1 GetStream(chn, block 1) */
    int chn;
    volatile int done, rc, tid;
};

static void *waiter_run(void *arg)
{
    struct waiter *w = arg;
    IMPEncoderStream s;

    __atomic_store_n(&w->tid, (int)syscall(SYS_gettid), __ATOMIC_SEQ_CST);
    w->rc = w->kind ? IMP_Encoder_GetStream(w->chn, &s, 1) : IMP_Encoder_PollingStream(w->chn, 0);
    __atomic_store_n(&w->done, 1, __ATOMIC_SEQ_CST);
    return NULL;
}

static void waiter_start(struct waiter *w, int kind, int chn)
{
    memset(w, 0, sizeof(*w));
    w->kind = kind;
    w->chn = chn;
    pthread_create(&w->t, NULL, waiter_run, w);
}

/* the waiter thread sleeps (state S: in the condition wait, nothing else in the call sleeps); a host under load
 * may start it late, and an end call before the wait would be missed (the vendor would wait for ever too) */
static int waiter_sleeping(const struct waiter *w)
{
    char path[64], buf[256], *p;
    FILE *f;
    size_t n;

    if (!w->tid)
        return 0;
    snprintf(path, sizeof(path), "/proc/self/task/%d/stat", w->tid);
    f = fopen(path, "r");
    if (!f)
        return 0;
    n = fread(buf, 1, sizeof(buf) - 1, f);
    fclose(f);
    buf[n] = 0;
    p = strrchr(buf, ')');
    return p && p[1] == ' ' && p[2] == 'S';
}

static void *stop_run(void *arg)
{
    struct waiter *w = arg;

    w->rc = IMP_Encoder_StopRecvPic(w->chn);
    __atomic_store_n(&w->done, 1, __ATOMIC_SEQ_CST);
    return NULL;
}

/* a waiter that is cancelled keeps no lock: StopRecvPic still returns (the vendor waits in sem_wait without a lock) */
static void cancel_check(int kind, const char *call)
{
    struct waiter w, s;
    int i;

    waiter_start(&w, kind, 0);
    for (i = 0; i < 100 && !waiter_sleeping(&w); i++)
        sleep_ms(100);
    pthread_cancel(w.t);
    pthread_join(w.t, NULL);
    memset(&s, 0, sizeof(s));
    pthread_create(&s.t, NULL, stop_run, &s);
    for (i = 0; i < 50 && !s.done; i++)
        sleep_ms(100);
    rows++;
    if (!s.done) {
        printf("enc_codes: FAIL %s cancelled: StopRecvPic hangs\n", call);
        _exit(1);
    }
    pthread_join(s.t, NULL);
    expect("StartRecvPic", "again", IMP_Encoder_StartRecvPic(0), 0);
}

/* the waiter must still wait after 300 ms, then end within 5 s of `end` with `want` */
static void waiter_check(struct waiter *w, const char *call, const char *cond, int (*end)(int), int end_want,
                         int want)
{
    int i;

    for (i = 0; i < 100 && !waiter_sleeping(w) && !w->done; i++)
        sleep_ms(100);
    sleep_ms(300);
    rows++;
    if (w->done) {
        fails++;
        printf("enc_codes: FAIL %-28s %-26s returned 0x%08x at once (must wait without limit)\n", call, cond,
               (unsigned)w->rc);
    }
    expect(call, "the call that ends it", end(w->chn), end_want);
    for (i = 0; i < 50 && !w->done; i++)
        sleep_ms(100);
    if (!w->done) {
        printf("enc_codes: FAIL %-28s %-26s still waiting 5 s after the end call (hang)\n", call, cond);
        fflush(stdout);
        _exit(1);
    }
    pthread_join(w->t, NULL);
    expect(call, cond, w->rc, want);
}

static int setup_fail(const char *what)
{
    fprintf(stderr, "enc_codes: channel setup failed at %s\n", what);
    return 2;
}

int main(void)
{
    IMPEncoderChnAttr a, ga;
    IMPEncoderStream s;
    IMPEncoderCHNStat st;
    IMPEncoderPack fake;
    IMPPayloadType pt;
    struct waiter w;
    double t0;
    int cnt, bad[] = { 16, -1 }, i;

    memset(&s, 0, sizeof(s));

    memset(&a, 0, sizeof(a));
    if (IMP_Encoder_SetDefaultParam(&a, IMP_ENC_PROFILE_AVC_MAIN, IMP_ENC_RC_MODE_FIXQP, 640, 360, 25, 1, 50, 2,
                                    30, 1000) != 0)
        return setup_fail("SetDefaultParam");
    if (IMP_Encoder_CreateGroup(0) != 0)
        return setup_fail("CreateGroup");
    if (IMP_Encoder_CreateChn(0, &a) != 0 || IMP_Encoder_CreateChn(1, &a) != 0)
        return setup_fail("CreateChn");
    if (IMP_Encoder_RegisterChn(0, 0) != 0)
        return setup_fail("RegisterChn");
    if (IMP_Encoder_StartRecvPic(0) != 0)
        return setup_fail("StartRecvPic");

    /* channel out of range (16: vendor slti a0,16; -1: ours, the vendor indexes before its table) */
    for (i = 0; i < 2; i++) {
        int c = bad[i];
        const char *cd = c < 0 ? "chn -1" : "chn 16";

        expect("Query", cd, IMP_Encoder_Query(c, &st), E_CHN);
        expect("GetStream", cd, IMP_Encoder_GetStream(c, &s, 0), E_CHN);
        expect("ReleaseStream", cd, IMP_Encoder_ReleaseStream(c, &s), E_CHN);
        expect("PollingStream", cd, IMP_Encoder_PollingStream(c, 10), E_CHN);
        expect("FlushStream", cd, IMP_Encoder_FlushStream(c), E_CHN);
        expect("StopRecvPic", cd, IMP_Encoder_StopRecvPic(c), E_CHN);
        expect("StartRecvPic", cd, IMP_Encoder_StartRecvPic(c), E_CHN);
        expect("DestroyChn", cd, IMP_Encoder_DestroyChn(c), E_CHN);
        expect("GetFd", cd, IMP_Encoder_GetFd(c), E_CHN);
        expect("RequestIDR", cd, IMP_Encoder_RequestIDR(c), E_CHN);
        expect("RegisterChn(0, c)", cd, IMP_Encoder_RegisterChn(0, c), E_CHN);
        expect("UnRegisterChn", cd, IMP_Encoder_UnRegisterChn(c), E_CHN);
        expect("GetChnAttr", cd, IMP_Encoder_GetChnAttr(c, &ga), E_CHN);
        expect("GetChnAttr(NULL)", cd, IMP_Encoder_GetChnAttr(c, NULL), E_CHN);
        expect("GetChnEncType", cd, IMP_Encoder_GetChnEncType(c, &pt), E_CHN);
        expect("GetMaxStreamCnt", cd, IMP_Encoder_GetMaxStreamCnt(c, &cnt), E_CHN);
        expect("GetMaxStreamCnt(NULL)", cd, IMP_Encoder_GetMaxStreamCnt(c, NULL), E_CHN);
    }
    /* channel not created: 3 (inside our table) and 12 (vendor range, beyond our table) */
    for (i = 3; i <= 12; i += 9) {
        const char *cd = i == 3 ? "chn 3 not created" : "chn 12 not created";

        expect("Query", cd, IMP_Encoder_Query(i, &st), E_NOCHN);
        expect("Query(NULL)", cd, IMP_Encoder_Query(i, NULL), E_NOCHN);
        expect("GetStream", cd, IMP_Encoder_GetStream(i, &s, 0), E_NOCHN);
        expect("GetStream(NULL)", cd, IMP_Encoder_GetStream(i, NULL, 0), E_NOCHN);
        expect("ReleaseStream", cd, IMP_Encoder_ReleaseStream(i, &s), E_NOCHN);
        expect("PollingStream", cd, IMP_Encoder_PollingStream(i, 10), E_NOCHN);
        expect("FlushStream", cd, IMP_Encoder_FlushStream(i), E_NOCHN);
        expect("StopRecvPic", cd, IMP_Encoder_StopRecvPic(i), E_NOCHN);
        expect("StartRecvPic", cd, IMP_Encoder_StartRecvPic(i), E_NOCHN);
        expect("DestroyChn", cd, IMP_Encoder_DestroyChn(i), E_NOCHN);
        expect("GetFd", cd, IMP_Encoder_GetFd(i), E_NOCHN);
        expect("RequestIDR", cd, IMP_Encoder_RequestIDR(i), E_NOCHN);
        expect("RegisterChn(0, c)", cd, IMP_Encoder_RegisterChn(0, i), E_NOCHN);
        expect("UnRegisterChn", cd, IMP_Encoder_UnRegisterChn(i), E_NOCHN);
        expect("GetChnAttr", cd, IMP_Encoder_GetChnAttr(i, &ga), E_NOCHN);
        expect("GetChnAttr(NULL)", cd, IMP_Encoder_GetChnAttr(i, NULL), E_NOCHN);
        expect("GetChnEncType", cd, IMP_Encoder_GetChnEncType(i, &pt), E_NOCHN);
        expect("GetMaxStreamCnt", cd, IMP_Encoder_GetMaxStreamCnt(i, &cnt), E_NOCHN);
    }
    /* the other refusals */
    expect("RegisterChn", "group 12", IMP_Encoder_RegisterChn(12, 1), E_PARAM);
    expect("RegisterChn", "group -1", IMP_Encoder_RegisterChn(-1, 1), E_PARAM);
    expect("GetChnAttr", "created, attr NULL", IMP_Encoder_GetChnAttr(0, NULL), E_NULL);
    memset(&fake, 0, sizeof(fake));
    memset(&s, 0, sizeof(s));
    s.pack = &fake;
    expect("ReleaseStream", "pack not of the channel", IMP_Encoder_ReleaseStream(0, &s), E_PARAM);
    s.pack = NULL;
    expect("ReleaseStream", "pack NULL", IMP_Encoder_ReleaseStream(0, &s), E_PARAM);
    expect("GetStream", "block 0, no stream", IMP_Encoder_GetStream(0, &s, 0), E_NOBUF);
    expect("PollingStream", "started, 50 ms, no stream", IMP_Encoder_PollingStream(0, 50), E_TIMEOUT);
    /* the good path still answers 0 */
    expect("Query", "created", IMP_Encoder_Query(0, &st), 0);
    expect("GetChnEncType", "created", IMP_Encoder_GetChnEncType(0, &pt), 0);
    expect("GetMaxStreamCnt", "created", IMP_Encoder_GetMaxStreamCnt(0, &cnt), 0);
    expect("RequestIDR", "created", IMP_Encoder_RequestIDR(0), 0);
    expect("FlushStream", "created", IMP_Encoder_FlushStream(0), 0);
    rows++;
    if (IMP_Encoder_GetFd(0) < 0) {
        fails++;
        printf("enc_codes: FAIL GetFd created: no fd\n");
    }

    /* #2267 (E3-19 b): a created but not registered channel: 0x80040008 at once, not after the timeout */
    t0 = now_ms();
    expect("PollingStream", "not registered, 2000 ms", IMP_Encoder_PollingStream(1, 2000), E_NOCHN);
    rows++;
    if (now_ms() - t0 > 500) {
        fails++;
        printf("enc_codes: FAIL PollingStream not registered waited %.0f ms (vendor: at once)\n", now_ms() - t0);
    }
    /* #2267 (E3-19 a): timeout 0 waits without limit; StopRecvPic / DestroyChn end the wait (beyond vendor) */
    waiter_start(&w, 0, 0);
    waiter_check(&w, "PollingStream(0, 0)", "ended by StopRecvPic", IMP_Encoder_StopRecvPic, 0, E_TIMEOUT);
    expect("StartRecvPic", "again", IMP_Encoder_StartRecvPic(0), 0);
    waiter_start(&w, 1, 0);
    waiter_check(&w, "GetStream(0, block 1)", "ended by StopRecvPic", IMP_Encoder_StopRecvPic, 0, E_NOBUF);
    expect("StartRecvPic", "again", IMP_Encoder_StartRecvPic(0), 0);
    waiter_start(&w, 0, 0);
    waiter_check(&w, "PollingStream(0, 0)", "ended by UnRegisterChn", IMP_Encoder_UnRegisterChn, 0, E_TIMEOUT);
    expect("RegisterChn", "again", IMP_Encoder_RegisterChn(0, 0), 0);
    expect("StartRecvPic", "again", IMP_Encoder_StartRecvPic(0), 0);
    cancel_check(0, "PollingStream(0, 0)");
    cancel_check(1, "GetStream(0, block 1)");
    waiter_start(&w, 0, 0);
    waiter_check(&w, "PollingStream(0, 0)", "ended by DestroyChn", IMP_Encoder_DestroyChn, 0, E_TIMEOUT);
    expect("Query", "after DestroyChn", IMP_Encoder_Query(0, &st), E_NOCHN);
    expect("DestroyChn", "chn 1", IMP_Encoder_DestroyChn(1), 0);

    /* #2301 #2302 (review E3-02 / E3-03): the vendor limits group < 12 (CreateGroup slti a0,12) and channel < 16
     * (CreateChn slti a0,16); SetMaxStreamCnt(15) before CreateChn stays inside the table and is taken */
    expect("SetMaxStreamCnt", "chn 15 not created", IMP_Encoder_SetMaxStreamCnt(15, 3), 0);
    expect("SetMaxStreamCnt", "chn 16", IMP_Encoder_SetMaxStreamCnt(16, 3), E_CHN);
    expect("CreateGroup", "group 11", IMP_Encoder_CreateGroup(11), 0);
    expect("CreateGroup", "group 12", IMP_Encoder_CreateGroup(12), -1);
    expect("CreateChn", "chn 15", IMP_Encoder_CreateChn(15, &a), 0);
    expect("CreateChn", "chn 16", IMP_Encoder_CreateChn(16, &a), -1);
    cnt = 0;
    expect("GetMaxStreamCnt", "chn 15 (set before Create)", IMP_Encoder_GetMaxStreamCnt(15, &cnt), 0);
    expect("GetMaxStreamCnt", "chn 15 count", cnt, 3);
    expect("RegisterChn", "group 11 chn 15", IMP_Encoder_RegisterChn(11, 15), 0);
    expect("StartRecvPic", "chn 15", IMP_Encoder_StartRecvPic(15), 0);
    /* #2330 (review T-01): a GetStream(block 1) reader is woken by DestroyChn, not left on a destroyed condvar */
    waiter_start(&w, 1, 15);
    waiter_check(&w, "GetStream(15, block 1)", "ended by DestroyChn", IMP_Encoder_DestroyChn, 0, E_NOBUF);
    expect("Query", "chn 15 after DestroyChn", IMP_Encoder_Query(15, &st), E_NOCHN);
    expect("DestroyGroup", "group 11", IMP_Encoder_DestroyGroup(11), 0);

    if (fails) {
        printf("enc_codes: FAIL %d of %d rows\n", fails, rows);
        return 1;
    }
    printf("enc_codes: ok (%d rows: channel range / not created / argument codes as vendor, PollingStream 0 waits)\n",
           rows);
    return 0;
}

/* #2298 moved the rate-controller entry points out of enc_lock_stubs.c into enc_lock_test.c (fake controller);
 * this test keeps the old no-op stubs */
#define ENC_CODES_RC_Z(f) int f(void); int f(void) { return 0; }
ENC_CODES_RC_Z(t32_rc_free) ENC_CODES_RC_Z(t32_rc_init) ENC_CODES_RC_Z(t32_rc_readback) ENC_CODES_RC_Z(t32_rc_reconfig)
