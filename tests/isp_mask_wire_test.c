/*
 * isp_mask_wire_test - IMP_ISP_EnableSensor and IMP_ISP_EnableTuning tell the
 * ISP mask code that the masks have to go out again (#2456).  The sensor calls
 * of T32 / T33, T40 and T41 against a driver that answers 0 (T31 and T23
 * share isp_tseries.c: isp_mask_clip_test.c).  And the lock order: the mask code
 * is never entered with the ISP lock held.
 */
#include <pthread.h>
#include <stdarg.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <time.h>
#include <imp/imp_common.h>
#include <imp/imp_isp.h>

#if defined(PLATFORM_T32)
#include "t32/openimp_t32_ioctl.h"
int OpenIMP_T32_BinOpen(void) { return 0; }
int OpenIMP_T32_BinAddSensor(int num, const char *name) { (void)num; (void)name; return 0; }
void OpenIMP_T32_LdcAddSensor(int fd, int num, uint32_t w, uint32_t h) { (void)fd; (void)num; (void)w; (void)h; }
#endif

#define FAKE_FD 977
static int restarts, tunings, last = -9, ioctls;
/* The mask code holds its own lock while it asks for the picture size and
 * sends, so it is entered without the ISP lock: a second thread takes that lock
 * while the first is inside the mask code. */
static int held, resets;
#if defined(PLATFORM_T32)
int OpenIMP_T32_SensorState(int num);
static void *isp_lock_user(void *arg) { (void)OpenIMP_T32_SensorState(0); return arg; }
#else
int OpenIMP_P1_TuningEnabled(void);
static void *isp_lock_user(void *arg) { (void)OpenIMP_P1_TuningEnabled(); return arg; }
#endif
static void lock_check(void)
{
    struct timespec until;
    pthread_t th;

    clock_gettime(CLOCK_REALTIME, &until);
    until.tv_sec += 3;
    if (pthread_create(&th, NULL, isp_lock_user, NULL) != 0 || pthread_timedjoin_np(th, NULL, &until) != 0)
        held++;
}

void OpenIMP_ISP_MaskSensorOn(int num, int restart)
{
    lock_check();
    last = num;
    if (restart)
        restarts++;
    else
        tunings++;
}
void OpenIMP_ISP_MaskReset(void) { resets++; lock_check(); }

int openimp_log_level;
int IMP_Log_Get_Option(void) { return 0; }
void imp_log_emit(int prio, const char *tag, const char *fmt, ...) { (void)prio; (void)tag; (void)fmt; }
void imp_log_fun(int level, int option, int type, ...) { (void)level; (void)option; (void)type; }
void kmsg_trace(const char *fmt, ...) { (void)fmt; }

int __real_ioctl(int fd, unsigned long req, void *arg);
int __wrap_ioctl(int fd, unsigned long req, void *arg)
{
    if (fd != FAKE_FD)
        return __real_ioctl(fd, req, arg);
    ioctls++;
#if defined(PLATFORM_T32)
    if (req == OI_T32_IOC_DRIVER_VERSION) {
        strcpy(((T32IocDriverVersion *)arg)->soc, "PRJ007");
        strcpy(((T32IocDriverVersion *)arg)->version, "20251107a");
    } else if (req == OI_T32_IOC_ENUMINPUT) {
        strcpy(((T32IocEnumInput *)arg)->name, "gc2053");
    }
#endif
    return 0;
}
int __real_open(const char *path, int flags, ...);
int __wrap_open(const char *path, int flags, ...)
{
    return path && !strncmp(path, "/dev/", 5) ? FAKE_FD : __real_open(path, flags);
}

#if !defined(PLATFORM_T32)
#include <imp/imp_framesource.h>
int OpenIMP_FS_IspOutputSize(int chn, uint32_t *w, uint32_t *h);
int OpenIMP_T41_IvdcFsCreate(int chn) { (void)chn; return 0; }
void OpenIMP_T41_IvdcFsDestroy(int chn) { (void)chn; }
int OpenIMP_T41_IvdcFsDirect(int chn) { (void)chn; return 0; }
/* #2475: the size the masks are cut to is the picture, not a crop that is dropped */
static int picture_size(int pw, int ph, int scl, int sw, int sh, int cx, int cy, int cw, int ch, uint32_t ww, uint32_t wh)
{
    IMPFSChnAttr a;
    uint32_t w = 0, h = 0;
    int rc;

    memset(&a, 0, sizeof(a));
    a.picWidth = pw;
    a.picHeight = ph;
    a.pixFmt = PIX_FMT_NV12;
    a.outFrmRateNum = 25;
    a.outFrmRateDen = a.nrVBs = 1;
    a.scaler.enable = scl;
    a.scaler.outwidth = sw;
    a.scaler.outheight = sh;
    a.crop.enable = cw != 0;
    a.crop.left = cx;
    a.crop.top = cy;
    a.crop.width = cw;
    a.crop.height = ch;
    if (IMP_FrameSource_CreateChn(1, &a) != 0)
        return -1;
    rc = OpenIMP_FS_IspOutputSize(1, &w, &h);
    IMP_FrameSource_DestroyChn(1);
    if (rc || w != ww || h != wh)
        fprintf(stderr, "picture %dx%d scaler %dx%d crop %dx%d: masks cut to %ux%u, picture is %ux%u\n",
                pw, ph, sw, sh, cw, ch, w, h, ww, wh);
    return rc || w != ww || h != wh;
}
#endif

#define CHECK(c) do { if (!(c)) { fprintf(stderr, "FAIL %s:%d %s (restarts %d tunings %d input %d ioctls %d)\n", \
                      __FILE__, __LINE__, #c, restarts, tunings, last, ioctls); return 1; } } while (0)
int main(void)
{
    static IMPSensorInfo s;

    strcpy(s.name, "gc2053");
    s.cbus_type = TX_SENSOR_CONTROL_INTERFACE_I2C;
    strcpy(s.i2c.type, "gc2053");
    s.i2c.addr = 0x37;
    CHECK(IMP_ISP_Open() == 0);
    CHECK(resets == 1 && !held);        /* lock order: isp_mask_lock, then the ISP lock */
    CHECK(IMP_ISP_Open() == 0 && resets == 1);
    CHECK(IMP_ISP_AddSensor(IMPVI_MAIN, &s) == 0);
    CHECK(IMP_ISP_EnableSensor(IMPVI_MAIN, &s) == 0);
    CHECK(restarts == 1 && last == 0);
    CHECK(IMP_ISP_DisableSensor(IMPVI_MAIN) == 0 && restarts == 1);
    CHECK(IMP_ISP_EnableSensor(IMPVI_MAIN, &s) == 0 && restarts == 2);
#if !defined(PLATFORM_T32)     /* there in openimp_t32_tuning.c */
    CHECK(IMP_ISP_EnableTuning() == 0 && tunings == 1);
#endif
#if !defined(PLATFORM_T32)
    CHECK(picture_size(640, 360, 0, 0, 0, 0, 0, 0, 0, 640, 360) == 0);
    CHECK(picture_size(640, 360, 1, 640, 360, 0, 0, 0, 0, 640, 360) == 0);
    CHECK(picture_size(640, 360, 1, 640, 360, 0, 0, 1920, 1080, 640, 360) == 0);    /* whole sensor (#528) */
    CHECK(picture_size(320, 176, 1, 480, 270, 16, 90, 320, 176, 320, 176) == 0);
#endif
    CHECK(!held);
    puts("isp mask wire: ok");
    return 0;
}
