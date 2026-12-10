/* SPDX-License-Identifier: GPL-2.0-or-later */
/*
 * oimp_flicker_plus, userspace option B (openimp #1337, OIMP Plus, beyond vendor, default off): mains-flicker detection
 * for the Apical SoCs (T10 / T20 / T30), where the ISP delivers no per-zone luma and the kernel route is not possible
 * (decision 2026-12-05).  Pure core, no I/O: host-tested (tests/flicker_plus/flicker_plus_host.c).
 *
 * Input: the row-mean luma profile of a small channel (one value per row), sampled about once a second.  A rolling-shutter
 * sensor under a 100 / 120 Hz light shows horizontal bands: with the exposure not a multiple of the mains period the
 * bands drift from sample to sample.  The difference of two profiles taken `span` apart removes the static scene (and
 * standing bands, as the vendor T41 detector cannot see them either); what is left is the drifting band pattern plus
 * noise and moving objects.  Per hypothesis (50 Hz = flicker at 100 Hz, 60 Hz = 120 Hz; the period in rows comes from the
 * line rate) a sinusoid of that period is fitted next to a cubic baseline; the explained share of the variance and the
 * amplitude (relative to the mean luma) give the raw flag.  A raw flag at the same mains frequency in `need` of the last
 * `span_n` analyses raises the decision (50 or 60); it falls after the same number of clean analyses.
 */
#ifndef OPENIMP_FLICKER_PLUS_H
#define OPENIMP_FLICKER_PLUS_H
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

#define OFP_MAX_ROWS	1280
#define OFP_HIST_N	8

struct ofp_cfg {
	float thr;		/* explained share of the difference variance, default 0.30 */
	float amp_min;		/* band amplitude / mean luma, default 0.003 */
	float margin;		/* winner share over the other hypothesis, default 1.25 */
	unsigned need;		/* raw flags in the last span_n analyses, default 3 */
	unsigned span_n;	/* analyses looked at (<= OFP_HIST_N), default 5 */
};

struct ofp_state {
	float prev[OFP_MAX_ROWS];
	unsigned prev_n;
	int have_prev;
	uint32_t h50, h60;	/* raw flag history, bit 0 = newest */
	float share50, share60, amp50, amp60;	/* last analysis */
	unsigned analyses, raised50, raised60, skipped;
	int decision;		/* 0 none, 50, 60 */
};

static inline void ofp_cfg_default(struct ofp_cfg *c)
{
	c->thr = 0.30f;
	c->amp_min = 0.003f;
	c->margin = 1.25f;
	c->need = 3;
	c->span_n = 5;
}

/* no libm: the library and the host test links of isp_tseries.c carry no -lm */
static inline double ofp_sqrt(double x)
{
	double r;
	int i;

	if (x <= 0)
		return 0;
	r = x > 1 ? x : 1;
	for (i = 0; i < 60; i++)
		r = 0.5 * (r + x / r);
	return r;
}

static inline double ofp_fabs(double x)
{
	return x < 0 ? -x : x;
}

/* sin / cos of an angle in [-pi, pi] (Taylor, error < 1e-12) */
static inline void ofp_sincos(double w, double *s, double *c)
{
	double w2 = w * w, t = w, sum = w;
	int k;

	for (k = 1; k < 10; k++) {
		t *= -w2 / ((2 * k) * (2 * k + 1));
		sum += t;
	}
	*s = sum;
	t = 1;
	sum = 1;
	for (k = 1; k < 10; k++) {
		t *= -w2 / ((2 * k - 1) * (2 * k));
		sum += t;
	}
	*c = sum;
}

/* orthonormal cubic baseline: Gram-Schmidt on 1, t, t^2, t^3 (t in [-1, 1]) */
static inline void ofp_basis(double q[4][OFP_MAX_ROWS], unsigned n)
{
	unsigned i, k, j;

	for (k = 0; k < 4; k++) {
		double nn = 0;

		for (i = 0; i < n; i++) {
			double t = n > 1 ? 2.0 * i / (n - 1) - 1.0 : 0.0, v = 1.0;

			for (j = 0; j < k; j++)
				v *= t;
			q[k][i] = v;
		}
		for (j = 0; j < k; j++) {
			double dot = 0;

			for (i = 0; i < n; i++)
				dot += q[k][i] * q[j][i];
			for (i = 0; i < n; i++)
				q[k][i] -= dot * q[j][i];
		}
		for (i = 0; i < n; i++)
			nn += q[k][i] * q[k][i];
		nn = ofp_sqrt(nn);
		for (i = 0; i < n; i++)
			q[k][i] = nn > 1e-12 ? q[k][i] / nn : 0;
	}
}

/* share of the baseline-free variance of r0 (y minus cubic) explained by a sinusoid of period p rows; amp out */
static inline double ofp_fit(double q[4][OFP_MAX_ROWS], const double *r0, double ss0, unsigned n, double p, double *amp)
{
	static double c[OFP_MAX_ROWS], s[OFP_MAX_ROWS];
	double nc = 0, ns = 0, dot, e = 0;
	unsigned i, k;

	*amp = 0;
	if (p < 4.0 || p > 2.0 * n || ss0 <= 0)
		return 0;
	{
		/* angle per row w = 2 pi / p, reduced to [-pi, pi]; rotation recurrence over the rows */
		double w = 6.283185307179586 / p, sw, cw, cc = 1, ss = 0;

		ofp_sincos(w > 3.141592653589793 ? w - 6.283185307179586 : w, &sw, &cw);
		for (i = 0; i < n; i++) {
			double nc = cc * cw - ss * sw;

			c[i] = cc;
			s[i] = ss;
			ss = ss * cw + cc * sw;
			cc = nc;
		}
	}
	for (k = 0; k < 4; k++) {
		double dc = 0, ds = 0;

		for (i = 0; i < n; i++) {
			dc += c[i] * q[k][i];
			ds += s[i] * q[k][i];
		}
		for (i = 0; i < n; i++) {
			c[i] -= dc * q[k][i];
			s[i] -= ds * q[k][i];
		}
	}
	for (i = 0; i < n; i++)
		nc += c[i] * c[i];
	nc = ofp_sqrt(nc);
	if (nc < 1e-6)
		return 0;
	for (i = 0; i < n; i++)
		c[i] /= nc;
	dot = 0;
	for (i = 0; i < n; i++)
		dot += s[i] * c[i];
	for (i = 0; i < n; i++)
		s[i] -= dot * c[i];
	for (i = 0; i < n; i++)
		ns += s[i] * s[i];
	ns = ofp_sqrt(ns);
	if (ns < 1e-6)
		return 0;
	for (i = 0; i < n; i++)
		s[i] /= ns;
	{
		double a = 0, b = 0;

		for (i = 0; i < n; i++) {
			a += r0[i] * c[i];
			b += r0[i] * s[i];
		}
		e = a * a + b * b;
	}
	*amp = ofp_sqrt(2.0 * e / n);
	return e / ss0;
}

static inline int ofp_cmp(const void *a, const void *b)
{
	double x = *(const double *)a, y = *(const double *)b;

	return x < y ? -1 : x > y;
}

/* moving objects: clamp the difference to +-max(5 x 1.4826 MAD, 6 % of the mean luma) so a block does not drown the band */
static inline void ofp_clamp(double *y, unsigned n, double mean)
{
	static double t[OFP_MAX_ROWS];
	double med, mad, lim;
	unsigned i;

	memcpy(t, y, n * sizeof(double));
	qsort(t, n, sizeof(double), ofp_cmp);
	med = t[n / 2];
	for (i = 0; i < n; i++)
		t[i] = ofp_fabs(y[i] - med);
	qsort(t, n, sizeof(double), ofp_cmp);
	mad = t[n / 2];
	lim = 5.0 * 1.4826 * mad;
	if (lim < 0.06 * mean)
		lim = 0.06 * mean;
	for (i = 0; i < n; i++) {
		double v = y[i] - med;

		y[i] = v > lim ? lim : v < -lim ? -lim : v;
	}
}

static inline unsigned ofp_pop(uint32_t v, unsigned n)
{
	unsigned c = 0;

	v &= n >= 32 ? 0xffffffffu : ((1u << n) - 1u);
	while (v) {
		c += v & 1u;
		v >>= 1;
	}
	return c;
}

/*
 * One analysis.  prof: n row means (any positive unit); rows50 / rows60: period of the 100 / 120 Hz flicker in rows.
 * Returns the decision after this sample (0 none, 50, 60).  The first sample, a size change or a flat / dark profile
 * only prime or skip.
 */
static inline int ofp_feed(struct ofp_state *s, const struct ofp_cfg *cfg, const float *prof, unsigned n, double rows50,
			   double rows60)
{
	static double q[4][OFP_MAX_ROWS], y[OFP_MAX_ROWS], r0[OFP_MAX_ROWS];
	double mean = 0, ss0 = 0, sh50, sh60, am50, am60;
	unsigned i, k, span = cfg->span_n > OFP_HIST_N ? OFP_HIST_N : cfg->span_n ? cfg->span_n : 1;
	int f50, f60;

	if (!prof || n < 32 || n > OFP_MAX_ROWS)
		return s->decision;
	if (!s->have_prev || s->prev_n != n) {
		memcpy(s->prev, prof, n * sizeof(float));
		s->prev_n = n;
		s->have_prev = 1;
		return s->decision;
	}
	for (i = 0; i < n; i++) {
		y[i] = (double)prof[i] - (double)s->prev[i];
		mean += prof[i];
	}
	mean /= n;
	memcpy(s->prev, prof, n * sizeof(float));
	if (mean < 4.0) {		/* dark: no band to see */
		s->skipped++;
		return s->decision;
	}
	ofp_clamp(y, n, mean);
	ofp_basis(q, n);
	for (i = 0; i < n; i++)
		r0[i] = y[i];
	for (k = 0; k < 4; k++) {
		double dot = 0;

		for (i = 0; i < n; i++)
			dot += y[i] * q[k][i];
		for (i = 0; i < n; i++)
			r0[i] -= dot * q[k][i];
	}
	for (i = 0; i < n; i++)
		ss0 += r0[i] * r0[i];
	sh50 = ofp_fit(q, r0, ss0, n, rows50, &am50);
	sh60 = ofp_fit(q, r0, ss0, n, rows60, &am60);
	s->share50 = sh50;
	s->share60 = sh60;
	s->amp50 = am50 / mean;
	s->amp60 = am60 / mean;
	s->analyses++;
	f50 = sh50 >= cfg->thr && s->amp50 >= cfg->amp_min && sh50 >= cfg->margin * sh60;
	f60 = sh60 >= cfg->thr && s->amp60 >= cfg->amp_min && sh60 >= cfg->margin * sh50;
	s->h50 = (s->h50 << 1) | (unsigned)f50;
	s->h60 = (s->h60 << 1) | (unsigned)f60;
	{
		unsigned c50 = ofp_pop(s->h50, span), c60 = ofp_pop(s->h60, span);
		int d = s->decision;

		if (c50 >= cfg->need && c50 >= c60)
			d = 50;
		else if (c60 >= cfg->need)
			d = 60;
		else if (c50 == 0 && c60 == 0)
			d = 0;
		if (d == 50 && s->decision != 50)
			s->raised50++;
		if (d == 60 && s->decision != 60)
			s->raised60++;
		s->decision = d;
	}
	return s->decision;
}
#endif
