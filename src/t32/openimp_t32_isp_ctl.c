/*
 * OpenIMP T32/T33 ISP control calls of the 2.x API (#54 #55 #58 T33, #39 #40 T32; batch Q1 of
 * audit t33backlog/PLAN.md): driver mode, one-shot, power-management mode, LDC mode record,
 * camera input mode, WDR_OPEN, custom AE/AWB records, GPIO switch, AddSensor replay helpers,
 * internal channel attribute, ISP-OSD allocation.
 *
 * Behaviour as vendor libimp 2.0.2.1 (T33) shows it in QEMU -M ingenic-t33 with the same apitest
 * (case t33pass; the vendor library on the vendor module is the reference): return codes, argument
 * order, and the /dev/tx-isp commands listed below (open-tx-isp driver/t32 serves all of them).
 * No vendor code copied.
 *
 *   GET_DriverMode   0xc004543d  value != 0 -> one-shot
 *   OneShot*         0xc004543c  the VALUE 1 enable / 0 disable / 2 tick as argument
 *   LDC_SetMode      0xc00454b8  &mode
 *   PM_Set/GetMode   0xc0045431 / 0xc0045432  {mode, vinum}  (T33: the "t32v" chip path)
 *   PM_WaitAllDone   0xc0045433  {1, 0}
 *   SetCameraInputMode 0xc0045415  the struct, cached for GetCameraInputMode
 *   GPIOSwitchConfig 0xc00454cb  {vinum, cfg[0], cfg[1], 0};  GPIOSwitchTrigger 0xc00454cc {1, vinum}
 *   Get/SetInternalChnAttr 0xc0045430 / 0xc004542f  the attribute block
 *   ISP_OSD_Alloc    reserved memory of len bytes, filled from src, *out = physical address
 *
 * The chip-class rules of the vendor library (get_cpu_id): the T32/T33 ISP has no WDR, so
 * WDR_OPEN after IMP_ISP_Open only logs and answers 0; the T33 takes the "t32v" PM path (ioctl),
 * the T32 the one-shot path (PM mode 0 = one-shot off, 1 = one-shot on + tick).
 */
#include <errno.h>
#include <pthread.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#include <fcntl.h>
#include <stdio.h>
#include <sys/ioctl.h>
#include <sys/mman.h>
#include <unistd.h>

#include <imp/imp_common.h>
#include <imp/imp_isp.h>

#include "dma_alloc.h"
#include "imp_log_int.h"
#include "t32/openimp_t32_isp.h"
#include "t32/openimp_t32_ioctl.h"

#if !defined(PLATFORM_T32)
#error "openimp_t32_isp_ctl.c is the PLATFORM_T32 build only"
#endif

#define TAG "T32-ISPCTL"

#define E_IOCTL  ((int32_t)0xfffff001)
#define E_FIELD  ((int32_t)0xfffff004)
#define E_OPEN   ((int32_t)0xfffff008)
#define E_STATE  ((int32_t)0xfffff009)
#define E_VI     ((int32_t)0xfffff00c)

#define IOC_INTERNAL_SET 0xc004542fu
#define IOC_INTERNAL_GET 0xc0045430u
#define IOC_PM_SET       0xc0045431u
#define IOC_PM_GET       0xc0045432u
#define IOC_PM_WAIT      0xc0045433u
#define IOC_ONESHOT      0xc004543cu
#define IOC_DRIVER_MODE  0xc004543du
#define IOC_CAMERA_INPUT 0xc0045415u
#define IOC_LDC_MODE     0xc00454b8u
#define IOC_GPIO_CONFIG  0xc00454cbu
#define IOC_GPIO_TRIGGER 0xc00454ccu

#define VI_MAX 4

static pthread_mutex_t ctl_lock = PTHREAD_MUTEX_INITIALIZER;
static int ldc_mode_rec = 2;                    /* no mode set yet: GetMode refuses */
static int ldc_off_open(void);                  /* the offline LDC node is open (ctl_lock held) */
static IMPISPCameraInputMode cam_input;         /* last mode the driver accepted */
static int cam_input_set;
static struct {
    int ae_on, awb_on;
    IMPISPAeAlgoFunc ae;
    IMPISPAwbAlgoFunc awb;
} algo[VI_MAX];

static int isp_ioctl(uint32_t req, void *arg, const char *name)
{
    int fd = OpenIMP_T32_IspFd();

    if (fd < 0)
        return -1;
    if (ioctl(fd, req, arg) != 0) {
        IMP_LOG_ERR(TAG, "%s (0x%08x): %s", name, req, strerror(errno));
        return -1;
    }
    return 0;
}

/* vendor "sensor state >= 3": the sensor of this VI is enabled */
static int sensor_running(int vinum)
{
    return OpenIMP_T32_SensorState(vinum) >= 2;
}

/* ---- driver mode / one-shot ------------------------------------------- */
int32_t IMP_ISP_GET_DriverMode(IMPISPDriverMode *mode)
{
    int32_t v = 0;

    if (OpenIMP_T32_IspFd() < 0)
        return E_STATE;
    if (!mode)
        return E_IOCTL;
    if (isp_ioctl(IOC_DRIVER_MODE, &v, "GET_DRIVER_MODE") != 0)
        return E_IOCTL;
    *mode = v ? IMPISP_DRIVER_ONESHOT_MODE : IMPISP_DRIVER_NORMAL_MODE;
    return 0;
}

static int32_t oneshot(intptr_t what, const char *name)
{
    int fd = OpenIMP_T32_IspFd();

    if (fd < 0)
        return E_OPEN;
    /* the value itself is the argument (no pointer), as the vendor passes it */
    if (ioctl(fd, IOC_ONESHOT, (void *)what) != 0) {
        IMP_LOG_ERR(TAG, "%s: %s", name, strerror(errno));
        return E_IOCTL;
    }
    return 0;
}

int32_t IMP_ISP_OneShotEnable(void)  { return oneshot(1, "OneShotEnable"); }
int32_t IMP_ISP_OneShotDisable(void) { return oneshot(0, "OneShotDisable"); }
int32_t IMP_ISP_OneShotTick(void)    { return oneshot(2, "OneShotTick"); }

/* ---- power-management mode -------------------------------------------- */
#if !defined(PLATFORM_T33)
static void (*onebyone_cb)(IMPVI_NUM num, IMPISPOneByOneMode mode, void *data);
#endif
static int32_t pm_ioctl(unsigned vinum, uint32_t req, int32_t *mode, const char *name)
{
    int32_t a[2];

    if (vinum >= VI_MAX)
        return E_VI;
    if (!sensor_running((int)vinum))
        return E_STATE;
    a[0] = *mode;
    a[1] = (int32_t)vinum;
    if (isp_ioctl(req, a, name) != 0)
        return E_IOCTL;
    *mode = a[0];
    return 0;
}

/* vendor 2.2.0 (IMP_ISP_PM_SetMode @ 0x00142f34, GetMode @ 0x00143530): is_t32v_chip() is 0 only for get_cpu_id 0x13 / 0x14
 * (T33-VL / T33-VN); every T32 and the other T33 take the driver path: VI >= 4 f00c, sensor state < 3 f009, ioctl 0xc0045431 /
 * 0xc0045432 {mode, vinum}, failure f001.  (An earlier T32 build took the one-shot path of the T33-V chips, whose ONEBYONE
 * callback therefore never runs here: QEMU A/B 2026-11-28, the vendor library on the open module echoes the caller's value.) */
int32_t IMP_ISP_PM_SetMode(IMPVI_NUM num, IMPISPPMAttr *attr)
{
    int32_t m;

    if (!attr)
        return E_STATE;
    m = (int32_t)*attr;
    return pm_ioctl((unsigned)num, IOC_PM_SET, &m, "PM_SET_MODE");
}

int32_t IMP_ISP_PM_GetMode(IMPVI_NUM num, IMPISPPMAttr *attr)
{
    int32_t m, rc;

    if (!attr)
        return E_STATE;
    m = (int32_t)*attr;
    rc = pm_ioctl((unsigned)num, IOC_PM_GET, &m, "PM_GET_MODE");
    if (rc == 0)
        *attr = (IMPISPPMAttr)m;
    return rc;
}

#if !defined(PLATFORM_T33)
/* T32 2.2.0 (0x12c4c0): ISP not open f008; tuning not enabled f005; the callback is kept (one slot).
 * Stock runs it only on the one-shot path of the T33-V chips (is_t32v_chip, 0x132f70), never on a T32. */
int32_t IMP_ISP_PM_SetOneByOneCallback(void (*cb)(IMPVI_NUM num, IMPISPOneByOneMode mode, void *data))
{
    if (OpenIMP_T32_IspFd() < 0)
        return E_OPEN;
    if (!OpenIMP_T32_TuningEnabled())
        return (int32_t)0xfffff005;
    onebyone_cb = cb;
    return 0;
}

/* T32 2.2.0 (0x1294b8): ISP not open or cnt <= 0 f008; the VALUE cnt is the argument of 0xc004543e (no
 * pointer, as OneShotEnable); the ioctl failing f001.  Neither the vendor tx-isp-t32.ko nor the open module
 * implements 0xc004543e (no 21566 in the vendor module's ioctl switch), so both answer f001. */
int32_t IMP_ISP_OneShotDropCnt(int32_t cnt)
{
    int fd = OpenIMP_T32_IspFd();

    if (fd < 0 || cnt <= 0)
        return E_OPEN;
    if (ioctl(fd, 0xc004543eu, (void *)(intptr_t)cnt) != 0) {
        IMP_LOG_ERR(TAG, "OneShotDropCnt: %s", strerror(errno));
        return E_IOCTL;
    }
    return 0;
}
#endif

int32_t IMP_ISP_PM_WaitAllDone(IMPISPOpsMode *enable)
{
    int32_t a[2] = { 1, 0 };

    (void)enable;                       /* the vendor ignores the argument */
    if (!sensor_running(0))
        return E_STATE;
    return isp_ioctl(IOC_PM_WAIT, a, "PM_WAIT_ALL_DONE") ? E_IOCTL : 0;
}

/* ---- LDC mode record (the LDC attribute calls are vendor stubs) -------- */
int32_t IMP_ISP_LDC_SetMode(IMPISPLDCMode mode)
{
    int32_t m = (int32_t)mode;

    if (OpenIMP_T32_IspFd() < 0 || (unsigned)mode >= IMPISP_LDC_MODE_BUTT)
        return E_OPEN;
    pthread_mutex_lock(&ctl_lock);
#if !defined(PLATFORM_T33)
    /* vendor 2.2.0 (T32): the mode is set once; "LDC is already in online / offline mode": f009 */
    if (ldc_mode_rec == 0 || ldc_mode_rec == 1) {
        pthread_mutex_unlock(&ctl_lock);
        IMP_LOG_ERR(TAG, "LDC_SetMode: LDC is already in %s mode", ldc_mode_rec ? "offline" : "online");
        return E_STATE;
    }
#endif
    if (isp_ioctl(IOC_LDC_MODE, &m, "LDC_MODE") != 0) {     /* not recorded: the caller can try again */
        pthread_mutex_unlock(&ctl_lock);
        return E_IOCTL;
    }
    ldc_mode_rec = (int)mode;
    pthread_mutex_unlock(&ctl_lock);
    return 0;
}

int32_t IMP_ISP_LDC_GetMode(IMPISPLDCMode *mode)
{
    int rec;

    pthread_mutex_lock(&ctl_lock);
    rec = ldc_mode_rec;
    pthread_mutex_unlock(&ctl_lock);
    if (OpenIMP_T32_IspFd() < 0 || !mode || rec >= IMPISP_LDC_MODE_BUTT)
        return E_OPEN;
    *mode = (IMPISPLDCMode)rec;
    return 0;
}

int32_t IMP_ISP_LDC_INIT(IMPVI_NUM num, IMPISPLDCInitAttr *attr)
{
    (void)num; (void)attr;
    IMP_LOG_INFO(TAG, "IMP_ISP_LDC_INIT: deprecated interface (no-op, as the vendor)");
    return 0;
}

int32_t IMP_ISP_LDC_GetAttr(IMPVI_NUM num, IMPISPLDCAttr *attr)
{
    (void)num; (void)attr;
    IMP_LOG_INFO(TAG, "IMP_ISP_LDC_GetAttr: not supported (no-op, as the vendor)");
    return 0;
}

int32_t IMP_ISP_LDC_SetAttr(IMPVI_NUM num, IMPISPLDCAttr *attr)
{
    (void)num; (void)attr;
    IMP_LOG_INFO(TAG, "IMP_ISP_LDC_SetAttr: not supported (no-op, as the vendor)");
    return 0;
}

/* ---- camera input mode / WDR_OPEN -------------------------------------- */
int32_t IMP_ISP_SetCameraInputMode(IMPISPCameraInputMode *mode)
{
    if (OpenIMP_T32_IspFd() < 0 || !mode)
        return E_OPEN;
    if ((unsigned)mode->sensor_num > 4 || (unsigned)mode->input.mode > 1)
        return E_FIELD;
    if (isp_ioctl(IOC_CAMERA_INPUT, mode, "SET_CAMERA_INPUT_MODE") != 0)
        return E_IOCTL;
    pthread_mutex_lock(&ctl_lock);
    cam_input = *mode;
    cam_input_set = 1;
    pthread_mutex_unlock(&ctl_lock);
    return 0;
}

/* GetCameraInputMode (openimp_t32_tuning.c): the cached mode, zeroes before any set */
int OpenIMP_T32_CameraInputMode(IMPISPCameraInputMode *mode)
{
    int set;

    pthread_mutex_lock(&ctl_lock);
    set = cam_input_set;
    if (set)
        *mode = cam_input;
    pthread_mutex_unlock(&ctl_lock);
    return set;
}

int32_t IMP_ISP_WDR_OPEN(IMPVI_NUM num, IMPISPWdrOpenAttr *attr)
{
#ifdef PLATFORM_T33
    (void)num; (void)attr;
    /* vendor T33 class (get_cpu_id >= 0xd, device word 0 == 1): log and 0 before any argument check */
    IMP_LOG_INFO(TAG, "IMP_ISP_WDR_OPEN: no WDR on this chip (no-op, as the vendor)");
    return 0;
#else
    /* vendor T32 2.2.0 (IMP_ISP_WDR_OPEN @ 0x0011864c, cpu class below 0xd = device word 0 == 0): NULL f009, VI >= 4 f00c, init mode
     * 1 / 3 f008; run mode LINEAR(0): the init mode goes to the driver (ioctl 0xc00454ca, 4 bytes), failure f006; run mode WDR(1):
     * IMP_ISP_WDR_ENABLE(num, ENABLE), result ignored; any other run mode f009 */
    uint32_t imode, rmode;
    IMPISPTuningOpsMode en;
    int fd;

    if (!attr)
        return E_STATE;
    if ((unsigned)num >= 4)
        return E_VI;
    rmode = ((const uint32_t *)attr)[0];
    imode = ((const uint32_t *)attr)[1];
    if ((imode & ~2u) == 1)
        return E_OPEN;
    if (rmode == 0) {
        fd = OpenIMP_T32_IspFd();
        if (fd < 0 || ioctl(fd, OI_T32_IOC_SET_WDR_ENABLE, &imode) != 0) {
            IMP_LOG_ERR(TAG, "IMP_ISP_WDR_OPEN: SET_WDR_ENABLE: %s", fd < 0 ? "ISP not open" : strerror(errno));
            return (int32_t)0xfffff006;
        }
        return 0;
    }
    if (rmode != 1)
        return E_STATE;
    en = IMPISP_TUNING_OPS_MODE_ENABLE;
    (void)IMP_ISP_WDR_ENABLE(num, &en);
    return 0;
#endif
}

/* ---- custom AE / AWB records ------------------------------------------- */
/* The vendor stores the record and sets the flag; the driver side (AE_ALGO 0xc004541d) and the worker thread start
 * at the next EnableSensor.  src/t40/openimp_p1_algo.c does that for T33 2.0.2.1 (#784 group 4) and T32 2.2.0
 * (#2331 #2310: isp_client_ae/awb_algo_thread 0x100b98 / 0x100eb0, addresses there).
 * Not as the vendor: a driver without the library ioctls (the open T32 module today) answers ENOTTY; then the record
 * would never be used, so the call says -1 / ENOTSUP instead of 0. */
#define IOC_AE_ALGO_OPEN  0xc004541du
#define IOC_AWB_ALGO_OPEN 0xc0045425u
extern int OpenIMP_P1_AlgoRegister(int num, int kind, const void *rec);

/* an open request with version 0 opens nothing: vendor "register version error", open T33 module EINVAL */
static int algo_served(uint32_t req)
{
    uint32_t a[34] = { 0 };     /* the larger open block (AE), 136 bytes */

    if (ioctl(OpenIMP_T32_IspFd(), req, a) == 0 || errno != ENOTTY)
        return 1;
    IMP_LOG_ERR(TAG, "custom %s library: not served by this ISP driver", req == IOC_AE_ALGO_OPEN ? "AE" : "AWB");
    errno = ENOTSUP;
    return 0;
}

int32_t IMP_ISP_SetAeAlgoFunc(IMPVI_NUM num, IMPISPAeAlgoFunc *ae_func)
{
    if (OpenIMP_T32_IspFd() < 0 || (unsigned)num >= VI_MAX)
        return E_STATE;
    if ((ae_func && !algo_served(IOC_AE_ALGO_OPEN)) || OpenIMP_P1_AlgoRegister((int)num, 0, ae_func))
        return -1;
    pthread_mutex_lock(&ctl_lock);
    if (!ae_func)
        algo[num].ae_on = 0;
    else {
        algo[num].ae = *ae_func;
        algo[num].ae_on = 1;
    }
    pthread_mutex_unlock(&ctl_lock);
    return 0;
}

int32_t IMP_ISP_SetAwbAlgoFunc(IMPVI_NUM num, IMPISPAwbAlgoFunc *awb_func)
{
    if (OpenIMP_T32_IspFd() < 0 || (unsigned)num >= VI_MAX)
        return E_STATE;
    if ((awb_func && !algo_served(IOC_AWB_ALGO_OPEN)) || OpenIMP_P1_AlgoRegister((int)num, 1, awb_func))
        return -1;
    pthread_mutex_lock(&ctl_lock);
    if (!awb_func)
        algo[num].awb_on = 0;
    else {
        algo[num].awb = *awb_func;
        algo[num].awb_on = 1;
    }
    pthread_mutex_unlock(&ctl_lock);
    return 0;
}

/* ---- GPIO switch -------------------------------------------------------- */
/* (T32 2.2.0 header name; the T33 2.0.2.1 header calls them IMP_ISP_SetGPIOSwitch*, its library
 * exports these names) */
int32_t IMP_ISP_GPIOSwitchConfig(IMPVI_NUM num, IMPISPGPIOSwitchAttr *attr)
{
    uint32_t a[4], vinum = (uint32_t)num;

    if (vinum >= VI_MAX)
        return E_VI;
    if (!sensor_running((int)vinum) || !attr)
        return E_STATE;
    a[0] = vinum;
    a[1] = (uint32_t)attr->gpio;
    a[2] = (uint32_t)attr->state;
    a[3] = 0;
    return isp_ioctl(IOC_GPIO_CONFIG, a, "GPIO_SWITCH_CONFIG") ? E_IOCTL : 0;
}

int32_t IMP_ISP_GPIOSwitchTrigger(IMPVI_NUM num)
{
    uint32_t a[2], vinum = (uint32_t)num;

    if (vinum >= VI_MAX)
        return E_VI;
    if (!sensor_running((int)vinum))
        return E_STATE;
    a[0] = 1;
    a[1] = vinum;
    return isp_ioctl(IOC_GPIO_TRIGGER, a, "GPIO_SWITCH_TRIGGER") ? E_IOCTL : 0;
}

/* ---- internal channel attribute ---------------------------------------- */
static int32_t internal_chn(IMPVI_NUM num, IMPISPInternalChnAttr *attr, uint32_t req, const char *name)
{
    if (OpenIMP_T32_IspFd() < 0)
        return E_OPEN;
    if (!attr)
        return E_STATE;
    if ((unsigned)num >= VI_MAX)
        return E_VI;
    /* the attribute block itself is the payload (the vendor passes the caller's pointer) */
    return isp_ioctl(req, attr, name) ? E_IOCTL : 0;
}

int32_t IMP_ISP_SetInternalChnAttr(IMPVI_NUM num, IMPISPInternalChnAttr *attr)
{
    return internal_chn(num, attr, IOC_INTERNAL_SET, "SET_INTERNAL_CHN_ATTR");
}

int32_t IMP_ISP_GetInternalChnAttr(IMPVI_NUM num, IMPISPInternalChnAttr *attr)
{
    return internal_chn(num, attr, IOC_INTERNAL_GET, "GET_INTERNAL_CHN_ATTR");
}

/* ---- AddSensor helpers -------------------------------------------------- */
/* The vendor keeps per-VI requests made before AddSensor (bin paths, ISP bypass, WDR enable,
 * night mode, LDC init) and replays them here; this library applies those requests at once or in
 * IMP_ISP_AddSensor (bin paths, ISP bypass, LDC init), so nothing is pending: the replay returns 0 and the free is empty, as the vendor without
 * pending requests. */
void IMP_ISP_AddSensor_Free(int vinum)
{
    (void)vinum;
}

int IMP_ISP_AddSensor_Process(int vinum)
{
    IMP_ISP_AddSensor_Free(vinum);
    return 0;
}

/* ---- ISP-OSD buffer ----------------------------------------------------- */
/* vendor: allocate len bytes of reserved memory, copy len bytes of src into them, *out = the
 * physical address; 0 whatever the allocation did (no check) */
int IMP_ISP_OSD_Alloc(void **out, const void *src, int len)
{
    IMPDMABufferInfo info;

    memset(&info, 0, sizeof(info));
    if (len <= 0 || DMA_AllocDescriptor(&info, len, "isp_osd") != 0 || !info.virt_addr) {
        IMP_LOG_ERR(TAG, "IMP_ISP_OSD_Alloc: %d bytes: no memory", len);
        return 0;
    }
    if (src)
        memcpy((void *)(uintptr_t)info.virt_addr, src, (size_t)len);
    if (out)
        *out = (void *)(uintptr_t)info.phys_addr;
    return 0;
}

/* ---- SnapRaw (batch F1; exported by the vendor 2.x libimp, not in its headers) ----------------
 * IMP_FrameSource_SnapRaw_Start(attr) / _End(): RAW frames of the sensor into reserved memory.
 * The vendor flow (T33 2.0.2.1 disassembly, no code copied): ISP not open f008, NULL -1;
 * sensor attribute (GetSensorAttr; -1, picture > 4096: -1); line length per RAW type rounded up
 * to 8 bytes (0: w, 1 and 3: 2w, 2: 3w/2, other: 2w), frame size = line x h (x2 for mode 2),
 * count frames must fit the buffer (-1); every registered encoder channel stops receiving
 * (restarted by _End); 2 frame times; per sensor the module-control bit 11 is set (cleared again
 * by _End where Start set it); /dev/tx-isp 0xc004548f {vinum, 0}, then 0xc004548e with
 * {vinum, count, type, mode, frame size, paddr, vaddr}; on success attr gets count, frame size,
 * paddr and vaddr.  _End: 0xc004548f {vinum, 1}, module bits back, encoders restart.
 * Not as the vendor: the vendor takes the buffer from its reuse block (IMP_Alloc_get_reuse_block);
 * OpenIMP allocates reserved memory of the requested size (kept until the next Start).
 * Beyond vendor (#2256, #2257): frame size x count is a 64-bit product and refused above
 * INT32_MAX (the vendor's 32-bit product wraps and its signed compare against the reuse block
 * passes); the T33 WDMA always writes one frame of 16-bit samples (driver tisp_func_wdma_save_file),
 * so the T33 buffer is at least that big; every error after the encoders were stopped restarts them,
 * clears the module bit 11 again and resumes the MSCA channels (vendor 2.2.0 / 2.0.2.1 return with
 * all streams stopped), and _End runs every restart step even when one fails. */
typedef struct {
    uint32_t vinum, count, type, mode, size, paddr, vaddr;
} OpenIMPSnapRawAttr;

#define IOC_SNAPRAW      0xc004548eu
#define IOC_SNAPRAW_CTL  0xc004548fu
#define SNAP_MAX_SENSORS 4
#define SNAP_ENC_CHNS    16

extern int IMP_Encoder_Query(int encChn, void *stat) __attribute__((weak));
extern int IMP_Encoder_StopRecvPic(int encChn) __attribute__((weak));
extern int IMP_Encoder_StartRecvPic(int encChn) __attribute__((weak));

static struct {
    uint32_t vinum;
    int enc_stopped[SNAP_ENC_CHNS];
    int mod_set[SNAP_MAX_SENSORS];
    int nsensors;
    IMPDMABufferInfo buf;
} snap;

/* undo what Start did: module bit 11 back, MSCA channels on (ctl_on), encoders receiving again */
static int snap_restore(int fd, int ctl_on)
{
    uint32_t arg[2];
    int i, rc = 0;

    if (ctl_on) {
        arg[0] = snap.vinum;
        arg[1] = 1;
        if (ioctl(fd, IOC_SNAPRAW_CTL, arg) < 0) {
            IMP_LOG_ERR(TAG, "SnapRaw restore: 0x%08x: %s", IOC_SNAPRAW_CTL, strerror(errno));
            rc = -1;
        }
    }
    for (i = 0; i < snap.nsensors && i < SNAP_MAX_SENSORS; i++) {
        IMPISPModuleCtl m;

        if (!snap.mod_set[i])
            continue;
        memset(&m, 0, sizeof(m));
        if (IMP_ISP_Tuning_GetModuleControl((IMPVI_NUM)i, &m) != 0) {
            rc = -1;
            continue;
        }
        m.key &= ~0x800u;
        if (IMP_ISP_Tuning_SetModuleControl((IMPVI_NUM)i, &m) != 0) {
            rc = -1;
            continue;
        }
        snap.mod_set[i] = 0;
    }
    for (i = 0; i < SNAP_ENC_CHNS; i++)
        if (snap.enc_stopped[i]) {
            if (IMP_Encoder_StartRecvPic && IMP_Encoder_StartRecvPic(i) < 0) {
                IMP_LOG_ERR(TAG, "SnapRaw restore: encoder %d does not restart", i);
                rc = -1;
                continue;
            }
            snap.enc_stopped[i] = 0;
        }
    return rc;
}

static int snap_sensors(void)
{
    int n = cam_input_set ? (int)cam_input.sensor_num : 0;

    if (n <= 0)
        n = 1;
    return n > SNAP_MAX_SENSORS ? SNAP_MAX_SENSORS : n;
}

int IMP_FrameSource_SnapRaw_Start(OpenIMPSnapRawAttr *attr)
{
    IMPISPSENSORAttr sa;
    uint32_t line, fsize, total, fnum = 25, fden = 1, wait_us;
    uint64_t total64, wdma64;
    uint32_t arg[2], req[7];
    struct { uint8_t registered; uint8_t pad[23]; } st;
    int i, fd = OpenIMP_T32_IspFd();

    if (fd < 0)
        return E_OPEN;
    if (!attr)
        return -1;
    memset(&snap.enc_stopped, 0, sizeof(snap.enc_stopped));
    memset(&snap.mod_set, 0, sizeof(snap.mod_set));
    snap.nsensors = 0;
    snap.vinum = attr->vinum;
    memset(&sa, 0, sizeof(sa));
    if (IMP_ISP_Tuning_GetSensorAttr((IMPVI_NUM)attr->vinum, &sa) < 0)
        return -1;
    if (sa.width > 0x1000 || sa.height > 0x1000) {
        IMP_LOG_ERR(TAG, "SnapRaw: sensor %ux%u too large", (unsigned)sa.width, (unsigned)sa.height);
        return -1;
    }
    switch (attr->type) {
    case 0:  line = sa.width; break;
    case 2:  line = sa.width * 3 / 2; break;
    default: line = sa.width * 2; break;
    }
    line = (line + 7) & ~7u;
    fsize = line * sa.height * (attr->mode == 2 ? 2 : 1);
    total64 = (uint64_t)fsize * attr->count;
#if defined(PLATFORM_T33)
    /* the T33 WDMA writes one frame of 16-bit samples whatever the RAW type (open-tx-isp snapldc.c) */
    wdma64 = (uint64_t)(((sa.width * 2) + 7) & ~7u) * sa.height;
#else
    wdma64 = 0;
#endif
    if (!total64 || total64 > INT32_MAX) {
        IMP_LOG_ERR(TAG, "SnapRaw: %u frames of %u bytes do not fit", (unsigned)attr->count, (unsigned)fsize);
        return -1;
    }
    total = (uint32_t)(total64 < wdma64 ? wdma64 : total64);
    if (snap.buf.phys_addr) {
        DMA_FreePhys(snap.buf.phys_addr);
        memset(&snap.buf, 0, sizeof(snap.buf));
    }
    if (DMA_AllocDescriptor(&snap.buf, (int)total, "snapraw") != 0 || !snap.buf.phys_addr) {
        IMP_LOG_ERR(TAG, "SnapRaw: %u bytes of reserved memory not available", total);
        memset(&snap.buf, 0, sizeof(snap.buf));
        return -1;
    }
    /* encoders stop receiving while the ISP delivers RAW */
    for (i = 0; IMP_Encoder_Query && i < SNAP_ENC_CHNS; i++) {
        memset(&st, 0, sizeof(st));
        if (IMP_Encoder_Query(i, &st) == 0 && st.registered) {
            int r;

            snap.enc_stopped[i] = 1;
            r = IMP_Encoder_StopRecvPic ? IMP_Encoder_StopRecvPic(i) : 0;
            if (r < 0) {
                snap.enc_stopped[i] = 0;
                snap_restore(fd, 0);
                return r;
            }
        }
    }
    {
        IMPISPSensorFps f = { 25, 1 };

        if (IMP_ISP_Tuning_GetSensorFPS((IMPVI_NUM)attr->vinum, &f) == 0 && f.num && f.den) {
            fnum = f.num;
            fden = f.den;
        }
    }
    wait_us = (uint32_t)(2000000ull * fden / fnum);
    usleep(wait_us);
    snap.nsensors = snap_sensors();
    for (i = 0; i < snap.nsensors; i++) {
        IMPISPModuleCtl m;

        memset(&m, 0, sizeof(m));
        if (IMP_ISP_Tuning_GetModuleControl((IMPVI_NUM)i, &m) != 0) {
            snap_restore(fd, 0);
            return -1;
        }
        if (!(m.key & 0x800)) {
            m.key |= 0x800;
            snap.mod_set[i] = 1;
            if (IMP_ISP_Tuning_SetModuleControl((IMPVI_NUM)i, &m) != 0) {
                snap_restore(fd, 0);
                return -1;
            }
        }
    }
    usleep(wait_us);
    arg[0] = attr->vinum;
    arg[1] = 0;
    if (ioctl(fd, IOC_SNAPRAW_CTL, arg) < 0) {
        IMP_LOG_ERR(TAG, "SnapRaw: 0x%08x: %s", IOC_SNAPRAW_CTL, strerror(errno));
        snap_restore(fd, 0);
        return -1;
    }
    req[0] = attr->vinum;
    req[1] = attr->count;
    req[2] = attr->type;
    req[3] = attr->mode;
    req[4] = fsize;
    req[5] = snap.buf.phys_addr;
    req[6] = snap.buf.virt_addr;
    if (ioctl(fd, IOC_SNAPRAW, req) < 0) {
        IMP_LOG_ERR(TAG, "SnapRaw: 0x%08x: %s", IOC_SNAPRAW, strerror(errno));
        snap_restore(fd, 1);
        return -1;
    }
    attr->count = req[1];
    attr->size = req[4];
    attr->paddr = req[5];
    attr->vaddr = req[6];
    return 0;
}

int IMP_FrameSource_SnapRaw_End(void)
{
    int fd = OpenIMP_T32_IspFd();

    if (fd < 0)
        return E_OPEN;
    /* vendor: returns at the first failing step; here every step runs (#2257) */
    return snap_restore(fd, 1);
}

/* ---- IMP_DQbuffer (exported debug helper of the vendor 2.x libimp, not in its headers) ---------
 * (path, request, dump): /dev/tisp (256 tries, 10 ms apart, else -1), the request word written
 * to it, then the request itself on a 96-byte block; when the answer names a buffer (word 13
 * physical address, word 14 length) and dump != 0, that memory (/dev/mem) is written to path.
 * 0, or -1 on any failure (as the vendor). */
int IMP_DQbuffer(const char *path, uint32_t req, int dump)
{
    uint32_t blk[24];
    int fd = -1, i, mem, out, rc = -1;
    void *p;

    for (i = 0; i < 256 && fd < 0; i++) {
        fd = open("/dev/tisp", O_RDWR);
        if (fd < 0)
            usleep(10000);
    }
    if (fd < 0) {
        IMP_LOG_ERR(TAG, "IMP_DQbuffer: Can not open /dev/tisp: %s", strerror(errno));
        return -1;
    }
    if (write(fd, &req, 4) != 4)
        goto done;
    memset(blk, 0, sizeof(blk));
    if (ioctl(fd, req, blk) < 0)
        goto done;
    rc = 0;
    if (!blk[14] || !dump || !path)
        goto done;
    rc = -1;
    mem = open("/dev/mem", O_RDWR | O_SYNC);
    if (mem < 0)
        goto done;
    p = mmap(NULL, blk[14], PROT_READ | PROT_WRITE, MAP_SHARED, mem, (off_t)blk[13]);
    if (p != MAP_FAILED) {
        out = open(path, O_WRONLY | O_CREAT | O_TRUNC, 0664);
        if (out >= 0) {
            if (write(out, p, blk[14]) == (ssize_t)blk[14])
                rc = 0;
            close(out);
        }
        munmap(p, blk[14]);
    }
    close(mem);
done:
    close(fd);
    return rc;
}

/* ---- LDC online / offline (batch L1, #54 T33 / #39 T32) ----------------------------------------
 * Vendor 2.0.2.1 (disassembly, no code copied).  Online: library state per sensor, consumed by
 * IMP_ISP_AddSensor (vendor: /dev/tx-isp 0xc00454b9 with the state block, the LUT memory mapped
 * and filled from the LUT file or generated (ldc_param_to_lut / gen_undistort_lut), 0xc00454bb,
 * 0xc00454ba).  Checks in vendor order:
 *   OnlineInit(vinum, attr)     ISP not open f008; sensor already added f009; NULL f004; LDC mode
 *                               record not 0 (online, IMP_ISP_LDC_SetMode) f009; func 1 (I2D) or
 *                               2 (HLDC) or 4 (LDC), else f004; HLDC / LDC keep the block size,
 *                               I2D the angle
 *   OnlineSetStrength(vinum, d) f008; sensor added or mode record not 0 f009; a LUT file already
 *                               set f004; keeps the strength
 *   OnlineGetStrength(vinum, *d) f008; mode record not 0 f009; the strength when one was set; 0
 *   OnlineSetLut(vinum, name)   f008; sensor added / mode f009; a strength already set f004; keeps
 *                               the 128-byte file name
 *   OnlineGetLut(vinum, name)   f008; mode f009; the name when one was set; 0
 * Offline (/dev/offline_ldc of the vendor tx-isp-t33.ko): OfflineInit(1) needs mode record 1
 * (f009), opens the node (f008 when it cannot); OfflineInit(0) closes it when no job is left;
 * CreateJob f009 (mode) / f008 (not initialised) / f004 (NULL); DestroyJob, SubmitTask,
 * UpdateLutToJob f008 (not initialised) / f004 (NULL or unknown job).
 * Open module (open-tx-isp, #491): the T33 module answers the online LUT requests 0xc00454b9..bb
 * and registers /dev/offline_ldc as the vendor module.  IMP_ISP_AddSensor sends the online state
 * (OpenIMP_T32_LdcAddSensor below) and the offline job protocol follows the vendor (below).
 * T32 (2.2.0, #751): OnlineInit only func 4, SetLut / SetStrength independent, AddSensor sends
 * only 0xc00454ba (ldc_t32_add_sensor); the open T32 module applies it at SET_ISP_IPC_MEM. */

static struct {
    int init, func, size, angle;
    int type;                       /* 0 none, 1 LUT file, 2 strength */
    double strength;
    char lut[128];
} ldc_on[VI_MAX];

/* IMP_ISP_Close (lock of the ISP held): camera input mode, LDC mode and the online LDC requests end
 * with the session; offline jobs keep their node and with it the offline mode */
void OpenIMP_T32_CtlIspClosed(void)
{
    pthread_mutex_lock(&ctl_lock);
    memset(ldc_on, 0, sizeof(ldc_on));
    memset(&cam_input, 0, sizeof(cam_input));
    cam_input_set = 0;
    if (!ldc_off_open())
        ldc_mode_rec = 2;
    pthread_mutex_unlock(&ctl_lock);
}

static int ldc_on_check(int vinum, int need_unadded)
{
    if (OpenIMP_T32_IspFd() < 0)
        return E_OPEN;
    if (vinum < 0 || vinum >= VI_MAX)
        return E_STATE;
    if (need_unadded && OpenIMP_T32_SensorState(vinum) >= 1)
        return E_STATE;
    return 0;
}

int32_t IMP_ISP_LDC_OnlineInit(IMPVI_NUM num, IMPISPLDCInitOnlineAttr *attr)
{
    int32_t rc = ldc_on_check((int)num, 1);

    if (rc)
        return rc;
    if (!attr)
        return E_FIELD;
    pthread_mutex_lock(&ctl_lock);
    if (ldc_mode_rec != 0) {
        pthread_mutex_unlock(&ctl_lock);
        IMP_LOG_ERR(TAG, "LDC_OnlineInit: LDC mode is not online (IMP_ISP_LDC_SetMode)");
        return E_STATE;
    }
#if defined(PLATFORM_T33)
#if defined(PLATFORM_T33)
    if (attr->func != IMPISP_I2D_MODE && attr->func != IMPISP_HLDC_MODE && attr->func != IMPISP_LDC_MODE) {
#else
    /* T32 2.2.0 (0x144364, PRJ007 branch): only LDC (4); I2D / HLDC belong to PRJ008 (#933) */
    if (attr->func != IMPISP_LDC_MODE) {
#endif
#else
    /* T32 2.2.0 (IMP_ISP_LDC_OnlineInit 0x144364, chip class 0): only LDC (4), it keeps no block size */
    if (attr->func != IMPISP_LDC_MODE) {
#endif
        pthread_mutex_unlock(&ctl_lock);
        IMP_LOG_ERR(TAG, "LDC_OnlineInit: func %d (I2D 1, HLDC 2, LDC 4)", (int)attr->func);
        return E_FIELD;
    }
    ldc_on[num].init = 1;
    ldc_on[num].func = (int)attr->func;
    if (attr->func != IMPISP_I2D_MODE)
        ldc_on[num].size = (int)attr->size;
    else
        ldc_on[num].angle = (int)attr->angle;
    pthread_mutex_unlock(&ctl_lock);
    return 0;
}

int32_t IMP_ISP_LDC_OnlineSetStrength(IMPVI_NUM num, double strength)
{
    int32_t rc = ldc_on_check((int)num, 1);

    if (rc)
        return rc;
    pthread_mutex_lock(&ctl_lock);
    if (ldc_mode_rec != 0)
        rc = E_STATE;
#if defined(PLATFORM_T33)
    else if (ldc_on[num].type == 1)
        rc = E_FIELD;               /* a LUT file is set: the two exclude each other */
#endif
    else {
        ldc_on[num].strength = strength;
        if (ldc_on[num].type != 1)  /* T32: the strength is not used, a LUT file stays */
            ldc_on[num].type = 2;
    }
    pthread_mutex_unlock(&ctl_lock);
    return rc;
}

int32_t IMP_ISP_LDC_OnlineGetStrength(IMPVI_NUM num, double *strength)
{
    int32_t rc = ldc_on_check((int)num, 0);

    if (rc)
        return rc;
    pthread_mutex_lock(&ctl_lock);
    if (ldc_mode_rec != 0)
        rc = E_STATE;
    else if (ldc_on[num].type == 2 && strength)
        *strength = ldc_on[num].strength;
    pthread_mutex_unlock(&ctl_lock);
    return rc;
}

int32_t IMP_ISP_LDC_OnlineSetLut(IMPVI_NUM num, char lut_name[128])
{
    int32_t rc = ldc_on_check((int)num, 1);

    if (rc)
        return rc;
    pthread_mutex_lock(&ctl_lock);
    if (ldc_mode_rec != 0)
        rc = E_STATE;
#if defined(PLATFORM_T33)
    else if (ldc_on[num].type == 2)
        rc = E_FIELD;               /* a strength is set */
#endif
    else if (!lut_name)
        rc = E_FIELD;
    else {
        memcpy(ldc_on[num].lut, lut_name, sizeof(ldc_on[num].lut));
        ldc_on[num].type = 1;
    }
    pthread_mutex_unlock(&ctl_lock);
    return rc;
}

int32_t IMP_ISP_LDC_OnlineGetLut(IMPVI_NUM num, char lut_name[128])
{
    int32_t rc = ldc_on_check((int)num, 0);

    if (rc)
        return rc;
    pthread_mutex_lock(&ctl_lock);
    if (ldc_mode_rec != 0)
        rc = E_STATE;
    else if (ldc_on[num].type == 1 && lut_name)
        memcpy(lut_name, ldc_on[num].lut, sizeof(ldc_on[num].lut));
    pthread_mutex_unlock(&ctl_lock);
    return rc;
}

#if !defined(PLATFORM_T33)
/* ---- online LDC state / LUT buffer calls: PRJ008 only (T32 2.2.0, #99 gap batch) -----------------------
 * Vendor 0x1461ac GetState, 0x145874 SetState, 0x146454 GetFunc, 0x146990 GetLutBufMode, 0x1466d4
 * SetLutBufMode (QEMU, vendor libimp 2.2.0 + vendor module: 0xfffff003 for every VI, also VI 4 and NULL
 * out, before any argument is looked at).  The library branches on the project word of its ISP block
 * (*block == 0: PRJ007 = T32, 1: PRJ008 = T33) and on the PRJ007 side only logs "not supported" (the
 * header: "only PRJ008 can be used") and answers f003; the T33 library keeps the state in the same block. */
#define LDC_PRJ008_ONLY(call, args) \
    int32_t call args \
    { \
        IMP_LOG_WARN(TAG, #call ": not supported on this ISP (PRJ008 only)"); \
        return (int32_t)0xfffff003; \
    }

LDC_PRJ008_ONLY(IMP_ISP_LDC_OnlineGetFunc, (IMPVI_NUM num __attribute__((unused)), IMPISPLDCFunc *func __attribute__((unused))))
LDC_PRJ008_ONLY(IMP_ISP_LDC_OnlineGetState, (IMPVI_NUM num __attribute__((unused)), IMPISPLDCOnlineState *state __attribute__((unused))))
LDC_PRJ008_ONLY(IMP_ISP_LDC_OnlineSetState, (IMPVI_NUM num __attribute__((unused)), IMPISPLDCOnlineState state __attribute__((unused))))
LDC_PRJ008_ONLY(IMP_ISP_LDC_OnlineGetLutBufMode, (IMPVI_NUM num __attribute__((unused)), IMPISPLDCLutBufMode *mode __attribute__((unused))))
LDC_PRJ008_ONLY(IMP_ISP_LDC_OnlineSetLutBufMode, (IMPVI_NUM num __attribute__((unused)), IMPISPLDCLutBufMode mode __attribute__((unused))))
#endif

/* ---- online LDC at IMP_ISP_AddSensor (#491) ------------------------------------------------------
 * Vendor 2.0.2.1 IMP_ISP_AddSensor after S_INPUT (disassembly, no code copied): for a VI with an
 * online LDC state (OnlineInit) the 48-byte state block goes to /dev/tx-isp 0xc00454b9 (the driver
 * answers the LUT memory: word 9 size, word 10 physical address); for HLDC / LDC the LUT is filled
 * through /dev/mem: from the LUT file (OnlineSetLut) or, for a strength (OnlineSetStrength), by
 * gen_undistort_lut - which in 2.0.2.1 writes the identity mesh (every node its own position, Q4;
 * the strength is not used) after a 0x80-byte header {size, crc, "T33", 0, .., "20251202"}; the
 * vendor first asks 0xc00454bb with a NULL block (EFAULT online -> gen_undistort_lut).  Then
 * 0xc00454ba with the block (word 7 + word 8 = the LUT past its header).  Errors are logged; the
 * sensor is added anyway (vendor).  The header CRC is a plain CRC-32 here (the vendor's ldc_crc32
 * runs over the buffer before it is filled, so its value carries no information). */
#define LDC_LUT_HDR 0x80u

static uint32_t ldc_crc32(const uint8_t *p, uint32_t n)
{
    uint32_t c = 0xffffffffu, k;

    while (n--) {
        c ^= *p++;
        for (k = 0; k < 8; k++)
            c = c >> 1 ^ (0xedb88320u & -(c & 1u));
    }
    return ~c;
}

static void *ldc_map(uint32_t pa, uint32_t len, int *fd, void **base, uint32_t *mlen)
{
    uint32_t off = pa & 0xfffu;

    *fd = open("/dev/mem", O_RDWR | O_SYNC);
    if (*fd < 0)
        return NULL;
    *mlen = (len + off + 0xfffu) & ~0xfffu;
    *base = mmap(NULL, *mlen, PROT_READ | PROT_WRITE, MAP_SHARED, *fd, (off_t)(pa - off));
    if (*base == MAP_FAILED) {
        close(*fd);
        return NULL;
    }
    return (uint8_t *)*base + off;
}

static void ldc_unmap(int fd, void *base, uint32_t mlen)
{
    munmap(base, mlen);
    close(fd);
}

/* FUN_0010e750 / the AddSensor file branch: the LUT file into the LUT memory */
static int32_t ldc_lut_from_file(const char *name, uint32_t pa, uint32_t size)
{
    void *base;
    uint32_t mlen;
    uint8_t *lut;
    FILE *f;
    int fd;

    if (!(lut = ldc_map(pa, size, &fd, &base, &mlen)))
        return E_OPEN;
    f = fopen(name, "rb");
    if (!f) {
        IMP_LOG_ERR(TAG, "LDC LUT %s: %s", name, strerror(errno));
        ldc_unmap(fd, base, mlen);
        return E_OPEN;
    }
    if (fread(lut, 1, size, f) == 0)
        IMP_LOG_WARN(TAG, "LDC LUT %s: empty", name);
    fclose(f);
    ldc_unmap(fd, base, mlen);
    return 0;
}

/* gen_undistort_lut (2.0.2.1): identity mesh of a w x h picture, block bs, into cap bytes.
 * Beyond vendor (#2258): the mesh is refused (-1, nothing written) when it does not fit the
 * LUT memory the driver answered (word 9) or the block size is 0. */
static int ldc_identity_lut(uint8_t *lut, uint32_t cap, uint32_t w, uint32_t h, uint32_t bs)
{
    uint32_t cols, rows, total, x, y;
    uint64_t need;
    uint32_t *hdr = (uint32_t *)lut, *node = (uint32_t *)(lut + LDC_LUT_HDR);

    if (!bs || !w || !h)
        return -1;
    cols = ((w + bs - 1) / bs + 2) & 0xfffeu;
    rows = (h + bs - 1) / bs + 1;
    need = (uint64_t)cols * rows * 4 + LDC_LUT_HDR;
    if (need > cap) {
        IMP_LOG_ERR(TAG, "LDC mesh %ux%u block %u: %llu bytes, LUT memory %u", w, h, bs,
                    (unsigned long long)need, cap);
        return -1;
    }
    total = (uint32_t)need;
    memset(lut, 0, total);
    for (y = 0; y < h; y++) {
        int yb = y % bs == 0, ylast = (h - 1) % bs && y == h - 1;

        for (x = 0; x < w; x++) {
            int xb = x % bs == 0, xlast = (w - 1) % bs && x == w - 1;
            uint32_t v = (y * 16u) << 16 | (x * 16u);

            if (xb && yb)
                node[(y / bs) * cols + x / bs] = v;
            if (ylast && xb)
                node[(rows - 1) * cols + x / bs] = v;
            if (xlast && yb)
                node[(y / bs) * cols + cols - 1] = v;
            if (xlast && ylast)
                node[(rows - 1) * cols + cols - 1] = v;
        }
    }
    hdr[0] = total;
    hdr[2] = 0x333354;          /* "T33" */
    memcpy(lut + 0x6c, "20251202", 8);
    hdr[1] = ldc_crc32(lut + 0x10, total - 0x10);
    return 0;
}

#if defined(PLATFORM_T33)
#define LDC_T33_ADD 1
#endif
/* T32 2.2.0 IMP_ISP_AddSensor, chip class 0 branch (0x139acc, audit decompile t32add.c:455-500; no code
 * copied): only 0xc00454ba with the 24-byte block {id, 0, u16 enable 1 | u16 file << 16, 0x10, 0x434,
 * parameter block pointer}.  With a LUT file (IMP_ISP_LDC_OnlineSetLut) the library reads 0x444 bytes of it
 * and points word 5 at byte 0x10 (word 3 = 0x10, word 4 = 0x434); without one words 3..5 stay 0 and the
 * module's copy of the parameter block fails (EFAULT, logged; the module then runs LDC with its zero block,
 * as the vendor).  The vendor leaves word 0 at 0 for every VI; here it is the VI number (one sensor: the
 * same).  A file that cannot be opened is logged and no request is sent (vendor). */
#if !defined(LDC_T33_ADD)
static int ldc_t32_add_sensor(int fd, int vinum)
{
    uint32_t b[6];
    uint8_t *par = NULL;
    FILE *f;
    int rc = 0;

    memset(b, 0, sizeof(b));
    b[0] = (uint32_t)vinum;
    b[2] = 1u | (ldc_on[vinum].type == 1 ? 1u << 16 : 0u);
    if (ldc_on[vinum].type == 1) {
        par = calloc(1, 0x444);
        f = par ? fopen(ldc_on[vinum].lut, "rb") : NULL;
        if (!f) {
            IMP_LOG_ERR(TAG, "LDC online VI%d: cannot open the parameter file %.128s", vinum, ldc_on[vinum].lut);
            free(par);
            return -1;
        }
        if (fread(par, 1, 0x444, f) != 0x444)
            IMP_LOG_WARN(TAG, "LDC online VI%d: parameter file %.128s shorter than 0x444 bytes", vinum,
                         ldc_on[vinum].lut);
        fclose(f);
        b[3] = 0x10;
        b[4] = 0x444 - 0x10;
        b[5] = (uint32_t)(uintptr_t)(par + 0x10);
    }
    if (ioctl(fd, 0xc00454bau, b) != 0) {
        IMP_LOG_ERR(TAG, "LDC online VI%d: 0xc00454ba: %s", vinum, strerror(errno));
        rc = -1;
    }
    free(par);
    IMP_LOG_INFO(TAG, "LDC online VI%d (T32): %s", vinum, ldc_on[vinum].type == 1 ? "parameter file" : "IQ bin");
    return rc;
}
#endif

int OpenIMP_T32_LdcAddSensor(int fd, int vinum, uint32_t w, uint32_t h)
{
    uint32_t b[12];
    void *base;
    uint32_t mlen;
    uint8_t *lut;
    int mfd, rc = 0;

    if (vinum < 0 || vinum >= VI_MAX)
        return 0;
    pthread_mutex_lock(&ctl_lock);
    if (!ldc_on[vinum].init || ldc_mode_rec != 0) {
        pthread_mutex_unlock(&ctl_lock);
        return 0;
    }
#if !defined(LDC_T33_ADD)
    (void)w; (void)h; (void)base; (void)mlen; (void)lut; (void)mfd;
    rc = ldc_t32_add_sensor(fd, vinum);
    pthread_mutex_unlock(&ctl_lock);
    return rc;
#endif
    memset(b, 0, sizeof(b));
    b[0] = (uint32_t)vinum;
    b[1] = (uint32_t)ldc_on[vinum].func;
    b[2] = ldc_on[vinum].func == IMPISP_I2D_MODE ? 0 : (uint32_t)ldc_on[vinum].size;
    b[3] = 1;
    b[4] = ldc_on[vinum].func == IMPISP_I2D_MODE ? (uint32_t)ldc_on[vinum].angle : 0;
    b[5] = h << 16 | w;
    b[6] = (uint32_t)ldc_on[vinum].type;
    b[8] = ldc_on[vinum].func == IMPISP_I2D_MODE ? 0 : LDC_LUT_HDR;
    if (ioctl(fd, 0xc00454b9u, b) != 0) {
        IMP_LOG_ERR(TAG, "LDC online VI%d: 0xc00454b9: %s", vinum, strerror(errno));
        pthread_mutex_unlock(&ctl_lock);
        return -1;
    }
    b[7] = b[10];
    if (ldc_on[vinum].func != IMPISP_I2D_MODE) {
        if (!b[10] || !b[9]) {
            IMP_LOG_ERR(TAG, "LDC online VI%d: no LUT memory from the driver", vinum);
            rc = -1;
        } else if (ldc_on[vinum].type == 1) {
            rc = ldc_lut_from_file(ldc_on[vinum].lut, b[10], b[9]);
        } else if ((lut = ldc_map(b[10], b[9], &mfd, &base, &mlen))) {
            ioctl(fd, 0xc00454bbu, NULL);       /* vendor: IQ-bin parameters; online: EFAULT */
            rc = ldc_identity_lut(lut, b[9], w, h, b[2] ? b[2] : 16);
            ldc_unmap(mfd, base, mlen);
        } else {
            rc = -1;
        }
    }
    if (!rc && ioctl(fd, 0xc00454bau, b) != 0) {
        IMP_LOG_ERR(TAG, "LDC online VI%d: 0xc00454ba: %s", vinum, strerror(errno));
        rc = -1;
    }
    pthread_mutex_unlock(&ctl_lock);
    IMP_LOG_INFO(TAG, "LDC online VI%d func %d %ux%u: LUT %u B at 0x%x (%s)", vinum, ldc_on[vinum].func, w, h,
                 b[9], b[10], ldc_on[vinum].type == 1 ? "file" : "identity mesh");
    return rc;
}

/* ---- offline LDC jobs (#491) ---------------------------------------------------------------------
 * Vendor 2.0.2.1 (disassembly, no code copied).  OfflineInit(1): mode record 1 (f009), the device
 * block and /dev/offline_ldc (f008); OfflineInit(0): closes it when no job is left (vendor: was ever
 * created, f009; it then destroys the mutex of the freed block and crashes, here not).
 * CreateJob(attr {func mask, u16 w, u16 h, block size, .., job handle out at word 36}): f009 mode,
 * f008 not initialised, f004 NULL; the creation count goes up, the first free of 12 job slots takes
 * w, h, the func mask and the block size and its handle goes to attr word 36 and to the handle list
 * (vendor: to every free entry, so that no later job is found; #2340).  The vendor then still returns f004 (also on success; kept: callers of the
 * vendor library see the same code and use the handle).  No LUT memory is allocated (as the vendor).
 * DestroyJob(handle): f008 / f004 unknown; the job slot is freed and its LUT memory block given to
 * ioctl 1 (f001 when that fails).  SubmitTask(task {handle, Y in, UV in, Y out, UV out, strides
 * in | out << 16, angle, func}): f008 / f004; func = task func & job mask: 1 (I2D) with the angle,
 * 4 (LDC) with the job's LUT and block size, else f00a; ioctl 2 runs the job and waits for it (f001).
 * UpdateLutToJob({handle, 0 params / 1 file, ..}): f008 / f004; the job must have func bit 2 (f004).
 * Not as the vendor: a job without LUT memory (every job: CreateJob allocates none) is refused with
 * f001 instead of mapping physical address 0 through /dev/mem; params mode (ldc_param_to_lut) is not
 * ported (f001). */
#if defined(PLATFORM_T33)
#define E_FUNC   ((int32_t)0xfffff00a)
#define LDC_JOBS 12

struct ldc_job {
    uint16_t used, busy;
    uint32_t self;
    uint32_t lut_off;
    uint32_t rsvd;
    uint16_t w, h;              /* +0x10 */
    uint32_t lut_pa;            /* +0x14 */
    uint32_t lut_size;          /* +0x18 */
    uint32_t func;              /* +0x1c */
    uint32_t block;             /* +0x20 */
};

static struct {
    int open;
    uint8_t created;            /* jobs alive (vendor: every CreateJob ever, OfflineInit(0) never closes) */
    int fd;
    pthread_mutex_t lock;
    struct ldc_job job[LDC_JOBS];
    uint32_t list[LDC_JOBS];
} ldc_off = { .fd = -1, .lock = PTHREAD_MUTEX_INITIALIZER };

static int ldc_off_open(void) { return ldc_off.open; }

/* the engine lock around a job call: a running task keeps its job and its parameter block (#2340); taken before ctl_lock */
#define LDC_WITH_ENGINE(name, arg, val, body)          \
    int32_t name(arg)                                  \
    {                                                  \
        int32_t rc;                                    \
                                                       \
        pthread_mutex_lock(&ldc_off.lock);                       \
        rc = body(val);                                \
        pthread_mutex_unlock(&ldc_off.lock);                     \
        return rc;                                     \
    }

static struct ldc_job *ldc_off_find(uint32_t h)
{
    int i;

    for (i = 0; h && i < LDC_JOBS; i++)
        if (ldc_off.list[i] == h)
            return (struct ldc_job *)(uintptr_t)h;
    return NULL;
}

static int32_t ldc_offline_init(int mode)
{
    int32_t rc = 0;

    pthread_mutex_lock(&ctl_lock);
    if (ldc_mode_rec != 1) {
        rc = E_STATE;
    } else if (mode == 1) {
        if (!ldc_off.open) {
            memset(ldc_off.job, 0, sizeof(ldc_off.job));
            memset(ldc_off.list, 0, sizeof(ldc_off.list));
            ldc_off.created = 0;
            ldc_off.fd = open("/dev/offline_ldc", O_RDWR | O_CLOEXEC);
            if (ldc_off.fd < 0) {
                IMP_LOG_ERR(TAG, "/dev/offline_ldc cannot open: %s", strerror(errno));
                rc = E_OPEN;
            } else {
                ldc_off.open = 1;
            }
        }
    } else if (mode == 0 && ldc_off.open) {
        if (ldc_off.created) {
            IMP_LOG_ERR(TAG, "LDC_OfflineInit(0): %u job(s) created", ldc_off.created);
            rc = E_STATE;
        } else {
            close(ldc_off.fd);
            ldc_off.fd = -1;
            ldc_off.open = 0;
        }
    }
    pthread_mutex_unlock(&ctl_lock);
    return rc;
}

LDC_WITH_ENGINE(IMP_ISP_LDC_OfflineInit, int mode, mode, ldc_offline_init)

int32_t IMP_ISP_LDC_OfflineCreateJob(void *attr)
{
    uint32_t *a = attr;
    struct ldc_job *j;
    int i;

    pthread_mutex_lock(&ctl_lock);
    if (ldc_mode_rec != 1) {
        pthread_mutex_unlock(&ctl_lock);
        return E_STATE;
    }
    if (!ldc_off.open) {
        pthread_mutex_unlock(&ctl_lock);
        return E_OPEN;
    }
    if (!a) {
        pthread_mutex_unlock(&ctl_lock);
        return E_FIELD;
    }
    for (i = 0; i < LDC_JOBS && ldc_off.job[i].used; i++)
        ;
    if (i == LDC_JOBS) {
        pthread_mutex_unlock(&ctl_lock);
        IMP_LOG_ERR(TAG, "LDC_OfflineCreateJob: no free job");
        return E_FIELD;
    }
    j = &ldc_off.job[i];
    memset(j, 0, sizeof(*j));
    j->used = 1;
    j->self = (uint32_t)(uintptr_t)j;
    j->w = (uint16_t)a[1];
    j->h = (uint16_t)(a[1] >> 16);
    j->func = a[0];
    j->block = a[2];
    a[36] = j->self;
    ldc_off.list[i] = j->self;  /* its own entry; the vendor fills every free one, so only job 1 is found later */
    ldc_off.created++;
    pthread_mutex_unlock(&ctl_lock);
    IMP_LOG_INFO(TAG, "LDC_OfflineCreateJob: job 0x%x %ux%u func %u", j->self, j->w, j->h, j->func);
    return E_FIELD;             /* vendor 2.0.2.1 returns 0xfffff004 after creating the job */
}

static int32_t ldc_destroy_job(uint32_t job)
{
    struct ldc_job *j;
    uint32_t m[5];
    int32_t rc = 0;

    pthread_mutex_lock(&ctl_lock);
    if (!ldc_off.open) {
        rc = E_OPEN;
    } else if (!(j = ldc_off_find(job))) {
        IMP_LOG_ERR(TAG, "LDC_OfflineDestroyJob: unknown job 0x%x", job);
        rc = E_FIELD;
    } else {
        j->used = 0;
        ldc_off.list[j - ldc_off.job] = 0;
        ldc_off.created--;
        m[0] = (uint32_t)j->h << 16 | j->w;
        m[1] = j->lut_pa;
        m[2] = j->lut_size;
        m[3] = j->func;
        m[4] = j->block;
        if (ioctl(ldc_off.fd, 1, m) == -1)
            rc = E_IOCTL;
    }
    pthread_mutex_unlock(&ctl_lock);
    return rc;
}

LDC_WITH_ENGINE(IMP_ISP_LDC_OfflineDestroyJob, uint32_t job, job, ldc_destroy_job)

static int32_t ldc_submit_task(void *task)
{
    const uint32_t *t = task;
    struct ldc_job *j;
    uint32_t b[10];
    int32_t rc = 0;
    int fd;

    pthread_mutex_lock(&ctl_lock);
    if (!ldc_off.open) {
        pthread_mutex_unlock(&ctl_lock);
        return E_OPEN;
    }
    if (!t || !(j = ldc_off_find(t[0]))) {
        pthread_mutex_unlock(&ctl_lock);
        return E_FIELD;
    }
    memset(b, 0, sizeof(b));
    b[0] = (uint32_t)j->h << 16 | j->w;
    b[1] = t[1];
    b[2] = t[2];
    b[3] = t[3];
    b[4] = t[4];
    b[5] = t[5];
    b[7] = t[7] & j->func;
    if (b[7] == 1) {
        b[9] = t[6];
    } else if (b[7] == 4) {
        b[8] = j->block;
        b[6] = j->lut_pa + j->lut_off;
    } else {
        pthread_mutex_unlock(&ctl_lock);
        IMP_LOG_ERR(TAG, "LDC_OfflineSubmitTask: func %u of job mask %u", t[7], j->func);
        return E_FUNC;
    }
    fd = ldc_off.fd;
    pthread_mutex_unlock(&ctl_lock);
    if (ioctl(fd, 2, b) == -1) {
        IMP_LOG_ERR(TAG, "LDC_OfflineSubmitTask: %s", strerror(errno));
        rc = E_IOCTL;
    }
    return rc;
}

LDC_WITH_ENGINE(IMP_ISP_LDC_OfflineSubmitTask, void *task, task, ldc_submit_task)

static int32_t ldc_update_lut(void *attr)
{
    const uint32_t *p = attr;
    struct ldc_job *j;
    int32_t rc;

    pthread_mutex_lock(&ctl_lock);
    if (!ldc_off.open)
        rc = E_OPEN;
    else if (!p || !(j = ldc_off_find(p[0])) || !(j->func & 4) || p[1] > 1)
        rc = E_FIELD;
    else if (!j->lut_pa || p[1] == 0) {
        IMP_LOG_ERR(TAG, "LDC_OfflineUpdateLutToJob: %s", p[1] == 0 ? "LUT from parameters not ported"
                    : "the job has no LUT memory (vendor 2.0.2.1 CreateJob allocates none)");
        rc = E_IOCTL;
    } else {
        rc = ldc_lut_from_file((const char *)&p[2], j->lut_pa, j->lut_size);
    }
    pthread_mutex_unlock(&ctl_lock);
    return rc;
}

LDC_WITH_ENGINE(IMP_ISP_LDC_OfflineUpdateLutToJob, void *attr, attr, ldc_update_lut)
#else /* T32: vendor libimp 2.2.0 on a T32 (get_cpu_id below 0xd: its "mode 0") */
/* Vendor 2.2.0 (disassembly, no code copied).  OfflineInit(1) opens /dev/offline_ldc and /dev/i2d
 * (f008); OfflineInit(0) closes both when no job is left (f009).  CreateJob(attr {func mask, u16 w,
 * u16 h, .., LUT/parameter file name from word 4, job handle out at word 36}): f009 / f008 / f004;
 * 12 job slots; an LDC job (mask bit 2) reads the 0x444-byte parameter file (f008 when it cannot)
 * whose block from +0x10 the LDC engine takes; returns 0.  DestroyJob: the slot (and the parameter
 * buffer) freed, 0, unknown f004.  SubmitTask(task {handle, Y in, UV in, Y out, UV out, strides in |
 * out << 16, angle code, func}): func & mask 1 = I2D through /dev/i2d (IOCTL_I2D_START, NV12,
 * angle code 0..3 = rotate 0 / 90 / 180 / 270, 4 mirror, 5 flip, h_align 8), 4 = LDC through
 * /dev/offline_ldc ioctl 2 (28 bytes: size, strides, the four planes, parameter block), else f00a;
 * failure f001.  UpdateLutToJob({handle, .., file name from word 2}): an LDC job reads the file
 * into its parameter buffer again (f008), other jobs 0; unknown f004. */
#define E_FUNC2  ((int32_t)0xfffff00a)
#include "t32/openimp_t32_ldc_par.h"
#define LDC_JOBS2 12

struct ldc_job32 {
    uint16_t used;
    uint32_t self;
    uint8_t *par;
    uint16_t w, h;
    uint32_t par_off, par_size;
    uint8_t *par_blk;
    uint32_t func;
};

static struct {
    int open, fd, i2d;
    uint8_t jobs;
    pthread_mutex_t lock;
    struct ldc_job32 job[LDC_JOBS2];
} ldc32 = { .fd = -1, .i2d = -1, .lock = PTHREAD_MUTEX_INITIALIZER };

static int ldc_off_open(void) { return ldc32.open; }

/* the engine lock around a job call: a running task keeps its job and its parameter block (#2340); taken before ctl_lock */
#define LDC_WITH_ENGINE(name, arg, val, body)          \
    int32_t name(arg)                                  \
    {                                                  \
        int32_t rc;                                    \
                                                       \
        pthread_mutex_lock(&ldc32.lock);                       \
        rc = body(val);                                \
        pthread_mutex_unlock(&ldc32.lock);                     \
        return rc;                                     \
    }

static struct ldc_job32 *ldc32_find(uint32_t h)
{
    int i;

    for (i = 0; h && i < LDC_JOBS2; i++)
        if (ldc32.job[i].used && ldc32.job[i].self == h)
            return &ldc32.job[i];
    return NULL;
}

/* #978 (beyond vendor): the file is read into a scratch buffer of 16 + 1096 bytes (the kernel copies 20 bytes
 * past the vendor's 0x444 buffer), checked (openimp_t32_ldc_par.h), and only then copied into the job */
static int ldc32_rows_refused(const char *name, const uint8_t *buf);
int32_t OpenIMP_T32_LdcParFileCheck(const char *name);

static int ldc32_read_par(struct ldc_job32 *j, const char *name)
{
    uint8_t buf[LDC_PAR_BUF];
    enum ldc_par_err e;
    size_t n;
    FILE *f = fopen(name, "rb");

    if (!f) {
        IMP_LOG_ERR(TAG, "LDC parameter file %s: %s", name, strerror(errno));
        return E_OPEN;
    }
    memset(buf, 0, sizeof(buf));
    n = fread(buf, 1, sizeof(buf), f);      /* one byte more than the file may have is read: a long file fails */
    fclose(f);
    if ((e = ldc_par_check(buf, n, sizeof(buf), j->w, j->h)) != LDC_PAR_OK) {
        IMP_LOG_ERR(TAG, "LDC parameter file %s refused: %s (size %zu, job %ux%u)", name, ldc_par_err_str(e), n,
                    j->w, j->h);
        return E_FIELD;
    }
    if (ldc32_rows_refused(name, buf))
        return E_FIELD;
    memcpy(j->par, buf, LDC_PAR_BUF);
    return 0;
}

/* #978 row rule (beyond vendor, user OK 2026-11-30): the vendor 2.2.0 hands any block to the engine; one the engine can never
 * finish is refused here, before a job is created or its block replaced, with the vendor's invalid-attribute code 0xfffff004
 * (vendor CreateJob @ 0x000fd9a0 li v0,-4092 for a job it cannot take).  One log line names the file and the reason. */
static int ldc32_rows_refused(const char *name, const uint8_t *buf)
{
    struct ldc_rows_res r;
    enum ldc_rows_err e = ldc_rows_check(buf + LDC_PAR_HDR, &r);

    if (e == LDC_ROWS_OK)
        return 0;
    IMP_LOG_ERR(TAG, "LDC parameter file %s refused: the LDC engine would never finish it (%s: rows %.2f..%.2f of %u)",
                name, ldc_rows_err_str(e), (double)r.lo / 1024, (double)r.hi / 1024, r.ph);
    return 1;
}

/* the load-time check of IMP_FrameSource_SetChnAttr_Expand / UpdateChnLut (#978): only a readable PRJ007 file (the ldc_par_check
 * layout against its own block size) whose block fails the row rule is refused (0xfffff004); a missing or malformed file answers 0
 * as the vendor (CreateJob / UpdateLutToJob refuse it later, 6.21), so only the engine hang changes the frame-source codes */
int32_t OpenIMP_T32_LdcParFileCheck(const char *name)
{
    uint8_t buf[LDC_PAR_BUF];
    size_t n;
    FILE *f = fopen(name, "rb");

    if (!f)
        return 0;
    memset(buf, 0, sizeof(buf));
    n = fread(buf, 1, sizeof(buf), f);
    fclose(f);
    if (ldc_par_check(buf, n, sizeof(buf), ldc_par_u32(buf + LDC_PAR_HDR + 12), ldc_par_u32(buf + LDC_PAR_HDR + 16)) != LDC_PAR_OK)
        return 0;
    return ldc32_rows_refused(name, buf) ? E_FIELD : 0;
}

static int32_t ldc_offline_init(int mode)
{
    int32_t rc = 0;
    int i;

    pthread_mutex_lock(&ctl_lock);
    if (ldc_mode_rec != 1) {
        rc = E_STATE;
    } else if (mode == 1) {
        if (!ldc32.open) {
            memset(ldc32.job, 0, sizeof(ldc32.job));
            ldc32.jobs = 0;
            ldc32.fd = open("/dev/offline_ldc", O_RDWR | O_CLOEXEC);
            ldc32.i2d = ldc32.fd < 0 ? -1 : open("/dev/i2d", O_RDWR | O_CLOEXEC);
            if (ldc32.fd < 0 || ldc32.i2d < 0) {
                IMP_LOG_ERR(TAG, "%s cannot open: %s", ldc32.fd < 0 ? "/dev/offline_ldc" : "/dev/i2d",
                            strerror(errno));
                if (ldc32.fd >= 0)
                    close(ldc32.fd);
                ldc32.fd = ldc32.i2d = -1;
                rc = E_OPEN;
            } else {
                ldc32.open = 1;
            }
        }
    } else if (mode == 0 && ldc32.open) {
        if (ldc32.jobs) {
            IMP_LOG_ERR(TAG, "LDC_OfflineInit(0): %u job(s) left", ldc32.jobs);
            rc = E_STATE;
        } else {
            close(ldc32.fd);
            close(ldc32.i2d);
            ldc32.fd = ldc32.i2d = -1;
            ldc32.open = 0;
            for (i = 0; i < LDC_JOBS2; i++)
                free(ldc32.job[i].par);
            memset(ldc32.job, 0, sizeof(ldc32.job));
        }
    }
    pthread_mutex_unlock(&ctl_lock);
    return rc;
}

LDC_WITH_ENGINE(IMP_ISP_LDC_OfflineInit, int mode, mode, ldc_offline_init)

int32_t IMP_ISP_LDC_OfflineCreateJob(void *attr)
{
    uint32_t *a = attr;
    struct ldc_job32 *j;
    int32_t rc = 0;
    int i;

    pthread_mutex_lock(&ctl_lock);
    if (ldc_mode_rec != 1)
        rc = E_STATE;
    else if (!ldc32.open)
        rc = E_OPEN;
    else if (!a)
        rc = E_FIELD;
    if (rc) {
        pthread_mutex_unlock(&ctl_lock);
        return rc;
    }
    for (i = 0; i < LDC_JOBS2 && ldc32.job[i].used; i++)
        ;
    if (i == LDC_JOBS2) {
        pthread_mutex_unlock(&ctl_lock);
        IMP_LOG_ERR(TAG, "LDC_OfflineCreateJob: no free job");
        return E_FIELD;
    }
    ldc32.jobs++;
    j = &ldc32.job[i];
    memset(j, 0, sizeof(*j));
    j->used = 1;
    j->self = (uint32_t)(uintptr_t)j;
    j->w = (uint16_t)a[1];
    j->h = (uint16_t)(a[1] >> 16);
    j->func = a[0];
    a[36] = j->self;
    if (j->func & 4) {
        j->par = calloc(1, LDC_PAR_BUF);    /* 16 + 1096: the kernel copy stays inside the buffer */
        j->par_off = 0x10;
        j->par_size = LDC_PAR_FILE;
        if (!j->par || (rc = ldc32_read_par(j, (const char *)&a[4])) != 0) {
            free(j->par);                   /* #978: a refused job leaves no slot behind */
            memset(j, 0, sizeof(*j));
            ldc32.jobs--;
            a[36] = 0;
            pthread_mutex_unlock(&ctl_lock);
            return rc ? rc : E_OPEN;
        }
        j->par_blk = j->par + 0x10;
    }
    pthread_mutex_unlock(&ctl_lock);
    return 0;
}

/* vendor 2.2.0 (IMP_ISP_LDC_OfflineCreateJobExt @ 0x0010cb54): the full-featured job needs the dev kind 1 of the T33-V class; the
 * header says "not supported on T32V": on the dev kind 0 of every T32 the vendor logs and answers 0xffffffff, whatever the attribute.
 * (Its unopened-device case dereferences a NULL pointer; here f008 like CreateJob.) */
int32_t IMP_ISP_LDC_OfflineCreateJobExt(void *attr)
{
    (void)attr;
    if (!ldc32.open)
        return E_OPEN;
    IMP_LOG_ERR(TAG, "LDC_OfflineCreateJobExt: not supported on this chip");
    return -1;
}

static int32_t ldc_destroy_job(uint32_t job)
{
    struct ldc_job32 *j;

    pthread_mutex_lock(&ctl_lock);
    if (!ldc32.open) {
        pthread_mutex_unlock(&ctl_lock);
        return E_OPEN;
    }
    if (!(j = ldc32_find(job))) {
        pthread_mutex_unlock(&ctl_lock);
        IMP_LOG_ERR(TAG, "LDC_OfflineDestroyJob: unknown job 0x%x", job);
        return E_FIELD;
    }
    free(j->par);
    memset(j, 0, sizeof(*j));
    ldc32.jobs--;
    pthread_mutex_unlock(&ctl_lock);
    return 0;
}

LDC_WITH_ENGINE(IMP_ISP_LDC_OfflineDestroyJob, uint32_t job, job, ldc_destroy_job)

static int32_t ldc_submit_task(void *task)
{
    static const uint8_t rot[6][4] = {   /* rotate_enable, angle / 90, flip, mirror */
        { 1, 0, 0, 0 }, { 1, 1, 0, 0 }, { 1, 2, 0, 0 }, { 1, 3, 0, 0 }, { 0, 0, 0, 1 }, { 0, 0, 1, 0 } };
    const uint32_t *t = task;
    struct ldc_job32 *j;
    uint32_t b[16], func;
    int fd, req, r;

    pthread_mutex_lock(&ctl_lock);
    if (!ldc32.open) {
        pthread_mutex_unlock(&ctl_lock);
        return E_OPEN;
    }
    if (!t || !(j = ldc32_find(t[0]))) {
        pthread_mutex_unlock(&ctl_lock);
        return E_FIELD;
    }
    memset(b, 0, sizeof(b));
    func = t[7] & j->func;
    if (func == 1) {
        b[0] = j->w;
        b[1] = j->h;
        b[2] = 10;              /* NV12 */
        if (t[6] < 6) {
            b[3] = rot[t[6]][0];
            b[4] = rot[t[6]][1] * 90u;
            b[5] = rot[t[6]][2];
            b[6] = rot[t[6]][3];
        }
        b[7] = t[1];
        b[8] = t[2];
        b[9] = t[3];
        b[10] = t[4];
        b[11] = b[12] = t[5] & 0xffff;
        b[13] = b[14] = t[5] >> 16;
        b[15] = 8;
        fd = ldc32.i2d;
        req = 0x2000446a;       /* IOCTL_I2D_START */
    } else if (func == 4) {
        b[0] = (uint32_t)j->h << 16 | j->w;
        b[1] = t[5];
        b[2] = t[1];
        b[3] = t[2];
        b[4] = t[3];
        b[5] = t[4];
        b[6] = (uint32_t)(uintptr_t)j->par_blk;
        fd = ldc32.fd;
        req = 2;
    } else {
        pthread_mutex_unlock(&ctl_lock);
        IMP_LOG_ERR(TAG, "LDC_OfflineSubmitTask: func %u of job mask %u", t[7], j->func);
        return E_FUNC2;
    }
    pthread_mutex_unlock(&ctl_lock);
    r = ioctl(fd, req, b);
    if (r == -1) {
        IMP_LOG_ERR(TAG, "LDC_OfflineSubmitTask: %s", strerror(errno));
        return E_IOCTL;
    }
    return 0;
}

LDC_WITH_ENGINE(IMP_ISP_LDC_OfflineSubmitTask, void *task, task, ldc_submit_task)

static int32_t ldc_update_lut(void *attr)
{
    const uint32_t *p = attr;
    struct ldc_job32 *j;
    int32_t rc = 0;

    pthread_mutex_lock(&ctl_lock);
    if (!ldc32.open)
        rc = E_OPEN;
    else if (!p || !(j = ldc32_find(p[0])))
        rc = E_FIELD;
    else if ((j->func & 4) && j->par)
        rc = ldc32_read_par(j, (const char *)&p[2]);
    pthread_mutex_unlock(&ctl_lock);
    return rc;
}

LDC_WITH_ENGINE(IMP_ISP_LDC_OfflineUpdateLutToJob, void *attr, attr, ldc_update_lut)
#endif /* PLATFORM_T33 */
