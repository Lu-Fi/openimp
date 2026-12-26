/* #2458: the allocator lock of src/t40/openimp_p2_dma.c is not held across the
 * cache ioctl and nobody sleeps for it.  Built for T40 and T41.
 *   1. a flush stands inside the ioctl: a second flush, IMP_Alloc, IMP_Free and
 *      the pool lookup finish without waiting (event based, no times)
 *   2. threads allocate, flush, translate and free: no overlap, no ioctl under
 *      the lock, nothing left at the end
 *   3. a fixed alloc / free sequence gives the addresses of the code before
 *   4. IMP_Free writes back and invalidates a buffer (arena and pool) while the
 *      buffer is still taken, without the lock (#2477)
 * "--bench" prints lock hold and wait times (P2_SRC selects another source). */
#include <errno.h>
#include <pthread.h>
#include <stdarg.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <time.h>
#include <unistd.h>

static int fake_ioctl(int fd, unsigned long req, ...);
static int hook_lock(pthread_mutex_t *m);
static int hook_unlock(pthread_mutex_t *m);
static int hook_usleep(unsigned int us);
static int hook_tas(volatile int *p);
static void hook_release(volatile int *p);
#define ioctl fake_ioctl
#define usleep hook_usleep
#define pthread_mutex_lock hook_lock
#define pthread_mutex_unlock hook_unlock
#define __sync_lock_test_and_set(p, v) hook_tas(p)
#define __sync_lock_release(p) hook_release(p)
#ifndef P2_SRC
#define P2_SRC "../../src/t40/openimp_p2_dma.c"
#endif
#include P2_SRC
#undef ioctl
#undef usleep
#undef pthread_mutex_lock
#undef pthread_mutex_unlock
#undef __sync_lock_test_and_set
#undef __sync_lock_release

#define RMEM_SIZE (16U * 1024U * 1024U)
#define RMEM_BASE 0x02800000U
#define PAGES (RMEM_SIZE / 4096U)
static unsigned char arena[RMEM_SIZE] __attribute__((aligned(4096))); /* bss, untouched */

static pthread_mutex_t gate = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t gate_cond = PTHREAD_COND_INITIALIZER;
static int parked, let_go;                      /* under gate */
static __thread int park_me, held;
static int no_wait;                             /* a wait for the lock is a failure */
static int bench;
static unsigned int ioctls;
static void (*in_ioctl)(uint32_t off, uint32_t len, uint32_t dir);

static uint64_t t_hold_max, t_hold_sum, t_holds;        /* bench, updated under the lock */
static __thread uint64_t t_got;

static uint64_t now_ns(void)
{
    struct timespec ts;

    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (uint64_t)ts.tv_sec * 1000000000ULL + (uint64_t)ts.tv_nsec;
}

static void fail(const char *what)
{
    fprintf(stderr, "FAIL: %s\n", what);
    exit(1);
}

static void got(void)
{
    held = 1;
    if (bench)
        t_got = now_ns();
}

static void dropping(void)
{
    held = 0;
    if (bench) {
        uint64_t d = now_ns() - t_got;

        t_hold_sum += d;
        t_holds++;
        if (d > t_hold_max)
            t_hold_max = d;
    }
}

static int hook_lock(pthread_mutex_t *m)
{
    int r;

    if (__atomic_load_n(&no_wait, __ATOMIC_ACQUIRE)) {
        r = pthread_mutex_trylock(m);
        if (r)
            fail("a call waits for the allocator lock while another thread is in the cache ioctl");
    } else {
        r = pthread_mutex_lock(m);
    }
    got();
    return r;
}

static int hook_unlock(pthread_mutex_t *m)
{
    dropping();
    return pthread_mutex_unlock(m);
}

static int hook_tas(volatile int *p)
{
    int old = __atomic_exchange_n(p, 1, __ATOMIC_ACQUIRE);

    if (!old)
        got();
    return old;
}

static void hook_release(volatile int *p)
{
    dropping();
    __atomic_store_n(p, 0, __ATOMIC_RELEASE);
}

static int hook_usleep(unsigned int us)
{
    if (!bench)
        fail("the allocator lock waits in usleep()");
    return usleep(us);
}

static int fake_ioctl(int fd, unsigned long req, ...)
{
    struct p2_flush_info info;
    uintptr_t lo;
    va_list ap;

    va_start(ap, req);
    info = *va_arg(ap, struct p2_flush_info *);
    va_end(ap);
    if (fd != 3 || req != P2_RMEM_FLUSH_IOCTL)
        fail("wrong ioctl");
#if defined(PLATFORM_T41)
    lo = RMEM_BASE;
    if (info.address < lo || info.address - lo + info.length > RMEM_SIZE)
        fail("sync outside the arena");
#else
    lo = (uint32_t)(uintptr_t)arena;
    if (info.address < lo || info.address - lo + info.length > RMEM_SIZE)
        fail("sync outside the arena");
#endif
    if (bench) {                                /* the driver works on the CPU */
        uint64_t end = now_ns() + 300000U;

        while (now_ns() < end)
            ;
        return 0;
    }
    if (in_ioctl) {
        if (held)
            fail("the cache ioctl of IMP_Free runs under the allocator lock");
        in_ioctl(info.address - (uint32_t)lo, info.length, info.direction);
        return 0;
    }
    if (park_me) {
        pthread_mutex_lock(&gate);
        parked = 1;
        pthread_cond_broadcast(&gate_cond);
        while (!let_go)
            pthread_cond_wait(&gate_cond, &gate);
        pthread_mutex_unlock(&gate);
    } else if (held) {
        fail("the cache ioctl runs under the allocator lock");
    }
    __atomic_add_fetch(&ioctls, 1, __ATOMIC_RELAXED);
    return 0;
}

static void *parked_flush(void *arg)
{
    park_me = 1;
    if (DMA_RmemFlushCache(arg, 4096, 1) != 0)
        fail("flush");
    return NULL;
}

static void test_parked(void)
{
    IMPDMABufferInfo a, b, c;
    pthread_t t;

    if (DMA_AllocDescriptor(&a, 4096, "a") || DMA_AllocDescriptor(&b, 4096, "b"))
        fail("alloc");
    pthread_create(&t, NULL, parked_flush, arena + (a.phys_addr - RMEM_BASE));
    pthread_mutex_lock(&gate);
    while (!parked)
        pthread_cond_wait(&gate_cond, &gate);
    pthread_mutex_unlock(&gate);
    __atomic_store_n(&no_wait, 1, __ATOMIC_RELEASE);
    if (DMA_RmemFlushCache(arena + (b.phys_addr - RMEM_BASE), 4096, 1) != 0)
        fail("second flush");
    if (DMA_AllocDescriptor(&c, 8192, "c") || IMP_Free(c.phys_addr) || IMP_MemPool_GetById(0))
        fail("allocator next to a flush");
    /* the owner may even give the buffer back: the mapping under the ioctl stays */
    if (IMP_Free(a.phys_addr) || IMP_Phys_to_Virt(a.phys_addr) != arena + (a.phys_addr - RMEM_BASE))
        fail("free next to a flush");
    __atomic_store_n(&no_wait, 0, __ATOMIC_RELEASE);
    pthread_mutex_lock(&gate);
    let_go = 1;
    pthread_cond_broadcast(&gate_cond);
    pthread_mutex_unlock(&gate);
    pthread_join(t, NULL);
    if (IMP_Free(b.phys_addr))
        fail("free");
}

static int owner[PAGES];                        /* page -> thread */

static void *stress(void *arg)
{
    int me = (int)(intptr_t)arg, i;
    unsigned int seed = 77U + (unsigned int)me, p, n;

    for (i = 0; i < 4000; ++i) {
        IMPDMABufferInfo b;
        unsigned char *v;
        uint32_t first;

        n = 1U + (unsigned int)rand_r(&seed) % 40U;
        if (DMA_AllocDescriptor(&b, (int)(n * 4096U), i & 1 ? "capture" : "enc"))
            fail("stress alloc");
        first = (b.phys_addr - RMEM_BASE) / 4096U;
        for (p = first; p < first + n; ++p) {
            int none = 0;

            if (!__atomic_compare_exchange_n(&owner[p], &none, me, 0, __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE))
                fail("two live buffers overlap");
        }
        v = IMP_Phys_to_Virt(b.phys_addr);
        if (v != arena + (b.phys_addr - RMEM_BASE) || DMA_RmemFlushCache(v, n * 4096U, i % 3))
            fail("stress flush");
        for (p = first; p < first + n; ++p)
            __atomic_store_n(&owner[p], 0, __ATOMIC_RELEASE);
        if (IMP_Free(b.phys_addr))
            fail("stress free");
    }
    return NULL;
}

static void test_stress(void)
{
    pthread_t t[6];
    uint32_t used = 1;
    int i;

    ioctls = 0;
    for (i = 0; i < 6; ++i)
        pthread_create(&t[i], NULL, stress, (void *)(intptr_t)(i + 1));
    for (i = 0; i < 6; ++i)
        pthread_join(t[i], NULL);
    if (ioctls != 2U * 6U * 4000U ||        /* one flush, one free each */
        OpenIMP_P2_DMAState(NULL, &used) || used)
        fail("stress result");
}

static void test_sequence(void)
{
    /* FNV over the addresses, taken from the code before #2458 (2cd18b6fc) */
#if defined(PLATFORM_T41)
    const uint32_t want = 0xbe864d7dU;
#else
    const uint32_t want = 0xd8a908b5U;
#endif
    IMPDMABufferInfo live[60];
    uint32_t hash = 2166136261U;
    unsigned int seed = 2458, i;

    memset(live, 0, sizeof(live));
    for (i = 0; i < 5000; ++i) {
        IMPDMABufferInfo *b = &live[rand_r(&seed) % 60U];
        int size = 1 + rand_r(&seed) % 700000, r;

        if (b->phys_addr) {
            r = IMP_Free(b->phys_addr);
            memset(b, 0, sizeof(*b));
        } else {
            r = DMA_AllocDescriptor(b, size, i % 3 ? "enc" : "capture0");
            if (r)
                memset(b, 0, sizeof(*b));
        }
        hash = (hash ^ (uint32_t)r) * 16777619U;
        hash = (hash ^ b->phys_addr) * 16777619U;
    }
    for (i = 0; i < 60; ++i)
        if (live[i].phys_addr && IMP_Free(live[i].phys_addr))
            fail("sequence free");
    if (hash != want) {
        fprintf(stderr, "FAIL: allocation results changed: 0x%08x, expected 0x%08x\n", hash, want);
        exit(1);
    }
}

static IMPDMABufferInfo freed;
static int freed_pool;
static unsigned int freed_syncs;

/* What another thread sees while IMP_Free is in the ioctl for "freed". */
static void check_free_sync(uint32_t off, uint32_t len, uint32_t dir)
{
    void (*self)(uint32_t, uint32_t, uint32_t) = in_ioctl;
    IMPDMABufferInfo b;
    int r;

    if (dir != 0)
        fail("IMP_Free: not write-back + invalidate");
    if (off != freed.phys_addr - RMEM_BASE || len != align_page(freed.size))
        fail("IMP_Free: the sync does not cover the buffer");
    freed_syncs++;
    in_ioctl = NULL;
    if (IMP_Free(freed.phys_addr) != -1)
        fail("a second free of a buffer in the ioctl succeeds");
    if (freed_pool >= 0 && OpenIMP_P2_PoolRelease(freed_pool) != -1)
        fail("the pool goes while a buffer of it is in the ioctl");
    r = freed_pool < 0 ? DMA_AllocDescriptor(&b, (int)freed.size, "enc")
                       : DMA_PoolAllocDescriptor(freed_pool, &b, (int)freed.size, "enc");
    if (!r) {
        if (b.phys_addr == freed.phys_addr)
            fail("the buffer has a new owner before the sync is done");
        if (IMP_Free(b.phys_addr))
            fail("free of the other buffer");
    }
    in_ioctl = self;
}

static void test_free_sync(void)
{
    IMPDMABufferInfo b;
    uint32_t used = 1;
    int by_virt;

    for (by_virt = 0; by_virt < 2; ++by_virt) {
        freed_pool = -1;
        freed_syncs = 0;
        if (DMA_AllocDescriptor(&freed, 5000, "enc"))
            fail("alloc");
        in_ioctl = check_free_sync;
        if (IMP_Free(by_virt ? (uintptr_t)(arena + (freed.phys_addr - RMEM_BASE)) : freed.phys_addr))
            fail("free");
        in_ioctl = NULL;
        if (freed_syncs != 1)
            fail("IMP_Free hands an arena buffer back without a cache sync");
        if (DMA_AllocDescriptor(&b, 5000, "enc") || b.phys_addr != freed.phys_addr || IMP_Free(b.phys_addr))
            fail("the buffer is not free after IMP_Free");
    }
    freed_pool = 3;
    freed_syncs = 0;
    if (IMP_MemPool_InitPool(3, 65536, "p") || DMA_PoolAllocDescriptor(3, &freed, 5000, "enc"))
        fail("pool alloc");
    in_ioctl = check_free_sync;
    if (IMP_Free(freed.phys_addr))
        fail("pool free");
    in_ioctl = NULL;
    if (freed_syncs != 1)
        fail("IMP_Free hands a pool buffer back without a cache sync");
    if (IMP_Free(freed.phys_addr) != -1)
        fail("a pool address without a buffer is freed");
    if (DMA_PoolAllocDescriptor(3, &b, 5000, "enc") || b.phys_addr != freed.phys_addr || IMP_Free(b.phys_addr) ||
        OpenIMP_P2_PoolRelease(3) || OpenIMP_P2_DMAState(NULL, &used) || used)
        fail("pool after the free");
}

static uint64_t wait_max[4], wait_sum[4];

static void *bench_flush(void *arg)
{
    int me = (int)(intptr_t)arg, i;

    for (i = 0; i < 300; ++i) {
        uint64_t t0 = now_ns(), d;

        if (me)
            (void)DMA_RmemFlushCache(arena + me * 65536, 65536, 1);
        else {
            IMPDMABufferInfo b;

            if (DMA_AllocDescriptor(&b, 65536, "bench") || IMP_Free(b.phys_addr))
                fail("bench alloc");
        }
        d = now_ns() - t0;
        wait_sum[me] += d;
        if (d > wait_max[me])
            wait_max[me] = d;
        usleep(500);
    }
    return NULL;
}

static void run_bench(void)
{
    pthread_t t[4];
    int i;

    bench = 1;
    for (i = 0; i < 4; ++i)
        pthread_create(&t[i], NULL, bench_flush, (void *)(intptr_t)i);
    for (i = 0; i < 4; ++i)
        pthread_join(t[i], NULL);
    printf("lock held: mean %.1f us, max %.1f us (%u times)\n", t_hold_sum / 1e3 / (double)t_holds,
           t_hold_max / 1e3, (unsigned int)t_holds);
    printf("alloc + free: mean %.1f us, max %.1f us\n", wait_sum[0] / 300e3, wait_max[0] / 1e3);
    printf("flush with a 300 us ioctl: mean %.1f us, max %.1f us\n",
           (wait_sum[1] + wait_sum[2] + wait_sum[3]) / 900e3,
           (wait_max[1] > wait_max[2] ? wait_max[1] : wait_max[2]) / 1e3);
}

int main(int argc, char **argv)
{
    alarm(600);                                 /* a hang, not a time limit of the test */
    p2_dma.base = RMEM_BASE;
    p2_dma.size = RMEM_SIZE;
    p2_dma.fd = 3;
    p2_dma.mapping = arena;
    if (argc > 1 && !strcmp(argv[1], "--bench")) {
        run_bench();
        return 0;
    }
    test_sequence();
    test_parked();
    test_free_sync();
    test_stress();
    printf("rmem-lock: OK\n");
    return 0;
}
