/* Fake libaudioProcess.so for drc_abi_test (#2406): the 11 base symbols
 * plus drc_eq_*; -DDRC_NEO adds audio_process_drc_create (neo marker),
 * else the stock WebRTC export. */
#include <stdint.h>
#include <stdlib.h>

int drc_set_calls;
int drc_set_words[8];

void *audio_process_hpf_create(void) { return NULL; }
int audio_process_hpf_process(void) { return 0; }
void audio_process_hpf_free(void) {}
void *audio_process_ns_create(void) { return NULL; }
int audio_process_ns_set_config(void) { return 0; }
void audio_process_ns_process(void) {}
int audio_process_ns_free(void) { return 0; }
void *audio_process_agc_create(void) { return NULL; }
int audio_process_agc_set_config(void) { return 0; }
int audio_process_agc_process(void) { return 0; }
int audio_process_agc_free(void) { return 0; }

void *audio_process_drc_eq_create(int rate) { (void)rate; return malloc(1); }
int audio_process_drc_eq_set_config(void *h, int a, int b, int c, int d, int e,
                                    int f, int g, int k)
{
    (void)h;
    drc_set_calls++;
    drc_set_words[0] = a; drc_set_words[1] = b; drc_set_words[2] = c;
    drc_set_words[3] = d; drc_set_words[4] = e; drc_set_words[5] = f;
    drc_set_words[6] = g; drc_set_words[7] = k;
    return 0;
}
int audio_process_drc_eq_enable(void *h, int d, int e) { (void)h; (void)d; (void)e; return 0; }
int audio_process_drc_eq_process(void *h, float **in, float **out) { (void)h; (void)in; (void)out; return 0; }
int audio_process_drc_eq_free(void *h) { free(h); return 0; }

#ifdef DRC_NEO
void *audio_process_drc_create(int rate, int ch) { (void)rate; (void)ch; return NULL; }
#else
int WebRtcSpl_DotProductWithScale(const int16_t *a, const int16_t *b, int n, int s)
{
    (void)a; (void)b; (void)n; (void)s;
    return 0;
}
#endif
