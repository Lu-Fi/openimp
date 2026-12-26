/*
 * T31: from the final picture to the coordinates of the ISP mask unit (#2488).
 *
 * The unit works on the scaler output: before the channel's crop and before
 * the mirror / flip of the MSCA (measured on .21 with sc4336p, driver
 * ISP_CH_CROP_POS).  The driver writes the position as given, with the ISP
 * mirror on as  frame - length - position  in 16 bits (vendor ko
 * tisp_mscaler_mask_change 0x65858..0x65860, md5 b5ba5fa8), where frame is
 * the scaler size (scaler without crop) or the crop words of the format as
 * SET_FMT left them: 0 for a channel without scaler and crop.  Vendor lib 1.1.6
 * passes the position through, so there a mask moves with crop + scaler, and
 * is gone with the mirror on a channel of the sensor's own size.
 *
 * Here a mask counts from the corner of the picture the channel delivers,
 * mirrored or not: isp_mask_t31_axis() is the only place that converts.
 */
#ifndef OPENIMP_ISP_MASK_T31_H
#define OPENIMP_ISP_MASK_T31_H

#include <stdint.h>

/* [0] horizontal, [1] vertical */
struct fs_isp_window {
    uint8_t known;          /* the driver has taken a format */
    uint16_t len[2];        /* picture the MSCA writes */
    uint16_t org[2];        /* its corner in the scaler output */
    uint16_t frame[2];      /* what the driver mirrors a mask in */
};

/* the format as SET_FMT returned it (the driver may have dropped a crop) */
static inline void fs_isp_window_set(struct fs_isp_window *w, const int pic[2], int scaler_on, const int scaler[2],
                                     int crop_on, const int org[2], const int crop[2])
{
    int i;

    for (i = 0; i < 2; i++) {
        w->len[i] = (uint16_t)(crop_on ? crop[i] : scaler_on ? scaler[i] : pic[i]);
        w->org[i] = (uint16_t)(crop_on ? org[i] : 0);
        w->frame[i] = (uint16_t)(scaler_on && !crop_on ? scaler[i] : crop[i]);
    }
    w->known = 1;
}

/* SetAutoZoom: the driver keeps the size and stores the finished attribute */
static inline void fs_isp_window_zoom(struct fs_isp_window *w, int crop_on, int left, int top)
{
    w->org[0] = (uint16_t)(crop_on ? left : 0);
    w->org[1] = (uint16_t)(crop_on ? top : 0);
    w->frame[0] = w->len[0];
    w->frame[1] = w->len[1];
}

/* pos: position in the final picture, inside it -> what the driver gets */
static inline uint16_t isp_mask_t31_axis(const struct fs_isp_window *w, int i, int mirrored, uint16_t pos)
{
    if (!mirrored)
        return (uint16_t)(w->org[i] + pos);
    /* unit = org + (w->len - pos - length); the driver makes it from frame - length - x */
    return (uint16_t)(w->frame[i] - w->len[i] - w->org[i] + pos);
}

#endif
