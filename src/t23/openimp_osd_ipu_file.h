/*
 * OpenIMP OSD: the open /dev/ipu files (#2457, #2466; openimp_t31_services.c
 * and openimp_t23_osd.c).  Jobs run without a lock, so a file that is closed
 * while another thread has a job on it stays open until that job ends: its
 * number must not name another file under the ioctl.  Called with the lock of
 * the caller's struct t23_osd_ipu held.
 */
#ifndef OPENIMP_OSD_IPU_FILE_H
#define OPENIMP_OSD_IPU_FILE_H

static struct {
    int open, fd, users, closing;
} osd_ipu_files[8];

static inline int osd_ipu_dev_open(void)
{
    unsigned int i;

    for (i = 0; i < sizeof(osd_ipu_files) / sizeof(osd_ipu_files[0]); i++)
        if (!osd_ipu_files[i].open) {
            int fd = open("/dev/ipu", O_RDWR | O_CLOEXEC);

            if (fd >= 0) {
                osd_ipu_files[i].open = 1;
                osd_ipu_files[i].fd = fd;
                osd_ipu_files[i].users = osd_ipu_files[i].closing = 0;
            }
            return fd;
        }
    errno = EMFILE;
    return -1;
}

/* use: +1 a job starts, -1 it ended, 0 close */
static inline void osd_ipu_dev_use(int fd, int use)
{
    unsigned int i;

    for (i = 0; i < sizeof(osd_ipu_files) / sizeof(osd_ipu_files[0]); i++)
        if (osd_ipu_files[i].open && osd_ipu_files[i].fd == fd) {
            osd_ipu_files[i].users += use;
            osd_ipu_files[i].closing |= !use;
            if (osd_ipu_files[i].closing && !osd_ipu_files[i].users) {
                osd_ipu_files[i].open = 0;
                (void)close(fd);
            }
            return;
        }
}

static inline void osd_ipu_dev_close(int fd)
{
    osd_ipu_dev_use(fd, 0);
}

#endif
