// SPDX-License-Identifier: GPL-2.0-only
/*
 * sramtest.c
 * Created on Dec 07, 2026
 * Author: @POEG1726
 *
 * Standalone HiFi4 local-SRAM probe for the T113-i: find out how much of
 * the core's DRAM0/DRAM1 really exists. The core config (aw_axi_cfg0
 * core-isa.h) claims 128 KiB per bank; the T113-i datasheet says 64 KiB
 * D-RAM total. This firmware probes each bank for existence, aliasing and
 * stuck bits. It runs from IRAM only, touches DRAM0/DRAM1 only through the
 * labeled probe instructions (probe.S), and keeps all bookkeeping in the
 * uncached DDR view. All addresses below are as seen by the DSP (identity
 * mapping, cache bypass, region 2; no cached alias is set up).
 *
 * ======================= AUTHORITATIVE RESULT LAYOUT =======================
 * Everything is 32-bit little-endian words. Linux reads it with devmem.
 *
 * Result header at 0x4FC02000 (16 words):
 *   [0]  magic   'SRT1' = 0x31545253 (bytes 53 52 54 31); 0 while booting
 *   [1]  version = 1
 *   [2]  state   1 = RUNNING, 2 = DONE, 3 = HALTED (KVEX path wrote it)
 *   [3]  n_main   number of main entries
 *   [4]  n_sweep  number of sweep entries
 *   [5]  n_alias  number of alias-pair entries
 *   [6]  step_no     1-based counter of probe accesses started
 *   [7]  step_addr   address of the started (maybe hung) access, 0 = none
 *   [8]  step_op     operation of that access (OP_* below)
 *   [9]  heartbeat   completed probe accesses
 *   [10] seed        per-run seed (CCOUNT at boot), used by patterns
 *   [11] skip_lo     skip bitmask word 0 as applied
 *   [12..15] reserved, 0
 *
 * Main entries at 0x4FC02040, stride 10 words, capacity 20 (1 control,
 * 7 DRAM0, 7 DRAM1, then simulator-only extras):
 *   [0] addr          tested address (0 = unused entry)
 *   [1] flags         F_* bits below
 *   [2] exccause      EXCCAUSE of the last fault (undefined if no fault)
 *   [3] excvaddr      EXCVADDR of the last fault
 *   [4] written       last word written by the probe (phase D if it ran)
 *   [5] readback      last word read by the probe
 *   [6] wo_fail       walking-ones failing bit mask (readback xor written)
 *   [7] wz_fail       walking-zeros failing bit mask
 *   [8] alias_of      address whose phase-B value this readback equals
 *   [9] reserved      0
 *
 * Sweep entries at 0x4FC02400, stride 3 words, 256 entries (point 15+i):
 *   [0] addr, [1] flags, [2] readback (phase-B verify value, else phase-A)
 *
 * Alias-pair entries at 0x4FC03000, stride 4 words, 6 entries (per bank,
 * deltas 0x8000/0x10000/0x18000, DRAM0 first):
 *   [0] target       base+delta written with marker M2
 *   [1] delta        0x8000 / 0x10000 / 0x18000 (0 = phase not run)
 *   [2] flags        F_* bits; F_ALIAS here means base changed to M2
 *   [3] readback     base value re-read after the M2 write
 *
 * Control word (a known-good probe target inside the result page):
 *   0x4FC03080, and it is main entry 0.
 *
 * Entry flags:
 *   0x01 F_FR   faulted on a probe read
 *   0x02 F_FW   faulted on a probe write
 *   0x04 F_MM  readback mismatch against the value written last
 *   0x08 F_AL  alias/mirror suspected
 *   0x10 F_WK   walking-ones or walking-zeros failed (main entries)
 *   0x20 F_SK   skipped via the skip block, never accessed
 *
 * Step operations (header field step_op):
 *   1 phase-A read         2 phase-A write        3 phase-A verify read
 *   4 phase-B pattern write 5 phase-B pattern read
 *   6 alias M1 write       7 alias M2 write       8 alias base re-read
 *   9 walk-ones write     10 walk-ones read      11 walk-zeros write
 *  12 walk-zeros read
 *
 * Probe point numbering (shared with the skip block, sram-test.sh,
 * decode.py): 0 = control, 1..7 = DRAM0 main list, 8..14 = DRAM1 main list,
 * 15..270 = 1 KiB sweep from 0x00420000 to 0x0045FC00. Simulator-only extra
 * points (271+) have no skip bit. A main point on the 1 KiB grid and its
 * sweep twin share an address: skipping either skips both, and phase C
 * leaves a pair alone if its base or target is skipped or has faulted.
 *
 * Skip block at 0x4FC01F00 (outside every ELF segment; Linux writes it with
 * devmem before "echo start > state", because this remoteproc driver loads
 * and starts in one step):
 *   [0] magic 'SRTP' = 0x54505253 (bytes 53 52 50 54); anything else: no skip
 *   [1] version 1, [2] nwords (<= 9), [3] flags (0)
 *   [4..12] 9 words of skip bits, bit i = skip probe point i
 *
 * Exception records (written by start.S):
 *   0x4FC00F00 "KVEX" fatal record, t113-amp format:
 *     [0] 'KVEX' = 0x5845564B, [1] vector offset, [2] EXCCAUSE, [3] EPC1,
 *     [4] EXCVADDR, [5] DEPC
 *   0x4FC00F40 probe fault scratch (last recovered probe fault):
 *     [0] kind 1 = load fault, 2 = store fault; [1] EXCCAUSE,
 *     [2] EXCVADDR, [3] EPC1
 *   0x4FC00F80 run seed as written by the boot code
 *
 * Expected EXCCAUSE values (XtensaTools RI-2020.4 corebits.h): 3
 * EXCCAUSE_LOAD_STORE_ERROR, 9 EXCCAUSE_UNALIGNED, 13/15 PIF
 * data/address errors, 28/29 EXCCAUSE_LOAD/STORE_PROHIBITED. On the ISS all
 * non-local addresses are backed as PIF memory, so only the unaligned extra
 * point faults there.
 * ==========================================================================
 */

#include <stdbool.h>
#include <stdint.h>

#define HDR_BASE    0x4fc02000u
#define MAIN_BASE   0x4fc02040u
#define SWEEP_BASE  0x4fc02400u
#define ALIAS_BASE  0x4fc03000u
#define CTRL_ADDR   0x4fc03080u
#define SKIP_BASE   0x4fc01f00u
#define SCRATCH     ((volatile uint32_t *)0x4fc00f40u)
#define SEED_ADDR   0x4fc00f80u

#define MAGIC_SRT1  0x31545253u
#define MAGIC_SRTP  0x54505253u

enum { ST_RUNNING = 1, ST_DONE = 2, ST_HALTED = 3 };

enum {
	F_FR = 0x01, F_FW = 0x02, F_MM = 0x04,
	F_AL = 0x08, F_WK = 0x10, F_SK = 0x20,
};

enum {
	OP_READ = 1, OP_WRITE = 2, OP_VERIFY = 3,
	OP_PATW = 4, OP_PATR = 5,
	OP_AL_M1 = 6, OP_AL_M2 = 7, OP_AL_BASE = 8,
	OP_W1W = 9, OP_W1R = 10, OP_W0W = 11, OP_W0R = 12,
};

#define N_MAIN_FIXED 15u	/* control + 7 + 7 */
#define N_SWEEP      256u
#define N_ALIAS      6u
#define N_POINTS     (15u + N_SWEEP)	/* control + 14 + sweep = 271 */
#define SKIP_WORDS   9u

#ifdef SIM_FAULT_VARIANT
/* Simulator fault path proof: PIF-backed, unaligned, attribute unknown. */
static const uint32_t sim_extra[] = { 0x00500000u, 0x60000000u, 0x00420001u };
#define N_SIM_EXTRA (sizeof(sim_extra) / sizeof(sim_extra[0]))
#else
#define N_SIM_EXTRA 0u
#endif

#define DRAM0_BASE 0x00420000u
#define DRAM1_BASE 0x00440000u
#define SWEEP_STEP 0x400u

/* DRAM0 points 1..7, DRAM1 points 8..14. */
static const uint32_t main_addr[14] = {
	0x00420000u, 0x00427ffcU, 0x00428000u, 0x0042fffcU,
	0x00430000u, 0x00437ffcU, 0x0043fffcU,
	0x00440000u, 0x00447ffcU, 0x00448000u, 0x0044fffcU,
	0x00450000u, 0x00457ffcU, 0x0045fffcU,
};

extern int probe_read32(uint32_t addr, uint32_t *out);
extern int probe_write32(uint32_t addr, uint32_t val);

/*
 * Minimal remoteproc resource table at 0x4fc00000 like t113-amp. The ELF
 * loader only validates {size >= header, version == 1, reserved == 0}; with
 * num == 0 the sunxi HiFi4 driver creates no virtio devices and the probe
 * runs standalone while Linux polls the result page.
 */
static struct {
	uint32_t version, num, reserved[2];
} resource_table __attribute__((section(".resource_table"), used)) = {
	.version = 1, .num = 0, .reserved = { 0, 0 },
};

static volatile uint32_t *const H = (volatile uint32_t *)HDR_BASE;

static uint32_t skipbits[SKIP_WORDS];	/* from the skip block */
static uint32_t afailed[SKIP_WORDS];	/* point failed A/B -> skip B..D */
static uint32_t step_no;

static uint32_t seed;

/**
 * @brief Point index -> tested address (layout comment defines the order).
 */
static uint32_t point_addr(unsigned i)
{
	if (i == 0)
		return CTRL_ADDR;
	if (i <= 14)
		return main_addr[i - 1];
	if (i < N_POINTS)
		return DRAM0_BASE + (uint32_t)(i - 15) * SWEEP_STEP;
#ifdef SIM_FAULT_VARIANT
	return sim_extra[i - N_POINTS];
#else
	return 0;
#endif
}

/**
 * @brief Word pointer of the entry backing point i. Main-array slots: the
 * control point, the 14 bank addresses and (sim builds only) the extra
 * points, which continue the main array after slot 14. Points 15..270 use
 * the sweep array.
 */
static volatile uint32_t *point_entry(unsigned i)
{
	volatile uint32_t *e;

	if (i >= N_MAIN_FIXED && i < N_POINTS)
		e = (volatile uint32_t *)SWEEP_BASE + (i - 15u) * 3u;
	else if (i < N_POINTS)
		e = (volatile uint32_t *)MAIN_BASE + i * 10u;
	else
		e = (volatile uint32_t *)MAIN_BASE
		    + (N_MAIN_FIXED + i - N_POINTS) * 10u;
	e[0] = point_addr(i);
	return e;
}

static bool bit_get(const uint32_t *w, unsigned i)
{
	return (w[i / 32u] >> (i % 32u)) & 1u;
}

static void bit_set(uint32_t *w, unsigned i)
{
	w[i / 32u] |= 1u << (i % 32u);
}

/**
 * @brief Sweep point that probes addr, or 0 if addr is not on the 1 KiB grid
 * (point 0 is the control, never a sweep point).
 */
static unsigned sweep_point(uint32_t addr)
{
	uint32_t off = addr - DRAM0_BASE;

	if (addr < DRAM0_BASE || off >= N_SWEEP * SWEEP_STEP || off % SWEEP_STEP)
		return 0;
	return 15u + off / SWEEP_STEP;
}

/**
 * @brief True if any point probing addr is skipped or has failed. Several
 * points share an address (a main boundary point and its sweep twin, and
 * the phase-C targets), so a skip or a fault must cover all of them.
 */
static bool addr_blocked(uint32_t addr)
{
	unsigned i, sp = sweep_point(addr);

	if (sp && (bit_get(skipbits, sp) || bit_get(afailed, sp)))
		return true;
	for (i = 1; i < N_MAIN_FIXED; i++)
		if (main_addr[i - 1] == addr &&
		    (bit_get(skipbits, i) || bit_get(afailed, i)))
			return true;
	return false;
}

/**
 * @brief Rule 4: publish the step about to run before the access.
 */
static void step_begin(uint32_t addr, uint32_t op)
{
	step_no++;
	H[6] = step_no;
	H[7] = addr;
	H[8] = op;
	__asm__ volatile("memw" ::: "memory");
}

/**
 * @brief Rule 4: heartbeat after every completed access.
 */
static void step_end(void)
{
	H[9]++;
	__asm__ volatile("memw" ::: "memory");
}

/**
 * @brief Copy {kind, EXCCAUSE, EXCVADDR} from the exception scratch into
 * the entry words and set F_FR or F_FW. Returns true for a load fault.
 */
static bool take_fault(volatile uint32_t *e, bool is_sweep)
{
	uint32_t kind = SCRATCH[0], cause = SCRATCH[1];
	bool load = kind != 2u;

	e[1] |= load ? F_FR : F_FW;
	if (!is_sweep) {
		e[2] = cause;
		e[3] = SCRATCH[2];
	}
	SCRATCH[0] = 0;
	return load;
}

/**
 * @brief Phase-B pattern for an address: bijection, so a readback can be
 * inverted to the address whose pattern it is (alias detection).
 */
static uint32_t pat(uint32_t addr)
{
	return (addr ^ 0x5a5aa5a5u) + seed;
}

/**
 * @brief True if addr is any point this run should have written in phase B
 * and that did not fail before the pattern write.
 */
static bool writable_point_is(const uint32_t *pat_done, uint32_t addr)
{
	unsigned i;

	for (i = 0; i < N_POINTS + N_SIM_EXTRA; i++) {
		if (point_addr(i) != addr)
			continue;
		return !bit_get(skipbits, i) && !bit_get(pat_done, i);
	}
	return false;
}

/**
 * @brief Rule 6: read the optional skip block; absent magic skips nothing.
 */
static void read_skip(void)
{
	const volatile uint32_t *s = (const volatile uint32_t *)SKIP_BASE;
	uint32_t n, i;

	for (i = 0; i < SKIP_WORDS; i++)
		skipbits[i] = 0;
	if (s[0] != MAGIC_SRTP || s[1] != 1u)
		return;
	n = s[2];
	if (n > SKIP_WORDS)
		n = SKIP_WORDS;
	for (i = 0; i < n; i++)
		skipbits[i] = s[4 + i];
	/* A skipped main point also skips its sweep twin and vice versa. */
	for (i = 1; i < N_MAIN_FIXED; i++) {
		unsigned sp = sweep_point(main_addr[i - 1]);

		if (sp && (bit_get(skipbits, i) || bit_get(skipbits, sp))) {
			bit_set(skipbits, i);
			bit_set(skipbits, sp);
		}
	}
}

/**
 * @brief Rule 5: initialize the header; the magic goes in last so Linux
 * never decodes a header half written or left by an earlier run.
 */
static void init_header(void)
{
	unsigned i;

	seed = *(const volatile uint32_t *)SEED_ADDR;
	for (i = 0; i < 16u; i++)
		H[i] = 0;
	H[1] = 1u;
	H[2] = ST_RUNNING;
	H[3] = N_MAIN_FIXED + N_SIM_EXTRA;
	H[4] = N_SWEEP;
	H[5] = N_ALIAS;
	H[10] = seed;
	H[11] = skipbits[0];
	__asm__ volatile("memw" ::: "memory");
	H[0] = MAGIC_SRT1;
	__asm__ volatile("memw" ::: "memory");
}

/**
 * @brief Phase A: for every point read a word, write one pattern and read
 * it back, catching faults at every access.
 */
static void phase_a(void)
{
	uint32_t w = seed ^ 0xa55a5a5au;
	unsigned i;

	for (i = 0; i < N_POINTS + N_SIM_EXTRA; i++) {
		volatile uint32_t *e = point_entry(i);
		bool sweep = i >= 15 && i < N_POINTS;
		const unsigned rdi = sweep ? 2 : 5, wri = sweep ? 0 : 4;
		uint32_t addr = point_addr(i), v = 0;
		unsigned k;

		/* Initialize the entry: the result page is uninitialized RAM. */
		e[1] = bit_get(skipbits, i) ? F_SK : 0;
		if (sweep) {
			e[2] = 0;
		} else {
			e[2] = 0xffffffffu;	/* no fault sentinel */
			for (k = 3; k < 10; k++)
				e[k] = 0;
		}
		if (e[1] == F_SK)
			continue;
		step_begin(addr, OP_READ);
		if (probe_read32(addr, &v)) {
			take_fault(e, sweep);
			bit_set(afailed, i);
			continue;
		}
		step_end();
		e[rdi] = v;

		step_begin(addr, OP_WRITE);
		if (probe_write32(addr, w)) {
			take_fault(e, sweep);
			bit_set(afailed, i);
			continue;
		}
		step_end();
		if (wri)
			e[wri] = w;

		step_begin(addr, OP_VERIFY);
		if (probe_read32(addr, &v)) {
			take_fault(e, sweep);
			bit_set(afailed, i);
			continue;
		}
		step_end();
		e[rdi] = v;
		if (v != w)
			e[1] |= F_MM;
	}
}

/**
 * @brief Phase B: write the unique pattern to every surviving point, then
 * re-read them all. A readback equal to another point's pattern is a mirror.
 */
static void phase_b(void)
{
	uint32_t pat_done[SKIP_WORDS] = { 0 };
	unsigned i;

	for (i = 0; i < N_POINTS + N_SIM_EXTRA; i++) {
		volatile uint32_t *e;
		uint32_t addr = point_addr(i);

		if (bit_get(skipbits, i) || bit_get(afailed, i))
			continue;
		e = point_entry(i);	/* refreshes addr word only */
		step_begin(addr, OP_PATW);
		if (probe_write32(addr, pat(addr))) {
			take_fault(e, i >= 15 && i < N_POINTS);
			bit_set(afailed, i);
			continue;
		}
		step_end();
		if (i < 15 || i >= N_POINTS)	/* main entries only */
			e[4] = pat(addr);
		bit_set(pat_done, i);
	}

	for (i = 0; i < N_POINTS + N_SIM_EXTRA; i++) {
		volatile uint32_t *e;
		bool sweep = i >= 15 && i < N_POINTS;
		uint32_t addr = point_addr(i), v = 0;
		uint32_t inv;

		if (bit_get(skipbits, i) || !bit_get(pat_done, i))
			continue;
		e = point_entry(i);
		step_begin(addr, OP_PATR);
		if (probe_read32(addr, &v)) {
			take_fault(e, sweep);
			bit_set(afailed, i);
			continue;
		}
		step_end();
		e[5 - (sweep ? 3u : 0u)] = v;	/* readback word */
		if (v == pat(addr))
			continue;
		e[1] |= F_MM;
		inv = (v - seed) ^ 0x5a5aa5a5u;	/* pattern() is bijective */
		if (writable_point_is(pat_done, inv)) {
			e[1] |= F_AL;
			if (!sweep)
				e[8] = inv;
		}
	}
}

/**
 * @brief Phase C: explicit alias probe per bank. After writing M1 to the
 * bank base, write M2 to base+32K/+64K/+96K and re-read the base; the base
 * changing to M2 means the delta address mirrors the base.
 */
static void phase_c(void)
{
	const uint32_t banks[2] = { DRAM0_BASE, DRAM1_BASE };
	uint32_t m1 = (seed ^ 0x55aa55aau) + 0x1111u, m2 = m1 ^ 0x3333ccccu;
	unsigned bank, k;

	for (bank = 0; bank < 2; bank++) {
		for (k = 0; k < 3; k++) {
			volatile uint32_t *ae = (volatile uint32_t *)ALIAS_BASE
						+ (bank * 3u + k) * 4u;
			uint32_t base = banks[bank], v = 0, delta = 0x8000u * (k + 1u);

			ae[0] = base + delta;
			ae[1] = 0;	/* 0 until this pair actually runs */
			ae[2] = 0;
			ae[3] = 0;
			/* A skipped or faulting base or target is never touched. */
			if (addr_blocked(base) || addr_blocked(ae[0]))
				continue;
			ae[1] = delta;

			step_begin(base, OP_AL_M1);
			if (probe_write32(base, m1)) {
				ae[2] |= F_FW;
				break;
			}
			step_end();

			step_begin(ae[0], OP_AL_M2);
			if (probe_write32(ae[0], m2)) {
				ae[2] |= F_FW;
				continue;
			}
			step_end();

			step_begin(base, OP_AL_BASE);
			if (probe_read32(base, &v)) {
				ae[2] |= F_FR;
				break;
			}
			step_end();
			ae[3] = v;
			if (v == m2)
				ae[2] |= F_AL;
		}
	}
}

/**
 * @brief Phase D: walking ones then walking zeros on the main bank
 * addresses that passed; record the bit masks where readback differs.
 */
static void phase_d(void)
{
	unsigned i, b;

	for (i = 1; i < 15; i++) {
		volatile uint32_t *e = (volatile uint32_t *)MAIN_BASE + i * 10u;
		uint32_t addr = point_addr(i), v = 0, wo = 0, wz = 0;
		bool bad = false;

		if (bit_get(skipbits, i) || bit_get(afailed, i))
			continue;
		for (b = 0; b < 32; b++) {
			uint32_t w = 1u << b;

			step_begin(addr, OP_W1W);
			if (probe_write32(addr, w)) {
				take_fault(e, false);
				bad = true;
				break;
			}
			step_end();
			e[4] = w;
			step_begin(addr, OP_W1R);
			if (probe_read32(addr, &v)) {
				take_fault(e, false);
				bad = true;
				break;
			}
			step_end();
			e[5] = v;
			wo |= v ^ w;
		}
		for (b = 0; !bad && b < 32; b++) {
			uint32_t w = ~(1u << b);

			step_begin(addr, OP_W0W);
			if (probe_write32(addr, w)) {
				take_fault(e, false);
				bad = true;
				break;
			}
			step_end();
			e[4] = w;
			step_begin(addr, OP_W0R);
			if (probe_read32(addr, &v)) {
				take_fault(e, false);
				bad = true;
				break;
			}
			step_end();
			e[5] = v;
			wz |= v ^ w;
		}
		if (bad) {
			bit_set(afailed, i);
			continue;
		}
		e[6] = wo;
		e[7] = wz;
		if (wo || wz)
			e[1] |= F_WK;
	}
}

/**
 * @brief GCC lowers the local bitmaps' initialization to memset; there is
 no libc, so provide the tiny helper the compiler calls.
 */
void *memset(void *dst, int c, unsigned long n)
{
	unsigned char *d = dst;

	while (n--)
		*d++ = (unsigned char)c;
	return dst;
}

/**
 * @brief Run the whole probe and publish the result; never returns usefully
 * (the caller spins so the result stays readable).
 */
void sramtest_run(void)
{
	unsigned i;

	/* .bss is NOLOAD: do not rely on the loader having zeroed it. */
	for (i = 0; i < SKIP_WORDS; i++)
		afailed[i] = 0;
	step_no = 0;
	read_skip();
	init_header();
	phase_a();
	phase_b();
	phase_c();
	phase_d();
	step_no++;
	H[6] = step_no;
	H[7] = 0;
	H[8] = 0;		/* no step pending: the run is over */
	H[2] = ST_DONE;
	__asm__ volatile("memw" ::: "memory");

#ifdef SIM_KVEX
	/*
	 * Simulator-only "other exception" proof: an illegal instruction
	 * (EXCCAUSE 0) outside the labeled probe instructions must take the
	 * halt path (KVEX record + state 3). BREAK is not usable: it enters
	 * on-chip debug instead of vectoring here.
	 */
	__asm__ volatile("ill");
#endif
}
