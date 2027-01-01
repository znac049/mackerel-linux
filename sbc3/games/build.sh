#!/bin/bash
#
# Build the games for the SBC-3's root disk, from Mega-DOS's repository, as an
# archive to unpack there:
#
#	umoria	the dungeon game, for any terminal
#	roids	asteroids, for the ACRTC-3's screen and its keyboard
#
#	sbc3/games/build.sh ~/mega-micros-sbc3		(from anywhere)
#
# Nothing in that repository is changed. roids is drawn by Mega-DOS's own
# acrtc3 library: linux/ has what that and the game need in place of Mega-DOS.
#
# Run sbc3/initrd/build.sh and sbc3/userland/build.sh first, for the C library,
# ncurses and makewhatis.
#
# Needs: gcc-m68k-linux-gnu g++-m68k-linux-gnu

set -e

if [ $# -ne 1 ] || [ ! -e "$1/src/diskimages/src/roids/roids.c" ]; then
	echo "usage: $0 <the mega-micros-sbc3 repository>" >&2
	exit 1
fi

here=$(cd "$(dirname "$0")" && pwd)
mega=$(cd "$1" && pwd)/src
sysroot=$here/../initrd/out/sysroot
curses=$here/../userland/out/lib
mandoc=$here/../userland/out/mandoc-host/mandoc
out=$here/out
root=$out/root
image=$here/games-sbc3.tar.gz
host=m68k-linux-gnu
cc="$sysroot/bin/musl-gcc -static -m68030 -O2 -ffunction-sections -fdata-sections"

if [ ! -e "$sysroot/.done" ] || [ ! -e "$curses/lib/libncurses.a" ] || [ ! -e "$mandoc" ]; then
	echo "Run sbc3/initrd/build.sh and sbc3/userland/build.sh first" >&2
	exit 1
fi
for tool in $host-gcc $host-g++; do
	if ! command -v $tool > /dev/null; then
		echo "This needs $tool" >&2
		exit 1
	fi
done

rm -rf "$out"
mkdir -p "$out/include" "$out/c++" "$out/obj" "$root/usr/bin" "$root/usr/libexec" \
	"$root/usr/games/umoria/data" "$root/usr/share/man-games/man6"

echo "Building roids..."
cp "$mega/lib/include/keys.h" "$mega/lib/include/acrtc3.h" "$here/linux/extras.h" \
	"$here/linux/hw.h" "$out/include/"
screen="-Dopen=screen_open -Dwrite=screen_write -Dclose=screen_close"
for f in "$mega"/lib/acrtc3/*.c; do
	# shellcheck disable=SC2086
	$cc -I"$out/include" -include hw.h $screen -c -o "$out/obj/$(basename "$f" .c).o" "$f"
done
$cc -I"$out/include" -Wl,--gc-sections -s -o "$root/usr/bin/roids" \
	"$mega/diskimages/src/roids/roids.c" "$here/linux/screen.c" "$out"/obj/*.o
$cc -Wl,--gc-sections -s -o "$root/usr/libexec/screen-back" "$here/linux/screen-back.c"

# In C++, but without the C++ library, which there isn't one of for this C
# library: Mega-DOS's has all it needs
echo "Building umoria..."
umoria=$mega/diskimages/src/umoria
for h in "$mega"/lib/include/c[a-z]* limits new string; do
	case $h in
	*.h)	;;
	*)	cp "$mega/lib/include/${h##*/}" "$out/c++/" ;;
	esac
done
echo '#include <ncurses.h>' > "$out/c++/curses.h"
mkdir "$out/umoria"
for f in "$umoria"/src/*.cpp; do
	echo "$f"
done | xargs -P "$(nproc)" -I{} sh -c '
	f={}
	exec "$@" -c -o "$0/$(basename "$f" .cpp).o" "$f"' "$out/umoria" \
	$host-g++ -m68030 -Os -std=c++14 -w -ffunction-sections -fdata-sections \
	-fno-exceptions -fno-rtti -fno-pie -fno-stack-protector -U_FORTIFY_SOURCE \
	-D__MEGA_DOS__ -nostdinc -isystem "$out/c++" -isystem "$curses/include" \
	-isystem "$curses/include/ncurses" -isystem "$sysroot/include" \
	-isystem "$($host-gcc -print-file-name=include)"
$cc -Wl,--gc-sections -s -o "$root/usr/games/umoria/umoria" "$out"/umoria/*.o \
	"$mega/lib/cxx/cxxrt.c" -L"$curses/lib" -lncurses

part() {
	sed -n "s/.*CURRENT_VERSION_$1 = \([0-9]*\);.*/\1/p" "$umoria/src/version.h"
}
version=$(part MAJOR).$(part MINOR).$(part PATCH)
date=$(sed -n "s/^## $version (\([0-9-]*\)).*/\1/p" "$umoria/CHANGELOG.md")
data=$root/usr/games/umoria/data
for f in "$umoria"/data/*; do
	case $f in
	*.in)	sed -e "s/\${umoria_version}/$version/g" -e "s/\${current_date}/$date/g" \
			"$f" > "$data/$(basename "$f" .in)" ;;
	*)	cp "$f" "$data/" ;;
	esac
done
cp "$umoria/LICENSE" "$umoria/AUTHORS" "$root/usr/games/umoria/"
cp "$here/files/umoria" "$root/usr/bin/"
chmod 755 "$root/usr/bin/umoria"

# These pages have a directory of their own, as each has one index
cp "$here"/man/*.6 "$root/usr/share/man-games/man6/"
(cd "$root/usr/share/man-games" && exec -a makewhatis "$mandoc" .)
tar -C "$root" --owner=0 --group=0 --sort=name -czf "$image" usr
echo "Made $image ($(du -h "$image" | cut -f1), $(du -sh "$root" | cut -f1) unpacked)"
