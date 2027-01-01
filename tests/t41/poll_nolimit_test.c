/*
 * poll_nolimit_test - #2356 (review E1b-43): IMP_Encoder_PollingStream(chn, 0)
 * waits without a limit like the vendor (T41 1.2.6 0x8d78 -> 0x8db8 sem_wait,
 * T40 1.3.1 0x5c7c -> 0x5cbc); UnRegisterChn and StopRecvPic end the wait
 * (OpenIMP, as #2267 on T32/T33).  Build with -DPLATFORM_T40 or -DPLATFORM_T41.
 * Re-uses the stub codec and FrameSource of yuv_encode_test.c.
 */
#define main yuv_encode_main
#include "yuv_encode_test.c"
#undef main

#include <pthread.h>
#include <unistd.h>

static volatile int poll_done;
static volatile int poll_ret;

static void *poller(void *arg)
{
    poll_ret = IMP_Encoder_PollingStream((int)(intptr_t)arg, 0);
    __atomic_store_n(&poll_done, 1, __ATOMIC_RELEASE);
    return NULL;
}

/* start a PollingStream(chn, 0); 1 when it is still waiting after 300 ms */
static int poll_waits(pthread_t *t, int chn)
{
    poll_done = 0;
    poll_ret = 12345;
    if (pthread_create(t, NULL, poller, (void *)(intptr_t)chn) != 0)
        return 0;
    usleep(300000);
    return !__atomic_load_n(&poll_done, __ATOMIC_ACQUIRE);
}

/* 1 when the waiting poll returned within 2 s (joined), 0 else (detached) */
static int poll_ends(pthread_t t)
{
    int i;

    for (i = 0; i < 200 && !__atomic_load_n(&poll_done, __ATOMIC_ACQUIRE); i++)
        usleep(10000);
    if (!poll_done) {
        pthread_detach(t);
        return 0;
    }
    pthread_join(t, NULL);
    return 1;
}

static volatile int stop_done;

static void *timed_poller(void *arg)
{
    (void)arg;
    IMP_Encoder_PollingStream(0, 1000);
    return NULL;
}

static void *stopper(void *arg)
{
    (void)arg;
    IMP_Encoder_StopRecvPic(0);
    IMP_Encoder_UnRegisterChn(0);
    __atomic_store_n(&stop_done, 1, __ATOMIC_RELEASE);
    return NULL;
}

/* a thread cancelled in its poll keeps no lock and no poll count: the channel can still be stopped */
static void cancelled_poll(void)
{
    pthread_t t, s;
    int i;

    CHECK(IMP_Encoder_StartRecvPic(0) == 0, "start");
    CHECK(pthread_create(&t, NULL, timed_poller, NULL) == 0, "poll thread");
    usleep(200000);
    pthread_cancel(t);
    pthread_join(t, NULL);
    CHECK(pthread_create(&s, NULL, stopper, NULL) == 0, "stop thread");
    for (i = 0; i < 300 && !__atomic_load_n(&stop_done, __ATOMIC_ACQUIRE); i++)
        usleep(10000);
    if (!stop_done) {
        fprintf(stderr, "poll nolimit: FAIL StopRecvPic / UnRegisterChn hang after a cancelled poll\n");
        _exit(1);
    }
    pthread_join(s, NULL);
}

int main(void)
{
    IMPEncoderCHNAttr attr;
    pthread_t t;
    int w, rc;

    IMP_Encoder_SetDefaultParam(&attr, IMP_ENC_PROFILE_AVC_MAIN,
                                IMP_ENC_RC_MODE_CBR, 640, 368, 25, 1, 50,
                                2, -1, 1000);
    CHECK(IMP_Encoder_CreateGroup(0) == 0, "create group");
    CHECK(IMP_Encoder_CreateChn(0, &attr) == 0, "create channel");
    CHECK(IMP_Encoder_RegisterChn(0, 0) == 0, "register");

    /* registered, not receiving: the vendor sem_wait has no limit */
    w = poll_waits(&t, 0);
    CHECK(w, "PollingStream(0, 0) returned at once (0x%08x), vendor waits",
          (unsigned int)poll_ret);
    rc = IMP_Encoder_StopRecvPic(0);
    CHECK(rc == 0, "StopRecvPic 0x%08x", (unsigned int)rc);
    CHECK(poll_ends(t), "StopRecvPic did not end PollingStream(0, 0)");
    if (w)
        CHECK(poll_ret != 0, "ended wait returned 0");

    w = poll_waits(&t, 0);
    CHECK(w, "second PollingStream(0, 0) returned at once (0x%08x)",
          (unsigned int)poll_ret);
    rc = IMP_Encoder_UnRegisterChn(0);
    CHECK(rc == 0, "UnRegisterChn 0x%08x", (unsigned int)rc);
    CHECK(poll_ends(t), "UnRegisterChn did not end PollingStream(0, 0)");
    if (w)
        CHECK(poll_ret != 0, "ended wait returned 0");

    /* a timed poll still times out */
    CHECK(IMP_Encoder_RegisterChn(0, 0) == 0, "register again");
    {
        uint64_t t0 = p2_monotonic_us();

        CHECK(IMP_Encoder_PollingStream(0, 20) != 0, "timed poll got a stream");
        CHECK(p2_monotonic_us() - t0 < 1000000u, "timed poll took %llu us",
              (unsigned long long)(p2_monotonic_us() - t0));
    }
    cancelled_poll();
    CHECK(IMP_Encoder_DestroyChn(0) == 0, "destroy channel");
    CHECK(IMP_Encoder_DestroyGroup(0) == 0, "destroy group");
    if (failures) {
        fprintf(stderr, "poll nolimit: %d failures\n", failures);
        return 1;
    }
    printf("poll nolimit: OK\n");
    return 0;
}
