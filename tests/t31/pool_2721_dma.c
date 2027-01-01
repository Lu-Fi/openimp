/* #2721: the real rmem allocator (src/dma_alloc.c) on a host arena, and the device calls of pool_2721_test.c */
#define _GNU_SOURCE
#include <stdarg.h>
#include <sys/ioctl.h>
static int fake_ioctl(int fd, unsigned long req, ...) { (void)fd; (void)req; return 0; }
#define ioctl fake_ioctl
#include "../../src/dma_alloc.c"
#undef ioctl

static unsigned char test_arena[96u << 20] __attribute__((aligned(4096)));      /* -no-pie: below 4 GB */

void test_arena_init(void)
{
    g_dma_initialized = 1;
    g_rmem_supported = 1;
    g_mem_fd = open("/dev/null", O_RDWR);
    g_is_rmem = 1;
    g_rmem_virt_base = test_arena;
    g_rmem_base_phys = 0x2000000;
    g_rmem_size = sizeof(test_arena);
}

/* bytes taken from the arena / from a pool */
size_t test_arena_used(void) { return g_rmem_arena.used; }
size_t test_pool_used(int id) { return g_mem_pools[id].in_use ? g_mem_pools[id].arena->used : 0; }
int test_in_pool(int id, uint32_t phys)
{
    return phys >= g_mem_pools[id].phys_base && phys < g_mem_pools[id].phys_base + g_mem_pools[id].size;
}
/* the devices of the encoder (-Wl,--wrap) */
int __real_open(const char *path, int flags, ...);
int __wrap_open(const char *path, int flags, ...);
int __wrap_open(const char *path, int flags, ...) { (void)flags; return __real_open(path[1] == 'd' ? "/dev/null" : path, O_RDWR); }
int __wrap_ioctl(int fd, unsigned long req, ...);
int __wrap_ioctl(int fd, unsigned long req, ...) { (void)fd; (void)req; return 0; }
