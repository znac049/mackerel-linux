#!/bin/sh
#
# Build a C compiler and make that run on the SBC-3 itself, under Linux, as an
# archive to unpack on the root disk.
#
#	sbc3/toolchain/build.sh ~/mega-micros-sbc3		(from anywhere)
#
# The compiler is Mega-DOS's: vbcc, vasm, vlink, ar and make are built from
# that repository, here for Linux. cc.c is its cc, changed to match. The C
# library is musl, from sbc3/initrd's build, so run that first.
#
# vbcc isn't free software: it's free to use but not for commercial work, and
# a changed copy, as this one is, may not be given away. So don't publish the
# archive.
#
# Needs: gcc-m68k-linux-gnu, and what sbc3/initrd/build.sh needs

set -e

here=$(cd "$(dirname "$0")" && pwd)
src=$1/src/diskimages/src
if [ $# != 1 ] || [ ! -d "$src/vbcc" ]; then
	echo "usage: $0 <the mega-micros-sbc3 repository>" >&2
	exit 1
fi
src=$(cd "$src" && pwd)
rt=$(cd "$1/src/lib/vbcc" && pwd)
initrd=$here/../initrd/out
sysroot=$initrd/sysroot
if [ ! -e "$sysroot/.done" ] || [ ! -e "$initrd/busybox/.fetched" ]; then
	echo "Run sbc3/initrd/build.sh first" >&2
	exit 1
fi
unset ARCH CROSS_COMPILE KBUILD_OUTPUT O

out=$here/out
root=$out/root
usr=$root/usr
image=$here/cc-sbc3.tar.gz
x=m68k-linux-gnu-
cc="$sysroot/bin/musl-gcc -static -m68030 -Os -w -ffunction-sections -fdata-sections -Wl,--gc-sections -s"

rm -rf "$root"
mkdir -p "$out" "$usr/bin" "$usr/lib"

echo "Building vbcc..."
rm -rf "$out/vbcc"
cp -r "$src/vbcc" "$out/vbcc"
# (these fixes may be in the repository already)
if ! patch -s -R --dry-run -d "$out/vbcc" -p1 < "$here/vbcc-fixes.diff" > /dev/null 2>&1; then
	patch -s -d "$out/vbcc" -p1 < "$here/vbcc-fixes.diff"
fi
patch -s -d "$out/vbcc" -p1 < "$here/vbcc-linux.diff"
(
	cd "$out/vbcc"
	$cc -std=c99 -Imachines/m68k -Imega -I. -Idatatypes \
		-DNO_UCPP_ERROR_FUNCTIONS -o "$usr/bin/vbccm68k" \
		main.c vars.c declaration.c parse_expr.c type_expr.c ic.c \
		machines/m68k/machine.c statements.c supp.c mega/dt.c opt.c \
		av.c rd.c regs.c flow.c cse.c cp.c loop.c alias.c \
		ucpp/assert.c ucpp/cpp.c ucpp/hash.c ucpp/lexer.c \
		ucpp/macro.c ucpp/mem.c ucpp/eval.c
)

echo "Building vasm and vlink..."
fmts=
for f in AOF AOUT BIN COFF ELF GST HANS HUNK IHEX O65 PAP SREC TOS VOBJ WOZ XFIL; do
	fmts="$fmts -DOUT$f"
done
(
	cd "$src/vasm"
	$cc -std=gnu99 -I. -Icpus/m68k -Isyntax/mot -DUNIX $fmts \
		-o "$usr/bin/vasm" vasm.c atom.c expr.c symtab.c symbol.c \
		error.c parse.c reloc.c hugeint.c cond.c listing.c source.c \
		supp.c dwarf.c osdep.c cpus/m68k/cpu.c syntax/mot/syntax.c \
		output_*.c
	cd "$src/vlink"
	$cc -std=gnu99 -I. '-DDEFTARGET="elf32m68k"' -Wl,--allow-multiple-definition \
		-o "$usr/bin/vlink" "$here/lib/vlink-map.c" *.c
)

echo "Building cc, make, ar and strip..."
$cc -std=gnu99 -o "$usr/bin/cc" "$here/cc.c" "$here/libpick.c"
ln -s cc "$usr/bin/c99"
$cc -std=gnu99 -o "$usr/bin/strip" "$here/strip.c"
$cc -std=gnu99 -o "$usr/bin/ar" "$src/ar/ar.c"
(
	cd "$src/make"
	$cc -std=gnu99 -o "$usr/bin/make" check.c input.c macro.c main.c \
		make.c modtime.c rules.c target.c utils.c
)
# vlink doesn't need an index in a library
printf '#!/bin/sh\nexit 0\n' > "$usr/bin/ranlib"
chmod 755 "$usr/bin/ranlib"

# The commands that Makefiles and scripts use, which the root disk's BusyBox
# leaves out to stay small
echo "Building more of BusyBox..."
if [ ! -d "$out/busybox" ]; then
	git -c advice.detachedHead=false clone -q "$initrd/busybox" "$out/busybox"
fi
(
	cd "$out/busybox"
	make allnoconfig
	for o in STATIC LFS LONG_OPTS SH_IS_NONE BASH_IS_NONE \
		AWK FEATURE_AWK_LIBM FEATURE_AWK_GNU_EXTENSIONS BASENAME BC \
		COMM DIFF DIRNAME EXPR EXPR_MATH_SUPPORT_64 INSTALL \
		FEATURE_INSTALL_LONG_OPTIONS NOHUP OD PATCH STRINGS TAR \
		FEATURE_TAR_CREATE FEATURE_TAR_GNU_EXTENSIONS \
		FEATURE_TAR_LONG_OPTIONS FEATURE_TAR_AUTODETECT \
		FEATURE_SEAMLESS_GZ FEATURE_SEAMLESS_BZ2 FEATURE_SEAMLESS_XZ \
		TEE TSORT UNIQ XARGS FEATURE_XARGS_SUPPORT_REPL_STR; do
		sed -i "/^# CONFIG_$o is not set/d; /^CONFIG_$o=/d" .config
		echo "CONFIG_$o=y" >> .config
	done
	yes '' | make oldconfig
	make -j"$(nproc)" CC="$sysroot/bin/musl-gcc" CROSS_COMPILE=$x \
		EXTRA_CFLAGS=-m68030 busybox busybox.links
) > "$out/busybox.log" 2>&1 || { echo "Failed: see $out/busybox.log" >&2; exit 1; }
cp "$out/busybox/busybox" "$usr/bin/busybox-tools"
for l in $(sed 's,.*/,,' "$out/busybox/busybox.links"); do
	[ "$l" = sh ] || [ "$l" = diff ] || ln -s busybox-tools "$usr/bin/$l"
done
# This one can make archives too, so it takes the place of the root disk's
rm "$usr/bin/tar"
mkdir -p "$root/bin"
ln -s /usr/bin/busybox-tools "$root/bin/tar"

echo "Making the headers and libraries..."
cp -r "$sysroot/include" "$usr/include"
# Of the kernel's, only what programs are likely to use
rm -rf $(cd "$usr/include" && for d in cxl drm fwctl misc mtd rdma regulator \
	scsi sound video xen; do echo "$usr/include/$d"; done)
cp "$here"/include/*.h "$usr/include/"
(
	cd "$usr/include"
	sed -i 's/^typedef __builtin_va_list /typedef char */' bits/alltypes.h
	# (a keyword to vbcc)
	sed -i 's/\b__attr\b/__attr_/g' bits/alltypes.h
	sed -i 's/__builtin_offsetof(type, member)/((size_t)\&(((type *)0)->member))/' stddef.h
	# The library's time functions are renamed below instead
	sed -i 's/^#define __REDIR(x,y).*/#define __REDIR(x,y) struct __redir/' features.h
	# It ignores bit-fields without names, which these use to fill space
	sed -i -E '/^struct timespec/s/int :[^;]*;/int __pad;/; /^struct timespec/s/int :[^;]*;//' bits/alltypes.h
	sed -i 's|unsigned :8.*|unsigned __pad;|' sys/statvfs.h
	# It has no unions without names, so only the th_ names here
	sed -i '/^struct tcphdr/,/^};/s/^#ifdef _GNU_SOURCE/#if 0/' netinet/tcp.h
	# A bit-field takes up a whole one of its type, so these need a small one
	sed -i -E 's/^([[:space:]]+)unsigned int ([a-z_]+:4;)/\1unsigned char \2/' netinet/ip.h
	# vbcc works out 0/0 as 0, but this is right
	sed -i 's,(0.0f/0.0f),(1e5000f*0.0f),' math.h
	# vbcc's long double is a double
	sed -i 's/^#if !__mcffpu__/#if 0/' bits/float.h
	{
		echo
		echo "/* vbcc's long double is a double, so these are the same */"
		sed -nE 's/^(long double|int|long|long long)[[:space:]]+([a-z0-9]+)l\(.*long double.*/#define \2l \2/p' math.h
		echo "#define nexttoward nextafter"
	} > "$out/math.tail"
	sed -i "/^#ifdef __cplusplus\$/{N;N;/^#ifdef __cplusplus\n}/{
		r $out/math.tail
		N
		}}" math.h
)

cp "$sysroot"/lib/*.a "$sysroot"/lib/crt1.o "$sysroot"/lib/crti.o \
	"$sysroot"/lib/crtn.o "$here/lib/linux.ld" "$usr/lib/"
cp "$(${x}gcc -m68030 -print-libgcc-file-name)" "$usr/lib/"

mkdir -p "$out/lib"
rm -f "$out"/lib/*
(
	cd "$out/lib"
	# The functions that use 64-bit times have other names, which the
	# headers give to gcc. vbcc can't be told, so here they replace the
	# old ones.
	${x}ar t "$usr/lib/libc.a" | grep 32 | while read -r o; do
		[ -e "$initrd/musl/compat/time32/${o%.o}.c" ] && echo "$o"
	done | xargs ${x}ar d "$usr/lib/libc.a"
	grep -rhoE '__REDIR\(\w+, *\w+\)' "$sysroot/include" |
		sed -E 's/__REDIR\((\w+), *(\w+)\)/\2 \1/' | grep -v '^y x$' |
		sort -u > names
	${x}objcopy --redefine-syms=names "$usr/lib/libc.a"

	# printf() and scanf() take a long double's size from the compiler
	m=$initrd/musl
	for f in vfprintf vfwprintf; do
		sed 's/va_arg(\*ap, long double)/va_arg(*ap, double)/' "$m/src/stdio/$f.c" > $f.c
	done
	for f in vfscanf vfwscanf; do
		sed 's/\*(long double \*)dest = y/*(double *)dest = y/' "$m/src/stdio/$f.c" > $f.c
	done
	for f in vfprintf vfwprintf vfscanf vfwscanf; do
		if cmp -s $f.c "$m/src/stdio/$f.c"; then
			grep -q 'long double \*' $f.c && exit 1
		fi
		${x}gcc -std=c99 -nostdinc -ffreestanding -D_XOPEN_SOURCE=700 \
			-I"$m/arch/m68k" -I"$m/arch/generic" -I"$m/obj/src/internal" \
			-I"$m/src/include" -I"$m/src/internal" -I"$m/obj/include" \
			-I"$m/include" -I"$m/src/stdio" -m68030 -Os -w \
			-fno-asynchronous-unwind-tables -fno-stack-protector \
			-ffunction-sections -fdata-sections -c $f.c
	done
	${x}objcopy --redefine-syms=names vfprintf.o
	${x}ar r "$usr/lib/libc.a" vfprintf.o vfwprintf.o vfscanf.o vfwscanf.o

	# What vbcc's code calls
	${x}gcc -m68030 -Os -w -ffunction-sections -c "$rt/vbccrt.c"
	${x}gcc -m68030 -c "$here/lib/lldiv.S"
	${x}ar rcs "$usr/lib/libvbcc.a" vbccrt.o lldiv.o

	# See gccrt.c
	${x}readelf -rW "$usr/lib/libgcc.a" 2> /dev/null |
		sed -nE 's/^File: .*\((.*)\)$/\1/; /\.o$/h; /R_68K_(GOT|PLT)/{g;p}' |
		sort -u | xargs ${x}ar d "$usr/lib/libgcc.a"
	${x}gcc -m68030 -Os -ffunction-sections -c "$here/lib/gccrt.c"
	${x}ar r "$usr/lib/libgcc.a" gccrt.o
	for l in "$usr"/lib/*.a "$usr"/lib/*.o; do
		# (and without the sections that vlink has no use for)
		${x}strip --strip-unneeded -R .comment -R .note.GNU-stack "$l"
		case $l in *.a) ${x}ranlib "$l" ;; esac
	done
)

tar -C "$root" --owner=0 --group=0 --sort=name -czf "$image" bin usr
echo "Made $image ($(du -h "$image" | cut -f1), $(du -sh "$usr" | cut -f1) unpacked)"
