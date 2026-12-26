// SPDX-License-Identifier: GPL-2.0
/*
 * Mega-Micros SBC-3: a 68030 single-board computer
 *
 * The machine's setup, its boot console, and its timer tick.
 */

#include <linux/console.h>
#include <linux/init.h>
#include <linux/interrupt.h>
#include <linux/kernel.h>
#include <linux/platform_device.h>
#include <linux/string.h>

#include <asm/bootinfo.h>
#include <asm/config.h>
#include <asm/irq.h>
#include <asm/machdep.h>
#include <asm/processor.h>
#include <asm/sbc3.h>
#include <asm/setup.h>
#include <asm/traps.h>

/* DUART registers, for channel A */
#define DUART_REG(n)	(*(volatile u8 *)(SBC3_DUART_VIRT + 1 + 2 * (n)))
#define DUART_SRA	DUART_REG(1)
#define DUART_THRA	DUART_REG(3)
#define SR_TXRDY	0x04

/*
 * The boot console: polled output on DUART channel A (SER1), at the speed
 * the boot loader left it. It lasts until a real console takes over.
 */
static void sbc3_boot_putc(char c)
{
	while (!(DUART_SRA & SR_TXRDY))
		cpu_relax();
	DUART_THRA = c;
}

static void sbc3_boot_write(struct console *co, const char *s, unsigned int n)
{
	while (n--) {
		if (*s == '\n')
			sbc3_boot_putc('\r');
		sbc3_boot_putc(*s++);
	}
}

static struct console sbc3_boot_console = {
	.name	= "sbc3boot",
	.write	= sbc3_boot_write,
	.flags	= CON_PRINTBUFFER | CON_BOOT,
	.index	= -1,
};

static void sbc3_get_model(char *model)
{
	strcpy(model, "Mega-Micros SBC-3");
}

/*
 * Every device supplies its own vector: the board has no autovectors. The
 * PI/T interrupts at level 1, and the DUART at level 2.
 */
static void __init sbc3_init_IRQ(void)
{
	m68k_setup_user_interrupt(VEC_USER, NR_IRQS - IRQ_USER);
}

/* 68230 PI/T registers: only its timer is used */
#define PIT_REG(n)	(*(volatile u8 *)(SBC3_PIT_VIRT + 1 + 2 * (n)))
#define PIT_TCR		PIT_REG(0x10)	/* timer control */
#define PIT_TIVR	PIT_REG(0x11)	/* timer interrupt vector */
#define PIT_CPRH	PIT_REG(0x13)	/* counter preload: high, */
#define PIT_CPRM	PIT_REG(0x14)	/* middle */
#define PIT_CPRL	PIT_REG(0x15)	/* and low */
#define PIT_TSR		PIT_REG(0x1a)	/* timer status */

/*
 * TOUT is the interrupt request and TIACK acknowledges it. The counter
 * reloads from the preload registers, and counts CLK / 32.
 */
#define TCR_IRQ_OFF	0x80
#define TCR_IRQ_ON	0xa0
#define TCR_ENABLE	0x01
#define TSR_ZDS		0x01		/* reached 0: write 1 to clear it */

#define PIT_PRESCALE	32
#define PIT_CYCLES	DIV_ROUND_CLOSEST(SBC3_PIT_CLOCK / PIT_PRESCALE, HZ)

static irqreturn_t sbc3_timer_int(int irq, void *dev_id)
{
	unsigned long flags;

	/* The timer is level 1, so keep the DUART (level 2) out */
	local_irq_save(flags);
	PIT_TSR = TSR_ZDS;
	legacy_timer_tick(1);
	local_irq_restore(flags);

	return IRQ_HANDLED;
}

static void __init sbc3_sched_init(void)
{
	const u32 preload = PIT_CYCLES - 1;	/* it counts through 0 */

	PIT_TCR = TCR_IRQ_OFF;
	PIT_TSR = TSR_ZDS;

	if (request_irq(SBC3_VECTOR_IRQ(SBC3_PIT_VECTOR), sbc3_timer_int,
			IRQF_TIMER, "timer", NULL))
		panic("SBC-3: couldn't register the timer interrupt");

	PIT_TIVR = SBC3_PIT_VECTOR;
	PIT_CPRH = preload >> 16;
	PIT_CPRM = preload >> 8;
	PIT_CPRL = preload;
	PIT_TCR = TCR_IRQ_ON | TCR_ENABLE;
}

void __init config_sbc3(void)
{
	/* "earlyprintk" has its own console, which uses the same port */
	if (!early_console)
		register_console(&sbc3_boot_console);

	mach_sched_init = sbc3_sched_init;
	mach_init_IRQ = sbc3_init_IRQ;
	mach_get_model = sbc3_get_model;
}

static const struct resource sbc3_duart_res[] = {
	DEFINE_RES_MEM(SBC3_DUART_PHYS, 0x20),
	DEFINE_RES_IRQ(SBC3_VECTOR_IRQ(SBC3_DUART_VECTOR)),
};

static int __init sbc3_platform_init(void)
{
	struct platform_device *pdev;

	if (!MACH_IS_SBC3)
		return -ENODEV;

	/* ttyXR0 is SER1 (channel A), and ttyXR1 is SER2 */
	pdev = platform_device_register_simple("uart-xr68c681", -1,
					       sbc3_duart_res,
					       ARRAY_SIZE(sbc3_duart_res));
	return PTR_ERR_OR_ZERO(pdev);
}
arch_initcall(sbc3_platform_init);
