/*
 * T40: frames without the ISP privacy masks go back to the driver before a
 * reader sees them (openimp #2465).
 *
 * open-tx-isp reprograms the whole MSCA for a mirror / flip, an AutoZoom and
 * the start or stop of any channel, and writes the mask enable word 0x16014 =
 * 0 straight into the running frame; the word comes back with the shadow
 * registers of the next frame.  The rest of the frame in flight has no mask,
 * on every running channel.  Measured on the T40XP (60 calls): one
 * frame per call; the first start after the sensor start: up to two.  When the
 * shadow registers come first the masks stay off, so OpenIMP_ISP_MaskRefresh()
 * sends them again after the call.
 *
 * Time = CLOCK_MONOTONIC_RAW us, the clock of the frame-done stamp of the
 * driver.  A frame done before the call began is clean and goes through.
 */
#ifndef OPENIMP_T40_MASK_HOLD_H
#define OPENIMP_T40_MASK_HOLD_H

#include <stdint.h>

/* a frame done this soon after the call may have been stamped late */
#define T40_MASK_HOLD_MARGIN_US 3000
#define T40_MASK_HOLD_CALL      1       /* the frame in flight */
#define T40_MASK_HOLD_FIRST     3       /* first start of a channel after the sensor start */

struct t40_mask_hold {
    int busy;                   /* calls under way */
    int left;                   /* frames done after until_us still to drop */
    int64_t from_us, until_us;
};

static inline void t40_mask_hold_begin(struct t40_mask_hold *h, int64_t now_us)
{
    if (!h->busy && !h->left)
        h->from_us = now_us;
    h->busy++;
}

static inline void t40_mask_hold_end(struct t40_mask_hold *h, int64_t now_us, int frames)
{
    if (h->busy)
        h->busy--;
    h->until_us = now_us + T40_MASK_HOLD_MARGIN_US;
    if (h->left < frames)
        h->left = frames;
}

/* one call per dequeued frame; masked: the channel has a mask.  1 = drop */
static inline int t40_mask_hold_drop(struct t40_mask_hold *h, int64_t done_us, int masked)
{
    if (!h->busy && !h->left)
        return 0;
    if (!masked) {
        h->left = 0;
        return 0;
    }
    if (done_us < h->from_us)
        return 0;
    if (!h->busy && done_us >= h->until_us)
        h->left--;
    return 1;
}

/* openimp_p1.c.  Around a call that reprograms the MSCA; starting: the
 * channel it starts, or -1 */
void OpenIMP_P1_MaskHoldBegin(void);
void OpenIMP_P1_MaskHoldEnd(int starting);
/* channels (bit 0..2) with an enabled mask in the driver */
void OpenIMP_P1_MaskHoldChannels(unsigned int channels);

#endif
