/* #2454: the real rmem ledger on a host arena (shared by tests/t40, t41). */
#include <syslog.h>
static void quiet_syslog(int p, const char *f, ...) { (void)p; (void)f; }
#define syslog quiet_syslog
#include "../../src/t40/openimp_p2_dma.c"
#undef syslog

#define ARENA (80U * 1024U * 1024U)
static unsigned char arena[ARENA] __attribute__((aligned(4096)));

void test_arena_init(void)
{
    p2_dma.mapping = arena;             /* -no-pie: below 4 GB */
    p2_dma.base = 0x06000000U;
    p2_dma.size = ARENA;
}
