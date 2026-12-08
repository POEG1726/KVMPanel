/* Generate replay vectors for the HiFi4 simulator: the default scene cut to
 * 4 s per layout, the library run on the host in 10 ms chunks, and the exact
 * int32 input and output written raw little-endian, as HiFi4 is. */
#include "scene.h"
#include <math.h>
#include <stdio.h>
#include <stdlib.h>

#ifndef VECTORS_DIR
#define VECTORS_DIR "../../../build/micarray/vectors"
#endif

static int dump(const char *dir, const char *name, const void *p, size_t bytes)
{
	char path[256];
	snprintf(path, sizeof(path), "%s/%s", dir, name);
	FILE *f = fopen(path, "wb");
	if (!f) {
		printf("vectors: cannot write %s\n", path);
		return 1;
	}
	const size_t w = fwrite(p, 1, bytes, f);
	if (fclose(f) || w != bytes) {
		printf("vectors: short write %s\n", path);
		return 1;
	}
	return 0;
}

static int case_files(const char *dir, const char *name, const struct micarray_settings *set,
                      const struct sim_out *s)
{
	const unsigned n = s->frames;
	int32_t *in = malloc(sizeof(int32_t) * n * 4), *out = malloc(sizeof(int32_t) * (n / 3));
	if (!in || !out) {
		printf("vectors: out of memory\n");
		free(in);
		free(out);
		return 1;
	}
	for (unsigned i = 0; i < n * 4; i++)
		in[i] = (int32_t)lrintf(s->mix[i] * SCALE);
	void *m = malloc(micarray_state_size());
	micarray_init(m);
	micarray_configure(m, set);
	unsigned got = 0;
	for (unsigned off = 0; off + CHUNK <= n; off += CHUNK)
		got += micarray_process(m, in + off * 4, CHUNK, out + got);
	free(m);
	char nm[64];
	int err = 0;
	snprintf(nm, sizeof(nm), "%s.in", name);
	err |= dump(dir, nm, in, (size_t)n * 4 * sizeof(int32_t));
	snprintf(nm, sizeof(nm), "%s.out", name);
	err |= dump(dir, nm, out, (size_t)got * sizeof(int32_t));
	snprintf(nm, sizeof(nm), "%s.cfg", name);
	char path[256];
	snprintf(path, sizeof(path), "%s/%s", dir, nm);
	FILE *f = fopen(path, "w");
	if (!f) {
		printf("vectors: cannot write %s\n", path);
		err = 1;
	} else {
		fprintf(f, "directional=%u denoise_auto=%u strength=%u layout=%u\n", (unsigned)set->directional,
			(unsigned)set->denoise_auto, (unsigned)set->strength, (unsigned)set->layout);
		if (fclose(f))
			err = 1;
	}
	printf("%s: %u frames in, %u samples out\n", name, n, got);
	free(in);
	free(out);
	return err;
}

int main(int argc, char **argv)
{
	const char *dir = argc > 1 ? argv[1] : VECTORS_DIR;
	static const struct {
		const char *name;
		struct micarray_settings set;
	} runs[] = {
		{ "raw", { 0, 0, 0, MICARRAY_LAYOUT_KEY4, MICARRAY_POSTFILTER_WIENER } },
		{ "s0", { 1, 0, 0, MICARRAY_LAYOUT_KEY4, MICARRAY_POSTFILTER_WIENER } },
		{ "s40", { 1, 0, 40, MICARRAY_LAYOUT_KEY4, MICARRAY_POSTFILTER_WIENER } },
		{ "auto", { 1, 1, 40, MICARRAY_LAYOUT_KEY4, MICARRAY_POSTFILTER_WIENER } },
		{ "ref", { 1, 1, 40, MICARRAY_LAYOUT_KEY3_REF, MICARRAY_POSTFILTER_WIENER } },
	};
	int err = 0, have = -1;
	struct sim_out s;
	for (unsigned i = 0; i < sizeof(runs) / sizeof(runs[0]); i++) {
		if (have != (int)runs[i].set.layout) {
			if (have >= 0)
				sim_free(&s);
			struct sim_config c = sim_defaults();
			c.seconds = 4;
			c.layout = runs[i].set.layout;
			if (sim_scene(&c, &s))
				return 1;
			have = (int)runs[i].set.layout;
		}
		err |= case_files(dir, runs[i].name, &runs[i].set, &s);
	}
	if (have >= 0)
		sim_free(&s);
	return err != 0;
}
