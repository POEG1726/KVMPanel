/*
 * Scene simulator: synthetic speech from the Windows speech synthesizer at a
 * far point in front of the board, an RTX 5090 modelled as near-field point
 * sources 1-3 cm behind the board, and microphone self-noise.
 */
#include "sim.h"
#include "wav.h"
#include "micarray.h"
#include <math.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#ifndef SPEECH_PATH
#define SPEECH_PATH "../../../build/micarray/speech.wav"
#endif

#define FS 48000.0
#define C_SOUND 343.0
#define TAPS 24
#ifndef SIM_SEED
#define SIM_SEED 1
#endif

/* Key board coordinates in mm (PCB3), z = 0 on the board front. */
static const double key_mic[4][3] = {
	{ 45.762, 13.209, 0 }, /* ch0 U2 */
	{ 67.309, 1.779, 0 },  /* ch1 U3 */
	{ 2.668, 1.779, 0 },   /* ch2 U1 */
	{ 24.215, 13.209, 0 }, /* ch3 U13 */
};
/* Core U6 on the main board back, port facing the rear, in the same frame. */
static const double ref_mic[3] = { 39.96, 103.665, -1.0 };

struct sim_config sim_defaults(void)
{
	return (struct sim_config){ .seconds = 12, .az_deg = 45, .el_deg = 10, .dist_m = 0.8,
				    .move_at_s = -1, .snr_db = 0, .whine_db = -10,
				    .layout = MICARRAY_LAYOUT_KEY4, .seed = SIM_SEED };
}

static uint32_t rng_state;

static double uniform(void)
{
	rng_state ^= rng_state << 13;
	rng_state ^= rng_state >> 17;
	rng_state ^= rng_state << 5;
	return (rng_state + 0.5) / 4294967296.0;
}

static double gauss(void)
{
	return sqrt(-2 * log(uniform())) * cos(2 * M_PI * uniform());
}

/* Positions in metres relative to the Key 4-mic centre. */
static void mic_position(int layout, int ch, double p[3])
{
	const double *src = (layout == MICARRAY_LAYOUT_KEY3_REF && ch == 2) ? ref_mic : key_mic[ch];
	double cx = 0, cy = 0;
	for (int i = 0; i < 4; i++) {
		cx += key_mic[i][0] / 4;
		cy += key_mic[i][1] / 4;
	}
	p[0] = (src[0] - cx) * 1e-3;
	p[1] = (src[1] - cy) * 1e-3;
	p[2] = src[2] * 1e-3;
}

/* Add `gain * x` delayed by `delay` samples (fractional, windowed sinc) into y. */
static void add_delayed(float *y, unsigned stride, const float *x, unsigned n, double delay, double gain)
{
	const int whole = (int)floor(delay);
	const double frac = delay - whole;
	double h[TAPS];
	for (int k = 0; k < TAPS; k++) {
		const double t = k - (TAPS / 2 - 1) - frac;
		const double w = 0.5 + 0.5 * cos(M_PI * t / (TAPS / 2 + 1));
		h[k] = gain * (fabs(t) < 1e-9 ? 1 : sin(M_PI * t) / (M_PI * t)) * w;
	}
	const int base = whole - (TAPS / 2 - 1);
	for (unsigned i = 0; i < n; i++) {
		double acc = 0;
		for (int k = 0; k < TAPS; k++) {
			const long j = (long)i - base - k;
			if (j >= 0 && j < (long)n)
				acc += h[k] * x[j];
		}
		y[i * stride] += (float)acc;
	}
}

/* Board shadow: one-pole split at 2 kHz, high band scaled by `high`. */
static void shelf(float *dst, const float *x, unsigned n, double high)
{
	const double a = exp(-2 * M_PI * 2000 / FS);
	double low = 0;
	for (unsigned i = 0; i < n; i++) {
		low = (1 - a) * x[i] + a * low;
		dst[i] = (float)(low + high * (x[i] - low));
	}
}

static void propagate(float *dst, int layout, const float *sig, const float *shadowed, unsigned n,
		      const double src[3], int source_behind)
{
	for (int ch = 0; ch < 4; ch++) {
		double p[3];
		mic_position(layout, ch, p);
		const double r = sqrt((p[0] - src[0]) * (p[0] - src[0]) + (p[1] - src[1]) * (p[1] - src[1]) +
				      (p[2] - src[2]) * (p[2] - src[2]));
		const int mic_behind = p[2] < 0;
		add_delayed(dst + ch, 4, mic_behind == source_behind ? sig : shadowed, n, r / C_SOUND * FS, 1 / r);
	}
}

static double power(const float *x, unsigned n, unsigned stride, const float *mask)
{
	double sum = 0, count = 0;
	for (unsigned i = 0; i < n; i++) {
		if (mask && !mask[i])
			continue;
		sum += (double)x[i * stride] * x[i * stride];
		count++;
	}
	return count ? sum / count : 0;
}

static void speaker_at(double az, double el, double dist, double p[3])
{
	az *= M_PI / 180;
	el *= M_PI / 180;
	p[0] = dist * sin(az) * cos(el);
	p[1] = dist * sin(el);
	p[2] = dist * cos(az) * cos(el);
}

int sim_scene(const struct sim_config *c, struct sim_out *o)
{
	float *dry;
	unsigned rate = 0, len = wav_read_mono(SPEECH_PATH, &dry, &rate);
	if (!len || rate != 48000) {
		fprintf(stderr, "sim: need 48 kHz mono %s (run test/make_speech.ps1)\n", SPEECH_PATH);
		return -1;
	}
	const unsigned n = (unsigned)(c->seconds * FS) / 30 * 30;
	memset(o, 0, sizeof(*o));
	o->frames = n;
	float *s = calloc(n, sizeof(float)), *tmp = calloc(n, sizeof(float)), *tmp2 = calloc(n, sizeof(float));
	o->mix = calloc((size_t)n * 4, sizeof(float));
	o->speech = calloc((size_t)n * 4, sizeof(float));
	o->noise = calloc((size_t)n * 4, sizeof(float));
	o->center = calloc(n, sizeof(float));
	o->active = calloc(n, sizeof(float));
	rng_state = c->seed * 2654435761u + 1;
	for (unsigned i = 0; i < n; i++)
		s[i] = dry[i % len];
	free(dry);

	/* Speech activity from 20 ms energy above -35 dB of the loudest block. */
	const unsigned block = 960;
	double peak = 0;
	for (unsigned b = 0; b + block <= n; b += block)
		peak = fmax(peak, power(s + b, block, 1, NULL));
	for (unsigned b = 0; b < n; b += block) {
		const unsigned m = b + block <= n ? block : n - b;
		const float on = power(s + b, m, 1, NULL) > peak * 3.16e-4;
		for (unsigned i = 0; i < m; i++)
			o->active[b + i] = on;
	}

	/* Speech: one position, or two cross-faded over 50 ms. */
	shelf(tmp, s, n, 0.316);
	double p1[3], p2[3];
	speaker_at(c->az_deg, c->el_deg, c->dist_m, p1);
	if (c->move_at_s < 0) {
		propagate(o->speech, c->layout, s, tmp, n, p1, 0);
	} else {
		speaker_at(c->az2_deg, c->el2_deg, c->dist_m, p2);
		float *a = calloc((size_t)n * 4, sizeof(float)), *b2 = calloc((size_t)n * 4, sizeof(float));
		propagate(a, c->layout, s, tmp, n, p1, 0);
		propagate(b2, c->layout, s, tmp, n, p2, 0);
		const double t0 = c->move_at_s * FS, fade = 0.05 * FS;
		for (unsigned i = 0; i < n; i++) {
			double g = (i - t0) / fade;
			g = g < 0 ? 0 : g > 1 ? 1 : g;
			for (int ch = 0; ch < 4; ch++)
				o->speech[i * 4 + ch] = (float)((1 - g) * a[i * 4 + ch] + g * b2[i * 4 + ch]);
		}
		free(a);
		free(b2);
	}
	const double center_r = c->dist_m;
	add_delayed(o->center, 1, s, n, center_r / C_SOUND * FS, 1 / center_r);

	/* GPU airflow: nine pink, low-passed point sources 1-3 cm behind the board. */
	float *gpu = calloc((size_t)n * 4, sizeof(float));
	for (int k = 0; k < 9; k++) {
		double b0 = 0, b1 = 0, b2 = 0, lp = 0;
		const double a = exp(-2 * M_PI * 3000 / FS);
		for (unsigned i = 0; i < n; i++) {
			const double w = gauss();
			b0 = 0.99765 * b0 + w * 0.0990460;
			b1 = 0.96300 * b1 + w * 0.2965164;
			b2 = 0.57000 * b2 + w * 1.0526913;
			lp = (1 - a) * (b0 + b1 + b2 + w * 0.1848) + a * lp;
			tmp2[i] = (float)lp;
		}
		shelf(tmp, tmp2, n, 0.5);
		const double src[3] = { (k % 3 - 1) * 0.05, (k / 3 - 1) * 0.04, -0.01 * (1 + k % 3) };
		propagate(gpu, c->layout, tmp2, tmp, n, src, 1);
	}
	const double airflow = power(gpu, n, 4, NULL);
	/* Three fans: blade-pass harmonics with slowly drifting speed. */
	float *tonal = calloc((size_t)n * 4, sizeof(float));
	for (int f = 0; f < 3; f++) {
		const double f0 = 160 + 25 * f, drift = 0.1, period = 7 + 2 * f;
		double phase[7];
		for (int h = 1; h <= 6; h++)
			phase[h] = 2 * M_PI * uniform();
		double acc = 0;
		for (unsigned i = 0; i < n; i++) {
			const double t = i / FS;
			acc += 2 * M_PI * f0 * (1 + drift * sin(2 * M_PI * t / period)) / FS;
			double v = 0;
			for (int h = 1; h <= 6; h++)
				v += sin(h * acc + phase[h]) / h;
			tmp2[i] = (float)v;
		}
		shelf(tmp, tmp2, n, 0.5);
		const double src[3] = { (f - 1) * 0.08, -0.02, -0.025 };
		propagate(tonal, c->layout, tmp2, tmp, n, src, 1);
	}
	const double tonal_gain = sqrt(0.5 * airflow / power(tonal, n, 4, NULL));
	for (unsigned i = 0; i < n * 4; i++)
		gpu[i] += (float)(tonal_gain * tonal[i]);
	free(tonal);
	if (c->whine_db > -60) {
		float *whine = calloc((size_t)n * 4, sizeof(float));
		double acc = 0;
		for (unsigned i = 0; i < n; i++) {
			const double t = i / FS;
			acc += 2 * M_PI * (4000 + 1500 * sin(2 * M_PI * t / 11)) / FS;
			tmp2[i] = (float)(sin(acc) + 0.2 * sin(2 * acc));
		}
		shelf(tmp, tmp2, n, 0.5);
		const double src[3] = { 0.01, -0.03, -0.012 };
		propagate(whine, c->layout, tmp2, tmp, n, src, 1);
		const double g = sqrt(power(gpu, n, 4, NULL) * pow(10, c->whine_db / 10) / power(whine, n, 4, NULL));
		for (unsigned i = 0; i < n * 4; i++)
			gpu[i] += (float)(g * whine[i]);
		free(whine);
	}

	/* Levels: speech -71 dBFS at the centre (60 dB SPL at -37 dBFS/94 dB SPL). */
	double sp = 0, np = 0;
	for (int ch = 0; ch < 4; ch++) {
		if (c->layout == MICARRAY_LAYOUT_KEY3_REF && ch == 2)
			continue;
		sp += power(o->speech + ch, n, 4, o->active);
		np += power(gpu + ch, n, 4, NULL);
	}
	const double speech_gain = pow(10, -71 / 20.0) / sqrt(power(o->center, n, 1, o->active));
	sp *= speech_gain * speech_gain;
	const double noise_gain = sqrt(sp / np / pow(10, c->snr_db / 10));
	/* Self-noise: 30 dB SPL, 30 dB under the speech level. */
	const double floor_rms = pow(10, -101 / 20.0);
	for (unsigned i = 0; i < n; i++) {
		o->center[i] *= (float)speech_gain;
		for (int ch = 0; ch < 4; ch++) {
			const unsigned j = i * 4 + ch;
			o->speech[j] *= (float)speech_gain;
			o->noise[j] = (float)(noise_gain * gpu[j] + floor_rms * gauss());
			o->mix[j] = o->speech[j] + o->noise[j];
		}
	}
	free(gpu);
	free(s);
	free(tmp);
	free(tmp2);
	return 0;
}

void sim_free(struct sim_out *o)
{
	free(o->mix);
	free(o->speech);
	free(o->noise);
	free(o->center);
	free(o->active);
	memset(o, 0, sizeof(*o));
}
