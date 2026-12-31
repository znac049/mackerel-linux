# C compiler and make for the SBC-3

`build.sh` makes `cc-sbc3.tar.gz`, a C compiler, `make`, and the C library and
headers, to compile Linux programs on the board itself:

    sbc3/initrd/build.sh                            (first, for the C library)
    sbc3/toolchain/build.sh ~/mega-micros-sbc3

To install it, as root on the board (it takes 13 MB):

    gunzip -c cc-sbc3.tar.gz | tar x -C /
    sync

Then `cc -o hello hello.c`, or `make`. `cc.c` lists cc's options at the top.
Have swap on (`swapon /dev/...`), as big source files need more memory than
the board has to spare.

## What it is

The compiler is Mega-DOS's: vbcc, vasm, vlink, ar and make (pdpmake), built
for Linux from the mega-micros-sbc3 repository. `cc.c` is its cc, changed to
suit. The C library is musl, the same as the rest of the root disk uses.
Programs are static, and use the FPU's instructions, which the kernel
emulates.

There's also what Makefiles and scripts use that the root disk leaves out to
stay small: awk, basename, bc, comm, dirname, expr, install, nohup, od, patch,
strings, tee, tsort, uniq, xargs, and a tar that can make archives.

- `vbcc-fixes.diff` and `vbcc-linux.diff` are applied to a copy of vbcc. The
  first fixes bugs that Mega-DOS's had too, and is left out if they've been
  fixed there; the second is only for Linux.
- `libpick.c` chooses the parts of the C library that a program needs, before
  vlink runs. That takes a third of the time and memory.
- `build.sh` changes some of musl's headers, and makes the library agree with
  vbcc where gcc does things differently (long double, 64-bit times).

## What it can't do

- Compare NaNs: `if (a < b)` can be true when one is a NaN. isnan() works.
- C11, `_Complex`, wide strings (`L"..."`), structs and unions without names,
  gcc's inline assembler, C++ and shared libraries. `__attribute__` is ignored.
  `long double` is the same as `double`.
- Link with objects made by gcc and the root disk's own musl: the time
  functions have different names.

## Licence

vbcc is free to use for non-commercial work, but changed copies may not be
given away, and this is one. So don't publish `cc-sbc3.tar.gz`.
