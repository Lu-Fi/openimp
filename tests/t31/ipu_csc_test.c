/*
 * ipu_csc_nv12_to_rgba vs the vendor libimp T21 1.0.33 / T31 1.1.6 (#1193):
 * vectors from tools/internal_syms_oracle.py csc (the vendor function under
 * unicorn, open/ioctl stubbed). Checks the return value (open failure, START
 * failure) and every ipu_param word the vendor sets, for random sizes
 * (odd, tiny, zero, negative) and addresses.
 * Line: C <soc> <src> <dst> <w> <h> <open_ok> <fail_ioctl> <ret>
 *         <cmd> <bg_w> <bg_h> <bg_fmt> <bg_buf_p> <out_fmt> <ch0.buf_p>
 * The vendor's extra cache-flush ioctls (OSD pool, see the source) are not
 * part of the comparison; fail_ioctl >= 0 fails the START ioctl.
 */
#include <errno.h>
#include <fcntl.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <sys/ioctl.h>

static int g_open_ok, g_fail_start, g_have;
static uint32_t g_param[38];

static int mock_open(const char *path, int flags, ...)
{
    (void)flags;
    if (strcmp(path, "/dev/ipu") != 0)
        return -1;
    return g_open_ok ? 7 : -1;
}

static int mock_ioctl(int fd, unsigned long req, void *arg)
{
    if (fd != 7 || req != 0x2000496aUL) {
        fprintf(stderr, "unexpected ioctl fd %d req %#lx\n", fd, req);
        return -1;
    }
    memcpy(g_param, arg, sizeof(g_param));
    g_have = 1;
    return g_fail_start ? -1 : 0;
}

#define open mock_open
#define ioctl mock_ioctl
#include "../../src/t31/openimp_t31_ipu_csc.c"
#undef open
#undef ioctl

void *DMA_PhysToVirt(uint32_t p) { (void)p; return NULL; }
int DMA_RmemFlushCache(void *v, uint32_t s, int d) { (void)v; (void)s; (void)d; return 0; }

int main(int argc, char **argv)
{
    char line[512], soc[8];
    unsigned src, dst, cmd, bw, bh, bfmt, bbuf, ofmt, cbuf;
    int w, h, open_ok, fail, want, n = 0, bad = 0;
    FILE *f;

    openimp_log_level = 0;
    if (argc < 2 || !(f = fopen(argv[1], "r")))
        return 2;
    while (fgets(line, sizeof(line), f)) {
        int ret, ok;

        if (sscanf(line, "C %7s %u %u %d %d %d %d %d %u %u %u %u %u %u %u", soc, &src, &dst, &w, &h,
                   &open_ok, &fail, &want, &cmd, &bw, &bh, &bfmt, &bbuf, &ofmt, &cbuf) != 15)
            continue;
        /* a fresh process per vector: the vendor re-runs ipu_init for each */
        ipu_csc_fd = -1;
        g_open_ok = open_ok;
        g_fail_start = fail >= 0;
        g_have = 0;
        memset(g_param, 0xa5, sizeof(g_param));
        ret = ipu_csc_nv12_to_rgba(src, dst, w, h);
        n++;
        ok = ret == want;
        if (open_ok) {
            ok = ok && g_have && g_param[0] == cmd && g_param[1] == bw && g_param[2] == bh &&
                 g_param[3] == bfmt && g_param[4] == bbuf && g_param[5] == ofmt &&
                 g_param[13] == cbuf;
        } else {
            ok = ok && !g_have;
        }
        if (!ok && bad++ < 10)
            fprintf(stderr, "MISMATCH %s src=%#x dst=%#x %dx%d open=%d fail=%d: ret %d want %d cmd %u/%u\n",
                    soc, src, dst, w, h, open_ok, fail, ret, want, g_param[0], cmd);
    }
    fclose(f);
    printf("ipu_csc: %d vectors, %d differences\n", n, bad);
    return n > 0 && bad == 0 ? 0 : 1;
}
