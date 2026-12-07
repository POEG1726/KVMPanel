// SPDX-License-Identifier: GPL-2.0-only
/*
 * decim.c
 * Created on Dec 7, 2026
 * Author: @POEG1726
 *
 * 48 to 16 kHz decimation and the fixed-point raw path.
 */

#include "internal.h"

#if MICARRAY_NDSP
#include <xtensa/tie/xt_hifi4.h>
#endif

/* Zeroth-order modified Bessel function for the Kaiser window. */
static float bessel_i0(float x)
{
	float sum = 1, term = 1;
	const float q = x * x * 0.25f;
	for (int k = 1; k < 30; k++) {
		term *= q / (float)(k * k);
		sum += term;
	}
	return sum;
}

void decim_design(float h[DECIM_TAPS], int16_t q15[DECIM_TAPS])
{
	const float fc = DECIM_CUTOFF_HZ / MICARRAY_IN_HZ;
	const float mid = (DECIM_TAPS - 1) * 0.5f;
	const float norm = bessel_i0(DECIM_KAISER_BETA);
	float sum = 0;
	for (int n = 0; n < DECIM_TAPS; n++) {
		const float t = (float)n - mid;
		const float r = t / mid;
		const float arg = MA_PI * 2 * fc * t;
		const float sinc = 2 * fc * ma_sinf(arg) / arg; /* t is never 0 for even taps */
		h[n] = sinc * bessel_i0(DECIM_KAISER_BETA * ma_sqrtf(1 - r * r)) / norm;
		sum += h[n];
	}
	int32_t total = 0;
	for (int n = 0; n < DECIM_TAPS; n++) {
		h[n] /= sum;
		const float v = h[n] * 32768.0f;
		q15[n] = (int16_t)(v + (v >= 0 ? 0.5f : -0.5f));
		total += q15[n];
	}
	/* Keep unity DC gain exact after rounding. */
	q15[DECIM_TAPS / 2] = (int16_t)(q15[DECIM_TAPS / 2] + 32768 - total);
}

/* Push one sample; returns 1 with *y set on every third input. */
int raw_decim_push(struct raw_decim *d, const int16_t *q15, int32_t x, int64_t *y)
{
	d->hist[d->pos] = d->hist[d->pos + DECIM_TAPS] = x;
	d->pos = d->pos + 1 == DECIM_TAPS ? 0 : d->pos + 1;
	if (++d->phase < MICARRAY_DECIMATION)
		return 0;
	d->phase = 0;
	/* hist[pos .. pos + TAPS) runs oldest to newest. */
	const int32_t *x0 = &d->hist[d->pos];
	*y = raw_decim_dot(q15, x0);
	return 1;
}

/* sum q15[k] * x0[TAPS - 1 - k], folded on the symmetric taps: half the
 * multiplies, same integer result. Only the middle pair differs (decim_design
 * moves the rounding error onto tap TAPS / 2), so it gets a correction term.
 * Samples carry at most 28 bits, so a pair sum fits in 32. */
int64_t raw_decim_dot(const int16_t *q15, const int32_t *x0)
{
	enum { HALF = DECIM_TAPS / 2 };
#if MICARRAY_NDSP
	/* HiFi4 exact 32x16 -> 64-bit multiply-accumulate: 137 instead of 302 cycles. */
	ae_int64 acc = AE_MUL32X16_L0(AE_MOVDA32(x0[HALF - 1]), AE_MOVDA16((int16_t)(q15[HALF] - q15[HALF - 1])));
	for (int k = 0; k < HALF; k++)
		AE_MULA32X16_L0(acc, AE_MOVDA32(x0[DECIM_TAPS - 1 - k] + x0[k]), AE_MOVDA16(q15[k]));
	return (int64_t)acc;
#else
	int64_t acc = (int64_t)(q15[HALF] - q15[HALF - 1]) * x0[HALF - 1];
	for (int k = 0; k < HALF; k++)
		acc += (int64_t)q15[k] * (x0[DECIM_TAPS - 1 - k] + x0[k]);
	return acc;
#endif
}

int32_t soft_limit(int64_t v)
{
	const int64_t full = 8388607, knee = LIMIT_KNEE, span = full - knee;
	const int64_t a = v < 0 ? -v : v;
	if (a <= knee)
		return (int32_t)v;
	int64_t y = full;
	const int64_t u = (a - knee) * 65536 / span;
	if (u < (3 << 16)) {
		/* tanh(u) ~ u (27 + u^2) / (27 + 9 u^2), exact at u = 0 and u = 3. */
		const int64_t u2 = u * u;
		const int64_t t = u * ((27LL << 32) + u2) / ((27LL << 32) + 9 * u2);
		y = knee + ((span * t) >> 16);
	}
	return (int32_t)(v < 0 ? -y : y);
}
