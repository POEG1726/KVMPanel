// SPDX-License-Identifier: GPL-2.0-only
/*
 * stft.c
 * Created on Dec 7, 2026
 * Author: @POEG1726
 *
 * Float decimation to 16 kHz, analysis framing and overlap-add synthesis.
 * The output queue starts with one hop of silence, so the STFT path is
 * FRAME_N samples behind its input.
 */

#include "internal.h"

#if MICARRAY_FLOAT
void stream_reset(struct stream *s)
{
	uint8_t *p = (uint8_t *)s;
	for (size_t i = 0; i < sizeof(*s); i++)
		p[i] = 0;
	s->fifo_n = HOP;
}

int stream_push(struct stream *s, const float *fir, const float x[MICARRAY_CHANNELS])
{
	for (unsigned ch = 0; ch < MICARRAY_CHANNELS; ch++)
		s->hist[ch][s->pos] = s->hist[ch][s->pos + DECIM_TAPS] = x[ch];
	s->pos = s->pos + 1 == DECIM_TAPS ? 0 : s->pos + 1;
	if (++s->phase < MICARRAY_DECIMATION)
		return 0;
	s->phase = 0;
	/* The float taps are exactly symmetric: fold them, half the multiplies. */
	for (unsigned ch = 0; ch < MICARRAY_CHANNELS; ch++) {
		const float *x0 = &s->hist[ch][s->pos];
		float acc = 0;
		for (int k = 0; k < DECIM_TAPS / 2; k++)
			acc += fir[k] * (x0[DECIM_TAPS - 1 - k] + x0[k]);
		s->frame[ch][HOP + s->fill] = acc;
	}
	s->fill++;
	return 1;
}

void stream_analyze(const struct fft *f, const struct stream *s, unsigned ch, cf X[NBINS])
{
	float x[FRAME_N];
	for (unsigned n = 0; n < FRAME_N; n++)
		x[n] = s->frame[ch][n] * f->win[n];
	fft_forward(f, x, X);
}

void highpass_design(struct biquad bq[2])
{
	/* Butterworth pole pairs for fourth order: Q = 0.5412 and 1.3066. */
	static const float q[2] = { 0.54119610f, 1.30656296f };
	const float w0 = MA_2PI * HP_HZ / MICARRAY_OUT_HZ, c = ma_cosf(w0), sn = ma_sinf(w0);
	for (unsigned i = 0; i < 2; i++) {
		const float alpha = sn / (2 * q[i]), a0 = 1 + alpha;
		bq[i].b0 = (1 + c) * 0.5f / a0;
		bq[i].b1 = -(1 + c) / a0;
		bq[i].b2 = (1 + c) * 0.5f / a0;
		bq[i].a1 = -2 * c / a0;
		bq[i].a2 = (1 - alpha) / a0;
	}
}

/* Transposed direct form II. */
float highpass_run(const struct biquad bq[2], struct highpass *h, float x)
{
	for (unsigned i = 0; i < 2; i++) {
		const struct biquad *b = &bq[i];
		const float y = b->b0 * x + h->z[i][0];
		h->z[i][0] = b->b1 * x - b->a1 * y + h->z[i][1];
		h->z[i][1] = b->b2 * x - b->a2 * y;
		x = y;
	}
	return x;
}

void stream_synth(const struct fft *f, const struct biquad hp[2], struct stream *s, const cf Y[NBINS])
{
	float y[FRAME_N];
	fft_inverse(f, Y, y);
	for (unsigned n = 0; n < HOP; n++) {
		const unsigned slot = (s->fifo_r + s->fifo_n) % (2 * HOP);
		s->fifo[slot] = highpass_run(hp, &s->hp, s->ola[n] + y[n] * f->win[n]);
		s->fifo_n++;
		s->ola[n] = y[HOP + n] * f->win[HOP + n];
	}
	for (unsigned ch = 0; ch < MICARRAY_CHANNELS; ch++)
		for (unsigned n = 0; n < HOP; n++)
			s->frame[ch][n] = s->frame[ch][HOP + n];
	s->fill = 0;
}

float stream_pop(struct stream *s)
{
	if (!s->fifo_n)
		return 0;
	const float v = s->fifo[s->fifo_r];
	s->fifo_r = (s->fifo_r + 1) % (2 * HOP);
	s->fifo_n--;
	return v;
}
#endif
