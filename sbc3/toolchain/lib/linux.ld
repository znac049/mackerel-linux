/* How vlink lays out a Linux program: static, at m68k's usual address */
SECTIONS
{
	. = 0x80000000 + SIZEOF_HEADERS;
	.init : { KEEP(*(.init)) }
	.text : { *(.text .text.* CODE code) }
	.fini : { KEEP(*(.fini)) }
	.rodata : { *(.rodata .rodata.* CSTRING CONST .eh_frame) }
	. = ALIGN(0x2000) + (. & 0x1fff);
	.init_array : {
		__preinit_array_start = .;
		__preinit_array_end = .;
		__init_array_start = .;
		KEEP(*(.init_array .init_array.* .ctors))
		__init_array_end = .;
	}
	.fini_array : {
		__fini_array_start = .;
		KEEP(*(.fini_array .fini_array.* .dtors))
		__fini_array_end = .;
	}
	.data : { *(.data.rel.ro .data.rel.ro.* DATA data .data .data.* .got .got.* .tm_clone_table) }
	.bss : { *(.bss .bss.* BSS bss COMMON) }
	_end = .;
	end = .;
}
