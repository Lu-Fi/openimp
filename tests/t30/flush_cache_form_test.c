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

static int nflush, ioctl_ret;
static struct rmem_flush_info last;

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

    printf("flush_cache_form_test: PASS\n");
    return 0;
}
