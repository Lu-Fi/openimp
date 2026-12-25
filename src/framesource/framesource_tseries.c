/*
 * T85: imp/framesource/framesource_tseries.c
 *
 * Ported from libimp.so decompilation (HLIL addresses in range 0x997f0..0xa14xx).
 * Replaces src/imp_framesource.c.
 *
 * Control flow is reproduced from the Binary Ninja decompilation; unknown
 * struct layouts are addressed via raw byte-offset reads like
 * *(int32_t *)((char *)p + 0xNN). The FrameSource channel context is a
 * 0x2e8-byte struct; the framesource global points at channel[0] minus a
 * 0x40-byte control header (alloc_device("Framesource", 0xea0) returns
 * a Module* and gFramesource = module + 0x40).
 *
 * Functions whose logic is too intertwined with internal-state structures
 * (frame_pooling_thread's channel.state interaction with VBM/fifo, and
 * on_framesource_group_data_update's 500+-line transform pipeline) are
 * marked BLOCKED and fall back to a minimal functional path that preserves
 * the existing openimp framechannel semantics so binding/capture/encode
 * keeps working. See BLOCKED: notes inline.
 */

#include <errno.h>
#include <fcntl.h>
#include <pthread.h>
#include <sched.h>
#include <semaphore.h>
#include <signal.h>
#include <limits.h>
#include <poll.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/mman.h>
#include <sys/prctl.h>
#include <sys/stat.h>
#include <sys/syscall.h>
#include <sys/time.h>
#include <sys/types.h>
#include <time.h>
#include <unistd.h>
#include <stdarg.h>

#include "trace_control.h"

#include "imp/imp_common.h"
#include "imp/imp_encoder.h"
#include "imp/imp_framesource.h"
#include "imp/imp_system.h"
#include "core/module.h"
#include "core/globals.h"
#include "core/imp_alloc.h"
#include "kernel_interface.h"
#include "vbm_dq_step.h"
#include "framesource/nv12_compact.h"
#include "isp/openimp_isp_mask_size.h"
#if defined(PLATFORM_T31)
#include "isp/openimp_isp_mask_t31.h"
#endif
#include "imp_log_int.h"
#include "video_drop.h"
#include "vbm_delay.h"
#if defined(PLATFORM_T23)
#include "t23/openimp_t23_persist.h"
#include "t23/openimp_t23_ivdc.h"
#endif

/* ---------------------------------------------------------------------
 * Compatibility forward declarations (functions ported in other tasks).
 * ------------------------------------------------------------------- */

#include "imp_log_fun.h"

extern void *alloc_device(const char *name, size_t size); /* T72/device.c */
extern void free_device(void *dev);                        /* T72/device.c */
extern int32_t is_has_simd128(void);                       /* T73/sys_core.c */
extern int32_t get_cpu_id(void);                           /* T73/sys_core.c */

/* VBM API declared in kernel_interface.h; these are the additions
 * that aren't in the header. */
extern void   *VBMGetFrameInstance(int arg1, int arg2);
extern int32_t VBMDumpPoolInfo(void);

/* Video helpers from T75 */
extern void   *video_vbm_malloc(int32_t size, int32_t align);

/* Module/system helpers */
extern int32_t notify_observers(Module *module, void *frame);
#if defined(PLATFORM_T21)   /* T10/T20 (#896) and T21 (#1147): their builds define PLATFORM_T21 */
extern int OpenIMP_FS_PushEncode(int source_channel) __attribute__((weak));
#endif
extern int     add_observer_to_module(void *module, Observer *observer);
extern int     remove_observer_from_module(void *src_module, void *dst_module);
extern Subject *create_group(int32_t arg1, int32_t arg2, char *arg3, void *arg4);
extern int32_t destroy_group(Subject *subject, int32_t dev_id);
/* ISP hook, only used by the existing capture fallback path. */
extern int ISP_EnsureLinkStreamOn(int sensor_idx);

/* Kernel interface (V4L2 helpers ported to kernel_interface.c). */
/* kernel_interface.h already declares fs_* wrappers; we re-include it above. */

extern char _gp;

static void *fs_retaddr(void)
{
    return __builtin_return_address(0);
}

static void fs_thread_trace(const char *fmt, ...)
{
    int trace_kmsg = openimp_debug_trace_enabled();
#if defined(PLATFORM_T23)
    int trace_persist = openimp_t23_persist_enabled();
#else
    int trace_persist = 0;
#endif
    if (!trace_kmsg && !trace_persist)
        return;

    char buf[256];
    va_list ap;
    va_start(ap, fmt);
    int n = vsnprintf(buf, sizeof(buf), fmt, ap);
    va_end(ap);
    if (n > 0) {
        if (trace_kmsg) {
            int fd = open("/dev/kmsg", O_WRONLY | O_CLOEXEC);
            if (fd >= 0) {
                write(fd, buf, (size_t)n);
                close(fd);
            }
        }
#if defined(PLATFORM_T23)
        if (trace_persist)
            openimp_t23_persist_write(buf, (size_t)n);
#endif
    }
}

static void fs_user_trace(const char *fmt, ...)
{
    char buf[256];
    va_list ap;

    if (!openimp_debug_trace_enabled()
#if defined(PLATFORM_T23)
        && !openimp_t23_persist_enabled()
#endif
    )
        return;
    va_start(ap, fmt);
    vsnprintf(buf, sizeof(buf), fmt, ap);
    va_end(ap);

    if (openimp_debug_trace_enabled())
        imp_log_fun(4, IMP_Log_Get_Option(), 2, "Framesource",
            "/home/user/git/proj/sdk-lv3/src/imp/framesource/framesource_tseries.c",
            0x3f0, "frame_pooling_thread", "%s\n", buf);
}

/* Bind callbacks are defined later in the file but are needed during
 * CreateChn so the module can be bindable before EnableChn runs. */
int IMP_FrameSource_CreateChn(int chnNum, IMPFSChnAttr *chn_attr);
int IMP_FrameSource_EnableChn(int chnNum);
void DMA_RmemStreamStarted(void);   /* dma_alloc.h */
int32_t on_framesource_group_data_update(int32_t *arg1);
static void *frame_pooling_thread(void *arg);
#if defined(PLATFORM_T20) || defined(PLATFORM_T21) || defined(PLATFORM_T23) || \
    defined(PLATFORM_T30) || defined(PLATFORM_T31)
/* #922/#932: frame-depth list of the vendor libimp (T10/T20 3.12.0, T21
 * 1.0.33, T30 1.0.5, T23 1.3.0, T31 1.1.6), below */
#define FS_DEPTH_COPY 1
static void fs_depth_copy(int chn, const void *frame);
static void fs_depth_set(int chn, int depth);
static int fs_depth_active(int chn);
#endif
static int framesource_bind(void *src_module, void *dst_module, void *output_ptr);
static int framesource_unbind(void *src_module, void *dst_module, void *output_ptr);
static void fs_bind_trace(const char *fmt, ...);
static inline int32_t fs_chan_get_state(int chn);
int32_t release_Frame(int32_t *arg1, void *arg2);
int32_t get_frame(int32_t *arg1, void *arg2);
static void *g_fs_vbm_ops[2] = {
    (void *)get_frame,
    (void *)release_Frame,
};

#define fs_trace fs_bind_trace

/* Debug hook registration (T81-ish); declare here so we only take their
 * addresses in FrameSourceInit. If the dsys_func_* symbols are not linked
 * in this build, the registrations collapse to a no-op weak stub below. */
int dsys_func_share_mem_register(int a, int b, const char *name,
                                 int (*fn)(void *)) __attribute__((weak));
int dsys_func_user_mem_register(int a, int b, const char *name,
                                int (*fn)(void *, void *), void *ctx)
                                __attribute__((weak));

/* sw_resize / simd globals referenced by FrameSourceInit. Weak so a later
 * port can override. */
int sw_resize_use_simd __attribute__((weak)) = 0;
void (*sw_resize)(void) __attribute__((weak)) = NULL;
__attribute__((weak)) void c_resize_c(void) { }
__attribute__((weak)) void c_resize_simd(void) { }

/* Optional misc dump callbacks; weak stubs so missing impl doesn't break. */
int dbg_misc_save_pic(void *a, void *b) __attribute__((weak));
int dbg_misc_system_info(void *a) __attribute__((weak));
int dbg_misc_save_pic(void *a, void *b) { (void)a; (void)b; return 0; }
int dbg_misc_system_info(void *a) { (void)a; return 0; }

/* Dump flag state referenced by release_Frame. */
int dump_base_move_ivs __attribute__((weak)) = 0;

/* g_dbg_fs_snap_yuv is a 4 x 4-int table (5 channels * 16 bytes). */
static int g_dbg_fs_snap_yuv[5 * 4];

/* fs_stat_str: string table indexed by channel state field (0x1c).
 * 0 => "INVALID", 1 => "CREATED", 2 => "ENABLED", 3 => "BOUND". */
static const char *const fs_stat_str[4] = {
    "INVALID", "CREATED", "ENABLED", "BOUND",
};

/* ---------------------------------------------------------------------
 * FrameSource global layout.
 * alloc_device("Framesource", 0xea0) returns a Module*. The stock code
 * stores gFramesource = module + 0x40, so "gFramesource[0]" dereferences
 * the module header word. Channel[i] starts at gFramesource + i*0x2e8.
 *
 * For the T85 port we treat gFrameSource as an opaque byte pointer.
 * ------------------------------------------------------------------- */

#if defined(PLATFORM_T20)
#define FS_MAX_CHANNELS   4     /* T10 / T20 3.12.0 (CreateChn 0x65ef0 sltiu 4) */
#else
#define FS_MAX_CHANNELS   5
#endif
#define FS_CHANNEL_SIZE   0x2e8
#define FS_DEV_SIZE       0xea0

/* Offsets into the alloc_device-returned module/header at base `dev_base`.
 * - dev_base + 0x24 : max channels (5)
 * - dev_base + 0x20 : active channel count (grows on CreateChn)
 * - dev_base + 0x40 : self pointer (the exported `gFrameSource`)
 * - dev_base + 0x54 : fps_num (default 1)
 * - dev_base + 0x58 : fps_den
 * - dev_base + 0x5c : changewait counter
 *
 * Offsets relative to `chan = gFramesource + i*0x2e8` (i.e. dev_base + 0x40
 * + i*0x2e8):
 * - chan + 0x00..0x1b  : header/pad
 * - chan + 0x1c        : state (0 invalid, 1 created, 2 enabled)
 * - chan + 0x20..0x6f  : IMPFSChnAttr (0x50 bytes)
 * - chan + 0x68        : pixfmt (stored mid-attr; see HLIL offset decoding)
 * - chan + 0x1c4       : V4L2 fd
 * - chan + 0x1c8       : module pointer
 * - chan + 0x1cc       : nocopy_depth
 * - chan + 0x1d0       : copy_type flag
 * - chan + 0x208       : pthread_mutex_t (channel lock)
 * - chan + 0x220/0x224/0x228 : depth list head pointers (free, ready, pool)
 * - chan + 0x23c       : special (ext channel) data pointer
 * - chan + 0x240       : source channel index (ext -> phy)
 * - chan + 0x244       : sem_t
 * - chan + 0x268       : depth list current head
 * - chan + 0x294       : fifo pointer
 * - chan + 0x2e8       : tail guard / error flag
 * - chan + 0x2ec       : dumpFrameTime flag
 */

/* ---------------------------------------------------------------------
 * Convenience wrappers for byte-offset access.
 * ------------------------------------------------------------------- */

static inline uint8_t *fs_dev_base(void)
{
    /* gFrameSource = dev_base + 0x40. Subtract to reach the module header. */
    return (uint8_t *)gFrameSource - 0x40;
}

static inline uint8_t *fs_channel_base(int chn)
{
    if (gFrameSource == NULL) return NULL;
    return (uint8_t *)gFrameSource + chn * FS_CHANNEL_SIZE;
}

static void fs_direct_encoder_fallback(int chn, void *frame)
{
    Module *enc;
    int32_t frame_slot;
    int32_t rc;

    if (chn < 0 || chn >= FS_MAX_CHANNELS || frame == NULL) return;

    enc = g_modules[1][chn];
    if (enc == NULL || enc->update_fn == NULL) {
        return;
    }

    frame_slot = (int32_t)(intptr_t)frame;
    fs_bind_trace("libimp/FSB: direct-enc-dispatch ch=%d enc=%p update=%p frame=%p\n",
                  chn, enc, enc->update_fn, frame);
    rc = enc->update_fn(enc, &frame_slot);
    fs_bind_trace("libimp/FSB: direct-enc-dispatch-done ch=%d enc=%p rc=%d frame=%p\n",
                  chn, enc, rc, frame);
}

/* ---------------------------------------------------------------------
 * list_add_head / list_del_head / is_list_empty / list_del_FSDepth
 * (0x9a43c .. 0x9a5c8)
 *
 * Stock layout: list node is 0xc bytes:
 *   [0x00] = data pointer
 *   [0x04] = prev
 *   [0x08] = next
 * Each list head is also a 0xc-byte node (data = NULL, prev/next = self).
 * ------------------------------------------------------------------- */

void *list_add_head(void *arg1, void *arg2)
{
    /* Insert `arg1` at the head (after the sentinel `arg2`). */
    void *result = *(void **)((char *)arg2 + 8);
    *(void **)((char *)result + 4) = arg1;
    *(void **)((char *)arg1  + 8) = result;
    *(void **)((char *)arg1  + 4) = arg2;
    *(void **)((char *)arg2  + 8) = arg1;
    return result;
}

void *list_del_head(void **arg1, void *arg2)
{
    /* Remove last node from head list `arg2` (doubly-linked circular) and
     * hand the pointer back via *arg1. */
    void *v1 = *(void **)((char *)arg2 + 8);
    void *v0 = *(void **)((char *)v1   + 8);
    *arg1 = v1;
    *(void **)((char *)v0  + 4) = arg2;
    *(void **)((char *)arg2 + 8) = v0;
    {
        void *v0_1 = *arg1;
        *(void **)((char *)v0_1 + 8) = v0_1;
    }
    {
        void *result = *arg1;
        *(void **)((char *)result + 4) = result;
        return result;
    }
}

int is_list_empty(void *arg1)
{
    /* Stock: return ((*(arg1+8) ^ arg1) u< 1) ? 1 : 0
     * i.e. list is empty iff next == self. */
    return ((uintptr_t)(*(void **)((char *)arg1 + 8)) ^ (uintptr_t)arg1) < 1 ? 1 : 0;
}

void *list_del_FSDepth(void *arg1)
{
    /* Unlink arg1 from wherever it lives in its list. */
    void *result = *(void **)((char *)arg1 + 8);
    *(void **)((char *)result + 4) = *(void **)((char *)arg1 + 4);
    *(void **)((char *)(*(void **)((char *)arg1 + 4)) + 8) = result;
    *(void **)((char *)arg1 + 8) = arg1;
    *(void **)((char *)arg1 + 4) = arg1;
    return result;
}

/* IMP_FrameSource_ReleaseDepthList.isra.5 — walks list, optionally frees
 * the internal buffer at node+0x1c, then frees the node. HLIL 0x9a48c. */
static __attribute__((unused)) void fs_release_depth_list(int32_t *arg1, void *arg2, int32_t *arg3)
{
    void *picked = NULL;

    if (arg2 == NULL) {
        return;
    }

    while (is_list_empty(arg2) == 0) {
        list_del_head(&picked, arg2);
        {
            int32_t *a0_1 = (int32_t *)picked;
            void *v0_1 = *(void **)a0_1;

            if (v0_1 != NULL) {
                if (*arg1 == 0) {
                    void *a0_4 = *(void **)((char *)v0_1 + 0x1c);
                    if (a0_4 != NULL) {
                        free(a0_4);
                        v0_1 = *(void **)picked;
                    }
                }
                free(v0_1);
                a0_1 = (int32_t *)picked;
            }
            free(a0_1);
            *arg3 += 1;
        }
    }

    free(arg2);
}

/* ---------------------------------------------------------------------
 * sub_aaab4 — __pure pass-through used extensively by the decomp for
 * tail-call "return this value" constructs (HLIL 0x9aab4).
 * ------------------------------------------------------------------- */

int32_t sub_aaab4(int32_t a, int32_t b, int32_t c)
{
    (void)a; (void)b;
    return c;
}

/* ---------------------------------------------------------------------
 * sub_abf40 — switch-style transformer invoked by
 * on_framesource_group_data_update when a bound consumer supplies a
 * target buffer. BLOCKED: the 400-line MIPS assembly-style body cannot
 * be expressed as portable C; in openimp the bound-consumer path uses
 * notify_observers() instead, so this is stubbed.
 * ------------------------------------------------------------------- */

int32_t sub_abf40(int32_t arg1, int32_t arg2, int32_t arg3)
{
    (void)arg1; (void)arg2;
    /* BLOCKED: sub_abf40 reproduces ~20 per-format copy/rotate/scale paths
     * driven by four global tables; a correct port requires
     * tree_funcs_control/get_xy_max. Returning "did not handle" preserves
     * the caller's fallback to VBMReleaseFrame. */
    return arg3;
}

/* ---------------------------------------------------------------------
 * nv12_copyto_yuyv422 (HLIL 0x9a5c8). Copies an NV12 frame from `arg1`
 * (Y plane followed by UV plane at y-aligned-16 * width) into a YUYV422
 * buffer at `arg2` with width `arg3` and height `arg4`.
 * ------------------------------------------------------------------- */

int32_t nv12_copyto_yuyv422(char *arg1, int32_t arg2, int32_t arg3, int32_t arg4)
{
    if (arg4 != 0) {
        uint32_t t5_1 = (uint32_t)arg3 >> 1;
        char *i = arg1;
        int32_t t3_1 = 0;
        int32_t t0_1 = 0;

        do {
            char *t0_3 = &arg1[t0_1 * arg3 + ((arg4 + 0xf) & 0xfffffff0) * arg3];

            if (t5_1 != 0) {
                int32_t v0_3 = arg2;

                do {
                    char t1_1 = *i;
                    v0_3 += 4;
                    i = &i[2];
                    *(char *)(intptr_t)(v0_3 - 4) = t1_1;
                    {
                        char t1_2 = *t0_3;
                        t0_3 = &t0_3[2];
                        *(char *)(intptr_t)(v0_3 - 3) = t1_2;
                    }
                    *(char *)(intptr_t)(v0_3 - 2) = *(i - 1);
                    *(char *)(intptr_t)(v0_3 - 1) = *(t0_3 - 1);
                } while (&i[t5_1 << 1] != i);

                arg2 += t5_1 << 2;
            }

            t3_1 += 1;
            t0_1 = t3_1 >> 1;
        } while (t3_1 != arg4);
    }
    return 0;
}

/* ---------------------------------------------------------------------
 * set_framesource_fps / set_framesource_changewait_cnt (HLIL 0x9a3e8).
 * ------------------------------------------------------------------- */

/* #962-#968: the sensor rate the vendor writes on every frame (frame words
 * +0x28/+0x2c T20/T21/T30, +0x38/+0x3c T23, +0x2c/+0x30 T31) from this slot;
 * the encoder's keep mask reads it here (OpenIMP_EncoderSourceFps). */
static volatile uint32_t fs_source_fps;     /* num << 16 | den, 0 unknown */

int OpenIMP_EncoderSourceFps(uint32_t *num, uint32_t *den)
{
    uint32_t v = fs_source_fps;

    if (!v || !(v >> 16) || !(v & 0xffffu))
        return -1;
    *num = v >> 16;
    *den = v & 0xffffu;
    return 0;
}

int32_t set_framesource_fps(int32_t arg1, int32_t arg2)
{
    uint8_t *base = (uint8_t *)gFrameSource;

    if (arg1 > 0 && arg2 > 0 && arg1 <= 0xffff && arg2 <= 0xffff)
        fs_source_fps = ((uint32_t)arg1 << 16) | (uint32_t)arg2;
    if (base == NULL) {
        return -1;
    }
    *(int32_t *)(base + 4) = arg1;
    *(int32_t *)(base + 8) = arg2;
    return 0;
}

int32_t set_framesource_changewait_cnt(void)
{
    /* Stock: return neg.d(gFramesource u< 1 ? 1 : 0). That's -(0 or 1). */
    return -(gFrameSource == NULL ? 1 : 0);
}

/* ---------------------------------------------------------------------
 * ext_channel_get_frame / ext_channel_release_frame (HLIL 0x997f0 / 0x99888).
 *
 * Extended channels maintain a small frame array at (gFramesource+chn*0x2e8
 * +0x23c). The first int is the array capacity; then a 0xc-byte header
 * followed by capacity slots of 4 bytes each. Each slot holds a pointer to
 * a subframe struct whose header-size is 0xc bytes. The get function walks
 * for the first non-NULL slot; release clears slot `*arg1`.
 * ------------------------------------------------------------------- */

int32_t ext_channel_get_frame(int32_t *arg1, void *arg2)
{
    int32_t *v0_3 = *(int32_t **)((char *)arg2 + arg1[1] * FS_CHANNEL_SIZE + 0x23c);
    int32_t a2 = *v0_3;
    int32_t v1_2 = 0;

    if (a2 <= 0) {
        return -1;
    }

    {
        int32_t *i = (int32_t *)(uintptr_t)v0_3[3];
        char *v0_4 = (char *)&v0_3[4];
        int32_t *v0_5;

        if (i == 0) {
            do {
                v1_2 += 1;
                v0_4 += 4;
                if (v1_2 == a2) {
                    return -1;
                }
                i = *(int32_t **)(v0_4 - 4);
            } while (i == 0);
            v0_5 = &i[0xc];
        } else {
            v0_5 = &i[0xc];
        }

        do {
            int32_t t0_1 = *i;
            int32_t a3_1 = i[1];
            int32_t a2_1 = i[2];
            int32_t v1_3 = i[3];

            i = &i[4];
            *arg1 = t0_1;
            arg1[1] = a3_1;
            arg1[2] = a2_1;
            arg1[3] = v1_3;
            arg1 = &arg1[4];
        } while (i != v0_5);
    }

    return 0;
}

int32_t ext_channel_release_frame(int32_t *arg1, void *arg2)
{
    int32_t *slot_base = *(int32_t **)((char *)arg2 + arg1[1] * FS_CHANNEL_SIZE + 0x23c);
    *(int32_t *)((char *)slot_base + (*arg1 << 2) + 0xc) = 0;
    return 0;
}

/* ---------------------------------------------------------------------
 * dbg_fs_info (HLIL 0x998c0). Debug callback registered via
 * dsys_func_share_mem_register(1,0,"fs_info",...). Writes a formatted
 * multi-line description of the 5 channel attrs into the output buffer.
 * ------------------------------------------------------------------- */

int32_t dbg_fs_info(void *arg1)
{
    uint8_t *dev = fs_dev_base();
    uint8_t *fs  = (uint8_t *)gFrameSource;

    if (fs == NULL) {
        *(int32_t *)((char *)arg1 + 0xc) = -1;
        return -1;
    }

    {
        char *s1 = (char *)arg1 + 0x18;
        int32_t written = 0;

        for (int i = 0; i < FS_MAX_CHANNELS; i++) {
            uint8_t *chan = fs + i * FS_CHANNEL_SIZE;

            if (*(uint8_t **)(chan + 0x1c8) == NULL) {
                continue;
            }

            const char *crop_enabled_str = (*(int32_t *)(chan + 0x2c) == 0)
                                         ? "DISABLE" : "ENABLE";
            const char *pix_str = (*(int32_t *)(chan + 0x28) != 0xa)
                                ? "NOT-NV12" : "NV12";
            const char *scl_str = (*(int32_t *)(chan + 0x40) == 0)
                                ? "DISABLE" : "ENABLE";

            int32_t v0_3 = sprintf(
                s1,
                "CHANNEL(%d)\n\t  INFO\t%5dx%5d\t%8s \t%2d/%2d(fps) \t%8s \n"
                "\t  CROP\t%8s\tleft(%d)\ttop(%d)\twidth(%d)\theight(%d)\n"
                "\tSCALER \t%8s \twidth(%d) \theight(%d)\n",
                i,
                *(int32_t *)(chan + 0x20),
                *(int32_t *)(chan + 0x24),
                fs_stat_str[*(int32_t *)(chan + 0x1c) & 3],
                *(int32_t *)(dev + 0x44),  /* fps_num stored at dev+4 rel to fs */
                *(int32_t *)(dev + 0x48),  /* fps_den */
                pix_str,
                crop_enabled_str,
                *(int32_t *)(chan + 0x30),
                *(int32_t *)(chan + 0x34),
                *(int32_t *)(chan + 0x38),
                *(int32_t *)(chan + 0x3c),
                scl_str,
                *(int32_t *)(chan + 0x44),
                *(int32_t *)(chan + 0x48));

            s1 += v0_3;
            written += v0_3;
        }

        *(int32_t *)((char *)arg1 + 0x14) = written + 1;
        *(int32_t *)((char *)arg1 + 0xc) = 0;
        *(int32_t *)((char *)arg1 + 8) |= 0x100;
        *(int32_t *)((char *)arg1 + 0x10) = 0;
    }
    return 0;
}

/* ---------------------------------------------------------------------
 * dbg_misc_simple_cmd (HLIL 0x9a2d4). Command dispatcher for
 * user-space debug commands (misc channel 3).
 * ------------------------------------------------------------------- */

int32_t dbg_misc_simple_cmd(void *arg1)
{
    if (gFrameSource == NULL) {
        *(int32_t *)((char *)arg1 + 0xc) = -1;
        return -1;
    }

    printf("scmd = %d param1 = %d, param2 = %d, param3 = %d\n",
           *(int32_t *)((char *)arg1 + 0x10),
           *(int32_t *)((char *)arg1 + 0x14),
           *(int32_t *)((char *)arg1 + 0x18),
           *(int32_t *)((char *)arg1 + 0x1c));

    {
        int32_t v0_2 = *(int32_t *)((char *)arg1 + 0x10);

        if (v0_2 == 0x64) {
            int32_t a1_2 = *(int32_t *)((char *)arg1 + 0x14);

            if ((uint32_t)a1_2 >= 3) {
                printf("err: param1 = %d\n", a1_2);
                *(int32_t *)((char *)arg1 + 0xc) = -1;
                return 0;
            }

            {
                int32_t v1_1 = *(int32_t *)((char *)arg1 + 0x18);
                int32_t *a1_4 = &g_dbg_fs_snap_yuv[a1_2 * 4];
                a1_4[0] = 1;
                a1_4[3] = v1_1;
            }
        } else if (v0_2 == 0x2710) {
            int32_t v0_5 = *(int32_t *)((char *)arg1 + 0x14);

            if (v0_5 == 0x64) {
                extern int32_t VBMDumpPoolInfo(void);
                VBMDumpPoolInfo();
                v0_5 = *(int32_t *)((char *)arg1 + 0x14);
            }

            if (v0_5 == 0x320) {
                dump_base_move_ivs = *(int32_t *)((char *)arg1 + 0x18);
            }
        }
    }

    *(int32_t *)((char *)arg1 + 0xc) = 0;
    return 0;
}

/* ---------------------------------------------------------------------
 * FrameSourceInit / FrameSourceExit (HLIL 0x9c5b8 / 0x9c7c4).
 * Allocate the 0xea0-byte device structure, stash gFrameSource, register
 * debug channels.
 * ------------------------------------------------------------------- */

int32_t FrameSourceInit(void)
{
    void *v0_1;

    if (gFrameSource != NULL) {
        return 0;
    }

    v0_1 = alloc_device("Framesource", FS_DEV_SIZE);
    if (v0_1 == NULL) {
        imp_log_fun(6, IMP_Log_Get_Option(), 2, "Framesource",
            "/home/user/git/proj/sdk-lv3/src/imp/framesource/framesource_tseries.c",
            0x1ae, "alloc_framesource",
            "alloc_device() error\n", &_gp);
        gFrameSource = NULL;
        imp_log_fun(6, IMP_Log_Get_Option(), 2, "Framesource",
            "/home/user/git/proj/sdk-lv3/src/imp/framesource/framesource_tseries.c",
            0x49b, "FrameSourceInit",
            "Failed to alloc framesource!\n");
        return -1;
    }

    *(int32_t *)((char *)v0_1 + 0x24) = FS_MAX_CHANNELS;
    *(int32_t *)((char *)v0_1 + 0x20) = 0;
    *(void   **)((char *)v0_1 + 0x40) = v0_1;
    *(int32_t *)((char *)v0_1 + 0x54) = 1;
    gFrameSource = (FrameSourceState *)((char *)v0_1 + 0x40);

    if (is_has_simd128() == 0) {
        sw_resize_use_simd = 0;
        sw_resize = c_resize_c;
    } else {
        sw_resize_use_simd = 1;
        sw_resize = c_resize_simd;
    }

    if (dsys_func_share_mem_register) {
        dsys_func_share_mem_register(1, 0, "fs_info", dbg_fs_info);
        dsys_func_share_mem_register(3, 2, "misc_system_info", dbg_misc_system_info);
        dsys_func_share_mem_register(3, 3, "misc_simple_cmd", dbg_misc_simple_cmd);
    }
    if (dsys_func_user_mem_register) {
        dsys_func_user_mem_register(3, 0, "misc_save_pic",
                                    (int (*)(void *, void *))dbg_misc_save_pic, NULL);
    }

    return 0;
}

void FrameSourceExit(void)
{
    uint8_t *dev;

    if (gFrameSource == NULL) {
        return;
    }

    dev = fs_dev_base();
    if (*(int32_t *)((char *)gFrameSource + 0x14) >= 2) {
        imp_log_fun(6, IMP_Log_Get_Option(), 2, "Framesource",
            "/home/user/git/proj/sdk-lv3/src/imp/framesource/framesource_tseries.c",
            0x4bd, "FrameSourceExit",
            "Failed to exit, because a Framechannel hasn't be destroy!",
            &_gp);
        return;
    }

    free_device(dev);
    gFrameSource = NULL;
}

/* =====================================================================
 * Simple channel-bookkeeping state.
 *
 * The stock channel context has many fields we don't fully reverse; for the
 * openimp port we keep a parallel bookkeeping array that the functional
 * openimp capture/bind path relies on (VBM pools, capture threads, V4L2
 * fd, bound-module observers). This matches what the existing
 * imp_framesource.c used and lets us implement the public API in decomp-
 * compatible form without losing existing functionality.
 * =================================================================== */

typedef struct FsChnCtx {
    pthread_t   thread;
    sem_t       ready_sem;
    int         fd;
    int         nocopy_depth;
    int         copy_type;
    int         source_chn;
    int         frame_depth;
    IMPFSChnFifoAttr fifo;
    int         max_delay;  /* SetMaxDelay / SetChnFifoAttr, under g_fs_lock */
    int         delay;      /* SetDelay / SetChnFifoAttr, under g_fs_lock */
    IMPFSChnAttr attr;      /* cached copy used by SnapFrame/GetChnAttr */
    int         created;
    int         running;
    void       *module;
    Subject    *subject;
} FsChnCtx;

static FsChnCtx g_fs_ctx[FS_MAX_CHANNELS];

/* FS_EXT_CHANNEL (#370): an extension channel is a software-scaled copy of
 * its source channel (see openimp_fs_ext_feed below).  T31: the SetSource
 * channel; T30: channel 0 (libimp 1.0.5). */
#if defined(PLATFORM_T31) || defined(PLATFORM_T30)
#define FS_EXT_SW 1
/* set while an ext channel is enabled; read by the source capture thread */
static int g_fs_ext_on[FS_MAX_CHANNELS];
static int fs_enable_ext_chn(int chn, FsChnCtx *ctx);
#if defined(PLATFORM_T30)
/* per ext channel: crop of the ext attribute and the resize tables */
static struct {
    int crop;
    int left, top, width, height;
    uint16_t *tab;
} g_fs_ext_t30[FS_MAX_CHANNELS];
#endif
#endif
static pthread_mutex_t g_fs_lock = PTHREAD_MUTEX_INITIALIZER;
/* Who holds g_fs_lock (function name, for a stall report by OpenIMP_FS_DebugHolder). */
static const char *volatile g_fs_lock_who;
/* Kernel thread id of the holder (read-only debug data for OpenIMP_FS_DebugLockOwner, issue #198; no effect on the locking). */
static volatile unsigned int g_fs_lock_tid;
#define FS_NOTE_OWNER() (g_fs_lock_tid = (unsigned int)syscall(SYS_gettid))
#define FS_LOCK() do { pthread_mutex_lock(&g_fs_lock); g_fs_lock_who = __func__; FS_NOTE_OWNER(); } while (0)
#define FS_UNLOCK() do { g_fs_lock_who = NULL; g_fs_lock_tid = 0; pthread_mutex_unlock(&g_fs_lock); } while (0)
#define FS_TRYLOCK() (pthread_mutex_trylock(&g_fs_lock) == 0 && (g_fs_lock_who = __func__, FS_NOTE_OWNER(), 1))
/* Flags shared between the API threads and the pooling worker, accessed
 * with FS_FLAG_LOAD/FS_FLAG_STORE (relaxed atomics: plain word loads and
 * stores on MIPS; ordering comes from g_fs_lock and pthread_join). */
#define FS_FLAG_LOAD(x)     __atomic_load_n(&(x), __ATOMIC_RELAXED)
#define FS_FLAG_STORE(x, v) __atomic_store_n(&(x), (v), __ATOMIC_RELAXED)
static int g_fs_thread_entered[FS_MAX_CHANNELS];
static int g_fs_thread_enabled_seen[FS_MAX_CHANNELS];
/* Set by the pooling worker when it leaves its loop (not when cancelled). */
static int g_fs_thread_exited[FS_MAX_CHANNELS];
#if defined(PLATFORM_T20)
/* #896: vendor libimp 3.12.0 frame_pooling_thread (0x73168, "FS(%d)-tick")
 * sleeps in VIDIOC_DEFAULT_CMD_LISTEN_BUF (0x400456bf, ioctl at 0x73290)
 * until the driver finished a frame, then dequeues it. In tx-isp-t10/t20
 * (open tx-isp-frame-channel.c frame_channel_listen_buffer) that is
 * wait_for_completion_interruptible(&vdev->comp), one complete() per
 * delivered frame, and the only frame ioctl outside the video-device mutex
 * (v4l2_disable_ioctl_locking): a DQBUF that sleeps keeps vdev->mlock and
 * blocks every QBUF of the channel until the next frame. -1: the driver
 * does not know the ioctl, wait in DQBUF as before. */
#define FS_T20_LISTEN_BUF 0x400456bfu
static int g_fs_listen[FS_MAX_CHANNELS];
/* STREAMOFF does not complete the wait, neither in the open nor in the
 * vendor tx-isp-t10 (frame_channel_vidioc_streamoff 0x2bd4 and
 * frame_channel_vb2_stop_streaming 0x2210 never touch vdev->comp). The vendor
 * lib ends it with the thread: IMP_FrameSource_DisableChn (libimp 3.12.0
 * 0x688c8) calls pthread_cancel + pthread_join on frame_pooling_thread
 * (0x68b94 / 0x68ba8) before STREAMOFF (ioctl 0x80045613 at 0x68a64), and
 * uClibc-ng's ioctl is a cancellation point (__libc_enable_asynccancel
 * around the syscall), so the cancel ends the wait at once even when no
 * frame comes.  #956: the same here, but the worker can only be cancelled
 * inside the LISTEN_BUF ioctl: it runs with cancellation disabled and
 * enables it just for that wait, where it holds no lock.  A cancel that
 * misses the wait stays pending and the worker leaves by itself at the
 * running check.  Before, a stop without frames waited 500 ms here and 1 s
 * in fs_stop_worker. */
#define FS_T20_LISTEN_STOP_MS 500
static int g_fs_listen_waiting[FS_MAX_CHANNELS];

static void fs_t20_listen_cancelled(void *arg)
{
    int chn = (int)(intptr_t)arg;

    __atomic_store_n(&g_fs_listen_waiting[chn], 0, __ATOMIC_SEQ_CST);
    FS_FLAG_STORE(g_fs_thread_exited[chn], 1);
}

/* 0: a frame is ready (or the driver lacks the ioctl: DQBUF waits),
 * -1: no frame (signal, channel not running yet): back to the loop top. */
static int fs_t20_listen(int chn, int fd)
{
    int ready = -1;
    int err;
    int rc;
    int old_state;

    /* #956: the only point where DisableChn may cancel this thread */
    pthread_cleanup_push(fs_t20_listen_cancelled, (void *)(intptr_t)chn);
    pthread_setcancelstate(PTHREAD_CANCEL_ENABLE, &old_state);
    __atomic_store_n(&g_fs_listen_waiting[chn], 1, __ATOMIC_SEQ_CST);
    rc = ioctl(fd, FS_T20_LISTEN_BUF, &ready);
    err = errno;
    __atomic_store_n(&g_fs_listen_waiting[chn], 0, __ATOMIC_SEQ_CST);
    pthread_setcancelstate(old_state, NULL);
    pthread_cleanup_pop(0);
    if (rc >= 0)
        return 0;
    if (err == ENOTTY || err == EINVAL) {
        __atomic_store_n(&g_fs_listen[chn], -1, __ATOMIC_RELAXED);
        /* DQBUF waits from now on: back to a cancellable worker, the
         * fs_stop_worker fallback for a DQBUF that never returns */
        pthread_setcancelstate(PTHREAD_CANCEL_ENABLE, NULL);
        IMP_LOG_INFO("Framesource", "chn%d: no LISTEN_BUF in the driver (errno %d), DQBUF waits", chn, err);
        return 0;
    }
    if (err == EPERM)           /* channel not in the RUN state (yet) */
        usleep(1000);
    return -1;
}
#endif

/* Where IMP_FrameSource_DisableChn is, per channel (0 = not in it): a stop
 * that does not return is located by OpenIMP_FS_DebugState() (apitest
 * watchdog, issue #198) without a debugger or /proc/<pid>/stack. */
enum {
    FS_DSTAGE_IDLE,
    FS_DSTAGE_LOCK,         /* waiting for g_fs_lock */
    FS_DSTAGE_STREAMOFF,    /* VIDIOC_STREAMOFF (driver drain wait) */
    FS_DSTAGE_WORKER,       /* waiting for / joining the pooling worker */
    FS_DSTAGE_FLUSH,        /* VBMFlushFrame (pool lock) */
    FS_DSTAGE_CLOSE,        /* VBMWaitReleases + close(fd) */
    FS_DSTAGE_POOL,         /* VBMDestroyPoolParked */
};
static volatile int g_fs_disable_stage[FS_MAX_CHANNELS];
#define FS_DSTAGE(chn, st) (g_fs_disable_stage[(chn)] = (st))

#if defined(PLATFORM_T31) || defined(PLATFORM_T23)
/* Stop diagnostics: the pooling worker records where it is, so a
 * DisableChn that times out waiting for it can say where it waits. */
enum {
    FS_STEP_START,          /* thread entry, stderr markers */
    FS_STEP_LOOP,           /* loop head */
    FS_STEP_STATE_WAIT,     /* waiting for ENABLED */
    FS_STEP_SELECT,         /* 25 ms select */
    FS_STEP_IDLE_SLEEP,     /* 1 ms sleep after an empty select */
    FS_STEP_IDLE_RECYCLE,   /* VBMRecycleIdleFrames after an empty select */
    FS_STEP_DQBUF,          /* VBMKernelDequeue, see openimp_vbm_dq_step */
    FS_STEP_DQ_EMPTY_SLEEP, /* 1 ms sleep after an empty DQBUF */
    FS_STEP_NOTIFY,         /* publish + notify_observers */
    FS_STEP_DIRECT_ENC,     /* fs_direct_encoder_fallback */
    FS_STEP_NOTIFY_DONE,    /* frame delivered, next DQBUF follows */
    FS_STEP_EXIT,
};
static const char *const fs_step_names[] = {
    "start", "loop-head", "state-wait", "select", "idle-sleep",
    "idle-recycle", "dqbuf",
    "dq-empty-sleep", "notify", "direct-enc", "notify-done", "exit",
};
static const char *const fs_dq_step_names[] = {
    "-", "ioctl", "ivs-capture", "queue-mutex", "requeue",
};
static volatile int g_fs_step[FS_MAX_CHANNELS];
/* Bumped by every FS_STEP: lets the stop path tell a worker that is stuck
 * in one step from one that keeps moving, without a clock read per step. */
static volatile unsigned int g_fs_step_seq[FS_MAX_CHANNELS];
/* Written by fs_wait_worker_exit (the stopping thread): when it last saw
 * the worker change step, i.e. a lower bound for how long it is in it. */
static uint32_t g_fs_step_seen_ms[FS_MAX_CHANNELS];
static volatile int g_fs_step_iter[FS_MAX_CHANNELS];
#endif

/* Monotonic ms, for the worker-stop wait and the T31 stop diagnostics. */
static uint32_t fs_now_ms(void)
{
    struct timespec ts;

    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (uint32_t)ts.tv_sec * 1000u + (uint32_t)(ts.tv_nsec / 1000000L);
}

#if defined(PLATFORM_T31) || defined(PLATFORM_T23)

/* No clock read here: on the 3.10 MIPS kernels without a vDSO every
 * clock_gettime is a syscall, and this runs ~5 times per frame and
 * channel. The stop path times a step by watching g_fs_step_seq. */
#define FS_STEP(chn, step) do {                 \
        g_fs_step[(chn)] = (step);              \
        g_fs_step_seq[(chn)]++;                 \
    } while (0)

static __attribute__((unused)) const char *fs_step_name(int step)
{
    if (step < 0 || step >= (int)(sizeof(fs_step_names) / sizeof(fs_step_names[0])))
        return "?";
    return fs_step_names[step];
}

static __attribute__((unused)) const char *fs_dq_step_name(int step)
{
    if (step < 0 || step >= (int)(sizeof(fs_dq_step_names) / sizeof(fs_dq_step_names[0])))
        return "?";
    return fs_dq_step_names[step];
}
#endif

#if defined(PLATFORM_T31)

/* Which T31 ISP driver is loaded, for the log only: the stop order and
 * the cancel fallback depend on the DQBUF behaviour fs_dqbuf() observed
 * (fs_dqbuf_nonblock_mode), not on this name. Both drivers load as
 * tx-isp-t31.ko; only the open one has the ae_freeze / isp_bypass_all
 * module parameters. Done once, at the first successful stream start. */
static const char *fs_t31_isp_driver_name(void)
{
    static const char *driver;

    if (driver)
        return driver;
    if (access("/sys/module/tx_isp_t31/parameters/ae_freeze", F_OK) == 0 ||
        access("/sys/module/tx_isp_t31/parameters/isp_bypass_all", F_OK) == 0)
        driver = "open tx-isp";
    else if (access("/sys/module/tx_isp_t31", F_OK) == 0)
        driver = "stock tx-isp";
    else
        driver = "unknown tx-isp (no /sys/module/tx_isp_t31)";
    return driver;
}

static void fs_t31_log_isp_driver(void)
{
    static int logged;

    if (logged)
        return;
    logged = 1;
    IMP_LOG(LOG_NOTICE, "Framesource", "T31 ISP driver: %s",
                 fs_t31_isp_driver_name());
}
#endif
#if !defined(PLATFORM_T31) && !defined(PLATFORM_T23)
#define FS_STEP(chn, step) do { } while (0)
#endif

static void fs_bind_trace(const char *fmt, ...)
{
    static unsigned int capture_loop_trace_count;
    int trace_kmsg = openimp_debug_trace_enabled();
#if defined(PLATFORM_T23)
    int trace_persist = openimp_t23_persist_enabled();
#else
    int trace_persist = 0;
#endif
    if (!trace_kmsg && !trace_persist)
        return;

    char buf[512];
    va_list ap;
    va_start(ap, fmt);
    int n = vsnprintf(buf, sizeof(buf), fmt, ap);
    va_end(ap);

    if (n > 0) {
        if (trace_kmsg &&
            (strstr(buf, "pooling select-") != NULL ||
             strstr(buf, "pooling dq-path") != NULL ||
             strstr(buf, "pooling dequeue") != NULL) &&
            __sync_fetch_and_add(&capture_loop_trace_count, 1) >= 24)
            trace_kmsg = 0;
        if (trace_kmsg) {
            int fd = open("/dev/kmsg", O_WRONLY | O_CLOEXEC);
            if (fd >= 0) {
                write(fd, buf, (size_t)n);
                close(fd);
            }
        }
#if defined(PLATFORM_T23)
        if (trace_persist &&
            strstr(buf, "select-") == NULL &&
            strstr(buf, "dequeue") == NULL &&
            strstr(buf, "release_frame") == NULL &&
            strstr(buf, "notify-empty") == NULL &&
            strstr(buf, " notify ") == NULL &&
            strstr(buf, "direct-enc-dispatch") == NULL)
            openimp_t23_persist_write(buf, (size_t)n);
#endif
    }
}

__attribute__((constructor))
static void framesource_ctor_trace(void)
{
    fs_bind_trace("libimp/FSB: ctor v2 CreateChn=%p EnableChn=%p group_cb=%p pool_thread=%p bind=%p unbind=%p\n",
                  (void *)IMP_FrameSource_CreateChn,
                  (void *)IMP_FrameSource_EnableChn,
                  (void *)on_framesource_group_data_update,
                  (void *)frame_pooling_thread,
                  (void *)framesource_bind,
                  (void *)framesource_unbind);
}

#if defined(PLATFORM_T31)
/* IMP_FrameSource_SetChnCallback hooks, run for every captured frame */
static int (*g_fs_chn_cb[FS_MAX_CHANNELS])(int, void *);

/* called by VBMKernelDequeue for every captured frame (stock: in
 * on_framesource_group_data_update for every frame taken from the VBM) */
void openimp_fs_chn_callback(int chn, void *frame)
{
    int (*cb)(int, void *);

    if (chn < 0 || chn >= FS_MAX_CHANNELS)
        return;
    cb = __atomic_load_n(&g_fs_chn_cb[chn], __ATOMIC_ACQUIRE);
    if (cb != NULL)
        (void)cb(chn, frame);
}
#endif

static void framesource_publish_outputs(Module *module, void *frame)
{
    if (module == NULL) return;

    uint32_t count = *(uint32_t *)((char *)module + 0x134);
    if (count == 0) count = 1;
    if (count > 3) count = 3;

    for (uint32_t i = 0; i < count; i++) {
        *(void **)((char *)module + 0x138 + (i * sizeof(void *))) = frame;
    }
}

/* Local: read/write a channel field in the stock byte layout. */
static inline void fs_chan_set_state(int chn, int32_t state)
{
    uint8_t *c = fs_channel_base(chn);
    /* release/acquire: a worker that sees ENABLED also sees the module
     * set up before it (EnableChn) */
    if (c) __atomic_store_n((int32_t *)(c + 0x1c), state, __ATOMIC_RELEASE);
}

static inline int32_t fs_chan_get_state(int chn)
{
    uint8_t *c = fs_channel_base(chn);
    return c ? __atomic_load_n((int32_t *)(c + 0x1c), __ATOMIC_ACQUIRE) : 0;
}

/* ---------------------------------------------------------------------
 * on_framesource_group_data_update — registered as the Subject update
 * callback by CreateChn's create_group() call. The stock 500+line body
 * handles ten-way format transforms, rotation, crop/scaler fallbacks,
 * FIFO rotation and bound-consumer delivery. BLOCKED for byte-exact
 * reproduction: we keep the public observer-notification semantics by
 * calling notify_observers on the subject's underlying module.
 * ------------------------------------------------------------------- */

int32_t on_framesource_group_data_update(int32_t *arg1)
{
    /* arg1 layout from HLIL:
     *   arg1[0] = Subject *   (not used directly by us)
     *   arg1[1] = group/chn id (dev_id-ish)
     *   arg1[2] = group_index (channel number) */
    int chn = (int)arg1[2];
    void *frame = NULL;

    fs_bind_trace("libimp/FSB: group-cb enter arg=%p ch=%d ra=%p\n", arg1, chn, fs_retaddr());

    if (chn < 0 || chn >= FS_MAX_CHANNELS || gFrameSource == NULL) {
        return -1;
    }

    if (VBMGetFrame(chn, &frame) < 0 || frame == NULL) {
        return -1;
    }

    /* BLOCKED: stock dispatches through multiple format/rotation code
     * paths, sub_abf40 fan-out, and FIFO-gated frame delivery. The
     * openimp variant routes via the observer chain. */
    {
        Module *m = g_modules[0][chn]; /* DEV_ID_FS == 0 */
        if (m != NULL) {
            fs_trace("libimp/FS: update_one ch=%d module=%p frame=%p notify start\n",
                     chn, m, frame);
            framesource_publish_outputs(m, frame);
            notify_observers(m, frame);
            fs_trace("libimp/FS: update_one ch=%d module=%p frame=%p notify done\n",
                     chn, m, frame);
        }
    }
    return 0;
}

/* ---------------------------------------------------------------------
 * frame_pooling_thread — tx-isp-module capture is driven by
 * REQBUFS/QBUF/DQBUF. We still spawn the worker before STREAMON to match
 * OEM sequencing, but the worker must not touch the frame fd until the
 * channel state is promoted to ENABLED by EnableChn().
 * ------------------------------------------------------------------- */

static void *frame_pooling_thread(void *arg)
{
    int chn = *(int *)arg;
    FsChnCtx *ctx;
    char name[0x20];
    int poll_count = 0;
    int no_frame_cycles = 0;
    int state_wait_count = 0;
    int software_mode = 0;
#if defined(PLATFORM_T20)
    int push_kicked = 0;    /* #896: the last frame went to an encode thread */
#endif
    int last_state = -1;
    int first_enabled_seen = 0;

    if (chn < 0 || chn >= FS_MAX_CHANNELS) {
        return NULL;
    }
    ctx = &g_fs_ctx[chn];
    FS_FLAG_STORE(g_fs_thread_entered[chn], 1);
    FS_STEP(chn, FS_STEP_START);
    OPENIMP_TRACE_STDERR("FSDBG thread_entry\n");

    fs_bind_trace("libimp/FSB: pooling-thread start ch=%d ctx=%p arg=%p ra=%p\n",
                  chn, ctx, arg, fs_retaddr());
    fs_thread_trace("libimp/FS: thread-mark ch=%d step=start ctx=%p fd=%d running=%d\n",
                    chn, ctx, ctx->fd, FS_FLAG_LOAD(ctx->running));

    snprintf(name, sizeof(name), "FS(%d)-tick", chn);
    prctl(PR_SET_NAME, name);
#if defined(PLATFORM_T20)
    /* #896, beyond vendor, opt-in (user 2026-11-25): OPENIMP_FS_RT=1 runs
     * this capture + encode thread at SCHED_FIFO 1, so a burst of nice -20
     * tasks cannot hold a capture buffer past the next DMA bank.  Off by
     * default: vendor libimp 3.12.0 creates frame_pooling_thread with attr
     * NULL (normal policy), and so does OpenIMP. */
    {
        const char *rt = getenv("OPENIMP_FS_RT");
        const char *push = getenv("OPENIMP_T20_PUSH");

        if (rt && rt[0] == '1' && !(push && push[0] == '0')) {
            struct sched_param sp = { .sched_priority = 1 };

            if (pthread_setschedparam(pthread_self(), SCHED_FIFO, &sp) != 0)
                IMP_LOG_INFO("Framesource", "chn%d: SCHED_FIFO not set, normal policy", chn);
        }
    }
#endif
#if defined(PLATFORM_T20)
    /* #956: cancellable only inside the LISTEN_BUF wait (fs_t20_listen) */
    if (__atomic_load_n(&g_fs_listen[chn], __ATOMIC_RELAXED) >= 0)
        pthread_setcancelstate(PTHREAD_CANCEL_DISABLE, NULL);
    __atomic_store_n(&g_fs_listen_waiting[chn], 0, __ATOMIC_SEQ_CST);
#endif
    OPENIMP_TRACE_STDERR("FSDBG ch=%d step=post_prctl fd=%d running=%d\n", chn, ctx->fd, FS_FLAG_LOAD(ctx->running));
    while (FS_FLAG_LOAD(ctx->running)) {
        void *frame = NULL;
        Module *m;
        int ch_state;

        pthread_testcancel();
        poll_count++;
        FS_STEP(chn, FS_STEP_LOOP);
#if defined(PLATFORM_T31) || defined(PLATFORM_T23)
        g_fs_step_iter[chn] = poll_count;
#endif
        if (poll_count <= 2) {
            fs_thread_trace("libimp/FS: thread-mark ch=%d step=loop-top iter=%d fd=%d running=%d\n",
                            chn, poll_count, ctx->fd, FS_FLAG_LOAD(ctx->running));
            OPENIMP_TRACE_STDERR("FSDBG ch=%d step=loop_top iter=%d fd=%d running=%d\n",
                    chn, poll_count, ctx->fd, FS_FLAG_LOAD(ctx->running));
        }
        ch_state = fs_chan_get_state(chn);
        if (ch_state != last_state) {
            fs_trace("libimp/FS: thread-state ch=%d iter=%d state=%d fd=%d running=%d\n",
                     chn, poll_count, ch_state, ctx->fd, FS_FLAG_LOAD(ctx->running));
            last_state = ch_state;
        }

        if (ch_state != 2 || ctx->fd < 0) {
            state_wait_count++;
            if (state_wait_count <= 3 || (state_wait_count % 50) == 0) {
                fs_trace("libimp/FS: thread-wait-enabled ch=%d iter=%d state=%d fd=%d waits=%d\n",
                         chn, poll_count, ch_state, ctx->fd, state_wait_count);
            }
            FS_STEP(chn, FS_STEP_STATE_WAIT);
            usleep(10000);
            continue;
        }
        state_wait_count = 0;
        if (!first_enabled_seen) {
            first_enabled_seen = 1;
            FS_FLAG_STORE(g_fs_thread_enabled_seen[chn], 1);
            fs_trace("libimp/FS: thread-enabled ch=%d iter=%d state=%d fd=%d\n",
                     chn, poll_count, ch_state, ctx->fd);
        }

        if (!software_mode) {
            int drained = 0;
#if defined(PLATFORM_T20)
            int listen = 0;
#endif
            /* poll(): the fd can be above FD_SETSIZE (1024) in a process
             * with many descriptors, FD_SET would then write past the set */
            struct pollfd pfd = { .fd = ctx->fd, .events = POLLIN };
            int select_ret;

            if (poll_count <= 2) {
                fs_thread_trace("libimp/FS: thread-mark ch=%d step=select iter=%d fd=%d state=%d errno=%d\n",
                                chn, poll_count, ctx->fd, ch_state, errno);
                OPENIMP_TRACE_STDERR("FSDBG ch=%d step=before_select iter=%d fd=%d state=%d\n",
                        chn, poll_count, ctx->fd, ch_state);
            }

            errno = 0;
            fs_trace("libimp/FS: pooling select-enter ch=%d fd=%d iter=%d\n",
                     chn, ctx->fd, poll_count);
            FS_STEP(chn, FS_STEP_SELECT);
#if defined(PLATFORM_T20)
            /* #896: the frame channel of tx-isp-t10/t20 has no poll (select
             * is always ready); the wait is LISTEN_BUF below */
            listen = __atomic_load_n(&g_fs_listen[chn], __ATOMIC_RELAXED) >= 0;
            if (listen)
                select_ret = 1;
            else
#endif
            {
                select_ret = poll(&pfd, 1, 25);
                if (select_ret > 0 && (pfd.revents & POLLNVAL)) {
                    errno = EBADF;      /* as select() */
                    select_ret = -1;
                }
            }
            fs_trace("libimp/FS: pooling select-exit ch=%d fd=%d iter=%d rc=%d errno=%d\n",
                     chn, ctx->fd, poll_count, select_ret, errno);
            if (select_ret < 0) {
                if (errno == EINTR) {
                    continue;
                }
                no_frame_cycles++;
                if (no_frame_cycles <= 5 || (no_frame_cycles % 50) == 0) {
                    fs_trace("libimp/FS: pooling select-fail ch=%d fd=%d idle=%d errno=%d\n",
                             chn, ctx->fd, no_frame_cycles, errno);
                }
                usleep(1000);
                continue;
            }
            if (select_ret == 0) {
                no_frame_cycles++;
                if (no_frame_cycles <= 5 || (no_frame_cycles % 50) == 0) {
                    fs_trace("libimp/FS: pooling select-timeout ch=%d fd=%d idle=%d\n",
                             chn, ctx->fd, no_frame_cycles);
                }
#if defined(PLATFORM_T31) || defined(PLATFORM_T23) || \
    defined(PLATFORM_T21) || defined(PLATFORM_T30)
                /* A reader that stopped (StopRecvPic) with every buffer
                 * parked in the ready queue leaves no DQBUF to complete;
                 * hand them back so IVS-only capture keeps running.
                 * DisableChn holds g_fs_lock from clearing running until
                 * after the join, so taking it here (never waiting for it)
                 * keeps any QBUF from racing the STREAMOFF/join, and
                 * running is rechecked under it. */
                if (FS_TRYLOCK()) {
                    if (FS_FLAG_LOAD(ctx->running) && fs_chan_get_state(chn) == 2) {
                        FS_STEP(chn, FS_STEP_IDLE_RECYCLE);
#if defined(PLATFORM_T23) || defined(PLATFORM_T21) || defined(PLATFORM_T31)
                        /* #905 (T23), #908 (T21 1000 ms, T31 945 ms gaps measured): a reader that stopped (encoder idle, StopRecvPic)
                         * left the buffers in the ready queue, so no capture
                         * completed until VBM_PULL_IDLE_MS (1 s) had passed: one
                         * ~1 s capture gap per streamer channel restart, and the
                         * first frame after it was from before the gap.  Like
                         * T20/T30 (#374/#405), give the oldest ready frames back
                         * until the driver holds two buffers, keeping the newest
                         * for an active reader; with no pull for 100 ms the
                         * newest goes back too (the vendor never stops capture). */
                        VBMFeedDriverIdle(chn, 100u);
#endif
                        VBMRecycleIdleFrames(chn);
                    }
                    FS_UNLOCK();
                }
#endif
                FS_STEP(chn, FS_STEP_IDLE_SLEEP);
                usleep(1000);
                continue;
            }

            fs_trace("libimp/FS: pooling dq-path ch=%d fd=%d mode=select-then-dq\n",
                     chn, ctx->fd);

            /* fs_open_device() opens the fd O_NONBLOCK (no F_GETFL/F_SETFL
             * per wake-up). A driver that honours it (open tx-isp) ends the
             * drain below with EAGAIN; the stock one ignores it and sleeps
             * in DQBUF until the next frame, its select() is always ready.
             * fs_dqbuf() learns which and logs it once. */
            while (1) {
                /* No further DQBUF once DisableChn asked us to stop: it has
                 * issued STREAMOFF (or is about to), and a DQBUF on T31
                 * sleeps until the next frame, which may never come. */
                if (!FS_FLAG_LOAD(ctx->running))
                    break;
#if defined(PLATFORM_T20)
                /* one DQBUF per LISTEN_BUF completion: a second one would
                 * sleep in DQBUF (O_NONBLOCK ignored) */
                if (listen && drained > 0)
                    break;
#endif
                if (poll_count <= 2) {
                    fs_thread_trace("libimp/FS: thread-mark ch=%d step=dq-drain iter=%d fd=%d state=%d errno=%d\n",
                                    chn, poll_count, ctx->fd, ch_state, errno);
                    OPENIMP_TRACE_STDERR("FSDBG ch=%d step=before_dq iter=%d fd=%d state=%d\n",
                            chn, poll_count, ctx->fd, ch_state);
                }
                fs_trace("libimp/FS: pooling dequeue-enter ch=%d fd=%d\n",
                         chn, ctx->fd);
                {
                    int dq_ret;

#if defined(PLATFORM_T31)
                    openimp_vbm_dq_step[chn] = VBM_DQ_STEP_NONE;
#endif
#if defined(PLATFORM_T20) || defined(PLATFORM_T30)
                    /* tx-isp-t20 (and tx-isp-t30, stock and open: the
                     * frame channel has no poll and its DQBUF waits for a
                     * buffer, O_NONBLOCK ignored) reports the fd readable
                     * and sleeps in DQBUF, O_NONBLOCK or not, while it
                     * holds no buffer.
                     * When a reader stops with every buffer parked in the
                     * ready queue (and the delay FIFO), this thread slept
                     * there for good: the idle recycle never ran, the
                     * channel delivered nothing more (an IVS group bound
                     * to it got no result after the FS channel had been
                     * pulled).  Without a buffer in the driver, hand idle
                     * frames back first and dequeue only after that.
                     * #405: the bank ring of these ISPs completes no frame
                     * with a single buffer queued either (its DMA stops
                     * while the next bank is empty), so "dry" means fewer
                     * than two: older ready frames go back first (the
                     * newest stays for the reader), then the idle recycle;
                     * a DQBUF with one buffer slept for good and the next
                     * GetFrame got a frame from before the pause. */
                    /* #420: a published frame no reader took within
                     * VBM_READY_MAX_AGE_MS goes back before the ring needs
                     * its bank (one bank short stops this ISP's DMA, and
                     * DQBUF then sleeps for good): wait for a reader that
                     * long, then hand it back, then dequeue. */
#if defined(PLATFORM_T20)
                    /* #896: the frame went to an encode thread, which
                     * takes it or gives it back: no poll for a reader.
                     * #918: while GetFrame (or a pulling PollingStream)
                     * reads this channel the encode thread gives nothing
                     * back and the #420 ready-age wait below stays. */
                    if (push_kicked && listen && !VBMFrameReaderActive(chn)) {
                        push_kicked = 0;
                        goto t20_listen;
                    }
                    push_kicked = 0;
#endif
                    {
                        int expire = VBMExpireReady(chn, VBM_READY_MAX_AGE_MS, 1);

                        if (expire < 0) {
                            FS_STEP(chn, FS_STEP_DQ_EMPTY_SLEEP);
                            usleep(2000);
                            continue;
                        }
                        if (expire > 0 && FS_TRYLOCK()) {
                            if (FS_FLAG_LOAD(ctx->running) &&
                                fs_chan_get_state(chn) == 2) {
                                FS_STEP(chn, FS_STEP_IDLE_RECYCLE);
                                VBMExpireReady(chn, VBM_READY_MAX_AGE_MS, 0);
                            }
                            FS_UNLOCK();
                        }
                    }
                    if (VBMFeedDriver(chn, INT_MAX) > 0) {   /* query only */
                        if (FS_TRYLOCK()) {
                            if (FS_FLAG_LOAD(ctx->running) &&
                                fs_chan_get_state(chn) == 2) {
                                FS_STEP(chn, FS_STEP_IDLE_RECYCLE);
                                VBMFeedDriver(chn, 1);
                                VBMRecycleIdleFrames(chn);
                            }
                            FS_UNLOCK();
                        }
                        if (VBMFeedDriver(chn, INT_MAX) > 0) {
                            FS_STEP(chn, FS_STEP_DQ_EMPTY_SLEEP);
                            usleep(5000);
                            break;
                        }
                    }
#if defined(PLATFORM_T20)
t20_listen:
                    if (listen) {
                        FS_STEP(chn, FS_STEP_SELECT);
                        if (fs_t20_listen(chn, ctx->fd) < 0 ||
                            !FS_FLAG_LOAD(ctx->running))
                            break;
                    }
#endif
#endif
                    FS_STEP(chn, FS_STEP_DQBUF);
#if defined(FS_DEPTH_COPY) && !defined(PLATFORM_T20) && \
    (defined(PLATFORM_T21) || defined(PLATFORM_T23) || defined(PLATFORM_T31))
                    /* #1478: the depth list takes every frame (vendor), so
                     * the pull-idle recycle in VBMKernelDequeue must not
                     * drop it; unlike a pull mark (below), the frame goes
                     * back after the copy when nobody pulls the pool */
                    VBMSetDepthTap(chn, fs_depth_active(chn));
#elif defined(FS_DEPTH_COPY)
                    /* #922: the depth list takes every frame (vendor), so
                     * the pool's pull-idle recycle must not drop them */
                    if (fs_depth_active(chn))
                        VBMNotePull(chn);
#endif
                    dq_ret = VBMKernelDequeue(chn, ctx->fd, &frame);
                    fs_trace("libimp/FS: pooling dequeue ch=%d fd=%d ret=%d frame=%p\n",
                             chn, ctx->fd, dq_ret, frame);
                    if (dq_ret == 0 && frame != NULL) {
                        fs_user_trace("pooling dequeue-ok ch=%d fd=%d frame=%p", chn, ctx->fd, frame);
                    }
                    /* Not streaming: expected while DisableChn stops the
                     * channel (running cleared before STREAMOFF); while it
                     * should run, the driver stopped the stream. */
                    if (dq_ret == -3 && FS_FLAG_LOAD(ctx->running)) {
                        static unsigned int not_streaming;
                        unsigned int n = __atomic_add_fetch(&not_streaming, 1u,
                                                            __ATOMIC_RELAXED);

                        if (n <= 5u || n % 100u == 0u)
                            IMP_LOG_ERR("Framesource", "chn%d: DQBUF: stream not running (driver stopped it?) (#%u)",
                                        chn, n);
                    }
                    if (dq_ret == VBM_DQ_HELD) {
                        /* a frame went into the delay FIFO: keep draining */
                        no_frame_cycles = 0;
                        drained++;
                        openimp_video_drop_note_frame();
                        continue;
                    }
                    if (dq_ret != 0 || frame == NULL) {
                        /* EAGAIN after at least one frame is the normal end
                         * of a drain on a driver with a real poll: go
                         * straight back to select(), which sleeps until the
                         * next frame. Sleep 1 ms only when select() said
                         * ready but nothing could be dequeued (a poll that
                         * always reports readable with a non-blocking
                         * DQBUF would otherwise spin), and after an error
                         * while still running (POLLERR + -EINVAL when the
                         * driver stopped the stream by itself). */
                        if ((dq_ret == -2 && drained == 0) || dq_ret == 0 ||
                            (dq_ret < 0 && dq_ret != -2 && FS_FLAG_LOAD(ctx->running))) {
                            no_frame_cycles++;
                            if (no_frame_cycles <= 5 || (no_frame_cycles % 50) == 0) {
                                fs_trace("libimp/FS: pooling dequeue-empty ch=%d fd=%d idle=%d state=%d ret=%d\n",
                                         chn, ctx->fd, no_frame_cycles, ch_state, dq_ret);
                            }
                            FS_STEP(chn, FS_STEP_DQ_EMPTY_SLEEP);
                            usleep(1000);
                        }
                        break;
                    }
                }
                no_frame_cycles = 0;
                drained++;
                openimp_video_drop_note_frame();
#if defined(FS_DEPTH_COPY)
                /* #922: vendor 0x636f8, before the bound group gets it */
                fs_depth_copy(chn, frame);
#if !defined(PLATFORM_T20) && \
    (defined(PLATFORM_T21) || defined(PLATFORM_T23) || defined(PLATFORM_T31))
                /* #1478: no reader pulls the pool (GetFrame reads the depth
                 * list): the frame goes back to the driver now, as in the
                 * vendor group update (T23 1.3.0 0x84f6c).  Parked in the
                 * ready queue it starved a two-buffer bank ring (T23 ch0:
                 * GetFrame 2 of 5 frames in 6 s).  Nothing is notified, as
                 * for an idle pull in VBMKernelDequeue. */
                if (fs_depth_active(chn) && VBMRecycleIdleFrames(chn) > 0)
                    continue;
#endif
#endif

                m = g_modules[0][chn];
                if (m != NULL) {
                    fs_user_trace("pooling notify ch=%d module=%p frame=%p observers=%d",
                                  chn, m, frame, *(int32_t *)((char *)m + 0x3c));
                    fs_trace("libimp/FS: pooling ch=%d fd=%d module=%p frame=%p notify start\n",
                             chn, ctx->fd, m, frame);
                    FS_STEP(chn, FS_STEP_NOTIFY);
                    framesource_publish_outputs(m, frame);
                    notify_observers(m, frame);
#if defined(PLATFORM_T20)
                    /* #896: encode the bound video channels here and give
                     * the buffer back now (vendor 3.12.0 frame_pooling_thread
                     * 0x63168 -> on_encoder_group_data_update): a picture
                     * that waited for the application's PollingStream missed
                     * the next bank under CPU load and the ISP dropped a
                     * frame. */
                    if (OpenIMP_FS_PushEncode)
                        push_kicked = OpenIMP_FS_PushEncode(chn) > 0;
#elif defined(PLATFORM_T21)
                    /* #1147: T21 vendor 1.0.33 the same way (the Encoder-N
                     * group thread encodes, PollingStream only waits); the
                     * frame stays in the ready queue for that thread, the
                     * #420 ready-age give-back is unchanged. */
                    if (OpenIMP_FS_PushEncode)
                        (void)OpenIMP_FS_PushEncode(chn);
#endif
                    if (*(int32_t *)((char *)m + 0x3c) == 0) {
                        fs_trace("libimp/FS: pooling ch=%d fd=%d module=%p frame=%p notify-empty direct-enc\n",
                                 chn, ctx->fd, m, frame);
                        FS_STEP(chn, FS_STEP_DIRECT_ENC);
                        fs_direct_encoder_fallback(chn, frame);
                    }
                    FS_STEP(chn, FS_STEP_NOTIFY_DONE);
                    fs_trace("libimp/FS: pooling ch=%d fd=%d module=%p frame=%p notify done\n",
                             chn, ctx->fd, m, frame);
                }
            }
            continue;
        }

        usleep(50000);
        if (VBMGetFrame(chn, &frame) < 0 || frame == NULL) {
            if (poll_count <= 5 || (poll_count % 50) == 0) {
                fs_trace("libimp/FS: pooling software ch=%d no frame available\n", chn);
            }
            continue;
        }
        openimp_video_drop_note_frame();
#if defined(FS_DEPTH_COPY)
        fs_depth_copy(chn, frame);
#endif

        m = g_modules[0][chn];
        if (m != NULL) {
            fs_trace("libimp/FS: pooling software ch=%d module=%p frame=%p notify start\n",
                     chn, m, frame);
            framesource_publish_outputs(m, frame);
            notify_observers(m, frame);
            if (*(int32_t *)((char *)m + 0x3c) == 0) {
                fs_trace("libimp/FS: pooling software ch=%d module=%p frame=%p notify-empty direct-enc\n",
                         chn, m, frame);
                fs_direct_encoder_fallback(chn, frame);
            }
            fs_trace("libimp/FS: pooling software ch=%d module=%p frame=%p notify done\n",
                     chn, m, frame);
        }
    }

    fs_trace("libimp/FS: pooling-thread exit ch=%d fd=%d running=%d state=%d\n",
             chn, ctx->fd, FS_FLAG_LOAD(ctx->running), fs_chan_get_state(chn));
    FS_STEP(chn, FS_STEP_EXIT);
    FS_FLAG_STORE(g_fs_thread_exited[chn], 1);
    return NULL;
}

/* IMP_ISP_Tuning_SetVideoDrop (video_drop.h): every enabled channel has a
 * capture thread that dequeues each frame, so frames are expected while
 * one runs. */
int openimp_fs_video_demand(void)
{
    int chn;

    for (chn = 0; chn < FS_MAX_CHANNELS; chn++)
        if (fs_chan_get_state(chn) == 2 && FS_FLAG_LOAD(g_fs_ctx[chn].running))
            return 1;
    return 0;
}

/* ---------------------------------------------------------------------
 * release_Frame (HLIL 0x99c74): hands a buffer back to the V4L2 queue.
 * This path is used by the stock pooling thread; in openimp the same
 * transition is handled inside VBMKernelDequeue / VBMPrimeKernelQueue.
 * ------------------------------------------------------------------- */

int32_t release_Frame(int32_t *arg1, void *arg2)
{
    int chn;
    int fd;
    int idx;
    unsigned long phys;
    unsigned int len;
    uint8_t *fs_base = (uint8_t *)arg2;

    if (arg1 == NULL) return -1;

    chn = arg1[1];
    if (chn < 0 || chn >= FS_MAX_CHANNELS) return -1;

    fd = -1;
    if (fs_base != NULL) {
        fd = *(int32_t *)(fs_base + (chn * FS_CHANNEL_SIZE) + 0x1c4);
    }
    if (fd < 0) {
        fd = g_fs_ctx[chn].fd;
    }
    if (fd < 0) {
        fs_trace("libimp/FS: release_frame invalid-fd ch=%d frame=%p\n", chn, arg1);
        return -1;
    }

    idx = arg1[0];
    phys = (unsigned long)(uint32_t)arg1[6];
#if defined(PLATFORM_T23)
    /* vendor release_Frame @0x940ec: IVDC frames queue their +0x20 */
    if (OpenIMP_T23_IvdcChnDirect(chn))
        phys = (unsigned long)(uint32_t)arg1[8];
#endif
    len = (unsigned int)arg1[5];
    if (len == 0) {
        fs_trace("libimp/FS: release_frame zero-len ch=%d fd=%d idx=%d\n",
                 chn, fd, idx);
        return -1;
    }

    fs_trace("libimp/FS: release_frame qbuf ch=%d fd=%d idx=%d phys=0x%lx len=%u\n",
             chn, fd, idx, phys, len);
    if (fs_qbuf(fd, idx, phys, len) < 0) {
        fs_trace("libimp/FS: release_frame qbuf-fail ch=%d fd=%d idx=%d\n",
                 chn, fd, idx);
        return -1;
    }

    if (fs_base != NULL) {
        *(int32_t *)(fs_base + (chn * FS_CHANNEL_SIZE) + 0x22c) += 1;
    }
    return 0;
}

/* ---------------------------------------------------------------------
 * get_frame (HLIL 0x99f30): dequeues a V4L2 frame. BLOCKED for byte-
 * exact reproduction — the openimp path uses VBMKernelDequeue from the
 * capture thread.
 * ------------------------------------------------------------------- */

int32_t get_frame(int32_t *arg1, void *arg2)
{
    int chn = arg1[1];
    void *frame = NULL;

    if (chn < 0 || chn >= FS_MAX_CHANNELS) return -1;
    (void)arg2;

    if (VBMGetFrame(chn, &frame) < 0 || frame == NULL) {
        return -1;
    }
    return 0;
}

/* =====================================================================
 * Public API: IMP_FrameSource_*
 *
 * Each entry reproduces the decomp validation order
 * (channel range -> NULL-check -> alignment -> state) and emits
 * imp_log_fun calls with the stock __FILE__/__FUNCTION__/line triples.
 * =================================================================== */

#if defined(PLATFORM_T21) || defined(PLATFORM_T23)
/* #2304: vendor check_framesource_chn_attr (T21 1.0.33 0x59bb0, T23 1.3.0),
 * CreateChn and SetChnAttr: attributes that contradict each other are
 * refused. The picture is what leaves the channel, so it is the size of the
 * crop, or of the scaler when there is no crop; the crop lies in the scaler's
 * picture at an even place. Not taken over (beyond vendor): heights that are
 * not a multiple of 8 (900, 1620) and, T21, the refusal of a scaler at the
 * sensor's own size. */
static int fs_check_attr(int chnNum, const IMPFSChnAttr *a, const char *tag)
{
    const char *what = NULL;

    if (a->picWidth < 16 || a->picHeight < 8)
        what = "picture smaller than 16x8";
    else if (a->scaler.enable && !a->crop.enable) {
        if (a->scaler.outwidth != a->picWidth || a->scaler.outheight != a->picHeight)
            what = "scaler output is not the picture size";
    } else if (a->crop.enable) {
        if (a->scaler.enable && ((a->scaler.outwidth | a->scaler.outheight) & 3))
            what = "scaler output before a crop must be a multiple of 4";
        else if ((a->crop.left | a->crop.top) & 1)
            what = "crop position must be even";
        else if (a->scaler.enable &&
                 ((int64_t)a->crop.left + a->crop.width > a->scaler.outwidth ||
                  (int64_t)a->crop.top + a->crop.height > a->scaler.outheight))
            what = "crop leaves the scaler output";
        else if (a->crop.width != a->picWidth || a->crop.height != a->picHeight)
            what = "crop size is not the picture size";
    }
    if (!what)
        return 0;
    IMP_LOG_ERR("Framesource", "%s(chn%d): %s: picture %dx%d, crop %d %d,%d %dx%d, "
                "scaler %d %dx%d", tag, chnNum, what, a->picWidth, a->picHeight,
                a->crop.enable, a->crop.left, a->crop.top, a->crop.width,
                a->crop.height, a->scaler.enable, a->scaler.outwidth,
                a->scaler.outheight);
    return -1;
}

/* #2314 / #2304: SetChnAttr on an enabled physical channel, as the vendor
 * (T21 1.0.33 0x5ce54, T23 1.3.0 0x877b8): the picture size must stay
 * (else -1), an unchanged crop/scaler is refused (-1, "no need to scale
 * and crop"), RAW only on channel 0 (the block from GET_FMT), NV12-only
 * pixel formats 0xf / 0x23 refused; otherwise picWidth..nrVBs are stored
 * and the new crop/scaler goes to the driver (fs_update_format). g_fs_lock
 * held. */
static int fs_set_attr_running(int chnNum, const IMPFSChnAttr *a)
{
    const char *tag = "IMP_FrameSource_SetChnAttr";
    FsChnCtx *ctx = &g_fs_ctx[chnNum];
    const IMPFSChnAttr *o = &ctx->attr;
    const size_t stored = offsetof(IMPFSChnAttr, nrVBs) + sizeof(a->nrVBs);
    IMPFSChnAttr n;
    fs_format_t fmt;
    int changed, from_driver = 0, rc = 0;
    uint8_t *cb;

    if (a->picWidth != o->picWidth || a->picHeight != o->picHeight) {
        imp_log_fun(6, IMP_Log_Get_Option(), 2, "Framesource",
            "/home/user/git/proj/sdk-lv3/src/imp/framesource/framesource_tseries.c",
            0x4fb, tag,
            "chnNum=%d, picWidth=%d, picHeight=%d must equal to old picwidth=%d and picHeight=%d\n",
            chnNum, a->picWidth, a->picHeight, o->picWidth, o->picHeight);
        return -1;
    }
    changed = a->scaler.enable != o->scaler.enable;
    if (!changed)
        changed = a->scaler.outwidth != o->scaler.outwidth ||
                  a->scaler.outheight != o->scaler.outheight;
    if (a->crop.enable != o->crop.enable)
        changed = 1;
    else if (a->crop.left != o->crop.left || a->crop.top != o->crop.top ||
             a->crop.width != o->crop.width || a->crop.height != o->crop.height)
        changed = 1;
    if (!changed) {
        imp_log_fun(5, IMP_Log_Get_Option(), 2, "Framesource",
            "/home/user/git/proj/sdk-lv3/src/imp/framesource/framesource_tseries.c",
            0x50e, tag, "chnNum=%d, no need to scale and crop\n", chnNum);
        return -1;
    }
    if (a->pixFmt == PIX_FMT_RAW) {
        if (chnNum != 0) {
            IMP_LOG_ERR("Framesource", "chn%d: RAW attr change only on channel 0", chnNum);
            return -1;
        }
        from_driver = 1;
    } else if ((int)a->pixFmt == 0xf || (int)a->pixFmt == 0x23) {
        IMP_LOG_ERR("Framesource", "chn%d: pixFmt %d can not be changed while enabled",
                    chnNum, (int)a->pixFmt);
        return -1;
    }
    memset(&fmt, 0, sizeof(fmt));
    fmt.width = a->picWidth;
    fmt.height = a->picHeight;
    fmt.pixelformat = a->pixFmt;
    fmt.crop_enable = a->crop.enable;
    fmt.crop_x = a->crop.left;
    fmt.crop_y = a->crop.top;
    fmt.crop_width = a->crop.width;
    fmt.crop_height = a->crop.height;
    fmt.scaler_enable = a->scaler.enable;
    fmt.scaler_outwidth = a->scaler.outwidth;
    fmt.scaler_outheight = a->scaler.outheight;
#if defined(PLATFORM_T23)
    /* the frame crop stays as it was enabled (it is behind nrVBs, not stored
     * here); the vendor sends zeros and so switches it off in the driver */
    fmt.fcrop_enable = o->fcrop.enable;
    fmt.fcrop_x = o->fcrop.left;
    fmt.fcrop_y = o->fcrop.top;
    fmt.fcrop_width = o->fcrop.width;
    fmt.fcrop_height = o->fcrop.height;
#endif
    /* the vendor stores picWidth..nrVBs before the update ioctl; RAW: the
     * driver's width / height / format from GET_FMT (its failure stores
     * nothing, fs_update_format -2) */
    if (from_driver) {
        rc = fs_update_format(ctx->fd, &fmt, 1);
        if (rc == -2)
            return -1;
    }
    memcpy(&n, o, sizeof(n));
    memcpy(&n, a, stored);
    if (from_driver) {
        n.picWidth = fmt.width;
        n.picHeight = fmt.height;
        n.pixFmt = (IMPPixelFormat)fmt.pixelformat;
    }
    cb = fs_channel_base(chnNum);
    if (cb != NULL)
        memcpy(cb + 0x20, &n, sizeof(n));
    memcpy(&ctx->attr, &n, sizeof(n));
    if (!from_driver)
        rc = fs_update_format(ctx->fd, &fmt, 0);
    if (rc != 0) {
        imp_log_fun(6, IMP_Log_Get_Option(), 2, "Framesource",
            "/home/user/git/proj/sdk-lv3/src/imp/framesource/framesource_tseries.c",
            0x54f, tag, "chn%d: update crop/scaler failed\n", chnNum);
        return -1;
    }
    return 0;
}
#endif

int IMP_FrameSource_SetChnAttr(int chnNum, IMPFSChnAttr *chn_attr)
{
    const char *tag = "IMP_FrameSource_SetChnAttr";

    if (chn_attr == NULL) {
        imp_log_fun(6, IMP_Log_Get_Option(), 2, "Framesource",
            "/home/user/git/proj/sdk-lv3/src/imp/framesource/framesource_tseries.c",
            0x4cb, tag, "%s(): chnAttr is NULL\n", tag);
        return -1;
    }

    if ((unsigned int)chnNum >= FS_MAX_CHANNELS) {
        imp_log_fun(6, IMP_Log_Get_Option(), 2, "Framesource",
            "/home/user/git/proj/sdk-lv3/src/imp/framesource/framesource_tseries.c",
            0x4d0, tag, "%s(): Invalid chnNum %d\n", tag, chnNum);
        return -1;
    }

    if (chn_attr->pixFmt != PIX_FMT_RAW && (chn_attr->picWidth & 0xf) != 0) {
        imp_log_fun(6, IMP_Log_Get_Option(), 2, "Framesource",
            "/home/user/git/proj/sdk-lv3/src/imp/framesource/framesource_tseries.c",
            0x4da, tag,
            "chnNum=%d, chnAttr->picWidth=%d, should be align to 16\n",
            chnNum, chn_attr->picWidth);
        return -1;
    }

#if defined(PLATFORM_T21) || defined(PLATFORM_T23)
    if (fs_check_attr(chnNum, chn_attr, tag) != 0)
        return -1;
#endif
    if (chnNum == 0 && chn_attr->type != FS_PHY_CHANNEL) {
        imp_log_fun(6, IMP_Log_Get_Option(), 2, "Framesource",
            "/home/user/git/proj/sdk-lv3/src/imp/framesource/framesource_tseries.c",
            0x4df, tag,
            "chnNum=%d type=%d must be set to FS_PHY_CHANNEL(%d)\n",
            0, chn_attr->type, 0);
        return -1;
    }

    if (gFrameSource == NULL) {
        imp_log_fun(6, IMP_Log_Get_Option(), 2, "Framesource",
            "/home/user/git/proj/sdk-lv3/src/imp/framesource/framesource_tseries.c",
            0x4e6, tag,
            "%s():[chn%d] FrameSource is invalid,maybe system was not inited yet.\n",
            tag, chnNum);
        return -1;
    }

    FS_LOCK();
#if defined(PLATFORM_T21) || defined(PLATFORM_T23)
    if (chn_attr->type == FS_PHY_CHANNEL && fs_chan_get_state(chnNum) == 2) {
        int ret = fs_set_attr_running(chnNum, chn_attr);

        FS_UNLOCK();
        return ret;
    }
#endif
    memcpy(fs_channel_base(chnNum) + 0x20, chn_attr, sizeof(IMPFSChnAttr));
    memcpy(&g_fs_ctx[chnNum].attr, chn_attr, sizeof(IMPFSChnAttr));
    FS_UNLOCK();
    return 0;
}

int IMP_FrameSource_GetChnAttr(int chnNum, IMPFSChnAttr *chn_attr)
{
    const char *tag = "IMP_FrameSource_GetChnAttr";

    if (chn_attr == NULL) {
        imp_log_fun(6, IMP_Log_Get_Option(), 2, "Framesource",
            "/home/user/git/proj/sdk-lv3/src/imp/framesource/framesource_tseries.c",
            0x4f3, tag, "%s(): chnAttr is NULL\n", tag);
        return -1;
    }
    if ((unsigned int)chnNum >= FS_MAX_CHANNELS) {
        imp_log_fun(6, IMP_Log_Get_Option(), 2, "Framesource",
            "/home/user/git/proj/sdk-lv3/src/imp/framesource/framesource_tseries.c",
            0x4f8, tag, "%s(): Invalid chnNum %d\n", tag, chnNum);
        return -1;
    }
    if (gFrameSource == NULL) {
        imp_log_fun(6, IMP_Log_Get_Option(), 2, "Framesource",
            "/home/user/git/proj/sdk-lv3/src/imp/framesource/framesource_tseries.c",
            0x4ff, tag,
            "%s(): FrameSource is invalid,maybe system was not inited yet.\n",
            tag);
        return -1;
    }

    {
        uint8_t *chan = fs_channel_base(chnNum);
        if (*(int32_t *)(chan + 0x20) == 0) {
            imp_log_fun(6, IMP_Log_Get_Option(), 2, "Framesource",
                "/home/user/git/proj/sdk-lv3/src/imp/framesource/framesource_tseries.c",
                0x506, tag, "%s(): chnAttr was not set yet\n", tag);
            return -1;
        }
        memcpy(chn_attr, chan + 0x20, sizeof(IMPFSChnAttr));
    }
    return 0;
}

int IMP_FrameSource_SetFrameDepthCopyType(int chnNum, int bNoCopy)
{
    const char *tag = "IMP_FrameSource_SetFrameDepthCopyType";
    uint8_t *chan;
    int cur_depth;
    int result = -1;

    if ((unsigned int)chnNum >= FS_MAX_CHANNELS) {
        imp_log_fun(6, IMP_Log_Get_Option(), 2, "Framesource",
            "/home/user/git/proj/sdk-lv3/src/imp/framesource/framesource_tseries.c",
            0x52a, tag, "%s(): Invalid chnNum %d\n", tag, chnNum);
        return -1;
    }
    if (gFrameSource == NULL) return -1;

    chan = fs_channel_base(chnNum);
    pthread_mutex_lock((pthread_mutex_t *)(chan + 0x208));

    cur_depth = *(int32_t *)(chan + 0x1cc);
    if (cur_depth != 0) {
        if (bNoCopy != 0) {
            imp_log_fun(6, IMP_Log_Get_Option(), 2, "Framesource",
                "/home/user/git/proj/sdk-lv3/src/imp/framesource/framesource_tseries.c",
                0x535, tag,
                "%s(): Please use before IMP_FrameSource_SetFrameDepth(%d,%d) when "
                "b_nocopy_depth(%d) != 0\n",
                tag, chnNum, cur_depth, bNoCopy);
        } else {
            imp_log_fun(6, IMP_Log_Get_Option(), 2, "Framesource",
                "/home/user/git/proj/sdk-lv3/src/imp/framesource/framesource_tseries.c",
                0x538, tag,
                "%s(): Please use after IMP_FrameSource_SetFrameDepth(%d, 0) when "
                "b_nocopy_depth == 0\n",
                tag, chnNum);
        }
        result = -1;
    } else {
        /* OEM 0x9cd74 sltu: any non-zero value (also negative) is 1 */
        *(int32_t *)(chan + 0x1d0) = bNoCopy != 0;
        g_fs_ctx[chnNum].copy_type = bNoCopy != 0;
        result = 0;
    }

    pthread_mutex_unlock((pthread_mutex_t *)(chan + 0x208));
    return result;
}

int IMP_FrameSource_SetFrameDepth(int chnNum, int depth)
{
    const char *tag = "IMP_FrameSource_SetFrameDepth";

    if ((unsigned int)chnNum >= FS_MAX_CHANNELS) {
        imp_log_fun(6, IMP_Log_Get_Option(), 2, "Framesource",
            "/home/user/git/proj/sdk-lv3/src/imp/framesource/framesource_tseries.c",
            0x54c, tag, "%s(): Invalid chnNum %d\n", tag, chnNum);
        return -1;
    }
    if (gFrameSource == NULL) return -1;

    {
        uint8_t *chan = fs_channel_base(chnNum);
        pthread_mutex_t *chan_lock = (pthread_mutex_t *)(chan + 0x208);

        if (depth <= 0) {
            int s6;
            int released = 0;
            int lists;

            pthread_mutex_lock(chan_lock);
            s6 = *(int32_t *)(chan + 0x1cc);
            if (s6 <= 0) {
                pthread_mutex_unlock(chan_lock);
#if defined(FS_DEPTH_COPY)
                fs_depth_set(chnNum, 0);
#endif
                return 0;
            }

            *(int32_t *)(chan + 0x1cc) = 0;
            /* OpenIMP keeps the depth in the VBM pool and never allocates
             * libimp's node lists: with none there is nothing to count, and
             * the check below made every SetFrameDepth(chn, 0) fail and
             * leave frame_depth set (EnableChn then sized the pool for it). */
#if UINTPTR_MAX > 0xffffffffu
            /* 64-bit host test build: +0x220 lies inside the 40-byte mutex
             * at +0x208 (24 bytes on the 32-bit target); OpenIMP never
             * fills these lists (#922 host test) */
            lists = 0;
            (void)released;
#else
            lists = *(void **)(chan + 0x220) != NULL ||
                    *(void **)(chan + 0x224) != NULL ||
                    *(void **)(chan + 0x228) != NULL;
            fs_release_depth_list((int32_t *)(chan + 0x1d0),
                                  *(void **)(chan + 0x220), &released);
            fs_release_depth_list((int32_t *)(chan + 0x1d0),
                                  *(void **)(chan + 0x224), &released);
            fs_release_depth_list((int32_t *)(chan + 0x1d0),
                                  *(void **)(chan + 0x228), &released);
            *(void **)(chan + 0x220) = NULL;
            *(void **)(chan + 0x224) = NULL;
            *(void **)(chan + 0x228) = NULL;
#endif

            if (lists && released != s6) {
                imp_log_fun(6, IMP_Log_Get_Option(), 2, "Framesource",
                    "/home/user/git/proj/sdk-lv3/src/imp/framesource/framesource_tseries.c",
                    0x5a7, tag,
                    "Release %d not equal to logical depth %d node\n",
                    released, s6, &_gp);
                pthread_mutex_unlock(chan_lock);
                return -1;
            }
            __atomic_store_n(&g_fs_ctx[chnNum].frame_depth, 0,
                             __ATOMIC_RELAXED);
            pthread_mutex_unlock(chan_lock);
#if defined(FS_DEPTH_COPY)
            fs_depth_set(chnNum, 0);
#endif
            return 0;
        }

        /* BLOCKED (partial): stock allocates three 0xc-byte list heads and
         * `depth` nodes + calloc(0x30) per-node state + calloc(size) for
         * the buffer at +0x1c when copy_type==0. For openimp we store the
         * depth in the ctx and let the kernel pool carry the frame-depth
         * via fs_set_depth. This matches existing imp_framesource.c.
         * T10/T20 (#922): fs_depth_set builds the vendor list (copies in
         * the capture thread, see fs_depth_copy). */
        pthread_mutex_lock(chan_lock);
        __atomic_store_n(&g_fs_ctx[chnNum].frame_depth, depth,
                         __ATOMIC_RELAXED);
        *(int32_t *)(chan + 0x1cc) = depth;
        pthread_mutex_unlock(chan_lock);
#if defined(FS_DEPTH_COPY)
        fs_depth_set(chnNum, depth);    /* #922: the vendor depth list */
#endif
        /* The fd belongs to Enable/DisableChn: check the state and use the
         * fd under g_fs_lock, or the ioctl can land on a closed (or already
         * reused) descriptor. */
#if !defined(PLATFORM_T20) && !defined(PLATFORM_T21)
        FS_LOCK();
        if (fs_chan_get_state(chnNum) == 2 && g_fs_ctx[chnNum].fd >= 0) {
            fs_set_depth(g_fs_ctx[chnNum].fd, depth);
        }
        FS_UNLOCK();
#endif
        /* T20: 0x800456c5 is VIDIOC_DEFAULT_CMD_SET_BANKS (the DMA bank
         * count of the next STREAMON), not a frame depth; libimp 3.12.0's
         * SetFrameDepth issues no ioctl. T21: libimp 1.0.33
         * IMP_FrameSource_SetFrameDepth (0x5d734..0x5dc90) contains no
         * 0x800456c5 (the only use is EnableChn 0x5f814), and tx-isp-t21
         * rejects it ("Unsupported frame-channel ioctl"), so none here. */
        return 0;
    }
}

int IMP_FrameSource_GetFrameDepth(int chnNum, int *depth)
{
    if ((unsigned int)chnNum >= FS_MAX_CHANNELS || depth == NULL) {
        imp_log_fun(6, IMP_Log_Get_Option(), 2, "Framesource",
            "/home/user/git/proj/sdk-lv3/src/imp/framesource/framesource_tseries.c",
            0x5bd, "IMP_FrameSource_GetFrameDepth",
            "%s(): Invalid chnNum %d\n", "IMP_FrameSource_GetFrameDepth",
            chnNum, &_gp);
        return -1;
    }
    if (gFrameSource == NULL) return -1;
    *depth = *(int32_t *)(fs_channel_base(chnNum) + 0x1cc);
    return 0;
}

int IMP_FrameSource_CreateChn(int chnNum, IMPFSChnAttr *chn_attr)
{
    const char *tag = "IMP_FrameSource_CreateChn";
    uint8_t *chan;

    fs_bind_trace("libimp/FSB: CreateChn enter ch=%d attr=%p type=%u size=%dx%d fmt=0x%x ra=%p\n",
                  chnNum, chn_attr,
                  chn_attr ? (unsigned)chn_attr->type : 0u,
                  chn_attr ? chn_attr->picWidth : -1,
                  chn_attr ? chn_attr->picHeight : -1,
                  chn_attr ? (unsigned)chn_attr->pixFmt : 0u,
                  fs_retaddr());

    if (gFrameSource == NULL) {
        if (FrameSourceInit() < 0) {
            return -1;
        }
    }

    /* T31 (CPU id 0xb) size clamp (stock). */
    if (get_cpu_id() == 0xb &&
        (chn_attr && (chn_attr->picWidth >= 0x501 || chn_attr->picHeight >= 0x2d1))) {
        imp_log_fun(6, IMP_Log_Get_Option(), 2, "Framesource",
            "/home/user/git/proj/sdk-lv3/src/imp/framesource/framesource_tseries.c",
            0x5ea, tag,
            "Error: width/height is too large!!!! frame->width = %d, frame->height = %d\n",
            chn_attr->picWidth, chn_attr->picHeight);
        return -1;
    }
    if ((unsigned int)chnNum >= FS_MAX_CHANNELS) {
        imp_log_fun(6, IMP_Log_Get_Option(), 2, "Framesource",
            "/home/user/git/proj/sdk-lv3/src/imp/framesource/framesource_tseries.c",
            0x5ef, tag, "Invalid channel num%d\n", chnNum);
        return -1;
    }
    if (chn_attr == NULL) {
        imp_log_fun(6, IMP_Log_Get_Option(), 2, "Framesource",
            "/home/user/git/proj/sdk-lv3/src/imp/framesource/framesource_tseries.c",
            0x5f4, tag, "chnNum=%d, chnAttr is NULL\n", chnNum);
        return -1;
    }
    if (chn_attr->pixFmt != PIX_FMT_RAW && (chn_attr->picWidth & 0xf) != 0) {
        imp_log_fun(6, IMP_Log_Get_Option(), 2, "Framesource",
            "/home/user/git/proj/sdk-lv3/src/imp/framesource/framesource_tseries.c",
            0x5f9, tag,
            "chnNum=%d, chnAttr->picWidth should be align to 16\n", chnNum);
        return -1;
    }
#if defined(PLATFORM_T21) || defined(PLATFORM_T23)
    if (fs_check_attr(chnNum, chn_attr, tag) != 0)
        return -1;
#endif
    if (chnNum == 0 && chn_attr->type != FS_PHY_CHANNEL) {
        imp_log_fun(6, IMP_Log_Get_Option(), 2, "Framesource",
            "/home/user/git/proj/sdk-lv3/src/imp/framesource/framesource_tseries.c",
            0x5fe, tag,
            "chnNum=%d type=%d must be set to FS_PHY_CHANNEL(%d)\n",
            0, chn_attr->type, 0);
        return -1;
    }

    FS_LOCK();
    chan = fs_channel_base(chnNum);

    /* A channel that exists keeps its attributes (vendor: T20 3.12.0 0x65f8c,
     * T21 1.0.33 0x5de10, T31 1.1.6 0x9e19c return 0 without a copy). */
    if (*(int32_t *)(chan + 0x1c) == 0) {
        /* First-time create: initialize pthread primitives at +0x208, +0x1d8,
         * +0x278 and copy the attr block (0x50 bytes at +0x20). */
        pthread_mutex_init((pthread_mutex_t *)(chan + 0x208), NULL);
        pthread_cond_init((pthread_cond_t *)(chan + 0x1d8), NULL);
        pthread_cond_init((pthread_cond_t *)(chan + 0x278), NULL);
        sem_init(&g_fs_ctx[chnNum].ready_sem, 0, 0);
        /* No device yet. Only here: a CreateChn on an enabled channel must
         * not drop the fd DisableChn has to stop and close. */
        g_fs_ctx[chnNum].fd = -1;
        /* libimp CreateChn: no delay FIFO */
        g_fs_ctx[chnNum].max_delay = 0;
        g_fs_ctx[chnNum].delay = 0;
        memset(&g_fs_ctx[chnNum].fifo, 0, sizeof(g_fs_ctx[chnNum].fifo));

        IMP_FrameSource_SetFrameDepth(chnNum, 0);
        IMP_FrameSource_SetFrameDepthCopyType(chnNum, 0);

        {
            char name[0x20];
            void *module_self = *(void **)((char *)gFrameSource);
            snprintf(name, sizeof(name), "%s-%d", "Framesource", chnNum);

            /* create_group assigns g_modules[0][chnNum]. */
            {
                Subject *sub = create_group(0, chnNum, name,
                                            (void *)on_framesource_group_data_update);
                if (sub != NULL) {
                    *(void **)sub = module_self;
                    *(int32_t *)((char *)sub + 0xc) = 3;
                    g_fs_ctx[chnNum].subject = sub;
                }
            }

            {
                Module *m = g_modules[0][chnNum];
                if (m != NULL) {
                    /* system_bind validates outputID against module+0x134.
                     * FrameSource exposes exactly one output per channel. */
                    *(uint32_t *)((char *)m + 0x134) = 1;
                    *(void **)((char *)m + 0x138) = NULL;
                    *(void **)((char *)m + 0x40) = (void *)framesource_bind;
                    *(void **)((char *)m + 0x44) = (void *)framesource_unbind;
                    fs_bind_trace("libimp/FSB: createchn set-bind ch=%d module=%p outcnt=%u bind=%p unbind=%p\n",
                                  chnNum, m, *(uint32_t *)((char *)m + 0x134),
                                  framesource_bind, framesource_unbind);
                } else {
                    fs_bind_trace("libimp/FSB: createchn missing-module ch=%d subject=%p self=%p\n",
                                  chnNum, g_fs_ctx[chnNum].subject, module_self);
                }
            }

            memcpy(chan + 0x20, chn_attr, sizeof(IMPFSChnAttr));
            memcpy(&g_fs_ctx[chnNum].attr, chn_attr, sizeof(IMPFSChnAttr));
            memset(chan + 0x258, 0, 0x18);
            *(int32_t *)(chan + 0x1c) = 1;
            *(int32_t *)((char *)gFrameSource + 0x14) += 1;
        }
    }

    if (*(int32_t *)(chan + 0x58) == 1) {
        /* libimp: CreateChn of an ext channel resets its source to ch0 */
        *(int32_t *)(chan + 0x240) = 0;
        g_fs_ctx[chnNum].source_chn = 0;
    }

    {
        struct stat st;
        *(int32_t *)(chan + 0x2ec) = (stat("/tmp/dumpFrameTime", &st) == 0) ? 1 : 0;
    }

#if defined(PLATFORM_T23)
    /* vendor 1.3.0 CreateChn: channels 0/3/6 ask the IVDC direct mode
     * (openimp_t23_ivdc.c) */
    if (OpenIMP_T23_IvdcCreateChn(chnNum) != 0) {
        FS_UNLOCK();
        return -1;
    }
#endif
    g_fs_ctx[chnNum].created = 1;
    FS_UNLOCK();
    return 0;
}

/* Software 90/270 rotation of a FrameSource channel: T31 (vendor
 * SetChnRotate), the T20/T21 userspace (T10, T20, T21), T23 and T30
 * (OpenIMP only: the vendor T20/T21/T23/T30 libimp has no rotation, the
 * T30 has no rotate hardware, audit of IPU/MSCA/Helix in #212). */
#if defined(PLATFORM_T31) || defined(PLATFORM_T21) || defined(PLATFORM_T23) || defined(PLATFORM_T30)
#define FS_SW_ROTATE 1
#endif

#if defined(FS_SW_ROTATE)
static void fs_rotate_release(int chn);
#endif

#if defined(PLATFORM_T30)
static void fs_cpy_trim(int chnNum);    /* compact GetFrame buffers, below */
#endif

/* IMP_System_Bind asks whether the channel exists (core/openimp_cell.h) */
int OpenIMP_FS_ChannelCreated(int channel);
int OpenIMP_FS_ChannelCreated(int channel)
{
    return (unsigned int)channel < FS_MAX_CHANNELS && gFrameSource != NULL &&
           fs_chan_get_state(channel) != 0;
}

int IMP_FrameSource_DestroyChn(int chnNum)
{
    const char *tag = "IMP_FrameSource_DestroyChn";

    if ((unsigned int)chnNum >= FS_MAX_CHANNELS) {
        imp_log_fun(6, IMP_Log_Get_Option(), 2, "Framesource",
            "/home/user/git/proj/sdk-lv3/src/imp/framesource/framesource_tseries.c",
            0x613, tag, "%s(): Invalid chnNum %d\n", tag, chnNum);
        return -1;
    }
    if (gFrameSource == NULL) return 0;

    FS_LOCK();

    if (fs_chan_get_state(chnNum) == 2) {
        imp_log_fun(6, IMP_Log_Get_Option(), 2, "Framesource",
            "/home/user/git/proj/sdk-lv3/src/imp/framesource/framesource_tseries.c",
            0x622, tag,
            "%s(): channel %d is busy, please disable it firstly\n",
            tag, chnNum);
        FS_UNLOCK();
        return -1;
    }
    if (fs_chan_get_state(chnNum) == 0) {
        /* vendor: a channel that was never created (or is already
         * destroyed) is a successful no-op */
        FS_UNLOCK();
        return 0;
    }

    if (g_fs_ctx[chnNum].subject != NULL) {
        destroy_group(g_fs_ctx[chnNum].subject, 0);
        g_fs_ctx[chnNum].subject = NULL;
    }

    fs_chan_set_state(chnNum, 0);
    VBMReleaseParked(chnNum);
#if defined(PLATFORM_T30)
    fs_cpy_trim(chnNum);
#endif
#if defined(FS_DEPTH_COPY)
    fs_depth_set(chnNum, 0);    /* vendor DestroyChn: SetFrameDepth(chn, 0) */
#endif
    *(int32_t *)((char *)gFrameSource + 0x14) -= 1;
#if defined(PLATFORM_T23)
    OpenIMP_T23_IvdcDestroyChn(chnNum);
#endif
    g_fs_ctx[chnNum].created = 0;
    FS_FLAG_STORE(g_fs_ctx[chnNum].running, 0);
#if defined(FS_SW_ROTATE)
    fs_rotate_release(chnNum);
#endif
    FS_UNLOCK();
    return 0;
}

/*
 * Delay FIFO (src/vbm_delay.h).  libimp (T31 1.1.6): SetMaxDelay between
 * CreateChn and EnableChn, 0..100 frames; EnableChn then makes the pool
 * nrVBs + maxdelay buffers and the capture holds the newest `delay`
 * frames before the channel's readers get them; SetDelay (0..maxdelay,
 * also while running) and GetTimedFrame use it.  OpenIMP's VBM pool has
 * at most 32 buffers, so nrVBs + maxdelay must fit (checked at EnableChn).
 * The default (0) changes nothing.
 */
#define FS_MAX_DELAY_LIBIMP 100
#define FS_MAX_DELAY_VBM    (VBM_DELAY_MAX_FRAMES - 1)

int IMP_FrameSource_SetMaxDelay(int chnNum, int max_delay)
{
    if (chnNum < 0 || chnNum >= FS_MAX_CHANNELS) return -1;
    if (max_delay < 0 || max_delay > FS_MAX_DELAY_LIBIMP) {
        IMP_LOG_LIMITED(LOG_ERR, "Framesource",
                        "SetMaxDelay(%d): %d out of 0..%d", chnNum, max_delay,
                        FS_MAX_DELAY_LIBIMP);
        return -1;
    }
    if (max_delay > FS_MAX_DELAY_VBM) {
        IMP_LOG_LIMITED(LOG_ERR, "Framesource",
                        "SetMaxDelay(%d): %d frames, OpenIMP holds at most %d",
                        chnNum, max_delay, FS_MAX_DELAY_VBM);
        return -1;
    }
    FS_LOCK();
    if (fs_chan_get_state(chnNum) != 1) {
        FS_UNLOCK();
        IMP_LOG_LIMITED(LOG_ERR, "Framesource",
                        "SetMaxDelay(%d): only between CreateChn and EnableChn",
                        chnNum);
        return -1;
    }
    g_fs_ctx[chnNum].max_delay = max_delay;
    if (g_fs_ctx[chnNum].delay > max_delay)
        g_fs_ctx[chnNum].delay = max_delay;
    FS_UNLOCK();
    return 0;
}

int IMP_FrameSource_GetMaxDelay(int chnNum, int *max_delay)
{
    if (chnNum < 0 || chnNum >= FS_MAX_CHANNELS || !max_delay) return -1;
    FS_LOCK();
    if (fs_chan_get_state(chnNum) == 0) {
        FS_UNLOCK();
        return -1;
    }
    *max_delay = g_fs_ctx[chnNum].max_delay;
    FS_UNLOCK();
    return 0;
}

int IMP_FrameSource_SetDelay(int chnNum, int delay)
{
    int state;

    if (chnNum < 0 || chnNum >= FS_MAX_CHANNELS) return -1;
    if (delay < 0 || delay > FS_MAX_DELAY_LIBIMP) return -1;
    FS_LOCK();
    state = fs_chan_get_state(chnNum);
    if (state == 0 || delay > g_fs_ctx[chnNum].max_delay) {
        FS_UNLOCK();
        IMP_LOG_LIMITED(LOG_ERR, "Framesource",
                        "SetDelay(%d): %d frames needs a created channel and "
                        "SetMaxDelay >= it (max %d)", chnNum, delay,
                        g_fs_ctx[chnNum].max_delay);
        return -1;
    }
    if (state == 2 && g_fs_ctx[chnNum].max_delay > 0 &&
        VBMDelaySetDelay(chnNum, delay) != 0) {
        FS_UNLOCK();
        return -1;
    }
    g_fs_ctx[chnNum].delay = delay;
    FS_UNLOCK();
    return 0;
}

int IMP_FrameSource_GetDelay(int chnNum, int *delay)
{
    if (chnNum < 0 || chnNum >= FS_MAX_CHANNELS || !delay) return -1;
    FS_LOCK();
    if (fs_chan_get_state(chnNum) == 0) {
        FS_UNLOCK();
        return -1;
    }
    *delay = g_fs_ctx[chnNum].delay;
    FS_UNLOCK();
    return 0;
}

/* libimp: SetMaxDelay(maxdepth), then delay = maxdepth and the type are
 * stored.  FIFO_DATA_PRIORITY (readers get each frame at once while it is
 * also kept for GetTimedFrame) needs shared capture buffers OpenIMP does
 * not have: refused when it would take effect (maxdepth > 0). */
int IMP_FrameSource_SetChnFifoAttr(int chnNum, IMPFSChnFifoAttr *attr)
{
    int state;

    if (chnNum < 0 || chnNum >= FS_MAX_CHANNELS || attr == NULL) return -1;
    FS_LOCK();
    state = fs_chan_get_state(chnNum);
    FS_UNLOCK();
    fs_trace("libimp/FS: SetChnFifoAttr ch=%d state=%d maxdepth=%d type=%d\n",
             chnNum, state, attr->maxdepth, (int)attr->type);
    if (state != 1 && state != 2)
        return -1;
    if (attr->maxdepth > 0 && attr->type != FIFO_CACHE_PRIORITY) {
        IMP_LOG_LIMITED(LOG_ERR, "Framesource",
                        "SetChnFifoAttr(%d): only FIFO_CACHE_PRIORITY is "
                        "supported (type %d)", chnNum, (int)attr->type);
        return -1;
    }
    /* No FIFO asked for (prudynt and raptor set maxdepth 0): nothing to
     * change, at any state, as before. */
    if (attr->maxdepth <= 0) {
        if (attr->maxdepth < 0)
            return -1;
        FS_LOCK();
        if (state == 1) {
            g_fs_ctx[chnNum].max_delay = 0;
            g_fs_ctx[chnNum].delay = 0;
        }
        g_fs_ctx[chnNum].fifo = *attr;
        FS_UNLOCK();
        return 0;
    }
    if (IMP_FrameSource_SetMaxDelay(chnNum, attr->maxdepth) != 0)
        return -1;
    FS_LOCK();
    g_fs_ctx[chnNum].delay = g_fs_ctx[chnNum].max_delay;
    g_fs_ctx[chnNum].fifo = *attr;
    FS_UNLOCK();
    return 0;
}

int IMP_FrameSource_GetChnFifoAttr(int chnNum, IMPFSChnFifoAttr *attr)
{
    if (chnNum < 0 || chnNum >= FS_MAX_CHANNELS || attr == NULL) return -1;
    FS_LOCK();
    if (fs_chan_get_state(chnNum) == 0) {
        FS_UNLOCK();
        return -1;
    }
    *attr = g_fs_ctx[chnNum].fifo;
    FS_UNLOCK();
    return 0;
}

int IMP_FrameSource_CloseNCUInfo(void)
{
    extern void *VBMGetInstance(void);
    void *vbm = VBMGetInstance();
    if (vbm == NULL) return -1;
    *(int32_t *)((uint8_t *)vbm + 0x14) = 1;
    return 0;
}

/* Bind/unbind callbacks registered on the module (offsets +0x40/+0x44). */
static int framesource_bind(void *src_module, void *dst_module, void *output_ptr)
{
    Module *src;
    Module *dst;
    Module **slot_module;
    void **slot_frame;
    int chn;
    int i;

    if (src_module == NULL || dst_module == NULL) {
        fs_bind_trace("libimp/FSB: bind src=%p dst=%p outptr=%p invalid\n",
                      src_module, dst_module, output_ptr);
        return -1;
    }

    src = (Module *)src_module;
    dst = (Module *)dst_module;
    chn = src->channel;
    fs_bind_trace("libimp/FSB: bind src=%p dst=%p outptr=%p\n",
                  src_module, dst_module, output_ptr);

    /* The ported core/module.c observer path uses the raw vendor slot
     * array at +0x14/+0x18 and observer count at +0x3c.  Do not recurse
     * back through add_observer_to_module(); that routes through the
     * module's bind vtable again and never populates the slots that
     * notify_observers() actually scans. */
    slot_module = (Module **)((char *)src + 0x14);
    slot_frame = (void **)((char *)src + 0x18);

    for (i = 0; i < 5; i++) {
        if (*slot_module == dst) {
            *slot_frame = output_ptr;
            *(Module **)((char *)dst + 0x10) = src;
            fs_bind_trace("libimp/FSB: bind refresh src=%p dst=%p slot=%d outptr=%p count=%d\n",
                          src, dst, i, output_ptr,
                          *(int32_t *)((char *)src + 0x3c));
            return 0;
        }

        if (*slot_module == NULL) {
            *slot_module = dst;
            *slot_frame = output_ptr;
            *(int32_t *)((char *)src + 0x3c) += 1;
            *(Module **)((char *)dst + 0x10) = src;
            fs_bind_trace("libimp/FSB: bind success src=%p dst=%p slot=%d outptr=%p count=%d\n",
                          src, dst, i, output_ptr,
                          *(int32_t *)((char *)src + 0x3c));
            if (chn >= 0 &&
                chn < FS_MAX_CHANNELS &&
                g_fs_ctx[chn].created &&
                g_fs_ctx[chn].attr.type == FS_PHY_CHANNEL &&
                fs_chan_get_state(chn) == 1) {
                fs_bind_trace("libimp/FSB: bind ready ch=%d dst=%s state=%d defer-enable-until-StartRecvPic\n",
                              chn, dst->name, fs_chan_get_state(chn));
            }
            return 0;
        }

        slot_module = (Module **)((char *)slot_module + 8);
        slot_frame = (void **)((char *)slot_frame + 8);
    }

    fs_bind_trace("libimp/FSB: bind src=%p dst=%p outptr=%p full count=%d\n",
                  src, dst, output_ptr, *(int32_t *)((char *)src + 0x3c));
    return -1;
}

static int framesource_unbind(void *src_module, void *dst_module, void *output_ptr)
{
    (void)output_ptr;
    if (src_module == NULL || dst_module == NULL) return -1;
    return remove_observer_from_module(src_module, dst_module);
}

static void fs_stop_worker(int chn, FsChnCtx *ctx);
static void fs_close_chn_fd(int chn, FsChnCtx *ctx);

/* the picture the ISP writes for this channel, before any rotation in the
 * library: the frame of the ISP mask coordinates (src/isp/openimp_isp_mask.h) */
int OpenIMP_FS_IspOutputSize(int chn, uint32_t *w, uint32_t *h);
int OpenIMP_FS_IspOutputSize(int chn, uint32_t *w, uint32_t *h)
{
    const IMPFSChnAttr *a;

    if (chn < 0 || chn >= FS_MAX_CHANNELS || gFrameSource == NULL || fs_chan_get_state(chn) < 1)
        return -1;
    a = &g_fs_ctx[chn].attr;
    FS_ISP_OUTPUT_SIZE(a, w, h);
    return 0;
}

extern void OpenIMP_ISP_MaskChannelOn(int chn) __attribute__((weak));

#if defined(PLATFORM_T31)
/* #2488: what the driver made of the format; known from SET_FMT until the
 * channel is closed.  The tuning side reads it without g_fs_lock. */
static struct fs_isp_window g_fs_isp_win[3];
static pthread_mutex_t g_fs_isp_win_lock = PTHREAD_MUTEX_INITIALIZER;

static void fs_isp_window_store(int chn, const fs_format_t *f)
{
    struct fs_isp_window w = { 0 };

    if (chn < 0 || chn > 2)
        return;
    if (f) {
        const int pic[2] = { f->width, f->height }, scl[2] = { f->scaler_outwidth, f->scaler_outheight };
        const int org[2] = { f->crop_x, f->crop_y }, crop[2] = { f->crop_width, f->crop_height };

        fs_isp_window_set(&w, pic, f->scaler_enable != 0, scl, f->crop_enable != 0, org, crop);
    }
    pthread_mutex_lock(&g_fs_isp_win_lock);
    g_fs_isp_win[chn] = w;
    pthread_mutex_unlock(&g_fs_isp_win_lock);
}

void OpenIMP_FS_IspWindow(int chn, struct fs_isp_window *w);
void OpenIMP_FS_IspWindow(int chn, struct fs_isp_window *w)
{
    memset(w, 0, sizeof(*w));
    if (chn < 0 || chn > 2)
        return;
    pthread_mutex_lock(&g_fs_isp_win_lock);
    *w = g_fs_isp_win[chn];
    pthread_mutex_unlock(&g_fs_isp_win_lock);
}

/* IMP_ISP_Tuning_SetAutoZoom: same picture size, another crop */
void OpenIMP_FS_IspWindowZoom(int chn, int crop_on, int left, int top);
void OpenIMP_FS_IspWindowZoom(int chn, int crop_on, int left, int top)
{
    struct fs_isp_window *w;

    if (chn < 0 || chn > 2)
        return;
    pthread_mutex_lock(&g_fs_isp_win_lock);
    w = &g_fs_isp_win[chn];
    if (w->known)
        fs_isp_window_zoom(w, crop_on, left, top);
    pthread_mutex_unlock(&g_fs_isp_win_lock);
}
#endif

int IMP_FrameSource_EnableChn(int chnNum)
{
    FsChnCtx *ctx;
    uint8_t *chan;
    fs_format_t fmt;
    uint8_t vbm_fmt[0xd0];
    int kernel_sizeimage;
    int requested_bufcnt;
    int bufcnt;
    int vbm_count;
    int delay_max;
    int queued_ok;
    int initial_queued_ok;
    int frame_depth;

    if (chnNum < 0 || chnNum >= FS_MAX_CHANNELS) {
        IMP_LOG_LIMITED(LOG_ERR, "Framesource",
                        "EnableChn: invalid chnNum %d", chnNum);
        return -1;
    }
    if (gFrameSource == NULL) {
        IMP_LOG_LIMITED(LOG_ERR, "Framesource",
                        "EnableChn(%d): FrameSource is not initialised "
                        "(IMP_System_Init / CreateChn first)", chnNum);
        return -1;
    }

    fs_bind_trace("libimp/FSB: EnableChn enter ch=%d gFrameSource=%p ra=%p\n",
                  chnNum, gFrameSource, fs_retaddr());
#if !defined(PLATFORM_T31)      /* T31: after SET_FMT */
    /* ISP masks set before the picture size was known, or for another size (#2453) */
    if (OpenIMP_ISP_MaskChannelOn)
        OpenIMP_ISP_MaskChannelOn(chnNum);
#endif

    FS_LOCK();
    if (fs_chan_get_state(chnNum) == 2) {
        FS_UNLOCK();
        return 0;
    }
    if (fs_chan_get_state(chnNum) != 1) {
        FS_UNLOCK();
        IMP_LOG_LIMITED(LOG_ERR, "Framesource",
                        "EnableChn(%d): channel was not created "
                        "(CreateChn first)", chnNum);
        return -1;
    }

    ctx = &g_fs_ctx[chnNum];
    chan = fs_channel_base(chnNum);
    /* SetFrameDepth stores it under the channel lock, not g_fs_lock */
    frame_depth = __atomic_load_n(&ctx->frame_depth, __ATOMIC_RELAXED);
#if defined(FS_EXT_SW)
    if (ctx->attr.type == FS_EXT_CHANNEL) {
        int rc = fs_enable_ext_chn(chnNum, ctx);

        FS_UNLOCK();
        return rc;
    }
#endif
    fs_trace("libimp/FS: enable start ch=%d state=%d ctx=%p fd=%d attr=%dx%d fmt=0x%x nrVBs=%d depth=%d\n",
             chnNum, fs_chan_get_state(chnNum), ctx, ctx->fd,
             ctx->attr.picWidth, ctx->attr.picHeight, ctx->attr.pixFmt,
             ctx->attr.nrVBs, frame_depth);

    if (ctx->fd < 0) {
        ctx->fd = fs_open_device(chnNum);
        if (ctx->fd < 0) {
            fs_trace("libimp/FS: enable open-fail ch=%d\n", chnNum);
            FS_UNLOCK();
            IMP_LOG_LIMITED(LOG_ERR, "Framesource",
                            "EnableChn(%d): cannot open the frame device "
                            "(ISP driver not loaded or sensor not enabled?)",
                            chnNum);
            return -1;
        }
        fs_trace("libimp/FS: enable open-ok ch=%d fd=%d\n", chnNum, ctx->fd);
    }

#if defined(PLATFORM_T23)
    /* vendor 1.3.0 EnableChn: channel 0 in IVDC direct mode hands the DDR
     * ring to the driver (GET_MEM_LINE, alloc, SET_PADDR) before SET_FMT */
    if (OpenIMP_T23_IvdcEnableChn(chnNum, ctx->attr.picWidth,
                                  ctx->attr.picHeight) != 0) {
        fs_close_chn_fd(chnNum, ctx);
        FS_UNLOCK();
        return -1;
    }
#endif
    memset(&fmt, 0, sizeof(fmt));
    fmt.type = 1;
    fmt.width = ctx->attr.picWidth;
    fmt.height = ctx->attr.picHeight;
    fmt.pixelformat = ctx->attr.pixFmt;
    fmt.colorspace = 8;
    fmt.fps_num = 1;
    fmt.crop_enable = ctx->attr.crop.enable;
    fmt.crop_x = ctx->attr.crop.left;
    fmt.crop_y = ctx->attr.crop.top;
    fmt.crop_width = ctx->attr.crop.width;
    fmt.crop_height = ctx->attr.crop.height;
    fmt.scaler_enable = ctx->attr.scaler.enable;
    fmt.scaler_outwidth = ctx->attr.scaler.outwidth;
    fmt.scaler_outheight = ctx->attr.scaler.outheight;
#if defined(PLATFORM_T31) || defined(PLATFORM_T23)
    fmt.fcrop_enable = ctx->attr.fcrop.enable;      /* #2313 */
    fmt.fcrop_x = ctx->attr.fcrop.left;
    fmt.fcrop_y = ctx->attr.fcrop.top;
    fmt.fcrop_width = ctx->attr.fcrop.width;
    fmt.fcrop_height = ctx->attr.fcrop.height;
#endif

    if (fs_set_format(ctx->fd, &fmt) < 0) {
        fs_trace("libimp/FS: enable set-format-fail ch=%d fd=%d\n", chnNum, ctx->fd);
        IMP_LOG_LIMITED(LOG_ERR, "Framesource", "EnableChn(%d): set format failed", chnNum);
        fs_close_chn_fd(chnNum, ctx);
        FS_UNLOCK();
        return -1;
    }
    fs_trace("libimp/FS: enable set-format-ok ch=%d fd=%d sizeimage=%d\n",
             chnNum, ctx->fd, fmt.sizeimage);
    kernel_sizeimage = fmt.sizeimage;
#if defined(PLATFORM_T31)
    /* ISP masks (#2453, #2488): their place depends on the crop the driver
     * took, and it turns them in the frame of its last format */
    fs_isp_window_store(chnNum, &fmt);
    if (OpenIMP_ISP_MaskChannelOn)
        OpenIMP_ISP_MaskChannelOn(chnNum);
#endif

    memset(vbm_fmt, 0, sizeof(vbm_fmt));
    memcpy(vbm_fmt + 0x00, &ctx->attr.picWidth, sizeof(int));
    memcpy(vbm_fmt + 0x04, &ctx->attr.picHeight, sizeof(int));
    memcpy(vbm_fmt + 0x08, &ctx->attr.pixFmt, sizeof(int));
    memcpy(vbm_fmt + 0x0c, &kernel_sizeimage, sizeof(int));
    vbm_count = ctx->attr.nrVBs;
    /*
     * Preserve the application/OEM buffer count.  On the stock T31 frame
     * channel the 640x360 pipeline requests and queues exactly two 0x56400
     * USERPTR buffers.  Forcing a third slot makes the remote ISP DMA into
     * memory beyond the supported address table and corrupts the allocator's
     * next object (the encoder settings block).
     */
    if (vbm_count < 1) vbm_count = 1;
    /* Delay FIFO: libimp adds maxdelay buffers for the held frames. Only
     * with SetMaxDelay > 0, so the pool shape above is unchanged without. */
    delay_max = ctx->max_delay;
    if (delay_max > 0 && vbm_count + delay_max > VBM_DELAY_MAX_FRAMES) {
        fs_close_chn_fd(chnNum, ctx);
        FS_UNLOCK();
        IMP_LOG_LIMITED(LOG_ERR, "Framesource",
                        "EnableChn(%d): nrVBs %d + maxdelay %d exceed %d buffers",
                        chnNum, vbm_count, delay_max, VBM_DELAY_MAX_FRAMES);
        return -1;
    }
    if (delay_max > 0)
        vbm_count += delay_max;
    memcpy(vbm_fmt + 0x34, &vbm_count, sizeof(int));

    if (VBMCreatePool(chnNum, vbm_fmt, g_fs_vbm_ops, gFrameSource) < 0) {
        fs_trace("libimp/FS: enable VBMCreatePool-fail ch=%d\n", chnNum);
        IMP_LOG_LIMITED(LOG_ERR, "Framesource", "EnableChn(%d): cannot create the frame pool (rmem exhausted?)", chnNum);
        fs_close_chn_fd(chnNum, ctx);
        FS_UNLOCK();
        return -1;
    }

    if (VBMDelayConfigure(chnNum, delay_max > 0 ? delay_max : 0,
                          delay_max > 0 ? ctx->delay : 0) != 0) {
        VBMDestroyPool(chnNum);
        fs_close_chn_fd(chnNum, ctx);
        FS_UNLOCK();
        return -1;
    }

#if defined(PLATFORM_T20)
    /* tx-isp-t20 takes REQBUFS' count as the number of DMA banks it cycles
     * through (vdev->reqbufs -> chan->usingbanks at STREAMON), and the bank
     * ring stalls on the first bank without a buffer.  VBMFillPool queues
     * exactly vbm_count buffers, so asking for more (nrVBs + frame depth)
     * left banks that never got one: the channel delivered nrVBs frames and
     * then nothing (GetFrame -1 for every app that calls SetFrameDepth;
     * timps binds the encoder and never sets a depth, so it was unaffected).
     * The frame depth is a userspace queue in libimp, not driver buffers. */
    requested_bufcnt = vbm_count;
#else
    requested_bufcnt = vbm_count + (frame_depth > 0 ? frame_depth : 0);
#endif
    bufcnt = fs_set_buffer_count(ctx->fd, requested_bufcnt);
    if (bufcnt < 0) {
        fs_trace("libimp/FS: enable set-bufcnt-fail ch=%d req=%d\n", chnNum, requested_bufcnt);
        IMP_LOG_LIMITED(LOG_ERR, "Framesource", "EnableChn(%d): cannot set the buffer count", chnNum);
        VBMDestroyPool(chnNum);
        fs_close_chn_fd(chnNum, ctx);
        FS_UNLOCK();
        return -1;
    }
    fs_trace("libimp/FS: enable set-bufcnt-ok ch=%d req=%d got=%d\n",
             chnNum, requested_bufcnt, bufcnt);

    *(int32_t *)(chan + 0x1c4) = ctx->fd;

    /* T21 folds the bank-count event into REQBUFS and has no 0x800456c5
     * command.  Later frame-channel ABIs issue the extra bank/depth ioctl.
     * Use nrVBs because it matches the pool shape configured above. */
#if defined(PLATFORM_T20)
    /* libimp 3.12.0 (T20) EnableChn: REQBUFS(nrVBs + maxdelay), then with
     * a delay FIFO (maxdelay > 0) SET_BANKS(nrVBs).  The driver cycles
     * through REQBUFS-many DMA banks and stops on a bank without a buffer
     * until that bank gets one back; the FIFO keeps `delay` buffers until
     * the next frame arrives, so with every buffer a bank the channel
     * stalled for good after maxdelay + 1 frames. */
    if (delay_max > 0) {
        int banks = ctx->attr.nrVBs < 1 ? 1 : ctx->attr.nrVBs;

        if (fs_set_depth(ctx->fd, banks) < 0) {
            IMP_LOG_LIMITED(LOG_ERR, "Framesource",
                            "EnableChn(%d): cannot set the bank count %d",
                            chnNum, banks);
            VBMDestroyPool(chnNum);
            fs_close_chn_fd(chnNum, ctx);
            FS_UNLOCK();
            return -1;
        }
    }
    fs_trace("libimp/FS: enable banks ch=%d fd=%d buffers=%d delay=%d\n",
             chnNum, ctx->fd, vbm_count, delay_max);
#elif defined(PLATFORM_T21)
    fs_trace("libimp/FS: enable set-banks-via-reqbufs ch=%d fd=%d banks=%d depth=%d\n",
             chnNum, ctx->fd, vbm_count, frame_depth);
#else
    {
        int banks = ctx->attr.nrVBs;
        if (banks < 1) {
            banks = 1;
        }
        if (fs_set_depth(ctx->fd, banks) < 0) {
            fs_trace("libimp/FS: enable set-banks-fail ch=%d fd=%d banks=%d depth=%d\n",
                     chnNum, ctx->fd, banks, frame_depth);
            IMP_LOG_LIMITED(LOG_ERR, "Framesource", "EnableChn(%d): cannot set the bank count", chnNum);
            VBMFlushFrame(chnNum);
            fs_close_chn_fd(chnNum, ctx);
            VBMDestroyPool(chnNum);
            FS_FLAG_STORE(ctx->running, 0);
            FS_UNLOCK();
            return -1;
        }
        fs_trace("libimp/FS: enable set-banks-ok ch=%d fd=%d banks=%d depth=%d\n",
                 chnNum, ctx->fd, banks, frame_depth);
    }
#endif

    queued_ok = VBMFillPool(chnNum);
    if (queued_ok < 0) {
        fs_trace("libimp/FS: enable VBMFillPool-fail ch=%d\n", chnNum);
        IMP_LOG_LIMITED(LOG_ERR, "Framesource", "EnableChn(%d): cannot queue the frame buffers", chnNum);
        fs_close_chn_fd(chnNum, ctx);
        VBMDestroyPool(chnNum);
        FS_UNLOCK();
        return -1;
    }
    initial_queued_ok = queued_ok;
    fs_trace("libimp/FS: enable fill-pool-ok ch=%d queued_ok=%d\n", chnNum, queued_ok);

    FS_FLAG_STORE(ctx->running, 1);

    {
        static int chn_id_storage[FS_MAX_CHANNELS];
        chn_id_storage[chnNum] = chnNum;
        FS_FLAG_STORE(g_fs_thread_entered[chnNum], 0);
        FS_FLAG_STORE(g_fs_thread_enabled_seen[chnNum], 0);
        FS_FLAG_STORE(g_fs_thread_exited[chnNum], 0);
        if (pthread_create(&ctx->thread, NULL, frame_pooling_thread,
                           &chn_id_storage[chnNum]) != 0) {
            fs_trace("libimp/FS: enable pthread-create-fail ch=%d fd=%d\n", chnNum, ctx->fd);
            IMP_LOG_LIMITED(LOG_ERR, "Framesource", "EnableChn(%d): cannot start the capture thread", chnNum);
            ctx->thread = 0;
            FS_FLAG_STORE(ctx->running, 0);
            fs_stream_off(ctx->fd);
            VBMFlushFrame(chnNum);
            fs_close_chn_fd(chnNum, ctx);
            VBMDestroyPool(chnNum);
            fs_chan_set_state(chnNum, 1);
            FS_UNLOCK();
            return -1;
        }
        fs_trace("libimp/FS: enable pthread-create-ok ch=%d tid=%p arg=%p\n",
                 chnNum, (void *)ctx->thread, &chn_id_storage[chnNum]);
        fs_trace("libimp/FS: enable thread-probe ch=%d entered=%d kill0=%d errno=%d\n",
                 chnNum, FS_FLAG_LOAD(g_fs_thread_entered[chnNum]), pthread_kill(ctx->thread, 0), errno);
    }

    fs_trace("libimp/FS: enable thread-ready-skip ch=%d fd=%d\n", chnNum, ctx->fd);

    ISP_EnsureLinkStreamOn(0);

    if (fs_stream_on(ctx->fd) < 0) {
        fs_trace("libimp/FS: enable stream-on-fail ch=%d fd=%d\n", chnNum, ctx->fd);
        IMP_LOG_LIMITED(LOG_ERR, "Framesource", "EnableChn(%d): STREAMON failed", chnNum);
        /* The worker waits for the ENABLED state: it leaves at once. */
        FS_FLAG_STORE(ctx->running, 0);
        fs_stop_worker(chnNum, ctx);
        VBMFlushFrame(chnNum);
        fs_close_chn_fd(chnNum, ctx);
        VBMDestroyPool(chnNum);
        fs_chan_set_state(chnNum, 1);
        FS_UNLOCK();
        return -1;
    }
    fs_trace("libimp/FS: enable stream-on-ok ch=%d fd=%d\n", chnNum, ctx->fd);
#if defined(PLATFORM_T31)
    fs_t31_log_isp_driver();
#endif

    /* Only replay the pool if the pre-STREAMON prime queued nothing. Once the
     * driver has already accepted those QBUFs, replaying the same buffers after
     * STREAMON just hits "buffer already in use" and falsely demotes channel 0. */
    if (initial_queued_ok <= 0) {
        queued_ok = VBMFillPool(chnNum);
        fs_trace("libimp/FS: enable post-stream-fill ch=%d queued_ok=%d initial=%d\n",
                 chnNum, queued_ok, initial_queued_ok);
    } else {
        queued_ok = initial_queued_ok;
        fs_trace("libimp/FS: enable post-stream-fill skip ch=%d queued_ok=%d initial=%d\n",
                 chnNum, queued_ok, initial_queued_ok);
    }

    /* Ensure bind/unbind function pointers on the module, before the
     * worker sees ENABLED: from then on it publishes each frame in the
     * output slot at +0x138, which this would clear again. */
    {
        Module *m = g_modules[0][chnNum];
        if (m != NULL) {
            *(uint32_t *)((char *)m + 0x134) = 1;
            *(void **)((char *)m + 0x138) = NULL;
            *(void **)((char *)m + 0x40) = (void *)framesource_bind;
            *(void **)((char *)m + 0x44) = (void *)framesource_unbind;
            fs_bind_trace("libimp/FSB: enable set-bind ch=%d module=%p outcnt=%u bind=%p unbind=%p\n",
                          chnNum, m, *(uint32_t *)((char *)m + 0x134),
                          framesource_bind, framesource_unbind);
        }
    }

    fs_chan_set_state(chnNum, 2);
    fs_trace("libimp/FS: enable state-promote ch=%d state=%d fd=%d\n",
             chnNum, fs_chan_get_state(chnNum), ctx->fd);
    {
        int spins = 0;
        while (spins < 100 && FS_FLAG_LOAD(g_fs_thread_enabled_seen[chnNum]) == 0) {
            usleep(1000);
            spins++;
        }
        fs_trace("libimp/FS: enable worker-sync ch=%d enabled_seen=%d spins=%d\n",
                 chnNum, FS_FLAG_LOAD(g_fs_thread_enabled_seen[chnNum]), spins);
    }

    if (chnNum == 0 && initial_queued_ok <= 0 && queued_ok <= 0) {
        /* The worker already saw ENABLED: stop it as DisableChn does. */
        IMP_LOG_LIMITED(LOG_ERR, "Framesource",
                        "EnableChn(0): no frame buffer could be queued to the ISP driver");
        FS_FLAG_STORE(ctx->running, 0);
        fs_stream_off(ctx->fd);
        fs_stop_worker(chnNum, ctx);
        VBMFlushFrame(chnNum);
        fs_close_chn_fd(chnNum, ctx);
        VBMDestroyPool(chnNum);
        fs_chan_set_state(chnNum, 1);
        FS_UNLOCK();
        return -1;
    }

    fs_trace("libimp/FS: enable done ch=%d state=%d fd=%d\n",
             chnNum, fs_chan_get_state(chnNum), ctx->fd);
    FS_UNLOCK();
    DMA_RmemStreamStarted();
    return 0;
}

/* After STREAMOFF the worker leaves within one select timeout (25 ms) plus
 * the delivery of a frame it had already dequeued. Anything near a second
 * is a genuine hang (a consumer blocking notify, a VBM mutex, ...). */
#define FS_WORKER_STOP_TIMEOUT_MS 1000
/* Open driver only: how often a hung stop says it is still waiting. */
#define FS_WORKER_STOP_REPORT_MS 5000

/* Returns the time waited in ms (wall clock), or -1 if the worker has not
 * left within timeout_ms. */
static int fs_wait_worker_exit(int chn, int timeout_ms)
{
    uint32_t start = fs_now_ms();
    uint32_t waited = 0;
#if defined(PLATFORM_T31) || defined(PLATFORM_T23)
    unsigned int seq = g_fs_step_seq[chn];

    /* The worker stays in its current step at least from now on; every
     * step change seen while waiting moves that point. */
    g_fs_step_seen_ms[chn] = start;
#endif
    while (!FS_FLAG_LOAD(g_fs_thread_exited[chn])) {
        uint32_t now = fs_now_ms();

#if defined(PLATFORM_T31) || defined(PLATFORM_T23)
        if (g_fs_step_seq[chn] != seq) {
            seq = g_fs_step_seq[chn];
            g_fs_step_seen_ms[chn] = now;
        }
#endif
        waited = now - start;
        if (waited >= (uint32_t)timeout_ms)
            return -1;
        usleep(1000);
    }
    return (int)(fs_now_ms() - start);
}

#if defined(PLATFORM_T20)
/* #956: vendor IMP_FrameSource_DisableChn order (cancel + join before
 * STREAMOFF): wait for the worker to leave, and cancel it as soon as it
 * sits in the LISTEN_BUF wait (once; it is cancellable only there).
 * Returns the time waited in ms, or -1 after timeout_ms. */
static int fs_t20_stop_listener(int chn, pthread_t thread, int timeout_ms)
{
    uint32_t start = fs_now_ms();
    int cancelled = 0;

    while (!FS_FLAG_LOAD(g_fs_thread_exited[chn])) {
        if (!cancelled &&
            __atomic_load_n(&g_fs_listen_waiting[chn], __ATOMIC_SEQ_CST)) {
            pthread_cancel(thread);
            cancelled = 1;
        }
        if (fs_now_ms() - start >= (uint32_t)timeout_ms)
            return -1;
        usleep(1000);
    }
    return (int)(fs_now_ms() - start);
}
#endif

/* Stop the pooling worker once running is cleared and STREAMOFF issued
 * (the driver's wake-up edge for a worker in select() or DQBUF): let it
 * leave by itself and cancel only a worker still running after
 * FS_WORKER_STOP_TIMEOUT_MS. A worker cancelled while it delivers a frame
 * can leave a VBM, group or encoder mutex locked. */
static void fs_stop_worker(int chn, FsChnCtx *ctx)
{
    if (ctx->thread == 0)
        return;
    if (fs_wait_worker_exit(chn, FS_WORKER_STOP_TIMEOUT_MS) < 0) {
        IMP_LOG_ERR("Framesource", "chn%d: pooling thread still running %d ms after STREAMOFF; cancelling it",
                    chn, FS_WORKER_STOP_TIMEOUT_MS);
        pthread_cancel(ctx->thread);
    }
    pthread_join(ctx->thread, NULL);
    ctx->thread = 0;
}

/* Unpublish the channel's fd (release_Frame reads it from +0x1c4) before
 * closing it, so a late release cannot QBUF on it or on its reuse; a
 * release that read it just before is let finish first. */
static void fs_close_chn_fd(int chn, FsChnCtx *ctx)
{
    int fd = ctx->fd;

    if (fd < 0)
        return;
#if defined(PLATFORM_T31)
    fs_isp_window_store(chn, NULL);
#endif
    *(int32_t *)(fs_channel_base(chn) + 0x1c4) = -1;
    ctx->fd = -1;
    VBMWaitReleases(chn);
    fs_close_device(fd);
#if defined(PLATFORM_T23)
    /* the IVDC ring after the framechan: the driver stopped using it */
    OpenIMP_T23_IvdcDisableChn(chn);
#endif
}

#if defined(PLATFORM_T31)
/* Stop the stream of every channel still enabled. Called on the way out of
 * the process (destructor, fatal signal handler in core/sys_core.c). The
 * stock tx-isp T31 DQBUF sleeps in wait_event_interruptible() regardless
 * of O_NONBLOCK and, once a signal is pending while the channel streams,
 * loops on -ERESTARTSYS without ever returning to user space; the SIGKILL
 * that exit_group() sends to the other threads is such a signal, the
 * thread then spins at 100 % sys and the process stays a zombie until a
 * reboot. STREAMOFF first clears the streaming flag, after which that
 * DQBUF returns -EINVAL whatever signal is pending. Only ioctls here: this
 * may run from a signal handler, with g_fs_lock possibly held. */
void openimp_fs_stream_off_all(void)
{
    int chn;

    for (chn = 0; chn < FS_MAX_CHANNELS; chn++) {
        FsChnCtx *ctx = &g_fs_ctx[chn];

        if (ctx->fd < 0 || ctx->thread == 0)
            continue;
        FS_FLAG_STORE(ctx->running, 0);
        fs_stream_off_quiet(ctx->fd);
    }
}

__attribute__((destructor))
static void framesource_dtor_stream_off(void)
{
    openimp_fs_stream_off_all();
}
#endif

/* Debug word for a watchdog (async-signal-safe, no locks): per channel 0..3
 * a byte, the DisableChn stage in the low nibble and the pooling worker's
 * last step (T23/T31, else 0) in the high nibble. */
const char *OpenIMP_FS_DebugHolder(void)
{
    return g_fs_lock_who;
}

unsigned int OpenIMP_FS_DebugLockOwner(void)
{
    return g_fs_lock_tid;
}

unsigned int OpenIMP_FS_DebugState(void)
{
    unsigned int w = 0;
    int chn;

    for (chn = 0; chn < FS_MAX_CHANNELS && chn < 4; chn++) {
        unsigned int b = (unsigned int)g_fs_disable_stage[chn] & 0xf;
#if defined(PLATFORM_T31) || defined(PLATFORM_T23)
        b |= ((unsigned int)g_fs_step[chn] & 0xf) << 4;
#endif
        w |= b << (8 * chn);
    }
    return w;
}

int IMP_FrameSource_DisableChn(int chnNum)
{
    FsChnCtx *ctx;

    if (chnNum < 0 || chnNum >= FS_MAX_CHANNELS) {
        IMP_LOG_LIMITED(LOG_ERR, "Framesource",
                        "DisableChn: invalid chnNum %d", chnNum);
        return -1;
    }
    if (gFrameSource == NULL) {
        IMP_LOG_LIMITED(LOG_ERR, "Framesource",
                        "DisableChn(%d): FrameSource is not initialised "
                        "(IMP_System_Init / CreateChn first)", chnNum);
        return -1;
    }

    FS_DSTAGE(chnNum, FS_DSTAGE_LOCK);
    FS_LOCK();
    ctx = &g_fs_ctx[chnNum];
    if (fs_chan_get_state(chnNum) != 2) {
        FS_DSTAGE(chnNum, FS_DSTAGE_IDLE);
        FS_UNLOCK();
        return 0;
    }

    FS_FLAG_STORE(ctx->running, 0);
#if defined(FS_EXT_SW)
    /* no more fills from the source channel; one in progress holds the
     * pool lock, which VBMFlushFrame/VBMDestroyPool below wait for */
    __atomic_store_n(&g_fs_ext_on[chnNum], 0, __ATOMIC_RELEASE);
#endif
    FS_DSTAGE(chnNum, FS_DSTAGE_STREAMOFF);
#if defined(PLATFORM_T31)
    /* STREAMOFF first, then let the worker leave by itself. Where the
     * worker can be waiting depends on the driver's DQBUF, which fs_dqbuf()
     * has learnt from the frames so far (fs_dqbuf_nonblock_mode):
     *
     * - Open tx-isp (DQBUF honours O_NONBLOCK, real poll): the worker
     *   waits in select(), which STREAMOFF wakes with POLLERR (and which
     *   times out after 25 ms anyway); its DQBUFs never sleep. It cannot be
     *   stuck in the driver, so the cancel fallback is never needed. A
     *   worker still running after the timeout is in a consumer (notify,
     *   direct encode) or a VBM lock; cancelling it there could leave that
     *   lock held, so keep waiting and say where it is.
     * - Stock tx-isp (DQBUF ignores O_NONBLOCK, select() always ready):
     *   the worker sleeps in DQBUF, in wait_event_interruptible() with no
     *   f_flags check. With no buffer queued to the driver (all held by the
     *   VBM ready queue or a consumer: a short enable without a reader, an
     *   idle snapshot channel) it sleeps there until STREAMOFF, so a stop
     *   that waited for it before STREAMOFF would always run into its
     *   timeout. STREAMOFF clears the streaming flag and wakes the queue in
     *   __vb2_queue_cancel; the woken DQBUF returns -EINVAL (its "Streaming
     *   off, will not wait for buffers" line with a dump_stack() is the
     *   isp_printf error level, not a fault). A DQBUF entered after
     *   STREAMOFF returns -EINVAL at once (the worker also checks running
     *   before every DQBUF). Only here a cancel stays as last resort.
     * - Not known yet (no or too few DQBUFs, e.g. a short enable): treated
     *   as stock. On the open driver the worker is then in select() or a
     *   1 ms sleep and leaves long before the timeout.
     *
     * pthread_cancel is a signal. The stock DQBUF re-enters its wait loop on
     * -ERESTARTSYS and, while the channel streams, never returns to user
     * space: a thread cancelled or killed in DQBUF while streaming spins at
     * 100 % sys and cannot be reaped. Cancelling after STREAMOFF cannot hit
     * that loop (the flag is checked before every wait). */
    if (ctx->fd >= 0)
        fs_stream_off(ctx->fd);
    if (ctx->thread != 0) {
        int waited = fs_wait_worker_exit(chnNum, FS_WORKER_STOP_TIMEOUT_MS);
        int nonblock = fs_dqbuf_nonblock_mode();
        const char *driver = fs_t31_isp_driver_name();

        if (waited < 0) {
            static unsigned int timeouts;
            unsigned int n = ++timeouts;
            int step = g_fs_step[chnNum];
            int dq_step = openimp_vbm_dq_step[chnNum];
            /* At least this long: measured from STREAMOFF or from the
             * last step change seen since. */
            uint32_t in_step = fs_now_ms() - g_fs_step_seen_ms[chnNum];
            int cancel = nonblock != FS_DQ_NONBLOCK_HONOURED;

            /* Genuine hang: say where it is (rate-limited: the first 20,
             * then every 20th) and which driver it happened on. */
            if (n <= 20 || n % 20 == 0)
                IMP_LOG_ERR("Framesource", "chn%d: pooling thread still running %d ms after STREAMOFF (#%u) on %s, DQBUF %s: in step %s (dq %s) for >= %u ms, iter %d, thread_entered %d, enabled_seen %d; %s",
                            chnNum, FS_WORKER_STOP_TIMEOUT_MS, n, driver,
                            fs_dqbuf_nonblock_name(nonblock),
                            fs_step_name(step), fs_dq_step_name(dq_step),
                            in_step, g_fs_step_iter[chnNum],
                            FS_FLAG_LOAD(g_fs_thread_entered[chnNum]),
                            FS_FLAG_LOAD(g_fs_thread_enabled_seen[chnNum]),
                            cancel
                                ? "cancelling it (blocking-DQBUF driver fallback)"
                                : "not cancelling (not in the driver), waiting for it");
            if (cancel) {
                pthread_cancel(ctx->thread);
            } else {
                int total = FS_WORKER_STOP_TIMEOUT_MS;

                while ((waited = fs_wait_worker_exit(
                            chnNum, FS_WORKER_STOP_REPORT_MS)) < 0) {
                    total += FS_WORKER_STOP_REPORT_MS;
                    IMP_LOG_ERR("Framesource", "chn%d: pooling thread still running %d ms after STREAMOFF on %s: in step %s (dq %s)",
                                chnNum, total, driver,
                                fs_step_name(g_fs_step[chnNum]),
                                fs_dq_step_name(openimp_vbm_dq_step[chnNum]));
                }
                IMP_LOG_WARN("Framesource", "chn%d: pooling thread left %d ms after STREAMOFF on %s",
                             chnNum, total + waited, driver);
            }
        } else {
            IMP_LOG_INFO("Framesource", "chn%d: pooling thread left %d ms after STREAMOFF (%s, DQBUF %s, last step %s)",
                         chnNum, waited, driver,
                         fs_dqbuf_nonblock_name(nonblock),
                         fs_step_name(g_fs_step[chnNum]));
        }
        pthread_join(ctx->thread, NULL);
        ctx->thread = 0;
    }
#else
#if defined(PLATFORM_T20)
    if (ctx->thread != 0 &&
        __atomic_load_n(&g_fs_listen[chnNum], __ATOMIC_RELAXED) >= 0)
        (void)fs_t20_stop_listener(chnNum, ctx->thread, FS_T20_LISTEN_STOP_MS);
#endif
    /* A frame-channel DQBUF may remain asleep in the kernel even after the
     * worker is cancelled.  STREAMOFF is the driver's wakeup edge, so issue
     * it before joining the pooling thread.  Waiting first deadlocks T21
     * shutdown whenever the worker is between completed frames. */
    if (ctx->fd >= 0) {
        fs_stream_off(ctx->fd);
    }
    FS_DSTAGE(chnNum, FS_DSTAGE_WORKER);
    /* The drivers wake the worker on STREAMOFF (open tx-isp T23: the DQBUF
     * wait ends with -EPIPE; vb2 on T20/T21: poll reports POLLERR and DQBUF
     * fails) and it checks running before every DQBUF, so it leaves by
     * itself; the cancel is only the fallback for a worker that does not. */
    fs_stop_worker(chnNum, ctx);
#endif
    FS_DSTAGE(chnNum, FS_DSTAGE_FLUSH);
    VBMFlushFrame(chnNum);
    FS_DSTAGE(chnNum, FS_DSTAGE_CLOSE);
    /* Close before the pool memory goes back to the allocator: freed pool
     * pages are handed out again.  The open T23 driver waits at STREAMOFF
     * until the MSCA consumed the queued addresses (stock drain wait), but
     * keeps the output enabled while the input runs; the pool is parked
     * (T21/T23, see vbm_parked in kernel_interface.c), not freed. */
    fs_close_chn_fd(chnNum, ctx);
    FS_DSTAGE(chnNum, FS_DSTAGE_POOL);
    VBMDestroyPoolParked(chnNum);
#if defined(PLATFORM_T30)
    /* ext channel: no fill runs any more (flag cleared, pool lock taken) */
    free(g_fs_ext_t30[chnNum].tab);
    g_fs_ext_t30[chnNum].tab = NULL;
#endif

    fs_chan_set_state(chnNum, 1);
    FS_DSTAGE(chnNum, FS_DSTAGE_IDLE);
    FS_UNLOCK();
    return 0;
}

/* libimp 1.1.6 (T31, 0xa0998): extchn < 5 and sourcechn < 3, else -1; the
 * source is only stored (chn + 0x240, read by the source channel's capture
 * thread for every frame, so it may change while both run).  A negative
 * source is accepted and stored as the vendor does: no channel feeds the
 * ext channel then.  CreateChn of an ext channel resets it to 0.
 * libimp 1.0.5 (T30, 0xe3f7c): same argument rules, but the source is only
 * stored in a per-source flag table that nothing reads: the capture path of
 * channel 0 feeds every enabled ext channel (on_framesource_group_data_update),
 * so on T30 the ext channel is always a copy of channel 0.  A negative
 * source indexes that table out of range there; it is accepted and ignored
 * here. */
int IMP_FrameSource_SetSource(int extchnNum, int sourcechnNum)
{
    if (extchnNum < 0 || extchnNum >= FS_MAX_CHANNELS) return -1;
    if (sourcechnNum >= 3) return -1;
    if (gFrameSource == NULL) return -1;
#if defined(PLATFORM_T30)
    if (sourcechnNum < 0) return 0;
#endif

    FS_LOCK();
    __atomic_store_n((int32_t *)(fs_channel_base(extchnNum) + 0x240),
                     (int32_t)sourcechnNum, __ATOMIC_RELAXED);
    g_fs_ctx[extchnNum].source_chn = sourcechnNum;
    FS_UNLOCK();
    return 0;
}

/* libimp 3.12.0 (T20), 1.0.33 (T21), 1.0.5 (T30, 0xe4118), 1.1.6 (T31) and 1.3.0 (T23) wait up to 2 s for a
 * frame (headers: "default timeout 2s"; pthread_cond_timedwait on the depth
 * list).  The ready queue
 * here is filled by the capture thread, which hands frames back to the
 * driver while nobody pulled for VBM_PULL_IDLE_MS, so the first GetFrame
 * after a pause finds it empty: a non-blocking GetFrame failed at once for
 * every caller that does not retry.  Polled in 5 ms steps (T20 has no
 * frame-ready event); every attempt also keeps the pull marked active.
 * The encoder pulls with VBMGetFrame (T31 too) and keeps its own timeout. */
#if defined(PLATFORM_T20) || defined(PLATFORM_T21) || defined(PLATFORM_T23) || \
    defined(PLATFORM_T30) || defined(PLATFORM_T31)
#define FS_GETFRAME_TIMEOUT_MS 2000u
#endif

#if defined(PLATFORM_T30)
static int fs_cpy_frame_cb(void **frame, void *ctx);
#define FS_PULL(chn, frame, compact) \
    ((compact) ? VBMGetFrameXform((chn), (frame), fs_cpy_frame_cb, (void *)(intptr_t)(chn)) \
               : VBMGetFrame((chn), (frame)))
#else
#define FS_PULL(chn, frame, compact) VBMGetFrame((chn), (frame))
#endif

/* GetFrame: the pool's own frame record (capture layout), or with compact
 * the compact copy of it (T30, see FS_GETFRAME_COMPACT below). */
static int fs_getframe_impl(int chnNum, void **frame, int compact)
{
    (void)compact;
    if (frame == NULL || chnNum < 0 || chnNum >= FS_MAX_CHANNELS) {
        IMP_LOG_LIMITED(LOG_ERR, "Framesource",
                        "GetFrame: invalid argument (chnNum %d, frame %p)",
                        chnNum, (void *)frame);
        return -1;
    }
#if defined(FS_EXT_SW) && defined(PLATFORM_T31)
    /* libimp 1.1.6: GetFrame serves a channel's frame-depth list, which only
     * a physical channel's capture thread fills; on an ext channel it
     * returns 0 at once and leaves *frame alone (device run #370).  Its
     * frames go to bound modules (encoder, IVS).  (T30 1.0.5: the group
     * update also fills the ext channel's depth list, so GetFrame pulls
     * from the ext pool like on a physical channel.) */
    if (__atomic_load_n(&g_fs_ext_on[chnNum], __ATOMIC_RELAXED))
        return 0;
#endif
#if defined(FS_GETFRAME_TIMEOUT_MS)
    {
        uint32_t start = fs_now_ms();

        for (;;) {
#if defined(PLATFORM_T20)
            VBMNoteFrameReader(chnNum);     /* #918: next to a push encoder */
#endif
            if (FS_PULL(chnNum, frame, compact) == 0 && *frame != NULL)
                return 0;
            if (fs_chan_get_state(chnNum) != 2 ||
                !FS_FLAG_LOAD(g_fs_ctx[chnNum].running) ||
                fs_now_ms() - start >= FS_GETFRAME_TIMEOUT_MS)
                break;
            usleep(5000);
        }
        *frame = NULL;
        IMP_LOG_LIMITED(LOG_ERR, "Framesource",
                        "GetFrame(%d): no frame within %u ms", chnNum,
                        FS_GETFRAME_TIMEOUT_MS);
        return -1;
    }
#else
    return FS_PULL(chnNum, frame, compact);
#endif
}

static int fs_getframe_raw(int chnNum, void **frame)
{
    return fs_getframe_impl(chnNum, frame, 0);
}

#if defined(PLATFORM_T30)
/* #202 (T30 chroma): the frames of IMP_FrameSource_GetFrame are compact
 * NV12 as in the vendor libimp, which copies every frame of a depth channel
 * into its own buffer (luma, chroma right behind, size w*h*3/2, see
 * nv12_compact.h). Without the copy the chroma sat at width*ALIGN16(height)
 * while applications read it at width*height: 8 garbage chroma rows and a
 * 16-line chroma shift for 640x360. Only a height that is not a multiple of
 * 16 needs it; SetFrameDepthCopyType(chn, 1) (no copy) keeps the capture
 * frame as the vendor does. T20/T21/T23/T31 keep the capture layout for now
 * (device evidence and tools read it so); enable by adding the platform. */
#define FS_GETFRAME_COMPACT 1
#endif

#define FS_FOURCC_NV12       0x3231564eu
#define FS_FOURCC_NV21       0x3132564eu

#if defined(FS_GETFRAME_COMPACT)
#define FS_CPY_SLOTS    8
#define FS_CPY_REC_SIZE 0x428u      /* the pool's frame record (VBM_FRAME_SIZE) */

struct fs_cpy_slot {
    uint8_t rec[FS_CPY_REC_SIZE] __attribute__((aligned(8)));
    void   *orig;                   /* the pool frame held for the consumer */
    uint8_t *buf;
    size_t  cap;
    int     used;
};

static struct fs_cpy_slot g_fs_cpy[FS_MAX_CHANNELS][FS_CPY_SLOTS];
static pthread_mutex_t g_fs_cpy_lock = PTHREAD_MUTEX_INITIALIZER;
#endif

#if defined(FS_GETFRAME_COMPACT) || defined(FS_DEPTH_COPY)
static uint32_t fs_rec_u32(const void *rec, unsigned int off)
{
    uint32_t v;

    memcpy(&v, (const uint8_t *)rec + off, sizeof(v));
    return v;
}

static __attribute__((unused)) void fs_rec_set_u32(void *rec, unsigned int off, uint32_t v)
{
    memcpy((uint8_t *)rec + off, &v, sizeof(v));
}

/* The frame record keeps 32-bit addresses (MIPS). A 64-bit host test build
 * gets its copy buffers in a fixed window below 4 GiB, above the window of
 * tests/fake_rmem.h (MAP_32BIT would sit next to the heap and break its
 * growth, see there). */
#ifndef MAP_FIXED_NOREPLACE
#define MAP_FIXED_NOREPLACE 0x100000
#endif

static void *fs_cpy_alloc(size_t size)
{
#if UINTPTR_MAX > 0xffffffffu
    uintptr_t a;

    size = (size + 0xfffu) & ~(size_t)0xfffu;
    for (a = 0x78000000u; a < 0xf0000000u; a += 0x100000u) {
        void *p = mmap((void *)a, size, PROT_READ | PROT_WRITE,
                       MAP_PRIVATE | MAP_ANONYMOUS | MAP_FIXED_NOREPLACE, -1, 0);

        if (p != MAP_FAILED && (uintptr_t)p == a)
            return p;
        if (p != MAP_FAILED)
            munmap(p, size);
    }
    return NULL;
#else
    return malloc(size);
#endif
}

static void fs_cpy_free(void *p, size_t size)
{
#if UINTPTR_MAX > 0xffffffffu
    if (p != NULL)
        munmap(p, (size + 0xfffu) & ~(size_t)0xfffu);
#else
    (void)size;
    free(p);
#endif
}
#endif

#if defined(FS_DEPTH_COPY)
/* #922: the frame-depth list of vendor libimp 3.12.0 (T10 da38e940 / T20,
 * T10 addresses; T20 is the same code at +0x10000).
 * - SetFrameDepth(chn, n) 0x658ac: three list heads (free +0x188, ready
 *   +0x180, held +0x184) and n nodes, each a calloc(0x28) IMPFrameInfo with
 *   a calloc(frame size) buffer at +0x1c; a second SetFrameDepth(chn, m > 0)
 *   while the lists exist changes nothing, SetFrameDepth(chn, 0) frees them.
 * - on_framesource_group_data_update 0x63558, run by frame_pooling_thread
 *   0x63168 for every dequeued frame BEFORE the bound group gets it
 *   (0x636f8: depth > 0): under the channel lock a free node, else the
 *   oldest ready one, gets the 0x28-byte record (size, phyAddr, virAddr of
 *   the node kept, phyAddr stays 0) and a CPU memcpy of the picture
 *   (NV12/NV21: luma w*h, chroma from w*ALIGN16(h), size w*h*3/2;
 *   0x637bc), goes to the head of the ready list (0x63814) and the
 *   GetFrame cond is signalled.  The capture buffer itself goes on to the
 *   bound encoder.
 * - GetFrame 0x68f54: the NEWEST ready node (head) moves to the held list;
 *   empty: one 2 s cond wait, then -1.  ReleaseFrame 0x6983c: a held node
 *   goes back to the free list.
 * So GetFrame and a bound encoder both get every frame; the ready queue of
 * the capture pool is not shared any more.  Depth 0 keeps the OpenIMP pull
 * of the pool (the vendor returns 0 without a frame there). */
enum { FS_DN_FREE = 0, FS_DN_READY, FS_DN_HELD };

struct fs_dnode {
    IMPFrameInfo info;              /* first: GetFrame hands out &info */
    uint8_t *buf;
    size_t   cap;
    unsigned int seq;
    int      state;
};

struct fs_depth {
    pthread_mutex_t lock;
    pthread_cond_t  cond;
    struct fs_dnode *nodes;
    int n;
    unsigned int seq;
    unsigned int copies;
    uint32_t max_copy_us;
    uint64_t sum_copy_us;
};

static struct fs_depth g_fs_depth[FS_MAX_CHANNELS];
static pthread_once_t g_fs_depth_once = PTHREAD_ONCE_INIT;

static void fs_depth_init_once(void)
{
    int i;

    for (i = 0; i < FS_MAX_CHANNELS; i++) {
        pthread_condattr_t ca;

        pthread_mutex_init(&g_fs_depth[i].lock, NULL);
        pthread_condattr_init(&ca);
        pthread_condattr_setclock(&ca, CLOCK_MONOTONIC);
        pthread_cond_init(&g_fs_depth[i].cond, &ca);
        pthread_condattr_destroy(&ca);
    }
}

static struct fs_depth *fs_depth_of(int chn)
{
    pthread_once(&g_fs_depth_once, fs_depth_init_once);
    return &g_fs_depth[chn];
}

static int fs_depth_is_nv12(uint32_t fmt)
{
    return fmt == FS_FOURCC_NV12 || fmt == FS_FOURCC_NV21 ||
           fmt == (uint32_t)PIX_FMT_NV12 || fmt == (uint32_t)PIX_FMT_NV21;
}

static size_t fs_depth_frame_bytes(uint32_t w, uint32_t h, uint32_t fmt,
                                   uint32_t size)
{
    return fs_depth_is_nv12(fmt) ? nv12_compact_size(w, h) : size;
}

static void fs_depth_free_nodes(struct fs_dnode *nodes, int n)
{
    int i;

    for (i = 0; nodes != NULL && i < n; i++)
        fs_cpy_free(nodes[i].buf, nodes[i].cap);
    free(nodes);
}

/* SetFrameDepth / DestroyChn: depth 0 frees the list (an application that
 * still holds a frame of it loses it, as in the vendor), depth > 0 builds it
 * once (buffers for the channel's NV12 size; the capture thread grows one
 * that is too small). */
static void fs_depth_set(int chn, int depth)
{
    struct fs_depth *d = fs_depth_of(chn);
    struct fs_dnode *nodes = NULL, *old = NULL;
    int i, n_old = 0;

    if (depth > 0) {
        const IMPFSChnAttr *a = &g_fs_ctx[chn].attr;
        size_t need = a->picWidth > 0 && a->picHeight > 0 ?
            nv12_compact_size((uint32_t)a->picWidth, (uint32_t)a->picHeight) : 0;

        pthread_mutex_lock(&d->lock);
        i = d->n;
        pthread_mutex_unlock(&d->lock);
        if (i > 0)
            return;                 /* vendor: lists exist, nothing changes */
        nodes = calloc((size_t)depth, sizeof(*nodes));
        if (nodes == NULL)
            goto nomem;
        for (i = 0; i < depth && need > 0; i++) {
            nodes[i].buf = fs_cpy_alloc(need);
            if (nodes[i].buf == NULL) {
                fs_depth_free_nodes(nodes, depth);
                goto nomem;
            }
            nodes[i].cap = need;
        }
        pthread_mutex_lock(&d->lock);
        if (d->n == 0) {
            d->nodes = nodes;
            __atomic_store_n(&d->n, depth, __ATOMIC_RELEASE);
            d->copies = 0;
            d->max_copy_us = 0;
            d->sum_copy_us = 0;
            nodes = NULL;
        }
        pthread_mutex_unlock(&d->lock);
        fs_depth_free_nodes(nodes, depth);   /* lost a race: keep the first */
        return;
nomem:
        IMP_LOG_ERR("Framesource", "SetFrameDepth(%d, %d): no memory for the depth list",
                    chn, depth);
        return;
    }
    pthread_mutex_lock(&d->lock);
    old = d->nodes;
    n_old = d->n;
    if (n_old > 0 && d->copies > 0)
        IMP_LOG_INFO("Framesource", "chn%d: depth list: %u copies, avg %u us, max %u us",
                     chn, d->copies, (unsigned)(d->sum_copy_us / d->copies),
                     (unsigned)d->max_copy_us);
    d->nodes = NULL;
    __atomic_store_n(&d->n, 0, __ATOMIC_RELEASE);
    pthread_cond_broadcast(&d->cond);
    pthread_mutex_unlock(&d->lock);
    fs_depth_free_nodes(old, n_old);
}

static uint32_t fs_depth_now_us(void)
{
    struct timespec ts;

    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (uint32_t)ts.tv_sec * 1000000u + (uint32_t)(ts.tv_nsec / 1000L);
}

/* SetFrameDepthCopyType(chn, 1) (no copy): the vendor node (T31 1.1.6
 * FUN_000aa654 reads chan+0x210) then keeps the capture frame instead of a
 * copy.  OpenIMP keeps that case on the pool pull (GetFrame hands out the
 * capture frame as before); T10/T20 have no such API. */
static int fs_depth_nocopy(int chn)
{
#if defined(PLATFORM_T20)
    (void)chn;
    return 0;
#else
    return __atomic_load_n(&g_fs_ctx[chn].copy_type, __ATOMIC_RELAXED) != 0;
#endif
}

static int fs_depth_active(int chn)
{
    return __atomic_load_n(&fs_depth_of(chn)->n, __ATOMIC_RELAXED) > 0 &&
           !fs_depth_nocopy(chn);
}

/* Capture thread, every dequeued frame, before the bound group gets it. */
/* #2303: line pitch of a capture record's NV12 picture. A T31 frame
 * rotated by openimp_fs_rotate_capture (rotate_osdflag +0x28 = 1) has
 * pitch ALIGN16(width) and its chroma at pitch*ALIGN16(height); every
 * other frame has pitch = width. */
static uint32_t fs_rec_nv12_pitch(const void *rec, uint32_t w)
{
#if defined(PLATFORM_T31)
    if (fs_rec_u32(rec, 0x28) == 1)
        return (w + 15u) & ~15u;
#else
    (void)rec;
#endif
    return w;
}

static void fs_depth_copy(int chn, const void *frame)
{
    struct fs_depth *d = fs_depth_of(chn);
    const uint8_t *rec = (const uint8_t *)frame;
    uint32_t w, h, fmt, size, virt, pitch;
    struct fs_dnode *nd = NULL;
    size_t need;
    uint32_t t0;
    int i;

    if (!fs_depth_active(chn) || rec == NULL)
        return;
    w = fs_rec_u32(rec, 0x08);
    h = fs_rec_u32(rec, 0x0c);
    fmt = fs_rec_u32(rec, 0x10);
    size = fs_rec_u32(rec, 0x14);
    virt = fs_rec_u32(rec, 0x1c);
    if (virt == 0)
        return;
    pitch = fs_rec_nv12_pitch(rec, w);
    if (fs_depth_is_nv12(fmt) &&
        size < nv12_compact_src_size(pitch, h))
        fmt = 0;                    /* not the capture layout: plain copy */
    need = fs_depth_frame_bytes(w, h, fmt, size);
    if (need == 0)
        return;

    pthread_mutex_lock(&d->lock);
    for (i = 0; i < d->n; i++) {
        if (d->nodes[i].state == FS_DN_FREE) {
            nd = &d->nodes[i];
            break;
        }
    }
    if (nd == NULL) {                               /* else the oldest ready one */
        for (i = 0; i < d->n; i++) {
            struct fs_dnode *c = &d->nodes[i];

            if (c->state == FS_DN_READY && (nd == NULL || (int)(c->seq - nd->seq) < 0))
                nd = c;
        }
    }
    if (nd == NULL) {               /* every node held by the application */
        pthread_mutex_unlock(&d->lock);
        return;
    }
    if (nd->cap < need) {
        uint8_t *nb = fs_cpy_alloc(need);

        if (nb == NULL) {
            pthread_mutex_unlock(&d->lock);
            return;
        }
        fs_cpy_free(nd->buf, nd->cap);
        nd->buf = nb;
        nd->cap = need;
    }
    t0 = fs_depth_now_us();
    memcpy(&nd->info, rec, sizeof(nd->info));
    if (fs_depth_is_nv12(fmt))
        nv12_compact_copy_pitch(nd->buf, (const uint8_t *)(uintptr_t)virt,
                                w, h, pitch);
    else
        memcpy(nd->buf, (const uint8_t *)(uintptr_t)virt, need);
    nd->info.size = (uint32_t)need;
    nd->info.phyAddr = 0;           /* vendor: the node has no physical address */
    nd->info.virAddr = (uint32_t)(uintptr_t)nd->buf;
    nd->state = FS_DN_READY;
    nd->seq = ++d->seq;
    {
        uint32_t dt = fs_depth_now_us() - t0;

        d->copies++;
        d->sum_copy_us += dt;
        if (dt > d->max_copy_us)
            d->max_copy_us = dt;
    }
    pthread_cond_broadcast(&d->cond);
    pthread_mutex_unlock(&d->lock);
}

/* GetFrame with a depth: 1 (result in *ret) when the depth list served it. */
static int fs_depth_get(int chn, void **frame, int *ret)
{
    struct fs_depth *d = fs_depth_of(chn);
    struct timespec until;
    struct fs_dnode *nd;
    int i, waited = 0;

    if (!fs_depth_active(chn))
        return 0;
#if defined(FS_EXT_SW) && defined(PLATFORM_T31)
    if (__atomic_load_n(&g_fs_ext_on[chn], __ATOMIC_RELAXED))
        return 0;               /* vendor 1.1.6: no list on an ext channel */
#endif
    clock_gettime(CLOCK_MONOTONIC, &until);
    until.tv_sec += FS_GETFRAME_TIMEOUT_MS / 1000u;
    pthread_mutex_lock(&d->lock);
    for (;;) {
        if (d->n <= 0) {            /* SetFrameDepth(chn, 0) meanwhile */
            pthread_mutex_unlock(&d->lock);
            return 0;
        }
        nd = NULL;
        for (i = 0; i < d->n; i++) {                /* newest ready one */
            struct fs_dnode *c = &d->nodes[i];

            if (c->state == FS_DN_READY && (nd == NULL || (int)(c->seq - nd->seq) > 0))
                nd = c;
        }
        if (nd != NULL || waited)
            break;
        if (pthread_cond_timedwait(&d->cond, &d->lock, &until) != 0)
            waited = 1;
    }
    if (nd == NULL) {
        pthread_mutex_unlock(&d->lock);
        *frame = NULL;
        IMP_LOG_LIMITED(LOG_ERR, "Framesource",
                        "GetFrame(%d): no frame within %u ms", chn,
                        FS_GETFRAME_TIMEOUT_MS);
        *ret = -1;
        return 1;
    }
    nd->state = FS_DN_HELD;
    *frame = &nd->info;
    pthread_mutex_unlock(&d->lock);
    *ret = 0;
    return 1;
}

/* ReleaseFrame: 1 when `frame` was a held node of the depth list. */
static int fs_depth_release(int chn, const void *frame)
{
    struct fs_depth *d = fs_depth_of(chn);
    int i, found = 0;

    if (__atomic_load_n(&d->n, __ATOMIC_RELAXED) <= 0)
        return 0;
    pthread_mutex_lock(&d->lock);
    for (i = 0; i < d->n; i++) {
        if ((const void *)&d->nodes[i].info == frame) {
            if (d->nodes[i].state == FS_DN_HELD)
                d->nodes[i].state = FS_DN_FREE;
            found = 1;
            break;
        }
    }
    pthread_mutex_unlock(&d->lock);
    return found;
}
#endif

#if defined(FS_GETFRAME_COMPACT)
/* Frees the buffers of the slots no consumer holds (channel destroyed). */
static void fs_cpy_trim(int chnNum)
{
    int i;

    pthread_mutex_lock(&g_fs_cpy_lock);
    for (i = 0; i < FS_CPY_SLOTS; i++) {
        struct fs_cpy_slot *s = &g_fs_cpy[chnNum][i];

        if (!s->used) {
            fs_cpy_free(s->buf, s->cap);
            s->buf = NULL;
            s->cap = 0;
        }
    }
    pthread_mutex_unlock(&g_fs_cpy_lock);
}

/* The compact frame for the capture frame *frame (replaced in place by the
 * slot's record), or *frame unchanged when it needs no copy. Returns -1
 * (the caller releases the capture frame) when no slot or memory is left.
 * Runs under the pool lock (VBMGetFrameXform). */
static int fs_cpy_frame(int chnNum, void **frame)
{
    const uint8_t *rec = (const uint8_t *)*frame;
    uint32_t w = fs_rec_u32(rec, 0x08), h = fs_rec_u32(rec, 0x0c);
    uint32_t fmt = fs_rec_u32(rec, 0x10);
    uint32_t virt = fs_rec_u32(rec, 0x1c);
    size_t need = nv12_compact_size(w, h);
    struct fs_cpy_slot *s = NULL;
    int i;

    if ((fmt != FS_FOURCC_NV12 && fmt != FS_FOURCC_NV21 &&
         fmt != (uint32_t)PIX_FMT_NV12 && fmt != (uint32_t)PIX_FMT_NV21) ||
        !nv12_compact_needed(w, h) || virt == 0 ||
        fs_rec_u32(rec, 0x14) < nv12_compact_src_size(w, h))
        return 0;
    if (__atomic_load_n(&g_fs_ctx[chnNum].copy_type, __ATOMIC_RELAXED))
        return 0;

    pthread_mutex_lock(&g_fs_cpy_lock);
    for (i = 0; i < FS_CPY_SLOTS; i++) {
        if (!g_fs_cpy[chnNum][i].used) {
            s = &g_fs_cpy[chnNum][i];
            s->used = 1;
            break;
        }
    }
    pthread_mutex_unlock(&g_fs_cpy_lock);
    if (s != NULL && s->cap < need) {
        uint8_t *nb = fs_cpy_alloc(need);

        if (nb == NULL) {
            pthread_mutex_lock(&g_fs_cpy_lock);
            s->used = 0;
            pthread_mutex_unlock(&g_fs_cpy_lock);
            s = NULL;
        } else {
            fs_cpy_free(s->buf, s->cap);
            s->buf = nb;
            s->cap = need;
        }
    }
    if (s == NULL) {
        IMP_LOG_LIMITED(LOG_ERR, "Framesource",
                        "GetFrame(%d): no copy buffer for the compact NV12 frame",
                        chnNum);
        return -1;
    }
    memcpy(s->rec, rec, FS_CPY_REC_SIZE);
    nv12_compact_copy(s->buf, (const uint8_t *)(uintptr_t)virt, w, h);
    fs_rec_set_u32(s->rec, 0x14, (uint32_t)need);               /* size */
    fs_rec_set_u32(s->rec, 0x18, 0);                            /* phyAddr: the vendor copy has none */
    fs_rec_set_u32(s->rec, 0x1c, (uint32_t)(uintptr_t)s->buf);  /* virAddr */
    s->orig = *frame;
    *frame = s->rec;
    return 0;
}

static int fs_cpy_frame_cb(void **frame, void *ctx)
{
    return fs_cpy_frame((int)(intptr_t)ctx, frame);
}

/* ReleaseFrame of a compact frame: gives the capture frame back. Returns 1
 * (result in *ret) when `frame` was a compact record. */
static int fs_cpy_release(int chnNum, void *frame, int *ret)
{
    int i;

    for (i = 0; i < FS_CPY_SLOTS; i++) {
        struct fs_cpy_slot *s = &g_fs_cpy[chnNum][i];
        void *orig = NULL;

        pthread_mutex_lock(&g_fs_cpy_lock);
        if (s->used && (void *)s->rec == frame) {
            orig = s->orig;
            s->orig = NULL;
            s->used = 0;
            pthread_mutex_unlock(&g_fs_cpy_lock);
            *ret = VBMReleaseFrame(chnNum, orig);
            return 1;
        }
        pthread_mutex_unlock(&g_fs_cpy_lock);
    }
    return 0;
}
#endif

int IMP_FrameSource_GetFrame(int chnNum, IMPFrameInfo **frame)
{
#if defined(PLATFORM_T23)
    /* IVDC direct mode: channel 0 frames carry no picture in memory (the
     * vendor would hand out records with a NULL address); refuse */
    if (OpenIMP_T23_IvdcChnDirect(chnNum)) {
        IMP_LOG_LIMITED(LOG_ERR, "Framesource",
                        "GetFrame(%d): channel in IVDC direct mode has no "
                        "frames in memory (use channel 1 or direct_mode=0)",
                        chnNum);
        return -1;
    }
#endif
#if defined(FS_DEPTH_COPY)
    if (frame != NULL && chnNum >= 0 && chnNum < FS_MAX_CHANNELS) {
        int ret;

        if (fs_depth_get(chnNum, (void **)frame, &ret))
            return ret;
    }
#endif
#if defined(FS_GETFRAME_COMPACT)
    return fs_getframe_impl(chnNum, (void **)frame, 1);
#else
    return fs_getframe_impl(chnNum, (void **)frame, 0);
#endif
}

/* libimp: the frame of the delay FIFO nearest to framets->ts (minus and
 * plus are not used) is copied into framedata (NV12/NV21 packed, luma then
 * chroma) and its record into frame.  -1 without a FIFO (SetMaxDelay 0 or
 * channel not enabled) or when ts is older than every held frame; with
 * block it waits up to 5 s for a frame at or after ts, otherwise returns
 * -2 at once. */
/* The SDK's IMPFrameInfo copied out (T31 1.1.6: 48 bytes; the T21/T30
 * and T23 records of imp_common.h); the VBM frame record starts with it. */
#if defined(PLATFORM_T23) || defined(PLATFORM_T21) || defined(PLATFORM_T30)
#define FS_FRAME_INFO_SIZE sizeof(IMPFrameInfo)
#else
#define FS_FRAME_INFO_SIZE 0x30u
#endif

int IMP_FrameSource_GetTimedFrame(int chnNum, IMPFrameTimestamp *framets, int block,
                                  void *framedata, IMPFrameInfo *frame)
{
    IMPFrameTimestamp target;

    if (chnNum < 0 || chnNum >= FS_MAX_CHANNELS || framets == NULL)
        return -1;
    memcpy(&target, framets, sizeof(target));
    if (fs_chan_get_state(chnNum) != 2 ||
        __atomic_load_n(&g_fs_ctx[chnNum].max_delay, __ATOMIC_RELAXED) <= 0) {
        IMP_LOG_LIMITED(LOG_ERR, "Framesource",
                        "GetTimedFrame(%d): no delay FIFO (SetMaxDelay before "
                        "EnableChn)", chnNum);
        return -1;
    }
    return VBMDelayGetTimedFrame(chnNum, (int64_t)target.ts, block, framedata,
                                 frame, frame ? FS_FRAME_INFO_SIZE : 0u);
}

int IMP_FrameSource_ReleaseFrame(int chnNum, IMPFrameInfo *frame)
{
    if (chnNum < 0 || chnNum >= FS_MAX_CHANNELS || frame == NULL) {
        IMP_LOG_LIMITED(LOG_ERR, "Framesource",
                        "ReleaseFrame: invalid argument (chnNum %d, frame %p)",
                        chnNum, frame);
        return -1;
    }
#if defined(FS_GETFRAME_COMPACT)
    {
        int ret;

        if (fs_cpy_release(chnNum, frame, &ret))
            return ret;
    }
#endif
#if defined(FS_DEPTH_COPY)
    if (fs_depth_release(chnNum, frame))
        return 0;
#endif
    return VBMReleaseFrame(chnNum, frame);
}

int IMP_FrameSource_SnapFrame(int chnNum, IMPPixelFormat fmt, int width,
                              int height, void *out_buffer, IMPFrameInfo *info)
{
    IMPFSChnAttr attr;
    void *frame = NULL;
    void *src = NULL;
    int src_size = 0;
    size_t expected = 0;

    if (out_buffer == NULL || info == NULL ||
        chnNum < 0 || chnNum >= FS_MAX_CHANNELS) {
        IMP_LOG_LIMITED(LOG_ERR, "Framesource",
                        "SnapFrame: invalid argument (chnNum %d, buffer %p, "
                        "info %p)", chnNum, out_buffer, (void *)info);
        return -1;
    }
    if (IMP_FrameSource_GetChnAttr(chnNum, &attr) < 0) return -1;
    if (attr.picWidth != width || attr.picHeight != height ||
        attr.pixFmt != fmt) {
        IMP_LOG_LIMITED(LOG_ERR, "Framesource",
                        "SnapFrame(%d): %dx%d fmt 0x%x does not match the "
                        "channel (%dx%d fmt 0x%x)", chnNum, width, height,
                        (unsigned int)fmt, attr.picWidth, attr.picHeight,
                        (unsigned int)attr.pixFmt);
        return -1;
    }

#if defined(FS_GETFRAME_TIMEOUT_MS)
    /* the same 2 s wait as GetFrame (25 ms missed the first frame after
     * an idle pause, see IMP_FrameSource_GetFrame) */
    if (fs_getframe_raw(chnNum, &frame) != 0) frame = NULL;
#else
    for (int i = 0; i < 5; i++) {
        if (VBMGetFrame(chnNum, &frame) == 0 && frame != NULL) break;
        usleep(5000);
    }
#endif
    if (frame == NULL) return -1;

    if (VBMFrame_GetBuffer(frame, &src, &src_size) < 0 || src == NULL) {
        VBMReleaseFrame(chnNum, frame);
        return -1;
    }

    if (fmt == PIX_FMT_NV12 || fmt == PIX_FMT_NV21) {
        expected = (size_t)width * height * 3 / 2;
    } else if (fmt == PIX_FMT_YUYV422 || fmt == PIX_FMT_UYVY422) {
        expected = (size_t)width * height * 2;
    } else {
        VBMReleaseFrame(chnNum, frame);
        return -1;
    }
    if (src_size < (int)expected) {
        VBMReleaseFrame(chnNum, frame);
        return -1;
    }

#if defined(PLATFORM_T31)
    /* #2303: a rotated frame (record +0x28 = 1) is ow x oh with pitch
     * ALIGN16(ow) and chroma at pitch*ALIGN16(oh): packed per line */
    if ((fmt == PIX_FMT_NV12 || fmt == PIX_FMT_NV21) &&
        fs_rec_u32(frame, 0x28) == 1) {
        uint32_t ow = fs_rec_u32(frame, 0x08), oh = fs_rec_u32(frame, 0x0c);
        uint32_t pitch = fs_rec_nv12_pitch(frame, ow);

        if ((size_t)ow * oh * 3 / 2 != expected ||
            (size_t)src_size < nv12_compact_src_size(pitch, oh)) {
            VBMReleaseFrame(chnNum, frame);
            return -1;
        }
        nv12_compact_copy_pitch(out_buffer, src, ow, oh, pitch);
    } else
#endif
    if ((fmt == PIX_FMT_NV12 || fmt == PIX_FMT_NV21) && (height & 15) &&
        (size_t)src_size >= (size_t)width * (((size_t)height + 15u) & ~15u) * 3 / 2) {
        /* the capture buffer holds the chroma after ALIGN16(height) luma
         * lines (pitch = width); the snapshot is packed: luma, then chroma
         * right behind it (a plain copy put chroma 8 lines late for 1080) */
        size_t luma = (size_t)width * height, gap = (size_t)width * (((size_t)height + 15u) & ~15u);
        memcpy(out_buffer, src, luma);
        memcpy((uint8_t *)out_buffer + luma, (const uint8_t *)src + gap, expected - luma);
    } else {
        memcpy(out_buffer, src, expected);
    }
    info->width = width;
    info->height = height;
#if defined(FS_SW_ROTATE)
    /* A rotated channel (SetChnRotate) delivers the rotated size. */
    memcpy(&info->width, (const uint8_t *)frame + 0x08, sizeof(info->width));
    memcpy(&info->height, (const uint8_t *)frame + 0x0c, sizeof(info->height));
#endif
    VBMReleaseFrame(chnNum, frame);
    return 0;
}

/* Stock T31 1.1.6 (0xa1a34): the two values go to chan + 0x234 / 0x238 for a
 * channel below 5 (the stock check is signed only; negative channels are
 * rejected here); nothing in the stock library reads them back. */
int IMP_FrameSource_SetFrameOffset(int chnNum, int x, int y)
{
    uint8_t *chan;

    if (chnNum < 0 || chnNum >= FS_MAX_CHANNELS || gFrameSource == NULL) return -1;
    chan = fs_channel_base(chnNum);
    *(int32_t *)(chan + 0x234) = x;
    *(int32_t *)(chan + 0x238) = y;
    return 0;
}

/* Stock T31 1.1.6 (0xa1afc): undistortion exists only for a 960x960 channel
 * (picWidth/picHeight at chan + 0x20/0x24); then chan + 0x1ac = 1 and
 * chan + 0x1b0 = param, otherwise both are cleared and -1 is returned. */
int IMP_FrameSource_EnableChnUndistort(int chnNum, int param)
{
    uint8_t *chan;
    int ret = -1;

    if (chnNum < 0 || chnNum >= FS_MAX_CHANNELS || gFrameSource == NULL) return -1;
    chan = fs_channel_base(chnNum);
    pthread_mutex_lock((pthread_mutex_t *)(chan + 0x208));
    if (*(int32_t *)(chan + 0x20) == 960 && *(int32_t *)(chan + 0x24) == 960) {
        *(int32_t *)(chan + 0x1b0) = param;
        *(int32_t *)(chan + 0x1ac) = 1;
        ret = 0;
    } else {
        imp_log_fun(5, IMP_Log_Get_Option(), 2, "Framesource",
            "/home/user/git/proj/sdk-lv3/src/imp/framesource/framesource_tseries.c",
            0x9cc, "IMP_FrameSource_EnableChnUndistort",
            "%s(): chn%d is not 960x960, undistort unsupported\n",
            "IMP_FrameSource_EnableChnUndistort", chnNum);
        *(int32_t *)(chan + 0x1b0) = 0;
        *(int32_t *)(chan + 0x1ac) = 0;
    }
    pthread_mutex_unlock((pthread_mutex_t *)(chan + 0x208));
    return ret;
}

/* Stock T31 1.1.6 (0xa1cbc): clears the flag set by EnableChnUndistort. */
int IMP_FrameSource_DisableChnUndistort(int chnNum)
{
    uint8_t *chan;

    if (chnNum < 0 || chnNum >= FS_MAX_CHANNELS || gFrameSource == NULL) return -1;
    chan = fs_channel_base(chnNum);
    pthread_mutex_lock((pthread_mutex_t *)(chan + 0x208));
    if (*(int32_t *)(chan + 0x1ac) == 1)
        *(int32_t *)(chan + 0x1ac) = 0;
    pthread_mutex_unlock((pthread_mutex_t *)(chan + 0x208));
    return 0;
}

/* Stock T31 1.1.5-zrt (0x97d18): a per-channel hook that
 * on_framesource_group_data_update calls as cb(chn, frame) for every frame
 * taken from the VBM, before the frame goes to the bound modules; its
 * return value is ignored.  NULL removes it.  The stock call is one plain
 * store into the channel record and neither DisableChn nor DestroyChn
 * (0x975f4, 0x95250) writes it back, so the hook survives them and runs
 * before the frame is queued for GetFrame, as here (issue #170 L9). */
#if defined(PLATFORM_T31)
int IMP_FrameSource_SetChnCallback(int chnNum, int (*cb)(int, void *))
{
    if (chnNum < 0 || chnNum >= FS_MAX_CHANNELS || gFrameSource == NULL) return -1;
    __atomic_store_n(&g_fs_chn_cb[chnNum], cb, __ATOMIC_RELEASE);
    return 0;
}
#endif

#if defined(FS_SW_ROTATE)
/* ---------------------------------------------------------------------
 * Channel rotation (HLIL 0xa3a90 IMP_FrameSource_SetChnRotate, rotate step
 * of on_framesource_group_data_update at 0x9aa5c; docs/T31_ROTATE.md).
 *
 * The vendor rotates in software: every dequeued NV12 frame is rotated
 * into a scratch buffer and copied back over the capture buffer before any
 * consumer (OSD, IVS, encoder) sees it, and frame+0x28 (rotate_osdflag)
 * is set. The encoder channel is created with the rotated size.
 *
 * With OPENIMP_FS_ROTATE_SPARES=1|2 (opt-in, one more frame of rmem per
 * spare) OpenIMP skips the copy back (fs_rotate_take_spare): the
 * frame is rotated straight into a spare rmem buffer and the frame record
 * (+0x18 phys, +0x1c virt, T23 also +0x20) points the consumers there.
 * When the record is released, before its QBUF, openimp_fs_rotate_release
 * (kernel_interface.c vbm_release_frame and the ready-queue-full requeue)
 * puts the capture buffer's addresses back, so the driver always gets the
 * same buffer per index and a spare never goes to the ISP. Without a free
 * spare (consumers hold FS_ROT_SPARES frames, or no rmem) the frame takes
 * the scratch + copy back path.
 *
 * Runs on the FrameSource dequeue thread through
 * openimp_fs_rotate_capture() (kernel_interface.c), which owns the scratch
 * buffer. The capture record keeps the landscape size in the vendor
 * library; here it is updated to the rotated size so consumers that read
 * the record (JPEG copy, OSD, IVS) see the geometry they get.
 *
 * T10/T20/T21/T23 (OpenIMP extension, docs/T31_ROTATE.md "T10/T20/T21"): the
 * same path. The Helix/NVPU encoder takes the picture size from the frame
 * record and reads NV12 with pitch = width and the chroma plane after
 * ALIGN16(height) luma lines, which is the nv12_rotate layout when both
 * sides are multiples of 16, so SetChnRotate asks for that. The CPU is
 * slower than T31's, so the picture size is capped (FS_ROT_T21_MAX_PIXELS,
 * a sub stream); a main stream stays unrotated and SetChnRotate fails.
 * ------------------------------------------------------------------- */
#include "framesource/nv12_rotate.h"
#include "dma_alloc.h"

#define FS_FRAME_WIDTH       0x08
#define FS_FRAME_HEIGHT      0x0c
#define FS_FRAME_PIXFMT      0x10
#define FS_FRAME_SIZE        0x14
#define FS_FRAME_VIRT        0x1c
#if defined(PLATFORM_T23)
#define FS_FRAME_DIRECT_PHYS 0x20   /* T23 1.3.0 record: direct address */
#endif
#define FS_FRAME_PHYS        0x18
#if defined(PLATFORM_T31)
#define FS_FRAME_ROTATE_FLAG 0x28   /* IMPFrameInfo.rotate_osdflag */
#endif

/* SetChnRotate publishes {mode, pre-rotation width, height} as one
 * 32-bit word so the dequeue thread never sees a mode with the other
 * call's size: mode in bits 26..31, width in 13..25, height in 0..12
 * (both <= 4096). */
#define FS_ROT_CFG(mode, w, h) \
    (((uint32_t)(mode) << 26) | ((uint32_t)(w) << 13) | (uint32_t)(h))
#define FS_ROT_CFG_MODE(c)   ((int)((c) >> 26))
#define FS_ROT_CFG_WIDTH(c)  (((c) >> 13) & 0x1fffu)
#define FS_ROT_CFG_HEIGHT(c) ((c) & 0x1fffu)

/* Spare rmem buffers per channel that a rotated frame can be written to
 * instead of the scratch buffer (no copy back): one is in use from the
 * rotation until the consumers release the frame. */
#define FS_ROT_SPARES 2

typedef struct {
    uint32_t phys, virt, size;  /* rmem buffer, phys 0: none */
    void *owner;                /* frame record that points at it, NULL: free */
    uint32_t orig_phys, orig_virt; /* the record's capture buffer */
} FsRotSpare;

typedef struct {
    uint32_t cfg;           /* FS_ROT_CFG, written by SetChnRotate */
    /* spares: under lock (dequeue thread, frame release, DestroyChn) */
    pthread_mutex_t lock;
    FsRotSpare spare[FS_ROT_SPARES];
    int spares_out;         /* spares with an owner (read without lock) */
    int spare_failed;       /* rmem allocation failed: copy back only */
    uint32_t stats_direct;  /* frames rotated into a spare */
    /* dequeue thread only (and DestroyChn, once the thread has stopped) */
    uint8_t *scratch;
    size_t   scratch_size;
    uint32_t warned_cfg;    /* cfg the warning was printed for */
    int      warned;
    uint32_t announced_cfg; /* cfg the start line was printed for */
    int      announced;
    uint32_t stats_frames;
    uint64_t stats_us;
    uint64_t stats_rot_us;  /* nv12_rotate() alone, without flush + copy */
    uint32_t stats_max_us;
    uint32_t stats_total;
} FsRotate;

static FsRotate g_fs_rotate[FS_MAX_CHANNELS] = {
    [0 ... FS_MAX_CHANNELS - 1] = { .lock = PTHREAD_MUTEX_INITIALIZER },
};

/* Spares a channel may use: OPENIMP_FS_ROTATE_SPARES=1 or 2, default 0
 * (always copy back). Opt-in because a spare is one more frame of rmem,
 * taken at the first rotated frame: on a T23N with a 1080p main stream
 * (cam .23, 2026-11-06) a 960x544 spare left the main encoder's later
 * 2 MB "t23-helix-emc" block without room and the main stream did not
 * start. Where rmem has room it saves the copy back (T23N 704x576: 3.9 ->
 * 3.0 ms per frame). */
static int fs_rotate_spares(void)
{
    static int n = -1;

    if (n < 0) {
        const char *e = getenv("OPENIMP_FS_ROTATE_SPARES");

        n = e && e[0] >= '0' && e[0] <= '9' ? e[0] - '0' : 0;
        if (n > FS_ROT_SPARES)
            n = FS_ROT_SPARES;
    }
    return n;
}

/* A spare is taken from rmem only while the largest free block stays at
 * least this big afterwards: the spares come after the stream has started
 * and must not take the room of a later OSD region or JPEG buffer. */
#define FS_ROT_RMEM_HEADROOM (1024u * 1024u)

/* Frees the spares nobody holds; under r->lock. */
static void fs_rotate_free_spares_locked(FsRotate *r)
{
    int i;

    for (i = 0; i < FS_ROT_SPARES; i++) {
        FsRotSpare *sp = &r->spare[i];

        if (sp->phys && !sp->owner) {
            DMA_FreePhys(sp->phys);
            memset(sp, 0, sizeof(*sp));
        }
    }
}

/* A free spare of at least size bytes for frame record f, marked as owned
 * by it; allocates one when fewer than FS_ROT_SPARES exist. NULL: take
 * the copy back path. Dequeue thread only. */
static FsRotSpare *fs_rotate_take_spare(int chn, FsRotate *r, void *f,
                                        uint32_t size)
{
    FsRotSpare *sp = NULL;
    IMPDMABufferInfo info;
    size_t largest = 0;
    int i, slot = -1, n = fs_rotate_spares();

    pthread_mutex_lock(&r->lock);
    for (i = 0; i < n; i++) {
        FsRotSpare *c = &r->spare[i];

        if (c->owner)
            continue;
        if (c->phys && c->size < size) {    /* geometry changed */
            DMA_FreePhys(c->phys);
            memset(c, 0, sizeof(*c));
        }
        if (c->phys) {
            sp = c;
            break;
        }
        if (slot < 0)
            slot = i;
    }
    if (sp) {
        sp->owner = f;
        r->spares_out++;
    }
    pthread_mutex_unlock(&r->lock);
    if (sp || slot < 0 || r->spare_failed)
        return sp;

    /* No free spare: allocate one more (outside the lock; only this
     * thread fills empty slots), if rmem keeps its headroom. */
    if (DMA_RmemStats(NULL, NULL, &largest) == 0 &&
        largest < (size_t)size + FS_ROT_RMEM_HEADROOM) {
        r->spare_failed = 1;
        fprintf(stderr, "[FS] rotate ch%d: rotate buffer %d not taken (%u "
                "bytes, largest free rmem block %zu): copying back when it "
                "is busy\n", chn, slot + 1, size, largest);
        return NULL;
    }
    memset(&info, 0, sizeof(info));
    if (DMA_AllocDescriptor(&info, (int)size, "fs_rotate") < 0 ||
        !info.phys_addr || !info.virt_addr) {
        r->spare_failed = 1;
        fprintf(stderr, "[FS] rotate ch%d: no rmem for rotate buffer %d (%u "
                "bytes): copying back when it is busy\n", chn, slot + 1, size);
        return NULL;
    }
    pthread_mutex_lock(&r->lock);
    sp = &r->spare[slot];
    sp->phys = info.phys_addr;
    sp->virt = info.virt_addr;
    sp->size = size;
    sp->owner = f;
    r->spares_out++;
    pthread_mutex_unlock(&r->lock);
    return sp;
}

static void fs_rotate_point(uint8_t *f, uint32_t phys, uint32_t virt)
{
    memcpy(f + FS_FRAME_PHYS, &phys, 4);
    memcpy(f + FS_FRAME_VIRT, &virt, 4);
#if defined(FS_FRAME_DIRECT_PHYS)
    memcpy(f + FS_FRAME_DIRECT_PHYS, &phys, 4);
#endif
}

/* kernel_interface.c: frame record of channel chn released by the
 * consumers, before it is queued to the driver again (and before a
 * callback-backed pool hands it back). Puts the capture buffer back into
 * a record that points at a spare. Any thread. */
void openimp_fs_rotate_release(int chn, void *frame)
{
    FsRotate *r;
    int i;

    if (chn < 0 || chn >= FS_MAX_CHANNELS || !frame)
        return;
    r = &g_fs_rotate[chn];
    if (!__atomic_load_n(&r->spares_out, __ATOMIC_RELAXED))
        return;
    pthread_mutex_lock(&r->lock);
    for (i = 0; i < FS_ROT_SPARES; i++) {
        FsRotSpare *sp = &r->spare[i];

        if (sp->owner == frame) {
            fs_rotate_point(frame, sp->orig_phys, sp->orig_virt);
            sp->owner = NULL;
            r->spares_out--;
            break;
        }
    }
    pthread_mutex_unlock(&r->lock);
}

/* kernel_interface.c VBMDestroyPool: the channel's frame records are gone
 * (a new pool writes fresh ones), so every spare is free again. */
void openimp_fs_rotate_pool_gone(int chn)
{
    FsRotate *r;
    int i;

    if (chn < 0 || chn >= FS_MAX_CHANNELS)
        return;
    r = &g_fs_rotate[chn];
    pthread_mutex_lock(&r->lock);
    for (i = 0; i < FS_ROT_SPARES; i++)
        r->spare[i].owner = NULL;
    r->spares_out = 0;
    pthread_mutex_unlock(&r->lock);
}

static int fs_rotate_stats(void)
{
    static int enabled = -1;

    if (enabled < 0) {
        const char *e = getenv("OPENIMP_FS_ROTATE_STATS");

        enabled = e && e[0] && e[0] != '0';
    }
    return enabled;
}

static uint64_t fs_rotate_now_us(void)
{
    struct timespec ts;

    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (uint64_t)ts.tv_sec * 1000000u + (uint64_t)ts.tv_nsec / 1000u;
}

static void fs_rotate_warn(int chn, FsRotate *r, const char *why,
                           uint32_t a, uint32_t b)
{
    if (r->warned)
        return;
    r->warned = 1;
    fprintf(stderr, "[FS] rotate ch%d disabled for this geometry: %s (%u, %u)\n",
            chn, why, a, b);
}

/* Called for every dequeued capture buffer of channel chn, while the
 * buffer is still private to the dequeue thread. */
void openimp_fs_rotate_capture(int chn, void *frame)
{
    uint8_t *f = frame;
    FsRotate *r;
    int mode;
    uint32_t cfg, w, h, ow, oh, fw, fh, pixfmt, size, virt, need, flag = 1;
    uint64_t t0 = 0, t1 = 0;
    FsRotSpare *spare;

    if (chn < 0 || chn >= FS_MAX_CHANNELS || !f)
        return;
    r = &g_fs_rotate[chn];
    cfg = __atomic_load_n(&r->cfg, __ATOMIC_ACQUIRE);
    mode = FS_ROT_CFG_MODE(cfg);
    if (cfg != r->warned_cfg) {
        r->warned_cfg = cfg;
        r->warned = 0;
        r->spare_failed = 0;    /* new geometry: try the spares again */
    }
    if (mode == NV12_ROT_NONE) {
        if (r->scratch) {
            free(r->scratch);
            r->scratch = NULL;
            r->scratch_size = 0;
        }
        pthread_mutex_lock(&r->lock);
        fs_rotate_free_spares_locked(r);
        pthread_mutex_unlock(&r->lock);
        r->spare_failed = 0;
        return;
    }
    w = FS_ROT_CFG_WIDTH(cfg);
    h = FS_ROT_CFG_HEIGHT(cfg);
    if (nv12_rotate_out_dims(mode, w, h, &ow, &oh) != 0)
        return;
    /* not expected (the record is released before its QBUF), but never
     * rotate from a spare or lose the capture buffer's address */
    openimp_fs_rotate_release(chn, f);
    memcpy(&fw, f + FS_FRAME_WIDTH, 4);
    memcpy(&fh, f + FS_FRAME_HEIGHT, 4);
    memcpy(&pixfmt, f + FS_FRAME_PIXFMT, 4);
    memcpy(&size, f + FS_FRAME_SIZE, 4);
    memcpy(&virt, f + FS_FRAME_VIRT, 4);
    need = (uint32_t)nv12_rotate_frame_size(w, h);
    if (pixfmt != FS_FOURCC_NV12 && pixfmt != FS_FOURCC_NV21 &&
        pixfmt != PIX_FMT_NV12 && pixfmt != PIX_FMT_NV21) {
        fs_rotate_warn(chn, r, "pixel format is not NV12/NV21", pixfmt, 0);
        return;
    }
    /* The record holds the landscape size until the first rotated frame,
     * the rotated one afterwards. */
    if (!((fw == w && fh == h) || (fw == ow && fh == oh))) {
        fs_rotate_warn(chn, r, "channel size differs from SetChnRotate",
                       fw, fh);
        return;
    }
    if (!virt || size < need) {
        fs_rotate_warn(chn, r, "capture buffer too small", size, need);
        return;
    }
    spare = fs_rotate_take_spare(chn, r, f, size);
    if (!spare && r->scratch_size < need) {
        void *p = NULL;

        free(r->scratch);
        r->scratch = NULL;
        r->scratch_size = 0;
        if (posix_memalign(&p, 64, need) != 0) {
            fs_rotate_warn(chn, r, "no memory for the rotate buffer", need, 0);
            return;
        }
        r->scratch = p;
        r->scratch_size = need;
    }
    if (!r->announced || r->announced_cfg != cfg) {
        r->announced = 1;
        r->announced_cfg = cfg;
        fprintf(stderr, "[FS] rotate ch%d: %ux%u -> %ux%u mode %d (software, %s, %s)\n",
                chn, w, h, ow, oh, mode,
                nv12_rotate_get_impl() == 1 ? "MXU2" : "C",
                spare ? "into a spare buffer" : "copy back");
    }
    if (fs_rotate_stats())
        t0 = fs_rotate_now_us();

    /* ISP DMA wrote the buffer: drop stale cached lines before reading;
     * write the rotated picture back before OSD (IPU) / AVPU DMA read it. */
    (void)DMA_RmemFlushCache((void *)(uintptr_t)virt, need, 2);
    if (spare) {
        /* straight into the spare; the record points there until the
         * consumers release it (openimp_fs_rotate_release) */
        nv12_rotate((const uint8_t *)(uintptr_t)virt,
                    (uint8_t *)(uintptr_t)spare->virt, w, h, mode);
        if (t0)
            t1 = fs_rotate_now_us();
        (void)DMA_RmemFlushCache((void *)(uintptr_t)spare->virt, need, 1);
        memcpy(&spare->orig_phys, f + FS_FRAME_PHYS, 4);
        spare->orig_virt = virt;
        fs_rotate_point(f, spare->phys, spare->virt);
        if (t0)
            r->stats_direct++;
    } else {
        nv12_rotate((const uint8_t *)(uintptr_t)virt, r->scratch, w, h, mode);
        if (t0)
            t1 = fs_rotate_now_us();
        memcpy((void *)(uintptr_t)virt, r->scratch, need);
        (void)DMA_RmemFlushCache((void *)(uintptr_t)virt, need, 1);
    }

    memcpy(f + FS_FRAME_WIDTH, &ow, 4);
    memcpy(f + FS_FRAME_HEIGHT, &oh, 4);
#if defined(FS_FRAME_ROTATE_FLAG)
    memcpy(f + FS_FRAME_ROTATE_FLAG, &flag, 4);
#else
    (void)flag;   /* the T21/T23 records have no rotate_osdflag */
#endif

    if (t0) {
        uint32_t dt = (uint32_t)(fs_rotate_now_us() - t0);

        r->stats_us += dt;
        r->stats_rot_us += t1 - t0;
        if (dt > r->stats_max_us)
            r->stats_max_us = dt;
        /* first frame at once, then every 100 frames */
        if (++r->stats_frames == 100u || r->stats_total++ == 0u) {
            fprintf(stderr, "[FS] rotate ch%d %ux%u mode %d: avg %u us (rotate %u us, %s) "
                    "max %u us /frame, %u/%u into a spare\n",
                    chn, w, h, mode, (uint32_t)(r->stats_us / r->stats_frames),
                    (uint32_t)(r->stats_rot_us / r->stats_frames),
                    nv12_rotate_get_impl() == 1 ? "MXU2" : "C", r->stats_max_us,
                    r->stats_direct, r->stats_frames);
            r->stats_direct = 0;
            r->stats_frames = 0;
            r->stats_us = 0;
            r->stats_rot_us = 0;
            r->stats_max_us = 0;
        }
    }
}

/* Vendor: stores rotTo90 and the pre-rotation size, returns 0; to be
 * called before the channel is created, with the encoder channel set to
 * the rotated size. Here it also takes effect on a running channel from
 * its next frame. */
#if defined(PLATFORM_T20) || defined(PLATFORM_T21) || defined(PLATFORM_T23) || \
    defined(PLATFORM_T30)
/* Largest rotated picture on T10/T20/T21/T23/T30: 704x576 (D1). T31 rotates
 * 1280x704 in ~9 ms on 1.5 GHz; the ~1 GHz T10/T20/T21 cores with slower
 * DDR need about 15-20 ms per megapixel, so a 720p main stream would cost
 * ~25 % CPU at 15 fps and 1080p ~50-60 %. OPENIMP_FS_ROTATE_MAX_PIXELS
 * overrides the cap (tests only). */
#define FS_ROT_T21_MAX_W 704u
#define FS_ROT_T21_MAX_H 576u
/* T30 (XBurst1 with MXU2, T30X lab camera 2026-11-05, idle, MXU2 path):
 * rot90 1280x720 8.6-10.6 ms, 1920x1080 22-24 ms per frame, plus the copy
 * back over the capture buffer.  At 15 fps 720p costs about 20 % CPU, a
 * 1088x1920 portrait main about 45 %, so the cap is 1280x720 pixels. */
#define FS_ROT_T30_MAX_W 1280u
#define FS_ROT_T30_MAX_H 720u
/* T23 (XBurst1 without MXU, C kernel, T23N lab cameras 2026-11-06): the
 * banded C kernel costs 10.3-11.5 ms per 1280x720 frame (whole hook) and
 * 15.3 % process CPU at 15 fps with 15/15 fps delivered, so the cap is
 * 1280x720 like the T30.  Memory is the other limit: a rotated 720p channel
 * next to a 1080p main stream does not fit the rmem of a 1080p sensor
 * camera, the encoder channel creation then fails visibly. */
#define FS_ROT_T23_MAX_W 1280u
#define FS_ROT_T23_MAX_H 720u
#if defined(PLATFORM_T30)
#define FS_ROT_MAX_W FS_ROT_T30_MAX_W
#define FS_ROT_MAX_H FS_ROT_T30_MAX_H
#elif defined(PLATFORM_T23)
#define FS_ROT_MAX_W FS_ROT_T23_MAX_W
#define FS_ROT_MAX_H FS_ROT_T23_MAX_H
#else
#define FS_ROT_MAX_W FS_ROT_T21_MAX_W
#define FS_ROT_MAX_H FS_ROT_T21_MAX_H
#endif
#define FS_ROT_MAX_PIXELS (FS_ROT_MAX_W * FS_ROT_MAX_H)

static uint32_t fs_rotate_max_pixels(void)
{
    static uint32_t max_pixels;

    if (!max_pixels) {
        const char *e = getenv("OPENIMP_FS_ROTATE_MAX_PIXELS");
        unsigned long v = e && e[0] ? strtoul(e, NULL, 0) : 0;

        max_pixels = v && v <= 4096ul * 4096ul ? (uint32_t)v
                                               : FS_ROT_MAX_PIXELS;
    }
    return max_pixels;
}
#endif

int IMP_FrameSource_SetChnRotate(int chnNum, int rotTo90, int width, int height)
{
    FsRotate *r;
    int mode = rotTo90 & 0xff;
    uint32_t ow, oh;

    if (chnNum < 0 || chnNum >= FS_MAX_CHANNELS) return -1;
    r = &g_fs_rotate[chnNum];
    if (mode == NV12_ROT_NONE) {
        __atomic_store_n(&r->cfg, FS_ROT_CFG(NV12_ROT_NONE, 0, 0),
                         __ATOMIC_RELEASE);
        return 0;
    }
    if (nv12_rotate_out_dims(mode, 1, 1, &ow, &oh) != 0 ||
        width <= 0 || height <= 0 || width > 4096 || height > 4096 ||
        ((width | height) & 1)) {
        fprintf(stderr, "[FS] SetChnRotate ch%d: unsupported rotTo90=%d %dx%d\n",
                chnNum, mode, width, height);
        return -1;
    }
#if defined(PLATFORM_T20) || defined(PLATFORM_T21) || defined(PLATFORM_T23) || \
    defined(PLATFORM_T30)
    if ((width | height) & 15) {
        fprintf(stderr, "[FS] SetChnRotate ch%d: %dx%d not rotated: width "
                "and height must be multiples of 16 on this SoC\n",
                chnNum, width, height);
        return -1;
    }
    if ((uint32_t)width * (uint32_t)height > fs_rotate_max_pixels()) {
        fprintf(stderr, "[FS] SetChnRotate ch%d: %dx%d not rotated: software "
                "rotation is limited to %u pixels (sub stream) on this SoC "
                "for CPU load; the stream stays unrotated\n",
                chnNum, width, height, fs_rotate_max_pixels());
        return -1;
    }
#endif
#if defined(PLATFORM_T23)
    /* The T23 core has no COP2 (no MXU), and the T23 kernel does not
     * answer a COP2 instruction with SIGILL: its CU2 handler restores the
     * MXU context and oopses, and the watchdog resets the board (device
     * 2026-11-05: one lu1q from user space, sled kernel_oops in
     * xburst_cop2_restore). The SIGILL-guarded MXU2 selftest must never
     * run here: fix the C path before the first rotated frame. */
    nv12_rotate_set_impl(0);
#endif
    {
        /* On a running channel (a rotated frame went out) the frame record
         * and the encoder carry the rotated size: 90 <-> 270 keeps it, a
         * change to or from 180 does not (0 is the documented way back). */
        uint32_t cur = __atomic_load_n(&r->cfg, __ATOMIC_ACQUIRE);
        int cmode = FS_ROT_CFG_MODE(cur);
        uint32_t cw, ch;

        if (r->announced && cmode != NV12_ROT_NONE &&
            nv12_rotate_out_dims(cmode, 1, 2, &cw, &ch) == 0 &&
            nv12_rotate_out_dims(mode, 1, 2, &ow, &oh) == 0 &&
            (cw != ow || ch != oh)) {
            fprintf(stderr, "[FS] SetChnRotate ch%d: rotTo90 %d -> %d changes "
                    "the output size of a running channel; disable the "
                    "channel (or set 0) first\n", chnNum, cmode, mode);
            return -1;
        }
    }
    __atomic_store_n(&r->cfg, FS_ROT_CFG(mode, width, height),
                     __ATOMIC_RELEASE);
    return 0;
}

/*
 * OpenIMP extras (docs/OPENIMP_BEYOND_VENDOR.md, #212): a streamer binds
 * these weakly to learn whether SetChnRotate really rotates in this libimp
 * and within which envelope.  OpenIMP_Cap_FsRotate is defined only in builds
 * with the software rotation (T31, T10/T20/T21, T23, T30); I2D SoCs have
 * OpenIMP_Cap_I2dRotate.
 *
 * OpenIMP_FS_RotateLimits: 0 and the envelope SetChnRotate accepts for the
 * channel (pre-rotation pixels at most *max_w x *max_h, both sides multiples
 * of *align, *max_fps 0 = no frame-rate cap), -1 for an invalid channel.
 */
const int OpenIMP_Cap_FsRotate = 1;

int OpenIMP_FS_RotateLimits(int chn, int *max_w, int *max_h, int *max_fps,
                            int *align)
{
    uint32_t w = 4096u, h = 4096u, a = 2u;

    if (chn < 0 || chn >= FS_MAX_CHANNELS)
        return -1;
#if defined(PLATFORM_T20) || defined(PLATFORM_T21) || defined(PLATFORM_T23) || \
    defined(PLATFORM_T30)
    w = FS_ROT_MAX_W;
    h = fs_rotate_max_pixels() / w;
    a = 16u;
#endif
    if (max_w) *max_w = (int)w;
    if (max_h) *max_h = (int)h;
    if (max_fps) *max_fps = 0;
    if (align) *align = (int)a;
    return 0;
}

/* DestroyChn: the dequeue thread has stopped (the channel is not
 * running), so its scratch buffer can go. The SetChnRotate setting stays,
 * as it is made before CreateChn. */
static void fs_rotate_release(int chn)
{
    FsRotate *r;
    int i;

    if (chn < 0 || chn >= FS_MAX_CHANNELS)
        return;
    r = &g_fs_rotate[chn];
    free(r->scratch);
    r->scratch = NULL;
    r->scratch_size = 0;
    /* DisableChn destroyed the pool (openimp_fs_rotate_pool_gone): no
     * record points at a spare any more */
    pthread_mutex_lock(&r->lock);
    for (i = 0; i < FS_ROT_SPARES; i++)
        r->spare[i].owner = NULL;
    r->spares_out = 0;
    fs_rotate_free_spares_locked(r);
    r->spare_failed = 0;
    r->announced = 0;
    pthread_mutex_unlock(&r->lock);
}
#else
/* No rotation path on this SoC: report failure for rotTo90 != 0 so callers
 * keep the stream unrotated with matching encoder dimensions. */
int IMP_FrameSource_SetChnRotate(int chnNum, int rotTo90, int width, int height)
{
    (void)width; (void)height;
    if (chnNum < 0 || chnNum >= FS_MAX_CHANNELS) return -1;
    return (rotTo90 & 0xff) == 0 ? 0 : -1;
}
#endif

int IMP_FrameSource_ChnStatQuery(int chnNum, IMPFSChannelState *stat)
{
    if (chnNum < 0 || chnNum >= FS_MAX_CHANNELS || stat == NULL) return -1;
    /* stat is an IMPFSChnState enum (4 bytes); vendor stores the channel
     * state word (chan + 0x1c: 0 closed, 1 created, 2 running). The former
     * 64-byte memset overran the caller's variable. */
    *(int32_t *)stat = fs_chan_get_state(chnNum);
    return 0;
}

/* IMP_FrameSource_SetPool / IMP_FrameSource_ClearPoolId live in
 * src/video/imp_mempool.c (T77); no duplicate definition here. */

#if defined(FS_EXT_SW)
/* ---------------------------------------------------------------------
 * FS_EXT_CHANNEL + IMP_FrameSource_SetSource (#370).
 *
 * libimp 1.1.6 (T31): EnableChn of an ext channel (attr.type 1) opens no
 * frame device and starts no thread; it creates the frame pool and a slot
 * table (chn + 0x23c) and marks the channel running.  The capture thread of
 * every physical channel then walks all channels after each captured frame
 * (0x9a654): for one that is enabled, of type ext and whose source
 * (chn + 0x240) is this channel, it takes a free slot, scales the frame
 * into that pool frame with nv12_scaler_16 (NV12; YUYV/RGBA/HSV only same
 * size or through sw_resize), copies the time stamp and hands the frame to
 * the ext channel's group (encoder, IVS).  No free slot: the frame is
 * skipped.
 *
 * libimp 1.0.5 (T30, 0xdd... on_framesource_group_data_update): the same
 * structure, but only the data update of channel 0 walks the channels, it
 * takes every enabled ext channel (the SetSource table is not read), and the
 * picture is cut out and scaled with sw_resize (c_resize_c, bilinear in 1/16
 * steps) using the ext channel's own crop attribute; GetFrame on the ext
 * channel serves its depth list like on a physical channel.
 *
 * Here the same runs from VBMKernelDequeue (openimp_fs_ext_feed) into an
 * ext VBM pool (VBMExtFill); the encoder pulls it with VBMGetFrame as from
 * a physical channel, IVS gets its copy through the capture hook.  NV12 and
 * NV21 only (the scaler is the same for both); other formats fail EnableChn.
 * ------------------------------------------------------------------- */
#include "dma_alloc.h"

#define FS_EXT_REC_W     0x08
#define FS_EXT_REC_H     0x0c
#define FS_EXT_REC_FMT   0x10
#define FS_EXT_REC_SIZE  0x14
#define FS_EXT_REC_VIRT  0x1c
#define FS_EXT_REC_TS    0x20   /* T31 record: int64 time stamp */

extern void openimp_t31_ivs_capture(int fs_chn, const void *frame)
    __attribute__((weak));

static uint32_t fs_ext_u32(const void *rec, unsigned int off)
{
    uint32_t v;

    memcpy(&v, (const uint8_t *)rec + off, sizeof(v));
    return v;
}

static int fs_ext_is_nv12(uint32_t f)
{
    return f == PIX_FMT_NV12 || f == PIX_FMT_NV21 ||
           f == 0x3231564eu || f == 0x3132564eu;
}

/* Bytes of an NV12 picture in the capture layout: pitch = width, chroma
 * after ALIGN16(height) luma lines. */
static uint32_t fs_ext_nv12_bytes(uint32_t w, uint32_t h)
{
    return w * ((h + 15u) & ~15u) + w * (h / 2u);
}

/* libimp nv12_scaler_16 (0x23fb0): steps in 1/16 pixel, (src << 4) / dst;
 * a luma sample is the 4x4 box mean around ((i * step) >> 4) + 1, except in
 * the last 15 rows and columns (nearest sample there); chroma pairs are
 * nearest samples.  A height that is not a multiple of 16 gets the last
 * luma line repeated 8 times and the last chroma line 4 times below it.
 * Sample positions are clamped to the picture here (libimp reads one past
 * the last row/column at 1:1). */
#if defined(PLATFORM_T31)
void openimp_fs_ext_nv12_scale(const uint8_t *src, uint32_t sw, uint32_t sh,
                               uint8_t *dst, uint32_t dw, uint32_t dh)
{
    const uint8_t *suv = src + ((sh + 15u) & ~15u) * sw;
    uint8_t *duv = dst + ((dh + 15u) & ~15u) * dw;
    uint32_t xs = (sw << 4) / dw, ys = (sh << 4) / dh;
    uint32_t x, y, sx, sy, n;

    for (y = 0; y < dh; y++) {
        uint8_t *d = dst + y * dw;
        int box_row;

        sy = ((y * ys) >> 4) + 1u;
        if (sy > sh - 1u)
            sy = sh - 1u;
        box_row = y + 15u <= dh && sy + 2u < sh;
        for (x = 0; x < dw; x++) {
            sx = ((x * xs) >> 4) + 1u;
            if (sx > sw - 1u)
                sx = sw - 1u;
            if (box_row && x + 15u <= dw && sx + 2u < sw) {
                const uint8_t *r0 = src + (sy - 1u) * sw + sx - 1u;
                const uint8_t *r1 = r0 + sw, *r2 = r1 + sw, *r3 = r2 + sw;
                unsigned int sum = r0[0] + r0[1] + r0[2] + r0[3] +
                                   r1[0] + r1[1] + r1[2] + r1[3] +
                                   r2[0] + r2[1] + r2[2] + r2[3] +
                                   r3[0] + r3[1] + r3[2] + r3[3];

                d[x] = (uint8_t)(sum >> 4);
            } else {
                d[x] = src[sy * sw + sx];
            }
        }
    }
    for (y = 0; y < dh / 2u; y++) {
        uint8_t *d = duv + y * dw;

        sy = ((y * ys) >> 4) + 1u;
        if (sy > sh / 2u - 1u)
            sy = sh / 2u - 1u;
        for (x = 0; x < dw / 2u; x++) {
            const uint8_t *s;

            sx = ((x * xs) >> 4) + 1u;
            if (sx > sw / 2u - 1u)
                sx = sw / 2u - 1u;
            s = suv + sy * sw + 2u * sx;
            d[2u * x] = s[0];
            d[2u * x + 1u] = s[1];
        }
    }
    if (dh & 15u) {
        uint32_t lines = ((dh + 15u) & ~15u) - dh;

        for (n = 0; n < 8u && n < lines; n++)
            memcpy(dst + (dh + n) * dw, dst + (dh - 1u) * dw, dw);
        for (n = 0; n < 4u && n < lines / 2u; n++)
            memcpy(duv + (dh / 2u + n) * dw, duv + (dh / 2u - 1u) * dw, dw);
    }
}
#endif /* PLATFORM_T31 */

#if defined(PLATFORM_T30)
/* Table entries (uint16) c_resize_c needs for a dw x dh_al destination. */
#define FS_EXT_TAB_ENTRIES(dw, dh) (4u * (uint32_t)(dw) + 4u * (uint32_t)(dh))

/* One sample position of c_resize_c: x = i * (src / dst) in float, weight
 * of the next sample (x - floor(x)) * 16 + 0.5 truncated (0..16). */
static unsigned int fs_ext_pos(unsigned int i, int src, int dst, int *ix)
{
    float fx = (float)i * ((float)src / (float)dst);
    int k = (int)fx;

    *ix = k;
    return (unsigned int)(int)((double)((fx - (float)k) * 16.0f) + 0.5);
}

/* libimp 1.0.5 c_resize_c (0x39750), sw_resize on a machine without SIMD128:
 * NV12 -> NV12, optional crop, bilinear with 4-bit weights.
 *   src, p3   source picture and its pitch (= width)
 *   p4        source height, 16-aligned
 *   dst, p5, p6  destination, width, 16-aligned height
 *   crop      crop enabled; p8 = pitch * top + left, p9 / p10 = width and
 *             16-aligned height of the cut-out
 *   tab       FS_EXT_TAB_ENTRIES(p5, p6) uint16
 * The tables are laid out as in libimp: weight of x0 (16 - w), weight of x1
 * (w), vertical (16 - w), vertical w, x0, x1, y0, y1.  The chroma rows start
 * at pitch * (p4 - (p8 / (2 * pitch))) below the cut-out origin (libimp).
 * 1280x720 -> 1280x960 is libimp's nearest-row special case. */
void openimp_fs_ext_resize_c(const uint8_t *src, uint8_t *dst, int p3, int p4,
                             int p5, int p6, int crop, int p8, int p9, int p10,
                             uint16_t *tab)
{
    const uint8_t *s = src;
    int cw = p3, chh = p4, y0off, hh, i, j;
    uint16_t *wa = tab, *wb = wa + p5, *vc = wb + p5, *vd = vc + p6;
    uint16_t *e = vd + p6, *f = e + p5, *g = f + p5, *h = g + p6;

    y0off = p4 - p8 / (p3 * 2);
    if (crop) {
        s = src + p8;
        chh = p10;
        cw = p9;
    }
    hh = chh >> 1;

    if (cw == p5 && chh == p6) {
        const uint8_t *cs;
        uint8_t *cd = dst + (size_t)cw * chh;

        for (j = 0; j < chh; j++)
            memcpy(dst + (size_t)j * cw, s + (size_t)j * p3, (size_t)cw);
        cs = s + (size_t)p3 * y0off;
        for (j = 0; j < hh; j++)
            memcpy(cd + (size_t)j * cw, cs + (size_t)j * p3, (size_t)cw);
        return;
    }
    if (cw == 0x500 && p5 == 0x500 && chh == 0x2d0 && p6 == 0x3c0) {
        for (j = 0; j < 0x3c0; j++)
            memcpy(dst + (size_t)j * 0x500, s + (size_t)(int)((float)j * 0.75f) * p3,
                   0x500);
        for (j = 0; j < 0x1e0; j++)
            memcpy(dst + (size_t)0x500 * 0x3c0 + (size_t)j * 0x500,
                   s + (size_t)p3 * chh + (size_t)(int)((float)j * 0.75f) * p3, 0x500);
        return;
    }

    /* luma tables */
    for (i = 0; i < p5; i++) {
        int k;
        unsigned int w = fs_ext_pos((unsigned int)i, cw, p5, &k);

        wb[i] = (uint16_t)w;
        wa[i] = (uint16_t)(16u - w);
        e[i] = (uint16_t)k;
        f[i] = (uint16_t)(k < cw - 1 ? k + 1 : k);
    }
    for (j = 0; j < p6; j++) {
        int k;
        unsigned int w = fs_ext_pos((unsigned int)j, chh, p6, &k);

        vd[j] = (uint16_t)w;
        vc[j] = (uint16_t)(16u - w);
        g[j] = (uint16_t)k;
        h[j] = (uint16_t)(k < chh - 1 ? k + 1 : k);
    }
    for (j = 0; j < p6; j++) {
        uint8_t *o = dst + (size_t)j * p5;
        const uint8_t *r0 = s + (size_t)g[j] * p3, *r1 = s + (size_t)h[j] * p3;
        unsigned int wy = vd[j], wc = vc[j];

        for (i = 0; i < p5; i++) {
            unsigned int a = wa[i], b = wb[i];

            if (wy == 0)
                o[i] = (uint8_t)((r0[f[i]] * b + r0[e[i]] * a) >> 4);
            else
                o[i] = (uint8_t)((r1[e[i]] * a * wy +
                                  (r0[f[i]] * b + r0[e[i]] * a) * wc +
                                  r1[f[i]] * b * wy) >> 8);
        }
    }

    /* chroma tables (they reuse the same storage) */
    for (i = 0; i < p5 / 2; i++) {
        int k;
        unsigned int w = fs_ext_pos((unsigned int)i, cw, p5, &k);

        wb[2 * i] = wb[2 * i + 1] = (uint16_t)w;
        wa[2 * i] = wa[2 * i + 1] = (uint16_t)(16u - w);
        e[i] = (uint16_t)k;
        f[i] = (uint16_t)(k < (cw >> 1) - 1 ? k + 1 : k);
    }
    for (j = 0; j < p6 / 2; j++) {
        int k;
        unsigned int w = fs_ext_pos((unsigned int)j, chh, p6, &k);

        vd[j] = (uint16_t)w;
        vc[j] = (uint16_t)(16u - w);
        g[j] = (uint16_t)(y0off + k);
        h[j] = (uint16_t)(k < hh - 1 ? y0off + k + 1 : y0off + k);
    }
    for (j = 0; j < p6 / 2; j++) {
        uint8_t *o = dst + (size_t)p5 * p6 + (size_t)j * p5;
        const uint8_t *r0 = s + (size_t)g[j] * p3, *r1 = s + (size_t)h[j] * p3;
        unsigned int wy = vd[j], wc = vc[j];

        for (i = 0; i < p5; i += 2) {
            const uint8_t *p00 = r0 + 2u * e[i >> 1], *p01 = r0 + 2u * f[i >> 1];
            const uint8_t *p10_ = r1 + 2u * e[i >> 1], *p11 = r1 + 2u * f[i >> 1];
            int c;

            for (c = 0; c < 2; c++) {
                unsigned int a = wa[i + c], b = wb[i + c];

                if (wy == 0)
                    o[i + c] = (uint8_t)((p01[c] * b + p00[c] * a) >> 4);
                else
                    o[i + c] = (uint8_t)((p10_[c] * a * wy +
                                          (p01[c] * b + p00[c] * a) * wc +
                                          p11[c] * b * wy) >> 8);
            }
        }
    }
}

#endif /* PLATFORM_T30 */

struct fs_ext_fill_ctx {
    const uint8_t *src;     /* source frame record */
    int chn;                /* ext channel */
};

static int fs_ext_fill(void *frame, void *arg)
{
    const struct fs_ext_fill_ctx *c = arg;
    uint8_t *f = frame;
    uint32_t sw = fs_ext_u32(c->src, FS_EXT_REC_W);
    uint32_t sh = fs_ext_u32(c->src, FS_EXT_REC_H);
    uint32_t sv = fs_ext_u32(c->src, FS_EXT_REC_VIRT);
    uint32_t dw = fs_ext_u32(f, FS_EXT_REC_W);
    uint32_t dh = fs_ext_u32(f, FS_EXT_REC_H);
    uint32_t dv = fs_ext_u32(f, FS_EXT_REC_VIRT);
    uint32_t dsize = fs_ext_u32(f, FS_EXT_REC_SIZE);
    /* the scalers also write the padding rows of both planes */
    uint32_t need = dw * ((dh + 15u) & ~15u) * 3u / 2u;
    static int announced[FS_MAX_CHANNELS];

    if (!sv || !dv || sw < 4u || sh < 4u || dw < 2u || dh < 2u ||
        dsize < need || !fs_ext_is_nv12(fs_ext_u32(c->src, FS_EXT_REC_FMT)))
        return -1;
#if defined(PLATFORM_T30)
    {
        uint32_t sh_al = (sh + 15u) & ~15u, ch_al;
        int crop = g_fs_ext_t30[c->chn].crop, off = 0, cw = 0;

        if (g_fs_ext_t30[c->chn].tab == NULL)
            return -1;
        ch_al = (uint32_t)((g_fs_ext_t30[c->chn].height + 15) & ~15);
        if (crop) {
            /* libimp does not check the cut-out; reading outside the
             * picture is refused here */
            if (g_fs_ext_t30[c->chn].left < 0 || g_fs_ext_t30[c->chn].top < 0 ||
                g_fs_ext_t30[c->chn].width < 2 || g_fs_ext_t30[c->chn].height < 2 ||
                (uint32_t)g_fs_ext_t30[c->chn].left + (uint32_t)g_fs_ext_t30[c->chn].width > sw ||
                (uint32_t)g_fs_ext_t30[c->chn].top + ch_al > sh_al) {
                static int warned[FS_MAX_CHANNELS];

                if (!warned[c->chn]) {
                    warned[c->chn] = 1;
                    fprintf(stderr, "[FS] ext ch%d: crop (%d,%d) %dx%d is outside the %ux%u source, frames skipped\n",
                            c->chn, g_fs_ext_t30[c->chn].left, g_fs_ext_t30[c->chn].top,
                            g_fs_ext_t30[c->chn].width, g_fs_ext_t30[c->chn].height, sw, sh);
                }
                return -1;
            }
            off = (int)(sw * (uint32_t)g_fs_ext_t30[c->chn].top) + g_fs_ext_t30[c->chn].left;
            cw = g_fs_ext_t30[c->chn].width;
        }
        openimp_fs_ext_resize_c((const uint8_t *)(uintptr_t)sv, (uint8_t *)(uintptr_t)dv,
                                (int)sw, (int)sh_al, (int)dw, (int)((dh + 15u) & ~15u),
                                crop, off, cw, (int)ch_al, g_fs_ext_t30[c->chn].tab);
    }
#else
    openimp_fs_ext_nv12_scale((const uint8_t *)(uintptr_t)sv, sw, sh,
                              (uint8_t *)(uintptr_t)dv, dw, dh);
#endif
    /* AVPU / IVS DMA read the picture from memory */
    (void)DMA_RmemFlushCache((void *)(uintptr_t)dv, need, 1);
    memcpy(f + FS_EXT_REC_TS, c->src + FS_EXT_REC_TS, 8);
    if (openimp_t31_ivs_capture)
        openimp_t31_ivs_capture(c->chn, f);
    if (!announced[c->chn]) {
        announced[c->chn] = 1;
        fprintf(stderr, "[FS] ext ch%d: %ux%u scaled in software from ch%d %ux%u\n",
                c->chn, dw, dh, (int)fs_ext_u32(c->src, 0x04), sw, sh);
    }
    return 0;
}

/* kernel_interface.c VBMKernelDequeue: frame of channel chn was captured
 * (after rotation); fill every enabled ext channel whose source is chn. */
void openimp_fs_ext_feed(int chn, const void *frame)
{
    struct fs_ext_fill_ctx c;
    int e, invalidated = 0;

    if (frame == NULL || gFrameSource == NULL)
        return;
    c.src = frame;
#if defined(PLATFORM_T30)
    /* libimp 1.0.5: only channel 0's data update feeds the ext channels */
    if (chn != 0)
        return;
#endif
    for (e = 0; e < FS_MAX_CHANNELS; e++) {
        if (e == chn || !__atomic_load_n(&g_fs_ext_on[e], __ATOMIC_ACQUIRE))
            continue;
#if !defined(PLATFORM_T30)
        if (__atomic_load_n((int32_t *)(fs_channel_base(e) + 0x240),
                            __ATOMIC_RELAXED) != chn)
            continue;
#endif
        if (!invalidated) {
            /* ISP DMA wrote the source: drop stale cached lines first */
            uint32_t sw = fs_ext_u32(frame, FS_EXT_REC_W);
            uint32_t sh = fs_ext_u32(frame, FS_EXT_REC_H);
            uint32_t sv = fs_ext_u32(frame, FS_EXT_REC_VIRT);

            if (!sv)
                return;
            (void)DMA_RmemFlushCache((void *)(uintptr_t)sv,
                                     fs_ext_nv12_bytes(sw, sh), 2);
            invalidated = 1;
        }
        c.chn = e;
        (void)VBMExtFill(e, fs_ext_fill, &c);
    }
}

/* EnableChn of an ext channel, under g_fs_lock: pool only, no device. */
static int fs_enable_ext_chn(int chn, FsChnCtx *ctx)
{
    uint8_t vbm_fmt[0xd0];
    int count = ctx->attr.nrVBs < 1 ? 1 : ctx->attr.nrVBs;
    int zero = 0;
    Module *m;

#if defined(PLATFORM_T30)
    /* libimp 1.0.5: the pool holds nrVBs plus the frame depth */
    {
        int depth = __atomic_load_n(&ctx->frame_depth, __ATOMIC_RELAXED);

        if (depth > 0)
            count += depth;
    }
#endif
    if (!fs_ext_is_nv12((uint32_t)ctx->attr.pixFmt) ||
        ctx->attr.picWidth < 16 || ctx->attr.picHeight < 2 ||
        (ctx->attr.picHeight & 1)
#if defined(PLATFORM_T30)
        || (ctx->attr.picWidth & 1)
#endif
        ) {
        IMP_LOG_LIMITED(LOG_ERR, "Framesource",
                        "EnableChn(%d): ext channel %dx%d fmt %d: only NV12/NV21 "
                        "with an even height is scaled in software", chn,
                        ctx->attr.picWidth, ctx->attr.picHeight,
                        (int)ctx->attr.pixFmt);
        return -1;
    }
    memset(vbm_fmt, 0, sizeof(vbm_fmt));
    memcpy(vbm_fmt + 0x00, &ctx->attr.picWidth, sizeof(int));
    memcpy(vbm_fmt + 0x04, &ctx->attr.picHeight, sizeof(int));
    memcpy(vbm_fmt + 0x08, &ctx->attr.pixFmt, sizeof(int));
    memcpy(vbm_fmt + 0x0c, &zero, sizeof(int));     /* size from the format */
    memcpy(vbm_fmt + 0x34, &count, sizeof(int));
    if (VBMCreatePool(chn, vbm_fmt, NULL, gFrameSource) < 0) {
        IMP_LOG_LIMITED(LOG_ERR, "Framesource",
                        "EnableChn(%d): cannot create the ext channel pool", chn);
        return -1;
    }
    if (VBMSetExtPool(chn) < 0) {
        VBMDestroyPool(chn);
        return -1;
    }
#if defined(PLATFORM_T30)
    g_fs_ext_t30[chn].tab = malloc(sizeof(uint16_t) *
        FS_EXT_TAB_ENTRIES(ctx->attr.picWidth, (ctx->attr.picHeight + 15) & ~15));
    if (g_fs_ext_t30[chn].tab == NULL) {
        VBMDestroyPool(chn);
        return -1;
    }
    g_fs_ext_t30[chn].crop = ctx->attr.crop.enable != 0;
    g_fs_ext_t30[chn].left = ctx->attr.crop.left;
    g_fs_ext_t30[chn].top = ctx->attr.crop.top;
    g_fs_ext_t30[chn].width = ctx->attr.crop.width;
    g_fs_ext_t30[chn].height = ctx->attr.crop.enable ? ctx->attr.crop.height : 0;
#endif
    ctx->fd = -1;
    m = g_modules[0][chn];
    if (m != NULL) {
        *(uint32_t *)((char *)m + 0x134) = 1;
        *(void **)((char *)m + 0x138) = NULL;
        *(void **)((char *)m + 0x40) = (void *)framesource_bind;
        *(void **)((char *)m + 0x44) = (void *)framesource_unbind;
    }
    FS_FLAG_STORE(ctx->running, 1);
    fs_chan_set_state(chn, 2);
    __atomic_store_n(&g_fs_ext_on[chn], 1, __ATOMIC_RELEASE);
    fprintf(stderr, "[FS] EnableChn(%d): ext channel %dx%d, %d frames, source ch%d\n",
            chn, ctx->attr.picWidth, ctx->attr.picHeight, count,
            (int)__atomic_load_n((int32_t *)(fs_channel_base(chn) + 0x240),
                                 __ATOMIC_RELAXED));
    return 0;
}
#endif /* FS_EXT_SW */
