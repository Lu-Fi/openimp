/*
 * FrameSource crop / front crop on a T32 / T33 (#2449): one ISP session, channel 0 with the whole sensor picture,
 * channel 1 once per case below, then a cropped channel 0 with the H.264 encoder.
 *
 *   t32_crop_sample <codec, unused> <frames> [sensor addr width height]     (default cv8001 0x35 3840 2160, the QEMU sensor)
 *
 * The first two arguments are those of t32_trace_sample, so tools/t32/qemu-ioctl-trace.sh runs it with
 * SAMPLE_SRC=tools/t32/t32_crop_sample.c.  Environment:
 *   CROP_VENDOR=1       leave out the cases OpenIMP refuses or treats as no crop (the vendor library passes them on)
 *   CROP_DUMP=<file>    records "T32F <case> <chn> <w> <h> <bytes>\n" + NV12 (chn 1, then channel 0 next to it), and
 *                       "T32E <case> <bytes>\n" + H.264
 *   CROP_REGS=1         print the MSCA geometry words of the channel (/dev/mem)
 */
#include <fcntl.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <unistd.h>

#include <imp/imp_common.h>
#include <imp/imp_encoder.h>
#include <imp/imp_framesource.h>
#include <imp/imp_isp.h>
#include <imp/imp_system.h>

static FILE *dump;
static int frames = 30, bad;

#define STEP(x) step(#x, (x))
static int step(const char *what, int rc)
{
    if (rc) {
        printf("T32S FAIL %s = 0x%x\n", what, (unsigned)rc);
        bad++;
    }
    return rc;
}

static void regs(const char *name, int chn)
{
    static const int off[] = { 0x04, 0x08, 0x0c, 0x10, 0x14, 0x40, 0x60, 0x78 };
    int fd = getenv("CROP_REGS") ? open("/dev/mem", O_RDONLY | O_SYNC) : -1;
    volatile uint32_t *p;
    unsigned int i;

    if (fd < 0)
        return;
    p = mmap(NULL, 4096, PROT_READ, MAP_SHARED, fd, 0x133f0000);
    if (p != MAP_FAILED) {
        printf("T32R %s chn%d", name, chn);
        for (i = 0; i < sizeof(off) / sizeof(off[0]); i++)
            printf(" %02x=%08x", off[i], p[(0x100 + chn * 0x100 + off[i]) / 4]);
        printf("\n");
        munmap((void *)p, 4096);
    }
    close(fd);
}

/* n frames of the channel; the last one goes to the dump file.  Prints the rate from the frame time stamps. */
static void take(const char *name, int chn, int n)
{
    IMPFrameInfo *f = NULL;
    int64_t t0 = 0, t1 = 0;
    int i, got = 0, w = 0, h = 0;

    for (i = 0; i < n; i++) {
        if (IMP_FrameSource_GetFrame(chn, &f) || !f)
            continue;
        if (!got++)
            t0 = f->timeStamp;
        t1 = f->timeStamp;
        w = (int)f->width;
        h = (int)f->height;
        if (i == n - 1 && dump) {
            /* widths here are a multiple of 16; the T32 copy is packed (#855), T33 keeps ALIGN16(height) luma lines */
#if defined(PLATFORM_T33)
            size_t y = (size_t)w * (size_t)h, uv = (size_t)w * (((size_t)h + 15) & ~(size_t)15);
#else
            size_t y = (size_t)w * (size_t)h, uv = y;
#endif

            fprintf(dump, "T32F %s %d %d %d %u\n", name, chn, w, h, (unsigned)(y * 3 / 2));
            fwrite((void *)(uintptr_t)f->virAddr, 1, y, dump);
            fwrite((void *)(uintptr_t)(f->virAddr + uv), 1, y / 2, dump);
            fflush(dump);
        }
        IMP_FrameSource_ReleaseFrame(chn, f);
    }
    printf("T32S %s chn%d %dx%d frames %d/%d fps %.2f\n", name, chn, w, h, got, n,
           t1 > t0 ? (got - 1) * 1e6 / (double)(t1 - t0) : 0.0);
    if (got != n)
        bad++;
}

static void encode(const char *name, int chn, const IMPFSChnAttr *a, int n)
{
    IMPCell src = { DEV_ID_FS, chn, 0 }, dst = { DEV_ID_ENC, chn, 0 };
    IMPEncoderChnAttr ea;
    uint8_t *buf = malloc(4u << 20);
    size_t len = 0;
    int i, got = 0;
    uint32_t k;

    memset(&ea, 0, sizeof(ea));
    STEP(IMP_Encoder_CreateGroup(chn));
    STEP(IMP_Encoder_SetDefaultParam(&ea, IMP_ENC_PROFILE_AVC_MAIN, IMP_ENC_RC_MODE_FIXQP, a->picWidth, a->picHeight,
                                     (uint32_t)a->outFrmRateNum, 1, 30, 1, 35, 1000));
    STEP(IMP_Encoder_CreateChn(chn, &ea));
    STEP(IMP_Encoder_RegisterChn(chn, chn));
    STEP(IMP_System_Bind(&src, &dst));
    if (STEP(IMP_FrameSource_EnableChn(chn)) == 0) {
        regs(name, chn);
        STEP(IMP_Encoder_StartRecvPic(chn));
        for (i = 0; i < n && buf; i++) {
            IMPEncoderStream st;

            if (IMP_Encoder_PollingStream(chn, 3000) || IMP_Encoder_GetStream(chn, &st, 1))
                break;
            for (k = 0; k < st.packCount; k++) {
                const IMPEncoderPack *p = &st.pack[k];

                if (len + p->length > (4u << 20))
                    break;
                memcpy(buf + len, (const void *)(uintptr_t)p->virAddr, p->length);
                len += p->length;
            }
            IMP_Encoder_ReleaseStream(chn, &st);
            got++;
        }
        STEP(IMP_Encoder_StopRecvPic(chn));
        STEP(IMP_FrameSource_DisableChn(chn));
    }
    STEP(IMP_System_UnBind(&src, &dst));
    STEP(IMP_Encoder_UnRegisterChn(chn));
    STEP(IMP_Encoder_DestroyChn(chn));
    STEP(IMP_Encoder_DestroyGroup(chn));
    printf("T32S %s chn%d %dx%d h264 pictures %d/%d bytes %u\n", name, chn, a->picWidth, a->picHeight, got, n,
           (unsigned)len);
    if (got != n)
        bad++;
    if (dump && len) {
        fprintf(dump, "T32E %s %u\n", name, (unsigned)len);
        fwrite(buf, 1, len, dump);
        fflush(dump);
    }
    free(buf);
}

int main(int argc, char **argv)
{
    int W = argc > 5 ? atoi(argv[5]) : 3840, H = argc > 6 ? atoi(argv[6]) : 2160, vendor = getenv("CROP_VENDOR") != NULL;
    struct tcase {
        const char *name;
        int pw, ph;
        IMPFSChnCrop crop;
        IMPFSChnScaler scl;
        IMPFSChnCrop fcrop;
        int refused;            /* 1: OpenIMP refuses it, 2: OpenIMP only */
    } t[] = {
        { "none", 640, 360, { 0 }, { 1, 640, 360 }, { 0 }, 0 },
        { "crop", 640, 352, { 1, W / 4, H / 4, 640, 352 }, { 0 }, { 0 }, 0 },
        { "scale-crop", 640, 352, { 1, 160, 90, 640, 352 }, { 1, W / 2, H / 2 }, { 0 }, 0 },
        { "fcrop", W / 2, H / 2, { 0 }, { 0 }, { 1, W / 4, H / 4, W / 2, H / 2 }, 0 },
        { "fcrop-scale", 640, 360, { 0 }, { 1, 640, 360 }, { 1, W / 4, H / 4, W / 2, H / 2 }, 0 },
        { "all", 640, 352, { 1, 80, 48, 640, 352 }, { 1, 800, 450 }, { 1, W / 4, H / 4, W / 2, H / 2 }, 0 },
        { "sensor-crop", 640, 360, { 1, 0, 0, W, H }, { 1, 640, 360 }, { 0 }, 2 },
        { "wrong", 640, 360, { 1, W / 4, H / 4, W / 2, H / 2 }, { 1, 640, 360 }, { 0 }, 1 },
        { "none-again", 640, 360, { 0 }, { 1, 640, 360 }, { 0 }, 0 },
    };
    IMPSensorInfo si;
    IMPFSChnAttr fs, a, g;
    unsigned int i;
    int rc;

    setvbuf(stdout, NULL, _IOLBF, 0);
    if (argc > 2)
        frames = atoi(argv[2]);
    if (getenv("CROP_DUMP"))
        dump = fopen(getenv("CROP_DUMP"), "wb");
    memset(&si, 0, sizeof(si));
    snprintf(si.name, sizeof(si.name), "%s", argc > 3 ? argv[3] : "cv8001");
    si.cbus_type = TX_SENSOR_CONTROL_INTERFACE_I2C;
    snprintf(si.i2c.type, sizeof(si.i2c.type), "%s", argc > 3 ? argv[3] : "cv8001");
    si.i2c.addr = argc > 4 ? (int)strtol(argv[4], NULL, 0) : 0x35;
    si.rst_gpio = si.pwdn_gpio = si.power_gpio = -1;
    si.switch_gpio = -1;
    if (STEP(IMP_ISP_Open()) || STEP(IMP_ISP_AddSensor(IMPVI_MAIN, &si)) || STEP(IMP_ISP_EnableSensor(IMPVI_MAIN, &si)) ||
        STEP(IMP_System_Init()))
        return 1;
    memset(&fs, 0, sizeof(fs));
    fs.pixFmt = PIX_FMT_NV12;
    fs.outFrmRateNum = 15;
    fs.outFrmRateDen = 1;
    fs.nrVBs = 2;
    fs.type = FS_PHY_CHANNEL;
    /* channel 0: the unscaled main channel as streamers set it, with a crop of the whole sensor */
    fs.picWidth = W;
    fs.picHeight = H;
    fs.crop = (IMPFSChnCrop){ 1, 0, 0, W, H };
    if (STEP(IMP_FrameSource_CreateChn(0, &fs)) || STEP(IMP_FrameSource_EnableChn(0)) ||
        STEP(IMP_FrameSource_SetFrameDepth(0, 1)))
        return 1;
    take("full", 0, frames);
    regs("full", 0);
    for (i = 0; i < sizeof(t) / sizeof(t[0]); i++) {
        if (vendor && t[i].refused)
            continue;
        a = fs;
        a.picWidth = t[i].pw;
        a.picHeight = t[i].ph;
        a.crop = t[i].crop;
        a.scaler = t[i].scl;
        a.fcrop = t[i].fcrop;
        rc = IMP_FrameSource_CreateChn(1, &a);
        if (t[i].refused == 1) {
            printf("T32S %s refused rc 0x%x\n", t[i].name, (unsigned)rc);
            if (rc == 0) {
                bad++;
                IMP_FrameSource_DestroyChn(1);
            }
            continue;
        }
        if (STEP(rc))
            continue;
        rc = IMP_FrameSource_GetChnAttr(1, &g);
        printf("T32S %s get rc %d crop %d %d,%d %dx%d fcrop %d %d,%d %dx%d same %d\n", t[i].name, rc, g.crop.enable,
               g.crop.left, g.crop.top, g.crop.width, g.crop.height, g.fcrop.enable, g.fcrop.left, g.fcrop.top,
               g.fcrop.width, g.fcrop.height, !memcmp(&a, &g, sizeof(a)));
        if (STEP(IMP_FrameSource_EnableChn(1)) == 0) {
            STEP(IMP_FrameSource_SetFrameDepth(1, 1));
            take(t[i].name, 1, frames);
            regs(t[i].name, 1);
            if (dump)
                take(t[i].name, 0, 2);
            STEP(IMP_FrameSource_SetFrameDepth(1, 0));
            STEP(IMP_FrameSource_DisableChn(1));
        }
        STEP(IMP_FrameSource_DestroyChn(1));
    }
    STEP(IMP_FrameSource_SetFrameDepth(0, 0));
    STEP(IMP_FrameSource_DisableChn(0));
    if (!getenv("CROP_NO_ENC")) {
        /* channel 0, 3/4 of the picture, encoded; then whole again */
        a = fs;
        a.picWidth = W * 3 / 4;
        a.picHeight = H * 3 / 4;
        a.crop = (IMPFSChnCrop){ 1, W / 8, H / 8, W * 3 / 4, H * 3 / 4 };
        STEP(IMP_FrameSource_SetChnAttr(0, &a));
        encode("main-crop", 0, &a, frames);
        STEP(IMP_FrameSource_SetChnAttr(0, &fs));
        encode("main-full", 0, &fs, frames);
    }
    STEP(IMP_FrameSource_DestroyChn(0));
    STEP(IMP_System_Exit());
    STEP(IMP_ISP_DisableSensor(IMPVI_MAIN));
    STEP(IMP_ISP_DelSensor(IMPVI_MAIN, &si));
    STEP(IMP_ISP_Close());
    if (dump)
        fclose(dump);
    printf("T32S streams end %s (%d faults)\n", bad ? "FAIL" : "ok", bad);
    return bad != 0;
}
