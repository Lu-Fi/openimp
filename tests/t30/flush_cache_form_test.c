/* #2320 (S-06): IMP_FlushCache has the vendor form (vaddr, size, dir) and
 * really flushes on the rmem backend: ioctl 0xc00c7200 {cached vaddr, size,
 * dir} with the caller's dir, its result returned; NULL / 0 refused.
 * IMP_PoolFlushCache returns 0 like the vendor stub. */
#define _GNU_SOURCE
#include <assert.h>
#include <fcntl.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>

static int test_ioctl(int fd, unsigned long cmd, ...);
#define ioctl test_ioctl
#include "../../src/dma_alloc.c"
#undef ioctl
#include "../../src/core/imp_log_emit.c"

static int nflush, ioctl_ret, navpu;
static struct rmem_flush_info last;
static struct avpu_flush_cache_info alast;

static int test_ioctl(int fd, unsigned long cmd, ...)
{
    va_list ap;
    void *arg;

    (void)fd;
    va_start(ap, cmd);
    arg = va_arg(ap, void *);
    va_end(ap);
    if (cmd == RMEM_IOCTL_FLUSH_CACHE) {
        memcpy(&last, arg, sizeof(last));
        nflush++;
        return ioctl_ret;
    }
    if (cmd == AVPU_FLUSH_CACHE) {
        memcpy(&alast, arg, sizeof(alast));
        navpu++;
        return ioctl_ret;
    }
    return -1;
}

static unsigned char arena[1024 * 1024] __attribute__((aligned(4096)));

typedef int (*vendor_flush_fn)(void *vaddr, uint32_t size, int dir);

int main(void)
{
    vendor_flush_fn flush = (vendor_flush_fn)(void (*)(void))IMP_FlushCache;
    IMPDMABufferInfo a;
    unsigned char *va;

    g_dma_initialized = 1;
    g_rmem_supported = 1;
    g_mem_fd = open("/dev/null", O_RDWR);
    g_is_rmem = 1;
    g_rmem_virt_base = arena;
    g_rmem_base_phys = 0x1000000;
    g_rmem_size = sizeof(arena);

    assert(!DMA_AllocDescriptor(&a, 64 * 1024, "flush"));
    va = arena + (a.phys_addr - 0x1000000);

    assert(flush(va + 64, 4096, 2) == 0);         /* invalidate */
    assert(nflush == 1);
    assert(last.addr == (unsigned int)(uintptr_t)(va + 64));
    assert(last.size == 4096 && last.dir == 2);
    assert(flush(va, 8192, 1) == 0);              /* write back */
    assert(nflush == 2 && last.dir == 1 && last.size == 8192);
    ioctl_ret = -1;                               /* driver result returned */
    assert(flush(va, 8192, 1) == -1);
    ioctl_ret = 0;
    assert(flush(NULL, 4096, 1) == -1 && flush(va, 0, 1) == -1);
    assert(nflush == 3);

    assert(IMP_PoolFlushCache(va, 4096) == 0);    /* vendor: 0 */
    assert(IMP_PoolFlushCache(NULL, 4096) == -1);

    /* #2139: the kernel flush ioctls BUG() on len 0 and on a direction above 2 (DMA_NONE and beyond), so the
     * library never sends either, on the rmem and on the AVPU (T40 / T41) path. */
    nflush = 0;
    assert(flush(va, 4096, 3) == -1 && flush(va, 4096, -1) == -1 && flush(va, 4096, 99) == -1);
    assert(nflush == 0);
    assert(flush(va, 4096, 0) == 0 && nflush == 1 && last.dir == 0);
    {
        static DMABufferRecord rec;
        static unsigned char bufmem[8192] __attribute__((aligned(4096)));
        uint32_t off, sizes[] = { 1, 17, 4096, 8192, 100000, 0xffffffffu };
        unsigned int k;

        g_is_rmem = 0;
        g_is_avpu = 1;
        rec.virt_addr = bufmem;
        rec.phys_addr = 0x2000000;
        rec.size = sizeof(bufmem);
        g_buffer_registry[0] = &rec;
        assert(flush(bufmem, 4096, 1) == 0 && navpu == 1);
        assert(alast.addr == (uint32_t)(uintptr_t)bufmem && alast.len == 4096 && alast.dir == 1);
        assert(flush(bufmem + 8192 - 16, 4096, 2) == 0 && alast.len == 16);   /* clipped to the buffer */
        navpu = 0;
        assert(flush(bufmem + 8192, 64, 1) == -1 && navpu == 0);               /* one past the end */
        assert(flush(bufmem, 4096, 3) == -1 && flush(bufmem, 4096, -1) == -1 && flush(bufmem, 4096, 99) == -1);
        assert(navpu == 0);
        for (off = 0; off < 8192; off += 509)
            for (k = 0; k < sizeof(sizes) / sizeof(sizes[0]); k++) {
                int dir;

                for (dir = 0; dir <= 2; dir++) {
                    navpu = 0;
                    assert(flush(bufmem + off, sizes[k], dir) == 0);
                    assert(navpu == 1 && alast.len > 0 && alast.dir <= 2);
                    assert(alast.addr >= (uint32_t)(uintptr_t)bufmem &&
                           (uint64_t)alast.addr + alast.len <= (uint64_t)(uint32_t)(uintptr_t)bufmem + sizeof(bufmem));
                }
            }
        g_buffer_registry[0] = NULL;
    }

    printf("flush_cache_form_test: PASS\n");
    return 0;
}
