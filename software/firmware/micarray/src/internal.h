/* SPDX-License-Identifier: GPL-2.0-only */
/*
 * internal.h
 * Created on Dec 7, 2026
 * Author: @POEG1726
 */
#ifndef MICARRAY_INTERNAL_H
#define MICARRAY_INTERNAL_H

#include "micarray.h"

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
float ma_sqrtf(float x);
float ma_expf(float x);
float ma_logf(float x);
float ma_db_to_lin(float db);
float ma_lin_to_db(float power);

struct raw_decim {
	int32_t hist[2 * DECIM_TAPS];
	unsigned pos, phase;
};

void decim_design(float h[DECIM_TAPS], int16_t q15[DECIM_TAPS]);
int raw_decim_push(struct raw_decim *d, const int16_t *q15, int32_t x, int64_t *y);
int32_t soft_limit(int64_t v);

struct micarray {
	struct micarray_settings set;
	int16_t fir_q15[DECIM_TAPS];
	float fir[DECIM_TAPS];
	struct raw_decim raw;
};

#endif
