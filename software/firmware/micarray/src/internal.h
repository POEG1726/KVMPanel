/* SPDX-License-Identifier: GPL-2.0-only */
/*
 * internal.h
 * Created on Dec 7, 2026
 * Author: @POEG1726
 */
#ifndef MICARRAY_INTERNAL_H
#define MICARRAY_INTERNAL_H

#include "micarray.h"

/* MICARRAY_NDSP builds the hot loops on Cadence NatureDSP (HiFi4, XCC only). */
#ifndef MICARRAY_NDSP
#define MICARRAY_NDSP 0
#endif

/* MICARRAY_GTCRN adds the GTCRN network as a second post-filter, chosen at
 * run time by micarray_settings.postfilter (software/firmware/gtcrn: add
 * gtcrn.c, gtcrn_dns3.c and its include path). */
#ifndef MICARRAY_GTCRN
#define MICARRAY_GTCRN 0
#endif
#if MICARRAY_FLOAT && MICARRAY_GTCRN
#include "gtcrn.h"
#endif

#define MA_PI 3.14159265f
#define MA_2PI 6.28318531f

#define MICARRAY_IN_HZ 48000.0f
#define MICARRAY_OUT_HZ 16000.0f

#define DECIM_TAPS 72
#define DECIM_CUTOFF_HZ 7000.0f
#define DECIM_KAISER_BETA 7.0f

/* Output gain +24 dB as 16229 / 1024 and the -1 dBFS soft-limit knee. */
#define OUT_GAIN_Q10 16229
#define OUT_GAIN 15.8489f
#define LIMIT_KNEE 7476328

/* The raw average keeps four fractional bits. */
#define RAW_FRAC 4

float ma_sinf(float x);
float ma_cosf(float x);
#if MICARRAY_NDSP
#include <xtensa/tie/xt_FP.h>
/* HiFi4 VFPU square root and reciprocal square root, inlined. */
static inline float ma_sqrtf(float x)
{
	return x > 0 ? XT_SQRT_S(x) : 0;
}
static inline float ma_rsqrtf(float x) /* x > 0 */
{
	return XT_RSQRT_S(x);
}
#else
float ma_sqrtf(float x);
static inline float ma_rsqrtf(float x) /* x > 0 */
{
	return 1.0f / ma_sqrtf(x);
}
#endif
float ma_expf(float x);
float ma_logf(float x);
/* y[i] = e^x[i] and ln x[i] over a block (NatureDSP vectors on the HiFi4); x and y must not overlap. */
void ma_vec_expf(float *y, const float *x, unsigned n);
void ma_vec_logf(float *y, const float *x, unsigned n);
float ma_db_to_lin(float db);
float ma_lin_to_db(float power);

/* Folded float taps for stream_push: h[k] for k < DECIM_TAPS / 2, twice (one per SIMD lane). */
#define FOLD_TAPS (DECIM_TAPS / 2)
typedef float fold_taps[FOLD_TAPS][2];

struct raw_decim {
	int32_t hist[2 * DECIM_TAPS];
	unsigned pos, phase;
};

void decim_design(float h[DECIM_TAPS], int16_t q15[DECIM_TAPS]);
int64_t raw_decim_dot(const int16_t *q15, const int32_t *x0);
int raw_decim_push(struct raw_decim *d, const int16_t *q15, int32_t x, int64_t *y);
int32_t soft_limit(int64_t v);

#if MICARRAY_FLOAT
#define FRAME_N 512
#define HOP 256
#define NBINS 257
#define SOUND_SPEED 343.0f

/* Direction grid (lateral angle and elevation) and the SRP band, 500-5000 Hz at 31.25 Hz per bin. */
#define DOA_AZ 37 /* lateral angle -90..90 deg, 5 deg */
#define DOA_EL 7  /* -45..45 deg, 15 deg */
#define DOA_POINTS (DOA_AZ * DOA_EL)
#define DOA_K0 16
#define DOA_K1 160
#define DOA_PAIRS 6
#define MAX_COMPS 2
#define REF_CH 2 /* the Core back mic in MICARRAY_LAYOUT_KEY3_REF */

/* On the HiFi4 one cf is one float-pair register (re high, im low). */
typedef struct {
	float re, im;
#if MICARRAY_NDSP
} __attribute__((aligned(8))) cf;
#else
} cf;
#endif

struct fft {
	cf tw[FRAME_N / 2]; /* e^(-2 pi i k / FRAME_N) */
	uint16_t rev[FRAME_N / 2];
	float win[FRAME_N]; /* sqrt-Hann */
#if MICARRAY_NDSP
	/* NatureDSP radix-4 twiddles: W^k, W^2k, W^3k for k < FRAME_N / 4 */
	cf twd[FRAME_N * 3 / 4] __attribute__((aligned(8)));
#endif
};

void fft_init(struct fft *f);
void fft_forward(const struct fft *f, const float x[FRAME_N], cf X[NBINS]);
void fft_inverse(const struct fft *f, const cf X[NBINS], float x[FRAME_N]);

/* Voice-band high-pass on the 16 kHz output: fourth-order Butterworth at
 * HP_HZ as two biquads. Fan rumble below it is out of reach of a 65 mm array. */
#define HP_HZ 80.0f
struct biquad {
	float b0, b1, b2, a1, a2;
};
struct highpass {
	float z[2][2];
};
void highpass_design(struct biquad bq[2]);
float highpass_run(const struct biquad bq[2], struct highpass *h, float x);

/* One four-channel signal through decimation, framing and overlap-add. */
struct stream {
	/* Input history by sample, the channels of one sample together (two float pairs). */
	float hist[2 * DECIM_TAPS][MICARRAY_CHANNELS] __attribute__((aligned(8)));
	unsigned pos, phase;
	float frame[MICARRAY_CHANNELS][FRAME_N]; /* oldest first; new samples fill the second half */
	unsigned fill;
	float ola[HOP];
	float fifo[2 * HOP];
	unsigned fifo_r, fifo_n;
	struct highpass hp;
};

void stream_reset(struct stream *s);
/* Push one 48 kHz frame; returns 1 when a 16 kHz sample was produced. */
int stream_push(struct stream *s, const fold_taps fir, const float x[MICARRAY_CHANNELS]);
void stream_analyze(const struct fft *f, const struct stream *s, unsigned ch, cf X[NBINS]);
/* Overlap-add one processed frame, queue HOP output samples and slide the frame. */
void stream_synth(const struct fft *f, const struct biquad hp[2], struct stream *s, const cf Y[NBINS]);
float stream_pop(struct stream *s);

struct geometry {
	unsigned nkey;  /* Key board slots: direction tracking and the presence beam */
	unsigned nmics; /* beamformer slots: the Key mics, then the reference mic if any */
	uint8_t mic[MICARRAY_CHANNELS]; /* input channels used by the beamformer */
	float pos[MICARRAY_CHANNELS][3];  /* metres from the Key array centre, by input channel */
};

/* Beamformer mics for @layout. */
void geometry_set(struct geometry *g, unsigned layout);
/* Direction from lateral angle and elevation; x along the board, y up, z out of the front. */
void direction_vector(float az_deg, float el_deg, float u[3]);
void steering(const struct geometry *g, const float u[3], cf d[NBINS][MICARRAY_CHANNELS]);

struct spp {
	float noise[NBINS], pbar[NBINS], p[NBINS];
	float band_snr; /* beam power over noise in the SRP band, this frame */
	unsigned frames;
};

struct whine;
void spp_reset(struct spp *s);
/* Speech presence per bin from the beam spectrum; whine bins stay out of band_snr. */
void spp_update(struct spp *s, const cf Y[NBINS], const struct whine *w);

/* Coil whine: a narrow peak in 2-6 kHz that persists while drifting slowly. */
struct whine {
	unsigned bin, run, miss;
	int active;
};

void whine_reset(struct whine *w);
void whine_update(struct whine *w, const cf Y[NBINS]);
/* 1 when bin @k is on the tracked whine or its second harmonic. */
int whine_covers(const struct whine *w, unsigned k);
/* 1 when bin @k is within @width bins of the whine, or twice that of its harmonic. */
int whine_within(const struct whine *w, unsigned k, unsigned width);

struct doa {
	float map[DOA_POINTS];   /* this frame's normalised SRP-PHAT */
	float votes_az[DOA_AZ], votes_el[DOA_EL]; /* decaying votes for each frame's peak */
	float phase[DOA_POINTS][DOA_PAIRS]; /* radians per bin for each mic pair */
	uint8_t pair[DOA_PAIRS][2]; /* beamformer slots */
	unsigned npairs, cur;
	cf cross[DOA_PAIRS][DOA_K1 - DOA_K0 + 1];
};

void doa_reset(struct doa *d, const struct geometry *g);
/* Returns 1 when the tracked direction changed. @rn is the noise covariance by slot. */
int doa_update(struct doa *d, const struct geometry *g, const cf X[MICARRAY_CHANNELS][NBINS], const float p[NBINS],
	       float band_snr, const cf rn[NBINS][MICARRAY_CHANNELS][MICARRAY_CHANNELS]);
void doa_grid(unsigned point, float *az_deg, float *el_deg);

struct mvdr {
	cf rn[NBINS][MICARRAY_CHANNELS][MICARRAY_CHANNELS]; /* indexed by beamformer slot */
	cf w[NBINS][MICARRAY_CHANNELS];
	unsigned frames;
};

void mvdr_reset(struct mvdr *v, const struct geometry *g, const cf d[NBINS][MICARRAY_CHANNELS]);
void mvdr_update(struct mvdr *v, const struct geometry *g, const cf X[MICARRAY_CHANNELS][NBINS],
		 const float p[NBINS], const cf d[NBINS][MICARRAY_CHANNELS]);
void mvdr_apply(const struct mvdr *v, const struct geometry *g, const cf X[MICARRAY_CHANNELS][NBINS], cf Y[NBINS]);

/* Post-filter on the beam output: its own noise estimate, decision-directed
 * Wiener gain shaped by the strength, whine notch and automatic strength. */
struct postfilter {
	struct spp spp;
	float g[NBINS];    /* gain for this frame */
	float prev[NBINS]; /* last frame's speech power over noise */
	float speech, noise; /* smoothed band powers for the automatic strength */
	float snr_db;      /* their ratio, 300-3400 Hz */
	float s_auto;
};

void postfilter_reset(struct postfilter *p);
/* Gains for strength @s (0..1) and the automatic strength for later frames. */
void postfilter_update(struct postfilter *p, const cf Y[NBINS], const struct whine *w, float s);
void postfilter_apply(const struct postfilter *p, cf Y[NBINS]);
/* Bins around the whine that the post-filter notches; wider than the tracker
 * because the sqrt-Hann sidelobes spread the whine. */
#define PF_NOTCH_WIDTH 4

#if MICARRAY_GTCRN
/* GTCRN complex mask as the post-filter, reduction capped at 30 s dB, whine notch kept. */
struct neural {
	struct gtcrn_state st;
	float spec[GTCRN_BINS][2], mask[GTCRN_BINS][2];
	cf g[NBINS];
	int idle; /* stopped at strength 0; restarts from a reset */
};

void neural_reset(struct neural *n);
/* Run the network on the beam spectrum; @p supplies the whine notch gains. */
void neural_update(struct neural *n, const cf Y[NBINS], const struct postfilter *p, const struct whine *w,
		   float s);
void neural_apply(const struct neural *n, cf Y[NBINS]);
#endif
#endif

struct micarray {
	struct micarray_settings set;
	int16_t fir_q15[DECIM_TAPS];
	fold_taps fir __attribute__((aligned(8)));
	struct raw_decim raw;
#if MICARRAY_FLOAT
	struct fft fft;
	struct biquad hp[2];
	struct geometry geo;
	struct stream mix;
	cf X[MICARRAY_CHANNELS][NBINS];
	cf d[NBINS][MICARRAY_CHANNELS];
	struct spp spp;
	struct whine whine;
	float pd[NBINS]; /* presence with whine bins removed, for DOA and covariance */
	struct doa doa;
	struct mvdr mvdr;
	struct postfilter post;
#if MICARRAY_GTCRN
	struct neural nn;
#endif
	int32_t raw_delay[FRAME_N];     /* raw path aligned with the STFT path */
	unsigned raw_pos;
	float fade; /* 1 outputs the STFT path, 0 the raw path */
#ifdef MICARRAY_TEST
	struct stream comp[MAX_COMPS];
#endif
#endif
};

#if MICARRAY_FLOAT
void doa_direction(const void *state, float *az_deg, float *el_deg);
#endif
#ifdef MICARRAY_TEST
/* Process @ncomp signal components alongside the mix with the same weights;
 * components are float in the scale of @in and skip the soft limiter. */
unsigned micarray_test_process(void *state, const int32_t *in, const float *const comps[], unsigned ncomp,
			       unsigned frames, int32_t *out, float *const comp_out[]);
#endif

#endif
