/* Minimal PCM16/float WAV I/O for the host tests. */
#ifndef MICARRAY_WAV_H
#define MICARRAY_WAV_H

/* Read a mono 16-bit WAV into floats in [-1, 1). Returns the sample count, 0 on error. */
unsigned wav_read_mono(const char *path, float **samples, unsigned *rate);

/* Write interleaved floats in [-1, 1] as 16-bit PCM. */
int wav_write(const char *path, const float *samples, unsigned frames, unsigned channels, unsigned rate);

#endif
