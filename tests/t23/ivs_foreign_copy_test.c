/*
 * openimp #1194: the frame a foreign IVS interface gets in processAsync.
 *
 * The vendor hands processAsync the locked capture frame with its phyAddr
 * (T41 1.2.5 ivs.c.o ivs_update 0x974 VBMLockFrameByVaddr).  OpenIMP keeps
 * a private copy; this test pins that the copy
 *  - carries the frame bytes and the frame record (size, format, time stamp),
 *  - lives in rmem with a phyAddr that maps to its virAddr and is written
 *    back to memory (flush dir 1) when the arena has room,
 *  - falls back to a heap copy with phyAddr 0 when the arena is short, the
 *    allocation fails or OPENIMP_IVS_COPY_RMEM=0 (second process run),
 *  - is given back to the arena by DestroyChn.
 * preProcessSync keeps seeing the capture frame itself.
 */
#define _GNU_SOURCE
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <pthread.h>
#include <unistd.h>
#include <sys/mman.h>

#include "imp/imp_common.h"
#include "dma_alloc.h"
#include "openimp_t31_ivs.h"
#include "openimp_t31_ivs_abi.h"
#include "../fake_rmem.h"

int IMP_IVS_CreateGroup(int group);
int IMP_IVS_DestroyGroup(int group);
int IMP_IVS_CreateChn(int channel, IMPIVSInterface *handler);
int IMP_IVS_DestroyChn(int channel);
int IMP_IVS_RegisterChn(int group, int channel);
int IMP_IVS_UnRegisterChn(int channel);
int IMP_IVS_StartRecvPic(int channel);
int IMP_IVS_StopRecvPic(int channel);
int IMP_IVS_PollingResult(int channel, int timeout_ms);
int IMP_IVS_GetResult(int channel, void **result);
int IMP_IVS_ReleaseResult(int channel, void *result);

#define FS_CHN 1
#define W 320
#define H 240
#define FRAME_PHYS 0x02000000u
#define COPY_PHYS  0x06400000u
#define KEEP       (2u * 1024u * 1024u)     /* IVS_COPY_RMEM_KEEP */

static int failures;

#define CHECK(cond, ...) do {                                         \
        if (!(cond)) {                                                \
            failures++;                                               \
            fprintf(stderr, "FAIL %s:%d: ", __FILE__, __LINE__);      \
            fprintf(stderr, __VA_ARGS__);                             \
            fputc('\n', stderr);                                      \
        }                                                             \
    } while (0)

/* ---- stubs for what libimp provides around the IVS file ---- */

int IMP_System_GetBindbyDest(IMPCell *destination, IMPCell *source)
{
    if (destination->deviceID != DEV_ID_IVS || destination->groupID != 0)
        return -1;
    source->deviceID = DEV_ID_FS;
    source->groupID = FS_CHN;
    source->outputID = 0;
    return 0;
}

static size_t arena_largest;        /* DMA_RmemStats answer */
static int arena_stats_ret;
static int alloc_fail;
static int allocs, frees, stats_calls;
static uint32_t alloc_size, alloc_virt, freed_phys;
static int wback_calls;
static uint32_t wback_virt, wback_size;

int DMA_RmemStats(size_t *used, size_t *size, size_t *largest_free)
{
    stats_calls++;
    if (arena_stats_ret != 0)
        return arena_stats_ret;
    *used = 0;
    *size = 64u << 20;
    *largest_free = arena_largest;
    return 0;
}

int DMA_AllocDescriptorTop(IMPDMABufferInfo *info, int size, const char *tag)
{
    (void)tag;
    allocs++;
    if (alloc_fail)
        return -1;
    alloc_size = (uint32_t)size;
    alloc_virt = (uint32_t)(uintptr_t)fake_rmem_map((size_t)size);
    info->virt_addr = alloc_virt;
    info->phys_addr = COPY_PHYS;
    info->size = (uint32_t)size;
    return 0;
}

int DMA_FreePhys(uint32_t phys)
{
    frees++;
    freed_phys = phys;
    return 0;
}

int DMA_RmemFlushCache(void *virt_addr, uint32_t size, int dir)
{
    if (dir == 1) {
        wback_calls++;
        wback_virt = (uint32_t)(uintptr_t)virt_addr;
        wback_size = size;
    }
    return 0;
}

/* ---- the foreign interface ---- */

static uint8_t *frame_mem;
static uint32_t frame_size;
static T31IVSFrameInfo seen_pre, seen_proc;
static int pre_calls, proc_calls, proc_equal, exits;
static int result_word;

static int f_init(IMPIVSInterface *inf) { (void)inf; return 0; }
static void f_exit(IMPIVSInterface *inf) { (void)inf; exits++; }

static int f_pre(IMPIVSInterface *inf, T31IVSFrameInfo *frame)
{
    (void)inf;
    seen_pre = *frame;
    pre_calls++;
    return 0;
}

static int f_proc(IMPIVSInterface *inf, T31IVSFrameInfo *frame)
{
    (void)inf;
    seen_proc = *frame;
    proc_equal = frame->virAddr &&
        memcmp((const void *)(uintptr_t)frame->virAddr, frame_mem,
               frame_size) == 0;
    proc_calls++;
    return 0;
}

static int f_get(IMPIVSInterface *inf, void **result)
{
    (void)inf;
    *result = &result_word;
    return 0;
}

static int f_rel(IMPIVSInterface *inf, void *result)
{
    (void)inf;
    (void)result;
    return 0;
}

static IMPIVSInterface foreign = {
    .pixfmt = 0,
    .init = f_init,
    .exit = f_exit,
    .preProcessSync = f_pre,
    .processAsync = f_proc,
    .getResult = f_get,
    .releaseResult = f_rel,
};

static void put32(uint8_t *rec, size_t off, uint32_t v)
{
    memcpy(rec + off, &v, sizeof(v));
}

static void make_record(uint8_t *rec, int index)
{
    memset(rec, 0, 0x428);
    put32(rec, 0x00, (uint32_t)index);
    put32(rec, 0x04, FS_CHN);
    put32(rec, 0x08, W);
    put32(rec, 0x0c, H);
    put32(rec, 0x10, 0x3231564eu);
    put32(rec, 0x14, frame_size);
    put32(rec, 0x18, FRAME_PHYS);
    put32(rec, 0x1c, (uint32_t)(uintptr_t)frame_mem);
}

static int feed(int index)
{
    uint8_t rec[0x428];
    void *res = NULL;
    int attempt, before = proc_calls;

    for (attempt = 0; attempt < 20; attempt++) {
        unsigned int k;

        for (k = 0; k < frame_size; k++)
            frame_mem[k] = (uint8_t)(k * 7u + (unsigned int)index * 13u);
        make_record(rec, index);
        openimp_t31_ivs_capture(FS_CHN, rec);
        if (IMP_IVS_PollingResult(0, 1000) == 0) {
            CHECK(IMP_IVS_GetResult(0, &res) == 0, "GetResult");
            (void)IMP_IVS_ReleaseResult(0, res);
            return proc_calls == before + 1 ? 0 : -1;
        }
    }
    return -1;
}

static void start(void)
{
    CHECK(IMP_IVS_CreateGroup(0) == 0, "CreateGroup");
    CHECK(IMP_IVS_CreateChn(0, &foreign) == 0, "CreateChn");
    CHECK(IMP_IVS_RegisterChn(0, 0) == 0, "RegisterChn");
    CHECK(IMP_IVS_StartRecvPic(0) == 0, "StartRecvPic");
}

static void stop(void)
{
    CHECK(IMP_IVS_StopRecvPic(0) == 0, "StopRecvPic");
    CHECK(IMP_IVS_UnRegisterChn(0) == 0, "UnRegisterChn");
    CHECK(IMP_IVS_DestroyChn(0) == 0, "DestroyChn");
    CHECK(IMP_IVS_DestroyGroup(0) == 0, "DestroyGroup");
}

static void check_common(const char *what)
{
    CHECK(proc_equal, "%s: processAsync frame bytes differ from the capture", what);
    CHECK(seen_pre.virAddr == (uint32_t)(uintptr_t)frame_mem &&
          seen_pre.phyAddr == FRAME_PHYS,
          "%s: preProcessSync must see the capture frame (virt %#x phys %#x)",
          what, seen_pre.virAddr, seen_pre.phyAddr);
    CHECK(seen_proc.virAddr != (uint32_t)(uintptr_t)frame_mem,
          "%s: processAsync must not get the unlocked capture buffer", what);
    CHECK(seen_proc.width == W && seen_proc.height == H &&
          seen_proc.size == frame_size &&
          seen_proc.pixfmt == seen_pre.pixfmt,
          "%s: frame record not carried over", what);
}

/* arena has room: rmem copy, valid phyAddr, written back, freed on destroy */
static void test_rmem(void)
{
    arena_largest = frame_size + KEEP;      /* exactly the limit */
    start();
    CHECK(feed(1) == 0, "rmem: no result");
    check_common("rmem");
    CHECK(allocs == 1 && alloc_size >= frame_size, "rmem: allocs %d size %u",
          allocs, alloc_size);
    CHECK(seen_proc.phyAddr == COPY_PHYS, "rmem: phyAddr %#x, want %#x",
          seen_proc.phyAddr, COPY_PHYS);
    CHECK(seen_proc.virAddr == alloc_virt, "rmem: virAddr is not the rmem block");
    CHECK(wback_calls == 1 && wback_virt == alloc_virt &&
          wback_size == frame_size, "rmem: write back %d %#x %u", wback_calls,
          wback_virt, wback_size);
    CHECK(feed(2) == 0, "rmem: no second result");
    check_common("rmem 2");
    CHECK(allocs == 1 && wback_calls == 2 && seen_proc.phyAddr == COPY_PHYS,
          "rmem: second frame must reuse the block (allocs %d)", allocs);
    CHECK(frees == 0, "rmem: freed while in use");
    stop();
    CHECK(frees == 1 && freed_phys == COPY_PHYS, "rmem: frees %d phys %#x",
          frees, freed_phys);
    CHECK(exits == 1, "exit calls %d", exits);
}

/* one byte short of the headroom: heap copy, phyAddr 0, arena untouched */
static void test_short_arena(void)
{
    allocs = frees = wback_calls = 0;
    arena_largest = frame_size + KEEP - 1u;
    start();
    CHECK(feed(3) == 0, "short: no result");
    check_common("short");
    CHECK(allocs == 0 && seen_proc.phyAddr == 0 && wback_calls == 0,
          "short: allocs %d phyAddr %#x wback %d", allocs, seen_proc.phyAddr,
          wback_calls);
    stop();
    CHECK(frees == 0, "short: a heap copy went to DMA_FreePhys");
}

/* allocation refused / no arena: heap copy */
static void test_alloc_fail(void)
{
    allocs = frees = wback_calls = 0;
    arena_largest = 32u << 20;
    alloc_fail = 1;
    start();
    CHECK(feed(4) == 0, "fail: no result");
    check_common("fail");
    CHECK(allocs == 1 && seen_proc.phyAddr == 0 && wback_calls == 0,
          "fail: allocs %d phyAddr %#x", allocs, seen_proc.phyAddr);
    stop();
    alloc_fail = 0;
    allocs = 0;
    arena_stats_ret = -1;
    start();
    CHECK(feed(5) == 0, "noarena: no result");
    check_common("noarena");
    CHECK(allocs == 0 && seen_proc.phyAddr == 0, "noarena: allocs %d phyAddr %#x",
          allocs, seen_proc.phyAddr);
    stop();
    arena_stats_ret = 0;
    CHECK(frees == 0, "fail: a heap copy went to DMA_FreePhys");
}

/* OPENIMP_IVS_COPY_RMEM=0 (own process: the switch is read once) */
static void test_env_off(void)
{
    arena_largest = 32u << 20;
    start();
    CHECK(feed(6) == 0, "off: no result");
    check_common("off");
    CHECK(allocs == 0 && stats_calls == 0 && seen_proc.phyAddr == 0 &&
          wback_calls == 0, "off: allocs %d stats %d phyAddr %#x", allocs,
          stats_calls, seen_proc.phyAddr);
    stop();
    CHECK(frees == 0, "off: DMA_FreePhys called");
}

int main(int argc, char **argv)
{
    frame_size = (uint32_t)W * (((uint32_t)H + 15u) & ~15u) * 3u / 2u;
    frame_mem = fake_rmem_map(frame_size);
    if (argc > 1 && strcmp(argv[1], "off") == 0) {
        setenv("OPENIMP_IVS_COPY_RMEM", "0", 1);
        test_env_off();
    } else {
        unsetenv("OPENIMP_IVS_COPY_RMEM");
        test_rmem();
        test_short_arena();
        test_alloc_fail();
    }
    if (failures) {
        fprintf(stderr, "%d check(s) failed\n", failures);
        return 1;
    }
    printf("IVS foreign copy (%s): all checks passed\n",
           argc > 1 ? argv[1] : "rmem");
    return 0;
}
