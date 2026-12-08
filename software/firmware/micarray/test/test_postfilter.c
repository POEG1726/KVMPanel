/* Reference cancellation, post-filter, adaptive strength, whine notch and
 * the behaviour around settings changes and broken inputs. */
#include "check.h"
#include "internal.h"
#include "scene.h"
#include <math.h>
#include <stdlib.h>
#include <string.h>

#define FULL 8388607.0

/* `make neural` runs these tests on the GTCRN post-filter. */
#ifndef TEST_POSTFILTER
#define TEST_POSTFILTER MICARRAY_POSTFILTER_WIENER
#endif

static struct micarray_settings manual(uint8_t strength, uint8_t layout)
{
	return (struct micarray_settings){ .directional = 1, .denoise_auto = 0, .strength = strength,
					   .layout = layout, .postfilter = TEST_POSTFILTER };
}

/* Noise output power where the speech has been silent for at least 50 ms around. */
static double pause_noise_power(const struct sim_out *s, const struct run *r)
{
	double p = 0;
	unsigned c = 0;
	for (unsigned j = 16000 * 3; j < r->n; j++) {
		const long i = (long)j * 3 - LAG48;
		if (is_active(s, i) || is_active(s, i - 2400) || is_active(s, i + 2400))
			continue;
		p += (double)r->comp[1][j] * r->comp[1][j];
		c++;
	}
	return p / c;
}

static void strength_monotonic(void)
{
	struct sim_config c = sim_defaults();
	struct sim_out s;
	CHECK(sim_scene(&c, &s) == 0);
	static const uint8_t strengths[] = { 0, 40, 80, 100 };
	double att[4], p0 = 0;
	for (unsigned i = 0; i < 4; i++) {
		struct micarray_settings set = manual(strengths[i], MICARRAY_LAYOUT_KEY4);
		struct run r;
		process_scene(&s, &set, 1, &r);
		const double p = pause_noise_power(&s, &r);
		if (!i)
			p0 = p;
		att[i] = 10 * log10(p0 / p);
		run_free(&r);
	}
	printf("  noise in pauses vs s=0: s=0.4 %.1f dB, s=0.8 %.1f dB, s=1 %.1f dB\n", att[1], att[2], att[3]);
	sim_free(&s);
	CHECK(att[1] > att[0] && att[2] > att[1] && att[3] > att[2]);
	CHECK(att[3] >= 15);
}

/* At 10 dB, where the automatic strength settles near 0.4. */
static void speech_kept(void)
{
	struct sim_config c = sim_defaults();
	c.snr_db = 10;
	struct sim_out s;
	CHECK(sim_scene(&c, &s) == 0);
	struct micarray_settings set = manual(40, MICARRAY_LAYOUT_KEY4);
	struct run r;
	process_scene(&s, &set, 1, &r);
	const double sdr = speech_sdr_eq(&s, r.comp[0], r.n);
	printf("  speech SDR at s=0.4 (per-bin fixed gain allowed): %.1f dB\n", sdr);
	run_free(&r);
	sim_free(&s);
	CHECK(sdr >= 10);
}

/* Noise power on the simulated whine (+-1 bin) and on broadband bins more
 * than 1 kHz from it, 500-7000 Hz, from 3 s on. A Hann window keeps the
 * leakage of the neighbouring bins out of the notch. */
static void whine_powers(const float *x, unsigned n, double *pw, double *pb)
{
	struct fft f;
	float win[FRAME_N];
	fft_init(&f);
	for (unsigned i = 0; i < FRAME_N; i++)
		win[i] = 0.5f - 0.5f * cosf(2 * (float)M_PI * i / FRAME_N);
	*pw = *pb = 0;
	for (unsigned t = 16000 * 3; t + FRAME_N <= n; t += HOP) {
		float fr[FRAME_N];
		cf X[NBINS];
		for (unsigned i = 0; i < FRAME_N; i++)
			fr[i] = x[t + i] * win[i];
		fft_forward(&f, fr, X);
		const double ts = (t + FRAME_N / 2.0 - LATENCY) / 16000.0;
		const int kw = (int)lround((4000 + 1500 * sin(2 * M_PI * ts / 11)) / 31.25);
		for (int k = 16; k <= 224; k++) {
			const double p = (double)X[k].re * X[k].re + (double)X[k].im * X[k].im;
			if (abs(k - kw) <= 1)
				*pw += p;
			else if (abs(k - kw) > 32)
				*pb += p;
		}
	}
}

static void whine_notch(void)
{
	struct sim_config c = sim_defaults();
	struct sim_out s;
	CHECK(sim_scene(&c, &s) == 0);
	double pw[2], pb[2];
	static const uint8_t strengths[] = { 0, 80 };
	for (unsigned i = 0; i < 2; i++) {
		struct micarray_settings set = manual(strengths[i], MICARRAY_LAYOUT_KEY4);
		struct run r;
		process_scene(&s, &set, 1, &r);
		whine_powers(r.comp[1], r.n, &pw[i], &pb[i]);
		run_free(&r);
	}
	const double whine = 10 * log10(pw[0] / pw[1]), broad = 10 * log10(pb[0] / pb[1]);
	printf("  s=0.8 attenuation: whine %.1f dB, broadband %.1f dB\n", whine, broad);
	sim_free(&s);
	CHECK(whine - broad >= 6);
}

/* U6 and U1 share a slot, so the board carries one or the other: compare
 * the two fittings in the same room, each with its matching layout. */
static void ref_helps(void)
{
	double snr[2];
	static const uint8_t layouts[2] = { MICARRAY_LAYOUT_KEY3_REF, MICARRAY_LAYOUT_KEY4 };
	for (unsigned i = 0; i < 2; i++) {
		struct sim_config c = sim_defaults();
		c.layout = layouts[i];
		struct sim_out s;
		CHECK(sim_scene(&c, &s) == 0);
		struct micarray_settings set = manual(0, layouts[i]);
		struct run r;
		process_scene(&s, &set, 1, &r);
		snr[i] = snr_db(&s, r.comp[0], r.comp[1], r.n, LAG48);
		run_free(&r);
		sim_free(&s);
	}
	printf("  U6 fitted (key3_ref) SNR %.1f dB, U1 fitted (key4) %.1f dB\n", snr[0], snr[1]);
	CHECK(snr[0] - snr[1] >= 3);
}

static void auto_tracks_snr(void)
{
	static const float snr[] = { 20, -5 };
	uint8_t got[2];
	for (unsigned i = 0; i < 2; i++) {
		struct sim_config c = sim_defaults();
		c.snr_db = snr[i];
		struct sim_out s;
		CHECK(sim_scene(&c, &s) == 0);
		struct micarray_settings set = { 1, 1, 40, MICARRAY_LAYOUT_KEY4, TEST_POSTFILTER };
		struct run r;
		process_scene(&s, &set, 0, &r);
		got[i] = r.strength;
		run_free(&r);
		sim_free(&s);
	}
	printf("  automatic strength: %u at 20 dB, %u at -5 dB\n", got[0], got[1]);
	CHECK(got[0] <= 30);
	CHECK(got[1] >= 60);
}

struct step {
	unsigned chunk;
	struct micarray_settings set;
};

/* Process the scene, applying each step's settings before its chunk; mark[i]
 * receives the output index where step i took effect. */
static unsigned run_steps(const struct sim_out *s, const struct step *st, unsigned nst, unsigned lead_zero_chunks,
			  int32_t *out, unsigned *mark)
{
	void *m = malloc(micarray_state_size());
	micarray_init(m);
	micarray_configure(m, &st[0].set);
	const unsigned chunks = lead_zero_chunks + s->frames / CHUNK;
	int32_t *in = calloc((size_t)chunks * CHUNK * 4, sizeof(int32_t));
	for (unsigned i = 0; i < s->frames / CHUNK * CHUNK * 4; i++)
		in[lead_zero_chunks * CHUNK * 4 + i] = (int32_t)lrintf(s->mix[i] * SCALE);
	unsigned n = 0, next = 1;
	mark[0] = 0;
	for (unsigned c = 0; c < chunks; c++) {
		if (next < nst && st[next].chunk == c) {
			micarray_configure(m, &st[next].set);
			mark[next++] = n;
		}
		n += micarray_process(m, in + (size_t)c * CHUNK * 4, CHUNK, out + n);
	}
	free(in);
	free(m);
	return n;
}

static int output_lag(const struct sim_out *s, const int32_t *y, unsigned n)
{
	float *f = malloc(sizeof(float) * n);
	for (unsigned j = 0; j < n; j++)
		f[j] = (float)y[j];
	int lag;
	speech_sdr(s, f, n, &lag);
	free(f);
	return lag;
}

static void switch_mid_stream(void)
{
	struct sim_config c = sim_defaults();
	struct sim_out s;
	CHECK(sim_scene(&c, &s) == 0);
	const unsigned n = s.frames / 3;
	int32_t *p = malloc(sizeof(int32_t) * n), *r = malloc(sizeof(int32_t) * n), *y = malloc(sizeof(int32_t) * n);
	const struct micarray_settings on = manual(40, MICARRAY_LAYOUT_KEY4), ref = manual(40, MICARRAY_LAYOUT_KEY3_REF);
	struct micarray_settings off = on;
	off.directional = 0;
	const struct step sp[] = { { 0, on } }, sr[] = { { 0, off } };
	const struct step sy[] = { { 0, on }, { 400, off }, { 600, on }, { 800, ref }, { 1000, on } };
	unsigned mark[5];
	CHECK(run_steps(&s, sp, 1, 0, p, mark) == n);
	CHECK(run_steps(&s, sr, 1, 0, r, mark) == n);
	CHECK(run_steps(&s, sy, 5, 0, y, mark) == n);

	const int lag_p = output_lag(&s, p, n), lag_r = output_lag(&s, r, n);
	printf("  lag directional %d, raw %d\n", lag_p, lag_r);
	CHECK(abs(lag_p - lag_r) <= 1);

	/* Directional off and on: the pure outputs outside a 256-sample fade,
	 * and a value between them inside it. */
	unsigned bad = 0;
	for (unsigned j = 0; j < mark[3]; j++) {
		const int32_t lo = p[j] < r[j] ? p[j] : r[j], hi = p[j] < r[j] ? r[j] : p[j];
		const int in_off = j >= mark[1] + HOP && j < mark[2];
		const int fading = (j >= mark[1] && j < mark[1] + HOP) || (j >= mark[2] && j < mark[2] + HOP);
		if (fading ? (y[j] < lo - 1 || y[j] > hi + 1) : y[j] != (in_off ? r[j] : p[j]))
			bad++;
	}
	printf("  samples off the expected output: %u\n", bad);
	CHECK(bad == 0);

	/* Layout changes: no gap longer than one hop and no peak above the steady run. */
	double rms = 0;
	int32_t peak = 0;
	for (unsigned j = 16000; j < n; j++) {
		rms += (double)p[j] * p[j];
		peak = abs(p[j]) > peak ? abs(p[j]) : peak;
	}
	rms = sqrt(rms / (n - 16000));
	unsigned run = 0, longest = 0;
	int32_t near = 0;
	for (unsigned j = 16000; j < n; j++) {
		run = fabs((double)y[j]) < 1e-3 * rms ? run + 1 : 0;
		longest = run > longest ? run : longest;
		if (j >= mark[3] && j < mark[3] + 1600)
			near = abs(y[j]) > near ? abs(y[j]) : near;
	}
	printf("  longest quiet run %u samples; peak after layout change %.1f dB re steady peak\n", longest,
	       20 * log10((double)near / peak));
	CHECK(longest <= HOP);
	CHECK(near <= peak);
	free(p);
	free(r);
	free(y);
	sim_free(&s);
}

/* 10 log10 of the difference over the reference, samples [from, to). */
static double residual_db(const int32_t *y, const int32_t *ref, unsigned from, unsigned to)
{
	double d = 0, e = 0;
	for (unsigned j = from; j < to; j++) {
		d += ((double)y[j] - ref[j]) * ((double)y[j] - ref[j]);
		e += (double)ref[j] * ref[j];
	}
	return d > 0 ? 10 * log10(d / e) : -300;
}

static int32_t peak_of(const int32_t *y, unsigned from, unsigned to)
{
	int32_t peak = 0;
	for (unsigned j = from; j < to; j++)
		peak = abs(y[j]) > peak ? abs(y[j]) : peak;
	return peak;
}

/* The post-filter setting is sanitised and reported. */
static void postfilter_setting(void)
{
	void *m = malloc(micarray_state_size());
	micarray_init(m);
	CHECK(micarray_postfilter_supported() == MICARRAY_GTCRN);
	CHECK(micarray_postfilter_active(m) == MICARRAY_POSTFILTER_WIENER);
	struct micarray_settings set = manual(40, MICARRAY_LAYOUT_KEY4);
	set.postfilter = MICARRAY_POSTFILTER_GTCRN;
	micarray_configure(m, &set);
	CHECK(micarray_postfilter_active(m) == (MICARRAY_GTCRN ? MICARRAY_POSTFILTER_GTCRN : MICARRAY_POSTFILTER_WIENER));
	set.postfilter = 7;
	micarray_configure(m, &set);
	CHECK(micarray_postfilter_active(m) == MICARRAY_POSTFILTER_WIENER);
	free(m);
}

#if MICARRAY_GTCRN
/* Wiener to GTCRN and back mid-stream, and GTCRN restarting from a reset. */
static void postfilter_switch(void)
{
	struct sim_config c = sim_defaults();
	struct sim_out s;
	CHECK(sim_scene(&c, &s) == 0);
	const unsigned n = s.frames / 3;
	int32_t *w = malloc(sizeof(int32_t) * n), *g = malloc(sizeof(int32_t) * n);
	int32_t *y = malloc(sizeof(int32_t) * n), *z = malloc(sizeof(int32_t) * n);
	struct micarray_settings wi = manual(40, MICARRAY_LAYOUT_KEY4), nn = wi;
	wi.postfilter = MICARRAY_POSTFILTER_WIENER;
	nn.postfilter = MICARRAY_POSTFILTER_GTCRN;
	const struct step sw[] = { { 0, wi } }, sg[] = { { 0, nn } };
	const struct step sy[] = { { 0, wi }, { 400, nn }, { 800, wi } };
	const struct step sz[] = { { 0, nn }, { 200, wi }, { 400, nn }, { 800, wi } };
	unsigned mark[4], mz[4];
	CHECK(run_steps(&s, sw, 1, 0, w, mark) == n);
	CHECK(run_steps(&s, sg, 1, 0, g, mark) == n);
	CHECK(run_steps(&s, sz, 4, 0, z, mz) == n);
	CHECK(run_steps(&s, sy, 3, 0, y, mark) == n);

	/* Before the switch the output is the Wiener run's; with GTCRN it is not. */
	unsigned before = 0;
	for (unsigned j = 0; j < mark[1]; j++)
		before += y[j] != w[j];
	const double on = residual_db(y, w, mark[1] + 2 * HOP, mark[2]);
	/* Back on Wiener: only the overlap-add and high-pass tails differ. */
	const double back = residual_db(y, w, mark[2] + 8000, n);
	/* GTCRN selected again starts from the same reset as a first selection. */
	const double reset = residual_db(z, y, mark[1] + HOP, mark[2]);
	const int32_t steady = peak_of(w, 16000, n) > peak_of(g, 16000, n) ? peak_of(w, 16000, n) : peak_of(g, 16000, n);
	const int32_t near1 = peak_of(y, mark[1], mark[1] + 1600), near2 = peak_of(y, mark[2], mark[2] + 1600);
	printf("  before switch %u samples differ; GTCRN vs Wiener %.1f dB; back on Wiener after 0.5 s %.1f dB\n",
	       before, on, back);
	printf("  reselected GTCRN vs first selection %.1f dB; peaks after the switches %.1f / %.1f dB re steady\n",
	       reset, 20 * log10((double)near1 / steady), 20 * log10((double)near2 / steady));
	CHECK(before == 0);
	CHECK(on > -20);
	CHECK(back < -60);
	CHECK(reset < -60);
	CHECK(near1 <= steady && near2 <= steady);
	free(w);
	free(g);
	free(y);
	free(z);
	sim_free(&s);
}
#else
/* Without MICARRAY_GTCRN a GTCRN request leaves the Wiener output bit for bit. */
static void postfilter_switch(void)
{
	struct sim_config c = sim_defaults();
	struct sim_out s;
	CHECK(sim_scene(&c, &s) == 0);
	const unsigned n = s.frames / 3;
	int32_t *w = malloc(sizeof(int32_t) * n), *y = malloc(sizeof(int32_t) * n);
	struct micarray_settings wi = manual(40, MICARRAY_LAYOUT_KEY4), nn = wi;
	nn.postfilter = MICARRAY_POSTFILTER_GTCRN;
	const struct step sw[] = { { 0, wi } }, sy[] = { { 0, wi }, { 400, nn }, { 800, wi } };
	unsigned mark[3];
	CHECK(run_steps(&s, sw, 1, 0, w, mark) == n);
	CHECK(run_steps(&s, sy, 3, 0, y, mark) == n);
	unsigned bad = 0;
	for (unsigned j = 0; j < n; j++)
		bad += y[j] != w[j];
	printf("  GTCRN requested without MICARRAY_GTCRN: %u samples differ from Wiener\n", bad);
	CHECK(bad == 0);
	free(w);
	free(y);
	sim_free(&s);
}
#endif

static double rms_from(const int32_t *y, unsigned from, unsigned n)
{
	double e = 0;
	for (unsigned j = from; j < n; j++)
		e += (double)y[j] * y[j];
	return sqrt(e / (n - from));
}

static void dead_channel(void)
{
	struct sim_config c = sim_defaults();
	struct sim_out s;
	CHECK(sim_scene(&c, &s) == 0);
	const unsigned lead = 100, n = s.frames / 3, total = n + lead * CHUNK / 3;
	int32_t *ok = malloc(sizeof(int32_t) * total), *y = malloc(sizeof(int32_t) * total);
	const struct step st[] = { { 0, { 1, 1, 40, MICARRAY_LAYOUT_KEY4, TEST_POSTFILTER } } };
	unsigned mark[1];
	run_steps(&s, st, 1, lead, ok, mark);
	for (unsigned i = 0; i < s.frames; i++)
		s.mix[i * 4 + 2] = 0;
	CHECK(run_steps(&s, st, 1, lead, y, mark) == total);
	int32_t quiet = 0, peak = 0;
	for (unsigned j = 0; j < lead * CHUNK / 3; j++)
		quiet = abs(y[j]) > quiet ? abs(y[j]) : quiet;
	for (unsigned j = 0; j < total; j++)
		peak = abs(y[j]) > peak ? abs(y[j]) : peak;
	const double from = total - 6 * 16000, level = 20 * log10(rms_from(y, from, total) / rms_from(ok, from, total));
	printf("  silent input peak %d; dead U1: peak %.1f dBFS, level %.1f dB re all mics\n", quiet,
	       20 * log10(peak / FULL), level);
	CHECK(quiet <= 16);
	CHECK(peak < 0.99 * FULL);
	for (unsigned j = 0; j < total; j++)
		CHECK(y[j] <= 8388607 && y[j] >= -8388607);
	free(ok);
	free(y);
	sim_free(&s);
}

static void clip_guard(void)
{
	struct sim_config c = sim_defaults();
	struct sim_out s;
	CHECK(sim_scene(&c, &s) == 0);
	const unsigned lead = 200, n = s.frames / 3, total = n + lead * CHUNK / 3;
	int32_t *ok = malloc(sizeof(int32_t) * total), *y = malloc(sizeof(int32_t) * total);
	const struct micarray_settings set = { 1, 1, 100, MICARRAY_LAYOUT_KEY4, TEST_POSTFILTER };
	void *m[2] = { malloc(micarray_state_size()), malloc(micarray_state_size()) };
	int32_t in[CHUNK * 4];
	unsigned got[2] = { 0, 0 };
	uint32_t seed = 7;
	for (unsigned k = 0; k < 2; k++) {
		micarray_init(m[k]);
		micarray_configure(m[k], &set);
	}
	/* Two seconds at full scale (a square wave and clipped noise), then the scene. */
	for (unsigned ch = 0; ch < lead; ch++) {
		for (unsigned f = 0; f < CHUNK; f++)
			for (unsigned i = 0; i < 4; i++) {
				seed = seed * 1664525u + 1013904223u;
				const int square = ((ch * CHUNK + f) / 48) & 1;
				in[f * 4 + i] = ch < lead / 2 ? (square ? 8388607 : -8388608)
							      : ((seed >> 31) ? 8388607 : -8388608);
			}
		got[0] += micarray_process(m[0], in, CHUNK, y + got[0]);
		memset(in, 0, sizeof(in));
		got[1] += micarray_process(m[1], in, CHUNK, ok + got[1]);
	}
	for (unsigned ch = 0; ch < s.frames / CHUNK; ch++) {
		for (unsigned i = 0; i < CHUNK * 4; i++)
			in[i] = (int32_t)lrintf(s.mix[ch * CHUNK * 4 + i] * SCALE);
		got[0] += micarray_process(m[0], in, CHUNK, y + got[0]);
		got[1] += micarray_process(m[1], in, CHUNK, ok + got[1]);
	}
	CHECK(got[0] == total && got[1] == total);
	int32_t peak = 0;
	for (unsigned j = 0; j < lead * CHUNK / 3; j++)
		peak = abs(y[j]) > peak ? abs(y[j]) : peak;
	const double from = total - 6 * 16000, level = 20 * log10(rms_from(y, from, total) / rms_from(ok, from, total));
	printf("  peak during full scale %.2f dBFS; level 6 s later %.1f dB re a clean start\n", 20 * log10(peak / FULL),
	       level);
	CHECK(peak <= 8388607);
	CHECK(peak > 0.5 * FULL);
	CHECK(fabs(level) <= 3);
	free(m[0]);
	free(m[1]);
	free(ok);
	free(y);
	sim_free(&s);
}

int main(void)
{
	RUN(strength_monotonic);
	RUN(speech_kept);
	RUN(whine_notch);
	RUN(ref_helps);
	RUN(auto_tracks_snr);
	RUN(switch_mid_stream);
	RUN(postfilter_setting);
	RUN(postfilter_switch);
	RUN(dead_channel);
	RUN(clip_guard);
	return check_summary();
}
