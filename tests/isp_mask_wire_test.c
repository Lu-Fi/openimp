/*
 * isp_mask_wire_test - IMP_ISP_EnableSensor and IMP_ISP_EnableTuning tell the
 * ISP mask code that the masks have to go out again (#2456).  The sensor calls
 * of T32 / T33, T40 and T41 against a driver that answers 0 (T31 and T23
 * share isp_tseries.c: isp_mask_clip_test.c).
 */
#include <stdarg.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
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
void OpenIMP_ISP_MaskSensorOn(int num, int restart)
{
    last = num;
    if (restart)
        restarts++;
    else
        tunings++;
}
void OpenIMP_ISP_MaskReset(void) {}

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
    CHECK(IMP_ISP_AddSensor(IMPVI_MAIN, &s) == 0);
    CHECK(IMP_ISP_EnableSensor(IMPVI_MAIN, &s) == 0);
    CHECK(restarts == 1 && last == 0);
    CHECK(IMP_ISP_DisableSensor(IMPVI_MAIN) == 0 && restarts == 1);
    CHECK(IMP_ISP_EnableSensor(IMPVI_MAIN, &s) == 0 && restarts == 2);
#if !defined(PLATFORM_T32)     /* there in openimp_t32_tuning.c */
    CHECK(IMP_ISP_EnableTuning() == 0 && tunings == 1);
#endif
    puts("isp mask wire: ok");
    return 0;
}
