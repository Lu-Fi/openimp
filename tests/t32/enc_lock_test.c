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

extern OpenIMP_T32_FrameSink enc_layer_sink;  /* enc_lock_layer.c */
extern void *enc_layer_ctx;
#define sink enc_layer_sink
#define sink_ctx enc_layer_ctx
static volatile unsigned long n_sink, n_e1;
static volatile int stop, done;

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
