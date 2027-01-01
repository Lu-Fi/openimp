/* enc_lock_test (#2210): the layers below the encoder core that the test does not use; no headers, so
 * the stubs do not have to repeat every prototype (all return 0 = success); ENC_LOCK_LOG=1 prints the library log */
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>

int openimp_log_level;
static void __attribute__((constructor)) log_init(void)
{
    if (getenv("ENC_LOCK_LOG"))
        openimp_log_level = 7;
}
void imp_log_emit(int prio, const char *tag, const char *fmt, ...);
void imp_log_emit(int prio, const char *tag, const char *fmt, ...)
{
    va_list ap;

    if (!getenv("ENC_LOCK_LOG"))
        return;
    va_start(ap, fmt);
    fprintf(stderr, "[%d %s] ", prio, tag);
    vfprintf(stderr, fmt, ap);
    fputc('\n', stderr);
    va_end(ap);
}
#define Z(f) int f(void); int f(void) { return 0; }
/* a test may bring its own (enc_whole_test.c #2409, enc_life_test.c #2337) */
#define W(f) int f(void); int __attribute__((weak)) f(void) { return 0; }
Z(IMP_FrameSource_GetChnAttr) W(OpenIMP_FrameSource_ReleaseSinkFrame) Z(OpenIMP_T32_EncJpegMultiSection)
W(OpenIMP_FrameSource_HoldSinkFrame) W(OpenIMP_FrameSource_UnholdSinkFrame)
W(OpenIMP_T32_EncSections) Z(OpenIMP_T32_EncTakeRdBufShareOff) Z(OpenIMP_T32_FsFrameLayout)
Z(OpenIMP_T32_IvdcEncStart) Z(OpenIMP_T32_IvdcEncStop) Z(OpenIMP_T32_IvdcMode) Z(OpenIMP_T32_SystemInitDone)
Z(OpenIMP_T32_VpuClose) Z(OpenIMP_T32_VpuFlush) Z(OpenIMP_T32_VpuOpen) Z(OpenIMP_T32_VpuReadReg)
W(OpenIMP_T32_VpuRelease) W(OpenIMP_T32_VpuRequest) W(OpenIMP_T32_VpuRun) W(OpenIMP_T32_VpuSetBsFull)
W(OpenIMP_T32_VpuStart) W(OpenIMP_T32_VpuWait) W(OpenIMP_T32_VpuWaitBsFull) Z(OpenIMP_T32_VpuWriteReg)
W(openimp_t33_resize_c) W(t32_h264_escape) Z(t32_h264_pps) Z(t32_h264_sar_idc) Z(t32_h264_slice_head)
Z(t32_h264_sps) Z(t32_h265_slice_head)
/* #2720: SetChnFrmUsedMode off; no headers here: 12 bytes */
#include <string.h>
void OpenIMP_T32_EncFrmUsed(int chn, void *attr, int set);
void __attribute__((weak)) OpenIMP_T32_EncFrmUsed(int chn, void *attr, int set)
{
    (void)chn;
    if (!set)
        memset(attr, 0, 12);
}
/* #2299: an H.265 channel needs non-empty VPS / SPS / PPS lengths (the sf check creates one) */
/* #2720: no pool bound */
int __attribute__((weak)) IMP_Encoder_GetPool(int chn); int IMP_Encoder_GetPool(int chn) { (void)chn; return -1; }
#define L(f) int f(void); int f(void) { return 4; }
L(t32_h265_pps) L(t32_h265_sps) L(t32_h265_vps)
W(t32_hera_h264_list)  Z(t32_hera_h265_list) Z(t32_hera_ring_prev)
Z(t32_rc_default_attr) Z(t32_rc_end) Z(t32_rc_end_rows) Z(t32_rc_fixqp_take) Z(t32_rc_gdr)
Z(t32_rc_h265_tables) Z(t32_rc_idr_params) Z(t32_rc_idr_rows) Z(t32_rc_map) Z(t32_rc_map_roi) Z(t32_rc_motion) Z(t32_rc_pskip)
Z(t32_rc_qpgai) Z(t32_rc_roi) Z(t32_rc_row_regs) Z(t32_rc_set_param)
Z(t32_rc_slice) Z(t32_rc_start) Z(t32_rc_vendor_rate) Z(t32_rc_yuv_h264_defaults) W(t33_hera_h264_list)
Z(t33_hera_h265_hdr) Z(t33_hera_h265_list)  

