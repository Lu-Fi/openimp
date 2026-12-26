/*
 * #1739: the T40 custom AWB registration of src/t40/openimp_p1_algo.c against a fake driver.
 * Vendor libimp T40 1.3.1 IMP_ISP_SetAwbAlgoFunc_internal (0x87350): ioctl 0xc0045425 (0x876bc lui 0xc004 / addiu 21541)
 * with a request buffer {cookie 0x336ac, num, IMPISPAwbInitAttr} the driver fills, open(priv, init), then the worker
 * thread (impisp_algo_thread3) loops get 0xc0045423 / handle / set 0xc0045424; DisableSensor closes with 0xc0045426.
 * The vendor T40 libimp never issues the T23/T31 command 0xc00456e3 (no argument) - the T40 driver copies the
 * init attribute back, so a NULL argument fails with EFAULT (device: #1739).
 */
#define _GNU_SOURCE
#include <sys/ioctl.h>
#include <errno.h>
#include <stdio.h>
static int fake_ioctl(int fd, unsigned long cmd, void *arg);
#define ioctl(fd, cmd, arg) fake_ioctl(fd, cmd, arg)
#include <pthread.h>
static int no_thread;                   /* #2347: pthread_create fails */
static int t_create(pthread_t *t, const pthread_attr_t *a, void *(*f)(void *), void *p)
{
	return no_thread ? EAGAIN : pthread_create(t, a, f, p);
}
#define pthread_create t_create
#include "../../src/t40/openimp_p1_algo.c"
#undef pthread_create
#undef ioctl

static int fails;
#define CHECK(c, m) do { if (!(c)) { fails++; printf("FAIL %d: %s\n", __LINE__, m); } } while (0)

static volatile int opens, gets, sets, closes, other, cb_open, cb_close, cb_handle;
static volatile uint32_t open_init0, set_r, set_b;

static int fake_ioctl(int fd, unsigned long cmd, void *arg)
{
	uint32_t *w = arg;

	(void)fd;
	if (!w) {                       /* the driver copies to / from the argument: EFAULT */
		other++;
		errno = EFAULT;
		return -1;
	}
	switch (cmd) {
	case 0xc0045425U:               /* AWB open: the driver fills the init attribute */
		CHECK(w[0] == 0x336acU && w[1] == 0, "open request: cookie, num");
		w[2] = 0x5a5a1739U;
		opens++;
		return 0;
	case 0xc0045423U:               /* get: three statistics records, then the library is closed */
		CHECK(w[0] == 0x336acU && w[1] == 0, "get request header");
		if (++gets > 3) { errno = EINVAL; return -1; }
		return 0;
	case 0xc0045424U:
		CHECK(w[0] == 0x336acU && w[1] == 0, "set request header");
		set_r = w[3]; set_b = w[4];
		sets++;
		return 0;
	case 0xc0045426U:
		CHECK(w[0] == 0x336acU && w[1] == 0, "close request: cookie, num");
		closes++;
		return 0;
	default:                        /* e.g. 0xc00456e3: not a T40 libimp command */
		other++;
		errno = ENOTTY;
		return -1;
	}
}

static int awb_open(void *p, IMPISPAwbInitAttr *i) { (void)p; cb_open++; open_init0 = i->w[0]; return 0; }
static void awb_close(void *p) { (void)p; cb_close++; }
static void awb_handle(void *p, const IMPISPAwbInfo *i, IMPISPAwbAttr *a) { (void)p; (void)i; cb_handle++; a->change = 1; a->r_gain = 300; a->b_gain = 400; }

int main(void)
{
	IMPISPAwbAlgoFunc f = { NULL, awb_open, awb_close, awb_handle, NULL };
	int i;

	unsetenv("OPENIMP_ISP_ALGO_FUNC");
	CHECK(IMP_ISP_SetAwbAlgoFunc(IMPVI_MAIN, &f) == 0, "SetAwbAlgoFunc only records (vendor 0x872c8)");
	CHECK(opens == 0 && other == 0, "no ioctl before EnableSensor");
	OpenIMP_P1_AlgoStart(3, 0);
	CHECK(opens == 1 && other == 0, "EnableSensor: one AWB open 0xc0045425 with a request buffer (never 0xc00456e3 / NULL)");
	CHECK(cb_open == 1 && open_init0 == 0x5a5a1739U, "open(priv, init) gets the init attribute the driver filled");
	CHECK(algo[0].awb_running == 1, "worker started");
	for (i = 0; i < 200 && !algo[0].awb_done; i++)
		usleep(10000);
	CHECK(gets == 4 && cb_handle == 3 && sets == 3 && set_r == 300 && set_b == 400, "worker: get / handle / set per record, ends on EINVAL");
	OpenIMP_P1_AlgoStop(3, 0);
	CHECK(closes == 1 && cb_close == 1 && algo[0].awb_flag == 0 && algo[0].awb_running == 0, "DisableSensor: one close 0xc0045426, close(priv), record gone");
	CHECK(other == 0, "no other ioctl");

	/* #2347: no worker thread: the driver must not wait for a library that never answers */
	opens = closes = cb_open = cb_close = 0;
	no_thread = 1;
	CHECK(IMP_ISP_SetAwbAlgoFunc(IMPVI_MAIN, &f) == 0, "record again");
	OpenIMP_P1_AlgoStart(3, 0);
	CHECK(opens == 1 && closes == 1 && cb_open == 1 && cb_close == 1 && algo[0].awb_running == 0, "no thread: closed again");
	OpenIMP_P1_AlgoStop(3, 0);
	CHECK(closes == 1 && cb_close == 1, "no second close");
	printf(fails ? "t40-algo1739-test: %d FAIL\n" : "t40-algo1739-test: ok\n", fails);
	return fails != 0;
}
