/*
 * #2290 (E1a-35): GET_DMA_MMAP buffers are freed by the AVPU driver only in
 * release() of /dev/avpu, i.e. when the last pool user closes it. A
 * channel restart while another user keeps the pool open must reuse the
 * old (unmapped) buffers instead of allocating new kernel buffers each
 * time; after the pool really closed the old ids must never be mapped.
 *
 * Builds the real src/t40/codec-t40.c + src/device_pool.c for the host
 * (T31, T40, T41) with a fake GET_DMA_MMAP / mmap / munmap that model the
 * driver: buffers by id; the vendor driver never frees one. With the
 * argument "free" the driver has FREE_DMA_MMAP: every unmapped buffer goes
 * back at once, also the id 0 one that some kernels cannot map.
 *
 * #2515: a coherent buffer works in place of an rmem one: the rmem driver
 * refuses to sync it, so the codec must not ask it (T41 refused every picture
 * with ITM or EP3 there), and the stream address is its own mapping, not the
 * FrameSource alias of rmem (T41 crashed).
 */
#include <errno.h>
#include <fcntl.h>
#include <stdarg.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/mman.h>
#include <unistd.h>

static int fake_ioctl(int fd, unsigned long req, ...);
static void *fake_mmap(void *a, size_t l, int p, int f, int fd, off_t off);
static int fake_munmap(void *a, size_t l);
#define ioctl fake_ioctl
#define mmap fake_mmap
#define munmap fake_munmap
#include "t40/codec-t40.c"
#undef ioctl
#undef mmap
#undef munmap

int openimp_log_level = 0;
void imp_log_emit(int prio, const char *tag, const char *fmt, ...)
{
    (void)prio; (void)tag; (void)fmt;
}

static int rmem_syncs;
int DMA_RmemFlushCache(void *address, uint32_t length, int direction)
{
    (void)address; (void)length; (void)direction;
    rmem_syncs++;
    return -1;      /* as the drivers for an address outside rmem */
}

#define MAXB 256
static size_t kbuf_size[MAXB];     /* kernel buffers of the open file */
static int kbuf_n, kernel_allocs, live_maps, fail_next_mmap;
static int has_free, reject_off0, free_calls, live_bufs;
static void *kbuf_map[MAXB];

static int fake_ioctl(int fd, unsigned long req, ...)
{
    va_list ap;
    struct avpu_dma_info *info;

    (void)fd;
    va_start(ap, req);
    info = va_arg(ap, struct avpu_dma_info *);
    va_end(ap);
    if (req == FREE_DMA_MMAP) {
        unsigned int id = info->fd >> 12;

        free_calls++;
        errno = EINVAL;
        if (!has_free || id >= (unsigned int)kbuf_n || !kbuf_size[id])
            return -1;
        errno = EBUSY;
        if (kbuf_map[id])
            return -1;
        kbuf_size[id] = 0;
        live_bufs--;
        return 0;
    }
    if (req != GET_DMA_MMAP || kbuf_n >= MAXB)
        return 0;
    live_bufs++;
    kbuf_size[kbuf_n] = info->size;
    info->phy_addr = 0x02000000u + (uint32_t)kbuf_n * 0x100000u;
    info->fd = (uint32_t)kbuf_n << 12;
    kbuf_n++;
    kernel_allocs++;
    return 0;
}

static void *fake_mmap(void *a, size_t l, int p, int f, int fd, off_t off)
{
    int id = (int)(off >> 12);

    (void)a; (void)p; (void)f; (void)fd;
    if (fail_next_mmap) {
        fail_next_mmap = 0;
        errno = ENOMEM;
        return MAP_FAILED;
    }
    if (id < 0 || id >= kbuf_n || l > kbuf_size[id] || (!id && reject_off0)) {
        errno = EINVAL;
        return MAP_FAILED;
    }
    live_maps++;
    return kbuf_map[id] = malloc(l);
}

static int fake_munmap(void *a, size_t l)
{
    (void)l;
    live_maps--;
    for (int i = 0; i < kbuf_n; i++)
        if (kbuf_map[i] == a)
            kbuf_map[i] = NULL;
    free(a);
    return 0;
}

static int fails;
#define CHECK(c) do { if (!(c)) { fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #c); fails++; } } while (0)

/* one channel session: stream x4, CL x2, intermediate, rec, ref */
static void session(int fd, size_t scale, AvpuDMABuf *b)
{
    static const size_t sz[9] = { 0x40000, 0x40000, 0x40000, 0x40000,
                                  0x2600, 0x2600, 0x30000, 0x80000, 0x80000 };
    int i;

    for (i = 0; i < 9; i++) {
        memset(&b[i], 0, sizeof(b[i]));
        CHECK(avpu_alloc_mmap(fd, sz[i] * scale, &b[i]) == 0);
    }
}

static void end_session(AvpuDMABuf *b)
{
    for (int i = 0; i < 9; i++)
        avpu_release_dma_buf(&b[i]);
}

static void use_cases(int fd)
{
    AvpuDMABuf b, rmem;
    int maps;

    memset(&b, 0, sizeof(b));
    CHECK(avpu_alloc_mmap(fd, 0x1000, &b) == 0);
    maps = live_maps;
    rmem_syncs = 0;
    CHECK(avpu_flush_dma_buf(fd, "itm", &b, 0x1000) == 0);
    CHECK(avpu_flush_cache(fd, (char *)b.map + 0xfff, 1, 0) == 0);
    CHECK(rmem_syncs == 0);
    /* an rmem buffer still goes to the driver, and its error comes back */
    memset(&rmem, 0, sizeof(rmem));
    rmem.map = &rmem;
    rmem.from_rmem = 1;
    CHECK(avpu_flush_dma_buf(fd, "itm", &rmem, 16) == -1);
    CHECK(avpu_flush_cache(fd, (char *)b.map + 0x1000, 1, 0) == -1);
    CHECK(rmem_syncs == 2);
    CHECK(avpu_remap_uncached(&b, 0x1000) == NULL && live_maps == maps);
#if defined(PLATFORM_T41)
    {
        static ALAvpuContext ctx;

        ctx.stream_public_alias_valid[0] = 1;
        ctx.stream_public_alias_delta[0] = 0x1000u;
        ctx.stream_bufs[0] = rmem;
        ctx.stream_bufs[0].phy_addr = 0x06000000u;
        CHECK(avpu_t41_public_address(&ctx, 0) == 0x06001000u);
        ctx.stream_bufs[0] = b;
        CHECK(avpu_t41_public_address(&ctx, 0) == (uint32_t)(uintptr_t)b.map);
    }
#endif
    avpu_release_dma_buf(&b);
    CHECK(g_avpu_coh_maps == NULL);
}

static int free_ioctl_cases(void)
{
    AvpuDMABuf b[9], x;
    int keeper = AL_DevicePool_Open("/dev/null");
    int fd = AL_DevicePool_Open("/dev/null");

    has_free = reject_off0 = 1;
    use_cases(fd);
    for (int cycle = 0; cycle < 20; cycle++) {
        session(fd, 1, b);
        CHECK(live_bufs == 9 && live_maps == 9);
        end_session(b);
        CHECK(live_bufs == 0 && live_maps == 0 && g_avpu_coh_free_n == 0);
    }
    /* mmap failure after GET_DMA_MMAP */
    fail_next_mmap = 1;
    CHECK(avpu_alloc_mmap(fd, 0x1000, &x) == -1);
    CHECK(live_bufs == 0);
    /* the pool was opened again: the old id is not freed in the new file */
    memset(&x, 0, sizeof(x));
    CHECK(avpu_alloc_mmap(fd, 0x1000, &x) == 0);
    AL_DevicePool_Close(fd);
    AL_DevicePool_Close(keeper);
    fd = AL_DevicePool_Open("/dev/null");
    free_calls = 0;
    avpu_release_dma_buf(&x);
    CHECK(free_calls == 0);
    AL_DevicePool_Close(fd);
    if (fails)
        return 1;
    printf("coherent-reuse free: OK (%d kernel buffers)\n", kernel_allocs);
    return 0;
}

int main(int argc, char **argv)
{
    AvpuDMABuf b[9];
    AvpuDMABuf x;
    int keeper, fd, cycle, first;

    if (argc > 1 && !strcmp(argv[1], "free"))
        return free_ioctl_cases();

    keeper = AL_DevicePool_Open("/dev/null"); /* e.g. the T31 hardware JPEG */
    fd = AL_DevicePool_Open("/dev/null");
    CHECK(keeper >= 0 && fd == keeper);
    use_cases(fd);
    kbuf_n = kernel_allocs = live_maps = g_avpu_coh_free_n = 0;
    session(fd, 1, b);
    first = kernel_allocs;
    CHECK(first == 9);
    for (cycle = 0; cycle < 20; cycle++) {      /* Destroy + Create */
        end_session(b);
        session(fd, 1, b);
    }
    CHECK(kernel_allocs == first);
    CHECK(live_maps == 9);
    /* smaller resolution: fits into the kept buffers */
    end_session(b);
    session(fd, 1, b);
    end_session(b);
    {
        int before = kernel_allocs;

        memset(&x, 0, sizeof(x));
        CHECK(avpu_alloc_mmap(fd, 0x1000, &x) == 0);   /* smallest fit */
        CHECK(kernel_allocs == before && x.coh_cap == 0x2600);
        avpu_release_dma_buf(&x);
        /* larger than any kept buffer: a new one */
        CHECK(avpu_alloc_mmap(fd, 0x200000, &x) == 0);
        CHECK(kernel_allocs == before + 1);
        avpu_release_dma_buf(&x);
        /* mmap failure after GET_DMA_MMAP: the buffer is kept, not lost */
        before = kernel_allocs;
        fail_next_mmap = 1;
        CHECK(avpu_alloc_mmap(fd, 0x300000, &x) == -1);
        CHECK(avpu_alloc_mmap(fd, 0x300000, &x) == 0);
        CHECK(kernel_allocs == before + 1);
        avpu_release_dma_buf(&x);
    }
    CHECK(live_maps == 0);
    /* #2413: more parked buffers than the old table held (48), none lost */
    {
        static AvpuDMABuf many[120];
        int before, i;

        for (i = 0; i < 120; i++)
            CHECK(avpu_alloc_mmap(fd, 0x1000, &many[i]) == 0);
        before = kernel_allocs;
        for (i = 0; i < 120; i++)
            avpu_release_dma_buf(&many[i]);
        for (i = 0; i < 120; i++)
            CHECK(avpu_alloc_mmap(fd, 0x1000, &many[i]) == 0);
        CHECK(kernel_allocs == before);
        for (i = 0; i < 120; i++)
            avpu_release_dma_buf(&many[i]);
        /* a descriptor that is not in the pool does not empty the table */
        CHECK(avpu_coh_take(fd + 1000, 0, 0x1000, &x) == -1);
        CHECK(avpu_alloc_mmap(fd, 0x1000, &x) == 0);
        CHECK(kernel_allocs == before);
        avpu_release_dma_buf(&x);
        /* restarts with growing sizes: one new buffer per larger size, and
         * the smaller ones still serve later */
        for (i = 0; i < 30; i++) {
            CHECK(avpu_alloc_mmap(fd, 0x400000 + i * 0x1000, &x) == 0);
            avpu_release_dma_buf(&x);
        }
        CHECK(kernel_allocs == before + 30);
        for (i = 0; i < 30; i++)
            CHECK(avpu_alloc_mmap(fd, 0x400000 + i * 0x1000, &many[i]) == 0);
        CHECK(kernel_allocs == before + 30);
        for (i = 0; i < 30; i++)
            avpu_release_dma_buf(&many[i]);
    }
    CHECK(live_maps == 0);
    /* last pool user closes: ids restart */
    AL_DevicePool_Close(fd);
    AL_DevicePool_Close(keeper);
    kbuf_n = 0;
    fd = AL_DevicePool_Open("/dev/null");
    {
        int before = kernel_allocs;

        session(fd, 1, b);
        CHECK(kernel_allocs == before + 9);     /* no stale id reused */
        end_session(b);
    }
    AL_DevicePool_Close(fd);
    CHECK(free_calls == 1);     /* an old driver logs it: asked only once */
    if (fails) {
        fprintf(stderr, "coherent-reuse: %d failure(s), %d kernel buffers\n",
                fails, kernel_allocs);
        return 1;
    }
    printf("coherent-reuse: OK (%d kernel buffers)\n", kernel_allocs);
    return 0;
}
