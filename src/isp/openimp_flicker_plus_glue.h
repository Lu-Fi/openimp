/* oimp_flicker_plus option B glue (openimp #1337, OIMP Plus, beyond vendor, default off), T10 / T20 / T30 only.
 * Included by isp_tseries.c.  The core is openimp_flicker_plus.h (host-tested); this file samples a captured frame, feeds
 * the core and, in AUTO mode, drives IMP_ISP_Tuning_SetAntiFlickerAttr.
 *
 *   OPENIMP_FLICKER_PLUS = 0 off (default) / 1 detect only (state file, syslog) / 2 AUTO (also sets the mains frequency)
 *   OPENIMP_FLICKER_PLUS_VTS       sensor total lines per frame (default 1.042 x the largest channel height)
 *   OPENIMP_FLICKER_PLUS_INTERVAL  ms between two analysed frames (default 1000)
 *   OPENIMP_FLICKER_PLUS_HOLD      s the grid stays on after the last raised flag in AUTO (default 60)
 *   OPENIMP_FLICKER_PLUS_THR / _AMP detector thresholds in per mille (default 300 / 3)
 * State: /tmp/openimp_flicker_plus (decision, shares, amplitudes, counters), rewritten per analysed frame.
 * AUTO yields to the application: an explicit 50 / 60 Hz from the application fixes the setting (AUTO off); an explicit
 * DISABLE leaves it to AUTO. */
#if defined(PLATFORM_T20) || defined(PLATFORM_T30)
#include <syslog.h>
#include "openimp_flicker_plus.h"

#define OFP_CHN_MAX 4

/* weak: host test links of isp_tseries.c do not carry the DMA module */
extern int DMA_RmemFlushCache(void *virt_addr, uint32_t size, int dir) __attribute__((weak));

static struct {
	int mode;			/* -1 = env not read yet */
	struct ofp_cfg cfg;
	struct ofp_state st;
	double vts_env, hold_s;
	unsigned interval_ms;
	uint32_t w[OFP_CHN_MAX], h[OFP_CHN_MAX];
	uint64_t last_ms, latch_until_ms;
	int auto_set;			/* AUTO switched the grid on */
	int user_fixed;			/* the application set 50 / 60 Hz itself */
	int in_auto;			/* our own SetAntiFlickerAttr call */
	pthread_mutex_t lock;
} ofp = { .mode = -1, .lock = PTHREAD_MUTEX_INITIALIZER };

static double ofp_env(const char *name, double dflt)
{
	const char *v = getenv(name);

	return v && *v ? atof(v) : dflt;
}

static uint64_t ofp_now_ms(void)
{
	struct timespec ts;

	clock_gettime(CLOCK_MONOTONIC, &ts);
	return (uint64_t)ts.tv_sec * 1000u + (uint64_t)ts.tv_nsec / 1000000u;
}

static void ofp_state_file(void)
{
	FILE *f = fopen("/tmp/openimp_flicker_plus", "w");

	if (!f)
		return;
	fprintf(f, "mode=%d decision=%d analyses=%u skipped=%u raised50=%u raised60=%u share50=%.3f share60=%.3f amp50=%.4f amp60=%.4f auto_set=%d user_fixed=%d\n",
		ofp.mode, ofp.st.decision, ofp.st.analyses, ofp.st.skipped, ofp.st.raised50, ofp.st.raised60,
		ofp.st.share50, ofp.st.share60, ofp.st.amp50, ofp.st.amp60, ofp.auto_set, ofp.user_fixed);
	fclose(f);
}

static void ofp_auto_set(IMPISPAntiflickerAttr attr)
{
	ofp.in_auto = 1;
	(void)IMP_ISP_Tuning_SetAntiFlickerAttr(attr);
	ofp.in_auto = 0;
}

/* tap: every captured frame of every channel (kernel_interface.c, VBMKernelDequeue) */
void openimp_flicker_plus_frame(int chn, void *frame);
void openimp_flicker_plus_frame(int chn, void *frame)
{
	const IMPFrameInfo *f = frame;
	static float prof[OFP_MAX_ROWS];
	uint32_t w, h, x0, x1, y, x, best = 0, href = 0;
	uint64_t now;
	unsigned i;
	int lastd;
	double fps, vts, rows50, rows60;
	const volatile uint8_t *luma;

	if (__atomic_load_n(&ofp.mode, __ATOMIC_RELAXED) == 0 || !f || chn < 0 || chn >= OFP_CHN_MAX)
		return;
	pthread_mutex_lock(&ofp.lock);
	if (ofp.mode < 0) {
		ofp.mode = (int)ofp_env("OPENIMP_FLICKER_PLUS", 0);
		if (ofp.mode < 0 || ofp.mode > 2)
			ofp.mode = 0;
		ofp_cfg_default(&ofp.cfg);
		ofp.cfg.thr = (float)ofp_env("OPENIMP_FLICKER_PLUS_THR", 300) / 1000.0f;
		ofp.cfg.amp_min = (float)ofp_env("OPENIMP_FLICKER_PLUS_AMP", 3) / 1000.0f;
		ofp.vts_env = ofp_env("OPENIMP_FLICKER_PLUS_VTS", 0);
		ofp.hold_s = ofp_env("OPENIMP_FLICKER_PLUS_HOLD", 60);
		ofp.interval_ms = (unsigned)ofp_env("OPENIMP_FLICKER_PLUS_INTERVAL", 1000);
		if (ofp.mode)
			syslog(LOG_INFO, "libimp: oimp_flicker_plus mode %d (beyond vendor, option B)", ofp.mode);
	}
	if (ofp.mode == 0)
		goto out;
	ofp.w[chn] = f->width;
	ofp.h[chn] = f->height;
	/* the analysed channel: the smallest one with at least 64 rows; the reference height: the largest */
	for (i = 0; i < OFP_CHN_MAX; i++) {
		if (ofp.h[i] > href)
			href = ofp.h[i];
		if (ofp.h[i] >= 64 && (!best || ofp.w[i] * ofp.h[i] < ofp.w[best - 1] * ofp.h[best - 1]))
			best = i + 1;
	}
	if (best != (uint32_t)chn + 1)
		goto out;
	now = ofp_now_ms();
	if (ofp.last_ms && now - ofp.last_ms < ofp.interval_ms)
		goto out;
	w = f->width;
	h = f->height;
	if (!f->virAddr || h < 64 || h > OFP_MAX_ROWS || w < 64 || (f->size && f->size < w * h))
		goto out;
	ofp.last_ms = now;
	luma = (const volatile uint8_t *)(uintptr_t)f->virAddr;
	if (DMA_RmemFlushCache)
		(void)DMA_RmemFlushCache((void *)(uintptr_t)f->virAddr, w * h, 2);
	x0 = w / 8;
	x1 = w - w / 8;
	for (y = 0; y < h; y++) {
		uint32_t sum = 0, cnt = 0;

		for (x = x0; x < x1; x += 2, cnt++)
			sum += luma[(size_t)y * w + x];
		prof[y] = cnt ? (float)sum / (float)cnt : 0;
	}
	fps = tseries_sensor_fps_den ? (double)tseries_sensor_fps_num / tseries_sensor_fps_den : tseries_sensor_fps_num;
	if (fps < 1)
		fps = 25;
	vts = ofp.vts_env > 0 ? ofp.vts_env : 1.042 * href;
	/* flicker period in channel rows: lines per period x (channel rows / reference rows) */
	rows50 = fps * vts / 100.0 * ((double)h / href);
	rows60 = fps * vts / 120.0 * ((double)h / href);
	lastd = ofp.st.decision;
	(void)ofp_feed(&ofp.st, &ofp.cfg, prof, h, rows50, rows60);
	if (ofp.st.decision != lastd)
		syslog(LOG_INFO, "libimp: oimp_flicker_plus decision %d -> %d (share50 %.2f share60 %.2f amp50 %.4f amp60 %.4f)",
		       lastd, ofp.st.decision, ofp.st.share50, ofp.st.share60, ofp.st.amp50, ofp.st.amp60);
	if (ofp.mode == 2 && !ofp.user_fixed) {
		if (ofp.st.decision) {
			ofp.latch_until_ms = now + (uint64_t)(ofp.hold_s * 1000.0);
			if (!ofp.auto_set || lastd != ofp.st.decision) {
				ofp_auto_set(ofp.st.decision == 50 ? IMPISP_ANTIFLICKER_50HZ : IMPISP_ANTIFLICKER_60HZ);
				ofp.auto_set = 1;
			}
		} else if (ofp.auto_set && now >= ofp.latch_until_ms) {
			ofp_auto_set(IMPISP_ANTIFLICKER_DISABLE);
			ofp.auto_set = 0;
		}
	}
	ofp_state_file();
out:
	pthread_mutex_unlock(&ofp.lock);
}

/* the application's own SetAntiFlickerAttr: 50 / 60 Hz fixes the setting, DISABLE frees it for AUTO */
static void ofp_user_set(IMPISPAntiflickerAttr attr)
{
	if (ofp.in_auto)
		return;
	ofp.user_fixed = attr != IMPISP_ANTIFLICKER_DISABLE;
	ofp.auto_set = 0;
}
#else
#define ofp_user_set(a) ((void)(a))
#endif
