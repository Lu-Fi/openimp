/*
 * isp_mask_clip_test - the values IMP_ISP_Tuning_SetMask / SetMaskBlock hand
 * to the driver (#2453).  One source for T31 (SetMask), T23 (both), T40
 * (SetMask), T32 / T33 and T41 (SetMaskBlock).
 *
 * Every combination of corners in, on and past the edges of every channel: the
 * window sent is the part inside the picture, a block with nothing inside is
 * sent disabled, a block inside goes out as the caller's own bytes.  Then: mask
 * set before the channel exists, size changed before the channel is enabled,
 * a refused ioctl, and a new ISP session.  Channels with crop and scaler
 * (#2474).  Sensor restart (#2456): the masks
 * go out again (T31 through IMP_ISP_EnableSensor itself), also when the driver
 * refuses them at first; a removed mask stays away; T23 keeps the first two
 * frames of a channel with masks back.
 */
#include <errno.h>
#include <stdarg.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#if defined(PLATFORM_T31) || defined(PLATFORM_T23)
#include "isp/isp_tseries_dev.h"
ISPDevice *gISP;
#else
#include <imp/imp_common.h>
#include <imp/imp_isp.h>
#endif
#if defined(PLATFORM_T32)
int32_t IMP_ISP_EnableTuning(void);
#endif

/* new functions of #2453; weak so that the test builds (and fails) without */
void OpenIMP_ISP_MaskChannelOn(int chn) __attribute__((weak));
void OpenIMP_ISP_MaskReset(void) __attribute__((weak));
int OpenIMP_FS_IspOutputSize(int chn, uint32_t *w, uint32_t *h);
/* new functions of #2456 */
void OpenIMP_ISP_MaskSensorOn(int num, int restart) __attribute__((weak));
int OpenIMP_ISP_MaskDropFrame(int chn) __attribute__((weak));
#if defined(PLATFORM_T31)
int IMP_ISP_EnableSensor(void);
#endif

#include "isp/openimp_isp_mask_size.h"

#define FAKE_FD 977
#if defined(PLATFORM_T31)
#define WHOLE 1
#define ATTR_SIZE 0xac
#define STEP 14
#define WIN 2
#define EN 0
int IMP_ISP_Tuning_SetMask(void *attr);
#define SEND(p) IMP_ISP_Tuning_SetMask(p)
#elif defined(PLATFORM_T23) && defined(TEST_WHOLE)
#define WHOLE 1
#define ATTR_SIZE (12 * 14 + 4)
#define STEP 14
#define WIN 2
#define EN 0
int IMP_ISP_Tuning_SetMask(void *attr);
#define SEND(p) IMP_ISP_Tuning_SetMask(p)
#elif defined(PLATFORM_T40)
#define WHOLE 1
#define ATTR_SIZE 288
#define STEP 24
#define WIN 2
#define EN 0
#define SEND(p) IMP_ISP_Tuning_SetMask(IMPVI_MAIN, (void *)(p))
#else
#define WHOLE 0
#define WIN 4
#define EN 2
#if defined(PLATFORM_T23)
#define ATTR_SIZE 20
int IMP_ISP_Tuning_SetMaskBlock(void *attr);
#define SEND(p) IMP_ISP_Tuning_SetMaskBlock(p)
#else
#define ATTR_SIZE 24
#define SEND(p) IMP_ISP_Tuning_SetMaskBlock(IMPVI_MAIN, (void *)(p))
#endif
#endif

static uint32_t size[3][2] = { { 1920, 1080 }, { 640, 360 }, { 320, 180 } };
static int known = 1, calls, refuse, failures, warnings;
/* what the driver has: enable, top, left, width, height per channel, block */
static int have[3][4][5];
static uint8_t attr[ATTR_SIZE] __attribute__((aligned(4))), given[ATTR_SIZE];
static const void *payload;

#define FAIL(...) do { if (failures++ < 12) { fprintf(stderr, "FAIL " __VA_ARGS__); fputc('\n', stderr); } } while (0)

int openimp_log_level = 7;
void imp_log_emit(int prio, const char *tag, const char *fmt, ...)
{
    (void)prio; (void)tag;
    warnings += strstr(fmt, "outside the picture") != NULL;
}

#if defined(PLATFORM_T31) || defined(PLATFORM_T23)
int IMP_Log_Get_Option(void) { return 0; }
void imp_log_fun(int level, int option, int type, ...) { (void)level; (void)option; (void)type; }
#elif defined(PLATFORM_T32)
int OpenIMP_T32_IspFd(void) { return FAKE_FD; }
int OpenIMP_T32_SensorState(int vi) { (void)vi; return 0; }
#endif

/* the attribute of channel 1 (#2474), used when pic is set: the FrameSource
 * takes the size from it with FS_ISP_OUTPUT_SIZE */
static struct {
    int picWidth, picHeight;
    struct { int enable, outwidth, outheight; } scaler;
    struct { int enable, left, top, width, height; } crop;
} fs;

int OpenIMP_FS_IspOutputSize(int chn, uint32_t *w, uint32_t *h)
{
    if (!known || chn < 0 || chn > 2)
        return -1;
    if (chn == 1 && fs.picWidth) {
        FS_ISP_OUTPUT_SIZE(&fs, w, h);
        return 0;
    }
    *w = size[chn][0];
    *h = size[chn][1];
    return 0;
}

static void take(int *to, const uint8_t *en, const uint8_t *win)
{
    uint16_t v[4];
    int i;

    memcpy(v, win, sizeof(v));
    to[0] = *en;
    for (i = 0; i < 4; i++)
        to[i + 1] = v[i];
}

static int driver(uint32_t cid, const uint8_t *p)
{
    calls++;
    payload = p;
    if (refuse)
        return -1;
#if defined(PLATFORM_T23)
    /* the re-check of a whole attribute uses the block call */
    if (cid == 0x8000183) {
        take(have[p[0]][p[1]], p + 2, p + 4);
        return 0;
    }
#endif
    (void)cid;
#if WHOLE
    for (int i = 0; i < 12; i++)
        take(have[i / 4][i % 4], p + i * STEP + EN, p + i * STEP + WIN);
#else
    take(have[p[0]][p[1]], p + EN, p + WIN);
#endif
    return 0;
}

#if defined(PLATFORM_T40) || defined(PLATFORM_T41)
int OpenIMP_P1_TuningIOCtl(uint32_t command, void *argument);
int OpenIMP_P1_TuningIOCtl(uint32_t command, void *argument)
{
    const struct {
        int32_t vinum, direction, control;
        uintptr_t payload;
    } *r = argument;

    (void)command;
    return driver((uint32_t)r->control, (const uint8_t *)r->payload);
}
#else
int __real_ioctl(int fd, unsigned long req, void *arg);
int __wrap_ioctl(int fd, unsigned long req, void *arg)
{
    uint32_t w[4];

    if (fd != FAKE_FD)
        return __real_ioctl(fd, req, arg);
    if (!arg)
        return 0;
#if defined(PLATFORM_T31)
    if ((uint32_t)req != 0xc00c56c6u) {     /* not the tuning call, EnableSensor: sensor index 0 */
        if ((uint32_t)req == 0x40045626u)
            *(int32_t *)arg = 0;
        return 0;
    }
#endif
    memcpy(w, arg, sizeof(w));
#if defined(PLATFORM_T31)
    {
        const void *p;

        memcpy(&p, (const uint8_t *)arg + 8, sizeof(p));
        return driver(w[1], p);
    }
#elif defined(PLATFORM_T23)
    return driver(w[1], (const uint8_t *)(uintptr_t)w[2]);
#else
    return w[2] == 0x08000074 ? driver(w[2], (const uint8_t *)(uintptr_t)w[3]) : 0;
#endif
}
int __real_open(const char *path, int flags, ...);
int __wrap_open(const char *path, int flags, ...)
{
    if (path && !strncmp(path, "/dev/", 5))
        return FAKE_FD;
    return __real_open(path, flags);
}
#endif

/* the ISP lost its registers */
static void sensor_restart(void)
{
    memset(have, 0, sizeof(have));
#if defined(PLATFORM_T31)
    if (IMP_ISP_EnableSensor() != 0)
        FAIL("EnableSensor");
#else
    if (OpenIMP_ISP_MaskSensorOn)
        OpenIMP_ISP_MaskSensorOn(0, 1);
#endif
}

static int set(int c, int b, int top, int left, int width, int height)
{
    uint16_t v[4] = { (uint16_t)top, (uint16_t)left, (uint16_t)width, (uint16_t)height };
    uint8_t *p = attr;
    int32_t yuv = 1;
    int rc;

    memset(attr, 0, sizeof(attr));
#if WHOLE
    p += (c * 4 + b) * STEP;
#if STEP == 14
    memcpy(attr + 12 * STEP, &yuv, 4);
#else
    memcpy(p + 12, &yuv, 4);
#endif
#else
    p[0] = (uint8_t)c;
    p[1] = (uint8_t)b;
    memcpy(p + 12, &yuv, 4);
#endif
    p[EN] = 1;
    memcpy(p + WIN, v, sizeof(v));
    memcpy(given, attr, sizeof(attr));
    rc = SEND(attr);
    if (memcmp(given, attr, sizeof(attr)))
        FAIL("the caller's struct was changed");
    return rc;
}

/* the driver has the visible part of a0..a1 x b0..b1 (exclusive ends) */
static void check(const char *what, int c, int b, int top, int left, int width, int height)
{
    const int *g = have[c][b];
    int w = (int)size[c][0], h = (int)size[c][1];
    int x0 = left < 0 ? 0 : left, y0 = top < 0 ? 0 : top;
    int x1 = left + width > w ? w : left + width, y1 = top + height > h ? h : top + height;

    if (x1 <= x0 || y1 <= y0) {
        if (g[0])
            FAIL("%s ch %d: %dx%d at %d,%d is outside, sent enabled %dx%d at %d,%d", what, c, width, height, left, top,
                 g[3], g[4], g[2], g[1]);
        return;
    }
    if (g[0] != 1 || g[1] != y0 || g[2] != x0 || g[3] != x1 - x0 || g[4] != y1 - y0)
        FAIL("%s ch %d: %dx%d at %d,%d sent as en %d %dx%d at %d,%d", what, c, width, height, left, top, g[0], g[3],
             g[4], g[2], g[1]);
}

/* #2474: crop and scaler: the masks end at the edges of the picture the channel
 * delivers, whatever the crop says */
static void crop_scaler(void)
{
    static const struct {
        const char *name;
        int pic[2], scl[3], crop[5];
        uint32_t want[2];
    } t[] = {
        { "no window", { 640, 360 }, { 0 }, { 0 }, { 640, 360 } },
        { "scaler", { 640, 360 }, { 1, 640, 360 }, { 0 }, { 640, 360 } },
        { "off, sizes left over", { 640, 360 }, { 0, 320, 180 }, { 0, 0, 0, 160, 96 }, { 640, 360 } },
        { "crop", { 320, 176 }, { 0 }, { 1, 64, 32, 320, 176 }, { 320, 176 } },
        { "scaler, crop", { 320, 176 }, { 1, 480, 270 }, { 1, 16, 90, 320, 176 }, { 320, 176 } },
        { "scaler, crop at 0,0", { 320, 176 }, { 1, 480, 270 }, { 1, 0, 0, 320, 176 }, { 320, 176 } },
        { "whole sensor next to a scaler (#528)", { 640, 360 }, { 1, 640, 360 }, { 1, 0, 0, 1920, 1080 }, { 640, 360 } },
        { "whole sensor, smaller picture", { 640, 360 }, { 0 }, { 1, 0, 0, 1920, 1080 }, { 640, 360 } },
        { "crop as wide as the scaler", { 640, 180 }, { 1, 640, 360 }, { 1, 0, 90, 640, 180 }, { 640, 180 } },
    };
    const uint32_t w = size[1][0], h = size[1][1];
    unsigned int i;

    for (i = 0; i < sizeof(t) / sizeof(t[0]); i++) {
        fs.picWidth = t[i].pic[0];
        fs.picHeight = t[i].pic[1];
        memcpy(&fs.scaler, t[i].scl, sizeof(fs.scaler));
        memcpy(&fs.crop, t[i].crop, sizeof(fs.crop));
        size[1][0] = t[i].want[0];
        size[1][1] = t[i].want[1];
        /* over the right / bottom edge, in the last corner, whole picture, one past it, outside */
        set(1, 1, (int)size[1][1] - 40, (int)size[1][0] - 40, 100, 100);
        check(t[i].name, 1, 1, (int)size[1][1] - 40, (int)size[1][0] - 40, 100, 100);
        set(1, 1, (int)size[1][1] - 2, (int)size[1][0] - 2, 2, 2);
        check(t[i].name, 1, 1, (int)size[1][1] - 2, (int)size[1][0] - 2, 2, 2);
        set(1, 1, 0, 0, (int)size[1][0], (int)size[1][1]);
        check(t[i].name, 1, 1, 0, 0, (int)size[1][0], (int)size[1][1]);
        set(1, 1, 0, 0, (int)size[1][0] + 1, (int)size[1][1] + 1);
        check(t[i].name, 1, 1, 0, 0, (int)size[1][0] + 1, (int)size[1][1] + 1);
        set(1, 1, 0, (int)size[1][0], 64, 64);
        check(t[i].name, 1, 1, 0, (int)size[1][0], 64, 64);
    }
    memset(&fs, 0, sizeof(fs));
    size[1][0] = w;
    size[1][1] = h;
}

int main(void)
{
    static const int off[] = { -300, -17, -1, 0, 1, 8, 100 }, past[] = { -300, -16, -2, -1, 0, 1, 16, 300 };
    int c, i, j, k, l, n = 0;

#if defined(PLATFORM_T31) || defined(PLATFORM_T23)
    static uint8_t dev[4096] __attribute__((aligned(16))), tun[4096];
    ISPDevice *d = (ISPDevice *)(void *)dev;

    d->tuning = (void *)tun;
    d->tuning_state = 2;
    d->tuning_fd = FAKE_FD;
    d->fd = FAKE_FD;
    gISP = d;
#elif defined(PLATFORM_T32)
    if (IMP_ISP_EnableTuning() != 0) {
        fprintf(stderr, "FAIL: tuning not enabled\n");
        return 1;
    }
#endif
    for (c = 0; c < 3; c++)
        for (i = 0; i < 7; i++)
            for (j = 0; j < 7; j++)
                for (k = 0; k < 8; k++)
                    for (l = 0; l < 8; l++) {
                        int x0 = off[i], y0 = off[j], x1 = (int)size[c][0] + past[k], y1 = (int)size[c][1] + past[l];

                        if (x1 <= x0 || y1 <= y0)
                            continue;
                        if (set(c, n % 4, y0, x0, x1 - x0, y1 - y0) != 0)
                            FAIL("refused");
                        check("edge", c, n % 4, y0, x0, x1 - x0, y1 - y0);
                        n++;
                    }
    crop_scaler();
    /* inside: the caller's own struct goes to the driver */
    set(1, 2, 10, 20, 100, 50);
    check("inside", 1, 2, 10, 20, 100, 50);
    if (payload != attr)
        FAIL("a block inside the picture is not passed on as given");
    /* right of / below / left of the picture: off, said */
    warnings = 0;
    set(1, 2, 0, 640, 64, 64);
    check("right of", 1, 2, 0, 640, 64, 64);
    set(1, 2, 360, 0, 64, 64);
    check("below", 1, 2, 360, 0, 64, 64);
    set(1, 2, 0, -64, 64, 64);
    check("left of", 1, 2, 0, -64, 64, 64);
    if (warnings != 3)
        FAIL("outside: %d warnings for 3 blocks", warnings);

    if (!OpenIMP_ISP_MaskChannelOn || !OpenIMP_ISP_MaskReset) {
        FAIL("masks are not looked at when a channel starts");
        goto done;
    }
    /* set before the channel exists */
    known = 0;
    set(1, 0, 300, 600, 100, 100);
    known = 1;
    calls = 0;
    OpenIMP_ISP_MaskChannelOn(1);
    check("before the channel", 1, 0, 300, 600, 100, 100);
    if (calls != 1)
        FAIL("before the channel: %d ioctls", calls);
    OpenIMP_ISP_MaskChannelOn(1);
    if (calls != 1)
        FAIL("nothing to change: %d ioctls", calls - 1);
    /* smaller picture, then the old one again: the full mask is back */
    size[1][0] = 320;
    size[1][1] = 320;
    OpenIMP_ISP_MaskChannelOn(1);
    check("smaller", 1, 0, 300, 600, 100, 100);
    size[1][0] = 1280;
    size[1][1] = 720;
    OpenIMP_ISP_MaskChannelOn(1);
    check("larger", 1, 0, 300, 600, 100, 100);
    /* a refused mask is not kept */
    refuse = 1;
    if (set(1, 0, 0, 0, 2000, 2000) == 0)
        FAIL("refused by the driver, but 0 returned");
    refuse = 0;
    /* a new session starts without masks */
    OpenIMP_ISP_MaskReset();
    size[1][0] = 64;
    calls = 0;
    OpenIMP_ISP_MaskChannelOn(1);
    if (calls)
        FAIL("a mask of the last session was sent");

    /* sensor restart */
    size[1][0] = 640;
    size[1][1] = 360;
    set(1, 1, 300, 600, 100, 100);
    sensor_restart();
    check("sensor restart", 1, 1, 300, 600, 100, 100);
    OpenIMP_ISP_MaskChannelOn(1);
    check("sensor restart, channel on", 1, 1, 300, 600, 100, 100);
    calls = 0;
    OpenIMP_ISP_MaskChannelOn(1);
    if (calls)
        FAIL("sent once more: %d ioctls", calls);
    /* the driver takes nothing yet (tuning off): the channel start sends them */
    refuse = 1;
    sensor_restart();
    refuse = 0;
    OpenIMP_ISP_MaskChannelOn(1);
    check("refused at the restart", 1, 1, 300, 600, 100, 100);
    /* EnableTuning sends what waits, and nothing twice */
    refuse = 1;
    sensor_restart();
    refuse = 0;
    if (OpenIMP_ISP_MaskSensorOn) {
        OpenIMP_ISP_MaskSensorOn(-1, 0);
        check("tuning on", 1, 1, 300, 600, 100, 100);
        calls = 0;
        OpenIMP_ISP_MaskSensorOn(-1, 0);
        if (calls)
            FAIL("tuning on again: %d ioctls", calls);
    } else {
        FAIL("no resend after a sensor restart");
    }
#if defined(PLATFORM_T23)
    if (!OpenIMP_ISP_MaskDropFrame) {
        FAIL("first frames without mask are handed out");
    } else {
        for (i = 0; i < 3; i++)
            while (OpenIMP_ISP_MaskDropFrame(i))
                ;
        OpenIMP_ISP_MaskChannelOn(1);
        OpenIMP_ISP_MaskChannelOn(2);
        for (i = 0; i < 4; i++) {
            if (OpenIMP_ISP_MaskDropFrame(1) != (i < 2))
                FAIL("frame %d of a channel with a mask", i);
            if (OpenIMP_ISP_MaskDropFrame(2) || OpenIMP_ISP_MaskDropFrame(-1) || OpenIMP_ISP_MaskDropFrame(99))
                FAIL("frame %d dropped on a channel without masks", i);
        }
    }
#endif
    /* removed by the application: it stays away */
    memset(attr, 0, sizeof(attr));
#if !WHOLE
    attr[0] = 1;
    attr[1] = 1;
#endif
    SEND(attr);
    sensor_restart();
    OpenIMP_ISP_MaskChannelOn(1);
    if (have[1][1][0])
        FAIL("a removed mask is back");
#if defined(PLATFORM_T23)
    if (OpenIMP_ISP_MaskDropFrame && OpenIMP_ISP_MaskDropFrame(1))
        FAIL("frame dropped without masks");
#endif
done:
    if (failures) {
        fprintf(stderr, "isp mask clip: %d failures\n", failures);
        return 1;
    }
    printf("isp mask clip: %d windows\n", n);
    return 0;
}
