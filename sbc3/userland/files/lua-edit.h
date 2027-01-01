/* For lua.c: edit lines at its prompt with linenoise, rather than readline */
#include "linenoise.h"

#define lua_initreadline(L)	((void)L, linenoiseSetMultiLine(1), linenoiseHistorySetMaxLen(50))
#define lua_readline(L, b, p)	((void)L, ((b) = linenoise(p)) != NULL)
#define lua_saveline(L, line)	((void)L, linenoiseHistoryAdd(line))
#define lua_freeline(L, b)	((void)L, linenoiseFree(b))
