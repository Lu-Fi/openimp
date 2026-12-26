/*
 * osd_cover_test - a cover (privacy mask) is drawn wherever it is in the
 * picture (#2447).  One source for every OSD path: T23 / T32 / T33 / T40 /
 * T41 (openimp_t23_osd.c) and T20 / T21 / T30 / T31 (openimp_t31_services.c,
 * T10 = the T20 build).
 *
 * 1. Covers with corners inside, on and past all four edges, in any order,
 *    odd coordinates included: the painted pixels are exactly the part of the
 *    rectangle that is in the picture.  /dev/ipu is a model of the region
 *    unit as the kernel drivers program it.
 * 2. The vendor vectors (tools/osd_place_oracle.py ... edge, argv[1]): where
 *    the vendor draws a cover ours is the same, cut to the frame.
 * 3. Changes while the region is shown, pictures with a width that is no
 *    multiple of 16 (rotated 1080 / 360), and one warning for a cover that
 *    is not in the picture.
 */
#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <stdarg.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "dma_alloc.h"
#if defined(PLATFORM_T23) || defined(PLATFORM_T32) || defined(PLATFORM_T40) || defined(PLATFORM_T41)
#define T23_FAMILY 1
#include "t23/openimp_t23_osd.h"
#include "t23/openimp_t23_osd_abi.h"
#if defined(PLATFORM_T32)
#include "t32/openimp_t32_fs.h"
#endif
#define apply(f) openimp_t23_osd_apply(0, f)
#define FMT_BGRA T23_OSD_PIX_BGRA
#else
#define T23_FAMILY 0
#include "t31/openimp_t31_osd.h"
#include "t31/openimp_t31_osd_abi.h"
#define apply(f) (void)openimp_t31_osd_apply(0, f)
#define FMT_BGRA T31_OSD_PIX_BGRA
#endif
#include "fake_rmem.h"

int IMP_OSD_CreateGroup(int group);
IMPRgnHandle IMP_OSD_CreateRgn(IMPOSDRgnAttr *attr);
int IMP_OSD_RegisterRgn(IMPRgnHandle handle, int group, IMPOSDGrpRgnAttr *attr);
int IMP_OSD_SetRgnAttr(IMPRgnHandle handle, IMPOSDRgnAttr *attr);
int IMP_OSD_SetGrpRgnAttr(IMPRgnHandle handle, int group, IMPOSDGrpRgnAttr *attr);
int IMP_OSD_Start(int group);

#define MAXW 320
#define MAXH 256
#define GUARD 4096
#define SIZE (MAXW * MAXH * 3 / 2)
#define FAKE_FD 977
#if defined(PLATFORM_T32)
#define CH_WORDS 11
#else
#define CH_WORDS 8
#endif
#define JOB_WORDS (6 + 4 * CH_WORDS)

static uint8_t *mem, *frame, *picture, *rmem, want[SIZE];
static uint32_t job[JOB_WORDS];
static int jobs, failures, warnings;
static int count_warnings = 1;      /* off once the log limit (64) is used up */
static int W = 64, H = 48;
#define PITCH ((W + 15) & ~15)
#define LINES ((H + 15) & ~15)
static IMPRgnHandle rgn;
static IMPOSDGrpRgnAttr grp;

int openimp_log_level = 6;
void imp_log_emit(int prio, const char *tag, const char *fmt, ...)
{
    (void)prio; (void)tag;
    warnings += strstr(fmt, "not drawn") != NULL;
}

#define FAIL(...) do { if (failures++ < 12) { fprintf(stderr, "FAIL " __VA_ARGS__); fputc('\n', stderr); } } while (0)

/* one region channel of jz_ipu_v13 / ingenic_ipu_v13: size and position go
 * into the registers as given (T10..T31, T23), cut at the background size
 * (T32, T40) or one before it (T41), size 0 is 100x100 */
static void ipu_paint(const uint32_t *j, const uint32_t *c)
{
    uint32_t bw = j[1], bh = j[2], x = c[3], y = c[4], w = c[5], h = c[6], i, k;
    uint8_t *y0 = (uint8_t *)frame, *uv = frame + bw * bh;

    if ((int)bw != PITCH || (int)bh != LINES)
        FAIL("background %ux%u for a frame of %dx%d", bw, bh, W, H);
#if defined(PLATFORM_T41)
    w = bw - 1 > x + w ? w : bw - 1 - x;
    h = bh - 1 > y + h ? h : bh - 1 - y;
#elif defined(PLATFORM_T40) || defined(PLATFORM_T32)
    w = bw > x + w ? w : bw - x;
    h = bh > y + h ? h : bh - y;
#endif
    if (!w || !h)
        w = h = 100;
    if (x >= bw || y >= bh || w > bw || h > bh || y + h > bh || x + w > bw) {
        FAIL("IPU job %d,%d %dx%d leaves the frame of %dx%d", (int)x, (int)y, (int)w, (int)h, W, H);
        return;
    }
    for (i = y; i < y + h; i++)
        for (k = x; k < x + w; k++) {
            y0[i * bw + k] = 0xee;
            uv[i / 2 * bw + (k & ~1u)] = uv[i / 2 * bw + (k | 1u)] = 0xee;
        }
}

int __real_open(const char *path, int flags, ...);
int __real_ioctl(int fd, unsigned long req, void *arg);

int __wrap_open(const char *path, int flags, ...)
{
    va_list ap;
    int mode;

    if (path && !strcmp(path, "/dev/ipu"))
        return FAKE_FD;
    va_start(ap, flags);
    mode = va_arg(ap, int);
    va_end(ap);
    return __real_open(path, flags, mode);
}

int __wrap_ioctl(int fd, unsigned long req, void *arg)
{
    int i;

    if (fd != FAKE_FD)
        return __real_ioctl(fd, req, arg);
    memcpy(job, arg, sizeof(job));
    jobs++;
    for (i = 0; i < 4; i++)
        if ((job[0] & (1u << i)) && !job[6 + i * CH_WORDS + 7])     /* no picture: cover */
            ipu_paint(job, job + 6 + i * CH_WORDS);
    return 0;
}

int DMA_RmemFlushCache(void *addr, uint32_t size, int dir)
{
    (void)dir;
    if ((uint8_t *)addr >= frame && (uint8_t *)addr < frame + SIZE &&
        (uint8_t *)addr + size > frame + PITCH * LINES * 3 / 2)
        FAIL("cache work behind the frame");
    return 0;
}

int DMA_AllocDescriptor(IMPDMABufferInfo *info, int size, const char *tag)
{
    (void)size; (void)tag;
    info->virt_addr = (uint32_t)(uintptr_t)rmem;
    info->phys_addr = 0x03000000u;
    return 0;
}
int DMA_AllocDescriptorTop(IMPDMABufferInfo *info, int size, const char *tag)
{
    return DMA_AllocDescriptor(info, size, tag);
}
int DMA_FreePhys(uint32_t phys) { (void)phys; return 0; }
uint32_t DMA_VirtToPhys(const void *p) { (void)p; return 0; }
void *DMA_PhysToVirt(uint32_t phys) { (void)phys; return NULL; }
#if defined(PLATFORM_T32)
int OpenIMP_FrameSource_RegisterSink(int dev, int g, OpenIMP_T32_FrameSink sink, void *ctx)
{
    (void)dev; (void)g; (void)sink; (void)ctx;
    return 0;
}
#endif

static void run(void)
{
    uint32_t fi[300];

    memset(mem, 0, SIZE + 2 * GUARD);
    memset(job, 0, sizeof(job));
    jobs = 0;
    memset(fi, 0, sizeof(fi));
    fi[2] = (uint32_t)W;
    fi[3] = (uint32_t)H;
    fi[5] = (uint32_t)(PITCH * LINES * 3 / 2);
    fi[6] = 0x02000000u;
    fi[7] = (uint32_t)(uintptr_t)frame;
    apply(fi);
}

static void set(int type, const int r[4])
{
    IMPOSDRgnAttr a;

    memset(&a, 0, sizeof(a));
    a.type = type;
    a.rect.p0.x = r[0];
    a.rect.p0.y = r[1];
    a.rect.p1.x = r[2];
    a.rect.p1.y = r[3];
    a.fmt = FMT_BGRA;
    if (type == OSD_REG_COVER)
        a.data.coverData.color = 0xffffffffu;
    else
        a.data.picData.pData = picture;
    IMP_OSD_SetRgnAttr(rgn, &a);
}

static int lo(int a, int b) { return a < b ? a : b; }
static int hi(int a, int b) { return a > b ? a : b; }

/* the part of r in the frame -> e, 0 = nothing */
static int part(const int r[4], int e[4])
{
    e[0] = hi(lo(r[0], r[2]), 0);
    e[1] = hi(lo(r[1], r[3]), 0);
    e[2] = lo(hi(r[0], r[2]), W - 1);
    e[3] = lo(hi(r[1], r[3]), H - 1);
    return e[0] <= e[2] && e[1] <= e[3];
}

/* exactly the pixels of e are painted, their chroma pairs, and nothing else */
static void painted(const char *what, const int r[4], int visible, const int e[4])
{
    const int n = PITCH * LINES * 3 / 2;
    int x, y, x1 = e[2], y1 = e[3];

#if defined(PLATFORM_T41)
    /* the driver leaves out the last column / row of the background */
    if (visible && x1 == PITCH - 1 && e[0] < x1 && e[1] + 1 < LINES)
        x1--;
    if (visible && y1 == LINES - 1 && e[1] < y1 && e[0] + 1 < PITCH)
        y1--;
#endif
    memset(want, 0, sizeof(want));
    if (visible)
        for (y = e[1]; y <= y1; y++) {
            memset(want + y * PITCH + e[0], 1, (size_t)(x1 - e[0] + 1));
            memset(want + PITCH * LINES + y / 2 * PITCH + (e[0] & ~1), 1, (size_t)((x1 | 1) - (e[0] & ~1) + 1));
        }
    for (x = 0; x < n; x++)
        if (!frame[x] != !want[x]) {
            FAIL("%s (%d,%d)-(%d,%d) in %dx%d: %s at %d,%d", what, r[0], r[1], r[2], r[3], W, H,
                 want[x] ? "not masked" : "painted", x % PITCH, x / PITCH);
            return;
        }
    for (x = 0; x < GUARD; x++)
        if (mem[x] || frame[n + x]) {
            FAIL("%s (%d,%d)-(%d,%d) in %dx%d: written outside the frame", what, r[0], r[1], r[2], r[3], W, H);
            return;
        }
}

static void cover(const char *what, int x0, int y0, int x1, int y1)
{
    const int r[4] = { x0, y0, x1, y1 };
    int e[4], visible = part(r, e);

    set(OSD_REG_COVER, r);
    warnings = 0;
    run();
    painted(what, r, visible, e);
    if (count_warnings && warnings != !visible)
        FAIL("%s (%d,%d)-(%d,%d) in %dx%d: %d warnings", what, x0, y0, x1, y1, W, H, warnings);
}

/* 1. */
static int edges(void)
{
    int xs[] = { INT_MIN, -40, -1, 0, 1, 7, W - 2, W - 1, W, W + 1, W + 39, INT_MAX };
    int ys[] = { INT_MIN, -40, -1, 0, 1, 7, H - 2, H - 1, H, H + 1, H + 39, INT_MAX };
    const int n = sizeof(xs) / sizeof(xs[0]);
    int a, b, c, d;

    for (a = 0; a < n; a++)
        for (b = 0; b < n; b++)
            for (c = 0; c < n; c++)
                for (d = 0; d < n; d++)
                    cover("cover", xs[a], ys[b], xs[c], ys[d]);
    return n * n * n * n;
}

/* 2. */
static int vectors(const char *path, int *beyond)
{
    const int wo = W, ho = H;
    char line[200], res;
    FILE *f = fopen(path, "r");
    int cases = 0, i;

    if (!f) {
        perror(path);
        exit(1);
    }
    W = MAXW;
    H = MAXH;
    while (fgets(line, sizeof(line), f)) {
        int kind, r[4], v[4] = { 0, 0, 0, 0 }, e[4], ev[4], ox, oy, visible;
        unsigned int sx, sy;
        const uint32_t *c = job + 6;

        if (line[0] == '#')
            continue;
        if (sscanf(line, "%d %d %d %d %d %d %d %x %x = %c %d %d %d %d", &kind, &r[0], &r[1], &r[2], &r[3], &ox, &oy,
                   &sx, &sy, &res, &v[0], &v[1], &v[2], &v[3]) < 10) {
            fprintf(stderr, "FAIL vector line: %s", line);
            exit(1);
        }
        cases++;
        visible = part(r, e);
        if (res == 'I') {
            v[2] += v[0] - 1;
            v[3] += v[1] - 1;
        }
        if (kind == OSD_REG_COVER) {
            cover("vector", r[0], r[1], r[2], r[3]);
            if (res == '-') {
                *beyond += visible;
                continue;
            }
            /* vendor T10 / T20 / T30: the edge column / row of a cover next to
             * the frame */
            if (!visible || !part(v, ev))
                continue;
            for (i = 0; i < 4; i++)
                if (ev[i] != e[i]) {
                    FAIL("cover, vendor (%d,%d)-(%d,%d): %s", ev[0], ev[1], ev[2], ev[3], line);
                    break;
                }
            continue;
        }
        set(kind, r);
        run();
#if T23_FAMILY
        {
            int w = abs(r[2] - r[0]) + 1, pitch = (w + 15) & ~15, x = v[0];

#if defined(PLATFORM_T32)
            pitch = w;              /* the driver cuts it */
#elif defined(PLATFORM_T23)
            x = x + pitch > W ? W - pitch : x;
#else
            x = x + w <= W && x + pitch > W ? W - pitch : x;
#endif
            /* one column or row inside the frame: drawn as before #2447 */
            if (res == '-' && lo(r[0], r[2]) >= 0 && lo(r[1], r[3]) >= 0 && hi(r[0], r[2]) < W && hi(r[1], r[3]) < H)
                continue;
            if (res == '-' || pitch > W) {
                if (jobs && res == '-')
                    FAIL("picture drawn: %s", line);
                continue;
            }
            if (jobs != 1 || (int)c[3] != x || (int)c[4] != v[1] || (int)c[5] != pitch ||
                (int)c[6] != lo(v[3], H - 1) - v[1] + 1)
                FAIL("picture, ours %d %d %d %u %u: %s", jobs, (int)c[3], (int)c[4], c[5], c[6], line);
        }
#else
        /* pictures: inside the frame or not at all, as before (the vendor
         * job wraps at the right edge) */
        visible = r[0] <= r[2] && r[1] <= r[3] && r[0] >= 0 && r[1] >= 0 && r[2] < W && r[3] < H;
        if (jobs != visible || (visible && ((int)c[3] != r[0] || (int)c[4] != r[1] ||
                                            (int)c[5] != r[2] - r[0] + 1 || (int)c[6] != r[3] - r[1] + 1)))
            FAIL("picture, ours %d %d %d %u %u: %s", jobs, (int)c[3], (int)c[4], c[5], c[6], line);
#endif
    }
    fclose(f);
    W = wo;
    H = ho;
    return cases;
}

/* 3. */
static void changes(void)
{
    const int r[4] = { 10, 11, 40, 41 };
    int e[4], i;

    W = 64;
    H = 48;
    /* attribute set while shown: in, over the edge, out (one warning), back */
    cover("change", 3, 5, 20, 21);
    cover("change", 41, 31, 64, 48);
    cover("change", 64, 0, 80, 10);
    for (i = 0; i < 5; i++)
        run();
    if (warnings != 1)
        FAIL("cover outside: %d warnings for 6 pictures", warnings);
    cover("change", 63, 47, 80, 50);
    cover("change", -5, -5, 0, 0);
    /* the picture gets smaller, turns, and grows again */
    set(OSD_REG_COVER, r);
    for (i = 0; i < 8; i++) {
        static const int size[8][2] = { { 64, 48 }, { 32, 32 }, { 48, 64 }, { 40, 64 }, { 36, 40 },
                                        { 8, 48 }, { 64, 40 }, { 320, 256 } };

        W = size[i][0];
        H = size[i][1];
        warnings = 0;
        run();
        painted("resize", r, part(r, e), e);
        if (warnings != (W == 8))
            FAIL("resize to %dx%d: %d warnings", W, H, warnings);
    }
    /* a rotated picture that is 1080 or 360 lines high: 24 more than n * 16 */
    W = 40;
    H = 64;
    cover("rotated", 0, 0, 39, 63);
    cover("rotated", 39, 63, 200, 200);
    cover("rotated", 30, -1, 40, 9);
#if T23_FAMILY && !defined(PLATFORM_T33)
    /* pictures on it (#2481): the padding of the picture may lie in that of
     * the frame (40 -> 48), none starts outside or moves without need */
    for (i = 0; i < 7; i++) {
        static const int pic[7][3] = { { 0, 39, 0 }, { 0, 32, 0 }, { 7, 39, 0 }, { 8, 39, 8 }, { 24, 39, 24 },
                                       { 30, 39, 30 }, { 38, 39, 32 } };    /* x0, x1 -> x */
        const int p[4] = { pic[i][0], 2, pic[i][1], 9 }, w = p[2] - p[0] + 1;
        const uint32_t *c = job + 6;
#if defined(PLATFORM_T32)
        const int x = p[0], sw = w;                     /* no padding */
#else
        const int x = pic[i][2], sw = (w + 15) & ~15;
#endif

        set(OSD_REG_PIC, p);
        run();
        if (jobs != 1 || (int)c[3] != x || c[4] != 2 || (int)c[5] != sw || c[6] != 8)
            FAIL("picture %d-%d on a 40 wide frame: %d jobs, x %d, %u wide", p[0], p[2], jobs, (int)c[3], c[5]);
    }
#endif
#if T23_FAMILY && !defined(PLATFORM_T23)
    /* moved / scaled by the group attribute */
    W = 64;
    H = 48;
    set(OSD_REG_COVER, r);
    for (i = 0; i < 9; i++) {
        static const int off[9][2] = { { 0, 0 }, { 53, 0 }, { 0, 36 }, { -40, 0 }, { 0, -41 },
                                       { 30, 10 }, { -20, -20 }, { 54, 0 }, { 0, -42 } };
        const int m[4] = { r[0] + off[i][0], r[1] + off[i][1], r[2] + off[i][0], r[3] + off[i][1] };

        grp.offPos.x = off[i][0];
        grp.offPos.y = off[i][1];
        IMP_OSD_SetGrpRgnAttr(rgn, 0, &grp);
        warnings = 0;
        run();
        painted("moved", m, part(m, e), e);
        if (warnings != (i > 6))
            FAIL("moved by %d,%d: %d warnings", off[i][0], off[i][1], warnings);
    }
    {
        /* from outside into the frame */
        const int o[4] = { -100, 100, -90, 120 }, m[4] = { 5, 10, 15, 30 };

        grp.offPos.x = 105;
        grp.offPos.y = -90;
        IMP_OSD_SetGrpRgnAttr(rgn, 0, &grp);
        set(OSD_REG_COVER, o);
        run();
        painted("moved in", m, part(m, e), e);
    }
    grp.offPos.x = grp.offPos.y = 0;
    IMP_OSD_SetGrpRgnAttr(rgn, 0, &grp);
#endif
#if T23_FAMILY
    /* a picture that never is in memory (IVDC): said once */
    W = 64;
    H = 48;
    cover("ivdc", 0, 0, 63, 47);
    warnings = 0;
    apply(NULL);
    apply(NULL);
    if (warnings != 1)
        FAIL("direct mode: %d warnings", warnings);
    /* a mosaic over the edge */
    {
        IMPOSDRgnAttr a;
        IMPOSDMosaicAttr *m = &a.mosaicAttr;
        int x, y, bad = 0;

        memset(&a, 0, sizeof(a));
#if (defined(PLATFORM_T40) || defined(PLATFORM_T41)) && T23_OSD_RGN_ATTR_SHORT
        m = (IMPOSDMosaicAttr *)(void *)((char *)&a + T23_OSD_RGN_ATTR_SHORT_MOSAIC);
#endif
        a.type = OSD_REG_MOSAIC;
        m->x = 40;
        m->y = -8;
        m->mosaic_width = 40;
        m->mosaic_height = 24;
        m->mosaic_min_size = 8;
        IMP_OSD_SetRgnAttr(rgn, &a);
        warnings = 0;
        run();
        if (warnings)
            FAIL("mosaic over the edge: %d warnings", warnings);
        {
            uint32_t fi[300];

            for (x = 0; x < W * H; x++)
                frame[x] = (uint8_t)(x * 7 + x / W);
            memcpy(want, frame, (size_t)(W * H));
            memset(fi, 0, sizeof(fi));
            fi[2] = (uint32_t)W;
            fi[3] = (uint32_t)H;
            fi[6] = 0x02000000u;
            fi[7] = (uint32_t)(uintptr_t)frame;
            apply(fi);
        }
        for (y = 0; y < H; y++)
            for (x = 0; x < W; x++)
                bad += frame[y * W + x] != (x >= 40 && y < 16 ? want[(y & ~7) * W + (x & ~7)] : want[y * W + x]);
        if (bad)
            FAIL("mosaic over the edge: %d pixels wrong", bad);
        m->x = 64;
        IMP_OSD_SetRgnAttr(rgn, &a);
        warnings = 0;
        run();
        run();
        if (warnings != 1)
            FAIL("mosaic outside: %d warnings", warnings);
        /* above and below: no row of the frame is left to draw (#2480) */
        m->x = 0;
        for (x = 0; x < 2; x++) {
            m->y = x ? H : -24;
            IMP_OSD_SetRgnAttr(rgn, &a);
            warnings = 0;
            run();
            run();
            if (warnings != 1)
                FAIL("mosaic at y = %d: %d warnings", m->y, warnings);
        }
    }
#endif
}

int main(int argc, char **argv)
{
    int n, v, beyond = 0;

    if (argc != 2)
        return 2;
    mem = fake_rmem_map(SIZE + 2 * GUARD);
    frame = mem + GUARD;
    picture = fake_rmem_map(4 * 512 * 512);
    rmem = fake_rmem_map(4 * 512 * 512);
    IMP_OSD_CreateGroup(0);
    IMP_OSD_Start(0);
    rgn = IMP_OSD_CreateRgn(NULL);
    grp.show = 1;
    IMP_OSD_RegisterRgn(rgn, 0, &grp);
    changes();
    count_warnings = 0;
    W = 64;
    H = 48;
    n = edges();
    W = 40;                         /* pitch 48 */
    H = 40;
    n += edges();
    v = vectors(argv[1], &beyond);
    if (failures) {
        fprintf(stderr, "osd cover: %d failures\n", failures);
        return 1;
    }
    printf("osd cover: %d covers, %d vendor cases (%d covers the vendor drops are drawn)\n", n, v, beyond);
    return v ? 0 : 1;
}
