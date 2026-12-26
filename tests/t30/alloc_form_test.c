/* #2345 (review S-11, S-10): IMP_Alloc / IMP_PoolAlloc of src/dma_alloc.c with
 * a descriptor below 256 MB (.data / heap of a non-PIE program) and no owner
 * are the vendor form: status 0 and the descriptor filled, not a buffer of
 * "address" bytes. The legacy size form stays. A kernel block that finds no
 * registry slot goes back to the driver. */
#define _GNU_SOURCE
#include <assert.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>

#include "../../src/dma_alloc.c"
#include "../../src/core/imp_log_emit.c"

static unsigned char arena[1024 * 1024] __attribute__((aligned(4096)));
static int kernel_blocks;

int __wrap_ioctl(int fd, unsigned long req, void *arg)
{
    (void)fd;
    if (req == IOCTL_MEM_ALLOC) {
        kernel_blocks++;
        ((mem_alloc_req_t *)arg)->phys_addr = 0x2000000;
        return 0;
    }
    if (req == IOCTL_MEM_FREE) {
        assert(((mem_alloc_req_t *)arg)->phys_addr == 0x2000000);
        kernel_blocks--;
        return 0;
    }
    return -1;
}

int main(void)
{
    static DMABufferRecord other;
    IMPDMABufferInfo *low, d;
    size_t used;
    uintptr_t r;
    int i;

    g_dma_initialized = 1;
    g_rmem_supported = 1;
    g_mem_fd = open("/dev/zero", O_RDWR);
    g_is_rmem = 1;
    g_rmem_virt_base = arena;
    g_rmem_base_phys = 0x1000000;
    g_rmem_size = sizeof(arena);

    low = mmap((void *)0x800000, 4096, PROT_READ | PROT_WRITE,
               MAP_PRIVATE | MAP_ANONYMOUS | MAP_FIXED_NOREPLACE, -1, 0);
    if (low != (void *)0x800000) {
        printf("alloc_form_test: SKIP (no low mapping)\n");
        return 0;
    }
    assert(IMP_Alloc(low, 65536, NULL) == 0);
    assert(low->phys_addr >= 0x1000000 && low->size >= 65536);
    used = g_rmem_arena.used;
    assert(used < 256 * 1024);
    assert(IMP_Free(low->phys_addr) == 0);
    memset(low, 0, sizeof(*low));
    assert(IMP_PoolAlloc(3, low, 65536, NULL) == 0 && low->phys_addr != 0);
    assert(IMP_Free(low->phys_addr) == 0 && g_rmem_arena.used == 0);

    /* legacy form: a size, whatever the other registers hold */
    munmap(low, 4096);
    r = IMP_Alloc((void *)(uintptr_t)65536, 4096, NULL);
    assert(r != 0 && r != (uintptr_t)-1 && g_rmem_arena.used >= 65536);

    /* full registry on the kernel allocator */
    g_is_rmem = 0;
    for (i = 0; i < MAX_DMA_BUFFERS; i++)
        g_buffer_registry[i] = &other;
    assert(DMA_AllocDescriptor(&d, 8192, "full") != 0);
    assert(kernel_blocks == 0);

    printf("alloc_form_test: PASS\n");
    return 0;
}
