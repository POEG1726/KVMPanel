// SPDX-License-Identifier: GPL-2.0-only
/*
 * gtcrn_test.c
 * Created on Dec 07, 2026
 * Author: @POEG1726
 *
 * Compare the C GTCRN with the PyTorch streaming model (export.py vectors):
 *   gtcrn_test DIR [MAX_FRAMES]
 * DIR holds spec_in.f32 and spec_out.f32 (frames x 257 x 2) and layers.f32
 * (12 block outputs of the first frames). Prints the per-block error of the
 * first frames and the output SNR over all frames; exits non-zero below
 * 60 dB. Vectors are read frame by frame so the HiFi4 simulator build
 * (xcc-gtcrn.sh port) needs no large heap; there it also prints the cycles
 * per frame and per stage (GTCRN_PROF).
 */
#include "gtcrn.h"

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define LAYER_FLOATS (16 * 65 + 6 * 16 * 33 + 3 * 16 * 33 + 16 * 65 + 2 * 129)
#define DEBUG_FRAMES 4

static const char *const names[12] = {
	"en0", "en1", "en2 gt", "en3 gt", "en4 gt", "dpgrnn1", "dpgrnn2",
	"de0 gt", "de1 gt", "de2 gt", "de3", "de4 mask",
};
static const unsigned sizes[12] = {
	16 * 65, 528, 528, 528, 528, 528, 528, 528, 528, 528, 16 * 65, 2 * 129,
};

#ifdef GTCRN_PROF
static const char *const stages[GTCRN_PROF_STAGES] = {
	"features+ERB", "en0", "en1", "en2 gt", "en3 gt", "en4 gt", "dpgrnn1", "dpgrnn2",
	"de0 gt", "de1 gt", "de2 gt", "de3", "de4", "mask",
};
#endif

static FILE *open_vec(const char *dir, const char *name)
{
	char path[512];
	FILE *f;

	snprintf(path, sizeof(path), "%s/%s", dir, name);
	f = fopen(path, "rb");
	if (!f) {
		perror(path);
		exit(2);
	}
	return f;
}

static void read_n(FILE *f, float *p, size_t n)
{
	if (fread(p, sizeof(float), n, f) != n) {
		fprintf(stderr, "short vector file\n");
		exit(2);
	}
}

static unsigned now(void)
{
#ifdef __XTENSA__
	unsigned c;

	__asm__ volatile("rsr.ccount %0" : "=a"(c));
	return c;
#else
	return 0;
#endif
}

static struct gtcrn_state st GTCRN_BSS;
static float dbg[LAYER_FLOATS] GTCRN_BSS, lay[LAYER_FLOATS] GTCRN_BSS;
static float in[GTCRN_BINS][2], ref[GTCRN_BINS][2], out[GTCRN_BINS][2];

int main(int argc, char **argv)
{
	const char *dir = argc > 1 ? argv[1] : ".";
	FILE *fi = open_vec(dir, "spec_in.f32"), *fr = open_vec(dir, "spec_out.f32");
	FILE *fl = open_vec(dir, "layers.f32");
	long frames;
	double sig = 0, err = 0, worst = 0, cyc = 0;
	unsigned long long cmax = 0;
	long worst_t = 0, timed = 0, nonfinite = 0;

	fseek(fi, 0, SEEK_END);
	frames = ftell(fi) / (long)sizeof(in);
	fseek(fi, 0, SEEK_SET);
	if (argc > 2 && atol(argv[2]) < frames)
		frames = atol(argv[2]);
	gtcrn_reset(&st);
	for (long t = 0; t < frames; t++) {
		double fe = 0;
		unsigned c0, c1;

		read_n(fi, &in[0][0], GTCRN_BINS * 2);
		read_n(fr, &ref[0][0], GTCRN_BINS * 2);
		gtcrn_debug = t < DEBUG_FRAMES ? dbg : NULL;
		if (t == DEBUG_FRAMES)
			memset(gtcrn_prof, 0, sizeof(gtcrn_prof));
		c0 = now();
		gtcrn_frame(&st, gtcrn_dns3, (const float(*)[2])in, out, NULL);
		c1 = now();
		if (t >= DEBUG_FRAMES) {	/* debug copies distort the first frames */
			cyc += c1 - c0;
			cmax = c1 - c0 > cmax ? c1 - c0 : cmax;
			timed++;
		}
		if (t < DEBUG_FRAMES) {
			const float *l = lay, *c = dbg;

			read_n(fl, lay, LAYER_FLOATS);
			printf("frame %ld:", t);
			for (unsigned i = 0; i < 12; i++) {
				double m = 0, e = 0;

				for (unsigned j = 0; j < sizes[i]; j++) {
					m = fmax(m, fabs(l[j]));
					e = fmax(e, fabs(l[j] - c[j]));
					if (!isfinite(c[j]))
						e = INFINITY;	/* fmax drops NaN */
				}
				printf(" %s %.1e/%.1e", names[i], e, m);
				l += sizes[i];
				c += sizes[i];
			}
			printf("\n");
		}
		for (unsigned k = 0; k < GTCRN_BINS; k++)
			for (unsigned j = 0; j < 2; j++) {
				const double d = (double)out[k][j] - ref[k][j];

				if (!isfinite(out[k][j]))
					nonfinite++;
				sig += (double)ref[k][j] * ref[k][j];
				err += d * d;
				fe = fmax(fe, fabs(d));
			}
		if (fe > worst) {
			worst = fe;
			worst_t = t;
		}
	}
	const double snr = 10 * log10(sig / (err > 0 ? err : 1e-300));

	printf("%ld frames: output SNR vs PyTorch %.1f dB, worst bin error %.3g (frame %ld), "
	       "%ld non-finite\n", frames, snr, worst, worst_t, nonfinite);
	if (timed && cyc > 0) {
		printf("cycles/frame: mean %.0f, max %llu = %.1f MHz at 62.5 frames/s\n",
		       cyc / timed, cmax, cyc / timed * 62.5 / 1e6);
#ifdef GTCRN_PROF
		for (unsigned i = 0; i < GTCRN_PROF_STAGES; i++)
			printf("  %-13s %8.0f\n", stages[i], (double)gtcrn_prof[i] / timed);
#endif
	}
	return snr >= 60 && !nonfinite ? 0 : 1;
}
