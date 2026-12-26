#include <assert.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include "t40/t41_command_builder.h"
#include "t40/t41_command_layout.h"
#include "t40/t41_hw_rate_control.h"

/* IMP default attributes: uMaxPictureSize = bit rate (pMaxPictureSize[I]),
 * P / B derived by the vendor channel create (I / 1.4, P / 1.3). */
#define IMP_DEFAULT_MAX(br)                                              \
    { (uint32_t)((uint64_t)((uint64_t)(br) * 5u / 7u) * 10u / 13u),      \
      (uint32_t)((uint64_t)(br) * 5u / 7u), (uint32_t)(br) }

typedef struct ExpectedWord {
    uint16_t index;
    uint32_t value;
} ExpectedWord;

static void assert_command(const OpenIMPT41CommandParams *params,
                           const ExpectedWord *words, size_t word_count)
{
    uint32_t slot[OPENIMP_T41_CL_SLOT_SIZE / sizeof(uint32_t)];
    uint32_t expected[OPENIMP_T41_CL_SLOT_SIZE / sizeof(uint32_t)];
    size_t i;

    memset(slot, 0xa5, sizeof(slot));
    memset(expected, 0, sizeof(expected));
    for (i = 0; i < word_count; ++i)
        expected[words[i].index] = words[i].value;

    assert(openimp_t41_build_command(slot, sizeof(slot), params) == 0);
    for (i = 0; i < sizeof(slot) / sizeof(slot[0]); ++i) {
        if (slot[i] != expected[i]) {
            fprintf(stderr,
                    "command mismatch word %zu: got %08x expected %08x\n",
                    i, slot[i], expected[i]);
            assert(slot[i] == expected[i]);
        }
    }
}

/* E1a-22: Baseline/Main and CAVLC on the vendor 1.2.6 ChanParamToCmdRegs
 * bits (avpu_avc_profile.h).  Only these bits may move; the High/CABAC
 * words stay the captured ones. */
static void test_avc_profile_bits(void)
{
    OpenIMPT41CommandParams params = {
        .width = 1920, .height = 1080, .bitrate = 3000000,
        .fps_num = 25, .fps_den = 1,
        .min_qp = 34, .picture_qp = 34, .max_qp = 51,
        .rate_control_qp = 34,
        .picture_number = 0, .is_idr = 1,
        .source_y = 0x06b0ad00, .source_uv = 0x06d08d00,
        .reconstruction_y = 0x0634b200,
        .reconstruction_uv = 0x0655fa00,
        .reconstruction_map_luma = 0x06669e00,
        .reconstruction_map_chroma = 0x0666c000,
        .stream_buffer = 0x066fe700,
        .stream_part_offset = 0x000e7a80,
        .ep2 = 0x066f6680, .ep1 = 0x066f0000,
        .mv_current = 0x06670700, .ep3 = 0x06335d00,
    };
    static uint32_t high[OPENIMP_T41_CL_SLOT_SIZE / sizeof(uint32_t)];
    static uint32_t other[OPENIMP_T41_CL_SLOT_SIZE / sizeof(uint32_t)];
    const size_t e1 = OPENIMP_T41_CL_ENTROPY_OFFSET / 4u + 1u;
    unsigned int mode;
    size_t i;

    assert(openimp_t41_build_command(high, sizeof(high), &params) == 0);
    assert(high[0] == 0x80700400u && high[3] == 0x40000d50u);
    assert(high[152] == 0xf6u && (high[e1] & 0x400u) != 0u);
    /* 1 = Main/CABAC, 2 = High/CAVLC, 3 = Baseline (CAVLC) */
    for (mode = 1u; mode <= 3u; ++mode) {
        params.avc_no_high_tools = (mode & 1u) ? 1u : 0u;
        params.avc_cavlc = (mode & 2u) ? 1u : 0u;
        params.avc_splice = 0x16380407u; /* #2248: CAVLC only */
        assert(openimp_t41_build_command(other, sizeof(other), &params) == 0);
        for (i = 0; i < sizeof(high) / sizeof(high[0]); ++i) {
            uint32_t mask = 0u;

            if (i == 0u && params.avc_no_high_tools)
                mask = 0x00000c00u;
            if (i == 152u && params.avc_no_high_tools)
                mask = 0x00000040u;
            if ((i == 3u || i == e1) && params.avc_cavlc)
                mask = 0x00000400u;
            if ((i == 6u || i == e1 + 4u) && params.avc_cavlc) {
                assert((i == 6u || i == 0x814u / 4u) &&
                       other[i] == 0x16380407u && high[i] == 0u);
                continue;
            }
            if (other[i] != (high[i] & ~mask)) {
                fprintf(stderr, "profile mode %u word %zu: %08x, High %08x\n",
                        mode, i, other[i], high[i]);
                assert(0);
            }
        }
    }
    /* HEVC ignores the AVC switches. */
    params.codec_hevc = 1u;
    params.avc_no_high_tools = 0u;
    params.avc_cavlc = 0u;
    assert(openimp_t41_build_command(high, sizeof(high), &params) == 0);
    params.avc_no_high_tools = 1u;
    params.avc_cavlc = 1u;
    assert(openimp_t41_build_command(other, sizeof(other), &params) == 0);
    assert(memcmp(high, other, sizeof(high)) == 0);
}

static void test_main_idr_oracle(void)
{
    const OpenIMPT41CommandParams params = {
        .width = 1920, .height = 1080, .bitrate = 3000000,
        .fps_num = 25, .fps_den = 1,
        .gop_length = 25, .max_picture_bits = IMP_DEFAULT_MAX(3000000),
        .min_qp = 34, .picture_qp = 34, .max_qp = 51,
        .rate_control_qp = 34,
        .picture_number = 0, .is_idr = 1,
        .source_y = 0x06b0ad00, .source_uv = 0x06d08d00,
        .reference_luma_offset = 0x000f0000,
        .reference_chroma_offset = 0x00078000,
        .reconstruction_y = 0x0634b200,
        .reconstruction_uv = 0x0655fa00,
        .reconstruction_map_luma = 0x06669e00,
        .reconstruction_map_chroma = 0x0666c000,
        .reconstruction_luma_offset = 0x000d9800,
        .reconstruction_chroma_offset = 0x0006cc00,
        .stream_buffer = 0x066fe700,
        .stream_part_offset = 0x000e7a80,
        .ep2 = 0x066f6680, .ep1 = 0x066f0000,
        .mv_current = 0x06670700, .ep3 = 0x06335d00,
    };
    static const ExpectedWord expected[] = {
        {0, 0x80700400}, {1, 0x008600ef}, {2, 0x00010006},
        {3, 0x40000d50}, {5, 0x00001fdf},
        {12, 0xffffffff}, {13, 0xffffffff},
        {24, 0x21220000}, {25, 0x00083f1f}, {27, 0x00043077},
        {29, 0x00000c80}, {32, 0x80043077},
        {34, 0x00077000}, {40, 0x06b0ad00}, {42, 0x06d08d00},
        {52, 0x00000780}, {53, 0x00000780},
        {108, 0x000f0000}, {109, 0x00078000},
        {110, 0x00214800}, {111, 0x0010a400},
        {112, 0x0634b200}, {114, 0x0655fa00},
        {118, 0x06669e00}, {120, 0x0666c000},
        {124, 0x000d9800}, {125, 0x0006cc00},
        {126, 0x00214800}, {127, 0x0010a400},
        {128, 0x02001e00}, {129, 0x02001e00}, {130, 0x00000200},
        {136, 0x066fe700}, {139, 0x000e7a80}, {140, 0x00000220},
        {141, 0x000e7860}, {152, 0x000000f6}, {153, 0x007fe7ff},
        {154, 0x066f6680}, {156, 0x066f0000}, {160, 0x06670700},
        {176, 0xf40001ce}, {177, 0x00000aea}, {178, 0x3f000075},
        {179, 0x22223322}, {180, 0xc3d00015}, {181, 0x00000001},
        {182, 0x06335d00},
        {512, 0x000a0c80}, {513, 0x21220d06},
        {515, 0x00077000}, {516, 0x00001fdf},
    };

    assert_command(&params, expected, sizeof(expected) / sizeof(expected[0]));
}

static void test_sub_first_p_oracle(void)
{
    const OpenIMPT41CommandParams params = {
        .width = 640, .height = 360, .bitrate = 1000000,
        .fps_num = 25, .fps_den = 1,
        .gop_length = 25, .max_picture_bits = IMP_DEFAULT_MAX(1000000),
        .min_qp = 34, .picture_qp = 34, .max_qp = 51,
        .rate_control_qp = 38,
        .picture_number = 1, .is_idr = 0,
        .source_y = 0x0715b100, .source_uv = 0x07194900,
        .reference_y = 0x068ecd00, .reference_uv = 0x06930500,
        .reference_map_luma = 0x06952100,
        .reference_map_chroma = 0x06952d00,
        .reference_luma_offset = 0x0000f000,
        .reference_chroma_offset = 0x00007800,
        .reconstruction_y = 0x068ecd00,
        .reconstruction_uv = 0x06930500,
        .reconstruction_map_luma = 0x06953300,
        .reconstruction_map_chroma = 0x06953f00,
        .reconstruction_luma_offset = 0x00007800,
        .reconstruction_chroma_offset = 0x00003c00,
        .stream_buffer = 0x0699af00,
        .stream_part_offset = 0x00030b00,
        .ep2 = 0x06969280, .ep1 = 0x06962d00,
        .mv_previous = 0x06954600, .mv_current = 0x0695ba00,
        .ep3 = 0x068d6300,
    };
    static const ExpectedWord expected[] = {
        {0, 0x80700400}, {1, 0x002c004f}, {2, 0x00010006},
        {3, 0x40000d50}, {5, 0x00000397}, {8, 0x00000002},
        {12, 0xffffffff}, {13, 0xffffffff},
        {24, 0x11220000}, {25, 0x00083f1f}, {27, 0x00016427},
        {29, 0x00000c80}, {32, 0x80016027}, {33, 0x12000000},
        {34, 0x00027000}, {40, 0x0715b100}, {42, 0x07194900},
        {52, 0x00000280}, {53, 0x00000280},
        {66, 0x068ecd00}, {68, 0x06930500},
        {72, 0x06952100}, {74, 0x06952d00},
        {108, 0x0000f000}, {109, 0x00007800},
        {110, 0x00043800}, {111, 0x00021c00},
        {112, 0x068ecd00}, {114, 0x06930500},
        {118, 0x06953300}, {120, 0x06953f00},
        {124, 0x00007800}, {125, 0x00003c00},
        {126, 0x00043800}, {127, 0x00021c00},
        {128, 0x02000a00}, {129, 0x02000a00}, {130, 0x00000200},
        {136, 0x0699af00}, {139, 0x00030b00}, {140, 0x00000220},
        {141, 0x000308e0}, {152, 0x000000f6}, {153, 0x0000203b},
        {154, 0x06969280}, {156, 0x06962d00},
        {158, 0x06954600}, {160, 0x0695ba00},
        {176, 0xf4000107}, {177, 0x00000e67}, {178, 0x3f0000d9},
        {179, 0x22223326}, {180, 0xc210001c}, {181, 0x00000001},
        {182, 0x068d6300},
        {512, 0x000a0c80}, {513, 0x11220d06},
        {515, 0x00027000}, {516, 0x00000397},
    };

    assert_command(&params, expected, sizeof(expected) / sizeof(expected[0]));

    /* The runtime controller advances header, command, entropy, and word-179
     * picture QP together. Keep the non-default packing independently pinned
     * while retaining the captured QP-34 full-slot oracle above. */
    {
        OpenIMPT41CommandParams selected = params;
        uint32_t slot[OPENIMP_T41_CL_SLOT_SIZE / sizeof(uint32_t)];

        selected.picture_qp = 38u;
        assert(openimp_t41_build_command(
                   slot, sizeof(slot), &selected) == 0);
        assert(slot[24] == 0x11260000u);
        assert(slot[179] == 0x22263326u);
        assert(slot[OPENIMP_T41_CL_ENTROPY_OFFSET / sizeof(uint32_t) + 1u] ==
               0x11260d06u);
    }
}

/* Vendor libimp 1.2.6 FixQP P picture (capture .32, 1280x720 QP 30,
 * picture 19): no HWRC words and no EP3 pointer. */
static void test_fixqp_p_oracle(void)
{
    const OpenIMPT41CommandParams params = {
        .width = 1280, .height = 720, .bitrate = 2000000,
        .fps_num = 15, .fps_den = 1,
        .gop_length = 25, .max_picture_bits = IMP_DEFAULT_MAX(2000000),
        .min_qp = 30, .picture_qp = 30, .max_qp = 30,
        .rate_control_qp = 30,
        .picture_number = 19, .is_idr = 0,
        .source_y = 0x03009a00, .source_uv = 0x030eaa00,
        .reference_y = 0x02c15500, .reference_uv = 0x02d14500,
        .reference_map_luma = 0x02d93d00,
        .reference_map_chroma = 0x02d95500,
        .reference_luma_offset = 0x000d2000,
        .reference_chroma_offset = 0x00069000,
        .reconstruction_y = 0x02c15500,
        .reconstruction_uv = 0x02d14500,
        .reconstruction_map_luma = 0x02d96100,
        .reconstruction_map_chroma = 0x02d97900,
        .reconstruction_luma_offset = 0x000c3000,
        .reconstruction_chroma_offset = 0x00061800,
        .stream_buffer = 0x02e49600,
        .stream_part_offset = 0x0006ea80,
        .ep2 = 0x0315b200, .ep1 = 0x02dd0b00,
        .mv_previous = 0x02d98600, .mv_current = 0x02db4900,
        .no_hwrc = 1,
    };
    /* cmd[152] is 0xff in the capture because roitest had called
     * SetChnRoiAttr (QP table bits 0/3); the builder writes 0xf6. */
    static const ExpectedWord expected[] = {
        {0, 0x80700400}, {1, 0x0059009f}, {2, 0x00010006},
        {3, 0x40000d50}, {5, 0x00000e0f}, {8, 0x00000026},
        {9, 0x00000024}, {11, 0x00000024}, {12, 0x00000022},
        {13, 0xffffffff},
        {24, 0x111e0000}, {25, 0x00083f1f}, {27, 0x0002c44f},
        {29, 0x00000c80}, {32, 0x8002c04f}, {33, 0x12000000},
        {34, 0x0004f000}, {40, 0x03009a00}, {42, 0x030eaa00},
        {52, 0x00000500}, {53, 0x00000500},
        {66, 0x02c15500}, {68, 0x02d14500},
        {72, 0x02d93d00}, {74, 0x02d95500},
        {108, 0x000d2000}, {109, 0x00069000},
        {110, 0x000ff000}, {111, 0x0007f800},
        {112, 0x02c15500}, {114, 0x02d14500},
        {118, 0x02d96100}, {120, 0x02d97900},
        {124, 0x000c3000}, {125, 0x00061800},
        {126, 0x000ff000}, {127, 0x0007f800},
        {128, 0x02001400}, {129, 0x02001400}, {130, 0x00000200},
        {136, 0x02e49600}, {139, 0x0006ea80}, {140, 0x00000220},
        {141, 0x0006e860}, {152, 0x000000f6}, {153, 0x0000203b},
        {154, 0x0315b200}, {156, 0x02dd0b00},
        {158, 0x02d98600}, {160, 0x02db4900},
        {512, 0x000a0c80}, {513, 0x111e0d06},
        {515, 0x0004f000}, {516, 0x00000e0f},
    };

    assert_command(&params, expected, sizeof(expected) / sizeof(expected[0]));
}

static void test_builder_validation(void)
{
    uint32_t slot[OPENIMP_T41_CL_SLOT_SIZE / sizeof(uint32_t)];
    OpenIMPT41CommandParams params;

    memset(&params, 0, sizeof(params));
    assert(openimp_t41_build_command(slot, sizeof(slot), &params) == -1);
    assert(openimp_t41_build_command(NULL, sizeof(slot), &params) == -1);
    assert(openimp_t41_build_command(slot, sizeof(slot) - 1u, &params) == -1);
    assert(openimp_t41_build_command((uint8_t *)slot + 1u,
                                    sizeof(slot) - 1u, &params) == -1);

    assert(openimp_t41_reconstruction_pitch(1920) == 0x1e00u);
    assert(openimp_t41_reconstruction_luma_size(1920, 1080) == 0x214800u);
    assert(openimp_t41_reconstruction_chroma_size(1920, 1080) == 0x10a400u);
    assert(openimp_t41_reconstruction_pitch(640) == 0x0a00u);
    assert(openimp_t41_reconstruction_luma_size(640, 360) == 0x43800u);
    assert(openimp_t41_reconstruction_chroma_size(640, 360) == 0x21c00u);
    assert(openimp_t41_reconstruction_map_luma_size(1920, 1080) == 0x2200u);
    assert(openimp_t41_reconstruction_map_chroma_size(1920, 1080) == 0x1200u);
    assert(openimp_t41_reconstruction_map_slot_size(1920, 1080) == 0x3400u);
    assert(openimp_t41_motion_vector_slot_size(1920, 1080) == 0x3fd00u);
    assert(openimp_t41_reconstruction_manager_size(1920, 1080) == 0x3a4f00u);
    assert(openimp_t41_reconstruction_map_luma_size(640, 360) == 0x0c00u);
    assert(openimp_t41_reconstruction_map_chroma_size(640, 360) == 0x0600u);
    assert(openimp_t41_reconstruction_map_slot_size(640, 360) == 0x1200u);
    assert(openimp_t41_motion_vector_slot_size(640, 360) == 0x7400u);
    assert(openimp_t41_reconstruction_manager_size(640, 360) == 0x76100u);
    assert(openimp_t41_hwrc_grid(1920, 1080) == 0xf40001ceu);
    assert(openimp_t41_hwrc_grid(640, 360) == 0xf4000107u);

    /* Wyze Cam v4 full-resolution path (2.5K QHD). */
    assert(openimp_t41_reconstruction_pitch(2560) == 0x2800u);
    assert(openimp_t41_reconstruction_luma_size(2560, 1440) == 0x3b6000u);
    assert(openimp_t41_reconstruction_chroma_size(2560, 1440) == 0x1db000u);
    assert(openimp_t41_reconstruction_map_luma_size(2560, 1440) == 0x2e00u);
    assert(openimp_t41_reconstruction_map_chroma_size(2560, 1440) == 0x1800u);
    assert(openimp_t41_reconstruction_map_slot_size(2560, 1440) == 0x4600u);
    assert(openimp_t41_motion_vector_slot_size(2560, 1440) == 0x70900u);
    assert(openimp_t41_reconstruction_manager_size(2560, 1440) == 0x67af00u);
    assert(openimp_t41_hwrc_grid(2560, 1440) == 0xf40003c9u);

}

/* HEVC (docs/T41_HEVC.md): the AVC image with codec 1 on the 32x32 CTB
 * grid, POC steps of one, the HEVC PCM size and ME width, no scaling list
 * and no inline entropy block. */
static void test_hevc_command(void)
{
    uint32_t slot[OPENIMP_T41_CL_SLOT_SIZE / sizeof(uint32_t)];
    uint32_t avc[OPENIMP_T41_CL_SLOT_SIZE / sizeof(uint32_t)];
    const uint32_t *entropy =
        slot + OPENIMP_T41_CL_ENTROPY_OFFSET / sizeof(uint32_t);
    OpenIMPT41CommandParams params = {
        .width = 1920, .height = 1080, .bitrate = 3000000,
        .fps_num = 25, .fps_den = 1,
        .gop_length = 25, .max_picture_bits = IMP_DEFAULT_MAX(3000000),
        .min_qp = 15, .picture_qp = 30, .max_qp = 51,
        .rate_control_qp = 30,
        .picture_number = 3, .is_idr = 0,
        .source_y = 0x06b0ad00, .source_uv = 0x06d08d00,
        .reference_y = 0x0634b200, .reference_uv = 0x0655fa00,
        .reference_map_luma = 0x06669e00,
        .reference_map_chroma = 0x0666c000,
        .reconstruction_y = 0x0634b200,
        .reconstruction_uv = 0x0655fa00,
        .reconstruction_map_luma = 0x0666d200,
        .reconstruction_map_chroma = 0x06670400,
        .stream_buffer = 0x066fe700,
        .stream_part_offset = 0x000e7a80,
        .ep2 = 0x066f6680, .ep1 = 0x066f0000,
        .mv_previous = 0x06670700, .mv_current = 0x066b0400,
        .ep3 = 0x06335d00,
        .codec_hevc = 1,
    };
    size_t i;

    assert(openimp_t41_build_command(slot, sizeof(slot), &params) == 0);
    assert(slot[0] == 0x81700c01u);
    assert(slot[3] == 0x40000d50u);
    /* 60 x 34 CTBs */
    assert(slot[5] == 60u * 34u - 1u);
    assert(slot[8] == 3u && slot[9] == 2u && slot[11] == 2u &&
           slot[12] == 1u && slot[13] == 0xffffffffu);
    assert(slot[27] == ((33u << 12) | 59u | 0x400u));
    assert(slot[29] == 0x5000u);
    assert(slot[32] == (0x80000000u | (33u << 12) | 59u));
    assert(slot[34] == (59u << 12));
    assert(openimp_t41_reconstruction_luma_size_ctb(1920, 1080, 5u) ==
           0x1e00u * ((1088u + 64u) >> 2));
    assert(slot[110] == 0x21c000u && slot[111] == 0x10e000u);
    assert(slot[152] == 0xb6u);
    assert(slot[153] == 0x203bu);
    assert(slot[176] == 0xf400010bu);
    assert(slot[181] == 1u);
    for (i = 0; i < 15u; ++i)
        assert(entropy[i] == 0u);

    /* Same picture as AVC: only the codec dependent words differ. */
    params.codec_hevc = 0;
    assert(openimp_t41_build_command(avc, sizeof(avc), &params) == 0);
    for (i = 0; i < sizeof(slot) / sizeof(slot[0]); ++i) {
        static const uint16_t differ[] = {
            0, 5, 8, 9, 11, 12, 27, 29, 32, 34, 110, 111, 126, 127,
            152, 176, 177, 178, 180,
            OPENIMP_T41_CL_ENTROPY_OFFSET / 4u + 0u,
            OPENIMP_T41_CL_ENTROPY_OFFSET / 4u + 1u,
            OPENIMP_T41_CL_ENTROPY_OFFSET / 4u + 3u,
            OPENIMP_T41_CL_ENTROPY_OFFSET / 4u + 4u,
        };
        size_t k;
        int may_differ = 0;

        for (k = 0; k < sizeof(differ) / sizeof(differ[0]); ++k)
            may_differ |= differ[k] == i;
        if (!may_differ && slot[i] != avc[i]) {
            fprintf(stderr, "HEVC word %zu: %08x, AVC %08x\n",
                    i, slot[i], avc[i]);
            assert(0);
        }
    }

    /* IDR: AVC sentinels, POC 0. */
    params.codec_hevc = 1;
    params.is_idr = 1;
    params.picture_number = 0;
    assert(openimp_t41_build_command(slot, sizeof(slot), &params) == 0);
    assert(slot[8] == 0u && slot[9] == 0u && slot[12] == 0xffffffffu);
    assert(slot[153] == 0x007fe7ffu);
    assert(slot[24] == (0x21000000u | (30u << 16)));

    /* 640x360 P: 20 x 12 CTBs, horizontal search range = width. */
    params.width = 640;
    params.height = 360;
    params.is_idr = 0;
    params.picture_number = 1;
    assert(openimp_t41_build_command(slot, sizeof(slot), &params) == 0);
    assert(slot[5] == 20u * 12u - 1u);
    assert(slot[8] == 1u && slot[9] == 0u && slot[12] == 0xffffffffu);
    assert(slot[153] == 0x2013u);
    assert(slot[176] == openimp_t41_hwrc_grid_ctb(640, 360, 5u));
    assert(slot[180] >> 30 == 3u);

    /* Vendor 1.2.6 HEVC (#604): cmd[28] 0x48000 on I and P, P search
     * window word 33 = 0x13000000; off without hevc_vendor and for AVC. */
    assert(slot[28] == 0u && slot[33] == 0x12000000u);
    params.hevc_vendor = 1;
    assert(openimp_t41_build_command(slot, sizeof(slot), &params) == 0);
    assert(slot[28] == 0x00048000u && slot[33] == 0x13000000u);
    params.is_idr = 1;
    params.picture_number = 0;
    assert(openimp_t41_build_command(slot, sizeof(slot), &params) == 0);
    assert(slot[28] == 0x00048000u && slot[33] == 0u);
    params.codec_hevc = 0;
    assert(openimp_t41_build_command(slot, sizeof(slot), &params) == 0);
    assert(slot[28] == 0u && slot[33] == 0u);
    params.codec_hevc = 1;
    params.is_idr = 0;
    params.picture_number = 1;
    params.hevc_vendor = 0;

    /* No hardware RC: the HWRC words stay clear. */
    params.hevc_no_hwrc = 1;
    params.hevc_no_tmvp = 1;
    params.hevc_cabac_init_idc0 = 1;
    assert(openimp_t41_build_command(slot, sizeof(slot), &params) == 0);
    for (i = 176u; i <= 181u; ++i)
        assert(slot[i] == 0u);
    assert(slot[182] == params.ep3);
    assert(slot[3] == 0x00000c50u);

    /* The switches do not touch AVC. */
    params.codec_hevc = 0;
    assert(openimp_t41_build_command(slot, sizeof(slot), &params) == 0);
    assert(slot[181] == 1u && slot[3] == 0x40000d50u);

    /* AVC sizes are the CTB-16 case of the codec-aware helpers. */
    assert(openimp_t41_reconstruction_luma_size_ctb(1920, 1080, 4u) ==
           openimp_t41_reconstruction_luma_size(1920, 1080));
    assert(openimp_t41_reconstruction_manager_size_ctb(2560, 1440, 4u) ==
           openimp_t41_reconstruction_manager_size(2560, 1440));
    assert(openimp_t41_reconstruction_manager_size_ctb(1920, 1080, 5u) >
           openimp_t41_reconstruction_manager_size(1920, 1080));
    assert(openimp_t41_hwrc_grid_ctb(1920, 1080, 4u) ==
           openimp_t41_hwrc_grid(1920, 1080));
}

static void test_encoding_status_oracle(void)
{
    uint32_t slot[OPENIMP_T41_CL_SLOT_SIZE / sizeof(uint32_t)];
    uint8_t slice[OPENIMP_T41_SLICE_STATUS_SIZE];
    uint8_t *status = (uint8_t *)slot + OPENIMP_T41_CL_STATUS_OFFSET;
    uint32_t value;
    uint16_t half;
    size_t i;

    memset(slot, 0, sizeof(slot));
    memset(slice, 0xa5, sizeof(slice));
    ((uint32_t *)slot)[0x8d] = 0x1000u;
    ((uint32_t *)status)[0x00] = 0x0200u;
    for (i = 2u; i <= 8u; ++i)
        ((uint32_t *)status)[i] = 0x11000000u + (uint32_t)i;
    for (i = 10u; i <= 23u; ++i)
        ((uint32_t *)status)[i] = 0x22000000u + (uint32_t)i;
    ((uint32_t *)status)[9] = 0x56781234u;
    ((uint32_t *)status)[12] = 0x9abc5634u;

    assert(openimp_t41_command_extract_encoding_status(
               slot, sizeof(slot), slice, sizeof(slice)) == 0);
    assert(slice[2] == 0u);
    assert(slice[3] == 0xa5u);
    memcpy(&value, slice + 0x04, sizeof(value));
    assert(value == 0xa5a5a5a5u);
    memcpy(&value, slice + 0x14, sizeof(value));
    assert(value == 0x11000002u);
    memcpy(&value, slice + 0x30, sizeof(value));
    assert(value == 0x00001234u);
    memcpy(&value, slice + 0x10, sizeof(value));
    assert(value == 0x00005678u);
    memcpy(&value, slice + 0x34, sizeof(value));
    assert(value == 0x2200000au);
    memcpy(&value, slice + 0x38, sizeof(value));
    assert(value == 0x0200000bu);
    memcpy(&half, slice + 0x3e, sizeof(half));
    assert(half == 0x0034u);
    memcpy(&half, slice + 0x40, sizeof(half));
    assert(half == 0x0056u);
    memcpy(&half, slice + 0x42, sizeof(half));
    assert(half == 0x9abcu);
    memcpy(&value, slice + 0x6c, sizeof(value));
    assert(value == 0x22000017u);

    ((uint32_t *)status)[0x00] = 0x2000u;
    assert(openimp_t41_command_extract_encoding_status(
               slot, sizeof(slot), slice, sizeof(slice)) == 0);
    assert(slice[2] == 1u);
    ((uint32_t *)slot)[3] = 1u << 11;
    assert(openimp_t41_command_extract_encoding_status(
               slot, sizeof(slot), slice, sizeof(slice)) == 0);
    assert(slice[2] == 0u);

    ((uint32_t *)slot)[3] = 0u;
    ((uint32_t *)slot)[0x8d] = 0u;
    ((uint32_t *)status)[0x00] = 0x20u;
    assert(openimp_t41_command_extract_encoding_status(
               slot, sizeof(slot), slice, sizeof(slice)) == 0);
    assert(slice[2] == 0u);

    assert(openimp_t41_command_extract_encoding_status(
               NULL, sizeof(slot), slice, sizeof(slice)) == -1);
    assert(openimp_t41_command_extract_encoding_status(
               slot, sizeof(slot) - 1u, slice, sizeof(slice)) == -1);
    assert(openimp_t41_command_extract_encoding_status(
               slot, sizeof(slot), slice, sizeof(slice) - 1u) == -1);
}

static void test_rate_control_statistics_oracle(void)
{
    uint32_t slice[OPENIMP_T41_SLICE_STATUS_SIZE / sizeof(uint32_t)];
    uint32_t stats[OPENIMP_T41_RC_STATS_SIZE / sizeof(uint32_t)];
    uint16_t *slice_half = (uint16_t *)slice;
    uint16_t *stats_half = (uint16_t *)stats;

    memset(slice, 0xa5, sizeof(slice));
    memset(stats, 0, sizeof(stats));
    slice[0x04u / 4u] = 0x10000001u;
    slice[0x08u / 4u] = 0x10000002u;
    slice[0x0cu / 4u] = 0x10000003u;
    slice[0x1cu / 4u] = 0x10000004u;
    slice[0x20u / 4u] = 0x10000005u;
    slice[0x24u / 4u] = 0x10000006u;
    slice[0x28u / 4u] = 0x10000007u;
    slice[0x2cu / 4u] = 0x10000008u;
    slice[0x38u / 4u] = 0x10000009u;
    slice_half[0x3eu / 2u] = 0x1234u;
    slice_half[0x40u / 2u] = 0x5678u;

    assert(openimp_t41_slice_status_extract_rate_control(
               slice, sizeof(slice), stats, sizeof(stats)) == 0);
    assert(stats[0] == 0x10000001u);
    assert(stats[1] == 0x10000002u);
    assert(stats[2] == 0x10000003u);
    assert(stats[3] == 0x10000004u);
    assert(stats[4] == 0x10000005u);
    assert(stats[5] == 0x10000006u);
    assert(stats[6] == 0x10000007u);
    assert(stats[7] == 0x10000008u);
    assert(stats[8] == 0x10000009u);
    assert(stats_half[0x24u / 2u] == 0x1234u);
    assert(stats_half[0x26u / 2u] == 0x5678u);

    assert(openimp_t41_slice_status_extract_rate_control(
               NULL, sizeof(slice), stats, sizeof(stats)) == -1);
    assert(openimp_t41_slice_status_extract_rate_control(
               slice, sizeof(slice) - 1u, stats, sizeof(stats)) == -1);
    assert(openimp_t41_slice_status_extract_rate_control(
               slice, sizeof(slice), stats, sizeof(stats) - 1u) == -1);
}

static void test_entropy_status_oracle(void)
{
    uint32_t slot[OPENIMP_T41_CL_SLOT_SIZE / sizeof(uint32_t)];
    uint32_t slice[OPENIMP_T41_SLICE_STATUS_SIZE / sizeof(uint32_t)];
    uint8_t *slice_bytes = (uint8_t *)slice;
    uint16_t *slice_half = (uint16_t *)slice;

    memset(slot, 0, sizeof(slot));
    memset(slice, 0xa5, sizeof(slice));
    slot[OPENIMP_T41_CL_ENTROPY_STATUS_OFFSET / 4u] = 0x80000101u;
    slot[(OPENIMP_T41_CL_ENTROPY_STATUS_OFFSET + 4u) / 4u] = 0x11223344u;
    assert(openimp_t41_command_extract_entropy_status(
               slot, sizeof(slot), slice, sizeof(slice), 0x140u) == 0);
    assert(slice_bytes[0] == 1u);
    assert(slice_bytes[1] == 0u);
    assert(slice_bytes[2] == 0xa5u);
    assert(slice[0x08u / 4u] == 0x00000101u);
    assert(slice[0x0cu / 4u] == 0x11223344u);
    assert(openimp_t41_command_extract_entropy_status(
               slot, sizeof(slot), slice, sizeof(slice), 0x120u) == 0);
    assert(slice_bytes[1] == 1u);

    slot[3] = 1u << 11;
    ((uint8_t *)slot)[0x12u] = 8u;
    slot[OPENIMP_T41_CL_STATUS_OFFSET / 4u] = 0x80000100u;
    slot[(OPENIMP_T41_CL_STATUS_OFFSET + 4u) / 4u] = 0x55667788u;
    slice_half[0x42u / 2u] = 2u;
    assert(openimp_t41_command_extract_entropy_status(
               slot, sizeof(slot), slice, sizeof(slice), 0x140u) == 0);
    assert(slice_bytes[0] == 1u);
    assert(slice_bytes[1] == 0u);
    assert(slice[0x08u / 4u] == 0x00000100u);
    assert(slice[0x0cu / 4u] == 0x55667788u);
    assert(openimp_t41_command_extract_entropy_status(
               slot, sizeof(slot), slice, sizeof(slice), 0x120u) == 0);
    assert(slice_bytes[1] == 1u);

    assert(openimp_t41_command_extract_entropy_status(
               NULL, sizeof(slot), slice, sizeof(slice), 0x140u) == -1);
    assert(openimp_t41_command_extract_entropy_status(
               slot, sizeof(slot) - 1u, slice, sizeof(slice), 0x140u) == -1);
    assert(openimp_t41_command_extract_entropy_status(
               slot, sizeof(slot), slice, sizeof(slice) - 1u, 0x140u) == -1);
}

static void test_combined_rate_control_status_oracle(void)
{
    uint32_t slot[OPENIMP_T41_CL_SLOT_SIZE / sizeof(uint32_t)];
    uint32_t slice[OPENIMP_T41_SLICE_STATUS_SIZE / sizeof(uint32_t)];
    uint32_t stats[OPENIMP_T41_RC_STATS_SIZE / sizeof(uint32_t)];
    uint8_t *status = (uint8_t *)slot + OPENIMP_T41_CL_STATUS_OFFSET;
    uint32_t *entropy = slot + OPENIMP_T41_CL_ENTROPY_STATUS_OFFSET / 4u;
    uint16_t *stats_half = (uint16_t *)stats;

    memset(slot, 0, sizeof(slot));
    memset(slice, 0xa5, sizeof(slice));
    memset(stats, 0xa5, sizeof(stats));
    slot[0x234u / 4u] = 0x1000u;
    entropy[0] = 0x80000321u;
    entropy[1] = 0x10203040u;
    ((uint32_t *)status)[0x10u / 4u] = 0x11111111u;
    ((uint32_t *)status)[0x14u / 4u] = 0x22222222u;
    ((uint32_t *)status)[0x18u / 4u] = 0x33333333u;
    ((uint32_t *)status)[0x1cu / 4u] = 0x44444444u;
    ((uint32_t *)status)[0x20u / 4u] = 0x55555555u;
    ((uint32_t *)status)[0x2cu / 4u] = 0x06789abcu;
    ((uint32_t *)status)[0x30u / 4u] = 0x00002b26u;

    assert(openimp_t41_command_extract_rate_control_status(
               slot, sizeof(slot), 0x1000u,
               slice, sizeof(slice), stats, sizeof(stats)) == 0);
    assert(((uint8_t *)slice)[0] == 1u);
    assert(((uint8_t *)slice)[1] == 0u);
    assert(((uint8_t *)slice)[2] == 0u);
    assert(stats[0] == 0u);
    assert(stats[1] == 0x321u);
    assert(stats[2] == 0x10203040u);
    assert(stats[3] == 0x11111111u);
    assert(stats[4] == 0x22222222u);
    assert(stats[5] == 0x33333333u);
    assert(stats[6] == 0x44444444u);
    assert(stats[7] == 0x55555555u);
    assert(stats[8] == 0x06789abcu);
    assert(stats_half[0x24u / 2u] == 0x0026u);
    assert(stats_half[0x26u / 2u] == 0x002bu);

    assert(openimp_t41_command_extract_rate_control_status(
               NULL, sizeof(slot), 0x1000u,
               slice, sizeof(slice), stats, sizeof(stats)) == -1);
    assert(openimp_t41_command_extract_rate_control_status(
               slot, sizeof(slot) - 1u, 0x1000u,
               slice, sizeof(slice), stats, sizeof(stats)) == -1);
    assert(openimp_t41_command_extract_rate_control_status(
               slot, sizeof(slot), 0x1000u,
               slice, sizeof(slice) - 1u, stats, sizeof(stats)) == -1);
    assert(openimp_t41_command_extract_rate_control_status(
               slot, sizeof(slot), 0x1000u,
               slice, sizeof(slice), stats, sizeof(stats) - 1u) == -1);
}

static void test_hwrc_level_lifecycle(void)
{
    uint32_t ring[OPENIMP_T41_EP3_RING_SIZE / sizeof(uint32_t)];
    OpenIMPT41HWRCLevelState state;
    size_t p_level = (OPENIMP_T41_EP3_SLOT_STRIDE +
                      OPENIMP_T41_EP3_LEVEL_OFFSET) / sizeof(uint32_t);
    size_t idr_level = (2u * OPENIMP_T41_EP3_SLOT_STRIDE +
                        OPENIMP_T41_EP3_LEVEL_OFFSET) / sizeof(uint32_t);

    memset(ring, 0xa5, sizeof(ring));
    openimp_t41_hwrc_level_init(&state);
    assert(state.level == 0u);
    assert(openimp_t41_hwrc_level_set_buffer(
               &state, ring, sizeof(ring), 1u) == 0);
    assert(ring[p_level] == 0u);

    ring[idr_level] = 0x08ab0c89u;
    assert(openimp_t41_hwrc_level_update(
               &state, ring, sizeof(ring), 2u) == 0);
    assert(state.level == 0x08ab0c89u);
    assert(openimp_t41_hwrc_level_set_buffer(
               &state, ring, sizeof(ring), 1u) == 0);
    assert(ring[p_level] == 0x08ab0c89u);
    assert(ring[(OPENIMP_T41_EP3_SLOT_STRIDE +
                 OPENIMP_T41_EP3_HISTORY_OFFSET) / sizeof(uint32_t)] ==
           0xa5a5a5a5u);

    assert(openimp_t41_hwrc_level_update(
               NULL, ring, sizeof(ring), 1u) == -1);
    assert(openimp_t41_hwrc_level_update(
               &state, NULL, sizeof(ring), 1u) == -1);
    assert(openimp_t41_hwrc_level_update(
               &state, ring, sizeof(ring),
               OPENIMP_T41_EP3_SLOT_COUNT) == -1);
    assert(openimp_t41_hwrc_level_set_buffer(
               &state, ring, OPENIMP_T41_EP3_LEVEL_OFFSET, 0u) == -1);
}

static void test_hwrc_ring_initialization(void)
{
    uint32_t ring[OPENIMP_T41_EP3_RING_SIZE / sizeof(uint32_t)];
    size_t slot0 = 0u;
    size_t slot1 = OPENIMP_T41_EP3_SLOT_STRIDE / sizeof(uint32_t);
    size_t slot2 = 2u * slot1;
    size_t level = OPENIMP_T41_EP3_LEVEL_OFFSET / sizeof(uint32_t);

    memset(ring, 0xa5, sizeof(ring));
    assert(openimp_t41_hwrc_ring_init(
               ring, sizeof(ring), 3000000u) ==
           OPENIMP_T41_EP3_PER_CORE_SIZE *
               OPENIMP_T41_EP3_SLOT_COUNT);
    assert(ring[slot0] == 0x0023d763u);
    assert(ring[slot1] == 0x002e9803u);
    assert(ring[slot2] == 0x00413b38u);
    assert(ring[slot2 + 1u] == 0x0c090706u);
    assert(ring[slot2 + 11u * 8u] == 1u);
    assert(ring[slot2 + 11u * 8u + 1u] == 0xf8fafbfcu);
    assert(ring[slot2 + 0x200u / 4u] == 0x5bu);
    assert(ring[slot2 + 0x398u / 4u] == 0xb504f3u);
    assert(ring[slot0 + level] == 0u);
    assert(ring[slot1 + level] == 0u);
    assert(ring[slot2 + level] == 0u);
    assert(ring[OPENIMP_T41_EP3_RING_SIZE / sizeof(uint32_t) - 1u] == 0u);

    assert(openimp_t41_hwrc_ring_init(
               NULL, sizeof(ring), 3000000u) == 0u);
    assert(openimp_t41_hwrc_ring_init(
               ring, sizeof(ring) - 1u, 3000000u) == 0u);
}

/* #2366 / E1b-49 / E1b-55: vendor T41 1.2.6 GetTargetSize (RateCtrl_2.c.o
 * 0x94), PreprocessHwRateCtrl rows (0x23c) and UpdateHwRateCtrlParam word
 * 177 (RateCtrl_19.c.o 0x7c), hand values from the vendor formula. */
/* #2381: word 178 = uMaxBitRate * groups / (frameRate * LCUs), frameRate
 * the reduced numerator without clkRatio (vendor RateCtrl_19.c.o
 * UpdateHwRateCtrlParam 0x108-0x15c, EncSliceParam.c.o 0xc70-0xc84).  Old
 * code used the target bit rate and fps_den / fps_num. */
static void test_hwrc_word178_vendor(void)
{
    uint32_t cmd[OPENIMP_T41_CL_SLOT_SIZE / 4u];
    OpenIMPT41CommandParams params = {
        .width = 1920, .height = 1080, .bitrate = 1000000,
        .fps_num = 25, .fps_den = 1, .gop_length = 50,
        .min_qp = 20, .picture_qp = 30, .max_qp = 51, .rate_control_qp = 30,
        .picture_number = 1, .is_idr = 1,
        .source_y = 0x06b0ad00, .source_uv = 0x06d08d00,
        .reconstruction_y = 0x0634b200, .reconstruction_uv = 0x0655fa00,
        .reconstruction_map_luma = 0x06669e00,
        .reconstruction_map_chroma = 0x0666c000,
        .reference_y = 0x0634b200, .reference_uv = 0x0655fa00,
        .reference_map_luma = 0x06669e00, .reference_map_chroma = 0x0666c000,
        .stream_buffer = 0x066fe700, .stream_part_offset = 0x000e7a80,
        .ep2 = 0x066f6680, .ep1 = 0x066f0000, .mv_previous = 0x06670700,
        .mv_current = 0x06670800, .ep3 = 0x06335d00,
    };

    /* CBR 25 / 1 (8 groups, 8160 LCUs): 8000000 / 204000 */
    assert(openimp_t41_build_command(cmd, sizeof(cmd), &params) == 0);
    assert(cmd[178] == (0x3f000000u | 39u));
    /* VBR max 2 Mbit/s over a 1 Mbit/s target: the max (old: 39) */
    params.max_bitrate = 2000000;
    assert(openimp_t41_build_command(cmd, sizeof(cmd), &params) == 0);
    assert(cmd[178] == (0x3f000000u | 78u));
    /* 15 / 2 fps: frameRate 15, no clkRatio (old: 130) */
    params.max_bitrate = 0;
    params.fps_num = 15;
    params.fps_den = 2;
    assert(openimp_t41_build_command(cmd, sizeof(cmd), &params) == 0);
    assert(cmd[178] == (0x3f000000u | 65u));
    /* 30 / 2 reduces to 15 / 1: the same frameRate */
    params.fps_num = 30;
    params.fps_den = 2;
    assert(openimp_t41_build_command(cmd, sizeof(cmd), &params) == 0);
    assert(cmd[178] == (0x3f000000u | 65u));
}

static void test_hwrc_vendor_budget(void)
{
    OpenIMPT41HwrcBudget budget = {
        .bitrate = 1000000, .fps_num = 25, .fps_den = 1, .gop_length = 50,
    };
    uint32_t max[3] = { 0, 0, 2000000 };
    uint32_t ring[OPENIMP_T41_EP3_RING_SIZE / 4u];
    uint32_t cmd[OPENIMP_T41_CL_SLOT_SIZE / 4u];
    size_t slot1 = OPENIMP_T41_EP3_SLOT_STRIDE / 4u;
    size_t slot2 = 2u * slot1;
    uint32_t i;
    OpenIMPT41CommandParams params = {
        .width = 1920, .height = 1080, .bitrate = 1000000,
        .fps_num = 25, .fps_den = 1, .gop_length = 50,
        .min_qp = 20, .picture_qp = 30, .max_qp = 51, .rate_control_qp = 30,
        .picture_number = 1, .is_idr = 1,
        .source_y = 0x06b0ad00, .source_uv = 0x06d08d00,
        .reconstruction_y = 0x0634b200, .reconstruction_uv = 0x0655fa00,
        .reconstruction_map_luma = 0x06669e00,
        .reconstruction_map_chroma = 0x0666c000,
        .reference_y = 0x0634b200, .reference_uv = 0x0655fa00,
        .reference_map_luma = 0x06669e00, .reference_map_chroma = 0x0666c000,
        .stream_buffer = 0x066fe700, .stream_part_offset = 0x000e7a80,
        .ep2 = 0x066f6680, .ep1 = 0x066f0000, .mv_previous = 0x06670700,
        .mv_current = 0x06670800, .ep3 = 0x06335d00,
    };

    /* (a) no pMaxPictureSize: base = 1000000 / 25 = 40000; I = (base +
     * 15 % * 24 * base) * 95 % = 174800; P / B = base * 85 % = 34000 */
    assert(openimp_t41_hwrc_target_size(&budget, 2) == 174800u);
    assert(openimp_t41_hwrc_target_size(&budget, 1) == 34000u);
    assert(openimp_t41_hwrc_target_size(&budget, 0) == 34000u);
    budget.gop_length = 10;         /* min(GOP, frame rate) - 1 = 9 */
    assert(openimp_t41_hwrc_target_size(&budget, 2) == 89300u);
    budget.gop_length = 1;          /* all types base * 95 % */
    assert(openimp_t41_hwrc_target_size(&budget, 2) == 38000u);
    assert(openimp_t41_hwrc_target_size(&budget, 1) == 38000u);
    budget.gop_length = 50;
    budget.fps_num = 50;            /* 50 / 2 reduces to 25 / 1 */
    budget.fps_den = 2;
    assert(openimp_t41_hwrc_target_size(&budget, 2) == 174800u);
    budget.fps_num = 25;
    budget.fps_den = 1;
    budget.cpb_ticks = 9000;        /* cap 1000000 * 9000 / 90000 */
    assert(openimp_t41_hwrc_target_size(&budget, 2) == 95000u);
    budget.cpb_ticks = 0;

    /* word 177 at 1080p (8 groups, 8160 LCUs): I 174800 * 8 / 8160,
     * P 34000 * 8 / 8160 (old code: one second of bit rate, 931 / 665) */
    assert(openimp_t41_build_command(cmd, sizeof(cmd), &params) == 0);
    assert(cmd[177] == 171u);
    params.is_idr = 0;
    params.picture_number = 2;
    assert(openimp_t41_build_command(cmd, sizeof(cmd), &params) == 0);
    assert(cmd[177] == 33u);

    /* rows: GetTargetSize * 150 % ...; Q20 words 2 / 4 only without max */
    assert(openimp_t41_hwrc_ring_init_budget(ring, sizeof(ring), &budget) ==
           OPENIMP_T41_EP3_PER_CORE_SIZE * OPENIMP_T41_EP3_SLOT_COUNT);
    assert(ring[slot2] == 262200u && ring[slot1] == 51000u);
    assert(ring[0] == 51000u);
    assert(ring[slot2 + 2u] == 0x300000u && ring[slot2 + 4u] == 0x1e0000u);
    assert(ring[slot1 + 8u + 4u] == 0x1cccccu);
    assert(ring[slot1 + 6u * 8u + 2u] == 0x1cccccu);
    assert(ring[slot1 + 6u * 8u + 4u] == 0u);
    assert(ring[slot1 + 7u * 8u + 2u] == 0u);

    /* (b) only pMaxPictureSize[I] (CreateChn, #604 1080p CBR 1000, I 2000
     * kbit): P = I / 1.4, B = P / 1.3; rows and word 177 from the same
     * value (old rows: 5/7 of the bit rate, factor 2 apart) */
    openimp_t41_hwrc_derive_max_picture_bits(max);
    assert(max[2] == 2000000u && max[1] == 1428571u && max[0] == 1098900u);
    memcpy(budget.max_picture_bits, max, sizeof(max));
    memcpy(params.max_picture_bits, max, sizeof(max));
    assert(openimp_t41_hwrc_target_size(&budget, 1) == 1357142u);
    assert(openimp_t41_build_command(cmd, sizeof(cmd), &params) == 0);
    assert(cmd[177] == 1330u);
    assert(openimp_t41_hwrc_ring_retarget_budget(ring, sizeof(ring),
                                                 &budget) == 0);
    assert(ring[slot1] == 2035713u);              /* 1357142 * 150 % */
    assert(ring[slot2] == 2850000u && ring[0] == 1565932u);
    assert(ring[slot2 + 2u] == 0u && ring[slot1 + 8u + 4u] == 0u);
    /* GOP length 1: the P picture takes the I budget (0xe8-0xf8) */
    params.gop_length = 1;
    assert(openimp_t41_build_command(cmd, sizeof(cmd), &params) == 0);
    assert(cmd[177] == 1862u);                    /* 1900000 * 8 / 8160 */

    /* vendor derive rule: neighbours fill unset entries */
    {
        uint32_t p_only[3] = { 0, 700000, 0 };
        uint32_t none[3] = { 0, 0, 0 };

        openimp_t41_hwrc_derive_max_picture_bits(p_only);
        assert(p_only[0] == 700000u && p_only[2] == 700000u);
        openimp_t41_hwrc_derive_max_picture_bits(none);
        assert(!none[0] && !none[1] && !none[2]);
    }
    /* integer form = vendor double I / 1.4, P / 1.3 (exhaustive over 2^32
     * once on the host, sampled here) */
    for (i = 0; i < 2000000u; i += 7u) {
        uint32_t v = i * 2147u + (i & 13u);

        assert((uint32_t)((double)v / 1.4) ==
               (uint32_t)((uint64_t)v * 5u / 7u));
        assert((uint32_t)((double)v / 1.3) ==
               (uint32_t)((uint64_t)v * 10u / 13u));
    }
}

/* Run-time SetChnBitRate / SetChnQpBounds: the next picture's command words
 * carry the new target and range, and the EP3 row thresholds are rebuilt
 * for the new rate (OEM AL_ApplyNewGOPAndRCParams), history kept. */
static void test_runtime_rate_change(void)
{
    uint32_t a[OPENIMP_T41_CL_SLOT_SIZE / 4u];
    uint32_t b[OPENIMP_T41_CL_SLOT_SIZE / 4u];
    OpenIMPT41CommandParams params = {
        .width = 640, .height = 360, .bitrate = 512000,
        .fps_num = 25, .fps_den = 1,
        .gop_length = 25,
        .min_qp = 20, .picture_qp = 30, .max_qp = 51, .rate_control_qp = 30,
        .picture_number = 1, .is_idr = 0,
        .source_y = 0x06b0ad00, .source_uv = 0x06d08d00,
        .reconstruction_y = 0x0634b200, .reconstruction_uv = 0x0655fa00,
        .reconstruction_map_luma = 0x06669e00,
        .reconstruction_map_chroma = 0x0666c000,
        .reference_y = 0x0634b200, .reference_uv = 0x0655fa00,
        .reference_map_luma = 0x06669e00, .reference_map_chroma = 0x0666c000,
        .stream_buffer = 0x066fe700, .stream_part_offset = 0x000e7a80,
        .ep2 = 0x066f6680, .ep1 = 0x066f0000, .mv_previous = 0x06670700,
        .mv_current = 0x06670800, .ep3 = 0x06335d00,
    };
    uint32_t ring[OPENIMP_T41_EP3_RING_SIZE / 4u];
    uint32_t fresh[OPENIMP_T41_EP3_RING_SIZE / 4u];
    size_t slot;
    size_t hist = OPENIMP_T41_EP3_HISTORY_OFFSET / 4u;
    size_t level = OPENIMP_T41_EP3_LEVEL_OFFSET / 4u;

    assert(openimp_t41_build_command(a, sizeof(a), &params) == 0);
    params.bitrate = 143000;        /* SetChnBitRate */
    params.min_qp = 40;             /* SetChnQpBounds */
    params.picture_qp = 40;
    params.rate_control_qp = 40;
    assert(openimp_t41_build_command(b, sizeof(b), &params) == 0);
    assert(a[177] != b[177] && a[178] != b[178]);
    assert(b[177] < a[177] && b[178] < a[178]);
    assert((a[179] >> 24) == 20u && (b[179] >> 24) == 40u);
    assert(((b[179] >> 16) & 0xffu) == 40u && ((b[179] >> 8) & 0xffu) == 51u);
    assert((b[179] & 0xffu) == 40u && (b[24] >> 16 & 0xffu) == 40u);

    /* #604: the window bytes come from the channel attributes when set
     * (vendor 1.2.6: 0x12/0x2d with SetChnQpBounds 20/45); 1080p CBR 1000
     * with I max 2000 kbit: P max = 5/7 of it -> word 177 1330, word 180
     * bits 15:0 = 10 (vendor capture). */
    params.hwrc_min_qp = 18;
    params.hwrc_max_qp = 45;
    params.max_qp = 45;
    assert(openimp_t41_build_command(b, sizeof(b), &params) == 0);
    assert((b[179] >> 24) == 18u && ((b[179] >> 8) & 0xffu) == 45u);
    params.hwrc_min_qp = 0;
    params.hwrc_max_qp = 0;
    params.max_qp = 51;
    {
        OpenIMPT41CommandParams p = params;

        p.width = 1920;
        p.height = 1080;
        p.bitrate = 1000000;
        p.max_picture_bits[2] = 2000000u;
        openimp_t41_hwrc_derive_max_picture_bits(p.max_picture_bits);
        p.gop_length = 25u;
        assert(openimp_t41_build_command(b, sizeof(b), &p) == 0);
        assert(b[177] == 1330u && (b[180] & 0xffffu) == 10u);
    }

    assert(openimp_t41_hwrc_ring_init(ring, sizeof(ring), 512000u) != 0u);
    for (slot = 0; slot < OPENIMP_T41_EP3_SLOT_COUNT; ++slot) {
        size_t base = slot * OPENIMP_T41_EP3_SLOT_STRIDE / 4u;

        ring[base + hist] = 0xabcd0000u + (uint32_t)slot;   /* hardware */
        ring[base + level] = 7u;
    }
    assert(openimp_t41_hwrc_ring_retarget(ring, sizeof(ring), 143000u) == 0);
    assert(openimp_t41_hwrc_ring_init(fresh, sizeof(fresh), 143000u) != 0u);
    for (slot = 0; slot < OPENIMP_T41_EP3_SLOT_COUNT; ++slot) {
        size_t base = slot * OPENIMP_T41_EP3_SLOT_STRIDE / 4u;

        assert(memcmp(ring + base, fresh + base, 0x400u) == 0);
        assert(ring[base] != 0u);
        assert(ring[base + hist] == 0xabcd0000u + (uint32_t)slot);
        assert(ring[base + level] == 0u);
    }
    assert(openimp_t41_hwrc_ring_retarget(NULL, sizeof(ring), 1u) == -1);
    assert(openimp_t41_hwrc_ring_retarget(ring, 16u, 1u) == -1);
}

static void test_sparse_command_publish(void)
{
    uint8_t source[OPENIMP_T41_CL_SLOT_SIZE];
    uint8_t destination[OPENIMP_T41_CL_SLOT_SIZE];
    uint8_t expected[OPENIMP_T41_CL_SLOT_SIZE];
    size_t i;

    for (i = 0u; i < sizeof(source); ++i)
        source[i] = (uint8_t)(i * 37u + 11u);
    memset(destination, 0xa5, sizeof(destination));
    memset(expected, 0xa5, sizeof(expected));

    for (i = 0u; i < openimp_t41_command_range_count; ++i) {
        size_t offset =
            (size_t)openimp_t41_command_ranges[i].word_offset * sizeof(uint32_t);
        size_t bytes =
            (size_t)openimp_t41_command_ranges[i].word_count * sizeof(uint32_t);

        memcpy(expected + offset, source + offset, bytes);
    }
    memset(expected + OPENIMP_T41_CL_STATUS_OFFSET, 0,
           OPENIMP_T41_CL_STATUS_SIZE);
    memcpy(expected + OPENIMP_T41_CL_ENTROPY_OFFSET,
           source + OPENIMP_T41_CL_ENTROPY_OFFSET,
           OPENIMP_T41_CL_ENTROPY_SIZE);
    memset(expected + OPENIMP_T41_CL_ENTROPY_STATUS_OFFSET, 0,
           OPENIMP_T41_CL_ENTROPY_SIZE);

    assert(openimp_t41_command_publish(
               destination, sizeof(destination), source, sizeof(source)) == 0);
    assert(memcmp(destination, expected, sizeof(destination)) == 0);
    assert(openimp_t41_command_publish(
               NULL, sizeof(destination), source, sizeof(source)) == -1);
    assert(openimp_t41_command_publish(
               destination, sizeof(destination), NULL, sizeof(source)) == -1);
    assert(openimp_t41_command_publish(
               destination, sizeof(destination) - 1u,
               source, sizeof(source)) == -1);
}

int main(void)
{
    uint8_t slot[OPENIMP_T41_CL_SLOT_SIZE];
    uint32_t status_phys = 0;
    size_t i;
    size_t previous_end = 0;

    assert(openimp_t41_command_slot_is_valid(sizeof(slot)));
    assert(!openimp_t41_command_slot_is_valid(sizeof(slot) - 1u));
    assert(openimp_t41_command_status_ptr(slot, sizeof(slot)) ==
           slot + OPENIMP_T41_CL_STATUS_OFFSET);
    assert(openimp_t41_command_status_const_ptr(slot, sizeof(slot)) ==
           slot + OPENIMP_T41_CL_STATUS_OFFSET);
    assert(openimp_t41_command_status_ptr(NULL, sizeof(slot)) == NULL);

    assert(openimp_t41_command_status_phys(0x06337200u, &status_phys) == 0);
    assert(status_phys == 0x063377c0u);
    assert(openimp_t41_command_status_phys(UINT32_MAX, &status_phys) == -1);
    assert(openimp_t41_command_status_phys(0u, NULL) == -1);

    assert(openimp_t41_command_range_count == 17u);
    for (i = 0; i < openimp_t41_command_range_count; ++i) {
        size_t start = (size_t)openimp_t41_command_ranges[i].word_offset * 4u;
        size_t end = start +
            (size_t)openimp_t41_command_ranges[i].word_count * 4u;

        assert(openimp_t41_command_ranges[i].word_count != 0u);
        assert(start >= previous_end);
        assert(end <= OPENIMP_T41_CL_STATUS_OFFSET);
        previous_end = end;
    }
    assert(previous_end == 0x03b8u);
    assert(OPENIMP_T41_CL_STATUS_OFFSET + OPENIMP_T41_CL_STATUS_SIZE <=
           OPENIMP_T41_CL_ENTROPY_OFFSET);
    assert(OPENIMP_T41_CL_ENTROPY_OFFSET + OPENIMP_T41_CL_ENTROPY_SIZE <=
           OPENIMP_T41_CL_SLOT_SIZE);

    test_main_idr_oracle();
    test_sub_first_p_oracle();
    test_fixqp_p_oracle();
    test_builder_validation();
    test_hevc_command();
    test_avc_profile_bits();
    test_encoding_status_oracle();
    test_rate_control_statistics_oracle();
    test_entropy_status_oracle();
    test_combined_rate_control_status_oracle();
    test_sparse_command_publish();
    test_hwrc_ring_initialization();
    test_hwrc_vendor_budget();
    test_hwrc_word178_vendor();
    test_runtime_rate_change();
    test_hwrc_level_lifecycle();

    puts("T41 command layout and builder: OK");
    return 0;
}
