/* #2323 (S-09): the registry lookups must not hand out the heap record after
 * g_registry_mutex is dropped.  A hook on pthread_mutex_unlock frees the
 * buffer right after the lookup releases the lock (the window a concurrent
 * IMP_Free hits).  free() is wrapped: freed records are poisoned and kept
 * (no real free, so no undefined behaviour in the test), so a caller that
 * still reads the record gets 0xa5 bytes and the asserts fail. */
#define _GNU_SOURCE
#include <assert.h>
#include <fcntl.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <malloc.h>

static int test_unlock(pthread_mutex_t *m);
static void test_free(void *p);
#define pthread_mutex_unlock test_unlock
#define free test_free
#include "../../src/dma_alloc.c"
#undef free
#undef pthread_mutex_unlock
#include "../../src/core/imp_log_emit.c"

static void *quarantine[64];
static int nquarantine;

static void test_free(void *p)
{
    if (p == NULL)
        return;
    memset(p, 0xa5, malloc_usable_size(p));
    if (nquarantine < (int)(sizeof(quarantine) / sizeof(quarantine[0])))
        quarantine[nquarantine++] = p;
    else
        free(p);
}

static uintptr_t free_after_unlock;   /* armed: free this address once */
static int unlock_seen;

static int test_unlock(pthread_mutex_t *m)
{
    int ret = pthread_mutex_unlock(m);

    if (free_after_unlock != 0 && m == &g_registry_mutex && --unlock_seen <= 0) {
        uintptr_t addr = free_after_unlock;

        free_after_unlock = 0;
        assert(IMP_Free(addr) == 0);
    }
    return ret;
}

static unsigned char arena[1024 * 1024] __attribute__((aligned(4096)));

/* Arm the hook so it frees `addr` on the n-th registry unlock from now. */
static void arm(uintptr_t addr, int nth)
{
    unlock_seen = nth;
    free_after_unlock = addr;
}

int main(void)
{
    IMPDMABufferInfo a, info;
    uint32_t phys;
    void *virt;

    g_dma_initialized = 1;
    g_rmem_supported = 1;
    g_mem_fd = open("/dev/null", O_RDWR);
    g_is_rmem = 1;
    g_rmem_virt_base = arena;
    g_rmem_base_phys = 0x1000000;
    g_rmem_size = sizeof(arena);

    /* DMA_PhysToVirt: the first unlock is the lookup's own. */
    assert(!DMA_AllocDescriptor(&a, 64 * 1024, "uaf-p2v"));
    arm(a.phys_addr, 1);
    virt = DMA_PhysToVirt(a.phys_addr + 16);
    assert(free_after_unlock == 0);            /* the hook fired */
    assert(virt == arena + (a.phys_addr - 0x1000000) + 16);

    /* DMA_VirtToPhys */
    assert(!DMA_AllocDescriptor(&a, 64 * 1024, "uaf-v2p"));
    arm(a.phys_addr, 1);
    phys = DMA_VirtToPhys(arena + (a.phys_addr - 0x1000000) + 32);
    assert(free_after_unlock == 0);
    assert(phys == a.phys_addr + 32);

    /* IMP_Get_Info */
    assert(!DMA_AllocDescriptor(&a, 64 * 1024, "uaf-info"));
    arm(a.phys_addr, 1);
    memset(&info, 0, sizeof(info));
    assert(IMP_Get_Info(&info, a.phys_addr) == 0);
    assert(free_after_unlock == 0);
    assert(info.phys_addr == a.phys_addr && info.size == a.size);
    assert(!strcmp(info.tag, "uaf-info") || !strcmp(info.name, "uaf-info"));

    assert(nquarantine >= 3);                  /* the records were freed */
    while (nquarantine > 0)
        free(quarantine[--nquarantine]);
    printf("dma_lookup_uaf_test: PASS\n");
    return 0;
}
