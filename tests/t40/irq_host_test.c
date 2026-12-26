/*
 * T40 shared AVPU IRQ waiter (E1a-01 / E1a-13).
 *
 * Builds the real src/t40/codec-t40.c for the host with PLATFORM_T40 and a
 * fake /dev/avpu behind syscall(SYS_ioctl): WAIT_IRQ blocks on an injected
 * IRQ queue, UNBLOCK_CHANNEL sets a per-fd flag that is never cleared (as in
 * our avpu module). Two channels join the waiter, the first is destroyed,
 * the second must still get its completions through the same thread; an IRQ
 * without owner must not reach any context, and the owner is cleared after
 * a completion.
 *
 * Destroy level (review T4-01..T4-03): AL_Codec_Encode_Destroy of two
 * ready codecs, in turn and from two threads at once, quiesces the core
 * (mask 0, reset 1/2/4, clock gate) exactly once, by the last session; a
 * video Process waits while a Destroy runs; after the 500 ms timeout with
 * a survivor the IRQ mask is restored.
 */
#include <errno.h>
#include <pthread.h>
#include <stdarg.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/syscall.h>
#include <unistd.h>

long fake_syscall(long nr, ...);
#define syscall fake_syscall
#include "t40/codec-t40.c"
#undef syscall

int openimp_log_level = 0;
void imp_log_emit(int prio, const char *tag, const char *fmt, ...)
{
    (void)prio; (void)tag; (void)fmt;
}

#define NFD 16
static pthread_mutex_t fm = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t fc = PTHREAD_COND_INITIALIZER;
static uint32_t irq_q[16];
static int irq_n;
static int unblocked[NFD];
static int unblock_calls;
static int waiters;
static volatile int wait_errors;
static int create_errors;

/* pthread_create that fails create_errors times (#2234) */
int __real_pthread_create(pthread_t *t, const pthread_attr_t *a, void *(*f)(void *), void *arg);
int __wrap_pthread_create(pthread_t *t, const pthread_attr_t *a, void *(*f)(void *), void *arg);
int __wrap_pthread_create(pthread_t *t, const pthread_attr_t *a, void *(*f)(void *), void *arg)
{
    if (create_errors > 0) {
        create_errors--;
        return EAGAIN;
    }
    return __real_pthread_create(t, a, f, arg);
}
/* register file + write log of the fake core */
static uint32_t regs[0x10000 / 4];
static int mask_zero_writes, reset_writes, gate_writes, pool_closes;

long fake_syscall(long nr, ...)
{
    va_list ap;
    long fd;
    unsigned long cmd;
    void *arg;

    va_start(ap, nr);
    fd = va_arg(ap, long);
    cmd = va_arg(ap, unsigned long);
    arg = va_arg(ap, void *);
    va_end(ap);
    if (nr != SYS_ioctl || fd < 0 || fd >= NFD)
        return 0;
    pthread_mutex_lock(&fm);
    if (cmd == AL_CMD_IP_WRITE_REG || cmd == AL_CMD_IP_READ_REG) {
        struct avpu_reg *r = arg;
        unsigned int i = (r->id & 0xffffu) / 4u;

        if (cmd == AL_CMD_IP_READ_REG) {
            r->value = regs[i];
        } else {
            regs[i] = r->value;
            if (r->id == AVPU_INTERRUPT_MASK && r->value == 0)
                mask_zero_writes++;
            if (r->id == AVPU_REG_CORE_RESET(0))
                reset_writes++;
            if (r->id == AVPU_REG_CORE_CLKCMD(0) && !(r->value & 1u))
                gate_writes++;
        }
    } else if (cmd == AL_CMD_UNBLOCK_CHANNEL) {
        unblocked[fd] = 1;
        unblock_calls++;
        pthread_cond_broadcast(&fc);
    } else if (cmd == AL_CMD_IP_WAIT_IRQ) {
        if (wait_errors > 0) {          /* #2234: WAIT_IRQ fails */
            wait_errors--;
            pthread_mutex_unlock(&fm);
            errno = EIO;
            return -1;
        }
        waiters++;
        while (!irq_n && !unblocked[fd])
            pthread_cond_wait(&fc, &fm);
        waiters--;
        if (!irq_n) {
            pthread_mutex_unlock(&fm);
            errno = EINTR;
            usleep(1000);
            return -1;
        }
        *(uint32_t *)arg = irq_q[0];
        memmove(irq_q, irq_q + 1, (size_t)--irq_n * sizeof(irq_q[0]));
    }
    pthread_mutex_unlock(&fm);
    return 0;
}

static int fails;
#define CHECK(c) do { if (!(c)) { fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #c); fails++; } } while (0)

static volatile int hits[NFD];

static void test_cb(void *user)
{
    ALAvpuContext *c = user;

    hits[c->fd]++;
    __sync_add_and_fetch(&c->completions_drained, 1u);
}

static void inject(uint32_t id)
{
    pthread_mutex_lock(&fm);
    irq_q[irq_n++] = id;
    pthread_cond_broadcast(&fc);
    pthread_mutex_unlock(&fm);
}

/* wait until the waiter consumed the queue and is blocked again */
static void settle(void)
{
    for (int i = 0; i < 20000; ++i) { /* 10 s deadline: loaded hosts */
        int idle;

        pthread_mutex_lock(&fm);
        idle = irq_n == 0 && waiters > 0;
        pthread_mutex_unlock(&fm);
        if (idle)
            break;
        usleep(500);
    }
    usleep(2000);
}

static ALAvpuContext *mk(int fd)
{
    ALAvpuContext *c = calloc(1, sizeof(*c));
    pthread_mutex_t *m = malloc(sizeof(*m));

    pthread_mutex_init(m, NULL);
    c->fd = fd;
    c->irq_mutex = m;
    avpu_register_callback(c, test_cb, c, 0);
    return c;
}

static void own(ALAvpuContext *c)
{
    pthread_mutex_lock(&g_tseries_irq_host_lock);
    g_tseries_irq_owner = c;
    pthread_mutex_unlock(&g_tseries_irq_host_lock);
}

/* stubs for what Destroy calls outside this file */
int AL_DevicePool_Close(int fd) { (void)fd; pool_closes++; return 0; }
void Fifo_Deinit(void *fifo_ptr) { (void)fifo_ptr; }
int HW_Encoder_Deinit(int fd) { (void)fd; return 0; }
int DMA_FreePhys(uint32_t phys_addr) { (void)phys_addr; return 0; }

static AL_CodecEncode *mk_enc(int fd)
{
    AL_CodecEncode *e = calloc(1, sizeof(*e));
    pthread_mutex_t *m = malloc(sizeof(*m));

    pthread_mutex_init(m, NULL);
    e->use_hardware = 2;
    e->hw_encoder_fd = -1;
    e->avpu.fd = fd;
    e->avpu.irq_mutex = m;
    avpu_register_callback(&e->avpu, test_cb, &e->avpu, 0);
    if (avpu_t41_irq_host_get(&e->avpu))
        fails++;
    e->avpu.session_ready = 1;
    return e;
}

static void quiet_counts(void)
{
    mask_zero_writes = reset_writes = gate_writes = 0;
}

static void *destroy_thread(void *e)
{
    return (void *)(intptr_t)AL_Codec_Encode_Destroy(e);
}

static volatile int process_done, process_started, destroy_b_started;

/* condition waits with a generous deadline instead of fixed sleeps (#1339) */
static int core_lock_held(void)
{
    if (pthread_mutex_trylock(&g_t40_core_lock) != 0)
        return 1;
    pthread_mutex_unlock(&g_t40_core_lock);
    return 0;
}

static int wait_for(int (*cond)(void), int want)
{
    for (int i = 0; i < 10000; ++i) { /* 10 s */
        if (!!cond() == want)
            return 1;
        usleep(1000);
    }
    return 0;
}

static int flag_process_started(void) { return process_started; }
static int flag_destroy_b_started(void) { return destroy_b_started; }

static void *destroy_b_thread(void *e)
{
    destroy_b_started = 1;
    return destroy_thread(e);
}

static void *process_thread(void *e)
{
    int r;

    process_started = 1;
    r = AL_Codec_Encode_Process(e, NULL, NULL);

    process_done = 1;
    return (void *)(intptr_t)r;
}

static void destroy_cases(void)
{
    AL_CodecEncode *a, *b;
    pthread_t ta, tb;
    void *ra, *rb;

    CHECK(g_tseries_irq_host == NULL);

    /* D1: in turn - only the last session quiesces */
    a = mk_enc(8); b = mk_enc(8);
    CHECK(codec_param_read_codec_type(a->codec_param) != IMP_ENC_TYPE_JPEG);
    quiet_counts();
    CHECK(AL_Codec_Encode_Destroy(a) == 0);
    CHECK(mask_zero_writes == 0 && reset_writes == 0 && gate_writes == 0);
    CHECK(unblock_calls == 2 && g_tseries_irq_host != NULL);
    own(&b->avpu);
    inject(0);
    settle();
    CHECK(hits[8] == 1); /* survivor still gets IRQs */
    CHECK(AL_Codec_Encode_Destroy(b) == 0);
    CHECK(mask_zero_writes == 1 && reset_writes == 3 && gate_writes == 1);
    CHECK(unblock_calls == 3 && g_tseries_irq_host == NULL);

    /* D2 (T4-02): two Destroys at once, a's command still on the core */
    /* the result must not depend on where b is when a finishes */
    g_t40_destroy_wait_ms = 10000u;
    a = mk_enc(9); b = mk_enc(9);
    quiet_counts();
    own(&a->avpu);
    a->avpu.pending_stream_count = 1;
    pthread_create(&ta, NULL, destroy_thread, a);
    CHECK(wait_for(core_lock_held, 1)); /* a holds the core, waits */
    destroy_b_started = 0;
    pthread_create(&tb, NULL, destroy_b_thread, b);
    CHECK(wait_for(flag_destroy_b_started, 1));
    usleep(20000); /* lets b reach the lock; the result does not need it */
    a->avpu.pending_stream_count = 0; /* completion */
    pthread_join(ta, &ra);
    pthread_join(tb, &rb);
    CHECK(ra == NULL && rb == NULL);
    CHECK(mask_zero_writes == 1 && reset_writes == 3 && gate_writes == 1);
    CHECK(unblock_calls == 4 && g_tseries_irq_host == NULL);

    /* D3 (T4-01): a video Process waits while a Destroy holds the core */
    a = mk_enc(10); b = mk_enc(10);
    own(&a->avpu);
    a->avpu.pending_stream_count = 1;
    pthread_create(&ta, NULL, destroy_thread, a);
    CHECK(wait_for(core_lock_held, 1));
    process_done = process_started = 0;
    pthread_create(&tb, NULL, process_thread, b);
    CHECK(wait_for(flag_process_started, 1));
    /* a keeps the core until pending is cleared, so with the fix this
     * cannot turn red on a slow host (a slow host can only hide a bug) */
    usleep(50000);
    CHECK(!process_done);
    a->avpu.pending_stream_count = 0;
    pthread_join(ta, &ra);
    pthread_join(tb, &rb);
    CHECK(process_done && rb == NULL);
    CHECK(AL_Codec_Encode_Destroy(b) == 0);
    CHECK(g_tseries_irq_host == NULL);

    /* D4 (T4-03): 500 ms timeout with a survivor - reset, mask restored */
    g_t40_destroy_wait_ms = 50u;
    a = mk_enc(11); b = mk_enc(11);
    regs[AVPU_INTERRUPT_MASK / 4] = 0x10u;
    quiet_counts();
    own(&a->avpu);
    a->avpu.pending_stream_count = 1;
    CHECK(AL_Codec_Encode_Destroy(a) == 0);
    CHECK(mask_zero_writes == 1 && reset_writes == 3);
    CHECK(regs[AVPU_INTERRUPT_MASK / 4] == 0x10u);
    CHECK(AL_Codec_Encode_Destroy(b) == 0);
    CHECK(regs[AVPU_INTERRUPT_MASK / 4] == 0);
    CHECK(g_tseries_irq_host == NULL);
    g_t40_destroy_wait_ms = 500u;

    /* D5 (T4-02, decision itself): the other session stopped being ready
     * between the first look and the decision (here: while a waits for its
     * command). The decision must look again under the lock and keep a as
     * the last session, so a quiesces. D2 cannot tell this from the core
     * lock (the lock alone serializes the two Destroys there). */
    a = mk_enc(12); b = mk_enc(12);
    quiet_counts();
    g_t40_destroy_wait_ms = 10000u;
    own(&a->avpu);
    a->avpu.pending_stream_count = 1;
    pthread_create(&ta, NULL, destroy_thread, a);
    CHECK(wait_for(core_lock_held, 1));
    usleep(20000); /* a is past its first look (b ready) or the result is the same */
    b->avpu.session_ready = 0;
    a->avpu.pending_stream_count = 0;
    pthread_join(ta, &ra);
    CHECK(ra == NULL);
    CHECK(mask_zero_writes == 1 && reset_writes == 3 && gate_writes == 1);
    CHECK(AL_Codec_Encode_Destroy(b) == 0);
    CHECK(g_tseries_irq_host == NULL);
    g_t40_destroy_wait_ms = 500u;

    /* L1: the decision helper on its own */
    {
        ALAvpuContext x, y;

        memset(&x, 0, sizeof(x));
        memset(&y, 0, sizeof(y));
        x.fd = y.fd = 13;
        x.session_ready = 1;
        CHECK(avpu_t41_irq_host_get(&x) == 0 && avpu_t41_irq_host_get(&y) == 0);
        CHECK(avpu_t40_leave_shared_core(&x) == 0 && x.session_ready == 1);
        y.session_ready = 1;
        CHECK(avpu_t40_leave_shared_core(&x) == 1 && x.session_ready == 0);
        avpu_t41_irq_host_put(&x);
        avpu_t41_irq_host_put(&y);
        CHECK(g_tseries_irq_host == NULL);
    }
}

/* #2412 (E1a-50): T40 runs 13 video channels (#2294). Every one must join
 * the waiter and count as a session of the core; destroying the channels
 * in creation order must keep the core and the waiter while any is left. */
static void many_channel_cases(void)
{
    enum { N = 13 };
    ALAvpuContext x[N];
    ALAvpuContext *host;

    CHECK(g_tseries_irq_host == NULL);
    memset(x, 0, sizeof(x));
    for (int i = 0; i < N; ++i) {
        x[i].fd = 14;
        x[i].session_ready = 1;
        CHECK(avpu_t41_irq_host_get(&x[i]) == 0);
    }
    host = g_tseries_irq_host;
    CHECK(host != NULL);
    CHECK(avpu_t40_other_ready_sessions(&x[0]) == N - 1);
    for (int i = 0; i < N - 1; ++i) {
        CHECK(avpu_t40_leave_shared_core(&x[i]) == 1);
        CHECK(avpu_t41_irq_host_put(&x[i]) == (unsigned int)(N - 1 - i));
        CHECK(g_tseries_irq_host == host && host->irq_thread_running);
    }
    /* the last one alone: it is the session that quiesces the core */
    CHECK(avpu_t40_other_ready_sessions(&x[N - 1]) == 0);
    CHECK(avpu_t40_leave_shared_core(&x[N - 1]) == 0);
    CHECK(avpu_t41_irq_host_put(&x[N - 1]) == 0);
    CHECK(g_tseries_irq_host == NULL);
}

/* #2234: an ioctl error does not end the shared waiter, and a channel that
 * could not join is refused instead of waiting for pictures without IRQs */
static void waiter_error_cases(void)
{
    ALAvpuContext *a = mk(6), *b = mk(7);

    CHECK(g_tseries_irq_host == NULL);
    pthread_mutex_lock(&fm);
    wait_errors = 3;
    pthread_mutex_unlock(&fm);
    CHECK(avpu_t41_irq_host_get(a) == 0);
    own(a);
    inject(0);
    settle();
    CHECK(wait_errors == 0 && hits[6] == 1);
    CHECK(g_tseries_irq_host && g_tseries_irq_host->irq_thread_running &&
          g_tseries_irq_host->irq_wait_failures == 0);
    CHECK(avpu_t41_irq_host_put(a) == 0);
    /* it also ends on request while every WAIT_IRQ fails */
    pthread_mutex_lock(&fm);
    wait_errors = 1 << 30;
    pthread_mutex_unlock(&fm);
    CHECK(avpu_t41_irq_host_get(a) == 0);
    usleep(30000);
    CHECK(avpu_t41_irq_host_put(a) == 0 && g_tseries_irq_host == NULL);
    pthread_mutex_lock(&fm);
    wait_errors = 0;
    unblocked[7] = 0;
    pthread_mutex_unlock(&fm);

    create_errors = 1;
    CHECK(avpu_t40_require_irq_waiter(b) != 0 && !b->irq_thread_started);
    CHECK(avpu_t40_require_irq_waiter(b) == 0 && b->irq_thread_started);
    CHECK(avpu_t40_require_irq_waiter(b) == 0);
    own(b);
    inject(0);
    settle();
    CHECK(hits[7] == 1);
    CHECK(avpu_t41_irq_host_put(b) == 0);
    unblocked[6] = unblocked[7] = 0;
    unblock_calls = 0;
    hits[6] = hits[7] = 0;
}

int main(void)
{
    /* b's fd only tells the callbacks apart: the waiter keeps a's fd */
    ALAvpuContext *a = mk(3), *b = mk(4);
    ALAvpuContext *host;

    CHECK(avpu_t41_irq_host_get(a) == 0);
    host = g_tseries_irq_host;
    CHECK(host && host != a);
    CHECK(avpu_t41_irq_host_get(b) == 0);
    CHECK(g_tseries_irq_host == host); /* one waiter for both */

    /* E1a-13: completion clears the owner, an IRQ without owner is dropped */
    own(a);
    inject(0);
    settle();
    CHECK(hits[3] == 1);
    CHECK(g_tseries_irq_owner == NULL);
    inject(0);
    settle();
    CHECK(hits[3] == 1 && hits[4] == 0);

    /* destroy decision: b is a live session, a waits for its own command */
    a->session_ready = b->session_ready = 1;
    CHECK(avpu_t40_other_ready_sessions(a) == 1);
    b->session_ready = 0;
    CHECK(avpu_t40_other_ready_sessions(a) == 0);
    b->session_ready = 1;
    own(a);
    a->pending_stream_count = 1;
    CHECK(avpu_t40_wait_own_idle(a, 10) == -1);
    a->pending_stream_count = 0; /* completed by the poll fallback */
    CHECK(avpu_t40_wait_own_idle(a, 10) == 0);
    own(NULL);
    a->pending_stream_count = 1;
    CHECK(avpu_t40_wait_own_idle(a, 10) == 0);

    /* E1a-01: destroy the first channel, the second keeps its waiter */
    own(a);
    CHECK(avpu_t41_irq_host_put(a) == 1);
    CHECK(g_tseries_irq_owner == NULL);
    CHECK(unblock_calls == 0);
    CHECK(g_tseries_irq_host == host && host->irq_thread_running);
    pthread_mutex_destroy(a->irq_mutex);
    free(a->irq_mutex);
    memset(a, 0xa5, sizeof(*a)); /* freed context: must never be used */
    free(a);
    inject(0); /* late IRQ of the destroyed channel: no owner -> dropped */
    settle();
    CHECK(hits[4] == 0);
    for (int i = 0; i < 5; ++i) {
        own(b);
        inject(0);
        settle();
    }
    CHECK(hits[4] == 5);

    /* last user: waiter unblocked and joined, a new channel gets a new one */
    CHECK(avpu_t41_irq_host_put(b) == 0);
    CHECK(unblock_calls == 1);
    CHECK(g_tseries_irq_host == NULL);
    {
        ALAvpuContext *c = mk(5); /* fd reopened by the pool */

        CHECK(avpu_t41_irq_host_get(c) == 0);
        own(c);
        inject(0);
        settle();
        CHECK(hits[5] == 1);
        CHECK(avpu_t41_irq_host_put(c) == 0);
        CHECK(unblock_calls == 2);
    }
    destroy_cases();
    many_channel_cases();
    waiter_error_cases();
    if (fails)
        return 1;
    printf("t40 irq host: OK\n");
    return 0;
}
