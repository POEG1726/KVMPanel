// SPDX-License-Identifier: GPL-2.0-only
/*
 * One GTCRN frame (streaming, 16 kHz, hop 256) made of NNLib float32 kernels,
 * with the real layer shapes of upstream gtcrn.py and random weights.
 * Cycles are read from CCOUNT around every kernel call and averaged over
 * the frames after a warm-up.  Layout is NHWC with H = 1 (one frame), so a
 * tensor [C][1][F] of the model is stored as [F][C].  BatchNorm is assumed
 * folded into the convolution weights at export time.
 *
 * Placement: all data goes to .sram.bss, which the "ddr" linker map of
 * xcc-gtcrn.sh puts in system RAM at 0x60000000 behind the 32 KB data cache.
 * Run without --mem_model every access is ideal (stands for local RAM of
 * unlimited size); with --mem_model the cache and a PIF delay are simulated.
 *
 * Glue that NNLib has no kernel for (PReLU, SFE gather, shuffle, LayerNorm,
 * complex mask, ...) is plain C and listed with kind C.
 */
#include <stdio.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#include <math.h>
#include "xa_type_def.h"
#include "xa_nnlib_standards.h"
#include "xa_nnlib_kernels_api.h"

#define WSEC __attribute__((section(".sram.bss"), aligned(64)))
#define SSEC __attribute__((section(".sram.bss"), aligned(64)))

static inline unsigned ccount(void)
{
	unsigned c;
	__asm__ volatile("rsr.ccount %0" : "=a"(c));
	return c;
}

#define NF 33  /* frequency bins after two stride-2 stages */
#define NF1 65 /* after the first */
#define NF0 129 /* ERB bins: 65 linear + 64 bands */
#define DIL_N 3

/* ---------------------------------------------------------------- slots */
enum {
	S_FEAT, S_ERB_BM, S_SFE9, S_ENC1, S_ENC1_ACT, S_SPLIT, S_ENC2, S_ENC2_ACT,
	/* six GTConv blocks, 10 slots each: enc0..2 then dec0..2 */
	S_GT0,
	S_GT_LEN = 10,
	S_DEC_BASE = S_GT0 + 6 * S_GT_LEN,
	/* two dual-path RNN blocks, 8 slots each */
	S_DP0 = S_DEC_BASE,
	S_DP_LEN = 8,
	S_DSKIP = S_DP0 + 2 * S_DP_LEN, /* skip additions (decoder inputs) */
	S_DEC4, S_DEC4_ACT, S_DEC5, S_DEC5_ACT, S_ERB_BS, S_MASK,
	S_N
};
/* offsets inside a GT block */
enum { G_SFE, G_PW1, G_ACT1, G_HIST, G_DW, G_ACT2, G_PW2, G_TRA, G_SCALE, G_SHUF };
/* offsets inside a DPGRNN block */
enum { D_INTRA_GRU, D_INTRA_FC, D_INTRA_LN, D_INTRA_ADD, D_INTER_GRU, D_INTER_FC, D_INTER_LN, D_INTER_ADD };

static const char *gtn[] = { "sfe", "pw1", "prelu1", "hist+gather", "dw3x3", "prelu2", "pw2", "tra(gru+fc+sig)",
			     "tra scale", "shuffle" };
static const char *dpn[] = { "intra gru", "intra fc", "intra ln", "intra add", "inter gru", "inter fc", "inter ln",
			     "inter add" };

static unsigned long long acc[S_N];
static unsigned long long calls[S_N];

#define T(slot, ...)                                                                                             \
	do {                                                                                                      \
		const unsigned t0_ = ccount();                                                                    \
		__VA_ARGS__;                                                                                             \
		acc[slot] += ccount() - t0_;                                                                      \
		calls[slot]++;                                                                                    \
	} while (0)

static int errors;
#define CK(x)                                                                                                     \
	do {                                                                                                      \
		int r_ = (x);                                                                                     \
		if (r_ != 0) {                                                                                    \
			errors++;                                                                                 \
			if (errors < 20)                                                                          \
				printf("ERR %d at line %d\n", r_, __LINE__);                                      \
		}                                                                                                 \
	} while (0)

/* ------------------------------------------------------------- weights */
/* GRU parameters, contiguous: wrz[2H][I] urz[2H][H] brz[2H] wn[H][I] un[H][H] bin[H] bhn[H] */
#define GRUW(name, I, H) struct name { float v[2 * (H) * (I) + 2 * (H) * (H) + 2 * (H) + (H) * (I) + (H) * (H) + 2 * (H)]; }
GRUW(gru8x16, 8, 16);
GRUW(gru8x4, 8, 4);
GRUW(gru8x8, 8, 8);

struct gt_w {
	float pw1_k[16 * 24], pw1_b[16], pw1_a[16];
	float dw_k[3 * 3 * 16], dw_b[16], dw_a[16];
	float pw2_k[8 * 16], pw2_b[8];
	struct gru8x16 tra_gru; /* I = 8, H = 16 */
	float tra_fc_k[8 * 16], tra_fc_b[8];
};

struct dp_w {
	struct gru8x4 intra[4]; /* group x direction, I = 8, H = 4 */
	float intra_fc_k[16 * 16], intra_fc_b[16], intra_ln_g[NF * 16], intra_ln_b[NF * 16];
	struct gru8x8 inter[2]; /* I = 8, H = 8 */
	float inter_fc_k[16 * 16], inter_fc_b[16], inter_ln_g[NF * 16], inter_ln_b[NF * 16];
};

static struct {
	/* ERB band filters are triangles: 64 bands over bins 65..256, stored as runs (start, length, coefficients) */
	int erb_start[64], erb_len[64], erb_off[64];
	float erb_coef[512];
	float enc1_k[16 * 5 * 9], enc1_b[16], enc1_a[16];
	float enc2_k[2][8 * 5 * 8], enc2_b[2][8], enc2_a[16];
	struct gt_w gt[6];
	struct dp_w dp[2];
	float dec4_k[2][8 * 5 * 8], dec4_b[2][8], dec4_a[16];
	float dec5_k[2 * 5 * 16], dec5_b[2];
} W WSEC;

/* -------------------------------------------------------- state / activations */
static struct {
	float feat[3][257];
	float spec[2][257];
	float bm[3][NF0];
	float x0[NF0 * 9];
	float a1[NF1 * 16], a1g[2][NF1 * 8], a2g[2][NF * 8];
	float a2[NF * 16];
	float en0[NF1 * 16], en[4][NF * 16]; /* encoder outputs kept for the skip connections */
	float x[NF * 16], y[NF * 16];
	float sfe[NF * 24], h1[NF * 16], dwin[3 * NF * 16], h2[NF * 16], h3[NF * 8], x1[NF * 8], x2[NF * 8];
	float hist[32 * NF * 16]; /* 2*dilation past frames per GTConv block: 2,4,10 enc and 10,4,2 dec */
	int hist_pos[6], hist_off[6];
	float tra_state[6][16];
	float tra_z[8], tra_gate[8], tra_tmp[16];
	float intra_in[8], intra_h[4], intra_out[NF * 16];
	float inter_state[2][2][NF][8]; /* block, group, bin */
	float fc_out[NF * 16], ln_out[NF * 16];
	float dec_g[2][NF * 8], dec_o[2][NF1 * 8];
	float mask[2][NF0], mask_hi[2][192];
	float out_spec[2][257];
	float gru_tmp[8][16]; /* r/z, t, a, d, n ... */
	float scratch[8 * 1024] __attribute__((aligned(64))); /* kernel scratch, upper bound; the need is printed */
} S SSEC;

/* --------------------------------------------------------------- helpers */
static unsigned rng = 12345;
static float frand(float s)
{
	rng = rng * 1664525u + 1013904223u;
	return ((int)(rng >> 8) - (1 << 23)) * (s / (1 << 23));
}
static void fill(float *p, unsigned n, float s)
{
	for (unsigned i = 0; i < n; i++)
		p[i] = frand(s);
}
static void init_gru(float *v, int I, int H)
{
	fill(v, 2 * H * I + 2 * H * H + H * I + H * H, 0.3f);
	fill(v + 2 * H * I + 2 * H * H, 2 * H, 0.1f);
	fill(v + 2 * H * I + 2 * H * H + 2 * H + H * I + H * H, 2 * H, 0.1f);
}

/* y = M x + b: xa_nn_matXvec_v2_f32xf32_f32 is a stub returning -1 in this NNLib, so use the two-matrix kernel without the second matrix */
static void matvec(float *y, const float *m, const float *x, const float *b, int rows, int cols)
{
	CK(xa_nn_matXvec_f32xf32_f32(y, m, NULL, x, NULL, b, rows, cols, 0, cols, 0));
}

static void prelu(float *x, const float *a, int n, int c)
{
	for (int f = 0; f < n; f++)
		for (int i = 0; i < c; i++) {
			const float v = x[f * c + i];
			x[f * c + i] = v > 0 ? v : a[i] * v;
		}
}

/*
 * One GRU step (PyTorch gate order r, z, n) from NNLib kernels:
 *   rz = sigmoid(Wrz x + Urz h + brz)              1 fused matXvec
 *   t  = r * (Un h + bhn) + bin                    matXvec, mul, add
 *   n  = tanh(Wn x + t)                            matXvec (t as bias), tanh
 *   h  = n + z * (h - n)                           sub, mul_acc
 */
static void gru_step(const float *v, int I, int H, const float *x, float *h)
{
	const float *wrz = v, *urz = wrz + 2 * H * I, *brz = urz + 2 * H * H, *wn = brz + 2 * H, *un = wn + H * I,
		    *b_in = un + H * H, *b_hn = b_in + H;
	float *rz = S.gru_tmp[0], *t = S.gru_tmp[2], *a = S.gru_tmp[3], *d = S.gru_tmp[4];
	CK(xa_nn_matXvec_f32xf32_f32_sigmoid(rz, (float *)wrz, (float *)urz, (float *)x, h, (float *)brz, 2 * H, I, H, I, H,
					     S.scratch));
	matvec(t, un, h, b_hn, H, H);
	CK(xa_nn_elm_mul_f32xf32_f32(t, t, rz, H));
	CK(xa_nn_elm_add_f32xf32_f32(t, t, b_in, H));
	matvec(a, wn, x, t, H, I);
	CK(xa_nn_vec_tanh_f32_f32(a, a, H));
	CK(xa_nn_elm_sub_f32xf32_f32(d, h, a, H));
	CK(xa_nn_elm_mul_acc_f32xf32_f32(a, rz + H, d, H));
	memcpy(h, a, H * sizeof(float));
}

/* y[F][Co] = x[F][Ci] * k^T + b, 1x1 convolution */
static void pointwise(float *y, const float *k, const float *x, const float *b, int Ci, int Co)
{
	CK(xa_nn_conv2d_pointwise_f32(y, (float *)k, (float *)x, (float *)b, 1, NF, Ci, Co, 0));
}

static void layer_norm(float *y, const float *x, const float *g, const float *b, int n)
{
	float m = 0, v = 0;
	for (int i = 0; i < n; i++)
		m += x[i];
	m /= n;
	for (int i = 0; i < n; i++) {
		const float d = x[i] - m;
		v += d * d;
	}
	const float r = 1.0f / sqrtf(v / n + 1e-8f);
	for (int i = 0; i < n; i++)
		y[i] = (x[i] - m) * r * g[i] + b[i];
}

/* GTConv block; in S.x [33][16], out S.y [33][16] */
static void gtconv(int blk, int dil, int slot0)
{
	const struct gt_w *w = &W.gt[blk];
	float *x = S.x, *y = S.y;
	T(slot0 + G_SFE, {
		/* x1 = first 8 channels; unfold over F with kernel 3, pad 1 -> 24 channels */
		for (int f = 0; f < NF; f++)
			for (int c = 0; c < 8; c++) {
				const float l = f > 0 ? x[(f - 1) * 16 + c] : 0.f;
				const float r = f < NF - 1 ? x[(f + 1) * 16 + c] : 0.f;
				S.sfe[f * 24 + c * 3 + 0] = l;
				S.sfe[f * 24 + c * 3 + 1] = x[f * 16 + c];
				S.sfe[f * 24 + c * 3 + 2] = r;
				S.x2[f * 8 + c] = x[f * 16 + 8 + c];
			}
	});
	T(slot0 + G_PW1, pointwise(S.h1, w->pw1_k, S.sfe, w->pw1_b, 24, 16));
	T(slot0 + G_ACT1, prelu(S.h1, w->pw1_a, NF, 16));
	T(slot0 + G_HIST, {
		/* ring of the 2*dil past frames: gather t-2d, t-d, t for the 3-tap kernel, then push t */
		const int m = 2 * dil, p = S.hist_pos[blk];
		float *ring = S.hist + S.hist_off[blk] * NF * 16;
		memcpy(S.dwin, ring + p * NF * 16, NF * 16 * sizeof(float));
		memcpy(S.dwin + NF * 16, ring + ((p - dil + m) % m) * NF * 16, NF * 16 * sizeof(float));
		memcpy(S.dwin + 2 * NF * 16, S.h1, NF * 16 * sizeof(float));
		memcpy(ring + p * NF * 16, S.h1, NF * 16 * sizeof(float));
		S.hist_pos[blk] = (p + 1) % m;
	});
	T(slot0 + G_DW, CK(xa_nn_conv2d_depthwise_f32(S.h2, w->dw_k, S.dwin, w->dw_b, 3, NF, 16, 3, 3, 1, 1, 1, 1, 0, 1,
						      NF, 0, 0, S.scratch)));
	T(slot0 + G_ACT2, prelu(S.h2, w->dw_a, NF, 16));
	T(slot0 + G_PW2, pointwise(S.h3, w->pw2_k, S.h2, w->pw2_b, 16, 8));
	T(slot0 + G_TRA, {
		for (int c = 0; c < 8; c++) {
			float s = 0;
			for (int f = 0; f < NF; f++)
				s += S.h3[f * 8 + c] * S.h3[f * 8 + c];
			S.tra_z[c] = s * (1.0f / NF);
		}
		gru_step(w->tra_gru.v, 8, 16, S.tra_z, S.tra_state[blk]);
		matvec(S.tra_gate, w->tra_fc_k, S.tra_state[blk], w->tra_fc_b, 8, 16);
		CK(xa_nn_vec_sigmoid_f32_f32(S.tra_gate, S.tra_gate, 8));
	});
	T(slot0 + G_SCALE, {
		for (int f = 0; f < NF; f++)
			for (int c = 0; c < 8; c++)
				S.h3[f * 8 + c] *= S.tra_gate[c];
	});
	T(slot0 + G_SHUF, {
		for (int f = 0; f < NF; f++)
			for (int c = 0; c < 8; c++) {
				y[f * 16 + 2 * c] = S.h3[f * 8 + c];
				y[f * 16 + 2 * c + 1] = S.x2[f * 8 + c];
			}
	});
	(void)x;
}

/* dual-path GRNN; in/out S.x [33][16] */
static void dpgrnn(int b)
{
	const struct dp_w *w = &W.dp[b];
	const int s0 = S_DP0 + b * S_DP_LEN;
	T(s0 + D_INTRA_GRU, {
		/* two groups x (forward, backward) over the 33 bins, H = 4, hidden state restarts every frame */
		for (int g = 0; g < 2; g++)
			for (int dir = 0; dir < 2; dir++) {
				float h[4] __attribute__((aligned(8))) = { 0, 0, 0, 0 };
				for (int i = 0; i < NF; i++) {
					const int f = dir ? NF - 1 - i : i;
					memcpy(S.intra_in, S.x + f * 16 + g * 8, 8 * sizeof(float));
					gru_step(w->intra[g * 2 + dir].v, 8, 4, S.intra_in, h);
					memcpy(S.intra_out + f * 16 + g * 8 + dir * 4, h, 4 * sizeof(float));
				}
			}
	});
	T(s0 + D_INTRA_FC, pointwise(S.fc_out, w->intra_fc_k, S.intra_out, w->intra_fc_b, 16, 16));
	T(s0 + D_INTRA_LN, layer_norm(S.ln_out, S.fc_out, w->intra_ln_g, w->intra_ln_b, NF * 16));
	T(s0 + D_INTRA_ADD, CK(xa_nn_elm_add_f32xf32_f32(S.x, S.x, S.ln_out, NF * 16)));
	T(s0 + D_INTER_GRU, {
		/* every bin has its own state; two groups, H = 8 */
		for (int f = 0; f < NF; f++)
			for (int g = 0; g < 2; g++) {
				memcpy(S.intra_in, S.x + f * 16 + g * 8, 8 * sizeof(float));
				gru_step(w->inter[g].v, 8, 8, S.intra_in, S.inter_state[b][g][f]);
				memcpy(S.intra_out + f * 16 + g * 8, S.inter_state[b][g][f], 8 * sizeof(float));
			}
	});
	T(s0 + D_INTER_FC, pointwise(S.fc_out, w->inter_fc_k, S.intra_out, w->inter_fc_b, 16, 16));
	T(s0 + D_INTER_LN, layer_norm(S.ln_out, S.fc_out, w->inter_ln_g, w->inter_ln_b, NF * 16));
	T(s0 + D_INTER_ADD, CK(xa_nn_elm_add_f32xf32_f32(S.x, S.x, S.ln_out, NF * 16)));
}

/* ---------------------------------------------------------------- frame */
static void frame(void)
{
	T(S_FEAT, {
		for (int i = 0; i < 257; i++) {
			const float re = S.spec[0][i], im = S.spec[1][i];
			S.feat[0][i] = sqrtf(re * re + im * im + 1e-12f);
			S.feat[1][i] = re;
			S.feat[2][i] = im;
		}
	});
	T(S_ERB_BM, {
		for (int c = 0; c < 3; c++) {
			memcpy(S.bm[c], S.feat[c], 65 * sizeof(float));
			const float *x = S.feat[c] + 65;
			for (int k = 0; k < 64; k++) {
				const float *w = W.erb_coef + W.erb_off[k], *xs = x + W.erb_start[k];
				float acc_ = 0;
				for (int j = 0; j < W.erb_len[k]; j++)
					acc_ += w[j] * xs[j];
				S.bm[c][65 + k] = acc_;
			}
		}
	});
	T(S_SFE9, {
		for (int f = 0; f < NF0; f++)
			for (int c = 0; c < 3; c++) {
				S.x0[f * 9 + c * 3 + 0] = f > 0 ? S.bm[c][f - 1] : 0.f;
				S.x0[f * 9 + c * 3 + 1] = S.bm[c][f];
				S.x0[f * 9 + c * 3 + 2] = f < NF0 - 1 ? S.bm[c][f + 1] : 0.f;
			}
	});
	/* encoder ConvBlock 1: 9 -> 16, kernel (1,5), stride (1,2), pad (0,2): 129 -> 65 */
	T(S_ENC1, CK(xa_nn_conv2d_std_f32(S.a1, S.x0, W.enc1_k, W.enc1_b, 1, NF0, 9, 1, 5, 16, 2, 1, 2, 0, 1, NF1, 0, S.scratch)));
	T(S_ENC1_ACT, prelu(S.a1, W.enc1_a, NF1, 16));
	memcpy(S.en0, S.a1, NF1 * 16 * sizeof(float));
	/* ConvBlock 2: 16 -> 16 in 2 groups: 65 -> 33 */
	T(S_SPLIT, {
		for (int f = 0; f < NF1; f++)
			for (int c = 0; c < 8; c++) {
				S.a1g[0][f * 8 + c] = S.a1[f * 16 + c];
				S.a1g[1][f * 8 + c] = S.a1[f * 16 + 8 + c];
			}
	});
	T(S_ENC2, {
		for (int g = 0; g < 2; g++)
			CK(xa_nn_conv2d_std_f32(S.a2g[g], S.a1g[g], W.enc2_k[g], W.enc2_b[g], 1, NF1, 8, 1, 5, 8, 2, 1, 2, 0, 1, NF, 0,
						S.scratch));
	});
	T(S_ENC2_ACT, {
		for (int f = 0; f < NF; f++)
			for (int c = 0; c < 16; c++)
				S.x[f * 16 + c] = S.a2g[c >> 3][f * 8 + (c & 7)];
		prelu(S.x, W.enc2_a, NF, 16);
	});
	memcpy(S.en[0], S.x, NF * 16 * sizeof(float));
	/* encoder GTConv blocks, dilation 1, 2, 5 */
	static const int dil[3] = { 1, 2, 5 };
	for (int i = 0; i < 3; i++) {
		gtconv(i, dil[i], S_GT0 + i * S_GT_LEN);
		memcpy(S.x, S.y, NF * 16 * sizeof(float));
		memcpy(S.en[1 + i], S.x, NF * 16 * sizeof(float));
	}
	dpgrnn(0);
	dpgrnn(1);
	/* decoder: GTConv (deconv) blocks with skip additions, dilation 5, 2, 1 */
	for (int i = 0; i < 3; i++) {
		T(S_DSKIP, CK(xa_nn_elm_add_f32xf32_f32(S.x, S.x, S.en[3 - i], NF * 16)));
		gtconv(3 + i, dil[2 - i], S_GT0 + (3 + i) * S_GT_LEN);
		memcpy(S.x, S.y, NF * 16 * sizeof(float));
	}
	/* ConvBlock deconv 16 -> 16 in 2 groups, 33 -> 65 */
	T(S_DSKIP, CK(xa_nn_elm_add_f32xf32_f32(S.x, S.x, S.en[0], NF * 16)));
	T(S_DEC4, {
		for (int f = 0; f < NF; f++)
			for (int c = 0; c < 8; c++) {
				S.dec_g[0][f * 8 + c] = S.x[f * 16 + c];
				S.dec_g[1][f * 8 + c] = S.x[f * 16 + 8 + c];
			}
		for (int g = 0; g < 2; g++)
			CK(xa_nn_transpose_conv_f32(S.dec_o[g], S.dec_g[g], W.dec4_k[g], W.dec4_b[g], 2, 1, 2, 0, 8, 8, 1, NF, 1, 5, 1,
						    NF1, NF1 * 8, 1, S.scratch));
	});
	T(S_DEC4_ACT, {
		for (int f = 0; f < NF1; f++)
			for (int c = 0; c < 16; c++)
				S.a1[f * 16 + c] = S.dec_o[c >> 3][f * 8 + (c & 7)];
		prelu(S.a1, W.dec4_a, NF1, 16);
	});
	T(S_DSKIP, CK(xa_nn_elm_add_f32xf32_f32(S.a1, S.a1, S.en0, NF1 * 16)));
	/* last ConvBlock deconv 16 -> 2: 65 -> 129, tanh */
	T(S_DEC5, CK(xa_nn_transpose_conv_f32(S.a2, S.a1, W.dec5_k, W.dec5_b, 2, 1, 2, 0, 16, 2, 1, NF1, 1, 5, 1, NF0, NF0 * 2, 1,
					      S.scratch)));
	T(S_DEC5_ACT, CK(xa_nn_vec_tanh_f32_f32(S.a2, S.a2, NF0 * 2)));
	T(S_ERB_BS, {
		for (int c = 0; c < 2; c++) {
			for (int f = 0; f < NF0; f++)
				S.mask[c][f] = S.a2[f * 2 + c];
			memcpy(S.out_spec[c], S.mask[c], 65 * sizeof(float));
			float *o = S.out_spec[c] + 65;
			memset(o, 0, 192 * sizeof(float));
			for (int k = 0; k < 64; k++) {
				const float *w = W.erb_coef + W.erb_off[k], m = S.mask[c][65 + k];
				float *os = o + W.erb_start[k];
				for (int j = 0; j < W.erb_len[k]; j++)
					os[j] += w[j] * m;
			}
		}
	});
	T(S_MASK, {
		for (int i = 0; i < 257; i++) {
			const float mr = S.out_spec[0][i], mi = S.out_spec[1][i];
			const float sr = S.spec[0][i], si = S.spec[1][i];
			S.feat[1][i] = sr * mr - si * mi;
			S.feat[2][i] = si * mr + sr * mi;
		}
	});
}

/* upstream ERB.erb_filter_banks (nfft 512, 16 kHz, 65 linear bins, 64 bands), run-length coded */
static void init_erb(void)
{
	const double fs = 16000, nfft = 512, lo = 65 / nfft * fs, hi = 8000;
	const double e_lo = 21.4 * log10(0.00437 * lo + 1), e_hi = 21.4 * log10(0.00437 * hi + 1);
	int bins[64];
	static float f[64][257] SSEC; /* init only */
	for (int i = 0; i < 64; i++) {
		const double e = e_lo + (e_hi - e_lo) * i / 63;
		bins[i] = (int)floor((pow(10, e / 21.4) - 1) / 0.00437 / fs * nfft + 0.5);
	}
	memset(f, 0, sizeof(f));
	for (int k = bins[0]; k < bins[1]; k++)
		f[0][k] = (float)(bins[1] - k) / (bins[1] - bins[0]);
	for (int i = 0; i < 62; i++) {
		for (int k = bins[i]; k < bins[i + 1]; k++)
			f[i + 1][k] = (float)(k - bins[i]) / (bins[i + 1] - bins[i]);
		for (int k = bins[i + 1]; k < bins[i + 2]; k++)
			f[i + 1][k] = (float)(bins[i + 2] - k) / (bins[i + 2] - bins[i + 1]);
	}
	for (int k = bins[62]; k <= bins[63]; k++)
		f[63][k] = 1 - f[62][k];
	int off = 0;
	for (int b = 0; b < 64; b++) {
		int s0 = -1, e0 = -1;
		for (int k = 65; k < 257; k++)
			if (f[b][k] != 0) {
				if (s0 < 0)
					s0 = k;
				e0 = k;
			}
		W.erb_start[b] = s0 < 0 ? 0 : s0 - 65;
		W.erb_len[b] = s0 < 0 ? 0 : e0 - s0 + 1;
		W.erb_off[b] = off;
		for (int k = 0; k < W.erb_len[b]; k++, off++)
			W.erb_coef[off] = f[b][s0 + k];
	}
	printf("erb: %d band runs, %d coefficients stored\n", 64, off);
}

static void init(void)
{
	{
		static const int off[6] = { 0, 2, 6, 16, 26, 30 };
		for (int i = 0; i < 6; i++)
			S.hist_off[i] = off[i];
	}
	init_erb();
	fill(W.enc1_k, 16 * 45, 0.2f);
	fill(W.enc1_b, 16, 0.1f);
	fill(W.enc1_a, 16, 0.25f);
	for (int g = 0; g < 2; g++) {
		fill(W.enc2_k[g], 8 * 40, 0.2f);
		fill(W.enc2_b[g], 8, 0.1f);
		fill(W.dec4_k[g], 8 * 40, 0.2f);
		fill(W.dec4_b[g], 8, 0.1f);
	}
	fill(W.enc2_a, 16, 0.25f);
	fill(W.dec4_a, 16, 0.25f);
	fill(W.dec5_k, 160, 0.2f);
	fill(W.dec5_b, 2, 0.1f);
	for (int i = 0; i < 6; i++) {
		struct gt_w *g = &W.gt[i];
		fill(g->pw1_k, 16 * 24, 0.2f);
		fill(g->pw1_b, 16, 0.1f);
		fill(g->pw1_a, 16, 0.25f);
		fill(g->dw_k, 144, 0.3f);
		fill(g->dw_b, 16, 0.1f);
		fill(g->dw_a, 16, 0.25f);
		fill(g->pw2_k, 8 * 16, 0.2f);
		fill(g->pw2_b, 8, 0.1f);
		init_gru(g->tra_gru.v, 8, 16);
		fill(g->tra_fc_k, 8 * 16, 0.2f);
		fill(g->tra_fc_b, 8, 0.1f);
	}
	for (int b = 0; b < 2; b++) {
		struct dp_w *d = &W.dp[b];
		for (int i = 0; i < 4; i++)
			init_gru(d->intra[i].v, 8, 4);
		for (int i = 0; i < 2; i++)
			init_gru(d->inter[i].v, 8, 8);
		fill(d->intra_fc_k, 256, 0.2f);
		fill(d->intra_fc_b, 16, 0.1f);
		fill(d->inter_fc_k, 256, 0.2f);
		fill(d->inter_fc_b, 16, 0.1f);
		for (int i = 0; i < NF * 16; i++) {
			d->intra_ln_g[i] = 1.f;
			d->inter_ln_g[i] = 1.f;
		}
	}
}

int main(int argc, char **argv)
{
	const int frames = argc > 1 ? atoi(argv[1]) : 40;
	const int warm = 4;
	init();
	/* scratch sizes the library asks for (the buffer above is an upper bound) */
	printf("scratch need: conv1 %d, conv2 %d, depthwise %d, tconv %d bytes\n",
	       xa_nn_conv2d_std_getsize(1, NF0, 9, 1, 5, 9, 1, 0, 2, 2, 1, NF1, 16, -1, -1, 1, 1, 0),
	       xa_nn_conv2d_std_getsize(1, NF1, 8, 1, 5, 8, 1, 0, 2, 2, 1, NF, 8, -1, -1, 1, 1, 0),
	       xa_nn_conv2d_depthwise_getsize(3, NF, 16, 3, 3, 1, 1, 1, 1, 0, 1, NF, -1, 0),
	       xa_nn_transpose_conv_getsize(1, NF1, 16, 1, 5, 2, 1, 1, NF0, 2, 1, -1, -1));
	for (int n = 0; n < frames; n++) {
		for (int i = 0; i < 257; i++) {
			S.spec[0][i] = frand(1.f);
			S.spec[1][i] = frand(1.f);
		}
		if (n == warm) {
			memset(acc, 0, sizeof(acc));
			memset(calls, 0, sizeof(calls));
		}
		const unsigned c0 = ccount();
		frame();
		const unsigned c = ccount() - c0;
		if (n < 3 || n == frames - 1)
			printf("frame %d: %u cycles\n", n, c);
	}
	const int meas = frames - warm;
	unsigned long long total = 0;
	for (int s = 0; s < S_N; s++)
		total += acc[s];
	/* names */
	for (int s = 0; s < S_N; s++) {
		char name[48];
		const char *kind = "N";
		if (s >= S_GT0 && s < S_DEC_BASE) {
			const int b = (s - S_GT0) / S_GT_LEN, o = (s - S_GT0) % S_GT_LEN;
			snprintf(name, sizeof(name), "%s%d %s", b < 3 ? "enc gt" : "dec gt", b % 3, gtn[o]);
			kind = (o == G_PW1 || o == G_DW || o == G_PW2 || o == G_TRA) ? "N" : "C";
		} else if (s >= S_DP0 && s < S_DSKIP) {
			const int b = (s - S_DP0) / S_DP_LEN, o = (s - S_DP0) % S_DP_LEN;
			snprintf(name, sizeof(name), "dpgrnn%d %s", b, dpn[o]);
			kind = (o == D_INTRA_LN || o == D_INTER_LN) ? "C" : "N";
		} else {
			static const char *nm[] = { [S_FEAT] = "features", [S_ERB_BM] = "erb bm", [S_SFE9] = "sfe 9ch", [S_ENC1] = "enc1 conv",
						    [S_ENC1_ACT] = "enc1 prelu", [S_SPLIT] = "enc2 split", [S_ENC2] = "enc2 conv g2",
						    [S_ENC2_ACT] = "enc2 merge+prelu", [S_DSKIP] = "skip adds", [S_DEC4] = "dec4 tconv g2",
						    [S_DEC4_ACT] = "dec4 merge+prelu", [S_DEC5] = "dec5 tconv", [S_DEC5_ACT] = "dec5 tanh",
						    [S_ERB_BS] = "erb bs", [S_MASK] = "mask" };
			snprintf(name, sizeof(name), "%s", nm[s]);
			kind = (s == S_FEAT || s == S_SFE9 || s == S_ENC1_ACT || s == S_SPLIT || s == S_ENC2_ACT || s == S_DEC4_ACT ||
				s == S_MASK) ? "C" : "N";
		}
		printf("L %-26s %s %5llu %9llu\n", name, kind, calls[s] / meas, acc[s] / meas);
	}
	printf("TOTAL %llu cycles/frame (%d frames) = %.1f MHz at 62.5 frames/s, errors %d\n", total / meas, meas,
	       total / (double)meas * 62.5 / 1e6, errors);
	{
		double sum = 0;
		int bad = 0;
		for (int i = 0; i < 257; i++) {
			sum += fabs(S.feat[1][i]) + fabs(S.feat[2][i]);
			bad += !isfinite(S.feat[1][i]) || !isfinite(S.feat[2][i]);
		}
		printf("output check: sum|spec| %.3f, non-finite %d\n", sum, bad);
	}
	printf("weights %u bytes, state+act+scratch %u bytes\n", (unsigned)sizeof(W), (unsigned)sizeof(S));
	return 0;
}
