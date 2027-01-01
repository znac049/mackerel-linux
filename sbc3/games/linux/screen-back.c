/*
 * Put the console's screen back after a program that draws on it (screen.c
 * starts this). The kernel won't leave a console that's in graphics mode, so
 * if the program were killed there'd be no getting the screen back.
 *
 *	screen-back <console's descriptor> <its keyboard mode> <console to go to>
 *
 * The standard input is a pipe from the program. It writes a byte once it has
 * put the screen back itself. If the pipe closes without one, it has died.
 *
 * It's a program of its own so that "kill -9 $(pidof roids)" doesn't get both.
 */

#include <signal.h>
#include <stdlib.h>
#include <unistd.h>
#include <sys/ioctl.h>
#include <linux/kd.h>
#include <linux/vt.h>

int main(int argc, char *argv[])
{
	int fd, vt;
	char c;

	if (argc != 4)
		return 2;
	fd = atoi(argv[1]);
	vt = atoi(argv[3]);

	setsid();
	signal(SIGHUP, SIG_IGN);
	signal(SIGINT, SIG_IGN);
	signal(SIGQUIT, SIG_IGN);
	signal(SIGTERM, SIG_IGN);

	if (read(0, &c, 1) != 1) {
		ioctl(fd, KDSETMODE, KD_TEXT);
		ioctl(fd, KDSKBMODE, atoi(argv[2]));
		ioctl(fd, VT_ACTIVATE, vt);
		ioctl(fd, VT_WAITACTIVE, vt);
	}
	return 0;
}
