/*
 * Host test of the oimp_flicker_plus option B glue (openimp #1337, src/isp/openimp_flicker_plus_glue.h inside isp_tseries.c):
 * default off (no analysis, no ioctl), detect-only (state, no ioctl), AUTO (SetAntiFlickerAttr 50 Hz on banded frames,
 * DISABLE after the hold, a relapse doubles the hold), an application's 50 Hz fixes the setting, the blind frame rate
 * (25 fps / 50 Hz) and a frame dropped inside a pair (#1200).  Frames: synthetic NV12 luma, bands at their physical phase.
 */
#include <errno.h>
#include <fcntl.h>
#include <math.h>
#include <pthread.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <unistd.h>

#include "core/globals.h"
#include "imp/imp_isp.h"
#include "isp/isp_tseries_dev.h"

static int ioctl_calls, last_val = -1;
static int app_call;                    /* an application call lands inside the next one of AUTO */
static uint16_t ccm[9];                 /* last table write (0x8000161) */
static int ccm_writes;
static int af_calls, af_val;             /* anti-flicker controls only (0x980918) */

int IMP_Log_Get_Option(void) { return 0; }
void imp_log_fun(int level, int option, int type, ...) { (void)level; (void)option; (void)type; }

static void *app_thread(void *arg)
{
    IMP_ISP_Tuning_SetAntiFlickerAttr(IMPISP_ANTIFLICKER_60HZ);
    return arg;
}

/* #2674: a device node is never opened on the host: every /dev/ open is answered from a stub fd (/dev/null is not a
 * camera) and counted; the check at the end fails if none was seen, so the stub cannot silently stop applying */
static int dev_opens;
int __real_open(const char *path, int flags, ...);
int __wrap_open(const char *path, int flags, ...)
{
    mode_t mode = 0;

    if (path && !strncmp(path, "/dev/", 5)) {
        dev_opens++;
        return __real_open("/dev/null", O_RDWR);
    }
    if (flags & O_CREAT) {
        __builtin_va_list ap;

        __builtin_va_start(ap, flags);
        mode = __builtin_va_arg(ap, mode_t);
        __builtin_va_end(ap);
    }
    return __real_open(path, flags, mode);
}

int __wrap_ioctl(int fd, unsigned long req, ...)
{
    int32_t *p;
    __builtin_va_list ap;

    (void)fd;
    (void)req;
    __builtin_va_start(ap, req);
    p = __builtin_va_arg(ap, int32_t *);
    __builtin_va_end(ap);
    ioctl_calls++;
    last_val = p[1];
    if (p[0] == 0x980918) {
        af_calls++;
        af_val = p[1];
    }
    if (p[0] == 0 && p[1] == 0x8000161) {
        char *table = *(char **)&p[2];

        memcpy(ccm, *(void **)(table + 24), sizeof(ccm));
        ccm_writes++;
    }
    if (app_call) {
        pthread_t t;

        app_call = 0;
        pthread_create(&t, NULL, app_thread, NULL);
        pthread_join(t, NULL);
    }
    return 0;
}

int DMA_RmemFlushCache(void *virt_addr, uint32_t size, int dir)
{
    (void)virt_addr; (void)size; (void)dir;
    return 0;
}

ISPDevice *gISP;
void openimp_flicker_plus_frame(int chn, void *frame);

static int failures;
#define CHECK(c, m) do { if (!(c)) { printf("FAIL: %s (line %d)\n", m, __LINE__); failures++; } } while (0)

#define W 320
#define H 360
static uint8_t *buf;
static IMPFrameInfo fr;
static ISPDevice dev;
static uint8_t tuning_obj[16];
static uint32_t rs = 0x1337u;
static double urand(void) { rs ^= rs << 13; rs ^= rs >> 17; rs ^= rs << 5; return (rs >> 8) / 16777216.0; }

/*
 * one frame k of a g_fps camera under mains Hz (0 = no flicker): a static scene plus the bands of the 2 x mains flicker
 * at their physical phase (2 x mains x k / g_fps cycles, #1200) and the capture time stamp; the band period follows
 * the glue's line-rate estimate (sensor fps x 1.042 x height).
 */
static double g_fps = 30;
static long fk = 1;

static void frame(int mains)
{
    double fl = 2.0 * mains, p = fl > 0 ? g_fps * 1.042 * H / fl : 0, ph = fl * fk / g_fps;
    unsigned y, x;

    (void)urand;
    fr.timeStamp = (int64_t)(fk * 1e6 / g_fps);
    fk++;
    for (y = 0; y < H; y++) {
        double v = 90 + 25 * sin(y / 37.0) + (p > 0 ? 8.0 * sin(6.283185307179586 * (y / p + ph)) : 0);
        for (x = 0; x < W; x++)
            buf[y * W + x] = (uint8_t)(v + 0.5);
    }
    openimp_flicker_plus_frame(0, &fr);
}

static unsigned state_val(const char *key)
{
    char line[512], *q;
    FILE *f = fopen("/tmp/openimp_flicker_plus", "r");
    unsigned v = 99999;

    if (!f)
        return v;
    if (fgets(line, sizeof(line), f) && (q = strstr(line, key)))
        v = (unsigned)atoi(q + strlen(key));
    fclose(f);
    return v;
}

int main(int argc, char **argv)
{
    int i;

    buf = mmap(NULL, W * H * 3 / 2, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS | MAP_32BIT, -1, 0);
    if (buf == MAP_FAILED)
        return 77;
    memset(&fr, 0, sizeof(fr));
    fr.width = W;
    fr.height = H;
    fr.size = W * H * 3 / 2;
    fr.virAddr = (uint32_t)(uintptr_t)buf;
    memset(&dev, 0, sizeof(dev));
    dev.tuning = tuning_obj;
    dev.tuning_fd = 55;
    dev.tuning_state = 2;
    gISP = &dev;

    IMP_ISP_Tuning_SetSensorFPS(30, 1);
    ioctl_calls = 0;
    if (argc < 2) {
        /* default: mode not set -> nothing happens */
        unlink("/tmp/openimp_flicker_plus");
        for (i = 0; i < 12; i++)
            frame(50);
        CHECK(ioctl_calls == 0, "off: no ioctl");
        CHECK(state_val("analyses=") == 99999, "off: no state file");
        /* re-exec in each mode (the env is read once) */
        {
            static const char *const cmds[9][2] = {
                { "OPENIMP_FLICKER_PLUS=1 OPENIMP_FLICKER_PLUS_INTERVAL=0", "detect" },
                { "OPENIMP_FLICKER_PLUS=2 OPENIMP_FLICKER_PLUS_INTERVAL=0 OPENIMP_FLICKER_PLUS_HOLD=0", "auto" },
                { "OPENIMP_FLICKER_PLUS=2 OPENIMP_FLICKER_PLUS_INTERVAL=0 OPENIMP_FLICKER_PLUS_HOLD=0", "user" },
                { "OPENIMP_FLICKER_PLUS=1 OPENIMP_FLICKER_PLUS_INTERVAL=0", "blind" },
                { "OPENIMP_FLICKER_PLUS=1 OPENIMP_FLICKER_PLUS_INTERVAL=0", "drop" },
                { "OPENIMP_FLICKER_PLUS=2 OPENIMP_FLICKER_PLUS_INTERVAL=0", "retry" },
                { "OPENIMP_FLICKER_PLUS=2 OPENIMP_FLICKER_PLUS_INTERVAL=0", "race" },
                { "OPENIMP_FLICKER_PLUS=1 OPENIMP_FLICKER_PLUS_INTERVAL=0 OPENIMP_FLICKER_PLUS_THR=-5 OPENIMP_FLICKER_PLUS_AMP=-1", "env" },
                { "OPENIMP_CCM_FILE=/tmp/openimp_ccm_test.txt", "ccm" },
            };
            char cmd[512];
            int k;

            for (k = 0; k < 9; k++) {
                snprintf(cmd, sizeof(cmd), "%s %s %s", cmds[k][0], argv[0], cmds[k][1]);
                if (system(cmd))
                    failures++;
            }
        }
        if (!failures)
            printf("t20 flicker glue: all checks passed\n");
        return failures ? 1 : 0;
    }
    if (!strcmp(argv[1], "detect")) {
        for (i = 0; i < 14; i++)
            frame(50);
        CHECK(state_val("decision=") == 50, "detect: 50 Hz decided");
        CHECK(state_val("analyses=") >= 6, "detect: analyses counted");
        CHECK(state_val("span=") == 1, "detect: 30 fps pairs one frame apart");
        CHECK(ioctl_calls == 0, "detect: no ioctl");
        printf("flicker glue detect: %s\n", failures ? "FAIL" : "ok");
    } else if (!strcmp(argv[1], "auto")) {
        for (i = 0; i < 14; i++)
            frame(50);
        CHECK(ioctl_calls == 1 && last_val == IMPISP_ANTIFLICKER_50HZ, "auto: one SetAntiFlickerAttr(50 Hz)");
        for (i = 0; i < 20; i++)
            frame(0);
        CHECK(state_val("decision=") == 0, "auto: decision fell");
        CHECK(last_val == IMPISP_ANTIFLICKER_DISABLE && ioctl_calls == 2, "auto: DISABLE after the hold");
        CHECK(state_val("auto_set=") == 0, "auto: auto_set cleared");
        for (i = 0; i < 14; i++)
            frame(50);
        CHECK(ioctl_calls == 3 && last_val == IMPISP_ANTIFLICKER_50HZ, "auto: relapse sets 50 Hz again");
        CHECK(state_val("relapses=") == 1 && state_val("hold_mult=") == 2, "auto: relapse doubles the hold");
        printf("flicker glue auto: %s\n", failures ? "FAIL" : "ok");
    } else if (!strcmp(argv[1], "blind")) {
        /* 25 fps under 50 Hz: standing bands, nothing to see; 60 Hz at 25 fps drifts */
        g_fps = 25;
        IMP_ISP_Tuning_SetSensorFPS(25, 1);
        ioctl_calls = 0;
        for (i = 0; i < 30; i++)
            frame(50);
        CHECK(state_val("decision=") == 0 && state_val("vis50=") == 0, "blind: 25 fps / 50 Hz no decision, vis50 0");
        for (i = 0; i < 30; i++)
            frame(60);
        CHECK(state_val("decision=") == 60, "blind: 25 fps / 60 Hz decided");
        printf("flicker glue blind: %s\n", failures ? "FAIL" : "ok");
    } else if (!strcmp(argv[1], "drop")) {
        /* a frame lost inside a pair: the pair is skipped */
        frame(50);
        fk++;
        frame(50);
        for (i = 0; i < 14; i++)
            frame(50);
        CHECK(state_val("pair_drops=") == 1 && state_val("decision=") == 50, "drop: one drop, then decided");
        printf("flicker glue drop: %s\n", failures ? "FAIL" : "ok");
    } else if (!strcmp(argv[1], "retry")) {
        /* I-44: tuning is off when the flicker is seen; AUTO tries again when it is on */
        dev.tuning_state = 0;
        for (i = 0; i < 14; i++)
            frame(50);
        CHECK(state_val("decision=") == 50 && af_calls == 0 && state_val("auto_set=") == 0, "retry: refused");
        dev.tuning_state = 2;
        for (i = 0; i < 6; i++)
            frame(50);
        CHECK(af_calls == 1 && af_val == IMPISP_ANTIFLICKER_50HZ && state_val("auto_set=") == 1, "retry: set");
        /* a new tuning session starts from the bin: the grid is set again */
        dev.tuning = NULL;
        CHECK(IMP_ISP_EnableTuning() == 0, "retry: new session");
        CHECK(dev_opens >= 1, "retry: the device open went to the stub, not to the host");
        af_calls = 0;
        for (i = 0; i < 6; i++)
            frame(50);
        CHECK(af_calls == 1 && af_val == IMPISP_ANTIFLICKER_50HZ, "retry: set in the new session");
        IMP_ISP_DisableTuning();
        printf("flicker glue retry: %s\n", failures ? "FAIL" : "ok");
    } else if (!strcmp(argv[1], "race")) {
        /* I-43: the application's call during AUTO's own call is the application's */
        app_call = 1;
        for (i = 0; i < 14; i++)
            frame(50);
        CHECK(app_call == 0 && state_val("user_fixed=") == 1, "race: 60 Hz of the application counts");
        printf("flicker glue race: %s\n", failures ? "FAIL" : "ok");
    } else if (!strcmp(argv[1], "env")) {
        /* I-46: values that are no threshold fall back to the default */
        for (i = 0; i < 14; i++)
            frame(0);
        CHECK(state_val("raised50=") == 0 && state_val("raised60=") == 0 && state_val("analyses=") >= 6, "env: no flag");
        printf("flicker glue env: %s\n", failures ? "FAIL" : "ok");
    } else if (!strcmp(argv[1], "ccm")) {
        /* I-47: a bad second line of a light source does not mix into the good first one */
        FILE *f = fopen("/tmp/openimp_ccm_test.txt", "w");

        if (!f)
            return 77;
        fputs("A 1 0 0 0 1 0 0 0 1\nA 2 2 2 2 99 2 2 2 2\n", f);
        fclose(f);
        IMP_ISP_Tuning_SetISPRunningMode(IMPISP_RUNNING_MODE_NIGHT);
        CHECK(ccm_writes == 1 && ccm[0] == 0x100 && ccm[1] == 0 && ccm[4] == 0x100, "ccm: the good line only");
        unlink("/tmp/openimp_ccm_test.txt");
        printf("t20 ccm file: %s\n", failures ? "FAIL" : "ok");
    } else {
        IMP_ISP_Tuning_SetAntiFlickerAttr(IMPISP_ANTIFLICKER_50HZ);
        ioctl_calls = 0;
        for (i = 0; i < 14; i++)
            frame(50);
        CHECK(ioctl_calls == 0, "user 50 Hz: AUTO stays out");
        CHECK(state_val("user_fixed=") == 1, "user 50 Hz: user_fixed");
        IMP_ISP_Tuning_SetAntiFlickerAttr(IMPISP_ANTIFLICKER_DISABLE);
        ioctl_calls = 0;
        for (i = 0; i < 14; i++)
            frame(50);
        CHECK(state_val("user_fixed=") == 0 && ioctl_calls >= 1, "user DISABLE frees AUTO");
        printf("flicker glue user: %s\n", failures ? "FAIL" : "ok");
    }
    return failures ? 1 : 0;
}
