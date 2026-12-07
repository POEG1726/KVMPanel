#include "wav.h"
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

unsigned wav_read_mono(const char *path, float **samples, unsigned *rate)
{
	FILE *f = fopen(path, "rb");
	uint8_t head[12], chunk[8];
	uint16_t format = 0, channels = 0, bits = 0;
	unsigned count = 0;
	*samples = NULL;
	if (!f || fread(head, 1, 12, f) != 12 || memcmp(head, "RIFF", 4) || memcmp(head + 8, "WAVE", 4))
		goto done;
	while (fread(chunk, 1, 8, f) == 8) {
		const uint32_t size = chunk[4] | chunk[5] << 8 | chunk[6] << 16 | (uint32_t)chunk[7] << 24;
		if (!memcmp(chunk, "fmt ", 4)) {
			uint8_t fmt[16];
			if (size < 16 || fread(fmt, 1, 16, f) != 16)
				goto done;
			format = fmt[0] | fmt[1] << 8;
			channels = fmt[2] | fmt[3] << 8;
			*rate = fmt[4] | fmt[5] << 8 | fmt[6] << 16 | (uint32_t)fmt[7] << 24;
			bits = fmt[14] | fmt[15] << 8;
			fseek(f, (long)(size - 16 + (size & 1)), SEEK_CUR);
		} else if (!memcmp(chunk, "data", 4)) {
			if (format != 1 || channels != 1 || bits != 16)
				goto done;
			count = size / 2;
			int16_t *raw = malloc(size);
			*samples = malloc(count * sizeof(float));
			if (!raw || !*samples || fread(raw, 2, count, f) != count) {
				free(raw);
				free(*samples);
				*samples = NULL;
				count = 0;
				goto done;
			}
			for (unsigned i = 0; i < count; i++)
				(*samples)[i] = raw[i] / 32768.0f;
			free(raw);
			goto done;
		} else {
			fseek(f, (long)(size + (size & 1)), SEEK_CUR);
		}
	}
done:
	if (f)
		fclose(f);
	return count;
}

static void put32(uint8_t *p, uint32_t v)
{
	p[0] = v;
	p[1] = v >> 8;
	p[2] = v >> 16;
	p[3] = v >> 24;
}

int wav_write(const char *path, const float *samples, unsigned frames, unsigned channels, unsigned rate)
{
	FILE *f = fopen(path, "wb");
	if (!f)
		return -1;
	const uint32_t data = frames * channels * 2;
	uint8_t head[44] = "RIFF....WAVEfmt ";
	put32(head + 4, 36 + data);
	put32(head + 16, 16);
	head[20] = 1;
	head[22] = (uint8_t)channels;
	put32(head + 24, rate);
	put32(head + 28, rate * channels * 2);
	head[32] = (uint8_t)(channels * 2);
	head[34] = 16;
	memcpy(head + 36, "data", 4);
	put32(head + 40, data);
	fwrite(head, 1, 44, f);
	for (unsigned i = 0; i < frames * channels; i++) {
		float v = samples[i] * 32768.0f;
		v = v > 32767 ? 32767 : v < -32768 ? -32768 : v;
		const int16_t s = (int16_t)(v + (v >= 0 ? 0.5f : -0.5f));
		fwrite(&s, 2, 1, f);
	}
	return fclose(f);
}
