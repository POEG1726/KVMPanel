// SPDX-License-Identifier: GPL-2.0-only
/*
 * neural.c
 * Created on Dec 7, 2026
 * Author: @POEG1726
 *
 * GTCRN post-filter (MICARRAY_GTCRN), used while micarray_settings.postfilter
 * selects it; selecting it resets the network. The library STFT is the one GTCRN was
 * trained on (16 kHz, 512 points, hop 256, sqrt-Hann, unscaled forward
 * transform of a [-1, 1] signal), so the beam spectrum goes in as it is,
 * only raised by NN_IN_GAIN: the simulated 60 dB SPL talker reaches the
 * beam at about -71 dBFS, far below the levels the network was trained on.
 * The complex mask M is blended with the strength s as b + (1 - b) M with
 * b = -30 s dB, so like the Wiener path s caps the reduction at 30 s dB. The
 * Wiener post-filter still runs for the automatic strength and the whine
 * notch. At s = 0 the network is skipped and restarts from a reset.
 */

#include "internal.h"

#if MICARRAY_FLOAT && MICARRAY_GTCRN
#ifndef NN_IN_GAIN
#define NN_IN_GAIN 100.0f /* +40 dB */
#endif
#define NN_FLOOR_DB 30.0f /* as the Wiener post-filter's floor */

void neural_reset(struct neural *n)
{
	gtcrn_reset(&n->st);
	for (unsigned k = 0; k < NBINS; k++)
		n->g[k] = (cf){ 1, 0 };
	n->idle = 0;
}

void neural_update(struct neural *n, const cf Y[NBINS], const struct postfilter *p, const struct whine *w,
		   float s)
{
	if (!(s > 0)) {
		for (unsigned k = 0; k < NBINS; k++)
			n->g[k] = (cf){ 1, 0 };
		n->idle = 1;
		return;
	}
	if (n->idle) {
		gtcrn_reset(&n->st);
		n->idle = 0;
	}
	for (unsigned k = 0; k < NBINS; k++) {
		n->spec[k][0] = Y[k].re * NN_IN_GAIN;
		n->spec[k][1] = Y[k].im * NN_IN_GAIN;
	}
	gtcrn_frame(&n->st, gtcrn_dns3, (const float(*)[2])n->spec, n->spec, n->mask);
	/* The share of the unmasked input caps the reduction at NN_FLOOR_DB * s. */
	const float b = ma_db_to_lin(-NN_FLOOR_DB * s);
	for (unsigned k = 0; k < NBINS; k++) {
		cf g = { b + (1 - b) * n->mask[k][0], (1 - b) * n->mask[k][1] };
		if (whine_within(w, k, PF_NOTCH_WIDTH)) {
			g.re *= p->g[k];
			g.im *= p->g[k];
		}
		n->g[k] = g;
	}
}

void neural_apply(const struct neural *n, cf Y[NBINS])
{
	for (unsigned k = 0; k < NBINS; k++) {
		const cf y = Y[k], g = n->g[k];
		Y[k] = (cf){ y.re * g.re - y.im * g.im, y.re * g.im + y.im * g.re };
	}
}
#endif
