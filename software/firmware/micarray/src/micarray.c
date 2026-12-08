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

/* Restart direction, covariance and cancellation for the current layout. The streams keep running, so the output has no gap. */
static void array_retune(struct micarray *m)
{
	geometry_set(&m->geo, m->set.layout);
	spp_reset(&m->spp);
	whine_reset(&m->whine);
	doa_reset(&m->doa, &m->geo);
	point_steering(m);
	mvdr_reset(&m->mvdr, &m->geo, m->d);
}

static void array_reset(struct micarray *m)
{
	stream_reset(&m->mix);
#ifdef MICARRAY_TEST
	for (unsigned c = 0; c < MAX_COMPS; c++)
		stream_reset(&m->comp[c]);
#endif
	postfilter_reset(&m->post);
#if MICARRAY_GTCRN
	neural_reset(&m->nn);
#endif
	m->fade = m->set.directional ? 1.0f : 0.0f;
	array_retune(m);
}

static float strength_now(const struct micarray *m)
{
	return m->set.denoise_auto ? m->post.s_auto : m->set.strength * 0.01f;
}

static void post_apply(const struct micarray *m, cf Y[NBINS])
{
#if MICARRAY_GTCRN
	if (m->set.postfilter == MICARRAY_POSTFILTER_GTCRN) {
		neural_apply(&m->nn, Y);
		return;
	}
#endif
	postfilter_apply(&m->post, Y);
}

/* One hop: weights from the mix, then the same weights on every stream. */
static void array_hop(struct micarray *m, struct stream *const extra[], unsigned nextra)
{
	cf Y[NBINS];
	for (unsigned ch = 0; ch < MICARRAY_CHANNELS; ch++)
		stream_analyze(&m->fft, &m->mix, ch, m->X[ch]);
	/* Presence from the delay-and-sum beam towards the tracked direction. */
	const float inv = 1.0f / (float)m->geo.nkey;
	for (unsigned k = 0; k < NBINS; k++) {
		cf y = { 0, 0 };
		for (unsigned s = 0; s < m->geo.nkey; s++) {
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
	/* The Wiener post-filter always runs: it supplies the automatic strength
	 * and the whine notch, and stays current for a switch back to it. */
	postfilter_update(&m->post, Y, &m->whine, strength_now(m));
#if MICARRAY_GTCRN
	if (m->set.postfilter == MICARRAY_POSTFILTER_GTCRN)
		neural_update(&m->nn, Y, &m->post, &m->whine, strength_now(m));
#endif
	post_apply(m, Y);
	stream_synth(&m->fft, m->hp, &m->mix, Y);
	for (unsigned e = 0; e < nextra; e++) {
		for (unsigned ch = 0; ch < MICARRAY_CHANNELS; ch++)
			stream_analyze(&m->fft, extra[e], ch, m->X[ch]);
		mvdr_apply(&m->mvdr, &m->geo, (const cf(*)[NBINS])m->X, Y);
		post_apply(m, Y);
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

/* Delay the raw path by the STFT latency and cross-fade between the paths
 * over one hop when the directional setting changes. */
static int32_t blend(struct micarray *m, int32_t raw, float y)
{
	const int32_t delayed = m->raw_delay[m->raw_pos];
	m->raw_delay[m->raw_pos] = raw;
	m->raw_pos = m->raw_pos + 1 == FRAME_N ? 0 : m->raw_pos + 1;
	if (m->set.directional && m->fade < 1)
		m->fade = m->fade + 1.0f / HOP < 1 ? m->fade + 1.0f / HOP : 1;
	else if (!m->set.directional && m->fade > 0)
		m->fade = m->fade - 1.0f / HOP > 0 ? m->fade - 1.0f / HOP : 0;
	if (m->fade >= 1)
		return soft_limit(round_float(y));
	if (m->fade <= 0)
		return soft_limit(delayed);
	return soft_limit(round_float(m->fade * y + (1 - m->fade) * (float)delayed));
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
	float h[DECIM_TAPS];
	decim_design(h, m->fir_q15);
	for (unsigned k = 0; k < FOLD_TAPS; k++)
		m->fir[k][0] = m->fir[k][1] = h[k];
#if MICARRAY_FLOAT
	fft_init(&m->fft);
	highpass_design(m->hp);
	array_reset(m);
#endif
}

void micarray_configure(void *state, const struct micarray_settings *settings)
{
	struct micarray *m = state;
#if MICARRAY_FLOAT
	const uint8_t layout = m->set.layout;
#endif
#if MICARRAY_FLOAT && MICARRAY_GTCRN
	const uint8_t postfilter = m->set.postfilter;
#endif
	/* Field by field: GCC turns a struct copy into a memcpy call, which the
	 * -nostdlib firmware does not have. */
	m->set.directional = settings->directional;
	m->set.denoise_auto = settings->denoise_auto;
	m->set.strength = settings->strength;
	m->set.layout = settings->layout;
	m->set.postfilter = settings->postfilter;
	if (m->set.strength > 100)
		m->set.strength = 100;
	if (m->set.layout > MICARRAY_LAYOUT_KEY3_REF)
		m->set.layout = MICARRAY_LAYOUT_KEY4;
	if (m->set.postfilter != MICARRAY_POSTFILTER_GTCRN || !micarray_postfilter_supported())
		m->set.postfilter = MICARRAY_POSTFILTER_WIENER;
#if MICARRAY_FLOAT
	if (m->set.layout != layout)
		array_retune(m);
#endif
#if MICARRAY_FLOAT && MICARRAY_GTCRN
	/* GTCRN restarts from empty caches. Wiener kept running meanwhile. */
	if (m->set.postfilter == MICARRAY_POSTFILTER_GTCRN && postfilter != MICARRAY_POSTFILTER_GTCRN)
		neural_reset(&m->nn);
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
		float x[MICARRAY_CHANNELS], y = 0;
		for (unsigned ch = 0; ch < MICARRAY_CHANNELS; ch++)
			x[ch] = (float)frame[ch] * (1.0f / 8388608);
		if (stream_push(&m->mix, m->fir, x)) {
			if (m->mix.fill == HOP)
				array_hop(m, extra, nextra);
			y = stream_pop(&m->mix) * (8388608 * OUT_GAIN);
			for (unsigned e = 0; e < nextra; e++) {
				const float c = stream_pop(extra[e]) * (8388608 * OUT_GAIN);
				if (comp_out[e])
					comp_out[e][produced] = c;
			}
		}
#endif
		if (ready) {
			const int32_t raw = (int32_t)((acc * OUT_GAIN_Q10) >> (15 + RAW_FRAC + 10));
#if MICARRAY_FLOAT
			out[produced] = blend(m, raw, y);
#else
			out[produced] = soft_limit(raw);
#endif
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
#if MICARRAY_FLOAT
	if (!m->set.directional)
		return 0;
	if (m->set.denoise_auto)
		return (uint8_t)(m->post.s_auto * 100 + 0.5f);
	return m->set.strength;
#else
	(void)m;
	return 0;
#endif
}

int micarray_full_supported(void)
{
	return MICARRAY_FLOAT;
}

int micarray_postfilter_supported(void)
{
	return MICARRAY_FLOAT && MICARRAY_GTCRN;
}

uint8_t micarray_postfilter_active(const void *state)
{
	const struct micarray *m = state;
	return m->set.postfilter;
}
