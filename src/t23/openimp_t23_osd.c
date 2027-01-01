/* T23 IMP_OSD (group OSD) in the T23 SDK 1.3.0 ABI.
 *
 * The OEM T23 libimp draws an OSD group into every frame that passes it on
 * the way from FrameSource to Encoder (osd_update): COVER and PIC regions go
 * through the IPU (jz_ipu_hal, the same jz_ipu_v13 driver and 0x98-byte
 * request as T31), lines, rectangles and mosaics are drawn by the CPU.  This
 * file does the same: PIC/BITMAP/PIC_RMEM pictures are kept as BGRA8888 in
 * rmem (converted once per update) and blended by /dev/ipu, line-type regions
 * and mosaics are written into the NV12 frame by the CPU.  The ISP-drawn
 * region types (OSD_REG_ISP_*) are handed to the ISP tuning layer.
 *
 * OPENIMP_T23_OSD=0 disables all drawing (state is still kept). */

#include <errno.h>
#include <fcntl.h>
#include <pthread.h>
#include <stddef.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <unistd.h>

#include <imp/imp_system.h>

#include "dma_alloc.h"
#include "imp_log_int.h"
#include "osd_ts_queue.h"
#include "t23/openimp_t23_osd.h"
#include "t23/openimp_t23_osd_abi.h"
#include "t23/openimp_t23_osd_pack.h"
#include "t23/openimp_osd_cover_cpu.h"
#include "t23/openimp_t23_osd_ipu.h"
#include "t23/openimp_osd_ipu_file.h"
#include "t23/openimp_t23_osd_place.h"

#if defined(PLATFORM_T32)
/* T32/T33 2.x: the vendor 2.2.0 hands the IPU src_w = x1 - x0 + 1
 * (OSD_Draw_Layer_Cover_Pic_RectLine 0x17793c..0x177958) and the kernel
 * programs the line stride src_w * 4; no 16-pixel pitch as on the T23.
 * A padded pitch is drawn opaque under gAlphaEn (global-only alpha) and
 * showed as a black strip (#1224). */
#define OSD_PIC_PADDED 0
#define osd_pic_pitch(w) (w)
#else
#define OSD_PIC_PADDED 1
#define osd_pic_pitch(w) t23_osd_pic_pitch(w)
#endif
#if defined(PLATFORM_T32)
#include "t32/openimp_t32_abi.h"
#include "t32/openimp_t32_fs.h"
#endif
#if defined(PLATFORM_T33)
#include "t32/openimp_t33_osd_sw.h"
/* the views of openimp_t33_osd_sw.h on the 2.0.2.1 attributes (32-bit ABI) */
_Static_assert(offsetof(IMPOSDRgnAttr, rect) == offsetof(T33OsdRgn, x0), "T33 OSD rect");
_Static_assert(offsetof(IMPOSDRgnAttr, fmt) == offsetof(T33OsdRgn, fmt), "T33 OSD fmt");
_Static_assert(offsetof(IMPOSDRgnAttr, data) == offsetof(T33OsdRgn, data), "T33 OSD data");
_Static_assert(sizeof(IMPOSDGrpRgnAttr) == sizeof(T33OsdGrp), "T33 OSD group attribute");
_Static_assert(offsetof(IMPOSDGrpRgnAttr, gAlphaEn) == offsetof(T33OsdGrp, alpha_en), "T33 OSD gAlphaEn");
#endif
#if defined(PLATFORM_T32)
/* the T32 2.x region attribute pinned in openimp_t32_abi.h (#286) */
_Static_assert(sizeof(IMPOSDRgnAttr) == sizeof(T32OSDRgnAttrABI), "T32 IMPOSDRgnAttr size");
_Static_assert(offsetof(IMPOSDRgnAttr, fontData) == offsetof(T32OSDRgnAttrABI, fontData),
               "T32 IMPOSDRgnAttr fontData");
_Static_assert(offsetof(IMPOSDRgnAttr, mosaicAttr) == offsetof(T32OSDRgnAttrABI, mosaicAttr),
               "T32 IMPOSDRgnAttr mosaicAttr");
_Static_assert(offsetof(IMPOSDRgnAttr, bitAttr) == offsetof(T32OSDRgnAttrABI, twobit_mask),
               "T32 IMPOSDRgnAttr bitAttr");
#endif

#if defined(PLATFORM_T41) || defined(PLATFORM_T40) || defined(PLATFORM_T32)
/* I2D output pitch by physical address (openimp_p1.c); 0 = not an I2D frame
 * (T32: the FrameSource line pitch, openimp_t32_fs.c) */
extern uint32_t OpenIMP_FS_FramePitch(uint32_t physical) __attribute__((weak));
#endif

#if defined(PLATFORM_T32)
/* vendor libimp 2.2.0 osd.c: groups < 12, region handles < 128 */
#define T23_OSD_GROUPS  12
#define T23_OSD_REGIONS 128
#else
#define T23_OSD_GROUPS  9
#define T23_OSD_REGIONS 512
#endif

#define T23_IPU_START            0x2000496aUL   /* _IO('I', 106) */
#define T23_IPU_FMT_BGRA_8888    5u
#define T23_IPU_FMT_NV12         0x18u
#define T23_IPU_FMT_2BIT         0x1cu  /* T32 jz_ipu_v13 HAL_PIXEL_FORMAT_2BIT */

struct t23_ipu_osd_ch {
    uint32_t fmt, para, bak_argb, pos_x, pos_y, src_w, src_h, buf_p;
#if defined(PLATFORM_T32)
    /* T32 kernel 4.4.94 ingenic_ipu_v13.h osd_chN_2bit_{bit0_fmt,bit1_fmt,mask} */
    uint32_t bit0_fmt, bit1_fmt, bit_mask;
#endif
};

struct t23_ipu_param {
    uint32_t cmd, bg_w, bg_h, bg_fmt, bg_buf_p, out_fmt;
    struct t23_ipu_osd_ch ch[4];
};
#if defined(PLATFORM_T32)
/* T32: 11 words per OSD channel; vendor 2.2.0 ipu_osd memsets 200 bytes and
 * the kernel copies sizeof(struct ipu_param) = 200 */
_Static_assert(sizeof(struct t23_ipu_param) == 200,
               "T32 jz_ipu_v13 struct ipu_param (2-bit OSD fields)");
#else
_Static_assert(sizeof(struct t23_ipu_param) == 0x98,
               "jz_ipu_v13 struct ipu_param (T23 ipu_osd memset size)");
#endif

struct t23_osd_bitmap {
    uint8_t *virt;
    uint32_t phys;
    uint32_t size;
    int pins;                       /* pictures being drawn from it */
};

/* What a region shows.  It does not change while a picture may use it: a call
 * that sets an attribute fills a free one and swaps the pointer. */
struct osd_contents {
    int refs;                       /* the region, pictures being drawn */
    int heap;                       /* malloc()ed, not in the region */
    int foreign;                    /* drawn from the caller's memory */
    IMPOSDRgnAttr attr;
    int active;                     /* bitmap[] drawn, 2 foreign, -1 none */
    uint32_t pic_phys;              /* IPU source of the active picture */
    uint32_t pic_pitch;             /* its pitch in pixels = IPU src_w */
#if defined(PLATFORM_T32)
    int pic_2bit;                   /* PIX_FMT_2BIT picture (IPU 2-bit OSD) */
#endif
    uint32_t cover_word;            /* A,Y,U,V for COVER */
    uint8_t line_y, line_u, line_v, line_visible;
};

struct t23_osd_region {
    int created;
    int busy;                       /* a call prepares or removes contents */
    int jobs;                       /* pictures being drawn with it */
    unsigned int gen;               /* changes with an attribute */
    struct osd_contents *cur;
    struct osd_contents own[2];
    IMPOSDGrpRgnAttr grp[T23_OSD_GROUPS];
    uint32_t registered;            /* bit per group */
    unsigned int seq[T23_OSD_GROUPS];   /* order of registration */
    struct t23_osd_bitmap bitmap[2];
    int last;                       /* bitmap[] written last, -1 none */
    uint32_t mask_out;              /* bit per group: osd_mask_note() reported */
    OsdTsQueue *ts;                 /* SetRgnAttrWithTimestamp, items: struct osd_contents; NULL: never used */
};

struct t23_osd_group {
    int created;
    int started;
#if defined(PLATFORM_T40) || defined(PLATFORM_T41) || defined(PLATFORM_T32)
    /* T40/T41 IMP_OSD_SetGroupCallback: called with every frame after the
     * group was drawn into it (vendor osd_update) */
    int (*callback)(int group, IMPFrameInfo *frame);
#endif
};

/*
 * Locks (#2466, as openimp_t31_services.c since #2457).  osd_lock guards the
 * tables below for a few microseconds: nobody holds it across an ioctl, CPU
 * drawing, a cache flush or a bitmap copy.  A picture is drawn from a snapshot
 * of its regions taken in one go, so a region change is in a picture
 * completely or not at all.  What the snapshot points to stays: contents are
 * counted, rmem bitmaps pinned.  An API call that replaces the contents of a
 * region marks it busy, prepares them without the lock and swaps them in;
 * until then the old contents are drawn.  A picture in the caller's memory
 * (OSD_REG_PIC_RMEM drawn in place, every T33 picture) may be freed after the
 * call that takes it away, so that call waits for the pictures using it.
 * osd_idle: a picture or a busy call ended.
 * osd_ipu_lock guards the /dev/ipu state, not the jobs (the kernel driver runs
 * one at a time).  The two locks are never held together.
 */
static pthread_mutex_t osd_lock = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t osd_idle = PTHREAD_COND_INITIALIZER;
static struct t23_osd_group osd_groups[T23_OSD_GROUPS];
static struct t23_osd_region *osd_regions[T23_OSD_REGIONS];
static int osd_region_top;          /* highest handle used so far + 1 */
static unsigned int osd_region_gen;
static unsigned int osd_reg_seq;        /* registrations so far */
static int osd_pool_size;
static pthread_mutex_t osd_ipu_lock = PTHREAD_MUTEX_INITIALIZER;
static struct t23_osd_ipu osd_ipu = T23_OSD_IPU_INIT;   /* under osd_ipu_lock */
static int osd_state;               /* 0 unknown, 1 on, -1 off */

/* One shown region of the picture's group, as it was when the picture came. */
struct osd_snap {
    int handle, group;
    unsigned int gen;
    struct t23_osd_region *r;       /* stays: jobs is counted */
    struct osd_contents *c;
    IMPOSDGrpRgnAttr g;
    unsigned int seq;
    int mask_out;
    struct t23_osd_box box;         /* IPU regions: where it is drawn */
    int order, cpu_cover;           /* [k]: index of the k-th one */
};
#define OSD_SNAP_STACK 8
static struct osd_snap osd_snap_spare[T23_OSD_REGIONS];     /* without heap memory only */
static pthread_mutex_t osd_snap_spare_lock = PTHREAD_MUTEX_INITIALIZER;

/* A picture being drawn; two threads never draw into the same one. */
struct osd_job {
    struct osd_job *next;
    uint32_t phys, virt;
    uint64_t ts;                    /* time stamp of the picture, 0 none */
    int group, n;
    const struct osd_snap *snap;
};
static struct osd_job *osd_jobs;

#if defined(PLATFORM_T41) || defined(PLATFORM_T40) || defined(PLATFORM_T32)
/* T41 and T40 build this OSD for their IPU path (/dev/ipu, the same
 * jz_ipu_v13 as T23 and T31; the vendor T40 1.3.1 ipu_osd, ipu_init and
 * _ipu_set_osdx_para are instruction-identical to T41 1.2.6).  The ISP OSD
 * (OSD_REG_ISP_*) has its own ioctls and is not implemented: those regions
 * are accepted and not drawn.  T32 likewise: the open-tx-isp driver/t32
 * has the MSCA OSD register pusher but no request that reaches it (#297). */
static int IMP_OSD_SetRgnAttr_ISP(IMPOSDRgnAttr *attr, int show)
{
    static int reported;

    (void)attr;
    (void)show;
    if (!reported) {
        reported = 1;
        IMP_LOG(LOG_WARNING, "OSD", "ISP line, rectangle and cover regions are not drawn by an OSD group, use "
                "IMP_OSD_SetRgnAttr_ISP()");
    }
    return -1;
}
#else
/* ISP drawing of OSD_REG_ISP_* regions lives in openimp_t23_isp_osd.c */
extern int IMP_OSD_SetRgnAttr_ISP(IMPOSDRgnAttr *attr, int show);
#endif

/* an ISP cover the driver refused is a missing privacy mask (#2447) */
static void isp_region_apply(IMPOSDRgnAttr *attr, int show)
{
    if (IMP_OSD_SetRgnAttr_ISP(attr, show) != 0 && show && attr->type == OSD_REG_ISP_COVER)
        IMP_LOG(LOG_ERR, "OSD", "ISP cover not drawn: refused by the ISP driver");
}

static int t23_osd_enabled(void)
{
    int state = __atomic_load_n(&osd_state, __ATOMIC_RELAXED);

    if (state == 0) {
        const char *v = getenv("OPENIMP_T23_OSD");

        state = v && v[0] == '0' && v[1] == '\0' ? -1 : 1;
        __atomic_store_n(&osd_state, state, __ATOMIC_RELAXED);
        if (state < 0)
            IMP_LOG(LOG_ERR, "OSD", "OPENIMP_T23_OSD=0: no OSD drawing, covers and mosaics (privacy masks) are missing");
    }
    return state > 0;
}

static int valid_group(int group)
{
    return group >= 0 && group < T23_OSD_GROUPS;
}

/*
 * Copy a caller supplied IMPOSDRgnAttr into a destination object owned by
 * OpenIMP (a region or a local), and back (#2315).
 *
 * On T40/T41 the caller's object has the layout served by this build
 * (T23_OSD_RGN_ATTR_SHORT, see openimp_t23_osd_abi.h), OpenIMP's own copy is
 * the long one.  The short layout is converted in full: everything up to
 * fontData.colType[19] as it is, mosaicAttr from/to its short offset, the
 * internal colType[20..63] zero.  Exactly T23_OSD_RGN_ATTR_SERVED_SIZE bytes
 * of the caller object are read and written.
 */
static void rgn_attr_copy(IMPOSDRgnAttr *dst, const IMPOSDRgnAttr *src)
{
#if (defined(PLATFORM_T40) || defined(PLATFORM_T41)) && T23_OSD_RGN_ATTR_SHORT
    memset(dst, 0, sizeof(*dst));
    memcpy(dst, src, T23_OSD_RGN_ATTR_SHORT_MOSAIC);
    memcpy(&dst->mosaicAttr, (const char *)src + T23_OSD_RGN_ATTR_SHORT_MOSAIC,
           sizeof(dst->mosaicAttr));
#else
    *dst = *src;
#endif
}

/* Export region state (internal layout) into the caller's object. */
static void rgn_attr_export(IMPOSDRgnAttr *dst, const IMPOSDRgnAttr *src)
{
#if (defined(PLATFORM_T40) || defined(PLATFORM_T41)) && T23_OSD_RGN_ATTR_SHORT
    memcpy(dst, src, T23_OSD_RGN_ATTR_SHORT_MOSAIC);
    memcpy((char *)dst + T23_OSD_RGN_ATTR_SHORT_MOSAIC, &src->mosaicAttr,
           sizeof(src->mosaicAttr));
#else
    *dst = *src;
#endif
}

/* Called with osd_lock held. */
static struct t23_osd_region *region_of(IMPRgnHandle handle)
{
    if (handle < 0 || handle >= T23_OSD_REGIONS)
        return NULL;
    return osd_regions[handle] && osd_regions[handle]->created ? osd_regions[handle] : NULL;
}

static int rect_size(const IMPOSDRgnAttr *attr, uint32_t *w, uint32_t *h)
{
    /* 64-bit: corner coordinates near INT_MIN/INT_MAX must not wrap; the
     * corners may come in any order, as in the vendor (#2447) */
    long long rw = llabs((long long)attr->rect.p1.x - attr->rect.p0.x) + 1;
    long long rh = llabs((long long)attr->rect.p1.y - attr->rect.p0.y) + 1;

    if (rw > 4096 || rh > 4096)
        return -1;
    *w = (uint32_t)rw;
    *h = (uint32_t)rh;
    return 0;
}

static void argb_to_yuv(uint32_t argb, uint8_t *y, uint8_t *u, uint8_t *v)
{
    int r = (int)(argb >> 16) & 255, g = (int)(argb >> 8) & 255;
    int b = (int)argb & 255;

    *y = (uint8_t)(((66 * r + 129 * g + 25 * b + 128) >> 8) + 16);
    *u = (uint8_t)(((-38 * r - 74 * g + 112 * b + 128) >> 8) + 128);
    *v = (uint8_t)(((112 * r - 94 * g - 18 * b + 128) >> 8) + 128);
}

/* Stock libimp colour word for an IPU mask (Y without the +16 offset). */
static uint32_t cover_word(uint32_t argb)
{
    int r = (int)(argb >> 16) & 255, g = (int)(argb >> 8) & 255;
    int b = (int)argb & 255;
    int y = (66 * r + 129 * g + 25 * b + 128) >> 8;
    int u = ((-38 * r - 74 * g + 112 * b + 128) >> 8) + 128;
    int v = ((112 * r - 94 * g - 18 * b + 128) >> 8) + 128;

    return (argb & 0xff000000u) | (uint32_t)(y & 255) << 16 |
           (uint32_t)(u & 255) << 8 | (uint32_t)(v & 255);
}

static void free_bitmaps(struct t23_osd_region *r)
{
    for (int i = 0; i < 2; i++) {
        if (r->bitmap[i].phys)
            DMA_FreePhys(r->bitmap[i].phys);
        memset(&r->bitmap[i], 0, sizeof(r->bitmap[i]));
    }
    r->last = -1;
}

/* Called with osd_lock held. */
static void contents_put(struct osd_contents *c)
{
    if (--c->refs == 0 && c->heap)
        free(c);
}

static void ts_put(void *item)
{
    contents_put(item);
}

/* Called with osd_lock held. */
static void ts_free(struct t23_osd_region *r)
{
    while (r->ts && r->ts->count)
        ts_put(osd_ts_drop(r->ts));
    free(r->ts);
    r->ts = NULL;
}

/* Empty contents for a region that the caller marked busy, called with
 * osd_lock held.  Never fails: without heap memory it waits for the picture
 * that still uses the second own one, a mask change is not lost. */
static struct osd_contents *contents_get(struct t23_osd_region *r)
{
    struct osd_contents *c;
    int heap;

    for (;;) {
        heap = 0;
        c = !r->own[0].refs ? &r->own[0] : !r->own[1].refs ? &r->own[1] : NULL;
        if (!c) {
            heap = 1;
            c = malloc(sizeof(*c));
        }
        if (c)
            break;
        pthread_cond_wait(&osd_idle, &osd_lock);
    }
    memset(c, 0, sizeof(*c));
    c->refs = 1;
    c->heap = heap;
    c->active = -1;
    return c;
}

/* Is a picture being drawn from the caller's memory: that of c (NULL any), in
 * the group (< 0 any)?  Called with osd_lock held. */
static int foreign_in_use(const struct osd_contents *c, int group)
{
    const struct osd_job *job;
    int i;

    for (job = osd_jobs; job; job = job->next)
        for (i = 0; (group < 0 || job->group == group) && i < job->n; i++)
            if (job->snap[i].c->foreign && (!c || job->snap[i].c == c))
                return 1;
    return 0;
}

/* The region left the group or is hidden in it: wait for its last picture if
 * that reads the caller's memory.  Called with osd_lock held. */
static void foreign_wait(struct t23_osd_region *r, int group)
{
    struct osd_contents *c = r->cur;

    if (!c->foreign)
        return;
    c->refs++;
    while (foreign_in_use(c, group))
        pthread_cond_wait(&osd_idle, &osd_lock);
    contents_put(c);
}

static int picture_format_ok(int type, int fmt)
{
    if (type == OSD_REG_BITMAP)
        return 1;                   /* 1 bpp, whatever fmt says */
#if defined(PLATFORM_T32)
    if (fmt == T23_OSD_PIX_2BIT)
        return 1;                   /* 2 bpp, the IPU draws it as is */
#endif
    return fmt == T23_OSD_PIX_BGRA || fmt == T23_OSD_PIX_ARGB ||
           fmt == T23_OSD_PIX_RGBA || fmt == T23_OSD_PIX_ABGR ||
           fmt == T23_OSD_PIX_RGB555LE || fmt == T23_OSD_PIX_BGR555LE;
}

/* does load_contents() write a bitmap of the region? */
static int needs_bitmap(const IMPOSDRgnAttr *a)
{
#if defined(PLATFORM_T33)
    (void)a;
    return 0;
#else
    return a->type == OSD_REG_PIC || a->type == OSD_REG_PIC_RMEM || a->type == OSD_REG_BITMAP;
#endif
}

/* Prepare what c->attr shows.  The caller marked the region busy, so its
 * second bitmap belongs to this thread; no lock is held. */
static void load_contents(struct t23_osd_region *r, struct osd_contents *c)
{
    const IMPOSDRgnAttr *a = &c->attr;
    const uint8_t *src = NULL;
    uint32_t w, h, size, pitch;
    struct t23_osd_bitmap *b;
    int fmt = a->type == OSD_REG_BITMAP ? T23_OSD_PIX_MONOWHITE : a->fmt;
    int next = r->last == 0 ? 1 : 0;

    switch (a->type) {
    case OSD_REG_COVER:
        c->cover_word = cover_word(a->data.coverData.color);
        return;
    case OSD_REG_HORIZONTAL_LINE:
    case OSD_REG_VERTICAL_LINE:
    case OSD_REG_RECT:
    case OSD_REG_FOUR_CORNER_RECT:
    case OSD_REG_SLASH:
        argb_to_yuv(a->data.lineRectData.color, &c->line_y, &c->line_u,
                    &c->line_v);
#if defined(PLATFORM_T32)
        /* vendor 2.2.0 osd_draw_line: the cover formula, Y without +16 */
        c->line_y = (uint8_t)(cover_word(a->data.lineRectData.color) >> 16);
#endif
        c->line_visible = (a->data.lineRectData.color >> 24) != 0u;
        return;
    case OSD_REG_PIC:
    case OSD_REG_PIC_RMEM:
    case OSD_REG_BITMAP:
#if defined(PLATFORM_T33)
        /* T33 (#675): no IPU; the vendor draws from the caller's buffer at
         * every frame (osd_draw_pic), nothing to convert or copy here */
        c->foreign = 1;
        return;
#endif
        break;
    default:
        return;
    }

    /* Until a picture matching the current rect is loaded draw nothing: the
     * old one may be smaller than the new rect. */
    if (rect_size(a, &w, &h) != 0 || !picture_format_ok(a->type, a->fmt))
        return;
#if defined(PLATFORM_T32)
    /*
     * T32 2-bit OSD (vendor 2.x IMPOSD2BitAttr, PIX_FMT_2BIT): 4 pixels a
     * byte, w * h / 4 bytes (vendor CreateRgn / SetRgnAttr size), drawn by the
     * IPU itself (format 0x1c, line stride w / 4) in the two colours of
     * bitAttr; kept as is in rmem instead of converted to BGRA.
     */
    c->pic_2bit = a->type != OSD_REG_BITMAP && a->fmt == T23_OSD_PIX_2BIT;
    if (c->pic_2bit) {
        uintptr_t p = (uintptr_t)a->data.picData.pData;
        uint32_t phys;

        if ((w & 3u) || !p)
            return;
        size = w * h / 4u;
        if (a->type == OSD_REG_PIC_RMEM) {
            phys = DMA_VirtToPhys((const void *)p);
            src = phys == (uint32_t)p ? DMA_PhysToVirt(phys) : (const uint8_t *)p;
            phys = src ? DMA_VirtToPhys(src) : 0;
            if (phys && phys != (uint32_t)(uintptr_t)src) {
                DMA_RmemFlushCache((void *)(uintptr_t)src, size, 1);
                c->pic_phys = phys;
                c->pic_pitch = w;
                c->active = 2;
                c->foreign = 1;
            }
            return;
        }
        src = (const uint8_t *)p;
        b = &r->bitmap[next];
        if (b->size < size) {
            IMPDMABufferInfo info;

            if (b->phys)
                DMA_FreePhys(b->phys);
            memset(b, 0, sizeof(*b));
            memset(&info, 0, sizeof(info));
            if (DMA_AllocDescriptor(&info, (int)size, "osd-2bit") != 0 ||
                !info.virt_addr || !info.phys_addr) {
                IMP_LOG(LOG_WARNING, "OSD", "no rmem for a %ux%u 2-bit OSD picture", w, h);
                return;
            }
            b->virt = (uint8_t *)(uintptr_t)info.virt_addr;
            b->phys = info.phys_addr;
            b->size = size;
        }
        memcpy(b->virt, src, size);
        DMA_RmemFlushCache(b->virt, size, 1);
        c->active = next;
        c->pic_phys = b->phys;
        c->pic_pitch = w;
        return;
    }
#endif
    if (a->type == OSD_REG_PIC_RMEM) {
        /* The picture already is in rmem (IMP_OSD_Alloc returns its
         * physical address; a virtual rmem address is accepted too). */
        uintptr_t p = (uintptr_t)a->data.picData.pData;
        uint32_t phys = DMA_VirtToPhys((const void *)p);

        if (!p)
            return;
        if (phys == (uint32_t)p) {
            src = DMA_PhysToVirt((uint32_t)p);
            if (!src)
                return;
        } else {
            src = (const uint8_t *)p;
        }
        if (fmt == T23_OSD_PIX_BGRA && (!OSD_PIC_PADDED || t23_osd_pic_pitch(w) == w)) {
            c->pic_phys = DMA_VirtToPhys(src);
            if (c->pic_phys && c->pic_phys != (uint32_t)(uintptr_t)src) {
                /* make CPU writes of the caller visible to the IPU */
                DMA_RmemFlushCache((void *)(uintptr_t)src, w * h * 4u, 1);
                c->pic_pitch = w;
                c->active = 2;      /* in place, no own bitmap */
                c->foreign = 1;
            } else {
                c->pic_phys = 0;
            }
            return;
        }
    } else {
        src = a->type == OSD_REG_BITMAP ? a->data.bitmapData
                                        : a->data.picData.pData;
    }
    if (!src)
        return;

    pitch = osd_pic_pitch(w);
    size = pitch * h * 4u;
    b = &r->bitmap[next];
    if (b->size < size) {
        IMPDMABufferInfo info;

        if (b->phys)
            DMA_FreePhys(b->phys);
        memset(b, 0, sizeof(*b));
        memset(&info, 0, sizeof(info));
        if (DMA_AllocDescriptor(&info, (int)size, "osd-bitmap") != 0 ||
            !info.virt_addr || !info.phys_addr) {
            IMP_LOG(LOG_WARNING, "OSD", "no rmem for a %ux%u OSD picture", w, h);
            return;
        }
        b->virt = (uint8_t *)(uintptr_t)info.virt_addr;
        b->phys = info.phys_addr;
        b->size = size;
    }
    t23_osd_pack(b->virt, pitch, src, w, h, fmt);
    DMA_RmemFlushCache(b->virt, size, 1 /* write back */);
    c->active = next;
    c->pic_phys = b->phys;
    c->pic_pitch = pitch;
}

/* New attribute (or only new data) of a region; *shown: is it shown now?
 * The lock is not held while a picture is copied; a second picture update of
 * the same region within one frame waits until that frame is drawn. */
static int region_update(IMPRgnHandle handle, const IMPOSDRgnAttr *attr, const IMPOSDRgnAttrData *data, int *shown)
{
    struct t23_osd_region *r;
    struct osd_contents *c, *old;

    pthread_mutex_lock(&osd_lock);
    while ((r = region_of(handle)) && r->busy)
        pthread_cond_wait(&osd_idle, &osd_lock);
    if (!r) {
        pthread_mutex_unlock(&osd_lock);
        return T23_OSD_ERR_UNEXIST;
    }
    r->busy = 1;                    /* nobody destroys it now */
    c = contents_get(r);
    if (attr) {
        rgn_attr_copy(&c->attr, attr);
    } else {
        c->attr = r->cur->attr;
        c->attr.data = *data;
    }
    while (needs_bitmap(&c->attr) && r->bitmap[r->last == 0 ? 1 : 0].pins)
        pthread_cond_wait(&osd_idle, &osd_lock);
    pthread_mutex_unlock(&osd_lock);

    load_contents(r, c);

    pthread_mutex_lock(&osd_lock);
    old = r->cur;
    r->cur = c;
    if (c->active == 0 || c->active == 1)
        r->last = c->active;
    if (attr)
        r->mask_out = 0;
    r->gen = ++osd_region_gen;
    *shown = 0;
    for (int g = 0; g < T23_OSD_GROUPS; g++)
        *shown |= (r->registered & (1u << g)) && r->grp[g].show;
    while (old->foreign && foreign_in_use(old, -1))
        pthread_cond_wait(&osd_idle, &osd_lock);
    contents_put(old);
    r->busy = 0;
    pthread_cond_broadcast(&osd_idle);
    pthread_mutex_unlock(&osd_lock);
    return 0;
}

/*
 * A shown cover or mosaic is a privacy mask: when it is not in the picture the
 * application gets one warning per region and group (why != NULL), again after
 * it was drawn in between or its attribute was set (#2447): LOG_WARNING
 * outside the picture, LOG_ERR when it is in the picture and nothing could
 * draw it (#2452).
 */
static void osd_mask_note(struct osd_snap *s, int prio, const char *why, uint32_t w, uint32_t h)
{
    static unsigned int notes;
    const IMPOSDRgnAttr *a = &s->c->attr;
    int report;

    if (s->mask_out == (why != NULL))
        return;
    s->mask_out = why != NULL;
    pthread_mutex_lock(&osd_lock);
    /* an attribute was set meanwhile: the next picture tells */
    report = s->r->gen == s->gen && (int)(s->r->mask_out >> s->group & 1u) != s->mask_out;
    if (report)
        s->r->mask_out ^= 1u << s->group;
    /* a group drawn into two kinds of pictures in turn must not flood the log */
    report = report && why && (notes++ < 64u || notes % 1000u == 0u);
    pthread_mutex_unlock(&osd_lock);
    if (!report)
        return;
    if (a->type == OSD_REG_MOSAIC)
        IMP_LOG(prio, "OSD", "group %d region %d: mosaic (%d,%d) %dx%d not drawn, %s (frame %ux%u)", s->group,
                s->handle, a->mosaicAttr.x, a->mosaicAttr.y, a->mosaicAttr.mosaic_width,
                a->mosaicAttr.mosaic_height, why, w, h);
    else
        IMP_LOG(prio, "OSD", "group %d region %d: cover (%d,%d)-(%d,%d) not drawn, %s (frame %ux%u)", s->group,
                s->handle, a->rect.p0.x, a->rect.p0.y, a->rect.p1.x, a->rect.p1.y, why, w, h);
}

/* every shown mask of the group is missing from this picture */
static void osd_mask_note_all(struct osd_snap *snap, int n, const char *why, uint32_t w, uint32_t h)
{
    int i;

    for (i = 0; i < n; i++)
        if (snap[i].c->attr.type == OSD_REG_COVER || snap[i].c->attr.type == OSD_REG_MOSAIC)
            osd_mask_note(&snap[i], LOG_ERR, why, w, h);
}

/* ---- snapshot of the shown regions ------------------------------------ */

static int osd_rgn_shown(const struct t23_osd_region *r, int group)
{
    return r && r->created && (r->registered & (1u << group)) && r->grp[group].show;
}

static void osd_snap_free(struct osd_snap *snap, const struct osd_snap *few)
{
    if (snap == osd_snap_spare)
        pthread_mutex_unlock(&osd_snap_spare_lock);
    else if (snap != few)
        free(snap);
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
                n += osd_rgn_shown(osd_regions[i], group);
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
        if (!snap) {                /* a privacy mask must not depend on the heap */
            pthread_mutex_lock(&osd_snap_spare_lock);
            snap = osd_snap_spare;
            cap = T23_OSD_REGIONS;
        }
        pthread_mutex_lock(&osd_lock);
    }
    for (i = 0, n = 0; i < osd_region_top; i++) {
        struct t23_osd_region *r = osd_regions[i];
        struct osd_snap *s;
        void *item;
        int j, pick;

        if (!osd_rgn_shown(r, group))
            continue;
        pick = osd_ts_pick(r->ts, job->ts, ts_put, &item);
        if (pick == OSD_TS_HIDE)
            continue;
        for (j = n; j > 0 && (int)(snap[j - 1].seq - r->seq[group]) > 0; j--)
            snap[j] = snap[j - 1];
        s = &snap[j];
        n++;
        s->seq = r->seq[group];
        s->handle = i;
        s->group = group;
        s->gen = r->gen;
        s->r = r;
        s->c = pick == OSD_TS_ITEM ? item : r->cur;
        s->g = r->grp[group];
        s->mask_out = (int)(r->mask_out >> group & 1u);
        r->jobs++;
        s->c->refs++;
        if (s->c->active == 0 || s->c->active == 1)
            r->bitmap[s->c->active].pins++;
    }
    if (!n) {                       /* their time has not come */
        pthread_mutex_unlock(&osd_lock);
        osd_snap_free(snap, few);
        return 0;
    }
    job->group = group;
    job->snap = snap;
    job->n = n;
    job->next = osd_jobs;
    osd_jobs = job;
    pthread_mutex_unlock(&osd_lock);
    *out = snap;
    return n;
}

static void osd_job_end(struct osd_job *job)
{
    struct osd_job **at;
    int i;

    pthread_mutex_lock(&osd_lock);
    for (i = 0; i < job->n; i++) {
        const struct osd_snap *s = &job->snap[i];

        if (s->c->active == 0 || s->c->active == 1)
            s->r->bitmap[s->c->active].pins--;
        contents_put(s->c);
        s->r->jobs--;
    }
    for (at = &osd_jobs; *at != job; at = &(*at)->next)
        ;
    *at = job->next;
    pthread_cond_broadcast(&osd_idle);
    pthread_mutex_unlock(&osd_lock);
}

/* ---- CPU drawing into the NV12 frame --------------------------------- */

typedef struct {
    uint8_t *y;
    uint8_t *uv;
    uint32_t w, h;
    uint32_t pitch;                 /* line stride in bytes, >= w */
    uint32_t band_y0, band_y1;      /* rows written, for the cache flush */
} T23Frame;

static void fill_box(T23Frame *f, int x0, int y0, int x1, int y1,
                     uint8_t yy, uint8_t u, uint8_t v)
{
    int x, y;

    if (x0 < 0) x0 = 0;
    if (y0 < 0) y0 = 0;
    if (x1 >= (int)f->w) x1 = (int)f->w - 1;
    if (y1 >= (int)f->h) y1 = (int)f->h - 1;
    if (x0 > x1 || y0 > y1)
        return;
    for (y = y0; y <= y1; y++)
        memset(f->y + (uint32_t)y * f->pitch + (uint32_t)x0, yy,
               (size_t)(x1 - x0 + 1));
    for (y = y0 & ~1; y <= y1; y += 2) {
        uint8_t *p = f->uv + (uint32_t)(y / 2) * f->pitch;

        for (x = x0 & ~1; x <= x1; x += 2) {
            p[x] = u;
            p[x + 1] = v;
        }
    }
    if ((uint32_t)y0 < f->band_y0)
        f->band_y0 = (uint32_t)y0;
    if ((uint32_t)y1 + 1u > f->band_y1)
        f->band_y1 = (uint32_t)y1 + 1u;
}

/* corners or end points of a line-type region in a frame of w x h, with the
 * group attributes (openimp_t23_osd_place.h); -1: not drawn.
 * Horizontal / vertical line: T40 / T41 line.p0 and linelength (T41 1.2.5
 * osd.c.o 0x15f0-0x19d4), T23 / T32 / T33 from rect.p0 to rect.p1 like a slash,
 * line and linelength are not read (T23 1.3.0 osd_draw_line 0x144, #2448). */
static int line_box(const IMPOSDRgnAttr *a, const IMPOSDGrpRgnAttr *g, uint32_t w, uint32_t h,
                    struct t23_osd_box *b)
{
    b->x0 = a->rect.p0.x;
    b->y0 = a->rect.p0.y;
    b->x1 = a->rect.p1.x;
    b->y1 = a->rect.p1.y;
#if defined(PLATFORM_T40) || defined(PLATFORM_T41)
    if (a->type == OSD_REG_HORIZONTAL_LINE || a->type == OSD_REG_VERTICAL_LINE) {
        int len = (int)a->data.lineRectData.linelength;

        if (len <= 0)
            len = a->type == OSD_REG_HORIZONTAL_LINE ? a->rect.p1.x - a->rect.p0.x + 1
                                                     : a->rect.p1.y - a->rect.p0.y + 1;
        b->x0 = b->x1 = a->line.p0.x;
        b->y0 = b->y1 = a->line.p0.y;
        if (a->type == OSD_REG_HORIZONTAL_LINE)
            b->x1 += len - 1;
        else
            b->y1 += len - 1;
    } else
#endif
    if (a->type != OSD_REG_RECT && a->type != OSD_REG_FOUR_CORNER_RECT && b->x0 == b->x1 && b->y0 == b->y1)
        return -1;                  /* vendor osd_draw_line: equal points draw nothing */
    if (!t23_osd_place_plain(g) && t23_osd_place_line(a, g, (int)w, (int)h, b) != 0)
        return -1;
#if !defined(PLATFORM_T40) && !defined(PLATFORM_T41)
    if ((a->type == OSD_REG_HORIZONTAL_LINE && b->y0 == b->y1) ||
        (a->type == OSD_REG_VERTICAL_LINE && b->x0 == b->x1))
        t23_osd_sort(b);
#endif
    return 0;
}

static void draw_line_region(T23Frame *f, const struct osd_contents *r,
                             const IMPOSDGrpRgnAttr *g)
{
    const IMPOSDRgnAttr *a = &r->attr;
    int lw = (int)a->data.lineRectData.linewidth;
    int corner = (int)a->data.lineRectData.rectlinelength;
    struct t23_osd_box b;
    int x0, y0, x1, y1, type = (int)a->type;
    uint8_t Y = r->line_y, U = r->line_u, V = r->line_v;

    if (!r->line_visible || line_box(a, g, f->w, f->h, &b) != 0)
        return;
    x0 = b.x0;
    y0 = b.y0;
    x1 = b.x1;
    y1 = b.y1;
    if (lw <= 0)
        lw = 1;
    /* a line type whose rectangle is not flat is a slash (vendor) */
    if ((type == OSD_REG_HORIZONTAL_LINE && y0 != y1) || (type == OSD_REG_VERTICAL_LINE && x0 != x1))
        type = OSD_REG_SLASH;
    switch (type) {
    case OSD_REG_HORIZONTAL_LINE:
        fill_box(f, x0, y0, x1, y0 + lw - 1, Y, U, V);
        break;
    case OSD_REG_VERTICAL_LINE:
        fill_box(f, x0, y0, x0 + lw - 1, y1, Y, U, V);
        break;
    case OSD_REG_RECT:
#if defined(PLATFORM_T32)
        /* vendor 2.2.0 osd_draw_rect: four lines lw wide centred on the
         * edges (edge - lw/2 .. edge - lw/2 + lw - 1), checked in QEMU */
        x0 -= lw / 2;
        y0 -= lw / 2;
        x1 += lw - 1 - lw / 2;
        y1 += lw - 1 - lw / 2;
#endif
        fill_box(f, x0, y0, x1, y0 + lw - 1, Y, U, V);
        fill_box(f, x0, y1 - lw + 1, x1, y1, Y, U, V);
        fill_box(f, x0, y0, x0 + lw - 1, y1, Y, U, V);
        fill_box(f, x1 - lw + 1, y0, x1, y1, Y, U, V);
        break;
    case OSD_REG_FOUR_CORNER_RECT:
        if (corner <= 0)
            corner = (x1 - x0 + 1) / 4;
        fill_box(f, x0, y0, x0 + corner - 1, y0 + lw - 1, Y, U, V);
        fill_box(f, x0, y0, x0 + lw - 1, y0 + corner - 1, Y, U, V);
        fill_box(f, x1 - corner + 1, y0, x1, y0 + lw - 1, Y, U, V);
        fill_box(f, x1 - lw + 1, y0, x1, y0 + corner - 1, Y, U, V);
        fill_box(f, x0, y1 - lw + 1, x0 + corner - 1, y1, Y, U, V);
        fill_box(f, x0, y1 - corner + 1, x0 + lw - 1, y1, Y, U, V);
        fill_box(f, x1 - corner + 1, y1 - lw + 1, x1, y1, Y, U, V);
        fill_box(f, x1 - lw + 1, y1 - corner + 1, x1, y1, Y, U, V);
        break;
    case OSD_REG_SLASH: {
        /* p0 to p1, Bresenham with a square pen */
        int dx = x1 > x0 ? x1 - x0 : x0 - x1, sx = x0 < x1 ? 1 : -1;
        int dy = y1 > y0 ? y0 - y1 : y1 - y0, sy = y0 < y1 ? 1 : -1;
        int err = dx + dy, steps = 0, e2;

        for (;;) {
            fill_box(f, x0, y0, x0 + lw - 1, y0 + lw - 1, Y, U, V);
            if ((x0 == x1 && y0 == y1) || ++steps > 8192)
                break;
            /* both tests on the error of this step (#2448) */
            e2 = 2 * err;
            if (e2 >= dy) { err += dy; x0 += sx; }
            if (e2 <= dx) { err += dx; y0 += sy; }
        }
        break;
    }
    default:
        break;
    }
}

/* Vendor IMP_OSD_SetMosaic: luma only, every pixel of a mosaic cell takes
 * the value of the cell's top-left pixel. */
static int mosaic(uint8_t *frame, const IMPOSDMosaicAttr *m, int stride)
{
    int i, j, cell;

    /* beyond vendor (O-15): the vendor tests the right and bottom edge
     * only, in 32 bits; a negative x / y writes in front of the frame */
    if (m->x < 0 || m->y < 0 || m->mosaic_width < 0 || m->mosaic_height < 0 ||
        (long long)m->x + m->mosaic_width > m->frame_width ||
        (long long)m->y + m->mosaic_height > m->frame_height)
        return T23_OSD_ERR_NOT_SUPPORT;
    if (((m->x | m->y | m->mosaic_width | m->mosaic_height | m->frame_width |
          m->frame_height) & 1) || m->mosaic_min_size <= 0)
        return T23_OSD_ERR_NOT_SUPPORT;
    cell = m->mosaic_min_size;
    for (i = 0; i < m->mosaic_width; i++) {
        int sx = i - i % cell;

        for (j = 0; j < m->mosaic_height; j++) {
            int sy = j - j % cell;

            frame[(m->y + j) * stride + m->x + i] =
                frame[(m->y + sy) * stride + m->x + sx];
        }
    }
    return 0;
}

/* A mosaic region of the group: the part in the frame is drawn (#2447, beyond
 * vendor: one row or column over the edge and the vendor draws nothing).
 * -1: not drawn. */
static int mosaic_region(struct osd_snap *s, T23Frame *f, IMPOSDMosaicAttr *m)
{
    const IMPOSDMosaicAttr *a = &s->c->attr.mosaicAttr;
    long long x1 = (long long)a->x + a->mosaic_width, y1 = (long long)a->y + a->mosaic_height;

    *m = *a;
    m->frame_width = (int)f->w;
    m->frame_height = (int)f->h;
    if (a->mosaic_width > 0 && a->mosaic_height > 0) {
        m->x = a->x < 0 ? a->x & 1 : a->x;
        m->y = a->y < 0 ? a->y & 1 : a->y;
        x1 = x1 > m->frame_width ? m->frame_width : x1;
        y1 = y1 > m->frame_height ? m->frame_height : y1;
        if (x1 <= m->x || y1 <= m->y) {
            osd_mask_note(s, LOG_WARNING, "outside the frame", f->w, f->h);
            return -1;
        }
        m->mosaic_width = (int)(x1 - m->x);
        m->mosaic_height = (int)(y1 - m->y);
    }
    if (mosaic(f->y, m, (int)f->pitch) != 0) {
        osd_mask_note(s, LOG_ERR, "odd or empty size", f->w, f->h);
        return -1;
    }
    osd_mask_note(s, 0, NULL, 0, 0);
    return 0;
}

int IMP_OSD_SetMosaic(unsigned char *frame_virAddr, IMPOSDMosaicAttr *attr)
{
    if (!frame_virAddr || !attr)
        return T23_OSD_ERR_NULL_PTR;
    return mosaic(frame_virAddr, attr, attr->frame_width);
}

/* ---- per-frame application -------------------------------------------- */

static void ipu_log_event(int ev)
{
    if (ev == T23_OSD_IPU_WENT_DOWN)
        IMP_LOG(LOG_WARNING, "OSD", "T23 OSD: /dev/ipu not usable: covers are drawn by the CPU, pictures are "
                "missing; trying again every %d to %d frames", T23_OSD_IPU_RETRY_FRAMES, T23_OSD_IPU_RETRY_MAX);
    else if (ev == T23_OSD_IPU_CAME_BACK)
        IMP_LOG(LOG_NOTICE, "OSD", "T23 OSD: /dev/ipu works again");
}

/* /dev/ipu for the jobs of one picture (ipu_end() after them) or -1.
 * O-10: retried open, see openimp_t23_osd_ipu.h */
static int ipu_begin(void)
{
    int ev, fd;

#if defined(PLATFORM_T33)
    /* T33 (#675): no IPU block; vendor 2.0.2.1 never uses /dev/ipu there */
    return -1;
#endif
    pthread_mutex_lock(&osd_ipu_lock);
    fd = t23_osd_ipu_get(&osd_ipu, osd_ipu_dev_open, &ev);
    if (fd >= 0)
        osd_ipu_dev_use(fd, 1);
    pthread_mutex_unlock(&osd_ipu_lock);
    if (fd < 0)
        ipu_log_event(ev);
    return fd;
}

/* The result of a job; 1: no more jobs for this picture. */
static int ipu_done(int fd, int rc)
{
    int ev = T23_OSD_IPU_OK, stop;

    pthread_mutex_lock(&osd_ipu_lock);
    if (fd == osd_ipu.fd)
        stop = t23_osd_ipu_done(&osd_ipu, rc, osd_ipu_dev_close, &ev);
    else
        stop = rc < 0;              /* another thread closed it: counted there */
    pthread_mutex_unlock(&osd_ipu_lock);
    ipu_log_event(ev);
    return stop;
}

static void ipu_end(int fd)
{
    if (fd < 0)
        return;
    pthread_mutex_lock(&osd_ipu_lock);
    osd_ipu_dev_use(fd, -1);
    pthread_mutex_unlock(&osd_ipu_lock);
}

static int region_draws_ipu(const struct osd_contents *r)
{
    if (r->attr.type == OSD_REG_COVER)
        return 1;
    return (r->attr.type == OSD_REG_PIC || r->attr.type == OSD_REG_PIC_RMEM ||
            r->attr.type == OSD_REG_BITMAP) && r->active >= 0 && r->pic_phys;
}

#if defined(PLATFORM_T33)
/*
 * T33 (#675): the OSD group update of vendor libimp 2.0.2.1 for chip type 1
 * (static function 0x170794, region-type jump table 0x1dc004): every shown
 * region of the group in turn, drawn by the CPU into the NV12 frame; no IPU.
 * Pictures osd_draw_pic, covers and bitmaps as in the update itself
 * (openimp_t33_osd_sw.c), lines / rectangles / slashes and mosaics with the
 * CPU drawers below; the four-corner rectangle and the ISP types are not drawn
 * by this update (the ISP draws its own).
 */
/* T33 (#737): the cache work of one row band [y0, y1) of the frame (luma
 * rows and their chroma rows), dir 2 invalidate before / 1 write back after */
static void osd_t33_flush_band(const T23Frame *f, uint32_t y0, uint32_t y1, int dir)
{
    if (y1 <= y0)
        return;
    DMA_RmemFlushCache(f->y + y0 * f->pitch, (y1 - y0) * f->pitch, dir);
    DMA_RmemFlushCache(f->uv + y0 / 2u * f->pitch, (y1 - y0) / 2u * f->pitch, dir);
}

static void osd_apply_draw_t33(struct osd_snap *snap, int total, uint32_t width, uint32_t height, uint32_t virt, uint32_t pitch)
{
    int order[T23_OSD_REGIONS];
    uint16_t bands[T23_OSD_REGIONS][2];     /* merged even-aligned row bands, ascending */
    int count = 0, nb = 0, i;
    uint32_t bg_h = (height + 15u) & ~15u;
    T33OsdFrame sf;
    T23Frame f;

    if (!virt)
        return;
    for (i = 0; i < total; i++) {
        int j;

        for (j = count; j > 0 && snap[order[j - 1]].g.layer > snap[i].g.layer; j--)
            order[j] = order[j - 1];
        order[j] = i;
        count++;
    }
    if (!count)
        return;
    sf.width = (int32_t)width;
    sf.height = (int32_t)height;
    sf.virt = (uint8_t *)(uintptr_t)virt;
    memset(&f, 0, sizeof(f));
    f.y = sf.virt;
    f.uv = f.y + pitch * bg_h;
    f.w = width;
    f.pitch = pitch;
    f.h = height;
    /* rows the regions can touch (scaled, offset, clamped), for the cache work */
    {
        uint32_t lo = height, hi = 0;

        for (i = 0; i < count; i++) {
            const struct osd_contents *r = snap[order[i]].c;
            const IMPOSDGrpRgnAttr *g = &snap[order[i]].g;
            float sy = g->scaley == 0.0f ? 1.0f : g->scaley;
            int32_t a, b;

            if (r->attr.type == OSD_REG_MOSAIC) {
                a = r->attr.mosaicAttr.y;
                b = a + r->attr.mosaicAttr.mosaic_height;
            } else if (r->attr.type != OSD_REG_PIC && r->attr.type != OSD_REG_PIC_RMEM &&
                       r->attr.type != OSD_REG_COVER && r->attr.type != OSD_REG_BITMAP) {
                /* lines: the drawn corners plus the line width (O-16) */
                int32_t lw = (int32_t)r->attr.data.lineRectData.linewidth;
                struct t23_osd_box l;

                if (line_box(&r->attr, g, width, height, &l) != 0)
                    continue;
                if ((r->attr.type == OSD_REG_HORIZONTAL_LINE && l.y0 == l.y1) ||
                    (r->attr.type == OSD_REG_VERTICAL_LINE && l.x0 == l.x1)) {
                    a = l.y0;
                    b = r->attr.type == OSD_REG_VERTICAL_LINE ? l.y1 + 1 : a + (lw > 0 ? lw : 1);
                } else {
                    a = (l.y0 < l.y1 ? l.y0 : l.y1) - lw;
                    b = (l.y0 > l.y1 ? l.y0 : l.y1) + lw + 1;
                }
            } else {
                a = (int32_t)((float)r->attr.rect.p0.y * sy) + g->offPos.y;
                b = (int32_t)((float)r->attr.rect.p1.y * sy) + g->offPos.y;
                if (a > b) {
                    int32_t t = a;
                    a = b;
                    b = t;
                }
                b++;
                if (r->attr.type == OSD_REG_BITMAP)
                    b = (int32_t)height;   /* clamped by the drawer, offset not scaled */
                if (r->attr.type == OSD_REG_COVER) {
                    struct t23_osd_box c;

                    if (t23_osd_place_cover(&r->attr, g, (int)width, (int)height, &c) != 0) {
                        osd_mask_note(&snap[order[i]], LOG_WARNING, "outside the frame", width, height);
                        continue;
                    }
                    osd_mask_note(&snap[order[i]], 0, NULL, 0, 0);
                    a = c.y0;
                    b = c.y1 + 1;
                }
            }
            a = a < 0 ? 0 : a;
            b = b > (int32_t)height ? (int32_t)height : b;
            if (a < b) {
                /* the region's own band (#737: a top text and a bottom logo
                 * no longer flush every row between them), kept sorted and
                 * merged with the bands it overlaps or touches */
                uint32_t ba = (uint32_t)a & ~1u, bb = ((uint32_t)b + 1u) & ~1u;
                int j, k;

                lo = (uint32_t)a < lo ? (uint32_t)a : lo;
                hi = (uint32_t)b > hi ? (uint32_t)b : hi;
                for (j = 0; j < nb && bands[j][1] < ba; j++)
                    ;
                if (j < nb && bands[j][0] <= bb) {
                    if (ba < bands[j][0])
                        bands[j][0] = (uint16_t)ba;
                    if (bb > bands[j][1])
                        bands[j][1] = (uint16_t)bb;
                    for (k = j + 1; k < nb && bands[k][0] <= bands[j][1]; k++)
                        if (bands[k][1] > bands[j][1])
                            bands[j][1] = bands[k][1];
                    if (k > j + 1) {
                        memmove(&bands[j + 1], &bands[k], (size_t)(nb - k) * sizeof(bands[0]));
                        nb -= k - j - 1;
                    }
                } else {
                    memmove(&bands[j + 1], &bands[j], (size_t)(nb - j) * sizeof(bands[0]));
                    bands[j][0] = (uint16_t)ba;
                    bands[j][1] = (uint16_t)bb;
                    nb++;
                }
            }
        }
        if (lo >= hi) {
            /* no row to draw: a mosaic above or below the frame is still reported (#2480) */
            for (i = 0; i < count; i++) {
                IMPOSDMosaicAttr m;

                if (snap[order[i]].c->attr.type == OSD_REG_MOSAIC)
                    (void)mosaic_region(&snap[order[i]], &f, &m);
            }
            return;
        }
        f.band_y0 = lo & ~1u;
        f.band_y1 = (hi + 1u) & ~1u;
    }
    /* the CPU reads the frame the ISP wrote: drop stale cache lines first */
    for (i = 0; i < nb; i++)
        osd_t33_flush_band(&f, bands[i][0], bands[i][1], 2);
    for (i = 0; i < count; i++) {
        struct osd_contents *r = snap[order[i]].c;
        IMPOSDGrpRgnAttr *g = &snap[order[i]].g;    /* the drawers set scale 0 to 1 */
        T33OsdRgn *v = (T33OsdRgn *)(void *)&r->attr;
        IMPOSDMosaicAttr m;

        switch (r->attr.type) {
        case OSD_REG_PIC:
        case OSD_REG_PIC_RMEM: {
            void *p = r->attr.data.picData.pData;
            uint32_t phys = p ? DMA_VirtToPhys(p) : 0;

            /* an rmem picture given by its physical address (IMP_OSD_Alloc) */
            if (p && phys == (uint32_t)(uintptr_t)p && DMA_PhysToVirt(phys)) {
                T33OsdRgn tmp = *v;

                tmp.data = (void *)DMA_PhysToVirt(phys);
                (void)t33_osd_draw_pic(&sf, &tmp, (T33OsdGrp *)(void *)g);
            } else {
                (void)t33_osd_draw_pic(&sf, v, (T33OsdGrp *)(void *)g);
            }
            break;
        }
        case OSD_REG_COVER:
            (void)t33_osd_draw_cover(&sf, v, (T33OsdGrp *)(void *)g, r->attr.data.coverData.color);
            break;
        case OSD_REG_BITMAP:
            (void)t33_osd_draw_bitmap(&sf, v, (const T33OsdGrp *)(const void *)g);
            break;
        case OSD_REG_MOSAIC:
            (void)mosaic_region(&snap[order[i]], &f, &m);
            break;
        case OSD_REG_HORIZONTAL_LINE:
        case OSD_REG_VERTICAL_LINE:
        case OSD_REG_RECT:
        case OSD_REG_SLASH:
            draw_line_region(&f, r, g);
            break;
        default:
            break;
        }
    }
    /* write the drawn rows back for the encoder / JPEG DMA; rows a line
     * drawer reported outside the precomputed union (f.band_*) as well */
    for (i = 0; i < nb; i++)
        osd_t33_flush_band(&f, bands[i][0], bands[i][1], 1);
    osd_t33_flush_band(&f, f.band_y0 & ~1u, bands[0][0], 1);
    osd_t33_flush_band(&f, bands[nb - 1][1], (f.band_y1 + 1u) & ~1u, 1);
}
#endif

/*
 * Where the IPU draws a cover, picture or bitmap region: its rectangle, or
 * the place the group attributes give (openimp_t23_osd_place.h).  -1: not
 * drawn.
 *
 * Cover: its part in the frame.  Picture or bitmap: the smallest corner has to
 * be in the frame (vendor), what is over the right / bottom edge is cut.
 *
 * The IPU has one word for the width and the line pitch of a picture.  The
 * vendor puts the scaled / clamped width there, which shears a picture that
 * is scaled or hangs over the frame edge (and reads behind it with a scale
 * above 1).  Here a picture keeps its own width and pitch: it is never
 * scaled, only its height is limited to the vendor's box (beyond vendor).
 */
static int area_box(const struct osd_contents *r, const IMPOSDGrpRgnAttr *g, uint32_t width,
                    uint32_t height, struct t23_osd_box *b)
{
    const IMPOSDRgnAttr *a = &r->attr;
    int plain = t23_osd_place_plain(g);
    uint32_t w, h;

    if (a->type == OSD_REG_COVER)
        return t23_osd_place_cover(a, g, (int)width, (int)height, b);
    if (rect_size(a, &w, &h) != 0 || (!plain && t23_osd_place_area(a, g, (int)width, (int)height, b) != 0))
        return -1;
    if (plain || T23_OSD_PLACE_FIXED(a->type)) {
        b->x0 = a->rect.p0.x;
        b->y0 = a->rect.p0.y;
        b->x1 = a->rect.p1.x;
        b->y1 = a->rect.p1.y;
        t23_osd_sort(b);
        if (b->x0 < 0 || b->y0 < 0)
            return -1;
        if ((uint32_t)b->x1 < width && (uint32_t)b->y1 < height)
            return 0;
        /* over the edge with one column or row left: not drawn (vendor) */
        if ((uint32_t)b->x0 + 1u >= width || (uint32_t)b->y0 + 1u >= height || w == 1u || h == 1u)
            return -1;
        b->y1 = (uint32_t)b->y1 < height ? b->y1 : (int)height - 1;
    }
#if defined(PLATFORM_T23)
    /* the T23 jz_ipu_v13 does not cut a picture at the right edge of the
     * background, which is the line pitch: the transparent padding of the
     * picture may lie in that of the frame (1080 -> 1088, #2481) */
    width = (width + 15u) & ~15u;
    if (r->pic_pitch > width)
        return -1;
    if ((uint32_t)b->x0 + r->pic_pitch > width)
        b->x0 = (int)(width - r->pic_pitch);
#endif
    b->x1 = b->x0 + (int)w - 1;
    if ((uint32_t)(b->y1 - b->y0) >= h)
        b->y1 = b->y0 + (int)h - 1;
    return 0;
}

/* The IPU did not draw this cover (#2452): the CPU does.  The ISP wrote the
 * picture, the encoder and the next IPU job read memory. */
static void osd_cover_cpu(const struct osd_contents *r, const IMPOSDGrpRgnAttr *g, uint32_t virt, uint32_t pitch,
                          uint32_t width, uint32_t height)
{
    uint8_t *y = (uint8_t *)(uintptr_t)virt, *uv = y + pitch * ((height + 15u) & ~15u);
    uint32_t alpha = osd_cover_alpha(r->cover_word, g->gAlphaEn > 0, (uint32_t)g->fgAlhpa);
    uint32_t y0, y1;
    struct t23_osd_box b;

#if defined(PLATFORM_T32)
    /* the vendor's T32 cover job selects the global alpha, whatever gAlphaEn */
    if (alpha < ((uint32_t)g->fgAlhpa & 0xffu))
        alpha = (uint32_t)g->fgAlhpa & 0xffu;
#endif
    if (!alpha || area_box(r, g, width, height, &b) != 0)
        return;
    y0 = (uint32_t)b.y0;
    y1 = (uint32_t)b.y1 + 1u;
    DMA_RmemFlushCache(y + y0 * pitch, (y1 - y0) * pitch, 0 /* write back + invalidate */);
    DMA_RmemFlushCache(uv + y0 / 2u * pitch, ((y1 + 1u) / 2u - y0 / 2u) * pitch, 0);
    osd_cover_fill(y, uv, pitch, &b, r->cover_word, alpha);
    DMA_RmemFlushCache(y + y0 * pitch, (y1 - y0) * pitch, 1 /* write back */);
    DMA_RmemFlushCache(uv + y0 / 2u * pitch, ((y1 + 1u) / 2u - y0 / 2u) * pitch, 1);
}

#if defined(PLATFORM_T41)
/* The T41 IPU driver cuts a region at background width - 1 / height - 1
 * (ingenic_ipu_v13.c _ipu_set_osd_chx_route) and draws 100x100 pixels when
 * nothing is left: such a region must not go there. */
#define OSD_IPU_NO_SIZE(b, bg_w, bg_h) \
    ((uint32_t)(b)->x0 + 1u >= (bg_w) || (uint32_t)(b)->y0 + 1u >= (bg_h))
#else
#define OSD_IPU_NO_SIZE(b, bg_w, bg_h) 0
#endif

static void osd_apply_draw(int group, void *frame)
{
    const uint8_t *fi = frame;
    uint32_t width, height, phys, virt, bg_h, pitch, fsize;
    struct osd_snap few[OSD_SNAP_STACK], *snap;
    struct osd_job job;
    int ipu_fd = -1, ipu_ok;
    int known = 0;                  /* the pitch comes from FrameSource */
    int total, count = 0, i, cpu_covers = 0;
    T23Frame f;

    if (!valid_group(group) || !t23_osd_enabled())
        return;
    if (!frame) {                   /* IVDC: the picture never is in memory */
        job.phys = job.virt = 0;
        job.ts = 0;
        total = osd_job_begin(group, &job, few, &snap);
        if (total) {
            osd_mask_note_all(snap, total, "the channel runs in direct (IVDC) mode", 0, 0);
            osd_job_end(&job);
            osd_snap_free(snap, few);
        }
        return;
    }
    memcpy(&width, fi + 0x08, 4);
    memcpy(&height, fi + 0x0c, 4);
    memcpy(&phys, fi + 0x18, 4);
    memcpy(&virt, fi + 0x1c, 4);
    /* An I2D-rotated frame (T40/T41 90/270) is portrait and its lines sit at
     * the I2D output pitch (ALIGN32), not at the width: the IPU and the CPU
     * draw with that stride and clip at the visible width.  The vendor OSD
     * group gets the same rotated frame after the FrameSource I2D pass. */
    pitch = (width + 15u) & ~15u;   /* capture layout; 1080, 360 (#2447) */
#if defined(PLATFORM_T41) || defined(PLATFORM_T40) || defined(PLATFORM_T32)
    if (OpenIMP_FS_FramePitch && phys) {
        uint32_t p = OpenIMP_FS_FramePitch(phys);

        if (p >= width && p) {
            pitch = p;
            known = 1;
        }
    }
#endif
    /* no picture in memory (T23 IVDC direct mode, channel 0): nothing to
     * draw on the CPU */
    if (!width || !height)
        return;
    bg_h = (height + 15u) & ~15u;
    memcpy(&fsize, fi + 0x14, 4);

    job.phys = phys;
    job.virt = virt;
    memcpy(&job.ts, fi + offsetof(IMPFrameInfo, timeStamp), sizeof(job.ts));
    total = osd_job_begin(group, &job, few, &snap);
    if (!total)
        return;
    if (!virt || (pitch & 15u) ||
        (!known && (width & 15u) && fsize && fsize < pitch * bg_h + pitch * ((height + 1u) / 2u))) {
        osd_mask_note_all(snap, total, !virt ? "no picture in memory" : "line pitch not supported", width, height);
        osd_job_end(&job);
        osd_snap_free(snap, few);
        return;
    }
#if defined(PLATFORM_T33)
    osd_apply_draw_t33(snap, total, width, height, virt, pitch);
    osd_job_end(&job);
    osd_snap_free(snap, few);
    return;
#endif

    /* 1. IPU: covers and pictures, sorted by layer, four per request */
    for (i = 0; i < total; i++) {
        struct osd_snap *s = &snap[i];
        int j;

        if (!region_draws_ipu(s->c))
            continue;
        if (area_box(s->c, &s->g, width, height, &s->box) != 0) {
            if (s->c->attr.type == OSD_REG_COVER)
                osd_mask_note(s, LOG_WARNING, "outside the frame", width, height);
            continue;
        }
        if (OSD_IPU_NO_SIZE(&s->box, pitch, bg_h)) {
            if (s->c->attr.type == OSD_REG_COVER)
                snap[cpu_covers++].cpu_cover = i;
            continue;
        }
        for (j = count; j > 0 && snap[snap[j - 1].order].g.layer > s->g.layer; j--)
            snap[j].order = snap[j - 1].order;
        snap[j].order = i;
        count++;
    }
    /* no IPU or no bus address: the CPU draws the covers (#2452) */
    if (count > 0 && phys)
        ipu_fd = ipu_begin();
    ipu_ok = ipu_fd >= 0;
    for (i = 0; i < count; i++)
        if (snap[snap[i].order].c->attr.type == OSD_REG_COVER)
            osd_mask_note(&snap[snap[i].order], 0, NULL, 0, 0);
#if defined(PLATFORM_T32)
    /* vendor 2.2.0 issues one IPU job per region (channel 0 only) */
#define T23_OSD_IPU_PER_JOB 1
#else
#define T23_OSD_IPU_PER_JOB 4
#endif
    for (i = 0; i < count; i += T23_OSD_IPU_PER_JOB) {
        struct t23_ipu_param p;
        int n = count - i < T23_OSD_IPU_PER_JOB ? count - i : T23_OSD_IPU_PER_JOB;

        memset(&p, 0, sizeof(p));
        p.bg_w = pitch;
        p.bg_h = bg_h;
        p.bg_fmt = T23_IPU_FMT_NV12;
        p.out_fmt = T23_IPU_FMT_NV12;
        p.bg_buf_p = phys;
        for (int k = 0; k < n; k++) {
            const struct osd_snap *s = &snap[snap[i + k].order];
            const struct osd_contents *r = s->c;
            const IMPOSDGrpRgnAttr *g = &s->g;
            struct t23_ipu_osd_ch *c = &p.ch[k];
            int global = g->gAlphaEn > 0;
            uint32_t alpha = global ? (uint32_t)g->fgAlhpa & 0xffu : 0xffu;
            const struct t23_osd_box b = s->box;

            c->fmt = T23_IPU_FMT_BGRA_8888;
            c->pos_x = (uint32_t)b.x0;
            c->pos_y = (uint32_t)b.y0;
            c->src_w = (uint32_t)(b.x1 - b.x0) + 1u;
            c->src_h = (uint32_t)(b.y1 - b.y0) + 1u;
#if defined(PLATFORM_T32)
            /*
             * Vendor libimp 2.2.0 (osd.c OSD_Draw_Layer_Cover_Pic_RectLine,
             * jz_ipu_hal.c ipu_osd / _ipu_set_osdx_para, NV12 background):
             *   cover: para = fgAlhpa << 3 | 0x02800003, bak_argb = the cover
             *          word, its alpha scaled by fgAlhpa + 1 with gAlphaEn;
             *   picture: alpha word aw = fgAlhpa (gAlphaEn), else
             *          fgAlhpa | 0x100 (odd) or | 0x80 (even); para =
             *          (aw & 0xff) << 3 | fmt bits | (aw & 0x100 ? 5 : 3),
             *          fmt bits 0x02034000 for BGRA, 0x02002800 for 2-bit
             *          (with the bitAttr colours and mask in the channel).
             * Pictures keep their own width as src_w and the given position
             * (no T23 16-pixel pitch, #1224).
             */
            if (r->attr.type == OSD_REG_COVER) {
                uint32_t word = r->cover_word, a = word >> 24;

                if (global) {
                    a = (((uint32_t)g->fgAlhpa & 0xffu) + 1u) * a >> 8;
                    word = (word & 0x00ffffffu) | (a > 255u ? 255u : a) << 24;
                }
                c->para = ((uint32_t)g->fgAlhpa & 0xffu) << 3 | 0x02800003u;
                c->bak_argb = word;
            } else {
                uint32_t fg = (uint32_t)g->fgAlhpa;
                uint32_t aw = global ? fg : fg | ((fg & 1u) ? 0x100u : 0x80u);
                uint32_t low = (aw & 0x100u) ? 5u : 3u;

                if (r->pic_2bit) {
                    c->fmt = T23_IPU_FMT_2BIT;
                    c->para = (aw & 0xffu) << 3 | 0x02002800u | low;
                    c->bit0_fmt = r->attr.bitAttr.twobit_bit0_fmt;
                    c->bit1_fmt = r->attr.bitAttr.twobit_bit1_fmt;
                    c->bit_mask = r->attr.bitAttr.twobit_mask;
                } else {
                    c->para = (aw & 0xffu) << 3 | 0x02034000u | low;
                }
                /* vendor: position as given, the kernel clips at the frame edge */
                c->buf_p = r->pic_phys;
                c->src_w = r->pic_pitch;
            }
            (void)alpha;
#else
            if (r->attr.type == OSD_REG_COVER) {
                /* stock _ipu_set_osdx_mask */
                uint32_t word = r->cover_word, a = word >> 24;

                if (global) {
                    a = (((uint32_t)g->fgAlhpa & 0xffu) + 1u) * a >> 8;
                    word = (word & 0x00ffffffu) | (a > 255u ? 255u : a) << 24;
                }
                c->para = ((alpha << 3 | (global ? 0x02034005u : 0x02034001u)) &
                           0xfffc3fffu) | 0x00800000u;
                c->bak_argb = word;
            } else {
                /* stock _ipu_set_osdx_para, BGRA */
                c->para = alpha << 3 |
                          ((global ? 0x020347FDu : 0x020347F9u) & 0xfffff807u);
                c->buf_p = r->pic_phys;
                /* the IPU reads lines at the 16-pixel pitch; a padded
                 * picture at the right edge moves left so the transparent
                 * padding stays inside the background, which is the line
                 * pitch of the frame.  Never below 0: a picture not wider
                 * than the frame is padded to its pitch at most (#2481) */
                c->src_w = r->pic_pitch;
                if (c->pos_x + c->src_w > pitch && (uint32_t)b.x1 < width)
                    c->pos_x = pitch - c->src_w;
            }
#endif
            p.cmd |= 1u << k;
        }
        {
            int rc = ipu_ok ? ioctl(ipu_fd, T23_IPU_START, &p) : -1;

            if (rc < 0) {
                static unsigned int fail_count;
                unsigned int fails = ipu_ok ? __atomic_add_fetch(&fail_count, 1u, __ATOMIC_RELAXED) : 0u;

                if (ipu_ok && (fails <= 8u || fails % 1000u == 0u))
                    IMP_LOG(LOG_WARNING, "OSD", "IPU job failed (errno=%d %s, %u in total): covers drawn by the CPU",
                            errno, strerror(errno), fails);
                for (int k = 0; k < n; k++) {
                    const struct osd_snap *s = &snap[snap[i + k].order];

                    if (s->c->attr.type == OSD_REG_COVER)
                        osd_cover_cpu(s->c, &s->g, virt, pitch, width, height);
                }
            }
            if (ipu_ok && ipu_done(ipu_fd, rc))
                ipu_ok = 0;         /* the remaining covers: CPU */
        }
    }
    ipu_end(ipu_fd);
    /* The IPU wrote the frame behind the CPU cache; drop stale lines of the
     * blended bands before anything reads or draws them with the CPU. */
    if (virt) {
        for (i = 0; i < count; i++) {
            const struct t23_osd_box *b = &snap[snap[i].order].box;
            uint32_t y0 = (uint32_t)b->y0, y1 = (uint32_t)b->y1 + 1u;

            DMA_RmemFlushCache((void *)(uintptr_t)(virt + y0 * pitch), (y1 - y0) * pitch, 2);
            DMA_RmemFlushCache((void *)(uintptr_t)(virt + pitch * bg_h + (y0 / 2u) * pitch),
                               ((y1 + 1u) / 2u - y0 / 2u) * pitch, 2);
        }
    }

    /* 2. CPU: mosaics and line-type regions */
    memset(&f, 0, sizeof(f));
    f.y = (uint8_t *)(uintptr_t)virt;
    f.uv = f.y ? f.y + pitch * bg_h : NULL;
    f.w = width;
    f.pitch = pitch;
    f.h = height;
    f.band_y0 = height;
    if (f.y) {
        for (i = 0; i < cpu_covers; i++) {
            const struct osd_snap *s = &snap[snap[i].cpu_cover];
            const struct t23_osd_box *b = &s->box;
            uint32_t word = s->c->cover_word;

            /* one column or row the IPU cannot draw: opaque */
            if (word >> 24)
                fill_box(&f, b->x0, b->y0, b->x1, b->y1, (uint8_t)(word >> 16), (uint8_t)(word >> 8), (uint8_t)word);
        }
        for (i = 0; i < total; i++) {
            IMPOSDMosaicAttr m;

            switch (snap[i].c->attr.type) {
            case OSD_REG_MOSAIC:
                if (mosaic_region(&snap[i], &f, &m) == 0) {
                    if ((uint32_t)m.y < f.band_y0)
                        f.band_y0 = (uint32_t)m.y;
                    if ((uint32_t)(m.y + m.mosaic_height) > f.band_y1)
                        f.band_y1 = (uint32_t)(m.y + m.mosaic_height);
                }
                break;
            case OSD_REG_HORIZONTAL_LINE:
            case OSD_REG_VERTICAL_LINE:
            case OSD_REG_RECT:
            case OSD_REG_FOUR_CORNER_RECT:
            case OSD_REG_SLASH:
                draw_line_region(&f, snap[i].c, &snap[i].g);
                break;
            default:
                break;
            }
        }
    }

    /* Write CPU-drawn lines back so a later DMA reuse of the buffer cannot
     * be overwritten by their eviction (and DMA readers see them). */
    if (f.y && f.band_y1 > f.band_y0) {
        DMA_RmemFlushCache(f.y + f.band_y0 * pitch,
                           (f.band_y1 - f.band_y0) * pitch, 1);
        DMA_RmemFlushCache(f.uv + (f.band_y0 / 2u) * pitch,
                           ((f.band_y1 + 1u) / 2u - f.band_y0 / 2u) * pitch, 1);
    }
    osd_job_end(&job);
    osd_snap_free(snap, few);
}

/* ---- public API ------------------------------------------------------- */

int IMP_OSD_SetPoolSize(int size)
{
    /* Pictures get their own rmem buffers here, so the pool size is only
     * recorded (the OEM pre-allocates a pool of this size). */
    if (size <= 0)
#if defined(PLATFORM_T40)
        return -1;                      /* T40 1.3.1 osd.c.o 0x5b58 */
#else
        return T23_OSD_ERR_PARAM;       /* T23 1.3.0 0x5f70, T32 / T33 / T41 too */
#endif
    pthread_mutex_lock(&osd_lock);
    osd_pool_size = size;
    pthread_mutex_unlock(&osd_lock);
    return 0;
}

/* The OSD cell's work on a frame: draw the group, then the T40 group
 * callback (vendor osd_update: osd_process, then callback(group, frame) if
 * one is set; its return value is ignored).  The callback runs without the
 * OSD lock, so it may call OSD functions. */
#if defined(PLATFORM_T41)
/*
 * IMP_OSD_GetRegionLuma (T41 1.0.1/1.1.0-zrt/1.1.1, not in 1.2.x; 1.1.1
 * 0xc680c, frame recorded by osd_process 0xc5a98): per character of a
 * timestamp region, is the picture under it brighter than a threshold?
 * The caller then draws those characters in the inverse colour.
 *
 * osd_process stores the frame it is called with: group 0 in one slot,
 * every other group in a second one.  GetRegionLuma's "handle" is that slot
 * (0 or 1), not a region handle.  For character i (i = 0..length, the vendor
 * loop is inclusive) it samples the luma plane at
 *   x = p0.x + fontWidth/2 + i*fontWidth,  y = p0.y + fontHeight/2:
 * the pixel, x-2, x+2, y-4, y+4; avg = (int)(sum / 5.0f + 0.5);
 * colType[i] = avg > luminance (luminance >= 256 counts as 200).
 * Order of the checks as the vendor: attr NULL 0x80020040; slot 0/1 without
 * a frame 0x80020008; istimestamp 0 -> 0; type not BITMAP/PIC/PIC_RMEM
 * 0x80020040; invertColorSwitch 0 -> 0.
 *
 * Better than the vendor (documented): a slot other than 0/1 answers
 * 0x80020008 instead of reading from address 0 (the vendor faults), samples
 * outside the frame give colType 0 instead of reading past the buffer, at
 * most the colType entries of the served IMPOSDRgnAttr layout are written
 * (T23_OSD_RGN_ATTR_COLTYPES: 20 short, 64 long; #2315), and the stride is
 * the frame's line pitch (I2D-rotated frames) instead of its width.
 */
struct osd_luma_frame {
    uint32_t width, height, pitch, virt;
};
static struct osd_luma_frame osd_luma[2];

static void osd_luma_note(int group, const void *frame)
{
    const uint8_t *fi = frame;
    struct osd_luma_frame f;

    if (!frame || !valid_group(group))
        return;
    memcpy(&f.width, fi + 0x08, 4);
    memcpy(&f.height, fi + 0x0c, 4);
    memcpy(&f.virt, fi + 0x1c, 4);
    f.pitch = (f.width + 15u) & ~15u;
    if (OpenIMP_FS_FramePitch) {
        uint32_t phys, p;

        memcpy(&phys, fi + 0x18, 4);
        p = phys ? OpenIMP_FS_FramePitch(phys) : 0;
        if (p >= f.width)
            f.pitch = p;
    }
    pthread_mutex_lock(&osd_lock);
    if (osd_groups[group].created)
        osd_luma[group ? 1 : 0] = f;
    pthread_mutex_unlock(&osd_lock);
}

int IMP_OSD_GetRegionLuma(IMPRgnHandle handle, IMPOSDRgnAttr *attr)
{
    struct osd_luma_frame f;
    const IMPOSDFontAttrData *fd;
    uint32_t lum, i, n;
    int64_t x, y;

    if (!attr)
        return T23_OSD_ERR_NOT_SUPPORT;
    memset(&f, 0, sizeof(f));
    if (handle == 0 || handle == 1) {
        pthread_mutex_lock(&osd_lock);
        f = osd_luma[handle];
        pthread_mutex_unlock(&osd_lock);
        if (!f.virt)
            return T23_OSD_ERR_UNEXIST;
    }
    fd = &attr->fontData;
    if (!fd->istimestamp)
        return 0;
    if (attr->type != OSD_REG_BITMAP && attr->type != OSD_REG_PIC &&
        attr->type != OSD_REG_PIC_RMEM) {
        IMP_LOG(LOG_ERR, "OSD", "GetRegionLuma: region type %d is not a picture",
                (int)attr->type);
        return T23_OSD_ERR_NOT_SUPPORT;
    }
    if (!fd->invertColorSwitch)
        return 0;
    if (!f.virt)
        return T23_OSD_ERR_UNEXIST;
    lum = fd->luminance < 256u ? fd->luminance : 200u;
    /* at most the colType entries of the served layout (#2315) */
    n = fd->length < T23_OSD_RGN_ATTR_COLTYPES ? fd->length + 1u
                                                : T23_OSD_RGN_ATTR_COLTYPES;
    y = (int64_t)attr->rect.p0.y + (int32_t)fd->data.fontHeight / 2;
    x = (int64_t)attr->rect.p0.x + (int32_t)fd->data.fontWidth / 2;
    for (i = 0; i < n; i++, x += fd->data.fontWidth) {
        const uint8_t *p;
        uint32_t sum;

        if (x < 2 || x + 2 >= (int64_t)f.width || y < 4 ||
            y + 4 >= (int64_t)f.height) {
            attr->fontData.colType[i] = 0;
            continue;
        }
        p = (const uint8_t *)(uintptr_t)f.virt + (size_t)y * f.pitch + (size_t)x;
        sum = (uint32_t)p[0] + p[-2] + p[2] + p[-4 * (ptrdiff_t)f.pitch] +
              p[4 * (ptrdiff_t)f.pitch];
        /* (int)(sum / 5.0f + 0.5): sum / 5 never ends in .5, so this is
         * the integer rounding */
        attr->fontData.colType[i] = (2u * sum + 5u) / 10u > lum;
    }
    return 0;
}
#endif

void openimp_t23_osd_apply(int group, void *frame)
{
#if defined(PLATFORM_T40) || defined(PLATFORM_T41) || defined(PLATFORM_T32)
    int (*callback)(int, IMPFrameInfo *) = NULL;
#endif

#if defined(PLATFORM_T41)
    osd_luma_note(group, frame);
#endif
    osd_apply_draw(group, frame);
#if defined(PLATFORM_T40) || defined(PLATFORM_T41) || defined(PLATFORM_T32)
    if (!frame || !valid_group(group))
        return;
    pthread_mutex_lock(&osd_lock);
    if (osd_groups[group].created)
        callback = osd_groups[group].callback;
    pthread_mutex_unlock(&osd_lock);
    if (callback)
        (void)callback(group, (IMPFrameInfo *)frame);
#endif
}

#if defined(PLATFORM_T40) || defined(PLATFORM_T41) || defined(PLATFORM_T32)
/* Vendor T40 1.3.1 IMP_OSD_SetGroupCallback (0xbda40): group < 6 and
 * created (-1 otherwise), the callback (NULL clears it) is stored in the
 * group, 0.  Header: after CreateGroup, before FrameSource_EnableChn.
 * T41 1.2.6 (osd.c 0x5b50): the same with group < 4 (the stock check is
 * signed "< 4" only; a negative group is refused here as well). */
#if defined(PLATFORM_T41)
#define OSD_CALLBACK_GROUPS 4
#elif defined(PLATFORM_T32)
#define OSD_CALLBACK_GROUPS 12          /* vendor 2.2.0 osd.c: group < 12 */
#else
#define OSD_CALLBACK_GROUPS 6
#endif
int IMP_OSD_SetGroupCallback(int grpNum, int (*callback)(int group_index, IMPFrameInfo *frame))
{
    if (grpNum < 0 || grpNum >= OSD_CALLBACK_GROUPS)
        return -1;
    pthread_mutex_lock(&osd_lock);
    if (!osd_groups[grpNum].created) {
        pthread_mutex_unlock(&osd_lock);
        return -1;
    }
    osd_groups[grpNum].callback = callback;
    pthread_mutex_unlock(&osd_lock);
    return 0;
}
#endif

#if defined(PLATFORM_T32)
/* T32: an OSD group is a FrameSource receiver (openimp_t32_fs.c); a frame
 * bound FS -> OSD group -> encoder is drawn here first and then handed on */
static int osd_t32_sink(void *ctx, int fs_chn, IMPFrameInfo *frame)
{
    (void)fs_chn;
    openimp_t23_osd_apply((int)(intptr_t)ctx, frame);
    return 0;
}
#endif

/* Vendor (T23 1.3.0 0xab838, T32 2.2.0 0x17a108, T33 2.0.2.1 0x1714b8, T40
 * 1.3.1 0xbaba4, T41 1.2.6 0xb2870): the regions registered in the group
 * stay, also over DestroyGroup (#2489).  It sets their stored layer to 0 but
 * leaves the list in its order; here the layer is the order, so it stays. */
int IMP_OSD_CreateGroup(int group)
{
    if (!valid_group(group))
        return T23_OSD_ERR_CHNID;
#if defined(PLATFORM_T32)
    if (OpenIMP_FrameSource_RegisterSink(DEV_ID_OSD, group, osd_t32_sink,
                                         (void *)(intptr_t)group) != 0)
        return T23_OSD_ERR_RESOURCE;
#endif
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

    if (!valid_group(group))
        return 0;
    pthread_mutex_lock(&osd_lock);
    created = osd_groups[group].created;
    pthread_mutex_unlock(&osd_lock);
    return created;
}

int IMP_OSD_DestroyGroup(int group)
{
    int i;

    if (!valid_group(group))
        return T23_OSD_ERR_CHNID;
    pthread_mutex_lock(&osd_lock);
    if (!osd_groups[group].created) {
        pthread_mutex_unlock(&osd_lock);
        return T23_OSD_ERR_UNEXIST;
    }
    /* vendor (T23 1.3.0 0xabb00, T32 0x17a3d4, T33 0x171784, T40 0xbadac,
     * T41 0xb2b14): only the created word; registrations and the started
     * flag stay for the next CreateGroup (#2489) */
    osd_groups[group].created = 0;
#if defined(PLATFORM_T40) || defined(PLATFORM_T41) || defined(PLATFORM_T32)
    osd_groups[group].callback = NULL;
#endif
#if defined(PLATFORM_T41)
    /* GetRegionLuma must not read the frame of a group that is gone (O-19) */
    memset(&osd_luma[group ? 1 : 0], 0, sizeof(osd_luma[0]));
#endif
    while (foreign_in_use(NULL, group))
        pthread_cond_wait(&osd_idle, &osd_lock);
    /* vendor ipu_deinit in DestroyGroup: close /dev/ipu with the last group */
    for (i = 0; i < T23_OSD_GROUPS && !osd_groups[i].created; i++)
        ;
    pthread_mutex_unlock(&osd_lock);
    if (i == T23_OSD_GROUPS) {
        pthread_mutex_lock(&osd_ipu_lock);
        t23_osd_ipu_release(&osd_ipu, osd_ipu_dev_close);
        pthread_mutex_unlock(&osd_ipu_lock);
    }
#if defined(PLATFORM_T32)
    (void)OpenIMP_FrameSource_RegisterSink(DEV_ID_OSD, group, NULL, NULL);
#endif
    return 0;
}

/* IMP_System_Exit.  Vendor OSDExit (T23 1.3.0 osd.c.o 0x19dc, the same in
 * T32 2.2.0, T33 2.0.2.1, T40 1.3.1 and T41 1.2.5) frees the whole OSD
 * context: groups, regions and pictures of the old session are gone and the
 * next IMP_System_Init starts empty (O-18; T20..T31: #2327).  Waits for a
 * picture still being drawn. */
void openimp_t23_osd_exit(void)
{
#if defined(PLATFORM_T32)
    uint32_t created = 0;
#endif
    int i;

    pthread_mutex_lock(&osd_lock);
#if defined(PLATFORM_T32)
    for (i = 0; i < T23_OSD_GROUPS; i++)
        if (osd_groups[i].created)
            created |= 1u << i;
#endif
    memset(osd_groups, 0, sizeof(osd_groups));      /* no new picture */
    while (osd_jobs)
        pthread_cond_wait(&osd_idle, &osd_lock);
    for (i = 0; i < osd_region_top; i++) {
        while (osd_regions[i] && osd_regions[i]->busy)
            pthread_cond_wait(&osd_idle, &osd_lock);
        if (!osd_regions[i])
            continue;
        free_bitmaps(osd_regions[i]);
        ts_free(osd_regions[i]);
        contents_put(osd_regions[i]->cur);
        free(osd_regions[i]);
        osd_regions[i] = NULL;
    }
    osd_region_top = 0;
    osd_pool_size = 0;
#if defined(PLATFORM_T41)
    memset(osd_luma, 0, sizeof(osd_luma));
#endif
    pthread_mutex_unlock(&osd_lock);
    pthread_mutex_lock(&osd_ipu_lock);
    t23_osd_ipu_release(&osd_ipu, osd_ipu_dev_close);
    pthread_mutex_unlock(&osd_ipu_lock);
#if defined(PLATFORM_T32)
    for (i = 0; i < T23_OSD_GROUPS; i++)
        if (created & (1u << i))
            (void)OpenIMP_FrameSource_RegisterSink(DEV_ID_OSD, i, NULL, NULL);
#endif
}

int IMP_OSD_AttachToGroup(IMPCell *from, IMPCell *to)
{
    IMPCell source;

    /* OEM system_attach(): splice the OSD cell into the existing bind that
     * feeds `to`: src -> to becomes src -> from -> to, rolled back on error. */
    if (!from || !to || IMP_System_GetBindbyDest(to, &source) != 0 ||
        IMP_System_UnBind(&source, to) != 0)
        return T23_OSD_ERR_PERM;
    if (IMP_System_Bind(&source, from) != 0) {
        (void)IMP_System_Bind(&source, to);
        return T23_OSD_ERR_PERM;
    }
    if (IMP_System_Bind(from, to) != 0) {
        (void)IMP_System_UnBind(&source, from);
        (void)IMP_System_Bind(&source, to);
        return T23_OSD_ERR_PERM;
    }
    return 0;
}

#if defined(PLATFORM_T32)
/* T32/T33 2.x (#57): the reverse of AttachToGroup: src -> from -> to becomes src -> to again;
 * any failing step 0x80020040 as the vendor's system_detach failure */
int IMP_OSD_DetachToGroup(IMPCell *from, IMPCell *to)
{
    IMPCell source;

    if (!from || !to || IMP_System_GetBindbyDest(from, &source) != 0 ||
        IMP_System_UnBind(from, to) != 0)
        return (int)0x80020040;
    if (IMP_System_UnBind(&source, from) != 0) {
        (void)IMP_System_Bind(from, to);
        return (int)0x80020040;
    }
    if (IMP_System_Bind(&source, to) != 0) {
        (void)IMP_System_Bind(&source, from);
        (void)IMP_System_Bind(from, to);
        return (int)0x80020040;
    }
    return 0;
}
#endif

IMPRgnHandle IMP_OSD_CreateRgn(IMPOSDRgnAttr *attr)
{
    struct t23_osd_region *r;
    int handle;

    pthread_mutex_lock(&osd_lock);
    for (handle = 0; handle < T23_OSD_REGIONS; handle++) {
        if (!osd_regions[handle])
            break;
    }
    if (handle == T23_OSD_REGIONS) {
        pthread_mutex_unlock(&osd_lock);
#if defined(PLATFORM_T32)
        return T23_OSD_ERR_UNEXIST;     /* vendor 2.2.0: "freerlist is empty" */
#else
        return T23_OSD_ERR_NOMEM;
#endif
    }
    r = calloc(1, sizeof(*r));
    if (!r) {
        pthread_mutex_unlock(&osd_lock);
        return T23_OSD_ERR_NOMEM;
    }
    r->last = -1;
    r->busy = 1;
    r->cur = contents_get(r);
    r->gen = ++osd_region_gen;
    osd_regions[handle] = r;        /* the handle is taken, not yet created */
    if (handle >= osd_region_top)
        osd_region_top = handle + 1;
    pthread_mutex_unlock(&osd_lock);
    if (attr) {
        rgn_attr_copy(&r->cur->attr, attr);
        load_contents(r, r->cur);
        if (r->cur->active == 0)
            r->last = 0;
    }
    pthread_mutex_lock(&osd_lock);
    r->created = 1;
    r->busy = 0;
    pthread_cond_broadcast(&osd_idle);
    pthread_mutex_unlock(&osd_lock);
    return handle;
}

void IMP_OSD_DestroyRgn(IMPRgnHandle handle)
{
    struct t23_osd_region *r;

    pthread_mutex_lock(&osd_lock);
    while ((r = region_of(handle)) && r->busy)
        pthread_cond_wait(&osd_idle, &osd_lock);
    if (r) {
        r->created = 0;             /* in no new picture, gone for other calls */
        r->busy = 1;
        while (r->jobs)
            pthread_cond_wait(&osd_idle, &osd_lock);
        osd_regions[handle] = NULL;
        ts_free(r);
        contents_put(r->cur);
        pthread_cond_broadcast(&osd_idle);
    }
    pthread_mutex_unlock(&osd_lock);
    if (r) {
        free_bitmaps(r);
        free(r);
    }
}

static int check_region_group(IMPRgnHandle handle, int group,
                              struct t23_osd_region **out, int need_reg)
{
    struct t23_osd_region *r;

    /* the handle first, as the vendor (T23 1.3.0 0x521c, then 0x5228) */
    if (handle < 0 || handle >= T23_OSD_REGIONS)
        return T23_OSD_ERR_PARAM;
    if (!valid_group(group))
        return T23_OSD_ERR_CHNID;
    r = region_of(handle);
    if (!r || !osd_groups[group].created ||
        (need_reg && !(r->registered & (1u << group))))
        return T23_OSD_ERR_NOT_CONFIG;
    *out = r;
    return 0;
}

int IMP_OSD_RegisterRgn(IMPRgnHandle handle, int group,
                        IMPOSDGrpRgnAttr *attr)
{
    struct t23_osd_region *r;
    IMPOSDRgnAttr isp_attr;
    int isp = 0;
    int ret;

    pthread_mutex_lock(&osd_lock);
    ret = check_region_group(handle, group, &r, 0);
    /* in the group already: refused, the attribute stays (vendor: T23 1.3.0
     * 0xaca78, T32 0x17b3f0, T33 0x1727a0, T41 0xb39a0; T40 0xbbadc -1) */
    if (ret == 0 && (r->registered & (1u << group)))
#if defined(PLATFORM_T40)
        ret = -1;
#else
        ret = T23_OSD_ERR_NOT_CONFIG;
#endif
    if (ret == 0) {
        r->registered |= 1u << group;
        r->seq[group] = ++osd_reg_seq;
        r->mask_out &= ~(1u << group);
        if (attr)
            r->grp[group] = *attr;
        else
            memset(&r->grp[group], 0, sizeof(r->grp[group]));
        if (attr && attr->show &&
            (r->cur->attr.type == OSD_REG_ISP_LINE_RECT ||
             r->cur->attr.type == OSD_REG_ISP_COVER)) {
            /* a copy: DestroyRgn may free r once the lock is dropped */
            isp = 1;
            isp_attr = r->cur->attr;
        }
    }
    pthread_mutex_unlock(&osd_lock);
    if (isp)
        isp_region_apply(&isp_attr, 1);
    return ret;
}

int IMP_OSD_UnRegisterRgn(IMPRgnHandle handle, int group)
{
    struct t23_osd_region *r;
    int ret;

    pthread_mutex_lock(&osd_lock);
    ret = check_region_group(handle, group, &r, 1);
    if (ret == 0) {
        r->registered &= ~(1u << group);
        memset(&r->grp[group], 0, sizeof(r->grp[group]));
        foreign_wait(r, group);
    }
    pthread_mutex_unlock(&osd_lock);
    return ret;
}

int IMP_OSD_SetRgnAttr(IMPRgnHandle handle, IMPOSDRgnAttr *attr)
{
    IMPOSDRgnAttr isp_attr;
    int shown, ret;

    if (handle < 0 || handle >= T23_OSD_REGIONS || !attr)
        return T23_OSD_ERR_PARAM;
    ret = region_update(handle, attr, NULL, &shown);
    if (ret == 0 && shown && (attr->type == OSD_REG_ISP_LINE_RECT || attr->type == OSD_REG_ISP_COVER)) {
        rgn_attr_copy(&isp_attr, attr);
        isp_region_apply(&isp_attr, 1);
    }
    return ret;
}

/* Without memory the attribute just applies at once (IMP_OSD_SetRgnAttr behind this). */
static void ts_queue(IMPRgnHandle handle, const IMPOSDRgnAttr *attr, uint64_t ts)
{
    struct osd_contents *c = malloc(sizeof(*c));
    struct t23_osd_region *r;
    void *old;

    if (!c)
        return;
    memset(c, 0, sizeof(*c));
    c->refs = 1;
    c->heap = 1;
    c->active = -1;
    rgn_attr_copy(&c->attr, attr);
    pthread_mutex_lock(&osd_lock);
    r = region_of(handle);
    if (r) {
        load_contents(r, c);        /* RECT / COVER: only the colour words */
        if (!r->ts)
            r->ts = calloc(1, sizeof(*r->ts));
    }
    if (r && r->ts) {
        old = osd_ts_put(r->ts, ts, c);
        if (old)
            ts_put(old);
    } else {
        contents_put(c);
    }
    pthread_mutex_unlock(&osd_lock);
}

int IMP_OSD_SetRgnAttrWithTimestamp(IMPRgnHandle handle,
                                    IMPOSDRgnAttr *attr,
                                    IMPOSDRgnTimestamp *timestamp)
{
    /* #889: the vendor takes only RECT and COVER regions and checks the type
     * first (T23 1.3.0 0xae81c, T32 2.2.0 0x17cd88, T41 1.2.5: type 3 or 6,
     * else 0x80020040; T40 1.3.1: the same types, else -1).  It then queues
     * attribute + time stamp per region (fifo_put) and calls
     * IMP_OSD_SetRgnAttr at once, returning its result; osd_job_begin() picks
     * the attribute of the picture (osd_ts_queue.h, #2723).  NULL attr /
     * timestamp are refused (the vendor dereferences them). */
    if (!attr || !timestamp)
        return T23_OSD_ERR_NOT_SUPPORT;
    if (attr->type != OSD_REG_RECT && attr->type != OSD_REG_COVER)
#if defined(PLATFORM_T40)
        return -1;
#else
        return T23_OSD_ERR_NOT_SUPPORT;
#endif
    ts_queue(handle, attr, timestamp->ts);
    return IMP_OSD_SetRgnAttr(handle, attr);
}

int IMP_OSD_GetRgnAttr(IMPRgnHandle handle, IMPOSDRgnAttr *attr)
{
    struct t23_osd_region *r;

    if (handle < 0 || handle >= T23_OSD_REGIONS || !attr)
        return T23_OSD_ERR_PARAM;
    pthread_mutex_lock(&osd_lock);
    r = region_of(handle);
    if (!r) {
        pthread_mutex_unlock(&osd_lock);
        return T23_OSD_ERR_UNEXIST;
    }
    rgn_attr_export(attr, &r->cur->attr);
    pthread_mutex_unlock(&osd_lock);
    return 0;
}

int IMP_OSD_UpdateRgnAttrData(IMPRgnHandle handle, IMPOSDRgnAttrData *data)
{
    int shown;

    if (handle < 0 || handle >= T23_OSD_REGIONS || !data)
        return T23_OSD_ERR_PARAM;
    return region_update(handle, NULL, data, &shown);
}

int IMP_OSD_SetGrpRgnAttr(IMPRgnHandle handle, int group,
                          IMPOSDGrpRgnAttr *attr)
{
    struct t23_osd_region *r;
    int ret;

    if (!attr)
        return T23_OSD_ERR_NULL_PTR;
    pthread_mutex_lock(&osd_lock);
    ret = check_region_group(handle, group, &r, 1);
    if (ret == 0) {
        r->grp[group] = *attr;
        r->mask_out &= ~(1u << group);
        r->gen = ++osd_region_gen;
        if (!attr->show)
            foreign_wait(r, group);
    }
    pthread_mutex_unlock(&osd_lock);
    return ret;
}

int IMP_OSD_GetGrpRgnAttr(IMPRgnHandle handle, int group,
                          IMPOSDGrpRgnAttr *attr)
{
    struct t23_osd_region *r;
    int ret;

    if (!attr)
        return T23_OSD_ERR_NULL_PTR;
    pthread_mutex_lock(&osd_lock);
    ret = check_region_group(handle, group, &r, 1);
    if (ret == 0)
        *attr = r->grp[group];
    pthread_mutex_unlock(&osd_lock);
    return ret;
}

int IMP_OSD_ShowRgn(IMPRgnHandle handle, int group, int show)
{
    struct t23_osd_region *r;
    IMPOSDRgnAttr isp_attr;
    int isp = 0;
    int ret;

    pthread_mutex_lock(&osd_lock);
    ret = check_region_group(handle, group, &r, 1);
    if (ret == 0) {
        r->grp[group].show = !!show;
        if (r->cur->attr.type == OSD_REG_ISP_LINE_RECT ||
            r->cur->attr.type == OSD_REG_ISP_COVER) {
            isp = 1;
            isp_attr = r->cur->attr;
        }
        if (!show)
            foreign_wait(r, group);
    }
    pthread_mutex_unlock(&osd_lock);
    if (isp)
        isp_region_apply(&isp_attr, !!show);
    return ret;
}

int IMP_OSD_Start(int group)
{
    if (!valid_group(group))
        return T23_OSD_ERR_CHNID;
    pthread_mutex_lock(&osd_lock);
    osd_groups[group].started = 1;
    pthread_mutex_unlock(&osd_lock);
    return 0;
}

int IMP_OSD_Stop(int group)
{
    if (!valid_group(group))
        return T23_OSD_ERR_CHNID;
    pthread_mutex_lock(&osd_lock);
    osd_groups[group].started = 0;
    while (foreign_in_use(NULL, group))
        pthread_cond_wait(&osd_idle, &osd_lock);
    pthread_mutex_unlock(&osd_lock);
    return 0;
}

int IMP_OSD_RgnCreate_Query(IMPRgnHandle handle, IMPOSDRgnCreateStat *stat)
{
    if (!stat)
        return T23_OSD_ERR_NULL_PTR;
    if (handle < 0 || handle >= T23_OSD_REGIONS)
        return T23_OSD_ERR_PARAM;
    pthread_mutex_lock(&osd_lock);
    stat->status = region_of(handle) ? 1 : 0;
    pthread_mutex_unlock(&osd_lock);
    return 0;
}

int IMP_OSD_RgnRegister_Query(IMPRgnHandle handle, int group,
                              IMPOSDRgnRegisterStat *stat)
{
    if (!stat)
        return T23_OSD_ERR_NULL_PTR;
    if (handle < 0 || handle >= T23_OSD_REGIONS)
        return T23_OSD_ERR_PARAM;
    if (!valid_group(group))
        return T23_OSD_ERR_CHNID;
    pthread_mutex_lock(&osd_lock);
    stat->status = region_of(handle) &&
                   (osd_regions[handle]->registered & (1u << group)) ? 1 : 0;
    pthread_mutex_unlock(&osd_lock);
    return 0;
}

/* Undocumented OEM helpers: copy a picture into rmem.  IMP_OSD_Alloc stores
 * the physical address (usable as OSD_REG_PIC_RMEM data), IMP_ISPOSD_Alloc
 * returns the virtual address of an uninitialised buffer (0 on failure). */
int IMP_OSD_Alloc(uint32_t *phys_out, const void *data, int size)
{
    IMPDMABufferInfo info;

    if (!phys_out || size <= 0)
        return -1;
    memset(&info, 0, sizeof(info));
    if (DMA_AllocDescriptor(&info, size, "osd") != 0 || !info.virt_addr)
        return -1;
    if (data)
        memcpy((void *)(uintptr_t)info.virt_addr, data, (size_t)size);
    DMA_RmemFlushCache((void *)(uintptr_t)info.virt_addr, (uint32_t)size, 1);
    *phys_out = info.phys_addr;
    return 0;
}

void *IMP_ISPOSD_Alloc(int size)
{
    IMPDMABufferInfo info;

    if (size <= 0)
        return NULL;
    memset(&info, 0, sizeof(info));
    if (DMA_AllocDescriptor(&info, size, "isposd") != 0)
        return NULL;
    return (void *)(uintptr_t)info.virt_addr;
}
