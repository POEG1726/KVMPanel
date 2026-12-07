/* Scene runner and measurements shared by the array tests. */
#include "scene.h"
#include "internal.h"
#include <math.h>
#include <stdlib.h>
#include <string.h>

void process_scene(const struct sim_out *s, const struct micarray_settings *set, int with_comps, struct run *r)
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
	r->strength = micarray_effective_strength(m);
	free(in);
	free(sp);
	free(no);
	free(m);
}

void run_free(struct run *r)
{
	free(r->out);
	free(r->comp[0]);
	free(r->comp[1]);
	free(r->az);
}

float *decimate(const float *x, unsigned stride, unsigned n)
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

int is_active(const struct sim_out *s, long i48)
{
	return i48 >= 0 && i48 < (long)s->frames && s->active[i48] > 0;
}

double snr_db(const struct sim_out *s, const float *speech, const float *noise, unsigned n, long lag48)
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

double speech_sdr(const struct sim_out *s, const float *speech, unsigned n, int *lag)
{
	float *ref = decimate(s->center, 1, s->frames);
	double best = -100;
	for (int l = LATENCY - 12; l <= LATENCY + 12; l++) {
		double ry = 0, rr = 0, yy = 0;
		for (unsigned j = 16000 * 3; j + 1600 < n; j++) {
			ry += (double)speech[j] * ref[j - l];
			rr += (double)ref[j - l] * ref[j - l];
			yy += (double)speech[j] * speech[j];
		}
		const double g = ry / rr, err = yy - 2 * g * ry + g * g * rr;
		const double sdr = 10 * log10(g * g * rr / err);
		if (sdr > best) {
			best = sdr;
			*lag = l;
		}
	}
	free(ref);
	return best;
}

double speech_sdr_eq(const struct sim_out *s, const float *speech, unsigned n)
{
	float *ref = decimate(s->center, 1, s->frames);
	struct fft f;
	fft_init(&f);
	float win[FRAME_N], a[FRAME_N], b[FRAME_N];
	for (unsigned i = 0; i < FRAME_N; i++)
		win[i] = 0.5f - 0.5f * cosf(2 * (float)M_PI * i / FRAME_N);
	static double cr[NBINS], ci[NBINS], rr[NBINS], yy[NBINS];
	memset(cr, 0, sizeof(cr));
	memset(ci, 0, sizeof(ci));
	memset(rr, 0, sizeof(rr));
	memset(yy, 0, sizeof(yy));
	for (unsigned t = 16000 * 3; t + FRAME_N <= n; t += HOP) {
		cf Y[NBINS], R[NBINS];
		for (unsigned i = 0; i < FRAME_N; i++) {
			a[i] = speech[t + i] * win[i];
			b[i] = ref[t + i - LATENCY] * win[i];
		}
		fft_forward(&f, a, Y);
		fft_forward(&f, b, R);
		for (unsigned k = 0; k < NBINS; k++) {
			cr[k] += (double)Y[k].re * R[k].re + (double)Y[k].im * R[k].im;
			ci[k] += (double)Y[k].im * R[k].re - (double)Y[k].re * R[k].im;
			rr[k] += (double)R[k].re * R[k].re + (double)R[k].im * R[k].im;
			yy[k] += (double)Y[k].re * Y[k].re + (double)Y[k].im * Y[k].im;
		}
	}
	double target = 0, err = 0;
	for (unsigned k = 0; k < NBINS; k++) {
		if (!(rr[k] > 0))
			continue;
		const double t = (cr[k] * cr[k] + ci[k] * ci[k]) / rr[k];
		target += t;
		err += yy[k] - t;
	}
	free(ref);
	return 10 * log10(target / err);
}
