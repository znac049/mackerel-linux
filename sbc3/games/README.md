# Games for the SBC-3's root disk

From Mega-DOS's repository, which isn't changed:

- `umoria`: the Dungeons of Moria, on any terminal of 80 by 24 or more
- `roids`: asteroids, on the ACRTC-3's screen with its keyboard

To build them, with both of the others built first:

    sbc3/initrd/build.sh
    sbc3/userland/build.sh
    sbc3/games/build.sh ~/mega-micros-sbc3

It needs `g++-m68k-linux-gnu`, for umoria. To install them, as root on the
board:

    gunzip -c games-sbc3.tar.gz | tar x -C /
    sync

`man roids` and `man umoria` have their keys. umoria's saved game and scores are
in `/usr/games/umoria`, and installing a new version leaves them alone.

## Drawing on the screen from Linux

`linux/` has what Mega-DOS's acrtc3 library and `keys.h` need in place of
Mega-DOS, so other programs written for those can be built in the same way as
`roids`. `linux/screen.c` says how it works. The kernel's part is in
`drivers/video/console/acrtc3con.c`: it stops drawing when a program puts the
console in graphics mode, and sets the card up again afterwards. So it needs a
kernel with that in it.
