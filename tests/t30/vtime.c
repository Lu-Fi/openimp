/*
 * vtime.c - threads of a host test on a virtual clock (#2557).
 *
 * Link with @vtime.opt: the pthread, sleep and clock calls of the test and of the library under test come here.
 *  - One thread runs at a time; it runs until it blocks, sleeps or ends.
 *  - The clock moves only when no thread can run, straight to the next deadline. Code costs no time.
 *  - A mutex is as unfair as glibc's: unlock makes the first waiter runnable, but the running thread can take the mutex
 *    again before it.
 *  - No thread can run and none has a deadline: deadlock, reported, exit 3.
 * The result depends on the code and on the seed only, never on the host load. Seed 0: no extra switches; any other seed
 * adds repeatable switches at lock and unlock calls, so each seed is another order of the threads.
 */
#define _GNU_SOURCE
#include <errno.h>
#include <pthread.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <time.h>
#include <unistd.h>
#include "vtime.h"

#define MAX_THREADS 64
#define NO_DEADLINE UINT64_MAX
#define BASE_NS     1000000000000ull    /* both clocks start at 1000 s */

enum { UNUSED, READY, BLOCKED, DONE };
typedef struct {
	int state;
	const void *on;         /* mutex, condition or thread it waits for; NULL: sleep */
	uint64_t deadline, order;
	int timed_out;
	pthread_cond_t run;     /* real */
	pthread_t tid;
	void *(*fn)(void *);
	void *arg, *ret;
} Thread;

/* our view of a mutex; all zero = PTHREAD_MUTEX_INITIALIZER = free */
typedef struct { int owner; } Mutex;
_Static_assert(sizeof(Mutex) <= sizeof(pthread_mutex_t), "mutex storage");

int __real_pthread_mutex_lock(pthread_mutex_t *m);
int __real_pthread_mutex_unlock(pthread_mutex_t *m);
int __real_pthread_cond_init(pthread_cond_t *c, const pthread_condattr_t *a);
int __real_pthread_cond_wait(pthread_cond_t *c, pthread_mutex_t *m);
int __real_pthread_cond_signal(pthread_cond_t *c);
int __real_pthread_create(pthread_t *t, const pthread_attr_t *a, void *(*fn)(void *), void *arg);
int __real_pthread_join(pthread_t t, void **ret);

static pthread_mutex_t big = PTHREAD_MUTEX_INITIALIZER;     /* real; held by the running thread */
static Thread threads[MAX_THREADS] = { { .state = READY, .run = PTHREAD_COND_INITIALIZER } };
static int nthreads = 1, current, started;
static uint64_t now_ns = BASE_NS, order;
static uint32_t rng;
static __thread int self;

static void start(void)
{
	if (!started) {         /* the first call comes from main */
		started = 1;
		__real_pthread_mutex_lock(&big);
	}
}

void vtime_seed(uint32_t seed) { rng = seed; }

static void make_ready(Thread *t, int timed_out)
{
	t->state = READY;
	t->timed_out = timed_out;
	t->order = ++order;
}

static int pick(void)
{
	int i, best;

	for (;;) {
		best = -1;
		for (i = 0; i < nthreads; i++)
			if (threads[i].state == READY && (best < 0 || threads[i].order < threads[best].order))
				best = i;
		if (best >= 0)
			return best;
		for (i = 0; i < nthreads; i++)
			if (threads[i].state == BLOCKED && threads[i].deadline != NO_DEADLINE &&
			    (best < 0 || threads[i].deadline < threads[best].deadline ||
			     (threads[i].deadline == threads[best].deadline && threads[i].order < threads[best].order)))
				best = i;
		if (best < 0) {
			fprintf(stderr, "vtime: DEADLOCK at %llu ms:", (unsigned long long)((now_ns - BASE_NS) / 1000000u));
			for (i = 0; i < nthreads; i++)
				if (threads[i].state == BLOCKED)
					fprintf(stderr, " thread %d waits for %p;", i, threads[i].on);
			fprintf(stderr, "\n");
			_exit(3);
		}
		if (threads[best].deadline > now_ns)
			now_ns = threads[best].deadline;
		make_ready(&threads[best], 1);
	}
}

/* hand over to the next thread; returns when this one is picked again (never for a thread that is done) */
static void reschedule(void)
{
	int me = self;

	current = pick();
	if (current == me)
		return;
	__real_pthread_cond_signal(&threads[current].run);
	if (threads[me].state == DONE)
		return;
	while (current != me)
		__real_pthread_cond_wait(&threads[me].run, &big);
}

static int block(const void *on, uint64_t deadline)
{
	Thread *t = &threads[self];

	t->state = BLOCKED;
	t->on = on;
	t->deadline = deadline;
	t->order = ++order;
	reschedule();
	return t->timed_out;
}

static int wake(const void *on, int all)
{
	int i, best, n = 0;

	do {
		best = -1;
		for (i = 0; i < nthreads; i++)
			if (threads[i].state == BLOCKED && threads[i].on == on &&
			    (best < 0 || threads[i].order < threads[best].order))
				best = i;
		if (best >= 0) {
			make_ready(&threads[best], 0);
			n++;
		}
	} while (all && best >= 0);
	return n;
}

/* a seeded run gives way at one of 64 lock or unlock calls: often enough for many orders (thousands of calls per run), rare
 * enough that a thread mostly runs on after an unlock, as on a real CPU; at one of 4 the barging of a plain mutex hides */
static void maybe_switch(void)
{
	if (!rng)
		return;
	rng ^= rng << 13;
	rng ^= rng >> 17;
	rng ^= rng << 5;
	if ((rng & 63u) == 0u) {
		make_ready(&threads[self], 0);
		reschedule();
	}
}

static void take(Mutex *m)
{
	if (m->owner == self + 1) {
		fprintf(stderr, "vtime: thread %d locks mutex %p twice\n", self, (void *)m);
		_exit(3);
	}
	while (m->owner)
		block(m, NO_DEADLINE);
	m->owner = self + 1;
}

static void give(Mutex *m)
{
	if (m->owner != self + 1) {
		fprintf(stderr, "vtime: thread %d unlocks mutex %p of thread %d\n", self, (void *)m, m->owner - 1);
		_exit(3);
	}
	m->owner = 0;
	wake(m, 0);
}

int __wrap_pthread_mutex_init(pthread_mutex_t *m, const pthread_mutexattr_t *a)
{
	(void)a;
	memset(m, 0, sizeof(*m));
	return 0;
}
int __wrap_pthread_mutex_destroy(pthread_mutex_t *m) { (void)m; return 0; }

int __wrap_pthread_mutex_lock(pthread_mutex_t *m)
{
	start();
	maybe_switch();
	take((Mutex *)m);
	return 0;
}

int __wrap_pthread_mutex_trylock(pthread_mutex_t *m)
{
	start();
	maybe_switch();
	if (((Mutex *)m)->owner)
		return EBUSY;
	take((Mutex *)m);
	return 0;
}

int __wrap_pthread_mutex_unlock(pthread_mutex_t *m)
{
	start();
	give((Mutex *)m);
	maybe_switch();
	return 0;
}

int __wrap_pthread_cond_init(pthread_cond_t *c, const pthread_condattr_t *a) { (void)c; (void)a; return 0; }
int __wrap_pthread_cond_destroy(pthread_cond_t *c) { (void)c; return 0; }
int __wrap_pthread_cond_signal(pthread_cond_t *c) { start(); wake(c, 0); return 0; }
int __wrap_pthread_cond_broadcast(pthread_cond_t *c) { start(); wake(c, 1); return 0; }

int __wrap_pthread_cond_wait(pthread_cond_t *c, pthread_mutex_t *m)
{
	start();
	give((Mutex *)m);
	block(c, NO_DEADLINE);
	take((Mutex *)m);
	return 0;
}

int __wrap_pthread_cond_timedwait(pthread_cond_t *c, pthread_mutex_t *m, const struct timespec *ts)
{
	int late;

	start();
	give((Mutex *)m);
	late = block(c, (uint64_t)ts->tv_sec * 1000000000ull + (uint64_t)ts->tv_nsec);
	take((Mutex *)m);
	return late ? ETIMEDOUT : 0;
}

static void *trampoline(void *arg)
{
	Thread *t = arg;

	__real_pthread_mutex_lock(&big);
	self = (int)(t - threads);
	while (current != self)
		__real_pthread_cond_wait(&t->run, &big);
	t->ret = t->fn(t->arg);
	t->state = DONE;
	wake(t, 1);
	reschedule();
	__real_pthread_mutex_unlock(&big);
	return NULL;
}

/* the scheduling class of the attributes is ignored: the order of the threads is ours, and the host may refuse it */
int __wrap_pthread_create(pthread_t *tid, const pthread_attr_t *a, void *(*fn)(void *), void *arg)
{
	Thread *t = &threads[nthreads];
	int rc;

	(void)a;
	start();
	if (nthreads == MAX_THREADS)
		return EAGAIN;
	memset(t, 0, sizeof(*t));
	__real_pthread_cond_init(&t->run, NULL);
	t->fn = fn;
	t->arg = arg;
	rc = __real_pthread_create(&t->tid, NULL, trampoline, t);
	if (rc)
		return rc;
	nthreads++;
	make_ready(t, 0);
	*tid = t->tid;
	return 0;
}

int __wrap_pthread_join(pthread_t tid, void **ret)
{
	int i;

	start();
	for (i = 1; i < nthreads; i++)
		if (threads[i].state != UNUSED && pthread_equal(threads[i].tid, tid))
			break;
	if (i == nthreads)
		return ESRCH;
	while (threads[i].state != DONE)
		block(&threads[i], NO_DEADLINE);
	if (ret)
		*ret = threads[i].ret;
	/* not joined for real: the id stays unique in the table */
	return 0;
}

int __wrap_nanosleep(const struct timespec *req, struct timespec *rem)
{
	start();
	if (rem)
		rem->tv_sec = rem->tv_nsec = 0;
	block(NULL, now_ns + (uint64_t)req->tv_sec * 1000000000ull + (uint64_t)req->tv_nsec);
	return 0;
}

int __wrap_usleep(useconds_t us)
{
	start();
	block(NULL, now_ns + (uint64_t)us * 1000u);
	return 0;
}

int __wrap_clock_gettime(clockid_t id, struct timespec *ts)
{
	(void)id;
	ts->tv_sec = (time_t)(now_ns / 1000000000ull);
	ts->tv_nsec = (long)(now_ns % 1000000000ull);
	return 0;
}
