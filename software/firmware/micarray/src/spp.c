// SPDX-License-Identifier: GPL-2.0-only
/*
 * spp.c
 * Created on Dec 7, 2026
 * Author: @POEG1726
 *
 * Speech presence probability and noise PSD after Gerkmann and Hendriks,
 * "Unbiased MMSE-based noise power estimation with low complexity" (2012).
 */

#include "internal.h"

#if MICARRAY_FLOAT
#define SPP_XI 31.6227766f /* fixed a-priori SNR, 15 dB */
#define SPP_NOISE_SMOOTH 0.8f
#define SPP_GUARD 0.99f
#define SPP_INIT_FRAMES 4

void spp_reset(struct spp *s)
{
	for (unsigned k = 0; k < NBINS; k++)
		s->noise[k] = s->pbar[k] = s->p[k] = 0;
	s->frames = 0;
}

void spp_update(struct spp *s, const cf Y[NBINS], const struct whine *w)
{
	/* The first frame is half empty; the next few seed the noise PSD. */
	float py = 0, pn = 0;
	s->frames++;
	const int seeding = s->frames <= 1 + SPP_INIT_FRAMES;
	/* Exponent arguments for all bins first, then one vector exp. */
	float y2[NBINS], arg[NBINS] __attribute__((aligned(8))), e[NBINS] __attribute__((aligned(8)));
	for (unsigned k = 0; k < NBINS; k++) {
		y2[k] = Y[k].re * Y[k].re + Y[k].im * Y[k].im;
		if (k >= DOA_K0 && k <= DOA_K1 && !whine_covers(w, k)) {
			py += y2[k];
			pn += s->noise[k];
		}
		if (seeding) {
			const float n = (float)(s->frames > 1 ? s->frames - 1 : 1);
			s->noise[k] = s->frames > 1 ? s->noise[k] + (y2[k] - s->noise[k]) / n : y2[k];
			s->p[k] = 0;
			continue;
		}
		const float noise = s->noise[k] > 1e-30f ? s->noise[k] : 1e-30f;
		float x = y2[k] / noise * (SPP_XI / (1 + SPP_XI));
		arg[k] = -(x > 80 ? 80 : x);
	}
	if (!seeding) {
		ma_vec_expf(e, arg, NBINS);
		for (unsigned k = 0; k < NBINS; k++) {
			const float noise = s->noise[k] > 1e-30f ? s->noise[k] : 1e-30f;
			float p = 1 / (1 + (1 + SPP_XI) * e[k]);
			s->pbar[k] = 0.9f * s->pbar[k] + 0.1f * p;
			if (s->pbar[k] > SPP_GUARD && p > SPP_GUARD)
				p = SPP_GUARD;
			s->p[k] = p;
			const float n2 = (1 - p) * y2[k] + p * noise;
			s->noise[k] = SPP_NOISE_SMOOTH * noise + (1 - SPP_NOISE_SMOOTH) * n2;
		}
	}
	s->band_snr = s->frames > 1 + SPP_INIT_FRAMES && pn > 0 ? py / pn : 0;
}

#define WHINE_K0 64  /* 2 kHz */
#define WHINE_K1 192 /* 6 kHz */
#define WHINE_SPAN 8
#define WHINE_RATIO 10.0f /* 10 dB over the local median */
#define WHINE_FRAMES 10
#define WHINE_WIDTH 2
#define WHINE_HOLD 15 /* frames a tracked whine may go unseen */

void whine_reset(struct whine *w)
{
	w->bin = w->run = w->miss = 0;
	w->active = 0;
}

static float median_power(const cf *Y, unsigned k)
{
	/* Median of the 2 * (WHINE_SPAN - 1) neighbours outside k +- 1. */
	float v[2 * WHINE_SPAN];
	unsigned n = 0;
	for (unsigned j = 2; j <= WHINE_SPAN; j++) {
		v[n++] = Y[k - j].re * Y[k - j].re + Y[k - j].im * Y[k - j].im;
		v[n++] = Y[k + j].re * Y[k + j].re + Y[k + j].im * Y[k + j].im;
	}
	for (unsigned i = 1; i < n; i++)
		for (unsigned j = i; j > 0 && v[j - 1] > v[j]; j--) {
			const float t = v[j];
			v[j] = v[j - 1];
			v[j - 1] = t;
		}
	return 0.5f * (v[n / 2 - 1] + v[n / 2]);
}

void whine_update(struct whine *w, const cf Y[NBINS])
{
	/* Follow a tracked whine near its last bin first; speech harmonics can
	 * be louder elsewhere in the band. */
	unsigned peak = WHINE_K0;
	float best = 0;
	int tonal = 0;
	if (w->run) {
		const unsigned lo = w->bin > WHINE_K0 + WHINE_WIDTH + 1 ? w->bin - WHINE_WIDTH - 1 : WHINE_K0;
		const unsigned hi = w->bin + WHINE_WIDTH + 1 < WHINE_K1 ? w->bin + WHINE_WIDTH + 1 : WHINE_K1;
		for (unsigned k = lo; k <= hi; k++) {
			const float y2 = Y[k].re * Y[k].re + Y[k].im * Y[k].im;
			if (y2 > best) {
				best = y2;
				peak = k;
			}
		}
		tonal = best > WHINE_RATIO * median_power(Y, peak);
	}
	if (!tonal) {
		best = 0;
		for (unsigned k = WHINE_K0; k <= WHINE_K1; k++) {
			const float y2 = Y[k].re * Y[k].re + Y[k].im * Y[k].im;
			if (y2 > best) {
				best = y2;
				peak = k;
			}
		}
		tonal = best > WHINE_RATIO * median_power(Y, peak);
	}
	const unsigned dist = peak > w->bin ? peak - w->bin : w->bin - peak;
	if (tonal && w->run && dist <= WHINE_WIDTH) {
		w->run++;
		w->miss = 0;
		w->bin = peak;
	} else if (w->active && ++w->miss <= WHINE_HOLD) {
		/* Speech can hide a tracked whine for a few frames: keep its bin. */
	} else {
		w->run = tonal ? 1 : 0;
		w->miss = 0;
		w->active = 0;
		if (tonal)
			w->bin = peak;
	}
	if (w->run >= WHINE_FRAMES)
		w->active = 1;
}

int whine_within(const struct whine *w, unsigned k, unsigned width)
{
	if (!w->active)
		return 0;
	const unsigned d1 = k > w->bin ? k - w->bin : w->bin - k;
	const unsigned d2 = k > 2 * w->bin ? k - 2 * w->bin : 2 * w->bin - k;
	return d1 <= width || d2 <= 2 * width;
}

int whine_covers(const struct whine *w, unsigned k)
{
	return whine_within(w, k, WHINE_WIDTH);
}
#endif
