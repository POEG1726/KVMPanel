// SPDX-License-Identifier: GPL-2.0-only
/*
 * gtcrn.c
 * Created on Dec 07, 2026
 * Author: @POEG1726
 *
 * Streaming GTCRN, one STFT frame per call. Follows upstream
 * stream/gtcrn_stream.py block by block; activations are [channel][freq].
 * The GRUs are batched (the 66 time-direction cells of a DPGRNN in one go,
 * the 4 frequency-direction sequences side by side) so the sigmoid/tanh run
 * as long vector calls. Convolutions use contiguous, branch-free inner loops.
 * No C library calls, so the HiFi4 firmware links it without libc (NNLib's
 * float matmul was tried for the batched products and was slower on these
 * small shapes).
 */
#include "gtcrn.h"

#ifdef __XTENSA__
#include <xtensa/config/core-isa.h>
#if XCHAL_HAVE_HIFI4_VFPU
#include <xtensa/tie/xt_FP.h>
#include <xtensa/tie/xt_hifi4.h>
#define GTCRN_VFPU 1
#endif
#endif
#ifndef GTCRN_VFPU
#include <math.h>
#endif

float *gtcrn_debug;
unsigned long long gtcrn_prof[GTCRN_PROF_STAGES];

#if defined(GTCRN_PROF) && defined(__XTENSA__)
static unsigned prof_t;

static unsigned ccount(void)
{
	unsigned c;

	__asm__ volatile("rsr.ccount %0" : "=a"(c));
	return c;
}

static void prof(unsigned i)
{
	const unsigned c = ccount();

	gtcrn_prof[i] += c - prof_t;
	prof_t = c;
}
#define PROF_START() (prof_t = ccount())
#else
#define prof(i) ((void)0)
#define PROF_START() ((void)0)
#endif

static const unsigned char dil[2][3] = { { 1, 2, 5 }, { 5, 2, 1 } };

/** @brief First history frame of the block with time dilation d. */
static unsigned hist_off(unsigned d)
{
	return d == 1 ? 0 : d == 2 ? 2 : 6;
}

static float prelu(float x, float a)
{
	return x >= 0.0f ? x : a * x;
}

static void fcopy(float *restrict d, const float *restrict s, unsigned n)
{
	for (unsigned i = 0; i < n; i++)
		d[i] = s[i];
}

static float sqrt_f(float x)	/* x > 0 */
{
#ifdef GTCRN_VFPU
	return XT_SQRT_S(x);
#else
	return sqrtf(x);
#endif
}

static void debug_put(unsigned *n, const float *p, unsigned count)
{
	if (gtcrn_debug) {
		fcopy(gtcrn_debug + *n, p, count);
		*n += count;
	}
}

/**
 * @brief Subband feature extraction: out[c*3+k][f] = in[c][f+k-1], zero
 * padded (nn.Unfold with kernel (1,3), padding (0,1)).
 */
static void sfe(const float *in, unsigned c, unsigned nf, float *out)
{
	for (unsigned i = 0; i < c; i++) {
		const float *x = in + i * nf;
		float *o0 = out + (3 * i) * nf, *o1 = o0 + nf, *o2 = o1 + nf;

		o0[0] = 0.0f;
		fcopy(o0 + 1, x, nf - 1);
		fcopy(o1, x, nf);
		fcopy(o2, x + 1, nf - 1);
		o2[nf - 1] = 0.0f;
	}
}

/*
 * Activations. tanh is a 13/6 odd/even rational in x clamped to +-7.905
 * (the float tanh of Eigen, generic_fast_tanh_float): max error 3e-7 on
 * [-40, 40], one division, and no exp (the NNLib/NatureDSP vector sigmoid
 * and tanh take 31 and 48 cycles per value here). sigmoid(x) is
 * 0.5 + 0.5 tanh(x / 2). The GRUs are batched so each call covers many gates.
 */
#define TANH_CLAMP 7.90531110763549805f
#define TANH_P13 -2.76076847742355e-16f
#define TANH_P11 2.00018790482477e-13f
#define TANH_P9 -8.60467152213735e-11f
#define TANH_P7 5.12229709037114e-08f
#define TANH_P5 1.48572235717979e-05f
#define TANH_P3 6.37261928875436e-04f
#define TANH_P1 4.89352455891786e-03f
#define TANH_Q6 1.19825839466702e-06f
#define TANH_Q4 1.18534705686654e-04f
#define TANH_Q2 2.26843463243900e-03f
#define TANH_Q0 4.89352518554385e-03f

static float tanh_r(float x)
{
	x = x > TANH_CLAMP ? TANH_CLAMP : x < -TANH_CLAMP ? -TANH_CLAMP : x;
	const float x2 = x * x;
	float p = TANH_P13, q = TANH_Q6;

	p = p * x2 + TANH_P11;
	p = p * x2 + TANH_P9;
	p = p * x2 + TANH_P7;
	p = p * x2 + TANH_P5;
	p = p * x2 + TANH_P3;
	p = p * x2 + TANH_P1;
	q = q * x2 + TANH_Q4;
	q = q * x2 + TANH_Q2;
	q = q * x2 + TANH_Q0;
	return x * p / q;
}

/** @brief y[i] = a * tanh(s * x[i]) + b; y and x must not overlap. */
static void act_tanh(float *restrict y, const float *restrict x, unsigned n, float s, float a,
		     float b)
{
	unsigned i = 0;

#ifdef GTCRN_VFPU
	/*
	 * 4 independent pairs per step: one pair alone is a single chain of
	 * dependent float ops and runs at half speed. 13.8 cycles per value.
	 */
#define U 4
	if (!(((unsigned long)x | (unsigned long)y) & 7)) {
		const xtfloatx2 *px = (const xtfloatx2 *)x;
		xtfloatx2 *py = (xtfloatx2 *)y;
		const xtfloatx2 hi = TANH_CLAMP, lo = -TANH_CLAMP, vs = s, va = a, vb = b;
		const xtfloatx2 one = 1.0f;

		for (; i + 2 * U <= n; i += 2 * U, px += U, py += U) {
			xtfloatx2 v[U], x2[U], p[U], q[U], t[U], r[U];
			unsigned k;

#define ALL for (k = 0; k < U; k++)
#define STEP(d, c) ALL { t[k] = c; XT_MADD_SX2(t[k], d[k], x2[k]); d[k] = t[k]; }
			ALL {
				v[k] = XT_MIN_SX2(XT_MAX_SX2(XT_MUL_SX2(px[k], vs), lo), hi);
				x2[k] = XT_MUL_SX2(v[k], v[k]);
				p[k] = TANH_P13;
				q[k] = TANH_Q6;
			}
			STEP(p, TANH_P11) STEP(q, TANH_Q4)
			STEP(p, TANH_P9) STEP(q, TANH_Q2)
			STEP(p, TANH_P7) STEP(q, TANH_Q0)
			STEP(p, TANH_P5)
			STEP(p, TANH_P3)
			STEP(p, TANH_P1)
			/* 1/q: reciprocal seed and two Newton steps. */
			ALL { p[k] = XT_MUL_SX2(p[k], v[k]); r[k] = XT_RECIP0_SX2(q[k]); }
			ALL { t[k] = one; XT_MSUBN_SX2(t[k], q[k], r[k]); }
			ALL { XT_MADDN_SX2(r[k], r[k], t[k]); }
			ALL { t[k] = one; XT_MSUBN_SX2(t[k], q[k], r[k]); }
			ALL { XT_MADDN_SX2(r[k], r[k], t[k]); }
			ALL {
				t[k] = vb;
				XT_MADD_SX2(t[k], XT_MUL_SX2(p[k], r[k]), va);
				py[k] = t[k];
			}
#undef STEP
#undef ALL
		}
	}
#undef U
#endif
	for (; i < n; i++)
		y[i] = a * tanh_r(s * x[i]) + b;
}

static void vsigm(float *restrict y, const float *restrict x, unsigned n)
{
	act_tanh(y, x, n, 0.5f, 0.5f, 0.5f);
}

static void vtanh(float *restrict y, const float *restrict x, unsigned n)
{
	act_tanh(y, x, n, 1.0f, 1.0f, 0.0f);
}

/** @brief y = b + W x, W is [rows][cols]. */
static void mv(float *restrict y, const float *restrict w, const float *restrict b,
	       const float *restrict x, unsigned rows, unsigned cols)
{
	for (unsigned r = 0; r < rows; r++) {
		float a = b[r];

		for (unsigned c = 0; c < cols; c++)
			a += w[r * cols + c] * x[c];
		y[r] = a;
	}
}

/**
 * @brief Batched y_v = b + W x_v for nvec vectors: x_v at x + v*xoff
 * (cols contiguous), y_v at y + v*yoff (rows contiguous).
 */
static void mm(float *y, const float *w, const float *b, const float *x, unsigned rows,
	       unsigned cols, unsigned nvec, unsigned xoff, unsigned yoff)
{
	for (unsigned v = 0; v < nvec; v++)
		mv(y + v * yoff, w, b, x + v * xoff, rows, cols);
}

/**
 * @brief Frequency conv, kernel 5, stride 2, padding 2, PReLU, via even/odd
 * input phases so every inner loop is contiguous and branch free.
 * w is [cout][cin/groups][5]; fout = (fin + 1) / 2.
 */
static void conv_s2(struct gtcrn_work *wk, const float *in, unsigned cin, unsigned fin,
		    float *out, unsigned cout, const float *w, const float *b, unsigned groups,
		    float a)
{
	const unsigned fout = (fin + 1) / 2, np = fout + 2, cg = cin / groups, og = cout / groups;
	float *ph = wk->ph;	/* [cin][even, odd][np]: E[m] = in[2m-2], O[m] = in[2m-1] */

	for (unsigned i = 0; i < cin; i++)
		for (unsigned m = 0; m < np; m++) {
			const int e = 2 * (int)m - 2, o = e + 1;

			ph[(2 * i) * np + m] = e >= 0 && e < (int)fin ? in[i * fin + e] : 0.0f;
			ph[(2 * i + 1) * np + m] = o >= 0 && o < (int)fin ? in[i * fin + o] : 0.0f;
		}
	for (unsigned o = 0; o < cout; o++) {
		float *restrict y = out + o * fout;
		const float *wo = w + o * cg * 5;
		const unsigned i0 = (o / og) * cg;

		for (unsigned f = 0; f < fout; f++)
			y[f] = b[o];
		for (unsigned i = 0; i < cg; i++)
			for (unsigned k = 0; k < 5; k++) {
				const float wv = wo[i * 5 + k];
				const float *restrict src = ph + (2 * (i0 + i) + (k & 1)) * np + k / 2;

				for (unsigned f = 0; f < fout; f++)
					y[f] += wv * src[f];
			}
		for (unsigned f = 0; f < fout; f++)
			y[f] = prelu(y[f], a);
	}
}

/**
 * @brief Transposed frequency conv, kernel 5, stride 2, padding 2, output
 * 2*fin-1 bins, no activation. w is [cin][cout/groups][5]. With P the input
 * padded by one zero each side: even output 2m = w0 P[m+2] + w2 P[m+1] +
 * w4 P[m], odd output 2m+1 = w1 P[m+2] + w3 P[m+1].
 */
static void tconv_s2(struct gtcrn_work *wk, const float *in, unsigned cin, unsigned fin,
		     float *out, unsigned cout, const float *w, const float *b, unsigned groups)
{
	const unsigned np = fin + 2, cg = cin / groups, og = cout / groups;
	float *tp = wk->tp;

	for (unsigned i = 0; i < cin; i++) {
		tp[i * np] = 0.0f;
		fcopy(tp + i * np + 1, in + i * fin, fin);
		tp[i * np + fin + 1] = 0.0f;
	}
	for (unsigned o = 0; o < cout; o++)
		for (unsigned m = 0; m < fin; m++)
			wk->te[o][m] = wk->to[o][m] = 0.0f;
	for (unsigned i = 0; i < cin; i++) {
		const float *restrict p = tp + i * np;

		for (unsigned j = 0; j < og; j++) {
			const float *k = w + (i * og + j) * 5;
			const unsigned o = (i / cg) * og + j;
			float *restrict e = wk->te[o], *restrict od = wk->to[o];

			for (unsigned m = 0; m < fin; m++) {
				e[m] += k[0] * p[m + 2] + k[2] * p[m + 1] + k[4] * p[m];
				od[m] += k[1] * p[m + 2] + k[3] * p[m + 1];
			}
		}
	}
	for (unsigned o = 0; o < cout; o++) {
		float *y = out + o * (2 * fin - 1);

		for (unsigned m = 0; m < fin; m++)
			y[2 * m] = b[o] + wk->te[o][m];
		for (unsigned m = 0; m + 1 < fin; m++)
			y[2 * m + 1] = b[o] + wk->to[o][m];
	}
}

/** @brief 1x1 conv over [cin][nf] -> [cout][nf], w is [cout][cin]. */
static void pointwise(const float *in, unsigned cin, unsigned nf, float *out, unsigned cout,
		      const float *w, const float *b)
{
	for (unsigned o = 0; o < cout; o++) {
		float *restrict y = out + o * nf;

		for (unsigned f = 0; f < nf; f++)
			y[f] = b[o];
		for (unsigned i = 0; i < cin; i++) {
			const float wi = w[o * cin + i];
			const float *restrict x = in + i * nf;

			for (unsigned f = 0; f < nf; f++)
				y[f] += wi * x[f];
		}
	}
}

/**
 * @brief Gates of n independent GRU cells (gate order r, z, n). gi and gh
 * are [n][3H] with the biases included; h is [n][H], updated in place.
 * Scratch: pre n*2H floats, act n*3H floats (r, z for all cells, then n).
 */
static void gru_gates(const float *restrict gi, const float *restrict gh, float *restrict h,
		      unsigned n, unsigned nh, float *restrict pre, float *restrict act)
{
	float *restrict an = act + n * 2 * nh;

	for (unsigned s = 0; s < n; s++)
		for (unsigned k = 0; k < 2 * nh; k++)
			pre[s * 2 * nh + k] = gi[s * 3 * nh + k] + gh[s * 3 * nh + k];
	vsigm(act, pre, n * 2 * nh);
	for (unsigned s = 0; s < n; s++)
		for (unsigned k = 0; k < nh; k++)
			pre[s * nh + k] = gi[s * 3 * nh + 2 * nh + k]
					  + act[s * 2 * nh + k] * gh[s * 3 * nh + 2 * nh + k];
	vtanh(an, pre, n * nh);
	for (unsigned s = 0; s < n; s++)
		for (unsigned k = 0; k < nh; k++) {
			const float z = act[s * 2 * nh + nh + k];

			h[s * nh + k] = (1.0f - z) * an[s * nh + k] + z * h[s * nh + k];
		}
}

#define W2(a) ((const float *)(a))

/**
 * @brief Group temporal conv block (StreamGTConvBlock), x [16][33] -> out.
 * side 0 = encoder, 1 = decoder; blk indexes dil[side].
 */
static void gtconv(struct gtcrn_state *s, const struct gtcrn_gtconv *p, unsigned side,
		   unsigned blk, const float x[GTCRN_C][GTCRN_F2], float out[GTCRN_C][GTCRN_F2])
{
	struct gtcrn_work *w = &s->w;
	const unsigned d = dil[side][blk], n = 2 * d;
	float (*hist)[GTCRN_C][GTCRN_F2] = s->hist[side] + hist_off(d);
	const unsigned old = s->pos[side][blk];
	const float(*h0)[GTCRN_F2] = hist[old], (*h1)[GTCRN_F2] = hist[(old + d) % n];
	float *th = s->tra_h[side][blk];
	float zt[8], gi[48], gh[48];
	float ap[8] GTCRN_ALIGN, at[8] GTCRN_ALIGN, pre[32] GTCRN_ALIGN, act[48] GTCRN_ALIGN;

	sfe(&x[0][0], 8, GTCRN_F2, &w->t24[0][0]);
	pointwise(&w->t24[0][0], 24, GTCRN_F2, &w->t16[0][0], 16, &p->pc1_w[0][0], p->pc1_b);
	for (unsigned c = 0; c < 16; c++)
		for (unsigned f = 0; f < GTCRN_F2; f++)
			w->t16[c][f] = prelu(w->t16[c][f], p->a1);

	/* Depthwise 3x3: time taps t-2d, t-d, t; frequency padding 1. */
	for (unsigned c = 0; c < 16; c++) {
		const float(*k)[3] = p->dc_w[c];
		const float *restrict a = h0[c], *restrict b = h1[c], *restrict v = w->t16[c];
		float *restrict y = w->u16[c];
		const unsigned L = GTCRN_F2 - 1;

		y[0] = p->dc_b[c] + k[0][1] * a[0] + k[0][2] * a[1] + k[1][1] * b[0]
		       + k[1][2] * b[1] + k[2][1] * v[0] + k[2][2] * v[1];
		for (unsigned f = 1; f < L; f++)
			y[f] = p->dc_b[c] + k[0][0] * a[f - 1] + k[0][1] * a[f] + k[0][2] * a[f + 1]
			       + k[1][0] * b[f - 1] + k[1][1] * b[f] + k[1][2] * b[f + 1]
			       + k[2][0] * v[f - 1] + k[2][1] * v[f] + k[2][2] * v[f + 1];
		y[L] = p->dc_b[c] + k[0][0] * a[L - 1] + k[0][1] * a[L] + k[1][0] * b[L - 1]
		       + k[1][1] * b[L] + k[2][0] * v[L - 1] + k[2][1] * v[L];
		for (unsigned f = 0; f < GTCRN_F2; f++)
			y[f] = prelu(y[f], p->a2);
	}
	fcopy(&hist[old][0][0], &w->t16[0][0], GTCRN_C * GTCRN_F2);
	s->pos[side][blk] = (unsigned char)((old + 1) % n);

	pointwise(&w->u16[0][0], 16, GTCRN_F2, &w->t8[0][0], 8, &p->pc2_w[0][0], p->pc2_b);

	/* Temporal recurrent attention: one GRU step on the band energies. */
	for (unsigned c = 0; c < 8; c++) {
		float e = 0.0f;

		for (unsigned f = 0; f < GTCRN_F2; f++)
			e += w->t8[c][f] * w->t8[c][f];
		zt[c] = e / GTCRN_F2;
	}
	mv(gi, W2(p->tra.w_ih), p->tra.b_ih, zt, 48, 8);
	mv(gh, W2(p->tra.w_hh), p->tra.b_hh, th, 48, 16);
	gru_gates(gi, gh, th, 1, 16, pre, act);
	mv(ap, W2(p->fc_w), p->fc_b, th, 8, 16);
	vsigm(at, ap, 8);
	/* Channel shuffle: out[2c] = attended half, out[2c+1] = bypass half. */
	for (unsigned c = 0; c < 8; c++)
		for (unsigned f = 0; f < GTCRN_F2; f++) {
			out[2 * c][f] = w->t8[c][f] * at[c];
			out[2 * c + 1][f] = x[8 + c][f];
		}
}

/** @brief LayerNorm over the whole [33][16] block (eps 1e-8), then add res. */
static void ln_add(float z[GTCRN_F2][16], const float g[GTCRN_F2][16], const float b[GTCRN_F2][16],
		   const float res[GTCRN_F2][16], float out[GTCRN_F2][16])
{
	float mean = 0.0f, var = 0.0f;

	for (unsigned f = 0; f < GTCRN_F2; f++)
		for (unsigned c = 0; c < 16; c++)
			mean += z[f][c];
	mean /= GTCRN_F2 * 16;
	for (unsigned f = 0; f < GTCRN_F2; f++)
		for (unsigned c = 0; c < 16; c++) {
			const float v = z[f][c] - mean;

			var += v * v;
		}
	const float inv = 1.0f / sqrt_f(var / (GTCRN_F2 * 16) + 1e-8f);

	for (unsigned f = 0; f < GTCRN_F2; f++)
		for (unsigned c = 0; c < 16; c++)
			out[f][c] = res[f][c] + (z[f][c] - mean) * inv * g[f][c] + b[f][c];
}

/** @brief Linear 16 -> 16 for each of the 33 positions. */
static void fc16(const float in[GTCRN_F2][16], const float w[16][16], const float b[16],
		 float out[GTCRN_F2][16])
{
	mm(&out[0][0], &w[0][0], b, &in[0][0], 16, 16, GTCRN_F2, 16, 16);
}

/** @brief Grouped dual-path RNN, x [16][33] -> out [16][33] (may alias). */
static void dpgrnn(struct gtcrn_state *s, const struct gtcrn_dpgrnn *p, unsigned idx,
		   const float x[GTCRN_C][GTCRN_F2], float out[GTCRN_C][GTCRN_F2])
{
	struct gtcrn_work *w = &s->w;
	/* [F][C] views of the work buffers. */
	float(*xp)[16] = (float(*)[16])w->t24;	/* 33x16 fits in 24x33 */
	float(*y)[16] = (float(*)[16])w->t16;
	float(*z)[16] = (float(*)[16])w->u16;
	float(*io)[16] = (float(*)[16])w->y;
	float h[4][4] = { { 0 } }, gh[4][12];
	float pre[32] GTCRN_ALIGN, act[48] GTCRN_ALIGN;

	for (unsigned c = 0; c < 16; c++)
		for (unsigned f = 0; f < GTCRN_F2; f++)
			xp[f][c] = x[c][f];

	/*
	 * Intra: bidirectional GRU along frequency, 2 groups, hidden 4 each
	 * way. The 4 sequences (group, direction) run side by side; their
	 * input projections are computed up front.
	 */
	for (unsigned q = 0; q < 4; q++) {
		const unsigned g = q / 2, dir = q % 2;

		mm(&w->gi[q][0][0], W2(p->intra[g][dir].w_ih), p->intra[g][dir].b_ih, &xp[0][8 * g],
		   12, 8, GTCRN_F2, 16, 12);
	}
	for (unsigned j = 0; j < GTCRN_F2; j++) {
		float gis[4][12];

		for (unsigned q = 0; q < 4; q++) {
			const unsigned g = q / 2, dir = q % 2, f = dir ? GTCRN_F2 - 1 - j : j;

			mv(gh[q], W2(p->intra[g][dir].w_hh), p->intra[g][dir].b_hh, h[q], 12, 4);
			fcopy(gis[q], w->gi[q][f], 12);
		}
		gru_gates(&gis[0][0], &gh[0][0], &h[0][0], 4, 4, pre, act);
		for (unsigned q = 0; q < 4; q++) {
			const unsigned g = q / 2, dir = q % 2, f = dir ? GTCRN_F2 - 1 - j : j;

			fcopy(&y[f][8 * g + 4 * dir], h[q], 4);
		}
	}
	fc16((const float(*)[16])y, p->intra_fc_w, p->intra_fc_b, z);
	ln_add(z, p->intra_ln_w, p->intra_ln_b, (const float(*)[16])xp, io);

	/*
	 * Inter: one GRU step along time for each of the 33 positions and
	 * 2 groups, all 66 cells batched. Cell (f, g) gates go to ga/gc[f][g],
	 * so inter_h[idx] ([f][g][8]) is the hidden vector of the same cell.
	 */
	for (unsigned g = 0; g < 2; g++) {
		mm(&w->ga[0][g][0], W2(p->inter[g].w_ih), p->inter[g].b_ih, &io[0][8 * g], 24, 8,
		   GTCRN_F2, 16, 48);
		mm(&w->gc[0][g][0], W2(p->inter[g].w_hh), p->inter[g].b_hh,
		   &s->inter_h[idx][0][8 * g], 24, 8, GTCRN_F2, 16, 48);
	}
	gru_gates(&w->ga[0][0][0], &w->gc[0][0][0], &s->inter_h[idx][0][0], 2 * GTCRN_F2, 8,
		  w->pre, w->act);
	fc16((const float(*)[16])s->inter_h[idx], p->inter_fc_w, p->inter_fc_b, z);
	ln_add(z, p->inter_ln_w, p->inter_ln_b, (const float(*)[16])io, xp);

	for (unsigned c = 0; c < 16; c++)
		for (unsigned f = 0; f < GTCRN_F2; f++)
			out[c][f] = xp[f][c];
}

void gtcrn_reset(struct gtcrn_state *s)
{
	unsigned char *p = (unsigned char *)s;

	for (unsigned long i = 0; i < sizeof(*s); i++)
		p[i] = 0;
}

/** @brief out = a + b, [16][33]. */
static void add16(const float a[GTCRN_C][GTCRN_F2], const float b[GTCRN_C][GTCRN_F2],
		  float out[GTCRN_C][GTCRN_F2])
{
	for (unsigned c = 0; c < GTCRN_C; c++)
		for (unsigned f = 0; f < GTCRN_F2; f++)
			out[c][f] = a[c][f] + b[c][f];
}

void gtcrn_frame(struct gtcrn_state *s, const struct gtcrn_weights *p,
		 const float spec[GTCRN_BINS][2], float out[GTCRN_BINS][2],
		 float mask[GTCRN_BINS][2])
{
	struct gtcrn_work *w = &s->w;
	unsigned dn = 0;

	PROF_START();
	/* Features: magnitude, real, imaginary; then ERB compression. */
	for (unsigned k = 0; k < GTCRN_BINS; k++) {
		const float re = spec[k][0], im = spec[k][1];

		w->feat[0][k] = sqrt_f(re * re + im * im + 1e-12f);
		w->feat[1][k] = re;
		w->feat[2][k] = im;
	}
	for (unsigned c = 0; c < 3; c++) {
		const float *co = gtcrn_erb_coef;

		fcopy(w->erb[c], w->feat[c], GTCRN_ERB_LOW);
		for (unsigned b = 0; b < GTCRN_ERB_BANDS; b++) {
			const float *x = &w->feat[c][GTCRN_ERB_LOW + gtcrn_erb_start[b]];
			float a = 0.0f;

			for (unsigned j = 0; j < gtcrn_erb_len[b]; j++)
				a += co[j] * x[j];
			co += gtcrn_erb_len[b];
			w->erb[c][GTCRN_ERB_LOW + b] = a;
		}
	}
	sfe(&w->erb[0][0], 3, GTCRN_F0, &w->sfe[0][0]);
	prof(0);

	/* Encoder. */
	conv_s2(w, &w->sfe[0][0], 9, GTCRN_F0, &w->e0[0][0], 16, &p->en0_w[0][0][0],
		p->en0_b, 1, p->en0_a);
	debug_put(&dn, &w->e0[0][0], 16 * GTCRN_F1);
	prof(1);
	conv_s2(w, &w->e0[0][0], 16, GTCRN_F1, &w->skip[0][0][0], 16, &p->en1_w[0][0][0],
		p->en1_b, 2, p->en1_a);
	debug_put(&dn, &w->skip[0][0][0], 16 * GTCRN_F2);
	prof(2);
	for (unsigned i = 0; i < 3; i++) {
		gtconv(s, &p->en[i], 0, i, (const float(*)[GTCRN_F2])w->skip[i], w->skip[i + 1]);
		debug_put(&dn, &w->skip[i + 1][0][0], 16 * GTCRN_F2);
		prof(3 + i);
	}

	dpgrnn(s, &p->dp[0], 0, (const float(*)[GTCRN_F2])w->skip[3], w->x);
	debug_put(&dn, &w->x[0][0], 16 * GTCRN_F2);
	prof(6);
	dpgrnn(s, &p->dp[1], 1, (const float(*)[GTCRN_F2])w->x, w->x);
	debug_put(&dn, &w->x[0][0], 16 * GTCRN_F2);
	prof(7);

	/* Decoder: each block adds the mirrored encoder output first. */
	for (unsigned i = 0; i < 3; i++) {
		add16((const float(*)[GTCRN_F2])w->x, (const float(*)[GTCRN_F2])w->skip[3 - i], w->y);
		gtconv(s, &p->de[i], 1, i, (const float(*)[GTCRN_F2])w->y, w->x);
		debug_put(&dn, &w->x[0][0], 16 * GTCRN_F2);
		prof(8 + i);
	}
	add16((const float(*)[GTCRN_F2])w->x, (const float(*)[GTCRN_F2])w->skip[0], w->y);
	tconv_s2(w, &w->y[0][0], 16, GTCRN_F2, &w->d3[0][0], 16, &p->de3_w[0][0][0], p->de3_b, 2);
	for (unsigned c = 0; c < 16; c++)
		for (unsigned f = 0; f < GTCRN_F1; f++)
			w->d3[c][f] = prelu(w->d3[c][f], p->de3_a);
	debug_put(&dn, &w->d3[0][0], 16 * GTCRN_F1);
	prof(11);
	for (unsigned c = 0; c < 16; c++)
		for (unsigned f = 0; f < GTCRN_F1; f++)
			w->d3[c][f] += w->e0[c][f];
	/* mfull is free until the ERB expansion below. */
	tconv_s2(w, &w->d3[0][0], 16, GTCRN_F1, &w->mfull[0][0], 2, &p->de4_w[0][0][0], p->de4_b,
		 1);
	vtanh(&w->m[0][0], &w->mfull[0][0], 2 * GTCRN_F0);
	debug_put(&dn, &w->m[0][0], 2 * GTCRN_F0);
	prof(12);

	/* ERB expansion of the mask, then the complex ratio mask. */
	for (unsigned c = 0; c < 2; c++) {
		const float *co = gtcrn_erb_coef;

		fcopy(w->mfull[c], w->m[c], GTCRN_ERB_LOW);
		for (unsigned k = GTCRN_ERB_LOW; k < GTCRN_BINS; k++)
			w->mfull[c][k] = 0.0f;
		for (unsigned b = 0; b < GTCRN_ERB_BANDS; b++) {
			float *y = &w->mfull[c][GTCRN_ERB_LOW + gtcrn_erb_start[b]];
			const float v = w->m[c][GTCRN_ERB_LOW + b];

			for (unsigned j = 0; j < gtcrn_erb_len[b]; j++)
				y[j] += co[j] * v;
			co += gtcrn_erb_len[b];
		}
	}
	for (unsigned k = 0; k < GTCRN_BINS; k++) {
		const float re = spec[k][0], im = spec[k][1];
		const float m0 = w->mfull[0][k], m1 = w->mfull[1][k];

		if (mask) {
			mask[k][0] = m0;
			mask[k][1] = m1;
		}
		out[k][0] = re * m0 - im * m1;
		out[k][1] = im * m0 + re * m1;
	}
	prof(13);
}
