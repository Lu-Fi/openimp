/* T23 1.3.0 FrameSource/System odds and ends. */

#include <pthread.h>
#include <stddef.h>
#include <stdint.h>
#include <string.h>

#include <imp/imp_framesource.h>

#include "imp_log_int.h"
#include "openimp_t23_ivdc.h"

#define T23_FS_CHANNELS 9


static int fs_channel_created(int chn)
{
    IMPFSChnAttr attr;

    memset(&attr, 0, sizeof(attr));
    return chn >= 0 && chn < T23_FS_CHANNELS &&
           IMP_FrameSource_GetChnAttr(chn, &attr) == 0;
}

/* OEM (IMP_FrameSource_SetDirectModeAttr @0x9e504): the threshold of the
 * IVDC direct mode, the lead in lines of the ISP over the encoder above
 * which a frame is dropped; stored on the created channel (vendor +0x28,
 * 300 from CreateChn in direct mode) and copied into every frame
 * (openimp_t23_ivdc.c). */
int IMP_FrameSource_SetDirectModeAttr(int chn, int data_threshold)
{
    if (!fs_channel_created(chn))
        return -1;
    return OpenIMP_T23_IvdcSetThreshold(chn, data_threshold);
}

int IMP_FrameSource_GetDirectModeAttr(int chn, int *data_threshold)
{
    if (!data_threshold || !fs_channel_created(chn))
        return -1;
    *data_threshold = OpenIMP_T23_IvdcThreshold(chn);
    return 0;
}

/* As stock 1.3.0 (0x1c478, IMP_MemPool_InitPool): the block is reserved in
 * rmem, channels bound with IMP_FrameSource_SetPool / IMP_Encoder_SetPool take
 * their buffers from it (#2721).  A second request for an id fails. */
int IMP_MemPool_InitPool(int pool_id, uint32_t size, int flags);

int IMP_System_MemPoolRequest(int poolId, size_t size, char *name)
{
    (void)name;
    if (size > INT32_MAX)
        return -1;
    return IMP_MemPool_InitPool(poolId, (uint32_t)size, 0);
}
