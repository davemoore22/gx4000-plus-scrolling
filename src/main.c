/*
 * CPC Plus / GX4000 hardware scrolling demo
 * Stage 6b: stabilised split-screen and compact red Mode 1 HUD.
 */

#include <cpctelera.h>

#define SCREEN_BYTES 64u
#define SCREEN_HEIGHT 216u /* Playfield only. */
#define DISPLAY_HEIGHT 248u
#define HUD_HEIGHT (DISPLAY_HEIGHT - SCREEN_HEIGHT)
#define HUD_BASE 0x8000u
#define HUD_CRTC 0x2000u
#define HUD_SPLIT_LINE (SCREEN_HEIGHT - 1u)
#define HUD_SEPARATOR_HEIGHT 8u
#define HUD_FIXED_SPLIT_LINE (SCREEN_HEIGHT + HUD_SEPARATOR_HEIGHT - 1u)
/* Restart at the second character row of the HUD buffer, after the blank
 * separator, now with SSCR already zero. */
#define HUD_FIXED_CRTC (HUD_CRTC + SCREEN_BYTES / 2u)
#define HUD_IRQ_LINE SCREEN_HEIGHT
#define RESTORE_IRQ_LINE 250u
#define HUD_TEXT_Y 16u
#define HUD_TEXT_X 13u
#define HUD_TEXT_LEN 19u

#define ASIC_PRI (*(volatile u8 *)0x6800u)
#define ASIC_SPLT (*(volatile u8 *)0x6801u)
#define ASIC_SSA_HI (*(volatile u8 *)0x6802u)
#define ASIC_SSA_LO (*(volatile u8 *)0x6803u)
#define ASIC_SSCR (*(volatile u8 *)0x6804u)
#define ASIC_PEN1 (*(volatile u16 *)0x6402u)
#define SCREEN_CHARS (SCREEN_BYTES / 2u)
#define SCREEN_ROWS (SCREEN_HEIGHT / 8u)

/* Scroll distance per frame while a cursor key is held.
 * Mode 0 pixels are twice as wide as a scanline is tall.
 * 1 horizontal pixel and 2 scanlines give matching apparent speeds.
 */
#define SCROLL_X_STEP 1u
#define SCROLL_Y_STEP 2u

/* Horizontal steps must divide the four-pixel CRTC character exactly.
 * This keeps coarse transitions aligned with the masked character.
 * Vertical steps are limited to eight scanlines to bound edge work.
 */
#if SCROLL_X_STEP != 1u && SCROLL_X_STEP != 2u && SCROLL_X_STEP != 4u
#error SCROLL_X_STEP must be 1, 2 or 4
#endif
#if SCROLL_Y_STEP < 1u || SCROLL_Y_STEP > 8u
#error SCROLL_Y_STEP must be between 1 and 8
#endif

/* Mode 0: two pixels per byte, eight pixels by sixteen scanlines per cell. */
#define CELL_BYTES 4u
#define CELL_HEIGHT 16u

#define VIDEO_BASE 0xC000u
#define CRTC_BASE 0x3000u
#define CRTC_RING_MASK 0x03FFu

/* World position in CRTC characters, independent of the VRAM offset. */
static u16 g_world_char = 0;
static u16 g_world_y = 0; /* Vertical position in scanlines. */
static u8 g_delay = 0;
static volatile u8 g_playfield_sscr = ASIC_SCROLL_HIDE_BORDER;
static volatile u8 g_hud_phase = 0;
static char g_hud_previous[HUD_TEXT_LEN];

/* Pen 0 is the outline, pens 1-14 are shades and pen 15 is the highlight. */
static const u16 g_palette[16] = {cpctm_asicColor(0, 0, 0),
	cpctm_asicColor(2, 4, 4), cpctm_asicColor(2, 5, 5),
	cpctm_asicColor(3, 5, 5), cpctm_asicColor(3, 6, 6),
	cpctm_asicColor(4, 6, 6), cpctm_asicColor(4, 7, 7),
	cpctm_asicColor(5, 7, 7), cpctm_asicColor(5, 8, 8),
	cpctm_asicColor(6, 8, 8), cpctm_asicColor(6, 9, 9),
	cpctm_asicColor(7, 9, 9), cpctm_asicColor(7, 10, 10),
	cpctm_asicColor(8, 10, 10), cpctm_asicColor(8, 11, 11),
	cpctm_asicColor(9, 12, 12)};

/* Return a stable shade for a world cell, without storing a tilemap. */
static u8 grid_pen(u16 cell_x, u16 cell_y) {
	u16 hash = (cell_x * 13u) ^ (cell_y * 29u);
	u8 pen;

	hash ^= hash >> 4;
	pen = (u8)(hash & 15u);

	if (pen == 0u)
		return 1u;

	if (pen == 15u)
		return 14u;

	return pen;
}

/* Generate two Mode 0 pixels at once, using absolute world coordinates.
 * x is measured in video bytes; y is measured in scanlines.
 */
static u8 grid_byte(u16 x, u16 y) {
	u8 local_x = (u8)(x & (CELL_BYTES - 1u));
	u8 local_y = (u8)(y & (CELL_HEIGHT - 1u));
	u8 pen;

	if (local_y == 0u)
		return 0u;

	pen = local_y == 1u ? 15u : grid_pen(x >> 2, y >> 4);

	if (local_x == 0u)
		return cpct_px2byteM0(0u, pen);

	return cpct_px2byteM0(pen, pen);
}

/* CPC video RAM is interleaved into eight 2 KB raster banks.
 * Do not use cpct_getScreenPtr here: its normal pitch is 80 bytes.
 */
static u8 *screen_line(u8 y) {
	u16 offset = ((u16)(y & 7u) << 11) + ((u16)(y >> 3) << 6);

	return (u8 *)(VIDEO_BASE + offset);
}

static void draw_grid(void) {
	u8 y;
	u8 x;

	for (y = 0; y < SCREEN_HEIGHT; ++y) {
		u8 *dst = screen_line(y);

		for (x = 0; x < SCREEN_BYTES; ++x)
			*dst++ = grid_byte(x, y);
	}
}

/* Resolve a world position to a character slot in the 16 KB ring.
 * The character-row stride is 32 words (64 bytes).
 */
static u16 ring_slot(u16 world_char, u16 world_y) {
	return (world_char + ((world_y >> 3) << 5)) & CRTC_RING_MASK;
}

/* Draw a single world scanline; wrap within the selected 2 KB raster bank.
 * The incoming row can be drawn before VSYNC, while it is still off-screen.
 */
static void draw_scanline(u16 world_y) {
	u16 world_char = g_world_char;
	u16 slot = ring_slot(world_char, world_y) << 1;
	u16 bank = VIDEO_BASE | ((u16)(world_y & 7u) << 11);
	u8 local_y = (u8)(world_y & 15u);
	u16 cell_y = world_y >> 4;
	u8 solid = 0;
	u8 edge = 0;
	u8 column;

	for (column = 0; column < SCREEN_CHARS; ++column) {
		if (column == 0 || !(world_char & 1u)) {
			if (local_y == 0) {
				solid = 0;
				edge = 0;
			} else {
				u8 pen = local_y == 1u ? 15u :
					grid_pen((world_char & 0x7FFFu) >> 1, cell_y);

				solid = cpct_px2byteM0(pen, pen);
				edge = cpct_px2byteM0(0, pen);
			}
		}

		{
			u8 *dst = (u8 *)(bank | slot);
			dst[0] = (world_char & 1u) ? solid : edge;
			dst[1] = solid;
		}

		slot = (slot + 2u) & 0x07FFu;
		++world_char;
	}
}

/* Draw one four-pixel-wide CRTC character column into the circular buffer.
 * Include partial character rows when the viewport is vertically scrolled.
 */
static void draw_column(u16 world_char, u16 top_y) {
	u16 world_x = (u16)(world_char << 1);
	u16 start_y = top_y & 0xFFF8u;
	u16 slot = ring_slot(world_char, start_y);
	u8 rows = SCREEN_ROWS + ((top_y & 7u) != 0u);
	u8 row;
	u8 hi0 = grid_byte(world_x, 1u);
	u8 hi1 = grid_byte((u16)(world_x + 1u), 1u);

	for (row = 0; row < rows; ++row) {
		u16 y = (u16)(start_y + ((u16)row << 3));
		u8 b0 = grid_byte(world_x, (u16)(y + 2u));
		u8 b1 = grid_byte((u16)(world_x + 1u), (u16)(y + 2u));
		u16 addr = VIDEO_BASE + (slot << 1);
		u8 raster = 0;
		u8 *dst;

		/* Use the world row, rather than its screen-relative index. */
		if (!(y & 8u)) {
			dst = (u8 *)addr;
			dst[0] = 0;
			dst[1] = 0;
			addr += 0x0800u;

			dst = (u8 *)addr;
			dst[0] = hi0;
			dst[1] = hi1;
			addr += 0x0800u;

			raster = 2;
		}

		while (raster < 8u) {
			dst = (u8 *)addr;
			dst[0] = b0;
			dst[1] = b1;
			addr += 0x0800u;
			++raster;
		}

		slot = (slot + SCREEN_CHARS) & CRTC_RING_MASK;
	}
}

/* Small original 4x7 bitmap font at native Mode 1 resolution.
 * 0-9, X, Y, colon, plus, minus and space.
 */
static const u8 g_font[16][7] = {
	{6, 9, 9, 9, 9, 9, 6},
	{2, 6, 2, 2, 2, 2, 7},
	{6, 9, 1, 2, 4, 8, 15},
	{14, 1, 1, 6, 1, 1, 14},
	{2, 6, 10, 10, 15, 2, 2},
	{15, 8, 8, 14, 1, 1, 14},
	{6, 8, 8, 14, 9, 9, 6},
	{15, 1, 2, 2, 4, 4, 4},
	{6, 9, 9, 6, 9, 9, 6},
	{6, 9, 9, 7, 1, 1, 6},
	{9, 9, 6, 6, 6, 9, 9}, /* X */
	{9, 9, 6, 2, 2, 2, 2}, /* Y */
	{0, 2, 2, 0, 2, 2, 0}, /* : */
	{0, 2, 2, 7, 2, 2, 0}, /* + */
	{0, 0, 0, 7, 0, 0, 0}, /* - */
	{0, 0, 0, 0, 0, 0, 0}  /* space */
};

static u8 *hud_line(u8 y) {
	return (u8 *)(HUD_BASE + ((u16)(y & 7u) << 11)
		+ ((u16)(y >> 3) << 6));
}

static u8 hud_font_index(char c) {
	if (c >= '0' && c <= '9')
		return (u8)(c - '0');

	switch (c) {
	case 'X': return 10u;
	case 'Y': return 11u;
	case ':': return 12u;
	case '+': return 13u;
	case '-': return 14u;
	default:  return 15u;
	}
}

static void hud_draw_char(u8 column, char c) {
	const u8 *glyph = g_font[hud_font_index(c)];
	u8 x = HUD_TEXT_X + (column << 1);
	u8 row;

	/* Each four-bit glyph row becomes four Mode 1 pixels in ink 1.
	 * The next byte remains black, providing spacing.
	 */
	for (row = 0; row < 7u; ++row)
		hud_line(HUD_TEXT_Y + row)[x] = (u8)(glyph[row] << 4);
}

/* Signed, fixed-width decimal coordinates. Avoid software division. */
static void hud_number(char *out, i32 value) {
	static const u32 place[6] = {
		100000UL, 10000UL, 1000UL, 100UL, 10UL, 1UL
	};
	u32 magnitude;
	u8 i;

	*out++ = value < 0 ? '-' : '+';
	magnitude = value < 0 ? (u32)(-value) : (u32)value;

	for (i = 0; i < 6u; ++i) {
		u8 digit = 0;
		while (magnitude >= place[i]) {
			magnitude -= place[i];
			++digit;
		}
		*out++ = (char)('0' + digit);
	}
}

/* Only redraw glyphs whose values have actually changed. */
static void draw_hud(void) {
	char text[HUD_TEXT_LEN];
	i32 x = (i32)(i16)g_world_char * 4L - g_delay;
	i32 y = (i32)(i16)g_world_y;
	u8 i;

	text[0] = 'X';
	text[1] = ':';
	hud_number(text + 2, x);
	text[9] = ' ';
	text[10] = 'Y';
	text[11] = ':';
	hud_number(text + 12, y);

	for (i = 0; i < HUD_TEXT_LEN; ++i) {
		if (text[i] != g_hud_previous[i]) {
			hud_draw_char(i, text[i]);
			g_hud_previous[i] = text[i];
		}
	}
}

/* Two programmable ASIC interrupts per frame. The ASIC stays mapped.
 * The first split selects a blank separator while scroll is still active.
 * After clearing SSCR, schedule a second split at the end of that separator
 * to reload the HUD address with both fine offsets already zero.
 */
static void raster_interrupt(void) {
	if (g_hud_phase == 0u) {
		ASIC_SSCR = 0;

		/* Definitive fixed HUD start, effective from scanline 224. */
		ASIC_SSA_HI = (u8)(HUD_FIXED_CRTC >> 8);
		ASIC_SSA_LO = (u8)HUD_FIXED_CRTC;
		ASIC_SPLT = HUD_FIXED_SPLIT_LINE;

		ASIC_PEN1 = cpctm_asicColor(15, 0, 0);
		cpct_setVideoMode(1);
		ASIC_PRI = RESTORE_IRQ_LINE;
		g_hud_phase = 1;
	} else {
		cpct_setVideoMode(0);
		ASIC_PEN1 = g_palette[1];
		ASIC_SSCR = g_playfield_sscr;

		/* Restore the first split, effective after line 215 next frame. */
		ASIC_SSA_HI = (u8)(HUD_CRTC >> 8);
		ASIC_SSA_LO = (u8)HUD_CRTC;
		ASIC_SPLT = HUD_SPLIT_LINE;

		ASIC_PRI = HUD_IRQ_LINE;
		g_hud_phase = 0;
	}
}

/* Commit BOTH axes together so scrolling one axis preserves the other. */
static void apply_scroll(void) {
	u16 start = CRTC_BASE | ring_slot(g_world_char, g_world_y);
	u8 sscr = (u8)(ASIC_SCROLL_HIDE_BORDER |
		((g_world_y & 7u) << 4) | (g_delay << 2));

	cpct_setCRTCReg(12, (u8)(start >> 8));
	cpct_setCRTCReg(13, (u8)start);

	g_playfield_sscr = sscr;
	ASIC_SSCR = sscr;
}

/* Prepare both axes, then commit both together at the next VSYNC. */
static void scroll_view(i8 dx, i8 dy) {
	u16 next_char = g_world_char;
	u16 next_y = g_world_y;
	u8 next_delay = g_delay;
	u8 step;

	/* Prepare every incoming scanline at the OLD horizontal origin.
	 * All of these rows are still off-screen.
	 */
	if (dy > 0) {
		for (step = 0; step < SCROLL_Y_STEP; ++step) {
			++next_y;
			draw_scanline((u16)(next_y + SCREEN_HEIGHT - 1u));
		}
	} else if (dy < 0) {
		for (step = 0; step < SCROLL_Y_STEP; ++step) {
			--next_y;
			draw_scanline(next_y);
		}
	}

	/* Compute the new horizontal position. The ASIC delays the image
	 * by 0-3 Mode 0 pixels, while the CRTC advances in four-pixel steps.
	 */
	if (dx > 0) {
		if (next_delay == 0u) {
			++next_char;
			next_delay = 4u - SCROLL_X_STEP;

			/* The old first character is masked. Prepare the new
			 * right column using NEW Y, including the new corner.
			 */
			draw_column((u16)(next_char + SCREEN_CHARS - 1u),
				next_y);
		} else {
			next_delay -= SCROLL_X_STEP;
		}
	} else if (dx < 0) {
		if (next_delay == (4u - SCROLL_X_STEP)) {
			--next_char;
			next_delay = 0u;
		} else {
			next_delay += SCROLL_X_STEP;
		}
	}

	cpct_waitVSYNCStart();

	if (dx || dy) {
		u8 redraw_left = (dx < 0 && next_char != g_world_char);

		g_world_char = next_char;
		g_world_y = next_y;
		g_delay = next_delay;

		apply_scroll();

		/* The new left character is masked at this transition.
		 * Drawing now completes the corner without corrupting
		 * the previously visible right edge.
		 */
		if (redraw_left)
			draw_column(g_world_char, g_world_y);

		draw_hud();
	}
}

static void initialise(void) {
	u8 pen;

	cpct_disableFirmware();
	cpct_setVideoMode(0);

	/* Standard CPC timing, with a narrower and slightly shorter display. */
	cpct_waitVSYNCStart();
	cpct_setCRTCReg(1, SCREEN_CHARS);
	cpct_setCRTCReg(2, 42); /* Re-centre the 32-character display. */
	cpct_setCRTCReg(6, DISPLAY_HEIGHT / 8u);
	cpct_setCRTCReg(7, 33); /* 248-line PAL display. */
	cpct_setCRTCReg(9, 7);	   /* Eight scanlines per character row. */
	cpct_setCRTCReg(12, 0x30); /* Video RAM at 0xC000. */
	cpct_setCRTCReg(13, 0x00);

	cpct_asicUnlock();
	cpct_asicPageConnect();

	/* Start in Mode 0 with split/PRI disabled until both buffers are ready. */
	ASIC_PRI = 0;
	ASIC_SPLT = 0;
	ASIC_SSCR = ASIC_SCROLL_HIDE_BORDER;

	/* Keep the display black while the initial grid is constructed. */
	for (pen = 0; pen < 16; ++pen)
		cpct_asicSetPalColour(pen, 0);
	cpct_asicSetBorder(0);

	cpct_asicPageDisconnect();

	/* Clear the playfield ring and just the displayed HUD raster areas.
	 * The HUD uses 256 bytes in each of eight 2 KB raster banks.
	 */
	cpct_memset((void *)VIDEO_BASE, 0, 0x4000);
	for (pen = 0; pen < 8u; ++pen)
		cpct_memset((void *)(HUD_BASE + ((u16)pen << 11)),
			0, (HUD_HEIGHT / 8u) * SCREEN_BYTES);
}

void main(void) {
	initialise();
	draw_grid();
	cpct_memset(g_hud_previous, 0, HUD_TEXT_LEN);
	draw_hud();

	/* Start the raster sequence in vertical blank. Keep the ASIC paged
	 * thereafter: code, data and stack must stay out of 0x4000-0x7FFF.
	 */
	cpct_waitVSYNCStart();
	cpct_asicPageConnect();
	cpct_asicSetPalette(g_palette, 16);

	ASIC_SSA_HI = (u8)(HUD_CRTC >> 8);
	ASIC_SSA_LO = (u8)HUD_CRTC;
	ASIC_SPLT = HUD_SPLIT_LINE;
	ASIC_PRI = HUD_IRQ_LINE;
	cpct_setInterruptHandler(raster_interrupt);

	while (1) {
		i8 direction = 0;
		i8 vertical = 0;

		cpct_scanKeyboard_f();

		if (cpct_isKeyPressed(Key_CursorRight))
			++direction;
		if (cpct_isKeyPressed(Key_CursorLeft))
			--direction;
		if (cpct_isKeyPressed(Key_CursorDown))
			++vertical;
		if (cpct_isKeyPressed(Key_CursorUp))
			--vertical;

		scroll_view(direction, vertical);
	}
}
