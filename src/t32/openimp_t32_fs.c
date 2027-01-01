/*
 * OpenIMP T32 FrameSource on the 2.x framechan ABI (#290, planned; not a
 * release gate), plus the System bind table of the T32 build.
 *
 * Kernel side: open-tx-isp driver/t32 /dev/framechan0-2 (requests in
 * openimp_t32_ioctl.h, FS base 130).  The flow follows what vendor libimp
 * 2.2.0 issues in QEMU -M ingenic-t32 (reference
 * tests/t32/vendor-2.2.0-ioctl-seq-fs.txt, payloads recorded with
 * tools/t32/qemu-ioctl-trace.sh); no vendor code copied.
 *
 *   CreateChn     check and keep the attributes, open /dev/framechanN
 *   EnableChn     GET/SET_FRAME_FORMAT (struct frame_image_format, 116 B:
 *                 the vendor ko takes the channel geometry from it, the open
 *                 driver only reads type 1), REQBUFS {nrVBs, 1, 2 = user pointer},
 *                 nrVBs NV12 buffers from the reserved arena, QBUF each
 *                 (96 B: Y pa, length, UV pa, stride, h << 16 | w: the
 *                 driver takes the channel geometry from these words only),
 *                 FRAME_STREAMON, start the frame thread
 *   frame thread  LISTEN_BUF (blocks, answers the ready count), DQBUF,
 *                 deliver every frame (no rate drop, #921; bound sinks, depth copy for
 *                 GetFrame), QBUF the buffer back
 *   DisableChn    FRAME_STREAMOFF, join the thread, REQBUFS 0, free buffers
 *   DestroyChn    close the node
 *
 * IMP_FrameSource_GetFrame works on copies, as the vendor library does on
 * T32 (its frame thread requeues every buffer right after DQBUF): with
 * SetFrameDepth(n) each delivered frame is copied into one of n arena
 * buffers (the oldest waiting copy is replaced when none is free) and
 * GetFrame hands out the oldest waiting copy (2 s wait).  SetFrameDepth
 * needs an enabled channel (vendor: error before EnableChn); DisableChn
 * frees the copies that are not held, a later EnableChn allocates the
 * depth again.  Bound modules get
 * the capture buffer itself through a sink (openimp_t32_fs.h); a sink that
 * keeps a frame delays its requeue until ReleaseSinkFrame.
 *
 * IVDC direct mode (#301, System_Init's GET_DIRECT = 1): channel 0 goes to
 * the encoder over the IVDC line buffer.  EnableChn then asks MEM_LINE,
 * allocates the DDR overflow ring (width rounded up to 64 x lines x 3/2,
 * lines = half the picture when the driver says 0), hands it over with
 * SET_PADDR and queues the nrVBs buffers with the IVDC source address
 * 0x80000000 instead of frame memory, once: as the vendor library, the frame
 * thread does not queue them back (the driver hands them out again).  Its
 * frames carry no picture (phyAddr 0x80000000, virAddr 0): they reach bound
 * encoder groups only (also through OSD groups, which cannot draw on them),
 * and SetFrameDepth / GetFrame refuse the channel.  Direct modes 2..4
 * (several sensors) are refused.
 * Delay FIFO, GetTimedFrame, SnapFrame, I2D attribute and pools (#445): see
 * the block before OpenIMP_FrameSource_RegisterSink.
 * Crop and front crop (#2449): see fs_window.
 * Not here (later T32 issues): rotation (the I2D attribute is kept, not applied), joint/sub-stream
 * channels.
 */
#include <errno.h>
#include <fcntl.h>
#include <pthread.h>
#include <semaphore.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <time.h>
#if defined(PLATFORM_T33)
#include "framesource/nv12_rotate.h"
#endif
#include <time.h>
#include <unistd.h>

#include <imp/imp_common.h>
#include <imp/imp_system.h>
#include <imp/imp_framesource.h>

#include "dma_alloc.h"
#include "imp_log_int.h"
#include "openimp_framechan_open.h"
#include "core/thread_name.h"
#include "t32/openimp_t32_rt.h"
#include "isp/openimp_isp_mask_size.h"
#include "t32/openimp_t32_ioctl.h"
#include "t32/openimp_t32_isp.h"
#include "t32/openimp_t32_fs.h"
#include "t32/openimp_t32_fs_ts.h"
#include "t32/openimp_t32_ivdc.h"
#include "t40/p1_i2d.h"

#if !defined(PLATFORM_T32)
#error "openimp_t32_fs.c is the PLATFORM_T32 build only"
#endif

#define TAG "T32-FS"

#define T32_FS_CHANNELS   3     /* /dev/framechan0-2 (MSCA channels) */
#define T32_FS_MAX_BUFS   8     /* driver limit per channel */
#define T32_FS_MAX_DEPTH  8
#define T32_FS_MAX_BINDS  16
#define T32_FS_MAX_SINKS  32            /* encoder, IVS and 12 OSD groups */
#define T32_FS_GET_WAIT_MS 2000

#define T32_BUF_TYPE_CAPTURE 1
#define T32_BUF_MEMORY_USERPTR 2
#define T32_FORMAT_NV12 1       /* GET/SET_FRAME_FORMAT word */

#define ALIGN_UP(v, a) (((v) + (a) - 1) & ~((uint32_t)(a) - 1))

struct t32_fs_buf {
    IMPDMABufferInfo dma;
    T32IocBuffer q;             /* the words this buffer is queued with */
    IMPFrameInfo frame;         /* what a sink sees */
    int holds;                  /* sinks that kept it */
    int64_t kept_ts;            /* time stamp + 1 of the picture HoldSinkFrame keeps, 0: none */
    int out;                    /* dequeued, not queued back yet */
    IMPDMABufferInfo i2d;       /* T32: the I2D output of this buffer (#445) */
    IMPDMABufferInfo ldc;       /* T32: the offline LDC output of this buffer (#978) */
    uint32_t uv_off;            /* UV plane - Y plane of the picture (stride x ALIGN16(h), or the joint's) */
    int jview;                  /* dma is a view into a joint frame (#784), not owned */
    int jheld;                  /* sub channel of a joint: held until the joint frame is queued again */
    int cpu_clean;              /* 1: no CPU reader or writer since the last invalidate (fs_cpu_view, #1322) */
    int cpu_valid;              /* 1: this picture's cache lines were dropped, the CPU may read it */
};

enum { SLOT_FREE, SLOT_FILLING, SLOT_READY, SLOT_USER };

struct t32_fs_slot {
    IMPDMABufferInfo dma;
    IMPFrameInfo frame;
    int state;
    uint32_t seq;
    struct t32_fs_buf *nb;      /* no-copy depth (#784): the capture buffer this slot holds */
};

struct t32_fs_chn {
    int created, enabled;
    int direct;                 /* frames over IVDC (#301), set at EnableChn */
    IMPDMABufferInfo ivdc;      /* the IVDC DDR overflow ring */
    IMPFSChnAttr attr;
    IMPFSChnAttr attr_run;      /* attribute snapshot taken by EnableChn: SetChnAttr on a running channel only stores (#938) */
    int fd;
    /* geometry of the enabled channel */
    uint32_t width, height, stride, length, alloc;
    /* the picture the sinks see: the channel's own, or the whole joint frame for a joint's output channel (#784) */
    uint32_t pw, ph, pstride, palloc;
    struct fs_joint *joint;     /* the joint the enabled channel writes into (#784), NULL none */
    int nbufs;
    struct t32_fs_buf buf[T32_FS_MAX_BUFS];
    pthread_t thread;
    volatile int run;
    /* sensor rate of the last DQBUF (fps word num << 16 | den), the encoder's source rate (#921) */
    uint32_t fps_word;
    uint32_t seq;
    /* GetFrame depth copies; dseq = own delivery counter: the order of the copies (#826: the driver's
     * sequence is not a usable order - under QEMU it repeats, so GetFrame took slots by index and
     * handed out a 3 s old copy after a fresh one; it also starts over after a stream restart) */
    uint32_t dseq;
    int depth;
    int nocopy;                 /* SetFrameDepthCopyType(chn, 1) (#784) */
    struct t32_fs_slot slot[T32_FS_MAX_DEPTH];
    pthread_cond_t ready;
    uint32_t frames, copied, sink_frames;
    /* delay FIFO (#445): Set/GetMaxDelay, Set/GetDelay, Set/GetChnFifoAttr,
     * GetTimedFrame; the newest maxdelay frames, packed NV12 heap copies */
    int maxdelay, delay, fifo_type;
    struct t32_fs_cached *cache;
    int cache_cap, cache_next;
    /* SnapFrame (#445): one request at a time, filled by the frame thread */
    int snap;                   /* 0 idle, 1 wanted, 2 filling, 3 done */
    void *snap_buf;
    IMPFrameInfo *snap_info;
    /* GetFrameEx (F1): waiters, the buffer offered to them, the info block */
    int ex_want;
    struct t32_fs_buf *ex_buf;
    IMPFrameInfo ex_frame;
    /* PM state (F1, #2307): 0 running or off, FS_PM_STOPPING while PM_Suspend joins the frame thread,
     * FS_PM_SUSPENDED after it (vendor state word +52 = 3); always 0 while the channel is not enabled */
    int suspended;
    int stopping;                       /* DisableChn joins the frame thread (#2347) */
    /* T32 I2D (#445): EnableChn arms it from the channel's i2dattr */
    int i2d_on;
    IMPFSI2DAttr i2d_attr;
    struct p1_i2d_geometry i2d_geom;
    uint32_t i2d_runs, i2d_errors;
    /* T32 offline LDC (#978): EnableChn arms it from SetChnAttr_Expand */
    int ldc_on, ldc_chn;
    uint32_t ldc_runs, ldc_errors;
    int rot_mode;               /* T33 software rotation (#731): nv12_rotate mode, 0 off */
    uint32_t rot_frames;
    uint64_t rot_us;
    uint32_t rot_max_us;
};

struct t32_fs_cached {
    void *data;                 /* width x height x 3/2, packed NV12 */
    IMPFrameInfo info;
    int valid;
};

/* src: a FrameSource channel, or an OSD / IVS / encoder group that passes the frames on
 * (FS -> OSD -> encoder, #297; FS -> IVS -> encoder, #2328) */
struct t32_fs_bind {
    int used;
    IMPCell src;
    IMPCell dst;
};

struct t32_fs_sink {
    int used;
    int dev, grp;
    OpenIMP_T32_FrameSink fn;
    void *ctx;
};

static pthread_mutex_t fs_lock = PTHREAD_MUTEX_INITIALIZER;
static struct t32_fs_chn fs_chn[T32_FS_CHANNELS];
static struct t32_fs_bind fs_bind[T32_FS_MAX_BINDS];
static struct t32_fs_sink fs_sink[T32_FS_MAX_SINKS];
static pthread_once_t fs_once = PTHREAD_ONCE_INIT;

/* a buffer nobody holds goes back to the driver at once, also while PM_Suspend stops or has stopped the
 * channel (the stream stays on); only DisableChn's stream-off ends that.  Vendor VBMUnLockFrame queues at
 * refcount 0 inside release_Frame under the frame lock and does not look at the channel state word +52
 * (T32 2.2.0 0x2ad54 -> QBUF 0x1391bc, T33 2.0.2.1 0x2ec84 -> QBUF 0x1335e8, #2332) */
#define FS_FLOWS(c) ((c)->run || (c)->suspended)

static void fs_init_once(void)
{
    pthread_condattr_t ca;
    int i;

    pthread_condattr_init(&ca);
    pthread_condattr_setclock(&ca, CLOCK_MONOTONIC);
    for (i = 0; i < T32_FS_CHANNELS; i++) {
        fs_chn[i].fd = -1;
        pthread_cond_init(&fs_chn[i].ready, &ca);
    }
    pthread_condattr_destroy(&ca);
}

static struct t32_fs_chn *fs_get(int chn)
{
    pthread_once(&fs_once, fs_init_once);
    if (chn < 0 || chn >= T32_FS_CHANNELS)
        return NULL;
    return &fs_chn[chn];
}

static int fs_ioctl(int fd, uint32_t req, void *arg, const char *name)
{
    int rc = ioctl(fd, req, arg);

    if (rc < 0)
        IMP_LOG_ERR(TAG, "%s (0x%08x) failed: %s", name, req, strerror(errno));
    return rc;
}

#define FS_IOCTL(fd, req, arg) fs_ioctl((fd), OI_T32_IOC_##req, (arg), #req)

static uint64_t fs_now_us(void)
{
    return IMP_System_GetTimeStamp();
}

/* ---- buffers ------------------------------------------------------------ */
static void fs_free_dma(IMPDMABufferInfo *d)
{
    if (d->phys_addr)
        DMA_FreePhys(d->phys_addr);
    else if (d->virt_addr)
        free((void *)(uintptr_t)d->virt_addr);     /* a heap depth copy (fs_alloc_heap, #1004) */
    memset(d, 0, sizeof(*d));
}

/* GetFrame depth copies live in the heap, as the vendor: T33 2.0.2.1 SetFrameDepth 0x1397a0-0x1397c0 and T32 2.2.0
 * 0x13f140-0x13f168 (objdump addresses) calloc(1, frame size at chn+0x1f0) per depth node, the pointer goes to the
 * node frame's virAddr (+28), phyAddr (+24) stays 0.  In rmem two 1080p copies (3 MB each) did not fit next to the
 * capture buffers on the T33L (rmem=13M: "fs-depth: cannot allocate 3133440 bytes", every GetFrame timed out, #1004). */
static int fs_alloc_heap(IMPDMABufferInfo *d, uint32_t size)
{
    void *p = calloc(1, size);

    memset(d, 0, sizeof(*d));
    if (!p) {
        IMP_LOG_ERR(TAG, "fs-depth: cannot allocate %u bytes", size);
        return -1;
    }
    d->virt_addr = (uint32_t)(uintptr_t)p;
    d->size = size;
    return 0;
}

static int fs_alloc(IMPDMABufferInfo *d, uint32_t size, const char *tag)
{
    memset(d, 0, sizeof(*d));
    if (DMA_AllocDescriptor(d, (int)size, tag) < 0 || !d->phys_addr || !d->virt_addr) {
        IMP_LOG_ERR(TAG, "%s: cannot allocate %u bytes", tag, size);
        memset(d, 0, sizeof(*d));
        return -1;
    }
    return 0;
}

/* FrameSource pools (#445): vendor table of 33 channel -> pool ids, -1 none */
#define T32_FS_POOL_CHNS 33
static int fs_pool[T32_FS_POOL_CHNS];
static int fs_pool_init;

int IMP_MemPool_GetById(int pool_id, void *info_out);

/* a capture buffer: from the channel's pool when SetPool bound one */
static int fs_alloc_chn(int chn, IMPDMABufferInfo *d, uint32_t size)
{
    int pool = -1;

    pthread_once(&fs_once, fs_init_once);
    if (fs_pool_init && chn >= 0 && chn < T32_FS_POOL_CHNS)
        pool = fs_pool[chn];
    if (pool < 0)
        return fs_alloc(d, size, "fs-chn");
    memset(d, 0, sizeof(*d));
    if (DMA_PoolAllocDescriptor(pool, d, (int)size, "fs-chn") < 0 || !d->phys_addr ||
        !d->virt_addr) {
        IMP_LOG_ERR(TAG, "chn %d: pool %d cannot give %u bytes", chn, pool, size);
        memset(d, 0, sizeof(*d));
        return -1;
    }
    return 0;
}

static void fs_fill_frame(const struct t32_fs_chn *c, int chn, int index,
                          const IMPDMABufferInfo *d, IMPFrameInfo *f)
{
    memset(f, 0, sizeof(*f));
    f->index = index;
    f->pool_idx = chn;
    f->width = c->pw;               /* the joint size for a joint's output channel (#784) */
    f->height = c->ph;
    f->pixfmt = PIX_FMT_NV12;
    f->size = c->length;
    f->phyAddr = c->direct ? OI_T32_IVDC_SRC_Y : d->phys_addr;
    f->virAddr = c->direct ? 0 : d->virt_addr;
}

static void fs_fill_qbuf(const struct t32_fs_chn *c, struct t32_fs_buf *b, int index)
{
    T32IocBuffer *q = &b->q;

    memset(q, 0, sizeof(*q));
    q->index = (uint32_t)index;
    q->type = T32_BUF_TYPE_CAPTURE;
    q->memory = T32_BUF_MEMORY_USERPTR;
    q->m = c->direct ? OI_T32_IVDC_SRC_Y : b->dma.phys_addr;
    q->length = c->length;
    q->uv_addr = c->direct ? 0 : b->dma.phys_addr + b->uv_off;
    q->stride = c->direct ? c->stride : c->pstride;     /* a joint's stride (#784) */
    q->state = 1;
    q->geom = c->height << 16 | c->width;
    q->reserved = (uint32_t)(uintptr_t)b;
}

static void fs_joint_requeue_locked(struct t32_fs_chn *c, struct t32_fs_buf *b);

static int fs_qbuf(struct t32_fs_chn *c, struct t32_fs_buf *b)
{
    T32IocBuffer q = b->q;

    if (c->joint)
        fs_joint_requeue_locked(c, b);
    if (FS_IOCTL(c->fd, QBUF, &q) < 0)
        return -1;
    b->out = 0;
    return 0;
}

/* depth copies: allocate up to c->depth (geometry known), free the rest */
/* bytes of one GetFrame depth copy: the I2D output when the channel turns its frames */
static uint32_t fs_slot_size(const struct t32_fs_chn *c)
{
    return c->i2d_on && c->i2d_geom.dst_size > c->palloc ? c->i2d_geom.dst_size : c->palloc;
}

/* no-copy depth (#784): give the slot's capture buffer back (queued again once nobody holds it) */
static void fs_nocopy_put_locked(struct t32_fs_chn *c, struct t32_fs_slot *s)
{
    struct t32_fs_buf *b = s->nb;

    s->nb = NULL;
    s->state = SLOT_FREE;
    if (b && b->holds > 0 && --b->holds == 0 && b->out && FS_FLOWS(c) && !c->direct)
        fs_qbuf(c, b);
}

static void fs_slots_sync_locked(struct t32_fs_chn *c)
{
    int i;

    for (i = 0; i < T32_FS_MAX_DEPTH; i++) {
        struct t32_fs_slot *s = &c->slot[i];
        int want = c->enabled && i < c->depth;

        if (s->nb) {
            /* no-copy slot: no memory of its own, it only holds a capture buffer */
            if (!want && s->state == SLOT_READY)
                fs_nocopy_put_locked(c, s);
            continue;
        }
        if (c->nocopy && !c->i2d_on) {
            if (s->dma.virt_addr && s->state != SLOT_USER && s->state != SLOT_FILLING)
                fs_free_dma(&s->dma);
            if (s->state != SLOT_USER && s->state != SLOT_FILLING)
                s->state = SLOT_FREE;
            continue;
        }
        if (want && !s->dma.virt_addr && c->alloc) {
            if (fs_alloc_heap(&s->dma, fs_slot_size(c)) == 0)
                s->state = SLOT_FREE;
        } else if (!want && s->dma.virt_addr && s->state != SLOT_USER &&
                   s->state != SLOT_FILLING) {
            fs_free_dma(&s->dma);
            s->state = SLOT_FREE;
        }
    }
}

/* attribute the running channel works with: the EnableChn snapshot (vendor 2.2.0 SetChnAttr only stores, #938) */
#define FS_LIVE(c) ((c)->enabled ? &(c)->attr_run : &(c)->attr)

#include "t32/openimp_t32_fs_joint.inc"

/* ---- frame thread ------------------------------------------------------- */
/* No frame-rate drop here (#921): the vendor FrameSource hands every sensor frame on, whatever the channel's
 * outFrmRate.  T33 2.0.2.1: the DQBUF callback 0x134638 (DQBUF at 0x1346d8) only records the fps word
 * (set_framesource_fps 0x1345e0) and hands the frame to vbm_get_frame; the frame update 0x134eb4 (copies, depth
 * list, VBMLockFrameByPaddr) has no rate test; SET_FRAME_FORMAT rate bits 0 / mask 1 (0x132be4 / 0x132bec).
 * T32 2.2.0 on_framesource_group_data_update (Ghidra 0x14a404) likewise.  QEMU T33, vendor lib + vendor ko, 30 fps
 * sensor: outFrmRate 15 and 5 both gave 12 GetFrame frames for 12 / 14 DQBUF at the sensor rate, and a bound
 * H.264 channel at 15/1 behind outFrmRate 5 coded 15 fps (the encoder drops against the sensor rate). */
static struct t32_fs_slot *fs_pick_slot_locked(struct t32_fs_chn *c)
{
    struct t32_fs_slot *best = NULL;
    int i;

    for (i = 0; i < c->depth && i < T32_FS_MAX_DEPTH; i++)
        if ((c->slot[i].dma.virt_addr || (c->nocopy && !c->i2d_on)) && c->slot[i].state == SLOT_FREE)
            return &c->slot[i];
    /* no copy: the vendor takes a free node only (the capture buffers held for GetFrame stay held) */
    if (c->nocopy && !c->i2d_on)
        return NULL;
    /* none free: replace the oldest waiting copy */
    for (i = 0; i < c->depth && i < T32_FS_MAX_DEPTH; i++) {
        struct t32_fs_slot *s = &c->slot[i];

        if (s->dma.virt_addr && s->state == SLOT_READY &&
            (!best || (int32_t)(s->seq - best->seq) < 0))
            best = s;
    }
    return best;
}

/* the capture buffer (Y stride x ALIGN16(h), then UV) as packed NV12 */
/* the picture the sinks see before I2D: the LDC output when the channel runs one (#978), else the capture */
static const IMPDMABufferInfo *fs_pic_dma(const struct t32_fs_chn *c, const struct t32_fs_buf *b)
{
    return c->ldc_on ? &b->ldc : &b->dma;
}

static void fs_pack_nv12(const struct t32_fs_chn *c, const struct t32_fs_buf *b, uint8_t *dst)
{
    const uint8_t *y = (const uint8_t *)(uintptr_t)fs_pic_dma(c, b)->virt_addr;
    const uint8_t *uv = y + b->uv_off;
    uint32_t r;

    for (r = 0; r < c->ph; r++)
        memcpy(dst + r * c->pw, y + r * c->pstride, c->pw);
    dst += c->pw * c->ph;
    for (r = 0; r < c->ph / 2; r++)
        memcpy(dst + r * c->pw, uv + r * c->pstride, c->pw);
}

static void fs_packed_info(const struct t32_fs_chn *c, int chn, const struct t32_fs_buf *b,
                           void *data, IMPFrameInfo *f)
{
    *f = b->frame;
    f->pool_idx = chn;
    f->width = c->pw;
    f->height = c->ph;
    f->pixfmt = PIX_FMT_NV12;
    f->size = c->pw * c->ph * 3 / 2;            /* vendor: w x h x 3/2 for NV12 */
    f->phyAddr = 0;
    f->virAddr = (uint32_t)(uintptr_t)data;
}

static int fs_collect_sinks_locked(int chn, int direct, OpenIMP_T32_FrameSink *fn, void **ctx,
                                   int max);
static int fs_cpu_sink_locked(int chn);
static void fs_ex_offer_locked(struct t32_fs_chn *c, struct t32_fs_buf *b);

/*
 * #1322: the CPU cache lines of a capture buffer are dropped only for a picture the CPU reads.  The engines read DRAM.
 * The vendor 2.2.0 library does it
 * in the IVS module alone (imp_flush_frame 0x15a764, called at 0x158d74; ours: ivs_invalidate).
 */
static void fs_cpu_view(const struct t32_fs_chn *c, struct t32_fs_buf *b)
{
    b->cpu_clean = 0;
    if (b->cpu_valid || c->direct)
        return;
    b->cpu_valid = 1;
    DMA_RmemFlushCache((void *)(uintptr_t)b->dma.virt_addr, c->alloc, 2);
}

/* after DQBUF, before the picture goes out: 0 = no invalidate, 2 = the CPU reads this channel's pictures (copies, a
 * turned / unwarped picture, a receiver that is neither encoder nor IVS), 1 = only this buffer (new, or the CPU had
 * it before and may have left dirty lines). */
static int fs_cpu_wants(int chn, const struct t32_fs_chn *c, const struct t32_fs_buf *b)
{
    int want;

    pthread_mutex_lock(&fs_lock);
    want = c->i2d_on || c->depth > 0 || c->ex_want > 0 || c->snap == 1 ||
           (c->cache && c->cache_cap > 0) || fs_cpu_sink_locked(chn);
#if defined(PLATFORM_T33)
    want = want || c->rot_mode;
#else
    want = want || c->ldc_on;
#endif
    pthread_mutex_unlock(&fs_lock);
    return want ? 2 : !b->cpu_clean;
}

/* delay FIFO and SnapFrame: called by the frame thread for every passed frame */
static void fs_cache_feed(int chn, struct t32_fs_chn *c, struct t32_fs_buf *b)
{
    struct t32_fs_cached *e = NULL;
    void *snap_buf = NULL;
    IMPFrameInfo *snap_info = NULL;

    pthread_mutex_lock(&fs_lock);
    if (c->cache && c->cache_cap > 0) {
        e = &c->cache[c->cache_next];
        e->valid = 0;           /* being refilled: GetTimedFrame skips it */
        c->cache_next = (c->cache_next + 1) % c->cache_cap;
        if (!e->data)
            e->data = malloc(c->pw * c->ph * 3 / 2);
        if (!e->data)
            e = NULL;
    }
    if (c->snap == 1) {
        c->snap = 2;
        snap_buf = c->snap_buf;
        snap_info = c->snap_info;
    }
    pthread_mutex_unlock(&fs_lock);
    if (!e && !snap_buf)
        return;
    fs_cpu_view(c, b);
    if (e)
        fs_pack_nv12(c, b, e->data);
    if (snap_buf) {
        fs_pack_nv12(c, b, snap_buf);
        if (snap_info)
            fs_packed_info(c, chn, b, snap_buf, snap_info);
    }
    pthread_mutex_lock(&fs_lock);
    if (e && c->cache) {
        fs_packed_info(c, chn, b, e->data, &e->info);
        e->valid = 1;
    }
    if (snap_buf)
        c->snap = 3;
    pthread_cond_broadcast(&c->ready);
    pthread_mutex_unlock(&fs_lock);
}

static void fs_cache_free_locked(struct t32_fs_chn *c)
{
    int i;

    if (c->cache) {
        for (i = 0; i < c->cache_cap; i++)
            free(c->cache[i].data);
        free(c->cache);
    }
    c->cache = NULL;
    c->cache_cap = c->cache_next = 0;
}


/* ---- T32 I2D (#445) ------------------------------------------------------
 * Vendor libimp T32 2.2.0 (i2d_enable_ch%d, VBMCreateI2dPool): a channel
 * whose i2dattr enables a rotation / flip / mirror runs every captured NV12
 * frame through /dev/i2d (drivers/video/ingenic_i2d, the T40/T41 ABI:
 * IOCTL_I2D_START with struct i2d_param, the call returns when the block is
 * done) into an I2D buffer of its own and hands that one to GetFrame and
 * the bound modules; 90 / 270 give picHeight x picWidth frames.  Shared
 * helpers: src/t40/p1_i2d.h.  The T33(L) vendor 2.0.2.1 does not apply
 * the attribute (QEMU, #445), so the T33 build keeps it only.  Output line
 * pitch ALIGN16(width) as the T32 capture buffers (the T40 driver needs
 * ALIGN32 for 90 / 270 on silicon: not known for the T32, no camera).
 * The delay FIFO and SnapFrame copy the unturned capture (not modelled). */
#if !defined(PLATFORM_T33)
static int fs_i2d_fd = -1;
#endif

static void fs_i2d_frame(const struct t32_fs_chn *c, const IMPDMABufferInfo *d, IMPFrameInfo *f)
{
    f->width = c->i2d_geom.out_w;
    f->height = c->i2d_geom.out_h;
    f->size = c->i2d_geom.out_w * c->i2d_geom.out_h * 3 / 2;
    f->phyAddr = d->phys_addr;
    f->virAddr = d->virt_addr;
}

#if defined(PLATFORM_T33)
/*
 * T33 software rotation (#731, OpenIMP extension: the vendor 2.0.2.1 has no
 * IMP_FrameSource_SetChnRotate and switches its I2D off on the T33L).  The
 * unified OpenIMP rotation path of the SoCs without hardware rotation
 * (T10/T20/T21/T23/T30/T31, docs/T31_ROTATE.md): IMP_FrameSource_SetChnRotate
 * (rotTo90 1 = 90 CCW, 2 = 90 CW, 3 = 180, OpenIMP extension), before
 * EnableChn, with the channel's size; every captured frame is rotated by
 * nv12_rotate (MXU2 where the selftest passes, else C) into a second buffer
 * of its capture buffer, the frame record of the consumers (encoder, OSD,
 * GetFrame copies) points there with the rotated size, as the T32 I2D pass
 * does (no copy back).  Envelope as the T30 (XBurst1 + MXU2): both sides
 * multiples of 16, at most 1280x720 pixels (sub streams; the HERA encoder
 * needs a width of a multiple of 16 anyway).  The delay FIFO and SnapFrame
 * copy the unrotated capture, as with the I2D pass.
 */
#define FS_ROT_MAX_W 1280u
#define FS_ROT_MAX_H 720u
#define FS_ROT_CFG(m, w, h) ((uint32_t)(m) << 26 | (uint32_t)(w) << 13 | (uint32_t)(h))

static uint32_t fs_rot_cfg[T32_FS_CHANNELS];

static uint32_t fs_rot_max_pixels(void)
{
    static uint32_t max_pixels;

    if (!max_pixels) {
        const char *e = getenv("OPENIMP_FS_ROTATE_MAX_PIXELS");     /* tests only */
        unsigned long v = e && e[0] ? strtoul(e, NULL, 0) : 0;

        max_pixels = v && v <= 4096ul * 4096ul ? (uint32_t)v : FS_ROT_MAX_W * FS_ROT_MAX_H;
    }
    return max_pixels;
}

static uint64_t fs_rot_now_us(void)
{
    struct timespec ts;

    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (uint64_t)ts.tv_sec * 1000000u + (uint64_t)ts.tv_nsec / 1000u;
}

/* EnableChn: lock held, capture buffers allocated */
static void fs_rot_arm_locked(struct t32_fs_chn *c, int chn)
{
    uint32_t cfg = __atomic_load_n(&fs_rot_cfg[chn], __ATOMIC_ACQUIRE);
    int mode = (int)(cfg >> 26), i;
    uint32_t w = (cfg >> 13) & 0x1fffu, h = cfg & 0x1fffu, ow, oh;

    c->i2d_on = 0;
    c->rot_mode = 0;
    c->rot_frames = 0;
    c->rot_us = 0;
    c->rot_max_us = 0;
    if (mode == NV12_ROT_NONE || c->direct)
        return;
    if (w != c->width || h != c->height || nv12_rotate_out_dims(mode, w, h, &ow, &oh) != 0) {
        IMP_LOG_ERR(TAG, "chn %d: rotate %d set for %ux%u, channel is %ux%u: not rotated", chn, mode, w, h,
                    c->width, c->height);
        return;
    }
    c->i2d_geom.out_w = ow;
    c->i2d_geom.out_h = oh;
    c->i2d_geom.dst_pitch = nv12_rotate_pitch(ow);
    c->i2d_geom.dst_size = (uint32_t)nv12_rotate_frame_size(ow, oh);
    for (i = 0; i < c->nbufs; i++)
        if (fs_alloc(&c->buf[i].i2d, c->i2d_geom.dst_size, "fs-rot") < 0) {
            IMP_LOG_ERR(TAG, "chn %d: no memory for the rotation buffers: not rotated", chn);
            for (i = 0; i < c->nbufs; i++)
                fs_free_dma(&c->buf[i].i2d);
            return;
        }
    c->rot_mode = mode;
    c->i2d_on = 1;
    for (i = 0; i < c->nbufs; i++)
        fs_i2d_frame(c, &c->buf[i].i2d, &c->buf[i].frame);
    IMP_LOG_INFO(TAG, "chn %d: rotate %ux%u -> %ux%u mode %d (software, %s)", chn, w, h, ow, oh, mode,
                 nv12_rotate_get_impl() == 1 ? "MXU2" : "C");
}

/* the frame thread, no lock: one capture buffer into its rotation buffer */
static void fs_rot_run(int chn, struct t32_fs_chn *c, struct t32_fs_buf *b)
{
    uint64_t t0 = fs_rot_now_us();
    uint32_t dt;

    if (nv12_rotate((const uint8_t *)(uintptr_t)b->dma.virt_addr, (uint8_t *)(uintptr_t)b->i2d.virt_addr,
                    c->width, c->height, c->rot_mode) != 0) {
        if (!c->i2d_errors++)
            IMP_LOG_ERR(TAG, "chn %d: rotate failed", chn);
        return;
    }
    /* write the picture back before the encoder / OSD DMA reads it */
    DMA_RmemFlushCache((void *)(uintptr_t)b->i2d.virt_addr, c->i2d_geom.dst_size, 1);
    dt = (uint32_t)(fs_rot_now_us() - t0);
    c->i2d_runs++;
    c->rot_us += dt;
    if (dt > c->rot_max_us)
        c->rot_max_us = dt;
    if (++c->rot_frames == 300u || c->i2d_runs == 1u) {
        IMP_LOG_INFO(TAG, "chn %d: rotate %ux%u mode %d: avg %u us max %u us /frame (%s)", chn, c->width,
                     c->height, c->rot_mode, (uint32_t)(c->rot_us / c->rot_frames), c->rot_max_us,
                     nv12_rotate_get_impl() == 1 ? "MXU2" : "C");
        c->rot_frames = 0;
        c->rot_us = 0;
        c->rot_max_us = 0;
    }
}

int IMP_FrameSource_SetChnRotate(int chnNum, int rotTo90, int width, int height)
{
    int mode = rotTo90 & 0xff;
    uint32_t ow, oh;

    if (chnNum < 0 || chnNum >= T32_FS_CHANNELS)
        return -1;
    if (mode == NV12_ROT_NONE) {
        __atomic_store_n(&fs_rot_cfg[chnNum], 0u, __ATOMIC_RELEASE);
        return 0;
    }
    if (nv12_rotate_out_dims(mode, 1, 1, &ow, &oh) != 0 || width <= 0 || height <= 0 ||
        width > 4096 || height > 4096 || ((width | height) & 15)) {
        IMP_LOG_ERR(TAG, "SetChnRotate ch%d: rotTo90 %d %dx%d not supported (multiples of 16)", chnNum, mode,
                    width, height);
        return -1;
    }
    if ((uint32_t)width * (uint32_t)height > fs_rot_max_pixels()) {
        IMP_LOG_ERR(TAG, "SetChnRotate ch%d: %dx%d not rotated: software rotation is limited to %u pixels "
                    "(sub stream) on this SoC", chnNum, width, height, fs_rot_max_pixels());
        return -1;
    }
    __atomic_store_n(&fs_rot_cfg[chnNum], FS_ROT_CFG(mode, width, height), __ATOMIC_RELEASE);
    return 0;
}

/* streamer capability marker and envelope (docs/OPENIMP_BEYOND_VENDOR.md, #212) */
const int OpenIMP_Cap_FsRotate = 1;

int OpenIMP_FS_RotateLimits(int chn, int *max_w, int *max_h, int *max_fps, int *align)
{
    if (chn < 0 || chn >= T32_FS_CHANNELS)
        return -1;
    if (max_w)
        *max_w = (int)FS_ROT_MAX_W;
    if (max_h)
        *max_h = (int)(fs_rot_max_pixels() / FS_ROT_MAX_W);
    if (max_fps)
        *max_fps = 0;
    if (align)
        *align = 16;
    return 0;
}
#endif

/* EnableChn: lock held, capture buffers allocated */
static void fs_i2d_arm_locked(struct t32_fs_chn *c, int chn)
{
#if defined(PLATFORM_T33)
    fs_rot_arm_locked(c, chn);
#else
    const IMPFSI2DAttr *a = &FS_LIVE(c)->i2dattr;
    int i;

    c->i2d_on = 0;
    c->i2d_runs = c->i2d_errors = 0;
    if (c->direct || !p1_i2d_active(a->i2d_enable, a->flip_enable, a->mirr_enable,
                                    a->rotate_enable, a->rotate_angle))
        return;
    if (p1_i2d_geometry(c->width, c->height, a->rotate_enable, a->rotate_angle, &c->i2d_geom) < 0) {
        IMP_LOG_ERR(TAG, "chn %d: I2D %ux%u angle %d not possible (8-aligned size, 16-aligned width for 90/270)",
                    chn, c->width, c->height, a->rotate_angle);
        return;
    }
    c->i2d_geom.src_pitch = c->stride;
    c->i2d_geom.dst_pitch = ALIGN_UP(c->i2d_geom.out_w, 16);
    c->i2d_geom.dst_size = c->i2d_geom.dst_pitch * ALIGN_UP(c->i2d_geom.out_h, 16) * 3 / 2;
    if (fs_i2d_fd < 0) {
        fs_i2d_fd = open("/dev/i2d", O_RDWR | O_CLOEXEC);
        if (fs_i2d_fd < 0) {
            IMP_LOG_ERR(TAG, "chn %d: /dev/i2d: %s", chn, strerror(errno));
            return;
        }
    }
    for (i = 0; i < c->nbufs; i++) {
        struct t32_fs_buf *b = &c->buf[i];

        if (fs_alloc(&b->i2d, c->i2d_geom.dst_size, "fs-i2d") < 0) {
            IMP_LOG_ERR(TAG, "chn %d: no memory for the I2D buffers", chn);
            for (i = 0; i < c->nbufs; i++)
                fs_free_dma(&c->buf[i].i2d);
            return;
        }
    }
    c->i2d_attr = *a;
    c->i2d_on = 1;
    for (i = 0; i < c->nbufs; i++)
        fs_i2d_frame(c, &c->buf[i].i2d, &c->buf[i].frame);
    IMP_LOG_INFO(TAG, "chn %d: I2D %ux%u -> %ux%u (rotate %d/%d flip %d mirror %d)", chn, c->width, c->height,
                 c->i2d_geom.out_w, c->i2d_geom.out_h, a->rotate_enable, a->rotate_angle, a->flip_enable,
                 a->mirr_enable);
#endif
}

#if !defined(PLATFORM_T33)
/* ---- T32 offline LDC of a channel (#978) ----------------------------------------------------------------------------------------
 * Vendor 2.2.0 (system_get_cpu_type 0 / 1, every T32): IMP_FrameSource_EnableChn (0x00154b88) with no job yet (chn+0x44c) and the
 * SetChnAttr_Expand attribute enabled (chn+0x450 == 1) marks the channel (chn+0x440 = 1, size = picWidth / picHeight), and for the
 * first user (fs+0x39f4, under g_ldc_init_mutex) calls IMP_ISP_LDC_SetMode(1) + IMP_ISP_LDC_OfflineInit(1); then
 * IMP_ISP_LDC_OfflineCreateJob({func 4, w | h << 16, block size, 1, lut_name[128] at word 4}) and keeps the handle (word 36; the
 * result is not checked).  The frame thread (on_framesource_group_data_update 0x0014a404) runs every captured frame of a marked,
 * non-direct channel through IMP_ISP_LDC_OfflineSubmitTask({job, Y in, UV in, Y out, UV out, stride in | out << 16, -, 4}) before the
 * bound modules get it (the result not checked either), into the frame the sinks see; with the I2D on as well the LDC output goes
 * to the I2D.  DisableChn keeps the job; DestroyChn (0x0015079c..) destroys it, clears the marks and, for the last user, calls
 * OfflineInit(0).  Here: the LDC writes into a buffer of its own next to the capture buffer (as the I2D path does), GetFrame and
 * the sinks get that one.  The delay FIFO and SnapFrame keep the capture (as for the I2D). */
#define T32_FS_LDC_CHNS 12
struct t32_fs_ldc_attr { int enable, priority, size; char lut_name[128]; };
static struct t32_fs_ldc_attr fs_ldc_attr[T32_FS_LDC_CHNS];
static uint32_t fs_ldc_job[T32_FS_LDC_CHNS];          /* chn+0x44c */
static uint8_t fs_ldc_mark[T32_FS_LDC_CHNS];          /* chn+0x440 */
static uint8_t fs_ldc_user[T32_FS_LDC_CHNS];          /* counted in fs_ldc_users */
static pthread_mutex_t fs_ldc_mutex = PTHREAD_MUTEX_INITIALIZER;     /* g_ldc_init_mutex */
static int fs_ldc_users, fs_ldc_inited;               /* fs+0x39f4 / fs+0x39f6 */

extern int32_t IMP_ISP_LDC_SetMode(int mode);
extern int32_t IMP_ISP_LDC_OfflineInit(int mode);
extern int32_t IMP_ISP_LDC_OfflineCreateJob(void *attr);
extern int32_t IMP_ISP_LDC_OfflineDestroyJob(uint32_t job);
extern int32_t IMP_ISP_LDC_OfflineSubmitTask(void *task);

/* EnableChn: lock held, capture buffers allocated */
static void fs_ldc_arm_locked(struct t32_fs_chn *c, int chn)
{
    const IMPFSChnAttr *at = FS_LIVE(c);
    uint32_t a[38];
    int i;

    c->ldc_on = 0;
    c->ldc_runs = c->ldc_errors = 0;
    if (chn < 0 || chn >= T32_FS_LDC_CHNS)
        return;
    if (!fs_ldc_job[chn]) {
        if (fs_ldc_attr[chn].enable == 1)
            fs_ldc_mark[chn] = 1;
        if (fs_ldc_mark[chn]) {
            pthread_mutex_lock(&fs_ldc_mutex);
            if (!fs_ldc_users) {
                (void)IMP_ISP_LDC_SetMode(1);
                (void)IMP_ISP_LDC_OfflineInit(1);
                fs_ldc_inited = 1;
            }
            if (!fs_ldc_user[chn]) {
                fs_ldc_user[chn] = 1;
                fs_ldc_users++;
            }
            pthread_mutex_unlock(&fs_ldc_mutex);
            memset(a, 0, sizeof(a));
            a[0] = 4;
            a[1] = ((uint32_t)at->picHeight & 0xffffu) << 16 | ((uint32_t)at->picWidth & 0xffffu);
            a[2] = (uint32_t)fs_ldc_attr[chn].size;
            a[3] = 1;
            memcpy(&a[4], fs_ldc_attr[chn].lut_name, sizeof(fs_ldc_attr[chn].lut_name));
            (void)IMP_ISP_LDC_OfflineCreateJob(a);
            fs_ldc_job[chn] = a[36];
            if (!a[36]) {           /* #978: a refused block (changed since SetChnAttr_Expand): no job, frames pass uncorrected */
                IMP_LOG_ERR(TAG, "chn %d: no offline LDC job (parameter file %.128s refused), LDC off", chn,
                            fs_ldc_attr[chn].lut_name);
                return;
            }
            IMP_LOG_INFO(TAG, "chn %d: offline LDC job 0x%x (%dx%d, block %d, lut %.128s)", chn, a[36], at->picWidth,
                         at->picHeight, fs_ldc_attr[chn].size, fs_ldc_attr[chn].lut_name);
        }
    }
    if (c->direct || !fs_ldc_mark[chn])
        return;
    for (i = 0; i < c->nbufs; i++) {
        if (fs_alloc(&c->buf[i].ldc, c->alloc, "fs-ldc") < 0) {
            IMP_LOG_ERR(TAG, "chn %d: no memory for the LDC buffers", chn);
            for (i = 0; i < c->nbufs; i++)
                fs_free_dma(&c->buf[i].ldc);
            return;
        }
    }
    c->ldc_on = 1;
    c->ldc_chn = chn;
    for (i = 0; i < c->nbufs; i++) {
        c->buf[i].frame.phyAddr = c->buf[i].ldc.phys_addr;
        c->buf[i].frame.virAddr = c->buf[i].ldc.virt_addr;
    }
}

/* the frame thread, no lock: one captured buffer through the LDC job */
static void fs_ldc_run(struct t32_fs_chn *c, struct t32_fs_buf *b)
{
    uint32_t t[8], uv = c->stride * ALIGN_UP(c->height, 16);

    t[0] = fs_ldc_job[c->ldc_chn];
    t[1] = b->dma.phys_addr;
    t[2] = b->dma.phys_addr + uv;
    t[3] = b->ldc.phys_addr;
    t[4] = b->ldc.phys_addr + uv;
    t[5] = (c->stride & 0xffffu) << 16 | (c->stride & 0xffffu);
    t[6] = 0;
    t[7] = 4;
    if (IMP_ISP_LDC_OfflineSubmitTask(t) != 0) {
        if (!c->ldc_errors++)
            IMP_LOG_ERR(TAG, "chn %d: LDC_OfflineSubmitTask failed (job 0x%x)", c->ldc_chn, t[0]);
        return;
    }
    c->ldc_runs++;
    DMA_RmemFlushCache((void *)(uintptr_t)b->ldc.virt_addr, c->alloc, 2);
}

/* DestroyChn: the job and the marks go, the last user closes the offline LDC */
static void fs_ldc_destroy(int chn)
{
    if (chn < 0 || chn >= T32_FS_LDC_CHNS)
        return;
    if (fs_ldc_job[chn]) {
        (void)IMP_ISP_LDC_OfflineDestroyJob(fs_ldc_job[chn]);
        fs_ldc_job[chn] = 0;
    }
    fs_ldc_mark[chn] = 0;
    pthread_mutex_lock(&fs_ldc_mutex);
    if (fs_ldc_user[chn]) {
        fs_ldc_user[chn] = 0;
        if (fs_ldc_users < 2 && fs_ldc_inited) {
            (void)IMP_ISP_LDC_OfflineInit(0);
            fs_ldc_inited = 0;
        }
        fs_ldc_users--;
    }
    pthread_mutex_unlock(&fs_ldc_mutex);
}
#endif

#if !defined(PLATFORM_T33)
/* the frame thread, no lock: one buffer through the block */
static void fs_i2d_run(struct t32_fs_chn *c, struct t32_fs_buf *b)
{
    struct p1_i2d_param p;
    const IMPFSI2DAttr *a = &c->i2d_attr;

    p1_i2d_fill(&p, c->width, c->height, a->flip_enable, a->mirr_enable, a->rotate_enable, a->rotate_angle,
                &c->i2d_geom, fs_pic_dma(c, b)->phys_addr, b->i2d.phys_addr);
    /* the T32 driver takes dst_addr_uv as given (the T40 one derives it): 0 would
     * send the chroma to physical address 0; source UV as the driver derives it */
    p.src_addr_uv = fs_pic_dma(c, b)->phys_addr + c->stride * ALIGN_UP(c->height, 16);
    p.dst_addr_uv = b->i2d.phys_addr + c->i2d_geom.dst_pitch * ALIGN_UP(c->i2d_geom.out_h, 16);
    if (ioctl(fs_i2d_fd, P1_I2D_IOC_START, &p) < 0) {
        if (!c->i2d_errors++)
            IMP_LOG_ERR(TAG, "I2D start: %s", strerror(errno));
        return;
    }
    c->i2d_runs++;
    DMA_RmemFlushCache((void *)(uintptr_t)b->i2d.virt_addr, c->i2d_geom.dst_size, 2);
}
#endif

static void fs_deliver(int chn, struct t32_fs_chn *c, struct t32_fs_buf *b)
{
    OpenIMP_T32_FrameSink fn[T32_FS_MAX_BINDS];
    void *ctx[T32_FS_MAX_BINDS];
    struct t32_fs_slot *slot;
    int i, nsinks, done = 0;

    /* every cell this channel reaches, breadth first: the FrameSource
     * channel's own receivers, then those behind an OSD group (which draws
     * into the buffer before it passes it on, as the vendor OSD module) */
    pthread_mutex_lock(&fs_lock);
    nsinks = fs_collect_sinks_locked(chn, c->direct, fn, ctx, T32_FS_MAX_BINDS);
    fs_ex_offer_locked(c, b);
    slot = c->direct ? NULL : fs_pick_slot_locked(c);
    if (slot && c->nocopy && !c->i2d_on) {
        /* SetFrameDepthCopyType(chn, 1) (#784, vendor 2.0.2.1 0x144eb4 / GetFrame 0x14d0dc / ReleaseFrame 0x14db2c):
         * GetFrame gets the capture buffer itself, held (VBMLockFrameByPaddr) until ReleaseFrame, the height rounded
         * up to 16 (the UV plane follows ALIGN16(height) rows); no copy */
        fs_cpu_view(c, b);
        slot->nb = b;
        b->holds++;
        slot->frame = b->frame;
        slot->frame.height = ALIGN_UP(slot->frame.height, 16);
        slot->seq = ++c->dseq;
        slot->state = SLOT_READY;
        pthread_cond_broadcast(&c->ready);
        slot = NULL;
    } else if (slot) {
        slot->state = SLOT_FILLING;
    }
    pthread_mutex_unlock(&fs_lock);

    if (slot) {
        fs_cpu_view(c, b);
#ifndef PLATFORM_T33
        /* T32 (#855): the vendor 2.2.0 library hands GetFrame a packed NV12 frame (UV at width * height; device A/B on
         * the same driver, 640x360: vendor chroma aligned with the luma, ours shifted down by 8 chroma rows because the
         * UV plane followed ALIGN16(height) = 368 luma rows).  IMPFrameInfo has no stride, so pack when the capture
         * buffer is padded. */
        if (!c->i2d_on && (c->pstride != c->pw || ALIGN_UP(c->ph, 16) != c->ph))
            fs_pack_nv12(c, b, (uint8_t *)(uintptr_t)slot->dma.virt_addr);
        else
#else
        if (!c->i2d_on && c->joint && (int)(c - fs_chn) != c->joint->out)
            fs_joint_copy_sub(c, b, (uint8_t *)(uintptr_t)slot->dma.virt_addr);
        else
#endif
        /* NV12 as captured: Y, then UV after ALIGN16(height) rows */
        memcpy((void *)(uintptr_t)slot->dma.virt_addr,
               (void *)(uintptr_t)(c->i2d_on ? b->i2d.virt_addr : fs_pic_dma(c, b)->virt_addr),
               c->i2d_on ? c->i2d_geom.dst_size : c->palloc);
        pthread_mutex_lock(&fs_lock);
        fs_fill_frame(c, chn, (int)(slot - c->slot), &slot->dma, &slot->frame);
        if (c->i2d_on)
            fs_i2d_frame(c, &slot->dma, &slot->frame);
        slot->frame.timeStamp = b->frame.timeStamp;
        slot->seq = ++c->dseq;          /* #826: oldest copy first = delivery order, not the driver sequence */
        slot->state = SLOT_READY;
        c->copied++;
        if (!c->enabled || (int)(slot - c->slot) >= c->depth)
            fs_slots_sync_locked(c);
        pthread_cond_broadcast(&c->ready);
        pthread_mutex_unlock(&fs_lock);
    }
    if (!c->direct)
        fs_cache_feed(chn, c, b);
    if (!nsinks)
        return;
    /* every sink holds the buffer while it runs; one that keeps it gives it
     * back with ReleaseSinkFrame (possibly from another thread at once) */
    pthread_mutex_lock(&fs_lock);
    b->holds += nsinks;
    c->sink_frames++;
    pthread_mutex_unlock(&fs_lock);
    for (i = 0; i < nsinks; i++)
        if (fn[i](ctx[i], chn, &b->frame) != 1)
            done++;
    pthread_mutex_lock(&fs_lock);
    b->holds -= done;
    pthread_mutex_unlock(&fs_lock);
}

/* a blocking framechan request the channel's stop may cancel: the vendor
 * tx-isp-t32.ko does not end LISTEN_BUF / DQBUF at the stream-off, and the
 * vendor library cancels its frame thread there too (#301); no lock is held
 * across it */
static int fs_wait_ioctl(int fd, uint32_t req, void *arg)
{
    int st, ty, rc;

    pthread_setcancelstate(PTHREAD_CANCEL_ENABLE, &st);
    pthread_setcanceltype(PTHREAD_CANCEL_ASYNCHRONOUS, &ty);
    rc = ioctl(fd, req, arg);
    pthread_setcanceltype(PTHREAD_CANCEL_DEFERRED, &ty);
    pthread_setcancelstate(PTHREAD_CANCEL_DISABLE, &st);
    return rc;
}

static void *fs_thread(void *arg)
{
    int chn = (int)(intptr_t)arg;
    struct t32_fs_chn *c = &fs_chn[chn];
    /* LISTEN_BUF's word goes in as -1 first and then as the last answer
     * (the driver only writes it), as the vendor library passes it */
    int32_t count = -1;
    int cst, want;

    openimp_thread_setnamef("oimp-fs-%d", chn);
    t32_thread_rt();
    pthread_setcancelstate(PTHREAD_CANCEL_DISABLE, &cst);
    while (c->run) {
        T32IocBuffer q;
        struct t32_fs_buf *b;

        if (fs_wait_ioctl(c->fd, OI_T32_IOC_LISTEN_BUF, &count) < 0) {
            if (errno != EINTR && c->run) {
                IMP_LOG_ERR(TAG, "framechan%d LISTEN_BUF: %s", chn, strerror(errno));
                usleep(10000);
            }
            continue;
        }
        if (!c->run)
            break;
        if (count <= 0)
            continue;               /* listen timeout without a frame */
        memset(&q, 0, sizeof(q));
        q.type = T32_BUF_TYPE_CAPTURE;
        q.memory = T32_BUF_MEMORY_USERPTR;
        if (fs_wait_ioctl(c->fd, OI_T32_IOC_DQBUF, &q) < 0)
            continue;               /* -EAGAIN: taken by the stream-off */
        if (q.index >= (uint32_t)c->nbufs ||
            q.m != (c->direct ? OI_T32_IVDC_SRC_Y : c->buf[q.index].dma.phys_addr)) {
            IMP_LOG_ERR(TAG, "framechan%d DQBUF: unknown buffer %u pa 0x%08x", chn, q.index, q.m);
            continue;
        }
        b = &c->buf[q.index];
        b->out = 1;
        /* #1655: the capture time the driver stamped, as the vendor (not the dequeue time) */
        b->frame.timeStamp = t32_fs_dqbuf_ts(q.ts_sec, q.ts_usec, OpenIMP_T32_TimeStampBase());
        if (c->joint)
            fs_joint_flush(c, b);
        b->cpu_valid = c->joint != NULL;
        if (!c->joint && !c->direct && (want = fs_cpu_wants(chn, c, b)) != 0) {
            fs_cpu_view(c, b);
            b->cpu_clean = want == 1;
        }
        pthread_mutex_lock(&fs_lock);
        c->frames++;
        c->seq = q.sequence;
        if (q.fps)
            c->fps_word = q.fps;
        pthread_mutex_unlock(&fs_lock);
#if defined(PLATFORM_T33)
        if (c->rot_mode)
            fs_rot_run(chn, c, b);
#else
        if (c->ldc_on)
            fs_ldc_run(c, b);
        if (c->i2d_on)
            fs_i2d_run(c, b);
#endif
        if (c->joint)
            fs_joint_frame(c, chn, b);  /* #784: the output channel waits for the joint frame */
        fs_deliver(chn, c, b);        /* every frame, no rate drop (#921) */
        pthread_mutex_lock(&fs_lock);
        if (c->direct)
            b->out = 0;             /* the driver hands it out again by itself */
        else if (FS_FLOWS(c) && b->out && !b->holds)
            fs_qbuf(c, b);
        pthread_mutex_unlock(&fs_lock);
    }
    return NULL;
}

/* ---- IVDC direct mode (#301) ---------------------------------------------- */
/* MEM_LINE, the DDR overflow ring, SET_PADDR: 0 or -1 */
static int fs_ivdc_ring(struct t32_fs_chn *c)
{
    int32_t lines = 0, pa;
    uint32_t w64 = ALIGN_UP(c->width, 64), size;

    if (OpenIMP_T32_IvdcIoctl(OI_T32_IOC_MEM_LINE, &lines, "MEM_LINE") != 0)
        return -1;
    size = lines > 0 ? w64 * (uint32_t)lines * 3u / 2u : w64 * c->height * 3u / 4u;
    if (fs_alloc(&c->ivdc, size, "ivdc") < 0)
        return -1;
    pa = (int32_t)c->ivdc.phys_addr;
    if (OpenIMP_T32_IvdcIoctl(OI_T32_IOC_SET_PADDR, &pa, "SET_PADDR") != 0) {
        fs_free_dma(&c->ivdc);
        return -1;
    }
    IMP_LOG_INFO(TAG, "chn 0: IVDC direct, %u-byte DDR ring at 0x%08x (mem line %d)", size,
                 c->ivdc.phys_addr, (int)lines);
    return 0;
}

int OpenIMP_T32_FsChnDirect(int chn)
{
    struct t32_fs_chn *c = fs_get(chn);
    int d;

    if (!c)
        return 0;
    pthread_mutex_lock(&fs_lock);
    d = c->enabled && c->direct;
    pthread_mutex_unlock(&fs_lock);
    return d;
}

/* for openimp_t32_fs_enc_ext.c / openimp_t32_ivdc.c (#54 #57): 0 none, 1 created, 2 enabled;
 * the frame depth of the channel (0 = none set) */
int OpenIMP_T32_FsChnState(int chn, int *depth)
{
    struct t32_fs_chn *c = fs_get(chn);
    int st = 0;

    if (depth)
        *depth = 0;
    if (!c)
        return 0;
    pthread_mutex_lock(&fs_lock);
    st = c->enabled ? 2 : c->created ? 1 : 0;
    if (depth)
        *depth = c->depth;
    pthread_mutex_unlock(&fs_lock);
    return st;
}

/* picture size of a created channel (openimp_t32_fs_enc_ext.c joints); -1 when not created */
int OpenIMP_T32_FsChnSize(int chn, int *w, int *h)
{
    struct t32_fs_chn *c = fs_get(chn);
    int rc = -1;

    if (!c)
        return -1;
    pthread_mutex_lock(&fs_lock);
    if (c->created) {
        *w = FS_LIVE(c)->picWidth;
        *h = FS_LIVE(c)->picHeight;
        rc = 0;
    }
    pthread_mutex_unlock(&fs_lock);
    return rc;
}

static int inj_state_locked(int chn);
static int inj_get_attr_locked(int chn, IMPFSChnAttr *a);

/* ---- channel API ---------------------------------------------------------- */
/* window w inside iw x ih (0 = not known) */
static int fs_window_in(const IMPFSChnCrop *w, uint32_t iw, uint32_t ih)
{
    if (w->left < 0 || w->top < 0 || w->width <= 0 || w->height <= 0 ||
        w->left > 0xffff || w->top > 0xffff || w->width > 0xffff || w->height > 0xffff)
        return 0;
    return (!iw || (uint32_t)(w->left + w->width) <= iw) && (!ih || (uint32_t)(w->top + w->height) <= ih);
}

/*
 * #2449: crop, front crop and mirror words of the channel format, as the vendor's do_reset_channel_attr sends them
 * (T32 2.2.0 0x138520, T33 2.0.2.1 0x13295c: enable != 0, top, left, width, height).  The driver's order is front
 * crop on the sensor picture -> scaler -> crop on the scaler's output (tx-isp-t32.ko ispcore_pad_event_handle
 * 0x3000002: scaler off = front crop size, crop off = scaler size), so the picture of the channel is the crop
 * window, not the scaler size.  mirr_enable: the vendor driver stores the word and reads it nowhere.
 * The vendor library checks nothing; a window outside its input or a picture that is not the last step's size
 * would make the ISP write past the buffer, so both are refused here, and so is a scaler above
 * its input like everywhere in this file (an enlarging MSCA stalled the outputs on T31) (beyond vendor).  A crop at 0,0
 * larger than its input (the whole sensor frame next to a scaler, what streamers set, #528) takes nothing away and
 * is sent as no crop.
 * sw x sh: sensor size, 0 = not known (fmt NULL: the windows wait for EnableChn).  Returns 0, or -1 (logged).
 */
static int fs_window(int chn, const IMPFSChnAttr *a, uint32_t sw, uint32_t sh, T32IocFrameFormat *fmt)
{
    uint32_t w = sw, h = sh;                            /* the size after each step */
    int crop = a->crop.enable != 0;

    if (!fmt && (!sw || !sh) && (crop || a->fcrop.enable))
        return 0;
    if (a->fcrop.enable) {
        if (!fs_window_in(&a->fcrop, sw, sh)) {
            IMP_LOG_ERR(TAG, "chn %d: front crop %d,%d %dx%d outside the sensor picture %ux%u", chn,
                        a->fcrop.left, a->fcrop.top, a->fcrop.width, a->fcrop.height, sw, sh);
            return -1;
        }
        w = (uint32_t)a->fcrop.width;
        h = (uint32_t)a->fcrop.height;
    }
    if (a->scaler.enable) {
        /* without a window EnableChn checks the picture against the sensor */
        if ((crop || a->fcrop.enable) &&
            (a->scaler.outwidth <= 0 || a->scaler.outheight <= 0 || a->scaler.outwidth > 0xffff ||
             a->scaler.outheight > 0xffff || (w && (uint32_t)a->scaler.outwidth > w) ||
             (h && (uint32_t)a->scaler.outheight > h))) {
            IMP_LOG_ERR(TAG, "chn %d: scaler %dx%d above its input %ux%u (no upscaling)", chn,
                        a->scaler.outwidth, a->scaler.outheight, w, h);
            return -1;
        }
        w = (uint32_t)a->scaler.outwidth;
        h = (uint32_t)a->scaler.outheight;
    }
    if (crop && w && h && !a->crop.left && !a->crop.top && a->crop.width > 0 && a->crop.height > 0 &&
        (uint32_t)a->crop.width >= w && (uint32_t)a->crop.height >= h &&
        ((uint32_t)a->crop.width != w || (uint32_t)a->crop.height != h || a->crop.width != a->picWidth ||
         a->crop.height != a->picHeight))
        crop = 0;
    if (crop) {
        if (!fs_window_in(&a->crop, w, h)) {
            IMP_LOG_ERR(TAG, "chn %d: crop %d,%d %dx%d outside the scaled picture %ux%u (a window of the sensor "
                        "picture is fcrop)", chn, a->crop.left, a->crop.top, a->crop.width, a->crop.height, w, h);
            return -1;
        }
        w = (uint32_t)a->crop.width;
        h = (uint32_t)a->crop.height;
    }
    if ((crop || a->fcrop.enable || a->scaler.enable) &&
        (w != (uint32_t)a->picWidth || h != (uint32_t)a->picHeight)) {
        IMP_LOG_ERR(TAG, "chn %d: %s %ux%u differs from the picture %dx%d", chn,
                    crop ? "crop" : a->scaler.enable ? "scaler" : "front crop", w, h, a->picWidth, a->picHeight);
        return -1;
    }
    if (!fmt)
        return 0;
    fmt->crop_enable = (uint32_t)crop;
    fmt->crop_top = crop ? (uint32_t)a->crop.top : 0;
    fmt->crop_left = crop ? (uint32_t)a->crop.left : 0;
    fmt->crop_width = crop ? (uint32_t)a->crop.width : 0;
    fmt->crop_height = crop ? (uint32_t)a->crop.height : 0;
    fmt->fcrop_enable = a->fcrop.enable != 0;
    fmt->fcrop_top = a->fcrop.enable ? (uint32_t)a->fcrop.top : 0;
    fmt->fcrop_left = a->fcrop.enable ? (uint32_t)a->fcrop.left : 0;
    fmt->fcrop_width = a->fcrop.enable ? (uint32_t)a->fcrop.width : 0;
    fmt->fcrop_height = a->fcrop.enable ? (uint32_t)a->fcrop.height : 0;
    fmt->mirr_enable = a->mirr_enable != 0;
    return 0;
}

static int fs_attr_ok(int chn, const IMPFSChnAttr *a)
{
    uint32_t sw = 0, sh = 0;

    if (!a)
        return 0;
    if (a->pixFmt != PIX_FMT_NV12) {
        IMP_LOG_ERR(TAG, "chn %d: pixel format %d not supported (NV12 only)", chn, (int)a->pixFmt);
        return 0;
    }
    if (a->picWidth <= 0 || a->picHeight <= 0 || (a->picWidth & 1) || (a->picHeight & 1) ||
        a->picWidth > 0xffff || a->picHeight > 0xffff) {
        IMP_LOG_ERR(TAG, "chn %d: picture %dx%d invalid", chn, a->picWidth, a->picHeight);
        return 0;
    }
    if (a->nrVBs < 1 || a->nrVBs > T32_FS_MAX_BUFS) {
        IMP_LOG_ERR(TAG, "chn %d: nrVBs %d (1..%d)", chn, a->nrVBs, T32_FS_MAX_BUFS);
        return 0;
    }
    if (OpenIMP_T32_SensorSize(&sw, &sh) != 0)
        sw = sh = 0;                                    /* EnableChn checks again */
    if (fs_window(chn, a, sw, sh, NULL) < 0)
        return 0;
    if (a->mirr_enable)
        IMP_LOG_WARN(TAG, "chn %d: mirr_enable has no effect in the ISP driver (vendor too), use the I2D mirror", chn);
    return 1;
}

int IMP_FrameSource_CreateChn(int chnNum, IMPFSChnAttr *chn_attr)
{
    struct t32_fs_chn *c = fs_get(chnNum);
    char path[24];
    int fd, err, tries;

    if (!c || !fs_attr_ok(chnNum, chn_attr))
        return -1;
    snprintf(path, sizeof(path), "/dev/framechan%d", chnNum);
    for (tries = 1;; tries++) {
        pthread_mutex_lock(&fs_lock);
        if (c->created || inj_state_locked(chnNum)) {
            pthread_mutex_unlock(&fs_lock);
            IMP_LOG_ERR(TAG, "chn %d already created", chnNum);
            return -1;
        }
        fd = open(path, O_RDWR | O_CLOEXEC);
        if (fd >= 0)
            break;
        err = errno;
        pthread_mutex_unlock(&fs_lock);
        if (tries >= OPENIMP_FRAMECHAN_TRIES || !OPENIMP_FRAMECHAN_COMING(err)) {
            IMP_LOG_ERR(TAG, "open %s: %s", path, strerror(err));
            errno = err;
            return -1;
        }
        usleep(OPENIMP_FRAMECHAN_WAIT_US);
    }
    c->fd = fd;
    c->attr = *chn_attr;
    c->suspended = 0;
    c->created = 1;
    pthread_mutex_unlock(&fs_lock);
    return 0;
}

int IMP_FrameSource_DestroyChn(int chnNum)
{
    struct t32_fs_chn *c = fs_get(chnNum);
    int i;

    if (!c)
        return -1;
    pthread_mutex_lock(&fs_lock);
    if (!c->created || c->enabled) {
        pthread_mutex_unlock(&fs_lock);
        if (c->enabled)
            IMP_LOG_ERR(TAG, "chn %d still enabled", chnNum);
        return c->enabled ? -1 : 0;
    }
    for (i = 0; i < T32_FS_MAX_DEPTH; i++) {
        fs_free_dma(&c->slot[i].dma);
        c->slot[i].state = SLOT_FREE;
    }
    close(c->fd);
    c->fd = -1;
    c->created = 0;
    c->suspended = 0;
    c->depth = 0;
    c->maxdelay = c->delay = c->fifo_type = 0;
    memset(&c->attr, 0, sizeof(c->attr));
    pthread_mutex_unlock(&fs_lock);
#if !defined(PLATFORM_T33)
    fs_ldc_destroy(chnNum);             /* vendor 2.2.0 DestroyChn: OfflineDestroyJob, last user OfflineInit(0) (#978) */
#endif
    return 0;
}

int IMP_FrameSource_SetChnAttr(int chnNum, IMPFSChnAttr *chn_attr)
{
    struct t32_fs_chn *c = fs_get(chnNum);
    int rc = -1;

    if (!c || !fs_attr_ok(chnNum, chn_attr))
        return -1;
    pthread_mutex_lock(&fs_lock);
    if (c->created) {
        /* vendor T32 2.2.0 (libimp 98071ecd, IMP_FrameSource_SetChnAttr 0x13e4f4): copies the 0x68-byte attribute into the channel
         * table (0x13e5a0-0x13e5e0) and returns 0 without a state check (#938); the running channel keeps its EnableChn
         * snapshot (c->attr_run), the new attribute takes effect at the next EnableChn */
        c->attr = *chn_attr;
        rc = 0;
    }
    pthread_mutex_unlock(&fs_lock);
    if (rc)
        IMP_LOG_ERR(TAG, "SetChnAttr chn %d: %s", chnNum, "not created");
    return rc;
}

int IMP_FrameSource_GetChnAttr(int chnNum, IMPFSChnAttr *chn_attr)
{
    struct t32_fs_chn *c = fs_get(chnNum);
    int rc = -1;

    if (!chn_attr)
        return -1;
    pthread_mutex_lock(&fs_lock);
    if (inj_get_attr_locked(chnNum, chn_attr) == 0) {     /* ExternInject channel (F1) */
        rc = 0;
    } else if (c && c->created) {
        *chn_attr = c->attr;
        rc = 0;
    }
    pthread_mutex_unlock(&fs_lock);
    return rc;
}

static void fs_release_bufs_locked(struct t32_fs_chn *c)
{
    int i;

    c->i2d_on = 0;
    c->ldc_on = 0;
    fs_joint_detach_locked(c, (int)(c - fs_chn));      /* joint views are not ours to free (#784) */
    for (i = 0; i < T32_FS_MAX_BUFS; i++) {
        fs_free_dma(&c->buf[i].dma);
        fs_free_dma(&c->buf[i].i2d);
        fs_free_dma(&c->buf[i].ldc);
        c->buf[i].holds = 0;
        c->buf[i].out = 0;
    }
    c->nbufs = 0;
}

/* the picture the ISP writes for this channel, before any rotation in the
 * library: the frame of the ISP mask coordinates (src/isp/openimp_isp_mask.h).
 * The size fs_window() yields for every attribute it accepts (#2474) */
int OpenIMP_FS_IspOutputSize(int chn, uint32_t *w, uint32_t *h);
int OpenIMP_FS_IspOutputSize(int chn, uint32_t *w, uint32_t *h)
{
    const struct t32_fs_chn *c = fs_get(chn);
    const IMPFSChnAttr *a;

    if (!c)
        return -1;
    pthread_mutex_lock(&fs_lock);
    if (!c->created) {
        pthread_mutex_unlock(&fs_lock);
        return -1;
    }
    a = c->enabled ? &c->attr_run : &c->attr;
    FS_ISP_OUTPUT_SIZE(a, w, h);
    pthread_mutex_unlock(&fs_lock);
    return 0;
}

extern void OpenIMP_ISP_MaskChannelOn(int chn) __attribute__((weak));

int IMP_FrameSource_EnableChn(int chnNum)
{
    struct t32_fs_chn *c = fs_get(chnNum);
    T32IocReqBufs rq;
    T32IocFrameFormat fmt;
    int32_t on = T32_BUF_TYPE_CAPTURE;
    uint32_t sw = 0, sh = 0;
    int i;

    if (!c)
        return -1;
    /* ISP masks set before the picture size was known, or for another size (#2453) */
    if (OpenIMP_ISP_MaskChannelOn)
        OpenIMP_ISP_MaskChannelOn(chnNum);
    pthread_mutex_lock(&fs_lock);
    if (!c->created) {
        pthread_mutex_unlock(&fs_lock);
        IMP_LOG_ERR(TAG, "EnableChn chn %d: not created", chnNum);
        return -1;
    }
    if (c->enabled) {
        /* vendor libimp 2.2.0 IMP_FrameSource_EnableChn 0x144c0c-0x144c14: chn state 2 or 3 -> log (line 2729)
         * and return 0x80010040 (0x145b00); T33 2.1.0 0x13f174-0x13f17c -> 0x1400f8 same value (#960).
         * the running channel is not touched */
        pthread_mutex_unlock(&fs_lock);
        IMP_LOG_ERR(TAG, "EnableChn chn %d: already enabled", chnNum);
        return (int)0x80010040;
    }
    c->direct = chnNum == 0 && OpenIMP_T32_IvdcDirectMode() != 0;
    if (c->direct && OpenIMP_T32_IvdcDirectMode() != 1) {
        pthread_mutex_unlock(&fs_lock);
        IMP_LOG_ERR(TAG, "EnableChn chn %d: IVDC direct mode %d (several sensors) not supported",
                    chnNum, OpenIMP_T32_IvdcDirectMode());
        c->direct = 0;
        return -1;
    }
    if (OpenIMP_T32_SensorSize(&sw, &sh) != 0)
        sw = sh = 0;
    if (sw && sh &&
        ((uint32_t)c->attr.picWidth > sw || (uint32_t)c->attr.picHeight > sh)) {
        pthread_mutex_unlock(&fs_lock);
        IMP_LOG_ERR(TAG, "EnableChn chn %d: %dx%d above the sensor %ux%u (no upscaling)",
                    chnNum, c->attr.picWidth, c->attr.picHeight, sw, sh);
        return -1;
    }
    if (fs_window(chnNum, &c->attr, sw, sh, NULL) < 0) {        /* #2449: the sensor may have changed since Create */
        pthread_mutex_unlock(&fs_lock);
        return -1;
    }
    c->attr_run = c->attr;
    c->width = (uint32_t)c->attr.picWidth;
    c->height = (uint32_t)c->attr.picHeight;
    c->stride = ALIGN_UP(c->width, 16);
    c->length = c->width * c->height * 3 / 2;
    c->alloc = c->stride * ALIGN_UP(c->height, 16) * 3 / 2;
    if (c->direct && fs_ivdc_ring(c) < 0)
        goto fail;
    if (c->direct)
        c->alloc = 0;           /* no frame memory: frames come over IVDC */

    /* the driver's format, then the channel's geometry in it (as the vendor
     * library: type capture, field 4, colorspace 8, scaler as the attribute,
     * every frame passed: rate bits 0 mask 1; the rate drop is ours) */
    memset(&fmt, 0, sizeof(fmt));
    fmt.type = T32_FORMAT_NV12;
    if (FS_IOCTL(c->fd, GET_FRAME_FORMAT, &fmt) < 0)
        goto fail;
    fmt.type = T32_FORMAT_NV12;
    fmt.width = c->width;
    fmt.height = c->height;
    if (!fmt.field)
        fmt.field = 4;
    if (!fmt.colorspace)
        fmt.colorspace = 8;
    fmt.scaler_enable = c->attr.scaler.enable != 0;
    fmt.scaler_out_width = c->attr.scaler.enable ? (uint32_t)c->attr.scaler.outwidth : 0;
    fmt.scaler_out_height = c->attr.scaler.enable ? (uint32_t)c->attr.scaler.outheight : 0;
    fmt.rate_bits = 0;
    fmt.rate_mask = 1;
    if (fs_window(chnNum, &c->attr_run, sw, sh, &fmt) < 0)
        goto fail;
    if (FS_IOCTL(c->fd, SET_FRAME_FORMAT, &fmt) < 0)
        goto fail;
    memset(&rq, 0, sizeof(rq));
    /* vendor libimp 2.2.0 IMP_FrameSource_EnableChn: REQBUFS count = nrVBs + max delay when a max delay is set
     * (0x144e18 lw s0,780(chn) = max delay; 0x144eb8 bnez s0 -> 0x1452d0 addu v0,s0,nrVBs), so the delay FIFO /
     * SetChnFifoAttr frames do not starve the capture ring (#882: 3 instead of 5 buffers dropped sensor frames, the
     * H.264 P pictures grew 2x); the driver grants at most T32_FS_MAX_BUFS */
    rq.count = (uint32_t)c->attr.nrVBs + (c->maxdelay > 0 ? (uint32_t)c->maxdelay : 0u);
    if (rq.count > T32_FS_MAX_BUFS)
        rq.count = T32_FS_MAX_BUFS;
    rq.type = T32_BUF_TYPE_CAPTURE;
    rq.memory = T32_BUF_MEMORY_USERPTR;
    if (FS_IOCTL(c->fd, REQBUFS, &rq) < 0)
        goto fail;
    if (rq.count < 1 || rq.count > T32_FS_MAX_BUFS) {
        IMP_LOG_ERR(TAG, "chn %d: driver granted %u buffers", chnNum, rq.count);
        goto fail_reqbufs;
    }
    c->nbufs = (int)rq.count;
    for (i = 0; i < T32_FS_MAX_BUFS; i++) {
        c->buf[i].uv_off = c->stride * ALIGN_UP(c->height, 16);
        c->buf[i].jview = c->buf[i].jheld = 0;
        c->buf[i].cpu_clean = 0;
    }
    /* a channel in a joint (#784, vendor VBMCreateJointPool): its buffers are views into the joint frames */
    if (fs_joint_attach_locked(c, chnNum) < 0)
        goto fail_bufs;
    for (i = 0; i < c->nbufs; i++) {
        struct t32_fs_buf *b = &c->buf[i];

        if (!c->direct && !b->jview && fs_alloc_chn(chnNum, &b->dma, c->alloc) < 0)
            goto fail_bufs;
        fs_fill_frame(c, chnNum, i, &b->dma, &b->frame);
        fs_fill_qbuf(c, b, i);
        b->holds = 0;
        if (fs_qbuf(c, b) < 0)
            goto fail_bufs;
    }
#if !defined(PLATFORM_T33)
    fs_ldc_arm_locked(c, chnNum);       /* before the I2D: LDC first, I2D on its output (vendor order) */
#endif
    fs_i2d_arm_locked(c, chnNum);
    if (c->joint && (c->i2d_on || c->ldc_on || c->rot_mode)) {
        IMP_LOG_ERR(TAG, "EnableChn chn %d: a joint channel with I2D / LDC / rotation is not supported", chnNum);
        goto fail_bufs;
    }
    if (FS_IOCTL(c->fd, FRAME_STREAMON, &on) < 0)
        goto fail_bufs;
    c->enabled = 1;
    c->fps_word = 0;
    if (!c->direct && c->maxdelay > 0) {
        c->cache = calloc((size_t)c->maxdelay, sizeof(*c->cache));
        c->cache_cap = c->cache ? c->maxdelay : 0;
        c->cache_next = 0;
    }
    c->frames = c->copied = c->sink_frames = 0;
    fs_slots_sync_locked(c);
    c->run = 1;
    if (pthread_create(&c->thread, NULL, fs_thread, (void *)(intptr_t)chnNum) != 0) {
        IMP_LOG_ERR(TAG, "chn %d: frame thread: %s", chnNum, strerror(errno));
        c->run = 0;
        c->enabled = 0;
        on = T32_BUF_TYPE_CAPTURE;
        FS_IOCTL(c->fd, FRAME_STREAMOFF, &on);
        fs_slots_sync_locked(c);
        goto fail_bufs;
    }
    pthread_mutex_unlock(&fs_lock);
    DMA_RmemStreamStarted();
    return 0;

fail_bufs:
    fs_release_bufs_locked(c);
fail_reqbufs:
    memset(&rq, 0, sizeof(rq));
    rq.type = T32_BUF_TYPE_CAPTURE;
    rq.memory = T32_BUF_MEMORY_USERPTR;
    FS_IOCTL(c->fd, REQBUFS, &rq);
fail:
    fs_free_dma(&c->ivdc);
    c->direct = 0;
    pthread_mutex_unlock(&fs_lock);
    return -1;
}

int IMP_FrameSource_DisableChn(int chnNum)
{
    struct t32_fs_chn *c = fs_get(chnNum);
    T32IocReqBufs rq;
    int32_t off = T32_BUF_TYPE_CAPTURE;
    int rc;

    if (!c)
        return -1;
    pthread_mutex_lock(&fs_lock);
    if (!c->enabled) {
        pthread_mutex_unlock(&fs_lock);
        return 0;
    }
    if (c->suspended) {
        /* vendor T32 2.2.0 IMP_FrameSource_DisableChn 0xcdf8-0xce00 (framesource_tseries.c.o) and T33 2.0.2.1
         * 0x140370-0x140378: chn state (+52) != 2 -> 0x80010040; PM_Suspend left 3 there.  The frame thread is
         * already joined: no second cancel / join of a stale thread id (#2307) */
        pthread_mutex_unlock(&fs_lock);
        IMP_LOG_ERR(TAG, "DisableChn chn %d: channel suspended (PM_Resume first)", chnNum);
        return (int)0x80010040;
    }
    if (c->stopping) {
        /* another thread is in the join below: never join the same thread twice (#2347) */
        pthread_mutex_unlock(&fs_lock);
        IMP_LOG_ERR(TAG, "DisableChn chn %d: already stopping", chnNum);
        return (int)0x80010040;
    }
    c->stopping = 1;
    c->run = 0;
    /* stream-off, then REQBUFS 0 as the vendor library: the open driver
     * ends LISTEN_BUF at the stream-off, the vendor tx-isp-t32.ko only when
     * the buffers go (#301); the buffers are freed after the thread is gone */
    rc = FS_IOCTL(c->fd, FRAME_STREAMOFF, &off);
    memset(&rq, 0, sizeof(rq));
    rq.type = T32_BUF_TYPE_CAPTURE;
    rq.memory = T32_BUF_MEMORY_USERPTR;
    if (FS_IOCTL(c->fd, REQBUFS, &rq) < 0)
        rc = -1;
    pthread_cond_broadcast(&c->ready);
    pthread_mutex_unlock(&fs_lock);
    pthread_cancel(c->thread);          /* only takes effect in a blocking request */
    pthread_join(c->thread, NULL);

    pthread_mutex_lock(&fs_lock);
    fs_release_bufs_locked(c);
    fs_free_dma(&c->ivdc);
    fs_cache_free_locked(c);
    c->enabled = 0;
    c->suspended = 0;
    c->stopping = 0;
    c->direct = 0;
    fs_slots_sync_locked(c);
    IMP_LOG_INFO(TAG, "chn %d off: %u frames, %u copies, %u to sinks",
                 chnNum, c->frames, c->copied, c->sink_frames);
    pthread_mutex_unlock(&fs_lock);
    return rc < 0 ? -1 : 0;
}

int IMP_FrameSource_SetFrameDepth(int chnNum, int depth)
{
    struct t32_fs_chn *c = fs_get(chnNum);

    if (!c || depth < 0 || depth > T32_FS_MAX_DEPTH)
        return -1;
    pthread_mutex_lock(&fs_lock);
    if (!c->enabled) {
        /* as the vendor library (0x80010040 before EnableChn, QEMU fs3 run) */
        pthread_mutex_unlock(&fs_lock);
        IMP_LOG_ERR(TAG, "SetFrameDepth chn %d: channel not enabled", chnNum);
        return -1;
    }
    if (c->direct && depth > 0) {
        pthread_mutex_unlock(&fs_lock);
        IMP_LOG_ERR(TAG, "SetFrameDepth chn %d: IVDC direct channel, its frames carry no picture",
                    chnNum);
        return -1;
    }
    if (c->nocopy && depth > 0) {
        /* vendor 2.0.2.1 SetFrameDepth (0x14948c): with no copy the depth is the channel's nrVBs, whatever the
         * argument, and a set depth stays */
        if (c->depth > 0) {
            pthread_mutex_unlock(&fs_lock);
            return 0;
        }
        depth = c->attr.nrVBs < T32_FS_MAX_DEPTH ? c->attr.nrVBs : T32_FS_MAX_DEPTH;
    } else if (depth > 0 && c->depth > 0) {
        /* #961: with copies, too, a set depth stays: vendor T32 2.2.0 SetFrameDepth (Ghidra 0x14edf4) and T33
         * 2.0.2.1 (Ghidra 0x14948c): copy type 0 (+0x24c == 0) and a depth set (+0x248 != 0) -> return 0, no
         * change; only SetFrameDepth(chn, 0) frees the depth list.  A second GetFrame before ReleaseFrame then finds
         * the further copies of the depth set first (carrier A8: vendor rc 0, OpenIMP refused with 0x80012000) */
        pthread_mutex_unlock(&fs_lock);
        return 0;
    }
    c->depth = depth;
    fs_slots_sync_locked(c);
    pthread_mutex_unlock(&fs_lock);
    return 0;
}

/* SetFrameDepthCopyType (openimp_t32_fs_enc_ext.c, depth checked there) */
void OpenIMP_T32_FsSetNoCopy(int chn, int on)
{
    struct t32_fs_chn *c = fs_get(chn);

    if (!c)
        return;
    pthread_mutex_lock(&fs_lock);
    c->nocopy = on != 0;
    pthread_mutex_unlock(&fs_lock);
}

int IMP_FrameSource_GetFrameDepth(int chnNum, int *depth)
{
    struct t32_fs_chn *c = fs_get(chnNum);

    if (!c || !depth)
        return -1;
    pthread_mutex_lock(&fs_lock);
    *depth = c->depth;
    pthread_mutex_unlock(&fs_lock);
    return 0;
}

int IMP_FrameSource_GetFrame(int chnNum, IMPFrameInfo **frame)
{
    struct t32_fs_chn *c = fs_get(chnNum);
    struct timespec until;
    int rc = 0;

    if (!c || !frame)
        return -1;
    clock_gettime(CLOCK_MONOTONIC, &until);
    until.tv_sec += T32_FS_GET_WAIT_MS / 1000;
    until.tv_nsec += (long)(T32_FS_GET_WAIT_MS % 1000) * 1000000L;
    if (until.tv_nsec >= 1000000000L) {
        until.tv_sec++;
        until.tv_nsec -= 1000000000L;
    }
    pthread_mutex_lock(&fs_lock);
    if (c->enabled && c->depth <= 0) {
        /* vendor libimp (T41 1.2.5 and T33 2.0.2.1, disassembled): depth 0 returns 0 and leaves *frame alone */
        pthread_mutex_unlock(&fs_lock);
        IMP_LOG_ERR(TAG, "GetFrame chn %d: frame depth 0", chnNum);
        return 0;
    }
    if (!c->enabled) {
        pthread_mutex_unlock(&fs_lock);
        IMP_LOG_ERR(TAG, "GetFrame chn %d: not enabled", chnNum);
        return -1;
    }
    for (;;) {
        struct t32_fs_slot *best = NULL;
        int i;

        for (i = 0; i < T32_FS_MAX_DEPTH; i++) {
            struct t32_fs_slot *s = &c->slot[i];

            if (s->state == SLOT_READY && (!best || (int32_t)(s->seq - best->seq) < 0))
                best = s;
        }
        if (best) {
            best->state = SLOT_USER;
            *frame = &best->frame;
            break;
        }
        if (!c->enabled || rc == ETIMEDOUT) {
            pthread_mutex_unlock(&fs_lock);
            IMP_LOG_ERR(TAG, "GetFrame chn %d: %s", chnNum, c->enabled ? "timeout" : "disabled");
            return c->enabled ? (int)0x80012000 : -1;   /* IMP_ERR_FS_OVERTIME as the vendor */
        }
        rc = pthread_cond_timedwait(&c->ready, &fs_lock, &until);
    }
    pthread_mutex_unlock(&fs_lock);
    return 0;
}

int IMP_FrameSource_ReleaseFrame(int chnNum, IMPFrameInfo *frame)
{
    struct t32_fs_chn *c = fs_get(chnNum);
    int i, rc = -1;

    if (!c || !frame)
        return -1;
    pthread_mutex_lock(&fs_lock);
    for (i = 0; i < T32_FS_MAX_DEPTH; i++) {
        struct t32_fs_slot *s = &c->slot[i];

        if (frame == &s->frame && s->state == SLOT_USER) {
            if (s->nb)
                fs_nocopy_put_locked(c, s);     /* vendor: VBMUnlockFrameByPaddr */
            s->state = SLOT_FREE;
            rc = 0;
            break;
        }
    }
    if (rc == 0)
        fs_slots_sync_locked(c);    /* depth lowered meanwhile: drop it */
    pthread_mutex_unlock(&fs_lock);
    if (rc)
        IMP_LOG_ERR(TAG, "ReleaseFrame chn %d: %p is not a frame of GetFrame", chnNum, frame);
    return rc;
}

/* ---- sinks (bound modules) ------------------------------------------------ */
/* ---- delay FIFO, I2D attribute, pools, SnapFrame (#445) --------------------
 * Return codes and checks of vendor libimp T32 2.2.0 / T33 2.0.2.1
 * (disassembly; no vendor code copied):
 *   channels 0..11 (0x80010001 above; this build has /dev/framechan0-2,
 *   the others are never created), state "created" / "enabled";
 *   SetMaxDelay 0..100 on a created, not enabled channel (0x80010040
 *   otherwise, 0x80010002 out of range); SetDelay 0..100 and <= max delay
 *   on a created channel; Get* on a created channel;
 *   SetChnFifoAttr = SetMaxDelay(maxdepth) (its return value) plus
 *   delay = maxdepth and the type; GetChnFifoAttr {max delay, type};
 *   SetI2dAttr / GetI2dAttr store / read the five words of the channel
 *   attribute (no state check; flip with mirror, or flip/mirror with
 *   rotate: 0x80010040; NULL 0x80010010);
 *   SetPool: channel 0..32, the pool must exist (IMP_System_MemPoolRequest,
 *   else 0x80010040), once per channel (0x80010020); GetPool: the id or
 *   0x80010020; the channel's capture buffers come from that pool;
 *   GetTimedFrame: needs a max delay; the newest max-delay frames are kept;
 *   a time stamp at or before the oldest kept frame: 0x80012000; newer than
 *   the newest: 0x80010040 without block, else wait up to 5 s (0x80012000);
 *   otherwise the kept frame nearest to it, copied packed NV12 into
 *   framedata (when given), info with size w x h x 3/2;
 *   SnapFrame: framedata non-NULL (0x80010010), enabled channel, width or
 *   height equal to the channel's (vendor test), the next frame within 3 s
 *   (0x80012000), packed NV12.
 * I2D: SetI2dAttr's rotation / flip is kept, not applied.  T33: as the
 * vendor 2.0.2.1 on the T33L (QEMU: the frame stays unrotated, the I2D
 * block gets no interrupt).  T32: as the vendor 2.2.0, EnableChn arms the
 * /dev/i2d pass (see "T32 I2D" above, #445); SnapFrame takes PIX_FMT_NV12 only (0x80010002 for others, the
 * vendor's other formats are not reverse engineered); the FIFO keeps heap
 * copies instead of holding capture buffers, so bound modules are not
 * delayed by SetDelay (the vendor's FIFO_CACHE_PRIORITY / DATA_PRIORITY
 * output order is not modelled). */
#define FS_ERR_CHN      ((int)0x80010001)
#define FS_ERR_PARAM    ((int)0x80010002)
#define FS_ERR_NULL     ((int)0x80010010)
#define FS_ERR_BUSY     ((int)0x80010020)
#define FS_ERR_STATE    ((int)0x80010040)
#define FS_ERR_TIMEOUT  ((int)0x80012000)
#define FS_VENDOR_CHNS  12
#define FS_DELAY_MAX    100

/* 0 not created, 1 created, 2 enabled; channels 3..11 exist only on the vendor */
static int fs_state_locked(int chn)
{
    if (chn < 0 || chn >= T32_FS_CHANNELS || !fs_chn[chn].created)
        return 0;
    return fs_chn[chn].enabled ? 2 : 1;
}

int IMP_FrameSource_SetMaxDelay(int chnNum, int maxcnt)
{
    int rc = 0;

    if (chnNum < 0 || chnNum >= FS_VENDOR_CHNS)
        return FS_ERR_CHN;
    if ((unsigned)maxcnt > FS_DELAY_MAX)
        return FS_ERR_PARAM;
    pthread_once(&fs_once, fs_init_once);
    pthread_mutex_lock(&fs_lock);
    if (fs_state_locked(chnNum) != 1)
        rc = FS_ERR_STATE;
    else
        fs_chn[chnNum].maxdelay = maxcnt;
    pthread_mutex_unlock(&fs_lock);
    return rc;
}

int IMP_FrameSource_GetMaxDelay(int chnNum, int *maxcnt)
{
    int rc = 0;

    if (chnNum < 0 || chnNum >= FS_VENDOR_CHNS)
        return FS_ERR_CHN;
    if (!maxcnt)
        return FS_ERR_PARAM;
    pthread_once(&fs_once, fs_init_once);
    pthread_mutex_lock(&fs_lock);
    if (!fs_state_locked(chnNum))
        rc = FS_ERR_STATE;
    else
        *maxcnt = fs_chn[chnNum].maxdelay;
    pthread_mutex_unlock(&fs_lock);
    return rc;
}

int IMP_FrameSource_SetDelay(int chnNum, int cnt)
{
    int rc = 0;

    if (chnNum < 0 || chnNum >= FS_VENDOR_CHNS)
        return FS_ERR_CHN;
    if ((unsigned)cnt > FS_DELAY_MAX)
        return FS_ERR_PARAM;
    pthread_once(&fs_once, fs_init_once);
    pthread_mutex_lock(&fs_lock);
    if (!fs_state_locked(chnNum))
        rc = FS_ERR_STATE;
    else if (cnt > fs_chn[chnNum].maxdelay)
        rc = FS_ERR_PARAM;
    else
        fs_chn[chnNum].delay = cnt;
    pthread_mutex_unlock(&fs_lock);
    return rc;
}

int IMP_FrameSource_GetDelay(int chnNum, int *cnt)
{
    int rc = 0;

    if (chnNum < 0 || chnNum >= FS_VENDOR_CHNS)
        return FS_ERR_CHN;
    if (!cnt)
        return FS_ERR_PARAM;
    pthread_once(&fs_once, fs_init_once);
    pthread_mutex_lock(&fs_lock);
    if (!fs_state_locked(chnNum))
        rc = FS_ERR_STATE;
    else
        *cnt = fs_chn[chnNum].delay;
    pthread_mutex_unlock(&fs_lock);
    return rc;
}

int IMP_FrameSource_SetChnFifoAttr(int chnNum, IMPFSChnFifoAttr *attr)
{
    int rc;

    if (!attr)
        return FS_ERR_PARAM;
    if (chnNum < 0 || chnNum >= FS_VENDOR_CHNS)
        return FS_ERR_CHN;
    pthread_once(&fs_once, fs_init_once);
    pthread_mutex_lock(&fs_lock);
    rc = fs_state_locked(chnNum) == 1 ? 0 : FS_ERR_STATE;
    pthread_mutex_unlock(&fs_lock);
    if (rc)
        return rc;
    rc = IMP_FrameSource_SetMaxDelay(chnNum, attr->maxdepth);
    pthread_mutex_lock(&fs_lock);
    if (fs_state_locked(chnNum)) {      /* stored as the vendor, whatever SetMaxDelay said */
        fs_chn[chnNum].fifo_type = (int)attr->type;
        fs_chn[chnNum].delay = attr->maxdepth;
    }
    pthread_mutex_unlock(&fs_lock);
    return rc;
}

int IMP_FrameSource_GetChnFifoAttr(int chnNum, IMPFSChnFifoAttr *attr)
{
    int rc = 0;

    if (!attr)
        return FS_ERR_PARAM;
    if (chnNum < 0 || chnNum >= FS_VENDOR_CHNS)
        return FS_ERR_CHN;
    pthread_once(&fs_once, fs_init_once);
    pthread_mutex_lock(&fs_lock);
    if (!fs_state_locked(chnNum)) {
        rc = FS_ERR_STATE;
    } else {
        attr->maxdepth = fs_chn[chnNum].maxdelay;
        attr->type = (IMPFSChnFifoType)fs_chn[chnNum].fifo_type;
    }
    pthread_mutex_unlock(&fs_lock);
    return rc;
}

int IMP_FrameSource_SetI2dAttr(int chnNum, IMPFSI2DAttr *attr)
{
    if (!attr)
        return FS_ERR_NULL;
    if (chnNum < 0 || chnNum >= FS_VENDOR_CHNS)
        return FS_ERR_CHN;
    if ((attr->flip_enable & attr->mirr_enable) ||
        ((attr->flip_enable | attr->mirr_enable) & attr->rotate_enable))
        return FS_ERR_STATE;
    if (chnNum >= T32_FS_CHANNELS)
        return 0;               /* vendor stores it into its channel table */
    pthread_once(&fs_once, fs_init_once);
    pthread_mutex_lock(&fs_lock);
    fs_chn[chnNum].attr.i2dattr = *attr;
    pthread_mutex_unlock(&fs_lock);
#if defined(PLATFORM_T33)
    if (attr->i2d_enable)
        IMP_LOG_WARN(TAG, "chn %d: I2D rotate/flip kept, not applied (as the T33 vendor library)", chnNum);
#endif
    return 0;
}

int IMP_FrameSource_GetI2dAttr(int chnNum, IMPFSI2DAttr *attr)
{
    if (!attr)
        return FS_ERR_NULL;
    if (chnNum < 0 || chnNum >= FS_VENDOR_CHNS)
        return FS_ERR_CHN;
    if (chnNum >= T32_FS_CHANNELS) {
        memset(attr, 0, sizeof(*attr));
        return 0;
    }
    pthread_once(&fs_once, fs_init_once);
    pthread_mutex_lock(&fs_lock);
    *attr = fs_chn[chnNum].attr.i2dattr;
    pthread_mutex_unlock(&fs_lock);
    return 0;
}

#if !defined(PLATFORM_T33)
/* ---- T32 LDC channel attribute (vendor 2.2.0, #99) --------------------------------------------------------------------------------
 * IMP_FrameSource_Set/GetChnAttr_Expand (@ 0x0014dd38 / 0x0014dffc): 140 bytes {enable, priority, block size, lut_name[128]} in the
 * vendor's per-channel table (channel + 0x450): NULL 0x80010010, channel >= 12 0x80010001, no frame source 0x80010008 (not reachable
 * here), else copy and 0.  IMP_FrameSource_UpdateChnLut (@ 0x0014e2c0): channel >= 12 0x80010001, no frame source 0x80010008, else
 * IMP_ISP_LDC_OfflineUpdateLutToJob({the channel's job handle, 1, lut_name}) (result ignored) and the name goes to the stored attribute.
 * The vendor EnableChn turns an enabled attribute into an offline LDC job, the frame thread submits every frame to it: see "T32
 * offline LDC of a channel" above (#978). */
_Static_assert(T32_FS_LDC_CHNS == FS_VENDOR_CHNS, "LDC attribute table: one entry a vendor channel");

/* #978 (beyond vendor, user OK 2026-11-30): the vendor stores any attribute and its EnableChn hands any parameter block to the LDC
 * engine; a block the engine can never finish (the row rule of openimp_t32_ldc_par.h) loses every frame of the channel after a
 * 1000-jiffy timeout each.  Here an enabled attribute's file and an UpdateChnLut file are checked first and refused with the
 * vendor frame-source invalid-parameter code 0x80010002 (vendor 2.2.0 e.g. IMP_FrameSource_SetMaxDelay @ 0x00140e2c); the stored attribute / job block stay as they were. */
extern int32_t OpenIMP_T32_LdcParFileCheck(const char *name);
static int fs_ldc_file_refused(int chnNum, const char lut_name[128])
{
    char name[129];

    memcpy(name, lut_name, 128);
    name[128] = '\0';
    (void)chnNum;                       /* the one log line (file + reason) comes from the check */
    return OpenIMP_T32_LdcParFileCheck(name) != 0;
}

int IMP_FrameSource_SetChnAttr_Expand(int chnNum, struct t32_fs_ldc_attr *attr)
{
    if (!attr)
        return FS_ERR_NULL;
    if (chnNum < 0 || chnNum >= FS_VENDOR_CHNS)
        return FS_ERR_CHN;
    if (attr->enable == 1 && fs_ldc_file_refused(chnNum, attr->lut_name))
        return FS_ERR_PARAM;
    pthread_once(&fs_once, fs_init_once);
    pthread_mutex_lock(&fs_lock);
    fs_ldc_attr[chnNum] = *attr;
    pthread_mutex_unlock(&fs_lock);
    return 0;
}

int IMP_FrameSource_GetChnAttr_Expand(int chnNum, struct t32_fs_ldc_attr *attr)
{
    if (!attr)
        return FS_ERR_NULL;
    if (chnNum < 0 || chnNum >= FS_VENDOR_CHNS)
        return FS_ERR_CHN;
    pthread_once(&fs_once, fs_init_once);
    pthread_mutex_lock(&fs_lock);
    *attr = fs_ldc_attr[chnNum];
    pthread_mutex_unlock(&fs_lock);
    return 0;
}

extern int32_t IMP_ISP_LDC_OfflineUpdateLutToJob(void *attr);
int IMP_FrameSource_UpdateChnLut(int chnNum, char lut_name[128])
{
    uint32_t upd[34];

    if (chnNum < 0 || chnNum >= FS_VENDOR_CHNS)
        return FS_ERR_CHN;
    if (!lut_name)
        return FS_ERR_NULL;
    if (fs_ldc_file_refused(chnNum, lut_name))
        return FS_ERR_PARAM;
    memset(upd, 0, sizeof(upd));
    pthread_once(&fs_once, fs_init_once);
    pthread_mutex_lock(&fs_lock);
    upd[0] = fs_ldc_job[chnNum];        /* the channel's job handle (chn+0x44c, EnableChn, #978); 0 before */
    upd[1] = 1;
    memcpy(&upd[2], lut_name, 128);
    pthread_mutex_unlock(&fs_lock);
    (void)IMP_ISP_LDC_OfflineUpdateLutToJob(upd);
    pthread_mutex_lock(&fs_lock);
    memcpy(fs_ldc_attr[chnNum].lut_name, lut_name, 128);
    pthread_mutex_unlock(&fs_lock);
    return 0;
}
#endif

int IMP_FrameSource_SetPool(int chnNum, int poolID)
{
    uint8_t info[256];
    int rc = 0;

    if ((unsigned)chnNum >= T32_FS_POOL_CHNS)
        return FS_ERR_CHN;
    if (IMP_MemPool_GetById(poolID, info) != 0)
        return FS_ERR_STATE;
    pthread_once(&fs_once, fs_init_once);
    pthread_mutex_lock(&fs_lock);
    if (!fs_pool_init) {
        memset(fs_pool, 0xff, sizeof(fs_pool));
        fs_pool_init = 1;
    }
    if (fs_pool[chnNum] >= 0)
        rc = FS_ERR_BUSY;
    else
        fs_pool[chnNum] = poolID;
    pthread_mutex_unlock(&fs_lock);
    return rc;
}

/* stock: the whole table goes (IMP_System_MemPoolFree calls it, #2720) */
int IMP_FrameSource_ClearPoolId(void)
{
    pthread_once(&fs_once, fs_init_once);
    pthread_mutex_lock(&fs_lock);
    fs_pool_init = 0;
    pthread_mutex_unlock(&fs_lock);
    return 0;
}

/* vendor: the bound pool id, 0x80010020 while none is bound */
int IMP_FrameSource_GetPool(int chnNum)
{
    int rc;

    if ((unsigned)chnNum >= T32_FS_POOL_CHNS)
        return FS_ERR_CHN;
    pthread_once(&fs_once, fs_init_once);
    pthread_mutex_lock(&fs_lock);
    rc = fs_pool_init && fs_pool[chnNum] >= 0 ? fs_pool[chnNum] : FS_ERR_BUSY;
    pthread_mutex_unlock(&fs_lock);
    return rc;
}

/* deadline on the channel condition's clock (CLOCK_MONOTONIC) */
static void fs_deadline(struct timespec *t, int sec)
{
    clock_gettime(CLOCK_MONOTONIC, t);
    t->tv_sec += sec;
}

int IMP_FrameSource_GetTimedFrame(int chnNum, IMPFrameTimestamp *framets, int block, void *framedata,
                                  IMPFrameInfo *frame)
{
    const IMPFrameTimestamp *ts = framets;  /* only ts is used */
    IMPFrameInfo *out = frame;
    struct t32_fs_chn *c;
    struct timespec until;
    int rc;

    if (chnNum < 0 || chnNum >= FS_VENDOR_CHNS)
        return FS_ERR_CHN;
    if (!ts)
        return FS_ERR_PARAM;
    if (chnNum >= T32_FS_CHANNELS)
        return FS_ERR_TIMEOUT;  /* vendor: no max delay on a channel never created */
    pthread_once(&fs_once, fs_init_once);
    c = &fs_chn[chnNum];
    fs_deadline(&until, 5);
    pthread_mutex_lock(&fs_lock);
    for (;;) {
        const struct t32_fs_cached *best = NULL, *oldest = NULL, *newest = NULL;
        uint64_t bd = 0;
        int i;

        if (!c->maxdelay || !c->cache) {
            pthread_mutex_unlock(&fs_lock);
            return FS_ERR_TIMEOUT;
        }
        for (i = 0; i < c->cache_cap; i++) {
            const struct t32_fs_cached *e = &c->cache[i];
            uint64_t t, d;

            if (!e->valid)
                continue;
            t = (uint64_t)e->info.timeStamp;
            if (!oldest || t < (uint64_t)oldest->info.timeStamp)
                oldest = e;
            if (!newest || t > (uint64_t)newest->info.timeStamp)
                newest = e;
            d = t > ts->ts ? t - ts->ts : ts->ts - t;
            if (!best || d < bd || (d == bd && t > (uint64_t)best->info.timeStamp)) {
                best = e;
                bd = d;
            }
        }
        if (oldest && (uint64_t)oldest->info.timeStamp >= ts->ts) {
            /* vendor: a time at or before the oldest kept frame is an error */
            pthread_mutex_unlock(&fs_lock);
            return FS_ERR_TIMEOUT;
        }
        if (newest && (uint64_t)newest->info.timeStamp >= ts->ts) {
            if (framedata)
                memcpy(framedata, best->data, best->info.size);
            if (out) {
                *out = best->info;
                if (framedata)
                    out->virAddr = (uint32_t)(uintptr_t)framedata;
            }
            pthread_mutex_unlock(&fs_lock);
            return 0;
        }
        if (!block) {
            pthread_mutex_unlock(&fs_lock);
            return FS_ERR_STATE;
        }
        rc = pthread_cond_timedwait(&c->ready, &fs_lock, &until);
        if (rc == ETIMEDOUT) {
            pthread_mutex_unlock(&fs_lock);
            return FS_ERR_TIMEOUT;
        }
    }
}

static pthread_mutex_t fs_snap_lock = PTHREAD_MUTEX_INITIALIZER;

int IMP_FrameSource_SnapFrame(int chnNum, IMPPixelFormat fmt, int width, int height,
                              void *framedata, IMPFrameInfo *frame)
{
    struct t32_fs_chn *c;
    struct timespec until;
    int rc = 0;

    if (chnNum < 0 || chnNum >= FS_VENDOR_CHNS)
        return FS_ERR_CHN;
    if (!framedata)
        return FS_ERR_NULL;
    if (chnNum >= T32_FS_CHANNELS)
        return FS_ERR_STATE;
    pthread_once(&fs_once, fs_init_once);
    c = &fs_chn[chnNum];
    pthread_mutex_lock(&fs_lock);
    /* The copy is always the whole picture (c->pw x c->ph, for the output channel of a joint the joint
     * picture).  Vendor (T32 2.2.0 0x1438b4): one side equal to the channel's is enough, and a buffer that is
     * too small is overrun; here such a call is refused, and the joint size is accepted. */
    if (fs_state_locked(chnNum) != 2 || c->direct || width <= 0 || height <= 0 ||
        ((uint32_t)width != c->width && (uint32_t)height != c->height &&
         ((uint32_t)width != c->pw || (uint32_t)height != c->ph)) ||
        (uint64_t)(uint32_t)width * (uint32_t)height < (uint64_t)c->pw * c->ph) {
        IMP_LOG_ERR(TAG, "SnapFrame chn %d %dx%d: %s (picture %ux%u)", chnNum, width, height,
                    fs_state_locked(chnNum) != 2 ? "not enabled" :
                    c->direct ? "IVDC direct channel" : "size differs from the channel", c->pw, c->ph);
        pthread_mutex_unlock(&fs_lock);
        return FS_ERR_STATE;
    }
    pthread_mutex_unlock(&fs_lock);
    if (fmt != PIX_FMT_NV12) {
        IMP_LOG_ERR(TAG, "SnapFrame chn %d: format %d not supported (NV12 only)", chnNum, (int)fmt);
        return FS_ERR_PARAM;
    }
    pthread_mutex_lock(&fs_snap_lock);
    fs_deadline(&until, 3);
    pthread_mutex_lock(&fs_lock);
    c->snap_buf = framedata;
    c->snap_info = frame;
    c->snap = 1;
    while (c->snap != 3 && c->enabled) {
        if (pthread_cond_timedwait(&c->ready, &fs_lock, &until) == ETIMEDOUT && c->snap != 2) {
            rc = FS_ERR_TIMEOUT;
            break;
        }
    }
    if (c->snap != 3 && !rc)
        rc = FS_ERR_TIMEOUT;
    c->snap = 0;
    c->snap_buf = NULL;
    c->snap_info = NULL;
    pthread_mutex_unlock(&fs_lock);
    pthread_mutex_unlock(&fs_snap_lock);
    return rc;
}

int OpenIMP_FrameSource_RegisterSink(int devID, int grpID, OpenIMP_T32_FrameSink sink, void *ctx)
{
    int i, freei = -1, rc = -1;

    pthread_once(&fs_once, fs_init_once);
    pthread_mutex_lock(&fs_lock);
    for (i = 0; i < T32_FS_MAX_SINKS; i++) {
        if (fs_sink[i].used && fs_sink[i].dev == devID && fs_sink[i].grp == grpID) {
            if (sink) {
                fs_sink[i].fn = sink;
                fs_sink[i].ctx = ctx;
            } else {
                memset(&fs_sink[i], 0, sizeof(fs_sink[i]));
            }
            rc = 0;
            break;
        }
        if (!fs_sink[i].used && freei < 0)
            freei = i;
    }
    if (rc && sink && freei >= 0) {
        fs_sink[freei].used = 1;
        fs_sink[freei].dev = devID;
        fs_sink[freei].grp = grpID;
        fs_sink[freei].fn = sink;
        fs_sink[freei].ctx = ctx;
        rc = 0;
    } else if (rc && !sink) {
        rc = 0;                 /* nothing to remove */
    }
    pthread_mutex_unlock(&fs_lock);
    return rc;
}

static int inj_release_locked(int chn, IMPFrameInfo *frame);

int OpenIMP_FrameSource_ReleaseSinkFrame(int fs_chn_num, IMPFrameInfo *frame)
{
    struct t32_fs_chn *c;
    int rc = -1;

    if (!frame)
        return -1;
    pthread_once(&fs_once, fs_init_once);
    pthread_mutex_lock(&fs_lock);
    if (inj_release_locked(fs_chn_num, frame)) {        /* ExternInject channel (F1) */
        pthread_mutex_unlock(&fs_lock);
        return 0;
    }
    pthread_mutex_unlock(&fs_lock);
    c = fs_get(fs_chn_num);
    if (!c)
        return -1;
    pthread_mutex_lock(&fs_lock);
    if (c->enabled && frame->index >= 0 && frame->index < c->nbufs &&
        frame == &c->buf[frame->index].frame) {
        struct t32_fs_buf *b = &c->buf[frame->index];

        if (b->holds > 0 && --b->holds == 0 && b->out && FS_FLOWS(c) && !c->direct)
            fs_qbuf(c, b);
        rc = 0;
    }
    pthread_mutex_unlock(&fs_lock);
    return rc;
}

/* the buffer of a captured frame that a sink keeps, or NULL; under fs_lock */
static struct t32_fs_buf *sink_buf_locked(int chn, const IMPFrameInfo *frame)
{
    struct t32_fs_chn *c = fs_get(chn);

    if (!c || !frame || !c->enabled || frame->index < 0 || frame->index >= c->nbufs ||
        frame != &c->buf[frame->index].frame || c->buf[frame->index].holds <= 0)
        return NULL;
    return &c->buf[frame->index];
}

/* #2746: the ISP keeps two buffers besides the held ones, a smaller pool gives none away (T10 / T20 capture stopped) */
#define FS_DRIVER_MIN 2

int OpenIMP_FrameSource_HoldSinkFrame(int fs_chn, IMPFrameInfo *frame)
{
    struct t32_fs_buf *b;
    int i, others = 0;

    pthread_once(&fs_once, fs_init_once);
    pthread_mutex_lock(&fs_lock);
    b = sink_buf_locked(fs_chn, frame);
    if (b) {
        struct t32_fs_chn *c = fs_get(fs_chn);

        for (i = 0; i < c->nbufs; i++) {
            const struct t32_fs_buf *o = &c->buf[i];

            others += o != b && o->holds > 0 && o->kept_ts == o->frame.timeStamp + 1;
        }
        if (others >= c->nbufs - FS_DRIVER_MIN)
            b = NULL;
    }
    if (b) {
        b->holds++;
        b->kept_ts = frame->timeStamp + 1;
    }
    pthread_mutex_unlock(&fs_lock);
    return b ? 0 : -1;
}

void OpenIMP_FrameSource_UnholdSinkFrame(int fs_chn, IMPFrameInfo *frame, int64_t ts)
{
    int same;

    pthread_mutex_lock(&fs_lock);
    same = sink_buf_locked(fs_chn, frame) != NULL && frame->timeStamp == ts;
    pthread_mutex_unlock(&fs_lock);
    if (same)
        (void)OpenIMP_FrameSource_ReleaseSinkFrame(fs_chn, frame);
}

/* the source rate of a channel for the encoder's frame-rate drop (#921): the sensor rate of its last DQBUF, before
 * the first frame (or without one, ExternInject) the channel's outFrmRate.  0 or -1 */
int OpenIMP_FrameSource_SrcRate(int fs_chn_num, uint32_t *num, uint32_t *den)
{
    struct t32_fs_chn *c = fs_get(fs_chn_num);
    int rc = -1;

    if (!c || !num || !den)
        return -1;
    pthread_mutex_lock(&fs_lock);
    if (c->fps_word >> 16 && c->fps_word & 0xffffu) {
        *num = c->fps_word >> 16;
        *den = c->fps_word & 0xffffu;
        rc = 0;
    } else if (FS_LIVE(c)->outFrmRateNum > 0 && FS_LIVE(c)->outFrmRateDen > 0) {
        *num = (uint32_t)FS_LIVE(c)->outFrmRateNum;
        *den = (uint32_t)FS_LIVE(c)->outFrmRateDen;
        rc = 0;
    }
    pthread_mutex_unlock(&fs_lock);
    return rc;
}

/* ---- System bind ---------------------------------------------------------- */
static int same_cell(const IMPCell *a, const IMPCell *b)
{
    return a->deviceID == b->deviceID && a->groupID == b->groupID;
}

int OpenIMP_T32_FsSourceOf(int devID, int grpID)
{
    IMPCell at;
    int i, hops, found;

    at.deviceID = devID;
    at.groupID = grpID;
    at.outputID = 0;
    pthread_mutex_lock(&fs_lock);
    for (hops = 0; hops <= T32_FS_MAX_BINDS; hops++) {
        if (at.deviceID == DEV_ID_FS) {
            pthread_mutex_unlock(&fs_lock);
            return at.groupID;
        }
        for (i = 0, found = 0; i < T32_FS_MAX_BINDS && !found; i++)
            if (fs_bind[i].used && fs_bind[i].dst.deviceID == at.deviceID &&
                fs_bind[i].dst.groupID == at.groupID) {
                at = fs_bind[i].src;
                found = 1;
            }
        if (!found)
            break;
    }
    pthread_mutex_unlock(&fs_lock);
    return -1;
}

/* fs_lock held: a created FrameSource channel or a group with a sink */
static int bind_module_exists(const IMPCell *c)
{
    int i;

    if (c->deviceID == DEV_ID_FS)
        return c->groupID >= 0 &&
               ((c->groupID < T32_FS_CHANNELS && fs_chn[c->groupID].created) ||
                inj_state_locked(c->groupID));
    for (i = 0; i < T32_FS_MAX_SINKS; i++)
        if (fs_sink[i].used && fs_sink[i].dev == (int)c->deviceID && fs_sink[i].grp == (int)c->groupID)
            return 1;
    return 0;
}

/* outputs of a module, all with the same frame: vendor CreateChn / CreateGroup store the count at group +12
 * (T32 2.2.0 objects: framesource_tseries.c.o 0x71f8 and osd.c.o 0x3cdc 3, ivs.c.o 0xd08 and imp_encoder.c.o 0xa5d0 1;
 * T33 2.0.2.1: 0x71d8 3, 0xd08 and 0xcafc 1) */
static int bind_outputs(const IMPCell *c)
{
    return c->deviceID == DEV_ID_FS || c->deviceID == DEV_ID_OSD ? 3 : 1;
}

/* vendor system_bind (T32 2.2.0 sys_core.c.o 0x774): -1 without the source (0x7a0) or destination module (0x7b0) and
 * for an output the source does not have (0x854); every module may be a source, its thread hands the frame on
 * (module.c.o notify_observers 0x184) (#2328) */
int IMP_System_Bind(IMPCell *srcCell, IMPCell *dstCell)
{
    int i, freei = -1, sink = 0;

    if (!srcCell || !dstCell)
        return -1;
    if (srcCell->outputID < 0 || srcCell->outputID >= bind_outputs(srcCell) || same_cell(srcCell, dstCell)) {
        IMP_LOG_ERR(TAG, "Bind: source %d-%d has no output %d for %d-%d", srcCell->deviceID, srcCell->groupID,
                    srcCell->outputID, dstCell->deviceID, dstCell->groupID);
        return -1;
    }
    pthread_once(&fs_once, fs_init_once);
    pthread_mutex_lock(&fs_lock);
    if (!bind_module_exists(srcCell)) {
        pthread_mutex_unlock(&fs_lock);
        IMP_LOG_ERR(TAG, "Bind: source %d-%d is not created", srcCell->deviceID, srcCell->groupID);
        return -1;
    }
    for (i = 0; i < T32_FS_MAX_SINKS; i++)
        if (fs_sink[i].used && fs_sink[i].dev == (int)dstCell->deviceID &&
            fs_sink[i].grp == (int)dstCell->groupID)
            sink = 1;
    for (i = 0; i < T32_FS_MAX_BINDS; i++) {
        if (fs_bind[i].used && fs_bind[i].dst.deviceID == dstCell->deviceID &&
            fs_bind[i].dst.groupID == dstCell->groupID) {
            pthread_mutex_unlock(&fs_lock);
            IMP_LOG_ERR(TAG, "Bind: %d-%d already bound", dstCell->deviceID, dstCell->groupID);
            return -1;
        }
        if (!fs_bind[i].used && freei < 0)
            freei = i;
    }
    if (!sink || freei < 0) {
        pthread_mutex_unlock(&fs_lock);
        IMP_LOG_ERR(TAG, "Bind: %s %d-%d", sink ? "too many bindings for" : "no receiving group",
                    dstCell->deviceID, dstCell->groupID);
        return -1;
    }
    fs_bind[freei].used = 1;
    fs_bind[freei].src = *srcCell;
    fs_bind[freei].dst = *dstCell;
    pthread_mutex_unlock(&fs_lock);
    return 0;
}

int IMP_System_UnBind(IMPCell *srcCell, IMPCell *dstCell)
{
    int i, rc = -1;

    if (!srcCell || !dstCell)
        return -1;
    pthread_once(&fs_once, fs_init_once);
    pthread_mutex_lock(&fs_lock);
    for (i = 0; i < T32_FS_MAX_BINDS; i++)
        if (fs_bind[i].used && same_cell(&fs_bind[i].src, srcCell) &&
            same_cell(&fs_bind[i].dst, dstCell)) {
            memset(&fs_bind[i], 0, sizeof(fs_bind[i]));
            rc = 0;
        }
    /* not bound: 0 as long as both modules exist (vendor 2.2.0 system_unbind, #2345) */
    if (rc && bind_module_exists(srcCell) && bind_module_exists(dstCell))
        rc = 0;
    pthread_mutex_unlock(&fs_lock);
    if (rc)
        IMP_LOG_ERR(TAG, "UnBind: %d-%d -> %d-%d: no such module", srcCell->deviceID,
                    srcCell->groupID, dstCell->deviceID, dstCell->groupID);
    return rc;
}

/* Vendor 2.x sys_interface.c: the cell bound to dstCell (any output of the
 * source); 0, or -1 when nothing is bound to it.  The IVS framework follows
 * this to the FrameSource channel that feeds a group. */
int IMP_System_GetBindbyDest(IMPCell *dstCell, IMPCell *srcCell)
{
    int i, rc = -1;

    if (!dstCell || !srcCell)
        return -1;
    pthread_once(&fs_once, fs_init_once);
    pthread_mutex_lock(&fs_lock);
    for (i = 0; i < T32_FS_MAX_BINDS; i++)
        if (fs_bind[i].used && fs_bind[i].dst.deviceID == dstCell->deviceID &&
            fs_bind[i].dst.groupID == dstCell->groupID) {
            *srcCell = fs_bind[i].src;
            rc = 0;
            break;
        }
    pthread_mutex_unlock(&fs_lock);
    return rc;
}

/* Y stride of a frame this FrameSource handed out (capture buffer or a
 * GetFrame copy), found by its physical address; 0 when unknown.  Used by
 * the IVS framework (src/t31/openimp_t31_ivs.c) for widths that are not a
 * multiple of 16. */
uint32_t OpenIMP_FS_FramePitch(uint32_t physical)
{
    uint32_t pitch = 0;
    int chn, i;

    if (!physical)
        return 0;
    pthread_mutex_lock(&fs_lock);
    for (chn = 0; chn < T32_FS_CHANNELS && !pitch; chn++) {
        struct t32_fs_chn *c = &fs_chn[chn];

        if (!c->enabled)
            continue;
        for (i = 0; i < c->nbufs && !pitch; i++)
            if (c->buf[i].dma.phys_addr == physical)
                pitch = c->stride;
        for (i = 0; i < T32_FS_MAX_DEPTH && !pitch; i++)
            if (c->slot[i].dma.phys_addr == physical)
                pitch = c->stride;
    }
    pthread_mutex_unlock(&fs_lock);
    return pitch;
}

extern int32_t IMP_ISP_OneShotTick(void);
#include "t32/openimp_t32_fs_f1.inc"
