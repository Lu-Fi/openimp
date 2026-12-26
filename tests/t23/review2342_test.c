/*
 * review2342_test - OSD / IVS review findings of #2342 on the T23 build:
 * the real IMP_System_Init / Exit / Bind (src/t40/openimp_p0.c) with
 * src/t31/openimp_t31_ivs.c, src/t23/openimp_t23_osd.c and
 * src/t23/openimp_t23_isp_osd.c.  rmem, the ISP calls and (for one case) the
 * wall clock are faked.
 *
 *   O-03  PollingResult does not wait on the wall clock
 *   O-05  IVS groups, channels and threads end with IMP_System_Exit
 *   O-11  IMP_OSD_SetPoolSize(0) returns 0x80020002 (T23 1.3.0 0x5f70)
 *   O-12  a bad handle is reported before a bad group (T23 1.3.0 0x521c)
 *   O-15  a mosaic left of / above the frame is refused
 *   O-18  OSD groups, regions and their rmem end with IMP_System_Exit
 *   O-31  a shown ISP picture is hidden before its memory is freed
 *   O-32  GetRgnAttr_ISP hands out the OSD attribute, show flag always
 */
#include <errno.h>
#include <pthread.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

#include "dma_alloc.h"
#include "imp/imp_common.h"
#include "imp/imp_framesource.h"
#include "openimp_t31_ivs.h"
#include "openimp_t31_ivs_abi.h"
#include "t23/openimp_t23_osd.h"
#include "t23/openimp_t23_osd_abi.h"
#include "t23/openimp_t23_osd_pack.h"
#include "../fake_rmem.h"

int IMP_System_Init(void);
int IMP_System_Exit(void);
int IMP_System_GetBindbyDest(IMPCell *destination, IMPCell *source);
int64_t IMP_System_GetTimeStamp(void);
IMPIVSInterface *IMP_IVS_CreateMoveInterface(IMP_IVS_MoveParam *param);
void IMP_IVS_DestroyMoveInterface(IMPIVSInterface *moveInterface);
int IMP_IVS_CreateGroup(int group);
int IMP_IVS_CreateChn(int channel, IMPIVSInterface *handler);
int IMP_IVS_DestroyChn(int channel);
int IMP_IVS_RegisterChn(int group, int channel);
int IMP_IVS_StartRecvPic(int channel);
int IMP_IVS_PollingResult(int channel, int timeout_ms);
int IMP_OSD_SetPoolSize(int size);
int IMP_OSD_CreateGroup(int group);
IMPRgnHandle IMP_OSD_CreateRgn(IMPOSDRgnAttr *attr);
int IMP_OSD_RegisterRgn(IMPRgnHandle handle, int group, IMPOSDGrpRgnAttr *attr);
int IMP_OSD_GetGrpRgnAttr(IMPRgnHandle handle, int group, IMPOSDGrpRgnAttr *attr);
int IMP_OSD_RgnCreate_Query(IMPRgnHandle handle, IMPOSDRgnCreateStat *stat);
int IMP_OSD_SetMosaic(unsigned char *frame, IMPOSDMosaicAttr *attr);
int IMP_OSD_CreateRgn_ISP(int chn, IMPIspOsdAttrAsm *attr);
int IMP_OSD_SetRgnAttr_PicISP(int chn, int handle, IMPIspOsdAttrAsm *attr);
int IMP_OSD_ShowRgn_ISP(int chn, int handle, int show);
int IMP_OSD_DestroyRgn_ISP(int chn, int handle);
int IMP_OSD_SetRgnAttr_ISP(IMPOSDRgnAttr *attr, int show);
int IMP_OSD_GetRgnAttr_ISP(IMPOSDRgnAttr *attr, int *show);

static int failures;
#define CHECK(cond) do { \
        if (!(cond)) { \
            failures++; \
            fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond); \
        } \
    } while (0)

/* ---- rmem ---- */
#define NBUF 16
static struct { void *p; size_t size; } buf[NBUF];
static int live, alloc_fail;

int DMA_AllocDescriptor(IMPDMABufferInfo *out, int size, const char *tag)
{
    int i;

    (void)tag;
    if (alloc_fail)
        return -1;
    for (i = 0; i < NBUF && buf[i].p; i++)
        ;
    if (i == NBUF)
        return -1;
    buf[i].size = ((size_t)size + 4095u) & ~(size_t)4095u;
    buf[i].p = fake_rmem_map(buf[i].size);
    live++;
    memset(out, 0, sizeof(*out));
    out->virt_addr = (uint32_t)(uintptr_t)buf[i].p;
    out->phys_addr = 0x04000000u + 0x100000u * (uint32_t)i;
    out->size = (uint32_t)size;
    return 0;
}

static uint32_t isp_phys;           /* picture the ISP shows, 0 none */

int DMA_FreePhys(uint32_t phys)
{
    uint32_t i = (phys - 0x04000000u) / 0x100000u;

    CHECK(i < NBUF && buf[i].p);
    CHECK(phys != isp_phys);        /* O-31 */
    if (i < NBUF && buf[i].p) {
        fake_rmem_unmap(buf[i].p, buf[i].size);
        buf[i].p = NULL;
        live--;
    }
    return 0;
}

int DMA_RmemFlushCache(void *addr, uint32_t size, int dir)
{
    (void)addr; (void)size; (void)dir;
    return 0;
}

uint32_t DMA_VirtToPhys(const void *p) { return (uint32_t)(uintptr_t)p; }
void *DMA_PhysToVirt(uint32_t phys) { (void)phys; return NULL; }
int OpenIMP_HelixJpeg_Exit(void);
int OpenIMP_HelixJpeg_Exit(void) { return 0; }

/* FrameSource channel 1 feeds IVS group 0 */
int IMP_System_GetBindbyDest(IMPCell *destination, IMPCell *source)
{
    if (destination->deviceID != DEV_ID_IVS || destination->groupID != 0)
        return -1;
    source->deviceID = DEV_ID_FS;
    source->groupID = 1;
    source->outputID = 0;
    return 0;
}

/* ---- the ISP and FrameSource calls of the ISP OSD ---- */
int IMP_FrameSource_GetChnAttr(int chn, IMPFSChnAttr *attr)
{
    (void)chn; (void)attr;
    return -1;                      /* no channel: no frame check */
}

int IMP_ISP_Tuning_SetOSDAttr(T23ISPOSDAttr *a) { (void)a; return 0; }

int IMP_ISP_Tuning_SetOSDBlock(T23ISPOSDBlockAttr *b)
{
    isp_phys = b->osd_enable ? (uint32_t)(uintptr_t)b->osd_image : 0;
    return 0;
}

static int get_osd_fails;

int IMP_ISP_Tuning_GetOSDAttr(T23ISPOSDAttr *a)
{
    if (get_osd_fails)
        return -1;
    memset(a, 0x5a, sizeof(*a));
    return 0;
}

int IMP_ISP_Tuning_GetMaskBlock(T23ISPMaskBlockAttr *m)
{
    memset(m, 0x3c, sizeof(*m));
    return 0;
}

int IMP_ISP_Tuning_SetDrawBlock(T23ISPDrawBlockAttr *d) { (void)d; return 0; }

/* ---- clock: the next wall-clock reading is an hour ahead, as if the clock
 * was set back right after it ---- */
static int clock_ahead;
int __real_clock_gettime(clockid_t id, struct timespec *ts);
int __wrap_clock_gettime(clockid_t id, struct timespec *ts);
int __wrap_clock_gettime(clockid_t id, struct timespec *ts)
{
    int ret = __real_clock_gettime(id, ts);

    if (id == CLOCK_REALTIME && clock_ahead)
        ts->tv_sec += 3600;
    return ret;
}

/* ---- cases ---- */
static int threads(void)
{
    FILE *f = fopen("/proc/self/status", "r");
    char line[128];
    int n = -1;

    while (f && fgets(line, sizeof(line), f))
        if (sscanf(line, "Threads: %d", &n) == 1)
            break;
    if (f)
        fclose(f);
    return n;
}

static int foreign_exits;
static int foreign_pre(IMPIVSInterface *i, T31IVSFrameInfo *f) { (void)i; (void)f; return 0; }
static void foreign_exit(IMPIVSInterface *i) { (void)i; foreign_exits++; }
/* still running when IMP_System_Exit comes, and calls into System */
static int foreign_process(IMPIVSInterface *i, T31IVSFrameInfo *f)
{
    (void)i; (void)f;
    usleep(20000);
    (void)IMP_System_GetTimeStamp();
    return 1;
}

static void test_ivs_session(void)
{
    IMP_IVS_MoveParam p;
    IMPIVSInterface *inf, foreign;
    static uint32_t rec[0x428 / 4];
    uint8_t *frame = fake_rmem_map(320 * 240 * 3 / 2);
    int cycle, base;

    memset(&p, 0, sizeof(p));
    p.frameInfo.width = 320;
    p.frameInfo.height = 240;
    p.roiRectCnt = 1;
    p.sense[0] = 2;
    p.roiRect[0].p1.x = 319;
    p.roiRect[0].p1.y = 239;
    memset(&foreign, 0, sizeof(foreign));
    foreign.preProcessSync = foreign_pre;
    foreign.processAsync = foreign_process;
    foreign.exit = foreign_exit;
    rec[2] = 320;                   /* IMPFrameInfo width, height, size, virAddr */
    rec[3] = 240;
    rec[5] = 320 * 240 * 3 / 2;
    rec[7] = (uint32_t)(uintptr_t)frame;

    inf = IMP_IVS_CreateMoveInterface(&p);
    CHECK(inf != NULL);
    base = threads();
    for (cycle = 0; cycle < 3; cycle++) {
        CHECK(IMP_System_Init() == 0);
        CHECK(IMP_IVS_CreateGroup(0) == 0);
        CHECK(IMP_IVS_CreateChn(0, inf) == 0);
        CHECK(IMP_IVS_CreateChn(1, &foreign) == 0);
        CHECK(IMP_IVS_RegisterChn(0, 0) == 0);
        CHECK(IMP_IVS_StartRecvPic(0) == 0);
        CHECK(IMP_IVS_RegisterChn(0, 1) == 0);
        CHECK(IMP_IVS_StartRecvPic(1) == 0);
        CHECK(openimp_t31_ivs_source_active(1) == 1);
        openimp_t31_ivs_capture(1, rec);
        CHECK(IMP_System_Exit() == 0);
        CHECK(openimp_t31_ivs_source_active(1) == 0);
        CHECK(IMP_IVS_DestroyChn(0) == -1);     /* gone with the session */
        CHECK(IMP_IVS_RegisterChn(0, 0) == -1);
    }
    for (cycle = 0; cycle < 200 && threads() != base; cycle++)
        usleep(10000);              /* /proc lags behind pthread_join */
    CHECK(threads() == base);
    CHECK(foreign_exits == 0);
    CHECK(inf->priv == NULL);
    IMP_IVS_DestroyMoveInterface(inf);
    /* an explicit DestroyChn still ends a foreign interface */
    CHECK(IMP_IVS_CreateChn(1, &foreign) == 0);
    CHECK(IMP_IVS_DestroyChn(1) == 0 && foreign_exits == 1);
}

static void test_ivs_clock(void)
{
    struct timespec a, b;
    IMPIVSInterface foreign;

    memset(&foreign, 0, sizeof(foreign));
    foreign.preProcessSync = foreign_pre;
    CHECK(IMP_IVS_CreateChn(2, &foreign) == 0);
    clock_ahead = 1;
    alarm(20);                      /* the old code waits an hour here */
    clock_gettime(CLOCK_MONOTONIC, &a);
    CHECK(IMP_IVS_PollingResult(2, 150) == -1 && errno == ETIMEDOUT);
    clock_gettime(CLOCK_MONOTONIC, &b);
    alarm(0);
    clock_ahead = 0;
    CHECK((b.tv_sec - a.tv_sec) * 1000 + (b.tv_nsec - a.tv_nsec) / 1000000 >= 149);
    CHECK(IMP_IVS_DestroyChn(2) == 0);
}

static void test_osd_session(void)
{
    static uint32_t pic[32 * 16];
    IMPOSDRgnAttr a;
    IMPOSDGrpRgnAttr g;
    IMPOSDRgnCreateStat st;
    int cycle;

    memset(&a, 0, sizeof(a));
    a.type = OSD_REG_PIC;
    a.fmt = T23_OSD_PIX_BGRA;
    a.rect.p1.x = 31;
    a.rect.p1.y = 15;
    a.data.picData.pData = pic;
    memset(&g, 0, sizeof(g));
    for (cycle = 0; cycle < 3; cycle++) {
        CHECK(IMP_System_Init() == 0);
        CHECK(IMP_OSD_CreateGroup(0) == 0);
        CHECK(IMP_OSD_CreateRgn(&a) == 0);  /* always the first handle */
        CHECK(live == 1);
        CHECK(IMP_OSD_RegisterRgn(0, 0, &g) == 0);
        CHECK(IMP_System_Exit() == 0);
        CHECK(live == 0);
        CHECK(IMP_OSD_RgnCreate_Query(0, &st) == 0 && st.status == 0);
        CHECK(IMP_OSD_RegisterRgn(0, 0, &g) == T23_OSD_ERR_NOT_CONFIG);
    }
}

static void test_osd_codes(void)
{
    IMPOSDGrpRgnAttr g;

    CHECK(IMP_OSD_SetPoolSize(0) == T23_OSD_ERR_PARAM);
    CHECK(IMP_OSD_SetPoolSize(4096) == 0);
    CHECK(IMP_OSD_GetGrpRgnAttr(-1, 99, &g) == T23_OSD_ERR_PARAM);
    CHECK(IMP_OSD_GetGrpRgnAttr(0, 99, &g) == T23_OSD_ERR_CHNID);
}

static void test_mosaic(void)
{
    enum { FW = 64, FH = 32, PAD = 4096 };
    static uint8_t mem[PAD + FW * FH + PAD], ref[sizeof(mem)];
    IMPOSDMosaicAttr m;
    size_t i;

    for (i = 0; i < sizeof(mem); i++)
        ref[i] = mem[i] = (uint8_t)(i * 7u + (i >> 5));
    memset(&m, 0, sizeof(m));
    m.frame_width = FW;
    m.frame_height = FH;
    m.mosaic_width = 16;
    m.mosaic_height = 16;
    m.mosaic_min_size = 4;
    m.x = -8;
    CHECK(IMP_OSD_SetMosaic(mem + PAD, &m) == T23_OSD_ERR_NOT_SUPPORT);
    m.x = 0;
    m.y = -8;
    CHECK(IMP_OSD_SetMosaic(mem + PAD, &m) == T23_OSD_ERR_NOT_SUPPORT);
    m.x = 0x7ffffffe;
    m.y = 0;
    CHECK(IMP_OSD_SetMosaic(mem + PAD, &m) == T23_OSD_ERR_NOT_SUPPORT);
    CHECK(!memcmp(mem, ref, sizeof(mem)));
    m.x = FW - 16;
    m.y = FH - 16;
    CHECK(IMP_OSD_SetMosaic(mem + PAD, &m) == 0);
    CHECK(memcmp(mem, ref, sizeof(mem)));
    CHECK(!memcmp(mem, ref, PAD) && !memcmp(mem + PAD + FW * FH, ref + PAD + FW * FH, PAD));
}

static void test_isp_osd(void)
{
    static char pic[64 * 32 * 4];
    IMPIspOsdAttrAsm a;
    IMPOSDRgnAttr r;
    uint8_t want[sizeof(T23ISPOSDAttr)];
    int show = -1;

    CHECK(IMP_System_Init() == 0);
    memset(&a, 0, sizeof(a));
    a.type = ISP_OSD_REG_PIC;
    a.stsinglepicAttr.pic.osd_width = 16;
    a.stsinglepicAttr.pic.osd_height = 16;
    a.stsinglepicAttr.pic.osd_stride = 64;
    a.stsinglepicAttr.pic.osd_image = pic;
    CHECK(IMP_OSD_CreateRgn_ISP(0, NULL) == 0);
    CHECK(IMP_OSD_SetRgnAttr_PicISP(0, 0, &a) == 0);
    CHECK(IMP_OSD_ShowRgn_ISP(0, 0, 1) == 0 && isp_phys != 0);
    /* bigger picture on the shown slot, no memory: hidden, not freed under
     * the ISP */
    a.stsinglepicAttr.pic.osd_height = 32;
    alloc_fail = 1;
    CHECK(IMP_OSD_SetRgnAttr_PicISP(0, 0, &a) == -1);
    alloc_fail = 0;
    CHECK(isp_phys == 0);
    CHECK(IMP_OSD_SetRgnAttr_PicISP(0, 0, &a) == 0);
    CHECK(IMP_OSD_ShowRgn_ISP(0, 0, 1) == 0 && isp_phys != 0);
    CHECK(IMP_OSD_DestroyRgn_ISP(0, 0) == 0 && isp_phys == 0 && live == 0);

    memset(&r, 0, sizeof(r));
    r.type = OSD_REG_ISP_LINE_RECT;
    CHECK(IMP_OSD_SetRgnAttr_ISP(&r, 1) == 0);
    CHECK(IMP_OSD_GetRgnAttr_ISP(&r, &show) == 0 && show == 1);
    /* the part in front of the mask block keeps the OSD attribute */
    memset(want, 0x5a, sizeof(want));
    CHECK(!memcmp(&r.osdispdraw.stpicAttr, want,
                  offsetof(IMPOSDIspDraw, stCoverAttr) - offsetof(IMPOSDIspDraw, stpicAttr) <
                          sizeof(want)
                      ? offsetof(IMPOSDIspDraw, stCoverAttr) - offsetof(IMPOSDIspDraw, stpicAttr)
                      : sizeof(want)));
    show = -1;
    get_osd_fails = 1;
    CHECK(IMP_OSD_GetRgnAttr_ISP(&r, &show) == -1 && show == 1);
    get_osd_fails = 0;
    CHECK(IMP_System_Exit() == 0);
}

int main(int argc, char **argv)
{
    static void (*const cases[])(void) = {
        test_osd_codes, test_mosaic, test_ivs_session,
        test_osd_session, test_isp_osd, test_ivs_clock,
    };
    int only = argc > 1 ? atoi(argv[1]) : -1;   /* one case, or all */
    int i;

    for (i = 0; i < (int)(sizeof(cases) / sizeof(cases[0])); i++)
        if (only < 0 || only == i)
            cases[i]();
    if (failures) {
        fprintf(stderr, "review2342: %d failures\n", failures);
        return 1;
    }
    printf("review2342: IVS / OSD session end, codes, mosaic, ISP OSD, clock step OK\n");
    return 0;
}
