/*
 * frm_used.h -- IMP_Encoder_SetChnFrmUsedMode: what the channel thread does with a captured frame (T10 - T33).
 *
 * Stock (the same code in T20 3.12.0 0x41708, T21 1.0.33 0x3edd0, T23 1.3.0 0x4a3ac, T30 1.0.5 0xa6e20, T32 / T33
 * on_encoder_group_data_update): frames count in groups of frmUsedTimes.
 *   REUSED: the first frame of the group is coded frmUsedTimes times, the others are not looked at.
 *   SKIP:   the first two frames of the group give a picture, the others none (frmUsedTimes 1 or 2: no effect).
 * frmUsedTimes 0, the mode BYPASS and unknown modes: every frame is coded.  Header only, for the host test.
 */
#ifndef OPENIMP_FRM_USED_H
#define OPENIMP_FRM_USED_H

#include <stdint.h>

enum { FRM_USED_CODE, FRM_USED_KEEP, FRM_USED_AGAIN, FRM_USED_SKIP };

typedef struct {
    int32_t left;           /* frames left in the group */
} FrmUsedState;

/* KEEP: code the frame and hold it; AGAIN: code the held one */
static inline int frm_used_pick(FrmUsedState *s, int enable, uint32_t mode, uint32_t times)
{
    int first;

    if (!enable || !mode) {
        s->left = 0;
        return FRM_USED_CODE;
    }
    if (mode > 2u)
        return FRM_USED_CODE;
    first = s->left == 0;
    if (first)
        s->left = (int32_t)times;
    if (s->left <= 0)
        return FRM_USED_CODE;
    if (mode == 2u) {
        if ((uint32_t)s->left >= times - 1u)
            return FRM_USED_CODE;
        s->left--;
        return FRM_USED_SKIP;
    }
    return !first ? FRM_USED_AGAIN : s->left > 1 ? FRM_USED_KEEP : FRM_USED_CODE;
}

/* the picture is coded */
static inline void frm_used_coded(FrmUsedState *s)
{
    if (s->left > 0)
        s->left--;
}

#endif
