#!/bin/bash
#
# Build more programs for the SBC-3's root disk, as an archive to unpack
# there. They're not in the ramdisk, to keep that small:
#
#	ssh, scp, sftp, sshd	Dropbear, and OpenSSH's sftp and sftp-server
#	less, nano		with ncurses, to drive the terminal
#	man, apropos		mandoc, and pages for what's on the disk
#	lua, luac		Lua, with linenoise to edit lines at its prompt
#	and the rest		a fuller BusyBox: see busybox-commands
#
# A second archive has the manual pages for the C library and system calls.
#
#	sbc3/userland/build.sh			(from anywhere)
#
# Run sbc3/initrd/build.sh first: this uses the C library it builds, and the
# sources of what's in the ramdisk. The first run fetches the other sources,
# into out/.
#
# Needs: gcc-m68k-linux-gnu gcc git make autoconf automake curl xz-utils
#	 ncurses-bin perl

set -e

DROPBEAR_REPO=https://github.com/mkj/dropbear
DROPBEAR_COMMIT=c83774d6d8271172def0d430af521b4605133e0d	# 2026.95
OPENSSH_REPO=https://github.com/openssh/openssh-portable
OPENSSH_COMMIT=5e40d7ea67ed844661e51539d169c20f6c8cfc07	# 10.7p2
LINENOISE_REPO=https://github.com/antirez/linenoise
LINENOISE_COMMIT=a473823d74b93eab2ba83480df16ed37617493f2

# Releases, from Ubuntu's archive: each with its SHA-256
UBUNTU=http://archive.ubuntu.com/ubuntu/pool
NCURSES=main/n/ncurses/ncurses_6.4+20240113.orig.tar.gz
NCURSES_SUM=37a12a0f8ae2605012c9a164dd286b0cfa02b51b5055836d09eb3d597fc351b1
LESS=main/l/less/less_590.orig.tar.gz
LESS_SUM=6aadf54be8bf57d0e2999a3c5d67b1de63808bb90deb8f77b028eafae3a08e10
NANO=main/n/nano/nano_7.2.orig.tar.xz
NANO_SUM=86f3442768bd2873cec693f83cdf80b4b444ad3cc14760b74361474fc87a4526
ZLIB=main/z/zlib/zlib_1.3.dfsg.orig.tar.xz
ZLIB_SUM=5eea0322c1c21c75cad3b607ac1c43ff5c71e014b8ac4a34300b5e2b80d02e70
MANDOC=universe/m/mdocml/mdocml_1.14.6.orig.tar.gz
MANDOC_SUM=8bf0d570f01e70a6e124884088870cbed7537f36328d512909eb10cd53179d9c
LUA=main/l/lua5.4/lua5.4_5.4.6.orig.tar.gz
LUA_SUM=7d5ea1b9cb6aa0b59ca3dde1c6adcb57ef83a1ba8e5432c0ecd06bf439b3ad88
MANPAGES=main/m/manpages/manpages_6.7.orig.tar.xz
MANPAGES_SUM=87cf827ad3e1c126867b737081466cc307f492a6a50b98edb1d39896a4021851

here=$(cd "$(dirname "$0")" && pwd)
sysroot=$here/../initrd/out/sysroot
out=$here/out
root=$out/root
devroot=$out/devroot
lib=$out/lib
initrd=$here/../initrd/out
image=$here/userland-sbc3.tar.gz
devimage=$here/manpages-sbc3.tar.gz
jobs=$(nproc)
host=m68k-linux-gnu
cc=$sysroot/bin/musl-gcc
small="-m68030 -Os -ffunction-sections -fdata-sections"

if [ ! -e "$sysroot/.done" ]; then
	echo "Run sbc3/initrd/build.sh first" >&2
	exit 1
fi
for tool in $host-gcc gcc git make autoreconf curl xz tic perl; do
	if ! command -v $tool > /dev/null; then
		echo "This needs $tool" >&2
		exit 1
	fi
done
unset ARCH CROSS_COMPILE KBUILD_OUTPUT O

# fetch <directory> <repository> <commit>
fetch() {
	if [ ! -e "$1/.fetched" ]; then
		echo "Fetching $2..."
		rm -rf "$1"
		git init -q "$1"
		git -C "$1" fetch -q --depth 1 "$2" "$3"
		git -C "$1" checkout -q FETCH_HEAD
		touch "$1/.fetched"
	fi
}

# release <directory> <file> <sha-256>: unpack a release
release() {
	if [ ! -e "$1/.fetched" ]; then
		echo "Fetching ${2##*/}..."
		rm -rf "$1"
		mkdir -p "$1"
		curl -sSfL -o "$1.tar" "$UBUNTU/$2"
		if ! echo "$3  $1.tar" | sha256sum -c --quiet; then
			echo "${2##*/} isn't the file it should be" >&2
			exit 1
		fi
		tar -C "$1" --strip-components=1 -xf "$1.tar"
		rm "$1.tar"
		touch "$1/.fetched"
	fi
}

# Run a command in a directory, keeping what it prints in <directory>.log
quietly() {
	dir=$1
	shift
	(cd "$dir" && "$@") >> "$dir.log" 2>&1 || {
		echo "Failed: see $dir.log" >&2
		exit 1
	}
}

man=$root/usr/share/man
rm -rf "$root" "$devroot"
mkdir -p "$out" "$lib" "$root/bin" "$root/usr/bin" "$root/usr/sbin" \
	"$root/usr/libexec" "$root/etc" "$man/man1" "$man/man5" "$man/man7" \
	"$man/man8"

fetch "$out/dropbear" $DROPBEAR_REPO $DROPBEAR_COMMIT
echo "Building dropbear..."
git -C "$out/dropbear" checkout -q src/curve25519.c src/cli-chansession.c
patch -s -d "$out/dropbear" -p1 < "$here/dropbear-m68k.diff"
# The terminal is shared with sftp or scp, which don't expect it non-blocking:
# sftp would take its first read for the end of its input, and quit
sed -i 's/^\tsetnonblocking(STDERR_FILENO);/\tif (!isatty(STDERR_FILENO))\n\t&/' \
	"$out/dropbear/src/cli-chansession.c"
cp "$here/dropbear-options.h" "$out/dropbear/localoptions.h"
: > "$out/dropbear.log"
if [ ! -e "$out/dropbear/Makefile" ]; then
	quietly "$out/dropbear" ./configure --host=$host CC="$cc" \
		CFLAGS="-m68030 -O2" --enable-static --disable-zlib \
		--disable-harden --disable-lastlog --disable-utmp \
		--disable-utmpx --disable-wtmp --disable-wtmpx \
		--disable-pututline --disable-pututxline
fi
quietly "$out/dropbear" make -j"$jobs" MULTI=1 \
	PROGRAMS="dropbear dbclient dropbearkey scp"
cp "$out/dropbear/dropbearmulti" "$root/usr/bin/"
ln -s dropbearmulti "$root/usr/bin/dbclient"
ln -s dropbearmulti "$root/usr/bin/ssh"
ln -s dropbearmulti "$root/usr/bin/scp"
ln -s dropbearmulti "$root/usr/bin/dropbearkey"
ln -s ../bin/dropbearmulti "$root/usr/sbin/dropbear"
cp "$here/files/sshd" "$root/usr/sbin/"
cp "$here/files/ssh-key" "$root/usr/bin/"

# scp from a recent OpenSSH needs sftp-server at the other end
fetch "$out/openssh" $OPENSSH_REPO $OPENSSH_COMMIT
echo "Building sftp..."
# Dropbear's ssh has no "--", nor these options (which are all off anyway)
git -C "$out/openssh" checkout -q sftp.c
sed -i -e '/"-o\(ForwardX11 no\|PermitLocalCommand no\|ClearAllForwardings yes\|ControlMaster no\)"/d' \
	-e "s/addargs(&args, \"--\");/if (*host == '-') fatal(\"Bad host name\");/" \
	"$out/openssh/sftp.c"
: > "$out/openssh.log"
if [ ! -e "$out/openssh/Makefile" ]; then
	quietly "$out/openssh" autoreconf
	quietly "$out/openssh" ./configure --host=$host --prefix=/usr CC="$cc" \
		CFLAGS="-m68030 -Os -ffunction-sections -fdata-sections" \
		LDFLAGS="-static -Wl,--gc-sections" --without-openssl \
		--without-zlib --without-zlib-version-check --without-pie \
		--without-hardening --without-stackprotect \
		--disable-security-key
fi
quietly "$out/openssh" make -j"$jobs" sftp sftp-server
cp "$out/openssh/sftp-server" "$root/usr/libexec/"
cp "$out/openssh/sftp" "$root/usr/bin/"

# softcc, for programs that do many sums in floating point (see softcc.in).
# softfp.c and arith.c are Mega-DOS's, from src/lib/softfp in its repository
# (with a quicker top_bit()). They give the right results, which not all of
# libgcc's do.
echo "Building softfloat..."
soft=$lib/soft
softcc=$soft/softcc
mkdir -p "$soft"
rm -f "$soft"/*
for f in softfp arith; do
	$cc -m68030 -O2 -msoft-float -ffunction-sections -DBAREMETAL -include stdint.h \
		-c -o "$soft/$f.o" "$here/softfloat/$f.c"
done
$cc -m68030 -c -o "$soft/maths.o" "$here/softfloat/maths.S"
$host-nm --defined-only "$soft/softfp.o" "$soft/arith.o" |
	sed -n 's/.* T \(.*\)/\1 __sf_\1/p' > "$soft/softfloat.syms"
$host-objcopy --redefine-syms="$soft/softfloat.syms" "$soft/softfp.o"
$host-objcopy --redefine-syms="$soft/softfloat.syms" "$soft/arith.o"
$host-nm --defined-only "$soft/maths.o" | sed -n 's/.* T __sf_\(.*\)/\1 __sf_\1/p' >> "$soft/softfloat.syms"
$host-ar rcs "$soft/softfloat.a" "$soft/softfp.o" "$soft/arith.o" "$soft/maths.o"
# The rest of the maths library, and of libgcc's
{
	(cd "$initrd/musl/src/math" && ls ./*.c) | sed -n 's,^\./\([a-z0-9]*\)\.c$,\1,p' |
		grep -vx '[il]*logbf*\|.*lrintf*\|.*lroundf*\|signgam'
	$host-nm --defined-only "$($host-gcc -print-libgcc-file-name)" 2> /dev/null |
		sed -n 's/.* T \(__.*\([sdx]f\|[sdx]c3\).*\)/\1/p'
} > "$soft/softfloat.bad"
sed "s,@CC@,$cc,; s,@LIB@,$soft," "$here/softfloat/softcc.in" > "$softcc"
chmod +x "$softcc"

# The terminals it knows are built in, so there are no files of them
release "$out/ncurses" $NCURSES $NCURSES_SUM
if [ ! -e "$lib/lib/libncurses.a" ]; then
	echo "Building ncurses..."
	: > "$out/ncurses.log"
	quietly "$out/ncurses" ./configure --host=$host --build="$(gcc -dumpmachine)" \
		CC="$cc" CFLAGS="$small" --prefix="$lib" --without-shared \
		--without-debug --without-ada --without-cxx \
		--without-cxx-binding --without-manpages --without-tests \
		--without-progs --disable-widec --disable-database \
		--disable-home-terminfo --disable-stripping \
		--with-fallbacks=linux,vt100,vt102,vt220,ansi,xterm,xterm-256color,screen,screen-256color,tmux-256color,dumb
	quietly "$out/ncurses" make -j"$jobs"
	quietly "$out/ncurses" make install
fi
curses="-I$lib/include -I$lib/include/ncurses"

release "$out/less" $LESS $LESS_SUM
echo "Building less..."
: > "$out/less.log"
if [ ! -e "$out/less/Makefile" ]; then
	quietly "$out/less" ./configure --host=$host CC="$cc" \
		CFLAGS="$small $curses" \
		LDFLAGS="-static -Wl,--gc-sections -L$lib/lib" \
		--with-regex=posix --prefix=/usr --sysconfdir=/etc
fi
quietly "$out/less" make -j"$jobs" less
cp "$out/less/less" "$root/usr/bin/"
cp "$out/less/less.nro" "$man/man1/less.1"

release "$out/nano" $NANO $NANO_SUM
echo "Building nano..."
: > "$out/nano.log"
if [ ! -e "$out/nano/Makefile" ]; then
	quietly "$out/nano" ./configure --host=$host CC="$cc" \
		CFLAGS="$small" \
		LDFLAGS="-static -Wl,--gc-sections -L$lib/lib" \
		NCURSES_CFLAGS="$curses" NCURSES_LIBS=-lncurses \
		--disable-nls --disable-libmagic --disable-utf8 \
		--disable-speller --enable-color --prefix=/usr \
		--sysconfdir=/etc
fi
quietly "$out/nano" make -j"$jobs"
cp "$out/nano/src/nano" "$root/usr/bin/"
cp "$out/nano/doc/nano.1" "$man/man1/"
cp "$out/nano/doc/nanorc.5" "$man/man5/"
mkdir -p "$root/usr/share/nano"
for f in c asm makefile sh man patch awk; do
	cp "$out/nano/syntax/$f.nanorc" "$root/usr/share/nano/"
done
cp "$here/files/nanorc" "$root/etc/"

# mandoc is built for this computer too, for makewhatis, and both need zlib
release "$out/zlib" $ZLIB $ZLIB_SUM
if [ ! -e "$lib/lib/libz.a" ] || [ ! -e "$lib/host/libz.a" ]; then
	echo "Building zlib..."
	: > "$out/zlib.log"
	mkdir -p "$lib/host"
	quietly "$out/zlib" ./configure --static
	quietly "$out/zlib" make -j"$jobs" libz.a
	cp "$out/zlib/libz.a" "$lib/host/"
	quietly "$out/zlib" make clean
	quietly "$out/zlib" env CHOST=$host CC="$cc" CFLAGS="$small" ./configure --static
	quietly "$out/zlib" make -j"$jobs" libz.a
	mkdir -p "$lib/lib" "$lib/include"
	cp "$out/zlib/libz.a" "$lib/lib/"
	cp "$out/zlib/zlib.h" "$out/zlib/zconf.h" "$lib/include/"
fi

release "$out/mandoc" $MANDOC $MANDOC_SUM
echo "Building man..."
: > "$out/mandoc.log"
if [ ! -x "$out/mandoc-host/mandoc" ]; then
	: > "$out/mandoc-host.log"
	rm -rf "$out/mandoc-host"
	cp -r "$out/mandoc" "$out/mandoc-host"
	cat > "$out/mandoc-host/configure.local" <<-END
		CC=gcc
		CFLAGS="-O1 -w -I$lib/include"
		LDFLAGS="-L$lib/host"
	END
	quietly "$out/mandoc-host" ./configure
	quietly "$out/mandoc-host" make -j"$jobs" mandoc
fi
if [ ! -e "$out/mandoc/Makefile.local" ]; then
	# What its configure would find, as it can't run the board's programs
	{
		echo "CC=\"$softcc\""
		echo "CFLAGS=\"$small -w -D_GNU_SOURCE -I$lib/include\""
		echo "LDFLAGS=\"-static -Wl,--gc-sections -L$lib/lib\""
		echo "LDADD=\"-lz\""
		echo "MANPATH_DEFAULT=\"/usr/share/man:/usr/share/man-c:/usr/share/man-games\""
		echo "MANPATH_BASE=\"/usr/share/man\""
		echo "OSNAME=\"SBC-3 Linux\""
		echo "BINM_PAGER=less"
		for have in ATTRIBUTE CMSG DIRENT_NAMLEN:0 EFTYPE:0 ENDIAN ERR \
			FTS:0 FTS_COMPARE_CONST:0 GETLINE GETSUBOPT ISBLANK \
			LESS_T MKDTEMP MKSTEMPS NANOSLEEP NTOHL O_DIRECTORY \
			OHASH:0 PATH_MAX PLEDGE:0 PROGNAME:0 REALLOCARRAY \
			RECALLOCARRAY:0 RECVMSG REWB_BSD:0 REWB_SYSV \
			SANDBOX_INIT:0 STRCASESTR STRINGLIST:0 STRLCAT \
			STRLCPY STRNDUP STRPTIME STRSEP STRTONUM:0 \
			SYS_ENDIAN:0 VASPRINTF WCHAR:0; do
			case $have in
			*:0)	echo "HAVE_${have%:0}=0" ;;
			*)	echo "HAVE_$have=1" ;;
			esac
		done
	} > "$out/mandoc/configure.local"
	quietly "$out/mandoc" ./configure
fi
quietly "$out/mandoc" make -j"$jobs" mandoc
cp "$out/mandoc/mandoc" "$root/usr/bin/"
for l in man apropos whatis; do
	ln -s mandoc "$root/usr/bin/$l"
done
ln -s ../bin/mandoc "$root/usr/sbin/makewhatis"
cp "$out/mandoc/mandoc.1" "$out/mandoc/man.1" "$out/mandoc/apropos.1" "$man/man1/"
cp "$out/mandoc/makewhatis.8" "$man/man8/"
echo '.so man1/apropos.1' > "$man/man1/whatis.1"

fetch "$out/linenoise" $LINENOISE_REPO $LINENOISE_COMMIT
release "$out/lua" $LUA $LUA_SUM
echo "Building lua..."
: > "$out/lua.log"
sed -i 's,^\(#define LUA_ROOT\t\).*,\1"/usr/",' "$out/lua/src/luaconf.h"
# lua.c alone uses the line editor
quietly "$out/lua/src" "$softcc" $small -DLUA_USE_POSIX -DLUA_COMPAT_5_3 \
	-I"$out/linenoise" -include "$here/files/lua-edit.h" -c lua.c
quietly "$out/lua/src" $cc $small -c "$out/linenoise/linenoise.c"
quietly "$out/lua/src" make CC="$softcc" AR="$host-ar rcu" RANLIB=$host-ranlib \
	CFLAGS="-m68030 -O2 -ffunction-sections -fdata-sections -DLUA_USE_POSIX -DLUA_COMPAT_5_3" \
	LDFLAGS="-static -Wl,--gc-sections" LIBS="linenoise.o -lm" lua luac
cp "$out/lua/src/lua" "$out/lua/src/luac" "$root/usr/bin/"
cp "$out/lua/doc/lua.1" "$out/lua/doc/luac.1" "$man/man1/"

echo "Building more of BusyBox..."
if [ ! -d "$out/busybox" ]; then
	git -c advice.detachedHead=false clone -q "$initrd/busybox" "$out/busybox"
fi
(
	cd "$out/busybox"
	make defconfig
	make -s doc		# (for the pages: this describes them all)
	cp docs/busybox.pod ../busybox.pod
	cp .config ../busybox.defaults
	make allnoconfig
	wanted="STATIC LFS DESKTOP LONG_OPTS SH_IS_NONE BASH_IS_NONE SHOW_USAGE
		FEATURE_VERBOSE_USAGE FEATURE_EDITING FEATURE_TAB_COMPLETION
		FEATURE_HUMAN_READABLE FEATURE_FANCY_SLEEP EXPR_MATH_SUPPORT_64
		UNICODE_SUPPORT:n FEATURE_SEAMLESS_GZ FEATURE_SEAMLESS_BZ2
		FEATURE_SEAMLESS_XZ FEATURE_SHOW_THREADS FEATURE_PREFER_IPV4_ADDRESS"
	for c in $(sed -n 's/^\(REPLACE\|ADD\) //p' "$here/busybox-commands"); do
		c=$(echo "$c" | tr 'a-z-' 'A-Z_')
		case $c in
		"[")	c=TEST1 ;;
		SYSCTL)	c=BB_SYSCTL ;;
		esac
		# With all its usual options. The names of some are shortened.
		wanted="$wanted $c $(sed -n "s/^CONFIG_\(FEATURE_\(FANCY_\|SEAMLESS_\)\{0,1\}${c}_*[A-Z0-9_]*\)=y/\1/p" ../busybox.defaults)"
	done
	for o in $wanted FEATURE_LESS_FLAGS:n FEATURE_WGET_HTTPS:n TLS:n \
		FEATURE_MTAB_SUPPORT:n FEATURE_UTMP:n FEATURE_TAR_SELINUX:n \
		FEATURE_FIND_CONTEXT:n FEATURE_TOP_SMP_CPU:n; do
		sed -i "/^# CONFIG_${o%:n} is not set/d; /^CONFIG_${o%:n}=/d" .config
		case $o in
		*:n)	echo "# CONFIG_${o%:n} is not set" >> .config ;;
		*)	echo "CONFIG_$o=y" >> .config ;;
		esac
	done
	# These are numbers, which were 0
	for o in EDITING_HISTORY=50 EDITING_MAX_LEN=1024 VI_MAX_LEN=4096 \
		LESS_MAXLINES=9999999 KILL_DELAY=0 VI_UNDO_QUEUE_MAX=256 \
		COPYBUF_KB=4; do
		sed -i "/^CONFIG_FEATURE_${o%=*}=/d" .config
		echo "CONFIG_FEATURE_$o" >> .config
	done
	yes '' | make oldconfig
	make -j"$jobs" CC="$softcc" CROSS_COMPILE=$host- EXTRA_CFLAGS=-m68030 \
		busybox busybox.links
) > "$out/busybox.log" 2>&1 || { echo "Failed: see $out/busybox.log" >&2; exit 1; }
cp "$out/busybox/busybox" "$root/usr/bin/busybox-more"
for c in $(sed -n 's/^ADD //p' "$here/busybox-commands"); do
	grep -q "/$(echo "$c" | sed 's/\[/\\[/')\$" "$out/busybox/busybox.links" ||
		{ echo "BusyBox didn't make $c" >&2; exit 1; }
	ln -s busybox-more "$root/usr/bin/$c"
done
# These go where the ramdisk's are
for c in $(sed -n 's/^REPLACE //p' "$here/busybox-commands"); do
	l=$(grep "/$c\$" "$initrd/busybox/busybox.links") && grep -q "/$c\$" "$out/busybox/busybox.links" ||
		{ echo "BusyBox didn't make $c" >&2; exit 1; }
	mkdir -p "$root${l%/*}"
	ln -s /usr/bin/busybox-more "$root$l"
done

echo "Making the manual pages..."
mkdir -p "$out/pages"
rm -f "$out/pages"/*
"$here/busybox-pages" -v dir="$out/pages" \
	-v note="This is BusyBox's version, with fewer options than some." "$out/busybox.pod"
# For the commands that are here, or in the ramdisk, and haven't a better one
{
	sed 's,.*/,,' "$initrd/busybox/busybox.links"
	sed -n 's/^\(REPLACE\|ADD\) //p' "$here/busybox-commands" | tr ' ' '\n'
} | sort -u | while read -r c; do
	if [ -e "$out/pages/$c.1" ] && [ ! -e "$here/man/$c.1" ] && [ ! -e "$man/man1/$c.1" ]; then
		cp "$out/pages/$c.1" "$man/man1/"
	fi
done
for f in "$here"/man/*.[1-8]; do
	cp "$f" "$man/man${f##*.}/"
done
cp "$out/dropbear/manpages/dropbear.8" "$man/man8/"
cp "$out/dropbear/manpages/dropbearkey.1" "$man/man1/"
cp "$out/dropbear/manpages/dbclient.1" "$man/man1/"
echo '.so man1/dbclient.1' > "$man/man1/ssh.1"
cp "$out/openssh/sftp.1" "$man/man1/"
cp "$initrd/ppp/pppd/pppd.8" "$man/man8/"
sed '/@JDEV@/d; s/@E2FSPROGS_[A-Z]*@//g; s/@[A-Z]*_MAN@//g' "$initrd/e2fsprogs/e2fsck/e2fsck.8.in" > "$man/man8/e2fsck.8"

# The C library's and system calls', and what goes with them
release "$out/manpages" $MANPAGES $MANPAGES_SUM
mkdir -p "$devroot/usr/share/man-c"
for d in man2 man2type man3 man3const man3head man3type man4 man5 man7; do
	to=$devroot/usr/share/man-c/$(echo $d | cut -c1-4)
	mkdir -p "$to"
	cp "$out/manpages/$d"/*.[2-7]* "$to/"
done

# Compress the pages, and make the indexes for apropos
for d in "$man" "$devroot/usr/share/man-c"; do
	find "$d" -name '*.[1-8]*' -type f -size +3 | xargs gzip -9 -n
	"$out/mandoc-host/mandoc" -v > /dev/null 2>&1 || true
	(cd "$d" && exec -a makewhatis "$out/mandoc-host/mandoc" .) > "$out/makewhatis.log" 2>&1 || true
	[ -s "$d/mandoc.db" ] || { echo "No index: see $out/makewhatis.log" >&2; exit 1; }
done

${host}-strip "$root/usr/bin/dropbearmulti" "$root/usr/libexec/sftp-server" \
	"$root/usr/bin/sftp" "$root/usr/bin/less" "$root/usr/bin/nano" \
	"$root/usr/bin/mandoc" "$root/usr/bin/lua" "$root/usr/bin/luac"
chmod 755 "$root/usr/sbin/sshd" "$root/usr/bin/ssh-key"
tar -C "$root" --owner=0 --group=0 --sort=name -czf "$image" bin etc usr
tar -C "$devroot" --owner=0 --group=0 --sort=name -czf "$devimage" usr
echo "Made $image ($(du -h "$image" | cut -f1), $(du -sh "$root" | cut -f1) unpacked)"
echo "and $devimage ($(du -h "$devimage" | cut -f1), $(du -sh "$devroot" | cut -f1) unpacked)"
