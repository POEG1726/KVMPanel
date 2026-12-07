/* Room-free scene simulator for the Key board array, 48 kHz. */
#ifndef MICARRAY_SIM_H
#define MICARRAY_SIM_H

struct sim_config {
	float seconds;
	float az_deg, el_deg, dist_m; /* speaker, board frame: x long axis, y short axis, z front */
	float move_at_s;              /* < 0 keeps the speaker still */
	float az2_deg, el2_deg;
	float snr_db;                 /* speech-active power vs GPU noise power, Key mic average */
	float whine_db;               /* coil whine power relative to the other GPU noise; < -60 turns it off */
	int layout;                   /* MICARRAY_LAYOUT_*: channel 2 is U1 or the back reference mic */
	unsigned seed;
};

struct sim_out {
	unsigned frames;
	float *mix;    /* interleaved 4 channels, full scale 1.0 */
	float *speech; /* speech component, interleaved */
	float *noise;  /* GPU and sensor noise component, interleaved */
	float *center; /* speech at the array centre, mono, for distortion measurements */
	float *active; /* 1 where the dry speech is active, per 48 kHz sample */
};

/* Defaults: 12 s, 45 deg / 10 deg at 0.8 m, 0 dB SNR, whine -10 dB, Key 4 mics. */
struct sim_config sim_defaults(void);
int sim_scene(const struct sim_config *c, struct sim_out *out);
void sim_free(struct sim_out *out);

#endif
