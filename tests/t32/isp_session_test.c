/*
 * Host test of the ISP session state on T32 / T33 (openimp #2340): openimp_t32_isp.c, _isp_ctl.c and _tuning.c
 * against a fake driver.  Error unwind of AddSensor / EnableSensor, what a Close ends, SetISPBypass before Open,
 * and the offline LDC jobs.
 */
#include <errno.h>
#include <pthread.h>
#include <stdarg.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <unistd.h>

#include <imp/imp_common.h>
#include <imp/imp_isp.h>
#include "dma_alloc.h"
#include "t32/openimp_t32_ioctl.h"

#if defined(PLATFORM_T33)
#define SOC "PRJ008"
#else
#define SOC "PRJ007"
#endif
#define IOC_LDC_MODE 0xc00454b8u
#define IOC_BYPASS   0x80085418u
#define IOC_CAMERA   0xc0045415u
#define I2D_START    0x2000446au

int32_t IMP_ISP_LDC_OfflineInit(int mode);
int32_t IMP_ISP_LDC_OfflineCreateJob(void *attr);
int32_t IMP_ISP_LDC_OfflineDestroyJob(uint32_t job);
int32_t IMP_ISP_LDC_OfflineSubmitTask(void *task);

static int failures;
#define CHECK(c) do { if (!(c)) { printf("FAIL %d: %s\n", __LINE__, #c); failures++; } } while (0)

static uint32_t fail_req;
static int n_bypass, bypass_val[2], bin_add, bin_del, algo_on, algo_starts, algo_refuse, no_algo_ioctl, slow_task;
static const void *algo_rec[2];
static volatile int in_task;

int OpenIMP_T32_BinOpen(void) { return 0; }
void OpenIMP_T32_BinClose(void) { }
int OpenIMP_T32_BinAddSensor(IMPVI_NUM num, const char *s) { (void)num; (void)s; bin_add++; return 0; }
void OpenIMP_T32_BinDelSensor(IMPVI_NUM num) { (void)num; bin_del++; }
void OpenIMP_P1_AlgoStart(int fd, int num) { (void)fd; (void)num; algo_on++; algo_starts++; }
void OpenIMP_P1_AlgoStop(int fd, int num) { (void)fd; (void)num; algo_on--; }
int OpenIMP_P1_AlgoRegister(int num, int kind, const void *rec)
{
    (void)num;
    algo_rec[kind] = rec;
    return algo_refuse ? -1 : 0;
}
int openimp_log_level = -1;
void imp_log_emit(int prio, const char *tag, const char *fmt, ...) { (void)prio; (void)tag; (void)fmt; }

int __wrap_open(const char *path, int flags, ...) { (void)path; (void)flags; return dup(0); }

int __wrap_ioctl(int fd, unsigned long r, ...)
{
    uint32_t req = (uint32_t)r;
    va_list ap;
    void *p;

    (void)fd;
    va_start(ap, r);
    p = va_arg(ap, void *);
    va_end(ap);
    if (req == IOC_BYPASS) {
        n_bypass++;
        memcpy(bypass_val, p, 8);
    }
    if (req == 0xc004541du || req == 0xc0045425u) {     /* AE / AWB library open: only the version 0 probe here */
        CHECK(((uint32_t *)p)[0] == 0);
        errno = no_algo_ioctl ? ENOTTY : EINVAL;
        return -1;
    }
    if (req == fail_req) {
        errno = EINVAL;
        return -1;
    }
    if (req == OI_T32_IOC_DRIVER_VERSION) {
        strcpy((char *)p, SOC);
        strcpy((char *)p + 32, "20251107a");
    } else if (req == OI_T32_IOC_ENUMINPUT) {
        if (((T32IocEnumInput *)p)->index > 0) {
            errno = EINVAL;
            return -1;
        }
        strcpy(((T32IocEnumInput *)p)->name, "sc2336");
    } else if ((req == I2D_START || req == 2) && slow_task) {
        in_task = 1;
        usleep(300000);
        in_task = 0;
    }
    return 0;
}

static uint32_t new_job(void)
{
    static uint32_t a[37];

    memset(a, 0, sizeof(a));
    a[0] = 1;                   /* I2D */
    a[1] = 1080u << 16 | 1920u;
    (void)IMP_ISP_LDC_OfflineCreateJob(a);      /* T33: f004 also on success (vendor) */
    return a[36];
}

static int32_t run(uint32_t job)
{
    uint32_t t[8] = { job, 1, 2, 3, 4, 1920u << 16 | 1920u, 0, 1 };

    return IMP_ISP_LDC_OfflineSubmitTask(t);
}

static void *task_thread(void *arg)
{
    CHECK(run(*(uint32_t *)arg) == 0);
    return NULL;
}

int main(void)
{
    IMPSensorInfo s;
    IMPISPOpsMode on = IMPISP_OPS_MODE_ENABLE, got = IMPISP_OPS_MODE_DISABLE;
    IMPISPCameraInputMode cam, cam2;
    IMPISPLDCMode mode;
    uint32_t job[3];
    pthread_t th;
    int i;

    setvbuf(stdout, NULL, _IONBF, 0);
    memset(&s, 0, sizeof(s));
    strcpy(s.name, "sc2336");

    /* I-60: SetISPBypass before Open reaches the driver with AddSensor (vendor: kept and replayed there) */
    CHECK(IMP_ISP_SetISPBypass(IMPVI_MAIN, &on) == 0 && n_bypass == 0);
    CHECK(IMP_ISP_Open() == 0);
    /* I-50: S_INPUT fails after the IQ bin was loaded: the bin buffers are given back */
    fail_req = OI_T32_IOC_S_INPUT;
    CHECK(IMP_ISP_AddSensor(IMPVI_MAIN, &s) == -1);
    CHECK(bin_add == 1 && bin_del == 1);
    CHECK(n_bypass == 1 && bypass_val[0] == 1 && bypass_val[1] == 0);
    fail_req = 0;
    CHECK(IMP_ISP_AddSensor(IMPVI_MAIN, &s) == 0 && n_bypass == 1);
    /* I-03 / T-02 (#2331): the records of the application reach the algorithm threads, on T32 too */
    {
        IMPISPAeAlgoFunc ae;
        IMPISPAwbAlgoFunc awb;

        memset(&ae, 0, sizeof(ae));
        memset(&awb, 0, sizeof(awb));
        CHECK(IMP_ISP_SetAeAlgoFunc(IMPVI_MAIN, &ae) == 0 && algo_rec[0] == &ae);
        CHECK(IMP_ISP_SetAwbAlgoFunc(IMPVI_MAIN, &awb) == 0 && algo_rec[1] == &awb);
        algo_refuse = 1;        /* OPENIMP_ISP_ALGO_FUNC=0 */
        CHECK(IMP_ISP_SetAeAlgoFunc(IMPVI_MAIN, &ae) == -1 && IMP_ISP_SetAwbAlgoFunc(IMPVI_MAIN, &awb) == -1);
        algo_refuse = 0;
        /* a driver without the library ioctls: an honest error, nothing registered; NULL still clears */
        algo_rec[0] = algo_rec[1] = &s;
        no_algo_ioctl = 1;
        errno = 0;
        CHECK(IMP_ISP_SetAeAlgoFunc(IMPVI_MAIN, &ae) == -1 && errno == ENOTSUP && algo_rec[0] == &s);
        errno = 0;
        CHECK(IMP_ISP_SetAwbAlgoFunc(IMPVI_MAIN, &awb) == -1 && errno == ENOTSUP && algo_rec[1] == &s);
        CHECK(IMP_ISP_SetAeAlgoFunc(IMPVI_MAIN, NULL) == 0 && algo_rec[0] == NULL);
        no_algo_ioctl = 0;
    }
    /* I-54: the custom AE / AWB threads end when the start fails later */
    fail_req = OI_T32_IOC_LINKS_STREAMON;
    CHECK(IMP_ISP_EnableSensor(IMPVI_MAIN, &s) == -1 && algo_on == 0 && algo_starts == 1);
    fail_req = 0;
    CHECK(IMP_ISP_EnableSensor(IMPVI_MAIN, &s) == 0);
    CHECK(IMP_ISP_DisableSensor(IMPVI_MAIN) == 0);
    CHECK(IMP_ISP_DelSensor(IMPVI_MAIN, &s) == 0);

    /* I-60: a refused LDC mode is not recorded; the settings end with the session */
    fail_req = IOC_LDC_MODE;
    CHECK(IMP_ISP_LDC_SetMode(IMPISP_OFFLINE_MODE) != 0);
    CHECK(IMP_ISP_LDC_GetMode(&mode) != 0);
    fail_req = 0;
    /* #2519: OfflineInit answers f009 (-4087) until SetMode(offline), for 0 and 1, as the vendor: T33 2.0.2.1
     * 0x1000dc -> 0x100340, T32 2.2.0 0xfc338 -> 0xfc800 (the mode record is not 1) */
    CHECK(IMP_ISP_LDC_OfflineInit(0) == -4087 && IMP_ISP_LDC_OfflineInit(1) == -4087);
    CHECK(IMP_ISP_LDC_SetMode(IMPISP_ONLINE_MODE) == 0);
    CHECK(IMP_ISP_LDC_OfflineInit(0) == -4087 && IMP_ISP_LDC_OfflineInit(1) == -4087);
    memset(&cam, 0, sizeof(cam));
    cam.sensor_num = 1;
    CHECK(IMP_ISP_SetCameraInputMode(&cam) == 0);
    CHECK(IMP_ISP_Close() == 0);
    CHECK(IMP_ISP_Open() == 0);
    CHECK(IMP_ISP_LDC_GetMode(&mode) != 0);
    CHECK(IMP_ISP_LDC_SetMode(IMPISP_OFFLINE_MODE) == 0);
    CHECK(IMP_ISP_GetCameraInputMode(&cam2) == 0 && cam2.sensor_num == 0);
    CHECK(IMP_ISP_EnableTuning() == 0);
    CHECK(IMP_ISP_GetISPBypass(IMPVI_MAIN, &got) == 0 && got == IMPISP_OPS_MODE_DISABLE);
    CHECK(IMP_ISP_DisableTuning() == 0);

    /* I-58: every job has its handle, a destroyed one is gone, OfflineInit(0) works when none is left */
    CHECK(IMP_ISP_LDC_OfflineInit(1) == 0);
    for (i = 0; i < 3; i++)
        job[i] = new_job();
    CHECK(job[0] && job[1] && job[2] && job[0] != job[1] && job[1] != job[2]);
    CHECK(run(job[0]) == 0 && run(job[1]) == 0 && run(job[2]) == 0);
    CHECK(IMP_ISP_LDC_OfflineDestroyJob(job[1]) == 0);
    CHECK(IMP_ISP_LDC_OfflineDestroyJob(job[1]) != 0 && run(job[1]) != 0);
    CHECK(run(job[2]) == 0);
    job[1] = new_job();
    CHECK(run(job[1]) == 0);
    /* I-59: DestroyJob waits for a running task of the engine */
    slow_task = 1;
    pthread_create(&th, NULL, task_thread, &job[0]);
    while (!in_task)
        usleep(1000);
    CHECK(IMP_ISP_LDC_OfflineDestroyJob(job[0]) == 0 && !in_task);
    pthread_join(th, NULL);
    slow_task = 0;
    CHECK(IMP_ISP_LDC_OfflineInit(0) != 0);
    CHECK(IMP_ISP_LDC_OfflineDestroyJob(job[1]) == 0 && IMP_ISP_LDC_OfflineDestroyJob(job[2]) == 0);
    for (i = 0; i < 300; i++)
        CHECK(IMP_ISP_LDC_OfflineDestroyJob(new_job()) == 0);
    CHECK(IMP_ISP_LDC_OfflineInit(0) == 0);
    CHECK(IMP_ISP_Close() == 0);
    if (failures)
        return 1;
    printf("isp_session_test %s: ok\n", SOC);
    return 0;
}
