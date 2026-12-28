/* #2286 (E1a-15): DMA_RmemFlushCache never asks the rmem driver to sync
 * past the end of the rmem mapping. The encoder rounds its command-ring
 * syncs up to 1 MiB; with the ring in the last MiB of the arena the old
 * T40 arm passed the whole 1 MiB on. Built for T40 (virtual address) and
 * T41 (physical address, clipped before #2286 already). */
#include <assert.h>
#include <stdarg.h>
#include <stdio.h>
#include <string.h>
#include <sys/ioctl.h>

static int fake_ioctl(int fd, unsigned long req, ...);
#define ioctl fake_ioctl
#include "../../src/t40/openimp_p2_dma.c"
#undef ioctl

static struct p2_flush_info last;
static int calls;

static int fake_ioctl(int fd, unsigned long req, ...)
{
    va_list ap;

    (void)fd;
    va_start(ap, req);
    if (req == P2_RMEM_FLUSH_IOCTL) {
        last = *va_arg(ap, struct p2_flush_info *);
        calls++;
    }
    va_end(ap);
    return 0;
}

#define RMEM_SIZE (4U * 1024U * 1024U)
#define RMEM_BASE 0x02800000U
static unsigned char arena[RMEM_SIZE] __attribute__((aligned(4096))); /* bss, untouched */

int main(void)
{
    unsigned char *ring;
    unsigned char other[64];

    p2_dma.mapping = arena;
    p2_dma.base = RMEM_BASE;
    p2_dma.size = RMEM_SIZE;
    p2_dma.fd = 3;
    /* command ring 0x2600 bytes in the last MiB, entry 5 of 19 */
    ring = arena + RMEM_SIZE - 0x2600U;
    assert(DMA_RmemFlushCache(ring + 5 * 0x200, 0x100000U, 1) == 0);
    assert(calls == 1);
    if (last.length != 0x2600U - 5 * 0x200) {
        fprintf(stderr, "FAIL: sync length 0x%x past the mapping end "
                "(expected 0x%x)\n", last.length, 0x2600U - 5 * 0x200);
        return 1;
    }
    /* well inside: 1 MiB stays 1 MiB */
    assert(DMA_RmemFlushCache(arena + 0x1000, 0x100000U, 0) == 0);
    assert(last.length == 0x100000U && last.direction == 0);
    /* #2320: IMP_FlushCache(vaddr, size, dir) passes the caller's dir on
     * (vendor T40 0x16f58 / T41 0x19678 keep a2); it was always 1 before */
    {
        int (*flush)(void *, uint32_t, int) =
            (int (*)(void *, uint32_t, int))(void (*)(void))IMP_FlushCache;

        assert(flush(arena + 0x2000, 0x1000U, 2) == 0);
        assert(last.length == 0x1000U && last.direction == 2);
        assert(IMP_PoolFlushCache(arena + 0x2000, 0x1000U) == 0);
        assert(last.direction == 1);
        /* #2139: the kernel BUG()s on a direction above 2 and on length 0;
         * neither reaches it, the last byte of the arena still does */
        calls = 0;
        assert(flush(arena + 0x2000, 0x1000U, 3) == -1);
        assert(flush(arena + 0x2000, 0x1000U, -1) == -1);
        assert(flush(arena + 0x2000, 0U, 1) == -1);
        assert(calls == 0);
        assert(flush(arena + RMEM_SIZE - 1U, 0x1000U, 1) == 0);
        assert(calls == 1 && last.length == 1U);
    }
#if !defined(PLATFORM_T41)
    /* T40: a mapping outside the arena goes on unchanged */
    assert(DMA_RmemFlushCache(other, 0x100000U, 1) == 0);
    assert(last.length == 0x100000U);
#else
    assert(DMA_RmemFlushCache(other, 0x100000U, 1) == -1);
#endif
    printf("rmem-flush: OK\n");
    return 0;
}
