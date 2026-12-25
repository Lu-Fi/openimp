/* Frame rate num/den -> AL FrameRate/ClkRatio and back (p2_fps_ratio.h). */
#include <stdio.h>
#include <stdint.h>
#include "../../src/t40/p2_fps_ratio.h"

static int fails;

static void check(uint32_t num, uint32_t den, unsigned want_rate,
                  unsigned want_clk, uint32_t want_num, uint32_t want_den)
{
    uint16_t rate = 0, clk = 0;
    uint32_t rnum = 0, rden = 0;

    p2_fps_to_al(num, den, &rate, &clk);
    p2_fps_from_al(rate, clk, &rnum, &rden);
    if (rate != want_rate || clk != want_clk || rnum != want_num ||
        rden != want_den) {
        printf("FAIL %u/%u: rate %u clk %u back %u/%u (want %u %u %u/%u)\n",
               num, den, rate, clk, rnum, rden, want_rate, want_clk,
               want_num, want_den);
        fails++;
    }
}

int main(void)
{
    /* vendor bytes (c_reduce_fraction, num, den * 1000) */
    check(25, 1, 25, 1000, 25, 1);
    check(30, 1, 30, 1000, 30, 1);
    check(15, 2, 15, 2000, 15, 2);
    check(25000, 1000, 25, 1000, 25, 1);
    check(50, 2, 25, 1000, 25, 1);
    check(0, 0, 25, 1000, 25, 1);
    /* beyond vendor: reduced den > 65 */
    check(30000, 1001, 30, 1001, 30000, 1001);
    check(24000, 1001, 24, 1001, 24000, 1001);
    check(60000, 1001, 60, 1001, 60000, 1001);
    check(1, 100, 1, 65535, 200, 13107); /* clamped */
    printf("p2_fps_ratio: %s\n", fails ? "FAIL" : "ok");
    return fails != 0;
}
