/*
 * T41 IMP_ISP_RAW_RowControl (openimp #1385), rebuilt from the vendor libimp
 * T41 1.2.5 (libimp.a isp_tseries.c.o 0x1eb8c).  The function is exported by
 * the vendor library but not declared in its 1.2.5 header; the attribute
 * layout below is the one the vendor code reads (96 bytes).
 *
 * RowControl(num, attr): ISP not open -4088, attr NULL -4087, num >= 2
 *     -4084, in.mtype or out.mtype not TISP_RAW_MODULE_START -4091, tuning
 *     not enabled -4091.  Mode 1 (enable):
 *       in.en == 1 and out.en == 1: -4091 (read and write at once);
 *       in.en == 0 and out.en == 0: -4091 (nothing to do);
 *       sensor size from GetSensorAttr;
 *       in.en == 1: rmem block "iraw" of w*h*(in.dtype+1) (fails -4094),
 *         the RAW file attr->path (access R|W fails -4094) is read into it
 *         unless it is the file of the last call; otherwise a held "iraw"
 *         block is freed;
 *       out.en == 1: rmem block "oraw" of w*h*(out.dtype+1) (fails -4094),
 *         its virtual address is returned in attr->out_vaddr; otherwise a
 *         held "oraw" block is freed.
 *     The kernel gets {mode, in {paddr, en, dtype, 0}, out {paddr, en,
 *     dtype, mtype}} by the tuning control 0x80000a9 (failed ioctl -4090).
 *     With mode 1 and out.en 1 the driver returns after the next frame done:
 *     the ISP frame is then in the "oraw" block.  Other modes (0 = stop) send
 *     the control only; the blocks stay for the caller to read.
 *
 * Differences (documented, beyond vendor, not visible in return codes): the
 * vendor allocates a new "iraw"/"oraw" block on every enable without freeing
 * the one it holds (rmem leak) and, for the same file as the last call,
 * skips the read into the NEW block (the ISP then reads an unread buffer).
 * Here a held block of the same size is reused (same file: not read again,
 * the data is still in it), a block of another size is freed first, and the
 * open/read of the file is checked (short read -4094; the vendor ignores it).
 *
 * Needs open-tx-isp T41 with #1385 (control 0x80000a9 served); older modules
 * answer -EPERM, which becomes -4090 as with the vendor library.
 */
#include <errno.h>
#include <stddef.h>
#include <fcntl.h>
#include <pthread.h>
#include <stdint.h>
#include <string.h>
#include <syslog.h>
#include <unistd.h>

#include <imp/imp_isp.h>

#include "dma_alloc.h"
#include "openimp_t41_rawrow.h"

extern int OpenIMP_P1_TuningEnabled(void);
extern int OpenIMP_P1_TuningWaitIOCtl(uint32_t command, void *argument);
extern int OpenIMP_P1_IspIsOpen(void);
extern int IMP_Free(uintptr_t address);

#define RR_E_IOCTL   (-4090)
#define RR_E_NOTRUN  (-4091)
#define RR_E_NOTOPEN (-4088)
#define RR_E_PARAM   (-4087)
#define RR_E_NUM     (-4084)
#define RR_E_NOMEM   (-4094)

#define TISP_TUNING_IOCTL       0xc0105435U
#define TISP_RAW_ROW_CONTROL    0x080000a9U

typedef struct {
    int32_t vinum;
    int32_t is_get;
    uint32_t id;
    uintptr_t payload;
} RrTuning;

#if UINTPTR_MAX == 0xffffffffU          /* target ABI (host tests are 64-bit) */
_Static_assert(sizeof(OpenIMPISPRawRowAttr) == 96, "IMP_ISP_RAW_RowControl attr");
#endif
_Static_assert(offsetof(OpenIMPISPRawRowAttr, in_en) == 68, "in_en");
_Static_assert(offsetof(OpenIMPISPRawRowAttr, out_vaddr) == 80, "out_vaddr");
_Static_assert(offsetof(OpenIMPISPRawRowAttr, out_mtype) == 92, "out_mtype");

static pthread_mutex_t rr_lock = PTHREAD_MUTEX_INITIALIZER;
static IMPDMABufferInfo rr_in, rr_out;  /* vendor globals "iraw", "oraw" */
static char rr_path[64];                /* file of the last "iraw" read */

static void rr_free(IMPDMABufferInfo *buf)
{
    if (buf->virt_addr)
        IMP_Free(buf->virt_addr);
    memset(buf, 0, sizeof(*buf));
}

/* a held block of this size is kept, another size is freed first */
static int rr_alloc(IMPDMABufferInfo *buf, uint32_t size, const char *tag)
{
    if (buf->virt_addr && buf->size == size)
        return 0;
    rr_free(buf);
    if (!size || DMA_AllocDescriptor(buf, (int)size, tag) != 0 || !buf->phys_addr) {
        memset(buf, 0, sizeof(*buf));
        return -1;
    }
    return 0;
}

static int rr_read_file(const char *path, uint32_t size)
{
    char *dst = (char *)(uintptr_t)rr_in.virt_addr;
    uint32_t done = 0;
    int fd;

    if (access(path, R_OK | W_OK) != 0) {
        syslog(LOG_ERR, "libimp: RAW row: the file does not exist");
        return -1;
    }
    fd = open(path, O_RDWR | O_APPEND);  /* vendor flags 10 */
    if (fd < 0)
        return -1;
    while (done < size) {
        ssize_t n = read(fd, dst + done, size - done);

        if (n < 0 && errno == EINTR)
            continue;
        if (n <= 0)
            break;
        done += (uint32_t)n;
    }
    close(fd);
    return done == size ? 0 : -1;
}

/* rr_lock held: mode 1 buffers, fills the in/out paddr words */
static int rr_prepare(IMPVI_NUM num, OpenIMPISPRawRowAttr *attr, uint32_t ctl[9])
{
    IMPISPSENSORAttr sensor;
    uint32_t frame;

    if (attr->in_en == 1 && attr->out_en == 1) {
        syslog(LOG_ERR, "libimp: RAW row: the RAW image cannot be read and written at the same time");
        return RR_E_NOTRUN;
    }
    if (attr->in_en == 0 && attr->out_en == 0) {
        syslog(LOG_ERR, "libimp: RAW row: enable reading or writing RAW images");
        return RR_E_NOTRUN;
    }
    memset(&sensor, 0, sizeof(sensor));
    (void)IMP_ISP_Tuning_GetSensorAttr(num, &sensor);
    frame = sensor.width * sensor.height;
    if (attr->in_en == 1) {
        uint32_t size = frame * ((uint32_t)attr->in_dtype + 1U);
        int same = rr_in.virt_addr && rr_in.size == size &&
                   !strncmp(rr_path, attr->path, sizeof(rr_path));

        if (rr_alloc(&rr_in, size, "iraw") != 0) {
            syslog(LOG_ERR, "libimp: RAW row: failed to assign rmem");
            return RR_E_NOMEM;
        }
        if (!same) {
            rr_path[0] = '\0';
            if (rr_read_file(attr->path, size) != 0)
                return RR_E_NOMEM;
            memcpy(rr_path, attr->path, sizeof(rr_path));
        }
        ctl[1] = rr_in.phys_addr;
    } else {
        rr_free(&rr_in);
        rr_path[0] = '\0';
    }
    if (attr->out_en == 1) {
        if (rr_alloc(&rr_out, frame * ((uint32_t)attr->out_dtype + 1U), "oraw") != 0) {
            syslog(LOG_ERR, "libimp: RAW row: failed to assign rmem");
            return RR_E_NOMEM;
        }
        ctl[5] = rr_out.phys_addr;
        attr->out_vaddr = rr_out.virt_addr;
    } else {
        rr_free(&rr_out);
    }
    return 0;
}

int32_t IMP_ISP_RAW_RowControl(IMPVI_NUM num, OpenIMPISPRawRowAttr *attr)
{
    uint32_t ctl[9];
    RrTuning request;
    int result = 0;

    if (!OpenIMP_P1_IspIsOpen())
        return RR_E_NOTOPEN;
    if (!attr)
        return RR_E_PARAM;
    if ((unsigned)num >= 2)
        return RR_E_NUM;
    if (attr->in_mtype != TISP_RAW_MODULE_START || attr->out_mtype != TISP_RAW_MODULE_START) {
        syslog(LOG_ERR, "libimp: RAW row: this module is not supported");
        return RR_E_NOTRUN;
    }
    if (!OpenIMP_P1_TuningEnabled())
        return RR_E_NOTRUN;

    /* vendor payload: {mode, 0, in.en, in.dtype, 0, out_vaddr, out.en,
     * out.dtype, out.mtype}, the paddr words filled for mode 1 */
    ctl[0] = (uint32_t)attr->mode;
    ctl[1] = 0;
    ctl[2] = attr->in_en;
    ctl[3] = (uint32_t)attr->in_dtype;
    ctl[4] = 0;
    ctl[5] = attr->out_vaddr;
    ctl[6] = attr->out_en;
    ctl[7] = (uint32_t)attr->out_dtype;
    ctl[8] = (uint32_t)attr->out_mtype;
    pthread_mutex_lock(&rr_lock);
    if (attr->mode == IMPISP_OPS_MODE_ENABLE)
        result = rr_prepare(num, attr, ctl);
    if (!result) {
        request.vinum = num;
        request.is_get = 0;
        request.id = TISP_RAW_ROW_CONTROL;
        request.payload = (uintptr_t)ctl;
        /* the driver sleeps (DMA settle, frame done): not under the P1 lock */
        if (OpenIMP_P1_TuningWaitIOCtl(TISP_TUNING_IOCTL, &request) != 0) {
            syslog(LOG_ERR, "libimp: ioctl IMAGE_TUNING_CID_RAW_ROW_CONTROL(SET) error: %d", errno);
            result = RR_E_IOCTL;
        }
    }
    pthread_mutex_unlock(&rr_lock);
    return result;
}
