/* Variable arguments for vbcc, which has no __builtin_va_start() and so on */
#ifndef _STDARG_H
#define _STDARG_H

#define __NEED_va_list
#include <bits/alltypes.h>

/* The address of the first variable argument: vbcc knows this one */
char *__va_start(void);

#define __va_size(type)	((sizeof(type) + 3) & ~3U)

#define va_start(v, l)	((v) = __va_start())
#define va_end(v)	((v) = 0)
/* A value smaller than its slot is at the slot's end */
#define va_arg(v, type)	(*(type *)(((v) += __va_size(type)) - \
				(sizeof(type) < 4 ? sizeof(type) : __va_size(type))))
#define va_copy(d, s)	((d) = (s))

#endif
