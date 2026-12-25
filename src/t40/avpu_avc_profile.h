#ifndef OPENIMP_AVPU_AVC_PROFILE_H
#define OPENIMP_AVPU_AVC_PROFILE_H

/*
 * H.264 profile coherency and the profile-dependent AVPU command bits of
 * T31 / T40 / T41 (E1a-21, E1a-22, E1a-27).  Pure integer helpers,
 * host-tested in tests/t40/avc_profile_test.c.
 *
 * Vendor (object-relative addresses in libimp.a):
 * - AL_Settings_CheckCoherency: AVC max transform size log2 3, but 2 when
 *   profile_idc < 100 (T31 1.1.6 Settings.c.o 0x1b9c-0x1be0, T40 1.3.1
 *   0x1894-0x18a4, T41 1.2.6 0x2c0c-0x2c28); profile_idc < 100 also sets
 *   the scaling list flat (T31 0x1c08-0x1c18, "ScalingList is not
 *   allowed"); profile_idc 66 with CABAC is forced to CAVLC (T31
 *   0x1c7c + 0x2554-0x2568, T40 0x1930-0x1950, T41 0x2ce4-0x2cf4).
 * - AL_AVC_GenerateSPS: profile_idc = low byte of the requested profile,
 *   constraint flags = profile bits 8..13 (0 for the IMP profiles).
 * - T31/T40 SliceParamToCmdRegsEnc1: word 0 bits 11:10 = max TU log2 - 2,
 *   word 2 bit 10 = entropy mode (T31 0x6c-0x88 / 0x1e0-0x200, T40
 *   0x190-0x1ac / 0x2e4-0x2f8), word 9 bits 31:30 = scaling list
 *   present / load (docs/T31_HEVC.md).
 * - T41 ChanParamToCmdRegs: word 0 bits 11:10 = max TU log2 - 2 (chan
 *   +94, 0x2c-0x40), word 3 bit 10 and entropy word 1 bit 10 = entropy
 *   mode (chan +100, 0x114-0x19c, 0x318-0x334), word 152 bit 6 = scaling
 *   list option (chan +56 bit 5, 0x20c-0x264).
 */
#include <stdint.h>

#define AVPU_AVC_PROFILE_BASELINE 0u /* HW_PROFILE_BASELINE */
#define AVPU_AVC_PROFILE_MAIN     1u /* HW_PROFILE_MAIN */
#define AVPU_AVC_PROFILE_HIGH     2u /* HW_PROFILE_HIGH */

/* Requested profile_idc -> HW profile + entropy after the vendor
 * coherency rules.  Returns 0 for an unknown profile_idc (the caller keeps
 * its old default and the outputs are untouched). */
static inline int avpu_avc_profile_coherency(uint32_t profile_idc,
                                             uint32_t *profile,
                                             uint32_t *entropy)
{
    switch (profile_idc) {
    case 66:
        *profile = AVPU_AVC_PROFILE_BASELINE;
        *entropy = 0u; /* CABAC not allowed in Baseline */
        return 1;
    case 77:
        *profile = AVPU_AVC_PROFILE_MAIN;
        *entropy = *entropy ? 1u : 0u;
        return 1;
    case 100:
        *profile = AVPU_AVC_PROFILE_HIGH;
        *entropy = *entropy ? 1u : 0u;
        return 1;
    default:
        return 0;
    }
}

/* CAVLC needs the non-aligned slice-header tail spliced into Enc2
 * (vendor SliceParamToCmdRegsEnc2 word 0x1e bits 28:24 / word 0x1f); the
 * AVPU path does not do that yet (#2248), a CAVLC stream is undecodable
 * (T40 device proof of #2212).  Until then every CAVLC request runs as
 * CABAC and Baseline as High (the decodable stream of before #2212). */
static inline void avpu_avc_cabac_fallback(uint32_t *profile,
                                           uint32_t *entropy)
{
    if (*entropy)
        return;
    *entropy = 1u;
    if (*profile == AVPU_AVC_PROFILE_BASELINE)
        *profile = AVPU_AVC_PROFILE_HIGH;
}

static inline uint32_t avpu_avc_sps_profile_idc(uint32_t profile)
{
    return profile == AVPU_AVC_PROFILE_HIGH ? 100u :
           profile == AVPU_AVC_PROFILE_MAIN ? 77u : 66u;
}

/* 8x8 transform and scaling lists exist only in High. */
static inline int avpu_avc_high_tools(uint32_t profile)
{
    return profile == AVPU_AVC_PROFILE_HIGH;
}

/* T31/T40 Enc1 word 0: High 0x80700411 (vendor capture), else max TU
 * log2 2 = 0x80700011 (vendor Baseline capture). */
static inline uint32_t avpu_avc_enc1_cmd00(uint32_t profile)
{
    return avpu_avc_high_tools(profile) ? 0x80700411u : 0x80700011u;
}

/* T31/T40 Enc1 word 2: CABAC 0x4010ad50, CAVLC 0x4010a950 (captures). */
static inline uint32_t avpu_avc_enc1_cmd02(uint32_t entropy)
{
    return entropy ? 0x4010ad50u : 0x4010a950u;
}

/* T31/T40 Enc1 word 9: scaling list bits 31:30 only in High
 * (vendor Baseline capture 0x3c010000 vs High 0xfc010000). */
static inline uint32_t avpu_avc_enc1_cmd09(uint32_t profile, uint32_t word)
{
    return avpu_avc_high_tools(profile) ? word : (word & ~0xc0000000u);
}

#endif
