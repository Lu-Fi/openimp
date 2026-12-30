/* IMP_FrameSource_CreateChn waits for /dev/framechanN (host-only, no camera, openimp #2614).  The driver removes the nodes
 * with the sensor and makes them again with the next AddSensor; until the hotplug helper is done open gives ENOENT.
 * Vendor EnableChn: 257 tries, 10 ms apart (T41 1.2.5 0x7340c / 0x734c4, T40 1.3.1 0x95a14 / 0x95ac0). */
#include <assert.h>
#include <errno.h>
#include <fcntl.h>
#include <stdarg.h>
#include <stddef.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
static int fake_open(const char *path, int flags);
static int fake_wait(unsigned int us);
#define open(path, flags) fake_open((path), (flags))
#define usleep(us) fake_wait(us)
#include "../../src/t40/openimp_p1.c"
#undef open
#undef usleep

static int missing, tries, waits, wait_us, held, create_at;
static int open_err = ENOENT;
static char last[32];

static int fake_open(const char *path, int flags)
{
    (void)flags;
    snprintf(last, sizeof(last), "%s", path);
    tries++;
    if (missing > 0) {
        missing--;
        errno = open_err;
        return -1;
    }
    return 77;
}

static int fake_wait(unsigned int us)
{
    waits++;
    wait_us = (int)us;
    if (p1_lock) {
        held++;
        return 0;
    }
    if (waits == create_at)
        p1.channels[1].created = 1;     /* another thread was faster */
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

static int create(int channel, int n)
{
    IMPFSChnAttr a;

    memset(&a, 0, sizeof(a));
    a.picWidth = 640;
    a.picHeight = 360;
    p1.channels[1].created = 0;
    missing = n;
    tries = waits = held = 0;
    errno = 0;
    return IMP_FrameSource_CreateChn(channel, &a);
}

int main(void)
{
    /* the node is there */
    CHECK(create(1, 0) == 0 && tries == 1 && waits == 0);
    CHECK(!strcmp(last, "/dev/framechan1") && p1.channels[1].created && p1.channels[1].fd == 77);
    /* it comes back late: up to 256 waits of 10 ms, other threads can use the library meanwhile */
    CHECK(create(1, 3) == 0 && tries == 4 && waits == 3 && wait_us == 10000);
    CHECK(create(1, 256) == 0 && tries == 257 && held == 0);
    CHECK(p1.channels[1].fd == 77 && p1.channels[1].attr.picWidth == 640);
    /* never: -1 with the reason */
    CHECK(create(1, 1000) == -1 && errno == ENOENT && tries == 257 && waits == 256);
    CHECK(!p1.channels[1].created);
    /* an old node without a device is waited for as well (#2633), any other error is final */
    open_err = ENODEV;
    CHECK(create(1, 3) == 0 && tries == 4);
    open_err = EBUSY;
    CHECK(create(1, 3) == -1 && errno == EBUSY && tries == 1 && waits == 0 && !p1.channels[1].created && !p1_lock);
    open_err = EACCES;
    CHECK(create(1, 3) == -1 && errno == EACCES && tries == 1 && waits == 0 && p1.last_errno == EACCES);
    open_err = ENOENT;
    /* created by another thread during the wait: refused, not opened twice */
    create_at = 2;
    CHECK(create(1, 5) == -1 && tries == 2);
    printf("framechan open: %d checks passed\n", ok);
    return 0;
}
