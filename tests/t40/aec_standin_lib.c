/* #1930 host stand-in for libaudioProcess.so's AEC entry points
 * (audio_process_aec_create / _process / _free, the libimp ABI: frame =
 * {ref, mic, out, bytes of one lane}) over OpenIMP's WebRTC AECM
 * (src/audio/openimp_aec.c).  Built as its own shared object so that a real
 * library (AEC_TEST_LIB) never meets these WebRTC symbols in one process. */
#include <stdint.h>
#include <string.h>

#include "audio/openimp_aec.h"

struct standin_aec_frame {
    int16_t *ref;
    int16_t *mic;
    int16_t *out;
    int len;
};

static int creates, frames;

void *audio_process_aec_create(int rate, const char *profile);
int audio_process_aec_process(void *handle, struct standin_aec_frame *frame);
int audio_process_aec_free(void *handle);
int aec_standin_creates(void);
int aec_standin_frames(void);

void *audio_process_aec_create(int rate, const char *profile)
{
    (void)profile;
    creates++;
    return openimp_aec_create(rate);
}

int audio_process_aec_process(void *handle, struct standin_aec_frame *frame)
{
    frames++;
    if (frame->out != frame->mic)
        memcpy(frame->out, frame->mic, (size_t)frame->len);
    return openimp_aec_process(handle, frame->ref, frame->out,
                               (size_t)frame->len / 2);
}

int audio_process_aec_free(void *handle)
{
    openimp_aec_free(handle);
    return 0;
}

int aec_standin_creates(void) { return creates; }
int aec_standin_frames(void) { return frames; }
