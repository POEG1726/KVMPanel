/* SPDX-License-Identifier: GPL-2.0-only */
/*
 * gtcrn.h
 * Created on Dec 07, 2026
 * Author: @POEG1726
 *
 * Streaming GTCRN speech enhancement (Rong et al., ICASSP 2024; upstream
 * github.com/Xiaobin-Rong/gtcrn 502ebfa, stream/gtcrn_stream.py) in plain C.
 * One call per STFT frame: 16 kHz, 512-point FFT, hop 256, sqrt-Hann window,
 * torch.stft scaling (no normalisation, input in [-1, 1]).
 *
 * The weight layout below is the order export.py writes; BatchNorm is
 * folded and every convolution is in "out-channel first" conv form except
 * the two decoder transposed convolutions (input-channel first).
 */
#ifndef GTCRN_H
#define GTCRN_H

#define GTCRN_BINS 257
#define GTCRN_ERB_LOW 65	/* bins kept as is */
#define GTCRN_ERB_BANDS 64	/* bands replacing bins 65..256 */
#define GTCRN_F0 129		/* ERB feature width */
#define GTCRN_F1 65		/* after the first stride-2 conv */
#define GTCRN_F2 33		/* after the second */
#define GTCRN_C 16

/* PyTorch GRU, gate order r, z, n. */
#define GTCRN_GRU(I, H)                  \
	struct {                         \
		float w_ih[3 * (H)][I];  \
		float w_hh[3 * (H)][H];  \
		float b_ih[3 * (H)];     \
		float b_hh[3 * (H)];     \
	}

struct gtcrn_gtconv {
	float pc1_w[16][24], pc1_b[16], a1;
	float dc_w[16][3][3], dc_b[16], a2;	/* [ch][time tap][freq tap] */
	float pc2_w[8][16], pc2_b[8];
	GTCRN_GRU(8, 16) tra;
	float fc_w[8][16], fc_b[8];
};

struct gtcrn_dpgrnn {
	GTCRN_GRU(8, 4) intra[2][2];	/* [group][forward, reverse] */
	float intra_fc_w[16][16], intra_fc_b[16];
	float intra_ln_w[GTCRN_F2][16], intra_ln_b[GTCRN_F2][16];
	GTCRN_GRU(8, 8) inter[2];	/* [group] */
	float inter_fc_w[16][16], inter_fc_b[16];
	float inter_ln_w[GTCRN_F2][16], inter_ln_b[GTCRN_F2][16];
};

struct gtcrn_weights {
	float en0_w[16][9][5], en0_b[16], en0_a;
	float en1_w[16][8][5], en1_b[16], en1_a;	/* 2 groups */
	struct gtcrn_gtconv en[3];			/* time dilation 1, 2, 5 */
	struct gtcrn_dpgrnn dp[2];
	struct gtcrn_gtconv de[3];			/* time dilation 5, 2, 1 */
	float de3_w[16][8][5], de3_b[16], de3_a;	/* transposed, [in][out/g][k], 2 groups */
	float de4_w[16][2][5], de4_b[2];		/* transposed, then tanh */
};

extern const struct gtcrn_weights *const gtcrn_dns3;
extern const unsigned char gtcrn_erb_start[GTCRN_ERB_BANDS];	/* relative to bin 65 */
extern const unsigned char gtcrn_erb_len[GTCRN_ERB_BANDS];
extern const float gtcrn_erb_coef[];

/* Dilated time history of one GTConv block: 2 * dilation frames of 16 x 33. */
#define GTCRN_HIST_FRAMES (2 * (1 + 2 + 5))

/* 8-byte alignment lets the HiFi4 activations use paired float loads. */
#define GTCRN_ALIGN __attribute__((aligned(8)))

/* Per-frame activations; kept out of the stack (about 40 KB). */
struct gtcrn_work {
	float feat[3][GTCRN_BINS];
	float erb[3][GTCRN_F0];
	float sfe[9][GTCRN_F0];
	float e0[GTCRN_C][GTCRN_F1];		/* skip to decoder 4 */
	float skip[4][GTCRN_C][GTCRN_F2];	/* encoder 1..4 outputs */
	float x[GTCRN_C][GTCRN_F2], y[GTCRN_C][GTCRN_F2];
	float t24[24][GTCRN_F2], t16[GTCRN_C][GTCRN_F2], u16[GTCRN_C][GTCRN_F2];
	float t8[8][GTCRN_F2];
	float d3[GTCRN_C][GTCRN_F1];
	float m[2][GTCRN_F0] GTCRN_ALIGN;
	float mfull[2][GTCRN_BINS] GTCRN_ALIGN;
	/* Batched GRU gates and polyphase convolution buffers. */
	float gi[4][GTCRN_F2][12];		/* intra input projections */
	float ga[GTCRN_F2][2][24] GTCRN_ALIGN, gc[GTCRN_F2][2][24] GTCRN_ALIGN;	/* inter input/hidden gates */
	float pre[2 * GTCRN_F2 * 16] GTCRN_ALIGN, act[2 * GTCRN_F2 * 24] GTCRN_ALIGN;	/* inter GRU scratch */
	float ph[9 * 2 * (GTCRN_F1 + 2)];	/* stride-2 conv input phases */
	float tp[GTCRN_C * (GTCRN_F1 + 2)];	/* transposed conv padded input */
	float te[GTCRN_C][GTCRN_F1], to[GTCRN_C][GTCRN_F1];
};

struct gtcrn_state {
	float hist[2][GTCRN_HIST_FRAMES][GTCRN_C][GTCRN_F2];	/* [enc, dec] */
	unsigned char pos[2][3];				/* ring position per block */
	float tra_h[2][3][16];
	float inter_h[2][GTCRN_F2][16];
	struct gtcrn_work w;
};

/** @brief Clear the streaming state (start of a new stream). */
void gtcrn_reset(struct gtcrn_state *s);

/**
 * @brief Enhance one frame. spec is 257 complex bins {re, im}; out may alias
 * spec. If mask is not NULL it receives the 257 complex mask values.
 */
void gtcrn_frame(struct gtcrn_state *s, const struct gtcrn_weights *w,
		 const float spec[GTCRN_BINS][2], float out[GTCRN_BINS][2],
		 float mask[GTCRN_BINS][2]);

/*
 * Debug: if set, gtcrn_frame stores the 12 block outputs (encoder 0-4,
 * DPGRNN 0-1, decoder 0-4, each [C][F] in PyTorch order) here.
 */
extern float *gtcrn_debug;

/* Placement of the weight table and of large buffers (e.g. cached DDR). */
#ifndef GTCRN_RODATA
#define GTCRN_RODATA
#endif
#ifndef GTCRN_BSS
#define GTCRN_BSS
#endif

/* -DGTCRN_PROF (Xtensa only): accumulated cycles per stage. */
#define GTCRN_PROF_STAGES 14
extern unsigned long long gtcrn_prof[GTCRN_PROF_STAGES];

#endif
