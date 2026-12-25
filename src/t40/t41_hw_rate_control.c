#include "t41_hw_rate_control.h"

#include <string.h>

static const uint32_t openimp_t41_hwrc_qp_words[12][3] = {
    { 0x0c090706u, 0x08060504u, 0x130e0a08u },
    { 0x08060504u, 0x06050403u, 0x0e0a0806u },
    { 0x06050403u, 0x05040302u, 0x0a070504u },
    { 0x04030202u, 0x04030201u, 0x07050403u },
    { 0x03020101u, 0x03020101u, 0x05040302u },
    { 0x02010101u, 0x02010101u, 0x03020101u },
    { 0x00000000u, 0x01010101u, 0x00000000u },
    { 0xffffffffu, 0x00000000u, 0x00000000u },
    { 0xfdfeffffu, 0x00000000u, 0x00000000u },
    { 0xfcfdfefeu, 0x00000000u, 0x00000000u },
    { 0xfafbfcfdu, 0x00000000u, 0x00000000u },
    { 0xf8fafbfcu, 0x00000000u, 0x00000000u },
};

static const uint32_t openimp_t41_hwrc_lambda_words[103] = {
    0x5b, 0x66, 0x72, 0x80, 0x90, 0xa1, 0xb5, 0xcb, 0xe4, 0x100, 0x11f,
    0x143, 0x16a, 0x196, 0x1c8, 0x200, 0x23f, 0x285, 0x2d4, 0x32d, 0x390,
    0x400, 0x47d, 0x50a, 0x5a8, 0x659, 0x721, 0x800, 0x8fb, 0xa14, 0xb50,
    0xcb3, 0xe41, 0x1000, 0x11f6, 0x1429, 0x16a1, 0x1966, 0x1c82, 0x2000,
    0x23eb, 0x2851, 0x2d41, 0x32cc, 0x3904, 0x4000, 0x47d6, 0x50a3,
    0x5a82, 0x6598, 0x7209, 0x8000, 0x8fad, 0xa145, 0xb505, 0xcb30,
    0xe412, 0x10000, 0x11f5a, 0x1428a, 0x16a0a, 0x19660, 0x1c824,
    0x20000, 0x23eb3, 0x28514, 0x2d414, 0x32cc0, 0x39048, 0x40000,
    0x47d67, 0x50a29, 0x5a828, 0x65980, 0x72090, 0x80000, 0x8facd,
    0xa1451, 0xb504f, 0xcb2ff, 0xe411f, 0x100000, 0x11f59b, 0x1428a3,
    0x16a09e, 0x1965ff, 0x1c823e, 0x200000, 0x23eb36, 0x285146,
    0x2d413d, 0x32cbfd, 0x39047c, 0x400000, 0x47d66b, 0x50a28c,
    0x5a827a, 0x6597fb, 0x7208f8, 0x800000, 0x8facd6, 0xa14518,
    0xb504f3,
};

/* Vendor libimp T41 1.2.6 AL_Codec_Encode_Create (lib_codec.c.o
 * 0x1688-0x1748, 0x1af4-0x1b30): with pMaxPictureSize[P] unset, P = I / 1.4
 * and B = P / 1.3 (doubles $LC40 / $LC42, truncated); then every unset
 * entry takes its neighbour.  The integer forms below give the same
 * result for every 32-bit input (I / 1.4 never lands within 2^-50 of an
 * integer it does not equal; P / 1.3 at multiples of 13 rounds to the
 * exact quotient). */
void openimp_t41_hwrc_derive_max_picture_bits(uint32_t max_picture_bits[3])
{
    if (!max_picture_bits)
        return;
    if (!max_picture_bits[1]) {
        max_picture_bits[1] =
            (uint32_t)((uint64_t)max_picture_bits[2] * 5u / 7u);
        max_picture_bits[0] =
            (uint32_t)((uint64_t)max_picture_bits[1] * 10u / 13u);
    }
    if (!max_picture_bits[1])
        max_picture_bits[1] = max_picture_bits[2];
    if (!max_picture_bits[0])
        max_picture_bits[0] = max_picture_bits[1];
    if (!max_picture_bits[1])
        max_picture_bits[1] = max_picture_bits[0];
    if (!max_picture_bits[2])
        max_picture_bits[2] = max_picture_bits[1];
}

/* Vendor T41 1.2.6 GetTargetSize (RateCtrl_2.c.o 0x94): pMaxPictureSize of
 * the type * 95 % when set; else base = clkRatio * bitrate / (frameRate *
 * 1000) (0xf4-0x118), P / B base * 85 % (0x14c), I base + 15 % of base per
 * picture of min(GOP, frameRate) - 1, capped at bitrate * CPB / 90000, * 95 %
 * (0x1b4-0x21c); GOP length < 2 (or AL GOP mode 8, which the IMP layer
 * never sets: channel_encoder_init_avpu 0x3148 maps SmartP to 2) gives
 * base * 95 % (0x12c-0x138).  frameRate / clkRatio are the reduced
 * fraction (c_reduce_fraction, clkRatio = den * 1000). */
uint32_t openimp_t41_hwrc_target_size(const OpenIMPT41HwrcBudget *budget,
                                      unsigned int type)
{
    uint32_t num, den, a, b, frame_rate, clk_ratio, gop, n;
    uint64_t base, size, cap;

    if (!budget || type > 2u)
        return 0u;
    if (budget->max_picture_bits[type])
        return (uint32_t)((uint64_t)budget->max_picture_bits[type] *
                          95u / 100u);
    num = budget->fps_num ? budget->fps_num : 25u;
    den = budget->fps_den ? budget->fps_den : 1u;
    a = num;
    b = den;
    while (b) {
        uint32_t r = a % b;

        a = b;
        b = r;
    }
    frame_rate = (uint16_t)(num / a);
    clk_ratio = (uint16_t)((den / a) * 1000u);
    if (!frame_rate)
        return 0u;
    base = (uint64_t)clk_ratio * budget->bitrate /
           ((uint64_t)frame_rate * 1000u);
    base &= 0xffffffffu;
    gop = budget->gop_length;
    if (gop < 2u)
        return (uint32_t)(base * 95u / 100u);
    if (type != 2u)
        return (uint32_t)(base * 85u / 100u);
    n = (gop < frame_rate ? gop : frame_rate) - 1u;
    size = base + ((uint64_t)(uint32_t)(n * 15u) * base / 100u);
    size &= 0xffffffffu;
    cap = (uint64_t)budget->bitrate *
          (budget->cpb_ticks ? budget->cpb_ticks
                             : OPENIMP_T41_HWRC_DEFAULT_CPB) / 90000u;
    cap &= 0xffffffffu;
    if (size >= cap)
        size = cap;
    return (uint32_t)(size * 95u / 100u);
}

/* One picture-class table (OEM PreprocessHwRateCtrl, RateCtrl_2.c.o 0x23c):
 * the 11 row records, the trailer record and the lambda table.  Every
 * row threshold is a percentage of GetTargetSize; words 2 and 4 of rows
 * 0-6 carry Q20 factors only when pMaxPictureSize of the type is unset
 * (0x2d4-0x35c, zero path 0x88c).  Everything the OEM rewrites is in
 * [0, 0x39c); the history at HISTORY_OFFSET is hardware state. */
static const uint32_t openimp_t41_hwrc_row_q20[7][2] = {
    { 0x300000u, 0x1e0000u }, { 0x2cccccu, 0x1cccccu },
    { 0x299999u, 0x1b9999u }, { 0x266666u, 0x1a6666u },
    { 0x233333u, 0x193333u }, { 0x200000u, 0x180000u },
    { 0x1cccccu, 0x000000u },
};

static void openimp_t41_hwrc_slot_fill_target(uint32_t *words,
                                              uint32_t target,
                                              int has_max)
{
    static const uint8_t row_percent[11] = {
        150u, 130u, 120u, 110u, 105u, 100u, 95u, 90u, 80u, 70u, 50u,
    };
    unsigned int row;

    memset(words, 0, 0x400u);
    for (row = 0u; row < 11u; ++row) {
        uint32_t *record = words + row * 8u;

        record[0] = (uint32_t)((uint64_t)target * row_percent[row] / 100u);
        record[1] = openimp_t41_hwrc_qp_words[row][0];
        record[3] = openimp_t41_hwrc_qp_words[row][1];
        record[5] = openimp_t41_hwrc_qp_words[row][2];
        if (!has_max && row < 7u) {
            record[2] = openimp_t41_hwrc_row_q20[row][0];
            record[4] = openimp_t41_hwrc_row_q20[row][1];
        }
    }
    words[11u * 8u] = 1u;
    words[11u * 8u + 1u] = openimp_t41_hwrc_qp_words[11][0];
    memcpy(words + 16u * 8u, openimp_t41_hwrc_lambda_words,
           sizeof(openimp_t41_hwrc_lambda_words));
}

/* Legacy entry points: uMaxPictureSize = bit rate (the IMP default
 * attributes), P / B derived as the vendor channel create does. */
static void openimp_t41_hwrc_budget_from_bitrate(OpenIMPT41HwrcBudget *budget,
                                                 uint32_t bitrate)
{
    memset(budget, 0, sizeof(*budget));
    budget->bitrate = bitrate;
    budget->max_picture_bits[2] = bitrate;
    openimp_t41_hwrc_derive_max_picture_bits(budget->max_picture_bits);
}

int openimp_t41_hwrc_ring_retarget_budget(void *ring, size_t ring_size,
                                          const OpenIMPT41HwrcBudget *budget)
{
    uint8_t *base = (uint8_t *)ring;
    unsigned int slot;

    if (!base || !budget || ring_size < OPENIMP_T41_EP3_RING_SIZE)
        return -1;

    for (slot = 0u; slot < OPENIMP_T41_EP3_SLOT_COUNT; ++slot) {
        uint8_t *slot_base = base + (size_t)slot * OPENIMP_T41_EP3_SLOT_STRIDE;

        openimp_t41_hwrc_slot_fill_target(
            (uint32_t *)slot_base,
            openimp_t41_hwrc_target_size(budget, slot),
            budget->max_picture_bits[slot] != 0u);
        memset(slot_base + OPENIMP_T41_EP3_LEVEL_OFFSET, 0, 0x20u);
    }
    return 0;
}

size_t openimp_t41_hwrc_ring_init_budget(void *ring, size_t ring_size,
                                         const OpenIMPT41HwrcBudget *budget)
{
    if (!ring || !budget || ring_size < OPENIMP_T41_EP3_RING_SIZE)
        return 0u;
    memset(ring, 0, OPENIMP_T41_EP3_RING_SIZE);
    if (openimp_t41_hwrc_ring_retarget_budget(ring, ring_size, budget) != 0)
        return 0u;
    return OPENIMP_T41_EP3_PER_CORE_SIZE * OPENIMP_T41_EP3_SLOT_COUNT;
}

size_t openimp_t41_hwrc_ring_init(void *ring, size_t ring_size,
                                  uint32_t bitrate)
{
    OpenIMPT41HwrcBudget budget;

    openimp_t41_hwrc_budget_from_bitrate(&budget, bitrate);
    return openimp_t41_hwrc_ring_init_budget(ring, ring_size, &budget);
}

/* Run-time rate change: the OEM AL_ApplyNewGOPAndRCParams runs
 * PreprocessHwRateCtrl again for the three picture classes, which
 * regenerates the row thresholds from the new target and clears the
 * 0x20 bytes at the level offset; the hardware history is kept. */
int openimp_t41_hwrc_ring_retarget(void *ring, size_t ring_size,
                                   uint32_t bitrate)
{
    OpenIMPT41HwrcBudget budget;

    openimp_t41_hwrc_budget_from_bitrate(&budget, bitrate);
    return openimp_t41_hwrc_ring_retarget_budget(ring, ring_size, &budget);
}

static int openimp_t41_hwrc_level_offset(const void *ring, size_t ring_size,
                                         unsigned int slot,
                                         size_t *level_offset)
{
    size_t slot_offset;
    size_t offset;

    if (!ring || !level_offset || slot >= OPENIMP_T41_EP3_SLOT_COUNT)
        return -1;

    slot_offset = (size_t)slot * OPENIMP_T41_EP3_SLOT_STRIDE;
    offset = slot_offset + OPENIMP_T41_EP3_LEVEL_OFFSET;
    if (offset > ring_size || sizeof(uint32_t) > ring_size - offset)
        return -1;

    *level_offset = offset;
    return 0;
}

void openimp_t41_hwrc_level_init(OpenIMPT41HWRCLevelState *state)
{
    if (state)
        state->level = 0u;
}

int openimp_t41_hwrc_level_update(OpenIMPT41HWRCLevelState *state,
                                  const void *ring, size_t ring_size,
                                  unsigned int completed_slot)
{
    size_t level_offset;

    if (!state || openimp_t41_hwrc_level_offset(
                      ring, ring_size, completed_slot, &level_offset) != 0)
        return -1;

    memcpy(&state->level, (const uint8_t *)ring + level_offset,
           sizeof(state->level));
    return 0;
}

int openimp_t41_hwrc_level_set_buffer(
    const OpenIMPT41HWRCLevelState *state,
    void *ring, size_t ring_size, unsigned int next_slot)
{
    size_t level_offset;

    if (!state || openimp_t41_hwrc_level_offset(
                      ring, ring_size, next_slot, &level_offset) != 0)
        return -1;

    memcpy((uint8_t *)ring + level_offset, &state->level,
           sizeof(state->level));
    return 0;
}
