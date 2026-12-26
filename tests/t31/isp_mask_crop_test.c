/*
 * isp_mask_crop_test - where the T31 privacy masks end up in the picture
 * (#2488).  The fake driver does what tx-isp-t31 and the hardware do with the
 * values of IMP_ISP_Tuning_SetMask: mirror them in the frame of the channel's
 * last format (tisp_mscaler_mask_change), then mask the scaler output, crop,
 * mirror.  The result has to be the mask as set, cut to the picture, for every
 * crop / scaler / mirror, whatever comes first, and through a mirror change, a
 * zoom, a sensor restart and a channel restart.  No frame with a mask at the
 * wrong place may reach a reader.
 */
#include <stdarg.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <unistd.h>

#include "isp/isp_tseries_dev.h"
#include "isp/openimp_isp_mask_size.h"
#if __has_include("isp/openimp_isp_mask_t31.h")
#include "isp/openimp_isp_mask_t31.h"
#define HAVE_WINDOW 1
#endif

ISPDevice *gISP;
int IMP_ISP_Tuning_SetMask(void *attr);
int IMP_ISP_Tuning_GetMask(void *attr);
int IMP_ISP_Tuning_SetISPHflip(int mode);
int IMP_ISP_Tuning_SetISPVflip(int mode);
int IMP_ISP_Tuning_SetHVFLIP(int hv);
int IMP_ISP_Tuning_SetAutoZoom(void *zoom);
int IMP_ISP_EnableSensor(void);
void OpenIMP_ISP_MaskChannelOn(int chn);
int OpenIMP_ISP_MaskDropFrame(int chn) __attribute__((weak));

#define FAKE_FD 977
#define ATTR 0xac
#define BLK(c, b) (((c) * 4 + (b)) * 14)

/* a channel attribute as SET_FMT returns it */
struct fmt {
    const char *name;
    int pic[2], scl_on, scl[2], crop_on, org[2], crop[2];
};
static const struct fmt fmts[] = {
    { "scaler", { 640, 360 }, 1, { 640, 360 }, 0, { 0, 0 }, { 0, 0 } },
    { "crop + scaler", { 640, 352 }, 1, { 1280, 720 }, 1, { 160, 90 }, { 640, 352 } },
    { "crop + scaler, last corner", { 640, 352 }, 1, { 1280, 720 }, 1, { 640, 368 }, { 640, 352 } },
    { "crop + scaler at 0,0", { 640, 352 }, 1, { 1280, 720 }, 1, { 0, 0 }, { 640, 352 } },
    { "crop, no scaler", { 640, 352 }, 0, { 0, 0 }, 1, { 1000, 700 }, { 640, 352 } },
    { "sensor size", { 2560, 1440 }, 0, { 0, 0 }, 0, { 0, 0 }, { 0, 0 } },
    { "sensor size, crop off but filled in", { 2560, 1440 }, 0, { 0, 0 }, 0, { 8, 8 }, { 640, 352 } },
    { "scaler, crop off but filled in", { 640, 360 }, 1, { 640, 360 }, 0, { 8, 8 }, { 320, 176 } },
};
#define NFMT (int)(sizeof(fmts) / sizeof(fmts[0]))

static const struct fmt *cur[3];        /* what the library knows (running channel) */
static struct { int s, c, w[8]; int org[2], len[2]; } drv[3];      /* what the driver has */
static uint8_t copy[ATTR];              /* as sent */
static int flip, sensor_v, no_param, failures, checks;
#ifdef HAVE_WINDOW
static struct fs_isp_window win[3];
#endif

#define FAIL(...) do { if (failures++ < 15) { fprintf(stderr, "FAIL " __VA_ARGS__); fputc('\n', stderr); } } while (0)

int openimp_log_level = 7;
void imp_log_emit(int prio, const char *tag, const char *fmt, ...) { (void)prio; (void)tag; (void)fmt; }
int IMP_Log_Get_Option(void) { return 0; }
void imp_log_fun(int level, int option, int type, ...) { (void)level; (void)option; (void)type; }

int OpenIMP_FS_IspOutputSize(int chn, uint32_t *w, uint32_t *h);
int OpenIMP_FS_IspOutputSize(int chn, uint32_t *w, uint32_t *h)
{
    if (chn < 0 || chn > 2 || !cur[chn])
        return -1;
    *w = (uint32_t)cur[chn]->pic[0];
    *h = (uint32_t)cur[chn]->pic[1];
    return 0;
}

#ifdef HAVE_WINDOW
void OpenIMP_FS_IspWindow(int chn, struct fs_isp_window *w) { *w = win[chn]; }
void OpenIMP_FS_IspWindowZoom(int chn, int on, int left, int top) { fs_isp_window_zoom(&win[chn], on, left, top); }
#endif

/* tisp_mscaler_mask_change on the driver's copy: position i of a block */
static uint16_t turned(int c, const uint8_t *blk, int i)
{
    uint16_t v[4], pos, len, frame;
    int sel = drv[c].s << 1 | drv[c].c;

    memcpy(v, blk + 2, sizeof(v));
    pos = v[i ? 0 : 1];
    len = v[i ? 3 : 2];
    frame = (uint16_t)(sel == 2 ? drv[c].w[1 + i] : drv[c].w[6 + i]);
    /* a vertical flip of the sensor never reaches the MSCA */
    return (flip & (i ? 2 : 1)) && !(i && sensor_v) ? (uint16_t)(frame - len - pos) : pos;
}

/* window of block b in the final picture of channel c; 0 = off or not visible */
static int seen(int c, int b, int r[4])
{
    const uint8_t *blk = copy + BLK(c, b);
    uint16_t v[4];
    int i;

    if (!blk[0])
        return 0;
    memcpy(v, blk + 2, sizeof(v));
    for (i = 0; i < 2; i++) {
        int a = turned(c, blk, i) - drv[c].org[i], e = a + v[i ? 3 : 2], n = drv[c].len[i];

        if ((flip & (i ? 2 : 1)) && !(i && sensor_v)) {
            int t = n - e;

            e = n - a;
            a = t;
        }
        a = a < 0 ? 0 : a;
        e = e > n ? n : e;
        if (e <= a)
            return 0;
        r[i] = a;
        r[2 + i] = e - a;
    }
    return 1;
}

static void check(const char *what, int c, int b, int left, int top, int w, int h)
{
    int r[4] = { 0 }, on = seen(c, b, r);
    int x0 = left < 0 ? 0 : left, y0 = top < 0 ? 0 : top, x1 = left + w, y1 = top + h;

    checks++;
    x1 = x1 > drv[c].len[0] ? drv[c].len[0] : x1;
    y1 = y1 > drv[c].len[1] ? drv[c].len[1] : y1;
    if (x1 <= x0 || y1 <= y0) {
        if (on)
            FAIL("%s ch %d: outside, but %dx%d at %d,%d is masked", what, c, r[2], r[3], r[0], r[1]);
        return;
    }
    if (!on)
        FAIL("%s ch %d flip %d%s: %dx%d at %d,%d not visible", what, c, flip, sensor_v ? "s" : "", x1 - x0, y1 - y0, x0,
             y0);
    else if (r[0] != x0 || r[1] != y0 || r[2] != x1 - x0 || r[3] != y1 - y0)
        FAIL("%s ch %d flip %d%s: %dx%d at %d,%d is at %d,%d %dx%d", what, c, flip, sensor_v ? "s" : "", x1 - x0, y1 - y0,
             x0, y0, r[0], r[1], r[2], r[3]);
}

int __real_ioctl(int fd, unsigned long req, void *arg);
int __wrap_ioctl(int fd, unsigned long req, void *arg)
{
    uint32_t w[4];
    void *p;

    if (fd != FAKE_FD)
        return __real_ioctl(fd, req, arg);
    if (!arg)
        return 0;
    if ((uint32_t)req == 0x40045626u)
        *(int32_t *)arg = 0;
    memcpy(w, arg, 8);
    if (w[0] == 0x980914 || w[0] == 0x980915) {        /* flip controls: get asks with -1 */
        int bit = w[0] == 0x980914 ? 1 : 2;

        if ((int32_t)w[1] == -1)
            ((int32_t *)arg)[1] = (flip & bit) != 0;
        else
            flip = (flip & ~bit) | (w[1] ? bit : 0);
        return 0;
    }
    if ((uint32_t)req != 0xc00c56c6u)
        return 0;
    memcpy(&p, (const uint8_t *)arg + 8, sizeof(p));
    if (w[1] == 0x80000e5) {
        if (w[0])
            memcpy(p, copy, ATTR);
        else
            memcpy(copy, p, ATTR);
    }
    if (w[1] == 0x80000e8) {
        const int32_t *z = p;
        int c = z[0];

        drv[c].s = z[1];
        drv[c].c = z[4];
        drv[c].org[0] = z[4] ? z[5] : 0;
        drv[c].org[1] = z[4] ? z[6] : 0;
        drv[c].w[1] = z[2];
        drv[c].w[2] = z[3];
        drv[c].w[6] = drv[c].len[0];        /* finished attribute */
        drv[c].w[7] = drv[c].len[1];
    }
    return 0;
}

int __real_open(const char *path, int flags, ...);
int __wrap_open(const char *path, int flags, ...)
{
    if (path && strstr(path, "msca_flip_state")) {
        int p[2], isp = (flip & 1) | (sensor_v ? 0 : flip & 2), n;
        char b[16];

        if (no_param || pipe(p))
            return -1;
        n = snprintf(b, sizeof(b), "%d\n", isp << 2 | (sensor_v ? flip & 3 : 0));
        n = (int)write(p[1], b, (size_t)n);
        close(p[1]);
        return p[0];
    }
    if (path && !strncmp(path, "/dev/", 5))
        return FAKE_FD;
    return __real_open(path, flags);
}

/* IMP_FrameSource_EnableChn: SET_FMT, then the masks */
static void channel_on(int c, const struct fmt *f)
{
    int i;

    cur[c] = f;
    drv[c].s = f->scl_on;
    drv[c].c = f->crop_on;
    for (i = 0; i < 2; i++) {
        drv[c].w[1 + i] = f->scl[i];
        drv[c].w[6 + i] = f->crop[i];
        drv[c].org[i] = f->crop_on ? f->org[i] : 0;
        drv[c].len[i] = f->pic[i];
    }
#ifdef HAVE_WINDOW
    fs_isp_window_set(&win[c], f->pic, f->scl_on, f->scl, f->crop_on, f->org, f->crop);
#endif
    OpenIMP_ISP_MaskChannelOn(c);
}

static void channel_off(int c)
{
#ifdef HAVE_WINDOW
    memset(&win[c], 0, sizeof(win[c]));
#endif
    (void)c;
}

static uint8_t attr[ATTR];
static int box[3][4][4];        /* left, top, width, height */

static void put(int c, int b, int left, int top, int w, int h)
{
    uint16_t v[4] = { (uint16_t)top, (uint16_t)left, (uint16_t)w, (uint16_t)h };
    int32_t yuv = 1;
    int q[4] = { left, top, w, h };

    attr[BLK(c, b)] = 1;
    memcpy(attr + BLK(c, b) + 2, v, sizeof(v));
    memcpy(attr + ATTR - 4, &yuv, 4);
    memcpy(box[c][b], q, sizeof(q));
}

/* middle, first corner, over the last corner, half outside on the left */
static void put_all(int c, const struct fmt *f)
{
    put(c, 0, f->pic[0] / 4, f->pic[1] / 3, 64, 48);
    put(c, 1, 0, 0, 64, 48);
    put(c, 2, f->pic[0] - 40, f->pic[1] - 40, 100, 100);
    put(c, 3, -32, f->pic[1] / 2, 64, 48);
}

static void check_all(const char *step, int c, const struct fmt *f)
{
    char t[96];
    int b;

    snprintf(t, sizeof(t), "%s, %s", f->name, step);
    for (b = 0; b < 4; b++)
        check(t, c, b, box[c][b][0], box[c][b][1], box[c][b][2], box[c][b][3]);
}

int main(void)
{
    static uint8_t dev[4096] __attribute__((aligned(16))), tun[4096];
    ISPDevice *d = (ISPDevice *)(void *)dev;
    int i, j, k, n, c = 1;
    uint8_t got[ATTR];

    d->tuning = (void *)tun;
    d->tuning_state = 2;
    d->tuning_fd = FAKE_FD;
    d->fd = FAKE_FD;
    gISP = d;

    for (no_param = 0; no_param < 2; no_param++)
        for (sensor_v = 0; sensor_v < 2 - no_param; sensor_v++)
            for (i = 0; i < NFMT; i++)
                for (flip = k = 0; k < 4; flip = ++k) {
                    const struct fmt *f = &fmts[i], *m = &fmts[(i + 3) % NFMT];

                    memset(attr, 0, sizeof(attr));
                    put_all(c, f);
                    IMP_ISP_Tuning_SetMask(attr);
                    channel_on(c, f);
                    check_all("set before the start", c, f);
                    memset(copy, 0, sizeof(copy));
                    IMP_ISP_Tuning_SetMask(attr);
                    check_all("set while it runs", c, f);
                    /* the application reads back what it set, cut to the picture */
                    IMP_ISP_Tuning_GetMask(got);
                    if (memcmp(got + BLK(c, 0), attr + BLK(c, 0), 28))
                        FAIL("%s: GetMask returns other positions", f->name);
                    /* main and sub stream with different crops */
                    put_all(0, m);
                    IMP_ISP_Tuning_SetMask(attr);
                    channel_on(0, m);
                    check_all("second channel", 0, m);
                    check_all("next to a second channel", c, f);
                    memset(copy, 0, sizeof(copy));
                    IMP_ISP_EnableSensor();
                    check_all("sensor restart", c, f);
                    for (j = 0; j < 4; j++) {
                        IMP_ISP_Tuning_SetHVFLIP(j);
                        check_all("mirror changed", c, f);
                        check_all("mirror changed", 0, m);
                    }
                    IMP_ISP_Tuning_SetISPHflip(0);
                    check_all("Hflip off", c, f);
                    IMP_ISP_Tuning_SetISPVflip(0);
                    check_all("Vflip off", c, f);
                    channel_off(c);
                    channel_off(0);
                    channel_on(c, f);
                    check_all("channel restart", c, f);
                    channel_off(c);
                }
    no_param = sensor_v = flip = 0;

    /* zoom: the crop moves, the masks stay */
    for (flip = 0; flip < 4; flip++) {
        int32_t z[9] = { 1, 1, 1280, 720, 1, 320, 200, 640, 352 };

        memset(attr, 0, sizeof(attr));
        put_all(c, &fmts[1]);
        channel_on(c, &fmts[1]);
        IMP_ISP_Tuning_SetMask(attr);
        IMP_ISP_Tuning_SetAutoZoom(z);
        check_all("zoom", c, &fmts[1]);
        channel_off(c);
    }
    flip = 0;

    /* frames around a mirror change: none with a turned mask gets out */
    if (!OpenIMP_ISP_MaskDropFrame) {
        FAIL("frames with a mask at the wrong place are handed out");
    } else {
        for (i = 0; i < 2; i++) {
            const struct fmt *f = &fmts[i];     /* 0: driver turns it right, 1: it does not */

            while (OpenIMP_ISP_MaskDropFrame(c) || OpenIMP_ISP_MaskDropFrame(0))
                ;
            memset(attr, 0, sizeof(attr));
            put_all(c, f);
            IMP_ISP_Tuning_SetMask(attr);
            channel_on(c, f);
            IMP_ISP_Tuning_SetISPHflip(!flip);
            for (n = 0; n < 10 && OpenIMP_ISP_MaskDropFrame(c); n++)
                ;
            if (i ? n < 2 || n > 4 : n)
                FAIL("%s: %d frames kept back at a mirror change", f->name, n);
            channel_off(c);
        }
        if (OpenIMP_ISP_MaskDropFrame(0) || OpenIMP_ISP_MaskDropFrame(-1) || OpenIMP_ISP_MaskDropFrame(3))
            FAIL("frame of a channel without masks kept back");
    }
    if (failures) {
        fprintf(stderr, "t31 isp mask crop: %d of %d checks failed\n", failures, checks);
        return 1;
    }
    printf("t31 isp mask crop: %d positions\n", checks);
    return 0;
}
