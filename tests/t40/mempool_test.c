/* IMP_System_MemPoolRequest (host): argument rules; the pool is really requested from the DMA layer (#2450). */
#include <assert.h>
#include <stdio.h>
#include "../../src/t40/openimp_p3_compat.c"
static int inits, last_id, taken[32];
static uint32_t last_size;
int IMP_MemPool_InitPool(int id, uint32_t size, const char *name)
{
    (void)name;
    if (taken[id])
        return -1;
    taken[id] = 1;
    last_id = id;
    last_size = size;
    inits++;
    return 0;
}
int OpenIMP_P2_PoolRelease(int id) { if (!taken[id]) return -1; taken[id] = 0; return 0; }
static int released = -1;
void OpenIMP_P1_PoolReleased(int id) { released = id; }
static int enc_released = -1;
void OpenIMP_P2_EncPoolReleased(int id) { enc_released = id; }

int main(void)
{
    assert(IMP_System_MemPoolRequest(-1, 4096, "x") == -1);
    assert(IMP_System_MemPoolRequest(32, 4096, "x") == -1);
    assert(IMP_System_MemPoolRequest(5, 0, "x") == -1);
    assert(IMP_System_MemPoolRequest(5, 8 << 20, "encpool") == 0);
    assert(inits == 1 && last_id == 5 && last_size == 8 << 20);
    assert(IMP_System_MemPoolRequest(5, 8 << 20, "again") == -1);
    assert(IMP_System_MemPoolRequest(6, 4096, NULL) == 0);
    assert(IMP_System_MemPoolFree(5) == 0 && released == 5 && enc_released == 5);
    assert(IMP_System_MemPoolFree(5) == -1);
    puts("mempool_test OK");
    return 0;
}
