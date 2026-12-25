/* E1b-51 (#2367): OpenIMP_AVC_Dequeue keeps its timeout under signals
 * (fresh 1 ms per attempt) and the Submit size test does not wrap. */
#define _GNU_SOURCE
#include <assert.h>
#include <signal.h>
#include <stdio.h>
#include <string.h>
#include <sys/time.h>
#include <time.h>

#include "../../src/t40/openimp_avc.c"

static unsigned int get_stream_calls;

int AL_Codec_Encode_SetDefaultParam(void *param) { (void)param; return 0; }
int AL_Codec_Encode_Create(void **codec, void *params)
{ (void)codec; (void)params; return -1; }
int AL_Codec_Encode_Destroy(void *codec) { (void)codec; return 0; }
int AL_Codec_Encode_SetStreamBufferCount(void *codec, int count)
{ (void)codec; (void)count; return 0; }
int AL_Codec_Encode_SetStreamBufferSize(void *codec, int size)
{ (void)codec; (void)size; return 0; }
int AL_Codec_Encode_Process(void *codec, void *frame, void *user_data)
{ (void)codec; (void)frame; (void)user_data; return 0; }
int AL_Codec_Encode_GetStream(void *codec, void **stream, void **user_data)
{
    (void)codec;
    ++get_stream_calls;
    *stream = NULL;
    *user_data = NULL;
    return -1;
}
int AL_Codec_Encode_ReleaseStream(void *codec, void *stream, void *user_data)
{ (void)codec; (void)stream; (void)user_data; return 0; }
int AL_Codec_Encode_SetEntropyMode(void *codec, int mode)
{ (void)codec; (void)mode; return 0; }
int AL_Codec_Encode_SetBitRate(void *codec, int target, int max)
{ (void)codec; (void)target; (void)max; return 0; }
int AL_Codec_Encode_SetGopLength(void *codec, int gop)
{ (void)codec; (void)gop; return 0; }
int AL_Codec_Encode_RequestIDR(void *codec) { (void)codec; return 0; }
int AL_DevicePool_Open(const char *path) { (void)path; return -1; }
int AL_DevicePool_Close(int fd) { (void)fd; return 0; }

static volatile sig_atomic_t ticks;

static void on_alarm(int sig)
{
    (void)sig;
    ++ticks;
}

static double now_ms(void)
{
    struct timespec ts;

    clock_gettime(CLOCK_MONOTONIC, &ts);
    return ts.tv_sec * 1000.0 + ts.tv_nsec / 1e6;
}

int main(void)
{
    static OpenIMPAVCEncoder encoder;
    OpenIMPAVCPacket packet;
    struct sigaction sa;
    struct itimerval timer;
    double start, elapsed;
    int ret;

    memset(&sa, 0, sizeof(sa));
    sa.sa_handler = on_alarm;     /* no SA_RESTART: nanosleep gets EINTR */
    sigaction(SIGALRM, &sa, NULL);
    memset(&timer, 0, sizeof(timer));
    timer.it_interval.tv_usec = 300;
    timer.it_value.tv_usec = 300;

    encoder.submitted = 1;
    setitimer(ITIMER_REAL, &timer, NULL);
    start = now_ms();
    ret = OpenIMP_AVC_Dequeue(&encoder, &packet, 200u);
    elapsed = now_ms() - start;
    memset(&timer, 0, sizeof(timer));
    setitimer(ITIMER_REAL, &timer, NULL);

    assert(ret == -EAGAIN);
    assert(get_stream_calls == 200u);
    /* 199 sleeps of 1 ms; the old shared timespec shrank to ~0 after a
     * few signals and returned in a few ms */
    if (elapsed < 190.0) {
        fprintf(stderr, "Dequeue timeout %.1f ms of 200 (%d signals)\n",
                elapsed, (int)ticks);
        assert(elapsed >= 190.0);
    }
    /* Submit: 65535 x 65535 NV12 needs 6.4 GB; the 32-bit product wrapped
     * to 2147287041 and let a 2 GB frame through */
    {
        static OpenIMPAVCEncoder big;
        OpenIMPAVCFrame frame;

        memset(&frame, 0, sizeof(frame));
        big.config.width = 65535;
        big.config.height = 65535;
        frame.width = 65535;
        frame.height = 65535;
        frame.pixel_format = OPENIMP_AVC_PIXFMT_NV12;
        frame.size = 2147287041u;
        frame.physical_address = 0x1000u;
        frame.virtual_address = 0x2000u;
        assert(OpenIMP_AVC_Submit(&big, &frame) == -EINVAL);
        assert(!big.submitted);
    }
    printf("avc dequeue timeout under signals: OK (%.1f ms, %d signals)\n",
           elapsed, (int)ticks);
    return 0;
}
