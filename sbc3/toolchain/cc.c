/*
MIT License

Copyright (c) 2026 Bob Green

Permission is hereby granted, free of charge, to any person obtaining a copy
of this software and associated documentation files (the "Software"), to deal
in the Software without restriction, including without limitation the rights
to use, copy, modify, merge, publish, distribute, sublicense, and/or sell
copies of the Software, and to permit persons to whom the Software is
furnished to do so, subject to the following conditions:

The above copyright notice and this permission notice shall be included in all
copies or substantial portions of the Software.

THE SOFTWARE IS PROVIDED "AS IS", WITHOUT WARRANTY OF ANY KIND, EXPRESS OR
IMPLIED, INCLUDING BUT NOT LIMITED TO THE WARRANTIES OF MERCHANTABILITY,
FITNESS FOR A PARTICULAR PURPOSE AND NONINFRINGEMENT. IN NO EVENT SHALL THE
AUTHORS OR COPYRIGHT HOLDERS BE LIABLE FOR ANY CLAIM, DAMAGES OR OTHER
LIABILITY, WHETHER IN AN ACTION OF CONTRACT, TORT OR OTHERWISE, ARISING FROM,
OUT OF OR IN CONNECTION WITH THE SOFTWARE OR THE USE OR OTHER DEALINGS IN THE
SOFTWARE.
*/

/*
 * cc: compiles and links C programs, as cc does on Unix, by running
 * vbccm68k, vasm and vlink in turn. This is Mega-DOS's cc, changed to make
 * Linux programs: statically linked, with musl as the C library.
 *
 *   cc hello.c                  compile and link to a.out
 *   cc -o hello hello.c util.c  compile both, link to hello
 *   cc -c util.c                compile to util.o, don't link
 *   cc -S util.c                compile to util.s (assembler)
 *   cc -E util.c                preprocess, to the screen
 *   cc -o hello hello.o util.o  link objects
 *
 * Files ending .c are compiled, .s, .S and .asm assembled, and anything
 * else (.o, .a) passed to the linker, in the order given, with the -l
 * libraries.
 *
 * Options:
 *   -c -S -E           stop after compiling, after generating assembler,
 *                      or after preprocessing
 *   -o file            the output (a.out when linking)
 *   -O0 -O -O1 -O2 -O3 -Os  optimisation (vbcc's -O=0, 991 for the rest,
 *                      and -size for -Os); -O=n passes n straight to vbcc.
 *                      Without any, vbcc's light default (-O=1).
 *                      vbcc's own -O2, -O=1023, isn't used for -O2: it takes
 *                      many times longer, and gets some programs wrong
 *   -Idir -Dname[=val] the preprocessor
 *   -Ldir -lname       the linker
 *   -s                 strip the program
 *   -nostdlib          no crt1.o, libc or libgcc
 *   -std=c89 (or c90, ansi) / -ansi   C89; anything else is C99
 *   -w                 no warnings; -Werror makes them errors
 *   -funsigned-char    plain char is unsigned
 *   -Wl,a,b -Wa,a,b -Wc,a,b  pass a and b to vlink, vasm or vbccm68k
 *   -k                 keep the intermediate files
 *   -v                 show each command before running it
 *   Ignored: -g, -pipe, -pedantic, -static, -U, and other -W, -f, -m and
 *   -M options.
 *
 * The headers, the library and the tools are found from where cc itself
 * is: /usr/bin/cc uses /usr/include, /usr/lib and /usr/bin. -B dir
 * overrides that.
 *
 * Intermediate files go in $TMPDIR, or /tmp, and are removed afterwards.
 */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <errno.h>
#include <unistd.h>
#include <limits.h>
#include <spawn.h>
#include <signal.h>
#include <sys/wait.h>
#include <sys/stat.h>

#define PROG            "cc"
#define TOOL_ARGS       512

enum stage { STAGE_PREPROCESS, STAGE_ASSEMBLER, STAGE_OBJECT, STAGE_LINK };

static enum stage stop_at = STAGE_LINK;
static const char *output;
static int verbose;
static int keep_temps;
static int strip;
static int no_stdlib;

// The warnings to leave out: the C library's math.h has commas whose left
// side does nothing (129), and its netinet/ip.h bit-fields in chars (51).
// "extern" on a function's definition is nothing to worry about (120),
// nor is "(void)x;" (153).
static const char *warnings = "-dontwarn=51,120,129,153";

extern char **environ;

static char root[PATH_MAX];

// In libpick.c
int pick_libs(const char *lib_paths[], int n, const char *files[], int n_files, char *outs[]);

// Options for each tool, from the command line
static const char **cc_opts;        // vbccm68k: -D, -I, -O, ...
static int n_cc_opts;
static const char **as_opts;        // vasm
static int n_as_opts;
static const char **ld_opts;        // vlink: -L, -Wl
static int n_ld_opts;
static const char **ld_inputs;      // objects and -l, in order
static int n_ld_inputs;

// Files to remove at the end
static char **temps;
static int n_temps;
static int temp_seq;

static void *xmalloc(size_t n) {
    void *p = malloc(n);

    if (p == NULL) {
        fprintf(stderr, PROG ": out of memory\n");
        exit(1);
    }
    return p;
}

static char *xstrdup(const char *s) {
    char *p = xmalloc(strlen(s) + 1);

    strcpy(p, s);
    return p;
}

static char *concat(const char *a, const char *b) {
    char *p = xmalloc(strlen(a) + strlen(b) + 1);

    strcpy(p, a);
    strcat(p, b);
    return p;
}

static int file_exists(const char *path) {
    struct stat sb;

    return (stat(path, &sb) == 0) && S_ISREG(sb.st_mode);
}

static void remove_temps(void) {
    if (keep_temps) {
        return;
    }
    for (int i = 0; i < n_temps; i++) {
        unlink(temps[i]);
    }
    n_temps = 0;
}

// ^C: leave nothing behind
static void on_signal(int sig) {
    remove_temps();
    signal(sig, SIG_DFL);
    raise(sig);
}

static void fail(void) {
    remove_temps();
    exit(1);
}

static char *new_temp(const char *suffix) {
    const char *dir = getenv("TMPDIR");
    char name[PATH_MAX];

    snprintf(name, sizeof(name), "%s/cc%d-%d%s", ((dir != NULL) && (*dir != '\0')) ? dir : "/tmp",
        (int)getpid(), temp_seq++, suffix);
    temps[n_temps++] = xstrdup(name);
    return temps[n_temps - 1];
}

// Where cc's own files are: the directory above the one cc is in
static void find_root(void) {
    ssize_t len = readlink("/proc/self/exe", root, sizeof(root) - 1);
    char *p;

    if (len > 0) {
        root[len] = '\0';
        for (int i = 0; i < 2; i++) {
            p = strrchr(root, '/');
            if (p != NULL) {
                *p = '\0';
            }
        }
    }
    else {
        strcpy(root, "/usr");
    }
}

// A tool's full name: in root's bin if it's there, otherwise searched for
static const char *tool_path(const char *name) {
    static char path[PATH_MAX + 32];

    snprintf(path, sizeof(path), "%s/bin/%s", root, name);
    return file_exists(path) ? path : name;
}

// Run a tool, returning its exit status (or -1 if it couldn't be run)
static int run(const char *argv[]) {
    int status;
    int err;
    pid_t pid;

    if (verbose) {
        for (int i = 0; argv[i] != NULL; i++) {
            fprintf(stderr, "%s%s", (i == 0) ? "" : " ", argv[i]);
        }
        fprintf(stderr, "\n");
    }

    err = posix_spawnp(&pid, argv[0], NULL, NULL, (char *const *)argv, environ);
    if (err != 0) {
        fprintf(stderr, PROG ": can't run %s: %s\n", argv[0], strerror(err));
        return -1;
    }
    while (waitpid(pid, &status, 0) < 0) {
        if (errno != EINTR) {
            return -1;
        }
    }
    if (WIFSIGNALED(status)) {
        fprintf(stderr, PROG ": %s: %s\n", argv[0], strsignal(WTERMSIG(status)));
        return -1;
    }
    return WEXITSTATUS(status);
}

// The name of a file with its directory and suffix changed: "dir/x.c" -> "x.o"
static char *base_with(const char *src, const char *suffix) {
    const char *b = strrchr(src, '/');
    const char *dot;
    char *out;
    size_t len;

    b = (b != NULL) ? b + 1 : src;
    dot = strrchr(b, '.');
    len = (dot != NULL) ? (size_t)(dot - b) : strlen(b);
    out = xmalloc(len + strlen(suffix) + 1);
    memcpy(out, b, len);
    strcpy(out + len, suffix);
    return out;
}

static const char *suffix_of(const char *name) {
    const char *b = strrchr(name, '/');
    const char *dot;

    b = (b != NULL) ? b + 1 : name;
    dot = strrchr(b, '.');
    return (dot != NULL) ? dot : "";
}

static void add(const char ***list, int *n, const char *s) {
    (*list)[(*n)++] = s;
}

// Add each comma-separated part of s (after its "-Wx,")
static void add_commas(const char ***list, int *n, const char *s) {
    char *copy = xstrdup(s);
    char *p = copy;

    while (p != NULL) {
        char *comma = strchr(p, ',');

        if (comma != NULL) {
            *comma++ = '\0';
        }
        if (*p != '\0') {
            add(list, n, p);
        }
        p = comma;
    }
}

static void build_args(const char *args[], int *n, const char **opts, int n_opts) {
    for (int i = 0; i < n_opts; i++) {
        if (*n < TOOL_ARGS - 1) {
            args[(*n)++] = opts[i];
        }
    }
}

static int too_many(int n) {
    if (n >= TOOL_ARGS - 1) {
        fprintf(stderr, PROG ": too many options\n");
        return 1;
    }
    return 0;
}

/*
 * C to assembler, in the file named out (or, for -E, preprocessed C to
 * out, or to the screen)
 */
static int compile(const char *src, const char *out) {
    const char *args[TOOL_ARGS];
    char inc[PATH_MAX + 32];
    char oname[PATH_MAX + 32];
    char *s_out = (char *)out;
    int n = 0;

    snprintf(inc, sizeof(inc), "-I%s/include", root);

    args[n++] = tool_path("vbccm68k");
    args[n++] = "-quiet";
    args[n++] = "-elf";
    args[n++] = "-cpu=68030";
    // The kernel emulates the FPU, and the C library passes doubles in it
    args[n++] = "-fpu=68881";
    // gcc's words, for headers and programs that expect them
    args[n++] = "-D__attribute__(x)=";
    args[n++] = "-D__extension__=";
    args[n++] = "-D__inline__=inline";
    args[n++] = "-D__const__=const";
    args[n++] = "-D__volatile__=volatile";
    args[n++] = "-D__signed__=signed";
    args[n++] = "-D__linux__=1";
    args[n++] = "-D__unix__=1";
    args[n++] = "-D__m68k__=1";
    args[n++] = "-D__mc68030__=1";
    args[n++] = warnings;
    build_args(args, &n, cc_opts, n_cc_opts);
    args[n++] = inc;
    if (stop_at == STAGE_PREPROCESS) {
        args[n++] = "-E";
        s_out = new_temp(".s");
    }
    args[n++] = src;
    snprintf(oname, sizeof(oname), "-o=%s", s_out);
    args[n++] = oname;
    if (too_many(n)) {
        return 1;
    }
    args[n] = NULL;

    if (run(args) != 0) {
        return 1;
    }

    if (stop_at == STAGE_PREPROCESS) {
        // vbcc writes it next to the source, as x.i
        char *i_name;
        const char *dot = strrchr(src, '.');
        const char *slash = strrchr(src, '/');
        size_t len = ((dot != NULL) && ((slash == NULL) || (dot > slash))) ? (size_t)(dot - src) : strlen(src);
        FILE *f;
        int c;

        i_name = xmalloc(len + 3);
        memcpy(i_name, src, len);
        strcpy(i_name + len, ".i");

        if (out != NULL) {
            unlink(out);
            if (rename(i_name, out) != 0) {
                fprintf(stderr, PROG ": can't rename %s to %s\n", i_name, out);
                return 1;
            }
            return 0;
        }

        f = fopen(i_name, "r");
        if (f == NULL) {
            fprintf(stderr, PROG ": can't read %s\n", i_name);
            return 1;
        }
        while ((c = getc(f)) != EOF) {
            putchar(c);
        }
        fclose(f);
        unlink(i_name);
    }

    return 0;
}

static int assemble(const char *src, const char *out) {
    const char *args[TOOL_ARGS];
    int n = 0;

    args[n++] = tool_path("vasm");
    args[n++] = "-quiet";
    args[n++] = "-Felf";
    args[n++] = "-elfregs";
    args[n++] = "-nolocpfx";
    args[n++] = "-nowarn=62";
    // C names that are the same as instructions and directives
    args[n++] = "-nowarn=40";
    args[n++] = "-nowarn=41";
    args[n++] = "-m68030";
    args[n++] = "-m68881";
    build_args(args, &n, as_opts, n_as_opts);
    args[n++] = "-o";
    args[n++] = out;
    args[n++] = src;
    if (too_many(n)) {
        return 1;
    }
    args[n] = NULL;

    if (run(args) != 0) {
        unlink(out);
        return 1;
    }
    return 0;
}

// The file for -lname: from the -L directories, then our own
static const char *find_lib(const char *name) {
    char *path = xmalloc(PATH_MAX + 32);

    for (int i = 0; i < n_ld_opts; i++) {
        if (strncmp(ld_opts[i], "-L", 2) == 0) {
            snprintf(path, PATH_MAX, "%s/lib%s.a", ld_opts[i] + 2, name);
            if (file_exists(path)) {
                return path;
            }
        }
    }
    snprintf(path, PATH_MAX, "%s/lib/lib%s.a", root, name);
    return path;
}

/*
 * Add the C library, and what goes with it: only the parts the program needs,
 * if they can be picked out
 */
static void add_std_libs(const char **args, int *n, const char *crt1, const char *crti) {
    // What vbcc needs is first: some of it replaces functions in the C library
    static const char *names[] = { "vbcc", "c", "gcc" };
    const char *libs[3];
    char *picked[3];
    const char **files = xmalloc(sizeof(char *) * (n_ld_inputs + 2));
    int n_files = 0;
    int ok;

    for (int i = 0; i < 3; i++) {
        libs[i] = find_lib(names[i]);
        picked[i] = new_temp(".a");
    }
    files[n_files++] = crt1;
    files[n_files++] = crti;
    for (int i = 0; i < n_ld_inputs; i++) {
        const char *f = ld_inputs[i];

        if (strcmp(f, "-lc") == 0) {
            continue;
        }
        files[n_files++] = (strncmp(f, "-l", 2) == 0) ? find_lib(f + 2) : f;
    }
    ok = (pick_libs(libs, 3, files, n_files, picked) == 0);
    for (int i = 0; i < 3; i++) {
        args[(*n)++] = ok ? picked[i] : libs[i];
    }
}

static int link_program(void) {
    const char **args = xmalloc(sizeof(char *) * (n_ld_opts + n_ld_inputs + 16));
    char script[PATH_MAX + 32];
    char libdir[PATH_MAX + 32];
    char crt1[PATH_MAX + 32];
    char crti[PATH_MAX + 32];
    char crtn[PATH_MAX + 32];
    const char *out = (output != NULL) ? output : "a.out";
    int n = 0;

    snprintf(script, sizeof(script), "-T%s/lib/linux.ld", root);
    snprintf(libdir, sizeof(libdir), "-L%s/lib", root);
    snprintf(crt1, sizeof(crt1), "%s/lib/crt1.o", root);
    snprintf(crti, sizeof(crti), "%s/lib/crti.o", root);
    snprintf(crtn, sizeof(crtn), "%s/lib/crtn.o", root);

    args[n++] = tool_path("vlink");
    args[n++] = "-b";
    args[n++] = "elf32m68k";
    // Leave out what the program doesn't use
    args[n++] = "-gc-all";
    // libm.a and others have nothing in: it's all in libc.a
    args[n++] = "-nowarn=38";
    if (strip) {
        args[n++] = "-s";
    }
    args[n++] = script;
    for (int i = 0; i < n_ld_opts; i++) {
        args[n++] = ld_opts[i];
    }
    args[n++] = libdir;
    args[n++] = "-o";
    args[n++] = out;
    if (!no_stdlib) {
        args[n++] = crt1;
        args[n++] = crti;
    }
    for (int i = 0; i < n_ld_inputs; i++) {
        if ((strcmp(ld_inputs[i], "-lc") == 0) && !no_stdlib) {
            continue;           // it's added below
        }
        args[n++] = ld_inputs[i];
    }
    if (!no_stdlib) {
        add_std_libs(args, &n, crt1, crti);
        args[n++] = crtn;
    }
    args[n] = NULL;

    // Make a new file, as the old program may be running
    if (file_exists(out)) {
        unlink(out);
    }
    if (run(args) != 0) {
        unlink(out);
        return 1;
    }
    return 0;
}

// How many of the files are -l libraries
static int n_libs(const char **files, int n) {
    int libs = 0;

    for (int i = 0; i < n; i++) {
        if (strncmp(files[i], "-l", 2) == 0) {
            libs++;
        }
    }
    return libs;
}

static void usage(void) {
    fprintf(stderr,
        "usage: " PROG " [-c|-S|-E] [-o file] [-O[n]] [-Idir] [-Dname[=val]]\n"
        "          [-Ldir] [-lname] [-s] [-v] [-k] [-Wl,opts] file...\n");
    exit(1);
}

// The argument of an option, either joined (-Idir) or next (-I dir)
static const char *opt_arg(int argc, char *argv[], int *i, int skip) {
    if (argv[*i][skip] != '\0') {
        return &argv[*i][skip];
    }
    if (*i + 1 >= argc) {
        fprintf(stderr, PROG ": %s needs an argument\n", argv[*i]);
        exit(1);
    }
    return argv[++(*i)];
}

int main(int argc, char *argv[]) {
    const char **sources;
    int n_sources = 0;
    size_t cap = argc * 2 + 8;
    const char *root_opt = NULL;
    const char *optimise = "-O=1";

    // Enough room in each list for every option, even split at commas
    for (int i = 1; i < argc; i++) {
        cap += strlen(argv[i]);
    }
    sources = xmalloc(sizeof(char *) * (argc + 1));
    cc_opts = xmalloc(sizeof(char *) * cap);
    as_opts = xmalloc(sizeof(char *) * cap);
    ld_opts = xmalloc(sizeof(char *) * cap);
    ld_inputs = xmalloc(sizeof(char *) * cap);
    temps = xmalloc(sizeof(char *) * (cap + 3));

    for (int i = 1; i < argc; i++) {
        char *a = argv[i];

        if ((a[0] != '-') || (a[1] == '\0')) {
            sources[n_sources++] = a;
            continue;
        }

        if (strcmp(a, "-c") == 0) {
            stop_at = STAGE_OBJECT;
        }
        else if (strcmp(a, "-S") == 0) {
            stop_at = STAGE_ASSEMBLER;
        }
        else if (strcmp(a, "-E") == 0) {
            stop_at = STAGE_PREPROCESS;
        }
        else if (strncmp(a, "-o", 2) == 0) {
            output = opt_arg(argc, argv, &i, 2);
        }
        else if (strcmp(a, "-v") == 0) {
            verbose = 1;
        }
        else if ((strcmp(a, "-k") == 0) || (strcmp(a, "-save-temps") == 0)) {
            keep_temps = 1;
        }
        else if (strcmp(a, "-s") == 0) {
            strip = 1;
        }
        else if (strcmp(a, "-dumpmachine") == 0) {
            printf("m68k-linux-musl\n");
            return 0;
        }
        else if (strcmp(a, "-shared") == 0) {
            fprintf(stderr, PROG ": shared libraries aren't supported\n");
            return 1;
        }
        else if (strcmp(a, "-static") == 0) {
            // Programs always are
        }
        else if ((strcmp(a, "-MF") == 0) || (strcmp(a, "-MT") == 0) || (strcmp(a, "-MQ") == 0)) {
            i++;
        }
        else if (strcmp(a, "-nostdlib") == 0) {
            no_stdlib = 1;
        }
        else if (strncmp(a, "-B", 2) == 0) {
            root_opt = opt_arg(argc, argv, &i, 2);
        }
        else if (strncmp(a, "-O=", 3) == 0) {
            optimise = a;
        }
        else if (a[1] == 'O') {
            if (strcmp(a, "-O0") == 0) {
                optimise = "-O=0";
            }
            else if (strcmp(a, "-Os") == 0) {
                optimise = "-O=991";
                add(&cc_opts, &n_cc_opts, "-size");
            }
            else {
                optimise = "-O=991";
            }
        }
        else if ((a[1] == 'I') || (a[1] == 'D')) {
            const char *v = opt_arg(argc, argv, &i, 2);
            char *opt = xmalloc(strlen(v) + 3);

            opt[0] = '-';
            opt[1] = a[1];
            strcpy(opt + 2, v);
            add(&cc_opts, &n_cc_opts, opt);
            if (a[1] == 'I') {
                // vasm can include from the same places
                add(&as_opts, &n_as_opts, opt);
            }
        }
        else if (a[1] == 'U') {
            (void)opt_arg(argc, argv, &i, 2);
            fprintf(stderr, PROG ": warning: -U isn't supported, ignored\n");
        }
        else if (a[1] == 'L') {
            add(&ld_opts, &n_ld_opts, concat("-L", opt_arg(argc, argv, &i, 2)));
        }
        else if (a[1] == 'l') {
            // Kept in its place among the files: the order matters to vlink
            sources[n_sources++] = concat("-l", opt_arg(argc, argv, &i, 2));
        }
        else if (strncmp(a, "-Wl,", 4) == 0) {
            add_commas(&ld_opts, &n_ld_opts, a + 4);
        }
        else if (strncmp(a, "-Wa,", 4) == 0) {
            add_commas(&as_opts, &n_as_opts, a + 4);
        }
        else if (strncmp(a, "-Wc,", 4) == 0) {
            add_commas(&cc_opts, &n_cc_opts, a + 4);
        }
        else if (strcmp(a, "-w") == 0) {
            warnings = "-dontwarn=-1";
        }
        else if (strcmp(a, "-Werror") == 0) {
            add(&cc_opts, &n_cc_opts, "-warnings-as-errors");
        }
        else if ((strcmp(a, "-ansi") == 0) || (strcmp(a, "-std=c89") == 0) ||
                 (strcmp(a, "-std=c90") == 0) || (strcmp(a, "-std=gnu89") == 0) ||
                 (strcmp(a, "-std=gnu90") == 0)) {
            add(&cc_opts, &n_cc_opts, "-c89");
        }
        else if (strcmp(a, "-funsigned-char") == 0) {
            add(&cc_opts, &n_cc_opts, "-unsigned-char");
        }
        else if ((strncmp(a, "-std=", 5) == 0) || (strcmp(a, "-g") == 0) ||
                 (strncmp(a, "-g", 2) == 0) || (strcmp(a, "-pipe") == 0) ||
                 (strncmp(a, "-pedantic", 9) == 0) ||
                 (a[1] == 'W') || (a[1] == 'M') || (a[1] == 'f') || (a[1] == 'm')) {
            // Accepted, for Makefiles written for gcc, but they do nothing
        }
        else {
            fprintf(stderr, PROG ": unknown option %s\n", a);
            usage();
        }
    }

    if (n_sources == n_libs(sources, n_sources)) {
        fprintf(stderr, PROG ": no input files\n");
        usage();
    }
    add(&cc_opts, &n_cc_opts, optimise);

    if ((output != NULL) && (stop_at != STAGE_LINK)) {
        int n_to_build = 0;

        for (int i = 0; i < n_sources; i++) {
            const char *sfx = suffix_of(sources[i]);

            if ((strcmp(sfx, ".c") == 0) || ((stop_at == STAGE_OBJECT) &&
                ((strcmp(sfx, ".s") == 0) || (strcmp(sfx, ".S") == 0) || (strcmp(sfx, ".asm") == 0)))) {
                n_to_build++;
            }
        }
        if (n_to_build > 1) {
            fprintf(stderr, PROG ": -o can't be used with -c, -S or -E and more than one file\n");
            exit(1);
        }
    }

    if (root_opt != NULL) {
        snprintf(root, sizeof(root), "%s", root_opt);
    }
    else {
        find_root();
    }

    signal(SIGINT, on_signal);
    signal(SIGTERM, on_signal);
    signal(SIGHUP, on_signal);

    for (int i = 0; i < n_sources; i++) {
        const char *src = sources[i];
        const char *sfx = suffix_of(src);
        int is_c = (strcmp(sfx, ".c") == 0);
        int is_asm = (strcmp(sfx, ".s") == 0) || (strcmp(sfx, ".S") == 0) || (strcmp(sfx, ".asm") == 0);
        const char *s_file;
        const char *o_file;

        if (strncmp(src, "-l", 2) == 0) {
            if (stop_at == STAGE_LINK) {
                add(&ld_inputs, &n_ld_inputs, src);
            }
            continue;
        }

        if (!is_c && !is_asm) {
            // An object or library, for the linker
            if (stop_at == STAGE_LINK) {
                if (!file_exists(src)) {
                    fprintf(stderr, PROG ": %s: no such file\n", src);
                    fail();
                }
                add(&ld_inputs, &n_ld_inputs, src);
            }
            continue;
        }

        if (!file_exists(src)) {
            fprintf(stderr, PROG ": %s: no such file\n", src);
            fail();
        }

        if (is_c) {
            if (stop_at == STAGE_PREPROCESS) {
                if (compile(src, output) != 0) {
                    fail();
                }
                remove_temps();
                continue;
            }

            if (stop_at == STAGE_ASSEMBLER) {
                s_file = (output != NULL) ? output : base_with(src, ".s");
            }
            else {
                s_file = new_temp(".s");
            }
            if (compile(src, s_file) != 0) {
                if (stop_at == STAGE_ASSEMBLER) {
                    unlink(s_file);
                }
                fail();
            }
            if (stop_at == STAGE_ASSEMBLER) {
                continue;
            }
        }
        else {
            if (stop_at < STAGE_OBJECT) {
                // Nothing to do to an assembler file before assembling
                continue;
            }
            s_file = src;
        }

        if (stop_at == STAGE_OBJECT) {
            o_file = (output != NULL) ? output : base_with(src, ".o");
        }
        else {
            o_file = new_temp(".o");
        }
        if (assemble(s_file, o_file) != 0) {
            fail();
        }
        add(&ld_inputs, &n_ld_inputs, o_file);
    }

    if (stop_at == STAGE_LINK) {
        if (link_program() != 0) {
            fail();
        }
    }

    remove_temps();
    return 0;
}
