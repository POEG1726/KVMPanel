/* Run the library over a simulated scene and measure the result. */
#ifndef MICARRAY_SCENE_H
#define MICARRAY_SCENE_H

#include "micarray.h"
#include "sim.h"
#include <stdint.h>

#define CHUNK 480 /* 10 ms at 48 kHz */
#define SCALE 8388608.0f
#define LATENCY 512 /* STFT path delay at 16 kHz */
#define LAG48 (36 + 3 * LATENCY) /* decimation and STFT delay in 48 kHz samples */

struct run {
	unsigned n;     /* 16 kHz output samples */
	int32_t *out;
	float *comp[2]; /* speech and noise outputs when requested */
	float *az;      /* direction after each 10 ms chunk */
	unsigned chunks;
	uint8_t strength; /* effective strength after the last chunk */
};

void process_scene(const struct sim_out *s, const struct micarray_settings *set, int with_comps, struct run *r);
void run_free(struct run *r);

/* Float decimation and the output high-pass of the library, for single-mic
 * and centre references, so gains compare the spatial processing only. */
float *decimate(const float *x, unsigned stride, unsigned n);

int is_active(const struct sim_out *s, long i48);
/* SNR in dB from 3 s on: speech while active over noise everywhere. */
double snr_db(const struct sim_out *s, const float *speech, const float *noise, unsigned n, long lag48);
/* Best SDR of @speech against the decimated centre reference near LATENCY. */
double speech_sdr(const struct sim_out *s, const float *speech, unsigned n, int *lag);
/* SDR at lag LATENCY allowing one fixed complex gain per bin (a 512-tap
 * filter, as in BSS Eval): an equaliser is not distortion, time-varying
 * suppression of the speech is. */
double speech_sdr_eq(const struct sim_out *s, const float *speech, unsigned n);

#endif
