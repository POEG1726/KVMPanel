/* SPDX-License-Identifier: GPL-2.0-only */
/*
 * hifi4-sramtest start.S
 * Created on Dec 07, 2026
 * Author: @POEG1726
 *
 * Boot, vectors and exception handling for the HiFi4 local-SRAM probe.
 * Vector block, CPENABLE/PREFCTL/cache/TLB init and the "KVEX" record
 * follow t113-amp/hifi4-start.S. The user/kernel exception vectors go to
 * probe_exc: an exception whose EPC1 is one of the two labeled probe memory
 * instructions is recorded in the probe scratch block and execution resumes
 * at the helper's recovery label. Every other exception writes the KVEX
 * record at __exc_diag (0x4fc00f00, same format as t113-amp), marks the
 * result header HALTED and spins.
 *
 * The handler runs on the exception window with EXCM set and may use only
 * a2/a3; it never touches the faulting frame (exception-window a4..a15) and
 * never uses the stack, so plain rfe returns are safe. The kernel and user
 * exception vectors must therefore be a bare "j probe_exc": a movi a0 there
 * (the usual vector template) would destroy the interrupted code's return
 * address, which the recovered probe helper still needs for its retw.
 */
	.section .text.vectors, "ax"
	.global _vectors
	.balign 1024
_vectors:
	.org 0x000
	s32e a0, a5, -16
	s32e a1, a5, -12
	s32e a2, a5, -8
	s32e a3, a5, -4
	rfwo

	.org 0x040
	l32e a0, a5, -16
	l32e a1, a5, -12
	l32e a2, a5, -8
	l32e a3, a5, -4
	rfwu

	.org 0x080
	s32e a0, a9, -16
	l32e a0, a1, -12
	s32e a1, a9, -12
	s32e a2, a9, -8
	s32e a3, a9, -4
	s32e a4, a0, -32
	s32e a5, a0, -28
	s32e a6, a0, -24
	s32e a7, a0, -20
	rfwo

	.org 0x0c0
	l32e a0, a9, -16
	l32e a1, a9, -12
	l32e a2, a9, -8
	l32e a7, a1, -12
	l32e a3, a9, -4
	l32e a4, a7, -32
	l32e a5, a7, -28
	l32e a6, a7, -24
	l32e a7, a7, -20
	rfwu

	.org 0x100
	s32e a0, a13, -16
	l32e a0, a1, -12
	s32e a1, a13, -12
	s32e a2, a13, -8
	s32e a3, a13, -4
	s32e a4, a0, -48
	s32e a5, a0, -44
	s32e a6, a0, -40
	s32e a7, a0, -36
	s32e a8, a0, -32
	s32e a9, a0, -28
	s32e a10, a0, -24
	s32e a11, a0, -20
	rfwo

	.org 0x140
	l32e a0, a13, -16
	l32e a1, a13, -12
	l32e a2, a13, -8
	l32e a11, a1, -12
	l32e a3, a13, -4
	l32e a4, a11, -48
	l32e a5, a11, -44
	l32e a6, a11, -40
	l32e a7, a11, -36
	l32e a8, a11, -32
	l32e a9, a11, -28
	l32e a10, a11, -24
	l32e a11, a11, -20
	rfwu

	/*
	 * Level 2-4, NMI, kernel, user and double exception vectors. Kernel
	 * and user go to the probe fault handler as a bare jump (see header:
	 * a0 must survive for rfe + retw recovery); everything else halts
	 * with a KVEX record (a0 = vector offset, never returns).
	 */
	.org 0x17c
	movi a0, 0x17c
	j exc_halt
	.org 0x19c
	movi a0, 0x19c
	j exc_halt
	.org 0x1bc
	movi a0, 0x1bc
	j exc_halt
	.org 0x1dc
	movi a0, 0x1dc
	j exc_halt
	.org 0x1fc
	j probe_exc
	.org 0x21c
	j probe_exc
	.org 0x23c
	movi a0, 0x23c
	j exc_halt
	.org 0x25c
	movi a0, 0x25c
	j exc_halt

	.section .text.boot, "ax"
	.literal_position
	.global _start
	.balign 4
_start:
	/* Same core init as t113-amp/hifi4-start.S; comments kept short. */
	movi a2, 0
	wsr a2, windowbase
	movi a2, 1
	wsr a2, windowstart
	movi a2, 0x4000f
	wsr a2, ps
	movi a2, 0
	wsr a2, intenable
	movi a2, _vectors
	wsr a2, vecbase
	/*
	 * CPENABLE 224, PREFCTL 40, FCR 232, FSR 233. This probe uses no
	 * coprocessor, but CPENABLE/FCR/FSR have no defined reset value.
	 */
	movi a2, 0xff
	wsr a2, 224
	movi a2, 0x44
	wsr a2, 40
	rsync
	movi a2, 0
#ifdef __clang__
	wur.fcr a2
	wur.fsr a2
#else
	/* The GCC overlay has no FPU, so its assembler rejects these registers. */
	.byte 0x20, 0xe8, 0xf3	/* wur.fcr a2 */
	.byte 0x20, 0xe9, 0xf3	/* wur.fsr a2 */
#endif
	rsync

	/* Invalidate the whole undefined data cache (32 KB, 64-byte lines). */
	movi a3, 0
	movi a4, 32768
1:	dii a3, 0
	addi a3, a3, 64
	bltu a3, a4, 1b
	dsync

	/*
	 * Keep translation and bypass the cache for mailbox MMIO (region 0)
	 * and the DDR aperture (region 2): all probe firmware data lives in
	 * the uncached 0x4fc00000 view only, no cached 0x60000000 alias is
	 * set up.
	 */
	movi a3, 0
	movi a4, 0x40000000
	rdtlb1 a2, a3
	srli a2, a2, 4
	slli a2, a2, 4
	addi a2, a2, 2
	wdtlb a2, a3
	rdtlb1 a2, a4
	srli a2, a2, 4
	slli a2, a2, 4
	addi a5, a2, 2
	wdtlb a5, a4
	dsync

	/* Clear the exception record and probe scratch left by an earlier run. */
	movi a3, __exc_diag
	movi a2, 0
	s32i a2, a3, 0
	s32i a2, a3, 4
	s32i a2, a3, 8
	s32i a2, a3, 12
	s32i a2, a3, 16
	s32i a2, a3, 20
	movi a3, __probe_scratch
	s32i a2, a3, 0
	s32i a2, a3, 4
	s32i a2, a3, 8
	s32i a2, a3, 12
	/* Invalidate the result header so Linux never reads a stale run. */
	movi a3, __result_base
	s32i a2, a3, 0
	memw

	/* Seed for the unique patterns: CCOUNT has no defined reset value. */
	rsr a4, ccount
	movi a3, __seed
	s32i a4, a3, 0
	memw

	movi a1, __stack_top
	/* call4: the root frame then never spills its a4-a7 through a bogus caller sp. */
	call4 sramtest_run
	.global sramtest_spin
sramtest_spin:
	j sramtest_spin

/*
 * Probe fault handler (kernel and user exception vectors). Only the two
 * labeled probe memory instructions (probe.S: probe_load_pc / probe_store_pc)
 * resume; on one of them the handler stores {kind, EXCCAUSE, EXCVADDR, EPC1}
 * into __probe_scratch, points EPC1 at the matching recovery label and rfe's.
 * Any other exception falls through to exc_halt.
 */
	.balign 4
	.global probe_exc
probe_exc:
	rsr a2, epc1
	movi a3, probe_load_pc
	beq a2, a3, exc_load
	movi a3, probe_store_pc
	beq a2, a3, exc_store
	/*
	 * Fatal: a0 no longer matters, record the vector. PS.UM stays 0, so
	 * this is always the kernel vector (XCHAL_KERNEL_VECOFS 0x1fc).
	 */
	movi a0, 0x1fc
	j exc_halt

exc_load:
	movi a3, __probe_scratch
	movi a2, 1			/* kind 1: load faulted */
	s32i a2, a3, 0
	rsr a2, exccause
	s32i a2, a3, 4
	rsr a2, excvaddr
	s32i a2, a3, 8
	rsr a2, epc1
	s32i a2, a3, 12
	memw
	movi a2, probe_load_recover
	wsr a2, epc1
	rfe

exc_store:
	movi a3, __probe_scratch
	movi a2, 2			/* kind 2: store faulted */
	s32i a2, a3, 0
	rsr a2, exccause
	s32i a2, a3, 4
	rsr a2, excvaddr
	s32i a2, a3, 8
	rsr a2, epc1
	s32i a2, a3, 12
	memw
	movi a2, probe_store_recover
	wsr a2, epc1
	rfe

/*
 * Unexpected exception: mark the result header HALTED, then store the vector
 * offset (a0, set by the halt-path vectors and by probe_exc), EXCCAUSE,
 * EPC1, EXCVADDR and DEPC in __exc_diag and
 * "KVEX" in its first word (t113-amp format), and stop. The registers are
 * not restored: this never returns.
 */
	.balign 4
	.global exc_halt
exc_halt:
	movi a1, __result_base
	movi a2, 3			/* state HALTED */
	s32i a2, a1, 8
	memw
	movi a1, __exc_diag
	rsr a3, exccause
	s32i a3, a1, 8
	rsr a3, epc1
	s32i a3, a1, 12
	rsr a3, excvaddr
	s32i a3, a1, 16
	rsr a3, depc
	s32i a3, a1, 20
	s32i a0, a1, 4
	memw
	movi a2, 0x5845564b
	s32i a2, a1, 0
	memw
	.global exc_halt_spin
exc_halt_spin:
	j exc_halt_spin
