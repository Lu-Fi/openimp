/* Remaining T31 libimp 1.1.6 entry points that no other OpenIMP module
 * covers: encoder fisheye/frame-release/pool helpers, the mempool request
 * API, IMP_OSD_AttachToGroup, the impdbg hooks of AI/AO and
 * IMPPixfmtToString.
 */

#include <pthread.h>
#include <stddef.h>
#include <stdint.h>
#include <string.h>

#include <imp/imp_common.h>
#include <imp/imp_system.h>

#define EXTRAS_ENC_CHANNELS 9      /* NR_MAX_ENC_CHN */

/* Implemented by the encoder module; declared here with opaque pointers so
 * this file does not depend on OpenIMP's generic encoder header layout. */
extern int IMP_Encoder_Query(int encChn, void *stat);
extern int IMP_Encoder_GetStream(int encChn, void *stream, int block);

static pthread_mutex_t extras_lock = PTHREAD_MUTEX_INITIALIZER;

static struct {
    int fisheye;
    int release_num;
    int release_den;
} extras_enc[EXTRAS_ENC_CHANNELS];

static int extras_enc_valid(int channel)
{
    return channel >= 0 && channel < EXTRAS_ENC_CHANNELS;
}

static int extras_enc_created(int channel)
{
    /* IMPEncoderCHNStat is 24 bytes; Query fails for a missing channel */
    uint32_t stat[16];

    return IMP_Encoder_Query(channel, stat) == 0;
}

/* No fisheye correction: in libimp 1.1.6 the flag makes the encoder mark
 * every I picture with the vendor's invisible luma watermark (src/watermark;
 * CreateChn hands it to the codec, openimp_t31_enc_fisheye).  Like libimp it
 * must be set before the channel exists. */
int openimp_t31_enc_fisheye(int encChn)
{
    int enable;

    if (!extras_enc_valid(encChn))
        return 0;
    pthread_mutex_lock(&extras_lock);
    enable = extras_enc[encChn].fisheye;
    pthread_mutex_unlock(&extras_lock);
    return enable;
}

/* DestroyChn: the vendor clears the whole record (1.1.6 0x86954). */
void openimp_t31_enc_chn_reset(int encChn)
{
    if (!extras_enc_valid(encChn))
        return;
    pthread_mutex_lock(&extras_lock);
    memset(&extras_enc[encChn], 0, sizeof(extras_enc[encChn]));
    pthread_mutex_unlock(&extras_lock);
}

int IMP_Encoder_SetFisheyeEnableStatus(int encChn, int enable)
{
    if (!extras_enc_valid(encChn) || extras_enc_created(encChn))
        return -1;
    pthread_mutex_lock(&extras_lock);
    extras_enc[encChn].fisheye = enable != 0;
    pthread_mutex_unlock(&extras_lock);
    return 0;
}

int IMP_Encoder_GetFisheyeEnableStatus(int encChn, int *enable)
{
    if (!extras_enc_valid(encChn) || !enable)
        return -1;
    pthread_mutex_lock(&extras_lock);
    *enable = extras_enc[encChn].fisheye;
    pthread_mutex_unlock(&extras_lock);
    return 0;
}

/* libimp starts a thread that hands the source frame back to FrameSource
 * num/den of a frame interval after it was queued, before the encoder is
 * done with it. OpenIMP's encoder returns every frame as soon as the AVPU
 * has consumed it, so the ratio is recorded but changes nothing. */
int IMP_Encoder_SetFrameRelease(int encChn, int num, int den)
{
    if (!extras_enc_valid(encChn) || !extras_enc_created(encChn))
        return -1;
    pthread_mutex_lock(&extras_lock);
    extras_enc[encChn].release_num = num;
    extras_enc[encChn].release_den = den;
    pthread_mutex_unlock(&extras_lock);
    return 0;
}

/* As stock 1.1.6 (0x1e264, IMP_MemPool_InitPool): the block is reserved in
 * rmem, channels bound with IMP_FrameSource_SetPool / IMP_Encoder_SetPool take
 * their buffers from it (#2721).  A second request for an id fails. */
int IMP_MemPool_InitPool(int pool_id, uint32_t size, int flags);
int IMP_MemPool_Release(int pool_id);
int IMP_MemPool_GetById(int pool_id, void *info_out);
int IMP_FrameSource_ClearPoolId(void);
int IMP_Encoder_ClearPoolId(int encChn);

int IMP_System_MemPoolRequest(int poolId, size_t size, const char *name)
{
    (void)name;
    if (size > INT32_MAX)
        return -1;
    return IMP_MemPool_InitPool(poolId, (uint32_t)size, 0);
}

/* stock 0x1e270: after the release every pool binding goes.  A pool with
 * buffers in use stays (-1). */
int IMP_System_MemPoolFree(int poolId)
{
    uint8_t info[256];

    if (IMP_MemPool_GetById(poolId, info) != 0 || IMP_MemPool_Release(poolId) < 0)
        return -1;
    (void)IMP_FrameSource_ClearPoolId();
    (void)IMP_Encoder_ClearPoolId(0);
    return 0;
}

/* libimp system_attach(): insert "from" between "to" and its current bind
 * source, i.e. src->to becomes src->from->to, rolling back on failure. The
 * encoder resolves its OSD group at RegisterChn/StartRecvPic, so attach the
 * OSD group before starting the channel (the usual order). */
int IMP_OSD_AttachToGroup(IMPCell *from, IMPCell *to)
{
    IMPCell source;

    if (!from || !to)
        return -1;
    if (IMP_System_GetBindbyDest(to, &source) != 0)
        return -1;
    if (IMP_System_UnBind(&source, to) != 0)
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

/* libimp registers impdbg shared-memory dumpers here (dsys); OpenIMP has
 * no impdbg server, so there is nothing to register. */
int IMP_AI_IMPDBG_Init(void)
{
    return 0;
}

int IMP_AO_IMPDBG_Init(void)
{
    return 0;
}

/* Vendor IMPPixelFormat numbering (T31 1.1.6 imp_common.h). */
static const char *const extras_pixfmt_names[] = {
    "YUV420Planar", "YUYV422", "UYVY422", "YUV422P", "YUV444P", "YUV410P",
    "YUV411P", "GRAY8", "MONOWHITE", "MONOBLACK", "NV12", "NV21", "RGB24",
    "BGR24", "ARGB", "RGBA", "ABGR", "BGRA", "RGB565BE", "RGB565LE",
    "RGB555BE", "RGB555LE", "BGR565BE", "BGR565LE", "BGR555BE", "BGR555LE",
    "0RGB", "RGB0", "0BGR", "BGR0", "BGGR8", "RGGB8", "GBRG8", "GRBG8",
};

char *IMPPixfmtToString(int pixfmt)
{
    if (pixfmt < 0 ||
        (size_t)pixfmt >= sizeof(extras_pixfmt_names) /
                              sizeof(extras_pixfmt_names[0]))
        return NULL;
    return (char *)extras_pixfmt_names[pixfmt];
}
