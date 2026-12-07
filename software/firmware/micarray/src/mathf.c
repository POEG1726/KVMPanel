// SPDX-License-Identifier: GPL-2.0-only
/*
 * mathf.c
 * Created on Dec 7, 2026
 * Author: @POEG1726
 *
 * Single-precision helpers with no libm, so freestanding firmware builds
 * link the same code as the host tests.
 */

#include "internal.h"

#if MICARRAY_NDSP
#include "NatureDSP_Signal_math.h"
#endif

static float from_bits(uint32_t bits)
{
	union { uint32_t u; float f; } v = { .u = bits };
	return v.f;
}

static uint32_t to_bits(float f)
{
	union { float f; uint32_t u; } v = { .f = f };
	return v.u;
}

float ma_sinf(float x)
{
	/* Reduce to [-pi, pi], then to [-pi/2, pi/2] by sin(pi - x) = sin(x). */
	float k = x * (1.0f / MA_2PI);
	k = (float)(int32_t)(k + (k >= 0 ? 0.5f : -0.5f));
	x -= k * MA_2PI;
	if (x > MA_PI / 2)
		x = MA_PI - x;
	else if (x < -MA_PI / 2)
		x = -MA_PI - x;
	const float x2 = x * x;
	return x * (1 + x2 * (-1.0f / 6 + x2 * (1.0f / 120 + x2 * (-1.0f / 5040 +
	       x2 * (1.0f / 362880 + x2 * (-1.0f / 39916800))))));
}

float ma_cosf(float x)
{
	return ma_sinf(x + MA_PI / 2);
}

#if !MICARRAY_NDSP
float ma_sqrtf(float x)
{
	if (!(x > 0))
		return 0;
	float y = from_bits((to_bits(x) >> 1) + 0x1fbd1df5u);
	y = 0.5f * (y + x / y);
	y = 0.5f * (y + x / y);
	return 0.5f * (y + x / y);
}
#endif

float ma_expf(float x)
{
	if (x < -87)
		return 0;
	if (x > 88)
		x = 88;
	/* e^x = 2^n * 2^f with f in [-0.5, 0.5]. */
	const float t = x * 1.44269504f;
	const int32_t n = (int32_t)(t + (t >= 0 ? 0.5f : -0.5f));
	const float f = (t - (float)n) * 0.69314718f;
	const float p = 1 + f * (1 + f * (0.5f + f * (1.0f / 6 + f * (1.0f / 24 +
	                f * (1.0f / 120 + f * (1.0f / 720))))));
	return p * from_bits((uint32_t)(n + 127) << 23);
}

float ma_logf(float x)
{
	if (!(x > 0))
		return -87.0f;
	uint32_t bits = to_bits(x);
	int32_t e = (int32_t)(bits >> 23) - 127;
	float m = from_bits((bits & 0x007fffffu) | 0x3f800000u);
	if (m > 1.41421356f) {
		m *= 0.5f;
		e++;
	}
	/* log(m) = 2 atanh(s), s = (m - 1) / (m + 1), |s| < 0.172. */
	const float s = (m - 1) / (m + 1), s2 = s * s;
	const float l = 2 * s * (1 + s2 * (1.0f / 3 + s2 * (1.0f / 5 + s2 * (1.0f / 7 + s2 * (1.0f / 9)))));
	return l + (float)e * 0.69314718f;
}

void ma_vec_expf(float *y, const float *x, unsigned n)
{
#if MICARRAY_NDSP
	vec_antilognf(y, x, (int)n);
#else
	for (unsigned i = 0; i < n; i++)
		y[i] = ma_expf(x[i]);
#endif
}

void ma_vec_logf(float *y, const float *x, unsigned n)
{
#if MICARRAY_NDSP
	vec_lognf(y, x, (int)n);
#else
	for (unsigned i = 0; i < n; i++)
		y[i] = ma_logf(x[i]);
#endif
}

float ma_db_to_lin(float db)
{
	return ma_expf(db * (0.11512925f)); /* ln(10) / 20 */
}

float ma_lin_to_db(float power)
{
	return ma_logf(power) * 4.34294482f; /* 10 / ln(10) */
}
