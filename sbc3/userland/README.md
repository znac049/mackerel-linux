# More programs for the SBC-3's root disk

`build.sh` makes two archives to unpack over the root disk. These programs
aren't in the ramdisk, to keep that small.

- `userland-sbc3.tar.gz` (1.5 MB, 3.5 MB unpacked): the programs, and the
  manual pages for them and for the board
- `manpages-sbc3.tar.gz` (2.8 MB, 12 MB unpacked, optional): the Linux pages
  for C programmers, so that `man 3 printf` works

To build them (it needs autoconf, and fetches the sources):

    sbc3/initrd/build.sh            (first, for the C library)
    sbc3/userland/build.sh

To install them, as root on the board:

    gunzip -c userland-sbc3.tar.gz | tar x -C /
    gunzip -c manpages-sbc3.tar.gz | tar x -C /
    sync

## What there is

| Program | From |
| --- | --- |
| `ssh`, `scp`, `sshd`, `ssh-key` | Dropbear |
| `sftp`, `sftp-server` | OpenSSH |
| `less` | less |
| `nano` | nano, with ncurses |
| `man`, `apropos`, `whatis` | mandoc |
| `lua`, `luac` | Lua 5.4, with linenoise to edit lines at its prompt |
| `awk`, `bc`, `diff`, `tree`, `top`, full versions of `find`, `ps`, `sort`... | a second BusyBox, `busybox-more` |

`man sbc3` says what is particular to the board. `busybox-commands` lists
what the second BusyBox adds, and which of the ramdisk's commands it replaces
(`update-root` leaves those alone). `busybox-pages` makes the pages for
BusyBox's commands from its own help, and `man/` has the ones written here.

`man` needs a kernel with the floating-point fixes in `arch/m68k/math-emu`.
Without them it can use up all the memory.

## SSH

`ssh`, `scp` and `sshd` are Dropbear, with the options described by `ssh -h`.
`sftp` and `sftp-server` are OpenSSH's; recent versions of scp need the
second one at the other end.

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

## Floating point

The board has no FPU. FPU instructions work, as the kernel does what they
would, but each takes it about 150 us. Lua, `awk` and `man` are built with
`softcc` (see `softfloat/softcc.in`), to do their sums in software instead. In
Lua, an addition or a multiplication takes about 40 us that way, and a division
90. Their results are the correctly rounded ones.
