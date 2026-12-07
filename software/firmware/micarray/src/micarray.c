// SPDX-License-Identifier: GPL-2.0-only
/*
 * micarray.c
 * Created on Dec 7, 2026
 * Author: @POEG1726
 */

#include "internal.h"

size_t micarray_state_size(void)
{
	return sizeof(struct micarray);
}

#if MICARRAY_FLOAT
static void point_steering(struct micarray *m)
{
	float az, el, u[3];
	doa_grid(m->doa.cur, &az, &el);
	direction_vector(az, el, u);
	steering(&m->geo, u, m->d);
}

/* Restart the array path for the current layout. */
static void array_reset(struct micarray *m)
{
	geometry_set(&m->geo, m->set.layout);
	stream_reset(&m->mix);
#ifdef MICARRAY_TEST
	for (unsigned c = 0; c < MAX_COMPS; c++)
		stream_reset(&m->comp[c]);
#endif
	spp_reset(&m->spp);
	whine_reset(&m->whine);
	doa_reset(&m->doa, &m->geo);
	point_steering(m);
	mvdr_reset(&m->mvdr, &m->geo, m->d);
}

/* One hop: weights from the mix, then the same weights on every stream. */
static void array_hop(struct micarray *m, struct stream *const extra[], unsigned nextra)
{
	cf Y[NBINS];
	for (unsigned ch = 0; ch < MICARRAY_CHANNELS; ch++)
		stream_analyze(&m->fft, &m->mix, ch, m->X[ch]);
	/* Presence from the delay-and-sum beam towards the tracked direction. */
	const float inv = 1.0f / (float)m->geo.nmics;
	for (unsigned k = 0; k < NBINS; k++) {
		cf y = { 0, 0 };
		for (unsigned s = 0; s < m->geo.nmics; s++) {
			const cf x = m->X[m->geo.mic[s]][k], d = m->d[k][s];
			y.re += (x.re * d.re + x.im * d.im) * inv;
			y.im += (x.im * d.re - x.re * d.im) * inv;
		}
		Y[k] = y;
	}
	whine_update(&m->whine, Y);
	spp_update(&m->spp, Y, &m->whine);
	for (unsigned k = 0; k < NBINS; k++)
		m->pd[k] = whine_covers(&m->whine, k) ? 0 : m->spp.p[k];
	if (doa_update(&m->doa, &m->geo, (const cf(*)[NBINS])m->X, m->pd, m->spp.band_snr,
		       (const cf(*)[MICARRAY_CHANNELS][MICARRAY_CHANNELS])m->mvdr.rn))
		point_steering(m);
	mvdr_update(&m->mvdr, &m->geo, (const cf(*)[NBINS])m->X, m->pd, (const cf(*)[MICARRAY_CHANNELS])m->d);
	mvdr_apply(&m->mvdr, &m->geo, (const cf(*)[NBINS])m->X, Y);
	stream_synth(&m->fft, m->hp, &m->mix, Y);
	for (unsigned e = 0; e < nextra; e++) {
		for (unsigned ch = 0; ch < MICARRAY_CHANNELS; ch++)
			stream_analyze(&m->fft, extra[e], ch, m->X[ch]);
		mvdr_apply(&m->mvdr, &m->geo, (const cf(*)[NBINS])m->X, Y);
		stream_synth(&m->fft, m->hp, extra[e], Y);
	}
}

void doa_direction(const void *state, float *az_deg, float *el_deg)
{
	const struct micarray *m = state;
	doa_grid(m->doa.cur, az_deg, el_deg);
}
#endif

#if MICARRAY_FLOAT
/* Round to the soft-limiter input; NaN and huge values saturate. */
static int64_t round_float(float v)
{
	if (!(v > -1e12f))
		return v > 0 ? (int64_t)1 << 40 : -((int64_t)1 << 40);
	if (v > 1e12f)
		return (int64_t)1 << 40;
	return (int64_t)(v + (v >= 0 ? 0.5f : -0.5f));
}
#endif

void micarray_init(void *state)
{
	struct micarray *m = state;
	uint8_t *p = state;
	for (size_t i = 0; i < sizeof(*m); i++)
		p[i] = 0;
	m->set = (struct micarray_settings){ .directional = 1, .denoise_auto = 1, .strength = 40,
					     .layout = MICARRAY_LAYOUT_KEY4 };
	decim_design(m->fir, m->fir_q15);
#if MICARRAY_FLOAT
	fft_init(&m->fft);
	highpass_design(m->hp);
	array_reset(m);
#endif
}

void micarray_configure(void *state, const struct micarray_settings *settings)
{
	struct micarray *m = state;
	m->set = *settings;
	if (m->set.strength > 100)
		m->set.strength = 100;
	if (m->set.layout > MICARRAY_LAYOUT_KEY3_REF)
		m->set.layout = MICARRAY_LAYOUT_KEY4;
#if MICARRAY_FLOAT
	if (m->geo.nmics != (m->set.layout == MICARRAY_LAYOUT_KEY3_REF ? 3u : 4u))
		array_reset(m);
#endif
}

/* Average of the Key board mics with RAW_FRAC fractional bits. */
static int32_t raw_average(const struct micarray *m, const int32_t *frame)
{
	if (m->set.layout == MICARRAY_LAYOUT_KEY3_REF)
		return (int32_t)(((int64_t)frame[0] + frame[1] + frame[3]) * (1 << RAW_FRAC) / 3);
	return (frame[0] + frame[1] + frame[2] + frame[3]) * (1 << (RAW_FRAC - 2));
}

static unsigned process(struct micarray *m, const int32_t *in, const float *const comps[], unsigned ncomp,
			unsigned frames, int32_t *out, float *const comp_out[])
{
	unsigned produced = 0;
	(void)comps;
	(void)ncomp;
	(void)comp_out;
	for (unsigned f = 0; f < frames; f++) {
		const int32_t *frame = in + f * MICARRAY_CHANNELS;
		int64_t acc;
		const int ready = raw_decim_push(&m->raw, m->fir_q15, raw_average(m, frame), &acc);
#if MICARRAY_FLOAT
		struct stream *extra[MAX_COMPS];
		unsigned nextra = 0;
#ifdef MICARRAY_TEST
		for (; nextra < ncomp && nextra < MAX_COMPS; nextra++) {
			float x[MICARRAY_CHANNELS];
			for (unsigned ch = 0; ch < MICARRAY_CHANNELS; ch++)
				x[ch] = comps[nextra][f * MICARRAY_CHANNELS + ch] * (1.0f / 8388608);
			extra[nextra] = &m->comp[nextra];
			stream_push(extra[nextra], m->fir, x);
		}
#endif
		float x[MICARRAY_CHANNELS];
		for (unsigned ch = 0; ch < MICARRAY_CHANNELS; ch++)
			x[ch] = (float)frame[ch] * (1.0f / 8388608);
		if (stream_push(&m->mix, m->fir, x)) {
			if (m->mix.fill == HOP)
				array_hop(m, extra, nextra);
			const float y = stream_pop(&m->mix) * (8388608 * OUT_GAIN);
			for (unsigned e = 0; e < nextra; e++) {
				const float c = stream_pop(extra[e]) * (8388608 * OUT_GAIN);
				if (comp_out[e])
					comp_out[e][produced] = c;
			}
			if (m->set.directional)
				out[produced] = soft_limit(round_float(y));
		}
#endif
		if (ready) {
#if MICARRAY_FLOAT
			if (!m->set.directional)
#endif
				out[produced] = soft_limit((acc * OUT_GAIN_Q10) >> (15 + RAW_FRAC + 10));
			produced++;
		}
	}
	return produced;
}

unsigned micarray_process(void *state, const int32_t *in, unsigned frames, int32_t *out)
{
	return process(state, in, NULL, 0, frames, out, NULL);
}

#ifdef MICARRAY_TEST
unsigned micarray_test_process(void *state, const int32_t *in, const float *const comps[], unsigned ncomp,
			       unsigned frames, int32_t *out, float *const comp_out[])
{
	return process(state, in, comps, ncomp, frames, out, comp_out);
}
#endif

uint8_t micarray_effective_strength(const void *state)
{
	const struct micarray *m = state;
	return m->set.strength;
}

int micarray_full_supported(void)
{
	return MICARRAY_FLOAT;
}
