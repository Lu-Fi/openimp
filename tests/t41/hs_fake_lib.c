/* Fake libaudioProcess.so for hs_abi_test (#2280): neo ABI; with
 * -DHS_STOCK it also exports the stock library's WebRTC marker. */
#include <stdint.h>
#include <stdlib.h>

void *audio_process_hs_create(int sample_rate, int frame_size)
{
    (void)sample_rate; (void)frame_size;
    return malloc(1);
}

void audio_process_hs_process(void *handle, int16_t *data, int num_samples)
{
    if (handle && data && num_samples > 0)
        data[0] = (int16_t)num_samples;     /* proves the in-place call */
}

void audio_process_hs_free(void *handle)
{
    free(handle);
}

#ifdef HS_STOCK
int WebRtcSpl_DotProductWithScale(const int16_t *a, const int16_t *b, int n,
                                  int s)
{
    (void)a; (void)b; (void)n; (void)s;
    return 0;
}
#endif
