/* #2406 (#2280 follow-up): IMP_AI/AO_EnableDrcAndEq pass the vendor words (stock
 * T32 2.2.0 ABI); libaudioProcess-neo has another drc_eq_set_config ABI and
 * is refused.  argv[1]: "stock" or "neo" (LD_LIBRARY_PATH picks the fake). */
#include <assert.h>
#include <dlfcn.h>
#include <fcntl.h>
#include <math.h>
#include <pthread.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <sys/ioctl.h>
#include <unistd.h>

int64_t IMP_System_GetTimeStamp(void) { return 0; }
static int fake_ioctl(int fd, unsigned long request, long arg)
{
    (void)fd; (void)request; (void)arg;
    return 0;
}
#define ioctl(fd, req, arg) fake_ioctl((fd), (req), (long)(arg))
#define open(path, flags) fake_open(path)
static int fake_open(const char *path) { (void)path; return 77; }
#define _Static_assert(...) extern int t32_drc_abi_test_unused
#include "../../src/t40/openimp_p3_audio.c"
#undef _Static_assert
#undef ioctl
#undef open

int main(int argc, char **argv)
{
    IMPAudioIOAttr attr;
    IMPAudioDrcEqConfig cfg;
    float table[4] = { 0 };
    int neo = argc > 1 && !strcmp(argv[1], "neo");
    int *calls, *words, ret;
    void *lib;

    memset(&attr, 0, sizeof attr);
    attr.samplerate = AUDIO_SAMPLE_RATE_16000;
    attr.bitwidth = AUDIO_BIT_WIDTH_16;
    attr.soundmode = AUDIO_SOUND_MODE_MONO;
    attr.frmNum = 20;
    attr.numPerFrm = 160;
    attr.chnCnt = 1;
    memset(&cfg, 0, sizeof cfg);
    cfg.threshold_low = 11;
    cfg.threshold_high = 22;
    cfg.ratio = 2.0f;
    cfg.eq_type = 1;
    cfg.freq_low = 100;     /* neo would take this as int *eq_freqs */
    cfg.freq_high = 4000;
    cfg.size = 4;
    cfg.EqTable = table;
    ret = IMP_AI_EnableDrcAndEq(&attr, &cfg, 1, 1);
    lib = dlopen("libaudioProcess.so", RTLD_NOW);
    assert(lib);
    calls = (int *)dlsym(lib, "drc_set_calls");
    words = (int *)dlsym(lib, "drc_set_words");
    assert(calls && words);
    if (neo) {
        assert(ret == -1 && *calls == 0);
        assert(IMP_AO_EnableDrcAndEq(&attr, &cfg, 1, 1) == -1 && *calls == 0);
    } else {
        assert(ret == 0 && *calls == 1);
        /* vendor order (ai.c.o 0x4af0..0x4b0c): words 0..5, EqTable, size */
        assert(words[0] == 11 && words[1] == 22 && words[3] == 1 &&
               words[4] == 100 && words[5] == 4000 && words[7] == 4);
        assert(IMP_AI_DisableDrcAndEq() == 0);
    }
    printf("drc abi %s: ok\n", neo ? "neo refused" : "stock vendor order");
    return 0;
}
