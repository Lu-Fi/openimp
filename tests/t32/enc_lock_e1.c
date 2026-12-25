/* E1 API calls of the enc_lock / e1_lock order test (#2210), built with the vendor 2.x encoder headers like
 * openimp_t32_enc_e1.c; the encoder core is built with include/ (IMPEncoderCHNAttr layout) */
#include <stdint.h>
#include <string.h>

#include <imp/imp_common.h>
#include <imp/imp_encoder.h>

int IMP_Encoder_SetPadFrameAttr(int encChn, int enable, const void *attr);     /* openimp_t32_enc_e1.c */

/* one round of E1 calls that hold e1_lock while they look the channel up (e1_get -> EncChnQuery, enc_lock) */
int enc_lock_e1_round(int chn, int pad)
{
    IMPEncoderROIAttr roi;
    uint8_t ud[16] = { 1, 2, 3, 4 };
    uint8_t pa[64];
    int rc = 0;

    memset(&roi, 0, sizeof(roi));
    memset(pa, 0, sizeof(pa));
    rc |= IMP_Encoder_GetChnROI(chn, &roi);
    (void)IMP_Encoder_InsertUserData(chn, ud, sizeof(ud));
    rc |= IMP_Encoder_SetPadFrameAttr(chn, pad, pa);
    return rc;
}

/* the test stubs of what openimp_t32_enc_e1.c needs outside the encoder core */
int OpenIMP_T32_CscGamut(void) { return -1; }
int OpenIMP_T32_EncMotionQualityOn(int encChn) { (void)encChn; return 0; }
int OpenIMP_T32_EncQpgAIOn(int encChn) { (void)encChn; return 0; }
