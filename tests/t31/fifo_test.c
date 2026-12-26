/* #2345 (review S-17): src/fifo.c, the frame / stream queues of the codec:
 * order, capacity, timed waits on the monotonic clock, small values, and a
 * queue whose Init failed. */
#include <pthread.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <time.h>

int Fifo_SizeOf(void);
void Fifo_Init(void *fifo, int size);
void Fifo_Deinit(void *fifo);
int Fifo_Queue(void *fifo, void *item, int timeout_ms);
void *Fifo_Dequeue(void *fifo, int timeout_ms);

static int fails;
#define CHECK(c, what) do { if (!(c)) { fails++; printf("FAIL %d: %s\n", __LINE__, what); } } while (0)

static int wall_back;
int __real_clock_gettime(clockid_t id, struct timespec *t);
int __wrap_clock_gettime(clockid_t id, struct timespec *t)
{
    int rc = __real_clock_gettime(id, t);

    if (id == CLOCK_REALTIME)
        t->tv_sec -= wall_back;
    return rc;
}

static long ms(void)
{
    struct timespec t;

    __real_clock_gettime(CLOCK_MONOTONIC, &t);
    return t.tv_sec * 1000L + t.tv_nsec / 1000000L;
}

static void *consumer(void *f)
{
    intptr_t i, bad = 0;

    for (i = 1; i <= 20000; i++)
        bad += Fifo_Dequeue(f, 5000) != (void *)(0x100000 + i);
    return (void *)bad;
}

int main(void)
{
    void *f = calloc(1, (size_t)Fifo_SizeOf()), *bad;
    void *none = calloc(1, (size_t)Fifo_SizeOf());
    pthread_t th;
    intptr_t i;
    long t0;

    Fifo_Init(f, 2);
    CHECK(Fifo_Dequeue(f, 0) == NULL, "empty");
    CHECK(Fifo_Queue(f, (void *)0x1234, 0) == 1, "queue 1");
    CHECK(Fifo_Queue(f, (void *)0x200000, 0) == 1, "queue 2");
    CHECK(Fifo_Queue(f, (void *)0x300000, 0) == 0, "full");
    wall_back = 3600;       /* the wall clock steps while a call waits */
    t0 = ms();
    CHECK(Fifo_Queue(f, (void *)0x300000, 50) == 0, "full, timed");
    CHECK(ms() - t0 >= 45, "timed Queue ended by the wall clock");
    CHECK(Fifo_Dequeue(f, 0) == (void *)0x1234, "small value lost");
    CHECK(Fifo_Dequeue(f, 0) == (void *)0x200000, "order");
    t0 = ms();
    CHECK(Fifo_Dequeue(f, 50) == NULL, "empty, timed");
    CHECK(ms() - t0 >= 45, "timed Dequeue ended by the wall clock");
    wall_back = 0;

    pthread_create(&th, NULL, consumer, f);
    for (i = 1; i <= 20000; i++)
        CHECK(Fifo_Queue(f, (void *)(0x100000 + i), -1) == 1, "blocking queue");
    pthread_join(th, &bad);
    CHECK(bad == NULL, "20000 items in order");
    Fifo_Deinit(f);
    Fifo_Init(none, 0);     /* refused */
    CHECK(Fifo_Queue(none, f, 0) == 0 && Fifo_Dequeue(none, 0) == NULL, "Init failed");
    free(f);
    free(none);
    printf("fifo: %s\n", fails ? "FAIL" : "PASS");
    return fails != 0;
}
