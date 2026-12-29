// SPDX-License-Identifier: GPL-2.0
/*
 * Serial driver for the Mega-Micros SBC-3's XR68C681 DUART.
 *
 * Channel A is SER1 (ttyXR0), and B is SER2 (ttyXR1). If the console's on the
 * screen, SER2 has the keyboard instead, and is a serio port.
 *
 * The DUART only has room for 3 received characters and one more arriving,
 * which is 170 us at 230400 baud. Linux often has interrupts off for longer:
 * just waking up a process takes this board 400 us. So with
 * CONFIG_SBC3_FAST_DUART, "off" is level 1, which leaves the DUART's, at
 * level 2, on. The price is that duart_interrupt() can come in the middle of
 * anything, so it must not call the rest of the kernel. All it does is move
 * characters between the DUART and buffers here, and work RTS. The rest is
 * done by duart_poll(), at every timer tick.
 *
 * RTS goes off when a receive buffer's 3/4 full, and on again at 1/4. Nothing
 * can hold the transmitters off, as the board has no inputs for that.
 */

#include <linux/console.h>
#include <linux/delay.h>
#include <linux/init.h>
#include <linux/jiffies.h>
#include <linux/platform_device.h>
#include <linux/serial.h>
#include <linux/serial_core.h>
#include <linux/serio.h>
#include <linux/slab.h>
#include <linux/timer.h>
#include <linux/tty.h>
#include <linux/tty_flip.h>

#include <asm/sbc3.h>
#include <asm/traps.h>

#define DUART_NAME	"sbc3-duart"
#define NR_PORTS	2
#define SER2		1

#define DEFAULT_BAUD	230400
#define DEFAULT_CBAUD	B230400

/* Registers: SER2's are the same, 8 further on */
#define REG(n)		(*(volatile u8 *)(SBC3_DUART_VIRT + 1 + 2 * (n)))
#define CH(ch, reg)	REG((ch) * 8 + (reg))
#define MR		0		/* mode 1, then mode 2 */
#define SR		1		/* status (read) */
#define CSR		1		/* clock select (write) */
#define CR		2		/* command */
#define DATA		3
#define DUART_ACR	REG(4)
#define DUART_ISR	REG(5)		/* read */
#define DUART_IMR	REG(5)		/* write */
#define DUART_IVR	REG(12)
#define DUART_OPR_SET	REG(14)
#define DUART_OPR_CLEAR	REG(15)

#define SR_RXRDY	0x01
#define SR_TXRDY	0x04
#define SR_TXEMT	0x08
#define SR_OVERRUN	0x10

#define CR_ENABLE	0x05
#define CR_DISABLE	0x0a
#define CR_RESET_MR	0x10
#define CR_RESET_ERRORS	0x40
#define CR_EXTENDED_RX	0x80		/* the XR68C681's faster rates */
#define CR_NORMAL_RX	0x90
#define CR_EXTENDED_TX	0xa0
#define CR_NORMAL_TX	0xb0

#define MR1_NO_PARITY	0x10
#define MR1_ODD		0x04
#define MR2_1_STOP	0x07
#define MR2_2_STOP	0x0f

#define ACR_SET_2	0x80		/* which set of rates, for both ports */

/* Interrupt status and mask bits */
#define INT_TX(ch)	(0x01 << (4 * (ch)))
#define INT_RX(ch)	(0x02 << (4 * (ch)))

/* Output port bits. Setting one pulls its pin low, which is RTS on. */
#define OP_RTS(ch)	(0x01 << (ch))

/* Powers of 2. At 230400 baud, 230 characters arrive between timer ticks. */
#define RX_SIZE		4096
#define RX_HIGH		(RX_SIZE * 3 / 4)
#define RX_LOW		(RX_SIZE / 4)
#define TX_SIZE		1024

/* The tty layer has buffers too, by default up to 640 KB for each port */
#define TTY_LIMIT	16384

/*
 * The interrupt handler only changes rx_head, tx_tail and the counts, and
 * everything else only rx_tail and tx_head. None of these wrap.
 */
struct duart_port {
	struct uart_port port;
	unsigned int ch;
	unsigned int rx_head, rx_tail;
	unsigned int tx_head, tx_tail;
	unsigned int received, overruns, dropped;
	unsigned int overruns_reported;
	bool rx_stopped;		/* RTS is off as rx is filling up */
	bool rts;			/* the tty layer wants it on */
	u8 rx[RX_SIZE];
	u8 tx[TX_SIZE];
};

static struct duart_port duart_ports[NR_PORTS];
static struct serio *duart_kbd;
static struct timer_list duart_timer;
static u8 duart_acr;

/* What's in the interrupt mask register, which can't be read */
static u8 duart_imr;

static struct duart_port *to_duart(struct uart_port *port)
{
	return container_of(port, struct duart_port, port);
}

/*
 * The interrupt handler changes the mask too, so each step of this has to be
 * a single instruction.
 */
static __always_inline void write_imr(void)
{
	asm volatile ("moveb %1,%0" : "=m" (DUART_IMR) : "m" (duart_imr));
}

static __always_inline void enable_int(u8 bits)
{
	asm volatile ("orb %1,%0" : "+m" (duart_imr) : "d" (bits) : "cc");
	write_imr();
}

static __always_inline void disable_int(u8 bits)
{
	asm volatile ("andb %1,%0" : "+m" (duart_imr) : "d" ((u8)~bits) : "cc");
	write_imr();
}

/* === The interrupt handler === */

static __always_inline void duart_receive(struct duart_port *dp)
{
	unsigned int ch = dp->ch, head = dp->rx_head;
	unsigned int used = head - READ_ONCE(dp->rx_tail);
	u8 status;

	while ((status = CH(ch, SR)) & SR_RXRDY) {
		u8 c = CH(ch, DATA);

		dp->received++;
		if (status & SR_OVERRUN) {
			dp->overruns++;
			CH(ch, CR) = CR_RESET_ERRORS;
		}
		if (used < RX_SIZE) {
			dp->rx[head++ % RX_SIZE] = c;
			used++;
		} else {
			dp->dropped++;
		}
	}
	barrier();
	WRITE_ONCE(dp->rx_head, head);

	if (used >= RX_HIGH) {
		WRITE_ONCE(dp->rx_stopped, true);
		DUART_OPR_CLEAR = OP_RTS(ch);
	}
}

static __always_inline void duart_transmit(struct duart_port *dp)
{
	unsigned int ch = dp->ch, tail = dp->tx_tail;

	while (CH(ch, SR) & SR_TXRDY) {
		if (tail == READ_ONCE(dp->tx_head)) {
			disable_int(INT_TX(ch));
			break;
		}
		CH(ch, DATA) = dp->tx[tail++ % TX_SIZE];
	}
	barrier();
	WRITE_ONCE(dp->tx_tail, tail);
}

/* This can interrupt code that has interrupts off: see the top of the file */
asmlinkage void duart_interrupt(void);
asmlinkage __used void duart_interrupt(void)
{
	u8 status = DUART_ISR & duart_imr;

	for (int ch = 0; ch < NR_PORTS; ch++) {
		if (status & INT_RX(ch))
			duart_receive(&duart_ports[ch]);
		if (status & INT_TX(ch))
			duart_transmit(&duart_ports[ch]);
	}
}

/*
 * The usual way in, by way of irq_enter() and so on, isn't for interrupts that
 * can come at any time. C only needs these 4 registers saved.
 */
asmlinkage void duart_vector(void);
asm(".text\n"
    ".balign 4\n"
    "duart_vector:\n"
    "	moveml	%d0-%d1/%a0-%a1,%sp@-\n"
    "	jbsr	duart_interrupt\n"
    "	moveml	%sp@+,%d0-%d1/%a0-%a1\n"
    "	rte\n");

/* === Between the buffers and the rest of the kernel === */

static void update_rts(struct duart_port *dp)
{
	if (dp->rts && !READ_ONCE(dp->rx_stopped))
		DUART_OPR_SET = OP_RTS(dp->ch);
	else
		DUART_OPR_CLEAR = OP_RTS(dp->ch);
}

/* Some of the receive buffer has been emptied */
static void received(struct duart_port *dp, unsigned int count)
{
	barrier();
	WRITE_ONCE(dp->rx_tail, dp->rx_tail + count);

	if (READ_ONCE(dp->rx_stopped) &&
	    READ_ONCE(dp->rx_head) - dp->rx_tail <= RX_LOW) {
		WRITE_ONCE(dp->rx_stopped, false);
		update_rts(dp);
	}
}

static void duart_drain_rx(struct duart_port *dp)
{
	struct tty_port *tport = &dp->port.state->port;
	unsigned int count, start, done;
	bool any = false;

	if (dp->overruns != dp->overruns_reported) {
		dp->overruns_reported = dp->overruns;
		tty_insert_flip_char(tport, 0, TTY_OVERRUN);
		any = true;
	}

	while ((count = READ_ONCE(dp->rx_head) - dp->rx_tail)) {
		barrier();
		start = dp->rx_tail % RX_SIZE;
		count = min(count, RX_SIZE - start);
		done = tty_insert_flip_string(tport, dp->rx + start, count);
		if (!done)
			break;		/* its buffers are full: wait */
		received(dp, done);
		any = true;
	}

	if (any)
		tty_flip_buffer_push(tport);
}

/* Fill the transmit buffer. The port's lock is held. */
static void duart_fill_tx(struct duart_port *dp)
{
	struct uart_port *port = &dp->port;
	unsigned int start, room, count;

	if (port->x_char && dp->tx_head - READ_ONCE(dp->tx_tail) < TX_SIZE) {
		dp->tx[dp->tx_head % TX_SIZE] = port->x_char;
		barrier();
		WRITE_ONCE(dp->tx_head, dp->tx_head + 1);
		port->icount.tx++;
		port->x_char = 0;
	}

	while (!uart_tx_stopped(port)) {
		start = dp->tx_head % TX_SIZE;
		room = TX_SIZE - (dp->tx_head - READ_ONCE(dp->tx_tail));
		count = uart_fifo_out(port, dp->tx + start, min(room, TX_SIZE - start));
		if (!count)
			break;
		barrier();
		WRITE_ONCE(dp->tx_head, dp->tx_head + count);
	}

	if (dp->tx_head != READ_ONCE(dp->tx_tail))
		enable_int(INT_TX(dp->ch));
}

static void duart_poll(struct timer_list *timer)
{
	unsigned long flags;

	for (int ch = 0; ch < NR_PORTS; ch++) {
		struct duart_port *dp = &duart_ports[ch];
		struct uart_port *port = &dp->port;

		if (duart_kbd && ch == SER2) {
			while (READ_ONCE(dp->rx_head) != dp->rx_tail) {
				barrier();
				serio_interrupt(duart_kbd, dp->rx[dp->rx_tail % RX_SIZE], 0);
				received(dp, 1);
			}
			continue;
		}

		if (!port->state || !tty_port_initialized(&port->state->port))
			continue;

		duart_drain_rx(dp);

		uart_port_lock_irqsave(port, &flags);
		if (port->x_char || !kfifo_is_empty(&port->state->port.xmit_fifo)) {
			duart_fill_tx(dp);
			if (kfifo_len(&port->state->port.xmit_fifo) < WAKEUP_CHARS)
				uart_write_wakeup(port);
		}
		port->icount.rx = dp->received;
		port->icount.overrun = dp->overruns;
		port->icount.buf_overrun = dp->dropped;
		uart_port_unlock_irqrestore(port, flags);
	}

	mod_timer(timer, jiffies + 1);
}

/* === The ports === */

/* X1 is 7.3728 MHz, so these are all twice the datasheet's */
static const struct duart_rate {
	unsigned int baud;
	u8 set;				/* or 0, if it's in both */
	u8 csr;
	bool extended;
} duart_rates[] = {
	{ 230400, 0, 0x8, true },
	{ 115200, 0, 0x7, true },
	{  76800, 1, 0xc, false },
	{  57600, 0, 0x6, true },
	{  38400, 2, 0xc, false },
	{  19200, 0, 0xb, false },
	{  14400, 1, 0xa, false },
	{   9600, 0, 0x9, false },
	{   4800, 0, 0x8, false },
	{   2400, 0, 0x6, false },
	{   1200, 0, 0x5, false },
	{    600, 0, 0x4, false },
	{    400, 1, 0x3, false },
	{    220, 0, 0x1, false },
	{    100, 1, 0x0, false },
};

static void duart_program(unsigned int ch, u8 mr1, u8 mr2, const struct duart_rate *rate)
{
	/* Let what's been written go out at the old rate (3 chars at 1200 baud) */
	for (int i = 0; i < 2500 && !(CH(ch, SR) & SR_TXEMT); i++)
		udelay(10);

	if (rate->set == 2)
		duart_acr |= ACR_SET_2;
	else if (rate->set == 1)
		duart_acr &= ~ACR_SET_2;
	DUART_ACR = duart_acr;

	CH(ch, CR) = CR_DISABLE;
	CH(ch, CR) = CR_RESET_MR;
	CH(ch, MR) = mr1;
	CH(ch, MR) = mr2;
	CH(ch, CR) = rate->extended ? CR_EXTENDED_RX : CR_NORMAL_RX;
	CH(ch, CR) = rate->extended ? CR_EXTENDED_TX : CR_NORMAL_TX;
	CH(ch, CSR) = rate->csr << 4 | rate->csr;
	CH(ch, CR) = CR_ENABLE;
}

static const struct duart_rate *duart_find_rate(unsigned int baud)
{
	const struct duart_rate *rate = duart_rates;

	while (baud < rate->baud && rate < &duart_rates[ARRAY_SIZE(duart_rates) - 1])
		rate++;
	return rate;
}

static void duart_set_termios(struct uart_port *port, struct ktermios *termios,
			      const struct ktermios *old)
{
	struct duart_port *dp = to_duart(port);
	const struct duart_rate *rate;
	unsigned long flags;
	u8 mr1, mr2;

	mr1 = tty_get_char_size(termios->c_cflag) - 5;
	if (!(termios->c_cflag & PARENB))
		mr1 |= MR1_NO_PARITY;
	else if (termios->c_cflag & PARODD)
		mr1 |= MR1_ODD;
	mr2 = termios->c_cflag & CSTOPB ? MR2_2_STOP : MR2_1_STOP;

	rate = duart_find_rate(uart_get_baud_rate(port, termios, old, 100, 230400));

	uart_port_lock_irqsave(port, &flags);
	/* What's still in the buffer is sent at the new rate */
	disable_int(INT_TX(dp->ch));
	duart_program(dp->ch, mr1, mr2, rate);
	if (dp->tx_head != dp->tx_tail)
		enable_int(INT_TX(dp->ch));
	uart_update_timeout(port, termios->c_cflag, rate->baud);
	uart_port_unlock_irqrestore(port, flags);
}

static unsigned int duart_tx_empty(struct uart_port *port)
{
	struct duart_port *dp = to_duart(port);

	return READ_ONCE(dp->tx_tail) == dp->tx_head &&
	       (CH(dp->ch, SR) & SR_TXEMT) ? TIOCSER_TEMT : 0;
}

static void duart_set_mctrl(struct uart_port *port, unsigned int mctrl)
{
	struct duart_port *dp = to_duart(port);

	dp->rts = mctrl & TIOCM_RTS;
	update_rts(dp);
}

static unsigned int duart_get_mctrl(struct uart_port *port)
{
	return TIOCM_CTS | TIOCM_DSR | TIOCM_CAR;
}

static void duart_start_tx(struct uart_port *port)
{
	duart_fill_tx(to_duart(port));
}

static void duart_stop_tx(struct uart_port *port)
{
	disable_int(INT_TX(to_duart(port)->ch));
}

static void duart_stop_rx(struct uart_port *port)
{
	disable_int(INT_RX(to_duart(port)->ch));
}

static void duart_flush_buffer(struct uart_port *port)
{
	struct duart_port *dp = to_duart(port);

	disable_int(INT_TX(dp->ch));
	dp->tx_head = dp->tx_tail;
}

static int duart_startup(struct uart_port *port)
{
	unsigned int ch = to_duart(port)->ch;

	/* Forget anything from before the port was opened */
	while (CH(ch, SR) & SR_RXRDY)
		(void)CH(ch, DATA);
	CH(ch, CR) = CR_RESET_ERRORS;
	enable_int(INT_RX(ch));
	return 0;
}

static void duart_shutdown(struct uart_port *port)
{
	struct duart_port *dp = to_duart(port);

	disable_int(INT_RX(dp->ch) | INT_TX(dp->ch));
	timer_delete_sync(&duart_timer);
	dp->rx_tail = dp->rx_head;
	dp->tx_head = dp->tx_tail;
	dp->rx_stopped = false;
	mod_timer(&duart_timer, jiffies + 1);
}

static const char *duart_type(struct uart_port *port)
{
	return "XR68C681";
}

static void duart_config_port(struct uart_port *port, int flags)
{
	port->type = PORT_SC26XX;
}

static const struct uart_ops duart_ops = {
	.tx_empty	= duart_tx_empty,
	.set_mctrl	= duart_set_mctrl,
	.get_mctrl	= duart_get_mctrl,
	.stop_tx	= duart_stop_tx,
	.start_tx	= duart_start_tx,
	.stop_rx	= duart_stop_rx,
	.flush_buffer	= duart_flush_buffer,
	.startup	= duart_startup,
	.shutdown	= duart_shutdown,
	.set_termios	= duart_set_termios,
	.type		= duart_type,
	.config_port	= duart_config_port,
};

/* === The keyboard, on SER2 === */

static int duart_kbd_write(struct serio *serio, unsigned char c)
{
	for (int i = 0; i < 500; i++) {
		if (CH(SER2, SR) & SR_TXRDY) {
			CH(SER2, DATA) = c;
			return 0;
		}
		udelay(10);
	}
	return -ETIMEDOUT;
}

static int duart_kbd_open(struct serio *serio)
{
	enable_int(INT_RX(SER2));
	return 0;
}

static void duart_kbd_close(struct serio *serio)
{
	disable_int(INT_RX(SER2));
}

static int __init duart_kbd_register(struct device *dev)
{
	struct serio *serio = kzalloc(sizeof(*serio), GFP_KERNEL);

	if (!serio)
		return -ENOMEM;

	duart_program(SER2, 3 | MR1_NO_PARITY, MR2_1_STOP, duart_find_rate(9600));

	serio->id.type = SERIO_RS232;
	serio->id.proto = SERIO_KEMOJO;
	serio->write = duart_kbd_write;
	serio->open = duart_kbd_open;
	serio->close = duart_kbd_close;
	serio->dev.parent = dev;
	strscpy(serio->name, "SBC-3 SER2");
	strscpy(serio->phys, "ser2/serio0");
	duart_kbd = serio;
	serio_register_port(serio);
	return 0;
}

/* === The kernel's console === */

static void duart_putchar(struct uart_port *port, unsigned char c)
{
	while (!(CH(to_duart(port)->ch, SR) & SR_TXRDY))
		cpu_relax();
	CH(to_duart(port)->ch, DATA) = c;
}

static void duart_console_write(struct console *co, const char *s, unsigned int count)
{
	struct duart_port *dp = &duart_ports[co->index];
	unsigned long flags;
	bool locked = true;

	if (oops_in_progress)
		locked = uart_port_trylock_irqsave(&dp->port, &flags);
	else
		uart_port_lock_irqsave(&dp->port, &flags);

	/* This goes ahead of what's waiting */
	disable_int(INT_TX(dp->ch));
	uart_console_write(&dp->port, s, count, duart_putchar);
	if (dp->tx_head != dp->tx_tail && !uart_tx_stopped(&dp->port))
		enable_int(INT_TX(dp->ch));

	if (locked)
		uart_port_unlock_irqrestore(&dp->port, flags);
}

static int duart_console_setup(struct console *co, char *options)
{
	int baud = DEFAULT_BAUD, bits = 8, parity = 'n', flow = 'n';
	struct uart_port *port;

	if (co->index < 0 || co->index >= NR_PORTS)
		return -ENODEV;
	port = &duart_ports[co->index].port;
	if (!port->ops)
		return -ENODEV;
	if (options)
		uart_parse_options(options, &baud, &parity, &bits, &flow);
	return uart_set_options(port, co, baud, parity, bits, flow);
}

static struct uart_driver duart_driver;

static struct console duart_console = {
	.name	= "ttyXR",
	.write	= duart_console_write,
	.device	= uart_console_device,
	.setup	= duart_console_setup,
	.flags	= CON_PRINTBUFFER,
	.index	= -1,
	.data	= &duart_driver,
};

static struct uart_driver duart_driver = {
	.owner		= THIS_MODULE,
	.driver_name	= DUART_NAME,
	.dev_name	= "ttyXR",
	.nr		= NR_PORTS,
	.cons		= &duart_console,
};

/* === Setting up === */

static int __init duart_probe(struct platform_device *pdev)
{
	int err;

	DUART_IMR = 0;
	DUART_IVR = SBC3_DUART_VECTOR;
	vectors[SBC3_DUART_VECTOR] = duart_vector;

	for (int ch = 0; ch < NR_PORTS; ch++) {
		struct duart_port *dp = &duart_ports[ch];
		struct uart_port *port = &dp->port;

		dp->ch = ch;
		while (CH(ch, SR) & SR_RXRDY)
			(void)CH(ch, DATA);

		if (ch == SER2 && sbc3_screen_console) {
			err = duart_kbd_register(&pdev->dev);
			if (err)
				dev_err(&pdev->dev, "no keyboard: %d\n", err);
			continue;
		}

		port->dev	= &pdev->dev;
		port->ops	= &duart_ops;
		port->iotype	= UPIO_MEM;
		port->mapbase	= SBC3_DUART_PHYS + 16 * ch;
		port->membase	= (void __iomem *)(SBC3_DUART_VIRT + 16 * ch);
		port->irq	= platform_get_irq(pdev, 0);
		port->uartclk	= 230400 * 16;
		port->fifosize	= 3;
		port->line	= ch;
		port->flags	= UPF_BOOT_AUTOCONF | UPF_FIXED_PORT;
		port->type	= PORT_SC26XX;
		err = uart_add_one_port(&duart_driver, port);
		if (err) {
			dev_err(&pdev->dev, "no SER%d: %d\n", ch + 1, err);
			port->state = NULL;
			continue;
		}
		tty_buffer_set_limit(&port->state->port, TTY_LIMIT);
	}

	timer_setup(&duart_timer, duart_poll, 0);
	mod_timer(&duart_timer, jiffies + 1);
	return 0;
}

static struct platform_driver duart_platform_driver = {
	.driver = {
		.name = DUART_NAME,
		.suppress_bind_attrs = true,
	},
};

static int __init duart_init(void)
{
	int err;

	if (!MACH_IS_SBC3)
		return -ENODEV;

	err = uart_register_driver(&duart_driver);
	if (err)
		return err;

	err = platform_driver_probe(&duart_platform_driver, duart_probe);
	if (err)
		uart_unregister_driver(&duart_driver);
	return err;
}
device_initcall(duart_init);
