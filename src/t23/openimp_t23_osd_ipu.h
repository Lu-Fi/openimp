/*
 * OpenIMP OSD: /dev/ipu open / error state of the IPU OSD paths (T23, T32,
 * T40, T41: openimp_t23_osd.c; T10, T20, T21, T30, T31:
 * openimp_t31_services.c, #2452), header-only so the host test runs the same
 * code.
 *
 * Beyond vendor (O-10): the vendor (T23 1.3.0 IMP_OSD_DestroyGroup 0x2628)
 * calls ipu_deinit and initialises the IPU again with the next group.  A
 * failed open or T23_OSD_IPU_MAX_ERRORS failed IPU jobs in a row used to
 * switch covers (privacy masks) and pictures off until the process ended.
 * Now the open is retried every T23_OSD_IPU_RETRY_FRAMES frames, the error
 * counter re-arms after a good job, CreateGroup re-arms at once and the fd is
 * closed when the last group is destroyed.  One warning per outage, one note
 * when the IPU works again.
 *
 * A failed job can block the encoder thread for the kernel's timeouts (T31:
 * 2 x 100 ms).  So a try after an outage is one job, not ten, and the pause
 * doubles up to T23_OSD_IPU_RETRY_MAX frames while the tries fail (#2452).
 * Meanwhile the CPU draws the covers (openimp_osd_cover_cpu.h).
 */
#ifndef OPENIMP_T23_OSD_IPU_H
#define OPENIMP_T23_OSD_IPU_H

#define T23_OSD_IPU_MAX_ERRORS 10
#define T23_OSD_IPU_RETRY_FRAMES 50
#define T23_OSD_IPU_RETRY_MAX 400

struct t23_osd_ipu {
    int fd;             /* /dev/ipu or -1 */
    int errors;         /* failed IPU jobs in a row */
    int backoff;        /* frames until the next open try, 0 = try now */
    int down;           /* an outage was reported (warning printed) */
    int pause;          /* last pause after failed jobs, 0 = none */
};

#define T23_OSD_IPU_INIT { -1, 0, 0, 0, 0 }

enum {
    T23_OSD_IPU_OK = 0,
    T23_OSD_IPU_FAILED,         /* no IPU this frame, nothing to log */
    T23_OSD_IPU_WENT_DOWN,      /* no IPU; log the outage once */
    T23_OSD_IPU_CAME_BACK,      /* IPU usable again; log once */
};

/* fd for this frame (or -1), *ev = one of the enum values above */
static inline int t23_osd_ipu_get(struct t23_osd_ipu *s, int (*open_fn)(void), int *ev)
{
    *ev = T23_OSD_IPU_OK;
    if (s->fd >= 0)
        return s->fd;
    if (s->backoff > 0) {
        s->backoff--;
        *ev = T23_OSD_IPU_FAILED;
        return -1;
    }
    s->fd = open_fn();
    if (s->fd < 0) {
        s->fd = -1;
        s->backoff = T23_OSD_IPU_RETRY_FRAMES;
        *ev = s->down ? T23_OSD_IPU_FAILED : T23_OSD_IPU_WENT_DOWN;
        s->down = 1;
        return -1;
    }
    s->errors = 0;
    return s->fd;
}

/* result of one IPU job; returns 1 when the IPU was just taken down (stop
 * this frame), *ev as above */
static inline int t23_osd_ipu_done(struct t23_osd_ipu *s, int rc, void (*close_fn)(int), int *ev)
{
    *ev = T23_OSD_IPU_OK;
    if (rc >= 0) {
        s->errors = 0;
        s->pause = 0;
        if (s->down) {
            s->down = 0;
            *ev = T23_OSD_IPU_CAME_BACK;
        }
        return 0;
    }
    if (++s->errors < T23_OSD_IPU_MAX_ERRORS && !s->down)
        return 0;
    if (s->fd >= 0)
        close_fn(s->fd);
    s->fd = -1;
    s->errors = 0;
    s->pause = s->pause ? s->pause * 2 : T23_OSD_IPU_RETRY_FRAMES;
    if (s->pause > T23_OSD_IPU_RETRY_MAX)
        s->pause = T23_OSD_IPU_RETRY_MAX;
    s->backoff = s->pause;
    *ev = s->down ? T23_OSD_IPU_FAILED : T23_OSD_IPU_WENT_DOWN;
    s->down = 1;
    return 1;
}

/* CreateGroup: try the IPU again with the next frame (keeps an open fd) */
static inline void t23_osd_ipu_rearm(struct t23_osd_ipu *s)
{
    s->backoff = 0;
    s->errors = 0;
    s->pause = 0;
}

/* last group destroyed: close the fd like the vendor ipu_deinit */
static inline void t23_osd_ipu_release(struct t23_osd_ipu *s, void (*close_fn)(int))
{
    if (s->fd >= 0)
        close_fn(s->fd);
    s->fd = -1;
    s->errors = 0;
    s->backoff = 0;
    s->pause = 0;
}

#endif
