/*
 * T41 / T40: a buffer the driver reports as done although the ISP never wrote
 * it reaches no reader (#2470).  openimp_p1.c against a model of the T41
 * frame-done handler: the buffer the MSCA reports and every buffer queued
 * before it go to the done list with one time stamp (frame_chan_event).  On the
 * camera (T41, sc5336) this gave a green first frame in 44 of 60 channel
 * restarts, and green third / fourth frames in 42.
 */
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <time.h>
#define ioctl test_ioctl
#define clock_gettime test_clock
static int test_ioctl(int fd, unsigned long command, ...);
static int test_clock(clockid_t id, struct timespec *t);
#include "../../src/t40/openimp_p1.c"
#undef ioctl
#undef clock_gettime

#define T 40000
#define W 128
#define H 72                            /* ALIGN16 = 80: the chroma is behind row 80 */
#define SIZE (W * 80 * 3 / 2)
#define FD 40

static int64_t vt = 1000000;
static int queued[8], nq, done[16], nd, irqs, skips, noskip_row, bufs, failures;
static int64_t stamp[8];
static uint32_t skip_mask;              /* bit n: the n-th frame end after STREAMON skips a buffer */
static unsigned char *mem[8];
static uint32_t off_in, off_out;        /* DQBUFs / QBUFs */

static int test_clock(clockid_t id, struct timespec *t)
{
    (void)id;
    t->tv_sec = vt / 1000000;
    t->tv_nsec = vt % 1000000 * 1000;
    return 0;
}

static void isp_write(int b)
{
    int r;

    for (r = 0; r < H; r++)
        memset(mem[b] + r * W, 100, W);
    for (r = 0; r < H / 2 - noskip_row; r++)
        memset(mem[b] + W * 80 + r * W, 120, W);
}

static void frame_end(void)
{
    int n = 1, i;

    vt = (vt / T + 1) * T;
    if (irqs < 32 && (skip_mask >> irqs & 1u) && nq >= 2) {
        n = 2;
        skips++;
    }
    irqs++;
    if (!nq)
        return;
    isp_write(queued[n - 1]);
    for (i = 0; i < n; i++) {
        done[nd++] = queued[i];
        stamp[queued[i]] = vt;
    }
    for (i = n; i < nq; i++)
        queued[i - n] = queued[i];
    nq -= n;
}

static int test_ioctl(int fd, unsigned long command, ...)
{
    uint32_t *w;
    va_list a;
    int i;

    va_start(a, command); w = va_arg(a, uint32_t *); va_end(a);
    if (fd != FD)
        return 0;
    if (command == TISP_VIDIOC_SET_FRAME_FORMAT) {
        ((struct tisp_frame_format *)w)->pix.sizeimage = SIZE;
    } else if (command == TISP_VIDIOC_STREAMON) {
        irqs = 0;
    } else if (command == TISP_VIDIOC_STREAMOFF) {
        nq = nd = 0;
    } else if (command == TISP_VIDIOC_QBUF) {
        queued[nq++] = (int)w[0];
        off_out++;
    } else if (command == TISP_VIDIOC_DQBUF) {
        for (i = 0; i < 4 && !nd; i++)
            frame_end();
        if (!nd) {
            errno = EAGAIN;
            return -1;
        }
        w[0] = (uint32_t)done[0];
        w[5] = (uint32_t)(stamp[done[0]] / 1000000);
        w[6] = (uint32_t)(stamp[done[0]] % 1000000);
        for (i = 1; i < nd; i++)
            done[i - 1] = done[i];
        nd--;
        off_in++;
        vt += 4000;                     /* the reader wakes up; more than the young-buffer limit of T40 */
    }
    return 0;
}

int openimp_log_level, openimp_tp_cache_live, openimp_tp_mode_v, openimp_tp_ispmid_v;
volatile uint32_t openimp_video_drop_frames;
int openimp_video_drop_set(void (*cb)(void)) { (void)cb; return 0; }
void imp_log_emit(int prio, const char *tag, const char *fmt, ...) { (void)prio; (void)tag; (void)fmt; }
int OpenIMP_P2_DMAState(uint32_t *b, uint32_t *u) { (void)b; (void)u; return 0; }
void *IMP_MemPool_GetById(int id) { (void)id; return NULL; }
int openimp_t31_ivs_source_active(int fs_chn) { (void)fs_chn; return 0; }
void openimp_t31_ivs_capture(int fs_chn, const void *frame) { (void)fs_chn; (void)frame; }
int64_t OpenIMP_P0_TimeStampBase(void) { return 0; }
int64_t OpenIMP_P0_NormalizeMonotonicTimeStamp(uint64_t t) { return (int64_t)t; }
int DMA_AllocDescriptor(IMPDMABufferInfo *i, int sz, const char *t)
{
    (void)t;
    if (!mem[bufs % 8] && posix_memalign((void **)&mem[bufs % 8], 4096, (size_t)sz))
        abort();
    i->virt_addr = (uint32_t)(uintptr_t)mem[bufs % 8];
    i->phys_addr = 0x6000000u + 0x100000u * (uint32_t)(bufs % 8);
    bufs++;
    return 0;
}
int DMA_AllocDescriptorTop(IMPDMABufferInfo *i, int sz, const char *t) { return DMA_AllocDescriptor(i, sz, t); }
int DMA_FreePhys(uint32_t p) { (void)p; return 0; }
int DMA_RmemFlushCache(void *v, uint32_t s, int d) { (void)v; (void)s; (void)d; return 0; }
int OpenIMP_P2_DMARegion(uint32_t *b, uint32_t *s, void **m) { *b = 0x6000000; *s = 0x1000000; *m = mem; return 0; }
int64_t IMP_System_GetTimeStamp(void) { return 1; }
int OpenIMP_T41_IvdcFsDirect(int channel) { (void)channel; return 0; }

#define CHECK(c, ...) do { if (!(c) && failures++ < 12) { fprintf(stderr, "FAIL %d: ", __LINE__); \
                           fprintf(stderr, __VA_ARGS__); fputc('\n', stderr); } } while (0)

/* one channel start, n frames; the empty ones */
static int run(uint32_t skip, int n, int *first_irq)
{
    int i, empty = 0;

    skip_mask = skip;
    skips = bufs = nq = nd = 0;
    CHECK(IMP_FrameSource_EnableChn(0) == 0, "EnableChn");
    for (i = 0; i < n; i++) {
        IMPFrameInfo *f = NULL;
        const unsigned char *p;
        int rc = p1_get_frame_attempts(0, &f, 1000);

        CHECK(rc == 0 && f, "skip 0x%x: no frame %d", skip, i);
        if (rc || !f)
            break;
        p = (const unsigned char *)(uintptr_t)f->virAddr;
        if (p[0] != 100 || p[W * 80] != 120)
            empty++;
        if (!i)
            *first_irq = irqs;
        IMP_FrameSource_ReleaseFrame(0, f);
    }
    IMP_FrameSource_DisableChn(0);
    return empty;
}

int main(void)
{
    static const uint32_t pattern[] = { 0x1, 0x5, 0x3, 0x7, 0x2, 0xa, 0xff };
    struct openimp_fs_channel *f = &p1.channels[0];
    unsigned i;
    int first = 0, vbs;

    setenv("OPENIMP_3A_FEED", "0", 1);
    setenv("OPENIMP_FALLBACK_FRAME", "0", 1);
    prepare_p1();
    f->fd = FD;
    f->created = 1;
    f->attr.picWidth = W;
    f->attr.picHeight = H;
    f->attr.pixFmt = (int32_t)TISP_PIX_FMT_NV12_ENUM;
    f->attr.outFrmRateNum = 25;
    f->attr.outFrmRateDen = 1;

    for (vbs = 2; vbs <= 3; vbs++) {
        f->attr.nrVBs = vbs;
        CHECK(run(0, 8, &first) == 0, "%d buffers, no skip: an empty frame", vbs);
        CHECK(first == 1, "%d buffers, no skip: first frame after %d frame ends", vbs, first);
        CHECK(off_out >= off_in, "buffers lost: %u QBUF, %u DQBUF", off_out, off_in);
        for (i = 0; i < sizeof(pattern) / sizeof(pattern[0]); i++) {
            int e = run(pattern[i], 8, &first);

            CHECK(e == 0, "%d buffers, skip 0x%x: %d empty frames", vbs, pattern[i], e);
            CHECK(skips, "%d buffers, skip 0x%x: the model skipped nothing", vbs, pattern[i]);
            CHECK(first == 1, "%d buffers, skip 0x%x: first frame after %d frame ends", vbs, pattern[i], first);
        }
    }
    /* a layout in which the ISP leaves the last row alone: the stream still runs */
    noskip_row = 1;
    f->attr.nrVBs = 2;
    CHECK(run(0, 20, &first) == 0, "last row never written");
    CHECK(first <= 9, "last row never written: first frame after %d frame ends", first);
    if (failures)
        return 1;
#if defined(PLATFORM_T40)
    puts("t40 unwritten frame: ok");
#else
    puts("t41 unwritten frame: ok");
#endif
    return 0;
}
