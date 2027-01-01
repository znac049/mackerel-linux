/*
 * The C library's functions that return a double, for programs built with
 * softcc. They return it in fp0, and those expect it in d0 and d1. The
 * arguments (two doubles at most) are passed in the same way by both.
 */
	.text
	.macro	soft names:vararg
	.irp	f, \names
	.globl	__sf_\f
	.type	__sf_\f, @function
__sf_\f:
	.rept	4
	move.l	16(%sp), -(%sp)
	.endr
	jsr	\f
	lea	16(%sp), %sp
	fmove.d	%fp0, -(%sp)
	move.l	(%sp)+, %d0
	move.l	(%sp)+, %d1
	rts
	.size	__sf_\f, . - __sf_\f
	.endr
	.endm

	soft	acos, asin, atan, atan2, ceil, cos, cosh, exp, floor, fmod
	soft	frexp, ldexp, log, log10, log2, pow, rint, round, sin, sinh
	soft	sqrt, tan, tanh, trunc, strtod, atof, __difftime64

	.section .note.GNU-stack, "", @progbits
