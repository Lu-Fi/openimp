/*
 * LD_PRELOAD ioctl recorder for the T32 trace oracle (#287).
 *
 * One line per ioctl on a device node, in call order:
 *   I <seq> <tid> <path> <req> <rc> <errno>
 * and, with T32_TRACE_DUMP=<bytes>, the payload words before (W/RW) and
 * after the call:  D <seq> in|out <hex words>.
 * oi_trace_mark(text) (looked up by the sample with dlsym) writes
 *   M <seq> <tid> <text>
 * so the log carries the API step that issued each request.
 * With T32_TRACE_VPU=<bytes>, a /dev/soc_vpu CHANNEL_RUN / CHANNEL_START
 * also logs the job's register image (channel_node.dma_addr, a physical
 * address; read through /dev/mem before the call):  V <seq> <pa> <words>.
 * oi_trace_tuning_size(n) (dlsym, #296) arms the next /dev/isp-m0
 * DEFAULT_CMD_ISP_TUNING (0xc0105467): its value word is a pointer, and the
 * n bytes behind it are logged before and after the call as
 *   P <seq> in|out <id> <hex bytes>   (one shot; 0 disarms).
 * T32_TRACE_OSD=1 (#336) logs that payload for every ISP OSD request (ids
 * 0x08000074 / 0x080000a0..a2) without arming.
 * Output: $T32_TRACE_LOG (default /tmp/t32-ioctl.log).  Diagnostic tool,
 * never part of libimp.
 */
#define _GNU_SOURCE
#include <dlfcn.h>
#include <errno.h>
#include <fcntl.h>
#include <pthread.h>
#include <stdarg.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/syscall.h>
#include <unistd.h>

static FILE *log_file;
static unsigned dump_bytes;
static int ldc_trace;           /* T32_TRACE_LDC=1 (#978): /dev/offline_ldc task words + parameter block */
static unsigned vpu_bytes;
static unsigned long seq;
static pthread_mutex_t lock = PTHREAD_MUTEX_INITIALIZER;
/* guard (#784 group 4, 2026-11-22): fprintf is a cancellation point.  A worker thread cancelled while it held
 * the log lock (custom AE / AWB worker at DisableSensor) left the lock taken and hung the next traced call.
 * Cancellation is held off inside every locked region. */
#define TLOCK(o) do { pthread_setcancelstate(PTHREAD_CANCEL_DISABLE, &(o)); pthread_mutex_lock(&lock); } while (0)
#define TUNLOCK(o) do { pthread_mutex_unlock(&lock); pthread_setcancelstate((o), &(o)); } while (0)
static pthread_once_t once = PTHREAD_ONCE_INIT;
static int safe_copy(void *dst, const void *src, unsigned n);
static int (*real_ioctl)(int, unsigned long, ...);
static int copy_pipe[2] = { -1, -1 };
static unsigned tuning_bytes;           /* oi_trace_tuning_size(), one shot */
static int osd_ids;                     /* T32_TRACE_OSD (#336) */

static void trace_init(void)
{
    const char *path = getenv("T32_TRACE_LOG");
    const char *dump = getenv("T32_TRACE_DUMP");

    real_ioctl = (int (*)(int, unsigned long, ...))dlsym(RTLD_NEXT, "ioctl");
    log_file = fopen(path ? path : "/tmp/t32-ioctl.log", "w");
    if (log_file)
        setvbuf(log_file, NULL, _IOLBF, 0);
    dump_bytes = dump ? (unsigned)strtoul(dump, NULL, 0) : 0;
    ldc_trace = getenv("T32_TRACE_LDC") != NULL;
    osd_ids = getenv("T32_TRACE_OSD") != NULL;
    if (dump_bytes > 1024)
        dump_bytes = 1024;
    dump = getenv("T32_TRACE_VPU");
    vpu_bytes = dump ? (unsigned)strtoul(dump, NULL, 0) : 0;
    if (vpu_bytes > 16384)              /* HERA command lists: ~1200 pairs (#293) */
        vpu_bytes = 16384;
}

/* the soc_vpu job's register image: channel_node word 9 is its pa */
/* T32_TRACE_AUX=<bytes> (#1024): after a HERA list, the per-MB buffers it names (EMC CPS 0x9000c, QPT 0x90028,
 * IPC 0x90030, AI 0x90050), read through /dev/mem as the engine will:  X <seq> <reg> <pa> <words> */
static void dump_aux(int fd, unsigned long s, const unsigned char *list, unsigned n)
{
    static const unsigned regs[] = { 0x9000c, 0x90028, 0x90030, 0x90050 };
    static unsigned char tmp[16384];
    const char *e = getenv("T32_TRACE_AUX");
    unsigned want = e ? (unsigned)strtoul(e, NULL, 0) : 0, i, k, r;

    if (!want)
        return;
    if (want > sizeof tmp)
        want = sizeof tmp;
    for (r = 0; r < sizeof regs / sizeof regs[0]; r++)
        for (i = 0; i + 8 <= n; i += 8) {
            unsigned v, c, off;
            void *m;

            memcpy(&v, list + i, 4);
            memcpy(&c, list + i + 4, 4);
            if ((c & 0xffffcu) != regs[r] || !v || v >= 0x8000000u)
                continue;
            off = v & 4095u;
            m = mmap(NULL, off + want, PROT_READ, MAP_SHARED, fd, (off_t)(v - off));
            if (m == MAP_FAILED)
                break;
            memcpy(tmp, (const unsigned char *)m + off, want);
            munmap(m, off + want);
            fprintf(log_file, "X %lu %05x %08x", s, regs[r], v);
            for (k = 0; k + 4 <= want; k += 4) {
                memcpy(&v, tmp + k, 4);
                fprintf(log_file, " %08x", v);
            }
            fputc('\n', log_file);
            break;
        }
}

static void dump_vpu_job(unsigned long s, const void *arg)
{
    unsigned char node[64];
    static unsigned char buf[16384];      /* under the lock */
    unsigned pa, i, vpu_bytes_now;
    int fd;

    if ((unsigned long)arg < 0x1000 || safe_copy(node, arg, sizeof node))
        return;
    memcpy(&pa, node + 36, 4);
    fd = open("/dev/mem", O_RDONLY | O_SYNC);
    if (fd < 0)
        return;
    /* mmap: read() of /dev/mem stops at the end of kernel RAM (rmem is past it) */
    {
        /* never past the end of RAM (128 MiB in QEMU -m 128M): a HERA list at
         * the top of rmem is shorter than the dump size, and reading the
         * unassigned space behind it is a bus error (#293) */
        unsigned want = vpu_bytes;
        const char *ram = getenv("T32_TRACE_RAM_END");
        unsigned long end = ram ? strtoul(ram, NULL, 0) : 0x8000000UL;
        if (pa >= end)
            want = 0;
        else if (pa + want > end)
            want = (unsigned)(end - pa);
        vpu_bytes_now = want;
    }
    if (vpu_bytes_now) {
        unsigned off = pa & 4095u, vpu_bytes = vpu_bytes_now;
        void *m = mmap(NULL, off + vpu_bytes, PROT_READ, MAP_SHARED, fd, (off_t)(pa - off));
        if (m != MAP_FAILED) {
            memcpy(buf, (const unsigned char *)m + off, vpu_bytes);
            munmap(m, off + vpu_bytes);
            fprintf(log_file, "V %lu %08x", s, pa);
            for (i = 0; i + 4 <= vpu_bytes; i += 4) {
                unsigned v;
                memcpy(&v, buf + i, 4);
                fprintf(log_file, " %08x", v);
            }
            fputc('\n', log_file);
            dump_aux(fd, s, buf, vpu_bytes);
        }
    }
    close(fd);
}

/* copy through a pipe: a bad pointer gives EFAULT instead of a crash */
static int safe_copy(void *dst, const void *src, unsigned n)
{
    if (copy_pipe[0] < 0 && pipe(copy_pipe))
        return -1;
    if (write(copy_pipe[1], src, n) != (ssize_t)n)
        return -1;
    return read(copy_pipe[0], dst, n) == (ssize_t)n ? 0 : -1;
}

static void dump_words(unsigned long s, const char *tag, const void *arg, unsigned n)
{
    unsigned char buf[1024];
    unsigned i;

    if (!n || (unsigned long)arg < 0x1000 || safe_copy(buf, arg, n))
        return;
    fprintf(log_file, "D %lu %s", s, tag);
    for (i = 0; i + 4 <= n; i += 4) {
        unsigned v;
        memcpy(&v, buf + i, 4);
        fprintf(log_file, " %08x", v);
    }
    fputc('\n', log_file);
}

/* #978: a T32 offline LDC task (/dev/offline_ldc request 2, 28 bytes: size, strides, four planes, parameter block pointer):
 *   L <seq> <7 task words> <FNV-1a of the 1076-byte parameter block> <its first 8 words> */
static void dump_ldc(unsigned long s, const void *arg)
{
    uint32_t t[7], w[1076 / 4], h = 2166136261u;
    unsigned i;

    if ((unsigned long)arg < 0x1000 || safe_copy(t, arg, sizeof(t)))
        return;
    fprintf(log_file, "L %lu", s);
    for (i = 0; i < 7; i++)
        fprintf(log_file, " %08x", t[i]);
    if (t[6] >= 0x1000 && !safe_copy(w, (const void *)(uintptr_t)t[6], sizeof(w))) {
        const unsigned char *b = (const unsigned char *)w;

        for (i = 0; i < sizeof(w); i++)
            h = (h ^ b[i]) * 16777619u;
        fprintf(log_file, " fnv %08x", h);
        for (i = 0; i < 8; i++)
            fprintf(log_file, " %08x", w[i]);
    }
    fputc('\n', log_file);
}

void oi_trace_mark(const char *text)
{
    int o;

    pthread_once(&once, trace_init);
    TLOCK(o);
    if (log_file)
        fprintf(log_file, "M %lu %ld %s\n", ++seq, (long)syscall(SYS_gettid), text);
    TUNLOCK(o);
}

void oi_trace_tuning_size(unsigned n)
{
    pthread_mutex_lock(&lock);
    tuning_bytes = n > 16384 ? 16384 : n;
    pthread_mutex_unlock(&lock);
}

/* T32_TRACE_OSD=1 (#336): the ISP OSD ids always log their payload
 * (mask 24, draw 36, OSD attribute 32, OSD block 20 bytes) */

static unsigned osd_tuning_size(const void *arg)
{
    unsigned w[4];

    if ((unsigned long)arg < 0x1000 || safe_copy(w, arg, sizeof w))
        return 0;
    switch (w[2]) {
    case 0x08000074: return 24;
    case 0x080000a0: return 36;
    case 0x080000a1: return 32;
    case 0x080000a2: return 20;
    default: return 0;
    }
}

/* the payload behind a tuning request's value pointer (#296) */
static void dump_tuning(unsigned long s, const char *tag, const void *arg, unsigned n)
{
    static unsigned char buf[16384];      /* under the lock */
    unsigned w[4], i;

    if ((unsigned long)arg < 0x1000 || safe_copy(w, arg, sizeof w))
        return;
    if (w[3] < 0x1000 || safe_copy(buf, (const void *)(unsigned long)w[3], n)) {
        fprintf(log_file, "P %lu %s %08x -\n", s, tag, w[2]);
        return;
    }
    fprintf(log_file, "P %lu %s %08x ", s, tag, w[2]);
    for (i = 0; i < n; i++)
        fprintf(log_file, "%02x", buf[i]);
    fputc('\n', log_file);
}

int ioctl(int fd, unsigned long req, ...)
{
    int co;
    va_list ap;
    void *arg;
    char link[32], path[64];
    ssize_t len;
    unsigned long s = 0;
    unsigned dir = (req >> 29) & 7, size = (req >> 16) & 0x1fff, n;
    int rc, err, traced;
    unsigned tun = 0;

    va_start(ap, req);
    arg = va_arg(ap, void *);
    va_end(ap);
    pthread_once(&once, trace_init);
    if (!real_ioctl) {
        errno = ENOSYS;
        return -1;
    }
    snprintf(link, sizeof link, "/proc/self/fd/%d", fd);
    len = readlink(link, path, sizeof path - 1);
    path[len > 0 ? len : 0] = 0;
    /* device nodes only; the vendor log device is noise */
    traced = log_file && !strncmp(path, "/dev/", 5) && strcmp(path, "/dev/log_main");
    n = size;
    if (req == 0x80045401UL)            /* DRIVER_VERSION: 64 bytes, the vendor ko copies 96 */
        n = 96;
    else if (req == 0xc0045483UL || req == 0xc0045484UL)
        n = 116;                        /* SET/GET_FRAME_FORMAT: frame_image_format (#301) */
    else if (req == 0xc0045402UL)       /* ENUMINPUT: 36-byte buffer */
        n = 36;
    else if (req == 0xc00454c9UL)       /* DEFAULT_BIN: 880-byte buffer */
        n = 880;
    else if (req == 0xc00454c8UL)       /* SET_TIZIANO_PAR: 20-byte switch-bin attr */
        n = 20;
    else if (req == 0x2000496aUL)       /* jz_ipu_v13 IOCTL_IPU_START (_IO): T32 200-byte ipu_param (#297) */
        n = 200;
    else if (req == 0x20004976UL)       /* IOCTL_IPU_BUF_FLUSH_CACHE (_IO): { addr, size } */
        n = 8;
    if (n > dump_bytes)
        n = dump_bytes;
    if (traced) {
        TLOCK(co);
        s = ++seq;
        if ((dir & 4) || req == 0x2000496aUL || req == 0x20004976UL)
            dump_words(s, "in", arg, n);
        if (ldc_trace && req == 2UL && !strcmp(path, "/dev/offline_ldc"))
            dump_ldc(s, arg);
        if (vpu_bytes && (req == 0xc0406302UL || req == 0xc0406303UL))
            dump_vpu_job(s, arg);
        if (req == 0xc0105467UL && !tuning_bytes && osd_ids)
            tun = osd_tuning_size(arg);
        if (req == 0xc0105467UL && (tuning_bytes || tun)) {
            if (!tun)
                tun = tuning_bytes;
            tuning_bytes = 0;
            dump_tuning(s, "in", arg, tun);
        }
        TUNLOCK(co);
    }
    rc = real_ioctl(fd, req, arg);
    err = errno;
    if (traced) {
        TLOCK(co);
        fprintf(log_file, "I %lu %ld %s %08lx %d %d\n", s, (long)syscall(SYS_gettid),
                path, req, rc, rc < 0 ? err : 0);
        dump_words(s, "out", arg, n);    /* _IOW requests are written back too */
        if (tun)
            dump_tuning(s, "out", arg, tun);
        TUNLOCK(co);
    }
    errno = err;
    return rc;
}
