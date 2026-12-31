/*
 * Conversions to 64-bit integers, which gcc's code in the C library and in
 * vbccrt.c calls. libgcc's own are made for shared libraries, with calls
 * that vlink gets wrong (R_68K_PLT32, as if it wasn't relative), so all like
 * that are taken out of our libgcc.a.
 */

unsigned long long __fixunsdfdi(double a);
unsigned long long __fixunssfdi(float a);

long long __fixdfdi(double a)
{
	return a < 0 ? -(long long)__fixunsdfdi(-a) : (long long)__fixunsdfdi(a);
}

long long __fixsfdi(float a)
{
	return a < 0 ? -(long long)__fixunssfdi(-a) : (long long)__fixunssfdi(a);
}

static unsigned long low_word(long double a)
{
	if (a >= 2147483648.0L)
		return (unsigned long)(long)(a - 2147483648.0L) + 0x80000000UL;
	return (long)a;
}

unsigned long long __fixunsxfdi(long double a)
{
	unsigned long high = low_word(a * (1 / 4294967296.0L));
	long double rest = high >> 1;

	rest = (rest * 2 + (high & 1)) * 4294967296.0L;
	return (unsigned long long)high << 32 | low_word(a - rest);
}

long long __fixxfdi(long double a)
{
	return a < 0 ? -(long long)__fixunsxfdi(-a) : (long long)__fixunsxfdi(a);
}
