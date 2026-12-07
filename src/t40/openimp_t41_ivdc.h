/*
 * OpenIMP T41 IVDC direct mode (openimp #1221): FrameSource channel 0 goes
 * from the ISP to the EL200 (VPU0) through the IVDC block instead of DDR
 * frames.  Off unless tx-isp-t41 is loaded with direct_mode=1 and the
 * application sets IMPEncoderChnAttr.bEnableIvdc, as with the vendor
 * libimp T41 1.2.5 (openimp_t41_ivdc.c has the vendor references).
 */
#ifndef OPENIMP_T41_IVDC_H
#define OPENIMP_T41_IVDC_H

#include <stdint.h>

/* /dev/misc-ivdc (tx-isp-t41 ivdc_misc_unlocked_ioctl) */
#define T41_IVDC_GET_DIRECT   0xc004543fu
#define T41_IVDC_SET_PADDR    0xc0045441u
#define T41_IVDC_GET_MEM_LINE 0xc0045442u

/* an IVDC frame: no memory, its planes are the IVDC's */
#define T41_IVDC_SRC_Y        0x80000000u
/* #1257: first run-FIFO entry of an encoder job (vendor runfifo_num .data = 2) */
#define T41_IVDC_RUNFIFO_FIRST 2u
#define T41_IVDC_SRC_UV_BIT   0x01000000u
#define T41_IVDC_FRAME_TYPE   3u

/* pure helpers (host-tested, tests/t41_ivdc_test.c) */
/* encoder register 0xc0 (CreateChn): bottom padding of the coded height */
uint32_t OpenIMP_T41_IvdcThresholdWord(uint32_t profile, uint32_t height);
/* DDR ring size for GET_MEM_LINE lines (0: a quarter of a frame's NV12) */
uint32_t OpenIMP_T41_IvdcRingSize(uint32_t width, uint32_t height,
                                  uint32_t mem_line);
/* run FIFO word of the n-th job */
uint32_t OpenIMP_T41_IvdcRunFifoWord(uint32_t n);
/* source UV of a picture with luma y: the IVDC's for an IVDC luma (also
 * compiled into the T31/T40 codec, where no luma has bit 31 set) */
static inline uint32_t OpenIMP_T41_IvdcSourceUv(uint32_t y, uint32_t memory_uv)
{
    return (y & T41_IVDC_SRC_Y) ? (y | T41_IVDC_SRC_UV_BIT) : memory_uv;
}

/* #1257: source pitch of a picture with luma y: an IVDC picture is read
 * with 4096-byte lines (vendor libimp 1.2.6 EL200 command words 52/53 =
 * 0x1000 for an IVDC source, T41 .34 capture), memory pictures keep theirs */
#define T41_IVDC_SRC_PITCH    0x1000u
static inline uint32_t OpenIMP_T41_IvdcSourcePitch(uint32_t y, uint32_t pitch)
{
    return (y & T41_IVDC_SRC_Y) ? T41_IVDC_SRC_PITCH : pitch;
}

/* System (IMP_System_Init / Exit) */
void OpenIMP_T41_IvdcSystemInit(void);
void OpenIMP_T41_IvdcSystemExit(void);

/* FrameSource (openimp_p1.c) */
int  OpenIMP_T41_IvdcFsCreate(int chn);         /* 0, or -1 */
void OpenIMP_T41_IvdcFsDestroy(int chn);
int  OpenIMP_T41_IvdcFsDirect(int chn);         /* 1: chn's frames over IVDC */
/* MEM_LINE, ring size and SET_PADDR of phys; 0 or -1 */
int  OpenIMP_T41_IvdcFsMemLine(int chn, uint32_t *mem_line);
int  OpenIMP_T41_IvdcFsSetRing(int chn, uint32_t phys);

/* a frame record (IMPFrameInfo) of an IVDC channel */
int  OpenIMP_T41_IvdcFrame(const void *frame);

/* Encoder (openimp_p2_encoder.c, codec-t40.c) */
/* CreateChn with bEnableIvdc: the GET_DIRECT answer (>= 0) or -1 */
int  OpenIMP_T41_IvdcEncCreate(int enc_chn, uint32_t profile, uint32_t height);
void OpenIMP_T41_IvdcEncDestroy(int enc_chn);
int  OpenIMP_T41_IvdcEncDirect(int enc_chn);
void OpenIMP_T41_IvdcEncStart(int enc_chn);
void OpenIMP_T41_IvdcEncStop(int enc_chn);
/* before the first picture of a channel: 1 = skip this IVDC frame */
int  OpenIMP_T41_IvdcSkipStart(uint64_t channel_pictures);
/* VPU0 job start: run FIFO + start (after the command list is armed) */
void OpenIMP_T41_IvdcKick(void);
/* after a picture: 1 = the IVDC overflowed it (drop, restart the GOP) */
int  OpenIMP_T41_IvdcPictureBroken(void);
/* #1238: VPU1 (Helix JPEG) after an IVDC picture: 0x94 bits 31:30 */
int  OpenIMP_T41_IvdcJpegBroken(void);

#endif
