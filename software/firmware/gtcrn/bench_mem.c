// SPDX-License-Identifier: GPL-2.0-only
/*
 * What does xt-run --mem_model charge for a data-cache miss?  Pointer chase over
 * 64-byte nodes in a random cycle (every step is a dependent load, no overlap),
 * and a sequential float sum (the cache fill is overlapped with the loop).
 * Data is in .sram.bss: cached system RAM with the ddr linker map, or ideal memory
 * when run without --mem_model.
 */
#include <stdio.h>
#include <stdlib.h>

static inline unsigned ccount(void)
{
	unsigned c;
	__asm__ volatile("rsr.ccount %0" : "=a"(c));
	return c;
}

struct node {
	struct node *next;
	char pad[60];
};
#define MAXN 8192 /* 512 KB */
static struct node nodes[MAXN] __attribute__((section(".sram.bss"), aligned(64)));
static float buf[64 * 1024] __attribute__((section(".sram.bss"), aligned(64))); /* 256 KB */

static void chase(unsigned n, unsigned steps)
{
	unsigned perm[MAXN], seed = 1;
	for (unsigned i = 0; i < n; i++)
		perm[i] = i;
	for (unsigned i = n - 1; i > 0; i--) {
		seed = seed * 1664525u + 1013904223u;
		const unsigned j = (seed >> 8) % (i + 1), t = perm[i];
		perm[i] = perm[j];
		perm[j] = t;
	}
	for (unsigned i = 0; i < n; i++)
		nodes[perm[i]].next = &nodes[perm[(i + 1) % n]];
	struct node *p = &nodes[perm[0]];
	for (unsigned i = 0; i < n; i++) /* warm */
		p = p->next;
	const unsigned c0 = ccount();
	for (unsigned i = 0; i < steps; i++)
		p = p->next;
	const unsigned c = ccount() - c0;
	printf("chase %4u KB: %6.1f cycles/load%s\n", n * 64 / 1024, (double)c / steps, p ? "" : " ?");
}

static void seq(unsigned n)
{
	float s = 0;
	for (unsigned i = 0; i < n; i++)
		buf[i] = (float)i;
	const unsigned c0 = ccount();
	for (int r = 0; r < 4; r++)
		for (unsigned i = 0; i < n; i++)
			s += buf[i];
	const unsigned c = ccount() - c0;
	printf("sum   %4u KB: %6.2f cycles/float, %6.1f cycles/64B line%s\n", n * 4 / 1024, (double)c / (4 * n),
	       (double)c / (4 * n) * 16, s > 0 ? "" : " ?");
}

int main(void)
{
	chase(128, 65536); /* 8 KB: fits in the cache */
	chase(8192, 65536); /* 512 KB: every load misses */
	seq(4096); /* 16 KB */
	seq(65536); /* 256 KB */
	return 0;
}
