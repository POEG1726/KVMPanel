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
#if MICARRAY_NDSP
#include <xtensa/tie/xt_FP.h>
#endif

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

/* Solve (R + loading) x = d by Cholesky; returns 0 if R is not positive
 * definite. Divisions become products with the reciprocal diagonal: the
 * HiFi4 has no divide instruction. */
#define ALWAYS_INLINE static inline __attribute__((always_inline))

ALWAYS_INLINE int solve(const cf r[MICARRAY_CHANNELS][MICARRAY_CHANNELS], const unsigned n, float load, const cf *d,
			cf *x)
{
	cf l[MICARRAY_CHANNELS][MICARRAY_CHANNELS];
	float idiag[MICARRAY_CHANNELS];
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
				idiag[i] = ma_rsqrtf(s.re);
				l[i][i] = (cf){ s.re * idiag[i], 0 };
			} else {
				l[i][j] = (cf){ s.re * idiag[j], s.im * idiag[j] };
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
		y[i] = (cf){ s.re * idiag[i], s.im * idiag[i] };
	}
	for (unsigned i = n; i-- > 0;) {
		cf s = y[i];
		for (unsigned k = i + 1; k < n; k++) {
			const cf t = cmulc(x[k], l[k][i]); /* conj(L[k][i]) x[k] */
			s.re -= t.re;
			s.im -= t.im;
		}
		x[i] = (cf){ s.re * idiag[i], s.im * idiag[i] };
	}
	return 1;
}

/* Two bins' Cholesky solves interleaved step by step. Each solve is one long
 * dependency chain that leaves the FPU idle between operations; two
 * independent chains fill those gaps. The arithmetic per bin is the same as
 * solve(), so the result is too. ok[b] = 0 if bin b is not positive definite. */
ALWAYS_INLINE void solve2(const cf (*const r[2])[MICARRAY_CHANNELS], const unsigned n, const float load[2],
			  const cf *const d[2], cf x[2][MICARRAY_CHANNELS], int ok[2])
{
	cf l[2][MICARRAY_CHANNELS][MICARRAY_CHANNELS];
	float idiag[2][MICARRAY_CHANNELS];
	ok[0] = ok[1] = 1;
	for (unsigned i = 0; i < n; i++) {
		for (unsigned j = 0; j <= i; j++) {
			cf s[2];
			for (unsigned b = 0; b < 2; b++) {
				s[b] = r[b][i][j];
				if (i == j)
					s[b].re += load[b];
			}
			for (unsigned k = 0; k < j; k++)
				for (unsigned b = 0; b < 2; b++) {
					const cf t = cmulc(l[b][i][k], l[b][j][k]);
					s[b].re -= t.re;
					s[b].im -= t.im;
				}
			for (unsigned b = 0; b < 2; b++) {
				if (i == j) {
					if (!(s[b].re > 0)) {
						ok[b] = 0;
						s[b].re = 1; /* keep the lane finite; its result is dropped */
					}
					idiag[b][i] = ma_rsqrtf(s[b].re);
					l[b][i][i] = (cf){ s[b].re * idiag[b][i], 0 };
				} else {
					l[b][i][j] = (cf){ s[b].re * idiag[b][j], s[b].im * idiag[b][j] };
				}
			}
		}
	}
	cf y[2][MICARRAY_CHANNELS];
	for (unsigned i = 0; i < n; i++) {
		cf s[2] = { d[0][i], d[1][i] };
		for (unsigned k = 0; k < i; k++)
			for (unsigned b = 0; b < 2; b++) {
				const cf t = cmul(l[b][i][k], y[b][k]);
				s[b].re -= t.re;
				s[b].im -= t.im;
			}
		for (unsigned b = 0; b < 2; b++)
			y[b][i] = (cf){ s[b].re * idiag[b][i], s[b].im * idiag[b][i] };
	}
	for (unsigned i = n; i-- > 0;) {
		cf s[2] = { y[0][i], y[1][i] };
		for (unsigned k = i + 1; k < n; k++)
			for (unsigned b = 0; b < 2; b++) {
				const cf t = cmulc(x[b][k], l[b][k][i]); /* conj(L[k][i]) x[k] */
				s[b].re -= t.re;
				s[b].im -= t.im;
			}
		for (unsigned b = 0; b < 2; b++)
			x[b][i] = (cf){ s[b].re * idiag[b][i], s[b].im * idiag[b][i] };
	}
}

/* Update one bin's noise covariance; returns the base diagonal loading. */
ALWAYS_INLINE float covariance(struct mvdr *v, const struct geometry *g, const cf X[MICARRAY_CHANNELS][NBINS],
			       unsigned k, float a, const unsigned n)
{
#if MICARRAY_NDSP
	/* r = (1 - a) r + (a x_i) conj(x_j): one complex multiply-add per entry. */
	const float pair[4] __attribute__((aligned(8))) = { a, a, 1 - a, 1 - a };
	const xtfloatx2 av = XT_LSX2I((const xtfloatx2 *)pair, 0), bv = XT_LSX2I((const xtfloatx2 *)pair, 8);
	xtfloatx2 x[MICARRAY_CHANNELS], ax[MICARRAY_CHANNELS];
	for (unsigned s = 0; s < n; s++) {
		x[s] = XT_LSX2I((const xtfloatx2 *)&X[g->mic[s]][k], 0);
		ax[s] = XT_MUL_SX2(av, x[s]);
	}
	float trace = 0;
	cf(*rn)[MICARRAY_CHANNELS] = v->rn[k];
	for (unsigned i = 0; i < n; i++) {
		for (unsigned j = i; j < n; j++) {
			xtfloatx2 r = XT_MUL_SX2(bv, XT_LSX2I((const xtfloatx2 *)&rn[i][j], 0));
			XT_MADDCCONJ_S(r, ax[i], x[j]);
			XT_SSX2I(r, (xtfloatx2 *)&rn[i][j], 0);
			if (j != i)
				XT_SSX2I(XT_CONJC_S(r), (xtfloatx2 *)&rn[j][i], 0);
			else
				trace += XT_HIGH_S(r);
		}
	}
	return LOADING * trace / (float)n + 1e-30f;
#else
	cf x[MICARRAY_CHANNELS];
	for (unsigned s = 0; s < n; s++)
		x[s] = X[g->mic[s]][k];
	float trace = 0;
	/* Hermitian: update the upper triangle and mirror it. */
	cf(*rn)[MICARRAY_CHANNELS] = v->rn[k];
	for (unsigned i = 0; i < n; i++) {
		for (unsigned j = i; j < n; j++) {
			const cf o = cmulc(x[i], x[j]);
			cf *r = &rn[i][j];
			r->re += a * (o.re - r->re);
			r->im += a * (o.im - r->im);
			if (j != i)
				rn[j][i] = (cf){ r->re, -r->im };
		}
		trace += rn[i][i].re;
	}
	return LOADING * trace / (float)n + 1e-30f;
#endif
}

/* w = sol / Re(d^H sol); returns 1 if |w|^2 <= WNG_MAX_NORM, 0 if not, -1 if the gain is degenerate. */
ALWAYS_INLINE int normalise(const cf *sol, const cf *d, cf *w, const unsigned n)
{
	float den = 0;
	for (unsigned s = 0; s < n; s++)
		den += d[s].re * sol[s].re + d[s].im * sol[s].im; /* Re(d^H x) */
	if (!(den > 1e-30f))
		return -1;
	float norm = 0;
	const float iden = 1.0f / den;
	for (unsigned s = 0; s < n; s++) {
		w[s] = (cf){ sol[s].re * iden, sol[s].im * iden };
		norm += w[s].re * w[s].re + w[s].im * w[s].im;
	}
	return norm <= WNG_MAX_NORM;
}

/* Weights for one bin from loading step `first` on: raise the loading until
 * |w|^2 <= WNG_MAX_NORM; mix towards delay-and-sum only if that still is not
 * enough. Most bins pass at step 0 inside the paired solve and never get here. */
static void weights_from(struct mvdr *v, unsigned k, const cf d[NBINS][MICARRAY_CHANNELS], const unsigned n,
			 float base, unsigned first)
{
	const float inv = 1.0f / (float)n;
	cf *w = v->w[k];
	int ok = 0;
	for (unsigned step = first; step < MVDR_LOAD_STEPS && !ok; step++) {
		const float load = base * (float)(1u << (2 * step));
		cf sol[MICARRAY_CHANNELS];
		if (!solve(v->rn[k], n, load, d[k], sol))
			break;
		const int r = normalise(sol, d[k], w, n);
		if (r < 0)
			break;
		ok = r ? 1 : step + 1 == MVDR_LOAD_STEPS ? 2 : 0;
	}
	if (!ok) {
		for (unsigned s = 0; s < n; s++)
			w[s] = (cf){ d[k][s].re * inv, d[k][s].im * inv };
		return;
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

/* Bins k and k + 1 with the same slot count, inlined with n constant so the
 * small loops unroll. */
ALWAYS_INLINE void pair_update(struct mvdr *v, const struct geometry *g, const cf X[MICARRAY_CHANNELS][NBINS],
			       unsigned k, const float a[2], const cf d[NBINS][MICARRAY_CHANNELS], const unsigned n)
{
	const float base[2] = { covariance(v, g, X, k, a[0], n), covariance(v, g, X, k + 1, a[1], n) };
	const cf(*const r[2])[MICARRAY_CHANNELS] = { (const cf(*)[MICARRAY_CHANNELS])v->rn[k],
						      (const cf(*)[MICARRAY_CHANNELS])v->rn[k + 1] };
	const cf *const dd[2] = { d[k], d[k + 1] };
	cf sol[2][MICARRAY_CHANNELS];
	int ok[2];
	solve2(r, n, base, dd, sol, ok);
	for (unsigned b = 0; b < 2; b++) {
		/* Step 0 done; a failure or a too-large norm retries alone. */
		const int res = ok[b] ? normalise(sol[b], d[k + b], v->w[k + b], n) : -1;
		if (res != 1)
			weights_from(v, k + b, d, n, base[b], ok[b] && res == 0 ? 1 : MVDR_LOAD_STEPS);
	}
}

void mvdr_update(struct mvdr *v, const struct geometry *g, const cf X[MICARRAY_CHANNELS][NBINS],
		 const float p[NBINS], const cf d[NBINS][MICARRAY_CHANNELS])
{
	v->frames++;
	unsigned k = 0;
	while (k < NBINS) {
		/* The first frame seeds the covariance at full weight. */
		float a[2];
		for (unsigned b = 0; b < 2 && k + b < NBINS; b++)
			a[b] = v->frames == 1 ? 1.0f : RN_ALPHA * (1 - p[k + b]);
		const unsigned n = slots(g, k);
		if (k + 1 < NBINS && slots(g, k + 1) == n && (n == 3 || n == 4)) {
			if (n == 4)
				pair_update(v, g, X, k, a, d, 4);
			else
				pair_update(v, g, X, k, a, d, 3);
			k += 2;
		} else {
			weights_from(v, k, d, n, covariance(v, g, X, k, a[0], n), 0);
			k++;
		}
	}
}

void mvdr_apply(const struct mvdr *v, const struct geometry *g, const cf X[MICARRAY_CHANNELS][NBINS], cf Y[NBINS])
{
#if MICARRAY_NDSP
	/* One complex multiply-add per slot: y += x conj(w). */
	for (unsigned k = 0; k < NBINS; k++) {
		xtfloatx2 y = XT_ZERO_SX2();
		for (unsigned s = 0; s < slots(g, k); s++)
			XT_MADDCCONJ_S(y, XT_LSX2I((const xtfloatx2 *)&X[g->mic[s]][k], 0),
				       XT_LSX2I((const xtfloatx2 *)&v->w[k][s], 0));
		XT_SSX2I(y, (xtfloatx2 *)&Y[k], 0);
	}
#else
	for (unsigned k = 0; k < NBINS; k++) {
		cf y = { 0, 0 };
		for (unsigned s = 0; s < slots(g, k); s++) {
			const cf t = cmulc(X[g->mic[s]][k], v->w[k][s]); /* conj(w) x */
			y.re += t.re;
			y.im += t.im;
		}
		Y[k] = y;
	}
#endif
}
#endif
