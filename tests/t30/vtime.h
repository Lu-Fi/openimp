/* vtime.h - threads of a host test on a virtual clock, see vtime.c (#2557) */
#ifndef TESTS_T30_VTIME_H
#define TESTS_T30_VTIME_H
#include <stdint.h>

/* order of the threads: 0 = switch only when a thread blocks; else more, repeatable switches. Before the first thread. */
void vtime_seed(uint32_t seed);
#endif
