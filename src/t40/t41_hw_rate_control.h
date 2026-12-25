#ifndef OPENIMP_T41_HW_RATE_CONTROL_H
#define OPENIMP_T41_HW_RATE_CONTROL_H

#include <stddef.h>
#include <stdint.h>

#define OPENIMP_T41_EP3_PER_CORE_SIZE      0x1420u
#define OPENIMP_T41_EP3_SLOT_STRIDE         0x1500u
#define OPENIMP_T41_EP3_SLOT_COUNT          3u
#define OPENIMP_T41_EP3_RING_SIZE           \
    (OPENIMP_T41_EP3_SLOT_STRIDE * OPENIMP_T41_EP3_SLOT_COUNT)
#define OPENIMP_T41_EP3_HISTORY_OFFSET      0x1360u
#define OPENIMP_T41_EP3_HISTORY_WORD_COUNT  36u
#define OPENIMP_T41_EP3_LEVEL_OFFSET        0x1400u

typedef struct OpenIMPT41HWRCLevelState {
    uint32_t level;
} OpenIMPT41HWRCLevelState;

#define OPENIMP_T41_HWRC_DEFAULT_CPB        270000u   /* 90 kHz ticks */

/* The vendor AL_TRCParam fields GetTargetSize reads.  max_picture_bits is
 * pMaxPictureSize per picture class in bits (0 B, 1 P, 2 I; 0 = budget
 * from the bit rate); cpb_ticks 0 = the vendor default 270000. */
typedef struct OpenIMPT41HwrcBudget {
    uint32_t bitrate;
    uint32_t fps_num;
    uint32_t fps_den;
    uint32_t gop_length;
    uint32_t cpb_ticks;
    uint32_t max_picture_bits[3];
} OpenIMPT41HwrcBudget;

/* Vendor channel create: unset P / B entries from the I entry (P = I / 1.4,
 * B = P / 1.3, then neighbours). */
void openimp_t41_hwrc_derive_max_picture_bits(uint32_t max_picture_bits[3]);

/* Vendor GetTargetSize: picture budget in bits of picture class type
 * (0 B, 1 P, 2 I), already scaled by 95 % / 85 %. */
uint32_t openimp_t41_hwrc_target_size(const OpenIMPT41HwrcBudget *budget,
                                      unsigned int type);

/* Initialize the three picture-class tables (OEM PreprocessHwRateCtrl).
 * Returns the initialized per-core byte count, 0 for a bad ring. */
size_t openimp_t41_hwrc_ring_init_budget(void *ring, size_t ring_size,
                                         const OpenIMPT41HwrcBudget *budget);

/* Rewrite the tables at run time (OEM AL_ApplyNewGOPAndRCParams); the
 * history is kept, the level cleared.  Returns 0, or -1 for a bad ring. */
int openimp_t41_hwrc_ring_retarget_budget(void *ring, size_t ring_size,
                                          const OpenIMPT41HwrcBudget *budget);

/* As the _budget forms with uMaxPictureSize = bitrate (IMP default
 * attributes) and P / B derived from it. */
size_t openimp_t41_hwrc_ring_init(void *ring, size_t ring_size,
                                  uint32_t bitrate);
int openimp_t41_hwrc_ring_retarget(void *ring, size_t ring_size,
                                   uint32_t bitrate);

/* These helpers reproduce the OEM manager's scalar transition. The caller
 * must provide a cache-coherent or explicitly synchronized EP3 mapping. */
void openimp_t41_hwrc_level_init(OpenIMPT41HWRCLevelState *state);
int openimp_t41_hwrc_level_update(OpenIMPT41HWRCLevelState *state,
                                  const void *ring, size_t ring_size,
                                  unsigned int completed_slot);
int openimp_t41_hwrc_level_set_buffer(
    const OpenIMPT41HWRCLevelState *state,
    void *ring, size_t ring_size, unsigned int next_slot);

#endif
