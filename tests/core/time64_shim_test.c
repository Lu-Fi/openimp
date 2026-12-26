/* #2341 (review K-06): libimp exports __sem_timedwait_time64 for a libc without it.  On a libc that has one (a second
 * library behind the shim here, -DLIBC_PART) that one must run, not the 1 ms poll of the shim. */
#include <semaphore.h>
#include <stdio.h>
#include <time.h>

#if defined(LIBC_PART)
int libc_calls;
int __sem_timedwait_time64(sem_t *sem, const struct timespec *t);
int __sem_timedwait_time64(sem_t *sem, const struct timespec *t)
{
    (void)sem; (void)t;
    return ++libc_calls;
}
#else
extern int libc_calls;
int __sem_timedwait_time64(sem_t *sem, const struct timespec *t);
int main(void)
{
    struct timespec past = { 1, 0 };
    sem_t sem;
    int i, rc = 0;

    sem_init(&sem, 0, 0);
    for (i = 0; i < 3; i++)
        rc = __sem_timedwait_time64(&sem, &past);
    if (libc_calls != 3 || rc != 3) {
        printf("time64_shim: FAIL the poll of the shim ran, the libc has its own function (%d calls, rc %d)\n",
               libc_calls, rc);
        return 1;
    }
    printf("time64_shim: ok (sem_timedwait of the libc)\n");
    return 0;
}
#endif
