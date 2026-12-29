#!/bin/sh
#
# Build a small ramdisk for the SBC-3: a static BusyBox and pppd, and
# the files in overlay/. Nothing here needs root.
#
#	sbc3/initrd/build.sh			(from anywhere)
#
# Build the kernel first: this uses its tools and headers. If it was built
# with O=<dir>, set KBUILD_OUTPUT=<dir> here too.
#
# The first run fetches and builds musl (the C library), BusyBox and pppd, in
# out/. Later runs only rebuild what's changed. Delete out/ to start again.
#
# Needs: gcc-m68k-linux-gnu git make gcc rsync gzip
#	 autoconf automake libtool pkg-config (for pppd)

set -e

MUSL_REPO=https://github.com/kraj/musl
MUSL_COMMIT=77eea77896d23fe8fb8455c5057d349267974a4f
BUSYBOX_REPO=https://github.com/mirror/busybox
BUSYBOX_COMMIT=371fe9f71d445d18be28c82a2a6d82115c8af19d
PPP_REPO=https://github.com/ppp-project/ppp
PPP_COMMIT=9f612dc02c34509f062ed63b60bcc7e937e25178	# 2.5.2

here=$(cd "$(dirname "$0")" && pwd)
linux=$(cd "$here/../.." && pwd)
objs=$(cd "${KBUILD_OUTPUT:-$linux}" && pwd)
out=$here/out
sysroot=$out/sysroot
root=$out/root
image=$here/initrd-sbc3.gz
jobs=$(nproc)

# The kernel's build uses these, and would confuse the others'
unset ARCH CROSS_COMPILE KBUILD_OUTPUT O

for tool in m68k-linux-gnu-gcc git make gcc rsync gzip \
	    autoreconf automake libtoolize pkg-config; do
	if ! command -v $tool > /dev/null; then
		echo "This needs $tool" >&2
		exit 1
	fi
done
if [ ! -x "$objs/scripts/gen_init_cpio" ]; then
	echo "Build the kernel first (there's no $objs/scripts/gen_init_cpio)" >&2
	exit 1
fi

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

mkdir -p "$out"

if [ ! -e "$sysroot/.done" ]; then
	fetch "$out/musl" $MUSL_REPO $MUSL_COMMIT
	echo "Building musl..."
	(
		cd "$out/musl"
		CC=m68k-linux-gnu-gcc CFLAGS=-m68030 CROSS_COMPILE=m68k-linux-gnu- \
			./configure --target=m68k-linux-musl --prefix="$sysroot" \
			--syslibdir="$sysroot/lib" --disable-shared --enable-optimize=size
		make -j"$jobs"
		make install
		cd "$linux"
		make ARCH=m68k O="$objs" headers_install INSTALL_HDR_PATH="$sysroot"
	) > "$out/musl.log" 2>&1 || { echo "Failed: see $out/musl.log" >&2; exit 1; }
	touch "$sysroot/.done"
fi

fetch "$out/busybox" $BUSYBOX_REPO $BUSYBOX_COMMIT
# "build.sh menuconfig" chooses BusyBox's commands
if [ "$1" = menuconfig ]; then
	cp "$here/busybox-config" "$out/busybox/.config"
	make -C "$out/busybox" menuconfig
	cp "$out/busybox/.config" "$here/busybox-config"
fi
if ! cmp -s "$here/busybox-config" "$out/busybox/.config.from"; then
	cp "$here/busybox-config" "$out/busybox/.config"
	yes '' | make -C "$out/busybox" oldconfig > "$out/busybox.log" 2>&1
	cp "$here/busybox-config" "$out/busybox/.config.from"
fi
echo "Building BusyBox..."
make -C "$out/busybox" -j"$jobs" CC="$sysroot/bin/musl-gcc" CROSS_COMPILE=m68k-linux-gnu- \
	EXTRA_CFLAGS=-m68030 busybox busybox.links \
	>> "$out/busybox.log" 2>&1 || { echo "Failed: see $out/busybox.log" >&2; exit 1; }

if [ ! -x "$out/pppd" ]; then
	fetch "$out/ppp" $PPP_REPO $PPP_COMMIT
	echo "Building pppd..."
	(
		cd "$out/ppp"
		autoreconf -fi
		./configure --host=m68k-linux-gnu CC="$sysroot/bin/musl-gcc" \
			CFLAGS="-m68030 -Os -ffunction-sections -fdata-sections" \
			LDFLAGS="-static -Wl,--gc-sections" \
			--prefix=/usr --sysconfdir=/etc \
			--with-runtime-dir=/var/run --with-logfile-dir=/tmp \
			--disable-plugins --disable-ipv6cp --disable-eaptls --disable-peap \
			--disable-microsoft-extensions --without-openssl --without-srp \
			--without-atm --without-pam --without-pcap
		make -C pppd -j"$jobs"
		m68k-linux-gnu-strip -o "$out/pppd" pppd/pppd
	) > "$out/ppp.log" 2>&1 || { echo "Failed: see $out/ppp.log" >&2; exit 1; }
fi

echo "Making the ramdisk..."
rm -rf "$root"
for dir in bin sbin usr/bin usr/sbin dev proc sys tmp etc mnt root; do
	mkdir -p "$root/$dir"
done
cp "$out/busybox/busybox" "$root/bin/"
cp "$out/pppd" "$root/usr/sbin/"
while read -r link; do
	[ "$link" = /bin/busybox ] || ln -sf /bin/busybox "$root$link"
done < "$out/busybox/busybox.links"
ln -s /sbin/init "$root/init"
cp -R "$here/overlay/." "$root/"

# Everything belongs to root, and /dev/console has to be there from the start
# (init's log goes to tty5 when the console is the screen)
echo "nod /dev/console 0600 0 0 c 5 1" > "$out/devices"
echo "nod /dev/tty5 0600 0 0 c 4 5" >> "$out/devices"
(
	cd "$objs"
	"$linux/scripts/gen_initramfs.sh" -o "$out/initrd.cpio" -u "$(id -u)" -g "$(id -g)" \
		"$root" "$out/devices"
)
gzip -9 -n < "$out/initrd.cpio" > "$image"

echo "$image: $(wc -c < "$image") bytes ($(wc -c < "$out/initrd.cpio") unpacked)"
