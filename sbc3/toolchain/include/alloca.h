/* alloca() for vbcc: this is how it makes arrays of variable length */
#ifndef	_ALLOCA_H
#define	_ALLOCA_H

#define	__NEED_size_t
#include <bits/alltypes.h>

void *__allocvla(__reg("d0") size_t) =
	"\taddq.l\t#3,%d0\n\tand.b\t#252,%d0\n\tsub.l\t%d0,%a7\n\tmove.l\t%a7,%d0";

#define alloca(n) __allocvla(n)

#endif
