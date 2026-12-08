/* Array path: direction tracking and MVDR on the simulated case scene. */
#include "check.h"
#include "internal.h"
#include "scene.h"
#include <math.h>
#include <stdlib.h>
#include <string.h>

/* The tracker reports the lateral angle asin(u_x), which is what a planar
 * array measures; at 10 deg elevation it differs from azimuth by < 1 deg. */
static float lateral_deg(float az, float el)
{
	return (float)(asin(sin(az * M_PI / 180) * cos(el * M_PI / 180)) * 180 / M_PI);
}

static void doa_converges(void)
{
	struct sim_config c = sim_defaults();
	struct sim_out s;
	CHECK(sim_scene(&c, &s) == 0);
	struct micarray_settings set = { 1, 0, 0, MICARRAY_LAYOUT_KEY4, MICARRAY_POSTFILTER_WIENER };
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
	struct micarray_settings set = { 1, 0, 0, MICARRAY_LAYOUT_KEY4, MICARRAY_POSTFILTER_WIENER };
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
	struct micarray_settings set = { 1, 0, 0, MICARRAY_LAYOUT_KEY4, MICARRAY_POSTFILTER_WIENER };
	struct run r;
	process_scene(&s, &set, 1, &r);

	float *ms = decimate(s.speech, 4, s.frames), *mn = decimate(s.noise, 4, s.frames);
	const double single = snr_db(&s, ms, mn, s.frames / 3, 36);
	const double array = snr_db(&s, r.comp[0], r.comp[1], r.n, LAG48);

	int best_lag;
	const double best = speech_sdr(&s, r.comp[0], r.n, &best_lag);
	printf("  single mic SNR %.1f dB, array %.1f dB (gain %.1f dB), speech SDR %.1f dB at lag %d\n", single,
	       array, array - single, best, best_lag);
	free(ms);
	free(mn);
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
	struct micarray_settings set = { 1, 0, 0, MICARRAY_LAYOUT_KEY4, MICARRAY_POSTFILTER_WIENER };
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
