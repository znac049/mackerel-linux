// SPDX-License-Identifier: GPL-2.0 OR BSD-2-Clause
/*
 * Text console on the Mega-Micros ACRTC-3 video card: 80 x 30 characters of
 * 8 x 16 pixels, in 16 colours, on a 640 x 480 VGA screen.
 *
 * Based on the NetBSD driver for the card (sys/arch/hb68k/sbc3/acrtc3.c, in
 * Bob Green's port to the SBC-3), which has the card's details, and after
 * Steve Crompton's monitor for it.
 *
 * The card's an HD63484 ACRTC, with 512 KB of video memory, 4 bits a pixel,
 * and a RAMDAC. The CPU can't get at the video memory: everything is drawn by
 * commands written to the ACRTC's FIFO. So this isn't a frame buffer driver.
 * A character is its glyph, loaded into the ACRTC's pattern RAM, painted in
 * the colour registers' ink and paper. Spaces are filled, which is quicker.
 *
 * The whole screen is scrolled by moving where in video memory it starts. On
 * reaching the end, it's redrawn at the beginning.
 *
 * Every wait for the card has a limit. If it stops answering it's left alone,
 * and the system carries on without a screen.
 *
 * Copyright (c) 2026 The NetBSD Foundation, Inc.
 */

#include <linux/tty.h>
#include <linux/console.h>
#include <linux/console_struct.h>
#include <linux/font.h>
#include <linux/init.h>
#include <linux/kernel.h>
#include <linux/slab.h>
#include <linux/vt_kern.h>

#include <asm/hwtest.h>
#include <asm/sbc3.h>

#define COLS		80
#define ROWS		30
#define CELL_W		8
#define CELL_H		16

/* In video memory words, of 4 pixels */
#define LINE_WORDS	(COLS * CELL_W / 4)
#define CELL_WORDS	(CELL_W / 4)
#define ROW_WORDS	(LINE_WORDS * CELL_H)
#define SCREEN_WORDS	(ROW_WORDS * ROWS)
#define VRAM_WORDS	0x40000

/* 16-bit accesses only */
#define ACRTC_ADDR	(*(volatile u16 *)SBC3_ACRTC_VIRT)	/* write */
#define ACRTC_STATUS	(*(volatile u16 *)SBC3_ACRTC_VIRT)	/* read */
#define ACRTC_DATA	(*(volatile u16 *)(SBC3_ACRTC_VIRT + 2))
#define RAMDAC(n)	(*(volatile u16 *)(SBC3_RAMDAC_VIRT + 2 * (n)))

/* ACRTC registers */
#define AR_FIFO		0x00
#define AR_CCR		0x02	/* command control */
#define AR_OMR		0x04	/* operation mode */
#define AR_DCR		0x06	/* display control */
#define AR_HSR		0x82	/* horizontal sync */
#define AR_HDR		0x84	/* horizontal display */
#define AR_VSR		0x86	/* vertical sync */
#define AR_VDR		0x88	/* vertical display */
#define AR_SP1		0x8a	/* base screen height */
#define AR_BCR		0x90	/* blink control */
#define AR_GCR_X	0x98	/* graphic cursor */
#define AR_GCR_YS	0x9a
#define AR_GCR_YE	0x9c
#define AR_MWR1		0xca	/* base screen memory width */
#define AR_SARH1	0xcc	/* base screen start address */
#define AR_SARL1	0xce
#define AR_BCUR1	0xe0	/* block cursors */
#define AR_BCA1		0xe2
#define AR_BCUR2	0xe4
#define AR_BCA2		0xe6
#define AR_CDR		0xe8	/* cursor definition */
#define AR_ZFR		0xea	/* zoom factor */

#define SR_CER		0x80	/* command error */
#define SR_CED		0x20	/* command finished */
#define SR_WFR		0x02	/* write FIFO has room */
#define SR_WFE		0x01	/* write FIFO is empty */

#define CCR_ABT		0x8000	/* abort, and empty the FIFOs */
#define CCR_4BPP	0x0200
#define OMR_MASTER	0x8000
#define OMR_START	0x4000
#define OMR_MODE	0x0028	/* interleaved access, 4 words a cycle */
#define DCR_DISPLAY	0x8000
#define DCR_MODE	0x400b	/* base screen on, 16 colours */

/* Commands, and drawing parameters */
#define CMD_ORG		0x0400	/* set the origin */
#define CMD_WPR		0x0800	/* write a parameter */
#define CMD_WPTN	0x1800	/* write the pattern RAM */
#define CMD_CLR		0x5800	/* fill */
#define CMD_AMOVE	0x8000	/* move to */
#define CMD_PTN		0xd600	/* paint the pattern */
#define PTN_SIZE	0x070f	/* 8 wide, 16 high */
#define PR_PAPER	0x00
#define PR_INK		0x01
#define PR_PTN_PTR	0x05
#define PR_PTN_START	0x06
#define PR_PTN_END	0x07
#define PR_RWPH		0x0c	/* where CLR starts */
#define PR_RWPL		0x0d

#define DAC_ADDRESS	0
#define DAC_PALETTE	1
#define DAC_MASK	2

#define POLL_LIMIT	200000

static bool working;		/* cleared if the card stops answering */
static u32 base;		/* video memory address of the top row */
static u16 (*glyphs)[CELL_W];	/* by column, the top row in bit 0 */

/* What's in the ACRTC, so as not to write it again: -1 if unknown */
static int cur_ink, cur_paper, cur_glyph;

/* Where the cursor is drawn, if it is */
static bool cursor_on;
static unsigned int cursor_x, cursor_y;

/* === Talking to the card === */

static bool acrtc_wait(u16 mask)
{
	for (int i = 0; i < POLL_LIMIT; i++)
		if ((ACRTC_STATUS & mask) == mask)
			return true;
	working = false;
	return false;
}

static void acrtc_reg(u16 reg, u16 val)
{
	ACRTC_ADDR = reg;
	ACRTC_DATA = val;
}

/* Write to the FIFO, which is selected except while setting registers */
static void acrtc_put(u16 val)
{
	if (working && acrtc_wait(SR_WFR))
		ACRTC_DATA = val;
}

static void acrtc_param(u16 param, u16 val)
{
	acrtc_put(CMD_WPR | param);
	acrtc_put(val);
}

/* A video memory address, as drawing commands have it */
static u16 addr_high(u32 addr)
{
	return 0x4000 | ((addr >> 12) & 0xff);
}

static u16 addr_low(u32 addr)
{
	return (addr & 0xfff) << 4;
}

static void dac_write(int reg, u8 val)
{
	RAMDAC(reg) = val;
	(void)ACRTC_STATUS;		/* it needs a few cycles in between */
	(void)ACRTC_STATUS;
}

/* === Drawing === */

/* Fill part of some rows with a colour */
static void fill(unsigned int row, unsigned int rows, unsigned int col,
		 unsigned int cols, unsigned int colour)
{
	u32 addr = base + row * ROW_WORDS + col * CELL_WORDS;

	if (!rows || !cols)
		return;

	acrtc_param(PR_RWPH, addr_high(addr));
	acrtc_param(PR_RWPL, addr_low(addr));
	acrtc_put(CMD_CLR);
	acrtc_put(colour * 0x1111);
	acrtc_put(cols * CELL_WORDS - 1);
	acrtc_put(-(rows * CELL_H - 1));
}

static void draw_char(u16 cell, unsigned int row, unsigned int col)
{
	unsigned int ch = cell & 0xff;
	int ink = (cell >> 8) & 0x0f, paper = cell >> 12;

	if (ink != cur_ink) {
		acrtc_param(PR_INK, ink * 0x1111);
		cur_ink = ink;
	}
	if (paper != cur_paper) {
		acrtc_param(PR_PAPER, paper * 0x1111);
		cur_paper = paper;
	}

	acrtc_put(CMD_AMOVE);
	acrtc_put(col * CELL_W);
	acrtc_put(-(row * CELL_H));

	acrtc_param(PR_PTN_PTR, 0);	/* drawing moves it */
	if (ch != cur_glyph) {
		acrtc_put(CMD_WPTN);
		acrtc_put(CELL_W);
		for (int i = 0; i < CELL_W; i++)
			acrtc_put(glyphs[ch][i]);
		cur_glyph = ch;
	}

	acrtc_put(CMD_PTN);
	acrtc_put(PTN_SIZE);
}

/* Draw some of a row, with each run of spaces as one fill */
static void draw_cells(const u16 *cells, unsigned int count, unsigned int row,
		       unsigned int col)
{
	while (count) {
		unsigned int run = 0;

		while (run < count && (cells[run] & 0xff) == ' ' &&
		       (cells[run] ^ cells[0]) >> 12 == 0)
			run++;
		if (run) {
			fill(row, 1, col, run, cells[0] >> 12);
		} else {
			run = 1;
			draw_char(cells[0], row, col);
		}
		cells += run;
		col += run;
		count -= run;
	}
}

/* Move the drawing origin to a new top row */
static void set_base(u32 addr)
{
	base = addr;
	acrtc_put(CMD_ORG);
	acrtc_put(addr_high(addr));
	acrtc_put(addr_low(addr));
}

/* Show the screen from the top row, once everything has been drawn */
static void show_base(void)
{
	if (!working || !acrtc_wait(SR_WFE | SR_CED))
		return;
	acrtc_reg(AR_SARH1, base >> 16);
	acrtc_reg(AR_SARL1, base);
	ACRTC_ADDR = AR_FIFO;
}

/* Nothing's known about what's in the ACRTC: set up what's used for drawing */
static void acrtc3con_start(void)
{
	acrtc_reg(AR_CCR, CCR_4BPP);
	ACRTC_ADDR = AR_FIFO;
	cur_ink = cur_paper = cur_glyph = -1;
	cursor_on = false;
	set_base(0);
	acrtc_param(PR_PTN_START, 0);
	acrtc_param(PR_PTN_END, 0x70f0);
}

/* === The console === */

static u16 *row_cells(struct vc_data *vc, unsigned int row)
{
	return (u16 *)(vc->vc_origin + row * vc->vc_size_row);
}

static const char *acrtc3con_startup(void)
{
	const u8 *font = font_vga_8x16.data;

	glyphs = kcalloc(256, sizeof(*glyphs), GFP_KERNEL);
	if (!glyphs)
		return NULL;

	for (int ch = 0; ch < 256; ch++)
		for (int y = 0; y < CELL_H; y++)
			for (int x = 0; x < CELL_W; x++)
				if (font[ch * CELL_H + y] & (0x80 >> x))
					glyphs[ch][x] |= 1 << y;

	return "ACRTC-3";
}

static void acrtc3con_init_vc(struct vc_data *vc, bool init)
{
	vc->vc_can_do_color = 1;
	if (init) {
		vc->vc_cols = COLS;
		vc->vc_rows = ROWS;
	} else {
		vc_resize(vc, COLS, ROWS);
	}
}

static void acrtc3con_deinit(struct vc_data *vc)
{
}

static void acrtc3con_clear(struct vc_data *vc, unsigned int y, unsigned int x,
			    unsigned int count)
{
	fill(y, 1, x, count, vc->vc_video_erase_char >> 12);
}

static void acrtc3con_putc(struct vc_data *vc, u16 ca, unsigned int y,
			   unsigned int x)
{
	draw_cells(&ca, 1, y, x);
}

static void acrtc3con_putcs(struct vc_data *vc, const u16 *s,
			    unsigned int count, unsigned int y, unsigned int x)
{
	draw_cells(s, count, y, x);
}

/* The cursor is its character with the colours swapped */
static void acrtc3con_cursor(struct vc_data *vc, bool enable)
{
	unsigned int x = min(vc->state.x, COLS - 1);
	u16 cell;

	if (cursor_on) {
		cell = row_cells(vc, cursor_y)[cursor_x];
		draw_cells(&cell, 1, cursor_y, cursor_x);
		cursor_on = false;
	}

	if (!enable || CUR_SIZE(vc->vc_cursor_type) == CUR_NONE)
		return;

	cell = row_cells(vc, vc->state.y)[x];
	cell = (cell & 0xff) | (cell & 0x0f00) << 4 | (cell & 0xf000) >> 4;
	draw_cells(&cell, 1, vc->state.y, x);
	cursor_x = x;
	cursor_y = vc->state.y;
	cursor_on = true;
}

/*
 * This is called before the text itself has moved, and returns false to have
 * that done. So a row is drawn from where its text is now.
 */
static bool acrtc3con_scroll(struct vc_data *vc, unsigned int top,
			     unsigned int bottom, enum con_scroll dir,
			     unsigned int lines)
{
	unsigned int keep = bottom - top - lines;
	unsigned int blank = dir == SM_UP ? bottom - lines : top;
	unsigned int paper = vc->vc_video_erase_char >> 12;
	u32 distance = lines * ROW_WORDS;

	if (top == 0 && bottom == ROWS) {
		if (dir == SM_UP && base + distance + SCREEN_WORDS <= VRAM_WORDS) {
			set_base(base + distance);
			fill(blank, lines, 0, COLS, paper);
			show_base();
			return false;
		}
		if (dir == SM_DOWN && base >= distance) {
			set_base(base - distance);
			fill(blank, lines, 0, COLS, paper);
			show_base();
			return false;
		}
		if (dir == SM_UP) {
			/* The end of video memory: back to the beginning */
			set_base(0);
			for (unsigned int i = 0; i < keep; i++)
				draw_cells(row_cells(vc, i + lines), COLS, i, 0);
			fill(blank, lines, 0, COLS, paper);
			show_base();
			return false;
		}
	}

	/* Draw only what changes, which often isn't much */
	for (unsigned int i = 0; i < keep; i++) {
		unsigned int row = dir == SM_UP ? top + i : bottom - 1 - i;
		const u16 *old = row_cells(vc, row);
		const u16 *new = dir == SM_UP ? row_cells(vc, row + lines) :
						row_cells(vc, row - lines);
		unsigned int from = 0, to = COLS;

		while (from < to && new[from] == old[from])
			from++;
		while (to > from && new[to - 1] == old[to - 1])
			to--;
		draw_cells(new + from, to - from, row, from);
	}
	fill(blank, lines, 0, COLS, paper);

	return false;
}

/* A different virtual console: it's about to be drawn, from the start */
static bool acrtc3con_switch(struct vc_data *vc)
{
	cursor_on = false;
	set_base(0);
	fill(0, ROWS, 0, COLS, 0);
	show_base();

	return true;
}

static void acrtc3con_display(bool on)
{
	if (!working)
		return;
	acrtc_reg(AR_DCR, (on ? DCR_DISPLAY : 0) | DCR_MODE);
	ACRTC_ADDR = AR_FIFO;
}

/*
 * mode_switch is for a program that draws on the card itself, through
 * /dev/mem, while its console is in graphics mode (KDSETMODE). It leaves alone
 * what's set up in acrtc3con_probe(), apart from where the screen starts.
 */
static bool acrtc3con_blank(struct vc_data *vc, enum vesa_blank_mode blank,
			    bool mode_switch)
{
	if (mode_switch)
		acrtc_wait(SR_WFE | SR_CED);	/* it's the program's now */
	else
		acrtc3con_display(false);
	return false;
}

static bool acrtc3con_unblank(struct vc_data *vc, bool mode_switch)
{
	if (mode_switch) {
		/* It may have stopped part way through a command */
		acrtc_reg(AR_CCR, CCR_ABT | CCR_4BPP);
		working = true;
		acrtc3con_start();
	}
	acrtc3con_display(true);

	return mode_switch;		/* to have the screen drawn again */
}

static void acrtc3con_set_palette(struct vc_data *vc, const unsigned char *table)
{
	const u8 *rgb = vc->vc_palette;

	for (int i = 0; i < 16; i++) {
		dac_write(DAC_ADDRESS, table[i]);
		for (int c = 0; c < 3; c++)
			dac_write(DAC_PALETTE, *rgb++ >> 2);
	}
}

const struct consw acrtc3_con = {
	.owner		= THIS_MODULE,
	.con_startup	= acrtc3con_startup,
	.con_init	= acrtc3con_init_vc,
	.con_deinit	= acrtc3con_deinit,
	.con_clear	= acrtc3con_clear,
	.con_putc	= acrtc3con_putc,
	.con_putcs	= acrtc3con_putcs,
	.con_cursor	= acrtc3con_cursor,
	.con_scroll	= acrtc3con_scroll,
	.con_switch	= acrtc3con_switch,
	.con_blank	= acrtc3con_blank,
	.con_unblank	= acrtc3con_unblank,
	.con_set_palette = acrtc3con_set_palette,
};

/*
 * Is there a card, and does it work? If so, leave it showing an empty screen.
 * This is called very early on, so it can't allocate memory.
 */
bool __init acrtc3con_probe(void)
{
	/* VGA timing: 100 cycles of 8 pixels a line, and 525 lines */
	static const u16 setup[][2] __initconst = {
		{ AR_CCR, CCR_ABT },
		{ AR_OMR, OMR_MASTER | OMR_MODE },
		{ AR_HSR, 99 << 8 | 12 },
		{ AR_HDR, 2 << 8 | 79 },
		{ AR_VSR, 525 },
		{ AR_VDR, 32 << 8 | 2 },
		{ AR_SP1, 480 },
		{ AR_BCR, 0 },
		{ AR_MWR1, LINE_WORDS },
		{ AR_SARH1, 0 },
		{ AR_SARL1, 0 },
		/* No hardware cursors, or zoom */
		{ AR_GCR_X, 0x5d10 },
		{ AR_GCR_YS, 0 },
		{ AR_GCR_YE, 0 },
		{ AR_BCUR1, 0 },
		{ AR_BCA1, 0 },
		{ AR_BCUR2, 0 },
		{ AR_BCA2, 0 },
		{ AR_CDR, 0xff00 },
		{ AR_ZFR, 0 },
		{ AR_CCR, CCR_4BPP },
		{ AR_DCR, DCR_DISPLAY | DCR_MODE },
		{ AR_OMR, OMR_MASTER | OMR_START | OMR_MODE },
	};

	/* No card is a bus error. This selects the FIFO, if there is one. */
	if (!hwreg_write((volatile void *)SBC3_ACRTC_VIRT, AR_FIFO))
		return false;

	dac_write(DAC_MASK, 0x0f);
	for (int i = 0; i < ARRAY_SIZE(setup); i++)
		acrtc_reg(setup[i][0], setup[i][1]);

	working = true;
	acrtc3con_start();
	fill(0, ROWS, 0, COLS, 0);
	if (!working || !acrtc_wait(SR_WFE | SR_CED) || (ACRTC_STATUS & SR_CER)) {
		acrtc_reg(AR_CCR, CCR_ABT | CCR_4BPP);
		ACRTC_ADDR = AR_FIFO;
		working = false;
	}

	return working;
}
