/*
 * #2285 / #2292: T40 completion without a writeback, and a completion that
 * never comes.
 *
 * Builds the real src/t40/codec-t40.c for the host (PLATFORM_T40) with a
 * fake /dev/avpu register file. The fake core writes the entropy size into
 * the submitted command (+0x104), as the T40XP does; register 0x8304 keeps
 * the size of the picture before.
 */
#include <errno.h>
#include <stdarg.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/syscall.h>

long fake_syscall(long nr, ...);
#define syscall fake_syscall
#include "t40/codec-t40.c"
#undef syscall

int openimp_log_level = 0;
void imp_log_emit(int prio, const char *tag, const char *fmt, ...)
{
    (void)prio; (void)tag; (void)fmt;
}
int DMA_RmemFlushCache(void *a, uint32_t l, int d) { (void)a; (void)l; (void)d; return 0; }

static uint32_t regs[0x10000 / 4];
static int resets;

long fake_syscall(long nr, ...)
{
    va_list ap;
    unsigned long cmd;
    void *arg;

    va_start(ap, nr);
    (void)va_arg(ap, long);
    cmd = va_arg(ap, unsigned long);
    arg = va_arg(ap, void *);
    va_end(ap);
    if (nr == SYS_ioctl && (cmd == AL_CMD_IP_READ_REG || cmd == AL_CMD_IP_WRITE_REG)) {
        struct avpu_reg *r = arg;

        if (cmd == AL_CMD_IP_READ_REG) {
            r->value = regs[(r->id & 0xffffu) / 4u];
        } else {
            regs[(r->id & 0xffffu) / 4u] = r->value;
            resets += r->id == AVPU_REG_CORE_RESET(0);
        }
    }
    return 0;
}

static int fails;
#define CHECK(c) do { if (!(c)) { fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #c); fails++; } } while (0)

#define CAP 0x4000u
#define HDR 0x40u
#define NBUF 2
#define NCL 4
#define MASK_ON 0x11u

static AL_CodecEncode *e;
static ALAvpuContext *c;
static uint8_t *cl;

/* what Process leaves behind after CL_PUSH */
static void submit(int buf, uint32_t cl_idx)
{
    memset(cl + cl_idx * 512u, 0, 512u);
    memset(c->stream_bufs[buf].map, 0x55, CAP);
    c->stream_enc2_cl_idx[buf] = cl_idx;
    c->stream_header_offset_by_buf[buf] = HDR;
    c->stream_buf_state[buf] = AVPU_STREAM_BUF_IN_FLIGHT;
    c->frame_number++;
    c->t40_submit_ms = 0;
    CHECK(avpu_track_submitted_stream(c, buf, NULL));
    g_tseries_irq_owner = c;
}

static void written(uint32_t cl_idx, uint32_t size)
{
    static const uint32_t sse[2] = { 1u, 0x7aebeu };

    memcpy(cl + cl_idx * 512u + 0x104u, &size, 4);
    memcpy(cl + cl_idx * 512u + 0x158u, sse, 8);
    regs[0x8304u / 4u] = size;
}

int main(void)
{
    static pthread_mutex_t im = PTHREAD_MUTEX_INITIALIZER, qm = PTHREAD_MUTEX_INITIALIZER;
    unsigned int drained;
    void *s, *u;
    int i, r;

    setenv("OPENIMP_T40_DRAIN_VERIFY", "1", 1);
    e = calloc(1, sizeof(*e));
    c = &e->avpu;
    cl = calloc(NCL, 512u);
    e->use_hardware = 2;
    e->fifo_streams = calloc(1, (size_t)Fifo_SizeOf());
    Fifo_Init(e->fifo_streams, 8);
    c->fd = 3;
    c->codec_owner = e;
    c->session_ready = 1;
    c->irq_mutex = &im;
    c->stream_queue_mutex = &qm;
    c->stream_bufs_used = NBUF;
    c->stream_buf_size = (int)CAP;
    c->cl_submit_ring.map = cl;
    c->cl_ring.map = calloc(NCL, 512u);
    c->cl_entry_size = 512u;
    c->cl_count = NCL;
    for (i = 0; i < NBUF; i++)
        c->stream_bufs[i].map = calloc(1, CAP);
    regs[AVPU_INTERRUPT_MASK / 4u] = MASK_ON;
    regs[0x8304u / 4u] = 0x700u;        /* the picture before */

    /* a stale IRQ must not consume the picture in flight */
    submit(0, 0);
    c->reference_valid = 1;
    drained = c->completions_drained;
    avpu_end_encoding_callback(c);
    CHECK(avpu_pending_peek(c, NULL, NULL));
    CHECK(c->completions_drained == drained);
    CHECK(c->reference_valid == 1);
    /* its own IRQ completes it, and it is handed out */
    written(0, 0x800u);
    avpu_end_encoding_callback(c);
    g_tseries_irq_owner = NULL;
    CHECK(!avpu_pending_peek(c, NULL, NULL));
    CHECK(c->completions_drained == drained + 1u);
    /* #2512: the picture SSE for the PSNR cap comes from the same command */
    CHECK(c->t40_sse_by_buf[0][0] == 1u && c->t40_sse_by_buf[0][1] == 0x7aebeu);
    s = NULL;
    CHECK(AL_Codec_Encode_GetStream(e, &s, &u) == 0 && s);

    /* the IRQ is lost, the picture is there: found by the poll, no reset */
    submit(1, 1);
    written(1, 0x900u);
    s = NULL;
    r = AL_Codec_Encode_GetStream(e, &s, &u);
    CHECK(r == 0 && s);
    CHECK(resets == 0 && g_tseries_irq_owner == NULL);

    /* the core still runs: size word alone is not taken; no completion at
     * all: reset, pending dropped, IDR next, IRQ mask as before */
    submit(0, 2);
    written(2, 0x900u);
    regs[AVPU_REG_CORE_STATUS(0) / 4u & 0x3fffu] = 0x2u;
    c->reference_valid = 1;
    s = NULL;
    r = AL_Codec_Encode_GetStream(e, &s, &u);
    CHECK(r == 1 && !s);
    CHECK(resets == 3);
    CHECK(!avpu_pending_peek(c, NULL, NULL));
    CHECK(c->reference_valid == 0);
    CHECK(g_tseries_irq_owner == NULL);
    CHECK(regs[AVPU_INTERRUPT_MASK / 4u & 0x3fffu] == MASK_ON);

    /* a picture submitted during the wait is not reset */
    submit(1, 3);
    c->t40_submit_ms = t40_monotonic_ms();
    CHECK(t40_recover_timeout(c) == 0);
    CHECK(resets == 3 && avpu_pending_peek(c, NULL, NULL));
    if (fails) {
        fprintf(stderr, "t40-lost-irq: %d failure(s)\n", fails);
        return 1;
    }
    printf("t40-lost-irq: OK\n");
    return 0;
}
