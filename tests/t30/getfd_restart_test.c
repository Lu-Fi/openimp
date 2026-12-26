/*
 * getfd_restart_test - #2527: one thread stops, destroys and re-creates a
 * channel while another one calls IMP_Encoder_Query / GetFd in a loop.  A
 * GetFd during UnRegisterChn / DestroyChn started a new pump thread; it set
 * the run flag of the old one again, and the pthread_join of the teardown
 * never returned.  Vendor GetFd starts nothing: it reads the eventfd that
 * CreateChn opens and DestroyChn closes (T31 1.1.6 0x86a70 lw 0x86b0c,
 * eventfd 0x848e8, close 0x868b8; UnRegisterChn closes nothing).
 * GETFD_STUBS: the file that includes the encoder and its stub codec.
 */
#include <pthread.h>
#include <signal.h>
#include <unistd.h>
#define main getfd_stub_main
#include GETFD_STUBS
#undef main

#undef CHECK
#define CHECK(c) do { if (!(c)) { fails++; \
    fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #c); } } while (0)

static int fails;
static const char *volatile step_main = "-", *volatile step_poll = "-";
static volatile int cycle, stop_poll;

static void hung(int sig)
{
    char b[160];
    int n = snprintf(b, sizeof(b), "FAIL getfd_restart_test: hung in cycle %d,"
                     " main in %s, poller in %s\n", cycle, step_main, step_poll);

    (void)sig;
    if (write(2, b, (size_t)n) != n)
        _exit(2);
    _exit(1);
}

static void *query_loop(void *arg)
{
    IMPEncoderCHNStat st;

    (void)arg;
    while (!stop_poll) {
        step_poll = "Query";
        IMP_Encoder_Query(0, &st);
        step_poll = "GetFd";
        IMP_Encoder_GetFd(0);
        step_poll = "sleep";
        usleep(100);
    }
    return NULL;
}

/* the fields CreateChn sets, without a codec */
static void chn_create(void)
{
    P2EncoderChannel *ch = &p2_channels[0];

    pthread_mutex_lock(&ch->lock);
    CHECK(!ch->evt_open);               /* no pump of the former channel */
    ch->created = 1;
    ch->source_channel = -1;
    pthread_mutex_unlock(&ch->lock);
}

static void chn_register(int on)
{
    P2EncoderChannel *ch = &p2_channels[0];

    pthread_mutex_lock(&ch->lock);
    ch->registered = on;
    ch->receiving = on;
    pthread_mutex_unlock(&ch->lock);
}

int main(void)
{
    pthread_t t;
    int fd;

    signal(SIGALRM, hung);
    alarm(60);
    EncoderInit();
    CHECK(IMP_Encoder_GetFd(0) < 0);

    /* the fd lives from CreateChn to DestroyChn */
    chn_create();
    chn_register(1);
    fd = IMP_Encoder_GetFd(0);
    CHECK(fd >= 0 && IMP_Encoder_GetFd(0) == fd);
    CHECK(IMP_Encoder_StopRecvPic(0) == 0);
    CHECK(IMP_Encoder_UnRegisterChn(0) == 0);
    CHECK(fcntl(fd, F_GETFD) >= 0);
    CHECK(IMP_Encoder_GetFd(0) == fd);
    CHECK(IMP_Encoder_DestroyChn(0) == 0);
    CHECK(fcntl(fd, F_GETFD) < 0);
    CHECK(IMP_Encoder_GetFd(0) < 0);

    chn_create();
    chn_register(1);
    if (pthread_create(&t, NULL, query_loop, NULL) != 0)
        return 2;
    for (cycle = 0; cycle < 100; cycle++) {
        usleep((unsigned)(cycle * 7919) % 3000u);
        step_main = "StopRecvPic";
        CHECK(IMP_Encoder_StopRecvPic(0) == 0);
        step_main = "UnRegisterChn";
        CHECK(IMP_Encoder_UnRegisterChn(0) == 0);
        step_main = "DestroyChn";
        CHECK(IMP_Encoder_DestroyChn(0) == 0);
        step_main = "create";
        chn_create();
        chn_register(1);
    }
    stop_poll = 1;
    step_main = "join";
    pthread_join(t, NULL);
    if (fails) {
        fprintf(stderr, "getfd_restart_test: %d failure(s)\n", fails);
        return 1;
    }
    puts("getfd_restart_test: PASS");
    return 0;
}
