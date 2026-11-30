/* SPDX-License-Identifier: LGPL-2.1-or-later */
/*
 * OpenIMP test pattern, runtime control (extension beyond the vendor IMP API).
 *
 * The test pattern replaces every captured NV12 frame (before the encoder
 * and, in mode 3, before IVS) with a synthetic picture, so the whole encode
 * path can be checked against a known image without a sensor:
 * (modes 1-3 replace the frames in memory: on T23 channel 0 in IVDC direct
 * mode, direct_mode=1, the encoder reads the ISP output without a frame in
 * memory, so modes 1-3 reach only the other channels there; Set logs a [TP]
 * line.  Mode 5 enters the ISP and reaches every channel, #848.)
 *
 *   mode 0  off (real sensor picture)
 *   mode 1  static pattern: grey ramp, checkerboard, colour bars, logo in
 *           the middle on a white quiet zone
 *   mode 2  pattern + moving black square + 16 bit frame counter (top left)
 *   mode 3  motion detection test: flat grey (light noise), logo, frame
 *           counter, objects of given size/contrast/speed, either one
 *           built-in object (obj_* fields) or a script file
 *   mode 4  sensor test pattern: the sensor itself outputs its built-in
 *           pattern (register bit from a per-sensor table, written through
 *           the ISP sensor register ioctl), so the picture runs through the
 *           WHOLE ISP (BLC, WB, CCM, gamma, NR, ...) and the encoder; frames
 *           are not replaced.  ae_hold (default): AE is set to a neutral
 *           exposure first (T20-T31: gain ceilings 1x, manual integration time
 *           at half of the maximum; T40/T41: AE frozen at the current values),
 *           AWB frozen on request (awb_hold).  Leaving mode 4 clears the bit and restores
 *           AE/AWB to the state before mode 4.  -1 with
 *           errno ENOTSUP when the sensor has no table entry, EIO when the
 *           register access fails (sensor not running).
 *           (no entry for gc1084: no vendor driver writes a test pattern bit and 0x008c
 *           bits 0 and 2-7 toggled on the T23 QC3 2026-11-30 give no pattern, #848; use mode 5)
 *   mode 5  ISP-middle test picture (T21, T23, T31, T41): the pattern (same generator as mode 1) is written
 *           into the ISP's MDNS (temporal-NR) reference frame buffer every frame, and OpenIMP
 *           holds the MDNS reference weight (luma 0x799c and chroma 0x7a6c) at maximum, so the
 *           picture enters the ISP behind the demosaic/colour/gamma stages and runs through
 *           MDNS, BCSH, scaler, encoder (not through BLC..CSC; for those use mode 4).  Sensor
 *           frames are not replaced, the sensor keeps running.  Leaving the mode restores the
 *           weight registers.  -1 with errno ENOTSUP on SoCs/builds without it, ENODEV when
 *           the ISP is not running (no sensor added / tuning not enabled), EIO when the MDNS
 *           buffer layout is not the expected one.  T41: the picture is drawn once into the MDNS
 *           reference (7 MB at 2880x1620, more than a frame time allows) and the block's gate,
 *           weight and motion fields are held so that it keeps it; a driver rewrite of those
 *           fields (gain step, day/night) is set again and the picture redrawn on the next frame.
 *           T40: not available (its MDNS reference is a coded stream).
 *   mode 6  ISP-input test picture (T10, T20, T41): the ISP core's own video test generator replaces
 *           the sensor's raw frame at the input of the ISP, so the picture runs through the whole
 *           raw pipeline (BLC, LSC, demosaic, WB, CCM, gamma, NR, sharpening) and the encoder; the
 *           sensor keeps running.  The pattern is the hardware's (isp_pattern: 1 flat field,
 *           2 horizontal gradient, 3 vertical gradient, 4 vertical bars), not the mode 1 picture.
 *           Switched like the vendor driver's "Test pattern" tuning control (V4L2 control
 *           IMAGE_TUNING_CID_CUSTOM_TEST_PATTERN 0x98e906 on the tuning device); mode 0 (or any
 *           other mode) sets it back to 0 (sensor input).  T41 (no generator in the ISP): the
 *           vendor RAW ring (IMP_ISP_RAW_RwControl, RAW8, one buffer) is started by the library and
 *           every RAW frame is overwritten with the same four pictures in the sensor's Bayer order
 *           before the ISP reads it back (output rate halved, EBUSY while an application ring runs,
 *           ENOMEM without 4.7 MB of rmem, EIO with a driver without the ring).  -1 with errno ENOTSUP on other SoCs,
 *           ENODEV without a running ISP tuning session, else the driver's error (EPERM: ISP
 *           not started).
 *
 * OpenIMP_TestPattern_Set may be called at any time, also while streaming;
 * the next frame uses the new state.  Environment OPENIMP_TEST_PATTERN=0..3
 * is only the start value (0..3; modes 4, 5 and 6 need a running sensor, use Set).
 * A build that has this API exports the constant OpenIMP_Cap_TestPattern (1).
 *
 * ABI: the structs start with a size field (the caller sets sizeof of ITS
 * struct).  New fields are only appended; Set copies min(size, own size)
 * bytes over the defaults, Get fills min(size, own size) bytes.
 */
#ifndef OPENIMP_TESTPATTERN_PUBLIC_H
#define OPENIMP_TESTPATTERN_PUBLIC_H

#include <stdint.h>
#include <string.h>

#ifdef __cplusplus
extern "C" {
#endif

#define OPENIMP_TESTPATTERN_ABI 1

#define OPENIMP_TP_OFF     0
#define OPENIMP_TP_PATTERN 1
#define OPENIMP_TP_MOVING  2
#define OPENIMP_TP_MOTION  3
#define OPENIMP_TP_SENSOR  4
#define OPENIMP_TP_ISP_MID 5
#define OPENIMP_TP_ISP_IN  6

#define OPENIMP_TP_LOGO_NONE 0
#define OPENIMP_TP_LOGO_OPENIMP 1       /* default: OpenIMP banner (dot grid + lettering) */

typedef struct OpenIMPTestPatternParams {
    uint32_t size;          /* sizeof(OpenIMPTestPatternParams) of the caller */
    uint32_t step;          /* mode 2: square speed in px/frame (even, >= 2), default 8 */
    uint32_t logo;          /* OPENIMP_TP_LOGO_*, default OpenIMP banner */
    int32_t  noise;         /* mode 3: peak noise in LSB per frame, 0 = none, default 1 */
    uint32_t obj_size;      /* mode 3 built-in object: edge in px of a 640 px wide frame
                               (scaled with the width), 0 = no built-in object */
    int32_t  obj_contrast;  /* added to Y inside the object (-200..200), default 40 */
    uint32_t obj_speed;     /* px/s of a 640 px wide frame, 0 = static, default 0 */
    uint32_t obj_cell_x;    /* grid cell 0..7 (8 x 6 grid), default 1 */
    uint32_t obj_cell_y;    /* 0..5, default 1 */
    uint32_t obj_on_ms;     /* visible for this long ... (default 3000) */
    uint32_t obj_period_ms; /* ... every period (0 = always visible), default 6000 */
    char     script[128];   /* mode 3 object script file (lines "t=<s> cell=<cx>,<cy> size=<px>
                               contrast=<dY> [dur=<s>] [speed=<px/s>]", time from this Set);
                               empty = OPENIMP_TEST_PATTERN_EVENTS or /tmp/openimp_tp_events */
    /* appended in ABI 1 (callers with the shorter struct get the defaults) */
    uint32_t ae_hold;       /* mode 4: 1 (default) = fixed AE: T20-T31 neutral exposure (sensor/ISP gain
                               minimum, integration time half of max, so a dark scene does not clip
                               the ramp), T40/T41 frozen at the values of the moment mode 4 starts;
                               keeps sensor drivers from rewriting the pattern register with a gain
                               step.  Mode 0 restores the saved AE state.  0 = AE keeps running */
    uint32_t awb_hold;      /* mode 4: 0 (default) = AWB keeps running (AWB on the pattern),
                               1 = AWB gains frozen (colour measurement with fixed gains) */
    uint32_t isp_pattern;   /* mode 6 (appended 2026-11-12): hardware pattern 1 flat field,
                               2 horizontal gradient, 3 vertical gradient, 4 vertical bars;
                               0 = default (4) */
} OpenIMPTestPatternParams;

typedef struct OpenIMPTestPatternState {
    uint32_t size;          /* sizeof(OpenIMPTestPatternState) of the caller */
    uint32_t abi;           /* OPENIMP_TESTPATTERN_ABI */
    int32_t  mode;          /* 0..6 */
    uint32_t reserved;
    uint64_t frames;        /* frames replaced since the last Set (all channels) */
    uint64_t objects_shown; /* mode 3: object appearances since the last Set */
    uint32_t objects_active;/* mode 3: objects visible right now */
    uint32_t pad;
    OpenIMPTestPatternParams params;   /* active parameters */
} OpenIMPTestPatternState;

/* fill p with the defaults (size set) */
static inline void OpenIMP_TestPattern_ParamsInit(OpenIMPTestPatternParams *p)
{
    memset(p, 0, sizeof *p);
    p->size = (uint32_t)sizeof *p;
    p->step = 8;
    p->logo = OPENIMP_TP_LOGO_OPENIMP;
    p->noise = 1;
    p->obj_contrast = 40;
    p->obj_cell_x = 1;
    p->obj_cell_y = 1;
    p->obj_on_ms = 3000;
    p->obj_period_ms = 6000;
    p->ae_hold = 1;
}

/* Switch the pattern.  p == NULL keeps the current parameters.  Returns 0, or -1 with errno
 * EINVAL (mode, field range or size out of range).  Thread safe, takes no lock in the frame path. */
int OpenIMP_TestPattern_Set(int mode, const OpenIMPTestPatternParams *p);

/* Read the state back (s->size must be set).  Returns 0 or -1. */
int OpenIMP_TestPattern_Get(OpenIMPTestPatternState *s);

extern const int OpenIMP_Cap_TestPattern;   /* 1 */

/* Which modes can be used here, without switching anything: returns 1 when mode works on this
 * build, SoC and (mode 4) running sensor, 0 when not (unknown mode: 0 with errno EINVAL).
 * Modes 0-3: always 1; mode 4: the running sensor has a test pattern table entry (0 while no sensor
 * runs); mode 5: the platform has the ISP-middle hooks (T21, T23, T31, T41); mode 6: the platform has the
 * ISP-input test generator (T10, T20).  Since 2026-10-25; detect the
 * function with dlsym or a weak reference on older builds. */
int OpenIMP_TestPattern_Supported(int mode);

/* Sensor test pattern of the running sensor (mode 4): fills name (sensor name
 * as registered, NUL terminated), reg/mask and a short description of the
 * pattern ("ramp", "colour bars").  Returns 0, or -1 with errno ENOTSUP (no
 * table entry for this sensor) / ENODEV (no sensor running or no register
 * access in this build).  Any pointer may be NULL. */
int OpenIMP_TestPattern_SensorInfo(char name[32], uint32_t *reg, uint32_t *mask,
                                   const char **desc);

#ifdef __cplusplus
}
#endif
#endif
