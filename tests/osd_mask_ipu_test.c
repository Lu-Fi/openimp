/*
 * osd_mask_ipu_test - a cover (privacy mask) is in every picture while the IPU
 * fails (#2452).  One source for every OSD path with an IPU: T23 / T32 / T40 /
 * T41 (openimp_t23_osd.c) and T20 / T21 / T30 / T31 (openimp_t31_services.c,
 * T10 = the T20 build).
 *
 * /dev/ipu is a model that paints the cover word of the job.  Injected: open
 * fails, jobs fail 1, 10 and 100 times in a row and then work again, every
 * second job fails, a failing job leaves half a cover, a job that reports
 * success and writes nothing (T21 after an idle gap), a picture without bus
 * address or without CPU address.  Every byte of every picture is compared.
 */
#include <errno.h>
#include <fcntl.h>
#include <stdarg.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <syslog.h>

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
int IMP_OSD_DestroyGroup(int group);
IMPRgnHandle IMP_OSD_CreateRgn(IMPOSDRgnAttr *attr);
int IMP_OSD_RegisterRgn(IMPRgnHandle handle, int group, IMPOSDGrpRgnAttr *attr);
int IMP_OSD_UnRegisterRgn(IMPRgnHandle handle, int group);
int IMP_OSD_SetRgnAttr(IMPRgnHandle handle, IMPOSDRgnAttr *attr);
int IMP_OSD_SetGrpRgnAttr(IMPRgnHandle handle, int group, IMPOSDGrpRgnAttr *attr);
int IMP_OSD_Start(int group);

#define W 128
#define H 90                        /* 96 lines apart: the chroma offset */
#define LINES 96
#define SIZE (W * LINES * 3 / 2)
#define GUARD 4096
#define FAKE_FD 977
#define PHYS 0x02000000u
#if defined(PLATFORM_T32)
#define CH_WORDS 11
#else
#define CH_WORDS 8
#endif
#define COVERS 6                    /* two jobs of four */

static uint8_t *mem, *frame, *picture, *rmem, back[SIZE + 2 * GUARD], want[SIZE + 2 * GUARD];
static int failures, jobs, opens, fd_open, errors_logged, warnings_logged;
static int open_fail, job_fail, job_every, job_half, job_lies;
static IMPRgnHandle rgn[COVERS + 1];

/* corners as drawn; the last one is translucent in translucent() only */
static const int box[COVERS][4] = {
    { 0, 0, 15, 9 }, { 101, 3, 126, 21 }, { 0, 70, 20, 88 }, { 90, 71, 126, 88 }, { 33, 33, 70, 57 }, { 60, 50, 80, 64 },
};
static const uint32_t colour[COVERS] = {
    0xffffffffu, 0xff000000u, 0xff00ff00u, 0xffff0000u, 0xff0000ffu, 0xff808080u,
};

int openimp_log_level = 7;
void imp_log_emit(int prio, const char *tag, const char *fmt, ...)
{
    (void)tag;
    errors_logged += prio <= LOG_ERR && strstr(fmt, "not drawn") != NULL;
    warnings_logged += prio <= LOG_WARNING;
}

#define FAIL(...) do { if (failures++ < 12) { fprintf(stderr, "FAIL " __VA_ARGS__); fputc('\n', stderr); } } while (0)

static uint32_t yuv(uint32_t argb)
{
    int r = (int)(argb >> 16) & 255, g = (int)(argb >> 8) & 255, b = (int)argb & 255;
    int y = (66 * r + 129 * g + 25 * b + 128) >> 8;
    int u = ((-38 * r - 74 * g + 112 * b + 128) >> 8) + 128;
    int v = ((112 * r - 94 * g - 18 * b + 128) >> 8) + 128;

    return (uint32_t)(y & 255) << 16 | (uint32_t)(u & 255) << 8 | (uint32_t)(v & 255);
}

static void paint(uint8_t *f, int x0, int y0, int x1, int y1, uint32_t word)
{
    int x, y;

    for (y = y0; y <= y1; y++)
        for (x = x0; x <= x1; x++) {
            f[y * W + x] = (uint8_t)(word >> 16);
            f[W * LINES + y / 2 * W + (x & ~1)] = (uint8_t)(word >> 8);
            f[W * LINES + y / 2 * W + (x | 1)] = (uint8_t)word;
        }
}

int __real_open(const char *path, int flags, ...);
int __real_close(int fd);
int __real_ioctl(int fd, unsigned long req, void *arg);

int __wrap_open(const char *path, int flags, ...)
{
    va_list ap;
    int mode;

    if (path && !strcmp(path, "/dev/ipu")) {
        opens++;
        if (open_fail) {
            errno = ENODEV;
            return -1;
        }
        fd_open++;
        return FAKE_FD;
    }
    va_start(ap, flags);
    mode = va_arg(ap, int);
    va_end(ap);
    return __real_open(path, flags, mode);
}

int __wrap_close(int fd)
{
    if (fd != FAKE_FD)
        return __real_close(fd);
    fd_open--;
    return 0;
}

int __wrap_ioctl(int fd, unsigned long req, void *arg)
{
    const uint32_t *j = arg;
    int i, fail;

    if (fd != FAKE_FD)
        return __real_ioctl(fd, req, arg);
    jobs++;
    fail = job_fail > 0 || (job_every && jobs % job_every == 0);
    job_fail -= job_fail > 0;
    if (j[4] != PHYS)
        FAIL("IPU job on bus address %08x", j[4]);
    for (i = 0; i < 4 && !job_lies && (!fail || job_half); i++) {
        const uint32_t *c = j + 6 + i * CH_WORDS;
        int rows = (int)c[6];

        if (!(j[0] & (1u << i)) || c[7])        /* a picture paints nothing here */
            continue;
        paint(frame, (int)c[3], (int)c[4], (int)(c[3] + c[5]) - 1, (int)c[4] + (fail ? rows / 2 : rows) - 1, c[2]);
    }
    errno = EIO;
    return fail ? -1 : 0;
}

int DMA_RmemFlushCache(void *addr, uint32_t size, int dir)
{
    (void)dir;
    if ((uint8_t *)addr < frame || (uint8_t *)addr + size > frame + SIZE)
        if ((uint8_t *)addr >= mem && (uint8_t *)addr < mem + SIZE + 2 * GUARD)
            FAIL("cache work outside the frame");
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

/* one new picture, drawn into and compared; 1 = exactly the covers */
static int run(uint32_t phys, int has_virt)
{
    uint32_t fi[300];

    memcpy(mem, back, sizeof(back));
    memset(fi, 0, sizeof(fi));
    fi[2] = W;
    fi[3] = H;
    fi[5] = SIZE;
    fi[6] = phys;
    fi[7] = has_virt ? (uint32_t)(uintptr_t)frame : 0;
    apply(fi);
    return !memcmp(mem, want, sizeof(want));
}

static void frames(const char *what, int n)
{
    int i;

    for (i = 0; i < n; i++)
        if (!run(PHYS, 1)) {
            FAIL("%s: a mask is missing in picture %d of %d", what, i + 1, n);
            return;
        }
}

/* the IPU draws again, not only the CPU */
static void recovered(const char *what, int max)
{
    int i, before;

    for (i = 0; i <= max; i++) {
        before = jobs;
        frames(what, 1);
        if (jobs > before && fd_open == 1) {
            frames(what, 3);
            if (jobs >= before + 4)
                return;
        }
    }
    FAIL("%s: the IPU was not used again within %d pictures", what, max);
}

static void set_cover(int i, uint32_t argb, IMPOSDGrpRgnAttr *g)
{
    IMPOSDRgnAttr a;

    memset(&a, 0, sizeof(a));
    a.type = OSD_REG_COVER;
    a.rect.p0.x = box[i][0];
    a.rect.p0.y = box[i][1];
    a.rect.p1.x = box[i][2];
    a.rect.p1.y = box[i][3];
    a.fmt = FMT_BGRA;
    a.data.coverData.color = argb;
    IMP_OSD_SetRgnAttr(rgn[i], &a);
    IMP_OSD_SetGrpRgnAttr(rgn[i], 0, g);
}

static void expect(int covers)
{
    int i;

    memcpy(want, back, sizeof(want));
    for (i = 0; i < covers; i++)
        paint(want + GUARD, box[i][0], box[i][1], box[i][2], box[i][3], yuv(colour[i]));
}

/* covers of alpha 0x80: mixed once in every picture of an outage */
static void translucent(void)
{
    IMPOSDGrpRgnAttr g;
    int i, x, y, bad = 0;

    memset(&g, 0, sizeof(g));
    for (i = 0; i < COVERS; i++) {
        g.show = i == 0;
        g.layer = i;
        set_cover(i, i ? colour[i] : 0x80ffffffu, &g);
    }
    open_fail = 1;
    for (i = 0; i < 3; i++) {
        (void)run(0, 1);
        for (y = 0; y < H; y++)
            for (x = 0; x < W; x++) {
                int in = x <= box[0][2] && y <= box[0][3], o = back[GUARD + y * W + x];
                int e = in ? (o * 127 + (int)(yuv(colour[0]) >> 16) * 128 + 127) / 255 : o;

                bad += frame[y * W + x] != e;
            }
    }
    if (bad)
        FAIL("translucent cover: %d pixels wrong", bad);
    open_fail = 0;
}

int main(int argc, char **argv)
{
    const int off = argc > 1 && !strcmp(argv[1], "off");
    static const int bursts[] = { 1, 9, 10, 11, 100 };
    IMPOSDGrpRgnAttr g;
    IMPOSDRgnAttr a;
    int i, n;

    if (off)
        setenv("OPENIMP_T31_OSD", "0", 1);
    mem = fake_rmem_map(SIZE + 2 * GUARD);
    frame = mem + GUARD;
    picture = fake_rmem_map(4 * 512 * 512);
    rmem = fake_rmem_map(4 * 512 * 512);
    for (i = 0; i < (int)sizeof(back); i++)
        back[i] = (uint8_t)(i * 31 + i / 977);
    IMP_OSD_CreateGroup(0);
    IMP_OSD_Start(0);
    memset(&g, 0, sizeof(g));
    g.show = 1;
    for (i = 0; i < COVERS; i++) {
        rgn[i] = IMP_OSD_CreateRgn(NULL);
        g.layer = i;
        IMP_OSD_RegisterRgn(rgn[i], 0, &g);
        set_cover(i, colour[i], &g);
    }
    /* and a picture below the last covers: it needs the IPU, they do not */
    rgn[COVERS] = IMP_OSD_CreateRgn(NULL);
    g.layer = 3;
    IMP_OSD_RegisterRgn(rgn[COVERS], 0, &g);
    memset(&a, 0, sizeof(a));
    a.type = OSD_REG_PIC;
    a.rect.p1.x = a.rect.p1.y = 15;
    a.fmt = FMT_BGRA;
    a.data.picData.pData = picture;
    IMP_OSD_SetRgnAttr(rgn[COVERS], &a);
    expect(COVERS);

    if (off) {
        frames("OPENIMP_T31_OSD=0", 20);
        if (jobs || opens)
            FAIL("OPENIMP_T31_OSD=0 uses the IPU");
        goto done;
    }
    /* the T21 answer after an idle gap: "done", nothing in memory */
#if defined(PLATFORM_T21)
    job_lies = 1;
    frames("T21 first pictures after a gap", 20);
    job_lies = 0;
#endif
    frames("normal", 10);
    if (!jobs || opens != 1 || warnings_logged)
        FAIL("normal: %d jobs, %d opens, %d warnings", jobs, opens, warnings_logged);

    for (job_half = 0; job_half < 2; job_half++)
        for (i = 0; i < (int)(sizeof(bursts) / sizeof(bursts[0])); i++) {
            char what[40];

            snprintf(what, sizeof(what), "%d failed jobs%s", bursts[i], job_half ? ", half drawn" : "");
            job_fail = bursts[i];
            n = 0;
            while (job_fail && n++ < 100 * 400)
                frames(what, 1);
            if (job_fail)
                FAIL("%s: the IPU is not tried any more", what);
            recovered(what, 401);
        }
    job_half = 0;
    job_every = 2;
    frames("every second job fails", 100);
    job_every = 0;
    recovered("every second job failed", 401);
    if (warnings_logged > 60)
        FAIL("%d warnings", warnings_logged);

    /* a dead IPU: few tries (each one blocks up to 200 ms) */
    job_fail = 1000000;
    frames("dead IPU", 60);
    n = jobs;
    frames("dead IPU", 2500);
    if (jobs - n > 10)
        FAIL("dead IPU: %d tries in 2500 pictures", jobs - n);
    /* the application starts OSD again: tried at once */
    job_fail = 0;
    n = jobs;
    IMP_OSD_CreateGroup(0);
    frames("CreateGroup", 1);
    if (jobs == n)
        FAIL("CreateGroup does not try the IPU again");

    /* /dev/ipu cannot be opened (closed with the last group first) */
    for (i = 0; i <= COVERS; i++)
        IMP_OSD_UnRegisterRgn(rgn[i], 0);
    IMP_OSD_DestroyGroup(0);
    if (fd_open)
        FAIL("/dev/ipu still open without a group");
    open_fail = 1;
    IMP_OSD_CreateGroup(0);
    IMP_OSD_Start(0);
    for (i = 0; i <= COVERS; i++) {
        g.layer = i < COVERS ? i : 3;
        IMP_OSD_RegisterRgn(rgn[i], 0, &g);
    }
    warnings_logged = 0;
    frames("no /dev/ipu", 300);
    if (warnings_logged != 1)
        FAIL("no /dev/ipu: %d warnings for 300 pictures", warnings_logged);
    open_fail = 0;
    recovered("no /dev/ipu", 51);

    /* no bus address: the CPU can still do it */
    for (i = 0; i < 5; i++)
        if (!run(0, 1))
            FAIL("no bus address: a mask is missing");
#if !T23_FAMILY
    /* no CPU address: the IPU can do it; without both an error, once */
    errors_logged = 0;
    if (!run(PHYS, 0) || errors_logged)
        FAIL("no CPU address: mask missing or reported (%d)", errors_logged);
    job_fail = 5;
    for (i = 0; i < 2; i++)
        (void)run(PHYS, 0);
    if (errors_logged != COVERS)
        FAIL("nothing can draw the masks: %d errors for %d masks", errors_logged, COVERS);
    job_fail = 0;
    frames("CPU address back", 2);
#endif
    translucent();
done:
    if (failures) {
        fprintf(stderr, "osd mask ipu: %d failures\n", failures);
        return 1;
    }
    printf("osd mask ipu%s: masks in every picture, %d jobs, %d opens\n", off ? " (off)" : "", jobs, opens);
    return 0;
}
