/*
 * IMP_Encoder_* error codes per (call, condition): T41 returns the codes of
 * the vendor libimp 1.2.6 imp_encoder.c.o (addresses in
 * src/t40/openimp_p2_encoder.c at each entry point), the T40 build keeps -1.
 * The expected values are written out here, not taken from the P2_EC_*
 * macros, so a wrong macro fails the test.  Re-uses the stub codec and
 * FrameSource of yuv_encode_test.c (its main is renamed and not run).
 */
#define main yuv_encode_main
#include "yuv_encode_test.c"
#undef main

#if defined(PLATFORM_T41)
#define V(code) ((int)(code))
#define VT40(code, t40) ((int)(code))
#else
#define V(code) (-1)
#define VT40(code, t40) (t40)
#endif

typedef struct {
    const char *call;
    const char *cond;
    int got;
    int want;
} CodeRow;

static CodeRow rows[128];
static int nrows;

#define ROW(callexpr, condtext, wantv) do {                             \
        rows[nrows].call = #callexpr;                                   \
        rows[nrows].cond = (condtext);                                  \
        rows[nrows].got = (callexpr);                                   \
        rows[nrows].want = (wantv);                                     \
        nrows++;                                                        \
    } while (0)

int main(void)
{
    IMPEncoderCHNAttr attr, chn_attr;
    IMPEncoderStream stream;
    IMPEncoderCHNStat stat;
    IMPEncoderJpegeQl ql;
    IMPEncoderRoiAttr roi;
    IMPEncoderMapRoiAttr map;
    IMPEncoderEncType type;
    int n, i;

    memset(&stream, 0, sizeof(stream));
    memset(&ql, 0, sizeof(ql));
    memset(&roi, 0, sizeof(roi));
    memset(&map, 0, sizeof(map));

    /* SetDefaultParam (vendor 0x6184) */
    ROW(IMP_Encoder_SetDefaultParam(&attr, (IMPEncoderProfile)(5u << 24),
                                    IMP_ENC_RC_MODE_CBR, 640, 368, 25, 1, 50,
                                    2, -1, 1000),
        "encode type > 4", V(0x80040002u));
    ROW(IMP_Encoder_SetDefaultParam(&attr, IMP_ENC_PROFILE_AVC_MAIN,
                                    IMP_ENC_RC_MODE_CBR, 640, 368, 25, 0, 50,
                                    2, -1, 1000),
        "frmRateDen 0", V(0x80040040u));
    ROW(IMP_Encoder_SetDefaultParam(&attr, IMP_ENC_PROFILE_AVC_MAIN,
                                    (IMPEncoderRcMode)9, 640, 368, 25, 1, 50,
                                    2, -1, 1000),
        "rc mode > 8, AVC", V(0x80040002u));
    ROW(IMP_Encoder_SetDefaultParam(&attr, IMP_ENC_PROFILE_JPEG,
                                    (IMPEncoderRcMode)9, 640, 368, 25, 1, 50,
                                    2, 75, 0),
        "rc mode > 8, JPEG", 0);
    ROW(IMP_Encoder_SetDefaultParam(NULL, IMP_ENC_PROFILE_AVC_MAIN,
                                    IMP_ENC_RC_MODE_CBR, 640, 368, 25, 1, 50,
                                    2, -1, 1000),
        "NULL attr (OpenIMP only)", -1);

    /* groups */
    ROW(IMP_Encoder_CreateGroup(P2_MAX_GROUPS), "group >= 6 (T40: 8)", V(0x80040002u));
    ROW(IMP_Encoder_DestroyGroup(P2_MAX_GROUPS), "group >= 6 (T40: 8)", V(0x80040002u));
    ROW(IMP_Encoder_DestroyGroup(1), "group not created", V(0x80040008u));

    /* nothing created: channel 8 = bad number, channel 0 = not created */
    IMP_Encoder_SetDefaultParam(&attr, IMP_ENC_PROFILE_AVC_MAIN,
                                IMP_ENC_RC_MODE_CBR, 640, 368, 25, 1, 50,
                                2, -1, 1000);
    ROW(IMP_Encoder_CreateChn(P2_MAX_CHANNELS, &attr), "channel >= 8 (T40: 13)", V(0x80040001u));
    ROW(IMP_Encoder_CreateChn(0, NULL), "NULL attr", V(0x80040010u));
    ROW(IMP_Encoder_DestroyChn(P2_MAX_CHANNELS), "channel >= 8 (T40: 13)", V(0x80040001u));
    ROW(IMP_Encoder_DestroyChn(0), "not created", V(0x80040008u));
    ROW(IMP_Encoder_RegisterChn(P2_MAX_GROUPS, 0), "group >= 6 (T40: 13)", V(0x80040001u));
    ROW(IMP_Encoder_RegisterChn(0, P2_MAX_CHANNELS), "channel >= 8 (T40: 13)", V(0x80040001u));
    ROW(IMP_Encoder_RegisterChn(0, 0), "not created", V(0x80040008u));
    ROW(IMP_Encoder_UnRegisterChn(P2_MAX_CHANNELS), "channel >= 8 (T40: 13)", V(0x80040001u));
    ROW(IMP_Encoder_UnRegisterChn(0), "not created", V(0x80040008u));
    ROW(IMP_Encoder_StartRecvPic(P2_MAX_CHANNELS), "channel >= 8 (T40: 13)", V(0x80040001u));
    ROW(IMP_Encoder_StartRecvPic(0), "not created", V(0x80040008u));
    ROW(IMP_Encoder_StopRecvPic(P2_MAX_CHANNELS), "channel >= 8 (T40: 13)", V(0x80040001u));
    ROW(IMP_Encoder_StopRecvPic(0), "not created", V(0x80040008u));
    ROW(IMP_Encoder_PollingStream(P2_MAX_CHANNELS, 0), "channel >= 8 (T40: 13)", V(0x80040001u));
    ROW(IMP_Encoder_PollingStream(0, 0), "not created", V(0x80040008u));
    ROW(IMP_Encoder_GetStream(P2_MAX_CHANNELS, &stream, 0), "channel >= 8 (T40: 13)", V(0x80040001u));
    ROW(IMP_Encoder_GetStream(0, &stream, 0), "not created", V(0x80040008u));
    ROW(IMP_Encoder_ReleaseStream(P2_MAX_CHANNELS, &stream), "channel >= 8 (T40: 13)", V(0x80040001u));
    ROW(IMP_Encoder_ReleaseStream(0, &stream), "not created", V(0x80040008u));
    ROW(IMP_Encoder_RequestIDR(P2_MAX_CHANNELS), "channel >= 8 (T40: 13)", V(0x80040001u));
    ROW(IMP_Encoder_RequestIDR(0), "not created", V(0x80040008u));
    ROW(IMP_Encoder_Query(P2_MAX_CHANNELS, &stat), "channel >= 8 (T40: 13)", V(0x80040001u));
    ROW(IMP_Encoder_Query(0, &stat), "not created", V(0x80040008u));
    ROW(IMP_Encoder_GetChnAttr(P2_MAX_CHANNELS, &chn_attr), "channel >= 8 (T40: 13)", V(0x80040001u));
    ROW(IMP_Encoder_GetChnAttr(0, &chn_attr), "not created", V(0x80040008u));
    ROW(IMP_Encoder_FlushStream(P2_MAX_CHANNELS), "channel >= 8 (T40: 13)", V(0x80040001u));
    ROW(IMP_Encoder_FlushStream(0), "not created", V(0x80040008u));
    ROW(IMP_Encoder_SetJpegeQl(P2_MAX_CHANNELS, &ql), "channel >= 8 (T40: 13)", V(0x80040001u));
    ROW(IMP_Encoder_SetJpegeQl(0, NULL), "NULL", V(0x80040010u));
    ROW(IMP_Encoder_GetJpegeQl(P2_MAX_CHANNELS, &ql), "channel >= 8 (T40: 13)", V(0x80040001u));
    ROW(IMP_Encoder_GetJpegeQl(0, NULL), "NULL", V(0x80040010u));
    ROW(IMP_Encoder_SetMaxStreamCnt(P2_MAX_CHANNELS, 2), "channel >= 8 (T40: 13)", V(0x80040001u));
    ROW(IMP_Encoder_GetMaxStreamCnt(P2_MAX_CHANNELS, &n), "channel >= 8 (T40: 13)", V(0x80040001u));
    ROW(IMP_Encoder_SetStreamBufSize(P2_MAX_CHANNELS, 1 << 20), "channel >= 8 (T40: 13)", V(0x80040001u));
    ROW(IMP_Encoder_GetStreamBufSize(P2_MAX_CHANNELS, (uint32_t *)&n), "channel >= 8 (T40: 13)", V(0x80040001u));
    ROW(IMP_Encoder_SetChnRoiAttr(P2_MAX_CHANNELS, &roi), "channel >= 8 (T40: 13)", V(0x80040001u));
    ROW(IMP_Encoder_SetChnRoiAttr(0, &roi), "not created", V(0x80040008u));
    ROW(IMP_Encoder_SetChnMapRoi(P2_MAX_CHANNELS, NULL), "NULL before channel", V(0x80040010u));
    ROW(IMP_Encoder_SetChnMapRoi(P2_MAX_CHANNELS, &map), "channel >= 8 (T40: 13)", V(0x80040001u));
    ROW(IMP_Encoder_SetChnMapRoi(0, &map), "not created", V(0x80040008u));
    ROW(IMP_Encoder_GetChnRoiAttr(P2_MAX_CHANNELS, &roi), "channel >= 8 (T40: 13)", V(0x80040001u));
    ROW(IMP_Encoder_SetChnResizeMode(P2_MAX_CHANNELS, 0), "channel >= 8 (T40: 13)", V(0x80040001u));
    /* T40 1.3.1 0x6d970 refuses it with -1 (the row had pinned our old 0, #2335 E1b-41) */
    ROW(IMP_Encoder_SetChnResizeMode(0, 0), "not created", V(0x80040008u));
    ROW(IMP_Encoder_GetChnEncType(P2_MAX_CHANNELS, &type), "channel >= 8 (T40: 13)", V(0x80040001u));
    ROW(IMP_Encoder_GetChnEncType(0, &type), "not created", V(0x80040008u));
    ROW(IMP_Encoder_GetFd(P2_MAX_CHANNELS), "channel >= 8 (T40: 13)", V(0x80040001u));
    ROW(IMP_Encoder_GetFd(0), "not created", V(0x80040008u));

    /* #2358 (review E1b-45): failures inside CreateChn (T41 1.2.6 0x696c,
     * 0x6d34); the channel is not created afterwards */
    stub_create_fail = 1;
    ROW(IMP_Encoder_CreateChn(0, &attr), "codec create fails", V(0x80048008u));
    ROW(p2_channels[0].created, "not created after codec failure", 0);
#if defined(PLATFORM_T41)
    attr.bEnableIvdc = 1;
    ROW(IMP_Encoder_CreateChn(0, &attr), "IVDC device missing", V(0x80042000u));
    attr.bEnableIvdc = 0;
    ROW(p2_channels[0].created, "not created after IVDC failure", 0);
#endif
    /* #2383: vendor AL_Codec_Encode_ValidateGopParam (T40 / T41
     * lib_codec.c.o 0x7c-0xac) fails the create for a GOP control mode
     * other than 2 / 4 / 16 (SMARTP 0xfe is mapped to 2 before) */
    attr.gopAttr.uGopCtrlMode = 0x33u;
    ROW(IMP_Encoder_CreateChn(0, &attr), "GOP mode 0x33", V(0x80048008u));
    ROW(p2_channels[0].created, "not created after GOP mode refusal", 0);
    attr.gopAttr.uGopCtrlMode = 0u;
    ROW(IMP_Encoder_CreateChn(0, &attr), "GOP mode 0", V(0x80048008u));
    attr.gopAttr.uGopCtrlMode = IMP_ENC_GOP_CTRL_MODE_DEFAULT;
    /* group 0 and channel 0 created, not registered */
    ROW(IMP_Encoder_CreateGroup(0), "create group 0", 0);
    ROW(IMP_Encoder_CreateChn(0, &attr), "create channel 0", 0);
    /* #2383 run time: stored by the vendor, refused by the glue's
     * SetGopParam: 0, nothing applied, the GOP in effect is read back */
    {
        IMPEncoderGopAttr g, back;
        int calls;

        memset(&back, 0, sizeof(back));
        IMP_Encoder_GetChnGopAttr(0, &back);
        g = back;
        g.uGopCtrlMode = 0x33u;
        g.uGopLength = (uint16_t)(back.uGopLength + 25u);
        calls = stub_gop_calls;
        ROW(IMP_Encoder_SetChnGopAttr(0, &g), "SetChnGopAttr mode 0x33", 0);
        ROW(stub_gop_calls - calls, "mode 0x33 not applied", 0);
        memset(&g, 0, sizeof(g));
        IMP_Encoder_GetChnGopAttr(0, &g);
        ROW((int)g.uGopCtrlMode, "mode kept after refusal",
            IMP_ENC_GOP_CTRL_MODE_DEFAULT);
        ROW((int)g.uGopLength, "length kept after refusal",
            (int)back.uGopLength);
        g = back;
        g.uGopCtrlMode = IMP_ENC_GOP_CTRL_MODE_PYRAMIDAL;
        calls = stub_gop_calls;
        ROW(IMP_Encoder_SetChnGopAttr(0, &g), "SetChnGopAttr PYRAMIDAL", 0);
        ROW(stub_gop_calls - calls, "PYRAMIDAL applied (coded as DEFAULT)", 1);
        g.uGopCtrlMode = IMP_ENC_GOP_CTRL_MODE_SMARTP;
        ROW(IMP_Encoder_SetChnGopAttr(0, &g), "SetChnGopAttr SMARTP", 0);
        ROW(stub_gop_calls - calls, "SMARTP applied as DEFAULT", 2);
    }
    ROW(IMP_Encoder_CreateChn(0, &attr), "already created", V(0x80040004u));
    ROW(IMP_Encoder_GetChnAttr(0, NULL), "NULL attr", V(0x80040010u));
    ROW(IMP_Encoder_SetMaxStreamCnt(0, 2), "created", V(0x80040004u));
    ROW(IMP_Encoder_SetStreamBufSize(0, 1 << 20), "created", V(0x80040004u));
    ROW(IMP_Encoder_PollingStream(0, 0), "not registered", V(0x80040020u));
    ROW(IMP_Encoder_RegisterChn(0, 0), "register", 0);
    ROW(IMP_Encoder_RegisterChn(0, 0), "already registered", V(0x80040080u));
    ROW(IMP_Encoder_GetStream(0, &stream, 0), "no stream", V(0x80044000u));
#if !defined(PLATFORM_T41)
    /* #2358 (review E1b-46): T40 1.3.1 SetChnAttrRcMode 0x6b40 stores the
     * mode only after SetRcParam succeeded (memcpy 0x6d58) */
    {
        IMPEncoderAttrRcMode bad, back;

        memset(&bad, 0, sizeof(bad));
        bad.rcMode = (IMPEncoderRcMode)99;
        ROW(IMP_Encoder_SetChnAttrRcMode(0, &bad), "rcMode 99", -1);
        memset(&back, 0, sizeof(back));
        ROW(IMP_Encoder_GetChnAttrRcMode(0, &back), "read-back", 0);
        ROW((int)back.rcMode, "mode kept after refusal", IMP_ENC_RC_MODE_CBR);
    }
#endif
    ROW(IMP_Encoder_UnRegisterChn(0), "unregister", 0);
    ROW(IMP_Encoder_DestroyChn(0), "destroy channel 0", 0);
    ROW(IMP_Encoder_DestroyGroup(0), "destroy group 0", 0);

    /* #2357 (review E1b-44): DestroyChn of a registered, receiving channel
     * stops and unregisters it itself (T41 1.2.6 0x9200 / 0x9220, T40 1.3.1
     * 0x6050 / 0x6070) and returns 0; the channel can be created again */
    ROW(IMP_Encoder_CreateGroup(0), "create group 0", 0);
    ROW(IMP_Encoder_CreateChn(0, &attr), "create channel 0", 0);
    ROW(IMP_Encoder_RegisterChn(0, 0), "register", 0);
    ROW(IMP_Encoder_StartRecvPic(0), "start", 0);
    ROW(IMP_Encoder_DestroyChn(0), "destroy registered + receiving", 0);
    ROW(p2_channels[0].created | p2_channels[0].registered, "channel gone", 0);
    ROW(IMP_Encoder_CreateChn(0, &attr), "create again", 0);
    ROW(IMP_Encoder_RegisterChn(0, 0), "register again", 0);
    ROW(IMP_Encoder_DestroyChn(0), "destroy registered", 0);
    ROW(IMP_Encoder_DestroyGroup(0), "destroy group 0", 0);

    for (i = 0; i < nrows; i++)
        CHECK(rows[i].got == rows[i].want, "%s [%s]: got 0x%08x want 0x%08x",
              rows[i].call, rows[i].cond, (unsigned int)rows[i].got,
              (unsigned int)rows[i].want);
    if (failures) {
        fprintf(stderr, "encoder codes: %d of %d rows wrong\n", failures, nrows);
        return 1;
    }
    printf("encoder codes: %d rows OK\n", nrows);
    return 0;
}
