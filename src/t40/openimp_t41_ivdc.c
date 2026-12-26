/*
 * OpenIMP T41 IVDC direct mode (openimp #1221).
 *
 * With tx-isp-t41 direct_mode=1 the ISP hands FrameSource channel 0 line by
 * line to the EL200 (VPU0) through the IVDC block (0x13200000, a 288 KB RAM
 * plus a DDR ring of ivdc_mem_line lines) instead of whole DDR frames.  The
 * flow follows the vendor libimp T41 1.2.5 (SDK lib/glibc/libimp.a, object
 * offsets; no vendor code copied):
 *  - EncoderInit (imp_encoder.c.o 0x4790): ivdc_mmap (imp_mmap.c.o 0x0:
 *    /dev/mem 0x13200000, 0x80000 bytes), 0x84 = 0, 0x00 = 3.  The vendor
 *    does this in every System_Init; OpenIMP only when GET_DIRECT answers
 *    a direct mode (in memory mode the block is unused).
 *  - IMP_FrameSource_CreateChn (framesource_tseries.c.o 0x5d44): channel 0
 *    opens /dev/misc-ivdc and asks GET_DIRECT (0xc004543f).  The vendor
 *    fails CreateChn(0) without the device; OpenIMP keeps memory mode then.
 *  - IMP_FrameSource_EnableChn (0x9318): a direct channel asks
 *    GET_MEM_LINE (0xc0045442), allocates align256(width) * lines * 3 / 2
 *    (width * height * 3 / 8 without a line count) and passes its address
 *    with SET_PADDR (0xc0045441) before REQBUFS.
 *  - VBMCreatePool (vbm.c.o): no frame memory for a direct channel; each
 *    frame has phys 0, virt 0 and +0x20 = 0x80000000, which release_Frame
 *    queues back.  get_frame copies the DQBUF reserved byte (type 3).
 *  - IMP_Encoder_CreateChn (0x6174): with bEnableIvdc the channel opens
 *    /dev/misc-ivdc and asks GET_DIRECT; a direct channel writes the bottom
 *    padding of its coded height to 0xc0 and 0x24 to 0x08.
 *  - IMP_Encoder_StartRecvPic (0x7ac8): encoder channel 0 in direct mode
 *    writes 0x78 = 0, 0x78 = 0x1000000; StopRecvPic (0x88d0): 0x74 = 1.
 *  - on_encoder_group_data_update (0x3488): an IVDC frame skips 3 frames
 *    before a channel's first picture, refuses the encoder scaler ("IVDC
 *    Unsupport Encoder Scaler"), and hangs ivdc_write_runfifo (0x25f4:
 *    0x78 = (n & 0x1f) << 24, n++) and ivdc_write_start (0x469c: 0x70 = 1)
 *    on the codec frame; CoreManager StartEnc1WithCommandList calls both
 *    after arming the command list, before the 0x1018 push.
 *  - AL_Common_Encoder_Process (Com_Encoder.c.o): the source of an IVDC
 *    frame is +0x20 (Y) and +0x20 | 0x1000000 (UV), pitch 0x1000 for both
 *    planes (EL200 command words 52/53 of a vendor 1.2.6 run on the T41;
 *    #1257: the memory pitch made the job never complete).
 *  - update_one_frmstrm (0x52e8..0x5464): reads 0x80 and 0x7c only for a
 *    debug log and keeps the picture (#1257: dropping on 0x7c bit 30, set
 *    on good pictures, lost every picture).
 *  - JPEG over IVDC runs on VPU1, the Helix JPEG path at 0x13280000
 *    (jpeg_frame_thread 0x28ac: ijpege_encode with node frame type 3, then
 *    IVDC 0x94 bits 31:30 set = "v1 frame %d is bad", dropped); OpenIMP
 *    codes such a picture with src/t30/helix_jpeg.c (#1238).
 */
#include <errno.h>
#include <fcntl.h>
#include <pthread.h>
#include <stdint.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/mman.h>
#include <unistd.h>

#include "imp_log_int.h"
#include "t40/openimp_t41_ivdc.h"

#define TAG "T41-IVDC"

#define IVDC_BASE       0x13200000u
#define IVDC_MAP_LEN    0x80000u

#define IVDC_CTRL       0x000u          /* 3: reset */
#define IVDC_VPU_EN     0x008u          /* 0x24: VPU0 reader */
#define IVDC_VPU0_START 0x070u
#define IVDC_VPU0_STOP  0x074u
#define IVDC_RUN_FIFO   0x078u
#define IVDC_OVERFLOW   0x07cu          /* bits 31:30: the picture overflowed */
#define IVDC_REG_84     0x084u
#define IVDC_VPU1_STAT  0x094u          /* bits 31:30: VPU1's picture bad */
#define IVDC_VPU0_THR   0x0c0u

#define IVDC_ENC_CHANNELS 8

/* ---- pure helpers ---- */

uint32_t OpenIMP_T41_IvdcThresholdWord(uint32_t profile, uint32_t height)
{
    uint32_t type = profile >> 24, align, pad = 0, on = 0;

    /* vendor: AVC and JPEG (type & ~4 == 0) 16 lines, HEVC (1) 32 lines */
    if ((type & 0xfbu) == 0)
        align = 16u;
    else if (type == 1u)
        align = 32u;
    else
        align = 0u;
    if (align && (height & (align - 1u))) {
        pad = ((height + align - 1u) & ~(align - 1u)) - height;
        on = 1u;
    }
    return on << 15 | on << 7 | pad | (pad / 2u) << 8;
}

uint32_t OpenIMP_T41_IvdcRingSize(uint32_t width, uint32_t height,
                                  uint32_t mem_line)
{
    uint32_t aligned = (width + 0xffu) & ~0xffu;

    return mem_line ? aligned * mem_line * 3u / 2u
                    : aligned * height * 3u / 8u;
}

uint32_t OpenIMP_T41_IvdcRunFifoWord(uint32_t n)
{
    return (n & 0x1fu) << 24;
}

int OpenIMP_T41_IvdcFrame(const void *frame)
{
    const uint8_t *f = frame;
    uint32_t phys, virt, direct;

    if (!f)
        return 0;
    memcpy(&phys, f + 0x18, 4);
    memcpy(&virt, f + 0x1c, 4);
    memcpy(&direct, f + 0x20, 4);
    return !phys && !virt && direct == T41_IVDC_SRC_Y;
}

#if defined(PLATFORM_T41)

static struct {
    pthread_mutex_t lock;
    volatile uint32_t *regs;
    int fs_fd;                  /* FrameSource channel 0's /dev/misc-ivdc */
    int fs_mode;                /* its GET_DIRECT answer */
    int enc_fd[IVDC_ENC_CHANNELS];
    int enc_mode[IVDC_ENC_CHANNELS];
    uint32_t runfifo_num;       /* vendor runfifo_num: starts at 2, never reset */
    uint32_t start_frames;      /* vendor frame_cnt */
} iv = {
    .lock = PTHREAD_MUTEX_INITIALIZER,
    .fs_fd = -1,
    .enc_fd = { -1, -1, -1, -1, -1, -1, -1, -1 },
    /* #1257: vendor imp_encoder.c.o .data+0 runfifo_num = 2 (T41 1.2.5
     * libimp.a; 1.2.6 libimp.so .data 0x1507a0 = 2): the first job after
     * StartRecvPic's 0x78 = 0 / 0x1000000 queues run-FIFO entry 2 */
    .runfifo_num = T41_IVDC_RUNFIFO_FIRST,
};

static int ivdc_get_direct(int *fd_out, const char *who)
{
    int fd = open("/dev/misc-ivdc", O_RDONLY | O_CLOEXEC);
    int32_t mode = 0;

    if (fd < 0) {
        IMP_LOG_ERR(TAG, "%s: open misc-ivdc failed: %s\n", who,
                    strerror(errno));
        return -1;
    }
    if (ioctl(fd, T41_IVDC_GET_DIRECT, &mode) < 0) {
        IMP_LOG_ERR(TAG, "%s: TISP_VIDIOC_GET_DIRECT failed: %s\n", who,
                    strerror(errno));
        close(fd);
        return -1;
    }
    *fd_out = fd;
    return mode;
}

/* lock held */
static int ivdc_map_locked(void)
{
    int fd;
    void *m;

    if (iv.regs)
        return 0;
    fd = open("/dev/mem", O_RDWR | O_SYNC);
    if (fd < 0) {
        IMP_LOG_ERR(TAG, "open /dev/mem failed: %s\n", strerror(errno));
        return -1;
    }
    m = mmap(NULL, IVDC_MAP_LEN, PROT_READ | PROT_WRITE, MAP_SHARED, fd,
             IVDC_BASE);
    close(fd);
    if (m == MAP_FAILED) {
        IMP_LOG_ERR(TAG, "mmap failed: %s\n", strerror(errno));
        return -1;
    }
    iv.regs = (volatile uint32_t *)m;
    return 0;
}

static void ivdc_w(uint32_t off, uint32_t v)
{
    if (iv.regs)
        iv.regs[off / 4u] = v;
}

static uint32_t ivdc_r(uint32_t off)
{
    return iv.regs ? iv.regs[off / 4u] : 0u;
}

void OpenIMP_T41_IvdcSystemInit(void)
{
    int fd = -1, mode;

    /* memory mode (the vendor and our default): leave the block alone */
    if (access("/dev/misc-ivdc", F_OK) != 0)
        return;
    mode = ivdc_get_direct(&fd, "System_Init");
    if (fd >= 0)
        close(fd);
    if (mode <= 0)
        return;
    pthread_mutex_lock(&iv.lock);
    if (ivdc_map_locked() == 0) {
        ivdc_w(IVDC_REG_84, 0);
        ivdc_w(IVDC_CTRL, 3);
        IMP_LOG_INFO(TAG, "direct mode %d: IVDC mapped and reset\n", mode);
    }
    pthread_mutex_unlock(&iv.lock);
}

void OpenIMP_T41_IvdcSystemExit(void)
{
    int i;

    pthread_mutex_lock(&iv.lock);
    if (iv.regs) {
        munmap((void *)iv.regs, IVDC_MAP_LEN);
        iv.regs = NULL;
    }
    for (i = 0; i < IVDC_ENC_CHANNELS; i++) {
        if (iv.enc_fd[i] >= 0)
            close(iv.enc_fd[i]);
        iv.enc_fd[i] = -1;
        iv.enc_mode[i] = 0;
    }
    pthread_mutex_unlock(&iv.lock);
}

/* ---- FrameSource ---- */

int OpenIMP_T41_IvdcFsCreate(int chn)
{
    int fd = -1, mode;

    if (chn != 0)
        return 0;
    if (access("/dev/misc-ivdc", F_OK) != 0)
        return 0;       /* no IVDC device: memory mode (vendor: error) */
    mode = ivdc_get_direct(&fd, "FrameSource_CreateChn");
    pthread_mutex_lock(&iv.lock);
    if (iv.fs_fd >= 0)
        close(iv.fs_fd);
    iv.fs_fd = fd;
    iv.fs_mode = mode > 0 ? mode : 0;
    pthread_mutex_unlock(&iv.lock);
    if (mode > 0)
        IMP_LOG_INFO(TAG, "FrameSource chn 0: direct mode %d\n", mode);
    return 0;
}

void OpenIMP_T41_IvdcFsDestroy(int chn)
{
    if (chn != 0)
        return;
    pthread_mutex_lock(&iv.lock);
    if (iv.fs_fd >= 0)
        close(iv.fs_fd);
    iv.fs_fd = -1;
    iv.fs_mode = 0;
    pthread_mutex_unlock(&iv.lock);
}

int OpenIMP_T41_IvdcFsDirect(int chn)
{
    return chn == 0 && __atomic_load_n(&iv.fs_mode, __ATOMIC_RELAXED) > 0;
}

int OpenIMP_T41_IvdcFsMemLine(int chn, uint32_t *mem_line)
{
    int32_t lines = 0;

    if (!OpenIMP_T41_IvdcFsDirect(chn) || iv.fs_fd < 0 || !mem_line)
        return -1;
    if (ioctl(iv.fs_fd, T41_IVDC_GET_MEM_LINE, &lines) < 0) {
        IMP_LOG_ERR(TAG, "TISP_VIDIOC_MEM_LINE failed: %s\n", strerror(errno));
        return -1;
    }
    *mem_line = lines > 0 ? (uint32_t)lines : 0u;
    return 0;
}

int OpenIMP_T41_IvdcFsSetRing(int chn, uint32_t phys)
{
    uint32_t pa = phys;

    if (!OpenIMP_T41_IvdcFsDirect(chn) || iv.fs_fd < 0)
        return -1;
    if (ioctl(iv.fs_fd, T41_IVDC_SET_PADDR, &pa) < 0) {
        IMP_LOG_ERR(TAG, "TISP_VIDIOC_SET_PADDR failed: %s\n", strerror(errno));
        return -1;
    }
    return 0;
}

/* ---- Encoder ---- */

int OpenIMP_T41_IvdcEncCreate(int enc_chn, uint32_t profile, uint32_t height)
{
    int fd = -1, mode;

    if (enc_chn < 0 || enc_chn >= IVDC_ENC_CHANNELS)
        return -1;
    mode = ivdc_get_direct(&fd, "Encoder_CreateChn");
    if (mode < 0)
        return -1;
    pthread_mutex_lock(&iv.lock);
    if (iv.enc_fd[enc_chn] >= 0)
        close(iv.enc_fd[enc_chn]);
    iv.enc_fd[enc_chn] = mode ? fd : -1;
    iv.enc_mode[enc_chn] = mode;
    if (mode && ivdc_map_locked() == 0) {
        ivdc_w(IVDC_VPU0_THR, OpenIMP_T41_IvdcThresholdWord(profile, height));
        ivdc_w(IVDC_VPU_EN, 0x24u);
    }
    pthread_mutex_unlock(&iv.lock);
    if (!mode)
        close(fd);
    IMP_LOG_INFO(TAG, "Encoder chn %d: bEnableIvdc, direct mode %d\n",
                 enc_chn, mode);
    return mode;
}

void OpenIMP_T41_IvdcEncDestroy(int enc_chn)
{
    if (enc_chn < 0 || enc_chn >= IVDC_ENC_CHANNELS)
        return;
    pthread_mutex_lock(&iv.lock);
    if (iv.enc_fd[enc_chn] >= 0)
        close(iv.enc_fd[enc_chn]);
    iv.enc_fd[enc_chn] = -1;
    iv.enc_mode[enc_chn] = 0;
    pthread_mutex_unlock(&iv.lock);
}

int OpenIMP_T41_IvdcEncDirect(int enc_chn)
{
    if (enc_chn < 0 || enc_chn >= IVDC_ENC_CHANNELS)
        return 0;
    return __atomic_load_n(&iv.enc_mode[enc_chn], __ATOMIC_RELAXED) != 0;
}

void OpenIMP_T41_IvdcEncStart(int enc_chn)
{
    if (enc_chn != 0 || !OpenIMP_T41_IvdcEncDirect(enc_chn))
        return;
    pthread_mutex_lock(&iv.lock);
    ivdc_w(IVDC_RUN_FIFO, 0);
    ivdc_w(IVDC_RUN_FIFO, 0x1000000u);
    pthread_mutex_unlock(&iv.lock);
}

void OpenIMP_T41_IvdcEncStop(int enc_chn)
{
    if (enc_chn != 0 || !OpenIMP_T41_IvdcEncDirect(enc_chn))
        return;
    pthread_mutex_lock(&iv.lock);
    ivdc_w(IVDC_VPU0_STOP, 1);
    pthread_mutex_unlock(&iv.lock);
}

int OpenIMP_T41_IvdcSkipStart(uint64_t channel_pictures)
{
    int skip = 0;

    if (channel_pictures)
        return 0;
    pthread_mutex_lock(&iv.lock);
    if (iv.start_frames++ < 3u)
        skip = 1;
    else
        iv.start_frames = 0;
    pthread_mutex_unlock(&iv.lock);
    return skip;
}

void OpenIMP_T41_IvdcKick(void)
{
    static unsigned int kick_logs;

    if (kick_logs < 3u) {
        kick_logs++;
        IMP_LOG_INFO(TAG, "VPU0 job %u over IVDC (mapped %d)\n",
                     iv.runfifo_num, iv.regs != NULL);
    }
    pthread_mutex_lock(&iv.lock);
    ivdc_w(IVDC_RUN_FIFO, OpenIMP_T41_IvdcRunFifoWord(iv.runfifo_num));
    iv.runfifo_num++;
    ivdc_w(IVDC_VPU0_START, 1);
    pthread_mutex_unlock(&iv.lock);
}

int OpenIMP_T41_IvdcPictureBroken(void)
{
    uint32_t v;

    pthread_mutex_lock(&iv.lock);
    v = ivdc_r(IVDC_OVERFLOW);
    pthread_mutex_unlock(&iv.lock);
    return (v & 0xc0000000u) != 0;
}

int OpenIMP_T41_IvdcJpegBroken(void)
{
    uint32_t v;

    pthread_mutex_lock(&iv.lock);
    v = ivdc_map_locked() == 0 ? ivdc_r(IVDC_VPU1_STAT) : 0u;
    pthread_mutex_unlock(&iv.lock);
    return (v & 0xc0000000u) != 0;
}

#endif /* PLATFORM_T41 */
