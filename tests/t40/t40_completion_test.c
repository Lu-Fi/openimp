/*
 * #2288 (E1a-30): T40 completion with an invalid 0x8304 payload count.
 *
 * Builds the real src/t40/codec-t40.c for the host (PLATFORM_T40) with a
 * fake /dev/avpu register file. A completion whose count is 0 or larger
 * than the stream buffer must be refused (size 0) like T31 / T41, not
 * published from a zero scan; a valid count is published as header +
 * payload.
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

static uint32_t reg_8304;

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
    if (nr == SYS_ioctl && cmd == AL_CMD_IP_READ_REG) {
        struct avpu_reg *r = arg;

        r->value = (r->id & 0xffffu) == 0x8304u ? reg_8304 : 0u;
    }
    return 0;
}

static int fails;
#define CHECK(c) do { if (!(c)) { fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #c); fails++; } } while (0)

#define CAP 0x4000u
#define HDR 0x40u

static uint32_t complete(ALAvpuContext *c, uint8_t *buf, uint32_t count,
                         uint32_t written)
{
    uint32_t i;

    memset(buf, 0, CAP);
    for (i = 0; i < HDR; i++)              /* host header prefix */
        buf[0x220u - HDR + i] = 0x11;
    for (i = 0; i < written && 0x220u + i < CAP; i++)
        buf[0x220u + i] = (uint8_t)(0x40u + (i % 0x80u));
    reg_8304 = count;
    c->stream_dirty_by_buf[0] = 0x777u;
    return avpu_stream_buffer_effective_size(c, 0, NULL);
}

int main(void)
{
    ALAvpuContext *c = calloc(1, sizeof(*c));
    uint8_t *buf = calloc(1, CAP);
    uint32_t n;

    setenv("OPENIMP_T40_DRAIN_VERIFY", "0", 1);
    c->fd = 3;
    c->stream_bufs_used = 1;
    c->stream_bufs[0].map = buf;
    c->stream_buf_size = (int)CAP;
    c->stream_header_offset_by_buf[0] = HDR;

    /* overflow: the AVPU wrote up to the end, count > capacity */
    n = complete(c, buf, CAP, CAP - 0x220u);
    CHECK(n == 0u);
    CHECK(c->stream_dirty_by_buf[0] == 0u);
    /* zero count with bytes in the buffer */
    n = complete(c, buf, 0u, 0x800u);
    CHECK(n == 0u);
    /* valid count: published */
    n = complete(c, buf, 0x800u, 0x800u);
    CHECK(n != 0u);
    if (fails) {
        fprintf(stderr, "t40-completion: %d failure(s)\n", fails);
        return 1;
    }
    printf("t40-completion: OK\n");
    return 0;
}
