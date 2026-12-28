// SPDX-License-Identifier: GPL-2.0 OR BSD-2-Clause
/*
 * KEMOJO keyboard controller: a PS/2 keyboard, on a microcontroller that
 * talks like an Atari ST's keyboard (IKBD), over a serial line at 9600 baud.
 * https://github.com/codesmythe/KEMOJO
 *
 * After the NetBSD driver for it (sys/arch/hb68k/sbc3/kemojo.c, in Bob
 * Green's port to the Mega-Micros SBC-3).
 *
 * A key going down sends its ST scan code, and coming up, that + 0x80. The
 * code is sent again while it's held, at the PS/2 keyboard's repeat rate.
 *
 * Copyright (c) 2026 The NetBSD Foundation, Inc.
 */

#include <linux/completion.h>
#include <linux/init.h>
#include <linux/input.h>
#include <linux/jiffies.h>
#include <linux/module.h>
#include <linux/serio.h>
#include <linux/slab.h>

#define CMD_RESET	0x80, 0x01
#define CMD_MOUSE_OFF	0x12
#define CMD_JOYSTICK_OFF 0x1a
#define REPLY_RESET	0xf1
#define REPLY_RESET_ST	0xf0		/* from a real ST's */

/* ST scan codes 0x01 to 0x44 are Linux's key codes. These are the rest. */
#define ST_SAME		0x44
static const u8 st_keys[] = {
	[0x46] = KEY_PAUSE,
	[0x47] = KEY_HOME,
	[0x48] = KEY_UP,
	[0x49] = KEY_PAGEUP,
	[0x4a] = KEY_KPMINUS,
	[0x4b] = KEY_LEFT,
	[0x4d] = KEY_RIGHT,
	[0x4e] = KEY_KPPLUS,
	[0x4f] = KEY_END,
	[0x50] = KEY_DOWN,
	[0x51] = KEY_PAGEDOWN,
	[0x52] = KEY_INSERT,
	[0x53] = KEY_DELETE,
	[0x60] = KEY_102ND,
	[0x61] = KEY_F12,		/* the ST's Undo */
	[0x62] = KEY_F11,		/* and Help */
	[0x63] = KEY_KPLEFTPAREN,
	[0x64] = KEY_KPRIGHTPAREN,
	[0x65] = KEY_KPSLASH,
	[0x66] = KEY_KPASTERISK,
	[0x67] = KEY_KP7,
	[0x68] = KEY_KP8,
	[0x69] = KEY_KP9,
	[0x6a] = KEY_KP4,
	[0x6b] = KEY_KP5,
	[0x6c] = KEY_KP6,
	[0x6d] = KEY_KP1,
	[0x6e] = KEY_KP2,
	[0x6f] = KEY_KP3,
	[0x70] = KEY_KP0,
	[0x71] = KEY_KPDOT,
	[0x72] = KEY_KPENTER,
};

struct kemojo {
	struct input_dev *input;
	struct completion reset_done;
	bool resetting;
	u8 skip;			/* bytes left of something else */
	char phys[40];
};

static unsigned int st_to_key(u8 code)
{
	if (code <= ST_SAME)
		return code;
	return code < ARRAY_SIZE(st_keys) ? st_keys[code] : 0;
}

/* The mouse and so on are turned off, but skip anything they send */
static u8 packet_length(u8 header)
{
	switch (header) {
	case 0xf6:			/* status */
		return 7;
	case 0xf7:			/* mouse position */
		return 5;
	case 0xf8 ... 0xfb:		/* mouse movement */
	case 0xfd:			/* joysticks */
		return 2;
	case 0xfc:			/* time */
		return 6;
	case 0xfe ... 0xff:		/* a joystick */
		return 1;
	}
	return 0;
}

static irqreturn_t kemojo_interrupt(struct serio *serio, unsigned char data,
				    unsigned int flags)
{
	struct kemojo *kbd = serio_get_drvdata(serio);
	unsigned int key;

	if (kbd->skip) {
		kbd->skip--;
		return IRQ_HANDLED;
	}

	/* The replies are also codes for keypad keys coming up */
	if (kbd->resetting && (data == REPLY_RESET || data == REPLY_RESET_ST)) {
		kbd->resetting = false;
		complete(&kbd->reset_done);
		return IRQ_HANDLED;
	}

	kbd->skip = packet_length(data);
	if (kbd->skip)
		return IRQ_HANDLED;

	key = st_to_key(data & 0x7f);
	if (key) {
		/* 2 is a repeat, which only this knows the timing of */
		int value = data & 0x80 ? 0 : test_bit(key, kbd->input->key) ? 2 : 1;

		input_event(kbd->input, EV_KEY, key, value);
		input_sync(kbd->input);
	}

	return IRQ_HANDLED;
}

static int kemojo_connect(struct serio *serio, struct serio_driver *drv)
{
	static const u8 reset[] = { CMD_RESET };
	struct input_dev *input;
	struct kemojo *kbd;
	int err;

	kbd = kzalloc(sizeof(*kbd), GFP_KERNEL);
	input = input_allocate_device();
	if (!kbd || !input) {
		err = -ENOMEM;
		goto free;
	}

	kbd->input = input;
	init_completion(&kbd->reset_done);
	snprintf(kbd->phys, sizeof(kbd->phys), "%s/input0", serio->phys);

	input->name = "KEMOJO keyboard";
	input->phys = kbd->phys;
	input->id.bustype = BUS_RS232;
	input->dev.parent = &serio->dev;
	__set_bit(EV_KEY, input->evbit);
	for (int code = 1; code < ARRAY_SIZE(st_keys); code++)
		if (st_to_key(code))
			__set_bit(st_to_key(code), input->keybit);

	serio_set_drvdata(serio, kbd);
	err = serio_open(serio, drv);
	if (err)
		goto clear;

	kbd->resetting = true;
	for (int i = 0; i < ARRAY_SIZE(reset); i++)
		serio_write(serio, reset[i]);
	if (!wait_for_completion_timeout(&kbd->reset_done, msecs_to_jiffies(500))) {
		/* It may be plugged in, or switched on, later */
		kbd->resetting = false;
		dev_warn(&serio->dev, "the keyboard controller doesn't answer\n");
	}
	serio_write(serio, CMD_MOUSE_OFF);
	serio_write(serio, CMD_JOYSTICK_OFF);

	err = input_register_device(input);
	if (err)
		goto close;

	return 0;

close:
	serio_close(serio);
clear:
	serio_set_drvdata(serio, NULL);
free:
	input_free_device(input);
	kfree(kbd);
	return err;
}

static void kemojo_disconnect(struct serio *serio)
{
	struct kemojo *kbd = serio_get_drvdata(serio);

	serio_close(serio);
	serio_set_drvdata(serio, NULL);
	input_unregister_device(kbd->input);
	kfree(kbd);
}

static const struct serio_device_id kemojo_ids[] = {
	{
		.type	= SERIO_RS232,
		.proto	= SERIO_KEMOJO,
		.id	= SERIO_ANY,
		.extra	= SERIO_ANY,
	},
	{ }
};
MODULE_DEVICE_TABLE(serio, kemojo_ids);

static struct serio_driver kemojo_driver = {
	.driver		= { .name = "kemojo" },
	.description	= "KEMOJO keyboard controller",
	.id_table	= kemojo_ids,
	.interrupt	= kemojo_interrupt,
	.connect	= kemojo_connect,
	.disconnect	= kemojo_disconnect,
};
module_serio_driver(kemojo_driver);

MODULE_DESCRIPTION("KEMOJO keyboard controller driver");
MODULE_LICENSE("Dual BSD/GPL");
