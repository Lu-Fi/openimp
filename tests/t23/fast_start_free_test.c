/* #2548: T23 fast_start=1, a first client that does not take the primed buffers.  Real src/dma_alloc.c arena on a private
 * buffer; the module parameters are files.  The refused range stays reserved until fs_chn0_paddr reads 0 behind a
 * channel 0 frame, then the next pool gets it; a driver that never clears the value keeps it reserved.
 * Second part: the hook in kernel_interface.c runs for channel 0 frames only (text check in the Makefile rule). */
#define _GNU_SOURCE
#include <assert.h>
#include <fcntl.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <sys/wait.h>

static char dir[] = "/tmp/fsfreeXXXXXX";
static int reads;
static int fs_open(const char *path, int flags, ...)
{
    static const char sys[] = "/sys/module/tx_isp_t23/parameters/";
    char p[128];

    if (strncmp(path, sys, sizeof(sys) - 1) != 0)
        return open(path, flags, 0600);
    reads++;
    snprintf(p, sizeof(p), "%s/%s", dir, path + sizeof(sys) - 1);
    return open(p, flags);
}
#define open fs_open
#include "../../src/dma_alloc.c"
#undef open

#define BASE  0x1000000u
#define NCU   (64u << 10)
#define FRAME (640u * 368u * 3u / 2u)
#define PRIME (BASE + NCU)
#define CK(c) do { if (!(c)) { printf("case %d line %d: %s\n", cs, __LINE__, #c); exit(1); } } while (0)
static unsigned char arena[2u << 20] __attribute__((aligned(4096)));
static int cs;

static void par(const char *name, const char *text)
{
    char p[128];
    FILE *f;

    snprintf(p, sizeof(p), "%s/%s", dir, name);
    if (!text) {
        unlink(p);
        return;
    }
    f = fopen(p, "w");
    assert(f && fputs(text, f) >= 0 && fclose(f) == 0);
}
static void parn(const char *name, uint32_t v)
{
    char b[16];

    snprintf(b, sizeof(b), "%u\n", v);
    par(name, b);
}

static void run(void)
{
    IMPDMABufferInfo ncu, pool, x;
    size_t used;
    int n;

    g_dma_initialized = g_rmem_supported = g_is_rmem = 1;
    g_mem_fd = open("/dev/null", O_RDWR);
    g_rmem_virt_base = arena;
    g_rmem_base_phys = BASE;
    g_rmem_size = sizeof(arena);
    parn("fs_chn0_paddr", PRIME);
    parn("init_vw", 640);
    parn("init_vh", 360);
    parn("nrvbs", 2);
    CK(!DMA_AllocDescriptor(&ncu, 4096, "first"));
    CK(ncu.phys_addr == PRIME + ((2 * FRAME + 4095) & ~4095u) || ncu.phys_addr >= PRIME + 2 * FRAME);
    used = g_rmem_arena.used;
    if (cs == 5) {                  /* the prime fits: the pool is the client's, nothing to free */
        CK(!DMA_FastStartTakePool0(FRAME, 2, &pool) && pool.phys_addr == PRIME);
        parn("fs_chn0_paddr", 0);
        DMA_FastStartFrame0();
        CK(g_rmem_arena.used == used);
        return;
    }
    n = reads;
    DMA_FastStartFrame0();          /* nothing refused yet: not even a look */
    CK(reads == n);
    CK(DMA_FastStartTakePool0(FRAME / 2, 2, &pool) < 0);
    CK(g_rmem_arena.used == used);
    switch (cs) {
    case 0:                         /* the driver has cleared the value in front of the first frame */
        parn("fs_chn0_paddr", 0);
        CK(g_rmem_arena.used == used);
        DMA_FastStartFrame0();
        CK(g_rmem_arena.used < used && used - g_rmem_arena.used >= 2 * FRAME);
        CK(!DMA_AllocDescriptor(&x, 2 * FRAME, "next") && x.phys_addr == PRIME);
        used = g_rmem_arena.used;
        for (n = 0; n < 5; n++)
            DMA_FastStartFrame0();
        CK(DMA_FastStartTakePool0(FRAME, 2, &pool) < 0);    /* the freed range is not handed out as the prime */
        DMA_FastStartFrame0();
        CK(g_rmem_arena.used == used);
        break;
    case 1:                         /* older driver: value stays, range stays, one look only */
        n = reads;
        for (cs = 1; cs < 101; cs++)
            DMA_FastStartFrame0();
        cs = 1;
        CK(g_rmem_arena.used == used && reads == n + 1);
        CK(!DMA_AllocDescriptor(&x, 2 * FRAME, "next") && x.phys_addr >= PRIME + 2 * FRAME);
        CK(!DMA_FreePhys(x.phys_addr));
        /* the next pool (session closed in between: the value is 0) looks again */
        CK(DMA_FastStartTakePool0(FRAME, 3, &pool) < 0);
        parn("fs_chn0_paddr", 0);
        DMA_FastStartFrame0();
        CK(g_rmem_arena.used < used);
        break;
    case 2:                         /* no value to read: no proof */
        par("fs_chn0_paddr", NULL);
        DMA_FastStartFrame0();
        CK(g_rmem_arena.used == used);
        break;
    case 3:
        par("fs_chn0_paddr", "\n");
        DMA_FastStartFrame0();
        CK(g_rmem_arena.used == used);
        break;
    case 4:                         /* refused, then a pool that fits before any frame: taken, not freed under it */
        CK(!DMA_FastStartTakePool0(FRAME, 2, &pool) && pool.phys_addr == PRIME);
        parn("fs_chn0_paddr", 0);
        DMA_FastStartFrame0();
        CK(g_rmem_arena.used == used);
        break;
    }
}

int main(void)
{
    int bad = 0, st;

    assert(mkdtemp(dir));
    for (cs = 0; cs < 6; cs++) {
        fflush(stdout);
        if (fork() == 0) {
            run();
            fflush(stdout);
            _exit(0);
        }
        wait(&st);
        bad |= st;
    }
    par("fs_chn0_paddr", NULL); par("init_vw", NULL); par("init_vh", NULL); par("nrvbs", NULL);
    rmdir(dir);
    if (bad)
        return 1;
    puts("fast_start_free_test: ok (6 cases)");
    return 0;
}
