/*
 * What Mega-DOS's games need from it, on Linux: the ACRTC-3's screen, to draw
 * on with Mega-DOS's acrtc3 library, and the presses and releases of keys.
 *
 * They're had from a virtual console of their own, so that nothing else uses
 * the screen or keyboard until the program ends. The kernel stops drawing on
 * a console in graphics mode, and puts the card right and draws the screen
 * again when it's back in text mode (see drivers/video/console/acrtc3con.c).
 * The card itself is used directly, through /dev/mem, so this is for root.
 *
 * Mega-DOS has the card's screen as a file, //con. build.sh has the library
 * use the screen_ functions here for that, in place of open() and so on.
 */

#include <errno.h>
#include <fcntl.h>
#include <signal.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <termios.h>
#include <time.h>
#include <unistd.h>
#include <sys/ioctl.h>
#include <sys/mman.h>
#include <linux/kd.h>
#include <linux/vt.h>

#include <extras.h>
#include <keys.h>
#include "hw.h"

#define ACRTC_PHYS	0x00aa0000
#define RAMDAC_PHYS	0x00a90000
#define PAGE		4096

#define SCREEN_BACK	"/usr/libexec/screen-back"

volatile uint16_t *screen_acrtc, *screen_ramdac;

static int vt = -1;			/* our console, if we have one */
static int vt_num, old_vt, users;
static int helper = -1;			/* a pipe to screen-back */
static int old_keys;
static struct termios old_term;

static uint8_t held[KEY_LIMIT / 8];

uint32_t ticks(void)
{
	struct timespec t;

	clock_gettime(CLOCK_MONOTONIC, &t);
	return (uint32_t)t.tv_sec * 1000 + (uint32_t)t.tv_nsec / 1000000;
}

/* === Our console === */

/* Give everything back */
static void vt_restore(void)
{
	if (vt < 0)
		return;
	ioctl(vt, KDSETMODE, KD_TEXT);
	ioctl(vt, KDSKBMODE, old_keys);
	tcsetattr(vt, TCSAFLUSH, &old_term);
	ioctl(vt, VT_ACTIVATE, old_vt);
	ioctl(vt, VT_WAITACTIVE, old_vt);
	close(vt);
	vt = -1;
	/* and screen-back needn't */
	(void)!write(helper, "", 1);
	close(helper);
}

/* Start screen-back, to do that if this is killed */
static int start_helper(int fd)
{
	char args[3][12];
	int ends[2];

	if (pipe(ends))
		return -1;
	switch (fork()) {
	case -1:
		close(ends[0]);
		close(ends[1]);
		return -1;
	case 0:
		dup2(ends[0], 0);
		close(ends[0]);
		close(ends[1]);
		snprintf(args[0], sizeof(args[0]), "%d", fd);
		snprintf(args[1], sizeof(args[1]), "%d", old_keys);
		snprintf(args[2], sizeof(args[2]), "%d", old_vt);
		execl(SCREEN_BACK, "screen-back", args[0], args[1], args[2], NULL);
		_exit(1);
	}
	close(ends[0]);
	fcntl(ends[1], F_SETFD, FD_CLOEXEC);
	helper = ends[1];
	signal(SIGCHLD, SIG_IGN);
	return 0;
}

static int is_screen(void)
{
	char name[64] = "";
	FILE *f = fopen("/sys/class/vtconsole/vtcon0/name", "r");

	if (f) {
		if (!fgets(name, sizeof(name), f))
			name[0] = '\0';
		fclose(f);
	}
	return strstr(name, "ACRTC-3") != NULL;
}

static int vt_get(void)
{
	static int once;
	struct vt_stat state;
	struct termios term;
	char name[16];
	int tty0, fd;

	if (users++)
		return 0;
	if (!is_screen()) {
		errno = ENODEV;
		goto fail;
	}

	tty0 = open("/dev/tty0", O_RDWR | O_NOCTTY);
	if (tty0 < 0)
		goto fail;
	if (ioctl(tty0, VT_GETSTATE, &state) || ioctl(tty0, VT_OPENQRY, &vt_num) || vt_num < 1) {
		close(tty0);
		goto fail;
	}
	old_vt = state.v_active;
	snprintf(name, sizeof(name), "/dev/tty%d", vt_num);
	fd = open(name, O_RDWR | O_NOCTTY | O_NONBLOCK);
	close(tty0);
	if (fd < 0)
		goto fail;

	if (ioctl(fd, KDGKBMODE, &old_keys) || tcgetattr(fd, &old_term) || start_helper(fd)) {
		close(fd);
		goto fail;
	}
	vt = fd;
	if (!once++)
		atexit(vt_restore);
	ioctl(fd, VT_ACTIVATE, vt_num);
	ioctl(fd, VT_WAITACTIVE, vt_num);

	/* Linux's key codes, with the top bit set for a release */
	term = old_term;
	cfmakeraw(&term);
	tcsetattr(fd, TCSAFLUSH, &term);
	ioctl(fd, KDSKBMODE, K_MEDIUMRAW);
	return 0;

fail:
	users--;
	return -1;
}

static void vt_put(void)
{
	if (users && --users == 0)
		vt_restore();
}

/* === The screen === */

static volatile uint16_t *map(int mem, off_t phys)
{
	void *p = mmap(NULL, PAGE, PROT_READ | PROT_WRITE, MAP_SHARED, mem, phys);

	return p == MAP_FAILED ? NULL : p;
}

int screen_open(const char *name, int flags, ...)
{
	int mem, fd;

	(void)name;
	(void)flags;
	if (vt_get())
		return -1;

	if (!screen_acrtc) {
		mem = open("/dev/mem", O_RDWR | O_SYNC);
		if (mem >= 0) {
			screen_ramdac = map(mem, RAMDAC_PHYS);
			if (screen_ramdac)
				screen_acrtc = map(mem, ACRTC_PHYS);
			close(mem);
		}
	}
	if (!screen_acrtc || ioctl(vt, KDSETMODE, KD_GRAPHICS)) {
		vt_put();
		return -1;
	}

	fd = dup(vt);
	return fd;
}

/* The library only writes to it to change to the alternate screen, and back */
ssize_t screen_write(int fd, const void *buf, size_t n)
{
	const char *s = buf;

	(void)fd;
	if (n > 7 && !memcmp(s, "\033[?1049l", 8) && vt >= 0)
		ioctl(vt, KDSETMODE, KD_TEXT);
	return n;
}

int screen_close(int fd)
{
	close(fd);
	vt_put();
	return 0;
}

/* === Keys === */

/* By Linux key code. 0 is for those that aren't on Mega-DOS's list. */
static const uint16_t codes[] = {
	[1] = KEY_ESCAPE, '1', '2', '3', '4', '5', '6', '7', '8', '9', '0', '-', '=',
	KEY_BACKSPACE, KEY_TAB, 'q', 'w', 'e', 'r', 't', 'y', 'u', 'i', 'o', 'p', '[', ']',
	KEY_ENTER, KEY_CTRL, 'a', 's', 'd', 'f', 'g', 'h', 'j', 'k', 'l', ';', '\'', '`',
	KEY_LSHIFT, '#', 'z', 'x', 'c', 'v', 'b', 'n', 'm', ',', '.', '/', KEY_RSHIFT,
	KEY_KPSTAR, KEY_ALT, ' ', KEY_CAPSLOCK,
	KEY_F(1), KEY_F(2), KEY_F(3), KEY_F(4), KEY_F(5), KEY_F(6), KEY_F(7), KEY_F(8),
	KEY_F(9), KEY_F(10), 0, 0,
	KEY_KP(7), KEY_KP(8), KEY_KP(9), KEY_KPMINUS, KEY_KP(4), KEY_KP(5), KEY_KP(6),
	KEY_KPPLUS, KEY_KP(1), KEY_KP(2), KEY_KP(3), KEY_KP(0), KEY_KPDOT,
	[86] = '\\', KEY_F(11), KEY_F(12),
	[96] = KEY_KPENTER, KEY_CTRL, KEY_KPSLASH, 0, KEY_ALT,
	[102] = KEY_HOME, KEY_UP, KEY_PGUP, KEY_LEFT, KEY_RIGHT, KEY_END, KEY_DOWN,
	KEY_PGDN, KEY_INSERT, KEY_DELETE,
	[119] = KEY_BREAK,
};

int key_held(int key)
{
	if (key < 0 || key >= KEY_LIMIT)
		return 0;
	return (held[key >> 3] >> (key & 7)) & 1;
}

int keys_start(void)
{
	memset(held, 0, sizeof(held));
	return vt_get();
}

void keys_stop(void)
{
	vt_put();
}

int key_event(key_event_t *e)
{
	unsigned char c;
	int key;

	while (vt >= 0 && read(vt, &c, 1) == 1) {
		key = (c & 0x7f) < sizeof(codes) / sizeof(codes[0]) ? codes[c & 0x7f] : 0;
		if (key == KEY_BREAK)
			raise(SIGINT);
		/* It's pressed again and again while it's held */
		if (!key || key_held(key) == !(c & 0x80))
			continue;

		held[key >> 3] ^= 1 << (key & 7);
		e->key = key;
		e->released = c >> 7;
		e->mods = (key_held(KEY_LSHIFT) || key_held(KEY_RSHIFT) ? KEYMOD_SHIFT : 0) |
			  (key_held(KEY_CTRL) ? KEYMOD_CTRL : 0) |
			  (key_held(KEY_ALT) ? KEYMOD_ALT : 0);
		return 1;
	}
	return 0;
}

void key_wait(key_event_t *e)
{
	while (!key_event(e))
		usleep(10000);
}
