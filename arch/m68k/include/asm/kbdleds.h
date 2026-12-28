/* SPDX-License-Identifier: GPL-2.0 */
#ifndef _ASM_M68K_KBDLEDS_H
#define _ASM_M68K_KBDLEDS_H

/*
 * The SBC-3's keyboard looks like an Atari ST's, which has no Num Lock: the
 * keypad is always numbers. So start with it on.
 */
static inline int kbd_defleds(void)
{
	return MACH_IS_SBC3 ? BIT(VC_NUMLOCK) : 0;
}

#endif /* _ASM_M68K_KBDLEDS_H */
