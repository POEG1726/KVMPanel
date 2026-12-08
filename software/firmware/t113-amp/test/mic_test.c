// SPDX-License-Identifier: GPL-2.0-only
/*
 * mic_test.c
 * Created on Dec 7, 2026
 * Author: @POEG1726
 *
 * Host check of the HiFi4 microphone packets: KVA2 audio and KVC1 settings.
 * `make test` builds it three times: MICARRAY_FLOAT=0 (the GCC firmware), 1,
 * and 1 with MICARRAY_GTCRN=1 (the XCC firmware without and with GTCRN).
 * The same file also runs under xt-run.
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "micarray.h"

/* Count the library reconfigurations the firmware makes. */
static unsigned configure_calls;

static void counted_configure(void *state, const struct micarray_settings *settings)
{
	configure_calls++;
	micarray_configure(state, settings);
}

#define micarray_configure counted_configure
#ifndef __XTENSA__
/* The Xtensa memory barrier has no host meaning. */
__asm__(".macro memw\n.endm");
#endif
#include "../echo.c"
#undef micarray_configure

#define PACKET_FRAMES 30
#define AUDIO_LEN (4 + PACKET_FRAMES * 16)
#define ACK_LEN 7

#if MICARRAY_FLOAT && defined(MICARRAY_GTCRN) && MICARRAY_GTCRN
#define GTCRN_BUILT 1
#else
#define GTCRN_BUILT 0
#endif

static uint8_t in[4 + 1024] __attribute__((aligned(4)));
static uint8_t out[4 + 1024] __attribute__((aligned(4)));
static int failed;

#define EXPECT(cond) do { \
	if (!(cond)) { \
		printf("  %s:%d: CHECK(%s)\n", __FILE__, __LINE__, #cond); \
		failed = 1; \
		return; \
	} \
} while (0)

static unsigned config(uint8_t version, struct micarray_settings s, unsigned len)
{
	memcpy(in, "KVC1", 4);
	in[4] = version;
	in[5] = s.directional;
	in[6] = s.denoise_auto;
	in[7] = s.strength;
	in[8] = s.layout;
	in[9] = s.postfilter;
	return microphone_packet(in, len, out);
}

/* One packet of 24-bit noise and a tone; the padding byte carries garbage. */
static void fill_audio(unsigned packet, int32_t ref[PACKET_FRAMES * 4])
{
	static uint32_t seed;
	if (packet == 0)
		seed = 12345;
	memcpy(in, "KVA2", 4);
	for (unsigned i = 0; i < PACKET_FRAMES * 4; i++) {
		seed = seed * 1664525u + 1013904223u;
		const int32_t tone = (int32_t)(((packet * PACKET_FRAMES + i / 4) * 37u + i % 4 * 11u) % 64u) * 60000 - 1920000;
		const int32_t v = ((int32_t)(seed >> 8) - (1 << 23)) / 4 + tone;
		const uint32_t word = ((uint32_t)v & 0xffffffu) | (seed & 0xff000000u);
		in[4 + i * 4] = (uint8_t)word;
		in[5 + i * 4] = (uint8_t)(word >> 8);
		in[6 + i * 4] = (uint8_t)(word >> 16);
		in[7 + i * 4] = (uint8_t)(word >> 24);
		ref[i] = v;
	}
}

static void pack(const int32_t *samples, unsigned n, uint8_t *bytes)
{
	for (unsigned i = 0; i < n; i++) {
		bytes[i * 3] = (uint8_t)samples[i];
		bytes[i * 3 + 1] = (uint8_t)(samples[i] >> 8);
		bytes[i * 3 + 2] = (uint8_t)(samples[i] >> 16);
	}
}

/*
 * Compare KVA2 replies @first to @first + @packets - 1 with the library
 * called directly on @ref. A non-zero @repeat resends KVC1 @s every @repeat
 * packets. False on a mismatch.
 */
static bool compare_packets(void *ref, struct micarray_settings s, unsigned first, unsigned packets,
			    unsigned repeat, uint8_t *log)
{
	int32_t samples[PACKET_FRAMES * 4], mono[PACKET_FRAMES];
	uint8_t want[PACKET_FRAMES];

	for (unsigned p = first; p < first + packets; p++) {
		if (repeat && p % repeat == 0 && config(1, s, 10) != ACK_LEN) {
			printf("  repeated KVC1 reply length\n");
			failed = 1;
			return false;
		}
		fill_audio(p, samples);
		const unsigned n = micarray_process(ref, samples, PACKET_FRAMES, mono);
		pack(mono, n, want);
		const unsigned len = microphone_packet(in, AUDIO_LEN, out);
		if (len != 34 || n != 10 || memcmp(out, "KVO2", 4) || memcmp(out + 4, want, 30)) {
			printf("  packet %u: reply %u, library %u samples, tag %.4s, %s\n", p, len, n, out,
			       memcmp(out + 4, want, 30) ? "samples differ" : "samples equal");
			failed = 1;
			return false;
		}
		if (log)
			memcpy(log + (p - first) * 30, out + 4, 30);
	}
	return true;
}

/*
 * Configure, then compare @packets KVA2 replies with the library called
 * directly. A non-zero @repeat resends the same KVC1 every @repeat packets.
 * Returns the reference state for further checks.
 */
static void *run_identity(struct micarray_settings s, unsigned packets, unsigned repeat, uint8_t *log)
{
	void *ref = calloc(1, micarray_state_size());

	if (!ref || !microphone_init()) {
		printf("  init failed\n");
		failed = 1;
		return ref;
	}
	micarray_init(ref);
	micarray_configure(ref, &s);
	configure_calls = 0;
	if (config(1, s, 10) != ACK_LEN) {
		printf("  KVC1 reply length\n");
		failed = 1;
		return ref;
	}
	compare_packets(ref, s, 0, packets, repeat, log);
	return ref;
}

static void test_state_buffer(void)
{
	printf("state %zu bytes, buffer %zu\n", micarray_state_size(), sizeof(mic.state));
	EXPECT(micarray_state_size() <= sizeof(mic.state));
	EXPECT(microphone_init());
}

/* Directional off first, as kvmd sends it when the user turns it off. */
static void test_raw_identity(void)
{
	const struct micarray_settings off = { 0, 1, 40, MICARRAY_LAYOUT_KEY4, MICARRAY_POSTFILTER_WIENER };
	void *ref = run_identity(off, 100, 0, NULL);
	EXPECT(!failed);
	EXPECT(configure_calls == 1);
	EXPECT(config(1, off, 10) == ACK_LEN);
	EXPECT(memcmp(out, "KVK1", 4) == 0);
	EXPECT(out[4] == MICARRAY_FLOAT);
	EXPECT(out[5] == micarray_effective_strength(ref));
	EXPECT(out[5] == 0);
	EXPECT(out[6] == (GTCRN_BUILT ? FLAG_GTCRN_SUPPORTED : 0));
	free(ref);
}

/* The library defaults: a KVC1 that matches them does not reconfigure. */
static void test_default_identity(void)
{
	const struct micarray_settings def = { 1, 1, 40, MICARRAY_LAYOUT_KEY4, MICARRAY_POSTFILTER_WIENER };
	void *ref = run_identity(def, 150, 0, NULL);
	EXPECT(!failed);
	EXPECT(configure_calls == 0);
	EXPECT(config(1, def, 10) == ACK_LEN);
	EXPECT(out[4] == MICARRAY_FLOAT);
	EXPECT(out[5] == micarray_effective_strength(ref));
	printf("auto strength %u\n", out[5]);
	free(ref);
}

/* kvmd resends KVC1 about once a second to read the strength. */
static void test_repeated_config(void)
{
	const struct micarray_settings s = { 1, 0, 70, MICARRAY_LAYOUT_KEY3_REF, MICARRAY_POSTFILTER_WIENER };
	static uint8_t once[200 * 30], polled[200 * 30];
	void *ref = run_identity(s, 200, 0, once);
	EXPECT(!failed);
	free(ref);
	ref = run_identity(s, 200, 10, polled);
	EXPECT(!failed);
	EXPECT(configure_calls == 1);
	EXPECT(memcmp(once, polled, sizeof(once)) == 0);
	EXPECT(config(1, s, 10) == ACK_LEN);
	EXPECT(out[4] == MICARRAY_FLOAT);
	EXPECT(out[5] == (MICARRAY_FLOAT ? 70 : 0));
	/* A changed setting does reconfigure. */
	const struct micarray_settings t = { 1, 0, 20, MICARRAY_LAYOUT_KEY3_REF, MICARRAY_POSTFILTER_WIENER };
	EXPECT(config(1, t, 10) == ACK_LEN);
	EXPECT(configure_calls == 2);
	EXPECT(out[5] == (MICARRAY_FLOAT ? 20 : 0));
	free(ref);
}

/* KVC1 byte 9 switches the post-filter mid-stream; KVK1 byte 6 reports it. */
static void test_postfilter_switch(void)
{
	struct micarray_settings s = { 1, 0, 60, MICARRAY_LAYOUT_KEY4, MICARRAY_POSTFILTER_WIENER };
	const uint8_t supported = GTCRN_BUILT ? FLAG_GTCRN_SUPPORTED : 0;
	const uint8_t active = GTCRN_BUILT ? FLAG_GTCRN_SUPPORTED | FLAG_GTCRN_ACTIVE : 0;
	void *ref = run_identity(s, 50, 0, NULL);
	EXPECT(!failed);
	EXPECT(configure_calls == 1);
	EXPECT(config(1, s, 10) == ACK_LEN && out[6] == supported);

	s.postfilter = MICARRAY_POSTFILTER_GTCRN;
	micarray_configure(ref, &s);
	EXPECT(config(1, s, 10) == ACK_LEN);
	EXPECT(configure_calls == 2);
	EXPECT(out[6] == active);
	/* The periodic resend does not restart GTCRN. */
	EXPECT(compare_packets(ref, s, 50, 150, 40, NULL));
	EXPECT(configure_calls == 2);
	EXPECT(config(1, s, 10) == ACK_LEN && out[6] == active);

	s.postfilter = MICARRAY_POSTFILTER_WIENER;
	micarray_configure(ref, &s);
	EXPECT(config(1, s, 10) == ACK_LEN);
	EXPECT(configure_calls == 3);
	EXPECT(out[6] == supported);
	EXPECT(compare_packets(ref, s, 200, 50, 0, NULL));
	free(ref);
}

static void test_malformed(void)
{
	const struct micarray_settings s = { 1, 1, 40, MICARRAY_LAYOUT_KEY4, MICARRAY_POSTFILTER_WIENER };
	int32_t samples[PACKET_FRAMES * 4];

	EXPECT(microphone_init());
	configure_calls = 0;
	fill_audio(0, samples);
	EXPECT(microphone_packet(in, 4, out) == 0);
	EXPECT(microphone_packet(in, AUDIO_LEN - 1, out) == 0);
	EXPECT(microphone_packet(in, AUDIO_LEN + 1, out) == 0);
	EXPECT(microphone_packet(in, 4 + 960, out) == 0);
	memcpy(in, "KVA1", 4);
	EXPECT(microphone_packet(in, AUDIO_LEN, out) == 0);
	memcpy(in, "XXXX", 4);
	EXPECT(microphone_packet(in, AUDIO_LEN, out) == 0);
	EXPECT(microphone_packet(in, 3, out) == 0);
	EXPECT(microphone_packet(in, 0, out) == 0);
	EXPECT(config(1, s, 9) == 0);
	EXPECT(config(1, s, 11) == 0);
	EXPECT(config(1, s, 4) == 0);
	EXPECT(config(0, s, 10) == 0);
	EXPECT(config(2, s, 10) == 0);
	EXPECT(configure_calls == 0);
}

int main(void)
{
	static void (*const tests[])(void) = {
		test_state_buffer, test_raw_identity, test_default_identity, test_repeated_config,
		test_postfilter_switch, test_malformed,
	};
	static const char *const names[] = {
		"state_buffer", "raw_identity", "default_identity", "repeated_config", "postfilter_switch", "malformed",
	};
	int any = 0;

	printf("MICARRAY_FLOAT=%d GTCRN=%d\n", MICARRAY_FLOAT, GTCRN_BUILT);
	for (unsigned i = 0; i < sizeof(tests) / sizeof(tests[0]); i++) {
		failed = 0;
		tests[i]();
		printf("%s %s\n", failed ? "FAIL" : "ok  ", names[i]);
		any |= failed;
	}
	puts(any ? "FAIL" : "mic packets ok");
	return any;
}
