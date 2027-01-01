#!/bin/sh
#
# Build more programs for the SBC-3's root disk, as an archive to unpack
# there. They're not in the ramdisk, to keep that small. So far:
#
#	ssh, scp, sshd		Dropbear, and OpenSSH's sftp-server
#
#	sbc3/userland/build.sh			(from anywhere)
#
# Run sbc3/initrd/build.sh first: this uses the C library it builds. The first
# run fetches the sources, into out/.
#
# Needs: gcc-m68k-linux-gnu git make autoconf automake

set -e

DROPBEAR_REPO=https://github.com/mkj/dropbear
DROPBEAR_COMMIT=c83774d6d8271172def0d430af521b4605133e0d	# 2026.95
OPENSSH_REPO=https://github.com/openssh/openssh-portable
OPENSSH_COMMIT=5e40d7ea67ed844661e51539d169c20f6c8cfc07	# 10.7p2

here=$(cd "$(dirname "$0")" && pwd)
sysroot=$here/../initrd/out/sysroot
out=$here/out
root=$out/root
image=$here/userland-sbc3.tar.gz
jobs=$(nproc)
host=m68k-linux-gnu
cc=$sysroot/bin/musl-gcc

if [ ! -e "$sysroot/.done" ]; then
	echo "Run sbc3/initrd/build.sh first" >&2
	exit 1
fi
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

# Run a command in a directory, keeping what it prints in <directory>.log
quietly() {
	dir=$1
	shift
	(cd "$dir" && "$@") >> "$dir.log" 2>&1 || {
		echo "Failed: see $dir.log" >&2
		exit 1
	}
}

rm -rf "$root"
mkdir -p "$root/usr/bin" "$root/usr/sbin" "$root/usr/libexec"

fetch "$out/dropbear" $DROPBEAR_REPO $DROPBEAR_COMMIT
echo "Building dropbear..."
git -C "$out/dropbear" checkout -q src/curve25519.c
patch -s -d "$out/dropbear" -p1 < "$here/dropbear-m68k.diff"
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

# scp from a recent OpenSSH needs this at the other end
fetch "$out/openssh" $OPENSSH_REPO $OPENSSH_COMMIT
echo "Building sftp-server..."
: > "$out/openssh.log"
if [ ! -e "$out/openssh/Makefile" ]; then
	quietly "$out/openssh" autoreconf
	quietly "$out/openssh" ./configure --host=$host CC="$cc" \
		CFLAGS="-m68030 -Os -ffunction-sections -fdata-sections" \
		LDFLAGS="-static -Wl,--gc-sections" --without-openssl \
		--without-zlib --without-zlib-version-check --without-pie \
		--without-hardening --without-stackprotect \
		--disable-security-key
fi
quietly "$out/openssh" make -j"$jobs" sftp-server
cp "$out/openssh/sftp-server" "$root/usr/libexec/"

${host}-strip "$root/usr/bin/dropbearmulti" "$root/usr/libexec/sftp-server"
chmod 755 "$root/usr/sbin/sshd" "$root/usr/bin/ssh-key"
tar -C "$root" --owner=0 --group=0 --sort=name -czf "$image" usr
echo "Made $image ($(du -h "$image" | cut -f1), $(du -sh "$root" | cut -f1) unpacked)"
