/* Render the default scene for listening: raw, s = 0, s = 0.4 and automatic,
 * as 16 kHz WAV files in the build directory. */
#include "scene.h"
#include "wav.h"
#include <stdio.h>
#include <stdlib.h>

#ifndef RENDER_DIR
#define RENDER_DIR "../../../build/micarray"
#endif
#ifndef TEST_POSTFILTER
#define TEST_POSTFILTER MICARRAY_POSTFILTER_WIENER
#endif

int main(void)
{
	struct sim_config c = sim_defaults();
	struct sim_out s;
	if (sim_scene(&c, &s))
		return 1;
	static const struct {
		const char *name;
		struct micarray_settings set;
	} runs[] = {
		{ "raw", { 0, 0, 0, MICARRAY_LAYOUT_KEY4, TEST_POSTFILTER } },
		{ "s0", { 1, 0, 0, MICARRAY_LAYOUT_KEY4, TEST_POSTFILTER } },
		{ "s40", { 1, 0, 40, MICARRAY_LAYOUT_KEY4, TEST_POSTFILTER } },
		{ "auto", { 1, 1, 40, MICARRAY_LAYOUT_KEY4, TEST_POSTFILTER } },
	};
	for (unsigned i = 0; i < sizeof(runs) / sizeof(runs[0]); i++) {
		struct run r;
		process_scene(&s, &runs[i].set, 0, &r);
		float *f = malloc(sizeof(float) * r.n);
		for (unsigned j = 0; j < r.n; j++)
			f[j] = (float)r.out[j] / SCALE;
		char path[256];
		snprintf(path, sizeof(path), "%s/out_%s.wav", RENDER_DIR, runs[i].name);
		const int err = wav_write(path, f, r.n, 1, 16000);
		printf("%s%s\n", err ? "failed: " : "", path);
		free(f);
		run_free(&r);
		if (err)
			return 1;
	}
	sim_free(&s);
	return 0;
}
