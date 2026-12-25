/*
 * #2283 (E1a-04): after a failed hardware encoder start (T31/T40/T41 AVPU,
 * T23 Helix worker init) every video Process must fail with ENODEV, as the
 * vendor does. Before the fix T31/T23 took HW_Encoder_Encode_Software,
 * which writes a synthetic grey Baseline stream and returns 0.
 *
 * Builds the real src/t40/codec-t40.c for the host with the PLATFORM_* of
 * the Makefile target; the software encoder entry is a counting stub.
 */
#include <errno.h>
#include <stdarg.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "t40/codec-t40.c"

int openimp_log_level = 0;
void imp_log_emit(int prio, const char *tag, const char *fmt, ...)
{
    (void)prio; (void)tag; (void)fmt;
}

static int sw_calls;
int HW_Encoder_Encode_Software(HWFrameBuffer *frame, HWStreamBuffer *stream,
                               uint32_t codec_type)
{
    (void)frame; (void)stream; (void)codec_type;
    sw_calls++;
    errno = 0;
    return -1;      /* keep the old code off the (unset) stream FIFO */
}

/* T23: the header's worker stubs (OPENIMP_T23_HELIX_BRIDGE unset) make
 * OpenIMP_T23_HelixInit fail, as a worker that cannot start. */
uint64_t IMP_System_GetTimeStamp(void)
{
    return 1;
}

int main(void)
{
    static uint8_t frame[0x428];
    AL_CodecEncode *enc = calloc(1, sizeof(*enc));
    uint32_t w = 640, h = 360, word = (uint32_t)IMP_ENC_TYPE_AVC << 24;
    int i, fails = 0;

    if (!enc)
        return 2;
    enc->channel_id = 1;
    enc->use_hardware = 0;          /* hardware setup failed earlier */
    enc->hw_encoder_fd = -1;
    memcpy(enc->codec_param + 0x20, &word, sizeof(word));
#if defined(PLATFORM_T23)
    enc->t23_backend = T23_BACKEND_WORKER;
#endif
    memcpy(frame + 0x08, &w, 4);
    memcpy(frame + 0x0c, &h, 4);
    for (i = 0; i < 3; i++) {
        int ret;

        errno = 0;
        ret = al_codec_encode_process_impl(enc, frame, NULL);
        if (ret != -1 || errno != ENODEV) {
            printf("FAIL: Process %d after failed hw start: ret %d errno %d "
                   "(want -1 ENODEV)\n", i, ret, errno);
            fails++;
        }
    }
    if (sw_calls) {
        printf("FAIL: software video stub ran %d times (grey stream)\n",
               sw_calls);
        fails++;
    }
    if (fails)
        return 1;
    printf("sw-fallback: OK (3 refusals, no software video picture)\n");
    return 0;
}
