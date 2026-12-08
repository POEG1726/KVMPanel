/* SPDX-License-Identifier: GPL-2.0-only */
/*
 * hifi4-sramtest link.ld.S - preprocessed with:
 *   xtensa-hifi4-elf-gcc -DSTACK_SIZE=... -E -P -x assembler-with-cpp
 *
 * Hard rules (see README): code only inside the first 16 KiB of IRAM; the
 * resource table and the exception scratch in the dsp_data page at
 * 0x4fc00000; .data/.bss/stack in the dsp_data page at 0x4fc01000, all
 * before the skip block at 0x4fc01f00. The result area (0x4fc02000+) and
 * the skip block live at fixed addresses outside every ELF segment, so the
 * remoteproc loader (which loads ELF segments only) never touches them.
 * Nothing may ever be placed in DRAM0/DRAM1 (0x00420000-0x0045FFFF).
 */
ENTRY(_start)

#ifndef STACK_SIZE
#define STACK_SIZE 0x900
#endif

MEMORY
{
	iram    (rx)  : ORIGIN = 0x00400000, LENGTH = 0x4000
	table   (rw)  : ORIGIN = 0x4fc00000, LENGTH = 0x1000
	ddr     (rw)  : ORIGIN = 0x4fc01000, LENGTH = 0xf00
}

PHDRS
{
	code  PT_LOAD FLAGS(5);
	table PT_LOAD FLAGS(6);
	data  PT_LOAD FLAGS(6);
}

SECTIONS
{
	.text : {
		KEEP(*(.text.vectors))
		KEEP(*(.literal.boot))
		KEEP(*(.text.boot))
		*(.literal .literal.*)
		*(.text .text.*)
	} > iram :code
	__iram_end = .;
	ASSERT(__iram_end <= 0x00404000, "firmware left the first 16 KiB of IRAM")

	.resource_table : ALIGN(8) {
		KEEP(*(.resource_table))
	} > table :table
	__exc_diag = 0x4fc00f00;
	__probe_scratch = 0x4fc00f40;
	__seed = 0x4fc00f80;
	__result_base = 0x4fc02000;
	ASSERT(ADDR(.resource_table) + SIZEOF(.resource_table) <= __exc_diag,
	       "resource table overlaps the exception scratch")

	.data : ALIGN(8) {
		*(.data .data.* .sdata .sdata.*)
		*(.rodata .rodata.* .srodata .srodata.*)
	} > ddr :data

	.bss (NOLOAD) : ALIGN(16) {
		*(.bss .bss.* .sbss .sbss.* COMMON)
		. = ALIGN(16);
	} > ddr :data
	. += STACK_SIZE;
	__stack_top = .;
	ASSERT(__stack_top <= 0x4fc01f00, "data/bss/stack reach the skip block")
}
