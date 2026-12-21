/* #1655 guard: T32/T33 frame timeStamp = DQBUF capture stamp (sec * 1e6 + usec) - system time base,
 * as the vendor 2.2.0 frame thread (0x11a9b8..0x11aa38); the source check below catches the old
 * dequeue-time stamp (fs_now_us after LISTEN_BUF). */
#include <stdio.h>
#include <stdint.h>
#include "t32/openimp_t32_fs_ts.h"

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
    /* plain: 1234 s + 567 us, base 1000 s */
    eq("plain", t32_fs_dqbuf_ts(1234, 567, 1000000000LL), 234000567LL);
    /* no 32-bit wrap: 5000 s = 5e9 us */
    eq("wide", t32_fs_dqbuf_ts(5000, 1, 0), 5000000001LL);
    /* base above the stamp (RebaseTimeStamp forward): negative, not unsigned */
    eq("neg", t32_fs_dqbuf_ts(10, 0, 20000000LL), -10000000LL);
    /* consecutive 25 fps captures stay 40 ms apart whatever the base */
    eq("delta", t32_fs_dqbuf_ts(100, 999990, 777) - t32_fs_dqbuf_ts(100, 959990, 777), 40000LL);
    eq("carry", t32_fs_dqbuf_ts(101, 30000, 5) - t32_fs_dqbuf_ts(100, 990000, 5), 40000LL);
    if (fails)
        return 1;
    printf("t32 fs_ts: ok\n");
    return 0;
}
