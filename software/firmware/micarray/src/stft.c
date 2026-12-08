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
#if MICARRAY_NDSP
#include <xtensa/tie/xt_FP.h>
#endif

#if MICARRAY_FLOAT
void stream_reset(struct stream *s)
{
	uint8_t *p = (uint8_t *)s;
	for (size_t i = 0; i < sizeof(*s); i++)
		p[i] = 0;
	s->fifo_n = HOP;
}

int stream_push(struct stream *s, const fold_taps fir, const float x[MICARRAY_CHANNELS])
{
	for (unsigned ch = 0; ch < MICARRAY_CHANNELS; ch++)
		s->hist[s->pos][ch] = s->hist[s->pos + DECIM_TAPS][ch] = x[ch];
	s->pos = s->pos + 1 == DECIM_TAPS ? 0 : s->pos + 1;
	if (++s->phase < MICARRAY_DECIMATION)
		return 0;
	s->phase = 0;
	/* hist[pos .. pos + TAPS) runs oldest to newest. The taps are exactly
	 * symmetric, so tap k serves rows k and 71 - k. Each row gets its own
	 * multiply-add into separate sums for even/odd k and near/far row: no
	 * add feeds a multiply-add, which on xt-clang chains the float-pair ops
	 * into one recurrence. On the HiFi4 channels 0-1 and 2-3 share the two
	 * float lanes. Both builds add in the same order. */
	const float (*x0)[MICARRAY_CHANNELS] = &s->hist[s->pos];
	float acc[MICARRAY_CHANNELS] __attribute__((aligned(8)));
#if MICARRAY_NDSP
	const xtfloatx2 *restrict ph = (const xtfloatx2 *)fir[0];
	const xtfloatx2 *restrict pl = (const xtfloatx2 *)x0[0];		/* rows k, k + 1 */
	const xtfloatx2 *restrict pg = (const xtfloatx2 *)x0[DECIM_TAPS - 1]; /* rows 71 - k, 70 - k */
	xtfloatx2 el01 = XT_ZERO_SX2(), el23 = XT_ZERO_SX2(), eg01 = XT_ZERO_SX2(), eg23 = XT_ZERO_SX2();
	xtfloatx2 ol01 = XT_ZERO_SX2(), ol23 = XT_ZERO_SX2(), og01 = XT_ZERO_SX2(), og23 = XT_ZERO_SX2();
	for (int k = 0; k < FOLD_TAPS; k += 2) {
		const xtfloatx2 he = XT_LSX2I(ph, 0), ho = XT_LSX2I(ph, 8);
		XT_MADD_SX2(el01, he, XT_LSX2I(pl, 0));
		XT_MADD_SX2(el23, he, XT_LSX2I(pl, 8));
		XT_MADD_SX2(ol01, ho, XT_LSX2I(pl, 16));
		XT_MADD_SX2(ol23, ho, XT_LSX2I(pl, 24));
		XT_MADD_SX2(eg01, he, XT_LSX2I(pg, 0));
		XT_MADD_SX2(eg23, he, XT_LSX2I(pg, 8));
		XT_MADD_SX2(og01, ho, XT_LSX2I(pg, -16));
		XT_MADD_SX2(og23, ho, XT_LSX2I(pg, -8));
		ph += 2;
		pl += 4;
		pg -= 4;
	}
	/* Stored back, the lanes come out in memory order like the history. */
	XT_SSX2I(XT_ADD_SX2(XT_ADD_SX2(el01, eg01), XT_ADD_SX2(ol01, og01)), (xtfloatx2 *)acc, 0);
	XT_SSX2I(XT_ADD_SX2(XT_ADD_SX2(el23, eg23), XT_ADD_SX2(ol23, og23)), (xtfloatx2 *)acc, 8);
#else
	for (unsigned ch = 0; ch < MICARRAY_CHANNELS; ch++) {
		float el = 0, eg = 0, ol = 0, og = 0;
		for (int k = 0; k < FOLD_TAPS; k += 2) {
			el += fir[k][0] * x0[k][ch];
			ol += fir[k + 1][0] * x0[k + 1][ch];
			eg += fir[k][0] * x0[DECIM_TAPS - 1 - k][ch];
			og += fir[k + 1][0] * x0[DECIM_TAPS - 2 - k][ch];
		}
		acc[ch] = (el + eg) + (ol + og);
	}
#endif
	for (unsigned ch = 0; ch < MICARRAY_CHANNELS; ch++)
		s->frame[ch][HOP + s->fill] = acc[ch];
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
