/* T32 / T33 FrameSource PM state (#2307, #2332): host test of the real openimp_t32_fs.c with a fake framechan.
 *
 * Vendor T32 2.2.0 (framesource_tseries.c.o) and T33 2.0.2.1 keep one channel state word (+52):
 * EnableChn 2, PM_Suspend demands 2 and stores 3, PM_Resume demands 3 (else 0x80011000) and stores 2,
 * DisableChn demands 2 (else 0x80010040).  The old OpenIMP code let DisableChn of a suspended channel
 * cancel + join the thread PM_Suspend had joined already, and kept `suspended` over Disable / Enable,
 * so a later PM_Resume started a second frame thread on the running channel.
 *
 * pthread_create / cancel / join are wrapped: a cancel or join of a thread id that is not live (already
 * joined) is counted instead of done (it is undefined behaviour in NPTL).
 *
 * #2332: a held frame is queued again when it is released, also while the channel is suspended (vendor
 * VBMUnLockFrame -> release_Frame -> QBUF, no look at the state word), and PM_Resume itself queues nothing. */
#define _GNU_SOURCE
#include <assert.h>
#include <errno.h>
#include <fcntl.h>
#include <pthread.h>
#include <sched.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <unistd.h>

#include <imp/imp_common.h>
#include <imp/imp_system.h>
#include <imp/imp_framesource.h>
#include "dma_alloc.h"
#include "t32/openimp_t32_ioctl.h"
#include "../fake_rmem.h"

/* ---- thread bookkeeping --------------------------------------------------- */
#define MAXT 32
static pthread_mutex_t tl = PTHREAD_MUTEX_INITIALIZER;
static pthread_t live[MAXT];
static int nlive, bad_cancel, bad_join;

static int t_find(pthread_t t)
{
    int i;

    for (i = 0; i < nlive; i++)
        if (pthread_equal(live[i], t))
            return i;
    return -1;
}

static int t_create(pthread_t *t, const pthread_attr_t *a, void *(*fn)(void *), void *arg)
{
    int rc = pthread_create(t, a, fn, arg);

    if (rc == 0) {
        pthread_mutex_lock(&tl);
        assert(nlive < MAXT);
        live[nlive++] = *t;
        pthread_mutex_unlock(&tl);
    }
    return rc;
}

static int t_cancel(pthread_t t)
{
    int ok;

    pthread_mutex_lock(&tl);
    ok = t_find(t) >= 0;
    if (!ok)
        bad_cancel++;
    pthread_mutex_unlock(&tl);
    return ok ? pthread_cancel(t) : ESRCH;
}

static void (*join_hook)(void);         /* what a second thread does while the first one joins */

static int t_join(pthread_t t, void **ret)
{
    void (*hook)(void) = join_hook;
    int i, rc;

    join_hook = NULL;
    if (hook)
        hook();

    pthread_mutex_lock(&tl);
    i = t_find(t);
    if (i < 0)
        bad_join++;
    pthread_mutex_unlock(&tl);
    if (i < 0)
        return ESRCH;
    rc = pthread_join(t, ret);
    pthread_mutex_lock(&tl);
    i = t_find(t);
    live[i] = live[--nlive];
    pthread_mutex_unlock(&tl);
    return rc;
}

static int n_live(void)
{
    int n;

    pthread_mutex_lock(&tl);
    n = nlive;
    pthread_mutex_unlock(&tl);
    return n;
}

/* ---- fake framechan: hands out a queued buffer for every frame in `due` ------ */
static pthread_mutex_t dl = PTHREAD_MUTEX_INITIALIZER;
static T32IocBuffer dq[8];
static int dq_queued[8], due, qbufs;
static T32IocFrameFormat drv_fmt;       /* GET / SET_FRAME_FORMAT, #2449 */
static int fmt_sets;

static int fake_ioctl(int fd, unsigned long req, void *arg)
{
    T32IocBuffer *q = arg;
    int i, rc = 0;

    (void)fd;
    if (req == OI_T32_IOC_LISTEN_BUF) {
        usleep(2000);                   /* a listen timeout without a frame */
        *(int32_t *)arg = __atomic_load_n(&due, __ATOMIC_SEQ_CST) > 0;
    } else if (req == OI_T32_IOC_GET_FRAME_FORMAT) {
        *(T32IocFrameFormat *)arg = drv_fmt;        /* the driver keeps the format, image size 0 */
        ((T32IocFrameFormat *)arg)->sizeimage = 0;
    } else if (req == OI_T32_IOC_SET_FRAME_FORMAT) {
        drv_fmt = *(T32IocFrameFormat *)arg;
        fmt_sets++;
    } else if (req == OI_T32_IOC_QBUF) {
        assert(q->index < 8);
        pthread_mutex_lock(&dl);
        dq[q->index] = *q;
        dq_queued[q->index] = 1;
        qbufs++;
        pthread_mutex_unlock(&dl);
    } else if (req == OI_T32_IOC_DQBUF) {
        pthread_mutex_lock(&dl);
        for (i = 0; i < 8 && !dq_queued[i]; i++)
            ;
        if (due > 0 && i < 8) {
            due--;
            dq_queued[i] = 0;
            *q = dq[i];
        } else {
            errno = EAGAIN;
            rc = -1;
        }
        pthread_mutex_unlock(&dl);
    }
    return rc;
}

static int n_qbufs(void)
{
    int n;

    pthread_mutex_lock(&dl);
    n = qbufs;
    pthread_mutex_unlock(&dl);
    return n;
}

static int n_queued(void)
{
    int i, n = 0;

    pthread_mutex_lock(&dl);
    for (i = 0; i < 8; i++)
        n += dq_queued[i];
    pthread_mutex_unlock(&dl);
    return n;
}

/* #2614: /dev/framechan0 is missing for the first open_missing tries */
static int open_missing, open_tries, open_waits, open_lock_held, open_err = ENOENT;
static int fake_open(const char *path, int flags)
{
    (void)path;
    (void)flags;
    open_tries++;
    if (open_missing > 0) {
        open_missing--;
        errno = open_err;
        return -1;
    }
    return 100;
}

static int open_wait(unsigned int us);

/* PM_Suspend / PM_Resume write /sys/power/wake_(un)lock: never touch the host's files */
static int pm_writes;
static FILE *fake_fopen(const char *path, const char *mode)
{
    (void)path;
    pm_writes++;
    return fopen("/dev/null", mode);
}

static int fake_close(int fd)
{
    (void)fd;
    return 0;
}

/* ---- stubs of the rest of the library ------------------------------------- */
static uint32_t next_pa = 0x1000000;
int DMA_AllocDescriptor(IMPDMABufferInfo *d, int size, const char *tag)
{
    (void)tag;
    memset(d, 0, sizeof(*d));
    d->virt_addr = (uint32_t)(uintptr_t)fake_rmem_map((size_t)size);   /* fits 32 bits */
    d->phys_addr = next_pa;
    d->size = (uint32_t)size;
    next_pa += 0x100000;
    return 0;
}
int DMA_PoolAllocDescriptor(int pool, IMPDMABufferInfo *d, int size, const char *tag)
{
    (void)pool;
    return DMA_AllocDescriptor(d, size, tag);
}
int DMA_FreePhys(uint32_t pa)
{
    (void)pa;
    return 0;
}
static int invs;                        /* whole-picture invalidates (#1322) */
int DMA_RmemFlushCache(void *p, uint32_t n, int dir)
{
    (void)p;
    (void)n;
    if (dir == 2)
        __atomic_add_fetch(&invs, 1, __ATOMIC_SEQ_CST);
    return 0;
}
void DMA_RmemStreamStarted(void)
{
}
int64_t IMP_System_GetTimeStamp(void)
{
    return 0;
}

#define pthread_create t_create
#define pthread_cancel t_cancel
#define pthread_join t_join
#define ioctl(fd, req, arg) fake_ioctl((fd), (req), (arg))
#define open(path, flags) fake_open((path), (flags))
#define close(fd) fake_close(fd)
#define usleep(us) (open_missing >= 0 && (us) == OPENIMP_FRAMECHAN_WAIT_US ? open_wait(us) : (usleep)(us))
#define fopen(path, mode) fake_fopen((path), (mode))
#include "../../src/t32/openimp_t32_fs.c"
#undef fopen
#undef close
#undef open
#undef usleep

static int open_wait(unsigned int us)
{
    (void)us;
    open_waits++;
    if (pthread_mutex_trylock(&fs_lock) != 0)
        open_lock_held++;
    else
        pthread_mutex_unlock(&fs_lock);
    return 0;
}
#undef ioctl

/* remaining externals (never reached here); the ISP LDC / MemPool stubs are in fs_pm2307_stubs.c */
int OpenIMP_T32_IvdcDirectMode(void) { return 0; }
int OpenIMP_T32_IvdcIoctl(uint32_t req, int32_t *arg, const char *name) { (void)req; (void)arg; (void)name; return -1; }
static uint32_t sens_w = 640, sens_h = 360;             /* 0: no sensor yet */
int OpenIMP_T32_SensorSize(uint32_t *w, uint32_t *h) { *w = sens_w; *h = sens_h; return sens_w ? 0 : -1; }
int64_t OpenIMP_T32_TimeStampBase(void) { return 0; }

static int fails;
#define CHECK(cond, ...) do { if (!(cond)) { fails++; printf("FAIL %s:%d: ", __FILE__, __LINE__); \
    printf(__VA_ARGS__); printf("\n"); } } while (0)

/* ---- #2332: the module bound to the channel ---------------------------------- */
static IMPFrameInfo *held;
static int sink_wait;                   /* 1: return the frame only once PM_Suspend stops the channel */

static int sink(void *ctx, int chn, IMPFrameInfo *frame)
{
    (void)ctx;
    if (__atomic_load_n(&sink_wait, __ATOMIC_SEQ_CST)) {
        int stop = 0;

        __atomic_store_n(&held, frame, __ATOMIC_SEQ_CST);
        while (!stop) {                 /* PM_Suspend joins this thread: it always comes */
            usleep(1000);
            pthread_mutex_lock(&fs_lock);
            stop = fs_chn[chn].suspended != 0;
            pthread_mutex_unlock(&fs_lock);
        }
        return 0;
    }
    __atomic_store_n(&held, frame, __ATOMIC_SEQ_CST);
    return 1;
}

/* one frame to the sink; the event always comes, 60 s is only the stall limit of a loaded host */
static void one_frame(void)
{
    int i;

    __atomic_store_n(&held, NULL, __ATOMIC_SEQ_CST);
    pthread_mutex_lock(&dl);
    due = 1;
    pthread_mutex_unlock(&dl);
    for (i = 0; i < 60000 && !__atomic_load_n(&held, __ATOMIC_SEQ_CST); i++)
        usleep(1000);
    assert(held);
}

/* #1322: the frame thread drops the picture's cache lines only for a CPU reader */
static int inv_seen;
static int inv_sink(void *ctx, int chn, IMPFrameInfo *frame)
{
    (void)ctx;
    (void)chn;
    __atomic_store_n(&inv_seen, __atomic_load_n(&invs, __ATOMIC_SEQ_CST), __ATOMIC_SEQ_CST);
    __atomic_store_n(&held, frame, __ATOMIC_SEQ_CST);
    return 0;
}

static int inv_frames(int n)                    /* invalidates over n frames, each counted before its sink ran */
{
    int from = __atomic_load_n(&invs, __ATOMIC_SEQ_CST);

    while (n--)
        one_frame();
    return __atomic_load_n(&inv_seen, __ATOMIC_SEQ_CST) - from;
}

static void inv_test(const IMPFSChnAttr *attr)
{
    IMPCell fs = { DEV_ID_FS, 0, 0 }, enc = { DEV_ID_ENC, 0, 0 }, osd = { DEV_ID_OSD, 0, 0 }, ivs = { DEV_ID_IVS, 0, 0 };
    IMPFSChnAttr a = *attr;
    int n, nb;

    memset(dq_queued, 0, sizeof(dq_queued));
    assert(OpenIMP_FrameSource_RegisterSink(DEV_ID_ENC, 0, inv_sink, NULL) == 0);
    assert(IMP_FrameSource_CreateChn(0, &a) == 0);
    assert(IMP_System_Bind(&fs, &enc) == 0);
    assert(IMP_FrameSource_EnableChn(0) == 0);
    nb = fs_chn[0].nbufs;
    n = inv_frames(30);
    CHECK(n >= 1 && n <= nb, "encoder only: %d invalidates in 30 frames, %d buffers", n, nb);
    n = inv_frames(10);
    CHECK(n == 0 || nb > 2, "encoder only, all buffers seen: %d invalidates in 10 frames", n);
    assert(OpenIMP_FrameSource_RegisterSink(DEV_ID_IVS, 0, inv_sink, NULL) == 0);
    assert(IMP_System_Bind(&fs, &ivs) == 0);
    n = inv_frames(10);
    CHECK(n <= nb, "IVS drops its own lines: %d invalidates in 10 frames", n);
    assert(IMP_System_UnBind(&fs, &ivs) == 0);
    assert(OpenIMP_FrameSource_RegisterSink(DEV_ID_OSD, 0, inv_sink, NULL) == 0);
    assert(IMP_System_Bind(&fs, &osd) == 0);
    n = inv_frames(10);
    CHECK(n == 10, "a CPU receiver (OSD): %d invalidates in 10 frames, want 10", n);
    assert(IMP_System_UnBind(&fs, &osd) == 0);
    n = inv_frames(30);
    CHECK(n >= 1 && n <= nb, "after the CPU receiver: %d invalidates in 30 frames, %d buffers", n, nb);
    pthread_mutex_lock(&fs_lock);
    fs_chn[0].ex_want++;                        /* as IMP_FrameSource_GetFrameEx waiting for a frame */
    pthread_mutex_unlock(&fs_lock);
    n = inv_frames(1);
    CHECK(n == 1, "GetFrameEx: %d invalidates, want 1", n);
    pthread_mutex_lock(&fs_lock);
    fs_chn[0].ex_want--;
    if (fs_chn[0].ex_buf) {
        fs_chn[0].ex_buf->holds--;
        fs_chn[0].ex_buf = NULL;
    }
    pthread_mutex_unlock(&fs_lock);
    assert(OpenIMP_FrameSource_RegisterSink(DEV_ID_OSD, 0, NULL, NULL) == 0);
    assert(OpenIMP_FrameSource_RegisterSink(DEV_ID_IVS, 0, NULL, NULL) == 0);
    assert(IMP_System_UnBind(&fs, &enc) == 0);
    assert(IMP_FrameSource_DisableChn(0) == 0);
    assert(IMP_FrameSource_DestroyChn(0) == 0);
    assert(OpenIMP_FrameSource_RegisterSink(DEV_ID_ENC, 0, NULL, NULL) == 0);
}

/* #1823: the capture thread asks for SCHED_RR at the highest priority, as vendor 2.2.0 (0x26b08, "Framesource-N") */
static volatile unsigned n_rt;
int pthread_setschedparam(pthread_t t, int policy, const struct sched_param *p)
{
    n_rt += pthread_equal(t, pthread_self()) && policy == SCHED_RR && p->sched_priority == sched_get_priority_max(SCHED_RR);
    return 0;
}

static void requeue_test(const IMPFSChnAttr *attr)
{
    IMPCell fs = { DEV_ID_FS, 0, 0 }, enc = { DEV_ID_ENC, 0, 0 };
    IMPFSChnAttr a = *attr;
    int n;

    memset(dq_queued, 0, sizeof(dq_queued));    /* the fake's REQBUFS 0 drops nothing */
    assert(OpenIMP_FrameSource_RegisterSink(DEV_ID_ENC, 0, sink, NULL) == 0);
    assert(IMP_FrameSource_CreateChn(0, &a) == 0);
    assert(IMP_System_Bind(&fs, &enc) == 0);
    assert(IMP_FrameSource_EnableChn(0) == 0);
    CHECK(n_queued() == 2, "enable: %d of 2 buffers queued", n_queued());

    /* a frame the module holds over the suspend: QBUF at its release, none in PM_Resume */
    one_frame();
    CHECK(IMP_FrameSource_PM_Suspend(0) == 0, "suspend with a held frame");
    CHECK(n_queued() == 1, "held over the suspend: %d of 2 buffers queued", n_queued());
    CHECK(OpenIMP_FrameSource_ReleaseSinkFrame(0, held) == 0, "release while suspended");
    CHECK(n_queued() == 2, "released while suspended: %d of 2 buffers queued (vendor: QBUF at the release)",
          n_queued());
    n = n_qbufs();
    CHECK(IMP_FrameSource_PM_Resume(0) == 0, "resume");
    CHECK(n_qbufs() == n, "PM_Resume: %d QBUF (vendor: none)", n_qbufs() - n);

    /* a frame held past the resume: queued once, at its release */
    one_frame();
    CHECK(IMP_FrameSource_PM_Suspend(0) == 0, "suspend 2");
    CHECK(IMP_FrameSource_PM_Resume(0) == 0, "resume 2");
    n = n_qbufs();
    CHECK(n_queued() == 1, "still held after the resume: %d of 2 buffers queued", n_queued());
    CHECK(OpenIMP_FrameSource_ReleaseSinkFrame(0, held) == 0, "release after the resume");
    CHECK(n_queued() == 2 && n_qbufs() == n + 1, "release after the resume: %d queued, %d QBUF", n_queued(),
          n_qbufs() - n);

    /* the frame in the frame thread when PM_Suspend stops it: queued by that thread */
    __atomic_store_n(&sink_wait, 1, __ATOMIC_SEQ_CST);
    one_frame();
    CHECK(IMP_FrameSource_PM_Suspend(0) == 0, "suspend 3");
    CHECK(n_queued() == 2, "frame in flight at the suspend: %d of 2 buffers queued", n_queued());
    n = n_qbufs();
    CHECK(IMP_FrameSource_PM_Resume(0) == 0, "resume 3");
    CHECK(n_qbufs() == n, "PM_Resume 3: %d QBUF (vendor: none)", n_qbufs() - n);
    __atomic_store_n(&sink_wait, 0, __ATOMIC_SEQ_CST);

    CHECK(IMP_FrameSource_DisableChn(0) == 0, "disable 3");
    assert(IMP_System_UnBind(&fs, &enc) == 0);
    /* #2345: vendor system_unbind answers 0 for an unbound pair of existing modules, -1 when one is missing */
    CHECK(IMP_System_UnBind(&fs, &enc) == 0, "second UnBind of two existing modules");
    CHECK(IMP_FrameSource_DestroyChn(0) == 0, "destroy 3");
    CHECK(IMP_System_UnBind(&fs, &enc) == -1, "UnBind from a destroyed channel");
    OpenIMP_FrameSource_RegisterSink(DEV_ID_ENC, 0, NULL, NULL);
}

/* #2347: DisableChn / PM_Suspend from a second thread while DisableChn joins the frame thread */
static int second_rc[2];
static void second_disable(void)
{
    second_rc[0] = IMP_FrameSource_PM_Suspend(0);
    second_rc[1] = IMP_FrameSource_DisableChn(0);
}

/* #2614: after DelSensor / AddSensor the node is missing for a moment; the vendor tries 257 times, 10 ms apart */
static void late_node_test(const IMPFSChnAttr *attr)
{
    IMPFSChnAttr a = *attr;
    int rc;

    open_missing = 256; open_tries = open_waits = 0;
    rc = IMP_FrameSource_CreateChn(0, &a);
    CHECK(rc == 0 && open_tries == 257 && open_waits == 256, "late node: rc %d, %d tries, %d waits", rc, open_tries, open_waits);
    CHECK(open_lock_held == 0, "late node: %d waits with the lock held", open_lock_held);
    CHECK(IMP_FrameSource_DestroyChn(0) == 0, "late node: destroy");
    open_missing = 1000; open_tries = open_waits = 0; errno = 0;
    rc = IMP_FrameSource_CreateChn(0, &a);
    CHECK(rc == -1 && errno == ENOENT && open_tries == 257 && open_waits == 256,
          "no node: rc %d, errno %d, %d tries, %d waits", rc, errno, open_tries, open_waits);
    /* #2633: an old node without a device is waited for as well, any other error is final */
    open_err = ENODEV; open_missing = 3; open_tries = open_waits = 0;
    rc = IMP_FrameSource_CreateChn(0, &a);
    CHECK(rc == 0 && open_tries == 4 && open_waits == 3, "old node: rc %d, %d tries, %d waits", rc, open_tries, open_waits);
    CHECK(IMP_FrameSource_DestroyChn(0) == 0, "old node: destroy");
    open_err = EBUSY; open_missing = 3; open_tries = open_waits = 0; errno = 0;
    rc = IMP_FrameSource_CreateChn(0, &a);
    CHECK(rc == -1 && errno == EBUSY && open_tries == 1 && open_waits == 0,
          "busy node: rc %d, errno %d, %d tries, %d waits", rc, errno, open_tries, open_waits);
    open_err = ENOENT;
    open_missing = 0;
}

static void two_disable_test(const IMPFSChnAttr *attr)
{
    IMPFSChnAttr a = *attr;
    int bj = bad_join, bc = bad_cancel;

    memset(dq_queued, 0, sizeof(dq_queued));
    assert(IMP_FrameSource_CreateChn(0, &a) == 0);
    assert(IMP_FrameSource_EnableChn(0) == 0);
    join_hook = second_disable;
    CHECK(IMP_FrameSource_DisableChn(0) == 0, "first DisableChn");
    CHECK(second_rc[0] == (int)0x80010040 && second_rc[1] == (int)0x80010040,
          "while it stops: PM_Suspend 0x%08x DisableChn 0x%08x", second_rc[0], second_rc[1]);
    CHECK(bad_join == bj && bad_cancel == bc, "the frame thread was joined twice");
    CHECK(IMP_FrameSource_EnableChn(0) == 0 && IMP_FrameSource_DisableChn(0) == 0, "on and off again");
    assert(IMP_FrameSource_DestroyChn(0) == 0);
}

/* #2328: any created module is a bind source, FrameSource and OSD with outputs 0..2, IVS and encoder with 0
 * (vendor system_bind); the frames go down a chain FS -> IVS -> ENC -> OSD, one call per bound group */
static int bs_calls[4];
static int bs_sink(void *ctx, int chn, IMPFrameInfo *frame)
{
    (void)chn;
    if (ctx == &bs_calls[3])            /* the last group of the chain ends the wait of one_frame() */
        __atomic_store_n(&held, frame, __ATOMIC_SEQ_CST);
    __atomic_add_fetch((int *)ctx, 1, __ATOMIC_SEQ_CST);
    return 0;
}

static void bind_source_test(const IMPFSChnAttr *attr)
{
    IMPCell fs = { DEV_ID_FS, 0, 0 }, ivs = { DEV_ID_IVS, 0, 0 }, enc = { DEV_ID_ENC, 0, 0 };
    IMPCell enc1 = { DEV_ID_ENC, 1, 0 }, osd = { DEV_ID_OSD, 0, 0 }, src;
    static const int dev[4] = { DEV_ID_IVS, DEV_ID_ENC, DEV_ID_ENC, DEV_ID_OSD }, grp[4] = { 0, 0, 1, 0 };
    IMPFSChnAttr a = *attr;
    int i;

    CHECK(IMP_System_Bind(&fs, &enc) == -1, "neither module exists");
    for (i = 0; i < 4; i++)
        assert(OpenIMP_FrameSource_RegisterSink(dev[i], grp[i], bs_sink, &bs_calls[i]) == 0);
    CHECK(IMP_System_Bind(&fs, &enc) == -1, "source channel not created");
    assert(IMP_FrameSource_CreateChn(0, &a) == 0);
    fs.outputID = 3;
    CHECK(IMP_System_Bind(&fs, &ivs) == -1, "FrameSource output 3");
    fs.outputID = -1;
    CHECK(IMP_System_Bind(&fs, &ivs) == -1, "FrameSource output -1");
    fs.outputID = 0;
    CHECK(IMP_System_Bind(&fs, &ivs) == 0, "FS -> IVS");
    fs.outputID = 1;
    CHECK(IMP_System_Bind(&fs, &enc1) == 0, "FS output 1 -> ENC 1");
    ivs.outputID = 1;
    CHECK(IMP_System_Bind(&ivs, &enc) == -1, "IVS output 1");
    ivs.outputID = 0;
    CHECK(IMP_System_Bind(&ivs, &enc) == 0, "IVS -> ENC");
    enc.outputID = 1;
    CHECK(IMP_System_Bind(&enc, &osd) == -1, "ENC output 1");
    enc.outputID = 0;
    CHECK(IMP_System_Bind(&enc, &osd) == 0, "ENC -> OSD");
    CHECK(OpenIMP_T32_FsSourceOf(DEV_ID_ENC, 0) == 0, "the encoder behind IVS finds its channel");
    CHECK(IMP_System_GetBindbyDest(&enc1, &src) == 0 && src.deviceID == DEV_ID_FS && src.outputID == 1, "bound source");

    assert(IMP_FrameSource_EnableChn(0) == 0);
    one_frame();
    usleep(20000);
    CHECK(bs_calls[0] == 1 && bs_calls[1] == 1 && bs_calls[2] == 1 && bs_calls[3] == 1,
          "one frame: IVS %d ENC0 %d ENC1 %d OSD %d", bs_calls[0], bs_calls[1], bs_calls[2], bs_calls[3]);
    CHECK(IMP_FrameSource_DisableChn(0) == 0, "disable");
    CHECK(IMP_System_UnBind(&enc, &osd) == 0 && IMP_System_UnBind(&ivs, &enc) == 0 &&
          IMP_System_UnBind(&fs, &enc1) == 0 && IMP_System_UnBind(&fs, &ivs) == 0, "UnBind");
    CHECK(IMP_FrameSource_DestroyChn(0) == 0, "destroy");
    for (i = 0; i < 4; i++)
        OpenIMP_FrameSource_RegisterSink(dev[i], grp[i], NULL, NULL);
}

/* #2338 (review F-20): SnapFrame copies the whole picture (vendor: one matching side is enough, T32 2.2.0
 * 0x1438b4), so a buffer smaller than it is refused; the output channel of a joint has the joint's size */
static void snap_test(const IMPFSChnAttr *attr)
{
    IMPFSChnAttr a = *attr;
    uint8_t board[12][12];
    int16_t jw = 0, jh = 0;
    int32_t joint = 0;
    IMPFrameInfo f;
    void *buf = malloc(1280 * 720 * 3 / 2);
    int rc;

    assert(buf);
    memset(dq_queued, 0, sizeof(dq_queued));
    assert(IMP_FrameSource_CreateChn(0, &a) == 0);
    assert(IMP_FrameSource_EnableChn(0) == 0);
    due = 1;
    rc = IMP_FrameSource_SnapFrame(0, PIX_FMT_NV12, 640, 180, buf, &f);
    CHECK(rc == (int)0x80010040, "snap 640x180 of 640x360: 0x%08x (the copy is 640x360)", rc);
    due = 1;
    rc = IMP_FrameSource_SnapFrame(0, PIX_FMT_NV12, 640, 360, buf, &f);
    CHECK(rc == 0 && f.width == 640 && f.height == 360, "snap 640x360: 0x%08x", rc);
    assert(IMP_FrameSource_DisableChn(0) == 0);

    /* joint: channel 0 (640x360) above channel 1 (1280x360) -> 1280x720, handed out by channel 0 */
    a.picWidth = 1280;
    assert(IMP_FrameSource_CreateChn(1, &a) == 0);
    memset(board, 0xff, sizeof(board));
    board[0][0] = 0;
    board[1][0] = 1;
    rc = OpenIMP_T32_FsJointCreate(&board[0][0], &jw, &jh, &joint);
    CHECK(rc == 0 && jw == 1280 && jh == 720, "joint: 0x%08x %dx%d", rc, jw, jh);
    memset(dq_queued, 0, sizeof(dq_queued));
    due = 0;
    assert(IMP_FrameSource_EnableChn(0) == 0);
    rc = IMP_FrameSource_SnapFrame(0, PIX_FMT_NV12, 640, 360, buf, &f);
    CHECK(rc == (int)0x80010040, "joint, snap of the channel size: 0x%08x (the copy is 1280x720)", rc);
    /* accepted; channel 1 is off, so no whole frame comes (3 s) */
    rc = IMP_FrameSource_SnapFrame(0, PIX_FMT_NV12, 1280, 720, buf, &f);
    CHECK(rc == (int)0x80012000, "joint, snap of the joint size: 0x%08x", rc);
    assert(IMP_FrameSource_DisableChn(0) == 0);
    assert(OpenIMP_T32_FsJointDestroy(joint) == 0);
    assert(IMP_FrameSource_DestroyChn(0) == 0);
    assert(IMP_FrameSource_DestroyChn(1) == 0);
    free(buf);
}

/* #2338 (review F-22 b): DequeueBuffer without a free frame: T32 2.2.0 waits up to 2 s, T33 2.0.2.1 does not */
static void *inj_give_back(void *arg)
{
    usleep(200000);
    IMP_FrameSource_QueueBuffer(2, arg);
    return NULL;
}

static uint64_t t_ms(void)
{
    struct timespec ts;

    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (uint64_t)ts.tv_sec * 1000u + (uint64_t)ts.tv_nsec / 1000000u;
}

static void inject_test(const IMPFSChnAttr *attr)
{
    IMPFSChnAttr a = *attr;
    IMPFrameInfo *f1 = NULL, *f2 = NULL;
    pthread_t t;
    uint64_t t0;
    int rc;

    a.nrVBs = 1;
    assert(IMP_FrameSource_ExternInject_CreateChn(2, &a) == 0);
    assert(IMP_FrameSource_ExternInject_EnableChn(2) == 0);
    assert(IMP_FrameSource_DequeueBuffer(2, &f1) == 0);
    t0 = t_ms();
    rc = IMP_FrameSource_DequeueBuffer(2, &f2);
    t0 = t_ms() - t0;
#if defined(PLATFORM_T33)
    CHECK(rc == -1 && t0 < 1000, "T33 dequeue, none free: %d after %u ms", rc, (unsigned)t0);
#else
    CHECK(rc == -1 && t0 >= 1900, "dequeue, none free: %d after %u ms (vendor 2 s)", rc, (unsigned)t0);
#endif
    assert(pthread_create(&t, NULL, inj_give_back, f1) == 0);
    rc = IMP_FrameSource_DequeueBuffer(2, &f2);
    assert(pthread_join(t, NULL) == 0);
#if defined(PLATFORM_T33)
    CHECK(rc == -1, "T33 dequeue does not wait: %d", rc);
#else
    CHECK(rc == 0 && f2 == f1, "dequeue while the frame comes back: %d", rc);
#endif
    assert(IMP_FrameSource_ExternInject_DisableChn(2) == 0);
    assert(IMP_FrameSource_ExternInject_DestroyChn(2) == 0);
}

/* ---- #2449: crop, front crop and mirror words of the channel format ------------- */
/* EnableChn of channel 1 with a: the 11 words 13..17, 23..28 of SET_FRAME_FORMAT, or -1 when refused */
int OpenIMP_FS_IspOutputSize(int chn, uint32_t *w, uint32_t *h);

/* #2474: the frame of the ISP masks is the picture of the last step of the format in drv_fmt */
static void mask_frame(const char *when)
{
    uint32_t w = 0, h = 0, fw = drv_fmt.crop_enable ? drv_fmt.crop_width : drv_fmt.scaler_enable ?
                 drv_fmt.scaler_out_width : drv_fmt.width;
    uint32_t fh = drv_fmt.crop_enable ? drv_fmt.crop_height : drv_fmt.scaler_enable ?
                  drv_fmt.scaler_out_height : drv_fmt.height;

    CHECK(OpenIMP_FS_IspOutputSize(1, &w, &h) == 0 && w == fw && h == fh, "%s: masks are cut to %ux%u, picture %ux%u",
          when, w, h, fw, fh);
}

static int fmt_of(const IMPFSChnAttr *a, uint32_t *v)
{
    IMPFSChnAttr t = *a, g;
    int rc, n = fmt_sets;

    if (IMP_FrameSource_CreateChn(1, &t) != 0)
        return -1;
    CHECK(IMP_FrameSource_GetChnAttr(1, &g) == 0 && !memcmp(&g, a, sizeof(g)), "GetChnAttr is not the set attribute");
    rc = IMP_FrameSource_EnableChn(1);
    if (rc == 0) {
        CHECK(fmt_sets == n + 1, "%d formats sent", fmt_sets - n);
        memcpy(v, &drv_fmt.crop_enable, 5 * sizeof(*v));
        memcpy(v + 5, &drv_fmt.fcrop_enable, 6 * sizeof(*v));
        mask_frame("running");
        IMP_FrameSource_DisableChn(1);
        mask_frame("created");
    } else {
        CHECK(fmt_sets == n, "a refused window reached the driver");
    }
    IMP_FrameSource_DestroyChn(1);
    return rc ? -1 : 0;
}

static void crop_test(const IMPFSChnAttr *base)
{
    static const struct {
        const char *name;
        int pic[2], crop[5], scl[3], fcrop[5], mirr;    /* windows: enable, left, top, width, height */
        int rc;
        uint32_t want[11];                              /* enable, top, left, width, height; twice; mirror */
    } t[] = {
        { "no window", { 640, 360 }, { 0 }, { 0 }, { 0 }, 0, 0, { 0 } },
        { "crop", { 320, 176 }, { 1, 64, 32, 320, 176 }, { 0 }, { 0 }, 0, 0, { 1, 32, 64, 320, 176 } },
        { "off again", { 320, 180 }, { 0, 64, 32, 320, 176 }, { 1, 320, 180 }, { 0 }, 0, 0, { 0 } },
        { "scaler, crop", { 320, 176 }, { 7, 16, 90, 320, 176 }, { 1, 480, 270 }, { 0 }, 0, 0,
          { 1, 90, 16, 320, 176 } },
        { "front crop", { 320, 180 }, { 0 }, { 0 }, { 1, 160, 90, 320, 180 }, 0, 0,
          { 0, 0, 0, 0, 0, 1, 90, 160, 320, 180 } },
        { "all three + mirror", { 160, 96 }, { 1, 32, 8, 160, 96 }, { 1, 240, 136 }, { 1, 160, 90, 480, 270 }, 1, 0,
          { 1, 8, 32, 160, 96, 1, 90, 160, 480, 270, 1 } },
        { "whole sensor", { 640, 360 }, { 1, 0, 0, 640, 360 }, { 0 }, { 0 }, 0, 0, { 1, 0, 0, 640, 360 } },
        { "whole sensor next to a scaler (#528)", { 320, 180 }, { 1, 0, 0, 640, 360 }, { 1, 320, 180 }, { 0 }, 0, 0,
          { 0 } },
        { "larger than the sensor next to a scaler", { 320, 180 }, { 1, 0, 0, 648, 368 }, { 1, 320, 180 }, { 0 }, 0, 0,
          { 0 } },
        { "whole sensor, smaller picture", { 320, 180 }, { 1, 0, 0, 640, 360 }, { 0 }, { 0 }, 0, 0, { 0 } },
        { "crop is not the picture", { 320, 180 }, { 1, 0, 0, 160, 96 }, { 0 }, { 0 }, 0, -1, { 0 } },
        { "crop on the sensor, then scaler", { 160, 96 }, { 1, 100, 100, 320, 192 }, { 1, 160, 96 }, { 0 }, 0, -1,
          { 0 } },
        { "crop outside", { 320, 176 }, { 1, 400, 0, 320, 176 }, { 0 }, { 0 }, 0, -1, { 0 } },
        { "negative crop", { 320, 176 }, { 1, -16, 0, 320, 176 }, { 0 }, { 0 }, 0, -1, { 0 } },
        { "front crop outside", { 320, 180 }, { 0 }, { 0 }, { 1, 0, 200, 320, 180 }, 0, -1, { 0 } },
        { "front crop is not the picture", { 640, 360 }, { 0 }, { 0 }, { 1, 0, 0, 320, 180 }, 0, -1, { 0 } },
        { "front crop enlarged", { 640, 360 }, { 0 }, { 1, 640, 360 }, { 1, 0, 0, 320, 180 }, 0, -1, { 0 } },
        { "scaler above the sensor, crop", { 320, 176 }, { 1, 0, 0, 320, 176 }, { 1, 1280, 720 }, { 0 }, 0, -1, { 0 } },
        { "scaler is not the picture", { 320, 180 }, { 0 }, { 1, 480, 270 }, { 0 }, 0, -1, { 0 } },
    };
    IMPFSChnAttr a = *base;
    uint32_t v[11];
    unsigned int i;
    int k, rc;

    for (i = 0; i < sizeof(t) / sizeof(t[0]); i++) {
        a.picWidth = t[i].pic[0];
        a.picHeight = t[i].pic[1];
        memcpy(&a.crop, t[i].crop, sizeof(a.crop));
        memcpy(&a.scaler, t[i].scl, sizeof(a.scaler));
        memcpy(&a.fcrop, t[i].fcrop, sizeof(a.fcrop));
        a.mirr_enable = t[i].mirr;
        memset(v, 0, sizeof(v));
        rc = fmt_of(&a, v);
        CHECK(rc == t[i].rc, "crop '%s': rc %d", t[i].name, rc);
        for (k = 0; k < 11; k++)
            CHECK(v[k] == t[i].want[k], "crop '%s': word %d is %u, vendor %u", t[i].name, k, v[k], t[i].want[k]);
    }

    /* the sensor comes after CreateChn: EnableChn refuses the window outside it */
    a = *base;
    a.picWidth = 640;
    a.picHeight = 352;
    a.crop = (IMPFSChnCrop){ 1, 0, 16, 640, 352 };
    sens_w = 0;
    CHECK(IMP_FrameSource_CreateChn(1, &a) == 0, "create before the sensor");
    sens_w = 640;
    CHECK(IMP_FrameSource_EnableChn(1) == -1, "enable with a crop below the sensor picture");
    IMP_FrameSource_DestroyChn(1);
}

int main(void)
{
    IMPFSChnAttr a;
    int rc;

    memset(&a, 0, sizeof(a));
    a.pixFmt = PIX_FMT_NV12;
    a.picWidth = 640;
    a.picHeight = 360;
    a.nrVBs = 2;
    a.outFrmRateNum = 25;
    a.outFrmRateDen = 1;

    /* 1: PM_Resume of a running, never suspended channel: vendor 0x80011000, no second thread */
    assert(IMP_FrameSource_CreateChn(0, &a) == 0);
    assert(IMP_FrameSource_EnableChn(0) == 0);
    CHECK(n_live() == 1, "enable: %d frame threads", n_live());
    rc = IMP_FrameSource_PM_Resume(0);
    CHECK(rc == (int)0x80011000, "resume of a running channel: 0x%08x", rc);
    CHECK(n_live() == 1, "resume of a running channel: %d frame threads", n_live());

    /* 2: Suspend -> DisableChn: vendor 0x80010040, no cancel / join of the joined thread */
    rc = IMP_FrameSource_PM_Suspend(0);
    CHECK(rc == 0, "suspend: 0x%08x", rc);
    CHECK(n_live() == 0, "suspend: %d frame threads", n_live());
    rc = IMP_FrameSource_PM_Suspend(0);
    CHECK(rc == (int)0x80010040, "second suspend: 0x%08x", rc);
    rc = IMP_FrameSource_DisableChn(0);
    CHECK(rc == (int)0x80010040, "disable of a suspended channel: 0x%08x (vendor 0x80010040)", rc);
    CHECK(bad_cancel == 0 && bad_join == 0, "disable after suspend: %d stale cancels, %d stale joins",
          bad_cancel, bad_join);

    /* 3: Suspend -> Disable -> Enable -> Resume must never give two frame threads */
    rc = IMP_FrameSource_EnableChn(0);
    rc = IMP_FrameSource_PM_Resume(0);
    CHECK(n_live() == 1, "suspend/disable/enable/resume: %d frame threads", n_live());

    /* 4: normal cycle; the state is clear after Disable / Destroy / Create */
    IMP_FrameSource_DisableChn(0);
    CHECK(n_live() == 0, "disable: %d frame threads", n_live());
    CHECK(fs_chn[0].suspended == 0, "suspended after disable: %d", fs_chn[0].suspended);
    CHECK(IMP_FrameSource_DestroyChn(0) == 0, "destroy");
    CHECK(IMP_FrameSource_CreateChn(0, &a) == 0, "create");
    CHECK(fs_chn[0].suspended == 0, "suspended after create: %d", fs_chn[0].suspended);
    CHECK(IMP_FrameSource_EnableChn(0) == 0, "enable 2");
    rc = IMP_FrameSource_PM_Suspend(0);
    CHECK(rc == 0, "suspend after re-create: 0x%08x (old code: suspended for good)", rc);
    CHECK(n_live() == 0, "suspend 2: %d frame threads", n_live());
    rc = IMP_FrameSource_PM_Resume(0);
    CHECK(rc == 0, "resume: 0x%08x", rc);
    CHECK(n_live() == 1, "resume: %d frame threads", n_live());
    CHECK(IMP_FrameSource_DisableChn(0) == 0, "disable 2");
    CHECK(n_live() == 0, "disable 2: %d frame threads", n_live());
    CHECK(IMP_FrameSource_DestroyChn(0) == 0, "destroy 2");
    CHECK(bad_cancel == 0 && bad_join == 0, "%d stale cancels, %d stale joins", bad_cancel, bad_join);

    requeue_test(&a);
    CHECK(n_rt >= 1, "%u capture threads at SCHED_RR", n_rt);
    inv_test(&a);
    bind_source_test(&a);
    late_node_test(&a);
    two_disable_test(&a);
    snap_test(&a);
    inject_test(&a);
    crop_test(&a);

    /* 5: PM on a channel that is not enabled */
    CHECK(IMP_FrameSource_PM_Suspend(0) == (int)0x80010040, "suspend of a destroyed channel");
    CHECK(IMP_FrameSource_PM_Resume(0) == (int)0x80011000, "resume of a destroyed channel");

    CHECK(pm_writes > 0, "no wake_lock write seen");
    if (fails) {
        printf("fs_pm2307: %d FAIL\n", fails);
        return 1;
    }
    printf("fs_pm2307: OK\n");
    return 0;
}
