/* E1 API calls of the enc_lock / e1_lock order test (#2210), built with the vendor 2.x encoder headers like
 * openimp_t32_enc_e1.c; the encoder core is built with include/ (IMPEncoderCHNAttr layout) */
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include <imp/imp_common.h>
#include <imp/imp_encoder.h>

#include "t32/openimp_t32_enc_e1.h"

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

/* #2299 (review E3-17): super-frame thresholds as vendor T33 2.0.2.1 / T32 2.2.0 (src/t32/openimp_t32_sf.h).
 * def = what GetSuperFrameCfg shows after CreateChn, set = the SetSuperFrameCfg input, exp = Get after the IDR
 * that takes it; order mode, I, P, B, rcPriority, maxReEncodeTimes.  Returns 0 when all match. */

static int sf_cmp(int chn, const char *what, const IMPEncoderSuperFrmCfg *c, const uint32_t e[6])
{
    uint32_t g[6] = { (uint32_t)c->superFrmMode, c->superIFrmBitsThr, c->superPFrmBitsThr, c->superBFrmBitsThr,
                      (uint32_t)c->rcPriority, c->maxReEncodeTimes };
    int i, bad = 0;

    for (i = 0; i < 6; i++)
        if (g[i] != e[i]) {
            printf("sf: FAIL chn %d %s word %d: got %u, vendor %u\n", chn, what, i, g[i], e[i]);
            bad = 1;
        }
    return bad;
}

int enc_sf_check(int chn, const uint32_t def[6], const uint32_t set[6], const uint32_t exp[6])
{
    IMPEncoderSuperFrmCfg c;
    T32Vui vui;
    int bad;

    memset(&c, 0, sizeof(c));
    if (IMP_Encoder_GetSuperFrameCfg(chn, &c) != 0)
        return 1;
    bad = sf_cmp(chn, "default", &c, def);
    c.superFrmMode = (IMPEncoderSuperFrmMode)set[0];
    c.superIFrmBitsThr = set[1];
    c.superPFrmBitsThr = set[2];
    c.superBFrmBitsThr = set[3];
    c.rcPriority = (IMPEncoderRcPriority)set[4];
    c.maxReEncodeTimes = (uint8_t)set[5];
    if (IMP_Encoder_SetSuperFrameCfg(chn, &c) != 0)
        return 1;
    (void)OpenIMP_T32_E1AtIdr(chn, &vui);
    memset(&c, 0, sizeof(c));
    if (IMP_Encoder_GetSuperFrameCfg(chn, &c) != 0)
        return 1;
    return bad | sf_cmp(chn, "after Set + IDR", &c, exp);
}

/* #2337 (E3-06): SetChnMapRoi with @bytes bytes; what the encoder thread then gets.  Returns the rc of the call */
int enc_life_map(int chn, uint32_t bytes, uint32_t *taken)
{
    static uint8_t buf[8192];
    IMPEncoderMapRoiCfg m;
    const uint8_t *map;
    int rc;

    memset(&m, 0, sizeof(m));
    m.map = buf;
    m.mapSize = bytes;
    m.type = IMP_MAPPINGTYPE_DIRECT;
    rc = IMP_Encoder_SetChnMapRoi(chn, &m, NULL);
    (void)OpenIMP_T32_E1MapTake(chn, 1, &map, taken);
    return rc;
}
