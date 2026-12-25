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

#define NFD 8
static pthread_mutex_t fm = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t fc = PTHREAD_COND_INITIALIZER;
static uint32_t irq_q[16];
static int irq_n;
static int unblocked[NFD];
static int unblock_calls;
static int waiters;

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
    if (cmd == AL_CMD_UNBLOCK_CHANNEL) {
        unblocked[fd] = 1;
        unblock_calls++;
        pthread_cond_broadcast(&fc);
    } else if (cmd == AL_CMD_IP_WAIT_IRQ) {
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

static volatile int hits[3];

static void test_cb(void *user)
{
    ALAvpuContext *c = user;

    hits[c->fd == 3 ? 0 : (c->fd == 4 ? 1 : 2)]++;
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
    for (int i = 0; i < 2000; ++i) {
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
    CHECK(hits[0] == 1);
    CHECK(g_tseries_irq_owner == NULL);
    inject(0);
    settle();
    CHECK(hits[0] == 1 && hits[1] == 0);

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
    CHECK(hits[1] == 0);
    for (int i = 0; i < 5; ++i) {
        own(b);
        inject(0);
        settle();
    }
    CHECK(hits[1] == 5);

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
        CHECK(hits[2] == 1);
        CHECK(avpu_t41_irq_host_put(c) == 0);
        CHECK(unblock_calls == 2);
    }
    if (fails)
        return 1;
    printf("t40 irq host: OK\n");
    return 0;
}
