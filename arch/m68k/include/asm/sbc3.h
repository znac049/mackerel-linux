/* SPDX-License-Identifier: GPL-2.0 */
/*
 * The Mega-Micros SBC-3's hardware
 *
 * Physical addresses:
 *
 *	0x00000000	RAM bank 0 (2, 4 or 8 MB)
 *	0x00800000	I/O (below)
 *	0x00c00000	ROM (4 MB)
 *	0x10000000	RAM bank 1 (none, 2 or 8 MB)
 *
 * Some versions of the board's address decoding repeat the first 16 MB
 * elsewhere, but the kernel doesn't rely on it. head.S maps the I/O,
 * uncached, at SBC3_IO_VIRT, clear of RAM and of vmalloc's addresses.
 */
#ifndef _ASM_M68K_SBC3_H
#define _ASM_M68K_SBC3_H

#define SBC3_IO_PHYS		0x00800000
#define SBC3_IO_SIZE		0x00400000
#define SBC3_IO_VIRT		0xff800000

/* The kernel's address for a device, from its physical address */
#define SBC3_VIRT(phys)		((phys) - SBC3_IO_PHYS + SBC3_IO_VIRT)

#define SBC3_ROM_PHYS		0x00c00000

/* ACRTC-3 video card: its HD63484, and its RAMDAC. 16-bit accesses. */
#define SBC3_RAMDAC_VIRT	SBC3_VIRT(0x00a90000)
#define SBC3_ACRTC_VIRT		SBC3_VIRT(0x00aa0000)

/* XR68C681 DUART: 8-bit registers, on odd addresses. X1 is 7.3728 MHz. */
#define SBC3_DUART_PHYS		0x00ad0000
#define SBC3_DUART_VIRT		SBC3_VIRT(SBC3_DUART_PHYS)

/* CompactFlash: 16-bit, registers on even addresses */
#define SBC3_CF_VIRT		SBC3_VIRT(0x00ae0000)

/* 68230 PI/T: 8-bit registers, on odd addresses. CLK is 10 MHz. */
#define SBC3_PIT_VIRT		SBC3_VIRT(0x00af0000)
#define SBC3_PIT_CLOCK		10000000

/*
 * Interrupts. The board has no autovectors: each device supplies its own
 * vector. These are the ones NetBSD uses.
 */
#define SBC3_PIT_VECTOR		0x40	/* level 1 */
#define SBC3_DUART_VECTOR	0x50	/* level 2 */
#define SBC3_VECTOR_IRQ(vec)	((vec) - 0x40 + IRQ_USER)

#ifndef __ASSEMBLER__
#include <linux/types.h>

/* The console is the video card and the keyboard on SER2, not SER1 */
extern bool sbc3_screen_console;

bool acrtc3con_probe(void);
extern const struct consw acrtc3_con;
#endif

#endif /* _ASM_M68K_SBC3_H */
