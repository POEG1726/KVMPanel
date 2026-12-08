/* SPDX-License-Identifier: GPL-2.0-only */
/*
 * hifi4-sramtest probe.S
 * Created on Dec 07, 2026
 * Author: @POEG1726
 *
 * The only two memory access instructions the probe performs against the
 * tested addresses: the l32i at probe_load_pc and the s32i at
 * probe_store_pc. Both functions take a standard entry instruction because
 * windowed call8/call4 rotation is performed by ENTRY (the GCC callers pass
 * arguments in a10/a11): a leaf without ENTRY would read the wrong a2/a3.
 * The exception handler (start.S probe_exc) knows the two labeled memory
 * instructions and resumes at the matching recovery label with a2=1 (fault).
 * The second store of probe_read32 writes only into the uncached result
 * page, so it is not labeled; if the DDR view of the result page ever faults
 * the run halts with a KVEX record, which is correct: the probe cannot
 * report anything then.
 */
	.section .text, "ax"

	.global probe_read32
	.global probe_load_pc
	.global probe_load_recover
	.balign 4
/*
 * int probe_read32(uint32_t addr, uint32_t *out)
 * 0: the word was read into *out. 1: the load faulted (scratch filled by
 * the handler; *out undefined).
 */
probe_read32:
	entry	a1, 32
probe_load_pc:
	l32i	a2, a2, 0	/* the probe load: may fault */
	s32i	a2, a3, 0	/* result page store: expected not to fault */
	movi	a2, 0
	retw
	.balign 4
probe_load_recover:
	movi	a2, 1
	retw

	.global probe_write32
	.global probe_store_pc
	.global probe_store_recover
	.balign 4
/*
 * int probe_write32(uint32_t addr, uint32_t value)
 * 0: the word was written. 1: the store faulted.
 */
probe_write32:
	entry	a1, 32
probe_store_pc:
	s32i	a3, a2, 0	/* the probe store: may fault */
	movi	a2, 0
	retw
	.balign 4
probe_store_recover:
	movi	a2, 1
	retw
