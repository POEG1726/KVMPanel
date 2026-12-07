/* SPDX-License-Identifier: GPL-2.0-only */
/*
 * Window overflow and underflow handlers at the aw_axi_cfg0 offsets. The core
 * has 32 address registers, so four call8 frames fill the window and deeper
 * calls (the micarray library) spill to the stack. The sequences are the
 * standard ones from the Xtensa ISA (the same as xtos window-vectors.S).
 * Other vectors spin: interrupts are masked and nothing should fault.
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

	/* Level 2-4, NMI, kernel, user and double exception vectors. */
	.org 0x17c
1:	j 1b
	.org 0x19c
1:	j 1b
	.org 0x1bc
1:	j 1b
	.org 0x1dc
1:	j 1b
	.org 0x1fc
1:	j 1b
	.org 0x21c
1:	j 1b
	.org 0x23c
1:	j 1b

	.section .text.boot, "ax"
	.literal_position
	.global _start
	.balign 4
_start:
	/* Start with a single window and mask interrupts in the polling demo. */
	movi a2, 0
	wsr a2, windowbase
	movi a2, 1
	wsr a2, windowstart
	movi a2, 0x4000f
	wsr a2, ps
	movi a2, _vectors
	wsr a2, vecbase
	rsync

	/*
	 * The data cache (32 KB, 4 ways of 64-byte lines) is undefined after
	 * reset and may hold lines from an earlier run: invalidate every index.
	 */
	movi a3, 0
	movi a4, 32768
1:	dii a3, 0
	addi a3, a3, 64
	bltu a3, a4, 1b
	dsync

	/* Data TLB spanning way: keep translation and bypass the cache for
	 * mailbox MMIO (region 0) and the shared DDR aperture (region 2).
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
	/*
	 * Region 3 (0x60000000) translates to the same DDR as region 2 with
	 * write-back caching (attribute 4). Only firmware-private data is linked
	 * there; vrings, buffers and the resource table stay uncached.
	 */
	movi a4, 0x60000000
	addi a5, a2, 4
	wdtlb a5, a4
	dsync
	movi a1, __stack_top
	/* call4: the root frame then never spills its a4-a7 through a bogus caller sp. */
	call4 echo_run
1:	j 1b
