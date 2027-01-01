/* T31 service APIs required by Raptor but not provided by the stock-driver
 * ISP/FrameSource seam.  Keep these implementations T31-only: the T40 build
 * has its own recovered service layer and older Thingino kernels retain their
 * existing vendor libraries. */

#include <errno.h>
#include <fcntl.h>
#include <pthread.h>
#include <stddef.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/mman.h>
#include <time.h>
#include <unistd.h>

#include "dma_alloc.h"
#include "imp_log_int.h"
#if !defined(PLATFORM_T23)
/* T23 has its own OSD ABI and implementation (src/t23/openimp_t23_osd.c) */
#include "openimp_t31_osd.h"
#endif

#if !defined(PLATFORM_T23)
#include "openimp_t31_osd_abi.h"
#include "openimp_t31_osd_draw.h"
#include "osd_ts_queue.h"
#include "t23/openimp_osd_clip.h"
#include "t23/openimp_osd_cover_cpu.h"
#include "t23/openimp_t23_osd_ipu.h"
#include "t23/openimp_osd_ipu_file.h"
#endif
#include "imp/imp_system.h"

/*
 * OSD groups. `group` is a caller-supplied index and every library in the set
 * rejects 4 and above. IMP_OSD_CreateGroup/Start/Stop open with
 * `slti v0,a0,4`; DestroyGroup uses the same constant against a saved copy of
 * the argument (T23 1.1.0 `0x9a9ec slti v0,s1,4`, because its log call clobbers
 * a0 first).
 *
 *   T31 1.1.6  0xc1cf8  slti v0,a0,4      T21 1.0.33  0x7ac08  slti v0,a0,4
 *   T31 1.1.1  0xa6b80  slti v0,a0,4      T23 1.1.0   0x9a690  slti v0,a0,4
 *   T40 1.0.2  0xa5250  slti v0,a0,4      T30 1.0.5   0xfd4e4  slti v0,a0,4
 *   T41 1.0.1  0xc1fac  slti v0,a0,4
 *
 * The region-to-group calls carry the same constant on their group argument:
 * IMP_OSD_RegisterRgn and SetGrpRgnAttr both do `slti a0,512` for the handle
 * and then `slti a1,4` for the group (T31 1.1.6 `0xc2bdc`, `0xc5390`).
 *
 * OpenIMP accepted 0..15 - four times the vendor's table - letting a caller
 * create and start groups the vendor can never have. Only group 0 is used
 * anywhere in this tree (tests/api_test.c:162), so nothing existing breaks.
 */
#define T31_OSD_GROUPS  4
#define T31_OSD_REGIONS 512

/*
 * T31's public H.264 stream is a CPU-owned Annex-B snapshot.  The AVPU writes
 * entropy data into rmem, but codec-t40.c must prepend headers and apply
 * emulation-prevention into stream_public_copy before GetStream returns it.
 * Consumers therefore cannot reconstruct the returned bytes from /dev/rmem.
 */
int OpenIMP_Encoder_StreamIsRmem(int channel)
{
    (void)channel;
    return 0;
}

#if !defined(PLATFORM_T23)
struct t31_osd_group {
    int created;
    int started;
};

struct t31_osd_bitmap {
    uint8_t *virt;
    uint32_t phys;
    uint32_t size;
    int pins;                   /* pictures being drawn from it, under osd_lock */
};

/* BITMAP: own copy of the 1-byte mask, as stock CreateRgn/SetRgnAttr/
 * UpdateRgnAttrData copy it (the caller may free its buffer after the call).
 * Never written after it was published; freed with the last reference. */
struct t31_osd_mask {
    int refs;                   /* under osd_lock */
    uint8_t data[];
};

struct t31_osd_region {
    int created;
    int busy;                   /* an API call prepares new contents */
    unsigned int gen;           /* changes with the attribute */
    unsigned int groups;        /* bit per group it is registered in (#2467) */
    unsigned int seq[T31_OSD_GROUPS];   /* order of registration (#2489) */
    IMPOSDRgnAttr attr;
    IMPOSDGrpRgnAttr group_attr[T31_OSD_GROUPS];
    /* PIC bitmaps live in rmem, written back once per update: the IPU reads
     * them in place, so a frame costs no copy and no cache flush. Updates
     * go to the inactive buffer and swap under osd_lock. */
    struct t31_osd_bitmap bitmap[2];
    int active;                 /* bitmap[] drawn, -1 = none */
    int last;                   /* bitmap[] written last, -1 = none */
    uint32_t cover_word;        /* A,Y,U,V for COVER/LINE/RECT regions */
    struct t31_osd_mask *mask;  /* BITMAP, NULL = nothing to draw */
    unsigned int cover_out;     /* bit per group: t31_osd_cover_note() reported it */
    OsdTsQueue *ts;             /* SetRgnAttrWithTimestamp, items: struct t31_osd_ts; NULL: never used */
};

struct t31_osd_ts {
    IMPOSDRgnAttr attr;
    uint32_t cover_word;
};

/*
 * Locks (#2457).  osd_lock guards the tables below for a few microseconds:
 * nobody holds it across an ioctl, a cache flush, a bitmap copy or a sleep.
 * A picture is drawn from a snapshot of its regions taken in one go, so a
 * region change is in a picture completely or not at all.  What the snapshot
 * points to stays: rmem bitmaps are pinned, masks are counted.  An API call
 * that replaces the contents of a region marks it busy, prepares them without
 * the lock and swaps them in; until then the old contents are drawn.
 * osd_idle: a picture or a busy call ended.
 * osd_ipu_lock guards the /dev/ipu state, not the jobs (the kernel driver runs
 * one at a time).  The two locks are never held together.
 */
static pthread_mutex_t osd_lock = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t osd_idle = PTHREAD_COND_INITIALIZER;
static struct t31_osd_group osd_groups[T31_OSD_GROUPS];
static struct t31_osd_region osd_regions[T31_OSD_REGIONS];
static int osd_region_top;      /* highest handle used so far + 1 */
static unsigned int osd_region_gen;
static unsigned int osd_reg_seq;        /* registrations so far */
static int osd_pool_size;

/* A picture being drawn; two threads never draw into the same one. */
struct osd_job {
    struct osd_job *next;
    uint32_t phys, virt;
    uint64_t ts;                /* time stamp of the picture, 0 none */
};
static struct osd_job *osd_jobs;

/* One shown region of the picture's group, as it was when the picture came. */
struct osd_snap {
    int handle, group;
    unsigned int gen;
    IMPOSDRgnAttr attr;
    IMPOSDGrpRgnAttr group_attr;
    unsigned int seq;
    uint32_t cover_word;
    int cover_out;
    int active;                 /* pinned bitmap[], -1 = none */
    const uint8_t *bitmap_virt;
    uint32_t bitmap_phys;
    struct t31_osd_mask *mask;  /* counted */
    struct t23_osd_box box;     /* PIC / COVER: inside the frame */
    int order, cpu_order;       /* [k]: index of the k-th region to draw */
};
#define OSD_SNAP_STACK 8
static struct osd_snap osd_snap_spare[T31_OSD_REGIONS];  /* without heap memory only */
static pthread_mutex_t osd_snap_spare_lock = PTHREAD_MUTEX_INITIALIZER;

#endif /* !PLATFORM_T23 */

#if !defined(PLATFORM_T23)
/* OSD helpers; T23 has its own OSD (src/t23/openimp_t23_osd.c). */
static int t31_fail(int error)
{
    errno = error;
    return -1;
}

static int valid_osd_group(int group)
{
    return group >= 0 && group < T31_OSD_GROUPS;
}

static int valid_osd_region(IMPRgnHandle handle)
{
    return handle >= 0 && handle < T31_OSD_REGIONS;
}

/* ---- IPU backend (default on, OPENIMP_T31_OSD=0 disables) ------------- */

#define T31_IPU_START            0x2000496aUL   /* _IO('I', 106) */
#define T31_IPU_FMT_BGRA_8888    5u
#define T31_IPU_FMT_NV12         0x18u

struct t31_ipu_osd_ch {
    uint32_t fmt, para, bak_argb, pos_x, pos_y, src_w, src_h, buf_p;
};

struct t31_ipu_param {
    uint32_t cmd, bg_w, bg_h, bg_fmt, bg_buf_p, out_fmt;
    struct t31_ipu_osd_ch ch[4];
};
_Static_assert(sizeof(struct t31_ipu_param) == 0x98, "jz_ipu_v13 struct ipu_param");

static pthread_mutex_t osd_ipu_lock = PTHREAD_MUTEX_INITIALIZER;
static struct t23_osd_ipu osd_ipu = T23_OSD_IPU_INIT;   /* under osd_ipu_lock */
static int osd_backend_state;       /* 0 unknown, 1 on, -1 off (environment) */

static int t31_osd_backend_enabled(void)
{
    int state = __atomic_load_n(&osd_backend_state, __ATOMIC_RELAXED);

    if (state == 0) {
        const char *v = getenv("OPENIMP_T31_OSD");

        state = v && v[0] == '0' && v[1] == '\0' ? -1 : 1;
        __atomic_store_n(&osd_backend_state, state, __ATOMIC_RELAXED);
        if (state > 0)
            IMP_LOG_INFO("OSD", "T31 IPU OSD backend enabled (OPENIMP_T31_OSD=0 disables it)");
        else
            IMP_LOG_INFO("OSD", "T31 IPU OSD backend disabled by OPENIMP_T31_OSD=0: no pictures, covers are drawn by the CPU");
    }
    return state > 0;
}

static void t31_ipu_log_event(int ev, int err)
{
    if (ev == T23_OSD_IPU_WENT_DOWN)
        IMP_LOG(LOG_WARNING, "OSD", "T31 IPU OSD: /dev/ipu not usable (errno=%d %s): covers are drawn by the CPU, "
                "pictures are missing; trying again every %d to %d frames", err, strerror(err),
                T23_OSD_IPU_RETRY_FRAMES, T23_OSD_IPU_RETRY_MAX);
    else if (ev == T23_OSD_IPU_CAME_BACK)
        IMP_LOG(LOG_NOTICE, "OSD", "T31 IPU OSD: /dev/ipu works again");
}

static int t31_osd_rect_size(const IMPOSDRgnAttr *attr, uint32_t *w, uint32_t *h)
{
    /* 64-bit: corner coordinates near INT_MIN/INT_MAX must not wrap into a
     * plausible size and then size a copy */
    long long rw = (long long)attr->rect.p1.x - attr->rect.p0.x + 1;
    long long rh = (long long)attr->rect.p1.y - attr->rect.p0.y + 1;

    if (rw <= 0 || rh <= 0 || rw > 4096 || rh > 4096)
        return -1;
    *w = (uint32_t)rw;
    *h = (uint32_t)rh;
    return 0;
}

/* Stock libimp colour word for COVER (Y without the +16 offset). */
static uint32_t t31_osd_cover_word(uint32_t argb)
{
    int r = (int)(argb >> 16) & 255, g = (int)(argb >> 8) & 255, b = (int)argb & 255;
    int y = (66 * r + 129 * g + 25 * b + 128) >> 8;
    int u = ((-38 * r - 74 * g + 112 * b + 128) >> 8) + 128;
    int v = ((112 * r - 94 * g - 18 * b + 128) >> 8) + 128;

    return (argb & 0xff000000u) | (uint32_t)(y & 255) << 16 |
           (uint32_t)(u & 255) << 8 | (uint32_t)(v & 255);
}

/* New contents of a region, prepared without osd_lock. */
struct t31_osd_contents {
    IMPOSDRgnAttr attr;
    uint32_t cover_word;
    int active;
    struct t31_osd_mask *mask;
};

/* Called with osd_lock held. */
static void t31_osd_mask_put(struct t31_osd_mask *m)
{
    if (m && --m->refs == 0)
        free(m);
}

/* Copy the BITMAP mask (w*h bytes). */
static struct t31_osd_mask *t31_osd_load_mask(const IMPOSDRgnAttr *attr)
{
    struct t31_osd_mask *m;
    uint32_t w, h;

    if (!attr->data.bitmapData || t31_osd_rect_size(attr, &w, &h) != 0)
        return NULL;
    m = malloc(sizeof(*m) + (size_t)w * h);
    if (!m) {
        IMP_LOG(LOG_WARNING, "OSD", "no memory for a %ux%u OSD bitmap", w, h);
        return NULL;
    }
    m->refs = 1;
    memcpy(m->data, attr->data.bitmapData, (size_t)w * h);
    return m;
}

static int t31_osd_is_pic(const IMPOSDRgnAttr *attr)
{
    return attr->type == OSD_REG_PIC || attr->type == OSD_REG_PIC_RMEM;
}

/* Prepare what c->attr shows.  The caller marked the region busy, so its
 * inactive bitmap belongs to this thread; no lock is held. */
static void t31_osd_load_region(struct t31_osd_region *r, struct t31_osd_contents *c)
{
    uint32_t w, h, size;
    struct t31_osd_bitmap *b;
    int next;

    c->cover_word = 0;
    c->mask = NULL;
    /* Until a bitmap matching the current rect is loaded, draw nothing: the
     * old one may be smaller than the new rect. */
    c->active = -1;
    if (c->attr.type == OSD_REG_COVER) {
        c->cover_word = t31_osd_cover_word(c->attr.data.coverData.color);
        return;
    }
    if (c->attr.type == OSD_REG_LINE || c->attr.type == OSD_REG_RECT) {
        c->cover_word = t31_osd_cover_word(c->attr.data.lineRectData.color);
        return;
    }
    if (c->attr.type == OSD_REG_BITMAP) {
        c->mask = t31_osd_load_mask(&c->attr);
        return;
    }
    if (!t31_osd_is_pic(&c->attr) ||
        c->attr.fmt != T31_OSD_PIX_BGRA || !c->attr.data.picData.pData ||
        t31_osd_rect_size(&c->attr, &w, &h) != 0 || !t31_osd_backend_enabled())
        return;
    size = w * h * 4u;
    next = r->last == 0 ? 1 : 0;
    b = &r->bitmap[next];
    if (b->size < size) {
        IMPDMABufferInfo info;

        if (b->phys)
            DMA_FreePhys(b->phys);
        memset(b, 0, sizeof(*b));
        memset(&info, 0, sizeof(info));
#if defined(PLATFORM_T21)
        /* T20/T21: the FrameSource pools share the reserved arena and are
         * re-created at its bottom on every DisableChn/EnableChn; keep the
         * long-lived bitmaps at the top, as the stock OSD pool is
         * allocated once at start-up. */
        if (DMA_AllocDescriptorTop(&info, (int)size, "osd-bitmap") != 0 ||
#else
        if (DMA_AllocDescriptor(&info, (int)size, "osd-bitmap") != 0 ||
#endif
            !info.virt_addr || !info.phys_addr) {
            IMP_LOG(LOG_WARNING, "OSD", "no rmem for a %ux%u OSD bitmap", w, h);
            return;
        }
        b->virt = (uint8_t *)(uintptr_t)info.virt_addr;
        b->phys = info.phys_addr;
        b->size = size;
    }
    memcpy(b->virt, c->attr.data.picData.pData, size);
    DMA_RmemFlushCache(b->virt, size, 1 /* write back */);
    c->active = next;
}

static void t31_osd_free_bitmaps(struct t31_osd_bitmap *b)
{
    for (int i = 0; i < 2; i++)
        if (b[i].phys)
            DMA_FreePhys(b[i].phys);
}

/* Swap the contents in.  Called with osd_lock held. */
static void t31_osd_commit(struct t31_osd_region *r, const struct t31_osd_contents *c)
{
    r->attr = c->attr;
    r->cover_word = c->cover_word;
    r->active = c->active;
    if (c->active >= 0)
        r->last = c->active;
    t31_osd_mask_put(r->mask);
    r->mask = c->mask;
    r->cover_out = 0;
    r->gen = ++osd_region_gen;
    r->busy = 0;
    pthread_cond_broadcast(&osd_idle);
}

/* New attribute (or only new data) of a created region.  The lock is not held
 * while a bitmap is copied; a second bitmap update of the same region within
 * one picture waits until that picture is drawn. */
static int t31_osd_update(IMPRgnHandle handle, const IMPOSDRgnAttr *attr, const IMPOSDRgnAttrData *data)
{
    struct t31_osd_region *r = &osd_regions[handle];
    struct t31_osd_contents c;

    pthread_mutex_lock(&osd_lock);
    while (r->created && r->busy)
        pthread_cond_wait(&osd_idle, &osd_lock);
    if (!r->created) {
        pthread_mutex_unlock(&osd_lock);
        return t31_fail(ENOENT);
    }
    r->busy = 1;                /* nobody destroys it now */
    if (attr)
        c.attr = *attr;
    else {
        c.attr = r->attr;
        c.attr.data = *data;
    }
    while (t31_osd_is_pic(&c.attr) && r->bitmap[r->last == 0 ? 1 : 0].pins)
        pthread_cond_wait(&osd_idle, &osd_lock);
    pthread_mutex_unlock(&osd_lock);

    t31_osd_load_region(r, &c);

    pthread_mutex_lock(&osd_lock);
    t31_osd_commit(r, &c);
    pthread_mutex_unlock(&osd_lock);
    return 0;
}

/*
 * A shown cover is a privacy mask: when it is not in the picture the
 * application gets one warning (why != NULL), again after it was drawn in
 * between or its attribute was set (#2447): LOG_WARNING outside the picture,
 * LOG_ERR when it is in the picture and nothing could draw it (#2452).
 */
static void t31_osd_cover_note(struct osd_snap *r, int prio, const char *why, uint32_t w, uint32_t h)
{
    static unsigned int notes;

    struct t31_osd_region *now = &osd_regions[r->handle];
    int report;

    if (r->cover_out == (why != NULL))
        return;
    r->cover_out = why != NULL;
    pthread_mutex_lock(&osd_lock);
    /* the attribute set meanwhile: the next picture tells */
    report = now->created && now->gen == r->gen && (now->cover_out >> r->group & 1u) != (unsigned int)r->cover_out;
    if (report)
        now->cover_out ^= 1u << r->group;
    report = report && why && (notes++ < 64u || notes % 1000u == 0u);
    pthread_mutex_unlock(&osd_lock);
    if (report)
        IMP_LOG(prio, "OSD", "group %d region %d: cover (%d,%d)-(%d,%d) not drawn, %s (frame %ux%u)",
                r->group, r->handle, r->attr.rect.p0.x, r->attr.rect.p0.y, r->attr.rect.p1.x,
                r->attr.rect.p1.y, why, w, h);
}

/* The IPU did not draw this cover (#2452): the CPU does, r->box is inside the
 * picture.  Cache work as for the LINE/RECT/BITMAP band below: the ISP wrote
 * the picture, the encoder and the next IPU job read memory. */
static void t31_osd_cover_cpu(struct osd_snap *r, uint32_t virt, uint32_t pitch, uint32_t bg_h,
                              uint32_t width, uint32_t height)
{
    const struct t23_osd_box *b = &r->box;
    const IMPOSDGrpRgnAttr *g = &r->group_attr;
    uint32_t alpha = osd_cover_alpha(r->cover_word, g->gAlphaEn > 0, (uint32_t)g->fgAlhpa);
    uint8_t *y = (uint8_t *)(uintptr_t)virt, *uv = y + pitch * bg_h;
    uint32_t y0 = (uint32_t)b->y0, y1 = (uint32_t)b->y1 + 1u;

    if (!virt) {
        t31_osd_cover_note(r, LOG_ERR, "the IPU failed and the picture has no CPU address", width, height);
        return;
    }
    if (!alpha)
        return;
    DMA_RmemFlushCache(y + y0 * pitch, (y1 - y0) * pitch, 0 /* write back + invalidate */);
    DMA_RmemFlushCache(uv + y0 / 2u * pitch, ((y1 + 1u) / 2u - y0 / 2u) * pitch, 0);
    osd_cover_fill(y, uv, pitch, b, r->cover_word, alpha);
    DMA_RmemFlushCache(y + y0 * pitch, (y1 - y0) * pitch, 1 /* write back */);
    DMA_RmemFlushCache(uv + y0 / 2u * pitch, ((y1 + 1u) / 2u - y0 / 2u) * pitch, 1);
}

/* Draw one LINE/RECT/BITMAP region into the frame like stock libimp: opaque,
 * on the CPU, LINE/RECT scaled, offPos added, clipped. Needs fmt MONOWHITE for LINE/RECT. */
static void t31_osd_draw_cpu(struct osd_canvas *cv, const struct osd_snap *r)
{
    const IMPOSDRgnAttr *a = &r->attr;
    const IMPOSDGrpRgnAttr *g = &r->group_attr;

    switch (a->type) {
    case OSD_REG_LINE:
    case OSD_REG_RECT:
        /* stock osd_draw_line (T20 3.12.0 0x7f7a4, T21 1.0.33 0x78828, T30
         * 1.0.5 0xfb408, T31 1.1.6 0xbf094): end points and corners are
         * trunc(p * scale), then offPos; scale 0 is 1.0 as on the T23 (#2722) */
        if (a->fmt == T31_OSD_PIX_MONOWHITE)
            (a->type == OSD_REG_LINE ? osd_draw_line : osd_draw_rect)(
                cv, t23_osd_mul(a->rect.p0.x, g->scalex, 0), t23_osd_mul(a->rect.p0.y, g->scaley, 0),
                t23_osd_mul(a->rect.p1.x, g->scalex, 0), t23_osd_mul(a->rect.p1.y, g->scaley, 0),
                a->data.lineRectData.linewidth, r->cover_word, g->offPos.x, g->offPos.y);
        break;
    case OSD_REG_BITMAP: {
        uint32_t bw, bh;

        /* the copy matches the rect: SetRgnAttr reloads it */
        if (r->mask && t31_osd_rect_size(a, &bw, &bh) == 0)
            osd_draw_bitmap(cv, r->mask->data, a->rect.p0.x, a->rect.p0.y,
                            bw, bh, g->offPos.x, g->offPos.y);
        break;
    }
    default:
        break;
    }
}

/*
 * T21: the first IPU blend after an idle gap (on-demand JPEG channel wake)
 * writes nothing into the frame; later blends do (proven on device, stock
 * driver too).  For the first OSD_RETRY_WINDOW applies after such a gap one
 * glyph pixel plus the row of the first PIC region of each IPU pass is read
 * (cache invalidated) before and after the op; if memory did not change the
 * op is repeated (OSD_RETRY_MAX times).  If it still did not take, the apply
 * returns -1 so a JPEG caller can drop the frame instead of handing out a
 * snapshot without overlay.  A caller passing OPENIMP_T31_OSD_NO_RETRY (the
 * video encoder path, #873) gets the probe and the -1 but no repeat: every
 * repeat after the gap is one more 100 ms kernel IPU timeout, and the video
 * picture is encoded either way.  OPENIMP_OSD_RETRY=0 disables, =1 forces on;
 * default on for T21 only.  OPENIMP_OSD_RETRY_IDLE_MS (1000) is the gap.
 */
#define OSD_RETRY_WINDOW_MS 3000   /* verify this long after an idle gap */
#define OSD_RETRY_MAX    3

static int osd_retry_cfg = -1;          /* -1 unread, 0 off, 1 on */
static int osd_retry_idle_ms = 1000;
static int osd_retry_win_ms = OSD_RETRY_WINDOW_MS;
static double osd_retry_last, osd_retry_open;
static unsigned int osd_retry_ops;
static int osd_retry_done;     /* a probe saw the IPU write: window closed */

struct osd_probe {
    const uint8_t *row;
    uint32_t w, px, before_sum, before_px;
};

static double osd_mono_now(void)
{
    struct timespec ts;

    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (double)ts.tv_sec + ts.tv_nsec / 1e9;
}

/* Called with osd_ipu_lock held; 1 = verify the jobs of this picture. */
static int osd_retry_tick(void)
{
    double now;

    if (osd_retry_cfg < 0) {
        const char *v = getenv("OPENIMP_OSD_RETRY");
        const char *g = getenv("OPENIMP_OSD_RETRY_IDLE_MS");
#if defined(PLATFORM_T21)
        osd_retry_cfg = v && *v ? atoi(v) != 0 : 1;
#else
        osd_retry_cfg = v && *v ? atoi(v) != 0 : 0;
#endif
        if (g && *g)
            osd_retry_idle_ms = atoi(g);
        g = getenv("OPENIMP_OSD_RETRY_WINDOW_MS");
        if (g && *g)
            osd_retry_win_ms = atoi(g);
    }
    if (!osd_retry_cfg)
        return 0;
    now = osd_mono_now();
    if (osd_retry_last == 0.0 || (now - osd_retry_last) * 1000.0 >= osd_retry_idle_ms) {
        osd_retry_open = now;
        osd_retry_ops = 0;
        osd_retry_done = 0;
    }
    osd_retry_last = now;
    return !osd_retry_done && (now - osd_retry_open) * 1000.0 < osd_retry_win_ms;
}

static uint32_t osd_probe_sum(const uint8_t *row, uint32_t n)
{
    uint32_t sum = 0, i;

    for (i = 0; i < n; i++)
        sum += row[i];
    return sum;
}

/* Arm a probe on the strongest-alpha pixel of the first PIC region. */
static int osd_probe_begin(struct osd_probe *pr, const struct osd_snap *r,
                           uint32_t virt, uint32_t width, uint32_t height)
{
    uint32_t rw = 0, rh = 0, x, y, bx = 0, by = 0, amax = 0;
    const uint8_t *bm;

    if (!t31_osd_is_pic(&r->attr) ||
        r->active < 0 || !(bm = r->bitmap_virt) || !virt ||
        t31_osd_rect_size(&r->attr, &rw, &rh) != 0 || !rw || !rh)
        return 0;
    for (y = 0; y < rh; y++)
        for (x = 0; x < rw; x++) {
            uint32_t a = bm[(y * rw + x) * 4u + 3u];

            if (a > amax) { amax = a; bx = x; by = y; }
        }
    if (amax < 128u || (uint32_t)r->attr.rect.p0.y + by >= height)
        return 0;
    pr->row = (const uint8_t *)(uintptr_t)(virt +
              ((uint32_t)r->attr.rect.p0.y + by) * width +
              (uint32_t)r->attr.rect.p0.x);
    pr->w = rw;
    pr->px = bx;
    DMA_RmemFlushCache((void *)pr->row, rw, 2 /* invalidate */);
    pr->before_sum = osd_probe_sum(pr->row, rw);
    pr->before_px = pr->row[bx];
    return 1;
}

/* 1 when the IPU op changed the probed row/pixel. */
static int osd_probe_changed(const struct osd_probe *pr)
{
    DMA_RmemFlushCache((void *)pr->row, pr->w, 2);
    return osd_probe_sum(pr->row, pr->w) != pr->before_sum ||
           pr->row[pr->px] != pr->before_px;
}

/* Called with osd_lock held. */
static int osd_rgn_shown(const struct t31_osd_region *r, int group)
{
    return r->created && (r->groups >> group & 1u) && r->group_attr[group].show;
}

static unsigned int osd_count(unsigned int *n)
{
    return __atomic_fetch_add(n, 1u, __ATOMIC_RELAXED);
}

static void osd_snap_free(struct osd_snap *snap, const struct osd_snap *few)
{
    if (snap == osd_snap_spare)
        pthread_mutex_unlock(&osd_snap_spare_lock);
    else if (snap != few)
        free(snap);
}

/* Called with osd_lock held. */
static void t31_osd_ts_free(struct t31_osd_region *r)
{
    while (r->ts && r->ts->count)
        free(osd_ts_drop(r->ts));
    free(r->ts);
    r->ts = NULL;
}

/* Copy the shown regions of the group, all at one moment, in the order of
 * their registration (vendor: RegisterRgn appends to the list of the group,
 * SetGrpRgnAttr sorts it by layer; regions of one layer are drawn in that
 * order, #2489) and keep what they point to.  Returns their number; 0 = nothing to draw, no job. */
static int osd_job_begin(int group, struct osd_job *job, struct osd_snap *few, struct osd_snap **out)
{
    struct osd_snap *snap = few;
    int cap = OSD_SNAP_STACK, i, n;

    pthread_mutex_lock(&osd_lock);
    for (;;) {
        const struct osd_job *other;

        n = 0;
        if (osd_groups[group].created && osd_groups[group].started)
            for (i = 0; i < osd_region_top; i++)
                n += osd_rgn_shown(&osd_regions[i], group);
        if (!n) {
            pthread_mutex_unlock(&osd_lock);
            osd_snap_free(snap, few);
            return 0;
        }
        /* The same picture for two channels: one after the other.  The CPU
         * writes whole cache lines and would put back what the IPU covered. */
        for (other = osd_jobs; other; other = other->next)
            if ((job->phys && other->phys == job->phys) || (job->virt && other->virt == job->virt))
                break;
        if (other) {
            pthread_cond_wait(&osd_idle, &osd_lock);
            continue;
        }
        if (n <= cap)
            break;
        pthread_mutex_unlock(&osd_lock);
        osd_snap_free(snap, few);
        cap = n;
        snap = malloc((size_t)cap * sizeof(*snap));
        if (!snap) {            /* a privacy mask must not depend on the heap */
            pthread_mutex_lock(&osd_snap_spare_lock);
            snap = osd_snap_spare;
            cap = T31_OSD_REGIONS;
        }
        pthread_mutex_lock(&osd_lock);
    }
    for (i = 0, n = 0; i < osd_region_top; i++) {
        struct t31_osd_region *r = &osd_regions[i];
        struct osd_snap *c;
        void *item;
        int j, pick;

        if (!osd_rgn_shown(r, group))
            continue;
        pick = osd_ts_pick(r->ts, job->ts, free, &item);
        if (pick == OSD_TS_HIDE)
            continue;
        for (j = n; j > 0 && (int)(snap[j - 1].seq - r->seq[group]) > 0; j--)
            snap[j] = snap[j - 1];
        c = &snap[j];
        n++;
        c->seq = r->seq[group];
        c->handle = i;
        c->group = group;
        c->gen = r->gen;
        c->attr = r->attr;
        c->group_attr = r->group_attr[group];
        c->cover_word = r->cover_word;
        c->cover_out = r->cover_out >> group & 1u;
        c->active = r->active;
        c->bitmap_virt = NULL;
        c->bitmap_phys = 0;
        if (pick == OSD_TS_ITEM) {  /* LINE / RECT / COVER: nothing to pin */
            c->attr = ((const struct t31_osd_ts *)item)->attr;
            c->cover_word = ((const struct t31_osd_ts *)item)->cover_word;
            c->active = -1;
            c->mask = NULL;
            continue;
        }
        if (r->active >= 0) {
            c->bitmap_virt = r->bitmap[r->active].virt;
            c->bitmap_phys = r->bitmap[r->active].phys;
            r->bitmap[r->active].pins++;
        }
        c->mask = r->mask;
        if (r->mask)
            r->mask->refs++;
    }
    if (!n) {                   /* their time has not come */
        pthread_mutex_unlock(&osd_lock);
        osd_snap_free(snap, few);
        return 0;
    }
    job->next = osd_jobs;
    osd_jobs = job;
    pthread_mutex_unlock(&osd_lock);
    *out = snap;
    return n;
}

static void osd_job_end(struct osd_job *job, const struct osd_snap *snap, int n)
{
    struct osd_job **at;
    int i;

    pthread_mutex_lock(&osd_lock);
    for (i = 0; i < n; i++) {
        /* a pinned region is not destroyed: the handle is still the same */
        if (snap[i].active >= 0)
            osd_regions[snap[i].handle].bitmap[snap[i].active].pins--;
        t31_osd_mask_put(snap[i].mask);
    }
    for (at = &osd_jobs; *at != job; at = &(*at)->next)
        ;
    *at = job->next;
    pthread_cond_broadcast(&osd_idle);
    pthread_mutex_unlock(&osd_lock);
}

int openimp_t31_osd_apply(int group, void *frame)
{
    return openimp_t31_osd_apply_ex(group, frame, 0u);
}

int openimp_t31_osd_apply_ex(int group, void *frame, unsigned int flags)
{
    const uint8_t *fi = frame;
    uint32_t width, height, phys, virt, bg_h, fsize;
    struct t31_ipu_param p;
    struct osd_snap few[OSD_SNAP_STACK], *snap;
    struct osd_job job;
    uint32_t pitch;
    int total, count = 0, cpu_count = 0, i;
    int ipu_enabled, ipu_fd = -1, ev;
    int retry_active = 0;
    int result = 0;

    if (!frame || !valid_osd_group(group))
        return 0;
    /* LINE/RECT/BITMAP are drawn on the CPU; covers too while there is no IPU
     * (OPENIMP_T31_OSD=0, a failed /dev/ipu open, failed jobs, no bus address
     * of the picture; #2452).  Only pictures need it. */
    ipu_enabled = t31_osd_backend_enabled();
    memcpy(&width, fi + 0x08, 4);
    memcpy(&height, fi + 0x0c, 4);
    memcpy(&phys, fi + 0x18, 4);
    memcpy(&virt, fi + 0x1c, 4);
    memcpy(&fsize, fi + 0x14, 4);
    if (!width || !height)
        return 0;
    /* a width that is no multiple of 16 (a picture rotated to 1080 or 360,
     * #2447): the lines are ALIGN16(width) apart, as in the vendor */
    pitch = (width + 15u) & ~15u;
    bg_h = (height + 15u) & ~15u;

    job.phys = phys;
    job.virt = virt;
    memcpy(&job.ts, fi + offsetof(IMPFrameInfo, timeStamp), sizeof(job.ts));
    total = osd_job_begin(group, &job, few, &snap);
    if (!total)
        return 0;
    if ((!phys && !virt) || ((width & 15u) && fsize && fsize < pitch * bg_h + pitch * ((height + 1u) / 2u))) {
        for (i = 0; i < total; i++)
            if (snap[i].attr.type == OSD_REG_COVER)
                t31_osd_cover_note(&snap[i], LOG_ERR, phys || virt ? "line pitch not supported" : "no picture in memory",
                                   width, height);
        osd_job_end(&job, snap, total);
        osd_snap_free(snap, few);
        return 0;
    }
    for (i = 0; i < total; i++) {
        struct osd_snap *r = &snap[i];
        struct t23_osd_box b;
        uint32_t w, h;
        int j;

        if (r->attr.type == OSD_REG_LINE || r->attr.type == OSD_REG_RECT ||
            r->attr.type == OSD_REG_BITMAP) {
            /* CPU-drawn types, in layer order; bounds are clipped later */
            for (j = cpu_count; j > 0 && snap[snap[j - 1].cpu_order].group_attr.layer >
                                          r->group_attr.layer; j--)
                snap[j].cpu_order = snap[j - 1].cpu_order;
            snap[j].cpu_order = i;
            cpu_count++;
            continue;
        }
        b.x0 = r->attr.rect.p0.x;
        b.y0 = r->attr.rect.p0.y;
        b.x1 = r->attr.rect.p1.x;
        b.y1 = r->attr.rect.p1.y;
        if (r->attr.type == OSD_REG_COVER) {
            /* what of it is in the frame, corners in any order (#2447); this
             * IPU driver does not cut at the edges */
            if (osd_clip_box(&b, (int)width, (int)height) != 0) {
                t31_osd_cover_note(r, LOG_WARNING, "outside the frame", width, height);
                continue;
            }
            goto draw;
        }
        if (t31_osd_rect_size(&r->attr, &w, &h) != 0)
            continue;
        if (r->attr.rect.p0.x < 0 || r->attr.rect.p0.y < 0 ||
            (uint32_t)r->attr.rect.p0.x + w > width ||
            (uint32_t)r->attr.rect.p0.y + h > height) {
            /* Diagnostic: such a region is never drawn. Log the first few
             * and then every 1000th. */
            static unsigned int oob_count;
            unsigned int n = osd_count(&oob_count);

            if (n < 8u || n % 1000u == 0u)
                IMP_LOG_INFO("OSD", "group %d region %d (type %d) skipped: "
                             "rect at %d,%d size %ux%u outside frame %ux%u "
                             "(%u times)", group, r->handle, (int)r->attr.type,
                             r->attr.rect.p0.x, r->attr.rect.p0.y, w, h,
                             width, height, n + 1u);
            continue;
        }
        if (!t31_osd_is_pic(&r->attr) || r->active < 0)
            continue;
draw:
        r->box = b;
        for (j = count; j > 0 && snap[snap[j - 1].order].group_attr.layer >
                                  r->group_attr.layer; j--)
            snap[j].order = snap[j - 1].order;
        snap[j].order = i;
        count++;
    }
    /* LINE/RECT/BITMAP first (stock order). The frame is cached rmem that
     * ISP DMA wrote: a line still cached from an earlier use of this buffer
     * (IVS/JPEG reads, an earlier OSD pass) would take the CPU stores and
     * then write its stale neighbour bytes back. So: find the touched rows
     * (dry pass), write back + invalidate them, draw, write them back for
     * the IPU pass and the encoder DMA. The CPU path only runs if the frame
     * buffer holds the stock layout (UV plane at align16(height) rows).
     * One band per plane on purpose: the kernel caps the cost of a large
     * range (whole-L1 blast from 32 KiB, whole-L2 blast from scache_size in
     * arch/mips/xburst/core/sc-jz.c), while every extra range is one more
     * rmem ioctl. Flushing only the drawn spans was measured on the host at
     * thousands of ioctls per frame for a full-frame RECT - slower. */
    if (cpu_count > 0 && virt &&
        (!fsize || fsize >= pitch * bg_h + pitch * ((height + 1u) / 2u))) {
        struct osd_canvas cv;

        osd_canvas_init(&cv, (uint8_t *)(uintptr_t)virt, width, height, pitch,
                        (size_t)pitch * bg_h);
        if (osd_canvas_valid(&cv)) {
            cv.dry = 1;
            for (i = 0; i < cpu_count; i++)
                t31_osd_draw_cpu(&cv, &snap[snap[i].cpu_order]);
            if (cv.ymin <= cv.ymax) {
                uint32_t y0 = (uint32_t)cv.ymin, y1 = (uint32_t)cv.ymax + 1u;
                void *yp = (void *)(uintptr_t)(virt + y0 * pitch);
                void *uvp = (void *)(uintptr_t)(virt + pitch * bg_h +
                                                (y0 / 2u) * pitch);
                uint32_t ylen = (y1 - y0) * pitch;
                uint32_t uvlen = ((y1 + 1u) / 2u - y0 / 2u) * pitch;

                DMA_RmemFlushCache(yp, ylen, 0 /* write back + invalidate */);
                DMA_RmemFlushCache(uvp, uvlen, 0);
                cv.dry = 0;
                for (i = 0; i < cpu_count; i++)
                    t31_osd_draw_cpu(&cv, &snap[snap[i].cpu_order]);
                DMA_RmemFlushCache(yp, ylen, 1 /* write back */);
                DMA_RmemFlushCache(uvp, uvlen, 1);
            }
        }
    }
    if (!phys)
        ipu_enabled = 0;
    if (ipu_enabled && count > 0) {
        int err;

        pthread_mutex_lock(&osd_ipu_lock);
        ipu_fd = t23_osd_ipu_get(&osd_ipu, osd_ipu_dev_open, &ev);
        err = errno;
        if (ipu_fd >= 0) {
            osd_ipu_dev_use(ipu_fd, 1);
            retry_active = osd_retry_tick();
        }
        pthread_mutex_unlock(&osd_ipu_lock);
        if (ipu_fd < 0) {
            t31_ipu_log_event(ev, err);
            ipu_enabled = 0;
        }
    }
    if (retry_active && virt) {
        /* the IPU takes the frame record's phys as bg; the probe reads virt.
         * If the two do not map the same memory the blend lands elsewhere:
         * trust the virt mapping (what the CPU/JPEG copy reads). */
        static unsigned int phys_logs;
        uint32_t vp = DMA_VirtToPhys((const void *)(uintptr_t)virt);
        uint32_t rec[8];

        memcpy(rec, fi + 0x10, sizeof(rec));
        if (osd_count(&phys_logs) < 24u)
            IMP_TRACE_LOG("OSD", "grp %d frame phys 0x%08x virt 0x%08x -> v2p 0x%08x%s "
                         "rec+10: %08x %08x %08x %08x %08x %08x %08x %08x",
                         group, phys, virt, vp, vp && vp != phys ? " MISMATCH" : "",
                         rec[0], rec[1], rec[2], rec[3], rec[4], rec[5], rec[6], rec[7]);
        if (vp && vp != phys)
            phys = vp;
    }
    for (i = 0; i < count; i += 4) {
        int ipu_ret = -1, ipu_errno, errors;
        int n = count - i < 4 ? count - i : 4;

        memset(&p, 0, sizeof(p));
        p.bg_w = pitch;
        p.bg_h = bg_h;
        p.bg_fmt = T31_IPU_FMT_NV12;
        p.out_fmt = T31_IPU_FMT_NV12;
        p.bg_buf_p = phys;
        for (int k = 0; k < n; k++) {
            const struct osd_snap *r = &snap[snap[i + k].order];
            const IMPOSDGrpRgnAttr *g = &r->group_attr;
            struct t31_ipu_osd_ch *c = &p.ch[k];
            int global = g->gAlphaEn > 0;
            uint32_t alpha = global ? (uint32_t)g->fgAlhpa & 0xffu : 0xffu;
            const struct t23_osd_box *b = &r->box;

            c->fmt = T31_IPU_FMT_BGRA_8888;
            c->pos_x = (uint32_t)b->x0;
            c->pos_y = (uint32_t)b->y0;
            c->src_w = (uint32_t)(b->x1 - b->x0) + 1u;
            c->src_h = (uint32_t)(b->y1 - b->y0) + 1u;
            if (r->attr.type == OSD_REG_COVER) {
                /* stock _ipu_set_osdx_mask (verified constants) */
                uint32_t word = r->cover_word, a = word >> 24;

                if (global) {
                    a = (((uint32_t)g->fgAlhpa & 0xffu) + 1u) * a >> 8;
                    word = (word & 0x00ffffffu) | (a > 255u ? 255u : a) << 24;
                }
                c->para = ((alpha << 3 | (global ? 0x02034005u : 0x02034001u)) &
                           0xfffc3fffu) | 0x00800000u;
                c->bak_argb = word;
            } else {
                /* stock _ipu_set_osdx_para, BGRA (verified constants) */
                c->para = alpha << 3 |
                          ((global ? 0x020347FDu : 0x020347F9u) & 0xfffff807u);
                c->buf_p = r->bitmap_phys;
            }
            p.cmd |= 1u << k;
        }
        /* T21: until a blend after an idle gap was seen in memory the IPU may
         * report success and write nothing (see osd_retry_tick()): the CPU
         * draws the covers first, the IPU once more on top */
        for (int k = 0; ipu_enabled && retry_active && virt && k < n; k++) {
            struct osd_snap *r = &snap[snap[i + k].order];

            if (r->attr.type == OSD_REG_COVER)
                t31_osd_cover_cpu(r, virt, pitch, bg_h, width, height);
        }
        if (ipu_enabled) {
            struct osd_probe pr;
            int probing = retry_active &&
                          osd_probe_begin(&pr, &snap[snap[i].order], virt,
                                          pitch, height);
            int tries = 0;

            ipu_ret = ioctl(ipu_fd, T31_IPU_START, &p);
            (void)osd_count(&osd_retry_ops);
            if (probing && (flags & OPENIMP_T31_OSD_NO_RETRY) &&
                ipu_ret >= 0 && !osd_probe_changed(&pr)) {
                /* #873: no repeat on the video path (one 100 ms kernel
                 * timeout per repeat); the frame is flagged, the window
                 * stays open for the next apply */
                result = -1;
                tries = OSD_RETRY_MAX + 1;
            }
            while (probing && !(flags & OPENIMP_T31_OSD_NO_RETRY) &&
                   ipu_ret >= 0 && !osd_probe_changed(&pr)) {
                static unsigned int retry_logs;

                if (tries++ >= OSD_RETRY_MAX) {
                    result = -1;
                    if (osd_count(&retry_logs) < 8u)
                        IMP_TRACE_LOG("OSD", "IPU blend without effect after %d "
                                     "retries, frame flagged", OSD_RETRY_MAX);
                    break;
                }
                if (osd_count(&retry_logs) < 8u)
                    IMP_TRACE_LOG("OSD", "IPU blend without effect, retry %d", tries);
                usleep(10000);  /* failure looks time-based: space the retries */
                ipu_ret = ioctl(ipu_fd, T31_IPU_START, &p);
                (void)osd_count(&osd_retry_ops);
            }
            if (probing && tries <= OSD_RETRY_MAX && ipu_ret >= 0)
                __atomic_store_n(&osd_retry_done, 1, __ATOMIC_RELAXED);
            if (probing) {
                static unsigned int pass_logs;

                if (osd_count(&pass_logs) < 40u)
                    IMP_TRACE_LOG("OSD", "probe grp %d +%.0f ms after wake, op #%u, "
                                 "retries %d: %s", group,
                                 (osd_mono_now() - osd_retry_open) * 1000.0,
                                 osd_retry_ops, tries > OSD_RETRY_MAX ? OSD_RETRY_MAX : tries,
                                 result < 0 ? "NO EFFECT" : "ok");
            }
        }
        ipu_errno = errno;
        for (int k = 0; k < n; k++) {
            struct osd_snap *r = &snap[snap[i + k].order];

            if (r->attr.type != OSD_REG_COVER)
                continue;
            if (ipu_ret >= 0 || virt)
                t31_osd_cover_note(r, 0, NULL, 0, 0);
            if (ipu_ret < 0)
                t31_osd_cover_cpu(r, virt, pitch, bg_h, width, height);
        }
        if (!ipu_enabled)
            continue;
        pthread_mutex_lock(&osd_ipu_lock);
        errors = osd_ipu.errors + 1;
        ev = T23_OSD_IPU_OK;
        if (ipu_fd == osd_ipu.fd) {
            if (t23_osd_ipu_done(&osd_ipu, ipu_ret, osd_ipu_dev_close, &ev))
                ipu_enabled = 0;    /* the remaining covers: CPU */
        } else if (ipu_ret < 0) {
            ipu_enabled = 0;        /* another thread closed it: counted there */
        }
        pthread_mutex_unlock(&osd_ipu_lock);
        if (ipu_ret < 0) {
            static unsigned int ipu_fail_count;
            unsigned int fails = osd_count(&ipu_fail_count);

            if (fails < 8u || fails % 1000u == 0u)
                IMP_LOG(LOG_WARNING, "OSD", "IPU_START failed: ret=-1 errno=%d (%s), "
                             "bg %ux%u, %d layer(s) in this pass, covers drawn by the CPU, "
                             "consecutive errors %d (%u failures total)",
                             ipu_errno, strerror(ipu_errno), width, bg_h, n,
                             errors, fails + 1u);
        }
        t31_ipu_log_event(ev, ipu_errno);
    }
    if (ipu_fd >= 0) {
        pthread_mutex_lock(&osd_ipu_lock);
        osd_ipu_dev_use(ipu_fd, -1);
        pthread_mutex_unlock(&osd_ipu_lock);
    }

    /* The IPU wrote the frame behind the CPU cache; drop stale lines of the
     * blended bands so CPU readers (JPEG copy) see the overlay.  A caller
     * whose CPU readers invalidate for themselves skips this: on the
     * encoder path it was two rmem ioctls per region on every frame (about
     * 0.2 ms of CPU per frame on T31, 0.3 ms on T21) for a frame that only
     * DMA reads afterwards. */
    if (count > 0 && phys && virt &&
        !(flags & OPENIMP_T31_OSD_DMA_ONLY)) {
        for (i = 0; i < count; i++) {
            const struct t23_osd_box *b = &snap[snap[i].order].box;
            uint32_t y0 = (uint32_t)b->y0;
            uint32_t y1 = (uint32_t)b->y1 + 1u;

            DMA_RmemFlushCache((void *)(uintptr_t)(virt + y0 * pitch),
                               (y1 - y0) * pitch, 2 /* invalidate */);
            DMA_RmemFlushCache((void *)(uintptr_t)(virt + pitch * bg_h +
                                                   (y0 / 2u) * pitch),
                               ((y1 + 1u) / 2u - y0 / 2u) * pitch, 2);
        }
    }
    osd_job_end(&job, snap, total);
    osd_snap_free(snap, few);
    return result;
}

/* Stock T31 1.1.5-zrt (0xbedf0): a dedicated rmem pool per OSD group (stock
 * IMP_Alloc of `size` bytes named `name`, group below 5, once per group).
 * OpenIMP allocates every region from the one rmem arena (see
 * IMP_System_MemPoolRequest), so the request is recorded with the stock
 * checks and results only; reserving memory nothing draws from would shrink
 * the arena. */
#define T31_OSD_POOL_GROUPS 5
static struct {
    int requested;
    int size;
    char name[32];
} t31_osd_pool[T31_OSD_POOL_GROUPS];
static pthread_mutex_t t31_osd_pool_lock = PTHREAD_MUTEX_INITIALIZER;

/* The stock pool table (ctx + (4 + group) * 4) is cleared by nothing but the
 * OSD exit (OSDExit -> free_osd, T31 1.1.5-zrt 0xba7d4): DestroyGroup and
 * DestroyRgn leave a requested pool in place, so a second request for the
 * group fails (-1) until IMP_System_Exit.  IMP_System_Exit calls this. */
void openimp_t31_osd_pool_reset(void)
{
    pthread_mutex_lock(&t31_osd_pool_lock);
    memset(t31_osd_pool, 0, sizeof(t31_osd_pool));
    pthread_mutex_unlock(&t31_osd_pool_lock);
}

/* Stock OSDExit (T31 1.1.6 osd.c.o, IMP_System_Exit) frees the whole OSD
 * context (free_osd.isra.3: 0x70 / 0x50 byte blocks): groups, regions and
 * their memory are gone and the next IMP_System_Init starts empty.  Ours
 * did only the pool table, so regions not destroyed before the exit kept
 * their rmem and slots and were drawn again in the next session (#2327).
 * Called by IMP_System_Exit (src/t40/openimp_p0.c) after the modules
 * stopped; waits for a picture still being drawn. */
void openimp_t31_osd_exit(void)
{
    int i;

    pthread_mutex_lock(&osd_lock);
    memset(osd_groups, 0, sizeof(osd_groups));  /* no new picture */
    while (osd_jobs)
        pthread_cond_wait(&osd_idle, &osd_lock);
    for (i = 0; i < osd_region_top; i++) {
        struct t31_osd_region *r = &osd_regions[i];

        while (r->busy)
            pthread_cond_wait(&osd_idle, &osd_lock);
        if (r->created) {
            t31_osd_free_bitmaps(r->bitmap);
            t31_osd_mask_put(r->mask);
            t31_osd_ts_free(r);
        }
        memset(r, 0, sizeof(*r));
    }
    osd_region_top = 0;
    osd_pool_size = 0;
    pthread_mutex_unlock(&osd_lock);
    pthread_mutex_lock(&osd_ipu_lock);
    t23_osd_ipu_release(&osd_ipu, osd_ipu_dev_close);
    pthread_mutex_unlock(&osd_ipu_lock);
    __atomic_store_n(&osd_backend_state, 0, __ATOMIC_RELAXED);
    openimp_t31_osd_pool_reset();
}

int IMP_OSD_MemPoolRequest(int group, int size, const char *name)
{
    if ((unsigned int)group >= T31_OSD_POOL_GROUPS || size <= 0)
        return -1;
    pthread_mutex_lock(&t31_osd_pool_lock);
    if (t31_osd_pool[group].requested) {
        pthread_mutex_unlock(&t31_osd_pool_lock);
        IMP_LOG_ERR("OSD", "IMP_OSD_MemPoolRequest: group %d pool already requested", group);
        return -1;
    }
    t31_osd_pool[group].requested = 1;
    t31_osd_pool[group].size = size;
    memset(t31_osd_pool[group].name, 0, sizeof(t31_osd_pool[group].name));
    if (name)
        strncpy(t31_osd_pool[group].name, name, sizeof(t31_osd_pool[group].name) - 1);
    pthread_mutex_unlock(&t31_osd_pool_lock);
    return 0;
}

/* Stock T31 1.1.5-zrt (0xc0280): bilinear resize of p[0] stacked images of
 * p[3] bytes per pixel from p[1] x p[2] (rows x columns) to p[5] x p[6],
 * single-precision like the stock code.  align_corners != 0: the corner
 * pixels map onto each other (scale (src-1)/(dst-1), position i*scale);
 * else scale src/dst with pixel centres ((i+0.5)*scale-0.5 in double,
 * clamped at 0).  The second neighbour is clamped at the last row/column;
 * the four weighted samples are summed in the stock order and truncated.
 * p[4] is not used.  Returns 0 (-1 for NULL arguments or empty sizes,
 * which the stock code does not check). */
__attribute__((optimize("fp-contract=off")))   /* separate roundings like the stock mul.s/add.s */
int IMP_OSD_ResizeRGB_Pic(const uint8_t *src, uint8_t *dst, int align_corners, const int *p)
{
    int n, sh, sw, bpp, dh, dw, img, y, x, c;
    float fy_scale, fx_scale;

    if (!src || !dst || !p)
        return -1;
    n = p[0]; sh = p[1]; sw = p[2]; bpp = p[3]; dh = p[5]; dw = p[6];
    if (n <= 0 || sh <= 0 || sw <= 0 || bpp <= 0 || dh <= 0 || dw <= 0)
        return -1;
    if (align_corners) {
        fy_scale = dh > 1 ? (float)(sh - 1) / (float)(dh - 1) : 0.0f;
        fx_scale = dw > 1 ? (float)(sw - 1) / (float)(dw - 1) : 0.0f;
    } else {
        fy_scale = (float)sh / (float)dh;
        fx_scale = (float)sw / (float)dw;
    }
    for (img = 0; img < n; img++) {
        const uint8_t *s0 = src + (size_t)img * sh * sw * bpp;
        uint8_t *d = dst + (size_t)img * dh * dw * bpp;

        for (y = 0; y < dh; y++) {
            float fy, wy1, wy0;
            int y0, y1;

            if (align_corners)
                fy = (float)y * fy_scale;
            else
                fy = (float)(((double)y + 0.5) * (double)fy_scale - 0.5);
            if (fy < 0.0f) {
                y0 = 0; wy1 = 0.0f; wy0 = 1.0f;
            } else {
                y0 = (int)fy;
                wy1 = fy - (float)y0;
                wy0 = 1.0f - wy1;
            }
            y1 = y0 + (y0 < sh - 1);
            for (x = 0; x < dw; x++) {
                float fx, wx1, wx0, w00, w01, w10, w11;
                int x0, x1;
                const uint8_t *p00, *p01, *p10, *p11;

                if (align_corners)
                    fx = (float)x * fx_scale;
                else
                    fx = (float)(((double)x + 0.5) * (double)fx_scale - 0.5);
                if (fx < 0.0f) {
                    x0 = 0; wx1 = 0.0f; wx0 = 1.0f;
                } else {
                    x0 = (int)fx;
                    wx1 = fx - (float)x0;
                    wx0 = 1.0f - wx1;
                }
                x1 = x0 + (x0 < sw - 1);
                w00 = wy0 * wx0; w01 = wy0 * wx1; w10 = wy1 * wx0; w11 = wy1 * wx1;
                p00 = s0 + ((size_t)y0 * sw + x0) * bpp;
                p01 = s0 + ((size_t)y0 * sw + x1) * bpp;
                p10 = s0 + ((size_t)y1 * sw + x0) * bpp;
                p11 = s0 + ((size_t)y1 * sw + x1) * bpp;
                for (c = 0; c < bpp; c++) {
                    float v = (float)p00[c] * w00 + (float)p01[c] * w01;

                    v = v + (float)p10[c] * w10;
                    v = v + (float)p11[c] * w11;
                    *d++ = (uint8_t)(int)v;
                }
            }
        }
    }
    return 0;
}

int IMP_OSD_SetPoolSize(int size)
{
    /* vendor 0xc5dc8 tests the size with blez: zero is rejected too */
    if (size <= 0)
        return t31_fail(EINVAL);
    pthread_mutex_lock(&osd_lock);
    osd_pool_size = size;
    pthread_mutex_unlock(&osd_lock);
    return 0;
}

/* Vendor (T31 1.1.6 0xc1cf8, T30 1.0.5 0xfd4e4, T21 1.0.33 0x79de4, T20 3.12.0
 * 0x817a8): the regions registered in the group stay, also over DestroyGroup.
 * It sets their stored layer to 0 but leaves the list in its order; here the
 * layer is the order, so it stays. */
int IMP_OSD_CreateGroup(int group)
{
    if (!valid_osd_group(group))
        return t31_fail(EINVAL);
    pthread_mutex_lock(&osd_lock);
    osd_groups[group].created = 1;
    pthread_mutex_unlock(&osd_lock);
    pthread_mutex_lock(&osd_ipu_lock);
    t23_osd_ipu_rearm(&osd_ipu);
    pthread_mutex_unlock(&osd_ipu_lock);
    return 0;
}

/* IMP_System_Bind asks whether the group exists (core/openimp_cell.h) */
int OpenIMP_OSD_GroupCreated(int group);
int OpenIMP_OSD_GroupCreated(int group)
{
    int created;

    if (!valid_osd_group(group))
        return 0;
    pthread_mutex_lock(&osd_lock);
    created = osd_groups[group].created;
    pthread_mutex_unlock(&osd_lock);
    return created;
}

/* Vendor (T31 1.1.6 0xc1f2c, T30 1.0.5 0xfd718, T21 1.0.33 0x7a01c, T20 3.12.0
 * 0x819e0): 0 also with registered regions, -1 without the group; the started
 * flag stays. */
int IMP_OSD_DestroyGroup(int group)
{
    int i;

    if (!valid_osd_group(group))
        return t31_fail(EINVAL);
    pthread_mutex_lock(&osd_lock);
    if (!osd_groups[group].created) {
        pthread_mutex_unlock(&osd_lock);
        return t31_fail(ENOENT);
    }
    osd_groups[group].created = 0;
    /* vendor ipu_deinit in DestroyGroup: close /dev/ipu with the last group */
    for (i = 0; i < T31_OSD_GROUPS && !osd_groups[i].created; i++)
        ;
    pthread_mutex_unlock(&osd_lock);
    if (i == T31_OSD_GROUPS) {
        pthread_mutex_lock(&osd_ipu_lock);
        t23_osd_ipu_release(&osd_ipu, osd_ipu_dev_close);
        pthread_mutex_unlock(&osd_ipu_lock);
    }
    return 0;
}

IMPRgnHandle IMP_OSD_CreateRgn(IMPOSDRgnAttr *attr)
{
    struct t31_osd_contents c;
    struct t31_osd_region *r;
    int handle;

    pthread_mutex_lock(&osd_lock);
    for (handle = 0; handle < T31_OSD_REGIONS; handle++) {
        if (!osd_regions[handle].created && !osd_regions[handle].busy)
            break;
    }
    if (handle == T31_OSD_REGIONS) {
        pthread_mutex_unlock(&osd_lock);
        return t31_fail(ENOSPC);
    }
    r = &osd_regions[handle];
    memset(r, 0, sizeof(*r));
    r->busy = 1;
    r->active = -1;
    r->last = -1;
    if (handle >= osd_region_top)
        osd_region_top = handle + 1;
    pthread_mutex_unlock(&osd_lock);

    memset(&c, 0, sizeof(c));
    c.active = -1;
    if (attr) {
        c.attr = *attr;
        t31_osd_load_region(r, &c);
    }
    pthread_mutex_lock(&osd_lock);
    r->created = 1;
    t31_osd_commit(r, &c);
    pthread_mutex_unlock(&osd_lock);
    return handle;
}

/* Vendor (T31 1.1.6 0xc297c, T30 1.0.5 0xfded0, T21 1.0.33 0x7a84c, T20 3.12.0
 * 0x8213c): a region that is still registered is left alone and a free handle
 * is ignored, both with 0.  Ours also frees a region whose groups are all gone. */
int IMP_OSD_DestroyRgn(IMPRgnHandle handle)
{
    struct t31_osd_bitmap bitmap[2];
    struct t31_osd_region *r;
    int group;

    if (!valid_osd_region(handle))
        return t31_fail(EINVAL);
    r = &osd_regions[handle];
    pthread_mutex_lock(&osd_lock);
    for (;;) {
        if (!r->created) {
            pthread_mutex_unlock(&osd_lock);
            return 0;
        }
        for (group = 0; group < T31_OSD_GROUPS; group++)
            if ((r->groups >> group & 1u) && osd_groups[group].created)
                break;
        if (group < T31_OSD_GROUPS) {
            pthread_mutex_unlock(&osd_lock);
            IMP_LOG(LOG_WARNING, "OSD", "DestroyRgn: region %d is still registered in group %d and stays",
                    handle, group);
            return 0;
        }
        if (!r->busy && !r->bitmap[0].pins && !r->bitmap[1].pins)
            break;
        pthread_cond_wait(&osd_idle, &osd_lock);
    }
    memcpy(bitmap, r->bitmap, sizeof(bitmap));
    t31_osd_mask_put(r->mask);
    t31_osd_ts_free(r);
    memset(r, 0, sizeof(*r));
    pthread_mutex_unlock(&osd_lock);
    t31_osd_free_bitmaps(bitmap);
    return 0;
}

/* The region, if it is registered in the group (need_reg) or may be (!need_reg).
 * Called with osd_lock held. */
static struct t31_osd_region *t31_osd_in_group(IMPRgnHandle handle, int group, int need_reg)
{
    struct t31_osd_region *r = &osd_regions[handle];

    if (!r->created || (need_reg && !(r->groups >> group & 1u))) {
        errno = ENOENT;
        return NULL;
    }
    return r;
}

/*
 * Vendor (T31 1.1.6 0xc2bdc, T30 1.0.5 0xfe114, T21 1.0.33 0x7aa30, T20 3.12.0
 * 0x82320): one entry per region and group (state +8, attribute +0xc) and a
 * count per region: a region can be in every group, each with its own
 * attribute (#2467).  The group need not exist yet.  -1 when the region is in
 * this group already: the attribute stays (SetGrpRgnAttr changes it).
 */
int IMP_OSD_RegisterRgn(IMPRgnHandle handle, int group,
                        IMPOSDGrpRgnAttr *attr)
{
    struct t31_osd_region *r;

    if (!valid_osd_region(handle) || !valid_osd_group(group))
        return t31_fail(EINVAL);
    pthread_mutex_lock(&osd_lock);
    r = t31_osd_in_group(handle, group, 0);
    if (!r || (r->groups >> group & 1u)) {
        pthread_mutex_unlock(&osd_lock);
        if (r)
            IMP_LOG(LOG_WARNING, "OSD", "RegisterRgn: region %d is in group %d already", handle, group);
        return t31_fail(r ? EBUSY : ENOENT);
    }
    r->groups |= 1u << group;
    r->seq[group] = ++osd_reg_seq;
    r->cover_out &= ~(1u << group);
    if (attr)
        r->group_attr[group] = *attr;
    else
        memset(&r->group_attr[group], 0, sizeof(r->group_attr[group]));
    pthread_mutex_unlock(&osd_lock);
    return 0;
}

/* Vendor (T31 1.1.6 0xc2f18, T30 1.0.5 0xfe464, T21 1.0.33 0x7ad38, T20 3.12.0
 * 0x82628): only this group, the others keep the region. */
int IMP_OSD_UnRegisterRgn(IMPRgnHandle handle, int group)
{
    struct t31_osd_region *r;

    if (!valid_osd_region(handle) || !valid_osd_group(group))
        return t31_fail(EINVAL);
    pthread_mutex_lock(&osd_lock);
    r = t31_osd_in_group(handle, group, 1);
    if (r) {
        r->groups &= ~(1u << group);
        memset(&r->group_attr[group], 0, sizeof(r->group_attr[group]));
    }
    pthread_mutex_unlock(&osd_lock);
    return r ? 0 : -1;
}

int IMP_OSD_SetRgnAttr(IMPRgnHandle handle, IMPOSDRgnAttr *attr)
{
    if (!valid_osd_region(handle) || !attr)
        return t31_fail(EINVAL);
    return t31_osd_update(handle, attr, NULL);
}

int IMP_OSD_SetRgnAttrWithTimestamp(IMPRgnHandle handle,
                                    IMPOSDRgnAttr *attr, void *timestamp)
{
    struct t31_osd_ts *t;
    uint64_t ts;                /* IMPOSDRgnTimestamp: ts, minus, plus; the last two have no reader in stock */
    void *old = NULL;

    /* #889: vendor T31 1.1.6 (0xc4ebc; T20 3.12.0 0x83a8c, T21 1.0.33
     * 0x7d4e4, T30 1.0.5 0xffbc8) takes only LINE, RECT and COVER regions,
     * checked first, else -1; attribute and time stamp are queued, then
     * IMP_OSD_SetRgnAttr is called at once.  osd_job_begin() picks the
     * attribute of the picture (osd_ts_queue.h, #2723). */
    if (!attr || (attr->type != OSD_REG_LINE && attr->type != OSD_REG_RECT &&
                  attr->type != OSD_REG_COVER))
        return t31_fail(EINVAL);
    /* without memory the attribute just applies at once */
    t = timestamp && valid_osd_region(handle) ? malloc(sizeof(*t)) : NULL;
    if (t) {
        struct t31_osd_region *r = &osd_regions[handle];

        memcpy(&ts, timestamp, sizeof(ts));
        t->attr = *attr;
        t->cover_word = t31_osd_cover_word(attr->type == OSD_REG_COVER ? attr->data.coverData.color
                                                                       : attr->data.lineRectData.color);
        pthread_mutex_lock(&osd_lock);
        if (r->created && !r->ts)
            r->ts = calloc(1, sizeof(*r->ts));
        old = r->created && r->ts ? osd_ts_put(r->ts, ts, t) : t;
        pthread_mutex_unlock(&osd_lock);
        free(old);
    }
    return IMP_OSD_SetRgnAttr(handle, attr);
}

int IMP_OSD_GetRgnAttr(IMPRgnHandle handle, IMPOSDRgnAttr *attr)
{
    if (!valid_osd_region(handle) || !attr)
        return t31_fail(EINVAL);
    pthread_mutex_lock(&osd_lock);
    if (!osd_regions[handle].created) {
        pthread_mutex_unlock(&osd_lock);
        return t31_fail(ENOENT);
    }
    *attr = osd_regions[handle].attr;
    pthread_mutex_unlock(&osd_lock);
    return 0;
}

int IMP_OSD_SetGrpRgnAttr(IMPRgnHandle handle, int group,
                           IMPOSDGrpRgnAttr *attr)
{
    struct t31_osd_region *r;

    if (!valid_osd_region(handle) || !valid_osd_group(group) || !attr)
        return t31_fail(EINVAL);
    pthread_mutex_lock(&osd_lock);
    r = t31_osd_in_group(handle, group, 1);
    if (r)
        r->group_attr[group] = *attr;
    pthread_mutex_unlock(&osd_lock);
    return r ? 0 : -1;
}

int IMP_OSD_GetGrpRgnAttr(IMPRgnHandle handle, int group,
                           IMPOSDGrpRgnAttr *attr)
{
    struct t31_osd_region *r;

    if (!valid_osd_region(handle) || !valid_osd_group(group) || !attr)
        return t31_fail(EINVAL);
    pthread_mutex_lock(&osd_lock);
    r = t31_osd_in_group(handle, group, 1);
    if (r)
        *attr = r->group_attr[group];
    pthread_mutex_unlock(&osd_lock);
    return r ? 0 : -1;
}

int IMP_OSD_UpdateRgnAttrData(IMPRgnHandle handle,
                              IMPOSDRgnAttrData *data)
{
    if (!valid_osd_region(handle) || !data)
        return t31_fail(EINVAL);
    return t31_osd_update(handle, NULL, data);
}

int IMP_OSD_ShowRgn(IMPRgnHandle handle, int group, int show)
{
    struct t31_osd_region *r;

    if (!valid_osd_region(handle) || !valid_osd_group(group))
        return t31_fail(EINVAL);
    pthread_mutex_lock(&osd_lock);
    r = t31_osd_in_group(handle, group, 1);
    if (r)
        r->group_attr[group].show = !!show;
    pthread_mutex_unlock(&osd_lock);
    return r ? 0 : -1;
}

/* Vendor Start / Stop (T31 1.1.6 0xc5c34, T30 1.0.5 0x10097c, T21 1.0.33
 * 0x7d0d8, T20 3.12.0 0x8473c): group < 4, store the flag, 0; the group need
 * not exist yet.  Below 0 the vendor writes in front of its table: -1 here. */
static int t31_osd_set_started(int group, int started)
{
    if (!valid_osd_group(group))
        return t31_fail(EINVAL);
    pthread_mutex_lock(&osd_lock);
    osd_groups[group].started = started;
    pthread_mutex_unlock(&osd_lock);
    return 0;
}

int IMP_OSD_Start(int group)
{
    return t31_osd_set_started(group, 1);
}

int IMP_OSD_Stop(int group)
{
    return t31_osd_set_started(group, 0);
}

#if defined(PLATFORM_T21) || defined(PLATFORM_T30)
/* OEM T21/T20/T30 IMP_OSD_AttachToGroup (T30 1.0.5 0xfd8ac is the same
 * code): a thin wrapper around system_attach();
 * <0 is logged and returned as -1.  system_attach() inserts "from" between
 * "to" and the cell that currently feeds it, i.e. src->to becomes
 * src->from->to, and rolls the binds back on a failure.  The encoder looks
 * its OSD group up at RegisterChn/StartRecvPic, so attach before starting
 * the channel. */
int IMP_OSD_AttachToGroup(IMPCell *from, IMPCell *to)
{
    IMPCell source;

    if (!from || !to)
        return -1;
    if (IMP_System_GetBindbyDest(to, &source) != 0 ||
        IMP_System_UnBind(&source, to) != 0)
        return -1;
    if (IMP_System_Bind(&source, from) != 0) {
        (void)IMP_System_Bind(&source, to);
        return -1;
    }
    if (IMP_System_Bind(from, to) != 0) {
        (void)IMP_System_UnBind(&source, from);
        (void)IMP_System_Bind(&source, to);
        return -1;
    }
    return 0;
}
#endif /* PLATFORM_T21 || PLATFORM_T30 */
#endif /* !PLATFORM_T23 */


static uint32_t t31_register_access(uint32_t address,
                                    const uint32_t *write_value)
{
    long page_size = sysconf(_SC_PAGESIZE);
    uint32_t page_mask;
    uint32_t page_address;
    uint32_t page_offset;
    volatile uint32_t *reg;
    void *mapping;
    uint32_t result = 0;
    int fd;

    if (page_size <= 0 || (address & 3U))
        return 0;
    page_mask = (uint32_t)page_size - 1U;
    page_address = address & ~page_mask;
    page_offset = address & page_mask;
    /* vendor regrw (T31 1.1.6 sys_core.c.o +0x174..+0x298): a read opens and
     * maps read-only, a write is one store without a read-back (#2345) */
    fd = open("/dev/mem", (write_value ? O_RDWR : O_RDONLY) | O_SYNC |
                          O_CLOEXEC);
    if (fd < 0)
        return 0;
    mapping = mmap(NULL, (size_t)page_size,
                   write_value ? PROT_READ | PROT_WRITE : PROT_READ,
                   MAP_SHARED, fd, (off_t)page_address);
    if (mapping == MAP_FAILED) {
        close(fd);
        return 0;
    }
    reg = (volatile uint32_t *)((unsigned char *)mapping + page_offset);
    if (write_value) {
        *reg = *write_value;
        __sync_synchronize();
    } else {
        result = *reg;
    }
    munmap(mapping, (size_t)page_size);
    close(fd);
    return result;
}

uint32_t IMP_System_ReadReg32(uint32_t address)
{
    return t31_register_access(address, NULL);
}

void IMP_System_WriteReg32(uint32_t address, uint32_t value)
{
    (void)t31_register_access(address, &value);
}
