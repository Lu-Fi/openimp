/* #2720: what three encoder settings do to the picture the engine gets (T32 and T33, the real encoder core).
 *  size:     a source picture larger than the channel is scaled to it (stock on_encoder_group_data_update, c_resize_c):
 *            the engine reads the scaled picture, whatever SetChnResizeMode says
 *  pool:     the buffers of a bound channel come from its pool, a full pool fails CreateChn (__jz_video_vbm_malloc)
 *  sections: SetMultiSectionMode / SetIvpuBsSize reach the engine's job and the size of the stream buffer (EncoderInit)
 */
#define _GNU_SOURCE
#include <pthread.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <sys/mman.h>
#include <time.h>

#include "imp/imp_encoder.h"
#include "t32/openimp_t32_fs.h"
#include "t32/openimp_t32_hera.h"
#include "t32/openimp_t32_ioctl.h"
#include "t32/openimp_t32_vpu.h"
#include "t32/openimp_t33_resize.c"
#include "t32/openimp_t33_sections.h"

extern OpenIMP_T32_FrameSink enc_layer_sink;
extern void *enc_layer_ctx;
extern uint32_t enc_layer_pool_bytes, enc_layer_common_bytes, enc_layer_pool_room;
extern int enc_layer_pool_id;

static int fails, pool = -1, ms_on = 1, ms_kb = T33_MS_KB_DEFAULT;
static uint32_t ivpu = T33_BS_IVPU_DEFAULT;
static volatile unsigned jobs, n_run, n_start;

int IMP_Encoder_GetPool(int chn) { return chn == 0 ? pool : -1; }
void OpenIMP_T32_EncSections(int jpeg, uint32_t jpeg_bs, uint32_t *section_kb, uint32_t *bytes)
{
    (void)jpeg; (void)jpeg_bs;
    t33_sections(ms_on, ms_kb, ivpu, section_kb, bytes);
}

static void check(const char *what, int ok)
{
    printf("%s %s\n", ok ? "ok  " : "FAIL", what);
    fails += !ok;
}

static void done(T32VpuResult *r)
{
    memset(r, 0, sizeof(*r));
    r->status = 1;
    r->output_len = 4000;
}
int OpenIMP_T32_VpuRun(T32VpuChannel *c, uint32_t id, uint32_t pa, T32VpuResult *r)
{
    (void)c; (void)id; (void)pa;
    n_run++;
    done(r);
    return 0;
}
int OpenIMP_T32_VpuStart(T32VpuChannel *c, uint32_t id, uint32_t pa)
{
    (void)c; (void)id; (void)pa;
    n_start++;
    return 0;
}
int OpenIMP_T32_VpuWaitBsFull(T32VpuChannel *c, T32VpuResult *r)
{
    (void)c;
    done(r);
    return 0;
}

#ifndef PLATFORM_T33
static T32HeraH264Pic job;
static uint8_t job_y0, job_y1;                  /* luma the engine reads: left and right half */
size_t t32_hera_h264_list(const T32HeraH264Pic *p, uint32_t *list)
{
    job = *p;
    job_y0 = ((const uint8_t *)(uintptr_t)p->src_y)[p->src_stride * 8u + 16u];
    job_y1 = ((const uint8_t *)(uintptr_t)p->src_y)[p->src_stride * 8u + 320u - 16u];
    jobs++;
    list[0] = list[1] = 0;
    return 1;
}
#else
size_t t33_hera_h264_list(const void *t, uint32_t *list) { (void)t; jobs++; list[0] = list[1] = 0; return 1; }
#endif

size_t t32_h264_escape(uint8_t *dst, const uint8_t *src, size_t len, int *esc);
size_t t32_h264_escape(uint8_t *dst, const uint8_t *src, size_t len, int *esc)
{
    (void)esc;
    memcpy(dst, src, len);
    return len;
}
int t32_rc_init(void);
int t32_rc_init(void) { return 0; }
int t32_rc_reconfig(void);
int t32_rc_reconfig(void) { return 0; }
void t32_rc_free(void);
void t32_rc_free(void) { }
int t32_rc_readback(void);
int t32_rc_readback(void) { return 0; }

static IMPFrameInfo frame;

static void source(uint32_t w, uint32_t h)
{
    uint32_t sz = w * ((h + 15u) & ~15u) * 3u / 2u, x, y;
    uint8_t *p = mmap(NULL, sz, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS | MAP_32BIT, -1, 0);

    for (y = 0; y < h; y++)
        for (x = 0; x < w; x++)
            p[y * w + x] = x < w / 2u ? 40 : 200;
    frame.width = w;
    frame.height = h;
    frame.size = sz;
    frame.pixfmt = PIX_FMT_NV12;
    frame.virAddr = frame.phyAddr = (uint32_t)(uintptr_t)p;
}

static int create(void)
{
    IMPEncoderChnAttr a;

    memset(&a, 0, sizeof(a));
    if (IMP_Encoder_SetDefaultParam(&a, IMP_ENC_PROFILE_AVC_MAIN, IMP_ENC_RC_MODE_FIXQP, 320, 192, 25, 1, 50, 2, 30, 1000) != 0)
        return -2;
    return IMP_Encoder_CreateChn(0, &a);
}

static uint32_t picture(void)
{
    IMPEncoderStream st;
    uint32_t len = 0;
    int i;

    jobs = n_run = n_start = 0;
#ifndef PLATFORM_T33
    memset(&job, 0, sizeof(job));           /* not the last picture's */
#endif
    for (i = 0; i < 100 && !jobs; i++) {
        struct timespec ts = { 0, 5000000 };

        if (i % 10 == 0)
            enc_layer_sink(enc_layer_ctx, 0, &frame);
        nanosleep(&ts, NULL);
    }
    if (IMP_Encoder_PollingStream(0, 300) == 0 && IMP_Encoder_GetStream(0, &st, 0) == 0) {
        for (i = 0; i < (int)st.packCount; i++)
            len += st.pack[i].length;
        (void)IMP_Encoder_ReleaseStream(0, &st);
    }
    return len;
}

static int start(void)
{
    return create() != 0 || IMP_Encoder_RegisterChn(0, 0) != 0 || IMP_Encoder_StartRecvPic(0) != 0 || !enc_layer_sink;
}

static void drop(void)
{
    (void)IMP_Encoder_StopRecvPic(0);
    (void)IMP_Encoder_UnRegisterChn(0);
    (void)IMP_Encoder_DestroyChn(0);
}

int main(void)
{
    uint32_t all, need;

    (void)IMP_Encoder_CreateGroup(0);
    source(320, 192);
    if (start())
        return 2;
    check("same size: coded", picture() != 0);
#ifndef PLATFORM_T33
    check("same size: the engine reads the source picture itself", job.src_y == frame.phyAddr);
    check("default: 2 x 250 KiB sections", job.section_kb == 250 && job.bs1 == job.bs0 + 256000u);
#endif
    check("second picture: coded", picture() != 0);
    source(640, 384);
    check("larger source: coded", picture() != 0);
#ifndef PLATFORM_T33
    check("larger source: the engine reads another, scaled picture", job.src_y && job.src_y != frame.phyAddr && job.src_stride == 320 &&
          job_y0 == 40 && job_y1 == 200);
#endif
    drop();

    all = enc_layer_common_bytes;
    source(320, 192);
    pool = 3;
    check("pool: channel starts", start() == 0 && picture() != 0);
    need = enc_layer_pool_bytes;
    check("pool: bound pool used", enc_layer_pool_id == 3 && need > 20000u);
    printf("     %u bytes in the pool, %u outside (shared stream buffer, stream slots)\n", need, enc_layer_common_bytes - all);
    check("pool: only the engine's shared stream buffer lies outside", enc_layer_common_bytes - all == 512000u);
    drop();
    enc_layer_pool_bytes = 0;
    enc_layer_pool_room = need - 256u;
    check("pool: no room fails CreateChn", create() != 0);
    enc_layer_pool_bytes = 0;
    enc_layer_pool_room = need;
    check("pool: room for all is enough", create() == 0);
    (void)IMP_Encoder_DestroyChn(0);
    pool = -1;

    ms_kb = 100;
    all = enc_layer_common_bytes;
    if (start())
        return 2;
    check("SetMultiSectionMode(1, 100): coded in sections", picture() != 0 && n_start == 1 && n_run == 0);
#ifndef PLATFORM_T33
    check("... the engine stops every 100 KiB", job.section_kb == 100 && job.bs1 == job.bs0 + 102400u);
#endif
    drop();
    need = enc_layer_common_bytes - all;
    ms_on = 0;
    ivpu = 700000;
    all = enc_layer_common_bytes;
    if (start())
        return 2;
    check("SetMultiSectionMode(0), SetIvpuBsSize(700000): one run a picture", picture() != 0 && n_start == 0 && n_run == 1);
#ifndef PLATFORM_T33
    check("... no section stop", job.section_kb == 0 && job.bs1 == 0);
#endif
    check("... the stream buffer has that size", enc_layer_common_bytes - all == need - 204800u + 700000u);
    drop();
    printf("enc_out: %s\n", fails ? "FAIL" : "PASS");
    return fails != 0;
}
