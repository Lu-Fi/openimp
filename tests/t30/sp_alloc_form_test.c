/* #2321 (S-07): IMP_Sp_Alloc has the vendor form (descriptor, physical
 * address of a live buffer) on every SoC that builds src/dma_alloc.c, not
 * only on T10/T20/T21: one more reference, descriptor filled, 0; -1 for an
 * unknown address or NULL/0.  Called through the vendor prototype. */
#define _GNU_SOURCE
#include <assert.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "../../src/dma_alloc.c"
#include "../../src/core/imp_log_emit.c"

static unsigned char arena[1024 * 1024] __attribute__((aligned(4096)));

typedef int (*vendor_sp_alloc_fn)(IMPDMABufferInfo *info, uintptr_t phys);

int main(void)
{
    vendor_sp_alloc_fn sp = (vendor_sp_alloc_fn)(void (*)(void))IMP_Sp_Alloc;
    IMPDMABufferInfo a, d;
    size_t used;

    g_dma_initialized = 1;
    g_rmem_supported = 1;
    g_mem_fd = open("/dev/null", O_RDWR);
    g_is_rmem = 1;
    g_rmem_virt_base = arena;
    g_rmem_base_phys = 0x1000000;
    g_rmem_size = sizeof(arena);

    assert(!DMA_AllocDescriptor(&a, 64 * 1024, "sp-form"));
    used = g_rmem_arena.used;
    memset(&d, 0, sizeof(d));
    assert(sp(&d, a.phys_addr) == 0);             /* second reference */
    assert(g_rmem_arena.used == used);            /* no new allocation */
    assert(d.phys_addr == a.phys_addr && d.size == a.size && d.virt_addr == a.virt_addr);
    assert(sp(NULL, a.phys_addr) == -1);
    assert(sp(&d, 0) == -1);
    assert(sp(&d, a.phys_addr + 0x100000) == -1); /* not a live buffer */

    assert(IMP_Free(a.phys_addr) == 0);           /* first free keeps it */
    assert(sp(&d, a.phys_addr) == 0);             /* still live: count 2 */
    assert(IMP_Free(a.phys_addr) == 0);
    assert(IMP_Free(a.phys_addr) == 0);           /* last reference */
    assert(sp(&d, a.phys_addr) == -1);            /* released */
    assert(g_rmem_arena.used < used);

    printf("sp_alloc_form_test: PASS\n");
    return 0;
}
