/*

  fp_log.c: floating-point math routines for the Linux-m68k
  floating point emulator.

  Copyright (c) 1998-1999 David Huggins-Daines / Roman Zippel.

  I hereby give permission, free of charge, to copy, modify, and
  redistribute this software, in source or binary form, provided that
  the above copyright notice and the following disclaimer are included
  in all such copies.

  THIS SOFTWARE IS PROVIDED "AS IS", WITH ABSOLUTELY NO WARRANTY, REAL
  OR IMPLIED.

*/

#include "fp_arith.h"
#include "fp_emu.h"
#include "fp_log.h"

struct fp_ext *fp_fsqrt(struct fp_ext *dest, struct fp_ext *src)
{
	unsigned long long bits, root, rem, trial;
	unsigned int remhi, trialhi;
	int i, exp;

	dprint(PINSTR, "fsqrt\n");

	fp_monadic_check(dest, src);

	if (IS_ZERO(dest))
		return dest;

	if (dest->sign) {
		fp_set_nan(dest);
		return dest;
	}
	if (IS_INF(dest))
		return dest;

	/*
	 *		 sqrt(m) * 2^(p)	, if e = 2*p
	 * sqrt(m*2^e) =
	 *		 sqrt(2*m) * 2^(p)	, if e = 2*p + 1
	 *
	 * The mantissa is a 64 bit integer with its top bit set, so the
	 * integer square root of m * 2^63 (or of m * 2^64, if e is odd) is
	 * the mantissa of the result, all 64 bits of it.  It is worked out a
	 * bit at a time, as on paper.  What remains then says how to round.
	 */
	exp = dest->exp - 0x3FFF;
	bits = dest->mant.m64;
	root = 0;
	rem = 0;
	remhi = 0;

	if (!(exp & 1)) {
		/* m * 2^63: the first pair of bits is 0 and the top one of m */
		rem = bits >> 63;
		bits <<= 1;
	} else {
		rem = bits >> 62;
		bits <<= 2;
	}
	/* the first pair is 1, 2 or 3, so the first bit of the root is 1 */
	root = 1;
	rem -= 1;

	/* the remainder is at most twice the root, so 64 bits will do at first */
	for (i = 1; i < 62; i++) {
		rem = (rem << 2) | (bits >> 62);
		bits <<= 2;
		trial = (root << 2) | 1;
		root <<= 1;
		if (rem >= trial) {
			rem -= trial;
			root |= 1;
		}
	}
	for (; i < 64; i++) {
		remhi = (remhi << 2) | (unsigned int)(rem >> 62);
		rem = (rem << 2) | (bits >> 62);
		bits <<= 2;
		trialhi = (unsigned int)(root >> 62);
		trial = (root << 2) | 1;
		root <<= 1;
		if (remhi > trialhi || (remhi == trialhi && rem >= trial)) {
			remhi -= trialhi + (rem < trial);
			rem -= trial;
			root |= 1;
		}
	}

	dest->mant.m64 = root;
	/* (this has to round down, for numbers less than 1) */
	dest->exp = 0x3FFF + (exp >> 1);

	/* a root is never exactly half way between two numbers */
	if (remhi || rem > root)
		dest->lowmant = 0xc0;
	else
		dest->lowmant = rem ? 0x40 : 0;

	return dest;
}

struct fp_ext *fp_fetoxm1(struct fp_ext *dest, struct fp_ext *src)
{
	uprint("fetoxm1\n");

	fp_monadic_check(dest, src);

	return dest;
}

struct fp_ext *fp_fetox(struct fp_ext *dest, struct fp_ext *src)
{
	uprint("fetox\n");

	fp_monadic_check(dest, src);

	return dest;
}

struct fp_ext *fp_ftwotox(struct fp_ext *dest, struct fp_ext *src)
{
	uprint("ftwotox\n");

	fp_monadic_check(dest, src);

	return dest;
}

struct fp_ext *fp_ftentox(struct fp_ext *dest, struct fp_ext *src)
{
	uprint("ftentox\n");

	fp_monadic_check(dest, src);

	return dest;
}

struct fp_ext *fp_flogn(struct fp_ext *dest, struct fp_ext *src)
{
	uprint("flogn\n");

	fp_monadic_check(dest, src);

	return dest;
}

struct fp_ext *fp_flognp1(struct fp_ext *dest, struct fp_ext *src)
{
	uprint("flognp1\n");

	fp_monadic_check(dest, src);

	return dest;
}

struct fp_ext *fp_flog10(struct fp_ext *dest, struct fp_ext *src)
{
	uprint("flog10\n");

	fp_monadic_check(dest, src);

	return dest;
}

struct fp_ext *fp_flog2(struct fp_ext *dest, struct fp_ext *src)
{
	uprint("flog2\n");

	fp_monadic_check(dest, src);

	return dest;
}

struct fp_ext *fp_fgetexp(struct fp_ext *dest, struct fp_ext *src)
{
	dprint(PINSTR, "fgetexp\n");

	fp_monadic_check(dest, src);

	if (IS_INF(dest)) {
		fp_set_nan(dest);
		return dest;
	}
	if (IS_ZERO(dest))
		return dest;

	fp_conv_long2ext(dest, (int)dest->exp - 0x3FFF);

	fp_normalize_ext(dest);

	return dest;
}

struct fp_ext *fp_fgetman(struct fp_ext *dest, struct fp_ext *src)
{
	dprint(PINSTR, "fgetman\n");

	fp_monadic_check(dest, src);

	if (IS_ZERO(dest))
		return dest;

	if (IS_INF(dest))
		return dest;

	dest->exp = 0x3FFF;

	return dest;
}

