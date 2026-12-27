/*
 * T40 / T41: one captured frame for every reader of a channel (#2306).
 * Included by openimp_p1.c.
 *
 * There is no capture thread here: a frame leaves the driver when a reader
 * dequeues it.  The vendor has one (frame_pooling_thread, T41 1.2.5 0x1c64,
 * T40 1.3.1 0x1cc4) that hands every frame to every bound group and copies it
 * for GetFrame.  Same result without the thread: one reader at a time asks
 * the driver (the puller), and what it gets also goes to the other readers of
 * the channel.  A buffer returns to the driver with its last reference.
 *
 * One frame can wait per encoder channel; a newer one replaces it.  The state
 * is under the P1 lock, mu / cv only carry the sleep of the waiting readers.
 */
#define P1_SHARE_ENC      24                    /* encoder channels, slot = channel */
#define P1_SHARE_APP      P1_SHARE_ENC          /* GetFrame, SnapFrame, GetTimedFrame */
#define P1_SHARE_FEED     (P1_SHARE_ENC + 1)    /* IVS / 3A feeder */
#define P1_SHARE_SLOTS    (P1_SHARE_ENC + 2)
#define P1_SHARE_LIVE_US  500000u               /* an encoder that asked this recently gets every frame */

struct p1_share_slot {
    struct openimp_fs_buffer *mail;
    uint64_t mail_us;
    uint64_t asked_us;
    uint32_t waiting;
};

struct p1_share {
    pthread_mutex_t mu;
    pthread_cond_t cv;
    pthread_mutex_t draw;           /* held while the OSD is drawn; taken before the P1 lock */
    uint32_t pulling;
    struct p1_share_slot slot[P1_SHARE_SLOTS];
};

static struct p1_share p1_share[OPENIMP_FS_CHANNELS] = {
    [0 ... OPENIMP_FS_CHANNELS - 1] = { .mu = PTHREAD_MUTEX_INITIALIZER, .cv = PTHREAD_COND_INITIALIZER,
                                       .draw = PTHREAD_MUTEX_INITIALIZER }
};

static void __attribute__((constructor)) p1_share_init(void)
{
    int i;

    for (i = 0; i < OPENIMP_FS_CHANNELS; i++)
        openimp_cond_init_mono(&p1_share[i].cv);
}

static void p1_share_wake(int channel)
{
    pthread_mutex_lock(&p1_share[channel].mu);
    pthread_cond_broadcast(&p1_share[channel].cv);
    pthread_mutex_unlock(&p1_share[channel].mu);
}

/* P1 lock held.  One reference less; the last one gives the buffer back.
 * SnapFrame may still copy it (t41_snap.h) and gives it back then. */
static int p1_buffer_put(struct openimp_fs_channel *chn, struct openimp_fs_buffer *buffer)
{
    uint32_t words[TISP_BUFFER_WORDS];
    uint32_t index = (uint32_t)(buffer - chn->buffers);
    int result;

    if (buffer->refs > 1) {
        buffer->refs--;
        return 0;
    }
    result = t41_snap_on_release(&chn->snap, index);
    if (result)
        return result < 0 ? -1 : 0;
    fill_qbuf(words, index, p1_qbuf_phys(buffer), buffer->size);
    result = record_ioctl(chn->fd, TISP_VIDIOC_QBUF, words);
    if (result >= 0) {
        buffer->refs = 0;
        p1_mark_queued(buffer);
    }
    return result < 0 ? result : 0;
}

/* P1 lock held */
static void p1_share_drop(int channel, struct p1_share_slot *s)
{
    struct openimp_fs_buffer *buffer = s->mail;

    s->mail = NULL;
    if (buffer)
        (void)p1_buffer_put(&p1.channels[channel], buffer);
}

/* DisableChn, P1 lock held: the buffers go away */
static void p1_share_clear(int channel)
{
    int i;

    for (i = 0; i < P1_SHARE_SLOTS; i++) {
        p1_share[channel].slot[i].mail = NULL;
        p1_share[channel].slot[i].asked_us = 0;
    }
}

/* Start / StopRecvPic of an encoder channel: nothing from before it */
void OpenIMP_P1_EncoderReset(int enc);
void OpenIMP_P1_EncoderReset(int enc)
{
    int i;

    if (enc < 0 || enc >= P1_SHARE_ENC)
        return;
    lock_p1();
    for (i = 0; i < OPENIMP_FS_CHANNELS; i++) {
        p1_share_drop(i, &p1_share[i].slot[enc]);
        p1_share[i].slot[enc].asked_us = 0;
    }
    unlock_p1();
}

/* P1 lock held.  The puller got buffer: a reference for every other reader. */
static void p1_share_deliver(int channel, int who, struct openimp_fs_buffer *buffer)
{
    const uint64_t now = p1_monotonic_us();
    int i;

    /* an IVDC frame has no picture in memory: one VPU0 job (#1221) */
    if (buffer->ivdc || buffer->queued || !buffer->refs)
        return;
    for (i = 0; i < P1_SHARE_SLOTS; i++) {
        struct p1_share_slot *s = &p1_share[channel].slot[i];

        if (i == who)
            continue;
        p1_share_drop(channel, s);
        if (!s->waiting &&
            (i >= P1_SHARE_ENC || !s->asked_us || now - s->asked_us > P1_SHARE_LIVE_US))
            continue;
        buffer->refs++;
        s->mail = buffer;
        s->mail_us = now;
    }
}

/* P1 lock held.  Frames nobody fetched for P1_SHARE_LIVE_US go back to the
 * driver, also when no newer frame can replace them (#2545).  Returns the time
 * until the next one is due when the driver has no buffer left, else 0. */
static uint64_t p1_share_expire(int channel)
{
    const struct openimp_fs_channel *chn = &p1.channels[channel];
    const uint64_t now = p1_monotonic_us();
    uint64_t left = 0;
    uint32_t b;
    int i;

    for (i = 0; i < P1_SHARE_SLOTS; i++) {
        struct p1_share_slot *s = &p1_share[channel].slot[i];
        uint64_t age = now - s->mail_us;

        if (!s->mail)
            continue;
        if (age > P1_SHARE_LIVE_US)
            p1_share_drop(channel, s);
        else if (!left || P1_SHARE_LIVE_US - age + 1u < left)
            left = P1_SHARE_LIVE_US - age + 1u;
    }
    for (b = 0; b < chn->buffer_count; b++)
        if (chn->buffers[b].queued)
            return 0;
    return left;
}

/* A frame for reader who: one another reader dequeued, or from the driver.
 * attempts: as p1_dequeue_frame, about 1 ms each; 1 = do not wait. */
static int p1_share_get(int channel, int who, IMPFrameInfo **frame, int attempts)
{
    struct p1_share *sh;
    struct p1_share_slot *s;
    struct openimp_fs_channel *chn;
    struct timespec until;
    uint64_t end, now;
    int ret, out = 0, slept = 0;

    if (channel < 0 || channel >= OPENIMP_FS_CHANNELS || !frame || p1_inject(channel))
        return p1_dequeue_frame(channel, frame, attempts);
    sh = &p1_share[channel];
    s = &sh->slot[who];
    chn = &p1.channels[channel];
    *frame = NULL;
    end = p1_monotonic_us() + (uint64_t)attempts * 1000u;
    openimp_deadline_mono(&until, (uint64_t)attempts * 1000u);
    pthread_mutex_lock(&sh->mu);
    lock_p1();
    s->waiting++;
    s->asked_us = p1_monotonic_us();
    for (;;) {
        /* P1 lock held */
        if (s->mail && p1_monotonic_us() - s->mail_us > P1_SHARE_LIVE_US)
            p1_share_drop(channel, s);
        if (s->mail) {
            *frame = &s->mail->frame;
            s->mail = NULL;
            s->waiting--;
            s->asked_us = p1_monotonic_us();
            if (who != P1_SHARE_FEED) {
                chn->last_dequeue_us = s->asked_us;
#if defined(PLATFORM_T40)
                p1_gap_last_us[channel] = p1_hold_now();
                p1_gap_mark_us[channel] = 0;
#endif
            }
            unlock_p1();
            pthread_mutex_unlock(&sh->mu);
            return 0;
        }
        if (!sh->pulling || out || attempts <= 1 || !chn->enabled)
            break;
        unlock_p1();
        slept = 1;
        out = pthread_cond_timedwait(&sh->cv, &sh->mu, &until) != 0;
        lock_p1();
    }
    s->waiting--;
    if (sh->pulling || (out && chn->enabled)) {
        /* the puller had no frame for us either */
        unlock_p1();
        pthread_mutex_unlock(&sh->mu);
        return out && who != P1_SHARE_FEED ? p1_fb_frame(channel, frame) : -1;
    }
    sh->pulling = 1;
    unlock_p1();
    pthread_mutex_unlock(&sh->mu);

    now = p1_monotonic_us();
    if (slept)                      /* one call waits once for its time */
        attempts = now + 1000u < end ? (int)((end - now) / 1000u) : 1;
    for (;;) {
        uint64_t due;
        int part = attempts;

        lock_p1();
        due = chn->enabled ? p1_share_expire(channel) : 0;
        unlock_p1();
        if (due && due / 1000u + 1u < (uint64_t)attempts)
            part = (int)(due / 1000u) + 1;
        ret = p1_dequeue_frame(channel, frame, part);
        now = p1_monotonic_us();
        if (ret == 0 || part == attempts || now + 1000u >= end)
            break;
        attempts = (int)((end - now) / 1000u);
    }

    lock_p1();
    sh->pulling = 0;
    s->asked_us = p1_monotonic_us();
    if (ret == 0 && chn->enabled && *frame && (*frame)->index >= 0 &&
        (uint32_t)(*frame)->index < chn->buffer_count &&
        *frame == &chn->buffers[(*frame)->index].frame)
        p1_share_deliver(channel, who, &chn->buffers[(*frame)->index]);
    unlock_p1();
    p1_share_wake(channel);
    return ret;
}

static int p1_get_frame_attempts(int channel, IMPFrameInfo **frame, int max_attempts)
{
    return p1_share_get(channel, p1_in_ivs_feeder ? P1_SHARE_FEED : P1_SHARE_APP, frame, max_attempts);
}

/* The encoder channel enc: every frame of the channel, whoever dequeued it. */
int OpenIMP_P1_EncoderFrame(int channel, void **frame, int enc, uint32_t wait_ms);
int OpenIMP_P1_EncoderFrame(int channel, void **frame, int enc, uint32_t wait_ms)
{
    IMPFrameInfo *ready = NULL;
    int ret;

    if (!frame)
        return -1;
    ret = p1_share_get(channel, enc >= 0 && enc < P1_SHARE_ENC ? enc : P1_SHARE_APP,
                       &ready, wait_ms ? (int)wait_ms : 1);
    *frame = ready;
    return ret;
}

/*
 * The OSD of a frame that several encoder channels read (#2543): the first of
 * them has it drawn, before any of them hands the frame to the hardware; the
 * others wait for it.  1 = done, 0 = not a capture buffer, nobody shares it.
 */
int OpenIMP_P1_FrameOverlay(int channel, void *frame, void (*draw)(int channel, void *frame));
int OpenIMP_P1_FrameOverlay(int channel, void *frame, void (*draw)(int channel, void *frame))
{
    struct openimp_fs_channel *chn;
    struct openimp_fs_buffer *buffer = NULL;
    int first = 0;
    uint32_t i;

    if (channel < 0 || channel >= OPENIMP_FS_CHANNELS || !frame)
        return 0;
    chn = &p1.channels[channel];
    pthread_mutex_lock(&p1_share[channel].draw);
    lock_p1();
    for (i = 0; i < chn->buffer_count; i++)
        if (frame == &chn->buffers[i].frame && !chn->buffers[i].queued)
            buffer = &chn->buffers[i];
    if (buffer) {
        first = !buffer->overlay;
        buffer->overlay = 1;
    }
    unlock_p1();
    if (first)
        draw(channel, frame);
    pthread_mutex_unlock(&p1_share[channel].draw);
    return buffer != NULL;
}

/*
 * GetFrame with a frame depth: the application gets a copy, as the vendor's
 * depth list (T41 1.2.5 on_framesource_group_data_update_left 0x2b50-0x2c20,
 * T40 1.3.1 0x2b7c-0x2c30: width x height x 3/2 without padding rows, virAddr
 * and phyAddr of the node, phyAddr 0), so a frame it keeps is not missing in
 * the ring.  The vendor copies every frame, here only the one asked for.
 */
#define P1_APP_COPIES 8
struct p1_app_copy {
    IMPFrameInfo info;
    void *buf;
    uint32_t cap;
    uint32_t held;
    uint32_t dying;                 /* depth 0 / DestroyChn while held */
};
static struct p1_app_copy p1_app_copy[OPENIMP_FS_CHANNELS][P1_APP_COPIES];

/* The copy of *frame, which goes back to the ring: 1.  Without memory for it
 * the application gets the capture frame itself: 0. */
static int p1_app_copy_take(int channel, IMPFrameInfo **frame)
{
    struct openimp_fs_channel *chn = &p1.channels[channel];
    struct p1_app_copy *c = NULL;
    IMPFrameInfo *src = *frame;
    uint32_t need, pitch;
    int i, ok;

    if (!src || src->index < 0 || !src->virAddr || p1_inject(channel))
        return 0;
    need = t41_snap_nv12_bytes(src->width, src->height);
    lock_p1();
    pitch = chn->i2d_on ? chn->i2d_geom.dst_pitch : 0u;
    for (i = 0; i < P1_APP_COPIES; i++) {
        struct p1_app_copy *n = &p1_app_copy[channel][i];

        if (!n->held && (!c || (!c->buf && n->buf)))
            c = n;
    }
    if (c)
        c->held = 1;
    unlock_p1();
    if (!c)
        return 0;
    if (c->cap < need) {
        free(c->buf);
        c->buf = malloc(need);
        c->cap = c->buf ? need : 0;
    }
    /* 0 = write back and invalidate: an overlay the encoder draws stays */
    ok = c->buf && need &&
        DMA_RmemFlushCache((void *)(uintptr_t)src->virAddr, src->size, 0) == 0 &&
        t41_snap_copy_nv12_pitch(c->buf, (const void *)(uintptr_t)src->virAddr, src->size,
                                 src->width, src->height, pitch) == 0;
    if (!ok) {
        lock_p1();
        c->held = 0;
        unlock_p1();
        return 0;
    }
    c->info = *src;
    c->info.size = need;
    c->info.phyAddr = 0;
    c->info.virAddr = (uint32_t)(uintptr_t)c->buf;
#if defined(PLATFORM_T41)
    c->info.direct_phyAddr = 0;
#endif
    (void)IMP_FrameSource_ReleaseFrame(channel, src);
    *frame = &c->info;
    return 1;
}

/* ReleaseFrame, P1 lock held: 1 = frame was a copy */
static int p1_app_copy_release(int channel, const IMPFrameInfo *frame, int *result)
{
    void *dead = NULL;
    int i;

    for (i = 0; i < P1_APP_COPIES; i++) {
        struct p1_app_copy *c = &p1_app_copy[channel][i];

        if (frame != &c->info)
            continue;
        *result = c->held ? 0 : -1;
        if (c->held && p1.channels[channel].app_held)
            p1.channels[channel].app_held--;
        if (c->held && c->dying) {
            dead = c->buf;
            c->buf = NULL;
            c->cap = 0;
        }
        c->held = c->dying = 0;
        free(dead);
        return 1;
    }
    return 0;
}

/* SetFrameDepth(0) / DestroyChn, P1 lock held */
static void p1_app_copy_free(int channel)
{
    int i;

    for (i = 0; i < P1_APP_COPIES; i++) {
        struct p1_app_copy *c = &p1_app_copy[channel][i];

        if (c->held) {
            c->dying = 1;
            continue;
        }
        free(c->buf);
        c->buf = NULL;
        c->cap = 0;
    }
}
