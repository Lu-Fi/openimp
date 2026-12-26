/* T40 IMP_ISP_DelSensor (host-only, no camera, openimp #1437): like the vendor
 * T40 1.3.1 libimp.a isp_tseries.c.o IMP_ISP_DelSensor, S_INPUT (vinum, off)
 * then RELEASE_SENSOR 0x80645406 with the 100-byte sensor info (+0x3fc..0x408);
 * a failed ioctl returns -1 and keeps the sensor added (+0x40c -> log, -1). */
#include <assert.h>
#include <stdarg.h>
#include <stddef.h>
#include <stdio.h>
#include <stdlib.h>
#define ioctl test_ioctl
#include "../../src/t40/openimp_p1.c"
#undef ioctl

#ifdef PLATFORM_T41
#error "T40 only"
#endif

_Static_assert(TISP_VIDIOC_UNREGISTER_SENSOR == 0x80645406U, "RELEASE_SENSOR");
_Static_assert(sizeof(IMPSensorInfo) == 100, "sensor info is 100 bytes");

static struct { unsigned long cmd[8]; void *arg[8]; int32_t w[8][2]; int fd[8], n, fail_at; } io;

int test_ioctl(int fd, unsigned long command, ...)
{
    va_list args;
    void *arg;
    int i = io.n;

    va_start(args, command);
    arg = va_arg(args, void *);
    va_end(args);
    if (i < 8) {
        io.cmd[i] = command;
        io.arg[i] = arg;
        io.fd[i] = fd;
        memcpy(io.w[i], arg, sizeof io.w[i]);
    }
    io.n++;
    if (io.fail_at == io.n) {
        errno = EINVAL;
        return -1;
    }
    return 0;
}

int openimp_t31_ivs_source_active(int fs_chn) { (void)fs_chn; return 0; }
void openimp_t31_ivs_capture(int fs_chn, const void *frame) { (void)fs_chn; (void)frame; }
void *IMP_MemPool_GetById(int id) { (void)id; return NULL; }
int DMA_PoolAllocDescriptor(int id, IMPDMABufferInfo *i, int size, const char *tag)
{ (void)id; (void)i; (void)size; (void)tag; return -1; }
int DMA_AllocDescriptor(IMPDMABufferInfo *i, int size, const char *tag)
{ (void)i; (void)size; (void)tag; abort(); }
int OpenIMP_P2_DMAState(uint32_t *a, uint32_t *b) { (void)a; (void)b; abort(); }
int OpenIMP_P2_DMARegion(uint32_t *a, uint32_t *b, void **c)
{ (void)a; (void)b; (void)c; abort(); }
int DMA_FreePhys(uint32_t p) { (void)p; return 0; }
int DMA_RmemFlushCache(void *a, uint32_t n, int d) { (void)a; (void)n; (void)d; abort(); }
OpenIMPProfileStamp openimp_profile_begin(void) { OpenIMPProfileStamp z; memset(&z, 0, sizeof z); return z; }
void openimp_profile_end(OpenIMPProfileStage st, OpenIMPProfileStamp t) { (void)st; (void)t; }
void openimp_profile_count(OpenIMPProfileCounter c, uint64_t n) { (void)c; (void)n; }
volatile uint32_t openimp_video_drop_frames;
int openimp_video_drop_set(void (*cb)(void)) { (void)cb; return 0; }
int64_t IMP_System_GetTimeStamp(void) { return 0; }
int64_t OpenIMP_P0_TimeStampBase(void) { return 0; }
int64_t OpenIMP_P0_NormalizeMonotonicTimeStamp(uint64_t t) { return (int64_t)t; }

static int ok;
#define CHECK(c) do { assert(c); ok++; } while (0)

static void arm(void)
{
    memset(&io, 0, sizeof io);
    p1.sensor_added = 1;
    p1.sensor_enabled = 0;
    strcpy(p1.sensor.name, "sc830ai");
}

int main(void)
{
    IMPSensorInfo info;
    memset(&info, 0, sizeof info);
    strcpy(info.name, "sc830ai");
    prepare_p1();
    p1.isp_open = 1;
    p1.isp_fd = 77;

    /* refused: not added / still enabled / bad args, no ioctl */
    CHECK(IMP_ISP_DelSensor(IMPVI_MAIN, &info) == -1);
    arm(); p1.sensor_enabled = 1;
    CHECK(IMP_ISP_DelSensor(IMPVI_MAIN, &info) == -1);
    CHECK(IMP_ISP_DelSensor(IMPVI_MAIN, NULL) == -1);
    CHECK(io.n == 0);

    /* vendor order: S_INPUT off, then RELEASE_SENSOR with the info */
    arm();
    CHECK(IMP_ISP_DelSensor(IMPVI_MAIN, &info) == 0);
    CHECK(io.n == 2);
    CHECK(io.cmd[0] == TISP_VIDIOC_S_INPUT && io.fd[0] == 77);
    CHECK(io.w[0][0] == 0 && io.w[0][1] == IMPVI_MAIN);   /* enable 0, vinum */
    CHECK(io.cmd[1] == 0x80645406UL && io.fd[1] == 77);
    CHECK(io.arg[1] == (void *)&info);
    CHECK(p1.sensor_added == 0 && p1.sensor.name[0] == 0);

    /* S_INPUT fails: no release, sensor stays added */
    arm(); io.fail_at = 1;
    CHECK(IMP_ISP_DelSensor(IMPVI_MAIN, &info) == -1);
    CHECK(io.n == 1 && p1.sensor_added == 1);

    /* RELEASE_SENSOR fails (driver streaming, -EINVAL): -1, sensor stays added */
    arm(); io.fail_at = 2;
    CHECK(IMP_ISP_DelSensor(IMPVI_MAIN, &info) == -1);
    CHECK(io.n == 2 && io.cmd[1] == 0x80645406UL && p1.sensor_added == 1);

    printf("t40 delsensor release: %d checks passed\n", ok);
    return 0;
}
