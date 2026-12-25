/*
 * E1a-21 / E1a-22 / E1a-27: H.264 profile coherency and the profile
 * dependent T31/T40 Enc1 command words (src/t40/avpu_avc_profile.h).
 *
 * Expected values:
 * - High/CABAC and Baseline/CAVLC words 0/2/9: vendor T31 1.1.6 command
 *   captures (codec-t40.c fill_cmd_regs_enc1 comments, docs/T31_HEVC.md).
 * - Main/CABAC: derived from the vendor packer (SliceParamToCmdRegsEnc1:
 *   word 0 bits 11:10 = max TU log2 - 2, word 2 bit 10 = entropy) with the
 *   AL_Settings_CheckCoherency values (max TU log2 2 below High, scaling
 *   list flat below High).
 */
#include <assert.h>
#include <stdint.h>
#include <stdio.h>

#include "t40/avpu_avc_profile.h"

/* SliceParamToCmdRegsEnc1 word 0 / word 2 bit sources. */
static uint32_t vendor_word0(uint32_t max_tu_log2)
{
    return 0x80000000u | 0x11u | (((2u - 2u) & 3u) << 8) |
           (((max_tu_log2 - 2u) & 3u) << 10) | (((3u - 4u) & 7u) << 20) |
           (((4u - 4u) & 7u) << 24);
}

static void check(uint32_t idc, uint32_t entropy_in, uint32_t profile,
                  uint32_t entropy, uint32_t sps_idc, uint32_t w0,
                  uint32_t w2, uint32_t w9, uint32_t w9_fixqp)
{
    uint32_t p = 99u, e = entropy_in;

    assert(avpu_avc_profile_coherency(idc, &p, &e) == 1);
    if (p != profile || e != entropy ||
        avpu_avc_sps_profile_idc(p) != sps_idc ||
        avpu_avc_enc1_cmd00(p) != w0 || avpu_avc_enc1_cmd02(e) != w2 ||
        avpu_avc_enc1_cmd09(p, 0xfc010000u) != w9 ||
        avpu_avc_enc1_cmd09(p, 0xfc000000u) != w9_fixqp) {
        fprintf(stderr,
                "idc %u entropy %u: profile %u entropy %u sps %u "
                "w0 %08x w2 %08x w9 %08x/%08x\n",
                idc, entropy_in, p, e, avpu_avc_sps_profile_idc(p),
                avpu_avc_enc1_cmd00(p), avpu_avc_enc1_cmd02(e),
                avpu_avc_enc1_cmd09(p, 0xfc010000u),
                avpu_avc_enc1_cmd09(p, 0xfc000000u));
        assert(0);
    }
    printf("profile_idc %3u entropy %u -> sps %3u %s w0 %08x w2 %08x w9 %08x\n",
           idc, entropy_in, sps_idc, e ? "CABAC" : "CAVLC", w0, w2, w9);
}

int main(void)
{
    uint32_t p = 7u, e = 1u;

    /* High/CABAC: the captured default words, unchanged. */
    check(100u, 1u, AVPU_AVC_PROFILE_HIGH, 1u, 100u,
          0x80700411u, 0x4010ad50u, 0xfc010000u, 0xfc000000u);
    /* High/CAVLC (SetEntropyMode): 8x8 + scaling lists stay, CAVLC. */
    check(100u, 0u, AVPU_AVC_PROFILE_HIGH, 0u, 100u,
          0x80700411u, 0x4010a950u, 0xfc010000u, 0xfc000000u);
    /* Main/CABAC: E1a-27 derived words. */
    check(77u, 1u, AVPU_AVC_PROFILE_MAIN, 1u, 77u,
          0x80700011u, 0x4010ad50u, 0x3c010000u, 0x3c000000u);
    check(77u, 0u, AVPU_AVC_PROFILE_MAIN, 0u, 77u,
          0x80700011u, 0x4010a950u, 0x3c010000u, 0x3c000000u);
    /* Baseline: captured 0x80700011 / 0x4010a950 / 0x3c010000; CABAC
     * requests are forced to CAVLC (vendor CheckCoherency). */
    check(66u, 0u, AVPU_AVC_PROFILE_BASELINE, 0u, 66u,
          0x80700011u, 0x4010a950u, 0x3c010000u, 0x3c000000u);
    check(66u, 1u, AVPU_AVC_PROFILE_BASELINE, 0u, 66u,
          0x80700011u, 0x4010a950u, 0x3c010000u, 0x3c000000u);

    /* The packer formula gives the same word 0. */
    assert(vendor_word0(3u) == avpu_avc_enc1_cmd00(AVPU_AVC_PROFILE_HIGH));
    assert(vendor_word0(2u) == avpu_avc_enc1_cmd00(AVPU_AVC_PROFILE_MAIN));
    assert((avpu_avc_enc1_cmd02(1u) ^ avpu_avc_enc1_cmd02(0u)) == 0x400u);

    /* Unknown profile_idc: caller keeps its default, outputs untouched. */
    assert(avpu_avc_profile_coherency(0u, &p, &e) == 0 && p == 7u && e == 1u);
    assert(avpu_avc_profile_coherency(88u, &p, &e) == 0 && p == 7u && e == 1u);

    /* #2248 fallback: CAVLC runs as CABAC, Baseline as High (the
     * decodable stream of before #2212, byte-equal words). */
    {
        static const uint32_t cases[][4] = {
            /* profile in, entropy in, profile out, entropy out */
            { AVPU_AVC_PROFILE_BASELINE, 0u, AVPU_AVC_PROFILE_HIGH, 1u },
            { AVPU_AVC_PROFILE_MAIN, 0u, AVPU_AVC_PROFILE_MAIN, 1u },
            { AVPU_AVC_PROFILE_HIGH, 0u, AVPU_AVC_PROFILE_HIGH, 1u },
            { AVPU_AVC_PROFILE_MAIN, 1u, AVPU_AVC_PROFILE_MAIN, 1u },
            { AVPU_AVC_PROFILE_HIGH, 1u, AVPU_AVC_PROFILE_HIGH, 1u },
        };
        unsigned int k;

        for (k = 0; k < sizeof(cases) / sizeof(cases[0]); ++k) {
            p = cases[k][0];
            e = cases[k][1];
            avpu_avc_cabac_fallback(&p, &e);
            assert(p == cases[k][2] && e == cases[k][3]);
        }
        p = AVPU_AVC_PROFILE_BASELINE;
        e = 0u;
        avpu_avc_cabac_fallback(&p, &e);
        assert(avpu_avc_enc1_cmd00(p) == 0x80700411u &&
               avpu_avc_enc1_cmd02(e) == 0x4010ad50u &&
               avpu_avc_enc1_cmd09(p, 0xfc010000u) == 0xfc010000u &&
               avpu_avc_sps_profile_idc(p) == 100u);
    }

    puts("t40 avc profile test: PASS");
    return 0;
}
