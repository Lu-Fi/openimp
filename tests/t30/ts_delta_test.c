#include "../../src/t30/t30_ts_delta.h"
#include <stdio.h>

int main(void)
{
    struct timespec a = {5, 999999000}, b = {6, 1000}, c = {6, 500000000}, d = {5, 100000000};

    if (t30_ts_delta_us(&a, &b) != 2u) { puts("FAIL second wrap"); return 1; }
    if (t30_ts_delta_us(&a, &c) != 500001u) { puts("FAIL half"); return 1; }
    if (t30_ts_delta_us(&d, &c) != 1400000u) { puts("FAIL same sec"); return 1; }
    if (t30_ts_delta_us(&c, &a) != 0u) { puts("FAIL negative clamp"); return 1; }
    puts("ts_delta ok");
    return 0;
}
