// SPDX-License-Identifier: GPL-2.0
/*
 * The Mega-Micros SBC-3's real-time clock: a DS1307, on an I2C bus made of
 * two pins of the 68230 PI/T's port C.
 *
 * This is instead of the kernel's I2C and DS1307 drivers, to save memory. It
 * provides mach_hwclk, for the kernel's "generic" RTC driver (/dev/rtc0).
 * CONFIG_RTC_HCTOSYS sets the system's time from it at boot.
 */

#include <linux/bcd.h>
#include <linux/errno.h>
#include <linux/init.h>
#include <linux/kernel.h>
#include <linux/rtc.h>
#include <linux/string.h>

#include <asm/machdep.h>
#include <asm/sbc3.h>

#include "sbc3.h"

#define PCDDR		SBC3_PIT_REG(0x04)	/* port C directions */
#define PCDR		SBC3_PIT_REG(0x0c)	/* port C data */
#define SDA		0x01
#define SCL		0x02

#define DS1307_ADDR	0x68
#define DS1307_CH	0x80			/* seconds: clock halted */
#define DS1307_12HR	0x40			/* hours: 12-hour mode */
#define DS1307_PM	0x20
#define DS1307_LEN	7

/*
 * Half a bit at 100 kHz is 5 us. udelay() is no use, as this is first called
 * before it has been calibrated. Reading the PI/T takes at least 0.3 us,
 * however fast the CPU is.
 */
static void i2c_delay(void)
{
	for (int i = 0; i < 20; i++)
		(void)PCDDR;
}

/* The lines have pull-ups: drive one low, or let it go */
static void i2c_low(u8 line)
{
	PCDDR |= line;
}

static void i2c_release(u8 line)
{
	PCDDR &= ~line;
}

static void i2c_start(void)
{
	i2c_release(SDA);
	i2c_delay();
	i2c_release(SCL);
	i2c_delay();
	i2c_low(SDA);
	i2c_delay();
	i2c_low(SCL);
	i2c_delay();
}

static void i2c_stop(void)
{
	i2c_low(SDA);
	i2c_delay();
	i2c_release(SCL);
	i2c_delay();
	i2c_release(SDA);
	i2c_delay();
}

/* Send a bit (1 leaves it to the other end) and return what's on the line */
static int i2c_bit(int bit)
{
	int in;

	if (bit)
		i2c_release(SDA);
	else
		i2c_low(SDA);
	i2c_delay();
	i2c_release(SCL);
	i2c_delay();
	in = PCDR & SDA;
	i2c_low(SCL);

	return in;
}

static int i2c_write(u8 byte)
{
	for (int i = 7; i >= 0; i--)
		i2c_bit((byte >> i) & 1);

	return i2c_bit(1) ? -EIO : 0;		/* 0 is an acknowledge */
}

static u8 i2c_read(bool last)
{
	u8 byte = 0;

	for (int i = 0; i < 8; i++)
		byte = byte << 1 | i2c_bit(1);
	i2c_bit(last);

	return byte;
}

/* Set the lines up, and finish anything a reset interrupted */
static void i2c_init(void)
{
	i2c_release(SDA | SCL);
	PCDR &= ~(SDA | SCL);			/* what they are when driven */
	i2c_delay();

	for (int i = 0; i < 9 && !(PCDR & SDA); i++) {
		i2c_low(SCL);
		i2c_delay();
		i2c_release(SCL);
		i2c_delay();
	}
	i2c_stop();
}

static int ds1307_read(u8 *regs)
{
	int err;

	i2c_start();
	err = i2c_write(DS1307_ADDR << 1);
	if (!err)
		err = i2c_write(0);		/* from register 0 */
	if (!err) {
		i2c_start();
		err = i2c_write(DS1307_ADDR << 1 | 1);
	}
	for (int i = 0; !err && i < DS1307_LEN; i++)
		regs[i] = i2c_read(i == DS1307_LEN - 1);
	i2c_stop();

	return err;
}

static int ds1307_write(const u8 *regs)
{
	int err;

	i2c_start();
	err = i2c_write(DS1307_ADDR << 1);
	if (!err)
		err = i2c_write(0);
	for (int i = 0; !err && i < DS1307_LEN; i++)
		err = i2c_write(regs[i]);
	i2c_stop();

	return err;
}

static int sbc3_read_clock(struct rtc_time *t)
{
	u8 regs[DS1307_LEN];
	int err;

	err = ds1307_read(regs);
	if (err)
		return err;
	if (regs[0] & DS1307_CH)
		return -EINVAL;			/* stopped: it was never set */

	memset(t, 0, sizeof(*t));
	t->tm_sec = bcd2bin(regs[0] & 0x7f);
	t->tm_min = bcd2bin(regs[1] & 0x7f);
	if (regs[2] & DS1307_12HR) {
		t->tm_hour = bcd2bin(regs[2] & 0x1f) % 12;
		if (regs[2] & DS1307_PM)
			t->tm_hour += 12;
	} else {
		t->tm_hour = bcd2bin(regs[2] & 0x3f);
	}
	t->tm_wday = (regs[3] & 0x07) - 1;	/* 1 is Sunday, as Mega-DOS has it */
	t->tm_mday = bcd2bin(regs[4] & 0x3f);
	t->tm_mon = bcd2bin(regs[5] & 0x1f) - 1;
	t->tm_year = bcd2bin(regs[6]) + 100;	/* 2000 to 2099 */

	return rtc_valid_tm(t);
}

static int sbc3_hwclk(int set, struct rtc_time *t)
{
	u8 regs[DS1307_LEN];

	if (!set) {
		if (sbc3_read_clock(t)) {
			/* The callers don't look for errors: give them 1970 */
			memset(t, 0, sizeof(*t));
			t->tm_year = 70;
			t->tm_mday = 1;
			t->tm_wday = 4;
		}
		return 0;
	}

	if (t->tm_year < 100 || t->tm_year > 199)
		return -EINVAL;

	regs[0] = bin2bcd(t->tm_sec);		/* and start it, if it's stopped */
	regs[1] = bin2bcd(t->tm_min);
	regs[2] = bin2bcd(t->tm_hour);
	regs[3] = t->tm_wday + 1;
	regs[4] = bin2bcd(t->tm_mday);
	regs[5] = bin2bcd(t->tm_mon + 1);
	regs[6] = bin2bcd(t->tm_year - 100);

	return ds1307_write(regs);
}

void __init sbc3_rtc_init(void)
{
	struct rtc_time t;
	int err;

	i2c_init();
	err = sbc3_read_clock(&t);

	if (err == -EIO) {
		pr_warn("SBC-3: the real-time clock doesn't answer\n");
		return;
	}
	if (err)
		pr_warn("SBC-3: the real-time clock isn't set\n");

	mach_hwclk = sbc3_hwclk;
}
