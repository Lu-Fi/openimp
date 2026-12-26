/*
 * T21 sinter (2D NR) strength mapping and the 0x800002c block layout.
 *
 * The stock libimp T21 1.0.33 IMP_ISP_Tuning_SetSinterStrength (0x66008)
 * calls isp_table_tuning_ratio(109, min(value, 200)): the value is a percent
 * of the tuning table, 100 = table.  The OEM kernel ignores that control.  The
 * open-tx-isp driver implements SinterDnsAttr (CID 0x800002c) instead: MANUAL
 * scales every SDNS noise-profile field by strength/128 (clamped to 255),
 * AUTO = 128 = stock.
 *
 * SetSinterStrength(v) on T21 is vendor-equal since #1030 (it was 128-neutral):
 *     p = min(v, 200)               (vendor cap)
 *     p == 100 -> AUTO block         (exactly the stock picture)
 *     otherwise -> MANUAL block, strength = min(p * 128 / 100, 255)
 * GetSinterStrength returns ceil(block[43] * 100 / 128) when MANUAL (the percent that was set), else 100.
 *
 * Block (112 bytes, zeroed): [70] = 1 valid; MANUAL also [10] = [98] = 1 and
 * [43] = strength.
 */
#ifndef ISP_T21_SINTER_H
#define ISP_T21_SINTER_H

#include <stdint.h>
#include <string.h>

#define T21_SINTER_BLOCK_SIZE 112
#define T21_SINTER_NEUTRAL    100 /* vendor percent */
#define T21_SINTER_DRV_NEUTRAL 128 /* driver scale */
#define T21_SINTER_B_MANUAL   10
#define T21_SINTER_B_STRENGTH 43
#define T21_SINTER_B_VALID    70
#define T21_SINTER_B_MANUAL2  98

static inline void t21_sinter_fill_block(uint8_t *blk, int manual,
                                         uint8_t strength)
{
    memset(blk, 0, T21_SINTER_BLOCK_SIZE);
    blk[T21_SINTER_B_VALID] = 1;
    if (manual) {
        blk[T21_SINTER_B_MANUAL] = 1;
        blk[T21_SINTER_B_MANUAL2] = 1;
        blk[T21_SINTER_B_STRENGTH] = strength;
    }
}

/* API value (vendor percent) -> block (100 % = AUTO). */
static inline void t21_sinter_strength_block(uint32_t v, uint8_t *blk)
{
    uint32_t p = v > 200 ? 200 : v;
    uint32_t d = p * T21_SINTER_DRV_NEUTRAL / 100;

    if (p == T21_SINTER_NEUTRAL)
        t21_sinter_fill_block(blk, 0, 0);
    else
        t21_sinter_fill_block(blk, 1, d > 255 ? 255 : (uint8_t)d);
}

/* Block read back from the driver -> API value (percent). */
static inline uint32_t t21_sinter_block_strength(const uint8_t *blk)
{
    return blk[T21_SINTER_B_MANUAL]
               ? ((uint32_t)blk[T21_SINTER_B_STRENGTH] * 100u + 127u) / 128u
               : T21_SINTER_NEUTRAL;
}

#endif
