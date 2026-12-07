// SPDX-License-Identifier: GPL-2.0-only
/*
 * doa.c
 * Created on Dec 7, 2026
 * Author: @POEG1726
 *
 * Array geometry, steering vectors and SRP-PHAT direction tracking. The
 * planar Key array cannot tell front from back, so the grid covers the front
 * half only and a source behind the board shows up at its mirror image.
 */

#include "internal.h"

#if MICARRAY_FLOAT
#define DOA_FORGET 0.92f /* vote decay per voting frame, about 12 votes */
#define DOA_SWITCH 1.26f /* a new direction needs 1 dB more votes */
#define DOA_NOISE_FRAC 0.5f /* noise cross-spectrum at most half of what was observed */
#define DOA_GATE 3.0f /* beam band SNR that makes a frame vote, 4.8 dB */

/* Key board mics in mm, by input channel: U2, U3, U1, U13. */
static const float key_mm[MICARRAY_CHANNELS][2] = {
	{ 45.762f, 13.209f }, { 67.309f, 1.779f }, { 2.668f, 1.779f }, { 24.215f, 13.209f },
};
/* Core U6 in the same frame: on the main board back, port facing the rear. */
static const float ref_mm[3] = { 39.96f, 103.665f, -1.0f };

void geometry_set(struct geometry *g, unsigned layout, unsigned skip)
{
	float cx = 0, cy = 0;
	for (unsigned ch = 0; ch < MICARRAY_CHANNELS; ch++) {
		cx += key_mm[ch][0] * 0.25f;
		cy += key_mm[ch][1] * 0.25f;
	}
	for (unsigned ch = 0; ch < MICARRAY_CHANNELS; ch++) {
		g->pos[ch][0] = (key_mm[ch][0] - cx) * 1e-3f;
		g->pos[ch][1] = (key_mm[ch][1] - cy) * 1e-3f;
		g->pos[ch][2] = 0;
	}
	g->nkey = 0;
	for (unsigned ch = 0; ch < MICARRAY_CHANNELS; ch++)
		if ((layout != MICARRAY_LAYOUT_KEY3_REF || ch != REF_CH) && !(skip >> ch & 1))
			g->mic[g->nkey++] = (uint8_t)ch;
	g->nmics = g->nkey;
	if (layout == MICARRAY_LAYOUT_KEY3_REF && !(skip >> REF_CH & 1)) {
		g->pos[REF_CH][0] = (ref_mm[0] - cx) * 1e-3f;
		g->pos[REF_CH][1] = (ref_mm[1] - cy) * 1e-3f;
		g->pos[REF_CH][2] = ref_mm[2] * 1e-3f;
		g->mic[g->nmics++] = REF_CH;
	}
}

/* Lateral angle and elevation: u = (sin az, sin el, sqrt(1 - ...)). The planar
 * array measures u_x and u_y only, so azimuth stays put when elevation is unsure.
 * Corners beyond the unit sphere keep u_z = 0; only x and y reach the Key mics. */
void direction_vector(float az_deg, float el_deg, float u[3])
{
	u[0] = ma_sinf(az_deg * (MA_PI / 180));
	u[1] = ma_sinf(el_deg * (MA_PI / 180));
	const float z2 = 1 - u[0] * u[0] - u[1] * u[1];
	u[2] = z2 > 0 ? ma_sqrtf(z2) : 0;
}

/* d[k][slot] = e^(-j w tau), tau = -(p . u) / c relative to the array centre. */
void steering(const struct geometry *g, const float u[3], cf d[NBINS][MICARRAY_CHANNELS])
{
	for (unsigned s = 0; s < g->nmics; s++) {
		const float *p = g->pos[g->mic[s]];
		const float tau = -(p[0] * u[0] + p[1] * u[1] + p[2] * u[2]) / SOUND_SPEED;
		const float step = -MA_2PI * MICARRAY_OUT_HZ / FRAME_N * tau;
		for (unsigned k = 0; k < NBINS; k++) {
			const float a = step * (float)k;
			d[k][s] = (cf){ ma_cosf(a), ma_sinf(a) };
		}
	}
}

void doa_grid(unsigned point, float *az_deg, float *el_deg)
{
	*az_deg = -90.0f + 5.0f * (float)(point % DOA_AZ);
	*el_deg = -45.0f + 15.0f * (float)(point / DOA_AZ);
}

void doa_reset(struct doa *d, const struct geometry *g)
{
	d->npairs = 0;
	for (unsigned a = 0; a < g->nkey; a++)
		for (unsigned b = a + 1; b < g->nkey; b++) {
			d->pair[d->npairs][0] = (uint8_t)a;
			d->pair[d->npairs][1] = (uint8_t)b;
			d->npairs++;
		}
	for (unsigned q = 0; q < DOA_POINTS; q++) {
		float az, el, u[3];
		doa_grid(q, &az, &el);
		direction_vector(az, el, u);
		d->map[q] = 0;
		for (unsigned i = 0; i < d->npairs; i++) {
			const float *pa = g->pos[g->mic[d->pair[i][0]]], *pb = g->pos[g->mic[d->pair[i][1]]];
			/* tau_a - tau_b as phase per bin */
			const float dt = -((pa[0] - pb[0]) * u[0] + (pa[1] - pb[1]) * u[1] + (pa[2] - pb[2]) * u[2]) /
					 SOUND_SPEED;
			d->phase[q][i] = MA_2PI * MICARRAY_OUT_HZ / FRAME_N * dt;
		}
	}
	for (unsigned a = 0; a < DOA_AZ; a++)
		d->votes_az[a] = 0;
	for (unsigned e = 0; e < DOA_EL; e++)
		d->votes_el[e] = 0;
	d->cur = (DOA_EL / 2) * DOA_AZ + DOA_AZ / 2; /* straight ahead */
}

int doa_update(struct doa *d, const struct geometry *g, const cf X[MICARRAY_CHANNELS][NBINS], const float p[NBINS],
	       float band_snr, const cf rn[NBINS][MICARRAY_CHANNELS][MICARRAY_CHANNELS])
{
	if (band_snr < DOA_GATE || !d->npairs)
		return 0;
	float weight = 0;
	for (unsigned k = DOA_K0; k <= DOA_K1; k++)
		weight += p[k];
	if (!(weight > 0))
		return 0;
	/* Presence-weighted PHAT of the speech cross-spectra X_a X_b* - Rn_ab,
	 * so the GPU behind the board does not pull the peak to broadside. */
	for (unsigned i = 0; i < d->npairs; i++) {
		const unsigned sa = d->pair[i][0], sb = d->pair[i][1];
		const cf *xa = X[g->mic[sa]], *xb = X[g->mic[sb]];
		for (unsigned k = DOA_K0; k <= DOA_K1; k++) {
			const cf o = { xa[k].re * xb[k].re + xa[k].im * xb[k].im, xa[k].im * xb[k].re - xa[k].re * xb[k].im };
			const cf c = { o.re - rn[k][sa][sb].re, o.im - rn[k][sa][sb].im };
			const float mag = ma_sqrtf(c.re * c.re + c.im * c.im);
			/* Skip bins where the noise estimate outweighs what was observed:
			 * a stale estimate (a whine that has moved on) would flip the phase. */
			const float om2 = o.re * o.re + o.im * o.im;
			const float n2 = rn[k][sa][sb].re * rn[k][sa][sb].re + rn[k][sa][sb].im * rn[k][sa][sb].im;
			const int valid = n2 < DOA_NOISE_FRAC * DOA_NOISE_FRAC * om2;
			const float wgt = valid && mag > 1e-30f ? p[k] / mag : 0;
			d->cross[i][k - DOA_K0] = (cf){ c.re * wgt, c.im * wgt };
		}
	}
	/* This frame's SRP map; its peak casts one vote, spread to grid neighbours. */
	unsigned peak = 0;
	for (unsigned q = 0; q < DOA_POINTS; q++) {
		float score = 0;
		for (unsigned i = 0; i < d->npairs; i++) {
			const float ph = d->phase[q][i];
			const cf rot = { ma_cosf(ph), ma_sinf(ph) };
			cf v = { ma_cosf(ph * DOA_K0), ma_sinf(ph * DOA_K0) };
			const cf *c = d->cross[i];
			for (unsigned k = 0; k <= DOA_K1 - DOA_K0; k++) {
				score += c[k].re * v.re - c[k].im * v.im;
				v = (cf){ v.re * rot.re - v.im * rot.im, v.re * rot.im + v.im * rot.re };
			}
		}
		d->map[q] = score / (weight * (float)d->npairs);
		if (d->map[q] > d->map[peak])
			peak = q;
	}
	/* Azimuth and elevation vote separately: the short side of the array
	 * resolves elevation poorly, and joint cells would split the votes. */
	const unsigned pa = peak % DOA_AZ, pe = peak / DOA_AZ;
	/* A coherent frame is a confident one. */
	const float c = d->map[peak] > 0 ? d->map[peak] : 0;
	const float vote = c * c;
	unsigned ca = d->cur % DOA_AZ, ce = d->cur / DOA_AZ, ba = ca, be = ce;
	for (unsigned a = 0; a < DOA_AZ; a++) {
		const unsigned da = a > pa ? a - pa : pa - a;
		d->votes_az[a] = DOA_FORGET * d->votes_az[a] + vote * (da == 0 ? 1.0f : da == 1 ? 0.5f : 0);
		if (d->votes_az[a] > d->votes_az[ba])
			ba = a;
	}
	for (unsigned e = 0; e < DOA_EL; e++) {
		d->votes_el[e] = DOA_FORGET * d->votes_el[e] + (e == pe ? vote : 0);
		if (d->votes_el[e] > d->votes_el[be])
			be = e;
	}
	if (d->votes_az[ba] > DOA_SWITCH * d->votes_az[ca])
		ca = ba;
	if (d->votes_el[be] > DOA_SWITCH * d->votes_el[ce])
		ce = be;
	if (ce * DOA_AZ + ca != d->cur) {
		d->cur = ce * DOA_AZ + ca;
		return 1;
	}
	return 0;
}
#endif
