/*
 * Minimal T32 stream bring-up for the ioctl trace oracle (#287).
 *
 * Built against the OpenIMP public headers with PLATFORM_T32 and linked
 * against whichever libimp is installed (vendor 2.2.0 for the reference,
 * OpenIMP later), it runs: ISP open, AddSensor, EnableSensor, System_Init,
 * EnableTuning, FrameSource channel 0 (1920x1080 NV12), one encoder
 * channel bound to it (h264 default, jpeg or h265 by argument), N streams,
 * then the full teardown.  Each API step is announced to the LD_PRELOAD
 * recorder (oi_trace_mark) so the ioctl log is phase-tagged.
 *
 * "isp" runs only the ISP / sensor lifecycle (#288): ISP open, AddSensor,
 * EnableSensor, System_Init, the /proc/jz/isp/isp-m0 status lines
 * (prefix T32P), then System_Exit, DisableSensor, DelSensor, ISP close;
 * "isp N" repeats the whole cycle N times in one process.
 * "bin" is "isp" plus a night and a day IMP_ISP_Tuning_SetISPRunningMode
 * (IQ-bin switch, #289) between System_Init and the teardown; "bin N" ends
 * each of the N-1 extra cycles at night (what the driver reports after a
 * sensor release, #303); T32_BIN_END_NIGHT skips the switch back to day,
 * T32_BIN_HOLD=N keeps the ISP open N s after the switches (#504).
 * "none" takes N frames with IMP_FrameSource_GetFrame (depth 1); the first
 * frame's colour bands are printed (T32F: mean Y/U/V of 8 vertical bands,
 * NV12 with UV after ALIGN16(height) rows) and its buffer address
 * (T32F snap, for a QEMU pmemsave).  "bind" (OpenIMP only, #290) binds
 * FrameSource channel 0 to a test receiver (OpenIMP_FrameSource_RegisterSink
 * on DEV_ID_ENC group 0) and counts N bound frames, then does the same
 * GetFrame run as "none".
 *
 * "fs3" runs channels 0-2 at once (1920x1080, 1280x720, 640x360, the
 * driver's three framechans) and takes N GetFrame frames from each.
 *
 * "vpu N" (#291) runs N encoder channel cycles (CreateGroup, JPEG
 * CreateChn, Register/UnRegister, DestroyChn, DestroyGroup: soc_vpu
 * CHANNEL_REQ / CHANNEL_REL) between the ISP bring-up and the teardown.
 *
 * T32_STREAM_DUMP=<file> appends every encoder stream (all packs, in order)
 * to the file and prints "T32J <n> <bytes> packs <k> seq <s>" (#292: the
 * trace script copies the file out, the host decodes and checks the JPEGs;
 * pictures stay local).
 *
 * T32_ENC_QP=<n> is SetDefaultParam's iInitialQP (default -1; the JPEG qp);
 * the channel attribute it gives is printed as "T32A <words>".
 * T32_ENC_RC=<n> is SetDefaultParam's rc mode (IMPEncoderRcMode number;
 * default FIXQP for jpeg, CBR otherwise; #293 compares H.264 at FIXQP).
 * T32_ENC_W / T32_ENC_H: FrameSource channel 0 and encoder size (1920x1080).
 * T32_ENC_KBPS: SetDefaultParam's target bit rate (1000 kbit/s; #719).
 * T32_ENC_QPS=a-b repeats the FrameSource + encoder channel cycle (N
 * streams each) for every initial QP a..b in one process ("T32Q <qp> done").
 *
 * "osd" (#297) is "h264" with an OSD group between FrameSource channel 0
 * (T32_OSD_ATTACH=1: bound FS -> ENC first, then the deprecated IMP_OSD_AttachToGroup inserts the OSD group)
 * and the encoder (Bind FS -> OSD 0 -> encoder 0): a BGRA text picture, a
 * cover, a rectangle and a 2-bit picture, plus the region-attribute and
 * error-code checks (lines "T32O ..."); the same run with vendor libimp
 * 2.2.0 is the reference for the /dev/ipu requests (T32_TRACE_DUMP=200).
 *
 * "isposd" (#336) is "jpeg" with the ISP-drawn OSD: IMP_ISP_Tuning_SetOsdPoolSize
 * before System_Init, then (FrameSource channel 0 running) region handles
 * until the library refuses one, an ARGB8888 and an ARGB1555 picture
 * (IMP_ISP_Tuning_Set/Get/ShowOsdRgn), a line, a range and a cover
 * (IMP_OSD_SetRgnAttr_ISP), the error paths, IMP_OSD_GetRgnAttr_ISP (lines
 * "T32I ..."), N streams, then hide and destroy the pictures.  Vendor libimp
 * 2.2.0 on the vendor and on the open tx-isp-t32.ko is the reference for the
 * isp-m0 requests and the MSCA register writes.
 *
 * usage: t32_trace_sample [h264|h265|jpeg|osd|isposd|none|bind|fs3|vpu|isp|bin] [streams] [sensor] [i2c addr]
 */
#define _GNU_SOURCE
#include <dlfcn.h>
#include <fcntl.h>
#include <sys/mman.h>
#include <unistd.h>
#include <pthread.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#include <imp/imp_common.h>
#include <imp/imp_system.h>
#include <imp/imp_isp.h>
#include <imp/imp_framesource.h>
#include <imp/imp_encoder.h>
/* the T32 2.x OSD types (272-byte IMPOSDRgnAttr), OpenIMP's copy of the
 * vendor layout; the generic imp_osd.h is not the T32 ABI */
#include "t23/openimp_t23_osd_abi.h"

int IMP_OSD_SetPoolSize(int size);
int IMP_Encoder_SetJpegMultiSectionMode(int mode, int size, int cnt);   /* T33 2.0.2.1 (#784): not all in imp_encoder.h */
int IMP_Encoder_SetMultiSectionMode(int mode, int size, int cnt);
int IMP_Encoder_SetIvpuBsSize(uint32_t ivpuBsSize);
int IMP_Encoder_SetJpegBsSize(uint32_t jpegBsSize);
int IMP_Encoder_SetChnFrmUsedMode(int encChn, const IMPEncoderAttrFrmUsed *attr);
int IMP_Encoder_GetChnFrmUsedMode(int encChn, IMPEncoderAttrFrmUsed *attr);
int IMP_FrameSource_SetFrameDepthCopyType(int chnNum, int b_nocopy_depth);
int IMP_FrameSource_SetYuvAlign(int chnNum, void *param);   /* T33: not in imp_framesource.h for T32 */
int IMP_OSD_CreateGroup(int grpNum);
int IMP_OSD_AttachToGroup(IMPCell *from, IMPCell *to);
int IMP_System_GetBindbyDest(IMPCell *dstCell, IMPCell *srcCell);
int IMP_OSD_DestroyGroup(int grpNum);
IMPRgnHandle IMP_OSD_CreateRgn(IMPOSDRgnAttr *prAttr);
void IMP_OSD_DestroyRgn(IMPRgnHandle handle);
int IMP_OSD_RegisterRgn(IMPRgnHandle handle, int grpNum, IMPOSDGrpRgnAttr *pgrAttr);
int IMP_OSD_UnRegisterRgn(IMPRgnHandle handle, int grpNum);
int IMP_OSD_SetRgnAttr(IMPRgnHandle handle, IMPOSDRgnAttr *prAttr);
int IMP_OSD_GetRgnAttr(IMPRgnHandle handle, IMPOSDRgnAttr *prAttr);
int IMP_OSD_GetGrpRgnAttr(IMPRgnHandle handle, int grpNum, IMPOSDGrpRgnAttr *pgrAttr);
int IMP_OSD_ShowRgn(IMPRgnHandle handle, int grpNum, int showFlag);
int IMP_OSD_Start(int grpNum);
int IMP_OSD_Stop(int grpNum);
int IMP_OSD_RgnCreate_Query(IMPRgnHandle handle, IMPOSDRgnCreateStat *pstStatus);

#if !defined(PLATFORM_T32)
#error "build with -DPLATFORM_T32"
#endif

/* T32 profile words come from imp_encoder.h (type byte JPEG 0, AVC 1,
 * HEVC 2 on PLATFORM_T32, asserted there; #302) */
#define T32_PROFILE_JPEG      IMP_ENC_PROFILE_JPEG
#define T32_PROFILE_AVC_MAIN  IMP_ENC_PROFILE_AVC_MAIN
#define T32_PROFILE_HEVC_MAIN IMP_ENC_PROFILE_HEVC_MAIN

static void (*mark)(const char *);

/* mean Y/U/V of 8 vertical bands over the middle rows of an NV12 frame */
/* T32_PAD="match:tolLo:tolHi:fill" (#99 T33 gap, PadFrame A/B): every picture a copy of a captured frame, its luma
 * filled with <fill>, is handed to IMP_Encoder_PadFrame before the poll; the encoder codes it instead of the
 * captured frame (vendor 2.0.2.1 input thread 0xedba8..: pad queue, time-stamp match, tolerance) */
static void pad_release(void *frame, void *priv)
{
    (void)priv;
    IMP_FrameSource_ReleaseFrame(0, (IMPFrameInfo *)frame);
}

static void frame_report(const char *tag, const IMPFrameInfo *f)
{
    const uint8_t *y = (const uint8_t *)(uintptr_t)f->virAddr;
    uint32_t stride = (f->width + 15) & ~15u, w = f->width, h = f->height;
    const uint8_t *uv = y + stride * ((h + 15) & ~15u);
    int b;

    printf("T32F %s %ux%u fmt %u size %u pa 0x%08x bands(Y,U,V):", tag, w, h,
           f->pixfmt, f->size, f->phyAddr);
    for (b = 0; b < 8; b++) {
        uint32_t x0 = w * b / 8 + w / 32, x1 = w * (b + 1) / 8 - w / 32, x, r;
        uint64_t sy = 0, su = 0, sv = 0, n = 0, nc = 0;

        for (r = h / 4; r < h * 3 / 4; r += 8)
            for (x = x0; x < x1; x += 4) {
                sy += y[r * stride + x];
                n++;
            }
        for (r = h / 8; r < h * 3 / 8; r += 4)
            for (x = x0 & ~1u; x < x1; x += 8) {
                su += uv[r * stride + x];
                sv += uv[r * stride + x + 1];
                nc++;
            }
        printf(" %u,%u,%u", (unsigned)(n ? sy / n : 0), (unsigned)(nc ? su / nc : 0),
               (unsigned)(nc ? sv / nc : 0));
    }
    printf("\n");
    fflush(stdout);
}

/* T32_STREAM_DUMP=<file>: every stream's bytes appended to the file */
static void stream_dump(int n, const IMPEncoderStream *st)
{
    static FILE *f;
    uint32_t total = 0, p;

    if (!f)
        f = fopen(getenv("T32_STREAM_DUMP"), "wb");
    for (p = 0; p < st->packCount; p++) {
        total += st->pack[p].length;
        if (f)
            fwrite((const void *)(uintptr_t)st->pack[p].virAddr, 1, st->pack[p].length, f);
    }
    if (f)
        fflush(f);
    /* #1105: every new SPS (H.264 NAL 7, H.265 NAL 33) as "T32P <n> SPS <hex>" (start code off) */
    for (p = 0; p < st->packCount; p++) {
        static char last[512];
        char hx[512];
        const uint8_t *b = (const uint8_t *)(uintptr_t)st->pack[p].virAddr;
        uint32_t len = st->pack[p].length, k, o;

        for (o = 0; o + 4 < len; o++) {
            uint32_t e;
            if (b[o] || b[o + 1] || b[o + 2] != 1 || ((b[o + 3] & 0x1f) != 7 && ((b[o + 3] >> 1) & 0x3f) != 33))
                continue;
            for (e = o + 3; e + 3 < len && !(b[e] == 0 && b[e + 1] == 0 && (b[e + 2] == 1 || (b[e + 2] == 0 && b[e + 3] == 1))); e++)
                ;
            if (e + 3 >= len)
                e = len;
            for (k = o + 3; k < e && 2 * (k - o - 3) + 3 < sizeof(hx); k++)
                sprintf(hx + 2 * (k - o - 3), "%02x", b[k]);
            if (strcmp(hx, last)) {
                strcpy(last, hx);
                printf("T32P %d SPS %s\n", n, hx);
            }
            break;
        }
    }
    /* pa 0: the stream buffer is process memory (T33 #391, T32 #743) */
    printf("T32J %d %u packs %u seq %u pa 0x%08x\n", n, total, st->packCount, st->seq,
           st->packCount ? st->pack[0].phyAddr : 0u);
    /* JPEG: the frame size of the first pack's SOF0 (#99: encoder-side scaling, vendor vs OpenIMP) */
    if (st->packCount && st->pack[0].length > 4) {
        const uint8_t *j = (const uint8_t *)(uintptr_t)st->pack[0].virAddr;
        uint32_t k;

        for (k = 2; k + 9 < st->pack[0].length && j[0] == 0xff && j[1] == 0xd8; k++)
            if (j[k] == 0xff && j[k + 1] == 0xc0) {
                printf("T32J %d jpeg %ux%u\n", n, (unsigned)(j[k + 7] << 8 | j[k + 8]), (unsigned)(j[k + 5] << 8 | j[k + 6]));
                break;
            }
    }
    fflush(stdout);
}

/* after the teardown: the dump file to physical 0x7800000 (QEMU only: rmem
 * top, unused now; T32_NO_COPYOUT=1 on a camera skips it) for the host's pmemsave (/dev/mem read/write stop at kernel RAM's
 * end; mmap does not) */
static void stream_copy_out(void)
{
    const char *path = getenv("T32_STREAM_DUMP");
    FILE *f;
    long size;
    int fd;
    void *m;

    if (path && getenv("T32_NO_COPYOUT")) {     /* real camera (#742): 0x7800000 is live RAM / rmem there */
        printf("T32J out skipped\n");
        return;
    }
    f = path ? fopen(path, "rb") : NULL;
    if (!f)
        return;
    fseek(f, 0, SEEK_END);
    size = ftell(f);
    rewind(f);
    fd = open("/dev/mem", O_RDWR | O_SYNC);
    m = fd < 0 || size <= 0 ? MAP_FAILED :
        mmap(NULL, (size_t)size, PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0x7800000);
    if (m != MAP_FAILED) {
        size_t n = fread(m, 1, (size_t)size, f);
        msync(m, (size_t)size, MS_SYNC);
        munmap(m, (size_t)size);
        printf("T32J out %ld copied %zu\n", size, n);
    } else {
        printf("T32J out failed\n");
    }
    if (fd >= 0)
        close(fd);
    fclose(f);
}

/* "bind": the test receiver behind DEV_ID_ENC group 0 */
typedef int (*sink_fn)(void *ctx, int fs_chn, IMPFrameInfo *frame);
static pthread_mutex_t sink_lock = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t sink_cond = PTHREAD_COND_INITIALIZER;
static int sink_frames;

static int test_sink(void *ctx, int fs_chn, IMPFrameInfo *frame)
{
    (void)ctx;
    pthread_mutex_lock(&sink_lock);
    if (!sink_frames++) {
        printf("T32F bound chn %d index %d\n", fs_chn, frame->index);
        frame_report("bound", frame);
    }
    pthread_cond_broadcast(&sink_cond);
    pthread_mutex_unlock(&sink_lock);
    return 0;
}

static void proc_status(void)
{
    char line[160];
    FILE *f;

    if (getenv("T32_NO_PROC"))          /* vendor tx-isp-t32.ko oopses reading it */
        return;
    f = fopen("/proc/jz/isp/isp-m0", "r");

    if (!f) {
        printf("T32P no /proc/jz/isp/isp-m0\n");
        return;
    }
    while (fgets(line, sizeof line, f))
        printf("T32P %s", line);
    fclose(f);
    fflush(stdout);
}

/* ---- "osd" (#297) ------------------------------------------------------- */
#define OSD_TEXT_W 320                  /* multiple of 16: same IPU src_w as the vendor */
#define OSD_TEXT_H 36
#define OSD_2BIT_W 128
#define OSD_2BIT_H 32
#define OSD_NRGN 4
static IMPRgnHandle osd_rgn[OSD_NRGN];
static uint32_t osd_text[OSD_TEXT_W * OSD_TEXT_H];
static uint8_t osd_2bit[OSD_2BIT_W * OSD_2BIT_H / 4];

/* 5x7 glyphs, rows top down, bit 4 = left column */
static const struct { char c; uint8_t row[7]; } osd_font[] = {
    { '0', { 14, 17, 19, 21, 25, 17, 14 } }, { '1', { 4, 12, 4, 4, 4, 4, 14 } },
    { '2', { 14, 17, 1, 2, 4, 8, 31 } },     { '3', { 31, 2, 4, 2, 1, 17, 14 } },
    { '4', { 2, 6, 10, 18, 31, 2, 2 } },     { '5', { 31, 16, 30, 1, 1, 17, 14 } },
    { '6', { 6, 8, 16, 30, 17, 17, 14 } },   { '7', { 31, 1, 2, 4, 8, 8, 8 } },
    { '8', { 14, 17, 17, 14, 17, 17, 14 } }, { '9', { 14, 17, 17, 15, 1, 2, 12 } },
    { ':', { 0, 12, 12, 0, 12, 12, 0 } },    { '-', { 0, 0, 0, 31, 0, 0, 0 } },
    { 'D', { 28, 18, 17, 17, 17, 18, 28 } }, { 'O', { 14, 17, 17, 17, 17, 17, 14 } },
    { 'S', { 15, 16, 16, 14, 1, 1, 30 } },   { 'T', { 31, 4, 4, 4, 4, 4, 4 } },
};

/* white text (scale 4) on a half-transparent black box, BGRA bytes */
static void osd_render_text(const char *text)
{
    int i, x0 = 8, k;

    for (i = 0; i < OSD_TEXT_W * OSD_TEXT_H; i++)
        osd_text[i] = 0x80000000u;              /* A=0x80, black */
    for (; *text && x0 + 20 <= OSD_TEXT_W; text++, x0 += 24)
        for (k = 0; k < (int)(sizeof osd_font / sizeof osd_font[0]); k++) {
            int r, c;
            if (osd_font[k].c != *text)
                continue;
            for (r = 0; r < 7 * 4; r++)
                for (c = 0; c < 5 * 4; c++)
                    if (osd_font[k].row[r / 4] & (16 >> (c / 4)))
                        osd_text[(r + 4) * OSD_TEXT_W + x0 + c] = 0xffffffffu;
        }
}

static void osd_attr_print(const char *tag, const IMPOSDRgnAttr *a, const IMPOSDRgnAttr *b)
{
    const uint32_t *x = (const uint32_t *)(const void *)a, *y = (const uint32_t *)(const void *)b;
    unsigned k;

    printf("T32O %s size %u diff:", tag, (unsigned)sizeof *a);
    for (k = 0; k < sizeof *a / 4; k++)
        if (x[k] != y[k])
            printf(" w%u", k);
    printf("\n");
}

static int step(const char *name, int rc);
#define STEP(call) (mark ? mark(#call) : (void)0, step(#call, (call)))

/* "enc2" (#453): two encoder channels at once, each on its own FrameSource channel (1280x720 and 640x360: the QEMU rmem holds no more), N streams
 * each polled by one thread per channel.  T32_ENC2=h265,h265 picks the codec of channel 0,1 (default h265,h265: two
 * channels on one engine, the shared section buffer and lock of the T33 #391). */
struct enc2_arg { int chn, streams, got; };

static void *enc2_poll(void *p)
{
    struct enc2_arg *a = p;
    int i;

    for (i = 0; i < a->streams; i++) {
        IMPEncoderStream st;
        if (IMP_Encoder_PollingStream(a->chn, 10000) || IMP_Encoder_GetStream(a->chn, &st, 1))
            continue;
        a->got++;
        IMP_Encoder_ReleaseStream(a->chn, &st);
    }
    return NULL;
}

static int enc2_run(const IMPFSChnAttr *fs, int streams)
{
    static const int sz[2][2] = { { 1280, 720 }, { 640, 360 } };
    const char *cs = getenv("T32_ENC2") ? getenv("T32_ENC2") : "h265,h265";
    char c0[16] = "h265", c1[16] = "h265";
    struct enc2_arg arg[2];
    pthread_t th[2];
    int c, ok = 1;

    sscanf(cs, "%15[^,],%15s", c0, c1);
    for (c = 0; c < 2; c++) {
        const char *cn = c ? c1 : c0;
        IMPFSChnAttr a = *fs;
        IMPEncoderProfile pr = !strcmp(cn, "jpeg") ? T32_PROFILE_JPEG :
                               !strcmp(cn, "h265") ? T32_PROFILE_HEVC_MAIN : T32_PROFILE_AVC_MAIN;
        IMPEncoderCHNAttr ea;
        IMPCell s = { DEV_ID_FS, c, 0 }, d = { DEV_ID_ENC, c, 0 };

        a.picWidth = a.scaler.outwidth = sz[c][0];
        a.picHeight = a.scaler.outheight = sz[c][1];
        if (STEP(IMP_FrameSource_CreateChn(c, &a)) || STEP(IMP_Encoder_CreateGroup(c)) ||
            STEP(IMP_Encoder_SetDefaultParam(&ea, pr, pr == T32_PROFILE_JPEG ? IMP_ENC_RC_MODE_FIXQP : IMP_ENC_RC_MODE_CBR,
                                             sz[c][0], sz[c][1], 15, 1, 15, 0, -1, 1000)) ||
            STEP(IMP_Encoder_CreateChn(c, &ea)) || STEP(IMP_Encoder_RegisterChn(c, c)) || STEP(IMP_System_Bind(&s, &d)))
            return 0;
    }
    for (c = 0; c < 2; c++)
        if (STEP(IMP_FrameSource_EnableChn(c)) || STEP(IMP_Encoder_StartRecvPic(c)))
            return 0;
    for (c = 0; c < 2; c++) {
        arg[c].chn = c; arg[c].streams = streams; arg[c].got = 0;
        pthread_create(&th[c], NULL, enc2_poll, &arg[c]);
    }
    for (c = 0; c < 2; c++) {
        pthread_join(th[c], NULL);
        printf("T32S enc%d streams %d/%d\n", c, arg[c].got, streams);
        ok &= arg[c].got == streams;
    }
    for (c = 1; c >= 0; c--) {
        IMPCell s = { DEV_ID_FS, c, 0 }, d = { DEV_ID_ENC, c, 0 };
        STEP(IMP_Encoder_StopRecvPic(c));
        STEP(IMP_FrameSource_DisableChn(c));
        STEP(IMP_System_UnBind(&s, &d));
        STEP(IMP_Encoder_UnRegisterChn(c));
        STEP(IMP_Encoder_DestroyChn(c));
        STEP(IMP_Encoder_DestroyGroup(c));
        STEP(IMP_FrameSource_DestroyChn(c));
    }
    return ok;
}

/* regions + group 0; returns 0 when every step worked */
static int osd_setup(void)
{
    IMPOSDRgnAttr a[OSD_NRGN], back;
    IMPOSDGrpRgnAttr g;
    IMPOSDRgnCreateStat cs;
    int i, ok = 1;

    memset(a, 0, sizeof a);
    osd_render_text("T32 OSD 11-11");
    a[0].type = OSD_REG_PIC;
    a[0].fmt = T23_OSD_PIX_BGRA;
    a[0].rect.p0.x = 64;
    a[0].rect.p0.y = 64;
    a[0].rect.p1.x = 64 + OSD_TEXT_W - 1;
    a[0].rect.p1.y = 64 + OSD_TEXT_H - 1;
    a[0].data.picData.pData = osd_text;
    a[1].type = OSD_REG_COVER;
    a[1].fmt = T23_OSD_PIX_BGRA;
    a[1].rect.p0.x = 640;
    a[1].rect.p0.y = 240;
    a[1].rect.p1.x = 640 + 255;
    a[1].rect.p1.y = 240 + 159;
    a[1].data.coverData.color = 0xff00ff00u;
    a[2].type = OSD_REG_RECT;
    a[2].fmt = T23_OSD_PIX_MONOWHITE;     /* vendor 2.2.0 draws lines only with fmt 8 */
    a[2].rect.p0.x = 1100;
    a[2].rect.p0.y = 500;
    a[2].rect.p1.x = 1499;
    a[2].rect.p1.y = 799;
    a[2].data.lineRectData.color = 0xffff0000u;
    a[2].data.lineRectData.linewidth = 6;
    a[3].type = OSD_REG_PIC;
    a[3].fmt = T23_OSD_PIX_2BIT;
    a[3].rect.p0.x = 64;
    a[3].rect.p0.y = 800;
    a[3].rect.p1.x = 64 + OSD_2BIT_W - 1;
    a[3].rect.p1.y = 800 + OSD_2BIT_H - 1;
    for (i = 0; i < (int)sizeof osd_2bit; i++)
        osd_2bit[i] = (uint8_t)((i / (OSD_2BIT_W / 16)) & 1 ? 0x55 : 0xaa);
    a[3].data.picData.pData = osd_2bit;
    a[3].bitAttr.twobit_mask = 0x3;
    a[3].bitAttr.twobit_bit0_fmt = 0xffffff00u;
    a[3].bitAttr.twobit_bit1_fmt = 0xff0000ffu;

    ok &= STEP(IMP_OSD_CreateGroup(0)) == 0;
    for (i = 0; i < OSD_NRGN; i++) {
        osd_rgn[i] = IMP_OSD_CreateRgn(NULL);
        printf("T32O create %d -> %d\n", i, osd_rgn[i]);
        ok &= osd_rgn[i] >= 0;
        ok &= STEP(IMP_OSD_SetRgnAttr(osd_rgn[i], &a[i])) == 0;
        memset(&back, 0x5a, sizeof back);
        printf("T32O getattr %d rc=0x%x\n", i, (unsigned)IMP_OSD_GetRgnAttr(osd_rgn[i], &back));
        osd_attr_print(i == 0 ? "pic" : i == 1 ? "cover" : i == 2 ? "rect" : "2bit", &a[i], &back);
        memset(&g, 0, sizeof g);
        g.show = 1;
        g.gAlphaEn = 0;
        g.fgAlhpa = 0xff;
        g.layer = i;
        g.scalex = g.scaley = 1.0f;
        ok &= STEP(IMP_OSD_RegisterRgn(osd_rgn[i], 0, &g)) == 0;
    }
    /* error codes (vendor 2.2.0 reference) */
    printf("T32O rc getattr(200)=0x%x getattr(100)=0x%x creategroup(12)=0x%x register(.,12)=0x%x"
           " show(100,0)=0x%x start(12)=0x%x\n",
           (unsigned)IMP_OSD_GetRgnAttr(200, &back), (unsigned)IMP_OSD_GetRgnAttr(100, &back),
           (unsigned)IMP_OSD_CreateGroup(12), (unsigned)IMP_OSD_RegisterRgn(osd_rgn[0], 12, &g),
           (unsigned)IMP_OSD_ShowRgn(100, 0, 1), (unsigned)IMP_OSD_Start(12));
    memset(&cs, 0, sizeof cs);
    printf("T32O query(%d)=0x%x status %d\n", osd_rgn[0],
           (unsigned)IMP_OSD_RgnCreate_Query(osd_rgn[0], &cs), cs.status);
    memset(&g, 0, sizeof g);
    printf("T32O getgrp rc=0x%x show %d layer %d fg %d\n",
           (unsigned)IMP_OSD_GetGrpRgnAttr(osd_rgn[2], 0, &g), g.show, g.layer, g.fgAlhpa);
    ok &= STEP(IMP_OSD_Start(0)) == 0;
    return ok ? 0 : -1;
}

static void osd_teardown(void)
{
    int i;

    STEP(IMP_OSD_Stop(0));
    for (i = 0; i < OSD_NRGN; i++) {
        STEP(IMP_OSD_ShowRgn(osd_rgn[i], 0, 0));
        STEP(IMP_OSD_UnRegisterRgn(osd_rgn[i], 0));
        IMP_OSD_DestroyRgn(osd_rgn[i]);
    }
    STEP(IMP_OSD_DestroyGroup(0));
}

/* ---- "isposd" (#336): pictures, lines/rects and covers drawn by the ISP --- */
/* vendor 2.2.0 layouts, filled by byte offset (imp_isp.h / imp_osd.h 2.x):
 * IMPIspOsdAttrAsm 56 B = type, IMPISPOSDAttr (32) at 4, IMPISPOSDBlockAttr
 * (20) at 36; IMPISPDrawBlockAttr 36 B (pinum, msk_size, type @4,
 * color_type @8, cfg @12); IMPISPMaskBlockAttr 24 B; region attribute 272 B
 * with the draw block at 48 and the mask block at 104. */
int IMP_ISP_Tuning_SetOsdPoolSize(int size);
int IMP_ISP_Tuning_CreateOsdRgn(int chn, void *attr);
int IMP_ISP_Tuning_SetOsdRgnAttr(int chn, int handle, void *attr);
int IMP_ISP_Tuning_GetOsdRgnAttr(int chn, int handle, void *attr);
int IMP_ISP_Tuning_ShowOsdRgn(int chn, int handle, int show);
int IMP_ISP_Tuning_DestroyOsdRgn(int chn, int handle);
int IMP_OSD_SetRgnAttr_ISP(int sensornum, IMPOSDRgnAttr *attr, int show);
int IMP_OSD_GetRgnAttr_ISP(int sensornum, IMPOSDRgnAttr *attr, int *show);

#define ISPOSD_MAXRGN 10
#define ISPOSD_W0 64                    /* picture 0: ARGB8888 BGRA 64x32 */
#define ISPOSD_H0 32
#define ISPOSD_W1 32                    /* picture 1: ARGB1555 32x32, group 1 */
#define ISPOSD_H1 32
static int isposd_h[ISPOSD_MAXRGN], isposd_n;
static uint32_t isposd_pic0[ISPOSD_W0 * ISPOSD_H0];
static uint16_t isposd_pic1[ISPOSD_W1 * ISPOSD_H1];

static void put16(uint8_t *p, unsigned v) { p[0] = (uint8_t)v; p[1] = (uint8_t)(v >> 8); }
static void put32(uint8_t *p, uint32_t v) { put16(p, v & 0xffff); put16(p + 2, v >> 16); }

static void isposd_pic_attr(uint8_t *a, int type, int group, int pinum, int x, int y,
                            int w, int h, const void *data, int stride)
{
    memset(a, 0, 56);
    put32(a, 1);                        /* ISP_OSD_REG_PIC */
    put32(a + 4, (uint32_t)type);       /* osd_type: 0 ARGB8888, 1 ARGB1555 */
    put32(a + 8, 0);                    /* IMP_ISP_ARGB_TYPE_BGRA */
    put32(a + 12, 0);                   /* osd_pixel_alpha_disable: off */
    a[33] = (uint8_t)group;             /* osd_group (osd_overlap at 32: 0) */
    a[36] = (uint8_t)pinum;
    a[37] = 1;
    put16(a + 38, (unsigned)x);
    put16(a + 40, (unsigned)y);
    put16(a + 42, (unsigned)w);
    put16(a + 44, (unsigned)h);
    put32(a + 48, (uint32_t)(uintptr_t)data);
    put16(a + 52, (unsigned)stride);
}

static void isposd_dump(const char *tag, const uint8_t *p, int n)
{
    int k;

    printf("T32I %s", tag);
    for (k = 0; k < n; k++)
        printf("%s%02x", k % 4 ? "" : " ", p[k]);
    printf("\n");
}

static int isposd_setup(void)
{
    static uint8_t a[56], back[56];
    static IMPOSDRgnAttr r;
    uint8_t *d = (uint8_t *)&r + 48, *m = (uint8_t *)&r + 104;
    int i, show = -1, ok = 1;

    for (i = 0; i < ISPOSD_W0 * ISPOSD_H0; i++)  /* BGRA bytes: white/blue bars */
        isposd_pic0[i] = (i % ISPOSD_W0) / 8 & 1 ? 0xff0000ffu : 0xffffffffu;
    for (i = 0; i < ISPOSD_W1 * ISPOSD_H1; i++)  /* 1555: opaque checker */
        isposd_pic1[i] = ((i % ISPOSD_W1) / 8 + (i / ISPOSD_W1) / 8) & 1 ? 0x801f : 0x83e0;
    /* region handles until the library says no (its limit per sensor) */
    for (isposd_n = 0; isposd_n < ISPOSD_MAXRGN; isposd_n++) {
        isposd_h[isposd_n] = IMP_ISP_Tuning_CreateOsdRgn(0, NULL);
        printf("T32I create %d -> %d\n", isposd_n, isposd_h[isposd_n]);
        if (isposd_h[isposd_n] < 0)
            break;
    }
    printf("T32I handles %d\n", isposd_n);
    for (i = isposd_n - 1; i >= 2; i--)  /* keep two */
        STEP(IMP_ISP_Tuning_DestroyOsdRgn(0, isposd_h[i]));
    isposd_n = isposd_n < 2 ? isposd_n : 2;
    if (isposd_n < 2)
        return -1;
    printf("T32I create attr %d\n", IMP_ISP_Tuning_CreateOsdRgn(0, a));
    printf("T32I set bad chn %d\n", IMP_ISP_Tuning_SetOsdRgnAttr(5, isposd_h[0], a));
    printf("T32I show free %d\n", IMP_ISP_Tuning_ShowOsdRgn(0, 7, 1));

    isposd_pic_attr(a, 0, 0, isposd_h[0], 64, 48, ISPOSD_W0, ISPOSD_H0, isposd_pic0, ISPOSD_W0 * 4);
    ok &= STEP(IMP_ISP_Tuning_SetOsdRgnAttr(0, isposd_h[0], a)) == 0;
    ok &= STEP(IMP_ISP_Tuning_ShowOsdRgn(0, isposd_h[0], 1)) == 0;
    /* pinum != handle first (the library skips such a picture), then pinum = handle */
    isposd_pic_attr(a, 1, 1, isposd_h[1] + 4, 400, 200, ISPOSD_W1, ISPOSD_H1, isposd_pic1, ISPOSD_W1 * 2);
    ok &= STEP(IMP_ISP_Tuning_SetOsdRgnAttr(0, isposd_h[1], a)) == 0;
    ok &= STEP(IMP_ISP_Tuning_ShowOsdRgn(0, isposd_h[1], 1)) == 0;
    isposd_pic_attr(a, 1, 1, isposd_h[1], 400, 200, ISPOSD_W1, ISPOSD_H1, isposd_pic1, ISPOSD_W1 * 2);
    ok &= STEP(IMP_ISP_Tuning_SetOsdRgnAttr(0, isposd_h[1], a)) == 0;
    ok &= STEP(IMP_ISP_Tuning_ShowOsdRgn(0, isposd_h[1], 1)) == 0;
    memset(back, 0xee, sizeof back);
    printf("T32I getattr rc=%d\n", IMP_ISP_Tuning_GetOsdRgnAttr(0, isposd_h[0], back));
    isposd_dump("attr0", back, 56);
    isposd_pic_attr(a, 0, 0, isposd_h[0], 1900, 48, ISPOSD_W0, ISPOSD_H0, isposd_pic0, ISPOSD_W0 * 4);
    printf("T32I set outside %d\n", IMP_ISP_Tuning_SetOsdRgnAttr(0, isposd_h[0], a));

    /* ISP draw blocks: a line (pinum 0) and a range (pinum 1), then a cover */
    memset(&r, 0, sizeof r);
    r.type = OSD_REG_ISP_LINE_RECT;
    d[0] = 0;                           /* pinum */
    put32(d + 4, 2);                    /* IMP_ISP_DRAW_LINE */
    put32(d + 8, 1);                    /* IMPISP_MASK_TYPE_YUV */
    d[12] = 1;
    put16(d + 14, 200); put16(d + 16, 600); put16(d + 18, 800); put16(d + 20, 600);
    d[25] = 255; d[26] = 0; d[27] = 0;  /* y, u, v */
    d[28] = 5; d[29] = 4;               /* width, alpha */
    ok &= STEP(IMP_OSD_SetRgnAttr_ISP(0, &r, 1)) == 0;
    memset(d, 0, 36);
    d[0] = 1;
    put32(d + 4, 1);                    /* IMP_ISP_DRAW_RANGE */
    put32(d + 8, 0);                    /* RGB colour, the library adds the YUV */
    d[12] = 1;
    put16(d + 14, 1200); put16(d + 16, 600); put16(d + 18, 300); put16(d + 20, 200);
    d[22] = 0; d[23] = 255; d[24] = 0;  /* green */
    d[28] = 5; d[29] = 4; put16(d + 30, 50);
    ok &= STEP(IMP_OSD_SetRgnAttr_ISP(0, &r, 1)) == 0;
    memset(&r, 0, sizeof r);
    r.type = OSD_REG_ISP_COVER;
    m[0] = 0; m[1] = 0; m[2] = 1;       /* chx, pinum, enable */
    put16(m + 4, 300); put16(m + 6, 900); put16(m + 8, 200); put16(m + 10, 120);
    put32(m + 12, 1);                   /* YUV */
    m[19] = 40; m[20] = 200; m[21] = 60;
    ok &= STEP(IMP_OSD_SetRgnAttr_ISP(0, &r, 1)) == 0;
    r.type = OSD_REG_ISP_PIC;
    printf("T32I set isp-pic %d\n", IMP_OSD_SetRgnAttr_ISP(0, &r, 1));
    memset(&r, 0xee, sizeof r);
    printf("T32I getattr isp rc=%d show=%d\n", IMP_OSD_GetRgnAttr_ISP(0, &r, &show), show);
    isposd_dump("draw", (uint8_t *)&r + 48, 80);
    return ok ? 0 : -1;
}

static void isposd_teardown(void)
{
    int i;

    for (i = 0; i < isposd_n; i++) {
        STEP(IMP_ISP_Tuning_ShowOsdRgn(0, isposd_h[i], 0));
        STEP(IMP_ISP_Tuning_DestroyOsdRgn(0, isposd_h[i]));
    }
}

/* #784 group 4: T32_ISP_ALGO=1 registers a custom AE + AWB library before EnableSensor (callbacks count and log the
 * values they get, answer change = 0); =2 also answers change = 1 (AE: line unit, 400 lines, again / dgain 1024;
 * AWB: r / b 256), so the set ioctls run.  T33 2.0.2.1 layouts as raw words (IMPISPAeInfo 1996 bytes: unit at +1936,
 * sensor_attr hts / vts / fps at +1976; IMPISPAeAttr 56 bytes, change first; IMPISPAwbAttr 16 bytes). */
int IMP_ISP_SetAeAlgoFunc(int num, void *rec);
int IMP_ISP_SetAwbAlgoFunc(int num, void *rec);
static volatile int algo_mode, ae_n_open, ae_n_close, ae_n_handle, ae_n_notify, awb_n_open, awb_n_close, awb_n_handle;
static volatile uint32_t ae_init_w[32], ae_info_w[6], awb_info_w[4];
static int ae_open_cb(void *p, void *init) { (void)p; memcpy((void *)ae_init_w, init, sizeof(ae_init_w)); ae_n_open++; return 0; }
static void ae_close_cb(void *p) { (void)p; ae_n_close++; }
static void ae_handle_cb(void *p, void *info, void *attr)
{
    const uint32_t *i = info;
    uint32_t *a = attr;

    (void)p;
    ae_info_w[0] = i[1936 / 4]; ae_info_w[1] = i[1936 / 4 + 1]; ae_info_w[2] = i[1936 / 4 + 2];
    ae_info_w[3] = i[1976 / 4]; ae_info_w[4] = i[1976 / 4 + 1]; ae_info_w[5] = i[1976 / 4 + 2];
    memset(a, 0, 56);
    if (algo_mode == 2) { a[0] = 1; a[1] = 0; a[2] = 400; a[3] = 1024; a[4] = 1024; a[5] = 1024; }
    ae_n_handle++;
}
static int ae_notify_cb(void *p, int n, void *d) { (void)p; (void)d; if (n == 0) ae_n_notify++; return 0; }
static int awb_open_cb(void *p, void *init) { (void)p; (void)init; awb_n_open++; return 0; }
static void awb_close_cb(void *p) { (void)p; awb_n_close++; }
static void awb_handle_cb(void *p, void *info, void *attr)
{
    const uint32_t *i = info;
    uint32_t *a = attr;

    (void)p;
    memcpy((void *)awb_info_w, i, sizeof(awb_info_w));
    memset(a, 0, 16);
    if (algo_mode == 2) { a[0] = 1; a[1] = 256; a[2] = 256; }
    awb_n_handle++;
}
static int awb_notify_cb(void *p, int n, void *d) { (void)p; (void)n; (void)d; return 0; }
static void *ae_rec[5] = { (void *)0x1234, (void *)ae_open_cb, (void *)ae_close_cb, (void *)ae_handle_cb, (void *)ae_notify_cb };
static void *awb_rec[5] = { (void *)0x5678, (void *)awb_open_cb, (void *)awb_close_cb, (void *)awb_handle_cb, (void *)awb_notify_cb };

static void algo_print(const char *at)
{
    printf("T32A %s ae open %d handle %d notify %d close %d | init maxit %u maxag %u fps 0x%x | info unit %u it %u ag %u hts %u vts %u fps 0x%x"
           " | awb open %d handle %d close %d | info r %u b %u rs %u bs %u\n", at, ae_n_open, ae_n_handle, ae_n_notify, ae_n_close,
           ae_init_w[9], ae_init_w[10], ae_init_w[25], ae_info_w[0], ae_info_w[1], ae_info_w[2], ae_info_w[3], ae_info_w[4], ae_info_w[5],
           awb_n_open, awb_n_handle, awb_n_close, awb_info_w[0], awb_info_w[1], awb_info_w[2], awb_info_w[3]);
    fflush(stdout);
}

static int step(const char *name, int rc)
{
    printf("T32S %-40s rc=%d\n", name, rc);
    fflush(stdout);
    return rc;
}

#define MUST(call) do { if (STEP(call)) goto fail; } while (0)

/* row 44: IMP_Encoder_Query (vendor 2.x IMPEncoderCHNStat, 6 words) */
static void query_print(int i, const char *at)
{
    IMPEncoderCHNStat q;
    int rc;

    memset(&q, 0xee, sizeof(q));
    rc = IMP_Encoder_Query(0, &q);
    printf("T32Q %d %s rc %d reg %d leftPics %u bytes %u frames %u packs %u work_done %u\n", i, at, rc,
           (int)q.registered, q.leftPics, q.leftStreamBytes, q.leftStreamFrames, q.curPacks, q.work_done);
}

int main(int argc, char **argv)
{
    const char *codec = argc > 1 ? argv[1] : "h264";
    int streams = argc > 2 ? atoi(argv[2]) : 5;
    const char *sensor = argc > 3 ? argv[3] : "cv8001";
    int addr = argc > 4 ? (int)strtol(argv[4], NULL, 0) : 0x35;
    if (getenv("T32_LINEBUF"))         /* #975: keep the lines before a library fault (stdout is a pipe over ssh) */
        setvbuf(stdout, NULL, _IOLBF, 0);
    int bin_test = !strcmp(codec, "bin");
    int bind_test = !strcmp(codec, "bind");
    int fs3 = !strcmp(codec, "fs3");
    int enc2 = !strcmp(codec, "enc2");
    int vpu_cycles = !strcmp(codec, "vpu");
    int osd = !strcmp(codec, "osd");
    int isposd = !strcmp(codec, "isposd");
    int isp_only = !strcmp(codec, "isp") || bin_test;
    int enc = strcmp(codec, "none") != 0 && !bind_test && !fs3 && !isp_only && !vpu_cycles && !enc2;
    IMPSensorInfo si;
    IMPFSChnAttr fs;
    static IMPEncoderCHNAttr ea;
    IMPCell src = { DEV_ID_FS, 0, 0 }, dst = { DEV_ID_ENC, 0, 0 }, ocell = { DEV_ID_OSD, 0, 0 };
    IMPEncoderProfile prof = !strcmp(codec, "jpeg") || isposd ? T32_PROFILE_JPEG :
                             !strcmp(codec, "h265") ? T32_PROFILE_HEVC_MAIN : T32_PROFILE_AVC_MAIN;
    IMPEncoderRcMode rc = getenv("T32_ENC_RC") ? (IMPEncoderRcMode)atoi(getenv("T32_ENC_RC")) :
                          prof == T32_PROFILE_JPEG ? IMP_ENC_RC_MODE_FIXQP : IMP_ENC_RC_MODE_CBR;
    int enc_w = getenv("T32_ENC_W") ? atoi(getenv("T32_ENC_W")) : 1920;
    int enc_h = getenv("T32_ENC_H") ? atoi(getenv("T32_ENC_H")) : 1080;
    int kbps = getenv("T32_ENC_KBPS") ? atoi(getenv("T32_ENC_KBPS")) : 1000;
    int qp_cur = getenv("T32_ENC_QP") ? atoi(getenv("T32_ENC_QP")) : -1, qp_last = qp_cur;
    int i, got = 0;
    long wait_max = 0;
    int poll_ms = getenv("T32_POLL_MS") ? atoi(getenv("T32_POLL_MS")) : 3000;   /* QEMU under host load: raise (#453) */

    if (getenv("T32_ENC_QPS"))          /* "a-b" */
        sscanf(getenv("T32_ENC_QPS"), "%d-%d", &qp_cur, &qp_last);
    mark = (void (*)(const char *))dlsym(RTLD_DEFAULT, "oi_trace_mark");

    memset(&si, 0, sizeof si);
    snprintf(si.name, sizeof si.name, "%s", sensor);
    si.cbus_type = TX_SENSOR_CONTROL_INTERFACE_I2C;
    snprintf(si.i2c.type, sizeof si.i2c.type, "%s", sensor);
    si.i2c.addr = addr;
    si.i2c.i2c_adapter = 0;
    si.rst_gpio = si.pwdn_gpio = si.power_gpio = -1;
    si.switch_gpio = -1;

    memset(&fs, 0, sizeof fs);
    /* T32_FS_W / T32_FS_H (#99 T33 gap): FrameSource channel size other than the encoder size
     * (encoder scaling, SetChnResizeMode); default = encoder size */
    fs.picWidth = getenv("T32_FS_W") ? atoi(getenv("T32_FS_W")) : enc_w;
    fs.picHeight = getenv("T32_FS_H") ? atoi(getenv("T32_FS_H")) : enc_h;
    fs.pixFmt = PIX_FMT_NV12;
    fs.scaler.enable = 1;
    fs.scaler.outwidth = fs.picWidth;
    fs.scaler.outheight = fs.picHeight;
    /* T32_FS_FPS=<n>: other channel rate (#921 frame-rate drop A/B); default 15 */
    fs.outFrmRateNum = getenv("T32_FS_FPS") ? atoi(getenv("T32_FS_FPS")) : 15;
    fs.outFrmRateDen = 1;
    fs.nrVBs = 2;
    fs.type = FS_PHY_CHANNEL;

    if (isp_only && streams > 1) {      /* "isp N": N-1 extra full cycles first */
        for (i = 1; i < streams; i++) {
            MUST(IMP_ISP_Open());
            MUST(IMP_ISP_AddSensor(IMPVI_MAIN, &si));
            MUST(IMP_ISP_EnableSensor(IMPVI_MAIN, &si));
            MUST(IMP_System_Init());
            proc_status();
            if (bin_test) {             /* "bin N": leave each extra cycle at night (#303) */
                IMPISPRunningMode rm = IMPISP_RUNNING_MODE_NIGHT;
                STEP(IMP_ISP_EnableTuning());
                STEP(IMP_ISP_Tuning_SetISPRunningMode(IMPVI_MAIN, &rm));
                STEP(IMP_ISP_DisableTuning());
            }
            MUST(IMP_System_Exit());
            MUST(IMP_ISP_DisableSensor(IMPVI_MAIN));
            MUST(IMP_ISP_DelSensor(IMPVI_MAIN, &si));
            MUST(IMP_ISP_Close());
        }
    }
    MUST(IMP_ISP_Open());
    MUST(IMP_ISP_AddSensor(IMPVI_MAIN, &si));
    if (getenv("T32_ISP_ALGO") && (algo_mode = atoi(getenv("T32_ISP_ALGO")))) {
        STEP(IMP_ISP_SetAeAlgoFunc(0, ae_rec));
        STEP(IMP_ISP_SetAwbAlgoFunc(0, awb_rec));
    }
    MUST(IMP_ISP_EnableSensor(IMPVI_MAIN, &si));
    if (osd)
        STEP(IMP_OSD_SetPoolSize(512 * 1024));
    if (isposd)
        STEP(IMP_ISP_Tuning_SetOsdPoolSize(512 * 1024));
    if (getenv("T32_ENC_MS")) {         /* #784 group 3: "ms=M:S,jms=M:S,ivpu=N,jbs=N" before IMP_System_Init */
        const char *ms = getenv("T32_ENC_MS"), *q;
        int m, sz;

        if ((q = strstr(ms, "jms=")) && sscanf(q + 4, "%d:%d", &m, &sz) == 2)
            STEP(IMP_Encoder_SetJpegMultiSectionMode(m, sz, 2));
        if ((q = strstr(ms, "ms=")) && (q == ms || q[-1] == ',') && sscanf(q + 3, "%d:%d", &m, &sz) == 2)
            STEP(IMP_Encoder_SetMultiSectionMode(m, sz, 2));
        if ((q = strstr(ms, "ivpu=")))
            STEP(IMP_Encoder_SetIvpuBsSize((uint32_t)atoi(q + 5)));
        if ((q = strstr(ms, "jbs=")))
            STEP(IMP_Encoder_SetJpegBsSize((uint32_t)atoi(q + 4)));
    }
    MUST(IMP_System_Init());
    if (bin_test) {                     /* #289: day/night bin switch */
        IMPISPRunningMode rm = IMPISP_RUNNING_MODE_NIGHT;
        STEP(IMP_ISP_EnableTuning());   /* vendor needs it; OpenIMP T32: stub */
        if (getenv("T32_BIN_GET_FIRST")) {      /* #303: the mode before any switch */
            IMPISPRunningMode before = (IMPISPRunningMode)-1;
            STEP(IMP_ISP_Tuning_GetISPRunningMode(IMPVI_MAIN, &before));
            printf("T32S running mode before %d\n", (int)before);
        }
        STEP(IMP_ISP_Tuning_SetISPRunningMode(IMPVI_MAIN, &rm));
        STEP(IMP_ISP_Tuning_GetISPRunningMode(IMPVI_MAIN, &rm));
        printf("T32S running mode %d\n", (int)rm);
        proc_status();
        rm = IMPISP_RUNNING_MODE_DAY;
        if (!getenv("T32_BIN_END_NIGHT"))       /* openimp #504: leave the ISP at night (list dump) */
            STEP(IMP_ISP_Tuning_SetISPRunningMode(IMPVI_MAIN, &rm));
        fflush(stdout);
        if (getenv("T32_BIN_HOLD"))             /* #504: keep the ISP open N s (list dump from the shell) */
            sleep((unsigned)atoi(getenv("T32_BIN_HOLD")));
        STEP(IMP_ISP_DisableTuning());
    }
    if (isp_only) {
        proc_status();
        STEP(IMP_System_Exit());
        STEP(IMP_ISP_DisableSensor(IMPVI_MAIN));
        STEP(IMP_ISP_DelSensor(IMPVI_MAIN, &si));
        STEP(IMP_ISP_Close());
        proc_status();
        printf("T32S end ok=1\n");
        return 0;
    }
    STEP(IMP_ISP_EnableTuning());       /* OpenIMP T32: stub until the tuning issue */
    if (vpu_cycles) {                   /* #291: soc_vpu request/release cycles */
        int ok = 1;
        static IMPEncoderCHNAttr va;
        for (i = 0; i < streams && ok; i++) {
            ok &= STEP(IMP_Encoder_CreateGroup(0)) == 0;
            ok &= STEP(IMP_Encoder_SetDefaultParam(&va, T32_PROFILE_JPEG, IMP_ENC_RC_MODE_FIXQP,
                                                   1920, 1080, 15, 1, 15, 0, -1, 0)) == 0;
            ok &= STEP(IMP_Encoder_CreateChn(0, &va)) == 0;
            ok &= STEP(IMP_Encoder_RegisterChn(0, 0)) == 0;
            ok &= STEP(IMP_Encoder_UnRegisterChn(0)) == 0;
            ok &= STEP(IMP_Encoder_DestroyChn(0)) == 0;
            ok &= STEP(IMP_Encoder_DestroyGroup(0)) == 0;
        }
        printf("T32S vpu cycles %d/%d\n", ok ? streams : i - 1, streams);
        got = ok ? streams : 0;
        goto teardown;
    }
    if (fs3) {                          /* #290: the three framechans at once */
        static const int sz[3][2] = { { 1920, 1080 }, { 1280, 720 }, { 640, 360 } };
        int c, ok = 1;
        for (c = 0; c < 3; c++) {
            IMPFSChnAttr a = fs;
            a.picWidth = a.scaler.outwidth = sz[c][0];
            a.picHeight = a.scaler.outheight = sz[c][1];
            MUST(IMP_FrameSource_CreateChn(c, &a));
            MUST(IMP_FrameSource_EnableChn(c));
            MUST(IMP_FrameSource_SetFrameDepth(c, 1));
        }
        for (c = 0; c < 3; c++) {
            int n = 0;
            for (i = 0; i < streams; i++) {
                IMPFrameInfo *frame;
                if (IMP_FrameSource_GetFrame(c, (void **)&frame))
                    continue;
                if (!n) {
                    char tag[8];
                    snprintf(tag, sizeof tag, "chn%d", c);
                    frame_report(tag, frame);
                }
                n++;
                IMP_FrameSource_ReleaseFrame(c, frame);
            }
            printf("T32S chn%d frames %d/%d\n", c, n, streams);
            ok &= n == streams;
        }
        for (c = 2; c >= 0; c--) {
            STEP(IMP_FrameSource_DisableChn(c));
            STEP(IMP_FrameSource_DestroyChn(c));
        }
        got = ok ? streams : 0;
        goto teardown;
    }
    if (enc2) {                         /* #453: two encoder channels at once */
        got = enc2_run(&fs, streams) ? streams : 0;
        goto teardown;
    }
again:
    if (getenv("T32_FS_ROTATE") && qp_cur == qp_last) {      /* #731 (not with T32_ENC_QPS): OpenIMP SetChnRotate (1 = 90 CCW, 2 = 90 CW, 3 = 180) */
        int rmode = atoi(getenv("T32_FS_ROTATE")), rrc = -1;
        int (*rot)(int, int, int, int) = (int (*)(int, int, int, int))dlsym(RTLD_DEFAULT,
                                                                           "IMP_FrameSource_SetChnRotate");
        if (rot)
            rrc = rot(0, rmode, enc_w, enc_h);
        printf("T32S SetChnRotate(0, %d, %d, %d) rc=%d\n", rmode, enc_w, enc_h, rrc);
        if (rrc == 0 && (rmode == 1 || rmode == 2)) {
            int t = enc_w;
            enc_w = enc_h;
            enc_h = t;
        }
    }
    MUST(IMP_FrameSource_CreateChn(0, &fs));
    MUST(IMP_FrameSource_SetChnAttr(0, &fs));
    if (getenv("T32_FS_ALIGN")) {       /* #784 group 4: "E:W:H" SetYuvAlign before EnableChn (0/1/2 = 8/16/32 byte) */
        struct { int32_t enable, w, h; } al;   /* IMPFrameAlign of the T33 2.0.2.1 header */
        int e = 0, aw = 0, ah = 0;

        sscanf(getenv("T32_FS_ALIGN"), "%d:%d:%d", &e, &aw, &ah);
        al.enable = e;
        al.w = aw;
        al.h = ah;
        STEP(IMP_FrameSource_SetYuvAlign(0, &al));
    }
    if (getenv("T32_FS_NOCOPY"))        /* #784 group 4: SetFrameDepthCopyType before SetFrameDepth */
        STEP(IMP_FrameSource_SetFrameDepthCopyType(0, atoi(getenv("T32_FS_NOCOPY"))));
    if (enc) {
        MUST(IMP_Encoder_CreateGroup(0));
        MUST(IMP_Encoder_SetDefaultParam(&ea, prof, rc, enc_w, enc_h, 15, 1, 15, 0, qp_cur, kbps));
        if (getenv("T32_ENC_CROP")) {   /* #99: encAttr.crop "x:y:w:h" (the source window of the encoder-side scaling) */
            unsigned cx = 0, cy = 0, cw = 0, chh = 0;
            if (sscanf(getenv("T32_ENC_CROP"), "%u:%u:%u:%u", &cx, &cy, &cw, &chh) == 4) {
                ea.encAttr.crop.enable = 1;
                ea.encAttr.crop.x = cx;
                ea.encAttr.crop.y = cy;
                ea.encAttr.crop.w = cw;
                ea.encAttr.crop.h = chh;
            }
        }
        {                               /* the default channel attribute, as words */
            const uint32_t *w = (const uint32_t *)(const void *)&ea;
            unsigned k;
            printf("T32A");
            for (k = 0; k < sizeof ea / 4; k++)
                printf(" %08x", w[k]);
            printf("\n");
        }
        if (getenv("T32_ENC_RCP")) {    /* row 27: RC parameters "ip=N,pp=N,ib=N,st=N,fl=N,ql=N,cp=N" */
            IMPEncoderAttrRcMode *m = &ea.rcAttr.attrRcMode;
            const char *p = getenv("T32_ENC_RCP");
            char k[3];
            int v, n;

            while (p && sscanf(p, "%2[a-z]=%d%n", k, &v, &n) == 2) {
                /* #2373: "bq/mx/mn" = blkQpEn / maxQp / minQp, the same three bytes in every
                 * rate-controlled mode (CBR, VBR, SMART, CVBR, AVBR) */
                if (m->rcMode != IMP_ENC_RC_MODE_FIXQP &&
                    (!strcmp(k, "bq") || !strcmp(k, "mx") || !strcmp(k, "mn"))) {
                    IMPEncoderAttrH264CBR *c = &m->attrH264Cbr;
                    if (k[0] == 'b') c->blkQpEn = v != 0;
                    else if (k[1] == 'x') c->maxQp = (uint8_t)v;
                    else c->minQp = (uint8_t)v;
                } else if (m->rcMode == IMP_ENC_RC_MODE_CBR) {
                    IMPEncoderAttrH264CBR *c = &m->attrH264Cbr;
                    if (!strcmp(k, "ip")) c->IPfrmQPDelta = (uint16_t)v;
                    else if (!strcmp(k, "pp")) c->PPfrmQPDelta = (uint16_t)v;
                    else if (!strcmp(k, "ib")) c->iBiasLvl = (int8_t)v;
                    else if (!strcmp(k, "st")) c->staticTime = (uint32_t)v;
                    else if (!strcmp(k, "fl")) c->flucLvl = (uint8_t)v;
                    else if (!strcmp(k, "ql")) c->qualityLvl = (uint32_t)v;
                } else if (m->rcMode == IMP_ENC_RC_MODE_VBR) {
                    IMPEncoderAttrH264VBR *b = &m->attrH264Vbr;
                    if (!strcmp(k, "ib")) b->iBiasLvl = (int8_t)v;
                    else if (!strcmp(k, "st")) b->staticTime = (uint32_t)v;
                    else if (!strcmp(k, "ql")) b->qualityLvl = (uint32_t)v;
                    else if (!strcmp(k, "cp")) b->changePos = (uint32_t)v;
                }
                printf("T32S rc param %s = %d (mode %d)\n", k, v, (int)m->rcMode);
                p = strchr(p + n, ',') ? strchr(p + n, ',') + 1 : NULL;
            }
        }
        if (getenv("T32_ENC_IVDC"))     /* #301: ISP -> encoder direct (IVDC) */
            ea.bEnableIvdc = atoi(getenv("T32_ENC_IVDC")) != 0;
        if (getenv("T32_ENC_PRE")) {    /* #784: enables the vendor takes only before CreateChn ("mq,qpgai") */
            int (*en)(int, int);
            if (strstr(getenv("T32_ENC_PRE"), "mq") &&
                (en = (int (*)(int, int))dlsym(RTLD_DEFAULT, "IMP_Encoder_SetMotionQualityEnable")) != NULL)
                printf("T32C pre SetMotionQualityEnable = %d\n", en(0, 1));
            if (strstr(getenv("T32_ENC_PRE"), "fisheye") &&
                (en = (int (*)(int, int))dlsym(RTLD_DEFAULT, "IMP_Encoder_SetFisheyeEnableStatus")) != NULL)
                printf("T32C pre SetFisheyeEnableStatus = %d\n", en(0, 1));
            if (strstr(getenv("T32_ENC_PRE"), "qpgai") &&
                (en = (int (*)(int, int))dlsym(RTLD_DEFAULT, "IMP_Encoder_SetChnQpgAIEnable")) != NULL)
                printf("T32C pre SetChnQpgAIEnable = %d\n", en(0, 1));
        }
        if (getenv("T32_ENC_RDBS")) {   /* row 37: IMP_Encoder_SetRdBufShare before CreateChn */
            extern int IMP_Encoder_SetRdBufShare(int encChn, int enable);  /* exported, not in the T32 header */
            int rv = atoi(getenv("T32_ENC_RDBS"));
            printf("T32S rdbufshare %d ret %d\n", rv, IMP_Encoder_SetRdBufShare(0, rv));
        }
        if (getenv("T32_ENC_QPGAI")) {  /* #99: SetChnQpgAIEnable must precede CreateChn */
            int (*qe)(int, int) = (int (*)(int, int))dlsym(RTLD_DEFAULT, "IMP_Encoder_SetChnQpgAIEnable");
            printf("T32C pre SetChnQpgAIEnable = %d\n", qe ? qe(0, 1) : -999);
        }
        MUST(IMP_Encoder_CreateChn(0, &ea));
        MUST(IMP_Encoder_RegisterChn(0, 0));
        if (getenv("T32_ENC_FRMUSED")) {        /* #784: "E:M:T" SetChnFrmUsedMode after CreateChn */
            IMPEncoderAttrFrmUsed fu = {0}, rb = {0};
            int e = 0, m = 0, t = 0;

            sscanf(getenv("T32_ENC_FRMUSED"), "%d:%d:%d", &e, &m, &t);
            fu.enable = e != 0;
            fu.frmUsedMode = (EncFrmUsedMode)m;
            fu.frmUsedTimes = (uint32_t)t;
            STEP(IMP_Encoder_SetChnFrmUsedMode(0, &fu));
            STEP(IMP_Encoder_GetChnFrmUsedMode(0, &rb));
            printf("T32S frmused %d %d %u\n", (int)rb.enable, (int)rb.frmUsedMode, rb.frmUsedTimes);
        }
        if (osd) {
            MUST(osd_setup());
            if (getenv("T32_OSD_ATTACH")) {
                /* deprecated IMP_OSD_AttachToGroup (t32-last1129): FS -> ENC bound, the call puts the OSD group in
                 * between; the bind table is read back (the stream then runs through FS -> OSD -> ENC) */
                IMPCell a, b;
                int r;

                MUST(IMP_System_Bind(&src, &dst));
                r = IMP_OSD_AttachToGroup(&ocell, &dst);
                memset(&a, 0xff, sizeof a);
                memset(&b, 0xff, sizeof b);
                printf("T32A attach rc=0x%x bydest(enc) rc=0x%x -> %d/%d bydest(osd) rc=0x%x -> %d/%d\n", (unsigned)r,
                       (unsigned)IMP_System_GetBindbyDest(&dst, &a), a.deviceID, a.groupID,
                       (unsigned)IMP_System_GetBindbyDest(&ocell, &b), b.deviceID, b.groupID);
                if (r != 0)
                    return 1;
            } else {
                MUST(IMP_System_Bind(&src, &ocell));
                MUST(IMP_System_Bind(&ocell, &dst));
            }
        } else {
            MUST(IMP_System_Bind(&src, &dst));
        }
    }
    if (getenv("T32_LDC")) {            /* #978 device proof: FrameSource channel 0 through the offline LDC (T32_LDC=<lut file>, T32_LDC_UPD=<file>: UpdateChnLut after EnableChn) */
        extern int IMP_FrameSource_SetChnAttr_Expand(int, void *);
        struct { int enable, priority, size; char lut_name[128]; } la;
        int rx;
        memset(&la, 0, sizeof(la)); la.enable = 1; la.size = 16;
        snprintf(la.lut_name, sizeof(la.lut_name), "%s", getenv("T32_LDC"));
        rx = IMP_FrameSource_SetChnAttr_Expand(0, (void *)&la);
        printf("T32L expand rc 0x%x (%s)\n", (unsigned)rx, la.lut_name);
        fflush(stdout);
    }
    MUST(IMP_FrameSource_EnableChn(0));
    if (getenv("T32_LDC_GUARD")) {      /* #978 guard proof: OfflineCreateJob with each file of the comma list (1920x1080 job), codes printed, jobs destroyed */
        extern int IMP_ISP_LDC_OfflineCreateJob(void *);
        extern int IMP_ISP_LDC_OfflineDestroyJob(unsigned);
        char lst[512], *tok, *sv = NULL;
        snprintf(lst, sizeof(lst), "%s", getenv("T32_LDC_GUARD"));
        for (tok = strtok_r(lst, ",", &sv); tok; tok = strtok_r(NULL, ",", &sv)) {
            uint32_t a[37];
            int rj;
            memset(a, 0, sizeof(a)); a[0] = 4; a[1] = 1920 | 1080 << 16; a[2] = 16; a[3] = 1;
            snprintf((char *)&a[4], 128, "%s", tok);
            rj = IMP_ISP_LDC_OfflineCreateJob(a);
            printf("T32L guard %s: CreateJob 0x%x handle 0x%x\n", tok, (unsigned)rj, a[36]);
            if (!rj && a[36]) IMP_ISP_LDC_OfflineDestroyJob(a[36]);
        }
        fflush(stdout);
    }
    if (getenv("T32_LDC") && getenv("T32_LDC_UPD")) {
        extern int IMP_FrameSource_UpdateChnLut(int, char *);
        char nm[128];
        int ru;
        memset(nm, 0, sizeof(nm)); snprintf(nm, sizeof(nm), "%s", getenv("T32_LDC_UPD"));
        usleep(500000);
        ru = IMP_FrameSource_UpdateChnLut(0, nm);
        printf("T32L update rc 0x%x (%s)\n", (unsigned)ru, nm);
        fflush(stdout);
    }
    if (isposd) {
        if (mark)
            mark("isposd");
        MUST(isposd_setup());
    }
    if (enc) {
        int (*pad_set)(int, int, const void *) = (int (*)(int, int, const void *))dlsym(RTLD_DEFAULT, "IMP_Encoder_SetPadFrameAttr");
        int (*pad_frm)(int, void *, void *, void (*)(void *, void *)) =
            (int (*)(int, void *, void *, void (*)(void *, void *)))dlsym(RTLD_DEFAULT, "IMP_Encoder_PadFrame");
        unsigned pad_m = 0, pad_lo = 0, pad_hi = 0;
        int pad_fill = -1;
        if (getenv("T32_PAD") && sscanf(getenv("T32_PAD"), "%u:%u:%u:%d", &pad_m, &pad_lo, &pad_hi, &pad_fill) >= 1 &&
            pad_set && pad_frm) {
            uint32_t pa[8] = { 0, pad_m, pad_lo, pad_hi, 0, 0, 0, 0 };
            if (pad_fill < 0)
                pad_fill = 128;
            printf("T32P SetPadFrameAttr = %d\n", pad_set(0, 1, pa));
            printf("T32P SetFrameDepth = %d\n", IMP_FrameSource_SetFrameDepth(0, 2));
        } else {
            pad_frm = NULL;
        }
        MUST(IMP_Encoder_StartRecvPic(0));
        if (mark)
            mark("streams");
        for (i = 0; i < streams; i++) {
            IMPEncoderStream st;
            const char *ch = getenv("T32_ENC_CHANGES");     /* #295: "pic:F<n>/<d>,pic:G<g>,pic:I" */
            while (ch && *ch) {
                int at = -1, a = 0, b = 1, k = 0;
                char t = 0;
                if (sscanf(ch, "%d:%c%n", &at, &t, &k) == 2 && at == i) {
                    if (t == 'F' && sscanf(ch + k, "%d/%d", &a, &b) == 2) {
                        IMPEncoderFrmRate fr = { (uint32_t)a, (uint32_t)b };
                        printf("T32C %d SetChnFrmRate %d/%d = %d\n", i, a, b, IMP_Encoder_SetChnFrmRate(0, &fr));
                    } else if (t == 'G' && sscanf(ch + k, "%d", &a) == 1) {
                        IMPEncoderGOPSizeCfg g = { a };
                        printf("T32C %d SetGOPSize %d = %d\n", i, a, IMP_Encoder_SetGOPSize(0, &g));
                    } else if (t == 'M' && sscanf(ch + k, "%d", &a) == 1) {
                        /* #706: I and P picture size limit (kbit), then IDR */
                        printf("T32C %d SetChnMaxPictureSize %d = %d\n", i, a,
                               IMP_Encoder_SetChnMaxPictureSize(0, (uint32_t)a, (uint32_t)a));
                        printf("T32C %d RequestIDR = %d\n", i, IMP_Encoder_RequestIDR(0));
                    } else if (t == 'R') {
                        /* #726: one ROI region "N:R<idx>/<en>/<rel>/<qp>/<x0>/<y0>/<x1>/<y1>"
                         * (vendor 2.x layout: 16 x {index, enable, relative, QP, p0, p1}) */
                        static struct { uint32_t idx; uint8_t en, rel; int32_t qp, x0, y0, x1, y1; } roi[16];
                        int v[8] = { 0 };   /* regions accumulate over the changes */
                        int (*set)(int, void *) = (int (*)(int, void *))dlsym(RTLD_DEFAULT, "IMP_Encoder_SetChnROI");
                        if (sscanf(ch + k, "%d/%d/%d/%d/%d/%d/%d/%d", &v[0], &v[1], &v[2], &v[3], &v[4], &v[5],
                                   &v[6], &v[7]) == 8 && set && v[0] >= 0 && v[0] < 16) {
                            for (int r = 0; r < 16; r++)
                                roi[r].idx = (uint32_t)r;
                            roi[v[0]].en = (uint8_t)v[1];
                            roi[v[0]].rel = (uint8_t)v[2];
                            roi[v[0]].qp = v[3];
                            roi[v[0]].x0 = v[4];
                            roi[v[0]].y0 = v[5];
                            roi[v[0]].x1 = v[6];
                            roi[v[0]].y1 = v[7];
                            printf("T32C %d SetChnROI %d = %d\n", i, v[0], set(0, roi));
                        }
                    } else if (t == 'I') {
                        printf("T32C %d RequestIDR = %d\n", i, IMP_Encoder_RequestIDR(0));
                    } else if (t == 'X') {
                        /* #784: one stored-or-applied parameter call "N:X<name>" with a fixed test
                         * value (looked up by name: the sysroot libimp may predate it), then IDR */
                        char nm[16] = { 0 };
                        int r = -999;
                        void *fp;
                        sscanf(ch + k, "%15[a-z0-9]", nm);
#define XF(sym) ((fp = dlsym(RTLD_DEFAULT, sym)) != NULL)
                        /* #925: "agm<N>" = manual sensor analog gain N (x1024) through IMP_ISP_Tuning_SetAeExprInfo
                         * (55-word block, vendor 2.x order: word 3 AeAGainManualMode, word 7 AeAGain); "agm0" = auto
                         * again. With the AE trace on, the driver logs the sensor again code for each request. */
                        if (!strncmp(nm, "agm", 3) && XF("IMP_ISP_Tuning_SetAeExprInfo")) {
                            static uint32_t ex[64];
                            int (*sx)(int, void *) = (int (*)(int, void *))fp;
                            int (*gx)(int, void *) = (int (*)(int, void *))dlsym(RTLD_DEFAULT, "IMP_ISP_Tuning_GetAeExprInfo");
                            int n = atoi(nm + 3), r0 = -999;
                            memset(ex, 0, sizeof(ex));
                            if (gx)
                                r0 = gx(0, ex);
                            ex[3] = n ? 1 : 0;
                            if (n)
                                ex[7] = (uint32_t)n;
                            r = sx(0, ex);
                            printf("T32C %d agm %d get 0x%x set 0x%x\n", i, n, (unsigned)r0, (unsigned)r);
                            nm[0] = 0;
                        }
                        /* vendor 2.x layouts as int words (bool enable = byte 0 of word 0) */
                        static const struct { const char *nm, *sym; int kind, w[6]; } xt[] = {
                            { "crop", "IMP_Encoder_SetChnCrop", 1, { 1, 16, 8, 320, 180 } },
                            { "t264", "IMP_Encoder_SetH264TransCfg", 1, { 3 } },
                            { "t265", "IMP_Encoder_SetH265TransCfg", 1, { 3, -2 } },
                            { "t265a", "IMP_Encoder_SetH265TransCfg", 1, { 13, 0 } },
                            { "t265b", "IMP_Encoder_SetH265TransCfg", 1, { -2, 3 } },
                            { "t265c", "IMP_Encoder_SetH265TransCfg", 1, { -5, -2 } },
                            { "t265d", "IMP_Encoder_SetH265TransCfg", 1, { -3, -7 } },
                            { "grey", "IMP_Encoder_SetChnColor2Grey", 1, { 1 } },
                            { "grey0", "IMP_Encoder_SetChnColor2Grey", 1, { 0 } },
                            { "dn", "IMP_Encoder_SetChnDenoise", 1, { 1, 1, 30, 30 } },
                            { "hskip", "IMP_Encoder_SetChnHSkip", 1, { 1, 0, 0, 1, 0, 0 } },  /* N2X */
                            { "gdr", "IMP_Encoder_SetGDRCfg", 1, { 1, 30, 5 } },
                            { "rgdr", "IMP_Encoder_RequestGDR", 0, { 5 } },
                            { "sf", "IMP_Encoder_SetSuperFrameCfg", 1, { 2, 20000, 10000, 10000, 1, 2 } },
                            { "mbrc0", "IMP_Encoder_SetMbRC", 0, { 0 } },
                            { "cref0", "IMP_Encoder_SetChangeRef", 0, { 0 } },
                            { "cref1", "IMP_Encoder_SetChangeRef", 0, { 1 } },
                            { "qpg", "IMP_Encoder_SetQpgMode", 1, { 9 } },
                            { "qpg3", "IMP_Encoder_SetQpgMode", 1, { 3 } },          /* ENC_MBQP_ROWRC */
                            { "trig", "IMP_Encoder_SetChnRcTrigLevel", 2, { 2, 1 } },
                            { "pskip", "IMP_Encoder_SetPskipCfg", 1, { 1, 2, 120 } },
                            { "rpskip", "IMP_Encoder_RequestPskip", 3, { 0 } },
                            { "srd", "IMP_Encoder_SetSrdCfg", 1, { 0x201 } },              /* enable 1, level 2 */
                            { "hsbe", "IMP_Encoder_SetChnHSkipBlackEnhance", 0, { 1 } },
                            { "frmused", "IMP_Encoder_SetChnFrmUsedMode", 1, { 1, 1, 2 } },
                            { "fisheye", "IMP_Encoder_SetFisheyeEnableStatus", 0, { 1 } },
                            { "resize", "IMP_Encoder_SetChnResizeMode", 0, { 1 } },
                            { "mqen", "IMP_Encoder_SetMotionQualityEnable", 0, { 1 } },
                            { "mq", "IMP_Encoder_SetMotionQuality", 1, { 1, 2 } },
                            { "mq0", "IMP_Encoder_SetMotionQuality", 1, { 1, 0 } },
                            { "mq1", "IMP_Encoder_SetMotionQuality", 1, { 1, 1 } },
                            { "mq3", "IMP_Encoder_SetMotionQuality", 1, { 1, 3 } },
                            { "mqoff", "IMP_Encoder_SetMotionQuality", 1, { 0, 2 } },
                            /* #784 MapRoi: left half of the 16x16 blocks gets byte w[1] (DIRECT) or table
                             * index 1 -> w[1] (DEVIOUS, w[0] = 1), right half 0 */
                            { "maproi", "IMP_Encoder_SetChnMapRoi", 4, { 0, 0x2a } },
                            { "maproiq", "IMP_Encoder_SetChnMapRoi", 4, { 0, 0x29 } },
                            { "maproid", "IMP_Encoder_SetChnMapRoi", 4, { 1, 0x2a } },
                            /* #991: DEVIOUS with a NULL mapping list (vendor: MappingTransform -> 0x80040010 -> 0x80040002) */
                            { "maproin", "IMP_Encoder_SetChnMapRoi", 4, { 1, 0x2a, 1 } },
                            /* #99: QpgAI map (T32_ENC_QPGAI=1 enables it before CreateChn): left half mode 1, right half 2 of the 16x16 blocks */
                            { "qpgai", "IMP_Encoder_SetChnQpgAI", 5, { 1, 3 } },
                            /* #99 (2026-11-29): ISP AE exposure list round trip while the stream runs: Get, Set of the same
                             * value, Get again; prints mode, the first list row and the differing words (IMPISPAeExpListAttr,
                             * vendor 2.2.0 imp_isp.h: mode + 5x16 words) */
                            { "aeexp", "IMP_ISP_Tuning_GetAeExpList", 6, { 0 } },
                            /* #975 (2026-12-01): FrameSource PM on channel w[0] (single int argument), use with T32_X_NOIDR */
                            { "pm5", "IMP_FrameSource_PM_Suspend", 7, { 5 } },
                            { "pmr0", "IMP_FrameSource_PM_Resume", 7, { 0 } },
                            { "pms", "IMP_FrameSource_PM_Suspend", 7, { 0 } },
                            { "pmr", "IMP_FrameSource_PM_Resume", 7, { 0 } },
                            /* #975: LDC SetMode(offline) -> OfflineInit(1) -> OfflineCreateJobExt -> OfflineInit(0) -> SetMode(0),
                             * every code printed before the next call (the vendor may fault inside CreateJobExt) */
                            { "ldcj", "IMP_ISP_LDC_OfflineCreateJobExt", 8, { 0 } },
                            /* #976: SetH264Vui / SetH265Vui with an all-zero VUI block (every present flag 0) */
                            { "vui0", "IMP_Encoder_SetH264Vui", 9, { 0 } },
                            { "vui0h", "IMP_Encoder_SetH265Vui", 9, { 0 } },
                            /* #1105: vui1 = every flag set (SAR 4:3 as idc 255, overscan 1/1, timing 1001/60000 fixed,
                             * signal 2/full/colour 1/1/1, restriction); vui2 = every present flag 0 with values (SAR 16:11
                             * idc 255, overscan appropriate, timing 1/50, format 1, colour 6/6/6); the H.265 twins use
                             * timing 2/30, vui2h idc 14, full range + colour flag 1 with signal 0; vuig / vuigh print the
                             * getter block */
                            { "vui1", "IMP_Encoder_SetH264Vui", 9, { 1 } },
                            { "vui2", "IMP_Encoder_SetH264Vui", 9, { 2 } },
                            { "vui1h", "IMP_Encoder_SetH265Vui", 9, { 1 } },
                            { "vui2h", "IMP_Encoder_SetH265Vui", 9, { 2 } },
                            { "vuig", "IMP_Encoder_GetH264Vui", 9, { 3 } },
                            { "vuigh", "IMP_Encoder_GetH265Vui", 9, { 3 } },
                        };
                        unsigned xi;
                        for (xi = 0; xi < sizeof(xt) / sizeof(xt[0]); xi++) {
                            int w[6];
                            if (strcmp(nm, xt[xi].nm) || !XF(xt[xi].sym))
                                continue;
                            memcpy(w, xt[xi].w, sizeof(w));
                            if (xt[xi].kind == 0)
                                r = ((int (*)(int, int))fp)(0, w[0]);
                            else if (xt[xi].kind == 1)
                                r = ((int (*)(int, void *))fp)(0, w);
                            else if (xt[xi].kind == 4) {
                                static uint8_t mrmap[(4096 / 16) * (2304 / 16)], mrtab[16];
                                struct { uint8_t *map; uint32_t size; int type; int32_t res; } mc;
                                struct { uint8_t *data; uint32_t len; } ml;
                                int mw = ((getenv("T32_ENC_W") ? atoi(getenv("T32_ENC_W")) : 1920) + 15) / 16;
                                int mh = ((getenv("T32_ENC_H") ? atoi(getenv("T32_ENC_H")) : 1080) + 15) / 16;
                                for (int y = 0; y < mh; y++)
                                    for (int x = 0; x < mw; x++)
                                        mrmap[y * mw + x] = x < mw / 2 ? (uint8_t)(w[0] ? 1 : w[1]) : 0;
                                memset(mrtab, 0, sizeof(mrtab));
                                mrtab[1] = (uint8_t)w[1];
                                mc.map = mrmap; mc.size = (uint32_t)(mw * mh); mc.type = w[0]; mc.res = 0;
                                ml.data = mrtab; ml.len = 16;
                                r = ((int (*)(int, void *, void *))fp)(0, &mc, w[2] ? NULL : &ml);
                            } else if (xt[xi].kind == 5) {
                                static uint8_t qmap[(4096 / 16) * (2304 / 16)];
                                struct { uint8_t *map; uint32_t width, height; uint8_t fore, mark; int32_t reserved; } qc;
                                int qw = ((getenv("T32_ENC_W") ? atoi(getenv("T32_ENC_W")) : 1920) + 15) / 16;
                                int qh = ((getenv("T32_ENC_H") ? atoi(getenv("T32_ENC_H")) : 1080) + 15) / 16;
                                for (int y = 0; y < qh; y++)
                                    for (int x = 0; x < qw; x++)
                                        qmap[y * qw + x] = x < qw / 2 ? 1 : 2;
                                memset(&qc, 0, sizeof(qc));
                                qc.map = qmap; qc.width = (uint32_t)qw; qc.height = (uint32_t)qh; qc.fore = (uint8_t)w[0]; qc.mark = (uint8_t)w[1];
                                r = ((int (*)(int, void *))fp)(0, &qc);
                            } else if (xt[xi].kind == 6) {
                                static uint32_t ea[81], eb[81];
                                int (*gs)(int, void *) = (int (*)(int, void *))fp;
                                int (*ss)(int, void *) = (int (*)(int, void *))dlsym(RTLD_DEFAULT, "IMP_ISP_Tuning_SetAeExpList");
                                int r0, r1 = -999, r2, nd = 0, q;
                                memset(ea, 0xa5, sizeof(ea)); memset(eb, 0x5a, sizeof(eb));
                                r0 = gs(0, ea);
                                if (ss) r1 = ss(0, ea);
                                usleep(200000);
                                r2 = gs(0, eb);
                                for (q = 0; q < 81; q++) nd += ea[q] != eb[q];
                                printf("T32C %d aeexp get 0x%x set 0x%x get 0x%x mode %u/%u differ %d/81 row0 %u %u %u %u %u\n", i,
                                       (unsigned)r0, (unsigned)r1, (unsigned)r2, ea[0], eb[0], nd, ea[1], ea[2], ea[3], ea[4], ea[5]);
                                r = r0 | r1 | r2;
                            } else if (xt[xi].kind == 7) {
                                r = ((int (*)(int))fp)(w[0]);
                            } else if (xt[xi].kind == 8) {
                                static uint32_t ja[40];
                                int (*sm)(int) = (int (*)(int))dlsym(RTLD_DEFAULT, "IMP_ISP_LDC_SetMode");
                                int (*oi)(int) = (int (*)(int))dlsym(RTLD_DEFAULT, "IMP_ISP_LDC_OfflineInit");
                                int rm = sm ? sm(1) : -999, ri, rd;
                                printf("T32C %d ldcj SetMode(1) = 0x%x\n", i, (unsigned)rm); fflush(stdout);
                                ri = oi ? oi(1) : -999;
                                printf("T32C %d ldcj OfflineInit(1) = 0x%x\n", i, (unsigned)ri); fflush(stdout);
                                memset(ja, 0, sizeof(ja)); ja[0] = 1; ja[1] = 64; ja[2] = 32;
                                r = ((int (*)(void *))fp)(ja);
                                printf("T32C %d ldcj CreateJobExt = 0x%x\n", i, (unsigned)r); fflush(stdout);
                                rd = oi ? oi(0) : -999;
                                printf("T32C %d ldcj OfflineInit(0) = 0x%x SetMode(0) = 0x%x\n", i, (unsigned)rd, (unsigned)(sm ? sm(0) : -999));
                            } else if (xt[xi].kind == 9) {
                                static uint32_t vz[64];
                                uint8_t *vb = (uint8_t *)vz;
                                int h5 = strstr(xt[xi].sym, "265") != NULL;
                                memset(vz, 0, sizeof(vz));
                                if (w[0] == 1) {            /* IMPEncoderVuiAspectRatio, time info, video signal, restriction */
                                    vb[0] = 1; vb[1] = 255; vb[2] = 1; vb[3] = 1; vb[4] = 4; vb[6] = 3;
                                    vb[8] = 1;
                                    if (h5) {
                                        vz[3] = 2; vz[4] = 30;
                                        memcpy(vb + 0x18, "\x01\x02\x01\x01\x01\x01\x01\x01", 8);
                                    } else {
                                        vb[9] = 1; vz[3] = 1001; vz[4] = 60000;
                                        memcpy(vb + 0x14, "\x01\x02\x01\x01\x01\x01\x01\x01", 8);
                                    }
                                } else if (w[0] == 2) {
                                    vb[3] = 1;
                                    if (h5) {
                                        vb[1] = 14; vz[3] = 2; vz[4] = 30;
                                        memcpy(vb + 0x18, "\x00\x01\x01\x01\x06\x00\x00\x00", 8);
                                    } else {
                                        vb[1] = 255; vb[4] = 16; vb[6] = 11; vz[3] = 1; vz[4] = 50;
                                        memcpy(vb + 0x14, "\x00\x01\x00\x00\x06\x06\x06\x00", 8);
                                    }
                                }
                                r = ((int (*)(int, void *))fp)(0, vz);
                                if (w[0] == 3) {
                                    printf("T32C %d X %s block", i, nm);
                                    for (int k = 0; k < (h5 ? 32 : 28); k++)
                                        printf("%s%02x", k % 4 ? "" : " ", vb[k]);
                                    printf("\n");
                                }
                            } else if (xt[xi].kind == 2)
                                r = ((int (*)(int, uint32_t, int))fp)(0, (uint32_t)w[0], w[1]);
                            else
                                r = ((int (*)(int))fp)(0);
                        }
#undef XF
                        printf("T32C %d X %s = %d (0x%x)\n", i, nm, r, (unsigned)r);
                        if (!getenv("T32_X_NOIDR"))     /* #784: GDR / Pskip need the pictures without an IDR */
                            printf("T32C %d RequestIDR = %d\n", i, IMP_Encoder_RequestIDR(0));
                    }
                }
                ch = strchr(ch, ',');
                ch = ch ? ch + 1 : NULL;
            }
            struct timespec t0, t1;
            long ms;
            int prc;
            if (pad_frm) {
                IMPFrameInfo *pf = NULL;
                int gr = IMP_FrameSource_GetFrame(0, (void **)&pf);
                if (gr == 0 && pf && pf->virAddr) {
                    memset((void *)(uintptr_t)pf->virAddr, pad_fill, (size_t)pf->width * pf->height);
                    printf("T32P %d pad frame pa 0x%08x ts %lld PadFrame = %d\n", i, pf->phyAddr,
                           (long long)pf->timeStamp, pad_frm(0, pf, NULL, pad_release));
                } else {
                    printf("T32P %d GetFrame = %d va %d\n", i, gr, pf ? (int)pf->virAddr : -1);
                    if (gr == 0 && pf)
                        IMP_FrameSource_ReleaseFrame(0, pf);
                }
            }
            clock_gettime(CLOCK_MONOTONIC, &t0);
            prc = IMP_Encoder_PollingStream(0, poll_ms);
            clock_gettime(CLOCK_MONOTONIC, &t1);
            ms = (t1.tv_sec - t0.tv_sec) * 1000 + (t1.tv_nsec - t0.tv_nsec) / 1000000;
            if (ms > wait_max)
                wait_max = ms;
            if (getenv("T32_ENC_QUERY"))    /* row 44: channel state after the poll */
                query_print(i, "poll");
            if (prc || IMP_Encoder_GetStream(0, &st, 1)) {
                printf("T32S stream %d missed (poll rc=%d after %ld ms)\n", i, prc, ms);
                continue;
            }
            if (getenv("T32_ENC_CHANGES")) {
                IMPEncoderFrmRate fr = { 0, 0 };
                IMPEncoderGOPSizeCfg g = { 0 };
                IMP_Encoder_GetChnFrmRate(0, &fr);
                IMP_Encoder_GetGOPSize(0, &g);
                printf("T32R %d ref %d fps %u/%u gop %d\n", i, (int)st.refType, fr.frmRateNum, fr.frmRateDen, g.gopsize);
            }
            if (getenv("T32_STREAM_DUMP"))
                stream_dump(got, &st);
            if (getenv("T32_FS_FPS"))       /* #921: arrival time per stream (the coded rate) */
                printf("T32N stream %d t %ld ms\n", i, (long)(t1.tv_sec * 1000 + t1.tv_nsec / 1000000));
            got++;
            if (getenv("T32_ENC_QUERY"))
                query_print(i, "get");
            IMP_Encoder_ReleaseStream(0, &st);
            if (getenv("T32_ENC_QUERY"))
                query_print(i, "rel");
        }
        printf("T32S streams %d/%d (longest wait %ld ms, poll timeout %d ms)\n", got, streams, wait_max, poll_ms);
        if (isposd)
            isposd_teardown();
        STEP(IMP_Encoder_StopRecvPic(0));
        STEP(IMP_FrameSource_DisableChn(0));
        if (osd) {
            STEP(IMP_System_UnBind(&ocell, &dst));
            STEP(IMP_System_UnBind(&src, &ocell));
            osd_teardown();
        } else {
            STEP(IMP_System_UnBind(&src, &dst));
        }
        STEP(IMP_Encoder_UnRegisterChn(0));
        STEP(IMP_Encoder_DestroyChn(0));
        STEP(IMP_Encoder_DestroyGroup(0));
    } else {
        IMPFrameInfo *frame;
        if (bind_test) {
            int (*reg)(int, int, sink_fn, void *) =
                (int (*)(int, int, sink_fn, void *))dlsym(RTLD_DEFAULT, "OpenIMP_FrameSource_RegisterSink");
            int bound;
            if (!reg) {
                printf("T32S bind: no OpenIMP_FrameSource_RegisterSink (not OpenIMP)\n");
                goto fail;
            }
            MUST(reg(DEV_ID_ENC, 0, test_sink, NULL));
            MUST(IMP_System_Bind(&src, &dst));
            pthread_mutex_lock(&sink_lock);
            while (sink_frames < streams) {
                struct timespec t;
                clock_gettime(CLOCK_REALTIME, &t);
                t.tv_sec += 3;
                if (pthread_cond_timedwait(&sink_cond, &sink_lock, &t))
                    break;
            }
            bound = sink_frames;
            pthread_mutex_unlock(&sink_lock);
            STEP(IMP_System_UnBind(&src, &dst));
            reg(DEV_ID_ENC, 0, NULL, NULL);
            printf("T32S bound frames %d/%d\n", bound < streams ? bound : streams, streams);
            if (bound < streams)
                got = -1;
        }
        MUST(IMP_FrameSource_SetFrameDepth(0, 1));
        if (getenv("T32_FS_NOCOPY")) {  /* #784: the depth the library took (no copy = nrVBs) */
            int d = -1;
            IMP_FrameSource_GetFrameDepth(0, &d);
            printf("T32N depth %d\n", d);
        }
        if (mark)
            mark("frames");
        for (i = 0; i < streams; i++) {
            if (IMP_FrameSource_GetFrame(0, (void **)&frame))
                continue;
            if (getenv("T32_FS_NOCOPY"))        /* #784: per frame: copy slot or capture buffer */
            {   /* #921: the monotonic arrival time per frame (frame interval = the delivered rate) */
                struct timespec ta;
                clock_gettime(CLOCK_MONOTONIC, &ta);
                printf("T32N %d idx %d pool %d %ux%u size %u pa 0x%08x t %lld ms\n", i, frame->index, frame->pool_idx,
                       frame->width, frame->height, frame->size, frame->phyAddr,
                       (long long)ta.tv_sec * 1000 + ta.tv_nsec / 1000000);
            }
            if (got == 0 && getenv("T32_FS_NOCOPY"))
                printf("T32F raw frame=%p virAddr=0x%x phy=0x%08x size=%u w=%u h=%u\n", (void *)frame,
                       (unsigned)frame->virAddr, frame->phyAddr, frame->size, frame->width, frame->height);
            fflush(stdout);
            if (!frame->virAddr) {      /* #803 guard: IVDC direct mode (the ko default) hands out pa 0 / va 0 frames */
                printf("T32F frame without virAddr (direct_mode=1? run with direct_mode=0 for GetFrame tests)\n");
                IMP_FrameSource_ReleaseFrame(0, frame);
                continue;
            }
            if (got == 0) {
                frame_report("frame", frame);
                printf("T32F snap pa=0x%08x size=%u w=%u h=%u\n", frame->phyAddr,
                       ((frame->width + 15) & ~15u) * ((frame->height + 15) & ~15u) * 3 / 2,
                       frame->width, frame->height);
            }
            if (got >= 0)
                got++;
            IMP_FrameSource_ReleaseFrame(0, frame);
        }
        printf("T32S frames %d/%d\n", got, streams);
        STEP(IMP_FrameSource_SetFrameDepth(0, 0));
        STEP(IMP_FrameSource_DisableChn(0));
    }
    STEP(IMP_FrameSource_DestroyChn(0));
    if (enc && qp_cur < qp_last) {      /* T32_ENC_QPS: the next QP's channel cycle */
        if (got != streams)
            goto fail;
        printf("T32Q %d done\n", qp_cur);
        qp_cur++;
        got = 0;
        goto again;
    }
teardown:
    if (algo_mode) {
        int (*sfps)(int, uint32_t *) = (int (*)(int, uint32_t *))dlsym(RTLD_DEFAULT, "IMP_ISP_Tuning_SetSensorFPS");
        uint32_t f[2] = { 25, 1 };

        algo_print("run");
        if (sfps)
            printf("T32A SetSensorFPS 25/1 rc %d\n", sfps(0, f));
        algo_print("fps");
    }
    STEP(IMP_ISP_DisableTuning());
    STEP(IMP_System_Exit());
    STEP(IMP_ISP_DisableSensor(IMPVI_MAIN));
    if (algo_mode)
        algo_print("disabled");
    STEP(IMP_ISP_DelSensor(IMPVI_MAIN, &si));
    STEP(IMP_ISP_Close());
    stream_copy_out();
    printf("T32S end ok=%d\n", got == streams);
    return got == streams ? 0 : 2;
fail:
    printf("T32S end failed\n");
    return 1;
}
