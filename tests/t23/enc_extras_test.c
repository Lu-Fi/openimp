/* E2-21 (#2336): what the application set on a T23 channel ends with
 * DestroyChn (vendor 1.3.0 memset of the 2632-byte record, 0x5225c), the
 * other channels keep theirs. */
#include <stdio.h>
#include <string.h>

#include "t23/openimp_t23_encoder.c"

static int failures;
#define CHECK(c) do { if (!(c)) { failures++; \
    fprintf(stderr, "FAIL %d: %s\n", __LINE__, #c); } } while (0)

static OpenIMPT23P2View view;
int openimp_t23_p2_call(int channel, OpenIMPT23P2Fn fn, void *arg)
{ (void)channel; return fn(&view, arg); }
int openimp_t23_p2_initialized(void) { return 0; }
T23HelixBridge *OpenIMP_T23_CodecBridge(void *codec) { (void)codec; return NULL; }
int AL_Codec_Encode_SetFrameLossThd(void *codec, uint32_t bytes)
{ (void)codec; (void)bytes; return 0; }

static void set_all(int chn)
{
    IMPEncoderGDRCfg gdr = { .enable = true, .gdrCycle = 50, .gdrFrames = 5 };
    IMPEncoderAttrFrmUsed used;

    memset(&used, 1, sizeof(used));
    view.created = 0;
    CHECK(IMP_Encoder_SetFisheyeEnableStatus(chn, 1) == 0);
    CHECK(IMP_Encoder_SetRdBufShare(chn, 1) == 0);
    view.created = 1;
    CHECK(IMP_Encoder_Setframelossthd(chn, 12345) == 0);
    CHECK(IMP_Encoder_SetGDRCfg(chn, &gdr) == 0);
    CHECK(IMP_Encoder_SetChnInitQP(chn, 33) == 0);
    CHECK(IMP_Encoder_SetChnFrmUsedMode(chn, &used) == 0);
}

int main(void)
{
    static const T23EncExtra none;
    T23EncExtra keep;
    uint32_t thd = 1;
    int fe = 1;

    set_all(1);
    set_all(2);
    keep = extras[2];
    CHECK(memcmp(&extras[1], &keep, sizeof(keep)) == 0);
    openimp_t23_enc_chn_reset(1);
    openimp_t23_enc_chn_reset(-1);
    openimp_t23_enc_chn_reset(T23_ENC_CHANNELS);
    CHECK(memcmp(&extras[1], &none, sizeof(none)) == 0);
    CHECK(memcmp(&extras[2], &keep, sizeof(keep)) == 0);
    CHECK(IMP_Encoder_Getframelossthd(1, &thd) == 0 && thd == 0u);
    CHECK(IMP_Encoder_GetFisheyeEnableStatus(1, &fe) == 0 && fe == 0);
    /* #2335 E1b-19: x + w that wraps in 32 bits is outside the picture */
    {
        static IMPEncoderCHNAttr attr;
        IMPEncoderCropCfg crop = { .enable = 1, .x = 16, .y = 16, .w = 320, .h = 160 };

        attr.encAttr.picWidth = 640;
        attr.encAttr.picHeight = 360;
        view.attr = &attr;
        view.codec_type = IMP_ENC_TYPE_JPEG;    /* checked, nothing to push */
        CHECK(IMP_Encoder_SetChnCrop(1, &crop) == 0);
        crop.x = 0xfffffff0u;
        CHECK(IMP_Encoder_SetChnCrop(1, &crop) == -1);
        crop.x = 16;
        crop.h = 0xfffffff8u;
        CHECK(IMP_Encoder_SetChnCrop(1, &crop) == -1);
    }
    if (!failures)
        printf("t23 encoder extras: OK\n");
    return failures != 0;
}
