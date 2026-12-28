/* SPDX-License-Identifier: GPL-2.0 */
#ifndef _SBC3_H
#define _SBC3_H

/* 68230 PI/T registers: 8 bits, on odd addresses */
#define SBC3_PIT_REG(n)	(*(volatile u8 *)(SBC3_PIT_VIRT + 1 + 2 * (n)))

void sbc3_rtc_init(void);

#endif /* _SBC3_H */
