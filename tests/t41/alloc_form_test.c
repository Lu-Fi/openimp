/* T40/T41 IMP_Alloc / IMP_PoolAlloc argument form (host, #2324): a
 * descriptor that lives below 96 MB (static/heap data of a non-PIE program,
 * here a fixed low mmap) takes the vendor (info, size, owner) path; only a
 * first argument that is not writable memory is the legacy size form
 * (raptor-hal IMP_Alloc(size) / IMP_PoolAlloc(pool, size)). */
#include <assert.h>
#include <stdio.h>
#include <string.h>
#include <sys/mman.h>
#include <syslog.h>
static void quiet_syslog(int p, const char *f, ...) { (void)p; (void)f; }
#define syslog quiet_syslog
#include "../../src/t40/openimp_p2_dma.c"
#undef syslog

#define RMEM_SIZE (24U * 1024U * 1024U)
#define RMEM_BASE 0x02800000U
#define LOW_ADDR ((void *)0x01000000UL)  /* 16 MB, inside the old "size" window */
static unsigned char arena[16] __attribute__((aligned(4096)));

int main(void)
{
    IMPDMABufferInfo *low;
    uintptr_t r;
    uint32_t used0;

    p2_dma.mapping = arena;     /* never dereferenced by the ledger */
    p2_dma.base = RMEM_BASE;
    p2_dma.size = RMEM_SIZE;
    p2_dma.floor = p2_dma.next = 0;

    low = mmap(LOW_ADDR, 4096, PROT_READ | PROT_WRITE,
               MAP_PRIVATE | MAP_ANONYMOUS | MAP_FIXED_NOREPLACE, -1, 0);
    if (low == MAP_FAILED || (void *)low != LOW_ADDR) {
        printf("alloc_form_test: SKIP (no low mapping)\n");
        return 0;
    }
    memset(low, 0, sizeof(*low));
    used0 = p2_dma_used_bytes();

    /* vendor form with a low descriptor: status 0, descriptor filled, 64 KiB used */
    r = IMP_Alloc(low, 65536, "osd");
    assert(r == 0);
    assert(low->phys_addr >= RMEM_BASE && low->size >= 65536);
    assert(p2_dma_used_bytes() - used0 < (1U << 20));
    assert(!IMP_Free(low->phys_addr));

    /* the same for the pool call (unknown pool id keeps the arena) */
    memset(low, 0, sizeof(*low));
    assert(IMP_PoolAlloc(7, low, 65536, "pool") == 0 && low->pool_id == 7);
    assert(p2_dma_used_bytes() - used0 < (1U << 20));
    assert(!IMP_Free(low->phys_addr));
    assert(p2_dma_used_bytes() == used0);

    /* vendor: NULL info is an error */
    assert(IMP_Alloc(NULL, 4096, "x") == (uintptr_t)-1);

    /* legacy size form: unmapped first argument -> virtual address */
    munmap(low, 4096);
    r = IMP_Alloc((void *)(uintptr_t)65536, 0x7777, (char *)0x1234);
    assert(r != 0 && r != (uintptr_t)-1);
    r = IMP_PoolAlloc(7, (void *)(uintptr_t)65536, 0x7777, (char *)0x1234);
    assert(r != 0 && r != (uintptr_t)-1);
    printf("alloc_form_test: OK\n");
    return 0;
}
