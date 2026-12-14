/*
 * t33_heracap.c (#1443): HERA H.265 capture at the job start, the same way on
 * both stacks (vendor libimp 2.0.2.1 and OpenIMP).  LD_PRELOAD into the
 * streamer.  Hooks ioctl() on /dev/soc_vpu:
 *   CHANNEL_START (0xc0406303) of an H.265 node (codecdir 0x10): the command
 *     list at channel_node.dma_addr, read-only through /dev/mem up to TERM
 *     (bit 30), as   "V <n> <pa> <value> <ctl> ..."  (tools/t32/hera_list.py)
 *     plus           "N <n> <channel_id> <vpu_id> <codecdir> <ms>"
 *   WAIT_BSFULL_COMPLETE (0xc040630b): "W <n> <rc> <status> <output_len>"
 *   WOR_VPU_REG (0xc0406307) reads (dir 0) after the call: "R <n> <paddr> <value>"
 * Captures only while /tmp/heracap.arm exists: its first number = jobs to
 * skip, the second = jobs to record; the file is removed when done.
 * Output: /tmp/heracap.log.  Diagnostic tool, never part of libimp.
 * Build: mipsel-linux-gcc -O1 -Wall -shared -fPIC -o heracap.so t33_heracap.c -ldl
 */
#define _GNU_SOURCE
#include <dlfcn.h>
#include <fcntl.h>
#include <pthread.h>
#include <stdarg.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <sys/mman.h>
#include <time.h>
#include <unistd.h>

#define REQ_START 0xc0406303ul
#define REQ_WOR   0xc0406307ul
#define REQ_WBS   0xc040630bul
#define MAXPAIRS  2048u

typedef int (*ioctl_fn)(int, unsigned long, ...);
static ioctl_fn real_ioctl;
static pthread_mutex_t lk = PTHREAD_MUTEX_INITIALIZER;
static int armed = -1, skip, left;
static unsigned job;
static int active;
static int dbgn;                /* /tmp/heracap.dbg: the first 40 starts */              /* inside a recorded job (START .. last WAIT) */

static void arm(void)
{
    FILE *f = fopen("/tmp/heracap.arm", "r");

    armed = 0;
    if (!f)
        return;
    skip = 0;
    left = 8;
    if (fscanf(f, "%d %d", &skip, &left) < 1 || left <= 0 || left > 400)
        left = 8;
    fclose(f);
    armed = 1;
}

static void put_list(uint32_t pa, const uint32_t *node)
{
    static uint32_t buf[MAXPAIRS * 2];
    uint32_t base = pa & ~0xfffu, span = ((pa - base) + sizeof(buf) + 0xfffu) & ~0xfffu, i;
    struct timespec ts;
    void *m;
    FILE *f;
    int fd = open("/dev/mem", O_RDONLY | O_SYNC);

    if (fd < 0)
        return;
    m = mmap(NULL, span, PROT_READ, MAP_SHARED, fd, base);
    close(fd);
    if (m == MAP_FAILED)
        return;
    memcpy(buf, (uint8_t *)m + (pa - base), sizeof(buf));
    munmap(m, span);
    clock_gettime(CLOCK_MONOTONIC, &ts);
    f = fopen("/tmp/heracap.log", "a");
    if (!f)
        return;
    fprintf(f, "N %u %u %d %x %lu\n", job, node[3], (int)node[4], node[5],
            (unsigned long)(ts.tv_sec * 1000ul + ts.tv_nsec / 1000000ul));
    fprintf(f, "V %u %08x", job, pa);
    for (i = 0; i < MAXPAIRS; i++) {
        fprintf(f, " %08x %08x", buf[2 * i], buf[2 * i + 1]);
        if (buf[2 * i + 1] & (1u << 30))
            break;
    }
    fputc('\n', f);
    fclose(f);
}

static void line(const char *fmt, uint32_t a, uint32_t b, uint32_t c)
{
    FILE *f = fopen("/tmp/heracap.log", "a");

    if (!f)
        return;
    fprintf(f, fmt, job, a, b, c);
    fclose(f);
}

int ioctl(int fd, unsigned long req, ...)
{
    va_list ap;
    void *arg;
    int rc;

    va_start(ap, req);
    arg = va_arg(ap, void *);
    va_end(ap);
    if (!real_ioctl)
        real_ioctl = (ioctl_fn)dlsym(RTLD_NEXT, "ioctl");
    if (((req >> 8) & 0xffu) == 'c' && dbgn < 400 && !access("/tmp/heracap.dbg", F_OK)) {
        FILE *f = fopen("/tmp/heracap.log", "a");

        if (f) {
            fprintf(f, "D req %08lx\n", req);
            fclose(f);
        }
        dbgn++;
    }
    if (req == REQ_START && arg) {
        const uint32_t *node = arg;

        pthread_mutex_lock(&lk);
        if (dbgn < 40 && !access("/tmp/heracap.dbg", F_OK)) {
            FILE *f = fopen("/tmp/heracap.log", "a");

            if (f) {
                fprintf(f, "D start chan %u vpu %08x codec %x armed %d skip %d left %d\n", node[3], node[4], node[5],
                        armed, skip, left);
                fclose(f);
            }
            dbgn++;
        }
        if (node[4] & (1u << 26))       /* RADIX (HERA) job: a new picture */
            active = 0;
        if (armed < 0 || (armed == 0 && !access("/tmp/heracap.arm", F_OK)))
            arm();
        if (armed == 1 && node[5] == 0x10u) {
            if (skip > 0) {
                skip--;
            } else if (left > 0) {
                job++;
                put_list(node[9], node);
                active = 1;
                if (--left == 0) {
                    unlink("/tmp/heracap.arm");
                    armed = 0;
                }
            }
        }
        pthread_mutex_unlock(&lk);
    }
    rc = real_ioctl(fd, req, arg);
    if (arg && active && (req == REQ_WBS || req == REQ_WOR)) {
        const uint32_t *w = arg;

        pthread_mutex_lock(&lk);
        if (req == REQ_WBS)
            line("W %u %x %x %u\n", (uint32_t)rc, w[7], w[8]);
        else if (w[2] == 0)
            line("R %u %08x %08x\n", w[0], w[1], 0);
        pthread_mutex_unlock(&lk);
    }
    return rc;
}
