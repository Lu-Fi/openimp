/* #1667 guard: T40 frame timeStamp = DQBUF capture stamp (sec * 1e6 + usec) - system time base,
 * as the vendor 1.3.1 get_frame (+0xfe0..0x1024); check_p1_ts.sh catches the old dequeue-time stamp. */
#include <stdio.h>
#include <stdint.h>
#include "t40/openimp_p1_ts.h"

static int fails;
static void eq(const char *n, int64_t got, int64_t want)
{
    if (got != want) {
        printf("FAIL %s: %lld != %lld\n", n, (long long)got, (long long)want);
        fails++;
    }
}

int main(void)
{
    eq("plain", p1_dqbuf_ts(100, 250000, 40000000), 100250000 - 40000000);
    eq("zero base", p1_dqbuf_ts(7, 1, 0), 7000001);
    /* 64-bit product: 5000 s of uptime overflows 32 bit */
    eq("wide", p1_dqbuf_ts(5000, 999999, 1000000), 5000999999LL - 1000000);
    /* vendor madd is signed and usec is sign-extended (sra 0x1f) */
    eq("signed sec", p1_dqbuf_ts(0xffffffffu, 0, 0), -1000000);
    eq("signed usec", p1_dqbuf_ts(1, 0xffffffffu, 0), 999999);
    eq("before base", p1_dqbuf_ts(1, 0, 2000000), -1000000);
    if (fails)
        return 1;
    printf("t40 p1_ts: ok\n");
    return 0;
}
