/* #1084: a cancelled ticket waiter must not block the lock. */
#include <pthread.h>
#include <stdio.h>
#include <unistd.h>
#include "../../src/t40/p2_fair_lock.h"

static P2FairLock L = P2_FAIR_LOCK_INITIALIZER;
static volatile int got;

static void *waiter(void *a) { (void)a; p2_fair_lock(&L); got++; p2_fair_unlock(&L); pthread_testcancel(); return NULL; }

int main(void)
{
    pthread_t a, b;
    void *ra;
    p2_fair_lock(&L);                       /* holder */
    pthread_create(&a, NULL, waiter, NULL);
    usleep(100000);
    pthread_cancel(a);                      /* cancel while it waits */
    usleep(100000);
    pthread_create(&b, NULL, waiter, NULL);
    usleep(100000);
    p2_fair_unlock(&L);
    pthread_join(a, &ra);
    pthread_join(b, NULL);
    if (got != 2 || ra != PTHREAD_CANCELED) { printf("FAIL got=%d cancelled=%d\n", got, ra == PTHREAD_CANCELED); return 1; }
    printf("OK p2_fair_lock cancel: waiter served then cancelled, next ticket served\n");
    return 0;
}
