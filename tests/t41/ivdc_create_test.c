/*
 * #2384 (E1b-61): IMP_Encoder_CreateChn claims misc-ivdc only behind the
 * "channel exists" check, as vendor libimp T41 1.2.6 does (imp_encoder.c.o
 * check 0x67c0-0x681c, open 0x6910, ioctl 0x6984), and gives the claim back
 * when the create fails later.  Real openimp_t41_ivdc.c over a fake device,
 * stub codec of yuv_encode_test.c (its main is renamed and not run).
 */
#define main yuv_encode_main
#include "yuv_encode_test.c"
#undef main

#include <errno.h>
#include <fcntl.h>
#include <sys/ioctl.h>
#include <sys/mman.h>
#include <unistd.h>

static int dev_opens;           /* opens of /dev/misc-ivdc */
static int dev_live;            /* of these, not closed yet */

static int fake_open(const char *path, int flags)
{
    (void)flags;
    if (strcmp(path, "/dev/misc-ivdc") != 0) {
        errno = ENOENT;         /* no /dev/mem on the host */
        return -1;
    }
    dev_live++;
    return 1000 + dev_opens++;
}

static int fake_close(int fd)
{
    if (fd >= 1000)
        dev_live--;
    return 0;
}

static int fake_ioctl(int fd, unsigned long request, void *arg)
{
    (void)fd;
    (void)request;
    *(int32_t *)arg = 1;        /* direct mode */
    return 0;
}

#define open(path, flags) fake_open(path, flags)
#define close(fd) fake_close(fd)
#define ioctl(fd, request, arg) fake_ioctl(fd, request, arg)
#undef TAG
#include "../../src/t40/openimp_t41_ivdc.c"
#undef open
#undef close
#undef ioctl

static void default_attr(IMPEncoderCHNAttr *attr)
{
    CHECK(IMP_Encoder_SetDefaultParam(attr, IMP_ENC_PROFILE_AVC_MAIN,
                                      IMP_ENC_RC_MODE_CBR, 640, 368, 25, 1,
                                      50, 2, -1, 1500) == 0, "SetDefaultParam");
    attr->bEnableIvdc = true;
}

/* a create that failed must leave no claim, and the next one must work */
static void expect_released(const char *name, int ret, int want)
{
    CHECK(ret == want, "%s: return 0x%x want 0x%x", name, (unsigned)ret,
          (unsigned)want);
    CHECK(!p2_channels[0].created, "%s: created", name);
    CHECK(dev_live == 0, "%s: %d misc-ivdc fds left open", name, dev_live);
    CHECK(!OpenIMP_T41_IvdcEncDirect(0), "%s: direct mode left on", name);
}

int main(void)
{
    IMPEncoderCHNAttr attr, bad;

    CHECK(IMP_Encoder_CreateGroup(0) == 0, "CreateGroup");
    default_attr(&attr);

    CHECK(IMP_Encoder_CreateChn(0, &attr) == 0, "CreateChn");
    CHECK(dev_opens == 1 && dev_live == 1, "claim: opens %d live %d",
          dev_opens, dev_live);
    CHECK(OpenIMP_T41_IvdcEncDirect(0), "direct mode");

    /* second create of the running channel: refused, nothing touched */
    p2_t41_ivdc_pics[0] = 77;
    CHECK(IMP_Encoder_CreateChn(0, &attr) == P2_EC_EXIST, "second CreateChn");
    /* the loser of two parallel creates passes the unlocked entry check
     * (#2251) and meets the live channel here */
    CHECK(p2_create_chn(0, &attr) == P2_EC_EXIST, "parallel CreateChn");
    CHECK(dev_opens == 1 && dev_live == 1,
          "second CreateChn reopened misc-ivdc: opens %d live %d",
          dev_opens, dev_live);
    CHECK(p2_t41_ivdc_pics[0] == 77, "picture count reset to %llu",
          (unsigned long long)p2_t41_ivdc_pics[0]);
    CHECK(OpenIMP_T41_IvdcEncDirect(0), "direct mode after second CreateChn");
    CHECK(IMP_Encoder_DestroyChn(0) == 0, "DestroyChn");
    CHECK(dev_live == 0, "DestroyChn: %d fds live", dev_live);

    /* error returns behind the claim */
    stub_create_fail = 1;
    expect_released("codec create", IMP_Encoder_CreateChn(0, &attr),
                    P2_EC_CODEC);
    bad = attr;
    bad.gopAttr.uGopCtrlMode = 0x33;
    expect_released("GOP mode", IMP_Encoder_CreateChn(0, &bad), P2_EC_CODEC);
    stub_bs_size = 0x1000u;
    stub_bs_fit = 0;
    expect_released("bs share", IMP_Encoder_CreateChn(0, &attr),
                    (int)0x80048008u);
    stub_bs_fit = 1;
    stub_bs_size = 0;

    /* a new channel starts counting at 0 */
    p2_t41_ivdc_pics[0] = 77;
    CHECK(IMP_Encoder_CreateChn(0, &attr) == 0, "CreateChn after failures");
    CHECK(dev_live == 1 && p2_t41_ivdc_pics[0] == 0, "fresh channel state");
    CHECK(IMP_Encoder_DestroyChn(0) == 0, "last DestroyChn");
    CHECK(IMP_Encoder_DestroyGroup(0) == 0, "DestroyGroup");

    if (failures) {
        fprintf(stderr, "ivdc create: %d failures\n", failures);
        return 1;
    }
    puts("ivdc create: OK");
    return 0;
}
