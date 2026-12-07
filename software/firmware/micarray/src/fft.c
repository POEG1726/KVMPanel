// SPDX-License-Identifier: GPL-2.0-only
/*
 * fft.c
 * Created on Dec 7, 2026
 * Author: @POEG1726
 *
 * 512-point real FFT through a 256-point radix-2 complex FFT.
 */

#include "internal.h"

#if MICARRAY_FLOAT
#define HALF (FRAME_N / 2)

void fft_init(struct fft *f)
{
	for (unsigned k = 0; k < HALF; k++) {
		const float a = MA_2PI * (float)k / FRAME_N;
		f->tw[k] = (cf){ ma_cosf(a), -ma_sinf(a) };
		unsigned r = 0;
		for (unsigned b = 1, v = k; b < HALF; b <<= 1, v >>= 1)
			r = (r << 1) | (v & 1);
		f->rev[k] = (uint16_t)r;
	}
	for (unsigned n = 0; n < FRAME_N; n++)
		f->win[n] = ma_sinf(MA_PI * (float)n / FRAME_N);
}

static void cfft(const struct fft *f, cf *z, int inverse)
{
	for (unsigned i = 0; i < HALF; i++) {
		const unsigned j = f->rev[i];
		if (j > i) {
			const cf t = z[i];
			z[i] = z[j];
			z[j] = t;
		}
	}
	for (unsigned len = 2; len <= HALF; len <<= 1) {
		const unsigned half = len / 2, step = FRAME_N / len;
		for (unsigned i = 0; i < HALF; i += len) {
			for (unsigned k = 0; k < half; k++) {
				cf w = f->tw[k * step];
				if (inverse)
					w.im = -w.im;
				const cf a = z[i + k], b = z[i + k + half];
				const cf t = { b.re * w.re - b.im * w.im, b.re * w.im + b.im * w.re };
				z[i + k] = (cf){ a.re + t.re, a.im + t.im };
				z[i + k + half] = (cf){ a.re - t.re, a.im - t.im };
			}
		}
	}
}

void fft_forward(const struct fft *f, const float x[FRAME_N], cf X[NBINS])
{
	cf z[HALF];
	for (unsigned n = 0; n < HALF; n++)
		z[n] = (cf){ x[2 * n], x[2 * n + 1] };
	cfft(f, z, 0);
	X[0] = (cf){ z[0].re + z[0].im, 0 };
	X[HALF] = (cf){ z[0].re - z[0].im, 0 };
	for (unsigned k = 1; k < HALF; k++) {
		const cf a = z[k], b = { z[HALF - k].re, -z[HALF - k].im };
		const cf e = { 0.5f * (a.re + b.re), 0.5f * (a.im + b.im) };
		/* o = (a - b) / 2j */
		const cf o = { 0.5f * (a.im - b.im), -0.5f * (a.re - b.re) };
		const cf w = f->tw[k];
		X[k] = (cf){ e.re + w.re * o.re - w.im * o.im, e.im + w.re * o.im + w.im * o.re };
	}
}

void fft_inverse(const struct fft *f, const cf X[NBINS], float x[FRAME_N])
{
	cf z[HALF];
	for (unsigned k = 0; k < HALF; k++) {
		const cf a = X[k], b = { X[HALF - k].re, -X[HALF - k].im };
		const cf e = { 0.5f * (a.re + b.re), 0.5f * (a.im + b.im) };
		const cf h = { 0.5f * (a.re - b.re), 0.5f * (a.im - b.im) };
		const cf w = { f->tw[k].re, -f->tw[k].im };
		const cf o = { h.re * w.re - h.im * w.im, h.re * w.im + h.im * w.re };
		z[k] = (cf){ e.re - o.im, e.im + o.re };
	}
	cfft(f, z, 1);
	const float scale = 1.0f / HALF;
	for (unsigned n = 0; n < HALF; n++) {
		x[2 * n] = z[n].re * scale;
		x[2 * n + 1] = z[n].im * scale;
	}
}
#endif
