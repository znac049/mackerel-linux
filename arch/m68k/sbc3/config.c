// SPDX-License-Identifier: GPL-2.0
/*
 * Mega-Micros SBC-3: a 68030 single-board computer
 *
 * The machine's setup, its choice of console, its timer and clock, and restarting it.
 */

#include <linux/clocksource.h>
#include <linux/console.h>
#include <linux/init.h>
#include <linux/interrupt.h>
#include <linux/kernel.h>
#include <linux/platform_device.h>
#include <linux/string.h>
#include <linux/vt_kern.h>

#include <asm/bootinfo.h>
#include <asm/config.h>
#include <asm/irq.h>
#include <asm/machdep.h>
#include <asm/processor.h>
#include <asm/sbc3.h>
#include <asm/setup.h>
#include <asm/timex.h>
#include <asm/traps.h>

#include "sbc3.h"

/* DUART registers, for channel A */
#define DUART_REG(n)	(*(volatile u8 *)(SBC3_DUART_VIRT + 1 + 2 * (n)))
#define DUART_SRA	DUART_REG(1)
#define DUART_THRA	DUART_REG(3)
#define DUART_IMR	DUART_REG(5)
#define DUART_IPR	DUART_REG(13)	/* input port: the jumpers */
#define SR_TXRDY	0x04
#define SR_TXEMT	0x08
#define IP_ACRTC_MODE	0x20		/* 1 is open */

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

/*
 * As in Mega-DOS, the ACRTC MODE jumper (IP5) says where the console is. If
 * it's open, that's the ACRTC-3's screen, and the keyboard on SER2. If it's
 * fitted, or there's no card, it's SER1. "console=" overrides this, though
 * the screen and keyboard still work if they've been found.
 */
bool sbc3_screen_console;

static void __init sbc3_choose_console(void)
{
#ifdef CONFIG_ACRTC3_CONSOLE
	if (DUART_IPR & IP_ACRTC_MODE) {
		sbc3_screen_console = acrtc3con_probe();
		if (!sbc3_screen_console)
			pr_info("SBC-3: no working ACRTC-3, so the console is SER1\n");
	}

	if (sbc3_screen_console) {
		conswitchp = &acrtc3_con;
		add_preferred_console("tty", 0, NULL);
		return;
	}
#endif
	add_preferred_console("ttyXR", 0, NULL);
}

static void sbc3_get_model(char *model)
{
	strcpy(model, "Mega-Micros SBC-3");
}

/*
 * Every device supplies its own vector: the board has no autovectors. The
 * PI/T interrupts at level 1, and the DUART at level 2, which doesn't come
 * this way (see drivers/tty/serial/sbc3_duart.c).
 */
static void __init sbc3_init_IRQ(void)
{
	m68k_setup_user_interrupt(VEC_USER, NR_IRQS - IRQ_USER);
}

/* 68230 PI/T registers: only its timer is used */
#define PIT_TCR		SBC3_PIT_REG(0x10)	/* timer control */
#define PIT_TIVR	SBC3_PIT_REG(0x11)	/* timer interrupt vector */
#define PIT_CPRH	SBC3_PIT_REG(0x13)	/* counter preload: high, */
#define PIT_CPRM	SBC3_PIT_REG(0x14)	/* middle */
#define PIT_CPRL	SBC3_PIT_REG(0x15)	/* and low */
#define PIT_CNTRM	SBC3_PIT_REG(0x18)	/* counter: middle, */
#define PIT_CNTRL	SBC3_PIT_REG(0x19)	/* and low */
#define PIT_TSR		SBC3_PIT_REG(0x1a)	/* timer status */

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

static u32 clk_total;		/* counts, up to the last tick */
static u32 clk_last;

/*
 * The time since booting, in counts of the timer. Between ticks, that's how
 * far the counter has got down from its preload.
 */
static u32 sbc3_read_counter(void)
{
	unsigned long flags;
	u32 ticks;
	u16 count;
	u8 middle;

	BUILD_BUG_ON(PIT_CYCLES > 0x10000);

	local_irq_save(flags);
	/* It's running: make sure both bytes are from the same count, or near */
	do {
		middle = PIT_CNTRM;
		count = middle << 8 | PIT_CNTRL;
	} while (middle != PIT_CNTRM);

	ticks = clk_total + PIT_CYCLES - 1 - count;
	/* It may have started again, with the tick for that still to come */
	if ((PIT_TSR & TSR_ZDS) && count > PIT_CYCLES / 2)
		ticks += PIT_CYCLES;

	/* Never go backwards */
	if ((s32)(ticks - clk_last) < 0)
		ticks = clk_last;
	clk_last = ticks;
	local_irq_restore(flags);

	return ticks;
}

static u64 sbc3_read_clk(struct clocksource *cs)
{
	return sbc3_read_counter();
}

static struct clocksource sbc3_clk = {
	.name	= "pit",
	.rating	= 250,
	.read	= sbc3_read_clk,
	.mask	= CLOCKSOURCE_MASK(32),
	.flags	= CLOCK_SOURCE_IS_CONTINUOUS,
};

/*
 * For the kernel's random numbers, which come from when things happen. With
 * only the tick to go by, it took minutes to have enough.
 */
static unsigned long sbc3_random_get_entropy(void)
{
	return sbc3_read_counter();
}

static irqreturn_t sbc3_timer_int(int irq, void *dev_id)
{
	unsigned long flags;

	local_irq_save(flags);
	PIT_TSR = TSR_ZDS;
	clk_total += PIT_CYCLES;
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

	clocksource_register_hz(&sbc3_clk, SBC3_PIT_CLOCK / PIT_PRESCALE);
	mach_random_get_entropy = sbc3_random_get_entropy;
}

/*
 * Restart the board: back to the ROM, as near to a power-on as software gets.
 *
 * The RESET instruction resets everything but the CPU. After it, the board
 * reads its ROM in place of RAM, for the CPU to fetch its reset vectors,
 * until something reads the ROM where it really is. This is in RAM, so the
 * jump to the ROM has to have been fetched already: it's in the same long
 * word as the RESET, and the 68030 fetches a long word at a time.
 */
static void sbc3_reset(void)
{
	unsigned long phys = virt_to_phys(sbc3_reset);
	unsigned long offset = phys - (unsigned long)sbc3_reset;
	unsigned long tt0 = (phys & 0xff000000) | 0x8777;

	local_irq_disable();
	PIT_TCR = TCR_IRQ_OFF;
	DUART_IMR = 0;
	for (int i = 0; i < 100000 && !(DUART_SRA & SR_TXEMT); i++)
		cpu_relax();		/* let the last message out */

	asm volatile (
		"	.chip	68030\n"
		/* Map this code to itself, and run it from there */
		"	pmove	%0,%%tt0\n"
		"	lea	%%pc@(1f),%%a0\n"
		"	addl	%1,%%a0\n"
		"	jmp	%%a0@\n"
		"	.balignw 4,0x4e71\n"
		"0:	.long	0\n"
		/* MMU, caches and vectors as they are after a reset */
		"1:	lea	%%pc@(0b),%%a0\n"
		"	pmove	%%a0@,%%tc\n"
		"	pmove	%%a0@,%%tt0\n"
		"	pmove	%%a0@,%%tt1\n"
		"	movel	#0x0808,%%d0\n"
		"	movec	%%d0,%%cacr\n"
		"	moveq	#0,%%d0\n"
		"	movec	%%d0,%%cacr\n"
		"	movec	%%d0,%%vbr\n"
		"	movew	#0x2700,%%sr\n"
		"	moveal	%c2,%%sp\n"
		"	moveal	%c2+4,%%a0\n"
		"	.balignw 4,0x4e71\n"
		"	reset\n"
		"	jmp	%%a0@\n"
		"	.chip	68k\n"
		: : "m" (tt0), "d" (offset), "i" (SBC3_ROM_PHYS)
		: "d0", "a0");
	unreachable();
}

void __init config_sbc3(void)
{
	/* "earlyprintk" has its own console, which uses the same port */
	if (!early_console)
		register_console(&sbc3_boot_console);

	mach_sched_init = sbc3_sched_init;
	mach_init_IRQ = sbc3_init_IRQ;
	mach_get_model = sbc3_get_model;
	mach_reset = sbc3_reset;
	sbc3_rtc_init();
	sbc3_choose_console();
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

	/* ttyXR0 is SER1 (channel A), and ttyXR1 is SER2, unless that has the keyboard */
	pdev = platform_device_register_simple("sbc3-duart", -1,
					       sbc3_duart_res,
					       ARRAY_SIZE(sbc3_duart_res));
	return PTR_ERR_OR_ZERO(pdev);
}
arch_initcall(sbc3_platform_init);
