/*
 * Host test of the per-session ISP tuning caches and two getters
 * (review findings I-19, I-31, I-32).
 *
 * T20/T10 (3.12.0 EnableTuning 0x5c990-0x5c9b0) and T30 (1.0.5 0xc80c0-
 * 0xc80e0) start every tuning session with a zeroed tuning block that holds
 * the "last value" caches.  After DisableTuning + EnableTuning a Set with the
 * value of the previous session must reach the driver again (T20: RawDRC
 * mode, Temper type, WDR mode; T30: WDR mode).
 *
 * GetSensorAttr is -1 without a tuning session on every T-series build; on
 * T31 (1.1.6 0x978e4) the ioctl result is returned as is.  GetBcshHue and
 * GetAE_IT_MAX keep the caller's value when the read fails (T31 1.1.6
 * 0x96e58, 0x9594c).
 *
 * Runs src/isp/isp_tseries.c against fake ioctl/open/close/mmap/munmap and
 * pthread_create/pthread_join (no tuning worker thread).
 */
#include <errno.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <sys/mman.h>

#include "core/globals.h"
#include "imp/imp_isp.h"
#include "isp/isp_tseries_dev.h"

#define S_CTRL 0xc008561cUL
#define TUNING 0xc00c56c6UL

int IMP_ISP_Tuning_GetAE_IT_MAX(uint32_t *it_max);

int IMP_Log_Get_Option(void) { return 0; }
void imp_log_fun(int level, int option, int type, ...) { (void)level; (void)option; (void)type; }
void *IMP_Alloc(void *info, int size, const char *owner) { (void)info; (void)size; (void)owner; return NULL; }
int DMA_FreePhys(uint32_t phys) { (void)phys; return 0; }
int openimp_video_drop_set(void (*cb)(void)) { (void)cb; return 0; }
int IMP_Encoder_RequestIDR(int chn) { (void)chn; return 0; }

ISPDevice *gISP;
static ISPDevice dev;
static int failures;
#define CHECK(c, m) do { if (!(c)) { printf("FAIL: %s\n", m); failures++; } } while (0)

static int n_set[4];            /* S_CTRL count per watched id */
static const int32_t watched[4] = { 0x98e910, 0x98e90c, 0x98e912, 0x8000169 };
static int fail_all;            /* every ioctl fails with -1 */

int __wrap_ioctl(int fd, unsigned long req, ...)
{
    int32_t *p;
    __builtin_va_list ap;
    int i;

    (void)fd;
    __builtin_va_start(ap, req);
    p = __builtin_va_arg(ap, int32_t *);
    __builtin_va_end(ap);
    if (fail_all) {
        errno = EINVAL;
        return -1;
    }
    if (req == S_CTRL) {
        for (i = 0; i < 4; i++)
            n_set[i] += p[0] == watched[i];
    }
    if (req == TUNING && p[0] == 1 && p[1] == 0x8000045) {
        IMPISPSENSORAttr *a = *(IMPISPSENSORAttr **)&p[2];
        a->hts = 2200; a->vts = 1125; a->fps = (25u << 16) | 1u;
        a->width = 1920; a->height = 1080;
    }
    return 0;
}

static int fake_fd = 40;
int __wrap_open(const char *path, int flags, ...) { (void)path; (void)flags; return ++fake_fd; }
int __wrap_close(int fd) { (void)fd; return 0; }
static uint8_t fake_regs[0x1b000];
void *__wrap_mmap(void *a, size_t l, int p, int f, int fd, off_t o)
{
    (void)a; (void)l; (void)p; (void)f; (void)fd; (void)o;
    return fake_regs;
}
int __wrap_munmap(void *a, size_t l) { (void)a; (void)l; return 0; }
int __wrap_pthread_create(void *t, const void *at, void *(*fn)(void *), void *arg)
{
    (void)t; (void)at; (void)fn; (void)arg;
    return 0;
}
int __wrap_pthread_join(unsigned long t, void **r) { (void)t; (void)r; return 0; }

static int __attribute__((unused)) session(void)
{
    if (IMP_ISP_EnableTuning() != 0)
        return -1;
    return gISP->tuning != NULL && gISP->tuning_state == 2 ? 0 : -1;
}

int main(void)
{
    IMPISPSENSORAttr sa;

    memset(&dev, 0, sizeof(dev));
    gISP = &dev;

    /* I-32: no tuning session -> -1, caller's struct untouched */
    memset(&sa, 0x5a, sizeof(sa));
    CHECK(IMP_ISP_Tuning_GetSensorAttr(&sa) == -1, "GetSensorAttr without tuning -> -1");
    CHECK(sa.width == 0x5a5a5a5a, "GetSensorAttr without tuning keeps the struct");
    CHECK(IMP_ISP_Tuning_GetSensorAttr(NULL) == -1, "GetSensorAttr(NULL) -> -1");

#if defined(PLATFORM_T31)
    {
        static uint8_t tuning_obj[0x40];
        unsigned char hue = 77;
        uint32_t itmax = 1234;

        dev.tuning = tuning_obj;
        dev.tuning_fd = 55;
        dev.tuning_state = 2;
        CHECK(IMP_ISP_Tuning_GetSensorAttr(&sa) == 0 && sa.width == 1920 &&
              sa.height == 1080 && sa.vts == 1125, "T31 GetSensorAttr: driver answer");
        fail_all = 1;
        CHECK(IMP_ISP_Tuning_GetSensorAttr(&sa) == -1, "T31 GetSensorAttr: ioctl error passed on");
        /* I-31 */
        CHECK(IMP_ISP_Tuning_GetBcshHue(&hue) == -1 && hue == 77, "GetBcshHue keeps the byte on error");
        CHECK(IMP_ISP_Tuning_GetAE_IT_MAX(&itmax) == -1 && itmax == 1234,
              "GetAE_IT_MAX keeps the value on error");
        fail_all = 0;
    }
#else
    CHECK(session() == 0, "EnableTuning 1");
    CHECK(IMP_ISP_Tuning_GetSensorAttr(&sa) == 0, "GetSensorAttr with tuning -> 0");
    CHECK(IMP_ISP_Tuning_SetWDRAttr(IMPISP_TUNING_OPS_MODE_ENABLE) == 0, "SetWDRAttr 1");
#if defined(PLATFORM_T20)
    {
        IMPISPDrcAttr drc;
        IMPISPTemperDenoiseAttr tmp;

        memset(&drc, 0, sizeof(drc));
        drc.mode = IMPISP_DRC_MEDIUM;
        memset(&tmp, 0, sizeof(tmp));
        tmp.type = IMPISP_TEMPER_AUTO;
        CHECK(IMP_ISP_Tuning_SetRawDRC(&drc) == 0, "SetRawDRC 1");
        CHECK(IMP_ISP_Tuning_SetTemperDnsCtl(&tmp) == 0, "SetTemperDnsCtl 1");
        CHECK(IMP_ISP_Tuning_SetRawDRC(&drc) == 0 && n_set[0] == 1,
              "same DRC mode in one session: one driver call");
        CHECK(IMP_ISP_DisableTuning() == 0 && session() == 0, "Disable + EnableTuning");
        CHECK(IMP_ISP_Tuning_SetRawDRC(&drc) == 0 && n_set[0] == 2,
              "DRC mode re-sent after EnableTuning");
        CHECK(IMP_ISP_Tuning_SetTemperDnsCtl(&tmp) == 0 && n_set[1] == 2,
              "Temper type re-sent after EnableTuning");
        CHECK(IMP_ISP_Tuning_SetWDRAttr(IMPISP_TUNING_OPS_MODE_ENABLE) == 0 && n_set[2] == 2,
              "T20 WDR mode re-sent after EnableTuning");
    }
#else
    CHECK(IMP_ISP_Tuning_SetWDRAttr(IMPISP_TUNING_OPS_MODE_ENABLE) == 0 && n_set[3] == 1,
          "same WDR mode in one session: one driver call");
    CHECK(IMP_ISP_DisableTuning() == 0 && session() == 0, "Disable + EnableTuning");
    CHECK(IMP_ISP_Tuning_SetWDRAttr(IMPISP_TUNING_OPS_MODE_ENABLE) == 0 && n_set[3] == 2,
          "T30 WDR mode re-sent after EnableTuning");
#endif
    IMP_ISP_DisableTuning();
#endif

    if (failures == 0)
        printf("isp tune cache: all checks passed\n");
    return failures ? 1 : 0;
}
