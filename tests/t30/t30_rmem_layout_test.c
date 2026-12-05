/* Host simulation of the T30 reserved-memory arena with the native Helix
 * encoder (#1215, ABUS T30N camera: rmem=28M, 1920x1080 main + 640x360 sub,
 * a JPEG channel on the main stream).
 *
 * The arena is OpenIMP's real allocator (src/rmem_arena.h, the code
 * src/dma_alloc.c runs on the camera); the encoder buffers come from the
 * real OpenIMP_T30_HelixCreate/Destroy (PLATFORM_T30) against a fake
 * /dev/soc_vpu that only hands out channels, and the shared bitstream
 * buffer from the real src/t30/helix_bitstream.c.
 *
 * The camera's failure: the encoders were made at their first picture.  The
 * sub channel streamed first (WebRTC preview), then the 1080p channel
 * started for the first time; by then the FrameSource pools had come and
 * gone from the bottom and the encoder of the sub channel sat at the top,
 * so the 1080p reconstruction pictures (3060 KB each) found no block
 * although more than that was free.  The vendor library (1.0.5
 * IMP_Encoder_CreateChn -> channel_i264e_encoder_init ->
 * hwicodec_pf_h264e_init_bpool) allocates every channel's encoder buffers
 * at CreateChn, in channel order, before any pool exists.  The test
 * requires
 *   1. late creation in the camera's order to fail in this arena although
 *      enough bytes are free (the reproduction), and
 *   2. creation at CreateChn (OpenIMP's T30 default now) to fit, and every
 *      pool to be re-creatable afterwards through random idle/re-enable
 *      cycles in any order. */
#define _GNU_SOURCE
#include <assert.h>
#include <malloc.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "dma_alloc.h"
#include "rmem_arena.h"
#include "t30/helix_bitstream.h"
#include "t30/t30_helix_encoder.h"

#define RMEM_SIZE   (28u << 20)
#define RMEM_PHYS   0x02400000u
#define FAKE_FD     4245

#define MAIN_W 1920u
#define MAIN_H 1080u
#define SUB_W  640u
#define SUB_H  360u
/* VBM frame size: macroblock-aligned NV12 */
#define FRAME(w, h) ((((w) + 15u) & ~15u) * (((h) + 15u) & ~15u) * 3u / 2u)
/* timps default: two buffers per FrameSource channel (nrVBs 2) */
#define POOL0 (2u * FRAME(MAIN_W, MAIN_H))
#define POOL1 (2u * FRAME(SUB_W, SUB_H))
/* tx-isp GET_BUF for 1920x1080: w*h*3/2 + 240*69*40 */
#define ISP_NCU 3772800u
/* the JPEG channel: one macroblock row stripe of the shared buffer */
#define JPEG_ROW (0x2000u + 2u * 120u * 2368u + 256u)
#define OSD_PIECES 8u
/* the camera's other rmem users that the test does not model one by one
 * (ISP, IVS, audio, the larger JPEG/OSD set of that firmware).  With 5.5 MiB
 * the late creation fails on the same block as on the camera: the second
 * 3060 KiB reference picture, largest free block 2400 KiB = the hole the
 * shared bitstream buffer left when chn0's creation grew it from the
 * 640x360 size to the 1080p size (free 5160 KiB here, 4164 KB on the
 * camera); creation at CreateChn still fits with 1.4 MB to spare */
#ifndef OTHER
#define OTHER (5632u * 1024u)
#endif

static const uint32_t osd_sizes[OSD_PIECES] = {
    67392u, 77376u, 27456u, 12000u, 10912u, 12496u, 4576u, 12000u
};

static RmemArena arena;
static struct { uint32_t phys; void *virt; uint32_t size; } shadows[64];

static int arena_alloc(IMPDMABufferInfo *info, int size, int top)
{
    size_t off;
    unsigned int i;
    void *virt;

    if ((top ? rmem_arena_alloc_top(&arena, (size_t)size, &off)
             : rmem_arena_alloc(&arena, (size_t)size, &off)) != 0)
        return -1;
    /* encoder buffers are cleared through virt_addr: back them */
    virt = malloc((size_t)size);
    assert(virt && (uintptr_t)virt < 0xffffffffu);
    memset(info, 0, sizeof(*info));
    info->phys_addr = RMEM_PHYS + (uint32_t)off;
    info->virt_addr = (uint32_t)(uintptr_t)virt;
    info->size = (uint32_t)size;
    for (i = 0; i < 64u; i++)
        if (!shadows[i].phys) {
            shadows[i].phys = info->phys_addr;
            shadows[i].virt = virt;
            shadows[i].size = (uint32_t)size;
            return 0;
        }
    abort();
}

int DMA_AllocDescriptor(IMPDMABufferInfo *info, int size, const char *tag)
{
    (void)tag;
    return arena_alloc(info, size, 0);
}

int DMA_AllocDescriptorTop(IMPDMABufferInfo *info, int size,
                           const char *tag)
{
    if (arena_alloc(info, size, 1) != 0) {
        printf("  %s: %d KiB does not fit (free %zu KiB, largest block "
               "%zu KiB)\n", tag, size >> 10, (arena.size - arena.used) >> 10,
               rmem_arena_largest_gap(&arena) >> 10);
        return -1;
    }
    return 0;
}

int DMA_FreePhys(uint32_t phys)
{
    unsigned int i;

    assert(rmem_arena_free(&arena, phys - RMEM_PHYS, NULL) == 0);
    for (i = 0; i < 64u; i++)
        if (shadows[i].phys == phys) {
            free(shadows[i].virt);
            shadows[i].phys = 0;
        }
    return 0;
}

int DMA_RmemFlushCache(void *virt, uint32_t size, int dir)
{
    (void)virt;
    (void)size;
    (void)dir;
    return 0;
}

int DMA_RmemStats(size_t *used, size_t *size, size_t *largest)
{
    if (used)
        *used = arena.used;
    if (size)
        *size = arena.size;
    if (largest)
        *largest = rmem_arena_largest_gap(&arena);
    return 0;
}

int __real_open(const char *path, int flags, ...);
int __real_close(int fd);

int __wrap_open(const char *path, int flags, ...)
{
    if (strcmp(path, "/dev/soc_vpu") == 0)
        return FAKE_FD;
    return __real_open(path, flags, 0644);
}

int __wrap_close(int fd)
{
    return fd == FAKE_FD ? 0 : __real_close(fd);
}

int __wrap_ioctl(int fd, unsigned long request, ...)
{
    va_list args;
    uint32_t *node;

    va_start(args, request);
    node = va_arg(args, uint32_t *);
    va_end(args);
    assert(fd == FAKE_FD);
    if (request == 0xc0386300u) {
        node[0] = 0x8000u;          /* clist */
        return 0;
    }
    assert(request == 0xc0386301u);
    return 0;
}

/* ------------------------------------------------------------------ */

typedef struct {
    IMPDMABufferInfo info;
    int live;
} Block;

static Block isp, other, pool0, pool1, osd[OSD_PIECES];
static T30HelixEncoder *main_encoder, *sub_encoder;
static size_t worst_free = (size_t)-1;
static unsigned int pool_enables;

static int block_try(Block *b, uint32_t size, int top)
{
    assert(!b->live);
    if (arena_alloc(&b->info, (int)size, top) != 0)
        return -1;
    b->live = 1;
    return 0;
}

static void block_alloc(Block *b, uint32_t size, int top)
{
    if (block_try(b, size, top) != 0) {
        fprintf(stderr, "allocation of %u failed: used %zu of %zu, "
                "largest free block %zu, %d extents\n", size, arena.used,
                arena.size, rmem_arena_largest_gap(&arena), arena.count);
        abort();
    }
}

static void block_free(Block *b)
{
    if (b->live)
        DMA_FreePhys(b->info.phys_addr);
    b->live = 0;
}

static void pool_enable(Block *pool, uint32_t size)
{
    if (pool->live)
        return;
    block_alloc(pool, size, 0);
    pool_enables++;
    if (arena.size - arena.used < worst_free)
        worst_free = arena.size - arena.used;
}

static int encoder_try(T30HelixEncoder **encoder, uint32_t w, uint32_t h)
{
    HWEncoderParams params;

    if (*encoder)
        return 0;
    memset(&params, 0, sizeof(params));
    params.width = w;
    params.height = h;
    params.fps_num = 25;
    params.fps_den = 1;
    params.gop_length = 50;
    params.rc_mode = HW_RC_MODE_CBR;
    params.bitrate = w > 640u ? 2000000u : 500000u;
    params.qp = 32;
    params.min_qp = 20;
    params.max_qp = 45;
    if (OpenIMP_T30_HelixCreate(encoder, &params) != 0) {
        *encoder = NULL;
        return -1;
    }
    return 0;
}

static void encoder_create(T30HelixEncoder **encoder, uint32_t w,
                           uint32_t h)
{
    if (encoder_try(encoder, w, h) != 0) {
        fprintf(stderr, "encoder %ux%u create failed: used %zu, largest "
                "free block %zu\n", w, h, arena.used,
                rmem_arena_largest_gap(&arena));
        abort();
    }
}

static void encoder_destroy(T30HelixEncoder **encoder)
{
    OpenIMP_T30_HelixDestroy(*encoder);
    *encoder = NULL;
}

static void teardown(void)
{
    unsigned int i;

    encoder_destroy(&main_encoder);
    encoder_destroy(&sub_encoder);
    block_free(&pool0);
    block_free(&pool1);
    for (i = 0; i < OSD_PIECES; i++)
        block_free(&osd[i]);
    block_free(&other);
    block_free(&isp);
    OpenIMP_HelixBitstream_Exit();
    assert(arena.used == 0 && arena.count == 0);
}

/* ISP, IMP_System_Init (shared bitstream buffer), the JPEG channel's
 * stripe, OSD regions: the part of the start-up both orders share */
static void system_start(void)
{
    rmem_arena_init(&arena, RMEM_SIZE);
    block_alloc(&isp, ISP_NCU, 0);
    block_alloc(&other, OTHER, 0);
    assert(OpenIMP_HelixBitstream_Init() == 0);
}

static void osd_start(void)
{
    unsigned int i;

    for (i = 0; i < OSD_PIECES; i++)
        block_alloc(&osd[i], osd_sizes[i], 1);
}

/* The camera's order with the encoders made at their first picture
 * (OpenIMP before #1215): the sub channel streams first (WebRTC preview:
 * its pool at the bottom, its encoder made now), the preview switches to
 * the main stream: chn0's pool comes up above chn1's, chn1 idles (its pool
 * leaves a hole at the bottom) and chn0's encoder is made for the first
 * time.  Returns 1 if that fails although the free bytes would hold it. */
static int late_main_create_fails(void)
{
    size_t free_before, largest_before;
    int fails;

    system_start();
    assert(OpenIMP_HelixBitstream_Reserve(JPEG_ROW) == 0);
    osd_start();
    pool_enable(&pool1, POOL1);              /* WebRTC preview on chn1 */
    encoder_create(&sub_encoder, SUB_W, SUB_H);
    pool_enable(&pool0, POOL0);              /* main stream starts */
    block_free(&pool1);                      /* preview closed, chn1 idle */
    free_before = arena.size - arena.used;
    largest_before = rmem_arena_largest_gap(&arena);
    fails = encoder_try(&main_encoder, MAIN_W, MAIN_H) != 0;
    printf("late creation (first picture): chn0 encoder after chn1 "
           "streamed: free %zu KiB, largest block %zu KiB -> %s\n",
           free_before >> 10, largest_before >> 10,
           fails ? "fails" : "fits");
    teardown();
    return fails && free_before >= 2u * FRAME(MAIN_W, MAIN_H);
}

int main(void)
{
    unsigned int step, i;
    uint32_t seed = 1215u;
    size_t used;

    /* the encoder keeps addresses in 32-bit words, as on MIPS */
    mallopt(M_MMAP_MAX, 0);
    setvbuf(stdout, NULL, _IONBF, 0);

    assert(late_main_create_fails());

    /* CreateChn order, as the vendor library: chn0's encoder, chn1's
     * encoder, the JPEG channel, then the OSD and the pools on demand */
    system_start();
    used = arena.used;
    encoder_create(&main_encoder, MAIN_W, MAIN_H);
    printf("chn0 encoder 1920x1080: %zu KiB of rmem\n", (arena.used - used) >> 10);
    encoder_create(&sub_encoder, SUB_W, SUB_H);
    assert(OpenIMP_HelixBitstream_Reserve(JPEG_ROW) == 0);
    osd_start();
    /* the camera's sequence again */
    pool_enable(&pool0, POOL0);
    block_free(&pool0);
    pool_enable(&pool1, POOL1);
    block_free(&pool1);
    pool_enable(&pool0, POOL0);
    pool_enable(&pool1, POOL1);
    printf("creation at CreateChn: both channels streaming, used %zu of "
           "%zu, %zu KiB free\n", arena.used, arena.size,
           (arena.size - arena.used) >> 10);

    /* random idle/re-enable cycles in any order, OSD bitmaps re-made
     * larger now and then, codec restarts while idle */
    for (step = 0; step < 20000u; step++) {
        seed = seed * 1103515245u + 12345u;
        switch ((seed >> 16) % 6u) {
        case 0: block_free(&pool0); break;
        case 1: block_free(&pool1); break;
        case 2: block_free(&pool0); block_free(&pool1); break;
        case 3:
            i = (seed >> 8) % OSD_PIECES;
            block_free(&osd[i]);
            block_alloc(&osd[i], osd_sizes[i] + ((seed >> 4) & 0x3fffu), 1);
            break;
        case 4:
            if (!pool1.live) {
                encoder_destroy(&sub_encoder);
                encoder_create(&sub_encoder, SUB_W, SUB_H);
            }
            break;
        default:
            if (!pool0.live) {
                encoder_destroy(&main_encoder);
                encoder_create(&main_encoder, MAIN_W, MAIN_H);
            }
            break;
        }
        if (seed & 0x10u) {
            pool_enable(&pool0, POOL0);
            pool_enable(&pool1, POOL1);
        } else {
            pool_enable(&pool1, POOL1);
            pool_enable(&pool0, POOL0);
        }
    }
    printf("random run: %u pool re-creations, all succeeded; least free "
           "%zu KiB\n", pool_enables, worst_free >> 10);
    teardown();
    printf("T30 rmem layout simulation passed\n");
    return 0;
}
