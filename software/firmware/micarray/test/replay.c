/* Replay the PC-generated vectors (test/vectors.c) and compare: the raw path
 * is fixed point and must match bit-exactly, the float beamformer path gets
 * a -40 dB residual budget because the HiFi4 rounds differently. The library
 * float math stands in for libm, and file I/O works on xt-run through
 * semihosting. No scene generation here: that is what made the simulator
 * runs slow. */
#include "scene.h"
#include "internal.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static const char *cases[] = { "raw", "s0", "s40", "auto", "ref" };

static int replay_case(const char *dir, const char *name)
{
	char path[256];
	snprintf(path, sizeof(path), "%s/%s.cfg", dir, name);
	FILE *f = fopen(path, "r");
	if (!f) {
		printf("%s: cannot read %s\n", name, path);
		return 1;
	}
	unsigned d, a, st, l;
	const int kv = fscanf(f, "directional=%u denoise_auto=%u strength=%u layout=%u", &d, &a, &st, &l);
	fclose(f);
	if (kv != 4) {
		printf("%s: bad settings in %s\n", name, path);
		return 1;
	}
	struct micarray_settings set = { (uint8_t)d, (uint8_t)a, (uint8_t)st, (uint8_t)l, MICARRAY_POSTFILTER_WIENER };
	snprintf(path, sizeof(path), "%s/%s.in", dir, name);
	FILE *fi = fopen(path, "rb");
	if (!fi) {
		printf("%s: cannot read %s\n", name, path);
		return 1;
	}
	snprintf(path, sizeof(path), "%s/%s.out", dir, name);
	FILE *fo = fopen(path, "rb");
	if (!fo) {
		fclose(fi);
		printf("%s: cannot read %s\n", name, path);
		return 1;
	}
	void *m = malloc(micarray_state_size());
	micarray_init(m);
	micarray_configure(m, &set);
	int32_t *in = malloc(sizeof(int32_t) * CHUNK * 4), *out = malloc(sizeof(int32_t) * CHUNK / 3);
	int32_t *ref = malloc(sizeof(int32_t) * CHUNK / 3);
	if (!in || !out || !ref) {
		printf("%s: out of memory\n", name);
		return 1;
	}
	long long diff_sq = 0, out_sq = 0;
	int max_diff = 0;
	unsigned n = 0;
	int err = 0;
	for (;;) {
		const size_t got_in = fread(in, sizeof(int32_t), CHUNK * 4, fi);
		if (!got_in)
			break;
		if (got_in != CHUNK * 4) {
			printf("%s: input not a whole number of %d-frame chunks\n", name, CHUNK);
			err = 1;
			break;
		}
		const unsigned got = micarray_process(m, in, CHUNK, out);
		if (fread(ref, sizeof(int32_t), got, fo) != got) {
			printf("%s: reference output too short\n", name);
			err = 1;
			break;
		}
		for (unsigned j = 0; j < got; j++) {
			const long long df = (long long)out[j] - ref[j];
			const long long adf = df < 0 ? -df : df;
			if (adf > max_diff)
				max_diff = (int)adf;
			diff_sq += df * df;
			out_sq += (long long)ref[j] * ref[j];
		}
		n += got;
	}
	fclose(fi);
	fclose(fo);
	free(in);
	free(out);
	free(ref);
	free(m);
	/* The raw path has no residual budget: it must be bit-exact. A diff-free
	 * run prints -inf; else the library float math gives the dB figure. */
	int ok = !err;
	char res[32];
	if (!diff_sq)
		snprintf(res, sizeof(res), "-inf");
	else {
		const float ratio = out_sq > 0 ? (float)diff_sq / (float)out_sq : 1.0f;
		const float res_db = ma_lin_to_db(ratio);
		snprintf(res, sizeof(res), "%.1f dB", res_db);
		if (res_db > -40.0f)
			ok = 0;
	}
	if (strcmp(name, "raw") == 0 && max_diff != 0)
		ok = 0;
	printf("%-5s samples %u, max |diff| %d LSB, residual %s, %s\n", name, n, max_diff, res,
	       ok ? "ok" : "FAIL");
	return !ok;
}

int main(int argc, char **argv)
{
	if (argc < 2) {
		printf("usage: replay <dir> [case ...]\n");
		return 2;
	}
	unsigned failed = 0;
	if (argc > 2) {
		for (int i = 2; i < argc; i++)
			failed += (unsigned)replay_case(argv[1], argv[i]);
	} else {
		for (unsigned i = 0; i < sizeof(cases) / sizeof(cases[0]); i++)
			failed += (unsigned)replay_case(argv[1], cases[i]);
	}
	printf("%u cases failed\n", failed);
	return failed != 0;
}
