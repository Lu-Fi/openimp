/*
 * OpenIMP T32/T33 FrameSource / encoder state calls of the 2.x API without a hardware path of
 * their own (#56 #57 T33, #41 #42 T32; batch Q2 of audit t33backlog/PLAN.md).
 *
 * Return codes and the order of the checks as vendor libimp 2.0.2.1 (T33) shows them in QEMU
 * -M ingenic-t33 with the same apitest (case t33pass, vendor library on the vendor module =
 * reference).  No vendor code copied.  Built against the vendor 2.x headers (T32 2.2.0 /
 * T33 2.0.2.1) like openimp_t32_tuning.c: the joint, frame-used and alignment types are theirs.
 *
 * FrameSource (0x800100NN): channel >= 12 01, NULL 08, depth already set 20; joints are library
 * bookkeeping (a handle per board; up to 12).  Encoder (0x800400NN): channel >= 16 01, value 02,
 * not created 08, NULL 10, before CreateChn only 80 (the *Enable calls 04); the global buffer and
 * multi-section settings only before the encoder module is up (IMP_System_Init), else 80.
 *
 * What is stored but not yet used by the T32/T33 encoder / FrameSource (matrix cell "cache"):
 * fisheye, read-buffer share, motion quality, QP-group AI, resize mode, the
 * HERA / JPEG bitstream sizes and multi-section modes, the YUV alignment, the depth copy type.
 * Joints are applied (#784, openimp_t32_fs_joint.inc).
 */
#include <errno.h>
#include <pthread.h>
#include <semaphore.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

#include <imp/imp_common.h>
#include <imp/imp_framesource.h>
#include <imp/imp_isp.h>
#include <imp/imp_encoder.h>

#include "dma_alloc.h"
#include "imp_log_int.h"
#include "t32/openimp_t32_isp.h"
#include "t32/openimp_t33_sections.h"

#if !defined(PLATFORM_T32)
#error "openimp_t32_fs_enc_ext.c is the PLATFORM_T32 build only"
#endif

#define TAG "T32-EXT"

#define FS_CHNS  12
#define ENC_CHNS 16

#define E_FS_CHN    ((int)0x80010001)
#define E_FS_NOMEM  ((int)0x80010100)
#define E_FS_BUSY   ((int)0x80010004)
#define E_FS_NULL   ((int)0x80010008)
#define E_FS_STATE  ((int)0x80010020)

#define E_ENC_CHN   ((int)0x80040001)
#define E_ENC_PARAM ((int)0x80040002)
#define E_ENC_CRE4  ((int)0x80040004)
#define E_ENC_NOCHN ((int)0x80040008)
#define E_ENC_NULL  ((int)0x80040010)
#define E_ENC_STATE ((int)0x80040080)

int OpenIMP_T32_FsChnState(int chn, int *depth);   /* openimp_t32_fs.c */
int OpenIMP_T32_EncChnCreated(int encChn);           /* openimp_t32_encoder.c */
int OpenIMP_T32_FsChnSize(int chn, int *w, int *h);  /* openimp_t32_fs.c */
void OpenIMP_T32_FsSetNoCopy(int chn, int on);       /* openimp_t32_fs.c */

static pthread_mutex_t ext_lock = PTHREAD_MUTEX_INITIALIZER;

/* ======================================================== FrameSource == */
static struct {
    int nocopy_depth;
    IMPFrameAlign align;
} fs_ext[FS_CHNS];

int IMP_FrameSource_SetFrameDepthCopyType(int chnNum, int b_nocopy_depth)
{
    int depth;

    if (chnNum >= FS_CHNS || chnNum < 0)
        return E_FS_CHN;
    (void)OpenIMP_T32_FsChnState(chnNum, &depth);
    if (depth != 0) {
        IMP_LOG_ERR(TAG, "SetFrameDepthCopyType chn %d: frame depth %d already set", chnNum, depth);
        return E_FS_STATE;
    }
    pthread_mutex_lock(&ext_lock);
    fs_ext[chnNum].nocopy_depth = b_nocopy_depth != 0;
    pthread_mutex_unlock(&ext_lock);
    OpenIMP_T32_FsSetNoCopy(chnNum, b_nocopy_depth);
    return 0;
}

int IMP_FrameSource_SetYuvAlign(int chnNum, IMPFrameAlign *param)
{
    if ((unsigned)chnNum >= FS_CHNS)
        return E_FS_CHN;
    if (!param)
        return E_FS_NULL;
    /* stock hands {w, h} to the driver at EnableChn (ioctl 0xc004548d, T32 0x144f54, T33 0x13f3ec); ours has no such
     * call: an alignment the picture size has already is fine, one that needs padding is refused (as on T41, #2720) */
    if (param->enable) {
        static const int step[3] = { 8, 16, 32 };
        IMPFSChnAttr a;

        if ((unsigned)param->param.w > 2u || (unsigned)param->param.h > 2u)
            return E_FS_STATE;
        memset(&a, 0, sizeof(a));
        if (IMP_FrameSource_GetChnAttr(chnNum, &a) != 0)
            return E_FS_STATE;
        if (a.picWidth % step[param->param.w] || a.picHeight % step[param->param.h]) {
            IMP_LOG_ERR(TAG, "SetYuvAlign chn %d: %dx%d would need padding to %d / %d, which the frame channel cannot do",
                        chnNum, a.picWidth, a.picHeight, step[param->param.w], step[param->param.h]);
            return E_FS_STATE;
        }
    }
    pthread_mutex_lock(&ext_lock);
    fs_ext[chnNum].align = *param;
    pthread_mutex_unlock(&ext_lock);
    return 0;
}

/* joints (#784): applied in openimp_t32_fs.c (the channels' buffers become views into shared joint frames, the
 * board's first channel hands out the whole frame; vendor 2.0.2.1 VBMCreateJointPool, see openimp_t32_fs_joint.inc);
 * here the vendor-header API */
int OpenIMP_T32_FsJointCreate(const uint8_t *board, int16_t *w, int16_t *h, int32_t *handle);
int OpenIMP_T32_FsJointDestroy(int32_t handle);
int OpenIMP_T32_FsJointGet(int32_t handle, uint8_t *board, int16_t *w, int16_t *h);
void OpenIMP_T32_FsJointBackground(uint32_t color);

int IMP_FrameSource_CreateJoint(IMPFSJointAttr *joint_attr)
{
    int16_t w = 0, h = 0;
    int32_t hnd = 0;
    int rc;

    if (!joint_attr)
        return E_FS_NULL;
    rc = OpenIMP_T32_FsJointCreate(&joint_attr->position[0][0], &w, &h, &hnd);
    if (rc)
        return rc;
    joint_attr->width = w;
    joint_attr->height = h;
    joint_attr->handler = hnd;
    return 0;
}

int IMP_FrameSource_DestroyJoint(int32_t handler)
{
    return OpenIMP_T32_FsJointDestroy(handler);
}

int IMP_FrameSource_GetJointByHandler(IMPFSJointAttr *joint_attr)
{
    int16_t w, h;
    int rc;

    if (!joint_attr)
        return E_FS_NULL;
    rc = OpenIMP_T32_FsJointGet(joint_attr->handler, &joint_attr->position[0][0], &w, &h);
    if (rc == 0) {
        joint_attr->width = w;
        joint_attr->height = h;
    }
    return rc;
}

int IMP_FrameSource_SetJointBackground(uint32_t color)
{
    OpenIMP_T32_FsJointBackground(color);
    return 0;
}

/* ============================================================ Encoder == */
static struct {
    int fisheye, rdbufshare_off, motion_quality, qpg_ai, resize;
    IMPEncoderAttrFrmUsed frm_used;
} enc_ext[ENC_CHNS];
/* vendor 2.0.2.1 module words +0x2fe0..0x3000 and their initial values: src/t32/openimp_t33_sections.h (#784) */
static struct {
    uint32_t ivpu_bs_size;
    int ms_on, ms_size, ms_cnt;          /* SetMultiSectionMode */
    int jms_on, jms_size, jms_cnt;       /* SetJpegMultiSectionMode */
    int qpg_ai_yuv, mq_yuv, mq_yuv_mode;
} enc_glob = { T33_BS_IVPU_DEFAULT, 1, T33_MS_KB_DEFAULT, T33_MS_CNT, 1, T33_MS_KB_DEFAULT, T33_MS_CNT, 0, 0, 0 };

/* channel number check of the per-channel calls: >= 16 (or negative) 0x80040001 */
#define ENC_CHN_OK(n) ((unsigned)(n) < ENC_CHNS)

/* setting that only counts before CreateChn: stored while the channel does not exist */
static int enc_pre_create(int encChn, int *field, int value, int busy_code)
{
    if (!ENC_CHN_OK(encChn))
        return E_ENC_CHN;
    if (OpenIMP_T32_EncChnCreated(encChn))
        return busy_code;
    pthread_mutex_lock(&ext_lock);
    *field = value != 0;
    pthread_mutex_unlock(&ext_lock);
    return 0;
}

int IMP_Encoder_SetFisheyeEnableStatus(int encChn, int enable)
{
    return enc_pre_create(encChn, ENC_CHN_OK(encChn) ? &enc_ext[encChn].fisheye : NULL, enable, E_ENC_STATE);
}

int IMP_Encoder_GetFisheyeEnableStatus(int encChn, int *enable)
{
    if (!ENC_CHN_OK(encChn))
        return E_ENC_CHN;
    if (!OpenIMP_T32_EncChnCreated(encChn))
        return E_ENC_NOCHN;
    if (!enable)
        return E_ENC_NULL;
    pthread_mutex_lock(&ext_lock);
    *enable = enc_ext[encChn].fisheye;
    pthread_mutex_unlock(&ext_lock);
    return 0;
}

/*
 * Vendor 2.0.2.1 keeps the switch in the channel table (+0x14d8): -1 at init
 * and DestroyChn, CreateChn takes -1 as 1 (share).  Here: rdbufshare_off set
 * by SetRdBufShare(0) and taken (cleared) by CreateChn (#736).
 */
int IMP_Encoder_SetRdBufShare(int encChn, int bEnable)
{
    return enc_pre_create(encChn, ENC_CHN_OK(encChn) ? &enc_ext[encChn].rdbufshare_off : NULL, !bEnable, E_ENC_STATE);
}

int OpenIMP_T32_EncTakeRdBufShareOff(int encChn)
{
    int off;

    if (!ENC_CHN_OK(encChn))
        return 0;
    pthread_mutex_lock(&ext_lock);
    off = enc_ext[encChn].rdbufshare_off;
    enc_ext[encChn].rdbufshare_off = 0;
    pthread_mutex_unlock(&ext_lock);
    return off;
}

int IMP_Encoder_SetMotionQualityEnable(int encChn, int enable)
{
    return enc_pre_create(encChn, ENC_CHN_OK(encChn) ? &enc_ext[encChn].motion_quality : NULL, enable, E_ENC_CRE4);
}

/* the two pre-create switches for openimp_t32_enc_e1.inc (#480) */
int OpenIMP_T32_EncMotionQualityOn(int encChn)
{
    int on;

    if (!ENC_CHN_OK(encChn))
        return 0;
    pthread_mutex_lock(&ext_lock);
    on = enc_ext[encChn].motion_quality;
    pthread_mutex_unlock(&ext_lock);
    return on;
}

int OpenIMP_T32_EncQpgAIOn(int encChn)
{
    int on;

    if (!ENC_CHN_OK(encChn))
        return 0;
    pthread_mutex_lock(&ext_lock);
    on = enc_ext[encChn].qpg_ai;
    pthread_mutex_unlock(&ext_lock);
    return on;
}

int IMP_Encoder_SetChnQpgAIEnable(int encChn, int enable)
{
    return enc_pre_create(encChn, ENC_CHN_OK(encChn) ? &enc_ext[encChn].qpg_ai : NULL, enable, E_ENC_CRE4);
}

int IMP_Encoder_SetChnResizeMode(int encChn, int en)
{
    if (!ENC_CHN_OK(encChn))
        return E_ENC_CHN;
    if (!OpenIMP_T32_EncChnCreated(encChn))
        return E_ENC_NOCHN;
    pthread_mutex_lock(&ext_lock);
    enc_ext[encChn].resize = en != 0;
    pthread_mutex_unlock(&ext_lock);
    return 0;
}

/* read for every frame by the encoder (openimp_t32_encoder.c, src/frm_used.h); set: the attribute of CreateChn */
void OpenIMP_T32_EncFrmUsed(int encChn, IMPEncoderAttrFrmUsed *attr, int set)
{
    pthread_mutex_lock(&ext_lock);
    if (set)
        enc_ext[encChn].frm_used = *attr;
    else
        *attr = enc_ext[encChn].frm_used;
    pthread_mutex_unlock(&ext_lock);
}

int IMP_Encoder_SetChnFrmUsedMode(int encChn, const IMPEncoderAttrFrmUsed *pfrmUsedAttr)
{
    if (!ENC_CHN_OK(encChn))
        return E_ENC_CHN;
    if (!pfrmUsedAttr)
        return E_ENC_NULL;
    if (!OpenIMP_T32_EncChnCreated(encChn))
        return E_ENC_NOCHN;
    pthread_mutex_lock(&ext_lock);
    enc_ext[encChn].frm_used = *pfrmUsedAttr;
    pthread_mutex_unlock(&ext_lock);
    return 0;
}

int IMP_Encoder_GetChnFrmUsedMode(int encChn, IMPEncoderAttrFrmUsed *pfrmUsedAttr)
{
    if (!ENC_CHN_OK(encChn))
        return E_ENC_CHN;
    if (!pfrmUsedAttr)
        return E_ENC_NULL;
    if (!OpenIMP_T32_EncChnCreated(encChn))
        return E_ENC_NOCHN;
    pthread_mutex_lock(&ext_lock);
    *pfrmUsedAttr = enc_ext[encChn].frm_used;
    pthread_mutex_unlock(&ext_lock);
    return 0;
}

/* global settings: only before IMP_System_Init brings the encoder module up */
int IMP_Encoder_SetIvpuBsSize(uint32_t ivpuBsSize)
{
    if (OpenIMP_T32_SystemInitDone())
        return E_ENC_STATE;
    if (!ivpuBsSize)
        return E_ENC_PARAM;
    enc_glob.ivpu_bs_size = ivpuBsSize;
    return 0;
}

int IMP_Encoder_SetMultiSectionMode(int mode, int size, int cnt)
{
    (void)cnt;                          /* the vendor stores 2 (0x2ff4); cnt < 2 is only logged */
    if (OpenIMP_T32_SystemInitDone())
        return E_ENC_STATE;
    if ((unsigned)mode >= 4)
        return E_ENC_PARAM;
    pthread_mutex_lock(&ext_lock);
    enc_glob.ms_on = mode != 0;
    enc_glob.ms_size = size;
    enc_glob.ms_cnt = T33_MS_CNT;
    pthread_mutex_unlock(&ext_lock);
    return 0;
}

int IMP_Encoder_SetJpegMultiSectionMode(int mode, int size, int cnt)
{
    (void)cnt;
    if (OpenIMP_T32_SystemInitDone())
        return E_ENC_STATE;
    if ((unsigned)mode >= 4)
        return E_ENC_PARAM;
    pthread_mutex_lock(&ext_lock);
    enc_glob.jms_on = mode != 0;
    enc_glob.jms_size = size;
    enc_glob.jms_cnt = T33_MS_CNT;
    pthread_mutex_unlock(&ext_lock);
    return 0;
}

/* vendor 2.0.2.1 (T33, cpu type 1): the multi-section byte (data +0x2ff0) is 1 until SetJpegMultiSectionMode (#740) */
int OpenIMP_T32_EncJpegMultiSection(void)
{
    int on;

    pthread_mutex_lock(&ext_lock);
    on = enc_glob.jms_on;
    pthread_mutex_unlock(&ext_lock);
    return on;
}

/* #784 group 3: the BSFULL section size (0 = off) and pool of the HERA (@jpeg 0) or JPEG engine
 * (vendor EncoderInit, src/t32/openimp_t33_sections.h); @jpeg_bs: SetJpegBsSize or its default */
void OpenIMP_T32_EncSections(int jpeg, uint32_t jpeg_bs, uint32_t *section_kb, uint32_t *bytes)
{
    pthread_mutex_lock(&ext_lock);
    if (jpeg)
        t33_sections(enc_glob.jms_on, enc_glob.jms_size, jpeg_bs, section_kb, bytes);
    else
        t33_sections(enc_glob.ms_on, enc_glob.ms_size, enc_glob.ivpu_bs_size, section_kb, bytes);
    pthread_mutex_unlock(&ext_lock);
}

/* the YUV (unbound) encoder flags: void / 0, stored only */
void IMP_Encoder_SetChnQpgAIEnable_Yuv(int encChn, int enable)
{
    (void)encChn;
    enc_glob.qpg_ai_yuv = enable != 0;
}

/* the flag YuvInit takes (vendor 0x1040c4: param +0x25c / +0x2d4 = the global != 0, #752) */
int OpenIMP_T32_EncQpgAIYuvOn(void)
{
    return enc_glob.qpg_ai_yuv;
}

void IMP_Encoder_SetMotionQualityEnable_Yuv(int encChn, int enable)
{
    (void)encChn;
    enc_glob.mq_yuv = enable != 0;
}

int IMP_Encoder_SetMotionQuality_Yuv(int *mode)
{
    if (mode && *mode == 2)
        enc_glob.mq_yuv_mode = 3;       /* vendor: +0x17e0 = 3, +0x17e4 = 1 (only mode 2; nothing turns it off) */
    return 0;
}

/* #784: the flags YuvInit / YuvEncode take (vendor +0x17e8 at YuvInit, +0x17e4 per picture) */
int OpenIMP_T32_EncMqYuvOn(void)
{
    return enc_glob.mq_yuv;
}

int OpenIMP_T32_EncMqYuvMode(void)
{
    return enc_glob.mq_yuv_mode != 0;
}

/* table remap of a map: in = pointer to {uint8_t *map, uint32_t len}, out = {uint8_t *table,
 * uint32_t len (<= 16)}; every map byte (<= 16) is replaced by its table entry */
struct enc_map { uint8_t *map; uint32_t len; };

int IMP_Encoder_MappingTransform(void *in, int *out)
{
    struct enc_map *m, *t = (struct enc_map *)out;
    uint32_t i;

    if (!out)
        return E_ENC_NULL;
    if (t->len > 16)
        return E_ENC_PARAM;
    m = in ? *(struct enc_map **)in : NULL;
    if (!m)
        return E_ENC_NULL;
    for (i = 0; i < m->len; i++) {
        if (m->map[i] > 16) {
            IMP_LOG_ERR(TAG, "MappingTransform: map entry %u = %u (0..16)", i, m->map[i]);
            return E_ENC_PARAM;
        }
        m->map[i] = t->map[m->map[i]];
    }
    return 0;
}

/* ---- rmem helpers (16 entries as the vendor) ---------------------------- */
#define VBM_SLOTS 16
static struct {
    uint32_t phys;              /* the allocation */
    void *virt;                 /* the aligned address handed out */
} vbm[VBM_SLOTS];

void *IMP_Encoder_VbmAlloc(uint32_t size, uint32_t align)
{
    IMPDMABufferInfo info;
    uintptr_t v;
    int i;

    if (!size || (align & (align - 1u)))
        return NULL;
    pthread_mutex_lock(&ext_lock);
    for (i = 0; i < VBM_SLOTS && vbm[i].virt; i++)
        ;
    if (i == VBM_SLOTS) {
        pthread_mutex_unlock(&ext_lock);
        IMP_LOG_ERR(TAG, "VbmAlloc: all %d slots used", VBM_SLOTS);
        return NULL;
    }
    memset(&info, 0, sizeof(info));
    if (DMA_AllocDescriptor(&info, (int)(size + align), "vbm") != 0 || !info.virt_addr) {
        pthread_mutex_unlock(&ext_lock);
        IMP_LOG_ERR(TAG, "VbmAlloc: %u bytes: no memory", size);
        return NULL;
    }
    v = info.virt_addr;
    if (align)
        v = (v + align - 1u) & ~(uintptr_t)(align - 1u);
    vbm[i].phys = info.phys_addr;
    vbm[i].virt = (void *)v;
    pthread_mutex_unlock(&ext_lock);
    return (void *)v;
}

void IMP_Encoder_VbmFree(void *vaddr)
{
    int i;

    if (!vaddr)
        return;
    pthread_mutex_lock(&ext_lock);
    for (i = 0; i < VBM_SLOTS; i++)
        if (vbm[i].virt == vaddr) {
            DMA_FreePhys(vbm[i].phys);
            vbm[i].virt = NULL;
            vbm[i].phys = 0;
            break;
        }
    pthread_mutex_unlock(&ext_lock);
}

intptr_t IMP_Encoder_VbmV2P(intptr_t vaddr)
{
    return (intptr_t)DMA_VirtToPhys((const void *)vaddr);
}

intptr_t IMP_Encoder_VbmP2V(intptr_t paddr)
{
    return (intptr_t)DMA_PhysToVirt((uint32_t)paddr);
}
