/*
 * lldiv() and imaxdiv() for vbcc's programs. Both compilers return a struct
 * of up to 8 bytes in d0/d1, but for one of 16 gcc uses memory, and vbcc
 * d0/d1/a0/a1. So these replace the C library's.
 */
	.text
	.globl	lldiv, imaxdiv
lldiv:
imaxdiv:
	move.l	16(%sp),-(%sp)		| the remainder
	move.l	16(%sp),-(%sp)
	move.l	16(%sp),-(%sp)
	move.l	16(%sp),-(%sp)
	jsr	__modsint64
	lea	16(%sp),%sp
	move.l	%d1,-(%sp)
	move.l	%d0,-(%sp)
	move.l	24(%sp),-(%sp)		| the quotient
	move.l	24(%sp),-(%sp)
	move.l	24(%sp),-(%sp)
	move.l	24(%sp),-(%sp)
	jsr	__divsint64
	lea	16(%sp),%sp
	move.l	(%sp)+,%a0
	move.l	(%sp)+,%a1
	rts

	.section .note.GNU-stack,"",@progbits
