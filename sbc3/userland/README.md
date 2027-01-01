# More programs for the SBC-3's root disk

`build.sh` makes `userland-sbc3.tar.gz`, to unpack over the root disk. These
programs aren't in the ramdisk, to keep that small.

    sbc3/initrd/build.sh            (first, for the C library)
    sbc3/userland/build.sh

To install it, as root on the board:

    gunzip -c userland-sbc3.tar.gz | tar x -C /
    sync

## SSH

`ssh`, `scp` and `sshd` are Dropbear, with the options described by `ssh -h`.
OpenSSH's `sftp-server` is there too, as recent versions of scp use it.

- From the board: `ssh bob@dilly`, `scp file bob@dilly:`. For logging in
  without a password, run `ssh-key` and add what it prints to
  `~/.ssh/authorized_keys` at the other end.
- To the board: run `sshd`, or add that line to `/etc/rc.local`. Nobody can
  log in with an empty password, so first either set one with `passwd`, or
  put your computer's public key in `/root/.ssh/authorized_keys` (readable
  only by root, in a directory that is too). `sshd -s` allows only keys.

Logging in takes about 5 seconds. `dropbear-m68k.diff` has the arithmetic for
that written for the 68030, which is ten times as fast as Dropbear's own.
Don't treat it as proof against someone timing the board closely: the CPU's
multiply takes longer for some numbers than others.
