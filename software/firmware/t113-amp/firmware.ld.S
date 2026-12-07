/* SPDX-License-Identifier: GPL-2.0-only */
ENTRY(_start)

#ifndef STACK_SIZE
#define STACK_SIZE 2048
#endif

MEMORY
{
#ifdef HIFI4
	/*
	 * dsp_data is 1 MB of DDR at 0x4fc00000. The first 4 KB hold the resource
	 * table, which Linux updates, through the uncached view. hifi4-start.S maps
	 * region 0x60000000 to the same DDR with write-back caching; everything
	 * else is linked there and loaded through its physical address.
	 */
	iram (rx)    : ORIGIN = 0x00400000, LENGTH = 0x10000
	ram (rw)     : ORIGIN = 0x4fc00000, LENGTH = 0x1000
	cached (rw)  : ORIGIN = 0x6fc01000, LENGTH = 0xff000
	load (rw)    : ORIGIN = 0x4fc01000, LENGTH = 0xff000
#else
	ram (rwx) : ORIGIN = 0x4fa00000, LENGTH = 0x10000
#endif
}

PHDRS
{
	code PT_LOAD FLAGS(5);
	data PT_LOAD FLAGS(6);
#ifdef HIFI4
	private PT_LOAD FLAGS(6);
#endif
}

SECTIONS
{
	.text : {
		KEEP(*(.text.vectors))
		KEEP(*(.literal.boot))
		KEEP(*(.text.boot))
		*(.literal .literal.*)
		*(.text .text.*)
#ifdef HIFI4
	} > iram :code

	/* IRAM takes only 32-bit loads; constants live with the data. */
	.rodata : ALIGN(16) {
		*(.rodata .rodata.* .srodata .srodata.*)
	} > cached AT> load :private
#else
		*(.rodata .rodata.* .srodata .srodata.*)
	} > ram :code
#endif

	.resource_table : ALIGN(8) {
		KEEP(*(.resource_table))
	} > ram :data
#ifdef HIFI4
	/* Six uncached words for the exception record (hifi4-start.S). */
	__exc_diag = ORIGIN(ram) + 0xf00;
	ASSERT(ADDR(.resource_table) + SIZEOF(.resource_table) <= __exc_diag, "resource table overlaps the exception record")
#endif

	.data : ALIGN(8) {
		*(.data .data.* .sdata .sdata.*)
#ifdef HIFI4
	} > cached AT> load :private
#else
	} > ram :data
#endif

	.bss (NOLOAD) : ALIGN(16) {
		*(.bss .bss.* .sbss .sbss.* COMMON)
		. = ALIGN(16);
		. += STACK_SIZE;
		__stack_top = .;
#ifdef HIFI4
	} > cached AT> load :private
#else
	} > ram :data
#endif
}
