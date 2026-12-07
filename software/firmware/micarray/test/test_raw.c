/* Raw path: four-mic average, 48 to 16 kHz decimation, output gain and soft limit. */
#include "micarray.h"
#include "internal.h"
#include "check.h"
#include <math.h>
#include <stdlib.h>
#include <string.h>

#define FS 48000.0
#define FULL 8388607.0
#define GAIN_DB 24.0

static void *fresh(uint8_t layout)
{
	void *m = malloc(micarray_state_size());
	struct micarray_settings s = { .directional = 0, .denoise_auto = 1, .strength = 40, .layout = layout };
	micarray_init(m);
	micarray_configure(m, &s);
	return m;
}

/* Feed `seconds` of a sine on the channels in `mask`; return the output RMS of the last half. */
static double run_sine(void *m, double hz, double amp, unsigned mask, double seconds)
{
	const unsigned total = (unsigned)(seconds * FS) / 30 * 30;
	int32_t in[30 * 4], out[10];
	double sum = 0;
	unsigned count = 0;
	for (unsigned n = 0; n < total; n += 30) {
		for (unsigned f = 0; f < 30; f++) {
			const double v = amp * sin(2 * M_PI * hz * (n + f) / FS);
			for (unsigned c = 0; c < 4; c++)
				in[f * 4 + c] = (mask >> c & 1) ? (int32_t)lrint(v) : 0;
		}
		EXPECT(micarray_process(m, in, 30, out) == 10);
		for (unsigned i = 0; i < 10; i++) {
			EXPECT(out[i] <= 8388607 && out[i] >= -8388608);
			if (n >= total / 2) {
				sum += (double)out[i] * out[i];
				count++;
			}
		}
	}
	return sqrt(sum / count);
}

/* The folded FIR gives the direct convolution's integer result, and the
 * float taps it folds are exactly symmetric. */
static void folded_fir_exact(void)
{
	float h[DECIM_TAPS];
	int16_t q[DECIM_TAPS];
	decim_design(h, q);
	unsigned asym = 0;
	for (unsigned k = 0; k < DECIM_TAPS / 2; k++) {
		CHECK(h[k] == h[DECIM_TAPS - 1 - k]);
		asym += q[k] != q[DECIM_TAPS - 1 - k];
	}
	CHECK(asym <= 1); /* only the middle pair carries the rounding fix */
	int32_t x[DECIM_TAPS];
	unsigned seed = 7, bad = 0;
	for (unsigned trial = 0; trial < 2000; trial++) {
		for (unsigned k = 0; k < DECIM_TAPS; k++) {
			seed = seed * 1664525u + 1013904223u;
			/* full-scale 24-bit samples with 4 fraction bits, extremes included */
			x[k] = trial < 2 ? (trial ? -(1 << 27) : (1 << 27) - 1) : (int32_t)seed >> 4;
		}
		int64_t direct = 0;
		for (unsigned k = 0; k < DECIM_TAPS; k++)
			direct += (int64_t)q[k] * x[DECIM_TAPS - 1 - k];
		bad += raw_decim_dot(q, x) != direct;
	}
	printf("  folded FIR mismatches: %u of 2000\n", bad);
	CHECK(bad == 0);
}

static void passband_gain(void)
{
	void *m = fresh(MICARRAY_LAYOUT_KEY4);
	const double amp = 0.01 * FULL;
	const double rms = run_sine(m, 1000, amp, 0xf, 1.0);
	const double db = 20 * log10(rms * sqrt(2) / amp);
	CHECK_NEAR(db, GAIN_DB, 0.2);
	free(m);
}

static void stopband_rejected(void)
{
	void *m = fresh(MICARRAY_LAYOUT_KEY4);
	const double amp = 0.01 * FULL;
	const double rms = run_sine(m, 20000, amp, 0xf, 1.0);
	CHECK(20 * log10(rms * sqrt(2) / amp) <= GAIN_DB - 50);
	free(m);
}

static void full_scale_raw(void)
{
	void *m = fresh(MICARRAY_LAYOUT_KEY4);
	int32_t in[30 * 4], out[10];
	int32_t peak = 0;
	for (unsigned n = 0; n < 48000; n += 30) {
		for (unsigned f = 0; f < 30; f++)
			for (unsigned c = 0; c < 4; c++)
				in[f * 4 + c] = ((n + f) / 48) & 1 ? 8388607 : -8388608;
		micarray_process(m, in, 30, out);
		for (unsigned i = 0; i < 10; i++) {
			CHECK(out[i] <= 8388607 && out[i] >= -8388608);
			if (abs(out[i]) > peak)
				peak = abs(out[i]);
		}
	}
	CHECK(peak > 0.89 * FULL);
	free(m);
}

static void reference_mic_left_out(void)
{
	const double amp = 0.01 * FULL;
	void *m = fresh(MICARRAY_LAYOUT_KEY3_REF);
	/* Channel 2 holds the back reference mic in this layout. */
	CHECK(run_sine(m, 1000, amp, 1u << 2, 0.5) < 2.0);
	free(m);
	m = fresh(MICARRAY_LAYOUT_KEY3_REF);
	double db = 20 * log10(run_sine(m, 1000, amp, 1u << 0, 0.5) * sqrt(2) / amp);
	CHECK_NEAR(db, GAIN_DB - 20 * log10(3), 0.2);
	free(m);
	m = fresh(MICARRAY_LAYOUT_KEY4);
	db = 20 * log10(run_sine(m, 1000, amp, 1u << 2, 0.5) * sqrt(2) / amp);
	CHECK_NEAR(db, GAIN_DB - 20 * log10(4), 0.2);
	free(m);
}

int main(void)
{
	RUN(folded_fir_exact);
	RUN(passband_gain);
	RUN(stopband_rejected);
	RUN(full_scale_raw);
	RUN(reference_mic_left_out);
	return check_summary();
}
