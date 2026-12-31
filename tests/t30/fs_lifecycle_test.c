/*
 * FrameSource / VBM lifecycle test for the T-series frame-channel path
 * (src/framesource/framesource_tseries.c + src/kernel_interface.c), built
 * for T20, T21, T23, T30 and T31.
 *
 * The frame channel is a fake driver behind --wrap=open,close,ioctl,select:
 * it keeps the REQBUFS/QBUF/DQBUF/STREAMON/STREAMOFF state per fd, completes
 * a queued buffer at once, and counts what a real driver would not survive
 * (an ioctl on an fd that is not open, a QBUF of memory that has been freed,
 * a buffer left queued to a stream when its fd is closed). The reserved
 * memory is anonymous memory below 4 GiB (the frame record keeps 32-bit
 * addresses). Failures can be injected into every step of EnableChn.
 *
 * Meant to be run under ASan/UBSan and TSan as well (make fs-sanitize).
 */
#define _GNU_SOURCE
#include <errno.h>
#include <fcntl.h>
#include <pthread.h>
#include <poll.h>
#include <stdarg.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/resource.h>
#include <sys/select.h>
#include <time.h>
#include <unistd.h>

#include "imp/imp_framesource.h"
#include "core/module.h"
#include "dma_alloc.h"
#include "../fake_rmem.h"

/* ------------------------------------------------------------ helpers -- */

static int failures;
/* The library under test logs to stderr; the results go here (fd 2 stays
 * the real stderr, for the sanitizers). */
static FILE *report;

#define CHECK(cond, ...) do {                                           \
        if (!(cond)) {                                                  \
            failures++;                                                 \
            fprintf(report, "FAIL %s:%d: ", __FILE__, __LINE__);        \
            fprintf(report, __VA_ARGS__);                               \
            fputc('\n', report);                                        \
        }                                                               \
    } while (0)

static void sleep_ms(unsigned int ms)
{
    struct timespec ts = { ms / 1000u, (long)(ms % 1000u) * 1000000L };

    while (nanosleep(&ts, &ts) != 0 && errno == EINTR)
        ;
}

static uint64_t now_ms(void)
{
    struct timespec ts;

    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (uint64_t)ts.tv_sec * 1000u + (uint64_t)ts.tv_nsec / 1000000u;
}

/* ---------------------------------------------- fake reserved memory -- */

#define FAKE_DMA_MAX 64

static pthread_mutex_t dma_lock = PTHREAD_MUTEX_INITIALIZER;
static struct { uint32_t addr, size; } dma_live[FAKE_DMA_MAX];
static int dma_fail;            /* fail the next allocations */
static int dma_bad_free;
static int dma_pattern;         /* fill new blocks with pattern_at() */

/* a byte that depends on the address, so every plane position is told apart */
static uint8_t pattern_at(uintptr_t a)
{
    return (uint8_t)((a * 31u) ^ (a >> 7) ^ (a >> 15));
}

static int dma_alloc(IMPDMABufferInfo *info, int size)
{
    void *p;
    int i;

    if (!info || size <= 0)
        return -1;
    pthread_mutex_lock(&dma_lock);
    if (dma_fail) {
        dma_fail--;
        pthread_mutex_unlock(&dma_lock);
        return -1;
    }
    p = fake_rmem_map((size_t)size);
    for (i = 0; i < FAKE_DMA_MAX && dma_live[i].addr; i++)
        ;
    if (i == FAKE_DMA_MAX)
        abort();
    dma_live[i].addr = (uint32_t)(uintptr_t)p;
    dma_live[i].size = (uint32_t)size;
    pthread_mutex_unlock(&dma_lock);
    if (dma_pattern) {
        size_t o;

        for (o = 0; o < (size_t)size; o++)
            ((uint8_t *)p)[o] = pattern_at((uintptr_t)p + o);
    }
    memset(info, 0, sizeof(*info));
    info->virt_addr = info->phys_addr = (uint32_t)(uintptr_t)p;
    info->size = (uint32_t)size;
    return 0;
}

int DMA_AllocDescriptor(IMPDMABufferInfo *info, int size, const char *tag)
{
    (void)tag;
    return dma_alloc(info, size);
}

int DMA_PoolAllocDescriptor(int pool, IMPDMABufferInfo *info, int size,
                            const char *tag)
{
    (void)pool;
    (void)tag;
    return dma_alloc(info, size);
}

/* T23 fast start (#1173): no kernel-primed channel 0 in this test */
int DMA_FastStartTakePool0(int frame_size, int count, IMPDMABufferInfo *info)
{
    (void)frame_size; (void)count; (void)info;
    return -1;
}

void DMA_FastStartFrame0(void)
{
}

int DMA_FreePhys(uint32_t phys)
{
    int i;

    pthread_mutex_lock(&dma_lock);
    for (i = 0; i < FAKE_DMA_MAX; i++) {
        if (dma_live[i].addr == phys) {
            fake_rmem_unmap((void *)(uintptr_t)phys, dma_live[i].size);
            dma_live[i].addr = 0;
            pthread_mutex_unlock(&dma_lock);
            return 0;
        }
    }
    dma_bad_free++;
    pthread_mutex_unlock(&dma_lock);
    return -1;
}

static int dma_contains(uint32_t phys, uint32_t len)
{
    int i, found = 0;

    pthread_mutex_lock(&dma_lock);
    for (i = 0; i < FAKE_DMA_MAX; i++)
        if (dma_live[i].addr && phys >= dma_live[i].addr &&
            (uint64_t)phys + len <= (uint64_t)dma_live[i].addr + dma_live[i].size)
            found = 1;
    pthread_mutex_unlock(&dma_lock);
    return found;
}

static int dma_count(void)
{
    int i, n = 0;

    pthread_mutex_lock(&dma_lock);
    for (i = 0; i < FAKE_DMA_MAX; i++)
        n += dma_live[i].addr != 0;
    pthread_mutex_unlock(&dma_lock);
    return n;
}

/* --------------------------------------------- fake frame channel -- */

#define FAKE_FDS 2048               /* above FD_SETSIZE, #2338 */
#define FAKE_BUFS 64

enum {
    INJ_NONE, INJ_SET_FMT, INJ_REQBUFS, INJ_SET_DEPTH, INJ_QBUF_ALL,
    INJ_STREAM_ON, INJ_DMA,
};

struct fake_chan {
    int open;
    int streaming;
    unsigned int reqbufs;
    int queue[FAKE_BUFS];
    uint32_t queue_addr[FAKE_BUFS];
    uint32_t idx_addr[FAKE_BUFS];   /* address queued for each index */
    int queued;
    unsigned int banks;             /* SET_BANKS (T20 with a delay FIFO, T30) */
};

static pthread_mutex_t fake_lock = PTHREAD_MUTEX_INITIALIZER;
static struct fake_chan fake[FAKE_FDS];
static int fake_open_count;
static int fake_bad_ioctl;      /* ioctl on an fd that is not an open channel */
static int fake_qbuf_freed;     /* QBUF of memory that is not allocated */
static int fake_qbuf_moved;     /* an index queued with another address */
static int fake_closed_streaming; /* closed while streaming */
static int fake_inject;
/* #2312: the next fake_qbuf_fail_n QBUFs fail with fake_qbuf_fail_err */
static int fake_qbuf_fail_err, fake_qbuf_fail_n, fake_qbuf_fail_idx = -1;
static int fake_qbuf_requeued;  /* later successful QBUFs of that index */
static __thread int fake_qbuf_requeued_here; /* those of the calling thread (#2651) */
#if !defined(PLATFORM_T20) && (defined(PLATFORM_T21) || defined(PLATFORM_T23))
static uint32_t fake_live_fmt[0x70 / 4];
#endif
static uint32_t fake_live_req;
static int fake_live_n;
static int fake_streamoffs;
static unsigned int fake_dqbuf_delay_us; /* time spent "in the driver" */
/* The stock frame channel (T20, and the open tx-isp-t30 that copies it):
 * select() is always ready and DQBUF sleeps while no buffer is queued,
 * O_NONBLOCK ignored.  Off: a vb2 driver (EAGAIN, a real poll). */
static int fake_stock_dq;
/* frames the driver may still complete (-1: any number) and the capture
 * timestamp of the last one (40 ms apart, from 40 ms) */
static int fake_frame_budget = -1;
static unsigned int fake_frames_done;
/* #405: the T10/T20 ISP writes a bank ring and stops its DMA while the
 * next bank has no buffer: with one buffer queued nothing completes */
static int fake_need_two;
/* #420: stricter bank ring: the T20 ISP disables its DMA when the bank
 * after the one being written is empty, so a frame completes only while
 * every bank (REQBUFS count, or SET_BANKS) holds a buffer */
static int fake_need_ring;

/* fake_lock held: whether the driver can complete a frame now */
#if defined(PLATFORM_T20)
static int fake_listens, fake_listen_eintr;   /* #896 LISTEN_BUF calls, waits that only a signal ended */
#endif
static int fake_can_complete(const struct fake_chan *c)
{
    unsigned int banks = c->banks ? c->banks : c->reqbufs;

    if (fake_need_ring)
        return c->queued > 0 && (unsigned int)c->queued >= banks;
    return c->queued > (fake_need_two ? 1 : 0);
}
static int fake_no_stamp;           /* #2651: DQBUF without a capture time */
static uint64_t fake_done_ms[256];   /* wall time of frame n (n % 256) */

static int fake_high_fd;            /* open gives a descriptor from here on */
static int fake_select_big;         /* select() with a descriptor no fd_set holds */

int __real_open(const char *path, int flags, ...);
int __real_close(int fd);
int __real_ioctl(int fd, unsigned long request, void *arg);
int __real_select(int n, fd_set *r, fd_set *w, fd_set *e, struct timeval *tv);

int __wrap_open(const char *path, int flags, ...)
{
    va_list ap;
    int mode, fd;

    va_start(ap, flags);
    mode = va_arg(ap, int);
    va_end(ap);
    if (strncmp(path, "/dev/framechan", 14) && strncmp(path, "/dev/video", 10))
        return __real_open(path, flags, mode);
    fd = __real_open("/dev/null", O_RDWR | O_CLOEXEC, 0);
    if (fd >= 0 && fake_high_fd) {
        int high = fcntl(fd, F_DUPFD_CLOEXEC, fake_high_fd);

        __real_close(fd);
        fd = high;
    }
    if (fd < 0 || fd >= FAKE_FDS)
        abort();
    pthread_mutex_lock(&fake_lock);
    memset(&fake[fd], 0, sizeof(fake[fd]));
    fake[fd].open = 1;
    fake_open_count++;
    pthread_mutex_unlock(&fake_lock);
    return fd;
}

int __wrap_close(int fd)
{
    pthread_mutex_lock(&fake_lock);
    if (fd >= 0 && fd < FAKE_FDS && fake[fd].open) {
        if (fake[fd].streaming)
            fake_closed_streaming++;
        fake[fd].open = 0;
        fake_open_count--;
    }
    pthread_mutex_unlock(&fake_lock);
    return __real_close(fd);
}

static int fake_fail(int error)
{
    errno = error;
    return -1;
}

#if defined(PLATFORM_T30)
/* T30 (Lu-Fi/openimp#178): the vendor libimp sends the format as the
 * 0x5c-byte object 0xc05c56c3 / 0x405c56c4; any other form of the format
 * ioctl (the old 0x4c bytes) is counted. */
static uint32_t fake_fmt_set[0x5c / 4];
static int fake_fmt_sets, fake_fmt_gets, fake_fmt_wrong;
#endif
#if defined(PLATFORM_T31) || defined(PLATFORM_T23)
static uint32_t fake_fmt70[0x70 / 4];      /* #2313: last SET_FMT block */
#endif
#if defined(PLATFORM_T20)
static uint32_t fake_fmt_t20[0xcc / 4];     /* #2443: last S_FMT block */
static uint16_t fake_scaler_t20[2];         /* last SET_SCALER, w and h */
static uint32_t fake_crop_t20[5];           /* last S_CROP: type, x, y, w, h */
#endif

int __wrap_ioctl(int fd, unsigned long request, void *arg)
{
    struct fake_chan *c;
    uint32_t *words = arg;
    int ret = 0;

    /* A DQBUF that sleeps in the driver: STREAMOFF can come meanwhile. */
    if ((uint32_t)request == 0xc0445611u && fake_dqbuf_delay_us)
        usleep(fake_dqbuf_delay_us);
    if ((uint32_t)request == 0xc0445611u && fake_stock_dq) {
        int waited, ready = 0;

        /* sleep until a buffer is queued (the test bounds it: 4 s) */
        for (waited = 0; waited < 4000 && !ready; waited++) {
            pthread_mutex_lock(&fake_lock);
            ready = fd < 0 || fd >= FAKE_FDS || !fake[fd].open ||
                    !fake[fd].streaming ||
                    fake_can_complete(&fake[fd]);
            pthread_mutex_unlock(&fake_lock);
            if (!ready)
                usleep(1000);
        }
    }
#if defined(PLATFORM_T20)
    /* #896: VIDIOC_DEFAULT_CMD_LISTEN_BUF (tx-isp-t10/t20
     * frame_channel_listen_buffer): -EPERM unless streaming, else sleep
     * until a frame can be dequeued. STREAMOFF does not end the wait (no
     * complete() there); a signal would: EINTR after the test's 4 s bound. */
    if ((uint32_t)request == 0x400456bfu) {
        int waited, ready = 0, run;

        pthread_mutex_lock(&fake_lock);
        run = fd >= 0 && fd < FAKE_FDS && fake[fd].open && fake[fd].streaming;
        if (run)
            fake_listens++;
        pthread_mutex_unlock(&fake_lock);
        if (!run)
            return fake_fail(EPERM);
        for (waited = 0; waited < 4000 && !ready; waited++) {
            pthread_mutex_lock(&fake_lock);
            ready = fake[fd].open && fake[fd].streaming &&
                    fake_frame_budget != 0 && fake_can_complete(&fake[fd]);
            pthread_mutex_unlock(&fake_lock);
            if (!ready)
                usleep(1000);
        }
        if (!ready) {
            fake_listen_eintr++;
            return fake_fail(EINTR);
        }
        if (words)
            words[0] = 1;
        return 0;
    }
#endif
    pthread_mutex_lock(&fake_lock);
    if (fd < 0 || fd >= FAKE_FDS || !fake[fd].open) {
        fake_bad_ioctl++;
        pthread_mutex_unlock(&fake_lock);
        return fake_fail(EBADF);
    }
    c = &fake[fd];
#if !defined(PLATFORM_T20) && (defined(PLATFORM_T21) || defined(PLATFORM_T23))
    /* #2314: a format block sent while streaming (SetChnAttr live update:
     * T21 0xc04c56d6, T23 SET_FMT 0xc07056c3) */
    if (c->streaming && ((uint32_t)request == 0xc04c56d6u ||
                         (uint32_t)request == 0xc07056c3u)) {
        memcpy(fake_live_fmt, arg, ((uint32_t)request >> 16 & 0x3fff));
        fake_live_req = (uint32_t)request;
        fake_live_n++;
    }
#else
    /* #2314: T10/T20/T30/T31: any set-up ioctl of a streaming channel */
    if (c->streaming && (uint32_t)request != 0xc044560fu &&
        (uint32_t)request != 0xc0445611u && (uint32_t)request != 0x800456c6u) {
        fake_live_req = (uint32_t)request;
        fake_live_n++;
    }
#endif
    switch ((uint32_t)request) {
    case 0xc0145608u:                           /* REQBUFS */
        if (fake_inject == INJ_REQBUFS) {
            ret = fake_fail(ENOMEM);
            break;
        }
        if (words[0] > FAKE_BUFS)
            words[0] = FAKE_BUFS;
        c->reqbufs = words[0];
        c->banks = 0;
        c->queued = 0;
        memset(c->idx_addr, 0, sizeof(c->idx_addr));
        break;
    case 0x800456c5u:                           /* SET_DEPTH */
        if (fake_inject == INJ_SET_DEPTH)
            ret = fake_fail(EINVAL);
        else
            c->banks = words[0];
        break;
    case 0x80045612u:                           /* STREAMON */
        if (fake_inject == INJ_STREAM_ON)
            ret = fake_fail(EIO);
        else
            c->streaming = 1;
        break;
    case 0x80045613u:                           /* STREAMOFF */
        c->streaming = 0;
        c->queued = 0;
        fake_streamoffs++;
        break;
    case 0xc044560fu: {                         /* QBUF */
        uint32_t index = words[0];
        uint32_t addr = words[0x34 / 4];
        uint32_t length = words[0x38 / 4];
        int i;

        if (fake_qbuf_fail_n > 0 && index < c->reqbufs) {
            fake_qbuf_fail_n--;
            fake_qbuf_fail_idx = (int)index;
            ret = fake_fail(fake_qbuf_fail_err);
            break;
        }
        if (fake_inject == INJ_QBUF_ALL || index >= c->reqbufs) {
            ret = fake_fail(EINVAL);
            break;
        }
        for (i = 0; i < c->queued; i++)
            if (c->queue[i] == (int)index)
                break;
        if (i < c->queued) {
            ret = fake_fail(EBUSY);
            break;
        }
        if (!dma_contains(addr, length))
            fake_qbuf_freed++;
        /* the driver gets the same buffer per index (a rotate spare must
         * never be queued) */
        if (c->idx_addr[index] && c->idx_addr[index] != addr)
            fake_qbuf_moved++;
        c->idx_addr[index] = addr;
        c->queue_addr[c->queued] = addr;
        c->queue[c->queued++] = (int)index;
        if ((int)index == fake_qbuf_fail_idx)
        {
            fake_qbuf_requeued++;
            fake_qbuf_requeued_here++;
        }
        break;
    }
    case 0xc0445611u:                           /* DQBUF */
        if (!c->streaming) {
            /* vb2 (T20/T21): EINVAL; open tx-isp T23: EPIPE */
#if defined(PLATFORM_T23)
            ret = fake_fail(EPIPE);
#else
            ret = fake_fail(EINVAL);
#endif
        } else if (!c->queued || fake_frame_budget == 0 ||
                   !fake_can_complete(c)) {
            ret = fake_fail(EAGAIN);
        } else {
            uint64_t ts_us;

            if (fake_frame_budget > 0)
                fake_frame_budget--;
            ts_us = 40000ull * ++fake_frames_done;
            if (fake_no_stamp)
                ts_us = 0;
            fake_done_ms[fake_frames_done % 256] = now_ms();
            words[0] = (uint32_t)c->queue[0];
            words[0x14 / 4] = (uint32_t)(ts_us / 1000000u);
            words[0x18 / 4] = (uint32_t)(ts_us % 1000000u);
            memmove(&c->queue[0], &c->queue[1],
                    (size_t)(c->queued - 1) * sizeof(c->queue[0]));
            memmove(&c->queue_addr[0], &c->queue_addr[1],
                    (size_t)(c->queued - 1) * sizeof(c->queue_addr[0]));
            c->queued--;
        }
        break;
#if defined(PLATFORM_T31) || defined(PLATFORM_T23)
    case 0xc07056c3u:                           /* SET_FMT, 0x70 bytes */
        if (fake_inject == INJ_SET_FMT) {
            ret = fake_fail(EINVAL);
            break;
        }
        memcpy(fake_fmt70, arg, sizeof(fake_fmt70));
        break;
#endif
#if defined(PLATFORM_T30)
    case 0xc05c56c3u:                           /* SET_FMT, 0x5c bytes */
        if (fake_inject == INJ_SET_FMT) {
            ret = fake_fail(EINVAL);
            break;
        }
        memcpy(fake_fmt_set, arg, sizeof(fake_fmt_set));
        fake_fmt_sets++;
        break;
    case 0x405c56c4u:                           /* GET_FMT, 0x5c bytes */
        fake_fmt_gets++;
        break;
#endif
    default:
        /* format, crop and scaler ioctls */
#if defined(PLATFORM_T30)
        if ((request & 0xffffu) == 0x56c3u || (request & 0xffffu) == 0x56c4u)
            fake_fmt_wrong++;
#endif
#if defined(PLATFORM_T20)
        if (((request >> 16) & 0x3fffu) == sizeof(fake_fmt_t20) &&
            (request & 0xffffu) == 0x5605u)             /* VIDIOC_S_FMT */
            memcpy(fake_fmt_t20, arg, sizeof(fake_fmt_t20));
        if (request == 0x800456c4u)                     /* SET_SCALER */
            memcpy(fake_scaler_t20, arg, sizeof(fake_scaler_t20));
        if ((uint32_t)request == 0xc02c563au) { /* CROPCAP: the sensor */
            words[1] = words[2] = 0;
            words[3] = 1920;
            words[4] = 1080;
        }
        if ((uint32_t)request == 0x8014563cu)   /* S_CROP */
            memcpy(fake_crop_t20, arg, sizeof(fake_crop_t20));
#endif
        if (fake_inject == INJ_SET_FMT)
            ret = fake_fail(EINVAL);
        break;
    }
    pthread_mutex_unlock(&fake_lock);
    return ret;
}

/* Readable when a buffer can be dequeued; a stopped stream reports an
 * error (readable), as vb2's poll does. Otherwise wait like a real select,
 * in short steps, up to its timeout. */
int __wrap_select(int n, fd_set *r, fd_set *w, fd_set *e, struct timeval *tv)
{
    long left_us = tv ? tv->tv_sec * 1000000L + tv->tv_usec : 1000000L;
    int fd;

    (void)w;
    (void)e;
    if (n > FD_SETSIZE) {
        __atomic_add_fetch(&fake_select_big, 1, __ATOMIC_RELAXED);
        usleep(1000);
        return 0;
    }
    if (fake_stock_dq) {
        usleep(200);
        return 1;               /* always ready, as a device without poll */
    }
    for (;;) {
        int ready = 0;

        pthread_mutex_lock(&fake_lock);
        for (fd = 0; fd < n && fd < FAKE_FDS; fd++)
            if (r && FD_ISSET(fd, r) &&
                (!fake[fd].open || !fake[fd].streaming ||
                 (fake_can_complete(&fake[fd]) && fake_frame_budget != 0)))
                ready = 1;
        pthread_mutex_unlock(&fake_lock);
        if (ready)
            return 1;
        if (left_us <= 0) {
            if (r)
                FD_ZERO(r);
            return 0;
        }
        sleep_ms(1);
        left_us -= 1000;
    }
}

int __real_poll(struct pollfd *p, nfds_t n, int timeout);
int __wrap_poll(struct pollfd *p, nfds_t n, int timeout)
{
    int fd = p->fd;

    if (n != 1)
        return __real_poll(p, n, timeout);
    p->revents = 0;
    if (fake_stock_dq) {
        usleep(200);
        p->revents = p->events; /* always ready, as a device without poll */
        return 1;
    }
    for (;;) {
        int open_fd, ready;

        pthread_mutex_lock(&fake_lock);
        open_fd = fd >= 0 && fd < FAKE_FDS && fake[fd].open;
        ready = open_fd && fake[fd].streaming ?
            (fake_can_complete(&fake[fd]) && fake_frame_budget != 0 ? POLLIN : 0) :
            open_fd ? POLLERR : POLLNVAL;
        pthread_mutex_unlock(&fake_lock);
        if (ready) {
            p->revents = (short)ready;
            return 1;
        }
        if (timeout <= 0)
            return 0;
        sleep_ms(1);
        timeout--;
    }
}

/* ------------------------------------- stubs for the rest of libimp -- */

uint32_t _gp;
struct FrameSourceState *gFrameSource;
Module *g_modules[6][6];

int IMP_Log_Get_Option(void) { return 0; }
int imp_log_fun(int level, int option, int type, ...)
{
    (void)level; (void)option; (void)type;
    return 0;
}
void *alloc_device(const char *name, size_t size)
{
    (void)name;
    return calloc(1, size);
}
void free_device(void *dev) { free(dev); }
int is_has_simd128(void) { return 0; }
int get_cpu_id(void) { return 0; }
int ISP_EnsureLinkStreamOn(int sensor) { (void)sensor; return 0; }
int IMP_FrameSource_GetPool(int chn) { (void)chn; return -1; }
static int64_t clock_frozen = -1, clock_back;   /* us, #2651 */
int64_t IMP_System_GetTimeStamp(void)
{
    int64_t t = __atomic_load_n(&clock_frozen, __ATOMIC_SEQ_CST);

    if (t < 0)
        t = (int64_t)now_ms() * 1000;
    return t - __atomic_load_n(&clock_back, __ATOMIC_SEQ_CST);
}
int64_t OpenIMP_P0_NormalizeMonotonicTimeStamp(uint64_t t) { return (int64_t)t; }
void *VBMGetInstance(void) { return NULL; }
int VBMDumpPoolInfo(void) { return 0; }
int DMA_RmemStats(size_t *used, size_t *size, size_t *largest_free)
{
    (void)used; (void)size; (void)largest_free;
    return -1;
}
void DMA_LogRmem(const char *reason) { (void)reason; }
void DMA_RmemStreamStarted(void) {}
static int dma_flushes;
int DMA_RmemFlushCache(void *virt_addr, uint32_t size, int dir)
{
    (void)virt_addr; (void)size; (void)dir;
    __atomic_add_fetch(&dma_flushes, 1, __ATOMIC_RELAXED);
    return 0;
}
int remove_observer_from_module(void *src, void *dst)
{
    (void)src; (void)dst;
    return 0;
}
#if defined(PLATFORM_T23)
int openimp_t23_persist_enabled(void) { return 0; }
void openimp_t23_persist_write(const char *buffer, size_t size)
{
    (void)buffer; (void)size;
}
#endif

/* create_group publishes the channel's module in g_modules[0][chn]; the
 * byte offsets FrameSource writes are those of the 32-bit layout, so the
 * module is just a large zeroed block. */
Subject *create_group(int32_t dev, int32_t chn, char *name, void *cb)
{
    Subject *s = calloc(1, 0x40);

    (void)name; (void)cb;
    if (!s)
        abort();
    if (dev != 0 || chn < 0 || chn >= 6) {
        CHECK(0, "create_group(%d, %d)", dev, chn);
        free(s);
        return NULL;
    }
    g_modules[0][chn] = calloc(1, 0x400);
    *(void **)((char *)s + 0x20) = g_modules[0][chn];
    return s;
}

int32_t destroy_group(Subject *s, int32_t dev)
{
    Module *m = *(Module **)((char *)s + 0x20);
    int i;

    (void)dev;
    for (i = 0; i < 6; i++)
        if (g_modules[0][i] == m)
            g_modules[0][i] = NULL;
    free(m);
    free(s);
    return 0;
}

/* The capture worker hands every frame to the bound consumers. The test
 * consumer may hold a lock and sleep with it, as an encoder does. */
static pthread_mutex_t consumer_lock = PTHREAD_MUTEX_INITIALIZER;
static int consumer_hold_ms;
static int consumer_frames;
/* size of the last frame record the consumers saw (0x08/0x0c) */
static uint32_t consumer_width, consumer_height;
/* frames whose record pointed at a buffer that is not a queued capture
 * buffer (a rotate spare) */
static int consumer_spare_frames;

static int is_capture_buffer(uint32_t addr)
{
    int fd, i, hit = 0;

    pthread_mutex_lock(&fake_lock);
    for (fd = 0; fd < FAKE_FDS && !hit; fd++)
        if (fake[fd].open)
            for (i = 0; i < FAKE_BUFS; i++)
                if (fake[fd].idx_addr[i] == addr)
                    hit = 1;
    pthread_mutex_unlock(&fake_lock);
    return hit;
}

int32_t notify_observers(Module *module, void *frame)
{
    (void)module;
    if (frame) {
        uint32_t w, h;

        uint32_t virt, phys;

        memcpy(&w, (const uint8_t *)frame + 0x08, 4);
        memcpy(&h, (const uint8_t *)frame + 0x0c, 4);
        memcpy(&phys, (const uint8_t *)frame + 0x18, 4);
        memcpy(&virt, (const uint8_t *)frame + 0x1c, 4);
        if (phys == virt && !is_capture_buffer(phys))
            __atomic_add_fetch(&consumer_spare_frames, 1, __ATOMIC_RELAXED);
        __atomic_store_n(&consumer_width, w, __ATOMIC_RELAXED);
        __atomic_store_n(&consumer_height, h, __ATOMIC_RELAXED);
    }
    __atomic_add_fetch(&consumer_frames, 1, __ATOMIC_RELAXED);
    if (consumer_hold_ms) {
        pthread_mutex_lock(&consumer_lock);
        usleep((useconds_t)consumer_hold_ms * 1000u);  /* cancellation point */
        pthread_mutex_unlock(&consumer_lock);
    }
    return 0;
}

int IMP_FrameSource_SetFrameDepthCopyType(int chn, int no_copy);

/* ---------------------------------------------------------- tests -- */

static IMPFSChnAttr attr_for(int w, int h, int vbs)
{
    IMPFSChnAttr a;

    memset(&a, 0, sizeof(a));
    a.picWidth = w;
    a.picHeight = h;
    a.pixFmt = PIX_FMT_NV12;
    a.outFrmRateNum = 25;
    a.outFrmRateDen = 1;
    a.nrVBs = vbs;
    a.type = FS_PHY_CHANNEL;
    return a;
}

static int fake_streaming_count(void)
{
    int fd, n = 0;

    pthread_mutex_lock(&fake_lock);
    for (fd = 0; fd < FAKE_FDS; fd++)
        n += fake[fd].open && fake[fd].streaming;
    pthread_mutex_unlock(&fake_lock);
    return n;
}

extern unsigned int OpenIMP_FS_DebugState(void);
#if defined(PLATFORM_T20) || defined(PLATFORM_T30)
extern int OpenIMP_FrameSource_DebugBuffers(int chn, int out[4]);
#endif
extern const char *OpenIMP_FS_DebugHolder(void);
extern unsigned int OpenIMP_FS_DebugLockOwner(void);

static void check_clean(const char *what)
{
    /* no stop in progress and nobody holds the FrameSource lock (#198) */
    CHECK((OpenIMP_FS_DebugState() & 0x0f0f0f0fu) == 0,
          "%s: DisableChn stage state 0x%x", what, OpenIMP_FS_DebugState());
    CHECK(OpenIMP_FS_DebugHolder() == NULL, "%s: g_fs_lock held by %s", what,
          OpenIMP_FS_DebugHolder() ? OpenIMP_FS_DebugHolder() : "-");
    CHECK(OpenIMP_FS_DebugLockOwner() == 0, "%s: g_fs_lock owner tid %u left set", what, OpenIMP_FS_DebugLockOwner());
    CHECK(fake_open_count == 0, "%s: %d frame-channel fds left open", what,
          fake_open_count);
    CHECK(dma_count() == 0, "%s: %d DMA buffers left allocated", what,
          dma_count());
    CHECK(fake_bad_ioctl == 0, "%s: %d ioctls on a closed fd", what,
          fake_bad_ioctl);
    CHECK(fake_qbuf_freed == 0, "%s: %d QBUFs of freed memory", what,
          fake_qbuf_freed);
    CHECK(fake_qbuf_moved == 0, "%s: %d QBUFs of an index with another buffer",
          what, fake_qbuf_moved);
    CHECK(fake_closed_streaming == 0, "%s: %d fds closed while streaming",
          what, fake_closed_streaming);
    CHECK(dma_bad_free == 0, "%s: %d frees of unknown DMA", what,
          dma_bad_free);
}

/* create / enable / disable / destroy, many times, two channels */
int VBMGetFrame(int chn, void **frame);
int VBMReleaseFrame(int chn, void *frame);

static void test_cycles(void)
{
    IMPFSChnAttr main_attr = attr_for(1920, 1080, 2);
    IMPFSChnAttr sub_attr = attr_for(640, 360, 2);
    int i;

    for (i = 0; i < 40; i++) {
        CHECK(IMP_FrameSource_CreateChn(0, &main_attr) == 0, "create 0");
        CHECK(IMP_FrameSource_CreateChn(1, &sub_attr) == 0, "create 1");
        CHECK(IMP_FrameSource_EnableChn(0) == 0, "enable 0 (cycle %d)", i);
        CHECK(IMP_FrameSource_EnableChn(1) == 0, "enable 1 (cycle %d)", i);
        CHECK(fake_streaming_count() == 2, "both channels stream");
        sleep_ms(3);
        CHECK(IMP_FrameSource_DisableChn(1) == 0, "disable 1");
        CHECK(IMP_FrameSource_DisableChn(0) == 0, "disable 0");
        CHECK(IMP_FrameSource_DestroyChn(1) == 0, "destroy 1");
        CHECK(IMP_FrameSource_DestroyChn(0) == 0, "destroy 0");
    }
    check_clean("cycles");
}

/* The single live DMA buffer (address and size), 0 if there is not
 * exactly one. */
static uint32_t dma_only(uint32_t *size)
{
    uint32_t addr = 0;
    int i, n = 0;

    pthread_mutex_lock(&dma_lock);
    for (i = 0; i < FAKE_DMA_MAX; i++)
        if (dma_live[i].addr) {
            addr = dma_live[i].addr;
            *size = dma_live[i].size;
            n++;
        }
    pthread_mutex_unlock(&dma_lock);
    return n == 1 ? addr : 0;
}

/* T21/T20/T23 keep a disabled channel's pool memory for its next pool of the
 * same size (rmem fragmentation on timps' idle/re-enable cycles); a pool of
 * another size and DestroyChn free it.  Other SoCs free it at once. */
static void test_park(void)
{
    IMPFSChnAttr main_attr = attr_for(1920, 1080, 2);
    IMPFSChnAttr small_attr = attr_for(640, 360, 2);
    uint32_t addr, size = 0, size2 = 0;
    int i;

    CHECK(IMP_FrameSource_CreateChn(0, &main_attr) == 0, "create");
    CHECK(IMP_FrameSource_EnableChn(0) == 0, "enable");
    addr = dma_only(&size);
    CHECK(addr != 0, "one pool buffer while enabled (%d)", dma_count());
    for (i = 0; i < 5; i++) {
        CHECK(IMP_FrameSource_DisableChn(0) == 0, "disable (cycle %d)", i);
#if defined(PLATFORM_T21) || defined(PLATFORM_T23)
        CHECK(dma_only(&size2) == addr && size2 == size,
              "disabled: pool block parked (cycle %d)", i);
#else
        CHECK(dma_count() == 0, "disabled: pool freed (cycle %d)", i);
#endif
        CHECK(IMP_FrameSource_EnableChn(0) == 0, "re-enable (cycle %d)", i);
#if defined(PLATFORM_T21) || defined(PLATFORM_T23)
        CHECK(dma_only(&size2) == addr && size2 == size,
              "re-enable reuses the parked block (cycle %d)", i);
#else
        CHECK(dma_count() == 1, "re-enabled: one pool (cycle %d)", i);
#endif
    }
    /* another size while disabled: the parked block goes, a new one comes */
    CHECK(IMP_FrameSource_DisableChn(0) == 0, "disable");
    CHECK(IMP_FrameSource_SetChnAttr(0, &small_attr) == 0, "set small attr");
    CHECK(IMP_FrameSource_EnableChn(0) == 0, "enable small");
    CHECK(dma_only(&size2) != 0 && size2 < size,
          "small pool: one buffer of %u bytes (was %u)", size2, size);
    CHECK(IMP_FrameSource_DisableChn(0) == 0, "disable small");
    CHECK(IMP_FrameSource_DestroyChn(0) == 0, "destroy");
    check_clean("park");
}

/* A failure in any EnableChn step leaves the channel created, nothing
 * open or allocated, and the next EnableChn works. */
static void test_enable_failures(void)
{
    static const struct { int inject; const char *name; } steps[] = {
        { INJ_SET_FMT, "set-format" },
        { INJ_REQBUFS, "reqbufs" },
#if !defined(PLATFORM_T21)
        { INJ_SET_DEPTH, "set-depth" },
#endif
        { INJ_STREAM_ON, "stream-on" },
        { INJ_QBUF_ALL, "qbuf (channel 0 with nothing queued)" },
        { INJ_DMA, "pool allocation" },
    };
    IMPFSChnAttr a = attr_for(640, 360, 2);
    size_t i;

    for (i = 0; i < sizeof(steps) / sizeof(steps[0]); i++) {
        IMPFSChannelState state = (IMPFSChannelState)-1;

        CHECK(IMP_FrameSource_CreateChn(0, &a) == 0, "create");
        if (steps[i].inject == INJ_DMA)
            dma_fail = 1;
        else
            fake_inject = steps[i].inject;
        CHECK(IMP_FrameSource_EnableChn(0) != 0, "enable with %s failure",
              steps[i].name);
        fake_inject = INJ_NONE;
        dma_fail = 0;
        IMP_FrameSource_ChnStatQuery(0, &state);
        CHECK(state == 1, "%s failure: state %d, want 1", steps[i].name,
              state);
        CHECK(fake_open_count == 0 && dma_count() == 0,
              "%s failure leaks %d fds, %d DMA buffers", steps[i].name,
              fake_open_count, dma_count());
        CHECK(IMP_FrameSource_EnableChn(0) == 0, "enable after %s failure",
              steps[i].name);
        CHECK(IMP_FrameSource_DisableChn(0) == 0, "disable");
        CHECK(IMP_FrameSource_DestroyChn(0) == 0, "destroy");
    }
    check_clean("enable failures");
}

/* CreateChn on a channel that is enabled must not lose its fd: the
 * following DisableChn has to stop the stream and close it before the pool
 * memory goes back. */
static void test_create_while_enabled(void)
{
    IMPFSChnAttr a = attr_for(640, 360, 2);

    CHECK(IMP_FrameSource_CreateChn(0, &a) == 0, "create");
    CHECK(IMP_FrameSource_EnableChn(0) == 0, "enable");
    (void)IMP_FrameSource_CreateChn(0, &a);
    CHECK(IMP_FrameSource_DisableChn(0) == 0, "disable");
    CHECK(fake_streaming_count() == 0, "stream still on after DisableChn");
    CHECK(fake_open_count == 0, "fd still open after DisableChn");
    CHECK(IMP_FrameSource_DestroyChn(0) == 0, "destroy");
    /* clean up behind a failure so the next tests start from scratch */
    pthread_mutex_lock(&fake_lock);
    for (int fd = 0; fd < FAKE_FDS; fd++)
        fake[fd].streaming = 0;
    fake_closed_streaming = 0;
    pthread_mutex_unlock(&fake_lock);
}

/* Out-of-range channel numbers are refused, not used as an index. */
static void test_bad_channels(void)
{
    IMPFSChnAttr a = attr_for(640, 360, 2), out;
    int depth = 0;

    CHECK(IMP_FrameSource_CreateChn(0, &a) == 0, "create");
    CHECK(IMP_FrameSource_CreateChn(-1, &a) != 0, "create -1");
    CHECK(IMP_FrameSource_DestroyChn(-1) != 0, "destroy -1");
    CHECK(IMP_FrameSource_SetChnAttr(-1, &a) != 0, "set attr -1");
    CHECK(IMP_FrameSource_GetChnAttr(-1, &out) != 0, "get attr -1");
    CHECK(IMP_FrameSource_SetFrameDepth(-1, 2) != 0, "set depth -1");
    CHECK(IMP_FrameSource_GetFrameDepth(-1, &depth) != 0, "get depth -1");
    CHECK(IMP_FrameSource_SetFrameDepthCopyType(-1, 1) != 0, "copy type -1");
    CHECK(IMP_FrameSource_DestroyChn(0) == 0, "destroy");
    /* as the vendor: no channel there, nothing to do */
    CHECK(IMP_FrameSource_DestroyChn(0) == 0, "destroy twice");
    CHECK(IMP_FrameSource_DestroyChn(3) == 0, "destroy never created");
#if defined(PLATFORM_T20)
    /* #2338 F-03: T10 / T20 3.12.0 has channels 0..3 (CreateChn sltiu 4) */
    CHECK(IMP_FrameSource_CreateChn(4, &a) != 0, "T20: create 4");
    CHECK(IMP_FrameSource_SetChnAttr(4, &a) != 0, "T20: set attr 4");
#else
    CHECK(IMP_FrameSource_CreateChn(4, &a) == 0, "create 4");
    CHECK(IMP_FrameSource_DestroyChn(4) == 0, "destroy 4");
#endif
}

/* #2338 F-10: CreateChn of a channel that exists returns 0 and changes
 * nothing (vendor T20 3.12.0 0x65f8c, T31 1.1.6 0x9e19c): GetChnAttr and the
 * running channel keep the first size. */
static void test_create_twice(void)
{
    IMPFSChnAttr a = attr_for(640, 368, 2), b = attr_for(320, 192, 2), out;
    void *f = NULL;
    IMPFrameInfo *info;

    CHECK(IMP_FrameSource_CreateChn(0, &a) == 0, "twice: create");
    CHECK(IMP_FrameSource_CreateChn(0, &b) == 0, "twice: create again");
    CHECK(IMP_FrameSource_GetChnAttr(0, &out) == 0 && out.picWidth == 640 &&
          out.picHeight == 368, "twice: GetChnAttr %dx%d", out.picWidth, out.picHeight);
    CHECK(IMP_FrameSource_EnableChn(0) == 0, "twice: enable");
    for (int i = 0; i < 2000 && VBMGetFrame(0, &f) != 0; i++)
        sleep_ms(1);
    info = f;
    CHECK(info != NULL && info->width == 640 && info->height == 368,
          "twice: the channel runs with %ux%u", info ? info->width : 0,
          info ? info->height : 0);
    if (f)
        CHECK(VBMReleaseFrame(0, f) == 0, "twice: release");
    CHECK(IMP_FrameSource_DisableChn(0) == 0, "twice: disable");
    CHECK(IMP_FrameSource_DestroyChn(0) == 0, "twice: destroy");
    check_clean("create twice");
}

/* #2338 F-06: a frame channel fd above FD_SETSIZE (a process with more than
 * 1024 descriptors): FD_SET wrote behind the set on the thread stack. */
static void test_high_fd(void)
{
    IMPFSChnAttr a = attr_for(640, 368, 2);
    struct rlimit rl;
    void *f = NULL;

    if (getrlimit(RLIMIT_NOFILE, &rl) != 0 || rl.rlim_max < FAKE_FDS) {
        fprintf(report, "high fd: skipped (descriptor limit)\n");
        return;
    }
    if (rl.rlim_cur < FAKE_FDS) {
        rl.rlim_cur = FAKE_FDS;
        CHECK(setrlimit(RLIMIT_NOFILE, &rl) == 0, "high fd: setrlimit");
    }
    fake_high_fd = 1500;
    __atomic_store_n(&fake_select_big, 0, __ATOMIC_RELAXED);
    CHECK(IMP_FrameSource_CreateChn(0, &a) == 0, "high fd: create");
    CHECK(IMP_FrameSource_EnableChn(0) == 0, "high fd: enable");
    for (int i = 0; i < 2000 && VBMGetFrame(0, &f) != 0; i++)
        sleep_ms(1);
    if (f)
        CHECK(VBMReleaseFrame(0, f) == 0, "high fd: release");
    CHECK(f != NULL, "high fd: no frame");
    CHECK(__atomic_load_n(&fake_select_big, __ATOMIC_RELAXED) == 0,
          "high fd: select() with fd >= FD_SETSIZE");
    CHECK(IMP_FrameSource_DisableChn(0) == 0, "high fd: disable");
    CHECK(IMP_FrameSource_DestroyChn(0) == 0, "high fd: destroy");
    fake_high_fd = 0;
    check_clean("high fd");
}

/* A frame a consumer still holds when the channel is disabled (and the
 * channel enabled again) is refused on release instead of being looked up
 * in freed memory. */
static void test_stale_release(void)
{
    IMPFSChnAttr a = attr_for(640, 360, 2);
    IMPFrameInfo *frame = NULL;
    uint64_t deadline;

    CHECK(IMP_FrameSource_CreateChn(0, &a) == 0, "create");
    CHECK(IMP_FrameSource_EnableChn(0) == 0, "enable");
    deadline = now_ms() + 2000u;
    while (now_ms() < deadline &&
           (IMP_FrameSource_GetFrame(0, &frame) != 0 || !frame))
        sleep_ms(1);
    CHECK(frame != NULL, "no frame captured");
    CHECK(IMP_FrameSource_DisableChn(0) == 0, "disable");
    CHECK(IMP_FrameSource_EnableChn(0) == 0, "enable again");
    if (frame)
        CHECK(IMP_FrameSource_ReleaseFrame(0, frame) != 0,
              "release of a frame from the previous pool accepted");
    CHECK(IMP_FrameSource_DisableChn(0) == 0, "disable");
    CHECK(IMP_FrameSource_DestroyChn(0) == 0, "destroy");
    check_clean("stale release");
}

/* #2312: a failed QBUF in ReleaseFrame must neither hand the old picture
 * out again nor lose the buffer: EINTR is retried at once, any other error
 * keeps the buffer out of the ready queue until VBMFeedDriver queues it. */
static __attribute__((unused)) int fake_queued_total(void)
{
    int fd, n = 0;

    pthread_mutex_lock(&fake_lock);
    for (fd = 0; fd < FAKE_FDS; fd++)
        if (fake[fd].open && fake[fd].streaming)
            n += fake[fd].queued;
    pthread_mutex_unlock(&fake_lock);
    return n;
}

static void qbuf_fail_case(int err, int fails, const char *what)
{
    IMPFSChnAttr a = attr_for(640, 360, 3);
    IMPFrameInfo *fi = NULL;
    int64_t last_ts;
    int i, got = 0, stale = 0, dbg[4], q;
    uint64_t deadline;

    fake_qbuf_fail_idx = -1;
    fake_qbuf_requeued = 0;
    CHECK(IMP_FrameSource_CreateChn(0, &a) == 0, "%s: create", what);
    CHECK(IMP_FrameSource_EnableChn(0) == 0, "%s: enable", what);
    CHECK(IMP_FrameSource_GetFrame(0, &fi) == 0 && fi, "%s: GetFrame", what);
    if (!fi)
        goto out;
    last_ts = fi->timeStamp;
    pthread_mutex_lock(&fake_lock);
    fake_qbuf_fail_err = err;
    fake_qbuf_fail_n = fails;
    pthread_mutex_unlock(&fake_lock);
    /* count only what this thread queues: the capture thread may take and
     * queue the buffer many times before the check runs (#2651) */
    fake_qbuf_requeued_here = 0;
    IMP_FrameSource_ReleaseFrame(0, fi);
    CHECK(fake_qbuf_fail_n == 0, "%s: release did not QBUF", what);
    if (err == EINTR)
        CHECK(fake_qbuf_requeued_here == 1, "%s: EINTR not retried in the release (%d)",
              what, fake_qbuf_requeued_here);
    /* 60 s stall deadline (#2416): a starved test (nice 19 on busy CPUs)
     * gets only a few frames in a fixed 3 s window; the checks are unchanged */
    deadline = now_ms() + 60000u;
    while (got < 12 && now_ms() < deadline) {
        fi = NULL;
        if (IMP_FrameSource_GetFrame(0, &fi) != 0 || !fi)
            continue;
        got++;
        if (fi->timeStamp <= last_ts) {
            stale++;
            /* #2651: name the frame, the cause of the one seen is open */
            fprintf(report, "%s: stale frame %d: idx %d ts %lld last %lld now %llu ms\n",
                   what, got, fi->index, (long long)fi->timeStamp,
                   (long long)last_ts, (unsigned long long)now_ms());
        }
        last_ts = fi->timeStamp;
        IMP_FrameSource_ReleaseFrame(0, fi);
    }
    CHECK(got == 12, "%s: only %d frames after the failed QBUF", what, got);
    CHECK(stale == 0, "%s: %d stale frames handed out again", what, stale);
    CHECK(fake_qbuf_requeued >= 1, "%s: failed buffer never queued again", what);
#if defined(PLATFORM_T20) || defined(PLATFORM_T30)
    /* no frame completes now: every buffer is in the driver or in userspace */
    fake_frame_budget = 0;
    sleep_ms(100);
    deadline = now_ms() + 60000u;   /* poll until settled (#2416), was 20 x 10 ms */
    for (i = 0;; i++) {
        q = fake_queued_total();
        if (OpenIMP_FrameSource_DebugBuffers(0, dbg) == 0 &&
            q + dbg[2] == dbg[0])
            break;
        if (now_ms() >= deadline) {
            i = -1;
            break;
        }
        sleep_ms(10);
    }
    CHECK(i >= 0, "%s: buffer lost: driver %d + userspace %d != %d", what,
          q, dbg[2], dbg[0]);
    fake_frame_budget = -1;
#else
    (void)i; (void)q; (void)dbg;
#endif
out:
    fake_qbuf_fail_n = 0;
    fake_qbuf_fail_idx = -1;
    CHECK(IMP_FrameSource_DisableChn(0) == 0, "%s: disable", what);
    CHECK(IMP_FrameSource_DestroyChn(0) == 0, "%s: destroy", what);
    check_clean(what);
}

static void test_qbuf_fail(void)
{
    qbuf_fail_case(EINTR, 1, "qbuf EINTR");
    qbuf_fail_case(EBUSY, 1, "qbuf EBUSY");
}

static __attribute__((unused)) unsigned int frames_done(void)
{
    unsigned int n;

    pthread_mutex_lock(&fake_lock);
    n = fake_frames_done;
    pthread_mutex_unlock(&fake_lock);
    return n;
}

#if defined(PLATFORM_T31)
/* One frame, given back at once; its stamp, or -1 after 60 s. A single
 * GetFrame can miss for 2 s here: the fake driver has no frame rate, and the
 * capture thread takes a ready frame back within a microsecond. */
static int64_t next_stamp(void)
{
    uint64_t deadline = now_ms() + 60000u;
    IMPFrameInfo *fi = NULL;
    int64_t ts;

    while (IMP_FrameSource_GetFrame(0, &fi) != 0 || !fi) {
        if (now_ms() >= deadline)
            return -1;
        fi = NULL;
    }
    ts = fi->timeStamp;
    IMP_FrameSource_ReleaseFrame(0, fi);
    return ts;
}

/* #2651: frames without a capture time get last + 1 us when they come faster
 * than the clock. That lead is no clock step: the stamps must keep rising.
 * The clock stands still and the frames are counted, so the load of the host
 * does not matter. A clock that really steps back restarts the stamps. */
static void test_ts_rebase(void)
{
    IMPFSChnAttr a = attr_for(640, 360, 3);
    int64_t last = -1, ts = -1, base;
    uint64_t deadline;
    unsigned int first;
    int i, back = 0;

    fake_no_stamp = 1;
    base = (int64_t)now_ms() * 1000;
    __atomic_store_n(&clock_frozen, base, __ATOMIC_SEQ_CST);
    CHECK(IMP_FrameSource_CreateChn(0, &a) == 0, "create");
    CHECK(IMP_FrameSource_EnableChn(0) == 0, "enable");
    first = frames_done();
    deadline = now_ms() + 300000u;   /* sanitizer builds */
    while (frames_done() - first < 1200000u &&
           now_ms() < deadline) {
        ts = next_stamp();
        if (ts < 0)
            continue;
        if (ts <= last && !back++)
            fprintf(report, "ts rebase: stamp %lld after %lld, clock %lld\n",
                    (long long)ts, (long long)last, (long long)base);
        last = ts;
    }
    CHECK(frames_done() - first >= 1200000u,
          "too few frames in 300 s");
    CHECK(back == 0, "%d stamps went back without a clock step", back);
    CHECK(last > base + 1000000, "no lead of 1 s reached: %lld us",
          (long long)(last - base));

    /* one step of 5 s, then three of 0.6 s (more than 1 s only together) */
    for (i = 0; i < 4; i++) {
        __atomic_add_fetch(&clock_back, i ? 600000 : 5000000, __ATOMIC_SEQ_CST);
        if (i == 1 || i == 2) {
            sleep_ms(20);           /* let the capture thread see each step */
            continue;
        }
        deadline = now_ms() + 60000u;
        do
            ts = next_stamp();
        while ((ts < 0 || ts >= last - 1000000) && now_ms() < deadline);
        CHECK(ts >= 0 && ts < last - 1000000,
              "clock step %d back not taken: stamp %lld, before %lld", i,
              (long long)ts, (long long)last);
        last = ts;
        for (back = 0; back < 50; back++) {
            ts = next_stamp();
            CHECK(ts > last, "after the restart: stamp %lld after %lld",
                  (long long)ts, (long long)last);
            last = ts;
        }
    }
    CHECK(IMP_FrameSource_DisableChn(0) == 0, "disable");
    CHECK(IMP_FrameSource_DestroyChn(0) == 0, "destroy");
    __atomic_store_n(&clock_back, 0, __ATOMIC_SEQ_CST);
    __atomic_store_n(&clock_frozen, -1, __ATOMIC_SEQ_CST);
    fake_no_stamp = 0;
    check_clean("ts rebase");
}
#endif

/* GetFrame waits for a frame (stock T20 3.12.0, T21 1.0.33, T30 1.0.5,
 * T31 1.1.6 and T23 1.3.0: up to 2 s on the depth list): the very first
 * call after EnableChn must return a frame without a retry loop. */
static void test_getframe_wait(void)
{
    IMPFSChnAttr a = attr_for(640, 360, 2);
    IMPFrameInfo *frame = NULL;

    CHECK(IMP_FrameSource_CreateChn(0, &a) == 0, "create");
    CHECK(IMP_FrameSource_EnableChn(0) == 0, "enable");
    CHECK(IMP_FrameSource_GetFrame(0, &frame) == 0 && frame != NULL,
          "first GetFrame after EnableChn waits for a frame");
    if (frame)
        CHECK(IMP_FrameSource_ReleaseFrame(0, frame) == 0, "release");
    CHECK(IMP_FrameSource_DisableChn(0) == 0, "disable");
    CHECK(IMP_FrameSource_GetFrame(0, &frame) != 0, "GetFrame on a stopped channel fails at once");
    CHECK(IMP_FrameSource_DestroyChn(0) == 0, "destroy");
    check_clean("getframe wait");
}

/* #202: IMP_FrameSource_GetFrame delivers compact NV12 (chroma at w*h, size
 * w*h*3/2, as the vendor libimp) for a height that is not a multiple of 16
 * on T30; the capture frame stays untouched, a height divisible by 16 and a
 * no-copy channel get the capture frame. Other SoCs keep the capture layout. */
static void check_compact_frame(int w, int h, int expect_compact)
{
    IMPFSChnAttr a = attr_for(w, h, 2);
    size_t luma = (size_t)w * h, gap = (size_t)w * ((h + 15) & ~15);
    size_t cmp_size = luma * 3 / 2, raw_size = gap * 3 / 2, i;
    uint8_t *cmp = malloc(raw_size);
    IMPFrameInfo *fi = NULL;
    uint32_t idx, got_size;
    uintptr_t got_virt;
    uint64_t deadline;

    dma_pattern = 1;
    CHECK(IMP_FrameSource_CreateChn(0, &a) == 0, "create");
    CHECK(IMP_FrameSource_EnableChn(0) == 0, "enable");
    dma_pattern = 0;
    CHECK(IMP_FrameSource_GetFrame(0, &fi) == 0 && fi != NULL,
          "%dx%d: GetFrame", w, h);
    if (!fi || !cmp)
        goto out;
    idx = (uint32_t)fi->index;
    got_size = fi->size;
    got_virt = (uintptr_t)fi->virAddr;
    memcpy(cmp, (void *)got_virt, got_size < raw_size ? got_size : raw_size);
    CHECK(IMP_FrameSource_ReleaseFrame(0, fi) == 0, "release compact");

    /* the same pool frame again, without the copy */
    CHECK(IMP_FrameSource_SetFrameDepthCopyType(0, 1) == 0, "no-copy type");
    fi = NULL;
    /* nothing fixes which buffer is ready next: a time limit, not a count (#2651) */
    deadline = now_ms() + 60000u;
    while (now_ms() < deadline) {
        CHECK(IMP_FrameSource_GetFrame(0, &fi) == 0 && fi != NULL,
              "raw GetFrame");
        if (!fi || (uint32_t)fi->index == idx)
            break;
        IMP_FrameSource_ReleaseFrame(0, fi);
        fi = NULL;
    }
    CHECK(fi != NULL, "%dx%d: frame %u not seen again", w, h, idx);
    if (!fi)
        goto out;
    CHECK(fi->size >= raw_size, "%dx%d: capture size %u < %zu", w, h, fi->size, raw_size);
    for (i = 0; i < raw_size; i++) {            /* capture frame untouched */
        if (((uint8_t *)(uintptr_t)fi->virAddr)[i] !=
            pattern_at((uintptr_t)fi->virAddr + i)) {
            CHECK(0, "%dx%d: capture frame changed at %zu", w, h, i);
            break;
        }
    }
    if (expect_compact) {
        const uint8_t *raw = (const uint8_t *)(uintptr_t)fi->virAddr;

        CHECK(got_size == cmp_size, "%dx%d: compact size %u != %zu", w, h, got_size, cmp_size);
        CHECK(got_virt != (uintptr_t)raw, "%dx%d: compact frame is the capture buffer", w, h);
        CHECK(memcmp(cmp, raw, luma) == 0, "%dx%d: luma differs", w, h);
        CHECK(memcmp(cmp + luma, raw + gap, luma / 2) == 0,
              "%dx%d: chroma is not the capture chroma (UV not at w*h)", w, h);
        CHECK(memcmp(cmp + luma, raw + luma, luma / 2) != 0,
              "%dx%d: test cannot tell the planes apart", w, h);
    } else {
        CHECK(got_size == fi->size && got_virt == (uintptr_t)fi->virAddr,
              "%dx%d: capture frame expected (size %u, virt %lx vs %lx)", w, h,
              got_size, (unsigned long)got_virt, (unsigned long)fi->virAddr);
    }
    CHECK(IMP_FrameSource_ReleaseFrame(0, fi) == 0, "release raw");
out:
    free(cmp);
    CHECK(IMP_FrameSource_SetFrameDepthCopyType(0, 0) == 0, "copy type back");
    CHECK(IMP_FrameSource_DisableChn(0) == 0, "disable");
    CHECK(IMP_FrameSource_DestroyChn(0) == 0, "destroy");
}

static void test_getframe_compact(void)
{
#if defined(PLATFORM_T30)
    const int on = 1;
#else
    const int on = 0;
#endif

    check_compact_frame(640, 360, on);          /* the T30 ch1 case */
    check_compact_frame(640, 368, 0);           /* multiple of 16: no copy */
    check_compact_frame(320, 180, on);
    check_clean("getframe compact");
}

/* An application thread pulls and releases frames while the channel is
 * enabled and disabled under it. */
static int puller_stop;
static unsigned int puller_frames;

static void *puller(void *arg)
{
    (void)arg;
    while (!__atomic_load_n(&puller_stop, __ATOMIC_RELAXED)) {
        IMPFrameInfo *frame = NULL;

        if (IMP_FrameSource_GetFrame(0, &frame) == 0 && frame) {
            __atomic_add_fetch(&puller_frames, 1u, __ATOMIC_RELAXED);
            IMP_FrameSource_ReleaseFrame(0, frame);
        }
        sched_yield();
    }
    return NULL;
}

static void test_pull_during_disable(void)
{
    IMPFSChnAttr a = attr_for(640, 360, 2);
    pthread_t thread;
    int i;

    CHECK(IMP_FrameSource_CreateChn(0, &a) == 0, "create");
    __atomic_store_n(&puller_stop, 0, __ATOMIC_RELAXED);
    pthread_create(&thread, NULL, puller, NULL);
    for (i = 0; i < 60; i++) {
        unsigned int before = __atomic_load_n(&puller_frames, __ATOMIC_RELAXED);
        uint64_t until;

        CHECK(IMP_FrameSource_EnableChn(0) == 0, "enable");
        /* Disable only once the puller has got a frame from this enable
         * (bounded wait, not a fixed sleep: under host load the worker
         * and the puller may not be scheduled within a few ms), then
         * keep it pulling briefly so the disable hits a pull in flight. */
        until = now_ms() + 5000;
        while (__atomic_load_n(&puller_frames, __ATOMIC_RELAXED) == before &&
               now_ms() < until)
            sleep_ms(1);
        CHECK(__atomic_load_n(&puller_frames, __ATOMIC_RELAXED) != before,
              "puller got no frame in enable window %d", i);
        sleep_ms(2);
        CHECK(IMP_FrameSource_DisableChn(0) == 0, "disable");
    }
    __atomic_store_n(&puller_stop, 1, __ATOMIC_RELAXED);
    pthread_join(thread, NULL);
    CHECK(IMP_FrameSource_DestroyChn(0) == 0, "destroy");
    CHECK(puller_frames > 0, "puller never got a frame");
    check_clean("pull during disable");
}

/* The delay FIFO of SetMaxDelay/SetDelay/SetChnFifoAttr/GetTimedFrame:
 * nrVBs + maxdelay buffers, the newest `delay` frames held back, the one
 * nearest to a timestamp copied out. */
/* the one open frame channel (-1 if not exactly one) */
static int open_chan_fd(int chn)
{
    int fd, found = -1, n = 0;

    (void)chn;
    pthread_mutex_lock(&fake_lock);
    for (fd = 0; fd < FAKE_FDS; fd++)
        if (fake[fd].open) {
            found = fd;
            n++;
        }
    pthread_mutex_unlock(&fake_lock);
    return n == 1 ? found : -1;
}

static void give_frames(int n)
{
    unsigned int want = frames_done() + (unsigned int)n;
    uint64_t until = now_ms() + 2000;

    pthread_mutex_lock(&fake_lock);
    fake_frame_budget = n;
    pthread_mutex_unlock(&fake_lock);
    while (frames_done() < want && now_ms() < until)
        sleep_ms(1);
    sleep_ms(5);            /* the worker files the last one */
}

#if defined(PLATFORM_T31)
__attribute__((unused))
#endif
static void test_delay_fifo(void)
{
    IMPFSChnAttr a = attr_for(64, 40, 2);
    IMPFSChnFifoAttr fifo = { 0 };
    IMPFrameInfo info;
    IMPFrameTimestamp ts = { 0, 0, 0 };
    static uint8_t data[64 * 40 * 3 / 2];
    int value = -1, fd;
    unsigned int base, plain_bufs;

    /* without SetMaxDelay nothing changes: two buffers, no FIFO */
    CHECK(IMP_FrameSource_CreateChn(0, &a) == 0, "create");
    CHECK(IMP_FrameSource_GetMaxDelay(0, &value) == 0 && value == 0,
          "default maxdelay %d", value);
    CHECK(IMP_FrameSource_SetDelay(0, 1) != 0, "delay above maxdelay 0");
    CHECK(IMP_FrameSource_EnableChn(0) == 0, "enable without FIFO");
    fd = open_chan_fd(0);
    /* nrVBs 2 (+ a frame depth an earlier test may have left) */
    plain_bufs = fd >= 0 ? fake[fd].reqbufs : 0;
    CHECK(plain_bufs >= 2 && plain_bufs <= 3, "%u buffers without FIFO",
          plain_bufs);
    CHECK(IMP_FrameSource_GetTimedFrame(0, &ts, 0, data, &info) == -1,
          "GetTimedFrame without FIFO");
    CHECK(IMP_FrameSource_SetMaxDelay(0, 2) != 0, "SetMaxDelay while enabled");
    CHECK(IMP_FrameSource_DisableChn(0) == 0, "disable");

    /* SetChnFifoAttr: DATA_PRIORITY refused, maxdepth 0 a no-op */
    fifo.maxdepth = 2;
    fifo.type = FIFO_DATA_PRIORITY;
    CHECK(IMP_FrameSource_SetChnFifoAttr(0, &fifo) != 0,
          "FIFO_DATA_PRIORITY accepted");
    fifo.maxdepth = 0;
    CHECK(IMP_FrameSource_SetChnFifoAttr(0, &fifo) == 0, "maxdepth 0");
    CHECK(IMP_FrameSource_SetMaxDelay(0, 101) != 0 &&
          IMP_FrameSource_SetMaxDelay(0, 32) != 0, "maxdelay out of range");
    /* FIFO_CACHE_PRIORITY maxdepth 3: maxdelay 3, delay 3; delay to 2 */
    fifo.maxdepth = 3;
    fifo.type = FIFO_CACHE_PRIORITY;
    CHECK(IMP_FrameSource_SetChnFifoAttr(0, &fifo) == 0, "SetChnFifoAttr");
    CHECK(IMP_FrameSource_GetMaxDelay(0, &value) == 0 && value == 3,
          "maxdelay %d", value);
    CHECK(IMP_FrameSource_GetDelay(0, &value) == 0 && value == 3,
          "delay %d", value);
    CHECK(IMP_FrameSource_SetDelay(0, 4) != 0 &&
          IMP_FrameSource_SetDelay(0, 2) == 0, "SetDelay");

    pthread_mutex_lock(&fake_lock);
    fake_frame_budget = 0;
    pthread_mutex_unlock(&fake_lock);
    CHECK(IMP_FrameSource_EnableChn(0) == 0, "enable with FIFO");
    fd = open_chan_fd(0);
    CHECK(fd >= 0 && fake[fd].reqbufs == plain_bufs + 3,
          "%u buffers, want %u + maxdelay 3", fd >= 0 ? fake[fd].reqbufs : 0,
          plain_bufs);
    base = frames_done();
    give_frames(5);
    CHECK(frames_done() == base + 5, "%u frames captured, want 5",
          frames_done() - base);
    /* held: the two newest (base+4, base+5); the readers got the rest */
    ts.ts = 40000ull * (base + 5) + 1000000ull;
    CHECK(IMP_FrameSource_GetTimedFrame(0, &ts, 0, data, &info) == -2,
          "frame from the future: not -2");
    ts.ts = 40000ull * (base + 3);
    CHECK(IMP_FrameSource_GetTimedFrame(0, &ts, 0, data, &info) == -1,
          "frame already handed on: not -1");
    ts.ts = 40000ull * (base + 4) + 10000;
    memset(&info, 0, sizeof(info));
    CHECK(IMP_FrameSource_GetTimedFrame(0, &ts, 0, data, &info) == 0 &&
          info.timeStamp == (int64_t)(40000ull * (base + 4)) &&
          info.width == 64 && info.height == 40 &&
          info.size == 64 * 40 * 3 / 2,
          "nearest held frame: ts %lld size %u", (long long)info.timeStamp,
          info.size);
    ts.ts = 40000ull * (base + 5);
    CHECK(IMP_FrameSource_GetTimedFrame(0, &ts, 0, NULL, &info) == 0 &&
          info.timeStamp == (int64_t)ts.ts, "exact newest");
    /* block: the frame comes within the wait */
    ts.ts = 40000ull * (base + 6);
    pthread_mutex_lock(&fake_lock);
    fake_frame_budget = 1;
    pthread_mutex_unlock(&fake_lock);
    CHECK(IMP_FrameSource_GetTimedFrame(0, &ts, 1, data, &info) == 0 &&
          info.timeStamp == (int64_t)ts.ts, "blocking GetTimedFrame");
    /* SetDelay while running */
    CHECK(IMP_FrameSource_SetDelay(0, 1) == 0, "SetDelay running");
    CHECK(IMP_FrameSource_DisableChn(0) == 0, "disable with FIFO");
    pthread_mutex_lock(&fake_lock);
    fake_frame_budget = -1;
    pthread_mutex_unlock(&fake_lock);
    CHECK(IMP_FrameSource_GetTimedFrame(0, &ts, 0, data, &info) == -1,
          "GetTimedFrame after disable");
    /* the FIFO keeps working over enable cycles with frames flowing */
    CHECK(IMP_FrameSource_EnableChn(0) == 0, "re-enable");
    sleep_ms(20);
    CHECK(IMP_FrameSource_DisableChn(0) == 0, "disable again");
    CHECK(IMP_FrameSource_DestroyChn(0) == 0, "destroy");
    check_clean("delay fifo");
}

/* SetFrameDepth from an API thread while the channel goes up and down
 * must never issue its ioctl on a closed (or reused) fd. */
static int depth_stop;

static void *depth_setter(void *arg)
{
    (void)arg;
    while (!__atomic_load_n(&depth_stop, __ATOMIC_RELAXED)) {
        IMP_FrameSource_SetFrameDepth(0, 1);
        sched_yield();
    }
    return NULL;
}

static void test_depth_during_disable(void)
{
    IMPFSChnAttr a = attr_for(640, 360, 2);
    pthread_t thread;
    int i;

    CHECK(IMP_FrameSource_CreateChn(0, &a) == 0, "create");
    __atomic_store_n(&depth_stop, 0, __ATOMIC_RELAXED);
    pthread_create(&thread, NULL, depth_setter, NULL);
    for (i = 0; i < 60; i++) {
        CHECK(IMP_FrameSource_EnableChn(0) == 0, "enable");
        CHECK(IMP_FrameSource_DisableChn(0) == 0, "disable");
    }
    __atomic_store_n(&depth_stop, 1, __ATOMIC_RELAXED);
    pthread_join(thread, NULL);
    /* The depth lists overlap the host-sized channel mutex in the 32-bit
     * channel layout: clear the depth before SetFrameDepth(0) walks them. */
    *(int32_t *)((char *)gFrameSource + 0x1cc) = 0;
    CHECK(IMP_FrameSource_DestroyChn(0) == 0, "destroy");
    check_clean("depth during disable");
}

/* DisableChn while the worker is inside a consumer that holds a lock and
 * sleeps: the worker must leave on its own, not be cancelled with the
 * consumer's lock held. */
static void test_disable_during_delivery(void)
{
    IMPFSChnAttr a = attr_for(640, 360, 2);
    pthread_t thread;
    int i, held = 0, delivered = 0;

    CHECK(IMP_FrameSource_CreateChn(0, &a) == 0, "create");
    consumer_hold_ms = 30;
    /* A reader that keeps pulling: without one the worker hands every
     * buffer straight back to the driver and notifies nobody. */
    __atomic_store_n(&puller_stop, 0, __ATOMIC_RELAXED);
    pthread_create(&thread, NULL, puller, NULL);
    for (i = 0; i < 5 && !held; i++) {
        int start = __atomic_load_n(&consumer_frames, __ATOMIC_RELAXED);
        uint64_t deadline = now_ms() + 2000u;

        CHECK(IMP_FrameSource_EnableChn(0) == 0, "enable");
        while (now_ms() < deadline &&
               __atomic_load_n(&consumer_frames, __ATOMIC_RELAXED) == start)
            sleep_ms(1);
        delivered += __atomic_load_n(&consumer_frames, __ATOMIC_RELAXED) != start;
        sleep_ms(5);                /* the worker is now in the consumer */
        CHECK(IMP_FrameSource_DisableChn(0) == 0, "disable");
        if (pthread_mutex_trylock(&consumer_lock) == 0)
            pthread_mutex_unlock(&consumer_lock);
        else
            held = 1;
    }
    __atomic_store_n(&puller_stop, 1, __ATOMIC_RELAXED);
    pthread_join(thread, NULL);
    consumer_hold_ms = 0;
    CHECK(delivered == i, "frames reached the consumer in %d of %d runs",
          delivered, i);
    CHECK(!held, "the worker was cancelled holding the consumer's lock");
    CHECK(IMP_FrameSource_DestroyChn(0) == 0, "destroy");
    check_clean("disable during delivery");
}

/* DisableChn while the worker sits in DQBUF: the driver ends that DQBUF
 * with EINVAL (vb2) or EPIPE (open tx-isp T23) once STREAMOFF has stopped
 * the queue. That is the normal end
 * of a stop, not an error to report (seen on the Wyze T20 when timps idles
 * channel 0: "DQBUF failed ... Invalid argument" + "DQBUF error ret=-1"). */
static void test_disable_during_dqbuf(void)
{
    IMPFSChnAttr a = attr_for(640, 360, 2);
    FILE *saved = stderr, *log = tmpfile();
    char line[512];
    int i, errors = 0, streamoffs;

    if (!log)
        return;
    CHECK(IMP_FrameSource_CreateChn(0, &a) == 0, "create");
    fake_dqbuf_delay_us = 3000;
    streamoffs = fake_streamoffs;
    for (i = 0; i < 20; i++) {
        CHECK(IMP_FrameSource_EnableChn(0) == 0, "enable");
        sleep_ms(10);
        stderr = log;
        CHECK(IMP_FrameSource_DisableChn(0) == 0, "disable");
        stderr = saved;
    }
    fake_dqbuf_delay_us = 0;
    CHECK(fake_streamoffs - streamoffs == 20, "STREAMOFF per disable");
    rewind(log);
    while (fgets(line, sizeof(line), log))
        if (strstr(line, "DQBUF failed") || strstr(line, "DQBUF error"))
            errors++;
    fclose(log);
    CHECK(errors == 0, "%d DQBUF error lines for DQBUFs ended by STREAMOFF",
          errors);
    CHECK(IMP_FrameSource_DestroyChn(0) == 0, "destroy");
    check_clean("disable during dqbuf");
}

/* Every SoC built by this test rotates in software (T10/T20/T21, T23, T30). */
#include "framesource/nv12_rotate.h"

void openimp_fs_rotate_capture(int chn, void *frame);
void openimp_fs_rotate_release(int chn, void *frame);

/* Reference rotation of an NV12 frame (pitch = width, chroma after
 * ALIGN16(height) luma lines; sizes multiples of 16 here), straight from
 * the definitions: CW (x,y) -> (h-1-y, x), CCW (x,y) -> (y, w-1-x). */
static void ref_rotate(const uint8_t *src, uint8_t *dst, uint32_t w,
                       uint32_t h, int cw)
{
    uint32_t p, x, y;

    for (p = 0; p < 2; p++) {
        uint32_t pw = p ? w / 2 : w, ph = p ? h / 2 : h, bpp = p ? 2 : 1;
        const uint8_t *s = src + (p ? (size_t)w * h : 0);
        uint8_t *d = dst + (p ? (size_t)w * h : 0);
        uint32_t dp = h;            /* output pitch: the source height */

        for (y = 0; y < ph; y++)
            for (x = 0; x < pw; x++) {
                uint32_t dx = cw ? ph - 1 - y : y;
                uint32_t dy = cw ? x : pw - 1 - x;

                memcpy(d + (size_t)dy * dp + dx * bpp,
                       s + (size_t)y * w + x * bpp, bpp);
            }
    }
}

/* T10/T20/T21/T23 SetChnRotate: geometry gate (16-aligned, sub-stream pixel
 * cap), the per-frame rotate on a frame record against the reference,
 * and the size the consumers see on a running channel. */
#if defined(PLATFORM_T31)
__attribute__((unused))
#endif
static void test_rotate(void)
{
    static const struct { uint32_t w, h; int mode; } cases[] = {
        { 640, 368, NV12_ROT_90_CW }, { 640, 368, NV12_ROT_90_CCW },
        { 704, 576, NV12_ROT_90_CW }, { 352, 288, NV12_ROT_90_CCW },
        { 64, 32, NV12_ROT_90_CW },
    };
    IMPFSChnAttr sub_attr = attr_for(640, 368, 2);
    uint8_t record[0x428];
    unsigned int i;
    uint64_t deadline;
    pthread_t thread;

    /* gate: the vendor values only, even, 16-aligned, <= the pixel cap
     * (704x576 on T10/T20/T21, 1280x720 on T30) */
    CHECK(IMP_FrameSource_SetChnRotate(1, 2, 640, 360) == -1,
          "640x360 (height not 16-aligned) must be refused");
    CHECK(IMP_FrameSource_SetChnRotate(0, 1, 1920, 1080) == -1,
          "1080p main stream must be refused");
#if defined(PLATFORM_T30) || defined(PLATFORM_T23)
    /* T30: cap 1280x720 pixels (T30X measurement, #212); T23 the same (T23N measurement, 2026-11-06) */
    CHECK(IMP_FrameSource_SetChnRotate(0, 1, 1280, 736) == -1,
          "above 1280x720 pixels must be refused");
    {
        int mw = 0, mh = 0, mf = -1, al = 0;

        CHECK(OpenIMP_Cap_FsRotate == 1, "rotation marker");
        CHECK(OpenIMP_FS_RotateLimits(1, &mw, &mh, &mf, &al) == 0 &&
              mw == 1280 && mh == 720 && mf == 0 && al == 16,
              "limits %dx%d fps %d align %d", mw, mh, mf, al);
        CHECK(OpenIMP_FS_RotateLimits(9, &mw, &mh, &mf, &al) == -1, "limits bad chn");
    }
#else
    CHECK(IMP_FrameSource_SetChnRotate(0, 1, 1280, 720) == -1,
          "720p main stream must be refused");
#endif
    CHECK(IMP_FrameSource_SetChnRotate(1, 7, 640, 368) == -1, "bad mode");
    CHECK(IMP_FrameSource_SetChnRotate(5, 1, 640, 368) == -1, "bad channel");
    CHECK(IMP_FrameSource_SetChnRotate(0, 0, 1920, 1080) == 0, "rot 0");

    for (i = 0; i < sizeof(cases) / sizeof(cases[0]); i++) {
        uint32_t w = cases[i].w, h = cases[i].h, size = w * h * 3 / 2;
        uint32_t fourcc = 0x3231564eu, ow = 0, oh = 0, virt, rp, rv;
        uint8_t *buf = mmap(NULL, size, PROT_READ | PROT_WRITE,
                            MAP_PRIVATE | MAP_ANONYMOUS | MAP_32BIT, -1, 0);
        uint8_t *orig = malloc(size), *want = malloc(size);
        uint32_t k, seed = 0x1234567u + i;

        if (buf == MAP_FAILED || !orig || !want)
            abort();
        for (k = 0; k < size; k++) {
            seed = seed * 1103515245u + 12345u;
            orig[k] = (uint8_t)(seed >> 16);
        }
        memcpy(buf, orig, size);
        ref_rotate(orig, want, w, h, cases[i].mode == NV12_ROT_90_CW);
        memset(record, 0, sizeof(record));
        virt = (uint32_t)(uintptr_t)buf;
        memcpy(record + 0x08, &w, 4);
        memcpy(record + 0x0c, &h, 4);
        memcpy(record + 0x10, &fourcc, 4);
        memcpy(record + 0x14, &size, 4);
        memcpy(record + 0x18, &virt, 4);
        memcpy(record + 0x1c, &virt, 4);
#if defined(PLATFORM_T23)
        memcpy(record + 0x20, &virt, 4);
#endif
        CHECK(IMP_FrameSource_SetChnRotate(2, cases[i].mode, (int)w,
                                           (int)h) == 0,
              "%ux%u mode %d accepted", w, h, cases[i].mode);
        openimp_fs_rotate_capture(2, record);
        memcpy(&ow, record + 0x08, 4);
        memcpy(&oh, record + 0x0c, 4);
        CHECK(ow == h && oh == w, "%ux%u: record %ux%u after rotate", w, h,
              ow, oh);
        /* rotated into a spare: the record points there, the capture
         * buffer is untouched */
        memcpy(&rp, record + 0x18, 4);
        memcpy(&rv, record + 0x1c, 4);
        CHECK(rv != virt && rp == rv && dma_contains(rv, size),
              "%ux%u: record not pointed at a spare (0x%x)", w, h, rv);
#if defined(PLATFORM_T23)
        memcpy(&k, record + 0x20, 4);
        CHECK(k == rp, "%ux%u: T23 direct address 0x%x, want 0x%x", w, h, k, rp);
#endif
        CHECK(memcmp(buf, orig, size) == 0, "%ux%u: capture buffer written",
              w, h);
        CHECK(memcmp((void *)(uintptr_t)rv, want, size) == 0,
              "%ux%u mode %d: picture differs from the reference", w, h,
              cases[i].mode);
        /* release: the capture buffer is back in the record */
        openimp_fs_rotate_release(2, record);
        memcpy(&rp, record + 0x18, 4);
        memcpy(&rv, record + 0x1c, 4);
        CHECK(rp == virt && rv == virt, "%ux%u: release left 0x%x/0x%x", w, h,
              rp, rv);
#if defined(PLATFORM_T23)
        memcpy(&k, record + 0x20, 4);
        CHECK(k == virt, "%ux%u: T23 direct address not restored", w, h);
#endif
        openimp_fs_rotate_release(2, record);   /* twice: no effect */
        memcpy(&rv, record + 0x1c, 4);
        CHECK(rv == virt, "%ux%u: second release moved the record", w, h);
        /* the record now has the rotated size: the next frame of the
         * buffer is rotated again (it holds a new capture on a device) */
        openimp_fs_rotate_capture(2, record);
        memcpy(&rv, record + 0x1c, 4);
        CHECK(memcmp((void *)(uintptr_t)rv, want, size) == 0,
              "%ux%u: second frame", w, h);
        openimp_fs_rotate_release(2, record);
        /* without a free spare (consumers hold all FS_ROT_SPARES): the
         * frame is rotated in place (scratch + copy back) */
        {
            uint8_t rec2[2][0x428];
            uint32_t j;

            for (j = 0; j < 2; j++) {
                memcpy(rec2[j], record, sizeof(record));
                openimp_fs_rotate_capture(2, rec2[j]);
                memcpy(&rv, rec2[j] + 0x1c, 4);
                CHECK(rv != virt, "%ux%u: spare %u not used", w, h, j);
            }
            memcpy(&rv, record + 0x1c, 4);
            openimp_fs_rotate_capture(2, record);
            memcpy(&rp, record + 0x1c, 4);
            CHECK(rp == virt && memcmp(buf, want, size) == 0,
                  "%ux%u: no spare left: not rotated in place", w, h);
            openimp_fs_rotate_release(2, record);   /* owns no spare */
            for (j = 0; j < 2; j++) {
                openimp_fs_rotate_release(2, rec2[j]);
                memcpy(&rv, rec2[j] + 0x1c, 4);
                CHECK(rv == virt, "%ux%u: spare %u not given back", w, h, j);
            }
        }
        /* a too small buffer is left alone */
        memcpy(buf, orig, size);
        memcpy(record + 0x08, &w, 4);
        memcpy(record + 0x0c, &h, 4);
        k = size - 1;
        memcpy(record + 0x14, &k, 4);
        openimp_fs_rotate_capture(2, record);
        CHECK(memcmp(buf, orig, size) == 0, "%ux%u: short buffer touched",
              w, h);
        munmap(buf, size);
        free(orig);
        free(want);
    }
    /* a running channel (rotated frames went out) keeps its output size:
     * 90/270 -> 180 is refused (Opus review B2), 0 is the way back */
    CHECK(IMP_FrameSource_SetChnRotate(2, 3, 64, 32) == -1,
          "90/270 -> 180 accepted on a running channel");
    /* no rmem for a spare: copy back, and no new attempt per frame */
    {
        uint32_t w = 64, h = 32, size = w * h * 3 / 2, fourcc = 0x3231564eu;
        uint32_t virt, rv;
        uint8_t *buf = mmap(NULL, size, PROT_READ | PROT_WRITE,
                            MAP_PRIVATE | MAP_ANONYMOUS | MAP_32BIT, -1, 0);
        int before;

        if (buf == MAP_FAILED)
            abort();
        CHECK(IMP_FrameSource_SetChnRotate(2, 0, 0, 0) == 0, "rot off");
        openimp_fs_rotate_capture(2, record);   /* frees scratch + spares */
        CHECK(dma_count() == 0, "spares left after rotation off: %d",
              dma_count());
        virt = (uint32_t)(uintptr_t)buf;
        memset(record, 0, sizeof(record));
        memcpy(record + 0x08, &w, 4);
        memcpy(record + 0x0c, &h, 4);
        memcpy(record + 0x10, &fourcc, 4);
        memcpy(record + 0x14, &size, 4);
        memcpy(record + 0x18, &virt, 4);
        memcpy(record + 0x1c, &virt, 4);
        CHECK(IMP_FrameSource_SetChnRotate(2, NV12_ROT_90_CW, (int)w,
                                           (int)h) == 0, "64x32 rotate");
        {
            uint8_t ra[0x428], rb[0x428];

            memcpy(ra, record, sizeof(ra));
            memcpy(rb, record, sizeof(rb));
            openimp_fs_rotate_capture(2, ra);       /* spare 1, held */
            memcpy(&rv, ra + 0x1c, 4);
            CHECK(rv != virt, "first spare not used");
            dma_fail = 1;
            openimp_fs_rotate_capture(2, rb);       /* spare 2: no rmem */
            memcpy(&rv, rb + 0x1c, 4);
            CHECK(rv == virt, "allocation failure: record moved");
            before = dma_count();
            openimp_fs_rotate_capture(2, rb);
            CHECK(dma_count() == before && dma_fail == 0, "allocation retried");
            /* the spare that exists is still used */
            openimp_fs_rotate_release(2, ra);
            openimp_fs_rotate_capture(2, record);
            memcpy(&rv, record + 0x1c, 4);
            CHECK(rv != virt, "existing spare not used after a failed allocation");
            openimp_fs_rotate_release(2, record);
        }
        munmap(buf, size);
    }
    CHECK(IMP_FrameSource_SetChnRotate(2, 0, 0, 0) == 0, "rot off");
    openimp_fs_rotate_capture(2, record);   /* frees the scratch */

    /* running channel: the consumers get the portrait record (the
     * puller keeps channel 0 delivering) */
    CHECK(IMP_FrameSource_SetChnRotate(0, NV12_ROT_90_CW, 640, 368) == 0,
          "sub stream rotate");
    CHECK(IMP_FrameSource_CreateChn(0, &sub_attr) == 0, "create 0");
    __atomic_store_n(&consumer_width, 0, __ATOMIC_RELAXED);
    __atomic_store_n(&puller_stop, 0, __ATOMIC_RELAXED);
    pthread_create(&thread, NULL, puller, NULL);
    CHECK(IMP_FrameSource_EnableChn(0) == 0, "enable 0");
    /* #2410: wait for the event with a 60 s stall deadline, not 2000 x 1 ms:
     * a starved test (nice 19 next to busy cores) sees only a few frames
     * in 2 s.  The checks below are unchanged. */
    deadline = now_ms() + 60000u;
    while (!__atomic_load_n(&consumer_width, __ATOMIC_RELAXED) &&
           now_ms() < deadline)
        sleep_ms(1);
    CHECK(__atomic_load_n(&consumer_width, __ATOMIC_RELAXED) == 368 &&
          __atomic_load_n(&consumer_height, __ATOMIC_RELAXED) == 640,
          "consumer saw %ux%u, want 368x640",
          __atomic_load_n(&consumer_width, __ATOMIC_RELAXED),
          __atomic_load_n(&consumer_height, __ATOMIC_RELAXED));
    /* frames go out in spares and the driver keeps getting the capture
     * buffers (fake_qbuf_moved, check_clean) */
    deadline = now_ms() + 60000u;
    while (__atomic_load_n(&consumer_spare_frames, __ATOMIC_RELAXED) < 10 &&
           now_ms() < deadline)
        sleep_ms(1);
    CHECK(__atomic_load_n(&consumer_spare_frames, __ATOMIC_RELAXED) >= 10,
          "consumers got %d frames in a spare",
          __atomic_load_n(&consumer_spare_frames, __ATOMIC_RELAXED));
    CHECK(IMP_FrameSource_DisableChn(0) == 0, "disable 0");
    __atomic_store_n(&puller_stop, 1, __ATOMIC_RELAXED);
    pthread_join(thread, NULL);
    CHECK(IMP_FrameSource_DestroyChn(0) == 0, "destroy 0");
    CHECK(IMP_FrameSource_SetChnRotate(0, 0, 0, 0) == 0, "rot off 0");
    check_clean("rotate");
}

#if defined(PLATFORM_T30)
/* T30 format ioctl: 0xc05c56c3 with the 0x5c-byte object of the vendor
 * libimp (type, 12-word pix header, crop, scaler, rate); the extra pix
 * words stay zero. */
static void test_format_abi(void)
{
    IMPFSChnAttr a = attr_for(1920, 1080, 2);
    static const uint32_t zero[4];
    const uint32_t *w = fake_fmt_set;

    a.crop.enable = 1;
    a.crop.left = 16;
    a.crop.top = 8;
    a.crop.width = 1600;
    a.crop.height = 900;
    a.scaler.enable = 1;
    a.scaler.outwidth = 640;
    a.scaler.outheight = 360;
    fake_fmt_sets = fake_fmt_gets = fake_fmt_wrong = 0;
    memset(fake_fmt_set, 0xa5, sizeof(fake_fmt_set));
    CHECK(IMP_FrameSource_CreateChn(0, &a) == 0, "format abi: create");
    CHECK(IMP_FrameSource_EnableChn(0) == 0, "format abi: enable");
    CHECK(fake_fmt_sets == 1, "format abi: %d 0xc05c56c3 calls", fake_fmt_sets);
    CHECK(fake_fmt_wrong == 0, "format abi: %d format ioctls of another form",
          fake_fmt_wrong);
    CHECK(w[0] == 1, "type %u", w[0]);
    CHECK(w[3] == 0x3231564eu, "pixelformat 0x%x", w[3]);
    CHECK(w[4] == 0, "field %u", w[4]);
    CHECK(w[5] == 0 && w[6] == 0, "bytesperline/sizeimage %u/%u", w[5], w[6]);
    CHECK(w[7] == 8, "colorspace %u", w[7]);
    CHECK(w[8] == 0, "priv %u", w[8]);
    CHECK(memcmp(&w[9], zero, sizeof(zero)) == 0,
          "extra pix words %x %x %x %x", w[9], w[10], w[11], w[12]);
    CHECK(w[13] == 1 && w[14] == 8 && w[15] == 16 && w[16] == 1600 &&
          w[17] == 900, "crop %u top %u left %u %ux%u", w[13], w[14], w[15],
          w[16], w[17]);
    CHECK(w[18] == 1 && w[19] == 640 && w[20] == 360, "scaler %u %ux%u",
          w[18], w[19], w[20]);
    CHECK(w[21] == 0 && w[22] == 1, "rate bits %u mask %u", w[21], w[22]);
    CHECK(IMP_FrameSource_DisableChn(0) == 0, "format abi: disable");
    CHECK(IMP_FrameSource_DestroyChn(0) == 0, "format abi: destroy");
    check_clean("format abi");
}
#endif

#if defined(PLATFORM_T30) || defined(PLATFORM_T20)
/* IVS as the only consumer (no reader pulls the channel) on the stock
 * frame channel.  A reader pulled a moment ago, so the first buffers are
 * parked in the ready queue; the driver has none left and DQBUF sleeps.
 * The capture worker must hand the parked buffers back once the pull window
 * (1 s) is over instead of sleeping in DQBUF for good: IVS keeps getting
 * frames (T30 camera, apitest ivs: 3 results, then none). */
int VBMGetFrame(int chn, void **frame);
int VBMReleaseFrame(int chn, void *frame);
static unsigned int ivs_hook_frames;

void openimp_t31_ivs_capture(int fs_chn, const void *frame)
{
    (void)fs_chn;
    (void)frame;
    __atomic_add_fetch(&ivs_hook_frames, 1u, __ATOMIC_RELAXED);
}

static void test_ivs_only_stock_dq(void)
{
    IMPFSChnAttr a = attr_for(640, 360, 2);
    void *frame = NULL;
    unsigned int at_start, waited;

    fake_stock_dq = 1;
    fake_frame_budget = -1;
    __atomic_store_n(&ivs_hook_frames, 0, __ATOMIC_RELAXED);
    pthread_t thread;

    CHECK(IMP_FrameSource_CreateChn(0, &a) == 0, "ivs only: create");
    CHECK(IMP_FrameSource_EnableChn(0) == 0, "ivs only: enable");
    /* a reader (the encoder of an earlier test) pulls for a moment and
     * leaves: the pull window (1 s) is open, so the next frames wait for
     * a reader in the ready queue */
    __atomic_store_n(&puller_stop, 0, __ATOMIC_RELAXED);
    pthread_create(&thread, NULL, puller, NULL);
    sleep_ms(100);
    __atomic_store_n(&puller_stop, 1, __ATOMIC_RELAXED);
    pthread_join(thread, NULL);
    /* This GetFrame only marks the pull.  It may return a frame (one that
     * arrived since the puller left, a matter of scheduling): hand it back
     * at once.  Kept forever, it leaves the driver of this 2-buffer pool
     * with one buffer, below the two the bank ring needs (#405), and the
     * channel correctly stays quiet until the reader gives it back. */
    if (VBMGetFrame(0, &frame) == 0 && frame)
        VBMReleaseFrame(0, frame);
    sleep_ms(300);
    at_start = __atomic_load_n(&ivs_hook_frames, __ATOMIC_RELAXED);
    CHECK(at_start >= 1, "ivs only: no frame at all");
    for (waited = 0; waited < 3500 &&
         __atomic_load_n(&ivs_hook_frames, __ATOMIC_RELAXED) < at_start + 10;
         waited += 10)
        sleep_ms(10);
    CHECK(__atomic_load_n(&ivs_hook_frames, __ATOMIC_RELAXED) >= at_start + 10,
          "ivs only: %u frames after the pull window (capture asleep in DQBUF)",
          __atomic_load_n(&ivs_hook_frames, __ATOMIC_RELAXED));
    fake_stock_dq = 0;                  /* wakes nothing: the worker has a buffer by now */
    CHECK(IMP_FrameSource_DisableChn(0) == 0, "ivs only: disable");
    CHECK(IMP_FrameSource_DestroyChn(0) == 0, "ivs only: destroy");
    check_clean("ivs only");
}

static void test_ivs_only_stock_dq_delay(void)
{
    IMPFSChnAttr a = attr_for(640, 360, 2);
    void *frame = NULL;
    unsigned int at_start, waited;

    fake_stock_dq = 1;
    fake_frame_budget = -1;
    __atomic_store_n(&ivs_hook_frames, 0, __ATOMIC_RELAXED);
    pthread_t thread;

    CHECK(IMP_FrameSource_CreateChn(0, &a) == 0, "ivs only delay: create");
    CHECK(IMP_FrameSource_SetMaxDelay(0, 3) == 0 && IMP_FrameSource_SetDelay(0, 2) == 0, "ivs only delay: delay");
    CHECK(IMP_FrameSource_EnableChn(0) == 0, "ivs only delay: enable");
    /* a reader (the encoder of an earlier test) pulls for a moment and
     * leaves: the pull window (1 s) is open, so the next frames wait for
     * a reader in the ready queue */
    __atomic_store_n(&puller_stop, 0, __ATOMIC_RELAXED);
    pthread_create(&thread, NULL, puller, NULL);
    sleep_ms(100);
    __atomic_store_n(&puller_stop, 1, __ATOMIC_RELAXED);
    pthread_join(thread, NULL);
    /* This GetFrame only marks the pull.  It may return a frame (one that
     * arrived since the puller left, a matter of scheduling): hand it back
     * at once.  Kept forever, it leaves the driver of this 2-buffer pool
     * with one buffer, below the two the bank ring needs (#405), and the
     * channel correctly stays quiet until the reader gives it back. */
    if (VBMGetFrame(0, &frame) == 0 && frame)
        VBMReleaseFrame(0, frame);
    sleep_ms(300);
    at_start = __atomic_load_n(&ivs_hook_frames, __ATOMIC_RELAXED);
    CHECK(at_start >= 1, "ivs only delay: no frame at all");
    for (waited = 0; waited < 3500 &&
         __atomic_load_n(&ivs_hook_frames, __ATOMIC_RELAXED) < at_start + 10;
         waited += 10)
        sleep_ms(10);
    CHECK(__atomic_load_n(&ivs_hook_frames, __ATOMIC_RELAXED) >= at_start + 10,
          "ivs only delay: %u frames after the pull window (capture asleep in DQBUF)",
          __atomic_load_n(&ivs_hook_frames, __ATOMIC_RELAXED));
    fake_stock_dq = 0;                  /* wakes nothing: the worker has a buffer by now */
    CHECK(IMP_FrameSource_DisableChn(0) == 0, "ivs only delay: disable");
    CHECK(IMP_FrameSource_DestroyChn(0) == 0, "ivs only delay: destroy");
    check_clean("ivs only delay");
}

/* #420 (T20 .107 apitest enc,ivs): an encoder pulls ch1 (3 buffers, frame
 * depth / delay FIFO 2 as the apitest) every frame, unbinds, and IVS bound
 * to the channel must keep getting frames.  With the newest frame kept in
 * the ready queue for the pull window (1 s) the bank ring was one buffer
 * short, the ISP stopped and the stock DQBUF slept for good. */
static void check_ivs_after_reader(int maxdelay)
{
    IMPFSChnAttr a = attr_for(640, 360, 3);
    unsigned int at_stop, got, waited;
    pthread_t thread;

    fake_stock_dq = 1;
    fake_need_ring = 1;
    fake_frame_budget = -1;
    fake_dqbuf_delay_us = 20000;        /* one frame per 20 ms */
    __atomic_store_n(&ivs_hook_frames, 0, __ATOMIC_RELAXED);
    CHECK(IMP_FrameSource_CreateChn(0, &a) == 0, "ivs after reader %d: create", maxdelay);
    if (maxdelay)
        CHECK(IMP_FrameSource_SetMaxDelay(0, maxdelay) == 0 &&
              IMP_FrameSource_SetDelay(0, maxdelay) == 0, "ivs after reader %d: delay", maxdelay);
    CHECK(IMP_FrameSource_EnableChn(0) == 0, "ivs after reader %d: enable", maxdelay);
    __atomic_store_n(&puller_frames, 0, __ATOMIC_RELAXED);
    __atomic_store_n(&puller_stop, 0, __ATOMIC_RELAXED);
    pthread_create(&thread, NULL, puller, NULL);
    sleep_ms(400);
    __atomic_store_n(&puller_stop, 1, __ATOMIC_RELAXED);
    pthread_join(thread, NULL);
    CHECK(__atomic_load_n(&puller_frames, __ATOMIC_RELAXED) >= 5,
          "ivs after reader %d: the reader got %u frames", maxdelay,
          __atomic_load_n(&puller_frames, __ATOMIC_RELAXED));
    at_stop = __atomic_load_n(&ivs_hook_frames, __ATOMIC_RELAXED);
    /* 20 frames take 400 ms; inside the old pull window (1 s) */
    for (waited = 0; waited < 900 &&
         __atomic_load_n(&ivs_hook_frames, __ATOMIC_RELAXED) < at_stop + 20;
         waited += 10)
        sleep_ms(10);
    got = __atomic_load_n(&ivs_hook_frames, __ATOMIC_RELAXED) - at_stop;
    CHECK(got >= 20, "ivs after reader %d: %u frames in 900 ms after the reader left (bank ring stalled)",
          maxdelay, got);
    /* a reader coming back gets a current frame */
    {
        IMPFrameInfo *fi = NULL;
        unsigned int done, seq;

        CHECK(IMP_FrameSource_GetFrame(0, &fi) == 0 && fi != NULL,
              "ivs after reader %d: GetFrame afterwards", maxdelay);
        if (fi) {
            done = frames_done();
            seq = (unsigned int)(fi->timeStamp / 40000);
            CHECK(done - seq <= 3u + (unsigned int)maxdelay,
                  "ivs after reader %d: GetFrame gave frame %u, newest %u (stale)", maxdelay, seq, done);
            IMP_FrameSource_ReleaseFrame(0, fi);
        }
    }
    fake_dqbuf_delay_us = 0;
    fake_need_ring = 0;
    fake_stock_dq = 0;
    CHECK(IMP_FrameSource_DisableChn(0) == 0, "ivs after reader %d: disable", maxdelay);
    CHECK(IMP_FrameSource_DestroyChn(0) == 0, "ivs after reader %d: destroy", maxdelay);
    check_clean("ivs after reader");
}

static void test_ivs_after_reader(void)
{
    check_ivs_after_reader(0);
    check_ivs_after_reader(2);
}
#endif

#if defined(PLATFORM_T31)
/* FS_EXT_CHANNEL + SetSource (#370): the ext channel is a software-scaled
 * copy of its source channel (libimp 1.1.6 nv12_scaler_16). */
extern void openimp_fs_ext_feed(int chn, const void *frame);
extern int IMP_FrameSource_SetSource(int extchnNum, int sourcechnNum);
extern int VBMGetFrame(int chn, void **frame);
extern int VBMReleaseFrame(int chn, void *frame);

/* libimp 1.1.6 nv12_scaler_16 (0x23fb0) as decompiled, no clamping (the
 * sizes below keep every sample inside the picture) */
static void ref_scaler_16(const uint8_t *sy_, uint8_t *dy, const uint8_t *suv,
                          uint8_t *duv, unsigned sw, unsigned sh, unsigned dw,
                          unsigned dh)
{
    unsigned xs = (sw << 4) / dw, ys = (sh << 4) / dh, x, y, i;

    for (y = 0; y < dh; y++) {
        unsigned row = ((y * ys) >> 4) + 1;

        for (x = 0; x < dw; x++) {
            unsigned col = ((x * xs) >> 4) + 1;

            if (y <= dh - 15 && x <= dw - 15) {
                unsigned sum = 0, a, b;

                for (a = 0; a < 4; a++)
                    for (b = 0; b < 4; b++)
                        sum += sy_[(row - 1 + a) * sw + col - 1 + b];
                dy[y * dw + x] = (uint8_t)((sum & 0xffff) >> 4);
            } else {
                dy[y * dw + x] = sy_[row * sw + col];
            }
        }
    }
    for (y = 0; y < dh / 2; y++)
        for (x = 0; x < dw / 2; x++) {
            const uint8_t *q = suv + (((y * ys) >> 4) + 1) * sw +
                               (((x * xs) >> 4) + 1) * 2;

            duv[y * dw + 2 * x] = q[0];
            duv[y * dw + 2 * x + 1] = q[1];
        }
    if (dh & 15) {
        for (i = 0; i < 8; i++)
            memcpy(dy + (dh + i) * dw, dy + (dh - 1) * dw, dw);
        for (i = 0; i < 4; i++)
            memcpy(duv + (dh / 2 + i) * dw, duv + (dh / 2 - 1) * dw, dw);
    }
}

static void ext_src_record(uint8_t *rec, uint8_t *pic, uint32_t w, uint32_t h,
                           int chn, int64_t ts, unsigned seed)
{
    uint32_t lines = (h + 15u) & ~15u, i, fourcc = 0x3231564eu;
    uint32_t virt = (uint32_t)(uintptr_t)pic, size = w * lines * 3u / 2u;

    for (i = 0; i < w * lines + w * h / 2u; i++)
        pic[i] = (uint8_t)((i * 37u + seed * 101u) ^ (i >> 5));
    memset(rec, 0, 0x428);
    memcpy(rec + 0x04, &chn, 4);
    memcpy(rec + 0x08, &w, 4);
    memcpy(rec + 0x0c, &h, 4);
    memcpy(rec + 0x10, &fourcc, 4);
    memcpy(rec + 0x14, &size, 4);
    memcpy(rec + 0x18, &virt, 4);
    memcpy(rec + 0x1c, &virt, 4);
    memcpy(rec + 0x20, &ts, 8);
}

static int64_t ext_rec_ts(const void *f)
{
    int64_t ts;

    memcpy(&ts, (const uint8_t *)f + 0x20, 8);
    return ts;
}

static void test_ext_channel(void)
{
    const uint32_t sw = 64, sh = 48, dw = 32, dh = 24;
    const uint32_t sbytes = sw * 48u * 3u / 2u, dneed = dw * 32u + dw * dh / 2u;
    IMPFSChnAttr ext = attr_for((int)dw, (int)dh, 2), src = attr_for(64, 48, 2);
    IMPFSChnAttr bad = attr_for(32, 24, 2);
    uint8_t rec[3][0x428], *pic[3], want[32 * 32 * 3 / 2];
    void *f = NULL, *g = NULL, *sentinel = (void *)&sentinel;
    uint32_t v, w, h;
    int i, n;

    for (i = 0; i < 3; i++) {
        pic[i] = fake_rmem_map(sbytes);
        ext_src_record(rec[i], pic[i], sw, sh, 1, 1000 + i, (unsigned)i);
    }
    ext.type = FS_EXT_CHANNEL;
    bad.type = FS_EXT_CHANNEL;
    bad.pixFmt = PIX_FMT_YUYV422;

    /* argument rules of libimp 1.1.6 */
    CHECK(IMP_FrameSource_CreateChn(3, &ext) == 0, "create ext");
    CHECK(IMP_FrameSource_SetSource(5, 1) == -1, "ext 5");
    CHECK(IMP_FrameSource_SetSource(3, 3) == -1, "source 3");
    CHECK(IMP_FrameSource_SetSource(3, -1) == 0, "source -1 is stored (vendor)");
    CHECK(IMP_FrameSource_SetSource(3, 1) == 0, "source 1");
    CHECK(IMP_FrameSource_EnableChn(3) == 0, "enable ext");
    CHECK(fake_open_count == 0, "ext channel opened a frame device");
    CHECK(dma_count() == 1, "ext pool: %d DMA blocks", dma_count());

    /* GetFrame: 0 at once, frame left alone (libimp: no depth list) */
    g = sentinel;
    CHECK(IMP_FrameSource_GetFrame(3, (IMPFrameInfo **)&g) == 0 && g == sentinel,
          "GetFrame(ext) %p", g);

    /* one source frame -> one scaled frame, bit-exact with libimp */
    openimp_fs_ext_feed(1, rec[0]);
    CHECK(VBMGetFrame(3, &f) == 0 && f != NULL, "no ext frame");
    if (f) {
        memcpy(&w, (uint8_t *)f + 0x08, 4);
        memcpy(&h, (uint8_t *)f + 0x0c, 4);
        memcpy(&v, (uint8_t *)f + 0x1c, 4);
        CHECK(w == dw && h == dh, "ext record %ux%u", w, h);
        CHECK(ext_rec_ts(f) == 1000, "time stamp %lld", (long long)ext_rec_ts(f));
        memset(want, 0, sizeof(want));
        ref_scaler_16(pic[0], want, pic[0] + sw * 48u, want + dw * 32u,
                      sw, sh, dw, dh);
        CHECK(memcmp((void *)(uintptr_t)v, want, dneed) == 0,
              "scaled picture differs from libimp nv12_scaler_16");
        CHECK(VBMGetFrame(3, &g) != 0, "second frame without a second feed");
        CHECK(VBMReleaseFrame(3, f) == 0 && VBMReleaseFrame(3, f) == 0,
              "release (twice)");
    }

    /* no reader: the newest frames win, the oldest unread is reused */
    for (i = 0; i < 3; i++)
        openimp_fs_ext_feed(1, rec[i]);
    CHECK(VBMGetFrame(3, &f) == 0 && f && ext_rec_ts(f) == 1001, "oldest kept %lld",
          f ? (long long)ext_rec_ts(f) : -1LL);
    CHECK(VBMGetFrame(3, &g) == 0 && g && ext_rec_ts(g) == 1002, "newest %lld",
          g ? (long long)ext_rec_ts(g) : -1LL);
    /* both held by the consumer: a new source frame is skipped */
    openimp_fs_ext_feed(1, rec[0]);
    {
        void *x = NULL;

        CHECK(VBMGetFrame(3, &x) != 0, "fill into a held frame");
    }
    VBMReleaseFrame(3, f);
    openimp_fs_ext_feed(1, rec[0]);
    CHECK(VBMGetFrame(3, &f) == 0 && f && ext_rec_ts(f) == 1000,
          "fill after release");
    VBMReleaseFrame(3, f);
    VBMReleaseFrame(3, g);

    /* another source: not fed by channel 1 */
    CHECK(IMP_FrameSource_SetSource(3, 0) == 0, "source 0");
    openimp_fs_ext_feed(1, rec[1]);
    CHECK(VBMGetFrame(3, &f) != 0, "fed from a channel that is not the source");
    CHECK(IMP_FrameSource_SetSource(3, 1) == 0, "source 1 again");

    CHECK(IMP_FrameSource_DisableChn(3) == 0, "disable ext");
    openimp_fs_ext_feed(1, rec[2]);                /* pool gone: nothing */
    CHECK(VBMGetFrame(3, &f) != 0, "frame after disable");
    g = sentinel;
    CHECK(IMP_FrameSource_GetFrame(3, (IMPFrameInfo **)&g) != 0 || g == NULL || g == sentinel,
          "GetFrame after disable");
    CHECK(IMP_FrameSource_DestroyChn(3) == 0, "destroy ext");

    /* CreateChn of an ext channel resets the source to 0 (libimp) */
    CHECK(IMP_FrameSource_CreateChn(3, &ext) == 0, "create ext again");
    CHECK(IMP_FrameSource_EnableChn(3) == 0, "enable ext again");
    openimp_fs_ext_feed(1, rec[0]);
    CHECK(VBMGetFrame(3, &f) != 0, "source not reset by CreateChn");
    openimp_fs_ext_feed(0, rec[0]);
    CHECK(VBMGetFrame(3, &f) == 0 && f, "fed from ch0 after CreateChn");
    if (f)
        VBMReleaseFrame(3, f);
    CHECK(IMP_FrameSource_DisableChn(3) == 0, "disable ext 2");
    CHECK(IMP_FrameSource_DestroyChn(3) == 0, "destroy ext 2");

    /* only NV12/NV21 is scaled */
    CHECK(IMP_FrameSource_CreateChn(3, &bad) == 0, "create YUYV ext");
    CHECK(IMP_FrameSource_EnableChn(3) == -1, "YUYV ext enabled");
    CHECK(IMP_FrameSource_DestroyChn(3) == 0, "destroy YUYV ext");

    /* with the capture path: ch1 frames feed ch3 while a reader pulls it;
     * both are stopped while frames flow */
    dma_pattern = 1;
    for (i = 0; i < 5; i++) {
        uint64_t t0;

        CHECK(IMP_FrameSource_CreateChn(1, &src) == 0, "create src");
        CHECK(IMP_FrameSource_CreateChn(3, &ext) == 0, "create ext (run)");
        CHECK(IMP_FrameSource_SetSource(3, 1) == 0, "source (run)");
        CHECK(IMP_FrameSource_EnableChn(1) == 0, "enable src");
        CHECK(IMP_FrameSource_EnableChn(3) == 0, "enable ext (run)");
        n = 0;
        t0 = now_ms();
        while (now_ms() - t0 < 100) {
            if (VBMGetFrame(3, &f) == 0 && f) {
                memcpy(&w, (uint8_t *)f + 0x08, 4);
                CHECK(w == dw, "run: ext record width %u", w);
                n++;
                VBMReleaseFrame(3, f);
            }
            /* the source's own reader keeps its buffers cycling */
            if (VBMGetFrame(1, &g) == 0 && g)
                VBMReleaseFrame(1, g);
            sleep_ms(1);
        }
        CHECK(n > 0, "run %d: no ext frame from the capture path", i);
        if (i & 1) {
            CHECK(IMP_FrameSource_DisableChn(1) == 0, "disable src first");
            CHECK(IMP_FrameSource_DisableChn(3) == 0, "disable ext second");
        } else {
            CHECK(IMP_FrameSource_DisableChn(3) == 0, "disable ext first");
            CHECK(IMP_FrameSource_DisableChn(1) == 0, "disable src second");
        }
        CHECK(IMP_FrameSource_DestroyChn(3) == 0, "destroy ext (run)");
        CHECK(IMP_FrameSource_DestroyChn(1) == 0, "destroy src");
    }
    dma_pattern = 0;
    for (i = 0; i < 3; i++)
        fake_rmem_unmap(pic[i], sbytes);
    check_clean("ext channel");
}
#endif

#if defined(PLATFORM_T30)
/* FS_EXT_CHANNEL (#370) on T30: the ext channel is channel 0 cut out and
 * scaled with libimp 1.0.5 c_resize_c (sw_resize).  Channel 0 feeds every
 * enabled ext channel, SetSource is only stored. */
extern void openimp_fs_ext_feed(int chn, const void *frame);
extern int IMP_FrameSource_SetSource(int extchnNum, int sourcechnNum);
extern int VBMGetFrame(int chn, void **frame);
extern int VBMReleaseFrame(int chn, void *frame);

/* c_resize_c (0x39750) written per output sample from the decompilation */
static unsigned ref_w(unsigned i, int src, int dst, int *ix)
{
    float fx = (float)i * ((float)src / (float)dst);

    *ix = (int)fx;
    return (unsigned)(int)((double)((fx - (float)*ix) * 16.0f) + 0.5);
}

static uint8_t ref_samp(const uint8_t *s, int st, int row, int col)
{
    return s[row * st + col];
}

static void ref_resize(const uint8_t *src, uint8_t *dst, int st, int sh_al,
                       int dw, int dh_al, int crop, int off, int cw0, int chh0)
{
    const uint8_t *s = crop ? src + off : src;
    int cw = crop ? cw0 : st, chh = crop ? chh0 : sh_al;
    int y0off = sh_al - off / (st * 2), x, y;

    for (y = 0; y < dh_al; y++) {
        int iy, ix;
        unsigned wy = ref_w((unsigned)y, chh, dh_al, &iy);
        int iy1 = iy < chh - 1 ? iy + 1 : iy;

        for (x = 0; x < dw; x++) {
            unsigned wx = ref_w((unsigned)x, cw, dw, &ix);
            int ix1 = ix < cw - 1 ? ix + 1 : ix;
            unsigned top = ref_samp(s, st, iy, ix1) * wx + ref_samp(s, st, iy, ix) * (16 - wx);

            if (wy == 0)
                dst[y * dw + x] = (uint8_t)(top >> 4);
            else
                dst[y * dw + x] = (uint8_t)((ref_samp(s, st, iy1, ix) * (16 - wx) * wy + top * (16 - wy) +
                                             ref_samp(s, st, iy1, ix1) * wx * wy) >> 8);
        }
    }
    for (y = 0; y < dh_al / 2; y++) {
        int iy, ix;
        unsigned wy = ref_w((unsigned)y, chh, dh_al, &iy);
        int r0 = y0off + iy, r1 = iy < (chh >> 1) - 1 ? y0off + iy + 1 : y0off + iy;

        for (x = 0; x < dw / 2; x++) {
            unsigned wx = ref_w((unsigned)x, cw, dw, &ix);
            int ix1 = ix < (cw >> 1) - 1 ? ix + 1 : ix, c;

            for (c = 0; c < 2; c++) {
                unsigned top = ref_samp(s, st, r0, ix1 * 2 + c) * wx + ref_samp(s, st, r0, ix * 2 + c) * (16 - wx);

                dst[dw * dh_al + y * dw + 2 * x + c] = wy == 0 ? (uint8_t)(top >> 4) :
                    (uint8_t)((ref_samp(s, st, r1, ix * 2 + c) * (16 - wx) * wy + top * (16 - wy) +
                               ref_samp(s, st, r1, ix1 * 2 + c) * wx * wy) >> 8);
            }
        }
    }
}

static void ext_src_record(uint8_t *rec, uint8_t *pic, uint32_t w, uint32_t h,
                           int chn, int64_t ts, unsigned seed)
{
    uint32_t lines = (h + 15u) & ~15u, i, fourcc = 0x3231564eu;
    uint32_t virt = (uint32_t)(uintptr_t)pic, size = w * lines * 3u / 2u;

    for (i = 0; i < w * lines + w * h / 2u; i++)
        pic[i] = (uint8_t)((i * 37u + seed * 101u) ^ (i >> 5));
    memset(rec, 0, 0x428);
    memcpy(rec + 0x04, &chn, 4);
    memcpy(rec + 0x08, &w, 4);
    memcpy(rec + 0x0c, &h, 4);
    memcpy(rec + 0x10, &fourcc, 4);
    memcpy(rec + 0x14, &size, 4);
    memcpy(rec + 0x18, &virt, 4);
    memcpy(rec + 0x1c, &virt, 4);
    memcpy(rec + 0x20, &ts, 8);
}

static int64_t ext_rec_ts(const void *f)
{
    int64_t ts;

    memcpy(&ts, (const uint8_t *)f + 0x20, 8);
    return ts;
}

/* one ext channel (dw x dh, optional crop) fed by one source frame, compared
 * with the reference */
static void ext_picture_case(uint8_t *rec, const uint8_t *pic, uint32_t sw, uint32_t sh,
                             int dw, int dh, int crop, int cl, int ct, int cwid, int chei,
                             const char *what)
{
    IMPFSChnAttr ext = attr_for(dw, dh, 2);
    uint32_t sh_al = (sh + 15u) & ~15u, dh_al = ((uint32_t)dh + 15u) & ~15u;
    uint32_t need = (uint32_t)dw * dh_al * 3u / 2u, v;      /* what c_resize_c writes */
    uint8_t *want = calloc(1, need + 64);
    void *f = NULL;

    ext.type = FS_EXT_CHANNEL;
    ext.crop.enable = crop;
    ext.crop.left = cl;
    ext.crop.top = ct;
    ext.crop.width = cwid;
    ext.crop.height = chei;
    CHECK(IMP_FrameSource_CreateChn(3, &ext) == 0, "%s: create", what);
    CHECK(IMP_FrameSource_EnableChn(3) == 0, "%s: enable", what);
    openimp_fs_ext_feed(0, rec);
    CHECK(VBMGetFrame(3, &f) == 0 && f != NULL, "%s: no ext frame", what);
    if (f) {
        memcpy(&v, (uint8_t *)f + 0x1c, 4);
        ref_resize(pic, want, (int)sw, (int)sh_al, dw, (int)dh_al, crop,
                   ct * (int)sw + cl, cwid, (chei + 15) & ~15);
        CHECK(memcmp((void *)(uintptr_t)v, want, need) == 0,
              "%s: picture differs from libimp c_resize_c", what);
        CHECK(ext_rec_ts(f) == 1234, "%s: time stamp", what);
        VBMReleaseFrame(3, f);
    }
    CHECK(IMP_FrameSource_DisableChn(3) == 0, "%s: disable", what);
    CHECK(IMP_FrameSource_DestroyChn(3) == 0, "%s: destroy", what);
    free(want);
}

static void test_ext_channel(void)
{
    const uint32_t sw = 64, sh = 40, sh_al = 48, sbytes = sw * sh_al * 3u / 2u;
    IMPFSChnAttr ext = attr_for(32, 24, 2), src = attr_for(64, 48, 2);
    IMPFSChnAttr bad = attr_for(32, 24, 2);
    uint8_t rec[3][0x428], *pic[3];
    void *f = NULL, *g = NULL;
    int i, n;
    uint32_t w;

    for (i = 0; i < 3; i++) {
        pic[i] = fake_rmem_map(sbytes);
        ext_src_record(rec[i], pic[i], sw, sh, 0, 1000 + i, (unsigned)i);
    }
    ext_src_record(rec[0], pic[0], sw, sh, 0, 1234, 7);
    ext.type = FS_EXT_CHANNEL;
    bad.type = FS_EXT_CHANNEL;
    bad.pixFmt = PIX_FMT_YUYV422;

    /* argument rules of libimp 1.0.5 (0xe3f7c) */
    CHECK(IMP_FrameSource_CreateChn(3, &ext) == 0, "create ext");
    CHECK(IMP_FrameSource_SetSource(5, 1) == -1, "ext 5");
    CHECK(IMP_FrameSource_SetSource(3, 3) == -1, "source 3");
    CHECK(IMP_FrameSource_SetSource(3, 2) == 0, "source 2 stored");
    CHECK(IMP_FrameSource_SetSource(3, 0) == 0, "source 0 stored");
    CHECK(IMP_FrameSource_EnableChn(3) == 0, "enable ext");
    CHECK(fake_open_count == 0, "ext channel opened a frame device");
    CHECK(dma_count() == 1, "ext pool: %d DMA blocks", dma_count());

    /* the source is not consulted: channel 0 feeds, another one does not */
    CHECK(IMP_FrameSource_SetSource(3, 2) == 0, "source 2");
    openimp_fs_ext_feed(2, rec[0]);
    CHECK(VBMGetFrame(3, &f) != 0, "fed from channel 2");
    openimp_fs_ext_feed(0, rec[0]);
    CHECK(VBMGetFrame(3, &f) == 0 && f != NULL, "ch0 did not feed ext (source 2)");
    if (f) {
        memcpy(&w, (uint8_t *)f + 0x08, 4);
        CHECK(w == 32, "ext record width %u", w);
        VBMReleaseFrame(3, f);
    }
    /* no reader: the oldest unread frame is reused, the newest wins */
    for (i = 0; i < 3; i++)
        openimp_fs_ext_feed(0, rec[i]);
    f = g = NULL;
    CHECK(VBMGetFrame(3, &f) == 0 && f && ext_rec_ts(f) == 1001, "oldest kept %lld",
          f ? (long long)ext_rec_ts(f) : -1LL);
    CHECK(VBMGetFrame(3, &g) == 0 && g && ext_rec_ts(g) == 1002, "newest %lld",
          g ? (long long)ext_rec_ts(g) : -1LL);
    if (f)
        VBMReleaseFrame(3, f);
    if (g)
        VBMReleaseFrame(3, g);
    CHECK(IMP_FrameSource_DisableChn(3) == 0, "disable ext");
    openimp_fs_ext_feed(0, rec[2]);                /* pool gone: nothing */
    CHECK(VBMGetFrame(3, &f) != 0, "frame after disable");
    CHECK(IMP_FrameSource_DestroyChn(3) == 0, "destroy ext");

    /* pictures: downscale, upscale, crop, crop + copy, non-multiple-of-16 */
    ext_picture_case(rec[0], pic[0], sw, sh, 32, 24, 0, 0, 0, 0, 0, "64x40 -> 32x24");
    ext_picture_case(rec[0], pic[0], sw, sh, 96, 64, 0, 0, 0, 0, 0, "64x40 -> 96x64");
    ext_picture_case(rec[0], pic[0], sw, sh, 32, 16, 1, 8, 4, 48, 20, "crop (8,4) 48x20 -> 32x16");
    ext_picture_case(rec[0], pic[0], sw, sh, 32, 16, 1, 16, 8, 32, 16, "crop 32x16 copy");
    ext_picture_case(rec[0], pic[0], sw, sh, 64, 48, 0, 0, 0, 0, 0, "64x40 -> 64x48 (stretch)");

    /* a crop outside the picture: frames are skipped, no crash */
    {
        IMPFSChnAttr oc = attr_for(32, 16, 2);

        oc.type = FS_EXT_CHANNEL;
        oc.crop.enable = 1;
        oc.crop.left = 48;
        oc.crop.top = 0;
        oc.crop.width = 32;
        oc.crop.height = 16;
        CHECK(IMP_FrameSource_CreateChn(3, &oc) == 0, "create bad crop");
        CHECK(IMP_FrameSource_EnableChn(3) == 0, "enable bad crop");
        openimp_fs_ext_feed(0, rec[0]);
        CHECK(VBMGetFrame(3, &f) != 0, "frame from a crop outside the picture");
        CHECK(IMP_FrameSource_DisableChn(3) == 0, "disable bad crop");
        CHECK(IMP_FrameSource_DestroyChn(3) == 0, "destroy bad crop");
    }

    /* GetFrame serves the ext channel like a physical one (depth list) */
    CHECK(IMP_FrameSource_CreateChn(3, &ext) == 0, "create ext (getframe)");
    CHECK(IMP_FrameSource_EnableChn(3) == 0, "enable ext (getframe)");
    openimp_fs_ext_feed(0, rec[0]);
    f = NULL;
    CHECK(IMP_FrameSource_GetFrame(3, (IMPFrameInfo **)&f) == 0 && f != NULL, "GetFrame(ext)");
    if (f)
        CHECK(IMP_FrameSource_ReleaseFrame(3, f) == 0, "ReleaseFrame(ext)");
    CHECK(IMP_FrameSource_DisableChn(3) == 0, "disable ext (getframe)");
    CHECK(IMP_FrameSource_DestroyChn(3) == 0, "destroy ext (getframe)");

    /* only NV12/NV21 with even sizes is scaled */
    CHECK(IMP_FrameSource_CreateChn(3, &bad) == 0, "create YUYV ext");
    CHECK(IMP_FrameSource_EnableChn(3) == -1, "YUYV ext enabled");
    CHECK(IMP_FrameSource_DestroyChn(3) == 0, "destroy YUYV ext");

    /* with the capture path: ch0 frames feed ch3 while a reader pulls it;
     * both are stopped while frames flow */
    dma_pattern = 1;
    for (i = 0; i < 5; i++) {
        uint64_t t0;

        CHECK(IMP_FrameSource_CreateChn(0, &src) == 0, "create src");
        CHECK(IMP_FrameSource_CreateChn(3, &ext) == 0, "create ext (run)");
        CHECK(IMP_FrameSource_EnableChn(0) == 0, "enable src");
        CHECK(IMP_FrameSource_EnableChn(3) == 0, "enable ext (run)");
        n = 0;
        t0 = now_ms();
        while (now_ms() - t0 < 100) {
            if (VBMGetFrame(3, &f) == 0 && f) {
                memcpy(&w, (uint8_t *)f + 0x08, 4);
                CHECK(w == 32, "run: ext record width %u", w);
                n++;
                VBMReleaseFrame(3, f);
            }
            if (VBMGetFrame(0, &g) == 0 && g)
                VBMReleaseFrame(0, g);
            sleep_ms(1);
        }
        CHECK(n > 0, "run %d: no ext frame from the capture path", i);
        if (i & 1) {
            CHECK(IMP_FrameSource_DisableChn(0) == 0, "disable src first");
            CHECK(IMP_FrameSource_DisableChn(3) == 0, "disable ext second");
        } else {
            CHECK(IMP_FrameSource_DisableChn(3) == 0, "disable ext first");
            CHECK(IMP_FrameSource_DisableChn(0) == 0, "disable src second");
        }
        CHECK(IMP_FrameSource_DestroyChn(3) == 0, "destroy ext (run)");
        CHECK(IMP_FrameSource_DestroyChn(0) == 0, "destroy src");
    }
    dma_pattern = 0;
    for (i = 0; i < 3; i++)
        fake_rmem_unmap(pic[i], sbytes);
    check_clean("ext channel");
}
#endif

/* #374: one GetFrame on a channel nobody else reads marks it pulled for the
 * pull window; capture (driver DQBUFs) must keep running meanwhile instead of
 * stopping until the idle recycle.  Three buffers: the T10/T20/T30 bank ring
 * needs two in the driver (#405), a 2-buffer pool keeps its frames for the
 * reader until the idle recycle. */
static void test_single_pull_capture(void)
{
    IMPFSChnAttr a = attr_for(640, 360, 3);
    IMPFrameInfo *frame = NULL;
    unsigned int before, waited;
    uint64_t deadline;
    int r;

    fake_stock_dq = 0;
    fake_frame_budget = -1;
    CHECK(IMP_FrameSource_CreateChn(0, &a) == 0, "single pull: create");
    CHECK(IMP_FrameSource_EnableChn(0) == 0, "single pull: enable");
    /* deadline, not a fixed wait: a loaded host may delay the first frame (#959) */
    deadline = now_ms() + 5000u;
    while ((r = IMP_FrameSource_GetFrame(0, &frame)) != 0 || !frame) {
        frame = NULL;
        if (now_ms() >= deadline)
            break;
        sleep_ms(1);
    }
    CHECK(r == 0 && frame != NULL, "single pull: GetFrame");
    if (frame)
        CHECK(IMP_FrameSource_ReleaseFrame(0, frame) == 0, "single pull: release");
    sleep_ms(100);
    before = __atomic_load_n(&fake_frames_done, __ATOMIC_RELAXED);
    for (waited = 0; waited < 5000 &&
         __atomic_load_n(&fake_frames_done, __ATOMIC_RELAXED) < before + 20;
         waited += 10)
        sleep_ms(10);
    CHECK(__atomic_load_n(&fake_frames_done, __ATOMIC_RELAXED) >= before + 20,
          "single pull: only %u driver frames in 5000 ms after one GetFrame (capture stalled)",
          __atomic_load_n(&fake_frames_done, __ATOMIC_RELAXED) - before);
    CHECK(IMP_FrameSource_DisableChn(0) == 0, "single pull: disable");
    CHECK(IMP_FrameSource_DestroyChn(0) == 0, "single pull: destroy");
    check_clean("single pull");
}

/* #405: GetFrame after a pause (inside and beyond the pull window) returns a
 * current frame, never one captured before the pause: the vendor serves
 * its depth copies of the newest captures.  Paced driver (10 ms per DQBUF). */
static void check_fresh_after_pause(int vbs, int need_two)
{
    IMPFSChnAttr a = attr_for(640, 360, vbs);
    static const unsigned int pause_ms[] = { 0, 150, 400, 1500, 3000 };
    IMPFrameInfo *fi = NULL;
    unsigned int k;

    fake_stock_dq = need_two == 2;      /* select always ready, DQBUF sleeps */
    fake_frame_budget = -1;
    fake_dqbuf_delay_us = 10000;
    fake_need_two = need_two;
    CHECK(IMP_FrameSource_CreateChn(0, &a) == 0, "fresh %d: create", vbs);
    CHECK(IMP_FrameSource_EnableChn(0) == 0, "fresh %d: enable", vbs);
    for (k = 0; k < sizeof(pause_ms) / sizeof(pause_ms[0]); k++) {
        unsigned int done, seq;
        uint64_t age, t_call;
        int r;

        sleep_ms(pause_ms[k]);
        fi = NULL;
        /* both references are taken right before the call: a host that
         * descheduled this thread after the call must not age the frame (#959) */
        done = frames_done();
        t_call = now_ms();
        r = IMP_FrameSource_GetFrame(0, &fi);
        CHECK(r == 0 && fi != NULL, "fresh %d: GetFrame after %u ms", vbs, pause_ms[k]);
        if (r != 0 || !fi)
            continue;
        seq = (unsigned int)(fi->timeStamp / 40000);
        /* age against the call: > 0 is a frame captured before the call */
        age = fake_done_ms[seq % 256] >= t_call ? 0 : t_call - fake_done_ms[seq % 256];
        /* captured after the pause began (a few 10 ms frames back at most) */
        CHECK((int)(done - seq) <= vbs + 1 && age < 100,
              "fresh %d%s: after a %u ms pause GetFrame gave frame %u (%llu ms old), newest %u (stale)",
              vbs, need_two == 2 ? " bank+stock" : need_two ? " bank" : "", pause_ms[k], seq, (unsigned long long)age, done);
        IMP_FrameSource_ReleaseFrame(0, fi);
    }
    fake_dqbuf_delay_us = 0;
    CHECK(IMP_FrameSource_DisableChn(0) == 0, "fresh %d: disable", vbs);
    fake_need_two = 0;
    fake_stock_dq = 0;
    CHECK(IMP_FrameSource_DestroyChn(0) == 0, "fresh %d: destroy", vbs);
    check_clean("fresh after pause");
}

static __attribute__((unused)) void test_fresh_after_pause(void)
{
    int two;

    for (two = 0; two < 3; two++) {
        check_fresh_after_pause(3, two);
        check_fresh_after_pause(4, two);
    }
}

#if defined(PLATFORM_T20)
/* #896: the T20/T10 worker waits for a frame in LISTEN_BUF like the vendor
 * frame_pooling_thread (no select, no DQBUF sleep), and DisableChn lets it
 * leave at the next frame before STREAMOFF, which does not end that wait. */
static void test_listen_buf(void)
{
    IMPFSChnAttr main_attr = attr_for(1920, 1080, 2);
    int listens, frames;
    uint64_t t0, dt;

    fake_listen_eintr = 0;
    CHECK(IMP_FrameSource_CreateChn(0, &main_attr) == 0, "create 0");
    CHECK(IMP_FrameSource_EnableChn(0) == 0, "enable 0");
    listens = fake_listens;
    frames = (int)fake_frames_done;
    for (t0 = now_ms(); now_ms() - t0 < 3000 &&
                        ((int)fake_frames_done - frames <= 5 || fake_listens - listens <= 5); )
        sleep_ms(10);           /* sanitizer builds run slowly */
    CHECK(fake_listens - listens > 5, "frames waited in LISTEN_BUF (%d)", fake_listens - listens);
    CHECK((int)fake_frames_done - frames > 5, "frames flow (%d)", (int)fake_frames_done - frames);
    t0 = now_ms();
    CHECK(IMP_FrameSource_DisableChn(0) == 0, "disable 0");
    dt = now_ms() - t0;
    CHECK(dt < 900, "disable with frames flowing took %llu ms", (unsigned long long)dt);
    sleep_ms(50);
    CHECK(fake_listen_eintr == 0, "no worker left in LISTEN_BUF after STREAMOFF");
    /* no frame at all (sensor stalled): the worker sleeps in LISTEN_BUF;
     * DisableChn must still return (wait, STREAMOFF, cancel fallback) */
    fake_frame_budget = 0;
    CHECK(IMP_FrameSource_EnableChn(0) == 0, "enable 0 without frames");
    sleep_ms(50);
    t0 = now_ms();
    CHECK(IMP_FrameSource_DisableChn(0) == 0, "disable 0 without frames");
    dt = now_ms() - t0;
    CHECK(dt < 2500, "disable without frames took %llu ms", (unsigned long long)dt);
    fake_frame_budget = -1;
    CHECK(IMP_FrameSource_DestroyChn(0) == 0, "destroy 0");
    check_clean("listen_buf");
}
#endif

#if defined(PLATFORM_T20)
/* #916/#918: the push encoder (openimp_p2_encoder.c OpenIMP_FS_PushEncode)
 * as the capture worker sees it: the frame goes to an Encoder-N thread
 * that skips it (output rate below the sensor rate) and gives back the
 * ready frames up to the kicked one, unless another reader pulls the
 * channel.  Off (returns 0, nothing kicked) outside these tests. */
extern unsigned int VBMReadyTag(int chn);
extern int VBMExpireReadyUpTo(int chn, unsigned int tag);
extern int VBMFrameReaderActive(int chn);
extern int VBMExpireReady(int chn, uint32_t max_age_ms, int query);
static int fake_push, fake_push_probe, probe_keep = -1, probe_left = -1,
           probe_give = -1, probe_after = -1;
static unsigned int fake_push_kicks;
/* #922: the fake encode thread takes the frame from the ready queue like
 * the real one (VBMGetFrame) and counts it per channel */
static int fake_push_take;
static unsigned int push_kicks_chn[2], push_taken_chn[2];

int OpenIMP_FS_PushEncode(int source_channel)
{
    unsigned int tag;

    if (!__atomic_load_n(&fake_push, __ATOMIC_ACQUIRE))
        return 0;
    __atomic_add_fetch(&fake_push_kicks, 1u, __ATOMIC_RELAXED);
    tag = VBMReadyTag(source_channel);
    if (__atomic_exchange_n(&fake_push_probe, 0, __ATOMIC_ACQ_REL)) {
        /* the frame just published carries `tag`: an older tag keeps it */
        probe_keep = VBMExpireReadyUpTo(source_channel, tag - 1u);
        probe_left = VBMExpireReady(source_channel, 0u, 1);
        probe_give = VBMExpireReadyUpTo(source_channel, tag);
        probe_after = VBMExpireReady(source_channel, 0u, 1);
        return 1;
    }
    if (__atomic_load_n(&fake_push_take, __ATOMIC_ACQUIRE) &&
        source_channel >= 0 && source_channel < 2) {
        void *f = NULL;

        __atomic_add_fetch(&push_kicks_chn[source_channel], 1u, __ATOMIC_RELAXED);
        while (VBMGetFrame(source_channel, &f) == 0 && f) {
            __atomic_add_fetch(&push_taken_chn[source_channel], 1u, __ATOMIC_RELAXED);
            VBMReleaseFrame(source_channel, f);
            f = NULL;
        }
        return 0;
    }
    if (!VBMFrameReaderActive(source_channel))
        (void)VBMExpireReadyUpTo(source_channel, tag);
    return 1;
}

extern void VBMNotePull(int chn);

/* the application polls the push encoder (PollingStream marks the pull) */
static void sleep_polling(unsigned int ms)
{
    unsigned int t;

    for (t = 0; t < ms; t += 10) {
        VBMNotePull(0);
        sleep_ms(10);
    }
}

static int push_reader_stop;
static unsigned int push_reader_got, push_reader_fail, push_reader_stale;

static void *push_reader(void *arg)
{
    (void)arg;
    while (!__atomic_load_n(&push_reader_stop, __ATOMIC_RELAXED)) {
        IMPFrameInfo *fi = NULL;

        if (IMP_FrameSource_GetFrame(0, &fi) == 0 && fi) {
            unsigned int seq = (unsigned int)(fi->timeStamp / 40000);

            if (frames_done() - seq > 3u)
                __atomic_add_fetch(&push_reader_stale, 1u, __ATOMIC_RELAXED);
            __atomic_add_fetch(&push_reader_got, 1u, __ATOMIC_RELAXED);
            IMP_FrameSource_ReleaseFrame(0, fi);
        } else {
            __atomic_add_fetch(&push_reader_fail, 1u, __ATOMIC_RELAXED);
        }
        sleep_ms(100);              /* a snapshot / motion reader */
    }
    return NULL;
}

/* The worker waits in LISTEN_BUF after a kick; a slow GetFrame reader next
 * to the push encoder keeps the #420 ready-age path, so the bank ring keeps
 * running (frames complete far faster than the reader pulls) and every
 * GetFrame gets a current frame. */
static void test_push_reader(void)
{
    IMPFSChnAttr a = attr_for(640, 360, 2);
    unsigned int f0, done, kicks;
    pthread_t thread;

    fake_stock_dq = 1;
    fake_need_ring = 1;
    fake_frame_budget = -1;
    CHECK(IMP_FrameSource_CreateChn(0, &a) == 0, "push reader: create");
    __atomic_store_n(&fake_push_probe, 1, __ATOMIC_RELEASE);
    __atomic_store_n(&fake_push, 1, __ATOMIC_RELEASE);
    VBMNotePull(0);
    CHECK(IMP_FrameSource_EnableChn(0) == 0, "push reader: enable");
    /* no reader: the encode thread gives every frame back at once */
    f0 = frames_done();
    kicks = __atomic_load_n(&fake_push_kicks, __ATOMIC_RELAXED);
    sleep_polling(300);
    CHECK(probe_keep == 0 && probe_left >= 1 && probe_give >= 1 && probe_after == 0,
          "push reader: tag give-back keeps the unkicked frame (keep %d left %d give %d after %d)",
          probe_keep, probe_left, probe_give, probe_after);
    CHECK(frames_done() - f0 >= 20, "push reader: frames flow without a reader (%u)", frames_done() - f0);
    CHECK(__atomic_load_n(&fake_push_kicks, __ATOMIC_RELAXED) - kicks >= 20, "push reader: frames kicked");
    /* a GetFrame reader every 100 ms next to it */
    __atomic_store_n(&push_reader_stop, 0, __ATOMIC_RELAXED);
    __atomic_store_n(&push_reader_got, 0, __ATOMIC_RELAXED);
    __atomic_store_n(&push_reader_fail, 0, __ATOMIC_RELAXED);
    __atomic_store_n(&push_reader_stale, 0, __ATOMIC_RELAXED);
    pthread_create(&thread, NULL, push_reader, NULL);
    sleep_polling(150);
    f0 = frames_done();
    sleep_polling(1000);
    done = frames_done() - f0;
    __atomic_store_n(&push_reader_stop, 1, __ATOMIC_RELAXED);
    pthread_join(thread, NULL);
    CHECK(__atomic_load_n(&push_reader_got, __ATOMIC_RELAXED) >= 8 &&
          __atomic_load_n(&push_reader_fail, __ATOMIC_RELAXED) == 0,
          "push reader: GetFrame got %u, failed %u",
          __atomic_load_n(&push_reader_got, __ATOMIC_RELAXED),
          __atomic_load_n(&push_reader_fail, __ATOMIC_RELAXED));
    CHECK(__atomic_load_n(&push_reader_stale, __ATOMIC_RELAXED) == 0,
          "push reader: %u stale frames", __atomic_load_n(&push_reader_stale, __ATOMIC_RELAXED));
    CHECK(done >= 25, "push reader: %u frames in 1 s with a reader every 100 ms (bank ring held by parked frames)", done);
    __atomic_store_n(&fake_push, 0, __ATOMIC_RELEASE);
    fake_need_ring = 0;
    fake_stock_dq = 0;
    CHECK(IMP_FrameSource_DisableChn(0) == 0, "push reader: disable");
    CHECK(IMP_FrameSource_DestroyChn(0) == 0, "push reader: destroy");
    check_clean("push reader");
}
#endif

#if defined(PLATFORM_T20)
/* #922: GetFrame on a channel with a frame depth next to a bound encoder
 * at full rate, two channels.  Vendor libimp 3.12.0 copies every frame into
 * the depth list before the encoder gets it, so both get every frame; the
 * old OpenIMP split one ready queue between them. */
struct depth_rd {
    int chn, stop;
    unsigned int got, distinct, fail, bad;
};

static void *depth_reader(void *arg)
{
    struct depth_rd *r = arg;
    int64_t last = -1;

    while (!__atomic_load_n(&r->stop, __ATOMIC_RELAXED)) {
        IMPFrameInfo *fi = NULL;

        if (IMP_FrameSource_GetFrame(r->chn, &fi) == 0 && fi) {
            const uint8_t *p = (const uint8_t *)(uintptr_t)fi->virAddr;

            r->got++;
            if (fi->timeStamp != last)
                r->distinct++;
            last = fi->timeStamp;
            /* the copy: compact NV12, no physical address, readable */
            if (fi->phyAddr != 0 || p == NULL ||
                fi->size != fi->width * fi->height * 3u / 2u)
                r->bad++;
            else
                (void)*(volatile const uint8_t *)(p + fi->size - 1u);
            IMP_FrameSource_ReleaseFrame(r->chn, fi);
        } else {
            r->fail++;
        }
    }
    return NULL;
}

/* the application polls both encoders (PollingStream marks the pull) */
static void sleep_polling2(unsigned int ms)
{
    unsigned int t;

    for (t = 0; t < ms; t += 10) {
        VBMNotePull(0);
        VBMNotePull(1);
        sleep_ms(10);
    }
}

static void test_depth_copy(void)
{
    IMPFSChnAttr a0 = attr_for(1280, 720, 2), a1 = attr_for(640, 360, 2);
    struct depth_rd rd[2];
    pthread_t th[2];
    unsigned int k0[2], t0[2], kicks[2], taken[2];
    int c;

    fake_dqbuf_delay_us = 10000;    /* ~100 frames/s per channel */
    CHECK(IMP_FrameSource_CreateChn(0, &a0) == 0, "depth copy: create 0");
    CHECK(IMP_FrameSource_CreateChn(1, &a1) == 0, "depth copy: create 1");
    CHECK(IMP_FrameSource_SetFrameDepth(0, 1) == 0 &&
          IMP_FrameSource_SetFrameDepth(1, 1) == 0, "depth copy: depth 1");
    /* vendor: a second SetFrameDepth > 0 keeps the list */
    CHECK(IMP_FrameSource_SetFrameDepth(1, 3) == 0, "depth copy: depth again");
    __atomic_store_n(&fake_push_take, 1, __ATOMIC_RELEASE);
    __atomic_store_n(&fake_push, 1, __ATOMIC_RELEASE);
    CHECK(IMP_FrameSource_EnableChn(0) == 0 && IMP_FrameSource_EnableChn(1) == 0,
          "depth copy: enable");
    memset(rd, 0, sizeof(rd));
    for (c = 0; c < 2; c++) {
        rd[c].chn = c;
        pthread_create(&th[c], NULL, depth_reader, &rd[c]);
    }
    sleep_polling2(200);
    for (c = 0; c < 2; c++) {
        k0[c] = __atomic_load_n(&push_kicks_chn[c], __ATOMIC_RELAXED);
        t0[c] = __atomic_load_n(&push_taken_chn[c], __ATOMIC_RELAXED);
        rd[c].distinct = 0;
    }
    sleep_polling2(1000);
    for (c = 0; c < 2; c++) {
        kicks[c] = __atomic_load_n(&push_kicks_chn[c], __ATOMIC_RELAXED) - k0[c];
        taken[c] = __atomic_load_n(&push_taken_chn[c], __ATOMIC_RELAXED) - t0[c];
    }
    for (c = 0; c < 2; c++) {
        __atomic_store_n(&rd[c].stop, 1, __ATOMIC_RELAXED);
        pthread_join(th[c], NULL);
    }
    for (c = 0; c < 2; c++) {
        CHECK(kicks[c] >= 30, "depth copy: chn%d %u frames in 1 s", c, kicks[c]);
        CHECK(taken[c] + 2u >= kicks[c],
              "depth copy: chn%d encoder got %u of %u frames", c, taken[c], kicks[c]);
        CHECK(rd[c].distinct * 10u >= kicks[c] * 8u,
              "depth copy: chn%d GetFrame got %u of %u frames", c, rd[c].distinct, kicks[c]);
        CHECK(rd[c].bad == 0, "depth copy: chn%d %u bad copies", c, rd[c].bad);
    }
    /* all nodes held: the next GetFrame waits the vendor 2 s and fails */
    {
        IMPFrameInfo *f1 = NULL, *f2 = NULL;
        uint64_t t;

        CHECK(IMP_FrameSource_GetFrame(1, &f1) == 0 && f1, "depth copy: hold");
        t = now_ms();
        CHECK(IMP_FrameSource_GetFrame(1, &f2) == -1 && f2 == NULL,
              "depth copy: second frame with depth 1");
        t = now_ms() - t;
        CHECK(t >= 1800 && t < 3000, "depth copy: wait %llu ms", (unsigned long long)t);
        CHECK(IMP_FrameSource_ReleaseFrame(1, f1) == 0, "depth copy: release");
        CHECK(IMP_FrameSource_GetFrame(1, &f2) == 0 && f2, "depth copy: after release");
        IMP_FrameSource_ReleaseFrame(1, f2);
    }
    /* no encoder pulls (push encoder, or none bound): the pool's pull-idle
     * recycle must not starve the depth list (QEMU T10 2026-11-26: every
     * GetFrame timed out) */
    __atomic_store_n(&fake_push_take, 0, __ATOMIC_RELEASE);
    __atomic_store_n(&fake_push, 0, __ATOMIC_RELEASE);
    sleep_ms(1500);
    {
        int n, ok = 0;
        int64_t last = -1;

        for (n = 0; n < 5; n++) {
            IMPFrameInfo *f = NULL;

            if (IMP_FrameSource_GetFrame(1, &f) == 0 && f) {
                ok += f->timeStamp != last;
                last = f->timeStamp;
                IMP_FrameSource_ReleaseFrame(1, f);
            }
        }
        CHECK(ok == 5, "depth copy: %d of 5 frames without a pulling encoder", ok);
    }
    /* depth 0: GetFrame pulls the capture pool again */
    CHECK(IMP_FrameSource_SetFrameDepth(0, 0) == 0, "depth copy: depth 0");
    {
        IMPFrameInfo *f = NULL;

        __atomic_store_n(&fake_push_take, 0, __ATOMIC_RELEASE);
        __atomic_store_n(&fake_push, 0, __ATOMIC_RELEASE);
        CHECK(IMP_FrameSource_GetFrame(0, &f) == 0 && f && f->phyAddr != 0,
              "depth copy: depth 0 pool frame");
        if (f)
            IMP_FrameSource_ReleaseFrame(0, f);
    }
    CHECK(IMP_FrameSource_DisableChn(1) == 0 && IMP_FrameSource_DisableChn(0) == 0,
          "depth copy: disable");
    CHECK(IMP_FrameSource_DestroyChn(1) == 0 && IMP_FrameSource_DestroyChn(0) == 0,
          "depth copy: destroy");
    fake_dqbuf_delay_us = 0;
    check_clean("depth copy");
}
#endif

#if !defined(PLATFORM_T20)
/* #932: T21/T23/T30/T31 vendor libimp (1.0.33 / 1.3.0 / 1.0.5 / 1.1.6) copy
 * every frame of a depth channel into the depth list before the bound
 * encoder gets it (on_framesource_group_data_update / T31 FUN_000aa654), so
 * a GetFrame reader and an encoder that pulls the capture pool (VBMGetFrame)
 * both get every frame.  The old code shared the ready queue between them. */
extern void VBMNotePull(int chn);
extern int VBMGetFrame(int chn, void **frame);
extern int VBMReleaseFrame(int chn, void *frame);
static int dp_stop;
static unsigned int dp_enc, dp_gf, dp_gf_bad;

static void *dp_encoder(void *arg)
{
    (void)arg;
    while (!__atomic_load_n(&dp_stop, __ATOMIC_RELAXED)) {
        void *frame = NULL;

        VBMNotePull(0);
        if (VBMGetFrame(0, &frame) == 0 && frame) {
            __atomic_add_fetch(&dp_enc, 1u, __ATOMIC_RELAXED);
            VBMReleaseFrame(0, frame);
        } else {
            sleep_ms(1);
        }
    }
    return NULL;
}

static void *dp_reader(void *arg)
{
    (void)arg;
    while (!__atomic_load_n(&dp_stop, __ATOMIC_RELAXED)) {
        IMPFrameInfo *fi = NULL;

        if (IMP_FrameSource_GetFrame(0, &fi) == 0 && fi) {
            if (fi->phyAddr != 0 || fi->virAddr == 0 ||
                fi->size != fi->width * fi->height * 3u / 2u)
                __atomic_add_fetch(&dp_gf_bad, 1u, __ATOMIC_RELAXED);
            else
                (void)*(volatile const uint8_t *)(uintptr_t)(fi->virAddr + fi->size - 1u);
            __atomic_add_fetch(&dp_gf, 1u, __ATOMIC_RELAXED);
            IMP_FrameSource_ReleaseFrame(0, fi);
        }
    }
    return NULL;
}

static void test_depth_copy_pull(void)
{
    IMPFSChnAttr a = attr_for(640, 360, 2);
    pthread_t te, tr;
    unsigned int f0, made, e0, g0;
    IMPFrameInfo *f = NULL;

    fake_dqbuf_delay_us = 10000;            /* ~100 frames/s */
    CHECK(IMP_FrameSource_CreateChn(0, &a) == 0, "depth pull: create");
    CHECK(IMP_FrameSource_SetFrameDepth(0, 2) == 0, "depth pull: depth 2");
    CHECK(IMP_FrameSource_EnableChn(0) == 0, "depth pull: enable");
    __atomic_store_n(&dp_stop, 0, __ATOMIC_RELAXED);
    dp_enc = dp_gf = dp_gf_bad = 0;
    pthread_create(&te, NULL, dp_encoder, NULL);
    pthread_create(&tr, NULL, dp_reader, NULL);
    sleep_ms(300);
    f0 = frames_done();
    e0 = __atomic_load_n(&dp_enc, __ATOMIC_RELAXED);
    g0 = __atomic_load_n(&dp_gf, __ATOMIC_RELAXED);
    sleep_ms(1000);
    made = frames_done() - f0;
    if (made < 30u) {
        /* guard (#1215, 2026-12-05): a loaded host (parallel cross builds)
         * gave 27 frames in the 1 s window; measure one more window and
         * judge that one before failing */
        f0 = frames_done();
        e0 = __atomic_load_n(&dp_enc, __ATOMIC_RELAXED);
        g0 = __atomic_load_n(&dp_gf, __ATOMIC_RELAXED);
        sleep_ms(1000);
        made = frames_done() - f0;
    }
    e0 = __atomic_load_n(&dp_enc, __ATOMIC_RELAXED) - e0;
    g0 = __atomic_load_n(&dp_gf, __ATOMIC_RELAXED) - g0;
    __atomic_store_n(&dp_stop, 1, __ATOMIC_RELAXED);
    pthread_join(te, NULL);
    pthread_join(tr, NULL);
    CHECK(made >= 30, "depth pull: %u frames in 1 s", made);
    CHECK(e0 * 10u >= made * 8u, "depth pull: encoder got %u of %u", e0, made);
    CHECK(g0 * 10u >= made * 8u, "depth pull: GetFrame got %u of %u", g0, made);
    CHECK(dp_gf_bad == 0, "depth pull: %u bad copies", dp_gf_bad);
    /* SetFrameDepthCopyType(1) (before the depth): no copy, the capture
     * frame as before */
    CHECK(IMP_FrameSource_SetFrameDepth(0, 0) == 0, "depth pull: depth 0 first");
    CHECK(IMP_FrameSource_SetFrameDepthCopyType(0, 1) == 0, "depth pull: no-copy type");
    CHECK(IMP_FrameSource_SetFrameDepth(0, 2) == 0, "depth pull: depth again");
    sleep_ms(50);
    CHECK(IMP_FrameSource_GetFrame(0, &f) == 0 && f && f->phyAddr != 0,
          "depth pull: no-copy GetFrame hands out the pool frame");
    if (f)
        IMP_FrameSource_ReleaseFrame(0, f);
    CHECK(IMP_FrameSource_SetFrameDepth(0, 0) == 0, "depth pull: depth 0 no-copy");
    CHECK(IMP_FrameSource_SetFrameDepthCopyType(0, 0) == 0, "depth pull: copy type back");
    CHECK(IMP_FrameSource_DisableChn(0) == 0, "depth pull: disable");
    CHECK(IMP_FrameSource_DestroyChn(0) == 0, "depth pull: destroy");
    fake_dqbuf_delay_us = 0;
    check_clean("depth pull");
}
#endif

#if !defined(PLATFORM_T20) && (defined(PLATFORM_T21) || defined(PLATFORM_T23) || defined(PLATFORM_T31))
/* #1478: GetFrame is the only reader of a depth channel (no encoder pulls
 * the capture pool).  Vendor T23 1.3.0 on_framesource_group_data_update
 * 0x84f6c copies the frame into the depth list and the frame goes back to
 * the driver at once.  The old code marked the pool as pulled before every
 * DQBUF (VBMNotePull), so the captured frame stayed in the ready queue and,
 * with two buffers and a bank ring that needs both (T23 .30 ch0 nrVBs 2),
 * capture stalled: GetFrame(0) got 2 of 5 frames in 6 s on the device. */
static void test_depth_getframe_only(void)
{
    IMPFSChnAttr a = attr_for(640, 360, 2);
    pthread_t tr;
    unsigned int f0, made, g0;

    fake_dqbuf_delay_us = 10000;            /* ~100 frames/s */
    fake_need_two = 1;                      /* bank ring: nothing completes with one buffer */
    CHECK(IMP_FrameSource_CreateChn(0, &a) == 0, "depth only: create");
    CHECK(IMP_FrameSource_EnableChn(0) == 0, "depth only: enable");
    CHECK(IMP_FrameSource_SetFrameDepth(0, 2) == 0, "depth only: depth 2 (after EnableChn, as apitest)");
    __atomic_store_n(&dp_stop, 0, __ATOMIC_RELAXED);
    dp_gf = dp_gf_bad = 0;
    pthread_create(&tr, NULL, dp_reader, NULL);
    sleep_ms(300);
    f0 = frames_done();
    g0 = __atomic_load_n(&dp_gf, __ATOMIC_RELAXED);
    sleep_ms(1000);
    made = frames_done() - f0;
    if (made < 30u) {               /* loaded host: judge a second window (#1215 guard) */
        f0 = frames_done();
        g0 = __atomic_load_n(&dp_gf, __ATOMIC_RELAXED);
        sleep_ms(1000);
        made = frames_done() - f0;
    }
    g0 = __atomic_load_n(&dp_gf, __ATOMIC_RELAXED) - g0;
    __atomic_store_n(&dp_stop, 1, __ATOMIC_RELAXED);
    pthread_join(tr, NULL);
    CHECK(made >= 30, "depth only: %u frames in 1 s (capture must not stall)", made);
    CHECK(g0 * 10u >= made * 7u, "depth only: GetFrame got %u of %u", g0, made);
    CHECK(dp_gf_bad == 0, "depth only: %u bad copies", dp_gf_bad);
    CHECK(IMP_FrameSource_SetFrameDepth(0, 0) == 0, "depth only: depth 0");
    CHECK(IMP_FrameSource_DisableChn(0) == 0, "depth only: disable");
    CHECK(IMP_FrameSource_DestroyChn(0) == 0, "depth only: destroy");
    fake_need_two = 0;
    fake_dqbuf_delay_us = 0;
    check_clean("depth only");
}
#endif

#if defined(PLATFORM_T31)
/* #2303: a T31 frame rotated 90 degrees (640x360 -> 360x640) has pitch
 * ALIGN16(360) = 368 and its chroma at 368*640. The depth copy
 * (GetFrame with depth 1) and SnapFrame must pack it line by line. The
 * capture buffers keep the address pattern (rotate spares: the rotation
 * goes into a spare), so the expected picture is rotate(pattern). */
static int rot_expect(uint32_t addr, uint8_t *out, int mode)
{
    const uint32_t w = 640, h = 360, ow = 360, oh = 640, op = 368;
    size_t src_size = (size_t)w * 368 * 3 / 2, o;
    uint8_t *src = malloc(src_size), *rot = calloc(1, (size_t)op * oh * 3 / 2);
    uint32_t y;

    if (!src || !rot)
        abort();
    for (o = 0; o < src_size; o++)
        src[o] = pattern_at((uintptr_t)addr + o);
    if (nv12_rotate(src, rot, w, h, mode) != 0)
        return -1;
    for (y = 0; y < oh; y++)
        memcpy(out + (size_t)y * ow, rot + (size_t)y * op, ow);
    for (y = 0; y < oh / 2; y++)
        memcpy(out + (size_t)ow * oh + (size_t)y * ow,
               rot + (size_t)op * oh + (size_t)y * op, ow);
    free(src);
    free(rot);
    return 0;
}

static void test_rotate_pitch_copy(void)
{
    IMPFSChnAttr a = attr_for(640, 360, 2);
    const size_t fsz = 360u * 640u * 3u / 2u;
    uint8_t *want[2] = { malloc(fsz), malloc(fsz) }, *snap = malloc(fsz);
    uint32_t addr[2] = { 0, 0 };
    IMPFrameInfo *fi = NULL, info;
    int fd, i, ok, tries, match;

    if (!want[0] || !want[1] || !snap)
        abort();
    CHECK(IMP_FrameSource_CreateChn(0, &a) == 0, "rot pitch: create");
    CHECK(IMP_FrameSource_SetChnRotate(0, NV12_ROT_90_CW, 640, 360) == 0,
          "rot pitch: SetChnRotate 640x360");
    /* no frame completes until the capture buffers hold the pattern (a
     * parked pool from an earlier test keeps its old contents) */
    fake_frame_budget = 0;
    CHECK(IMP_FrameSource_EnableChn(0) == 0, "rot pitch: enable");
    pthread_mutex_lock(&fake_lock);
    for (fd = 0; fd < FAKE_FDS; fd++)
        if (fake[fd].open && fake[fd].streaming)
            break;
    if (fd < FAKE_FDS)
        for (i = 0; i < 2; i++)
            addr[i] = fake[fd].idx_addr[i];
    pthread_mutex_unlock(&fake_lock);
    CHECK(addr[0] && addr[1], "rot pitch: capture addresses");
    for (i = 0; i < 2; i++) {
        size_t o, n = 640u * 368u * 3u / 2u;

        if (!addr[i])
            continue;
        for (o = 0; o < n; o++)
            ((uint8_t *)(uintptr_t)addr[i])[o] = pattern_at((uintptr_t)addr[i] + o);
        CHECK(rot_expect(addr[i], want[i], NV12_ROT_90_CW) == 0, "rot pitch: ref");
    }
    fake_frame_budget = -1;

    /* depth copy */
    CHECK(IMP_FrameSource_SetFrameDepth(0, 1) == 0, "rot pitch: depth 1");
    for (tries = 0, ok = 0; tries < 6 && ok < 3; tries++) {
        fi = NULL;
        if (IMP_FrameSource_GetFrame(0, &fi) != 0 || !fi)
            continue;
        CHECK(fi->width == 360 && fi->height == 640, "rot pitch: depth frame %ux%u",
              fi->width, fi->height);
        match = fi->index < 2 && fi->size == fsz && fi->virAddr &&
                memcmp((void *)(uintptr_t)fi->virAddr, want[fi->index], fsz) == 0;
        CHECK(match, "rot pitch: depth copy of idx %u differs from the packed rotated frame",
              fi->index);
        ok++;
        IMP_FrameSource_ReleaseFrame(0, fi);
    }
    CHECK(ok >= 3, "rot pitch: %d depth frames", ok);
    CHECK(IMP_FrameSource_SetFrameDepth(0, 0) == 0, "rot pitch: depth 0");

    /* SnapFrame */
    memset(&info, 0, sizeof(info));
    CHECK(IMP_FrameSource_SnapFrame(0, PIX_FMT_NV12, 640, 360, snap, &info) == 0,
          "rot pitch: SnapFrame");
    CHECK(info.width == 360 && info.height == 640, "rot pitch: snap %ux%u",
          info.width, info.height);
    CHECK(memcmp(snap, want[0], fsz) == 0 || memcmp(snap, want[1], fsz) == 0,
          "rot pitch: SnapFrame differs from the packed rotated frame");

    CHECK(IMP_FrameSource_DisableChn(0) == 0, "rot pitch: disable");
    CHECK(IMP_FrameSource_SetChnRotate(0, 0, 0, 0) == 0, "rot pitch: rotate off");
    CHECK(IMP_FrameSource_DestroyChn(0) == 0, "rot pitch: destroy");
    free(want[0]);
    free(want[1]);
    free(snap);
    check_clean("rot pitch");
}
#endif

#if defined(PLATFORM_T20)
/* #2443: the picture and scaler heights reach GetChnAttr, S_FMT and
 * SET_SCALER as given.  Vendor 3.12.0 SetChnAttr (0x65494) checks the width only
 * (& 0xf, 0x654d4) and copies the structure. */
static void test_height_as_given(void)
{
    static const int size[][2] = {
        { 320, 180 }, { 480, 270 }, { 640, 350 }, { 640, 360 }, { 1920, 1080 },
    };

    for (size_t i = 0; i < sizeof(size) / sizeof(size[0]); i++) {
        int w = size[i][0], h = size[i][1];
        IMPFSChnAttr a = attr_for(w, h, 2), got;

        a.scaler.enable = 1;
        a.scaler.outwidth = w;
        a.scaler.outheight = h;
        memset(&got, 0, sizeof(got));
        memset(fake_fmt_t20, 0, sizeof(fake_fmt_t20));
        memset(fake_scaler_t20, 0, sizeof(fake_scaler_t20));
        CHECK(IMP_FrameSource_CreateChn(0, &a) == 0, "height %d: create", h);
        CHECK(IMP_FrameSource_SetChnAttr(0, &a) == 0, "height %d: set", h);
        CHECK(IMP_FrameSource_GetChnAttr(0, &got) == 0, "height %d: get", h);
        CHECK(memcmp(&got, &a, sizeof(a)) == 0,
              "height %d: GetChnAttr %dx%d scaler %dx%d", h, got.picWidth,
              got.picHeight, got.scaler.outwidth, got.scaler.outheight);
        CHECK(IMP_FrameSource_EnableChn(0) == 0, "height %d: enable", h);
        CHECK(fake_fmt_t20[1] == (uint32_t)w && fake_fmt_t20[2] == (uint32_t)h,
              "height %d: S_FMT %ux%u", h, fake_fmt_t20[1], fake_fmt_t20[2]);
        CHECK(fake_scaler_t20[0] == w && fake_scaler_t20[1] == h,
              "height %d: SET_SCALER %ux%u", h, fake_scaler_t20[0],
              fake_scaler_t20[1]);
        CHECK(IMP_FrameSource_DisableChn(0) == 0, "height %d: disable", h);
        CHECK(IMP_FrameSource_DestroyChn(0) == 0, "height %d: destroy", h);
    }
    check_clean("height as given");
}
#endif

#if defined(PLATFORM_T31) || defined(PLATFORM_T23)
/* #2313: IMPFSChnAttr.fcrop reaches SET_FMT as the vendor sends it
 * (T31 1.1.6 / T23 1.3.0 EnableChn: +0x5c enable byte, +0x60 top,
 * +0x64 left, +0x68 width, +0x6c height). */
static void test_fcrop_format(void)
{
    IMPFSChnAttr a = attr_for(1280, 720, 2);

    a.fcrop.enable = 5;                 /* the vendor sends enable != 0 */
    a.fcrop.left = 320;
    a.fcrop.top = 180;
    a.fcrop.width = 1280;
    a.fcrop.height = 720;
    memset(fake_fmt70, 0xee, sizeof(fake_fmt70));
    CHECK(IMP_FrameSource_CreateChn(0, &a) == 0, "fcrop: create");
    CHECK(IMP_FrameSource_EnableChn(0) == 0, "fcrop: enable");
    CHECK(fake_fmt70[0x5c / 4] == 1 && fake_fmt70[0x60 / 4] == 180 &&
          fake_fmt70[0x64 / 4] == 320 && fake_fmt70[0x68 / 4] == 1280 &&
          fake_fmt70[0x6c / 4] == 720,
          "fcrop: SET_FMT +0x5c..+0x6c = %u %u %u %u %u (want 1 180 320 1280 720)",
          fake_fmt70[0x5c / 4], fake_fmt70[0x60 / 4], fake_fmt70[0x64 / 4],
          fake_fmt70[0x68 / 4], fake_fmt70[0x6c / 4]);
    CHECK(IMP_FrameSource_DisableChn(0) == 0, "fcrop: disable");
    CHECK(IMP_FrameSource_DestroyChn(0) == 0, "fcrop: destroy");
    a.fcrop.enable = 0;
    CHECK(IMP_FrameSource_CreateChn(0, &a) == 0, "fcrop off: create");
    CHECK(IMP_FrameSource_EnableChn(0) == 0, "fcrop off: enable");
    CHECK(fake_fmt70[0x5c / 4] == 0, "fcrop off: enable word %u", fake_fmt70[0x5c / 4]);
    CHECK(IMP_FrameSource_DisableChn(0) == 0, "fcrop off: disable");
    CHECK(IMP_FrameSource_DestroyChn(0) == 0, "fcrop off: destroy");
    check_clean("fcrop");
}
#endif

#if !defined(PLATFORM_T20) && (defined(PLATFORM_T21) || defined(PLATFORM_T23))
/* #2314 / #2304: SetChnAttr on an enabled channel (vendor T21 1.0.33
 * 0x5ce54, T23 1.3.0 0x877b8): another picture size -1, the same crop /
 * scaler -1, a new crop goes to the driver (T21 0xc04c56d6 0x4c bytes,
 * T23 SET_FMT 0x70 bytes) and GetChnAttr reports it. */
/* #2304: vendor check_framesource_chn_attr (T21 0x59bb0, T23) */
static void test_attr_check(void)
{
    static const struct {
        int w, h, ce, cl, ct, cw, ch, se, sw, sh, want;
    } c[] = {
        { 640, 360, 0, 0, 0, 0, 0, 1, 640, 360, 0 },
        { 640, 360, 1, 16, 8, 640, 360, 1, 1280, 720, 0 },
        { 640, 360, 1, 640, 360, 640, 360, 1, 1280, 720, 0 },
        { 640, 360, 1, 2, 2, 640, 360, 0, 0, 0, 0 },
        { 1600, 900, 0, 0, 0, 0, 0, 1, 1600, 900, 0 },    /* ours: any height */
        { 640, 360, 0, 0, 0, 0, 0, 1, 1280, 720, -1 },    /* scaler != picture */
        { 640, 360, 1, 0, 0, 320, 360, 1, 1280, 720, -1 },    /* crop != picture */
        { 640, 360, 1, 642, 0, 640, 360, 1, 1280, 720, -1 },  /* crop outside */
        { 640, 360, 1, 1, 0, 640, 360, 1, 1280, 720, -1 },    /* odd place */
        { 640, 360, 1, 0, 0, 640, 360, 1, 1282, 720, -1 },    /* scaler & 3 */
        { 640, 4, 0, 0, 0, 0, 0, 0, 0, 0, -1 },
    };
    IMPFSChnAttr good = attr_for(640, 360, 2), g;

    CHECK(IMP_FrameSource_CreateChn(0, &good) == 0, "attr check: create");
    for (unsigned int i = 0; i < sizeof(c) / sizeof(c[0]); i++) {
        IMPFSChnAttr a = attr_for(c[i].w, c[i].h, 2);
        int rc;

        a.crop.enable = c[i].ce;
        a.crop.left = c[i].cl;
        a.crop.top = c[i].ct;
        a.crop.width = c[i].cw;
        a.crop.height = c[i].ch;
        a.scaler.enable = c[i].se;
        a.scaler.outwidth = c[i].sw;
        a.scaler.outheight = c[i].sh;
        CHECK(IMP_FrameSource_SetChnAttr(0, &good) == 0, "attr check: good");
        rc = IMP_FrameSource_SetChnAttr(0, &a);
        CHECK(rc == c[i].want, "attr check %u: SetChnAttr %d, want %d", i, rc, c[i].want);
        CHECK(IMP_FrameSource_GetChnAttr(0, &g) == 0 &&
              g.picWidth == (rc ? good.picWidth : a.picWidth) &&
              g.crop.left == (rc ? good.crop.left : a.crop.left),
              "attr check %u: a refused attribute was stored", i);
        rc = IMP_FrameSource_CreateChn(1, &a);
        CHECK(rc == c[i].want, "attr check %u: CreateChn %d, want %d", i, rc, c[i].want);
        if (rc == 0)
            CHECK(IMP_FrameSource_DestroyChn(1) == 0, "attr check: destroy 1");
    }
    CHECK(IMP_FrameSource_DestroyChn(0) == 0, "attr check: destroy");
    check_clean("attr check");
}

static void test_set_attr_running(void)
{
    IMPFSChnAttr a = attr_for(1280, 720, 2), b, g;
#if defined(PLATFORM_T21)
    const uint32_t req = 0xc04c56d6u, crop = 0x24 / 4, rate = 0x44 / 4;
#else
    const uint32_t req = 0xc07056c3u, crop = 0x34 / 4, rate = 0x54 / 4;
#endif

#if defined(PLATFORM_T23)
    a.fcrop.enable = 1;             /* must survive the update */
    a.fcrop.left = 32;
    a.fcrop.top = 16;
    a.fcrop.width = 1216;
    a.fcrop.height = 688;
#endif
    CHECK(IMP_FrameSource_CreateChn(0, &a) == 0, "live attr: create");
    b = a;
    b.picWidth = 640;
    b.picHeight = 360;
    CHECK(IMP_FrameSource_SetChnAttr(0, &b) == 0, "live attr: size change before enable");
    CHECK(IMP_FrameSource_SetChnAttr(0, &a) == 0, "live attr: size back before enable");
    CHECK(IMP_FrameSource_EnableChn(0) == 0, "live attr: enable");
    fake_live_n = 0;
    CHECK(IMP_FrameSource_SetChnAttr(0, &b) == -1,
          "live attr: size change of an enabled channel must fail");
    CHECK(IMP_FrameSource_GetChnAttr(0, &g) == 0 && g.picWidth == 1280 &&
          g.picHeight == 720, "live attr: size kept (%dx%d)", g.picWidth, g.picHeight);
    CHECK(IMP_FrameSource_SetChnAttr(0, &a) == -1,
          "live attr: unchanged crop/scaler must fail (vendor: no need to scale and crop)");
    CHECK(fake_live_n == 0, "live attr: %d driver updates for refused calls", fake_live_n);
    b = a;
    b.crop.enable = 1;
    b.crop.left = 16;
    b.crop.top = 8;
    b.crop.width = 1280;
    b.crop.height = 720;
    b.scaler.enable = 1;
    b.scaler.outwidth = 1920;
    b.scaler.outheight = 1080;
    b.nrVBs = 3;
    CHECK(IMP_FrameSource_SetChnAttr(0, &b) == 0, "live attr: crop change");
    CHECK(fake_live_n == 1 && fake_live_req == req,
          "live attr: %d updates, request 0x%x (want 1, 0x%x)", fake_live_n,
          fake_live_req, req);
    CHECK(fake_live_fmt[0] == 1 && fake_live_fmt[1] == 1280 && fake_live_fmt[2] == 720 &&
          fake_live_fmt[3] == 0x3231564eu && fake_live_fmt[7] == 8,
          "live attr: header %u %ux%u 0x%x cs %u", fake_live_fmt[0], fake_live_fmt[1],
          fake_live_fmt[2], fake_live_fmt[3], fake_live_fmt[7]);
    CHECK(fake_live_fmt[crop] == 1 && fake_live_fmt[crop + 1] == 8 &&
          fake_live_fmt[crop + 2] == 16 && fake_live_fmt[crop + 3] == 1280 &&
          fake_live_fmt[crop + 4] == 720 && fake_live_fmt[crop + 5] == 1 &&
          fake_live_fmt[crop + 6] == 1920 && fake_live_fmt[crop + 7] == 1080,
          "live attr: crop words %u top %u left %u %ux%u scaler %u",
          fake_live_fmt[crop], fake_live_fmt[crop + 1], fake_live_fmt[crop + 2],
          fake_live_fmt[crop + 3], fake_live_fmt[crop + 4], fake_live_fmt[crop + 5]);
    CHECK(fake_live_fmt[rate] == 0 && fake_live_fmt[rate + 1] == 1,
          "live attr: rate %u/%u", fake_live_fmt[rate], fake_live_fmt[rate + 1]);
#if defined(PLATFORM_T23)
    CHECK(fake_live_fmt[23] == 1 && fake_live_fmt[24] == 16 && fake_live_fmt[25] == 32 &&
          fake_live_fmt[26] == 1216 && fake_live_fmt[27] == 688,
          "live attr: frame crop %u %u %u %ux%u", fake_live_fmt[23], fake_live_fmt[24],
          fake_live_fmt[25], fake_live_fmt[26], fake_live_fmt[27]);
#endif
    CHECK(IMP_FrameSource_GetChnAttr(0, &g) == 0 && g.crop.enable == 1 &&
          g.crop.left == 16 && g.crop.width == 1280 && g.nrVBs == 3,
          "live attr: GetChnAttr crop %d %d %d nrVBs %d", g.crop.enable, g.crop.left,
          g.crop.width, g.nrVBs);
    CHECK(IMP_FrameSource_DisableChn(0) == 0, "live attr: disable");
    CHECK(IMP_FrameSource_DestroyChn(0) == 0, "live attr: destroy");
    check_clean("live attr");
}
#else
/* #2314: vendor T20 3.12.0 0x65494, T30 1.0.5 0xd08e8, T31 1.1.6 0x9d3b8:
 * SetChnAttr has no channel state, no crop/scaler check and no ioctl. It
 * stores the attributes and returns 0; the next EnableChn uses them. */
static void test_set_attr_store(void)
{
    IMPFSChnAttr a = attr_for(1280, 720, 2), b, g;

    CHECK(IMP_FrameSource_CreateChn(0, &a) == 0, "attr store: create");
    CHECK(IMP_FrameSource_EnableChn(0) == 0, "attr store: enable");
    fake_live_n = 0;
    CHECK(IMP_FrameSource_SetChnAttr(0, &a) == 0, "attr store: unchanged");
    b = a;
    b.picWidth = 640;
    b.picHeight = 360;
    b.crop.enable = 1;              /* a sensor window, larger than the picture */
    b.crop.left = 320;
    b.crop.top = 180;
    b.crop.width = 1280;
    b.crop.height = 720;
    b.scaler.enable = 1;
    b.scaler.outwidth = 640;
    b.scaler.outheight = 360;
    CHECK(IMP_FrameSource_SetChnAttr(0, &b) == 0, "attr store: size, crop and scaler");
    CHECK(IMP_FrameSource_GetChnAttr(0, &g) == 0 && !memcmp(&g, &b, sizeof(g)),
          "attr store: GetChnAttr %dx%d crop %d", g.picWidth, g.picHeight, g.crop.left);
    CHECK(fake_live_n == 0, "attr store: ioctl 0x%x to the running channel", fake_live_req);
    CHECK(IMP_FrameSource_DisableChn(0) == 0, "attr store: disable");
#if defined(PLATFORM_T20)
    /* crop first, then the scaler: the window goes out at the next enable */
    CHECK(IMP_FrameSource_EnableChn(0) == 0, "attr store: enable again");
    CHECK(fake_scaler_t20[0] == 640 && fake_scaler_t20[1] == 360,
          "attr store: scaler %ux%u", fake_scaler_t20[0], fake_scaler_t20[1]);
    CHECK(fake_crop_t20[1] == 320 && fake_crop_t20[2] == 180 &&
          fake_crop_t20[3] == 1280 && fake_crop_t20[4] == 720,
          "attr store: crop %u,%u %ux%u", fake_crop_t20[1], fake_crop_t20[2],
          fake_crop_t20[3], fake_crop_t20[4]);
    CHECK(IMP_FrameSource_DisableChn(0) == 0, "attr store: disable again");
#endif
    CHECK(IMP_FrameSource_DestroyChn(0) == 0, "attr store: destroy");
    CHECK(IMP_FrameSource_CreateChn(0, &b) == 0, "attr store: create with the window");
    CHECK(IMP_FrameSource_DestroyChn(0) == 0, "attr store: destroy 2");
    check_clean("attr store");
}
#endif

int main(void)
{
    /* rotate spares (opt-in on a device): the record / release paths */
    setenv("OPENIMP_FS_ROTATE_SPARES", "2", 1);
    report = fdopen(dup(2), "w");
    if (!report)
        return 1;
    setvbuf(report, NULL, _IOLBF, 0);
    if (!getenv("FS_TEST_VERBOSE")) {
        FILE *null = fopen("/dev/null", "w");

        if (!null)
            return 1;
        stdout = null;
        stderr = null;
    }
    /* FS_TEST_ONLY=name[,name...] runs a subset (e.g. against an old
     * library where an earlier test would crash) */
#define RUN(name) do {                                                  \
        const char *only = getenv("FS_TEST_ONLY");                      \
        if (!only || strstr(only, #name))                               \
            test_##name();                                              \
    } while (0)
    RUN(cycles);
    RUN(enable_failures);
    RUN(park);
    RUN(create_while_enabled);
    RUN(bad_channels);
    RUN(create_twice);
    RUN(high_fd);
    RUN(stale_release);
    RUN(qbuf_fail);
#if defined(PLATFORM_T31)
    RUN(ts_rebase);
#endif
#if defined(PLATFORM_T31) || defined(PLATFORM_T23)
    RUN(fcrop_format);
#endif
#if !defined(PLATFORM_T20) && (defined(PLATFORM_T21) || defined(PLATFORM_T23))
    RUN(attr_check);
    RUN(set_attr_running);
#else
    RUN(set_attr_store);
#endif
    RUN(getframe_wait);
    RUN(getframe_compact);
    RUN(pull_during_disable);
    RUN(depth_during_disable);
    RUN(disable_during_delivery);
    RUN(disable_during_dqbuf);
    RUN(single_pull_capture);
#if defined(PLATFORM_T20)
    RUN(height_as_given);
    RUN(listen_buf);
    RUN(push_reader);
    RUN(depth_copy);
#endif
#if !defined(PLATFORM_T20)
    RUN(depth_copy_pull);
#endif
#if !defined(PLATFORM_T20) && (defined(PLATFORM_T21) || defined(PLATFORM_T23) || defined(PLATFORM_T31))
    RUN(depth_getframe_only);
#endif
#if !defined(PLATFORM_T31)
    /* T31 stamps frames from its own clock (fs_frame_timestamp), the
     * check below reads the fake driver's frame number from the stamp */
    RUN(fresh_after_pause);
#endif
#if !defined(PLATFORM_T31)
    /* T31: timed frames and rotation limits differ (own tests) */
    RUN(delay_fifo);
    RUN(rotate);
#endif
#if defined(PLATFORM_T31)
    RUN(rotate_pitch_copy);
#endif
#if defined(PLATFORM_T31) || defined(PLATFORM_T30)
    RUN(ext_channel);
#endif
#if defined(PLATFORM_T30)
    RUN(format_abi);
#endif
#if defined(PLATFORM_T30) || defined(PLATFORM_T20)
    RUN(ivs_only_stock_dq);
    RUN(ivs_only_stock_dq_delay);
    RUN(ivs_after_reader);
#endif
    if (failures) {
        fprintf(report, "fs_lifecycle_test: %d failure(s)\n", failures);
        return 1;
    }
    fprintf(report, "fs_lifecycle_test: all passed\n");
    return 0;
}
