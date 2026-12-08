/* SPDX-License-Identifier: MIT */
/*
 * #1276: a T41 JPEG job over the IVDC (VPU1) holds helix_jpeg.lock across
 * its RUN ioctl.  The video channel's per-frame path asks whether the
 * Helix JPEG is available; when that waited for the lock, no VPU0 job and
 * no FrameSource re-queue happened while the JPEG job ran, the ISP stopped
 * feeding the IVDC and the JPEG job starved (device deadlock).  Vendor
 * libimp 1.2.5 never makes the group thread wait for the JPEG job
 * (jpeg_frame_thread 0x28ac).
 *
 * Here the fake RUN blocks until the "video" thread has submitted
 * VIDEO_JOBS jobs and released their frames, asking
 * OpenIMP_HelixJpeg_AvailableNoWait() before each one as
 * p2_copy_requested_jpeg_frames does.  With a waiting check the video
 * thread never gets there and the watchdog fails the test.  The locked
 * OpenIMP_HelixJpeg_Available() is shown to wait (that is the old path).
 */
#define _GNU_SOURCE
#include <assert.h>
#include <errno.h>
#include <pthread.h>
#include <semaphore.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <time.h>
#include <unistd.h>

#include "dma_alloc.h"
#include "hw_encoder.h"
#include "t30/helix_jpeg.h"
#include "t40/openimp_t41_ivdc.h"

#define FAKE_FD 0x5a5a
#define HELIX_RUN_T41 0xc03c6302u
#define VIDEO_JOBS 3
#define IVDC_SRC_Y 0x80000000u

static sem_t run_entered;
static sem_t run_release;
static int runs;

int __real_open(const char *path, int flags, ...);
int __wrap_open(const char *path, int flags, ...)
{
    if (!strcmp(path, "/dev/soc_vpu"))
        return FAKE_FD;
    return __real_open(path, flags, 0);
}

int __real_close(int fd);
int __wrap_close(int fd)
{
    return fd == FAKE_FD ? 0 : __real_close(fd);
}

int __real_ioctl(int fd, unsigned long request, ...);
int __wrap_ioctl(int fd, unsigned long request, void *arg)
{
    if (fd != FAKE_FD)
        return __real_ioctl(fd, request, arg);
    if ((unsigned int)request == HELIX_RUN_T41) {
        /* the VPU1 job: it ends only when the IVDC gets lines, i.e. when
         * the video path keeps running */
        runs++;
        sem_post(&run_entered);
        while (sem_wait(&run_release) != 0 && errno == EINTR)
            ;
        errno = ETIMEDOUT;
        return -1;
    }
    return 0; /* REQUEST / RELEASE */
}

/* buffers below 4 GiB: IMPDMABufferInfo holds 32-bit addresses */
static int fake_alloc(IMPDMABufferInfo *info, int size)
{
    void *p = mmap(NULL, (size_t)size, PROT_READ | PROT_WRITE,
                   MAP_PRIVATE | MAP_ANONYMOUS | MAP_32BIT, -1, 0);

    if (p == MAP_FAILED)
        return -1;
    memset(info, 0, sizeof(*info));
    info->virt_addr = (uint32_t)(uintptr_t)p;
    info->phys_addr = (uint32_t)(uintptr_t)p;
    info->size = (uint32_t)size;
    return 0;
}

int DMA_AllocDescriptor(IMPDMABufferInfo *info_out, int size, const char *tag)
{
    (void)tag;
    return fake_alloc(info_out, size);
}

int DMA_AllocDescriptorTop(IMPDMABufferInfo *info_out, int size,
                           const char *tag)
{
    (void)tag;
    return fake_alloc(info_out, size);
}

int DMA_FreePhys(uint32_t phys_addr)
{
    (void)phys_addr;
    return 0;
}

int DMA_RmemFlushCache(void *virt_addr, uint32_t size, int dir)
{
    (void)virt_addr; (void)size; (void)dir;
    return 0;
}

int DMA_RmemStats(size_t *used, size_t *size, size_t *largest_free)
{
    if (used)
        *used = 0;
    if (size)
        *size = 64u << 20;
    if (largest_free)
        *largest_free = 32u << 20;
    return 0;
}

int OpenIMP_T41_IvdcJpegBroken(void)
{
    return 0;
}

static void *jpeg_thread(void *arg)
{
    HelixJpegFrame frame;
    HWStreamBuffer stream;
    uint8_t qt[128];

    (void)arg;
    memset(&frame, 0, sizeof(frame));
    frame.phys_addr = IVDC_SRC_Y;   /* IVDC token: no memory */
    frame.width = 1920;
    frame.height = 1080;
    memset(qt, 8, sizeof(qt));
    memset(&stream, 0, sizeof(stream));
    (void)OpenIMP_HelixJpeg_EncodeEx(&frame, qt, &stream, NULL);
    return NULL;
}

static int locked_done;

static void *locked_check(void *arg)
{
    (void)arg;
    (void)OpenIMP_HelixJpeg_Available();
    __atomic_store_n(&locked_done, 1, __ATOMIC_RELEASE);
    return NULL;
}

/* The video channels' per-frame functions in openimp_p2_encoder.c must
 * use the lock-free check: the body of each may not call the locked one. */
static void check_video_path_source(void)
{
    static const char *const functions[] = {
        "static int p2_copy_requested_jpeg_frames(",
        "static int p2_jpeg_lend_wanted(",
        "static int p2_helix_jpeg_in_order(",
    };
    FILE *f = fopen(P2_ENCODER_SOURCE, "r");
    static char text[1 << 20];
    size_t n;
    unsigned int i;

    assert(f);
    n = fread(text, 1, sizeof(text) - 1, f);
    fclose(f);
    assert(n > 0 && n < sizeof(text) - 1);
    text[n] = 0;
    for (i = 0; i < sizeof(functions) / sizeof(functions[0]); i++) {
        const char *start = strstr(text, functions[i]);
        const char *end;
        const char *bad;

        assert(start);
        end = strstr(start, "\n}\n");
        assert(end);
        bad = strstr(start, "OpenIMP_HelixJpeg_Available()");
        if (bad && bad < end) {
            fprintf(stderr, "t41 helix ivdc no-wait test: FAIL, %s... calls "
                    "the locked OpenIMP_HelixJpeg_Available() (#1276)\n",
                    functions[i]);
            exit(1);
        }
    }
}

static void *watchdog(void *arg)
{
    (void)arg;
    sleep(10);
    fprintf(stderr, "t41 helix ivdc no-wait test: FAIL, the video path "
            "waited for the JPEG job (deadlock)\n");
    _exit(1);
}

int main(void)
{
    pthread_t jpeg, locked, dog;
    int video_jobs = 0, released = 0;
    int i;

    check_video_path_source();
    sem_init(&run_entered, 0, 0);
    sem_init(&run_release, 0, 0);
    setenv("OPENIMP_T41_IVDC_JPEG", "1", 1);
    setenv("OPENIMP_HELIX_JPEG_TIMEOUT_MS", "300", 1);
    pthread_create(&dog, NULL, watchdog, NULL);

    /* opened once (state 1) before the job, as on the first token */
    assert(OpenIMP_HelixJpeg_AvailableNoWait());

    pthread_create(&jpeg, NULL, jpeg_thread, NULL);
    while (sem_wait(&run_entered) != 0 && errno == EINTR)
        ;
    assert(runs == 1);

    /* the old, locked check waits for the job */
    pthread_create(&locked, NULL, locked_check, NULL);
    usleep(100000);
    assert(!__atomic_load_n(&locked_done, __ATOMIC_ACQUIRE));

    /* the video channel: one check per IVDC frame, then its VPU0 job and
     * the frame back to FrameSource, while the JPEG RUN is still blocked */
    for (i = 0; i < VIDEO_JOBS + 2; i++) {
        if (!OpenIMP_HelixJpeg_AvailableNoWait())
            break;
        video_jobs++;
        released++;
    }
    assert(video_jobs >= VIDEO_JOBS && released == video_jobs);
    assert(runs == 1);

    /* lines flow: the JPEG job ends (here with a timeout status) */
    sem_post(&run_release);
    pthread_join(jpeg, NULL);
    pthread_join(locked, NULL);
    assert(__atomic_load_n(&locked_done, __ATOMIC_ACQUIRE));

    /* the kill switch also applies to the lock-free check */
    setenv("OPENIMP_T41_IVDC_JPEG", "0", 1);
    assert(!OpenIMP_HelixJpeg_AvailableNoWait());

    printf("t41 helix ivdc no-wait test: ok (%d video jobs during one "
           "blocked JPEG RUN)\n", video_jobs);
    return 0;
}
