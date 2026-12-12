/* oimp_flicker_plus option B core (openimp #1337, #1200): synthetic row profiles with drifting 100 / 120 Hz bands.
 * Detection per mains frequency, no false raise on texture / noise / moving objects, amplitude floor, size change. */
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include "../../src/isp/openimp_flicker_plus.h"

static uint32_t rs = 0x1337abcu;
static uint32_t rnd(void) { rs ^= rs << 13; rs ^= rs >> 17; rs ^= rs << 5; return rs; }
static double urand(void) { return (rnd() >> 8) / 16777216.0; }
static double nrand(void) { double s = 0; int i; for (i = 0; i < 12; i++) s += urand(); return s - 6.0; }
static int fails;
#define CHECK(c, ...) do { if (!(c)) { if (fails++ < 10) { printf("FAIL %s:%d ", __FILE__, __LINE__); printf(__VA_ARGS__); printf("\n"); } } } while (0)

#define N 360
static float scene[N];

static void mk_scene(void)
{
	double v = 40 + 60 * urand();
	unsigned i;

	for (i = 0; i < N; i++) {
		v += 3.0 * nrand();
		if (rnd() % 50 == 0)
			v += 40 * (urand() - 0.5);		/* an edge */
		if (v < 10) v = 10;
		if (v > 220) v = 220;
		scene[i] = (float)v;
	}
}

/* one sample: scene + band (period p rows, relative amplitude a, random phase) + noise + optional moving blob */
static void sample(float *out, double p, double a, int blob)
{
	double ph = 6.283185307179586 * urand(), mean = 0;
	unsigned i, b0 = rnd() % (N - 60);

	for (i = 0; i < N; i++)
		mean += scene[i];
	mean /= N;
	for (i = 0; i < N; i++) {
		double v = scene[i] + 0.4 * nrand();

		if (p > 0)
			v += a * mean * sin(6.283185307179586 * i / p + ph);
		if (blob && i >= b0 && i < b0 + 40)
			v += blob;
		out[i] = (float)v;
	}
}

/* one run of m samples; returns the final decision, *ever = a decision was raised at any time */
static int run(double band_hz, double a, int blob, unsigned m, int *ever, const struct ofp_cfg *cfg)
{
	struct ofp_state *s = calloc(1, sizeof(*s));
	double rows50 = 93.7, rows60 = rows50 * 100.0 / 120.0;
	double p = band_hz > 0 ? rows50 * 100.0 / (2 * band_hz) : 0;	/* flicker at twice the mains frequency */
	float prof[N];
	unsigned i;
	int d = 0;

	*ever = 0;
	mk_scene();
	for (i = 0; i < m; i++) {
		sample(prof, p, a, blob && (rnd() & 1) ? (rnd() & 1 ? 25 : -25) : 0);
		d = ofp_feed(s, cfg, prof, N, rows50, rows60);
		if (d)
			*ever = 1;
	}
	free(s);
	return d;
}

/*
 * #1200: physical band phase.  Frame k of a camera at fps under a light flickering at fl Hz has the band phase
 * fl x k / fps cycles, so a pair `span` frames apart sees a drift of frac(fl x span / fps).  Pairs one second apart
 * (span = fps, the #1337 glue) are blind at every whole frame rate; the picked span is not, unless fl / fps is whole.
 */
static void phys(float *out, double rows50, double fl, double fps, long k, double a)
{
	double p = rows50 * 100.0 / fl, mean = 0;
	unsigned i;

	for (i = 0; i < N; i++)
		mean += scene[i];
	mean /= N;
	for (i = 0; i < N; i++)
		out[i] = (float)(scene[i] + 0.4 * nrand() +
				 (fl > 0 ? a * mean * sin(6.283185307179586 * (i / p + fl * k / fps)) : 0));
}

/* 12 analyses of pairs; span 0 = one second (fps frames) between plain feeds, else prime + feed span frames later */
static int run_phys(double mains, double fps, unsigned span, const struct ofp_cfg *cfg)
{
	struct ofp_state *s = calloc(1, sizeof(*s));
	double rows50 = 93.7, rows60 = rows50 * 100.0 / 120.0;
	float prof[N];
	long k = 0;
	unsigned i;
	int d = 0;

	mk_scene();
	for (i = 0; i < 12; i++) {
		if (span) {
			phys(prof, rows50, 2 * mains, fps, k, 0.02);
			ofp_prime(s, prof, N);
			k += span;
		} else {
			k += (long)fps;
		}
		phys(prof, rows50, 2 * mains, fps, k, 0.02);
		d = ofp_feed(s, cfg, prof, N, rows50, rows60);
		k += (long)fps;
	}
	free(s);
	return d;
}

static void phys_checks(const struct ofp_cfg *cfg)
{
	static const double fpss[] = { 30, 25, 24, 20, 18, 15, 14, 12, 10, 29.97, 25.01 };
	unsigned a, m, n;

	for (a = 0; a < sizeof(fpss) / sizeof(fpss[0]); a++) {
		double fps = fpss[a], v50, v60;
		unsigned span = ofp_pick_span(fps, &v50, &v60);

		CHECK(span >= 1 && span <= ofp_span_max(fps), "fps %.2f: span %u", fps, span);
		CHECK((v50 == 0) == ofp_blind(100.0, fps) && (v60 == 0) == ofp_blind(120.0, fps), "fps %.2f: blind flags", fps);
		CHECK(v50 == 0 || v50 >= OFP_VIS_MIN, "fps %.2f: 50 Hz visibility %.2f", fps, v50);
		CHECK(v60 == 0 || v60 >= OFP_VIS_MIN, "fps %.2f: 60 Hz visibility %.2f", fps, v60);
		for (m = 50; m <= 60; m += 10) {
			int blind = m == 50 ? v50 == 0 : v60 == 0, ok = 0, wrong = 0, old = 0;

			for (n = 0; n < 40; n++) {
				int d = run_phys(m, fps, span, cfg);

				ok += d == (int)m;
				wrong += d && d != (int)m;
				old += run_phys(m, fps, 0, cfg) == (int)m;
			}
			if (blind)
				CHECK(ok == 0 && wrong == 0, "fps %.2f mains %u blind: %d raised, %d wrong", fps, m, ok, wrong);
			else if ((m == 50 ? v50 : v60) < 0.5)	/* nearly standing bands: at least the one-second pairs */
				CHECK(ok >= old - 2 && wrong == 0, "fps %.2f mains %u span %u: %d/40 vs %d, %d wrong", fps, m, span, ok, old, wrong);
			else
				CHECK(ok >= 39 && wrong == 0, "fps %.2f mains %u span %u: %d/40, %d wrong", fps, m, span, ok, wrong);
			if (fps == (double)(long)fps)	/* whole frame rates: one-second pairs are always blind */
				CHECK(old == 0, "fps %.0f mains %u: one-second pairs saw the band (%d)", fps, m, old);
			printf("fps %5.2f mains %u span %u vis %.2f: picked pairs %2d/40, one-second pairs %2d/40%s\n", fps, m,
			       span, m == 50 ? v50 : v60, ok, old, blind ? " (blind frame rate)" : "");
		}
	}
	{
		double v50;
		unsigned sp = ofp_pick_span(24, &v50, 0);

		CHECK(sp <= OFP_SPAN_SHORT && v50 >= OFP_VIS_GOOD, "24 fps: short span %u, visibility %.2f", sp, v50);
	}
	CHECK(ofp_blind(100.0, 25) && ofp_blind(120.0, 20) && !ofp_blind(100.0, 30), "blind table");
}

int main(void)
{
	struct ofp_cfg cfg;
	unsigned n, b;
	int ever;

	ofp_cfg_default(&cfg);
	{
		uint32_t keep = rs;

		phys_checks(&cfg);
		rs = keep;	/* the random-phase cases below keep their sequence */
	}
	/* b = 0: clean scene; b = 1: a +-25 luma moving block (40 rows) in half of the samples */
	for (b = 0; b < 2; b++) {
		int ok50 = 0, ok60 = 0, bad = 0, fpb = 0, low = 0;

		for (n = 0; n < 300; n++) {
			int d = run(50, 0.02, b, 12, &ever, &cfg);

			ok50 += d == 50;
			bad += d == 60;
			d = run(60, 0.02, b, 12, &ever, &cfg);
			ok60 += d == 60;
			bad += d == 50;
			run(0, 0, b, 30, &ever, &cfg);
			fpb += ever;
			run(50, 0.0008, b, 30, &ever, &cfg);
			low += ever;
		}
		printf("block %u: 50 Hz %d/300, 60 Hz %d/300 (12 samples), wrong frequency %d, raise without band %d/300, below the amplitude floor %d/300\n",
		       b, ok50, ok60, bad, fpb, low);
		CHECK(ok50 >= (b ? 200 : 295), "block %u: 50 Hz detection %d/300", b, ok50);
		CHECK(ok60 >= (b ? 200 : 295), "block %u: 60 Hz detection %d/300", b, ok60);
		CHECK(bad <= (b ? 20 : 0), "block %u: wrong frequency %d", b, bad);
		CHECK(fpb <= (b ? 12 : 0), "block %u: false raises %d/300", b, fpb);
		CHECK(low <= (b ? 12 : 0), "block %u: raises below the amplitude floor %d/300", b, low);
	}
	/* the decision falls after the band is gone */
	{
		struct ofp_state *s = calloc(1, sizeof(*s));
		float prof[N];
		double rows50 = 93.7, rows60 = rows50 * 100.0 / 120.0;
		unsigned i;
		int d = 0;

		mk_scene();
		for (i = 0; i < 12; i++) {
			sample(prof, rows50 / 1.0, 0.02, 0);
			d = ofp_feed(s, &cfg, prof, N, rows50, rows60);
		}
		CHECK(d == 50, "no raise before the fall test (%d)", d);
		for (i = 0; i < 12; i++) {
			sample(prof, 0, 0, 0);
			d = ofp_feed(s, &cfg, prof, N, rows50, rows60);
		}
		CHECK(d == 0, "decision did not fall (%d)", d);
		/* size change primes, a dark frame is skipped, bad input leaves the state */
		d = ofp_feed(s, &cfg, prof, N - 1, rows50, rows60);
		CHECK(d == 0 && s->prev_n == N - 1, "size change");
		CHECK(ofp_feed(s, &cfg, 0, N, rows50, rows60) == 0, "NULL profile");
		free(s);
	}
	if (fails) {
		printf("flicker_plus_host: %d FAIL\n", fails);
		return 1;
	}
	printf("flicker_plus_host: PASS\n");
	return 0;
}
