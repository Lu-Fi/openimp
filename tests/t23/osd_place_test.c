/*
 * osd_place_test - offPos / scalex / scaley of the OSD group attribute
 * (#2441), built for T23, T32, T33, T40 and T41 (-DPLATFORM_...).
 *
 * 1. Every case of the vendor vectors (tools/osd_place_oracle.py, argv[1]) is
 *    drawn with src/t23/openimp_t23_osd.c; the IPU job or the drawn pixels
 *    must lie where the vendor puts them.
 * 2. offPos 0 with scale 0 or 1 draws what it drew before #2441: FNV-1a over
 *    the IPU jobs and frames of PLAIN_CASES random regions, value from the
 *    code before the change.  Covers, pictures and bitmaps only when they are
 *    inside the frame: at its edges they changed with #2447
 *    (tests/osd_cover_test.c).  No slashes: they end at p1 since #2448.
 * 3. Horizontal / vertical lines and slashes against the vendor (argv[2]).
 */
#include <errno.h>
#include <fcntl.h>
#include <stdarg.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "dma_alloc.h"
#include "t23/openimp_t23_osd.h"
#include "t23/openimp_t23_osd_abi.h"
#if defined(PLATFORM_T32)
#include "t32/openimp_t32_fs.h"
#endif
#include "../fake_rmem.h"
#if __has_include("t23/openimp_t23_osd_place.h")
#include "t23/openimp_t23_osd_place.h"
#define HAVE_PLACE
#endif
#if __has_include("t23/openimp_osd_clip.h")
#define HAVE_CLIP
#endif

int IMP_OSD_CreateGroup(int group);
IMPRgnHandle IMP_OSD_CreateRgn(IMPOSDRgnAttr *attr);
void IMP_OSD_DestroyRgn(IMPRgnHandle handle);
int IMP_OSD_RegisterRgn(IMPRgnHandle handle, int group, IMPOSDGrpRgnAttr *attr);
int IMP_OSD_Start(int group);

#define W 320
#define H 256
#define SIZE (W * H * 3 / 2)
#define PLAIN_CASES 4000
#if defined(PLATFORM_T33)
#define PLAIN_HASH 0xc79d449au
#elif defined(PLATFORM_T32)
#define PLAIN_HASH 0xfe5472ffu
#elif defined(PLATFORM_T40)
#define PLAIN_HASH 0xdbd9896du
#elif defined(PLATFORM_T41)
#define PLAIN_HASH 0xdbd9896du
#else
#define PLAIN_HASH 0x9f285480u
#endif

#define FAKE_FD 977
#if defined(PLATFORM_T32)
#define CH_WORDS 11
#else
#define CH_WORDS 8
#endif
#define JOB_WORDS (6 + 4 * CH_WORDS)

static uint8_t *frame, *picture;
static uint32_t job[JOB_WORDS];
static int jobs, failures;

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
    if (fd != FAKE_FD)
        return __real_ioctl(fd, req, arg);
    memcpy(job, arg, sizeof(job));
    jobs++;
    return 0;
}

int DMA_RmemFlushCache(void *addr, uint32_t size, int dir)
{
    (void)dir;
    /* the work on the frame stays inside it */
    if ((uint8_t *)addr >= frame && (uint8_t *)addr < frame + SIZE && (uint8_t *)addr + size > frame + SIZE) {
        fprintf(stderr, "FAIL flush behind the frame\n");
        failures++;
    }
    return 0;
}

/* one picture buffer: a constant bus address keeps the hash stable */
static uint8_t *rmem;
int DMA_AllocDescriptor(IMPDMABufferInfo *info, int size, const char *tag)
{
    (void)size; (void)tag;
    info->virt_addr = (uint32_t)(uintptr_t)rmem;
    info->phys_addr = 0x03000000u;
    return 0;
}
int DMA_FreePhys(uint32_t phys) { (void)phys; return 0; }
uint32_t DMA_VirtToPhys(const void *p) { (void)p; return 0; }
void *DMA_PhysToVirt(uint32_t phys) { (void)phys; return NULL; }

#if defined(PLATFORM_T32)
int OpenIMP_FrameSource_RegisterSink(int dev, int grp, OpenIMP_T32_FrameSink sink, void *ctx)
{
    (void)dev; (void)grp; (void)sink; (void)ctx;
    return 0;
}
#endif

static void draw(IMPOSDRgnAttr *a, IMPOSDGrpRgnAttr *g)
{
    uint32_t fi[16];
    IMPRgnHandle h = IMP_OSD_CreateRgn(a);

    IMP_OSD_RegisterRgn(h, 0, g);
    memset(frame, 0, SIZE);
    memset(job, 0, sizeof(job));
    jobs = 0;
    memset(fi, 0, sizeof(fi));
    fi[2] = W;
    fi[3] = H;
    fi[6] = 0x02000000u;
    fi[7] = (uint32_t)(uintptr_t)frame;
    openimp_t23_osd_apply(0, fi);
    IMP_OSD_DestroyRgn(h);
}

static int lo(int a, int b) { return a < b ? a : b; }
static int hi(int a, int b) { return a > b ? a : b; }

/* bounding box and number of the drawn luma pixels */
static int box(int b[4])
{
    int x, y, n = 0;

    b[0] = W; b[1] = H; b[2] = b[3] = -1;
    for (y = 0; y < H; y++)
        for (x = 0; x < W; x++)
            if (frame[y * W + x]) {
                b[0] = x < b[0] ? x : b[0];
                b[1] = y < b[1] ? y : b[1];
                b[2] = x > b[2] ? x : b[2];
                b[3] = y > b[3] ? y : b[3];
                n++;
            }
    return n;
}

static int near(const int a[4], const int b[4], int tol)
{
    int i;

    for (i = 0; i < 4; i++)
        if (abs(a[i] - b[i]) > tol)
            return 0;
    return 1;
}

static void set_region(IMPOSDRgnAttr *a, int kind, int x0, int y0, int x1, int y1, int lw, int len)
{
    memset(a, 0, sizeof(*a));
    a->type = kind;
    a->rect.p0.x = a->line.p0.x = x0;
    a->rect.p0.y = a->line.p0.y = y0;
    a->rect.p1.x = x1;
    a->rect.p1.y = y1;
    if (kind == OSD_REG_COVER) {
        a->fmt = T23_OSD_PIX_BGRA;
        a->data.coverData.color = 0xffffffffu;
    } else if (kind == OSD_REG_PIC || kind == OSD_REG_BITMAP) {
        a->fmt = T23_OSD_PIX_BGRA;
        a->data.picData.pData = picture;
    } else {
        a->data.lineRectData.color = 0xffffffffu;
        a->data.lineRectData.linewidth = (uint32_t)lw;
        a->data.lineRectData.linelength = (uint32_t)len;
    }
}

/* one vendor vector, 0 = ours is the same */
static int check(int kind, const int r[4], const IMPOSDGrpRgnAttr *g, char res, const int v[4], int n)
{
    int w = r[2] - r[0] + 1, h = r[3] - r[1] + 1, pitch = (w + 15) & ~15;
    int b[4], drawn = box(b), e[4], i;
    const uint32_t *c = job + 6;

    switch (kind) {
    case OSD_REG_COVER:
        if (res != 'I') {
#if defined(HAVE_CLIP)
            /* #2447: the vendor drops a cover of which one column or row is
             * left (T23: would be, had it been moved), ours is drawn */
            struct t23_osd_box l;
            IMPOSDRgnAttr a;

            set_region(&a, kind, r[0], r[1], r[2], r[3], 1, 0);
            if (t23_osd_place_cover(&a, g, W, H, &l) != 0)
                return drawn != 0 || jobs != 0;
#if defined(PLATFORM_T23)
            if (l.x0 != r[0] || l.y0 != r[1] || l.x1 != r[2] || l.y1 != r[3])
                return 1;
#else
            if (l.x0 != l.x1 && l.y0 != l.y1)
                return 1;
#endif
            if (!jobs)              /* T41: drawn by the CPU */
                return b[0] != l.x0 || b[1] != l.y0 || b[2] != l.x1 || b[3] != l.y1;
            return (int)c[3] != l.x0 || (int)c[4] != l.y0 || (int)c[5] != l.x1 - l.x0 + 1 ||
                   (int)c[6] != l.y1 - l.y0 + 1;
#else
            return jobs != 0;
#endif
        }
        return jobs != 1 || (int)c[3] != v[0] || (int)c[4] != v[1] || (int)c[5] != v[2] || (int)c[6] != v[3];
    case OSD_REG_PIC:
    case OSD_REG_BITMAP: {
        int x = v[0], vh = kind == OSD_REG_PIC ? v[3] : v[3] - v[1] + 1;

        /* nothing left, or one column / row of a bitmap */
        if (res == '-' || (kind == OSD_REG_BITMAP && (v[0] == v[2] || v[1] == v[3])))
            return jobs != 0;
#if defined(PLATFORM_T32)
        pitch = w;
#else
        /* the 16-pixel IPU pitch: padding stays in the frame; the T23 IPU
         * driver does not cut at the right edge at all */
#if !defined(PLATFORM_T23)
        if (x + w <= W)
#endif
            x = x + pitch > W ? W - pitch : x;
#endif
        /* own width and pitch, never scaled; the vendor's height at most */
        return jobs != 1 || (int)c[3] != x || (int)c[4] != v[1] || (int)c[5] != pitch ||
               (int)c[6] != (vh < h ? vh : h);
    }
    case OSD_REG_SLASH: {
#if defined(HAVE_PLACE)
        /* another pen than the vendor's (its last point is not drawn): the
         * end points */
        struct t23_osd_box l = { r[0], r[1], r[2], r[3] };
        IMPOSDRgnAttr a;

        memset(&a, 0, sizeof(a));
        a.type = kind;
        if (t23_osd_place_line(&a, g, W, H, &l) != 0)
            return 1;
        t23_osd_sort(&l);
        if (res == '-')
            return l.x0 != l.x1 || l.y0 != l.y1;
        e[0] = l.x0; e[1] = l.y0; e[2] = l.x1; e[3] = l.y1;
        return !near(e, v, 1) || !drawn;
#else
        return 1;
#endif
    }
    case OSD_REG_HORIZONTAL_LINE:
    case OSD_REG_VERTICAL_LINE:
        if (res == 'D') {
            int hor = kind == OSD_REG_HORIZONTAL_LINE;
            float s = hor ? g->scaley : g->scalex;

            /* moved in from the edge: the vendor scales the corrected
             * coordinate again and misses the frame unless the scale is 1 */
            if (s != 1.0f && (float)r[hor] * s + (float)(hor ? g->offPos.y : g->offPos.x) + 4.0f >
                             (float)(hor ? H : W) - 1.0f)
                return 0;
            e[0] = v[0];
            e[1] = v[1];
            e[2] = hor ? v[0] + w - 1 : v[0];
            e[3] = hor ? v[1] : v[1] + h - 1;
            if (e[0] >= W || e[1] >= H || e[2] < 0 || e[3] < 0)
                return drawn != 0;
            for (i = 0; i < 4; i++)
                e[i] = e[i] < 0 ? 0 : e[i] > (i & 1 ? H : W) - 1 ? (i & 1 ? H : W) - 1 : e[i];
            return !near(b, e, 0);
        }
        /* the vendor leaves the last pixel of a horizontal line out */
        if (res == 'P' && kind == OSD_REG_HORIZONTAL_LINE && b[2] == v[2] + 1) {
            b[2]--;
            drawn--;
        }
        break;
    default:
        if (res == 'D') {
            e[0] = v[0];
            e[1] = v[1];
            e[2] = v[0] + v[2] - 1;
            e[3] = v[1] + v[3] - 1;
            return !near(b, e, 0) || (kind == OSD_REG_RECT && drawn != 2 * (v[2] + v[3]) - 4);
        }
        break;
    }
    if (res == '-')
        return drawn != 0;
    return !near(b, v, 0) || drawn != n;
}

static int vectors(const char *path)
{
    char line[200], res;
    FILE *f = fopen(path, "r");
    int cases = 0;

    if (!f) {
        perror(path);
        exit(1);
    }
    while (fgets(line, sizeof(line), f)) {
        int kind, r[4], ox, oy, v[4] = { 0, 0, 0, 0 }, n = 0, len;
        uint32_t sx, sy;
        IMPOSDGrpRgnAttr g;
        IMPOSDRgnAttr a;

        if (line[0] == '#')
            continue;
        if (sscanf(line, "%d %d %d %d %d %d %d %x %x = %c %d %d %d %d %d", &kind, &r[0], &r[1], &r[2], &r[3],
                   &ox, &oy, &sx, &sy, &res, &v[0], &v[1], &v[2], &v[3], &n) < 10) {
            fprintf(stderr, "FAIL vector line: %s", line);
            exit(1);
        }
        len = kind == OSD_REG_VERTICAL_LINE ? r[3] - r[1] + 1 : r[2] - r[0] + 1;
        set_region(&a, kind, r[0], r[1], r[2], r[3], 1, cases & 1 ? len : 0);
        if (kind == OSD_REG_FOUR_CORNER_RECT)
            a.data.lineRectData.rectlinelength = 1;
        memset(&g, 0, sizeof(g));
        g.show = 1;
        g.offPos.x = ox;
        g.offPos.y = oy;
        memcpy(&g.scalex, &sx, 4);
        memcpy(&g.scaley, &sy, 4);
        draw(&a, &g);
        if (check(kind, r, &g, res, v, n)) {
            int b[4], d = box(b);

            if (failures++ < 12)
                fprintf(stderr, "FAIL scale %g %g: %s     ours: %d job %d %d %u %u, drawn %d (%d,%d)-(%d,%d)\n",
                        (double)g.scalex, (double)g.scaley, line, jobs, (int)job[9], (int)job[10], job[11],
                        job[12], d, b[0], b[1], b[2], b[3]);
        }
        cases++;
    }
    fclose(f);
    return cases;
}

/* #2448: lines and slashes with plain group attributes and a line.p0 /
 * linelength that do not belong to the rectangle */
static int line_vectors(const char *path)
{
    char line[200], res;
    FILE *f = fopen(path, "r");
    int cases = 0;

    if (!f) {
        perror(path);
        exit(1);
    }
    while (fgets(line, sizeof(line), f)) {
        int kind, r[4], lx, ly, v[4] = { 0, 0, 0, 0 }, n = 0, b[4], e[4], drawn, i, major;
        unsigned int len, zero;
        IMPOSDGrpRgnAttr g;
        IMPOSDRgnAttr a;

        if (line[0] == '#')
            continue;
        if (sscanf(line, "%d %d %d %d %d %d %d %x %x = %c %d %d %d %d %d", &kind, &r[0], &r[1], &r[2], &r[3], &lx,
                   &ly, &len, &zero, &res, &v[0], &v[1], &v[2], &v[3], &n) < 10) {
            fprintf(stderr, "FAIL vector line: %s", line);
            exit(1);
        }
        set_region(&a, kind, r[0], r[1], r[2], r[3], 1, (int)len);
        a.line.p0.x = lx;
        a.line.p0.y = ly;
        memset(&g, 0, sizeof(g));
        g.show = 1;
        draw(&a, &g);
        drawn = box(b);
        cases++;
        if (res == '-') {           /* equal points */
            i = drawn == 0;
        } else if (res == 'D') {    /* T40 / T41 drawbox */
            e[0] = v[0];
            e[1] = v[1];
            e[2] = lo(v[0] + (v[2] ? v[2] - 1 : 0), W - 1);
            e[3] = lo(v[1] + (v[3] ? v[3] - 1 : 0), H - 1);
            i = near(b, e, 0);
        } else {
            /* the whole way from rect.p0 to rect.p1 and no further; the
             * vendor leaves p1 or its last step out */
            major = abs(r[2] - r[0]) > abs(r[3] - r[1]) ? abs(r[2] - r[0]) : abs(r[3] - r[1]);
            i = b[0] == lo(r[0], r[2]) && b[1] == lo(r[1], r[3]) && b[2] == hi(r[0], r[2]) &&
                b[3] == hi(r[1], r[3]) && near(b, v, 1) && drawn == major + 1 && frame[r[1] * W + r[0]] &&
                frame[r[3] * W + r[2]];
        }
        if (!i && failures++ < 12)
            fprintf(stderr, "FAIL line: %s     ours: %d pixels (%d,%d)-(%d,%d)\n", line, drawn, b[0], b[1], b[2],
                    b[3]);
    }
    fclose(f);
    return cases;
}

static uint32_t rnd_state = 1;
static int rnd(int lo, int hi)
{
    rnd_state ^= rnd_state << 13;
    rnd_state ^= rnd_state >> 17;
    rnd_state ^= rnd_state << 5;
    return lo + (int)(rnd_state % (uint32_t)(hi - lo));
}

static uint32_t fnv(uint32_t h, const void *p, size_t n)
{
    const uint8_t *b = p;

    while (n--)
        h = (h ^ *b++) * 0x01000193u;
    return h;
}

static void plain(void)
{
    static const int kinds[] = { 1, 2, 3, 4, 5, 6, 7, 9 };
    uint32_t h = 0x811c9dc5u;
    int i, inside = 0;

    for (i = 0; i < PLAIN_CASES; i++) {
        int k = kinds[rnd(0, 8)], x0 = rnd(-20, W + 20), y0 = rnd(-20, H + 20);
        int x1 = rnd(0, 8) ? x0 + rnd(0, 120) : rnd(-20, W + 20);
        int y1 = rnd(0, 8) ? y0 + rnd(0, 120) : rnd(-20, H + 20);
        int lw = rnd(0, 10), len = rnd(0, 3) ? rnd(1, 200) : 0, s = rnd(0, 4);
        IMPOSDGrpRgnAttr g;
        IMPOSDRgnAttr a;

#if defined(PLATFORM_T33)
        /* pictures are drawn from the caller's buffer, big enough here */
        if (k == OSD_REG_BITMAP)
            k = OSD_REG_COVER;
#endif
        set_region(&a, k, x0, y0, x1, y1, lw, len);
        memset(&g, 0, sizeof(g));
        g.show = 1;
        g.gAlphaEn = rnd(0, 2);
        g.fgAlhpa = rnd(0, 256);
        g.scalex = s & 1 ? 1.0f : 0.0f;
        g.scaley = s & 2 ? 1.0f : 0.0f;
        if ((k == OSD_REG_COVER || k == OSD_REG_PIC || k == OSD_REG_BITMAP) &&
            (x0 < 0 || y0 < 0 || x0 >= x1 || y0 >= y1 || x1 >= W || y1 >= H))
            continue;
        if (k == OSD_REG_SLASH)
            continue;
#if !defined(PLATFORM_T40) && !defined(PLATFORM_T41)
        /* the rectangle and not line.p0 / linelength since #2448 */
        if (k == OSD_REG_HORIZONTAL_LINE || k == OSD_REG_VERTICAL_LINE)
            continue;
#endif
        inside += k == OSD_REG_COVER;
        draw(&a, &g);
        h = fnv(h, &jobs, sizeof(jobs));
        h = fnv(h, job, sizeof(job));
        h = fnv(h, frame, SIZE);
    }
    if (inside < 100 || h != PLAIN_HASH) {
        fprintf(stderr, "FAIL plain attributes: 0x%08xu, before #2441 0x%08xu\n", h, PLAIN_HASH);
        failures++;
    }
}

/* coordinates and factors no vendor vector has: in the frame or nothing */
static void odd_values(void)
{
    static const int v[] = { -0x7fffffff - 1, -100000, -5, 0, 7, 100000, 0x7fffffff };
    static const float s[] = { -3.0f, 1e-30f, 2.0f, 1e30f, -1e30f, 0.0f / 0.0f };
    static const int kinds[] = { 1, 2, 3, 4, 5, 6, 7, 9 };
    uint32_t n;
    int i, b[4];

    for (i = 0; i < 20000; i++) {
        int k = kinds[rnd(0, 8)];
        IMPOSDGrpRgnAttr g;
        IMPOSDRgnAttr a;

#if defined(PLATFORM_T33)
        if (k >= OSD_REG_BITMAP && k <= OSD_REG_PIC)    /* openimp_t33_osd_sw.c */
            continue;
#endif
        if (rnd(0, 2))
            set_region(&a, k, 10, 20, 109, 119, 2, 0);
        else
            set_region(&a, k, v[rnd(1, 6)], v[rnd(1, 6)], v[rnd(1, 6)], v[rnd(1, 6)], 2, 0);
        memset(&g, 0, sizeof(g));
        g.show = 1;
        g.offPos.x = v[rnd(0, 7)];
        g.offPos.y = v[rnd(0, 7)];
        g.scalex = s[rnd(0, 6)];
        g.scaley = s[rnd(0, 6)];
        draw(&a, &g);
        n = k == OSD_REG_COVER ? 1 : 2;     /* a cover of one column or row is drawn */
        if (jobs && ((int)job[9] < 0 || (int)job[10] < 0 || job[9] > W - n || job[10] > H - n || job[11] < n ||
                     job[12] < n || job[10] + job[12] > H)) {
            fprintf(stderr, "FAIL odd values: kind %d job %d %d %u %u\n", k, (int)job[9], (int)job[10], job[11],
                    job[12]);
            failures++;
            return;
        }
    }
#if !defined(PLATFORM_T40) && !defined(PLATFORM_T41)
    /* beyond vendor: a negative coordinate ends at the left / top edge */
    {
        IMPOSDGrpRgnAttr g;
        IMPOSDRgnAttr a;

        set_region(&a, OSD_REG_RECT, -10, -10, 50, 40, 1, 0);
        memset(&g, 0, sizeof(g));
        g.show = 1;
        g.offPos.x = 5;
        draw(&a, &g);
        if (!box(b) || b[0] != 5 || b[1] != 0 || b[2] != 55 || b[3] != 40) {
            fprintf(stderr, "FAIL negative corner: (%d,%d)-(%d,%d)\n", b[0], b[1], b[2], b[3]);
            failures++;
        }
    }
#else
    (void)b;
#endif
}

int main(int argc, char **argv)
{
    int cases, line_cases;

    if (argc != 3)
        return 2;
    frame = fake_rmem_map(SIZE);
    picture = fake_rmem_map(4 * (W + 40) * (H + 40));
    rmem = fake_rmem_map(4 * (W + 64) * (H + 64));
    memset(picture, 0xaa, 4 * (W + 40) * (H + 40));
    IMP_OSD_CreateGroup(0);
    IMP_OSD_Start(0);
    cases = vectors(argv[1]);
    line_cases = line_vectors(argv[2]);
    plain();
    odd_values();
    if (failures) {
        fprintf(stderr, "osd place: %d failures\n", failures);
        return 1;
    }
    printf("osd place: %d vendor cases, %d lines, plain attributes unchanged\n", cases, line_cases);
    return cases && line_cases ? 0 : 1;
}
