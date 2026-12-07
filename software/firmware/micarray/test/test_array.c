/* Array path: direction tracking and MVDR on the simulated case scene. */
#include "check.h"
#include "internal.h"
#include "sim.h"
#include <math.h>
#include <stdlib.h>
#include <string.h>

#define CHUNK 480 /* 10 ms at 48 kHz */
#define SCALE 8388608.0f
#define LATENCY 512 /* STFT path delay at 16 kHz */

struct run {
	unsigned n;     /* 16 kHz output samples */
	int32_t *out;
	float *comp[2]; /* speech and noise outputs when requested */
	float *az;      /* direction after each 10 ms chunk */
	unsigned chunks;
};

static void process_scene(const struct sim_out *s, const struct micarray_settings *set, int with_comps,
			  struct run *r)
{
	void *m = malloc(micarray_state_size());
	micarray_init(m);
	micarray_configure(m, set);
	const unsigned n = s->frames;
	int32_t *in = malloc(sizeof(int32_t) * n * 4);
	float *sp = malloc(sizeof(float) * n * 4), *no = malloc(sizeof(float) * n * 4);
	for (unsigned i = 0; i < n * 4; i++) {
		in[i] = (int32_t)lrintf(s->mix[i] * SCALE);
		sp[i] = s->speech[i] * SCALE;
		no[i] = (float)in[i] - sp[i]; /* the parts sum exactly to the input */
	}
	memset(r, 0, sizeof(*r));
	r->out = calloc(n / 3, sizeof(int32_t));
	r->chunks = n / CHUNK;
	r->az = calloc(r->chunks, sizeof(float));
	if (with_comps)
		for (int k = 0; k < 2; k++)
			r->comp[k] = calloc(n / 3, sizeof(float));
	for (unsigned c = 0; c < r->chunks; c++) {
		const unsigned off = c * CHUNK;
		float *co[2] = { r->comp[0] ? r->comp[0] + r->n : NULL, r->comp[1] ? r->comp[1] + r->n : NULL };
		if (with_comps) {
			const float *ci[2] = { sp + off * 4, no + off * 4 };
			r->n += micarray_test_process(m, in + off * 4, ci, 2, CHUNK, r->out + r->n, co);
		} else {
			r->n += micarray_process(m, in + off * 4, CHUNK, r->out + r->n);
		}
		float el;
		doa_direction(m, &r->az[c], &el);
	}
	free(in);
	free(sp);
	free(no);
	free(m);
}

static void run_free(struct run *r)
{
	free(r->out);
	free(r->comp[0]);
	free(r->comp[1]);
	free(r->az);
}

/* Float decimation and the output high-pass of the library, for single-mic
 * and centre references, so gains compare the spatial processing only. */
static float *decimate(const float *x, unsigned stride, unsigned n)
{
	float h[DECIM_TAPS];
	int16_t q[DECIM_TAPS];
	struct biquad bq[2];
	struct highpass hp = { { { 0 } } };
	decim_design(h, q);
	highpass_design(bq);
	float *y = calloc(n / 3, sizeof(float));
	for (unsigned j = 0; j < n / 3; j++) {
		double acc = 0;
		for (int k = 0; k < DECIM_TAPS; k++) {
			const long i = (long)j * 3 + 2 - k;
			if (i >= 0)
				acc += h[k] * x[i * stride];
		}
		y[j] = highpass_run(bq, &hp, (float)(acc * SCALE * OUT_GAIN));
	}
	return y;
}

/* The tracker reports the lateral angle asin(u_x), which is what a planar
 * array measures; at 10 deg elevation it differs from azimuth by < 1 deg. */
static float lateral_deg(float az, float el)
{
	return (float)(asin(sin(az * M_PI / 180) * cos(el * M_PI / 180)) * 180 / M_PI);
}

static int is_active(const struct sim_out *s, long i48)
{
	return i48 >= 0 && i48 < (long)s->frames && s->active[i48] > 0;
}

/* SNR in dB from 3 s on: speech while active over noise everywhere. */
static double snr_db(const struct sim_out *s, const float *speech, const float *noise, unsigned n, long lag48)
{
	double ps = 0, pn = 0, cs = 0, cn = 0;
	for (unsigned j = 16000 * 3; j < n; j++) {
		if (is_active(s, (long)j * 3 - lag48)) {
			ps += (double)speech[j] * speech[j];
			cs++;
		}
		pn += (double)noise[j] * noise[j];
		cn++;
	}
	return 10 * log10((ps / cs) / (pn / cn));
}

static void doa_converges(void)
{
	struct sim_config c = sim_defaults();
	struct sim_out s;
	CHECK(sim_scene(&c, &s) == 0);
	struct micarray_settings set = { 1, 0, 0, MICARRAY_LAYOUT_KEY4 };
	struct run r;
	process_scene(&s, &set, 0, &r);
	const float truth = lateral_deg(c.az_deg, c.el_deg);
	float worst = 0;
	for (unsigned k = 300; k < r.chunks; k++)
		worst = fmaxf(worst, fabsf(r.az[k] - truth));
	printf("  azimuth after 3 s: final %.0f deg, worst error %.1f deg\n", r.az[r.chunks - 1], worst);
	run_free(&r);
	sim_free(&s);
	CHECK(worst < 10);
}

static void speaker_moves(void)
{
	struct sim_config c = sim_defaults();
	c.move_at_s = 5;
	c.az2_deg = -30;
	c.el2_deg = 10;
	struct sim_out s;
	CHECK(sim_scene(&c, &s) == 0);
	struct micarray_settings set = { 1, 0, 0, MICARRAY_LAYOUT_KEY4 };
	struct run r;
	process_scene(&s, &set, 0, &r);
	const float truth = lateral_deg(c.az2_deg, c.el2_deg);
	float worst = 0;
	unsigned broadside = 0, settled = 0;
	for (unsigned k = 500; k < r.chunks; k++) {
		if (k < 700 && fabsf(r.az[k]) < 10)
			broadside++;
		if (!settled && fabsf(r.az[k] - truth) < 10)
			settled = k;
		if (k >= 700)
			worst = fmaxf(worst, fabsf(r.az[k] - truth));
	}
	printf("  moved to -30 deg: within 10 deg after %.2f s, worst after 7 s %.1f deg, near broadside %.2f s\n",
	       settled ? (settled - 500) / 100.0 : -1.0, worst, broadside / 100.0);
	run_free(&r);
	sim_free(&s);
	CHECK(worst < 10);
	CHECK(broadside <= 50);
}

static void mvdr_gain(void)
{
	struct sim_config c = sim_defaults();
	struct sim_out s;
	CHECK(sim_scene(&c, &s) == 0);
	struct micarray_settings set = { 1, 0, 0, MICARRAY_LAYOUT_KEY4 };
	struct run r;
	process_scene(&s, &set, 1, &r);

	float *ms = decimate(s.speech, 4, s.frames), *mn = decimate(s.noise, 4, s.frames);
	const double single = snr_db(&s, ms, mn, s.frames / 3, 36);
	const double array = snr_db(&s, r.comp[0], r.comp[1], r.n, 36 + 3 * LATENCY);

	float *ref = decimate(s.center, 1, s.frames);
	double best = -100;
	int best_lag = 0;
	for (int lag = LATENCY - 12; lag <= LATENCY + 12; lag++) {
		double ry = 0, rr = 0, yy = 0;
		for (unsigned j = 16000 * 3; j + 1600 < r.n; j++) {
			ry += (double)r.comp[0][j] * ref[j - lag];
			rr += (double)ref[j - lag] * ref[j - lag];
			yy += (double)r.comp[0][j] * r.comp[0][j];
		}
		const double g = ry / rr, err = yy - 2 * g * ry + g * g * rr;
		const double sdr = 10 * log10(g * g * rr / err);
		if (sdr > best) {
			best = sdr;
			best_lag = lag;
		}
	}
	printf("  single mic SNR %.1f dB, array %.1f dB (gain %.1f dB), speech SDR %.1f dB at lag %d\n", single,
	       array, array - single, best, best_lag);
	free(ms);
	free(mn);
	free(ref);
	run_free(&r);
	sim_free(&s);
	CHECK(array - single >= 4);
	CHECK(best >= 15);
}

static void s0_is_linear(void)
{
	struct sim_config c = sim_defaults();
	c.seconds = 6;
	struct sim_out s;
	CHECK(sim_scene(&c, &s) == 0);
	struct micarray_settings set = { 1, 0, 0, MICARRAY_LAYOUT_KEY4 };
	struct run r;
	process_scene(&s, &set, 1, &r);
	double e = 0, p = 0;
	for (unsigned j = 0; j < r.n; j++) {
		const double d = r.out[j] - ((double)r.comp[0][j] + r.comp[1][j]);
		e += d * d;
		p += (double)r.out[j] * r.out[j];
	}
	const double db = 10 * log10(e / p);
	printf("  component sum vs mix: %.1f dB\n", db);
	run_free(&r);
	sim_free(&s);
	CHECK(p > 0);
	CHECK(db < -80);
}

int main(void)
{
	RUN(doa_converges);
	RUN(speaker_moves);
	RUN(mvdr_gain);
	RUN(s0_is_linear);
	return check_summary();
}
