/*
 * openimp_cell.h - which module cells exist (IMP_System_Bind / UnBind, #2329)
 *
 * The vendor system_bind looks both cells up in the module table and refuses a
 * missing one and an output the source does not have (T31 1.1.6 0x1bfe0,
 * T41 1.2.6 0x1f8cc). Modules with a table entry are the FrameSource channels
 * and the Encoder, IVS and OSD groups; the output counts are the values their
 * Create functions store in the module (field 308), the same on T10 to T41.
 * Every owner answers for its own cells; an owner that is not linked (host
 * tests) counts as present.
 */
#ifndef OPENIMP_CELL_H
#define OPENIMP_CELL_H

#include <imp/imp_common.h>

#define OPENIMP_CELL_OUT_FS   3
#define OPENIMP_CELL_OUT_ENC  1
#define OPENIMP_CELL_OUT_IVS  1
#define OPENIMP_CELL_OUT_OSD  3

/* 1 = created */
#if defined(PLATFORM_T40) || defined(PLATFORM_T41)
extern int OpenIMP_P1_ChannelCreated(int channel) __attribute__((weak));
extern int OpenIMP_FSInject_Active(int channel) __attribute__((weak));
#else
extern int OpenIMP_FS_ChannelCreated(int channel) __attribute__((weak));
#endif
extern int OpenIMP_IVS_GroupCreated(int group) __attribute__((weak));
extern int OpenIMP_OSD_GroupCreated(int group) __attribute__((weak));

static inline int openimp_cell_fs(int channel)
{
#if defined(PLATFORM_T40) || defined(PLATFORM_T41)
    if (!OpenIMP_P1_ChannelCreated)
        return 1;
    return OpenIMP_P1_ChannelCreated(channel) ||
           (OpenIMP_FSInject_Active && OpenIMP_FSInject_Active(channel));
#else
    return !OpenIMP_FS_ChannelCreated || OpenIMP_FS_ChannelCreated(channel);
#endif
}

/* number of outputs of a cell, 0: no such module. The Encoder groups are the
 * caller's. Takes the owner's lock: do not call with p2_state_lock held. */
static inline int openimp_cell_outputs(const IMPCell *cell)
{
    switch ((int)cell->deviceID) {
    case DEV_ID_FS:
        return openimp_cell_fs(cell->groupID) ? OPENIMP_CELL_OUT_FS : 0;
    case DEV_ID_IVS:
        return !OpenIMP_IVS_GroupCreated || OpenIMP_IVS_GroupCreated(cell->groupID) ?
               OPENIMP_CELL_OUT_IVS : 0;
    case DEV_ID_OSD:
        return !OpenIMP_OSD_GroupCreated || OpenIMP_OSD_GroupCreated(cell->groupID) ?
               OPENIMP_CELL_OUT_OSD : 0;
    default:
        return 0;
    }
}

#endif
