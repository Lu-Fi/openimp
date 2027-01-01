/*
 * p2_hold_test - #942 IMP_Encoder_SetMaxStreamCnt(N) on T31: the
 * application can hold exactly N distinct streams (vendor libimp 1.1.6:
 * CreateChn 0x936e0 sem_init(chn+0x178, 0, N), encode thread 0x8ece0
 * sem_trywait before each picture, ReleaseStream 0x8ebc0 sem_post).
 * With N held, PollingStream times out; a release (in any order) lets one
 * more picture through; the pack data of held streams is not overwritten.
 *
 * Stubs from p2_bufshare_test.c, with a stub codec that has as many stream
 * buffers as SetStreamBufferCount and refuses to encode with all of them out.
 */
#define _GNU_SOURCE
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <pthread.h>
#include <unistd.h>

#include <imp/imp_encoder.h>
#include <imp/imp_system.h>
#include "../../src/t40/openimp_p2_encoder.c"

static int failures;

#define CHECK(cond, ...) do {                                           \
        if (!(cond)) {                                                  \
            failures++;                                                 \
            fprintf(stderr, "FAIL %s:%d: ", __FILE__, __LINE__);        \
            fprintf(stderr, __VA_ARGS__);                               \
            fputc('\n', stderr);                                        \
        }                                                               \
    } while (0)

/* ---- fake FrameSource: one frame record per channel, always ready ---- */

typedef struct {
    int32_t index;
    int32_t pool_index;
    uint32_t width;
    uint32_t height;
    uint32_t pixel_format;
    uint32_t size;
    uint32_t physical_address;
    uint32_t virtual_address;
    int64_t timestamp;
} FakeFrame;

static FakeFrame fs_frames[4];
static uint8_t fs_pixels[4][640 * 368 * 3 / 2];
static int fs_gets[4];
static int fs_outstanding[4];

int IMP_FrameSource_GetFrame(int chn, void **frame);
int VBMGetFrame(int chn, void **frame) { return IMP_FrameSource_GetFrame(chn, frame); }
int OpenIMP_T40_FrameSource_TryGetFrame(int chn, void **frame) { return IMP_FrameSource_GetFrame(chn, frame); }
int OpenIMP_T40_FrameSource_WaitFrame(int chn, void **frame, uint32_t wait_ms) { (void)wait_ms; return IMP_FrameSource_GetFrame(chn, frame); }

int IMP_FrameSource_GetFrame(int chn, void **frame)
{
    if (chn < 0 || chn >= 4 || fs_outstanding[chn])
        return -1;
    fs_frames[chn].width = 640;
    fs_frames[chn].height = 360;
    fs_frames[chn].pixel_format = 0x3231564e;
    fs_frames[chn].size = sizeof(fs_pixels[chn]);
    fs_frames[chn].virtual_address = (uint32_t)(uintptr_t)fs_pixels[chn];
    fs_frames[chn].timestamp++;
    fs_gets[chn]++;
    fs_outstanding[chn] = 1;
    *frame = &fs_frames[chn];
    return 0;
}

int IMP_FrameSource_ReleaseFrame(int chn, void *frame)
{
    if (chn < 0 || chn >= 4 || frame != &fs_frames[chn])
        return -1;
    fs_outstanding[chn] = 0;
    return 0;
}

unsigned int VBMReadySequence(int chn) { (void)chn; return 0; }
int VBMWaitReady(int chn, unsigned int seq, uint32_t us)
{
    (void)chn; (void)seq; (void)us;
    return 0;
}
void VBMWakeReaders(int chn) { (void)chn; }
/* #974: StartRecvPic gives the ready frames published before it back */
static unsigned int stub_tag = 7;
static int stub_expire_calls, stub_expire_chn = -1;
static unsigned int stub_expire_tag;
unsigned int VBMReadyTag(int chn) { (void)chn; return stub_tag; }
int VBMExpireReadyUpTo(int chn, unsigned int tag)
{
    stub_expire_calls++;
    stub_expire_chn = chn;
    stub_expire_tag = tag;
    return 0;
}
int OpenIMP_T31_HwJpegActive(void) { return 0; }
int openimp_t31_osd_apply(int group, void *frame) { (void)group; (void)frame; return 0; }
int openimp_t31_osd_apply_ex(int group, void *frame, unsigned int flags)
{ (void)group; (void)frame; (void)flags; return 0; }

int DMA_AllocDescriptor(IMPDMABufferInfo *info, int size, const char *tag)
{
    (void)info; (void)size; (void)tag;
    return -1;                  /* JPEG copies stay in normal memory */
}
int DMA_FreePhys(uint32_t phys) { (void)phys; return 0; }
int DMA_RmemFlushCache(void *virt, uint32_t size, int dir)
{
    (void)virt; (void)size; (void)dir;
    return 0;
}

/* ---- stub codec: Process records the frame, GetStream returns one ---- */

/* the codec's stream record (P2HWStream) */
typedef struct {
    uint32_t phys_addr;
    uint32_t virt_addr;
    uint32_t length;
    uint64_t timestamp;
    uint32_t frame_type;
    uint32_t slice_type;
    uint32_t reserved[8];
} StubStream;

#define STUB_SLOTS 16

typedef struct {
    int pending;
    int encoded;
    int skip_allowed;
    int skipped;
    int out[STUB_SLOTS];        /* stream slot handed to the encoder layer */
    StubStream hw[STUB_SLOTS];
    uint8_t data[STUB_SLOTS][16];
} StubCodec;

static int stub_released;       /* streams given back to the codec */
static int stub_out_max;        /* most slots out at once */
static int stub_count;          /* SetStreamBufferCount */

#define POOL_STUB_CODEC
#include "../pool_stub.h"

int AL_Codec_Encode_Create(void **codec, void *params)
{
    (void)params;
    *codec = calloc(1, sizeof(StubCodec));
    return *codec ? 0 : -1;
}
/* E1b-05 / E1b-06: a codec call that stays inside until DestroyChn reaches
 * the codec (a fault) or 300 ms are over */
static int gate_on, gate_in, gate_destroyed, gate_fault;
static void gate(void)
{
    int i;

    if (!__atomic_load_n(&gate_on, __ATOMIC_ACQUIRE))
        return;
    __atomic_store_n(&gate_in, 1, __ATOMIC_RELEASE);
    for (i = 0; i < 300 && !__atomic_load_n(&gate_destroyed, __ATOMIC_ACQUIRE); i++)
        usleep(1000);
    if (__atomic_load_n(&gate_destroyed, __ATOMIC_ACQUIRE))
        gate_fault = 1;
    __atomic_store_n(&gate_on, 0, __ATOMIC_RELEASE);
}
int AL_Codec_Encode_Destroy(void *codec)
{
    __atomic_store_n(&gate_destroyed, 1, __ATOMIC_RELEASE);
    if (!__atomic_load_n(&gate_on, __ATOMIC_ACQUIRE))
        free(codec);            /* else the test reports it, no use after free */
    return 0;
}
int AL_Codec_Encode_Process(void *codec, void *frame, void *user)
{
    StubCodec *c = codec;

    (void)user;
    if (!frame)
        return -1;
    c->pending = 1;
    c->encoded++;
    return 0;
}
/* a P slice per picture, the picture number in its payload; a codec with
 * every stream buffer out has nothing to encode into */
int AL_Codec_Encode_GetStream(void *codec, void **stream, void **user)
{
    StubCodec *c = codec;
    int i, n = 0;
    static const uint8_t nal[] = { 0, 0, 0, 1, 0x41, 0x9a, 0, 0 };

    if (!c->pending)
        return 1;
    for (i = 0; i < stub_count && i < STUB_SLOTS && c->out[i]; i++)
        ;
    if (i >= stub_count || i >= STUB_SLOTS) {
        fprintf(stderr, "stub: no free stream buffer (count %d)\n", stub_count);
        return 1;
    }
    c->pending = 0;
    c->out[i] = 1;
    memcpy(c->data[i], nal, sizeof(nal));
    c->data[i][6] = (uint8_t)c->encoded;
    c->data[i][7] = 0x80;
    memset(&c->hw[i], 0, sizeof(c->hw[i]));
    c->hw[i].virt_addr = (uint32_t)(uintptr_t)c->data[i];
    c->hw[i].length = sizeof(nal);
    c->hw[i].frame_type = 1;
    c->hw[i].reserved[3] = 1;
    *stream = &c->hw[i];
    *user = NULL;
    for (i = 0; i < STUB_SLOTS; i++)
        n += c->out[i];
    if (n > stub_out_max)
        stub_out_max = n;
    return 0;
}
int AL_Codec_Encode_ReleaseStream(void *codec, void *stream, void *user)
{
    StubCodec *c = codec;
    int i;

    (void)user;
    gate();
    for (i = 0; i < STUB_SLOTS && stream != &c->hw[i]; i++)
        ;
    if (i == STUB_SLOTS || !c->out[i])
        return -1;
    c->out[i] = 0;
    stub_released++;
    return 0;
}
int AL_Codec_Encode_SetJpegSrcPitch(void *codec, uint32_t pitch)
{
    (void)codec;
    (void)pitch;
    return 0;
}

int AL_Codec_Encode_SetJpegSkip(void *codec, int allow)
{
    (void)codec;
    (void)allow;
    return 0;
}
int AL_Codec_Encode_JpegSkipped(void *codec)
{
    (void)codec;
    return 0;
}
#define STUB0(name) int name(void *codec) { (void)codec; return 0; }
#define STUB1(name, t) int name(void *codec, t a) { (void)codec; (void)a; return 0; }
/* #1020: count the codec IDR calls (vendor RequestIDR = RestartGop) */
static int stub_request_idr, stub_restart_gop;
int AL_Codec_Encode_RequestIDR(void *codec) { (void)codec; stub_request_idr++; return 0; }
int AL_Codec_Encode_RestartGop(void *codec) { (void)codec; stub_restart_gop++; return 0; }
int AL_Codec_Encode_SetBitRate(void *c, int a, int b) { (void)c; (void)a; (void)b; gate(); return 0; }
int AL_Codec_Encode_SetFisheye(void *c, int e) { (void)c; (void)e; return 0; }
int openimp_t31_enc_fisheye(int c) { (void)c; return 0; }
STUB1(AL_Codec_Encode_SetEntropyMode, int)
STUB1(AL_Codec_Encode_SetGopLength, int)
STUB1(AL_Codec_Encode_SetJpegQuality, int)
int AL_Codec_Encode_SetQp(void *c, void *a) { (void)c; (void)a; return 0; }
int AL_Codec_Encode_SetStreamBufferCount(void *codec, int a)
{ (void)codec; stub_count = a; return 0; }
#if defined(PLATFORM_T41)
/* the codec side of IMP_Encoder_SetAvpuBsShare: only the state the encoder
 * layer asks for (the allocation and the copy are device-tested) */
static uint32_t stub_bs_size;
static int stub_bs_fit = 1;
int AL_Codec_Encode_SetAvpuBsShare(int enable, uint32_t size)
{
    stub_bs_size = enable ? (size ? size : 0x23b700u) : 0;
    return 0;
}
uint32_t AL_Codec_Encode_BsShareSize(void) { return stub_bs_size; }
int AL_Codec_Encode_CheckBsShare(void *codec)
{ (void)codec; return stub_bs_size && !stub_bs_fit ? -1 : 0; }
#endif
STUB1(AL_Codec_Encode_SetStreamBufferSize, int)
int AL_Codec_Encode_GetSrcStreamCntAndSize(void *codec, int *cnt, int *size)
{ (void)codec; (void)cnt; (void)size; return -1; }
int AL_Codec_Encode_SetDefaultParam(void *params) { (void)params; return 0; }
int AL_Codec_Encode_SetFrameRate(void *c, void *a) { (void)c; (void)a; return 0; }
int AL_Codec_Encode_SetGopParam(void *c, void *p) { (void)c; (void)p; return 0; }
int AL_Codec_Encode_SetQpBounds(void *c, int a, int b) { (void)c; (void)a; (void)b; return 0; }
int AL_Codec_Encode_SetQpIPDelta(void *c, int a) { (void)c; (void)a; return 0; }
#if defined(PLATFORM_T31)
int AL_Codec_Encode_SetMaxPictureSizeT31(void *c, uint32_t b) { (void)c; (void)b; return 0; }
#endif
#if defined(PLATFORM_T40) && !defined(PLATFORM_T41)
int AL_Codec_Encode_SetMaxPictureSizeT40(void *c, uint32_t b) { (void)c; (void)b; return 0; }
int AL_Codec_Encode_SetRcOptionsT40(void *c, uint32_t o) { (void)c; (void)o; return 0; }
#endif
#if defined(PLATFORM_T41)
int AL_Codec_Encode_SetQpBoundsPerFrame(void *c, int a, int b, int d, int e) { (void)c; (void)a; (void)b; (void)d; (void)e; return 0; }
int AL_Codec_Encode_SetMaxPictureSizeT41(void *c, uint32_t a, uint32_t b, int d) { (void)c; (void)a; (void)b; (void)d; return 0; }
int AL_Codec_Encode_SetRcOptionsT41(void *c, uint32_t a) { (void)c; (void)a; return 0; }
#endif
int AL_Codec_Encode_SetRcParam(void *c, void *p) { (void)c; (void)p; return 0; }
int AL_Codec_Encode_SetRcQualityCap(void *c, int m, unsigned int p) { (void)c; (void)m; (void)p; return 0; }

int AL_Codec_Encode_SetRoiAttr(void *c, const void *a) { (void)c; (void)a; return 0; }
#if defined(PLATFORM_T40)
int AL_Codec_Encode_SetSei(void *c, int m, const uint8_t *u, const uint8_t *d, uint32_t n);
int AL_Codec_Encode_SetSei(void *c, int m, const uint8_t *u, const uint8_t *d, uint32_t n) { (void)c; (void)m; (void)u; (void)d; (void)n; return 0; }
#endif
int AL_Codec_Encode_SetMapRoi(void *c, const void *a) { (void)c; (void)a; return 0; }
int AL_Codec_Encode_SetJpegQl(void *c, int e, const uint8_t t[128])
{ (void)c; (void)e; (void)t; return 0; }
void openimp_t23_osd_apply(int group, void *frame) { (void)group; (void)frame; }


/* ---- test ---- */

extern int IMP_System_Bind(IMPCell *source, IMPCell *destination);

static int up(int n)
{
    IMPEncoderCHNAttr a;
    IMPCell fs = { DEV_ID_FS, 0, 0 }, enc = { DEV_ID_ENC, 0, 0 };

    memset(&a, 0, sizeof(a));
    a.encAttr.profile = IMP_ENC_PROFILE_AVC_MAIN;
    a.encAttr.uWidth = 640;
    a.encAttr.uHeight = 360;
    a.rcAttr.attrRcMode.rcMode = IMP_ENC_RC_MODE_FIXQP;
    a.rcAttr.attrRcMode.attrFixQp.iInitialQP = 30;
    a.rcAttr.outFrmRate.frmRateNum = 100;   /* short pacing waits */
    a.rcAttr.outFrmRate.frmRateDen = 1;
    if (IMP_Encoder_CreateGroup(0) != 0)
        return -1;
    if (n > 0 && IMP_Encoder_SetMaxStreamCnt(0, n) != 0)
        return -2;
    if (IMP_Encoder_CreateChn(0, &a) != 0 || IMP_Encoder_RegisterChn(0, 0) != 0)
        return -3;
    if (IMP_System_Bind(&fs, &enc) != 0)
        return -4;
    return IMP_Encoder_StartRecvPic(0) != 0 ? -5 : 0;
}

static void down(void)
{
    IMPCell fs = { DEV_ID_FS, 0, 0 }, enc = { DEV_ID_ENC, 0, 0 };

    IMP_Encoder_StopRecvPic(0);
    CHECK(IMP_Encoder_UnRegisterChn(0) == 0, "unregister");
    CHECK(IMP_Encoder_DestroyChn(0) == 0, "destroy");
    IMP_System_UnBind(&fs, &enc);
    IMP_Encoder_DestroyGroup(0);
}

/* the owners of the other cells (#2329) */
static int fs_made = 1, osd_made, ivs_made;     /* bit per channel / group */
int OpenIMP_FS_ChannelCreated(int c) { return c >= 0 && c < 5 && (fs_made >> c & 1); }
int OpenIMP_OSD_GroupCreated(int g) { return g >= 0 && g < 4 && (osd_made >> g & 1); }
int OpenIMP_IVS_GroupCreated(int g) { return g >= 0 && g < 2 && (ivs_made >> g & 1); }

static int bind3(int sd, int sg, int so, int dd, int dg)
{
    IMPCell s = { sd, sg, so }, d = { dd, dg, 0 };

    return IMP_System_Bind(&s, &d);
}

static int unbind2(int sd, int sg, int dd, int dg)
{
    IMPCell s = { sd, sg, 0 }, d = { dd, dg, 0 };

    return IMP_System_UnBind(&s, &d);
}

/* #2329: vendor system_bind (T31 1.1.6 0x1bfe0) answers -1 for a missing
 * source or destination and for an output the source does not have; the refused
 * pair must not be in the table. */
static void bind_checks(void)
{
    IMPCell enc = { DEV_ID_ENC, 0, 0 }, got;

    CHECK(bind3(DEV_ID_FS, 0, 0, DEV_ID_ENC, 0) == -1, "bind before CreateGroup");
    CHECK(IMP_System_GetBindbyDest(&enc, &got) == -1, "refused pair is stored");
    CHECK(IMP_Encoder_CreateGroup(0) == 0, "group");
    CHECK(bind3(DEV_ID_FS, 1, 0, DEV_ID_ENC, 0) == -1, "channel not created");
    CHECK(bind3(DEV_ID_FS, -1, 0, DEV_ID_ENC, 0) == -1, "channel -1");
    CHECK(bind3(DEV_ID_FS, 0, 0, DEV_ID_ENC, P2_MAX_GROUPS) == -1, "group out of range");
    CHECK(bind3(DEV_ID_FS, 0, 0, DEV_ID_OSD, 0) == -1, "OSD group not created");
    CHECK(bind3(DEV_ID_FS, 0, 0, DEV_ID_IVS, 0) == -1, "IVS group not created");
    CHECK(bind3(17, 0, 0, DEV_ID_ENC, 0) == -1, "no such device");
    CHECK(bind3(DEV_ID_FS, 0, 0, 2, 0) == -1, "device without modules");
    CHECK(bind3(DEV_ID_FS, 0, 3, DEV_ID_ENC, 0) == -1, "output 3");
    CHECK(bind3(DEV_ID_FS, 0, -1, DEV_ID_ENC, 0) == -1, "output -1");
    CHECK(IMP_System_GetBindbyDest(&enc, &got) == -1, "a refused pair is stored");
    osd_made = ivs_made = 1;
    /* prudynt: motion on output 1; raptor: FS -> IVS -> OSD -> ENC */
    CHECK(bind3(DEV_ID_FS, 0, 1, DEV_ID_IVS, 0) == 0, "FS output 1 -> IVS");
    CHECK(bind3(DEV_ID_IVS, 0, 0, DEV_ID_OSD, 0) == 0, "IVS -> OSD");
    CHECK(bind3(DEV_ID_IVS, 0, 1, DEV_ID_OSD, 0) == -1, "IVS has one output");
    CHECK(bind3(DEV_ID_OSD, 0, 2, DEV_ID_ENC, 0) == 0, "OSD output 2 -> ENC");
    CHECK(bind3(DEV_ID_OSD, 0, 2, DEV_ID_ENC, 0) == 0, "the same bind again");
    CHECK(bind3(DEV_ID_ENC, 0, 1, DEV_ID_OSD, 0) == -1, "ENC has one output");
    /* a bound pair is taken out also after its modules are gone */
    osd_made = 0;
    CHECK(unbind2(DEV_ID_OSD, 0, DEV_ID_ENC, 0) == 0, "unbind after DestroyGroup");
    CHECK(unbind2(DEV_ID_OSD, 0, DEV_ID_ENC, 0) == -1, "unbound pair, no module");
    CHECK(unbind2(DEV_ID_IVS, 0, DEV_ID_OSD, 0) == 0, "unbind IVS -> OSD");
    CHECK(unbind2(DEV_ID_FS, 0, DEV_ID_IVS, 0) == 0, "unbind FS -> IVS");
    CHECK(unbind2(DEV_ID_FS, 1, DEV_ID_ENC, 0) == -1, "unbound pair, no channel");
    CHECK(unbind2(DEV_ID_FS, 0, DEV_ID_ENC, 0) == 0, "unbound pair, both there");
    ivs_made = 0;
    IMP_Encoder_DestroyGroup(0);
}

/* #2345: the vendor looks both modules up by device + group (outputID is not
 * read) and answers 0 for an unbound pair of existing modules (T31 1.1.6
 * system_unbind, system_get_bind_src). */
static void bind_rules(void)
{
    IMPCell fs = { DEV_ID_FS, 0, 0 }, enc = { DEV_ID_ENC, 0, 0 };
    IMPCell enc7 = { DEV_ID_ENC, 0, 7 }, none = { DEV_ID_ENC, 5, 0 }, got;

    CHECK(IMP_Encoder_CreateGroup(0) == 0, "bind: group");
    CHECK(IMP_System_Bind(&fs, &enc) == 0, "bind");
    memset(&got, 0xff, sizeof(got));
    CHECK(IMP_System_GetBindbyDest(&enc7, &got) == 0, "bind source, other outputID");
    CHECK(got.deviceID == DEV_ID_FS && got.groupID == 0 && got.outputID == 0,
          "bind source cell");
    CHECK(IMP_System_UnBind(&fs, &enc7) == 0, "unbind, other outputID");
    CHECK(IMP_System_GetBindbyDest(&enc, &got) == -1, "gone after unbind");
    CHECK(IMP_System_UnBind(&fs, &enc) == 0, "second unbind");
    CHECK(IMP_System_UnBind(&fs, &none) == -1, "unbind of a missing group");
    IMP_Encoder_DestroyGroup(0);
}

static int fetch(IMPEncoderStream *s)
{
    if (IMP_Encoder_PollingStream(0, 100) != 0)
        return -2;
    return IMP_Encoder_GetStream(0, s, false);
}

/* hold streams until the poll refuses; returns the count held */
static int hold_all(int n, IMPEncoderStream *s, int max)
{
    int h = 0, k;

    while (h < max && fetch(&s[h]) == 0)
        h++;
    for (k = 0; k < h; k++) {
        int j;

        CHECK(s[k].packCount == 1 && s[k].pack, "N=%d held %d packs %u", n, k, s[k].packCount);
        for (j = 0; j < k; j++)
            CHECK(s[j].pack != s[k].pack && s[j].seq != s[k].seq,
                  "N=%d held %d and %d share packs/seq", n, j, k);
    }
    return h;
}

/* #2356 (review E1b-43): PollingStream(chn, 0) waits without a limit like
 * vendor 1.1.6 (0x6430 -> 0x6438 sem_wait); StopRecvPic ends the wait */
static volatile int poll0_done;
static volatile int poll0_ret;

static void *poll0_thread(void *arg)
{
    (void)arg;
    poll0_ret = IMP_Encoder_PollingStream(0, 0);
    __atomic_store_n(&poll0_done, 1, __ATOMIC_RELEASE);
    return NULL;
}

/* with every stream held: the poll waits, StopRecvPic ends it */
static void poll0_check(int n)
{
    pthread_t t;
    int i, waited;

    poll0_done = 0;
    poll0_ret = 12345;
    if (pthread_create(&t, NULL, poll0_thread, NULL) != 0) {
        CHECK(0, "N=%d poll thread", n);
        return;
    }
    usleep(300000);
    waited = !__atomic_load_n(&poll0_done, __ATOMIC_ACQUIRE);
    CHECK(waited, "N=%d PollingStream(0, 0) returned at once (0x%08x), vendor waits", n,
          (unsigned int)poll0_ret);
    CHECK(IMP_Encoder_StopRecvPic(0) == 0, "N=%d stop", n);
    for (i = 0; i < 200 && !__atomic_load_n(&poll0_done, __ATOMIC_ACQUIRE); i++)
        usleep(10000);
    CHECK(poll0_done, "N=%d StopRecvPic did not end PollingStream(0, 0)", n);
    if (poll0_done)
        pthread_join(t, NULL);
    else
        pthread_detach(t);
    CHECK(!waited || poll0_ret != 0, "N=%d ended wait returned 0", n);
}

static IMPEncoderStream gate_stream;
static void *gate_release(void *arg)
{
    (void)arg;
    CHECK(IMP_Encoder_ReleaseStream(0, &gate_stream) == 0, "release next to DestroyChn");
    return NULL;
}
static void *gate_bitrate(void *arg)
{
    (void)arg;
    CHECK(IMP_Encoder_SetChnBitRate(0, 1000000, 2000000) == 0, "bit rate next to DestroyChn");
    return NULL;
}

/* E1b-05 / E1b-06: StopRecvPic + UnRegisterChn + DestroyChn while another
 * thread gives a stream back or sets the bit rate: the codec stays until
 * that call is out of it, the capture frame is given back */
static void teardown_race(int which)
{
    IMPCell fs = { DEV_ID_FS, 0, 0 }, enc = { DEV_ID_ENC, 0, 0 };
    pthread_t t;

    CHECK(up(2) == 0, "race up");
    p2_channels[0].attr.rcAttr.attrRcMode.rcMode = IMP_ENC_RC_MODE_CBR;
    if (which < 2)
        CHECK(fetch(&gate_stream) == 0, "race stream");
    if (which == 1) {
        IMPEncoderStream s;

        /* gate_stream is one of the held ones now */
        CHECK(IMP_Encoder_PollingStream(0, 100) == 0 && IMP_Encoder_GetStream(0, &s, false) == 0 &&
              IMP_Encoder_ReleaseStream(0, &s) == 0, "race second stream");
    }
    gate_in = gate_destroyed = gate_fault = 0;
    __atomic_store_n(&gate_on, 1, __ATOMIC_RELEASE);
    if (pthread_create(&t, NULL, which < 2 ? gate_release : gate_bitrate, NULL) != 0)
        return;
    while (!__atomic_load_n(&gate_in, __ATOMIC_ACQUIRE))
        usleep(1000);
    CHECK(IMP_Encoder_StopRecvPic(0) == 0, "race %d stop", which);
    CHECK(IMP_Encoder_UnRegisterChn(0) == 0, "race %d unregister", which);
    CHECK(IMP_Encoder_DestroyChn(0) == 0, "race %d destroy", which);
    pthread_join(t, NULL);
    CHECK(!gate_fault, "race %d: DestroyChn freed the codec under a running call", which);
    CHECK(fs_outstanding[0] == 0, "race %d: %d capture frames lost", which, fs_outstanding[0]);
    IMP_System_UnBind(&fs, &enc);
    IMP_Encoder_DestroyGroup(0);
}

static void *block_thread(void *arg)
{
    poll0_ret = IMP_Encoder_GetStream(0, arg, 1);
    __atomic_store_n(&poll0_done, 1, __ATOMIC_RELEASE);
    return NULL;
}

/* E1b-09: GetStream(block 1) waits longer than 1 s and gets the next
 * picture; StopRecvPic ends the wait */
static void block_check(void)
{
    IMPEncoderStream s[2], got;
    pthread_t t;
    int stop;

    CHECK(up(2) == 0 && fetch(&s[0]) == 0 && fetch(&s[1]) == 0, "block up");
    for (stop = 0; stop < 2; stop++) {
        poll0_done = 0;
        if (pthread_create(&t, NULL, block_thread, &got) != 0)
            return;
        usleep(stop ? 200000 : 1300000);
        CHECK(!__atomic_load_n(&poll0_done, __ATOMIC_ACQUIRE), "GetStream(block) gave up (0x%08x)",
              (unsigned int)poll0_ret);
        CHECK((stop ? IMP_Encoder_StopRecvPic(0) : IMP_Encoder_ReleaseStream(0, &s[0])) == 0, "block end %d", stop);
        pthread_join(t, NULL);
        CHECK((poll0_ret == 0) == !stop, "GetStream(block) %d: 0x%08x", stop, (unsigned int)poll0_ret);
    }
    IMP_Encoder_ReleaseStream(0, &s[1]);
    IMP_Encoder_ReleaseStream(0, &got);
    down();
}

static void *slow_poll(void *arg)
{
    (void)arg;
    (void)IMP_Encoder_PollingStream(0, 20000);
    return NULL;
}

/* E1b-11: a time-lapse channel (one picture in 10 s) stops at once */
static void slow_stop(void)
{
    IMPEncoderStream s;
    pthread_t t;
    uint64_t t0;

    CHECK(up(2) == 0, "slow up");
    p2_channels[0].attr.rcAttr.outFrmRate.frmRateNum = 1;
    p2_channels[0].attr.rcAttr.outFrmRate.frmRateDen = 10;
    CHECK(fetch(&s) == 0 && IMP_Encoder_ReleaseStream(0, &s) == 0, "slow first picture");
    if (pthread_create(&t, NULL, slow_poll, NULL) != 0)
        return;
    usleep(200000);
    t0 = p2_monotonic_us();
    CHECK(IMP_Encoder_StopRecvPic(0) == 0, "slow stop");
    CHECK(p2_monotonic_us() - t0 < 5000000u, "StopRecvPic waited %u ms for the pacing",
          (unsigned int)((p2_monotonic_us() - t0) / 1000u));
    pthread_join(t, NULL);
    down();
}

int main(void)
{
    int n;

    bind_checks();
    bind_rules();
    for (n = 0; n < 3; n++)
        teardown_race(n);
    slow_stop();
    block_check();
    for (n = 0; n <= 3; n++) {
        IMPEncoderStream s[8];
        uint8_t first[8];
        int h, k, want = n ? n : 2, rel0 = stub_released, r;

        memset(s, 0, sizeof(s));
        stub_out_max = 0;
        stub_expire_calls = 0;
        stub_tag = 7u + (unsigned int)n;
        r = up(n);
        CHECK(stub_expire_calls == 1 && stub_expire_chn == 0 && stub_expire_tag == stub_tag,
              "N=%d #974 StartRecvPic gave back old frames: calls %d chn %d tag %u", n, stub_expire_calls,
              stub_expire_chn, stub_expire_tag);
        CHECK(r == 0, "N=%d up %d", n, r);
        h = hold_all(n, s, 6);
        printf("N=%d: held %d (vendor %d)\n", n, h, want);
        CHECK(h == want, "N=%d (0 = default): held %d, vendor %d", n, h, want);
        CHECK(stub_out_max == want, "N=%d codec buffers out at once %d", n, stub_out_max);
        for (k = 0; k < h; k++)
            first[k] = ((const uint8_t *)(uintptr_t)s[k].virAddr)[s[k].pack[0].offset + 6];
        for (k = 1; k < h; k++)
            CHECK(first[k] != first[k - 1], "N=%d streams %d/%d same picture", n, k - 1, k);
        CHECK(IMP_Encoder_GetStream(0, &s[7], false) != 0, "N=%d GetStream with all held", n);
        if (h >= 2) {
            /* release the oldest first: one more picture, the newest stays intact */
            const IMPEncoderPack *p = s[h - 1].pack;
            uint32_t len = p[0].length;

            CHECK(IMP_Encoder_ReleaseStream(0, &s[0]) == 0, "N=%d release oldest", n);
            CHECK(fetch(&s[0]) == 0, "N=%d poll after a release", n);
            CHECK(fetch(&s[7]) != 0, "N=%d all held again", n);
            CHECK(s[h - 1].pack == p && p[0].length == len, "N=%d newest packs kept", n);
            CHECK(s[0].pack != s[h - 1].pack, "N=%d new stream own packs", n);
        }
        if (n == 2)
            poll0_check(n);
        CHECK(IMP_Encoder_StopRecvPic(0) == 0, "N=%d stop", n);
        CHECK(IMP_Encoder_UnRegisterChn(0) != 0, "N=%d unregister with held streams refused", n);
        for (k = h - 1; k >= 0; k--)
            CHECK(IMP_Encoder_ReleaseStream(0, &s[k]) == 0, "N=%d release %d", n, k);
        CHECK(stub_released - rel0 == h + (h >= 2), "N=%d released %d", n, stub_released - rel0);
        stub_expire_calls = 0;
        p2_channels[0].gop_restart = 0;
        CHECK(IMP_Encoder_StartRecvPic(0) == 0, "N=%d restart", n);
        /* #2499: vendor 1.1.6 0x856a0 sets the RequestIDR word with the receive word */
        CHECK(p2_channels[0].gop_restart == 1, "N=%d #2499 no IDR asked for by StartRecvPic", n);
        CHECK(stub_expire_calls == 1, "N=%d #974 restart gave back old frames: calls %d", n, stub_expire_calls);
        /* a second StartRecvPic of a receiving channel takes nothing from its own queue */
        CHECK(IMP_Encoder_StartRecvPic(0) == 0 && stub_expire_calls == 1, "N=%d #974 repeated start: calls %d", n,
              stub_expire_calls);
        if (n == 0) {   /* #974: a second channel on the receiving source leaves the ready frames to it */
            IMPEncoderCHNAttr a2;

            memset(&a2, 0, sizeof(a2));
            a2.encAttr.profile = IMP_ENC_PROFILE_AVC_MAIN;
            a2.encAttr.uWidth = 640;
            a2.encAttr.uHeight = 360;
            a2.rcAttr.attrRcMode.rcMode = IMP_ENC_RC_MODE_FIXQP;
            a2.rcAttr.attrRcMode.attrFixQp.iInitialQP = 30;
            a2.rcAttr.outFrmRate.frmRateNum = 100;
            a2.rcAttr.outFrmRate.frmRateDen = 1;
            CHECK(IMP_Encoder_CreateChn(1, &a2) == 0 && IMP_Encoder_RegisterChn(0, 1) == 0, "#974 second channel up");
            CHECK(IMP_Encoder_StartRecvPic(1) == 0 && stub_expire_calls == 1,
                  "#974 second channel on a receiving source: give-back calls %d (want none)", stub_expire_calls - 1);
            CHECK(IMP_Encoder_StopRecvPic(1) == 0 && IMP_Encoder_UnRegisterChn(1) == 0 && IMP_Encoder_DestroyChn(1) == 0,
                  "#974 second channel down");
        }
        /* normal flow: poll/get/release keeps one buffer out */
        stub_out_max = 0;
        for (k = 0; k < 20; k++) {
            CHECK(fetch(&s[0]) == 0, "N=%d flow %d", n, k);
            CHECK(IMP_Encoder_ReleaseStream(0, &s[0]) == 0, "N=%d flow release %d", n, k);
        }
        CHECK(stub_out_max == 1, "N=%d flow buffers out %d", n, stub_out_max);
        {
            /* #1020: vendor 1.1.6 IMP_Encoder_RequestIDR (0x960e0) latches
             * channel +0x174, the channel thread (0x8ece0) restarts the GOP
             * before the next picture; no plain codec IDR request */
            int req0 = stub_request_idr, rst0 = stub_restart_gop;

            CHECK(IMP_Encoder_RequestIDR(0) == 0, "N=%d RequestIDR", n);
            CHECK(stub_request_idr == req0 && p2_channels[0].gop_restart == 1,
                  "N=%d #1020 RequestIDR: codec requests %d latch %d", n,
                  stub_request_idr - req0, p2_channels[0].gop_restart);
            CHECK(fetch(&s[0]) == 0 && IMP_Encoder_ReleaseStream(0, &s[0]) == 0,
                  "N=%d #1020 picture after RequestIDR", n);
            CHECK(stub_restart_gop == rst0 + 1 && p2_channels[0].gop_restart == 0,
                  "N=%d #1020 RestartGop calls %d (want 1), latch %d", n,
                  stub_restart_gop - rst0, p2_channels[0].gop_restart);
            CHECK(fetch(&s[0]) == 0 && IMP_Encoder_ReleaseStream(0, &s[0]) == 0 &&
                  stub_restart_gop == rst0 + 1, "N=%d #1020 no second restart", n);
        }
        down();
    }
    {
        /* #2357 (review E1b-44): vendor 1.1.6 DestroyChn stops and unregisters a
         * running channel itself (0x6a2c StopRecvPic, 0x6a0c UnRegisterChn), returns 0 */
        IMPEncoderStream st;
        IMPCell fs = { DEV_ID_FS, 0, 0 }, enc = { DEV_ID_ENC, 0, 0 };
        int r = up(0), d;

        CHECK(r == 0, "#2357 up %d", r);
        CHECK(fetch(&st) == 0 && IMP_Encoder_ReleaseStream(0, &st) == 0, "#2357 a picture first");
        d = IMP_Encoder_DestroyChn(0);
        CHECK(d == 0, "#2357 DestroyChn of a running registered channel 0x%08x, vendor 0", (unsigned int)d);
        CHECK(!p2_channels[0].created && !p2_channels[0].registered && !p2_channels[0].receiving,
              "#2357 channel kept: created %d registered %d receiving %d", p2_channels[0].created,
              p2_channels[0].registered, p2_channels[0].receiving);
        if (d != 0) {
            IMP_Encoder_StopRecvPic(0);
            IMP_Encoder_UnRegisterChn(0);
            IMP_Encoder_DestroyChn(0);
        }
        IMP_System_UnBind(&fs, &enc);
        CHECK(IMP_Encoder_DestroyGroup(0) == 0, "#2357 destroy group");
        r = up(0);
        CHECK(r == 0, "#2357 create again after DestroyChn: %d", r);
        down();
    }
    if (failures) {
        fprintf(stderr, "p2_hold_test: %d failure(s)\n", failures);
        return 1;
    }
    printf("p2_hold_test: ok\n");
    return 0;
}
