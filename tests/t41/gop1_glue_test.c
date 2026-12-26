/*
 * #2421: the T41 glue hands the codec the IDR distance uGopLength *
 * uMaxSameSenceCnt (#475), but vendor libimp 1.2.5 / 1.2.6 keeps the GOP
 * length apart (imp_encoder.c.o 0x30e8-0x310c: {length, freqIDR = length *
 * same-scene}); ValidateGopParam (lib_codec.c.o 0x40-0x80) rounds the length
 * up to the reduced rate, and the default GOP manager (RateCtrl_11.c.o
 * 0x1600-0x160c / 0x1950-0x195c) codes every picture intra when it is below
 * 2.  OpenIMP has no non-IDR I picture: such a channel must reach the codec
 * with distance 1 (all IDR, the GOP 1 rate-control path of #2371), every
 * other channel keeps the IDR distance.  Re-uses the stub codec of
 * yuv_encode_test.c (its main is renamed and not run).
 */
#define main yuv_encode_main
#include "yuv_encode_test.c"
#undef main

static int gop1_failures;

#define GOP_EXPECT(cond, ...) do {                                      \
        if (!(cond)) {                                                  \
            fprintf(stderr, "FAIL: " __VA_ARGS__);                      \
            fputc('\n', stderr);                                        \
            gop1_failures++;                                            \
        }                                                               \
    } while (0)

/* create channel 0 with (gop, same-scene, rate), check the codec GOP at
 * create and the GOP attribute handed over after it, destroy again */
static void create_case(int gop, int same_scene, int num, int den,
                        uint32_t want, const char *name)
{
    IMPEncoderCHNAttr attr;

    if (IMP_Encoder_SetDefaultParam(&attr, IMP_ENC_PROFILE_AVC_MAIN,
                                    IMP_ENC_RC_MODE_CBR, 640, 368, num, den,
                                    gop, same_scene, -1, 1500) != 0) {
        GOP_EXPECT(0, "%s: SetDefaultParam", name);
        return;
    }
    stub_create_gop = 0u;
    stub_gop_length = 0u;
    if (IMP_Encoder_CreateChn(0, &attr) != 0) {
        GOP_EXPECT(0, "%s: CreateChn", name);
        return;
    }
    GOP_EXPECT(stub_create_gop == want, "%s: codec GOP at create %u want %u",
               name, (unsigned)stub_create_gop, (unsigned)want);
    GOP_EXPECT(stub_gop_length == want, "%s: SetGopParam length %u want %u",
               name, (unsigned)stub_gop_length, (unsigned)want);
    GOP_EXPECT(IMP_Encoder_DestroyChn(0) == 0, "%s: DestroyChn", name);
}

int main(void)
{
    IMPEncoderCHNAttr attr;

    GOP_EXPECT(IMP_Encoder_CreateGroup(0) == 0, "CreateGroup");

    /* #2421 device case (.34): GOP 1, same-scene 2 at 1 fps; old glue 2 */
    create_case(1, 2, 1, 1, 1u, "gop1 ss2 1fps");
    /* rate 1/2 (reduced numerator 1), same-scene 3: still length 1 */
    create_case(1, 3, 1, 2, 1u, "gop1 ss3 0.5fps");
    /* GOP 1 with same-scene 1 was all IDR already */
    create_case(1, 1, 1, 1, 1u, "gop1 ss1 1fps");
    /* the length rounds up to the rate: no intra-only channel */
    create_case(1, 2, 25, 1, 25u, "gop1 ss2 25fps");
    create_case(2, 2, 1, 1, 4u, "gop2 ss2 1fps");
    /* #475 regression: GOP 25 at 20 fps -> IDR every 40 */
    create_case(25, 1, 20, 1, 40u, "gop25 ss1 20fps");
    create_case(25, 2, 25, 1, 50u, "gop25 ss2 25fps");

    /* run time: SetChnGopLength(1) on a 1 fps same-scene 2 channel */
    if (IMP_Encoder_SetDefaultParam(&attr, IMP_ENC_PROFILE_AVC_MAIN,
                                    IMP_ENC_RC_MODE_CBR, 640, 368, 1, 1, 4,
                                    2, -1, 1500) == 0 &&
        IMP_Encoder_CreateChn(0, &attr) == 0) {
        stub_gop_length = 0u;
        GOP_EXPECT(IMP_Encoder_SetChnGopLength(0, 1) == 0, "SetChnGopLength");
        GOP_EXPECT(stub_gop_length == 1u, "SetChnGopLength(1) length %u want 1",
                   (unsigned)stub_gop_length);
        GOP_EXPECT(IMP_Encoder_DestroyChn(0) == 0, "DestroyChn run time");
    } else {
        GOP_EXPECT(0, "run-time channel create");
    }
    /* #2422: the read-back is the GOP length, not the IDR distance; writing
     * it back must not stretch the GOP */
    if (IMP_Encoder_SetDefaultParam(&attr, IMP_ENC_PROFILE_AVC_MAIN,
                                    IMP_ENC_RC_MODE_CBR, 640, 368, 25, 1, 25,
                                    2, -1, 1500) == 0 &&
        IMP_Encoder_CreateChn(0, &attr) == 0) {
        P2EncoderChannel *ch = &p2_channels[0];
        IMPEncoderGopAttr gop;
        int i;

        ch->rb_hold = 0;        /* the first picture went through */
        for (i = 0; i < 3; i++) {
            GOP_EXPECT(IMP_Encoder_GetChnGopAttr(0, &gop) == 0, "GetChnGopAttr");
            GOP_EXPECT(gop.uGopLength == 25, "read-back %d: %u want 25", i,
                       (unsigned)gop.uGopLength);
            GOP_EXPECT(IMP_Encoder_SetChnGopAttr(0, &gop) == 0, "SetChnGopAttr");
            ch->rb_hold = 0;
            GOP_EXPECT(stub_gop_length == 50u, "write back %d: IDR distance %u want 50",
                       i, (unsigned)stub_gop_length);
        }
        /* a new length at run time takes one second more: 55, rounded 75, IDR 125 */
        GOP_EXPECT(IMP_Encoder_SetChnGopLength(0, 30) == 0, "SetChnGopLength 30");
        ch->rb_hold = 0;
        GOP_EXPECT(IMP_Encoder_GetChnGopAttr(0, &gop) == 0 && gop.uGopLength == 75 &&
                   stub_gop_length == 125u, "SetChnGopLength(30): %u / %u",
                   (unsigned)gop.uGopLength, (unsigned)stub_gop_length);
        GOP_EXPECT(IMP_Encoder_DestroyChn(0) == 0, "DestroyChn read-back");
    } else {
        GOP_EXPECT(0, "read-back channel create");
    }
    GOP_EXPECT(IMP_Encoder_DestroyGroup(0) == 0, "DestroyGroup");

    if (gop1_failures) {
        fprintf(stderr, "gop1 glue: %d failures\n", gop1_failures);
        return 1;
    }
    printf("gop1 glue: OK\n");
    return 0;
}
