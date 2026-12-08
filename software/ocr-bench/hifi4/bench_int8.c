// SPDX-License-Identifier: GPL-2.0-only
/*
 * nnlib-hifi4 int8 convolution/MatMul kernel timing for the PP-OCRv6 tiny
 * det/rec layers, on the HiFi4 instruction simulator (see xcc-ocr.sh).
 *
 * The layer table comes from software/ocr-bench/layers.py (layers_gen.h,
 * generated into the build dir): real shapes, strides, pads and MAC counts
 * from count.py's rule; weights and activations are random int8, so the
 * numbers say how fast the kernels run on these shapes, not what a trained
 * int8 model would produce. Every kernel is called exactly once, timed with
 * rsr.ccount around the call (cold cache in the --mem_model run is intended).
 * All buffers live in .sram.bss, which xcc-ocr.sh's linker map puts in the
 * cached system RAM at 0x60000000; without --mem_model every access costs one
 * cycle, with it the 32 KB cache and a PIF delay are simulated.
 *
 * Layers with band_rows > 0 run on that many output rows of full width and
 * channel count (y padding dropped, matching input rows) and the cycles are
 * scaled by macs/macs_run; the JSON line carries both.
 *
 * Output per layer: one table line plus one "RES {...json}" line that
 * hifi4/estimate.py parses. Optional argv[1] runs a single layer index.
 */
#include <stdio.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#include "xa_type_def.h"
#include "xa_nnlib_standards.h"
#include "xa_nnlib_kernels_api.h"
#include "layers_gen.h"

#define BSEC __attribute__((section(".sram.bss"), aligned(64)))

#define MAXIN (8 * 1024 * 1024)
#define MAXOUT (4 * 1024 * 1024)
#define MAXW (1024 * 1024)
#define MAXC 4096   /* multiplier/shift/bias arrays */
#define SCRATCH (8 * 1024 * 1024)

static int8_t inbuf[MAXIN] BSEC;
static int8_t wbuf[MAXW] BSEC;
static int8_t outbuf[MAXOUT] BSEC;
static int32_t bias[MAXC] BSEC;
static int32_t multab[MAXC] BSEC;
static int32_t shiftab[MAXC] BSEC;
static uint8_t scratch[SCRATCH] BSEC;

static inline unsigned ccount(void)
{
	unsigned c;
	__asm__ volatile("rsr.ccount %0" : "=a"(c));
	return c;
}

static const char *kindname(int k)
{
	switch (k) {
	case K_STD: return "std";
	case K_POINTWISE: return "pointwise";
	case K_DEPTHWISE: return "depthwise";
	case K_GROUPED: return "grouped";
	case K_TRANSPOSE: return "transpose";
	default: return "matmul";
	}
}

static unsigned rng = 987654321u;
static void fill8(int8_t *p, size_t n)
{
	for (size_t i = 0; i < n; i++) {
		rng = rng * 1664525u + 1013904223u;
		p[i] = (int8_t)(rng >> 20);
	}
}

/* effective geometry: band runs <band_rows> output rows with zero y padding */
static int run_h(const struct ocr_layer *l)
{
	return (l->band_rows > 0 && l->kind != K_TRANSPOSE) ? l->band_rows : l->out_h;
}
static int run_in_h(const struct ocr_layer *l)
{
	if (l->band_rows > 0 && l->kind != K_TRANSPOSE)
		return (l->band_rows - 1) * l->sy + l->kh + l->dy * (l->kh - 1);
	return l->in_h;
}
static int run_py(const struct ocr_layer *l)
{
	return (l->band_rows > 0 && l->kind != K_TRANSPOSE) ? 0 : l->py;
}

/* MACs actually computed with the run geometry */
static long long macs_run(const struct ocr_layer *l)
{
	const long long h = run_h(l);
	if (l->kind == K_MATMUL)
		return h * (long long)l->cin * l->cout;
	if (l->kind == K_TRANSPOSE)
		return (long long)l->in_h * l->in_w * l->cin * (l->cout / l->group) * l->kh * l->kw;
	return h * (long long)l->out_w * l->cout * (l->cin / l->group) * l->kh * l->kw;
}

static int scratch_bytes(const struct ocr_layer *l)
{
	const int ih = run_in_h(l), oh = run_h(l), py = run_py(l);
	switch (l->kind) {
	case K_STD:
		return xa_nn_conv2d_std_getsize(ih, l->in_w, l->cin, l->kh, l->kw, l->cin,
						l->sy, py, l->sx, l->px, oh, l->out_w,
						l->cout, 8, 8, 1, 1, 0);
	case K_GROUPED:
		return xa_nn_conv2d_getsize(ih, l->in_w, l->cin, l->kh, l->kw,
						l->cin / l->group, l->dy, l->dx, l->sy, py,
						l->sx, l->px, oh, l->out_w, l->cout, 8, 8, 0);
	case K_DEPTHWISE:
		return xa_nn_conv2d_depthwise_getsize(ih, l->in_w, l->cin, l->kh, l->kw,
						l->cout / l->cin, l->sx, l->sy, l->px, py,
						oh, l->out_w, 8, 0);
	case K_TRANSPOSE:
		return xa_nn_transpose_conv_getsize(l->in_h, l->in_w, l->cin, l->kh, l->kw,
						l->sx, l->sy, l->out_h, l->out_w, l->cout,
						l->group, -5, -4);
	default:
		return 0; /* pointwise and matmul need no scratch */
	}
}

/* one kernel call with the layer's parameters; returns the kernel's rc */
static int call_kernel(const struct ocr_layer *l, int scb)
{
	const int ih = run_in_h(l), oh = run_h(l), py = run_py(l);
	const WORD32 izb = 0, ozb = 0; /* symmetric zero point everywhere */
	switch (l->kind) {
	case K_STD:
		return xa_nn_conv2d_std_per_chan_sym8sxasym8s(
			outbuf, inbuf, wbuf, bias, ih, l->in_w, l->cin, l->kh, l->kw,
			l->cout, l->sx, l->sy, l->px, py, oh, l->out_w, izb, multab,
			shiftab, ozb, 0, scratch);
	case K_GROUPED:
		return xa_nn_conv2d_per_chan_sym8sxasym8s(
			outbuf, inbuf, wbuf, bias, ih, l->in_w, l->cin, l->kh, l->kw,
			l->cin / l->group, l->dy, l->dx, l->cout, l->sx, l->sy, l->px, py,
			oh, l->out_w, izb, multab, shiftab, ozb, 0, scratch);
	case K_POINTWISE:
		return xa_nn_conv2d_pointwise_per_chan_sym8sxasym8s(
			outbuf, wbuf, inbuf, bias, l->in_h, l->in_w, l->cin, l->cout,
			izb, multab, shiftab, ozb, 0);
	case K_DEPTHWISE:
		return xa_nn_conv2d_depthwise_per_chan_sym8sxasym8s(
			outbuf, wbuf, inbuf, bias, ih, l->in_w, l->cin, l->kh, l->kw,
			l->cout / l->cin, l->sx, l->sy, l->px, py, oh, l->out_w, izb,
			multab, shiftab, ozb, 0, 0, scratch);
	case K_TRANSPOSE:
		return xa_nn_transpose_conv_sym8sxasym8s(
			outbuf, inbuf, wbuf, bias, l->sx, l->sy, l->px, l->py, l->cin,
			l->cout, l->in_h, l->in_w, l->kh, l->kw, l->out_h, l->out_w,
			(int)(l->out_h * (long long)l->out_w * l->cout), l->group, 0, 0,
			shiftab, multab, scratch);
	default: /* MatMul/Gemm: A[M][K] x BT[N][K]; nnlib takes B as vec_count
		 * vectors of stride vec_offset, out columns step out_offset. */
		return xa_nn_matmul_per_chan_sym8sxasym8s_asym8s(
			outbuf, inbuf, wbuf, bias, oh, l->cin, l->cin, l->cout, l->cin,
			1, l->cout, 0, multab, shiftab, ozb);
	}
	(void)scb;
}

int main(int argc, char **argv)
{
	const int only = argc > 1 ? atoi(argv[1]) : -1;
	unsigned long long cyc_total = 0;
	long long mac_total = 0;
	int errors = 0;

	printf("nnlib int8 kernel bench, %d layers (nnlib %s)\n", OCR_NLAYERS, "1.x");
	printf("%-15s %-4s %-9s %9s %7s %11s %8s %6s %3s\n",
	       "layer", "mdl", "kind", "MACs", "run_h", "cycles", "MACs/cyc", "rc", "sc");
	for (int i = 0; i < OCR_NLAYERS; i++) {
		if (only >= 0 && i != only)
			continue;
		const struct ocr_layer *l = &ocr_layers[i];
		const long long mr = macs_run(l);
		size_t in_el, w_el, out_el, mc;

		if (l->kind == K_MATMUL) {
			in_el = (size_t)run_h(l) * l->cin;
			w_el = (size_t)l->cout * l->cin;
			out_el = (size_t)run_h(l) * l->cout;
			mc = (size_t)run_h(l); /* per-chan multiplier is indexed by row */
		} else if (l->kind == K_TRANSPOSE) {
			in_el = (size_t)l->in_h * l->in_w * l->cin;
			w_el = (size_t)l->kh * l->kw * l->cin * l->cout;
			out_el = (size_t)l->out_h * l->out_w * l->cout;
			mc = (size_t)l->cout;
		} else {
			in_el = (size_t)run_in_h(l) * l->in_w * l->cin;
			w_el = (size_t)l->kh * l->kw * (l->cin / l->group) * l->cout;
			out_el = (size_t)run_h(l) * l->out_w * l->cout;
			mc = (size_t)l->cout;
		}
		const int scb = scratch_bytes(l);
		int rc = 0;
		if (in_el > MAXIN || out_el > MAXOUT || w_el > MAXW || mc > MAXC ||
		    scb < 0 || scb > SCRATCH) {
			printf("%-15s %-4d %-9s %9lld %7d buffer/getsize reject "
			       "(in %zu w %zu out %zu c %zu sc %d)\n",
			       l->name, l->model, kindname(l->kind), l->macs / 1000000,
			       run_h(l), in_el, w_el, out_el, mc, scb);
			errors++;
			continue;
		}
		/* random symmetric-int8 data; small int32 bias; quantization:
		 * multiplier 0x40000000, shift +2 (both inside the kernel limits) */
		fill8(inbuf, in_el);
		fill8(wbuf, w_el);
		for (size_t j = 0; j < mc; j++) {
			multab[j] = 0x40000000;
			shiftab[j] = 2;
		}
		for (size_t j = 0; j < (size_t)(l->kind == K_MATMUL ? run_h(l) : l->cout); j++)
			bias[j] = (int32_t)((rng * 2654435761u) % 2001) - 1000;

		const unsigned t0 = ccount();
		rc = call_kernel(l, scb);
		const unsigned cyc = ccount() - t0;

		const double scale = mr ? (double)l->macs / (double)mr : 1.0;
		const double full_cyc = cyc * scale;
		const double mpc = full_cyc > 0 ? l->macs / full_cyc : 0.0;
		printf("%-15s %-4d %-9s %9.1fM %7d %11.0f %8.2f %6d %3d%s\n",
		       l->name, l->model, kindname(l->kind), l->macs / 1e6, run_h(l),
		       full_cyc, mpc, rc, scb / 1024, l->band_rows > 0 ? " band" : "");
		printf("RES {\"name\":\"%s\",\"model\":%d,\"kind\":\"%s\",\"macs\":%lld,"
		       "\"macs_run\":%lld,\"run_h\":%d,\"cycles\":%u,\"full_cycles\":%.0f,"
		       "\"mpc\":%.4f,\"rc\":%d,\"scratch\":%d}\n",
		       l->name, l->model, kindname(l->kind), l->macs, mr, run_h(l), cyc,
		       full_cyc, mpc, rc, scb);
		if (rc != 0)
			errors++;
		cyc_total += (unsigned long long)full_cyc;
		mac_total += l->macs;
	}
	printf("TOTAL %lld M selected MACs, %llu cycles, %.2f MACs/cycle, errors %d\n",
	       mac_total / 1000000, cyc_total,
	       cyc_total ? (double)mac_total / (double)cyc_total : 0.0, errors);
	return errors ? 1 : 0;
}
