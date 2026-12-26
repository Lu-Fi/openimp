#ifndef __IMP_DMIC_H__
#define __IMP_DMIC_H__

#include <stdint.h>
#include "imp_audio.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef enum {
    DMIC_SAMPLE_RATE_8000 = 8000,
    DMIC_SAMPLE_RATE_16000 = 16000,
#if defined(PLATFORM_T32) || defined(PLATFORM_T41)
    DMIC_SAMPLE_RATE_48000 = 48000,
#endif
} IMPDmicSampleRate;

typedef enum {
    DMIC_BIT_WIDTH_16 = 16,
#if defined(PLATFORM_T32)
    DMIC_BIT_WIDTH_24 = 24,
#endif
} IMPDmicBitWidth;

typedef enum {
    DMIC_SOUND_MODE_MONO = 1,
    DMIC_SOUND_MODE_STEREO = 2,
} IMPDmicSoundMode;

typedef struct {
    IMPDmicSampleRate samplerate;
    IMPDmicBitWidth bitwidth;
    IMPDmicSoundMode soundmode;
    int frmNum;
    int numPerFrm;
    int chnCnt;
} IMPDmicAttr;

typedef struct {
    IMPDmicBitWidth bitwidth;
    IMPDmicSoundMode soundmode;
    uint32_t *virAddr;
    uint32_t phyAddr;
    int64_t timeStamp;
    int seq;
    int len;
} IMPDmicFrame;

typedef struct {
    IMPDmicFrame rawFrame;
    IMPDmicFrame aecFrame;
} IMPDmicChnFrame;

typedef struct {
    int usrFrmDepth;
    int Rev;
} IMPDmicChnParam;

#if !defined(PLATFORM_T20) && !defined(PLATFORM_T21) && !defined(PLATFORM_T23)
int IMP_DMIC_SetUserInfo(int dmicDevId, int aecDmicId, int need_aec);
int IMP_DMIC_SetPubAttr(int dmicDevId, IMPDmicAttr *attr);
int IMP_DMIC_GetPubAttr(int dmicDevId, IMPDmicAttr *attr);
int IMP_DMIC_Enable(int dmicDevId);
int IMP_DMIC_Disable(int dmicDevId);
int IMP_DMIC_EnableChn(int dmicDevId, int dmicChnId);
int IMP_DMIC_DisableChn(int dmicDevId, int dmicChnId);
int IMP_DMIC_SetChnParam(int dmicDevId, int dmicChnId, IMPDmicChnParam *chnParam);
int IMP_DMIC_GetChnParam(int dmicDevId, int dmicChnId, IMPDmicChnParam *chnParam);
int IMP_DMIC_GetFrame(int dmicDevId, int dmicChnId, IMPDmicChnFrame *chnFrm, IMPBlock block);
int IMP_DMIC_ReleaseFrame(int dmicDevId, int dmicChnId, IMPDmicChnFrame *chnFrm);
int IMP_DMIC_PollingFrame(int dmicDevId, int dmicChnId, unsigned int timeout_ms);
int IMP_DMIC_SetVol(int dmicDevId, int dmicChnId, int dmicVol);
int IMP_DMIC_GetVol(int dmicDevId, int dmicChnId, int *dmicVol);
int IMP_DMIC_SetGain(int dmicDevId, int dmicChnId, int dmicGain);
int IMP_DMIC_GetGain(int dmicDevId, int dmicChnId, int *dmicGain);
int IMP_DMIC_EnableAec(int dmicDevId, int dmicChnId, int aoDevId, int aoChId);
int IMP_DMIC_DisableAec(int dmicDevId, int dmicChnId);
int IMP_DMIC_EnableAecRefFrame(int dmicDevId, int dmicChnId, int audioAoDevId, int aoChn);
#if !defined(PLATFORM_T30) /* not in the vendor header of the T30; programs declare it themselves */
int IMP_DMIC_DisableAecRefFrame(int dmicDevId, int dmicChnId, int audioAoDevId, int aoChn);
#endif
#endif
#if !defined(PLATFORM_T20) && !defined(PLATFORM_T21) && !defined(PLATFORM_T23)
int IMP_DMIC_GetFrameAndRef(int dmicDevId, int dmicChnId, IMPDmicChnFrame *chnFrm, IMPDmicFrame *ref, IMPBlock block);
#endif

#if defined(PLATFORM_T32)
/* T32 2.x (vendor 2.0.0 imp_dmic.h) DMIC effects (#329) */
int IMP_DMIC_EnableNs(IMPDmicAttr *attr, int mode);
int IMP_DMIC_DisableNs(void);
int IMP_DMIC_EnableAgc(IMPDmicAttr *attr, IMPAudioAgcConfig agcConfig);
int IMP_DMIC_DisableAgc(void);
int IMP_DMIC_EnableHpf(IMPDmicAttr *attr);
int IMP_DMIC_SetHpfCoFrequency(int cofrequency);
int IMP_DMIC_DisableHpf(void);
#endif

/* the rest of the vendor interface of this SoC */
#define OPENIMP_ABI_PART_IMP_DMIC
#include "openimp_abi.h"
#undef OPENIMP_ABI_PART_IMP_DMIC

#ifdef __cplusplus
}
#endif

#endif /* __IMP_DMIC_H__ */
