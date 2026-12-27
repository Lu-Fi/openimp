/* Host simulation of the T20/T10 reserved-memory arena with two H.264
 * streams and a snapshot (#2566, T20 1080p camera with rmem=22M).
 *
 * The arena is OpenIMP's real allocator (src/rmem_arena.h), the encoder
 * buffers come from the real OpenIMP_T30_HelixCreate/Encode (PLATFORM_T20),
 * the shared bitstream buffer from src/t30/helix_bitstream.c, the JPEG from
 * src/t30/helix_jpeg.c and the lend-or-copy decision is the function of
 * src/t40/openimp_p2_encoder.c, cut out of the source by the Makefile.  The
 * fake /dev/soc_vpu answers every job.
 *
 * The camera's failure: the first H.264 picture grows the shared bitstream
 * buffer to width * height * 2 (#2297).  The first JPEG of a size was copied
 * out of the capture frame, which takes another NV12 picture of rmem plus
 * the 1/16 reserve; that did not fit any more, the picture was skipped, and
 * as only a finished picture makes the next one a lent one, every snapshot
 * was.  The test requires the first and every later JPEG to be coded while
 * both streams run, on each rmem size of the camera profiles. */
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
#include "t30/helix_jpeg.h"
#include "t30/t30_helix_encoder.h"

#define RMEM_PHYS   0x02800000u
#define FAKE_FD     4246
#define FRAME(w, h) ((((w) + 15u) & ~15u) * (((h) + 15u) & ~15u) * 3u / 2u)
#define SUB_W  640u
#define SUB_H  360u

/* OSD, IVS and audio pieces: with these the old library held the camera's
 * 19558400 bytes while both streams ran */
#ifndef OTHER
#define OTHER 266240u
#endif

/* the function under test, from src/t40/openimp_p2_encoder.c */
#define P2_JPEG_SRC_COPY_ENV "OPENIMP_HELIX_JPEG_SRC_COPY"
#include "p2_jpeg_lend_size_ok.inc"

static RmemArena arena;
static struct { uint32_t phys; uint8_t *virt; uint32_t size; } shadows[64];
static unsigned int h264_runs, jpeg_runs;

static uint8_t *phys_to_virt(uint32_t phys)
{
    unsigned int i;

    for (i = 0; i < 64u; i++)
        if (shadows[i].phys && phys >= shadows[i].phys &&
            phys - shadows[i].phys < shadows[i].size)
            return shadows[i].virt + (phys - shadows[i].phys);
    return NULL;
}

static int arena_alloc(IMPDMABufferInfo *info, int size, int top)
{
    size_t off;
    unsigned int i;
    uint8_t *virt;

    if ((top ? rmem_arena_alloc_top(&arena, (size_t)size, &off)
             : rmem_arena_alloc(&arena, (size_t)size, &off)) != 0)
        return -1;
    virt = malloc((size_t)size);
    assert(virt && (uintptr_t)virt < 0xffffffffu);
    memset(info, 0, sizeof(*info));
    info->phys_addr = RMEM_PHYS + (uint32_t)off;
    info->virt_addr = (uint32_t)(uintptr_t)virt;
    info->size = (uint32_t)size;
    for (i = 0; i < 64u && shadows[i].phys; i++)
        ;
    assert(i < 64u);
    shadows[i].phys = info->phys_addr;
    shadows[i].virt = virt;
    shadows[i].size = (uint32_t)size;
    return 0;
}

int DMA_AllocDescriptor(IMPDMABufferInfo *info, int size, const char *tag)
{
    (void)tag;
    return arena_alloc(info, size, 0);
}

int DMA_AllocDescriptorTop(IMPDMABufferInfo *info, int size, const char *tag)
{
    (void)tag;
    return arena_alloc(info, size, 1);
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

int DMA_Get_RMEM_Base(uint32_t *base)
{
    *base = RMEM_PHYS;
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

/* A JPEG job: grey macroblocks of 4 bytes each (DC size 0 and EOB in all
 * six blocks), as many as the command list asks for. */
static uint32_t jpeg_job(const uint32_t *list)
{
    static const uint8_t mcu[4] = { 0x28, 0xa2, 0x8a, 0x00 };
    uint32_t i, reg, bitstream = 0, mcus = 0;
    uint8_t *out;

    for (i = 0;; i += 2u) {
        reg = list[i + 1u] & 0xffffcu;
        if (reg == 0xe0028u)
            mcus = list[i] + 1u;        /* JPGC_NMCU */
        else if (reg == 0xe000cu)
            bitstream = list[i];
        if (list[i + 1u] & 0x40000000u)
            break;
    }
    out = phys_to_virt(bitstream);
    assert(out && mcus);
    for (i = 0; i < mcus; i++)
        memcpy(out + 4u * i, mcu, 4u);
    return 4u * mcus;
}

int __wrap_ioctl(int fd, unsigned long request, ...)
{
    va_list args;
    uint32_t *node;

    va_start(args, request);
    node = va_arg(args, uint32_t *);
    va_end(args);
    assert(fd == FAKE_FD);
    switch ((uint32_t)request) {
    case 0xc0386300u:                   /* request: clist */
        node[0] = 0x8000u;
        return 0;
    case 0xc0386301u:                   /* release */
        return 0;
    case 0xc0386307u:                   /* register read */
        node[1] = 0x1000u;
        return 0;
    case 0xc0386302u:                   /* run: status 7, length 8 */
        if (node[5] == 0x10000u) {
            const uint8_t *list = phys_to_virt(node[9]);

            assert(list);
            node[8] = jpeg_job((const uint32_t *)(const void *)list);
            node[7] = 0x11u;
            jpeg_runs++;
        } else {
            node[8] = 4000u;
            node[7] = 0x1u;
            h264_runs++;
        }
        return 0;
    }
    abort();
}

/* ------------------------------------------------------------------ */

static T30HelixEncoder *encoder_create(uint32_t w, uint32_t h)
{
    T30HelixEncoder *encoder = NULL;
    HWEncoderParams params;

    memset(&params, 0, sizeof(params));
    params.width = w;
    params.height = h;
    params.fps_num = 15;
    params.fps_den = 1;
    params.gop_length = 30;
    params.rc_mode = HW_RC_MODE_CBR;
    params.bitrate = w > 640u ? 2000000u : 500000u;
    params.qp = 32;
    params.min_qp = 20;
    params.max_qp = 45;
    assert(OpenIMP_T30_HelixCreate(&encoder, &params) == 0);
    return encoder;
}

static void h264_picture(T30HelixEncoder *encoder, const IMPDMABufferInfo *pool,
                         uint32_t w, uint32_t h)
{
    HWStreamBuffer *stream = NULL;
    IMPFrameInfo frame;

    memset(&frame, 0, sizeof(frame));
    frame.width = w;
    frame.height = h;
    frame.size = FRAME(w, h);
    frame.phyAddr = pool->phys_addr;
    frame.virAddr = pool->virt_addr;
    assert(OpenIMP_T30_HelixEncode(encoder, &frame, &stream) == 0 && stream);
    assert(OpenIMP_T30_HelixStreamRelease(stream));  /* #940: recycled */
}

/* One snapshot as p2_copy_requested_jpeg_frames hands it over: the capture
 * frame itself, or a heap copy without a physical address.  Returns whether
 * a picture came out. */
static int snapshot(const IMPDMABufferInfo *pool, uint32_t w, uint32_t h,
                    int *lent)
{
    HWStreamBuffer stream;
    HelixJpegFrame frame;
    uint8_t qt[128];
    void *copy = NULL;
    int ret;

    *lent = OpenIMP_HelixJpeg_AvailableNoWait() && p2_jpeg_lend_size_ok(w, h);
    memset(&frame, 0, sizeof(frame));
    frame.width = w;
    frame.height = h;
    frame.size = FRAME(w, h);
    frame.virt_addr = pool->virt_addr;
    frame.phys_addr = pool->phys_addr;
    if (!*lent) {
        copy = malloc(frame.size);
        assert(copy);
        memcpy(copy, (void *)(uintptr_t)pool->virt_addr, frame.size);
        frame.virt_addr = (uint32_t)(uintptr_t)copy;
        frame.phys_addr = 0;
    }
    HelixJpeg_QualityTables(75u, qt);
    memset(&stream, 0, sizeof(stream));
    ret = OpenIMP_HelixJpeg_Encode(&frame, qt, &stream);
    free(copy);
    if (ret == 0) {
        assert(stream.length > 4u);
        free((void *)(uintptr_t)stream.virt_addr);
    }
    return ret == 0;
}

/* other: rmem of the users not modelled one by one (OSD, IVS, audio) */
static unsigned int run_profile(const char *name, uint32_t rmem, uint32_t w,
                                uint32_t h, uint32_t other)
{
    IMPDMABufferInfo osd, pool0, pool1;
    T30HelixEncoder *main_encoder, *sub_encoder;
    unsigned int good = 0, i, before = jpeg_runs;
    int lent, first_lent = 0;

    rmem_arena_init(&arena, rmem);
    /* IMP_System_Init, the two JPEG channels, OSD, the pools */
    assert(OpenIMP_HelixBitstream_Init() == 0);
    (void)OpenIMP_HelixJpeg_Reserve(w, h);
    (void)OpenIMP_HelixJpeg_Reserve(SUB_W, SUB_H);
    assert(arena_alloc(&osd, (int)other, 1) == 0);
    assert(arena_alloc(&pool0, (int)(2u * FRAME(w, h)), 0) == 0);
    assert(arena_alloc(&pool1, (int)(2u * FRAME(SUB_W, SUB_H)), 0) == 0);
    memset((void *)(uintptr_t)pool0.virt_addr, 0x80, pool0.size);
    memset((void *)(uintptr_t)pool1.virt_addr, 0x80, pool1.size);
    sub_encoder = encoder_create(SUB_W, SUB_H);
    main_encoder = encoder_create(w, h);
    /* both clients pull */
    for (i = 0; i < 3u; i++) {
        h264_picture(main_encoder, &pool0, w, h);
        h264_picture(sub_encoder, &pool1, SUB_W, SUB_H);
    }
    printf("%s: two streams: bitstream buffer %u, used %zu of %zu, largest "
           "free block %zu\n", name, OpenIMP_HelixBitstream_Size(), arena.used,
           arena.size, rmem_arena_largest_gap(&arena));
    for (i = 0; i < 10u; i++) {
        h264_picture(main_encoder, &pool0, w, h);
        good += (unsigned int)snapshot(&pool0, w, h, &lent);
        if (i == 0u)
            first_lent = lent;
        /* a second picture of the same size never needs a copy */
        assert(!good || i == 0u || lent);
    }
    printf("%s: %u of 10 snapshots, first one %s, %u JPEG jobs\n", name, good,
           first_lent ? "lent" : "copied", jpeg_runs - before);
    OpenIMP_T30_HelixDestroy(main_encoder);
    OpenIMP_T30_HelixDestroy(sub_encoder);
    OpenIMP_HelixJpeg_Exit();
    OpenIMP_HelixBitstream_Exit();
    DMA_FreePhys(osd.phys_addr);
    DMA_FreePhys(pool0.phys_addr);
    DMA_FreePhys(pool1.phys_addr);
    assert(arena.used == 0 && arena.count == 0);
    return good;
}

int main(void)
{
    unsigned int good = 0;

    /* the encoder keeps addresses in 32-bit words, as on MIPS */
    mallopt(M_MMAP_MAX, 0);
    setvbuf(stdout, NULL, _IONBF, 0);
    good += run_profile("T20 1080p rmem=22M", 22u << 20, 1920u, 1080u, OTHER);
    /* T20L boards: no room to grow the bitstream buffer, 0x12c000 stays */
    good += run_profile("T20 1080p rmem=17M", 17u << 20, 1920u, 1080u, OTHER);
    good += run_profile("T20 1080p rmem=15M", 15u << 20, 1920u, 1080u, OTHER);
    good += run_profile("T10 720p rmem=14M", 14u << 20, 1280u, 720u, OTHER);
    assert(good == 40u);
    printf("T20 rmem layout simulation passed (%u H.264 jobs)\n", h264_runs);
    return 0;
}
