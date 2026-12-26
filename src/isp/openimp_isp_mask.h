/*
 * ISP privacy masks (IMP_ISP_Tuning_SetMask / SetMaskBlock): the part of a
 * block outside its channel's picture is cut off before it goes to the driver
 * (#2453).  Header-only, state per file, used by the SetMask functions of T31,
 * T23, T32 / T33, T40 and T41.
 *
 * Neither the vendor library nor the driver looks at the window: with the
 * mirror on the driver computes width - w - left in 16 bits, a block one pixel
 * too wide starts at column 65535.  Here:
 *  - a block inside the picture goes out byte for byte as given;
 *  - over an edge: its visible part (a position of 0x8000 or more is a
 *    negative number stored in 16 bits);
 *  - nothing visible: the block is sent disabled, with a warning;
 *  - no size known yet (channel not created): as given, and cut when the
 *    channel is enabled (isp_mask_channel_on()).
 */
#ifndef OPENIMP_ISP_MASK_H
#define OPENIMP_ISP_MASK_H

#include <pthread.h>
#include <stdint.h>
#include <string.h>

#include "../imp_log_int.h"

/* FrameSource: size of the ISP output of a channel, 0 = known */
extern int OpenIMP_FS_IspOutputSize(int chn, uint32_t *w, uint32_t *h) __attribute__((weak));
/* called by IMP_FrameSource_EnableChn, before the channel starts */
void OpenIMP_ISP_MaskChannelOn(int chn);
/* called by IMP_ISP_Open: the driver starts without masks */
void OpenIMP_ISP_MaskReset(void);

static pthread_mutex_t isp_mask_lock = PTHREAD_MUTEX_INITIALIZER;

static inline int isp_mask_clip_axis(uint16_t *pos, uint16_t *len, uint32_t size)
{
    int32_t a = (int16_t)*pos, b;

    if (*pos < size)                /* a picture wider than 32767 does not exist */
        a = *pos;
    b = a + *len;
    if (a >= 0 && b <= (int32_t)size)
        return *len != 0;
    a = a < 0 ? 0 : a;
    b = b > (int32_t)size ? (int32_t)size : b;
    if (b <= a)
        return 0;
    *pos = (uint16_t)a;
    *len = (uint16_t)(b - a);
    return 1;
}

/* *en, win: top, left, width, height (u16 each) of block `block` of FrameSource
 * channel `chn` */
static inline void isp_mask_clip_block(int chn, int block, uint8_t *en, uint8_t *win)
{
    uint32_t w = 0, h = 0;
    uint16_t v[4], o[4];

    if (!*en || !OpenIMP_FS_IspOutputSize || OpenIMP_FS_IspOutputSize(chn, &w, &h) != 0 || !w || !h ||
        w > 0x7fff || h > 0x7fff)
        return;
    memcpy(v, win, sizeof(v));
    memcpy(o, v, sizeof(o));
    if (!isp_mask_clip_axis(&v[1], &v[2], w) || !isp_mask_clip_axis(&v[0], &v[3], h)) {
        *en = 0;
        IMP_LOG(LOG_WARNING, "IMP-ISP", "ISP mask channel %d block %d: %ux%u at %d,%d is outside the picture of "
                "%ux%u, nothing masked", chn, block, o[2], o[3], (int16_t)o[1], (int16_t)o[0], w, h);
        return;
    }
    memcpy(win, v, sizeof(v));
}

#if defined(ISP_MASK_BLOCKS)
/* The SetMaskBlock SoCs (T23, T32 / T33, T41): 20 / 24 bytes with channel +0, block
 * +1, enable +2, top / left / width / height +4..+11, type +12, colour +16.
 * ISP_MASK_BLOCKS = inputs; FrameSource channel = 3 * input + channel on T23,
 * on the others only input 0 is cut. */
#if defined(PLATFORM_T23)
#define ISP_MASK_BLK 20
#else
#define ISP_MASK_BLK 24
#endif
struct isp_mask_slot {
    uint8_t set, raw[ISP_MASK_BLK], sent[ISP_MASK_BLK];
};
static struct isp_mask_slot isp_mask_slots[ISP_MASK_BLOCKS][3][4];
static uint8_t isp_mask_out[ISP_MASK_BLK] __attribute__((aligned(4)));     /* what goes to the driver */

static int isp_mask_fs_channel(int num, int chx)
{
#if defined(PLATFORM_T23)
    return num * 3 + chx;
#else
    return num == 0 ? chx : -1;
#endif
}

/* the driver's SetMaskBlock call: 0 = accepted */
static int isp_mask_ioctl(int num, void *blk);

static void isp_mask_cut(int num, uint8_t *blk)
{
    int chn = isp_mask_fs_channel(num, blk[0]);

    if (chn >= 0 && blk[0] < 3)
        isp_mask_clip_block(chn, blk[1], blk + 2, blk + 4);
}

static void isp_mask_keep(int num, const uint8_t *raw, const uint8_t *sent)
{
    struct isp_mask_slot *s;

    if (num < 0 || num >= ISP_MASK_BLOCKS || raw[0] > 2 || raw[1] > 3)
        return;
    s = &isp_mask_slots[num][raw[0]][raw[1]];
    s->set = 1;
    memcpy(s->raw, raw, ISP_MASK_BLK);
    memcpy(s->sent, sent, ISP_MASK_BLK);
}

/* SetMaskBlock: blk is the caller's struct; it goes to the driver itself when
 * nothing is cut */
static int isp_mask_block_set(int num, void *blk)
{
    uint8_t *out = isp_mask_out;
    int ret;

    pthread_mutex_lock(&isp_mask_lock);
    memcpy(out, blk, ISP_MASK_BLK);
    isp_mask_cut(num, out);
    ret = isp_mask_ioctl(num, memcmp(out, blk, ISP_MASK_BLK) ? out : blk);
    if (ret == 0)
        isp_mask_keep(num, blk, out);
    pthread_mutex_unlock(&isp_mask_lock);
    return ret;
}

void OpenIMP_ISP_MaskChannelOn(int chn)
{
    int num, b;

    pthread_mutex_lock(&isp_mask_lock);
    for (num = 0; num < ISP_MASK_BLOCKS; num++)
        for (b = 0; b < 12; b++) {
            struct isp_mask_slot *s = &isp_mask_slots[num][b / 4][b % 4];
            uint8_t *out = isp_mask_out;

            if (!s->set || isp_mask_fs_channel(num, b / 4) != chn)
                continue;
            memcpy(out, s->raw, ISP_MASK_BLK);
            isp_mask_cut(num, out);
            if (memcmp(out, s->sent, ISP_MASK_BLK) == 0)
                continue;
            if (isp_mask_ioctl(num, out) == 0)
                memcpy(s->sent, out, ISP_MASK_BLK);
            else
                IMP_LOG(LOG_ERR, "IMP-ISP", "ISP mask channel %d block %d refused by the driver", chn, b % 4);
        }
    pthread_mutex_unlock(&isp_mask_lock);
}

void OpenIMP_ISP_MaskReset(void)
{
    pthread_mutex_lock(&isp_mask_lock);
    memset(isp_mask_slots, 0, sizeof(isp_mask_slots));
    pthread_mutex_unlock(&isp_mask_lock);
}
#endif

#endif
