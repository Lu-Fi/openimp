/* T32 / T33 FrameSource PM state (#2307, #2332): host test of the real openimp_t32_fs.c with a fake framechan.
 *
 * Vendor T32 2.2.0 (framesource_tseries.c.o) and T33 2.0.2.1 keep one channel state word (+52):
 * EnableChn 2, PM_Suspend demands 2 and stores 3, PM_Resume demands 3 (else 0x80011000) and stores 2,
 * DisableChn demands 2 (else 0x80010040).  The old OpenIMP code let DisableChn of a suspended channel
 * cancel + join the thread PM_Suspend had joined already, and kept `suspended` over Disable / Enable,
 * so a later PM_Resume started a second frame thread on the running channel.
 *
 * pthread_create / cancel / join are wrapped: a cancel or join of a thread id that is not live (already
 * joined) is counted instead of done (it is undefined behaviour in NPTL). */
#define _GNU_SOURCE
#include <assert.h>
#include <errno.h>
#include <fcntl.h>
#include <pthread.h>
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

static int t_join(pthread_t t, void **ret)
{
    int i, rc;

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

/* ---- fake framechan -------------------------------------------------------- */
static int fake_ioctl(int fd, unsigned long req, void *arg)
{
    (void)fd;
    if (req == OI_T32_IOC_LISTEN_BUF) {
        usleep(2000);                   /* a listen timeout without a frame */
        *(int32_t *)arg = 0;
    }
    return 0;
}

static int fake_open(const char *path, int flags)
{
    (void)path;
    (void)flags;
    return 100;
}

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
    d->virt_addr = (uint32_t)(uintptr_t)calloc(1, (size_t)size);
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
int DMA_RmemFlushCache(void *p, uint32_t n, int dir)
{
    (void)p;
    (void)n;
    (void)dir;
    return 0;
}
void DMA_RmemStreamStarted(void)
{
}
uint64_t IMP_System_GetTimeStamp(void)
{
    return 0;
}

#define pthread_create t_create
#define pthread_cancel t_cancel
#define pthread_join t_join
#define ioctl(fd, req, arg) fake_ioctl((fd), (req), (arg))
#define open(path, flags) fake_open((path), (flags))
#define close(fd) fake_close(fd)
#define fopen(path, mode) fake_fopen((path), (mode))
#include "../../src/t32/openimp_t32_fs.c"
#undef fopen
#undef close
#undef open
#undef ioctl

/* remaining externals (never reached here); the ISP LDC / MemPool stubs are in fs_pm2307_stubs.c */
int OpenIMP_T32_IvdcDirectMode(void) { return 0; }
int OpenIMP_T32_IvdcIoctl(uint32_t req, int32_t *arg, const char *name) { (void)req; (void)arg; (void)name; return -1; }
int OpenIMP_T32_SensorSize(uint32_t *w, uint32_t *h) { *w = 640; *h = 360; return 0; }
int64_t OpenIMP_T32_TimeStampBase(void) { return 0; }

static int fails;
#define CHECK(cond, ...) do { if (!(cond)) { fails++; printf("FAIL %s:%d: ", __FILE__, __LINE__); \
    printf(__VA_ARGS__); printf("\n"); } } while (0)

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
