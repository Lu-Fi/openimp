/* #2370 (review E1b-56): the 32-bit power of the vendor Newton loop in
 * refine_ratio can cycle forever (16934 -> 16405 -> 15892 -> 17479); the
 * capped loop ends and keeps an in-bound ratio.  Old code: SIGALRM. */
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <unistd.h>

#include "t40/t31_al_rc.c"

static void on_alarm(int sig)
{
    (void)sig;
    fputs("FAIL: refine_ratio did not end (Newton cycle)\n", stderr);
    _exit(1);
}

int main(void)
{
    uint32_t r;

    signal(SIGALRM, on_alarm);
    alarm(5);
    r = refine_ratio(3756394u, 10u, 7804u, 42u, 19843u, 11180, 20000);
    alarm(0);
    if (r <= 11180u || r >= 20000u) {
        fprintf(stderr, "FAIL: capped ratio %u out of (11180, 20000)\n", r);
        return 1;
    }
    /* a terminating input keeps its vendor result (Newton steps < cap) */
    r = refine_ratio(500000u, 30u, 250000u, 34u, 15000u, 11180, 20000);
    if (r < 11180u || r > 20000u) {
        fprintf(stderr, "FAIL: ratio %u\n", r);
        return 1;
    }
    printf("al_rc newton cap: OK (%u)\n", r);
    return 0;
}
