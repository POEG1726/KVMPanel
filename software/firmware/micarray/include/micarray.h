/* SPDX-License-Identifier: GPL-2.0-only */
/*
 * micarray.h
 * Created on Dec 7, 2026
 * Author: @POEG1726
 *
 * Four-mic pickup for the KVMPanel Key board: 48 kHz four-channel input,
 * 16 kHz mono output. The state is one caller-owned block, so the same code
 * runs on the PC, the Cortex-A7 and the HiFi4 without an allocator.
 */
#ifndef MICARRAY_H
#define MICARRAY_H

#include <stddef.h>
#include <stdint.h>

/* MICARRAY_FLOAT enables the array path. Builds without a hardware FPU keep
 * only the fixed-point raw path. */
#ifndef MICARRAY_FLOAT
#define MICARRAY_FLOAT 1
#endif

#define MICARRAY_CHANNELS 4
#define MICARRAY_DECIMATION 3

#define MICARRAY_LAYOUT_KEY4 0     /* Key board U2, U3, U1, U13 */
#define MICARRAY_LAYOUT_KEY3_REF 1 /* channel 2 is the Core back reference mic */

#define MICARRAY_POSTFILTER_WIENER 0
#define MICARRAY_POSTFILTER_GTCRN 1 /* builds with MICARRAY_GTCRN only, else Wiener */

struct micarray_settings {
	uint8_t directional;  /* 0 outputs the raw Key mic average */
	uint8_t denoise_auto; /* 1 chooses the strength from the measured SNR */
	uint8_t strength;     /* manual strength 0..100, 0 bypasses the post-filter */
	uint8_t layout;       /* MICARRAY_LAYOUT_* */
	uint8_t postfilter;   /* MICARRAY_POSTFILTER_* */
};

size_t micarray_state_size(void);
void micarray_init(void *state);
void micarray_configure(void *state, const struct micarray_settings *settings);

/**
 * Process interleaved four-channel 24-bit samples (sign-extended in int32).
 * @frames must be a multiple of MICARRAY_DECIMATION.
 * @return Number of 16 kHz output samples written to @out, within +-2^23.
 */
unsigned micarray_process(void *state, const int32_t *in, unsigned frames, int32_t *out);

/** Strength in use, 0..100. In automatic mode this is the chosen value. */
uint8_t micarray_effective_strength(const void *state);

/** 1 when this build runs the array path. */
int micarray_full_supported(void);

/** 1 when this build can run the GTCRN post-filter. */
int micarray_postfilter_supported(void);

/** Post-filter in use, MICARRAY_POSTFILTER_*: the requested one if this build has it, else Wiener. */
uint8_t micarray_postfilter_active(const void *state);

#endif
