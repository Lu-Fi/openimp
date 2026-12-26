/*
 * poll_nolimit_test - #2482 (#2356 for T10/T20/T21/T23/T30):
 * IMP_Encoder_PollingStream(chn, 0) waits without a limit like the vendor:
 * T20 3.12.0 0x46b38 bnez timeout, else 0x46b40 sem_wait; T21 1.0.33 0x447c4
 * -> 0x44834; T23 1.3.0 0x51be4, 0x51bf0; T30 1.0.5 0xaf7ac, 0xaf7b8.
 * A finished stream, StopRecvPic and UnRegisterChn end the wait.
 * Includes the encoder like p2_gap_test (codec calls never reached).
 */
#include "../../src/t40/openimp_p2_encoder.c"
#include <unistd.h>

static int failures;
#define CHECK(c) do { if (!(c)) { failures++; \
    fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #c); } } while (0)

static int poll_done, poll_ret;

static int get_block;                   /* 1: GetStream(block) instead of PollingStream(chn, 0) */

static void *poller(void *arg)
{
    (void)arg;
    IMPEncoderStream st;

    poll_ret = get_block ? IMP_Encoder_GetStream(0, &st, 1) : IMP_Encoder_PollingStream(0, 0);
    __atomic_store_n(&poll_done, 1, __ATOMIC_RELEASE);
    return NULL;
}

/* 1 when PollingStream(0, 0) still waits after 200 ms */
static int poll_waits(pthread_t *t)
{
    poll_done = 0;
    poll_ret = 12345;
    if (pthread_create(t, NULL, poller, NULL) != 0)
        abort();
    usleep(200000);
    return !__atomic_load_n(&poll_done, __ATOMIC_ACQUIRE);
}

/* 1 when it returned within 5 s */
static int poll_ends(pthread_t t)
{
    int i;

    for (i = 0; i < 500 && !__atomic_load_n(&poll_done, __ATOMIC_ACQUIRE); i++)
        usleep(10000);
    if (!__atomic_load_n(&poll_done, __ATOMIC_ACQUIRE)) {
        pthread_detach(t);
        return 0;
    }
    pthread_join(t, NULL);
    return 1;
}

int main(void)
{
    P2EncoderChannel *ch = &p2_channels[0];
    pthread_t t;
    uint64_t t0;

    EncoderInit();
    CHECK(IMP_Encoder_PollingStream(-1, 0) != 0);       /* refused at once */
    CHECK(IMP_Encoder_PollingStream(0, 0) != 0);        /* not created */
    pthread_mutex_lock(&ch->lock);
    ch->created = 1;
    ch->registered = 1;
    ch->source_channel = -1;
    pthread_mutex_unlock(&ch->lock);

    /* a finished stream ends the wait with 0 */
    CHECK(poll_waits(&t));
    pthread_mutex_lock(&ch->lock);
    ch->raw_stream = (void *)&failures;
    pthread_mutex_unlock(&ch->lock);
    CHECK(poll_ends(t) && poll_ret == 0);
    pthread_mutex_lock(&ch->lock);
    ch->raw_stream = NULL;
    pthread_mutex_unlock(&ch->lock);

    CHECK(poll_waits(&t));
    CHECK(IMP_Encoder_StopRecvPic(0) == 0);
    CHECK(poll_ends(t) && poll_ret == -1);

    CHECK(poll_waits(&t));
    CHECK(IMP_Encoder_UnRegisterChn(0) == 0);
    CHECK(poll_ends(t) && poll_ret == -1);

    /* #2335: GetStream(block) waits longer than its old limit of 1 s, too */
    ch->registered = 1;
    get_block = 1;
    CHECK(poll_waits(&t));
    usleep(1300000);
    CHECK(!__atomic_load_n(&poll_done, __ATOMIC_ACQUIRE));
    CHECK(IMP_Encoder_StopRecvPic(0) == 0);
    CHECK(poll_ends(t) && poll_ret != 0);

    /* a timed poll still ends */
    t0 = p2_monotonic_us();
    CHECK(IMP_Encoder_PollingStream(0, 20) == -1);
    CHECK(p2_monotonic_us() - t0 < 1000000u);

    if (failures) {
        fprintf(stderr, "poll_nolimit_test: %d failure(s)\n", failures);
        return 1;
    }
    puts("poll_nolimit_test: PASS");
    return 0;
}
