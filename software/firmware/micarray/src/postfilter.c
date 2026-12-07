// SPDX-License-Identifier: GPL-2.0-only
/*
 * postfilter.c
 * Created on Dec 7, 2026
 * Author: @POEG1726
 *
 * Single-channel post-filter on the beam output. A second presence and noise
 * estimate runs on the output itself; the decision-directed a-priori SNR gives
 * a Wiener gain G, which strength s shapes as max(G^(0.5 + 0.7 s), -30 s dB)
 * with the noise over-estimated by 1 + s. Whine bins are held at the floor
 * and lowered a further 12 s dB. s = 0 passes the beam through unchanged.
 * The automatic strength is clamp((25 - SNR) / 25, 0.1, 0.8).
 */

#include "internal.h"

#if MICARRAY_FLOAT
#define PF_DD 0.98f
#define PF_XI_MIN 1e-4f
#define PF_FLOOR_DB 30.0f
#define PF_NOTCH_DB 12.0f
#define PF_NOTCH_WIDTH 4 /* wider than the tracker: the sqrt-Hann sidelobes spread the whine */
/* Automatic strength: long-term SNR over 300-3400 Hz, about 2 s. */
#define PF_K0 10
#define PF_K1 109
#define PF_SNR_MIN 1e-3f
#define PF_SNR_FRAMES 125.0f
#define PF_SNR_INIT 15.0f
#define PF_AUTO_MIN 0.1f
#define PF_AUTO_MAX 0.8f

void postfilter_reset(struct postfilter *p)
{
	spp_reset(&p->spp);
	for (unsigned k = 0; k < NBINS; k++) {
		p->g[k] = 1;
		p->prev[k] = 0;
	}
	p->speech = p->noise = 0;
	p->snr_db = PF_SNR_INIT;
	p->s_auto = (25 - PF_SNR_INIT) / 25;
}

/* Long-term speech and noise power over all frames: the sum of |Y|^2 - N is
 * unbiased for the speech power, while picking speech frames first would
 * keep only the loudest syllables in noise. */
static void track_snr(struct postfilter *p, const cf Y[NBINS])
{
	float speech = 0, noise = 0;
	for (unsigned k = PF_K0; k <= PF_K1; k++) {
		const float n = p->spp.noise[k];
		speech += Y[k].re * Y[k].re + Y[k].im * Y[k].im - n;
		noise += n;
	}
	p->speech += (speech - p->speech) * (1 / PF_SNR_FRAMES);
	p->noise += (noise - p->noise) * (1 / PF_SNR_FRAMES);
	if (!(p->noise > 0))
		return;
	const float floor = PF_SNR_MIN * p->noise;
	p->snr_db = ma_lin_to_db((p->speech > floor ? p->speech : floor) / p->noise);
	const float s = (25 - p->snr_db) / 25;
	p->s_auto = s < PF_AUTO_MIN ? PF_AUTO_MIN : s > PF_AUTO_MAX ? PF_AUTO_MAX : s;
}

void postfilter_update(struct postfilter *p, const cf Y[NBINS], const struct whine *w, float s)
{
	spp_update(&p->spp, Y, w);
	track_snr(p, Y);
	const float alpha = 0.5f + 0.7f * s, over = 1 + s;
	const float floor = ma_db_to_lin(-PF_FLOOR_DB * s), notch = ma_db_to_lin(-PF_NOTCH_DB * s);
	/* Wiener gains for all bins first, so the power law runs as one vector
	 * log and exp. prev[] holds this frame's gamma until the gains are known. */
	float gw[NBINS] __attribute__((aligned(8))), lg[NBINS] __attribute__((aligned(8)));
	for (unsigned k = 0; k < NBINS; k++) {
		const float y2 = Y[k].re * Y[k].re + Y[k].im * Y[k].im;
		const float n = p->spp.noise[k] * over;
		const float gamma = n > 1e-30f ? y2 / n : 0;
		float xi = PF_DD * p->prev[k] + (1 - PF_DD) * (gamma > 1 ? gamma - 1 : 0);
		xi = xi > PF_XI_MIN ? xi : PF_XI_MIN;
		gw[k] = xi / (1 + xi);
		p->prev[k] = gamma;
	}
	if (s > 0) {
		ma_vec_logf(lg, gw, NBINS);
		for (unsigned k = 0; k < NBINS; k++)
			lg[k] *= alpha;
		ma_vec_expf(gw, lg, NBINS);
	}
	for (unsigned k = 0; k < NBINS; k++) {
		float g = 1;
		if (s > 0)
			g = gw[k] > floor ? gw[k] : floor;
		/* The decision-directed estimate follows the speech actually kept. */
		p->prev[k] = g * g * p->prev[k];
		p->g[k] = s > 0 && whine_within(w, k, PF_NOTCH_WIDTH) ? floor * notch : g;
	}
}

void postfilter_apply(const struct postfilter *p, cf Y[NBINS])
{
	for (unsigned k = 0; k < NBINS; k++) {
		Y[k].re *= p->g[k];
		Y[k].im *= p->g[k];
	}
}
#endif
