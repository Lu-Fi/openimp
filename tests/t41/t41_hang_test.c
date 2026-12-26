/*
 * #2513: a T41 command that never completes is given up at the end of the
 * GetStream wait (2 s), so the other channel gets the core at once.
 *
 * Builds the real src/t40/codec-t40.c for the host (PLATFORM_T41) with a
 * fake /dev/avpu register file.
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

static AL_CodecEncode *e;
static ALAvpuContext *c;

/* what Process leaves behind after the push; the lease stays taken */
static void submit(int buf, uint64_t age_ms)
{
    CHECK(openimp_core_acquire(&g_t41_core, c, 0) == 0);
    c->stream_buf_state[buf] = AVPU_STREAM_BUF_IN_FLIGHT;
    c->frame_number++;
    CHECK(avpu_track_submitted_stream(c, buf, NULL));
    c->t41_submit_ms = t41_monotonic_ms() - age_ms;
    g_tseries_irq_owner = c;
}

int main(void)
{
    static pthread_mutex_t im = PTHREAD_MUTEX_INITIALIZER, qm = PTHREAD_MUTEX_INITIALIZER;
    static int other;                   /* the second channel */
    void *s = NULL, *u;
    uint64_t t;
    int i, r;

    e = calloc(1, sizeof(*e));
    c = &e->avpu;
    e->use_hardware = 2;
    e->fifo_streams = calloc(1, (size_t)Fifo_SizeOf());
    Fifo_Init(e->fifo_streams, 8);
    c->fd = 3;
    c->codec_owner = e;
    c->session_ready = 1;
    c->irq_mutex = &im;
    c->stream_queue_mutex = &qm;
    c->stream_bufs_used = 2;
    c->stream_buf_size = 0x4000;
    for (i = 0; i < 2; i++)
        c->stream_bufs[i].map = calloc(1, 0x4000u);

    /* never completed: one GetStream wait, core reset, IDR next, core free */
    submit(0, 0);
    c->reference_valid = 1;
    t = t41_monotonic_ms();
    r = AL_Codec_Encode_GetStream(e, &s, &u);
    t = t41_monotonic_ms() - t;
    CHECK(r == 1 && errno == ENODATA && !s);
    CHECK(t >= 1900u && t < 4000u);
    CHECK(resets == 1 && c->t41_timeouts == 1u);
    CHECK(!avpu_pending_peek(c, NULL, NULL) && c->reference_valid == 0);
    CHECK(g_tseries_irq_owner == NULL);
    CHECK(openimp_core_acquire(&g_t41_core, &other, 0) == 0);

    /* completed meanwhile, the other channel is on the core: hands off */
    g_tseries_irq_owner = (ALAvpuContext *)&other;
    c->t41_submit_ms = 0;
    CHECK(t41_reset_stuck_core(e, T41_GETSTREAM_TIMEOUT_MS) == 0);
    CHECK(resets == 1 && !t41_owns_core(c));
    /* #2347: the same from Process / Destroy, which looked before the lock */
    CHECK(t41_reset_stuck_core(e, 0u) == 0);
    CHECK(resets == 1 && c->t41_timeouts == 1u && g_tseries_irq_owner == (ALAvpuContext *)&other);
    openimp_core_release(&g_t41_core, &other);

    /* a command that is still young is left alone */
    submit(1, 500u);
    CHECK(t41_reset_stuck_core(e, T41_GETSTREAM_TIMEOUT_MS) == 0);
    CHECK(resets == 1 && t41_owns_core(c) && avpu_pending_peek(c, NULL, NULL));
    if (fails) {
        fprintf(stderr, "t41-hang: %d failure(s)\n", fails);
        return 1;
    }
    puts("t41-hang: ok");
    return 0;
}
