/*
 * For Mega-DOS's acrtc3 library, in place of the card's addresses: where
 * they're mapped in a Linux program, by screen.c.
 */
#ifndef HW_H
#define HW_H

#include <stdint.h>

extern volatile uint16_t *screen_acrtc, *screen_ramdac;

#define HW_SR()		(screen_acrtc[0])
#define HW_AR(r)	(screen_acrtc[0] = (r))
#define HW_DR(w)	(screen_acrtc[1] = (w))
#define HW_DAC(r, v)	(screen_ramdac[r] = (v))

#endif
