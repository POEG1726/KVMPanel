// SPDX-License-Identifier: GPL-2.0-only
/* Cycles per 10 ms block (480 frames at 48 kHz) for each mode. */
#include "micarray.h"
#include <stdio.h>
#include <stdlib.h>
#include <math.h>

static unsigned ccount(void)
{
	unsigned c;
	__asm__ volatile("rsr.ccount %0" : "=a"(c));
	return c;
}

#define BLOCK 480
#define BLOCKS 150
/* A MICARRAY_GTCRN build measures the GTCRN post-filter. */
#if defined(MICARRAY_GTCRN) && MICARRAY_GTCRN
#define BENCH_POSTFILTER MICARRAY_POSTFILTER_GTCRN
#else
#define BENCH_POSTFILTER MICARRAY_POSTFILTER_WIENER
#endif
#ifndef BENCH_STATE_KB
#define BENCH_STATE_KB 110 /* MICARRAY_GTCRN needs 290 KB, outside DRAM1 */
#endif

int main(int argc, char **argv)
{
	static const struct micarray_settings modes[] = {
		{ 0, 0, 0, MICARRAY_LAYOUT_KEY4, BENCH_POSTFILTER },
		{ 1, 0, 0, MICARRAY_LAYOUT_KEY4, BENCH_POSTFILTER },
		{ 1, 0, 40, MICARRAY_LAYOUT_KEY4, BENCH_POSTFILTER },
		{ 1, 1, 40, MICARRAY_LAYOUT_KEY3_REF, BENCH_POSTFILTER },
	};
	static const char *names[] = { "raw", "dir s0", "dir s40", "dir auto ref" };
	static char state[BENCH_STATE_KB * 1024] __attribute__((section(".dram1.bss"), aligned(16)));
	if (micarray_state_size() > sizeof(state))
		return 1;
	void *m = state;
	static int32_t in[BLOCK * 4], out[BLOCK], tone[64];
	for (unsigned i = 0; i < 64; i++)
		tone[i] = (int32_t)(2e8f * sinf(6.2831853f * i / 64));
	const unsigned md0 = argc > 1 ? (unsigned)atoi(argv[1]) : 0, md1 = argc > 1 ? md0 + 1 : 4;
	const unsigned blocks = argc > 2 ? (unsigned)atoi(argv[2]) : BLOCKS;
	for (unsigned md = md0; md < md1; md++) {
		micarray_init(m);
		micarray_configure(m, &modes[md]);
		unsigned seed = 1, t = 0;
		unsigned long long sum = 0;
		unsigned max = 0, n = 0;
		for (unsigned b = 0; b < blocks; b++) {
			for (unsigned i = 0; i < BLOCK; i++, t++)
				for (unsigned c = 0; c < 4; c++) {
					seed = seed * 1664525u + 1013904223u;
					const int noise = (int)(seed >> 8) - (1 << 23);
					in[i * 4 + c] = (noise >> 3) + tone[(t * 7 + c * 5) & 63];
				}
			const unsigned c0 = ccount();
			micarray_process(m, in, BLOCK, out);
			const unsigned c = ccount() - c0;
			if (b >= 30) {
				sum += c;
				n++;
				max = c > max ? c : max;
			}
		}
		printf("%-13s mean %8llu  max %8u cycles / 10 ms  -> %.1f MHz mean, %.1f MHz peak\n", names[md], sum / n,
		       max, sum / n / 1e4, max / 1e4);
	}
	printf("state %u bytes\n", (unsigned)micarray_state_size());
	return 0;
}
