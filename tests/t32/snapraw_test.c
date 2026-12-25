/* T32 / T33 SnapRaw and online-LDC mesh guards against a fake /dev/tx-isp (beyond vendor):
 * - SnapRaw_Start: frame size x count is a 64-bit product, refused above INT32_MAX, never a wrapped
 *   allocation; the T33 buffer holds the one 16-bit WDMA frame of the driver;
 * - SnapRaw_Start: every error after the encoders were stopped restarts them, clears module bit 11
 *   and resumes the MSCA channels; SnapRaw_End runs every restart step even when one fails;
 * - T33 LdcAddSensor: the identity mesh is refused when it does not fit the driver's LUT memory.
 * Linked with -Wl,--wrap for ioctl / open / close / mmap / munmap / usleep. */
#include <stdarg.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/types.h>

#include <imp/imp_common.h>
#include <imp/imp_isp.h>
#include "dma_alloc.h"
#include "t32/openimp_t32_isp.h"

typedef struct { uint32_t vinum, count, type, mode, size, paddr, vaddr; } SnapAttr;
int IMP_FrameSource_SnapRaw_Start(SnapAttr *attr);
int IMP_FrameSource_SnapRaw_End(void);

static int fails;
#define EXPECT(c, ...) do { if (!(c)) { printf("snapraw_test: FAIL %s:%d: ", __FILE__, __LINE__); \
    printf(__VA_ARGS__); printf("\n"); fails++; } } while (0)

/* ---- fake system ---- */
int openimp_log_level = -1;
void imp_log_emit(int prio, const char *tag, const char *fmt, ...) { (void)prio; (void)tag; (void)fmt; }
int OpenIMP_P1_AlgoRegister(int num, int kind, const void *rec) { (void)num; (void)kind; (void)rec; return 0; }
int OpenIMP_T32_IspFd(void) { return 7; }
static int sensor_state;
int OpenIMP_T32_SensorState(int num) { (void)num; return sensor_state; }
int OpenIMP_T32_TuningEnabled(void) { return 1; }
int32_t IMP_ISP_WDR_ENABLE(IMPVI_NUM n, IMPISPTuningOpsMode *m) { (void)n; (void)m; return 0; }

static int64_t alloc_size = -1;
static int alloc_calls;
int DMA_AllocDescriptor(IMPDMABufferInfo *info, int size, const char *tag)
{
    (void)tag;
    alloc_calls++;
    alloc_size = size;
    memset(info, 0, sizeof(*info));
    if (size <= 0)
        return -1;
    info->phys_addr = 0x08000000u;
    info->virt_addr = 0x70000000u;
    return 0;
}
int DMA_FreePhys(uint32_t pa) { (void)pa; return 0; }

#define NENC 16
static int enc_registered[NENC], enc_receiving[NENC], stop_fail = -1, start_fail_once = -1;
int IMP_Encoder_Query(int ch, void *st) { memset(st, 0, 24); *(uint8_t *)st = enc_registered[ch]; return 0; }
int IMP_Encoder_StopRecvPic(int ch)
{
    if (ch == stop_fail)
        return -1;
    enc_receiving[ch] = 0;
    return 0;
}
int IMP_Encoder_StartRecvPic(int ch)
{
    if (ch == start_fail_once) {
        start_fail_once = -1;
        return -1;
    }
    enc_receiving[ch] = 1;
    return 0;
}

static uint32_t sens_w = 1920, sens_h = 1080, mod_key;
static int tuning_on = 1, setmod_fail;
int32_t IMP_ISP_Tuning_GetSensorAttr(IMPVI_NUM n, IMPISPSENSORAttr *a)
{
    (void)n;
    memset(a, 0, sizeof(*a));
    a->width = sens_w;
    a->height = sens_h;
    return 0;
}
int32_t IMP_ISP_Tuning_GetSensorFPS(IMPVI_NUM n, IMPISPSensorFps *f) { (void)n; f->num = 25; f->den = 1; return 0; }
int32_t IMP_ISP_Tuning_GetModuleControl(IMPVI_NUM n, IMPISPModuleCtl *m)
{
    (void)n;
    if (!tuning_on)
        return -1;
    m->key = mod_key;
    return 0;
}
int32_t IMP_ISP_Tuning_SetModuleControl(IMPVI_NUM n, IMPISPModuleCtl *m)
{
    (void)n;
    if (setmod_fail)
        return -1;
    mod_key = m->key;
    return 0;
}

/* fake /dev/tx-isp: SnapRaw ctl (0x..8f) / request (0x..8e), LDC probe (0x..b9) */
static int ctl_fail_on = -1, snap_fail, msca_on = 1;
static uint32_t snap_req[7], lut_size;
int __wrap_ioctl(int fd, unsigned long cmd, void *arg)
{
    uint32_t *b = arg;

    (void)fd;
    switch ((uint32_t)cmd) {
    case 0xc004548fu:
        if ((int)b[1] == ctl_fail_on)
            return -1;
        msca_on = b[1] == 1;
        return 0;
    case 0xc004548eu:
        memcpy(snap_req, b, sizeof(snap_req));
        return snap_fail ? -1 : 0;
    case 0xc00454b9u:
        b[9] = lut_size;
        b[10] = 0x09000000u;
        return 0;
    default:
        return 0;
    }
}

/* /dev/mem: a 1 MiB arena; the LUT memory is the first lut_size bytes, the rest is a canary */
#define ARENA (1u << 20)
static uint8_t *arena;
int __wrap_open(const char *p, int fl, ...) { (void)p; (void)fl; return 9; }
int __wrap_close(int fd) { (void)fd; return 0; }
void *__wrap_mmap(void *a, size_t len, int prot, int fl, int fd, off_t off)
{
    (void)a; (void)prot; (void)fl; (void)fd; (void)off;
    return len <= ARENA ? arena : (void *)-1;
}
int __wrap_munmap(void *a, size_t len) { (void)a; (void)len; return 0; }
int __wrap_usleep(unsigned us) { (void)us; return 0; }

/* ---- helpers ---- */
static void reset(void)
{
    int i;

    for (i = 0; i < NENC; i++)
        enc_registered[i] = enc_receiving[i] = 0;
    enc_registered[0] = enc_registered[1] = enc_registered[3] = 1;
    enc_receiving[0] = enc_receiving[1] = enc_receiving[3] = 1;
    stop_fail = start_fail_once = ctl_fail_on = -1;
    tuning_on = 1;
    setmod_fail = snap_fail = 0;
    msca_on = 1;
    mod_key = 0;
    alloc_calls = 0;
    alloc_size = -1;
    sens_w = 1920;
    sens_h = 1080;
}

static void expect_streams(const char *what)
{
    EXPECT(enc_receiving[0] && enc_receiving[1] && enc_receiving[3], "%s: encoders stopped (%d %d %d)", what,
           enc_receiving[0], enc_receiving[1], enc_receiving[3]);
    EXPECT(!(mod_key & 0x800), "%s: module bit 11 left set (0x%x)", what, mod_key);
    EXPECT(msca_on, "%s: MSCA channels left stopped", what);
}

static int start(uint32_t count, uint32_t type)
{
    SnapAttr a;

    memset(&a, 0, sizeof(a));
    a.count = count;
    a.type = type;
    return IMP_FrameSource_SnapRaw_Start(&a);
}

static void test_size(void)
{
    uint32_t fsize = 1920 * 2 * 1080;   /* type 1: 2 bytes a pixel */

    /* I-55: 0x10000 x 4 MB wraps to 0 in 32 bits, 0x2000 x 4 MB = 0x7e900000 * 4 wraps to a small block */
    reset();
    EXPECT(start(0x10000, 1) == -1, "count 0x10000 accepted");
    EXPECT(alloc_calls == 0, "count 0x10000: allocation of %lld bytes", (long long)alloc_size);
    expect_streams("count 0x10000");
    reset();
    EXPECT(start(0x2001, 1) == -1, "count 0x2001 accepted");
    EXPECT(alloc_calls == 0, "count 0x2001: allocation of %lld bytes", (long long)alloc_size);
    reset();
    EXPECT(start(3, 1) == 0, "count 3 refused");
    EXPECT(alloc_size == (int64_t)fsize * 3, "count 3: %lld bytes", (long long)alloc_size);
    EXPECT(snap_req[1] == 3 && snap_req[4] == fsize, "count 3: request count %u size %u", snap_req[1], snap_req[4]);
    EXPECT(IMP_FrameSource_SnapRaw_End() == 0, "End after a good Start");
    expect_streams("count 3 End");
    reset();
    EXPECT(start(1, 0) == 0, "type 0 refused");
#if defined(PLATFORM_T33)
    /* the T33 WDMA writes 16-bit samples: one frame of 2 x w x h even for 8-bit type 0 */
    EXPECT(alloc_size >= (int64_t)1920 * 2 * 1080, "T33 type 0: %lld bytes < one WDMA frame", (long long)alloc_size);
#else
    EXPECT(alloc_size == (int64_t)1920 * 1080, "T32 type 0: %lld bytes", (long long)alloc_size);
#endif
    EXPECT(snap_req[4] == 1920 * 1080, "type 0 frame size %u", snap_req[4]);
    IMP_FrameSource_SnapRaw_End();
}

static void test_unwind(void)
{
    /* I-56: each failing step after the encoder stop must leave the streams running */
    reset();
    tuning_on = 0;
    EXPECT(start(1, 1) == -1, "no tuning: Start passed");
    expect_streams("no tuning");
    reset();
    setmod_fail = 1;
    EXPECT(start(1, 1) == -1, "SetModuleControl failure: Start passed");
    setmod_fail = 0;
    expect_streams("SetModuleControl failure");
    reset();
    stop_fail = 3;
    EXPECT(start(1, 1) == -1, "StopRecvPic failure: Start passed");
    expect_streams("StopRecvPic failure");
    reset();
    ctl_fail_on = 0;
    EXPECT(start(1, 1) == -1, "ctl 0 failure: Start passed");
    expect_streams("ctl 0 failure");
    reset();
    snap_fail = 1;
    EXPECT(start(1, 1) == -1, "request failure: Start passed");
    expect_streams("request failure");
    /* End: a failing ctl 1 must not keep the encoders and bit 11 as they are */
    reset();
    EXPECT(start(1, 1) == 0, "Start");
    EXPECT(!enc_receiving[0] && (mod_key & 0x800) && !msca_on, "Start did not stop the streams");
    ctl_fail_on = 1;
    EXPECT(IMP_FrameSource_SnapRaw_End() == -1, "End with a failing ctl 1 returned 0");
    EXPECT(enc_receiving[0] && enc_receiving[1] && enc_receiving[3], "End: encoders not restarted");
    EXPECT(!(mod_key & 0x800), "End: module bit 11 left set");
    /* End: one encoder failing to restart does not keep the others stopped; a second End retries it */
    reset();
    EXPECT(start(1, 1) == 0, "Start 2");
    start_fail_once = 1;
    EXPECT(IMP_FrameSource_SnapRaw_End() == -1, "End with a failing encoder returned 0");
    EXPECT(enc_receiving[0] && enc_receiving[3], "End: encoders after the failing one not restarted");
    EXPECT(IMP_FrameSource_SnapRaw_End() == 0 && enc_receiving[1], "second End did not restart encoder 1");
}

#if defined(PLATFORM_T33)
static void test_ldc(void)
{
    IMPISPLDCInitOnlineAttr a;
    uint32_t i, need = ((1920 / 16 + 2) & ~1u) * (1080 / 16 + 2) * 4 + 0x80, bad = 0;

    memset(&a, 0, sizeof(a));
    a.func = IMPISP_LDC_MODE;
    a.size = IMPISP_LUT_BLOCKSIZE_16x16;
    EXPECT(IMP_ISP_LDC_SetMode(IMPISP_ONLINE_MODE) == 0, "LDC_SetMode online");
    EXPECT(IMP_ISP_LDC_OnlineInit(IMPVI_MAIN, &a) == 0, "LDC_OnlineInit");
    /* I-57: the driver answers a LUT smaller than the 1920x1080 mesh (e.g. sensor size 0 there) */
    lut_size = 0x88;
    memset(arena, 0xa5, ARENA);
    EXPECT(OpenIMP_T32_LdcAddSensor(7, 0, 1920, 1080) == -1, "short LUT memory accepted");
    for (i = lut_size; i < ARENA; i++)
        bad += arena[i] != 0xa5;
    EXPECT(bad == 0, "%u bytes written past the %u-byte LUT memory", bad, lut_size);
    /* the driver's own size (block 16, ((w + 15) / 16 + 3 & ~1) x ((h + 15) / 16 + 1) x 4 + 0x80) fits */
    lut_size = ((1920 / 16 + 3) & ~1u) * (1080 / 16 + 2) * 4 + 0x80;
    memset(arena, 0xa5, ARENA);
    EXPECT(OpenIMP_T32_LdcAddSensor(7, 0, 1920, 1080) == 0, "driver-sized LUT memory refused");
    EXPECT(*(uint32_t *)arena == need, "mesh header size %u, expected %u", *(uint32_t *)arena, need);
    for (bad = 0, i = lut_size; i < ARENA; i++)
        bad += arena[i] != 0xa5;
    EXPECT(bad == 0, "%u bytes written past the driver-sized LUT memory", bad);
}
#endif

int main(void)
{
    arena = malloc(ARENA);
    if (!arena)
        return 1;
    test_size();
    test_unwind();
#if defined(PLATFORM_T33)
    test_ldc();
#endif
    free(arena);
    if (fails) {
        printf("snapraw_test: %d failures\n", fails);
        return 1;
    }
    printf("snapraw_test: OK\n");
    return 0;
}
