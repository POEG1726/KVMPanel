// SPDX-License-Identifier: GPL-2.0-only
/*
 * mvdr.c
 * Created on Dec 7, 2026
 * Author: @POEG1726
 *
 * Presence-weighted noise covariance and MVDR weights with diagonal loading
 * and a white-noise-gain floor of -10 dB. With the reference layout the Core
 * back mic is one more slot below 2 kHz: the distortionless constraint keeps
 * the speech it also hears, so it only helps to cancel the GPU.
 */

#include "internal.h"

#if MICARRAY_FLOAT
#define RN_ALPHA 0.1f /* 1 - e^(-hop / 0.15 s): fan harmonics drift */
#define LOADING 1e-3f
#define MVDR_LOAD_STEPS 4 /* loading x1, x4, x16, x64 */
#define WNG_MAX_NORM 10.0f /* |w|^2 <= 10 */
#define REF_K 64 /* the reference mic joins below 2 kHz, where the board does not shadow it */

static unsigned slots(const struct geometry *g, unsigned k)
{
	return k < REF_K ? g->nmics : g->nkey;
}

static inline cf cmul(cf a, cf b)
{
	return (cf){ a.re * b.re - a.im * b.im, a.re * b.im + a.im * b.re };
}

/* a * conj(b) */
static inline cf cmulc(cf a, cf b)
{
	return (cf){ a.re * b.re + a.im * b.im, a.im * b.re - a.re * b.im };
}

void mvdr_reset(struct mvdr *v, const struct geometry *g, const cf d[NBINS][MICARRAY_CHANNELS])
{
	for (unsigned k = 0; k < NBINS; k++) {
		const unsigned n = slots(g, k);
		const float inv = 1.0f / (float)n;
		for (unsigned i = 0; i < MICARRAY_CHANNELS; i++) {
			for (unsigned j = 0; j < MICARRAY_CHANNELS; j++)
				v->rn[k][i][j] = (cf){ 0, 0 };
			v->w[k][i] = i < n ? (cf){ d[k][i].re * inv, d[k][i].im * inv } : (cf){ 0, 0 };
		}
	}
	v->frames = 0;
}

/* Solve (R + loading) x = d by Cholesky; returns 0 if R is not positive definite. */
static int solve(const cf r[MICARRAY_CHANNELS][MICARRAY_CHANNELS], unsigned n, float load, const cf *d, cf *x)
{
	cf l[MICARRAY_CHANNELS][MICARRAY_CHANNELS];
	float diag[MICARRAY_CHANNELS];
	for (unsigned i = 0; i < n; i++) {
		for (unsigned j = 0; j <= i; j++) {
			cf s = r[i][j];
			if (i == j)
				s.re += load;
			for (unsigned k = 0; k < j; k++) {
				const cf t = cmulc(l[i][k], l[j][k]);
				s.re -= t.re;
				s.im -= t.im;
			}
			if (i == j) {
				if (!(s.re > 0))
					return 0;
				diag[i] = ma_sqrtf(s.re);
				l[i][i] = (cf){ diag[i], 0 };
			} else {
				l[i][j] = (cf){ s.re / diag[j], s.im / diag[j] };
			}
		}
	}
	cf y[MICARRAY_CHANNELS];
	for (unsigned i = 0; i < n; i++) {
		cf s = d[i];
		for (unsigned k = 0; k < i; k++) {
			const cf t = cmul(l[i][k], y[k]);
			s.re -= t.re;
			s.im -= t.im;
		}
		y[i] = (cf){ s.re / diag[i], s.im / diag[i] };
	}
	for (unsigned i = n; i-- > 0;) {
		cf s = y[i];
		for (unsigned k = i + 1; k < n; k++) {
			const cf t = cmulc(x[k], l[k][i]); /* conj(L[k][i]) x[k] */
			s.re -= t.re;
			s.im -= t.im;
		}
		x[i] = (cf){ s.re / diag[i], s.im / diag[i] };
	}
	return 1;
}

void mvdr_update(struct mvdr *v, const struct geometry *g, const cf X[MICARRAY_CHANNELS][NBINS],
		 const float p[NBINS], const cf d[NBINS][MICARRAY_CHANNELS])
{
	v->frames++;
	for (unsigned k = 0; k < NBINS; k++) {
		const unsigned n = slots(g, k);
		const float inv = 1.0f / (float)n;
		/* The first frame seeds the covariance at full weight. */
		const float a = v->frames == 1 ? 1.0f : RN_ALPHA * (1 - p[k]);
		cf x[MICARRAY_CHANNELS];
		for (unsigned s = 0; s < n; s++)
			x[s] = X[g->mic[s]][k];
		float trace = 0;
		for (unsigned i = 0; i < n; i++) {
			for (unsigned j = 0; j < n; j++) {
				const cf o = cmulc(x[i], x[j]);
				cf *r = &v->rn[k][i][j];
				r->re += a * (o.re - r->re);
				r->im += a * (o.im - r->im);
			}
			trace += v->rn[k][i][i].re;
		}
		cf *w = v->w[k];
		const float base = LOADING * trace * inv + 1e-30f;
		int ok = 0;
		/* Raise the loading until |w|^2 <= WNG_MAX_NORM; mix towards
		 * delay-and-sum only if that still is not enough. */
		for (unsigned step = 0; step < MVDR_LOAD_STEPS && !ok; step++) {
			const float load = base * (float)(1u << (2 * step));
			cf sol[MICARRAY_CHANNELS];
			float den = 0;
			if (!solve(v->rn[k], n, load, d[k], sol))
				break;
			for (unsigned s = 0; s < n; s++)
				den += d[k][s].re * sol[s].re + d[k][s].im * sol[s].im; /* Re(d^H x) */
			if (!(den > 1e-30f))
				break;
			float norm = 0;
			for (unsigned s = 0; s < n; s++) {
				w[s] = (cf){ sol[s].re / den, sol[s].im / den };
				norm += w[s].re * w[s].re + w[s].im * w[s].im;
			}
			ok = norm <= WNG_MAX_NORM ? 1 : step + 1 == MVDR_LOAD_STEPS ? 2 : 0;
		}
		if (!ok) {
			for (unsigned s = 0; s < n; s++)
				w[s] = (cf){ d[k][s].re * inv, d[k][s].im * inv };
			continue;
		}
		if (ok == 2) {
			/* d^H w = 1 for both, so |w|^2 = 1/n + lambda^2 |w - d/n|^2. */
			float extra = 0;
			for (unsigned s = 0; s < n; s++) {
				const cf e = { w[s].re - d[k][s].re * inv, w[s].im - d[k][s].im * inv };
				extra += e.re * e.re + e.im * e.im;
			}
			if (inv + extra > WNG_MAX_NORM) {
				const float lambda = ma_sqrtf((WNG_MAX_NORM - inv) / extra);
				for (unsigned s = 0; s < n; s++) {
					w[s].re = d[k][s].re * inv + lambda * (w[s].re - d[k][s].re * inv);
					w[s].im = d[k][s].im * inv + lambda * (w[s].im - d[k][s].im * inv);
				}
			}
		}
	}
}

void mvdr_apply(const struct mvdr *v, const struct geometry *g, const cf X[MICARRAY_CHANNELS][NBINS], cf Y[NBINS])
{
	for (unsigned k = 0; k < NBINS; k++) {
		cf y = { 0, 0 };
		for (unsigned s = 0; s < slots(g, k); s++) {
			const cf t = cmulc(X[g->mic[s]][k], v->w[k][s]); /* conj(w) x */
			y.re += t.re;
			y.im += t.im;
		}
		Y[k] = y;
	}
}
#endif
