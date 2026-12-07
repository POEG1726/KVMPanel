// SPDX-License-Identifier: GPL-2.0-only
/*
 * micarray.c
 * Created on Dec 7, 2026
 * Author: @POEG1726
 */

#include "internal.h"

size_t micarray_state_size(void)
{
	return sizeof(struct micarray);
}

void micarray_init(void *state)
{
	struct micarray *m = state;
	uint8_t *p = state;
	for (size_t i = 0; i < sizeof(*m); i++)
		p[i] = 0;
	m->set = (struct micarray_settings){ .directional = 1, .denoise_auto = 1, .strength = 40,
					     .layout = MICARRAY_LAYOUT_KEY4 };
	decim_design(m->fir, m->fir_q15);
}

void micarray_configure(void *state, const struct micarray_settings *settings)
{
	struct micarray *m = state;
	m->set = *settings;
	if (m->set.strength > 100)
		m->set.strength = 100;
	if (m->set.layout > MICARRAY_LAYOUT_KEY3_REF)
		m->set.layout = MICARRAY_LAYOUT_KEY4;
}

/* Average of the Key board mics with RAW_FRAC fractional bits. */
static int32_t raw_average(const struct micarray *m, const int32_t *frame)
{
	if (m->set.layout == MICARRAY_LAYOUT_KEY3_REF)
		return (int32_t)(((int64_t)frame[0] + frame[1] + frame[3]) * (1 << RAW_FRAC) / 3);
	return (frame[0] + frame[1] + frame[2] + frame[3]) * (1 << (RAW_FRAC - 2));
}

unsigned micarray_process(void *state, const int32_t *in, unsigned frames, int32_t *out)
{
	struct micarray *m = state;
	unsigned produced = 0;
	for (unsigned f = 0; f < frames; f++) {
		int64_t acc;
		if (raw_decim_push(&m->raw, m->fir_q15, raw_average(m, in + f * MICARRAY_CHANNELS), &acc))
			out[produced++] = soft_limit((acc * OUT_GAIN_Q10) >> (15 + RAW_FRAC + 10));
	}
	return produced;
}

uint8_t micarray_effective_strength(const void *state)
{
	const struct micarray *m = state;
	return m->set.strength;
}

int micarray_full_supported(void)
{
	return MICARRAY_FLOAT;
}
