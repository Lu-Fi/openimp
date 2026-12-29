/* vtime_test - the virtual clock and scheduler of vtime.c (#2557): time, wake order, barging, deadlock report */
#define _GNU_SOURCE
#include <errno.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>
#include "vtime.h"

static int failures;
#define CHECK(c) do { if (!(c)) { failures++; fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #c); } } while (0)

static pthread_mutex_t a = PTHREAD_MUTEX_INITIALIZER, b = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t cond = PTHREAD_COND_INITIALIZER;
static int log_[8], nlog;

static long ms(void)
{
	struct timespec t;

	clock_gettime(CLOCK_MONOTONIC, &t);
	return t.tv_sec * 1000 + t.tv_nsec / 1000000;
}

static void *waiter(void *arg)
{
	pthread_mutex_lock(&a);
	log_[nlog++] = (int)(long)arg;
	pthread_mutex_unlock(&a);
	return arg;
}

static void *ba(void *arg)
{
	pthread_mutex_lock(&b);
	usleep(1000);
	pthread_mutex_lock(&a);
	return arg;
}

static int deadlock(void)       /* a then b against b then a */
{
	pthread_t t;

	pthread_create(&t, NULL, ba, NULL);
	pthread_mutex_lock(&a);
	usleep(1000);
	pthread_mutex_lock(&b);
	return 0;
}

int main(void)
{
	pthread_t t[2];
	struct timespec ts;
	long t0;
	int status = 0;
	void *ret;
	pid_t pid = fork();

	if (pid == 0) {
		if (!freopen("/dev/null", "w", stderr))
			_exit(9);
		_exit(deadlock());
	}
	CHECK(pid > 0 && waitpid(pid, &status, 0) == pid && WIFEXITED(status) && WEXITSTATUS(status) == 3);

	t0 = ms();
	usleep(3000000);
	CHECK(ms() - t0 == 3000);
	pthread_mutex_lock(&a);
	clock_gettime(CLOCK_REALTIME, &ts);
	ts.tv_sec += 5;
	CHECK(pthread_cond_timedwait(&cond, &a, &ts) == ETIMEDOUT);
	CHECK(ms() - t0 == 8000);
	/* both wait for a; the holder unlocks and locks again: it barges in, then the waiters follow in order */
	pthread_create(&t[0], NULL, waiter, (void *)1L);
	pthread_create(&t[1], NULL, waiter, (void *)2L);
	usleep(1000);
	pthread_mutex_unlock(&a);
	pthread_mutex_lock(&a);
	log_[nlog++] = 9;
	pthread_mutex_unlock(&a);
	CHECK(pthread_join(t[0], &ret) == 0 && ret == (void *)1L);
	CHECK(pthread_join(t[1], &ret) == 0 && ret == (void *)2L);
	CHECK(nlog == 3 && log_[0] == 9 && log_[1] == 1 && log_[2] == 2);
	fprintf(stderr, "vtime_test: %s\n", failures ? "FAILED" : "ok");
	return failures ? 1 : 0;
}
