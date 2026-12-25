/* #2210 (review E3-01): lock order of the T32 / T33 encoder.  The FrameSource frame thread runs enc_sink with
 * enc_lock held; the E1 API (GetChnROI, InsertUserData, SetPadFrameAttr, ... in openimp_t32_enc_e1.c) holds e1_lock
 * and looks the channel up through OpenIMP_T32_EncChnQuery (enc_lock).  No path may take e1_lock under enc_lock.
 * One thread feeds frames into the real enc_sink of an H.264 channel (pad frames on: every source frame asks
 * for the pad state), one loops E1 calls for 3 s; both must then stop when asked (the old order deadlocked).  Build with -fsanitize=thread too
 * by hand (-fsanitize=thread on all objects): TSan reports a lock-order inversion without needing the hang. */
#define _GNU_SOURCE
#include <pthread.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <time.h>
#include <unistd.h>

#include "imp/imp_encoder.h"
#include "t32/openimp_t32_fs.h"
#include "t32/openimp_t32_hera.h"
#include "t32/openimp_t32_hera_h265.h"
#include "t32/openimp_t33_hera.h"
#include "t32/openimp_t32_vpu.h"

int enc_lock_e1_round(int chn, int pad);      /* enc_lock_e1.c */
int enc_sf_check(int chn, const uint32_t def[6], const uint32_t set[6], const uint32_t exp[6]);

static OpenIMP_T32_FrameSink sink;
static void *sink_ctx;
static volatile unsigned long n_sink, n_e1;
static volatile int stop, done;

/* ---- stubs of the FrameSource / VPU / HERA / rate-control layers -------------------------------------- */
int OpenIMP_FrameSource_RegisterSink(int devID, int grpID, OpenIMP_T32_FrameSink s, void *ctx)
{
    (void)devID; (void)grpID;
    sink = s;
    sink_ctx = ctx;
    return 0;
}
int OpenIMP_FrameSource_SrcRate(int fs_chn, uint32_t *num, uint32_t *den) { (void)fs_chn; *num = 25; *den = 1; return 0; }
int OpenIMP_T32_FsSourceOf(int devID, int grpID) { (void)devID; (void)grpID; return 0; }
int OpenIMP_T32_VpuBufAlloc(T32VpuBuf *b, uint32_t size, const char *tag)
{
    void *p;

    (void)tag;
    memset(b, 0, sizeof(*b));
    /* the buffer words are 32-bit (MIPS): memory below 2 GiB */
    p = mmap(NULL, size ? size : 4096, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS | MAP_32BIT, -1, 0);
    if (p == MAP_FAILED)
        return -1;
    b->dma.virt_addr = (uint32_t)(uintptr_t)p;
    b->dma.phys_addr = (uint32_t)(uintptr_t)p;
    b->size = size ? size : 4096;
    return 0;
}
/* the HERA buffer sizes (out words: the stubs must fill them) */
void t32_hera_aux_sizes(uint32_t width, uint32_t height, uint32_t size[4])
{
    (void)width; (void)height;
    size[0] = size[1] = size[2] = size[3] = 4096;
}
void t32_hera_h265_aux_sizes(uint32_t width, uint32_t height, uint32_t size[T32_HERA5_AUX])
{
    int i;

    (void)width; (void)height;
    for (i = 0; i < T32_HERA5_AUX; i++)
        size[i] = 4096;
}
uint32_t t33_hera_ring_bytes(uint32_t width, uint32_t height) { (void)width; (void)height; return 4096; }
void t33_hera_ring_layout(uint32_t width, uint32_t height, T33HeraRing *r) { (void)width; (void)height; memset(r, 0, sizeof(*r)); }
void OpenIMP_T32_VpuBufFree(T32VpuBuf *b)
{
    if (b->dma.virt_addr)
        munmap((void *)(uintptr_t)b->dma.virt_addr, b->size);
    memset(b, 0, sizeof(*b));
}
/* ---- the two threads ----------------------------------------------------------------------------------- */
static void *feed(void *arg)
{
    IMPFrameInfo f;

    (void)arg;
    memset(&f, 0, sizeof(f));
    f.width = 1920;
    f.height = 1080;
    while (!stop) {
        sink(sink_ctx, 0, &f);
        n_sink++;
    }
    __atomic_add_fetch(&done, 1, __ATOMIC_SEQ_CST);
    return NULL;
}

static void *e1(void *arg)
{
    (void)arg;
    while (!stop) {
        if (enc_lock_e1_round(0, 1) != 0) {
            fprintf(stderr, "enc_lock: E1 call failed\n");
            _exit(2);
        }
        n_e1++;
    }
    __atomic_add_fetch(&done, 1, __ATOMIC_SEQ_CST);
    return NULL;
}

static int setup_fail(const char *what)
{
    fprintf(stderr, "enc_lock: channel setup failed at %s\n", what);
    return 2;
}

/* #2299 (review E3-17): super-frame limits.  Expected values = vendor T33 2.0.2.1 / T32 2.2.0 arithmetic (IMP min
 * with (stream buffer - 8320) x 8, i264e_validate_parameters / I265e::configure, see src/t32/openimp_t32_sf.h);
 * the old fixed 4 / 2 x w x h16 limit gives 8355840 / 4177920 / 800000 here. */
static int sf_check(void)
{
    /* chn 0: H.264 1920x1080, bufSize 2 -> stream buffer 785920: I limit 2 x 1920 x 1088 (width > 800) */
    static const uint32_t d0[6] = { 0, 4177920, 2984228, 2295560, 0, 1 };
    static const uint32_t s0[6] = { 7, 0xffffffffu, 0xffffffffu, 0xffffffffu, 1, 3 };
    static const uint32_t e0[6] = { 3, 4177920, 125337, 125337, 1, 3 };
    /* chn 1: H.265 1920x1080, bufSize 0 -> 3118720: I limit 1.2 x w16 x h16 in 1 KiB steps, P / B 0 = limit */
    static const uint32_t d1[6] = { 0, 2506752, 1790537, 1377336, 0, 1 };
    static const uint32_t s1[6] = { 1, 2000000, 0, 5000, 9, 1 };
    static const uint32_t e1[6] = { 1, 2000000, 1428571, 5000, 2, 1 };
    /* chn 2: H.264 640x368, bufSize 20000 -> raised to 96640: the IMP limit 706560 is below 4 x w x h16 */
    static const uint32_t d2[6] = { 0, 706560, 504685, 388219, 0, 1 };
    static const uint32_t s2[6] = { 1, 800000, 600000, 0, 2, 0 };
    static const uint32_t e2[6] = { 1, 706560, 504685, 14131, 2, 1 };
    IMPEncoderChnAttr a;
    int bad = 0;

    memset(&a, 0, sizeof(a));
    if (IMP_Encoder_SetDefaultParam(&a, IMP_ENC_PROFILE_HEVC_MAIN, IMP_ENC_RC_MODE_FIXQP, 1920, 1080, 25, 1, 50, 0,
                                    30, 2000) != 0)
        return setup_fail("sf H.265 SetDefaultParam");
    if (IMP_Encoder_CreateChn(1, &a) != 0)
        return setup_fail("sf H.265 CreateChn");
    memset(&a, 0, sizeof(a));
    if (IMP_Encoder_SetDefaultParam(&a, IMP_ENC_PROFILE_AVC_MAIN, IMP_ENC_RC_MODE_FIXQP, 640, 368, 25, 1, 50, 20000,
                                    30, 2000) != 0 || IMP_Encoder_CreateChn(2, &a) != 0)
        return setup_fail("sf 640x368 channel");
    bad |= enc_sf_check(0, d0, s0, e0);
    bad |= enc_sf_check(1, d1, s1, e1);
    bad |= enc_sf_check(2, d2, s2, e2);
    if (bad)
        return 1;
    printf("sf: ok (super-frame defaults and limits as vendor 2.0.2.1 / 2.2.0, H.264 + H.265)\n");
    return 0;
}

int main(int argc, char **argv)
{
    IMPEncoderChnAttr a;
    pthread_t t1, t2;
    int secs = argc > 1 ? atoi(argv[1]) : 3, i;

    memset(&a, 0, sizeof(a));
    if (IMP_Encoder_SetDefaultParam(&a, IMP_ENC_PROFILE_AVC_MAIN, IMP_ENC_RC_MODE_FIXQP, 1920, 1080, 25, 1, 50, 2,
                                    30, 2000) != 0)
        return setup_fail("SetDefaultParam");
    if (IMP_Encoder_CreateGroup(0) != 0)
        return setup_fail("CreateGroup");
    if (IMP_Encoder_CreateChn(0, &a) != 0)
        return setup_fail("CreateChn");
    if (IMP_Encoder_RegisterChn(0, 0) != 0)
        return setup_fail("RegisterChn");
    if (IMP_Encoder_StartRecvPic(0) != 0 || !sink)
        return setup_fail("StartRecvPic");
    if (enc_lock_e1_round(0, 1) != 0)
        return setup_fail("E1 calls");
    if (sf_check() != 0)
        return 1;
    pthread_create(&t1, NULL, feed, NULL);
    pthread_create(&t2, NULL, e1, NULL);
    for (i = 0; i < secs * 10; i++) {
        struct timespec ts = { 0, 100 * 1000 * 1000 };

        nanosleep(&ts, NULL);
    }
    /* a deadlock is for ever: both threads must leave their loop within 10 s of the stop (#1339: no tight
     * progress bound, host load may starve a thread for a while) */
    stop = 1;
    for (i = 0; i < 100 && done < 2; i++) {
        struct timespec ts = { 0, 100 * 1000 * 1000 };

        nanosleep(&ts, NULL);
    }
    if (done < 2) {
        printf("enc_lock: FAIL: hang (sink %lu, E1 %lu rounds): enc_lock <-> e1_lock inversion\n", n_sink, n_e1);
        fflush(stdout);
        _exit(1);
    }
    pthread_join(t1, NULL);
    pthread_join(t2, NULL);
    printf("enc_lock: ok (%d s: %lu sink passes, %lu E1 rounds, no hang)\n", secs, n_sink, n_e1);
    return 0;
}
