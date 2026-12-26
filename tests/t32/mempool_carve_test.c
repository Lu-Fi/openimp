/* #2322 (S-08): T32 / T33 IMP_System_MemPoolRequest = IMP_MemPool_InitPool
 * reserves the pool block once; allocations for that pool are carved out of
 * the block (vendor) instead of taking more rmem.  A full pool fails, the
 * block is never mistaken for a carved buffer at offset 0, and the pool is
 * released only after its buffers.
 *
 * #2476: a buffer is written back and invalidated while it is still taken,
 * from the pool as from the arena. */
#define _GNU_SOURCE
#include <assert.h>
#include <fcntl.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <sys/ioctl.h>

static int fake_ioctl(int fd, unsigned long req, ...);
#define ioctl fake_ioctl
#include "../../src/dma_alloc.c"
#include "../../src/core/imp_log_emit.c"

static unsigned char arena[2 * 1024 * 1024] __attribute__((aligned(4096)));

/* the cache call of the rmem driver: what was taken at that moment */
static struct { uint32_t addr, len, dir; } flush;
static int flushes, live_then;
static size_t used_then;

static int fake_ioctl(int fd, unsigned long req, ...)
{
    va_list ap;

    (void)fd;
    va_start(ap, req);
    if (req == RMEM_IOCTL_FLUSH_CACHE) {
        memcpy(&flush, va_arg(ap, void *), sizeof(flush));
        flushes++;
        live_then = g_mem_pools[1].live;
        used_then = g_rmem_arena.used;
    }
    va_end(ap);
    return 0;
}

/* free it: exactly one write-back + invalidate of the whole buffer, before the release */
static void free_flushed(const IMPDMABufferInfo *b)
{
    int live = g_mem_pools[1].live, n = flushes;
    size_t used = g_rmem_arena.used;

    assert(IMP_Free(b->phys_addr) == 0);
    assert(flushes == n + 1);
    assert(flush.addr == b->virt_addr && flush.len >= b->size && flush.dir == 0);
    assert(live_then == live && used_then == used);
    assert(g_mem_pools[1].live + (int)(g_rmem_arena.used / 65536) < live + (int)(used / 65536));
}

int main(void)
{
    IMPDMABufferInfo pool, a, b, c, info;
    size_t used;

    g_dma_initialized = 1;
    g_rmem_supported = 1;
    g_mem_fd = open("/dev/null", O_RDWR);
    g_is_rmem = 1;
    g_rmem_virt_base = arena;
    g_rmem_base_phys = 0x1000000;
    g_rmem_size = sizeof(arena);

    assert(IMP_MemPool_InitPool(1, 256 * 1024, 0) == 0);
    assert(IMP_MemPool_GetById(1, &pool) == 0 && pool.size == 256 * 1024);
    used = g_rmem_arena.used;
    assert(used == 256 * 1024);

    /* carved inside the block, no new rmem */
    assert(DMA_PoolAllocDescriptor(1, &a, 64 * 1024, "fs-chn") == 0);
    assert(a.phys_addr >= pool.phys_addr &&
           a.phys_addr + a.size <= pool.phys_addr + pool.size);
    assert(g_rmem_arena.used == used);
    assert(DMA_PoolAllocDescriptor(1, &b, 128 * 1024, "fs-chn") == 0);
    assert(b.phys_addr >= pool.phys_addr &&
           b.phys_addr + b.size <= pool.phys_addr + pool.size);
    assert(g_rmem_arena.used == used);

    /* full: fails, no fallback to the arena */
    assert(DMA_PoolAllocDescriptor(1, &c, 128 * 1024, "fs-chn") < 0);
    assert(g_rmem_arena.used == used);

    /* the carve at offset 0 is the carve, not the pool block */
    assert(a.phys_addr == pool.phys_addr);
    assert(IMP_Get_Info(&info, a.phys_addr) == 0 && info.size == 64 * 1024);
    assert(IMP_MemPool_Release(1) == -1);         /* buffers live */
    free_flushed(&a);
    assert(IMP_MemPool_GetById(1, &info) == 0);   /* pool still there */
    assert(DMA_PoolAllocDescriptor(1, &c, 64 * 1024, "fs-chn") == 0);
    assert(c.phys_addr == pool.phys_addr);        /* its room is reused */
    free_flushed(&c);
    free_flushed(&b);
    assert(g_rmem_arena.used == used);

    /* no pool: the arena as before */
    assert(DMA_PoolAllocDescriptor(5, &c, 64 * 1024, "other") == 0);
    assert(g_rmem_arena.used == used + 64 * 1024);
    free_flushed(&c);

    assert(IMP_MemPool_Release(1) == 0);
    assert(g_rmem_arena.used == 0);
    assert(IMP_MemPool_GetById(1, &info) == -1);
    printf("mempool_carve_test: PASS\n");
    return 0;
}
