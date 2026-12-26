/*
 * Size of the picture the ISP writes for a FrameSource channel, before any
 * rotation in the library: the frame of the ISP mask coordinates (#2453,
 * #2474).  The vendor takes the same one for the mirror of a mask (T31 1.1.6
 * tisp_mscaler_mask_change 0x64d64: scaler output, or the crop window).
 *
 * The picture is the scaler output, without scaler picWidth x picHeight; a
 * crop makes it smaller, never larger: a crop over the whole sensor next to a
 * scaler (what streamers set, #528) is dropped by fs_window() on T32 / T33 and
 * cut to the scaler output by the T31 driver.
 */
#ifndef OPENIMP_ISP_MASK_SIZE_H
#define OPENIMP_ISP_MASK_SIZE_H

#include <stdint.h>

/* one axis of the channel attribute */
static inline uint32_t fs_isp_axis(int pic, int scaler_on, int scaler_out, int crop_on, int crop_len)
{
    int len = scaler_on && scaler_out > 0 ? scaler_out : pic;

    if (crop_on && crop_len > 0 && crop_len < len)
        len = crop_len;
    return len > 0 ? (uint32_t)len : 0;
}

/* a: IMPFSChnAttr of the SoC */
#define FS_ISP_OUTPUT_SIZE(a, w, h) do { \
    *(w) = fs_isp_axis((a)->picWidth, (a)->scaler.enable != 0, (a)->scaler.outwidth, \
                       (a)->crop.enable != 0, (a)->crop.width); \
    *(h) = fs_isp_axis((a)->picHeight, (a)->scaler.enable != 0, (a)->scaler.outheight, \
                       (a)->crop.enable != 0, (a)->crop.height); \
} while (0)

#endif
