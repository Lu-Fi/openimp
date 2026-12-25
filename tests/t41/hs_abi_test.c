/*
 * #2280 (A-19): IMP_AI_EnableHs must refuse a stock libaudioProcess.so
 * (same file and symbol names as audioProcess-neo, other hs ABI: the
 * sample count would be used as the output pointer) and keep working with
 * audioProcess-neo. The fake libraries are built by the Makefile:
 *   HS_FAKE=neo   audio_process_hs_* only
 *   HS_FAKE=stock the same plus WebRtcSpl_DotProductWithScale
 * Usage: hs_abi_test <expected EnableHs return 0|-1>
 */
#include <assert.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>

int IMP_AI_EnableHs(void);
int IMP_AI_DisableHs(void);
void openimp_t23_ai_pre_effects(int16_t *samples, int count, int sample_rate);

int main(int argc, char **argv)
{
    int want = argc > 1 ? atoi(argv[1]) : 0;
    int16_t pcm[160] = {0};
    int ret = IMP_AI_EnableHs();

    if (ret != want) {
        printf("FAIL: IMP_AI_EnableHs %d, want %d\n", ret, want);
        return 1;
    }
    openimp_t23_ai_pre_effects(pcm, 160, 8000);
    if (ret == 0 && pcm[0] != 160) {
        printf("FAIL: neo hs_process not run with (handle, samples, 160)\n");
        return 1;
    }
    if (ret != 0 && pcm[0] != 0) {
        printf("FAIL: refused library still processed samples\n");
        return 1;
    }
    assert(IMP_AI_DisableHs() == 0);
    printf("hs-abi: EnableHs %d as wanted\n", ret);
    return 0;
}
