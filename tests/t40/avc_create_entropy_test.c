/*
 * #2212 (E1a5-C9 note): OpenIMP_AVC_Create with a zeroed entropy_coding
 * keeps the profile default (High / Main CABAC, Baseline CAVLC), i.e. the
 * T40/T41 High/CABAC stream of before #2212; entropy_coding 1 asks for
 * CABAC.  The codec layer is stubbed; the stub Create sets the default
 * entropy like codec-t40.c AL_Codec_Encode_Create (the Makefile greps that
 * line), the result goes through the vendor coherency of
 * avpu_avc_profile.h and the #2248 CABAC fallback like
 * avpu_sync_runtime_encode_state.
 */
#include <assert.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include "codec.h"
#include "device_pool.h"
#include "t40/avpu_avc_profile.h"
#include <openimp/openimp_avc.h>

static uint32_t codec_entropy; /* enc->entropy_mode */
static uint32_t codec_profile_idc;
static int entropy_calls;
static int codec_obj;

int AL_Codec_Encode_SetDefaultParam(void *param) { memset(param, 0, 0x794); return 0; }
int AL_Codec_Encode_Create(void **codec, void *params)
{
    uint32_t word;

    memcpy(&word, (uint8_t *)params + 0x20, sizeof(word));
    codec_profile_idc = word & 0xffu;
    /* codec-t40.c AL_Codec_Encode_Create default */
    codec_entropy = (codec_profile_idc == 66u) ? 0u : 1u;
    *codec = &codec_obj;
    return 0;
}
int AL_Codec_Encode_Destroy(void *codec) { (void)codec; return 0; }
int AL_Codec_Encode_SetStreamBufferCount(void *codec, int count) { (void)codec; (void)count; return 0; }
int AL_Codec_Encode_SetStreamBufferSize(void *codec, int size) { (void)codec; (void)size; return 0; }
int AL_Codec_Encode_SetEntropyMode(void *codec, int mode)
{
    (void)codec;
    entropy_calls++;
    codec_entropy = (mode == 2) ? 1u : 0u; /* codec-t40.c SetEntropyMode */
    return 0;
}
int AL_Codec_Encode_Process(void *codec, void *frame, void *user_data) { (void)codec; (void)frame; (void)user_data; return -1; }
int AL_Codec_Encode_GetStream(void *codec, void **stream, void **user_data) { (void)codec; (void)stream; (void)user_data; return -1; }
int AL_Codec_Encode_ReleaseStream(void *codec, void *stream, void *user_data) { (void)codec; (void)stream; (void)user_data; return 0; }
int AL_Codec_Encode_SetBitRate(void *codec, int target, int max) { (void)codec; (void)target; (void)max; return 0; }
int AL_Codec_Encode_SetGopLength(void *codec, int gop) { (void)codec; (void)gop; return 0; }
int AL_Codec_Encode_RequestIDR(void *codec) { (void)codec; return 0; }
int AL_DevicePool_Open(const char *path) { (void)path; return -1; }
int AL_DevicePool_Close(int fd) { (void)fd; return 0; }

static void run(uint8_t profile, uint8_t entropy_coding,
                uint32_t want_profile, uint32_t want_entropy)
{
    OpenIMPAVCConfig config;
    OpenIMPAVCEncoder *encoder = NULL;
    uint32_t hw_profile = 99u, hw_entropy;

    memset(&config, 0, sizeof(config));
    config.width = 1920;
    config.height = 1080;
    config.fps_num = 25;
    config.fps_den = 1;
    config.bitrate = 3000000;
    config.gop_length = 50;
    config.profile = profile;
    config.initial_qp = 30;
    config.min_qp = 20;
    config.max_qp = 45;
    config.entropy_coding = entropy_coding;
    entropy_calls = 0;
    assert(OpenIMP_AVC_Create(&encoder, &config) == 0 && encoder);
    assert(codec_profile_idc == profile);
    hw_entropy = codec_entropy;
    assert(avpu_avc_profile_coherency(codec_profile_idc, &hw_profile,
                                      &hw_entropy) == 1);
    avpu_avc_cabac_fallback(&hw_profile, &hw_entropy); /* #2248 */
    if (hw_profile != want_profile || hw_entropy != want_entropy) {
        fprintf(stderr, "profile %u entropy_coding %u: hw profile %u entropy %u\n",
                profile, entropy_coding, hw_profile, hw_entropy);
        assert(0);
    }
    assert(OpenIMP_AVC_Destroy(encoder) == 0);
}

int main(void)
{
    /* zeroed entropy_coding: profile default, no CAVLC request */
    run(OPENIMP_AVC_PROFILE_HIGH, 0u, AVPU_AVC_PROFILE_HIGH, 1u);
    assert(entropy_calls == 0);
    run(OPENIMP_AVC_PROFILE_MAIN, 0u, AVPU_AVC_PROFILE_MAIN, 1u);
    /* Baseline (CAVLC) is refused until #2248 */
    {
        OpenIMPAVCConfig config;
        OpenIMPAVCEncoder *encoder = NULL;

        memset(&config, 0, sizeof(config));
        config.width = 1920;
        config.height = 1080;
        config.fps_num = 25;
        config.fps_den = 1;
        config.bitrate = 3000000;
        config.gop_length = 50;
        config.profile = OPENIMP_AVC_PROFILE_BASELINE;
        config.initial_qp = 30;
        config.min_qp = 20;
        config.max_qp = 45;
        assert(OpenIMP_AVC_Create(&encoder, &config) != 0 && !encoder);
    }
    /* CABAC request */
    run(OPENIMP_AVC_PROFILE_HIGH, 1u, AVPU_AVC_PROFILE_HIGH, 1u);
    assert(entropy_calls == 1);
    puts("avc create entropy test: PASS");
    return 0;
}
