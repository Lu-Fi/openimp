/*
 * Host test of the ISP API state handling in src/isp/isp_tseries.c (openimp #2339 / #2340), built for
 * T20, T21, T23, T30 and T31 against a fake driver: every ioctl is counted, any request can be made to fail.
 */
#include <errno.h>
#include <pthread.h>
#include <stdarg.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include "core/globals.h"
#include "dma_alloc.h"
#include "imp/imp_isp.h"
#include "isp/isp_t21_sinter.h"
#include "isp/isp_tseries_dev.h"

#define S_CTRL 0xc008561cu
#define G_CTRL 0xc008561bu
#if defined(PLATFORM_T23)
#define TUNING 0xc01056c6u
#else
#define TUNING 0xc00c56c6u
#endif

extern int IMP_ISP_WDR_ENABLE(int mode);
extern int IMP_ISP_WDR_ENABLE_Get(int *mode);
extern int IMP_ISP_Tuning_EnableMovestate(void);
extern int IMP_ISP_Tuning_DisableMovestate(void);
int IMP_Encoder_RequestIDR(int chn) { (void)chn; return 0; }
#if !defined(PLATFORM_T23)
extern int IMP_ISP_Tuning_SetISPProcess(void *mode);
#endif
extern int IMP_ISP_Tuning_SetFWFreeze(int enable);
extern int IMP_ISP_Tuning_SetAFThreshold(uint32_t threshold);
#define ARG1 ((void *)(intptr_t)1)
#if !defined(PLATFORM_T23) && !defined(PLATFORM_T31)
extern int IMP_ISP_SetAeAlgoFunc(void *func);
extern int IMP_ISP_SetAwbAlgoFunc(void *func);
extern int IMP_ISP_SetFixedContraster(int mode);
extern int IMP_ISP_Tuning_GetAeHist_Origin(void *hist);
#endif

ISPDevice *gISP;
static int failures;
#define CHECK(c) do { if (!(c)) { printf("FAIL %d: %s\n", __LINE__, #c); failures++; } } while (0)

static uint32_t fail_req;               /* this request answers -1 */
static int n_ioctl, n_req[2];           /* all, and the ones equal to watch_req[] */
static uint32_t watch_req[2];
static int32_t last_ctl[3];             /* words of the last tuning / S_CTRL request */
static int n_ctl;                       /* controls sent by the calling thread, see `mine` in the ioctl stub */
static pthread_t api_thread;
static int enum_index;                  /* the driver lists the sensor at this index */
static int blocks;                      /* live IMP_Alloc blocks */
static int freed_bad;

int IMP_Log_Get_Option(void) { return 0; }
void imp_log_fun(int level, int option, int type, ...) { (void)level; (void)option; (void)type; }

int32_t IMP_Alloc(void *info, int32_t size, const char *name)
{
    IMPDMABufferInfo *b = info;

    (void)name;
    memset(info, 0, 0x94);
    b->phys_addr = 0x100000u + (uint32_t)++blocks * 0x1000u;
    b->size = (uint32_t)size;
    return 0;
}

int DMA_FreePhys(uint32_t phys)
{
    if (phys < 0x101000u)
        freed_bad++;
    blocks--;
    return 0;
}

int __wrap_ioctl(int fd, unsigned long r, ...)
{
    uint32_t req = (uint32_t)r;
    va_list ap;
    int32_t *p;

    (void)fd;
    va_start(ap, r);
    p = va_arg(ap, int32_t *);
    va_end(ap);
    /* The tuning worker (EnableTuning) reads the gain and sends its contrast every second: its requests are not the
     * answer to the call under test and made the counts wrong on a busy host (#2550). */
    int mine = pthread_equal(pthread_self(), api_thread);

    n_ioctl += mine;
    n_req[0] += mine && req == watch_req[0];
    n_req[1] += mine && req == watch_req[1];
    if (mine && (req == S_CTRL || req == TUNING)) {
        n_ctl++;
        memcpy(last_ctl, p, req == S_CTRL ? 8 : 12);
    }
    if (req == fail_req) {
        errno = EINVAL;
        return -1;
    }
    switch (req) {
    case 0xc050561au:                   /* enumerate */
        if (p[0] == enum_index)
            strcpy((char *)&p[1], "sc2336");
        else if (p[0] > enum_index)
            return -1;
        break;
    case 0x40045626u:                   /* selected input */
        *p = 0;
        break;
    case 0x800856d5u:                   /* ISP buffer size (T21, T31) */
        p[1] = 0x1000;
        break;
    case 0x800c56d5u:                   /* T23: index, phys, size */
        p[2] = 0x1000;
        break;
    case 0x800856d7u:                   /* WDR buffer size */
        p[1] = 0x1000;
        break;
    }
    return 0;
}

static int open_fails;
int __real_open(const char *path, int flags, ...);
int __wrap_open(const char *path, int flags, ...)
{
    if (strncmp(path, "/dev/", 5) != 0)
        return __real_open(path, flags, 0644);
    if (open_fails) {
        errno = ENOENT;
        return -1;
    }
    return dup(0);
}

static IMPSensorInfo sensor;

static void test_sensor_buffers(void)
{
#if defined(PLATFORM_T21) && !defined(PLATFORM_T20) || defined(PLATFORM_T23) || defined(PLATFORM_T31)
    const uint32_t set_buf =
#if defined(PLATFORM_T23)
        0x800c56d4u;
#else
        0x800856d4u;
#endif

    /* I-14: the block of a failed AddSensor is not lost by the retry */
    fail_req = set_buf;
    CHECK(IMP_ISP_AddSensor(&sensor) == -1);
    CHECK(IMP_ISP_AddSensor(&sensor) == -1);
    fail_req = 0;
    CHECK(IMP_ISP_AddSensor(&sensor) == 0);
    CHECK(blocks == 1);
    CHECK(IMP_ISP_DelSensor(&sensor) == 0);
    CHECK(blocks == 0);
#if defined(PLATFORM_T23)
    /* the buffer of the sensor the driver lists as number 1 */
    enum_index = 1;
    CHECK(IMP_ISP_AddSensor(&sensor) == 0 && blocks == 1);
    CHECK(IMP_ISP_DelSensor(&sensor) == 0);
    CHECK(blocks == 0);
    enum_index = 0;
#endif
#endif
#if defined(PLATFORM_T31)
    {
        int mode = -1;

        /* the WDR mode and the WDR buffer are two words (T31 1.1.6 +0xb0 / +0xb4) */
        CHECK(IMP_ISP_WDR_ENABLE(1) == 0);
        CHECK(IMP_ISP_AddSensor(&sensor) == 0 && blocks == 2);
        CHECK(IMP_ISP_WDR_ENABLE_Get(&mode) == 0 && mode == 1);
        CHECK(IMP_ISP_DelSensor(&sensor) == 0 && blocks == 0);
        CHECK(IMP_ISP_WDR_ENABLE_Get(&mode) == 0 && mode == 1);
        /* off and on again without a WDR buffer: DelSensor frees nothing twice */
        CHECK(IMP_ISP_WDR_ENABLE(0) == 0);
        CHECK(IMP_ISP_AddSensor(&sensor) == 0 && blocks == 1);
        CHECK(IMP_ISP_WDR_ENABLE(1) == 0);
        CHECK(IMP_ISP_DelSensor(&sensor) == 0 && blocks == 0 && freed_bad == 0);
        CHECK(IMP_ISP_WDR_ENABLE(0) == 0);
    }
#endif
}

static void test_state(void)
{
#if defined(PLATFORM_T20)
    const uint32_t off = 0x80045613u;           /* STREAMOFF */
#else
    const uint32_t off = 0x800456d3u;           /* DISABLE_LINKS */
#endif

    /* I-15: a second Enable or Disable does not shift the running state */
    CHECK(IMP_ISP_AddSensor(&sensor) == 0);
    CHECK(IMP_ISP_EnableSensor() == 0 && IMP_ISP_EnableSensor() == 0);
    fail_req = off;
    CHECK(IMP_ISP_DisableSensor() == -1);
    CHECK(IMP_ISP_DelSensor(&sensor) == -1);    /* still running */
    fail_req = 0;
    CHECK(IMP_ISP_DisableSensor() == 0);
    CHECK(IMP_ISP_DisableSensor() == 0);
    CHECK(IMP_ISP_DelSensor(&sensor) == 0);
    CHECK(gISP->opened == 1);
}

/* a call this SoC does not have: -1 / ENOTSUP and no request to the driver (I-06, I-13, I-24, I-34) */
#define REFUSED(call) do { int n = n_ioctl; errno = 0; \
        CHECK((call) == -1 && errno == ENOTSUP && n_ioctl == n); } while (0)

static void test_unsupported(void)
{
    static uint32_t buf[128];
    void *p = buf;

    (void)p;
    CHECK(IMP_ISP_EnableTuning() == 0);
#if defined(PLATFORM_T23) || defined(PLATFORM_T31)
    REFUSED(IMP_ISP_Tuning_SetRawDRC(p));
    REFUSED(IMP_ISP_Tuning_GetRawDRC(p));
    REFUSED(IMP_ISP_Tuning_SetSinterDnsAttr(p));
    REFUSED(IMP_ISP_Tuning_GetSinterDnsAttr(p));
    REFUSED(IMP_ISP_Tuning_SetTemperDnsAttr(p));
    REFUSED(IMP_ISP_Tuning_GetTemperDnsAttr(p));
#else
    REFUSED(IMP_ISP_SetAeAlgoFunc(p));
    REFUSED(IMP_ISP_SetAwbAlgoFunc(p));
    REFUSED(IMP_ISP_Tuning_SetAeTargetList(p));
    REFUSED(IMP_ISP_Tuning_GetAeTargetList(p));
    REFUSED(IMP_ISP_Tuning_SetISPCustomMode(1));
    REFUSED(IMP_ISP_Tuning_GetISPCustomMode(p));
    REFUSED(IMP_ISP_Tuning_EnableDRC(1));
    REFUSED(IMP_ISP_SetFixedContraster(1));
    REFUSED(IMP_ISP_Tuning_GetAeHist_Origin(p));
#if defined(PLATFORM_T20) || defined(PLATFORM_T30)
    REFUSED(IMP_ISP_Tuning_SetModuleControl(p));
    REFUSED(IMP_ISP_Tuning_GetModuleControl(p));
#endif
#if defined(PLATFORM_T30)
    REFUSED(IMP_ISP_Tuning_SetFrontCrop(p));
    REFUSED(IMP_ISP_Tuning_GetFrontCrop(p));
    REFUSED(IMP_ISP_Tuning_GetAeLuma(p));
#endif
#endif
    CHECK(IMP_ISP_DisableTuning() == 0);
}

static void test_values(void)
{
#if defined(PLATFORM_T31)
    /* I-04: the argument is the S_CTRL value, 0 included; an unchanged mode needs no request */
    CHECK(IMP_ISP_Tuning_SetISPProcess(ARG1) == -1);    /* tuning off */
    CHECK(IMP_ISP_EnableTuning() == 0);
    n_ctl = 0;
    CHECK(IMP_ISP_Tuning_SetISPProcess(ARG1) == 0 && n_ctl == 1);
    CHECK(last_ctl[0] == 0x8000164 && last_ctl[1] == 1);
    CHECK(IMP_ISP_Tuning_SetISPProcess(ARG1) == 0 && n_ctl == 1);
    CHECK(IMP_ISP_Tuning_SetISPProcess(NULL) == 0 && n_ctl == 2 && last_ctl[1] == 0);
    CHECK(IMP_ISP_Tuning_SetFWFreeze(1) == 0 && last_ctl[0] == 0x8000165 && last_ctl[1] == 1);
    fail_req = S_CTRL;
    CHECK(IMP_ISP_Tuning_SetFWFreeze(0) == -1);
    fail_req = 0;
    CHECK(IMP_ISP_DisableTuning() == 0);
#endif
#if defined(PLATFORM_T20) || defined(PLATFORM_T30)
    CHECK(IMP_ISP_Tuning_SetAFThreshold(5) == -1);      /* I-07: exported, -1 without tuning */
    CHECK(IMP_ISP_EnableTuning() == 0);
    CHECK(IMP_ISP_Tuning_SetAFThreshold(5) == 0);
    CHECK(IMP_ISP_DisableTuning() == 0);
#endif
#if (defined(PLATFORM_T21) && !defined(PLATFORM_T20)) || defined(PLATFORM_T30)
    {   /* I-21: the values of the zeroed cache are refused without tuning */
        IMPISPDrcAttr drc;

        memset(&drc, 0, sizeof(drc));
        CHECK(IMP_ISP_Tuning_SetRawDRC(&drc) == -1);
#if defined(PLATFORM_T21)
        IMPISPTemperDenoiseAttr tmp;

        memset(&tmp, 0, sizeof(tmp));
        CHECK(IMP_ISP_Tuning_SetTemperDnsCtl(&tmp) == -1);
        CHECK(IMP_ISP_Tuning_SetTemperDnsAttr(&tmp) == -1);
#endif
    }
#endif
#if defined(PLATFORM_T21) && !defined(PLATFORM_T20)
    {   /* I-48: percent -> driver scale -> percent */
        uint8_t blk[T21_SINTER_BLOCK_SIZE];
        uint32_t v;

        for (v = 0; v <= 200; v++) {
            t21_sinter_strength_block(v, blk);
            CHECK(t21_sinter_block_strength(blk) == v);
        }
    }
#endif
#if defined(PLATFORM_T30)
    /* I-20: no Temper buffer (EnableTuning without a sensor): the vflip leaves Temper alone */
    CHECK(IMP_ISP_EnableTuning() == 0);
    n_ctl = 0;
    fail_req = TUNING;                          /* Temper GET / SET fail, the flip itself is an S_CTRL */
    CHECK(IMP_ISP_Tuning_SetISPVflip(1) == 0 && n_ctl == 1);
    fail_req = 0;
    CHECK(IMP_ISP_DisableTuning() == 0);
#endif
}

/* I-36 / I-41: DisableMovestate without a captured block sends no block (vendor: zeros with the enable bytes) */
static void test_movestate(void)
{
    CHECK(IMP_ISP_EnableTuning() == 0);
    last_ctl[0] = last_ctl[1] = 0;
    CHECK(IMP_ISP_Tuning_DisableMovestate() == 0);
    CHECK(last_ctl[0] == 1);                    /* only the read of the running mode */
    CHECK(IMP_ISP_Tuning_EnableMovestate() == 0);
    CHECK(last_ctl[0] == 0 && last_ctl[1] == 0x800002c);
    last_ctl[1] = 0;
    CHECK(IMP_ISP_Tuning_DisableMovestate() == 0);
    CHECK(last_ctl[0] == 0 && last_ctl[1] == 0x800002c);
    CHECK(IMP_ISP_DisableTuning() == 0);
}

int main(void)
{
    api_thread = pthread_self();
    setvbuf(stdout, NULL, _IONBF, 0);
    strcpy(sensor.name, "sc2336");
    /* I-10: a failed open leaves nothing behind that the next one takes for a device */
    open_fails = 1;
    CHECK(IMP_ISP_Open() == -1);
    CHECK(IMP_ISP_Open() == -1);
    open_fails = 0;
    CHECK(IMP_ISP_Open() == 0 && gISP != NULL && gISP->fd >= 0);
    test_sensor_buffers();
    test_state();
    test_unsupported();
    test_values();
    test_movestate();
    if (failures)
        return 1;
    puts("isp_state_test: ok");
    return 0;
}
